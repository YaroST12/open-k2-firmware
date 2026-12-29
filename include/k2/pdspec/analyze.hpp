// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, the timing analysis: pure functions over a transition capture (any Recorder-shaped trace: the live
// k2::transcap::Recorder on the K2, a decoded transcap::View on the host) and a small tracker for the Hard Reset / detach path, fed live.
// They measure; judging against the spec limits is result.hpp's. Host-tested in tests/test_pdspec_analyze.cpp.
//
// Every time is relative to a K2 edge (the Request's TX start, the Accept's or PS_RDY's RX edge) and carries the spacing of the two
// samples that bracket it (Timed::gap_us): the event happened somewhere in (us - gap_us, us]. A limit counts as missed only when the
// whole bracket is past it (result.hpp), so a long screen paint between two samples never fails a charger.
#pragma once

#include <cstdint>
#include <cstdlib>

#include "k2/pd/pd_spec_timing.hpp"
#include "k2/pd/transcap_calc.hpp"

namespace k2::pdspec {

// The PD edges of one transition (absolute us on the capture's clock). From the capture's own markers (find_edges) or from the
// sink's edge stamps, whichever the caller trusts.
struct Edges {
    std::uint32_t req_us = 0, accept_us = 0, psrdy_us = 0;
    bool accept = false, psrdy = false, rejected = false, wait = false;
};

// An event time relative to a reference, and the spacing of the samples that bracket it.
struct Timed {
    std::uint32_t us = 0;
    std::uint32_t gap_us = 0;
    bool seen = false;
};

struct TransitionIn {
    Edges e;
    std::int32_t from_mv = 0, to_mv = 0;   // the nominal levels (fixed PDO voltages, or the PPS set points)
};

struct TransitionOut {
    Timed start;                           // Accept -> VBUS has left the old level by a tenth of the step (at least kDepartMinMv)
    Timed band;                            // Accept -> the first sample from which VBUS stays inside vSrcNew of the new level
    bool psrdy_known = false;
    // The first sample at or after the PS_RDY edge: VBUS only moves towards the new level, so that sample is the bracket's favourable
    // end and a gap before PS_RDY never fails a source (the last sample before it could be from tens of ms earlier). None: unknown.
    std::int32_t vbus_at_psrdy_mv = 0;
    std::int32_t peak_mv = 0;              // after the Accept: the highest VBUS of an up-step, the lowest of a down-step
    std::int32_t final_mv = 0;             // mean of the window's last kTailUs, only when that tail is inside the band
    bool final_valid = false;
    std::uint32_t last_us = 0;             // the window's last sample, relative to the Accept
    std::int32_t last_mv = 0;
    std::uint32_t max_gap_us = 0;          // the largest sample spacing after the Accept
};

struct StepIn {
    std::uint32_t accept_us = 0;           // the Accept's RX edge on the capture's clock
    std::int32_t from_mv = 0, to_mv = 0;   // the previous and the requested set point (PPS or AVS)
    std::uint32_t steady_us = 0;           // after the Accept: the level must hold from then (the step's transition limit); 0 = not asked
    std::uint32_t psrdy_us = 0;            // the PS_RDY's RX edge on the capture's clock, when psrdy
    bool psrdy = false;
};

struct StepOut {
    bool valid = false;
    std::int32_t final_mv = 0;             // mean of the window's last kTailUs
    Timed settle;                          // Accept -> the first sample from which VBUS stays within kSettleTolMv of final_mv (mean of kSettleLongN)
    bool settled = false;
    // On the raw samples (as analyze_transition): a mean would lag the entry by up to three samples, which the bracket does not cover,
    // and shrink a short excursion; the monitor's +-13 mV scatter is nothing against a +-5 % band.
    Timed band;                            // Accept -> the first sample from which VBUS stays inside +-5 % of to_mv (vPpsNew / vAvsNew)
    std::uint32_t out_us = 0;              // after VBUS first entered that band: the longest stretch outside it (to the window's end
                                           // when it never came back)
    std::int32_t peak_mv = 0;              // after the Accept: the highest sample of an up-step, the lowest of a down-step
    // From steady_us after the Accept, and from the ramp's end, to the window's end: max - min of the mean of kSettleMeanN samples (the
    // stable check). The ramp has ended at the mean's first arrival within kSettleTolMv of final_mv or of the request, its first turn
    // back against the step by more than kTurnMv, or a flat stretch near the request: a ramp still on its way is the band check's
    // finding (a slow fall), not a spread, while a level that toggles once in the window (low then high, or high then low, from either
    // phase) still shows its edge.
    std::int32_t spread_mv = 0;
    bool spread_known = false;
    bool psrdy_known = false;
    std::int32_t vbus_at_psrdy_mv = 0;     // the first sample at or after the PS_RDY edge (as analyze_transition's)
};

inline constexpr std::int32_t kDepartMinMv = 100;
inline constexpr std::uint32_t kPreUs = 20000;       // the old level: mean of the 20 ms before the Accept
inline constexpr std::uint32_t kTailUs = 50000;      // the final level: mean of the window's last 50 ms
inline constexpr std::int32_t kSettleTolMv = 10;     // a PPS step has settled within half a 20 mV step of its final level ...
// ... judged on the mean of the last kSettleMeanN samples after the Accept: single INA226 samples at 1 kHz scatter by sd ~3.5 mV and up
// to +-13 mV, so a raw sample against +-10 mV timed the last noise spike of the window, not the source (Anker IQ4, 2026-11-14:
// 250-270 ms for a level that arrived 5 ms after the Accept). The mean of four cuts the scatter by half and lags by ~2 samples.
inline constexpr std::size_t kSettleMeanN = 4;
// The settle time itself is judged on a longer mean, kSettleLongN samples, stamped where the short one would have crossed (a mean of n
// lags a step by n / 2). One mean outside the tolerance anywhere in the 300 ms capture restarts the settle, and at a noise of 6.5 mV sd (the
// meter's and the source's ripple together) the short mean does that in a third of the steps: a settled output read late or never (INA237
// with single conversions, since 5005ee5c; its 16 averages had hidden it). The long mean's sd is a quarter of a sample's.
inline constexpr std::size_t kSettleLongN = 16;
// A turn back against the step (the stable check's ramp end): 20 mV of the mean of four, about 7 sd of the monitor's scatter on it,
// so noise on a level still waiting to move does not count as one.
inline constexpr std::int32_t kTurnMv = 20;
// ... or a flat stretch near the request: the mean within kSettleTolMv for kFlatN samples (slower than 0.5 mV/ms), at most kNearMv
// from the request (a toggle's high phase, +100 mV, sits there; a ramp that slow so far off is no level yet).
inline constexpr std::uint32_t kFlatN = 20;
inline constexpr std::int32_t kNearMv = 150;

constexpr std::int32_t band_lo(std::int32_t mv) { return mv - mv * std::int32_t(pd::spec::kVSrcNewPermille) / 1000; }
constexpr std::int32_t band_hi(std::int32_t mv) { return mv + mv * std::int32_t(pd::spec::kVSrcNewPermille) / 1000; }
constexpr bool in_band(std::int32_t v, std::int32_t mv) { return v >= band_lo(mv) && v <= band_hi(mv); }

namespace detail {
constexpr bool after(std::uint32_t t, std::uint32_t ref) { return std::int32_t(t - ref) >= 0; }
}  // namespace detail

// The first Request at or after `from_us`, then the first Accept / Reject / Wait after it and the first PS_RDY after that Accept.
template <class Rec>
Edges find_edges(const Rec& r, std::uint32_t from_us) {
    Edges e;
    bool req = false;
    for (std::size_t i = 0; i < r.marker_count(); ++i) {
        const transcap::Marker m = r.marker(i);
        const auto code = transcap::Mark(m.code);
        if (!req) {
            if (code == transcap::Mark::TxRequest && detail::after(m.t_us, from_us)) { req = true; e.req_us = m.t_us; }
            continue;
        }
        if (!e.accept && !e.rejected && !e.wait) {
            if (code == transcap::Mark::Accept) { e.accept = true; e.accept_us = m.t_us; }
            else if (code == transcap::Mark::Reject) e.rejected = true;
            else if (code == transcap::Mark::Wait) e.wait = true;
            continue;
        }
        if (e.accept && !e.psrdy && code == transcap::Mark::PsRdy) { e.psrdy = true; e.psrdy_us = m.t_us; }
    }
    return e;
}

template <class Rec>
TransitionOut analyze_transition(const Rec& r, const TransitionIn& in) {
    TransitionOut o;
    const std::size_t n = r.sample_count();
    if (n == 0 || !in.e.accept) return o;
    const std::uint32_t acc = in.e.accept_us;
    const bool up = in.to_mv >= in.from_mv;
    // The old level as measured just before the Accept (the nominal one when the window starts later).
    std::uint32_t pre_sum = 0;   // 32 bits: the ring holds transcap::kSamples (1920) samples of at most 65535 mV
    std::uint32_t pre_n = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const transcap::Sample s = r.sample(i);
        if (!detail::after(s.t_us, acc - kPreUs)) continue;
        if (detail::after(s.t_us, acc)) break;
        pre_sum += s.vbus_mv;
        ++pre_n;
    }
    const std::int32_t pre = pre_n ? std::int32_t(pre_sum / pre_n) : in.from_mv;
    const std::int32_t step = std::abs(in.to_mv - in.from_mv);
    const std::int32_t depart = step / 10 > kDepartMinMv ? step / 10 : kDepartMinMv;
    // Band entry: the sample after the last out-of-band one (scanning forwards keeps it one pass, no second buffer).
    std::size_t first_after = n;      // index of the first sample after the Accept
    std::size_t entry = n;            // candidate band entry (n = none yet)
    std::uint32_t prev_t = 0;
    bool have_prev = false;
    std::int32_t peak = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const transcap::Sample s = r.sample(i);
        const std::uint32_t gap = have_prev ? s.t_us - prev_t : 0;
        prev_t = s.t_us;
        have_prev = true;
        if (in.e.psrdy && !o.psrdy_known && detail::after(s.t_us, in.e.psrdy_us)) { o.vbus_at_psrdy_mv = s.vbus_mv; o.psrdy_known = true; }
        if (!detail::after(s.t_us, acc)) continue;
        if (first_after == n) { first_after = i; peak = s.vbus_mv; }
        if (gap > o.max_gap_us) o.max_gap_us = gap;
        const std::int32_t v = s.vbus_mv;
        if (up ? v > peak : v < peak) peak = v;
        if (!o.start.seen && std::abs(v - pre) > depart) {
            o.start = {s.t_us - acc, gap, true};
        }
        if (in_band(v, in.to_mv)) {
            if (entry == n) { entry = i; o.band = {s.t_us - acc, gap, true}; }
        } else {
            entry = n;
            o.band = {};
        }
        o.last_us = s.t_us - acc;
        o.last_mv = v;
    }
    o.peak_mv = peak;
    // The final level: the mean of the tail, only when the whole tail is in the band (a level still moving has no final value).
    if (first_after < n && o.band.seen) {
        const std::uint32_t t_end = r.sample(n - 1).t_us;
        std::uint32_t sum = 0;   // as pre_sum: 1920 x 65535 mV fits
        std::uint32_t cnt = 0;
        bool ok = true;
        for (std::size_t i = first_after; i < n; ++i) {
            const transcap::Sample s = r.sample(i);
            if (!detail::after(s.t_us, t_end - kTailUs)) continue;
            if (!in_band(s.vbus_mv, in.to_mv)) ok = false;
            sum += s.vbus_mv;
            ++cnt;
        }
        if (ok && cnt) { o.final_mv = std::int32_t(sum / cnt); o.final_valid = true; }
    }
    return o;
}

