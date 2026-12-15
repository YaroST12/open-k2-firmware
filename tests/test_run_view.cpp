// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the Running view's pure part (k2/ui/run_view.hpp): limit, error, window line, ladder scales, strip, phase word.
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

static void test_limit_is_what_the_charger_announced() {
    using A = ct::Algorithm;
    const uint32_t fixed20v5a = (400u << 10) | 500u;    // 20 V, 5 A
    auto l = runview::limit_of(pd_step(A::Pd3Fixed, fixed20v5a, 20000, 3000));   // the request is cable-clamped; the PDO says 5 A
    CHECK_EQ(int(l.kind), int(runview::LimitKind::Amps)); CHECK_EQ(l.value, 5000u);
    const uint32_t pps = (3u << 30) | (210u << 17) | (33u << 8) | 100u;   // PPS 3.3-21 V 5 A
    l = runview::limit_of(pd_step(A::Pps, pps, 9000, 5000));
    CHECK_EQ(int(l.kind), int(runview::LimitKind::Amps)); CHECK_EQ(l.value, 5000u);
    const uint32_t epr_avs = (3u << 30) | (1u << 28) | (280u << 17) | (150u << 8) | 140u;   // AVS 15-28 V 140 W
    l = runview::limit_of(pd_step(A::EprAvs, epr_avs, 28000));
    CHECK_EQ(int(l.kind), int(runview::LimitKind::Watts)); CHECK_EQ(l.value, 140u);
    ct::Step mi = pd_step(A::Pd3Fixed, fixed20v5a, 11000, 6000); mi.hunt = true; mi.pos = 3;   // a Xiaomi mode: its power level
    l = runview::limit_of(mi);
    CHECK_EQ(int(l.kind), int(runview::LimitKind::Watts)); CHECK_EQ(l.value, 66u);
    ct::Step qc; qc.group = ct::Group::Qc2; qc.algorithm = A::Qc2; qc.mv = 9000;   // QC announces no current
    CHECK_EQ(int(runview::limit_of(qc).kind), int(runview::LimitKind::None));
    CHECK_EQ(int(runview::limit_of(pd_step(A::Pd3Fixed, 0, 9000)).kind), int(runview::LimitKind::None));   // a spec point: no PDO word
    CHECK_STR(text([&](StrBufBase &b) { runview::put_limit(b, {runview::LimitKind::Amps, 3250}); }).c_str(), "3.25A max");
    CHECK_STR(text([&](StrBufBase &b) { runview::put_limit(b, {runview::LimitKind::Watts, 140}); }).c_str(), "140W max");
    CHECK_STR(text([&](StrBufBase &b) { runview::put_limit(b, {}); }).c_str(), "");   // no placeholder: nothing announced, nothing shown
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
    // the kit's rows over it: top = hi, bottom = lo, clamped
    CHECK_EQ(kit::ladder_row(22400, 17600, 22400, 100), 0);
    CHECK_EQ(kit::ladder_row(17600, 17600, 22400, 100), 99);
    CHECK_EQ(kit::ladder_row(30000, 17600, 22400, 100), 0);
    CHECK_EQ(kit::ladder_row(0, 17600, 22400, 100), 99);
}

// The strip fits 208 px in every case a run can reach: kMaxSteps rows, any split of the counts, the clock's fixed box.
static void test_strip_always_fits() {
    const unsigned total = unsigned(ct::kMaxSteps);
    unsigned worst = 0;
    for (unsigned p = 0; p <= total; p += 7)
        for (unsigned f = 0; p + f <= total; f += 9) {
            const unsigned n[3] = {p, f, total - p - f};
            const auto st = runview::strip_layout(total, total, n, 208);
            CHECK_EQ(st.fits, true);
            worst = st.tier > worst ? st.tier : worst;
        }
    const unsigned small[3] = {12, 1, 3};
    CHECK_EQ(int(runview::strip_layout(16, 45, small, 208).tier), 0);   // a usual run: everything in font 16
    // the clock's box is fixed at the widest clock ("9:59" -> "10:00" never moves it: a mapped landscape would leave an edge)
    CHECK_EQ(runview::strip_layout(16, 45, small, 208).clock_x, 208 - 6 - runview::kClockCells * 8);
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

// The step walk: the phase names the level moved to out of kStepWalkCount; the ladder zooms to the walk's span (a quantum at least
// 20 native rows on the portrait ladder) and re-anchors on the measured base only when the measured path would leave it.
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
        for (const int H : {int(runlay::kLadderH), int(runlay::kLadderH) * 208 / 240}) {
            const auto row = [&](int mv) { return kit::ladder_row(mv, sc.lo_mv, sc.hi_mv, H); };
            CHECK_EQ(row(8000) - row(8000 + int(q)) >= 20, true);             // one quantum: room for a label per level
            CHECK_EQ(row(8000 + int(ct::kStepWalkCount * q)) > 0, true);       // the last level is not clamped
            CHECK_EQ(row(8000) < H - 1, true);
        }
        CHECK_EQ(runview::walk_fits(sc, 8000 + int(q), int(q)), true);            // a source a quantum high stays on the scale
        CHECK_EQ(runview::walk_fits(sc, 8000 + 3 * int(q), int(q)), false);       // three quanta off: re-anchor on the measured base
        CHECK_EQ(runview::walk_fits(sc, 8000 - 3 * int(q), int(q)), false);
    }
}

// A walk's levels read at the step's resolution (user 2026-11-27): PPS (20 mV) always 2 decimals, AVS (100 mV) 1 on a whole
// 100 mV level, else 2, so the ladder's labels never repeat across a 20 mV walk.
static void test_walk_target_resolution() {
    CHECK_EQ(runview::target_decimals(7200, ct::kStepMv), 2);
    CHECK_EQ(runview::target_decimals(7240, ct::kStepMv), 2);
    CHECK_EQ(runview::target_decimals(15300, ct::kAvsStepMv), 1);
    CHECK_EQ(runview::target_decimals(15340, ct::kAvsStepMv), 2);
}

int main() {
    test_walk_phase_and_scale();
    test_walk_target_resolution();
    test_limit_is_what_the_charger_announced();
    test_error_words();
    test_window_line_words();
    test_ladder_scales();
    test_strip_always_fits();
    test_phase_words_fit();
    return test_report("test_run_view");
}
