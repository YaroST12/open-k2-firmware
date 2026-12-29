// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for k2::fs (littlefs over a NOR-semantics RAM disk): mount/format, whole-file round trips,
// atomic replace, append, listing, tmp cleanup, and a power-cut sweep over every program/erase of a write.
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "k2/core/fs.hpp"
#include "ramdisk.hpp"
#include "test_tier.hpp"
#include "test_util.h"

using namespace k2;
using k2test::RamDisk;

namespace {

constexpr std::uint32_t kBlocks = 96;

std::span<const std::uint8_t> sv(const std::string& s) { return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()}; }

std::string slurp(fs::Fs& f, const char* path, fs::Err* e = nullptr) {
    std::array<std::uint8_t, 4096> buf{};
    std::size_t n = 0;
    const fs::Err r = f.read_file(path, buf, n);
    if (e) *e = r;
    return r == fs::Err::Ok ? std::string(reinterpret_cast<char*>(buf.data()), n) : std::string();
}

// A bad spot mid-file: littlefs moves the file's block, copying what was written so far: the start from the flash, the rest
// from the file's cache (programmed, not flushed yet). A mapped volume must still take those bytes from the cache.
void test_relocation_copies_the_unflushed_bytes() {
    for (int mapped = 0; mapped < 2; ++mapped) {
        RamDisk d(kBlocks);
        d.map_on(mapped != 0);
        fs::Fs f(d, kBlocks);
        bool formatted = false;
        CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
        lfs_file_t file{};
        std::array<std::uint8_t, fs::kCache> cache{};
        const lfs_file_config cfg{.buffer = cache.data(), .attrs = nullptr, .attr_count = 0};
        CHECK_EQ(lfs_file_opencfg(&f.raw(), &file, "/big", LFS_O_WRONLY | LFS_O_CREAT, &cfg), 0);
        std::string data(600, 0);
        for (std::size_t i = 0; i < data.size(); ++i) data[i] = char(i * 13 + 1);
        // 200 + 200 bytes: the first 256 are flushed, 144 wait in the cache; the third write fills it and that flush fails
        CHECK_EQ(lfs_file_write(&f.raw(), &file, data.data(), 200), 200);
        CHECK_EQ(lfs_file_write(&f.raw(), &file, data.data() + 200, 200), 200);
        d.corrupt_prog = 0;
        CHECK_EQ(lfs_file_write(&f.raw(), &file, data.data() + 400, 200), 200);
        CHECK_EQ(d.corrupt_prog, -1);   // the bad spot was hit
        CHECK_EQ(lfs_file_close(&f.raw(), &file), 0);
        fs::Err e{};
        CHECK_EQ(slurp(f, "/big", &e) == data, 1);
        CHECK_EQ(e == fs::Err::Ok, 1);
    }
}

// The fetch cache skips the CRC of metadata commits it verified before; every change still shows at once: a new commit in the
// same directory, a replace by rename, an append, a removal, and writes through a second open handle.
void test_fetch_cache_sees_every_write() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool formatted = false;
    CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
    lfs_t& l = f.raw();
    auto size = [&](const char* p) { lfs_info i{}; return lfs_stat(&l, p, &i) == 0 ? long(i.size) : -1L; };
    const auto h0 = f.lfs_count().fc_hits;
    CHECK_EQ(f.write_file("/x", sv("one")) == fs::Err::Ok, 1);
    CHECK_EQ(size("/x"), 3L);
    CHECK_EQ(f.append_file("/x", sv("two")) == fs::Err::Ok, 1);
    CHECK_EQ(size("/x"), 6L);
    CHECK_EQ(slurp(f, "/x") == "onetwo", 1);
    CHECK_EQ(f.write_file("/x", sv(std::string(700, 'q'))) == fs::Err::Ok, 1);   // a data block, replaced by rename
    CHECK_EQ(size("/x"), 700L);
    CHECK_EQ(f.write_file("/s", sv("ab")) == fs::Err::Ok, 1);
    CHECK_EQ(f.rewrite_file("/s", sv("cd")) == fs::Err::Ok, 1);
    CHECK_EQ(slurp(f, "/s") == "cd", 1);
    CHECK_EQ(f.remove("/x") == fs::Err::Ok, 1);
    CHECK_EQ(size("/x"), -1L);
    // two handles: what one syncs, a stat and the other handle see
    lfs_file_t a{}, b{};
    std::array<std::uint8_t, fs::kCache> ca{}, cb{};
    const lfs_file_config fa{.buffer = ca.data(), .attrs = nullptr, .attr_count = 0};
    const lfs_file_config fb{.buffer = cb.data(), .attrs = nullptr, .attr_count = 0};
    CHECK_EQ(lfs_file_opencfg(&l, &a, "/y", LFS_O_WRONLY | LFS_O_CREAT, &fa), 0);
    CHECK_EQ(lfs_file_write(&l, &a, "0123456789", 10), 10);
    CHECK_EQ(lfs_file_sync(&l, &a), 0);
    CHECK_EQ(size("/y"), 10L);
    CHECK_EQ(lfs_file_opencfg(&l, &b, "/y", LFS_O_RDONLY, &fb), 0);
    CHECK_EQ(lfs_file_size(&l, &b), 10);
    CHECK_EQ(lfs_file_write(&l, &a, "abcde", 5), 5);
    CHECK_EQ(lfs_file_sync(&l, &a), 0);
    CHECK_EQ(size("/y"), 15L);
    char got[16] = {};
    CHECK_EQ(lfs_file_read(&l, &b, got, sizeof got), 10);   // littlefs: a handle keeps the size it opened with
    CHECK_EQ(lfs_file_close(&l, &b), 0);
    CHECK_EQ(lfs_file_opencfg(&l, &b, "/y", LFS_O_RDONLY, &fb), 0);
    CHECK_EQ(lfs_file_read(&l, &b, got, sizeof got), 15);
    CHECK_EQ(std::string(got, 15) == "0123456789abcde", 1);
    CHECK_EQ(lfs_file_close(&l, &b), 0);
    CHECK_EQ(lfs_file_close(&l, &a), 0);
    CHECK_EQ(f.lfs_count().fc_hits > h0, 1);   // the cache was in use
    f.unmount();
    CHECK_EQ(f.mount() == fs::Err::Ok, 1);
    CHECK_EQ(size("/y"), 15L);
    CHECK_EQ(slurp(f, "/s") == "cd", 1);
}

