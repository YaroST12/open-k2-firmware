// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Main-loop stage meter: which poll a main-loop stall happened in, and when. src/core/main_loop.cpp marks the start of each
// stage it runs (mark(next) also ends the stage before it; Idle covers the wfi between passes); the meter keeps the longest
// stage since reset() with its start (ms since the reset) and how far the millisecond clock moved meanwhile. Time comes from
// the caller as the core cycle counter (k2::dpdm::cycles(), runs with interrupts masked) and systick::millis() (does not:
// SysTick waits), so a stage whose real time is far longer than its millisecond advance ran with interrupts masked (a flash
// erase or write). Interrupt handlers count in the stage they interrupted. Instrumentation only: it changes no behaviour.
// The guarded SuperVOOC trigger (k2/fastcharge/svooc_trig.hpp) resets it at each wake and reports the worst stage.
// Two more windows, each with its own reset, idle left out: the shell's (`debug stages`: the longest stage and, per stage, the
// passes over kLongUs) and a run's (PD Spec: the longest stage of the run, for its stall caution); stalls() counts the stages over
// kStallUs since boot. The cycle counter is the nominal one (systick::cycles()): 240 a microsecond at every core clock.
// A K2_STAGESUM=1 build (EXTRA_CFLAGS=-DK2_STAGESUM=1, measuring only) also sums each stage and logs the sums with `debug loop`.
#pragma once
#include <array>
#include <cstdint>
#include "k2/core/strpack.hpp"
#ifndef K2_STAGESUM
#define K2_STAGESUM 0
#endif
#if K2_STAGESUM
#include "k2/core/log.hpp"
#endif

namespace k2::stage {

// Msc is retired (the mass-storage drive went in 1.4): the id keeps its slot, the host tables are positional.
enum class Id : std::uint8_t {
    None, Idle, Usb, Shell, Msc, Remote, Capture, Fctrig, Transcap, Service, Buttons, Fusb302, Power, PowerSource, Dpsniff,
    Pdtrace, DiagLive, Adc, LoopGuard, Accel, Fastcharge, Boottrace, Session, RdComeback, Handback, Rescan, Survey,
    Bbpersist, ReportCard, BootScreen, UiTick, Stack, Heartbeat, Battery, Memstat, Eekeep, SpecSave, FsPrep, JStage, Guard,
    Count_
};

constexpr const char* name(Id id) {
    switch (id) {
    case Id::None: return "none";
    case Id::Idle: return "idle";
    case Id::Usb: return "usb";
    case Id::Shell: return K2_P("shell");
    case Id::Msc: return "msc";
    case Id::Remote: return K2_P("remote");
    case Id::Capture: return K2_P("capture");
    case Id::Fctrig: return K2_P("fctrig");
    case Id::Transcap: return K2_P("transcap");
    case Id::Service: return K2_P("service");
    case Id::Buttons: return K2_P("buttons");
    case Id::Fusb302: return K2_P("fusb302");
    case Id::Power: return K2_P("power");
    case Id::PowerSource: return K2_P("psource");
    case Id::Dpsniff: return K2_P("dpsniff");
    case Id::Pdtrace: return K2_P("pdtrace");
    case Id::DiagLive: return K2_P("diaglive");
    case Id::Adc: return "adc";
    case Id::LoopGuard: return K2_P("loopguard");
    case Id::Accel: return K2_P("accel");
    case Id::Fastcharge: return K2_P("fastcharge");
    case Id::Boottrace: return K2_P("boottrace");
    case Id::Session: return K2_P("session");
    case Id::RdComeback: return K2_P("rdcomeback");
    case Id::Handback: return K2_P("handback");
    case Id::Rescan: return K2_P("rescan");
    case Id::Survey: return K2_P("survey");
    case Id::Bbpersist: return K2_P("bbpersist");
    case Id::ReportCard: return K2_P("reportcard");
    case Id::BootScreen: return K2_P("bootscreen");
    case Id::UiTick: return "ui";
    case Id::Stack: return K2_P("stack");
    case Id::Heartbeat: return K2_P("heartbeat");
    case Id::Battery: return K2_P("battery");
    case Id::Memstat: return K2_P("memstat");
    case Id::Eekeep: return K2_P("eekeep");
    case Id::SpecSave: return K2_P("specsave");
    case Id::FsPrep: return K2_P("fsprep");
    case Id::JStage: return K2_P("jstage");
    case Id::Guard: return K2_P("guard");
    case Id::Count_: break;
    }
    return "?";
}

inline constexpr std::uint32_t kCyclesPerUs = 240;
// A stage this long holds the PD service past a reply's margin (healthy passes stay under ~8 ms): a stall. kLongUs: counted per stage.
inline constexpr std::uint32_t kStallUs = 10000, kLongUs = 20000;

struct Worst {
    Id id = Id::None;
    std::uint32_t us = 0;          // its length (cycle counter)
    std::uint32_t at_ms = 0;       // its start, ms since reset() (0 if it began before)
    std::uint32_t ticked_ms = 0;   // how far millis() moved during it
};

struct Peak {
    Id id = Id::None;
    std::uint32_t us = 0;
};

class Meter {
public:
    void reset(std::uint32_t cyc, std::uint32_t ms) {
        worst_ = {};
        update_thresh();
        win_ms_ = ms;
        if (cur_ != Id::None) { start_cyc_ = cyc; start_ms_ = ms; }
    }
    void mark(Id next, std::uint32_t cyc, std::uint32_t ms) {
        const std::uint32_t dc = cyc - start_cyc_;
#if K2_STAGESUM
        sum_[static_cast<unsigned>(cur_)] += dc;
#endif
        if (cur_ == Id::None || dc >= thresh_cyc_ || cur_ == Id::SpecSave) [[unlikely]] {
            record_slow(dc, ms);
        }
        cur_ = next;
        start_cyc_ = cyc;
        start_ms_ = ms;
    }
    Worst worst() const { return worst_; }

