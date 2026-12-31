// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The current warnings: each limit's time, dips, the clear and its margin, both directions, a lost meter, the order with the heat
// warning, a stalled loop, the clock wrap, and a recorded SuperVOOC session.
#include <initializer_list>
#include "test_util.h"
#include "k2/core/current_warn.hpp"
#include "k2/core/mcu_heat.hpp"

using namespace k2;
using namespace k2::curwarn;

namespace {

constexpr unsigned kStep = 20;   // the meter's period
constexpr unsigned kSet10 = 1u << kOver10, kSet6 = 1u << kOver6, kClr10 = kSet10 << kCount, kClr6 = kSet6 << kCount;

struct Rig {
    Monitor m;
    std::uint32_t t = 1000;
    Rig() { m.update(t, true, 0); }
    // ms of one reading; every change seen on the way.
    unsigned run(unsigned ms, int ma, bool valid = true) {
        unsigned c = 0;
        for (unsigned i = 0; i < ms; i += kStep) c |= m.update(t += kStep, valid, ma);
        return c;
    }
};

void test_limits() {
    CHECK_EQ(kLimits[kOver10].over_ma, 10000);
    CHECK_EQ(kLimits[kOver10].on_ms, 5000);
    CHECK_EQ(kLimits[kOver6].over_ma, 6000);
    CHECK_EQ(kLimits[kOver6].on_ms, 120000);
    Monitor zero;   // boot: both off
    CHECK_EQ(zero.on(kOver10) || zero.on(kOver6), 0);
}

void test_times() {
    Rig r;
    CHECK_EQ(r.run(60000, 10000), 0);   // at a limit is not above it
    r = {};
    CHECK_EQ(r.run(4980, 10001), 0);
    CHECK_EQ(r.m.on(kOver10), 0);
    CHECK_EQ(r.run(kStep, 10001), kSet10);
    CHECK_EQ(r.m.on(kOver10), 1);
    CHECK_EQ(r.m.on(kOver6), 0);
    r = {};
    CHECK_EQ(r.run(600000, 6000), 0);
    r = {};
    CHECK_EQ(r.run(119980, 6001), 0);
    CHECK_EQ(r.run(kStep, 6001), kSet6);
    CHECK_EQ(r.m.on(kOver10), 0);
    CHECK_EQ(r.run(600000, 6001), 0);   // one change, not one per tick
}

void test_both_directions() {
    Rig r;
    CHECK_EQ(r.run(4980, -10500), 0);
    CHECK_EQ(r.run(kStep, -10500), kSet10);
    CHECK_EQ(r.m.shown_ma(kOver10), 10500);
    CHECK_EQ(r.m.peak_ma(kOver10), 10500);
    r = {};
    CHECK_EQ(r.run(60000, -7000), 0);   // a flow that turns round is the same load
    CHECK_EQ(r.run(59980, 7000), 0);
    CHECK_EQ(r.run(kStep, 7000), kSet6);
}

void test_dips() {
    Rig r;   // a short dip only stops the clock
    r.run(3000, 10500);
    CHECK_EQ(r.run(980, 5000), 0);
    CHECK_EQ(r.run(1980, 10500), 0);
    CHECK_EQ(r.run(kStep, 10500), kSet10);
    r = {};   // a longer one restarts it
    r.run(4900, 10500);
    r.run(1000, 5000);
    CHECK_EQ(r.run(4980, 10500), 0);
    CHECK_EQ(r.run(kStep, 10500), kSet10);
    r = {};
    r.run(100000, 7000);
    CHECK_EQ(r.run(4980, 0), 0);
    CHECK_EQ(r.run(19980, 7000), 0);
    CHECK_EQ(r.run(kStep, 7000), kSet6);
    r = {};
    r.run(119900, 7000);
    r.run(5000, 0);
    CHECK_EQ(r.run(119980, 7000), 0);
    CHECK_EQ(r.run(kStep, 7000), kSet6);
}

void test_clear() {
    Rig r;
    r.run(5000, 10500);
    CHECK_EQ(r.run(60000, 9800), 0);   // inside the margin it stays, and shows no current below the limit
    CHECK_EQ(r.m.on(kOver10), 1);
    CHECK_EQ(r.m.shown_ma(kOver10), 10500);
    CHECK_EQ(r.run(4980, 9799), 0);
    r.run(kStep, 9800);                // back in the margin: the delay starts over
    CHECK_EQ(r.run(4980, 9799), 0);
    CHECK_EQ(r.run(kStep, 9799), kClr10);
    CHECK_EQ(r.m.on(kOver10), 0);
    CHECK_EQ(r.m.peak_ma(kOver10), 10500);   // for the log line
    CHECK_EQ(r.run(4980, 10100), 0);         // from zero again
    CHECK_EQ(r.run(kStep, 10100), kSet10);
    CHECK_EQ(r.m.peak_ma(kOver10), 10100);   // and with its own peak

    r = {};
    r.run(120000, 6500);
    CHECK_EQ(r.run(60000, 5800), 0);
    CHECK_EQ(r.run(4980, 5799), 0);
    CHECK_EQ(r.run(kStep, 5799), kClr6);
}

// Around the limit in both directions, faster than any delay: one change.
void test_no_flicker() {
    Rig r;
    unsigned sets = 0, clears = 0;
    for (int i = 0; i < 300; ++i) {
        const unsigned c = r.run(200, i % 2 ? 9700 : 10300);
        sets += c & kSet10 ? 1 : 0;
        clears += c & kClr10 ? 1 : 0;
    }
    CHECK_EQ(sets, 1);
    CHECK_EQ(clears, 0);
}

void test_lost_meter() {
    Rig r;
    CHECK_EQ(r.run(600000, 12000, false), 0);   // a figure from a lost meter never sets it
    r = {};
    r.run(4000, 10500);
    CHECK_EQ(r.run(60000, 10500, false), 0);
    CHECK_EQ(r.run(4980, 10500), 0);            // and restarts the clock
    CHECK_EQ(r.run(kStep, 10500), kSet10);
    CHECK_EQ(r.run(4980, 10500, false), 0);     // nor does one hold it
    CHECK_EQ(r.run(kStep, 10500, false), kClr10);
}

void test_stalled_loop() {
    Rig r;
    r.m.update(r.t += kStep, true, 10500);
    CHECK_EQ(r.m.update(r.t += 60000, true, 10500), 0);   // counts as one second
    CHECK_EQ(r.run(3960, 10500), 0);
    CHECK_EQ(r.run(kStep, 10500), kSet10);
}

void test_wrap() {
    Rig r;
    r.t = 0xFFFFFFFFu - 2500u;
    r.m = {};
    r.m.update(r.t, true, 0);
    CHECK_EQ(r.run(4980, 10500), 0);
    CHECK_EQ(r.run(kStep, 10500), kSet10);
}

// The figure on screen moves once a second at most.
void test_shown_rate() {
    Rig r;
    r.run(5000, 10500);
    int moves = 0;
    std::uint16_t was = r.m.shown_ma(kOver10);
    for (int i = 0; i < 500; ++i) {
        r.run(kStep, 10100 + i);
        moves += r.m.shown_ma(kOver10) != was;
        was = r.m.shown_ma(kOver10);
    }
    CHECK_EQ(moves >= 9 && moves <= 11, 1);
    CHECK_EQ(r.m.peak_ma(kOver10), 10599);
}

void feed(unsigned ms, int ma) {
    static std::uint32_t t = 5000;
    for (unsigned i = 0; i < ms; i += kStep) poll(t += kStep, true, ma);
}
void heat(int deci) {
    static std::uint32_t t = 5000;
    for (unsigned i = 0; i < mcuheat::kHoldSamples; ++i) mcuheat::poll(t += mcuheat::kSampleMs, true, static_cast<std::int16_t>(deci));
}
bool shows(Kind k, int value) { return warning() == Warning{static_cast<std::uint16_t>(value), k}; }

void test_order() {
    CHECK_COND(!warning());
    feed(120020, 7140);
    CHECK_COND(shows(Kind::Over6, 7100));
    heat(760);
    CHECK_COND(shows(Kind::Hot, 76));       // the heat goes before 6 A
    feed(5000, 10460);
    CHECK_COND(shows(Kind::Over10, 10500)); // and 10 A before the heat
    CHECK_COND(monitor.on(kOver6) && mcuheat::monitor.hot());
    feed(5000, 7000);
    CHECK_COND(shows(Kind::Hot, 76));
    heat(500);
    CHECK_COND(shows(Kind::Over6, 7000));
    feed(5000, 3000);
    CHECK_COND(!warning());
    heat(760);
    CHECK_COND(shows(Kind::Hot, 76));       // on its own as before
    heat(500);
    CHECK_COND(!warning());
}

// 2026-12-31, a phone on SuperVOOC through the K2, with the values between the points on a line.
struct Point { double s, a; };
constexpr Point kSvooc[] = {{0, 0}, {5.8, 2.9}, {6.9, 4.2}, {8.8, 6.0}, {10.8, 8.7}, {11.9, 9.9}, {13.0, 10.55}, {14.1, 10.3}, {15.5, 9.7},
                            {17.6, 9.0}, {21.8, 8.5}, {45, 8.3}, {51, 8.1}, {54, 7.2}, {63, 7.1}};
void test_svooc_session() {
    for (const int sign : {1, -1}) {
        Rig r;
        unsigned c = 0;
        const std::uint32_t t0 = r.t;
        for (unsigned i = 1; i < sizeof kSvooc / sizeof *kSvooc; ++i) {
            const Point &a = kSvooc[i - 1], &b = kSvooc[i];
            while (r.t - t0 < b.s * 1000) {
                const double s = (r.t - t0) / 1000.0;
                c |= r.run(kStep, sign * static_cast<int>(1000 * (a.a + (b.a - a.a) * (s - a.s) / (b.s - a.s))));
            }
        }
        CHECK_EQ(c, 0);
        const Rig end = r;
        CHECK_EQ(r.run(60000, 0), 0);        // it ended there: silent to the end
        r = end;
        CHECK_EQ(r.run(120000, sign * 7100), kSet6);   // held at 7.1 A it warns, 2 minutes behind the 6 A crossing at 8.8 s
        r = end;
        CHECK_EQ(r.run(65000, sign * 7100), 0);
        CHECK_EQ(r.run(2000, sign * 7100), kSet6);
        CHECK_EQ(r.m.shown_ma(kOver6), 7100);
        CHECK_EQ(r.m.peak_ma(kOver6) > 10500, 1);
    }
}

}  // namespace

int main() {
    test_limits();
    test_times();
    test_both_directions();
    test_dips();
    test_clear();
    test_no_flicker();
    test_lost_meter();
    test_stalled_loop();
    test_wrap();
    test_shown_rate();
    test_order();
    test_svooc_session();
    return test_report("current_warn");
}
