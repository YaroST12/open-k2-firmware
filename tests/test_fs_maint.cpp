// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// fs check / fs scrub (k2/core/fs_maint.hpp): the read-only health readout and the repack + free-block scrub.
#include <array>
#include <cstdio>

#include "k2/core/fs.hpp"
#include "k2/core/fs_maint.hpp"
#include "k2/core/packstore.hpp"
#include "ramdisk.hpp"
#include "test_util.h"

namespace ps = k2::packstore;
namespace fm = k2::fsmaint;

namespace {
constexpr std::uint32_t kBlocks = 40;

struct Vol {
    k2test::RamDisk disk{kBlocks};
    k2::fs::Fs fs{disk, kBlocks};
    std::array<std::uint8_t, ps::kWork> work{};
    ps::Store card{fs, "/rc", "card", ps::kJournalFloor};
    ps::Store emk{fs, "/emk", "emk", ps::kJournalFloor};
    Vol() {
        bool formatted = false;
        fs.mount_or_format(formatted);
    }
};

void fill(ps::Store& s, std::array<std::uint8_t, ps::kWork>& w, int n, std::size_t len) {
    std::array<std::uint8_t, 600> d{};
    for (int k = 1; k <= n; k++) {
        d.fill(std::uint8_t(k));
        CHECK_EQ(int(s.put(std::uint16_t(k), {d.data(), len}, w)), int(ps::Err::Ok));
    }
}
}  // namespace

// The check counts each store's files, records and bad records, the volume's use, and whether the floor still holds.
void test_check_counts() {
    Vol v;
    fill(v.card, v.work, 6, 250);
    fill(v.emk, v.work, 3, 100);
    const fm::Check c = fm::check(v.fs, v.card, v.emk, v.work);
    CHECK_EQ(c.ok, true);
    CHECK_EQ(c.total, kBlocks);
    CHECK_COND(c.used >= 2 && c.used < kBlocks);
    CHECK_EQ(c.floor_ok, true);
    CHECK_EQ(c.card.records, 6);
    CHECK_COND(c.card.files >= 1);
    CHECK_EQ(c.card.bad, 0);
    CHECK_EQ(c.emk.records, 3);
    CHECK_EQ(c.emk.bad, 0);
    const auto prog = v.disk.progs, erase = v.disk.erases;
    fm::check(v.fs, v.card, v.emk, v.work);
    CHECK_EQ(v.disk.progs, prog);   // read-only
    CHECK_EQ(v.disk.erases, erase);
}

// A corrupt record shows as bad; an empty volume reads zero everywhere.
void test_check_bad_and_empty() {
    Vol v;
    fm::Check c = fm::check(v.fs, v.card, v.emk, v.work);
    CHECK_EQ(c.ok, true);
    CHECK_EQ(c.card.records + c.emk.records, 0);
    CHECK_EQ(c.card.files + c.emk.files, 0);
    fill(v.card, v.work, 2, 40);
    char p[k2::fs::kPathMax];
    bool found = false;
    v.fs.list("/rc", [&](const k2::fs::Info& i) {
        if (i.dir || found) return true;
        std::snprintf(p, sizeof p, "/rc/%s", i.name);
        found = true;
        return false;
    });
    CHECK_EQ(found, true);
    std::size_t n = 0;
    CHECK_EQ(int(v.fs.read_file(p, v.work, n)), int(k2::fs::Err::Ok));
    v.work[n - 1] ^= 0xFF;   // the last record's data: its CRC fails
    CHECK_EQ(int(v.fs.write_file(p, {v.work.data(), n})), int(k2::fs::Err::Ok));
    c = fm::check(v.fs, v.card, v.emk, v.work);
    CHECK_EQ(c.card.bad, 1);
    CHECK_EQ(c.card.records, 1);
}

// The scrub repacks both stores and erases dirty free blocks; the records all survive.
void test_scrub_keeps_every_record() {
    Vol v;
    fill(v.card, v.work, 12, 250);
    for (int k = 1; k <= 12; k += 2) CHECK_EQ(int(v.card.remove(std::uint16_t(k), v.work)), int(ps::Err::Ok));
    fill(v.emk, v.work, 4, 100);
    const fm::Scrub s = fm::scrub(v.fs, v.card, v.emk, v.work);
    CHECK_EQ(s.ok, true);
    CHECK_EQ(s.total, kBlocks);
    CHECK_COND(s.used >= 2);
    const fm::Check c = fm::check(v.fs, v.card, v.emk, v.work);
    CHECK_EQ(c.card.records, 6);
    CHECK_EQ(c.emk.records, 4);
    CHECK_EQ(c.card.bad + c.emk.bad, 0);
    CHECK_EQ(s.used, c.used);
}

// fs compact packs every metadata pair and fs grow takes the blocks a bigger image gave the volume; neither loses a record.
void test_compact_and_grow_keep_the_records() {
    k2test::RamDisk disk{kBlocks};
    std::array<std::uint8_t, ps::kWork> work{};
    {
        k2::fs::Fs small{disk, kBlocks - 8, kBlocks};
        bool formatted = false;
        CHECK_EQ(int(small.compact()), int(k2::fs::Err::NotReady));
        CHECK_EQ(int(small.grow()), int(k2::fs::Err::NotReady));
        small.mount_or_format(formatted);
        ps::Store s{small, "/rc", "card", ps::kJournalFloor};
        fill(s, work, 6, 250);
        const auto erase = disk.erases;
        CHECK_EQ(int(small.compact()), int(k2::fs::Err::Ok));
        CHECK_COND(disk.erases > erase);
        CHECK_EQ(small.grown(), false);
        CHECK_EQ(int(small.grow()), int(k2::fs::Err::Ok));
        CHECK_COND(small.grown() && small.block_count() == kBlocks);
        const auto prog = disk.progs;
        CHECK_EQ(int(small.grow()), int(k2::fs::Err::Ok));        // already there: nothing written
        CHECK_EQ(disk.progs, prog);
    }
    {
        k2::fs::Fs old{disk, kBlocks - 8};                        // an image that does not know the bigger size
        CHECK_EQ(int(old.mount()), int(k2::fs::Err::Invalid));
    }
    k2::fs::Fs fs{disk, kBlocks - 8, kBlocks};
    CHECK_EQ(int(fs.mount()), int(k2::fs::Err::Ok));
    CHECK_EQ(fs.grown(), true);
    ps::Store s{fs, "/rc", "card", ps::kJournalFloor}, none{fs, "/emk", "emk", ps::kJournalFloor};
    CHECK_EQ(fm::check(fs, s, none, work).card.records, 6);
    k2test::RamDisk plain{kBlocks};
    k2::fs::Fs fixed{plain, kBlocks};
    bool formatted = false;
    fixed.mount_or_format(formatted);
    CHECK_EQ(int(fixed.grow()), int(k2::fs::Err::Invalid));       // no bigger size to take
}

int main() {
    test_check_counts();
    test_check_bad_and_empty();
    test_scrub_keeps_every_record();
    test_compact_and_grow_keep_the_records();
    return test_report("test_fs_maint");
}
