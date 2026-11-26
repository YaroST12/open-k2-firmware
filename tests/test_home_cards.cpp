// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Home 2c pure parts: the hero quantity cycle, the contract power, the peak / sag tracker and its texts, and the
// right-column card cycler (dwell, offset, skip, no duplicate, Wh / Ah alternation, reset, freeze, the force seam).
#include <cstring>
#include "test_util.h"
#include "k2/ui/home_cards.hpp"

using namespace k2;
using namespace k2::home;

static int ci(Card c) { return static_cast<int>(c); }

static void test_hero_cycle() {
    CHECK_EQ(static_cast<int>(next(Qty::W)), static_cast<int>(Qty::V));
    CHECK_EQ(static_cast<int>(next(Qty::V)), static_cast<int>(Qty::A));
    CHECK_EQ(static_cast<int>(next(Qty::A)), static_cast<int>(Qty::W));
    CHECK_EQ(static_cast<int>(prev(Qty::W)), static_cast<int>(Qty::A));
    CHECK_EQ(static_cast<int>(prev(Qty::V)), static_cast<int>(Qty::W));
    CHECK_EQ(static_cast<int>(prev(Qty::A)), static_cast<int>(Qty::V));
    // The stored byte: 0 (and anything unknown) is W, the migration-safe default.
    CHECK_EQ(static_cast<int>(qty_from(0)), static_cast<int>(Qty::W));
    CHECK_EQ(static_cast<int>(qty_from(1)), static_cast<int>(Qty::V));
    CHECK_EQ(static_cast<int>(qty_from(2)), static_cast<int>(Qty::A));
    CHECK_EQ(static_cast<int>(qty_from(3)), static_cast<int>(Qty::W));
    // The ledger rows keep W, V, A order without the hero.
    const Ledger w = ledger_of(Qty::W), v = ledger_of(Qty::V), a = ledger_of(Qty::A);
    CHECK_EQ(static_cast<int>(w.row[0]), static_cast<int>(Qty::V));
    CHECK_EQ(static_cast<int>(w.row[1]), static_cast<int>(Qty::A));
    CHECK_EQ(static_cast<int>(v.row[0]), static_cast<int>(Qty::W));
    CHECK_EQ(static_cast<int>(v.row[1]), static_cast<int>(Qty::A));
    CHECK_EQ(static_cast<int>(a.row[0]), static_cast<int>(Qty::W));
    CHECK_EQ(static_cast<int>(a.row[1]), static_cast<int>(Qty::V));
}

static void test_contract_power() {
    ProtoInfo p;
    p.kind = ProtoKind::PdFixed; p.mv = 20000; p.ma = 5000;
    CHECK_EQ(contract_mw(p), 100000u);                 // PD fixed: V x I
    p.kind = ProtoKind::PdEpr; p.mv = 28000; p.ma = 5000;
    CHECK_EQ(contract_mw(p), 140000u);
    p = {}; p.kind = ProtoKind::Pps; p.lo_mv = 3300; p.hi_mv = 21000; p.ma = 5000; p.mv = 9200;
    CHECK_EQ(contract_mw(p), 105000u);                 // PPS: the APDO's maximum
    p = {}; p.kind = ProtoKind::Avs; p.lo_mv = 15000; p.hi_mv = 28000; p.mw = 140000; p.ma = 5000;
    CHECK_EQ(contract_mw(p), 140000u);                 // AVS: its PDP
    p = {}; p.kind = ProtoKind::TypeC; p.mv = 5000; p.ma = 3000;
    CHECK_EQ(contract_mw(p), 15000u);                  // Type-C: 5 V x the Rp current
    for (ProtoKind k : {ProtoKind::Qc2, ProtoKind::Qc3, ProtoKind::Fcp, ProtoKind::Scp, ProtoKind::Svooc, ProtoKind::Dcp,
                        ProtoKind::None, ProtoKind::Unknown, ProtoKind::Detecting}) {
        p = {}; p.kind = k; p.mv = 9000; p.ma = 2000; p.hi_mv = 12000;
        CHECK_EQ(contract_mw(p), 0u);                  // no power rating for the legacy protocols
    }
    p = {}; p.kind = ProtoKind::PdFixed; p.mv = 20000;
    CHECK_EQ(contract_mw(p), 0u);                      // current unknown: no rating
}

