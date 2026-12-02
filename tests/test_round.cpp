// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "test_util.h"
#include "k2/core/round.hpp"
#include <climits>

using namespace k2;

// Compile-time constexpr checks
static_assert(round::mw_to_w(0u) == 0u);
static_assert(round::mw_to_w(499u) == 0u);
static_assert(round::mw_to_w(500u) == 1u);
static_assert(round::mw_to_w(49499u) == 49u);
static_assert(round::mw_to_w(49500u) == 50u);
static_assert(round::mw_to_w(49950u) == 50u);
static_assert(round::mw_to_dw(9940u) == 99u);
static_assert(round::mw_to_dw(9950u) == 100u);
static_assert(round::mv_ma_to_w(11000u, 4500u) == 50u);
static_assert(round::mv_ma_to_w(15000u, 3330u) == 50u);
static_assert(round::mv_ma_to_w(20000u, 2475u) == 50u);
static_assert(round::mv_ma_to_w(20000u, 2474u) == 49u);
static_assert(round::mv_ma_to_w(48000u, 5000u) == 240u);
static_assert(round::mul_div_u32(85000u, 54000u, 1000u) == 4590000u);
static_assert(round::div_i32(-5, 10) == -1);
static_assert(round::div_i32(-4, 10) == 0);
static_assert(round::div_i32(INT32_MIN, 10) == -214748365);
static_assert(round::snap_u32(149u, 100u) == 100u);
static_assert(round::snap_u32(150u, 100u) == 200u);
static_assert(round::div_u32(100u, 0u) == 0u);
static_assert(round::div_u64_to_u32(100ull, 0u) == 0u);
static_assert(round::div_i32(100, 0) == 0);
static_assert(round::div_i32(100, -5) == 0);
static_assert(round::snap_u32(123u, 0u) == 123u);

int main() {
    // Power / wattage rounding boundaries
    CHECK_EQ(round::mw_to_w(0u), 0u);
    CHECK_EQ(round::mw_to_w(499u), 0u);
    CHECK_EQ(round::mw_to_w(500u), 1u);
    CHECK_EQ(round::mw_to_w(49499u), 49u);
    CHECK_EQ(round::mw_to_w(49500u), 50u);
    CHECK_EQ(round::mw_to_w(49950u), 50u);

    CHECK_EQ(round::mw_to_dw(9940u), 99u);
    CHECK_EQ(round::mw_to_dw(9950u), 100u);

    // mv * ma -> mW / W
    CHECK_EQ(round::mv_ma_to_mw(5000u, 3000u), 15000u);
    CHECK_EQ(round::mv_ma_to_mw(9001u, 1667u), 15005u);
    CHECK_EQ(round::mv_ma_to_w(11000u, 4500u), 50u);
    CHECK_EQ(round::mv_ma_to_w(15000u, 3330u), 50u);
    CHECK_EQ(round::mv_ma_to_w(20000u, 2475u), 50u);
    CHECK_EQ(round::mv_ma_to_w(20000u, 2474u), 49u);
    CHECK_EQ(round::mv_ma_to_w(48000u, 5000u), 240u);

    // 64-bit overflow-safe range
    CHECK_EQ(round::mul_div_u32(85000u, 54000u, 1000u), 4590000u);
    CHECK_EQ(round::div_u64_to_u32(0xFFFFFFFFull, 1000u), 4294967u);
    CHECK_EQ(round::div_u64_to_u32(0x100000000ull, 1000u), 4294967u);

    // Signed division (half away from zero)
    CHECK_EQ(round::div_i32(5, 10), 1);
    CHECK_EQ(round::div_i32(4, 10), 0);
    CHECK_EQ(round::div_i32(-5, 10), -1);
    CHECK_EQ(round::div_i32(-4, 10), 0);
    CHECK_EQ(round::div10_i32(-15), -2);
    CHECK_EQ(round::div_i32(INT32_MIN, 10), -214748365);

    // Voltage, current, tenths, hundredths, snap
    CHECK_EQ(round::mv_to_v(9499u), 9u);
    CHECK_EQ(round::mv_to_v(9500u), 10u);
    CHECK_EQ(round::ma_to_a(2499u), 2u);
    CHECK_EQ(round::ma_to_a(2500u), 3u);
    CHECK_EQ(round::milli_to_tenths(949u), 9u);
    CHECK_EQ(round::milli_to_tenths(950u), 10u);
    CHECK_EQ(round::milli_to_hundredths(94u), 9u);
    CHECK_EQ(round::milli_to_hundredths(95u), 10u);
    CHECK_EQ(round::snap_u32(149u, 100u), 100u);
    CHECK_EQ(round::snap_u32(150u, 100u), 200u);

    // Zero divisor / step guards
    CHECK_EQ(round::div_u32(100u, 0u), 0u);
    CHECK_EQ(round::div_u64_to_u32(100ull, 0u), 0u);
    CHECK_EQ(round::div_i32(100, 0), 0);
    CHECK_EQ(round::div_i32(100, -1), 0);
    CHECK_EQ(round::snap_u32(77u, 0u), 77u);

    return test_report("test_round");
}
