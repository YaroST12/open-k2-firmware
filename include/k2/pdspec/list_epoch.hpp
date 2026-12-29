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

// What the lists of one PD Spec group have judged so far (a group = the runs a list change splits one START into, and the cable
// presentations after it). Kept by the caller between the runs; the engine reads it to leave out what an earlier list already judged
// and writes it as items finish. Everything is keyed by the PDO's own word, so a PDO that moved position is still the one judged.
struct Judged {
    static constexpr std::size_t kWords = 12, kWins = 8, kLists = 6;
    static constexpr std::uint8_t kMaxFresh = 2;    // lists never seen before that one pass may meet (the re-plan cap)
    static constexpr std::uint8_t kMaxEvents = 6;   // list changes of one pass, new lists or not
    std::uint32_t word[kWords] = {};                // fixed PDO words whose transitions were walked
    std::uint16_t pair[kWords] = {};                // bit j of pair[i]: the transition word i -> word j was measured
    std::uint32_t win[kWins] = {};                  // programmable (APDO) words whose window was swept
    std::uint32_t list[kLists] = {};                // list ids met, in order
    std::uint32_t ka[2] = {};                       // the PPS timeout's level word, the EPR timeout's
    std::uint8_t n_word = 0, n_win = 0, n_list = 0;
    std::uint8_t fresh = 0, events = 0;             // this pass: new lists met, changes seen
    std::uint8_t fams = 0;                          // single-item families judged (1 << Family)
    std::uint8_t lpass[kLists] = {};                // the presentation pass each list ran in
    std::uint8_t ran = 0;                           // bit i: a run ended on list[i] (its own card holds that run: a return to it starts clean)
    bool limit = false;                             // the cable limit stage ran (once a group, whatever the list)
    std::uint8_t seg = 0, pass = 0;                 // the segment (a run a list change ended) and the cable presentation the group is at

    constexpr int index(std::uint32_t w) const {
        for (std::size_t i = 0; i < n_word; ++i) if (word[i] == w) return static_cast<int>(i);
        return -1;
    }
    constexpr bool pair_done(std::uint32_t a, std::uint32_t b) const {
        const int i = index(a), j = index(b);
        return i >= 0 && j >= 0 && (pair[i] >> j & 1);
    }
    // false when the tables are full: the pair is then measured again in a later list (never wrong, only slower).
    constexpr bool mark_pair(std::uint32_t a, std::uint32_t b) {
        int i = index(a), j = index(b);
        if (i < 0 && n_word < kWords) { word[n_word] = a; i = n_word++; }
        if (j < 0 && n_word < kWords) { word[n_word] = b; j = n_word++; }
        if (i < 0 || j < 0) return false;
        pair[i] = static_cast<std::uint16_t>(pair[i] | 1u << j);
        return true;
    }
    constexpr bool win_done(std::uint32_t w) const {
        for (std::size_t i = 0; i < n_win; ++i) if (win[i] == w) return true;
        return false;
    }
    constexpr void mark_win(std::uint32_t w) {
        if (!win_done(w) && n_win < kWins) win[n_win++] = w;
    }
    constexpr bool known(std::uint32_t id) const {
        for (std::size_t i = 0; i < n_list; ++i) if (list[i] == id) return true;
        return false;
    }
    // The list a pass starts on (not a change): remembered, never counted.
    constexpr void start_list(std::uint32_t id) {
        if (!known(id) && n_list < kLists) list[n_list++] = id;
    }
    // A change to list id: false = the pass has seen too much (a new list past the cap, or too many changes in all): the caller stops.
    constexpr bool change(std::uint32_t id) {
        if (events >= kMaxEvents) return false;
        ++events;
        if (known(id)) return true;
        if (fresh >= kMaxFresh) return false;
        ++fresh;
        if (n_list < kLists) list[n_list++] = id;
        return true;
    }
    constexpr bool ran_list(std::uint32_t id) const {
        for (std::size_t i = 0; i < n_list; ++i) if (list[i] == id) return (ran >> i & 1) != 0;
        return false;
    }
    constexpr void mark_ran(std::uint32_t id) {
        for (std::size_t i = 0; i < n_list; ++i) if (list[i] == id) { ran = static_cast<std::uint8_t>(ran | 1u << i); lpass[i] = pass; }
    }
    // The list was judged by an earlier presentation: this pass has nothing to add on it ("same as list N").
    constexpr bool ran_earlier(std::uint32_t id) const {
        for (std::size_t i = 0; i < n_list; ++i) if (list[i] == id) return (ran >> i & 1) != 0 && lpass[i] < pass;
        return false;
    }
    constexpr int list_no(std::uint32_t id) const {   // 1-based place in the START's lists, 0 = unknown
        for (std::size_t i = 0; i < n_list; ++i) if (list[i] == id) return static_cast<int>(i) + 1;
        return 0;
    }
    // A list that ran before is judged whole again: its card's run is replaced by this one, so it must hold everything of the list.
    constexpr void forget() {
        for (std::size_t i = 0; i < kWords; ++i) { word[i] = 0; pair[i] = 0; }
        for (std::size_t i = 0; i < kWins; ++i) win[i] = 0;
        ka[0] = ka[1] = 0;
        n_word = n_win = 0;
        fams = 0;
    }
    constexpr void begin_pass() { fresh = events = 0; }
    constexpr void reset() { *this = Judged{}; }
};

}  // namespace k2::pdspec
