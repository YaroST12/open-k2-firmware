// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// VBUS that pulses with no sink on the port (pattern usb-a-sink-probe-pulse, docs/features/CHARGER_QUIRKS.md): a USB-A port
// that probes for a sink switches VBUS on for ~140 ms and off for ~190 ms until something draws or presents Rd (Xiaomi 120W
// A port, hardware 2026-12-17). Fed with every VBUS sample; latched after a few falls in quick succession, released once
// VBUS holds still (up or down). Pure, so the host replays the measured waveform.
#pragma once
#include <cstdint>

namespace k2::pd {

class VbusPulse {
public:
    static constexpr std::int32_t kTopMv = 4500;       // a pulse top: the START's "VBUS up" level (kStartVbusMv)
    static constexpr std::int32_t kBottomMv = 1000;    // a pulse bottom: under the live level (Home, the Ra guard)
    // Fall to fall: ~330 ms measured; the room lets a 520 ms paint miss a pulse. The slow auto-off cut (3-6 s) stays out.
    static constexpr std::uint32_t kMaxGapMs = 1200;
    static constexpr std::uint8_t kLatchFalls = 3;     // one unplug or a fast replug is never a train
    static constexpr std::uint32_t kHoldMs = 1500;     // no fall for this long: VBUS is steady again
    // "No sink" needs certain evidence: a current at or above this, or a sink inline, is a sink and drops the train. 50 mA is the
    // charger test's no-load level (charger_test::kNeedsLoadMaxMa, the power monitor's noise floor); the K2's own draw never
    // passes its shunt.
    static constexpr std::int32_t kNoSinkMaxMa = 50;
    enum class Edge : std::uint8_t { None, Started, Ended };
    // One VBUS sample (mV, < 0 = no reading, ignored) with the current (mA, either direction) and the inline verdict. Returns the
    // edge of the latched state this sample caused.
    Edge update(std::uint32_t now, std::int32_t mv, std::int32_t ma, bool inline_sink) {
        if (inline_sink || ma >= kNoSinkMaxMa || ma <= -kNoSinkMaxMa) {   // a sink: whatever VBUS does, it is no probe for one
            const bool was = active_;
            active_ = top_ = false; falls_ = 0; peak_mv_ = 0; period_ms_ = 0;
            return was ? Edge::Ended : Edge::None;
        }
        if (mv >= kTopMv) {
            top_ = true;
            if (mv > peak_mv_) peak_mv_ = mv;
        } else if (mv >= 0 && mv < kBottomMv && top_) {
            top_ = false;
            const std::uint32_t gap = now - last_fall_;
            if (falls_ != 0 && gap <= kMaxGapMs) {
                period_ms_ = gap;
                if (falls_ < 0xFF) ++falls_;
            } else {
                falls_ = 1;
            }
            last_fall_ = now;
            if (!active_ && falls_ >= kLatchFalls) { active_ = true; return Edge::Started; }
        }
        if (falls_ != 0 && now - last_fall_ > kHoldMs) {
            const bool was = active_;
            active_ = false; falls_ = 0; peak_mv_ = 0; period_ms_ = 0;
            if (was) return Edge::Ended;
        }
        return Edge::None;
    }
    bool active() const { return active_; }
    std::uint32_t period_ms() const { return period_ms_; }   // the last fall-to-fall gap
    std::int32_t peak_mv() const { return peak_mv_; }        // the highest top of this train

private:
    std::uint32_t last_fall_ = 0, period_ms_ = 0;
    std::int32_t peak_mv_ = 0;
    std::uint8_t falls_ = 0;
    bool top_ = false, active_ = false;
};

}  // namespace k2::pd
