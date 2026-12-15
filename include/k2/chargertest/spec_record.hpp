// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD Spec result record, version 7: one layout for the card's PD Spec section and the QR / link record (docs/features/QR_SHARE.md "PD Spec
// record"). Cells by wire id behind a presence bitmap, so a new check costs only its own bytes; the limits a check names in
// kCommonLimits ride as a 2-bit index; then the result matrix (pdspec::Matrix): 2 bits per (per-level check, column). Pure: host-tested
// in tests/test_spec_record.cpp; tools/pdspec_blob.py and tools/web/k2proto.js decode the same bytes.
//
// Little endian. Head: ver u8 (7) | end u8 (bits 0..6 specsec::End, bit 7 the return to 5 V unconfirmed) | why u8 | families u16 |
// cable id u8 | cable_ma50 u8 | cable_mv1000 u8 | rev u8 | notes u8 | flags u8 (kFlag*) | seq u16 (the card store's order; 0 = none) |
// nid u8 | nid bytes of presence bits (bit i = the record holds check id i; ceil(ids / 8), up to 32 for every u8 id) | the column kinds, 3 bytes (column c at bits
// 2c..2c+1: pdspec kColKind*) | [the run's provenance, kProv bytes, when kFlagProv].
// Cells, one per present id in id order: code u8 (verdict | skip << 3). A pending, skipped or Skip-coded cell ends there. Else fails
// (LEB128, the engine's own count), fields u8 (bit 0 value, 1 lo, 2 hi, 3 n, 4 a, 5 b; bits 6..7 = k > 0: lo and hi are the check's
// k-th kCommonLimits entry, bits 1 and 2 clear), then value, lo, hi as zigzag LEB128 of the cell's i16, n as LEB128, a and b as u8.
// [The probe lists, when kFlagLists: pdspec::ProbeLists (toggle.hpp), its len byte first; after the cells, so a reader that skips a
// newer writer's cells still finds them.]
// [The matrix, when kFlagMatrix: rows = the present ids whose check takes columns (kDefs cols) and was measured (pass, fail or
// unverified), in id order; per row 2 bits (pdspec::Mx) for each column whose kind the row takes; LSB first, the last byte padded.]
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/chargertest/spec_section.hpp"
#include "k2/pd/pd_spec_timing.hpp"
#include "k2/pd/prog_track.hpp"
#include "k2/pdspec/prog_judge.hpp"
#include "k2/pdspec/result.hpp"

