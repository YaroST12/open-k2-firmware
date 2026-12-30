// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Engine tests: QC2 / QC3 / QC3+ against a fake HVDCP charger on a fake clock, and every safety rule.
#include <cstdio>
#include <cstring>

#include "fc_fake.hpp"
#include "k2/chargertest/charger_test.hpp"   // kCutStepBudgetMs
#include "k2/core/strpack.hpp"

using namespace k2::fc;
using W = std::pair<std::uint8_t, std::uint8_t>;

static int g_checks = 0, g_failed = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static void refusals() {
    FakeCharger c;
    Engine e(c);
    c.ceiling = 0;
    CHECK(e.start(Proto::Qc2, 5000, false) == Fail::NoMonitor);
    c.ceiling = 36000;
    CHECK(e.start(Proto::Qc2, 9000, false) == Fail::NeedConfirm);
    CHECK(e.start(Proto::Qc3, 9000, false) == Fail::NeedConfirm);
    CHECK(e.start(Proto::Qc2, 7000, true) == Fail::Unsupported);
    c.ceiling = 12000;
    CHECK(e.start(Proto::Qc2, 20000, true) == Fail::OverLimit);
    CHECK(c.set_calls == 0 && c.resets == 0);   // refusals never touch the pins
    CHECK(e.state() == State::Idle);
    // 5 V needs no confirmation
    CHECK(e.start(Proto::Qc2, 5000, false) == Fail::None);
    CHECK(e.state() == State::Negotiating);
    CHECK(e.start(Proto::Qc2, 5000, false) == Fail::Busy);
}

// A PD contract or a sink drawing load behind the K2: nothing starts unless explicitly overridden.
static void inline_guard() {
    using k2::link::Reason;
    FakeCharger c;
    Engine e(c);
    c.inline_now = Reason::PdContract;
    CHECK(e.start(Proto::Qc2, 5000, false) == Fail::Inline);
    CHECK(e.start(Proto::Qc2, 9000, true) == Fail::Inline);      // the voltage confirm is not the override
    CHECK(e.start(Proto::Vooc, 5000, false) == Fail::Inline);
    CHECK(c.set_calls == 0 && c.resets == 0 && e.state() == State::Idle);   // pins untouched
    c.inline_now = Reason::DataDevice;
    CHECK(e.start(Proto::Afc, 9000, true) == Fail::Inline);
    CHECK(e.start(Proto::Afc, 9000, false, true) == Fail::NeedConfirm);     // the override is no confirm either
    CHECK(e.start(Proto::Vooc, 5000, false, true) == Fail::NeedConfirm);    // the override needs the confirm at 5 V too
    CHECK(c.set_calls == 0);
    CHECK(e.start(Proto::Qc2, 9000, true, true) == Fail::None);   // both given: runs
    CHECK(e.state() == State::Negotiating);
    e.stop();
    c.inline_now = Reason::None;
    CHECK(e.start(Proto::Qc2, 9000, true) == Fail::None);
    { char d[24]; CHECK(k2::strpack::unpack(name(Fail::Inline), d) == "PD or load active"); }
}

// The HID-cable loop 5 V lock: no level above 5 V starts or is retargeted to; a running session above 5 V is aborted (both
// lines to 0 V, the protocol's own return to 5 V); 5 V sessions still run.
static void hv_lock_guard() {
    {
        FakeCharger c;
        Engine e(c);
        c.hv_lock = true;
        CHECK(e.start(Proto::Qc2, 9000, true) == Fail::OverLimit);
        CHECK(e.start(Proto::Qc3, 9000, true) == Fail::OverLimit);
        CHECK(e.start(Proto::Qc3, 5400, true) == Fail::OverLimit);   // QC3 / SCP are programmable: only 5 V itself
        CHECK(e.start(Proto::Afc, 9000, true) == Fail::OverLimit);
        CHECK(e.start(Proto::Fcp, 9000, true) == Fail::OverLimit);
        CHECK(e.start(Proto::Scp, 9000, true) == Fail::OverLimit);
        CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::OverLimit);
        CHECK(c.set_calls == 0 && c.resets == 0 && e.state() == State::Idle);   // pins untouched
        CHECK(e.start(Proto::Qc2, 5000, false) == Fail::None);                  // 5 V runs
        c.run(e, 3000);
        CHECK(e.state() == State::Active);
        CHECK(e.set_target(9000, true) == Fail::OverLimit);                     // no retarget above 5 V
        CHECK(c.vbus_mv() == 5000);
    }
    {   // Locked while a QC2 session holds 9 V: aborted on the next poll, VBUS back at 5 V.
        FakeCharger c;
        Engine e(c);
        CHECK(e.start(Proto::Qc2, 9000, true) == Fail::None);
        c.run(e, 3000);
        CHECK(e.state() == State::Active && c.vbus_mv() == 9000);
        const int resets = c.resets;
        c.hv_lock = true;
        e.poll();
        CHECK(e.state() == State::Failed);
        CHECK(e.fail() == Fail::OverLimit);
        CHECK(c.resets == resets + 1);
        c.run(e, 3000);
        CHECK(c.vbus_mv() == 5000);
    }
}

static void qc2_9v() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc2, 9000, true) == Fail::None);
    c.run(e, 3000);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() == 9000);
    CHECK(c.dp == Drive::V3p3 && c.dm == Drive::V0p6);
    CHECK(e.reached_mv() == 9000);
}

static void qc2_slow_ramp() {
    FakeCharger c;
    c.qc2_delay_ms = 4000;
    Engine e(c);
    CHECK(e.start(Proto::Qc2, 9000, true) == Fail::None);
    c.run(e, 5000);
    CHECK(e.state() == State::Negotiating);
    c.run(e, 1000);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() == 9000);

    FakeCharger stuck;
    stuck.qc2_delay_ms = 20000;
    Engine timeout(stuck);
    CHECK(timeout.start(Proto::Qc2, 9000, true) == Fail::None);
    stuck.run(timeout, 15000);
    CHECK(timeout.state() == State::Failed && timeout.fail() == Fail::NoBand);
    CHECK(stuck.resets > 0);
}

static void no_hvdcp() {
    FakeCharger c;
    c.hvdcp = false;
    Engine e(c);
    CHECK(e.start(Proto::Qc2, 9000, true) == Fail::None);
    c.run(e, 3500);
    CHECK(e.state() == State::Failed);
    CHECK(e.fail() == Fail::NoHandshake);
    CHECK(c.resets >= 1);
}

// What is not an HVDCP: a DCP / BC1.2 port (D+ and D- shorted for good), an Apple divider (D- sits near 2.7 V) and a bare
// source (D- reads 0 V). None of them opens a short 1.25 s after D+ goes to 0.6 V, so no QC2 / QC3 / QC3+ target at any level,
// 5 V included, may end in anything but "no handshake" with the output still at 5 V and no D+/D- level change.
static void plain_sources_are_not_qc() {
    struct Src { const char* what; bool hvdcp; int dm_fixed_mv; };
    for (const Src s : {Src{"dcp short", false, -1}, Src{"apple divider", true, 2700}, Src{"bare pin", true, 0}}) {
        for (const auto [p, mv] : {std::pair{Proto::Qc2, 5000}, {Proto::Qc2, 9000}, {Proto::Qc2, 12000},
                                   {Proto::Qc3, 5000}, {Proto::Qc3, 9000}, {Proto::Qc3Plus, 5000}, {Proto::Qc3Plus, 9000}}) {
            FakeCharger c;
            c.hvdcp = s.hvdcp; c.dm_fixed_mv = s.dm_fixed_mv;
            Engine e(c);
            CHECK(e.start(p, mv, true) == Fail::None);
            c.run(e, 3500);
            if (e.state() != State::Failed || e.fail() != Fail::NoHandshake) std::printf("  source: %s, proto %d, %d mV\n", s.what, int(p), mv);
            CHECK(e.state() == State::Failed);
            CHECK(e.fail() == Fail::NoHandshake);
            CHECK(c.vbus_mv() == 5000);
            CHECK(c.pulses_up == 0 && c.pulses_down == 0);
        }
    }
}

// The reverse: a charger that really shorts, then opens the short (the delay a real HVDCP shows) is accepted at 5 V too.
static void hvdcp_5v_needs_the_handshake_and_passes_with_it() {
    for (const auto p : {Proto::Qc2, Proto::Qc3, Proto::Qc3Plus}) {
        FakeCharger c;
        Engine e(c);
        CHECK(e.start(p, 5000, false) == Fail::None);
        c.run(e, 1000);
        CHECK(e.state() == State::Negotiating);   // the short has not opened yet: nothing proven, nothing passed
        c.run(e, 6000);
        CHECK(e.state() == State::Active);
        CHECK(c.open);
        CHECK(c.vbus_mv() >= 4750 && c.vbus_mv() <= 5250);
    }
}

static void overvoltage_aborts() {
    FakeCharger c;
    c.stuck_at_12v = true;
    Engine e(c);
    CHECK(e.start(Proto::Qc2, 9000, true) == Fail::None);
    c.run(e, 3000);
    CHECK(e.state() == State::Failed);
    CHECK(e.fail() == Fail::Overvoltage);
    CHECK(c.resets >= 1 && c.dp == Drive::V0 && c.dm == Drive::V0);
}

static void ceiling_abort() {
    FakeCharger c;
    c.ceiling = 8000;                         // below the 9 V the charger will deliver
    Engine e(c);
    CHECK(e.start(Proto::Qc2, 5000, false) == Fail::None);
    c.run(e, 2500);
    CHECK(e.state() == State::Active);
    c.vbus_pending = c.vbus = 8500;           // charger misbehaves above the ceiling
    c.apply_at = 0;
    c.run(e, 50);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Overvoltage);
}

static void stop_resets() {
    FakeCharger c;
    Engine e(c);
    e.start(Proto::Qc2, 9000, true);
    c.run(e, 3000);
    const int r = c.resets;
    e.stop();
    CHECK(e.state() == State::Idle);
    CHECK(c.resets == r + 1);
    CHECK(c.dp == Drive::V0 && c.dm == Drive::V0);
    e.stop();                                  // idempotent and still safe
    CHECK(e.state() == State::Idle);
}

static void qc2_retarget() {
    FakeCharger c;
    Engine e(c);
    e.start(Proto::Qc2, 9000, true);
    c.run(e, 3000);
    CHECK(e.set_target(12000, false) == Fail::NeedConfirm);
    CHECK(e.set_target(12000, true) == Fail::None);
    c.run(e, 500);
    CHECK(e.state() == State::Active && c.vbus_mv() == 12000);
    CHECK(e.set_target(5000, false) == Fail::None);   // stepping down is allowed
    c.run(e, 3000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 5000);   // no false overvoltage trip
}

static void qc3_walk() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
    c.run(e, 1300);   // handshake at ~1.3 s: no pulse or baseline yet
    CHECK(c.pulses_up == 0 && c.pulses_down == 0 && !c.continuous);
    c.run(e, 4700);
    // Continuous mode about 200 ms after the QC2 5 V state (D- low), not a second later.
    CHECK(c.qc5v_at > 0 && c.continuous_at > c.qc5v_at && c.continuous_at - c.qc5v_at <= 250);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() >= 8700 && c.vbus_mv() <= 9150);   // the asymmetric pass band: -300 / +150 mV
    CHECK(c.pulses_up >= 15);
    CHECK(e.set_target(7000, true) == Fail::None);
    c.run(e, 4000);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() >= 6700 && c.vbus_mv() <= 7150);
    CHECK(c.pulses_down >= 8);
}

static void qc3_clamped_to_ceiling() {
    FakeCharger c;
    c.ceiling = 9000;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 12000, true) == Fail::None);
    CHECK(e.target_mv() == 9000);
    int worst = 0;
    for (int i = 0; i < 8000; i++) {
        c.run(e, 1);
        if (c.vbus > worst) worst = c.vbus;
    }
    CHECK(worst <= 9150);
    CHECK(e.state() == State::Active);
}

static void qc3_class_b() {
    FakeCharger c;
    c.qc3_max_mv = 20000;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 20000, true) == Fail::None);
    CHECK(e.target_mv() == 20000);
    c.run(e, 10000);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() >= 19700 && c.vbus_mv() <= 20150);
    CHECK(e.set_target(5000, true) == Fail::None);
    c.run(e, 10000);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() >= 4700 && c.vbus_mv() <= 5150);
    e.stop(); c.run(e, 1000);
    CHECK(e.start(Proto::Qc3Plus, 20000, true) == Fail::None);
    CHECK(e.target_mv() == 20000);
    c.run(e, 20000);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() >= 19700 && c.vbus_mv() <= 20150);
}

static void qc3_class_a_cannot_reach_20v() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 20000, true) == Fail::None);
    c.run(e, 15000);
    CHECK(e.state() == State::Failed);
    CHECK(e.fail() == Fail::NoBand);
    CHECK(c.resets > 0);
}

// A Class A charger asked for 20 V climbs to its 12 V top and then ignores every pulse: two batches with zero movement while
// VBUS sits in the 12 V band end the session as NoBand, not the 12 s band timeout (the verdict and its reason are the same).
static void qc3_class_a_dead_batches_end_the_20v_ramp_early() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 20000, true) == Fail::None);
    std::uint32_t at_12v = 0, failed_at = 0;
    for (int i = 0; i < 20000 && !failed_at; i++) {
        c.run(e, 1);
        if (!at_12v && c.vbus_mv() >= 11400) at_12v = c.now;
        if (e.state() == State::Failed) failed_at = c.now;
    }
    CHECK(failed_at != 0);
    CHECK(e.fail() == Fail::NoBand);
    CHECK(at_12v != 0 && failed_at - at_12v <= 3500);   // the 12 s timeout would end it ~12 s after the start
    CHECK(c.resets > 0);
}
// 20 V asked from the 12 V level of a Class A port, then 9 V while the up pulses are unanswered: the way down starts at once from 12 V.
static void qc3_a_lower_level_behind_an_unanswered_20v_ask_starts_at_once() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 12000, true) == Fail::None);
    c.run(e, 9000);
    CHECK(e.state() == State::Active);
    CHECK(e.set_target(20000, true) == Fail::None);
    c.run(e, 350);
    CHECK(e.state() == State::Negotiating && c.vbus_mv() >= 11900);
    const int down = c.pulses_down;
    CHECK(e.set_target(9000, true) == Fail::None);
    c.run(e, 30);
    CHECK(c.pulses_down > down);
    c.run(e, 1500);
    CHECK(e.state() == State::Active && std::abs(c.vbus_mv() - 9000) <= 150);
    CHECK(e.set_target(5000, true) == Fail::None);
    c.run(e, 3000);
    CHECK(e.state() == State::Active && std::abs(c.vbus_mv() - 5000) <= 150);
}
// The rule is for the 12 V band only: a Class B charger asked for 20 V is never cut off, however long the ramp takes.
static void qc3_class_b_slow_ramp_is_not_cut_off() {
    FakeCharger c;
    c.qc3_max_mv = 20000; c.qc3_delay_ms = 400; c.slew_mv_per_s = 2500;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 20000, true) == Fail::None);
    c.run(e, 14000);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() >= 19700);
}

// A QC3+ charger that does not behave like the idealised one: the closed loop must follow the measured VBUS,
// never overshoot the target by more than a few steps, and still arrive.
static int run_qc3p(int step, int delay_ms, int slew, int target, int& worst, Fail& fail, bool& active, int& end_mv) {
    FakeCharger c;
    c.plus_step_mv = step; c.qc3_delay_ms = delay_ms; c.slew_mv_per_s = slew;
    Engine e(c);
    if (e.start(Proto::Qc3Plus, target, true) != Fail::None) return -1;
    worst = 0;
    for (int i = 0; i < 40000; i++) {
        c.run(e, 1);
        if (c.vbus > worst) worst = c.vbus;
        if (e.state() == State::Failed) break;
    }
    fail = e.fail(); active = e.state() == State::Active; end_mv = c.vbus_mv();
    return c.pulses_up;
}

// A 20 mV (or 10 / 25 / 40 mV) QC3+ charger never reads as moving in QC3-sized steps, up or down.
static void qc3plus_fine_steps_are_not_coarse() {
    struct Case { int step, delay, slew; } cases[] = {{20, 20, 0}, {20, 200, 4000}, {20, 200, 1000}, {20, 400, 700}, {25, 200, 1000},
                                                      {10, 200, 1000}, {40, 200, 1000}, {40, 20, 0}, {25, 400, 700}, {40, 400, 4000}};
    for (const auto& k : cases) {
        const int step = k.step;
        FakeCharger c; c.plus_step_mv = step; c.qc3_delay_ms = k.delay; c.slew_mv_per_s = k.slew;
        Engine e(c);
        CHECK(e.start(Proto::Qc3Plus, 9000, true) == Fail::None);
        for (const int target : {9000, 12000, 9000, 5000}) {
            if (target != 9000 || e.state() == State::Active) CHECK(e.set_target(target, true) == Fail::None);
            for (int i = 0; i < 15000 && e.state() == State::Negotiating; i++) c.run(e, 1);
            c.run(e, 300);
            CHECK(e.state() == State::Active);
        }
        if (e.plus_coarse_mv()) std::printf("  fine step=%d delay=%d slew=%d read coarse %d mV\n", step, k.delay, k.slew, e.plus_coarse_mv());
        CHECK(e.plus_coarse_mv() == 0);
    }
}
static void qc3plus_realistic_chargers() {
    struct Case { int step, delay, slew; } cases[] = {{20, 20, 0}, {20, 200, 4000}, {20, 200, 1000}, {20, 400, 700}, {25, 200, 1000}, {10, 200, 1000}, {40, 200, 1000}};
    for (const auto& k : cases) {
        int worst, end; Fail f; bool active;
        run_qc3p(k.step, k.delay, k.slew, 9000, worst, f, active, end);
        // The loop aims at target - 100 mV and never passes the +150 mV edge of the band, whatever the pulse size.
        if (!(active && f == Fail::None && worst <= 9150 && end >= 8800 && end <= 9000))
            std::printf("  case step=%d delay=%d slew=%d: worst=%d end=%d fail=%d active=%d\n", k.step, k.delay, k.slew, worst, end, int(f), active);
        CHECK(active && f == Fail::None);
        CHECK(worst <= 9150);
        CHECK(end >= 8800 && end <= 9000);
    }
}


static void qc3_coarse_step_chargers() {
    // A charger whose real pulse is ~2x nominal (about 425 mV) must still settle inside the pass band (-300 / +150 mV).
    struct Case { int step, delay, slew; } cases[] = {{200, 20, 0}, {425, 20, 0}, {425, 200, 1000}, {350, 150, 1000}, {500, 20, 0}, {450, 300, 700}, {640, 20, 0}};
    for (const auto& k : cases) {
        FakeCharger c; c.qc3_step_mv = k.step; c.qc3_delay_ms = k.delay; c.slew_mv_per_s = k.slew;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
        int worst = 0;
        for (int i = 0; i < 40000 && e.state() != State::Failed; i++) { c.run(e, 1); worst = std::max(worst, c.vbus_mv()); }
        if (e.state() != State::Active) std::printf("  coarse step=%d delay=%d slew=%d: state=%d fail=%d worst=%d end=%d\n", k.step, k.delay, k.slew, int(e.state()), int(e.fail()), worst, c.vbus_mv());
        CHECK(e.state() == State::Active);
        CHECK(worst <= 9150);
        CHECK(c.vbus_mv() >= 8700 && c.vbus_mv() <= 9150);
    }
    // A pulse of 600 or 700 mV cannot land inside a 450 mV wide band: the loop takes the closer level, never runs
    // away, and the row ends as "voltage not reached" instead of an overvoltage.
    for (int step : {600, 700}) {
        FakeCharger c; c.qc3_step_mv = step; c.qc3_delay_ms = 100; c.slew_mv_per_s = 1000;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
        int worst = 0;
        for (int i = 0; i < 40000 && e.state() != State::Failed; i++) { c.run(e, 1); worst = std::max(worst, c.vbus_mv()); }
        CHECK(e.state() == State::Failed && e.fail() == Fail::NoBand);
        CHECK(worst <= 9300);
    }
}

// The wait after a batch is for a stable VBUS, not a fixed 40 ms: near the target the next pulse goes out only once
// the last one has shown (slow charger: output starts moving 200 ms after the pulse and slews at 1 V/s).
static void qc3_waits_for_a_stable_vbus_near_the_target() {
    FakeCharger c; c.qc3_delay_ms = 200; c.slew_mv_per_s = 1000;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
    c.run(e, 20000);
    CHECK(e.state() == State::Active);
    CHECK(!c.qc3_batches.empty());
    int near = 0;
    for (std::size_t i = 1; i < c.qc3_batches.size(); i++) {
        const auto& b = c.qc3_batches[i];
        if (b.vbus + b.pending < 9000 - 700) continue;   // far away: batches are still pipelined
        // Within the last four pulses a batch leaves only from a settled level: the previous one has shown by then.
        ++near;
        CHECK(b.t - c.qc3_batches[i - 1].t >= 250);
        CHECK(b.pending == 0);
    }
    CHECK(near >= 1);
}

// The output of one level toggles 8.00 <-> 8.10 V and the pulse that reached it was the climb's last but one (48 V K2, UGREEN 65W,
// 2026-12-23: target 8.4 V, one pulse from 7.9 V, then 12 s and "voltage not reached"). It counts as arrived, the next pulse goes
// out, and the pulse count is the same whatever phase the samples fall on. 8.10 V alone is inside the 8.4 V band.
static void qc3_toggling_level_does_not_stall_the_climb() {
    for (const std::uint32_t half : {0u, 80u, 100u, 200u, 400u}) {
        for (std::uint32_t t0 = 0; t0 < 800; t0 += 20) {
            for (const std::uint32_t delay : {20u, 200u}) {   // 200: Baseus starts slewing late
                FakeCharger c; c.qc3_delay_ms = int(delay); c.slew_mv_per_s = delay > 20 ? 1000 : 0;
                Engine e(c);
                CHECK(e.start(Proto::Qc3, 8000, true) == Fail::None);
                c.run(e, 8000);
                c.vbus = c.vbus_pending = 7900; c.apply_at = 0;
                c.run(e, 1000);
                CHECK(e.state() == State::Active);
                c.toggle_at_mv = 8100; c.toggle_half = half; c.toggle_t0 = t0;
                const int before = c.pulses_up;
                CHECK(e.set_target(8400, true) == Fail::None);
                c.run(e, 5000);
                CHECK(e.state() == State::Active);
                CHECK(c.vbus_mv() == 8300);
                CHECK(c.pulses_up - before == 2 && c.pulses_down == 0);
            }
        }
    }
}

