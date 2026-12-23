// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Motorola TurboPower / HyperCharge (SVID 0x22B8) UVDM detection and auth sequencer.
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

inline constexpr std::uint32_t kVdmTimeoutMs = 500;
inline constexpr std::uint32_t kStepGapMs = 50;

// HMAC-SHA256(kSecret[kSecretLen], BE32(challenge[0..3])) -> first 16 bytes packed BE32 into out[0..3].
void auth_digest(const std::uint32_t challenge[4], std::uint32_t out[4]);
bool verify_auth(const std::uint32_t challenge[4], const std::uint32_t rx[4]);

// Decode CMD_CHARGER_CAPACITY ACK ([0x22B80201, "MOTO", 4-byte ASCII rating]).
// Writes 4 printable ASCII chars (non-printable replaced with '?') + NUL into rating[5].
bool decode_capacity(std::span<const std::uint32_t> vdos, char rating[5]);

enum class Want : std::uint8_t { None, Vdm, GetCaps };
struct Action {
    std::array<std::uint32_t, 5> w{};
    Want want = Want::None;
    std::uint8_t n = 0;
};

class Engine {
public:
    enum class Step : std::uint8_t { Idle, Cap, Auth, Verify, GetCaps, Done };

    void reset() { *this = Engine{}; }
    void start(std::uint32_t now, bool try_auth = kHasPrivKeys);

    Action tick(std::uint32_t now, bool idle);
    bool on_vdm(std::span<const std::uint32_t> vdos, std::uint32_t now);
    void on_refused();

    bool active() const { return step_ != Step::Idle && step_ != Step::Done; }
    bool awaiting() const { return active() && waiting_; }
    bool ready_to_send(std::uint32_t now) const { return active() && !waiting_ && std::int32_t(now - at_) >= 0; }
    bool detected() const { return detected_; }
    bool authed() const { return authed_; }
    Step step() const { return step_; }
    const char* rating() const { return rating_; }

private:
    void finish();

    // R1: 4-byte field first, then 1-byte fields/bitfields, then byte array.
    std::uint32_t at_ = 0;  // next_at when !waiting_, deadline when waiting_
    Step step_ = Step::Idle;
    bool waiting_ : 1 = false;
    bool detected_ : 1 = false;
    bool authed_ : 1 = false;
    bool try_auth_ : 1 = false;
    char rating_[5] = {};
};

}  // namespace k2::pd::moto
