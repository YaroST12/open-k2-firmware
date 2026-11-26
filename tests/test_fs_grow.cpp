// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for growing the littlefs volume from 66 to 105 blocks (k2::fs::Fs::grow, k2/core/fs_grow.hpp): a volume
// mounts at either size, grows only on proof, survives a power cut at any program or erase of the grow, and a fresh
// format takes the grown size only when the run is proven blank. The rest of the run (blocks 105..120) belongs to the
// debug ring: the volume never writes there. Older layouts no longer mount: their old card ring waits for its move into
// /rc, then its sectors are erased and the volume grows.
#include <array>
#include <cstring>
#include <string>
#include <algorithm>
#include <vector>

#include "k2/core/fs.hpp"
#include "k2/core/fs_grow.hpp"
#include "k2/core/ringlog.hpp"
#include "k2/drivers/flash.hpp"
#include "ramdisk.hpp"
#include "test_util.h"

using namespace k2;
using k2test::RamDisk;

namespace {

constexpr std::uint32_t kBase = flash::kFsBlocks;        // 66
constexpr std::uint32_t kGrown = flash::kFsVolumeBlocks; // 105
constexpr std::uint32_t kWide = flash::kFsGrownBlocks;   // 121: the whole run

std::span<const std::uint8_t> sv(const std::string& s) { return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()}; }

std::string slurp(fs::Fs& f, const char* path) {
    std::array<std::uint8_t, 4096> buf{};
    std::size_t n = 0;
    return f.read_file(path, buf, n) == fs::Err::Ok ? std::string(reinterpret_cast<char*>(buf.data()), n) : std::string("<missing>");
}

// A grown volume mounts again at its grown size, files intact; the base size still mounts as before.
void test_fs_mounts_both_sizes_and_grows() {
    RamDisk d(kGrown);
    {
        fs::Fs f(d, kBase, kGrown);
        bool fm = false;
        CHECK_EQ(f.mount_or_format(fm) == fs::Err::Ok, 1);
        CHECK_EQ(f.block_count(), kBase);
        CHECK_EQ(f.grown(), 0);
        CHECK_EQ(f.write_file("/a", sv(std::string(3000, 'a'))) == fs::Err::Ok, 1);
        f.unmount();
        CHECK_EQ(f.mount() == fs::Err::Ok, 1);
        CHECK_EQ(f.block_count(), kBase);
        CHECK_EQ(f.grow() == fs::Err::Ok, 1);
        CHECK_EQ(f.block_count(), kGrown);
        CHECK_EQ(f.grown(), 1);
        CHECK_EQ(f.grow() == fs::Err::Ok, 1);   // already grown: nothing to do
    }
    fs::Fs g(d, kBase, kGrown);
    CHECK_EQ(g.mount() == fs::Err::Ok, 1);
    CHECK_EQ(g.block_count(), kGrown);
    CHECK_EQ(g.grown(), 1);
    CHECK_COND(slurp(g, "/a") == std::string(3000, 'a'));
}

// A superblock of any other size (the old 96-block layout, a damaged count) does not mount: the caller formats.
void test_fs_refuses_a_foreign_block_count() {
    RamDisk d(kGrown);
    {
        fs::Fs f(d, 96);
        bool fm = false;
        CHECK_EQ(f.mount_or_format(fm) == fs::Err::Ok, 1);
    }
    fs::Fs g(d, kBase, kGrown);
    CHECK_EQ(g.mount() == fs::Err::Ok, 0);
    CHECK_EQ(g.ready(), 0);
    fs::Fs h(d, kBase);   // no grown size configured: only the base size mounts
    CHECK_EQ(h.mount() == fs::Err::Ok, 0);
}

// The grown volume has room for the new blocks: about 21 more 2 KB files than the base volume, and it never writes past
// its last block (the ring logs' sectors stay blank however full it gets).
void test_grown_volume_uses_the_new_blocks() {
    RamDisk d(kWide);
    fs::Fs f(d, kBase, kGrown);
    CHECK_EQ(f.format(kGrown) == fs::Err::Ok, 1);
    CHECK_EQ(f.mount() == fs::Err::Ok, 1);
    CHECK_EQ(f.block_count(), kGrown);
    unsigned n = 0;
    for (; n < 200; ++n) {
        char p[16];
        std::snprintf(p, sizeof p, "/f%u", n);
        if (f.write_file(p, sv(std::string(2048, char('a' + n % 26)))) != fs::Err::Ok) break;
    }
    CHECK_EQ(n > kBase, 1);
    CHECK_EQ(n < kGrown, 1);
    bool rings_blank = true;
    for (std::size_t i = std::size_t(kGrown) * fs::kBlockSize; i < d.image().size(); ++i) rings_blank &= d.image()[i] == 0xFF;
    CHECK_EQ(rings_blank, 1);
}

