// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Results grid's tone -> verdict cell map, shared by the charger test's grid and the report card's grid.
#pragma once
#include "k2/chargertest/result_layout.hpp"
#include "k2/ui/kit.hpp"

namespace k2 {

inline kit::Verdict tone_verdict(result_layout::Tone t) {
    using T = result_layout::Tone;
    switch (t) {
    case T::Pass: return kit::Verdict::Pass;
    case T::Fail: return kit::Verdict::Fail;
    case T::Partial: return kit::Verdict::Partial;
    case T::Pending: return kit::Verdict::Pending;
    case T::Skip: return kit::Verdict::Skip;
    case T::Noted: return kit::Verdict::Noted;   // a Light run's listing: advertised / not asked
    default: return kit::Verdict::None;
    }
}

}  // namespace k2
