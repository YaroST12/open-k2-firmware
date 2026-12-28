// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The K2's serial (k2/core/device_serial.hpp): a hash of the MCU's 96-bit unique ID. Nothing stores it, so the value for one ID must
// never change between builds (the pinned vectors), and IDs of neighbouring dies, which differ in a few bits, must not collide.
#include "k2/core/device_serial.hpp"
#include "test_util.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <vector>

namespace ds = k2::device_serial;
using Uid = std::array<std::uint8_t, ds::kUidBytes>;

namespace {

Uid uid(std::uint32_t w0, std::uint32_t w1, std::uint32_t w2) {
    return std::bit_cast<Uid>(std::array<std::uint32_t, 3>{w0, w1, w2});
}
Uid flipped(Uid u, unsigned bit) {
    u[bit / 8] = static_cast<std::uint8_t>(u[bit / 8] ^ (1u << (bit % 8)));
    return u;
}
bool all_distinct(std::vector<std::uint32_t> &v) {
    std::sort(v.begin(), v.end());
    return std::adjacent_find(v.begin(), v.end()) == v.end();
}

// The values are zlib's CRC-32 of the 12 bytes: an independent reference, and the promise that a later build gives the same serial.
void test_pinned_values() {
    CHECK_EQ(ds::from_uid(uid(0x12345678, 0x9ABCDEF0, 0x07010203)), 0x4ED13138u);
    CHECK_EQ(ds::from_uid(uid(1, 0, 0)), 0xE0708A00u);
}

void test_blank_id() {
    CHECK_EQ(ds::from_uid(uid(0, 0, 0)), ds::kBlank);
    CHECK_EQ(ds::from_uid(uid(0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF)), ds::kBlank);
    CHECK_EQ(ds::kBlank, 0u);
    CHECK_COND(ds::from_uid(uid(0, 0, 1)) != ds::kBlank);
    CHECK_COND(ds::from_uid(uid(0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFE)) != ds::kBlank);
}

// The bootloader reports "20230727" on every K2: an app serial never reads that (the host tools tell the two apart by it).
void test_never_the_bootloaders_serial() {
    // the 12 bytes whose CRC-32 is 0x20230727, found by solving the CRC for the last word
    const Uid u = uid(0x11111111, 0x22222222, 0xD7BEC7D3);
    CHECK_COND(ds::from_uid(u) != ds::kBootloaderSerial);
}

void test_text() {
    CHECK_STR(ds::text(0).data(), "00000000");
    CHECK_STR(ds::text(0x4ED13138).data(), "4ED13138");
    CHECK_STR(ds::text(0xABCDEF09).data(), "ABCDEF09");
    CHECK_STR(ds::text(0xF).data(), "0000000F");
}

void test_mac() {
    const auto m = ds::mac(0x4ED13138);
    CHECK_EQ(m[0], 0x02);   // locally administered, unicast
    CHECK_EQ(m[1], 0x4B);
    CHECK_EQ(m[2], 0x4E);
    CHECK_EQ(m[3], 0xD1);
    CHECK_EQ(m[4], 0x31);
    CHECK_EQ(m[5], 0x38);
}

// Every ID one or two bits from a given one gets its own serial (CRC-32 guarantees it up to six bits at this length).
void test_few_bits_apart() {
    const Uid base = uid(0x00350041, 0x4D4B5009, 0x07203233);
    std::vector<std::uint32_t> v{ds::from_uid(base)};
    for (unsigned i = 0; i < 96; i++) {
        v.push_back(ds::from_uid(flipped(base, i)));
        for (unsigned j = i + 1; j < 96; j++) v.push_back(ds::from_uid(flipped(flipped(base, i), j)));
    }
    CHECK_EQ(v.size(), 1u + 96u + 96u * 95u / 2u);
    CHECK_EQ(all_distinct(v), true);
}

// Neighbouring dies of one lot: a wafer number and an X and Y position that count, wherever the chip maker puts them.
void test_neighbouring_dies() {
    constexpr int kWafers = 25, kSide = 64;
    for (int layout = 0; layout < 3; layout++) {
        std::vector<std::uint32_t> v;
        v.reserve(kWafers * kSide * kSide);
        std::array<unsigned, 32> ones{};
        std::array<std::array<unsigned, 16>, ds::kChars> digits{};
        unsigned long bits_x = 0, pairs = 0;
        for (int w = 1; w <= kWafers; w++) {
            for (int y = 0; y < kSide; y++) {
                std::uint32_t prev = 0;
                for (int x = 0; x < kSide; x++) {
                    std::array<std::uint32_t, 3> id{0x00350041, 0x4D4B5009, 0x07203233};
                    id[unsigned(layout)] ^= std::uint32_t(x) | std::uint32_t(y) << 8 | std::uint32_t(w) << 16;
                    const std::uint32_t s = ds::from_uid(uid(id[0], id[1], id[2]));
                    v.push_back(s);
                    for (int b = 0; b < 32; b++) ones[unsigned(b)] += (s >> b) & 1u;
                    for (unsigned d = 0; d < ds::kChars; d++) digits[d][(s >> (4 * d)) & 15u]++;
                    if (x) { bits_x += unsigned(std::popcount(s ^ prev)); pairs++; }
                    prev = s;
                }
            }
        }
        const unsigned n = unsigned(v.size());
        CHECK_EQ(all_distinct(v), true);
        const auto [lo, hi] = std::minmax_element(ones.begin(), ones.end());
        unsigned dlo = n, dhi = 0;
        for (const auto &d : digits)
            for (unsigned c : d) { dlo = std::min(dlo, c); dhi = std::max(dhi, c); }
        const double mean = double(bits_x) / double(pairs);
        std::printf("  layout %d: %u serials, bit set %.1f..%.1f %%, hex digit %.2f..%.2f %% (6.25), %.1f bits differ from the next die\n",
                    layout, n, 100.0 * *lo / n, 100.0 * *hi / n, 100.0 * dlo / n, 100.0 * dhi / n, mean);
        CHECK_COND(*lo > n * 45 / 100 && *hi < n * 55 / 100);
        CHECK_COND(dlo > n * 5 / 100 && dhi < n * 75 / 1000);
        CHECK_COND(mean > 12.0 && mean < 20.0);
    }
}

}  // namespace

int main() {
    test_pinned_values();
    test_blank_id();
    test_never_the_bootloaders_serial();
    test_text();
    test_mac();
    test_few_bits_apart();
    test_neighbouring_dies();
    return test_report("test_device_serial");
}
