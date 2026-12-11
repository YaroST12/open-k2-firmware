// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Volume budget (docs/ARCHITECTURE.md "Volume budget"): what every store of the littlefs volume costs at its cap, and what
// the debug ring beside it holds. Each littlefs store is filled alone on a large RAM disk (so none runs out) and must stay
// within its row of the table below, the same numbers as the document: a store that grows goes red here first. Then every
// store is filled on one volume of the ring layout (flash::kFsVolumeBlocks, 89 blocks), in the order the device fills it,
// and the journal of the largest plan must still fit. The cables and report cards are packed stores
// (k2/core/packstore.hpp), filled through their own classes; the Black Box lives in the debug ring (k2/core/ringlog.hpp).
//
// Files of stores whose records need a whole subsystem to build (e-marker library, twins, transition captures, loop probe,
// PD stress journal and saved results, the small settings files, the log snapshot) are written at their real paths with their real sizes
// through the same Fs::write_file the stores use: littlefs's cost depends on the path, the size and the count only.
// The charger journal is filled through its own class.
#include <array>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "k2/battery/battery.hpp"
#include "k2/chargertest/charger_journal.hpp"
#include "k2/chargertest/report_card_store.hpp"
#include "k2/core/bbstore.hpp"
#include "k2/core/rd_intent.hpp"
#include "k2/drivers/flash.hpp"
#include "k2/loopprobe/loop_probe.hpp"
#include "k2/pd/emlib.hpp"
#include "k2/pdstress/journal.hpp"
#include "k2/pdspec/result.hpp"
#include "k2/pdstress/pdstress_store.hpp"
#include "k2/twin/library.hpp"
#include "ramdisk.hpp"
#include "ramflash.hpp"
#include "test_util.h"

using namespace k2;
namespace rc = k2::report_card;
namespace cj = k2::charger_journal;
namespace ct = k2::charger_test;

