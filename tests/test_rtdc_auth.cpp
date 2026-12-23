// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for Richtek Direct Charge (RTDC, SVID 0x29CF) mutual CRC-32 auth sequencer.
#include <cstdint>

#include "k2/pd/rtdc_auth.hpp"
#include "test_util.h"

using namespace k2::pd;

namespace {

constexpr std::uint32_t std_crc32_bit_by_bit(std::uint32_t data) {
    constexpr std::uint32_t kEthPoly = 0x04C11DB7u;
    std::uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < 32; i++) {
        const std::uint32_t newbit = ((crc >> 31) ^ ((data >> i) & 1u)) & 1u;
        crc = ((crc << 1) | newbit) ^ (newbit ? kEthPoly : 0u);
    }
    const std::uint32_t v = ~crc;
    std::uint32_t ret = 0;
    for (int i = 0; i < 32; i++) ret |= ((v >> i) & 1u) << (31 - i);
    return ret;
}

}  // namespace

static void test_auth_code_poly() {
    CHECK_EQ(rtdc::kPoly, 0x04C11DB6u);
    CHECK_EQ(rtdc::is_pd3_rx_hdr(0x29CF8050u), true);
    CHECK_EQ(rtdc::is_pd3_rx_hdr(0x29CFA150u), true);
    CHECK_EQ(rtdc::is_pd3_rx_hdr(0x29CF8010u), false);
    CHECK_EQ(rtdc::is_pd3_rx_hdr(0x22B88050u), false);
    // Must differ from standard Ethernet CRC-32 poly 0x04C11DB7.
    CHECK_EQ(rtdc::auth_code(0x12345678u) != std_crc32_bit_by_bit(0x12345678u), true);
    CHECK_EQ(rtdc::auth_code(rtdc::round1_input(rtdc::kRn0, rtdc::kRn1)) !=
                 std_crc32_bit_by_bit(rtdc::round1_input(rtdc::kRn0, rtdc::kRn1)),
             true);
    CHECK_EQ(rtdc::round1_input(0xAAAA1234u, 0x5678BBBBu), 0x56781234u);
}

static void test_pd3_full_mutual_auth() {
    rtdc::Engine eng;
    eng.start(/*rev=*/2, 100);
    CHECK_EQ(eng.active(), true);
    CHECK_EQ(eng.pd3_mode(), true);

    const rtdc::Action dm = eng.tick(150, true);
    CHECK_EQ(dm.want == rtdc::Want::Vdm, true);
    CHECK_EQ(dm.n, 1);
    CHECK_EQ(dm.w[0], 0x29CFA003u);

    const std::uint32_t dm_rx[2] = {0x29CFA043u, rtdc::kModeVal};
    CHECK_EQ(eng.on_vdm(dm_rx, 170), true);
    CHECK_EQ(eng.detected(), true);

    const rtdc::Action em = eng.tick(220, true);
    CHECK_EQ(em.want == rtdc::Want::Vdm, true);
    CHECK_EQ(em.w[0], 0x29CFA104u);

    const std::uint32_t em_rx[1] = {0x29CFA144u};
    CHECK_EQ(eng.on_vdm(em_rx, 240), true);

    const rtdc::Action r1 = eng.tick(290, true);
    CHECK_EQ(r1.want == rtdc::Want::Vdm, true);
    CHECK_EQ(r1.n, 3);
    CHECK_EQ(r1.w[0], rtdc::kPd3TxHdr);

    constexpr std::uint32_t kAdapterRn = 0xCAFEBABEu;
    const std::uint32_t r1_rx[3] = {0x29CF8050u, rtdc::auth_code(rtdc::round1_input(rtdc::kRn0, rtdc::kRn1)), kAdapterRn};
    CHECK_EQ(eng.on_vdm(r1_rx, 310), true);

    const rtdc::Action r2 = eng.tick(360, true);
    CHECK_EQ(r2.want == rtdc::Want::Vdm, true);
    CHECK_EQ(r2.n, 3);
    CHECK_EQ(r2.w[0], rtdc::kPd3TxHdr);
    CHECK_EQ(r2.w[1], rtdc::auth_code(kAdapterRn));

    const std::uint32_t r2_rx[2] = {0x29CF8050u, rtdc::kUnlockOk};
    CHECK_EQ(eng.on_vdm(r2_rx, 390), true);
    CHECK_EQ(eng.authed(), true);

    const rtdc::Action caps = eng.tick(440, true);
    CHECK_EQ(caps.want == rtdc::Want::GetCaps, true);
    CHECK_EQ(eng.active(), false);
}

