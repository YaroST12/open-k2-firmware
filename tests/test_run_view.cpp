// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the Running view's pure part (k2/ui/run_view.hpp): error, window line, the window bar's scales, strip, phase word.
#include <cstdlib>
#include <string>

#include "k2/ui/kit.hpp"
#include "k2/ui/run_layout.hpp"
#include "k2/ui/run_view.hpp"
#include "k2/ui/trunc.hpp"
#include "test_util.h"

using namespace k2;
namespace ct = k2::charger_test;

template <typename F>
static std::string text(F f) {
    StrBuf<32> b;
    f(b);
    return std::string(b.view());
}
static ct::Step pd_step(ct::Algorithm a, uint32_t pdo, unsigned mv, unsigned ma = 0) {
    ct::Step s;
    s.group = ct::Group::Pd; s.algorithm = a; s.pdo = pdo; s.mv = uint16_t(mv); s.ma = uint16_t(ma);
    s.avs = a == ct::Algorithm::SprAvs || a == ct::Algorithm::EprAvs;
    return s;
}


static void test_error_words() {
    const auto err = [](int e) { return text([&](StrBufBase &o) { runview::put_err(o, e); }); };
    CHECK_STR(err(-12).c_str(), "\xce\x94-12mV");
    CHECK_STR(err(4).c_str(), "\xce\x94+4mV");
    CHECK_STR(err(0).c_str(), "\xce\x94" "0mV");
    CHECK_STR(err(-1980).c_str(), "\xce\x94-1.98V");
    CHECK_STR(err(999).c_str(), "\xce\x94+999mV");
    CHECK_STR(err(-12344).c_str(), "\xce\x94-12.34V");
    CHECK_EQ(text_cells(err(-12344)) <= runview::kErrCells, true);
}

// min ... set ... max: absolute on a fixed-voltage row, offsets from the set on PPS / AVS, the bounds alone on a range with no target.
static void test_window_line_words() {
    using A = ct::Algorithm;
    const auto line = [](int t, ct::PassBand b, bool off) {
        runview::Bounds bd;
        runview::put_bounds(bd, t, b, off);
        return std::string(bd.lo.view()) + "|" + std::string(bd.set.view()) + "|" + std::string(bd.hi.view());
    };
    CHECK_STR(line(9000, {8700, 9150}, false).c_str(), "8.70|9.00|9.15");
    CHECK_STR(line(20000, {19000, 21000}, false).c_str(), "19.00|20.00|21.00");
    CHECK_STR(line(14400, {12960, 14650}, true).c_str(), "-1.44|14.40|+0.25");
    CHECK_STR(line(27900, {26500, 29300}, true).c_str(), "-1.40|27.90|+1.40");
    CHECK_STR(line(7240, {7140, 7340}, true).c_str(), "-0.10|7.24|+0.10");
    CHECK_STR(line(10000, {4250, 12100, false}, false).c_str(), "4.25||12.10");   // VOOC: a range, no set
    CHECK_STR(line(9000, {0, -1}, false).c_str(), "||");                           // no window: nothing
    CHECK_STR(line(100, {-300, -14}, false).c_str(), "0.00|0.10|-0.01");            // a bound under 0 V rounds as a signed value
    CHECK_STR(line(3300, {3140, 21000}, true).c_str(), "-0.16|3.30|+17.70");       // a PPS row asked down keeps the ceiling
    CHECK_EQ(text_cells(line(3300, {3140, 21000}, true)) <= size_t(runlay::kBoundCells * 2 + runlay::kSetCells + 2), true);
    for (const auto *s : {"+17.70", "47.50"}) CHECK_EQ(text_cells(s) <= size_t(runlay::kBoundCells), true);
    CHECK_EQ(runview::bounds_as_offsets(pd_step(A::Pps, 0, 9000)), true);
    CHECK_EQ(runview::bounds_as_offsets(pd_step(A::SprAvs, 0, 15000)), true);
    CHECK_EQ(runview::bounds_as_offsets(pd_step(A::EprAvs, 0, 28000)), true);
    CHECK_EQ(runview::bounds_as_offsets(pd_step(A::Pd3Fixed, 0, 9000)), false);
    ct::Step qc; qc.group = ct::Group::Qc3; qc.algorithm = A::Qc3; qc.mv = 9000;
    CHECK_EQ(runview::bounds_as_offsets(qc), false);
    // the crossed bound, and the judged rule: a sweep or a walk with its base moves, a fixed row once it holds
    CHECK_EQ(runview::side(8600, {8700, 9150}), -1);
    CHECK_EQ(runview::side(9150, {8700, 9150}), 0);
    CHECK_EQ(runview::side(9151, {8700, 9150}), 1);
    CHECK_EQ(runview::judged(9000, ct::State::Requesting, false), false);
    CHECK_EQ(runview::judged(9000, ct::State::Holding, false), true);
    CHECK_EQ(runview::judged(9000, ct::State::Requesting, true), true);
    CHECK_EQ(runview::judged(-1, ct::State::Holding, true), false);
}

