// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Home v7 protocol row source: what the firmware knows about the charger (PD contract and caps, the
// passive D+/D- verdict, the Type-C Rp current) turned into one ProtoInfo.
#include "test_util.h"
#include "k2/ui/home_proto.hpp"
#include "k2/ui/home_cards.hpp"

using namespace k2;
using namespace k2::home;
using fastcharge::Protocol;

static pd::Pdo fixed(uint16_t mv, uint16_t ma) {
    pd::Pdo p;
    p.type = pd::PdoType::Fixed; p.raw = 1; p.min_mv = mv; p.max_mv = mv; p.max_ma = ma; p.max_mw = uint32_t(mv) * ma / 1000;
    return p;
}

// A 140 W EPR charger: 5/9/15/20 V fixed, a 3.3-21 V PPS, EPR 28 V 5 A at position 8, an AVS 15-28 V.
static pd::SourceCaps caps_epr() {
    pd::SourceCaps c;
    c.valid = true; c.epr = true; c.num_pdos = 8;
    c.pdos[0] = fixed(5000, 3000);
    c.pdos[1] = fixed(9000, 3000);
    c.pdos[2] = fixed(15000, 3000);
    c.pdos[3] = fixed(20000, 5000);
    c.pdos[4].type = pd::PdoType::Pps; c.pdos[4].raw = 1; c.pdos[4].min_mv = 3300; c.pdos[4].max_mv = 21000; c.pdos[4].max_ma = 5000;
    c.pdos[5] = fixed(28000, 5000);
    c.pdos[6].type = pd::PdoType::Avs; c.pdos[6].raw = 1; c.pdos[6].min_mv = 15000; c.pdos[6].max_mv = 28000; c.pdos[6].max_mw = 140000;
    c.pdos[7] = fixed(28000, 5000);
    return c;
}

static ProtoSource pd_source(const pd::SourceCaps &c, uint8_t pos, uint16_t mv) {
    ProtoSource s;
    s.pd_link = true;
    s.caps = &c;
    s.ctr.valid = true; s.ctr.ready = true; s.ctr.pos = pos; s.ctr.mv = mv; s.ctr.op_ma = 2000; s.ctr.max_ma = 3000;
    s.fc = Protocol::Pd;
    s.vbus_mv = mv;
    return s;
}

static void test_pd_fixed() {
    const pd::SourceCaps c = caps_epr();
    const ProtoInfo p = derive_proto(pd_source(c, 4, 20000));
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::PdFixed));
    CHECK_EQ(p.mv, 20000);
    CHECK_EQ(p.ma, 5000);                 // the PDO's rating, not the Request's operating current
    CHECK_EQ(p.max_mv, 28000);            // the highest voltage the source offers
}

// A Request the charger refused (Reject or Wait, no PS_RDY) puts no offer in use: Home names the charger's best one and its highest
// voltage. With PS_RDY the refusal was a role swap's and the offer stays.
static void test_pd_refused_request_uses_no_offer() {
    const pd::SourceCaps c = caps_epr();
    ProtoSource s = pd_source(c, 2, 9000);
    CHECK_EQ(int(derive_proto(s).offer_used), 1);
    CHECK_EQ(max_volts(derive_proto(s)), 9000u);
    s.ctr.rejected = true;
    CHECK_EQ(int(derive_proto(s).offer_used), 1);
    s.ctr.ready = false;
    const ProtoInfo p = derive_proto(s);
    CHECK_EQ(int(p.offer_used), 0);
    CHECK_EQ(max_volts(p), 28000u);
    CHECK_EQ(p.offer_mv, 28000u);
    s.ctr.rejected = false;               // asked, not answered yet
    CHECK_EQ(int(derive_proto(s).offer_used), 1);
}

// A Variable or Battery contract is a range: its figure is the top of it, so Home measures no sag or drop against it.
static void test_pd_range_offer_is_no_sag_level() {
    for (const pd::PdoType type : {pd::PdoType::Variable, pd::PdoType::Battery}) {
        pd::SourceCaps c = caps_epr();
        c.pdos[2] = fixed(15000, type == pd::PdoType::Variable ? 3000 : 0);
        c.pdos[2].type = type; c.pdos[2].min_mv = 9000;
        const ProtoInfo p = derive_proto(pd_source(c, 3, 15000));
        CHECK_EQ(p.mv, 15000);
        CHECK_EQ(sag_level_mv(p, 0), 0u);
    }
}