// The same toggle reached from above (target 8.0 V from 8.3 V): one down pulse, and both phases are in the band.
static void qc3_toggling_level_reached_from_above() {
    for (std::uint32_t t0 = 0; t0 < 560; t0 += 20) {
        FakeCharger c;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 8400, true) == Fail::None);
        c.run(e, 8000);
        c.vbus = c.vbus_pending = 8300; c.apply_at = 0;
        c.run(e, 1000);
        CHECK(e.state() == State::Active);
        c.toggle_at_mv = 8100; c.toggle_t0 = t0; c.toggle_half = t0 % 40 ? 80 : 0;
        CHECK(e.set_target(8000, true) == Fail::None);
        c.run(e, 3000);
        CHECK(e.state() == State::Active);
        CHECK(c.pulses_down == 1);
        const int up = c.pulses_up;
        c.run(e, 3000);   // and it stays: no pulse chases the toggle
        CHECK(e.state() == State::Active && c.pulses_down == 1 && c.pulses_up == up);
    }
}

// QC3+ on the same output: 8.10 V toggling is judged at 8.05 V, under the 8.10 V aim, so the climb takes two more 20 mV pulses.
static void qc3plus_toggling_level_counts_as_arrived() {
    for (std::uint32_t t0 = 0; t0 < 160; t0 += 20) {
        FakeCharger c; c.toggle_at_mv = 8100; c.toggle_half = 80; c.toggle_t0 = t0;
        Engine e(c);
        CHECK(e.start(Proto::Qc3Plus, 8200, true) == Fail::None);
        c.run(e, 11000);
        CHECK(e.state() == State::Active);
        CHECK(c.vbus_pending == 8140);    }
}

// A swing of two steps is no level: nothing counts as arrived, no further pulse goes out and the row ends on its bound.
static void qc3_wide_swing_is_not_a_level() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 8000, true) == Fail::None);
    c.run(e, 8000);
    c.vbus = c.vbus_pending = 7900; c.apply_at = 0;
    c.run(e, 1000);
    c.toggle_at_mv = 8100; c.toggle_mv = 400; c.toggle_half = 100;
    const int before = c.pulses_up;
    CHECK(e.set_target(8400, true) == Fail::None);
    c.run(e, 13000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoBand);
    CHECK(c.pulses_up - before == 1);
}

// Every point of the QC3 sweep reads the charger's own nearest level (its levels here sit 100 mV off the 200 mV grid, as the UGREEN
// 65W's): no point trails by a pulse, and each is reached at once.
static void qc3_sweep_points_read_the_nearest_level() {
    for (const int base : {5000, 5095, 5100, 5105, 4880}) {
        FakeCharger c;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 5000, true) == Fail::None);
        c.run(e, 3000);
        c.vbus = c.vbus_pending = base; c.apply_at = 0;
        c.run(e, 500);
        int worst = 0;
        for (int mv = 3600; mv <= 12000; mv += 200) {
            CHECK(e.set_target(mv, true) == Fail::None);
            const int up = c.pulses_up;
            if (mv > 3600) { c.run(e, 60); CHECK(c.pulses_up == up || !e.qc3_still()); }   // a pulse went out: the quiet starts over
            c.run(e, mv == 3600 ? 6000 : 1500);
            CHECK(e.state() == State::Active && e.qc3_still());
            if (std::abs(c.vbus - mv) > worst) worst = std::abs(c.vbus - mv);
        }
        if (worst > 115) std::printf("  qc3 sweep base %d: worst error %d mV\n", base, worst);
        CHECK(worst <= 115);
    }
}

static void qc3_fixed_levels_land_on_the_target() {
    for (const int mv : {9000, 12000}) {
        FakeCharger c;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, mv, true) == Fail::None);
        c.run(e, 8000);
        CHECK(e.state() == State::Active);
        CHECK(c.vbus == mv);
        CHECK(c.pulses_up == (mv - 5000) / 200 && c.pulses_down == 0);
    }
}

// A floor inside the band: the one pulse toward the target moves nothing; three such pulses end the asking and the level is held
// (graded by its own error). A floor above the band is named as the floor it is, inside the 12 s.
static void qc3_floor_ends_the_pulses_in_bounded_time() {
    for (const int floor_mv : {3750, 3800, 5025}) {
        const int target = floor_mv == 5025 ? 4800 : 3600;
        FakeCharger c;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
        c.run(e, 8000);
        c.floor_mv = floor_mv;
        CHECK(e.set_target(target, true) == Fail::None);
        c.run(e, 6000);
        CHECK(e.state() == State::Active);
        CHECK(c.vbus == floor_mv);
        const int down = c.pulses_down;
        c.run(e, 3000);
        CHECK(e.state() == State::Active && c.pulses_down == down);
    }
}

// The same at the top: a charger that stops at 11.8 V holds it; one that stops at 11.6 V, out of the band, ends as "voltage not
// reached" within two dead pulses, not on the 12 s timeout.
static void qc3_top_ends_the_pulses_in_bounded_time() {
    {
        FakeCharger c; c.qc3_max_mv = 11800;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 11800, true) == Fail::None);
        c.run(e, 9000);
        CHECK(e.set_target(12000, true) == Fail::None);
        c.run(e, 3000);
        CHECK(e.state() == State::Active && c.vbus == 11800);
        const int up = c.pulses_up;
        c.run(e, 3000);
        CHECK(e.state() == State::Active && c.pulses_up == up);
    }
    {
        FakeCharger c; c.qc3_max_mv = 11600;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 11600, true) == Fail::None);
        c.run(e, 9000);
        CHECK(e.state() == State::Active);
        const int up = c.pulses_up;
        CHECK(e.set_target(12000, true) == Fail::None);
        c.run(e, 3000);
        CHECK(e.state() == State::Failed && e.fail() == Fail::NoBand);
        CHECK(c.pulses_up - up <= 3);
    }
}

static void qc3_last_steps_are_single_pulses() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
    c.run(e, 8000);
    CHECK(e.state() == State::Active);
    int singles_at_the_end = 0;
    for (const auto& b : c.qc3_batches) if (b.vbus >= 9000 - 500 && (b.n == 1 || b.n == -1)) ++singles_at_the_end;
    CHECK(singles_at_the_end >= 1);
    for (const auto& b : c.qc3_batches) if (b.vbus >= 9000 - 500) CHECK(b.n == 1 || b.n == -1);
}

// A step that two bursts read alike at its nominal 200 mV: a settled approach up sends all but its last pulse in one burst, and the last one on a
// measured level. Any other step (coarse, lossy) and the way down keep their two singles.
static void qc3_known_step_sends_all_but_the_last_pulse_at_once() {
    for (const int step : {200, 214, 180}) {
        FakeCharger c; c.qc3_step_mv = step; c.qc3_delay_ms = 20; c.slew_mv_per_s = 20000;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
        c.run(e, 8000);
        CHECK(e.state() == State::Active);
        for (const int target : {12000, 9000, 5000}) {
            c.qc3_batches.clear();
            CHECK(e.set_target(target, true) == Fail::None);
            const int from = c.vbus_mv();
            int hi = from, lo = from;
            for (int i = 0; i < 4000; i++) { c.run(e, 1); hi = std::max(hi, c.vbus_mv()); lo = std::min(lo, c.vbus_mv()); }
            CHECK(e.state() == State::Active);
            CHECK(hi <= std::max(from, target + 110) && lo >= std::min(from, target - 110));
            const std::size_t n = c.qc3_batches.size();
            CHECK(n >= 2);
            if (n < 2) continue;
            CHECK(std::abs(c.qc3_batches[n - 1].n) == 1);
            int singles = 0;
            for (std::size_t k = n; k-- && std::abs(c.qc3_batches[k].n) == 1;) ++singles;
            CHECK(step == 200 && target == 12000 ? singles == 1 : singles >= 2);
        }
    }
}

// A new target from a still level sends its first pulse on the next pass, wherever the ask falls in the loop's 20 ms poll. The gaps behind it are
// the loop's own. Not still, no short cut: a retarget while a pulse is out, or behind a move of VBUS less than 100 ms old, waits for the poll.
static void qc3_first_pulse_goes_out_at_the_ask() {
    for (std::uint32_t phase = 0; phase < 20; ++phase) {
        FakeCharger c; c.qc3_delay_ms = 20; c.slew_mv_per_s = 20000;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 6400, true) == Fail::None);
        c.run(e, 6000 + phase);
        for (const int target : {6600, 9000, 6400}) {
            CHECK(e.state() == State::Active && e.qc3_still());
            c.qc3_batches.clear();
            const std::uint32_t t0 = c.now;
            CHECK(e.set_target(target, true) == Fail::None);
            c.run(e, 4000 + phase);
            CHECK(!c.qc3_batches.empty());
            if (c.qc3_batches.empty()) return;
            CHECK(c.qc3_batches[0].t - t0 <= 2);
            CHECK(c.qc3_batches[0].pending == 0);
            for (std::size_t i = 1; i < c.qc3_batches.size(); ++i) CHECK(c.qc3_batches[i].t - c.qc3_batches[i - 1].t >= 20);
        }
    }
    unsigned out = 0, moved = 0;   // the latest first pulse over the phases of the poll
    for (std::uint32_t phase = 0; phase < 20; ++phase) {
        for (const bool pulse : {true, false}) {
            FakeCharger c; c.qc3_delay_ms = 20; c.slew_mv_per_s = 20000;
            Engine e(c);
            CHECK(e.start(Proto::Qc3, 6400, true) == Fail::None);
            c.run(e, 6000);
            CHECK(e.state() == State::Active);
            c.qc3_batches.clear();
            if (pulse) { CHECK(e.set_target(9000, true) == Fail::None); c.run(e, 45 + phase); }   // the climb is under way
            else { c.vbus = c.vbus_pending = c.vbus_mv() + 100; c.run(e, 40 + phase); CHECK(e.state() == State::Active && !e.qc3_still()); }
            const std::size_t had = c.qc3_batches.size();
            const std::uint32_t t0 = c.now, last = had ? c.qc3_batches.back().t : 0;
            CHECK(e.set_target(12000, true) == Fail::None);
            c.run(e, 1000);
            CHECK(c.qc3_batches.size() > had);
            if (c.qc3_batches.size() <= had) return;
            const std::uint32_t t = c.qc3_batches[had].t;
            if (pulse) { CHECK(t - last >= 20); out = std::max(out, unsigned(t - t0)); }
            else moved = std::max(moved, unsigned(t - t0));
        }
    }
    CHECK(out > 2); CHECK(moved > 2);
}

// Open-loop bound: a level the expected pulse count cannot explain aborts the row.
static void qc3_open_loop_bound_aborts_a_runaway() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
    c.run(e, 8000);
    CHECK(e.state() == State::Active);
    c.vbus = c.vbus_pending = 9500;   // the output jumps without any pulse (still inside the 110 % guard)
    c.apply_at = 0;
    c.run(e, 50);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Overvoltage);
}

// QC3+ that never leaves 5 V: no QC3+ response, reported as such (not an overvoltage and not a timeout).
static void qc3plus_without_response_is_no_response() {
    FakeCharger c; c.plus_step_mv = 0;
    Engine e(c);
    CHECK(e.start(Proto::Qc3Plus, 9000, true) == Fail::None);
    c.run(e, 12000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoResponse);
    CHECK(c.vbus_mv() <= 5100);
}

// The dead batches: the first waits the full 500 ms, the later ones 300 ms while VBUS sits within 15 mV of the entry level; three batches of
// 10 pulses decide it. A move of 15 mV gives the 500 ms back, and a charger that starts to slew 200 ms after its pulses is heard.
static void qc3plus_dead_batches_wait_shorter_after_the_first() {
    for (const int drift : {0, 20}) {
        FakeCharger c; c.plus_step_mv = 0;
        Engine e(c);
        CHECK(e.start(Proto::Qc3Plus, 9000, true) == Fail::None);
        for (int n = 0; n < 12000 && e.state() == State::Negotiating; ++n) {
            if (c.qc3_batches.size() == 2) c.vbus = c.vbus_pending = 5000 + drift;
            c.run(e, 1);
        }
        CHECK(e.fail() == Fail::NoResponse);
        CHECK(c.qc3_batches.size() == 3);
        for (const auto& b : c.qc3_batches) CHECK(b.n == 10);
        for (std::size_t i = 1; i < c.qc3_batches.size(); ++i) {
            const auto gap = c.qc3_batches[i].t - c.qc3_batches[i - 1].t;
            const std::uint32_t want = i == 1 || drift ? 500 : 300;
            CHECK(gap >= want && gap <= want + 60);
        }
    }
    FakeCharger c; c.plus_step_mv = 0; c.qc3_delay_ms = 200; c.slew_mv_per_s = 1000;
    Engine e(c);
    CHECK(e.start(Proto::Qc3Plus, 9000, true) == Fail::None);
    for (int n = 0; n < 12000 && e.state() == State::Negotiating; ++n) {
        if (c.qc3_batches.size() == 2) c.plus_step_mv = 20;   // it answers from the third batch on, late
        c.run(e, 1);
    }
    CHECK(e.state() == State::Active && std::abs(c.vbus_mv() - 9000) <= 300);
}

// The 5 V row of a continuous-mode unit (REMAX 10K USB-A, 2026-11-08): the bank idles at 5.176 V, 26 mV over the +150 mV pass band,
// and ignores the one down pulse the loop sends. The loop used to send that pulse every 500 ms for the whole 12 s row and end it
// as a timeout at 5.175 V. A level inside the vSafe5V window that did not follow the pulse is the 5 V level this row asks for.
static void qc3_5v_inside_vsafe5_that_ignores_the_pulse_is_done() {
    for (const Proto p : {Proto::Qc3, Proto::Qc3Plus}) {
        FakeCharger c; c.qc3_step_mv = 0; c.plus_step_mv = 0; c.rest_mv = c.vbus = c.vbus_pending = 5176;
        Engine e(c);
        CHECK(e.start(p, 5000, true) == Fail::None);
        c.run(e, 6000);
        CHECK(e.state() == State::Active);
        CHECK(c.qc3_batches.size() <= 1);   // the loop does not keep pulsing a charger that does not answer
        CHECK(c.vbus_mv() == 5176);
    }
}

// A charger that does follow the pulse still gets its 5 V row corrected into the pass band: the exemption is only for a
// level the pulses cannot move.
static void qc3_5v_above_the_band_is_stepped_down_when_the_charger_answers() {
    FakeCharger c; c.rest_mv = c.vbus = c.vbus_pending = 5300;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 5000, true) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() >= 4700 && c.vbus_mv() <= 5150);
}

// Outside the vSafe5V window nothing is "at 5 V": a silent charger that sits at 5.6 V keeps timing out.
static void qc3_5v_outside_vsafe5_that_ignores_the_pulse_still_times_out() {
    FakeCharger c; c.qc3_step_mv = 0; c.rest_mv = c.vbus = c.vbus_pending = 5600;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 5000, true) == Fail::None);
    c.run(e, 20000);
    CHECK(e.state() == State::Failed);
}

// QC3 plain keeps the timeout for a charger whose pulses do nothing.
static void qc3_without_response_keeps_the_timeout() {
    FakeCharger c; c.qc3_step_mv = 0;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
    c.run(e, 15000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoBand);
}

// A QC3 charger with a floor above 3.6 V (OnePlus 120W, 2026-12-15): asked 3.6 V from 9 V, it stops at 5.025 V and every later down
// batch moves nothing. The engine names the floor, holds the session Active there, restores the step learned before the floor batch,
// and a retarget up from the floor climbs as usual.
static void qc3_floor_above_target_is_held_active() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Active && e.qc3_floor_mv() == 0);
    c.floor_mv = 5025;
    CHECK(e.set_target(3600, true) == Fail::None);
    c.run(e, 4000);
    CHECK(e.state() == State::Active);
    CHECK(e.qc3_floor_mv() >= 5000 && e.qc3_floor_mv() <= 5050);
    const std::size_t batches = c.qc3_batches.size();
    c.run(e, 3000);
    CHECK(c.qc3_batches.size() == batches);   // no pulse at the floor once it is known
    CHECK(e.state() == State::Active);
    CHECK(e.set_target(7000, true) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() >= 6700 && c.vbus_mv() <= 7150);
}
// Huawei 100W, no load (hardware 2026-12-17): the output stops at ~4.0 V, compresses on the way there (learnt steps 214 -> 118 -> 76
// -> 50 mV) and wanders +-10 mV, while its setpoint keeps counting down pulses. The deep QC3 sweep sent 88 down pulses from 9 V (27
// reach 3.6 V), named the floor with a 50 mV step and then sent single up pulses, each waiting for a 500 ms still window the wander
// kept breaking: 4 pulses in 12 s, "voltage not reached" at 4.2 V. The fake has the floor, a compressing knee, the wander and a slow
// no-load decay; the wander alone keeps the old loop from naming the floor. The floor is named, down pulses stay within the QC3
// minimum plus the floor's proof, and the climb off the floor reaches every 200 mV level of a sweep.
static void qc3_climbs_off_a_soft_floor() {
    for (const std::uint32_t seed : {1u, 2u, 3u, 4u, 5u}) for (const int slew : {0, 3000, 1500}) {
        FakeCharger c; c.qc3_step_mv = 213; c.out_floor_mv = 4013; c.out_knee_mv = 800; c.noise_mv = 12; c.noise_seed = seed;
        c.down_slew_mv_per_s = slew;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
        c.run(e, 6000);
        CHECK(e.state() == State::Active);
        const int down0 = c.pulses_down;
        CHECK(e.set_target(3600, true) == Fail::None);
        c.run(e, 10000);
        CHECK(e.state() == State::Active && e.qc3_floor_mv() >= 3950 && e.qc3_floor_mv() <= 4100);
        if (c.pulses_down - down0 > 27 + 3) std::printf("  soft floor seed=%u slew=%d: %d down pulses\n", seed, slew, c.pulses_down - down0);
        CHECK(c.pulses_down - down0 <= 27 + 3);   // (9 V - 3.6 V) / 200 mV, plus the floor's three
        for (int mv = 4000; mv <= 5600; mv += 200) {
            CHECK(e.set_target(mv, true) == Fail::None);
            int t = 0;
            for (; t < 12000 && e.state() == State::Negotiating; t++) c.run(e, 1);
            const int out = c.shaped(c.vbus);   // the output, without the reading's wander
            const bool in = out >= mv - k2::qc::kBandBelowMv - c.noise_mv && out <= mv + k2::qc::kBandAboveMv;   // one noisy reading may close it
            if (e.state() != State::Active || !in)
                std::printf("  soft floor seed=%u target=%d: state=%d fail=%d vbus=%d after %d ms\n", seed, mv, int(e.state()), int(e.fail()), out, t);
            CHECK(e.state() == State::Active);
            CHECK(in || mv < 4013 - k2::qc::kBandBelowMv);
            if (e.state() != State::Active) break;
            c.run(e, 500);
        }
    }
}
// A charger without a floor goes down to 3.6 V as before: no floor is named.
static void qc3_without_floor_reaches_3v6() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
    c.run(e, 6000);
    CHECK(e.set_target(3600, true) == Fail::None);
    c.run(e, 8000);
    CHECK(e.state() == State::Active && e.qc3_floor_mv() == 0);
    CHECK(c.vbus_mv() >= 3300 && c.vbus_mv() <= 3750);
}
// Huawei 100W (2026-12-17): fast down batches move VBUS by only about half the pulses sent. A charger that reaches 3.6 V that way
// gets there, with no floor named, however many pulses it takes.
static void qc3_lossy_down_pulses_reach_3v6_without_a_floor() {
    for (const int drop : {2, 3}) {
        FakeCharger c; c.qc3_step_mv = 213; c.down_drop_every = drop;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
        c.run(e, 6000);
        CHECK(e.set_target(3600, true) == Fail::None);
        c.run(e, 12000);
        if (e.qc3_floor_mv()) std::printf("  lossy down drop=%d: floor %d vbus=%d\n", drop, e.qc3_floor_mv(), c.vbus_mv());
        CHECK(e.state() == State::Active && e.qc3_floor_mv() == 0);
        CHECK(c.vbus_mv() >= 3300 && c.vbus_mv() <= 3900);
    }
}
// pattern qc3-slow-fall-cut (OnePlus 120W USB-A, 2026-12-29, no load): the output falls ~4.3 V/s, the 12 -> 5 V row's down batches
// ran 4 V ahead of it and the charger cut VBUS. The pulses wait for VBUS: never more than 2 V unarrived, so nothing is cut.
static int down_ms(FakeCharger& c, Engine& e, int from_mv, int to_mv) {   // ms from the retarget to the end of Negotiating
    CHECK(e.start(Proto::Qc3, from_mv, true) == Fail::None);
    c.run(e, 8000);
    CHECK(e.state() == State::Active);
    c.qc3_batches.clear();
    CHECK(e.set_target(to_mv, true) == Fail::None);
    int t = 0;
    for (; t < 15000 && e.state() == State::Negotiating; t++) c.run(e, 1);
    return t;
}
static int worst_lead_mv(const FakeCharger& c) {   // the unarrived part after each down batch, as the engine counts it
    int worst = 0;
    for (const auto& b : c.qc3_batches)
        if (b.n < 0) worst = std::max(worst, -(b.pending + b.n * b.step));
    return worst;
}
static void qc3_slow_fall_is_not_outrun() {
    for (const int from : {9000, 12000}) {
        FakeCharger c; c.qc3_step_mv = 200; c.fall_mv_per_s = 4300; c.cut_lead_mv = 2500;
        Engine e(c);
        const int t = down_ms(c, e, from, 5000);
        if (c.own_cuts) std::printf("  slow fall from %d: cut after %d ms, lead %d mV\n", from, t, worst_lead_mv(c));
        CHECK(c.own_cuts == 0);
        CHECK(e.state() == State::Active && e.qc3_floor_mv() == 0);
        CHECK(c.vbus_mv() >= 4700 && c.vbus_mv() <= 5300);
        CHECK(worst_lead_mv(c) <= 2000);
        CHECK(t < 3000);   // 7 V at 4.3 V/s is 1.6 s
    }
}
// The same output with half of the down pulses lost (Huawei 100W): the pending that never arrives is cleared by the still wait
// and the ramp goes on down to 3.6 V, inside the transition window, with no floor named.
static void qc3_slow_fall_with_lossy_pulses_reaches_3v6() {
    for (const int drop : {2, 3}) {
        FakeCharger c; c.qc3_step_mv = 213; c.down_drop_every = drop; c.fall_mv_per_s = 4300; c.cut_lead_mv = 2500;
        Engine e(c);
        const int t = down_ms(c, e, 9000, 3600);
        CHECK(c.own_cuts == 0);
        CHECK(e.state() == State::Active && e.qc3_floor_mv() == 0);
        CHECK(c.vbus_mv() >= 3300 && c.vbus_mv() <= 3900);
        CHECK(t < 12000);
    }
}
// An output that keeps up is paced by nothing: the same pulses, the same time.
static void qc3_fast_fall_is_not_paced() {
    for (const int fall : {0, 14000}) {   // the fake's own instant output, and an active discharge as on that brick's USB-C port
        FakeCharger c; c.qc3_step_mv = 200; c.fall_mv_per_s = fall; c.cut_lead_mv = fall ? 2500 : 0;
        Engine e(c);
        const int t = down_ms(c, e, 12000, 5000);
        CHECK(e.state() == State::Active);
        CHECK(c.pulses_down == 35);   // this one and the time are those of the unpaced loop
        CHECK(t == (fall ? 781 : 621));   // without the wait for the poll at the ask, 9 ms in this phase
    }
}
// QC3+ keeps its own rule (user 2026-12-15, Q2 a): no floor is named in a QC3+ session.
static void qc3plus_names_no_floor() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3Plus, 9000, true) == Fail::None);
    c.run(e, 8000);
    c.floor_mv = 5025;
    CHECK(e.set_target(3600, true) == Fail::None);
    c.run(e, 8000);
    CHECK(e.qc3_floor_mv() == 0);
}

