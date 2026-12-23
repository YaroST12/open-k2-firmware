// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Motorola TurboPower / HyperCharge (SVID 0x22B8) UVDM detection and auth sequencer.
#include "k2/pd/moto_auth.hpp"

#include "k2/pd/xiaomi_auth.hpp"

namespace k2::pd::moto {

void auth_digest(const std::uint32_t challenge[4], std::uint32_t out[4]) {
    std::uint8_t msg[16];
    for (unsigned w = 0; w < 4; w++)
        for (unsigned b = 0; b < 4; b++) msg[4 * w + b] = std::uint8_t(challenge[w] >> (24 - 8 * b));
    std::uint8_t digest[32];
    mi::hmac_sha256(kSecret, kSecretLen, msg, sizeof(msg), digest);
    for (unsigned i = 0; i < 4; i++) out[i] = mi::digest_word(digest, i);
}

bool verify_auth(const std::uint32_t challenge[4], const std::uint32_t rx[4]) {
    std::uint32_t expected[4];
    auth_digest(challenge, expected);
    std::uint32_t diff = 0;
    for (unsigned i = 0; i < 4; i++) diff |= expected[i] ^ rx[i];
    return diff == 0;
}

bool decode_capacity(std::span<const std::uint32_t> vdos, char rating[5]) {
    if (vdos.size() < 3 || vdos[0] != kCapAck || vdos[1] != kMotoMagic) return false;
    const std::uint32_t v = vdos[2];
    for (unsigned i = 0; i < 4; i++) {
        const char c = char((v >> (24 - 8 * i)) & 0xFFu);
        rating[i] = (c >= 0x20 && c <= 0x7E) ? c : '?';
    }
    rating[4] = '\0';
    return true;
}

void Engine::start(std::uint32_t now, bool try_auth) {
    *this = Engine{};
    step_ = Step::Cap;
    at_ = now + kStepGapMs;
    try_auth_ = try_auth;
}

void Engine::finish() {
    step_ = Step::Done;
    waiting_ = false;
}

Action Engine::tick(std::uint32_t now, bool idle) {
    if (!active()) return {};
    if (waiting_) {
        if (std::int32_t(now - at_) >= 0) finish();
        return {};
    }
    if (!idle || std::int32_t(now - at_) < 0) return {};

    Action a;
    switch (step_) {
        case Step::Cap:
            a.want = Want::Vdm;
            a.n = 1;
            a.w[0] = kCapReq;
            break;
        case Step::Auth:
            a.want = Want::Vdm;
            a.n = 5;
            a.w[0] = kAuthReq;
            for (unsigned i = 0; i < 4; i++) a.w[1 + i] = kChallenge[i];
            break;
        case Step::Verify:
            a.want = Want::Vdm;
            a.n = 1;
            a.w[0] = kVerifyReq;
            break;
        case Step::GetCaps:
            a.want = Want::GetCaps;
            finish();
            return a;
        case Step::Idle:
        case Step::Done:
            return {};
    }
    waiting_ = true;
    at_ = now + kVdmTimeoutMs;
    return a;
}

bool Engine::on_vdm(std::span<const std::uint32_t> vdos, std::uint32_t now) {
    if (!awaiting() || vdos.empty()) return false;
    if ((vdos[0] >> 16) != kSvid) return false;

    switch (step_) {
        case Step::Cap:
            if (vdos[0] != kCapAck) return false;
            waiting_ = false;
            if (!decode_capacity(vdos, rating_)) {
                finish();
                return true;
            }
            detected_ = true;
            if (try_auth_) {
                step_ = Step::Auth;
                at_ = now + kStepGapMs;
            } else {
                finish();
            }
            return true;

        case Step::Auth:
            if (vdos[0] != kAuthAck) return false;
            waiting_ = false;
            if (vdos.size() >= 5 && verify_auth(kChallenge, &vdos[1])) {
                step_ = Step::Verify;
                at_ = now + kStepGapMs;
            } else {
                finish();
            }
            return true;

        case Step::Verify:
            if (vdos[0] != kVerifyAck) return false;
            waiting_ = false;
            if (vdos.size() >= 2 && vdos[1] == 1u) {
                authed_ = true;
                step_ = Step::GetCaps;
                at_ = now + kStepGapMs;
            } else {
                finish();
            }
            return true;

        default:
            return false;
    }
}

void Engine::on_refused() {
    if (awaiting()) finish();
}

}  // namespace k2::pd::moto
