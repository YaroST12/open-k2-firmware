// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Opt-in overlap guard for the UI host tests (include/k2/ui/trunc.hpp "Overlap guard"). A test calls overlap_enable() once;
// from then on every trunc::context() change (and test_report) checks the frame that just ended.
#pragma once
#include "k2/ui/trunc.hpp"
#include <cstdint>
#include <vector>
void overlap_enable();
// Forget every recorded draw and who owns each panel pixel: a test that blanks g_panel itself starts a fresh frame with it.
void overlap_reset();
// A test's look at the panel (draw the expected text, compare, put the panel back): its draws record nothing and the panel and
// its pixel owners are restored, so the guard never takes the probe's ink for the page's, nor the page's ink for dead.
class OverlapProbe {
public:
    OverlapProbe();
    ~OverlapProbe();
    OverlapProbe(const OverlapProbe &) = delete;
    OverlapProbe &operator=(const OverlapProbe &) = delete;

private:
    k2::trunc::Pause pause_;
    std::vector<std::uint16_t> panel_;
    std::vector<std::uint32_t> owner_;
};
