// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Qualcomm QC3+ / QC3.5 (HVDCP 3.5, 20 mV fine-step mode) D+/D- authentication and
// power-tier query sequence. Pure logic (no I/O, host-tested in tests/test_qc35.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "k2/fastcharge/fc_seq.hpp"
#include "k2/fastcharge/qc.hpp"

namespace k2::qc35 {

using fc::Drive;

inline constexpr int kDetectMinMv = 5500;
inline constexpr int kDetectMaxMv = 6400;

inline constexpr std::uint32_t kPulseHoldUs = 2250;
inline constexpr std::uint32_t kPulseGapUs = 5000;  // 5.0 ms inter-pulse spacing

inline constexpr int kPower18MinMv = 6650;
inline constexpr int kPower18MaxMv = 7350;
inline constexpr int kPower27MinMv = 7600;
inline constexpr int kPower27MaxMv = 8400;
inline constexpr int kPower40MinMv = 8550;
inline constexpr int kPower40MaxMv = 9900;

inline constexpr int kVerifyMaxDeltaMv = 45;
inline constexpr int kVerifyMinVbusMv = 4500;
inline constexpr std::uint32_t kSettleMs = 200;

inline constexpr std::string_view kPatternQuery = "+-+-+-";  // k2-plain: wire pulse pattern
inline constexpr std::string_view kPatternEnter20mV = "++--";
inline constexpr std::string_view kPatternVerify = "++";

enum class PowerTier : std::uint8_t { None = 0, W18 = 18, W27 = 27, W40 = 40 };

constexpr bool detect_window_ok(int vbus_mv) {
    return vbus_mv >= kDetectMinMv && vbus_mv <= kDetectMaxMv;
}

constexpr PowerTier decode_power_tier(int vbus_mv) {
    if (vbus_mv >= kPower18MinMv && vbus_mv <= kPower18MaxMv) return PowerTier::W18;
    if (vbus_mv >= kPower27MinMv && vbus_mv <= kPower27MaxMv) return PowerTier::W27;
    if (vbus_mv >= kPower40MinMv && vbus_mv <= kPower40MaxMv) return PowerTier::W40;
    return PowerTier::None;
}

constexpr std::uint8_t power_watts(PowerTier t) { return std::uint8_t(t); }

constexpr bool verify_20mv_ok(int old_mv, int new_mv) {
    return new_mv >= kVerifyMinVbusMv && new_mv < old_mv + kVerifyMaxDeltaMv;
}

// Encodes '+' (D+ 3.3V / D- 3.3V) and '-' (D+ 0.6V / D- 0.6V) pulses with 5 ms rest gaps.
template <std::size_t N>
int append_pattern(fc::StepList<N>& out, std::string_view pat) {
    int added = 0;
    for (const char ch : pat) {
        if (out.n + 2 > N) break;
        if (ch == '+') out.push(Drive::V3p3, Drive::V3p3, kPulseHoldUs);
        else if (ch == '-') out.push(Drive::V0p6, Drive::V0p6, kPulseHoldUs);
        else continue;
        out.push(Drive::V0p6, Drive::V3p3, kPulseGapUs);
        added++;
    }
    return added;
}

class Auth {
public:
    enum class State : std::uint8_t {
        Idle,
        WaitWindow,
        SendQuery,
        WaitPower,
        SendEnter,
        WaitBeforeVerify,
        SendVerify,
        WaitVerify,
        Verified,
        Failed,
    };
    enum class Action : std::uint8_t { None, SendQuery, SendEnter, SendVerify, Force5V };

    void reset() { *this = Auth{}; }
    void start(std::uint32_t now);
    Action tick(std::uint32_t now, int vbus_mv);

    State state() const { return state_; }
    bool active() const { return state_ != State::Idle && state_ != State::Verified && state_ != State::Failed; }
    bool verified() const { return state_ == State::Verified; }
    PowerTier power_tier() const { return tier_; }
    std::uint8_t power_w() const { return power_watts(tier_); }
    int old_vbus_mv() const { return old_vbus_mv_; }
    int new_vbus_mv() const { return new_vbus_mv_; }

private:
    void begin_wait(std::uint32_t now, State next);
    bool settled(std::uint32_t now, int vbus_mv);

    // R1: 4-byte fields first, then 1-byte fields, then embedded object.
    std::uint32_t wait_at_ = 0;
    int old_vbus_mv_ = 0;
    int new_vbus_mv_ = 0;
    State state_ = State::Idle;
    PowerTier tier_ = PowerTier::None;
    qc::Settle settle_;
};

}  // namespace k2::qc35
