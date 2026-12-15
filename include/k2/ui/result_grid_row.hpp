// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Shared ResultGrid row builder for step-backed CompactGrid views (ChargerTestPage and CardsPage).
#pragma once
#include <span>

#include "k2/chargertest/result_layout.hpp"
#include "k2/chargertest/sweep.hpp"
#include "k2/ui/kit.hpp"

namespace k2 {

struct GridRowBuf {
    char txt[kit::kResultMaxCells][2][14] = {};
    char lbl[10] = {};
};

struct GridRowArgs {
    const result_layout::CompactGrid &layout;
    std::span<const result_layout::CompactLine> lines;
    std::span<const charger_test::Step> steps;
    ctsweep::View sweep_view{};
    bool header = false;
    bool show_focus = true;
    int running_token = -1;
    int selection = 0;
    // A line of one kind's range chips ("PPS 3.3-11V"): the kind is the line's label (the strip paints the kit badge), the cells read
    // the volts. True keeps the kind in the cell (ResultCell::kind, the badge on four leading blanks): the Running column has no strip.
    bool kind_in_cell = false;
    result_layout::SpecSweep spec{};   // a Deep + Spec card: the range chips' sweep marks from its PD Spec section (none elsewhere)
};

void build_grid_row(const GridRowArgs &args, int index, GridRowBuf &buf, kit::ResultRowSpec &out);

}  // namespace k2