namespace {

// The small records stay inline (no data block of their own, docs/ARCHITECTURE.md "Volume budget").
static_assert(twin::kMaxFileBytes <= fs::kInlineMax);
static_assert(rdintent::kSize <= fs::kInlineMax);
static_assert(emlib::kFileSize <= fs::kInlineMax);

constexpr std::uint32_t kBase = flash::kFsBlocks;           // 89: unified littlefs volume
constexpr std::uint32_t kVolume = flash::kFsVolumeBlocks;   // 89: unified littlefs volume
constexpr std::uint32_t kLarge = 512;                       // one store alone, never out of room
static_assert(kBase == 89 && kVolume == 89);

struct Vol {
    std::uint32_t blocks;
    k2test::RamDisk disk;
    fs::Fs fs;
    std::uint32_t empty = 0;
    explicit Vol(std::uint32_t n) : blocks(n), disk(n), fs(disk, n) {
        bool fm = false;
        fs.mount_or_format(fm);
        empty = fs.used_blocks();
    }
    std::uint32_t used() { return fs.used_blocks(); }
    std::uint32_t free() { return blocks - used(); }
};

fs::Err put_file(fs::Fs& f, const char* path, std::size_t size, std::uint8_t salt) {
    std::vector<std::uint8_t> b(size);
    for (std::size_t i = 0; i < size; ++i) b[i] = std::uint8_t(i * 7 + salt);
    return f.write_file(path, b);
}

// ---- one filler per store: fills it to its cap, returns false when the volume ran out ------------------------------
bool fill_settings(fs::Fs& f) {
    // /usb.cfg, /cable.cfg, /prefs.cfg: 8 B records; /rd.rec 10 B; /.legacy 1 B
    return put_file(f, "/usb.cfg", 8, 1) == fs::Err::Ok && put_file(f, "/cable.cfg", 8, 2) == fs::Err::Ok &&
           put_file(f, "/prefs.cfg", 8, 3) == fs::Err::Ok && put_file(f, rdintent::kPath, rdintent::kSize, 4) == fs::Err::Ok &&
           put_file(f, "/.legacy", 1, 5) == fs::Err::Ok;
}
bool fill_log(fs::Fs& f) { return put_file(f, "/log.txt", 512, 6) == fs::Err::Ok; }   // storage.cpp kLogKeep
bool fill_lp(fs::Fs& f) { return f.mkdir("/lp") == fs::Err::Ok && put_file(f, "/lp/last.rec", loopprobe::kFileBytes, 7) == fs::Err::Ok; }
bool fill_ps(fs::Fs& f) { return f.mkdir("/ps") == fs::Err::Ok && put_file(f, "/ps/run.rec", pdstress::journal::kMaxBytes, 8) == fs::Err::Ok; }
// PD Stress saved results: kMaxSaved blobs plus the one in flight (a save writes the new result before it drops the oldest).
// The directory is the journal's, so it may already be there on the shared volume.
bool fill_psr(fs::Fs& f) {
    const fs::Err d = f.mkdir(pdstress::store::kDir);
    if (d != fs::Err::Ok && d != fs::Err::Exists) return false;
    for (std::uint16_t id = 1; id <= pdstress::store::kMaxSaved + 1; ++id) {
        std::array<char, pdstress::store::kPathLen> p{};
        pdstress::store::path_of(id, p);
        if (put_file(f, p.data(), pdstress::store::kFileBytes, std::uint8_t(id)) != fs::Err::Ok) return false;
    }
    return true;
}
bool fill_twin(fs::Fs& f) {
    if (f.mkdir(twin::kDir) != fs::Err::Ok) return false;
    twin::Library lib(f);
    std::vector<std::uint8_t> rec(twin::kMaxFileBytes), work(packstore::kWork);
    for (unsigned i = 1; i <= twin::kCapacity; ++i) {
        for (std::size_t k = 0; k < rec.size(); ++k) rec[k] = std::uint8_t(k * 7 + i);
        if (lib.db().put(std::uint16_t(i), rec, work) != packstore::Err::Ok) return false;
    }
    return true;
}
// Saved cables: records of the packed store in /emk (k2/core/packstore.hpp), one put per cable as a save writes them.
bool fill_emk_sized(fs::Fs& f, std::size_t size) {
    if (f.mkdir(emlib::kDir) != fs::Err::Ok) return false;
    emlib::Library lib(f);
    std::vector<std::uint8_t> rec(size), work(packstore::kWork);
    for (unsigned i = 1; i <= emlib::kCapacity; ++i) {
        for (std::size_t k = 0; k < size; ++k) rec[k] = std::uint8_t(k * 7 + i);
        const packstore::Err e = lib.db().put(std::uint16_t(i), rec, work);
        if (e == packstore::Err::Full && size == emlib::kMaxFileSize && i > 64) return true;
        if (e != packstore::Err::Ok) return false;
    }
    return true;
}
bool fill_emk(fs::Fs& f) { return fill_emk_sized(f, emlib::kFileSize); }             // 98 B: a cable without a quirk block
// 517 B: every cable with a full quirk block. Two to a 1280 B file, 32 files: the store is Full at 64 such cables (open:
// a 64-file mask would hold 128).
bool fill_emk_quirks(fs::Fs& f) { return fill_emk_sized(f, emlib::kMaxFileSize); }
// Report cards: kMaxCards cards in the packed store /rc, then re-tests of each (records move between files as they grow).
rc::Card card(std::uint32_t fp, unsigned variant);
std::span<std::uint8_t> card_work();
bool fill_rc(fs::Fs& f) {
    rc::Store s(f, card_work);
    for (unsigned k = 0; k < 2; ++k)
        for (unsigned i = 1; i <= rc::kMaxCards; ++i) {
            rc::Card c = card(i * 2654435761u | 1u, k);
            if (s.put(c) != rc::Err::Ok) return false;
        }
    return s.count() == rc::kMaxCards;
}
// PD Spec full runs: kMaxSpecCards cards with a section, the newest kMaxRuns keeping a run file of the longest blob (2538 B, two data
// blocks), every run saved twice (a re-run writes the new file whole before the old one goes), then seen again (its .pss count).
// The sections ride the packed /rc.
bool fill_rc_runs(fs::Fs& f) {
    rc::Store s(f, card_work);
    constexpr std::size_t kRun = pdspec::kMaxBlob + pdspec::kChangeBytes + pdspec::kFpBytes + pdspec::kProvBytes + pdspec::kMaxPlBytes;
    static_assert(kRun <= rc::kMaxRunBytes && kRun > fs::kBlockSize, "the worst run takes two data blocks");
    // The densest section a run writes: version 7, every check measured at two-byte widths, an 11-PDO matrix, full probe lists (1091 B with its provenance, of the 1.2 KB bound;
    // past 632 B a section takes a packed file of its own either way).
    pdspec::Matrix mx;
    for (std::size_t k = 0; k < pdspec::kCols; ++k) mx.kinds |= std::uint32_t(k < 4 ? pdspec::kColKindFix : k < 7 ? pdspec::kColKindPps : pdspec::kColKindAvs) << (2 * k);
    for (std::size_t id = 0; id < pdspec::kChecks; ++id)
        for (std::uint8_t pos = 1; pos <= pdspec::kCols; ++pos) mx.add(pdspec::Check(id), pos, pos % 3 == 0);
    specsec::rec::Head h;
    h.end = specsec::End::Done; h.families = pdspec::kFamAll;
    const auto cell = [](const void*, std::size_t id) {
        specsec::Cell c = specsec::make_cell(pdspec::Verdict::Fail, pdspec::Skip::None, 200, std::int16_t(8000 + id));
        c.lo = -8000; c.hi = 8000; c.n = 8000; c.a = 0x15; c.b = 0x33;
        return c;
    };
    const auto fails = [](const void*, std::size_t) { return std::uint16_t(300); };
    // full probe lists (8 windows, 8 spans) when they fit the section, as rec_from_engine writes it
    std::array<pdspec::Toggle, pdspec::kMaxToggles> tg{};
    std::array<pdspec::UdSpan, pdspec::kMaxToggles> ud{};
    const pdspec::ProbeLists pl{tg, 9, ud, 9};
    std::array<std::uint8_t, rc::kMaxSpecStore> w{};
    const std::array<std::uint8_t, specsec::rec::kProv> prov{};
    std::size_t wn = specsec::rec::write(h, cell, fails, nullptr, &mx, prov, w, &pl);
    if (!wn) wn = specsec::rec::write(h, cell, fails, nullptr, &mx, prov, w);
    std::printf("[budget] densest PD Spec section %zu B of %zu\n", wn, rc::kMaxSpecStore);
    if (wn <= specsec::kToolWireBytes) return false;
    const auto fill = [](void* c, std::size_t off, std::span<std::uint8_t> out) { std::memset(out.data(), std::uint8_t(off ^ *static_cast<unsigned*>(c)), out.size()); };
    for (unsigned k = 0; k < 2; ++k)
        for (unsigned i = 1; i <= rc::kMaxSpecCards; ++i) {
            rc::Card seed = card(i * 0x9E3779B1u | 1u, 0);
            if (s.put_spec(seed, std::span<const std::uint8_t>(w.data(), wn)) != rc::Err::Ok) return false;
            unsigned tag = i + k;
            if (s.put_run(seed.card_no, kRun, fill, &tag) != rc::Err::Ok) return false;
        }
    // Every kept run seen again: its count record (8 B, inline) in /rc's pair beside the packed files.
    unsigned bumped = 0;
    for (unsigned i = 1; i <= rc::kMaxSpecCards; ++i) {
        rc::RunSeen seen;
        rc::Identity id; id.fp = i * 0x9E3779B1u | 1u;
        const std::uint16_t no = s.card_of(id);
        bumped += no != 0 && s.bump_run(no, 1, 2, seen) == rc::Err::Ok && s.bump_run(no, 1, 3, seen) == rc::Err::Ok;
    }
    unsigned runs = 0, counts = 0;
    f.list(rc::kDir, [&](const fs::Info& i) {
        runs += !i.dir && std::strstr(i.name, ".psc") != nullptr;
        counts += !i.dir && std::strstr(i.name, ".pss") != nullptr;
        return true;
    });
    return runs == rc::kMaxRuns && counts == rc::kMaxRuns && bumped == rc::kMaxRuns;
}
// The battery recorder's runs: a run's record (250 B, inline) per file in /bt, the newest store::kKeep (3) kept, written
// through the store the way a device writes them (the oldest pruned before a new file): the directory's own pair, 2 blocks.
// Their own pair keeps the progress saves (every 10 s while a phase measures) off the root, which is the superblock pair.
static_assert(k2::battery::kRecordBytes <= fs::kInlineMax);
bool fill_bt(fs::Fs& f) {
    namespace bt = k2::battery;
    for (unsigned id = 1; id <= bt::store::kKeep + 2; ++id) {
        bt::Record r;
        r.id = std::uint16_t(id);
        r.phases = 2;
        r.mode = bt::Mode::RoundTrip;
        r.points = bt::Curve::kPoints;
        bt::store::prune(f, bt::store::kKeep - 1);
        if (!bt::store::save(f, r)) return false;
    }
    std::uint16_t ids[bt::store::kKeep + 1];
    return bt::store::list(f, ids, bt::store::kKeep + 1) == bt::store::kKeep;
}
// The charger journal of the largest plan (kMaxSteps rows over all five sections) with every small record written.
std::vector<ct::Step> max_plan() {
    const ct::Algorithm algs[] = {ct::Algorithm::Pd3Fixed, ct::Algorithm::Pps, ct::Algorithm::Qc3, ct::Algorithm::Vooc, ct::Algorithm::Ufcs};
    const ct::Group groups[] = {ct::Group::Pd, ct::Group::Pd, ct::Group::Qc3, ct::Group::Vooc, ct::Group::Ufcs};
    std::vector<ct::Step> v(ct::kMaxSteps);
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i].algorithm = algs[i % 5]; v[i].group = groups[i % 5];
        v[i].pos = std::uint8_t(1 + i % 7); v[i].mv = std::uint16_t(5000 + 100 * i); v[i].ma = 1000; v[i].pdo = 0x1000u + std::uint32_t(i);
    }
    return v;
}
bool fill_journal(fs::Fs& f) {
    cj::Journal j(f);
    auto plan = max_plan();
    const ct::Options opt{.selected = ct::kAllAlgorithms};
    const ct::Evidence ev{};
    if (j.begin(7, opt, ev, plan) != cj::Err::Ok) return false;
    for (std::size_t i = 0; i < plan.size(); ++i) { plan[i].verdict = ct::Verdict::Pass; j.note(plan, i); }
    if (j.settle(7, opt, ev, plan) != cj::Err::Ok) return false;
    return j.phase(ct::Phase::Request, plan, 3) == cj::Err::Ok && j.resumed(2) == cj::Err::Ok && j.meta(cj::RunMeta{}) == cj::Err::Ok &&
           j.attempt(3, 1) == cj::Err::Ok;
}

