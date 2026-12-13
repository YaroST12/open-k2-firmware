// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the packed record store (k2/core/packstore.hpp) on a littlefs RAM disk: round trips, packing, the journal
// floor, a power cut at every program and erase of a save, a move, a delete and a scrub merge, and the flash cost of the
// stores at their caps (the cost model of tests/ramdisk.hpp: the measured flash rates).
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "k2/core/fs.hpp"
#include "k2/core/packstore.hpp"
#include "ramdisk.hpp"
#include "test_util.h"

using namespace k2;
using k2test::RamDisk;
namespace ps = k2::packstore;

namespace {

constexpr std::uint32_t kBlocks = 129;

std::vector<std::uint8_t> rec(std::uint16_t key, unsigned ver, std::size_t len) {
    std::vector<std::uint8_t> v(len);
    for (std::size_t i = 0; i < len; ++i) v[i] = std::uint8_t(key * 7 + ver * 13 + i);
    return v;
}

struct Vol {
    RamDisk disk{kBlocks};
    fs::Fs f{disk, kBlocks};
    std::array<std::uint8_t, ps::kWork> work{};
    Vol() {
        bool formatted;
        f.mount_or_format(formatted);
    }
    void remount() {
        f.unmount();
        f.mount();
    }
};

std::map<std::uint16_t, std::vector<std::uint8_t>> dump(ps::Store& s, std::array<std::uint8_t, ps::kWork>& w, unsigned* dups = nullptr) {
    std::map<std::uint16_t, std::vector<std::uint8_t>> m;
    s.each(w, [&](std::uint16_t k, std::span<const std::uint8_t> d) {
        if (m.count(k) && dups) ++*dups;
        m[k] = std::vector<std::uint8_t>(d.begin(), d.end());
        return true;
    });
    return m;
}

// The littlefs fact kFileMax rests on: a file of up to one block takes exactly one data block, one byte more takes two.
void test_one_block_holds_a_block_sized_file() {
    for (const std::size_t n : {std::size_t(1536), std::size_t(fs::kBlockSize), std::size_t(fs::kBlockSize + 1)}) {
        Vol v;
        const std::uint32_t before = v.f.used_blocks();
        std::vector<std::uint8_t> b(n, 0x5A);
        CHECK_EQ(int(v.f.write_file("/x", b)), int(fs::Err::Ok));
        CHECK_EQ(v.f.used_blocks() - before, n <= fs::kBlockSize ? 1u : 2u);
    }
    static_assert(ps::kFileMax <= fs::kBlockSize);
}

void test_round_trip_replace_remove() {
    Vol v;
    ps::Store s(v.f, "/db", "db");
    CHECK_EQ(int(s.put(5, rec(5, 0, 98), v.work)), int(ps::Err::Ok));
    CHECK_EQ(int(s.put(9, rec(9, 0, 40), v.work)), int(ps::Err::Ok));
    std::array<std::uint8_t, 512> out{};
    std::size_t n = 0;
    CHECK_EQ(int(s.get(5, out, n, v.work)), int(ps::Err::Ok));
    CHECK_EQ(n, 98u);
    CHECK_EQ(std::memcmp(out.data(), rec(5, 0, 98).data(), 98), 0);
    CHECK_EQ(int(s.put(5, rec(5, 1, 120), v.work)), int(ps::Err::Ok));   // replace, larger
    CHECK_EQ(int(s.get(5, out, n, v.work)), int(ps::Err::Ok));
    CHECK_EQ(n, 120u);
    CHECK_EQ(std::memcmp(out.data(), rec(5, 1, 120).data(), 120), 0);
    std::array<std::uint8_t, 10> small{};
    CHECK_EQ(int(s.get(5, small, n, v.work)), int(ps::Err::TooBig));
    CHECK_EQ(int(s.remove(5, v.work)), int(ps::Err::Ok));
    CHECK_EQ(int(s.get(5, out, n, v.work)), int(ps::Err::NotFound));
    CHECK_EQ(int(s.remove(5, v.work)), int(ps::Err::NotFound));
    v.remount();
    ps::Store s2(v.f, "/db", "db");
    const auto m = dump(s2, v.work);
    CHECK_EQ(m.size(), 1u);
    CHECK_EQ(m.count(9), 1u);
    CHECK_EQ(int(s.put(1, std::vector<std::uint8_t>(ps::kMaxData + 1), v.work)), int(ps::Err::TooBig));
    CHECK_EQ(int(s.put(1, std::vector<std::uint8_t>(ps::kMaxData), v.work)), int(ps::Err::Ok));   // one record fills a file
}

// 140 cable-sized records pack into files of at most kFileMax bytes, in about ten blocks.
void test_packs_many_records() {
    Vol v;
    ps::Store s(v.f, "/db", "db");
    for (std::uint16_t k = 1; k <= 140; ++k) CHECK_EQ(int(s.put(k, rec(k, 0, 98), v.work)), int(ps::Err::Ok));
    const ps::Stats st = s.stats(v.work);
    CHECK_EQ(st.records, 140u);
    CHECK_EQ(st.bad, 0u);
    CHECK_EQ(st.files, (140u * 106 + ps::kFileMax - 1) / ps::kFileMax);
    CHECK_EQ(st.bytes, 140u * 106);
    unsigned dups = 0;
    const auto m = dump(s, v.work, &dups);
    CHECK_EQ(m.size(), 140u);
    CHECK_EQ(dups, 0u);
    for (const auto& [k, d] : m) CHECK_COND(d == rec(k, 0, 98));
    // deletes leave holes; a scrub merges files while two fit in one
    for (std::uint16_t k = 1; k <= 140; k += 2) s.remove(k, v.work);
    const ps::Scrub r = s.scrub(v.work);
    CHECK_EQ(int(r.err), int(ps::Err::Ok));
    CHECK_COND(r.merged > 0);
    const ps::Stats st2 = s.stats(v.work);
    CHECK_EQ(st2.records, 70u);
    CHECK_EQ(st2.files, (70u * 106 + ps::kFileMax - 1) / ps::kFileMax);
    const auto m2 = dump(s, v.work);
    CHECK_EQ(m2.size(), 70u);
    for (const auto& [k, d] : m2) CHECK_COND(k % 2 == 0 && d == rec(k, 0, 98));
}

// Small records reuse /db/00.pk (0 blocks while inline, 1 block up to kFileMax) until the next record would overflow
// kFileMax, only then allocating /db/01.pk.
void test_reuses_existing_file_until_overflow() {
    Vol v;
    ps::Store s(v.f, "/db", "db");
    // 120 B payload -> 128 B framed; 10 records = 1280 B (exact kFileMax fit in 00.pk)
    for (std::uint16_t k = 1; k <= 10; ++k) {
        CHECK_EQ(int(s.put(k, rec(k, 0, 120), v.work)), int(ps::Err::Ok));
        const ps::Stats st = s.stats(v.work);
        CHECK_EQ(st.files, 1u);
        CHECK_EQ(st.blocks, k <= 2 ? 0u : 1u);   // 256 B <= kInlineMax: inline; 384..1280 B: 1 block
    }
    // 11th record would make 00.pk 1408 B > kFileMax: allocates 01.pk
    CHECK_EQ(int(s.put(11, rec(11, 0, 120), v.work)), int(ps::Err::Ok));
    const ps::Stats st2 = s.stats(v.work);
    CHECK_EQ(st2.files, 2u);
    CHECK_EQ(st2.blocks, 1u);   // 01.pk is 128 B (inline, 0 data blocks)
    // A smaller record (50 B -> 58 B) packs into 01.pk (the only file with room), not 02.pk
    CHECK_EQ(int(s.put(12, rec(12, 0, 50), v.work)), int(ps::Err::Ok));
    CHECK_EQ(s.stats(v.work).files, 2u);
}

// A save that would leave fewer free blocks than the floor is refused; a delete never is.
void test_floor_refuses_saves() {
    Vol v;
    ps::Store s(v.f, "/db", "db", kBlocks);   // a floor no volume of this size can keep
    CHECK_EQ(int(s.put(1, rec(1, 0, 400), v.work)), int(ps::Err::Floor));
    ps::Store open(v.f, "/db", "db");
    CHECK_EQ(int(open.put(1, rec(1, 0, 400), v.work)), int(ps::Err::Ok));
    CHECK_EQ(int(s.put(1, rec(1, 1, 300), v.work)), int(ps::Err::Ok));   // smaller: takes no new room
    CHECK_EQ(int(s.remove(1, v.work)), int(ps::Err::Ok));
}

// Full: every file name used and none has room.
void test_full_is_an_error() {
    Vol v;
    ps::Store s(v.f, "/db", "db");
    unsigned k = 1;
    ps::Err e = ps::Err::Ok;
    for (; k <= ps::kMaxFiles + 1 && e == ps::Err::Ok; ++k) e = s.put(std::uint16_t(k), rec(std::uint16_t(k), 0, ps::kMaxData - 10), v.work);
    CHECK_EQ(int(e), int(ps::Err::Full));
    CHECK_EQ(k - 2, ps::kMaxFiles);
}

// A power cut at every program and erase of an operation: after the reboot (mount, settle) every key holds its old or its
// new value, the others are untouched, and no key is listed twice.
template <class Setup, class Op>
void cut_sweep(const char* what, Setup setup, Op op, std::uint16_t key, const std::vector<std::uint8_t>& nv, bool removes) {
    int ops = 0;
    {
        Vol v;
        ps::Store s(v.f, "/db", "db");
        setup(s, v.work);
        v.disk.reset_counters();
        op(s, v.work);
        ops = v.disk.ops_done();
    }
    CHECK_COND(ops > 0);
    unsigned bad = 0;
    for (int c = 0; c <= ops; ++c) {
        Vol v;
        ps::Store s(v.f, "/db", "db");
        setup(s, v.work);
        const auto before = dump(s, v.work);
        v.disk.cut_after(c);
        op(s, v.work);
        v.disk.revive();
        v.remount();
        ps::Store s2(v.f, "/db", "db");
        s2.settle(v.work);
        unsigned dups = 0;
        const auto after = dump(s2, v.work, &dups);
        bool ok = dups == 0;
        for (const auto& [k, d] : before)
            if (k != key) ok = ok && after.count(k) && after.at(k) == d;
        for (const auto& [k, d] : after)
            if (k != key) ok = ok && before.count(k);
        const bool old_val = before.count(key) ? after.count(key) && after.at(key) == before.at(key) : !after.count(key);
        const bool new_val = removes ? !after.count(key) : after.count(key) && after.at(key) == nv;
        ok = ok && (old_val || new_val);
        // the volume takes saves again after the cut
        ok = ok && s2.put(999, rec(999, 0, 50), v.work) == ps::Err::Ok;
        const ps::Stats st = s2.stats(v.work);
        ok = ok && st.bad == 0;
        if (!ok && bad++ < 3) std::printf("  %s: cut at %d of %d breaks the store\n", what, c, ops);
    }
    CHECK_EQ(bad, 0u);
}

void fill(ps::Store& s, std::span<std::uint8_t> w) {
    for (std::uint16_t k = 1; k <= 30; ++k) s.put(k, rec(k, 0, 98), w);
}

void test_power_cuts() {
    cut_sweep("insert", fill, [](ps::Store& s, std::span<std::uint8_t> w) { s.put(77, rec(77, 1, 98), w); }, 77, rec(77, 1, 98), false);
    cut_sweep("replace", fill, [](ps::Store& s, std::span<std::uint8_t> w) { s.put(3, rec(3, 1, 98), w); }, 3, rec(3, 1, 98), false);
    // grows out of its full file: written into another file first, then dropped from its own
    cut_sweep("move", fill, [](ps::Store& s, std::span<std::uint8_t> w) { s.put(2, rec(2, 1, 600), w); }, 2, rec(2, 1, 600), false);
    cut_sweep("remove", fill, [](ps::Store& s, std::span<std::uint8_t> w) { s.remove(4, w); }, 4, {}, true);
    // a scrub merge: the records of one file copied into another, then the file removed
    const auto holes = [](ps::Store& s, std::span<std::uint8_t> w) {
        fill(s, w);
        for (std::uint16_t k = 1; k <= 30; k += 3) s.remove(k, w);
        for (std::uint16_t k = 2; k <= 30; k += 3) s.remove(k, w);
    };
    cut_sweep("scrub", holes, [](ps::Store& s, std::span<std::uint8_t> w) { s.scrub(w); }, 0, {}, true);
}

// Every name taken, no file with room, but two files fit one: the save merges them first instead of failing. Its cost
// (the merge's two file writes + the save) is printed for the budget; a cut anywhere in it loses nothing.
void fragmented(ps::Store& s, std::span<std::uint8_t> w) {
    for (std::uint16_t k = 1; k <= ps::kMaxFiles; ++k) s.put(k, rec(k, 0, 1000), w);   // one record a file
    for (std::uint16_t k = 1; k <= ps::kMaxFiles; ++k) s.put(k, rec(k, 1, 400), w);    // shrunk in place
}
void test_full_names_merge_first() {
    Vol v;
    ps::Store s(v.f, "/db", "db");
    fragmented(s, v.work);
    CHECK_EQ(s.stats(v.work).files, ps::kMaxFiles);
    v.disk.reset_counters();
    CHECK_EQ(int(s.put(500, rec(500, 0, 1000), v.work)), int(ps::Err::Ok));
    std::printf("  save with a merge first: %.0f ms (%u erases)\n", v.disk.cost_ms(), unsigned(v.disk.erases));
    CHECK_EQ(s.stats(v.work).records, ps::kMaxFiles + 1);
    cut_sweep("merge on full", fragmented, [](ps::Store& s2, std::span<std::uint8_t> w) { s2.put(500, rec(500, 0, 1000), w); }, 500,
              rec(500, 0, 1000), false);
}

// A damaged record is skipped and counted, the others still read.
void test_bad_crc_is_counted() {
    Vol v;
    ps::Store s(v.f, "/db", "db");
    fill(s, v.work);
    std::size_t n = 0;
    CHECK_EQ(int(v.f.read_file("/db/00.pk", v.work, n)), int(fs::Err::Ok));
    v.work[ps::kHeader + 3] ^= 0xFF;   // the first record's data
    v.f.write_file("/db/00.pk", std::span<const std::uint8_t>(v.work.data(), n));
    const ps::Stats st = s.stats(v.work);
    CHECK_EQ(st.bad, 1u);
    CHECK_EQ(st.records, 29u);
}

// What saves cost at the stores' caps (printed for docs/architecture/ARCHITECTURE.md "Volume budget"); the worst stays under ~280 ms.
struct Worst { double ms = 0; const char* what = ""; double move = 0; };
void cost_case(const char* store, unsigned cap, std::size_t len, Worst& w) {
    Vol v;
    ps::Store s(v.f, "/db", store);
    double first = 0, full = 0, del = 0, worst = 0, scrub = 0;
    for (unsigned k = 1; k <= cap; ++k) {
        v.disk.reset_counters();
        s.put(std::uint16_t(k), rec(std::uint16_t(k), 0, len), v.work);
        const double ms = v.disk.cost_ms();
        if (k == 1) first = ms;
        if (ms > worst) worst = ms;
    }
    v.disk.reset_counters();
    s.put(std::uint16_t(cap), rec(std::uint16_t(cap), 1, len), v.work);   // a save into a full file
    full = v.disk.cost_ms();
    // a record that outgrows its full file (a re-test that gains a Deep block): written elsewhere, then dropped from its own
    v.disk.reset_counters();
    s.put(1, rec(1, 2, len + 412 < ps::kMaxData ? len + 412 : ps::kMaxData), v.work);
    const double move = v.disk.cost_ms();
    for (unsigned k = 1; k <= cap; k += 2) {
        v.disk.reset_counters();
        s.remove(std::uint16_t(k), v.work);
        if (v.disk.cost_ms() > del) del = v.disk.cost_ms();
    }
    v.disk.reset_counters();
    const ps::Scrub r = s.scrub(v.work);
    scrub = v.disk.cost_ms();
    const ps::Stats st = s.stats(v.work);
    std::printf("cost %-6s cap=%3u len=%3zu: first=%.0f ms  worst fill=%.0f ms  full file=%.0f ms  move=%.0f ms  worst delete=%.0f ms  "
                "scrub=%.0f ms (%u merges)  after: %u files %u blocks\n", store, cap, len, first, worst, full, move, del, scrub, r.merged,
                st.files, st.blocks);
    for (const double m : {first, worst, full, del})
        if (m > w.ms) {
            w.ms = m;
            w.what = store;
        }
    if (move > w.move) w.move = move;
}

void test_cost_model() {
    Worst w;
    cost_case("emk", 140, 98 + 8, w);      // emlib record: 98 B cable + an average quirk block
    cost_case("card", 64, 264, w);         // stamp + framed card
    cost_case("deep", 12, 264 + 412, w);   // a Deep card with its worst block
    cost_case("twin", 12, 129, w);
    std::printf("worst single save: %.0f ms (%s); worst move (two file writes): %.0f ms\n", w.ms, w.what, w.move);
    CHECK_COND(w.ms < 250);
    CHECK_COND(w.move < 500);
}

// ---- Damaged files (an erased block under a live file, e.g. a native-area restore over the volume) ----
using Bytes = std::vector<std::uint8_t>;
Bytes framed(std::uint16_t key, const Bytes& d, std::uint8_t gen = 0) {
    Bytes o(ps::kOverhead + d.size());
    ps::frame(o, key, gen, ps::kNoSrc, d);
    return o;
}
Bytes cat(std::initializer_list<Bytes> parts) {
    Bytes o;
    for (const auto& p : parts) o.insert(o.end(), p.begin(), p.end());
    return o;
}
Bytes ff(std::size_t n) { return Bytes(n, 0xFF); }
void put_file(Vol& v, unsigned i, const Bytes& b) {
    v.f.mkdir("/t");
    char p[16];
    std::snprintf(p, sizeof p, "/t/%02u.pk", i);
    CHECK_EQ(int(v.f.write_file(p, b)), 0);
}
Bytes get(ps::Store& s, Vol& v, std::uint16_t k) {
    Bytes o(ps::kMaxData);
    std::size_t n = 0;
    if (s.get(k, o, n, v.work) != ps::Err::Ok) return {};
    o.resize(n);
    return o;
}

// The reader skips a run of 0xFF (erased flash) and reads on: the records behind it come back. A frame whose key's low byte is
// 0xFF is not eaten by the run; a run at the end is damage too.
void test_ff_run_is_skipped() {
    {
        Vol v;
        const Bytes a = rec(1, 0, 465), b = rec(0xC001, 0, 44);
        put_file(v, 0, cat({ff(571), framed(1, a), framed(0xC001, b)}));
        ps::Store s(v.f, "/t", "t");
        CHECK_EQ(get(s, v, 1) == a, 1);
        CHECK_EQ(get(s, v, 0xC001) == b, 1);
        const auto st = s.stats(v.work);
        CHECK_EQ(st.records, 2u); CHECK_EQ(st.bad, 1u);
        unsigned dups = 0;
        CHECK_EQ(dump(s, v.work, &dups).size(), 2u); CHECK_EQ(dups, 0u);
    }
    {
        Vol v;
        const Bytes a = rec(0xFF, 0, 30);
        put_file(v, 0, cat({ff(100), framed(0x00FF, a)}));
        ps::Store s(v.f, "/t", "t");
        CHECK_EQ(get(s, v, 0x00FF) == a, 1);
    }
    {
        Vol v;
        const Bytes a = rec(1, 0, 30);
        put_file(v, 0, cat({framed(1, a), ff(50)}));
        ps::Store s(v.f, "/t", "t");
        CHECK_EQ(get(s, v, 1) == a, 1);
        CHECK_EQ(s.stats(v.work).bad, 1u);
    }
}

// A record read only past a skipped run is a recovered one: any copy of its key read without a skip wins, wherever it is; among
// recovered copies the later one in its file wins, and the lowest file among files. One copy per key is visited.
void test_recovered_copy_never_shadows() {
    const Bytes old_ = rec(5, 0, 40), new_ = rec(5, 1, 40);
    auto check = [&](Vol& v, const Bytes& want) {
        ps::Store s(v.f, "/t", "t");
        CHECK_EQ(get(s, v, 5) == want, 1);
        unsigned dups = 0;
        const auto m = dump(s, v.work, &dups);
        CHECK_EQ(dups, 0u); CHECK_EQ(m.size(), 1u); CHECK_EQ(m.count(5) && m.at(5) == want, 1);
    };
    { Vol v; put_file(v, 0, cat({ff(64), framed(5, old_)})); put_file(v, 1, framed(5, new_)); check(v, new_); }   // clean copy in the higher file
    { Vol v; put_file(v, 0, framed(5, new_)); put_file(v, 1, cat({ff(64), framed(5, old_)})); check(v, new_); }   // clean copy in the lower file
    { Vol v; put_file(v, 0, cat({ff(64), framed(5, old_), framed(5, new_)})); check(v, new_); }                   // both recovered, one file: the later
    { Vol v; put_file(v, 0, cat({ff(64), framed(5, new_)})); put_file(v, 1, cat({ff(64), framed(5, old_)})); check(v, new_); }   // the lower file
}

// Any rewrite of a damaged file keeps its good records only (the run goes) and remembers which were recovered, so a stale copy
// still loses after the rewrite; fs check counts them until a scrub, which drops the stale copies and leaves clean files.
void test_rewrite_and_scrub_repair() {
    Vol v;
    const Bytes old_ = rec(5, 0, 40), new_ = rec(5, 1, 40), a = rec(1, 0, 300), c = rec(3, 0, 50);
    put_file(v, 0, cat({ff(571), framed(1, a), framed(5, old_)}));
    put_file(v, 1, framed(5, new_));
    {
        ps::Store s(v.f, "/t", "t");
        CHECK_EQ(int(s.put(3, c, v.work)), 0);   // lands in file 0 (the fullest it fits): the file is rewritten
        std::size_t sz = 0;
        CHECK_EQ(int(v.f.size_of("/t/00.pk", sz)), 0);
        CHECK_EQ(sz, ps::kOverhead * 3 + a.size() + old_.size() + c.size());   // the run is gone
        CHECK_EQ(get(s, v, 5) == new_, 1);
        CHECK_EQ(get(s, v, 1) == a, 1);
        CHECK_EQ(get(s, v, 3) == c, 1);
        CHECK_EQ(s.stats(v.work).bad, 2u);   // the two recovered records, until a scrub
    }
    v.remount();
    {
        ps::Store s(v.f, "/t", "t");
        CHECK_EQ(get(s, v, 5) == new_, 1);
        const auto sc = s.scrub(v.work);
        CHECK_EQ(int(sc.err), 0);
        const auto st = s.stats(v.work);
        CHECK_EQ(st.bad, 0u); CHECK_EQ(st.records, 3u);
    }
    v.remount();
    ps::Store s(v.f, "/t", "t");
    unsigned dups = 0;
    const auto m = dump(s, v.work, &dups);
    CHECK_EQ(dups, 0u); CHECK_EQ(m.size(), 3u);
    CHECK_EQ(m.count(5) && m.count(1) && m.count(3) && m.at(5) == new_ && m.at(1) == a && m.at(3) == c, 1);
    CHECK_EQ(int(s.remove(1, v.work)), 0);
    CHECK_EQ(get(s, v, 1).empty(), 1);
}

// A scrub alone repairs a damaged file that cannot merge with another (the device: two files of ~1 KB each).
void test_scrub_repairs_without_merge() {
    Vol v;
    const Bytes a = rec(1, 0, 465), b = rec(0xC001, 0, 44), st_ = rec(0x8001, 0, 900);
    put_file(v, 0, cat({ff(571), framed(1, a), framed(0xC001, b)}));
    put_file(v, 1, framed(0x8001, st_));
    ps::Store s(v.f, "/t", "t");
    CHECK_EQ(int(s.scrub(v.work).err), 0);
    const auto st = s.stats(v.work);
    CHECK_EQ(st.bad, 0u); CHECK_EQ(st.records, 3u); CHECK_EQ(st.files, 2u);
    CHECK_EQ(get(s, v, 1) == a && get(s, v, 0xC001) == b && get(s, v, 0x8001) == st_, 1);
}

}  // namespace

