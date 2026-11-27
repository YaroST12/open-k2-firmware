// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the Running view's pure part (k2/ui/run_view.hpp): limit, labels, scale, sweep columns, strip, phase word.
#include <cstdlib>
#include <string>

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
    CHECK_STR(text([&](StrBufBase &b) { runview::put_limit(b, {}); }).c_str(), "?A max");
}

static void test_target_and_error_words() {
    const auto tgt = [](int t, ct::PassBand b) { return text([&](StrBufBase &o) { runview::put_target(o, t, b); }); };
    CHECK_STR(tgt(12000, {11400, 12600}).c_str(), "\xe2\x97\x8e" "12V\xc2\xb1" "0.6");
    CHECK_STR(tgt(28000, {26600, 29400}).c_str(), "\xe2\x97\x8e" "28V\xc2\xb1" "1.4");
    CHECK_STR(tgt(5000, {4750, 5500}).c_str(), "\xe2\x97\x8e" "5V+0.5-0.25");
    CHECK_STR(tgt(15370, {15270, 15470}).c_str(), "\xe2\x97\x8e" "15.37V\xc2\xb1" "0.1");
    CHECK_STR(tgt(10000, {4250, 12100, false}).c_str(), "4.25-12.1V");
    const std::string longest = tgt(20940, {20940 - 1047, 20940 + 2094});
    CHECK_STR(longest.c_str(), "\xe2\x97\x8e" "20.94V+2.09-1.05");
    CHECK_EQ(text_cells(longest) <= runview::kTargetCells, true);
    const auto err = [](int e) { return text([&](StrBufBase &o) { runview::put_err(o, e); }); };
    CHECK_STR(err(-12).c_str(), "\xce\x94-12mV");
    CHECK_STR(err(4).c_str(), "\xce\x94+4mV");
    CHECK_STR(err(0).c_str(), "\xce\x94" "0mV");
    CHECK_STR(err(-1980).c_str(), "\xce\x94-1.98V");
    CHECK_STR(err(999).c_str(), "\xce\x94+999mV");
    CHECK_STR(err(-12344).c_str(), "\xce\x94-12.34V");
    CHECK_EQ(text_cells(err(-12344)) <= runview::kErrCells, true);
}

static void test_scale_rows_and_sweep_columns() {
    const runview::Scale s = runview::step_scale(12000, {11400, 12600});
    CHECK_EQ(s.lo_mv, 6600); CHECK_EQ(s.hi_mv, 14400);
    CHECK_EQ(runview::row_of(14400, s, 100), 0);
    CHECK_EQ(runview::row_of(6600, s, 100), 99);
    CHECK_EQ(runview::row_of(30000, s, 100), 0);     // clamped
    CHECK_EQ(runview::row_of(0, s, 100), 99);
    const runview::Scale v = runview::step_scale(10000, {4250, 12100, false});   // a band higher than 120 % of the level: it still fits
    CHECK_EQ(v.hi_mv > 12100, true); CHECK_EQ(v.lo_mv < 4250, true);
    const auto r = runview::band_rows(15300, 15500, runview::sweep_scale(21000), 120);   // 200 mV of 22.7 V: still 3 rows
    CHECK_EQ(r.bottom - r.top + 1 >= runview::kBandMinRows, true);
    CHECK_EQ(runview::col_of(3300, 3300, 21000, 208), 0);
    CHECK_EQ(runview::col_of(21000, 3300, 21000, 208), 207);
    CHECK_EQ(runview::col_of(25000, 3300, 21000, 208), 207);
    for (int c = 0; c < 208; ++c) CHECK_EQ(runview::col_of(runview::set_at(c, 3300, 21000, 208), 3300, 21000, 208), c);
}

// The strip fits 208 px in every case a run can reach: kMaxSteps rows, any split of the counts, a clock past 99 minutes.
static void test_strip_always_fits() {
    const unsigned total = unsigned(ct::kMaxSteps);
    unsigned worst = 0;
    for (unsigned p = 0; p <= total; p += 7)
        for (unsigned f = 0; p + f <= total; f += 9) {
            const unsigned n[3] = {p, f, total - p - f};
            for (const uint32_t secs : {0u, 599u, 5999u, 59999u}) {
                const auto st = runview::strip_layout(total, total, n, secs, 208);
                CHECK_EQ(st.fits, true);
                worst = st.tier > worst ? st.tier : worst;
            }
        }
    const unsigned small[3] = {12, 1, 3};
    CHECK_EQ(int(runview::strip_layout(16, 45, small, 83, 208).tier), 0);   // a usual run: everything in font 16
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
    for (int s = 0; s <= int(S::Spec); ++s)
        for (const bool sw : {false, true}) CHECK_EQ(text_cells(runview::phase_word(S(s), ct::Interlude::None, sw)) <= runview::kPhaseCells, true);
}