// The same work on a mapped and an unmapped disk: the same flash image, operations and CRC'd bytes, the same answers.
void test_mapped_and_unmapped_agree() {
    struct Out { std::vector<std::uint8_t> img; std::uint64_t progs, erases, halfwords; std::uint32_t crc, used; std::string reads; };
    auto run = [](bool mapped) {
        RamDisk d(kBlocks);
        d.map_on(mapped);
        fs::Fs f(d, kBlocks);
        const std::uint32_t crc0 = k2_lfs_crc_bytes;
        bool formatted = false;
        CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
        CHECK_EQ(f.mkdir("/d") == fs::Err::Ok, 1);
        std::string reads;
        for (int i = 0; i < 40; ++i) {
            const std::string p = "/d/f" + std::to_string(i % 13);
            const std::string body(std::size_t(i * 97 % 3000 + 1), char('a' + i % 26));
            CHECK_EQ(f.write_file(p.c_str(), sv(body)) == fs::Err::Ok, 1);
            CHECK_EQ(f.append_file("/log", sv(std::to_string(i))) == fs::Err::Ok, 1);
            if (i % 7 == 3) CHECK_EQ(f.remove(("/d/f" + std::to_string(i % 5)).c_str()) != fs::Err::Io, 1);
            if (i % 9 == 4) CHECK_EQ(f.rename(p.c_str(), "/d/moved") == fs::Err::Ok, 1);
            reads += slurp(f, p.c_str()) + "|" + slurp(f, "/log") + "|";
        }
        while (f.pre_erase_step(8) == fs::Err::Again) {}
        CHECK_EQ(f.write_file("/after", sv(std::string(2500, 'z'))) == fs::Err::Ok, 1);
        const std::uint32_t used = f.used_blocks();
        f.unmount();
        CHECK_EQ(f.mount() == fs::Err::Ok, 1);
        reads += slurp(f, "/after") + slurp(f, "/d/moved");
        return Out{d.image(), d.progs, d.erases, d.halfwords, k2_lfs_crc_bytes - crc0, used, reads};
    };
    const Out m = run(true), u = run(false);
    CHECK_EQ(m.img == u.img, 1);
    CHECK_EQ(m.progs, u.progs);
    CHECK_EQ(m.erases, u.erases);
    CHECK_EQ(m.halfwords, u.halfwords);
    CHECK_EQ(m.crc, u.crc);
    CHECK_EQ(m.used, u.used);
    CHECK_EQ(m.reads == u.reads, 1);
}

void test_blank_disk_formats() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    CHECK_EQ(f.mount() == fs::Err::Ok, 0);
    bool formatted = false;
    CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
    CHECK_EQ(formatted, 1);
    CHECK_EQ(f.ready(), 1);
    f.unmount();
    CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
    CHECK_EQ(formatted, 0);
}

void test_round_trip_and_replace() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    CHECK_EQ(f.mkdir("/cards") == fs::Err::Ok, 1);
    CHECK_EQ(f.mkdir("/cards") == fs::Err::Ok, 1);   // idempotent
    CHECK_EQ(f.write_file("/cards/a.json", sv("{\"a\":1}")) == fs::Err::Ok, 1);
    CHECK_STR(slurp(f, "/cards/a.json").c_str(), "{\"a\":1}");
    CHECK_EQ(f.write_file("/cards/a.json", sv("{\"a\":22}")) == fs::Err::Ok, 1);
    CHECK_STR(slurp(f, "/cards/a.json").c_str(), "{\"a\":22}");
    fs::Err e;
    slurp(f, "/cards/none.json", &e);
    CHECK_EQ(e == fs::Err::NotFound, 1);
    std::size_t n = 0;
    CHECK_EQ(f.size_of("/cards/a.json", n) == fs::Err::Ok, 1);
    CHECK_EQ(n, 8);
    CHECK_EQ(f.remove("/cards/a.json") == fs::Err::Ok, 1);
    CHECK_EQ(f.exists("/cards/a.json"), 0);
    // no ".tmp" leaks after a successful write
    int count = 0;
    f.list("/cards", [&](const fs::Info&) { ++count; return true; });
    CHECK_EQ(count, 0);
}

void test_too_big_reports_size() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    std::string big(1000, 'x');
    CHECK_EQ(f.write_file("/big", sv(big)) == fs::Err::Ok, 1);
    std::array<std::uint8_t, 100> small{};
    std::size_t n = 0;
    CHECK_EQ(f.read_file("/big", small, n) == fs::Err::TooBig, 1);
    CHECK_EQ(n, 1000);
    CHECK_STR(slurp(f, "/big").c_str(), big.c_str());   // a 1000 byte file spans several blocks
}

void test_append_and_list() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    f.mkdir("/jr");
    for (int i = 0; i < 5; ++i) CHECK_EQ(f.append_file("/jr/log.dat", sv("ab")) == fs::Err::Ok, 1);
    CHECK_STR(slurp(f, "/jr/log.dat").c_str(), "ababababab");
    f.write_file("/jr/b", sv("1"));
    f.write_file("/jr/a", sv("22"));
    std::string names;
    f.list("/jr", [&](const fs::Info& i) { names += i.name; names += ':' + std::to_string(i.size) + ' '; return true; });
    CHECK_STR(names.c_str(), "a:2 b:1 log.dat:10 ");   // sorted by name
    int seen = 0;
    f.list("/jr", [&](const fs::Info&) { return ++seen < 2; });
    CHECK_EQ(seen, 2);                                  // the callback stops the walk
}

void test_remount_keeps_files() {
    RamDisk d(kBlocks);
    {
        fs::Fs f(d, kBlocks);
        bool fm;
        f.mount_or_format(fm);
        f.write_file("/prefs.json", sv("{\"v\":1}"));
    }
    fs::Fs g(d, kBlocks);
    CHECK_EQ(g.mount() == fs::Err::Ok, 1);
    CHECK_STR(slurp(g, "/prefs.json").c_str(), "{\"v\":1}");
}

void test_clean_tmp() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    f.mkdir("/cards");
    f.write_file("/cards/x.json.tmp", sv("half"));   // what an interrupted write_file leaves
    f.write_file("/cards/y.json", sv("ok"));
    CHECK_EQ(f.clean_tmp("/cards") == fs::Err::Ok, 1);
    CHECK_EQ(f.exists("/cards/x.json.tmp"), 0);
    CHECK_EQ(f.exists("/cards/y.json"), 1);
}

// Power cut at every program/erase of an atomic replace: the file is the old content or the new one,
// the image always mounts, and a leftover .tmp never shows in a listing.
void test_power_cut_sweep_atomic_replace() {
    const std::string oldv(180, 'o'), newv(200, 'n');
    int total = 0;
    {   // how many operations does the replace take?
        RamDisk d(kBlocks);
        fs::Fs f(d, kBlocks);
        bool fm;
        f.mount_or_format(fm);
        f.write_file("/p.json", sv(oldv));
        d.reset_counters();
        f.write_file("/p.json", sv(newv));
        total = d.ops_done();
    }
    CHECK_EQ(total > 2, 1);
    for (int cut = 0; cut <= total; ++cut) {
        RamDisk d(kBlocks);
        {
            fs::Fs f(d, kBlocks);
            bool fm;
            f.mount_or_format(fm);
            f.write_file("/p.json", sv(oldv));
            d.cut_after(cut);
            f.write_file("/p.json", sv(newv));
        }
        d.revive();
        fs::Fs g(d, kBlocks);
        bool fm;
        CHECK_EQ(g.mount_or_format(fm) == fs::Err::Ok, 1);
        CHECK_EQ(fm, 0);                                  // never needs a reformat
        const std::string got = slurp(g, "/p.json");
        const bool ok = got == oldv || got == newv;
        CHECK_EQ(ok, 1);
        if (cut == total) CHECK_EQ(got == newv, 1);       // no cut: the new content landed
        g.clean_tmp("/");
        // the file system stays writable after the cut
        CHECK_EQ(g.write_file("/q.json", sv("after")) == fs::Err::Ok, 1);
    }
}