// A get remembers the file its key was in while the volume is unchanged: the web reads one card in 48 B chunks, and each chunk
// walked the directory and the files before it (15-42 ms of main loop on the K2, 2026-12-10). A repeat reads one file; any
// write (prog or erase) forgets the files, so a moved or replaced record still reads right.
void test_get_remembers_the_file() {
    Vol v;
    ps::Store s(v.f, "/m", "m");
    for (std::uint16_t k = 1; k <= 24; ++k) CHECK_EQ(int(s.put(k, rec(k, 0, 600), v.work)), int(ps::Err::Ok));   // two per file
    std::array<std::uint8_t, 700> out{};
    std::size_t n = 0;
    auto cost = [&](std::uint16_t key, unsigned ver) {
        const std::uint64_t r0 = k2test::volume_read_bytes(v.disk, v.f);
        CHECK_EQ(int(s.get(key, out, n, v.work)), int(ps::Err::Ok));
        CHECK_COND(n == 600 && std::equal(out.begin(), out.begin() + 600, rec(key, ver, 600).begin()));
        return k2test::volume_read_bytes(v.disk, v.f) - r0;
    };
    const std::uint64_t first = cost(24, 0), again = cost(24, 0);
    std::printf("get of the 24th key: first %llu B read, repeat %llu B\n", (unsigned long long)first, (unsigned long long)again);
    CHECK_COND(again * 6 < first);                    // one file instead of the walk
    cost(23, 0); CHECK_COND(cost(24, 0) == again);    // a few keys are kept
    CHECK_EQ(int(s.put(24, rec(24, 1, 300), v.work)), int(ps::Err::Ok));   // replaced: the write forgets the memo
    CHECK_EQ(int(s.get(24, out, n, v.work)), int(ps::Err::Ok));
    CHECK_COND(n == 300 && std::equal(out.begin(), out.begin() + 300, rec(24, 1, 300).begin()));
    CHECK_EQ(int(s.remove(24, v.work)), int(ps::Err::Ok));
    CHECK_EQ(int(s.get(24, out, n, v.work)), int(ps::Err::NotFound));
    CHECK_EQ(int(s.get(99, out, n, v.work)), int(ps::Err::NotFound));
    std::array<std::uint8_t, 10> small{};
    CHECK_EQ(int(s.get(23, small, n, v.work)), int(ps::Err::TooBig));    // memo path keeps TooBig and the length
    CHECK_EQ(n, 600u);
}

