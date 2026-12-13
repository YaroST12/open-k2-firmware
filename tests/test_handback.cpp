// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The phase-1 lab hand-back (ROADMAP "An inline latch leaves the far sink on Type-C current: hand the contract
// back with a Hard Reset", phase 1 lab only): the decision truth table (pd::handback_verdict) and the sequence's
// step ORDER (k2::handback::Seq) - the comeback record must be gone before the Hard Reset is queued (X1 in
// docs/features/CONNECTION_MATRIX.md).
#include "test_util.h"
#include "k2/core/handback.hpp"
#include "k2/pd/pd_passive.hpp"
#include <string>
#include <vector>

using namespace k2;

static void test_handback_verdict_truth_table() {
    using V = pd::HandbackVerdict;
    const pd::HandbackFacts ok{false, true, true, false, false};   // not busy, inline, contract owned, no far Request, not done
    CHECK_EQ(int(pd::handback_verdict(ok, true)), int(V::Allowed));
    // every missing precondition refuses with its own reason
    CHECK_EQ(int(pd::handback_verdict({true, true, true, false, false}, true)), int(V::RefusedBusy));        // a run owns the link, flags or not
    CHECK_EQ(int(pd::handback_verdict(ok, false)), int(V::NeedConfirm));                                       // --confirm required
    CHECK_EQ(int(pd::handback_verdict({false, false, true, false, false}, true)), int(V::RefusedNotInline));   // no sink behind the K2
    CHECK_EQ(int(pd::handback_verdict({false, true, false, false, false}, true)), int(V::RefusedNoContract));  // nothing to hand back
    CHECK_EQ(int(pd::handback_verdict({false, true, true, true, false}, true)), int(V::RefusedFarRequest));    // the far end has its own contract
    CHECK_EQ(int(pd::handback_verdict({false, true, true, false, true}, true)), int(V::RefusedAgain));         // one hand-back per attach
    // busy wins over everything, with or without the flag
    CHECK_EQ(int(pd::handback_verdict({true, false, false, true, true}, true)), int(V::RefusedBusy));
    CHECK_EQ(int(pd::handback_verdict({true, true, true, false, false}, false)), int(V::RefusedBusy));
    // names for the wire / the log
    CHECK_STR(pd::handback_verdict_name(V::Allowed), "allowed");
    CHECK_STR(pd::handback_verdict_name(V::RefusedNoContract), "no contract owned");
    CHECK_STR(pd::handback_verdict_name(V::RefusedFarRequest), "far sink Request seen this attach");
}

static std::vector<std::string> g_calls;
static bool g_send_ok = true;
static void drop_rd() { g_calls.push_back("drop_rd"); }
static bool send_reset() { g_calls.push_back("reset"); return g_send_ok; }

static void test_handback_sequence_order_record_before_reset() {
    g_calls.clear(); g_send_ok = true;
    handback::Seq s;
    s.arm(1000, 0);
    CHECK_EQ(int(s.step), int(handback::Step::WaitRecord));
    CHECK_EQ(s.done, true);   // armed = done for this attach
    // record still on the volume: nothing happens, and above all no reset
    CHECK_EQ(int(s.poll(1100, true, 0, 0, drop_rd, send_reset)), int(handback::Ev::None));
    CHECK_EQ(g_calls.empty(), true);
    CHECK_EQ(int(s.poll(5000, true, 0, 0, drop_rd, send_reset)), int(handback::Ev::None));
    CHECK_EQ(g_calls.empty(), true);
    // record gone: drop the Rd FIRST, then queue the one Hard Reset - in this order, after the record is gone
    CHECK_EQ(int(s.poll(6000, false, 0, 0, drop_rd, send_reset)), int(handback::Ev::RecordGone));
    CHECK_EQ(g_calls.size(), 2u);
    CHECK_EQ(g_calls[0] == "drop_rd" && g_calls[1] == "reset", true);
    CHECK_EQ(int(s.step), int(handback::Step::Watching));
    CHECK_EQ(s.reset_at, 6000u);
    // watching sends nothing more
    CHECK_EQ(int(s.poll(7000, false, 0, 0, drop_rd, send_reset)), int(handback::Ev::None));
    CHECK_EQ(g_calls.size(), 2u);
    // the far sink's Requests raise the highest-seen voltage; the result event fires 60 s after the reset
    CHECK_EQ(int(s.poll(6000 + 30000, false, 1, 9000, drop_rd, send_reset)), int(handback::Ev::None));
    CHECK_EQ(s.far_max_mv, 9000u);
    CHECK_EQ(int(s.poll(6000 + 59999, false, 2, 5000, drop_rd, send_reset)), int(handback::Ev::None));
    CHECK_EQ(s.far_max_mv, 9000u);   // the highest, not the latest (5000)
    CHECK_EQ(int(s.poll(6000 + 60000, false, 2, 5000, drop_rd, send_reset)), int(handback::Ev::Result));
    CHECK_EQ(int(s.step), int(handback::Step::Idle));
    CHECK_EQ(g_calls.size(), 2u);    // exactly one reset in the whole sequence
}

