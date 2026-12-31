// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the attach/detach state machine (k2::pd::Link): debounce, both detach
// triggers (VBUS below vSafe0V, CC lost), attach, the "waiting for source" window and the
// cable (e-marker) staleness that follows CC edges only.
#include "k2/pd/pd_link.hpp"
#include "k2/pd/pd_passive.hpp"
#include <cstring>
#include "test_util.h"

using namespace k2::pd;
using k2::raguard::WaitKind;

static LinkInput in(std::uint32_t t, std::int32_t vbus, std::uint8_t cc = 1, std::uint32_t rx = 1) {
    return {t, true, vbus, cc, rx};
}

static void test_boot_attached_and_stable() {
    Link l;
    l.update(in(0, 5000));
    l.update(in(1000, 5100));
    CHECK_EQ(l.attached(), 1);
    CHECK_EQ(l.charger_stale(), 0);
}

static void test_vbus_detach_debounce() {
    Link l;
    l.update(in(0, 5000));
    l.update(in(100, 0));
    l.update(in(400, 0));           // 300 ms low: not yet "more than 300"
    CHECK_EQ(l.attached(), 1);
    l.update(in(401, 0));
    CHECK_EQ(l.attached(), 0);
    CHECK_EQ(l.charger_stale(), 1);
    CHECK_EQ(l.detached_for_s(100 + 61000), 61);   // measured from the first low sample
}

static void test_vbus_glitch_ignored() {
    Link l;
    l.update(in(0, 5000));
    l.update(in(100, 300));
    l.update(in(250, 300));
    l.update(in(300, 5000));        // back above vSafe0V: timer resets
    l.update(in(500, 300));
    l.update(in(700, 300));         // only 200 ms low again
    CHECK_EQ(l.attached(), 1);
}

static void test_cc_detach_and_attach() {
    Link l;
    l.emarker_scanned(0);
    l.update(in(0, 5000));
    l.update(in(100, 5000, 0));
    l.update(in(401, 5000, 0));
    CHECK_EQ(l.attached(), 1);      // live 5V VBUS + cc==0 stays attached (USB-A / unloaded 56k Rp)
    CHECK_EQ(l.cable_stale(), 1);   // CC detach still marks the cable stale
    l.update(in(500, 3900, 0));     // dropping VBUS below kLegacyVbusMinMv with cc==0 detaches
    CHECK_EQ(l.attached(), 0);
    l.update(in(600, 5000, 2));     // CC back: attach at once
    CHECK_EQ(l.attached(), 1);
}

static void test_attach_threshold_and_hysteresis() {
    Link l;
    l.update(in(0, 0));
    l.update(in(400, 0));
    CHECK_EQ(l.attached(), 0);
    l.update(in(500, 2000, 0));     // between vSafe0V and vSafe5V min: still detached
    CHECK_EQ(l.attached(), 0);
    l.update(in(600, 4750, 0));
    CHECK_EQ(l.attached(), 1);
}

static void test_unknown_vbus_uses_cc_only() {
    Link l;
    l.update({0, false, 0, 1, 1});
    l.update({1000, false, 0, 1, 1});
    CHECK_EQ(l.attached(), 1);
    l.update({1100, false, 0, 0, 1});
    l.update({1500, false, 0, 0, 1});
    CHECK_EQ(l.attached(), 0);
}

static void test_waiting_until_new_caps() {
    Link l;
    l.update(in(0, 5000, 1, 7));
    l.update(in(100, 0, 1, 7));
    l.update(in(500, 0, 1, 7));
    CHECK_EQ(l.attached(), 0);
    CHECK_EQ(l.waiting(), 0);
    l.update(in(2000, 5000, 1, 7));
    CHECK_EQ(l.attached(), 1);
    CHECK_EQ(l.waiting(), 1);       // attached again, caps count unchanged
    CHECK_EQ(l.charger_stale(), 1); // old data stays marked
    CHECK_EQ(l.take_new_source(), 1);
    CHECK_EQ(l.take_new_source(), 0);
    l.update(in(2100, 5000, 1, 8)); // new Source_Capabilities
    CHECK_EQ(l.waiting(), 0);
    CHECK_EQ(l.charger_stale(), 0);
}

// A source that never sends Source_Capabilities (a plain Type-C 5 V port): "waiting" must end after
// kWaitingCapsMs, so the pages can fall through to the Type-C advertisement instead of waiting forever.
static void test_waiting_clears_on_timeout() {
    Link l;
    l.update(in(0, 5000, 1, 7));
    l.update(in(100, 0, 1, 7));
    l.update(in(500, 0, 1, 7));
    CHECK_EQ(l.attached(), 0);
    l.update(in(2000, 5000, 1, 7));                 // re-attach, caps count unchanged: waiting
    CHECK_EQ(l.attached(), 1);
    CHECK_EQ(l.waiting(), 1);
    l.update(in(2000 + kWaitingCapsMs, 5000, 1, 7));      // not yet "more than" the timeout
    CHECK_EQ(l.waiting(), 1);
    l.update(in(2000 + kWaitingCapsMs + 1, 5000, 1, 7));
    CHECK_EQ(l.waiting(), 0);                       // timeout: the source is not PD, show what is known
    CHECK_EQ(l.charger_stale(), 0);
    // Caps arriving still clears it early.
    Link m;
    m.update(in(0, 5000, 1, 7));
    m.update(in(100, 0, 1, 7));
    m.update(in(500, 0, 1, 7));
    m.update(in(2000, 5000, 1, 7));
    CHECK_EQ(m.waiting(), 1);
    m.update(in(3000, 5000, 1, 8));                 // new Source_Capabilities before the timeout
    CHECK_EQ(m.waiting(), 0);
    // A detach while waiting restarts the window on the next attach.
    Link n;
    n.update(in(0, 5000, 1, 7));
    n.update(in(100, 0, 1, 7));
    n.update(in(500, 0, 1, 7));
    n.update(in(2000, 5000, 1, 7));
    n.update(in(2000 + kWaitingCapsMs + 1, 5000, 1, 7));
    CHECK_EQ(n.waiting(), 0);
    n.update(in(9000, 0, 1, 7));
    n.update(in(9400, 0, 1, 7));
    CHECK_EQ(n.attached(), 0);
    n.update(in(10000, 5000, 1, 7));
    CHECK_EQ(n.waiting(), 1);                       // fresh attach: waiting again, full window
    n.update(in(10000 + kWaitingCapsMs, 5000, 1, 7));
    CHECK_EQ(n.waiting(), 1);
    n.update(in(10000 + kWaitingCapsMs + 1, 5000, 1, 7));
    CHECK_EQ(n.waiting(), 0);
}

static void test_cable_stale_on_cc_edge_only() {
    Link l;
    l.update(in(0, 5000));
    CHECK_EQ(l.cable_scanned(), 0);
    l.emarker_scanned(1000);
    CHECK_EQ(l.cable_scanned(), 1);
    CHECK_EQ(l.cable_age_s(66000), 65);
    // VBUS loss alone (CC still reads a line): the session ended, so the read is a past one, but not a swapped cable.
    l.update(in(2000, 0));
    l.update(in(2400, 0));
    CHECK_EQ(l.attached(), 0);
    CHECK_EQ(l.cable_stale(), 1);
    CHECK_EQ(l.cable_swapped(), 0);
    l.update(in(3000, 5000));
    CHECK_EQ(l.cable_stale(), 1);   // a re-attach is not a read
    l.emarker_scanned(3200);
    CHECK_EQ(l.cable_stale(), 0);
    // CC detach: the cable may have been swapped.
    l.update(in(4000, 5000, 0));
    l.update(in(4400, 5000, 0));
    CHECK_EQ(l.cable_stale(), 1);
    CHECK_EQ(l.cable_swapped(), 1);
    l.update(in(5000, 5000, 1));
    CHECK_EQ(l.cable_stale(), 1);   // attach alone does not clear it
    l.emarker_scanned(6000);
    CHECK_EQ(l.cable_stale(), 0);
    CHECK_EQ(l.cable_swapped(), 0);
}

// A re-read that heard nothing leaves the older read on screen: it is a past one until a read answers again.
static void test_failed_reread_marks_cable_stale() {
    Link l;
    l.update(in(0, 5000));
    l.emarker_scanned(1000);
    l.emarker_scanned(5000, false);
    CHECK_EQ(l.cable_stale(), 1);
    CHECK_EQ(l.cable_swapped(), 0);
    CHECK_EQ(l.cable_age_s(11000), 10);   // the shown read keeps its own age
    l.emarker_scanned(12000);
    CHECK_EQ(l.cable_stale(), 0);
    Link n;                               // nothing read before: a miss is still not a stale read
    n.emarker_scanned(1000, false);
    n.emarker_scanned(2000);
    CHECK_EQ(n.cable_stale(), 0);
}

