// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Growing the littlefs volume from flash::kFsBlocks (66) to flash::kFsVolumeBlocks (105) into the run
// 0x080E4000..0x080FF7FF (k2/drivers/flash.hpp), only on proof. The rest of the run (blocks 105..120) holds the debug ring
// (k2/core/ringlog.hpp). A run sector passes the proof when it reads blank or carries a valid ring header of ours: the
// debug ring's ('B') in its range, or, for grow() and reclaim(), the old report-card ring's ('C', kOldCardRingBase, 22
// sectors) of the layouts before the base moved. Pure sequence over k2::fs::Fs and a small environment, host-tested on a
// RAM disk with power cuts (tests/test_fs_grow.cpp); the real environment is in src/drivers/fs_flash.cpp.
//
// mount(): mounts a volume of either size; a grown one opens the run. When nothing mounts (a blank part, or an older
// layout whose superblock now lies under the application), the format takes 105 blocks only if every run sector is blank
// or a debug-ring sector (the run opened first; old cards block it, they would be overwritten), and writes the legacy
// marker. Otherwise the format takes 66 blocks.
//
// grow(), once per boot after the legacy wipe (k2::fs::wipe_legacy) and again once the old cards moved:
//   1. the volume already has 105 blocks: open the run, drop a leftover intent, done (AlreadyGrown)
//   2. no legacy marker: the run may still hold our old raw stores, wait for the wipe (LegacyPending)
//   3. no intent yet: every run sector must pass the proof, else stop and name the first that does not (NotBlank); old
//      cards in the run wait for their move into /rc (CardsPending); then commit the intent file /.grow
//   4. open the run, erase the old card-ring sectors, grow (one superblock commit), remove the intent (Grown)
// A power cut after the intent resumes at 4 without asking the run again: the only writes there since the proof were ours.
#pragma once
#include <concepts>
#include <cstdint>

#include "k2/core/fs.hpp"
#include "k2/core/ringlog.hpp"
#include "k2/drivers/flash.hpp"