// QC3+ approaches in smaller batches: the last batch before the target is at most the 10 pulse tail.
static void qc3plus_batches_shrink_near_the_target() {
    FakeCharger c; c.qc3_delay_ms = 200; c.slew_mv_per_s = 1000;
    Engine e(c);
    CHECK(e.start(Proto::Qc3Plus, 9000, true) == Fail::None);
    c.run(e, 30000);
    CHECK(e.state() == State::Active);
    int far_max = 0, near_max = 0;
    for (const auto& b : c.qc3_batches) {
        const int mag = b.n < 0 ? -b.n : b.n;
        if (b.vbus < 9000 - 1500) far_max = std::max(far_max, mag);
        else near_max = std::max(near_max, mag);
    }
    CHECK(far_max == 50);
    CHECK(near_max <= 50);
    CHECK(c.qc3_batches.back().n <= 10 && c.qc3_batches.back().n >= -10);
}

static void qc3_deadband_never_swallows_a_suite_miss() {
    // A learned 425 mV step must not widen the dead band past the suite's +-300 mV pass band.
    CHECK(k2::qc::pulses_for(k2::qc::Mode::Qc3, -350, 600) != 0);
    CHECK(k2::qc::pulses_for(k2::qc::Mode::Qc3, 350, 600) != 0);
    CHECK(k2::qc::pulses_for(k2::qc::Mode::Qc3, -100, 200) == 0);
}

static void qc3plus_walk() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3Plus, 9000, true) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() >= 8860 && c.vbus_mv() <= 8940);   // aims at target - 100 mV, 20 mV granularity
    CHECK(c.pulses_up >= 190);
}

// A charger that answers QC3+ pulses with QC3-sized steps (hardware 2026-11-08: a power bank moved ~180 mV per 40 us pulse)
// does not do QC3+: the first batch measures the step, the session ends as "no response" (the runner shows a neutral
// "no QC3+"), VBUS is never ramped on and never reaches an overvoltage.
static void qc3plus_coarse_step_is_no_qc3plus() {
    for (const int step : {120, 180, 200}) {
        FakeCharger c; c.plus_step_mv = step; c.qc3_delay_ms = 100; c.slew_mv_per_s = 1000; c.qc3_max_mv = 20000;
        Engine e(c);
        CHECK(e.start(Proto::Qc3Plus, 12000, true) == Fail::None);
        int worst = 0;
        for (int i = 0; i < 20000 && e.state() != State::Failed; i++) { c.run(e, 1); worst = std::max(worst, c.vbus); }
        CHECK(e.state() == State::Failed && e.fail() == Fail::NoResponse);
        CHECK(worst <= 5000 + 10 * step + 100);   // the probe batch (10 pulses) is all that was ever sent
        CHECK(c.pulses_up <= 10);
        CHECK(c.coarse_logged == 1 && c.coarse_step > 100 && c.coarse_step <= step + 20);
    }
}

// True QC3+ pulses (20 mV, up to 40 mV on a slow charger) ramp 9 V -> 12 V and settle inside the pass band.
static void qc3plus_fine_step_ramps_9_to_12() {
    for (const int step : {20, 40}) {
        FakeCharger c; c.plus_step_mv = step; c.qc3_delay_ms = 200; c.slew_mv_per_s = 1000;
        Engine e(c);
        CHECK(e.start(Proto::Qc3Plus, 9000, true) == Fail::None);
        c.run(e, 15000);
        CHECK(e.state() == State::Active);
        CHECK(e.set_target(12000, true) == Fail::None);
        int worst = 0;
        for (int i = 0; i < 20000 && e.state() != State::Failed; i++) { c.run(e, 1); worst = std::max(worst, c.vbus); }
        CHECK(e.state() == State::Active);
        CHECK(c.vbus_mv() >= 11700 && c.vbus_mv() <= 12150);
        CHECK(worst <= 12150);
    }
}

// Huawei 100W USB-C (hardware 2026-12-17; the Xiaomi 20K bank looks the same): QC3+ pulses move the output in whole ~213 mV
// steps, one per short burst and two to four per 50-pulse batch, whatever the pulse count. A long batch then reads as 5-13 mV a
// pulse; learnt, that step asked for 335 pulses where ~200 reach 9 V and ran past the open-loop bound (9.29 V on a 9 V target,
// 12.2 V on 12 V). The loop keeps the nominal step as its floor: 5 -> 9 -> 12 V lands inside the band, fresh or joined from QC3.
static int burst_stepping_bad(int burst_us, int delay, bool join, int seeds) {
    int bad = 0;
    for (int seed = 1; seed <= seeds; seed++) {
        FakeCharger c; c.plus_quantum_mv = 213; c.plus_burst_us = burst_us; c.plus_seed = std::uint32_t(seed);
        c.qc3_delay_ms = delay; c.slew_mv_per_s = 30000; c.qc3_step_mv = 213;
        Engine e(c);
        if (e.start(join ? Proto::Qc3 : Proto::Qc3Plus, 5000, true) != Fail::None) return -1;
        c.run(e, 4000);
        if (join && (e.state() != State::Active || e.join_qc3(Proto::Qc3Plus, 5000) != Fail::None)) { bad++; continue; }
        if (join) c.run(e, 1000);
        for (const int target : {9000, 12000}) {
            if (e.state() != State::Active || e.set_target(target, true) != Fail::None) { bad++; break; }
            int worst = 0;
            for (int i = 0; i < 15000 && e.state() == State::Negotiating; i++) { c.run(e, 1); worst = std::max(worst, c.vbus); }
            c.run(e, 500);
            if (e.state() != State::Active || worst > target + k2::qc::kBandAboveMv || !k2::qc::in_pass_band(c.vbus_mv(), target)) {
                std::printf("  burst=%d delay=%d join=%d seed=%d target=%d: state=%d fail=%d worst=%d end=%d\n", burst_us, delay, join,
                            seed, target, int(e.state()), int(e.fail()), worst, c.vbus_mv());
                bad++;
                break;
            }
        }
        // up only (no down batch): the up check alone names the ~213 mV steps (Q1, user 2026-12-17)
        if (e.state() == State::Active && (e.plus_coarse_mv() < 150 || e.plus_coarse_mv() > 700)) {
            std::printf("  burst=%d delay=%d join=%d seed=%d: coarse %d mV\n", burst_us, delay, join, seed, e.plus_coarse_mv());
            bad++;
        }
    }
    return bad;
}
// The charger's levels sit at entry + k x 213 mV, so where the target falls between two of them depends on the entry: sweep it.
static int burst_phase_bad(int base, bool join, int seeds) {
    int bad = 0;
    for (int seed = 1; seed <= seeds; seed++) {
        FakeCharger c; c.plus_quantum_mv = 213; c.plus_burst_us = 1500; c.plus_seed = std::uint32_t(seed);
        c.qc3_delay_ms = 30; c.slew_mv_per_s = 30000; c.qc3_step_mv = 213;
        Engine e(c);
        if (e.start(join ? Proto::Qc3 : Proto::Qc3Plus, 5000, true) != Fail::None) return -1;
        c.run(e, 4000);
        if (join && (e.state() != State::Active || e.join_qc3(Proto::Qc3Plus, 5000) != Fail::None)) { bad++; continue; }
        c.vbus = c.vbus_pending = base;
        c.run(e, 1000);
        for (const int target : {9000, 12000}) {
            if (e.state() != State::Active || e.set_target(target, true) != Fail::None) { bad++; break; }
            int worst = 0;
            for (int i = 0; i < 15000 && e.state() == State::Negotiating; i++) { c.run(e, 1); worst = std::max(worst, c.vbus); }
            c.run(e, 500);
            if (e.state() != State::Active || worst > target + k2::qc::kBandAboveMv || !k2::qc::in_pass_band(c.vbus_mv(), target)) {
                std::printf("  phase base=%d join=%d seed=%d target=%d: state=%d fail=%d worst=%d end=%d\n", base, join, seed, target,
                            int(e.state()), int(e.fail()), worst, c.vbus_mv());
                bad++;
                break;
            }
        }
    }
    return bad;
}
// Huawei 100W USB-A (2026-12-17): QC3+ up moves ~213 mV per burst, down ~213 mV per pulse (11 down pulses took 5.16 V to its
// 4.0 V floor), so a down batch sized by the up-learnt 21 mV step (147 pulses for 9 -> 5 V) lands on the floor, the setpoint
// far below it, and 5 V was missed. 5 -> 9 -> 12 -> 9 -> 5 V must each settle in band, never past the open-loop bound.
static int asym_plus_bad(int seeds, bool log, int drop = 0) {
    int bad = 0;
    for (int seed = 1; seed <= seeds; seed++) {
        FakeCharger c; c.plus_quantum_mv = 213; c.plus_burst_us = 1500; c.plus_seed = std::uint32_t(seed); c.plus_step_mv = 213;
        c.qc3_delay_ms = 30; c.slew_mv_per_s = 30000; c.qc3_step_mv = 213; c.out_floor_mv = 4000; c.out_knee_mv = 800;
        c.down_drop_every = drop;
        Engine e(c);
        if (e.start(Proto::Qc3Plus, 5000, true) != Fail::None) return -1;
        c.run(e, 4000);
        for (const int target : {9000, 12000, 9000, 5600, 5000}) {
            const bool up = target > c.vbus_mv();
            if (e.state() != State::Active || e.set_target(target, true) != Fail::None) { bad++; break; }
            int worst = 0, lowest = 99999;
            for (int i = 0; i < 15000 && e.state() == State::Negotiating; i++) {
                c.run(e, 1);
                worst = std::max(worst, c.vbus_mv());
                lowest = std::min(lowest, c.vbus_mv());
            }
            c.run(e, 500);
            if (target == 5000 && (e.plus_coarse_mv() < 100 || e.plus_coarse_mv() > 260)) {   // 100: half of a fast down batch lost
                if (log) std::printf("  asym drop=%d seed=%d: coarse %d mV\n", drop, seed, e.plus_coarse_mv());
                bad++;
                break;
            }
            // down: never more than one QC3-sized pulse under the band (the old loop sank 9 V onto the 4.0 V floor)
            if (e.state() != State::Active || (up && worst > target + k2::qc::kBandAboveMv) ||
                (!up && lowest < target - k2::qc::kBandBelowMv - 213) || !k2::qc::in_pass_band(c.vbus_mv(), target)) {
                if (log) std::printf("  asym drop=%d seed=%d target=%d: state=%d fail=%d worst=%d lowest=%d end=%d\n", drop, seed, target, int(e.state()),
                                     int(e.fail()), worst, lowest, c.vbus_mv());
                bad++;
                break;
            }
        }
    }
    return bad;
}
// ... and the same when the charger misses some of a fast down batch (its QC3 descent moved about half the pulses).
static void qc3plus_down_steps_learnt_on_their_own() {
    for (const int drop : {0, 2, 3}) CHECK(asym_plus_bad(20, true, drop) == 0);
}
// A plain 20 mV QC3+ charger still comes down 12 -> 5 V well inside the 12 s window with the small first down batch.
static void qc3plus_plain_descent_time() {
    FakeCharger c; c.qc3_max_mv = 12000;
    Engine e(c);
    CHECK(e.start(Proto::Qc3Plus, 12000, true) == Fail::None);
    c.run(e, 8000);
    CHECK(e.state() == State::Active);
    CHECK(e.set_target(5000, true) == Fail::None);
    const std::uint32_t t0 = c.now;
    for (int i = 0; i < 15000 && e.state() == State::Negotiating; i++) c.run(e, 1);
    std::printf("  qc3+ plain 12 -> 5 V: %u ms, state=%d vbus=%d\n", c.now - t0, int(e.state()), c.vbus_mv());
    CHECK(e.state() == State::Active && c.now - t0 <= 6000);
}
static void qc3plus_burst_stepping_charger_is_not_overdriven() {
    for (int base = 4900; base <= 5140; base += 20)
        for (const bool join : {false, true}) CHECK(burst_phase_bad(base, join, 10) == 0);
    for (const int burst_us : {1000, 1500, 2000})
        for (const int delay : {30, 60})
            for (const bool join : {false, true}) CHECK(burst_stepping_bad(burst_us, delay, join, 40) == 0);
}

// A real overvoltage on a QC3+ session still aborts: past the 110 % guard, and past what the pulses sent can explain.
static void qc3plus_real_overvoltage_still_aborts() {
    for (const int jump : {9500, 14000}) {
        FakeCharger c; c.qc3_max_mv = 20000;
        Engine e(c);
        CHECK(e.start(Proto::Qc3Plus, 9000, true) == Fail::None);
        c.run(e, 8000);
        CHECK(e.state() == State::Active);
        c.vbus = c.vbus_pending = jump;   // the output jumps without any pulse
        c.apply_at = 0;
        c.run(e, 50);
        CHECK(e.state() == State::Failed && e.fail() == Fail::Overvoltage);
    }
}

static void afc_9v_and_12v() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Afc, 9000, false) == Fail::NeedConfirm);
    CHECK(e.start(Proto::Afc, 5000, true) == Fail::Unsupported);
    CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() == 9000);
    CHECK(c.sent.size() == 3 && c.sent[0] == 0x46 && c.sent[2] == 0x46);
    CHECK(c.dp == Drive::V0p6);
    CHECK(e.set_target(12000, false) == Fail::NeedConfirm);
    CHECK(e.set_target(12000, true) == Fail::None);
    c.run(e, 500);
    CHECK(e.state() == State::Active && c.vbus_mv() == 12000);
    CHECK(c.sent.size() == 6 && c.sent[3] == 0x79);
}

static void afc_no_answer_fails() {
    FakeCharger c;
    c.afc_ok = false;
    Engine e(c);
    CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported);   // no ping answered: not an AFC charger
    CHECK(c.resets >= 1);
}

// Pattern qc-follows-ping-level: a source that never answers the first AFC exchange gets one retry after the lines sat low for at
// least 100 ms, then the session ends; it does not run three sends on top of three wire attempts each.
static void afc_ends_on_the_first_unanswered_exchange() {
    FakeCharger c;
    c.afc_ok = false;
    Engine e(c);
    CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported);
    CHECK(c.xfer_times.size() == 2);
    CHECK(c.xfer_times.size() == 2 && c.xfer_times[1] - c.xfer_times[0] >= 100);
    CHECK(c.afc_log.size() == 2);
    for (const auto& l : c.afc_log) CHECK(l.tx == 0x46 && l.rx < 0);   // nothing heard: no reply byte
    CHECK(c.resets >= 1);
}

// One lost exchange is not the end: the retry that gets a slave ping starts the normal three sends, and every exchange is logged
// with the byte sent, the byte heard and VBUS.
static void afc_retry_after_a_missed_ping_goes_on() {
    FakeCharger c;
    c.afc_fail_first = 1;
    Engine e(c);
    CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
    c.run(e, 2000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 9000);
    CHECK(c.xfer_times.size() == 4);   // the miss, then the three sends
    CHECK(c.afc_log.size() == 4);
    CHECK(c.afc_log.size() == 4 && c.afc_log[0].rx < 0 && c.afc_log[1].rx == 0 && c.afc_log[1].tx == 0x46);
    CHECK(c.afc_log.size() == 4 && c.afc_log[0].vbus > 0 && c.afc_log[3].n == 4);   // n counts the exchanges of the session from 1
    // an answered first exchange is followed by three plain sends, no retry
    FakeCharger d;
    Engine f(d);
    CHECK(f.start(Proto::Afc, 12000, true) == Fail::None);
    d.run(f, 2000);
    CHECK(f.state() == State::Active && d.xfer_times.size() == 3 && d.afc_log.size() == 3);
}

// Pattern afc-dcp-short-open (TOPADRE USB-A, hardware 2026-11-16): the port holds its BC1.2 short closed for about 1.25 s after D+ went
// to 0.6 V and answers nothing meanwhile. The first ping waits for the short to open (D- released while it waits, as in the HVDCP
// handshake FCP uses on that port); every session repeats the wait.
static void afc_waits_for_the_dcp_short_to_open() {
    FakeCharger c;
    c.afc_needs_open = true;
    Engine e(c);
    for (int round = 0; round < 2; ++round) {
        c.xfer_times.clear();
        c.afc_log.clear();
        const std::uint32_t t0 = c.now;
        CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
        c.run(e, 3000);
        CHECK(e.state() == State::Active && c.vbus_mv() == 9000);
        CHECK(c.xfer_times.size() == 3);   // no miss, no retry: the first ping already found the short open
        CHECK(!c.xfer_times.empty() && c.xfer_times[0] >= t0 + 1250 && c.xfer_times[0] <= t0 + 1400);
        CHECK(!c.afc_log.empty() && c.afc_log[0].rx == 0);
        CHECK(!c.dm_log.empty() && c.dm_log[0] == Drive::HiZ && c.dm == Drive::V0);   // released while it waited, low for the ping
        e.stop();
        c.run(e, 3000);
    }
}

// A short that never opens (a DCP-only port) does not hold the row for good: the ping goes out at 2 s, the usual two exchanges end
// the session as unsupported.
static void afc_stops_waiting_for_a_short_that_never_opens() {
    FakeCharger c;
    c.afc_needs_open = true;
    c.hvdcp = false;   // the short never opens
    Engine e(c);
    CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
    c.run(e, 3000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported);
    CHECK(c.xfer_times.size() == 2);
    CHECK(c.xfer_times.size() == 2 && c.xfer_times[0] >= 2000 && c.xfer_times[0] <= 2100);
}

// No short at all (D- released reads 0 V): the 500 ms settle of before, nothing longer.
static void afc_without_a_short_pings_after_the_settle() {
    FakeCharger c;
    c.dm_fixed_mv = 0;
    Engine e(c);
    CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
    c.run(e, 1000);
    CHECK(e.state() == State::Active);
    CHECK(!c.xfer_times.empty() && c.xfer_times[0] >= 500 && c.xfer_times[0] <= 600);
}

static FakeCharger* fcp_charger(FakeCharger& c) {
    c.accp_charger = true;
    c.regs[accp::kRegFcpCaps] = 1;
    return &c;
}

static void fcp_9v() {
    FakeCharger c;
    fcp_charger(c);
    Engine e(c);
    CHECK(e.start(Proto::Fcp, 9000, false) == Fail::NeedConfirm);
    CHECK(e.start(Proto::Fcp, 10000, true) == Fail::Unsupported);
    CHECK(e.start(Proto::Fcp, 9000, true) == Fail::None);
    c.run(e, 3500);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() == 9000);
    // register sequence: read 0x21, write 0x2C=90, 0x2D=20, 0x2B=1
    CHECK(!c.reads.empty() && c.reads[0] == 0x21);
    CHECK(c.writes.size() == 3);
    CHECK((c.writes[0] == W{0x2C, 90}));
    CHECK((c.writes[1] == W{0x2D, 20}));
    CHECK((c.writes[2] == W{0x2B, 1}));
    CHECK(e.set_target(12000, true) == Fail::None);
    c.run(e, 600);
    CHECK(e.state() == State::Active && c.vbus_mv() == 12000);
    // The retarget of a live session does not read the caps register again (the charger-test FCP 9 / 12 V rows rely on it).
    int caps_reads = 0;
    for (const auto r : c.reads) caps_reads += r == accp::kRegFcpCaps;
    CHECK(caps_reads == 1);
    CHECK((c.writes.back() == W{0x2B, 1}));
}

// Real Huawei FCP charger (no-name 30 W, HW 2026-11-03): it answers 0x21/0x2C/0x2B but refuses the 0x2D
// current write with a NACK; the voltage still switches. A refused current write must not end the session.
static void fcp_current_register_refused_still_switches() {
    FakeCharger c;
    fcp_charger(c);
    c.nack_write[accp::kRegFcpIout] = true;
    Engine e(c);
    CHECK(e.start(Proto::Fcp, 9000, true) == Fail::None);
    c.run(e, 3500);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() == 9000);
}

static void fcp_without_caps_fails() {
    FakeCharger c;
    fcp_charger(c);
    c.regs[accp::kRegFcpCaps] = 0;
    Engine e(c);
    e.start(Proto::Fcp, 9000, true);
    c.run(e, 3500);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported);
    CHECK(c.writes.empty());   // nothing was committed to a charger without FCP caps
    CHECK(c.resets >= 1);
}

static void scp_flow() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x10;
    Engine e(c);
    CHECK(e.start(Proto::Scp, 9000, false) == Fail::NeedConfirm);
    CHECK(e.start(Proto::Scp, 9000, true) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Active);
    CHECK(c.vbus_mv() == 9000);
    CHECK(c.regs[0xA0] == 0xC0 && c.regs[0xA1] == 0x06);
    CHECK(c.regs[0xB2] == accp::hi8(3500) && c.regs[0xB3] == accp::lo8(3500));
    // keep-alive: the charger watchdog (500 ms) never expires while the engine runs
    c.run(e, 3000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 9000);
    CHECK(e.adapter_mv() >= 8900 && e.adapter_mv() <= 9100);
    CHECK(e.set_target(7000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active && c.vbus_mv() == 7000);
}

