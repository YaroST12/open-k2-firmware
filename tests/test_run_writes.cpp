// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Flash writes during a charger test. A littlefs volume on a counting RAM disk carries the run journal. A Baseus-FH22-shaped
// run is played row by row (verdicts into the journal, the phase marker before each PD row, the wire events a row makes) and
// every erase and program of the journal is attributed to what wrote it. The Black Box writes no flash at all (its captures
// are RAM only, k2/pd/pdtrace.hpp), so the journal is the run's only writer here.
#include <cstdio>
#include <memory>
#include <vector>

#include "k2/chargertest/charger_journal.hpp"
#include "k2/drivers/flash.hpp"
#include "k2/pd/pdtrace.hpp"
#include "ramdisk.hpp"
#include "ramflash.hpp"
#include "k2/chargertest/journal_stage.hpp"
#include "test_util.h"
#include "ui_stubs.h"

using namespace k2;
namespace cj = k2::charger_journal;
namespace ct = k2::charger_test;
using A = ct::Algorithm;
using G = ct::Group;

namespace {

ct::Step row(G g, A a, unsigned pos, unsigned mv, unsigned ma = 1000, bool hunt = false) {
    ct::Step s; s.group = g; s.algorithm = a; s.pos = std::uint8_t(pos); s.mv = std::uint16_t(mv); s.ma = std::uint16_t(ma);
    s.hunt = hunt; s.pdo = 0x1000u * pos + mv;
    return s;
}
// The row mix of a full PD charger run (the shape of the FH22 plan: legacy units first, then PD fixed / PPS / AVS, QC, UFCS).
std::vector<ct::Step> plan() {
    std::vector<ct::Step> v;
    for (unsigned i = 0; i < 3; ++i) v.push_back(row(G::Fcp, A::Fcp, 0, 5000 + 4000 * i, 0));
    for (unsigned i = 0; i < 2; ++i) v.push_back(row(G::Afc, A::Afc, 0, 9000 + 3000 * i, 0));
    v.push_back(row(G::Vooc, A::Vooc, 0, 5000));
    for (unsigned i = 0; i < 2; ++i) v.push_back(row(G::SuperVooc, A::SuperVooc, 0, 5000 + 5000 * i));
    const unsigned fixed[] = {5000, 9000, 12000, 15000, 20000};
    for (unsigned i = 0; i < 5; ++i) v.push_back(row(G::Pd, A::Pd3Fixed, i + 1, fixed[i]));
    v.push_back(row(G::Pd, A::Pd3Fixed, 5, 20000, 6000, true));
    for (unsigned i = 0; i < 5; ++i) v.push_back(row(G::Pd, A::SprAvs, 7, 9000 + 3000 * i));
    const unsigned lv[] = {11000, 21000, 11000, 8000};
    for (unsigned i = 0; i < 4; ++i) v.push_back(row(G::Pd, A::Pps, 6, lv[i]));
    v.push_back(row(G::Pd, A::Pps, 6, 11000, 6000, true));
    v.push_back(row(G::Pd, A::Pps, 6, 20000, 6000, true));
    for (unsigned i = 0; i < 3; ++i) v.push_back(row(G::Qc2, A::Qc2, 0, 5000 + 3500 * i, 0));
    for (unsigned i = 0; i < 5; ++i) v.push_back(row(G::Qc3, A::Qc3, 0, 5000 + 700 * i, 0));
    for (unsigned i = 0; i < 6; ++i) v.push_back(row(G::Ufcs, A::Ufcs, 0, 5000 + 1000 * i, 0));
    return v;
}
ct::Evidence evidence() {
    ct::Evidence e; e.selected = 0x1234; e.session = 77; e.monitor_mv = 36000; e.cable_mv = 50000; e.cable_ma = 5000;
    e.raw_header = 0x7181; e.wire_rev = 2; e.flags = 0x23; e.num_pdos = 7;
    return e;
}
const ct::Options kOpt{.selected = ct::kAllAlgorithms};
constexpr std::uint32_t kRun = 9;

struct Counts {
    // read_bytes / read_calls: read callbacks; mapped: bytes copied or CRC'd straight from the map; bd_reads: lfs_bd_read calls;
    // fetches: metadata block fetches (lfs_dir_fetchmatch)
    // fc_hits: fetches the fetch cache let skip their verified commits' CRC
    std::uint64_t erases = 0, progs = 0, halfwords = 0, read_bytes = 0, crc_bytes = 0, read_calls = 0, mapped = 0, bd_reads = 0, fetches = 0, fc_hits = 0;
    double ms = 0;
    void add(const Counts& o) {
        erases += o.erases; progs += o.progs; halfwords += o.halfwords; read_bytes += o.read_bytes; crc_bytes += o.crc_bytes; read_calls += o.read_calls; ms += o.ms;
        mapped += o.mapped; bd_reads += o.bd_reads; fetches += o.fetches; fc_hits += o.fc_hits;
    }
};

struct Sim {
    k2test::RamDisk disk{111};
    fs::Fs fs{disk, 111};
    std::unique_ptr<cj::Journal> j;
    std::vector<ct::Step> steps = plan();
    Counts journal_run;
    Counts j_arm, j_phase, j_rows, j_finish;   // journal_run split by what wrote it

