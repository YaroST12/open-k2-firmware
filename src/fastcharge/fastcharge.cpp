// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/log.hpp"
#include "k2/fastcharge/fastcharge.hpp"

#include "k2/drivers/adc.hpp"
#include "k2/drivers/dpdm.hpp"
#include "k2/fastcharge/dpsniff.hpp"
#include "k2/fastcharge/fctrig.hpp"
#include "k2/pd/link.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/usb.hpp"

namespace k2::fastcharge {

namespace {
// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    bool handshake_seen = false;
    bool dcp_done = false;        // the check ran for this attach
    bool dcp_proof = false;       // it found D- following D+: a real short
    int dcp_ref_dm_mv = 0;        // D- in the Ref step
    int ring_skip = 0;            // polls to keep out of the ring after the probe (the averaged ADC reading lags)
    Protocol verdict = Protocol::Pending;
    Protocol lines = Protocol::Pending;   // the pair alone, see lines()
    DcpCheck dcp_result = DcpCheck::Invalid;   // the last verdict (dcp_lines)
    SagGuard sag{};   // holds the last verdict through an output sag or cut (see SagGuard)
    // Active DCP check (see dcp_check_result): once per attach, only for a quiet pair. The check plays the three
    // dpdm::kDcpProbe steps one per poll (about 60 ms in all): Clear, Ref (D- read on the next poll as the reference),
    // Pull (D- read on the next poll as the probed level), then restores the passive idle; nothing waits in a loop.
    std::size_t dcp_step = 0;     // probe steps applied so far; 0 = no check running
    Ring ring{};
};
constinit ModuleState g_st;
// Any D+/D- handshake pattern seen since the current source attached (the ring is cleared when VBUS
// drops below presence, so the ring's lifetime is the attach). Fed to classify() as cc_attach_quiet.


void dcp_reset() {
    if (g_st.dcp_step) dpdm::dcp_probe_end(g_st.dcp_step - 1);
    g_st.dcp_step = 0;
    g_st.dcp_done = g_st.dcp_proof = false;
    g_st.dcp_result = DcpCheck::Invalid;
    g_st.ring_skip = 0;
}

bool engine_idle() {
    return fctrig::status().state == fctrig::State::Idle && !fctrig::scan_running() && !fctrig::ufcs_probe_running() &&
           !dpdm::reset_busy() && !fctrig::ufcs_exiting() && !fctrig::biased() && !dpsniff::armed() && !fctrig::svooc_running();
}

void dcp_abort(bool have, bool idle, bool ours) {
    if (ours) dpdm::dcp_probe_end(g_st.dcp_step - 1);
    g_st.dcp_step = 0;
    g_st.ring_skip = 2;
    K2LOG("[FC] dcp check aborted have=%d idle=%d ours=%d", have, idle, ours);
}

// One poll of a running check: read D- from the newest sweeps, then apply the next step, or restore the passive
// idle and decide after the last one. The probe's samples stay out of the ring, and so do the next two after it
// (the averaged ADC reading still holds the driven level).
void dcp_advance() {
    g_st.dcp_done = true;
    std::int32_t dp = 0, dm = 0;
    const bool have = adc::latest_dpdm(dp, dm);
    const bool idle = engine_idle();
    const std::size_t last = g_st.dcp_step - 1;
    const bool ours = dpdm::drive() == dpdm::kDcpProbe[last];   // false when another owner rewrote the lines meanwhile
    if (!have || !idle || !ours) return dcp_abort(have, idle, ours);
    if (last == 1) g_st.dcp_ref_dm_mv = dm;                         // D- in the Ref step
    if (g_st.dcp_step < dpdm::kDcpProbe.size()) {
        dpdm::dcp_probe_step(g_st.dcp_step);
        g_st.dcp_step++;
        return;
    }
    dpdm::dcp_probe_end(last);
    g_st.dcp_step = 0;
    g_st.ring_skip = 2;
    const DcpCheck r = dcp_check_result(g_st.dcp_ref_dm_mv, dm);
    g_st.dcp_proof = r == DcpCheck::Shorted;
    g_st.dcp_result = r;
    K2LOG("[FC] dcp check dm_ref=%d dm_pulled=%d dp_pulled=%d result=%d (0 invalid, 1 open, 2 short)",
          static_cast<int>(g_st.dcp_ref_dm_mv), static_cast<int>(dm), static_cast<int>(dp), static_cast<int>(r));
}

// First step: when every gate holds, apply the Clear step and let the next polls run the rest.
void dcp_begin(const Ring& ring, int vbus_mv, const link::Probe& probe, bool cc_source_no_pd) {
    DcpCheckGate g;
    g.vbus_mv = vbus_mv;
    g.not_inline = link::inline_now() == link::Reason::None;
    g.pd_seen = probe.pd_active;
    g.pd_likely = link::pd_likely(probe);
    g.cc_source_no_pd = cc_source_no_pd;
    g.engine_idle = engine_idle();
    g.lines_free = dpdm::mismatch(dpdm::drive()) == 0;
    g.done_this_attach = g_st.dcp_done;
    if (!dcp_check_allowed(g, ring)) return;
    if (dpdm::dcp_probe_step(0)) g_st.dcp_step = 1;
}

// Inline VOOC monitor (dpsniff): the lines float while a far sink draws through the K2 (with or without a PD contract)
// and no engine, scan, probe, DCP check or reset hold owns them. A Black Box arm is passive too and does not stop it.
void monitor() {
    const bool lines_free = fctrig::status().state == fctrig::State::Idle && !fctrig::scan_running() &&
                            !fctrig::ufcs_probe_running() && !dpdm::reset_busy() && g_st.dcp_step == 0 &&
                            !fctrig::svooc_running();
    dpsniff::monitor_poll(vooc::monitor_wanted(dpsniff::monitor_enabled(), link::far_sink_now(), lines_free), lines_free);
}
}  // namespace

