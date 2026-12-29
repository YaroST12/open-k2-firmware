// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD Spec tool's result: what one tool run (all families, every check the engine has) keeps, as plain data. Pure: no engine, no
// driver. Beside specsec::Result (the Deep section's 32 polite checks, whose wire the old cards and journals keep) this one carries all
// pdspec::kChecks cells, grouped the way the tool's Results page lists them. The cells are specsec::Cell, so spec_text.hpp reads them.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/chargertest/spec_record.hpp"
#include "k2/chargertest/spec_section.hpp"
#include "k2/pdspec/result.hpp"

namespace k2::specsec {

// The groups of the Results page, in the order they are listed (the Results labels of the lab: Caps / Fixed / PPS / AVS / Timeout / Reset,
// then the EPR AVS walk, which came with the 1.4 record: the first 41 cells keep the old record's order, the new ones follow; then the
// stable checks of the version 5 record, after the 48 cells of the 1.4 one).
enum class ToolGroup : std::uint8_t { Caps, Fixed, Pps, Avs, Timeout, Reset, EprAvs, Stable, Analysis, Probes, Count };
inline constexpr std::size_t kToolGroups = static_cast<std::size_t>(ToolGroup::Count);

inline constexpr std::array kToolOrder{
    // Caps: the PDO order and the power rules, judged once at the start.
    C::PdoOrder, C::PdpFixed, C::PdpAvs, C::PdpPps, C::PdpEpr,
    // Fixed steps: the transition walk.
    C::AcceptTime, C::PsRdyTime, C::SrcStart, C::PsRdyEarly, C::PsRdyLow, C::RiseTime, C::FallTime, C::Overshoot, C::Accuracy,
    // PPS and AVS: sweeps and slams.
    C::PpsMonotonic, C::PpsAccuracy, C::PpsSettle, C::PpsBand, C::PpsPsRdy, C::PpsOvershoot, C::PpsTransient, C::PpsStatus,
    C::PpsStatusTime, C::PpsTrack,
    C::AvsMonotonic, C::AvsAccuracy, C::AvsBand, C::AvsPsRdy, C::AvsOvershoot, C::AvsTransient, C::AvsTrack,
    // Timeout: silence in a PPS / EPR contract.
    C::PpsKeepAlive, C::EprKeepAlive,
    // Reset: the observer, the K2's Hard Reset and the detach gap.
    C::SourceReset, C::HrSafe0V, C::HrRecover, C::HrTurnOn, C::HrCaps, C::DetachSafe0V, C::Reattach, C::ReattachCaps,
    // EPR AVS: the walk of the EPR AVS window (the 1.4 record).
    C::EAvsMonotonic, C::EAvsAccuracy, C::EAvsBand, C::EAvsPsRdy, C::EAvsOvershoot, C::EAvsTransient, C::EAvsTrack,
    // Stable: every programmable level held still (the version 5 record).
    C::PpsStable, C::AvsStable, C::EAvsStable,
    // Analysis: gain, step, range and PS_RDY early over the levels a pass measured (version 7 only).
    C::PpsGain, C::AvsGain, C::EAvsGain, C::PpsStep, C::AvsStep, C::EAvsStep, C::PpsRange, C::AvsRange, C::EAvsRange,
    C::PpsRdyEarly, C::AvsRdyEarly, C::EAvsRdyEarly,
    // Probes: toggles, backlash, entry and handoff (the version 7 record only).
    C::PpsToggle, C::AvsToggle, C::EAvsToggle, C::PpsBacklash, C::AvsBacklash, C::EAvsBacklash, C::ApdoEntry, C::ApdoHandoff,
    // Appended after the probes (version 7 only, cells by id): the spec figure of a small PPS step's PS_RDY, a note.
    C::PpsRdySpec,
    // The offers and the EPR entry over a cable under 5 A (version 7 only).
    C::CableLimit,
};
inline constexpr std::size_t kToolCells = kToolOrder.size();
static_assert(kToolCells == sc::kChecks, "the tool judges every check");
inline constexpr std::array<std::uint8_t, kToolGroups> kToolGroupSize{5, 9, 10, 7, 2, 8, 7, 3, 12, 10};
// The cells of the old record (before the EPR AVS walk): the first ones of kToolOrder.
inline constexpr std::size_t kToolCellsV1 = pdspec::kChecksV41;
static_assert(kToolOrder[kToolCellsV1 - 1] == C::ReattachCaps && kToolOrder[kToolCellsV1] == C::EAvsMonotonic, "the old cells come first");
// The cells of the 1.4 record (versions 2 to 4): the first ones of kToolOrder; version 5 adds the rest behind its trailer.
inline constexpr std::size_t kToolCellsV4 = pdspec::kChecksV48;
// The cells of versions 5 and 6 (frozen: a check added later is only in version 7, spec_record.hpp, which carries cells by id).
inline constexpr std::size_t kToolCellsV5 = 51;
static_assert(kToolCells >= kToolCellsV5);
static_assert(kToolOrder[kToolCellsV4 - 1] == C::EAvsTrack && kToolOrder[kToolCellsV4] == C::PpsStable, "the 1.4 cells come first");

constexpr ToolGroup tool_group(std::size_t i) {
    std::size_t end = 0;
    for (std::size_t g = 0; g < kToolGroups; ++g) {
        end += kToolGroupSize[g];
        if (i < end) return static_cast<ToolGroup>(g);
    }
    return ToolGroup::Count;
}
constexpr std::size_t tool_group_first(ToolGroup g) {
    std::size_t at = 0;
    for (std::size_t k = 0; k < static_cast<std::size_t>(g); ++k) at += kToolGroupSize[k];
    return at;
}
static_assert(tool_group_first(ToolGroup::Count) == kToolCells, "the groups cover the order");
inline constexpr const char* tool_group_name(ToolGroup g) {
    switch (g) {
        case ToolGroup::Caps: return K2_P("Caps");
        case ToolGroup::Fixed: return K2_P("Fixed");
        case ToolGroup::Pps: return "PPS";
        case ToolGroup::Avs: return "AVS";
        case ToolGroup::Timeout: return K2_P("Timeout");
        case ToolGroup::Reset: return K2_P("Reset");
        case ToolGroup::EprAvs: return K2_P("EPR AVS");
        case ToolGroup::Stable: return K2_P("Stable");
        case ToolGroup::Analysis: return K2_P("Analysis");
        case ToolGroup::Probes: return K2_P("Probes");
        case ToolGroup::Count: break;
    }
    return "?";
}
// The index of a check in kToolOrder (kToolCells when it has none).
constexpr std::size_t tool_index(C c) {
    for (std::size_t i = 0; i < kToolCells; ++i)
        if (kToolOrder[i] == c) return i;
    return kToolCells;
}

// What the run was set up with and heard, beside the cells (the 1.4 record's trailer; a record of the old form reads ver 1, the defaults).
struct ToolMeta {
    std::uint16_t families = pdspec::kFamAll;   // the family mask the run used (pdspec kFam*)
    std::uint8_t cable_id = 0;                  // the cable presented (pdspec kCable*; 0 = none chosen)
    std::uint8_t cable_ma50 = 0, cable_mv1000 = 0;   // its limits: current in 50 mA, voltage in volts
    std::uint8_t rev = 0;                       // the PD revision the source reported (major << 4 | minor, 0x20 .. 0x33; 0 = not heard)
    std::uint8_t notes = 0;                     // the caps findings that passed as a note (derived from the cells; the wire carries it for the QR)
    std::uint8_t ver = 1;                       // 1 = the old record, 2 = the 1.4 record, 3 = with the whole fail counts and a sequence
    std::uint16_t seq = 0;                      // the card store's order of its sections (3 only; 0 = none or older)
    constexpr bool operator==(const ToolMeta& o) const {
        return families == o.families && cable_id == o.cable_id && cable_ma50 == o.cable_ma50 && cable_mv1000 == o.cable_mv1000 &&
               rev == o.rev && ver == o.ver;
    }
};
inline constexpr std::size_t kToolCaps = kToolGroupSize[0];   // the first cells are the caps rules (a pass with a value is a note)
// The caps findings that passed as a note: a pass whose worst value is a finding bit (value <= hi, caps_meas).
constexpr std::uint8_t notes_of(const std::array<Cell, kToolCells>& cells) {
    unsigned n = 0;
    for (std::size_t i = 0; i < kToolCaps; ++i)
        if (cells[i].verdict() == sc::Verdict::Pass && cells[i].value != 0) ++n;
    return static_cast<std::uint8_t>(n > 255 ? 255 : n);
}

struct ToolResult {
    End end = End::NotRun;
    std::uint8_t why = 0;        // pdspec::Stop (Fault, Cancelled) or pdspec::StartResult (Refused); 0 = none
    bool unconfirmed = false;    // the end-of-run return to 5 V was not confirmed by the engine
    std::array<Cell, kToolCells> cells{};
    ToolMeta meta{};