struct Row {
    const char* name;
    bool (*fill)(fs::Fs&);
    std::uint32_t budget;   // worst-case blocks, docs/ARCHITECTURE.md "Volume budget"
    bool pdstress = false;  // a PD Stress store: on the device only in a K2_PDSTRESS=1 build (off by default since 2026-11-12)
};
// The table of docs/ARCHITECTURE.md, in the order the stores are filled on the shared volume (small first).
const Row kRows[] = {
    {"settings (usb/cable/prefs/rd/.legacy)", fill_settings, 0},
    {"/log.txt", fill_log, 1},
    {"/lp/last.rec", fill_lp, 3},
    {"/bt/<id>.rec (3 x 250 B, own pair)", fill_bt, 2},
    {"/ps/run.rec", fill_ps, 3, true},
    {"/ps results (8 x 1376 B + 1 in flight)", fill_psr, 11, true},
    {"/twin (12 x 129 B)", fill_twin, 4},
    {"/emk (140 x 98 B, packed)", fill_emk, 14},
    {"/rc (64 cards, packed, each with its list sidecar)", fill_rc, 19},
    {"/rc PD Spec runs (4 x 2926 B + 1 in flight, 8 dense sections)", fill_rc_runs, 20},
    {"/jr (largest plan)", fill_journal, 7},
};
constexpr Row kEmkQuirks{"/emk (64 x 517 B, every quirk block full)", fill_emk_quirks, 34};
constexpr std::uint32_t kSuperblock = 2;