// ---- The boot sequence (k2/core/fs_grow.hpp) ------------------------------------------------------------------------

// The RAM disk behind the flash guard: a program or erase of a run block (90..144) before the run is open is refused
// and counted, like flash::store_program/store_erase refuse it on the device.
struct GuardedDisk final : fs::BlockDevice {
    RamDisk ram{kWide};
    bool open = false;
    int violations = 0;
    int read(std::uint32_t b, std::uint32_t o, void* buf, std::uint32_t n) override { return ram.read(b, o, buf, n); }
    int prog(std::uint32_t b, std::uint32_t o, const void* buf, std::uint32_t n) override {
        if (b >= kBase && !open) { ++violations; return fs::kIoFail; }
        return ram.prog(b, o, buf, n);
    }
    int erase(std::uint32_t b) override {
        if (b >= kBase && !open) { ++violations; return fs::kIoFail; }
        return ram.erase(b);
    }
    // The flash byte at a device address of the run.
    std::uint8_t& at(std::uint32_t addr) {
        const std::uint32_t block = kBase + (addr - flash::kFsRunBase) / flash::kSectorSize;
        return ram.image()[std::size_t(block) * fs::kBlockSize + addr % flash::kSectorSize];
    }
};

// The sequence's environment over the guarded disk: the blank check reads the run through the block map.
struct Env {
    GuardedDisk& d;
    int opens = 0;
    bool blank(std::uint32_t sector) {
        for (std::uint32_t a = sector; a < sector + flash::kSectorSize; a++)
            if (d.at(a) != 0xFF) return false;
        return true;
    }
    void open_run() { d.open = true; ++opens; }
    const std::uint8_t* view(std::uint32_t a) { return &d.at(a); }
    bool erase(std::uint32_t sector) {
        if (!d.open) { ++d.violations; return false; }
        ++erases;
        std::memset(&d.at(sector), 0xFF, flash::kSectorSize);
        return true;
    }
    int erases = 0;
};
static_assert(fsgrow::Env<Env>);

// The rings' own seam over the same image (what fs_flash's FlashIo is on the device), unguarded: it stages old records.
struct RunIo final : ringlog::Io {
    GuardedDisk& d;
    explicit RunIo(GuardedDisk& g) : d(g) {}
    const std::uint8_t* view(std::uint32_t a) override { return &d.at(a); }
    bool program(std::uint32_t a, std::span<const std::uint8_t> p) override { std::memcpy(&d.at(a), p.data(), p.size()); return true; }
    bool erase_sector(std::uint32_t a) override { std::memset(&d.at(a), 0xFF, flash::kSectorSize); return true; }
};

// Records of an earlier grown layout left in the debug ring: 3 large ones (three sectors), 2 small ones.
void stage_rings(GuardedDisk& d) {
    RunIo io(d);
    ringlog::Ring bb(io, flash::kBbRingBase, flash::kBbRingSectors, flash::kBbRingKind);
    bb.scan();
    const std::uint8_t rec[1500] = {7};
    for (int i = 0; i < 3; ++i) CHECK_EQ(bb.append(1, rec), 1);
    for (int i = 0; i < 2; ++i) CHECK_EQ(bb.append(1, {rec, 64}), 1);
}

// The ring as the next boot scans it: its records (large + small), nothing dirty.
void check_rings(GuardedDisk& d, unsigned large, unsigned small) {
    RunIo io(d);
    ringlog::Ring bb(io, flash::kBbRingBase, flash::kBbRingSectors, flash::kBbRingKind);
    bb.scan();
    unsigned nb = 0;
    bb.each([&](const ringlog::Record&) { ++nb; return true; });
    CHECK_EQ(nb, large + small);
    CHECK_EQ(bb.dirty(), 0u);
}

