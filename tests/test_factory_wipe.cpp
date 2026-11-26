// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the "wipe for factory" sequence (k2/core/factory_wipe.hpp): the sector list (the whole littlefs
// volume plus only the legacy pages that carry one of our old store signatures), the order of the steps, the
// stop rules on an erase or a verify failure, and that the native pages are never touched. The fake flash goes
// through the real guarded erase (k2::flash).
#include <cstring>
#include <vector>

#include "k2/core/factory_wipe.hpp"
#include "k2/core/ringlog.hpp"
#include "test_util.h"

using namespace k2;

namespace {

// Flash from the littlefs base up to the end of the flash, filled with data (not blank): an erase that is
// skipped or lands on the wrong page shows up, and the 0xA5 fill stands in for foreign content (it is no
// signature of any of our old stores).
struct FakeFlash {
    static constexpr std::uint32_t kBase = flash::kFsBase;
    std::vector<std::uint8_t> mem = std::vector<std::uint8_t>(flash::kStoreEnd - kBase, 0xA5);
    std::vector<std::uint32_t> erased;                 // addresses that reached the "controller"
    std::vector<std::uint32_t> stuck;                  // sectors that report Ok but keep their data
    std::uint32_t fail_at = 0;                         // sector whose erase reports a controller error
    flash::Status fail_status = flash::Status::ProgramError;

    flash::Status erase(std::uint32_t addr) {
        erased.push_back(addr);
        if (addr == fail_at) return fail_status;
        for (std::uint32_t s : stuck)
            if (s == addr) return flash::Status::Ok;
        std::memset(&mem[addr - kBase], 0xFF, flash::kSectorSize);
        return flash::Status::Ok;
    }
    flash::Status program(std::uint32_t, std::uint16_t) { return flash::Status::Refused; }
    std::uint16_t read(std::uint32_t addr) const { return static_cast<std::uint16_t>(mem[addr - kBase] | (mem[addr - kBase + 1] << 8)); }
    bool blank_sector(std::uint32_t addr) const {
        for (std::uint32_t a = addr; a < addr + flash::kSectorSize; a++)
            if (mem[a - kBase] != 0xFF) return false;
        return true;
    }
    void put(std::uint32_t addr, std::initializer_list<std::uint8_t> bytes) {
        std::uint32_t i = addr - kBase;
        for (std::uint8_t b : bytes) mem[i++] = b;
    }
    // Leaves our old raw stores in five legacy sectors: the log snapshot (two sectors), the USB config, one
    // Black Box sector, one e-marker library sector.
    void stage_old_stores() {
        put(0x080E4000, {'K', '2', 'L', 'G', 0xB8, 0x0B, 0, 0});   // length 3000: spills into the second sector
        put(0x080E6000, {'K', '2', 'U', 'S', 0x01, 0xFE, 0, 0});
        put(0x080E8000, {'K', '2', 'B', 'B'});
        put(0x080FC800, {'K', '2', 'E', 'L'});
    }
    std::vector<std::uint8_t> range(std::uint32_t a, std::uint32_t b) const { return {mem.begin() + (a - kBase), mem.begin() + (b - kBase)}; }
};

// The wipe environment over the fake: erase through the guarded store erase, like the firmware.
struct FakeEnv {
    FakeFlash flash;
    std::vector<int> events;                           // 0 unmount, 1 erase, 2 blank check, 3 clear_backup
    int unmounts = 0, backups = 0;
    bool run_open = false;                             // the flash guard's run state (open on a grown volume)

    void unmount() { unmounts++; events.push_back(0); }
    std::uint16_t read16(std::uint32_t addr) const { return flash.read(addr); }
    k2::flash::Status erase(std::uint32_t addr) {
        events.push_back(1);
        return k2::flash::store_erase_guarded(flash, addr, run_open);
    }
    bool blank(std::uint32_t addr) { events.push_back(2); return flash.blank_sector(addr); }
    void clear_backup() { backups++; events.push_back(3); }
    void open_run() { run_open = true; }
};

static_assert(factory_wipe::Env<FakeEnv>);

}  // namespace