// The ladder's zoom: a fixed row 2.4 x its window each side of the target, a range with no target and a quarter of it each side,
// a sweep its whole point range.
static void test_ladder_scales() {
    runview::Scale s = runview::ladder_scale(20000, {19000, 21000});
    CHECK_EQ(s.lo_mv, 17600); CHECK_EQ(s.hi_mv, 22400);
    s = runview::ladder_scale(9000, {8700, 9150});   // uneven: each side its own
    CHECK_EQ(s.lo_mv, 8280); CHECK_EQ(s.hi_mv, 9360);
    s = runview::ladder_scale(10000, {4250, 12100, false});
    CHECK_EQ(s.lo_mv < 4250 && s.hi_mv > 12100, true);
    s = runview::ladder_scale(5000, {4990, 5010});   // a hair-thin window: at least 200 mV
    CHECK_EQ(s.hi_mv - s.lo_mv >= 200, true); CHECK_EQ(s.lo_mv < 5000 && s.hi_mv > 5000, true);
    s = runview::ladder_scale(9000, {0, -1});
    CHECK_EQ(s.lo_mv, 8100); CHECK_EQ(s.hi_mv, 9900);
    s = runview::sweep_range_scale(3300, 21000);
    CHECK_EQ(s.lo_mv < 3300 && s.hi_mv > 21000, true);
    CHECK_EQ(runview::sweep_range_scale(5000, 5100).lo_mv, 4800);
    // the kit's columns over it: left = lo, right = hi, clamped
    CHECK_EQ(kit::bar_col(17600, 17600, 22400, 100), 0);
    CHECK_EQ(kit::bar_col(22400, 17600, 22400, 100), 99);
    CHECK_EQ(kit::bar_col(0, 17600, 22400, 100), 0);
    CHECK_EQ(kit::bar_col(30000, 17600, 22400, 100), 99);
}

// The strip fits 208 px in every case a run can reach: kMaxSteps rows, any split of the counts (a caution slot or none), the
// clock's fixed box.
static void test_strip_always_fits() {
    const unsigned total = unsigned(ct::kMaxSteps);
    unsigned worst = 0, tight = 0;
    for (unsigned p = 0; p <= total; p += 3)
        for (unsigned c = 0; p + c <= total; c += 5)
            for (unsigned f = 0; p + c + f <= total; f += 4) {
                const unsigned n[4] = {p, c, f, total - p - c - f};
                const auto st = runview::strip_layout(total, total, n, 208);
                CHECK_EQ(st.fits, true);
                worst = st.tier > worst ? st.tier : worst;
                tight += st.tier == 3;
            }
    // the worst split: four two-digit counts beside a three-digit total
    const unsigned four2[4] = {total - 30, 10, 10, 10};
    CHECK_EQ(runview::strip_layout(total, total, four2, 208).fits, true);
    const unsigned small[4] = {12, 0, 1, 3};
    CHECK_EQ(int(runview::strip_layout(16, 45, small, 208).tier), 0);   // a usual run: everything in font 16
    CHECK_EQ(int(runview::strip_layout(16, 45, small, 208).glyph_x[1]), -1);   // no caution: no caution slot
    const unsigned caution[4] = {12, 2, 1, 3};
    const auto cs = runview::strip_layout(16, 45, caution, 208);
    CHECK_EQ(cs.glyph_x[1] > cs.num_x[0] && cs.glyph_x[2] > cs.num_x[1], true);   // pass, caution, fail, skip in that order
    // the clock's box is fixed at the widest clock ("9:59" -> "10:00" never moves it: a mapped landscape would leave an edge)
    CHECK_EQ(runview::strip_layout(16, 45, small, 208).clock_x, 208 - 6 - runview::kClockCells * 8);
    // Results' strip has no clock: its box goes, so the counters may run to the edge (x202) and keep font 16 longer
    CHECK_EQ(runview::strip_layout(16, 45, small, 208, false).clock_x, 208);
    {
        const unsigned wide[4] = {999, 999, 999, 999};
        const auto with = runview::strip_layout(999, 999, wide, 208), without = runview::strip_layout(999, 999, wide, 208, false);
        CHECK_EQ(without.tier <= with.tier, true);
    }
    (void)tight;
    CHECK_STR(text([](StrBufBase &b) { runview::put_clock(b, 59999); }).c_str(), "999:59");
    CHECK_STR(text([](StrBufBase &b) { runview::put_clock(b, 99999); }).c_str(), "999:59");
    CHECK_EQ(worst >= 1, true);
    CHECK_STR(text([](StrBufBase &b) { runview::put_clock(b, 83); }).c_str(), "1:23");
    CHECK_STR(text([](StrBufBase &b) { runview::put_clock(b, 6000); }).c_str(), "100:00");
}

