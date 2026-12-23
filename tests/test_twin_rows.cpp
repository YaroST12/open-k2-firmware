// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the twin's page texts (k2/ui/twin_rows.hpp): one PDO in the twin's words, the facts range cell, the line wrap
// and the Details page rows.
#include <cstdint>
#include <string>

#include "k2/core/strpack.hpp"
#include "k2/ui/twin_rows.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::twin_rows;

namespace {

// Raw sink PDO words.
constexpr uint32_t kFix5v3a = 0x0001912Cu;                                          // fixed 5 V 3 A
constexpr uint32_t kVar5to20 = (2u << 30) | (400u << 20) | (100u << 10) | 320u;     // variable 5-20 V 3.2 A
constexpr uint32_t kBat5to20 = (1u << 30) | (400u << 20) | (100u << 10) | 240u;     // battery 5-20 V 60 W
constexpr uint32_t kPps = (3u << 30) | (110u << 17) | (33u << 8) | 100u;             // PPS 3.3-11 V 5 A
constexpr uint32_t kVarOdd = (2u << 30) | (430u << 20) | (95u << 10) | 325u;         // variable 4.75-21.5 V 3.25 A

std::string pdo(uint32_t raw) {
    StrBuf<24> b;
    put_pdo(b, pd::decode_pdo(raw));
    return std::string(b.view());
}
std::string range(uint32_t raw, std::size_t max) {
    StrBuf<24> b;
    put_range(b, pd::decode_pdo(raw), max);
    return std::string(b.view());
}
std::string key(const Row &r) {
    char b[24];
    return std::string(strpack::unpack(r.key, b));
}

void test_pdo_words() {
    CHECK_STR(pdo(kFix5v3a).c_str(), "5V 3A");
    CHECK_STR(pdo(kVar5to20).c_str(), "5-20V 3.2A");
    CHECK_STR(pdo(kBat5to20).c_str(), "5-20V 60W");
    CHECK_STR(pdo(kPps).c_str(), "3.3-11V 5A");
    CHECK_STR(tag(pd::PdoType::Variable), "Var");
    CHECK_STR(tag(pd::PdoType::Pps), "PPS");
}

void test_range_cell() {
    CHECK_STR(range(kVar5to20, 15).c_str(), "var 5-20V 3.2A");
    CHECK_STR(range(kBat5to20, 15).c_str(), "bat 5-20V 60W");
    CHECK_STR(range(kPps, 15).c_str(), "PPS 3.3-11V 5A");
    // Too wide for the half: the rating goes, the range stays.
    CHECK_STR(range(kVarOdd, 15).c_str(), "var 4.75-21.5V");
}

void test_wrap() {
    CHECK_EQ(wrap("USB 2.0 480M", 14), std::size_t(12));
    CHECK_EQ(wrap("USB 3.2 Gen2 10G +DP 2-lane", 14), std::size_t(12));   // "USB 3.2 Gen2"
    CHECK_EQ(wrap("ABCDEFGHIJKLMNOP", 14), std::size_t(14));              // no space: a hard break, the rest on the next row
}

// The sniff-only twin (the user's twin 1): two sink PDOs and the Request it made, no identity, no USB data.
twin::Twin sparse() {
    twin::Twin t;
    const char name[] = "Device 65W";
    for (std::size_t i = 0; name[i]; i++) t.name[i] = name[i];
    t.pdos[t.num_pdos++] = kFix5v3a;
    t.pdos[t.num_pdos++] = kVar5to20;
    t.pd_rev = 2;
    t.rdo = (4u << 28) | (325u << 10) | 325u;   // object 4, 3.25 A operating and max
    t.rdo_pdo = (400u << 10) | 325u;            // source fixed 20 V 3.25 A
    return t;
}

std::string rows_of(const twin::Twin &t) {
    Row first;
    const int n = row(t, 0, first);
    std::string all;
    for (int i = 0; i < n; i++) {
        Row x;
        row(t, i, x);
        all += key(x) + "=" + std::string(x.val.view()) + ((x.flags & kFRule) ? "|R" : "") + ((x.flags & kFDim) ? "|D" : "") + ";";
        // A value beside a key fits the kit tail; a row of its own (no key) fits the text column.
        CHECK_EQ(x.val.view().size() <= (key(x).empty() ? std::size_t(22) : kValMax), true);
        CHECK_EQ(key(x).size() + x.val.view().size() <= std::size_t(20), true);
    }
    return all;
}

void test_rows_sparse() {
    const twin::Twin t = sparse();
    Row r;
    row(t, 0, r);
    CHECK_STR(std::string(r.val.view()).c_str(), "Device 65W");
    CHECK_EQ(int(r.flags & kFText) != 0, 1);
    CHECK_STR(rows_of(t).c_str(),
              "=Device 65W;"
              "Learned=not recorded|R|D;PD=rev 3.x;"
              "VID:PID=not asked|R|D;"
              "Asked=20V 3.25A|R;Against=20V 3.25A;");   // the PDO position is the shell's
}

// A placeholder VID shows no ids: "none" when something was stored, "not asked" when nothing was.
void test_rows_placeholder_vid() {
    for (const uint16_t vid : {uint16_t(0), uint16_t(0xFFFF)}) {
        twin::Twin t = sparse();
        t.vid = vid;
        t.pid = 0x4EE7;
        const std::string all = rows_of(t);
        CHECK_EQ(all.find("VID:PID=none|R|D;") != std::string::npos, true);
        CHECK_EQ(all.find("4EE7"), std::string::npos);
    }
}

void test_rows_full() {
    twin::Twin t = sparse();
    t.vid = 0x18D1;
    t.pid = 0x4EE7;
    t.id_hi = 2u << 4;                               // UFP peripheral
    t.pdos[t.num_pdos++] = kPps;
    t.rdo = (2u << 28) | (300u << 10) | 325u;        // object 2, 3 A operating, 3.25 A max
    t.rdo_pdo = 0x0002D12Cu;                         // source 9 V 3 A
    t.revision = 0x31100000u;                        // an inline interrogation's Revision answer: PD 3.1, version 1.0
    t.decl.n_svids = 2;
    t.decl.svids = {0xFF01, 0x8087};
    t.method = twin::Method::Sniff;                  // learned by a sniff that also caught a Revision: still a sniff
    const std::string all = rows_of(t);
    CHECK_EQ(all.find("Learned=inline sniff|R;PD=rev 3.1 v1.0;") != std::string::npos, true);
    t.method = twin::Method::Asked;
    CHECK_EQ(rows_of(t).find("Learned=inline asked|R;") != std::string::npos, true);
    t.method = twin::Method::Alone;
    CHECK_EQ(rows_of(t).find("Learned=device alone|R;") != std::string::npos, true);
    CHECK_EQ(all.find("VID:PID=18D1:4EE7|R;=GOOGLE;UFP=peripheral;") != std::string::npos, true);
    CHECK_EQ(all.find("PPS=") == std::string::npos, true);   // the sink PDOs are the grid's (test_grid), not rows
    CHECK_EQ(all.find("Asked=9V 3A|R;Max=3.25A;Against=9V 3A;") != std::string::npos, true);
    CHECK_EQ(all.find("Position") == std::string::npos, true);
    CHECK_EQ(all.find("SVIDs=DISPLAYPORT|R;=INTEL/TB;") != std::string::npos, true);   // by name; the numbers are the shell's
    // no sink PDOs: one dim row says so; a Higher Capability 5 V level: the Needs row
    twin::Twin e;
    CHECK_EQ(rows_of(e).find("Sink caps=not asked|R|D;") != std::string::npos, true);
    e.pdos[e.num_pdos++] = kFix5v3a | twin::kPdoHigherCapability;
    CHECK_EQ(rows_of(e).find("Needs=more than 5V|R;") != std::string::npos, true);
    // the bank learned alone (HW 2026-11-30): its SKEDB PDPs in the Sink tab's PDP form, under the Needs row
    e.sink_ext_len = 24;
    e.sink_ext[18] = 5; e.sink_ext[19] = 100; e.sink_ext[20] = 100;
    CHECK_EQ(rows_of(e).find("Needs=more than 5V|R;PDP=SPR 100W;") != std::string::npos, true);
    e.sink_ext[17] = 0x21; e.sink_ext[19] = 60;   // PPS + AVS, operational below max: wraps, never cut
    CHECK_EQ(rows_of(e).find("PDP=SPR 60/100W;=PPS AVS;") != std::string::npos, true);
    e.sink_ext_len = 20;   // too short for the PDPs: no row
    CHECK_EQ(rows_of(e).find("PDP=") == std::string::npos, true);
    StrBuf<32> p;
    const std::uint8_t epr[24] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 65, 0, 0, 140};
    put_skedb_pdp(p, epr, 24);
    CHECK_STR(std::string(p.view()).c_str(), "SPR 65W EPR 140W");
    p.clear();
    const std::uint8_t zero[21] = {};
    put_skedb_pdp(p, zero, 21);
    CHECK_STR(std::string(p.view()).c_str(), "Present");
}