static void test_sag_level() {
    ProtoInfo p;
    p.kind = ProtoKind::PdFixed; p.mv = 20000; p.ma = 5000;
    CHECK_EQ(sag_level_mv(p, 0), 20000u);              // the fixed PDO's volts
    p = {}; p.kind = ProtoKind::Pps; p.mv = 9200; p.lo_mv = 3300; p.hi_mv = 21000;
    CHECK_EQ(sag_level_mv(p, 0), 9200u);               // the requested level
    p = {}; p.kind = ProtoKind::Avs; p.mv = 15000; p.lo_mv = 15000; p.hi_mv = 28000;
    CHECK_EQ(sag_level_mv(p, 0), 15000u);
    p = {}; p.kind = ProtoKind::Qc3; p.lo_mv = 3600; p.hi_mv = 12000;
    CHECK_EQ(sag_level_mv(p, 9200), 9200u);           // the level the K2's own trigger holds
    CHECK_EQ(sag_level_mv(p, 0), 0u);                  // a phone's QC3 steps are not heard: no level
    p = {}; p.kind = ProtoKind::Qc2; p.mv = 9000;
    CHECK_EQ(sag_level_mv(p, 0), 9000u);               // decoded from the data lines
    p = {}; p.kind = ProtoKind::TypeC; p.mv = 4000; p.ma = 3000;
    CHECK_EQ(sag_level_mv(p, 0), 5000u);               // a Type-C or BC1.2 source is a 5 V source
    p = {}; p.kind = ProtoKind::Dcp; p.mv = 5000;
    CHECK_EQ(sag_level_mv(p, 0), 5000u);
    for (ProtoKind k : {ProtoKind::Fcp, ProtoKind::Scp, ProtoKind::Svooc, ProtoKind::Ufcs, ProtoKind::None,
                        ProtoKind::Unknown, ProtoKind::Detecting}) {
        p = {}; p.kind = k; p.mv = 9000;               // a level rounded from VBUS itself is no level
        CHECK_EQ(sag_level_mv(p, 0), 0u);
    }
    p = {}; p.kind = ProtoKind::PdFixed; p.measured = true; p.mv = 9000;
    CHECK_EQ(sag_level_mv(p, 0), 0u);
}

static void test_peaks_and_sag() {
    Extremes e;
    CHECK_EQ(e.peak_mw(), 0u);
    CHECK_EQ(e.has_sag() ? 1 : 0, 0);
    e.sample(20000, 1000, 20000, 20000);
    e.sample(19800, -3000, -59400, 20000);             // reverse flow: magnitudes
    e.sample(19900, 2000, 39800, 20000);
    CHECK_EQ(e.peak_mw(), 59400u);
    CHECK_EQ(e.peak_ma(), 3000u);
    CHECK_EQ(e.has_sag() ? 1 : 0, 1);
    CHECK_EQ(e.sag_bp(), 100u);                        // (20 - 19.8) / 20 = 1.00 %
    CHECK_EQ(e.sag_level_mv(), 20000u);
    e.sample(18000, 40, 720, 20000);                   // 50 mA or less: not counted
    CHECK_EQ(e.sag_bp(), 100u);
    e.sample(18000, 51, 918, 20000);
    CHECK_EQ(e.sag_bp(), 1000u);                       // 10.00 %
    e.sample(20500, 2000, 41000, 20000);               // above the level: no dip, never a negative sag
    CHECK_EQ(e.sag_bp(), 1000u);
    e.sample(8280, 2000, 16560, 9200);                 // a new contract: the worst dip stays with its level
    CHECK_EQ(e.sag_bp(), 1000u);
    CHECK_EQ(e.sag_level_mv(), 20000u);
    e.sample(8000, 2000, 16000, 9200);                 // 13.04 % of 9.2 V is worse
    CHECK_EQ(e.sag_bp(), 1304u);
    CHECK_EQ(e.sag_level_mv(), 9200u);
    e.sample(5000, 2000, 10000, 0);                    // no level in force: no sag sample
    CHECK_EQ(e.sag_bp(), 1304u);
    e.reset();
    CHECK_EQ(e.peak_mw(), 0u);
    CHECK_EQ(e.peak_ma(), 0u);
    CHECK_EQ(e.has_sag() ? 1 : 0, 0);
    // A flat contract still reads a sag: 0.0 % at its level.
    e.sample(20100, 1000, 20100, 20000);
    CHECK_EQ(e.has_sag() ? 1 : 0, 1);
    CHECK_EQ(e.sag_bp(), 0u);
}

