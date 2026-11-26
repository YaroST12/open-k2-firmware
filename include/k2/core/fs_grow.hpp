// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Growing the littlefs volume from flash::kFsBlocks (90) to flash::kFsVolumeBlocks (129) into the run
// 0x080E4000..0x080FF7FF (k2/drivers/flash.hpp), only on proof. The rest of the run (blocks 129..144) holds the debug ring
// (k2/core/ringlog.hpp); the proof covers it too: a ring sector must read blank or carry a valid header of the ring's
// kind (records of an earlier grown layout stay and scan again after the grow). Pure
// sequence over k2::fs::Fs and a small environment, host-tested on a RAM disk with power cuts (tests/test_fs_grow.cpp);
// the real environment is in src/drivers/fs_flash.cpp.
//
// mount(): mounts a volume of any size the Fs knows. A grown one (129), a mid one (111, the card-ring layout, grown by
// k2::fs::open_stores once its cards moved) or a wide one (145, shrunk to 129 by k2/core/fs_migrate.hpp) opens the run (its
// blocks are ours: only a proven grow or a proven blank
// format ever wrote such a superblock). When nothing mounts, the format takes 129 blocks only if every page of the run
// reads blank (the run opened first), and writes the legacy marker: a blank run holds none of our old raw stores, and the
// only legacy candidate outside it is the kept top page. Otherwise the format takes 90 blocks.
//
// grow(), once per boot after the legacy import and wipe (k2::fs::wipe_legacy):
//   1. the volume already has 129 blocks (or 111 / 145, its move pending): open the run, drop a leftover intent, done
//      (AlreadyGrown)
//   2. no legacy marker: the run may still hold our old raw stores, wait for the wipe (LegacyPending)
//   3. no intent yet: every page of the run must read blank, else stop and name the first page that does not
//      (NotBlank); then commit the intent file /.grow (an atomic littlefs write inside the 90 blocks)
//   4. open the run, grow (one superblock commit), remove the intent (Grown)
// A power cut before the intent leaves the run untouched; after it, the next boot finds the intent and grows without
// asking the run again, since the only writes there since the proof were the grow's own (the grow's commit may compact
// the superblock pair into new blocks of the run before the cut). The superblock commit is atomic, so every boot sees
// 90 or 129 blocks and the same files, never a format.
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
// the run from now on (flash::open_fs_run on the device). view(addr): the mapped bytes (a sector header).
template <class E>
concept Env = requires(E& e, std::uint32_t addr) {
    { e.blank(addr) } -> std::same_as<bool>;
    e.open_run();
    { e.view(addr) } -> std::same_as<const std::uint8_t*>;
};

// The ring kind a run sector belongs to; 0 for the volume part (blocks kFsBlocks..kFsVolumeBlocks-1).
constexpr std::uint8_t ring_kind(std::uint32_t a) { return a >= flash::kBbRingBase ? flash::kBbRingKind : 0; }

// The first run sector in blocks [from, to) the proof does not accept, 0 when none: blank, or a ring sector with a valid
// header of its own ring.
template <Env E>
std::uint32_t first_not_free(E& e, std::uint32_t from = flash::kFsBlocks, std::uint32_t to = flash::kFsGrownBlocks) {
    for (std::uint32_t i = from; i < to; i++) {
        const std::uint32_t a = flash::fs_block_addr(i);
        if (e.blank(a)) continue;
        if (const std::uint8_t k = ring_kind(a); k != 0 && ringlog::header_ok(e.view(a), k)) continue;
        return a;
    }
    return 0;
}

template <Env E>
fs::Err mount(fs::Fs& f, E& e, bool& formatted) {
    formatted = false;
    if (f.mount() == fs::Err::Ok) {
        if (f.grown() || f.wide() || f.mid()) e.open_run();
        return fs::Err::Ok;
    }
    formatted = true;
    const bool blank = first_not_free(e) == 0;
    if (blank) e.open_run();
    if (const fs::Err r = f.format(blank ? flash::kFsVolumeBlocks : flash::kFsBlocks); r != fs::Err::Ok) return r;
    if (const fs::Err r = f.mount(); r != fs::Err::Ok) return r;
    if (blank) {
        const std::uint8_t one = '1';
        f.write_file(kLegacyMarker, {&one, 1});
    }
    return fs::Err::Ok;
}

enum class Outcome : std::uint8_t { Grown, AlreadyGrown, NotBlank, LegacyPending, Failed, NotMounted };

struct Result {
    Outcome outcome = Outcome::NotMounted;
    std::uint32_t addr = 0;          // NotBlank: the first sector that is not blank
    fs::Err err = fs::Err::Ok;       // Failed: what the intent write or the grow answered
    bool resumed = false;            // Grown: an intent from an interrupted grow was found
};

template <Env E>
Result grow(fs::Fs& f, E& e) {
    Result r;
    if (!f.ready()) return r;
    // wide / mid: an older grown volume whose move into this layout waits (fs_migrate.hpp; mid: k2::fs::open_stores)
    if (f.grown() || f.wide() || f.mid()) {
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
        if ((r.addr = first_not_free(e)) != 0) {
            r.outcome = Outcome::NotBlank;
            return r;
        }
        const std::uint8_t one = '1';
        if ((r.err = f.write_file(kIntent, {&one, 1})) != fs::Err::Ok) {
            r.outcome = Outcome::Failed;
            return r;
        }
    }
    e.open_run();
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
// part's sectors that are not blank (never a ring sector, the base volume or a kept page); the next boot grows. Without
// `confirm` it only counts them. A cut mid-erase leaves some of them for the next reclaim.
enum class Reclaim : std::uint8_t { Erased, WouldErase, NotNeeded, NotMounted, LegacyPending, RingNotOurs, EraseFailed };

struct ReclaimResult {
    Reclaim outcome = Reclaim::NotMounted;
    std::uint32_t addr = 0;    // the first sector not free (RingNotOurs: in a ring), EraseFailed: the failing sector
    std::uint8_t sectors = 0;  // erased (Erased) or to erase (WouldErase)
};

template <class E>
concept ReclaimEnv = Env<E> && requires(E& e, std::uint32_t addr) {
    { e.erase(addr) } -> std::same_as<bool>;   // the guarded sector erase (the run must be open)
};

template <ReclaimEnv E>
ReclaimResult reclaim(fs::Fs& f, E& e, bool confirm) {
    ReclaimResult r;
    if (!f.ready()) return r;
    r.outcome = Reclaim::NotNeeded;
    if (f.grown() || f.wide() || f.mid()) return r;
    if (!f.exists(kLegacyMarker)) {
        r.outcome = Reclaim::LegacyPending;
        return r;
    }
    if ((r.addr = first_not_free(e, flash::kFsVolumeBlocks)) != 0) {
        r.outcome = Reclaim::RingNotOurs;
        return r;
    }
    if ((r.addr = first_not_free(e, flash::kFsBlocks, flash::kFsVolumeBlocks)) == 0) return r;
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
