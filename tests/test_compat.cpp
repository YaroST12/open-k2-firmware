// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the pure Compat prediction engine (k2/twin/compat.hpp).
#include "k2/twin/compat.hpp"

#include "k2/pd/pd_sink.hpp"
#include "test_util.h"

using namespace k2;

static std::uint32_t fixed_pdo(std::uint16_t mv, std::uint16_t ma) {
    return (std::uint32_t(mv / 50u) << 10) | std::uint32_t(ma / 10u);
}
static std::uint32_t pps_pdo(std::uint16_t lo_mv, std::uint16_t hi_mv, std::uint16_t ma) {
    return 0xC0000000u | (std::uint32_t(hi_mv / 100u) << 17) | (std::uint32_t(lo_mv / 100u) << 8) | std::uint32_t(ma / 50u);
}
static std::uint32_t var_pdo(std::uint16_t lo_mv, std::uint16_t hi_mv, std::uint16_t ma) {
    return 0x80000000u | (std::uint32_t(hi_mv / 50u) << 20) | (std::uint32_t(lo_mv / 50u) << 10) | std::uint32_t(ma / 10u);
}
static std::uint32_t epr_avs_pdo(std::uint16_t lo_mv, std::uint16_t hi_mv, std::uint16_t pdp_w) {
    return 0xD0000000u | (std::uint32_t(hi_mv / 100u) << 17) | (std::uint32_t(lo_mv / 100u) << 8) | std::uint32_t(pdp_w & 0xFFu);
}

static pd::SourceCaps make_caps(std::initializer_list<std::uint32_t> words) {
    pd::SourceCaps c;
    c.valid = true;
    c.spec_rev = 2;
    std::size_t i = 0;
    for (std::uint32_t w : words) {
        if (i >= c.pdos.size()) break;
        c.pdos[i++] = pd::decode_pdo(w);
    }
    c.num_pdos = static_cast<std::uint8_t>(i);
    c.epr = c.num_pdos > 7;
    return c;
}

static twin::Twin make_twin(std::initializer_list<std::uint32_t> sink_words) {
    twin::Twin t;
    std::size_t i = 0;
    for (std::uint32_t w : sink_words) {
        if (i >= t.pdos.size()) break;
        t.pdos[i++] = w;
    }
    t.num_pdos = static_cast<std::uint8_t>(i);
    return t;
}

static void test_builtin_and_record_cables() {
    const auto p3 = compat::builtin_cable(compat::BuiltinCable::Plain3A);
    CHECK_EQ(p3.max_mv, 20000u);
    CHECK_EQ(p3.max_ma, 3000u);
    const auto a5 = compat::builtin_cable(compat::BuiltinCable::FiveA20V);
    CHECK_EQ(a5.max_mv, 20000u);
    CHECK_EQ(a5.max_ma, 5000u);
    const auto epr = compat::builtin_cable(compat::BuiltinCable::FiveA50VEpr);
    CHECK_EQ(epr.max_mv, 50000u);
    CHECK_EQ(epr.max_ma, 5000u);

    // Built-in emrec 0 = 5A 20V, kEprId = 5A 50V EPR.
    const auto r_5a = compat::cable_from_record(emrec::builtin_cable(0));
    CHECK_EQ(r_5a.max_mv, 20000u);
    CHECK_EQ(r_5a.max_ma, 5000u);
    const auto r_epr = compat::cable_from_record(emrec::builtin_cable(emrec::kEprId));
    CHECK_EQ(r_epr.max_mv, 50000u);
    CHECK_EQ(r_epr.max_ma, 5000u);

    // Invalid record falls back to Plain 3A.
    emrec::Record bad{};
    const auto r_bad = compat::cable_from_record(bad);
    CHECK_EQ(r_bad.max_mv, 20000u);
    CHECK_EQ(r_bad.max_ma, 3000u);
}

