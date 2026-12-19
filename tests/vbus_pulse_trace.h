// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The measured VBUS of a USB-A port probing for a sink (pattern usb-a-sink-probe-pulse): Xiaomi 120W A port, no sink, K2 passive
// (hardware 2026-12-17), the power trace's VBUS records (ms from the first, mV). A record holds until the next one; the train repeats.
#pragma once
#include <cstdint>

namespace pulse_trace {
struct Rec { std::uint32_t ms; std::int32_t mv; };
inline constexpr Rec kTrace[] = {
    {0, 330}, {64, 5140}, {205, 4010}, {224, 1750}, {245, 1110}, {264, 810}, {325, 380}, {392, 5140}, {535, 3170}, {555, 1640},
    {575, 1050}, {595, 780}, {660, 340}, {724, 5150}, {868, 2260}, {888, 1460}, {908, 1030}, {928, 760}, {994, 1500},
    {1059, 5140}, {1203, 2410}, {1224, 1360}, {1243, 970}, {1264, 720}, {1331, 5140}, {1517, 4920}, {1537, 1870},
    {1557, 1280}, {1577, 920}, {1603, 600}, {1645, 350}, {1712, 5140}, {1856, 2460}, {1876, 1510}, {1896, 1060},
    {1916, 780}, {1976, 340}, {2036, 5140}, {2196, 2120}, {2216, 1290}, {2236, 930}, {2256, 690}, {2321, 5140}};
inline constexpr std::uint32_t kTraceMs = 2400;
inline std::int32_t at(std::uint32_t t) {
    t %= kTraceMs;
    std::int32_t mv = kTrace[0].mv;
    for (const auto& r : kTrace) if (r.ms <= t) mv = r.mv;
    return mv;
}
}  // namespace pulse_trace