static void test_card_texts() {
    char b[16];
    fmt_sag(b, 100, 20000); CHECK_STR(b, "1.0% 20V");
    fmt_sag(b, 0, 20000); CHECK_STR(b, "0.0% 20V");
    fmt_sag(b, 1200, 9200); CHECK_STR(b, "12% 9.2V");
    fmt_sag(b, 1304, 9200); CHECK_STR(b, "13% 9.2V");
    fmt_sag(b, 994, 9200); CHECK_STR(b, "9.9% 9.2V");
    fmt_sag(b, 996, 9200); CHECK_STR(b, "10% 9.2V");    // rounds into the integer form
    fmt_sag(b, 950, 11400); CHECK_STR(b, "9.5% 11V");   // 10 characters would not fit: the level drops its decimal
    fmt_sag(b, 1500, 11400); CHECK_STR(b, "15% 11.4V");
    fmt_sag(b, 10000, 28000); CHECK_STR(b, "100% 28V");
    fmt_sag(b, 25, 5000); CHECK_STR(b, "0.3% 5V");
    for (uint32_t bp : {0u, 5u, 994u, 996u, 1500u, 9999u, 10000u})
        for (uint32_t mv : {3300u, 5000u, 9200u, 11400u, 20000u, 21000u, 28000u, 48000u}) {
            const int n = fmt_sag(b, bp, mv);
            CHECK_COND(n <= kSagChars);
            CHECK_EQ(static_cast<int>(std::strlen(b)), n);
        }
    fmt_drop(b, 123); CHECK_STR(b, "0.123V");
    fmt_drop(b, 2500); CHECK_STR(b, "2.500V");
    fmt_drop(b, 0); CHECK_STR(b, "0.000V");
}



// DROP: the cable_r two-point idea on the live reading: the idle reference, then at least 1 A more.
static void test_drop_state() {
    using S = DropState;
    CHECK_EQ(static_cast<int>(drop_of(false, true, 20000, 50, 19800, 3000).state), static_cast<int>(S::None));   // not live
    CHECK_EQ(static_cast<int>(drop_of(true, false, 0, 0, 19800, 3000).state), static_cast<int>(S::NoIdle));
    CHECK_EQ(static_cast<int>(drop_of(true, true, 20000, 100, 19950, 1050).state), static_cast<int>(S::NeedLoad));   // 0.95 A more
    const Drop d = drop_of(true, true, 20000, 100, 19877, -1100);    // |I| counts: 1.0 A more
    CHECK_EQ(static_cast<int>(d.state), static_cast<int>(S::Value));
    CHECK_EQ(d.mv, 123u);
    CHECK_EQ(drop_of(true, true, 20000, 100, 20050, 2000).mv, 0u);  // a rise is no drop: 0, never a sign
    // The Home DROP box value: the two-point drop, else the idle or settled level minus VBUS once current flows.
    CHECK_EQ(drop_mv(true, true, 20000, 100, 0, 19877, 1100), 123u);
    CHECK_EQ(drop_mv(true, true, 20000, 100, 0, 19950, 500), 50u);     // under the step: idle reference
    CHECK_EQ(drop_mv(true, false, 0, 0, 20000, 19900, 500), 100u);     // no idle: the settled level
    CHECK_EQ(drop_mv(true, false, 0, 0, 20000, 19900, 50), 0u);        // no current
    CHECK_EQ(drop_mv(false, true, 20000, 100, 0, 19877, 1100), 0u);    // not live
    // Every text of the card fits its 74 px (font 16: 9 characters; font 12: 12).
    char t[12];
    CHECK_EQ(fmt_drop(t, 9999) <= 9, 1);
}

// The level the sag is measured against only counts once it has held kSettleMs: a new contract's level arrives before VBUS
// has ramped to it (5 V -> 20 V would read as a 75 % sag under load), and a PPS step moves it for a moment.
static void test_settled_level() {
    SettledLevel s;
    CHECK_EQ(s.update(1000, 20000), 0u);                          // just seen
    CHECK_EQ(s.update(1000 + SettledLevel::kSettleMs - 1, 20000), 0u);
    CHECK_EQ(s.update(1000 + SettledLevel::kSettleMs, 20000), 20000u);
    CHECK_EQ(s.update(5000, 9000), 0u);                           // a new level starts over
    CHECK_EQ(s.update(5000 + SettledLevel::kSettleMs, 9000), 9000u);
    CHECK_EQ(s.update(9000, 0), 0u);                              // none known: none, at once
    CHECK_EQ(s.update(9100, 9000), 0u);
    s.reset();
    CHECK_EQ(s.update(20000, 9000), 0u);
    // The sag tracker sees no dip while the level settles.
    Extremes x;
    SettledLevel lv;
    x.sample(5100, 2000, 10200, lv.update(0, 20000));             // 5 V still on the wire, 20 V just accepted
    CHECK_EQ(x.has_sag() ? 1 : 0, 0);
}