// The presence check saw the bare cable leave: the shown read is a past one until a read answers again.
static void test_cable_gone_marks_cable_stale() {
    Link l;
    l.update(in(0, 0));
    l.emarker_scanned(1000);
    CHECK_EQ(l.cable_stale(), 0);
    l.cable_gone();
    CHECK_EQ(l.cable_stale(), 1);
    CHECK_EQ(l.cable_age_s(4000), 3);     // the shown read keeps its own age
    l.emarker_scanned(9000);
    CHECK_EQ(l.cable_stale(), 0);
    Link n;                               // nothing read: nothing to mark
    n.cable_gone();
    CHECK_EQ(n.cable_stale(), 0);
}

static LinkInput inl(std::uint32_t t, std::int32_t vbus, std::int32_t ma, std::uint32_t req = 0, bool own = false) {
    LinkInput i = in(t, vbus);
    i.current_known = true; i.current_ma = ma; i.requests = req; i.own_contract = own;
    return i;
}

static std::uint32_t latch_load(Link& l, std::uint32_t t0, std::int32_t vbus, std::int32_t ma, std::uint32_t req = 0,
                                std::uint8_t cc = 1, std::int32_t cc1_mv = -1, std::int32_t cc2_mv = -1) {
    LinkInput i = inl(t0, vbus, ma, req);
    i.cc = cc; i.cc1_mv = cc1_mv; i.cc2_mv = cc2_mv;
    l.update(i);
    return t0;
}

static void test_inline_by_current() {
    Link l;
    l.update(inl(0, 5000, 10));
    l.update(inl(100, 5000, 50));
    CHECK_EQ(l.inline_mode(), 0);       // 50 mA is not "more than 50"
    const std::uint32_t t = latch_load(l, 200, 5000, -51);
    CHECK_EQ(l.inline_mode(), 1);       // either direction
    l.update(inl(t + 100, 5000, 13));
    CHECK_EQ(l.inline_mode(), 1);       // sticky: an idle laptop draws ~13 mA
}

// No USB host: the K2 runs on the measured VBUS and its own ~60-100 mA flows through the shunt (USB-A port, hardware
// 2026-11-06). Up to the allowance that is not a sink; a real sink's draw on top of it still latches.
static void test_self_supply_is_not_a_load() {
    Link l;
    LinkInput i = inl(0, 5100, 95);
    i.self_supply_ma = kSelfSupplyAllowanceMa;
    l.update(i);
    i.now_ms = 100; i.current_ma = 120; l.update(i);
    CHECK_EQ(l.inline_mode(), 0);
    i.now_ms = 200; i.current_ma = kInlineCurrentMa + kSelfSupplyAllowanceMa + 1; l.update(i);
    CHECK_EQ(l.inline_mode(), 1);
    Link h;                               // with a USB host (HID power) the 50 mA rule is unchanged
    h.update(inl(0, 5100, 10));
    h.update(inl(100, 5100, 95));
    CHECK_EQ(h.inline_mode(), 1);
}

// The guard's own output feeds a load: no current latches, a far sink's Request still does.
static void test_own_output_is_not_a_far_sink() {
    Link l;
    LinkInput i = inl(0, 20000, 0, 0, true);
    i.self_supply_ma = kOwnOutputMa;
    l.update(i);
    i.now_ms = 100; i.current_ma = 5000; l.update(i);
    CHECK_EQ(l.inline_mode(), 0);
    i.now_ms = 200; i.requests = 1; l.update(i);
    CHECK_EQ(l.inline_mode(), 1);
    CHECK_EQ(int(l.inline_cause()), int(InlineCause::Request));
}

static void test_inline_by_foreign_request() {
    Link l;
    l.update(inl(0, 5000, 0, 0));
    CHECK_EQ(l.inline_mode(), 0);
    l.update(inl(100, 5000, 0, 1));
    CHECK_EQ(l.inline_mode(), 1);
}

// A foreign VBUS level or a rise the K2 did not cause is NOT evidence of a device behind the K2 any more (user decision 2026-11-15:
// "I'd only keep them when we are 100%, absolutely sure"). A charger that raises its own VBUS, a dock, a hub: none of it latches.
static void test_a_foreign_vbus_level_or_rise_never_latches() {
    Link l;
    for (std::uint32_t t = 0; t < 30000; t += 100) l.update(inl(t, 9000, 0, 0, false));
    CHECK_EQ(l.inline_mode(), 0);
    CHECK_EQ(int(l.inline_cause()), int(InlineCause::None));
    Link o;
    o.update(inl(0, 5000, 0, 0, true));
    o.update(inl(100, 9000, 0, 0, true));
    CHECK_EQ(o.inline_mode(), 0);
    Link m;                                  // a rise nobody on this side caused
    m.update(inl(0, 5000, 0, 0, false));
    m.update(inl(100, 20000, 0, 0, false));
    for (std::uint32_t t = 200; t < 30000; t += 100) m.update(inl(t, 20000, 0, 0, false));
    CHECK_EQ(m.inline_mode(), 0);
}

// Hardware 2026-11-07 (Xiaomi 20K, SCP row after FCP 5/9/12 V): the SCP engine ran its handshake at 5 V, gave up
// (abort -> reset_bus) and the charger answered the K2's own D+/D- release with a VBUS rise to 6.78 V a few ms
// later. By then fctrig was no longer Negotiating/Active (own_contract false), the rise counted as a foreign sink and
// latched inline: the whole run stopped "load attached" with IBUS 0 mA everywhere.
static void test_own_trigger_rise_after_the_trigger_ended_is_not_a_sink() {
    Link l;
    for (std::uint32_t t = 66000; t < 66600; t += 50) l.update(inl(t, 4965, 0, 0, false));    // row start, passive
    for (std::uint32_t t = 66600; t < 69600; t += 50)                                         // SCP engine negotiating
        l.update(inl(t, 4965, 0, 0, true));
    l.update(inl(69600, 4965, 0, 0, false));   // the engine aborted: no longer Negotiating or Active
    l.update(inl(69650, 6780, 0, 0, false));   // the charger's answer to the released lines
    CHECK_EQ(l.inline_mode(), 0);
    l.update(inl(70000, 6780, 0, 0, false));
    CHECK_EQ(l.inline_mode(), 0);
}

static void test_a_rise_long_after_the_own_trigger_does_not_latch_either() {
    Link l;
    l.update(inl(0, 5000, 0, 0, true));
    l.update(inl(100, 5000, 0, 0, true));
    l.update(inl(10000, 5000, 0, 0, false));
    l.update(inl(10100, 20000, 0, 0, false));
    l.update(inl(20000, 20000, 0, 0, false));
    CHECK_EQ(l.inline_mode(), 0);
    Link m;
    m.update(inl(0, 5000, 0, 0, false));
    m.update(inl(10, 9000, 0, 0, false));
    CHECK_EQ(m.inline_mode(), 0);
    latch_load(m, 20, 9000, 400);            // the same link, a load: now it is certain
    CHECK_EQ(m.inline_mode(), 1);
    CHECK_EQ(int(m.inline_cause()), int(InlineCause::Load));
}

static void test_inline_by_request_then_vbus() {
    Link l;
    l.update(inl(0, 5000, 0, 0));
    l.update(inl(100, 5000, 0, 1));     // a Request nobody here sent
    l.update(inl(200, 9000, 0, 1));
    CHECK_EQ(l.inline_mode(), 1);
}

static void test_inline_clears_when_idle() {
    Link l;
    const std::uint32_t t = latch_load(l, 0, 5000, 2000, 1);
    CHECK_EQ(l.inline_mode(), 1);
    l.update(inl(t + 100, 5000, 0, 1));     // load gone: 0 mA, no new Request
    l.update(inl(t + kInlineQuietMs - 500, 5000, 0, 1));
    CHECK_EQ(l.inline_mode(), 1);       // not yet quiet for the whole window
    l.update(inl(t + kInlineQuietMs + 1100, 5000, 0, 1));
    CHECK_EQ(l.inline_mode(), 0);       // idle for the whole window: restored without a detach
    CHECK_EQ(l.attached(), 1);
    l.update(inl(t + kInlineQuietMs + 1200, 5000, 0, 1));
    CHECK_EQ(l.inline_mode(), 0);       // the old Request count must not re-latch
}

