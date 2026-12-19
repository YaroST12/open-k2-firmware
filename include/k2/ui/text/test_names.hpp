// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The two charger tests' names (user 2026-12-19, final 2026-12-20): one constant each, so a rename is one edit. The web's copy is K2Kit.TEST_NAMES
// (tools/web/k2kit.js); code, wire and command names (charger test, pd-spec, ct_start.py, pd_spec.py) keep theirs.
#pragma once
#include "k2/ui/trunc.hpp"

namespace k2::text {

inline constexpr const char *kTestChg = K2_P("Scan protocols");      // the charger test (PD and fast-charge protocols)
inline constexpr const char *kTestSpec = K2_P("Validate PD Spec");   // the PD Spec tool

}  // namespace k2::text
