// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for Motorola TurboPower (SVID 0x22B8) words and login digest (the chain: test_vendor_auth.cpp).
// Expected HMAC vectors live in the gitignored priv/moto_vectors_priv.h when present.
#include <array>
#include <cstdint>
#include <cstring>

#include "k2/pd/moto_auth.hpp"
#include "test_util.h"

using namespace k2::pd;

#if __has_include("moto_vectors_priv.h")
#include "moto_vectors_priv.h"
#define K2_HAVE_MOTO_VECTORS 1
#elif __has_include("../priv/moto_vectors_priv.h")
#include "../priv/moto_vectors_priv.h"
#define K2_HAVE_MOTO_VECTORS 1
#else
#define K2_HAVE_MOTO_VECTORS 0
#endif

static void test_constants_and_headers() {
    CHECK_EQ(moto::kCapReq, 0x22B80101u);
    CHECK_EQ(moto::kCapAck, 0x22B80201u);
    CHECK_EQ(moto::kAuthReq, 0x22B80102u);
    CHECK_EQ(moto::kAuthAck, 0x22B80202u);
    CHECK_EQ(moto::kTempReq, 0x22B80103u);
    CHECK_EQ(moto::kTempAck, 0x22B80203u);
    CHECK_EQ(moto::kVerifyReq, 0x22B80204u);  // dir=0x02 on TX
    CHECK_EQ(moto::kVerifyAck, 0x22B80204u);
    CHECK_EQ(moto::kSecretLen, std::size_t(36));
}

static void test_digest_and_vectors() {
    std::uint32_t a[4] = {}, b[4] = {}, c[4] = {};
    const std::uint32_t alt[4] = {0x01020304u, 0x05060708u, 0x090A0B0Cu, 0x0D0E0F10u};
    moto::auth_digest(moto::kChallenge, a);
    moto::auth_digest(moto::kChallenge, b);
    moto::auth_digest(alt, c);
    CHECK_EQ(std::memcmp(a, b, sizeof(a)), 0);
    CHECK_EQ(std::memcmp(a, c, sizeof(a)) != 0, true);
    CHECK_EQ(moto::verify_auth(moto::kChallenge, a), true);
    b[0] ^= 1u;
    CHECK_EQ(moto::verify_auth(moto::kChallenge, b), false);

#if K2_HAVE_MOTO_VECTORS
    CHECK_EQ(moto::kHasPrivKeys, true);
    std::uint32_t got[4] = {};
    moto::auth_digest(moto::testvec::kChallenge1, got);
    CHECK_EQ(std::memcmp(got, moto::testvec::kExpected1, sizeof(got)), 0);
    moto::auth_digest(moto::testvec::kChallenge2, got);
    CHECK_EQ(std::memcmp(got, moto::testvec::kExpected2, sizeof(got)), 0);
#else
    CHECK_EQ(moto::kHasPrivKeys, false);
#endif
}

static void test_capacity_word() {
    std::uint32_t r = 0;
    CHECK_EQ(moto::capacity_word(std::array{moto::kCapAck, moto::kMotoMagic, 0x30363841u}, r), true);   // "068A"
    CHECK_EQ(r, 0x30363841u);
    r = 7;
    CHECK_EQ(moto::capacity_word(std::array{moto::kCapAck, 0x12345678u, 0x30363841u}, r), false);
    CHECK_EQ(moto::capacity_word(std::array{moto::kCapReq, moto::kMotoMagic, 0x30363841u}, r), false);
    CHECK_EQ(moto::capacity_word(std::array{moto::kCapAck, moto::kMotoMagic}, r), false);
    CHECK_EQ(r, 7u);
}

int main() {
    test_constants_and_headers();
    test_digest_and_vectors();
    test_capacity_word();
    return test_report("moto_auth");
}
