// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// LSB-first bit writer: the card's step and deep blocks and the QR share records (the reader: bit_reader.hpp).
#pragma once
#include <bit>
#include <cstdint>

namespace k2::report_card::detail {

static_assert(std::endian::native == std::endian::little);   // put() writes a word's bits as memory

// Appends to `p`, at most `cap` bits; a write past the end sets `over` and stops there. A byte is cleared when its first bit is
// written, so `p` may hold old data.
struct BitW {
    std::uint8_t* p;
    unsigned cap;
    unsigned pos = 0;
    bool over = false;

    // The first `n` bits of memory at `src`: a run of whole bytes or words, or the low bits of one.
    [[gnu::noinline]] void bits(const void* src, unsigned n) {
        const auto* s = static_cast<const std::uint8_t*>(src);
        for (unsigned i = 0; i < n; ++i, ++pos) {
            if (pos >= cap) { over = true; return; }
            std::uint8_t& b = p[pos >> 3];
            if (!(pos & 7u)) b = 0;
            b = static_cast<std::uint8_t>(b | (s[i >> 3] >> (i & 7u) & 1u) << (pos & 7u));
        }
    }
    [[gnu::noinline]] void put(std::uint32_t v, unsigned n) { bits(&v, n); }   // the low `n` bits of v, n up to 32
    [[gnu::noinline]] void put_max(std::uint32_t v, unsigned n) {              // v, or all ones when it needs more bits
        put(v >> n ? ~0u : v, n);
    }
    unsigned bytes() const { return (pos + 7u) / 8u; }
};

}  // namespace k2::report_card::detail