// The adapter stops answering during the keep-alive. "Source lost" only when VBUS fell below 85 % of the target;
// a 4.5 V (or any) SCP level that is still held just reports no response.
static void scp_keep_alive_loss_is_relative_to_the_target() {
    for (int held = 0; held < 2; ++held) {
        FakeCharger c;
        fcp_charger(c);
        c.scp_charger = true;
        c.regs[accp::kRegScpType0] = 0x10;
        Engine e(c);
        e.start(Proto::Scp, 9000, true);
        c.run(e, 6000);
        CHECK(e.state() == State::Active);
        c.afc_ok = false;
        c.hold_vbus = held;
        if (!held) { c.vbus = c.vbus_pending = 2000; }
        c.run(e, 2000);
        CHECK(e.state() == State::Failed);
        CHECK(e.fail() == (held ? Fail::NoResponse : Fail::SourceLost));
    }
}

// FCP -> SCP in one ACCP session (charger test, legacy-detect P11): the SCP rows join the FCP unit's live session. The output comes
// back to 5 V through FCP, then the SCP reads go out on the same wire with no D+/D- reset and no strict handshake.
static void fcp_scp_charger(FakeCharger& c) {
    fcp_charger(c);
    c.scp_charger = c.fcp_too = true;
    c.regs[accp::kRegScpType0] = 0x10;
}
static bool run_until_failed(FakeCharger& c, Engine& e, int ms) {
    for (int i = 0; i < ms && e.state() != State::Failed; i++) c.run(e, 1);
    return e.state() == State::Failed;
}
static void scp_joins_a_live_fcp_session() {
    FakeCharger c;
    fcp_scp_charger(c);
    Engine e(c);
    CHECK(e.start(Proto::Fcp, 12000, true) == Fail::None);
    c.run(e, 4000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 12000);
    const int resets = c.resets;
    const std::uint32_t t0 = c.now;
    CHECK(e.join_scp(5000, 0) == Fail::None);
    e.keep(true);   // the Runner's fc_keep after the request
    CHECK(run_until_failed(c, e, 3000));
    CHECK(e.fail() == Fail::Detected && e.held());
    CHECK(c.resets == resets);            // no D+/D- reset, no strict handshake
    CHECK(c.now - t0 < 1000);
    CHECK(c.vbus_mv() == 5000);           // back at 5 V before the detect row ends
    CHECK(e.set_target(10000, true, 0, 2250) == Fail::None);   // the next SCP row retargets the joined session
    c.run(e, 1500);
    CHECK(e.state() == State::Active && c.vbus_mv() == 10000);
}
// The charger answers FCP but not the SCP reads in that session: the join falls back to today's start (release, strict handshake),
// and the row ends as a fresh SCP session would.
static void scp_join_falls_back_to_the_strict_handshake() {
    {
        FakeCharger c;
        fcp_scp_charger(c);
        c.scp_needs_hsb = true;
        Engine e(c);
        e.start(Proto::Fcp, 12000, true);
        c.run(e, 4000);
        const int resets = c.resets;
        CHECK(e.join_scp(5000, 0) == Fail::None);
        e.keep(true);
        CHECK(run_until_failed(c, e, 8000));
        CHECK(e.fail() == Fail::Detected && e.held());
        CHECK(c.resets == resets && c.hsb_open);   // lines to 0 V for the strict handshake, which opened the session
    }
    {   // FCP only: the fallback session reads type 0 without bit 4, as a fresh start would
        FakeCharger c;
        fcp_scp_charger(c);
        c.regs[accp::kRegScpType0] = 0;
        Engine e(c);
        e.start(Proto::Fcp, 9000, true);
        c.run(e, 4000);
        CHECK(e.join_scp(5000, 0) == Fail::None);
        CHECK(run_until_failed(c, e, 8000));
        CHECK(e.fail() == Fail::Unsupported);
        CHECK(c.resets >= 1);
    }
    {   // the strict-handshake session hears nothing either: unanswered, as a fresh start would say
        FakeCharger c;
        fcp_scp_charger(c);
        c.scp_needs_hsb = true;
        Engine e(c);
        e.start(Proto::Fcp, 9000, true);
        c.run(e, 4000);
        CHECK(e.join_scp(5000, 0) == Fail::None);
        c.run(e, 30);
        c.afc_ok = false;
        CHECK(run_until_failed(c, e, 8000));
        CHECK(e.fail() == Fail::Unsupported);
    }
}
// The FH22 shape in a joined session: the 16-bit 10 V set is stored and never applied, so the readback judges it SetIgnored and the
// session stays held; the 8-bit 5 V row after it passes, as in a session of its own.
static void scp_join_keeps_the_readback_judging() {
    FakeCharger c;
    fcp_scp_charger(c);
    c.scp_set8_only = true;
    c.scp_floor_mv = 4500;
    c.hold_vbus = true;
    Engine e(c);
    e.start(Proto::Fcp, 12000, true);
    c.run(e, 4000);
    CHECK(e.join_scp(5000, 0) == Fail::None);
    e.keep(true);
    CHECK(run_until_failed(c, e, 3000));
    CHECK(e.fail() == Fail::Detected && e.held());
    CHECK(e.set_target(10000, true, 0, 2250) == Fail::None);
    e.keep(true);
    CHECK(run_until_failed(c, e, 6000));
    CHECK(e.fail() == Fail::SetIgnored && e.held());
    CHECK(e.set_target(5000, true, 0, 4500) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active && c.vbus_mv() == 5000);
}
// Huawei 100W, no load (hardware 2026-12-17): the readback keeps the set, the output stops at ~4.0 V. The deep sweep's 3.4 V point
// sat at 3.99 V for 12 s and ended on the runner's timeout with nothing measured. Now a down set below the floor ends "set not
// taken" with the session held within ~3.5 s, a lower point at that floor the same way, and the first point inside its band passes.
static void scp_down_set_below_an_output_floor_is_not_taken() {
    FakeCharger c;
    fcp_scp_charger(c);
    c.scp_out_floor_mv = 3993;
    c.hold_vbus = true;
    Engine e(c);
    e.start(Proto::Fcp, 12000, true);
    c.run(e, 4000);
    CHECK(e.join_scp(5000, 0) == Fail::None);
    e.keep(true);
    CHECK(run_until_failed(c, e, 3000));
    CHECK(e.fail() == Fail::Detected && e.held());
    CHECK(e.set_target(4500, true, 0, 3000) == Fail::None);
    e.keep(true);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    for (const int mv : {3400, 3500}) {
        CHECK(e.set_target(mv, true, 0, 3000) == Fail::None);
        e.keep(true);
        const std::uint32_t t0 = c.now;
        CHECK(run_until_failed(c, e, 6000));
        if (e.fail() != Fail::SetIgnored) std::printf("  scp floor %d: fail=%d after %u ms vbus=%d\n", mv, int(e.fail()), c.now - t0, c.vbus_mv());
        CHECK(e.fail() == Fail::SetIgnored && e.held());
        CHECK(c.now - t0 <= 3600);
    }
    CHECK(e.set_target(4000, true, 0, 3000) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active && c.vbus_mv() == 4000);
}
static void set_scp_limits(FakeCharger& c, std::uint8_t vmin, std::uint8_t vmax, std::uint8_t imax);
static FakeCharger* fh22_usba(FakeCharger& c);
// A 4.5 V set the adapter clamps to its 5 V floor (readback 5000). From 12 V or less it ends 800 ms after VBUS stopped, from 20 V, or with the
// set echoed, after the 2 s; the verdict, the named floor and the held session are the same.
static void scp_stop_above_the_target_ends_sooner_from_12v() {
    struct Case { int from, slew; bool echo; } const cases[] = {{12000, 0, false}, {12000, 14000, false}, {10000, 5000, false}, {20000, 0, false}, {20000, 14000, false}, {12000, 0, true}};
    for (const auto& k : cases) {
        FakeCharger c;
        fh22_usba(c)->scp_multi_set = true;
        if (k.from > 12000) set_scp_limits(c, 0xB2, 0xD4, 0x9E);   // 5-20 V
        if (k.echo) { c.scp_floor_mv = 0; c.scp_set8_only = false; c.scp_multi_set = false; c.scp_out_floor_mv = 5000; }
        c.hold_vbus = true;
        Engine e(c);
        e.start(Proto::Scp, 5000, true, false, 3000);
        e.keep(true);
        c.run(e, 3000);
        CHECK(e.set_target(k.from, true, -1, 2000) == Fail::None);
        c.run(e, 3000);
        CHECK(e.state() == State::Active && c.vbus_mv() == k.from);
        c.down_slew_mv_per_s = k.slew;
        const std::uint32_t t0 = c.now;
        CHECK(e.set_target(4500, true, -1, 3000) == Fail::None);
        std::uint32_t stop = 0;
        for (int n = 0; n < 6000 && e.state() == State::Negotiating; ++n) { c.run(e, 1); if (!stop && c.vbus_mv() == 5000) stop = c.now; }
        CHECK(e.state() == State::Failed && e.fail() == Fail::SetIgnored && e.held());
        const std::uint32_t after = c.now - stop;
        if (k.from > 12000 || k.echo) CHECK(c.now - t0 >= kScpNoChangeMs);
        else CHECK(after >= kScpStoppedMs && after <= kScpStoppedMs + 250);
        CHECK(c.vbus_mv() == 5000);
    }
}
// A ramp that pauses 500 ms on its way down, its readback at the pause's level: it goes on and the level passes.
static void scp_ramp_that_pauses_is_still_taken() {
    for (const int from : {12000, 9000}) for (const int pause_mv : {7000, 5000}) for (const int late : {0, 30, 60, 90}) {
        FakeCharger c;
        fh22_usba(c)->scp_multi_set = true;
        c.hold_vbus = true;
        Engine e(c);
        e.start(Proto::Scp, 5000, true, false, 3000);
        e.keep(true);
        c.run(e, 3000);
        CHECK(e.set_target(from, true, -1, 2000) == Fail::None);
        c.run(e, 3000 + late);
        CHECK(e.state() == State::Active && c.vbus_mv() == from);
        c.down_slew_mv_per_s = 14000;
        c.scp_floor_mv = pause_mv;
        CHECK(e.set_target(4500, true, -1, 3000) == Fail::None);
        for (int n = 0; n < 3000 && c.vbus_mv() != pause_mv; ++n) c.run(e, 1);
        c.run(e, 500);
        CHECK(e.state() == State::Negotiating);
        c.scp_floor_mv = 0;
        c.scp_set_mv = c.vbus_pending = 4500;
        c.run(e, 1500);
        CHECK(e.state() == State::Active && c.vbus_mv() == 4500);
    }
}
// A slow no-load descent is a ramp, not a floor: at 120 mV/s the output never holds within 50 mV for 1 s, so no "set not taken";
// at 700 mV/s it reaches the band and the level passes.
static void scp_slow_descent_is_not_a_floor() {
    for (const int slew : {120, 700}) {
        FakeCharger c;
        fcp_scp_charger(c);
        c.hold_vbus = true;
        Engine e(c);
        e.start(Proto::Fcp, 12000, true);
        c.run(e, 4000);
        CHECK(e.join_scp(12000, 0) == Fail::None);
        e.keep(true);
        c.run(e, 3000);
        c.down_slew_mv_per_s = slew;
        if (e.state() == State::Failed) { CHECK(e.set_target(12000, true, 0, 2000) == Fail::None); e.keep(true); c.run(e, 3000); }
        CHECK(e.state() == State::Active);
        CHECK(e.set_target(4500, true, 0, 2000) == Fail::None);
        e.keep(true);
        for (int i = 0; i < 14000 && e.state() == State::Negotiating; i++) c.run(e, 1);
        if (e.fail() == Fail::SetIgnored) std::printf("  scp slow descent %d mV/s: set not taken at %d\n", slew, c.vbus_mv());
        CHECK(e.fail() != Fail::SetIgnored);
        if (slew == 700) CHECK(e.state() == State::Active);
    }
}
// The join's 5 V baseline: FCP back at 5 V, then 300 ms there before the first SCP read (user 2026-12-08), from 12 V and from 5 V.
static void scp_join_waits_a_5v_baseline() {
    for (const int from : {12000, 5000}) {
        FakeCharger c;
        fcp_scp_charger(c);
        Engine e(c);
        e.start(Proto::Fcp, from, true);
        c.run(e, 4000);
        CHECK(e.state() == State::Active && c.vbus_mv() == from);
        CHECK(e.join_scp(5000, 0) == Fail::None);
        c.reads.clear();
        std::uint32_t at5 = 0, read = 0;
        for (int i = 0; i < 3000 && !read; i++) {
            c.run(e, 1);
            if (!at5 && c.vbus_mv() == 5000) at5 = c.now;
            for (const auto r : c.reads) if (r == accp::kRegScpType0) read = c.now;
        }
        CHECK(at5 != 0 && read != 0);
        CHECK(read - at5 >= 300);
        CHECK(read - at5 < 400);
    }
}
// QC3 <-> QC3+ in one HVDCP session (charger test, user 2026-12-08): QC3+ rows run in the QC3 session before the QC3 Class B rows,
// which then go on in it. No D+/D- reset, no handshake; each mode learns its own step.
static void qc3_session_takes_qc3plus_and_back() {
    FakeCharger c; c.qc3_max_mv = 20000;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 5000, true) == Fail::None);
    c.run(e, 4000);
    CHECK(e.state() == State::Active);
    const int resets = c.resets;
    CHECK(e.join_qc3(Proto::Qc3Plus, 5000) == Fail::None);
    c.run(e, 1000);
    CHECK(e.state() == State::Active && c.vbus_mv() <= 5150);
    CHECK(e.set_target(9000, true) == Fail::None);
    c.run(e, 8000);
    CHECK(e.state() == State::Active && c.vbus_mv() >= 8860 && c.vbus_mv() <= 9100);
    CHECK(e.set_target(5000, true) == Fail::None);
    c.run(e, 8000);
    CHECK(e.state() == State::Active && c.vbus_mv() <= 5150);
    const int up = c.pulses_up;
    CHECK(e.join_qc3(Proto::Qc3, 20000) == Fail::None);
    c.run(e, 12000);
    CHECK(e.state() == State::Active && c.vbus_mv() >= 19700);
    CHECK(c.pulses_up - up <= 80);   // QC3-sized pulses again (75 for 5 -> 20 V), not the 20 mV ones
    CHECK(c.resets == resets);
}
// The FH22 shape: QC3+ pulses move a QC3-only charger 200 mV each ("no QC3+"). With keep() the session is held at that end and the
// QC3 Class B row takes it back in QC3 mode; without keep() the end releases it as before and nothing can join.
static void qc3plus_no_response_holds_for_qc3b() {
    for (const bool keep : {true, false}) {
        FakeCharger c; c.plus_step_mv = 200; c.qc3_delay_ms = 100; c.slew_mv_per_s = 1000;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 5000, true) == Fail::None);
        c.run(e, 4000);
        CHECK(e.state() == State::Active);
        const int resets = c.resets;
        CHECK(e.join_qc3(Proto::Qc3Plus, 5000) == Fail::None);
        c.run(e, 1000);
        CHECK(e.state() == State::Active);
        CHECK(e.set_target(9000, true) == Fail::None);
        e.keep(keep);
        for (int i = 0; i < 20000 && e.state() != State::Failed; i++) c.run(e, 1);
        CHECK(e.state() == State::Failed && e.fail() == Fail::NoResponse);
        CHECK(e.held() == keep);
        if (!keep) { CHECK(e.join_qc3(Proto::Qc3, 20000) != Fail::None); continue; }
        CHECK(c.resets == resets);
        CHECK(e.join_qc3(Proto::Qc3, 20000) == Fail::None);
        int top = 0;
        for (int i = 0; i < 15000 && e.state() != State::Failed; i++) { c.run(e, 1); top = std::max(top, c.vbus_mv()); }
        CHECK(top >= 11900);                       // climbed to the Class A top in QC3 mode
        CHECK(e.state() == State::Failed && e.fail() == Fail::NoBand);
    }
}
// Only a live (or held) QC3 / QC3+ session changes mode.
static void qc3_join_needs_a_qc3_session() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.join_qc3(Proto::Qc3Plus, 5000) != Fail::None);
    e.start(Proto::Qc2, 9000, true);
    c.run(e, 3000);
    CHECK(e.state() == State::Active);
    CHECK(e.join_qc3(Proto::Qc3Plus, 5000) != Fail::None);
    e.stop();
    CHECK(e.join_qc3(Proto::Qc3, 5000) != Fail::None);   // QC3 joins an Active QC2 session, never an ended one
    FakeCharger d;
    Engine f(d);
    f.start(Proto::Qc3, 5000, true);
    d.run(f, 4000);
    CHECK(f.join_qc3(Proto::Qc3, 9000) != Fail::None);   // same mode: a retarget, not a join
    CHECK(f.join_qc3(Proto::Qc2, 9000) != Fail::None);
}
// QC2 -> QC3 on one handshake: the output comes back to 5 V first, no D+/D- reset, no second 1.25 s, and never the 12 V code on the way.
static void qc3_joins_a_live_qc2_session() {
    for (const int from : {5000, 9000, 12000, 20000}) {
        FakeCharger c;
        Engine e(c);
        CHECK(e.start(Proto::Qc2, from, true) == Fail::None);
        c.run(e, 3000);
        CHECK(e.state() == State::Active && c.vbus_mv() == from);
        const int resets = c.resets;
        const std::uint32_t t0 = c.now;
        c.continuous_at = 0;
        CHECK(e.join_qc3(Proto::Qc3, 5000) == Fail::None);
        CHECK(e.set_target(9000, true) == Fail::Busy);
        CHECK(c.vbus_pending == 5000);
        std::uint32_t at5 = 0;
        for (int i = 0; i < 3000 && e.state() == State::Negotiating; i++) {
            c.run(e, 1);
            if (!at5 && c.vbus_mv() == 5000) at5 = c.now;
        }
        CHECK(e.state() == State::Active);
        CHECK(c.continuous_at - at5 >= 200 && c.continuous_at - at5 <= 220);   // 200 ms of vSafe5V at D+ 0.6 V / D- 0 V
        CHECK(c.now - t0 < 700);
        CHECK(e.set_target(9000, true) == Fail::None);
        c.run(e, 5000);
        CHECK(e.state() == State::Active && c.vbus_mv() >= 8700 && c.vbus_mv() <= 9150);
        CHECK(c.resets == resets);
    }
    for (const bool holds : {true, false}) {   // Class A: 12 V held under the 20 V code joins, an output that fell away does not
        FakeCharger a;
        Engine e(a);
        CHECK(e.start(Proto::Qc2, 12000, true) == Fail::None);
        a.run(e, 3000);
        CHECK(e.set_target(20000, true) == Fail::None);
        a.vbus = a.vbus_pending = holds ? 12000 : 9000;
        a.run(e, 1);
        a.vbus = a.vbus_pending = holds ? 12000 : 9000;
        CHECK(e.state() == State::Negotiating);
        const int resets = a.resets;
        CHECK((e.join_qc3(Proto::Qc3, 5000) == Fail::None) == holds);
        if (!holds) continue;
        a.run(e, 700);
        CHECK(e.state() == State::Active && a.vbus_mv() == 5000 && a.resets == resets);
        CHECK(e.set_target(9000, true) == Fail::None);
        a.run(e, 5000);
        CHECK(e.state() == State::Active && a.vbus_mv() >= 8700 && a.vbus_mv() <= 9150);
    }
    FakeCharger c;   // a slow unloaded fall is waited out in the session
    c.qc2_delay_ms = 5000;
    Engine e(c);
    e.start(Proto::Qc2, 5000, true);
    c.run(e, 9000);
    c.vbus = 8000; c.vbus_pending = 8000; c.apply_at = 0;
    CHECK(e.set_target(9000, true) == Fail::None);
    c.vbus = c.vbus_pending = 9000;
    c.run(e, 1);
    CHECK(e.state() == State::Active);
    CHECK(e.join_qc3(Proto::Qc3, 5000) == Fail::None);
    c.run(e, 4900);
    CHECK(e.state() == State::Negotiating && c.open && !c.continuous);
    c.run(e, 1000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 5000);
}
// A charger that ignores the first pulses of the joined session (they count only after a handshake of QC3's own) gets the full one,
// 500 ms after the lines went to 0 V, before any verdict; one that ignores them there too fails as an own session does.
static void qc3_join_that_moves_nothing_gets_the_full_handshake() {
    for (const bool deaf : {false, true}) {
        FakeCharger c;
        Engine e(c);
        e.start(Proto::Qc2, 9000, true);
        c.run(e, 3000);
        c.qc3_step_mv = 0;
        CHECK(e.join_qc3(Proto::Qc3, 5000) == Fail::None);
        c.run(e, 1500);
        CHECK(e.state() == State::Active);          // 5 V sends no pulse: the QC2 handshake is its proof
        CHECK(e.set_target(9000, true) == Fail::None);
        std::uint32_t low = 0, up = 0;
        for (int i = 0; i < 3000 && !up; i++) {
            c.run(e, 1);
            if (!low && c.dp == Drive::V0 && c.dm == Drive::V0) low = c.now;
            if (low && c.dp == Drive::V0p6) up = c.now;
        }
        CHECK(low != 0 && up - low >= 500);
        CHECK(!c.open);
        if (!deaf) c.qc3_step_mv = 200;
        c.run(e, 14500);
        if (deaf) CHECK(e.state() == State::Failed && e.fail() == Fail::NoBand);
        else CHECK(e.state() == State::Active && c.vbus_mv() >= 8700 && c.vbus_mv() <= 9150);
    }
    {   // no HVDCP answer left either: "no handshake", the word a session of its own ends with
        FakeCharger c;
        Engine e(c);
        e.start(Proto::Qc2, 5000, true);
        c.run(e, 3000);
        c.qc3_step_mv = 0;
        e.join_qc3(Proto::Qc3, 9000);
        c.hvdcp = false;
        c.run(e, 6000);
        CHECK(e.state() == State::Failed && e.fail() == Fail::NoHandshake);
    }
}
// The early D+ bias: the charger's 1.25 s runs before start(), D- goes to 0 V at the drop (never 0.6 / 0.6 V), start() goes on there.
static void early_bias_runs_the_hvdcp_timer_before_the_start() {
    for (const Proto p : {Proto::Fcp, Proto::Qc2, Proto::Qc3}) for (const int ahead : {300, 1100, 1600}) {
        FakeCharger c;
        c.accp_charger = p == Proto::Fcp;
        c.regs[accp::kRegFcpCaps] = 1;
        c.dpdm_rise_mv = 0;
        Engine e(c);
        CHECK(!e.early_bias(false));
        CHECK(e.early_bias(true));
        for (int i = 0; i < ahead; i += 50) {
            CHECK(e.early_bias(false));
            c.run(e, 50);
            CHECK(e.state() == State::Idle);
            CHECK(!(c.dp == Drive::V0p6 && c.dm == Drive::V0p6));
            CHECK(!(c.open && c.dm == Drive::HiZ));
        }
        CHECK(c.open == (ahead == 1600));
        CHECK(c.vbus_mv() == 5000);
        const std::uint32_t t0 = c.now;
        CHECK(e.start(p, 5000, true) == Fail::None);
        CHECK(!e.biased());
        for (int i = 0; i < 4000 && e.state() == State::Negotiating; i++) c.run(e, 1);
        CHECK(e.state() == State::Active);
        CHECK(c.now - t0 <= 1500u - std::min(ahead, 1400) + 700u);
        CHECK(c.resets == 0);
    }
}
// AFC takes the bias over too: with the short open by the start the first ping goes at once, else at the drop, as without the bias. A short
// that never opens is pinged after the usual 2 s limit, with the bias's time in it, and one that never closed has no bias to take over.
static void early_bias_runs_the_afc_settle_before_the_start() {
    for (const int ahead : {50, 300, 600, 1100, 1600}) for (const bool opens : {true, false}) {
        FakeCharger c;
        c.afc_needs_open = true;
        c.hvdcp = opens;
        Engine e(c);
        const std::uint32_t t0 = c.now;
        CHECK(e.early_bias(true));
        for (int i = 0; i < ahead; i += 50) { CHECK(e.early_bias(false)); c.run(e, 50); }
        const std::uint32_t t1 = c.now;
        CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
        CHECK(!e.biased());
        c.run(e, 4000);
        CHECK(c.resets == (opens ? 0 : 1));
        CHECK(!c.xfer_times.empty());
        const std::uint32_t ping = c.xfer_times.empty() ? 0 : c.xfer_times[0];
        if (opens) {
            CHECK(e.state() == State::Active && c.vbus_mv() == 9000 && c.xfer_times.size() == 3);
            CHECK(ping >= t0 + 1250 && ping <= std::max(t1 + 20, t0 + 1700));
        } else {
            CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported && c.xfer_times.size() == 2);
            CHECK(ping >= t0 + 2000 && ping <= t0 + 2500);
        }
    }
    FakeCharger c; c.dm_fixed_mv = 0; Engine e(c);
    CHECK(e.early_bias(true));
    for (int i = 0; i < 1500; i += 50) { e.early_bias(false); c.run(e, 50); }
    CHECK(!e.biased());
    const std::uint32_t t1 = c.now;
    CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
    c.run(e, 1000);
    CHECK(e.state() == State::Active);
    CHECK(!c.xfer_times.empty() && c.xfer_times[0] >= t1 + 500 && c.xfer_times[0] <= t1 + 600);
}
static void early_bias_lets_go() {
    const auto biased = [](FakeCharger& c, Engine& e, int ms) {
        CHECK(e.early_bias(true));
        for (int i = 0; i < ms; i += 50) { e.early_bias(false); c.run(e, 50); }
    };
    {   // nobody asks any more
        FakeCharger c; Engine e(c);
        biased(c, e, 600);
        CHECK(e.biased());
        c.run(e, 400);
        CHECK(!e.biased() && c.resets == 1);
        CHECK(!e.early_bias(true));   // inside the re-detection hold
    }
    {   // a dip and a rise
        for (const int mv : {4600, 5600}) {
            FakeCharger c; Engine e(c);
            biased(c, e, 600);
            c.vbus = c.vbus_pending = mv;
            c.run(e, 5);
            CHECK(!e.biased() && c.resets == 1);
        }
    }
    {   // a line that is no charger's short: D- does not follow D+
        FakeCharger c; c.dm_fixed_mv = 0; Engine e(c);
        biased(c, e, 600);
        CHECK(!e.biased() && c.resets == 1);
    }
    {   // the source's own unanswered list is no contract; a Request or a load behind it is
        FakeCharger c; Engine e(c);
        c.inline_now = k2::link::Reason::PdContract; c.silent_caps = true;
        biased(c, e, 600);
        CHECK(e.biased() && c.resets == 0);
        c.silent_caps = false;
        c.run(e, 5);
        CHECK(!e.biased() && c.resets == 1);
        for (const auto why : {k2::link::Reason::PdContract, k2::link::Reason::DataDevice}) {
            FakeCharger d; Engine g(d);
            d.inline_now = why; d.silent_caps = why == k2::link::Reason::DataDevice;
            CHECK(!g.early_bias(true));
        }
    }
    {   // another protocol: the lines are released and the start waits for the hold
        FakeCharger c; Engine e(c);
        biased(c, e, 600);
        CHECK(e.start(Proto::Vooc, 5000, true) == Fail::None);
        CHECK(!e.biased() && c.resets == 1);
        CHECK(e.vooc_tries() == 0);
        c.run(e, 600);
        CHECK(e.vooc_tries() == 1);
    }
    {   // a charger that never drops D-: the 2 s limit counts from the start
        FakeCharger c; c.hvdcp = false; Engine e(c);
        biased(c, e, 1500);
        CHECK(e.biased());
        CHECK(e.start(Proto::Qc2, 5000, true) == Fail::None);
        c.run(e, 1950);
        CHECK(e.state() == State::Negotiating);
        c.run(e, 600);
        CHECK(e.state() == State::Failed && e.fail() == Fail::NoHandshake);
    }
    {   // never beside a session, nor inline
        FakeCharger c; Engine e(c);
        e.start(Proto::Qc2, 5000, true);
        CHECK(!e.early_bias(true));
        FakeCharger d; d.inline_now = k2::link::Reason::PdContract; Engine g(d);
        CHECK(!g.early_bias(true));
    }
}
// Only a live FCP session is joined.
static void scp_join_needs_a_live_fcp_session() {
    FakeCharger c;
    fcp_scp_charger(c);
    Engine e(c);
    CHECK(e.join_scp(5000, 0) != Fail::None);
    e.start(Proto::Qc2, 9000, true);
    c.run(e, 3000);
    CHECK(e.state() == State::Active);
    CHECK(e.join_scp(5000, 0) != Fail::None);
}