// Attention: drive update() every 100 ms with a steady input, then disturb one signal.
struct AttIn { int32_t v = 20000, cc1 = 1650, cc2 = 70; uint32_t peak = 10000; };
static uint32_t att_run(Attention &a, uint32_t t, uint32_t dur, const AttIn &in) {
    for (uint32_t end = t + dur; t < end; t += 100) a.update(t, true, in.v, in.cc1, in.cc2, in.peak);
    return t;
}
static void test_attention() {
    Attention a;
    AttIn in;
    // The quiet start: a jump inside the first 2 s is only learnt.
    uint32_t t = att_run(a, 1000, 1000, in);
    in.v = 15000;
    t = att_run(a, t, 500, in);
    CHECK_EQ(ci(a.want()), ci(Card::Count));
    a.reset();
    in = AttIn{};
    t = att_run(a, t, 3000, in);
    CHECK_EQ(ci(a.want()), ci(Card::Count));             // steady: nothing
    // VBUS 20 V -> 19.6 V: 400 mV, under 2.5 % of 20 V (500 mV): nothing. 19.4 V: DROP.
    in.v = 19600; t = att_run(a, t, 300, in);
    CHECK_EQ(ci(a.want()), ci(Card::Count));
    in.v = 19400; t = att_run(a, t, 100, in);
    CHECK_EQ(ci(a.want()), ci(Card::Drop));
    // It holds 5 s after the signal settles (the average catches up, then the hold runs out).
    in.v = 20000; t = att_run(a, t, 100, in);
    CHECK_EQ(ci(a.want()), ci(Card::Drop));
    t = att_run(a, t, 6000, in);
    CHECK_EQ(ci(a.want()), ci(Card::Count));
    // At 5 V the floor is 250 mV.
    a.reset(); in = AttIn{}; in.v = 5100;
    t = att_run(a, t, 3000, in);
    in.v = 4900; t = att_run(a, t, 100, in);
    CHECK_EQ(ci(a.want()), ci(Card::Count));
    in.v = 4800; t = att_run(a, t, 100, in);
    CHECK_EQ(ci(a.want()), ci(Card::Drop));
    // CC: 150 mV off its average -> LINES; a weaker card never takes over DROP, DROP takes over LINES.
    a.reset(); in = AttIn{};
    t = att_run(a, t, 3000, in);
    in.cc1 = 1450; t = att_run(a, t, 100, in);
    CHECK_EQ(ci(a.want()), ci(Card::Lines));
    in.cc1 = 1650; in.peak = 20000; t = att_run(a, t, 100, in);   // a new peak: weaker than LINES
    CHECK_EQ(ci(a.want()), ci(Card::Lines));
    in.v = 18000; t = att_run(a, t, 100, in);
    CHECK_EQ(ci(a.want()), ci(Card::Drop));
    in.cc2 = 400; t = att_run(a, t, 100, in);                     // LINES moves while DROP holds: DROP stays
    CHECK_EQ(ci(a.want()), ci(Card::Drop));
    // PEAK: 10 % and at least 0.5 W above the last announced peak.
    a.reset(); in = AttIn{};
    t = att_run(a, t, 3000, in);
    in.peak = 10900; t = att_run(a, t, 100, in);
    CHECK_EQ(ci(a.want()), ci(Card::Count));
    in.peak = 11000; t = att_run(a, t, 100, in);
    CHECK_EQ(ci(a.want()), ci(Card::Peak));
    t = att_run(a, t, 4000, in);
    in.peak = 12200; t = att_run(a, t, 100, in);                  // re-armed by the next 10 %
    t = att_run(a, t, 4000, in);
    CHECK_EQ(ci(a.want()), ci(Card::Peak));
    t = att_run(a, t, 1100, in);
    CHECK_EQ(ci(a.want()), ci(Card::Count));
    a.reset(); in = AttIn{}; in.peak = 100;
    t = att_run(a, t, 3000, in);
    in.peak = 400; t = att_run(a, t, 100, in);                    // +300 % but under 0.5 W: noise at no load
    CHECK_EQ(ci(a.want()), ci(Card::Count));
    // A line without a reading is not watched; it is learnt once it has one.
    a.reset(); in = AttIn{}; in.cc2 = -1;
    t = att_run(a, t, 3000, in);
    in.cc2 = 3300; t = att_run(a, t, 100, in);
    CHECK_EQ(ci(a.want()), ci(Card::Count));
    // A gap (Home off screen) starts the quiet window over; not live clears the card.
    in.cc2 = 70; in.v = 20000;
    t = att_run(a, t, 3000, in);
    in.v = 9000; t = att_run(a, t + 5000, 500, in);
    CHECK_EQ(ci(a.want()), ci(Card::Count));
    t = att_run(a, t, 2000, in);
    in.v = 20000; t = att_run(a, t, 100, in);
    CHECK_EQ(ci(a.want()), ci(Card::Drop));
    a.update(t, false, 0, -1, -1, 0);
    CHECK_EQ(ci(a.want()), ci(Card::Count));
}

int main() {
    test_settled_level();
    test_drop_state();
    test_hero_cycle();
    test_contract_power();
    test_sag_level();
    test_peaks_and_sag();
    test_card_texts();
    test_attention();
    return test_report("test_home_cards");
}
