// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Unified fast integer-only rounding helpers (half away from zero, no float, no libgcc 64-bit divmod).
#pragma once

#include <cstdint>
#include "k2/core/math_opt.hpp"

namespace k2::round {

// Unsigned division rounded half-up: (num + den / 2) / den.
// Precondition: num <= UINT32_MAX - (den >> 1) (call div_u64_to_u32 when num may approach UINT32_MAX).
constexpr std::uint32_t div_u32(std::uint32_t num, std::uint32_t den) {
    return den == 0u ? 0u : (num + (den >> 1)) / den;
}

// Overflow-safe 64-bit unsigned division rounded half-up, avoiding libgcc 64-bit divmod.
constexpr std::uint32_t div_u64_to_u32(std::uint64_t num, std::uint32_t den) {
    return den == 0u ? 0u : math::div_u64_to_u32(num + (den >> 1), den);
}

// Multiply-divide rounded half-up: round(a * b / den).
constexpr std::uint32_t mul_div_u32(std::uint32_t a, std::uint32_t b, std::uint32_t den) {
    return div_u64_to_u32(std::uint64_t{a} * b, den);
}

// Signed division rounded half away from zero (INT32_MIN-safe, positive den only).
constexpr std::int32_t div_i32(std::int32_t num, std::int32_t den) {
    if (den <= 0) return 0;
    const std::uint32_t d = static_cast<std::uint32_t>(den);
    const std::uint32_t mag = num < 0 ? (0u - static_cast<std::uint32_t>(num)) : static_cast<std::uint32_t>(num);
    const std::uint32_t q = div_u32(mag, d);
    return num < 0 ? static_cast<std::int32_t>(0u - q) : static_cast<std::int32_t>(q);
}

// Snap an unsigned value to the nearest multiple of `step` (half-up).
constexpr std::uint32_t snap_u32(std::uint32_t x, std::uint32_t step) {
    return step == 0u ? x : div_u32(x, step) * step;
}

// Unit helpers
[[gnu::noinline]] constexpr std::uint32_t mw_to_w(std::uint32_t mw) { return div_u32(mw, 1000u); }
constexpr std::uint32_t mw_to_dw(std::uint32_t mw) { return div_u32(mw, 100u); }
constexpr std::uint32_t mv_ma_to_mw(std::uint32_t mv, std::uint32_t ma) { return mul_div_u32(mv, ma, 1000u); }
constexpr std::uint32_t mv_ma_to_w(std::uint32_t mv, std::uint32_t ma) { return mul_div_u32(mv, ma, 1000000u); }
constexpr std::uint32_t mv_to_v(std::uint32_t mv) { return div_u32(mv, 1000u); }
constexpr std::uint32_t ma_to_a(std::uint32_t ma) { return div_u32(ma, 1000u); }
constexpr std::uint32_t milli_to_tenths(std::uint32_t milli) { return div_u32(milli, 100u); }
constexpr std::uint32_t milli_to_hundredths(std::uint32_t milli) { return div_u32(milli, 10u); }
constexpr std::int32_t div10_i32(std::int32_t x) { return div_i32(x, 10); }

}  // namespace k2::round
