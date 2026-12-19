// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Source lists seen during one PD Spec run (pure values): the list's id, the per-PDO diff between two lists and the position map that
// carries a PDO from the old list to the new by its own word (a charger that drops a PDO shifts the ones after it: positions alone
// cannot say which PDO a result belongs to).
#pragma once

#include <cstddef>
#include <cstdint>

namespace k2::pdspec {

inline constexpr std::size_t kListWords = 7;   // the SPR positions; EPR lists are judged on their own (epr_list_ok)

// 2 bits per position (position 1 in bits 0..1).
enum class PdoDiff : std::uint8_t { Same, Changed, Added, Removed };

// An id for a list: equal lists give equal ids (A -> B -> A returns to A's). FNV-1a over the words; 0 is never an id.
constexpr std::uint32_t list_id(const std::uint32_t (&w)[kListWords]) {
    std::uint32_t h = 2166136261u;
    for (const std::uint32_t x : w)
        for (std::size_t i = 0; i < 4; ++i) h = (h ^ (x >> (8 * i) & 0xFF)) * 16777619u;
    return h ? h : 1;
}

// How each position of the new list stands against the old one at the same position: a word that differs is Changed, a slot that was
// empty is Added, one that became empty is Removed.
constexpr std::uint16_t list_diff_mask(const std::uint32_t (&a)[kListWords], const std::uint32_t (&b)[kListWords]) {
    std::uint16_t m = 0;
    for (std::size_t i = 0; i < kListWords; ++i) {
        const PdoDiff d = a[i] == b[i] ? PdoDiff::Same : !a[i] ? PdoDiff::Added : !b[i] ? PdoDiff::Removed : PdoDiff::Changed;
        m = static_cast<std::uint16_t>(m | static_cast<unsigned>(d) << (2 * i));
    }
    return m;
}

// Old position (1-based) -> new position of the same word (0 = the PDO is gone). Each new word is taken once; at the same position first.
struct PosMap {
    std::uint8_t to[kListWords + 1] = {};   // index = old position
};
constexpr PosMap pos_map(const std::uint32_t (&a)[kListWords], const std::uint32_t (&b)[kListWords]) {
    PosMap m;
    bool used[kListWords] = {};
    for (std::size_t i = 0; i < kListWords; ++i)
        if (a[i] && a[i] == b[i]) { m.to[i + 1] = static_cast<std::uint8_t>(i + 1); used[i] = true; }
    for (std::size_t i = 0; i < kListWords; ++i) {
        if (!a[i] || m.to[i + 1]) continue;
        for (std::size_t j = 0; j < kListWords; ++j)
            if (!used[j] && b[j] == a[i]) { m.to[i + 1] = static_cast<std::uint8_t>(j + 1); used[j] = true; break; }
    }
    return m;
}

}  // namespace k2::pdspec