// A 90-block volume as the device has it today: the legacy wipe done, a few files. `churn` rewrites of a small root
// file fill the superblock pair to different levels, so the grow's commit appends, compacts or splits it.
void make_base_volume(GuardedDisk& d, bool legacy_done = true, int churn = 0) {
    fs::Fs f(d, kBase, kGrown);
    CHECK_EQ(f.format() == fs::Err::Ok, 1);
    CHECK_EQ(f.mount() == fs::Err::Ok, 1);
    for (int i = 0; i < churn; ++i) f.write_file("/rd.rec", sv(std::string(10, char('0' + i % 10))));
    if (legacy_done) f.write_file(fsgrow::kLegacyMarker, sv("1"));
    CHECK_EQ(f.write_file("/big", sv(std::string(3000, 'b'))) == fs::Err::Ok, 1);
    CHECK_EQ(f.write_file("/usb.cfg", sv(std::string("K2US\x01\xfe\0\0", 8))) == fs::Err::Ok, 1);
    f.unmount();
}

void check_files(fs::Fs& f) {
    CHECK_COND(slurp(f, "/big") == std::string(3000, 'b'));
    CHECK_COND(slurp(f, "/usb.cfg") == std::string("K2US\x01\xfe\0\0", 8));
}

void test_blank_run_grows() {
    GuardedDisk d;
    make_base_volume(d);
    fs::Fs f(d, kBase, kGrown);
    Env env{d};
    bool formatted = true;
    CHECK_EQ(fsgrow::mount(f, env, formatted) == fs::Err::Ok, 1);
    CHECK_EQ(formatted, 0);
    CHECK_EQ(f.block_count(), kBase);
    CHECK_EQ(d.open, 0);                                  // a 90-block volume does not open the run
    const fsgrow::Result r = fsgrow::grow(f, env, true);
    CHECK_EQ(int(r.outcome), int(fsgrow::Outcome::Grown));
    CHECK_EQ(f.block_count(), kGrown);
    CHECK_EQ(f.exists(fsgrow::kIntent), 0);               // the intent is gone once the superblock says 111
    check_files(f);
    // The new blocks take data: more than the 90-block volume could hold.
    unsigned n = 0;
    for (; n < 200; ++n) {
        char p[16];
        std::snprintf(p, sizeof p, "/f%u", n);
        if (f.write_file(p, sv(std::string(2048, 'x'))) != fs::Err::Ok) break;
    }
    CHECK_EQ(n > kBase, 1);
    CHECK_EQ(d.violations, 0);
    // Booting again: the grown volume mounts at 111 and opens the run itself; grow() has nothing to do.
    fs::Fs g(d, kBase, kGrown);
    Env env2{d};
    d.open = false;
    CHECK_EQ(fsgrow::mount(g, env2, formatted) == fs::Err::Ok, 1);
    CHECK_EQ(formatted, 0);
    CHECK_EQ(g.block_count(), kGrown);
    CHECK_EQ(d.open, 1);
    CHECK_EQ(int(fsgrow::grow(g, env2, true).outcome), int(fsgrow::Outcome::AlreadyGrown));
    check_files(g);
    CHECK_EQ(d.violations, 0);
}

// One page of the run holds data that is not ours: no grow, the page and the run stay closed, the reason names it.
void test_data_in_the_run_blocks_the_grow() {
    for (std::uint32_t page : {flash::kFsRunBase, 0x080F0000u, flash::kFsRunEnd - flash::kSectorSize}) {
        GuardedDisk d;
        make_base_volume(d);
        d.at(page + 6) = 0x5A;
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = true;
        CHECK_EQ(fsgrow::mount(f, env, formatted) == fs::Err::Ok, 1);
        const fsgrow::Result r = fsgrow::grow(f, env, true);
        CHECK_EQ(int(r.outcome), int(fsgrow::Outcome::NotBlank));
        CHECK_EQ(r.addr, page);
        CHECK_EQ(f.block_count(), kBase);
        CHECK_EQ(env.opens, 0);
        CHECK_EQ(f.exists(fsgrow::kIntent), 0);
        CHECK_EQ(d.at(page + 6), 0x5A);
        check_files(f);
    }
}

// Before the legacy wipe has run (marker /.legacy missing) the run may still hold our old raw stores: no grow yet.
void test_no_grow_before_the_legacy_wipe() {
    GuardedDisk d;
    make_base_volume(d, false);
    fs::Fs f(d, kBase, kGrown);
    Env env{d};
    bool formatted = true;
    fsgrow::mount(f, env, formatted);
    CHECK_EQ(int(fsgrow::grow(f, env, true).outcome), int(fsgrow::Outcome::LegacyPending));
    CHECK_EQ(f.block_count(), kBase);
    CHECK_EQ(env.opens, 0);
}