static void test_laptop_on_100w_charger() {
    const auto caps = make_caps({fixed_pdo(5000, 3000), fixed_pdo(9000, 3000), fixed_pdo(15000, 3000),
                                 fixed_pdo(20000, 5000), pps_pdo(3300, 21000, 5000)});
    const auto laptop = make_twin({fixed_pdo(5000, 3000), fixed_pdo(9000, 3000), fixed_pdo(15000, 3000), fixed_pdo(20000, 5000)});

    // Plain 3A cable caps the 20V 5A Pick to 3A (60W). PPS 3.3-21V 5A is 105W.
    const auto r3 = compat::evaluate(laptop, caps, 100, 20000, 3000);
    CHECK_EQ(r3.src_max_w, 105u);
    CHECK_EQ(r3.n_rows, 5u);
    CHECK_EQ(r3.outcome.kind, twin::Kind::Fixed);
    CHECK_EQ(r3.outcome.pos, 4u);
    CHECK_EQ(r3.outcome.mv, 20000u);
    CHECK_EQ(r3.outcome.ma, 3000u);
    CHECK_EQ(r3.outcome.limiter, twin::Limiter::Cable);
    CHECK_EQ(r3.rows[0].verdict, compat::PdoVerdict::Ok);
    CHECK_EQ(r3.rows[1].verdict, compat::PdoVerdict::Ok);
    CHECK_EQ(r3.rows[2].verdict, compat::PdoVerdict::Ok);
    CHECK_EQ(r3.rows[3].verdict, compat::PdoVerdict::Pick);
    CHECK_EQ(r3.rows[3].got_mv, 20000u);
    CHECK_EQ(r3.rows[3].got_ma, 3000u);
    CHECK_EQ(r3.rows[3].cap_ma, 3000u);
    CHECK_EQ(r3.rows[4].verdict, compat::PdoVerdict::Unused);

    // 5A 20V cable unlocks full 100W (charger advertises 105W PPS -> Limiter::Device).
    const auto r5 = compat::evaluate(laptop, caps, 100, 20000, 5000);
    CHECK_EQ(r5.outcome.ma, 5000u);
    CHECK_EQ(r5.outcome.limiter, twin::Limiter::Device);
    CHECK_EQ(r5.rows[3].verdict, compat::PdoVerdict::Pick);
    CHECK_EQ(r5.rows[3].got_ma, 5000u);
    CHECK_EQ(r5.rows[3].cap_ma, 0u);
}

static void test_pps_phone_marks_non_pick_cable_caps() {
    const auto caps = make_caps({fixed_pdo(5000, 3000), fixed_pdo(9000, 3000), fixed_pdo(15000, 3000),
                                 fixed_pdo(20000, 5000), pps_pdo(3300, 21000, 5000)});
    const auto phone = make_twin({fixed_pdo(5000, 3000), fixed_pdo(9000, 3000), fixed_pdo(20000, 5000), pps_pdo(3300, 11000, 5000)});

    // Plain 3A cable: PPS wins as Pick (capped to 3A), 20V 5A fixed is CableCaps, 15V is Unused.
    const auto r3 = compat::evaluate(phone, caps, 100, 20000, 3000);
    CHECK_EQ(r3.outcome.kind, twin::Kind::Pps);
    CHECK_EQ(r3.outcome.pos, 5u);
    CHECK_EQ(r3.rows[0].verdict, compat::PdoVerdict::Ok);
    CHECK_EQ(r3.rows[1].verdict, compat::PdoVerdict::Ok);
    CHECK_EQ(r3.rows[2].verdict, compat::PdoVerdict::Unused);
    CHECK_EQ(r3.rows[3].verdict, compat::PdoVerdict::CableCaps);
    CHECK_EQ(r3.rows[3].got_mv, 20000u);
    CHECK_EQ(r3.rows[3].got_ma, 3000u);
    CHECK_EQ(r3.rows[3].cap_ma, 3000u);
    CHECK_EQ(r3.rows[4].verdict, compat::PdoVerdict::Pick);
    CHECK_EQ(r3.rows[4].got_mv, 11000u);
    CHECK_EQ(r3.rows[4].got_ma, 3000u);
    CHECK_EQ(r3.rows[4].cap_ma, 3000u);

    // 5A 20V cable: 20V 5A becomes Ok, PPS Pick has cap_ma == 0.
    const auto r5 = compat::evaluate(phone, caps, 100, 20000, 5000);
    CHECK_EQ(r5.rows[3].verdict, compat::PdoVerdict::Ok);
    CHECK_EQ(r5.rows[3].got_ma, 5000u);
    CHECK_EQ(r5.rows[3].cap_ma, 0u);
    CHECK_EQ(r5.rows[4].verdict, compat::PdoVerdict::Pick);
    CHECK_EQ(r5.rows[4].got_ma, 5000u);
    CHECK_EQ(r5.rows[4].cap_ma, 0u);
}

