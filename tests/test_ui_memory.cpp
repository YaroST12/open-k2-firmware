// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The K2 page's Memory rows through the real Ui: the FS free row keeps the normal ink at and above 20 % of the volume
// free, goes caution (amber ink) under 20 % and error (red ink) under 10 %; the stack rows are plain
// numbers however low (user decision 2026-11-14); an unmeasured snapshot colours nothing, the tone shows in all four
// rotations, and a steady snapshot costs no pixels. With K2_DUMP set the cases are also
// written as k2_mock_memory_<case>_r<rotation>.panel (tools/panel2png.py), the host render of the page.
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "fake_lcd.h"
#include "k2/core/memstat.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_style.hpp"
#include "test_tier.hpp"
#include "test_util.h"
#include "ui_stubs.h"

#define CHECK(cond) CHECK_EQ((cond) ? 1 : 0, 1)

using namespace k2;

static int count_px(std::uint16_t c, int x0 = 0, int y0 = 0, int x1 = LCD_WIDTH, int y1 = LCD_HEIGHT) {
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) n += g_panel[y * LCD_WIDTH + x] == c;
    return n;
}

static memstat::Snapshot snap(std::uint32_t fs_free, std::uint32_t psp_low = 7400, bool ok = true) {
    memstat::Snapshot m;
    m.ram_total = 98304; m.ram_static = 64000; m.psp_size = 10944; m.msp_size = 1344;
    m.psp_now = psp_low + 1600 > m.psp_size ? m.psp_size : psp_low + 1600;
    m.psp_low = psp_low; m.msp_low = 800;
    m.fs_blocks = 146; m.fs_block_bytes = 2048; m.fs_used = 146 - fs_free; m.fs_valid = ok;
    m.image_bytes = 700000; m.flash_bytes = 944128; m.ok = ok;
    return m;
}

static void dump(const char *what, int rot) {
    if (const char *dir = std::getenv("K2_DUMP")) {
        char path[4096];
        std::snprintf(path, sizeof path, "%s/k2_mock_memory_%s_r%d.panel", dir, what, rot);
        if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
    }
}

// A row that opens or closes its note moves the list window on the next update: settle over a few updates.
static void settle(Ui &ui, std::uint32_t &t) {
    for (int k = 0; k < 3; k++) {
        ui.tick(t += 300);
        for (int i = 0; i < 400 && ui.painting(); i++) ui.tick(t += 20);
    }
}

// One rotation: every case settles to the tone it should have, the other tones are absent.
static void test_rotation(int rot) {
    g_stub = {};
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 5000;
    Ui ui;
    ui.init(0);
    ui.set_rotation(2, 6000);
    ui.set_rotation(static_cast<std::uint8_t>(rot), 6000);
    std::uint32_t t = 7000;
    // Memory's id opens the K2 page on the Memory section; the cursor goes on to the FS free row (its note says what to do)
    ui.goto_page(static_cast<std::uint8_t>(Page::Lines), t);
    CHECK(ui.push_menu(Menu::Memory, t));
    CHECK_EQ(int(ui.page()), int(Page::Settings));
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kMemoryRow);
    for (int i = 0; i < 5; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t += 50);
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kMemoryRow + 5);
    // 146 blocks: 30 free is 20.5 % (fine), 29 is 19.9 % (caution), 15 is 10.3 % (caution), 14 is 9.6 % (error).
    const struct { const char *what; std::uint32_t free; std::uint32_t low; bool ok; int tone; } cases[] = {
        {"ok", 106, 7400, true, 0},    {"edge30", 30, 7400, true, 0}, {"caution", 29, 7400, true, 1}, {"edge15", 15, 7400, true, 1},
        {"error", 14, 7400, true, 2},  {"worst", 0, 7400, true, 2},   {"stack5312", 106, 5312, true, 0},
        {"unmeasured", 106, 0, false, 0},
    };
    for (const auto &c : cases) {
        stub_memstat_set(snap(c.free, c.low, c.ok));
        settle(ui, t);
        // No toast any more: the FS free tail takes the tone's ink, the stack rows never do.
        const int amber = count_px(kCaution), red = count_px(kError);
        CHECK_EQ(amber > 20, c.tone == 1);
        CHECK_EQ(red > 20, c.tone == 2);
        if (c.tone == 0) CHECK_EQ(amber + red, 0);   // a normal value is never amber or red
        if (c.tone != 0 || c.what[0] == 'o') dump(c.what, rot);
        // a steady snapshot repaints nothing
        const unsigned before = g_lcd_pixels;
        for (int i = 0; i < 20; i++) ui.tick(t += 100);
        CHECK_EQ(g_lcd_pixels, before);
        if (g_lcd_pixels != before) std::printf("  steady repaint: case %s rot %d t %u\n", c.what, rot, unsigned(t));
    }
    stub_memstat_set(memstat::Snapshot{});
    ui.on_button(Button::Back, ButtonEvent::Short, t);
    settle(ui, t);
    CHECK_EQ(int(ui.page()), int(Page::Settings));   // the K2 page's top level: BACK leaves to its ring view
    CHECK_EQ(ui.ring_view(), true);
}

int main() {
    for (int rot = 0; rot < rotations(); rot++) test_rotation(rot);
    return test_report("test_ui_memory");
}