// The rings' sectors of an earlier grown layout are ours: a valid header of the ring's own kind does not block the grow,
// and the rings scan with their old records after it. Anything else in a ring sector still blocks.
void test_our_rings_do_not_block_the_grow() {
    {
        GuardedDisk d;
        make_base_volume(d);
        stage_rings(d);
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = true;
        CHECK_EQ(fsgrow::mount(f, env, formatted) == fs::Err::Ok, 1);
        const fsgrow::Result r = fsgrow::grow(f, env, true);
        CHECK_EQ(int(r.outcome), int(fsgrow::Outcome::Grown));
        CHECK_EQ(f.block_count(), kGrown);
        check_files(f);
        check_rings(d, 3, 2);
        CHECK_EQ(d.violations, 0);
    }
    const std::uint32_t blank_card = flash::kBbRingBase + 10 * flash::kSectorSize;   // a blank debug-ring sector
    {   // a foreign byte in a blank ring sector
        GuardedDisk d;
        make_base_volume(d);
        stage_rings(d);
        d.at(blank_card + 3) = 0x5A;
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = true;
        fsgrow::mount(f, env, formatted);
        const fsgrow::Result r = fsgrow::grow(f, env, true);
        CHECK_EQ(int(r.outcome), int(fsgrow::Outcome::NotBlank));
        CHECK_EQ(r.addr, blank_card);
        CHECK_EQ(env.opens, 0);
    }
    {   // a card-ring header in the debug ring is not the debug ring's own
        GuardedDisk d;
        make_base_volume(d);
        RunIo io(d);
        ringlog::Ring wrong(io, blank_card, 1, flash::kCardRingKind);
        wrong.scan();
        CHECK_EQ(wrong.append(1, {reinterpret_cast<const std::uint8_t*>("ab"), 2}), 1);
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = true;
        fsgrow::mount(f, env, formatted);
        const fsgrow::Result r = fsgrow::grow(f, env, true);
        CHECK_EQ(int(r.outcome), int(fsgrow::Outcome::NotBlank));
        CHECK_EQ(r.addr, blank_card);
    }
    {   // a fresh format over our own rings takes the grown size and keeps them
        GuardedDisk d;
        stage_rings(d);
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = false;
        CHECK_EQ(fsgrow::mount(f, env, formatted) == fs::Err::Ok, 1);
        CHECK_EQ(formatted, 1);
        CHECK_EQ(f.block_count(), kGrown);
        check_rings(d, 3, 2);
    }
}

// Reclaim: blocks of an orphaned earlier volume in the volume part of the run, our rings behind them. Without the confirm
// it only names what it would erase; with it, it erases exactly those sectors (rings, base volume and kept pages untouched)
// and the next boot grows with the old records.
void test_reclaim_frees_the_volume_part() {
    GuardedDisk d;
    make_base_volume(d);
    stage_rings(d);
    const std::uint32_t a0 = flash::fs_block_addr(flash::kFsBlocks + 2), a1 = flash::fs_block_addr(flash::kFsVolumeBlocks - 1);
    d.at(a0 + 9) = 0x01;
    d.at(a1) = 0x02;
    const std::vector<std::uint8_t> rings(&d.at(flash::kBbRingBase), &d.at(flash::kBbRingBase) + flash::kRingSectors * flash::kSectorSize);
    const std::vector<std::uint8_t> base(d.ram.image().begin(), d.ram.image().begin() + kBase * fs::kBlockSize);
    {
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = true;
        fsgrow::mount(f, env, formatted);
        CHECK_EQ(int(fsgrow::grow(f, env, true).outcome), int(fsgrow::Outcome::NotBlank));
        fsgrow::ReclaimResult r = fsgrow::reclaim(f, env, false, true);
        CHECK_EQ(int(r.outcome), int(fsgrow::Reclaim::WouldErase));
        CHECK_EQ(r.addr, a0);
        CHECK_EQ(r.sectors, 2u);
        CHECK_EQ(env.erases, 0);
        CHECK_EQ(env.opens, 0);
        CHECK_EQ(d.at(a0 + 9), 0x01);
        r = fsgrow::reclaim(f, env, true, true);
        CHECK_EQ(int(r.outcome), int(fsgrow::Reclaim::Erased));
        CHECK_EQ(r.addr, a0);
        CHECK_EQ(r.sectors, 2u);
        CHECK_EQ(env.erases, 2);
        CHECK_EQ(fsgrow::first_not_free(env, true), 0u);
        CHECK_EQ(int(fsgrow::reclaim(f, env, true, true).outcome), int(fsgrow::Reclaim::NotNeeded));   // nothing left to erase
        CHECK_EQ(std::equal(rings.begin(), rings.end(), &d.at(flash::kBbRingBase)), 1);
        CHECK_EQ(std::equal(base.begin(), base.end(), d.ram.image().begin()), 1);
        CHECK_EQ(d.violations, 0);
    }
    d.open = false;   // the reboot
    fs::Fs f(d, kBase, kGrown);
    Env env{d};
    bool formatted = true;
    fsgrow::mount(f, env, formatted);
    CHECK_EQ(int(fsgrow::grow(f, env, true).outcome), int(fsgrow::Outcome::Grown));
    check_files(f);
    check_rings(d, 3, 2);
}

