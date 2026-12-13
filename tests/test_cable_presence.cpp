// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// k2::cablepres: the cable presence check's guards, schedule and miss debounce (k2/pd/cable_presence.hpp).
#include "k2/pd/cable_presence.hpp"
#include <cstdio>
#include "test_util.h"

using namespace k2;
using cablepres::Act;
using cablepres::Gate;
using cablepres::Seen;
using cablepres::Watch;
using raclass::PullDown;

static Gate open_gate() { return {true, true, true, true, true, true, true}; }
static int val(Act a) { return int(a); }

// Every guard alone stops the pulse.
static void test_each_guard_alone_blocks() {
    CHECK_COND(cablepres::clear(open_gate()));
    bool Gate::*const fields[] = {&Gate::shown, &Gate::cable_live, &Gate::vbus_dark, &Gate::detached, &Gate::not_inline,
                                  &Gate::port_quiet, &Gate::free};
    for (bool Gate::*f : fields) {
        Gate g = open_gate();
        g.*f = false;
        CHECK_COND(!cablepres::clear(g));
        Watch w;
        for (std::uint32_t t = 0; t <= 20000; t += 100) CHECK_EQ(val(w.step(g, false, t)), val(Act::None));
    }
}

// One pulse per 3 s, the first a full period after the gate clears; orientation A only looks.
static void test_the_schedule() {
    Watch w;
    const Gate g = open_gate();
    int pulses = 0;
    std::uint32_t first = 0;
    for (std::uint32_t t = 1000; t <= 10000; t += 100) {
        if (w.step(g, false, t) == Act::Pulse) { if (!pulses) first = t; pulses++; }
    }
    CHECK_EQ(int(first), 4000);
    CHECK_EQ(pulses, 3);   // 4000, 7000, 10000
    Watch a;
    CHECK_EQ(val(a.step(g, true, 0)), val(Act::None));
    CHECK_EQ(val(a.step(g, true, 3000)), val(Act::Look));
}

// A guard that drops restarts the wait: the first check after it is a full period later.
static void test_a_dropped_guard_restarts_the_period() {
    Watch w;
    Gate g = open_gate();
    CHECK_EQ(val(w.step(g, false, 0)), val(Act::None));
    CHECK_EQ(val(w.step(g, false, 2900)), val(Act::None));
    g.free = false;
    CHECK_EQ(val(w.step(g, false, 3000)), val(Act::None));
    g.free = true;
    CHECK_EQ(val(w.step(g, false, 3100)), val(Act::None));
    CHECK_EQ(val(w.step(g, false, 6000)), val(Act::None));
    CHECK_EQ(val(w.step(g, false, 6100)), val(Act::Pulse));
}

// Two "none" verdicts in a row = gone, reported once; a chip seen, a refusal or an unclear run in between starts over.
static void test_two_misses_in_a_row() {
    Watch w;
    CHECK_COND(!w.take(cablepres::seen(PullDown::None)));
    CHECK_COND(w.take(cablepres::seen(PullDown::None)));
    CHECK_COND(!w.take(cablepres::seen(PullDown::None)));   // counted again from zero
    const PullDown breakers[] = {PullDown::Cc1, PullDown::Cc2, PullDown::NotProbed, PullDown::Unclear};
    for (PullDown b : breakers) {
        Watch v;
        CHECK_COND(!v.take(cablepres::seen(PullDown::None)));
        CHECK_COND(!v.take(cablepres::seen(b)));
        CHECK_COND(!v.take(cablepres::seen(PullDown::None)));
        CHECK_COND(v.take(cablepres::seen(PullDown::None)));
    }
}

// A guard that drops also clears the miss count.
static void test_a_dropped_guard_clears_the_misses() {
    Watch w;
    Gate g = open_gate();
    w.step(g, false, 0);
    CHECK_EQ(val(w.step(g, false, 3000)), val(Act::Pulse));
    CHECK_COND(!w.take(Seen::Absent));
    g.shown = false;   // the page was left
    w.step(g, false, 3100);
    g.shown = true;
    w.step(g, false, 3200);
    CHECK_EQ(val(w.step(g, false, 6200)), val(Act::Pulse));
    CHECK_COND(!w.take(Seen::Absent));
    CHECK_COND(w.take(Seen::Absent));
}

// A gap in the calls (the page covered by a menu, so not updated) restarts like a dropped guard, misses included.
static void test_a_gap_in_the_calls_restarts() {
    Watch w;
    const Gate g = open_gate();
    w.step(g, false, 0);
    CHECK_EQ(val(w.step(g, false, 3000)), val(Act::Pulse));
    CHECK_COND(!w.take(Seen::Absent));
    CHECK_EQ(val(w.step(g, false, 9000)), val(Act::None));   // back after 6 s away: a fresh period
    CHECK_EQ(val(w.step(g, false, 11900)), val(Act::None));
    CHECK_EQ(val(w.step(g, false, 12000)), val(Act::Pulse));
    CHECK_COND(!w.take(Seen::Absent));                        // the miss before the gap does not count
    CHECK_COND(w.take(Seen::Absent));
}

// The verdict and level mappings, on the measured levels (docs/hardware/PORTS.md: bias 1635-1712 mV, collapsed 0 mV).
static void test_the_mappings() {
    CHECK_EQ(int(cablepres::seen(PullDown::Cc1)), int(Seen::Present));
    CHECK_EQ(int(cablepres::seen(PullDown::Cc2)), int(Seen::Present));
    CHECK_EQ(int(cablepres::seen(PullDown::None)), int(Seen::Absent));
    CHECK_EQ(int(cablepres::seen(PullDown::NotProbed)), int(Seen::Unknown));
    CHECK_EQ(int(cablepres::seen(PullDown::Unclear)), int(Seen::Unknown));
    CHECK_EQ(int(cablepres::seen_cc2(0)), int(Seen::Present));
    CHECK_EQ(int(cablepres::seen_cc2(399)), int(Seen::Present));
    CHECK_EQ(int(cablepres::seen_cc2(1690)), int(Seen::Absent));
    CHECK_EQ(int(cablepres::seen_cc2(1400)), int(Seen::Absent));
    CHECK_EQ(int(cablepres::seen_cc2(2000)), int(Seen::Absent));
    CHECK_EQ(int(cablepres::seen_cc2(1000)), int(Seen::Unknown));   // an Rp over the Ra: something else is on the line
    CHECK_EQ(int(cablepres::seen_cc2(3300)), int(Seen::Unknown));
    CHECK_EQ(int(cablepres::seen_cc2(-1)), int(Seen::Unknown));
}

int main() {
    test_each_guard_alone_blocks();
    test_the_schedule();
    test_a_dropped_guard_restarts_the_period();
    test_two_misses_in_a_row();
    test_a_dropped_guard_clears_the_misses();
    test_a_gap_in_the_calls_restarts();
    test_the_mappings();
    return test_report("test_cable_presence");
}