static void test_epr_and_voltage_cable_cap() {
    const auto caps = make_caps({fixed_pdo(5000, 3000), fixed_pdo(9000, 3000), fixed_pdo(15000, 3000),
                                 fixed_pdo(20000, 5000), fixed_pdo(28000, 5000), epr_avs_pdo(15000, 28000, 140)});
    const auto spr_laptop = make_twin({fixed_pdo(5000, 3000), fixed_pdo(20000, 5000)});

    // SPR laptop on 140W EPR charger: 28V fixed and EPR AVS are Unused.
    const auto r = compat::evaluate(spr_laptop, caps, 140, 50000, 5000);
    CHECK_EQ(r.src_max_w, 140u);
    CHECK_EQ(r.rows[3].verdict, compat::PdoVerdict::Pick);
    CHECK_EQ(r.rows[4].verdict, compat::PdoVerdict::Unused);
    CHECK_EQ(r.rows[5].verdict, compat::PdoVerdict::Unused);

    // Sink with a Variable 5-28V 3A PDO: 28V fixed is CableCaps on a 20V cable, Pick on a 50V EPR cable.
    const auto wide_sink = make_twin({fixed_pdo(5000, 3000), var_pdo(5000, 28000, 3000)});
    const auto r20 = compat::evaluate(wide_sink, caps, 140, 20000, 3000);
    CHECK_EQ(r20.rows[3].verdict, compat::PdoVerdict::Pick);
    CHECK_EQ(r20.rows[4].verdict, compat::PdoVerdict::CableCaps);
    CHECK_EQ(r20.rows[4].got_mv, 0u);
    CHECK_EQ(r20.rows[4].got_ma, 0u);
    CHECK_EQ(r20.rows[4].cap_ma, 3000u);

    const auto r50 = compat::evaluate(wide_sink, caps, 140, 50000, 5000);
    CHECK_EQ(r50.rows[4].verdict, compat::PdoVerdict::Pick);
    CHECK_EQ(r50.rows[4].got_mv, 28000u);
    CHECK_EQ(r50.rows[4].got_ma, 3000u);
}

static void test_request_only_and_empty_caps() {
    const auto caps = make_caps({fixed_pdo(5000, 3000), fixed_pdo(9000, 3000), fixed_pdo(20000, 3000)});
    twin::Twin req_twin;
    req_twin.rdo_pdo = fixed_pdo(9000, 3000);
    req_twin.rdo = pd::rdo_fixed(2, 2000, 2000, false);

    const auto r = compat::evaluate(req_twin, caps, 65, 20000, 3000);
    CHECK_EQ(r.src_max_w, 65u);   // src_pdp_w > max PDO (60W)
    CHECK_EQ(r.outcome.kind, twin::Kind::Fixed);
    CHECK_EQ(r.outcome.pos, 2u);
    CHECK_EQ(r.rows[0].verdict, compat::PdoVerdict::Unused);
    CHECK_EQ(r.rows[1].verdict, compat::PdoVerdict::Pick);
    CHECK_EQ(r.rows[1].got_mv, 9000u);
    CHECK_EQ(r.rows[1].got_ma, 2000u);
    CHECK_EQ(r.rows[2].verdict, compat::PdoVerdict::Unused);

    // Invalid SourceCaps produces empty Result.
    pd::SourceCaps empty;
    const auto re = compat::evaluate(req_twin, empty, 0, 20000, 3000);
    CHECK_EQ(re.outcome.kind, twin::Kind::None);
    CHECK_EQ(re.n_rows, 0u);
    CHECK_EQ(re.src_max_w, 0u);
}