// Reclaim refuses what an erase of the volume part cannot fix, and a volume that needs nothing.
void test_reclaim_refusals() {
    {   // a foreign ring sector: erasing the volume part would not unblock the grow
        GuardedDisk d;
        make_base_volume(d);
        d.at(flash::fs_block_addr(flash::kFsBlocks)) = 0x01;
        const std::uint32_t ring = flash::kBbRingBase + 3 * flash::kSectorSize;
        d.at(ring + 1) = 0x02;
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = true;
        fsgrow::mount(f, env, formatted);
        const fsgrow::ReclaimResult r = fsgrow::reclaim(f, env, true, true);
        CHECK_EQ(int(r.outcome), int(fsgrow::Reclaim::RingNotOurs));
        CHECK_EQ(r.addr, ring);
        CHECK_EQ(env.erases, 0);
        CHECK_EQ(env.opens, 0);
    }
    {   // legacy wipe pending: the run may still hold our old raw stores
        GuardedDisk d;
        make_base_volume(d, false);
        d.at(flash::fs_block_addr(flash::kFsBlocks)) = 0x01;
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = true;
        fsgrow::mount(f, env, formatted);
        CHECK_EQ(int(fsgrow::reclaim(f, env, true, true).outcome), int(fsgrow::Reclaim::LegacyPending));
        CHECK_EQ(env.erases, 0);
    }
    {   // grown: nothing to reclaim
        GuardedDisk d;
        make_base_volume(d);
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = true;
        fsgrow::mount(f, env, formatted);
        fsgrow::grow(f, env, true);
        CHECK_EQ(int(fsgrow::reclaim(f, env, true, true).outcome), int(fsgrow::Reclaim::NotNeeded));
        CHECK_EQ(env.erases, 0);
    }
    {   // not mounted
        GuardedDisk d;
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        CHECK_EQ(int(fsgrow::reclaim(f, env, true, true).outcome), int(fsgrow::Reclaim::NotMounted));
    }
}

// A fresh format (nothing mounts) takes 111 blocks only on a blank run (the ring logs' sectors included), and then needs
// no legacy wipe: a blank run holds no old store. Data in the run: 90 blocks, the data untouched.
void test_fresh_format_size_follows_the_proof() {
    {
        GuardedDisk d;
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = false;
        CHECK_EQ(fsgrow::mount(f, env, formatted) == fs::Err::Ok, 1);
        CHECK_EQ(formatted, 1);
        CHECK_EQ(f.block_count(), kGrown);
        CHECK_EQ(d.open, 1);
        CHECK_EQ(f.exists(fsgrow::kLegacyMarker), 1);
        CHECK_EQ(d.violations, 0);
    }
    {
        GuardedDisk d;
        d.at(0x080E6000) = 'K';
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = false;
        CHECK_EQ(fsgrow::mount(f, env, formatted) == fs::Err::Ok, 1);
        CHECK_EQ(formatted, 1);
        CHECK_EQ(f.block_count(), kBase);
        CHECK_EQ(d.open, 0);
        CHECK_EQ(f.exists(fsgrow::kLegacyMarker), 0);     // the legacy import and wipe still have their turn
        CHECK_EQ(d.at(0x080E6000), 'K');
        CHECK_EQ(d.violations, 0);
    }
    {   // a byte in a ring sector counts too: the rings start on proven-blank sectors only
        GuardedDisk d;
        d.at(flash::kBbRingBase + 100) = 0x42;
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = false;
        CHECK_EQ(fsgrow::mount(f, env, formatted) == fs::Err::Ok, 1);
        CHECK_EQ(f.block_count(), kBase);
        CHECK_EQ(d.open, 0);
    }
}

