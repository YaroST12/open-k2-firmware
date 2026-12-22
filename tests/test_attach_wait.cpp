// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// `pd attach <mv>` from an open Rd (k2/core/attach_wait.hpp): the level is kept until the source's list is answered, asked
// once, for a bounded time, and dropped by everything that means the host no longer wants it or no longer may have it.
#include "test_util.h"
#include "k2/core/attach_wait.hpp"

using namespace k2;
using attach_wait::Act;

namespace {
attach_wait::Facts world(std::uint32_t now) {
    attach_wait::Facts f;
    f.now = now;
    f.vbus_mv = 0;
    return f;
}

void the_level_is_asked_once_when_the_list_is_answered() {
    attach_wait::Wait w;
    CHECK_COND(w.arm(9000, 2000, 1000));
    CHECK_COND(w.pending());
    auto f = world(1100);
    CHECK_COND(w.poll(f) == Act::Wait);            // no VBUS, no contract yet
    f.now = 1400; f.vbus_mv = 5000;
    CHECK_COND(w.poll(f) == Act::Wait);            // VBUS up, the 5 V Request still in flight
    f.now = 1500; f.ready = true;
    CHECK_COND(w.poll(f) == Act::Ask);
    CHECK_EQ(w.mv(), 9000);
    CHECK_EQ(w.ma(), 2000);
    w.drop();
    CHECK_COND(!w.pending());
    CHECK_COND(w.poll(f) == Act::None);            // asked once
}

void five_volts_is_nothing_to_keep() {
    attach_wait::Wait w;
    CHECK_COND(!w.arm(5000, 0, 0));
    CHECK_COND(!w.arm(0, 0, 0));
    CHECK_COND(!w.pending());
    CHECK_COND(w.poll(world(0)) == Act::None);
}

void the_wait_is_bounded() {
    attach_wait::Wait w;
    CHECK_COND(w.arm(20000, 0, 0xFFFFF000u));                 // across the clock wrap
    CHECK_COND(w.poll(world(0xFFFFF000u + attach_wait::kWaitMs - 1)) == Act::Wait);
    CHECK_COND(w.poll(world(0xFFFFF000u + attach_wait::kWaitMs)) == Act::Timeout);
    CHECK_COND(!w.pending());
    auto f = world(0xFFFFF000u + attach_wait::kWaitMs + 1);
    f.ready = true; f.vbus_mv = 5000;
    CHECK_COND(w.poll(f) == Act::None);                       // a list after the wait is not answered with the old level
}

void a_source_that_goes_takes_the_level_with_it() {
    attach_wait::Wait w;
    CHECK_COND(w.arm(9000, 0, 0));
    auto f = world(100);
    f.vbus_mv = 5000;
    CHECK_COND(w.poll(f) == Act::Wait);
    f.now = 600; f.vbus_mv = 200;                        // unplugged (or a Hard Reset): the next source is another question
    CHECK_COND(w.poll(f) == Act::Gone);
    CHECK_COND(!w.pending());
    CHECK_COND(w.arm(9000, 0, 700));
    f.now = 800; f.vbus_mv = -1; f.ready = false;        // the meter did not answer: not a departure
    CHECK_COND(w.poll(f) == Act::Wait);
}

void blocked_ports_and_another_request_drop_it() {
    for (int k = 0; k < 2; k++) {
        attach_wait::Wait w;
        CHECK_COND(w.arm(9000, 0, 0));
        auto f = world(100);
        f.vbus_mv = 5000; f.ready = true;
        (k == 0 ? f.blocked : f.other_request) = true;   // inline / a run / a fuse; somebody else's Request
        CHECK_COND(w.poll(f) == Act::Blocked);                // even with the list in: never asked
        CHECK_COND(!w.pending());
    }
}

void a_stop_a_detach_or_another_command_drops_it() {
    attach_wait::Wait w;
    CHECK_COND(w.arm(9000, 0, 0));
    w.drop();
    auto f = world(10);
    f.vbus_mv = 5000; f.ready = true;
    CHECK_COND(w.poll(f) == Act::None);
    CHECK_COND(w.arm(9000, 0, 20));                           // a new attach replaces the old level
    CHECK_COND(w.arm(15000, 0, 30));
    CHECK_EQ(w.mv(), 15000);
}
}  // namespace

int main() {
    the_level_is_asked_once_when_the_list_is_answered();
    five_volts_is_nothing_to_keep();
    the_wait_is_bounded();
    a_source_that_goes_takes_the_level_with_it();
    blocked_ports_and_another_request_drop_it();
    a_stop_a_detach_or_another_command_drops_it();
    return test_report("test_attach_wait");
}
