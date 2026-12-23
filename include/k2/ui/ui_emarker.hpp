// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// E-marker result texts, pure logic, built from a pd::Emarker alone.
#pragma once
#include <cstdint>
#include "k2/pd/pd.hpp"
#include "k2/ui/ui_calc.hpp"

namespace k2 {

// "5A", "50V", "240W": the three headline numbers of the verdict card.
void emarker_amps_text(const pd::Emarker &e, StrBuf<8> &out);
void emarker_volts_text(const pd::Emarker &e, StrBuf<8> &out);
void emarker_watts_text(const pd::Emarker &e, StrBuf<8> &out);

// Short speed tag for the pill: "USB2.0", "USB3.2 G1", "USB3.2 G2", "USB4 G3", "USB4 G4", "TBT".
void emarker_speed_pill(const pd::Emarker &e, StrBuf<12> &out);

}  // namespace k2
