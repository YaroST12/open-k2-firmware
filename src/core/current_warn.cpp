// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The current warnings, see k2/core/current_warn.hpp.
#include "k2/core/current_warn.hpp"

#include <algorithm>

#include "k2/core/log.hpp"
#include "k2/core/mcu_heat.hpp"

namespace k2::curwarn {

unsigned Monitor::update(std::uint32_t now_ms, bool valid, std::int32_t ma) {
    const std::uint32_t dt = last_ms_ ? std::min<std::uint32_t>(now_ms - last_ms_, kMaxStepMs) : 0u;
    last_ms_ = now_ms;
    const std::uint32_t mag = !valid ? 0u : std::min<std::uint32_t>(ma < 0 ? 0u - static_cast<std::uint32_t>(ma) : static_cast<std::uint32_t>(ma), 0xFFFFu);
    const bool show = now_ms - shown_at_ms_ >= kShownMs;
    if (show) shown_at_ms_ = now_ms;
    unsigned changes = 0;
    for (unsigned i = 0; i < kCount; ++i) {
        const Limit& l = kLimits[i];
        Spell& s = s_[i];
        if (mag > l.over_ma) {
            const auto now_ma = static_cast<std::uint16_t>(mag);
            if (!s.over_ms) s.peak_ma = 0;
            s.peak_ma = std::max(s.peak_ma, now_ma);
            s.below_ms = 0;
            if (s.on) {
                if (show) s.shown_ma = now_ma;
            } else if ((s.over_ms += dt) >= l.on_ms) {
                s.on = true;
                s.shown_ma = now_ma;
                changes |= 1u << i;
            }
        } else if (s.over_ms) {
            if (s.on && mag >= l.off_ma) {   // between the two limits: it stays
                s.below_ms = 0;
                continue;
            }
            s.below_ms = static_cast<std::uint16_t>(s.below_ms + dt);
            if (s.below_ms < (s.on ? kClearMs : l.dip_ms)) continue;
            if (s.on) changes |= 1u << (kCount + i);
            s.on = false;
            s.over_ms = 0;
            s.below_ms = 0;
        }
    }
    return changes;
}

void poll(std::uint32_t now_ms, bool valid, std::int32_t ma) {
    const unsigned changes = monitor.update(now_ms, valid, ma);
    if (!changes) [[likely]] return;
    for (unsigned i = 0; i < kCount; ++i) {
        const int limit = kLimits[i].over_ma / 1000, peak = monitor.peak_ma(i);
        if (changes >> i & 1u) K2LOG("[CUR] over %dA for %ds: peak=%dmA\n", limit, static_cast<int>(kLimits[i].on_ms / 1000u), peak);
        if (changes >> (kCount + i) & 1u) K2LOG("[CUR] over %dA clear: peak=%dmA meter=%d\n", limit, peak, static_cast<int>(valid));
    }
}

Warning warning() {
    const auto over = [](unsigned i, Kind k) { return Warning{static_cast<std::uint16_t>((monitor.shown_ma(i) + 50u) / 100u * 100u), k}; };
    if (monitor.on(kOver10)) return over(kOver10, Kind::Over10);
    if (mcuheat::monitor.hot()) return {static_cast<std::uint16_t>(mcuheat::monitor.degrees()), Kind::Hot};
    if (monitor.on(kOver6)) return over(kOver6, Kind::Over6);
    return {};
}

}  // namespace k2::curwarn
