// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The wire side of pd::CapsAsk for a START's wait (PD Spec, charger test): once the source has read the cable identity this START
// armed, one Get_Source_Cap through the sink's gate, so the run plans on a cable-gated list (pd/caps_ask.hpp), not on the attach's first.
#pragma once
#include <cstdint>

#include "k2/pd/caps_ask.hpp"

namespace k2::fresh_caps {

// One tick of the wait after its VBUS and caps are up. armed: this START armed a cable identity. True = still asking (the wait holds);
// false = over (a.end() says how; Skipped when the identity was not armed or never read). Reset `a` to {} at each START.
bool step(pd::CapsAsk& a, bool armed, std::uint32_t now);
// The identity this START armed was read by the source (SOP' Discover Identity answered since it was armed).
bool cable_read(bool armed);

}  // namespace k2::fresh_caps
