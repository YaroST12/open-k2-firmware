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

// Results row v (kViewOrder; cell is the one of kToolOrder[view_tool(v)]): its label within the group and one cell with the worst value
// (an inferred limit is a note, not a pass or a fail; a skip a struck "skip", its reason in the OK toast). The group's first row opens
// with its heading (a pinned grid shows the top row's). text holds the value's characters until the grid has drawn the row.
// fails: the cell's true fail count when the caller has it (the card's section, the live engine); the Cell's own saturates at 255.
[[gnu::noinline]] inline void tool_row(int v, const specsec::Cell &cell, bool focus, StrBufBase &text, kit::ResultRowSpec &out, unsigned fails = kCellFails) {
    const auto gv = static_cast<std::size_t>(v);
    out.n = 1;
    out.focus = focus;
    out.section = view_first(gv);
    out.heading = kViewGroups[view_group(gv)];
    const sc::Check c = view_check(gv);
    out.label = kCheckGrid[static_cast<std::size_t>(c)];
    std::string_view shown;
    kit::Verdict k = cell_view(static_cast<int>(c), cell, text, shown, fails);
    if (cell.verdict() == sc::Verdict::Unverified) k = kit::Verdict::Noted;
    if (k == kit::Verdict::Skip) shown = "skip";
    out.cells[0] = {k, shown, {}};
}

}  // namespace k2::spectext
