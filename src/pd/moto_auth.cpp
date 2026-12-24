// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Motorola TurboPower / HyperCharge (SVID 0x22B8): the login's digest.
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

}  // namespace k2::pd::moto