static void test_phase_words_fit() {
    using S = ct::State;
    CHECK_STR(runview::phase_word(S::Requesting, ct::Interlude::None, false), "Request");
    CHECK_STR(runview::phase_word(S::Holding, ct::Interlude::None, false), "Hold");
    CHECK_STR(runview::phase_word(S::Holding, ct::Interlude::None, true), "Sweep");
    CHECK_STR(runview::phase_word(S::Releasing, ct::Interlude::None, false), "Release");
    CHECK_STR(runview::phase_word(S::Baseline, ct::Interlude::Probe, false), "Charger ID");
    CHECK_STR(runview::phase_word(S::Ceiling, ct::Interlude::Ceiling, false), "Trigger");   // the OPPO test's third phase
    for (int s = 0; s <= int(S::Ceiling); ++s)
        for (const bool sw : {false, true}) CHECK_EQ(text_cells(runview::phase_word(S(s), ct::Interlude::None, sw)) <= runview::kPhaseCells, true);
}

// The step walk: the phase names the level moved to out of kStepWalkCount; the bar zooms to the walk's span (a quantum at least
// 20 px on the bar) and re-anchors on the measured base only when the measured path would leave it.
static void test_walk_phase_and_scale() {
    using S = ct::State;
    ct::WalkLive w{true, 3, 8060, 20, 8040};
    CHECK_STR(text([&](StrBufBase &b) { runview::put_phase(b, S::Requesting, ct::Interlude::None, false, w); }).c_str(), "Walk 3/5");
    w.n = 0;
    CHECK_STR(text([&](StrBufBase &b) { runview::put_phase(b, S::Requesting, ct::Interlude::None, false, w); }).c_str(), "Walk 0/5");
    w.n = uint8_t(ct::kStepWalkCount);
    CHECK_EQ(text_cells(text([&](StrBufBase &b) { runview::put_phase(b, S::Requesting, ct::Interlude::None, false, w); })) <= size_t(runview::kPhaseCells), true);
    CHECK_STR(text([](StrBufBase &b) { runview::put_phase(b, S::Holding, ct::Interlude::None, false, {}); }).c_str(), "Hold");
    // A sweep names where its set point sits in the row's range (the ladder zooms on the point, user 2026-11-28)
    CHECK_EQ(runview::sweep_pct(3300, 11000, 3300), 0);
    CHECK_EQ(runview::sweep_pct(3300, 11000, 7400), 53);
    CHECK_EQ(runview::sweep_pct(3300, 11000, 11000), 100);
    CHECK_EQ(runview::sweep_pct(5000, 5000, 5000), 100);
    CHECK_EQ(runview::sweep_pct(5000, 11000, 0), -1);
    CHECK_EQ(runview::sweep_pct(5000, 11000, 12000), 100);
    CHECK_STR(text([](StrBufBase &b) { runview::put_phase(b, S::Holding, ct::Interlude::None, true, {}, 53); }).c_str(), "Sweep 53%");
    CHECK_STR(text([](StrBufBase &b) { runview::put_phase(b, S::Requesting, ct::Interlude::None, true, {}, -1); }).c_str(), "Sweep");
    CHECK_EQ(text_cells(text([](StrBufBase &b) { runview::put_phase(b, S::Requesting, ct::Interlude::None, true, {}, 100); })) <= size_t(runview::kPhaseCells), true);
    {   // the zoomed window keeps the set point and its +-100 mV bracket in the middle, whatever the point
        const ct::PassBand b{7300, 7500, true};
        const runview::Scale z = runview::ladder_scale(7400, b);
        CHECK_EQ(z.hi_mv - z.lo_mv <= 1000, true);
        CHECK_EQ(z.lo_mv + z.hi_mv, 2 * 7400);
    }
    for (const unsigned q : {ct::kStepMv, ct::kAvsStepMv}) {
        const runview::Scale sc = runview::walk_scale(8000, q);
        {
            const int Wd = runlay::kWinBarW;
            const auto col = [&](int mv) { return kit::bar_col(mv, sc.lo_mv, sc.hi_mv, Wd); };
            CHECK_EQ(col(8000 + int(q)) - col(8000) >= 20, true);              // one quantum: the levels' ticks apart
            CHECK_EQ(col(8000 + int(ct::kStepWalkCount * q)) < Wd - 1, true);  // the last level is not clamped
            CHECK_EQ(col(8000) > 0, true);
        }
        CHECK_EQ(runview::walk_fits(sc, 8000 + int(q), int(q)), true);            // a source a quantum high stays on the scale
        CHECK_EQ(runview::walk_fits(sc, 8000 + 3 * int(q), int(q)), false);       // three quanta off: re-anchor on the measured base
        CHECK_EQ(runview::walk_fits(sc, 8000 - 3 * int(q), int(q)), false);
    }
}

int main() {
    test_walk_phase_and_scale();
    test_error_words();
    test_window_line_words();
    test_ladder_scales();
    test_strip_always_fits();
    test_phase_words_fit();
    return test_report("test_run_view");
}