static void test_handback_sequence_record_timeout_sends_no_reset() {
    g_calls.clear(); g_send_ok = true;
    handback::Seq s;
    s.arm(0, 0);
    // the record never goes away: give up WITHOUT a reset (X1: a reset before the record is gone brings the K2
    // back with Rd and it fights the far sink)
    CHECK_EQ(int(s.poll(handback::kRecordWaitMs + 1, true, 0, 0, drop_rd, send_reset)), int(handback::Ev::RecordTimeout));
    CHECK_EQ(g_calls.empty(), true);
    CHECK_EQ(int(s.step), int(handback::Step::Idle));
}

static void test_handback_sequence_reset_refused_by_the_driver() {
    g_calls.clear(); g_send_ok = false;
    handback::Seq s;
    s.arm(0, 0);
    CHECK_EQ(int(s.poll(100, false, 0, 0, drop_rd, send_reset)), int(handback::Ev::ResetRefused));
    CHECK_EQ(g_calls.size(), 2u);    // the Rd was still dropped first
    CHECK_EQ(int(s.step), int(handback::Step::Idle));
    // no result event without a sent reset
    CHECK_EQ(int(s.poll(100 + handback::kResultMs, false, 0, 0, drop_rd, send_reset)), int(handback::Ev::None));
}

static void test_handback_result_without_any_far_request() {
    g_calls.clear(); g_send_ok = true;
    handback::Seq s;
    s.arm(0, 0);
    s.poll(10, false, 0, 0, drop_rd, send_reset);
    CHECK_EQ(int(s.poll(10 + handback::kResultMs, false, 0, 0, drop_rd, send_reset)), int(handback::Ev::Result));
    CHECK_EQ(s.far_max_mv, 0u);   // "no Request: Type-C current"
}

// ---- the automatic trigger (user decision 2026-12-13: hard reset and go silent) ----
static pd::HandbackFacts live(bool busy = false, bool inl = true, bool contract = true, bool far = false) {
    return {busy, inl, contract, far, false};
}

// Drives the Gate the way the binder does: arms (marks) on every Allowed pass. Returns how many hand-backs fired.
static int fires(handback::Gate& g, std::uint32_t now, const pd::HandbackFacts& f, bool silent = false) {
    const auto e = g.tick(now, f, silent);
    if (e.verdict != pd::HandbackVerdict::Allowed) return 0;
    g.mark();
    return 1;
}

static void test_auto_fires_once_on_the_latch_with_a_contract() {
    handback::Gate g;
    CHECK_EQ(fires(g, 0, live(false, false)), 0);                 // not inline yet
    const auto e = g.tick(100, live());                           // the latch fires: the K2 owns a contract, no far Request
    CHECK_EQ(e.changed, true);
    CHECK_EQ(int(e.verdict), int(pd::HandbackVerdict::Allowed));
    g.mark();
    int n = 0;
    for (std::uint32_t t = 200; t < 5000; t += 100) n += fires(g, t, live());   // the latch holding: never again
    CHECK_EQ(n, 0);
    CHECK_EQ(int(g.tick(5000, live()).verdict), int(pd::HandbackVerdict::RefusedAgain));
}