static void test_sector_list() {
    CHECK_EQ(factory_wipe::kFsSectors, 90u);
    CHECK_EQ(factory_wipe::kLegacySectors, 56u);        // candidates: 0x080E4000..0x08100000 = 112 KB
    CHECK_EQ(factory_wipe::kMaxSectors, 146u);
    CHECK_EQ(factory_wipe::fs_sector_addr(0), 0x080B3000u);
    CHECK_EQ(factory_wipe::fs_sector_addr(89), 0x080DF800u);   // last littlefs sector, right below the native area
    CHECK_EQ(factory_wipe::fs_sector_addr(90), 0u);            // past the end: no address
    for (unsigned i = 0; i < factory_wipe::kFsSectors; i++) {
        const std::uint32_t a = factory_wipe::fs_sector_addr(i);
        CHECK_EQ(a % 0x800, 0u);
        CHECK_EQ(a >= 0x080B3000u && a < 0x080E0000u, 1);   // never the native area, the bootloader or the application
        CHECK_EQ(flash::store_sector_allowed(a), 1);        // the existing guard accepts every one of them
    }
    // Nothing of the native pages is erasable without a proof, whatever the list says.
    for (std::uint32_t a : {0x080E0000u, 0x080E3000u, 0x080E3800u}) CHECK_EQ(flash::store_sector_allowed(a), 0);
}

static void test_clean_run_erases_the_volume_and_our_pages_only() {
    FakeEnv env;
    env.flash.stage_old_stores();
    const std::vector<std::uint8_t> before = env.flash.range(0x080E0000, 0x08100000);
    const factory_wipe::Result r = factory_wipe::run(env);
    CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::Ok));
    CHECK_EQ(r.sectors, 95u);                           // 90 volume sectors + log (2), usb cfg, Black Box, e-marker library
    CHECK_EQ(r.erased, 95u);
    CHECK_EQ(r.verified, 95u);
    CHECK_EQ(r.failed, 0u);
    CHECK_EQ(r.first_fail, 0u);
    CHECK_EQ(static_cast<int>(r.status), static_cast<int>(flash::Status::Ok));
    CHECK_EQ(env.unmounts, 1);
    CHECK_EQ(env.backups, 1);
    CHECK_EQ(env.flash.erased.size(), 95u);
    CHECK_EQ(env.flash.erased.front(), 0x080B3000u);
    // The legacy pages go last, descending: the log's second sector before the sector that proves it.
    const std::vector<std::uint32_t> tail(env.flash.erased.end() - 5, env.flash.erased.end());
    CHECK_EQ(tail == std::vector<std::uint32_t>({0x080FC800, 0x080E8000, 0x080E6000, 0x080E4800, 0x080E4000}), 1);
    // order: unmount, then all erases, then all blank checks, then the backup registers
    CHECK_EQ(env.events.size(), 1u + 95 + 95 + 1);
    CHECK_EQ(env.events.front(), 0);
    CHECK_EQ(env.events.back(), 3);
    for (std::size_t i = 1; i <= 95; i++) CHECK_EQ(env.events[i], 1);
    for (std::size_t i = 96; i <= 190; i++) CHECK_EQ(env.events[i], 2);
    // The whole volume is 0xFF; the native area and every legacy page that is not ours are byte for byte unchanged.
    for (std::uint32_t a = flash::kFsBase; a < flash::kFsEnd; a++) CHECK_EQ(env.flash.mem[a - flash::kFsBase], 0xFF);
    const std::vector<std::uint8_t> after = env.flash.range(0x080E0000, 0x08100000);
    for (std::uint32_t a = 0x080E0000; a < 0x08100000; a += 0x800) {
        const bool wiped = a == 0x080E4000 || a == 0x080E4800 || a == 0x080E6000 || a == 0x080E8000 || a == 0x080FC800;
        const std::uint32_t o = a - 0x080E0000;
        CHECK_EQ(std::memcmp(&after[o], &before[o], 0x800) == 0, wiped ? 0 : 1);
        if (wiped) CHECK_EQ(env.flash.blank_sector(a), 1);
    }
}