static void test_pd_epr() {
    const pd::SourceCaps c = caps_epr();
    const ProtoInfo p = derive_proto(pd_source(c, 8, 28000));
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::PdEpr));
    CHECK_EQ(p.mv, 28000);
    CHECK_EQ(p.ma, 5000);
}

static void test_pd_pps() {
    const pd::SourceCaps c = caps_epr();
    const ProtoInfo p = derive_proto(pd_source(c, 5, 9000));
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Pps));
    CHECK_EQ(p.lo_mv, 3300);
    CHECK_EQ(p.hi_mv, 21000);
    CHECK_EQ(p.ma, 5000);
}

static void test_pd_avs() {
    const pd::SourceCaps c = caps_epr();
    const ProtoInfo p = derive_proto(pd_source(c, 7, 20000));
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Avs));
    CHECK_EQ(p.lo_mv, 15000);
    CHECK_EQ(p.hi_mv, 28000);
    CHECK_EQ(p.mw, 140000);
    CHECK_EQ(p.ma, 5000);                 // 140 W at 20 V is 7 A: capped at the 5 A of a standard cable
}

// ROADMAP "PD 0V5.82A" row: a contract decoded without its Source_Capabilities has an unknown PDO
// type. Never decode the RDO with a guessed layout (a PPS voltage reads as a max current): show the
// measured level and no current - "PD 9V", tag only - and no "max" either without caps.
static void test_pd_contract_without_caps_shows_the_measured_level_and_no_current() {
    ProtoSource s;
    s.pd_link = true;
    s.ctr.valid = true; s.ctr.ready = true; s.ctr.pos = 2; s.ctr.mv = 9000; s.ctr.max_ma = 3000;
    s.vbus_mv = 9090;
    ProtoInfo p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::PdFixed));
    CHECK_EQ(p.mv, 9000);                 // the measured level, not ctr.mv (0 on the wire)
    CHECK_EQ(p.ma, 0);                    // no current: the RDO layout is a guess without caps
    CHECK_EQ(p.max_mv, 0);                // the source's maximum is unknown too
    // The caps pointer set but invalid (the K2 booted mid-contract, pd_link is up): same rule.
    const pd::SourceCaps empty{};
    s.caps = &empty;
    p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::PdFixed));
    CHECK_EQ(p.mv, 9000);
    CHECK_EQ(p.ma, 0);
    CHECK_EQ(p.max_mv, 0);
    // Caps valid but the Request's position is beyond them: the PDO type is still unknown, the
    // source's top voltage is known and stays.
    const pd::SourceCaps c = caps_epr();
    s.caps = &c;
    s.ctr.pos = 9;
    p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::PdFixed));
    CHECK_EQ(p.mv, 9000);
    CHECK_EQ(p.ma, 0);
    CHECK_EQ(p.max_mv, 28000);
}

// A Request repeated every <= 10 s with no caps is the PPS keep-alive pattern: label it PPS with the
// measured VBUS ("PPS 9V"). A longer gap, or a single Request (no period known), stays "PD 9V".
static void test_periodic_request_without_caps_is_a_pps_keepalive() {
    ProtoSource s;
    s.pd_link = true;
    s.ctr.valid = true; s.ctr.ready = true; s.ctr.pos = 5;
    s.vbus_mv = 9090;
    s.req_period_ms = 500;
    ProtoInfo p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Pps));
    CHECK_EQ(p.mv, 9000);
    CHECK_EQ(p.lo_mv, 9000);
    CHECK_EQ(p.hi_mv, 9000);
    CHECK_EQ(p.ma, 0);
    CHECK_EQ(p.max_mv, 0);
    s.req_period_ms = 10000;              // exactly 10 s: still the keep-alive
    CHECK_EQ(static_cast<int>(derive_proto(s).kind), static_cast<int>(ProtoKind::Pps));
    s.req_period_ms = 10001;              // slower: not the keep-alive pattern
    p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::PdFixed));
    CHECK_EQ(p.ma, 0);
    s.req_period_ms = 0;                  // one Request only: no period known
    CHECK_EQ(static_cast<int>(derive_proto(s).kind), static_cast<int>(ProtoKind::PdFixed));
}