// SCP detection flow: ping, Reg 0x80 bit 4, Reg 0x7E bit 4 clear, limits 0x90..0x97. With a zero current
// request only those reads run: the adapter is "detected" and nothing is written (no 0xA0 enable, no V/I set).
static void scp_detect_only_reads_without_writing() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x10;
    Engine e(c);
    CHECK(e.start(Proto::Scp, 5000, false, false, 0) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Detected);
    CHECK(c.writes.empty());
}
// No ACCP answer at all (FCP gets no response either, e.g. a PD-only USB-C charger): the SCP detect row must
// fail with NoResponse, never pass as "detected".
static void scp_detect_needs_a_valid_ack() {
    {
        FakeCharger c;
        fcp_charger(c);
        c.scp_charger = true;
        c.regs[accp::kRegScpType0] = 0xFF;   // would pass bit 4 if a read were accepted
        c.afc_ok = false;                    // every xfer fails
        Engine e(c);
        CHECK(e.start(Proto::Scp, 5000, false, false, 0) == Fail::None);
        c.run(e, 8000);
        CHECK(e.state() == State::Failed);
        CHECK(e.fail() != Fail::Detected);
    }
}
static void scp_detect_rejects_an_all_ones_type_byte() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0xFF;   // a line that reads all ones is not an SCP adapter
    Engine e(c);
    CHECK(e.start(Proto::Scp, 5000, false, false, 0) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported);
}
static void scp_detect_only_still_rejects_a_non_scp_adapter() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x00;
    Engine e(c);
    CHECK(e.start(Proto::Scp, 5000, false, false, 0) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported);
}
// Anker Prime 100W A2343 USB-A, measured 2026-11-03: Reg 0x80 = 0x90, Reg 0x7E = 0xB8 (bit 4 set). A real SCP
// adapter; only Reg 0x80 bit 4 gates SCP, 0x7E is logged.
static void scp_real_anker_bytes_are_detected() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x90;
    c.regs[accp::kRegScpType1] = 0xB8;
    Engine e(c);
    CHECK(e.start(Proto::Scp, 5000, false, false, 0) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Detected);
}
// Anker Prime A2343 (2026-11-03): the 16-bit Reg 0xB0/0xB2 writes are stored but ignored; the output follows the 8-bit
// Reg 0xCA = (mV - 3000) / 10 and 0xCB = mA / 50 (CA=250 -> Reg 0xB8/B9 read 5500 and VBUS rose to 5.47 V).
static void scp_low_voltage_writes_the_8bit_set_registers() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x90;
    Engine e(c);
    CHECK(e.start(Proto::Scp, 5500, true, false, 5000) == Fail::None);
    c.run(e, 6000);
    CHECK(c.regs[0xCA] == 250);
    CHECK(c.regs[0xCB] == 100);
}

// The current limit written before the target voltage is the one the caller asked for (default 3.5 A).
static void scp_current_follows_the_request() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x10;
    Engine e(c);
    CHECK(e.start(Proto::Scp, 10000, true, false, 2250) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 10000);
    CHECK(c.regs[0xB2] == accp::hi8(2250) && c.regs[0xB3] == accp::lo8(2250));
}

// The limit registers read in the detect session are kept as the adapter's capabilities (3.3..12 V, up to 2.5 A: read from
// a 12 V USB-A port on hardware); a following session may then ask above the old 11 V cap but never past what was reported,
// and its current limit is held to the reported maximum.
static void set_scp_limits(FakeCharger& c, std::uint8_t vmin, std::uint8_t vmax, std::uint8_t imax) {
    c.regs[accp::kRegScpType0] = 0x10;
    c.regs[0x92] = vmin;
    c.regs[0x93] = vmax;
    c.regs[0x94] = 0x5E;
    c.regs[0x95] = imax;
}
static void scp_caps_are_kept_from_the_detect_session() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    set_scp_limits(c, 0xA1, 0xCC, 0x99);
    Engine e(c);
    CHECK(!e.caps().scp.valid);
    CHECK(e.start(Proto::Scp, 5000, false, false, 0) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Detected);
    CHECK(e.caps().scp.valid);
    CHECK(e.caps().scp.min_mv == 3300);
    CHECK(e.caps().scp.max_mv == 12000);
    CHECK(e.caps().scp.max_ma == 2500);
    CHECK(c.writes.empty());
}
static void scp_asks_up_to_the_reported_maximum_and_current() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    set_scp_limits(c, 0xA1, 0xCC, 0x99);
    Engine e(c);
    e.start(Proto::Scp, 5000, false, false, 0);
    c.run(e, 6000);
    CHECK(e.start(Proto::Scp, 12000, true, false, 6000) == Fail::None);   // 12 V is past the old 11 V cap
    c.run(e, 6000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 12000);
    CHECK(e.target_mv() == 12000);
    CHECK(c.regs[0xB2] == accp::hi8(2500) && c.regs[0xB3] == accp::lo8(2500));   // 6 A asked, 2.5 A reported
}
// The CUKTECH USB-A port (hardware 2026-11-15, regs 0x90..0x97 = 99 99 B7 CA 5E 99 14 32: 5.5..10 V, 2.5 A): the planner names its direct-charge
// rows 4.5 V 5 A and 5 V 4.5 A (the old label) or 4.5 V / 5 V 2.5 A (the label now), and the wire is the same either way: Iset 0x09C4
// (2.5 A) in 0xB2/0xB3, the target in 0xB0/0xB1 (0x1194 = 4.5 V, 0x1388 = 5 V). A 5 A or 4.5 A ask was never written to this port.
static void scp_cuktech_port_writes_2500_ma_for_the_5a_and_4500ma_rows() {
    for (const auto& row : {std::pair<int, int>{4500, 5000}, std::pair<int, int>{5000, 4500}, std::pair<int, int>{4500, 2500}, std::pair<int, int>{5000, 2500}}) {
        FakeCharger c;
        fcp_charger(c);
        c.scp_charger = true;
        set_scp_limits(c, 0xB7, 0xCA, 0x99);
        c.regs[0x90] = 0x99; c.regs[0x91] = 0x99; c.regs[0x96] = 0x14; c.regs[0x97] = 0x32;
        Engine e(c);
        CHECK(e.start(Proto::Scp, row.first, true, false, row.second) == Fail::None);
        c.run(e, 6000);
        CHECK(e.caps().scp.valid);
        CHECK(e.caps().scp.min_mv == 5500 && e.caps().scp.max_mv == 10000 && e.caps().scp.max_ma == 2500);
        CHECK(c.regs[0xB2] == accp::hi8(2500) && c.regs[0xB3] == accp::lo8(2500));
        CHECK(c.regs[0xB0] == accp::hi8(row.first) && c.regs[0xB1] == accp::lo8(row.first));
    }
}
static void scp_without_caps_keeps_the_old_cap_and_current() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x10;   // the limit registers read 0: no capability list
    Engine e(c);
    CHECK(e.start(Proto::Scp, 12000, true, false, 6000) == Fail::None);
    CHECK(e.target_mv() == 11000);
    c.run(e, 6000);
    CHECK(!e.caps().scp.valid);
    CHECK(c.regs[0xB2] == accp::hi8(6000) && c.regs[0xB3] == accp::lo8(6000));
}
// Caps of an earlier adapter are stale for the next session: it re-reads them and refuses a target above its own maximum
// before anything is written.
static void scp_session_rereads_caps_and_refuses_above_them() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    set_scp_limits(c, 0xA1, 0xCC, 0x99);
    Engine e(c);
    e.start(Proto::Scp, 5000, false, false, 0);
    c.run(e, 6000);
    set_scp_limits(c, 0xA2, 0xB7, 0xB2);   // another adapter: 3.4..5.5 V, 5 A
    CHECK(e.start(Proto::Scp, 9000, true, false, 2250) == Fail::None);   // validated against the old caps
    c.run(e, 6000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::OverLimit);
    CHECK(e.caps().scp.max_mv == 5500);
    CHECK(c.writes.empty());
}

// Anker Prime A2343: the 4.5 V SCP row never moved VBUS (it stayed at 5.11 V) and was reported as "overvoltage".
// A down-target with VBUS unchanged is "voltage not reached", not overvoltage.
static void scp_down_target_with_unchanged_vbus_is_not_overvoltage() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x90;
    c.vbus = c.vbus_pending = 5110;
    Engine e(c);
    CHECK(e.start(Proto::Scp, 4500, true, false, 5000) == Fail::None);
    for (int n = 0; n < 1500 && e.state() == State::Negotiating; ++n) { c.vbus = c.vbus_pending = 5110; c.run(e, 10); }
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoChange);   // acked, VBUS never moved
    // A real rise above the start level is still caught once the adapter has answered (before its first answer the same rise is
    // a QC-only source following the lines: unacked_rise_is_unsupported_*).
    FakeCharger d;
    fcp_charger(d);
    d.scp_charger = true;
    d.regs[accp::kRegScpType0] = 0x90;
    d.vbus = d.vbus_pending = 5110;
    Engine g(d);
    CHECK(g.start(Proto::Scp, 4500, true, false, 5000) == Fail::None);
    d.run(g, 4000);
    CHECK(!d.reads.empty());   // the type register was read and answered
    CHECK(g.state() == State::Negotiating || g.state() == State::Active);
    d.vbus = d.vbus_pending = 6500;
    d.run(g, 100);
    CHECK(g.fail() == Fail::Overvoltage);
}