// rewrite_file: an existing small file is replaced in one commit (no .tmp, no rename), so it programs fewer bytes than
// write_file, and a power cut at any program or erase leaves the old content or the new one, never an empty file.
void test_rewrite_in_place() {
    const std::string oldv(200, 'o'), newv(200, 'n');
    std::uint64_t replace_hw = 0, rewrite_hw = 0;
    {
        RamDisk d(kBlocks);
        fs::Fs f(d, kBlocks);
        bool fm;
        f.mount_or_format(fm);
        CHECK_EQ(int(f.rewrite_file("/r.rec", sv(oldv))), int(fs::Err::Ok));   // not there yet: created
        CHECK_EQ(slurp(f, "/r.rec") == oldv, 1);
        d.reset_counters();
        f.write_file("/r.rec", sv(newv));
        replace_hw = d.halfwords;
        d.reset_counters();
        CHECK_EQ(int(f.rewrite_file("/r.rec", sv(oldv))), int(fs::Err::Ok));
        rewrite_hw = d.halfwords;
        CHECK_EQ(slurp(f, "/r.rec") == oldv, 1);
        const std::string big(fs::kInlineMax + 1, 'b');                          // over the inline limit: write_file
        CHECK_EQ(int(f.rewrite_file("/r.rec", sv(big))), int(fs::Err::Ok));
        CHECK_EQ(slurp(f, "/r.rec") == big, 1);
    }
    CHECK_COND(rewrite_hw * 3 < replace_hw * 2);
    // after `pre` earlier rewrites the log fills, so some of these commits compact the pair (an erase in the sweep)
    bool compacted = false;
    for (int pre = 0; pre < 12; ++pre) {
        auto setup = [&](RamDisk& d, fs::Fs& f) {
            bool fm;
            f.mount_or_format(fm);
            f.write_file("/r.rec", sv(oldv));
            for (int i = 0; i < pre; ++i) f.rewrite_file("/r.rec", sv(oldv));
        };
        int total = 0;
        {
            RamDisk d(kBlocks);
            fs::Fs f(d, kBlocks);
            setup(d, f);
            d.reset_counters();
            f.rewrite_file("/r.rec", sv(newv));
            total = d.ops_done();
            compacted |= d.erases > 0;
        }
        for (int cut = 0; cut <= total; ++cut) {
            RamDisk d(kBlocks);
            {
                fs::Fs f(d, kBlocks);
                setup(d, f);
                d.cut_after(cut);
                f.rewrite_file("/r.rec", sv(newv));
            }
            d.revive();
            fs::Fs g(d, kBlocks);
            CHECK_EQ(g.mount() == fs::Err::Ok, 1);
            const std::string got = slurp(g, "/r.rec");
            CHECK_EQ(got == oldv || got == newv, 1);
            if (cut == total) CHECK_EQ(got == newv, 1);
        }
    }
    CHECK_EQ(compacted, true);
}

// A rename into another directory: a power cut at any program or erase leaves the file in one place or the other, and the
// reads straight after the mount (before any write) already see that. littlefs records such a move in its global state and
// resolves it on the first write; until then a lookup in the source directory can hide the wrong entry, so mount() settles it.
void test_power_cut_sweep_rename_across_dirs() {
    const auto setup = [](fs::Fs& f) {
        bool fm;
        f.mount_or_format(fm);
        for (const char* p : {"/a1.rec", "/a2.rec", "/a3.rec"}) f.write_file(p, sv(p));
        f.mkdir("/d");
    };
    const auto move = [](fs::Fs& f) {
        f.rename("/a3.rec", "/d/3.rec");
        f.rename("/a2.rec", "/d/2.rec");
        f.rename("/a1.rec", "/d/1.rec");
    };
    int total = 0;
    {
        RamDisk d(kBlocks);
        fs::Fs f(d, kBlocks);
        setup(f);
        d.reset_counters();
        move(f);
        total = d.ops_done();
    }
    for (int cut = 0; cut <= total; ++cut) {
        RamDisk d(kBlocks);
        {
            fs::Fs f(d, kBlocks);
            setup(f);
            d.cut_after(cut);
            move(f);
        }
        d.revive();
        fs::Fs g(d, kBlocks);
        CHECK_EQ(g.mount() == fs::Err::Ok, 1);
        CHECK_EQ(g.exists("/d"), true);
        for (int i = 1; i <= 3; ++i) {
            const std::string from = "/a" + std::to_string(i) + ".rec", to = "/d/" + std::to_string(i) + ".rec";
            const bool a = g.exists(from.c_str()), b = g.exists(to.c_str());
            CHECK_EQ(a != b, true);
            CHECK_EQ(slurp(g, a ? from.c_str() : to.c_str()) == from, 1);
        }
    }
}

// A torn append leaves the old content (a littlefs commit is all or nothing).
void test_power_cut_sweep_append() {
    int total = 0;
    {
        RamDisk d(kBlocks);
        fs::Fs f(d, kBlocks);
        bool fm;
        f.mount_or_format(fm);
        f.append_file("/l.dat", sv("0123456789"));
        d.reset_counters();
        f.append_file("/l.dat", sv("ABCDEF"));
        total = d.ops_done();
    }
    for (int cut = 0; cut <= total; ++cut) {
        RamDisk d(kBlocks);
        {
            fs::Fs f(d, kBlocks);
            bool fm;
            f.mount_or_format(fm);
            f.append_file("/l.dat", sv("0123456789"));
            d.cut_after(cut);
            f.append_file("/l.dat", sv("ABCDEF"));
        }
        d.revive();
        fs::Fs g(d, kBlocks);
        CHECK_EQ(g.mount() == fs::Err::Ok, 1);
        const std::string got = slurp(g, "/l.dat");
        const bool ok = got == "0123456789" || got == "0123456789ABCDEF";
        CHECK_EQ(ok, 1);
    }
}

void test_full_disk_reports_no_space_and_recovers() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    std::string blob(1900, 'z');
    fs::Err last = fs::Err::Ok;
    int i = 0;
    for (; i < 200 && last == fs::Err::Ok; ++i) last = f.write_file(("/f" + std::to_string(i)).c_str(), sv(blob));
    CHECK_EQ(last == fs::Err::NoSpace, 1);
    CHECK_EQ(i > 60, 1);
    f.remove("/f0");
    CHECK_EQ(f.write_file("/again", sv(blob)) == fs::Err::Ok, 1);
}

void test_wear_levelling_spreads_erases() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    f.write_file("/prefs.json", sv("{}"));
    d.reset_counters();
    for (int i = 0; i < 300; ++i) f.write_file("/prefs.json", sv(i & 1 ? "{\"a\":1}" : "{\"a\":2}"));
    CHECK_EQ(slurp(f, "/prefs.json").size() > 0, 1);
    CHECK_EQ(d.erases < 300, 1);   // small inline files: metadata log, not an erase per write
}

// write_chunks: a file larger than the stack buffer it is built in, produced by offset (the fill callback sees every byte once
// and in order), replaced atomically like write_file: a power cut at any program / erase leaves the old file or the new one.
std::uint8_t pattern(std::size_t i) { return std::uint8_t(i * 7 + (i >> 8)); }
void fill_pattern(void*, std::size_t off, std::span<std::uint8_t> out) {
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = pattern(off + i);
}

bool matches_pattern(fs::Fs& f, const char* path, std::size_t n) {
    std::array<std::uint8_t, 4096> buf{};
    std::size_t got = 0;
    if (f.read_file(path, buf, got) != fs::Err::Ok || got != n) return false;
    for (std::size_t i = 0; i < n; ++i) if (buf[i] != pattern(i)) return false;
    return true;
}

