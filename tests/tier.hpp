// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// A test runs its wide sweep. K2_TEST_QUICK=1, which only make gate-quick sets, narrows it to the cases that can fail
// differently, and test_report() then says "(narrow)".
#pragma once
#include <cstdlib>
#include "test_util.h"

static inline bool wide_run() {
    static const bool narrow = std::getenv("K2_TEST_QUICK") != nullptr;
    g_narrowed |= narrow;
    return !narrow;
}

// The rotations a page render walks: all four, or upright (0) and scaled (1). 2 and 3 are the same two layouts turned by 180
// degrees; the tests of the rotation itself (test_ui_rotation, test_ui_glyph_rotation, test_ui_layout, test_ui_widgets) and the
// page walks (test_ui_no_truncation, test_ui_capture) always take all four.
static inline int rotations() { return wide_run() ? 4 : 2; }
