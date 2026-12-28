// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// This K2's serial number: 8 upper-case hex digits from a hash of the MCU's 96-bit unique ID, so several K2s on one PC can be
// told apart. It is computed, never stored, so a reset, a flash or a factory wipe cannot change it. The ID itself never leaves.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace k2::device_serial {

inline constexpr std::size_t kUidBytes = 12;
inline constexpr std::size_t kChars = 8;
inline constexpr std::uint32_t kBlank = 0;                       // an ID that reads all 0 or all F
inline constexpr std::uint32_t kBootloaderSerial = 0x20230727;   // the bootloader's USB serial on every K2: never an app's

// CRC-32 of the ID: IDs that differ in up to six of their 96 bits, as those of neighbouring dies do, never give the same serial.
// The value of one ID must not change between builds.
std::uint32_t from_uid(std::span<const std::uint8_t, kUidBytes> uid);

// 8 upper-case hex digits, NUL terminated.
std::array<char, kChars + 1> text(std::uint32_t serial);

// The Net mode's host-side MAC: 02 4B (locally administered, unicast) and the serial.
constexpr std::array<std::uint8_t, 6> mac(std::uint32_t serial) {
    return {0x02, 0x4B, std::uint8_t(serial >> 24), std::uint8_t(serial >> 16), std::uint8_t(serial >> 8), std::uint8_t(serial)};
}

// This chip's serial (src/core/device_serial_hw.cpp; the host tests stand in for it in tests/ui_stubs.cpp).
std::uint32_t value();

}  // namespace k2::device_serial