// A fill with no context (ctx null): the write never forms a pointer from ctx (UBSan: offset on a null pointer, 2026-12-12).
void test_write_chunks_null_ctx() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    CHECK_EQ(f.write_chunks("/n.bin", 200, fill_pattern, nullptr) == fs::Err::Ok, 1);
    CHECK_EQ(matches_pattern(f, "/n.bin", 200), 1);
}

void test_write_chunks_round_trip() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    CHECK_EQ(f.mkdir("/jr") == fs::Err::Ok, 1);
    for (const std::size_t n : {std::size_t(0), std::size_t(1), std::size_t(63), std::size_t(64), std::size_t(65), std::size_t(300), std::size_t(1810)}) {
        CHECK_EQ(f.write_chunks("/jr/x.bin", n, fill_pattern, nullptr) == fs::Err::Ok, 1);
        CHECK_EQ(matches_pattern(f, "/jr/x.bin", n), 1);
    }
    std::size_t sz = 0;
    CHECK_EQ(f.size_of("/jr/x.bin", sz) == fs::Err::Ok && sz == 1810, 1);
    // The fill callback is asked for contiguous ranges, in order, covering exactly [0, total).
    struct Seen { std::size_t next = 0; bool ordered = true; } seen;
    CHECK_EQ(f.write_chunks("/jr/y.bin", 500, [](void* c, std::size_t off, std::span<std::uint8_t> out) {
        auto& s = *static_cast<Seen*>(c);
        if (off != s.next) s.ordered = false;
        s.next = off + out.size();
        for (auto& b : out) b = 0;
    }, &seen) == fs::Err::Ok, 1);
    CHECK_EQ(seen.ordered && seen.next == 500, 1);
    f.write_chunks("/jr/x.bin", 40, fill_pattern, nullptr);
    CHECK_EQ(f.write_chunks("/nodir/x.bin", 10, fill_pattern, nullptr) != fs::Err::Ok, 1);
    CHECK_EQ(f.exists("/nodir/x.bin"), 0);
}

void test_write_chunks_power_cut_sweep() {
    int total = 0;
    {
        RamDisk d(kBlocks);
        fs::Fs f(d, kBlocks);
        bool fm;
        f.mount_or_format(fm);
        f.mkdir("/jr");
        f.write_chunks("/jr/s.bin", 700, fill_pattern, nullptr);
        d.reset_counters();
        f.write_chunks("/jr/s.bin", 1500, fill_pattern, nullptr);
        total = d.ops_done();
    }
    CHECK_EQ(total > 4, 1);
    for (int cut = 0; cut <= total; ++cut) {
        RamDisk d(kBlocks);
        {
            fs::Fs f(d, kBlocks);
            bool fm;
            f.mount_or_format(fm);
            f.mkdir("/jr");
            f.write_chunks("/jr/s.bin", 700, fill_pattern, nullptr);
            d.cut_after(cut);
            f.write_chunks("/jr/s.bin", 1500, fill_pattern, nullptr);
        }
        d.revive();
        fs::Fs g(d, kBlocks);
        CHECK_EQ(g.mount() == fs::Err::Ok, 1);
        CHECK_EQ(matches_pattern(g, "/jr/s.bin", 700) || matches_pattern(g, "/jr/s.bin", 1500), 1);
    }
}

// used_blocks() walks the whole volume once and then answers from memory until something writes: the Black Box asks it
// before every capture and the journal before every run, and on a volume full of cards a walk stopped the loop for tens
// of ms. Every mutating call (write, chunked write, append, remove, rename, mkdir, format, remount) forgets the figure.
void test_used_blocks_walks_once_until_a_write() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool formatted = false;
    CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
    const std::string big(3000, 'b');
    for (int i = 0; i < 20; ++i) CHECK_EQ(f.write_file(("/f" + std::to_string(i)).c_str(), sv(big)) == fs::Err::Ok, 1);
    auto read = [&] { return d.read_bytes + f.lfs_count().map_bytes; };   // read callbacks + copies from the map
    auto r0 = read();
    const std::uint32_t u0 = f.used_blocks();
    CHECK_EQ(read() > r0, 1);                            // the first call walks
    r0 = read();
    CHECK_EQ(f.used_blocks(), u0);
    CHECK_EQ(read() - r0, 0u);                           // the second answers from memory
    // Each kind of write makes the next call walk again, and the figure follows the volume.
    auto walks_and_matches = [&](const char* what) {
        const auto r1 = read();
        const std::uint32_t cached = f.used_blocks();
        const bool walked = read() > r1;
        const auto truth = std::uint32_t(lfs_fs_size(&f.raw()));
        if (!walked || cached != truth) std::printf("  used_blocks stale after %s: walked=%d %u vs %u\n", what, walked, cached, truth);
        CHECK_EQ(walked, 1);
        CHECK_EQ(cached, truth);
    };
    CHECK_EQ(f.write_file("/g", sv(big)) == fs::Err::Ok, 1);        walks_and_matches("write_file");
    CHECK_EQ(f.append_file("/g", sv(big)) == fs::Err::Ok, 1);       walks_and_matches("append_file");
    CHECK_EQ(f.write_chunks("/h", 3000, fill_pattern, nullptr) == fs::Err::Ok, 1); walks_and_matches("write_chunks");
    CHECK_EQ(f.rename("/h", "/h2") == fs::Err::Ok, 1);             walks_and_matches("rename");
    CHECK_EQ(f.remove("/g") == fs::Err::Ok, 1);                     walks_and_matches("remove");
    CHECK_EQ(f.mkdir("/dd") == fs::Err::Ok, 1);                     walks_and_matches("mkdir");
    f.unmount();
    CHECK_EQ(f.mount() == fs::Err::Ok, 1);                          walks_and_matches("remount");
    CHECK_EQ(f.format() == fs::Err::Ok, 1);
    CHECK_EQ(f.mount() == fs::Err::Ok, 1);                          walks_and_matches("format");
    CHECK_EQ(f.used_blocks(), 2u);                                  // a fresh volume: the superblock pair only
}

// fs::kInlineMax is the largest file littlefs keeps inside its directory's metadata pair: a file of that size takes no data
// block, one byte more takes a whole 2 KB block. Small records (cards, twins, settings) are sized against this limit.
void test_inline_limit() {
    static_assert(fs::kInlineMax == 256);
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool formatted = false;
    CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
    const std::uint32_t u0 = f.used_blocks();
    CHECK_EQ(f.write_file("/in", sv(std::string(fs::kInlineMax, 'i'))) == fs::Err::Ok, 1);
    CHECK_EQ(f.used_blocks(), u0);
    CHECK_EQ(f.write_file("/out", sv(std::string(fs::kInlineMax + 1, 'o'))) == fs::Err::Ok, 1);
    CHECK_EQ(f.used_blocks(), u0 + 1);
}

// A used_blocks() call made while a file is open for writing (here from inside a write_chunks fill) must not leave a
// figure cached that the rest of that write makes stale.
void fill_and_ask(void* ctx, std::size_t off, std::span<std::uint8_t> out) {
    static_cast<fs::Fs*>(ctx)->used_blocks();
    fill_pattern(nullptr, off, out);
}
void test_used_blocks_asked_mid_write_is_not_kept() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool formatted = false;
    CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
    CHECK_EQ(f.write_chunks("/big", 9000, fill_and_ask, &f) == fs::Err::Ok, 1);
    const std::uint32_t after = f.used_blocks();
    const auto truth = std::uint32_t(lfs_fs_size(&f.raw()));
    if (after != truth) std::printf("  used_blocks stale after a mid-write ask: %u vs %u\n", after, truth);
    CHECK_EQ(after, truth);
}

