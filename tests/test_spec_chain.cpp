// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Charger test, then PD Spec: the chain decision (k2/chargertest/spec_chain.hpp).
#include <cstring>
#include <string>

#include "k2/chargertest/spec_chain.hpp"
#include "test_util.h"

using namespace k2;
namespace ct = k2::charger_test;
using spec_chain::Skip;
using spec_chain::decide;

static void test_complete_deep_run_chains() {
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Done, ct::Reason::None, ct::HandoverOutcome::NotTried)), int(Skip::None));
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Done, ct::Reason::None, ct::HandoverOutcome::FellBack)), int(Skip::None));
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Done, ct::Reason::None, ct::HandoverOutcome::StayedPd)), int(Skip::None));
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Done, ct::Reason::None, ct::HandoverOutcome::InContract)), int(Skip::None));
}

static void test_toggle_off_never_chains() {
    CHECK_EQ(int(decide(false, ct::Level::Deep, ct::State::Done, ct::Reason::None, ct::HandoverOutcome::NotTried)), int(Skip::Off));
    CHECK_EQ(int(decide(false, ct::Level::Light, ct::State::Stopped, ct::Reason::Cancelled, ct::HandoverOutcome::Fault)), int(Skip::Off));
}

static void test_only_deep_chains() {
    CHECK_EQ(int(decide(true, ct::Level::Medium, ct::State::Done, ct::Reason::None, ct::HandoverOutcome::NotTried)), int(Skip::NotDeep));
    CHECK_EQ(int(decide(true, ct::Level::Light, ct::State::Done, ct::Reason::None, ct::HandoverOutcome::NotTried)), int(Skip::NotDeep));
}

static void test_stopped_or_aborted_runs_do_not_chain() {
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Stopped, ct::Reason::Cancelled, ct::HandoverOutcome::NotTried)), int(Skip::NotComplete));
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Stopped, ct::Reason::Lost, ct::HandoverOutcome::NotTried)), int(Skip::NotComplete));
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Unsafe, ct::Reason::Release, ct::HandoverOutcome::NotTried)), int(Skip::NotComplete));
    // Done with a reason: a fault in the detach / attach phase, the output shut off, the reboot budget spent
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Done, ct::Reason::ShutOff, ct::HandoverOutcome::NotTried)), int(Skip::Aborted));
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Done, ct::Reason::Lost, ct::HandoverOutcome::NotTried)), int(Skip::Aborted));
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Done, ct::Reason::RebootLimit, ct::HandoverOutcome::FellBack)), int(Skip::Aborted));
}

static void test_failed_handover_does_not_chain() {
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Done, ct::Reason::None, ct::HandoverOutcome::Fault)), int(Skip::Handover));
    CHECK_EQ(int(decide(true, ct::Level::Deep, ct::State::Done, ct::Reason::None, ct::HandoverOutcome::Reboot)), int(Skip::Handover));
}

static void test_skip_words_fit_the_binlog() {
    for (int s = 0; s <= int(Skip::Handover); s++) {
        char buf[32];
        CHECK_COND(strpack::unpack_rt(spec_chain::skip_word(Skip(s)), buf, sizeof buf).size() <= 12);
    }
    char buf[32];
    CHECK_STR(std::string(strpack::unpack_rt(spec_chain::skip_word(Skip::NotDeep), buf, sizeof buf)).c_str(), "not Deep");
}

int main() {
    test_complete_deep_run_chains();
    test_toggle_off_never_chains();
    test_only_deep_chains();
    test_stopped_or_aborted_runs_do_not_chain();
    test_failed_handover_does_not_chain();
    test_skip_words_fit_the_binlog();
    return test_report("test_spec_chain");
}