unsigned log_idle() {
    const dpdm::Pair d = dpdm::drive();
    const unsigned bad = dpdm::mismatch(d);
    K2LOG("[FC] idle dp=%s dm=%s mismatch=0x%X", dpdm::name(d.dp), dpdm::name(d.dm), bad);
    return bad;
}

unsigned init() {
    const unsigned bad = log_idle();
    g_st.ring.clear();
    g_st.verdict = g_st.lines = Protocol::Pending;
    g_st.handshake_seen = false;
    g_st.sag.reset();
    dcp_reset();
    return bad;
}

void poll() {
    const auto line = adc::read();
    const auto pwr = power::read();
    const int vbus = pwr ? pwr->vbus_mv : 0;
    if (!line) {
        dcp_reset();   // the ADC lost the lines (another driver owns them): never leave a probe level behind
        g_st.sag.reset();
        g_st.verdict = g_st.lines = vbus < 4000 ? Protocol::NoInput : Protocol::Pending;
        monitor();
        return;
    }
    const link::Probe probe = link::probe_now();
    // CC attached with no decoded Source_Capabilities is a default-USB data host (Rp on CC):
    // its D+/D- pair carries data, so the classifier must not read a charger handshake into it.
    const bool cc_source_no_pd = probe.cc_active && !probe.pd_active;
    // The inline VOOC monitor owns the lines (Sniff inputs, a data device inline): their levels are no handshake, so they neither fill the
    // window nor set the latch, and the window starts fresh when the monitor lets go.
    const bool floating = dpsniff::monitoring();
    if (vbus < 4000) {   // a new source starts a fresh window
        g_st.ring.clear();
        g_st.handshake_seen = false;
        dcp_reset();
    } else if (floating) {
        g_st.ring.clear();
    } else {
        bool skip = false;                    // the probe's own samples are not the source's lines
        if (g_st.dcp_step) { dcp_advance(); skip = true; }
        else if (g_st.ring_skip > 0) { g_st.ring_skip--; skip = true; }
        if (!skip) {
            g_st.ring.push(line->dp_mv, line->dm_mv);
            g_st.handshake_seen = update_handshake_latch(g_st.handshake_seen, g_st.ring, line->dp_mv, line->dm_mv);
            dcp_begin(g_st.ring, vbus, probe, cc_source_no_pd);
        }
    }
    // A sagging or cut output drags the lines with it: the guard holds the last verdict until the supply and the window
    // are good again (hardware 2026-11-11: APPLE 2.4A -> USB DATA -> NO INPUT on a port that cuts VBUS every ~6.5 s).
    const bool pd_likely = link::pd_likely(probe);
    g_st.verdict = g_st.sag.apply(classify(g_st.ring, line->dp_mv, line->dm_mv, vbus, probe.pd_active, pd_likely,
                                     cc_source_no_pd, !g_st.handshake_seen, g_st.dcp_proof, floating),
                            vbus, equal_pair_moving(g_st.ring));
    // PD stops classify() before it reads the pair: ask again with PD left out for what the pair itself carries.
    g_st.lines = probe.pd_active || pd_likely ? classify(g_st.ring, line->dp_mv, line->dm_mv, vbus, false, false, cc_source_no_pd,
                                                      !g_st.handshake_seen, g_st.dcp_proof, floating)
                                           : g_st.verdict;
    monitor();
}

Protocol read() { return g_st.verdict; }

Protocol lines() { return g_st.lines; }

Protocol label() { return report_label(g_st.verdict, dpsniff::monitor_live().seen); }

vooc::Live vooc_live() { return dpsniff::monitor_live(); }

DcpCheck dcp_lines() { return g_st.dcp_result; }

}  // namespace k2::fastcharge
