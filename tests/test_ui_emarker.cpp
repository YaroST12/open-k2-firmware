// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// E-marker card texts, built from a hand-made cable.
#include <string>
#include "test_util.h"
#include "k2/ui/ui_emarker.hpp"

using namespace k2;

static pd::Emarker epr_cable() {
    pd::Emarker e;
    e.valid = true; e.max_current_a = 5; e.max_voltage_v = 50; e.max_power_w = 240;
    e.speed_str = "USB 3.2 Gen2 (10G)";
    e.vendor_str = "Apple"; e.vid = 0x05AC; e.pid = 0x1234; e.hw_rev = 1; e.fw_rev = 2;
    e.latency_code = 1; e.latency_str = "<10 ns (~1 m)";
    e.termination = 0; e.sop = 1; e.spec_rev = 2;
    return e;
}

static void test_card_texts() {
    const pd::Emarker e = epr_cable();
    StrBuf<8> a, v, w;
    emarker_amps_text(e, a); emarker_volts_text(e, v); emarker_watts_text(e, w);
    CHECK_STR(std::string(a.view()).c_str(), "5A");
    CHECK_STR(std::string(v.view()).c_str(), "50V");
    CHECK_STR(std::string(w.view()).c_str(), "240W");
    const char *names[][2] = {{"USB 3.2 Gen1 (5G)", "USB3.2 G1"}, {"USB 3.2 Gen2 (10G)", "USB3.2 G2"},
                              {"USB4 Gen3 (40G)", "USB4 G3"}, {"USB4 Gen4 (80G)", "USB4 G4"},
                              {"Thunderbolt (40G)", "TBT"}, {"USB 2.0 (480M)", "USB2.0"}};
    for (auto &n : names) {
        pd::Emarker x = e;
        x.speed_str = n[0];
        StrBuf<12> p;
        emarker_speed_pill(x, p);
        CHECK_STR(std::string(p.view()).c_str(), n[1]);
    }
    pd::Emarker nul = e;
    nul.speed_str = nullptr;
    StrBuf<12> p;
    emarker_speed_pill(nul, p);
    CHECK_STR(std::string(p.view()).c_str(), "USB2.0");
}

int main() {
    test_card_texts();
    return test_report("test_ui_emarker");
}
