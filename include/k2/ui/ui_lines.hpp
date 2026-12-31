// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Lines page, pure logic: the Rp advertisement read off CC and the verdict words for each D+/D- classifier result. No
// drawing here.
#pragma once
#include <cstdint>
#include "k2/core/current_warn.hpp"
#include "k2/fastcharge/fastcharge_classify.hpp"
#include "k2/pd/cable_kelvin.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/ui_widgets.hpp"

namespace k2 {

// "3.0A on CC1" (the page draws the "Rp" label once, at the left): the source's current advertisement as a CC pin voltage window (USB-C vRd).
// Names the active CC wire (fusb302::active_cc(), 0 = none) and its own level, even when it is the lower-voltage one; without an active line, falls back to the higher-voltage wire.
void rp_text(StrBuf<24> &out, bool have_reading, std::uint8_t active_cc, int32_t cc1_mv, int32_t cc2_mv);

// "32C" (whole degrees, round half away from zero) or "n/a" without a die reading; the page draws the "MCU" label.
void mcu_text(StrBuf<24> &out, bool valid, int32_t deci_c);
void mcu_hot_text(StrBufBase &out, int degrees);   // the "K2 is hot" warning's words (k2/core/mcu_heat.hpp)
void warning_text(StrBufBase &out, curwarn::Warning w);   // those, or "Over 10A: 10.5A"

enum class Tone : uint8_t { Ok, Info, Caution, Dim };

struct LinesVerdict {
    StrBuf<12> main;     // solid pill: the decoded result ("DCP short")
    StrBuf<12> extra;    // tint pill: the detail ("Apple 2.4A"); empty when there is none
    Tone tone = Tone::Dim;
};
// pd_decoded: a PD message was actually decoded on CC (a contract or source caps), not just inferred
// from the line levels. The green PD chip appears only then; PD-family verdicts without it fall back
// to a neutral "PD?" caution.
LinesVerdict lines_verdict(fastcharge::Protocol p, bool pd_decoded);

// The D+/D- row: what the data lines carry, from fastcharge::lines() (the pair alone, never a PD summary). A PD-family
// result there is a band's fallback, no handshake on the pair: "none". `dim` when the row holds no fact.
struct DpDmWord {
    const char *text;
    bool dim;
};
DpDmWord dpdm_word(fastcharge::Protocol lines);

// The Result row while the CT003 load is on: "58mOhm V40 G18" (total, VBUS leg, GND leg); from 1 ohm up the total alone.
void cable_r_text(StrBuf<24> &out, const kelvin::Result &r);

}  // namespace k2