void test_scrub_free_blocks() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool formatted = false;
    CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
    CHECK_EQ(f.write_file("/keep", sv("hello")) == fs::Err::Ok, 1);
    const std::uint32_t free_blk = 40;
    const std::uint8_t dirty[4] = {0xAA, 0x55, 0x12, 0x34};
    CHECK_EQ(d.prog(free_blk, 12, dirty, sizeof dirty), 0);

    std::uint32_t erased = 99;
    CHECK_EQ(f.scrub_free_blocks(erased) == fs::Err::Ok, 1);
    CHECK_EQ(erased, 1u);
    std::uint8_t check[4]{};
    CHECK_EQ(d.read(free_blk, 12, check, sizeof check), 0);
    CHECK_EQ(check[0] == 0xFF && check[1] == 0xFF && check[2] == 0xFF && check[3] == 0xFF, 1);
    CHECK_STR(slurp(f, "/keep").c_str(), "hello");

    CHECK_EQ(f.scrub_free_blocks(erased) == fs::Err::Ok, 1);
    CHECK_EQ(erased, 0u);
}

}  // namespace

// ---- the file in flight: one file written over several calls (main-loop passes), each touching the flash at most once ----------

std::string pattern(std::size_t n, unsigned seed) {
    std::string s(n, 0);
    for (std::size_t i = 0; i < n; ++i) s[i] = char((i * 131u + seed * 7u + (i >> 5)) & 0xFF);
    return s;
}

struct FlightRun {
    int passes = 0, data_passes = 0, ops = 0;
    double worst = 0, worst_data = 0;   // the RAM disk cost model of one call (tests/ramdisk.hpp)
    fs::Err last = fs::Err::Ok;
};

// Calls flight() until it stops answering Again; between calls the caller reads another file (the shared cache must not suffer).
FlightRun fly(RamDisk& d, fs::Fs& f, const char* path, const std::string& data, const char* other = nullptr) {
    FlightRun r;
    for (int guard = 0; guard < 200; ++guard) {
        d.reset_counters();
        const bool writing = f.flight_phase() == fs::Fs::Flight::Data;
        r.last = f.flight(path, sv(data));
        ++r.passes;
        r.worst = std::max(r.worst, d.cost_ms());
        r.ops += d.ops_done();
        if (std::getenv("FLIGHT_TRACE")) std::printf("    call %d phase %d: %.1f ms (%d erases)\n", r.passes, int(writing), d.cost_ms(), int(d.erases));
        if (writing) { ++r.data_passes; r.worst_data = std::max(r.worst_data, d.cost_ms()); }
        if (other) (void)slurp(f, other);
        if (r.last != fs::Err::Again) break;
    }
    return r;
}

// RAM disk cost bounds (ramdisk.hpp, measured rates): one erase with at most a few half-words (an erase and a 256 B window
// together exceed it), and one erase plus at most one cache window.
constexpr double kOneOp = RamDisk::kEraseMs + 0.5, kEraseAndWindow = RamDisk::kEraseMs + 128 * RamDisk::kHalfwordMs + 0.3;

void test_flight_round_trip() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    f.mkdir("/rc");
    f.write_file("/rc/other", sv(std::string(600, 'x')));
    double worst_commit = 0;
    for (const std::size_t n : {std::size_t(100), std::size_t(256), std::size_t(257), std::size_t(1280), std::size_t(2048), std::size_t(3072)}) {
        const std::string old = pattern(n / 2 + 1, 1), nu = pattern(n, 2);
        f.remove("/rc/p");
        const FlightRun fresh = fly(d, f, "/rc/p", old, "/rc/other");   // a new file: through its .tmp
        CHECK_EQ(fresh.last == fs::Err::Ok, 1);
        CHECK_STR(slurp(f, "/rc/p").c_str(), old.c_str());
        CHECK_EQ(fresh.worst_data <= kOneOp, true);
        worst_commit = std::max(worst_commit, fresh.worst);
        const FlightRun r = fly(d, f, "/rc/p", nu, "/rc/other");
        CHECK_EQ(r.last == fs::Err::Ok, 1);
        CHECK_STR(slurp(f, "/rc/p").c_str(), nu.c_str());
        CHECK_STR(slurp(f, "/rc/other").c_str(), std::string(600, 'x').c_str());
        CHECK_EQ(f.in_flight(), 0);
        CHECK_EQ(f.exists("/rc/p.tmp"), 0);
        CHECK_EQ(r.worst_data <= kOneOp, true);   // one erase or one 256 B cache window, never both
        worst_commit = std::max(worst_commit, r.worst);
        std::printf("  flight %4zu B: %2d calls, worst data call %.1f ms, worst call %.1f ms\n", n, r.passes, r.worst_data, r.worst);
    }
    CHECK_EQ(worst_commit <= kEraseAndWindow, true);
}

// The old file reads whole until the rename: a reader between two calls never sees part of the new one.
void test_flight_old_until_rename() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    const std::string old = pattern(1500, 3), nu = pattern(2500, 4);
    f.write_file("/run", sv(old));
    for (int i = 0; i < 200; ++i) {
        const fs::Err e = f.flight("/run", sv(nu));
        if (e != fs::Err::Again) { CHECK_EQ(e == fs::Err::Ok, 1); break; }
        CHECK_STR(slurp(f, "/run").c_str(), old.c_str());
    }
    CHECK_STR(slurp(f, "/run").c_str(), nu.c_str());
}

// Another content for the file in flight (the caller rebuilt it differently): refused, the flight dropped, the old file whole.
void test_flight_changed_content_aborts() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    const std::string old = pattern(900, 5), nu = pattern(2000, 6);
    std::string other = nu;
    other[1999] = char(other[1999] ^ 1);
    f.write_file("/p", sv(old));
    const std::uint32_t used0 = f.used_blocks();
    for (int i = 0; i < 4; ++i) CHECK_EQ(f.flight("/p", sv(nu)) == fs::Err::Again, 1);
    CHECK_EQ(f.flight("/p", sv(other)) == fs::Err::Invalid, 1);
    CHECK_EQ(f.in_flight(), 0);
    CHECK_STR(slurp(f, "/p").c_str(), old.c_str());
    CHECK_EQ(f.used_blocks(), used0);   // the dropped file's blocks are free again
    // another path while one is in flight: refused, the first one carries on
    CHECK_EQ(f.flight("/p", sv(nu)) == fs::Err::Again, 1);
    CHECK_EQ(f.flight("/q", sv(nu)) == fs::Err::Invalid, 1);
    CHECK_EQ(f.in_flight(), 0);
    // abort mid-file: no flash touched, the old file whole, the volume consistent after a remount
    for (int i = 0; i < 5; ++i) CHECK_EQ(f.flight("/p", sv(nu)) == fs::Err::Again, 1);
    d.reset_counters();
    f.flight_abort();
    CHECK_EQ(int(d.progs + d.erases), 0);
    CHECK_EQ(f.in_flight(), 0);
    f.unmount();
    CHECK_EQ(f.mount() == fs::Err::Ok, 1);
    CHECK_STR(slurp(f, "/p").c_str(), old.c_str());
    const FlightRun r = fly(d, f, "/p", nu);
    CHECK_EQ(r.last == fs::Err::Ok, 1);
    CHECK_STR(slurp(f, "/p").c_str(), nu.c_str());
    // abort of a new file closed and waiting for its rename: no flash touched, its .tmp stays until the path's next flight
    fs::Err e = fs::Err::Again;
    for (int i = 0; i < 200 && f.flight_phase() != fs::Fs::Flight::Rename; ++i) e = f.flight("/n", sv(nu));
    CHECK_EQ(e == fs::Err::Again, 1);
    CHECK_EQ(int(f.flight_phase()), int(fs::Fs::Flight::Rename));
    d.reset_counters();
    f.flight_abort();
    CHECK_EQ(int(d.progs + d.erases), 0);
    CHECK_EQ(f.exists("/n"), 0);
    CHECK_EQ(f.exists("/n.tmp"), 1);
    const FlightRun rn = fly(d, f, "/n", other);
    CHECK_EQ(rn.last == fs::Err::Ok, 1);
    CHECK_STR(slurp(f, "/n").c_str(), other.c_str());
    CHECK_EQ(f.exists("/n.tmp"), 0);
}

