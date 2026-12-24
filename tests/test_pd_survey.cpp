// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the Connection page's survey (k2/pd/pd_survey.hpp): the ordered plan of one Refresh, the gating (inline sink,
// charger test, Xiaomi chain, PD 2.0, no EPR bit), the status mapping (answered, Not_Supported / Reject, silence), and the two
// promises the page makes: nothing active before Refresh except the attach's auto read (once, only on a contract of the K2's own),
// and nothing sent while the sink is not Ready.
#include "k2/pd/pd_survey.hpp"
#include "test_util.h"

using namespace k2::pd;

namespace {

constexpr SvCtx kOpen{.contract = true, .inline_sink = false, .charger_test = false, .xiaomi_chain = false, .pd20 = false, .epr_capable = true};

SvState st(const Survey &s, SvField f) { return s.entry(f).state; }
SvWhy why(const Survey &s, SvField f) { return s.entry(f).why; }

// Runs the whole plan with every action answered: returns the actions in the order they were handed out.
struct Walk { SvAct acts[8]; int n = 0; };
Walk walk(Survey &s, std::uint32_t &now, SvOutcome o = SvOutcome::Answered) {
    Walk w;
    for (int guard = 0; guard < 400 && s.running(); guard++) {   // 10 ms per poll, a pause of kSurveyPaceMs between actions
        const SvAct a = s.poll(now, true, true);
        now += 10;
        if (a == SvAct::None) continue;
        w.acts[w.n++] = a;
        switch (a) {
        case SvAct::Caps: s.set(SvField::Caps, o); break;
        case SvAct::Wire:
            for (SvField f : {SvField::Identity, SvField::Svids, SvField::Modes, SvField::CapsExt, SvField::MfrInfo}) s.set(f, o);
            break;
        case SvAct::Epr: s.set(SvField::EprList, o); break;
        case SvAct::Cable: s.set(SvField::Cable, o); break;
        default: break;
        }
        s.finish(now);
    }
    return w;
}

void test_nothing_active_before_refresh() {
    Survey s;
    for (unsigned f = 0; f < kSvFields; f++) CHECK_EQ(int(s.entry(SvField(f)).state), int(SvState::NotAsked));
    for (int i = 0; i < 50; i++) CHECK_EQ(int(s.poll(1000 + 300u * i, true, true)), int(SvAct::None));   // never started: never sends
    CHECK_EQ(s.running() ? 1 : 0, 0);
    s.clear();
    CHECK_EQ(int(s.poll(99999, true, true)), int(SvAct::None));
    CHECK_EQ(int(s.wire_mask()), 0);
}

void test_plan_order() {
    Survey s;
    std::uint32_t now = 1000;
    s.start(kOpen, now);
    for (unsigned f = 0; f < kSvFields; f++) CHECK_EQ(int(st(s, SvField(f))), int(SvState::Pending));
    // caps, then the source's VDM / extended conversation as one wire run, then the EPR list, then the cable
    const Walk w = walk(s, now);
    CHECK_EQ(w.n, 4);
    CHECK_EQ(int(w.acts[0]), int(SvAct::Caps));
    CHECK_EQ(int(w.acts[1]), int(SvAct::Wire));
    CHECK_EQ(int(w.acts[2]), int(SvAct::Epr));
    CHECK_EQ(int(w.acts[3]), int(SvAct::Cable));
    for (unsigned f = 0; f < kSvFields; f++) CHECK_EQ(int(st(s, SvField(f))), int(SvState::Got));
    CHECK_EQ(s.running() ? 1 : 0, 0);
    CHECK_EQ(int(s.poll(now + 5000, true, true)), int(SvAct::None));   // finished: it never sends again by itself
}

void test_wire_mask_is_the_plan_order_of_the_source_steps() {
    Survey s;
    s.start(kOpen, 0);
    CHECK_EQ(int(s.wire_mask()), int(kRereadIdentity | kRereadSvids | kRereadModes | kRereadCapsExt | kRereadMfrInfo));
    Survey p;
    SvCtx c = kOpen; c.pd20 = true;
    p.start(c, 0);
    CHECK_EQ(int(p.wire_mask()), int(kRereadIdentity | kRereadSvids | kRereadModes));   // PD 2.0 has no extended messages
}

void test_blocked_inline_sends_nothing() {
    Survey s;
    SvCtx c = kOpen; c.inline_sink = true;
    s.start(c, 0);
    for (unsigned f = 0; f < kSvFields; f++) {
        CHECK_EQ(int(st(s, SvField(f))), int(SvState::Blocked));
        CHECK_EQ(int(why(s, SvField(f))), int(SvWhy::Inline));
    }
    CHECK_EQ(s.running() ? 1 : 0, 0);   // nothing left to ask: the run is over at once
    CHECK_EQ(int(s.poll(500, true, true)), int(SvAct::None));
}

void test_blocked_charger_test_and_xiaomi_chain() {
    Survey a;
    SvCtx c = kOpen; c.charger_test = true;
    a.start(c, 0);
    for (unsigned f = 0; f < kSvFields; f++) CHECK_EQ(int(why(a, SvField(f))), int(SvWhy::ChargerTest));
    CHECK_EQ(int(a.poll(10, true, true)), int(SvAct::None));
    Survey b;
    c = kOpen; c.xiaomi_chain = true;
    b.start(c, 0);
    for (unsigned f = 0; f < kSvFields; f++) CHECK_EQ(int(why(b, SvField(f))), int(SvWhy::XiaomiChain));
    CHECK_EQ(int(b.poll(10, true, true)), int(SvAct::None));
    // inline wins over a test that happens to run, a test over the Xiaomi chain
    Survey d;
    c = kOpen; c.inline_sink = true; c.charger_test = true; c.xiaomi_chain = true;
    d.start(c, 0);
    CHECK_EQ(int(why(d, SvField(SvField::Identity))), int(SvWhy::Inline));
    Survey e;
    c = kOpen; c.charger_test = true; c.xiaomi_chain = true;
    e.start(c, 0);
    CHECK_EQ(int(why(e, SvField(SvField::Identity))), int(SvWhy::ChargerTest));
}

void test_pd20_skips_the_pd3_steps() {
    Survey s;
    SvCtx c = kOpen; c.pd20 = true;
    s.start(c, 0);
    CHECK_EQ(int(st(s, SvField::CapsExt)), int(SvState::Blocked));
    CHECK_EQ(int(why(s, SvField::CapsExt)), int(SvWhy::Pd20));
    CHECK_EQ(int(why(s, SvField::MfrInfo)), int(SvWhy::Pd20));
    CHECK_EQ(int(why(s, SvField::EprList)), int(SvWhy::Pd20));
    CHECK_EQ(int(st(s, SvField::Identity)), int(SvState::Pending));
    CHECK_EQ(int(st(s, SvField::Modes)), int(SvState::Pending));
    std::uint32_t now = 0;
    const Walk w = walk(s, now);
    CHECK_EQ(w.n, 3);   // Caps, Wire, Cable: no EPR action on PD 2.0
    CHECK_EQ(int(w.acts[2]), int(SvAct::Cable));
    CHECK_EQ(int(st(s, SvField::CapsExt)), int(SvState::Blocked));   // answered fields do not touch a blocked one
}

void test_epr_list_needs_the_epr_bit() {
    Survey s;
    SvCtx c = kOpen; c.epr_capable = false;
    s.start(c, 0);
    CHECK_EQ(int(st(s, SvField::EprList)), int(SvState::Blocked));
    CHECK_EQ(int(why(s, SvField::EprList)), int(SvWhy::NoEpr));
    std::uint32_t now = 0;
    const Walk w = walk(s, now);
    CHECK_EQ(w.n, 3);
}

void test_status_mapping() {
    Survey s;
    s.start(kOpen, 0);
    s.set(SvField::Identity, SvOutcome::Answered);
    s.set(SvField::Svids, SvOutcome::Refused);   // Not_Supported, Reject or a NAK
    s.set(SvField::Modes, SvOutcome::Silent);    // timeout
    CHECK_EQ(int(st(s, SvField::Identity)), int(SvState::Got));
    CHECK_EQ(int(st(s, SvField::Svids)), int(SvState::NotSupported));
    CHECK_EQ(int(st(s, SvField::Modes)), int(SvState::NoAnswer));
    CHECK_EQ(int(st(s, SvField::MfrInfo)), int(SvState::Pending));
    // a question that never went out is not "no answer": no SVID to ask Discover Modes about, or simply not asked
    Survey u;
    u.start(kOpen, 0);
    u.set(SvField::Modes, SvOutcome::NoSvids);
    u.set(SvField::MfrInfo, SvOutcome::NotAsked);
    CHECK_EQ(int(st(u, SvField::Modes)), int(SvState::Blocked));
    CHECK_EQ(int(why(u, SvField::Modes)), int(SvWhy::NoSvids));
    CHECK_EQ(int(st(u, SvField::MfrInfo)), int(SvState::NotAsked));
    CHECK_EQ(int(u.silent()), 0);
    CHECK_EQ(int(u.blocked()), 1);
    // a second answer does not rewrite a resolved field
    s.set(SvField::Identity, SvOutcome::Silent);
    CHECK_EQ(int(st(s, SvField::Identity)), int(SvState::Got));
}

void test_finish_turns_unanswered_fields_of_the_action_into_no_answer() {
    Survey s;
    s.start(kOpen, 0);
    CHECK_EQ(int(s.poll(0, true, true)), int(SvAct::Caps));
    s.finish(5);   // the caps never came
    CHECK_EQ(int(st(s, SvField::Caps)), int(SvState::NoAnswer));
    CHECK_EQ(int(s.poll(600, true, true)), int(SvAct::Wire));
    s.set(SvField::Identity, SvOutcome::Answered);
    s.finish(700);
    CHECK_EQ(int(st(s, SvField::Identity)), int(SvState::Got));
    CHECK_EQ(int(st(s, SvField::Svids)), int(SvState::NoAnswer));
    CHECK_EQ(int(st(s, SvField::MfrInfo)), int(SvState::NoAnswer));
    CHECK_EQ(int(st(s, SvField::EprList)), int(SvState::Pending));   // not asked yet
}

void test_one_action_in_flight_and_paced() {
    Survey s;
    s.start(kOpen, 0);
    CHECK_EQ(int(s.poll(0, true, true)), int(SvAct::Caps));
    for (std::uint32_t t = 1; t < 400; t += 7) CHECK_EQ(int(s.poll(t, true, true)), int(SvAct::None));   // the first is still out
    s.set(SvField::Caps, SvOutcome::Answered);
    s.finish(400);
    CHECK_EQ(int(s.poll(401, true, true)), int(SvAct::None));                          // paced
    CHECK_EQ(int(s.poll(400 + kSurveyPaceMs - 1, true, true)), int(SvAct::None));
    CHECK_EQ(int(s.poll(400 + kSurveyPaceMs, true, true)), int(SvAct::Wire));
}

void test_never_sends_while_the_sink_is_not_ready_or_the_line_busy() {
    Survey s;
    s.start(kOpen, 0);
    CHECK_EQ(int(s.poll(10, false, true)), int(SvAct::None));    // sink mid-negotiation
    CHECK_EQ(int(s.poll(20, true, false)), int(SvAct::None));    // line not idle
    CHECK_EQ(int(s.poll(30, false, false)), int(SvAct::None));
    CHECK_EQ(int(st(s, SvField::Caps)), int(SvState::Pending));  // still waiting, not given up
    CHECK_EQ(int(s.poll(40, true, true)), int(SvAct::Caps));
    s.set(SvField::Caps, SvOutcome::Answered);
    s.finish(50);
    for (std::uint32_t t = 51; t < 4000; t += 50) CHECK_EQ(int(s.poll(t, false, true)), int(SvAct::None));
    CHECK_EQ(int(s.poll(4001, true, true)), int(SvAct::Wire));   // Ready again: it goes on
}

// The collision case: the charger reads the spoofed cable (SOP' Discover Identity, a cable auth) on the one transmitter the
// survey's SOP questions use. Every new SOP' message holds the next question for kSopQuietMs; one in flight is not cut.
void test_cable_talk_pauses_the_survey() {
    SopQuiet q;
    CHECK_EQ(q.quiet(0), true);                       // nothing seen: free
    q.see(0, 5);
    CHECK_EQ(q.quiet(5), true);                       // no new message
    q.see(1, 100);                                    // the charger asks the cable
    CHECK_EQ(q.quiet(100), false);
    CHECK_EQ(q.quiet(100 + kSopQuietMs - 1), false);
    q.see(3, 600);                                    // it keeps talking: the window restarts
    CHECK_EQ(q.quiet(100 + kSopQuietMs), false);
    CHECK_EQ(q.quiet(600 + kSopQuietMs - 1), false);
    q.see(3, 600 + kSopQuietMs);
    CHECK_EQ(q.quiet(600 + kSopQuietMs), true);
    q.see(0, 2000);                                   // a new arm resets the count: a change, so the window holds once more
    CHECK_EQ(q.quiet(2000), false);

    Survey s;
    s.start(kOpen, 0);
    std::uint32_t t = 0;
    q = SopQuiet{};
    q.see(1, t);
    for (; t < kSopQuietMs; t += 50) CHECK_EQ(int(s.poll(t, true, q.quiet(t))), int(SvAct::None));
    CHECK_EQ(int(s.poll(t, true, q.quiet(t))), int(SvAct::Caps));
    s.set(SvField::Caps, SvOutcome::Answered);
    s.finish(t);
    q.see(2, t + 100);                                // the charger re-reads the cable after the new caps
    for (std::uint32_t u = t + 100; u < t + 100 + kSopQuietMs; u += 50) CHECK_EQ(int(s.poll(u, true, q.quiet(u))), int(SvAct::None));
    CHECK_EQ(int(s.poll(t + 100 + kSopQuietMs, true, q.quiet(t + 100 + kSopQuietMs))), int(SvAct::Wire));
}

void test_a_start_without_contract_asks_nothing() {
    Survey s;
    SvCtx c = kOpen; c.contract = false;
    s.start(c, 0);
    CHECK_EQ(s.running() ? 1 : 0, 0);
    CHECK_EQ(int(s.poll(10, true, true)), int(SvAct::None));
    for (unsigned f = 0; f < kSvFields; f++) CHECK_EQ(int(st(s, SvField(f))), int(SvState::NotAsked));   // the hint stays
}

void test_the_whole_survey_is_bounded() {
    Survey s;
    s.start(kOpen, 0);
    CHECK_EQ(int(s.poll(0, true, true)), int(SvAct::Caps));      // in flight, never answered
    CHECK_EQ(int(s.poll(kSurveyTotalMs - 1, true, true)), int(SvAct::None));
    CHECK_EQ(int(s.poll(kSurveyTotalMs, true, true)), int(SvAct::Abort));   // the glue stops the sub-run
    CHECK_EQ(s.running() ? 1 : 0, 0);
    CHECK_EQ(int(st(s, SvField::Caps)), int(SvState::NoAnswer));
    for (unsigned f = 1; f < kSvFields; f++) CHECK_EQ(int(st(s, SvField(f))), int(SvState::NotAsked));   // their turn never came
    CHECK_EQ(int(s.poll(kSurveyTotalMs + 10, true, true)), int(SvAct::None));
    // a sink that never gets Ready ends the run too, never as a stuck "Reading": nothing was asked
    Survey t;
    t.start(kOpen, 100);
    for (std::uint32_t x = 100; x < 100 + kSurveyTotalMs + 50; x += 25) t.poll(x, false, true);
    CHECK_EQ(t.running() ? 1 : 0, 0);
    CHECK_EQ(int(st(t, SvField::Caps)), int(SvState::NotAsked));
}

void test_counts_and_progress() {
    Survey s;
    s.start(kOpen, 0);
    CHECK_EQ(int(s.planned()), 8);
    CHECK_EQ(int(s.resolved()), 0);
    s.set(SvField::Caps, SvOutcome::Answered);
    s.set(SvField::Identity, SvOutcome::Answered);
    s.set(SvField::Svids, SvOutcome::Refused);
    s.set(SvField::Modes, SvOutcome::Silent);
    CHECK_EQ(int(s.resolved()), 4);
    CHECK_EQ(int(s.got()), 2);
    CHECK_EQ(int(s.refused()), 1);
    CHECK_EQ(int(s.silent()), 1);
    CHECK_EQ(int(s.blocked()), 0);
    Survey p;
    SvCtx c = kOpen; c.pd20 = true;
    p.start(c, 0);
    CHECK_EQ(int(p.planned()), 5);   // CapsExt, MfrInfo and EprList are blocked, not planned
    CHECK_EQ(int(p.blocked()), 3);
}

void test_clear_forgets_the_source_view() {
    Survey s;
    std::uint32_t now = 0;
    s.start(kOpen, now);
    walk(s, now);
    s.clear();
    for (unsigned f = 0; f < kSvFields; f++) CHECK_EQ(int(st(s, SvField(f))), int(SvState::NotAsked));
    CHECK_EQ(int(s.got()), 0);
}

// A run that is cut short (a charger test took the line, the source stopped answering) ends: nothing stays Pending.
void test_abandon_ends_the_run_and_keeps_the_answers() {
    Survey s;
    std::uint32_t now = 0;
    s.start(kOpen, now);
    CHECK_EQ(int(s.poll(now, true, true)), int(SvAct::Caps));
    s.set(SvField::Caps, SvOutcome::Answered);
    s.finish(now);
    s.abandon();
    CHECK_EQ(int(s.running()), 0);
    CHECK_EQ(int(s.in_flight()), 0);
    CHECK_EQ(int(st(s, SvField::Caps)), int(SvState::Got));
    CHECK_EQ(int(st(s, SvField::Identity)), int(SvState::NotAsked));
    CHECK_EQ(int(st(s, SvField::Cable)), int(SvState::NotAsked));
    CHECK_EQ(int(s.resolved()), int(s.planned()));
    CHECK_EQ(int(s.ran()), 1);
    CHECK_EQ(int(s.poll(now + 5000, true, true)), int(SvAct::None));
    // Blocked fields keep their reason.
    Survey b;
    b.start({.contract = true, .inline_sink = false, .charger_test = false, .xiaomi_chain = false, .pd20 = true, .epr_capable = true}, now);
    b.abandon();
    CHECK_EQ(int(st(b, SvField::CapsExt)), int(SvState::Blocked));
    CHECK_EQ(int(why(b, SvField::CapsExt)), int(SvWhy::Pd20));
}

// What the Reread run says about one Wire field: answered, refused (Not_Supported / Reject / NAK), silent, or never sent.
void test_wire_outcome_maps_the_reread_masks() {
    RereadStatus rs;
    rs.ok_mask = kRereadIdentity | kRereadSvids;
    rs.skipped_mask = kRereadModes | kRereadCapsExt | kRereadMfrInfo;
    rs.notsup_mask = kRereadCapsExt;
    rs.sent_mask = kRereadIdentity | kRereadSvids | kRereadModes | kRereadCapsExt | kRereadMfrInfo;
    CHECK_EQ(int(wire_outcome(rs, SvField::Identity)), int(SvOutcome::Answered));
    CHECK_EQ(int(wire_outcome(rs, SvField::Svids)), int(SvOutcome::Answered));
    CHECK_EQ(int(wire_outcome(rs, SvField::Modes)), int(SvOutcome::Silent));
    CHECK_EQ(int(wire_outcome(rs, SvField::CapsExt)), int(SvOutcome::Refused));
    CHECK_EQ(int(wire_outcome(rs, SvField::MfrInfo)), int(SvOutcome::Silent));
    // A step that never went out (aborted run, the budget over) was not asked; Discover Modes with no SVID to name says so.
    CHECK_EQ(int(wire_outcome(RereadStatus{}, SvField::Identity)), int(SvOutcome::NotAsked));
    CHECK_EQ(int(wire_outcome(RereadStatus{}, SvField::Modes)), int(SvOutcome::NotAsked));
    rs.sent_mask = kRereadIdentity | kRereadSvids;
    rs.no_svids = true;
    CHECK_EQ(int(wire_outcome(rs, SvField::Modes)), int(SvOutcome::NoSvids));
    CHECK_EQ(int(wire_outcome(rs, SvField::MfrInfo)), int(SvOutcome::NotAsked));
    // Only the five Wire fields have a step.
    CHECK_EQ(int(wire_outcome(rs, SvField::Cable)), int(SvOutcome::NotAsked));
}


// ---- the auto read: once per attach, only on a contract the K2 owns, only while nothing else holds the link ----------------

constexpr std::uint32_t kT0 = 5000;

AutoIn owned(std::uint32_t session, bool running = false) {
    AutoIn i;
    i.session = session;
    i.contract = true;
    i.survey_running = running;
    return i;
}

// Steps the decision every 10 ms from `now` for `ms`, returns the first non-None act (None when none came).
AutoAct drive(AutoRead &a, const AutoIn &in, std::uint32_t &now, std::uint32_t ms) {
    for (std::uint32_t t = 0; t < ms; t += 10, now += 10) {
        const AutoAct r = a.step(in, now);
        if (r != AutoAct::None) return r;
    }
    return AutoAct::None;
}

void test_auto_starts_once_on_an_owned_contract_after_the_settle() {
    AutoRead a;
    std::uint32_t now = kT0;
    const AutoIn in = owned(1);
    CHECK_EQ(int(drive(a, in, now, kAutoSettleMs - 20)), int(AutoAct::None));   // the charger's own follow-up traffic settles first
    CHECK_EQ(int(drive(a, in, now, 200)), int(AutoAct::Start));
    AutoIn run = owned(1, true);
    CHECK_EQ(int(drive(a, run, now, 3000)), int(AutoAct::None));                // still reading: nothing new
    CHECK_EQ(int(drive(a, owned(1), now, 60000)), int(AutoAct::None));          // finished: never again on this attach
}

// A woken attach (fusb302::reread_start) reads the charger itself first: the auto read waits for that run to end, then runs once. It
// is not refused mid-run (the wire read cannot start beside it), which would spend the attach and leave the survey empty.
void test_auto_waits_for_the_drivers_own_reread() {
    AutoRead a;
    std::uint32_t now = kT0;
    AutoIn in = owned(1);
    in.reread_running = true;
    CHECK_EQ(int(drive(a, in, now, 20000)), int(AutoAct::None));                // the run is long past the settle: still waiting
    in.reread_running = false;
    CHECK_EQ(int(drive(a, in, now, kAutoSettleMs - 20)), int(AutoAct::None));   // the settle counts from the run's end
    CHECK_EQ(int(drive(a, in, now, 200)), int(AutoAct::Start));
}

// due(): owed from the attach's first contract until the read starts, also through the wake's own re-read (a host's idle check read
// "idle" there and its next test landed inside the read, soak 2026-12-19); not before any contract, never once spent.
void test_auto_due_from_the_contract_until_the_start() {
    AutoRead a;
    std::uint32_t now = kT0;
    AutoIn none = owned(1);
    none.contract = false;
    CHECK_EQ(int(drive(a, none, now, 100)), int(AutoAct::None));
    CHECK_EQ(int(a.due()), 0);
    CHECK_EQ(int(drive(a, owned(1), now, 100)), int(AutoAct::None));
    CHECK_EQ(int(a.due()), 1);
    AutoIn rr = owned(1);
    rr.reread_running = true;
    CHECK_EQ(int(drive(a, rr, now, 500)), int(AutoAct::None));
    CHECK_EQ(int(a.due()), 1);
    CHECK_EQ(int(drive(a, owned(1), now, kAutoSettleMs + 20)), int(AutoAct::Start));
    CHECK_EQ(int(a.due()), 0);
    CHECK_EQ(int(drive(a, owned(1, true), now, 500)), int(AutoAct::None));
    CHECK_EQ(int(a.due()), 0);
    CHECK_EQ(int(drive(a, owned(2), now, 10)), int(AutoAct::None));   // a new attach: owed again once its contract is held
    CHECK_EQ(int(a.due()), 1);
}

void test_auto_never_runs_without_a_contract_of_our_own() {
    AutoRead a;
    std::uint32_t now = kT0;
    AutoIn passive = owned(1);
    passive.contract = false;   // sniffed only (PAS / inline): no Request of ours
    CHECK_EQ(int(drive(a, passive, now, 30000)), int(AutoAct::None));
    // The contract shows up later on the same attach: it asks then.
    CHECK_EQ(int(drive(a, owned(1), now, 3000)), int(AutoAct::Start));
}

void test_auto_never_runs_inline_or_beside_a_tool() {
    for (SvWhy w : {SvWhy::Inline, SvWhy::ChargerTest}) {
        AutoRead a;
        std::uint32_t now = kT0;
        AutoIn in = owned(1);
        in.block = w;
        CHECK_EQ(int(drive(a, in, now, 5000)), int(AutoAct::None));
        // The block clears later on the same attach: this attach was spent, the K2 does not ask over a user's tool afterwards.
        CHECK_EQ(int(drive(a, owned(1), now, 20000)), int(AutoAct::None));
        CHECK_EQ(int(drive(a, owned(2), now, 3000)), int(AutoAct::Start));   // the next attach is free again
    }
}

void test_auto_aborts_at_once_when_the_link_stops_being_ours() {
    AutoRead a;
    std::uint32_t now = kT0;
    CHECK_EQ(int(drive(a, owned(1), now, 3000)), int(AutoAct::Start));
    AutoIn run = owned(1, true);
    CHECK_EQ(int(drive(a, run, now, 500)), int(AutoAct::None));
    run.block = SvWhy::Inline;   // load current or a foreign Request
    CHECK_EQ(int(a.step(run, now)), int(AutoAct::Abort));
    now += 10;
    CHECK_EQ(int(a.step(run, now)), int(AutoAct::None));   // one Abort, no restart on the same attach
    CHECK_EQ(int(drive(a, owned(1), now, 20000)), int(AutoAct::None));
}

// HW 2026-12-03: the source Soft_Resets mid-read (the sink renegotiates on the same attach). That is no load and no tool: the
// running read waits for the new contract (Survey::poll sends only on Ready) instead of stopping.
void test_auto_rides_out_a_source_renegotiation() {
    AutoRead a;
    std::uint32_t now = kT0;
    CHECK_EQ(int(drive(a, owned(1), now, 3000)), int(AutoAct::Start));
    AutoIn run = owned(1, true);
    run.contract = false;            // Soft_Reset: the sink is requesting again
    run.block = SvWhy::ChargerTest;  // the link gate reads the negotiation as busy
    run.negotiating = true;
    CHECK_EQ(int(drive(a, run, now, 500)), int(AutoAct::None));
    CHECK_EQ(int(drive(a, owned(1, true), now, 500)), int(AutoAct::None));   // Ready again: still the same read
    run = owned(1, true);
    run.block = SvWhy::Inline;       // a real load still stops it
    CHECK_EQ(int(a.step(run, now)), int(AutoAct::Abort));
}

void test_auto_abort_keeps_answers_and_blocks_the_rest_inline() {
    Survey s;
    SvCtx c = kOpen;
    s.start_auto(c, 1000);
    CHECK_EQ(int(st(s, SvField::Caps)), int(SvState::Got));      // the caps are the ones the K2 holds
    CHECK_EQ(int(st(s, SvField::Cable)), int(SvState::NotAsked));  // the cable is left alone
    CHECK_EQ(int(s.poll(1300, true, true)), int(SvAct::Wire));
    s.set(SvField::Identity, SvOutcome::Answered);
    s.set(SvField::Svids, SvOutcome::Refused);
    s.block_open(SvWhy::Inline);
    CHECK_EQ(int(st(s, SvField::Identity)), int(SvState::Got));
    CHECK_EQ(int(st(s, SvField::Svids)), int(SvState::NotSupported));
    for (SvField f : {SvField::Modes, SvField::CapsExt, SvField::MfrInfo, SvField::EprList}) {
        CHECK_EQ(int(st(s, f)), int(SvState::Blocked));
        CHECK_EQ(int(why(s, f)), int(SvWhy::Inline));
    }
    CHECK_EQ(int(st(s, SvField::Cable)), int(SvState::NotAsked));
    CHECK_EQ(s.running() ? 1 : 0, 0);
    CHECK_EQ(int(s.poll(9000, true, true)), int(SvAct::None));   // nothing more is handed out
    CHECK_EQ(int(s.wire_mask()), int(kRereadIdentity | kRereadSvids));
}

void test_auto_plan_asks_only_what_the_source_can_answer() {
    Survey s;
    SvCtx c = kOpen;
    c.epr_capable = false;
    s.start_auto(c, 1000);
    CHECK_EQ(int(s.wire_mask()), int(kRereadIdentity | kRereadSvids | kRereadModes | kRereadCapsExt | kRereadMfrInfo));
    CHECK_EQ(int(st(s, SvField::EprList)), int(SvState::Blocked));
    CHECK_EQ(s.planned(), 6u);     // caps (held) + the five wire fields
    CHECK_EQ(s.resolved(), 1u);
    Survey p;
    c.pd20 = true;
    p.start_auto(c, 1000);
    CHECK_EQ(int(p.wire_mask()), int(kRereadIdentity | kRereadSvids | kRereadModes));   // no extended messages in PD 2.0
    CHECK_EQ(p.planned(), 4u);
    Survey e;
    e.start_auto(kOpen, 1000);
    CHECK_EQ(e.planned(), 7u);     // plus the EPR list on an EPR-capable source
    // Never a Cable action, never a Caps action: nothing for the glue to send but the wire and the EPR gate.
    std::uint32_t now = 1000;
    SvAct seen[4];
    int n = 0;
    for (int guard = 0; guard < 400 && e.running(); guard++) {
        const SvAct x = e.poll(now, true, true);
        now += 10;
        if (x == SvAct::None) continue;
        seen[n++] = x;
        if (x == SvAct::Wire) for (SvField f : {SvField::Identity, SvField::Svids, SvField::Modes, SvField::CapsExt, SvField::MfrInfo}) e.set(f, SvOutcome::Answered);
        if (x == SvAct::Epr) e.set(SvField::EprList, SvOutcome::Answered);
        e.finish(now);
    }
    CHECK_EQ(n, 2);
    CHECK_EQ(int(seen[0]), int(SvAct::Wire));
    CHECK_EQ(int(seen[1]), int(SvAct::Epr));
}

void test_auto_runs_again_on_a_reattach() {
    AutoRead a;
    std::uint32_t now = kT0;
    CHECK_EQ(int(drive(a, owned(1), now, 3000)), int(AutoAct::Start));
    CHECK_EQ(int(drive(a, owned(1), now, 3000)), int(AutoAct::None));
    AutoIn gone;   // the detach: a session of its own, no contract
    gone.session = 2;
    CHECK_EQ(int(drive(a, gone, now, 3000)), int(AutoAct::None));
    CHECK_EQ(int(drive(a, owned(3), now, 3000)), int(AutoAct::Start));
}

void test_auto_does_not_loop_on_a_charger_that_resets_on_the_questions() {
    AutoRead a;
    std::uint32_t now = kT0;
    CHECK_EQ(int(drive(a, owned(1), now, 3000)), int(AutoAct::Start));
    CHECK_EQ(int(drive(a, owned(1, true), now, 500)), int(AutoAct::None));
    AutoIn gone;   // the link went away while the read was in flight
    gone.session = 2;
    gone.survey_running = true;
    CHECK_EQ(int(a.step(gone, now)), int(AutoAct::None));
    now += 400;   // the charger comes straight back
    CHECK_EQ(int(drive(a, owned(3), now, 4000)), int(AutoAct::None));   // skipped once: no read-reset-read loop
    // A later, deliberate attach (well after the loss) asks again.
    now += kAutoLostMs;
    CHECK_EQ(int(drive(a, owned(4), now, 3000)), int(AutoAct::Start));
}

void test_a_manual_refresh_takes_the_attach() {
    AutoRead a;
    std::uint32_t now = kT0;
    CHECK_EQ(int(drive(a, owned(1), now, 300)), int(AutoAct::None));
    a.spend(1);   // a manual Refresh ran its own survey
    CHECK_EQ(int(drive(a, owned(1), now, 20000)), int(AutoAct::None));
    AutoRead b;
    CHECK_EQ(int(drive(b, owned(1, true), now, 5000)), int(AutoAct::None));   // a survey already reading is never asked over
    AutoRead c;   // a spend that names a session the decision has not seen yet
    c.spend(7);
    CHECK_EQ(int(drive(c, owned(7), now, 20000)), int(AutoAct::None));
    CHECK_EQ(int(drive(c, owned(8), now, 3000)), int(AutoAct::Start));
}

// Reset & re-read (the K2's own Hard Reset, same session): the source state and its SCEDB are gone, so the contract that follows is
// read once more, as an attach's. Hardware 2026-11-30 (ZIMI 50W bank): the PDP read "derived" after it until a pd-rescan.
void test_auto_runs_again_after_the_k2s_own_hard_reset() {
    AutoRead a;
    std::uint32_t now = kT0;
    CHECK_EQ(int(drive(a, owned(1), now, 3000)), int(AutoAct::Start));
    CHECK_EQ(int(drive(a, owned(1, true), now, 500)), int(AutoAct::None));
    CHECK_EQ(int(drive(a, owned(1), now, 3000)), int(AutoAct::None));   // read: spent
    a.rearm(1);
    // The old contract still reads Ready for a tick: nothing is counted until it drops (no read into the Hard Reset).
    CHECK_EQ(int(drive(a, owned(1), now, 3000)), int(AutoAct::None));
    AutoIn reset = owned(1);
    reset.contract = false;   // the Hard Reset: no contract, same session
    CHECK_EQ(int(drive(a, reset, now, 1500)), int(AutoAct::None));
    CHECK_EQ(int(drive(a, owned(1), now, kAutoSettleMs - 20)), int(AutoAct::None));   // the new contract settles first
    CHECK_EQ(int(drive(a, owned(1), now, 200)), int(AutoAct::Start));
    CHECK_EQ(int(drive(a, owned(1), now, 20000)), int(AutoAct::None));                // once per reset
    // asked(): the re-armed read is the user's question while pending or running, then no longer.
    AutoRead q;
    CHECK_EQ(int(drive(q, owned(1), now, 3000)), int(AutoAct::Start));
    CHECK_EQ(q.asked() ? 1 : 0, 0);   // the attach's own read
    CHECK_EQ(int(drive(q, owned(1, true), now, 500)), int(AutoAct::None));
    CHECK_EQ(int(drive(q, owned(1), now, 100)), int(AutoAct::None));
    q.rearm(1);
    CHECK_EQ(q.asked() ? 1 : 0, 1);
    CHECK_EQ(int(drive(q, reset, now, 500)), int(AutoAct::None));
    CHECK_EQ(int(drive(q, owned(1), now, 3000)), int(AutoAct::Start));
    CHECK_EQ(q.asked() ? 1 : 0, 1);
    CHECK_EQ(int(drive(q, owned(1, true), now, 500)), int(AutoAct::None));
    CHECK_EQ(q.asked() ? 1 : 0, 1);   // still reading
    CHECK_EQ(int(drive(q, owned(1), now, 100)), int(AutoAct::None));
    CHECK_EQ(q.asked() ? 1 : 0, 0);  // done
    q.rearm(1);
    q.spend(1);
    CHECK_EQ(q.asked() ? 1 : 0, 0);  // a manual Refresh took it
    q.rearm(1);
    CHECK_EQ(int(drive(q, owned(2), now, 100)), int(AutoAct::None));
    CHECK_EQ(q.asked() ? 1 : 0, 0);  // a new attach is the attach's own read
    // A manual Refresh after the reset still takes the attach.
    AutoRead b;
    CHECK_EQ(int(drive(b, owned(1), now, 3000)), int(AutoAct::Start));
    b.rearm(1);
    b.spend(1);
    CHECK_EQ(int(drive(b, reset, now, 500)), int(AutoAct::None));
    CHECK_EQ(int(drive(b, owned(1), now, 20000)), int(AutoAct::None));
    // The same gates: a block at the new contract's first Ready spends it.
    AutoRead c;
    CHECK_EQ(int(drive(c, owned(1), now, 3000)), int(AutoAct::Start));
    c.rearm(1);
    CHECK_EQ(int(drive(c, reset, now, 500)), int(AutoAct::None));
    AutoIn blocked = owned(1);
    blocked.block = SvWhy::Inline;
    CHECK_EQ(int(drive(c, blocked, now, 3000)), int(AutoAct::None));
    CHECK_EQ(int(drive(c, owned(1), now, 20000)), int(AutoAct::None));
}

}  // namespace

