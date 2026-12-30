// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the extended-message parsers (USB PD 3.1 6.5) and their routing through
// Engine. Byte vectors are written out by hand, field by field, from the PD 3.1 data blocks:
// SCEDB table 6-52, PPSSDB 6-45, SDB 6-50, BCDB 6-47, MIDB 6-56, RMDO 6-26.
#include "k2/pd/pd_engine.hpp"
#include "k2/pd/pd_sink.hpp"   // make_header
#include "test_util.h"

using namespace k2::pd;

// header = extended bit, N data objects, PD 3.1, type; then ext header (chunked, chunk 0,
// size) and the data block. Returns the payload (ext header + data) for Engine::on_message.
struct Frame {
    std::uint16_t header;
    std::uint8_t payload[32];
    std::size_t len;
};
static Frame ext_frame(std::uint8_t type, const std::uint8_t* data, std::size_t size) {
    Frame f{};
    f.payload[0] = size & 0xFF;
    f.payload[1] = 0x80 | (size >> 8);  // chunked, chunk 0
    for (std::size_t i = 0; i < size; i++) f.payload[2 + i] = data[i];
    f.len = (2 + size + 3) & ~std::size_t(3);
    f.header = 0x8000 | ((f.len / 4) << 12) | (2u << 6) | type;
    return f;
}
static void feed(Engine& e, const Frame& f) { e.on_message(Sop::Sop, f.header, {f.payload, f.len}, 1); }

static const std::uint8_t kScedb[24] = {
    0xAC, 0x05,                  // VID 0x05AC
    0x34, 0x12,                  // PID 0x1234
    0x44, 0x33, 0x22, 0x11,      // XID 0x11223344
    0x07, 0x03,                  // FW 7, HW 3
    0x01, 0x00,                  // voltage regulation, hold-up
    0x01, 0x00,                  // compliance, touch current
    0x64, 0x00, 0xC8, 0x00, 0x2C, 0x01,  // peak current 1..3: 100, 200, 300
    0x01, 0x02, 0x00,            // touch temp, source inputs, batteries
    100,                         // PDP 100 W
};

static void test_source_caps_ext() {
    Engine e;
    feed(e, ext_frame(0x01, kScedb, 24));
    const SourceCapsExt& s = e.ext.caps_ext;
    CHECK_EQ(s.valid, true);
    CHECK_EQ(s.vid, 0x05AC);
    CHECK_EQ(s.pid, 0x1234);
    CHECK_EQ(s.xid, 0x11223344u);
    CHECK_EQ(s.fw, 7);
    CHECK_EQ(s.hw, 3);
    CHECK_EQ(s.peak_current[0], 100);
    CHECK_EQ(s.peak_current[2], 300);
    CHECK_EQ(s.source_inputs, 2);
    CHECK_EQ(s.pdp_w, 100);
    CHECK_EQ(s.epr_pdp_w, 0);               // 24-byte PD 3.0 block has no EPR rating
    std::uint8_t b25[25];
    for (int i = 0; i < 24; i++) b25[i] = kScedb[i];
    b25[24] = 240;                          // PD 3.1: EPR source PDP rating
    feed(e, ext_frame(0x01, b25, 25));
    CHECK_EQ(e.ext.caps_ext.epr_pdp_w, 240);
    CHECK_EQ(e.ext.caps_ext.pdp_w, 100);
    Engine s2;
    feed(s2, ext_frame(0x01, kScedb, 20));  // truncated block: ignored
    CHECK_EQ(s2.ext.caps_ext.valid, false);
}

static void test_status() {
    Engine e;
    const std::uint8_t sdb[6] = {45, 0x06, 0x00, 0x10, 0x02, 0x00};  // 45 C, ext power + AC, event flag, temp normal
    feed(e, ext_frame(0x02, sdb, 6));
    const Status& s = e.ext.status;
    CHECK_EQ(s.valid, true);
    CHECK_EQ(s.internal_temp_c, 45);
    CHECK_EQ(s.present_input, 0x06);
    CHECK_EQ(s.event_flags, 0x10);
    CHECK_EQ(s.temp_status, 1);             // bits 2:1 of 0x02
    const std::uint8_t sdb5[5] = {1, 0, 0, 0, 0x06};
    Engine e5;
    feed(e5, ext_frame(0x02, sdb5, 5));     // 5-byte older block
    CHECK_EQ(e5.ext.status.valid, true);
    CHECK_EQ(e5.ext.status.temp_status, 3); // over temperature
}