std::uint32_t measure(const Row& r) {
    Vol v(kLarge);
    const bool ok = r.fill(v.fs);
    const std::uint32_t n = v.used() - v.empty;
    std::printf("[budget] %-42s %3u blocks (budget %u)\n", r.name, n, r.budget);
    CHECK_EQ(ok, 1);
    if (n > r.budget) std::printf("  %s grew past its budget row: update docs/ARCHITECTURE.md \"Volume budget\"\n", r.name);
    CHECK_EQ(n <= r.budget, 1);
    return n;
}

// The root as the device has it (the settings, the stores' directories, /log.txt): the runs in /bt cost their pair and
// nothing in the root, however often they are rewritten; the same runs in the root (the layout before 2026-11-24) split the
// root pair on the first rewrites.
void test_battery_runs_and_the_real_root() {
    namespace bt = k2::battery;
    const auto real_root = [](fs::Fs& f) {
        fill_settings(f);
        for (const char* d : {"/lp", "/ps", "/twin", "/emk", "/jr"}) f.mkdir(d);
        fill_log(f);
    };
    std::uint32_t now = 0, before = 0, root_only = 0;
    {
        Vol v(kVolume);
        real_root(v.fs);
        root_only = v.used();
        for (unsigned id = 1; id <= bt::store::kKeep; ++id) {
            bt::Record r;
            r.id = std::uint16_t(id);
            r.phases = 1;
            for (int k = 0; k < 20; ++k) { r.ph[0].secs = std::uint32_t(k); CHECK_EQ(bt::store::save(v.fs, r), true); }
        }
        now = v.used() - root_only;
    }
    {
        Vol v(kVolume);
        real_root(v.fs);
        for (unsigned id = 1; id <= bt::store::kKeep; ++id)
            for (int k = 0; k < 20; ++k) put_file(v.fs, bt::store::old_path_of(std::uint16_t(id)).data(), bt::kRecordBytes, std::uint8_t(k));
        before = v.used() - root_only;
    }
    std::printf("[budget] battery runs beside the real root (%u blocks): in /bt %u blocks, in the root (before) %u blocks\n", root_only,
                now, before);
    CHECK_EQ(now, 2u);
    CHECK_EQ(before, 4u);   // the old layout (write_file rewrites) split the root pair: more blocks, on the superblock pair
}

