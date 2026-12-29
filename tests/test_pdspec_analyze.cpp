// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, the timing analysis (k2/pdspec/analyze.hpp) over transition captures: synthetic traces with hand-worked expected
// values, the capture stream round trip (encode -> decode -> analyze, the path a recorded fixture takes) and the live Hard Reset / detach
// tracker. Recorded captures from the hardware go under tests/fixtures/pdspec/ and are read by the fixture cases at the end.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "k2/pd/prog_track.hpp"
#include "k2/pd/transcap_calc.hpp"
#include "k2/pdspec/analyze.hpp"
#include "k2/pdspec/prog_judge.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::pdspec;
using transcap::Mark;
using transcap::Marker;
using transcap::Sample;

namespace {

constexpr std::uint32_t kT0 = 1'000'000;   // the Request's TX start in every synthetic trace (us)

// A synthetic capture: one sample per millisecond from `from_ms` to `to_ms` (relative to kT0), VBUS from `f(ms)`.
struct Trace {
    std::vector<Sample> s;
    std::vector<Marker> m;
    template <class F>
    void fill(int from_ms, int to_ms, F f) {
        for (int ms = from_ms; ms <= to_ms; ++ms)
            s.push_back({kT0 + std::uint32_t(ms * 1000), std::uint16_t(f(ms)), 0, 0});
    }
    void mark(int ms, Mark code) { m.push_back({kT0 + std::uint32_t(ms * 1000), std::uint8_t(code), 0, 0}); }
    transcap::View view() const { return {s, m}; }
};

Edges edges(int accept_ms, int psrdy_ms) {
    Edges e;
    e.req_us = kT0;
    e.accept_us = kT0 + std::uint32_t(accept_ms * 1000);
    e.psrdy_us = kT0 + std::uint32_t(psrdy_ms * 1000);
    e.accept = true;
    e.psrdy = psrdy_ms >= 0;
    return e;
}

// 5 V -> 9 V, clean: Accept at 10 ms, VBUS starts 30 ms after it and rises 100 mV/ms to 9 V (40 ms), PS_RDY at 130 ms.
void clean_up_step() {
    Trace t;
    t.fill(-50, 1500, [](int ms) { return ms < 40 ? 5000 : ms < 80 ? 5000 + (ms - 40) * 100 : 9000; });
    const TransitionOut o = analyze_transition(t.view(), {edges(10, 130), 5000, 9000});
    // Departure: a tenth of the step (400 mV) is first exceeded at 45 ms (500 mV), 35 ms after the Accept.
    CHECK_COND(o.start.seen);
    CHECK_EQ(o.start.us, 35000u);
    CHECK_EQ(o.start.gap_us, 1000u);
    // vSrcNew of 9 V is 8550..9450 mV: 8600 mV at 76 ms is the first sample inside, and VBUS stays there: 66 ms after the Accept.
    CHECK_COND(o.band.seen);
    CHECK_EQ(o.band.us, 66000u);
    CHECK_COND(o.psrdy_known);
    CHECK_EQ(o.vbus_at_psrdy_mv, 9000);
    CHECK_EQ(o.peak_mv, 9000);
    CHECK_COND(o.final_valid);
    CHECK_EQ(o.final_mv, 9000);
    CHECK_EQ(o.max_gap_us, 1000u);
}

// 20 V -> 5 V on an unloaded source: PS_RDY 90 ms after the Accept while VBUS falls at 10 V/s: VBUS at PS_RDY is 19300 mV, far
// above 5.25 V, and the band is not reached inside the window (the fall needs 1475 ms from 30 ms after the Accept).
void slow_fall_with_early_ps_rdy() {
    Trace t;
    t.fill(-50, 1500, [](int ms) { return ms < 40 ? 20000 : 20000 - (ms - 40) * 10; });
    const TransitionOut o = analyze_transition(t.view(), {edges(10, 100), 20000, 5000});
    CHECK_COND(o.psrdy_known);
    CHECK_EQ(o.vbus_at_psrdy_mv, 19400);
    CHECK_COND(!o.band.seen);
    CHECK_EQ(o.last_mv, 5400);          // 1500 ms: 20000 - 1460 * 10
    CHECK_EQ(o.last_us, 1490000u);      // the window ends 1490 ms after the Accept
    CHECK_COND(!o.final_valid);
    CHECK_EQ(o.peak_mv, 5400);          // a down-step reports the lowest VBUS
    // Departure: a tenth of 15 V is 1500 mV, first exceeded at 191 ms (1510 mV down): 181 ms after the Accept.
    CHECK_EQ(o.start.us, 181000u);
}

// 5 V -> 9 V that overshoots to 10.1 V for a few ms and settles: the peak is reported; the band entry is the sample after which VBUS
// stays inside (the overshoot leaves the band, so the entry is after it).
void overshoot() {
    Trace t;
    t.fill(-50, 1500, [](int ms) {
        if (ms < 40) return 5000;
        if (ms < 80) return 5000 + (ms - 40) * 100;
        if (ms < 85) return 10100;
        return 9000;
    });
    const TransitionOut o = analyze_transition(t.view(), {edges(10, 200), 5000, 9000});
    CHECK_EQ(o.peak_mv, 10100);
    CHECK_EQ(o.band.us, 75000u);   // 85 ms, the first sample back inside
}

// A 20 ms hole in the sampling (a long paint) right where VBUS departs: the departure is seen at the first sample after the hole, and
// the gap before it is its uncertainty.
void gap_is_the_uncertainty() {
    Trace t;
    t.fill(-50, 39, [](int) { return 5000; });
    t.fill(60, 1500, [](int ms) { return ms < 80 ? 5000 + (ms - 40) * 100 : 9000; });
    const TransitionOut o = analyze_transition(t.view(), {edges(10, 130), 5000, 9000});
    CHECK_EQ(o.start.us, 50000u);     // 60 ms
    CHECK_EQ(o.start.gap_us, 21000u); // 39 ms -> 60 ms
    CHECK_EQ(o.max_gap_us, 21000u);
}

// No PS_RDY (the source took the step without one): VBUS at PS_RDY is unknown, the rest is measured.
void no_ps_rdy() {
    Trace t;
    t.fill(-50, 1500, [](int ms) { return ms < 40 ? 5000 : ms < 80 ? 5000 + (ms - 40) * 100 : 9000; });
    const TransitionOut o = analyze_transition(t.view(), {edges(10, -1), 5000, 9000});
    CHECK_COND(!o.psrdy_known);
    CHECK_COND(o.band.seen);
}

// The edges from the capture's own markers: the first Request at or after the start, then its Accept and PS_RDY.
void edges_from_markers() {
    Trace t;
    t.fill(-50, 300, [](int) { return 5000; });
    t.mark(-20, Mark::TxRequest);   // an older Request: before the start, not this transition's
    t.mark(-10, Mark::Accept);
    t.mark(0, Mark::TxRequest);
    t.mark(12, Mark::Accept);
    t.mark(140, Mark::PsRdy);
    const Edges e = find_edges(t.view(), kT0 - 1000);
    CHECK_EQ(e.req_us, kT0);
    CHECK_COND(e.accept);
    CHECK_EQ(e.accept_us, kT0 + 12000);
    CHECK_COND(e.psrdy);
    CHECK_EQ(e.psrdy_us, kT0 + 140000);
    Trace r;   // a Reject instead of an Accept: no Accept, no PS_RDY
    r.fill(0, 10, [](int) { return 5000; });
    r.mark(0, Mark::TxRequest);
    r.mark(5, Mark::Reject);
    const Edges f = find_edges(r.view(), kT0);
    CHECK_COND(!f.accept);
    CHECK_COND(f.rejected);
    CHECK_COND(!f.psrdy);
}

// A PPS step of 20 mV: VBUS 5000 mV, moves to 5020 mV 12 ms after the Accept with +-2 mV of noise; the final level is the mean of the
// last 50 ms, the settle time the moment from which the mean stays within 10 mV of it.
void pps_step() {
    Trace t;
    t.fill(-20, 300, [](int ms) {
        const int noise = (ms % 3) - 1;   // -1, 0, +1, ... (x2 below)
        return (ms < 22 ? 5000 : 5020) + 2 * noise;
    });
    const StepOut o = analyze_step(t.view(), {kT0 + 10000, 5000, 5020});
    CHECK_COND(o.valid);
    CHECK_EQ(o.final_mv, 5020);
    // vPpsNew of 5020 mV is +-251 mV: the old level is already inside it, so the band is entered at the Accept's own sample.
    CHECK_COND(o.band.seen);
    CHECK_EQ(o.band.us, 0u);
    CHECK_EQ(o.out_us, 0u);
    CHECK_COND(o.settled);
    CHECK_EQ(o.settle.us, 13000u);   // 23 ms: 5002, 4998, 5020, 5022 average 5010 (22 ms: 5000, 5002, 4998, 5020 = 5005, out)
}

// A recorded PPS step (Anker IQ4, APDO 3.3-11 V, 7000 -> 7020 mV, transition capture of 2026-11-14, cut to the engine's window of
// 300 ms after the Request). The level arrives 4.8 ms after the Accept (the first sample at the new level). The monitor's samples
// scatter by sd ~3.5 mV around it, single ones by up to 12.6 mV (7039 mV at 262 ms): judged sample by sample against +-10 mV the
// step "settled" at 263.7 ms, the last noise spike. The settle is judged on a short moving mean, which sees the source, not the noise.
void pps_step_recorded() {
    std::FILE* f = std::fopen("tests/fixtures/pdspec/iq4_pps_7000_7020.csv", "r");
    CHECK_COND(f != nullptr);
    if (!f) return;
    Trace t;
    char line[128];
    long pre_sum = 0;
    int pre_n = 0;
    constexpr double kRequestMs = -198.457, kAcceptMs = -191.292, kWindowMs = 300.0;
    auto us = [](double ms) { return std::uint32_t(std::int64_t(kT0) + std::llround((ms - kRequestMs) * 1000.0)); };
    while (std::fgets(line, sizeof line, f)) {
        double ms = 0;
        int mv = 0;
        if (std::sscanf(line, "%lf,%d,", &ms, &mv) != 2 || mv <= 0) continue;   // the header and the marker rows
        if (ms > kRequestMs + kWindowMs) break;
        if (ms < kRequestMs) { pre_sum += mv; ++pre_n; }   // the level before the Request
        t.s.push_back({us(ms), std::uint16_t(mv), 0, 0});
    }
    std::fclose(f);
    const StepOut o = analyze_step(t.view(), {us(kAcceptMs), 7000, 7020});
    CHECK_COND(o.valid);
    CHECK_COND(o.final_mv >= 7020 && o.final_mv <= 7032);
    CHECK_COND(o.settled);
    CHECK_COND(o.settle.us >= 4800 && o.settle.us <= 10000);
    // Its steadiness after tPpsSrcTransSmall (25 ms): the mean of four moves by a few mV only (the monitor's scatter, sd ~3.5 mV per
    // sample), far under the 50 mV the stable check allows; without a steady start the spread is not taken.
    const StepOut st = analyze_step(t.view(), {us(kAcceptMs), 7000, 7020, 25000});
    CHECK_COND(st.spread_known);
    CHECK_COND(st.spread_mv <= 15);
    std::printf("  IQ4 7020 mV: spread %d mV after 25 ms\n", int(st.spread_mv));
    CHECK_COND(!o.spread_known);
    // The same clean 20 mV step is no fold and no break, and a lone noisy sample taken for the settled level (7039) is none either.
    CHECK_COND(pre_n > 0);
    const int before = int(pre_sum / pre_n);
    CHECK_EQ(int(pd::track_step(7000, before, 7020, o.final_mv)), int(pd::Track::None));
    CHECK_EQ(int(pd::track_step(7000, before, 7020, 7039)), int(pd::Track::None));
}

// ---- the settle row and the meter's noise (P70) ----
// The capture reads the monitor's register about every millisecond. A monitor model: a conversion ends every conv_us (INA226 280 us,
// INA237 300 us, docs/hardware/K2.md section 8), rounds to its LSB (1.25 / 3.125 mV) and carries white noise of sd noise_mv; the register
// holds the mean of the last `avg` of them, renewed every avg conversions (16 = the INA237 capture up to 1.4.3-512, 1 = both chips now).
// The noise figure is swept: the INA226's is recorded (sd ~3.5 mV), the INA237's is not measured and the source's own ripple adds to both.
struct Meter { const char* name; int conv_us; double lsb_mv; int avg; };
constexpr Meter kIna226{"INA226", 280, 1.25, 1}, kIna237{"INA237", 300, 3.125, 1}, kIna237Avg{"INA237, 16 averages", 300, 3.125, 16};

double gauss(std::uint32_t& lcg) {   // the sum of 12 uniform draws
    double s = 0;
    for (int i = 0; i < 12; ++i) { lcg = lcg * 1103515245u + 12345u; s += double(lcg >> 8 & 0xFFFF) / 65536.0; }
    return s - 6.0;
}
template <class F>
Trace metered(const Meter& m, double noise_mv, std::uint32_t seed, F level) {
    Trace t;
    std::uint32_t lcg = seed * 2654435761u + 1;
    int next = -30000, n = 0;   // us
    double sum = 0, reg = level(-30.0);
    for (int ms = -20; ms <= 300; ++ms) {
        for (; next <= ms * 1000; next += m.conv_us) {
            sum += std::round((level(next / 1000.0) + noise_mv * gauss(lcg)) / m.lsb_mv) * m.lsb_mv;
            if (++n == m.avg) { reg = sum / n; sum = 0; n = 0; }
        }
        t.s.push_back({kT0 + std::uint32_t(ms * 1000), std::uint16_t(std::lround(reg)), 0, 0});
    }
    return t;
}
// 360 steps of 20 mV (one PPS window's fine zones, up and down); how many read over tPpsSrcTransSmall (25 ms) or never settled.
template <class F>
int slow_settles(const Meter& m, double noise_mv, F level) {
    int bad = 0;
    for (std::uint32_t k = 0; k < 360; ++k) {
        const int from = 9000, to = k & 1 ? 8980 : 9020;
        const Trace t = metered(m, noise_mv, k + 1, [&](double ms) { return level(ms, double(from), double(to)); });
        const StepOut o = analyze_step(t.view(), {kT0 + 10000, from, to, 25000});
        CHECK_COND(o.valid);
        const ProgMeas p = measure_prog({5, false, 0, from, to}, o);
        CHECK_COND(p.band_c == Check::PpsSettle);
        bad += !passes(Kind::Max, p.band);
    }
    return bad;
}
void settle_under_meter_noise() {
    // A clean source: at the new level 5 ms after the Accept.
    const auto clean = [](double ms, double from, double to) { return ms < 15 ? from : to; };
    for (const double sd : {0.0, 2.0, 3.5, 5.0, 6.5, 8.0}) {
        const int a = slow_settles(kIna226, sd, clean), b = slow_settles(kIna237, sd, clean), old = slow_settles(kIna237Avg, sd, clean);
        std::printf("  settle, meter noise sd %.1f mV: late or never of 360: INA226 %d, INA237 %d, INA237 with 16 averages %d\n", sd, a, b, old);
        CHECK_EQ(old, 0);   // the averaging hid the noise: why the row rose with 5005ee5c
        CHECK_EQ(a, 0);
        CHECK_EQ(b, 0);
    }
    // A source that really is slow fails on both, under the same noise: late by a dead time, a ramp, an exponential approach, a level that
    // leaves again for 15 ms, and one still moving at the window's end.
    const auto late = [](double ms, double from, double to) { return ms < 60 ? from : to; };
    const auto ramp = [](double ms, double from, double to) { return ms < 10 ? from : ms > 90 ? to : from + (to - from) * (ms - 10) / 80; };
    const auto creep = [](double ms, double from, double to) { return ms < 10 ? from : to + (from - to) * std::exp(-(ms - 10) / 60); };
    const auto leaves = [](double ms, double from, double to) { return ms < 15 ? from : ms > 120 && ms < 135 ? to + 30 : to; };
    const auto moving = [](double ms, double from, double to) { return ms < 10 ? from : to + (to > from ? 1 : -1) * (ms - 10); };
    for (const Meter& m : {kIna226, kIna237})
        for (const double sd : {0.0, 3.5, 6.5}) {
            const int n[5] = {slow_settles(m, sd, late), slow_settles(m, sd, ramp), slow_settles(m, sd, creep), slow_settles(m, sd, leaves),
                              slow_settles(m, sd, moving)};
            std::printf("  real slow settles, %s, sd %.1f mV: late %d, ramp %d, creep %d, leaves %d, moving %d of 360\n", m.name, sd, n[0], n[1],
                        n[2], n[3], n[4]);
            for (const int x : n) CHECK_COND(x >= 342);   // 95 %: the ramp and the creep arrive only 15 ms past the limit, noise reads a few early
        }
}

// A slam up (PPS 3.3 -> 11 V): Accept at 10 ms, VBUS rises 100 mV/ms from 15 ms, overshoots to 11.7 V for 4 ms (92-95 ms), then sits
// at 11 V. vPpsNew of 11 V is 10450..11550 mV, judged on the raw samples (a mean would lag the entry and shrink the excursion): first
// inside at 87 ms (10500), out at 92-95 ms, back at 96 ms for good: band entry 96 ms (86 ms after the Accept), a 4 ms stretch out after
// the first entry, the peak 11.7 V (150 mV beyond vPpsNew).
void slam_up_with_overshoot() {
    Trace t;
    t.fill(-20, 400, [](int ms) { return ms < 15 ? 3300 : ms < 92 ? 3300 + (ms - 15) * 100 : ms < 96 ? 11700 : 11000; });
    const StepOut o = analyze_step(t.view(), {kT0 + 10000, 3300, 11000});
    CHECK_COND(o.valid);
    CHECK_EQ(o.final_mv, 11000);
    CHECK_COND(o.band.seen);
    CHECK_EQ(o.band.us, 86000u);
    CHECK_EQ(o.band.gap_us, 1000u);
    CHECK_EQ(o.out_us, 4000u);
    CHECK_EQ(o.peak_mv, 11700);
}

// A slow unloaded slam down (11 -> 3.3 V at 20 mV/ms from 30 ms): vPpsNew of 3.3 V tops at 3465 mV; the first sample inside is 3460 mV
// at 407 ms, 397 ms after the Accept. The lowest sample is the new level (no undershoot).
void slow_slam_down() {
    Trace t;
    t.fill(-20, 700, [](int ms) { return ms < 30 ? 11000 : std::max(3300, 11000 - (ms - 30) * 20); });
    const StepOut o = analyze_step(t.view(), {kT0 + 10000, 11000, 3300});
    CHECK_COND(o.band.seen);
    CHECK_EQ(o.band.us, 397000u);
    CHECK_EQ(o.out_us, 0u);
    CHECK_EQ(o.peak_mv, 3300);
    CHECK_EQ(o.final_mv, 3300);
    // An AVS band (the same +-5 %) and a window that ends before the level: no band, no final level inside it.
    Trace u;
    u.fill(-20, 200, [](int ms) { return ms < 30 ? 11000 : 11000 - (ms - 30) * 20; });
    const StepOut p = analyze_step(u.view(), {kT0 + 10000, 11000, 3300});
    CHECK_COND(!p.band.seen);
}

// The level's steadiness after the step's transition limit (StepIn::steady_us): the spread (max - min) of the mean of four samples from
// then to the window's end. A clean step has the monitor's scatter only; an output that toggles +100 mV inside that part shows it, and a
// toggle before it (the transition) does not count.
void step_spread() {
    const auto run = [](auto f) {
        Trace t;
        t.fill(-20, 300, f);
        return analyze_step(t.view(), {kT0 + 10000, 8020, 8000, 25000});
    };
    const auto noise = [](int ms) { return 2 * ((ms % 3) - 1); };   // -2, 0, +2
    const StepOut clean = run([&](int ms) { return (ms < 15 ? 8020 : 8000) + noise(ms); });
    CHECK_COND(clean.spread_known);
    CHECK_COND(clean.spread_mv <= 2);
    // +100 mV from 150 to 220 ms after the Request: inside the steady part.
    const StepOut tog = run([&](int ms) { return (ms < 15 ? 8020 : ms >= 150 && ms < 220 ? 8100 : 8000) + noise(ms); });
    CHECK_COND(tog.spread_known);
    CHECK_COND(tog.spread_mv >= 98 && tog.spread_mv <= 102);
    // The same excursion ending 30 ms after the Accept (before 35 ms + the four samples of the mean): only its last samples are in the
    // part judged, and they are back at the level.
    const StepOut early = run([&](int ms) { return (ms < 15 ? 8020 : ms < 34 ? 8100 : 8000) + noise(ms); });
    CHECK_COND(early.spread_mv <= 2);
    // One edge in the window, either way, on a step down or up: the level the tail ends on is not the one the step reached first.
    const StepOut low_high = run([&](int ms) { return (ms < 15 ? 8020 : ms < 150 ? 8000 : 8100) + noise(ms); });
    CHECK_COND(low_high.spread_mv >= 95);
    const StepOut high_low = run([&](int ms) { return (ms < 15 ? 8020 : ms < 150 ? 8100 : 8000) + noise(ms); });
    CHECK_COND(high_low.spread_mv >= 95);
    const auto up = [](auto f) {
        Trace t;
        t.fill(-20, 300, f);
        return analyze_step(t.view(), {kT0 + 10000, 7980, 8000, 25000});
    };
    const StepOut up_low_high = up([&](int ms) { return (ms < 15 ? 7980 : ms < 150 ? 8000 : 8100) + noise(ms); });
    CHECK_COND(up_low_high.spread_mv >= 95);
    const StepOut up_high_low = up([&](int ms) { return (ms < 15 ? 7980 : ms < 150 ? 8100 : 8000) + noise(ms); });
    CHECK_COND(up_high_low.spread_mv >= 95);
    // From the high phase: the level before it was high too, so the step lands on +100 mV and drops later.
    const StepOut from_high = run([&](int ms) { return (ms < 15 ? 8120 : ms < 150 ? 8100 : 8000) + noise(ms); });
    CHECK_COND(from_high.spread_mv >= 95);
    // A fall at 6 mV/ms, inside the band early and still falling after the step's limit: no spread.
    const StepOut fall6 = run([&](int ms) { return (ms < 15 ? 8500 : std::max(8000, 8500 - 6 * (ms - 15))) + noise(ms); });
    CHECK_COND(fall6.spread_known && fall6.spread_mv <= 15);   // the last 10 mV of the ramp and the scatter
    // A slow fall still on its way (1 mV/ms past the step's limit: the band check's finding) and one that lands 300 mV off the request:
    // no spread beyond the last stretch of the ramp.
    const StepOut slow = run([&](int ms) { return (ms < 15 ? 8500 : std::max(8000, 8500 - (ms - 15))) + noise(ms); });
    CHECK_COND(slow.spread_known && slow.spread_mv < 50);
    const StepOut off = run([&](int ms) { return (ms < 15 ? 8020 : ms < 20 ? 8310 : 8300) + noise(ms); });
    CHECK_COND(off.spread_mv <= 2);
    // A window that ends before the steady part has no spread.
    Trace u;
    u.fill(-20, 30, [](int) { return 8000; });
    const StepOut none = analyze_step(u.view(), {kT0 + 10000, 8020, 8000, 25000});
    CHECK_COND(!none.spread_known);
}

// The hold (the engine's extra look at an unsteady level, fed at poll pace): the spread of the mean of four readings.
void hold_track() {
    HoldTrack h;
    h.start();
    CHECK_COND(!h.known());
    for (int i = 0; i < 3; ++i) h.feed(8000);
    CHECK_COND(!h.known());
    CHECK_EQ(int(h.spread()), 0);
    for (int i = 0; i < 200; ++i) h.feed(8000 + ((i % 5) - 2) * 4);   // +-8 mV scatter
    CHECK_COND(h.known());
    CHECK_COND(h.spread() <= 8);
    for (int i = 0; i < 4; ++i) h.feed(8100);                          // a toggle: four readings high
    CHECK_COND(h.spread() >= 95);
    h.start();
    CHECK_COND(!h.known());
    CHECK_EQ(int(h.spread()), 0);
}

// The Hard Reset path, fed live at poll resolution: VBUS 20 V falls under vSafe0V 400 ms after the reset, stays dark until 1200 ms, is
// back above vSafe5V at 1300 ms; the capabilities arrive at 1420 ms.
void reset_track() {
    ResetTrack r;
    r.start(5000);
    for (std::uint32_t ms = 0; ms <= 2000; ms += 5) {
        std::int32_t mv = 20000;
        if (ms >= 100) mv = ms < 400 ? 20000 - std::int32_t(ms - 100) * 65 : 0;
        if (ms >= 400 && ms < 1200) mv = 300;
        if (ms >= 1200) mv = ms < 1300 ? 1000 + std::int32_t(ms - 1200) * 30 : 5050;
        r.feed(5000 + ms, mv, ms >= 1420);
    }
    const ResetTimes t = r.times();
    CHECK_COND(t.off_seen);
    CHECK_EQ(t.off_ms, 400u);       // 825 mV at 395 ms, 300 mV at 400 ms: the first sample under 800 mV
    CHECK_COND(t.up_seen);
    CHECK_EQ(t.dark_ms, 800u);      // 400 -> 1200 ms (first sample above 800 mV after the dark)
    CHECK_COND(t.on_seen);
    CHECK_EQ(t.turn_on_ms, 100u);   // 1200 -> 1300 ms (5050 mV, the first at or above 4750 mV)
    CHECK_COND(t.caps_seen);
    CHECK_EQ(t.caps_ms, 120u);      // 1300 -> 1420 ms
    CHECK_EQ(t.gap_ms, 5u);
}

// A capture through the persisted stream (the form a recorded fixture has): encode a Recorder, decode it, analyze the view.
void stream_round_trip() {
    static transcap::Recorder<2048, 64> rec;
    rec.arm();
    rec.trigger(kT0 - 50000, transcap::Reason::Manual);
    rec.mark(kT0, Mark::TxRequest);
    rec.mark(kT0 + 10000, Mark::Accept);
    rec.mark(kT0 + 130000, Mark::PsRdy);
    for (int ms = -50; ms <= 300; ++ms) {
        const int v = ms < 40 ? 5000 : ms < 80 ? 5000 + (ms - 40) * 100 : 9000;
        rec.push({kT0 + std::uint32_t(ms * 1000), std::uint16_t(v), 0, 0});
    }
    std::vector<std::uint8_t> buf(64 * 1024);
    const std::size_t n = transcap::encode(rec, buf);
    CHECK_COND(n > 0);
    std::vector<Sample> sm(4096);
    std::vector<Marker> mk(64);
    transcap::Decoded d;
    CHECK_COND(transcap::decode({buf.data(), n}, sm, mk, d));
    const transcap::View v{{sm.data(), d.n_samples}, {mk.data(), d.n_markers}};
    const Edges e = find_edges(v, kT0 - 1000);
    CHECK_COND(e.accept && e.psrdy);
    const TransitionOut o = analyze_transition(v, {e, 5000, 9000});
    CHECK_EQ(o.band.us, 66000u);
    CHECK_EQ(o.start.us, 35000u);
}

}  // namespace