static void test_pps_status() {
    Engine e;
    const std::uint8_t d[4] = {0xFA, 0x00, 0x28, 0x0A};  // 250 * 20 mV = 5 V, 40 * 50 mA = 2 A, PTF 1 + OMF
    feed(e, ext_frame(0x0C, d, 4));
    const PpsStatus& p = e.ext.pps;
    CHECK_EQ(p.valid, true);
    CHECK_EQ(p.out_mv, 5000);
    CHECK_EQ(p.out_ma, 2000);
    CHECK_EQ(p.ptf, 1);
    CHECK_EQ(p.omf, true);
    const std::uint8_t na[4] = {0xFF, 0xFF, 0xFF, 0x00};  // output not reported
    feed(e, ext_frame(0x0C, na, 4));
    CHECK_EQ(e.ext.pps.out_mv, 0);
    CHECK_EQ(e.ext.pps.out_mv_known, false);
    CHECK_EQ(e.ext.pps.out_ma_known, false);
}

static void test_manufacturer_info() {
    Engine e;
    std::uint8_t d[4 + 8] = {0xAC, 0x05, 0x34, 0x12, 'A', 'n', 'k', 'e', 'r', 0, 'x', 'x'};
    feed(e, ext_frame(0x07, d, 12));
    CHECK_EQ(e.ext.mfr.valid, true);
    CHECK_EQ(e.ext.mfr.vid, 0x05AC);
    CHECK_EQ(e.ext.mfr.pid, 0x1234);
    CHECK_STR(e.ext.mfr.name, "Anker");       // stops at the NUL
    d[5] = 0x07;                               // non-printable byte shows as '?'
    feed(e, ext_frame(0x07, d, 12));
    CHECK_STR(e.ext.mfr.name, "A?ker");
    CHECK_EQ(e.ext.batt_mfr.valid, false);
    // Target=1 (battery pack) routes into ext.batt_mfr and auto-resets mfr_target_batt without clobbering ext.mfr.
    const std::uint8_t bm[4 + 6] = {0xA9, 0x04, 0x78, 0x56, 'C', 'a', 'n', 'o', 'n', 0};
    e.mfr_target_batt = true;
    feed(e, ext_frame(0x07, bm, 10));
    CHECK_EQ(e.mfr_target_batt, false);
    CHECK_EQ(e.ext.batt_mfr.valid, true);
    CHECK_EQ(e.ext.batt_mfr.vid, 0x04A9);
    CHECK_EQ(e.ext.batt_mfr.pid, 0x5678);
    CHECK_STR(e.ext.batt_mfr.name, "Canon");
    CHECK_STR(e.ext.mfr.name, "A?ker");
    // Subsequent Manufacturer_Info without mfr_target_batt updates ext.mfr, leaving ext.batt_mfr intact.
    d[5] = 'n';
    feed(e, ext_frame(0x07, d, 12));
    CHECK_STR(e.ext.mfr.name, "Anker");
    CHECK_STR(e.ext.batt_mfr.name, "Canon");
    e.mfr_target_batt = true;
    e.reset_source();
    CHECK_EQ(e.mfr_target_batt, false);
    CHECK_EQ(e.ext.mfr.valid, false);
    CHECK_EQ(e.ext.batt_mfr.valid, false);
}

static void test_battery_caps() {
    Engine e;
    const std::uint8_t d[9] = {0xAC, 0x05, 0x34, 0x12, 0x2C, 0x01, 0x20, 0x01, 0x00};  // 30.0 Wh, 28.8 Wh
    feed(e, ext_frame(0x05, d, 9));
    const BatteryCaps& b = e.ext.battery;
    CHECK_EQ(b.valid, true);
    CHECK_EQ(b.vid, 0x05AC);
    CHECK_EQ(b.design_dwh, 300);
    CHECK_EQ(b.last_full_dwh, 288);
    CHECK_EQ(b.invalid_ref, false);
    const std::uint8_t inv[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0x01};
    feed(e, ext_frame(0x05, inv, 9));
    CHECK_EQ(e.ext.battery.invalid_ref, true);
    CHECK_EQ(e.ext.battery.design_known(), false);
}

