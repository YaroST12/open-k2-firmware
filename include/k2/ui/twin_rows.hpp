// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The device twin's texts for its pages, pure (host-tested in tests/test_twin_rows.cpp): one PDO in the twin's words, the
// range cell of the detail's facts rows, and the read-only Details page as key / value rows (docs/ui/UI_SYSTEM.md 9.2, 9.10).
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "k2/ui/kit.hpp"
#include "k2/pd/pd.hpp"
#include "k2/twin/twin.hpp"
#include "k2/ui/ui_calc.hpp"

namespace k2::twin_rows {

// The numbers of one PDO, volts first: "5V 3A", "5-20V 3.2A" (variable), "5-20V 60W" (battery), "3.3-11V 5A" (PPS),
// "15-28V 140W" (AVS). Up to 16 characters ("4.75-21.5V 3.25A"): the Details page wraps a long one.
void put_pdo(StrBufBase &b, const pd::Pdo &p);
// The type word of a PDO: "Fixed", "Var", "Battery", "PPS", "AVS".
const char *tag(pd::PdoType t);
// A range PDO as one facts cell: "var 5-20V 3.2A", "bat 5-20V 60W", "PPS 3.3-11V 5A". The rating goes when the cell would
// pass `max_cells` characters, so the range itself always shows.
void put_range(StrBufBase &b, const pd::Pdo &p, std::size_t max_cells);

// The sink PDOs on the Details page as the charger results' ResultGrid (docs/ui/UI_SYSTEM.md 9.10): "PD" fixed levels five to a
// line ("5V" over a "3A" bracket per run of equal current), then a line per range kind ("PPS", "AVS", "Var", "Bat") with two
// ranges to a line, a section rule above each kind. Every cell is Noted: a capability the device listed, not a verdict.
struct GridText {
    std::array<StrBuf<12>, kit::kResultMaxCells> v, a;   // the cells' views point here
};
// Fills grid line `index` (when it exists; `out` views live in `txt`) and returns the number of lines (0: no sink PDOs).
int grid_row(const twin::Twin &t, int index, kit::ResultRowSpec &out, GridText &txt);

// One row of the Details page: `key` dim on the left (empty: a continuation or the name row), `val` right-aligned.
inline constexpr std::uint8_t kFRule = 1;    // a 2 px section rule above the row
inline constexpr std::uint8_t kFDim = 2;     // the value is a placeholder word ("not asked"): dim
inline constexpr std::uint8_t kFUnits = 4;   // the value carries quantities: its units wear the unit colours
inline constexpr std::uint8_t kFText = 8;    // the value is the row's own text (the name, a vendor): external data, left
struct Row {
    const char *key = "";
    StrBuf<twin::kNameMax + 2> val;
    std::uint8_t flags = 0;
};
inline constexpr std::size_t kValMax = 14;   // characters of a value beside a key (kit RowList tail: 112 px of font 16)
// A Sink_Capabilities_Extended block's PDPs as the Sink tab's PDP row reads them: "SPR 100W", "SPR 27/37W PPS AVS" (operational /
// max), "SPR 100W EPR 140W", "SPR 65W min 5"; "Present" when no PDP is set. Nothing for a block under 21 bytes.
void put_skedb_pdp(StrBufBase &b, const std::uint8_t *s, std::size_t n);
// Fills row `index` of the twin's Details page (when it exists) and returns the number of rows.
int row(const twin::Twin &t, int index, Row &out);
// The length of the next line of `text` at most `max` characters long: up to the last space that fits, or `max` when no
// space does. A long USB line becomes several rows this way, never a cut one.
std::size_t wrap(std::string_view text, std::size_t max);

}  // namespace k2::twin_rows