// Other writers between a flight's calls (the main loop's Black Box, /rd.rec, a card file of the same directory): each of their
// writes lands whole, the flight ends with its own content, and a power cut anywhere leaves every file the old or a new one.
static fs::Err fly_mixed(fs::Fs& f, const char* path, const std::string& data, int& step) {
    fs::Err e = fs::Err::Again;
    for (int guard = 0; guard < 200 && e == fs::Err::Again; ++guard, ++step) {
        e = f.flight(path, sv(data));
        if (step % 3 == 0) f.write_file("/rd.rec", sv(pattern(8, step)));
        else if (step % 3 == 1) f.write_file("/d/q", sv(pattern(300, step)));
        else f.remove("/d/q");
    }
    return e;
}
void test_flight_with_other_writes() {
    const std::string old = pattern(1200, 3), nu = pattern(2600, 4);
    int total = 0;
    for (const bool fresh : {false, true}) {
        RamDisk d(kBlocks);
        fs::Fs f(d, kBlocks);
        bool fm;
        f.mount_or_format(fm);
        f.mkdir("/d");
        if (!fresh) f.write_file("/d/p", sv(old));
        d.reset_counters();
        int step = 0;
        CHECK_EQ(fly_mixed(f, "/d/p", nu, step) == fs::Err::Ok, 1);
        if (!fresh) total = int(d.ops_done());
        CHECK_STR(slurp(f, "/d/p").c_str(), nu.c_str());
        CHECK_STR(slurp(f, "/rd.rec").c_str(), pattern(8, ((step - 1) / 3) * 3).c_str());
        CHECK_EQ(f.exists("/d/p.tmp"), 0);
        f.unmount();
        CHECK_EQ(f.mount() == fs::Err::Ok, 1);
        CHECK_STR(slurp(f, "/d/p").c_str(), nu.c_str());
    }
    CHECK_EQ(total > 20, true);
    for (int cut = 0; cut <= total; ++cut) {
        RamDisk d(kBlocks);
        {
            fs::Fs f(d, kBlocks);
            bool fm;
            f.mount_or_format(fm);
            f.mkdir("/d");
            f.write_file("/d/p", sv(old));
            d.cut_after(cut);
            int step = 0;
            (void)fly_mixed(f, "/d/p", nu, step);
        }
        d.revive();
        fs::Fs g(d, kBlocks);
        CHECK_EQ(g.mount() == fs::Err::Ok, 1);
        const std::string got = slurp(g, "/d/p");
        CHECK_EQ(got == old || got == nu, true);
        const std::string rd = slurp(g, "/rd.rec");
        CHECK_EQ(rd.empty() || rd.size() == 8, true);
        const std::string q = slurp(g, "/d/q");
        CHECK_EQ(q.empty() || q.size() == 300, true);
        CHECK_EQ(g.clean_tmp("/d") == fs::Err::Ok, 1);
        int step = 0;
        CHECK_EQ(fly_mixed(g, "/d/p", nu, step) == fs::Err::Ok, 1);
        CHECK_STR(slurp(g, "/d/p").c_str(), nu.c_str());
    }
}

// A power cut at every program and erase of a flight (a reboot between any two calls included): the file is the old one or the new
// one, the volume mounts, and no .tmp shows in a listing.
void test_flight_power_cut_sweep() {
    const std::string old = pattern(1200, 7), nu = pattern(2600, 8);
    int total = 0;
    {
        RamDisk d(kBlocks);
        fs::Fs f(d, kBlocks);
        bool fm;
        f.mount_or_format(fm);
        f.write_file("/p", sv(old));
        const FlightRun r = fly(d, f, "/p", nu);
        CHECK_EQ(r.last == fs::Err::Ok, 1);
        total = r.ops;
    }
    CHECK_EQ(total > 10, true);
    int olds = 0, news = 0;
    for (int cut = 0; cut <= total; ++cut) {
        RamDisk d(kBlocks);
        {
            fs::Fs f(d, kBlocks);
            bool fm;
            f.mount_or_format(fm);
            f.write_file("/p", sv(old));
            d.cut_after(cut);
            (void)fly(d, f, "/p", nu);
        }
        d.revive();
        fs::Fs g(d, kBlocks);
        CHECK_EQ(g.mount() == fs::Err::Ok, 1);
        const std::string got = slurp(g, "/p");
        const bool ok = got == old || got == nu;
        CHECK_EQ(ok, true);
        olds += got == old;
        news += got == nu;
        unsigned tmps = 0;
        g.list("/", [&](const fs::Info& i) { tmps += std::strstr(i.name, ".tmp") != nullptr; return true; });
        CHECK_EQ(tmps, 0u);
        CHECK_EQ(g.clean_tmp("/") == fs::Err::Ok, 1);
        CHECK_EQ(g.exists("/p.tmp"), 0);
        // the next flight of the same file finds its way past what the cut left
        CHECK_EQ(fly(d, g, "/p", nu).last == fs::Err::Ok, 1);
        CHECK_STR(slurp(g, "/p").c_str(), nu.c_str());
    }
    CHECK_EQ(olds > 0 && news > 0, true);
    std::printf("  flight power cut: %d cut points, old %d, new %d\n", total + 1, olds, news);
}

// The flight's content asked piece by piece (a run file built from the result): the same file as write_chunks.
void test_flight_fill() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm;
    f.mount_or_format(fm);
    const std::string nu = pattern(2766, 9);
    const auto fill = [](void* c, std::size_t off, std::span<std::uint8_t> out) {
        std::memcpy(out.data(), static_cast<const std::string*>(c)->data() + off, out.size());
    };
    fs::Err e = fs::Err::Again;
    int calls = 0;
    while (e == fs::Err::Again && calls < 200) { e = f.flight("/rc.psc", nu.size(), fill, const_cast<std::string*>(&nu)); ++calls; }
    CHECK_EQ(e == fs::Err::Ok, 1);
    CHECK_STR(slurp(f, "/rc.psc").c_str(), nu.c_str());
}

// ---- Pre-erase ---------------------------------------------------------------------------------------------------------

// Every block the Fs marks blank reads all 0xFF on the disk: the contract that makes a skipped erase safe.
bool marks_hold(const fs::Fs& f, RamDisk& d) {
    for (std::uint32_t b = 0; b < d.blocks() && b < fs::Fs::kPreEraseMax; ++b) {
        if (!f.marked(b)) continue;
        const std::uint8_t* p = &d.image()[std::size_t(b) * fs::kBlockSize];
        if (std::any_of(p, p + fs::kBlockSize, [](std::uint8_t v) { return v != 0xFF; })) return false;
    }
    return true;
}

