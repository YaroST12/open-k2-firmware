// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Transition capture driver, see k2/pd/transcap.hpp.
#include "k2/core/log.hpp"
#include "k2/pd/transcap.hpp"

#include "k2/core/bbpersist.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/drivers/mode_ram.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/core/strpack.hpp"

namespace k2::transcap {

namespace {

// The ring is an overlay member: zero until claimed, and zeroed again by release (see mode_ram.hpp).
K2_MODE_RAM_TRANS Rec g_rec;

constexpr std::uint32_t kQuietMs = 300;          // link quiet before a flash write (as the black box)
constexpr std::uint32_t kPersistMaxWaitMs = 2000;  // ... but a kept capture waits no longer than this

// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    bool held{};                 // overlay claimed, sink registered, fast mode on
    bool in_poll{};              // poll() runs from the main loop, the LCD idle hook and delay_ms()
    bool keep{};
    std::uint16_t keep_step{};
    std::uint16_t seq{};         // the last arm's tag seq (never 0 once armed); .bss, so it survives a release
    std::uint32_t last_ts_us{};  // timestamp of the last sample, for the largest gap
    std::uint32_t armed_ms{};    // arm() / mark() time, for the arm timeout
    std::uint32_t frozen_ms{};   // when the capture froze
    std::uint32_t max_gap_us{};
    std::uint32_t keep_run{};
    std::uint32_t saved_seq{};
    Pacer pacer{};               // sample schedule (from the start of each read)
};
constinit ModuleState g_st;
Tag g_tag;

// In the debug ring beside the Black Box (empty until fs::rings_ready()).
Store& store() {
    static Store s(fs::bb_ring());
    return s;
}

std::uint8_t cc8(std::uint16_t raw12) { return std::uint8_t(raw12 >> 4); }

void on_pd_event(std::uint8_t kind, std::uint16_t a, std::uint32_t b) {
    // A received message is marked at its INT_N edge when it had one (a late main loop must not move the Accept / PS_RDY markers).
    const std::uint32_t t = kind == pdtrace::kEvRx ? pdtrace::rx_time_us() : systick::micros();
    switch (kind) {
    case pdtrace::kEvRx:
    case pdtrace::kEvTx: {
        const PdMark m = classify_pd(kind == pdtrace::kEvRx, a, b);
        if (m.code != Mark::None) g_rec.mark(t, m.code, m.step, m.arg);
        break;
    }
    case pdtrace::kEvReset:
        g_rec.mark(t, mark_of_reset(a == std::uint16_t(pdtrace::ResetKind::HardRx) || a == std::uint16_t(pdtrace::ResetKind::HardTx)));
        break;
    case pdtrace::kEvCc:
        g_rec.mark(t, mark_of_cc(a == std::uint16_t(pdtrace::CcEvent::Attach)), 0, std::uint16_t(b));
        break;
    default: break;
    }
}

bool yield_unkept();

void hold_release() {
    if (!g_st.held) return;
    pdtrace::set_event_sink(nullptr);
    power::fast_end();
    g_rec.clear();   // zero the overlay object before the next tenant sees it
    mode_ram::release(mode_ram::Tenant::Trans);
    g_st.held = false;
}

void note_freeze() {
    g_st.frozen_ms = systick::millis();
    const Rec& r = g_rec;
    K2LOG("[TCAP] frozen reason=%s samples=%u markers=%u lost=%u maxgap=%uus\n", reason_name(r.reason()),
          unsigned(r.sample_count()), unsigned(r.marker_count()), unsigned(r.lost_samples()), unsigned(g_st.max_gap_us));
}

std::uint32_t save_frozen(std::uint32_t run_id, std::uint16_t step) {
    std::uint32_t seq = 0;
    const unsigned erased = store().erased();
    const std::uint32_t t0 = systick::millis();
    const Err e = store().save(g_rec, run_id, step, seq);
    if (store().erased() != erased) bbpersist::ring_changed();   // older Black Box captures made room
    if (e != Err::Ok) {
        K2LOG("[TCAP] save failed err=%d\n", int(e));
        return 0;
    }
    K2LOG("[TCAP] saved seq=%u run=%u step=%u %u ms erases=%u\n", unsigned(seq), unsigned(run_id), unsigned(step),
          unsigned(systick::millis() - t0), store().erased() - erased);
    g_st.saved_seq = seq;
    return seq;
}

}  // namespace