// The sink that was inline is gone while the charger stays: its last Request is a past one until a sink asks again or a new
// source attaches.
// The sink leaves while the charger stays: a cable read during that inline session is a past one; a read from before is not.
static void test_sink_left_stales_a_cable_read_inline() {
    Link l;
    const std::uint32_t t = latch_load(l, 0, 5000, 2000, 1);
    l.emarker_scanned(t + 50);
    l.update(inl(t + 100, 5000, 0, 1));
    l.update(inl(t + kInlineQuietMs + 1100, 5000, 0, 1));
    CHECK_EQ(l.sink_left(), 1);
    CHECK_EQ(l.cable_stale(), 1);
    CHECK_EQ(l.cable_swapped(), 0);
    Link m;
    m.update(inl(0, 5000, 0, 0));
    m.emarker_scanned(50);                // the charger's own read, nothing inline
    const std::uint32_t u = latch_load(m, 100, 5000, 2000, 1);
    m.update(inl(u + 100, 5000, 0, 1));
    m.update(inl(u + kInlineQuietMs + 1100, 5000, 0, 1));
    CHECK_EQ(m.sink_left(), 1);
    CHECK_EQ(m.cable_stale(), 0);
}

static void test_sink_left_marks_the_last_request_past() {
    Link l;
    CHECK_EQ(l.sink_left(), 0);
    const std::uint32_t t = latch_load(l, 0, 5000, 2000, 1);
    CHECK_EQ(l.sink_left(), 0);               // latched: the Request is live
    l.update(inl(t + 100, 5000, 0, 1));
    l.update(inl(t + kInlineQuietMs + 1100, 5000, 0, 1));
    CHECK_EQ(l.inline_mode(), 0);
    CHECK_EQ(l.sink_left(), 1);
    l.update(inl(t + kInlineQuietMs + 1200, 5000, 2000, 1));   // a load again: a sink is back
    CHECK_EQ(l.inline_mode(), 1);
    CHECK_EQ(l.sink_left(), 0);
    l.update(inl(t + 2 * kInlineQuietMs + 3000, 5000, 0, 1));
    l.update(inl(t + 3 * kInlineQuietMs + 5000, 5000, 0, 1));
    CHECK_EQ(l.sink_left(), 1);
    const std::uint32_t d = t + 3 * kInlineQuietMs + 6000;
    l.update(in(d, 5000, 0));                 // the charger goes: CC lost, then back
    l.update(in(d + 400, 5000, 0));
    l.update(in(d + 1000, 5000, 1));
    CHECK_EQ(l.attached(), 1);
    CHECK_EQ(l.sink_left(), 0);               // a new session starts with no past sink
}

// A flip back to "standalone" needs proof, not a missed sample: a phone that sips less than 50 mA for a few seconds (full battery,
// screen off) is still a phone. Hardware 2026-11-09: 2 s of quiet was enough to put the K2's Rd back on a hub - K2 - phone chain.
static void test_a_short_lull_is_not_proof_of_a_standalone_k2() {
    Link l;
    const std::uint32_t t = latch_load(l, 0, 5000, 900, 1);
    CHECK_EQ(l.inline_mode(), 1);
    l.update(inl(t + 100, 5000, 20, 1));
    l.update(inl(t + kInlineQuietMs - 500, 5000, 20, 1));   // just under kInlineQuietMs below 50 mA
    CHECK_EQ(l.inline_mode(), 1);
    l.update(inl(t + kInlineQuietMs - 400, 5000, 900, 1));  // the phone draws again: the window restarts
    l.update(inl(t + kInlineQuietMs - 300, 5000, 20, 1));
    l.update(inl(t + kInlineQuietMs - 300 + kInlineQuietMs - 100, 5000, 20, 1));
    CHECK_EQ(l.inline_mode(), 1);
}

// The inline state outlives a VBUS collapse: the hub or the charger dropping VBUS for a moment (Rd off, a swap, a re-negotiation)
// is not the sink leaving. Before this the latch cleared on every detach and re-applied the K2's Rd, which made the next
// attach a K2 sink again: the flap loop of the 2026-11-09 capture (inline yes / no every 0.5 s, 181502..183788 ms).
static void test_inline_survives_a_vbus_collapse_and_the_reattach() {
    Link l;
    const std::uint32_t t = latch_load(l, 0, 5000, 900, 3);
    CHECK_EQ(l.inline_mode(), 1);
    l.update(inl(t + 100, 0, 0, 3));
    l.update(inl(t + 500, 0, 0, 3));
    CHECK_EQ(l.attached(), 0);
    CHECK_EQ(l.inline_mode(), 1);       // detached for a moment: still possibly inline
    l.update(inl(t + 1500, 0, 0, 3));
    CHECK_EQ(l.inline_mode(), 1);
    l.update(inl(t + 2000, 5000, 0, 3));    // back, no load yet, the old Request count must not matter
    CHECK_EQ(l.attached(), 1);
    CHECK_EQ(l.inline_mode(), 1);
    l.update(inl(t + 2000 + kInlineQuietMs - 500, 5000, 0, 3));   // the quiet window starts at the re-attach, not at the old load
    CHECK_EQ(l.inline_mode(), 1);
}

// Gone for real: nothing came back for kInlineHoldMs, the next attach starts from "standalone".
static void test_inline_clears_after_a_long_detach() {
    Link l;
    const std::uint32_t t = latch_load(l, 0, 5000, 900, 3);
    l.update(inl(t + 100, 0, 0, 3));
    l.update(inl(t + 500, 0, 0, 3));
    CHECK_EQ(l.attached(), 0);
    l.update(inl(t + 100 + kInlineHoldMs - 100, 0, 0, 3));
    CHECK_EQ(l.inline_mode(), 1);
    l.update(inl(t + 100 + kInlineHoldMs + 100, 0, 0, 3));
    CHECK_EQ(l.inline_mode(), 0);
    l.update(inl(t + 100 + kInlineHoldMs + 2000, 5000, 0, 3));
    CHECK_EQ(l.inline_mode(), 0);       // the old Request count must not re-trigger
}

static void test_inline_stays_while_active() {
    Link l;
    const std::uint32_t t0 = latch_load(l, 0, 5000, 2000, 1);
    for (std::uint32_t t = t0 + 100; t < t0 + 6000; t += 100) l.update(inl(t, 5000, (t / 100) % 2 ? 0 : 80, 1));
    CHECK_EQ(l.inline_mode(), 1);       // current above 50 mA every 200 ms keeps the window open
    l.update(inl(t0 + 6100, 5000, 0, 2));    // a fresh Request restarts it too
    l.update(inl(t0 + 6100 + kInlineQuietMs - 1000, 5000, 0, 2));
    CHECK_EQ(l.inline_mode(), 1);
    l.update(inl(t0 + 6100 + kInlineQuietMs + 100, 5000, 0, 2));
    CHECK_EQ(l.inline_mode(), 0);
}

// Dock (20 V) - K2 - laptop, captured 2026-11-09: the K2 boots into a live contract and nothing flows that it could measure as a
// load (the laptop is full), nobody sends a Request, VBUS never rises. Since 2026-11-15 (user decision: keep the latch only on
// evidence that is 100 % certain) that silent link no longer latches: a K2 inserted into a live but silent link is not protected
// until a load or a sink's Request shows. The moment one does, the latch is back and says why.
static void test_a_boot_into_a_silent_live_contract_does_not_latch_until_traffic() {
    Link l;
    for (std::uint32_t t = 0; t <= 60000; t += 100) l.update(inl(t, 20190, 0, 0, false));
    CHECK_EQ(l.inline_mode(), 0);
    CHECK_EQ(int(l.inline_cause()), int(InlineCause::None));
    latch_load(l, 60100, 20190, 600);                     // the laptop draws
    CHECK_EQ(l.inline_mode(), 1);
    CHECK_EQ(int(l.inline_cause()), int(InlineCause::Load));
    Link r;
    for (std::uint32_t t = 0; t <= 5000; t += 100) r.update(inl(t, 20190, 0, 0, false));
    r.update(inl(5100, 20190, 0, 1, false));              // a Request nobody here sent
    CHECK_EQ(r.inline_mode(), 1);
    CHECK_EQ(int(r.inline_cause()), int(InlineCause::Request));
}

