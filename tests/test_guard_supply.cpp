// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The bench supply (k2/guard/supply.hpp) against a source and a load that behave: the object it picks, the voltage loop, the
// current limit, and every way the output goes off.
#include <algorithm>
#include <cstdlib>

#include "test_util.h"
#include "k2/guard/guard.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/pd_sink.hpp"

using namespace k2;
using namespace k2::guard;

namespace {

pd::Pdo fixed(int mv, int ma, std::uint32_t flags = 0) { return {pd::PdoType::Fixed, std::uint16_t(mv), std::uint16_t(mv), std::uint16_t(ma), flags | std::uint32_t(mv / 50) << 10 | std::uint32_t(ma / 10), std::uint32_t(mv / 1000 * ma)}; }
pd::Pdo pps(int lo, int hi, int ma) { return {pd::PdoType::Pps, std::uint16_t(lo), std::uint16_t(hi), std::uint16_t(ma), 0xC0000000u | std::uint32_t(hi / 100) << 17 | std::uint32_t(lo / 100) << 8 | std::uint32_t(ma / 50), 0}; }
pd::Pdo avs(int lo, int hi, int w) { return {pd::PdoType::Avs, std::uint16_t(lo), std::uint16_t(hi), 5000, 0xD0000000u | std::uint32_t(hi / 100) << 17 | std::uint32_t(lo / 100) << 8 | std::uint32_t(w), std::uint32_t(w) * 1000}; }

// A source behind a cable: tracks a Request 60 ms later, its own offset, a series resistance, an optional PPS current limit; a
// resistive load (0 = open).
struct Rig {
    Service s;
    Facts f;
    pd::SourceCaps caps, info;
    int offset_mv = 0, r_mohm = 0, load_mohm = 0;
    bool limits = false, answers = true, reject = false, attached = false;
    int out = 0, req_mv = 0, req_ma = 0, pos = 0, max_req = 0, max_v = 0, max_no_load_req = 0;
    std::uint32_t done_at = 0, detaches = 0, releases = 0, attaches = 0, requests = 0;
    Rig() {
        caps.valid = true;
        caps.pdos = {fixed(5000, 3000, 1u << 23), fixed(9000, 3000), fixed(15000, 3000), fixed(20000, 3000), pps(5000, 11000, 3000), pps(5000, 21000, 3000)};
        caps.num_pdos = 6;
        info = caps;
        info.epr = true;
        info.num_pdos = 9;
        info.pdos[7] = fixed(28000, 5000);
        info.pdos[8] = avs(15000, 28000, 140);
        f.meter = f.host = true;
        f.cap_mv = 36000;
        f.now = 100000;
        s.poll(f);
    }
    void ask(int p, int mv, int ma) {
        requests++;
        if (reject) return;
        pos = p; req_mv = mv; req_ma = ma;
        max_req = std::max(max_req, mv);
        if (p >= 8) { caps = info; f.epr = true; f.info = nullptr; }
        f.r_mv = std::uint16_t(mv);
        f.negotiating = true; f.ready = false;
        done_at = f.now + 60;
    }
    // The source sends a new list on a held contract. The sink engine answers it first (pd_sink, answer_reannounce): the held
    // level looked up by voltage in the new list, else 5 V.
    void reannounce(std::initializer_list<pd::Pdo> list) {
        const pd::PdoType held = caps.pdos[std::size_t(pos - 1)].type;
        std::uint8_t n = 0;
        for (const pd::Pdo& d : list) caps.pdos[n++] = d;
        caps.num_pdos = n;
        const pd::Choice c = pd::lookup_held(caps, std::uint16_t(req_mv), std::uint16_t(req_ma), held);
        ask(c.pos ? c.pos : 1, c.pos ? req_mv : 5000, c.pos ? req_ma : 3000);
        requests--;
    }
    bool from(int level_mv) const {                  // the supply's level is an object of the list in force that gives it
        const Level& l = s.supply().level();
        if (!l.pos || l.pos > caps.num_pdos) return false;
        const pd::Pdo& d = caps.pdos[std::size_t(l.pos - 1)];
        return d.type == l.type && (l.step ? level_mv >= d.min_mv && level_mv <= d.max_mv : d.max_mv == l.mv);
    }
    void step() {
        f.now += 20;
        if (f.negotiating && std::int32_t(f.now - done_at) >= 0) {
            f.negotiating = false; f.ready = true; f.pos = std::uint8_t(pos); f.c_mv = std::uint16_t(req_mv); f.c_ma = std::uint16_t(req_ma);
            f.caps = &caps; f.own = Own::Pd; f.detached = false; out = req_mv + (req_mv > 5000 || pos > 4 ? offset_mv : 0);
        }
        const int open = attached ? out : 0;
        int i = load_mohm ? int(std::int64_t(open) * 1000 / (load_mohm + r_mohm)) : 0;
        if (limits && i > req_ma) i = req_ma;
        f.ma = i;
        f.mv = load_mohm ? std::min(open - i * r_mohm / 1000, int(std::int64_t(i) * load_mohm / 1000)) : open;
        max_v = std::max(max_v, int(f.mv));
        if (i < 100) max_no_load_req = std::max(max_no_load_req, req_mv);
        const Act a = s.poll(f);
        CHECK_COND(s.own_output() || f.ma <= 50 || f.own == Own::InlinePd);   // pd::Link would latch inline and drop the Rd under the load
        switch (a.k) {
        case Act::K::Attach: attaches++; if (answers) { attached = true; ask(1, 5000, 3000); requests--; done_at = f.now + 400; } break;
        case Act::K::Request: ask(a.pos, a.mv, a.ma); break;
        case Act::K::Release: releases++; if (attached && f.ready) { ask(1, 5000, 3000); requests--; } break;
        case Act::K::Detach: detaches++; attached = false; f.detached = true; f.ready = f.negotiating = false; f.own = Own::None; f.c_mv = 0; break;
        default: break;
        }
    }
    void go(std::uint32_t ms) { for (std::uint32_t t = 0; t < ms; t += 20) step(); }
    Res on(int mv, int ma, bool confirm = true) { return s.supply_set(std::uint16_t(mv), std::uint16_t(ma), confirm); }
    bool is_on() const { return s.supply().state() == SupplyState::On; }
    int err() const { return std::abs(int(f.mv) - s.supply().goal_mv()); }
};

// A Variable or Battery offer gives no chosen voltage: no level of the supply comes from one.
void test_pick_takes_no_variable_or_battery() {
    Rig r;
    r.caps.pdos = {fixed(5000, 3000, 1u << 23), pd::Pdo{pd::PdoType::Variable, 9000, 15000, 3000, 2u << 30, 45000},
                   pd::Pdo{pd::PdoType::Battery, 9000, 15000, 0, 1u << 30, 45000}};
    r.caps.num_pdos = 3;
    r.f.caps = &r.caps;
    r.f.info = nullptr;
    for (const int mv : {9000, 12000, 15000, 20000}) {
        const Level l = pick(r.f, std::uint16_t(mv), 1000);
        CHECK_EQ(l.pos, 1); CHECK_EQ(l.mv, 5000);
    }
}

void test_pick() {
    Rig r;
    r.f.caps = &r.caps; r.f.info = &r.info;
    Level l = pick(r.f, 9000, 2000);
    CHECK_EQ(int(l.type), int(pd::PdoType::Pps)); CHECK_EQ(l.mv, 9000);
    l = pick(r.f, 12010, 2000); CHECK_EQ(l.pos, 6); CHECK_EQ(l.mv, 12000);     // PPS steps, never above the setpoint
    l = pick(r.f, 9000, 500); CHECK_EQ(l.ma, 1000);                              // a PPS source need not limit below 1 A
    l = pick(r.f, 25040, 3000); CHECK_EQ(l.pos, 9); CHECK_EQ(l.mv, 25000); CHECK_EQ(l.step, 100);
    l = pick(r.f, 18000, 4500); CHECK_EQ(l.pos, 9);                              // AVS carries what the PPS cannot
    l = pick(r.f, 4000, 1000); CHECK_EQ(l.pos, 0);                               // nothing at or under it
    r.f.info = nullptr;
    l = pick(r.f, 25000, 3000); CHECK_EQ(l.pos, 4); CHECK_EQ(l.mv, 20000); CHECK_EQ(l.step, 0);   // the nearest fixed level under it
    r.f.info = &r.info; r.f.cap_mv = 20000;
    l = pick(r.f, 19000, 4500); CHECK_COND(l.hi <= 20000);
    r.info.pdos[8] = avs(15000, 48000, 240); r.f.cap_mv = 36000;
    CHECK_EQ(pick(r.f, 36000, 1000).mv, 36000);
}

void test_confirm_rules() {
    Rig r;
    CHECK_EQ(int(r.on(5000, 1000, false)), int(Res::Ok));
    r.go(3000);
    CHECK_COND(r.is_on());
    CHECK_EQ(int(r.on(9000, 1000, false)), int(Res::NeedConfirm));
    CHECK_EQ(int(r.on(9000, 1000, true)), int(Res::Ok));
    r.go(3000);
    CHECK_EQ(int(r.on(8000, 1000, false)), int(Res::Ok));                        // down needs none
    r.go(3000);
    CHECK_EQ(int(r.on(36020, 1000, true)), int(Res::BadArg));                    // the unit's ceiling
    CHECK_EQ(int(r.on(3200, 1000, true)), int(Res::BadArg));
    r.f.own = Own::InlinePd; r.s.poll(r.f);
    Rig i; i.f.own = Own::InlinePd; i.s.poll(i.f);
    CHECK_EQ(int(i.on(5000, 1000, true)), int(Res::Inline));
}

void test_cv_corrects_an_offset_and_stops_in_the_dead_band() {
    for (const int off : {-120, -60, 0, 60, 120}) {
        Rig r; r.offset_mv = off;
        r.on(12000, 2000);
        r.go(8000);
        CHECK_COND(r.is_on());
        CHECK_COND(r.max_no_load_req <= 12040);                                  // no load: two steps above the setpoint at most
        if (off >= -40) CHECK_COND(r.err() <= 20);
        const auto n = r.requests;
        r.go(20000);
        CHECK_EQ(r.requests, n);                                                 // settled: silent
        CHECK_COND(r.s.supply().mode() == Mode::Cv);
        if (off >= -40) CHECK_COND(r.s.supply().settle_ms() > 0);
    }
}

void test_cv_cable_drop_and_a_load_that_leaves() {
    Rig r; r.r_mohm = 150; r.load_mohm = 6000;                                   // 2 A at 12 V: 300 mV in the cable
    r.on(12000, 3000);
    r.go(8000);
    CHECK_COND(r.err() <= 20);
    CHECK_COND(r.s.supply().trim_mv() >= 280);
    r.load_mohm = 0; r.go(400);
    CHECK_EQ(r.req_mv, 12000);                                                   // back at once, not one window later
    CHECK_COND(r.is_on());
    r.r_mohm = 1000; r.load_mohm = 6000; r.go(20000);                            // 2 V of drop: the trim stops at 5 %
    CHECK_COND(r.req_mv <= 12600);
    CHECK_COND(r.max_v <= 12600);
}

void test_cc_by_the_source_does_not_wind_up() {
    Rig r; r.limits = true; r.load_mohm = 4000;                                  // 12 V would be 3 A
    r.on(12000, 2000);
    r.go(10000);
    CHECK_COND(r.is_on());
    CHECK_COND(r.s.supply().mode() == Mode::Cc);
    CHECK_EQ(r.s.supply().trim_mv(), 0);
    CHECK_EQ(r.f.ma, 2000);
    r.load_mohm = 12000; r.go(3000);
    CHECK_COND(r.s.supply().mode() == Mode::Cv);
    CHECK_COND(r.max_v <= 12040);
}

void test_cc_by_walking_down_and_back() {
    Rig r; r.load_mohm = 0;
    r.on(12000, 500);                                                            // under 1 A the source need not limit
    r.go(3000);
    r.load_mohm = 18000; r.go(12000);                                            // 667 mA at 12 V
    CHECK_COND(r.is_on());
    CHECK_COND(r.s.supply().mode() == Mode::Cc);
    CHECK_COND(r.f.ma <= 535 && r.f.ma >= 440);
    r.load_mohm = 100000; r.go(20000);
    CHECK_COND(r.s.supply().mode() == Mode::Cv);
    CHECK_COND(r.err() <= 20);
    CHECK_COND(r.max_req <= 12040);
}

void test_fuse_behind_the_supply() {
    Rig r; r.on(12000, 1000); r.go(3000);
    r.load_mohm = 4000; r.go(200);                                               // 3 A: past the fast threshold
    CHECK_EQ(int(r.s.supply().why()), int(End::Fuse));
    CHECK_EQ(int(r.s.supply_fuse().why()), int(Trip::OcFast));
    r.go(2000);
    CHECK_COND(r.s.cut().state() == CutState::Off);
    CHECK_EQ(int(r.on(5000, 1000)), int(Res::Tripped));
    r.s.fuse_reset();
    CHECK_EQ(int(r.on(5000, 1000)), int(Res::Ok));
    Rig v; v.on(12000, 1000); v.go(3000);
    v.out = 13000; v.go(20);                                                     // 12 V + 5 % + 0.3 V = 12.9 V
    CHECK_EQ(int(v.s.supply_fuse().why()), int(Trip::Ov));
    Rig p; p.on(5000, 500); p.go(3000);                                          // no room to walk: 700 mA at the range's 5 V floor
    p.load_mohm = 7200; p.go(5000);
    CHECK_EQ(int(p.s.supply_fuse().why()), int(Trip::Oc));
}

void test_down_and_up_and_below_5v() {
    Rig r; r.on(20000, 1000); r.go(3000);
    CHECK_COND(r.is_on());
    r.on(5000, 1000, false); r.go(3000);
    CHECK_COND(r.is_on()); CHECK_COND(r.err() <= 20);
    Rig l; l.caps.pdos[4] = pps(3300, 11000, 3000);
    l.on(3300, 1000, false); l.go(3000);                                         // the attach's 5 V is no over-voltage
    CHECK_COND(l.is_on()); CHECK_EQ(l.f.mv, 3300);
}

void test_epr_range_waits_for_the_list() {
    Rig r; r.on(24000, 2000); r.go(2000);
    CHECK_COND(r.s.supply().state() == SupplyState::List);
    r.f.info = &r.info; r.go(3000);
    CHECK_COND(r.is_on());
    CHECK_EQ(r.pos, 9);
    CHECK_EQ(int(r.f.mv), 24000);
    Rig n; n.on(24000, 2000); n.go(9000);                                        // it never comes: the fixed level under it
    CHECK_COND(n.is_on()); CHECK_EQ(n.s.supply().goal_mv(), 20000);
    CHECK_EQ(n.s.supply_fuse().cfg().ov_mv, 21300);
}

void test_every_end_goes_off() {
    const auto off = [](Rig& r, End why) {
        r.go(3000);
        CHECK_EQ(int(r.s.supply().why()), int(why));
        CHECK_COND(!r.s.supply().on());
        CHECK_COND(!r.s.supply_fuse().armed());
        CHECK_EQ(r.releases, 1);
        CHECK_COND(r.detaches >= 1);
        CHECK_COND(r.s.cut().state() == CutState::Off);
    };
    { Rig r; r.on(9000, 1000); r.go(3000); r.s.supply_off(); off(r, End::User); }
    { Rig r; r.on(9000, 1000); r.go(3000); r.f.host = false; off(r, End::HostGone); }
    { Rig r; r.on(9000, 1000); r.go(3000); r.f.resets++; off(r, End::SourceReset); }
    { Rig r; r.on(9000, 1000); r.go(3000); r.caps.num_pdos = 1; off(r, End::ListChanged); }                        // 5 V alone
    { Rig r; r.on(9000, 1000); r.go(3000); r.f.ready = false; off(r, End::Lost); }
    { Rig r; r.on(9000, 1000); r.go(3000); LimitCfg l; l.secs = 1; r.s.limit_arm(l, false); off(r, End::Limit); }
    { Rig r; r.reject = true; r.attached = true; r.f.ready = true; r.f.caps = &r.caps; r.f.pos = 1; r.f.c_mv = 5000; r.f.own = Own::Pd;
      r.on(9000, 1000); r.go(3000); CHECK_EQ(int(r.s.supply().why()), int(End::Refused)); }
    { Rig r; r.answers = false; r.on(9000, 1000); r.go(14000); CHECK_EQ(int(r.s.supply().why()), int(End::NoSource)); CHECK_EQ(r.attaches, 1); }
    { Rig r; r.on(3500, 1000); r.go(9000); CHECK_EQ(int(r.s.supply().why()), int(End::NoLevel)); CHECK_COND(r.f.detached); }
    { Rig r; r.on(9000, 1000); r.go(3000); r.f.busy = true; r.go(100); CHECK_EQ(int(r.s.supply().why()), int(End::Busy)); CHECK_EQ(r.releases, 0); }
}

// A source that lists SVID 0x2717 sends another list a second after the attach, once the K2's own vendor chain is over: the
// AVS range goes, a PPS range joins and the widest one gives less.
#define BEFORE_CHAIN fixed(5000, 3000), fixed(9000, 3000), fixed(15000, 3000), fixed(20000, 3000), avs(9000, 20000, 60), \
    pps(5000, 11000, 3000), pps(4500, 21000, 3000)
#define AFTER_CHAIN fixed(5000, 3000), fixed(9000, 3000), fixed(15000, 3000), fixed(20000, 3000), pps(5000, 11000, 3000), \
    pps(5000, 16000, 3000), pps(4500, 20000, 2750)
void offer(Rig& r, std::initializer_list<pd::Pdo> list) {
    std::uint8_t n = 0;
    for (const pd::Pdo& d : list) r.caps.pdos[n++] = d;
    r.caps.num_pdos = n;
}

void test_a_new_list_picks_the_level_again() {
    for (const int mv : {5000, 9000}) {                                          // from a detached K2
        Rig r; offer(r, {BEFORE_CHAIN});
        r.on(mv, 1000); r.go(2000);
        CHECK_COND(r.is_on());
        r.reannounce({AFTER_CHAIN});
        r.go(3000);
        CHECK_COND(r.is_on()); CHECK_EQ(int(r.s.supply().why()), int(End::None));
        CHECK_COND(r.from(mv)); CHECK_EQ(r.pos, int(r.s.supply().level().pos));
        CHECK_COND(r.err() <= 20); CHECK_COND(r.max_v <= mv + 40);
        CHECK_EQ(r.releases, 0); CHECK_EQ(r.detaches, 0);
        CHECK_COND(r.s.supply_fuse().armed());
    }
    Rig q; offer(q, {BEFORE_CHAIN}); q.on(9000, 1000);                           // with its own Request still in flight
    while (q.s.supply().state() != SupplyState::Set || !q.f.negotiating) q.step();
    q.reannounce({AFTER_CHAIN}); q.go(3000);
    CHECK_COND(q.is_on()); CHECK_COND(q.from(9000)); CHECK_COND(q.err() <= 20);
    Rig a; a.on(16000, 1000); a.go(3000);                                        // the engine's answer is 5 V: AVS has the level
    a.reannounce({fixed(5000, 3000), fixed(15000, 3000), fixed(20000, 3000), avs(9000, 20000, 60), pps(5000, 11000, 3000)});
    a.go(3000);
    CHECK_COND(a.is_on()); CHECK_EQ(int(a.s.supply().level().type), int(pd::PdoType::Avs));
    CHECK_EQ(int(a.f.mv), 16000); CHECK_COND(a.max_v <= 16040); CHECK_EQ(a.releases, 0);
    CHECK_EQ(a.s.supply_fuse().cfg().ov_mv, 17100);
}

void test_a_new_list_that_no_longer_covers_ends_the_run() {
    const auto ends = [](Rig& r, int set_mv) {
        r.go(3000);
        CHECK_EQ(int(r.s.supply().why()), int(End::ListChanged));
        CHECK_COND(!r.s.supply().on()); CHECK_COND(!r.s.supply_fuse().armed());
        CHECK_COND(r.max_v <= set_mv + 40);
        CHECK_COND(r.s.cut().state() == CutState::Off);
    };
    { Rig r; r.on(16000, 1000); r.go(3000);                                      // volts: the fixed 15 V under it is not the level
      r.reannounce({fixed(5000, 3000), fixed(15000, 3000), pps(5000, 11000, 3000)}); ends(r, 16000); }
    { Rig r; offer(r, {BEFORE_CHAIN}); r.on(9000, 3000); r.go(3000);             // amps: less than it gave
      r.reannounce({fixed(5000, 3000), pps(5000, 11000, 2000), pps(4500, 20000, 2750)}); ends(r, 9000); }
    { Rig r; offer(r, {fixed(5000, 3000), pps(5000, 11000, 3000), pps(4500, 21000, 3000)});   // 5 A asked of a 3 A source:
      r.on(9000, 5000); r.go(3000); r.reannounce({AFTER_CHAIN}); r.go(3000);                     // what it gave has to stay
      CHECK_COND(r.is_on()); CHECK_COND(r.from(9000)); }
}

void test_a_new_list_keeps_the_current_limit() {
    Rig r; r.on(12000, 500); r.go(3000);
    r.load_mohm = 18000; r.go(12000);                                            // walked down to hold 500 mA
    CHECK_COND(r.s.supply().mode() == Mode::Cc);
    const int walked = r.req_mv;
    r.max_req = 0;
    r.reannounce({fixed(5000, 3000), pps(5000, 16000, 3000), pps(5000, 20000, 3000)});
    r.go(400);
    CHECK_COND(r.s.supply().mode() == Mode::Cc);
    CHECK_COND(r.max_req <= walked + 100);
    r.go(5000);
    CHECK_COND(r.is_on()); CHECK_COND(r.f.ma <= 540);
}

// The K2 already holds a higher contract when the supply starts: VBUS still on its way down is no over-voltage of the new level.
void test_a_start_under_a_higher_contract() {
    const auto held = [](Rig& r) { r.attached = true; r.ask(3, 15000, 1000); r.requests--; r.go(200); CHECK_EQ(int(r.f.mv), 15000); };
    { Rig r; held(r); r.on(9000, 1000); r.go(3000);
      CHECK_EQ(int(r.s.supply().why()), int(End::None)); CHECK_COND(r.is_on()); CHECK_COND(r.err() <= 20);
      r.out = 11000; r.go(20); CHECK_EQ(int(r.s.supply_fuse().why()), int(Trip::Ov)); }           // the new line, once under it
    { Rig r; held(r); r.on(9000, 1000); r.out = 17000; r.go(20);                                  // above what was held: at once
      CHECK_EQ(int(r.s.supply().why()), int(End::Fuse)); CHECK_EQ(int(r.s.supply_fuse().why()), int(Trip::Ov)); }
}

// The real link verdict (pd::Link) fed the way ui_hot does it, and the owner the way guard_hw does it.
struct Linked : Rig {
    pd::Link link;
    std::uint32_t far_requests = 0;
    int far_ma = 0, hard = 0;              // a device's own draw; Hard Resets and clamps the guard asked for
    void pass(std::uint32_t ms) {
        for (std::uint32_t t = 0; t < ms; t += 20) {
            step();
            pd::LinkInput in;
            in.now_ms = f.now; in.vbus_known = in.current_known = true;
            in.vbus_mv = far_ma ? 5000 : f.mv; in.current_ma = f.ma + far_ma; in.cc = 1; in.requests = far_requests;
            in.own_contract = f.own == Own::Pd && f.ready;
            in.self_supply_ma = s.own_output() ? pd::kOwnOutputMa : 0;
            link.update(in);
            if (link.inline_mode()) { f.own = Own::InlinePd; f.ready = f.negotiating = false; }   // the driver drops its own contract
            const auto c = s.cut().state();
            if (c == CutState::Clamp || c == CutState::Pause) hard++;
        }
    }
};

void test_a_far_sink_still_latches_inline() {
    { Linked r; r.pass(500); CHECK_COND(!r.link.inline_mode());        // supply off, the K2 asked for nothing: a draw is a device
      r.far_ma = 100; r.pass(100); CHECK_COND(r.link.inline_mode()); CHECK_EQ(int(r.link.inline_cause()), int(pd::InlineCause::Load));
      CHECK_EQ(int(r.on(5000, 1000)), int(Res::Inline)); }
    { Linked r; r.far_ma = 10; r.pass(500); r.far_requests = 1; r.pass(40);                         // supply off, its PD Request
      CHECK_COND(r.link.inline_mode()); CHECK_EQ(int(r.link.inline_cause()), int(pd::InlineCause::Request)); }
    { Linked r; r.on(9000, 2000); r.pass(3000); r.load_mohm = 9000; r.pass(3000);                    // on, with a 1 A load of its own
      CHECK_COND(r.is_on()); CHECK_COND(!r.link.inline_mode()); CHECK_COND(r.f.ma > 900);
      const std::uint32_t rel = r.releases, det = r.detaches, req = r.requests, att = r.attaches;
      r.far_requests = 1; r.pass(60);                                                               // a device makes its own contract
      CHECK_COND(r.link.inline_mode()); CHECK_EQ(int(r.link.inline_cause()), int(pd::InlineCause::Request));
      CHECK_COND(!r.s.supply().on()); CHECK_EQ(int(r.s.supply().why()), int(End::Inline));
      CHECK_COND(!r.s.own_output()); CHECK_COND(!r.s.supply_fuse().armed());
      r.pass(10000);                                                                                // and the K2 stays silent
      CHECK_COND(r.releases == rel && r.detaches == det && r.requests == req && r.attaches == att);
      CHECK_EQ(r.hard, 0); CHECK_COND(r.s.cut().state() == CutState::Alarm);
      CHECK_EQ(int(r.on(5000, 1000)), int(Res::Inline)); }
    { Linked r; r.on(5000, 1000); r.pass(3000); r.s.supply_off(); r.pass(1000);                      // after the cut the rule is back
      CHECK_COND(r.s.cut().state() == CutState::Off); CHECK_COND(!r.s.own_output());
      r.f.detached = false; r.far_ma = 100; r.pass(100);
      CHECK_COND(r.link.inline_mode()); CHECK_EQ(int(r.link.inline_cause()), int(pd::InlineCause::Load)); }
}

void test_a_refused_trim_keeps_the_level() {
    Rig r; r.r_mohm = 150; r.load_mohm = 6000;
    r.on(12000, 3000); r.go(900);
    r.reject = true;
    r.go(1500);
    CHECK_COND(r.s.supply().on());
    CHECK_EQ(r.f.c_mv, 12000);
    r.reject = false; r.go(8000);
    CHECK_COND(r.err() <= 20);
}

}  // namespace

int main() {
    test_pick();
    test_pick_takes_no_variable_or_battery();
    test_confirm_rules();
    test_cv_corrects_an_offset_and_stops_in_the_dead_band();
    test_cv_cable_drop_and_a_load_that_leaves();
    test_cc_by_the_source_does_not_wind_up();
    test_cc_by_walking_down_and_back();
    test_fuse_behind_the_supply();
    test_down_and_up_and_below_5v();
    test_epr_range_waits_for_the_list();
    test_every_end_goes_off();
    test_a_far_sink_still_latches_inline();
    test_a_refused_trim_keeps_the_level();
    test_a_new_list_picks_the_level_again();
    test_a_new_list_that_no_longer_covers_ends_the_run();
    test_a_new_list_keeps_the_current_limit();
    test_a_start_under_a_higher_contract();
    return test_report("test_guard_supply");
}