// ---- stepped mode: a write over several calls, one flash step each (fs::Fs::flight) ---------------------------------------------

struct Steps {
    int calls = 0;
    double worst = 0;        // the RAM disk cost model of the slowest call
    double worst_data = 0;   // of the slowest call that wrote file data (flight phase Data)
    int compactions = 0;     // calls over 50 ms: a metadata commit that compacted its pair (one erase + the pair's live data)
    ps::Err last = ps::Err::Ok;
};

// Calls op until it stops answering Again, with the work buffer scribbled over between calls (a fresh scratch lease each pass).
template <class Op>
Steps drive(Vol& v, ps::Store& s, Op op) {
    Steps r;
    s.stepped(true);
    for (int guard = 0; guard < 400; ++guard) {
        v.work.fill(std::uint8_t(0xA5 + guard));
        v.disk.reset_counters();
        const bool data = v.f.flight_phase() == fs::Fs::Flight::Data;
        r.last = op(s, std::span<std::uint8_t>(v.work));
        ++r.calls;
        r.worst = std::max(r.worst, v.disk.cost_ms());
        if (data) r.worst_data = std::max(r.worst_data, v.disk.cost_ms());
        else if (v.disk.erases > 0) { ++r.compactions; CHECK_EQ(unsigned(v.disk.erases), 1u); }
        if (std::getenv("STEP_TRACE") && v.disk.erases > 0)
            std::printf("    call %d: %.1f ms, %u erases, %u half-words, flight phase %d, result %d\n", r.calls, v.disk.cost_ms(),
                        unsigned(v.disk.erases), unsigned(v.disk.halfwords), int(v.f.flight_phase()), int(r.last));
        if (r.last != ps::Err::Again) break;
    }
    s.stepped(false);
    return r;
}