void test_each_store_within_its_budget() {
    std::uint32_t sum = 0, budget = 0;
    for (const Row& r : kRows) { sum += measure(r); budget += r.budget; }
    measure(kEmkQuirks);
    std::printf("[budget] littlefs worst case: superblock %u + stores %u (budget %u) = %u of %u blocks\n", kSuperblock, sum, budget,
                kSuperblock + sum, kVolume);
    CHECK_EQ(kSuperblock + budget <= kVolume, 1);   // the table's sum fits the volume of the ring layout
}

// Every store at its cap on one volume of `blocks`, in the device's order; returns the first that did not fit (nullptr: all
// fit) and the free blocks left. `pdstress`: the PD Stress stores too (a K2_PDSTRESS=1 build).
const Row* all_stores_on(std::uint32_t blocks, std::uint32_t& free, bool pdstress = false) {
    Vol v(blocks);
    const Row* out = nullptr;
    for (const Row& r : kRows) {
        if (r.pdstress && !pdstress) continue;
        if (!r.fill(v.fs)) { out = &r; break; }
    }
    free = v.free();
    std::printf("[budget] all stores%s at their cap on %u blocks: %s%s; %u free\n", pdstress ? " (PD Stress too)" : "", blocks,
                out ? "ran out at " : "all fit", out ? out->name : "", free);
    return out;
}

// The volume of the ring layout holds every littlefs store at its cap (typical e-marker files), the journal of the largest
// plan last, with 8 blocks to spare. The default build has no PD Stress; a K2_PDSTRESS=1 (lab) build fits too. With the
// cables and cards packed and the transition captures in the debug ring, the 66-block base volume (a unit whose run is
// not proven free) holds them all as well, with less to spare.
void test_all_stores_on_one_volume() {
    std::uint32_t free = 0;
    // Recorded with docs/ARCHITECTURE.md ("Measured by the test"), 2026-12-11, PD Spec sections at the 1200 B card section with the
    // probe lists: 21 free, 9 with PD Stress. A store change that moves them updates both.
    CHECK_EQ(all_stores_on(kVolume, free) == nullptr, 1);
    CHECK_EQ(free >= 8, 1);
    CHECK_EQ(free, 21u);
    CHECK_EQ(all_stores_on(kVolume, free, true) == nullptr, 1);
    CHECK_EQ(free, 9u);
    CHECK_EQ(all_stores_on(kBase, free) == nullptr, 1);
}

// ---- the rings --------------------------------------------------------------------------------------------------------
rc::Card card(std::uint32_t fp, unsigned variant) {
    rc::Card c;
    c.id.fp = fp; c.fw = 0xABCD; c.uptime_s = fp;
    for (unsigned g = 0; g < 6; ++g) c.group[g] = {rc::GV::Pass, std::uint16_t(9000 + 1000 * ((g + variant) % 4)), 0, 0};
    rc::set_name(c, "Budget charger");
    // the worst-case list sidecar (every PDO slot used) beside each card: its own key in the same packed files
    static rc::ListTag tag = [] {
        rc::ListTag t;
        t.n = std::uint8_t(pd::kMaxPdos); t.w = 240;
        for (unsigned i = 0; i < pd::kMaxPdos; ++i) t.pdo[i] = 0x01000000u | (i * 0x3333u);
        return t;
    }();
    c.id.sid = fp | 0x10000u; c.id.list = &tag;
    return c;
}