// A programmable step (PPS or AVS): the level the source settled on, when VBUS entered the new band and stayed, how long it left the
// band again after entering it, and its peak, all after the Accept.
template <class Rec>
StepOut analyze_step(const Rec& r, StepIn in) {
    const std::uint32_t accept_us = in.accept_us;
    const bool up = in.to_mv >= in.from_mv;
    StepOut o;
    const std::size_t n = r.sample_count();
    if (n == 0) return o;
    const std::uint32_t t_end = r.sample(n - 1).t_us;
    if (!detail::after(t_end, accept_us + kTailUs)) return o;   // no tail after the Accept to judge a level by
    std::uint32_t sum = 0;   // 1920 samples x 65535 mV fits in 32 bits
    std::uint32_t cnt = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const transcap::Sample s = r.sample(i);
        if (detail::after(s.t_us, t_end - kTailUs) && detail::after(s.t_us, accept_us)) { sum += s.vbus_mv; ++cnt; }
    }
    if (cnt == 0) return o;
    o.valid = true;
    o.final_mv = std::int32_t(sum / cnt);
    bool have = false, have_prev = false;
    std::int32_t long_sum = 0;             // the last kSettleLongN samples after the Accept (fewer at its start)
    bool in_now = false, entered = false;  // the mean inside the band at the latest sample; it has been inside once
    std::uint32_t out_from = 0;            // the first sample of the current stretch outside the band (after the first entry)
    bool peak_set = false;
    std::uint32_t prev_t = 0;
    std::int32_t win[kSettleMeanN] = {};   // the last kSettleMeanN samples after the Accept (fewer at its start)
    std::size_t wn = 0;
    std::int32_t wsum = 0;
    std::int32_t lo = 0, hi = 0;           // the mean's extremes over the steady part
    bool arrived = false;                  // the ramp has ended (see spread_mv)
    std::int32_t ext = 0;                  // the mean's furthest point along the step so far (lowest on a step down)
    bool ext_set = false;
    std::int32_t flat_at = 0;              // the mean where the current flat stretch began, and its length in samples
    std::uint32_t flat_n = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const transcap::Sample s = r.sample(i);
        const std::uint32_t gap = have_prev ? s.t_us - prev_t : 0;
        prev_t = s.t_us;
        have_prev = true;
        if (in.psrdy && !o.psrdy_known && detail::after(s.t_us, in.psrdy_us)) { o.vbus_at_psrdy_mv = s.vbus_mv; o.psrdy_known = true; }
        if (!detail::after(s.t_us, accept_us)) continue;
        std::int32_t& slot = win[wn % kSettleMeanN];
        if (wn >= kSettleMeanN) wsum -= slot;
        slot = s.vbus_mv;
        wsum += slot;
        ++wn;
        const std::int32_t mean = wsum / std::int32_t(wn < kSettleMeanN ? wn : kSettleMeanN);
        if (wn >= kSettleMeanN) {
            if (!ext_set) flat_at = mean;
            if (!ext_set || (up ? mean > ext : mean < ext)) { ext = mean; ext_set = true; }
            if (std::abs(mean - flat_at) <= kSettleTolMv) ++flat_n;
            else { flat_at = mean; flat_n = 0; }
            if (std::abs(mean - o.final_mv) <= kSettleTolMv || std::abs(mean - in.to_mv) <= kSettleTolMv || (up ? ext - mean : mean - ext) > kTurnMv ||
                (flat_n >= kFlatN && std::abs(mean - in.to_mv) <= kNearMv))
                arrived = true;
        }
        if (in.steady_us && arrived && detail::after(s.t_us - (kSettleMeanN - 1) * 1000, accept_us + in.steady_us)) {
            if (!o.spread_known || mean < lo) lo = mean;
            if (!o.spread_known || mean > hi) hi = mean;
            o.spread_known = true;
        }
        long_sum += s.vbus_mv;
        if (wn > kSettleLongN) long_sum -= r.sample(i - kSettleLongN).vbus_mv;
        const std::size_t ln = wn < kSettleLongN ? wn : kSettleLongN;
        if (std::abs(long_sum / std::int32_t(ln) - o.final_mv) <= kSettleTolMv) {
            const std::size_t lag = ln > kSettleMeanN ? (ln - kSettleMeanN) / 2 : 0;
            if (!have) { o.settle = {r.sample(i - lag).t_us - accept_us, gap, true}; have = true; }
        } else {
            have = false;
            o.settle = {};
        }
        const std::int32_t v = s.vbus_mv;
        if (!peak_set || (up ? v > o.peak_mv : v < o.peak_mv)) { o.peak_mv = v; peak_set = true; }
        if (in_band(v, in.to_mv)) {
            if (!in_now) {
                o.band = {s.t_us - accept_us, gap, true};
                if (entered && s.t_us - out_from > o.out_us) o.out_us = s.t_us - out_from;
            }
            in_now = entered = true;
        } else {
            if (in_now) out_from = s.t_us;
            in_now = false;
            o.band = {};
        }
    }
    o.settled = have;
    if (entered && !in_now && t_end - out_from > o.out_us) o.out_us = t_end - out_from;
    o.spread_mv = hi - lo;
    return o;
}