void test_stepped_matches_sync() {
    Vol a, b;   // a: stepped, b: the same operations whole
    ps::Store sa(a.f, "/db", "db"), sb(b.f, "/db", "db");
    double worst = 0, worst_data = 0;
    int most = 0, calls = 0, compactions = 0;
    const auto both = [&](const char* what, auto op) {
        const Steps r = drive(a, sa, op);
        const ps::Err e = op(sb, std::span<std::uint8_t>(b.work));
        CHECK_EQ(int(r.last), int(e));
        CHECK_EQ(dump(sa, a.work) == dump(sb, b.work), true);
        CHECK_EQ(sa.busy(), false);
        CHECK_EQ(a.f.in_flight(), false);
        worst = std::max(worst, r.worst);
        worst_data = std::max(worst_data, r.worst_data);
        most = std::max(most, r.calls);
        calls += r.calls;
        compactions += r.compactions;
        (void)what;
    };
    for (std::uint16_t k = 1; k <= 30; ++k)
        both("fill", [k](ps::Store& s, std::span<std::uint8_t> w) { return s.put(k, rec(k, 0, 98), w); });
    both("replace", [](ps::Store& s, std::span<std::uint8_t> w) { return s.put(3, rec(3, 1, 98), w); });
    both("move", [](ps::Store& s, std::span<std::uint8_t> w) { return s.put(2, rec(2, 1, 600), w); });
    both("move back", [](ps::Store& s, std::span<std::uint8_t> w) { return s.put(2, rec(2, 2, 1100), w); });
    both("remove", [](ps::Store& s, std::span<std::uint8_t> w) { return s.remove(4, w); });
    both("remove none", [](ps::Store& s, std::span<std::uint8_t> w) { return s.remove(4, w); });
    both("insert", [](ps::Store& s, std::span<std::uint8_t> w) { return s.put(77, rec(77, 0, 1000), w); });
    for (std::uint16_t k = 1; k <= 30; ++k)
        both("empty", [k](ps::Store& s, std::span<std::uint8_t> w) { return s.remove(k, w); });
    for (std::uint16_t k = 1; k <= ps::kMaxFiles; ++k)
        both("one a file", [k](ps::Store& s, std::span<std::uint8_t> w) { return s.put(std::uint16_t(100 + k), rec(k, 0, 1000), w); });
    for (std::uint16_t k = 1; k <= ps::kMaxFiles; ++k)
        both("shrink", [k](ps::Store& s, std::span<std::uint8_t> w) { return s.put(std::uint16_t(100 + k), rec(k, 1, 400), w); });
    both("merge on full", [](ps::Store& s, std::span<std::uint8_t> w) { return s.put(500, rec(500, 0, 1000), w); });
    std::printf("  stepped saves: worst data call %.1f ms, worst call %.1f ms (a metadata compaction: %d of %d calls), most calls a save %d\n",
                worst_data, worst, compactions, calls, most);
    CHECK_EQ(worst_data <= k2test::RamDisk::kEraseMs + 0.5, true);   // one erase or one 256 B window, never both
}

