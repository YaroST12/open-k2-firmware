// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD Spec tool's result: what one tool run (all families, every check the engine has) keeps, as plain data. Pure: no engine, no
// driver. Beside specsec::Result (the Deep section's 32 polite checks, whose wire the old cards and journals keep) this one carries all
// pdspec::kChecks cells, grouped the way the tool's Results page lists them. The cells are specsec::Cell, so spec_text.hpp reads them.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "k2/chargertest/spec_section.hpp"
#include "k2/pdspec/result.hpp"

namespace k2::specsec {

// The groups of the Results page, in the order they are listed (the Results labels of the lab: Caps / Fixed / PPS / AVS / Timeout / Reset,
// then the EPR AVS walk, which came with the 1.4 record: the first 41 cells keep the old record's order, the new ones follow).
enum class ToolGroup : std::uint8_t { Caps, Fixed, Pps, Avs, Timeout, Reset, EprAvs, Count };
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
};
inline constexpr std::size_t kToolCells = kToolOrder.size();
static_assert(kToolCells == sc::kChecks, "the tool judges every check");
inline constexpr std::array<std::uint8_t, kToolGroups> kToolGroupSize{5, 9, 10, 7, 2, 8, 7};
// The cells of the old record (before the EPR AVS walk): the first ones of kToolOrder.
inline constexpr std::size_t kToolCellsV1 = pdspec::kChecksV41;
static_assert(kToolOrder[kToolCellsV1 - 1] == C::ReattachCaps && kToolOrder[kToolCellsV1] == C::EAvsMonotonic, "the old cells come first");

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
    std::uint8_t ver = 1;                       // 1 = the old record, 2 = the 1.4 record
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
static_assert(sizeof(ToolResult) == 4 + 12 * kToolCells + 8, "the arena holds it: four header bytes, twelve per cell, the meta");

constexpr void fill_from_aggs(ToolResult& r, const std::array<sc::Agg, sc::kChecks>& agg, End e, std::uint8_t why, bool unconfirmed,
                              const ToolMeta& m = {2}) {
    r.end = e; r.why = why; r.unconfirmed = unconfirmed;
    for (std::size_t i = 0; i < kToolCells; ++i) r.cells[i] = cell_of(kToolOrder[i], agg[static_cast<std::size_t>(kToolOrder[i])]);
    r.meta = m; r.meta.ver = 2; r.meta.notes = notes_of(r.cells);
}

