// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Internal flash controller driver, restricted to ONE job: invalidating the application's
// bootloader marker so the bootloader stays in DFU after the next reset.
//
// The write path is an allow-list. The only addresses that can ever reach the controller are
// the two half-words of the marker word below, and the only value is 0x0000 (a pure bit-clear,
// so no erase is involved and the page can always be programmed 1 -> 0). Everything else,
// including the bootloader region 0x08000000..0x080037FF, is refused in code (Status::Refused)
// before any register is touched. The policy and the guarded programmer are plain templates
// over a tiny hardware seam so host tests can check them (tests/test_flash.cpp).
#pragma once
#include <array>
#include <concepts>
#include <cstdint>
#include <span>

namespace k2::flash {

inline constexpr std::uint32_t kBootloaderEnd = 0x08003800;  // the bootloader owns everything below
inline constexpr std::uint32_t kPageBase = 0x08004000;       // the 2 KB page holding all marker words
inline constexpr std::uint32_t kPageEnd = 0x08004800;

// The word that gets cleared. Currently the model signature "K200" at 0x08004010.
// Alternative (change this one constant, nothing else): the commit marker 0x08004400.
inline constexpr std::uint32_t kDfuMarkerAddr = 0x08004010;
inline constexpr std::uint16_t kClearValue = 0x0000;

// The two half-words of the marker word are the whole allow-list.
inline constexpr std::array<std::uint32_t, 2> kAllowed{kDfuMarkerAddr, kDfuMarkerAddr + 2};

static_assert(kDfuMarkerAddr % 4 == 0, "marker must be word aligned");
static_assert(kAllowed[0] >= kBootloaderEnd + 0x800, "the allow-list must stay clear of the bootloader and the vector table");
static_assert(kAllowed[0] >= kPageBase && kAllowed[1] + 2 <= kPageEnd, "the marker must sit in the app meta page");
static_assert(kClearValue == 0, "only pure bit-clears are allowed (no erase needed)");

constexpr bool allowed(std::uint32_t addr, std::uint16_t value) {
    if (value != kClearValue) return false;
    for (std::uint32_t a : kAllowed)
        if (a == addr) return true;
    return false;
}

enum class Status : std::uint8_t {
    Ok,
    Refused,        // not on the allow-list: nothing was written
    Busy,           // controller still busy / clock not ready after the timeout
    KeyFail,        // unlock sequence did not release the controller
    ProgramError,   // STS reported a program error (PRGMFLR)
    WriteProtect,   // STS reported a write-protect error (EPPERR)
    VerifyFailed,   // controller reported success but the half-word reads back differently
};

// The hardware seam: program one half-word, read one half-word.
template <class Hw>
concept HwOps = requires(Hw& hw, std::uint32_t addr, std::uint16_t v) {
    { hw.program(addr, v) } -> std::same_as<Status>;
    { hw.read(addr) } -> std::convertible_to<std::uint16_t>;
};

// Programs one allow-listed half-word and checks the readback.
template <HwOps Hw>
Status program_guarded(Hw& hw, std::uint32_t addr, std::uint16_t value) {
    if (!allowed(addr, value)) return Status::Refused;
    const Status st = hw.program(addr, value);
    if (st != Status::Ok) return st;
    return hw.read(addr) == value ? Status::Ok : Status::VerifyFailed;
}

// Clears the whole marker word (both half-words); stops at the first failure.
template <HwOps Hw>
Status clear_marker(Hw& hw) {
    for (std::uint32_t a : kAllowed) {
        const Status st = program_guarded(hw, a, kClearValue);
        if (st != Status::Ok) return st;
    }
    return Status::Ok;
}

// ---- Store regions --------------------------------------------------------------------------
//
//   file system  0x080CB000..0x080F7800  178 KB, 89 blocks of 2 KB: littlefs (k2/core/fs.hpp); erase and program
//   debug ring   0x080F7800..0x080FD800   24 KB, 12 blocks of 2 KB: transcap ringlog
//   stage ring   0x080FD800..0x080FF800    8 KB,  4 blocks of 2 KB: the charger-test journal's staged run (k2/chargertest/journal_stage.hpp)
//   kept page    0x080FF800..0x08100000    2 KB: untouched top page ("5A 00 00 A5")
inline constexpr std::uint32_t kFsBase = 0x080CB000, kFsEnd = 0x080F7800;
inline constexpr std::uint32_t kSectorSize = 0x800;          // 2 KB erase unit
inline constexpr std::uint32_t kFsBlocks = (kFsEnd - kFsBase) / kSectorSize;           // 89
inline constexpr std::uint32_t kFsVolumeBlocks = kFsBlocks;                            // 89
inline constexpr unsigned kBbRingSectors = 12;
inline constexpr std::uint32_t kBbRingBase = kFsEnd;                                   // 0x080F7800
inline constexpr unsigned kStageSectors = 4;
inline constexpr std::uint32_t kStageBase = kBbRingBase + kBbRingSectors * kSectorSize; // 0x080FD800
inline constexpr std::uint8_t kStageKind = 'J';
inline constexpr std::uint32_t kRingBase = kBbRingBase;                                 // both rings: the raw-sector range
inline constexpr unsigned kRingSectors = kBbRingSectors + kStageSectors;                // 16
inline constexpr std::uint32_t kRingEnd = kRingBase + kRingSectors * kSectorSize;      // 0x080FF800
inline constexpr std::uint8_t kBbRingKind = 'B';
inline constexpr std::uint32_t kFlashEnd = 0x08100000;
inline constexpr std::array<std::uint32_t, 1> kKeptPages{0x080FF800};

static_assert(kFsBase % kSectorSize == 0 && kFsEnd % kSectorSize == 0, "region is sector aligned");
static_assert(kFsBase > kPageEnd + 0x1000, "the store region must stay far above the application meta page");
static_assert(kFsBlocks == 89 && kRingEnd == kKeptPages[0] && kKeptPages[0] + kSectorSize == kFlashEnd);

constexpr std::uint32_t fs_block_addr(std::uint32_t i) {
    return i < kFsBlocks ? kFsBase + i * kSectorSize : 0;
}

constexpr bool kept_page(std::uint32_t addr) {
    for (std::uint32_t p : kKeptPages)
        if (addr >= p && addr < p + kSectorSize) return true;
    return false;
}

constexpr bool store_allowed(std::uint32_t addr, std::uint32_t len) {
    if (addr % 2 != 0 || len % 2 != 0) return false;
    return addr >= kFsBase && addr < kRingEnd && len <= kRingEnd - addr;
}

constexpr bool fs_sector(std::uint32_t addr) {
    return addr % kSectorSize == 0 && addr >= kFsBase && addr < kRingEnd;
}

constexpr bool store_sector_allowed(std::uint32_t addr) { return fs_sector(addr); }

template <class Hw>
concept StoreHwOps = HwOps<Hw> && requires(Hw& hw, std::uint32_t addr) {
    { hw.erase(addr) } -> std::same_as<Status>;
};

constexpr bool erase_allowed(std::uint32_t addr) {
    return !kept_page(addr) && fs_sector(addr);
}

template <StoreHwOps Hw>
Status store_erase_guarded(Hw& hw, std::uint32_t addr) {
    if (!erase_allowed(addr)) return Status::Refused;
    const Status st = hw.erase(addr);
    if (st != Status::Ok) return st;
    for (std::uint32_t a = addr; a < addr + kSectorSize; a += 2)
        if (hw.read(a) != 0xFFFF) return Status::VerifyFailed;
    return Status::Ok;
}

template <StoreHwOps Hw>
Status store_program_guarded(Hw& hw, std::uint32_t addr, std::span<const std::uint8_t> data) {
    const std::uint32_t len = static_cast<std::uint32_t>((data.size() + 1) & ~std::size_t{1});
    if (!store_allowed(addr, len)) return Status::Refused;
    auto half = [&](std::size_t i) -> std::uint16_t {
        const std::uint16_t lo = data[i];
        const std::uint16_t hi = i + 1 < data.size() ? data[i + 1] : 0xFF;
        return static_cast<std::uint16_t>(lo | (hi << 8));
    };
    for (std::size_t i = 0; i < data.size(); i += 2) {
        const std::uint16_t v = half(i);
        if (v == 0xFFFF) continue;
        const Status st = hw.program(addr + static_cast<std::uint32_t>(i), v);
        if (st != Status::Ok) return st;
    }
    for (std::size_t i = 0; i < data.size(); i += 2)
        if (hw.read(addr + static_cast<std::uint32_t>(i)) != half(i)) return Status::VerifyFailed;
    return Status::Ok;
}

// ---- Program units -----------------------------------------------------------------------------------------------------
//
// A store program in the fewest controller ops: a 32-bit word (one program, the same 9-10 us as a half-word on the K2,
// measured 2026-12-12) where the address is word aligned, four data bytes remain, neither half is 0xFFFF and the word reads
// erased; a half-word otherwise. A 0xFFFF half-word is skipped (nothing to clear), and a word over programmed bits goes by
// half-words as before, so what reaches the cells is the same as with half-words only. An odd last byte pads with 0xFF.
template <class Hw>
concept UnitOps = requires(Hw& hw, std::uint32_t addr, std::uint16_t h, std::uint32_t w) {
    { hw.program(addr, h) } -> std::same_as<Status>;
    { hw.program_word(addr, w) } -> std::same_as<Status>;
    { hw.read32(addr) } -> std::convertible_to<std::uint32_t>;
};
struct Units { std::uint32_t words = 0, halves = 0; };   // the ops that went to the controller
template <UnitOps Hw>
Status program_units(Hw& hw, std::uint32_t addr, std::span<const std::uint8_t> data, Units& n) {
    const std::size_t size = data.size();
    auto byte = [&](std::size_t i) -> std::uint32_t { return i < size ? data[i] : 0xFFu; };
    for (std::size_t i = 0; i < size;) {
        const std::uint32_t a = addr + static_cast<std::uint32_t>(i);
        if (a % 4 == 0 && i + 4 <= size) {
            const std::uint32_t w = byte(i) | byte(i + 1) << 8 | byte(i + 2) << 16 | byte(i + 3) << 24;
            if ((w & 0xFFFFu) != 0xFFFFu && (w >> 16) != 0xFFFFu && hw.read32(a) == 0xFFFFFFFFu) {
                if (const Status st = hw.program_word(a, w); st != Status::Ok) return st;
                ++n.words;
                i += 4;
                continue;
            }
        }
        const auto h = static_cast<std::uint16_t>(byte(i) | byte(i + 1) << 8);
        if (h != 0xFFFF) {
            if (const Status st = hw.program(a, h); st != Status::Ok) return st;
            ++n.halves;
        }
        i += 2;
    }
    return Status::Ok;
}

// ---- Real controller (src/drivers/flash.cpp) --------------------------------------------------------

// Programs the marker word to zero on the real flash. Interrupts are off for the few tens of
// microseconds of each program; the programming code itself runs from RAM.
Status clear_marker();

// True while the marker word still holds a non-zero half-word (the app would still be recognised).
bool marker_present();

// Store region on the real flash (policy above). Interrupts are off for each program (~50 us)
// and each erase (a few tens of ms); the controller code runs from RAM. Bank 2 (>= 0x08080000)
// uses its own register set.
Status store_erase(std::uint32_t addr);
Status store_program(std::uint32_t addr, std::span<const std::uint8_t> data);
const std::uint8_t* store_view(std::uint32_t addr);       // memory-mapped read access
std::uint8_t store_bank();                                // register set that worked: 2, 1, or 0 = unknown

// ---- Interrupts while a store op waits ------------------------------------------------------------------------------
//
// An erase busy-waits 50-70 ms. With PRIMASK set for all of it, SysTick, the FUSB302 INT_N edge and USB wait too (the ms
// clock falls behind by the whole erase, the load's hard timeout fires late). No interrupt handler runs code from bank 2 or
// reads a constant there (call graph and literal pools checked on the ELF, docs/agents/research/io-speedups.md section 9;
// link.ld pins the USB class table and the load pin in the hot block), so an op on bank 2 through the bank-2 register set
// may wait with interrupts on: only the unlock / start writes and the final lock stay masked. RAM only, off at every boot;
// debug lcd op 3 sets it for the measurement. Measured 2026-12-12 (bench, bank 2): no gain. SysTick saw 2 ms of a 42 ms erase
// with interrupts on, 1 ms masked: the first interrupt's entry (vector and handler fetched from bank 1) stalls until the
// erase ends, so flash fetches stall chip-wide. The bench's wait_spins tells it apart (about 1 ms of spins, not the erase's).
inline constexpr std::uint32_t kCtrlBase = 0x40022000, kBank2Base = 0x08080000;
inline constexpr std::uint8_t kIrqErase = 1, kIrqProgram = 2;
constexpr bool wait_unmasked(std::uint32_t regs, std::uint32_t addr, bool erase, std::uint8_t bits) {
    return regs == kCtrlBase + 0x40 && addr >= kBank2Base && addr < kFlashEnd && (bits & (erase ? kIrqErase : kIrqProgram)) != 0;
}
void set_irq_wait(std::uint8_t bits);   // kIrqErase | kIrqProgram; other bits are dropped
std::uint8_t irq_wait();

// The flash bench (debug lcd op 3, src/drivers/fs_flash.cpp) works on one blank sector of the debug ring only: never the
// littlefs volume, never the kept page.
constexpr bool bench_sector(std::uint32_t addr) {
    return addr % kSectorSize == 0 && addr >= kRingBase && addr < kRingEnd && !kept_page(addr);
}

// The word-programming trial of the bench: 32-bit writes in program mode, each read back; stops at the first controller error.
// `bad` counts the words that read back wrong. Inside one bench_sector() only (Refused otherwise).
Status bench_program_words(std::uint32_t addr, std::span<const std::uint32_t> words, std::uint16_t& bad);

// What the store ops cost since boot (or stats_reset), timed on the core cycle counter: it runs while an erase masks
// SysTick, so an erase counts in full (the millisecond clock misses it). Times are converted at the core clock of the op.
struct Stats {
    std::uint32_t erases = 0, erase_ms = 0, erase_max_us = 0;   // sector erases, their total, the slowest one
    std::uint32_t prog_hw = 0, prog_ms = 0, prog_max_us = 0;    // half-words programmed, the total, the slowest store_program call
    std::uint32_t lost_ms = 0;   // ms SysTick missed under masked erases since stats_reset (the save clock adds them)
    std::uint32_t prog_words = 0;   // of prog_hw: half-words that went out as part of a 32-bit word program (2 per word)
};
Stats stats();
std::uint32_t lost_ms();   // the ms SysTick missed since boot: stats_reset() does not clear it (the save clock adds it)
void stats_reset();
// Busy-wait iterations of the last store op's wait for the controller (the RAM loop, about 4 core cycles each). The C check: a
// bank-2 erase with interrupts on that still spins about as many as a masked one ran on; one that spins far fewer had the core
// stalled in an exception entry (vector or handler fetch from flash) until the erase ended.
std::uint32_t last_wait_spins();
// Microseconds inside store erases and programs since boot (wrapping, not cleared by stats_reset): a job's flash time is the
// difference of two readings.
std::uint32_t busy_us();

}  // namespace k2::flash