// First boot after the app region grew (fs base 0x080B3000 -> kFsBase): the new block 0 is old block kShift, the old
// superblock pair lies under the application. Whatever the old blocks hold, nothing mounts and the volume is formatted.
constexpr std::uint32_t kOldBlocks = 90;
constexpr std::uint32_t kShift = (flash::kFsBase - 0x080B3000u) / flash::kSectorSize;
static_assert(kShift == 24 && kShift + kBase == kOldBlocks);

void stage_old_volume(GuardedDisk& d) {
    RamDisk old(kOldBlocks);
    fs::Fs f(old, kOldBlocks);
    CHECK_EQ(f.format() == fs::Err::Ok, 1);
    CHECK_EQ(f.mount() == fs::Err::Ok, 1);
    f.mkdir("/emk");
    for (int i = 0; i < 60; ++i) {   // enough churn that live data and metadata pairs sit above the shift
        const std::string p = "/emk/" + std::to_string(1000 + i % 30) + ".emk";
        CHECK_EQ(f.write_file(p.c_str(), sv(std::string(1500, char('a' + i % 26)))) == fs::Err::Ok, 1);
    }
    f.write_file(fsgrow::kLegacyMarker, sv("1"));
    f.unmount();
    std::memcpy(d.ram.image().data(), old.image().data() + std::size_t(kShift) * fs::kBlockSize,
                std::size_t(kBase) * fs::kBlockSize);
}

// The older layouts' rings: the card ring (22 sectors from 0x080EE800, kind 'C') with `cards` records and the Black Box
// ring (12 sectors from 0x080F9800, the debug ring's top) with 2 records.
constexpr std::uint32_t kOldBbBase = 0x080F9800;
void stage_old_rings(GuardedDisk& d, int cards) {
    RunIo io(d);
    ringlog::Ring c(io, flash::kOldCardRingBase, flash::kOldCardRingSectors, flash::kCardRingKind);
    c.scan();
    const std::uint8_t rec[1200] = {3};
    for (int i = 0; i < cards; ++i) CHECK_EQ(c.append(1, rec), 1);
    ringlog::Ring bb(io, kOldBbBase, 12, flash::kBbRingKind);
    bb.scan();
    for (int i = 0; i < 2; ++i) CHECK_EQ(bb.append(1, {rec, 100}), 1);
}

bool old_card_sectors_blank(GuardedDisk& d) {
    Env env{d};
    for (std::uint32_t i = 0; i < flash::kOldCardRingSectors; i++)
        if (!env.blank(flash::kOldCardRingBase + i * flash::kSectorSize)) return false;
    return true;
}

void test_old_layout_volume_is_formatted() {
    {   // run blank: the new volume takes the ring layout at once
        GuardedDisk d;
        stage_old_volume(d);
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = false;
        CHECK_EQ(fsgrow::mount(f, env, formatted) == fs::Err::Ok, 1);
        CHECK_EQ(formatted, 1);
        CHECK_EQ(f.block_count(), kGrown);
        CHECK_EQ(f.exists("/emk"), 0);
        CHECK_EQ(f.write_file("/usb.cfg", sv("K2US")) == fs::Err::Ok, 1);
        CHECK_EQ(d.violations, 0);
    }
    {   // run still holds an old grown volume's blocks: no proof, the base size only and the run stays closed
        GuardedDisk d;
        stage_old_volume(d);
        d.at(flash::kFsRunBase + 8) = 0x00;
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = false;
        CHECK_EQ(fsgrow::mount(f, env, formatted) == fs::Err::Ok, 1);
        CHECK_EQ(formatted, 1);
        CHECK_EQ(f.block_count(), kBase);
        CHECK_EQ(d.open, 0);
        f.write_file(fsgrow::kLegacyMarker, sv("1"));
        CHECK_EQ(int(fsgrow::grow(f, env, true).outcome), int(fsgrow::Outcome::NotBlank));
        CHECK_EQ(d.violations, 0);
    }
}