// The step walk: the phase names the level moved to out of kStepWalkCount; the graph zooms to the walk's span, a quantum's stair
// at least 10 rows tall, and re-anchors on the measured base only when the measured path would leave it.
static void test_walk_phase_and_scale() {
    using S = ct::State;
    ct::WalkLive w{true, 3, 8060, 20, 8040};
    CHECK_STR(text([&](StrBufBase &b) { runview::put_phase(b, S::Requesting, ct::Interlude::None, false, w); }).c_str(), "Walk 3/5");
    w.n = 0;
    CHECK_STR(text([&](StrBufBase &b) { runview::put_phase(b, S::Requesting, ct::Interlude::None, false, w); }).c_str(), "Walk 0/5");
    w.n = uint8_t(ct::kStepWalkCount);
    CHECK_EQ(text_cells(text([&](StrBufBase &b) { runview::put_phase(b, S::Requesting, ct::Interlude::None, false, w); })) <= size_t(runview::kPhaseCells), true);
    CHECK_STR(text([](StrBufBase &b) { runview::put_phase(b, S::Holding, ct::Interlude::None, false, {}); }).c_str(), "Hold");
    for (const unsigned q : {ct::kStepMv, ct::kAvsStepMv}) {
        const runview::Scale sc = runview::walk_scale(8000, q);
        constexpr int H = 126;
        CHECK_EQ(runview::row_of(8000, sc, H) - runview::row_of(8000 + int(q), sc, H) >= 10, true);   // one quantum is a visible stair
        CHECK_EQ(runview::row_of(8000 + int(ct::kStepWalkCount * q), sc, H) > 0, true);                 // the last level is not clamped
        CHECK_EQ(runview::row_of(8000, sc, H) < H - 1, true);
        CHECK_EQ(runview::walk_fits(sc, 8000 + int(q), int(q)), true);            // a source a quantum high stays on the scale
        CHECK_EQ(runview::walk_fits(sc, 8000 + 3 * int(q), int(q)), false);       // three quanta off: re-anchor on the measured base
        CHECK_EQ(runview::walk_fits(sc, 8000 - 3 * int(q), int(q)), false);
        // a row's millivolts come back within half a row
        for (const int mv : {8000, 8000 + int(q), 8000 + 4 * int(q)})
            CHECK_EQ(std::abs(runview::mv_at_row(runview::row_of(mv, sc, H), sc, H) - mv) * (H - 1) <= (sc.hi_mv - sc.lo_mv), true);
    }
}

// A walk's target reads at the step's resolution (user 2026-11-27): PPS (20 mV) always 2 decimals, AVS (100 mV) 1 on a whole
// 100 mV level, else 2; "◎7.2V" never stood still across a 20 mV walk again.
static void test_walk_target_resolution() {
    CHECK_EQ(runview::target_decimals(7200, ct::kStepMv), 2);
    CHECK_EQ(runview::target_decimals(7240, ct::kStepMv), 2);
    CHECK_EQ(runview::target_decimals(15300, ct::kAvsStepMv), 1);
    CHECK_EQ(runview::target_decimals(15340, ct::kAvsStepMv), 2);
    const auto tgt = [](int t, ct::PassBand b, int dec) { return text([&](StrBufBase &o) { runview::put_target(o, t, b, dec); }); };
    CHECK_STR(tgt(7200, {6840, 7560}, 2).c_str(), "\xe2\x97\x8e" "7.20V\xc2\xb1" "0.36");
    CHECK_STR(tgt(7240, {6880, 7600}, 2).c_str(), "\xe2\x97\x8e" "7.24V\xc2\xb1" "0.36");
    CHECK_STR(tgt(20000, {19000, 21000}, 1).c_str(), "\xe2\x97\x8e" "20.0V\xc2\xb1" "1");
    CHECK_STR(tgt(12000, {11400, 12600}, 0).c_str(), "\xe2\x97\x8e" "12V\xc2\xb1" "0.6");   // 0: as exact as the value
    CHECK_EQ(text_cells(tgt(20980, {20980 - 1049, 20980 + 2098}, 2)) <= size_t(runview::kTargetCells), true);
}

// The hero's mV tail (walk and sweep rows) only where the limit line leaves room for it in both mappings: a 1-digit tail + "V"
// beside any limit, a 2-digit one beside "5A max" and "140W max", never beside "3.25A max".
static void test_hero_tail_fits_beside_the_limit() {
    CHECK_EQ(runlay::tail_fits(2, 9), true);
    CHECK_EQ(runlay::tail_fits(3, 6), true);
    CHECK_EQ(runlay::tail_fits(3, 8), true);
    CHECK_EQ(runlay::tail_fits(3, 9), false);
    // a fine row at 10 V and above with "5A max" on screen, then one with "3.25A max": the tail goes, then the limit paints
    CHECK_EQ(runlay::tail_cells(6, 6, 6), 3);              // "20.043" beside "5A max"
    CHECK_EQ(runlay::limit_may_paint(3, 9), false);        // "3.25A max" waits for that tail
    CHECK_EQ(runlay::tail_cells(6, 6, 9), 0);              // ... which the hero drops at once (it clears the limit to come)
    CHECK_EQ(runlay::limit_may_paint(0, 9), true);
    CHECK_EQ(runlay::tail_cells(6, 9, 6), 0);              // back to "5A max": the tail waits until the narrower limit is painted
    CHECK_EQ(runlay::tail_cells(5, 9, 9), 2);              // "7.253" beside "3.25A max"
    CHECK_EQ(runlay::tail_cells(4, 6, 6), 0);              // a plain reading ("20.0", "--" too)
}

int main() {
    test_walk_phase_and_scale();
    test_walk_target_resolution();
    test_hero_tail_fits_beside_the_limit();
    test_limit_is_what_the_charger_announced();
    test_target_and_error_words();
    test_scale_rows_and_sweep_columns();
    test_strip_always_fits();
    test_phase_words_fit();
    return test_report("test_run_view");
}
