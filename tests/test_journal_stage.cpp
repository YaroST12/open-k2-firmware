// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the journal's stage (k2/chargertest/journal_stage.hpp): staged writes read back merged over the volume and
// never touch it, a patch is the byte difference, the drain puts the merged files on the volume and leaves the ring blank, and a
// power cut at any program or erase (staging, draining, erasing) reads back every file as before or after the write it cut.
#include <array>
#include <cstdio>
#include <memory>
#include <optional>
#include <vector>

#include "k2/chargertest/journal_stage.hpp"
#include "k2/core/scratch.hpp"
#include "k2/drivers/flash.hpp"
#include "ramflash.hpp"
#include "test_util.h"

using namespace k2;
namespace cj = k2::charger_journal;
using k2test::RamFlash;
using Bytes = std::vector<std::uint8_t>;
using Model = std::array<std::optional<Bytes>, cj::kStageFiles>;

namespace {

Bytes bytes(std::size_t n, unsigned salt) {
    Bytes v(n);
    for (std::size_t i = 0; i < n; ++i) v[i] = std::uint8_t(i * 7 + salt * 31 + 3);
    return v;
}

struct Rig {
    RamFlash flash;
    std::unique_ptr<fs::Fs> fs;
    std::unique_ptr<ringlog::RingN<flash::kStageSectors>> ring;
    std::unique_ptr<cj::Staging> st;
    cj::Staging::Open opened;
    Rig() {
        fs = std::make_unique<fs::Fs>(flash, flash::kFsBlocks);
        bool fm = false;
        fs->mount_or_format(fm);
        boot();
    }
    // A reboot: the volume remounted, the ring scanned, the stage opened.
    void boot() {
        st.reset(); ring.reset();
        fs->unmount();
        CHECK_EQ(int(fs->mount()), int(fs::Err::Ok));
        ring = std::make_unique<ringlog::RingN<flash::kStageSectors>>(flash, flash::kStageBase, flash::kStageKind);
        ring->scan();
        st = std::make_unique<cj::Staging>(*ring, *fs);
        opened = st->open();
    }
    // What the volume holds (no stage).
    std::optional<Bytes> on_volume(std::size_t f) {
        std::size_t n = 0;
        if (fs->size_of(cj::stage_path(f), n) != fs::Err::Ok) return std::nullopt;
        Bytes b(n);
        std::size_t got = 0;
        if (n && fs->read_file(cj::stage_path(f), b, got) != fs::Err::Ok) return Bytes{0xEE};
        return b;
    }
    std::optional<Bytes> merged(std::size_t f) {
        std::size_t n = 0;
        if (st->size_of(cj::stage_path(f), n) != fs::Err::Ok) return std::nullopt;
        Bytes b(n);
        std::size_t got = 0;
        if (n && (st->read_file(cj::stage_path(f), b, got) != fs::Err::Ok || got != n)) return Bytes{0xEE};
        return b;
    }
    bool merged_is(const Model& m) {
        for (std::size_t f = 0; f < cj::kStageFiles; ++f) if (merged(f) != m[f]) return false;
        return true;
    }
    bool volume_is(const Model& m) {
        for (std::size_t f = 0; f < cj::kStageFiles; ++f) if (on_volume(f) != m[f]) return false;
        return true;
    }
    void put_volume(std::size_t f, const Bytes& b) {
        fs->mkdir("/jr");
        CHECK_EQ(int(fs->write_file(cj::stage_path(f), b)), int(fs::Err::Ok));
    }
    // Drains and erases to the end.
    unsigned drain_all() {
        unsigned n = 0;
        for (; n < 200; ++n) if (st->step(true) == cj::Staging::Step::Idle) break;
        return n;
    }
};

struct Src { const Bytes* b; };
void fill_from(void* c, std::size_t off, std::span<std::uint8_t> out) {
    const Bytes& b = *static_cast<Src*>(c)->b;
    for (std::size_t k = 0; k < out.size(); ++k) out[k] = b[off + k];
}
fs::Err chunks(cj::Staging& st, std::size_t f, const Bytes& b) {
    Src s{&b};
    return st.write_chunks(cj::stage_path(f), b.size(), fill_from, &s);
}

constexpr std::size_t kPd = 1, kPps = 2, kPh = 6, kFin = 10;

void test_paths() {
    CHECK_EQ(cj::stage_file("/jr/h.rec"), 0);
    CHECK_EQ(cj::stage_file("/jr/pd.sec"), 1);
    CHECK_EQ(cj::stage_file("/jr/fin.rec"), 10);
    CHECK_EQ(cj::stage_file("/jr/sp.rec"), -1);
    for (std::size_t f = 0; f < cj::kStageFiles; ++f) CHECK_EQ(cj::stage_file(cj::stage_path(f)), int(f));
}

// Staged writes read back merged and leave the volume alone; a small change is a small patch; a reboot reads the same.
void test_staged_writes_read_merged() {
    Rig r;
    const Bytes old_pd = bytes(500, 1), old_fin = bytes(6, 2);
    r.put_volume(kPd, old_pd); r.put_volume(kFin, old_fin);
    CHECK_EQ(int(r.st->mode()), int(cj::Staging::Mode::Ready));
    CHECK_EQ(r.st->clean(), true);
    CHECK_EQ(r.st->begin(7), true);
    CHECK_EQ(r.st->staging(), true);
    const std::uint32_t progs0 = r.fs->prog_bytes(), erases0 = r.fs->erase_count();
    Bytes pd = old_pd; pd[40] ^= 0x55; pd[41] ^= 0x55; pd[300] ^= 1;
    CHECK_EQ(int(chunks(*r.st, kPd, pd)), int(fs::Err::Ok));          // a patch over the volume's file
    const std::uint32_t after_patch = r.st->bytes();
    CHECK_EQ(after_patch < 80, true);
    const Bytes hdr = bytes(178, 3);
    CHECK_EQ(int(r.st->write(cj::stage_path(0), hdr)), int(fs::Err::Ok));
    CHECK_EQ(int(r.st->remove(cj::stage_path(kFin))), int(fs::Err::Ok));
    CHECK_EQ(int(r.st->remove(cj::stage_path(kPh))), int(fs::Err::NotFound));   // nothing there: nothing staged
    CHECK_EQ(r.fs->prog_bytes(), progs0);                              // the volume untouched
    CHECK_EQ(r.fs->erase_count(), erases0);
    Model m{}; m[kPd] = pd; m[0] = hdr;
    CHECK_EQ(r.merged_is(m), true);
    std::array<std::uint8_t, 10> part{}; std::size_t n = 0;
    CHECK_EQ(int(r.st->read_at(cj::stage_path(kPd), 36, part, n)), int(fs::Err::Ok));
    CHECK_EQ(n, 10u);
    CHECK_EQ(Bytes(part.begin(), part.end()) == Bytes(pd.begin() + 36, pd.begin() + 46), true);
    CHECK_EQ(int(r.st->read_at(cj::stage_path(kPd), 495, part, n)), int(fs::Err::Ok));
    CHECK_EQ(n, 5u);
    Bytes pd2 = pd; pd2[499] = 0;
    CHECK_EQ(int(chunks(*r.st, kPd, pd2)), int(fs::Err::Ok));
    CHECK_EQ(int(chunks(*r.st, kPd, pd2)), int(fs::Err::Ok));          // no change: nothing staged
    m[kPd] = pd2;
    const unsigned recs = r.st->records();
    r.boot();
    CHECK_EQ(r.st->staging(), true);
    CHECK_EQ(r.opened.run, 7u);
    CHECK_EQ(r.opened.records, recs);
    CHECK_EQ(r.opened.files, 3u);
    CHECK_EQ(r.merged_is(m), true);
    Model vol{}; vol[kPd] = old_pd; vol[kFin] = old_fin;
    CHECK_EQ(r.volume_is(vol), true);
}

// The drain puts the merged files on the volume, sweeps files the journal no longer has, and leaves the ring blank.
void test_drain_puts_the_files_on_the_volume() {
    Rig r;
    r.put_volume(kFin, bytes(6, 2));
    r.fs->mkdir("/jr");
    CHECK_EQ(int(r.fs->write_file("/jr/sp.rec", bytes(30, 9))), int(fs::Err::Ok));
    CHECK_EQ(r.st->begin(3), true);
    Model m{};
    m[0] = bytes(178, 4); m[kPd] = bytes(900, 5); m[kPps] = bytes(300, 6); m[kPh] = bytes(16, 7);
    CHECK_EQ(int(r.st->remove(cj::stage_path(kFin))), int(fs::Err::Ok));
    for (std::size_t f : {std::size_t(0), kPd, kPps, kPh}) CHECK_EQ(int(chunks(*r.st, f, *m[f])), int(fs::Err::Ok));
    CHECK_EQ(r.st->undrained(), true);
    const unsigned steps = r.drain_all();
    CHECK_EQ(steps > 0 && steps < 200, true);
    CHECK_EQ(r.st->clean(), true);
    CHECK_EQ(int(r.st->mode()), int(cj::Staging::Mode::Ready));
    CHECK_EQ(r.volume_is(m), true);
    CHECK_EQ(r.fs->exists("/jr/sp.rec"), false);
    CHECK_EQ(r.merged_is(m), true);
    r.boot();
    CHECK_EQ(int(r.st->mode()), int(cj::Staging::Mode::Ready));
    CHECK_EQ(r.merged_is(m), true);
}

// Without the scratch arena a change is a whole File, read back the same.
void test_without_the_arena_a_write_is_a_whole_file() {
    Rig r;
    CHECK_EQ(r.st->begin(1), true);
    const Bytes a = bytes(400, 1);
    CHECK_EQ(int(chunks(*r.st, kPd, a)), int(fs::Err::Ok));
    const std::uint32_t b0 = r.st->bytes();
    Bytes b = a; b[10] ^= 1;
    {
        const scratch::Lease lease("test");
        CHECK_EQ(int(chunks(*r.st, kPd, b)), int(fs::Err::Ok));
    }
    CHECK_EQ(r.st->bytes() - b0 > 400, true);
    Model m{}; m[kPd] = b;
    CHECK_EQ(r.merged_is(m), true);
}

// The stage's sectors full of another ring's data (the debug ring's top four before this layout): erased at idle, then clean.
void test_foreign_sectors_are_erased() {
    Rig r;
    ringlog::RingN<flash::kStageSectors> other(r.flash, flash::kStageBase, flash::kBbRingKind);
    other.scan();
    const Bytes p = bytes(1500, 1);
    for (int k = 0; k < 4; ++k) CHECK_EQ(other.append(1, p, {}), true);
    r.boot();
    CHECK_EQ(r.opened.foreign, 4u);
    CHECK_EQ(r.st->clean(), false);
    CHECK_EQ(r.st->begin(1), false);                 // not clean: the run writes to the volume
    CHECK_EQ(r.st->staging(), false);
    r.drain_all();
    CHECK_EQ(r.st->clean(), true);
    CHECK_EQ(r.st->begin(2), true);
}

// A START over staged records it cannot drain first voids them: the volume's newer files are never shadowed.
void test_begin_over_staged_records_voids_them() {
    Rig r;
    CHECK_EQ(r.st->begin(1), true);
    CHECK_EQ(int(chunks(*r.st, kPd, bytes(200, 1))), int(fs::Err::Ok));
    CHECK_EQ(r.st->begin(2), false);
    CHECK_EQ(r.st->undrained(), false);
    const Bytes direct = bytes(200, 2);
    CHECK_EQ(int(r.st->mkdir("/jr")), int(fs::Err::Ok));
    CHECK_EQ(int(chunks(*r.st, kPd, direct)), int(fs::Err::Ok));   // to the volume
    Model m{}; m[kPd] = direct;
    CHECK_EQ(r.merged_is(m), true);
    r.boot();
    CHECK_EQ(r.merged_is(m), true);
}

// A long run: low() asks for a drain inside the run (no erase), then the rest goes to the volume; an append with no room at all
// drains everything at once.
void test_low_and_overflow() {
    Rig r;
    CHECK_EQ(r.st->begin(1), true);
    Model m{};
    unsigned k = 0;
    while (!r.st->low() && k < 100) { m[k % 5 + 1] = bytes(700, k); CHECK_EQ(int(chunks(*r.st, k % 5 + 1, *m[k % 5 + 1])), int(fs::Err::Ok)); ++k; }
    CHECK_EQ(r.st->low(), true);
    const std::uint64_t erases0 = r.flash.erases;
    unsigned n = 0;
    while (r.st->staging() && n < 50) { r.st->step(false); ++n; }
    CHECK_EQ(int(r.st->mode()), int(cj::Staging::Mode::Spent));
    CHECK_EQ(r.st->overflowed(), false);
    CHECK_EQ(r.volume_is(m), true);
    CHECK_EQ(r.st->clean(), false);                  // the sectors wait for idle
    m[kPd] = bytes(700, 99);
    CHECK_EQ(int(chunks(*r.st, kPd, *m[kPd])), int(fs::Err::Ok));
    CHECK_EQ(r.merged_is(m), true);
    CHECK_EQ(r.volume_is(m), true);
    (void)erases0;
    // overflow: keep writing whole files past the room
    Rig o;
    CHECK_EQ(o.st->begin(1), true);
    Model mo{};
    unsigned refused = 0;
    for (unsigned j = 0; j < 30; ++j) {
        const Bytes b = bytes(1900, j);
        fs::Err e;
        {
            const scratch::Lease lease("test");      // whole Files, the fastest way to fill it
            e = chunks(*o.st, j % 5 + 1, b);
        }
        if (e == fs::Err::Again) {   // the drain needs the arena: this write fails, nothing staged is voided
            ++refused;
            CHECK_EQ(o.st->staging(), true);
            CHECK_EQ(o.merged_is(mo), true);
            e = chunks(*o.st, j % 5 + 1, b);         // the arena free: the overflow drains, the write goes to the volume
        }
        CHECK_EQ(int(e), int(fs::Err::Ok));
        mo[j % 5 + 1] = b;
    }
    CHECK_EQ(refused, 1u);
    CHECK_EQ(o.st->overflowed(), true);
    CHECK_EQ(o.merged_is(mo), true);
    o.boot();
    CHECK_EQ(o.merged_is(mo), true);
    CHECK_EQ(o.volume_is(mo), true);
}

// The low water follows the largest file staged: room for it (grown by kGrowSlack) and a Drained, so the journal's next write of
// that file never meets a full ring and overflow() stays the fallback.
void test_low_water_follows_the_largest_file() {
    Rig r;
    CHECK_EQ(r.st->begin(1), true);
    CHECK_EQ(r.st->low_water(), cj::Staging::kLowWater);
    CHECK_EQ(int(chunks(*r.st, kPd, bytes(300, 1))), int(fs::Err::Ok));
    CHECK_EQ(r.st->low_water(), cj::Staging::kLowWater);   // small files: the fixed floor
    CHECK_EQ(int(chunks(*r.st, kPps, bytes(1500, 2))), int(fs::Err::Ok));
    CHECK_EQ(r.st->low_water(), 2u + 1500u + cj::Staging::kGrowSlack);
    r.boot();                                                // an adopted run keeps it (the scan sees the File)
    CHECK_EQ(r.st->low_water(), 2u + 1500u + cj::Staging::kGrowSlack);
    unsigned k = 0;
    while (!r.st->low() && k < 50) { CHECK_EQ(int(chunks(*r.st, kPps, bytes(1500, 3 + k))), int(fs::Err::Ok)); ++k; }
    CHECK_EQ(r.st->low(), true);
    CHECK_EQ(r.st->overflowed(), false);                     // low came before any write met a full ring
    unsigned n = 0;
    while (r.st->staging() && n < 20) { r.st->step(false); ++n; }   // the journal's drain, one file a pump
    CHECK_EQ(int(r.st->mode()), int(cj::Staging::Mode::Spent));
    CHECK_EQ(r.st->overflowed(), false);
}

// A power cut at any program or erase: staged writes read back as before or after the write the cut fell in; a cut in the drain
// or the erases loses nothing; after the reboot the drain finishes and the volume holds the files.
void test_power_cut_everywhere() {
    const Bytes old_pd = bytes(500, 1), old_fin = bytes(6, 2);
    struct Op { int kind; std::size_t f; Bytes b; };   // 0 write, 1 chunks, 2 remove
    std::vector<Op> ops;
    ops.push_back({1, kPd, [&] { Bytes b = old_pd; b[3] ^= 9; b[200] ^= 9; return b; }()});
    ops.push_back({0, 0, bytes(178, 3)});
    ops.push_back({2, kFin, {}});
    ops.push_back({1, kPps, bytes(320, 4)});
    ops.push_back({0, kPh, bytes(16, 5)});
    ops.push_back({1, kPd, [&] { Bytes b = old_pd; b[3] ^= 9; b[200] ^= 9; b[499] ^= 1; return b; }()});
    ops.push_back({2, kPh, {}});
    ops.push_back({0, kPh, bytes(16, 6)});
    std::vector<Model> snap(1);
    snap[0][kPd] = old_pd; snap[0][kFin] = old_fin;
    for (const Op& op : ops) {
        Model m = snap.back();
        if (op.kind == 2) m[op.f].reset(); else m[op.f] = op.b;
        snap.push_back(m);
    }
    const auto play = [&](Rig& r, int& cut_in) {
        cut_in = -1;
        if (!r.st->begin(5)) { cut_in = 0; return; }
        if (r.flash.dead()) { cut_in = 0; return; }
        for (std::size_t i = 0; i < ops.size(); ++i) {
            const Op& op = ops[i];
            if (op.kind == 0) r.st->write(cj::stage_path(op.f), op.b);
            else if (op.kind == 1) chunks(*r.st, op.f, op.b);
            else r.st->remove(cj::stage_path(op.f));
            if (r.flash.dead()) { cut_in = int(i) + 1; return; }
        }
        for (int s = 0; s < 200; ++s) {
            if (r.st->step(true) == cj::Staging::Step::Idle) break;
            if (r.flash.dead()) { cut_in = int(ops.size()) + 1; return; }
        }
    };
    Rig probe;
    probe.put_volume(kPd, old_pd); probe.put_volume(kFin, old_fin);
    const int ops0 = probe.flash.ops();
    int c = 0;
    play(probe, c);
    CHECK_EQ(c, -1);
    CHECK_EQ(probe.volume_is(snap.back()), true);
    const int total = probe.flash.ops() - ops0;
    int bad = 0, cuts = 0;
    for (int cut = 0; cut < total; ++cut) {
        Rig r;
        r.put_volume(kPd, old_pd); r.put_volume(kFin, old_fin);
        r.flash.cut_after(cut);
        int in = -1;
        play(r, in);
        r.flash.revive();
        r.boot();
        ++cuts;
        bool ok;
        if (in < 0) ok = r.merged_is(snap.back());
        else if (in == 0) ok = r.merged_is(snap[0]);
        else if (std::size_t(in) <= ops.size()) ok = r.merged_is(snap[std::size_t(in) - 1]) || r.merged_is(snap[std::size_t(in)]);
        else ok = r.merged_is(snap.back());
        Model seen{};
        for (std::size_t f = 0; f < cj::kStageFiles; ++f) seen[f] = r.merged(f);
        r.drain_all();
        ok = ok && r.st->clean() && r.volume_is(seen) && r.merged_is(seen);
        if (!ok) { if (++bad < 5) std::printf("cut %d (in op %d): wrong\n", cut, in); }
    }
    std::printf("[stage] cut sweep over %d ops: %d cuts, %d wrong\n", total, cuts, bad);
    CHECK_EQ(bad, 0);
}

}  // namespace

int main() {
    test_paths();
    test_staged_writes_read_merged();
    test_drain_puts_the_files_on_the_volume();
    test_without_the_arena_a_write_is_a_whole_file();
    test_foreign_sectors_are_erased();
    test_begin_over_staged_records_voids_them();
    test_low_and_overflow();
    test_low_water_follows_the_largest_file();
    test_power_cut_everywhere();
    return test_report("test_journal_stage");
}
