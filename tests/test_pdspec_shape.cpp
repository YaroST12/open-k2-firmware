// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The shape of a programmable pass (k2/pdspec/prog_shape.hpp) over synthetic level sequences: the gain fit, the step statistics
// (resolution, the flat run before a jump), the effective range (plateau against fold) and the PS_RDY early figure.
#include <cstdint>
#include <cstdlib>

#include "k2/pdspec/prog_shape.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::pdspec;

namespace {

// A clean line: settled = request exactly. No gain error, no offset.
void gain_clean() {
    GainFit f;
    f.start(3300);
    for (std::int32_t v = 3300; v <= 21000; v += 100) f.add(v, v);
    CHECK_COND(f.ready());
    CHECK_EQ(f.gain_e4(), 0);
    CHECK_EQ(f.offset_mv(), 0);
}

// 1 % high and 100 mV under at 0 V: settled = 1.01 x request - 100 mV.
void gain_off() {
    GainFit f;
    f.start(5000);
    for (std::int32_t v = 5000; v <= 21000; v += 500) f.add(v, v + v / 100 - 100);
    CHECK_COND(f.ready());
    CHECK_EQ(f.gain_e4(), 100);
    CHECK_COND(std::abs(f.offset_mv() + 100) <= 2);
}

// The AVS units bug: an output 0.80 x the request (25 mV units read as 20 mV), and 1.25 x.
void gain_units() {
    GainFit f;
    f.start(9000);
    for (std::int32_t v = 9000; v <= 20000; v += 100) f.add(v, v * 4 / 5);
    CHECK_EQ(f.gain_e4(), -2000);
    CHECK_COND(std::abs(f.offset_mv()) <= 2);
    CHECK_COND(units_bug(f.gain_e4()));
    f.start(9000);
    for (std::int32_t v = 9000; v <= 15000; v += 1000) f.add(v, v * 5 / 4);
    CHECK_EQ(f.gain_e4(), 2500);
    CHECK_COND(units_bug(f.gain_e4()));
    CHECK_COND(!units_bug(150) && !units_bug(-200));
}

// A whole 20 mV PPS sweep up and down (1770 levels) with a +-3 mV wobble: the 64-bit sums and the shifted divide keep 0.01 %.
void gain_long_sweep() {
    GainFit f;
    f.start(3300);
    std::int32_t k = 0;
    for (std::int32_t v = 3300; v <= 21000; v += 20) f.add(v, v + v / 200 + (k++ % 3) * 3 - 3);
    for (std::int32_t v = 21000; v >= 3300; v -= 20) f.add(v, v + v / 200 + (k++ % 3) * 3 - 3);
    CHECK_COND(f.levels() > 1700);
    CHECK_EQ(f.gain_e4(), 50);
    CHECK_COND(std::abs(f.offset_mv()) <= 2);
    // The largest EPR AVS window: 15-48 V at 100 mV, 2 % low.
    f.start(15000);
    for (std::int32_t v = 15000; v <= 48000; v += 100) f.add(v, v - v / 50);
    CHECK_EQ(f.gain_e4(), -200);
}

// Too few levels, or too narrow a span: no line.
void gain_not_ready() {
    GainFit f;
    f.start(5000);
    f.add(5000, 5000);
    f.add(21000, 21000);
    CHECK_COND(!f.ready());
    f.start(5000);
    for (std::int32_t v = 5000; v <= 5200; v += 20) f.add(v, v);
    CHECK_COND(!f.ready());
}

void offset_bytes() {
    CHECK_EQ(offset_of_byte(offset_byte(-46)), -50);
    CHECK_EQ(offset_of_byte(offset_byte(154)), 150);
    CHECK_EQ(offset_of_byte(offset_byte(5000)), 1270);
    CHECK_EQ(offset_of_byte(offset_byte(-5000)), -1270);
}

void step_limit_table() {
    CHECK_EQ(step_limits(false, 0, 20).lo, -8);
    CHECK_EQ(step_limits(false, 0, 20).hi, 40);
    CHECK_EQ(step_limits(true, 0, 100).lo, 50);
    CHECK_EQ(step_limits(true, 0, 100).hi, 150);
    CHECK_EQ(step_limits(false, 0, 10).hi, 20);   // a step cut at the window's end
    // the coarse passes: the request +-50 mV (PPS), +-100 mV (AVS)
    CHECK_EQ(step_limits(false, 1, 100).lo, 50);
    CHECK_EQ(step_limits(false, 2, 500).lo, 450);
    CHECK_EQ(step_limits(false, 2, 500).hi, 550);
    CHECK_EQ(step_limits(true, 1, 500).lo, 400);
    CHECK_EQ(step_limits(true, 2, 1000).hi, 1100);
}

// A fine PPS DAC: every 20 mV step moves 17-23 mV. Resolution 20 mV (its bin's middle 22.5 -> 22 mV at 5 mV bins), no flat run.
void step_fine() {
    StepStats s;
    s.start(20, false);
    for (int i = 0; i < 30; ++i) s.add(17 + i % 7, 20, true);
    CHECK_EQ(s.moves(), 30u);
    CHECK_COND(s.resolution_mv() >= 17 && s.resolution_mv() <= 23);
    CHECK_EQ(s.flat_run(), 0u);
}

// A coarse DAC behind a fine advertisement: flat, flat, 60 mV. Resolution 60 mV, the longest flat run 2 before a 60 mV jump.
void step_coarse() {
    StepStats s;
    s.start(20, false);
    for (int i = 0; i < 30; ++i) s.add(i % 3 == 2 ? 60 : (i % 2 ? 2 : -3), 20, true);
    CHECK_EQ(s.moves(), 10u);
    CHECK_COND(s.resolution_mv() >= 57 && s.resolution_mv() <= 63);
    CHECK_EQ(s.flat_run(), 2u);
    CHECK_EQ(s.jump_mv(), 60);
}

// AVS 100 mV steps that move 200 mV every other step: resolution 200 mV (25 mV bins), flat run 1.
void step_avs() {
    StepStats s;
    s.start(100, true);
    for (int i = 0; i < 20; ++i) s.add(i % 2 ? 200 : 0, 100, true);
    CHECK_COND(s.resolution_mv() >= 200 && s.resolution_mv() <= 225);
    CHECK_EQ(s.flat_run(), 1u);
    // A run does not span a gap or the pass's turn.
    s.start(20, false);
    s.add(0, 20, true);
    s.gap();
    s.add(0, 20, true);
    s.add(0, 20, false);
    s.add(60, 20, false);
    CHECK_EQ(s.flat_run(), 1u);
}

// RangeTrack as the engine feeds it (judge_level): each steady level of an upward pass, requested from the last request, with the level
// before it known (the window's start, or a steady level); an unsteady level is not fed and leaves the level before the next unknown.
struct RangeRig {
    RangeTrack r;
    std::int32_t req = 0, mv = 0;
    bool known = true;
    void start(std::int32_t lo, std::int32_t at_mv) { r.start(lo); req = lo; mv = at_mv; known = true; }
    void level(std::int32_t to, std::int32_t settled, bool steady = true) {
        if (steady) r.level(req, to, settled, known, mv);
        req = to;
        mv = settled;
        known = steady;
    }
};

// A clean upward pass: the whole window.
void range_clean() {
    RangeRig g;
    g.start(3300, 3300);
    for (std::int32_t v = 3400; v <= 11000; v += 100) g.level(v, v);
    CHECK_COND(g.r.seen());
    CHECK_EQ(g.r.eff_lo(), 3300);
    CHECK_EQ(g.r.eff_hi(), 11000);
    CHECK_COND(!g.r.plateau() && !g.r.fold());
}

// A plateau at the top: the output stops at 20.90 V, every later move under a quarter of its request.
void range_plateau() {
    RangeRig g;
    g.start(5000, 5000);
    for (std::int32_t v = 5100; v <= 20900; v += 100) g.level(v, v);
    g.level(21000, 20903);
    CHECK_EQ(g.r.eff_hi(), 20900);
    CHECK_COND(!g.r.plateau());   // one flat move at the very top: within one step, no plateau
    g.start(5000, 5000);
    for (std::int32_t v = 5020; v <= 20800; v += 20) g.level(v, v);
    for (std::int32_t v = 20820, at = 20802; v <= 21000; v += 20, at += 2) g.level(v, at);
    CHECK_EQ(g.r.eff_hi(), 20800);
    CHECK_COND(g.r.plateau() && !g.r.fold());
    // ... an unsteady level on the plateau changes nothing: the plateau is still a plateau.
    g.start(5000, 5000);
    for (std::int32_t v = 5020; v <= 20800; v += 20) g.level(v, v);
    g.level(20820, 20900, false);
    for (std::int32_t v = 20840; v <= 21000; v += 20) g.level(v, 20801);
    CHECK_EQ(g.r.eff_hi(), 20800);
    CHECK_COND(g.r.plateau() && !g.r.fold());
    // ... and a plateau right behind an unsteady level: 19.5 V steady, 20.0 V unsteady, then 20.5 and 21.0 V both land at 20.0 V. The
    // bridged 500 mV count in full (the 1000 mV move from 19.5 V is not a quarter of 1000 mV followed): the top stays 19.5 V.
    g.start(5000, 5000);
    for (std::int32_t v = 5500; v <= 19500; v += 500) g.level(v, v);
    g.level(20000, 20000, false);
    g.level(20500, 20000);
    g.level(21000, 20000);
    CHECK_EQ(g.r.eff_hi(), 19500);
    CHECK_COND(g.r.plateau() && !g.r.fold());
}

// A fold: at 20.0 V the output falls to 19.4 V and stays (the FH22 shape).
void range_fold() {
    RangeRig g;
    g.start(5000, 5000);
    for (std::int32_t v = 5020; v <= 19980; v += 20) g.level(v, v);
    g.level(20000, 19420);
    g.level(20020, 19420);
    CHECK_EQ(g.r.eff_hi(), 19980);
    CHECK_COND(g.r.fold() && !g.r.plateau());
}

// A floor: the output does not go under 3.6 V although the window starts at 3.3 V.
void range_floor() {
    RangeRig g;
    g.start(3300, 3600);
    g.level(3400, 3600);
    g.level(3500, 3600);
    g.level(3600, 3600);
    for (std::int32_t v = 3700; v <= 11000; v += 100) g.level(v, v);
    CHECK_EQ(g.r.eff_lo(), 3600);
    CHECK_EQ(g.r.eff_hi(), 11000);
}

// The UGREEN 65W, APDO 5 500 mV pass (hardware 2026-12-11, runs/shape-fix2/up500-apdo5): 10.0 -> 10.5 V lands at 10.49 V and steps to
// 10.59 V ~35 ms later (unsteady: not fed), 11.0 V lands at 10.99 V. The top is 11.0 V: the level after the unsteady one is judged from
// 10.0 V over the 1.0 V between the requests. Was "eff 5.0-10.0 V (plateau)".
void range_unsteady_bridged() {
    RangeRig g;
    g.start(5000, 5000);
    for (std::int32_t v = 5500; v <= 10000; v += 500) g.level(v, v - 7);
    g.level(10500, 10592, false);
    g.level(11000, 10994);
    CHECK_EQ(g.r.eff_lo(), 5000);
    CHECK_EQ(g.r.eff_hi(), 11000);
    CHECK_COND(!g.r.plateau() && !g.r.fold());
    // Two unsteady levels in a row, then a steady top: bridged over both.
    g.start(5000, 5000);
    for (std::int32_t v = 5500; v <= 9500; v += 500) g.level(v, v);
    g.level(10000, 10100, false);
    g.level(10500, 10592, false);
    g.level(11000, 10994);
    CHECK_EQ(g.r.eff_hi(), 11000);
}

// A high landing followed by a normal level never ends the range: up across 10.03 V lands +90 mV and holds (steady), the next request
// lands on itself. 500 mV: 10.59 then 10.99 V (rose 400 mV of 500); 100 mV with the window's top right after: 10.19 then 10.20 V (rose
// 10 mV of 100, but on its request).
void range_high_landing() {
    RangeRig g;
    g.start(5000, 5000);
    for (std::int32_t v = 5500; v <= 10000; v += 500) g.level(v, v);
    g.level(10500, 10592);
    g.level(11000, 10994);
    CHECK_EQ(g.r.eff_hi(), 11000);
    g.start(9500, 9500);
    for (std::int32_t v = 9600; v <= 10000; v += 100) g.level(v, v);
    g.level(10100, 10190);
    g.level(10200, 10200);
    CHECK_EQ(g.r.eff_hi(), 10200);
    CHECK_COND(!g.r.plateau() && !g.r.fold());
}

// StepBase as the engine drives it (judge_level): each level of a 100 mV PPS pass, steady (judged from the base, a fail sets the skip)
// or unsteady. Returns the judged move, or kNot when the level was not judged; fail is set when it is outside the class's limits.
constexpr std::int32_t kNot = -99999;
struct StepRig {
    StepBase b;
    std::uint8_t cls = 1;
    bool fail = false;
    std::int32_t level(std::int32_t from, std::int32_t req, std::int32_t settled, bool steady = true) {
        fail = false;
        if (!steady) { b.unsteady(from, req); return kNot; }
        const StepBase::Step s = b.steady(from, req, settled);
        if (!s.judged) return kNot;
        const StepLimits l = step_limits(false, cls, s.req_mv);
        fail = s.move_mv < l.lo || s.move_mv > l.hi;
        if (fail) b.failed();
        return s.move_mv;
    }
};

// The UGREEN 65W run (2026-12-11): 100 mV down, 8.0 V toggles (unsteady), 7.9 V lands +90 mV high. The fail lands on 7.9 V (8.1 ->
// 7.9 V asked 200 mV, moved 110 mV) and nowhere else: 7.8 V is spared by the skip, 7.7 V passes from 7.8 V.
void step_base_unsteady_bridged() {
    StepRig r;
    r.b.start();
    CHECK_EQ(r.level(8300, 8200, 8200), kNot);                // the pass's first landing: a start
    CHECK_EQ(r.level(8200, 8100, 8100), 100);
    CHECK_COND(!r.fail);
    CHECK_EQ(r.level(8100, 8000, 0, false), kNot);            // toggles
    CHECK_EQ(r.level(8000, 7900, 7990), 110);                 // from 8.1 V
    CHECK_COND(r.fail);
    CHECK_EQ(r.level(7900, 7800, 7790), kNot);                // its base was off
    CHECK_EQ(r.level(7800, 7700, 7690), 100);
    CHECK_COND(!r.fail);
    // Before the fix 7.9 V was not judged and 7.8 V was, from 7.99 V: 200 mV, a fail on a correct level.
}

// Two unsteady levels in a row: the bridge spans both, against the 300 mV asked.
void step_base_two_unsteady() {
    StepRig r;
    r.b.start();
    r.level(8300, 8200, 8200);
    r.level(8200, 8100, 8100);
    r.level(8100, 8000, 0, false);
    r.level(8000, 7900, 0, false);
    CHECK_EQ(r.level(7900, 7800, 7800), 300);
    CHECK_COND(!r.fail);
    CHECK_EQ(r.level(7800, 7700, 7700), 100);
    // ... and a high landing behind them fails on the level that landed high.
    StepRig h;
    h.b.start();
    h.level(8200, 8100, 8100);
    h.level(8100, 8000, 0, false);
    h.level(8000, 7900, 0, false);
    CHECK_EQ(h.level(7900, 7800, 7890), 210);
    CHECK_COND(h.fail);
    CHECK_EQ(h.level(7800, 7700, 7700), kNot);
}

// An unsteady first level: no steady base yet, so the next level is a start (the first-landing rule), judged from nothing; the one
// after it is judged from it.
void step_base_unsteady_first() {
    StepRig r;
    r.b.start();
    CHECK_EQ(r.level(5000, 5100, 0, false), kNot);
    CHECK_EQ(r.level(5100, 5200, 5200), kNot);
    CHECK_EQ(r.level(5200, 5300, 5300), 100);
    CHECK_COND(!r.fail);
}

// The bridge holds only along one run of requests in one direction: not over the pass's turn, nor over a level that never reached
// the bridge (an unmeasured jump, a move with no level: its request is not the last one seen).
void step_base_bridge_breaks() {
    StepRig t;   // the top toggles: the first level down is a start
    t.b.start();
    t.level(10800, 10900, 10900);
    t.level(10900, 11000, 0, false);
    CHECK_EQ(t.level(11000, 10900, 10900), kNot);
    CHECK_EQ(t.level(10900, 10800, 10800), 100);
    StepRig j;   // an unmeasured jump after an unsteady level
    j.b.start();
    j.level(8200, 8100, 8100);
    j.level(8100, 8000, 0, false);
    CHECK_EQ(j.level(6000, 5900, 5900), kNot);
    StepRig d;   // without an unsteady level the turn is a plain step from the top
    d.b.start();
    d.level(10800, 10900, 10900);
    d.level(10900, 11000, 11000);
    CHECK_EQ(d.level(11000, 10900, 10900), 100);
}

// A failed step's skip outlives an unsteady level after it: the bridged move starts from the off level, so it is not judged.
void step_base_skip_past_unsteady() {
    StepRig r;
    r.b.start();
    r.level(8300, 8200, 8200);
    CHECK_EQ(r.level(8200, 8100, 8200), 0);                   // flat: fails, 8.1 V is off
    CHECK_COND(r.fail);
    r.level(8100, 8000, 0, false);
    CHECK_EQ(r.level(8000, 7900, 7900), kNot);
    CHECK_EQ(r.level(7900, 7800, 7800), 100);
}

void rdy_early() {
    CHECK_EQ(rdy_early_limit_mv(false, 9000), 450);
    CHECK_EQ(rdy_early_limit_mv(true, 20000), 1000);
    CHECK_EQ(rdy_early_mv(false, 9900, 9000), 900);    // down: VBUS still 900 mV over the level it took
    CHECK_EQ(rdy_early_mv(true, 19000, 21000), 2000);  // up: still 2 V short
    CHECK_EQ(rdy_early_mv(true, 9010, 9000), -10);
}

}  // namespace

int main() {
    gain_clean();
    gain_off();
    gain_units();
    gain_long_sweep();
    gain_not_ready();
    offset_bytes();
    step_limit_table();
    step_fine();
    step_coarse();
    step_avs();
    range_clean();
    range_plateau();
    range_fold();
    range_floor();
    range_unsteady_bridged();
    range_high_landing();
    rdy_early();
    step_base_unsteady_bridged();
    step_base_two_unsteady();
    step_base_unsteady_first();
    step_base_bridge_breaks();
    step_base_skip_past_unsteady();
    return test_report("test_pdspec_shape");
}
