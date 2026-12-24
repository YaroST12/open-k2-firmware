// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Motorola TurboPower / HyperCharge (SVID 0x22B8): the login's digest.
#include "k2/pd/moto_auth.hpp"

#include "k2/pd/xiaomi_auth.hpp"

namespace k2::pd::moto {

namespace {
void digest_of(const std::uint32_t challenge[4], std::uint8_t digest[32]) {
    std::uint8_t msg[16];
    mi::be_words(challenge, 4, msg);
    mi::hmac_sha256(kSecret, kSecretLen, msg, sizeof(msg), digest);
}
}  // namespace

void auth_digest(const std::uint32_t challenge[4], std::uint32_t out[4]) {
    std::uint8_t digest[32];
    digest_of(challenge, digest);
    for (unsigned i = 0; i < 4; i++) out[i] = mi::digest_word(digest, i);
}

bool verify_auth(const std::uint32_t challenge[4], const std::uint32_t rx[4]) {
    std::uint8_t digest[32];
    digest_of(challenge, digest);
    return mi::digest_is(digest, rx);
}

}  // namespace k2::pd::moto