// An older unit whose run holds only our rings (the old card ring and Black Box ring): the format takes the base (the
// cards would be overwritten), the grow waits for the cards' move, then erases the old card sectors and grows; the
// Black Box records scan in the debug ring. A cut after the intent, some card sectors erased, resumes.
void test_old_rings_wait_for_the_card_move() {
    for (int cut = 0; cut < 2; ++cut) {
        GuardedDisk d;
        stage_old_volume(d);
        stage_old_rings(d, 5);
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = false;
        CHECK_EQ(fsgrow::mount(f, env, formatted) == fs::Err::Ok, 1);
        CHECK_EQ(formatted, 1);
        CHECK_EQ(f.block_count(), kBase);
        CHECK_EQ(d.open, 0);
        CHECK_EQ(fsgrow::old_cards(env), 1);
        f.write_file(fsgrow::kLegacyMarker, sv("1"));   // wipe_legacy's turn on the device
        CHECK_EQ(int(fsgrow::grow(f, env, false).outcome), int(fsgrow::Outcome::CardsPending));
        CHECK_EQ(env.opens, 0);
        CHECK_EQ(f.exists(fsgrow::kIntent), 0);
        CHECK_EQ(old_card_sectors_blank(d), 0);
        if (cut) {   // the intent committed, two card sectors erased, then the cut
            f.write_file(fsgrow::kIntent, sv("1"));
            d.open = true;
            env.erase(flash::kOldCardRingBase);
            env.erase(flash::kOldCardRingBase + flash::kSectorSize);
            d.open = false;
        }
        const fsgrow::Result r = fsgrow::grow(f, env, true);
        CHECK_EQ(int(r.outcome), int(fsgrow::Outcome::Grown));
        CHECK_EQ(r.resumed, cut == 1);
        CHECK_EQ(r.cards_erased > 0, 1);
        CHECK_EQ(f.block_count(), kGrown);
        CHECK_EQ(old_card_sectors_blank(d), 1);
        check_rings(d, 0, 2);
        CHECK_EQ(d.violations, 0);
    }
}

// The real unit: stale blocks of the old volume in the volume part of the run, the old rings behind them. Base volume,
// the grow is blocked; reclaim waits for the card move, then erases the volume part; the next boot erases the rest of
// the old card ring and grows with the Black Box records.
void test_old_unit_with_stale_blocks_reclaims_after_the_move() {
    GuardedDisk d;
    stage_old_volume(d);
    stage_old_rings(d, 5);
    d.at(flash::kFsRunBase + 8) = 0x00;
    {
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = false;
        CHECK_EQ(fsgrow::mount(f, env, formatted) == fs::Err::Ok, 1);
        CHECK_EQ(f.block_count(), kBase);
        f.write_file(fsgrow::kLegacyMarker, sv("1"));
        const fsgrow::Result g = fsgrow::grow(f, env, false);
        CHECK_EQ(int(g.outcome), int(fsgrow::Outcome::NotBlank));
        CHECK_EQ(g.addr, flash::kFsRunBase);
        CHECK_EQ(int(fsgrow::reclaim(f, env, true, false).outcome), int(fsgrow::Reclaim::CardsPending));
        CHECK_EQ(env.erases, 0);
        const fsgrow::ReclaimResult r = fsgrow::reclaim(f, env, true, true);
        CHECK_EQ(int(r.outcome), int(fsgrow::Reclaim::Erased));
        CHECK_EQ(r.sectors, 6u);   // the stale block and the 5 card sectors (one 1200 B record each)
        CHECK_EQ(d.violations, 0);
    }
    d.open = false;   // the reboot
    fs::Fs f(d, kBase, kGrown);
    Env env{d};
    bool formatted = true;
    fsgrow::mount(f, env, formatted);
    CHECK_EQ(formatted, 0);
    const fsgrow::Result r = fsgrow::grow(f, env, true);
    CHECK_EQ(int(r.outcome), int(fsgrow::Outcome::Grown));
    CHECK_EQ(old_card_sectors_blank(d), 1);
    check_rings(d, 0, 2);
    CHECK_EQ(d.violations, 0);
}

