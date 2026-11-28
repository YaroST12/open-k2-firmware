// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD frame CRC against frames captured from a real source and cable (docs/captures/lenovo-c135-laptop-2026-11-03.txt).
#include <array>
#include <cstdio>

#include "k2/pd/pd_crc.hpp"

namespace {
int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)
using namespace k2::pd;
}  // namespace

int main() {
    // Control messages: header only, CRC straight from the capture.
    {
        const std::array<std::uint8_t, 4> b = {0x28, 0x13, 0xC5, 0x2F};   // SOP' GoodCRC from the cable plug, header 0x0101
        CHECK(frame_crc_ok(0x0101, b));
        CHECK(!frame_crc_ok(0x0102, b));
        const std::array<std::uint8_t, 4> g = {0xF5, 0xBB, 0x41, 0x63};   // SOP' GoodCRC to the cable, header 0x0081
        CHECK(frame_crc_ok(0x0081, g));
    }
    // One data object: the Discover Identity request, header 0x108F, VDO 0xFF00A001.
    {
        std::array<std::uint8_t, 8> b = {0x01, 0xA0, 0x00, 0xFF, 0xA4, 0x45, 0x02, 0x72};
        CHECK(frame_crc_ok(0x108F, b));
        b[1] ^= 0x10;   // a bit flipped in the data
        CHECK(!frame_crc_ok(0x108F, b));
        b[1] ^= 0x10;
        b[7] ^= 0x01;   // a bit flipped in the CRC
        CHECK(!frame_crc_ok(0x108F, b));
        CHECK(!frame_crc_ok(0x108F, std::span<const std::uint8_t>(b.data(), 3)));   // shorter than a CRC
    }
    // A frame cut short and misaligned (header says 2 objects, the bytes are the next ones): never passes by luck.
    {
        std::array<std::uint8_t, 12> junk = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC};
        CHECK(!frame_crc_ok(0x2161, junk));
    }
    std::printf("test_pd_crc: %s\n", g_fail ? "FAIL" : "ok");
    return g_fail ? 1 : 0;
}
