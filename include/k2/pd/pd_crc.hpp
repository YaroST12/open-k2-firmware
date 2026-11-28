// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD frame check sequence: CRC-32 (the Ethernet one, zlib's) over the two header bytes and the data objects, little endian,
// stored little endian after them. The FUSB302 keeps those four bytes at the end of every frame it puts in the RX FIFO, so a frame
// read out before its last byte arrived (or hit by noise) fails here instead of decoding to PDOs no source can offer. Bitwise: a frame
// is at most 34 bytes and this runs once per received frame.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace k2::pd {

constexpr std::uint32_t crc32_step(std::uint32_t c, std::uint8_t b) {
    c ^= b;
    for (int i = 0; i < 8; i++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    return c;
}

// `body` is the data objects followed by the four CRC bytes, as the FIFO delivers them (size 4 + 4 * num_do).
constexpr bool frame_crc_ok(std::uint16_t header, std::span<const std::uint8_t> body) {
    if (body.size() < 4) return false;
    const std::size_t n = body.size() - 4;
    std::uint32_t c = 0xFFFFFFFFu;
    c = crc32_step(c, std::uint8_t(header));
    c = crc32_step(c, std::uint8_t(header >> 8));
    for (std::size_t i = 0; i < n; i++) c = crc32_step(c, body[i]);
    c = ~c;
    const std::uint32_t got = std::uint32_t(body[n]) | std::uint32_t(body[n + 1]) << 8 | std::uint32_t(body[n + 2]) << 16 | std::uint32_t(body[n + 3]) << 24;
    return c == got;
}

}  // namespace k2::pd