// The hold: the engine's longer look at a level that looked unsteady in its step window, fed live at poll pace. The spread of the mean
// of kSettleMeanN readings, as analyze_step's (one reading per poll; a repeated reading only lengthens the mean in time).
class HoldTrack {
public:
    void start() { *this = HoldTrack{}; }
    void feed(std::int32_t mv) {
        std::int32_t& slot = win_[n_ % kSettleMeanN];
        if (n_ >= kSettleMeanN) sum_ -= slot;
        slot = mv;
        sum_ += mv;
        if (++n_ < kSettleMeanN) return;
        const std::int32_t m = sum_ / std::int32_t(kSettleMeanN);
        if (n_ == kSettleMeanN || m < lo_) lo_ = m;
        if (n_ == kSettleMeanN || m > hi_) hi_ = m;
    }
    bool known() const { return n_ >= kSettleMeanN; }
    std::int32_t spread() const { return known() ? hi_ - lo_ : 0; }

private:
    std::int32_t win_[kSettleMeanN] = {};
    std::int32_t sum_ = 0, lo_ = 0, hi_ = 0;
    std::uint32_t n_ = 0;
};

// The Hard Reset / detach path at poll resolution (a few ms): VBUS under vSafe0V, back above it, at vSafe5V, the first capabilities.
struct ResetTimes {
    bool off_seen = false, up_seen = false, on_seen = false, caps_seen = false;
    std::uint32_t off_ms = 0;       // start -> VBUS under vSafe0V
    std::uint32_t dark_ms = 0;      // under vSafe0V -> back above it (the source's tSrcRecover)
    std::uint32_t turn_on_ms = 0;   // back above vSafe0V -> at vSafe5V (tSrcTurnOn)
    std::uint32_t caps_ms = 0;      // at vSafe5V -> the first Source_Capabilities (tFirstSourceCap)
    std::uint32_t gap_ms = 0;       // the largest spacing of the samples fed
    std::int32_t min_mv = 0;        // the lowest VBUS seen
};

