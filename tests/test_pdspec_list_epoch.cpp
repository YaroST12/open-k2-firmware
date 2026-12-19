// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Source lists of one PD Spec run (k2/pdspec/list_epoch.hpp): ids, the per-PDO diff and the position map.
#include <cstdint>

#include "k2/pdspec/list_epoch.hpp"
#include "test_util.h"

using namespace k2::pdspec;

namespace {

// The Anker sequence's shape: list A has an AVS at 5, PPS at 6 and 7; list B (after the chain) has two PPS at 5 and 6.
constexpr std::uint32_t kA[kListWords] = {0x0801912C, 0x0002D12C, 0x0004B12C, 0x000640C8, 0xC1DC9064, 0xC8DC2128, 0};
constexpr std::uint32_t kB[kListWords] = {0x0801912C, 0x0002D12C, 0x0004B12C, 0x000640C8, 0xC8DC2128, 0xC1C84064, 0};

void ids_follow_the_words() {
    std::uint32_t a2[kListWords];
    for (std::size_t i = 0; i < kListWords; ++i) a2[i] = kA[i];
    CHECK_COND(list_id(kA) == list_id(a2));   // A -> B -> A returns to A's id
    CHECK_COND(list_id(kA) != list_id(kB));
    CHECK_COND(list_id(kA) != 0);
    a2[3] ^= 1;
    CHECK_COND(list_id(a2) != list_id(kA));
}

void diff_marks_each_position() {
    const std::uint16_t m = list_diff_mask(kA, kB);
    for (std::size_t i = 0; i < 4; ++i) CHECK_EQ(m >> (2 * i) & 3, unsigned(PdoDiff::Same));
    CHECK_EQ(m >> 8 & 3, unsigned(PdoDiff::Changed));
    CHECK_EQ(m >> 10 & 3, unsigned(PdoDiff::Changed));
    CHECK_EQ(m >> 12 & 3, unsigned(PdoDiff::Same));
    const std::uint32_t shorter[kListWords] = {kA[0], kA[1], kA[2], 0, 0, 0, 0};
    const std::uint16_t d = list_diff_mask(kA, shorter);
    CHECK_EQ(d >> 6 & 3, unsigned(PdoDiff::Removed));
    CHECK_EQ(list_diff_mask(shorter, kA) >> 6 & 3, unsigned(PdoDiff::Added));
    CHECK_EQ(list_diff_mask(kA, kA), 0u);
}

void map_follows_a_pdo_that_moved() {
    const PosMap m = pos_map(kA, kB);
    CHECK_EQ(m.to[1], 1);
    CHECK_EQ(m.to[4], 4);
    CHECK_EQ(m.to[5], 0);   // the AVS is gone
    CHECK_EQ(m.to[6], 5);   // the PPS that was 6th is 5th
    CHECK_EQ(m.to[7], 0);   // empty slot
    const PosMap r = pos_map(kB, kA);
    CHECK_EQ(r.to[5], 6);
    CHECK_EQ(r.to[6], 0);
}

}  // namespace

int main() {
    ids_follow_the_words();
    diff_marks_each_position();
    map_follows_a_pdo_that_moved();
    return test_report("test_pdspec_list_epoch");
}