    void shell_reset() {
        peak_ = {};
        long_ = {};
#if K2_STAGESUM
        sum_ = {};
#endif
        floor_us_ = 0;
        update_thresh();
    }
#if K2_STAGESUM
    void log_sums() const {   // the shell window's; a window under 17 s, or a sum wraps
        for (unsigned i = 0; i < sum_.size(); i++)
            if (sum_[i] >= kCyclesPerUs * 100) K2LOG("[STAGE] %s %u us\n", name(static_cast<Id>(i)), unsigned(sum_[i] / kCyclesPerUs));
    }
#endif
    Peak peak() const { return peak_; }
    std::uint8_t long_count(Id id) const { return long_[static_cast<unsigned>(id)]; }
    void run_reset() {
        run_ = {};
        floor_us_ = 0;
        update_thresh();
    }
    Peak run_worst() const { return run_; }
    std::uint32_t stalls() const { return stalls_; }
    // The longest specsave stage since spec_reset() (a PD Spec save's worst pass; PdSpecSession logs it when the save ends).
    void spec_reset() { spec_us_ = 0; }
    std::uint32_t spec_worst() const { return spec_us_; }

private:
    void update_thresh() {
        const std::uint32_t lo = worst_.us < floor_us_ ? worst_.us : floor_us_;
        thresh_cyc_ = (lo + 1u) * kCyclesPerUs;
    }
    // Rare: stage entry at None, a longer stage than a window's worst so far, or a long stage.
    [[gnu::noinline]] void record_slow(std::uint32_t dc, std::uint32_t ms) {
        if (cur_ == Id::None) {
            update_thresh();
            return;
        }
        const std::uint32_t us = dc / kCyclesPerUs;
        if (us > worst_.us) {
            worst_ = {cur_, us, start_ms_ - win_ms_ < 0x80000000u ? start_ms_ - win_ms_ : 0u, ms - start_ms_};
            update_thresh();
        }
        if (cur_ == Id::SpecSave && us > spec_us_) spec_us_ = us;
        if (us > floor_us_ && cur_ != Id::Idle) {
            if (us > peak_.us) peak_ = {cur_, us};
            if (us > run_.us) run_ = {cur_, us};
            if (us > kStallUs) ++stalls_;
            auto& n = long_[static_cast<unsigned>(cur_)];
            if (us > kLongUs && n < 0xFF) ++n;
            floor_us_ = peak_.us < run_.us ? peak_.us : run_.us;
            if (floor_us_ > kStallUs) floor_us_ = kStallUs;
            update_thresh();
        }
    }

    Id cur_ = Id::None;
    std::uint32_t start_cyc_ = 0, start_ms_ = 0, win_ms_ = 0;
    std::uint32_t floor_us_ = 0;   // below this a stage changes none of the windows below
    std::uint32_t thresh_cyc_ = 0;
    std::uint32_t stalls_ = 0;
    std::uint32_t spec_us_ = 0;
    Worst worst_{};
    Peak peak_{}, run_{};
    std::array<std::uint8_t, static_cast<unsigned>(Id::Count_)> long_{};
#if K2_STAGESUM
    std::array<std::uint32_t, static_cast<unsigned>(Id::Count_)> sum_{};
#endif
};

inline Meter meter;

}  // namespace k2::stage