static void test_non_pd_protocols() {
    ProtoSource s;
    s.vbus_mv = 8940;
    s.fc = Protocol::Qc2_9V;
    ProtoInfo p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Qc2));
    CHECK_EQ(p.mv, 9000);                 // the level, not the sagging measurement
    CHECK_EQ(p.max_mv, 12000);
    CHECK_EQ(p.ma, 0);                    // QC announces no current rating
    s.fc = Protocol::Qc3;
    p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Qc3));
    CHECK_EQ(p.lo_mv, 3600);
    CHECK_EQ(p.hi_mv, 12000);
    s.fc = Protocol::Qc2_20V;
    CHECK_EQ(derive_proto(s).max_mv, 20000);
    s.fc = Protocol::AfcFcp;
    p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Fcp));
    CHECK_EQ(p.mv, 9000);
    s.fc = Protocol::Scp;
    CHECK_EQ(static_cast<int>(derive_proto(s).kind), static_cast<int>(ProtoKind::Scp));
    s.fc = Protocol::VoocWarp;
    CHECK_EQ(static_cast<int>(derive_proto(s).kind), static_cast<int>(ProtoKind::Svooc));
    s.fc = Protocol::Svooc;
    CHECK_EQ(static_cast<int>(derive_proto(s).kind), static_cast<int>(ProtoKind::Svooc));
}

static void test_type_c_and_dcp() {
    ProtoSource s;
    s.vbus_mv = 5100;
    s.fc = Protocol::NoQuick;
    s.typec_ma = 3000;
    ProtoInfo p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::TypeC));
    CHECK_EQ(p.mv, 5000);
    CHECK_EQ(p.ma, 3000);                 // the Rp current is the limit
    CHECK_EQ(p.max_mv, 5000);
    s.fc = Protocol::Dcp5V;
    s.typec_ma = 0;
    p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Dcp));
    CHECK_EQ(p.mv, 5000);
    CHECK_EQ(p.ma, 0);
    s.fc = Protocol::Apple24;
    p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Dcp));
    CHECK_EQ(p.ma, 2400);                 // the divider levels are a current rating
    s.fc = Protocol::Apple10;
    CHECK_EQ(derive_proto(s).ma, 1000);
}

static void test_pending_unknown_and_none() {
    ProtoSource s;
    s.fc = Protocol::Pending;
    CHECK_EQ(static_cast<int>(derive_proto(s).kind), static_cast<int>(ProtoKind::Detecting));
    s.fc = Protocol::NoInput;
    CHECK_EQ(static_cast<int>(derive_proto(s).kind), static_cast<int>(ProtoKind::None));
    s.fc = Protocol::PdLikely;            // no contract and no caps: no PD was decoded
    s.vbus_mv = 20100;
    ProtoInfo p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::TypeC));
    CHECK_EQ(p.mv, 20000);
    CHECK_EQ(p.ma, 0);
}

static void test_pd_labels_need_decoded_pd() {
    // A PD-ish D+/D- verdict without a decoded contract and without Source_Capabilities must not
    // produce a "PD" label: show what is known (the level, the Rp current), like the plain 5 V setup.
    const Protocol pdish[] = {Protocol::Pd, Protocol::PdMtk, Protocol::PdPe, Protocol::PdLikely};
    for (const Protocol fc : pdish) {
        ProtoSource s;
        s.fc = fc;
        s.vbus_mv = 8940;
        s.typec_ma = 1500;
        const ProtoInfo p = derive_proto(s);
        CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::TypeC));
        CHECK_EQ(p.mv, 9000);
        CHECK_EQ(p.ma, 1500);
    }
    // Source_Capabilities were seen (no contract yet): the caps justify the PD label.
    const pd::SourceCaps c = caps_epr();
    ProtoSource s;
    s.fc = Protocol::Pd;
    s.caps = &c;
    s.vbus_mv = 20100;
    const ProtoInfo p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::PdFixed));
    CHECK_EQ(p.mv, 20000);
    CHECK_EQ(p.ma, 0);
}

