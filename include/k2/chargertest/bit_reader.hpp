// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// LSB-first bit reader shared by the report card's Steps and Deep blobs (one copy of get() in the image).
#pragma once
#include <cstdint>

namespace k2::report_card::detail {

// Reads over `nbits` bits; reading past the end sets `bad` and gives 0.
struct BitR {
    const std::uint8_t* p;
    unsigned nbits, pos = 0;
    bool bad = false;
    std::uint32_t get(unsigned n) {
        if (pos + n > nbits) { bad = true; pos = nbits; return 0; }
        std::uint32_t v = 0;
        for (unsigned i = 0; i < n; ++i, ++pos) v |= std::uint32_t(p[pos >> 3] >> (pos & 7u) & 1u) << i;
        return v;
    }
    std::uint32_t get32() { const std::uint32_t lo = get(16); return lo | get(16) << 16; }
    int get_signed(unsigned n) {
        const int v = int(get(n));
        return v & (1 << (n - 1)) ? v - (1 << n) : v;
    }
    // Steps over a field of any width (get() holds at most 32 bits; the SVOOC part is 37).
    [[gnu::noinline]] void skip(unsigned n) {
        if (pos + n > nbits) { bad = true; pos = nbits; return; }
        pos += n;
    }
};

}  // namespace k2::report_card::detail