// Request-only twins on rows other than the pick: a PPS Request matches every PPS range holding its voltage, a fixed one every
// level at its voltage; the cable caps the current or blocks the voltage as for a listed sink PDO.
static void test_request_only_other_rows() {
    twin::Twin pps;
    pps.rdo_pdo = pps_pdo(3300, 11000, 3000);
    pps.rdo = pd::rdo_pps(2, 9000, 2000, false);
    const auto caps = make_caps({fixed_pdo(5000, 3000), pps_pdo(3300, 11000, 3000), pps_pdo(3300, 21000, 5000), fixed_pdo(9000, 3000)});
    const auto r = compat::evaluate(pps, caps, 0, 20000, 3000);
    CHECK_EQ(r.outcome.pos, 2u);
    CHECK_EQ(r.rows[0].verdict, compat::PdoVerdict::Unused);
    CHECK_EQ(r.rows[1].verdict, compat::PdoVerdict::Pick);
    CHECK_EQ(r.rows[2].verdict, compat::PdoVerdict::Ok);
    CHECK_EQ(r.rows[2].got_mv, 9000u);
    CHECK_EQ(r.rows[2].got_ma, 2000u);
    CHECK_EQ(r.rows[3].verdict, compat::PdoVerdict::Unused);   // a fixed 9 V level is not a PPS Request's kind

    twin::Twin fix;
    fix.rdo_pdo = fixed_pdo(20000, 5000);
    fix.rdo = pd::rdo_fixed(2, 4000, 4000, false);
    const auto cf = make_caps({fixed_pdo(5000, 3000), fixed_pdo(20000, 5000), fixed_pdo(20000, 5000), pps_pdo(3300, 21000, 5000)});
    const auto rf = compat::evaluate(fix, cf, 0, 20000, 3000);
    CHECK_EQ(rf.outcome.pos, 2u);
    CHECK_EQ(rf.rows[2].verdict, compat::PdoVerdict::CableCaps);
    CHECK_EQ(rf.rows[2].got_mv, 20000u);
    CHECK_EQ(rf.rows[2].got_ma, 3000u);
    CHECK_EQ(rf.rows[2].cap_ma, 3000u);
    CHECK_EQ(rf.rows[3].verdict, compat::PdoVerdict::Unused);
    const auto rf5 = compat::evaluate(fix, cf, 0, 20000, 5000);
    CHECK_EQ(rf5.rows[2].verdict, compat::PdoVerdict::Ok);
    CHECK_EQ(rf5.rows[2].got_ma, 4000u);

    twin::Twin hi;   // PPS at 21 V: a 20 V cable blocks it everywhere, so there is no pick
    hi.rdo_pdo = pps_pdo(3300, 21000, 5000);
    hi.rdo = pd::rdo_pps(2, 21000, 3000, false);
    const auto rh = compat::evaluate(hi, cf, 0, 20000, 3000);
    CHECK_EQ(rh.outcome.kind, twin::Kind::None);
    CHECK_EQ(rh.rows[1].verdict, compat::PdoVerdict::Unused);
    CHECK_EQ(rh.rows[3].verdict, compat::PdoVerdict::CableCaps);
    CHECK_EQ(rh.rows[3].got_mv, 0u);
    CHECK_EQ(rh.rows[3].cap_ma, 3000u);
    const auto rh50 = compat::evaluate(hi, cf, 0, 50000, 5000);
    CHECK_EQ(rh50.rows[3].verdict, compat::PdoVerdict::Pick);
}

// A card's whole EPR list (the Baseus 140W: 6 SPR words, the empty slot 7, EPR 28 V and AVS 15-28 V): the empty slot is no row; positions kept.
static void test_epr_list_empty_slot_is_no_row() {
    const auto caps = make_caps({176263468u, 184620u, 307500u, 410100u, 3369874020u, 3382981220u, 0u, 0x0008C1F4u, 0xD230968Cu});
    const auto laptop = make_twin({fixed_pdo(5000, 3000), fixed_pdo(20000, 5000)});
    const auto r = compat::evaluate(laptop, caps, 140, 50000, 5000);
    CHECK_EQ(r.n_rows, 8u);
    for (unsigned i = 0; i < r.n_rows; ++i) CHECK_EQ(r.rows[i].raw != 0, true);
    CHECK_EQ(r.rows[5].pos, 6u); CHECK_EQ(r.rows[6].pos, 8u); CHECK_EQ(r.rows[7].pos, 9u);
    CHECK_EQ(r.rows[3].verdict, compat::PdoVerdict::Pick);
    CHECK_EQ(r.src_max_w, 140u);
}

