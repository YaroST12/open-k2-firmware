// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The "K2 is hot" warning: hysteresis edges, the hold, one bad sample, an invalid reading, the override, the clock wrap.
#include "test_util.h"
#include "k2/core/mcu_heat.hpp"

using namespace k2::mcuheat;

namespace {

// One counted sample per call, a sample period apart.
struct Rig {
    Monitor m;
    std::uint32_t t = 1000;
    Change feed(int deci, bool valid = true) {
        t += kSampleMs;
        return m.update(t, valid, static_cast<std::int16_t>(deci));
    }
    // n samples of one value; the last change that was not None.
    Change run(int n, int deci, bool valid = true) {
        Change last = Change::None;
        for (int i = 0; i < n; ++i) {
            const Change c = feed(deci, valid);
            if (c != Change::None) last = c;
        }
        return last;
    }
};
int ch(Change c) { return static_cast<int>(c); }

void test_limits() {
    CHECK_EQ(kOnDeciC, 750);
    CHECK_EQ(kOffDeciC, 700);
    CHECK_EQ(kHoldSamples >= 3, true);
    Monitor zero;   // boot: off, not injected
    CHECK_EQ(zero.hot(), 0);
    CHECK_EQ(zero.injected(), 0);
}

void test_hysteresis_edges() {
    Rig r;
    CHECK_EQ(ch(r.run(60, 749)), ch(Change::None));
    CHECK_EQ(r.m.hot(), 0);
    CHECK_EQ(ch(r.run(kHoldSamples, 750)), ch(Change::Set));
    CHECK_EQ(r.m.hot(), 1);
    CHECK_EQ(r.m.degrees(), 75);
    CHECK_EQ(ch(r.run(60, 700)), ch(Change::None));   // at the off limit it stays
    CHECK_EQ(r.m.hot(), 1);
    CHECK_EQ(r.m.degrees(), 70);
    CHECK_EQ(ch(r.run(kHoldSamples, 699)), ch(Change::Cleared));
    CHECK_EQ(r.m.hot(), 0);
    CHECK_EQ(ch(r.run(60, 749)), ch(Change::None));   // back inside the band: stays off
    CHECK_EQ(r.m.hot(), 0);
}

void test_hold() {
    Rig r;
    CHECK_EQ(ch(r.run(kHoldSamples - 1, 800)), ch(Change::None));
    CHECK_EQ(r.m.hot(), 0);
    CHECK_EQ(ch(r.feed(800)), ch(Change::Set));
    CHECK_EQ(ch(r.run(kHoldSamples - 1, 600)), ch(Change::None));
    CHECK_EQ(r.m.hot(), 1);
    CHECK_EQ(r.m.degrees(), 80);   // the text keeps the last hot reading through the clearing hold
    CHECK_EQ(ch(r.feed(600)), ch(Change::Cleared));
}

// The main loop calls far more often than once a sample period: only one call per period counts.
void test_fast_calls_do_not_shorten_the_hold() {
    Monitor m;
    std::uint32_t t = 5000;
    Change got = Change::None;
    std::uint32_t set_at = 0;
    for (; t < 5000 + 20 * kSampleMs && got == Change::None; t += 7) {
        got = m.update(t, true, 800);
        if (got == Change::Set) set_at = t;
    }
    CHECK_EQ(ch(got), ch(Change::Set));
    CHECK_EQ(set_at - 5000 >= (kHoldSamples - 1u) * kSampleMs, true);
    CHECK_EQ(set_at - 5000 < kHoldSamples * kSampleMs + 100u, true);
}

void test_one_bad_sample() {
    Rig r;
    r.run(10, 500);
    CHECK_EQ(ch(r.feed(1400)), ch(Change::None));   // a spike sets nothing
    CHECK_EQ(ch(r.run(10, 500)), ch(Change::None));
    CHECK_EQ(r.m.hot(), 0);
    r.run(kHoldSamples, 760);
    CHECK_EQ(r.m.hot(), 1);
    CHECK_EQ(ch(r.feed(200)), ch(Change::None));    // a dip clears nothing
    CHECK_EQ(r.m.degrees(), 76);
    CHECK_EQ(ch(r.run(kHoldSamples - 1, 760)), ch(Change::None));
    CHECK_EQ(ch(r.feed(200)), ch(Change::None));    // nor two dips with hot readings between them
    CHECK_EQ(r.m.hot(), 1);
}

void test_invalid() {
    Rig r;
    CHECK_EQ(ch(r.run(60, 1400, false)), ch(Change::None));   // never raises
    CHECK_EQ(r.m.hot(), 0);
    r.run(kHoldSamples - 1, 800);
    CHECK_EQ(ch(r.feed(800, false)), ch(Change::None));       // and breaks a count towards it
    CHECK_EQ(ch(r.run(kHoldSamples - 1, 800)), ch(Change::None));
    CHECK_EQ(ch(r.feed(800)), ch(Change::Set));
    CHECK_EQ(ch(r.feed(0, false)), ch(Change::None));         // one lost reading keeps it
    CHECK_EQ(r.m.hot(), 1);
    r.feed(800);
    CHECK_EQ(ch(r.run(kHoldSamples - 1, 0, false)), ch(Change::None));
    CHECK_EQ(ch(r.feed(0, false)), ch(Change::Lost));         // a sensor that stopped answering does not hold it
    CHECK_EQ(r.m.hot(), 0);
}

void test_override() {
    Rig r;
    r.run(10, 450);
    r.m.inject(800);
    CHECK_EQ(r.m.injected(), 1);
    CHECK_EQ(ch(r.run(kHoldSamples - 1, 450)), ch(Change::None));
    CHECK_EQ(ch(r.feed(450)), ch(Change::Set));
    CHECK_EQ(r.m.degrees(), 80);
    CHECK_EQ(r.m.input_deci_c(), 800);
    r.m.inject(720);
    CHECK_EQ(ch(r.run(30, 450)), ch(Change::None));
    CHECK_EQ(r.m.degrees(), 72);
    r.m.inject(600);
    CHECK_EQ(ch(r.run(kHoldSamples, 450)), ch(Change::Cleared));
    r.m.inject(800);
    CHECK_EQ(ch(r.run(kHoldSamples, 0, false)), ch(Change::Set));   // an injected value needs no sensor
    r.m.inject(kNoInject);
    CHECK_EQ(r.m.injected(), 0);
    CHECK_EQ(ch(r.run(kHoldSamples, 450)), ch(Change::Cleared));    // off: back to the sensor
    CHECK_EQ(r.m.input_deci_c(), 450);
}

// A change of the override starts its hold anew: two readings of the old value do not count for the new one.
void test_override_restarts_the_hold() {
    Rig r;
    r.run(kHoldSamples - 1, 800);
    r.m.inject(800);
    CHECK_EQ(ch(r.run(kHoldSamples - 1, 800)), ch(Change::None));
    CHECK_EQ(ch(r.feed(800)), ch(Change::Set));
}

void test_clock_wrap() {
    Rig r;
    r.t = 0xFFFFFFFFu - 2 * kSampleMs;
    CHECK_EQ(ch(r.run(kHoldSamples - 1, 800)), ch(Change::None));
    CHECK_EQ(ch(r.feed(800)), ch(Change::Set));
    Monitor m;
    m.update(0xFFFFFF00u, true, 800);
    for (int i = 0; i < 100; ++i) m.update(0x00000010u, true, 800);   // under a period after it, across the wrap
    CHECK_EQ(m.hot(), 0);
}

}  // namespace

int main() {
    test_limits();
    test_hysteresis_edges();
    test_hold();
    test_fast_calls_do_not_shorten_the_hold();
    test_one_bad_sample();
    test_invalid();
    test_override();
    test_override_restarts_the_hold();
    test_clock_wrap();
    return test_report("mcu_heat");
}