// The sink PDOs as the charger results' ResultGrid: "^" a section rule, the label strip, then each cell as volts/current.
std::string grid_of(const twin::Twin &t) {
    std::string all;
    GridText txt;
    kit::ResultRowSpec r;
    const int n = grid_row(t, -1, r, txt);
    for (int i = 0; i < n; i++) {
        r = {};
        CHECK_EQ(grid_row(t, i, r, txt), n);
        if (r.section) all += "^";
        all += std::string(r.label) + "|";
        for (int c = 0; c < r.n; c++) {
            CHECK_EQ(int(r.cells[c].verdict), int(kit::Verdict::Noted));   // a capability, never a verdict
            all += std::string(r.cells[c].label) + "/" + std::string(r.cells[c].current) + " ";
        }
        all += ";";
    }
    return all;
}

void test_grid() {
    twin::Twin t;
    CHECK_STR(grid_of(t).c_str(), "");   // no sink PDOs: no grid (the rows say "not asked")
    // Seven fixed levels: five cells, then a continuation line without a label; equal currents share the bracket text.
    for (uint32_t mv : {5000u, 9000u, 12000u, 15000u, 20000u, 28000u, 36000u})
        t.pdos[t.num_pdos++] = ((mv / 50) << 10) | (mv <= 15000 ? 300u : 500u);
    CHECK_STR(grid_of(t).c_str(), "PD|5V/3A 9V/3A 12V/3A 15V/3A 20V/5A ;|28V/5A 36V/5A ;");
    // Ranges: a line per kind, two to a line, the kind on the strip, a rule above each kind.
    twin::Twin r = sparse();   // 5V 3A, var 5-20V 3.2A
    r.pdos[r.num_pdos++] = kPps;
    r.pdos[r.num_pdos++] = kBat5to20;
    r.pdos[r.num_pdos++] = kVarOdd;
    CHECK_STR(grid_of(r).c_str(), "PD|5V/3A ;^PPS|3.3-11V/5A ;^Var|5-20V/3.2A 4.75-21.5V/3.25A ;^Bat|5-20V/60W ;");
    // The EPR objects (positions 8..) on a line of their own below the SPR kinds; an SPR AVS APDO is an AVS cell.
    twin::Twin e;
    e.pdos[e.num_pdos++] = kFix5v3a;
    e.pdos[e.num_pdos++] = 0xE0000000u | (200u << 10) | 225u;   // SPR AVS 9-20 V
    e.epr[e.num_epr++] = (560u << 10) | 500u;                     // 28 V 5 A
    e.epr[e.num_epr++] = 0xD0000000u | (360u << 17) | (150u << 8) | 140u;   // EPR AVS 15-36 V 140 W
    CHECK_STR(grid_of(e).c_str(), "PD|5V/3A ;^AVS|9-20V/45W ;^EPR|28V/5A 15-36V/140W ;");
}

}  // namespace

int main() {
    test_grid();
    test_pdo_words();
    test_range_cell();
    test_wrap();
    test_rows_sparse();
    test_rows_full();
    test_rows_placeholder_vid();
    return test_report("test_twin_rows");
}