int pre_erase_until_ok(fs::Fs& f, std::uint32_t ahead) {
    int again = 0;
    fs::Err e;
    while ((e = f.pre_erase_step(ahead)) == fs::Err::Again) ++again;
    CHECK_EQ(e == fs::Err::Ok, 1);
    return again;
}

void test_pre_erase_skips_the_next_erases() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool formatted = false;
    CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
    CHECK_EQ(f.pre_erase_step(4) == fs::Err::Again, 1);       // one erase per call
    CHECK_EQ(f.pre_erases(), 1u);
    CHECK_EQ(pre_erase_until_ok(f, 4), 4);                    // 3 more free blocks, then the root pair's stale half
    CHECK_EQ(f.blank_marked(), 5u);
    CHECK_EQ(f.pre_erase_step(4) == fs::Err::Ok, 1);         // ready: no erase
    CHECK_EQ(f.pre_erases(), 5u);
    // The allocator takes exactly the marked blocks next: a file in one data block costs no device erase.
    d.reset_counters();
    const std::string one(1000, 'a');
    CHECK_EQ(f.write_file("/one", sv(one)) == fs::Err::Ok, 1);
    CHECK_EQ(int(d.erases), 0);
    CHECK_EQ(f.erases_skipped() >= 1, 1);
    CHECK_EQ(slurp(f, "/one") == one, 1);
    CHECK_EQ(marks_hold(f, d), 1);
    // A fresh Fs on the same disk (a reboot) has no marks: its erases go to the device as before.
    fs::Fs g(d, kBlocks);
    CHECK_EQ(g.mount() == fs::Err::Ok, 1);
    CHECK_EQ(g.blank_marked(), 0u);
    d.reset_counters();
    CHECK_EQ(g.write_file("/two", sv(one)) == fs::Err::Ok, 1);
    CHECK_EQ(int(d.erases) >= 1, 1);
    CHECK_EQ(g.erases_skipped(), 0u);
}

void test_pre_erase_refuses_unmounted_and_in_flight() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    CHECK_EQ(f.pre_erase_step(8) == fs::Err::NotReady, 1);
    bool formatted = false;
    CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
    const std::string big(3000, 'b');
    CHECK_EQ(f.flight("/fl", sv(big)) == fs::Err::Again, 1);
    d.reset_counters();
    CHECK_EQ(f.pre_erase_step(8) == fs::Err::NotReady, 1);
    CHECK_EQ(int(d.erases + d.progs), 0);
    fs::Err e;
    while ((e = f.flight("/fl", sv(big))) == fs::Err::Again) {}
    CHECK_EQ(e == fs::Err::Ok, 1);
    CHECK_EQ(f.pre_erase_step(8) == fs::Err::Again, 1);
    f.unmount();
    CHECK_EQ(f.blank_marked(), 0u);                          // marks never outlive the mount
}

// Random writes, replaces, appends and removes on a volume driven near full, with pre-erase passes in between: the marks
// always read blank, every file reads back, and the erases littlefs asked for are split into device erases and skipped ones.
void pre_erase_mutation(unsigned seed, bool pre, bool swap) {
    {
        std::srand(seed);
        RamDisk d(kBlocks);
        fs::Fs f(d, kBlocks);
        bool formatted = false;
        CHECK_EQ(f.mount_or_format(formatted) == fs::Err::Ok, 1);
        std::array<std::string, 24> want{};
        for (int step = 0; step < 400; ++step) {
            const unsigned i = unsigned(std::rand()) % want.size();
            char path[16];
            std::snprintf(path, sizeof path, "/f%u", i);
            const int op = std::rand() % 6;
            if (op == 0) {
                if (f.remove(path) == fs::Err::Ok) want[i].clear();
            } else if (op == 1 && !want[i].empty() && want[i].size() + 300 <= 4096) {   // slurp() reads up to 4 KB
                const int r1 = std::rand(), r2 = std::rand();
                const std::string more(std::size_t(1 + (swap ? r2 : r1) % 300), char('A' + (swap ? r1 : r2) % 26));
                if (f.append_file(path, sv(more)) == fs::Err::Ok) want[i] += more;
            } else if (op == 2) {
                const unsigned ahead = 1 + unsigned(std::rand()) % kBlocks;
                if (pre) pre_erase_until_ok(f, ahead);
            } else {
                const int r1 = std::rand(), r2 = std::rand();
                const std::string s(std::size_t(1 + (swap ? r2 : r1) % 4000), char('a' + (swap ? r1 : r2) % 26));
                const fs::Err e = f.write_file(path, sv(s));
                if (e == fs::Err::Ok) want[i] = s;
                else CHECK_EQ(e == fs::Err::NoSpace, 1);
            }
            if (!marks_hold(f, d)) { CHECK_EQ(step, -1); break; }
        }
        if (pre) CHECK_EQ(f.erases_skipped() > 0, 1);
        f.unmount();
        CHECK_EQ(f.mount() == fs::Err::Ok, 1);
        for (unsigned i = 0; i < want.size(); ++i) {
            char path[16];
            std::snprintf(path, sizeof path, "/f%u", i);
            fs::Err e;
            const std::string got = slurp(f, path, &e);
            if (want[i].empty()) CHECK_EQ(e == fs::Err::NotFound, 1);
            else if (got != want[i]) {
                std::printf("pre-erase mutation seed %u pre %d swap %d: %s holds %zu bytes, want %zu (err %s)\n", seed, pre, swap,
                            path, got.size(), want[i].size(), fs::err_name(e));
                CHECK_EQ(got == want[i], 1);
            }
        }
    }
}
void test_pre_erase_mutation() {
    for (unsigned seed = 1; seed <= (full_gate() ? 6u : 2u); ++seed)
        for (bool swap : {false, true})
            for (bool pre : {false, true}) pre_erase_mutation(seed, pre, swap);
}

// ---- The stale half of a metadata pair ------------------------------------------------------------------------------------

// The block a pair's next compaction erases: lfs_k2_spares names it, pre_erase_step blanks it, and the compaction skips its erase.
// A directory of small files rewritten over and over compacts every few dozen commits; with an idle pre-erase after each write
// none of those compactions erases on the device, without it every one does. The files read back the same either way.
struct SpareRun { unsigned writes = 0, device_erases = 0, skipped = 0, compactions = 0; std::string last; };
SpareRun spare_run(bool pre, bool mapped) {
    RamDisk d(kBlocks);
    d.map_on(mapped);
    fs::Fs f(d, kBlocks);
    bool fm = false;
    CHECK_EQ(f.mount_or_format(fm) == fs::Err::Ok, 1);
    CHECK_EQ(f.mkdir("/d") == fs::Err::Ok, 1);
    SpareRun r;
    pre_erase_until_ok(f, 8);   // the pool and every spare ready before the first write
    for (unsigned i = 0; i < 160; ++i) {
        const std::string v(100, char('a' + i % 26));
        d.reset_counters();
        const std::uint32_t before = f.erase_count();
        const std::uint32_t skipped = f.erases_skipped();
        CHECK_EQ(f.write_file("/d/x.rec", sv(v)) == fs::Err::Ok, 1);   // inline: a metadata commit, a compaction when the pair is full
        r.device_erases += unsigned(d.erases);
        r.skipped += f.erases_skipped() - skipped;
        r.compactions += (f.erase_count() - before) != 0 || (f.erases_skipped() - skipped) != 0;
        r.last = v;
        CHECK_EQ(slurp(f, "/d/x.rec") == v, 1);
        CHECK_EQ(marks_hold(f, d), 1);
        if (pre) pre_erase_until_ok(f, 8);
        ++r.writes;
    }
    return r;
}
void test_pre_erase_spares() {
    for (bool mapped : {true, false}) {
        const SpareRun with = spare_run(true, mapped), without = spare_run(false, mapped);
        std::printf("  stale half pre-erased (%s): %u writes, %u compactions, device erases %u (without: %u), skipped %u\n", mapped ? "mapped" : "unmapped",
                    with.writes, with.compactions, with.device_erases, without.device_erases, with.skipped);
        CHECK_EQ(without.device_erases >= 3, 1);                        // a compaction erases the stale half inside the write
        CHECK_EQ(with.device_erases, 0u);                                // ... which the idle pass had done
        CHECK_EQ(with.skipped >= without.device_erases, 1);              // every erase the compactions asked, answered by a mark
    }
}

