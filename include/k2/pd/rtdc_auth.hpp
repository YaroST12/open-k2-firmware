// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Richtek Direct Charge (RTDC, SVID 0x29CF) login: its words and its CRC-32 answer (the chain is vendor_auth.hpp).
// Pure logic (no I/O, host-tested in tests/test_rtdc_auth.cpp).
#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace k2::pd::rtdc {

inline constexpr std::uint16_t kSvid = 0x29CF;
// Non-standard CRC-32 polynomial used by the RTDC handshake (not 0x04C11DB7).
inline constexpr std::uint32_t kPoly = 0x04C11DB6u;
inline constexpr std::uint32_t kPd2TxHdr = 0x29CF2024u;
inline constexpr std::uint32_t kPd2RxHdr = 0x29CF4024u;
inline constexpr std::uint32_t kPd3TxHdr = 0x29CFA010u;
inline constexpr std::uint32_t kModeVal = 0x01u;
inline constexpr std::uint32_t kUnlockOk = 0x00000001u;

inline constexpr std::uint32_t kRn0 = 0x13572468u;
inline constexpr std::uint32_t kRn1 = 0x24681357u;
inline constexpr std::uint32_t kRn2 = 0x369CF258u;

constexpr bool is_pd3_rx_hdr(std::uint32_t h) {
    return (h >> 16) == kSvid && (h & 0x80DFu) == 0x8050u;
}

constexpr std::uint32_t auth_code(std::uint32_t data) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < 32; i++) {
        const std::uint32_t newbit = ((crc >> 31) ^ ((data >> i) & 1u)) & 1u;
        crc = ((crc << 1) | newbit) ^ (newbit ? kPoly : 0u);
    }
    const std::uint32_t v = ~crc;
    std::uint32_t ret = 0;
    for (int i = 0; i < 32; i++) ret |= ((v >> i) & 1u) << (31 - i);
    return ret;
}

constexpr std::uint32_t round1_input(std::uint32_t rn0, std::uint32_t rn1) {
    return (rn0 & 0xFFFFu) | (rn1 & 0xFFFF0000u);
}

}  // namespace k2::pd::rtdc
