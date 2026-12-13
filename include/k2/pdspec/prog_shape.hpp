// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, the shape of a programmable pass: what the levels one pass already measured say once taken together. Pure, running
// sums only (no arrays of levels), fed one judged level at a time by the engine (Engine::judge_level) and read at the pass's end:
//   GainFit    a least-squares line of the output on the request: gain error and offset (*_gain, P15 / A15 / E15);
//   StepStats  the fine steps' moves: the effective resolution and the longest flat run before a jump (*_step, P35, reported);
//   RangeTrack the effective range of an upward pass, a plateau told from a fold (*_range, P45).
// The limits are the K2's own (no specification figure, docs/features/PD_SPEC_CHECK.md "Limits": inferred), judged like *_track and *_stable:
// the findings they are for (a units bug, a coarse DAC, a top that never comes) are far larger than the meter's noise.
// Host-tested in tests/test_pdspec_shape.cpp.
#pragma once

#include <array>
#include <cstdint>

#include "k2/core/math_opt.hpp"
#include "k2/pd/pd_spec_timing.hpp"

namespace k2::pdspec {

// ---- gain ---------------------------------------------------------------------------------------------------------------------------
// Gain error in hundredths of a percent (Unit::Pct) and the line's offset at 0 V: a pass fails beyond +-2 % or +-150 mV (inferred: an
// INA226 gain error is ~0.1 %, the meter's slow drift over a window ~20 mV, a real source's calibration well inside 1 %).
inline constexpr std::int32_t kGainLimitE4 = 200;
inline constexpr std::int32_t kGainOffsetMv = 150;
// A fit needs this many steady levels over this span of requests (a slam pass has two: no line).
inline constexpr std::uint32_t kGainMinLevels = 4;
inline constexpr std::int32_t kGainMinSpanMv = 1000;
// An AVS line near 0.80 or 1.25 is 20 mV and 25 mV units mixed up (PPS asks in 20 mV, AVS in 25 mV): a units bug, named in the note.
inline constexpr std::int32_t kUnitsLowE4 = -2000, kUnitsHighE4 = 2500, kUnitsNearE4 = 300;
constexpr bool units_bug(std::int32_t gain_e4) {
    const auto near = [](std::int32_t a, std::int32_t b) { return a - b <= kUnitsNearE4 && b - a <= kUnitsNearE4; };
    return near(gain_e4, kUnitsLowE4) || near(gain_e4, kUnitsHighE4);
}
// The offset as the cell's b carries it: 10 mV, signed, saturating at +-1.27 V.
constexpr std::uint8_t offset_byte(std::int32_t mv) {
    const std::int32_t q = (mv >= 0 ? mv + 5 : mv - 5) / 10;
    return static_cast<std::uint8_t>(static_cast<std::int8_t>(q > 127 ? 127 : q < -127 ? -127 : q));
}
constexpr std::int32_t offset_of_byte(std::uint8_t b) { return std::int32_t(static_cast<std::int8_t>(b)) * 10; }
// The offset fails as the cell carries it (so a reader of b judges it alike).
constexpr bool offset_bad(std::uint8_t b) { const std::int32_t mv = offset_of_byte(b); return mv > kGainOffsetMv || mv < -kGainOffsetMv; }

// The fit is of the residual r = settled - request on u = request - the window's minimum (10 mV), so its slope is the gain error itself
// and the sums stay small: u <= 4300, r within a few volts. Over a whole 20 mV sweep (about 1800 levels) suu reaches ~3e10 and the
// numerator ~1e14: 64-bit sums, then both terms shifted down together until the divisor fits 31 bits (math::div_i64_to_i32, no 64-bit
// division helper).
class GainFit {
public:
    constexpr void start(std::int32_t lo_mv) { *this = GainFit{}; lo_ = lo_mv; }
    constexpr void add(std::int32_t req_mv, std::int32_t settled_mv) {
        const std::int32_t u = (req_mv - lo_) / 10, r = settled_mv - req_mv;
        if (n_ == 0 || u < umin_) umin_ = u;
        if (n_ == 0 || u > umax_) umax_ = u;
        ++n_;
        su_ += u;
        sr_ += r;
        suu_ += std::int64_t(u) * u;
        sur_ += std::int64_t(u) * r;
    }
    constexpr std::uint32_t levels() const { return n_; }
    constexpr bool ready() const { return n_ >= kGainMinLevels && (umax_ - umin_) * 10 >= kGainMinSpanMv; }
    // The slope of r on u in hundredths of a percent: (n sur - su sr) / (n suu - su^2) mV per 10 mV, times 1000.
    constexpr std::int32_t gain_e4() const {
        std::int64_t num = std::int64_t(n_) * sur_ - std::int64_t(su_) * sr_;
        std::int64_t den = std::int64_t(n_) * suu_ - std::int64_t(su_) * su_;
        if (den <= 0) return 0;
        while (den > 0x3FFFFFFF) { den >>= 1; num /= 2; }
        const std::int64_t q = std::int64_t(math::div_i64_to_i32(num * 1000, std::int32_t(den)));
        return std::int32_t(q > 30000 ? 30000 : q < -30000 ? -30000 : q);
    }
    // The line's offset at 0 V (mV): the mean residual less the gain error times the mean request.
    constexpr std::int32_t offset_mv() const {
        if (n_ == 0) return 0;
        const std::int64_t sx = std::int64_t(n_) * lo_ + std::int64_t(su_) * 10;   // the requests' sum, mV (to 10 mV)
        const std::int64_t num = std::int64_t(sr_) * 10000 - std::int64_t(gain_e4()) * sx;
        return math::div_i64_to_i32(num, std::int32_t(n_) * 10000);
    }

private:
    std::int32_t lo_ = 0;
    std::uint32_t n_ = 0;
    std::int32_t su_ = 0, sr_ = 0, umin_ = 0, umax_ = 0;
    std::int64_t suu_ = 0, sur_ = 0;
};

// A range cell's a: the APDO (bits 0-3), the pass's class (bits 4-5), the window cut at the K2's monitor ceiling (bit 6), a fold (bit 7).
inline constexpr std::uint8_t kRangeK2Max = 0x40, kRangeFold = 0x80;

// ---- step ---------------------------------------------------------------------------------------------------------------------------
// A pass step's move (the settled level's change in the step's direction) against its request, by step class: the fine PPS 20 mV
// steps -8..40 mV (the programming DNL is +-1 LSB, 8 mV the wrong way is monitor noise and the monotonic check's finding), the fine AVS
// 100 mV steps 50..150 mV; the coarser classes the request +-50 mV (PPS 100 / 500 mV: about 10x the meter noise, a 2 % gain error on
// 500 mV is 10 mV) or +-100 mV (AVS 500 / 1000 mV: coarser regulation). Inferred. A step cut at the window's end takes its own size.
struct StepLimits { std::int32_t lo, hi; };
inline constexpr std::int32_t kStepWrongMv = 8, kStepPpsMv = 50, kStepAvsMv = 100;
constexpr StepLimits step_limits(bool avs, std::uint8_t cls, std::int32_t step_mv) {
    if (cls > 0) return avs ? StepLimits{step_mv - kStepAvsMv, step_mv + kStepAvsMv} : StepLimits{step_mv - kStepPpsMv, step_mv + kStepPpsMv};
    return avs ? StepLimits{step_mv / 2, step_mv * 3 / 2} : StepLimits{-kStepWrongMv, step_mv * 2};
}

// The level a pass step is judged from. Normally the previous level. An unsteady level (it failed *_stable) has no one value, so the
// step after it is judged from the last steady level of the pass, against the request between the two: UGREEN 65W, 8.1 -> 8.0 V
// toggles, 7.9 V lands +100 mV high, and the high landing fails as 8.1 -> 7.9 V (asked 200 mV, moved 110 mV) instead of making the
// correct 7.8 V look like a 200 mV move. The bridge holds only while every level since the base followed on the last request in one
// direction (no turn of the pass, no unmeasured jump, no move that ended with no level); else the level is a fresh start, not judged
// (as a pass's first landing). The step after a failed one is not judged (its base was off), past unsteady levels too.
class StepBase {
public:
    struct Step { bool judged; std::int32_t move_mv, req_mv; };   // the move in the step's direction from the base, the request between
    constexpr void start() { *this = StepBase{}; }
    // An unsteady level: requested from_mv -> req_mv.
    constexpr void unsteady(std::int32_t from_mv, std::int32_t req_mv) {
        if (follows(from_mv, req_mv)) {
            dir_ = dir(from_mv, req_mv);
            bridged_ = true;
        } else {
            have_ = false;
        }
        last_req_ = req_mv;
    }
    // A steady level: requested from_mv -> req_mv, settled at final_mv. It becomes the base.
    constexpr Step steady(std::int32_t from_mv, std::int32_t req_mv, std::int32_t final_mv) {
        Step s{false, 0, 0};
        if (!follows(from_mv, req_mv)) skip_ = false;
        else if (skip_) skip_ = false;
        else s = {true, req_mv > base_req_ ? final_mv - base_mv_ : base_mv_ - final_mv, req_mv > base_req_ ? req_mv - base_req_ : base_req_ - req_mv};
        have_ = true;
        bridged_ = false;
        base_req_ = last_req_ = req_mv;
        base_mv_ = final_mv;
        return s;
    }
    constexpr void failed() { skip_ = true; }   // the step just judged failed: the next one is not judged

private:
    static constexpr std::int8_t dir(std::int32_t from_mv, std::int32_t req_mv) { return req_mv > from_mv ? 1 : -1; }
    constexpr bool follows(std::int32_t from_mv, std::int32_t req_mv) const {
        return have_ && from_mv == last_req_ && (!bridged_ || dir(from_mv, req_mv) == dir_);
    }
    std::int32_t base_req_ = 0, base_mv_ = 0, last_req_ = 0;
    std::int8_t dir_ = 0;
    bool have_ = false, bridged_ = false, skip_ = false;
};

// The effective resolution is the median of the non-zero moves (at least half a step), streamed into 16 bins a quarter step wide over
// 0..4 steps (the last one open): a fine DAC or a coarse one moves by a few fixed sizes, so the median is exact to the bin (5 mV PPS,
// 25 mV AVS) for 32 bytes, whatever the pass's length. A flat move is under half a step; a jump is a move over the step's upper limit.
// The longest run of flat moves that a jump ended is the coarse DAC's signature (two flat 20 mV steps, then 60 mV).
class StepStats {
public:
    static constexpr std::size_t kBins = 16;
    constexpr void start(std::int32_t step_mv, bool avs) { *this = StepStats{}; step_ = step_mv; avs_ = avs; }
    // One compared move (move_mv in the step's direction, up = the step's direction). A run of flat moves ends at a turn of the pass.
    constexpr void add(std::int32_t move_mv, std::int32_t req_step_mv, bool up) {
        const std::int32_t w = step_ / 4;
        if (w <= 0) return;
        if (up != up_) { flat_ = 0; up_ = up; }
        if (move_mv * 2 < step_) {   // flat (or the wrong way: the monotonic check's)
            if (flat_ < 0xFFFF) ++flat_;
            return;
        }
        std::int32_t i = move_mv / w;
        if (i >= std::int32_t(kBins)) i = kBins - 1;
        if (bins_[std::size_t(i)] < 0xFFFF) ++bins_[std::size_t(i)];
        if (moves_ < 0xFFFF) ++moves_;
        if (flat_ && move_mv > step_limits(avs_, 0, req_step_mv).hi && flat_ > run_) { run_ = flat_; jump_ = move_mv; }
        flat_ = 0;
    }
    // The median non-zero move (mV, the middle of its bin), 0 when no step moved.
    constexpr std::int32_t resolution_mv() const {
        std::uint32_t seen = 0;
        for (std::size_t i = 0; i < kBins; ++i) {
            seen += bins_[i];
            if (moves_ && seen * 2 >= moves_) return std::int32_t(i) * (step_ / 4) + step_ / 8;
        }
        return 0;
    }
    // A level reached without a compared move (a pass's start, a jump between the 20 mV windows): a flat run does not span it.
    constexpr void gap() { flat_ = 0; }
    constexpr std::uint16_t flat_run() const { return run_; }   // the longest run of flat moves a jump ended
    constexpr std::int32_t jump_mv() const { return jump_; }   // ... and that jump
    constexpr std::uint16_t moves() const { return moves_; }

private:
    std::array<std::uint16_t, kBins> bins_{};
    std::int32_t step_ = 0, jump_ = 0;
    std::uint16_t moves_ = 0, flat_ = 0, run_ = 0;
    bool avs_ = false, up_ = true;
};

// ---- range --------------------------------------------------------------------------------------------------------------------------
// The effective range of an upward pass: from the first level the output followed to the last one. A level followed when the output
// rose by at least a quarter of the request's rise, or stands within a quarter of that rise of its request (a level after a high
// landing: UGREEN 65W, up across 10.03 V lands +90 mV, the next request lands on itself). Each steady level is compared with the last
// steady one of the pass (the requests bridged in between count in full, the move's own step gets the quarter): an unsteady level (it failed *_stable: the UGREEN's 10.5 V steps to +100 mV
// ~35 ms in, past the steady point) or one with no level in between is bridged, never the end of the range. After the last followed
// level, two or more that did not follow are a plateau; a fall of more than pd::kTrackFoldMv is a fold (the track check fails it
// already: here it only names why the top is short). The pass fails when its effective top is more than one step (the pass's class step)
// below the advertised maximum. Inferred.
inline constexpr std::int32_t kFollowDiv = 4;    // a move followed when it rose by at least 1 / kFollowDiv of the request
inline constexpr std::int32_t kFoldMv = 50;      // pd::kTrackFoldMv (static_assert in engine.cpp)
class RangeTrack {
public:
    constexpr void start(std::int32_t lo_mv) { *this = RangeTrack{}; lo_ = lo_mv; }
    // One steady level of an upward move: requested from_mv -> to_mv, settled at final_mv. Compared with the pass's last steady level fed
    // here; the pass's first one with the level before it (prev_mv, when prev_known: the window's start), else it only becomes the base.
    constexpr void level(std::int32_t from_mv, std::int32_t to_mv, std::int32_t final_mv, bool prev_known, std::int32_t prev_mv) {
        const bool had = have_ || prev_known;
        const std::int32_t base_req = have_ ? base_req_ : from_mv, base_mv = have_ ? base_mv_ : prev_mv;
        have_ = true;
        base_req_ = to_mv;
        base_mv_ = final_mv;
        if (had) add(base_req, from_mv, to_mv, final_mv - base_mv, final_mv);
    }
    constexpr bool seen() const { return seen_; }
    constexpr std::int32_t eff_lo() const { return eff_lo_; }
    constexpr std::int32_t eff_hi() const { return eff_hi_; }
    constexpr bool fold() const { return fold_; }                    // the output fell after its last followed level
    constexpr bool plateau() const { return !fold_ && after_ >= 2; }  // ... or stayed put for two moves or more

private:
    // One upward move (from_mv -> to_mv requested) whose settled level (final_mv) rose by move_mv from the base (requested base_req). The
    // requests bridged since the base (base_req -> from_mv) count in full: only the move's own rise gets the quarter, so a plateau right
    // behind an unsteady level still reads as one.
    constexpr void add(std::int32_t base_req, std::int32_t from_mv, std::int32_t to_mv, std::int32_t move_mv, std::int32_t final_mv) {
        if (to_mv <= from_mv) return;
        const std::int32_t rise = to_mv - from_mv, bridged = from_mv > base_req ? from_mv - base_req : 0;
        const std::int32_t off = to_mv > final_mv ? to_mv - final_mv : final_mv - to_mv;
        const bool rose = (move_mv - bridged) * kFollowDiv >= rise;
        if (rose || off * kFollowDiv <= rise) {
            // A pass that followed from its first compared move starts at the window's bottom; after a floor, where it rose from (or the
            // level it reached, when it did not rise: the floor's own level).
            if (!seen_) eff_lo_ = !flat_ ? lo_ : rose ? base_req : to_mv;
            seen_ = true;
            eff_hi_ = to_mv;
            after_ = 0;
            fold_ = false;
            return;
        }
        if (!seen_) { ++flat_; return; }
        if (after_ < 0xFF) ++after_;
        if (move_mv < -kFoldMv) fold_ = true;
    }