// lfs_k2_spares names exactly the blocks a compaction erases: an inline rewrite that compacts its pair (nothing else erases on this
// volume) erases a block the walk named just before, and the answer changes with the swap.
void test_spares_follow_the_compaction() {
    RamDisk d(kBlocks);
    fs::Fs f(d, kBlocks);
    bool fm = false;
    CHECK_EQ(f.mount_or_format(fm) == fs::Err::Ok, 1);
    CHECK_EQ(f.mkdir("/d") == fs::Err::Ok, 1);
    CHECK_EQ(f.mkdir("/e") == fs::Err::Ok, 1);
    const auto spares = [&] {
        std::vector<std::uint32_t> v;
        CHECK_EQ(lfs_k2_spares(&f.raw(), [](void* c, lfs_block_t b) -> int { static_cast<std::vector<std::uint32_t>*>(c)->push_back(b); return 0; }, &v), 0);
        return v;
    };
    CHECK_EQ(spares().size(), 3u);   // the root pair, /d, /e
    unsigned compactions = 0, changed_answers = 0;
    std::vector<std::uint32_t> log;
    for (unsigned i = 0; i < 200 && compactions < 6; ++i) {
        const std::vector<std::uint32_t> before = spares();
        log.clear();
        d.erase_log = &log;
        const std::string v(100, char('a' + i % 26));
        CHECK_EQ(f.write_file(i % 2 ? "/d/x.rec" : "/e/x.rec", sv(v)) == fs::Err::Ok, 1);
        d.erase_log = nullptr;
        if (log.empty()) continue;
        ++compactions;
        CHECK_EQ(log.size(), 1u);
        CHECK_EQ(std::find(before.begin(), before.end(), log[0]) != before.end(), 1);   // the erased block was a named spare
        changed_answers += spares() != before;                                          // and the pair's roles swapped
    }
    CHECK_EQ(compactions >= 6, 1);
    CHECK_EQ(changed_answers, compactions);
}

// A power cut at every program and erase of the idle pass (a torn erase of a stale half), then of the compaction that follows
// on an erase the mark skipped: every file reads back as before or after, the volume mounts, and the next writes work.
void test_pre_erase_spares_power_cut() {
    int cuts[2] = {0, 0};
    for (int phase = 0; phase < 2; ++phase) {
        for (int cut = 0;; ++cut) {
            RamDisk d(kBlocks);
            fs::Fs f(d, kBlocks);
            bool fm = false;
            CHECK_EQ(f.mount_or_format(fm) == fs::Err::Ok, 1);
            CHECK_EQ(f.mkdir("/d") == fs::Err::Ok, 1);
            std::string cur;
            for (unsigned i = 0; i < 40; ++i) {   // a few commits in, the pair's stale half holds an older revision
                cur.assign(100, char('a' + i % 26));
                CHECK_EQ(f.write_file("/d/x.rec", sv(cur)) == fs::Err::Ok, 1);
                CHECK_EQ(f.write_file("/y", sv(std::string(300, 'y'))) == fs::Err::Ok, 1);
            }
            std::string nu = cur;
            d.reset_counters();
            if (phase == 0) {                         // the idle pass is cut
                d.cut_after(cut);
                while (f.pre_erase_step(8) == fs::Err::Again) {}
            } else {                                  // the pool is ready; the writes after it are cut (some compact on a skipped erase)
                pre_erase_until_ok(f, 8);
                d.reset_counters();
                d.cut_after(cut);
                for (unsigned i = 0; i < 12 && !d.dead(); ++i) {
                    nu.assign(100, char('A' + i));
                    if (f.write_file("/d/x.rec", sv(nu)) != fs::Err::Ok) break;
                    cur = nu;   // only updated after a write that returned Ok (a cut write may land either way)
                }
            }
            const bool cut_hit = d.dead();
            d.revive();
            fs::Fs g(d, kBlocks);
            fs::Err e{};
            CHECK_EQ(g.mount() == fs::Err::Ok, 1);
            const std::string got = slurp(g, "/d/x.rec", &e);
            CHECK_EQ(e == fs::Err::Ok, 1);
            CHECK_EQ(got.size(), 100u);   // the old or a new value, never a torn one
            CHECK_EQ(slurp(g, "/y") == std::string(300, 'y'), 1);
            CHECK_EQ(g.write_file("/d/x.rec", sv(std::string(100, 'z'))) == fs::Err::Ok, 1);
            CHECK_EQ(slurp(g, "/d/x.rec") == std::string(100, 'z'), 1);
            while (g.pre_erase_step(8) == fs::Err::Again) {}
            CHECK_EQ(marks_hold(g, d), 1);
            if (!cut_hit) break;
            ++cuts[phase];
        }
    }
    std::printf("  stale half pre-erase power cut: %d cut points in the idle pass, %d in the writes after it\n", cuts[0], cuts[1]);
    CHECK_EQ(cuts[0] >= 9 && cuts[1] >= 12, 1);   // the sweep reaches the stale half's erase and compactions on skipped erases
}

int main() {
    test_relocation_copies_the_unflushed_bytes();
    test_mapped_and_unmapped_agree();
    test_fetch_cache_sees_every_write();
    test_pre_erase_skips_the_next_erases();
    test_pre_erase_refuses_unmounted_and_in_flight();
    test_pre_erase_mutation();
    test_pre_erase_spares();
    test_spares_follow_the_compaction();
    test_pre_erase_spares_power_cut();
    test_write_chunks_null_ctx();
    test_blank_disk_formats();
    test_round_trip_and_replace();
    test_too_big_reports_size();
    test_append_and_list();
    test_remount_keeps_files();
    test_clean_tmp();
    test_power_cut_sweep_atomic_replace();
    test_power_cut_sweep_append();
    test_rewrite_in_place();
    test_power_cut_sweep_rename_across_dirs();
    test_full_disk_reports_no_space_and_recovers();
    test_wear_levelling_spreads_erases();
    test_write_chunks_round_trip();
    test_write_chunks_power_cut_sweep();
    test_used_blocks_walks_once_until_a_write();
    test_inline_limit();
    test_used_blocks_asked_mid_write_is_not_kept();
    test_scrub_free_blocks();
    test_flight_round_trip();
    test_flight_old_until_rename();
    test_flight_changed_content_aborts();
    test_flight_power_cut_sweep();
    test_flight_with_other_writes();
    test_flight_fill();
    return test_report("test_fs");
}
