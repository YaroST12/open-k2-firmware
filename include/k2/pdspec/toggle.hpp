// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, the toggle detector: finds the PPS / AVS levels that do not hold where their neighbours do (pure, host-tested in
// tests/test_pdspec_toggle.cpp over a real 20 mV map).
//
// Each level of a pass is its residual (output minus request) and its spread. A level is a hit when its residual is more than kToggleMv
// off the median residual of up to kToggleNb neighbours on each side, or its own spread is over kToggleMv. The neighbours' median
// follows the meter's slow gain drift (-40 mV at 5 V to -20 mV at 21 V on the K2), which a global line fit does not. Streaming: a level
// is judged once kToggleNb levels after it are in, or when its run of levels is cut. A run is cut at a jump (the first level after
// one is a landing and is left out: a source may land a jump 95 mV high and hold it until the next request), at the turn of a pass and
// at a resume. Prototype and data: docs/CHARGER_QUIRKS.md `pps-100mv-toggle-near-8v`.
#pragma once

#include <array>
#include <cstdint>

namespace k2::pdspec {

inline constexpr std::int32_t kToggleMv = 30;        // inferred: 1.5 PPS steps; the UGREEN 65W's toggle is +100 mV
inline constexpr std::size_t kToggleNb = 7;          // neighbours each side
inline constexpr std::size_t kToggleMinNb = 4;       // fewer in the whole run: the level is not judged (a slam, a short zone)

struct ToggleIn {
    std::int32_t req_mv = 0, out_mv = 0, spread_mv = 0;
    std::uint8_t a = 0;   // the level's place (prog_judge.hpp ProgMeas::a), handed back with the judgement
};
struct ToggleOut {
    std::int32_t req_mv = 0;
    std::int32_t dev_mv = 0;     // residual minus the neighbours' median
    std::int32_t trend_mv = 0;   // the neighbours' median residual (what the level should read, less its request)
    std::int32_t spread_mv = 0;
    std::uint8_t a = 0;
    bool hit = false;
    // The detector's value for the level: the larger of |dev| and the spread.
    constexpr std::int32_t size() const {
        const std::int32_t d = dev_mv < 0 ? -dev_mv : dev_mv;
        return d > spread_mv ? d : spread_mv;
    }
};

class ToggleDetector {
public:
    // The run of levels ends: pop() judges the rest with the neighbours they have; the next push() starts a new run and, with landing,
    // is left out.
    void cut(bool landing) {
        closed_ = true;
        skip_ = landing;
    }
    void push(const ToggleIn& in) {
        if (closed_) { next_ = n_; base_ = n_; closed_ = false; }   // a run not popped to its end is dropped
        if (skip_) { skip_ = false; return; }
        if (n_ - next_ > kToggleNb) next_ = n_ - kToggleNb;          // never when the caller pops after every push
        Lvl& l = ring_[n_ % kRing];
        l.req = in.req_mv;
        l.res = in.out_mv - in.req_mv;
        l.spread = in.spread_mv;
        l.a = in.a;
        ++n_;
    }
    // The next level ready to judge (kToggleNb levels after it in, or its run cut), false when none is.
    bool pop(ToggleOut& out) {
        while (next_ < n_) {
            if (!closed_ && n_ - next_ - 1 < kToggleNb) return false;
            const std::uint32_t i = next_++;
            std::int32_t nb[2 * kToggleNb];
            std::size_t k = 0;
            for (std::uint32_t j = i >= base_ + kToggleNb ? i - kToggleNb : base_; j < n_ && j <= i + kToggleNb; ++j)
                if (j != i) nb[k++] = ring_[j % kRing].res;
            if (k < kToggleMinNb) continue;
            for (std::size_t x = 1; x < k; ++x)
                for (std::size_t y = x; y > 0 && nb[y] < nb[y - 1]; --y) { const std::int32_t t = nb[y]; nb[y] = nb[y - 1]; nb[y - 1] = t; }
            const std::int32_t trend = k & 1 ? nb[k / 2] : (nb[k / 2 - 1] + nb[k / 2]) / 2;
            const Lvl& l = ring_[i % kRing];
            out.req_mv = l.req;
            out.trend_mv = trend;
            out.dev_mv = l.res - trend;
            out.spread_mv = l.spread;
            out.a = l.a;
            out.hit = out.dev_mv > kToggleMv || out.dev_mv < -kToggleMv || l.spread > kToggleMv;
            return true;
        }
        return false;
    }

private:
    static constexpr std::size_t kRing = 2 * kToggleNb + 1;
    struct Lvl { std::int32_t req, res, spread; std::uint8_t a; };
    std::array<Lvl, kRing> ring_{};
    std::uint32_t n_ = 0, next_ = 0, base_ = 0;
    bool closed_ = false, skip_ = false;
};

}  // namespace k2::pdspec
