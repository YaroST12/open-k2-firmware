// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Rd comeback on the real hardware, see k2/core/rd_comeback.hpp.
#include "k2/core/rd_comeback.hpp"

#include "k2/chargertest/session_store.hpp"
#include "k2/core/storage.hpp"
#include "k2/core/log.hpp"
#include "k2/core/rescan_bridge.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/pd/emk_quirk.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/emlib.hpp"
#include "k2/pd/emrec.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/core/strpack.hpp"

namespace k2::rdcomeback {
namespace {

using rdintent::Intent;
using rdintent::IntentKind;


// The SRAM retention probe (BootLook::sram_words): a fixed pattern in .noinit, counted and rewritten at the top of every begin().
__attribute__((section(".noinit"), used)) std::uint32_t g_probe[kProbeWords];
constexpr std::uint32_t probe_word(std::size_t i) { return 0x6B32A55Au ^ (static_cast<std::uint32_t>(i) * 0x9E3779B1u); }
// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    bool pending = false;          // comeback boot, no verdict yet
    bool vouched = false;          // the judge vouched for this comeback (caps seen in time)
    bool spoof = false;            // arm() armed the recorded identity
    bool rp_seen = false;
    bool dirty = false;            // the follower's record is not on the volume yet
    std::uint32_t rp_look = 0;
    BootLook look{};
    Intent found{};                  // what begin() read (None unless this boot is a comeback)
    rdintent::Follower follower{};
    ctcable::Choice run_cable{};
};
constinit ModuleState g_st;

std::uint8_t probe_take() {
    std::uint8_t n = 0;
    for (std::size_t i = 0; i < kProbeWords; i++) {
        if (g_probe[i] == probe_word(i)) n++;
        g_probe[i] = probe_word(i);
    }
    return n;
}

// One owner for every write of /rd.rec.
bool save_marker(const Intent& in) { return rdintent::save(fs::instance(), in); }

constexpr std::uint32_t kQuietMs = 300;      // PD link quiet before a flash write (as the black box persister)
constexpr std::uint32_t kRpLookEveryMs = 50; // the Rp comparator look is a few I2C transactions: not on every pass


const char* kind_name(IntentKind k) {
    return k == IntentKind::Session ? K2_P("session")
         : k == IntentKind::Reattach ? K2_P("reattach")
         : k == IntentKind::Rescan ? K2_P("rescan")
         : k == IntentKind::EmarkerRead ? K2_P("emarker")
         : "none";
}

// The aux rail, once, before the Rd is decided: a USB host feeds it ~5 V, a comeback boot (powered through the charger's Rp by our own
// Rd) has it dead. Only called when a record exists. The ADC starts here (its init is idempotent) and the first full ring takes ~15 ms;
// no reading in 40 ms = unknown = not a host (the comeback is kept, as before).
bool host_powered_now() {
    if (!adc::init()) return false;
    const std::uint32_t t0 = systick::millis();
    while (systick::millis() - t0 < 40) {
        adc::poll();
        if (const auto r = adc::read()) return rdintent::host_powered(static_cast<int>(r->aux_mv));
    }
    return false;
}

void release() {
    g_st.pending = false;
    if (g_st.spoof) emk_spoof::disarm();
    g_st.spoof = false;
    fusb302::ra_set(false);
    fusb302::self_power_drop();
    save_marker({});
}

}  // namespace

// A recorded identity, armed like the cable dialog arms it (k2/ui/ui_cable_list.cpp arm()) but without the page.
[[gnu::noinline]] bool arm_identity(ctcable::Choice c) {
    c = ctcable::canonical(c);
    emlib::Entry e;
    emk_quirk::Quirks quirks;
    if (c.kind == ctcable::Kind::Builtin) {
        e.rec = emrec::builtin_cable(c.seq);
        emk_quirk::builtin_quirks(c.seq, quirks);
    } else if (!storage::lib_get(c.seq, e, quirks)) return false;
    return emk_spoof::arm(e.rec, quirks) == emk_spoof::Err::Ok;
}

