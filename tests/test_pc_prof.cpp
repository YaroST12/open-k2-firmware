// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The K2_PCPROF=1 PC sampler's ring and sample words (include/k2/core/pc_prof.hpp): windows append, the main loop drains
// eight words a line, a full ring counts what it drops.
#include "k2/core/pc_prof.hpp"
#include "test_util.h"

using namespace k2::pcprof;

static void test_words() {
    CHECK_EQ(word(true, 0x0809ABCDu, 0), 0x9ABCDu);
    CHECK_EQ(word(false, 0x0809ABCDu, 37), kIsr | 37u);
}

static void test_drain_in_lines_then_empty() {
    Ring<16> r;
    r.push(kMark | 1u);
    for (std::uint32_t i = 1; i <= 9; ++i) r.push(i);
    std::array<std::uint32_t, kPerLine> w{};
    std::uint16_t at = 99;
    CHECK_COND(r.next(w, at));
    CHECK_EQ(at, 0u);
    CHECK_EQ(w[0], kMark | 1u);
    CHECK_EQ(w[7], 7u);
    CHECK_COND(r.next(w, at));
    CHECK_EQ(at, 8u);
    CHECK_EQ(w[0], 8u);
    CHECK_EQ(w[1], 9u);
    CHECK_EQ(w[2], 0u);   // past the end: 0 (offset 0 is the vector table, never a sample)
    CHECK_COND(!r.next(w, at));
    CHECK_EQ(r.n, 0u);
    r.push(5);   // emptied: the next window starts at index 0
    CHECK_COND(r.next(w, at));
    CHECK_EQ(at, 0u);
    CHECK_EQ(w[0], 5u);
}

static void test_full_ring_counts_drops() {
    Ring<4> r;
    for (std::uint32_t i = 1; i <= 6; ++i) r.push(i);
    CHECK_EQ(r.n, 4u);
    CHECK_EQ(r.dropped, 2u);
}

int main() {
    test_words();
    test_drain_in_lines_then_empty();
    test_full_ring_counts_drops();
    return test_report("test_pc_prof");
}