namespace k2::specsec::rec {

inline constexpr std::uint8_t kVer = 7;
inline constexpr std::uint8_t kFlagProv = 1, kFlagMatrix = 2, kFlagLists = 4;
inline constexpr std::size_t kHead = 13;           // ver .. seq
inline constexpr std::size_t kIdBytes = (sc::kChecks + 7) / 8;   // presence bytes written: one bit per id this table has
inline constexpr std::size_t kMaxIdBytes = 32;     // presence bytes read: every u8 id (a newer writer's table may be longer)
inline constexpr std::size_t kKindBytes = 3;       // 11 columns x 2 bits
inline constexpr std::size_t kProv = 30;           // provenance::kBytes
inline constexpr std::size_t kCellsAt = kHead + 1 + kIdBytes + kKindBytes;   // the first cell this writer puts, without provenance
static_assert(kIdBytes <= kMaxIdBytes, "the wire id is a u8");
static_assert(sc::kCols * 2 <= 8 * kKindBytes);

// The limits a check is usually judged against: a cell whose (lo, hi) equal one of its check's entries
// carries the entry's index (1..3) instead of the two numbers. The writer picks an index only on an exact match, so a limit outside the
// table still rides whole. tools/pdspec_limits.tsv is this table for the host decoders (tests/test_spec_record.cpp writes and checks it).
// Append-only per check, like the ids: stored cards and shared links hold the index, so a released entry never changes. When a figure
// moves, keep its old entry as literal numbers and append the new one (the test fails on a changed line). kDefs cols is frozen alike:
// the matrix row widths follow it.
struct CommonLimit {
    sc::Check check;
    std::int16_t lo, hi;   // quantize_limit of the engine's figures: the cell's own units
};
// An entry from the engine's figures (us, ms, mV as the check's unit has them).
consteval CommonLimit lim(sc::Check c, std::int32_t lo, std::int32_t hi) {
    return {c, quantize_limit(sc::def(c).unit, lo), quantize_limit(sc::def(c).unit, hi)};
}
namespace t = pd::spec;
inline constexpr std::int32_t kUs = 1000;   // ms -> us
inline constexpr std::array kCommonLimits{
    lim(C::AcceptTime, 0, std::int32_t(t::kAcceptSpecLimitMs) * kUs),
    lim(C::PsRdyTime, 0, std::int32_t(t::kSrcTransReqSprMs) * kUs),
    lim(C::PsRdyTime, 0, std::int32_t(t::kSrcTransReqEprMs) * kUs),
    lim(C::SrcStart, std::int32_t(t::kSrcTransitionMinMs) * kUs, 0),
    lim(C::RiseTime, 0, std::int32_t(t::kInBandSprMs) * kUs),
    lim(C::RiseTime, 0, std::int32_t(t::kInBandEprMs) * kUs),
    lim(C::FallTime, 0, std::int32_t(t::kInBandSprMs) * kUs),
    lim(C::FallTime, 0, std::int32_t(t::kInBandEprMs) * kUs),
    lim(C::PpsMonotonic, -sc::kMonoAllowMv, 0),
    lim(C::AvsMonotonic, -sc::kMonoAllowMv, 0),
    lim(C::EAvsMonotonic, -sc::kMonoAllowMv, 0),
    lim(C::PpsSettle, 0, sc::step_limit_ms(false, false) * kUs),
    lim(C::PpsKeepAlive, std::int32_t(t::kPpsTimeoutMinMs), std::int32_t(t::kPpsTimeoutMaxMs)),
    lim(C::EprKeepAlive, std::int32_t(t::kSourceEprKeepAliveMinMs), std::int32_t(t::kSourceEprKeepAliveMaxMs)),
    lim(C::HrSafe0V, 0, std::int32_t(t::kPsHardResetMaxMs + t::kSafe0VMs)),
    lim(C::HrRecover, std::int32_t(t::kSrcRecoverMinMs), std::int32_t(t::kSrcRecoverMaxMs)),
    lim(C::HrRecover, std::int32_t(t::kSrcRecoverEprMinMs), std::int32_t(t::kSrcRecoverEprMaxMs)),
    lim(C::HrTurnOn, 0, std::int32_t(t::kSrcTurnOnMs)),
    lim(C::HrCaps, 0, std::int32_t(t::kFirstSourceCapMs)),
    lim(C::DetachSafe0V, 0, std::int32_t(t::kVbusOffMs + t::kSrcDisconnectMaxMs)),
    lim(C::Reattach, 0, std::int32_t(t::kCcDebounceMaxMs + t::kBulkDischargeMs + t::kVbusOnMs)),
    lim(C::Reattach, 0, std::int32_t(t::kCcDebounceMaxMs + t::kBulkDischargeHvMs + t::kVbusOnMs)),
    lim(C::ReattachCaps, 0, std::int32_t(t::kFirstSourceCapMs)),
    lim(C::PpsBand, 0, sc::step_limit_ms(false, false) * kUs),
    lim(C::PpsBand, 0, sc::step_limit_ms(false, true) * kUs),
    lim(C::PpsPsRdy, 0, (sc::step_limit_ms(false, false) + std::int32_t(t::kPsRdyWireOverheadMs)) * kUs),
    lim(C::PpsPsRdy, 0, (sc::step_limit_ms(false, true) + std::int32_t(t::kPsRdyWireOverheadMs)) * kUs),
    lim(C::PpsTransient, 0, std::int32_t(t::kPpsTransientMs) * kUs),
    lim(C::PpsStatusTime, 0, std::int32_t(t::kPpsStatusLimitMs) * kUs),
    lim(C::AvsBand, 0, sc::step_limit_ms(true, false) * kUs),
    lim(C::AvsBand, 0, sc::step_limit_ms(true, true) * kUs),
    lim(C::AvsPsRdy, 0, (sc::step_limit_ms(true, false) + std::int32_t(t::kPsRdyWireOverheadMs)) * kUs),
    lim(C::AvsPsRdy, 0, (sc::step_limit_ms(true, true) + std::int32_t(t::kPsRdyWireOverheadMs)) * kUs),
    lim(C::AvsTransient, 0, std::int32_t(t::kAvsTransientMs) * kUs),
    lim(C::EAvsBand, 0, sc::step_limit_ms(true, false, true) * kUs),
    lim(C::EAvsBand, 0, sc::step_limit_ms(true, true, true) * kUs),
    lim(C::EAvsPsRdy, 0, (sc::step_limit_ms(true, false, true) + std::int32_t(t::kPsRdyWireOverheadMs)) * kUs),
    lim(C::EAvsPsRdy, 0, (sc::step_limit_ms(true, true, true) + std::int32_t(t::kPsRdyWireOverheadMs)) * kUs),
    lim(C::EAvsTransient, 0, std::int32_t(t::kAvsTransientMs) * kUs),
    lim(C::PpsTrack, 0, pd::track_limit(20)),
    lim(C::PpsTrack, 0, pd::track_limit(100)),
    lim(C::AvsTrack, 0, pd::track_limit(100)),
    lim(C::EAvsTrack, 0, pd::track_limit(100)),
    lim(C::PpsStable, 0, sc::stable_limit_mv(false)),
    lim(C::AvsStable, 0, sc::stable_limit_mv(true)),
    lim(C::EAvsStable, 0, sc::stable_limit_mv(true)),
    lim(C::PpsGain, -sc::kGainLimitE4, sc::kGainLimitE4),
    lim(C::AvsGain, -sc::kGainLimitE4, sc::kGainLimitE4),
    lim(C::EAvsGain, -sc::kGainLimitE4, sc::kGainLimitE4),
    lim(C::PpsStep, sc::step_limits(false, 0, 20).lo, sc::step_limits(false, 0, 20).hi),
    lim(C::AvsStep, sc::step_limits(true, 0, 100).lo, sc::step_limits(true, 0, 100).hi),
    lim(C::EAvsStep, sc::step_limits(true, 0, 100).lo, sc::step_limits(true, 0, 100).hi),
    lim(C::PpsStep, sc::step_limits(false, 1, 100).lo, sc::step_limits(false, 1, 100).hi),
    lim(C::PpsStep, sc::step_limits(false, 2, 500).lo, sc::step_limits(false, 2, 500).hi),
    lim(C::AvsStep, sc::step_limits(true, 1, 500).lo, sc::step_limits(true, 1, 500).hi),
    lim(C::AvsStep, sc::step_limits(true, 2, 1000).lo, sc::step_limits(true, 2, 1000).hi),
    lim(C::EAvsStep, sc::step_limits(true, 1, 500).lo, sc::step_limits(true, 1, 500).hi),
    lim(C::EAvsStep, sc::step_limits(true, 2, 1000).lo, sc::step_limits(true, 2, 1000).hi),
    lim(C::PpsToggle, 0, 30),    // toggle_spread_mv(false); AVS / EAVS: the one toggle limit before the spread / offset split
    lim(C::AvsToggle, 0, 30),
    lim(C::EAvsToggle, 0, 30),
    lim(C::PpsBacklash, 0, sc::backlash_limit_mv(false)),
    lim(C::AvsBacklash, 0, sc::backlash_limit_mv(true)),
    lim(C::EAvsBacklash, 0, sc::backlash_limit_mv(true)),
    lim(C::PpsToggle, 0, sc::kToggleOffMv),   // the offset limit; AVS's spread limit is the same 60 mV
    lim(C::AvsToggle, 0, sc::kToggleOffMv),
    lim(C::EAvsToggle, 0, sc::kToggleOffMv),
    // A small PPS step's PS_RDY judged as the compliance test does (tSrcTransReq + the wire); the entry above (27 ms) stays for older records.
    lim(C::PpsPsRdy, 0, std::int32_t(t::kSrcTransReqSprMs + t::kPsRdyWireOverheadMs) * kUs),
    lim(C::PpsRdySpec, 0, std::int32_t(t::kPpsSmallStepMs + t::kPsRdyWireOverheadMs) * kUs),
};
// The k-th (1-based) entry of check c, nullptr when it has none.
constexpr const CommonLimit* common_limit(sc::Check c, unsigned k) {
    for (const CommonLimit& l : kCommonLimits)
        if (l.check == c && --k == 0) return &l;
    return nullptr;
}
constexpr bool common_limits_fit() {
    for (std::size_t i = 0; i < sc::kChecks; ++i)
        if (common_limit(sc::Check(i), 4)) return false;   // at most 3 per check: a 2-bit index
    return true;
}
static_assert(common_limits_fit(), "kCommonLimits holds at most three entries per check");

// The head's fields (spec_tool.hpp ToolMeta's, beside the end).
struct Head {
    End end = End::NotRun;
    std::uint8_t why = 0;
    bool unconfirmed = false;
    std::uint16_t families = sc::kFamAll;
    std::uint8_t cable_id = 0, cable_ma50 = 0, cable_mv1000 = 0, rev = 0, notes = 0;
    std::uint16_t seq = 0;
};

// The cell of check id and its true fail count (the engine's u16; a Cell saturates at 255). A pending cell is left out of the record.
using CellOf = Cell (*)(const void* ctx, std::size_t id);
using FailsOf = std::uint16_t (*)(const void* ctx, std::size_t id);
// Writes the record into out: the cells of ids 0..kChecks-1, the matrix when mx is given, the provenance when prov holds kProv bytes,
// the probe lists when pl is given and not empty. Returns the length, 0 when it does not fit out.
std::size_t write(const Head& h, CellOf cell, FailsOf fails, const void* ctx, const sc::Matrix* mx, std::span<const std::uint8_t> prov,
                  std::span<std::uint8_t> out, const sc::ProbeLists* pl = nullptr);

// What parse() learned of a whole record.
struct Index {
    Head head{};
    std::uint8_t flags = 0;
    const std::uint8_t* ids = nullptr;   // the presence bytes, in the record parsed (valid while it is)
    std::uint8_t nid = 0;                // their count
    constexpr bool has(std::size_t id) const { return id < 8u * nid && (ids[id / 8] >> (id % 8) & 1u); }   // the record holds id
    std::uint32_t kinds = 0;        // the column kinds
    std::size_t prov_at = 0;        // 0 = no provenance
    std::size_t cells_at = 0;
    std::size_t matrix_at = 0;      // 0 = no matrix
    std::size_t lists_at = 0;       // 0 = no probe lists (else their len byte)
};
// False = not a whole version 7 record (short, cut, a verdict or skip out of range, bytes left over).
bool parse(const std::uint8_t* w, std::size_t n, Index& ix);
// The cell of check id as the record holds it (pending when it has none; lo / hi from the common limit when indexed). fails: the true
// count. The record must have parsed.
Cell cell(const std::uint8_t* w, std::size_t n, std::size_t id, std::uint16_t* fails = nullptr);
// The matrix cell of (check id, column 0..10) (Mx::Na without a matrix, a row or that column). An inferred-limit check's cell reads
// Pass when measured (a fail stored by older firmware too): its verdict is Unverified.
sc::Mx matrix_at(const std::uint8_t* w, std::size_t n, std::size_t id, std::size_t col);
// Deep + Spec (ROADMAP "Deep Charger Test and PD Spec: one sweep, two readers"): what the Deep sweep would say about the APDO in column
// col, read from the matrix: its range, gain, step and tracking checks (x45 / x15 / x35 / x40 of the column's kind). Fail when one failed
// there, else Pass when one passed, else Skip when one was skipped; Na without a matrix or a programmable column (no data is never a pass).
sc::Mx sweep_at(const std::uint8_t* w, std::size_t n, std::size_t col);
// sweep_at over every column as bits per APDO position (column + 1): the marks a Deep + Spec card's range chips wear (result_layout::SpecSweep).
void sweep_bits(const std::uint8_t* w, std::size_t n, std::uint16_t& pass, std::uint16_t& fail);
// The record's sequence number, and setting it in place (the card store numbers the sections it keeps).
constexpr std::uint16_t get_seq(const std::uint8_t* w) { return static_cast<std::uint16_t>(w[11] | (w[12] << 8)); }
constexpr void put_seq(std::uint8_t* w, std::uint16_t seq) { w[11] = static_cast<std::uint8_t>(seq & 0xFF); w[12] = static_cast<std::uint8_t>(seq >> 8); }
constexpr bool is_v7(const std::uint8_t* w, std::size_t n) { return n >= kHead + 1 + kKindBytes && w[0] == kVer; }

}  // namespace k2::specsec::rec