const char* name(ArmResult r) {
    switch (r) {
    case ArmResult::Ok: return "ok";
    case ArmResult::Busy: return "busy";
    default: return K2_P("no-monitor");
    }
}

ArmResult arm(std::uint8_t step, std::uint16_t arg) {
    const bool fresh = !g_st.held;
    if (fresh) {
        if (power::chip() == power::Chip::None) return ArmResult::NoMonitor;
        if (!mode_ram::claim(mode_ram::Tenant::Trans)) return ArmResult::Busy;
    }
    // Also when re-arming over a held (frozen) capture: freezing ended the fast mode.
    if (!power::fast_begin()) {
        if (fresh) mode_ram::release(mode_ram::Tenant::Trans);
        return ArmResult::NoMonitor;
    }
    if (fresh) {
        pdtrace::set_event_sink(on_pd_event);
        mode_ram::set_yield(yield_unkept);
        g_st.held = true;
    }
    if (++g_st.seq == 0) g_st.seq = 1;
    g_tag = Tag{0, 0xFFFF, g_st.seq, arg, step, std::uint8_t(Tool::Remote)};
    g_rec.arm();
    g_st.pacer.reset(systick::micros());
    g_st.last_ts_us = 0;
    g_st.armed_ms = systick::millis();
    g_st.max_gap_us = 0;
    g_st.keep = false;
    g_st.saved_seq = 0;
    g_rec.mark(systick::micros(), Mark::Arm, step, arg);
    return ArmResult::Ok;
}

void disarm() {
    g_st.keep = false;
    hold_release();
}

void disarm_if_armed() {
    if (g_st.held && g_rec.state() == State::Armed) disarm();
}

void release_unkept() {
    if (g_st.held && unkept_frozen(g_rec.state(), g_st.keep, g_st.saved_seq)) disarm();
}

namespace {
// mode_ram's yield hook: another tenant wants the overlay; a capture nobody waits to write gives it up.
bool yield_unkept() {
    release_unkept();
    return !g_st.held;
}
}  // namespace

void label(Tool tool, std::uint32_t run_id, std::uint16_t step, std::uint8_t pos, std::uint16_t mv) {
    if (!g_st.held) return;
    g_tag.run_id = run_id;
    g_tag.step = step;
    g_tag.pos = pos;
    g_tag.mv = mv;
    g_tag.flags = std::uint8_t((g_tag.flags & ~kTagToolMask) | std::uint8_t(tool));
}

void tag_flags(std::uint8_t bits) {
    if (g_st.held) g_tag.flags |= bits;
}

Tag tag() { return g_st.held ? g_tag : Tag{}; }

bool trigger(Reason r) {
    return g_st.held && g_rec.trigger(systick::micros(), r);
}

bool trigger(Reason r, std::uint32_t post_us) {
    return g_st.held && g_rec.trigger(systick::micros(), r, post_us);
}

bool triggered() {
    return g_st.held && g_rec.triggered();
}

void mark(Mark code, std::uint8_t step, std::uint16_t arg) {
    if (!g_st.held) return;
    g_rec.mark(systick::micros(), code, step, arg);
    if (g_rec.state() == State::Armed) g_st.armed_ms = systick::millis();
}

void keep(std::uint32_t run_id, std::uint16_t step) {
    if (!g_st.held || !g_rec.triggered()) return;
    g_st.keep = true;
    g_st.keep_run = run_id;
    g_st.keep_step = step;
}

