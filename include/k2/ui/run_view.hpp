// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger-test Running view's pure part (tests/test_run_view.cpp): the limit line the charger announced, the step graph's
// labels (target and window, error), its volt scale and sweep columns, the run strip's layout and the phase word. Values in,
// text and pixels out; the painting is ChargerTestPage::paint_running.
#pragma once
#include <cstdint>

#include "k2/chargertest/charger_test.hpp"
#include "k2/ui/ui_calc.hpp"

namespace k2::runview {

// The limit line: only what the charger itself announced for the level under test. Amps: a PD fixed / PPS / SPR AVS PDO's
// current, a UFCS mode's, the SCP level's. Watts: an EPR AVS PDO's PDP, a Xiaomi mode's level. None: nothing announced ("?A max").
enum class LimitKind : uint8_t { None, Amps, Watts };
struct Limit {
    LimitKind kind = LimitKind::None;
    uint32_t value = 0;   // mA or W
};
Limit limit_of(const charger_test::Step &s);
void put_limit(StrBufBase &out, Limit l);   // "5A max", "3.25A max", "140W max", "?A max"
inline constexpr int kLimitCells = 9;       // "3.25A max", "140W max"

// The graph's labels. Target: "◎12V±0.6", an uneven window "◎5V+0.5-0.25" (above, then below), a band with no target
// "4.25-12.1V". Error (reading - target): "Δ-12mV" under 1 V, else "Δ+1.98V" (10 mV steps). Window values in 10 mV.
// dec: the target's decimals (a step walk's level at its quantum, target_decimals), 0 = as exact as the value.
void put_target(StrBufBase &out, int target_mv, charger_test::PassBand b, int dec = 0);
int target_decimals(int set_mv, unsigned step_mv);   // PPS 20 mV: 2; AVS 100 mV: 1 on a whole 100 mV level, else 2
void put_err(StrBufBase &out, int err_mv);
inline constexpr int kTargetCells = 17;     // "◎20.94V+2.09-1.05": a PPS down-step at the top of an APDO
inline constexpr int kErrCells = 8;         // "Δ-12.34V"

// The volt scale of a graph: rows from hi_mv (top) to lo_mv (bottom). A step with a target spans 55 % .. 120 % of it, stretched
// to hold its band; a sweep 0 .. 108 % of its top.
struct Scale {
    int lo_mv = 0, hi_mv = 1;
};
Scale step_scale(int target_mv, charger_test::PassBand b);
Scale sweep_scale(int hi_mv);
// A step walk zooms to its own path: anchor (its base) .. kStepWalkCount quanta above, two quanta either side, so each level is a
// stair of ~14 rows. walk_fits: the path measured from base (a quantum of slack each side) stays on the scale; else re-anchor.
Scale walk_scale(int anchor_mv, unsigned step_mv);
bool walk_fits(Scale s, int base_mv, int step_mv);
// The row of mv in a graph of h rows (0 = top), clamped to the graph; mv_at_row is its inverse (a row's middle).
int row_of(int mv, Scale s, int h);
int mv_at_row(int row, Scale s, int h);
// The band's rows top..bottom (inclusive), at least kBandMinRows tall around its middle.
inline constexpr int kBandMinRows = 3;
struct Rows { int top = 0, bottom = -1; };
Rows band_rows(int lo_mv, int hi_mv, Scale s, int h);

// A sweep's x axis is its setpoint: column c of w stands for set_at(c); a setpoint lands in col_of(). lo < hi.
int col_of(int set_mv, int lo_mv, int hi_mv, int w);
int set_at(int col, int lo_mv, int hi_mv, int w);

// The run strip: "done/total" (font 16, x6), the pass / fail / skip counters (a 12 px verdict glyph, then the number) and the clock
// right-aligned at w - 6. A wide strip drops the counters' numbers, then the clock, to the 12 px font (tier 1, 2).
struct Strip {
    uint8_t tier = 0;                // 0: all font 16; 1: counter numbers font 12; 2: the clock too
    int16_t glyph_x[3] = {}, num_x[3] = {};
    int16_t clock_x = 0;             // left edge of the right-aligned clock
    bool fits = false;
};
Strip strip_layout(unsigned done, unsigned total, const unsigned (&n)[3], uint32_t secs, int w);
void put_clock(StrBufBase &out, uint32_t secs);   // m:ss

// The word top-left of the graph: what the run is doing (Request, Hold, Release, Sweep, ...); "" when nothing.
const char *phase_word(charger_test::State st, charger_test::Interlude il, bool sweep);
// The same, but a step walk in flight reads "Walk n/5": the quanta moved so far out of kStepWalkCount (0 = at its base).
void put_phase(StrBufBase &out, charger_test::State st, charger_test::Interlude il, bool sweep, const charger_test::WalkLive &w);
inline constexpr int kPhaseCells = 10;      // "Charger ID"

}  // namespace k2::runview
