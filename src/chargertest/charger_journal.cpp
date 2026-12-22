// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Charger-test journal on the littlefs volume, see k2/chargertest/charger_journal_hw.hpp.
#include "k2/core/log.hpp"
#include "k2/core/pc_prof.hpp"
#include "k2/chargertest/charger_journal_hw.hpp"

#include "k2/drivers/dpdm.hpp"
#include "k2/drivers/flash.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/core/strpack.hpp"

namespace k2::charger_journal::hw {
namespace {
// The stage (k2/chargertest/journal_stage.hpp): a run's writes go to the stage ring, the volume gets them at idle.
Staging g_st(fs::stage_ring(), fs::instance());
Journal g_j(fs::instance(), &g_st);
// The stage's log: a drain's start (its ms), the erases since the drain, the one in-run drain or overflow line per run.
struct StageLog {
    std::uint32_t t0, last_ms;
    std::uint16_t erased;
    bool draining, full_logged;
    bool live;   // a run is on the stage and not over (armed, or adopted at boot for a resume): the idle drain waits for its finish
} g_sl;
constexpr std::uint32_t kStageGapMs = 200;   // one drain write or erase per gap at idle (the pre-erase's pace)
void stage_watch();
bool g_broken_logged;   // the first refused write after a failure is named; the rest of the run's refusals are not (a run logged 98)

// The totals of one burst of writes (an arm, or the sections a plan change or a verdict made dirty), for the one line that closes it.
// busy and worst are on the core cycle counter (erases included); the split sums each pump's own share: flash = store
// erases and programs, read = copies out of the volume, crc = littlefs's CRC; the rest of busy is CPU (littlefs, the journal).
struct JobLog {
    bool active, arm;
    std::uint32_t t0, pumps, busy_cyc, worst_cyc;
    std::uint32_t flash_us, read_cyc, read_bytes, crc_cyc, crc_bytes;
} g_job;

// A write that held the main loop longer than this is named (the PD engine is starved for the whole call: a source resets the
// link after ~100 ms of silence, the sink must answer within ~25 ms). One section file is 35 to 250 ms; over that is news.
constexpr std::uint32_t kSlowMs = 150;

std::uint32_t used() { return static_cast<std::uint32_t>(fs::instance().used_blocks()); }
std::uint32_t total() { return static_cast<std::uint32_t>(fs::instance().block_count()); }

// A failed write names the filesystem error and how full the volume is (2026-11-08: "err=2" alone could not say why), and how
// long the call held the main loop. Err::Broken is the latch answering after a failure: said once per failure.
void report(const char* what, Err e, std::uint32_t ms = 0) {
    if (e == Err::Ok) return;
    if (e == Err::Broken) {
        if (!g_broken_logged) K2LOG("[CJRN] %s refused: journal broken since an earlier failure\n", what);
        g_broken_logged = true;
        return;
    }
    g_broken_logged = false;
    K2LOG("[CJRN] %s failed err=%d fs=%s used=%u/%u ms=%u\n", what, static_cast<int>(e), fs::err_name(g_j.last_fs()),
          static_cast<unsigned>(used()), static_cast<unsigned>(total()), static_cast<unsigned>(ms));
}

void slow(const char* what, std::uint32_t ms) {
    if (ms > kSlowMs) K2LOG("[CJRN] slow %s ms=%u used=%u/%u\n", what, static_cast<unsigned>(ms), static_cast<unsigned>(used()),
                            static_cast<unsigned>(total()));
}

// The end of one timed journal write (started at t0): any call over kSlowMs is named, a failure is reported with its time.
// One out-of-line tail for every write (a template per write repeated it).
[[gnu::noinline]] void timed(const char* what, std::uint32_t t0, Err r) {
    stage_watch();
    const std::uint32_t ms = systick::millis() - t0;
    slow(what, ms);
    report(what, r, ms);
}
}  // namespace

namespace {
// The stage leaves the run's ring (a drain inside it, or no room at all): said once per run.
void stage_watch() {
    if (g_sl.full_logged || g_st.mode() != Staging::Mode::Spent || g_st.run() == 0) return;
    if (!g_st.overflowed() && g_st.drained_files() == 0) return;
    g_sl.full_logged = true;
    if (g_st.overflowed()) K2LOG("[STAGE] full: no room, drained %u files at once (%s); the run writes to /jr\n", unsigned(g_st.drained_files()),
                                 fs::err_name(g_st.last_err()));
    else K2LOG("[STAGE] full: drained %u files in the run; the run writes to /jr\n", unsigned(g_st.drained_files()));
}

// One drain write, mark or erase; logs the drain's end and the last erase.
Staging::Step stage_step() {
    if (g_st.staging() && !g_sl.draining) { g_sl.draining = true; g_sl.t0 = systick::millis(); }
    const Staging::Step s = g_st.step(true);
    switch (s) {
    case Staging::Step::Marked:
        K2LOG("[STAGE] drained files=%u ms=%u\n", unsigned(g_st.drained_files()), unsigned(systick::millis() - g_sl.t0));
        g_sl.draining = false; g_sl.full_logged = true;   // the run is over: no "full" line for this drain
        break;
    case Staging::Step::Failed:
        K2LOG("[STAGE] drain failed after %u files: %s; the staged rest is dropped, /jr keeps what it got\n",
              unsigned(g_st.drained_files()), fs::err_name(g_st.last_err()));
        g_sl.draining = false; g_sl.full_logged = true;
        break;
    case Staging::Step::Erased:
        ++g_sl.erased;
        if (g_st.clean()) { K2LOG("[STAGE] erased %u\n", unsigned(g_sl.erased)); g_sl.erased = 0; }
        break;
    default:
        break;
    }
    return s;
}
}  // namespace

void mount() {
    K2LOG("[CJRN] journal in /jr on littlefs\n");
    if (!fs::rings_ready()) { K2LOG("[STAGE] off: the rings are not up, runs write to /jr\n"); return; }
    const Staging::Open o = g_st.open();
    if (o.foreign) K2LOG("[STAGE] %u sectors hold other data (debug-ring captures of an older layout): erased at idle, those captures are gone\n",
                         o.foreign);
    if (o.records) K2LOG("[STAGE] staged run %u: %u records, %u B, %u files, merged over /jr\n", unsigned(o.run), o.records,
                         unsigned(o.bytes), o.files);
}

bool stage_clean() { return g_st.mode() == Staging::Mode::Off || g_st.clean(); }

bool stage_poll(std::uint32_t now) {
    if (g_sl.live || stage_clean() || now - g_sl.last_ms < kStageGapMs) return false;
    g_sl.last_ms = now;
    const Staging::Step s = stage_step();
    return s != Staging::Step::Idle && s != Staging::Step::Busy;
}

Prep prep_step() {
    if (stage_clean()) return Prep::Done;
    const Staging::Step s = stage_step();
    return s == Staging::Step::Failed ? Prep::Failed : stage_clean() ? Prep::Done : Prep::Busy;
}

bool load(Replay& into) {
    g_j.replay(into);
    if (!into.found) {
        // A header that is there but does not give a run back is named and dropped: it would be found, and refused, on every boot.
        if (into.problem == Problem::OldFormat) {
            K2LOG("[CJRN] old journal layout dropped (format changed)\n");
            g_j.discard_old();
        } else if (into.problem == Problem::BadHeader) {
            K2LOG("[CJRN] journal header unreadable, dropped\n");
            g_j.discard_old();
        } else if (into.problem == Problem::BadSection) {
            // Not resumable, on purpose: a section that does not match the header names rows the run no longer has, and a
            // resume that guessed at them could request a level nobody planned. The run is dropped, the others are not trusted.
            K2LOG("[CJRN] run not resumable: section %s does not match its header, journal dropped\n", section_name(into.bad));
            g_j.discard_old();
        }
        return false;
    }
    // A run that is on flash but closed (it ended, or every row is final) is never resumed: say so, so a "why did it not resume"
    // question has an answer in the log.
    if (!into.unfinished) { K2LOG("[CJRN] run %u is closed, not resumed\n", unsigned(into.run_id)); return false; }
    g_j.adopt(into);   // later changes are written as changes to the section files read here
    g_sl.full_logged = false;
    if (g_st.mode() != Staging::Mode::Off && !g_st.resume(into.run_id)) K2LOG("[STAGE] run %u resumes on /jr (the stage is not clear)\n", unsigned(into.run_id));
    g_sl.live = true;   // the run waits for its resume (or its close): its staged files stay on the stage until then
    return true;
}

void arm_start(std::uint32_t run_id) {
    g_job = {true, true, systick::millis(), 0, 0, 0, 0, 0, 0, 0, 0};
    g_broken_logged = false;
    g_sl.full_logged = false;
    g_sl.live = true;
    if (g_st.mode() != Staging::Mode::Off && !g_st.begin(run_id)) K2LOG("[STAGE] run %u not staged (the stage is not clear): it writes to /jr\n", unsigned(run_id));
    g_j.start_arm();
}
bool working() { return g_j.working(); }
bool pending() { return g_j.pending(); }
bool plan_pending() { return g_j.plan_pending(); }
void cancel() {
    if (g_j.working()) K2LOG("[CJRN] begin cancelled after %u pumps\n", static_cast<unsigned>(g_job.pumps));
    g_j.cancel();
    g_job.active = false;
    g_sl.live = false;
}
void note(std::span<const charger_test::Step> steps, std::size_t index) { g_j.note(steps, index); }
void note_plan(std::span<const charger_test::Step> steps) { g_j.note_plan(steps); }

void pump(std::uint32_t run_id, const charger_test::Options& o, const charger_test::Evidence& e,
          std::span<const charger_test::Step> steps) {
    if (!g_j.pending()) return;
    const std::uint32_t t0 = systick::millis();
    if (!g_job.active) g_job = {true, false, t0, 0, 0, 0, 0, 0, 0, 0, 0};
    const char* what = g_job.arm ? K2_P("begin") : K2_P("replan");
    const fs::IoCount io0 = fs::io_count();
    const std::uint32_t f0 = flash::busy_us(), c0 = dpdm::cycles();
    pcprof::open(pcprof::Kind::Journal);
    const Err r = g_j.pump(run_id, o, e, steps);
    pcprof::close();
    stage_watch();
    const std::uint32_t cyc = dpdm::cycles() - c0;
    const fs::IoCount io1 = fs::io_count();
    g_job.flash_us += flash::busy_us() - f0;
    g_job.read_cyc += io1.read_cyc - io0.read_cyc; g_job.read_bytes += io1.read_bytes - io0.read_bytes;
    g_job.crc_cyc += io1.crc_cyc - io0.crc_cyc; g_job.crc_bytes += io1.crc_bytes - io0.crc_bytes;
    const std::uint32_t t1 = systick::millis();
    constexpr std::uint32_t per_ms = systick::kReload;   // dpdm::cycles() are nominal
    const std::uint32_t ms = cyc / per_ms;
    ++g_job.pumps; g_job.busy_cyc += cyc;
    if (cyc > g_job.worst_cyc) g_job.worst_cyc = cyc;
    slow(g_job.arm ? K2_P("begin pump") : K2_P("section pump"), ms);
    if (r != Err::Ok) { g_job.active = false; report(what, r, ms); return; }
    if (!g_j.pending()) {
        const std::uint32_t busy_ms = g_job.busy_cyc / per_ms, read_ms = g_job.read_cyc / per_ms, crc_ms = g_job.crc_cyc / per_ms;
        const std::uint32_t flash_ms = g_job.flash_us / 1000u, known = flash_ms + read_ms + crc_ms;
        K2LOG("[CJRN] %s ok rows=%u pumps=%u busy=%ums worst=%ums elapsed=%ums used=%u/%u\n", what, static_cast<unsigned>(steps.size()),
              static_cast<unsigned>(g_job.pumps), static_cast<unsigned>(busy_ms), static_cast<unsigned>(g_job.worst_cyc / per_ms),
              static_cast<unsigned>(t1 - g_job.t0), static_cast<unsigned>(used()), static_cast<unsigned>(total()));
        K2LOG("[CJRN] %s split: flash=%ums read=%ums/%uB crc=%ums/%uB other=%ums\n", what, static_cast<unsigned>(flash_ms),
              static_cast<unsigned>(read_ms), static_cast<unsigned>(g_job.read_bytes), static_cast<unsigned>(crc_ms),
              static_cast<unsigned>(g_job.crc_bytes), static_cast<unsigned>(busy_ms > known ? busy_ms - known : 0));
        g_job.active = false;
    }
}

// Each write: the clock first, then the write, then the timed tail.
void phase(Phase p, std::span<const charger_test::Step> steps, std::size_t index) {
    const std::uint32_t t0 = systick::millis();
    timed(K2_P("phase"), t0, g_j.phase(p, steps, index));
}
void resumed(std::uint8_t count) { const std::uint32_t t0 = systick::millis(); timed(K2_P("resumed"), t0, g_j.resumed(count)); }
void meta(const RunMeta& m) { const std::uint32_t t0 = systick::millis(); timed("meta", t0, g_j.meta(m)); }
void attempt(std::size_t index, std::uint8_t count) { const std::uint32_t t0 = systick::millis(); timed(K2_P("attempt"), t0, g_j.attempt(index, count)); }
void finish(std::uint8_t state, std::uint8_t reason) {
    const std::uint32_t t0 = systick::millis();
    timed(K2_P("finish"), t0, g_j.finish(state, reason));
    g_sl.live = false;
    if (g_st.run() != 0 && (g_st.staging() || g_sl.full_logged))
        K2LOG("[STAGE] run=%u records=%u bytes=%u/%u\n", unsigned(g_st.run()), g_st.records(), unsigned(g_st.bytes()), unsigned(g_st.capacity()));
}

}  // namespace k2::charger_journal::hw
