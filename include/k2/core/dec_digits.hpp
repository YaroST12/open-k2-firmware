// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The one integer-to-decimal loop of the small text writers.
#pragma once
#include <cstdint>

namespace k2 {

inline constexpr unsigned kDecDigits = 10;   // of a 32-bit number

// Writes the digits of v into t (kDecDigits long), the last one first; returns their count (0 is one digit).
[[gnu::noinline]] constexpr unsigned dec_digits(char* t, std::uint32_t v) {
    unsigned n = 0;
    do { t[n++] = static_cast<char>('0' + v % 10); v /= 10; } while (v);
    return n;
}

// Four upper-case hex digits of v at t.
[[gnu::noinline]] constexpr void hex4(char* t, std::uint16_t v) {
    for (int k = 0; k < 4; k++) t[k] = "0123456789ABCDEF"[(v >> (12 - 4 * k)) & 0xF];   // k2-plain: indexed digits
}

}  // namespace k2