    Sim() {
        bool fm = false;
        fs.mount_or_format(fm);
        j = std::make_unique<cj::Journal>(fs);
        pdtrace::init();
        pdtrace::clear_captures();
        g_stub.ms = 1000000;
    }
    // What f() made on the journal's volume.
    // With `classify`: each erase sorted by what its block held before the call (in the tree: a metadata pair's other block;
    // free: a block the allocator took).
    bool classify = false;
    std::uint64_t erased_used = 0, erased_free = 0;
    template <class F> Counts spend(F&& f) {
        disk.reset_counters();
        const std::uint32_t crc0 = k2_lfs_crc_bytes;
        const fs::Fs::LfsCount l0 = fs.lfs_count();
        std::vector<std::uint8_t> used(disk.blocks(), 0);
        std::vector<std::uint32_t> log;
        if (classify) {
            lfs_fs_traverse(&fs.raw(), [](void* c, lfs_block_t b) -> int { (*static_cast<std::vector<std::uint8_t>*>(c))[b] = 1; return 0; }, &used);
            disk.erase_log = &log;
        }
        f();
        disk.erase_log = nullptr;
        for (std::uint32_t b : log) (used[b] ? erased_used : erased_free)++;
        const fs::Fs::LfsCount l1 = fs.lfs_count();
        return {disk.erases, disk.progs, disk.halfwords, disk.read_bytes, k2_lfs_crc_bytes - crc0, disk.read_calls, l1.map_bytes - l0.map_bytes,
                l1.bd_reads - l0.bd_reads, l1.fetches - l0.fetches, l1.fc_hits - l0.fc_hits, disk.cost_ms()};
    }
    void tick(unsigned ms = 50) { g_stub.ms += ms; pdtrace::vbus_sample(5000, 0); }
    void traffic() { pdtrace::rx(0xE0, 0x0001, std::vector<std::uint8_t>(4, 0)); }
    // The UI's tick: one journal write when the link has been quiet.
    void service(bool journal_too) {
        if (journal_too && j->pending() && pdtrace::since_activity_ms() >= charger_journal::kWriteQuietMs) {   // the UI's gate (no contract here)
            const Counts c = spend([&] { j->pump(kRun, kOpt, evidence(), steps); });
            journal_run.add(c);
            j_rows.add(c);
        }
    }
    // What one row makes on the wire: a PD row a contract, a failing row a hard reset, a hunt row a refusal, a detach before
    // each legacy unit (each one a RAM capture).
    void row_events(std::size_t i) {
        const ct::Step& s = steps[i];
        if (s.group == G::Pd) {
            pdtrace::sink(0, 0, true, false, std::uint8_t(1 + i % 7));
            traffic();
        }
        if (i % 4 == 3) { pdtrace::reset(pdtrace::ResetKind::HardRx); traffic(); }
        if (s.hunt) { pdtrace::refusal(1, 2); traffic(); }
        if (i == 0 || steps[i - 1].group != s.group) { pdtrace::cc(pdtrace::CcEvent::Detach, 1, 0); traffic(); }
    }
    void play() {
        const Counts a = spend([&] { CHECK_EQ(int(j->begin(kRun, kOpt, evidence(), steps)), int(cj::Err::Ok)); });
        journal_run.add(a);
        j_arm = a;
        for (std::size_t i = 0; i < steps.size(); ++i) {
            if (steps[i].group == G::Pd) {
                const Counts c = spend([&] { CHECK_EQ(int(j->phase(ct::Phase::Request, steps, i)), int(cj::Err::Ok)); });
                journal_run.add(c);
                j_phase.add(c);
            }
            row_events(i);
            for (int t = 0; t < 16; ++t) { tick(); traffic(); service(false); }   // the row: link busy for 800 ms
            steps[i].verdict = i % 4 == 3 ? ct::Verdict::Fail : ct::Verdict::Pass;
            steps[i].measured_mv = std::uint16_t(steps[i].mv - 40);
            j->note(steps, i);
            for (int t = 0; t < 30; ++t) { tick(); service(true); }               // the gap behind it: quiet link
        }
        const Counts f = spend([&] { j->finish(2, 0); });
        journal_run.add(f);
        j_finish = f;
    }
};

// The same run staged (k2/chargertest/journal_stage.hpp): the journal's writes go to the stage ring, the volume gets them at idle.
struct StagedSim {
    k2test::RamFlash flash;
    fs::Fs fs{flash, flash::kFsBlocks};
    ringlog::RingN<flash::kStageSectors> ring{flash, flash::kStageBase, flash::kStageKind};
    std::unique_ptr<cj::Staging> st;
    std::unique_ptr<cj::Journal> j;
    std::vector<ct::Step> steps = plan();
    std::uint64_t run_erases = 0, run_progs = 0, run_hw = 0, vol_progs = 0, drain_erases = 0, drain_progs = 0;
    unsigned drain_steps = 0, pumps = 0;
    StagedSim() {
        bool fm = false;
        fs.mount_or_format(fm);
        ring.scan();
        st = std::make_unique<cj::Staging>(ring, fs);
        st->open();
        j = std::make_unique<cj::Journal>(fs, st.get());
        pdtrace::init();
        pdtrace::clear_captures();
        g_stub.ms = 1000000;
    }
    void tick(unsigned ms = 50) { g_stub.ms += ms; pdtrace::vbus_sample(5000, 0); }
    void traffic() { pdtrace::rx(0xE0, 0x0001, std::vector<std::uint8_t>(4, 0)); }
    void play() {
        CHECK_EQ(st->begin(kRun), true);
        const std::uint64_t e0 = flash.erases, p0 = flash.progs, h0 = flash.halfwords;
        const std::uint32_t v0 = fs.prog_bytes();
        CHECK_EQ(int(j->begin(kRun, kOpt, evidence(), steps)), int(cj::Err::Ok));
        for (std::size_t i = 0; i < steps.size(); ++i) {
            if (steps[i].group == G::Pd) CHECK_EQ(int(j->phase(ct::Phase::Request, steps, i)), int(cj::Err::Ok));
            for (int t = 0; t < 16; ++t) { tick(); traffic(); }
            steps[i].verdict = i % 4 == 3 ? ct::Verdict::Fail : ct::Verdict::Pass;
            steps[i].measured_mv = std::uint16_t(steps[i].mv - 40);
            j->note(steps, i);
            for (int t = 0; t < 30; ++t) {
                tick();
                if (j->pending() && pdtrace::since_activity_ms() >= charger_journal::kWriteQuietMs) { j->pump(kRun, kOpt, evidence(), steps); ++pumps; }
            }
        }
        j->finish(2, 0);
        run_erases = flash.erases - e0; run_progs = flash.progs - p0; run_hw = flash.halfwords - h0; vol_progs = fs.prog_bytes() - v0;
        const std::uint64_t e1 = flash.erases, p1 = flash.progs;
        while (drain_steps < 400 && st->step(true) != cj::Staging::Step::Idle) ++drain_steps;
        drain_erases = flash.erases - e1; drain_progs = flash.progs - p1;
    }
};

}  // namespace

