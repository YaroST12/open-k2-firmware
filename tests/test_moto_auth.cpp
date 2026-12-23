// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for Motorola TurboPower (SVID 0x22B8) detection and auth sequencer.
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

static void test_decode_capacity() {
    char rating[5] = {};
    const std::uint32_t ok68[3] = {moto::kCapAck, moto::kMotoMagic, 0x30363841u};  // "068A"
    CHECK_EQ(moto::decode_capacity(ok68, rating), true);
    CHECK_STR(rating, "068A");

    const std::uint32_t ok125[3] = {moto::kCapAck, moto::kMotoMagic, 0x31323541u};  // "125A"
    CHECK_EQ(moto::decode_capacity(ok125, rating), true);
    CHECK_STR(rating, "125A");

    const std::uint32_t nonprint[3] = {moto::kCapAck, moto::kMotoMagic, 0x30007F41u};
    CHECK_EQ(moto::decode_capacity(nonprint, rating), true);
    CHECK_STR(rating, "0??A");

    const std::uint32_t bad_magic[3] = {moto::kCapAck, 0x12345678u, 0x30363841u};
    CHECK_EQ(moto::decode_capacity(bad_magic, rating), false);

    const std::uint32_t short_msg[2] = {moto::kCapAck, moto::kMotoMagic};
    CHECK_EQ(moto::decode_capacity(short_msg, rating), false);
}

static void test_engine_happy_path() {
    moto::Engine eng;
    eng.start(1000, /*try_auth=*/true);
    CHECK_EQ(eng.active(), true);
    CHECK_EQ(eng.tick(1020, true).want == moto::Want::None, true);

    const moto::Action cap = eng.tick(1050, true);
    CHECK_EQ(cap.want == moto::Want::Vdm, true);
    CHECK_EQ(cap.n, 1);
    CHECK_EQ(cap.w[0], moto::kCapReq);
    CHECK_EQ(eng.awaiting(), true);

    const std::uint32_t cap_rx[3] = {moto::kCapAck, moto::kMotoMagic, 0x30363841u};
    CHECK_EQ(eng.on_vdm(cap_rx, 1080), true);
    CHECK_EQ(eng.detected(), true);
    CHECK_STR(eng.rating(), "068A");
    CHECK_EQ(eng.authed(), false);

    const moto::Action auth = eng.tick(1130, true);
    CHECK_EQ(auth.want == moto::Want::Vdm, true);
    CHECK_EQ(auth.n, 5);
    CHECK_EQ(auth.w[0], moto::kAuthReq);
    for (unsigned i = 0; i < 4; i++) CHECK_EQ(auth.w[1 + i], moto::kChallenge[i]);

    std::uint32_t digest[4] = {};
    moto::auth_digest(moto::kChallenge, digest);
    const std::uint32_t auth_rx[5] = {moto::kAuthAck, digest[0], digest[1], digest[2], digest[3]};
    CHECK_EQ(eng.on_vdm(auth_rx, 1200), true);

    const moto::Action ver = eng.tick(1250, true);
    CHECK_EQ(ver.want == moto::Want::Vdm, true);
    CHECK_EQ(ver.n, 1);
    CHECK_EQ(ver.w[0], moto::kVerifyReq);

    const std::uint32_t ver_rx[2] = {moto::kVerifyAck, 1u};
    CHECK_EQ(eng.on_vdm(ver_rx, 1280), true);
    CHECK_EQ(eng.authed(), true);

    const moto::Action caps = eng.tick(1330, true);
    CHECK_EQ(caps.want == moto::Want::GetCaps, true);
    CHECK_EQ(eng.active(), false);
    CHECK_EQ(eng.detected(), true);
    CHECK_EQ(eng.authed(), true);
}

static void test_engine_readonly_and_errors() {
    // Read-only mode stops after capacity ACK without sending Auth.
    moto::Engine ro;
    ro.start(0, /*try_auth=*/false);
    CHECK_EQ(ro.tick(50, true).w[0], moto::kCapReq);
    const std::uint32_t cap_rx[3] = {moto::kCapAck, moto::kMotoMagic, 0x31323541u};
    CHECK_EQ(ro.on_vdm(cap_rx, 80), true);
    CHECK_EQ(ro.active(), false);
    CHECK_EQ(ro.detected(), true);
    CHECK_EQ(ro.authed(), false);
    CHECK_STR(ro.rating(), "125A");

    // HMAC mismatch must NOT send Verify (0x22B80204).
    moto::Engine bad;
    bad.start(0, /*try_auth=*/true);
    (void)bad.tick(50, true);
    CHECK_EQ(bad.on_vdm(cap_rx, 80), true);
    CHECK_EQ(bad.tick(130, true).w[0], moto::kAuthReq);
    std::uint32_t digest[4] = {};
    moto::auth_digest(moto::kChallenge, digest);
    digest[3] ^= 0xFFu;
    const std::uint32_t bad_rx[5] = {moto::kAuthAck, digest[0], digest[1], digest[2], digest[3]};
    CHECK_EQ(bad.on_vdm(bad_rx, 160), true);
    CHECK_EQ(bad.active(), false);
    CHECK_EQ(bad.detected(), true);
    CHECK_EQ(bad.authed(), false);
    CHECK_EQ(bad.tick(300, true).want == moto::Want::None, true);

    // Timeout after 500 ms.
    moto::Engine to;
    to.start(0, true);
    (void)to.tick(50, true);
    CHECK_EQ(to.awaiting(), true);
    (void)to.tick(549, true);
    CHECK_EQ(to.active(), true);
    (void)to.tick(550, true);
    CHECK_EQ(to.active(), false);
    CHECK_EQ(to.detected(), false);

    // Refusal after Cap keeps detected + rating.
    moto::Engine ref;
    ref.start(0, true);
    (void)ref.tick(50, true);
    CHECK_EQ(ref.on_vdm(cap_rx, 80), true);
    CHECK_EQ(ref.tick(130, true).w[0], moto::kAuthReq);
    ref.on_refused();
    CHECK_EQ(ref.active(), false);
    CHECK_EQ(ref.detected(), true);
    CHECK_STR(ref.rating(), "125A");
    CHECK_EQ(ref.authed(), false);
}

int main() {
    test_constants_and_headers();
    test_digest_and_vectors();
    test_decode_capacity();
    test_engine_happy_path();
    test_engine_readonly_and_errors();
    return test_report("moto_auth");
}
