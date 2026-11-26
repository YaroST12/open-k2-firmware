// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Shared ResultGrid row builder for step-backed CompactGrid views (ChargerTestPage and CardsPage).
#pragma once
#include <span>

#include "k2/chargertest/result_layout.hpp"
#include "k2/chargertest/spec_section.hpp"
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
    const specsec::Apdos *spec_apdo = nullptr;
    bool spec_b = false;
    bool header = false;
    bool show_focus = true;
    int running_token = -1;
    int selection = 0;
};

void build_grid_row(const GridRowArgs &args, int index, GridRowBuf &buf, kit::ResultRowSpec &out);

}  // namespace k2
