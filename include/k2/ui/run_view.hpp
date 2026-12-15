// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger-test Running view's pure part (tests/test_run_view.cpp): the window bar's zoom, the
// min ... set ... max line and the error, the judged rule, the run strip's layout and the phase word. Values in, text and
// scales out; the painting is ChargerTestPage::paint_running (layout: run_layout.hpp).
#pragma once
#include <cstdint>

#include "k2/chargertest/charger_test.hpp"
#include "k2/ui/ui_calc.hpp"

namespace k2::runview {

// The error (reading - target): "Δ-12mV" under 1 V, else "Δ+1.98V" (10 mV steps).
void put_err(StrBufBase &out, int err_mv);
inline constexpr int kErrCells = 8;         // "Δ-12.34V"

// The window bar's volt scale (kit::WindowBar): from lo_mv (left) to hi_mv (right). Chosen when a row starts (a walk re-anchors once,
// walk_fits), never per tick: a rescale moves every mark of the bar.
struct Scale {
    int lo_mv = 0, hi_mv = 1;
};
// A row with a target: 2.4 x its window each side of the target (at least 200 mV in all). A range with no target (centred =
// false, the VOOC family): the range and a quarter of it each side. No window: the target +- 10 %.
Scale ladder_scale(int target_mv, charger_test::PassBand b);
// A sweep: its whole point range, a twentieth (at least 200 mV) each side; the set point's tick and window move, the axis does not.
Scale sweep_range_scale(int lo_mv, int hi_mv);
// No row to zoom on (an interlude, a handshake): 0 .. 108 % of the plan's top.
Scale sweep_scale(int hi_mv);
// A step walk zooms to its own path: anchor (its base) .. kStepWalkCount quanta above, two quanta either side. walk_fits: the path
// measured from base (a quantum of slack each side) stays on the scale; else re-anchor.
Scale walk_scale(int anchor_mv, unsigned step_mv);
bool walk_fits(Scale s, int base_mv, int step_mv);

// The window line under the hero: min ... set ... max. Fixed-voltage rows read absolute bounds ("8.70", "9.00", "9.15"); PPS / AVS
// rows (holds, walks, sweeps) offsets from the set ("-1.44", "14.40", "+0.25"). A range with no target (VOOC) reads its bounds and
// no set. Volts to 10 mV.
bool bounds_as_offsets(const charger_test::Step &s);
struct Bounds {
    StrBuf<8> lo, set, hi;   // set empty: no target
};
void put_bounds(Bounds &out, int target_mv, charger_test::PassBand b, bool offsets);
// Where a reading sits against the window: -1 below, 0 inside, +1 above (the crossed bound turns red once judged).
int side(int mv, charger_test::PassBand b);
// A reading is judged once the charger should be there: a sweep at every point, a walk once its base is recorded (moving), a
// fixed step once it holds. A baseline or a Request in flight is not a miss.
constexpr bool judged(int vbus_mv, charger_test::State st, bool moving) {
    return vbus_mv >= 0 && (moving || st == charger_test::State::Holding);
}

// The run strip: "done/total" (font 16, x6), the counters pass / caution / fail / skip (a 12 px verdict glyph, then the number; the
// caution slot only when non-zero) and the clock right-aligned at w - 6 in a fixed kClockCells box (it never moves as it grows: a
// mapped landscape would leave the old clock's edge). A wide strip drops the counters' numbers, then the clock, then done/total to
// the 12 px font and tightens the gaps (tier 1, 2, 3).
inline constexpr int kStripSlots = 4;   // pass, caution, fail, skip
struct Strip {
    uint8_t tier = 0;                // 0: all font 16; 1: counter numbers font 12; 2: the clock too; 3: done/total too, tighter gaps
    int16_t glyph_x[kStripSlots] = {}, num_x[kStripSlots] = {};   // glyph_x -1: the slot is not shown (a caution count of 0)
    int16_t clock_x = 0;             // left edge of the clock's box
    bool fits = false;
};
inline constexpr int kClockCells = 6;               // "999:59"
inline constexpr uint32_t kClockMaxS = 999 * 60 + 59;
Strip strip_layout(unsigned done, unsigned total, const unsigned (&n)[kStripSlots], int w, bool clock = true);   // no clock: the counters may run to w - 6
void put_clock(StrBufBase &out, uint32_t secs);   // m:ss, at most 999:59

// The phase line's word: what the run is doing (Request, Hold, Release, Sweep, ...); "" when nothing.
const char *phase_word(charger_test::State st, charger_test::Interlude il, bool sweep);
// The same, but a step walk in flight reads "Walk n/5": the quanta moved so far out of kStepWalkCount (0 = at its base).
// A sweep's phase word carries where its set point sits in the row's range ("Sweep 53%", sweep_pct; -1 = the word alone): the ladder
// zooms on the point, so the range position lives here (user, 2026-11-28).
void put_phase(StrBufBase &out, charger_test::State st, charger_test::Interlude il, bool sweep, const charger_test::WalkLive &w,
               int sweep_pct = -1);
// The set point's place in [lo, hi] in whole percent (0..100, clamped), -1 with no set point; a one-point range is 100.
int sweep_pct(int lo_mv, int hi_mv, int set_mv);
inline constexpr int kPhaseCells = 10;      // "Charger ID"

}  // namespace k2::runview
