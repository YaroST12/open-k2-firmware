// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The waits that follow an Rd change, one implementation for the charger test, the twin and PD Spec (host-tested in tests/test_pd_ccmode.cpp).
#include "k2/pd/pd_ccmode.hpp"

namespace k2::pd {

void DarkWait::begin(std::uint32_t now) {
    t0_ = now;
    dark_ = dipped_ = false;
}

bool DarkWait::update(std::uint32_t now, std::int32_t vbus_mv, bool quick, std::uint32_t hold_ms) {
    if (vbus_mv >= 0 && vbus_mv < kVSafe0Mv) {
        dipped_ = true;
        if (!dark_) { dark_ = true; dark_ms_ = now; }
    } else {
        dark_ = false;
    }
    const bool held = dark_ && now - dark_ms_ >= hold_ms;
    if (!held && now - t0_ < (never_dark_ || quick ? kDetachQuickMs : kDetachDarkMs)) return false;
    if (!dipped_) never_dark_ = true;   // a source that kept its output up: later detaches do not wait long
    return true;
}

void StartWait::restart(std::uint32_t now) {
    vw_ = VbusWait();
    vw_.begin(now);
    slow_ = now - kStartWaitSlowMs;   // the first attach scan is due at once
}

bool StartWait::scan_due(std::uint32_t now) {
    if (!start_wait_slow_due(now, slow_)) return false;
    slow_ = now;
    return true;
}

void StartWait::pause(std::uint32_t now, RdGap& gap) {
    retry_ = paused_ = true;
    gap.begin(now);
}

bool StartWait::gap_over(std::uint32_t now, RdGap& gap) {
    if (!paused_ || !gap.over(now)) return false;
    gap.cancel();
    paused_ = false;
    return true;
}

}  // namespace k2::pd