// The card store (/rc, k2/chargertest/report_card_store.hpp): kMaxCards cards, then 400 re-tests of random cards with new
// results (the steady state of a used device). Every card stays listed, the files take about one block per four cards,
// and no write holds the main loop past 350 ms (cost model of tests/ramdisk.hpp): a save is the card file, its list tag is a write of its own from the idle poll.
std::array<std::uint8_t, rc::kWork> g_card_work;
std::span<std::uint8_t> card_work() { return g_card_work; }
void test_card_store_budget() {
    k2test::RamDisk disk{kVolume};
    fs::Fs f(disk, kVolume);
    bool fm = false;
    f.mount_or_format(fm);
    rc::Store s(f, card_work);
    std::mt19937 rng(11);
    std::vector<std::uint32_t> fps;
    for (unsigned i = 0; i < rc::kMaxCards; ++i) fps.push_back(rng() | 1u);
    unsigned refused = 0;
    double worst = 0, worst_tag = 0;
    const auto put = [&](rc::Card& c) {
        disk.reset_counters();
        if (s.put(c) != rc::Err::Ok) ++refused;
        worst = std::max(worst, disk.cost_ms());
        disk.reset_counters();   // the idle poll: the tag's sidecar and the group cap
        if (s.flush_tag() != rc::Err::Ok) ++refused;
        worst_tag = std::max(worst_tag, disk.cost_ms());
    };
    for (unsigned i = 0; i < rc::kMaxCards; ++i) { rc::Card c = card(fps[i], 0); put(c); }
    for (unsigned k = 1; k <= 400; ++k) { rc::Card c = card(fps[rng() % fps.size()], k); put(c); }
    CHECK_EQ(refused, 0u);
    CHECK_EQ(s.count(), std::size_t(rc::kMaxCards));
    const std::uint32_t blocks = s.db().blocks();
    std::printf("[budget] card store: %u cards in %u blocks, worst save %.0f ms, worst tag write %.0f ms\n", unsigned(s.count()), unsigned(blocks), worst, worst_tag);
    CHECK_EQ(blocks <= (rc::kMaxCards * (rc::kRecBytes + packstore::kOverhead) + packstore::kFileMax - 1) / packstore::kFileMax + 4, 1);
    CHECK_EQ(worst < 350.0, 1);   // one file write, a little over the old 300 ms: every card now carries its worst-case list sidecar in the same files
    CHECK_EQ(worst_tag < 300.0, 1);
}

// The Black Box ring: captures of a typical size (two to a sector) fill more than the 32 a boot lists; incompressible ones
// (one to a sector, the worst case) keep 19 with the spare sector blank.
void test_bb_ring_budget() {
    const auto run = [](std::size_t raw_bytes, bool random) {
        k2test::RamFlash disk;
        ringlog::Ring ring(disk, flash::kBbRingBase, flash::kBbRingSectors, bbstore::kRingKind);
        ring.scan();
        bbstore::Ring r(ring);
        r.mount();
        std::vector<std::uint8_t> raw(raw_bytes), scratch(lz::bound(raw_bytes));
        std::uint32_t x = 99;
        for (unsigned i = 0; i < 200; ++i) {
            for (std::size_t k = 0; k < raw.size(); ++k) {
                x = x * 1664525u + 1013904223u;
                raw[k] = random ? std::uint8_t(x >> 24) : std::uint8_t((k % 41 < 30 ? k * 3 : i + k / 41) + i);
            }
            while (r.maintain(true) >= 0) {}
            CHECK_EQ(int(r.append({1, 0, i}, raw, scratch)), int(bbstore::Err::Ok));
        }
        while (r.maintain(true) >= 0) {}
        unsigned held = 0;
        ring.each([&](const ringlog::Record&) { ++held; return true; });
        std::printf("[budget] Black Box ring, %s %zu B captures: %u held, %d listed\n", random ? "incompressible" : "typical",
                    raw_bytes, held, r.stats().entries);
        return held;
    };
    CHECK_EQ(run(1500, false) > bbstore::kMaxEntries, 1);
    CHECK_EQ(run(1980, true), flash::kBbRingSectors - bbstore::kSpare);
}

}  // namespace

int main() {
    test_each_store_within_its_budget();
    test_battery_runs_and_the_real_root();
    test_all_stores_on_one_volume();
    test_card_store_budget();
    test_bb_ring_budget();
    return test_report("test_volume_budget");
}
