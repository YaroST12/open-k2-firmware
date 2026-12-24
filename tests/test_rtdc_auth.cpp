// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for Richtek Direct Charge (RTDC, SVID 0x29CF) words and CRC-32 answer (the chain: test_vendor_auth.cpp).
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

int main() {
    test_auth_code_poly();
    return test_report("rtdc_auth");
}