// The plan's flight dropped from outside (another fs call that drops it): planned again from the files, the same end state. A
// dropped plan (the caller gave up) leaves the files as they were.
void test_stepped_dropped_flight() {
    Vol v;
    ps::Store s(v.f, "/db", "db");
    fill(s, v.work);
    const auto before = dump(s, v.work);
    s.stepped(true);
    for (int i = 0; i < 4; ++i) CHECK_EQ(int(s.put(2, rec(2, 1, 600), v.work)), int(ps::Err::Again));
    s.abandon();
    CHECK_EQ(s.busy(), false);
    CHECK_EQ(v.f.in_flight(), false);
    CHECK_EQ(dump(s, v.work) == before, true);
    for (int i = 0; i < 4; ++i) CHECK_EQ(int(s.put(2, rec(2, 1, 600), v.work)), int(ps::Err::Again));
    v.f.flight_abort();
    const Steps r = drive(v, s, [](ps::Store& st, std::span<std::uint8_t> w) { return st.put(2, rec(2, 1, 600), w); });
    CHECK_EQ(int(r.last), int(ps::Err::Ok));
    auto want = before;
    want[2] = rec(2, 1, 600);
    unsigned dups = 0;
    CHECK_EQ(dump(s, v.work, &dups) == want, true);
    CHECK_EQ(dups, 0u);
}

