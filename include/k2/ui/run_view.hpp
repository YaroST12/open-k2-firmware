// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger-test Running view's pure part (tests/test_run_view.cpp): the limit the charger announced, the ladder's zoom, the
// min ... set ... max line and the error, the judged rule, the run strip's layout and the phase word. Values in, text and
// scales out; the painting is ChargerTestPage::paint_running (layout: run_layout.hpp).
#pragma once
#include <cstdint>

#include "k2/chargertest/charger_test.hpp"
#include "k2/ui/ui_calc.hpp"

namespace k2::runview {

// The limit line: only what the charger itself announced for the level under test. Amps: a PD fixed / PPS / SPR AVS PDO's
// current, a UFCS mode's, the SCP level's. Watts: an EPR AVS PDO's PDP, a Xiaomi mode's level. None: nothing announced (left blank).
enum class LimitKind : uint8_t { None, Amps, Watts };
struct Limit {
    LimitKind kind = LimitKind::None;
    uint32_t value = 0;   // mA or W
};
Limit limit_of(const charger_test::Step &s);
void put_limit(StrBufBase &out, Limit l);   // "5A max", "3.25A max", "140W max"; nothing for None
inline constexpr int kLimitCells = 9;       // "3.25A max", "140W max"

// The error (reading - target): "Δ-12mV" under 1 V, else "Δ+1.98V" (10 mV steps).
void put_err(StrBufBase &out, int err_mv);
inline constexpr int kErrCells = 8;         // "Δ-12.34V"
// A step walk's level at its quantum (the ladder's labels): PPS 20 mV: 2 decimals; AVS 100 mV: 1 on a whole 100 mV level, else 2.
int target_decimals(int set_mv, unsigned step_mv);

// The ladder's volt scale (kit::Ladder): from lo_mv (bottom) to hi_mv (top). Chosen when a row starts (a walk re-anchors once,
// walk_fits), never per tick: a rescale repaints the whole ladder.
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

// The run strip: "done/total" (font 16, x6), the pass / fail / skip counters (a 12 px verdict glyph, then the number) and the clock
// right-aligned at w - 6 in a fixed kClockCells box (it never moves as it grows: a mapped landscape would leave the old clock's edge).
// A wide strip drops the counters' numbers, then the clock, to the 12 px font (tier 1, 2).
struct Strip {
    uint8_t tier = 0;                // 0: all font 16; 1: counter numbers font 12; 2: the clock too
    int16_t glyph_x[3] = {}, num_x[3] = {};
    int16_t clock_x = 0;             // left edge of the clock's box
    bool fits = false;
};
inline constexpr int kClockCells = 6;               // "999:59"
inline constexpr uint32_t kClockMaxS = 999 * 60 + 59;
Strip strip_layout(unsigned done, unsigned total, const unsigned (&n)[3], int w);
void put_clock(StrBufBase &out, uint32_t secs);   // m:ss, at most 999:59

// The phase line's word: what the run is doing (Request, Hold, Release, Sweep, ...); "" when nothing.
const char *phase_word(charger_test::State st, charger_test::Interlude il, bool sweep);
// The same, but a step walk in flight reads "Walk n/5": the quanta moved so far out of kStepWalkCount (0 = at its base), and the PD
// spec stage "Spec n/N": the engine's item in its family (the count restarts with every family).
// A sweep's phase word carries where its set point sits in the row's range ("Sweep 53%", sweep_pct; -1 = the word alone): the ladder
// zooms on the point, so the range position lives here (user, 2026-11-28).
void put_phase(StrBufBase &out, charger_test::State st, charger_test::Interlude il, bool sweep, const charger_test::WalkLive &w,
               const charger_test::SpecPoint &sp = {}, int sweep_pct = -1);
// The set point's place in [lo, hi] in whole percent (0..100, clamped), -1 with no set point; a one-point range is 100.
int sweep_pct(int lo_mv, int hi_mv, int set_mv);
inline constexpr int kPhaseCells = 10;      // "Charger ID"

}  // namespace k2::runview
