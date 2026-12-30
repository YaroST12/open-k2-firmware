// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Resistance of a USB cable in the WITRN CT003 four-wire load (docs/hardware/K2.md section 7): the load pulls about 1 A through
// the cable and two 10 ohm resistors in parallel, D+ sits on the top of the cable loop, D- on its bottom and one CC line on its
// far end. total = (D+ - D-) / I. Pure logic, passive: the caller only reads. Same rules in tools/cable_r.py and k2proto.js
// (cableKelvin); tests/fixtures/cable_kelvin.txt holds the vectors all three pass.
#pragma once
#include <cstdint>

namespace k2::kelvin {

struct Sample {
    std::int32_t vbus_mv, ma, dp_mv, dm_mv, cc_mv[2];   // ma: signed, as fresh as the lines (never the 2.5 s mean)
};

struct Result {   // mOhm; the legs are 0 when no CC line is clearly the far-end tap
    std::uint16_t total, vbus, gnd;
};

enum class Show : std::uint8_t { None, Live, Last };

inline constexpr std::int32_t kMinDropMv = 10;                 // D+ over D-: below it, two idle data lines and an offset
inline constexpr std::int32_t kBcLoMv = 450, kBcHiMv = 750;    // D+ here is a phone's 0.6 V (BC1.2, QC 5 V), not a cable
inline constexpr std::uint32_t kSampleMs = 50, kWindow = 6;   // the page samples every 100 ms: a value 0.5-0.6 s after the press
inline constexpr std::uint32_t kHoldMs = 8000;                 // the last value stays this long after the button

constexpr std::int32_t mag(std::int32_t v) { return v < 0 ? -v : v; }

// The kit under load: the 5 ohm in series with the cable is what tells it from a phone (measured 4.93-4.95 ohm).
constexpr bool is_kit(const Sample &s) {
    const std::int32_t i = mag(s.ma), top = (s.vbus_mv - s.dp_mv) * 10;
    return s.vbus_mv >= 4500 && s.vbus_mv <= 5500 && i >= 450 && i <= 1300 && s.dm_mv >= 0 && s.dm_mv <= 100 &&
           s.dp_mv - s.dm_mv >= kMinDropMv && s.dp_mv < 3000 && (s.dp_mv < kBcLoMv || s.dp_mv > kBcHiMv) &&
           top >= 46 * i && top <= 53 * i;
}

class Meter {
public:
    // `usable`: both sensors read, no PD contract or offers, the K2 drives neither line.
    [[gnu::noinline]] void step(std::uint32_t now_ms, bool usable, const Sample &s) {
        if (now_ms - at_ms_ < kSampleMs) return;
        at_ms_ = now_ms;
        const bool kit = usable && is_kit(s);
        const std::int32_t i = mag(s.ma);
        // More than 2 % (D+: and 8 mV) away from the window's first sample: a ramp, a plug being moved, another cable.
        if (!kit || (n_ && (mag(i - ma0_) * 50 > ma0_ || mag(s.dp_mv - dp0_) * 50 > dp0_ + 400))) {
            n_ = 0;
            live_ = false;
            if (!kit) return;
        }
        if (n_ == 0) {
            ma0_ = i;
            dp0_ = s.dp_mv;
            sum_ma_ = sum_mv_ = sum_cc_[0] = sum_cc_[1] = 0;
        }
        sum_ma_ += i;
        sum_mv_ += s.dp_mv - s.dm_mv;
        for (int c = 0; c < 2; c++) sum_cc_[c] += s.cc_mv[c] - s.dm_mv;
        if (live_) seen_ms_ = now_ms;
        if (++n_ < kWindow) return;
        n_ = 0;
        live_ = true;
        seen_ms_ = now_ms;
        // The tap is the CC line well between D- and D+ (measured 31-40 % of the way; which one follows the plug's side). The
        // other line floats near 1.45 V or rests a few mV from D-. Both or neither inside: no split.
        std::int32_t tap = 0;
        for (const std::int32_t cc : sum_cc_)
            if (cc * 5 >= sum_mv_ && cc * 5 <= sum_mv_ * 4) tap = tap ? -1 : cc;
        r_.total = mohm(sum_mv_);
        r_.gnd = tap > 0 ? mohm(tap) : std::uint16_t{0};
        r_.vbus = tap > 0 ? static_cast<std::uint16_t>(r_.total - r_.gnd) : std::uint16_t{0};
    }

    Show show(std::uint32_t now_ms) const {
        return live_ ? Show::Live : r_.total && now_ms - seen_ms_ < kHoldMs ? Show::Last : Show::None;
    }
    const Result &result() const { return r_; }

private:
    std::uint16_t mohm(std::int32_t mv) const { return static_cast<std::uint16_t>((mv * 1000 + sum_ma_ / 2) / sum_ma_); }   // kWindow x 3000 x 1000 fits

    bool live_ = false;
    std::uint8_t n_ = 0;
    Result r_{};
    std::uint32_t at_ms_ = 0, seen_ms_ = 0;
    std::int32_t ma0_ = 0, dp0_ = 0, sum_ma_ = 0, sum_mv_ = 0, sum_cc_[2] = {};
};

}  // namespace k2::kelvin
