// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The main loop's stage meter (k2/core/stage_meter.hpp): the main loop marks the start of each poll it calls; the meter
// keeps the longest stage of the window with when it began and how far the millisecond clock moved meanwhile (a stage
// whose real time is far longer than its millisecond advance ran with interrupts masked).
#include "k2/core/stage_meter.hpp"
#include "test_util.h"

#define CHECK(c) CHECK_EQ(!!(c), 1)

using namespace k2;
using Id = stage::Id;

namespace {

constexpr std::uint32_t kCyc = 240'000;   // cycles per ms

// The worst stage, its length, its start (ms since the window began) and the ms the clock moved.
void test_worst_stage_and_when() {
    stage::Meter m;
    m.reset(1000 * kCyc, 1000);
    m.mark(Id::Usb, 1000 * kCyc, 1000);
    m.mark(Id::UiTick, 1002 * kCyc, 1002);
    m.mark(Id::Idle, 1171 * kCyc, 1171);   // the UI tick ran 169 ms, starting 2 ms into the window
    m.mark(Id::Usb, 1172 * kCyc, 1172);
    m.mark(Id::Remote, 1173 * kCyc, 1173);
    const stage::Worst w = m.worst();
    CHECK_EQ(int(w.id), int(Id::UiTick));
    CHECK_EQ(w.us, 169'000u);
    CHECK_EQ(w.at_ms, 2u);
    CHECK_EQ(w.ticked_ms, 169u);
    CHECK_STR(stage::name(w.id), "ui");
}

// Interrupts masked: the cycle counter runs on, the millisecond clock does not (SysTick waits).
void test_masked_stage_shows_in_ticked_ms() {
    stage::Meter m;
    m.reset(0, 0);
    m.mark(Id::RdComeback, 10 * kCyc, 10);
    m.mark(Id::Session, 130 * kCyc, 11);   // 120 ms of real time, 1 ms on the clock
    const stage::Worst w = m.worst();
    CHECK_EQ(int(w.id), int(Id::RdComeback));
    CHECK_EQ(w.us, 120'000u);
    CHECK_EQ(w.ticked_ms, 1u);
    CHECK_EQ(w.at_ms, 10u);
}

// reset() opens a new window: what came before is gone, the stage running across the reset is measured from the reset.
void test_reset_opens_a_window() {
    stage::Meter m;
    m.reset(0, 0);
    m.mark(Id::UiTick, 0, 0);
    m.mark(Id::Idle, 200 * kCyc, 200);
    m.mark(Id::Fctrig, 300 * kCyc, 300);
    m.reset(310 * kCyc, 310);
    m.mark(Id::Idle, 315 * kCyc, 315);   // Fctrig ran 15 ms, 5 of them inside the window
    const stage::Worst w = m.worst();
    CHECK_EQ(int(w.id), int(Id::Fctrig));
    CHECK_EQ(w.us, 5'000u);
    CHECK_EQ(w.at_ms, 0u);
    stage::Meter fresh;
    CHECK_EQ(fresh.worst().us, 0u);
    CHECK_STR(stage::name(fresh.worst().id), "none");
}

// The shell's window (debug stages): the longest non-idle stage and, per stage, the passes over 20 ms; a reset of its own.
void test_shell_window() {
    stage::Meter m;
    m.mark(Id::Remote, 0, 0);
    m.mark(Id::Idle, 42 * kCyc, 42);          // remote: 42 ms
    m.mark(Id::Remote, 100 * kCyc, 100);      // idle: 58 ms, never counted
    m.mark(Id::Service, 121 * kCyc, 121);     // remote: 21 ms
    m.mark(Id::UiTick, 122 * kCyc, 122);
    m.mark(Id::Idle, 130 * kCyc, 130);        // ui: 8 ms, under 20
    CHECK_EQ(int(m.peak().id), int(Id::Remote));
    CHECK_EQ(m.peak().us, 42'000u);
    CHECK_EQ(int(m.long_count(Id::Remote)), 2);
    CHECK_EQ(int(m.long_count(Id::Idle)), 0);
    CHECK_EQ(int(m.long_count(Id::UiTick)), 0);
    m.reset(130 * kCyc, 130);                 // the SuperVOOC window's reset leaves it alone
    CHECK_EQ(m.peak().us, 42'000u);
    m.shell_reset();
    CHECK_EQ(m.peak().us, 0u);
    CHECK_EQ(int(m.long_count(Id::Remote)), 0);
    for (int i = 0; i < 300; ++i) {           // the count saturates
        m.mark(Id::Remote, (200 + i * 30) * kCyc, 200 + i * 30);
        m.mark(Id::Idle, (225 + i * 30) * kCyc, 225 + i * 30);
    }
    CHECK_EQ(int(m.long_count(Id::Remote)), 255);
}

// A run's window (PD Spec, the charger test) and the count of stalls since boot: stages over kStallUs, idle left out.
void test_run_window_and_stalls() {
    stage::Meter m;
    m.mark(Id::Remote, 0, 0);
    m.mark(Id::Idle, 11 * kCyc, 11);          // 11 ms: a stall
    m.mark(Id::Fusb302, 100 * kCyc, 100);
    CHECK_EQ(m.stalls(), 1u);
    m.run_reset();
    CHECK_EQ(m.run_worst().us, 0u);
    m.mark(Id::UiTick, 109 * kCyc, 109);      // fusb302 9 ms: no stall
    m.mark(Id::Idle, 112 * kCyc, 112);
    CHECK_EQ(m.stalls(), 1u);
    CHECK_EQ(int(m.run_worst().id), int(Id::Fusb302));
    CHECK_EQ(m.run_worst().us, 9'000u);
    m.mark(Id::Remote, 120 * kCyc, 120);
    m.mark(Id::Service, 150 * kCyc, 150);     // remote 30 ms
    CHECK_EQ(m.stalls(), 2u);
    CHECK_EQ(int(m.run_worst().id), int(Id::Remote));
    CHECK_EQ(m.run_worst().us, 30'000u);
    m.shell_reset();                          // the shell's reset leaves the run's window alone
    CHECK_EQ(m.run_worst().us, 30'000u);
}

// The PD Spec save's window: the longest specsave stage since spec_reset(), other stages left out.
void test_spec_save_window() {
    stage::Meter m;
    m.mark(Id::SpecSave, 0, 0);
    m.mark(Id::Battery, 40 * kCyc, 40);       // specsave 40 ms
    m.spec_reset();
    CHECK_EQ(m.spec_worst(), 0u);
    m.mark(Id::SpecSave, 100 * kCyc, 100);
    m.mark(Id::Battery, 112 * kCyc, 112);     // specsave 12 ms
    m.mark(Id::Remote, 113 * kCyc, 113);
    m.mark(Id::Service, 163 * kCyc, 163);     // remote 50 ms: not the save's
    m.mark(Id::SpecSave, 170 * kCyc, 170);
    m.mark(Id::Battery, 175 * kCyc, 175);     // specsave 5 ms
    CHECK_EQ(m.spec_worst(), 12'000u);
}

// Every id has its own short name.
void test_names() {
    for (int i = 0; i < int(Id::Count_); ++i)
        for (int j = i + 1; j < int(Id::Count_); ++j)
            CHECK(strcmp(stage::name(Id(i)), stage::name(Id(j))) != 0);
}

}  // namespace

int main() {
    test_worst_stage_and_when();
    test_masked_stage_shows_in_ticked_ms();
    test_reset_opens_a_window();
    test_shell_window();
    test_run_window_and_stalls();
    test_spec_save_window();
    test_names();
    return test_report("test_stage_meter");
}