// An EPR twin (EPR words) and an AVS twin on a charger's list: the pick is the EPR / AVS level with the cable that carries it, rows
// the twin cannot use stay Unused, and a cable that cannot carry EPR leaves its rows CableCaps.
static void test_epr_and_avs_twins() {
    const auto caps = make_caps({fixed_pdo(5000, 3000), fixed_pdo(9000, 3000), fixed_pdo(20000, 5000), 0, 0, 0, 0, fixed_pdo(28000, 5000),
                                 epr_avs_pdo(15000, 48000, 240)});
    twin::Twin t = make_twin({fixed_pdo(5000, 3000), fixed_pdo(20000, 5000)});
    t.num_epr = 2;
    t.epr = {fixed_pdo(28000, 5000), epr_avs_pdo(15000, 36000, 140), 0, 0};
    t.pref = twin::KindPref::Fixed;
    const auto epr_cable = compat::builtin_cable(compat::BuiltinCable::FiveA50VEpr);
    const compat::Result r = compat::evaluate(t, caps, 240, epr_cable.max_mv, epr_cable.max_ma);
    CHECK_EQ(int(r.outcome.kind), int(twin::Kind::EprFixed));   // pref Fixed: 28 V 5 A over the EPR AVS level
    CHECK_EQ(int(r.outcome.pos), 8);
    CHECK_EQ(int(r.outcome.mv), 28000);
    t.pref = twin::KindPref::None;
    const compat::Result a = compat::evaluate(t, caps, 240, epr_cable.max_mv, epr_cable.max_ma);
    CHECK_EQ(int(a.outcome.kind), int(twin::Kind::EprAvs));
    CHECK_EQ(int(a.outcome.pos), 9);
    // the 20 V cable: the EPR rows are blocked (CableCaps, nothing got), the twin falls to its 20 V level
    const auto c20 = compat::builtin_cable(compat::BuiltinCable::FiveA20V);
    const compat::Result b = compat::evaluate(t, caps, 240, c20.max_mv, c20.max_ma);
    CHECK_EQ(int(b.outcome.kind), int(twin::Kind::Fixed));
    CHECK_EQ(int(b.outcome.mv), 20000);
    for (int i = 0; i < b.n_rows; i++)
        if (b.rows[i].pos == 8 || b.rows[i].pos == 9) {
            CHECK_EQ(int(b.rows[i].verdict), int(compat::PdoVerdict::CableCaps));
            CHECK_EQ(int(b.rows[i].got_mv), 0);
        }
    // an unknown cable (0 / 0) is no EPR cable either
    CHECK_EQ(int(compat::evaluate(t, caps, 240, 0, 0).outcome.kind), int(twin::Kind::Fixed));
    // an SPR AVS twin: the AVS row is the pick on an AVS charger
    const auto avs_caps = make_caps({fixed_pdo(5000, 3000), fixed_pdo(9000, 3000), 0xE0000000u | (300u << 10) | 500u});
    const twin::Twin phone = make_twin({fixed_pdo(5000, 3000), 0xE0000000u | (200u << 10) | 225u});
    const compat::Result p = compat::evaluate(phone, avs_caps, 100, 20000, 5000);
    CHECK_EQ(int(p.outcome.kind), int(twin::Kind::Avs));
    CHECK_EQ(int(p.outcome.ma), 2250);
}

int main() {
    test_epr_and_avs_twins();
    test_epr_list_empty_slot_is_no_row();
    test_builtin_and_record_cables();
    test_laptop_on_100w_charger();
    test_pps_phone_marks_non_pick_cable_caps();
    test_epr_and_voltage_cable_cap();
    test_request_only_and_empty_caps();
    test_request_only_other_rows();
    return test_report("test_compat");
}