static void test_battery_status_and_pct() {
    Engine e;
    const std::uint8_t cap[9] = {0xAC, 0x05, 0x34, 0x12, 0xC8, 0x00, 0xBE, 0x00, 0x00};  // 20.0 Wh design, 19.0 Wh full (95% health)
    feed(e, ext_frame(0x05, cap, 9));
    CHECK_EQ(battery_health_pct(e.ext.battery), 95);
    // Battery_Status (data msg 0x05, 1 DO): present=1 (b9), charging=0 (b11:10), 15.2 Wh (152 = 0x0098) -> 80% of 19.0 Wh.
    const std::uint8_t bsdo[4] = {0x00, 0x02, 0x98, 0x00};
    e.on_message(Sop::Sop, std::uint16_t((1u << 12) | (2u << 6) | kDataBatteryStatus), bsdo, 1);
    CHECK_EQ(e.ext.battery_status.valid, true);
    CHECK_EQ(e.ext.battery_status.present, true);
    CHECK_EQ(e.ext.battery_status.charging, 0);
    CHECK_EQ(e.ext.battery_status.present_dwh, 152);
    CHECK_EQ(battery_soc_pct(e.ext.battery, e.ext.battery_status), 80);
    // Unknown capacity sentinel (0xFFFF) -> -1
    const std::uint8_t unk[4] = {0x00, 0x0A, 0xFF, 0xFF};  // present=1, idle (10b), unknown cap
    e.on_message(Sop::Sop, std::uint16_t((1u << 12) | (2u << 6) | kDataBatteryStatus), unk, 1);
    CHECK_EQ(e.ext.battery_status.charging, 2);
    CHECK_EQ(battery_soc_pct(e.ext.battery, e.ext.battery_status), -1);
}

static void test_revision() {
    Engine e;
    // Revision_Message_Data_Object is a data message (type 0x0C): rev 3.1, version 1.7.
    const std::uint8_t d[4] = {0x00, 0x00, 0x17, 0x31};
    e.on_message(Sop::Sop, std::uint16_t((1u << 12) | (1u << 8) | (2u << 6) | kDataRevision), d, 1);
    CHECK_EQ(e.ext.revision.valid, true);
    CHECK_EQ(e.ext.revision.rev_major, 3);
    CHECK_EQ(e.ext.revision.rev_minor, 1);
    CHECK_EQ(e.ext.revision.ver_major, 1);
    CHECK_EQ(e.ext.revision.ver_minor, 7);
    // USB PD R3.3 V1.0: the minor nibble reads 3 (the PD Spec gate rev_at_least(.., 0x33) keys on it).
    const std::uint8_t d33[4] = {0x00, 0x00, 0x10, 0x33};
    e.on_message(Sop::Sop, std::uint16_t((1u << 12) | (1u << 8) | (2u << 6) | kDataRevision), d33, 1);
    CHECK_EQ(e.ext.revision.rev_major, 3);
    CHECK_EQ(e.ext.revision.rev_minor, 3);
    CHECK_EQ(e.ext.revision.ver_major, 1);
    CHECK_EQ(e.ext.revision.ver_minor, 0);
}

static void test_ignores_non_sop_and_continuation_chunks() {
    Engine e;
    Frame f = ext_frame(0x02, kScedb, 6);
    e.on_message(Sop::SopP, f.header, {f.payload, f.len}, 1);
    CHECK_EQ(e.ext.status.valid, false);
    f.payload[1] |= (1 << 3);               // chunk number 1: not the start of a block
    feed(e, f);
    CHECK_EQ(e.ext.status.valid, false);
    f.payload[1] = 0x80 | (1 << 2);         // chunk request bit: no data
    feed(e, f);
    CHECK_EQ(e.ext.status.valid, false);
}

static void test_reset_clears_ext() {
    Engine e;
    feed(e, ext_frame(0x01, kScedb, 24));
    e.reset();
    CHECK_EQ(e.ext.caps_ext.valid, false);
}

