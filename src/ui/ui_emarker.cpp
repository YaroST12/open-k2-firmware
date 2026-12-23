// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_emarker.hpp"
#include <cstring>

namespace k2 {

void emarker_amps_text(const pd::Emarker &e, StrBuf<8> &out) { out.fmt<"%uA">(e.max_current_a); }
void emarker_volts_text(const pd::Emarker &e, StrBuf<8> &out) { out.fmt<"%uV">(e.max_voltage_v); }
void emarker_watts_text(const pd::Emarker &e, StrBuf<8> &out) { out.fmt<"%uW">(e.max_power_w); }

void emarker_speed_pill(const pd::Emarker &e, StrBuf<12> &out) {
    const char *s = e.speed_str ? e.speed_str : "USB 2.0";   // k2-plain: strncmp below
    if (!std::strncmp(s, "Thunderbolt", 11)) out.fmt<"TBT">();
    else if (!std::strncmp(s, "USB 3.2 Gen1", 12)) out.fmt<"USB3.2 G1">();
    else if (!std::strncmp(s, "USB 3.2 Gen2", 12)) out.fmt<"USB3.2 G2">();
    else if (!std::strncmp(s, "USB4 Gen3", 9)) out.fmt<"USB4 G3">();
    else if (!std::strncmp(s, "USB4 Gen4", 9)) out.fmt<"USB4 G4">();
    else out.fmt<"USB2.0">();
}

}  // namespace k2
