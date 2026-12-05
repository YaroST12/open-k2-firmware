// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host-test helper: walk the merged Trigger list (PD offers, then Scan and the FC modes) to one FC entry with real key
// presses, whatever the rotation's button mapping (1 = QC2, the row the old FC Trigger opened on).
#pragma once
#include "k2/ui/ui.hpp"

namespace k2 {
inline int trigger_rank(trig::Pick p) { return p.kind == trig::Pick::Fc ? p.index : -64 + p.index; }
inline void to_fc(Ui &ui, int entry, uint32_t t) {
    Button dir = Button::Plus;
    for (int i = 0; i < 64 && ui.trigger_page(); i++) {
        const trig::Pick p = ui.trigger_page()->pick();
        if (p.kind == trig::Pick::Fc && p.index == entry) return;
        const int d = trigger_rank(p) - entry;
        ui.on_button(dir, ButtonEvent::Short, t);
        const int d2 = trigger_rank(ui.trigger_page()->pick()) - entry;
        if ((d2 < 0 ? -d2 : d2) >= (d < 0 ? -d : d)) dir = dir == Button::Plus ? Button::Minus : Button::Plus;
    }
}
}  // namespace k2