// Every SCP write acked but VBUS never leaves the start level (an adapter that takes the setpoint and ignores it): the row ends
// kScpNoChangeMs after the last write, not after the 12 s band wait. Writes done, VBUS flat for `flat_ms`, then it follows.
static Fail scp_flat_run(int target_mv, std::uint32_t flat_ms, std::uint32_t* ended_after_ms, State* st) {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x10;
    Engine e(c);
    e.start(Proto::Scp, target_mv, true, false, 2250);
    std::uint32_t last_write = 0;
    size_t writes = 0;
    for (int n = 0; n < 1500 && e.state() == State::Negotiating; ++n) {
        c.run(e, 10);
        if (c.writes.size() != writes) { writes = c.writes.size(); last_write = c.now; }
        if (last_write != 0 && c.now < last_write + flat_ms) c.apply_at = last_write + flat_ms;   // the setpoint is acked and pends
    }
    *ended_after_ms = c.now - last_write;
    *st = e.state();
    return e.fail();
}
// SCP session kept for the charger test's next rows (Engine::keep): the end of a detect row or a "no change" row leaves the session
// alive (no bus reset, ACCP traffic goes on) and the next target rides it without the detection.
static FakeCharger* scp_keep_charger(FakeCharger& c) {
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x10;
    return &c;
}
// Run until the session ends (a kept one then sits held, with its hold clock just started).
static void scp_run_to_end(FakeCharger& c, Engine& e) {
    for (int n = 0; n < 1500 && e.state() == State::Negotiating; ++n) c.run(e, 10);
}
// A stop while a session sits held releases the lines at once, with the failure's hold time still unspent.
static void scp_stop_on_a_held_session_releases_at_once() {
    FakeCharger c;
    scp_keep_charger(c);
    Engine e(c);
    CHECK(e.start(Proto::Scp, 5000, false, false, 0) == Fail::None);
    e.keep(true);
    scp_run_to_end(c, e);
    CHECK(e.held() && c.resets == 0);
    e.stop();   // a kept session at 5 V leaves by the ACCP timeout exit (no 0 V step); state Idle at once, the lines quiet meanwhile
    CHECK(c.resets == 0 && !e.held() && e.state() == State::Idle && e.exiting());
    c.run(e, kAccpExitMs + 20);
    CHECK(c.resets == 0 && c.idles == 1 && !e.exiting());
    k2::fc::accp_exit_set(0);   // the A/B knob at 0: the old release at once
    FakeCharger c0;
    scp_keep_charger(c0);
    Engine e0(c0);
    CHECK(e0.start(Proto::Scp, 5000, false, false, 0) == Fail::None);
    e0.keep(true);
    scp_run_to_end(c0, e0);
    CHECK(e0.held() && c0.resets == 0);
    e0.stop();
    k2::fc::accp_exit_set(1);
    CHECK(c0.resets == 1 && !e0.held() && e0.state() == State::Idle && !e0.exiting() && c0.idles == 0);
}
static void scp_kept_detect_session_takes_the_next_rows() {
    FakeCharger c;
    scp_keep_charger(c);
    Engine e(c);
    CHECK(e.start(Proto::Scp, 5000, false, false, 0) == Fail::None);
    e.keep(true);   // after start(): a start clears it
    scp_run_to_end(c, e);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Detected && e.held());
    CHECK(c.resets == 0 && c.writes.empty());
    const size_t reads0 = c.reads.size();
    c.run(e, 2000);   // the watchdog (500 ms) would drop an unattended session
    CHECK(e.held() && c.resets == 0 && c.reads.size() > reads0 + 10);
    CHECK(c.scp_on == false && c.vbus_mv() == 5000);
    // a detect-only target on a kept session has nothing to read again
    CHECK(e.set_target(5000, false, 0, 0) == Fail::Unsupported);
    // 10 V at 2.25 A: the init writes (no second type/limit read), then the target
    const size_t type_reads = std::count(c.reads.begin(), c.reads.end(), accp::kRegScpType0);
    CHECK(e.set_target(9000, true, 0, 2250) == Fail::None);
    CHECK(e.state() == State::Negotiating && !e.held());
    c.run(e, 3000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 9000);
    CHECK(std::count(c.reads.begin(), c.reads.end(), accp::kRegScpType0) == static_cast<long>(type_reads));
    CHECK(c.regs[accp::kRegScpIset] == accp::hi8(2250) && c.regs[accp::kRegScpIset + 1] == accp::lo8(2250));
    CHECK(c.resets == 0);
    // the next row changes the current: the limit register is rewritten, the init is not
    const size_t w0 = c.writes.size();
    CHECK(e.set_target(5000, true, 0, 3000) == Fail::None);
    c.run(e, 2000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 5000);
    CHECK(c.regs[accp::kRegScpIset] == accp::hi8(3000) && c.regs[accp::kRegScpIset + 1] == accp::lo8(3000));
    for (size_t i = w0; i < c.writes.size(); ++i) CHECK(c.writes[i].first != accp::kRegScpCtrl0);
    CHECK(c.resets == 0);
    e.stop();   // Active at 5 V: the timeout exit, not the reset
    CHECK(c.resets == 0 && !e.held() && e.state() == State::Idle && e.exiting());
    c.run(e, kAccpExitMs + 20);
    CHECK(c.resets == 0 && c.idles == 1 && !e.exiting());
}
// The ACCP timeout exit (docs/features/CHARGER_QUIRKS.md, dark-with-rp-no-vbus): an Active SCP / FCP session at 5 V stops without the 0 V
// bus reset: no exchange, the lines as the session held them for kAccpExitMs, then the passive idle.
static void accp_stop_at_5v_is_a_timeout_exit_not_a_reset() {
    for (const Proto p : {Proto::Scp, Proto::Fcp}) {
        FakeCharger c;
        scp_keep_charger(c);
        Engine e(c);
        CHECK(e.start(p, 5000, p == Proto::Fcp ? true : false, false, 3500) == Fail::None);
        c.run(e, 3000);
        CHECK(e.state() == State::Active && c.vbus_mv() == 5000);
        const size_t x0 = c.xfer_times.size(), d0 = c.dm_log.size();
        e.stop();
        CHECK(e.state() == State::Idle && e.exiting() && c.resets == 0 && c.idles == 0);
        c.run(e, kAccpExitMs - 10);
        CHECK(e.exiting() && c.idles == 0 && c.resets == 0);
        c.run(e, 20);
        CHECK(!e.exiting() && c.idles == 1 && c.resets == 0);
        CHECK(c.xfer_times.size() == x0 && c.dm_log.size() == d0);   // no traffic, no line moved
        CHECK(c.accp_exits.size() == 1 && c.accp_exits[0].timeout && c.accp_exits[0].vbus_mv == 5000 && c.accp_exits[0].ms >= kAccpExitMs);
        e.stop();   // idempotent: a stop on the idle engine does nothing more
        CHECK(c.resets == 0 && c.accp_exits.size() == 1);
    }
}
// A session above 5 V writes the 5 V level first and waits for the output; the window starts after that write.
static void accp_stop_above_5v_writes_5v_first() {
    FakeCharger c;
    fcp_charger(c);
    Engine e(c);
    CHECK(e.start(Proto::Fcp, 9000, true) == Fail::None);
    c.run(e, 3500);
    CHECK(e.state() == State::Active && c.vbus_mv() == 9000);
    e.stop();
    CHECK(e.state() == State::Idle && e.exiting() && c.resets == 0);
    c.run(e, 50);
    CHECK(c.regs[accp::kRegFcpVout] == 50 && c.regs[accp::kRegFcpVoutEn] == 1);   // 5 V written, no reset
    c.run(e, kAccpExitMs + 50);
    CHECK(!e.exiting() && c.resets == 0 && c.idles == 1 && c.vbus_mv() == 5000);
    CHECK(c.accp_exits.size() == 1 && c.accp_exits[0].timeout);
}
// The 5 V write is refused: the 0 V reset takes over (logged as reset), the engine is Idle.
static void accp_stop_above_5v_with_refused_write_resets() {
    FakeCharger c;
    fcp_charger(c);
    Engine e(c);
    CHECK(e.start(Proto::Fcp, 9000, true) == Fail::None);
    c.run(e, 3500);
    c.nack_write[accp::kRegFcpVout] = true;
    e.stop();
    c.run(e, 100);
    CHECK(c.resets == 1 && !e.exiting() && e.state() == State::Idle && c.idles == 0);
    CHECK(c.accp_exits.size() == 1 && !c.accp_exits[0].timeout);
}
// Everything else keeps the 0 V reset: a failed session, QC2 / QC3 / AFC, a session still negotiating, the knob at 0.
static void accp_exit_is_only_for_active_accp_sessions() {
    {   // a failed SCP session was released by abort(); its stop resets again as before (no exit logged: nothing live)
        FakeCharger c;
        scp_keep_charger(c);
        c.regs[accp::kRegScpType0] = 0;
        Engine e(c);
        e.start(Proto::Scp, 5000, false, false, 3500);
        c.run(e, 3000);
        CHECK(e.state() == State::Failed);
        const int r0 = c.resets;
        e.stop();
        CHECK(c.resets == r0 + 1 && !e.exiting() && c.idles == 0 && c.accp_exits.empty());
    }
    {   // negotiating: unknown level, reset (logged)
        FakeCharger c;
        scp_keep_charger(c);
        Engine e(c);
        CHECK(e.start(Proto::Scp, 5000, false, false, 3500) == Fail::None);
        c.run(e, 100);
        CHECK(e.state() == State::Negotiating);
        e.stop();
        CHECK(c.resets == 1 && !e.exiting() && c.idles == 0);
        CHECK(c.accp_exits.size() == 1 && !c.accp_exits[0].timeout);
    }
    for (const Proto p : {Proto::Qc2, Proto::Qc3}) {
        FakeCharger c;
        Engine e(c);
        CHECK(e.start(p, 9000, true) == Fail::None);
        c.run(e, 4000);
        CHECK(e.state() == State::Active);
        e.stop();
        CHECK(c.resets == 1 && !e.exiting() && c.idles == 0 && c.accp_exits.empty());
    }
    {   // the knob at 0 restores the reset for a live 5 V session
        FakeCharger c;
        scp_keep_charger(c);
        Engine e(c);
        e.start(Proto::Scp, 5000, false, false, 3500);
        c.run(e, 3000);
        CHECK(e.state() == State::Active);
        k2::fc::accp_exit_set(0);
        CHECK(k2::fc::accp_exit_mode() == 0);
        e.stop();
        k2::fc::accp_exit_set(1);
        CHECK(c.resets == 1 && !e.exiting() && c.idles == 0 && e.state() == State::Idle);
        CHECK(c.accp_exits.size() == 1 && !c.accp_exits[0].timeout);
    }
}
// A start inside the window cannot wait: it ends the exit with the reset (the charger test and the UI wait for exiting()), then runs.
// A start after the window needs no re-detection hold: the silence counted.
static void accp_exit_then_the_next_session() {
    {
        FakeCharger c;
        scp_keep_charger(c);
        Engine e(c);
        e.start(Proto::Scp, 5000, false, false, 3500);
        c.run(e, 3000);
        e.stop();
        c.run(e, 300);
        CHECK(e.start(Proto::Qc2, 9000, true) == Fail::None);
        CHECK(c.resets == 1 && c.accp_exits.size() == 1 && !c.accp_exits[0].timeout && !e.exiting());
    }
    {
        FakeCharger c;
        scp_keep_charger(c);
        Engine e(c);
        e.start(Proto::Scp, 5000, false, false, 3500);
        c.run(e, 3000);
        e.stop();
        c.run(e, kAccpExitMs + 20);
        const std::uint32_t t0 = c.now;
        CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
        CHECK(c.resets == 0 && c.dp == Drive::V0p6 && c.now == t0);   // no RedetectHold: the AFC opening is not parked at 0 V
    }
}
static void scp_kept_no_change_session_takes_a_lower_row() {
    FakeCharger c;
    scp_keep_charger(c);
    Engine e(c);
    e.start(Proto::Scp, 9000, true, false, 2250);
    e.keep(true);   // after start(): a start clears it
    std::uint32_t last_write = 0;
    size_t writes = 0;
    for (int n = 0; n < 1500 && e.state() == State::Negotiating; ++n) {
        c.run(e, 10);
        if (c.writes.size() != writes) { writes = c.writes.size(); last_write = c.now; }
        if (last_write != 0) c.apply_at = c.now + 60000;   // the adapter takes the setpoint and ignores it
    }
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoChange && e.held());
    CHECK(c.resets == 0);
    c.apply_at = c.now;
    CHECK(e.set_target(5000, true, 0, 3000) == Fail::None);
    c.run(e, 2000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 5000 && c.resets == 0);
}
// Without keep() the same ends release as before; a kept session never outlives its welcome.
static void scp_unkept_or_stale_sessions_release() {
    {
        FakeCharger c;
        scp_keep_charger(c);
        Engine e(c);
        e.start(Proto::Scp, 5000, false, false, 0);
        scp_run_to_end(c, e);
        CHECK(e.state() == State::Failed && !e.held() && c.resets == 1);
        CHECK(e.set_target(9000, true, 0, 2250) == Fail::Unsupported);
    }
    {   // nobody asks: released after kScpHoldMs, the failure stays the row's
        FakeCharger c;
        scp_keep_charger(c);
        Engine e(c);
        e.start(Proto::Scp, 5000, false, false, 0);
        e.keep(true);   // after start(): a start clears it
        scp_run_to_end(c, e);
        CHECK(e.held() && c.resets == 0);
        c.run(e, kScpHoldMs + 300);   // the hold's end takes the timeout exit; the failure stays the row's
        CHECK(!e.held() && c.resets == 0 && e.exiting() && e.state() == State::Failed && e.fail() == Fail::Detected);
        c.run(e, kAccpExitMs);
        CHECK(!e.exiting() && c.resets == 0 && c.idles == 1 && e.state() == State::Failed && e.fail() == Fail::Detected);
    }
    {   // the adapter stops answering while held
        FakeCharger c;
        scp_keep_charger(c);
        Engine e(c);
        e.start(Proto::Scp, 5000, false, false, 0);
        e.keep(true);   // after start(): a start clears it
        scp_run_to_end(c, e);
        c.afc_ok = false;
        c.run(e, 1000);
        CHECK(!e.held() && c.resets == 1);
    }
    {   // a new start ends a held session first, and a start without keep() does not inherit the flag
        FakeCharger c;
        scp_keep_charger(c);
        Engine e(c);
        e.start(Proto::Scp, 5000, false, false, 0);
        e.keep(true);   // after start(): a start clears it
        scp_run_to_end(c, e);
        CHECK(e.held());
        CHECK(e.start(Proto::Scp, 5000, false, false, 0) == Fail::None);
        CHECK(c.resets == 1 && !e.held());
        scp_run_to_end(c, e);
        CHECK(e.state() == State::Failed && e.fail() == Fail::Detected && !e.held() && c.resets == 2);
    }
}
// Baseus FH22 USB-A (2026-12-08; limits 0x92..0x95 = B2 CC 5E 9E: 5-12 V, 3 A): the 16-bit set is stored and never
// applied (0xB0/0xB1 = 0x2710 read back, 0xB8/0xB9 stay 0x1388), and 0xCA below the 5 V floor is held at 5 V. A flat row whose
// readback never showed the target is "set not taken", not the charger's "acked, no change".
static FakeCharger* fh22_usba(FakeCharger& c) {
    fcp_charger(c);
    c.scp_charger = true;
    c.scp_set8_only = true;
    c.scp_floor_mv = 5000;
    c.regs[accp::kRegScpType1] = 0xBC;
    c.regs[accp::kRegScpType0] = 0x90;
    set_scp_limits(c, 0xB2, 0xCC, 0x9E);
    c.regs[0x94] = 0x5E;
    return &c;
}
// FH22 USB-A, 2026-12-08: the multi-byte write 0x1B 0xB8 len 2 applies the 16-bit set; 10 V follows.
static void scp_fh22_follows_10v_through_the_multibyte_set() {
    FakeCharger c;
    fh22_usba(c)->scp_multi_set = true;
    Engine e(c);
    CHECK(e.start(Proto::Scp, 10000, true, false, 2250) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 10000);
    CHECK(!c.mwrites.empty() && c.mwrites.back().first == 0xB8 && c.mwrites.back().second == 10000);
    CHECK(e.set_target(5000, true) == Fail::None);
    c.run(e, 3000);
    CHECK(e.state() == State::Active && c.vbus_mv() == 5000);
    // 4.5 V from 10 V (deep run 2026-12-08): VBUS moves to the 5 V floor, the readback says 5000: "set not taken", not a timeout.
    CHECK(e.set_target(10000, true) == Fail::None);
    c.run(e, 3000);
    CHECK(e.set_target(4500, true) == Fail::None);
    int ticks = 0;   // well inside the charger test's 12 s row timeout, which would read it as a timeout
    for (; ticks < 1500 && e.state() != State::Failed; ++ticks) c.run(e, 10);
    CHECK(e.state() == State::Failed && e.fail() == Fail::SetIgnored);
    CHECK(ticks < 600);
}

// The SCP deep sweep (ROADMAP "SCP deep sweep") on the FH22 USB-A: one kept session retargeted every 100 mV from 4.5 V to 12 V. The
// points under the 5 V floor end "set not taken" with the lines held, each well inside the charger test's 12 s row timeout; every
// point from 5 V up follows; the session is never dropped.
static void scp_fh22_sweep_retargets_in_one_kept_session() {
    FakeCharger c;
    fh22_usba(c)->scp_multi_set = true;
    Engine e(c);
    CHECK(e.start(Proto::Scp, 5000, true, false, 3000) == Fail::None);
    e.keep(true);   // after start(), which clears it (the Runner's fc_keep follows its request)
    c.run(e, 3000);
    CHECK(e.state() == State::Active);
    for (int mv = 4500; mv <= 12000; mv += 100) {
        CHECK(e.set_target(mv, true, -1, 3000) == Fail::None);
        int ticks = 0;
        for (; ticks < 1200 && e.state() == State::Negotiating; ++ticks) c.run(e, 10);
        if (mv < 5000) {
            CHECK(e.state() == State::Failed && e.fail() == Fail::SetIgnored && e.held());
        } else {
            CHECK(e.state() == State::Active && std::abs(c.vbus_mv() - mv) <= 20);
            if (e.state() != State::Active) std::printf("sweep point %d: state %d fail %d vbus %d\n", mv, int(e.state()), int(e.fail()), c.vbus_mv());
        }
        CHECK(ticks < 600);
        c.run(e, 300);   // the runner's settle before the next point
    }
}
// The short set: once a level above 5.55 V moved VBUS 300 mV with the two-byte 0xB8 write acked and its set read back, later levels send that
// write alone. Never at 5.55 V or below, never for an adapter that refuses it, and one miss sends the whole list again, for good.
static void scp_short_set_follows_a_proven_write() {
    const auto level = [](FakeCharger& c, Engine& e, int mv) {
        c.writes.clear(); c.mwrites.clear();
        CHECK(e.set_target(mv, true, -1, 3000) == Fail::None);
        const std::uint32_t t0 = c.now;
        for (int n = 0; n < 4000 && e.state() == State::Negotiating; ++n) c.run(e, 1);
        c.run(e, 150);
        return c.now - t0;
    };
    const auto open = [](FakeCharger& c, Engine& e) {
        e.start(Proto::Scp, 5000, true, false, 3000);
        e.keep(true);
        c.run(e, 3000);
        CHECK(e.state() == State::Active);
    };
    const auto followed = [](FakeCharger& c, Engine& e, int mv) { return e.state() == State::Active && c.vbus_mv() == mv; };
    {
        FakeCharger c;
        fh22_usba(c)->scp_multi_set = true;
        Engine e(c);
        open(c, e);
        level(c, e, 5600);   // 600 mV and above the 8-bit register: the proof, sent in full itself
        CHECK(followed(c, e, 5600) && c.writes.size() == 2 && c.mwrites.size() == 1);
        for (const int mv : {5700, 5800, 9000, 5600}) {
            level(c, e, mv);
            CHECK(followed(c, e, mv) && c.writes.empty() && c.mwrites.size() == 1);
        }
        level(c, e, 5500);
        CHECK(followed(c, e, 5500) && c.writes.size() == 3 && c.mwrites.size() == 1);   // 0xCA too
        level(c, e, 6000);
        CHECK(followed(c, e, 6000) && c.writes.empty());
        // it stops following the write: the same point falls back to the whole list, and the session stays with it
        c.multi_deaf = true; c.scp_set8_only = false;
        CHECK(level(c, e, 6100) < 700);
        CHECK(followed(c, e, 6100) && c.writes.size() == 2 && c.mwrites.size() == 2);
        c.multi_deaf = false;
        level(c, e, 9000);
        CHECK(followed(c, e, 9000) && c.writes.size() == 2);
        level(c, e, 6000);
        CHECK(followed(c, e, 6000) && c.writes.size() == 2);
    }
    {   // a NACK of the lone write
        FakeCharger c;
        fh22_usba(c)->scp_multi_set = true;
        Engine e(c);
        open(c, e);
        level(c, e, 9000);
        c.multi_nack = true; c.scp_set8_only = false;
        level(c, e, 6000);
        CHECK(followed(c, e, 6000) && c.writes.size() == 2 && c.mwrites.size() == 2);
    }
    {   // an adapter that follows the single-byte pair and refuses the multi-byte write never gets there; nor does a new session
        FakeCharger c;
        fh22_usba(c);
        c.scp_set8_only = false;
        Engine e(c);
        open(c, e);
        for (const int mv : {9000, 6000, 7000}) { level(c, e, mv); CHECK(followed(c, e, mv) && c.writes.size() == 2); }
    }
    {
        FakeCharger c;
        fh22_usba(c)->scp_multi_set = true;
        Engine e(c);
        open(c, e);
        level(c, e, 9000);
        e.stop_now();
        c.run(e, 1000);
        open(c, e);
        level(c, e, 5600);
        CHECK(followed(c, e, 5600) && c.writes.size() == 2);
    }
}
// The Deep sweep's points under a proven floor: the first refused one takes the full 2 s, the next ones ~300-400 ms, each one asked. A
// VBUS that drifts under one of them gives that point its 2 s back, and a point the adapter takes after all is Active.
static void scp_points_under_a_proven_floor_end_sooner() {
    const auto ask = [](FakeCharger& c, Engine& e, int mv) {
        CHECK(e.set_target(mv, true, -1, 3000) == Fail::None);
        const std::uint32_t t0 = c.now;
        for (int n = 0; n < 6000 && e.state() == State::Negotiating; ++n) c.run(e, 1);
        return c.now - t0;
    };
    for (const bool clamps : {true, false}) {   // the FH22 reads back its 5 V floor; the Huawei echoes the set and holds ~4.0 V
        FakeCharger c;
        fh22_usba(c)->scp_multi_set = true;
        if (!clamps) { c.scp_floor_mv = 0; c.scp_set8_only = false; c.scp_multi_set = false; c.scp_out_floor_mv = 4000; }
        const int floor = clamps ? 5000 : 4000;
        Engine e(c);
        e.start(Proto::Scp, 5000, true, false, 3000);
        e.keep(true);
        c.run(e, 3000);
        CHECK(e.state() == State::Active);
        const std::uint32_t first = ask(c, e, floor - 500);
        CHECK(e.fail() == Fail::SetIgnored && e.held() && first >= kScpNoChangeMs);
        for (const int under : {500, 400, 300}) {
            if (!clamps && under == 300) continue;   // 3.7 V echoed and held at 4.0 V is inside the band: taken, as before
            const std::size_t w = c.writes.size();
            const std::uint32_t ms = ask(c, e, floor - under);
            CHECK(e.fail() == Fail::SetIgnored && e.held());
            CHECK(ms >= kScpKnownFloorMs && ms <= 520);
            CHECK(c.writes.size() > w);
        }
        // it moves 20 mV: the whole 2 s for this point
        CHECK(e.set_target(floor - 400, true, -1, 3000) == Fail::None);
        const std::uint32_t t0 = c.now;
        c.run(e, 150);
        c.vbus = c.vbus_pending = floor - 20;
        for (int n = 0; n < 6000 && e.state() == State::Negotiating; ++n) c.run(e, 1);
        CHECK(e.fail() == Fail::SetIgnored && c.now - t0 >= kScpNoChangeMs);
        // it takes one after all, slowly
        c.vbus = c.vbus_pending = floor;
        c.scp_floor_mv = 0; c.scp_out_floor_mv = 0;
        c.slew_mv_per_s = 400;
        ask(c, e, floor - 400);
        CHECK(e.state() == State::Active);
        c.slew_mv_per_s = 0;
        ask(c, e, 6000);
        CHECK(e.state() == State::Active && c.vbus_mv() == 6000);
        // a new session proves its floor again
        c.scp_floor_mv = clamps ? 5000 : 0; c.scp_out_floor_mv = clamps ? 0 : 4000;
        ask(c, e, floor + 500);
        e.stop_now();
        c.run(e, 1000);
        e.start(Proto::Scp, 5000, true, false, 3000);
        e.keep(true);
        c.run(e, 6000);
        CHECK(e.state() == State::Active);
        CHECK(ask(c, e, floor - 500) >= kScpNoChangeMs && e.fail() == Fail::SetIgnored);
    }
}
// The set readback right after the writes: a match with VBUS on its way makes the level Active at once, a readback that lags the write is
// read again, and an adapter that echoes a set it does not follow still waits ~200 ms for a second match, as before.
static void scp_readback_is_judged_with_vbus() {
    const auto level = [](FakeCharger& c, Engine& e, int mv) {
        CHECK(e.set_target(mv, true, -1, 3000) == Fail::None);
        const std::uint32_t t0 = c.now;
        for (int n = 0; n < 3000 && e.state() == State::Negotiating; ++n) c.run(e, 1);
        return c.now - t0;
    };
    for (const int lag : {0, 60}) {
        FakeCharger c;
        fh22_usba(c)->scp_multi_set = true;
        Engine e(c);
        e.start(Proto::Scp, 5000, true, false, 3000);
        e.keep(true);
        c.run(e, 3000);
        c.rb_lag_ms = std::uint32_t(lag);
        for (const int mv : {6000, 6100, 6200, 9000, 6000}) {
            const std::uint32_t ms = level(c, e, mv);
            CHECK(e.state() == State::Active && c.vbus_mv() == mv && e.adapter_mv() == mv);
            CHECK(ms <= (lag ? 240u : 130u));
            c.run(e, 150);
            const std::size_t n0 = c.reads.size();
            c.run(e, 1000);
            CHECK(c.reads.size() - n0 >= 8 && c.reads.size() - n0 <= 10);   // Active: the 100 ms keep-alive as before
        }
    }
    {   // the registers take the set, the output stays: 5.1 V from 5.0 V is inside the band all along
        FakeCharger c;
        fh22_usba(c)->scp_multi_set = true;
        Engine e(c);
        e.start(Proto::Scp, 5000, true, false, 3000);
        e.keep(true);
        c.run(e, 3000);
        c.apply_at = 0; c.hold_vbus = true;
        c.slew_mv_per_s = 1;   // it does not follow
        const std::uint32_t ms = level(c, e, 5100);
        CHECK(e.state() == State::Active && ms >= 200 && ms <= 340);
    }
    {   // a level asked twice moves nothing: the second match counts
        FakeCharger c;
        fh22_usba(c)->scp_multi_set = true;
        Engine e(c);
        e.start(Proto::Scp, 6000, true, false, 3000);
        e.keep(true);
        c.run(e, 3000);
        const std::uint32_t ms = level(c, e, 6000);
        CHECK(e.state() == State::Active && ms >= 200 && ms <= 340);
    }
}
// An adapter that refuses the multi-byte write (NACK) and ignores the single-byte 16-bit set: the rows stay "set not taken".
static void scp_fh22_ignored_16bit_set_is_set_not_taken() {
    for (const int target : {10000, 4500}) {
        FakeCharger c;
        fh22_usba(c);
        Engine e(c);
        CHECK(e.start(Proto::Scp, target, true, false, 2250) == Fail::None);
        for (int n = 0; n < 1500 && e.state() == State::Negotiating; ++n) c.run(e, 10);
        CHECK(e.state() == State::Failed && e.fail() == Fail::SetIgnored);
        CHECK(c.vbus_mv() == 5000);
        CHECK(c.scp_set_mv == 5000);
    }
    FakeCharger c;
    fh22_usba(c);
    Engine e(c);
    CHECK(e.start(Proto::Scp, 10000, true, false, 2250) == Fail::None);
    for (int n = 0; n < 1500 && e.state() == State::Negotiating; ++n) c.run(e, 10);
    CHECK(c.regs[0xB0] == 0x27 && c.regs[0xB1] == 0x10);
    // 5.5 V rides the 8-bit set and follows
    FakeCharger d;
    fh22_usba(d);
    Engine g(d);
    CHECK(g.start(Proto::Scp, 5500, true, false, 2250) == Fail::None);
    d.run(g, 4000);
    CHECK(g.state() == State::Active && d.vbus_mv() == 5500);
}