int main() {
    {
        StagedSim g;
        g.play();
        std::printf("staged:   rows=%zu run erases=%llu progs=%llu hw=%llu volume bytes=%llu; stage records=%u bytes=%u/%u; "
                    "drain steps=%u erases=%llu progs=%llu\n", g.steps.size(), (unsigned long long)g.run_erases,
                    (unsigned long long)g.run_progs, (unsigned long long)g.run_hw, (unsigned long long)g.vol_progs, g.st->records(),
                    unsigned(g.st->bytes()), unsigned(g.st->capacity()), g.drain_steps, (unsigned long long)g.drain_erases,
                    (unsigned long long)g.drain_progs);
        CHECK_EQ(g.run_erases, 0u);          // no erase inside the run
        CHECK_EQ(g.vol_progs, 0u);           // nor a littlefs commit
        CHECK_EQ(g.st->overflowed(), false);
        CHECK_EQ(g.st->clean(), true);       // drained and erased at idle
        auto r = std::make_unique<cj::Replay>();
        g.j->replay(*r);
        CHECK_EQ(r->found && r->count == g.steps.size() && !r->unfinished, true);
    }
    Sim s;
    s.play();
    // The same run after the idle pre-erase (fs::pre_erase_poll's target of 32 blocks) reached its target before START.
    Sim p;
    p.classify = true;
    while (p.fs.pre_erase_step(32) == fs::Err::Again) {}
    p.play();
    std::printf("pre-erased 32: journal erases=%llu (skipped %u, marks left %u; of the erases %llu in the tree, %llu free) cost=%.0f ms\n",
                (unsigned long long)p.journal_run.erases, unsigned(p.fs.erases_skipped()), unsigned(p.fs.blank_marked()),
                (unsigned long long)p.erased_used, (unsigned long long)p.erased_free, p.journal_run.ms);
    const std::size_t rows = s.steps.size();
    std::printf("rows=%zu  journal: erases=%llu progs=%llu hw=%llu cost=%.0f ms\n", rows, (unsigned long long)s.journal_run.erases,
                (unsigned long long)s.journal_run.progs, (unsigned long long)s.journal_run.halfwords, s.journal_run.ms);
    const auto line = [](const char* n, const Counts& c) {
        std::printf("  journal %-8s erases=%llu progs=%llu hw=%llu read=%llu B in %llu calls mapped=%llu B bd_read=%llu fetches=%llu (cache %llu) crc=%llu B cost=%.0f ms\n",
                    n, (unsigned long long)c.erases, (unsigned long long)c.progs, (unsigned long long)c.halfwords, (unsigned long long)c.read_bytes,
                    (unsigned long long)c.read_calls, (unsigned long long)c.mapped, (unsigned long long)c.bd_reads, (unsigned long long)c.fetches,
                    (unsigned long long)c.fc_hits, (unsigned long long)c.crc_bytes, c.ms);
    };
    line("arm", s.j_arm); line("phase", s.j_phase); line("rows", s.j_rows); line("finish", s.j_finish);
    CHECK_EQ(s.journal_run.progs > 0, true);   // the journal reached the flash
    CHECK_EQ(s.j->pending(), false);           // and nothing is left for after the run
    CHECK_EQ(p.j->pending(), false);
    CHECK_EQ(p.journal_run.erases + p.fs.erases_skipped(), s.journal_run.erases);   // the same erases asked, most answered by marks
    return test_report("test_run_writes");
}