static void test_a_voltage_the_k2_set_itself_is_never_foreign() {
    Link l;
    for (std::uint32_t t = 0; t < 3000; t += 100) l.update(inl(t, 5000, 0, 0, true));
    for (std::uint32_t t = 3000; t < 9000; t += 100) l.update(inl(t, 9000, 0, 0, true));      // the K2's own contract
    for (std::uint32_t t = 9000; t < 40000; t += 100) l.update(inl(t, 9000, 0, 0, false));    // the trigger ended, the charger stays
    CHECK_EQ(l.inline_mode(), 0);
    Link o;                                                // an own contract right now: never a sink
    for (std::uint32_t t = 0; t < 20000; t += 100) o.update(inl(t, 20000, 0, 0, true));
    CHECK_EQ(o.inline_mode(), 0);
}

// A sink's Rd on a CC line while the K2 itself presents none and has no contract (a phone or laptop on the far side) is no longer
// a latch: hardware 2026-11-15 read ~1.75 V on CC2 of a USB-A charger with nothing plugged in (CUKTECH USB-A port, through
// every no-load cut), so a CC level proves nothing. The levels still reach the Link for the waiting classifier; the latch ignores them.
static void test_a_sink_band_cc_level_never_latches() {
    Link l;
    for (std::uint32_t t = 0; t < 60000; t += 100) {
        LinkInput i = inl(t, 5000, 0, 0, false);
        i.cc = 2;
        i.cc1_mv = 3300;
        i.cc2_mv = 1750;                                   // the phantom
        i.passive = true;
        l.update(i);
    }
    CHECK_EQ(l.inline_mode(), 0);
    CHECK_EQ(int(l.inline_cause()), int(InlineCause::None));
}

// A phone ALONE on the port (dual-role, no charger, VBUS dark): its toggling Rp reads as a sink's Rd part of the time and the
// raw VBUS sample spikes now and then, so the Link never sees 300 ms of continuous dark and stays attached (coordinator,
// 2026-11-10: "inline: True" for minutes with active_cc 2 and no VBUS). A sink's Rd with no VBUS ever up is no contract: it must
// neither latch the inline state nor hold a latched one (it blocked the idle wake's dark-attach release, which needs the K2
// not to be inline).
static LinkInput pixel_alone(std::uint32_t t) {
    LinkInput i = inl(t, (t / 20) % 10 == 0 ? 900 : 0, 0, 0, false);   // a spike every 200 ms: no 300 ms of continuous dark
    i.cc = 2;                                                           // the stale passive attach
    i.cc2_mv = 1750;                                                    // the Rd-like level (steady in this model: the worst case)
    return i;
}

static void test_a_dark_phone_alone_never_holds_the_inline_latch() {
    Link l;
    for (std::uint32_t t = 0; t < 60000; t += 20) l.update(pixel_alone(t));
    CHECK_EQ(l.attached(), 1);        // the premise: the spikes keep the Link attached
    CHECK_EQ(l.inline_mode(), 0);     // a sink's Rd with no VBUS in sight is not a contract

    Link k;                           // a load latch from the charger it was plugged into earlier, then the charger leaves
    for (std::uint32_t t = 0; t < 4000; t += 20) {
        LinkInput i = inl(t, 5000, 400, 0, false);
        i.cc = 2;
        k.update(i);
    }
    CHECK_EQ(k.inline_mode(), 1);     // a load: the latch is right while the contract lives
    for (std::uint32_t t = 4000; t < 4000 + 3000 + kInlineQuietMs + 1000; t += 20) k.update(pixel_alone(t));
    CHECK_EQ(k.inline_mode(), 0);     // the charger is gone: the dark evidence stops holding it
}

// 5 V alone (a hub or a plain charger, nobody behind the K2) never latches.
static void test_five_volts_alone_is_a_standalone_k2() {
    Link l;
    for (std::uint32_t t = 0; t < 30000; t += 100) l.update(inl(t, 5120, 10, 0, false));
    CHECK_EQ(l.inline_mode(), 0);
}

static void test_force() {
    Link l;
    l.force_detached(1000);
    CHECK_EQ(l.attached(), 0);
    CHECK_EQ(l.detached_for_s(4000), 3);
    l.force_attached(5000);
    CHECK_EQ(l.attached(), 1);
    // A forced state holds against the real inputs until they change meaning: fake PDOs count
    // as attached, so a low VBUS sample must not detach a forced attach.
    l.update(in(5100, 0));
    l.update(in(6000, 0));
    CHECK_EQ(l.attached(), 1);
}

static void test_format_ago() {
    char b[16];
    format_ago(5, b, sizeof b);      CHECK_STR(b, "5s");
    format_ago(83, b, sizeof b);     CHECK_STR(b, "1m 23s");
    format_ago(3599, b, sizeof b);   CHECK_STR(b, "59m 59s");
    format_ago(3720, b, sizeof b);   CHECK_STR(b, "1h 02m");
    format_ago(400000, b, sizeof b); CHECK_STR(b, "99h+");
}

// The waiting classifier through the Link input: the Rp trace is fed only while passive, and VBUS up voids it.
static LinkInput win(std::uint32_t t, std::int32_t cc1, std::int32_t cc2, bool passive, std::int32_t vbus = 0) {
    LinkInput in = LinkInput{};
    in.now_ms = t; in.vbus_known = true; in.vbus_mv = vbus; in.cc = 0; in.caps_rx = 0;
    in.cc1_mv = cc1; in.cc2_mv = cc2; in.passive = passive;
    return in;
}

static void test_wait_kind_steady_rp_is_charger_waiting() {
    Link l;
    for (std::uint32_t t = 0; t <= 1000; t += 20) l.update(win(t, 0, 2990, true));   // Rp on CC2 only, steady
    CHECK_EQ(int(l.wait_kind()), int(WaitKind::ChargerWaiting));
    CHECK_EQ(l.charger_waiting(), 1);
    l.update(win(1020, 0, 2990, true, 5000));   // VBUS up: a source is already attached, no verdict
    CHECK_EQ(int(l.wait_kind()), int(WaitKind::Unknown));
    CHECK_EQ(l.charger_waiting(), 0);
}

static void test_wait_kind_toggling_rp_is_dual_role() {
    Link l;
    for (std::uint32_t t = 0; t <= 1000; t += 20) l.update(win(t, 0, (t / 100) % 2 == 0 ? 3300 : 0, true));   // toggles every 100 ms
    CHECK_EQ(int(l.wait_kind()), int(WaitKind::DualRolePort));
    CHECK_EQ(l.charger_waiting(), 0);
}

static void test_wait_kind_no_rp_and_not_passive() {
    Link l;
    for (std::uint32_t t = 0; t <= 1000; t += 20) l.update(win(t, 0, 1707, true));   // idle CC2 only
    CHECK_EQ(int(l.wait_kind()), int(WaitKind::NoSource));
    for (std::uint32_t t = 1020; t <= 2000; t += 20) l.update(win(t, 3300, 3300, false));   // the K2 holds the lines (pinned boot)
    CHECK_EQ(int(l.wait_kind()), int(WaitKind::Unknown));   // not passive: the trace was dropped
    CHECK_EQ(l.charger_waiting(), 0);
}

// ---- the slow dual-role toggle under kRpMinMv (ROADMAP row A, handoff 2026-11-10d) ----
// A dual-role phone's Rp can be a current source that opens to only ~1.7 V on CC - under kRpMinMv, so the Rp
// presence trace reads NoSource - and toggles slowly (high ~550 ms, low ~400 ms, period ~1 s). Only a level
// that FALLS AND RISES again is a dual-role port. A steady level never is: the CC2 bias net's ~1.69 V with
// nothing attached must not read DualRolePort, and a steady 3.3 V Rp stays ChargerWaiting.
static void test_wait_kind_slow_low_toggle_is_dual_role() {
    Link l;
    for (std::uint32_t t = 0; t <= 4000; t += 20) {
        const std::uint32_t ph = t % 950;   // OnePlus-shaped: 1.7 V high ~550 ms, ~0.25 V low ~400 ms
        l.update(win(t, 0, ph < 550 ? 1700 : 250, true));
    }
    CHECK_EQ(int(l.wait_kind()), int(WaitKind::DualRolePort));
    CHECK_EQ(l.charger_waiting(), 0);
    // VBUS up voids the verdict as before
    l.update(win(4020, 0, 1700, true, 5000));
    CHECK_EQ(int(l.wait_kind()), int(WaitKind::Unknown));
}

