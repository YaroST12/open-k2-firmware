// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// "K2 is hot": the warning on the MCU's internal temperature sensor, with hysteresis and a hold. It only warns: nothing here
// touches VBUS, the CC lines or PD, so an inline K2 stays passive. Pure logic over values (tests/test_mcu_heat.cpp).
#pragma once
#include <cstdint>

namespace k2::mcuheat {

// PROVISIONAL limits, not a rating (2026-12-28). They come from 362 thousand samples recorded on two K2s: 40..60 C typical,
// 67.4 C the highest, two samples at 65 C or more, about +5 C after a long time at 3 A. No data exists at 5..6 A, where the
// limit is meant to matter (K2: 6 A continuous, 10 A peaks). The sensor is not calibrated (k2::adc::mcu_temp).
inline constexpr std::int16_t kOnDeciC = 750;    // on at this reading or above
inline constexpr std::int16_t kOffDeciC = 700;   // off below this one
inline constexpr std::uint32_t kSampleMs = 1000;
inline constexpr std::uint8_t kHoldSamples = 5;  // readings in a row that set or clear it: one bad one does neither

// The lab override (k2_remote debug mcu-temp): the values it takes, and its "off".
inline constexpr std::int16_t kMinInjectDeciC = -400, kMaxInjectDeciC = 1500;   // k2::adc::mcu_temp's valid range
inline constexpr std::int16_t kNoInject = -32768;

enum class Change : std::uint8_t { None, Set, Cleared, Lost };   // Lost: cleared because the sensor stopped answering

class Monitor {
public:
    // The latest sensor reading; one per kSampleMs counts. An invalid one never sets the warning, and counts towards
    // clearing it: the warning is not held on a sensor that no longer answers.
    Change update(std::uint32_t now_ms, bool valid, std::int16_t deci_c);
    // Feeds this value in place of the sensor's (kNoInject: the sensor again). RAM only.
    void inject(std::int16_t deci_c);
    bool hot() const { return hot_; }
    bool injected() const { return injected_; }
    // While hot: the last reading of at least kOffDeciC in whole degrees, so the text does not follow the value down
    // through the hold that clears it.
    int degrees() const { return (shown_ + 5) / 10; }
    // What the last counted sample was (the log line's figure): the sensor's, or the injected one.
    std::int16_t input_deci_c() const { return input_; }

private:
    std::uint32_t at_ms_ = 0;
    std::int16_t shown_ = 0, input_ = 0, inject_ = 0;
    std::uint8_t count_ = 0;
    bool hot_ = false, injected_ = false, sampled_ = false;
};

inline constinit Monitor monitor;   // the K2's one warning

// The main tick's feed: monitor.update() and its one log line per change.
void poll(std::uint32_t now_ms, bool valid, std::int16_t deci_c);

}  // namespace k2::mcuheat
