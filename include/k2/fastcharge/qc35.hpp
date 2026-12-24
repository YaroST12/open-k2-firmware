// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The QC3+ / QC3.5 (HVDCP 3.5) tier query: pulses on a live QC3 session at about 6 V, answered with a level that names the power
// (7 V = 18 W, 8 V = 27 W, 9 V = 40 W), then a switch to 20 mV steps, proved by two of them. Pure logic, host-tested in
// tests/test_qc35.cpp; fc::Engine::probe_qc35 runs it, for the lab command `qc3+ tier` only (K2_LAB=1
// builds). Not verified on hardware.
#pragma once

#include <cstdint>
#include <string_view>

#include "k2/fastcharge/qc.hpp"

namespace k2::qc35 {

inline constexpr int kStartMinMv = 5500, kStartMaxMv = 6400;   // the level the query is asked at
inline constexpr int kGuardMv = 9900;                          // the highest answer
inline constexpr std::uint32_t kPulseUs = 2250, kGapUs = 5000;
inline constexpr std::uint32_t kJudgeMs = 500;                 // a charger may start to move ~200 ms after the pulses
inline constexpr int kReadings = 16;                           // a level is their mean, 10 ms apart: the meter's +-10 mV is no step
inline constexpr std::uint32_t kJudgeMaxMs = 2000;             // still moving after this long (a toggle): no answer

// The power a level names, in W; 0 = none.
constexpr int tier_w(int mv) {
    return mv >= 6650 && mv <= 7350 ? 18 : mv >= 7600 && mv <= 8400 ? 27 : mv >= 8550 && mv <= kGuardMv ? 40 : 0;
}
// Two up pulses moved the level by two 20 mV steps: a QC3 charger's two (400 mV) or a lone one (200 mV) do not, nor does no move.
constexpr bool fine_steps(int before_mv, int after_mv) { return after_mv - before_mv >= 25 && after_mv - before_mv < 45; }

class Auth {
public:
    void start() { *this = Auth{}; running_ = true; }
    // The next pulses, at most two ('+' up, '-' down): one blocking play stays under 20 ms. Empty = nothing to send now.
    std::string_view tick(std::uint32_t now, int vbus_mv);
    bool running() const { return running_; }
    bool ok() const { return ok_; }
    int tier() const { return tier_; }        // the tier the charger named; believed only with ok()
    int step_mv() const { return after_ - before_; }

private:
    std::uint32_t sent_ms_ = 0, read_ms_ = 0;
    int before_ = 0, after_ = 0, tier_ = 0, sum_ = 0, n_ = 0;
    std::uint8_t phase_ = 0, at_ = 0;   // which pattern, and how much of it is out
    bool running_ = false, ok_ = false;
    qc::Settle settle_;
};

}  // namespace k2::qc35