// The wire form (the card's spec record): end, why, flags, then per cell code, fails, value, lo, hi, n (little endian), a, b; then the trailer:
// version (2), families (u16), cable id, cable current (50 mA), cable voltage (V), revision, notes. The old form (kToolWireV1) stops after
// the first kToolCellsV1 cells; its missing cells read pending.
inline constexpr std::size_t kToolCellBytes = 12, kToolTrailer = 8;
inline constexpr std::size_t kToolWireV1 = 3 + kToolCellBytes * kToolCellsV1;
inline constexpr std::size_t kToolWireBytes = 3 + kToolCellBytes * kToolCells + kToolTrailer;
using ToolWire = std::array<std::uint8_t, kToolWireBytes>;
constexpr void put_head(ToolWire& w, End e, std::uint8_t why, bool unconfirmed) {
    w[0] = static_cast<std::uint8_t>(e); w[1] = why; w[2] = unconfirmed ? 1 : 0;
}
constexpr void put_trailer(ToolWire& w, const ToolMeta& m, std::uint8_t notes) {
    const std::size_t o = 3 + kToolCellBytes * kToolCells;
    w[o] = 2; w[o + 1] = static_cast<std::uint8_t>(m.families & 0xFF); w[o + 2] = static_cast<std::uint8_t>(m.families >> 8);
    w[o + 3] = m.cable_id; w[o + 4] = m.cable_ma50; w[o + 5] = m.cable_mv1000; w[o + 6] = m.rev; w[o + 7] = notes;
}
constexpr void put_cell(ToolWire& w, std::size_t i, const Cell& c) {
    const auto put16 = [&](std::size_t at, std::uint16_t v) { w[at] = static_cast<std::uint8_t>(v & 0xFF); w[at + 1] = static_cast<std::uint8_t>(v >> 8); };
    const std::size_t o = 3 + kToolCellBytes * i;
    w[o] = c.code; w[o + 1] = c.fails;
    put16(o + 2, static_cast<std::uint16_t>(c.value)); put16(o + 4, static_cast<std::uint16_t>(c.lo));
    put16(o + 6, static_cast<std::uint16_t>(c.hi)); put16(o + 8, c.n);
    w[o + 10] = c.a; w[o + 11] = c.b;
}
constexpr void to_wire(const ToolResult& r, ToolWire& w) {
    put_head(w, r.end, r.why, r.unconfirmed);
    for (std::size_t i = 0; i < kToolCells; ++i) put_cell(w, i, r.cells[i]);
    put_trailer(w, r.meta, notes_of(r.cells));
}
// The wire form straight from the engine's aggregates (no ToolResult on the caller's stack).
constexpr void wire_from_aggs(ToolWire& w, const std::array<sc::Agg, sc::kChecks>& agg, End e, std::uint8_t why, bool unconfirmed,
                              const ToolMeta& m = {2}) {
    put_head(w, e, why, unconfirmed);
    unsigned notes = 0;   // as notes_of, counted on the way (no cell array on the caller's stack)
    for (std::size_t i = 0; i < kToolCells; ++i) {
        const Cell c = cell_of(kToolOrder[i], agg[static_cast<std::size_t>(kToolOrder[i])]);
        put_cell(w, i, c);
        if (i < kToolCaps && c.verdict() == sc::Verdict::Pass && c.value != 0) ++notes;
    }
    put_trailer(w, m, static_cast<std::uint8_t>(notes > 255 ? 255 : notes));
}
constexpr Cell get_cell(const std::uint8_t* w, std::size_t i) {
    const std::size_t p = 3 + kToolCellBytes * i;
    const auto get16 = [&](std::size_t at) { return static_cast<std::uint16_t>(w[at] | (w[at + 1] << 8)); };
    Cell c;
    c.code = w[p]; c.fails = w[p + 1];
    c.value = static_cast<std::int16_t>(get16(p + 2)); c.lo = static_cast<std::int16_t>(get16(p + 4));
    c.hi = static_cast<std::int16_t>(get16(p + 6)); c.n = get16(p + 8);
    c.a = w[p + 10]; c.b = w[p + 11];
    return c;
}
// Whether the bytes are a record of this form (the length, the end, the flags, every cell's verdict and skip), without decoding it.
constexpr bool wire_valid(const std::uint8_t* w, std::size_t n) {
    if ((n != kToolWireBytes && n != kToolWireV1) || w[0] > kEndMax || (w[2] & ~1u)) return false;
    const std::size_t cells = n == kToolWireV1 ? kToolCellsV1 : kToolCells;
    if (n == kToolWireBytes) {
        const std::size_t o = 3 + kToolCellBytes * kToolCells;
        if (w[o] != 2 || (static_cast<std::uint16_t>(w[o + 1] | (w[o + 2] << 8)) & ~pdspec::kFamAll) || w[o + 3] > pdspec::kCableRefused) return false;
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
    r.end = static_cast<End>(w[0]); r.why = w[1]; r.unconfirmed = (w[2] & 1u) != 0;
    const std::size_t cells = n == kToolWireV1 ? kToolCellsV1 : kToolCells;
    for (std::size_t i = 0; i < kToolCells; ++i) r.cells[i] = i < cells ? get_cell(w, i) : Cell{};
    r.meta = {};
    if (n == kToolWireBytes) {
        const std::size_t o = 3 + kToolCellBytes * kToolCells;
        r.meta.ver = 2; r.meta.families = static_cast<std::uint16_t>(w[o + 1] | (w[o + 2] << 8)); r.meta.cable_id = w[o + 3];
        r.meta.cable_ma50 = w[o + 4]; r.meta.cable_mv1000 = w[o + 5]; r.meta.rev = w[o + 6]; r.meta.notes = w[o + 7];
    } else {
        r.meta.notes = notes_of(r.cells);
    }
    return true;
}

}  // namespace k2::specsec
