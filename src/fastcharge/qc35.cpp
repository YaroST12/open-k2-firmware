// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Qualcomm QC3+ / QC3.5 (HVDCP 3.5) authentication and power-tier state machine.
#include "k2/fastcharge/qc35.hpp"

namespace k2::qc35 {

void Auth::start(std::uint32_t now) {
    *this = Auth{};
    state_ = State::WaitWindow;
    wait_at_ = now;
}

void Auth::begin_wait(std::uint32_t now, State next) {
    state_ = next;
    wait_at_ = now;
    settle_.reset();
}

bool Auth::settled(std::uint32_t now, int vbus_mv) {
    const bool s = settle_.feed(now, vbus_mv);
    return s || (now - wait_at_ >= kSettleMs);
}

Auth::Action Auth::tick(std::uint32_t now, int vbus_mv) {
    switch (state_) {
        case State::WaitWindow:
            if (!detect_window_ok(vbus_mv)) {
                state_ = State::Failed;
                return Action::Force5V;
            }
            state_ = State::SendQuery;
            return Action::SendQuery;

        case State::SendQuery:
            begin_wait(now, State::WaitPower);
            return Action::None;

        case State::WaitPower:
            if (!settled(now, vbus_mv)) return Action::None;
            tier_ = decode_power_tier(vbus_mv);
            if (tier_ == PowerTier::None) {
                state_ = State::Failed;
                return Action::Force5V;
            }
            state_ = State::SendEnter;
            return Action::SendEnter;

        case State::SendEnter:
            begin_wait(now, State::WaitBeforeVerify);
            return Action::None;

        case State::WaitBeforeVerify:
            if (!settled(now, vbus_mv)) return Action::None;
            old_vbus_mv_ = vbus_mv;
            state_ = State::SendVerify;
            return Action::SendVerify;

        case State::SendVerify:
            begin_wait(now, State::WaitVerify);
            return Action::None;

        case State::WaitVerify:
            if (!settled(now, vbus_mv)) return Action::None;
            new_vbus_mv_ = vbus_mv;
            if (verify_20mv_ok(old_vbus_mv_, new_vbus_mv_)) {
                state_ = State::Verified;
                return Action::None;
            }
            state_ = State::Failed;
            return Action::Force5V;

        case State::Idle:
        case State::Verified:
        case State::Failed:
            return Action::None;
    }
    return Action::None;
}

}  // namespace k2::qc35