// HW 2026-12-15 (Baseus 140W, Reset & re-read): the Charger overview's wake ran a CC-cycle Refresh inside the reset's re-read,
// before any contract. That Refresh asked nothing, so it must not spend the auto read the reset re-armed: the contract that
// follows is still read once (its EPR list included). A Refresh that asked its fields does spend it.
void test_auto_refresh_that_asked_nothing_leaves_it_owed() {
    for (bool asked : {false, true}) {
        AutoRead a;
        std::uint32_t now = kT0;
        a.rearm(1);
        AutoIn gone = owned(1);
        gone.contract = false;   // the reset dropped the old contract
        CHECK_EQ(int(drive(a, gone, now, 500)), int(AutoAct::None));
        a.refresh(1, asked);
        CHECK_EQ(int(drive(a, owned(1), now, 3000)), int(asked ? AutoAct::None : AutoAct::Start));
    }
}

int main() {
    test_auto_refresh_that_asked_nothing_leaves_it_owed();
    test_nothing_active_before_refresh();
    test_plan_order();
    test_wire_mask_is_the_plan_order_of_the_source_steps();
    test_blocked_inline_sends_nothing();
    test_blocked_charger_test_and_xiaomi_chain();
    test_pd20_skips_the_pd3_steps();
    test_epr_list_needs_the_epr_bit();
    test_status_mapping();
    test_finish_turns_unanswered_fields_of_the_action_into_no_answer();
    test_one_action_in_flight_and_paced();
    test_never_sends_while_the_sink_is_not_ready_or_the_line_busy();
    test_cable_talk_pauses_the_survey();
    test_a_start_without_contract_asks_nothing();
    test_the_whole_survey_is_bounded();
    test_counts_and_progress();
    test_clear_forgets_the_source_view();
    test_abandon_ends_the_run_and_keeps_the_answers();
    test_wire_outcome_maps_the_reread_masks();
    test_auto_starts_once_on_an_owned_contract_after_the_settle();
    test_auto_waits_for_the_drivers_own_reread();
    test_auto_due_from_the_contract_until_the_start();
    test_auto_never_runs_without_a_contract_of_our_own();
    test_auto_never_runs_inline_or_beside_a_tool();
    test_auto_aborts_at_once_when_the_link_stops_being_ours();
    test_auto_rides_out_a_source_renegotiation();
    test_auto_abort_keeps_answers_and_blocks_the_rest_inline();
    test_auto_plan_asks_only_what_the_source_can_answer();
    test_auto_runs_again_on_a_reattach();
    test_auto_does_not_loop_on_a_charger_that_resets_on_the_questions();
    test_a_manual_refresh_takes_the_attach();
    test_auto_runs_again_after_the_k2s_own_hard_reset();
    return test_report("test_pd_survey");
}