static pd::SinkStatus own_sink(pd::SinkState st, bool held, uint8_t pos, uint16_t mv, uint16_t ma) {
    pd::SinkStatus s;
    s.state = st; s.held = held; s.pos = pos; s.mv = mv; s.ma = ma;
    return s;
}

// ROADMAP "PD 0V5.82A" row, last bullet: when the K2's OWN sink holds the contract (SinkStatus
// ready/held, pos and PDO known), derive_proto uses that contract for the footer - the K2 never
// hears its own Requests, so the sniffed ctr is a far sink's. Own AVS -> "AVS 12.6V", PPS ->
// "PPS 9V", fixed -> "PD 9V 3A".
static void test_own_sink_contract_is_used_for_the_footer() {
    const pd::SourceCaps c = caps_epr();
    // Own fixed 9 V 3 A contract (pos 2) while a far sink's sniffed PPS Request sits in ctr.
    pd::SinkStatus own = own_sink(pd::SinkState::Ready, false, 2, 9000, 3000);
    ProtoSource s = pd_source(c, 5, 9000);   // sniffed: PPS at pos 5
    s.sink = &own;
    ProtoInfo p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::PdFixed));
    CHECK_EQ(p.mv, 9000);
    CHECK_EQ(p.ma, 3000);                     // "PD 9V 3A"
    // Own PPS contract at 9 V (pos 5): "PPS 9V" - the contract's level, not the APDO range.
    own = own_sink(pd::SinkState::Ready, false, 5, 9000, 5000);
    s = pd_source(c, 2, 9000);                // sniffed: fixed 9 V
    s.sink = &own;
    p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Pps));
    CHECK_EQ(p.mv, 9000);
    CHECK_EQ(p.lo_mv, 9000);
    CHECK_EQ(p.hi_mv, 9000);                  // "PPS 9V"
    // Own AVS contract at 12.6 V (pos 7, held - a trigger's keep-alive runs): "AVS 12.6V", not "PD 13V".
    own = own_sink(pd::SinkState::Requesting, true, 7, 12600, 5000);
    s = pd_source(c, 2, 9000);
    s.sink = &own;
    s.vbus_mv = 12600;
    p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Avs));
    CHECK_EQ(p.mv, 12600);
    CHECK_EQ(p.lo_mv, 12600);
    CHECK_EQ(p.hi_mv, 12600);                 // "AVS 12.6V"
    // Own sink holds but the PDO at its position is unknown (caps missed / pos beyond the list):
    // the sniffed contract (far sink) is used, as before.
    ProtoSource t = pd_source(c, 5, 9000);
    pd::SinkStatus own2 = own_sink(pd::SinkState::Ready, false, 9, 9000, 3000);   // pos 9 > num_pdos 8
    t.sink = &own2;
    p = derive_proto(t);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Pps));   // the sniffed PPS at pos 5
    CHECK_EQ(p.lo_mv, 3300);
    CHECK_EQ(p.hi_mv, 21000);
    // Own sink idle (no contract of ours): the sniffed contract is used, as before.
    pd::SinkStatus idle = own_sink(pd::SinkState::Idle, false, 2, 9000, 3000);
    t.sink = &idle;
    p = derive_proto(t);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Pps));
}

