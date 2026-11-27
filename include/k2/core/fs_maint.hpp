// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// fs check and fs scrub over the volume and its two packed stores (cards /rc, saved cables /emk): the remote and shell
// ops (Cmd::Store kStoreCheck / kStoreScrub). Pure over an Fs and two Stores, so the host tests run the same code.
#pragma once
#include <cstdint>
#include <span>

#include "k2/core/fs.hpp"
#include "k2/core/packstore.hpp"

namespace k2::fsmaint {

struct StoreCheck {
    std::uint8_t files = 0, bad = 0, blocks = 0;   // bad: records whose CRC fails or that run past their file
    std::uint16_t records = 0;
};
struct Check {
    bool ok = false;        // the volume is mounted and its tree walked
    bool floor_ok = false;  // one more block still leaves fs::kJournalFloor free
    std::uint16_t used = 0, total = 0;
    StoreCheck card, emk;
};
struct Scrub {
    bool ok = false;        // both repacks and the free-block scrub finished without an error
    std::uint16_t erased = 0;   // dirty free blocks erased
    std::uint8_t merged = 0, dups = 0, tmps = 0;   // over both stores
    std::uint16_t used = 0, total = 0;             // after
};

namespace detail {
constexpr std::uint8_t u8(unsigned v) { return static_cast<std::uint8_t>(v > 0xFF ? 0xFF : v); }
constexpr std::uint16_t u16(std::uint32_t v) { return static_cast<std::uint16_t>(v > 0xFFFF ? 0xFFFF : v); }
inline StoreCheck store(const packstore::Store& s, std::span<std::uint8_t> work) {
    const packstore::Stats st = s.stats(work);
    return {u8(st.files), u8(st.bad), u8(st.blocks), u16(st.records)};
}
}  // namespace detail

// Read-only (a used_blocks() walk at most).
inline Check check(fs::Fs& f, const packstore::Store& card, const packstore::Store& emk, std::span<std::uint8_t> work) {
    Check c;
    if (!f.ready()) return c;
    const std::uint32_t used = f.used_blocks();
    c.ok = used != ~0u;
    c.used = detail::u16(c.ok ? used : 0);
    c.total = detail::u16(f.block_count());
    c.floor_ok = f.keeps_floor();
    c.card = detail::store(card, work);
    c.emk = detail::store(emk, work);
    return c;
}

// Repacks the packed stores (merges files while two fit one, drops stale copies and .tmp leftovers), then erases the dirty
// free blocks. Writes flash: the caller keeps it off a running test.
inline Scrub scrub(fs::Fs& f, packstore::Store& card, packstore::Store& emk, std::span<std::uint8_t> work,
                   packstore::Store* twin = nullptr) {
    Scrub s;
    if (!f.ready()) return s;
    bool ok = true;
    for (packstore::Store* st : {&card, &emk, twin}) {
        if (!st) continue;
        const packstore::Scrub r = st->scrub(work);
        ok = ok && r.err == packstore::Err::Ok;
        s.merged = detail::u8(s.merged + r.merged);
        s.dups = detail::u8(s.dups + r.dups);
        s.tmps = detail::u8(s.tmps + r.tmps);
    }
    std::uint32_t erased = 0;
    ok = f.scrub_free_blocks(erased) == fs::Err::Ok && ok;
    s.erased = detail::u16(erased);
    const std::uint32_t used = f.used_blocks();
    s.ok = ok && used != ~0u;
    s.used = detail::u16(used == ~0u ? 0 : used);
    s.total = detail::u16(f.block_count());
    return s;
}

}  // namespace k2::fsmaint