// P65 on a 5 -> 21 V PPS slam (UGREEN 65W APDO 6, 2026-12-11): VBUS rises 160 mV/ms from 15 ms after the Request and is in the band
// at 109 ms; PS_RDY at 109.8 ms. A 30 ms hole in the samples before PS_RDY (79 -> 110 ms) left a sample 5.8 V short of the level:
// the K2's own gap, not an early PS_RDY. The judged sample is the first at or after PS_RDY (VBUS only rises on a move up), 0.8 V
// short: a pass. PS_RDY at 59.8 ms is still 8.8 V short at the sample after it: a fail, after the same hole or none.
constexpr int slam_mv(int ms) { return ms < 15 ? 5000 : ms < 115 ? 5000 + (ms - 15) * 160 : 21000; }
ProgMeas slam_rdy(int psrdy_ms, bool hole) {
    Trace t;
    t.fill(-50, hole ? psrdy_ms - 31 : 700, slam_mv);
    if (hole) t.fill(psrdy_ms, 700, slam_mv);
    const StepOut o = analyze_step(t.view(), {kT0 + 5000, 5000, 21000, 275000, kT0 + std::uint32_t(psrdy_ms * 1000 - 200), true});
    CHECK_COND(o.valid && o.psrdy_known);
    return measure_prog({6, false, kSlam, 5000, 21000}, o);
}
void rdy_early_sample_gap() {
    const ProgMeas gap = slam_rdy(110, true);
    CHECK_COND(gap.rdy_known);
    CHECK_EQ(gap.rdy.value, 21000 - slam_mv(110));           // 800 mV short, not 5760
    CHECK_EQ(gap.rdy.hi, 1050);
    CHECK_COND(passes(Kind::Max, gap.rdy));
    for (const bool hole : {false, true}) {
        const ProgMeas early = slam_rdy(60, hole);
        CHECK_EQ(early.rdy.value, 21000 - slam_mv(60));       // 8800 mV short
        CHECK_COND(!passes(Kind::Max, early.rdy));
    }
    // F30 / F40 read the same sample: a 20 -> 5 V fall at 10 mV/ms, at 5 V from 1540 ms, PS_RDY at 1599.8 ms with the samples missing
    // from 1300 ms. The last one before (7410 mV) is over vSrcNew (5.25 V); the first after (5000 mV) is in: PS_RDY was not early.
    Trace f;
    const auto fall = [](int ms) { return ms < 40 ? 20000 : std::max(5000, 20000 - (ms - 40) * 10); };
    f.fill(-50, 1299, fall);
    f.fill(1600, 1800, fall);
    Edges e = edges(10, 1600);
    e.psrdy_us -= 200;   // 1599.8 ms: between the two samples
    const TransitionOut o = analyze_transition(f.view(), {e, 20000, 5000});
    CHECK_COND(o.psrdy_known);
    CHECK_EQ(o.vbus_at_psrdy_mv, 5000);
    // No sample at or after PS_RDY: unknown, never the stale one.
    Trace n;
    n.fill(-50, 1299, fall);
    CHECK_COND(!analyze_transition(n.view(), {edges(10, 1600), 20000, 5000}).psrdy_known);
}

int main() {
    clean_up_step();
    slow_fall_with_early_ps_rdy();
    overshoot();
    gap_is_the_uncertainty();
    no_ps_rdy();
    edges_from_markers();
    pps_step();
    pps_step_recorded();
    settle_under_meter_noise();
    slam_up_with_overshoot();
    slow_slam_down();
    step_spread();
    hold_track();
    reset_track();
    stream_round_trip();
    rdy_early_sample_gap();
    return test_report("test_pdspec_analyze");
}
