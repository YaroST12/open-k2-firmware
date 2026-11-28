// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// One check of a PD Spec tool result as a ResultGrid row: the tool's Results page and the charger card's PD SPEC section draw the same row.
#pragma once

#include <cstddef>
#include <string_view>

#include "k2/chargertest/spec_tool.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/spec_text.hpp"

namespace k2::spectext {

// Row i of kToolOrder: its label and one cell with the worst value (an inferred limit is a note, not a pass or a fail). A rule above the
// first check of every group but the first. \`text\` holds the value's characters until the grid has drawn the row.
// `fails`: the cell's true fail count when the caller has it (the card's section, the live engine); the Cell's own saturates at 255.
[[gnu::noinline]] inline void tool_row(int i, const specsec::Cell &cell, bool focus, StrBufBase &text, kit::ResultRowSpec &out, unsigned fails = kCellFails) {
    const auto gi = static_cast<std::size_t>(i);
    out.n = 1;
    out.focus = focus;
    out.section = i != 0 && specsec::tool_group_first(specsec::tool_group(gi)) == gi;
    const sc::Check c = specsec::kToolOrder[gi];
    out.label = label(c);
    std::string_view shown;
    kit::Verdict v = cell_view(static_cast<int>(c), cell, text, shown, fails);
    if (cell.verdict() == sc::Verdict::Unverified) v = kit::Verdict::Noted;
    out.cells[0] = {v, shown, {}};
}

}  // namespace k2::spectext
