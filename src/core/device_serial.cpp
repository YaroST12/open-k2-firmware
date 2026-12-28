// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/device_serial.hpp"

#include "k2/ui/qrshare.hpp"   // crc32, the tree's zlib CRC

namespace k2::device_serial {

std::uint32_t from_uid(std::span<const std::uint8_t, kUidBytes> uid) {
    unsigned any = 0, all = 0xFF;
    for (const std::uint8_t b : uid) {
        any |= b;
        all &= b;
    }
    if (any == 0 || all == 0xFF) return kBlank;
    const std::uint32_t h = qrshare::crc32(uid);
    return h == kBootloaderSerial ? h ^ 1u : h;
}

std::array<char, kChars + 1> text(std::uint32_t serial) {
    std::array<char, kChars + 1> out{};
    for (std::size_t i = kChars; i-- > 0; serial >>= 4) {
        const unsigned d = serial & 15u;
        out[i] = char(d < 10 ? '0' + d : 'A' + d - 10);
    }
    return out;
}

}  // namespace k2::device_serial
