// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The file system on the real flash: littlefs over 0x080CB000..0x080F7800 (89 blocks of 2 KB, k2/drivers/flash.hpp);
// above it the debug ring (12 sectors from 0x080F7800, k2/core/ringlog.hpp, bb_ring()) and the journal's stage ring (4 sectors
// from 0x080FD800, stage_ring(), k2/chargertest/journal_stage.hpp).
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
ringlog::Ring& stage_ring();
bool rings_ready();

void open_stores();

enum class Rings : std::uint8_t { On = 0, Off = 3 };   // MEMORY rings byte; 1, 2, 4 were states of the old grow
struct Storage {
    Rings rings = Rings::Off;
    std::uint32_t addr = 0;
};
Storage storage();

fsmaint::Check check();
fsmaint::Scrub scrub();

// The flash bench (debug lcd op 3, measurements M3/M4 of docs/agents/research/io-speedups.md): on one blank sector of the
// debug ring, program 256 half-words (or, `words`, 128 32-bit words: the word-programming trial), then erase the sector
// back through the ring, so the ring's own view stays true (blank, or dirty when that erase failed). The program and the
// erase are timed on the cycle counter; lost_ms is what SysTick missed during the erase (0 when interrupts ran through it).
// The caller keeps it off a test; the bench itself refuses while the rings are not up, a stepped write is open, or no
// sector is blank.
enum class BenchErr : std::uint8_t { Ok = 0, NotReady = 1, Busy = 2, NoSector = 3, Program = 4, Erase = 5 };
struct Bench {
    BenchErr err = BenchErr::Ok;
    flash::Status flash = flash::Status::Ok;   // the controller's answer to the step that failed
    std::uint8_t sector = 0xFF;                // ring index of the sector used
    std::uint32_t prog_us = 0;                 // the 512 bytes of programs
    std::uint32_t erase_us = 0, lost_ms = 0;   // the erase on the cycle counter; the ms SysTick missed in it
    std::uint16_t units = 0, bad = 0;          // units programmed; words that read back wrong (word trial)
    std::uint32_t wait_spins = 0;              // the erase's busy-wait iterations (flash::last_wait_spins)
};
Bench flash_bench(bool words);

// Pre-erase at idle (Fs::pre_erase_step): keeps the next kPreEraseAhead free blocks of the volume erased, so the saves that
// take them skip their erases. One erase per call and at most one per kPreEraseGapMs; once the target is reached, nothing
// (no tree walk) until a write changes the volume. Main loop, on a quiet link only. True when it erased (the pass's flash time).
inline constexpr std::uint32_t kPreEraseAhead = 32, kPreEraseGapMs = 200;

// Running totals since boot (wrapping; a cost is the difference of two readings): bytes of the volume's reads (littlefs copies
// them out of the mapped bank 2 itself, untimed: read_cyc stays 0), core cycles and bytes of littlefs's CRC (k2/core/lfs_cfg.h);
// the used-blocks tree walks (their reads and CRC counted in both).
struct IoCount { std::uint32_t read_cyc = 0, read_bytes = 0, crc_cyc = 0, crc_bytes = 0, walk_cyc = 0, walks = 0; };
IoCount io_count();
bool pre_erase_poll(std::uint32_t now_ms);

}  // namespace k2::fs