static void test_pd2_full_mutual_auth() {
    rtdc::Engine eng;
    eng.start(/*rev=*/1, 0);
    CHECK_EQ(eng.pd3_mode(), false);

    CHECK_EQ(eng.tick(50, true).w[0], 0x29CF8003u);
    const std::uint32_t dm_rx[2] = {0x29CF8043u, rtdc::kModeVal};
    CHECK_EQ(eng.on_vdm(dm_rx, 70), true);

    CHECK_EQ(eng.tick(120, true).w[0], 0x29CF8104u);
    const std::uint32_t em_rx[1] = {0x29CF8144u};
    CHECK_EQ(eng.on_vdm(em_rx, 140), true);

    const rtdc::Action r1 = eng.tick(190, true);
    CHECK_EQ(r1.w[0], rtdc::kPd2TxHdr);
    const std::uint32_t r1_rx[3] = {rtdc::kPd2RxHdr, rtdc::auth_code(rtdc::round1_input(rtdc::kRn0, rtdc::kRn1)), 0x11223344u};
    CHECK_EQ(eng.on_vdm(r1_rx, 210), true);

    const rtdc::Action r2 = eng.tick(260, true);
    CHECK_EQ(r2.w[0], rtdc::kPd2TxHdr);
    CHECK_EQ(r2.w[1], rtdc::auth_code(0x11223344u));
    const std::uint32_t r2_rx[2] = {rtdc::kPd2RxHdr, rtdc::kUnlockOk};
    CHECK_EQ(eng.on_vdm(r2_rx, 280), true);
    CHECK_EQ(eng.authed(), true);
    CHECK_EQ(eng.tick(330, true).want == rtdc::Want::GetCaps, true);
}

static void test_pd3_fallback_to_pd2_on_nak() {
    rtdc::Engine eng;
    eng.start(/*rev=*/2, 0);
    (void)eng.tick(50, true);
    const std::uint32_t dm_rx[2] = {0x29CFA043u, rtdc::kModeVal};
    CHECK_EQ(eng.on_vdm(dm_rx, 70), true);
    (void)eng.tick(120, true);
    const std::uint32_t em_rx[1] = {0x29CFA144u};
    CHECK_EQ(eng.on_vdm(em_rx, 140), true);

    // Round 1 PD3 gets NAK -> falls back to PD2 header once.
    CHECK_EQ(eng.tick(190, true).w[0], rtdc::kPd3TxHdr);
    const std::uint32_t nak[1] = {0x29CFA090u};  // structured NAK, cmd 0x10
    CHECK_EQ(eng.on_vdm(nak, 210), true);
    CHECK_EQ(eng.active(), true);
    CHECK_EQ(eng.pd3_mode(), false);

    CHECK_EQ(eng.tick(260, true).w[0], rtdc::kPd2TxHdr);
    const std::uint32_t r1_rx[3] = {rtdc::kPd2RxHdr, rtdc::auth_code(rtdc::round1_input(rtdc::kRn0, rtdc::kRn1)), 0xDEADBEEFu};
    CHECK_EQ(eng.on_vdm(r1_rx, 280), true);
    CHECK_EQ(eng.tick(330, true).w[0], rtdc::kPd2TxHdr);
    const std::uint32_t r2_rx[2] = {rtdc::kPd2RxHdr, rtdc::kUnlockOk};
    CHECK_EQ(eng.on_vdm(r2_rx, 350), true);
    CHECK_EQ(eng.authed(), true);
}

static void test_failure_paths() {
    // Wrong mode list stops cleanly.
    rtdc::Engine m;
    m.start(2, 0);
    (void)m.tick(50, true);
    const std::uint32_t bad_dm[2] = {0x29CFA043u, 0x02u};
    CHECK_EQ(m.on_vdm(bad_dm, 70), true);
    CHECK_EQ(m.active(), false);
    CHECK_EQ(m.detected(), false);

    // Wrong Round 1 auth code stops cleanly.
    rtdc::Engine b;
    b.start(2, 0);
    (void)b.tick(50, true);
    const std::uint32_t dm_rx[2] = {0x29CFA043u, rtdc::kModeVal};
    CHECK_EQ(b.on_vdm(dm_rx, 70), true);
    (void)b.tick(120, true);
    const std::uint32_t em_rx[1] = {0x29CFA144u};
    CHECK_EQ(b.on_vdm(em_rx, 140), true);
    (void)b.tick(190, true);
    const std::uint32_t bad_r1[3] = {0x29CF8050u, 0x00000000u, 0x11111111u};
    CHECK_EQ(b.on_vdm(bad_r1, 210), true);
    CHECK_EQ(b.active(), false);
    CHECK_EQ(b.detected(), true);
    CHECK_EQ(b.authed(), false);

    // Timeout after 300 ms.
    rtdc::Engine to;
    to.start(2, 0);
    (void)to.tick(50, true);
    (void)to.tick(349, true);
    CHECK_EQ(to.active(), true);
    (void)to.tick(350, true);
    CHECK_EQ(to.active(), false);
}

int main() {
    test_auth_code_poly();
    test_pd3_full_mutual_auth();
    test_pd2_full_mutual_auth();
    test_pd3_fallback_to_pd2_on_nak();
    test_failure_paths();
    return test_report("rtdc_auth");
}
