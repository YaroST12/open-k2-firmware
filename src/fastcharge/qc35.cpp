// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/fastcharge/qc35.hpp"

namespace k2::qc35 {

namespace {
constexpr std::string_view kPattern[] = {"+-+-+-", "++--", "++"};   // k2-plain: the query, the 20 mV mode, its proof
}

std::string_view Auth::tick(std::uint32_t now, int vbus_mv) {
    if (!running_) return {};
    if (at_ < kPattern[phase_].size()) {
        const std::string_view two = kPattern[phase_].substr(at_, 2);
        at_ = static_cast<std::uint8_t>(at_ + 2);
        sent_ms_ = now;
        settle_.reset();
        sum_ = n_ = 0;
        return two;
    }
    const bool stable = settle_.feed(now, vbus_mv);
    const std::uint32_t since = now - sent_ms_;
    if (since < kJudgeMs) return {};
    if (!stable) {
        running_ = since < kJudgeMaxMs;
        sum_ = n_ = 0;
        return {};
    }
    if (n_ && now - read_ms_ < 10) return {};
    read_ms_ = now;
    sum_ += vbus_mv;
    if (++n_ < kReadings) return {};
    const int mv = sum_ / kReadings;
    if (phase_ == 0) running_ = (tier_ = tier_w(mv)) != 0;
    else if (phase_ == 1) before_ = mv;
    else {
        after_ = mv;
        ok_ = fine_steps(before_, after_);
        running_ = false;
    }
    phase_++;
    at_ = 0;
    return {};
}

}  // namespace k2::qc35