// The inline VOOC monitor saw a live session (vooc::Live::seen): the row names SVOOC with the MEASURED level and current
// at 0.1 resolution ("SVOOC 9.0V3.6A"). The current is a reading, never a rating: no limit bar, no alarm (ma stays 0).
// Whatever the D+/D- level classifier guessed (a data device's lines read as USB data) does not matter here.
static void test_inline_vooc_session_shows_measured_level_and_current() {
    ProtoSource s;
    s.fc = Protocol::UsbData;
    s.vbus_mv = 8962; s.ibus_ma = 3640;
    s.vooc_live = true;
    ProtoInfo p = derive_proto(s);
    CHECK_EQ(static_cast<int>(p.kind), static_cast<int>(ProtoKind::Svooc));
    CHECK_EQ(p.mv, 9000);
    CHECK_EQ(p.shown_ma, 3600);
    CHECK_EQ(p.ma, 0);
    CHECK_EQ(p.max_mv, 0);
    CHECK_EQ(p.measured, true);
    ProtoText t;
    format_proto(p, t);
    CHECK_STR(t.tag.c_str(), "SVOOC");
    CHECK_STR(t.value.c_str(), "9.0V 3.6A");
    s.vbus_mv = 10049; s.ibus_ma = -6460;     // the magnitude only: direction is never a sign
    p = derive_proto(s);
    format_proto(p, t);
    CHECK_STR(t.value.c_str(), "10.0V 6.5A");
    s.ibus_ma = 0;
    format_proto(derive_proto(s), t);
    CHECK_STR(t.value.c_str(), "10.0V 0.0A");   // a fixed place, not a missing current
    // A live proven session wins over a PD contract: the phone on the USB-C port holds a 5 V contract and fast-charges
    // over SuperVOOC (hardware 2026-11-11, 9.13 V at 2.8 A), so the contract text would name the wrong level.
    pd::SourceCaps c = caps_epr();
    ProtoSource d = pd_source(c, 2, 9130);
    d.vooc_live = true;
    d.ibus_ma = 2810;
    ProtoInfo dp = derive_proto(d);
    CHECK_EQ(static_cast<int>(dp.kind), static_cast<int>(ProtoKind::Svooc));
    format_proto(dp, t);
    CHECK_STR(t.tag.c_str(), "SVOOC");
    CHECK_STR(t.value.c_str(), "9.1V 2.8A");
    d.vooc_live = false;   // the session ended: the PD row returns
    CHECK_EQ(static_cast<int>(derive_proto(d).kind), static_cast<int>(ProtoKind::PdFixed));
    // No live session: the classifier's guess as before (a level, no current).
    s.vooc_live = false; s.fc = Protocol::Svooc; s.vbus_mv = 8962;
    p = derive_proto(s);
    CHECK_EQ(p.measured, false);
    format_proto(p, t);
    CHECK_STR(t.value.c_str(), "9V");
}

// The shell and the remote print fastcharge::report_label(); Home paints derive_proto(). With a live VOOC session both
// must name SVOOC, and with no VBUS both must say nothing is live (the 2026-11-11 mismatch: state said USB DATA, Home
// said SVOOC). One rule, vooc_session_live(), is the source of both.
static void test_shell_label_and_home_row_agree_on_a_live_session() {
    for (int i = 0; i <= static_cast<int>(Protocol::PdLikely); i++) {
        const Protocol p = static_cast<Protocol>(i);
        for (const bool live : {false, true}) {
            ProtoSource s;
            s.fc = p; s.vbus_mv = 9000; s.vooc_live = live;
            const bool home_svooc = derive_proto(s).kind == ProtoKind::Svooc && live;
            const bool label_svooc = fastcharge::report_label(p, live) == Protocol::Svooc && live;
            CHECK_EQ(home_svooc, label_svooc);
            CHECK_EQ(fastcharge::vooc_session_live(p, live), home_svooc);
        }
    }
    ProtoSource none;
    none.fc = Protocol::NoInput; none.vooc_live = true;
    CHECK_EQ(static_cast<int>(derive_proto(none).kind), static_cast<int>(ProtoKind::None));
}

