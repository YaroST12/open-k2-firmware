// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger test's setup, run and results walked through the real page code, upright and scaled. K2_DUMP=dir writes every page as
// k2_wizard_<name>_r<rotation>.panel (tools/panel2png.py turns them into PNGs).
#include "test_util.h"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/pd/emk_spoof.hpp"
#include <cstdio>
#include <cstdlib>

using namespace k2;
namespace ct = charger_test;
static uint32_t g_t = 1200;
static uint8_t g_rot = 0;
static void press(Ui& ui, Button b) { ui.on_button(b, ButtonEvent::Short, g_t); }
static void move(Ui& ui, unsigned n) { for (unsigned i = 0; i < n; ++i) press(ui, Button::Plus); }
static void top(Ui& ui) { for (unsigned i = 0; i < 40; ++i) press(ui, Button::Minus); }
static void settle(Ui& ui) {   // a whole frame: the paint goes out in slices
    for (int i = 0; i < 3 || (i < 80 && ui.painting()); ++i) ui.tick(g_t += 50);
}
static void dump(const char* name) {
    const char* dir = std::getenv("K2_DUMP");
    if (!dir) return;
    char p[4096];
    std::snprintf(p, sizeof p, "%s/k2_wizard_%s_r%u.panel", dir, name, unsigned(g_rot));
    if (FILE* f = std::fopen(p, "wb")) { std::fwrite(g_panel, 2, 240 * 240, f); std::fclose(f); }
}
static void fixture() {
    g_stub = {}; pd::set_fake(0);
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 1; g_stub.caps.active_cc = 1; g_stub.caps.spec_rev = 2;
    g_stub.caps.pdos[0] = pd::decode_pdo((100u << 10) | 300);
    g_stub.caps.raw_header = 0x1181;
    const uint32_t v[5] = {0xFF00A041, 0x1800203C, 123, 1u << 16, 0x00182052};
    emlib::Entry e; e.seq = 1; e.version = 1; e.rec = emrec::make(v, 2);
    std::snprintf(e.name.data(), e.name.size(), "Host identity 1");
    g_stub.lib = {e};
}
static void test_pages() {
    fixture(); stub_cards_reset(); Ui ui; ui.init(g_t); ui.set_rotation(g_rot, g_t); ui.tick(g_t += 100);
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), g_t += 100);
    settle(ui); CHECK_EQ(ui.charger_test_stage(), 4); dump("0_open");   // Review, START focused
    const auto open_row = [&](int row) { top(ui); move(ui, row); press(ui, Button::Ok); settle(ui); };   // 0 Tests, 1 Depth, 2 Spoof
    top(ui); settle(ui); dump("0_open_tests_row");
    open_row(1); CHECK_EQ(ui.menu() == Menu::CtSettings, true); dump("1_depth");
    press(ui, Button::Back); settle(ui); CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(ui.charger_test_cursor(), 1);
    open_row(0); CHECK_EQ(ui.charger_test_stage(), 0); dump("1_tests");
    top(ui); move(ui, 4); press(ui, Button::Ok); settle(ui);   // "Custom..." opens the per-family list too
    CHECK_EQ(ui.charger_test_stage(), 14); dump("1b_custom");
    move(ui, 1); ui.on_button(Button::Ok, ButtonEvent::Long, g_t); settle(ui);   // a long OK on a family opens its entries
    CHECK_EQ(ui.charger_test_stage(), 1); dump("2_group");
    press(ui, Button::Back); settle(ui);
    CHECK_EQ(ui.charger_test_stage(), 14);
    top(ui); move(ui, 6); press(ui, Button::Ok); settle(ui);   // "Done" returns to Review
    CHECK_EQ(ui.charger_test_stage(), 4);
    open_row(2); CHECK_EQ(ui.charger_test_stage(), 2); dump("3_cable");
    top(ui); move(ui, 2); settle(ui); dump("4_identity");
    press(ui, Button::Ok); settle(ui);                // a pick selects the identity and returns
    CHECK_EQ(ui.charger_test_stage(), 4); dump("5_review");
    press(ui, Button::Ok); settle(ui);                // START: the confirm window opens on Review (no dialog)
    CHECK_EQ(ui.charger_test_stage(), 4); dump("5b_confirm");
    press(ui, Button::Ok);                            // the confirming press
    // The picked identity's Ra detaches the attached source: START holds the Rd off 1500 ms (the Waiting stage, 13) before the run begins.
    for (int i = 0; i < 4000 && (ui.charger_test_busy() || ui.charger_test_stage() == 13); ++i) { ui.tick(g_t += 100); if (i == 40) dump("6_running"); }
    settle(ui);
    CHECK_EQ(ui.charger_test_stage(), 6);
    dump("7_results");
    press(ui, Button::Back); settle(ui); settle(ui);
    for (int i = 0; i < 30; ++i) ui.tick(g_t += 50);   // the card is being written: the row comes once it can be read
    CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(ui.charger_test_cursor(), 3); CHECK_EQ(ui.charger_test_view().rows, 5); dump("8_review_after_run");
    press(ui, Button::Plus); for (int i = 0; i < 60; ++i) ui.tick(g_t += 100);
    dump("8_last_in_memory");
    Ui boot; boot.init(g_t); boot.set_rotation(g_rot, g_t); boot.tick(g_t += 100);   // the RAM run is gone: the saved card
    boot.goto_page(static_cast<uint8_t>(Page::ChargerTest), g_t += 100); settle(boot);
    press(boot, Button::Plus); for (int i = 0; i < 60; ++i) boot.tick(g_t += 100);
    CHECK_EQ(boot.charger_test_cursor(), 4); dump("9_last_saved");
}
int main() {
    uiprefs::legacy_units_shown = true;   // the walk has the full unit list (FCP, SCP and AFC rows included)
    for (g_rot = 0; g_rot < 2; ++g_rot) test_pages();
    return test_report("test_ui_wizard"); }