    constexpr bool shown() const { return end != End::NotRun; }
    constexpr bool same(const ToolResult& o) const {
        if (end != o.end || why != o.why || unconfirmed != o.unconfirmed || !(meta == o.meta)) return false;
        for (std::size_t i = 0; i < kToolCells; ++i)
            if (!(cells[i] == o.cells[i])) return false;
        return true;
    }
    // pass / fail / skip as the Result's tally reads them (an unverified or pending cell is in none of the three).
    constexpr Result::Tally tally() const {
        Result::Tally t;
        for (const Cell& c : cells) {
            switch (c.verdict()) {
                case sc::Verdict::Pass: ++t.pass; break;
                case sc::Verdict::Fail: ++t.fail; break;
                case sc::Verdict::Skip: ++t.skip; break;
                case sc::Verdict::Pending:
                case sc::Verdict::Unverified: break;
            }
        }
        return t;
    }
};
static_assert(sizeof(ToolResult) == 4 + 12 * kToolCells + 10, "the arena holds it: four header bytes, twelve per cell, the meta");

constexpr void fill_from_aggs(ToolResult& r, const std::array<sc::Agg, sc::kChecks>& agg, End e, std::uint8_t why, bool unconfirmed,
                              const ToolMeta& m = {2}) {
    r.end = e; r.why = why; r.unconfirmed = unconfirmed;
    for (std::size_t i = 0; i < kToolCells; ++i) r.cells[i] = cell_of(kToolOrder[i], agg[static_cast<std::size_t>(kToolOrder[i])]);   // fails saturate at 255 here: the wire has the whole count
    r.meta = m; r.meta.ver = 3; r.meta.notes = notes_of(r.cells);
}

// The wire form (the card's spec record): end, why, flags, then per cell code, fails (low byte), value, lo, hi, n (little endian), a, b
// for the first kToolCellsV4 cells; then the trailer: version, families (u16), cable id, cable current (50 mA), cable voltage (V),
// revision, notes, a sequence number (u16, the order sections were stored in: the store sets it), the count of long counts (at most
// kToolExtMax); version 5 on: the cells past kToolCellsV4 (the stable checks), same form; then per long count its cell index and the high
// byte of its fails (the cell's byte is the low one; a count past the room saturates at 255); version 4 / 6: the run's provenance last.
// The trailer stays where the 1.4 record had it, so its version byte names every form. The old forms read on: version 2 (587 bytes, no
// long counts, no sequence), 3 and 4 (48 cells; the stable cells read pending) and kToolWireV1 (stops after the first kToolCellsV1 cells).
inline constexpr std::size_t kToolCellBytes = 12, kToolTrailer = 8, kToolExtMax = 16;
inline constexpr std::size_t kToolTrailerAt = 3 + kToolCellBytes * kToolCellsV4;   // the version byte, in every form from 2 on
inline constexpr std::size_t kToolMoreAt = kToolTrailerAt + 11;                     // version 5: the cells past kToolCellsV4
inline constexpr std::size_t kToolWireV1 = 3 + kToolCellBytes * kToolCellsV1;
inline constexpr std::size_t kToolWireV2 = kToolTrailerAt + kToolTrailer;
inline constexpr std::size_t kToolWireV3 = kToolWireV2 + 3;                         // the shortest version 3 record (no long counts)
inline constexpr std::size_t kToolWireV5 = kToolMoreAt + kToolCellBytes * (kToolCellsV5 - kToolCellsV4);   // the shortest version 5 one
// Version 4 = version 3 with the trailer byte 4 and the run's provenance record (provenance.hpp, kToolProv bytes) after the long counts;
// version 6 is the same over version 5. A writer makes version 5 (to_wire, wire_from_aggs), put_prov 6.
inline constexpr std::size_t kToolProv = 30;
// The longest record of versions 1-6 (frozen): a buffer for those holds this. A version 7 record has its own bound (kToolRecBytes);
// rec::write returns 0 past the buffer it is given.
inline constexpr std::size_t kToolWireBytes = kToolWireV5 + 2 * kToolExtMax + kToolProv;
static_assert(kToolWireBytes == 688, "the frozen bound of the stored section");
// A version 7 record's bound on the card (report_card_store.hpp kMaxSpecStore): written straight into the store's staging buffer
// (report_card::hw::put_spec_fill), so it is no stack frame. The densest run with the pass-shape checks and the probes (71) is ~1.1 KB:
// the bound is the two-part link's record (qrshare_link.hpp kMaxPartsRecord), so whatever a card keeps a link carries.
inline constexpr std::size_t kToolRecBytes = 1200;
inline constexpr std::uint8_t kToolVer = 5;
using ToolWire = std::array<std::uint8_t, kToolWireBytes>;
// Where cell i sits (version 5 and 6 for the cells past kToolCellsV4).
constexpr std::size_t cell_at(std::size_t i) { return i < kToolCellsV4 ? 3 + kToolCellBytes * i : kToolMoreAt + kToolCellBytes * (i - kToolCellsV4); }
// The long counts start after the cells: behind the trailer, or behind the stable cells.
constexpr std::size_t ext_at(unsigned ver) { return ver >= 5 ? kToolWireV5 : kToolWireV3; }
constexpr void put_head(ToolWire& w, End e, std::uint8_t why, bool unconfirmed) {
    w[0] = static_cast<std::uint8_t>(e); w[1] = why; w[2] = unconfirmed ? 1 : 0;
}
// The cell's bytes (fails: the low byte; the long count goes to the tail).
constexpr void put_cell(ToolWire& w, std::size_t i, const Cell& c, unsigned fails) {
    const auto put16 = [&](std::size_t at, std::uint16_t v) { w[at] = static_cast<std::uint8_t>(v & 0xFF); w[at + 1] = static_cast<std::uint8_t>(v >> 8); };
    const std::size_t o = cell_at(i);
    w[o] = c.code; w[o + 1] = static_cast<std::uint8_t>(fails & 0xFF);
    put16(o + 2, static_cast<std::uint16_t>(c.value)); put16(o + 4, static_cast<std::uint16_t>(c.lo));
    put16(o + 6, static_cast<std::uint16_t>(c.hi)); put16(o + 8, c.n);
    w[o + 10] = c.a; w[o + 11] = c.b;
}
// The trailer and the tail once every cell is in (the tail from the cells' fails): returns the record's length (version 5).
constexpr std::size_t put_trailer(ToolWire& w, const ToolMeta& m, std::uint8_t notes, const std::array<std::uint16_t, kToolCells>& fails) {
    const std::size_t o = kToolTrailerAt, x = ext_at(kToolVer);
    w[o] = kToolVer; w[o + 1] = static_cast<std::uint8_t>(m.families & 0xFF); w[o + 2] = static_cast<std::uint8_t>(m.families >> 8);
    w[o + 3] = m.cable_id; w[o + 4] = m.cable_ma50; w[o + 5] = m.cable_mv1000; w[o + 6] = m.rev; w[o + 7] = notes;
    w[o + 8] = static_cast<std::uint8_t>(m.seq & 0xFF); w[o + 9] = static_cast<std::uint8_t>(m.seq >> 8);
    std::size_t n = 0;
    for (std::size_t i = 0; i < kToolCellsV5; ++i) {
        if (fails[i] < 256) continue;
        if (n == kToolExtMax) { w[cell_at(i) + 1] = 255; continue; }   // no room: the cell saturates
        w[x + 2 * n] = static_cast<std::uint8_t>(i); w[x + 1 + 2 * n] = static_cast<std::uint8_t>(fails[i] >> 8);
        ++n;
    }
    w[o + 10] = static_cast<std::uint8_t>(n);
    return x + 2 * n;
}
constexpr std::size_t to_wire(const ToolResult& r, ToolWire& w) {
    put_head(w, r.end, r.why, r.unconfirmed);
    std::array<std::uint16_t, kToolCells> fails{};
    for (std::size_t i = 0; i < kToolCellsV5; ++i) { put_cell(w, i, r.cells[i], r.cells[i].fails); fails[i] = r.cells[i].fails; }
    return put_trailer(w, r.meta, notes_of(r.cells), fails);
}
// The wire form straight from the engine's aggregates (no ToolResult on the caller's stack); the record's length.
constexpr std::size_t wire_from_aggs(ToolWire& w, const std::array<sc::Agg, sc::kChecks>& agg, End e, std::uint8_t why, bool unconfirmed,
                                     const ToolMeta& m = {2}) {
    put_head(w, e, why, unconfirmed);
    unsigned notes = 0;   // as notes_of, counted on the way (no cell array on the caller's stack)
    std::array<std::uint16_t, kToolCells> fails{};
    for (std::size_t i = 0; i < kToolCellsV5; ++i) {
        const sc::Agg& a = agg[static_cast<std::size_t>(kToolOrder[i])];
        const Cell c = cell_of(kToolOrder[i], a);
        put_cell(w, i, c, a.fails);
        fails[i] = a.fails;
        if (i < kToolCaps && c.verdict() == sc::Verdict::Pass && c.value != 0) ++notes;
    }
    return put_trailer(w, m, static_cast<std::uint8_t>(notes > 255 ? 255 : notes), fails);
}
// The version 7 record (spec_record.hpp) straight from the engine: its aggregates (the true fail counts), the matrix and, when prov holds
// kToolProv bytes, the run's provenance, and the probe lists. A run too long for out drops the lists, then the matrix (the run file's
// blob keeps the lists either way). The length, 0 when it does not fit out even so.
inline std::size_t rec_from_engine(const sc::Engine& eng, End e, std::uint8_t why, bool unconfirmed, const ToolMeta& m,
                                   std::span<const std::uint8_t> prov, std::span<std::uint8_t> out) {
    unsigned notes = 0;
    for (std::size_t i = 0; i < kToolCaps; ++i) {
        const Cell c = cell_of(kToolOrder[i], eng.agg(kToolOrder[i]));
        if (c.verdict() == sc::Verdict::Pass && c.value != 0) ++notes;
    }
    rec::Head h;
    h.end = e; h.why = why; h.unconfirmed = unconfirmed;
    h.families = m.families; h.cable_id = m.cable_id; h.cable_ma50 = m.cable_ma50; h.cable_mv1000 = m.cable_mv1000; h.rev = m.rev;
    h.notes = static_cast<std::uint8_t>(notes > 255 ? 255 : notes); h.seq = m.seq;
    const auto cell = [](const void* ctx, std::size_t id) {
        return cell_of(sc::Check(id), static_cast<const sc::Engine*>(ctx)->agg(sc::Check(id)));
    };
    const auto fails = [](const void* ctx, std::size_t id) { return static_cast<const sc::Engine*>(ctx)->agg(sc::Check(id)).fails; };
    const sc::ProbeLists pl = eng.probe_lists();
    if (const std::size_t n = rec::write(h, cell, fails, &eng, &eng.matrix(), prov, out, &pl)) return n;
    if (const std::size_t n = rec::write(h, cell, fails, &eng, &eng.matrix(), prov, out)) return n;
    return rec::write(h, cell, fails, &eng, nullptr, prov, out);
}
// The version of a record (1 to 7; 0 = not a record) from its length and trailer byte (version 7: its first byte, never an End), before
// it is validated.
constexpr unsigned wire_version(const std::uint8_t* w, std::size_t n) {
    if (rec::is_v7(w, n)) return rec::kVer;
    if (n == kToolWireV1) return 1;
    if (n == kToolWireV2) return w[kToolTrailerAt] == 2 ? 2 : 0;
    if (n < kToolWireV3 || n > kToolWireBytes) return 0;
    const std::uint8_t ver = w[kToolTrailerAt];
    if (ver < 3 || ver > 6) return 0;
    const std::size_t head = ext_at(ver) + (ver == 4 || ver == 6 ? kToolProv : 0);
    if (n < head) return 0;
    const std::size_t tail = n - head;
    return tail % 2 == 0 && tail / 2 <= kToolExtMax && w[kToolTrailerAt + 10] == tail / 2 ? ver : 0;
}
// The family mask of a stored record, 0 = all of them (pdspec::fam_normal). Version 1 kept none: there were no parts of a run then.
// Not a record: a mask of no family (kFamNew alone).
inline std::uint16_t wire_families(const std::uint8_t* w, std::size_t n) {
    const unsigned v = wire_version(w, n);
    if (v == rec::kVer) {
        rec::Index ix;
        return rec::parse(w, n, ix) ? ix.head.families : std::uint16_t(sc::kFamNew);
    }
    if (v < 2) return v ? std::uint16_t(0) : std::uint16_t(sc::kFamNew);
    return static_cast<std::uint16_t>(w[kToolTrailerAt + 1] | (w[kToolTrailerAt + 2] << 8));
}
// The cells a record of that version holds (0 = not a record); the rest read pending.
constexpr std::size_t wire_cells(unsigned ver) {
    return ver == 0 ? 0 : ver == 1 ? kToolCellsV1 : ver <= 4 ? kToolCellsV4 : ver <= 6 ? kToolCellsV5 : kToolCells;
}
constexpr std::size_t wire_cells(const std::uint8_t* w, std::size_t n) { return wire_cells(wire_version(w, n)); }
// The long counts of a version 3 to 6 record.
constexpr std::size_t ext_count(const std::uint8_t* w, std::size_t n) {
    const unsigned v = wire_version(w, n);
    return v >= 3 && v <= 6 ? w[kToolTrailerAt + 10] : 0;
}
// Makes the record in w[0, n) (version 3 or 5, from to_wire / wire_from_aggs) version 4 / 6 with `prov` behind it; the new length (n when
// it is neither).
constexpr std::size_t put_prov(ToolWire& w, std::size_t n, std::span<const std::uint8_t> prov) {
    const unsigned ver = wire_version(w.data(), n);
    if ((ver != 3 && ver != 5) || prov.size() != kToolProv || n + kToolProv > w.size()) return n;
    w[kToolTrailerAt] = static_cast<std::uint8_t>(ver + 1);
    for (std::size_t i = 0; i < kToolProv; ++i) w[n + i] = prov[i];
    return n + kToolProv;
}
// The provenance record of a version 4 or 6 record (empty for any other).
constexpr std::span<const std::uint8_t> wire_prov(const std::uint8_t* w, std::size_t n) {
    const unsigned ver = wire_version(w, n);
    if (ver == rec::kVer) {
        rec::Index ix;
        return rec::parse(w, n, ix) && ix.prov_at ? std::span<const std::uint8_t>{w + ix.prov_at, kToolProv} : std::span<const std::uint8_t>{};
    }
    if (ver != 4 && ver != 6) return {};
    return {w + n - kToolProv, kToolProv};
}
// The cell's long count: fails above 255, from the tail of a version 3 to 6 record (0 when it has none).
constexpr std::uint16_t get_fails_hi(const std::uint8_t* w, std::size_t n, std::size_t i) {
    const std::size_t o = ext_at(wire_version(w, n));
    for (std::size_t k = 0, e = ext_count(w, n); k < e; ++k)
        if (w[o + 2 * k] == i) return static_cast<std::uint16_t>(w[o + 2 * k + 1] << 8);
    return 0;
}
// The cell as the bytes of a version 1-6 record hold it (fails: the low byte only). A cell past wire_cells() of the record is not in it.
constexpr Cell get_cell(const std::uint8_t* w, std::size_t i) {
    const std::size_t p = cell_at(i);
    const auto get16 = [&](std::size_t at) { return static_cast<std::uint16_t>(w[at] | (w[at + 1] << 8)); };
    Cell c;
    c.code = w[p]; c.fails = w[p + 1];
    c.value = static_cast<std::int16_t>(get16(p + 2)); c.lo = static_cast<std::int16_t>(get16(p + 4));
    c.hi = static_cast<std::int16_t>(get16(p + 6)); c.n = get16(p + 8);
    c.a = w[p + 10]; c.b = w[p + 11];
    return c;
}
// Cell i (kToolOrder) as any version holds it, not judged again (fails: the low byte, saturating). Pending past wire_cells().
constexpr Cell cell_raw(const std::uint8_t* w, std::size_t n, std::size_t i) {
    const unsigned ver = wire_version(w, n);
    if (i >= wire_cells(ver)) return Cell{};
    return ver == rec::kVer ? rec::cell(w, n, static_cast<std::size_t>(kToolOrder[i])) : get_cell(w, i);
}
// The revision-claim line (k2proto.js pdSpecClaimSum, pdspec_blob.py claim_sum): the rules of the claimed revision and the ones before it
// the run missed (the fail bits of the word cells, kToolOrder's first kToolCaps), the first named; the PDP rules skipped (the fixed
// set's skip) or judged. Not a check: not in the tally or the score. claim.code 0 = no claim, nothing to say.
struct ClaimSum {
    sc::Claim claim{};
    std::uint8_t missed = 0;
    std::uint8_t first = kToolCaps;   // the cell of the first missed rule (kToolOrder index), kToolCaps = none
    std::int32_t first_bit = 0;
    std::uint8_t caps_judged = 0;     // the caps cells judged (not skipped)
    sc::Skip caps_skip = sc::Skip::None;   // the fixed set's skip: the PDP rules not judged
    constexpr sc::Verdict verdict() const { return !claim.code ? sc::Verdict::Skip : missed ? sc::Verdict::Fail : sc::Verdict::Pass; }
};
constexpr ClaimSum claim_sum(const sc::Claim& claim, const Cell* cells) {
    ClaimSum s;
    s.claim = claim;
    if (!claim.code) return s;
    for (std::size_t i = 0; i < kToolCaps; ++i) {
        const Cell& c = cells[i];
        if (c.verdict() == sc::Verdict::Skip) {
            if (kToolOrder[i] == C::PdpFixed) s.caps_skip = c.skip();
            continue;
        }
        if (!c.measured() || !c.detailed()) continue;
        if (kToolOrder[i] != C::PdoOrder) ++s.caps_judged;
        const std::int32_t f = sc::word_fail_bits(kToolOrder[i], c.value, claim.code, claim.legacy);
        for (std::int32_t b = 1; b <= f && b > 0; b <<= 1) {
            if (!(f & b)) continue;
            if (!s.missed++) { s.first = static_cast<std::uint8_t>(i); s.first_bit = b; }
        }
    }
    return s;
}
// The revision a record's source claims (pdspec::claim_of): the order cell's b and lo, the trailer's revision (a version 1 record has none).
// An EPR check measured raises it to R3.1 (sc::epr_check).
constexpr sc::Claim claim_of(const std::uint8_t* w, std::size_t n) {
    const unsigned ver = wire_version(w, n);
    const Cell o = cell_raw(w, n, 0);
    const std::uint8_t meta = ver == rec::kVer ? w[8] : ver >= 2 ? w[kToolTrailerAt + 6] : 0;
    bool epr = false;
    for (std::size_t i = 0, e = wire_cells(ver); i < e; ++i) epr = epr || (sc::epr_check(kToolOrder[i]) && cell_raw(w, n, i).measured());
    return sc::claim_of(o.b, o.lo, meta, epr);
}
// The same over a result's cells (kToolOrder), the live run's included (meta: the trailer's revision byte, 0 = none kept).
constexpr sc::Claim claim_of(const Cell* cells, std::uint8_t meta = 0) {
    bool epr = false;
    for (std::size_t i = 0; i < kToolCells; ++i) epr = epr || (sc::epr_check(kToolOrder[i]) && cells[i].measured());
    return cells[0].measured() && cells[0].detailed() ? sc::claim_of(cells[0].b, cells[0].lo, meta, epr) : sc::Claim{};
}
// The cell of a record of `n` bytes as a Cell holds it: a count past 255 saturates; a caps cell judged again at the revision the PdoOrder
// cell (the first) heard, so a stored run follows the rule tables (rejudge).
constexpr Cell get_cell(const std::uint8_t* w, std::size_t n, std::size_t i) {
    static_assert(kToolOrder[0] == C::PdoOrder, "the first cell's b is the revision heard");
    if (i >= wire_cells(w, n)) return Cell{};   // a cell the record's version does not hold: pending
    Cell c = cell_raw(w, n, i);
    if (get_fails_hi(w, n, i)) c.fails = 255;
    if (i < kToolCaps) {   // the order cell unmeasured: the revision is not known, the cells stay as kept
        const Cell o = cell_raw(w, n, 0);
        if (o.measured() && o.detailed()) rejudge(kToolOrder[i], c, claim_of(w, n));
    }
    return c;
}
// The cell's true fail count of a record of `n` bytes (a version 1 or 2 record has the byte only; 0 for a cell it does not hold).
constexpr unsigned get_fails(const std::uint8_t* w, std::size_t n, std::size_t i) {
    if (i >= wire_cells(w, n)) return 0u;
    if (wire_version(w, n) == rec::kVer) {
        std::uint16_t f = 0;
        rec::cell(w, n, static_cast<std::size_t>(kToolOrder[i]), &f);
        return f;
    }
    return w[cell_at(i) + 1] | get_fails_hi(w, n, i);
}
// The sequence number of a version 3 to 6 record (0 for an older one).
constexpr std::uint16_t get_seq(const std::uint8_t* w, std::size_t n) {
    if (wire_version(w, n) == rec::kVer) return rec::get_seq(w);
    if (wire_version(w, n) < 3) return 0;
    const std::size_t o = kToolTrailerAt + 8;
    return static_cast<std::uint16_t>(w[o] | (w[o + 1] << 8));
}
// Sets the sequence number of a version 3 to 6 record in place (the store numbers the sections it keeps).
constexpr void put_seq(std::uint8_t* w, std::size_t n, std::uint16_t seq) {
    if (wire_version(w, n) == rec::kVer) { rec::put_seq(w, seq); return; }
    if (wire_version(w, n) < 3) return;
    const std::size_t o = kToolTrailerAt + 8;
    w[o] = static_cast<std::uint8_t>(seq & 0xFF); w[o + 1] = static_cast<std::uint8_t>(seq >> 8);
}
// Whether the bytes are a record of this form (the length, the end, the flags, every cell's verdict and skip), without decoding it.
constexpr bool wire_valid(const std::uint8_t* w, std::size_t n) {
    if (rec::is_v7(w, n)) {
        rec::Index ix;
        return n <= kToolRecBytes && rec::parse(w, n, ix);
    }
    if (n < kToolWireV1 || w[0] > kEndMax || (w[2] & ~1u)) return false;
    const unsigned ver = wire_version(w, n);
    if (ver == 0) return false;
    const std::size_t cells = wire_cells(ver);
    if (ver >= 2) {
        const std::size_t o = kToolTrailerAt;
        if ((static_cast<std::uint16_t>(w[o + 1] | (w[o + 2] << 8)) & ~pdspec::kFamAll) || w[o + 3] > pdspec::kCableRefused) return false;
    }
    if (ver >= 3) {
        const std::size_t o = ext_at(ver);
        for (std::size_t k = 0, e = ext_count(w, n); k < e; ++k)
            if (w[o + 2 * k] >= cells || w[o + 2 * k + 1] == 0) return false;
    }
    for (std::size_t i = 0; i < cells; ++i) {
        const Cell c = get_cell(w, i);
        if (static_cast<unsigned>(c.verdict()) > static_cast<unsigned>(sc::Verdict::Unverified) ||
            static_cast<unsigned>(c.skip()) > static_cast<unsigned>(sc::Skip::NoSce))
            return false;
    }
    return true;
}
// False = not a record of this form (a short, long or damaged one): `r` stays as it was.
constexpr bool from_wire(const std::uint8_t* w, std::size_t n, ToolResult& r) {
    if (!wire_valid(w, n)) return false;
    const unsigned ver = wire_version(w, n);
    if (ver == rec::kVer) {
        rec::Index ix;
        rec::parse(w, n, ix);
        r.end = ix.head.end; r.why = ix.head.why; r.unconfirmed = ix.head.unconfirmed;
        for (std::size_t i = 0; i < kToolCells; ++i) r.cells[i] = get_cell(w, n, i);
        r.meta = {};
        r.meta.ver = 3; r.meta.families = ix.head.families; r.meta.cable_id = ix.head.cable_id; r.meta.cable_ma50 = ix.head.cable_ma50;
        r.meta.cable_mv1000 = ix.head.cable_mv1000; r.meta.rev = ix.head.rev; r.meta.notes = ix.head.notes; r.meta.seq = ix.head.seq;
        return true;
    }
    r.end = static_cast<End>(w[0]); r.why = w[1]; r.unconfirmed = (w[2] & 1u) != 0;
    const std::size_t cells = wire_cells(ver);
    for (std::size_t i = 0; i < kToolCells; ++i) r.cells[i] = i < cells ? get_cell(w, n, i) : Cell{};
    r.meta = {};
    if (ver >= 2) {
        const std::size_t o = kToolTrailerAt;
        // v4 adds the provenance only, v5 / v6 the stable cells: the cells read as v3 (the QR record keeps its form; its cell count says
        // how many it carries)
        r.meta.ver = static_cast<std::uint8_t>(ver > 3 ? 3 : ver); r.meta.families = static_cast<std::uint16_t>(w[o + 1] | (w[o + 2] << 8)); r.meta.cable_id = w[o + 3];
        r.meta.cable_ma50 = w[o + 4]; r.meta.cable_mv1000 = w[o + 5]; r.meta.rev = w[o + 6]; r.meta.notes = w[o + 7];
        r.meta.seq = get_seq(w, n);
    } else {
        r.meta.notes = notes_of(r.cells);
    }
    return true;
}

}  // namespace k2::specsec
