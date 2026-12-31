// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The "K2 is hot" warning on screen, in all four rotations: Home's and Graphs' own warning row, the shared amber line on the
// other pages, and where it keeps off (a red alert, a run and its results). The current warnings ("Over 10A", "Over 6A") in the
// same places. The figures: tests/test_mcu_heat.cpp, tests/test_current_warn.cpp.
#include "tier.hpp"
#include "test_util.h"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "k2/core/current_warn.hpp"
#include "k2/core/mcu_heat.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_lines.hpp"
#include "k2/ui/ui_style.hpp"
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace k2;

namespace {

uint32_t g_t = 10000;

int ink(uint16_t color) {   // the whole panel
    int n = 0;
    for (int i = 0; i < 240 * 240; ++i) n += g_panel[i] == color;
    return n;
}
// The shared line is the Caution pill (its dark amber fill); Home's row is solid amber.
int line_px() { return ink(kCautionT); }   // a status pill of the page's own has the same ground

void settle(Ui &ui) {
    for (int i = 0; i < 80 && ui.painting(); ++i) ui.tick(g_t += 20);
}
void run_ms(Ui &ui, uint32_t ms) {
    for (uint32_t i = 0; i < ms; i += 100) ui.tick(g_t += 100);
    settle(ui);
}
void reading(int deci) {
    adc::Reading r;
    r.mcu.deci_c = static_cast<int16_t>(deci);
    r.mcu.valid = true;
    g_stub.adc = r;
}
constexpr uint32_t kHoldMs = mcuheat::kHoldSamples * mcuheat::kSampleMs + 500u;
void heat(Ui &ui, int deci = 760) { reading(deci); run_ms(ui, kHoldMs); }
void cool(Ui &ui) { reading(450); run_ms(ui, kHoldMs); }

void base_stub() {
    g_stub = {};
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 20000; g_stub.pm.current_ma = 5000; g_stub.pm.power_mw = 100000;
    g_stub.pm.flow = power::Flow::Forward;
    reading(450);
}

Ui &fresh(uint8_t rot) {
    static Ui ui;
    base_stub();
    mcuheat::monitor = {};
    curwarn::monitor = {};
    ui.~Ui();
    new (&ui) Ui;
    g_stub.ms = g_t;
    ui.init(g_t);
    ui.set_rotation(rot, g_t += 100);
    return ui;
}

void open_page(Ui &ui, Page p) { CHECK_EQ(ui.goto_page(static_cast<uint8_t>(p), g_t += 100), true); run_ms(ui, 500); }
// The charger test's Tests list: Review raises its own status pill for the load.
void open_tests(Ui &ui) {
    open_page(ui, Page::ChargerTest);
    for (int i = 0; i < 6; ++i) ui.on_button(Button::Minus, ButtonEvent::Short, g_t += 20);
    ui.on_button(Button::Ok, ButtonEvent::Short, g_t += 20);
    CHECK_EQ(ui.charger_test_stage(), 0);
    run_ms(ui, 500);
}
bool open_menu(Ui &ui, Menu m) {
    ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t += 100);
    const bool ok = ui.push_menu(m, g_t += 100);
    run_ms(ui, 500);
    return ok;
}

void dump(const char *name, int rot) {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    char path[4096];
    std::snprintf(path, sizeof path, "%s/k2_heat_%s_rot%d.panel", dir, name, rot);
    if (FILE *f = std::fopen(path, "wb")) {
        std::fwrite(g_panel, 2, 240 * 240, f);
        std::fclose(f);
    }
}

void red_diag() {
    pd::diag::Report r;
    r.empty = false; r.live = true; r.power = pd::diag::kPowerOk; r.start_us = 777; r.n = 1;
    r.f[0].sev = pd::diag::Sev::Fail; r.f[0].code = pd::diag::Code::HardReset; r.f[0].t_ms = 1200; r.f[0].a = 1;
    g_stub.diag_report = r;
    g_stub.diag_state = 1;
}

void test_text() {
    StrBuf<20> s;
    mcu_hot_text(s, 76);
    CHECK_STR(s.c_str(), "K2 is hot, 76C");
    s.clear();
    mcu_hot_text(s, 150);
    CHECK_STR(s.c_str(), "K2 is hot, 150C");
}

void amps(int ma) { g_stub.pm.current_ma = ma; g_stub.pm.power_mw = ma * 20; }

