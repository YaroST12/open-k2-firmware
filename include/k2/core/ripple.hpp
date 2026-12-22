// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Pure VBUS ripple analysis and oscilloscope drawing over PA1 DMA captures (512 samples). Integer math only.
// Why each rule is what it is, with sources: docs/research/ripple-scope.md. tools/web/k2scope.js and tools/ripple_scope.py
// carry the same rules; tests/fixtures/ripple_vectors.txt holds all three to the same answers.
// Suffixes: _q4 = 1/16, _q8 = 1/256 of a count or of a sample.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/ui/ui_calc.hpp"
#include "k2/core/strpack.hpp"

namespace k2::ripple {

// Front-end analog gain between VBUS AC ripple and PA1 pin voltage (VBUS_ac = PA1_ac * kGainNum / kGainDen). Not measured yet:
// every readout is the pin's own millivolts and says "PA1". `k2_remote.py ripple-cal` measures the ratio; put it here and set
// kCalibrated in the same commit.
inline constexpr std::int32_t kGainNum = 1;
inline constexpr std::int32_t kGainDen = 1;
inline constexpr bool kCalibrated = false;

// First samples after switching ADC1 from the scan sequence to PA1 carry mux-settling transients.
inline constexpr std::size_t kSkipSamples = 4;

// Noise floor in raw 12-bit ADC counts peak-to-peak (after skipping mux settling; ~8 mVpp at 3.3 V).
inline constexpr std::uint16_t kNoiseFloorCounts = 10;

// VREFINT counts at VDD 3.3 V, used while no reading is there (0).
inline constexpr std::uint16_t kNominalVref = 1489;

// The readouts cover this long, not one capture: p-p and RMS of a burst or a slow swing need more than one 0.5 .. 8.6 ms look,
// and digits may change at most 4 times a second.
inline constexpr std::uint32_t kWindowMs = 500;
inline constexpr std::uint8_t kWindowMaxShots = 24;   // keeps the 32-bit sums in range
// A capture with a worse trigger than the drawn one (none, or an edge in the middle of a burst) replaces it only when it is
// this old: a scope's Auto mode, slowed to stay readable. A signal with a frequency gets longer, its trigger will come.
inline constexpr std::uint32_t kFreeRunMs = 250;
inline constexpr std::uint32_t kWaitTriggerMs = 1000;
// A capture slower than code 0 folds a fast ripple down to a false low frequency. Above this, only the code 0 look counts (it
// is 0.48 ms long, so it holds two cycles from here up).
inline constexpr std::uint32_t kSlowFreqMaxHz = 4200;
// The frequency to believe: `own` from a capture at `code`, `fast` from the last code 0 look (0 = it saw nothing).
constexpr std::uint32_t trusted_freq(std::uint8_t code, std::uint32_t own, std::uint32_t fast) {
    return code == 0 ? own : fast != 0 ? fast : own <= kSlowFreqMaxHz ? own : 0;
}

// Oscilloscope grid geometry: 4 horizontal divisions, 4 vertical divisions (+-2 divs around 0 mV).
inline constexpr std::uint8_t kHorizDivs = 4;
inline constexpr std::uint8_t kVertDivs = 4;

// Fast PA1 timebases. Each maps to an ADC1 sample-time code (0..7 at 15 MHz) whose 508 usable samples outlast the shown
// 4 * us_per_div by at least two fifths, one cycle of the slowest signal Auto puts there, so every capture holds a trigger the
// window fits around. 2 ms/div has only 0.5 ms to spare (code 7 is the slowest): there some captures have none.
struct Timebase {
    std::uint16_t us_per_div;   // microseconds per horizontal division
    std::uint8_t sample_code;   // ADC1 SPT code (0..7)
    const char *label;          // compact chip text ("50us", "100us", ...)
    const char *menu_label;     // settings row text ("50 us/div", ...)
};

inline constexpr std::uint8_t kTimebaseCount = 7;
inline constexpr Timebase kTimebases[kTimebaseCount] = {
    {25,   0, "25us",  K2_P("25 us/div")},
    {50,   0, "50us",  K2_P("50 us/div")},
    {100,  1, K2_P("100us"), K2_P("100 us/div")},
    {200,  3, K2_P("200us"), K2_P("200 us/div")},
    {500,  6, K2_P("500us"), K2_P("500 us/div")},
    {1000, 7, "1ms",   K2_P("1 ms/div")},
    {2000, 7, "2ms",   K2_P("2 ms/div")},
};
inline constexpr std::uint8_t kDefaultTimebase = 1;   // 50 us/div (200 us span, 1.07 MS/s)
inline constexpr std::uint8_t kTimebaseSettingCount = kTimebaseCount + 1;   // 0 = Auto, 1..7 = fixed kTimebases[setting - 1]

// Vertical scales: 0 = Auto, 1..6 = fixed mV/div (+-2 divs = +-2*mv_per_div full scale).
inline constexpr std::uint8_t kScaleCount = 7;
inline constexpr std::uint16_t kScaleMv[kScaleCount] = {0, 10, 20, 50, 100, 200, 500};
inline constexpr const char *kScaleLabel[kScaleCount] = {"AUTO", "10mV", "20mV", "50mV", K2_P("100mV"), K2_P("200mV"), K2_P("500mV")};
inline constexpr const char *kScaleMenu[kScaleCount] = {"Auto", K2_P("10 mV/div"), K2_P("20 mV/div"), K2_P("50 mV/div"), K2_P("100 mV/div"), K2_P("200 mV/div"), K2_P("500 mV/div")};

enum class Trigger : std::uint8_t { Auto = 0, Free = 1 };

// One capture, analysed.
struct Shot {
    std::uint16_t lo = 0, hi = 0;      // raw extremes, every usable sample
    std::uint16_t mean_q4 = 0;
    std::uint16_t win_q4 = 0;          // the shown window, in samples
    std::uint16_t start_q4 = 0;        // its left edge: a quarter of the window before the trigger, 0 without one
    bool valid = false;
    std::uint8_t trig = 0;             // 0 none, 1 an edge, 2 the edge that ends a quiet time (a burst start)
    std::uint32_t ms_q4 = 0;           // mean square around the mean, counts^2
    std::uint32_t freq_hz = 0;         // 0: nothing regular in it
    std::uint16_t pp() const { return static_cast<std::uint16_t>(hi - lo); }
    bool below_floor() const { return pp() <= kNoiseFloorCounts; }
};

// What the page prints.
struct Readout {
    std::int32_t vpp_mv = 0, vrms_mv = 0;
    std::uint32_t freq_hz = 0;         // 0: below the floor or nothing regular
    bool valid = false, below_floor = false, clipped = false;
};

// The captures of the last kWindowMs put together. add() returns true when a window closed and `out`, `lo`, `hi` and
// `center_q4` are new; the very first capture publishes at once.
struct Meter {
    Readout out;
    std::uint16_t lo = 0, hi = 0;      // raw extremes of the closed window
    std::uint16_t center_q4 = 0;       // 0 mV of the plot: the AC coupling keeps the bias still, so one capture must not move it
    bool add(const Shot &s, std::uint32_t freq_hz, std::uint16_t vref_raw, std::uint32_t now_ms);

private:
    std::uint16_t run_lo_ = 0, run_hi_ = 0, ref_q4_ = 0;
    std::uint8_t shots_ = 0;
    std::int32_t sum_q2_ = 0;          // capture means against ref_q4_
    std::uint32_t sum_sq_q4_ = 0, freq_ = 0, since_ms_ = 0;
};

// Auto time/div: hops on every capture until something regular was seen, then moves only when a window closes, so a capture
// that fell between two bursts does not change the time base.
struct AutoTime {
    std::uint8_t tb = kDefaultTimebase;
    bool locked = false;
    bool step(std::uint32_t freq_hz, bool below_floor, bool window_closed);   // true: tb changed
};

// Per-column vertical pixel span [lo, hi] (inclusive, 0 = top of plot, h-1 = bottom).
struct ColSpan {
    std::uint8_t lo = 0;
    std::uint8_t hi = 0;
    friend bool operator==(const ColSpan &, const ColSpan &) = default;
};
inline constexpr std::uint8_t kNoCol = 0xFF;   // both ends: nothing drawn in this column

// Widens `env` to hold `c`; true when it grew.
bool widen(ColSpan &env, ColSpan c);
// A drawn picture moved from w0 x h0 to w1 x h1 pixels in place (the K2 turned while the trace is held).
void refit(std::span<ColSpan> cols, std::uint16_t w0, std::uint16_t w1, std::uint8_t h0, std::uint8_t h1);

// Millivolts of a count difference (1/16 counts), rounded; vref_raw 0 = nominal.
std::int32_t counts_to_mv(std::int32_t delta_q4, std::uint16_t vref_raw);

// Auto mV/div: the smallest step that holds peak_mv within 85 % of +-2 divisions. Grows at once; shrinks only when `may_shrink`
// (a window closed) and the peak fits the smaller step with a fifth to spare. cur 0 = no scale yet.
std::uint16_t auto_mv_per_div(std::uint16_t cur, std::int32_t peak_mv, bool may_shrink);

// Settings menu label for a timebase setting (0 = "Auto", 1..7 = kTimebases[setting - 1].menu_label).
const char *timebase_menu_label(std::uint8_t setting);

// Physical timebase for a frequency: keeps `cur` (not the slowest) while it shows 1.5 .. 8 cycles, else the fastest one with 2.5 cycles or more.
std::uint8_t resolve_auto_timebase(std::uint8_t cur_tb, std::uint32_t freq_hz);

// Extremes, mean square, frequency and trigger of one capture. `work` holds the crossings (kWorkSize is always enough).
inline constexpr std::size_t kWorkSize = 256;
Shot analyze(std::span<const std::uint16_t> samples, std::uint32_t period_ns, std::uint8_t timebase_idx, Trigger trig,
             std::span<std::uint16_t> work);

// Plot row of a level: 0 = top, plot_h - 1 = bottom, clamped; center_q4 lies on the middle row, +-2 divisions fill the plot.
struct Scale {
    std::uint32_t k_q12;       // pixels per count
    std::uint16_t center_q4;
    std::uint8_t plot_h;
    Scale(std::uint16_t center, std::uint16_t mv_per_div, std::uint16_t vref_raw, std::uint8_t h);
    std::uint8_t row(std::uint32_t level_q4) const;
};

// The shown window as one vertical span per column: the straight line through the samples, drawn exactly. A span covers the line
// where it enters and leaves the column and every sample between, so neighbours always touch and no sample is dropped.
void project(std::span<const std::uint16_t> samples, const Shot &shot, const Scale &scale, std::span<ColSpan> cols);

// Formatters for the Ripple page readouts. "PA1" stands in front of the p-p until kCalibrated.
void fmt_vpp(const Readout &r, StrBuf<16> &out);    // "PA1 < floor", "PA1 42mVpp", "PA1 1.24Vpp", "PA1 clipped", "n/a"
void fmt_vrms(const Readout &r, StrBuf<16> &out);   // "14mVrms", "n/a"
void fmt_freq(const Readout &r, StrBuf<16> &out);   // "62.5kHz", "420Hz", "n/a"

}  // namespace k2::ripple
