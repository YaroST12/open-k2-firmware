// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The file system on the real flash: littlefs over 0x080BF000..0x080E0000 (66 blocks of 2 KB, k2/drivers/flash.hpp),
// grown to 105 blocks into the run 0x080E4000..0x080FF7FF when that run is proven ours (k2/core/fs_grow.hpp); the top 16
// sectors of the run are the debug ring (k2/core/ringlog.hpp, bb_ring()). The volume and the ring never touch the
// original-data pages 0x080E0000..0x080E3FFF or the two kept pages (0x080E3800, 0x080FF800).
// init() mounts it at boot; a mount failure (first boot of this firmware, an older layout whose superblock now lies
// under the application, or a damaged volume) formats it, at 105 blocks when the run is free, else at 66, logs the event
// and carries on. Cards of the old card ring move into /rc, then the volume grows (open_stores()).
// Every store reaches its files through instance().
#pragma once
#include "k2/core/fs.hpp"
#include "k2/core/fs_grow.hpp"
#include "k2/core/fs_maint.hpp"
#include "k2/core/ringlog.hpp"
#include "k2/drivers/flash.hpp"

namespace k2::fs {

inline constexpr std::uint32_t kFlashBlocks = flash::kFsBlocks;         // 66
inline constexpr std::uint32_t kGrownBlocks = flash::kFsVolumeBlocks;   // 105

Fs& instance();                 // the one volume; usable once init() has run
Err init(bool& formatted);      // mount, else format and mount
bool formatted_at_boot();       // init() had to format

// The debug ring in blocks 105..120 of the run (Black Box and PD transition captures). Usable once rings_ready(): the
// volume has 105 blocks and the run is open (grow() scans it). Before that, or on a volume that stays at 66 blocks, it is
// not scanned and every append fails.
ringlog::Ring& bb_ring();
bool rings_ready();

// One-time cleanup of the pre-littlefs raw stores: erases exactly the pages of flash::kStoreBase..kStoreEnd
// that carry the signature of one of our old stores (k2/core/legacy_proof.hpp), nothing else; other content in
// that range is left untouched. Call after the stores that import legacy pages (usbcfg, uiprefs) have run. A
// marker file /.legacy makes it run once; returns the number of sectors erased (0 when already done). Never runs on
// a grown volume (the run is ours then).
unsigned wipe_legacy();
// True once wipe_legacy() has finished (or the volume was formatted on a blank run): the legacy pages are gone and the
// run may be volume blocks, so nothing may import from the old raw addresses any more.
bool legacy_done();

// Grows the volume to 105 blocks when it is proven safe (k2/core/fs_grow.hpp); call once per boot after wipe_legacy()
// (open_stores() asks again once old cards moved). Logs "[FS] grown 66 -> 105 blocks" or why it did not grow, then scans
// the debug ring when the volume has 105.
void grow();
// The run belongs to the volume this boot (grown, being grown, or formatted grown): the factory wipe erases it too.
bool grown();
// Boot, after grow(): the packed stores (k2/core/packstore.hpp) pack the files of older builds and settle a cut move,
// the old card ring's cards move into /rc (then the volume grows); every save from here on logs
// "[FS] write <store> <ms> erases=<n> bytes=<n>".
void open_stores();

// Why the rings are on or off after grow(), for the memory readout and the pages. NotFree: `addr` is the first run sector
// the grow proof refused (in the volume part: the reclaim op frees it). CardsPending: old cards wait for their move.
enum class Rings : std::uint8_t { On, NotFree, LegacyPending, Off, CardsPending };
struct Storage {
    Rings rings = Rings::Off;
    std::uint32_t addr = 0;
};
Storage storage();
// The reclaim op (k2/core/fs_grow.hpp reclaim()): without `confirm` it only counts. Erased: reboot to grow.
fsgrow::ReclaimResult reclaim(bool confirm);
// fs check (read-only) and fs scrub (repacks the card and saved-cable stores, erases dirty free blocks), k2/core/fs_maint.hpp.
fsmaint::Check check();
fsmaint::Scrub scrub();

}  // namespace k2::fs
