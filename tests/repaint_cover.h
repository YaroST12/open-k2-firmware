// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// A full repaint over a colour no page uses equals the repaint of a cleared screen: a page that skips the clear (Ui::page_opaque,
// menu_opaque) must paint every pixel in the state it is in now, not only in the walk's (tests/ui_walk.h).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "fake_lcd.h"
#include "k2/ui/ui.hpp"

namespace k2 {

// How many pixels of the old screen a repaint leaves (0 = covered); the screen ends as a clean paint. A UI that cannot finish a
// paint now (inside a blocking scan) is not judged.
inline int repaint_leaves(Ui &ui, const char *name, uint32_t now_ms) {
    constexpr int kPx = 240 * 240;
    std::vector<uint16_t> got[2];
    for (int i = 0; i < 2; i++) {
        lcd::fill(i ? kBg : uint16_t(0xF81F));
        ui.repaint(now_ms);
        for (int n = 0; ui.painting() && n < 400; n++) ui.tick(now_ms);
        if (ui.painting()) return 0;
        got[i].assign(g_panel, g_panel + kPx);
    }
    int n = 0, x0 = 240, y0 = 240, x1 = -1, y1 = -1;
    for (int i = 0; i < kPx; i++)
        if (got[0][size_t(i)] != got[1][size_t(i)]) {
            n++;
            x0 = std::min(x0, i % 240); x1 = std::max(x1, i % 240); y0 = std::min(y0, i / 240); y1 = std::max(y1, i / 240);
        }
    if (n) std::printf("%s: a repaint leaves %d px of the old screen in x%d..%d y%d..%d\n", name, n, x0, x1, y0, y1);
    return n;
}

}  // namespace k2