static void test_wait_kind_steady_bias_never_dual_role() {
    Link l;
    for (std::uint32_t t = 0; t <= 4000; t += 20) l.update(win(t, 0, 1690, true));   // CC2 bias net, nothing attached
    CHECK_EQ(int(l.wait_kind()), int(WaitKind::NoSource));
    // one PLUS-coupled sag (a fall and a rise, once) is not a toggle either
    Link p;
    for (std::uint32_t t = 0; t <= 4000; t += 20) p.update(win(t, 0, (t > 2000 && t < 2200) ? 300 : 1690, true));
    CHECK_EQ(int(p.wait_kind()), int(WaitKind::NoSource));
    // not passive: the trace was dropped, no verdict
    Link h;
    for (std::uint32_t t = 0; t <= 4000; t += 20) {
        const std::uint32_t ph = t % 950;
        h.update(win(t, 0, ph < 550 ? 1700 : 250, false));
    }
    CHECK_EQ(int(h.wait_kind()), int(WaitKind::Unknown));
}

static void test_wait_kind_steady_rp_never_dual_role() {
    Link l;
    for (std::uint32_t t = 0; t <= 1000; t += 20) l.update(win(t, 3300, 3300, true));   // a charger's steady Rp
    CHECK_EQ(int(l.wait_kind()), int(WaitKind::ChargerWaiting));
}

// ---- identify_alone(): the link-state predicate for an active Identify of a device ALONE on the K2 ----
// ROADMAP "Sink Identify inline drops the phone from 9 V to 5 V", fix item (2) (k2/identify-alone): alone =
// not inline, VBUS dark, no source caps this attach, and the waiting classifier reads a dual-role port (an Rp
// that toggles every ~100 ms). A steady-Rp charger alone is ChargerWaiting there: Identify stays NoDevice /
// refused as before. Red first: the predicate does not exist yet.
static void test_identify_alone_predicate() {
    // a phone alone on the K2: not inline, VBUS dark, no caps this attach, dual-role port
    CHECK_EQ(int(identify_alone(false, true, 0, false, WaitKind::DualRolePort)), 1);
    CHECK_EQ(int(identify_alone(false, true, 700, false, WaitKind::DualRolePort)), 1);   // still under vSafe0V
    // inline: never (batch 2 refusal, unchanged)
    CHECK_EQ(int(identify_alone(true, true, 0, false, WaitKind::DualRolePort)), 0);
    // VBUS up (a charger powered the port, or the phone already sources 5 V after our Rd): not alone
    CHECK_EQ(int(identify_alone(false, true, 5000, false, WaitKind::DualRolePort)), 0);
    CHECK_EQ(int(identify_alone(false, true, 4750, true, WaitKind::DualRolePort)), 0);
    // source caps this attach: a charger announced itself; not alone
    CHECK_EQ(int(identify_alone(false, true, 0, true, WaitKind::DualRolePort)), 0);
    // a charger alone (steady Rp): ChargerWaiting, not a dual-role port -> NoDevice/refused as today
    CHECK_EQ(int(identify_alone(false, true, 0, false, WaitKind::ChargerWaiting)), 0);
    // nothing / not enough history: no verdict, no Identify
    CHECK_EQ(int(identify_alone(false, true, 0, false, WaitKind::NoSource)), 0);
    CHECK_EQ(int(identify_alone(false, true, 0, false, WaitKind::Unknown)), 0);
    // VBUS unknown (monitor offline): dark cannot be claimed
    CHECK_EQ(int(identify_alone(false, false, -1, false, WaitKind::DualRolePort)), 0);
}

// A phone alone powering the K2 (Pixel: 5 V 0.9 A, DRP + USB comms) is a device; a charger or a power bank is not.
static void test_source_is_device() {
    CHECK_EQ(int(source_is_device(false, true, 0x3601905Au)), 1);   // Pixel sourcing 5 V
    CHECK_EQ(int(source_is_device(true, true, 0x3601905Au)), 0);    // inline: the caps are a charger's on the far side
    CHECK_EQ(int(source_is_device(false, false, 0x3601905Au)), 0);  // no caps
    CHECK_EQ(int(source_is_device(false, true, 0x0A01912Cu)), 0);   // wall charger: neither bit
    CHECK_EQ(int(source_is_device(false, true, 0x2001912Cu)), 0);   // power bank: dual-role, no USB data
}

static void test_identify_alone_follows_the_link_verdict() {
    // a toggling Rp through the Link input (the phone's dual-role toggle), VBUS dark, passive, no caps:
    // the link's own verdict makes identify_alone true
    Link l;
    for (std::uint32_t t = 0; t <= 1000; t += 20) l.update(win(t, 0, (t / 100) % 2 == 0 ? 3300 : 0, true));
    CHECK_EQ(int(l.wait_kind()), int(WaitKind::DualRolePort));
    CHECK_EQ(int(identify_alone(l.inline_mode(), true, 0, false, l.wait_kind())), 1);
    // ... and a steady Rp (a charger waiting) makes it false
    Link c;
    for (std::uint32_t t = 0; t <= 1000; t += 20) c.update(win(t, 0, 2990, true));
    CHECK_EQ(int(c.wait_kind()), int(WaitKind::ChargerWaiting));
    CHECK_EQ(int(identify_alone(c.inline_mode(), true, 0, false, c.wait_kind())), 0);
}

// ---- crossed CC through the K2 (raguard::CrossTrace through the Link input) --------------------------
// Anker IQ4 -> cable -> K2 -> cable -> Pixel, VBUS dark: CC2 a steady ~0.5 V (Rp loaded by the cable's Ra), CC1 cycles
// 0 / 1.2 / 1.8 / 3.3 V (the phone's dual-role toggle). A charger alone or a phone alone must never read crossed.
using k2::raguard::CrossKind;

static std::int32_t rig_pixel(std::uint32_t t) {
    static const std::int32_t cyc[8] = {3300, 3300, 3300, 0, 0, 1200, 1800, 1800};
    return cyc[(t / 20) % 8];
}
static std::int32_t rig_loaded(std::uint32_t t) { return 480 + std::int32_t((t / 20) % 5) * 20; }

template <class F1, class F2>
static CrossKind cross_run(Link& l, std::uint32_t t0, std::uint32_t t1, F1 f1, F2 f2, bool passive = true, bool held = false,
                           std::int32_t vbus = 0) {
    for (std::uint32_t t = t0; t <= t1; t += 20) {
        LinkInput in = win(t, f1(t), f2(t), passive, vbus);
        in.line_held = held;
        l.update(in);
    }
    return l.cc_cross();
}

static void test_cc_cross_rig_reads_crossed_after_a_second() {
    Link l;
    CHECK_EQ(int(cross_run(l, 0, 800, rig_pixel, rig_loaded)), int(CrossKind::None));      // under a second of observation
    CHECK_EQ(int(cross_run(l, 820, 1400, rig_pixel, rig_loaded)), int(CrossKind::Crossed));
    CHECK_EQ(int(cross_run(l, 1420, 3000, rig_pixel, rig_loaded)), int(CrossKind::Crossed));   // and it holds
}

static void test_cc_cross_negatives_charger_alone_and_phone_alone() {
    const auto zero = [](std::uint32_t) { return 0; };
    const auto steady_rp = [](std::uint32_t) { return 3290; };
    const auto drp = [](std::uint32_t t) -> std::int32_t { return (t / 100) % 2 == 0 ? 3300 : 0; };
    Link charger;
    CHECK_EQ(int(cross_run(charger, 0, 3000, zero, steady_rp)), int(CrossKind::None));
    Link phone;
    CHECK_EQ(int(cross_run(phone, 0, 3000, zero, drp)), int(CrossKind::None));
    Link nothing;
    CHECK_EQ(int(cross_run(nothing, 0, 3000, zero, [](std::uint32_t) { return 1707; })), int(CrossKind::None));
}

static void test_cc_cross_case_3_is_a_hint() {
    Link l;
    CHECK_EQ(int(cross_run(l, 0, 1400, [](std::uint32_t) { return 0; }, rig_loaded)), int(CrossKind::Hint));
}

