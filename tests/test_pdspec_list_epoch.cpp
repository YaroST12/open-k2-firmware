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

void judged_keeps_pairs_by_word() {
    Judged j;
    CHECK_COND(!j.pair_done(kA[0], kA[1]));
    CHECK_COND(j.mark_pair(kA[0], kA[1]));
    CHECK_COND(j.pair_done(kA[0], kA[1]));
    CHECK_COND(!j.pair_done(kA[1], kA[0]));   // ordered
    CHECK_COND(!j.pair_done(kA[0], kA[2]));
    j.mark_win(kA[4]);
    CHECK_COND(j.win_done(kA[4]));
    CHECK_COND(!j.win_done(kB[5]));
    for (std::uint32_t w = 1; w < 40; ++w) j.mark_pair(w, w + 100);   // full tables: false, never a wrong "done"
    CHECK_COND(j.n_word <= Judged::kWords);
}

void judged_counts_only_new_lists() {
    Judged j;
    const std::uint32_t a = list_id(kA), b = list_id(kB);
    std::uint32_t c3[kListWords];
    for (std::size_t i = 0; i < kListWords; ++i) c3[i] = kA[i];
    c3[3] ^= 0x100;
    std::uint32_t d4[kListWords];
    for (std::size_t i = 0; i < kListWords; ++i) d4[i] = kA[i];
    d4[2] ^= 0x100;
    j.start_list(a);
    CHECK_COND(j.change(b));                   // new: 1
    CHECK_COND(j.change(a));                   // A -> B -> A: known, free
    CHECK_COND(j.change(b));
    CHECK_EQ(j.fresh, 1);
    CHECK_COND(j.change(list_id(c3)));         // new: 2
    CHECK_COND(!j.change(list_id(d4)));        // a third never-seen list: the pass stops
    j.begin_pass();
    CHECK_EQ(j.events, 0);
    CHECK_COND(j.known(a) && j.known(b));      // the ids stay across passes
    Judged f;                                  // a flapping charger between two known lists ends at the hard cap
    f.start_list(a);
    f.change(b);
    unsigned n = 1;
    while (f.change(n & 1 ? a : b)) ++n;
    CHECK_EQ(n, unsigned(Judged::kMaxEvents));
}

void judged_forgets_a_list_that_ran() {
    Judged j;
    const std::uint32_t a = list_id(kA), b = list_id(kB);
    j.start_list(a);
    j.mark_pair(kA[0], kA[1]);
    j.mark_win(kA[4]);
    CHECK_COND(!j.ran_list(a));
    j.mark_ran(a);
    CHECK_COND(j.ran_list(a) && !j.ran_list(b));
    j.forget();
    CHECK_COND(!j.pair_done(kA[0], kA[1]) && !j.win_done(kA[4]));
    CHECK_COND(j.known(a) && j.ran_list(a));   // the ids and what ran stay: only the done-sets go
}

}  // namespace

int main() {
    judged_forgets_a_list_that_ran();
    judged_keeps_pairs_by_word();
    judged_counts_only_new_lists();
    ids_follow_the_words();
    diff_marks_each_position();
    map_follows_a_pdo_that_moved();
    return test_report("test_pdspec_list_epoch");
}