// A grow cut short after its intent was committed may leave our own half-written blocks in the run: the intent says the
// run was proven blank before, so the next boot grows without asking the run again. Without the intent the same bytes
// block the grow.
void test_intent_resumes_over_our_own_leftovers() {
    GuardedDisk d;
    make_base_volume(d);
    {
        fs::Fs f(d, kBase, kGrown);
        f.mount();
        f.write_file(fsgrow::kIntent, sv("1"));
        f.unmount();
    }
    d.at(0x080E8000) = 0x00;
    fs::Fs f(d, kBase, kGrown);
    Env env{d};
    bool formatted = true;
    fsgrow::mount(f, env, formatted);
    CHECK_EQ(int(fsgrow::grow(f, env, true).outcome), int(fsgrow::Outcome::Grown));
    CHECK_EQ(f.block_count(), kGrown);
    CHECK_EQ(f.exists(fsgrow::kIntent), 0);
    check_files(f);
}

// A power cut at every program and erase of the grow: the next boot mounts 90 or 111 blocks (never a format), every
// file is intact, and the grow then completes.
int power_cut_sweep(int churn, bool* compacted) {
    GuardedDisk ref;
    make_base_volume(ref, true, churn);
    int total = 0;
    {
        GuardedDisk d;
        d.ram.image() = ref.ram.image();
        fs::Fs f(d, kBase, kGrown);
        Env env{d};
        bool formatted = true;
        fsgrow::mount(f, env, formatted);
        d.ram.reset_counters();
        CHECK_EQ(int(fsgrow::grow(f, env, true).outcome), int(fsgrow::Outcome::Grown));
        total = d.ram.ops_done();
        if (compacted) *compacted = d.ram.erases > 0;
    }
    CHECK_EQ(total > 2, 1);
    int at_base = 0, at_grown = 0;
    for (int cut = 0; cut <= total; ++cut) {
        GuardedDisk d;
        d.ram.image() = ref.ram.image();
        {
            fs::Fs f(d, kBase, kGrown);
            Env env{d};
            bool formatted = true;
            fsgrow::mount(f, env, formatted);
            d.ram.cut_after(cut);
            fsgrow::grow(f, env, true);
        }
        d.ram.revive();
        d.open = false;                                   // a reboot closes the run again
        fs::Fs g(d, kBase, kGrown);
        Env env{d};
        bool formatted = true;
        CHECK_EQ(fsgrow::mount(g, env, formatted) == fs::Err::Ok, 1);
        CHECK_EQ(formatted, 0);
        CHECK_EQ(g.block_count() == kBase || g.block_count() == kGrown, 1);
        (g.block_count() == kBase ? at_base : at_grown)++;
        check_files(g);
        const fsgrow::Outcome o = fsgrow::grow(g, env, true).outcome;
        CHECK_EQ(o == fsgrow::Outcome::Grown || o == fsgrow::Outcome::AlreadyGrown, 1);
        CHECK_EQ(g.block_count(), kGrown);
        CHECK_EQ(g.exists(fsgrow::kIntent), 0);
        check_files(g);
        CHECK_EQ(d.violations, 0);
    }
    CHECK_EQ(at_base > 0, 1);
    CHECK_EQ(at_grown > 0, 1);
    return total;
}

void test_power_cut_sweep_during_the_grow() {
    int points = 0, levels = 0, compactions = 0;
    for (int churn = 0; churn <= 160; ++churn, ++levels) {
        bool compacted = false;
        points += power_cut_sweep(churn, &compacted) + 1;
        compactions += compacted;
    }
    std::printf("[grow] power-cut sweeps over %d fill levels of the superblock pair: %d cut points, %d levels compact the pair "
                "during the grow\n", levels, points, compactions);
    CHECK_EQ(compactions > 0, 1);   // the sweep covers a grow whose commits erase and rewrite the pair, not only appends
}

}  // namespace

int main() {
    test_fs_mounts_both_sizes_and_grows();
    test_fs_refuses_a_foreign_block_count();
    test_grown_volume_uses_the_new_blocks();
    test_blank_run_grows();
    test_data_in_the_run_blocks_the_grow();
    test_no_grow_before_the_legacy_wipe();
    test_our_rings_do_not_block_the_grow();
    test_reclaim_frees_the_volume_part();
    test_reclaim_refusals();
    test_fresh_format_size_follows_the_proof();
    test_old_layout_volume_is_formatted();
    test_old_rings_wait_for_the_card_move();
    test_old_unit_with_stale_blocks_reclaims_after_the_move();
    test_intent_resumes_over_our_own_leftovers();
    test_power_cut_sweep_during_the_grow();
    return test_report("test_fs_grow");
}
