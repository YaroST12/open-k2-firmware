// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Richtek Direct Charge (RTDC, SVID 0x29CF) mutual CRC-32 auth sequencer.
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

inline constexpr std::uint32_t kVdmTimeoutMs = 300;
inline constexpr std::uint32_t kStepGapMs = 50;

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

enum class Want : std::uint8_t { None, Vdm, GetCaps };
struct Action {
    std::array<std::uint32_t, 3> w{};
    Want want = Want::None;
    std::uint8_t n = 0;
};

class Engine {
public:
    enum class Step : std::uint8_t { Idle, DiscoverModes, EnterMode, Round1, Round2, GetCaps, Done };

    void reset() { *this = Engine{}; }
    void start(std::uint8_t rev, std::uint32_t now);

    Action tick(std::uint32_t now, bool idle);
    bool on_vdm(std::span<const std::uint32_t> vdos, std::uint32_t now);
    void on_refused(std::uint32_t now);

    bool active() const { return step_ != Step::Idle && step_ != Step::Done; }
    bool awaiting() const { return active() && waiting_; }
    bool ready_to_send(std::uint32_t now) const { return active() && !waiting_ && std::int32_t(now - at_) >= 0; }
    bool detected() const { return detected_; }
    bool authed() const { return authed_; }
    bool pd3_mode() const { return pd3_mode_; }
    Step step() const { return step_; }

private:
    std::uint32_t tx_hdr() const { return pd3_mode_ ? kPd3TxHdr : kPd2TxHdr; }
    bool rx_hdr_ok(std::uint32_t h) const { return pd3_mode_ ? is_pd3_rx_hdr(h) : (h == kPd2RxHdr); }
    void finish();

    // R1: 4-byte fields first, then 1-byte fields/bitfields.
    std::uint32_t at_ = 0;  // next_at when !waiting_, deadline when waiting_
    std::uint32_t adapter_rn_ = 0;
    Step step_ = Step::Idle;
    std::uint8_t rev_ = 0;
    std::uint8_t mode_pos_ = 0;
    bool waiting_ : 1 = false;
    bool pd3_mode_ : 1 = false;
    bool tried_pd2_ : 1 = false;
    bool detected_ : 1 = false;
    bool authed_ : 1 = false;
};

}  // namespace k2::pd::rtdc