// Never while: the K2 holds a line (Rd / Ra / the Wake sleeping port), a sink is inline, a contract exists, VBUS is up.
static void test_cc_cross_gates() {
    Link held;
    CHECK_EQ(int(cross_run(held, 0, 3000, rig_pixel, rig_loaded, true, true)), int(CrossKind::None));   // the Wake hold
    Link active;
    CHECK_EQ(int(cross_run(active, 0, 3000, rig_pixel, rig_loaded, false)), int(CrossKind::None));      // not passive
    Link live;
    CHECK_EQ(int(cross_run(live, 0, 3000, rig_pixel, rig_loaded, true, false, 5000)), int(CrossKind::None));   // VBUS up
    Link l;
    CHECK_EQ(int(cross_run(l, 0, 1400, rig_pixel, rig_loaded)), int(CrossKind::Crossed));
    CHECK_EQ(int(cross_run(l, 1420, 1500, rig_pixel, rig_loaded, true, true)), int(CrossKind::None));   // a gate drops it at once
    CHECK_EQ(int(cross_run(l, 1520, 2300, rig_pixel, rig_loaded)), int(CrossKind::None));               // and the second starts over
    CHECK_EQ(int(cross_run(l, 2320, 3000, rig_pixel, rig_loaded)), int(CrossKind::Crossed));
    // A contract of the K2's own, or a latched inline sink.
    Link own;
    for (std::uint32_t t = 0; t <= 3000; t += 20) {
        LinkInput in = win(t, rig_pixel(t), rig_loaded(t), true);
        in.own_contract = true;
        own.update(in);
    }
    CHECK_EQ(int(own.cc_cross()), int(CrossKind::None));
    Link inl;
    for (std::uint32_t t = 0; t <= 3000; t += 20) {
        LinkInput in = win(t, rig_pixel(t), rig_loaded(t), true);
        in.current_known = true; in.current_ma = 500;   // a load: the inline latch
        inl.update(in);
    }
    CHECK_EQ(inl.inline_mode(), 1);
    CHECK_EQ(int(inl.cc_cross()), int(CrossKind::None));
}

// Pattern usb-a-no-load-auto-off (CUKTECH 120W USB-A port, K2 on HID power, 2026-11-11): with nothing drawing, the port cuts
// VBUS every ~6.5 s and switches it back on by itself. Through an A-to-C cable the CC Rp is fed from VBUS, so the line goes with
// it and every cut is a Link detach and a new attach. One cycle: kAoOnMs at 5.10 V, then a kAoCutMs cut below 4 V.
constexpr std::uint32_t kAoOnMs = 6000, kAoCutMs = 800, kAoPeriodMs = kAoOnMs + kAoCutMs;
static bool ao_cut(std::uint32_t t) { return t % kAoPeriodMs >= kAoOnMs; }
static LinkInput auto_off(std::uint32_t t, std::int32_t ma = 0, std::uint32_t req = 0) {
    LinkInput i = inl(t, ao_cut(t) ? 3900 : 5100, ma, req);
    i.cc = ao_cut(t) ? 0 : 2;
    return i;
}

// The ROADMAP bug: a latch held from a sink that has left (here a phone charged on the port, then unplugged) never cleared,
// because every cut restarted the 10 s quiet window and the port is never on for 10 s. The cut is neither proof nor evidence:
// the quiet window pauses through it and goes on counting after it, so 0 mA and no PD across the cuts clears the latch.
static void test_an_auto_off_port_clears_a_held_latch() {
    Link l;
    for (std::uint32_t t = 0; t < 3000; t += 20) l.update(inl(t, 5100, 500, 0));   // a phone charges (the port stays on)
    CHECK_EQ(l.inline_mode(), 1);
    const std::uint32_t t0 = 3000;   // the phone is unplugged: the port starts its no-load cycle
    for (std::uint32_t t = 0; t < 2 * kAoPeriodMs + 4000; t += 20) l.update(auto_off(t0 + t));
    CHECK_EQ(l.attached(), 1);
    CHECK_EQ(l.inline_mode(), 0);    // 10 s of attached quiet, gathered across the cuts
    for (std::uint32_t t = 2 * kAoPeriodMs + 4000; t < 10 * kAoPeriodMs; t += 20) l.update(auto_off(t0 + t));
    CHECK_EQ(l.inline_mode(), 0);    // and the cuts never latch it again
}

// The deep form of the cut: with no load the output decays slowly, and the Rp fed from it sweeps the sink band (0.8-2.2 V) for
// a couple of seconds on the way down while the line is still attached. A sink-band level read through a collapsing VBUS is the
// cable's own Rp, not a sink: it must not latch a standalone K2.
static LinkInput auto_off_decay(std::uint32_t t) {
    constexpr std::uint32_t kOn = 6000, kDecay = 2000, kDark = 800, kPeriod = kOn + kDecay + kDark;
    const std::uint32_t p = t % kPeriod;
    if (p < kOn) { LinkInput i = inl(t, 5100, 0); i.cc = 2; return i; }
    if (p < kOn + kDecay) {
        LinkInput i = inl(t, std::int32_t(3400 - (p - kOn) * 2200 / kDecay), 0);   // 3.4 V down to 1.2 V
        i.cc = 2;
        i.cc2_mv = 1750;
        return i;
    }
    LinkInput i = inl(t, 300, 0);
    i.cc = 0;
    return i;
}

static void test_an_auto_off_ports_collapsing_rp_is_not_a_sink() {
    Link l;
    for (std::uint32_t t = 0; t < 60000; t += 20) {
        l.update(auto_off_decay(t));
        if (l.inline_mode()) break;
    }
    CHECK_EQ(l.inline_mode(), 0);
}

// Guards on the same hiccuping port: a real sink behind the K2 keeps the latch, cut after cut.
static void test_a_sink_drawing_through_the_cuts_stays_inline() {
    for (const std::int32_t ma : {500, 80}) {   // a phone charging; an SSD on a data link (just above the 50 mA rule)
        Link l;
        for (std::uint32_t t = 0; t < 60000; t += 20) {
            const bool drawing = !ao_cut(t) && t % kAoPeriodMs >= 300;   // the sink draws again 300 ms after each re-attach
            l.update(auto_off(t, drawing ? ma : 0));
        }
        CHECK_EQ(l.inline_mode(), 1);
        CHECK_EQ(int(l.inline_cause()), int(InlineCause::Load));
    }
}

static void test_a_sink_talking_pd_through_the_cuts_stays_inline() {
    Link l;
    for (std::uint32_t t = 0; t < 60000; t += 20) {
        const std::uint32_t p = t % kAoPeriodMs;
        const std::uint32_t requests = (t / kAoPeriodMs) * 2 + (p >= 400 ? 1 : 0) + (p >= 3400 ? 1 : 0);   // Requests within kInlineQuietMs across cuts
        l.update(auto_off(t, 0, requests));
    }
    CHECK_EQ(l.inline_mode(), 1);
    CHECK_EQ(int(l.inline_cause()), int(InlineCause::Request));
}

// A sink-band CC level while the source feeds the link, cut after cut, is no evidence (user decision 2026-11-15).
static void test_a_far_rd_with_vbus_up_through_the_cuts_never_latches() {
    Link l;
    for (std::uint32_t t = 0; t < 60000; t += 20) {
        LinkInput i = auto_off(t);
        if (!ao_cut(t)) { i.cc1_mv = 3300; i.cc2_mv = 1750; }   // a sink's Rd while the source feeds the link
        l.update(i);
    }
    CHECK_EQ(l.inline_mode(), 0);
    CHECK_EQ(int(l.inline_cause()), int(InlineCause::None));
}

// What latches the link is traffic only: a load or a sink's Request, never the topology (a far Rd, a foreign VBUS, a rise). The
// cause says which of the two, and a load latch keeps its cause when a Request follows.
static LinkInput far_rd_link(std::uint32_t t, std::int32_t vbus, std::int32_t ma, std::uint32_t req) {
    LinkInput i = inl(t, vbus, ma, req);
    i.cc = 2;
    i.cc2_mv = 1750;
    return i;
}

static void test_only_traffic_latches_and_names_its_cause() {
    for (const int later : {0, 1}) {   // 0: a load shows up, 1: a sink's Request shows up
        Link l;
        std::uint32_t t = 0;
        for (; t < 4000; t += 20) l.update(far_rd_link(t, 5100, 0, 0));
        CHECK_EQ(l.inline_mode(), 0);                       // the topology alone latches nothing
        CHECK_EQ(int(l.inline_cause()), int(InlineCause::None));
        l.update(far_rd_link(t, 5100, later == 0 ? 400 : 0, later == 1 ? 1 : 0));
        CHECK_EQ(l.inline_mode(), 1);
        CHECK_EQ(int(l.inline_cause()), int(later == 0 ? InlineCause::Load : InlineCause::Request));
    }
    Link l;   // a rise (VBUS 5.1 V up to 9 V) latches nothing
    std::uint32_t t = 0;
    for (; t < 4000; t += 20) l.update(far_rd_link(t, 5100, 0, 0));
    for (; t < 6000; t += 20) l.update(far_rd_link(t, 9000, 0, 0));
    CHECK_EQ(l.inline_mode(), 0);
    CHECK_EQ(int(l.inline_cause()), int(InlineCause::None));
    Link m;   // a load latch keeps its cause when a Request follows
    const std::uint32_t mt = latch_load(m, 0, 5100, 400);
    m.update(inl(mt + 20, 5100, 400, 1));
    CHECK_EQ(int(m.inline_cause()), int(InlineCause::Load));
}