// Home's PD box names the offer in use (user 2026-12-31, a phone on PPS 5-11V behind a 21V 105W charger). A Request whose offer is
// not in the list: the charger's most powerful offer with its own volts and amps; a tie goes to the fixed offer, then to the
// higher voltage.
static pd::Pdo apdo(pd::PdoType t, uint16_t lo, uint16_t hi, uint16_t ma, uint32_t mw = 0) {
    pd::Pdo p;
    p.type = t; p.raw = 1; p.min_mv = lo; p.max_mv = hi; p.max_ma = ma; p.max_mw = mw;
    return p;
}
static std::string top_text(const pd::SourceCaps &c, uint8_t pos, uint16_t mv) {
    StrBuf<20> t;
    offer_text(derive_proto(pd_source(c, pos, mv)), t);
    // Whole, or the volts and the amps each on a line of the box.
    const std::string_view v = t.view();
    CHECK_EQ(v.size() <= kBoxChars || (v.find(' ') <= kBoxChars && v.size() - v.find(' ') - 1 <= kBoxChars), true);
    return std::string(t.view());
}
static void test_pd_box_without_the_offer_names_the_most_powerful() {
    pd::SourceCaps z;   // ZIMI: 5/9/12/15V 3A, 20V 2A, PPS 5-11V 3A, PPS 5-20V 2A
    z.valid = true; z.num_pdos = 7;
    z.pdos[0] = fixed(5000, 3000); z.pdos[1] = fixed(9000, 3000); z.pdos[2] = fixed(12000, 3000); z.pdos[3] = fixed(15000, 3000);
    z.pdos[4] = fixed(20000, 2000);
    z.pdos[5] = apdo(pd::PdoType::Pps, 5000, 11000, 3000);
    z.pdos[6] = apdo(pd::PdoType::Pps, 5000, 20000, 2000);
    CHECK_STR(top_text(z, 11, 5000).c_str(), "15V 3A");    // 45 W beats the 40 W at 20 V
    pd::SourceCaps l = z;   // a 65 W brick: the 21 V PPS carries 63 W only
    l.pdos[4] = fixed(20000, 3250); l.pdos[6] = apdo(pd::PdoType::Pps, 3300, 21000, 3000);
    CHECK_STR(top_text(l, 11, 20000).c_str(), "20V 3.25A");
    pd::SourceCaps t = z;   // ties at 60 W: the fixed offer, then the higher voltage
    t.num_pdos = 2; t.pdos[0] = fixed(15000, 4000); t.pdos[1] = fixed(20000, 3000);
    CHECK_STR(top_text(t, 11, 15000).c_str(), "20V 3A");
    t.pdos[0] = fixed(12000, 5000); t.pdos[1] = apdo(pd::PdoType::Pps, 5000, 20000, 3000);
    CHECK_STR(top_text(t, 11, 12000).c_str(), "12V 5A");
    CHECK_EQ(max_volts(derive_proto(pd_source(t, 11, 12000))), 20000);   // the V cell: the charger's highest voltage
    pd::SourceCaps p = z;   // a PPS with the most power: its own max V and max A
    p.pdos[6] = apdo(pd::PdoType::Pps, 3300, 21000, 5000);
    CHECK_STR(top_text(p, 11, 5000).c_str(), "21V 5A");
    const pd::SourceCaps e = caps_epr();   // EPR fixed 28V 5A ties the AVS 28V: the fixed offer
    CHECK_STR(top_text(e, 11, 20000).c_str(), "28V 5A");
    pd::SourceCaps a = z;   // an AVS above: 140 W at 28 V is 5 A
    a.num_pdos = 8; a.pdos[7] = apdo(pd::PdoType::Avs, 15000, 28000, 0, 140000);
    CHECK_STR(top_text(a, 11, 5000).c_str(), "28V 5A");
}