void test_stepped_power_cuts() {
    const auto stepped = [](auto op) {
        return [op](ps::Store& s, std::span<std::uint8_t> w) {
            s.stepped(true);
            for (int i = 0; i < 400 && op(s, w) == ps::Err::Again; ++i) {}
            s.stepped(false);
        };
    };
    cut_sweep("stepped insert", fill, stepped([](ps::Store& s, std::span<std::uint8_t> w) { return s.put(77, rec(77, 1, 98), w); }), 77,
              rec(77, 1, 98), false);
    cut_sweep("stepped replace", fill, stepped([](ps::Store& s, std::span<std::uint8_t> w) { return s.put(3, rec(3, 1, 98), w); }), 3,
              rec(3, 1, 98), false);
    cut_sweep("stepped move", fill, stepped([](ps::Store& s, std::span<std::uint8_t> w) { return s.put(2, rec(2, 1, 600), w); }), 2,
              rec(2, 1, 600), false);
    cut_sweep("stepped remove", fill, stepped([](ps::Store& s, std::span<std::uint8_t> w) { return s.remove(4, w); }), 4, {}, true);
    cut_sweep("stepped merge on full", fragmented,
              stepped([](ps::Store& s, std::span<std::uint8_t> w) { return s.put(500, rec(500, 0, 1000), w); }), 500, rec(500, 0, 1000), false);
}

