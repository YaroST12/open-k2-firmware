// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the Link's presented read (k2/pd/present_read.hpp): the gap, the wait for the K2's own contract, the survey.
#include "k2/pd/present_read.hpp"
#include "test_util.h"

using namespace k2::pd;

namespace {

PresentRead::In at(std::uint32_t now, bool ready = false, bool reread = false, bool survey = false) {
    PresentRead::In in;
    in.now = now;
    in.ready = ready;
    in.reread_running = reread;
    in.survey_running = survey;
    return in;
}

void test_the_gap_then_the_contract_then_the_survey() {
    PresentRead p;
    CHECK_EQ(p.active(), false);
    CHECK_EQ(int(p.step(at(0))), int(PresentRead::Act::None));
    p.begin_gap(1000);
    CHECK_EQ(p.active(), true);
    CHECK_EQ(p.ra_phase(), true);
    CHECK_EQ(int(p.step(at(1000 + kRdOffGapMs - 1))), int(PresentRead::Act::None));
    CHECK_EQ(int(p.step(at(1000 + kRdOffGapMs))), int(PresentRead::Act::RdBack));
    std::uint32_t t = 1000 + kRdOffGapMs;
    CHECK_EQ(p.gap(), false);
    CHECK_EQ(int(p.step(at(t + 300, true, true))), int(PresentRead::Act::None));   // the re-read still holds the wire
    CHECK_EQ(int(p.step(at(t + 400, true))), int(PresentRead::Act::None));         // settling
    CHECK_EQ(int(p.step(at(t + 400 + kPresentSettleMs - 1, true))), int(PresentRead::Act::None));
    CHECK_EQ(int(p.step(at(t + 400 + kPresentSettleMs, true))), int(PresentRead::Act::Release));
    CHECK_EQ(p.timed_out(), false);
    CHECK_EQ(p.ra_phase(), false);
    t += 400 + kPresentSettleMs;
    CHECK_EQ(int(p.step(at(t + 10, true, false, true))), int(PresentRead::Act::None));
    CHECK_EQ(int(p.step(at(t + 3000, true))), int(PresentRead::Act::Done));
    CHECK_EQ(p.active(), false);
}

void test_a_contract_that_drops_restarts_the_settle() {
    PresentRead p;
    p.begin_wait(0);
    CHECK_EQ(int(p.step(at(100, true))), int(PresentRead::Act::None));
    CHECK_EQ(int(p.step(at(500, false))), int(PresentRead::Act::None));   // a Hard Reset of the source: not settled
    CHECK_EQ(int(p.step(at(600, true))), int(PresentRead::Act::None));
    CHECK_EQ(int(p.step(at(600 + kPresentSettleMs - 1, true))), int(PresentRead::Act::None));
    CHECK_EQ(int(p.step(at(600 + kPresentSettleMs, true))), int(PresentRead::Act::Release));
}

void test_no_contract_ends_the_wait_at_its_bound() {
    PresentRead p;
    p.begin_wait(0);
    CHECK_EQ(int(p.step(at(kPresentWaitMs - 1))), int(PresentRead::Act::None));
    CHECK_EQ(int(p.step(at(kPresentWaitMs))), int(PresentRead::Act::Release));
    CHECK_EQ(p.timed_out(), true);
    CHECK_EQ(int(p.step(at(kPresentWaitMs + 1))), int(PresentRead::Act::Done));   // no survey ran
}

void test_a_stuck_survey_ends_the_read() {
    PresentRead p;
    p.begin_wait(0);
    (void)p.step(at(1, true));
    CHECK_EQ(int(p.step(at(1 + kPresentSettleMs, true))), int(PresentRead::Act::Release));
    const std::uint32_t t = 1 + kPresentSettleMs;
    CHECK_EQ(int(p.step(at(t + kPresentSurveyMs - 1, true, false, true))), int(PresentRead::Act::None));
    CHECK_EQ(int(p.step(at(t + kPresentSurveyMs, true, false, true))), int(PresentRead::Act::Done));
}

// The charger still talks to the spoofed cable (its discovery, a cable auth): the Ra stays and nothing is asked until it is quiet.
void test_cable_talk_holds_the_release() {
    PresentRead p;
    p.begin_wait(0);
    PresentRead::In in = at(100, true);
    in.sop_quiet = false;
    CHECK_EQ(int(p.step(in)), int(PresentRead::Act::None));
    in.now = 100 + kPresentSettleMs + 500;
    CHECK_EQ(int(p.step(in)), int(PresentRead::Act::None));   // ready long enough, but the line is not quiet
    CHECK_EQ(p.ra_phase(), true);
    in.sop_quiet = true;
    in.now += 10;
    CHECK_EQ(int(p.step(in)), int(PresentRead::Act::None));   // the settle starts when the talk ends
    in.now += kPresentSettleMs;
    CHECK_EQ(int(p.step(in)), int(PresentRead::Act::Release));
    CHECK_EQ(p.timed_out(), false);
}

void test_cancel() {
    PresentRead p;
    p.begin_gap(0);
    p.cancel();
    CHECK_EQ(p.active(), false);
    CHECK_EQ(int(p.step(at(kRdOffGapMs))), int(PresentRead::Act::None));
}

}  // namespace

int main() {
    test_the_gap_then_the_contract_then_the_survey();
    test_a_contract_that_drops_restarts_the_settle();
    test_no_contract_ends_the_wait_at_its_bound();
    test_a_stuck_survey_ends_the_read();
    test_cable_talk_holds_the_release();
    test_cancel();
    return test_report("test_present_read");
}
