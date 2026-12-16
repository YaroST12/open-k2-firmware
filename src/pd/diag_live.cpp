// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Black Box diagnosis on the K2, see k2/pd/diag_live.hpp. Main loop only (pdtrace writes records there too).
#include "k2/pd/diag_live.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <new>

#include "k2/core/build_config.h"
#include "k2/core/storage.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/pd/pdtrace.hpp"
#if K2_TWIN
#include "k2/twin/twin.hpp"
#endif

namespace k2::pd::diag::live {

namespace {

// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays
// in .bss. The analyzer and the report are placement-constructed on first use.
struct ModuleState {
    std::uint32_t eval_ms = 0;
    std::uint32_t cursor = 0;
    bool an_inited = false;
    bool evaluated = false;
    bool have_cursor = false;
#if K2_TWIN
    bool hint_ok = false;
    bool twin_key_valid = false;
    std::uint16_t twin_key_n = 0, twin_vid = 0, twin_pid = 0;
#endif
    WindowAcc acc{};
#if K2_TWIN
    // The device twin matched to the shown session's sink identity, looked up once per (session, identity).
    TwinHint hint{};
    char hint_name[twin::kNameMax + 1]{};              // what hint.name / hint.pdos point at: only these fields of the twin are kept
    std::uint32_t hint_pdos[twin::kMaxSinkPdos]{};
#endif
    alignas(Analyzer) std::uint8_t an_raw[sizeof(Analyzer)]{};
    alignas(Report) std::uint8_t report_raw[sizeof(Report)]{};
};
constinit ModuleState g_st;

Analyzer& an() {
    if (!g_st.an_inited) {
        new (g_st.an_raw) Analyzer();
        g_st.an_inited = true;
    }
    return *std::launder(reinterpret_cast<Analyzer*>(g_st.an_raw));
}

// The ring's new records since the last call (8 KB: it never wraps between two main-loop passes). A frozen ring
// takes no records, so the diagnosis pauses with it.
void drain_ring() {
    const auto& ring = pdtrace::live_ring();
    if (!g_st.have_cursor) { g_st.cursor = ring.tail(); g_st.have_cursor = true; }
    std::array<std::uint8_t, 4 * pdtrace::kMaxRecord> buf;
    for (unsigned guard = 0; guard < 64 && g_st.cursor != ring.head(); guard++) {
        const auto r = ring.read(g_st.cursor, buf);
        if (r.bytes == 0 && r.next == g_st.cursor) break;
        an().feed({buf.data(), r.bytes});
        g_st.cursor = r.next;
    }
}

std::uint16_t clamp16(std::int32_t v) { return std::uint16_t(std::clamp<std::int32_t>(v, 0, 0xFFFF)); }
std::int16_t clamp_s16(std::int32_t v) { return std::int16_t(std::clamp<std::int32_t>(v, -32768, 32767)); }

#if K2_TWIN
// The full Twin record lives only in this frame; the hint keeps the name, the PDOs and the identity.
[[gnu::noinline]] bool find_twin(std::uint16_t vid, std::uint16_t pid) {
    std::array<std::uint8_t, twin::kCapacity> seqs{};
    const unsigned n = storage::twin_list(seqs);
    twin::Twin t{};
    for (unsigned i = 0; i < n; i++) {
        if (!storage::twin_get(seqs[i], t)) continue;
        if (t.vid != vid || t.pid != pid || t.num_pdos == 0) continue;
        std::copy(t.name.begin(), t.name.end(), g_st.hint_name);
        std::copy_n(t.pdos.begin(), t.num_pdos, g_st.hint_pdos);
        g_st.hint = TwinHint{};
        g_st.hint.name = g_st.hint_name;
        g_st.hint.pdos = std::span<const std::uint32_t>(g_st.hint_pdos, t.num_pdos);
        g_st.hint.host = (t.id_hi >> 8 & 1) != 0;   // ID Header bit 31: USB communications host
        g_st.hint.vid = t.vid;
        g_st.hint.pid = t.pid;
        return true;
    }
    return false;
}
#endif

const TwinHint* match_twin(const Session& s) {
#if !K2_TWIN
    (void)s;
    return nullptr;
#else
    if (s.snk_vid == 0) return nullptr;
    const std::uint16_t finished = an().finished();
    if (g_st.twin_key_valid && g_st.twin_key_n == finished && g_st.twin_vid == s.snk_vid && g_st.twin_pid == s.snk_pid)
        return g_st.hint_ok ? &g_st.hint : nullptr;
    g_st.twin_key_valid = true;
    g_st.twin_key_n = finished;
    g_st.twin_vid = s.snk_vid;
    g_st.twin_pid = s.snk_pid;
    g_st.hint_ok = false;
    g_st.hint_ok = find_twin(s.snk_vid, s.snk_pid);
    return g_st.hint_ok ? &g_st.hint : nullptr;
#endif
}

}  // namespace

void poll(std::uint32_t now_ms) {
    drain_ring();
    const std::uint32_t us = systick::micros();
    if (const auto m = power::read_raw()) {
        Window w;
        if (g_st.acc.add(now_ms, clamp16(m->vbus_mv), clamp_s16(m->current_ma), w)) an().power_window(us, w);
    }
    an().advance(us);
}

const Report& report() {
    const std::uint32_t now = systick::millis();
    if (!g_st.evaluated || now - g_st.eval_ms >= kRefreshMs) {
        const Session& s = an().shown();
        const TwinHint* hint = match_twin(s);
        if (!g_st.evaluated) {
            new (g_st.report_raw) Report(evaluate(s, hint, an().now_ms()));
            g_st.evaluated = true;
        } else {
            *std::launder(reinterpret_cast<Report*>(g_st.report_raw)) = evaluate(s, hint, an().now_ms());
        }
        g_st.eval_ms = now;
    }
    return *std::launder(reinterpret_cast<const Report*>(g_st.report_raw));
}

State state() {
    if (!g_st.an_inited) return State::None;
    if (an().current().open) return State::Open;
    return an().has_last() ? State::Last : State::None;
}

std::uint16_t sessions() { return g_st.an_inited ? an().finished() : 0; }

std::uint32_t session_ms() {
    if (!g_st.an_inited) return 0;
    const Session& s = an().shown();
    if (!s.open && !an().has_last()) return 0;
    return (s.open ? an().now_ms() : s.end_ms) - s.start_ms;
}

void verdict_text(std::span<char> out) {
    if (out.empty()) return;
    if (state() == State::None) {
        constexpr char kNone[] = "No PD session yet";   // k2-plain: memcpy copy
        const std::size_t n = std::min(out.size() - 1, sizeof kNone - 1);
        std::memcpy(out.data(), kNone, n);
        out[n] = 0;
        return;
    }
    verdict(report(), out);
}

}  // namespace k2::pd::diag::live