static void test_fresh_unit_loses_only_the_volume() {
    FakeEnv env;                                        // no signature of ours anywhere
    const std::vector<std::uint8_t> before = env.flash.range(0x080E0000, 0x08100000);
    const factory_wipe::Result r = factory_wipe::run(env);
    CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::Ok));
    CHECK_EQ(r.sectors, 90u);
    CHECK_EQ(r.erased, 90u);
    CHECK_EQ(env.flash.erased.size(), 90u);
    for (std::uint32_t a : env.flash.erased) CHECK_EQ(a >= flash::kFsBase && a < flash::kFsEnd, 1);
    CHECK_EQ(env.flash.range(0x080E0000, 0x08100000) == before, 1);
}

static void test_erase_failure_stops() {
    FakeEnv env;
    env.flash.stage_old_stores();
    env.flash.fail_at = factory_wipe::fs_sector_addr(10);
    const factory_wipe::Result r = factory_wipe::run(env);
    CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::EraseFailed));
    CHECK_EQ(r.sectors, 95u);
    CHECK_EQ(r.erased, 10u);                               // the ten before the failing one
    CHECK_EQ(r.first_fail, factory_wipe::fs_sector_addr(10));
    CHECK_EQ(static_cast<int>(r.status), static_cast<int>(flash::Status::ProgramError));
    CHECK_EQ(env.flash.erased.size(), 11u);                // stopped at the failure, nothing after it
    CHECK_EQ(env.unmounts, 1);
    CHECK_EQ(env.backups, 0);                              // the registers stay: the wipe did not finish
    for (int e : env.events) CHECK_EQ(e == 2, 0);          // no verify pass after a failed erase
}

static void test_legacy_erase_failure_stops() {
    FakeEnv env;
    env.flash.stage_old_stores();
    env.flash.fail_at = 0x080E8000;
    const factory_wipe::Result r = factory_wipe::run(env);
    CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::EraseFailed));
    CHECK_EQ(r.erased, 91u);                               // the volume and the e-marker sector before it
    CHECK_EQ(r.first_fail, 0x080E8000u);
    CHECK_EQ(env.backups, 0);
}

static void test_verify_failure_is_reported() {
    FakeEnv env;
    // A sector whose erase reports Ok but keeps its data: the guarded erase reads it back itself and
    // answers VerifyFailed, which stops the run as an erase failure.
    env.flash.stuck = {factory_wipe::fs_sector_addr(80)};
    const factory_wipe::Result r = factory_wipe::run(env);
    CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::EraseFailed));
    CHECK_EQ(static_cast<int>(r.status), static_cast<int>(flash::Status::VerifyFailed));
    CHECK_EQ(r.erased, 80u);
    CHECK_EQ(r.first_fail, factory_wipe::fs_sector_addr(80));
    CHECK_EQ(env.backups, 0);
}

// An env whose erase claims Ok without checking, so only the separate verify pass can catch it.
struct TrustingEnv {
    FakeFlash flash;
    int backups = 0;
    void unmount() {}
    std::uint16_t read16(std::uint32_t addr) const { return flash.read(addr); }
    k2::flash::Status erase(std::uint32_t addr) { return flash.erase(addr); }
    bool blank(std::uint32_t addr) { return flash.blank_sector(addr); }
    void clear_backup() { backups++; }
    void open_run() {}
};
static_assert(factory_wipe::Env<TrustingEnv>);

static void test_verify_pass_catches_a_lying_erase() {
    TrustingEnv env;
    env.flash.stage_old_stores();
    env.flash.stuck = {factory_wipe::fs_sector_addr(70), 0x080E8000};
    const factory_wipe::Result r = factory_wipe::run(env);
    CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::VerifyFailed));
    CHECK_EQ(r.sectors, 95u);
    CHECK_EQ(r.erased, 95u);
    CHECK_EQ(r.verified, 93u);
    CHECK_EQ(r.failed, 2u);
    CHECK_EQ(r.first_fail, factory_wipe::fs_sector_addr(70));
    CHECK_EQ(env.backups, 0);                              // no DFU path after a failed verify
    // Even a trusting controller was only ever asked about the volume and our own pages.
    for (std::uint32_t a : env.flash.erased)
        CHECK_EQ((a >= flash::kFsBase && a < flash::kFsEnd) || a == 0x080E4000 || a == 0x080E4800 || a == 0x080E6000 || a == 0x080E8000 || a == 0x080FC800, 1);
}