// Source_Info: SIDO1 (port type, max / present / reported PDP in W) and SIDO2 (type, DPS, max and guaranteed PDP in 0.5 W).
static void test_source_info() {
    // SIDO1: managed, max 65 W, present 45 W, reported 45 W. SIDO2: managed, DPS, max 65.0 W (130), guaranteed 45.0 W (90).
    const std::uint8_t d[8] = {45, 45, 65, 0, 90, 0x04, 0x01, 0x40};
    const SourceInfo two = parse_source_info(d);
    CHECK_EQ(two.valid, true);
    CHECK_EQ(two.two, true);
    CHECK_EQ(two.guaranteed_port, false);
    CHECK_EQ(int(two.max_w), 65);
    CHECK_EQ(int(two.present_w), 45);
    CHECK_EQ(int(two.reported_w), 45);
    CHECK_EQ(two.dps, true);
    CHECK_EQ(int(two.max_half_w), 130);
    CHECK_EQ(int(two.guaranteed_half_w), 90);
    const std::uint8_t one[4] = {100, 100, 100, 0x80};   // an older source: SIDO1 alone, DPS and the guaranteed PDP unknown
    const SourceInfo s = parse_source_info(one);
    CHECK_EQ(s.valid, true);
    CHECK_EQ(s.two, false);
    CHECK_EQ(s.guaranteed_port, true);
    CHECK_EQ(int(s.max_w), 100);
    CHECK_EQ(parse_source_info(std::span<const std::uint8_t>(one, 3)).valid, false);
}

// The readout keeps the source's answers as they came; a sink's message and a later chunk are not one.
static void test_readout_keeps_the_sources_answers() {
    Engine e;
    const std::uint8_t si[8] = {45, 45, 65, 0, 90, 0x04, 0x01, 0x40};
    e.on_message(Sop::Sop, make_header(kDataSourceInfo, 2, 2), si, 1);   // Port Power Role bit clear: a sink's
    CHECK_EQ(int(e.asked.len[kAskSourceInfo]), 0);
    e.on_message(Sop::Sop, make_header(kDataSourceInfo, 2, 2) | 0x100, si, 1);
    CHECK_EQ(int(e.asked.len[kAskSourceInfo]), 8);
    CHECK_EQ(int(e.asked.answer(kAskSourceInfo)[2]), 65);
    const std::uint8_t status[] = {7, 0x80, 45, 0x06, 0, 0x04, 0x04, 0x20, 0x01, 0, 0, 0};   // ext header, 7 bytes, padding
    e.on_message(Sop::Sop, make_header(kExtStatus, 3, 2, true) | 0x100, status, 1);
    CHECK_EQ(int(e.asked.len[kAskStatus]), 7);
    CHECK_EQ(int(e.asked.answer(kAskStatus)[0]), 45);
    CHECK_EQ(int(e.asked.answer(kAskStatus)[6]), 1);
    CHECK_EQ(int(e.ext.status.power_status), 0x20);
    CHECK_EQ(int(e.ext.status.power_state), 1);
    const std::uint8_t ado[4] = {0, 0, 0, 0x10};   // operating condition change
    e.on_message(Sop::Sop, make_header(kDataAlert, 1, 2), ado, 1);           // a sink's
    CHECK_EQ(int(e.asked.alerts), 0);
    e.on_message(Sop::Sop, make_header(kDataAlert, 1, 2) | 0x100, ado, 1);
    CHECK_EQ(int(e.asked.alerts), 1);
    CHECK_EQ(int(e.asked.alert), 0x10);
    e.reset_source();
    CHECK_EQ(int(e.asked.alerts), 0);
    CHECK_EQ(int(e.asked.len[kAskStatus]), 0);
}

int main() {
    test_source_info();
    test_readout_keeps_the_sources_answers();
    test_source_caps_ext();
    test_status();
    test_pps_status();
    test_manufacturer_info();
    test_battery_caps();
    test_battery_status_and_pct();
    test_revision();
    test_ignores_non_sop_and_continuation_chunks();
    test_reset_clears_ext();
    return test_report("test_pd_ext");
}