class ResetTrack {
public:
    [[gnu::noinline]] void start(std::uint32_t now_ms) { t0_ = last_ = now_ms; t_ = {}; t_.min_mv = 0x7FFFFFFF; up_at_ = on_at_ = off_at_ = 0; }
    void feed(std::uint32_t now_ms, std::int32_t vbus_mv, bool caps_in) {
        const std::uint32_t gap = now_ms - last_;
        last_ = now_ms;
        if (gap > t_.gap_ms) t_.gap_ms = gap;
        if (vbus_mv < t_.min_mv) t_.min_mv = vbus_mv;
        if (!t_.off_seen) {
            if (vbus_mv < pd::spec::kVSafe0VMaxMv) { t_.off_seen = true; t_.off_ms = now_ms - t0_; off_at_ = now_ms; }
            return;
        }
        if (!t_.up_seen) {
            if (vbus_mv > pd::spec::kVSafe0VMaxMv) { t_.up_seen = true; t_.dark_ms = now_ms - off_at_; up_at_ = now_ms; }
            else return;
        }
        if (!t_.on_seen) {
            if (vbus_mv >= pd::spec::kVSafe5VMinMv) { t_.on_seen = true; t_.turn_on_ms = now_ms - up_at_; on_at_ = now_ms; }
            else return;
        }
        if (!t_.caps_seen && caps_in) { t_.caps_seen = true; t_.caps_ms = now_ms - on_at_; }
    }
    const ResetTimes& times() const { return t_; }
    std::uint32_t since_start(std::uint32_t now_ms) const { return now_ms - t0_; }

private:
    ResetTimes t_{};
    std::uint32_t t0_ = 0, last_ = 0, off_at_ = 0, up_at_ = 0, on_at_ = 0;
};

}  // namespace k2::pdspec