static void scp_acked_write_with_flat_vbus_ends_early() {
    for (const int target : {9000, 12000, 4500}) {
        std::uint32_t after = 0;
        State st = State::Idle;
        CHECK(scp_flat_run(target, 60000, &after, &st) == Fail::NoChange);
        CHECK(st == State::Failed);
        CHECK(after >= kScpNoChangeMs - 300 && after <= kScpNoChangeMs + 300);
    }
}
// A slow charger that starts moving within the window is not cut; neither is a target that is the level VBUS already rests at.
static void scp_slow_start_and_small_steps_are_not_cut() {
    std::uint32_t after = 0;
    State st = State::Idle;
    CHECK(scp_flat_run(9000, 1500, &after, &st) == Fail::None);
    CHECK(st == State::Active);
    {
        FakeCharger c;
        fcp_charger(c);
        c.scp_charger = true;
        c.regs[accp::kRegScpType0] = 0x10;
        Engine e(c);
        e.start(Proto::Scp, 5000, true, false, 2250);   // the 5 V row of the plan: no step to wait for
        c.run(e, 6000);
        CHECK(e.state() == State::Active);
    }
}

static void scp_not_supported() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x00;
    Engine e(c);
    e.start(Proto::Scp, 5000, false);
    c.run(e, 6000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported);
}

// A QC-only bank reads the D+/D- levels of AFC / FCP / SCP as QC requests and raises VBUS on its own, but never answers the
// protocol's own exchange. Whatever VBUS did before the first answer, the protocol is not supported: the row must not read as an
// overvoltage or a missing response. The bus is still dropped at once (the reset is the safety action, only the label changes).
static void unacked_rise_is_unsupported_afc() {
    for (const int rise : {6700, 9690, 12000}) {
        FakeCharger c;
        c.afc_ok = false;
        c.dpdm_rise_mv = rise;
        Engine e(c);
        CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
        c.run(e, 1500);
        CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported);
        CHECK(c.resets >= 1 && c.dp == Drive::V0 && c.dm == Drive::V0);
        CHECK(c.vbus_mv() <= 5100);   // the rise was cut: the bank falls back to 5 V once the lines are dropped
    }
}

static void unacked_rise_is_unsupported_fcp() {
    for (const int level : {5000, 9000, 12000}) {
        FakeCharger c;
        c.dpdm_rise_mv = 9690;   // accp_charger stays false: no register frame is ever answered
        Engine e(c);
        CHECK(e.start(Proto::Fcp, level, true) == Fail::None);
        c.run(e, 3500);
        CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported);
        CHECK(c.resets >= 1 && c.writes.empty());
        CHECK(c.vbus_mv() <= 5100);
    }
}

static void unacked_rise_is_unsupported_scp() {
    FakeCharger c;
    c.dpdm_rise_mv = 6700;
    Engine e(c);
    CHECK(e.start(Proto::Scp, 5000, true, false, 0) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported);
    CHECK(c.resets >= 1 && c.writes.empty());
}

// The HVDCP handshake is the first thing FCP / SCP do: a charger that never opens the short has not acknowledged anything.
static void unacked_no_handshake_is_unsupported_fcp_scp() {
    for (const auto p : {Proto::Fcp, Proto::Scp}) {
        FakeCharger c;
        c.hvdcp = false;
        Engine e(c);
        CHECK(e.start(p, 9000, true) == Fail::None);
        c.run(e, 8000);
        CHECK(e.state() == State::Failed && e.fail() == Fail::Unsupported);
        CHECK(c.resets >= 1);
    }
}

// The monitor ceiling is not a classification question: VBUS above it is an overvoltage with or without an answer.
static void unacked_rise_above_the_ceiling_is_still_overvoltage() {
    FakeCharger c;
    c.afc_ok = false;
    c.ceiling = 9500;   // the 9 V level is allowed, the bank's 9.69 V is not
    c.dpdm_rise_mv = 9690;
    Engine e(c);
    CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Overvoltage);
    CHECK(c.resets >= 1);
}

// A charger that did answer keeps its real classification: an overshoot after the acknowledgement is an overvoltage.
static void acked_overshoot_is_still_overvoltage() {
    {
        FakeCharger c;
        Engine e(c);
        CHECK(e.start(Proto::Afc, 9000, true) == Fail::None);
        c.run(e, 1500);
        CHECK(e.state() == State::Active);
        c.vbus = c.vbus_pending = 15000;
        c.apply_at = 0;
        c.run(e, 50);
        CHECK(e.state() == State::Failed && e.fail() == Fail::Overvoltage && c.resets >= 1);
    }
    {
        FakeCharger c;
        fcp_charger(c);
        Engine e(c);
        CHECK(e.start(Proto::Fcp, 9000, true) == Fail::None);
        c.run(e, 3500);
        CHECK(e.state() == State::Active);
        c.vbus = c.vbus_pending = 15000;
        c.apply_at = 0;
        c.run(e, 50);
        CHECK(e.state() == State::Failed && e.fail() == Fail::Overvoltage && c.resets >= 1);
    }
}

static void scp_clamped_to_ceiling() {
    FakeCharger c;
    fcp_charger(c);
    c.scp_charger = true;
    c.regs[accp::kRegScpType0] = 0x10;
    c.ceiling = 8000;
    Engine e(c);
    CHECK(e.start(Proto::Scp, 11000, true) == Fail::None);
    CHECK(e.target_mv() == 8000);
}

// D- is never driven by a VOOC session: only released (HiZ during the wake, Sniff while listening). The end-of-session
// reset goes through reset_bus(), not set_dm.
static bool dm_never_driven(const FakeCharger& c) {
    for (const auto d : c.dm_log) if (d != Drive::HiZ && d != Drive::Sniff) return false;
    return true;
}

// Detection: the first ident the adapter clocks ends the session as "detected" in the same poll, with nothing answered
// (operator rule 2026-11-11: no reply that could make a SuperVOOC adapter switch to its high-current output). One ident
// covers the family, so the three protocols behave the same.
static void vooc_ident_is_detected_and_nothing_is_answered() {
    for (auto p : {Proto::Vooc, Proto::SuperVooc, Proto::SuperVooc65}) {
        for (std::uint8_t ident : {0xA8, 0x68, 0x88, 0x54, 0xD4, 0x34, 0xB4, 0x44, 0xC4}) {   // vooc::is_detect_opener
            FakeCharger c;
            Engine e(c);
            CHECK(e.start(p, 9000, false) == Fail::None);   // the request is forced to 5 V
            CHECK(e.target_mv() == 5000);
            CHECK(c.dp == Drive::Listen && c.dm == Drive::Sniff);
            c.vooc_cmds = {ident, 0x98, 0x98, 0x82};
            while (c.vooc_i == 0 && c.now < 20000) c.run(e, 1);
            // the poll that decoded the ident already ended the session and released the lines
            CHECK(e.state() == State::Failed && e.fail() == Fail::Detected);
            CHECK(e.vooc_ident() == ident);   // the command byte that proved the family (the Results "ident")
            CHECK(c.resets == 1);
            CHECK(c.now == c.vooc_last_rx_ms);
            c.run(e, 5000);
            CHECK(c.vooc_i == 1);                 // nothing after the ident was even read
            CHECK(dm_never_driven(c));
            CHECK(c.vbus_mv() == 5000);
        }
    }
}

// The wake: try 1 is the phone's burst from the 2026-11-11 capture (D+ 40 x 300 us high / 300 us low, D- released so the
// adapter's D+/D- short carries it, ending low), try 2 the 13-period train of the 2026-11-02 work (two tries, kVoocTries).
static void vooc_wake_forms_alternate() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Vooc, 5000, false) == Fail::None);
    c.run(e, 30000);
    CHECK(c.vooc_wakes.size() == static_cast<std::size_t>(kVoocTries));
    if (c.vooc_wakes.size() != 2) return;
    const auto& burst = c.vooc_wakes[0];
    CHECK(burst.size() == kVoocBurstSteps);
    std::uint32_t us = 0;
    for (std::size_t i = 0; i < burst.size(); ++i) {
        CHECK(burst[i].dm == Drive::HiZ && burst[i].us == 300);
        CHECK(burst[i].dp == (i % 2 == 0 ? Drive::V3p3 : Drive::V0));
        us += burst[i].us;
    }
    CHECK(us == 24000 && burst.back().dp == Drive::V0);
    const auto& train = c.vooc_wakes[1];
    CHECK(train.size() == kVoocTrainSteps);
    std::uint32_t tus = 0;
    for (const auto& s : train) { tus += s.us; CHECK(s.dm == Drive::HiZ); }
    CHECK(tus == 13 * 3536 + 1500);
    CHECK(dm_never_driven(c));
}

// An all-ones frame (D- floating high under a clock nobody answers, the no-phone run of 2026-11-11) is nothing heard:
// the session ends as "no answer" like a charger that never clocks.
static void vooc_all_ones_frame_is_nothing_heard() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::SuperVooc, 5000, false) == Fail::None);
    c.vooc_raw = {0x1FF, 0x1FF, 0x1FF, 0x1FF};
    c.run(e, 30000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoAnswer);
    CHECK(c.vooc_raw_i == 4 && c.wakes == kVoocTries);
}

// Frames that are not an ident (the adapter is mid-session, or noise) are heard but never answered: "no response".
static void vooc_other_commands_are_never_answered() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::SuperVooc, 5000, false) == Fail::None);
    c.vooc_cmds = {0x55, 0x12, 0x98, 0x82, 0xAC, 0xA6, 0xAC};   // the retired idents (0xAC, 0xA6) are no opener either
    c.run(e, 30000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoResponse);
    CHECK(dm_never_driven(c) && c.resets == 1 && c.vbus_mv() == 5000);
}

// VBUS above 5.5 V at any point (listening, resting between wakes) aborts and releases; 5.5 V itself does not.
static void vooc_vbus_above_5v5_aborts() {
    for (std::uint32_t at : {100u, 2500u}) {   // VoocListen, VoocRest
        FakeCharger c;
        Engine e(c);
        CHECK(e.start(Proto::SuperVooc65, 5000, false) == Fail::None);
        c.vbus = c.vbus_pending = 5500;
        c.run(e, at);
        CHECK(e.state() == State::Negotiating);
        c.vbus = c.vbus_pending = 5600;
        c.run(e, 1);
        CHECK(e.state() == State::Failed && e.fail() == Fail::Overvoltage && c.resets == 1);
    }
}

// Nothing of this runs inline (a phone or a PD contract behind the K2): refused even with the override (bar the silent-caps
// window below), and a session that sees one appear ends at once.
// The one exception: the charger test's own PD-silent start while the source's unanswered caps still read as a contract (no load,
// no Request): allowed only with allow_inline, and a Request or load appearing in the session ends it at once.
static void vooc_silent_caps_window() {
    using k2::link::Reason;
    for (auto p : {Proto::Vooc, Proto::SuperVooc, Proto::SuperVooc65}) {
        FakeCharger c;
        Engine e(c);
        c.inline_now = Reason::PdContract;
        c.silent_caps = true;
        CHECK(e.start(p, 5000, true, false) == Fail::Inline);   // the caller did not allow inline: still refused
        CHECK(e.start(p, 5000, true, true) == Fail::None);
        c.run(e, 50);
        CHECK(e.state() == State::Negotiating);
        c.silent_caps = false;                                   // a Request or load showed up
        c.run(e, 1);
        CHECK(e.state() == State::Failed && e.fail() == Fail::Inline && c.resets == 1);
        // A load (DataDevice) is no silent-caps case, whatever the fake's flag says.
        FakeCharger d;
        Engine g(d);
        d.inline_now = Reason::DataDevice;
        d.silent_caps = true;
        CHECK(g.start(p, 5000, true, true) == Fail::Inline);
        // The window closing on its own (the caps went stale) does not end the session.
        FakeCharger s;
        Engine h(s);
        s.inline_now = Reason::PdContract;
        s.silent_caps = true;
        CHECK(h.start(p, 5000, true, true) == Fail::None);
        s.run(h, 20);
        s.inline_now = Reason::None;
        s.silent_caps = false;
        s.run(h, 20);
        CHECK(h.fail() != Fail::Inline);
    }
}

static void vooc_never_inline() {
    using k2::link::Reason;
    for (auto p : {Proto::Vooc, Proto::SuperVooc, Proto::SuperVooc65}) {
        FakeCharger c;
        Engine e(c);
        c.inline_now = Reason::PdContract;
        CHECK(e.start(p, 5000, true, true) == Fail::Inline);
        CHECK(c.set_calls == 0 && c.wakes == 0);
        // The Link's sticky latch reads DataDevice, whatever its cause: the far-Rd latch of a USB-A to C cable too. So the family
        // detection (and with it the charger test's ident and Deep ceiling stage) never runs behind that latch; the trigger's
        // usb-a waiver does not reach the engine (2026-11-15, an open decision).
        c.inline_now = Reason::DataDevice;
        CHECK(e.start(p, 5000, true, true) == Fail::Inline);
        CHECK(c.set_calls == 0 && c.wakes == 0);
        c.inline_now = Reason::None;
        CHECK(e.start(p, 5000, false) == Fail::None);
        c.run(e, 50);
        c.inline_now = Reason::DataDevice;
        c.run(e, 1);
        CHECK(e.state() == State::Failed && e.fail() == Fail::Inline && c.resets == 1);
    }
}

// stop() mid-listen releases the lines and goes idle.
static void vooc_stop_releases() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::SuperVooc, 5000, false) == Fail::None);
    c.run(e, 200);
    e.stop();
    CHECK(e.state() == State::Idle && c.resets == 1);
}

// The adapter's clock is intermittent: a missed wake is retried after a rest (kVoocTries tries in all).
static void vooc_wake_retries_until_the_adapter_clocks() {
    FakeCharger c;
    c.vooc_wake_needed = 2;
    c.vooc_cmds = {0xA8, 0xAC};
    Engine e(c);
    CHECK(e.start(Proto::Vooc, 5000, false) == Fail::None);
    CHECK(e.vooc_tries() == 1);
    c.run(e, 5000);
    CHECK(c.wakes == 2 && e.vooc_tries() == 2);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Detected);
}

static void vooc_wake_gives_up_after_the_last_try() {
    for (auto p : {Proto::Vooc, Proto::SuperVooc, Proto::SuperVooc65}) {
        FakeCharger c;
        Engine e(c);
        CHECK(e.start(p, 5000, false) == Fail::None);
        c.run(e, 30000);
        CHECK(e.state() == State::Failed && e.fail() == Fail::NoAnswer);
        CHECK(c.wakes == kVoocTries && e.vooc_tries() == kVoocTries);
    }
}

// A silent adapter is called silent inside kVoocDetectMaxMs (plus the two wake plays and one poll): the session is one step of the
// charger test and must fit the clean window of a port that cuts VBUS at 5 V (charger_test.hpp kCutStepBudgetMs, tested there).
static void vooc_silent_session_fits_the_derived_budget() {
    CHECK(kVoocDetectMaxMs == 5200);
    for (auto p : {Proto::Vooc, Proto::SuperVooc, Proto::SuperVooc65}) {
        FakeCharger c;
        Engine e(c);
        const std::uint32_t t0 = c.now;
        CHECK(e.start(p, 5000, false) == Fail::None);
        for (int n = 0; n < 20000 && e.state() == State::Negotiating; ++n) c.run(e, 1);
        CHECK(e.state() == State::Failed && e.fail() == Fail::NoAnswer);
        CHECK(c.now - t0 <= 2 * kVoocQuietListenMs + kVoocRestMs + 150);   // still lines: the short listens
        CHECK(c.wakes == kVoocTries);
        CHECK(c.now - t0 <= k2::charger_test::kCutStepBudgetMs);
    }
}

// The other 5 V-held steps of the legacy units that an ideal fake charger answers (QC2 5 V, QC3 5 V): time to a settled session on
// the fake clock, bounded by the charger test's clean-window budget (5500 ms, charger_test.hpp kCutStepBudgetMs; the real adapter
// adds its own ramp, measured on the CUKTECH USB-A port 2.4 s for QC2 and 3.6 s for QC3).
static void legacy_5v_steps_fit_the_cut_window() {
    constexpr std::uint32_t kBudgetMs = k2::charger_test::kCutStepBudgetMs;
    for (auto p : {Proto::Qc2, Proto::Qc3}) {
        FakeCharger c;
        Engine e(c);
        const std::uint32_t t0 = c.now;
        CHECK(e.start(p, 5000, false) == Fail::None);
        for (int n = 0; n < 12000 && e.state() == State::Negotiating; ++n) c.run(e, 1);
        CHECK(e.state() == State::Active);
        CHECK(c.now - t0 <= kBudgetMs);
    }
}

// Worst case of the FCP / SCP / AFC / QC3+ steps: the adapter does not speak the protocol (no HVDCP handshake; the handshake opens but no
// register frame is answered; a bank that only rises on the lines; AFC silent with and without a rise). The row ends Failed inside the
// clean window of a port that cuts at 5 V. Fake-clock times: FCP 2.4 s / 1.5 s, SCP 3.8 s / 1.9 s / 1.9 s, AFC 0.6 s / 0.1 s, QC3+ 3.7 s.
// The real steps measured on the CUKTECH port (medium3 run): FCP 2.6 s, SCP detect 3.3 s after the retry, AFC 0.6 s, VIVO 2.0 s without
// response (its own entry wait, see test_fc_vivo), UFCS 1.2 s (see test_fc_ufcs), QC3+ 3.6 s; the VOOC family is the one that did not
// fit (8.96 s per attempt before this change).
static void silent_5v_steps_fit_the_cut_window() {
    constexpr std::uint32_t kBudgetMs = k2::charger_test::kCutStepBudgetMs;
    struct Case { Proto p; int mv; void (*setup)(FakeCharger&); };
    static const Case cases[] = {
        {Proto::Fcp, 5000, [](FakeCharger& c) { c.hvdcp = false; }},                     // no HVDCP handshake at all
        {Proto::Scp, 5000, [](FakeCharger& c) { c.hvdcp = false; }},
        {Proto::Fcp, 5000, [](FakeCharger&) {}},                                           // the handshake opens, no register frame is answered
        {Proto::Scp, 5000, [](FakeCharger&) {}},
        {Proto::Scp, 5000, [](FakeCharger& c) { c.dpdm_rise_mv = 6700; }},                 // a QC bank that rises on the lines, then silence
        {Proto::Afc, 9000, [](FakeCharger& c) { c.afc_ok = false; }},                      // silent, no rise
        {Proto::Afc, 9000, [](FakeCharger& c) { c.afc_ok = false; c.dpdm_rise_mv = 6700; }},
        {Proto::Qc3Plus, 9000, [](FakeCharger& c) { c.plus_step_mv = 0; }},
    };
    for (const auto& k : cases) {
        FakeCharger c;
        k.setup(c);
        Engine e(c);
        const std::uint32_t t0 = c.now;
        CHECK(e.start(k.p, k.mv, true) == Fail::None);
        for (int n = 0; n < 20000 && e.state() == State::Negotiating; ++n) c.run(e, 1);
        CHECK(e.state() == State::Failed);
        CHECK(c.now - t0 <= kBudgetMs);
    }
}

// What ends a listen at 800 ms is a line that sat still: an ident at 700 ms is in, any D+ edge or frame before then (the all-ones one
// too) and a known vendor keep the full 1.6 s after both wakes, so an adapter that clocks at 1.5 s is still heard.
static void vooc_listen_is_short_only_on_still_lines() {
    const auto run = [](FakeCharger& c, bool vendor) {
        Engine e(c);
        e.vooc_vendor(vendor);
        const std::uint32_t t0 = c.now;
        CHECK(e.start(Proto::Vooc, 5000, false) == Fail::None);
        for (int n = 0; n < 20000 && e.state() == State::Negotiating; ++n) c.run(e, 1);
        return std::pair{c.now - t0, e.fail()};
    };
    {   FakeCharger c; c.vooc_cmds = {0xA8}; c.vooc_after_ms = 700;
        CHECK(run(c, false).second == Fail::Detected && c.wakes == 1); }
    {   FakeCharger c; c.vooc_cmds = {0xA8}; c.vooc_after_ms = 1500;   // still lines until 1.5 s: not waited for
        CHECK(run(c, false).second == Fail::NoAnswer && c.wakes == 2); }
    {   FakeCharger c; c.vooc_edge_ms = 780; c.vooc_cmds = {0xA8}; c.vooc_after_ms = 1500;
        CHECK(run(c, false).second == Fail::Detected && c.wakes == 1); }
    {   FakeCharger c; c.vooc_edge_ms = 780;   // activity, then nothing: both full listens
        const auto [ms, why] = run(c, false);
        CHECK(why == Fail::NoAnswer && ms >= kVoocDetectMaxMs && ms <= kVoocDetectMaxMs + 150); }
    {   FakeCharger c; c.vooc_raw = {0x1FF};
        const auto [ms, why] = run(c, false);
        CHECK(why == Fail::NoAnswer && ms >= kVoocDetectMaxMs && ms <= kVoocDetectMaxMs + 150); }
    {   FakeCharger c; c.vooc_cmds = {0xA8}; c.vooc_after_ms = 1500;
        CHECK(run(c, true).second == Fail::Detected && c.wakes == 1); }
    {   FakeCharger c;
        CHECK(run(c, true).first >= kVoocDetectMaxMs && c.now <= k2::charger_test::kCutStepBudgetMs); }
}
static void vooc_silent_charger() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Vooc, 5000, false) == Fail::None);
    c.run(e, 3500);   // 2 listens and the rest between them: silent is called only after both wakes
    CHECK(e.state() == State::Negotiating && c.wakes == 2);
    c.run(e, 30000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoAnswer);
    CHECK(c.resets == 1);
}

static void svooc_silent_no_answer() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::SuperVooc, 5000, false) == Fail::None);
    c.run(e, 30000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoAnswer);
}

static void vooc_overvoltage_aborts() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Vooc, 5000, false) == Fail::None);
    c.vbus = c.vbus_pending = 14000;   // an adapter that jumps up on its own
    c.run(e, 5);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Overvoltage && c.resets == 1);
}