    std::int32_t lo_ = 0, eff_lo_ = 0, eff_hi_ = 0;
    std::int32_t base_req_ = 0, base_mv_ = 0;   // the last steady level fed: its request and its level
    std::uint16_t flat_ = 0;
    std::uint8_t after_ = 0;
    bool seen_ = false, fold_ = false, have_ = false;
};

// ---- PS_RDY early -------------------------------------------------------------------------------------------------------------------
// How far VBUS still had to go to its settled level when PS_RDY came (positive: short of it, in the move's direction) may be at most the
// request's vPpsNew / vAvsNew half width (5 %): the source sends PS_RDY once the output is in range. F40 ps_rdy_early judges a fixed
// down-step against the new level's vSrcNew; this is its programmable counterpart, both directions, against the level the output took.
// VBUS is the first capture sample at or after PS_RDY (analyze.hpp): a gap in the K2's samples before it never fails a source.
constexpr std::int32_t rdy_early_limit_mv(bool avs, std::int32_t target_mv) {
    return target_mv * std::int32_t(avs ? pd::spec::kAvsNewPermille : pd::spec::kPpsNewPermille) / 1000;
}
constexpr std::int32_t rdy_early_mv(bool up, std::int32_t vbus_at_psrdy_mv, std::int32_t settled_mv) {
    return up ? settled_mv - vbus_at_psrdy_mv : vbus_at_psrdy_mv - settled_mv;
}

}  // namespace k2::pdspec