// The pause keeps the quiet gathered before a cut, but a sink that comes back with VBUS gets kInlineResumeMs to show itself:
// a latch never clears in the first moments after VBUS returns.
static void test_after_a_cut_the_sink_gets_time_to_show_itself() {
    Link l;
    const std::uint32_t t0 = latch_load(l, 0, 5100, 900);
    CHECK_EQ(l.inline_mode(), 1);
    const std::uint32_t cut_at = t0 + kInlineQuietMs - 500;
    const std::uint32_t back_at = cut_at + 800;
    for (std::uint32_t t = t0 + 20; t < cut_at; t += 20) l.update(inl(t, 5100, 0));         // quiet just short of kInlineQuietMs
    for (std::uint32_t t = cut_at; t < back_at; t += 20) {                              // a cut: VBUS and the line gone
        LinkInput i = inl(t, 3900, 0);
        i.cc = 0;
        l.update(i);
    }
    CHECK_EQ(l.attached(), 0);
    for (std::uint32_t t = back_at; t < back_at + kInlineResumeMs - 200; t += 20) l.update(inl(t, 5100, 0));
    CHECK_EQ(l.inline_mode(), 1);     // back, quiet, but not yet for kInlineResumeMs
    l.update(inl(back_at + kInlineResumeMs - 100, 5100, 700));   // the sink draws again
    for (std::uint32_t t = back_at + kInlineResumeMs; t < back_at + kInlineResumeMs + kInlineQuietMs - 500; t += 20)
        l.update(inl(t, 5100, 0));
    CHECK_EQ(l.inline_mode(), 1);     // its draw restarted the whole quiet window
}

static void test_pps_3v3_hysteresis_recovery() {
    Link l;
    l.update(in(0, 0, 1));
    l.update(in(400, 0, 1));
    CHECK_EQ(l.attached(), 0);
    l.update(in(500, 2000, 1));     // below kVbusAttachMinMv: stays detached
    CHECK_EQ(l.attached(), 0);
    l.update(in(600, 3300, 1));     // 3.3 V PPS with active CC: recovers
    CHECK_EQ(l.attached(), 1);
}

static void test_usba_attach_cc0_clears_waiting_immediately() {
    Link l;
    l.update(in(0, 0, 0));
    l.update(in(400, 0, 0));
    CHECK_EQ(l.attached(), 0);
    l.update(in(500, 5000, 0, 1));  // USB-A 5 V attaches with cc == 0
    CHECK_EQ(l.attached(), 1);
    CHECK_EQ(l.waiting(), 0);       // no active CC: no 5 s stall waiting for caps
    CHECK_EQ(l.charger_stale(), 0);
}

static void test_usba_phone_unplug_m4c_stays_attached() {
    Link l;
    l.update(inl(0, 5000, 1000));   // phone charging on USB-A (cc == 1)
    CHECK_EQ(l.attached(), 1);
    for (std::uint32_t t = 20; t <= 500; t += 20) {
        LinkInput i = inl(t, 5000, 0);
        i.cc = 0;                   // phone unplugged, active_cc drops 1 -> 0
        l.update(i);
    }
    CHECK_EQ(l.attached(), 1);      // live 5 V VBUS keeps USB-A attached
}

static void test_inline_m4b_pd_unplug_open_rp() {
    // M4b: PD charger + phone inline -> unplug: VBUS=0, CC1=3300 mV -> clears in ~1.5 s.
    Link l;
    const std::uint32_t t0 = latch_load(l, 0, 9000, 1500, 1);
    CHECK_EQ(l.inline_mode(), 1);
    for (std::uint32_t t = t0 + 20; t < t0 + 1500; t += 20) {
        LinkInput i = inl(t, 0, 0, 1);
        i.cc = 0; i.cc1_mv = 3300; i.cc2_mv = 0;
        l.update(i);
    }
    CHECK_EQ(l.attached(), 0);
    CHECK_EQ(l.inline_mode(), 1);   // not yet > kInlineOpenRpMs
    LinkInput open = inl(t0 + 1540, 0, 0, 1);
    open.cc = 0; open.cc1_mv = 3300; open.cc2_mv = 0;
    l.update(open);
    CHECK_EQ(l.inline_mode(), 0);   // cleared by open_rp at ~1.5 s

    // Both unplugged (VBUS=0, CC=0, cc1=0, cc2=0) -> clears in kInlineHoldMs (3 s).
    Link b;
    const std::uint32_t tb = latch_load(b, 0, 9000, 1500, 1);
    CHECK_EQ(b.inline_mode(), 1);
    for (std::uint32_t t = tb + 20; t <= tb + 20 + kInlineHoldMs - 100; t += 20) {
        LinkInput i = inl(t, 0, 0, 1);
        i.cc = 0; i.cc1_mv = 0; i.cc2_mv = 0;
        b.update(i);
    }
    CHECK_EQ(b.inline_mode(), 1);
    LinkInput gone = inl(tb + 20 + kInlineHoldMs + 100, 0, 0, 1);
    gone.cc = 0; gone.cc1_mv = 0; gone.cc2_mv = 0;
    b.update(gone);
    CHECK_EQ(b.inline_mode(), 0);

    // 1.2 s VBUS dip preserves inline_.
    Link d;
    const std::uint32_t td = latch_load(d, 0, 9000, 1500, 1);
    for (std::uint32_t t = td + 20; t < td + 1220; t += 20) {
        LinkInput i = inl(t, 0, 0, 1);
        i.cc = 0; i.cc1_mv = 0; i.cc2_mv = 0;
        d.update(i);
    }
    CHECK_EQ(d.attached(), 0);
    CHECK_EQ(d.inline_mode(), 1);
    d.update(inl(td + 1240, 5000, 0, 1));
    CHECK_EQ(d.attached(), 1);
    CHECK_EQ(d.inline_mode(), 1);
}

static void test_inline_m4c_usba_phone_unplug_open_rp() {
    // M4c: USB-A charger + phone -> unplug: VBUS=5000, I=0, CC1 jumps 420 -> 3311 mV, cc: 1 -> 0 -> stays attached and clears in ~1.5 s.
    Link l;
    const std::uint32_t t0 = latch_load(l, 0, 5000, 1200, 0, 1, 420, 1750);
    CHECK_EQ(l.inline_mode(), 1);
    for (std::uint32_t t = t0 + 20; t < t0 + 1500; t += 20) {
        LinkInput i = inl(t, 5000, 0);
        i.cc = 0; i.cc1_mv = 3311; i.cc2_mv = 1750;
        l.update(i);
    }
    CHECK_EQ(l.attached(), 1);
    CHECK_EQ(l.inline_mode(), 1);
    LinkInput done = inl(t0 + 1540, 5000, 0);
    done.cc = 0; done.cc1_mv = 3311; done.cc2_mv = 1750;
    l.update(done);
    CHECK_EQ(l.attached(), 1);
    CHECK_EQ(l.inline_mode(), 0);
}

static void test_inline_direct_pd_charger_plain_cable_phone_sipping_negative() {
    // Direct PD charger + plain cable + phone sipping 20 mA (cc=1, cc1=1600, cc2=3300):
    // open_rp MUST NOT fire from CC2's open Rp while CC1 is loaded by the phone's Rd!
    Link l;
    const std::uint32_t t0 = latch_load(l, 0, 9000, 1000, 1, 1, 1600, 3300);
    CHECK_EQ(l.inline_mode(), 1);
    for (std::uint32_t t = t0 + 20; t <= t0 + 20 + kInlineOpenRpMs + 1000; t += 20) {
        LinkInput i = inl(t, 9000, 20, 1);
        i.cc = 1; i.cc1_mv = 1600; i.cc2_mv = 3300;
        l.update(i);
    }
    CHECK_EQ(l.inline_mode(), 1);
}

