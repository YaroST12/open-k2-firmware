// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power guard (k2/guard/guard.hpp): each fuse rule, each limiter rule, each cut path and the service that joins them.
#include "test_util.h"
#include "k2/guard/guard.hpp"
#include "k2/guard/guard_wire.hpp"

using namespace k2;
using namespace k2::guard;

namespace {

Trip run(Fuse& f, std::uint32_t& now, std::uint32_t ms, int mv, int ma, std::uint32_t step = 20) {
    for (std::uint32_t t = 0; t < ms; t += step) {
        now += step;
        if (const Trip w = f.sample(now, mv, ma); w != Trip::None) return w;
    }
    return Trip::None;
}
FuseCfg oc(int ma, int delay, int fast = 200, int flags = 0) {
    FuseCfg c;
    c.oc_ma = std::uint16_t(ma); c.delay_ms = std::uint16_t(delay); c.fast_pct = std::uint8_t(fast); c.flags = std::uint8_t(flags);
    return c;
}

void test_valid() {
    FuseCfg c;
    CHECK_COND(!valid(c));                                   // no rule at all
    c.ov_mv = 12000; CHECK_COND(valid(c));
    c.uv_mv = 12000; CHECK_COND(!valid(c));
    c.uv_mv = 4500; CHECK_COND(valid(c));
    c.delay_ms = 0; CHECK_COND(!valid(c));
    c.delay_ms = 10000; CHECK_COND(valid(c));
    c.delay_ms = 10001; CHECK_COND(!valid(c));
    c.delay_ms = 1; c.fast_pct = 149; CHECK_COND(!valid(c));
    c.fast_pct = 201; CHECK_COND(!valid(c));
    LimitCfg l;
    CHECK_COND(!valid(l));
    l.tail_ma = 120; CHECK_COND(valid(l));
    l.start_ma = 120; CHECK_COND(!valid(l));
}

void test_ov_trips_on_the_first_sample_even_in_the_blanking_window() {
    Fuse f; std::uint32_t now = 1000;
    FuseCfg c; c.ov_mv = 9500;
    f.arm(c, now);
    CHECK_EQ(int(run(f, now, 100, 9500, 0)), int(Trip::None));
    CHECK_EQ(int(run(f, now, 20, 9501, 0)), int(Trip::Ov));
    CHECK_EQ(f.over_ms(), 0);
    CHECK_EQ(f.trip_mv(), 9501);
    CHECK_COND(f.state() == Fuse::State::Tripped);
    CHECK_EQ(int(run(f, now, 100, 20000, 0)), int(Trip::None));   // latched: one trip
}

void test_uv_needs_a_level_first_and_two_samples() {
    Fuse f; std::uint32_t now = 0;
    FuseCfg c; c.uv_mv = 8000;
    f.arm(c, now);
    CHECK_EQ(int(run(f, now, 2000, 0, 0)), int(Trip::None));      // a dark port is no trip
    CHECK_EQ(int(run(f, now, 200, 9000, 0)), int(Trip::None));
    CHECK_EQ(int(run(f, now, 20, 500, 0)), int(Trip::None));      // one bad reading
    CHECK_EQ(int(run(f, now, 100, 9000, 0)), int(Trip::None));
    CHECK_EQ(int(run(f, now, 40, 7900, 0)), int(Trip::Uv));
    CHECK_EQ(f.over_ms(), 20);
    f.arm(c, now);
    run(f, now, 1000, 9000, 0);
    f.forget_uv();                                               // switched off on purpose
    CHECK_EQ(int(run(f, now, 1000, 0, 0)), int(Trip::None));
}

void test_oc_fixed_delay_fast_threshold_and_blanking() {
    Fuse f; std::uint32_t now = 0;
    f.arm(oc(1000, 200), now);
    CHECK_EQ(int(run(f, now, 480, 5000, 5000)), int(Trip::None)); // inrush
    now += 20; f.sample(now, 5000, 500);
    CHECK_EQ(int(run(f, now, 200, 5000, 1500)), int(Trip::None));
    CHECK_EQ(int(run(f, now, 20, 5000, 1500)), int(Trip::Oc));    // the first sample over starts the clock: never early
    CHECK_EQ(f.over_ms(), 200);
    f.arm(oc(1000, 200), now);
    run(f, now, 600, 5000, 500);
    for (int i = 0; i < 20; i++) { CHECK_EQ(int(run(f, now, 160, 5000, 1500)), 0); CHECK_EQ(int(run(f, now, 20, 5000, 900)), 0); }
    CHECK_EQ(int(run(f, now, 20, 5000, 2000)), int(Trip::None));  // exactly 2x is not over it
    CHECK_EQ(int(run(f, now, 20, 5000, 2001)), int(Trip::OcFast));
    f.arm(oc(1000, 1), now);                                      // 1 ms cannot be promised: the first sample over
    run(f, now, 600, 5000, 500);
    CHECK_EQ(int(run(f, now, 20, 5000, 1001)), int(Trip::Oc));
}

void test_oc_inverse_time() {
    const auto time_at = [](int ma) {
        Fuse f; std::uint32_t now = 0;
        f.arm(oc(1000, 1000, 200, kFuseInverse), now);
        run(f, now, 600, 5000, 0);
        const std::uint32_t t0 = now;
        CHECK_EQ(int(run(f, now, 60000, 5000, ma)), int(Trip::Oc));
        return int(now - t0);
    };
    const int at2 = time_at(2000), at15 = time_at(1500), at12 = time_at(1200);
    CHECK_COND(at2 >= 1000 && at2 <= 1060);
    CHECK_COND(at15 >= 2350 && at15 <= 2500);                     // 3 / (2.25 - 1)
    CHECK_COND(at12 >= 6700 && at12 <= 7100);                     // 3 / (1.44 - 1)
    Fuse f; std::uint32_t now = 0;                                // it cools under the limit
    f.arm(oc(1000, 1000, 200, kFuseInverse), now);
    run(f, now, 600, 5000, 0);
    for (int i = 0; i < 10; i++) { CHECK_EQ(int(run(f, now, 800, 5000, 1900)), 0); CHECK_EQ(int(run(f, now, 5000, 5000, 0)), 0); }
}

void test_op_and_gap() {
    Fuse f; std::uint32_t now = 0;
    FuseCfg c; c.op_dw = 300; c.delay_ms = 100;                   // 30 W
    f.arm(c, now);
    run(f, now, 600, 20000, 1500);
    CHECK_EQ(int(run(f, now, 200, 20000, 1500)), int(Trip::None));
    now += 180;                                                   // a stalled loop is counted and shown
    f.sample(now, 20000, 1000);
    CHECK_EQ(f.gap_ms(), 180);
    CHECK_EQ(int(run(f, now, 120, 20000, 1501)), int(Trip::Op));
}

void test_ov_line_waits_for_a_lowered_output() {
    Fuse f; std::uint32_t now = 0;
    FuseCfg hi, lo; hi.ov_mv = 21300; lo.ov_mv = 5550;
    f.arm(hi, now);
    run(f, now, 1000, 20000, 0);
    f.rearm_lower(lo, now);
    CHECK_EQ(int(run(f, now, 4000, 12000, 0)), int(Trip::None));
    run(f, now, 100, 5100, 0);
    CHECK_EQ(int(run(f, now, 20, 5600, 0)), int(Trip::Ov));       // once under the new line it holds
    f.arm(hi, now);
    f.rearm_lower(lo, now);
    CHECK_EQ(int(run(f, now, 7900, 12000, 0)), int(Trip::None));
    CHECK_EQ(int(run(f, now, 200, 12000, 0)), int(Trip::Ov));     // an output that never comes down
}

Stop lrun(Limiter& l, std::uint32_t& now, std::uint32_t ms, int mv, int ma, bool meter = true, std::uint32_t step = 20) {
    for (std::uint32_t t = 0; t < ms; t += step) {
        now += step;
        if (const Stop s = l.sample(now, mv, ma, meter); s != Stop::None) return s;
    }
    return Stop::None;
}

void test_limit_energy_charge_time() {
    Limiter l; std::uint32_t now = 5;
    LimitCfg c; c.mwh = 10;                                       // 10 mWh at 10 W = 3.6 s
    l.arm(c, now);
    CHECK_EQ(int(lrun(l, now, 3580, 5000, 2000)), int(Stop::None));
    CHECK_EQ(int(lrun(l, now, 40, 5000, 2000)), int(Stop::Energy));
    CHECK_EQ(l.uwh(), 10000);
    CHECK_EQ(l.uah(), 2000);
    c = {}; c.mah = 1; l.arm(c, now);                             // 1 mAh at 2 A = 1.8 s
    CHECK_EQ(int(lrun(l, now, 1780, 9000, 2000)), int(Stop::None));
    CHECK_EQ(int(lrun(l, now, 40, 9000, 2000)), int(Stop::Charge));
    c = {}; c.secs = 2; c.mwh = 1000; l.arm(c, now);              // the first one wins; time runs without a meter too
    CHECK_EQ(int(lrun(l, now, 1980, 5000, 0, false)), int(Stop::None));
    CHECK_EQ(int(lrun(l, now, 40, 5000, 0, false)), int(Stop::Time));
    l.end(Stop::Time);
    CHECK_EQ(int(lrun(l, now, 40, 5000, 0)), int(Stop::None));
    CHECK_EQ(int(l.why()), int(Stop::Time));
}

void test_limit_tail() {
    LimitCfg c; c.tail_ma = 120; c.start_ma = 1000; c.tail_s = 60;
    Limiter l; std::uint32_t now = 0;
    l.arm(c, now);
    CHECK_EQ(int(lrun(l, now, 120000, 9000, 50)), int(Stop::None));   // never above the start level: not a tail
    lrun(l, now, 500, 9000, 1500);                                    // a spike does not arm it
    CHECK_COND(!l.peak());
    lrun(l, now, 500, 9000, 100);
    lrun(l, now, 2000, 9000, 1500);
    CHECK_COND(l.peak());
    CHECK_EQ(int(lrun(l, now, 30000, 9000, 100)), int(Stop::None));
    lrun(l, now, 600, 9000, 900);                                     // a short spike does not restart the 60 s
    CHECK_EQ(int(lrun(l, now, 29900, 9000, 100)), int(Stop::None));
    CHECK_EQ(int(lrun(l, now, 200, 9000, 100)), int(Stop::Tail));
    l.arm(c, now);
    lrun(l, now, 2000, 9000, 1500);
    lrun(l, now, 59000, 9000, 100);
    now += 30000;                                                     // a sample gap neither ends nor restarts it
    CHECK_EQ(int(l.sample(now, 9000, 100, true)), int(Stop::None));
    CHECK_EQ(l.tail_ms(), 59500);
    lrun(l, now, 1200, 9000, 300);                                    // more current for longer than a spike does
    CHECK_EQ(l.tail_ms(), 0);
    CHECK_EQ(int(lrun(l, now, 59000, 9000, 100)), int(Stop::None));
    CHECK_EQ(int(lrun(l, now, 5000, 0, 0, false)), int(Stop::None));  // no meter: held
    CHECK_EQ(int(lrun(l, now, 1000, 9000, 100)), int(Stop::Tail));
}

// ---- cuts through the service ------------------------------------------------------------------------------------------------
struct Bench {
    Service s;
    Facts f;
    int n[8] = {};
    Act last;
    Bench() { f.meter = true; f.host = true; f.cap_mv = 36000; f.mv = 9000; f.own = Own::Pd; f.ready = true; f.pos = 2; f.c_mv = f.r_mv = 9000; f.c_ma = 3000; s.poll(f); }
    void go(std::uint32_t ms) {
        for (std::uint32_t t = 0; t < ms; t += 20) {
            f.now += 20;
            const Act a = s.poll(f);
            if (a.k != Act::K::None) { n[int(a.k)]++; last = a; }
        }
    }
    int count(Act::K k) const { return n[int(k)]; }
    void dip() { const std::int32_t was = f.mv; f.mv = 0; go(200); f.mv = was; }   // VBUS away for 0.2 s
};

void test_cut_own_pd_releases_then_detaches_and_proves_it() {
    Bench b;
    FuseCfg c; c.ov_mv = 9500;
    CHECK_EQ(int(b.s.fuse_arm(c, false)), int(Res::Ok));
    b.go(1000);
    b.f.mv = 9700; b.go(20);
    CHECK_EQ(b.count(Act::K::Release), 1);                        // in the pass of the sample
    CHECK_COND(b.s.cut().state() == CutState::Release);
    b.f.mv = 5100; b.f.c_mv = 5000; b.go(140);
    CHECK_EQ(b.count(Act::K::Detach), 1);
    b.f.detached = true; b.f.mv = 3000; b.go(400);
    CHECK_COND(b.s.cut().state() == CutState::Detach);            // not proven yet
    b.f.mv = 100; b.go(140);
    CHECK_COND(b.s.cut().state() == CutState::Off);
    CHECK_COND(b.s.latched());
    CHECK_EQ(int(b.s.supply_set(5000, 1000, true)), int(Res::Tripped));
    b.s.fuse_reset();
    CHECK_COND(!b.s.latched());
    CHECK_COND(b.s.fuse().armed());
}

void test_cut_that_the_source_ignores_and_a_refused_detach() {
    Bench b;
    FuseCfg c; c.ov_mv = 9500;
    b.s.fuse_arm(c, false);
    b.f.mv = 9700; b.go(700);
    CHECK_EQ(b.count(Act::K::Detach), 1);                         // 600 ms for 5 V, then the Rd opens anyway
    b.go(5000);
    CHECK_COND(b.count(Act::K::Detach) >= 9);                     // the detach stays refused: asked again
    CHECK_COND(b.s.cut().state() == CutState::Failed);
    Bench d;
    d.s.fuse_arm(c, false);
    d.f.mv = 9700; d.go(20); d.f.mv = 5000; d.go(5600);
    CHECK_COND(d.s.cut().state() == CutState::At5V);              // the K2 lives from this port: 5 V is the best it can do
}

void test_cut_fast_charge() {
    Bench b; b.f.own = Own::Fc;
    LimitCfg l; l.secs = 1;
    b.s.limit_arm(l, false);
    b.go(1000);
    CHECK_EQ(b.count(Act::K::FcStop), 1);
    b.go(3100);
    CHECK_EQ(b.count(Act::K::Clamp), 1);                          // the release did not land: the D+/D- clamp
    b.f.mv = 5000; b.go(200);
    CHECK_COND(b.s.cut().state() == CutState::At5V);
    CHECK_EQ(int(b.s.limiter().why()), int(Stop::Time));
}

void test_cut_inline_alarm_is_silent_and_reset_is_limited() {
    for (const Own own : {Own::InlinePd, Own::InlineDpdm, Own::None}) {
        Bench b; b.f.own = own; b.f.ma = 2000;
        LimitCfg l; l.secs = 1;
        CHECK_EQ(int(b.s.limit_arm(l, false)), int(Res::Ok));
        b.go(200000);
        for (const int k : b.n) CHECK_EQ(k, 0);                   // the alarm never touches the link
        CHECK_COND(b.s.cut().state() == CutState::Alarm);
    }
    Bench b; b.f.own = Own::InlinePd; b.f.ma = 2000;
    LimitCfg l; l.secs = 1; l.flags = kFuseResetInline;
    CHECK_EQ(int(b.s.limit_arm(l, false)), int(Res::NeedConfirm));
    CHECK_EQ(int(b.s.limit_arm(l, true)), int(Res::Ok));
    b.go(1000); CHECK_EQ(b.count(Act::K::HardReset), 1);
    b.dip();                                                      // the Hard Reset takes VBUS away for a moment
    b.go(9700); CHECK_EQ(b.count(Act::K::HardReset), 1);
    b.go(200); CHECK_EQ(b.count(Act::K::HardReset), 2);
    b.dip();
    b.go(29600); CHECK_EQ(b.count(Act::K::HardReset), 2);         // a growing pause
    b.go(400); CHECK_EQ(b.count(Act::K::HardReset), 3);
    b.dip();
    b.go(200000); CHECK_EQ(b.count(Act::K::HardReset), 3);
    CHECK_EQ(b.count(Act::K::Clamp), 0);
    CHECK_COND(b.s.cut().state() == CutState::GaveUp);
    Bench d; d.f.own = Own::InlineDpdm; d.f.ma = 2000;
    d.s.limit_arm(l, true);
    d.go(1100); CHECK_EQ(d.count(Act::K::Clamp), 1);
    d.f.ma = 10; d.go(10000);
    CHECK_EQ(d.count(Act::K::Clamp), 1);
    CHECK_COND(d.s.cut().state() == CutState::Off);               // it stayed away
}

// A K2 reboot under a running charge knows no contract. A CC line in Rp still takes a Hard Reset (unanswered, it harms
// nothing); D+/D- is clamped where a fast-charge session is seen, where no CC line could carry one, or after a Hard Reset
// that changed nothing.
void test_inline_owner() {
    CHECK_COND(inline_own(true, false, false) == Own::InlinePd);
    CHECK_COND(inline_own(false, false, true) == Own::InlinePd);
    CHECK_COND(inline_own(false, true, true) == Own::InlineDpdm);
    CHECK_COND(inline_own(false, false, false) == Own::InlineDpdm);
    CHECK_COND(inline_own(true, true, true) == Own::InlinePd);
}

void test_a_hard_reset_that_changes_nothing_clamps() {
    LimitCfg l; l.secs = 1; l.flags = kFuseResetInline;
    Bench b; b.f.own = Own::InlinePd; b.f.ma = 2000;
    b.s.limit_arm(l, true);
    b.go(1100); CHECK_EQ(b.count(Act::K::HardReset), 1);
    b.go(10200);                                                  // VBUS never moved
    CHECK_EQ(b.count(Act::K::HardReset), 1);
    CHECK_EQ(b.count(Act::K::Clamp), 1);
}

// "Off" (shell, web or key) sends no more inline resets; a cut of the K2's own output still finishes.
void test_off_ends_the_remaining_resets() {
    LimitCfg l; l.secs = 1; l.flags = kFuseResetInline;
    for (const bool by_fuse : {false, true}) {
        Bench b; b.f.own = Own::InlinePd; b.f.ma = 2000;
        b.s.limit_arm(l, true);
        b.go(1100); CHECK_EQ(b.count(Act::K::HardReset), 1);
        b.dip();
        if (by_fuse) b.s.fuse_off();
        else b.s.limit_off();
        CHECK_COND(!b.s.cut().busy());
        b.go(200000);
        CHECK_EQ(b.count(Act::K::HardReset), 1);
        CHECK_EQ(b.count(Act::K::Clamp), 0);
    }
    Bench f;                                                      // a fuse's trip, the resets on D+/D-
    FuseCfg c = oc(1000, 100); c.flags = kFuseResetInline;
    f.f.own = Own::InlineDpdm;
    f.s.fuse_arm(c, true);
    f.go(600); f.f.ma = 1500; f.go(400);
    CHECK_EQ(f.count(Act::K::Clamp), 1);
    f.s.fuse_off();
    f.go(200000);
    CHECK_EQ(f.count(Act::K::Clamp), 1);
    Bench g; g.f.own = Own::InlinePd; g.f.ma = 2000;              // during the pause
    g.s.limit_arm(l, true);
    g.go(1100);
    CHECK_EQ(int(g.s.limit_arm(l, true)), int(Res::Busy));
    CHECK_EQ(int(g.s.fuse_arm(c, true)), int(Res::Busy));
    CHECK_EQ(int(g.s.supply_set(5000, 1000, true)), int(Res::Busy));
    g.s.supply_off();                                             // no supply runs: nothing of the cut's
    CHECK_COND(g.s.cut().busy());
    g.s.limit_off();
    CHECK_EQ(int(g.s.supply_set(5000, 1000, true)), int(Res::Inline));
    CHECK_EQ(int(g.s.limit_arm(l, true)), int(Res::Ok));
    Bench h;                                                      // the K2's own contract
    FuseCfg ov; ov.ov_mv = 9500;
    h.s.fuse_arm(ov, false);
    h.f.mv = 9700; h.go(20);
    h.s.fuse_off();
    h.f.mv = 5100; h.go(800);
    CHECK_COND(h.count(Act::K::Detach) >= 1);
}

// What the banner may claim of a finished cut, true of the ports as they are.
void test_say_of_a_finished_cut() {
    CHECK_COND(say_of(CutState::Off, 0, 0) == Say::Off);
    CHECK_COND(say_of(CutState::Off, 2, 10) == Say::Stopped);      // behind a reset link: the K2 switched no output off
    CHECK_COND(say_of(CutState::At5V, 0, 500) == Say::At5V);
    CHECK_COND(say_of(CutState::Alarm, 0, 2000) == Say::Unplug);
    CHECK_COND(say_of(CutState::Alarm, 0, 20) == Say::Nothing);
    CHECK_COND(say_of(CutState::GaveUp, 3, 2000) == Say::Unplug);
    CHECK_COND(say_of(CutState::Failed, 0, 0) == Say::Unplug);
    Bench b;                                                      // whose words the banner opens with
    CHECK_COND(ended_rule(b.s) == Rule::None);
    LimitCfg l; l.secs = 1;
    b.s.limit_arm(l, false); b.go(1100);
    CHECK_COND(ended_rule(b.s) == Rule::Limit);
    static pd::SourceCaps caps;
    caps = {};
    caps.valid = true; caps.num_pdos = 1;
    caps.pdos[0] = {pd::PdoType::Fixed, 0x0801912C, 5000, 5000, 3000, 15000};
    static pd::SourceCaps no_epr;
    Bench u; u.f.caps = &caps; u.f.info = &no_epr; u.f.mv = u.f.c_mv = u.f.r_mv = 5000; u.f.pos = 1; u.go(20);
    CHECK_EQ(int(u.s.supply_set(5000, 1000, false)), int(Res::Ok)); u.go(200);
    u.s.supply_off(); u.go(200);
    CHECK_COND(ended_rule(u.s) == Rule::None);                    // switched off by hand: no banner
    Bench g; g.f.caps = &caps; g.f.info = &no_epr; g.f.mv = g.f.c_mv = g.f.r_mv = 5000; g.f.pos = 1; g.go(20);
    CHECK_EQ(int(g.s.supply_set(5000, 1000, false)), int(Res::Ok)); g.go(200);
    g.f.busy = true; g.go(100);
    CHECK_COND(ended_rule(g.s) == Rule::Supply);                  // stopped by itself, not by a limit
    Bench t;
    FuseCfg c; c.ov_mv = 9500;
    t.s.fuse_arm(c, false); t.f.mv = 9700; t.go(20);
    CHECK_COND(ended_rule(t.s) == Rule::Fuse);
}

void test_retry_is_limited_and_never_after_an_overvoltage() {
    Bench b;
    FuseCfg c = oc(1000, 100); c.retries = 2; c.retry_s = 5; c.ov_mv = 12000;
    CHECK_EQ(int(b.s.fuse_arm(c, false)), int(Res::NeedConfirm));
    CHECK_EQ(int(b.s.fuse_arm(c, true)), int(Res::Ok));
    for (int i = 0; i < 4; i++) {
        b.f.detached = false; b.f.ready = true; b.f.mv = 9000; b.f.ma = 1500; b.f.c_mv = b.f.r_mv = 9000;
        b.go(700);
        b.f.detached = true; b.f.ready = false; b.f.mv = 0; b.f.ma = 0; b.go(1000);
        CHECK_COND(b.s.cut().state() == CutState::Off);
        b.go(5000);
        CHECK_EQ(b.count(Act::K::Attach), i < 2 ? i + 1 : 2);
        if (i == 0) { CHECK_EQ(b.last.mv, 9000); CHECK_EQ(b.last.ma, 3000); }
    }
    CHECK_COND(b.s.latched());
    Bench d;
    d.s.fuse_arm(c, true);
    d.f.mv = 13000; d.go(700); d.f.detached = true; d.f.mv = 0; d.go(20000);
    CHECK_EQ(d.count(Act::K::Attach), 0);
}

// From an open Rd the attach ends at 5 V: the held level is asked for once the contract stands. Then the old cut is history.
void test_retry_raises_to_the_held_level() {
    Bench b;
    FuseCfg c = oc(1000, 100); c.retries = 1; c.retry_s = 5;
    b.s.fuse_arm(c, true);
    b.go(600);
    b.f.ma = 1500; b.f.ready = false; b.f.c_mv = 0; b.go(700);    // the trip lands inside a transition: no level just then
    b.f.detached = true; b.f.mv = 0; b.f.ma = 0; b.go(1000);
    CHECK_COND(b.s.cut().state() == CutState::Off);
    b.go(5000);
    CHECK_EQ(b.count(Act::K::Attach), 1);
    b.f.detached = false; b.go(400);
    CHECK_EQ(b.count(Act::K::Attach), 1);
    b.f.mv = b.f.c_mv = b.f.r_mv = 5000; b.f.ready = true; b.go(1000);
    CHECK_EQ(b.count(Act::K::Attach), 2);
    CHECK_EQ(b.last.mv, 9000);
    CHECK_COND(b.s.cut().state() == CutState::Idle);
    b.f.mv = b.f.c_mv = b.f.r_mv = 9000; b.go(20000);
    CHECK_EQ(b.count(Act::K::Attach), 2);
    CHECK_COND(b.s.fuse().armed());
}

// The link latches "inline" on any current above 50 mA. The guard's own output is exempt, and nothing else is.
void test_own_output_exempts_the_load_only_while_the_guard_owns_it() {
    Bench b;                               // the K2's own 9 V contract, nothing armed: the ordinary rule
    CHECK_COND(!b.s.own_output());
    FuseCfg c = oc(1000, 100); c.retries = 1; c.retry_s = 5;
    b.s.fuse_arm(c, true); b.go(600);
    CHECK_COND(b.s.own_output());
    b.f.busy = true; b.go(20); CHECK_COND(!b.s.own_output());         // a charger test keeps its load guard
    b.f.busy = false; b.go(600); CHECK_COND(b.s.own_output());
    b.f.ma = 1500; b.go(300); CHECK_COND(b.s.own_output());           // tripped: up to the end of the cut
    b.f.detached = true; b.f.ready = false; b.f.own = Own::None; b.f.mv = b.f.ma = 0; b.go(1000);
    CHECK_COND(b.s.cut().state() == CutState::Off);
    CHECK_COND(b.s.own_output());                                     // the retry pause
    for (int i = 0; i < 300 && !b.count(Act::K::Attach); i++) { b.go(20); CHECK_COND(b.s.own_output()); }
    b.f.detached = false; b.go(400); CHECK_COND(b.s.own_output());    // the attach itself
    b.f.own = Own::InlinePd; b.go(20); CHECK_COND(!b.s.own_output()); // a far sink's Request: its contract, not ours
    Bench d;                               // latched for good: a device plugged in later is a far sink again
    d.s.fuse_arm(oc(1000, 100), true); d.go(600); d.f.ma = 1500; d.go(300);
    d.f.detached = true; d.f.ready = false; d.f.own = Own::None; d.f.mv = d.f.ma = 0; d.go(1000);
    CHECK_COND(d.s.latched());
    CHECK_COND(!d.s.own_output());
    Bench e;                               // a limit armed with no contract of the K2's own
    LimitCfg l; l.secs = 600; e.f.own = Own::None; e.f.ready = false; e.go(20);
    e.s.limit_arm(l, true); e.go(1000);
    CHECK_COND(!e.s.own_output());
}

void test_a_run_stands_the_guard_down_and_marks() {
    Bench b;
    FuseCfg c; c.ov_mv = 9500;
    b.s.fuse_arm(c, false);
    LimitCfg l; l.secs = 1; b.s.limit_arm(l, false);
    CHECK_EQ(int(b.s.marks()), Service::kMarkFuse | Service::kMarkLimit);
    b.f.busy = true; b.f.mv = 20000; b.go(3000);
    for (const int k : b.n) CHECK_EQ(k, 0);
    CHECK_EQ(int(b.s.fuse_arm(c, false)), int(Res::Busy));
    b.f.busy = false; b.f.mv = 9000; b.go(20);
    CHECK_EQ(b.count(Act::K::Release), 1);                        // the limit it reached meanwhile
    Service r;
    r.rebooted(Service::kMarkLimit | Service::kMarkSupply | Service::kMarkFuse);
    CHECK_EQ(int(r.limiter().why()), int(Stop::Reboot));
    CHECK_EQ(int(r.supply().why()), int(End::Reboot));
    CHECK_COND(r.rebooted_fuse() && !r.fuse().armed());
    CHECK_COND(r.cut().busy());                                   // a supply that was on goes off at the boot
}

void test_fast_path_and_trace() {
    Bench b;
    FuseCfg c; c.ov_mv = 9500;
    b.s.fuse_arm(c, false);
    b.go(1000);
    CHECK_COND(!b.s.fast(b.f.now + 10, 9400, 5));
    CHECK_COND(b.s.fast(b.f.now + 20, 9600, 7));                  // between two passes
    CHECK_COND(!b.s.fast(b.f.now + 30, 9700, 7));
    b.f.now += 20; b.f.mv = 9800;
    b.go(400);
    CHECK_EQ(b.count(Act::K::Release), 1);
    TracePoint t[kTracePre + kTracePost];
    CHECK_EQ(b.s.trace(t), kTracePre + kTracePost);
    CHECK_EQ(b.s.trace_trip(), kTracePre);
    CHECK_EQ(t[kTracePre - 1].mv, 9600);
    CHECK_EQ(t[kTracePre - 2].mv, 9400);
    CHECK_EQ(t[kTracePre].mv, 9800);
}

void test_a_level_change_opens_the_inrush_window_a_trim_does_not() {
    Bench b;
    FuseCfg c = oc(1000, 1); c.blank_ms = 500;
    b.s.fuse_arm(c, false);
    b.go(1000);
    b.f.r_mv = 15000; b.f.ma = 1500; b.go(480);
    CHECK_EQ(b.count(Act::K::Release), 0);
    b.f.ma = 500; b.go(1000);
    b.f.r_mv = 15040; b.f.ma = 1500; b.go(20);
    CHECK_EQ(b.count(Act::K::Release), 1);
}

// The wire (Cmd::Guard): the config structs travel as they are, a refusal is the result byte, the blocks keep their length.
void test_wire() {
    using namespace k2::guard::wire;
    Bench b;
    std::uint8_t out[58] = {};
    std::uint8_t arm[2 + kFuseCfgBytes] = {kFuseArm, 0, 0, 150, 0, 10};
    CHECK_EQ(req_len(kFuseArm), sizeof arm);
    arm[6] = 0x1C; arm[7] = 0x25;                                 // 9500 mV
    arm[14] = 100; arm[16] = 0xF4; arm[17] = 1;                   // 100 ms, 500 ms
    CHECK_EQ(handle(b.s, arm, out), kFuseBytes);
    CHECK_EQ(int(out[1]), int(Res::Ok));
    CHECK_EQ(int(out[12]), int(Fuse::State::Armed));
    CHECK_EQ(b.s.fuse().cfg().ov_mv, 9500);
    CHECK_EQ(b.s.fuse().cfg().delay_ms, 100);
    CHECK_EQ(b.s.fuse().cfg().blank_ms, 500);
    b.f.mv = 9700; b.go(400);
    const std::uint8_t st[2] = {kStatus, kFuse};
    handle(b.s, st, out);
    CHECK_EQ(int(out[12]), int(Fuse::State::Tripped)); CHECK_EQ(int(out[13]), int(Trip::Ov));
    CHECK_EQ(out[32] | out[33] << 8, 9700);
    CHECK_COND(out[2] & 8);
    const std::uint8_t tr[2] = {kTrace, 0};
    CHECK_EQ(handle(b.s, tr, out), 3 + 6 * std::size_t(out[2]));
    CHECK_EQ(int(out[0]), 1 + kTracePost); CHECK_EQ(int(out[1]), 1);
    const std::uint8_t tr2[2] = {kTrace, 200};
    CHECK_EQ(handle(b.s, tr2, out), 3);
    std::uint8_t lim[2 + kLimitCfgBytes] = {kLimitArm, 0};
    CHECK_EQ(handle(b.s, lim, out), kLimitBytes);
    CHECK_EQ(int(out[1]), int(Res::BadArg));
    const std::uint8_t on[6] = {kSupplySet, 1, 0x88, 0x13, 0xE8, 3};
    CHECK_EQ(handle(b.s, on, out), kSupplyBytes);
    CHECK_EQ(int(out[1]), int(Res::Tripped));
    for (const std::uint8_t op : {9, 255}) CHECK_EQ(req_len(op), 0);
    // cut_ms is said only for a cut that ended with the output down or at 5 V, and only when it fits its field.
    const std::uint8_t lst[2] = {kStatus, kLimit};
    LimitCfg l; l.secs = 1; l.flags = kFuseResetInline;
    Bench off; off.f.own = Own::InlinePd; off.f.ma = 2000;
    off.s.limit_arm(l, true);
    off.go(1100); off.dip(); off.f.ma = 0; off.go(10000);
    handle(off.s, lst, out);
    CHECK_EQ(int(out[4]), int(CutState::Off));
    CHECK_COND((out[6] | out[7] << 8) > 9000);
    Bench up; up.f.own = Own::InlinePd; up.f.ma = 2000;
    up.s.limit_arm(l, true);
    up.go(1100); for (int i = 0; i < 3; i++) { up.dip(); up.go(95000); }
    handle(up.s, lst, out);
    CHECK_EQ(int(out[4]), int(CutState::GaveUp));
    CHECK_EQ(out[6] | out[7] << 8, 0);
}

}  // namespace

int main() {
    test_wire();
    test_valid();
    test_ov_trips_on_the_first_sample_even_in_the_blanking_window();
    test_uv_needs_a_level_first_and_two_samples();
    test_oc_fixed_delay_fast_threshold_and_blanking();
    test_oc_inverse_time();
    test_op_and_gap();
    test_ov_line_waits_for_a_lowered_output();
    test_limit_energy_charge_time();
    test_limit_tail();
    test_cut_own_pd_releases_then_detaches_and_proves_it();
    test_cut_that_the_source_ignores_and_a_refused_detach();
    test_cut_fast_charge();
    test_cut_inline_alarm_is_silent_and_reset_is_limited();
    test_inline_owner();
    test_a_hard_reset_that_changes_nothing_clamps();
    test_off_ends_the_remaining_resets();
    test_say_of_a_finished_cut();
    test_retry_is_limited_and_never_after_an_overvoltage();
    test_retry_raises_to_the_held_level();
    test_own_output_exempts_the_load_only_while_the_guard_owns_it();
    test_a_run_stands_the_guard_down_and_marks();
    test_fast_path_and_trace();
    test_a_level_change_opens_the_inrush_window_a_trim_does_not();
    return test_report("test_guard");
}