// A grown unit (run open: the 129-block volume plus the debug ring, a 111-block one with the card ring, or a 145-block
// volume): the wipe erases the 90 sectors and the 55 sectors of the run, ascending, and nothing else, so the ring goes
// with the volume.
// A littlefs block in the run that happens to start like one of our old stores is not listed twice; the original-data
// pages and the two kept pages stay byte for byte.
static void test_grown_volume_wipes_the_run_too() {
    FakeEnv env;
    env.run_open = true;
    env.flash.put(0x080E8000, {'K', '2', 'B', 'B'});            // a volume block that looks like a Black Box sector
    env.flash.put(flash::kOldCardRingBase, {'K', 'R', 'C', 1});   // an old card ring sector
    env.flash.put(flash::kBbRingBase + (flash::kBbRingSectors - 1) * flash::kSectorSize + 40, {1, 2, 3, 4});   // the last BB sector
    env.flash.put(0x080E3800, {0, 0, 0, 0});                    // the old e-marker record page
    env.flash.put(0x080FF800, {0x5A, 0, 0, 0xA5});              // the unknown top page
    const std::vector<std::uint8_t> native = env.flash.range(0x080E0000, 0x080E4000);
    const std::vector<std::uint8_t> top = env.flash.range(0x080FF800, 0x08100000);
    const factory_wipe::Result r = factory_wipe::run(env, true);
    CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::Ok));
    CHECK_EQ(r.sectors, 145u);
    CHECK_EQ(r.erased, 145u);
    CHECK_EQ(r.verified, 145u);
    CHECK_EQ(env.flash.erased.size(), 145u);
    for (std::uint32_t i = 0; i < 145; i++) CHECK_EQ(env.flash.erased[i], flash::fs_block_addr(i));
    for (std::uint32_t a = flash::kFsRunBase; a < flash::kFsRunEnd; a++) CHECK_EQ(env.flash.mem[a - flash::kFsBase], 0xFF);
    for (std::uint32_t s = 0; s < flash::kRingSectors; s++)   // the debug ring, all erased
        CHECK_EQ(env.flash.erased[flash::kFsVolumeBlocks + s], flash::kBbRingBase + s * flash::kSectorSize);
    CHECK_EQ(env.flash.range(0x080E0000, 0x080E4000) == native, 1);
    CHECK_EQ(env.flash.range(0x080FF800, 0x08100000) == top, 1);
    CHECK_EQ(env.backups, 1);
}

// Not grown: the run is foreign ground, listed only page by page on our old signatures, and the kept top page never,
// even when it carries one.
static void test_kept_top_page_is_never_listed() {
    FakeEnv env;
    env.flash.put(0x080FF000, {'K', '2', 'E', 'L'});
    env.flash.put(0x080FF800, {'K', '2', 'E', 'L'});
    const factory_wipe::Result r = factory_wipe::run(env);
    CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::Ok));
    CHECK_EQ(r.sectors, 91u);
    CHECK_EQ(env.flash.erased.back(), 0x080FF000u);
    for (std::uint32_t a : env.flash.erased) CHECK_EQ(a == 0x080FF800u, 0);
    CHECK_EQ(env.flash.read(0x080FF800), 0x324B);
}

// A valid ring sector header of `kind` (k2/core/ringlog.hpp) at addr.
static void put_ring_header(FakeFlash& f, std::uint32_t addr, std::uint8_t kind, std::uint32_t seq) {
    std::uint8_t h[12] = {0x52, 0x4C, kind, ringlog::kVersion, std::uint8_t(seq), std::uint8_t(seq >> 8), 0, 0, 0, 0, 0xFF, 0xFF};
    const std::uint16_t crc = ringlog::crc16(0xFFFF, {h, 8});
    h[8] = std::uint8_t(crc);
    h[9] = std::uint8_t(crc >> 8);
    std::memcpy(&f.mem[addr - FakeFlash::kBase], h, sizeof h);
}