// Regression (Baseus 140W 150819-deep-b4d5): CurrentSpikeFilter passes a live load on the first boot sample, rejects
// up to 2 consecutive raw current spikes (e.g. 140 us transcap samples or VBUS-step capacitive surges), latches on 3
// sustained samples, and drops back to 0 in 3 samples after unplug.
static void test_transient_raw_current_spikes_never_latch_inline() {
    CurrentSpikeFilter f;
    // First boot sample passes through immediately (booting into a live sink must latch on tick 1).
    CHECK_EQ(f.push(500), 500);
    f.reset();
    CHECK_EQ(f.push(0), 0);
    CHECK_EQ(f.push(500), 0);   // 1 spike right after 0 is still rejected
    f.reset();
    Link l;
    for (int i = 0; i < 3; ++i) l.update(inl(std::uint32_t(i * 20), 5700, f.push(0), 0, true));
    // Up to 2 consecutive spikes (positive or negative) in a 5-sample window do not latch.
    for (int i = 0; i < 2; ++i) {
        l.update(inl(std::uint32_t(60 + i * 20), 5700, f.push(i == 1 ? -140 : 140), 0, true));
        CHECK_EQ(l.inline_mode(), 0);
    }
    // Back to 0, then 2 spikes separated by a gap never latch.
    for (int i = 0; i < 3; ++i) l.update(inl(std::uint32_t(100 + i * 20), 5700, f.push(0), 0, true));
    l.update(inl(160, 5700, f.push(150), 0, true));
    l.update(inl(630, 5700, f.push(150), 0, true));
    CHECK_EQ(l.inline_mode(), 0);
    // 3 sustained samples latch inline_mode(), and 3 zero samples drop back to 0 for open-Rp release.
    for (int i = 0; i < 5; ++i) f.push(0);
    for (int i = 0; i < 2; ++i) {
        l.update(inl(std::uint32_t(1000 + i * 20), 5700, f.push(400), 0, true));
        CHECK_EQ(l.inline_mode(), 0);
    }
    l.update(inl(1040, 5700, f.push(400), 0, true));
    CHECK_EQ(l.inline_mode(), 1);
    CHECK_EQ(int(l.inline_cause()), int(InlineCause::Load));
    for (int i = 0; i < 2; ++i) f.push(0);
    CHECK_EQ(f.push(0), 0);
}

// The tick as Ui and the driver run it: the raw current through the spike filter into the Link, its load and the CC level into the detach rule.
struct InlineTick {
    CurrentSpikeFilter f;
    Link l;
    DetachTracker d;
    std::uint32_t t = 0;
    bool was = false;
    // Ticks of 20 ms for `ms`; the time to the first detach, or -1.
    int run(std::uint32_t ms, std::int32_t vbus, std::int32_t raw_ma, std::int32_t cc1) {
        for (std::uint32_t k = 20; k <= ms; k += 20) {
            t += 20;
            LinkInput i = inl(t, vbus, f.push(raw_ma));
            i.cc = 1; i.cc1_mv = cc1; i.cc2_mv = 80;
            l.update(i);
            if (l.inline_mode() != was) { was = l.inline_mode(); d.inline_begin(); }
            const bool here = sink_here(l.inline_mode(), l.inline_load(), cc1);
            if (l.inline_mode() && sink_present(cc1)) d.sink_seen();
            if (d.update(t, vbus, true, here)) return int(k);
        }
        return -1;
    }
};

// OnePlus 15 on SuperVOOC, inline on an A-to-C cable (hardware 2026-12-31): CC1 fell under the band at 799, 799 and 788 mV while 9.4, 8.6 and
// 7.1 A flowed, and each one was a detach.
static void test_a_load_holds_the_sink_whatever_cc_reads() {
    InlineTick s;
    CHECK_EQ(s.run(2000, 5274, 538, 459), -1);
    CHECK_EQ(s.run(4000, 8727, 10254, 815), -1);   // in the band: the sink was seen
    CHECK_EQ(s.d.sink_was_seen(), true);
    CHECK_EQ(s.run(3000, 8695, 9400, 799), -1);
    CHECK_EQ(s.run(3000, 8647, 8636, 799), -1);
    CHECK_EQ(s.run(2000, 8817, 8312, 813), -1);
    CHECK_EQ(s.run(10000, 8666, 7101, 788), -1);
    CHECK_EQ(s.l.inline_load(), true);
    // one short pause of the draw (under the 500 ms) is no detach either
    CHECK_EQ(s.run(300, 8800, 0, 788), -1);
    CHECK_EQ(s.run(3000, 8666, 7101, 788), -1);
}

// A real unplug under that load, the line already under the band: 500 ms after the current is gone, plus the filter's three samples.
static void test_an_unplug_under_load_is_seen_at_once() {
    for (const std::int32_t vbus : {5280, 20}) {   // VBUS stays, or the port cuts it (the capture: 1.78 V in 20 ms, then the line reads 0)
        InlineTick s;
        s.run(2000, 8727, 10254, 815);
        s.run(3000, 8666, 7101, 788);
        const int at = s.run(3000, vbus, 0, vbus == 20 ? 0 : 3085);
        CHECK_COND(at >= 500 && at <= 580);
        CHECK_EQ(int(s.d.reason()), int(DetachReason::Sink));
    }
}

int main() {
    test_a_load_holds_the_sink_whatever_cc_reads();
    test_an_unplug_under_load_is_seen_at_once();
    test_boot_attached_and_stable();
    test_vbus_detach_debounce();
    test_vbus_glitch_ignored();
    test_cc_detach_and_attach();
    test_cable_gone_marks_cable_stale();
    test_attach_threshold_and_hysteresis();
    test_unknown_vbus_uses_cc_only();
    test_waiting_until_new_caps();
    test_waiting_clears_on_timeout();
    test_cable_stale_on_cc_edge_only();
    test_failed_reread_marks_cable_stale();
    test_inline_by_current();
    test_self_supply_is_not_a_load();
    test_own_output_is_not_a_far_sink();
    test_inline_by_foreign_request();
    test_a_foreign_vbus_level_or_rise_never_latches();
    test_own_trigger_rise_after_the_trigger_ended_is_not_a_sink();
    test_a_rise_long_after_the_own_trigger_does_not_latch_either();
    test_inline_by_request_then_vbus();
    test_inline_clears_when_idle();
    test_sink_left_stales_a_cable_read_inline();
    test_sink_left_marks_the_last_request_past();
    test_inline_stays_while_active();
    test_a_short_lull_is_not_proof_of_a_standalone_k2();
    test_inline_survives_a_vbus_collapse_and_the_reattach();
    test_inline_clears_after_a_long_detach();
    test_a_boot_into_a_silent_live_contract_does_not_latch_until_traffic();
    test_a_voltage_the_k2_set_itself_is_never_foreign();
    test_a_sink_band_cc_level_never_latches();
    test_a_dark_phone_alone_never_holds_the_inline_latch();
    test_five_volts_alone_is_a_standalone_k2();
    test_force();
    test_format_ago();
    test_wait_kind_steady_rp_is_charger_waiting();
    test_wait_kind_toggling_rp_is_dual_role();
    test_wait_kind_no_rp_and_not_passive();
    test_wait_kind_slow_low_toggle_is_dual_role();
    test_wait_kind_steady_bias_never_dual_role();
    test_wait_kind_steady_rp_never_dual_role();
    test_identify_alone_predicate();
    test_source_is_device();
    test_identify_alone_follows_the_link_verdict();
    test_cc_cross_rig_reads_crossed_after_a_second();
    test_cc_cross_negatives_charger_alone_and_phone_alone();
    test_cc_cross_case_3_is_a_hint();
    test_cc_cross_gates();
    test_an_auto_off_port_clears_a_held_latch();
    test_an_auto_off_ports_collapsing_rp_is_not_a_sink();
    test_a_sink_drawing_through_the_cuts_stays_inline();
    test_a_sink_talking_pd_through_the_cuts_stays_inline();
    test_a_far_rd_with_vbus_up_through_the_cuts_never_latches();
    test_only_traffic_latches_and_names_its_cause();
    test_after_a_cut_the_sink_gets_time_to_show_itself();
    test_pps_3v3_hysteresis_recovery();
    test_usba_attach_cc0_clears_waiting_immediately();
    test_usba_phone_unplug_m4c_stays_attached();
    test_inline_m4b_pd_unplug_open_rp();
    test_inline_m4c_usba_phone_unplug_open_rp();
    test_inline_direct_pd_charger_plain_cable_phone_sipping_negative();
    test_transient_raw_current_spikes_never_latch_inline();
    return test_report("test_pd_link");
}