// A boot settle whose drop fails leaves the store unsettled: the next put drops the copy a move left.
void test_failed_settle_settles_later() {
    for (int c = 0; c < 400; ++c) {
        Vol v;
        {
            ps::Store s(v.f, "/db", "db");
            fill(s, v.work);
            v.disk.cut_after(c);
            s.put(2, rec(2, 1, 600), v.work);   // a move cut between its two writes
            v.disk.revive();
        }
        v.remount();
        ps::Store s2(v.f, "/db", "db");
        unsigned dups = 0;
        dump(s2, v.work, &dups);
        if (dups == 0) continue;
        v.disk.cut_after(0);
        CHECK_COND(s2.settle(v.work).err != ps::Err::Ok);
        v.disk.revive();
        v.remount();
        CHECK_EQ(int(s2.put(999, rec(999, 0, 50), v.work)), int(ps::Err::Ok));
        dups = 0;
        const auto m = dump(s2, v.work, &dups);
        CHECK_EQ(dups, 0u);
        CHECK_COND(m.count(2) && m.at(2) == rec(2, 1, 600));
        return;
    }
    CHECK_COND(false);   // no cut left two copies
}

// The call hook brackets every timed call: Begin, then Step while a stepped write answers Again, Done before Saved.
std::string g_edges;
void test_call_edges() {
    ps::set_hooks(nullptr, [](const char*, const ps::Cost&) { g_edges += 'S'; },
                  [](ps::Edge e) { g_edges += e == ps::Edge::Begin ? 'b' : e == ps::Edge::Step ? 's' : 'd'; });
    Vol v;
    ps::Store s(v.f, "/db", "db");
    CHECK_EQ(int(s.put(1, rec(1, 0, 40), v.work)), int(ps::Err::Ok));
    CHECK_EQ(g_edges == "bdS", true);
    g_edges.clear();
    const Steps r = drive(v, s, [](ps::Store& st, std::span<std::uint8_t> w) { return st.put(1, rec(1, 1, 600), w); });
    CHECK_EQ(int(r.last), int(ps::Err::Ok));
    std::string want;
    for (int i = 1; i < r.calls; ++i) want += "bs";
    CHECK_EQ(g_edges == want + "bdS", true);
    CHECK_EQ(r.calls > 1, true);
    ps::set_hooks(nullptr, nullptr);
}

int main() {
    test_call_edges();
    test_failed_settle_settles_later();
    test_one_block_holds_a_block_sized_file();
    test_round_trip_replace_remove();
    test_packs_many_records();
    test_reuses_existing_file_until_overflow();
    test_floor_refuses_saves();
    test_full_is_an_error();
    test_power_cuts();
    test_full_names_merge_first();
    test_bad_crc_is_counted();
    test_ff_run_is_skipped();
    test_recovered_copy_never_shadows();
    test_rewrite_and_scrub_repair();
    test_scrub_repairs_without_merge();
    test_cost_model();
    test_get_remembers_the_file();
    test_stepped_matches_sync();
    test_stepped_dropped_flight();
    test_stepped_power_cuts();
    return test_report("test_packstore");
}
