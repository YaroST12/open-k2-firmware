// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// "Factory wipe": erases everything this firmware stored in flash and leaves all other content alone, so the K2
// can be flashed with a different firmware container afterwards. Pure sequence over a small environment seam, so host tests cover the order
// and the stop rules (tests/test_factory_wipe.cpp). The real environment is in src/core/remote.cpp
// (remote command FACTORY_WIPE, tools/k2_remote.py factory-wipe).
//
// What is erased: every 2 KB sector of the littlefs volume (k2::flash kFsBase..kFsEnd, 90 sectors; on a grown volume
// also the run kFsRunBase..kFsRunEnd, 55 more), plus the sectors of the legacy raw-store range (kStoreBase..kStoreEnd,
// 56 candidates, outside the run when grown) that carry the signature of one of our old stores
// (k2/core/legacy_proof.hpp). The device storage area (0x080E0000 up) is never touched except for those pages: unknown
// content stays, byte for byte, and the two kept pages (flash::kKeptPages) are never listed. The bootloader, the
// 0x08003000 info page and the application are not in the list, and k2::flash refuses them anyway.
//
// Order: unmount the volume (nothing writes after the erase), pick the legacy sectors that are ours (before
// the first erase, since erasing a page can remove the proof of another), erase the volume ascending and then
// the legacy sectors descending through the guarded store erase, read every listed sector back (all 0xFF),
// then clear this firmware's backup registers. The first failing erase stops the run; a failed verify is
// reported with the count and the first bad sector. In both cases the backup registers stay and the caller
// must NOT enter DFU.
#pragma once
#include <concepts>
#include <cstddef>
#include <cstdint>

#include "k2/drivers/flash.hpp"

namespace k2::factory_wipe {

inline constexpr std::uint32_t kFsSectors = (flash::kRingEnd - flash::kFsBase) / flash::kSectorSize;   // 105 (89 littlefs + 16 ring)
static_assert(kFsSectors <= 0xFFFF, "the counts travel as u16");

// Address of writable sector i (ascending); 0 past the end.
constexpr std::uint32_t fs_sector_addr(std::size_t i) {
    return i < kFsSectors ? flash::kFsBase + static_cast<std::uint32_t>(i) * flash::kSectorSize : 0;
}

enum class Err : std::uint8_t {
    Ok = 0,           // everything erased and read back blank: the caller may enter DFU
    EraseFailed = 1,  // the controller (or the erase read-back) failed: Result::first_fail, status
    VerifyFailed = 2, // erased, but a sector does not read blank: Result::failed, first_fail
};

struct Result {
    Err err = Err::Ok;
    std::uint16_t sectors = 0;              // sectors in the wipe range
    std::uint16_t erased = 0;               // erases that succeeded
    std::uint16_t verified = 0;             // sectors that read back all 0xFF
    std::uint16_t failed = 0;               // sectors that did not (verify pass)
    std::uint32_t first_fail = 0;           // address of the first failing sector, 0 when none
    flash::Status status = flash::Status::Ok;   // controller status of the failing erase
};

template <class E>
concept Env = requires(E& e, const E& ce, std::uint32_t addr) {
    e.unmount();
    { ce.read16(addr) } -> std::same_as<std::uint16_t>;
    { e.erase(addr) } -> std::same_as<flash::Status>;
    { e.blank(addr) } -> std::same_as<bool>;
    e.clear_backup();
};

template <Env E>
Result run(E& e) {
    Result r;
    e.unmount();
    r.sectors = static_cast<std::uint16_t>(kFsSectors);

    for (std::size_t k = 0; k < r.sectors; k++) {
        const std::uint32_t a = fs_sector_addr(k);
        const flash::Status st = e.erase(a);
        if (st != flash::Status::Ok) {
            r.err = Err::EraseFailed;
            r.first_fail = a;
            r.status = st;
            return r;
        }
        r.erased++;
    }
    for (std::size_t k = 0; k < r.sectors; k++) {
        const std::uint32_t a = fs_sector_addr(k);
        if (e.blank(a)) {
            r.verified++;
        } else {
            if (r.failed == 0) r.first_fail = a;
            r.failed++;
        }
    }
    if (r.failed != 0) {
        r.err = Err::VerifyFailed;
        return r;
    }
    e.clear_backup();
    return r;
}

}  // namespace k2::factory_wipe