static void test_auto_refuses_without_a_contract_or_with_a_far_request() {
    handback::Gate g;
    auto e = g.tick(100, live(false, true, false));
    CHECK_EQ(int(e.verdict), int(pd::HandbackVerdict::RefusedNoContract));
    CHECK_EQ(g.tick(200, live(false, true, false)).changed, false);   // the same verdict: logged once
    handback::Gate g2;
    int n = 0;
    for (std::uint32_t t = 100; t < 3000; t += 100) n += fires(g2, t, live(false, true, true, true));
    CHECK_EQ(n, 0);                                               // the far end has its own contract
    CHECK_EQ(int(g2.tick(3000, live(false, true, true, true)).verdict), int(pd::HandbackVerdict::RefusedFarRequest));
}

static void test_auto_never_during_or_just_after_a_run() {
    handback::Gate g;
    int n = 0;
    for (std::uint32_t t = 100; t < 3000; t += 100) n += fires(g, t, live(true));   // a run owns the ports: nothing
    CHECK_EQ(n, 0);
    CHECK_EQ(int(g.tick(3000, live(true)).verdict), int(pd::HandbackVerdict::RefusedBusy));
    // busy one pass before the latch is seen still counts, for kBusyGraceMs
    handback::Gate g2;
    g2.tick(0, live(true, false));
    CHECK_EQ(int(g2.tick(50, live(false)).verdict), int(pd::HandbackVerdict::RefusedBusy));
    CHECK_EQ(int(g2.tick(handback::kBusyGraceMs - 1, live(false)).verdict), int(pd::HandbackVerdict::RefusedBusy));
}

// Coordinator decision 2026-12-13 (level, not edge): a charger-test row owns the line, the latch fires, the run stops with
// Inline and releases; then exactly one hand-back. The run's row was the K2's contract before the latch.
static void test_auto_hands_back_once_after_a_run_the_latch_stopped() {
    handback::Gate g;
    g.tick(0, live(true, false, true));                           // the run's row: busy, the K2 owns the contract
    int n = 0;
    std::uint32_t t = 100;
    for (; t < 1500; t += 100) n += fires(g, t, live(true, true, false));      // latched, the run still stopping
    CHECK_EQ(n, 0);
    const std::uint32_t stopped = t;                              // the run has stopped and released
    for (; t < stopped - 100 + handback::kBusyGraceMs; t += 100) n += fires(g, t, live(false, true, false));   // last busy pass + grace
    CHECK_EQ(n, 0);                                               // still inside the release grace
    for (; t < stopped + 20000; t += 100) n += fires(g, t, live(false, true, false));
    CHECK_EQ(n, 1);                                               // exactly one hand-back
}

static void test_auto_no_hand_back_after_a_run_when_the_far_sink_asked() {
    handback::Gate g;
    g.tick(0, live(true, false, true));
    int n = 0;
    std::uint32_t t = 100;
    for (; t < 1500; t += 100) n += fires(g, t, live(true, true, false));
    for (; t < 20000; t += 100) n += fires(g, t, live(false, true, false, true));   // the far sink made its own Request
    CHECK_EQ(n, 0);
}

static void test_auto_second_latch_same_attach_is_refused() {
    handback::Gate g;
    CHECK_EQ(fires(g, 100, live()), 1);
    // the reset's own VBUS gap (or a session bump) drops the latch for less than kGoneMs: the same attach
    g.tick(200, live(false, false));
    CHECK_EQ(fires(g, 200 + handback::kGoneMs - 1, live()), 0);
    CHECK_EQ(int(g.tick(200 + handback::kGoneMs, live()).verdict), int(pd::HandbackVerdict::RefusedAgain));
    // the far sink left for real (latch off kGoneMs), a new one latches with a contract again: a new attach
    g.tick(10000, live(false, false));
    g.tick(10000 + handback::kGoneMs, live(false, false));
    CHECK_EQ(fires(g, 10000 + handback::kGoneMs + 10, live()), 1);
}

