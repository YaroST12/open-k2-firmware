// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// K2_TEST_FULL=1 (make gate): a test runs its wide sweep. Without it (make gate-quick, make test, the sanitizers) it runs the
// cases that can fail differently.
#pragma once
#include <cstdlib>

inline bool full_gate() { static const bool on = std::getenv("K2_TEST_FULL") != nullptr; return on; }

// The rotations a page render walks: all four, or upright (0) and scaled (1). 2 and 3 are the same two layouts turned by 180
// degrees; the tests of the rotation itself (test_ui_rotation, test_ui_glyph_rotation, test_ui_layout, test_ui_widgets) and the
// page walks (test_ui_no_truncation, test_ui_capture) always take all four.
inline int rotations() { return full_gate() ? 4 : 2; }