namespace {

void poll_once() {
    const State st = g_rec.state();
    if (st == State::Armed || st == State::Post) {
        if (g_st.pacer.take(systick::micros())) {
            std::int32_t mv;
            std::uint16_t c1 = 0, c2 = 0;
            if (power::fast_vbus_mv(mv)) {
                adc::latest_cc(c1, c2);
                const std::uint32_t ts = systick::micros();
                const std::uint32_t gap = ts - g_st.last_ts_us;
                if (gap > g_st.max_gap_us && g_rec.sample_count() > 0) g_st.max_gap_us = gap;
                g_st.last_ts_us = ts;
                const Sample s{ts, std::uint16_t(mv < 0 ? 0 : mv > 65535 ? 65535 : mv), cc8(c1), cc8(c2)};
                if (g_rec.push(s)) note_freeze();
            }
        }
        if (g_rec.state() == State::Armed && systick::millis() - g_st.armed_ms >= kArmTimeoutMs) {
            K2LOG("[TCAP] arm timed out\n");
            disarm();
        }
        return;
    }
    // The fast mode has no job once frozen.
    if (st == State::Frozen && g_st.held && power::fast_active()) power::fast_end();
}

// A kept capture goes to the volume once frozen and quiet; deferred while a scratch lease is held.
void persist_kept() {
    if (persist_due(g_st.keep, g_st.saved_seq, systick::millis() - g_st.frozen_ms, pdtrace::since_activity_ms(), kQuietMs,
                    kPersistMaxWaitMs, scratch::held())) {
        save_frozen(g_st.keep_run, g_st.keep_step);
        g_st.keep = false;   // stored (or failed): the frozen copy stays readable until the next arm or another tenant's claim
    }
}

}  // namespace

void poll() {
    if (!g_st.held || g_st.in_poll) return;
    g_st.in_poll = true;
    if (g_rec.state() == State::Frozen) persist_kept();
    poll_once();
    g_st.in_poll = false;
}

// The hooks' poll: sampling only. They run deep inside a paint or a delay_ms, where the littlefs commit path (about 2 KB of
// stack) would sit on top of the caller's frames; the write waits for the main loop's next poll().
void sample() {
    if (!g_st.held || g_st.in_poll) return;
    g_st.in_poll = true;
    poll_once();
    g_st.in_poll = false;
}

Status status() {
    Status s;
    if (!g_st.held) return s;
    s.state = g_rec.state();
    s.reason = g_rec.reason();
    s.fast = power::fast_active();
    s.keep = g_st.keep;
    s.samples = std::uint16_t(g_rec.sample_count());
    s.markers = std::uint8_t(g_rec.marker_count());
    s.lost = g_rec.lost_samples();
    if (s.samples > 1) s.span_us = g_rec.sample(s.samples - 1).t_us - g_rec.sample(0).t_us;
    s.max_gap_us = g_st.max_gap_us;
    if (g_rec.state() == State::Post || g_rec.state() == State::Frozen) s.trigger_age_ms = (systick::micros() - g_rec.trigger_us()) / 1000;
    s.saved_seq = g_st.saved_seq;
    s.tag = g_tag;
    return s;
}

bool active() { return g_st.held; }

const Rec* frozen() { return g_st.held && g_rec.state() == State::Frozen ? &g_rec : nullptr; }

std::size_t read_live(std::uint32_t off, std::span<std::uint8_t> out) {
    if (!g_st.held || g_rec.state() != State::Frozen) return 0;
    Encoder<Rec> enc(g_rec);
    std::array<std::uint8_t, 32> skip;
    while (off > 0) {
        const std::size_t want = off < skip.size() ? off : skip.size();
        const std::size_t n = enc.read({skip.data(), want});
        if (n == 0) return 0;
        off -= std::uint32_t(n);
    }
    return enc.read(out);
}

std::uint32_t save_now(std::uint32_t run_id, std::uint16_t step) {
    if (!g_st.held || g_rec.state() != State::Frozen) return 0;
    return save_frozen(run_id, step);
}

std::size_t list_stored(std::span<Meta> out) { return store().list(out); }
bool find_stored(std::uint32_t run_id, std::uint16_t step, Meta& m) { return store().find(run_id, step, m); }
bool get_stored(std::uint32_t seq, Meta& m) { return store().get(seq, m); }
std::size_t read_stored(std::uint32_t seq, std::uint32_t off, std::span<std::uint8_t> out) {
    std::size_t n = 0;
    if (store().read(seq, off, out, n) != Err::Ok) return 0;
    return n;
}
void clear_stored() { store().clear(); }

}  // namespace k2::transcap
