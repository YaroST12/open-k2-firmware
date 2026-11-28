// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// No "--" placeholder in a value field: with no VBUS and no meter, every page and submenu in all four rotations is drawn and
// every string that reaches the screen is checked. An absent value is a short dim word (n/a, none, open, off), never dashes
// (k2-micro-gui section 5). A "-- Title --" heading is decoration, not a value.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "test_util.h"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "ui_nav.h"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui.hpp"

using namespace k2;

namespace {

uint32_t g_t = 10000;
char g_where[64] = "";
int g_bad = 0;

// K2_DUMP=dir: the pages the QA report named as k2_nd_<name>_r<rot>.panel (tools/panel2png.py).
void dump(const char *name, int rot) {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    char path[256];
    std::snprintf(path, sizeof path, "%s/k2_nd_%s_r%d.panel", dir, name, rot);
    if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, sizeof g_panel[0], LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
}

bool is_heading(std::string_view s) { return s.size() > 6 && s.substr(0, 3) == "-- " && s.substr(s.size() - 3) == " --"; }

void on_text(const Font *, std::string_view s, int, int, int, int, int, int, int, bool, unsigned) {
    if (s.find("--") == std::string_view::npos || is_heading(s)) return;
    std::printf("DASHES \"%.*s\" on %s\n", static_cast<int>(s.size()), s.data(), g_where);
    ++g_bad;
}

void draw(Ui &ui) {
    for (int i = 0; i < 6; ++i) { g_t += 150; ui.tick(g_t); }
    for (int i = 0, last = -1; i < 60 && static_cast<int>(g_lcd_windows) != last; ++i) { last = static_cast<int>(g_lcd_windows); ui.tick(g_t); }
}

}  // namespace

int main() {
    g_stub = {};   // no power monitor, no PDOs, no cable, no ADC reading
    static Ui ui;
    ui.init(g_t);
    trunc::set_text_hook(on_text);
    for (int rot = 0; rot < 4; ++rot) {
        ui.set_rotation(static_cast<uint8_t>(rot), g_t);
        g_t += 200;
        for (uint8_t p = 0; p < static_cast<uint8_t>(Page::Count); ++p) {
            std::snprintf(g_where, sizeof g_where, "page %u rot %d", unsigned(p), rot);
            if (ui.goto_page(p, g_t)) {
                draw(ui);
                if (p == 1) dump("detail", rot);
                if (p == static_cast<uint8_t>(Page::Graphs)) dump("graphs", rot);
                if (p == static_cast<uint8_t>(Page::Ripple)) dump("ripple", rot);
            }
        }
        for (uint8_t m = 0; m < static_cast<uint8_t>(Menu::Count); ++m) {
            std::snprintf(g_where, sizeof g_where, "menu %u rot %d", unsigned(m), rot);
            ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
            if (ui.push_menu(static_cast<Menu>(m), g_t)) {
                draw(ui);
                if (static_cast<Menu>(m) == Menu::CableR) dump("cabler", rot);
            }
        }
    }
    trunc::set_text_hook(nullptr);
    CHECK_EQ(g_bad, 0);
    return test_report("test_ui_no_dashes");
}