// After a QC session the lines sit at 0 V (the charger falls back to 5 V) and a new HVDCP detection waits the 500 ms hold
// from that reset, even when the caller starts again at once; a start after a long rest is not delayed.
static void qc_redetect_waits_the_500ms_hold() {
    FakeCharger c;
    Engine e(c);
    CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
    c.run(e, 6000);
    CHECK(e.state() == State::Active && c.vbus > 8500);
    e.stop();
    CHECK(c.resets == 1);
    c.run(e, 120);
    CHECK(e.start(Proto::Qc2, 9000, true) == Fail::None);
    const std::uint32_t t0 = c.now;
    bool floated = false;
    while (c.now - t0 < 300) { c.run(e, 1); floated |= c.dp == Drive::HiZ; }   // 420 ms after the reset
    CHECK(!floated && c.dp == Drive::V0 && c.dm == Drive::V0);
    c.run(e, 200);                                                             // past the 500 ms hold
    CHECK(c.dp != Drive::V0 || e.state() == State::Active);
    c.run(e, 6000);
    CHECK(e.state() == State::Active && c.vbus == 9000);

    FakeCharger d;
    Engine f(d);
    CHECK(f.start(Proto::Qc2, 9000, true) == Fail::None);
    d.run(f, 6000);
    f.stop();
    d.run(f, 3000);                                                            // a long rest: no extra wait
    CHECK(f.start(Proto::Qc2, 9000, true) == Fail::None);
    d.run(f, 120);
    CHECK(d.dp != Drive::V0);

    // The same hold stands before the opening of AFC, VOOC, UFCS and vivo: their first move (the D+ 0.6 V settle, the wake train,
    // the UART claim) waits for it, the lines stay at 0 V meanwhile; a start after a long rest opens at once.
    struct Probe : FakeCharger {
        int ufcs_opens = 0, vivo_opens = 0;
        bool ufcs_open() override { ++ufcs_opens; return false; }
        bool vivo_open() override { ++vivo_opens; return false; }
    };
    for (const Proto p : {Proto::Afc, Proto::Vooc, Proto::Ufcs, Proto::Vivo}) {
        for (const bool rested : {false, true}) {
            Probe g;
            Engine h(g);
            CHECK(h.start(Proto::Qc3, 9000, true) == Fail::None);
            g.run(h, 6000);
            h.stop();
            g.run(h, rested ? 3000 : 120);
            const auto opened = [&] {
                return !g.sent.empty() || g.wakes > 0 || g.ufcs_opens > 0 || g.vivo_opens > 0 || g.dp == Drive::V0p6;
            };
            CHECK(h.start(p, p == Proto::Afc ? 9000 : 5000, true) == Fail::None);
            const std::uint32_t u0 = g.now;
            bool early = false;
            while (g.now - u0 < 300) { g.run(h, 1); early |= opened(); }   // 420 ms after the reset
            if (rested) {
                CHECK(early);
            } else {
                CHECK(!early && g.dp == Drive::V0 && g.dm == Drive::V0 && h.state() == State::Negotiating);
                g.run(h, 250);                                              // past the 500 ms hold
                CHECK(opened());
            }
        }
    }
}

// The windows in which the main loop must not be held by a redraw: the ones the engine times itself from poll() (the FCP / SCP
// handshake pulses, the VOOC receive slices, the UFCS handshake, the vivo UART frames). Everything the idle hook serves (the QC2 /
// QC3 / QC3+ handshake included), and the settle / loop phases, are not.
static void paint_critical_follows_the_phase() {
    FakeCharger c;
    Engine e(c);
    CHECK(!e.paint_critical());   // idle
    CHECK(e.start(Proto::Qc2, 9000, true) == Fail::None);
    CHECK(!e.paint_critical());   // the QC2 handshake is served by service_hs(): the screen keeps moving
    bool critical_seen = false;
    for (int i = 0; i < 3000 && e.state() != State::Active; i++) {
        c.run(e, 1);
        critical_seen = critical_seen || e.paint_critical();
    }
    CHECK(!critical_seen);
    CHECK(e.state() == State::Active);
    e.stop();
    CHECK(!e.paint_critical());   // Idle again

    // FCP keeps its handshake window blocked (the same HVDCP steps, then a register script that is not served from the hook).
    FakeCharger f;
    Engine fe(f);
    CHECK(fe.start(Proto::Fcp, 9000, true) == Fail::None);
    CHECK(fe.paint_critical());
    bool fcp_blocked_to_drop = true;
    for (int i = 0; i < 1400; i++) { f.run(fe, 1); fcp_blocked_to_drop = fcp_blocked_to_drop && fe.paint_critical(); }
    CHECK(fcp_blocked_to_drop);   // discharge, float, bias and the wait for the charger's drop (about 1.4 s)

    // SCP: the 1 s at 0 V is a pure wait (a late edge is harmless), the bias and wake train are blocked.
    FakeCharger s;
    Engine se(s);
    CHECK(se.start(Proto::Scp, 9000, true) == Fail::None);
    bool reset_free = true;
    for (int i = 0; i < 900; i++) { s.run(se, 1); reset_free = reset_free && !se.paint_critical(); }
    CHECK(reset_free);
    for (int i = 0; i < 300; i++) s.run(se, 1);
    CHECK(se.paint_critical());   // HsbBias, then the wake train

    // The policy by protocol (the UI asks it before the engine starts).
    CHECK(!Engine::blocks_paint(Proto::Qc2) && !Engine::blocks_paint(Proto::Qc3) && !Engine::blocks_paint(Proto::Qc3Plus));
    CHECK(!Engine::blocks_paint(Proto::Afc));
    CHECK(Engine::blocks_paint(Proto::Fcp) && Engine::blocks_paint(Proto::Scp) && Engine::blocks_paint(Proto::Vooc));
    CHECK(Engine::blocks_paint(Proto::SuperVooc) && Engine::blocks_paint(Proto::SuperVooc65));
    CHECK(Engine::blocks_paint(Proto::Ufcs) && Engine::blocks_paint(Proto::Vivo));

    FakeCharger v;
    Engine vo(v);
    CHECK(vo.start(Proto::Vooc, 5000, false) == Fail::None);
    bool listening = false;
    for (int i = 0; i < 200 && !listening; i++) { v.run(vo, 1); listening = vo.paint_critical(); }
    CHECK(listening);   // VoocListen: 15 ms slices, a frame between two of them is lost
}

// A charger that logs every pin edge with the fake clock, and can re-enter the engine's hook entry from inside a pin write.
struct EdgeLog : FakeCharger {
    struct Edge { std::uint32_t t; int pin; int drive; };
    std::vector<Edge> edges;
    Engine* reenter = nullptr;
    void set_dp(Drive d) override { edges.push_back({now, 0, int(d)}); FakeCharger::set_dp(d); if (reenter) reenter->service_hs(); }
    void set_dm(Drive d) override { edges.push_back({now, 1, int(d)}); FakeCharger::set_dm(d); if (reenter) reenter->service_hs(); }
};
// The idle hook runs about every 2.2 ms of wire time inside a stream (0.5 ms during a DMA wait); a draw's own work between two rounds
// stretches that, so the model gives the hook a round every kHookGapMs of a paint, 3 ms.
static constexpr unsigned kHookGapMs = 3;
// Start `p` and run `horizon` ms of the main loop. paint_ms = 0: poll() every millisecond (the reference). Otherwise every loop pass
// is preceded by a paint of paint_ms ms that holds the main loop (nothing but the hook runs, one round per kHookGapMs).
static std::vector<EdgeLog::Edge> hs_edges(Proto p, unsigned paint_ms, unsigned horizon, State* end = nullptr, bool reenter = false) {
    EdgeLog c;
    Engine e(c);
    if (reenter) c.reenter = &e;
    CHECK(e.start(p, 9000, true) == Fail::None);
    while (c.now < horizon) {
        for (unsigned i = 1; i <= paint_ms; i++) {
            c.now++;
            c.update_open();
            if (i % kHookGapMs == 0) e.service_hs();
        }
        c.now++;
        c.update_open();
        e.poll();
    }
    if (end) *end = e.state();
    return c.edges;
}
// The same pins in the same order, every wait at least as long as the reference's and at most one hook gap (plus the one poll
// that is already there) longer. The wait for the charger's own drop is polled every 10 ms, so it may land on another grid point.
static void same_pins_and_waits(const std::vector<EdgeLog::Edge>& ref, const std::vector<EdgeLog::Edge>& got, unsigned horizon) {
    std::size_t n = 0;
    while (n < ref.size() && ref[n].t + 40 < horizon) ++n;   // the edges the painted run had time to reach as well
    CHECK(n >= 6);
    CHECK(got.size() >= n);
    for (std::size_t i = 0; i < n && i < got.size(); i++) {
        CHECK(got[i].pin == ref[i].pin && got[i].drive == ref[i].drive);
        if (i == 0) continue;
        const int r = int(ref[i].t - ref[i - 1].t), g = int(got[i].t - got[i - 1].t);
        const bool polled = r >= 150;   // the drop wait and the 200 ms of the QC3 baseline entry (served by poll())
        CHECK(g - r >= (polled ? -10 : 0));
        CHECK(g - r <= int(kHookGapMs) + (polled ? 10 : 0) + 1);
    }
}
// Every Hs phase (discharge, float, bias, wait for the drop) and the hand-over to the QC2 levels / the QC3 baseline, under paints of
// 7 ms (a text row) and 20 ms (the largest row repaint): the hook keeps the handshake on its timing, the pin sequence does not move.
static void service_hs_keeps_the_handshake_on_time_under_paints() {
    struct Case { Proto p; unsigned horizon; } const cases[] = {{Proto::Qc2, 1700}, {Proto::Qc3, 1800}, {Proto::Qc3Plus, 1800}};
    for (const Case& k : cases) {
        State s0{}, s7{}, s20{};
        const auto ref = hs_edges(k.p, 0, k.horizon, &s0);
        const auto p7 = hs_edges(k.p, 7, k.horizon, &s7);
        const auto p20 = hs_edges(k.p, 20, k.horizon, &s20);
        if (k.p != Proto::Qc2) {   // the QC3 baseline entry (D- 3.3 V) is inside the compared edges
            bool entry = false;
            for (const auto& g : ref) entry = entry || (g.pin == 1 && g.drive == int(Drive::V3p3) && g.t + 40 < k.horizon);
            CHECK(entry);
        }
        same_pins_and_waits(ref, p7, k.horizon);
        same_pins_and_waits(ref, p20, k.horizon);
        CHECK(s7 == s0 && s20 == s0);
        CHECK(s0 == State::Negotiating || s0 == State::Active);
    }
}
// The hook entry reached from inside poll() (a pin write that ends up in a draw) does nothing: no second step of the phase.
static void service_hs_is_guarded_against_poll() {
    const auto plain = hs_edges(Proto::Qc2, 0, 1700);
    const auto nested = hs_edges(Proto::Qc2, 0, 1700, nullptr, true);
    CHECK(nested.size() == plain.size());
    for (std::size_t i = 0; i < plain.size() && i < nested.size(); i++)
        CHECK(nested[i].t == plain[i].t && nested[i].pin == plain[i].pin && nested[i].drive == plain[i].drive);
}
// What the hook never does: serve a protocol that keeps its window blocked (FCP), run a phase past the handshake, abort.
static void service_hs_serves_only_the_qc_handshake() {
    {   // FCP: the hook alone never moves a pin past the start
        EdgeLog c; Engine e(c);
        CHECK(e.start(Proto::Fcp, 9000, true) == Fail::None);
        const std::size_t n0 = c.edges.size();
        for (int i = 0; i < 400; i++) { c.now++; c.update_open(); e.service_hs(); }
        CHECK(c.edges.size() == n0);
    }
    {   // QC2 after the handshake: the settle phase is poll()'s
        EdgeLog c; Engine e(c);
        CHECK(e.start(Proto::Qc2, 9000, true) == Fail::None);
        for (int i = 0; i < 1800; i++) { c.now++; c.update_open(); e.poll(); }
        CHECK(e.state() == State::Active);
        const std::size_t n0 = c.edges.size();
        for (int i = 0; i < 200; i++) { c.now++; c.update_open(); e.service_hs(); }
        CHECK(c.edges.size() == n0 && e.state() == State::Active);
    }
    {   // a charger that never drops D-: the hook waits past the timeout and leaves the verdict to poll()
        EdgeLog c; Engine e(c);
        c.hvdcp = false;
        CHECK(e.start(Proto::Qc2, 9000, true) == Fail::None);
        for (int i = 0; i < 3500; i++) { c.now++; c.update_open(); e.service_hs(); }
        CHECK(e.state() == State::Negotiating);
        for (int i = 0; i < 20; i++) { c.now++; c.update_open(); e.poll(); }
        CHECK(e.state() == State::Failed);
    }
}

// The [FC] state line (fctrig::poll): the detection pass reads "VOOC detected vbus=...", not "failed ... reason=detected",
// because the row passes; a real failure keeps "failed" and its reason.
static void state_log_words() {
    const auto is = [](const char* a, const char* b) { char d[24]; return k2::strpack::unpack(a, d) == b; };
    CHECK(is(log_name(State::Failed, Fail::Detected), "detected"));
    CHECK(!log_is_failure(State::Failed, Fail::Detected));
    CHECK(is(log_name(State::Failed, Fail::NoResponse), "failed"));
    CHECK(log_is_failure(State::Failed, Fail::NoResponse));
    CHECK(is(log_name(State::Active, Fail::None), "active"));
    CHECK(!log_is_failure(State::Active, Fail::None));
    CHECK(is(log_name(State::Idle, Fail::Detected), "idle"));   // only a failed state turns into "detected"
    CHECK(is(log_name(State::Negotiating, Fail::None), "negotiating"));
}

static void qc3_step_not_learned_on_zero_move_or_unsettled() {
    // 1. adv == 0 on a probe batch must not latch qc3_learned_ (subsequent batch stays capped at kQc3ProbePulses == 4).
    {
        FakeCharger c;
        c.qc3_max_mv = 5000;   // ignores every up-pulse (adv == 0)
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 9000, true) == Fail::None);
        c.run(e, 6000);
        CHECK(c.qc3_batches.size() >= 2);
        for (const auto& b : c.qc3_batches) CHECK(b.n <= 4);
    }
    // 2. Small batch (n < kQc3BatchPulses) on a slow-slewing charger settles cleanly and does not corrupt qc3_step_mv_.
    {
        FakeCharger c;
        c.qc3_delay_ms = 200;
        c.slew_mv_per_s = 1000;
        Engine e(c);
        CHECK(e.start(Proto::Qc3, 5400, true) == Fail::None);   // 2 pulses (< kQc3BatchPulses == 4)
        c.run(e, 6000);
        CHECK(e.state() == State::Active);
        CHECK(e.set_target(9000, true) == Fail::None);
        c.run(e, 10000);
        CHECK(e.state() == State::Active);
        CHECK(c.vbus_mv() >= 8700 && c.vbus_mv() <= 9150);
    }
}

int main() {
    qc3_floor_above_target_is_held_active();
    qc3_without_floor_reaches_3v6();
    qc3_climbs_off_a_soft_floor();
    qc3_lossy_down_pulses_reach_3v6_without_a_floor();
    qc3_slow_fall_is_not_outrun(); qc3_slow_fall_with_lossy_pulses_reaches_3v6(); qc3_fast_fall_is_not_paced();
    qc3plus_names_no_floor();
    hv_lock_guard();
    state_log_words();
    paint_critical_follows_the_phase();
    service_hs_keeps_the_handshake_on_time_under_paints();
    service_hs_is_guarded_against_poll();
    service_hs_serves_only_the_qc_handshake();
    qc_redetect_waits_the_500ms_hold();
    refusals();
    inline_guard();
    qc2_9v();
    qc2_slow_ramp();
    no_hvdcp();
    plain_sources_are_not_qc();
    hvdcp_5v_needs_the_handshake_and_passes_with_it();
    overvoltage_aborts();
    ceiling_abort();
    stop_resets();
    qc2_retarget();
    qc3_class_b();
    qc3_class_a_cannot_reach_20v();
    qc3_class_a_dead_batches_end_the_20v_ramp_early(); qc3_a_lower_level_behind_an_unanswered_20v_ask_starts_at_once();
    qc3_class_b_slow_ramp_is_not_cut_off();
    qc3_walk();
    qc3_clamped_to_ceiling();
    qc3plus_walk();
    qc3plus_coarse_step_is_no_qc3plus();
    qc3plus_burst_stepping_charger_is_not_overdriven();
    qc3plus_down_steps_learnt_on_their_own();
    qc3plus_plain_descent_time();
    qc3plus_fine_steps_are_not_coarse();
    qc3plus_fine_step_ramps_9_to_12();
    qc3plus_real_overvoltage_still_aborts();
    qc3plus_realistic_chargers();
    qc3_coarse_step_chargers();
    qc3_waits_for_a_stable_vbus_near_the_target();
    qc3_sweep_points_read_the_nearest_level();
    qc3_fixed_levels_land_on_the_target();
    qc3_floor_ends_the_pulses_in_bounded_time();
    qc3_top_ends_the_pulses_in_bounded_time();
    qc3_toggling_level_does_not_stall_the_climb();
    qc3_toggling_level_reached_from_above();
    qc3plus_toggling_level_counts_as_arrived();
    qc3_wide_swing_is_not_a_level();
    qc3_last_steps_are_single_pulses();
    qc3_known_step_sends_all_but_the_last_pulse_at_once(); qc3_first_pulse_goes_out_at_the_ask();
    qc3_open_loop_bound_aborts_a_runaway();
    qc3plus_without_response_is_no_response();
    qc3plus_dead_batches_wait_shorter_after_the_first();
    qc3_5v_inside_vsafe5_that_ignores_the_pulse_is_done();
    qc3_5v_above_the_band_is_stepped_down_when_the_charger_answers();
    qc3_5v_outside_vsafe5_that_ignores_the_pulse_still_times_out();
    qc3_without_response_keeps_the_timeout();
    qc3plus_batches_shrink_near_the_target();
    qc3_deadband_never_swallows_a_suite_miss();
    afc_9v_and_12v();
    afc_no_answer_fails();
    afc_ends_on_the_first_unanswered_exchange();
    afc_retry_after_a_missed_ping_goes_on();
    afc_waits_for_the_dcp_short_to_open();
    afc_stops_waiting_for_a_short_that_never_opens();
    afc_without_a_short_pings_after_the_settle();
    fcp_9v();
    fcp_without_caps_fails();
    fcp_current_register_refused_still_switches();
    scp_flow();
    scp_keep_alive_loss_is_relative_to_the_target();
    scp_detect_only_reads_without_writing();
    scp_joins_a_live_fcp_session();
    scp_join_falls_back_to_the_strict_handshake();
    scp_join_needs_a_live_fcp_session();
    scp_join_waits_a_5v_baseline();
    qc3_session_takes_qc3plus_and_back();
    qc3plus_no_response_holds_for_qc3b();
    qc3_join_needs_a_qc3_session();
    qc3_joins_a_live_qc2_session();
    early_bias_runs_the_hvdcp_timer_before_the_start();
    early_bias_runs_the_afc_settle_before_the_start();
    early_bias_lets_go();
    qc3_join_that_moves_nothing_gets_the_full_handshake();
    scp_join_keeps_the_readback_judging();
    scp_down_set_below_an_output_floor_is_not_taken();
    scp_slow_descent_is_not_a_floor();
    scp_stop_above_the_target_ends_sooner_from_12v();
    scp_ramp_that_pauses_is_still_taken();
    scp_detect_only_still_rejects_a_non_scp_adapter();
    scp_detect_rejects_an_all_ones_type_byte();
    scp_detect_needs_a_valid_ack();
    scp_real_anker_bytes_are_detected();
    scp_low_voltage_writes_the_8bit_set_registers();
    scp_current_follows_the_request();
    scp_caps_are_kept_from_the_detect_session();
    scp_asks_up_to_the_reported_maximum_and_current();
    scp_cuktech_port_writes_2500_ma_for_the_5a_and_4500ma_rows();
    scp_without_caps_keeps_the_old_cap_and_current();
    scp_session_rereads_caps_and_refuses_above_them();
    scp_kept_detect_session_takes_the_next_rows(); scp_stop_on_a_held_session_releases_at_once(); accp_stop_at_5v_is_a_timeout_exit_not_a_reset(); accp_stop_above_5v_writes_5v_first(); accp_stop_above_5v_with_refused_write_resets(); accp_exit_is_only_for_active_accp_sessions(); accp_exit_then_the_next_session(); scp_kept_no_change_session_takes_a_lower_row(); scp_unkept_or_stale_sessions_release();
    scp_not_supported(); scp_down_target_with_unchanged_vbus_is_not_overvoltage();
    scp_acked_write_with_flat_vbus_ends_early(); scp_slow_start_and_small_steps_are_not_cut(); scp_fh22_ignored_16bit_set_is_set_not_taken();
    scp_fh22_follows_10v_through_the_multibyte_set(); scp_fh22_sweep_retargets_in_one_kept_session(); scp_readback_is_judged_with_vbus(); scp_points_under_a_proven_floor_end_sooner(); scp_short_set_follows_a_proven_write();
    unacked_rise_is_unsupported_afc();
    unacked_rise_is_unsupported_fcp();
    unacked_rise_is_unsupported_scp();
    unacked_no_handshake_is_unsupported_fcp_scp();
    unacked_rise_above_the_ceiling_is_still_overvoltage();
    acked_overshoot_is_still_overvoltage();
    scp_clamped_to_ceiling();
    vooc_ident_is_detected_and_nothing_is_answered();
    vooc_wake_forms_alternate();
    vooc_all_ones_frame_is_nothing_heard();
    vooc_other_commands_are_never_answered();
    vooc_vbus_above_5v5_aborts();
    vooc_never_inline();
    vooc_silent_caps_window();
    vooc_stop_releases();
    legacy_5v_steps_fit_the_cut_window();
    silent_5v_steps_fit_the_cut_window();
    vooc_silent_charger();
    vooc_listen_is_short_only_on_still_lines();
    vooc_wake_retries_until_the_adapter_clocks();
    vooc_wake_gives_up_after_the_last_try();
    vooc_silent_session_fits_the_derived_budget();
    svooc_silent_no_answer();
    vooc_overvoltage_aborts();
    qc3_step_not_learned_on_zero_move_or_unsettled();
    std::printf("test_fc_engine: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