void test_over_text() {
    const auto is = [](curwarn::Kind k, int v, const char *want) {
        StrBuf<20> s;
        warning_text(s, {static_cast<uint16_t>(v), k});
        CHECK_STR(s.c_str(), want);
    };
    is(curwarn::Kind::Over10, 10500, "Over 10A: 10.5A");
    is(curwarn::Kind::Over10, 65500, "Over 10A: 65.5A");
    is(curwarn::Kind::Over6, 7100, "Over 6A: 7.1A");
    is(curwarn::Kind::Hot, 76, "K2 is hot, 76C");
}

// The current warnings take the heat warning's places: Home's row, the Graphs word, the shared line; not a charger test.
void test_over(uint8_t rot) {
    {
        Ui &ui = fresh(rot);
        g_stub.link_inline = true;
        open_page(ui, Page::Home);
        amps(10500);
        run_ms(ui, 4000);
        CHECK_EQ(curwarn::monitor.on(curwarn::kOver10), false);
        run_ms(ui, 2000);
        CHECK_EQ(curwarn::monitor.on(curwarn::kOver10), true);
        dump("over10_home", rot);
        const int amber = ink(kCaution);
        CHECK_EQ(amber > 1500, true);
        CHECK_EQ(line_px(), 0);
        open_page(ui, Page::Graphs);
        dump("over10_graphs", rot);
        CHECK_EQ(line_px(), 0);
        open_page(ui, Page::Settings);
        dump("over10_settings", rot);
        CHECK_EQ(line_px() > 1000, true);
        open_tests(ui);
        CHECK_EQ(line_px(), 0);
        CHECK_EQ(open_menu(ui, Menu::Tools), true);
        dump("over10_tools", rot);
        CHECK_EQ(line_px() > 1000, true);
        amps(3000);
        run_ms(ui, 5500);
        CHECK_EQ(line_px(), 0);
    }
    Ui &ui = fresh(rot);
    open_page(ui, Page::Settings);
    amps(-7100);
    run_ms(ui, 119000);
    CHECK_EQ(line_px(), 0);
    run_ms(ui, 2000);
    dump("over6_settings", rot);
    CHECK_EQ(line_px() > 1000, true);
    open_page(ui, Page::Home);
    dump("over6_home", rot);
    CHECK_EQ(ink(kCaution) > 1500, true);
    open_page(ui, Page::Graphs);
    dump("over6_graphs", rot);
    CHECK_EQ(line_px(), 0);
    open_page(ui, Page::Settings);
    g_stub.pm_fresh = false;   // a meter that stopped answering keeps its last reading: the warning goes
    run_ms(ui, 5500);
    CHECK_EQ(line_px(), 0);
}

// One line at a time, and a change of warning redraws it.
void test_over_and_heat() {
    Ui &ui = fresh(0);
    open_page(ui, Page::Settings);
    amps(7100);
    run_ms(ui, 121000);
    const auto px = [] { int n = 0; for (int i = 0; i < 240 * 240; ++i) n += (g_panel[i] == kInk) * (i % 251 + 1); return n; };
    const int over6 = px();
    heat(ui);
    CHECK_EQ(line_px() > 1000, true);
    const int hot = px();
    CHECK_EQ(hot != over6, true);
    amps(10500);
    run_ms(ui, 6000);
    CHECK_EQ(line_px() > 1000, true);
    CHECK_EQ(px() != hot && px() != over6, true);
    amps(7100);
    run_ms(ui, 6000);
    CHECK_EQ(px(), hot);
    cool(ui);
    CHECK_EQ(px(), over6);
}

void test_home(uint8_t rot) {
    Ui &ui = fresh(rot);
    open_page(ui, Page::Home);
    CHECK_EQ(ink(kCaution), 0);
    reading(760);
    run_ms(ui, kHoldMs - 2000);
    CHECK_EQ(ink(kCaution), 0);   // not before the hold
    run_ms(ui, 2500);
    dump("home", rot);
    CHECK_EQ(ink(kCaution) > 1500, true);   // row 2 is amber
    CHECK_EQ(line_px(), 0);                 // and no pill over it
    cool(ui);
    CHECK_EQ(ink(kCaution), 0);
}

void test_home_red_wins(uint8_t rot) {
    Ui &ui = fresh(rot);
    open_page(ui, Page::Home);
    heat(ui);
    red_diag();
    run_ms(ui, 2000);
    dump("home_red", rot);
    CHECK_EQ(ink(kError) > 1500, true);
    CHECK_EQ(ink(kCaution), 0);
    CHECK_EQ(line_px(), 0);
}

