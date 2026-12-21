// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Little-endian fields at any byte address, for the saved-file codecs. The Cortex-M4 loads and stores them unaligned in one
// instruction, which the compiler only does for a memcpy: the byte-by-byte forms cost a call or four stores each.
#pragma once
#include <bit>
#include <cstdint>

namespace k2::le {
static_assert(std::endian::native == std::endian::little);
inline void put16(std::uint8_t* p, std::uint32_t v) { __builtin_memcpy(p, &v, 2); }
inline void put32(std::uint8_t* p, std::uint32_t v) { __builtin_memcpy(p, &v, 4); }
inline std::uint16_t get16(const std::uint8_t* p) { std::uint16_t v; __builtin_memcpy(&v, p, 2); return v; }
inline std::uint32_t get32(const std::uint8_t* p) { std::uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
}  // namespace k2::le
