// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Motorola TurboPower / HyperCharge (SVID 0x22B8): the words of the rating query and the login (the chain is vendor_auth.hpp).
// Pure logic (no I/O, host-tested in tests/test_moto_auth.cpp).
// Reuses k2::pd::mi::hmac_sha256; never duplicates SHA-256.
#pragma once

#include <array>
#include <cstdint>
#include <span>

#include "k2/pd/moto_keys.hpp"

namespace k2::pd::moto {

inline constexpr std::uint16_t kSvid = 0x22B8;
inline constexpr std::uint8_t kDirReq = 0x01;
inline constexpr std::uint8_t kDirAck = 0x02;
inline constexpr std::uint8_t kCmdCap = 0x01;
inline constexpr std::uint8_t kCmdAuth = 0x02;
inline constexpr std::uint8_t kCmdTemp = 0x03;
inline constexpr std::uint8_t kCmdVerify = 0x04;

constexpr std::uint32_t uvdm_hdr(std::uint8_t dir, std::uint8_t cmd) {
    return (std::uint32_t(kSvid) << 16) | (std::uint32_t(dir) << 8) | cmd;
}

inline constexpr std::uint32_t kCapReq = uvdm_hdr(kDirReq, kCmdCap);        // 0x22B80101
inline constexpr std::uint32_t kCapAck = uvdm_hdr(kDirAck, kCmdCap);        // 0x22B80201
inline constexpr std::uint32_t kMotoMagic = 0x4D4F544Fu;                    // "MOTO"
inline constexpr std::uint32_t kAuthReq = uvdm_hdr(kDirReq, kCmdAuth);      // 0x22B80102
inline constexpr std::uint32_t kAuthAck = uvdm_hdr(kDirAck, kCmdAuth);      // 0x22B80202
inline constexpr std::uint32_t kTempReq = uvdm_hdr(kDirReq, kCmdTemp);      // 0x22B80103
inline constexpr std::uint32_t kTempAck = uvdm_hdr(kDirAck, kCmdTemp);      // 0x22B80203
// Verify TX intentionally uses kDirAck (0x02), not kDirReq (0x01).
inline constexpr std::uint32_t kVerifyReq = uvdm_hdr(kDirAck, kCmdVerify);  // 0x22B80204
inline constexpr std::uint32_t kVerifyAck = uvdm_hdr(kDirAck, kCmdVerify);  // 0x22B80204

// HMAC-SHA256(kSecret[kSecretLen], BE32(challenge[0..3])) -> first 16 bytes packed BE32 into out[0..3].
void auth_digest(const std::uint32_t challenge[4], std::uint32_t out[4]);
bool verify_auth(const std::uint32_t challenge[4], const std::uint32_t rx[4]);

// The rating word (four characters, "068A") of a capacity answer [kCapAck, "MOTO", rating]; false = not that answer.
constexpr bool capacity_word(std::span<const std::uint32_t> w, std::uint32_t& rating) {
    if (w.size() < 3 || w[0] != kCapAck || w[1] != kMotoMagic) return false;
    rating = w[2];
    return true;
}

}  // namespace k2::pd::moto