void test_graphs(uint8_t rot) {
    Ui &ui = fresh(rot);
    open_page(ui, Page::Graphs);
    run_ms(ui, 1000);
    const int before = ink(kCaution);
    heat(ui);
    dump("graphs", rot);
    CHECK_EQ(ink(kCaution) > before + 40, true);   // the info line's word
    CHECK_EQ(line_px(), 0);
    cool(ui);
    CHECK_EQ(ink(kCaution), before);
    red_diag();
    run_ms(ui, 1000);
    const int red = ink(kError);
    heat(ui);
    CHECK_EQ(ink(kError), red);
    CHECK_EQ(ink(kCaution), before);
}

// Every other page and menu carries the shared line, and loses it whole when the warning clears.
void test_shared_line(uint8_t rot) {
    for (const Page p : {Page::Detail, Page::Lines, Page::Settings, Page::Ripple}) {
        Ui &ui = fresh(rot);
        open_page(ui, p);
        CHECK_EQ(line_px(), 0);
        heat(ui);
        if (p == Page::Settings) dump("settings", rot);
        if (line_px() <= 1000) std::printf("no line on page %d rot %d\n", static_cast<int>(p), rot);
        CHECK_EQ(line_px() > 1000, true);
        cool(ui);
        CHECK_EQ(line_px(), 0);
    }
    for (const Menu m : {Menu::Tools, Menu::Connection, Menu::Cards, Menu::Diagnosis, Menu::Battery, Menu::Trigger}) {
        Ui &ui = fresh(rot);
        CHECK_EQ(open_menu(ui, m), true);
        heat(ui);
        if (m == Menu::Tools) dump("tools", rot);
        if (line_px() <= 1000) std::printf("no line on menu %d rot %d\n", static_cast<int>(m), rot);
        CHECK_EQ(line_px() > 1000, true);
        cool(ui);
        CHECK_EQ(line_px(), 0);
    }
}

// Not over a run or its results, a code, or a red diagnosis.
void test_kept_off(uint8_t rot) {
    {
        Ui &ui = fresh(rot);
        open_page(ui, Page::Settings);
        heat(ui);
        CHECK_EQ(line_px() > 1000, true);
        open_tests(ui);   // a switch takes the line along
        dump("charger_test", rot);
        CHECK_EQ(line_px(), 0);
        open_page(ui, Page::Settings);
        CHECK_EQ(line_px() > 1000, true);
    }
    for (const Menu m : {Menu::PdSpec, Menu::PdStress}) {
        Ui &ui = fresh(rot);
        heat(ui);
        CHECK_EQ(open_menu(ui, m), true);
        CHECK_EQ(line_px(), 0);
    }
    {
        Ui &ui = fresh(rot);
        red_diag();
        CHECK_EQ(open_menu(ui, Menu::Diagnosis), true);
        heat(ui);
        CHECK_EQ(line_px(), 0);
    }
}

// A passing toast (red here) goes over the line, and the line comes back under it.
void test_toast_over_line() {
    Ui &ui = fresh(0);
    open_page(ui, Page::Settings);
    heat(ui);
    CHECK_EQ(line_px() > 1000, true);
    ui.context().toast.show(FooterTone::Error, "Refused. Test", g_t += 100, 2000);
    run_ms(ui, 500);
    CHECK_EQ(ink(kErrorT) > 1000, true);
    CHECK_EQ(line_px(), 0);
    run_ms(ui, 3000);
    CHECK_EQ(ink(kErrorT), 0);
    CHECK_EQ(line_px() > 1000, true);
}

// A steady warning costs nothing on the wire; only a new figure draws.
void test_no_repaint() {
    g_t = (g_t / 60000 + 1) * 60000 + 1000;   // the K2 page shows the uptime in minutes: none turns while the frames are counted
    Ui &ui = fresh(0);
    open_page(ui, Page::Settings);
    run_ms(ui, 1000);
    unsigned w = g_lcd_windows;
    run_ms(ui, 3000);
    const unsigned quiet = g_lcd_windows - w;
    heat(ui);
    w = g_lcd_windows;
    run_ms(ui, 3000);
    CHECK_EQ(g_lcd_windows - w, quiet);
    w = g_lcd_windows;
    reading(771);
    run_ms(ui, 3000);
    CHECK_EQ(g_lcd_windows - w > quiet, true);
}

}  // namespace

int main() {
    test_text();
    test_over_text();
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        test_home(rot);
        test_home_red_wins(rot);
        test_graphs(rot);
        test_shared_line(rot);
        test_kept_off(rot);
        test_over(rot);
    }
    test_over_and_heat();
    test_toast_over_line();
    test_no_repaint();
    CHECK_EQ(trunc::failures(), 0);
    return test_report("ui_heat");
}