bootmode::Mode begin(bootmode::Mode keys, bool warm) {
    g_st.look.sram_words = probe_take();
    if (!rdintent::reads_marker(keys, warm)) {
        if (!warm && bootmode::self_powered(keys)) {
            fs::Fs& f = fs::instance();
            if (f.mount() == fs::Err::Ok) {
                const Intent in = rdintent::load(f);
                if (in.kind == IntentKind::EmarkerRead) {
                    g_st.found = in;
                    g_st.vouched = true;
                    K2LOG("[RDI] key-mode boot consumes EmarkerRead marker\n");
                }
            }
        }
        return keys;
    }
    fs::Fs& f = fs::instance();
    if (f.mount() != fs::Err::Ok) return keys;   // never formats here: the ordinary init does, after the Rd is decided
    const Intent in = rdintent::load(f);
    g_st.look.looked = true;
    g_st.look.kind = in.kind;
    g_st.look.pin = in.pin;
    // The backup domain says whether this cold boot is the marker's comeback or a stale leftover: the session record the last boot
    // wrote survived this reset's dark (a charger's VBUS cut under a self-powered K2: a short dark). A bare unplug and a wait leave
    // the marker but not the backup registers, so that next plain boot stays passive - no Rd for whatever is on the port now
    // (hardware 2026-11-09, build b00178c). Until 1.0.0-524 the voucher was a .noinit SRAM canary, which read 0 after every reset:
    // .noinit then sat in the RAM the bootloader zeroes (below 0x20000660), so every comeback booted plain and stayed dead.
    // SRAM is lost over a power cut of 0.5 s (2026-12-12, sr=0 of 32 with .noinit above that range): the backup domain is the voucher.
    const bool canary = in.kind != IntentKind::None && session::backup_alive();
    if (in.kind != IntentKind::None && !canary)
        K2LOG("[RDI] record %s pin=%u ignored: the backup registers did not survive this boot (a stale record)\n", kind_name(in.kind),
              static_cast<unsigned>(in.pin));
    const bool host = in.kind != IntentKind::None && host_powered_now();
    g_st.look.canary = canary;
    g_st.look.host = host;
    K2LOG("[RDI] boot look: record %s pin=%u canary=%d host=%d sram=%u/%u\n", kind_name(in.kind), static_cast<unsigned>(in.pin),
          canary ? 1 : 0, host ? 1 : 0, static_cast<unsigned>(g_st.look.sram_words), static_cast<unsigned>(kProbeWords));
    if (host) K2LOG("[RDI] record %s pin=%u ignored: a USB host powers this boot (aux rail up), plain boot stays passive\n", kind_name(in.kind),
                    static_cast<unsigned>(in.pin));
    const bootmode::Mode mode = rdintent::boot_mode(keys, warm, in, host, canary);
    g_st.pending = mode != keys;
    if (g_st.pending) g_st.found = in;
    return mode;
}

bool pending() { return g_st.pending; }
const Intent& found() { return g_st.found; }
bool planned_reattach() { return rdintent::planned_reattach(g_st.found.kind); }

void early() {
    if (g_st.pending && g_st.found.cable.kind != ctcable::Kind::Off) fusb302::self_power_early_ra();
}

void arm() {
    if (!g_st.pending) return;
    K2LOG("[RDI] comeback boot: %s pin=%u cable=%u/%u\n", kind_name(g_st.found.kind), static_cast<unsigned>(g_st.found.pin),
          static_cast<unsigned>(g_st.found.cable.kind), static_cast<unsigned>(g_st.found.cable.seq));
    if (g_st.found.kind == IntentKind::EmarkerRead) {
        fusb302::arm_attach_sniff();
        return;
    }
    if (g_st.found.cable.kind == ctcable::Kind::Off) return;
    g_st.spoof = arm_identity(g_st.found.cable);
    if (g_st.spoof && fusb302::ra_set(true)) return;
    K2LOG("[RDI] identity not armed (spoof=%d); Rd kept, no Ra\n", g_st.spoof ? 1 : 0);
    if (g_st.spoof) emk_spoof::disarm();
    g_st.spoof = false;
    fusb302::ra_set(false);   // drops the early Ra too
}

