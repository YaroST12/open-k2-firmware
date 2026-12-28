// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The "K2 is hot" warning, see k2/core/mcu_heat.hpp.
#include "k2/core/mcu_heat.hpp"

#include "k2/core/log.hpp"

namespace k2::mcuheat {

Change Monitor::update(std::uint32_t now_ms, bool valid, std::int16_t deci_c) {
    if (sampled_ && now_ms - at_ms_ < kSampleMs) return Change::None;
    sampled_ = true;
    at_ms_ = now_ms;
    if (injected_) {
        valid = true;
        deci_c = inject_;
    }
    input_ = deci_c;
    if (hot_ && valid && deci_c >= kOffDeciC) shown_ = deci_c;
    const bool against = hot_ ? !valid || deci_c < kOffDeciC : valid && deci_c >= kOnDeciC;
    if (!against) {
        count_ = 0;
        return Change::None;
    }
    if (++count_ < kHoldSamples) return Change::None;
    count_ = 0;
    hot_ = !hot_;
    if (!hot_) return valid ? Change::Cleared : Change::Lost;
    shown_ = deci_c;
    return Change::Set;
}

void Monitor::inject(std::int16_t deci_c) {
    injected_ = deci_c != kNoInject;
    inject_ = deci_c;
    count_ = 0;
    sampled_ = false;
}

void poll(std::uint32_t now_ms, bool valid, std::int16_t deci_c) {
    const Change c = monitor.update(now_ms, valid, deci_c);
    if (c == Change::None) return;
    const int c_in = (monitor.input_deci_c() + 5) / 10, inj = monitor.injected();
    if (c == Change::Set) K2LOG("[HEAT] hot: mcu=%dC injected=%d\n", c_in, inj);
    else if (c == Change::Cleared) K2LOG("[HEAT] clear: mcu=%dC injected=%d\n", c_in, inj);
    else K2LOG("[HEAT] clear: no MCU reading\n");
}

}  // namespace k2::mcuheat
