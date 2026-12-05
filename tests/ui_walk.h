// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The page set the switch walks visit (test_ui_overdraw prices every switch, test_ui_capture proves each one pixel-exact):
// the seven rotation pages, then the submenus that open without a record or parameters. `index` is what
// Ui::goto_page takes. `opaque` mirrors Ui::page_opaque / menu_opaque: a switch into it paints once, with no erase pass.
#pragma once
#include <cstdint>

#include "k2/ui/ui.hpp"
#include "ui_nav.h"

namespace k2 {

struct WalkDest {
    const char *name;
    uint8_t index;
    bool opaque;
};

constexpr WalkDest kWalkDests[] = {
    {"Home", 0, true}, {"Detail", 1, true}, {"Charger", 2, true}, {"Lines", 3, false}, {"Settings", static_cast<uint8_t>(Page::Settings), true},
    {"Graphs", static_cast<uint8_t>(Page::Graphs), true},
    {"Ripple", static_cast<uint8_t>(Page::Ripple), false},
    {"Connection", kPdPage, false}, {"Diag", kDiagPage, true},
    {"Trigger", kMenuPageBase + static_cast<uint8_t>(Menu::Trigger), false},
    {"PdTrigger", kMenuPageBase + static_cast<uint8_t>(Menu::PdTrigger), false},
    {"BlackBox", kMenuPageBase + static_cast<uint8_t>(Menu::BlackBox), false},
    {"Spoof", kMenuPageBase + static_cast<uint8_t>(Menu::Spoof), false},
    {"UsbLink", kMenuPageBase + static_cast<uint8_t>(Menu::UsbLink), false},
    {"CtSettings", kMenuPageBase + static_cast<uint8_t>(Menu::CtSettings), false},
    {"Cards", kMenuPageBase + static_cast<uint8_t>(Menu::Cards), false},
    {"Battery", kMenuPageBase + static_cast<uint8_t>(Menu::Battery), false},     // the ring's Battery and Log places
    {"Diagnosis", kMenuPageBase + static_cast<uint8_t>(Menu::Diagnosis), false},
    {"Tools", kMenuPageBase + static_cast<uint8_t>(Menu::Tools), false},
};
constexpr unsigned kWalkN = sizeof kWalkDests / sizeof kWalkDests[0];

// A destination reached from a menu goes through its base page first (Ui::goto_page pops, then pushes): two switches, so the
// one-paint bound applies to page destinations from anywhere and to menu destinations from a rotation page only.
constexpr bool walk_one_switch(unsigned from, unsigned to) {
    return kWalkDests[to].index < kMenuPageBase || kWalkDests[from].index < kMenuPageBase;
}

}  // namespace k2