bool judge_step(std::uint32_t ms) {
    if (!g_st.pending) return false;
    rdintent::Watch w;
    w.ms = ms;
    w.caps_seen = fusb302::sink_status().state != pd::SinkState::Idle;
    if (!w.caps_seen && ms >= rdintent::kNoRpMs && !g_st.rp_seen && ms - g_st.rp_look >= kRpLookEveryMs) {
        g_st.rp_look = ms;
        g_st.rp_seen = fusb302::rp_on_line();
    }
    w.rp_seen = g_st.rp_seen;
    switch (rdintent::judge(w)) {
    case rdintent::Verdict::Wait: return false;
    case rdintent::Verdict::Vouched:
        g_st.pending = false;
        g_st.vouched = true;
        K2LOG("[RDI] comeback vouched after %u ms (caps seen)\n", static_cast<unsigned>(ms));
        return false;
    case rdintent::Verdict::Release: break;
    }
    K2LOG("[RDI] comeback released after %u ms (%s): Rd, Ra, spoof and record dropped\n", static_cast<unsigned>(ms),
          g_st.rp_seen ? K2_P("no capabilities") : K2_P("no source"));
    release();
    return true;
}

void poll() {
    if (g_st.pending) return;
    const std::uint8_t pin = fusb302::pin_rd();
    rdintent::Follower::Sample s;
    s.pinned = pin == 1 || pin == 2;
    s.pin = s.pinned ? pin : 0;
    s.ready = fusb302::sink_status().state == pd::SinkState::Ready;
    s.host = usb::configured();
    s.sink_downstream = fusb302::sink_downstream();
    s.cable = g_st.run_cable;
    if (g_st.follower.update(s) == rdintent::Follower::Act::Apply) g_st.dirty = true;
    if (!g_st.dirty || pdtrace::since_activity_ms() < kQuietMs) return;
    g_st.dirty = false;
    const Intent& want = g_st.follower.wanted();
    const std::uint32_t t0 = systick::millis();
    const bool ok = save_marker(want);
    K2LOG("[RDI] marker %s: %s pin=%u cable=%u/%u (%s, %u ms)\n", want.kind == IntentKind::None ? K2_P("removed") : K2_P("written"),
          kind_name(want.kind), static_cast<unsigned>(want.pin), static_cast<unsigned>(want.cable.kind),
          static_cast<unsigned>(want.cable.seq), ok ? "ok" : K2_P("FAILED"), static_cast<unsigned>(systick::millis() - t0));
}

void set_run_cable(ctcable::Choice cable) { g_st.run_cable = cable; }

void drop_identity() {
    if (!g_st.spoof || g_st.found.kind == IntentKind::Rescan) return;   // a presented read's identity: the Link's read drops the Ra (Ui::present_poll)
    emk_spoof::disarm();
    g_st.spoof = false;
    fusb302::ra_set(false);
    K2LOG("[RDI] comeback identity dropped: no run took it over\n");
}

bool begin_reattach(ctcable::Choice cable) {
    const std::uint8_t pin = fusb302::pin_rd();
    if (pin != 2) return false;
    const Intent in{IntentKind::Reattach, pin, ctcable::canonical(cable)};
    if (!save_marker(in)) return false;
    return rdintent::load(fs::instance()) == in;
}

void end_reattach() {
    g_st.follower.forget();   // the volume holds the Reattach: the follower's next look writes the session over it
    g_st.dirty = false;
}

bool begin_rescan(ctcable::Choice cable) {
    const std::uint8_t pin = fusb302::pin_rd();
    if (pin != 1 && pin != 2) return false;
    const Intent in{IntentKind::Rescan, pin, ctcable::canonical(cable)};
    if (!save_marker(in)) return false;
    return rdintent::load(fs::instance()) == in;
}

const BootLook& boot_look() { return g_st.look; }

bool rescan_landing() { return rescanbridge::lands_on_page(g_st.found.kind, g_st.vouched ? rdintent::Verdict::Vouched : rdintent::Verdict::Wait); }

bool begin_emarker_read() {
    const std::uint8_t pin = fusb302::pin_rd();
    if (pin != 1 && pin != 2) return false;
    const Intent in{IntentKind::EmarkerRead, pin, {}};
    if (!save_marker(in)) return false;
    return rdintent::load(fs::instance()) == in;
}

bool emarker_landing() {
    return rescanbridge::lands_on_cable(g_st.found.kind, g_st.vouched ? rdintent::Verdict::Vouched : rdintent::Verdict::Wait);
}

}  // namespace k2::rdcomeback