// The run as an earlier grown layout left it, on a boot whose volume did not mount as grown: the blocks of the volume part
// (here foreign-looking), ring sectors blank or ours. `old`: the card-ring layout (card ring from 0x080EE800, Black Box
// ring from 0x080F9800), else the debug ring.
static void stage_orphan_run(FakeFlash& f, bool old = true) {
    for (std::uint32_t a = flash::kOldCardRingBase; a < flash::kFsRunEnd; a += flash::kSectorSize)
        std::memset(&f.mem[a - FakeFlash::kBase], 0xFF, flash::kSectorSize);
    if (old) {
        put_ring_header(f, flash::kOldCardRingBase, flash::kCardRingKind, 1);
        put_ring_header(f, flash::kOldCardRingBase + flash::kSectorSize, flash::kCardRingKind, 2);
        put_ring_header(f, flash::kBbRingBase + 8 * flash::kSectorSize, flash::kBbRingKind, 9);
    } else {
        f.mem[flash::kOldCardRingBase + 100 - FakeFlash::kBase] = 0x12;   // a volume block
        put_ring_header(f, flash::kBbRingBase, flash::kBbRingKind, 1);
        put_ring_header(f, flash::kBbRingBase + 3 * flash::kSectorSize, flash::kBbRingKind, 4);
    }
}

// Not grown this boot, but the run's ring sectors are ours (either layout): the run goes with the volume (volume part and
// rings), through the guard opened by the proof; the original-data and kept pages stay byte for byte.
static void test_our_rings_wipe_the_run_without_a_grown_boot() {
  for (const bool old : {true, false}) {
    FakeEnv env;
    stage_orphan_run(env.flash, old);
    const std::vector<std::uint8_t> native = env.flash.range(0x080E0000, flash::kFsRunBase);
    const std::vector<std::uint8_t> top = env.flash.range(flash::kFsRunEnd, 0x08100000);
    const factory_wipe::Result r = factory_wipe::run(env, false);
    CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::Ok));
    CHECK_EQ(r.sectors, flash::kFsGrownBlocks);
    CHECK_EQ(r.verified, flash::kFsGrownBlocks);
    CHECK_EQ(env.run_open, 1);
    for (std::uint32_t a = flash::kFsRunBase; a < flash::kFsRunEnd; a++) CHECK_EQ(env.flash.mem[a - flash::kFsBase], 0xFF);
    CHECK_EQ(env.flash.range(0x080E0000, flash::kFsRunBase) == native, 1);
    CHECK_EQ(env.flash.range(flash::kFsRunEnd, 0x08100000) == top, 1);
    CHECK_EQ(env.backups, 1);
  }
}

// No proof the rings are ours (all blank, or one foreign ring sector beside our headers): the run stays foreign ground.
static void test_run_without_ring_proof_stays() {
    for (int foreign = 0; foreign < 2; ++foreign) {
        FakeEnv env;
        stage_orphan_run(env.flash);
        if (foreign) env.flash.put(flash::kBbRingBase + 7 * flash::kSectorSize + 100, {0x12});
        else
            for (std::uint32_t a = flash::kOldCardRingBase; a < flash::kFsRunEnd; a += flash::kSectorSize)
                std::memset(&env.flash.mem[a - FakeFlash::kBase], 0xFF, flash::kSectorSize);
        const std::vector<std::uint8_t> run = env.flash.range(flash::kFsRunBase, flash::kFsRunEnd);
        const factory_wipe::Result r = factory_wipe::run(env, false);
        CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::Ok));
        CHECK_EQ(r.sectors, 90u);
        CHECK_EQ(env.run_open, 0);
        CHECK_EQ(env.flash.range(flash::kFsRunBase, flash::kFsRunEnd) == run, 1);
    }
}

int main() {
    test_our_rings_wipe_the_run_without_a_grown_boot();
    test_run_without_ring_proof_stays();
    test_sector_list();
    test_grown_volume_wipes_the_run_too();
    test_kept_top_page_is_never_listed();
    test_clean_run_erases_the_volume_and_our_pages_only();
    test_fresh_unit_loses_only_the_volume();
    test_erase_failure_stops();
    test_legacy_erase_failure_stops();
    test_verify_failure_is_reported();
    test_verify_pass_catches_a_lying_erase();
    return test_report("test_factory_wipe");
}