static void test_pd_box_and_v_cell_name_the_offer_in_use() {
    pd::SourceCaps c;   // Baseus 140W: 5/9/15V 3A, 20V 5A, PPS 5-11V 5A, PPS 5-21V 5A; EPR 28V 5A, AVS 15-28V 140W
    c.valid = true; c.epr = true; c.num_pdos = 9;
    c.pdos[0] = fixed(5000, 3000); c.pdos[1] = fixed(9000, 3000); c.pdos[2] = fixed(15000, 3000); c.pdos[3] = fixed(20000, 5000);
    c.pdos[4] = apdo(pd::PdoType::Pps, 5000, 11000, 5000);
    c.pdos[5] = apdo(pd::PdoType::Pps, 5000, 21000, 5000);
    c.pdos[7] = fixed(28000, 5000);
    c.pdos[8] = apdo(pd::PdoType::Avs, 15000, 28000, 0, 140000);
    const auto top = [&](uint8_t pos, uint16_t mv) { return max_volts(derive_proto(pd_source(c, pos, mv))); };
    CHECK_STR(top_text(c, 5, 9900).c_str(), "5-11V 5A");   // the OnePlus 15
    CHECK_EQ(top(5, 9900), 11000);
    CHECK_STR(top_text(c, 2, 9000).c_str(), "9V 3A");
    CHECK_EQ(top(2, 9000), 9000);
    CHECK_STR(top_text(c, 8, 28000).c_str(), "28V 5A");
    CHECK_EQ(top(8, 28000), 28000);
    CHECK_STR(top_text(c, 9, 20000).c_str(), "15-28V 5A");
    CHECK_EQ(top(9, 20000), 28000);
    CHECK_EQ(derive_proto(pd_source(c, 5, 9900)).max_mv, 28000);   // what the remote sends: the charger's highest, unchanged
    CHECK_STR(top_text(c, 7, 9000).c_str(), "28V 5A");             // an empty slot: the offer is not known
    // The K2's own PPS contract: the range, while the footer keeps the level it holds.
    const pd::SinkStatus own = own_sink(pd::SinkState::Ready, false, 5, 9900, 5000);
    ProtoSource s = pd_source(c, 2, 9000);
    s.sink = &own;
    const ProtoInfo p = derive_proto(s);
    StrBuf<20> t;
    offer_text(p, t);
    CHECK_STR(t.c_str(), "5-11V 5A");
    CHECK_EQ(max_volts(p), 11000);
    CHECK_EQ(p.hi_mv, 9900);
    // A power cut changes the list: the same position now reads less.
    c.pdos[4].max_ma = 3250;
    CHECK_STR(top_text(c, 5, 9900).c_str(), "5-11V 3.25A");
    // Longer than the box: whole all the same, the box breaks it over two lines.
    c.pdos[4] = apdo(pd::PdoType::Pps, 5000, 21000, 3250);
    CHECK_STR(top_text(c, 5, 9900).c_str(), "5-21V 3.25A");
    c.pdos[4] = apdo(pd::PdoType::Pps, 3300, 21000, 3250);
    CHECK_STR(top_text(c, 5, 9900).c_str(), "3.3-21V 3.25A");
    c.pdos[4] = pd::decode_pdo(3u << 30 | 2u << 28 | 325);   // SPR AVS to 20 V
    CHECK_STR(top_text(c, 5, 12000).c_str(), "9-20V 3.25A");
    // A PPS keep-alive with no caps, a legacy level: no offer in use, the V cell keeps the source's highest.
    ProtoSource q; q.fc = Protocol::Qc2_9V; q.vbus_mv = 9000;
    CHECK_EQ(max_volts(derive_proto(q)), 12000);
    ProtoSource k = pd_source(c, 5, 9000); k.caps = nullptr;
    offer_text(derive_proto(k), t);
    CHECK_STR(t.c_str(), "9V");
    CHECK_EQ(max_volts(derive_proto(k)), 0);
}

int main() {
    test_pd_box_without_the_offer_names_the_most_powerful();
    test_pd_box_and_v_cell_name_the_offer_in_use();
    test_shell_label_and_home_row_agree_on_a_live_session();
    test_inline_vooc_session_shows_measured_level_and_current();
    test_pd_fixed();
    test_pd_refused_request_uses_no_offer();
    test_pd_epr();
    test_pd_range_offer_is_no_sag_level();
    test_pd_pps();
    test_pd_avs();
    test_pd_contract_without_caps_shows_the_measured_level_and_no_current();
    test_periodic_request_without_caps_is_a_pps_keepalive();
    test_non_pd_protocols();
    test_type_c_and_dcp();
    test_pending_unknown_and_none();
    test_pd_labels_need_decoded_pd();
    test_own_sink_contract_is_used_for_the_footer();
    return test_report("test_home_proto");
}
