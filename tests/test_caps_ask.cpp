// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the Get_Source_Cap after a presented cable was read (k2/pd/caps_ask.hpp): caps before the read, caps after.
#include "k2/pd/caps_ask.hpp"
#include "test_util.h"

using namespace k2::pd;

namespace {

CapsAsk::In at(std::uint32_t now, std::uint32_t rx, bool ready = true) {
    CapsAsk::In in;
    in.now = now;
    in.caps_rx = rx;
    in.ready = ready;
    return in;
}

// The OnePlus sequence: the first list (6 PDOs) came before the cable read counted; the ask brings the second (7), the sink re-requests.
void test_the_answer_after_the_read_is_awaited() {
    CapsAsk a;
    CHECK_EQ(a.due(), false);
    CHECK_EQ(int(a.poll(at(0, 1))), int(CapsAsk::End::None));
    a.begin(100);
    CHECK_EQ(a.due(), true);
    a.sent(Err::Ok, at(100, 1));
    CHECK_EQ(a.due(), false);
    CHECK_EQ(int(a.poll(at(101, 1))), int(CapsAsk::End::None));          // asked, no answer yet
    CHECK_EQ(int(a.poll(at(105, 2, false))), int(CapsAsk::End::None));   // the answer, the sink's Request on it in flight
    CHECK_EQ(int(a.poll(at(240, 2))), int(CapsAsk::End::Fresh));
    CHECK_EQ(a.active(), false);
    CHECK_EQ(int(a.end()), int(CapsAsk::End::Fresh));
    CHECK_EQ(int(a.poll(at(241, 2))), int(CapsAsk::End::None));          // once
}

void test_a_busy_sink_is_retried_then_refused() {
    CapsAsk a;
    a.begin(0);
    a.sent(Err::Busy, at(10, 1));
    CHECK_EQ(a.due(), true);
    a.sent(Err::Busy, at(kCapsAskBusyMs - 1, 1));
    CHECK_EQ(a.due(), true);
    a.sent(Err::Ok, at(kCapsAskBusyMs - 1, 1));
    CHECK_EQ(int(a.poll(at(kCapsAskBusyMs + 50, 2))), int(CapsAsk::End::Fresh));
    a.begin(0);
    a.sent(Err::Busy, at(kCapsAskBusyMs, 1));
    CHECK_EQ(int(a.end()), int(CapsAsk::End::Refused));
    a.begin(0);
    a.sent(Err::Inline, at(1, 1));
    CHECK_EQ(int(a.end()), int(CapsAsk::End::Refused));
}

void test_nothing_to_ask_is_skipped() {
    CapsAsk a;
    a.begin(0);
    a.sent(Err::BadChoice, at(0, 1));
    CHECK_EQ(a.active(), false);
    CHECK_EQ(int(a.end()), int(CapsAsk::End::Skipped));
}

void test_no_answer_ends_at_the_bound() {
    CapsAsk a;
    a.begin(0);
    a.sent(Err::Ok, at(0, 4));
    CHECK_EQ(int(a.poll(at(kCapsAskMs - 1, 4))), int(CapsAsk::End::None));
    CHECK_EQ(int(a.poll(at(kCapsAskMs, 4))), int(CapsAsk::End::Unanswered));
    // Answered but the sink never got back to Ready in the bound: the list is fresh, the window after it judges the contract.
    a.begin(0);
    a.sent(Err::Ok, at(0, 4));
    CHECK_EQ(int(a.poll(at(kCapsAskMs, 5, false))), int(CapsAsk::End::Fresh));
}

}  // namespace

int main() {
    test_the_answer_after_the_read_is_awaited();
    test_a_busy_sink_is_retried_then_refused();
    test_nothing_to_ask_is_skipped();
    test_no_answer_ends_at_the_bound();
    return test_report("test_caps_ask");
}