static void test_auto_contract_owned_just_before_the_latch_counts() {
    // the driver drops its sink state on the latch itself (downstream_edge): the contract the K2 held a pass ago is still
    // the source's, so it is handed back
    handback::Gate g;
    g.tick(0, live(false, false, true));
    CHECK_EQ(int(g.tick(20, live(false, true, false)).verdict), int(pd::HandbackVerdict::Allowed));
    handback::Gate g2;                                            // no contract before either: nothing to hand back
    g2.tick(0, live(false, false, false));
    CHECK_EQ(int(g2.tick(20, live(false, true, false)).verdict), int(pd::HandbackVerdict::RefusedNoContract));
}

static void test_auto_driver_silence_keeps_the_attach() {
    handback::Gate g;
    g.tick(0, live(false, false));
    CHECK_EQ(fires(g, 10, live()), 1);
    g.tick(100, live(false, false), true);                        // the latch clears, the driver still silent
    g.tick(100 + 3 * handback::kGoneMs, live(false, false), true);
    CHECK_EQ(fires(g, 100 + 3 * handback::kGoneMs + 10, live()), 0);
}

static void test_sequence_sink_left_before_reset_sends_none() {
    g_calls.clear(); g_send_ok = true;
    handback::Seq s;
    s.arm(0, 0);
    CHECK_EQ(int(s.poll(10, true, 0, 0, drop_rd, send_reset, false)), int(handback::Ev::SinkLeft));
    CHECK_EQ(g_calls.empty(), true);
}

static void test_replug_hint_after_no_request_until_the_far_sink_asks() {
    g_calls.clear(); g_send_ok = true;
    handback::Seq s;
    s.arm(0, 3);
    s.poll(10, false, 3, 0, drop_rd, send_reset);
    CHECK_EQ(s.replug_hint, false);
    CHECK_EQ(int(s.poll(10 + handback::kResultMs, false, 3, 0, drop_rd, send_reset)), int(handback::Ev::Result));
    CHECK_EQ(s.replug_hint, true);                                // stayed on Type-C current: hint the replug
    CHECK_EQ(int(s.poll(70000, false, 3, 0, drop_rd, send_reset)), int(handback::Ev::None));
    CHECK_EQ(s.replug_hint, true);
    s.poll(80000, false, 4, 9000, drop_rd, send_reset);          // it asked after all
    CHECK_EQ(s.replug_hint, false);
    // a Request within the window: no hint
    handback::Seq t;
    t.arm(0, 0);
    t.poll(10, false, 0, 0, drop_rd, send_reset);
    t.poll(2000, false, 1, 9000, drop_rd, send_reset);
    t.poll(10 + handback::kResultMs, false, 1, 9000, drop_rd, send_reset);
    CHECK_EQ(t.replug_hint, false);
    CHECK_EQ(g_calls.size(), 4u);                                 // one drop + one reset per sequence, nothing more
}

int main() {
    test_handback_verdict_truth_table();
    test_handback_sequence_order_record_before_reset();
    test_handback_sequence_record_timeout_sends_no_reset();
    test_handback_sequence_reset_refused_by_the_driver();
    test_handback_result_without_any_far_request();
    test_auto_fires_once_on_the_latch_with_a_contract();
    test_auto_refuses_without_a_contract_or_with_a_far_request();
    test_auto_never_during_or_just_after_a_run();
    test_auto_hands_back_once_after_a_run_the_latch_stopped();
    test_auto_no_hand_back_after_a_run_when_the_far_sink_asked();
    test_auto_second_latch_same_attach_is_refused();
    test_sequence_sink_left_before_reset_sends_none();
    test_auto_contract_owned_just_before_the_latch_counts();
    test_auto_driver_silence_keeps_the_attach();
    test_replug_hint_after_no_request_until_the_far_sink_asks();
    return test_report("test_handback");
}
