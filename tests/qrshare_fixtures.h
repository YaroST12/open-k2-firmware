// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The records the QR share tests build, shared by tests/test_qrshare_records.cpp (the frame goldens) and
// tests/test_qrshare_link.cpp (the link goldens): a boot snapshot, a saved cable, quirk rows, the source's PDOs.
#pragma once
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "k2/chargertest/spec_tool.hpp"
#include "k2/core/bootinfo.hpp"
#include "k2/pd/emk_quirk.hpp"
#include "k2/pd/emrec.hpp"
#include "k2/pd/pd.hpp"
#include "k2/ui/qrshare.hpp"
#include "k2/ui/qrshare_records.hpp"

namespace qsfx {

inline k2::bootinfo::Snapshot boot_snapshot() {
    using namespace k2;
    bootinfo::Snapshot s;
    std::strcpy(s.fw, "1.0");
    std::strcpy(s.git, "fcb3128-dirty");
    s.proto = 1;
    s.mode = bootmode::Mode::PlusRdCc2;
    s.keys = bootmode::kPlus;
    s.pa = bootinfo::kPaOk | bootinfo::kPaBack | bootinfo::kPaMinus;
    s.reset_flags = 0x24000000;
    s.pin_initial = 2; s.pin_now = 1; s.pin_boot = 1;
    s.move = {true, 650, 2, 1, 0, 3300, 150};
    s.notes[0] = {3, 0, 2};
    s.notes[1] = {4, 1, 3};
    s.notes[2] = {652, 0, 1};
    s.notes[3] = {50, 2, 2};
    s.notes[4] = {600, 2, 2};
    s.notes[5] = {3001, 2, 1};
    s.note_n = 6;
    s.t_ms = 12345; s.vbus_mv = 5012; s.cc1_mv = 3290; s.cc2_mv = 0; s.plus_now = true;
    return s;
}

// A saved clone of the magnetic OnePlus cable (the identity the retired built-in id 3 used to carry), kept as a literal so the
// golden fixtures do not depend on the built-in table.
inline k2::emrec::Record oneplus_mag_clone() {
    const std::uint32_t vdos[5] = {0xFF00A041u, 0x180022D9u, 0x00000000u, 0x11960000u, 0x60082A40u};
    return k2::emrec::make(vdos, 2, "[OnePlus mag]");
}

// A clone with `rows` response rows (at most kMaxRows; eight is the biggest record, 510 bytes).
inline k2::emk_quirk::Quirks quirk_rows(unsigned rows) {
    using namespace k2;
    emk_quirk::Quirks q;
    q.flags = emk_quirk::kQSopPP | emk_quirk::kQMsgIdEcho;
    q.unmatched = emk_quirk::Unmatched::Nak;
    for (unsigned i = 0; i < rows && i < emk_quirk::kMaxRows; i++) {
        const std::uint32_t w[3] = {0xAAAA0000u + i, 0xBBBB0000u + i, 0xCCCC0000u + i};
        emk_quirk::add_row(q, emk_quirk::svdm_row(0x22D9, std::uint8_t(16 + i), emk_quirk::Kind::Ack, w,
                                                   i & 1 ? emk_quirk::kSopPP : emk_quirk::kSopP));
    }
    return q;
}

// Quirk rows that also constrain the request data objects (nreq 1 and 2, with a header mask that is not the full
// kSvdmMask, so the v2 record carries it): the case the plain quirk_rows() above never covers.
inline k2::emk_quirk::Quirks quirk_rows_req() {
    using namespace k2;
    emk_quirk::Quirks q;
    q.flags = emk_quirk::kQMsgIdEcho;
    q.unmatched = emk_quirk::Unmatched::NotSupported;
    emk_quirk::Row r0;
    r0.sop = emk_quirk::kSopP | emk_quirk::kSopPP;
    r0.kind = emk_quirk::Kind::Ack;
    r0.nreq = 1;
    r0.nrep = 2;
    r0.hdr_val = emk_quirk::svdm_req(0x22D9, 16);
    r0.hdr_mask = 0xFFFF8000u | 0x1Fu;   // not kSvdmMask: the v2 form stores it
    r0.req_val[0] = 0x11223344u;
    r0.req_mask[0] = 0xFF00FF00u;
    r0.rep[0] = 0xDEADBEEFu;
    r0.rep[1] = 0xCAFEBABEu;
    emk_quirk::add_row(q, r0);
    emk_quirk::Row r1;
    r1.sop = emk_quirk::kSopP;
    r1.kind = emk_quirk::Kind::Raw;
    r1.nreq = 2;
    r1.nrep = 3;
    r1.hdr_val = emk_quirk::svdm_req(0xFF00, 31);
    r1.hdr_mask = emk_quirk::kSvdmMask;   // the full mask: the v2 form stores only the flag
    r1.req_val[0] = 0x01020304u;
    r1.req_val[1] = 0x05060708u;
    r1.req_mask[0] = 0xFFFFFFFFu;
    r1.req_mask[1] = 0x0F0F0F0Fu;
    r1.rep[0] = 0xAA55AA55u;
    r1.rep[1] = 0x55AA55AAu;
    r1.rep[2] = 0x12345678u;
    emk_quirk::add_row(q, r1);
    return q;
}

inline k2::pd::SourceCaps caps_spr() {
    k2::pd::SourceCaps c;
    c.valid = true;
    c.num_pdos = 5;
    c.active_cc = 1;
    c.spec_rev = 2;
    c.raw_header = 0x51A1;
    const std::uint32_t w[5] = {0x0801912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0xC1DC0 | (0x3u << 30)};
    for (unsigned i = 0; i < 5; i++) c.pdos[i].raw = w[i];
    return c;
}

inline k2::pd::SourceCaps caps_epr() {
    k2::pd::SourceCaps c = caps_spr();
    c.num_pdos = 10;
    c.epr = true;
    c.epr_partial = true;
    c.raw_header = 0x5BB1;
    c.pdos[5] = {};
    c.pdos[6] = {};
    c.pdos[7].raw = 0x0006F12C;   // EPR positions start at 8; the slot values are only carried, not decoded here
    c.pdos[8].raw = 0xA0A1B0C1;
    c.pdos[9].raw = 0x0F0E0D0C;
    return c;
}

// ---- PD Spec (type 9) fixtures, shared with test_qrshare_link (the link goldens) ----
namespace specsec = k2::specsec;
namespace pdspec = k2::pdspec;
namespace qs = k2::qrshare;
using Bytes = std::vector<std::uint8_t>;

// A run of the 1.4 form, and one of the old 41-cell form from the gold wire.
inline specsec::Cell pdspec_cell_at(const void* ctx, std::size_t i) { return static_cast<const specsec::ToolResult*>(ctx)->cells[i]; }

// Every verdict and shape: skips with reasons, passes (a caps pass with a value is a note), fails with limits and a place, an unseen
// value, open limit sides, a pending cell; a source with no EPR (its EPR check and the EPR AVS cells skip). The 1.4 form: 48 cells (the
// stable cells came after it and read pending).
inline specsec::ToolResult pdspec_result_v2() {
    namespace sc = k2::pdspec;
    specsec::ToolResult r;
    r.end = specsec::End::Done;
    r.meta = {pdspec::kFamAll, pdspec::kCableEpr, 100, 50, 0x32, 0, 2};
    for (std::size_t i = 0; i < specsec::kToolCells; ++i) {
        specsec::Cell c = specsec::make_cell(sc::Verdict::Pass, sc::Skip::None, 0, std::int16_t(i * 7));
        if (i >= specsec::kToolCellsV4) c = specsec::Cell{};
        else if (i >= specsec::kToolCellsV1 || i == 4) c = specsec::make_cell(sc::Verdict::Skip, sc::Skip::NoEpr, 0);   // a source with no EPR
        else if (i % 11 == 3) c = specsec::make_cell(sc::Verdict::Skip, sc::Skip::NoSce, 0);
        else if (i % 13 == 5) c = specsec::make_cell(sc::Verdict::Skip, sc::Skip::SelfPowered, 0);
        else if (i == 8) c = specsec::make_cell(sc::Verdict::Pending, sc::Skip::None, 0);
        else {
            c.n = std::uint16_t(1 + i * 3);
            c.lo = std::int16_t(-50 - int(i)); c.hi = std::int16_t(80 + int(i));
            if (i % 5 == 0) { c.code = specsec::make_cell(sc::Verdict::Fail, sc::Skip::None, 0).code; c.fails = std::uint8_t(2 + i); c.a = 2; c.b = std::uint8_t(i); }
            if (i == 12) c.value = specsec::kUnseen;
            if (i == 14) c.hi = specsec::kUnseen;
            if (i == 20) c.value = -300;
        }
        r.cells[i] = c;
    }
    r.meta.notes = specsec::notes_of(r.cells);
    return r;
}

// The 1.5 record (ver 3): the v2 run, with the true fail counts the cells cannot hold: a check at 624 fails (a cell reads 255), one at 300,
// one at 127 / 128 (the LEB128 edge), the rest as the cell has them.
struct PdSpecV3 {
    specsec::ToolResult r = pdspec_result_v2();
    std::array<std::uint16_t, specsec::kToolCells> fails{};
    PdSpecV3() {
        r.meta.ver = 3;
        for (std::size_t i = 0; i < specsec::kToolCells; ++i) fails[i] = r.cells[i].fails;
        const std::pair<std::size_t, std::uint16_t> big[] = {{10, 624}, {15, 300}, {25, 127}, {30, 128}};
        for (const auto& [i, f] : big) {
            r.cells[i] = specsec::make_cell(k2::pdspec::Verdict::Fail, k2::pdspec::Skip::None, f, std::int16_t(i * 9));
            r.cells[i].n = std::uint16_t(f + 5); r.cells[i].lo = -20; r.cells[i].hi = 40;
            fails[i] = f;
        }
        r.meta.notes = specsec::notes_of(r.cells);
    }
};
inline specsec::Cell pdspec_v3_cell_at(const void* ctx, std::size_t i) { return static_cast<const PdSpecV3*>(ctx)->r.cells[i]; }
inline std::uint16_t pdspec_v3_fails_at(const void* ctx, std::size_t i) { return static_cast<const PdSpecV3*>(ctx)->fails[i]; }
inline Bytes pdspec_record_v3(const PdSpecV3& s) {
    Bytes b(qs::records::kMaxPdSpec);
    b.resize(qs::records::pdspec(s.r.meta, s.r.end, s.r.why, s.r.unconfirmed, specsec::kToolCellsV4, pdspec_v3_cell_at, &s, b, pdspec_v3_fails_at));
    return b;
}

// The version 7 record (spec_record.hpp) of a fake-Env engine run: tests/fixtures/pdspec/tool_v7_gold.hex (tests/test_pdspec_engine.cpp
// writes it), as the K2's share sends it.
inline Bytes pdspec_record_v7() {
    std::string h;
    std::ifstream("tests/fixtures/pdspec/tool_v7_gold.hex") >> h;
    Bytes w;
    for (std::size_t i = 0; i + 1 < h.size(); i += 2) w.push_back(std::uint8_t(std::stoi(h.substr(i, 2), nullptr, 16)));
    return w;
}

// A version 7 record with the probe lists (tests/fixtures/pdspec/tool_v7_lists.hex, its first line: tests/test_spec_record.cpp writes it).
inline Bytes pdspec_record_v7_lists() {
    std::string h;
    std::ifstream("tests/fixtures/pdspec/tool_v7_lists.hex") >> h;
    Bytes w;
    for (std::size_t i = 0; i + 1 < h.size(); i += 2) w.push_back(std::uint8_t(std::stoi(h.substr(i, 2), nullptr, 16)));
    return w;
}

inline specsec::ToolResult pdspec_result_v1() {
    std::string h;
    std::ifstream("tests/fixtures/pdspec/tool_v1_gold.hex") >> h;
    Bytes w;
    for (std::size_t i = 0; i + 1 < h.size(); i += 2) w.push_back(std::uint8_t(std::stoi(h.substr(i, 2), nullptr, 16)));
    specsec::ToolResult r;
    specsec::from_wire(w.data(), w.size(), r);   // the gold wire reads (test_qrshare_records checks the round trip)
    return r;
}

// cells 0: the form of the record's version as it was written (41 cells in ver 1, 48 in the 1.4 records).
inline Bytes pdspec_record(const specsec::ToolResult& r, std::size_t cells = 0) {
    Bytes b(qs::records::kMaxPdSpec);
    if (!cells) cells = r.meta.ver == 1 ? specsec::kToolCellsV1 : specsec::kToolCellsV4;
    const std::size_t n = qs::records::pdspec(r.meta, r.end, r.why, r.unconfirmed, cells, pdspec_cell_at, &r, b);
    b.resize(n);
    return b;
}

}  // namespace qsfx