namespace k2::fsgrow {

inline constexpr char kLegacyMarker[] = "/.legacy";   // k2::fs::wipe_legacy() has run // k2-plain: fs path
inline constexpr char kIntent[] = "/.grow";           // the run was proven blank and the grow is under way // k2-plain: fs path

// bool blank(sector address): the whole 2 KB sector reads 0xFF. void open_run(): the flash guard lets the volume write
// the run from now on (flash::open_fs_run on the device). view(addr): the mapped bytes (a sector header). bool
// erase(addr): the guarded sector erase (the run must be open).
template <class E>
concept Env = requires(E& e, std::uint32_t addr) {
    { e.blank(addr) } -> std::same_as<bool>;
    e.open_run();
    { e.view(addr) } -> std::same_as<const std::uint8_t*>;
    { e.erase(addr) } -> std::same_as<bool>;
};

constexpr bool old_card_sector(std::uint32_t a) {
    return a >= flash::kOldCardRingBase && a < flash::kOldCardRingBase + flash::kOldCardRingSectors * flash::kSectorSize;
}

// A run sector that carries the old card ring's header.
template <Env E>
bool old_card(E& e, std::uint32_t a) {
    return old_card_sector(a) && ringlog::header_ok(e.view(a), flash::kCardRingKind);
}

// Any old card-ring sector still holding cards.
template <Env E>
bool old_cards(E& e) {
    for (std::uint32_t i = 0; i < flash::kOldCardRingSectors; i++)
        if (old_card(e, flash::kOldCardRingBase + i * flash::kSectorSize)) return true;
    return false;
}

// The first run sector in blocks [from, to) the proof does not accept, 0 when none: blank, a debug-ring sector with a
// valid header, or (`cards`) an old card-ring sector with a valid header.
template <Env E>
std::uint32_t first_not_free(E& e, bool cards, std::uint32_t from = flash::kFsBlocks, std::uint32_t to = flash::kFsGrownBlocks) {
    for (std::uint32_t i = from; i < to; i++) {
        const std::uint32_t a = flash::fs_block_addr(i);
        if (e.blank(a)) continue;
        if (a >= flash::kBbRingBase && ringlog::header_ok(e.view(a), flash::kBbRingKind)) continue;
        if (cards && old_card(e, a)) continue;
        return a;
    }
    return 0;
}

template <Env E>
fs::Err mount(fs::Fs& f, E& e, bool& formatted) {
    formatted = false;
    if (f.mount() == fs::Err::Ok) {
        if (f.grown()) e.open_run();
        return fs::Err::Ok;
    }
    formatted = true;
    const bool blank = first_not_free(e, false) == 0;
    if (blank) e.open_run();
    if (const fs::Err r = f.format(blank ? flash::kFsVolumeBlocks : flash::kFsBlocks); r != fs::Err::Ok) return r;
    if (const fs::Err r = f.mount(); r != fs::Err::Ok) return r;
    if (blank) {
        const std::uint8_t one = '1';
        f.write_file(kLegacyMarker, {&one, 1});
    }
    return fs::Err::Ok;
}

enum class Outcome : std::uint8_t { Grown, AlreadyGrown, NotBlank, LegacyPending, Failed, NotMounted, CardsPending };

struct Result {
    Outcome outcome = Outcome::NotMounted;
    std::uint32_t addr = 0;          // NotBlank: the first sector that is not blank
    fs::Err err = fs::Err::Ok;       // Failed: what the intent write, an erase or the grow answered
    bool resumed = false;            // Grown: an intent from an interrupted grow was found
    std::uint8_t cards_erased = 0;   // Grown: old card-ring sectors erased
};

// `cards_moved`: the old card ring's cards are in /rc (its marker file), so its sectors may go.
template <Env E>
Result grow(fs::Fs& f, E& e, bool cards_moved) {
    Result r;
    if (!f.ready()) return r;
    if (f.grown()) {
        e.open_run();
        if (f.exists(kIntent)) f.remove(kIntent);
        r.outcome = Outcome::AlreadyGrown;
        return r;
    }
    if (!f.exists(kLegacyMarker)) {
        r.outcome = Outcome::LegacyPending;
        return r;
    }
    r.resumed = f.exists(kIntent);
    if (!r.resumed) {
        if ((r.addr = first_not_free(e, true)) != 0) {
            r.outcome = Outcome::NotBlank;
            return r;
        }
        if (!cards_moved && old_cards(e)) {
            r.outcome = Outcome::CardsPending;
            return r;
        }
        const std::uint8_t one = '1';
        if ((r.err = f.write_file(kIntent, {&one, 1})) != fs::Err::Ok) {
            r.outcome = Outcome::Failed;
            return r;
        }
    }
    e.open_run();
    // The old card ring lies across the new volume's top and the debug ring's bottom: no stale header may stay.
    for (std::uint32_t i = 0; i < flash::kOldCardRingSectors; i++) {
        const std::uint32_t a = flash::kOldCardRingBase + i * flash::kSectorSize;
        if (e.blank(a) || (a >= flash::kBbRingBase && ringlog::header_ok(e.view(a), flash::kBbRingKind))) continue;
        if (!e.erase(a)) {
            r.outcome = Outcome::Failed;
            r.err = fs::Err::Io;
            return r;
        }
        r.cards_erased++;
    }
    if ((r.err = f.grow()) != fs::Err::Ok) {
        r.outcome = Outcome::Failed;
        return r;
    }
    f.remove(kIntent);
    r.outcome = Outcome::Grown;
    return r;
}

// reclaim(), a remote op on the user's confirm: a base volume whose grow is blocked only by data in the volume part of
// the run (an orphaned earlier volume's blocks) while every ring sector is blank or ours. Erases exactly the volume
// part's sectors that are not blank (never a debug-ring sector, the base volume or a kept page); the next boot grows.
// Old cards there wait for their move into /rc (CardsPending). Without `confirm` it only counts them. A cut mid-erase
// leaves some of them for the next reclaim.
enum class Reclaim : std::uint8_t { Erased, WouldErase, NotNeeded, NotMounted, LegacyPending, RingNotOurs, EraseFailed, CardsPending };

struct ReclaimResult {
    Reclaim outcome = Reclaim::NotMounted;
    std::uint32_t addr = 0;    // the first sector not free (RingNotOurs: in a ring), EraseFailed: the failing sector
    std::uint8_t sectors = 0;  // erased (Erased) or to erase (WouldErase)
};

template <Env E>
ReclaimResult reclaim(fs::Fs& f, E& e, bool confirm, bool cards_moved) {
    ReclaimResult r;
    if (!f.ready()) return r;
    r.outcome = Reclaim::NotNeeded;
    if (f.grown()) return r;
    if (!f.exists(kLegacyMarker)) {
        r.outcome = Reclaim::LegacyPending;
        return r;
    }
    if ((r.addr = first_not_free(e, true, flash::kFsVolumeBlocks)) != 0) {
        r.outcome = Reclaim::RingNotOurs;
        return r;
    }
    if ((r.addr = first_not_free(e, false, flash::kFsBlocks, flash::kFsVolumeBlocks)) == 0) return r;
    if (!cards_moved && old_cards(e)) {
        r.outcome = Reclaim::CardsPending;
        return r;
    }
    for (std::uint32_t i = flash::kFsBlocks; i < flash::kFsVolumeBlocks; i++) r.sectors += !e.blank(flash::fs_block_addr(i));
    if (!confirm) {
        r.outcome = Reclaim::WouldErase;
        return r;
    }
    r.sectors = 0;
    e.open_run();
    for (std::uint32_t i = flash::kFsBlocks; i < flash::kFsVolumeBlocks; i++) {
        const std::uint32_t a = flash::fs_block_addr(i);
        if (e.blank(a)) continue;
        if (!e.erase(a)) {
            r.outcome = Reclaim::EraseFailed;
            r.addr = a;
            return r;
        }
        r.sectors++;
    }
    r.outcome = Reclaim::Erased;
    return r;
}

}  // namespace k2::fsgrow
