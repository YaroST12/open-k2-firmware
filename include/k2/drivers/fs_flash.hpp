// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The file system on the real flash: littlefs over 0x080CB000..0x080F7800 (89 blocks of 2 KB, k2/drivers/flash.hpp);
// the top 16 sectors (0x080F7800..0x080FF800) are the debug ring (k2/core/ringlog.hpp, bb_ring()).
// init() mounts it at boot; a mount failure formats it, logs the event and carries on.
#pragma once
#include "k2/core/fs.hpp"
#include "k2/core/fs_maint.hpp"
#include "k2/core/ringlog.hpp"
#include "k2/drivers/flash.hpp"

namespace k2::fs {

inline constexpr std::uint32_t kFlashBlocks = flash::kFsBlocks;   // 89

Fs& instance();                 // the one volume; usable once init() has run
Err init(bool& formatted);      // mount, else format and mount
bool formatted_at_boot();       // init() had to format

ringlog::Ring& bb_ring();
bool rings_ready();

void open_stores();

enum class Rings : std::uint8_t { On, NotFree, LegacyPending, Off, CardsPending };
struct Storage {
    Rings rings = Rings::Off;
    std::uint32_t addr = 0;
};
Storage storage();

struct ReclaimResult {
    std::uint8_t outcome = 0;
    std::uint8_t sectors = 0;
    std::uint32_t addr = 0;
};
ReclaimResult reclaim(bool confirm);
fsmaint::Check check();
fsmaint::Scrub scrub();

}  // namespace k2::fs
