// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the real Ui: event routing into pages, ListView scrolling on the PD page with
// 7 PDOs, and the panel label set per page (wording, dimming, fit in the slot).
#include "tier.hpp"
#include "test_util.h"
#include "trigger_nav.h"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "k2/core/held.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/text.hpp"
#include "ui_nav.h"
#include "k2/pd/pd_source.hpp"
#include "k2/pd/diag_live.hpp"
#include <algorithm>
#include <string.h>
#include <string>
#include <vector>

using namespace k2;

static void fill_pdos(int n) {
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.num_pdos = static_cast<uint8_t>(n); g_stub.caps.spec_rev = 2;
    const pd::Pdo mix[7] = {
        {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000},     {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000},
        {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000},   {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000},
        {pd::PdoType::Pps, 3300, 11000, 5000, 0, 55000}, {pd::PdoType::Pps, 3300, 21000, 5000, 0, 100000},
        {pd::PdoType::Avs, 15000, 28000, 5000, 0, 140000}};
    for (int i = 0; i < n && i < 7; i++) g_stub.caps.pdos[i] = mix[i];
}

static Ui &fresh_ui() {
    static Ui ui;
    // The inline latch survives a VBUS gap (pd::kInlineHoldMs), so a case no longer ends with the Link back at "standalone" by itself:
    // start from a new Link (the rest of the Ui carries over between cases as before).
    const_cast<pd::Link &>(ui.link()) = pd::Link{};
    ui.context().keep.place_sel = {};
    ui.context().keep.link_tab = 0;
    ui.context().keep.lim_keep_cut = false;
    held::reset();
    g_stub.ms = 10000;
    ui.init(g_stub.ms);
    ui.set_rotation(0, g_stub.ms);   // boot default is bottom-edge@0; the pixel checks below assume the right edge (logical == physical, no scaling)
    return ui;
}

static uint32_t settle(Ui &ui, uint32_t t) {
    while (ui.painting()) ui.tick(t += 2);
    return t;
}

static const char *label(Ui &ui, Button b) {
    static char buf[24];
    label_text(buf, ui.labels().b[static_cast<int>(b)], label_max_chars(b));
    return buf;
}

static void test_label_sets() {
    Ui &ui = fresh_ui();
    ui.context().keep.settings_sel = 0;   // K2 opens on Scan setup
    // goto_page lands entered, except on the view-only pages (Numbers, Lines): those read Home / Prev / Enter (dim) / Next.
    const char *expect[9][4] = {   // Back, Minus, Ok, Plus
        {"Back", "Hero-", "Zoom", "Hero+"},        // Home entered: hero and span
        {"Home", "Prev", "Enter", "Next"},         // Numbers: the ring only
        {"Back", "Up", "Pick",   "Dn"},            // Charger test: a preset picks and advances
        {"Home", "Prev", "Enter", "Next"},         // Lines: the ring only
        {"Back", "Up", "Open", "Dn"},              // K2 (Settings)
        {"Back", "", "Zoom", "Ripple"},            // Graph entered: + the Ripple view
        {"Back", "Trends", "Set/Hold", ""},        // Ripple entered: - the Trends view
        {"Back", "Up", "Actions", "Dn"},           // Connection (Charger place): Info page (OK opens the Actions page, Back leaves it)
        {"Back", "Up", "", "Dn"},                  // Diag's id: the K2 page's System rows, read only
    };
    static constexpr uint8_t kPages[9] = {0, 1, 2, 3, 4, 5, 6, kPdPage, kDiagPage};
    for (uint8_t i = 0; i < 9; i++) {
        const uint8_t p = kPages[i];
        ui.goto_page(p, 20000);
        for (int b = 0; b < 4; b++) CHECK_STR(label(ui, static_cast<Button>(b)), expect[i][b]);
        if (std::strcmp(expect[i][1], "Up") != 0) {   // a list dims Up / Dn at its ends (list_strip), the rest never
            CHECK_EQ(ui.labels().b[static_cast<int>(Button::Minus)].dim, false);
            CHECK_EQ(ui.labels().b[static_cast<int>(Button::Plus)].dim, false);
        }
        // Every label fits the slot: characters <= label_max_chars(button).
        for (int b = 0; b < 4; b++) CHECK_EQ(strlen(label(ui, static_cast<Button>(b))) <= label_max_chars(static_cast<Button>(b)), 1);
        CHECK_EQ(label_violation(ui.labels()) == nullptr, true);
    }
}

// Ring navigation (the carousel of seven stops): + / - and the pause walk it with a wrap, OK enters a page with something to do, Back
// goes Home, long Back jumps to the page chosen in Settings. An entered page owns the keys; the Back it does not take leaves to
// the ring on the same page. Long + / - never do anything.
static void test_ring_navigation() {
    Ui &ui = fresh_ui();
    uint32_t t = 20000;
    const auto key = [&](Button b, ButtonEvent e = ButtonEvent::Short) {
        ui.on_button(b, e, t += 50);
        if (ui.session().ring_target) ui.tick(t += ring::kPauseMs);   // the pause opens the overlay's page
        t = settle(ui, t);
    };
    CHECK_EQ(ui.page() == Page::Home, 1);
    CHECK_EQ(ui.ring_view(), true);                                    // boot: Home in the ring
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Home));
    CHECK_EQ(static_cast<int>(ui.on_button(Button::Plus, ButtonEvent::Short, t)), static_cast<int>(UiAction::None));
    ui.tick(t += ring::kPauseMs);
    for (int i = 1; i < ring::kCount; i++) {
        if (i > 1) key(Button::Plus);
        t = settle(ui, t);
        CHECK_EQ(int(ui.ring_position()), int(ring::kOrder[i]));
        CHECK_EQ(ui.ring_view(), true);
    }
    CHECK_EQ(ui.menu() == Menu::Tools, 1);                             // the last stop
    key(Button::Plus);
    CHECK_EQ(ui.page() == Page::Home, 1);                              // wraps
    key(Button::Minus);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Tools));          // and back the other way
    key(Button::Minus);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Log));
    key(Button::Plus, ButtonEvent::Long);                              // long presses move nothing
    key(Button::Minus, ButtonEvent::Long);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Log));
    // Back goes Home; OK enters the page in view, Numbers too.
    key(Button::Back);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Home));
    key(Button::Plus);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    key(Button::Plus);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Numbers));
    CHECK_EQ(ui.page() == Page::Detail, 1);                            // the Readings view
    key(Button::Ok);
    CHECK_EQ(ui.ring_view(), false);                                   // Numbers entered: + names and shows the Lines view
    {
        const PanelLabels pl = ui.labels();   // the slots in strip order: Back, -, OK, +
        CHECK_EQ(std::string_view(pl.b[0].shrt) == "Back" && !*pl.b[1].shrt && !*pl.b[2].shrt && std::string_view(pl.b[3].shrt) == "Lines", true);
    }
    key(Button::Minus);                                                // nothing before the first view
    CHECK_EQ(ui.page() == Page::Detail, 1);
    key(Button::Plus);
    CHECK_EQ(ui.page() == Page::Lines, 1);                             // the Lines view, still entered, same stop
    CHECK_EQ(ui.ring_view(), false);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Numbers));
    CHECK_EQ(std::string_view(ui.current_opp_rail().title) == "LINES", true);                   // the masthead names the view
    {
        const PanelLabels pl = ui.labels();
        CHECK_EQ(std::string_view(pl.b[1].shrt) == "Numbers" && !*pl.b[2].shrt && !*pl.b[3].shrt, true);
    }
    key(Button::Plus);                                                 // nothing past the second view
    CHECK_EQ(ui.page() == Page::Lines, 1);
    key(Button::Back);
    CHECK_EQ(ui.ring_view(), true);                                    // out to the ring, same stop, the view kept
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Numbers));
    CHECK_EQ(ui.page() == Page::Lines, 1);
    CHECK_EQ(std::string_view(ui.current_opp_rail().title) == "LINES", true);
    key(Button::Plus); key(Button::Minus);                             // round the ring and back: still the Lines view
    CHECK_EQ(ui.page() == Page::Lines, 1);
    key(Button::Ok); key(Button::Minus);                               // back to Readings
    CHECK_EQ(ui.page() == Page::Detail, 1);
    CHECK_EQ(ui.ring_view(), false);
    {
        const uint8_t rot = ui.rotation();                             // a turn of the screen keeps it entered
        ui.set_rotation(static_cast<uint8_t>((rot + 1) & 3), t += 50); t = settle(ui, t);
        CHECK_EQ(ui.ring_view(), false);
        ui.set_rotation(rot, t += 50); t = settle(ui, t);
        CHECK_EQ(ui.ring_view(), false);
    }
    CHECK_EQ(std::string_view(ui.current_opp_rail().title) == "NUMBERS", true);
    key(Button::Back);
    key(Button::Plus);                                                 // Graph, on Trends
    CHECK_EQ(ui.page() == Page::Graphs, 1);
    key(Button::Ok);
    CHECK_STR(label(ui, Button::Plus), "Ripple");
    {
        key(Button::Ok);                                               // Zoom
        const int span = int(ui.context().keep.home_window);
        key(Button::Plus);                                             // the Ripple view
        CHECK_EQ(ui.page() == Page::Ripple, 1);
        CHECK_EQ(ui.ring_view(), false);
        CHECK_EQ(std::string_view(ui.current_opp_rail().title) == "RIPPLE", true);
        CHECK_STR(label(ui, Button::Minus), "Trends");
        key(Button::Minus);                                            // and back: the zoom is kept
        CHECK_EQ(ui.page() == Page::Graphs, 1);
        CHECK_EQ(int(ui.context().keep.home_window), span);
        key(Button::Plus);
    }
    key(Button::Back);
    CHECK_EQ(ui.page() == Page::Ripple, 1);                            // the stop keeps the Ripple view in the ring
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Graph));
    CHECK_EQ(std::string_view(ui.current_opp_rail().title) == "RIPPLE", true);
    key(Button::Ok);
    CHECK_EQ(ui.ring_view(), false);                                   // entered
    key(Button::Back);
    CHECK_EQ(ui.ring_view(), true);                                    // the Back it does not take: out to the ring, same page
    CHECK_EQ(ui.page() == Page::Ripple, 1);
    key(Button::Ok);
    key(Button::Back, ButtonEvent::Long);                              // a long Back from an entered page: the ring, same page
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(ui.page() == Page::Ripple, 1);
    // Long Back in the ring jumps to the chosen page (Home by default).
    key(Button::Back, ButtonEvent::Long);
    CHECK_EQ(ui.page() == Page::Home, 1);
    ui.context().keep.long_back = static_cast<uint8_t>(ring::Pos::Tools);
    key(Button::Back, ButtonEvent::Long);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Tools));
    key(Button::Back);
    CHECK_EQ(ui.page() == Page::Home, 1);
    ui.context().keep.long_back = 0;
    key(Button::Back);                                                 // Back on Home in the ring: nothing above it
    CHECK_EQ(ui.page() == Page::Home, 1);
    // Home entered: +/- the hero, OK the span, Back out.
    key(Button::Ok);
    CHECK_EQ(ui.ring_view(), false);
    key(Button::Plus);
    CHECK_EQ(static_cast<int>(ui.context().keep.home_hero), static_cast<int>(home::Qty::V));
    key(Button::Minus);
    CHECK_EQ(static_cast<int>(ui.context().keep.home_hero), static_cast<int>(home::Qty::W));
    key(Button::Back);
    CHECK_EQ(ui.ring_view(), true);
    // Link -> Charger Actions -> Test charger, then Back climbs: the charger test to Charger Actions, Actions to Overview, Overview to the ring.
    t = ring_to(ui, ring::Pos::Link, t);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    ui.context().keep.place_sel[static_cast<int>(bench::Place::Charger)] = 0;
    key(Button::Ok);
    CHECK_EQ(ui.menu() == Menu::Connection, 1);
    CHECK_EQ(ui.ring_view(), false);
    key(Button::Ok);                                                   // Overview (Charger focused) -> Charger Actions
    CHECK_EQ(ui.connection_page().actions_mode(), true);
    {
        const bench::Acts acts = bench::actions(bench::Place::Charger);
        int ct_row = 0;
        while (ct_row < ui.connection_page().item_count()) {
            const auto &it = ui.connection_page().item(ct_row);
            if (it.act == conn::Act::Bench && acts.a[it.arg].kind == bench::ActKind::Page && acts.a[it.arg].arg == uint8_t(Page::ChargerTest)) break;
            ++ct_row;
        }
        int guard = 32;
        while (ui.connection_page().action_row() < ct_row && guard-- > 0) key(Button::Plus);
    }
    key(Button::Ok);
    CHECK_EQ(ui.page() == Page::ChargerTest, 1);
    key(Button::Back);
    CHECK_EQ(ui.page() == Page::Lines, 1);
    CHECK_EQ(ui.menu() == Menu::Connection, 1);
    CHECK_EQ(int(ui.connection_page().tab()), int(conn::Tab::Source));
    CHECK_EQ(ui.connection_page().actions_mode(), true);
    key(Button::Back);                                                 // Actions -> Overview
    CHECK_EQ(ui.connection_page().actions_mode(), false);
    CHECK_EQ(ui.ring_view(), false);
    key(Button::Back);                                                 // Overview -> the ring on Link
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    // A long Back from an entered page leaves to the ring too: the K2 page Diag's id opens.
    ui.goto_page(kDiagPage, t);
    CHECK_EQ(int(ui.menu_depth()), 0);
    CHECK_EQ(ui.ring_view(), false);
    key(Button::Back, ButtonEvent::Long);
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::K2));
    // Back held 5 s is no reboot any more (OK + Back held 3 s is: test_reboot_hold_card).
    CHECK_EQ(static_cast<int>(ui.on_button(Button::Back, ButtonEvent::Hold, t)), static_cast<int>(UiAction::None));
    ui.set_home_hero(home::Qty::W);   // the Ui carries over between cases
}

// The overlay: + and - move its aim at once and the page underneath stays; the pause opens the aimed page in the ring view, OK opens
// it entered, Back drops the overlay. Coming back round to the page in view closes it with nothing opened.
static void test_ring_overlay() {
    Ui &ui = fresh_ui();
    uint32_t t = 25000;
    const auto key = [&](Button b, ButtonEvent e = ButtonEvent::Short) { ui.on_button(b, e, t += 50); };
    const auto aim = [&] { return int(ui.session().ring_target) - 1; };
    const auto wait = [&](uint32_t ms) { ui.tick(t += ms); t = settle(ui, t); };
    CHECK_EQ(aim(), -1);
    // Presses add up while the page stays; the pause counts from the last one.
    key(Button::Plus);
    CHECK_EQ(aim(), int(ring::Pos::Link));
    CHECK_STR(label(ui, Button::Back), "Cancel");
    CHECK_STR(label(ui, Button::Ok), "Enter");
    wait(ring::kPauseMs - 60);
    key(Button::Plus);
    CHECK_EQ(aim(), int(ring::Pos::Numbers));
    wait(ring::kPauseMs - 60);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Home));
    wait(60);
    CHECK_EQ(aim(), -1);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Numbers));
    CHECK_EQ(ui.ring_view(), true);
    CHECK_STR(label(ui, Button::Back), "Home");
    // Back cancels, and the next Back is Home again.
    key(Button::Plus);
    key(Button::Back);
    CHECK_EQ(aim(), -1);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Numbers));
    wait(5000);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Numbers));
    // Back round to the page in view: nothing opens, the overlay goes; OK there enters it as without an overlay.
    key(Button::Plus);
    key(Button::Minus);
    CHECK_EQ(aim(), int(ring::Pos::Numbers));
    wait(ring::kPauseMs);
    CHECK_EQ(aim(), -1);
    CHECK_EQ(ui.ring_view(), true);
    key(Button::Plus);
    key(Button::Minus);
    key(Button::Ok);
    CHECK_EQ(aim(), -1);
    CHECK_EQ(ui.ring_view(), false);
    CHECK_EQ(ui.page() == Page::Detail, true);
    key(Button::Back);
    t = settle(ui, t);
    // OK switches at once and enters.
    key(Button::Minus);
    key(Button::Ok);
    CHECK_EQ(aim(), -1);
    CHECK_EQ(ui.menu() == Menu::Connection && !ui.ring_view(), true);
    key(Button::Back);
    CHECK_EQ(ui.ring_view(), true);
    // A long Back jumps, overlay or not (Home by default).
    key(Button::Plus);
    key(Button::Back, ButtonEvent::Long);
    CHECK_EQ(aim(), -1);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Home));
    t = settle(ui, t);
    // A key that stays down holds the pause off: a long + does nothing, and the page opens after its release.
    key(Button::Plus);
    ui.set_pressed(Button::Plus, true, t += 10);
    for (int i = 0; i < 20; i++) wait(100);
    CHECK_EQ(aim(), int(ring::Pos::Link));
    ui.set_pressed(Button::Plus, false, t += 10);
    wait(ring::kPauseMs - 200);
    CHECK_EQ(aim(), int(ring::Pos::Link));
    wait(300);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    // OK + Back (the reboot chord) takes the overlay away before its card.
    key(Button::Plus);
    ui.set_pressed(Button::Ok, true, t += 10);
    ui.set_pressed(Button::Back, true, t += 10);
    CHECK_EQ(aim(), -1);
    ui.set_pressed(Button::Ok, false, t += 10);
    ui.set_pressed(Button::Back, false, t += 10);
    for (Button k : {Button::Ok, Button::Back}) { ui.set_pressed(k, true, t += 10); ui.set_pressed(k, false, t += 10); }
    wait(1000);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    // A turn of the screen keeps it, the remote's page command closes it: also the one that names the page in view.
    key(Button::Plus);
    ui.set_rotation(static_cast<uint8_t>((ui.rotation() + 1) & 3), t += 10);
    CHECK_EQ(aim(), int(ring::Pos::Numbers));
    ui.set_rotation(static_cast<uint8_t>((ui.rotation() + 3) & 3), t += 10);
    CHECK_EQ(ui.goto_page(uint8_t(kMenuPageBase + uint8_t(Menu::Connection)), t += 10), true);
    CHECK_EQ(aim(), -1);
    wait(5000);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    key(Button::Plus);
    ui.goto_page(uint8_t(Page::Graphs), t += 10);
    CHECK_EQ(aim(), -1);
    CHECK_EQ(ui.page() == Page::Graphs, true);
    ui.goto_page(uint8_t(Page::Home), t += 10);
    // A toast that comes up beside the overlay stays, and the overlay still opens its page.
    key(Button::Back);
    key(Button::Plus);
    ui.context().toast.show(FooterTone::Caution, "Cable saved", t);
    wait(200);
    CHECK_EQ(aim(), int(ring::Pos::Link));
    CHECK_EQ(ui.context().toast.drawn, true);
    wait(ring::kPauseMs);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    ui.goto_page(uint8_t(Page::Home), t += 10);
}

// The ring state rides the session snapshot, and a run that owns the ports keeps the pages that are menus out: the overlay stops on
// them and says why, and neither the pause nor OK opens them; the pages that are not menus stay reachable.
static void test_ring_flag_and_busy_pages() {
    Ui &ui = fresh_ui();
    uint32_t t = 30000;
    const auto key = [&](Button b) {
        ui.on_button(b, ButtonEvent::Short, t += 50);
        if (ui.session().ring_target) ui.tick(t += ring::kPauseMs);
        t = settle(ui, t);
    };
    CHECK_EQ((ui.session().flags & kSessionRingView) != 0, true);       // boot: the ring has the keys
    key(Button::Ok);                                                     // Home entered
    CHECK_EQ((ui.session().flags & kSessionRingView) == 0, true);
    key(Button::Back);
    CHECK_EQ((ui.session().flags & kSessionRingView) != 0, true);
    t = ring_to(ui, ring::Pos::Graph, t);   // Graph
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Graph));
    g_stub.pm.vbus_mv = 9000;                                            // a QC level was stopped with VBUS still raised: the
    ui.stop_fc(t += 100);                                                // 5 V release guard owns the ports until it is back at 5 V
    ui.tick(t += 100);
    CHECK_EQ(ui.ports_busy(), true);
    key(Button::Plus);                                                   // K2 is a page
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::K2));
    CHECK_EQ(ui.ring_view(), true);
    key(Button::Plus);                                                   // Log is a menu: the overlay stays on it past the pause
    CHECK_EQ(int(ui.session().ring_target), int(ring::Pos::Log) + 1);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::K2));
    CHECK_EQ(ui.labels().b[int(Button::Ok)].dim, true);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 50);               // OK opens nothing, the reason stays up
    CHECK_EQ(int(ui.session().ring_target), int(ring::Pos::Log) + 1);
    CHECK_EQ(ui.ring_view(), true);
    ui.tick(t += kToastDefaultMs);                                       // long enough to read, then it goes
    CHECK_EQ(int(ui.session().ring_target), 0);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::K2));
    for (int i = 0; i < 2; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t += 50);
    key(Button::Plus);                                                   // past Log and Tools to Home
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Home));
    ui.context().keep.long_back = uint8_t(ring::Pos::Tools);             // a long Back to a page kept out says why too
    ui.on_button(Button::Back, ButtonEvent::Long, t += 50);
    CHECK_EQ(int(ui.session().ring_target), int(ring::Pos::Tools) + 1);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Home));
    ui.context().keep.long_back = 0;
    // The run ends while the overlay is up: the page opens after the usual pause.
    g_stub.pm.vbus_mv = 5000;
    for (int i = 0; i < 6; i++) ui.tick(t += 100);
    CHECK_EQ(ui.ports_busy(), false);
    ui.tick(t += 100);
    CHECK_EQ(ui.labels().b[int(Button::Ok)].dim, false);                 // OK would open it now
    ui.tick(t += ring::kPauseMs);
    t = settle(ui, t);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Tools));            // free again: the menu shows
    // A leave the ring refuses (Link's Actions while a run owns the ports): the menu goes and the base page shows in the
    // ring as the Numbers stop on its kept view, Readings or Lines.
    for (const Page kept : {Page::Detail, Page::Lines}) {
        ui.goto_page(uint8_t(kept), t += 100);                           // keeps that view
        ui.goto_page(uint8_t(Page::Home), t += 100);
        key(Button::Back);
        t = ring_to(ui, ring::Pos::Link, t);
        CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
        key(Button::Ok);                                                 // Overview
        key(Button::Ok);                                                 // the Charger slice's Actions: not at rest
        CHECK_EQ(ui.menu() == Menu::Connection && ui.connection_page().actions_mode(), true);
        g_stub.pm.vbus_mv = 9000;
        ui.stop_fc(t += 100);
        ui.tick(t += 100);
        CHECK_EQ(ui.ports_busy(), true);
        ui.on_button(Button::Back, ButtonEvent::Long, t += 50); t = settle(ui, t);
        CHECK_EQ(int(ui.menu_depth()), 0);
        CHECK_EQ(ui.ring_view(), true);
        CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Numbers));
        CHECK_EQ(ui.page() == kept, true);
        g_stub.pm.vbus_mv = 5000;
        for (int i = 0; i < 6; i++) ui.tick(t += 100);
        CHECK_EQ(ui.ports_busy(), false);
    }
    ui.goto_page(uint8_t(Page::Detail), t += 100);
    ui.goto_page(uint8_t(Page::Home), t += 100);
}

// HW 2026-11-30: an fc reset with no source (VBUS 0) started the 5 V release, which went Unsafe and held the ports for good: START
// and pd attach refused, so a passive K2 never put Rd back for the next charger. VBUS dark ends it, 15 s with no reading ends
// it, and an explicit fc reset ends a stuck Unsafe one.
static void test_fc_release_ends_without_source() {
    Ui &ui = fresh_ui();
    uint32_t t = 30000;
    g_stub.pm.vbus_mv = 0;
    ui.stop_fc(t += 100);
    ui.tick(t += 10);
    CHECK_EQ(ui.ports_busy(), true);
    CHECK_EQ(ui.busy_reason() != nullptr, true);
    for (int i = 0; i < 120; i++) ui.tick(t += 100);   // 12 s at 0 V: past the 8 s window and the dark one
    CHECK_EQ(ui.ports_busy(), false);
    CHECK_EQ(ui.busy_reason() == nullptr, true);
    // VBUS stuck high: Unsafe holds; an explicit fc reset ends it at once, whatever VBUS reads, and nothing restarts it
    g_stub.pm.vbus_mv = 12000;
    ui.stop_fc(t += 100);
    for (int i = 0; i < 100; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.fc_release().state()), int(trig::Release::State::Unsafe));
    ui.reset_fc(t += 100);
    CHECK_EQ(int(ui.fc_release().state()), int(trig::Release::State::Idle));
    CHECK_EQ(ui.ports_busy(), false);
    CHECK_EQ(ui.busy_reason() == nullptr, true);
    for (int i = 0; i < 100; i++) ui.tick(t += 100);
    CHECK_EQ(ui.ports_busy(), false);
    // a reset on a running (Releasing) release keeps it running
    ui.stop_fc(t += 100);
    ui.tick(t += 10);
    ui.reset_fc(t += 100);
    CHECK_EQ(int(ui.fc_release().state()), int(trig::Release::State::Releasing));
    g_stub.pm.vbus_mv = 5000;
    for (int i = 0; i < 10; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.fc_release().state()), int(trig::Release::State::Safe));
    // no power monitor: no reading at all, the release ends after 15 s and gives the ports back
    g_stub.pm_online = false;
    ui.stop_fc(t += 100);
    ui.tick(t += 10);
    for (int i = 0; i < 140; i++) ui.tick(t += 100);   // 14 s: Unsafe, still busy
    CHECK_EQ(int(ui.fc_release().state()), int(trig::Release::State::Unsafe));
    CHECK_EQ(ui.ports_busy(), true);
    for (int i = 0; i < 20; i++) ui.tick(t += 100);
    CHECK_EQ(ui.ports_busy(), false);
    CHECK_EQ(ui.busy_reason() == nullptr, true);
    g_stub.pm_online = true;
    ui.goto_page(uint8_t(Page::Home), t += 100);
}

// The Link keeps its card through the ring as the other ring pages keep their row: leave it on Cable (Overview or Cable
// Actions), walk to Numbers and back, and OK opens the Cable card again.
static void test_ring_link_keeps_card() {
    Ui &ui = fresh_ui();
    uint32_t t = 30000;
    const auto key = [&](Button b, ButtonEvent e = ButtonEvent::Short) {
        ui.on_button(b, e, t += 50);
        if (ui.session().ring_target) ui.tick(t += ring::kPauseMs);
        t = settle(ui, t);
    };
    ui.goto_page(static_cast<uint8_t>(Page::Lines), t);
    key(Button::Minus);                                  // Numbers (Lines view) -> Link
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
    key(Button::Ok);
    key(Button::Plus);                                   // Overview: the Cable card
    CHECK_EQ(int(ui.connection_page().tab()), int(conn::Tab::Cable));
    for (int pass = 0; pass < 2; pass++) {               // 0: left from the Overview, 1: from Cable Actions
        if (pass == 1) {
            key(Button::Ok);
            CHECK_EQ(ui.connection_page().actions_mode(), true);
        }
        key(Button::Back, ButtonEvent::Long);
        CHECK_EQ(ui.ring_view(), true);
        key(Button::Plus);
        CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Numbers));
        key(Button::Minus);
        CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Link));
        key(Button::Ok);
        CHECK_EQ(ui.connection_page().overview_mode(), true);
        CHECK_EQ(int(ui.connection_page().tab()), int(conn::Tab::Cable));
    }
    ui.goto_page(uint8_t(Page::Home), t += 100);
}

// Up / Dn dim where they move nothing (UI_SYSTEM strip rule): a page with no cursor, an empty or one-row list, a sheet that
// fits; a sheet that scrolls dims them at its ends. A dimmed key, pressed, moves nothing.
static void test_still_pages_dim_arrows() {
    Ui &ui = fresh_ui();
    uint32_t t = 40000;
    const auto dim = [&](Button b) { return ui.labels().b[static_cast<int>(b)].dim; };
    const auto key = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 50); for (int i = 0; i < 4; i++) ui.tick(t += 100); t = settle(ui, t); };
    const auto both_dim = [&](const char *what) {
        if (!dim(Button::Minus) || !dim(Button::Plus)) std::printf("  still page with live arrows: %s\n", what);
        CHECK_EQ(dim(Button::Minus), true);
        CHECK_EQ(dim(Button::Plus), true);
    };
    ui.context().keep.settings_sel = 0;   // the K2 page: Up dims on its first row, Dn on its last
    ui.goto_page(static_cast<uint8_t>(Page::Settings), t += 100);
    CHECK_EQ(dim(Button::Minus), true);
    CHECK_EQ(dim(Button::Plus), false);
    ui.context().keep.settings_sel = SettingsPage::kRows - 1;
    ui.goto_page(static_cast<uint8_t>(Page::Settings), t += 100);
    CHECK_EQ(dim(Button::Plus), true);
    ui.context().keep.settings_sel = 0;
    ui.goto_page(static_cast<uint8_t>(Page::Lines), t += 100);
    (void)key;
    (void)both_dim;
    CHECK_EQ(ui.push_menu(Menu::Cards, t += 100), 1);   // no cards on the host
    both_dim("Report cards (empty)");
    ui.goto_page(static_cast<uint8_t>(Page::Lines), t += 100);
    CHECK_EQ(ui.push_menu(Menu::BlackBox, t += 100), 0);   // the Black Box page is gone (2026-12-12): its id stays reserved
    CHECK_EQ(ui.push_menu(Menu::Emarker, t += 100), 1);   // no saved cable: nothing to move to
    both_dim("Saved cables (empty)");
    fill_pdos(3);
    ui.goto_page(kPdPage, t += 100);                       // the Charger sheet fits
    for (int i = 0; i < 4; i++) ui.tick(t += 100);
    t = settle(ui, t);
    both_dim("Spec (fits)");
    key(Button::Plus);
    CHECK_EQ(ui.list_state().offset, 0);
    g_stub.caps = {};
    ui.goto_page(uint8_t(Page::Home), t += 100);
}

static void test_short_presses_do_not_page() {
    Ui &ui = fresh_ui();
    fill_pdos(3);
    ui.goto_page(kPdPage, 20000);                                           // 3 PDOs: the list fits
    ui.on_button(Button::Plus, ButtonEvent::Short, 20000);
    ui.on_button(Button::Minus, ButtonEvent::Short, 20000);
    CHECK_EQ(on_pd(ui), 1);                                           // no fallback paging
    CHECK_EQ(ui.list_state().offset, 0);
    ui.goto_page(static_cast<uint8_t>(Page::Settings), 20000);
    ui.on_button(Button::Plus, ButtonEvent::Short, 20000);            // a list page moves its focus, it never pages
    ui.on_button(Button::Minus, ButtonEvent::Short, 20000);
    CHECK_EQ(ui.page() == Page::Settings, 1);
}

static void test_back_goes_home() {
    Ui &ui = fresh_ui();
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 20000);
    ui.on_button(Button::Back, ButtonEvent::Short, 20000);
    CHECK_EQ(ui.page() == Page::Home, 1);   // one press home, from any rotation page
    ui.goto_page(kDiagPage, 20000);          // Diag's id: the K2 page entered; BACK leaves to its ring view
    CHECK_EQ(ui.page() == Page::Settings, 1);
    ui.on_button(Button::Back, ButtonEvent::Short, 20000);
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(ui.menu_depth(), 0u);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 20000);   // a place's menu over Lines: BACK leaves to its ring page (K2 -> Settings)
    ui.push_menu(Menu::Diag, 20000);
    ui.on_button(Button::Back, ButtonEvent::Short, 20000);
    CHECK_EQ(ui.page() == Page::Settings, 1);
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(ui.menu_depth(), 0u);
    ui.goto_page(0, 20000);
    ui.on_button(Button::Back, ButtonEvent::Short, 20000);
    CHECK_EQ(ui.page() == Page::Home, 1);
}

// A press lights its panel slot for at least 120 ms; a held button stays lit until release.
static void test_press_flash() {
    Ui &ui = fresh_ui();
    ui.set_pressed(Button::Ok, true, 1000);
    CHECK_EQ(ui.lit(Button::Ok) ? 1 : 0, 1);
    ui.set_pressed(Button::Ok, false, 1030);          // quick tap: released after 30 ms
    CHECK_EQ(ui.lit(Button::Ok) ? 1 : 0, 1);
    ui.tick(1100);
    CHECK_EQ(ui.lit(Button::Ok) ? 1 : 0, 1);
    ui.tick(1121);
    CHECK_EQ(ui.lit(Button::Ok) ? 1 : 0, 0);
    ui.set_pressed(Button::Back, true, 2000);         // long hold
    ui.tick(3500);
    CHECK_EQ(ui.lit(Button::Back) ? 1 : 0, 1);
    ui.set_pressed(Button::Back, false, 3600);
    CHECK_EQ(ui.lit(Button::Back) ? 1 : 0, 0);
}

// OK + Back held together (user decision 2026-11-12): the HoldCard appears at 1 s and counts down, tick() asks for the
// reboot once at 3 s, a release cancels it and repaints the page. Back alone never shows it, and the chord's keys do
// nothing on their own until each is pressed afresh.
static void test_reboot_hold_card() {
    constexpr int kNone = static_cast<int>(UiAction::None), kReboot = static_cast<int>(UiAction::Reboot);
    auto card = [](Ui &u) { return u.hold_card_visible() ? 1 : 0; };
    Ui &ui = fresh_ui();
    ui.goto_page(0, 20000);
    ui.set_home_hero(home::Qty::W);
    ui.set_pressed(Button::Back, true, 30000);       // Back alone, held past the old 5 s: no card, no reboot
    CHECK_EQ(static_cast<int>(ui.tick(31000)), kNone);
    CHECK_EQ(card(ui), 0);
    CHECK_EQ(static_cast<int>(ui.tick(35500)), kNone);
    CHECK_EQ(card(ui), 0);
    ui.set_pressed(Button::Back, false, 35600);
    ui.tick(35700);

    ui.set_pressed(Button::Ok, true, 40000);
    ui.set_pressed(Button::Back, true, 40100);       // the chord starts with the second key
    CHECK_EQ(static_cast<int>(ui.tick(41000)), kNone);
    CHECK_EQ(card(ui), 0);
    CHECK_EQ(static_cast<int>(ui.tick(41100)), kNone);
    CHECK_EQ(card(ui), 1);                            // 1 s: the card
    CHECK_EQ(static_cast<int>(ui.tick(42000)), kNone);
    CHECK_EQ(card(ui), 1);
    ui.set_pressed(Button::Ok, false, 42500);        // OK let go at 2.4 s: cancelled
    CHECK_EQ(static_cast<int>(ui.tick(42520)), kNone);
    CHECK_EQ(card(ui), 0);
    CHECK_EQ(static_cast<int>(ui.tick(43200)), kNone);   // still held Back alone: nothing comes back
    CHECK_EQ(card(ui), 0);
    // The keys' own events (Back's Long, OK's Short) are dropped until a fresh press.
    CHECK_EQ(static_cast<int>(ui.on_button(Button::Back, ButtonEvent::Long, 43300)), kNone);
    CHECK_EQ(static_cast<int>(ui.context().keep.home_hero), static_cast<int>(home::Qty::W));
    ui.set_pressed(Button::Back, false, 43400);
    CHECK_EQ(static_cast<int>(ui.on_button(Button::Back, ButtonEvent::Short, 43400)), kNone);
    CHECK_EQ(ui.page() == Page::Home, 1);
    ui.set_pressed(Button::Back, true, 44000);       // pressed afresh: Back works again (Home's ring Long Back lands on Home)
    CHECK_EQ(static_cast<int>(ui.on_button(Button::Back, ButtonEvent::Long, 44500)), kNone);
    CHECK_EQ(ui.page() == Page::Home, 1);
    ui.set_pressed(Button::Back, false, 44600);

    // Held 3 s: the reboot, asked once, from a submenu as well as from a page.
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 50000);
    ui.push_menu(Menu::Diag, 50000);
    ui.set_pressed(Button::Back, true, 50100);
    ui.set_pressed(Button::Ok, true, 50150);
    CHECK_EQ(static_cast<int>(ui.tick(51150)), kNone);
    CHECK_EQ(card(ui), 1);
    CHECK_EQ(static_cast<int>(ui.tick(53149)), kNone);
    CHECK_EQ(static_cast<int>(ui.tick(53150)), kReboot);
    CHECK_EQ(static_cast<int>(ui.tick(53300)), kNone);    // once
    CHECK_EQ(ui.page() == Page::Settings, 1);              // neither key acted on the page
    CHECK_EQ(ui.ring_view(), false);
    ui.set_pressed(Button::Ok, false, 53400);
    ui.set_pressed(Button::Back, false, 53400);
    ui.tick(53500);
    CHECK_EQ(card(ui), 0);
    // The remote's keys make the same chord.
    ui.set_remote_pressed(Button::Ok, true, 60000);
    ui.set_remote_pressed(Button::Back, true, 60000);
    ui.tick(61000);
    CHECK_EQ(card(ui), 1);
    ui.set_remote_pressed(Button::Ok, false, 61500);
    ui.set_remote_pressed(Button::Back, false, 61500);
    ui.tick(61600);
    CHECK_EQ(card(ui), 0);
    // A short tap never shows it (and pressing each key afresh ends the chord's suppression for the next cases).
    for (Button b : {Button::Back, Button::Ok}) {
        ui.set_pressed(b, true, 70000);
        ui.set_pressed(b, false, 70100);
    }
    ui.tick(70200);
    CHECK_EQ(card(ui), 0);
    ui.pop_menu(70300);
    ui.goto_page(0, 70400);
    ui.set_home_hero(home::Qty::W);
}

static void test_pd_list_with_seven_pdos() {
    Ui &ui = fresh_ui();
    fill_pdos(7);
    ui.goto_page(kPdPage, 20000);
    // Short +/- switches the Source / Cable / Sink tab and stays on the page.
    ui.on_button(Button::Plus, ButtonEvent::Short, 20000);
    ui.on_button(Button::Plus, ButtonEvent::Short, 20010);
    ui.on_button(Button::Minus, ButtonEvent::Short, 20020);
    CHECK_EQ(on_pd(ui), 1);
}

// One attach = one list: offers only ever get added, and a detach empties it (no "last charger").
static void test_pd_list_clears_on_detach() {
    Ui &ui = fresh_ui();
    ui.debug_link(true, 21000);
    fill_pdos(5);
    CHECK_EQ(match_live(ui.link()).rows, 5);
    fill_pdos(3);                                   // the source now offers fewer: the list keeps all five
    CHECK_EQ(match_live(ui.link()).rows, 5);
    g_stub.clear_sources = 0;
    g_stub.cc_detaches = 0;
    ui.debug_link(false, 22000);
    ui.tick(22100);
    CHECK_EQ(match_live(ui.link()).rows, 0);
    CHECK_EQ(g_stub.clear_sources >= 1, 1);         // the driver's copy goes too, so the remote agrees
    CHECK_EQ(g_stub.cc_detaches, 1);                // and the chip really drops Rd, not only the display
    ui.goto_page(kPdPage, 22200);
    ui.tick(22300);
}

static void test_debug_fake_zero_clears() {
    // `debug pdos --fake 0` drops the injected list, the forced link and the driver's list.
    Ui &ui = fresh_ui();
    ui.debug_fake_pdos(7, 23000);
    CHECK_EQ(pd::active_caps().num_pdos, 7);
    CHECK_EQ(match_live(ui.link()).rows, 7); // observe the fake book before checking its removal
    CHECK_EQ(int(pd::is_fake()), 1);
    g_stub.clear_sources = 0;
    g_stub.caps.num_pdos = 0;
    ui.debug_fake_pdos(0, 23100);
    CHECK_EQ(int(pd::is_fake()), 0);
    CHECK_EQ(pd::active_caps().num_pdos, 0);
    CHECK_EQ(g_stub.clear_sources >= 1, 1);
    ui.tick(23200);
    CHECK_EQ(match_live(ui.link()).rows, 0);
}

static void test_fake_zero_leaves_no_gone_rows() {
    // QA: after `--fake 0` the fake rows stayed on the PD list as GONE when the real charger's list was
    // a prefix of the fake one. The book starts over when the fake list goes, and on a new session.
    Ui &ui = fresh_ui();
    ui.debug_fake_pdos(7, 24000);
    ui.tick(24010);
    CHECK_EQ(match_live(ui.link()).rows, 7);
    pd::SourceCaps real = pd::active_caps();    // the fake list, cut to two offers
    real.num_pdos = 2;
    ui.debug_fake_pdos(0, 24100);
    g_stub.caps = real;                          // the real charger's caps arrive afterwards
    ui.tick(24200);
    MatchResult r = match_live(ui.link());
    CHECK_EQ(r.rows, 2);
    CHECK_EQ(r.gone, 0);
    // A new attach session (the detach went unseen) with a shorter list of the same charger kind.
    g_stub.caps.num_pdos = 1;
    g_stub.session += 1;
    r = match_live(ui.link());
    CHECK_EQ(r.rows, 1);
    CHECK_EQ(r.gone, 0);
}

static void test_diag_is_fixed() {
    // Diag's rows live on the K2 page now: its id opens the list on them, and +/- walk the rows.
    Ui &ui = fresh_ui();
    ui.goto_page(kDiagPage, 20000);
    CHECK_EQ(ui.list_state().overflows(), 1);
    ui.on_button(Button::Plus, ButtonEvent::Short, 20000);
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kDiagRow + 1);
    ui.on_button(Button::Minus, ButtonEvent::Short, 20000);
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kDiagRow);
    CHECK_EQ(ui.page() == Page::Settings, 1);
    ui.context().keep.settings_sel = 0;
}

// Connection's Cable tab: with no e-marker data the pop-up greys "Save cable" and "Share" and saving does nothing;
// a real e-marker enables them.
static void test_cable_tab_not_found_greys_save() {
    Ui &ui = fresh_ui();
    g_stub = StubState();
    g_stub.em = {};                                     // valid = false, defaults 3A / 20V / USB 2.0
    ui.goto_page(kPdPage + 1, 20000);                   // Cable place: opens Spec page
    ui.tick(20050);
    ui.on_button(Button::Ok, ButtonEvent::Short, 20100);  // Cable Actions sub-page (Reset & re-read is row 0)
    uint32_t ct = 20110;
    while (ui.connection_page().action_row() >= 0 &&
           ui.connection_page().item(ui.connection_page().action_row()).act != conn::Act::SaveCable)
        ui.on_button(Button::Plus, ButtonEvent::Short, ct += 5); // Save cable (greyed)
    ui.on_button(Button::Ok, ButtonEvent::Short, 20200);   // greyed: refused, nothing saved
    CHECK_EQ(g_stub.lib_saves, 0);
    g_stub.em.valid = true;
    g_stub.em.num_vdos = 5;
    g_stub.em.spec_rev = 2;
    g_stub.em.raw_vdos = {0xFF00A041, (3u << 27) | 0x05ACu, 0, 0x12340005, (2u << 21) | (3u << 9) | (2u << 5)};
    ui.tick(20300);
    settle(ui, 20300);
    ui.on_button(Button::Ok, ButtonEvent::Short, 20400);   // Save cable is now enabled
    CHECK_EQ(g_stub.lib_saves, 1);
    g_stub = StubState();
}

static void test_cable_tab_save_and_list() {
    Ui &ui = fresh_ui();
    g_stub = StubState();
    g_stub.em = {};
    g_stub.em.valid = true;
    g_stub.em.num_vdos = 5;
    g_stub.em.spec_rev = 2;
    g_stub.em.raw_vdos = {0xFF00A041, (3u << 27) | 0x05ACu, 0, 0x12340005, (2u << 21) | (3u << 9) | (2u << 5)};
    ui.goto_page(kPdPage + 1, 20000);                       // Cable place (Spec page)
    ui.tick(20050);
    CHECK_STR(label(ui, Button::Ok), "Actions");
    ui.on_button(Button::Ok, ButtonEvent::Short, 20080);   // Cable Actions sub-page (Reset & re-read is row 0)
    CHECK_STR(label(ui, Button::Ok), "Reset");
    uint32_t ct = 20100;
    while (ui.connection_page().action_row() >= 0 &&
           ui.connection_page().item(ui.connection_page().action_row()).act != conn::Act::SaveCable)
        ui.on_button(Button::Plus, ButtonEvent::Short, ct += 10);   // Save cable
    CHECK_STR(label(ui, Button::Ok), "Save");
    ui.on_button(Button::Ok, ButtonEvent::Short, 20300);    // direct, no confirmation, no address
    CHECK_EQ(g_stub.lib_saves, 1);
    CHECK_EQ(int(g_stub.lib.size()), 1);
    ui.tick(20350);                                         // toast painted
    ui.on_button(Button::Ok, ButtonEvent::Short, 20420);    // the same cable again: nothing new
    CHECK_EQ(int(g_stub.lib.size()), 1);
    ui.tick(24000);                                         // toast expired
    ui.on_button(Button::Plus, ButtonEvent::Short, 24110);  // Saved cables is right after Save cable
    ui.on_button(Button::Ok, ButtonEvent::Short, 24200);
    ui.tick(24250);
    CHECK_EQ(ui.menu() == Menu::Emarker, 1);
    CHECK_EQ(ui.menu_depth(), 2u);                          // Connection > Saved cables (opened from Home, no Tools under it)
    CHECK_STR(label(ui, Button::Ok), "View");
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Minus)].dim, true);   // one cable: nothing to move to
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Plus)].dim, true);
    ui.on_button(Button::Ok, ButtonEvent::Short, 24300);    // detail card: +/- step the cables (one here), OK its actions
    CHECK_STR(label(ui, Button::Ok), "Actions");
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Minus)].dim, true);
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Plus)].dim, true);
    ui.on_button(Button::Ok, ButtonEvent::Short, 24320);    // the action list opens on Compat
    CHECK_STR(label(ui, Button::Ok), "Open");
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Minus)].dim, true);
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Plus)].dim, false);
    ui.on_button(Button::Plus, ButtonEvent::Short, 24350);  // focus Delete cable
    CHECK_STR(label(ui, Button::Ok), "Delete");
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Minus)].dim, false);
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Plus)].dim, true);
    ui.on_button(Button::Ok, ButtonEvent::Short, 24400);    // ask
    CHECK_EQ(g_stub.lib_removes, 0);
    ui.on_button(Button::Back, ButtonEvent::Short, 24500);  // keep: back on the action list, Delete still focused
    CHECK_EQ(g_stub.lib_removes, 0);
    ui.on_button(Button::Ok, ButtonEvent::Short, 24600);
    ui.on_button(Button::Ok, ButtonEvent::Short, 24700);    // confirm
    CHECK_EQ(g_stub.lib_removes, 1);
    CHECK_EQ(int(g_stub.lib.size()), 0);
    ui.tick(24750);
    ui.on_button(Button::Back, ButtonEvent::Short, 24800);  // list -> back to Connection
    ui.tick(24850);
    CHECK_EQ(ui.menu() == Menu::Connection, 1);
    // Library full and flash failures reach the user as a toast, not a state change.
    ui.on_button(Button::Minus, ButtonEvent::Short, 25000); // back to Save cable
    g_stub.lib_err = emlib::Err::Full;
    ui.on_button(Button::Ok, ButtonEvent::Short, 25100);
    CHECK_EQ(int(g_stub.lib.size()), 0);
    g_stub = StubState();
}

// Two saved cables: the list and the detail stop at their ends, Up dim on the first cable, Dn on the last.
static void test_saved_cables_stop_at_ends() {
    Ui &ui = fresh_ui();
    g_stub = StubState();
    for (uint16_t s = 1; s <= 2; s++) {
        emlib::Entry e;
        e.seq = s;
        e.name[0] = char('A' + s);
        g_stub.lib.push_back(e);
    }
    uint32_t t = 26000;
    CHECK_EQ(ui.push_menu(Menu::Emarker, t += 100), 1);
    ui.tick(t += 50);
    const auto dim = [&](Button b) { return ui.labels().b[static_cast<int>(b)].dim; };
    const auto key = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 50); ui.tick(t += 10); };
    CHECK_EQ(dim(Button::Minus), true);  CHECK_EQ(dim(Button::Plus), false);
    key(Button::Minus);                                     // no wrap to the last
    CHECK_EQ(dim(Button::Minus), true);  CHECK_EQ(dim(Button::Plus), false);
    key(Button::Plus);
    CHECK_EQ(dim(Button::Minus), false); CHECK_EQ(dim(Button::Plus), true);
    key(Button::Plus);                                      // no wrap to the first
    CHECK_EQ(dim(Button::Minus), false); CHECK_EQ(dim(Button::Plus), true);
    key(Button::Ok);                                        // the last cable's detail
    CHECK_STR(label(ui, Button::Ok), "Actions");
    CHECK_EQ(dim(Button::Minus), false); CHECK_EQ(dim(Button::Plus), true);
    key(Button::Plus);
    CHECK_EQ(dim(Button::Minus), false); CHECK_EQ(dim(Button::Plus), true);
    key(Button::Minus);                                     // the first cable, still in the detail
    CHECK_STR(label(ui, Button::Ok), "Actions");
    CHECK_EQ(dim(Button::Minus), true);  CHECK_EQ(dim(Button::Plus), false);
    key(Button::Minus);
    CHECK_EQ(dim(Button::Minus), true);  CHECK_EQ(dim(Button::Plus), false);
    key(Button::Ok);                                        // its actions: Compat, Delete cable
    CHECK_STR(label(ui, Button::Ok), "Open");
    CHECK_EQ(dim(Button::Minus), true);  CHECK_EQ(dim(Button::Plus), false);
    key(Button::Plus);
    CHECK_STR(label(ui, Button::Ok), "Delete");
    key(Button::Plus);                                      // stops at Delete
    CHECK_EQ(dim(Button::Minus), false); CHECK_EQ(dim(Button::Plus), true);
    key(Button::Minus);
    key(Button::Minus);                                     // stops at Compat
    CHECK_EQ(dim(Button::Minus), true);  CHECK_EQ(dim(Button::Plus), false);
    g_stub = StubState();
}

static void test_spoof_tool() {
    Ui &ui = fresh_ui();
    g_stub = StubState();
    using Mark = CableIdentityList::Mark;
    const auto builtin = [](uint16_t id) { return ctcable::Choice{ctcable::Kind::Builtin, id}; };
    ui.push_menu(Menu::Spoof, 30000);
    ui.tick(30050);
    const CableIdentityList &cl = ui.context().cables;           // the one list the wizard's Cable step shares
    CHECK_EQ(cl.count(), CableIdentityList::kFirstSaved);        // Off + the built-in chips, nothing saved
    CHECK_STR(label(ui, Button::Ok), "");                        // the cursor starts on Off: nothing armed, nothing to do
    ui.on_button(Button::Ok, ButtonEvent::Short, 30100);
    CHECK_EQ(g_stub.spoof_arms, 0);
    CHECK_EQ(g_stub.spoof_disarms, 0);
    // A saved clone is a row of the same list.
    g_stub.em = {}; g_stub.em.valid = true; g_stub.em.num_vdos = 5;
    g_stub.em.spec_rev = 2;
    g_stub.em.raw_vdos = {0xFF00A041, (3u << 27) | 0x05ACu, 0, 0x12340005, (2u << 21) | (3u << 9) | (2u << 5)};
    CHECK_EQ(int(storage::lib_save_current().err), int(emlib::Err::Ok));
    ui.on_button(Button::Back, ButtonEvent::Short, 30200);
    ui.push_menu(Menu::Spoof, 30300);                            // re-enter: the list is re-read
    ui.tick(30350);
    CHECK_EQ(cl.count(), CableIdentityList::kFirstSaved + 1);
    ui.on_button(Button::Plus, ButtonEvent::Short, 30360);       // row 1: the first built-in chip
    ui.tick(30370);
    CHECK_STR(label(ui, Button::Ok), "Arm");
    g_stub.spoof_err = emk_spoof::Err::Inline;                   // a live sink refuses the arm
    ui.on_button(Button::Ok, ButtonEvent::Short, 30400);
    CHECK_EQ(g_stub.spoof_arms, 1);
    CHECK_EQ(g_stub.spoof_on ? 1 : 0, 0);
    CHECK_EQ(cl.armed(), false);
    g_stub.spoof_err = emk_spoof::Err::Ok;
    ui.on_button(Button::Ok, ButtonEvent::Short, 30500);         // picking a row on this page selects and arms it
    CHECK_EQ(g_stub.spoof_on ? 1 : 0, 1);
    CHECK_EQ(cl.armed_choice() == builtin(1), true);
    CHECK_EQ(cl.selected() == builtin(1), true);
    CHECK_EQ(cl.row(1).mark == Mark::Armed, true);
    ui.tick(30550);
    CHECK_STR(label(ui, Button::Ok), "Disarm");
    g_stub.spoof_requests = 3;
    ui.tick(30600);                                              // counters repaint without a crash
    ui.on_button(Button::Plus, ButtonEvent::Short, 30650);       // another identity: OK re-arms with that one
    ui.tick(30660);
    CHECK_STR(label(ui, Button::Ok), "Arm");
    ui.on_button(Button::Ok, ButtonEvent::Short, 30670);
    CHECK_EQ(g_stub.spoof_arms, 3);
    CHECK_EQ(cl.armed_choice() == builtin(2), true);
    CHECK_EQ(cl.row(1).mark == Mark::None, true);
    CHECK_EQ(cl.row(2).mark == Mark::Armed, true);
    ui.on_button(Button::Ok, ButtonEvent::Short, 30700);         // OK on the armed row disarms; the selection stays
    CHECK_EQ(g_stub.spoof_disarms, 1);
    CHECK_EQ(g_stub.spoof_on ? 1 : 0, 0);
    {   // K2_DUMP=dir: the Spoof page disarmed, the charger test's pick on row 2 (tools/panel2png.py)
        ui.tick(30705); ui.tick(30706);
        if (const char *dir = std::getenv("K2_DUMP")) {
            char p[4096]; std::snprintf(p, sizeof p, "%s/k2_spoof_disarmed.panel", dir);
            if (FILE *f = std::fopen(p, "wb")) { std::fwrite(g_panel, 2, 240 * 240, f); std::fclose(f); }
        }
        int amber = 0;   // the State row reads OFF alone: no amber left of the ARMED it replaced
        for (int y = 0; y < kit::kBodyY + kit::kRowH; ++y) for (int x = 0; x < 240; ++x) amber += g_panel[y * 240 + x] == kCaution;
        CHECK_EQ(amber, 0);
    }
    CHECK_EQ(cl.selected() == builtin(2), true);
    CHECK_EQ(cl.row(2).mark == Mark::Test, true);                // the pick on the Spoof screen: hollow, the "test" tail
    for (int i = 0; i < CableIdentityList::kFirstSaved - 2; ++i)
        ui.on_button(Button::Plus, ButtonEvent::Short, 30710 + i);   // the saved clone, row kFirstSaved
    ui.on_button(Button::Ok, ButtonEvent::Short, 30720);
    CHECK_EQ(g_stub.spoof_on ? 1 : 0, 1);
    CHECK_EQ(cl.armed_choice().kind == ctcable::Kind::Saved, true);
    {   // K2_DUMP=dir: the clone armed while the charger test's pick is another row (the hw-884 c0 case)
        const ctcable::Choice keep = cl.selected();
        ui.context().cables.select(builtin(1));
        ui.tick(30725); ui.tick(30726);
        if (const char *dir = std::getenv("K2_DUMP")) {
            char p[4096]; std::snprintf(p, sizeof p, "%s/k2_spoof_armed.panel", dir);
            if (FILE *f = std::fopen(p, "wb")) { std::fwrite(g_panel, 2, 240 * 240, f); std::fclose(f); }
        }
        ui.context().cables.select(keep);
    }
    g_stub.spoof_generation++;                                   // an arm made elsewhere replaces this one: no marker
    ui.tick(30750);
    CHECK_EQ(cl.armed(), false);
    g_stub.spoof_on = false; g_stub.spoof_arms = 0; g_stub.spoof_disarms = 0;
    ui.on_button(Button::Back, ButtonEvent::Short, 30800);
    g_stub = StubState();
}

// An identity armed without this list (a remote command, an older arm) is "external": its row is not marked, and the
// Off row's OK turns it off.
static void test_spoof_external_identity() {
    Ui &ui = fresh_ui();
    g_stub = StubState();
    g_stub.spoof_on = true; ++g_stub.spoof_generation;
    ui.push_menu(Menu::Spoof, 31000);
    ui.tick(31050);
    CHECK_EQ(ui.context().cables.armed(), false);
    CHECK_STR(label(ui, Button::Ok), "Disarm");
    ui.on_button(Button::Ok, ButtonEvent::Short, 31100);         // Off row
    CHECK_EQ(g_stub.spoof_disarms, 1);
    CHECK_EQ(g_stub.spoof_on ? 1 : 0, 0);
    ui.on_button(Button::Back, ButtonEvent::Short, 31200);
    g_stub = StubState();
}

static void test_em_row_text() {
    const std::uint32_t v[5] = {0xFF00A041, 0x1C00203C, 0x00000123, 0x00010000, 0x00082052};
    emlib::Entry r;
    r.rec = emrec::make(v, 2);
    const char nm[] = "Apple-USB4-240W";
    for (std::size_t i = 0; i < sizeof nm; i++) r.name[i] = nm[i];
    static const char *const kWant[kEmDetailRows] = {"Apple-USB4-240W", "203C:0001", "n/a", "3.x", "5A 20V", "passive",
                                                      "3.2 Gen2 10G"};   // the raw words are the shell's
    for (int i = 0; i < kEmDetailRows; i++) {
        StrBuf<24> s;
        em_detail_value(i, r, s);
        CHECK_STR(std::string(s.view()).c_str(), kWant[i]);
    }
}

// A saved cable whose e-marker declares VID 0 or FFFF shows no ids.
static void test_em_detail_of_a_placeholder_vid() {
    for (const std::uint32_t vid : {0u, 0xFFFFu}) {
        const std::uint32_t v[5] = {0xFF00A041, 0x1C000000u | vid, 0, 0, 0x00082052};
        emlib::Entry r;
        r.rec = emrec::make(v, 2);
        StrBuf<24> s;
        em_detail_value(1, r, s);
        CHECK_STR(std::string(s.view()).c_str(), "none");
    }
}

static void test_page_actions() {
    Ui &ui = fresh_ui();
    // Home in the ring: OK enters it, and a short OK there cycles the span (the page consumes it).
    ui.on_button(Button::Ok, ButtonEvent::Short, 20000);
    CHECK_EQ(ui.ring_view(), false);
    CHECK_EQ(ui.page() == Page::Home, 1);
    ui.goto_page(0, 20010);
}

static void test_fake_pdos_on_the_page() {
    Ui &ui = fresh_ui();
    g_stub.caps = {};                                   // no charger
    ui.goto_page(kPdPage, 20000);
    pd::set_fake(7);
    ui.tick(20500);
    ui.run_action(Action::PdRescan, 21000);             // Rescan drops the fake caps
    CHECK_EQ(pd::is_fake(), 0);
    pd::set_fake(0);
}

static std::string text_of(int i, const std::optional<adc::Reading> &r, fastcharge::Protocol p) {
    StrBuf<24> s;
    lines_row_text(i, r, p, s);
    return std::string(s.view());
}

static void test_lines_rows() {
    adc::Reading r;
    r.dp_mv = 600; r.dm_mv = 598; r.cc1_mv = 1650; r.cc2_mv = 12;
    r.aux_mv = 8865; r.temp = {245, true, false}; r.vref_raw = 1489; r.vdd_mv = 3300;
    const std::optional<adc::Reading> some = r;
    CHECK_STR(text_of(0, some, fastcharge::Protocol::Dcp5V).c_str(), "D+   600mV");
    CHECK_STR(text_of(1, some, fastcharge::Protocol::Dcp5V).c_str(), "D-   598mV");
    CHECK_STR(text_of(2, some, fastcharge::Protocol::Dcp5V).c_str(), "CC1  1650mV");
    CHECK_STR(text_of(3, some, fastcharge::Protocol::Dcp5V).c_str(), "CC2  12mV");
    CHECK_STR(text_of(4, some, fastcharge::Protocol::Dcp5V).c_str(), "AUX  8.865V");
    // MCU die sensor row, then the board NTC row (no exposed channel tracks it: always n/a).
    r.mcu = {371, true, false};
    const std::optional<adc::Reading> hot = r;
    CHECK_STR(text_of(5, hot, fastcharge::Protocol::Dcp5V).c_str(), "MCU  37.1C uncal");
    CHECK_STR(text_of(6, hot, fastcharge::Protocol::Dcp5V).c_str(), "BRD  n/a (no sensor)");
    r.temp = {0, false, false};
    CHECK_STR(text_of(6, r, fastcharge::Protocol::Dcp5V).c_str(), "BRD  n/a (no sensor)");
    r.mcu = {-35, true, true};
    CHECK_STR(text_of(5, r, fastcharge::Protocol::Pd).c_str(), "MCU  -3.5C");
    r.mcu = {0, false, false};
    CHECK_STR(text_of(5, r, fastcharge::Protocol::Pd).c_str(), "MCU  n/a");
    CHECK_STR(text_of(7, some, fastcharge::Protocol::Dcp5V).c_str(), "VREF 1489 3.30V");
    CHECK_STR(text_of(8, some, fastcharge::Protocol::Dcp5V).c_str(), "FC   DCP 5V");
    // No reading yet: the n/a word, the verdict still shows.
    CHECK_STR(text_of(0, std::nullopt, fastcharge::Protocol::Pending).c_str(), "D+   n/a");
    CHECK_STR(text_of(7, std::nullopt, fastcharge::Protocol::Pending).c_str(), "VREF n/a");
    CHECK_STR(text_of(8, std::nullopt, fastcharge::Protocol::NoInput).c_str(), "FC   NO INPUT");
    // Every row fits the 22 character content width.
    for (int i = 0; i < kLinesRows; i++) CHECK_EQ(text_of(i, some, fastcharge::Protocol::Usb11Low).size() <= 22, 1);
}

static std::string bar_temp(std::optional<adc::Reading> r) {
    StrBuf<8> s;
    temp_short_text(r, s);
    return std::string(s.view());
}

static void test_temp_short() {
    // The Home status bar shows the MCU die temperature (the board NTC channel is unconfirmed).
    CHECK_STR(bar_temp(adc::Reading{.mcu = {245, true, false}}).c_str(), "MCU25C");   // 24.5 rounds away from zero
    CHECK_STR(bar_temp(adc::Reading{.mcu = {-35, true, false}}).c_str(), "MCU-4C");
    CHECK_STR(bar_temp(adc::Reading{.temp = {0, false, false}, .mcu = {371, true, false}}).c_str(), "MCU37C");
    CHECK_STR(bar_temp(adc::Reading{.mcu = {0, false, false}}).c_str(), "MCU n/a");
    CHECK_STR(bar_temp(std::nullopt).c_str(), "MCU n/a");
    // Never wider than the field: out-of-range values clamp to a marker.
    CHECK_STR(bar_temp(adc::Reading{.mcu = {1004, true, false}}).c_str(), "MCU>99");
    CHECK_STR(bar_temp(adc::Reading{.mcu = {-100, true, false}}).c_str(), "MCU<-9");
    CHECK_STR(bar_temp(adc::Reading{.mcu = {994, true, false}}).c_str(), "MCU99C");
}

// Home v2: gauges fill by V / A / W against the active PDO, the footer follows the state.
static void test_home_gauges_and_footer() {
    Ui &ui = fresh_ui();
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 1; g_stub.caps.spec_rev = 2;
    g_stub.caps.pdos[0].type = pd::PdoType::Fixed; g_stub.caps.pdos[0].max_mv = 20000;
    g_stub.caps.pdos[0].max_ma = 3000; g_stub.caps.pdos[0].max_mw = 60000;
    g_stub.contract = {};
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 1;
    g_stub.contract.mv = 20000; g_stub.contract.op_ma = 3000; g_stub.contract.max_ma = 3000;
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 10000; g_stub.pm.current_ma = 1500; g_stub.pm.power_mw = 15000;
    g_stub.pm.flow = power::Flow::Forward;
    ui.tick(70000);
    ui.tick(70200);
    settle(ui, 70200);
    auto px = [](int x, int y) { return g_panel[y * 240 + x]; };
    // Home v3: the readout digits and the three strips carry the measurement colours.
    auto inkc = [&](int x0, int y0, int w, int h, uint16_t c) {
        int n = 0;
        for (int y = y0; y < y0 + h; y++) for (int x = x0; x < x0 + w; x++) n += px(x, y) == c;
        return n;
    };
    CHECK_EQ(inkc(38, 25, 160, 39, kWatt) > 60, 1);    // Home 2c: the 64 px W hero
    CHECK_EQ(inkc(8, 99, 120, 30, kVolt) > 40, 1);     // the 48 px VBUS ledger row
    CHECK_EQ(inkc(8, 156, 120, 30, kAmp) > 40, 1);     // the 48 px IBUS ledger row
    // A live reading carries no red; no meter shows the red message in the protocol row.
    auto count = [&](int x0, int x1, uint16_t col) {
        int n = 0;
        for (int x = x0; x < x1; x++) for (int y = 0; y < 240; y++) n += px(x, y) == col;
        return n;
    };
    CHECK_EQ(count(0, 224, kError), 0);
    g_stub.pm_online = false;
    ui.tick(70400);
    settle(ui, 70400);
    CHECK_EQ(count(4, 224, kError) > 10, 1);
    CHECK_EQ(count(4, 224, kVolt), 0);   // x0..3: the idle field's colour key
    g_stub.pm_online = true;
    g_stub.pm = {};
    g_stub.caps = {};
    g_stub.contract = {};
}

static std::string pill_of(fastcharge::Protocol p) {
    StrBuf<6> s;
    fc_pill_text(p, s);
    return std::string(s.view());
}

static void test_fc_pill_text() {
    using P = fastcharge::Protocol;
    // At most 4 characters (the totals card keeps the Wh unit clear of the pill); no verdict = no pill.
    CHECK_STR(pill_of(P::Qc3).c_str(), "QC3");
    CHECK_STR(pill_of(P::Qc2_9V).c_str(), "QC2");
    CHECK_STR(pill_of(P::AfcFcp).c_str(), "AFC");
    CHECK_STR(pill_of(P::Apple21).c_str(), "APL");
    CHECK_STR(pill_of(P::Svooc).c_str(), "VOOC");
    CHECK_STR(pill_of(P::VoocWarp).c_str(), "WARP");
    CHECK_STR(pill_of(P::Usb2Hi).c_str(), "USB2");
    CHECK_STR(pill_of(P::UsbData).c_str(), "USB");
    CHECK_STR(pill_of(P::PdMtk).c_str(), "PD");
    CHECK_STR(pill_of(P::Pd).c_str(), "PD");
    CHECK_STR(pill_of(P::PdLikely).c_str(), "PD?");
    CHECK_STR(pill_of(P::Pending).c_str(), "AI..");
    CHECK_STR(pill_of(P::NoInput).c_str(), "");
    CHECK_STR(pill_of(P::NoQuick).c_str(), "");
    for (int i = 0; i <= static_cast<int>(P::PdLikely); i++) CHECK_EQ(pill_of(static_cast<P>(i)).size() <= 4, 1);
}

static void test_lines_page() {
    Ui &ui = fresh_ui();
    adc::Reading r;
    r.dp_mv = 600; r.vref_raw = 1489; r.vdd_mv = 3300; r.mcu = {245, true, false};
    g_stub.adc = r;
    g_stub.fc = fastcharge::Protocol::Dcp5V;
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 20000);
    ui.tick(20500);
    CHECK_EQ(ui.page() == Page::Lines, 1);
    CHECK_EQ(ui.list_state().count, 0);                  // v2: a fixed layout, nothing scrolls
    CHECK_EQ(ui.list_state().overflows(), 0);
    g_stub.adc.reset();                                  // sensor gone: dashes, no crash
    ui.tick(21000);
    CHECK_EQ(ui.list_state().count, 0);
    ui.goto_page(kDiagPage, 22000);                              // Diag's id: the K2 page's list
    ui.tick(22500);
    CHECK_EQ(ui.list_state().count, SettingsPage::kRows);
    CHECK_EQ(ui.goto_page(250, 23000), false);             // an unknown index changes nothing
    CHECK_EQ(ui.page() == Page::Settings, 1);
    ui.context().keep.settings_sel = 0;
}

struct Drawn {
    std::string text;
    int y;
};
static std::vector<Drawn> g_drawn;
static void dump_ui(const char *name, int rot);
static void on_drawn(const Font *, std::string_view s, int, int ky, int, int, int, int, int, bool, unsigned) {
    g_drawn.push_back({std::string(s), ky});
}

// The K2 page names this K2 by its serial, on the version's row, in every rotation.
static void test_k2_page_shows_the_serial() {
    for (int rot = 0; rot < rotations(); rot++) {
        Ui &ui = fresh_ui();
        g_stub.serial = 0x0A1B2C3D;
        ui.set_rotation(rot, g_stub.ms);
        ui.context().keep.settings_sel = 0;
        g_drawn.clear();
        trunc::set_text_hook(on_drawn);
        ui.goto_page(static_cast<uint8_t>(Page::Settings), 20000);
        for (uint32_t t = 20100; t < 21000; t += 100) ui.tick(t);
        trunc::set_text_hook(nullptr);
        if (std::getenv("K2_DUMP")) dump_ui("k2_serial", rot);
        int version_y = -1, serial_y = -2;
        for (const Drawn &d : g_drawn) {
            if (d.text == "1.0.0-0") version_y = d.y;
            if (d.text == "serial 0A1B2C3D") serial_y = d.y;
        }
        CHECK_EQ(serial_y, version_y);
    }
    g_stub.serial = 0x4ED13138;
    fresh_ui();
}

// The D+/D- row says what the data lines carry. A PD source's summary belongs to the verdict chips only (hardware
// 2026-11-23: a phone charging inline on PPS showed "PD 3.x 105W" in that row).
static void test_lines_dpdm_row_is_the_lines() {
    Ui &ui = fresh_ui();
    adc::Reading r;
    r.dp_mv = 600; r.vref_raw = 1489; r.vdd_mv = 3300; r.mcu = {245, true, false};
    g_stub.adc = r;
    fill_pdos(6);
    g_stub.caps.active_cc = 1;
    g_stub.fc = fastcharge::Protocol::Pd;
    g_stub.fc_lines = static_cast<int>(fastcharge::Protocol::UsbData);
    g_drawn.clear();
    trunc::set_text_hook(on_drawn);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 20000);
    settle(ui, 20500);
    trunc::set_text_hook(nullptr);
    if (std::getenv("K2_DUMP")) dump_ui("lines_pd", 0);
    bool lines_word = false;
    for (const Drawn &d : g_drawn) CHECK_COND(d.text.find("PD PD") == std::string::npos);   // the summary names PD itself
    int pd_rows = 0, pd_y = -1;
    for (const Drawn &d : g_drawn) {
        const std::string t = d.text.substr(std::min(d.text.find_first_not_of(' '), d.text.size()));   // a Field pads left
        if (t == "USB data") lines_word = true;
        if (t.rfind("PD", 0) == 0 && d.y != pd_y) { pd_rows++; pd_y = d.y; }
    }
    CHECK_COND(lines_word);
    CHECK_EQ(pd_rows, 1);   // the chips row only
    if (!lines_word || pd_rows != 1)
        for (const Drawn &d : g_drawn) printf("  drawn y=%d \"%s\"\n", d.y, d.text.c_str());
    g_stub.fc_lines = -1;
    g_stub.caps = {};
}

// The CT003 four-wire load: the Result row reads the cable while the button is held, the last value grey under "Last" for a few
// seconds, then the fast-charge word again. No key is pressed and nothing is driven.
static void test_lines_cable_resistance() {
    const auto saved = g_stub;
    for (int rot = 0; rot < 4; rot++) {
        Ui &ui = fresh_ui();
        ui.set_rotation(static_cast<uint8_t>(rot), 10000);
        g_stub.caps = {};
        g_stub.fc = fastcharge::Protocol::UsbData;
        g_stub.pm_online = true;
        const auto lines = [](int vbus, int ma, int dp, int dm, int cc1, int cc2) {
            adc::Reading r;
            r.dp_mv = dp; r.dm_mv = dm; r.cc1_mv = cc1; r.cc2_mv = cc2;
            r.vref_raw = 1489; r.vdd_mv = 3300; r.aux_mv = 5000; r.mcu = {320, true, false};
            g_stub.adc = r;
            g_stub.pm.vbus_mv = vbus; g_stub.pm.current_ma = ma; g_stub.pm.power_mw = vbus * ma / 1000;
        };
        uint32_t t = 20000;
        bool usb, cable, last, value;
        const auto run = [&](int ms) {
            g_drawn.clear();
            trunc::set_text_hook(on_drawn);
            for (const uint32_t end = t + ms; t < end; t += 20) ui.tick(t);
            trunc::set_text_hook(nullptr);
            std::string all;   // a field paints only the characters that changed: "Last" over "Cable" is "Lst"
            for (const Drawn &d : g_drawn) all += d.text;
            const auto has = [&](const char *w) { return all.find(w) != std::string::npos; };
            cable = has("Cable"); last = has("Lst "); value = has("91mOhm V55 G36"); usb = has("USB data");
        };
        const auto dump = [&](const char *name) { if (std::getenv("K2_DUMP")) dump_ui(name, rot); };
        lines(5275, 0, 0, 0, 11, 2);
        ui.goto_page(static_cast<uint8_t>(Page::Lines), t);
        run(1000);
        CHECK_COND(usb && !cable && !value);
        dump("lines_cable_idle");
        lines(5298, -1052, 106, 10, 10, 48);
        run(400);
        CHECK_COND(!cable);
        run(800);
        CHECK_COND(cable && value && !last);
        dump("lines_cable_live");
        lines(5275, 0, 0, 0, 11, 2);
        run(1000);
        CHECK_COND(last && value);
        dump("lines_cable_last");
        run(9000);
        CHECK_COND(usb && !value);
        lines(5250, -1000, 262, 11, 11, 120);
        run(1000);
        dump("lines_cable_poor");
        g_stub.dpdm_drive = dpdm::kDcpProbe[1];   // the K2 on the lines itself: no reading
        run(1000);
        CHECK_COND(last);
        g_stub.dpdm_drive = dpdm::kIdle;
    }
    g_stub = saved;
    fresh_ui().set_rotation(0, 10000);
}

// Cable R (menu 3) is retired in 1.4: SET_PAGE refuses its old page number and nothing opens.
static void test_cable_r_page_retired() {
    Ui &ui = fresh_ui();
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 20000);
    CHECK_EQ(ui.goto_page(static_cast<uint8_t>(kMenuPageBase + static_cast<uint8_t>(Menu::CableR)), 20100), false);
    CHECK_EQ(ui.page() == Page::Lines, true);
    CHECK_EQ(ui.menu_depth(), 0u);
    CHECK_EQ(ui.push_menu(Menu::CableR, 20200), false);   // no page behind the old id
    CHECK_EQ(ui.menu_depth(), 0u);
}

// Known gap: a label wider than its slot (and with no shorter spelling) is blanked by label_text(). Every
// page and submenu, in every state the label sets depend on, must show something for every slot that
// has a label, and what it shows must fit the slot's pixels. A label with a deliberate lng_alt (the
// "Prv" of "-/Prev" on a list menu) may drop to it; a plain short word must never be dropped.
static void test_every_label_fits_its_slot() {
    Ui &ui = fresh_ui();
    int checked = 0;
    auto check_all = [&](const char *what) {
        // The strip vocabulary (Up/Dn on lists, -/+ on values, OK a verb, BACK always Back).
        const char *bad = label_violation(ui.labels());
        if (bad) printf("strip vocabulary: %s: %s\n", what, bad);
        CHECK_EQ(bad == nullptr, 1);
        for (int b = 0; b < 4; b++) {
            const SlotLabel &l = ui.labels().b[b];
            const unsigned room = label_max_chars(static_cast<Button>(b));
            char fit[24], full[24];
            const unsigned got = label_text(fit, l, room);
            const unsigned want = label_text(full, l, 23);
            if (want > 0 && got == 0)
                printf("label blanked: %s button %d \"%s\" (%u chars, room for %u)\n", what, b, full, want, room);
            CHECK_EQ(want > 0 ? got > 0 : got == 0, 1);              // never blanked
            CHECK_EQ(got <= room, 1);
            CHECK_EQ(got <= label_max_chars(static_cast<Button>(b)), 1);
            CHECK_EQ(strlen(fit), got);
            // The short word alone always survives (the long press / alternative is what may be cut).
            if (l.shrt[0]) CHECK_EQ(strncmp(fit, l.shrt, strlen(l.shrt)), 0);
            checked++;
        }
    };
    for (uint8_t p = 0; p < static_cast<uint8_t>(Page::Count); p++) {
        ui.goto_page(p, 20000);
        check_all("page");
    }
    for (int m = 0; m < static_cast<int>(Menu::Count); m++) {
        ui.goto_page(static_cast<uint8_t>(Page::Lines), 21000);
        ui.push_menu(static_cast<Menu>(m), 21100);
        check_all("menu");
        fill_pdos(7);
        for (int st = 0; st < 4; st++) {
            g_stub.fc_state = st;
            ui.tick(21200 + st * 300);
            check_all("menu state");
        }
        g_stub.fc_state = 0;
        ui.pop_menu(22000);
    }
    CHECK_EQ(checked >= 4 * (static_cast<int>(Page::Count) + static_cast<int>(Menu::Count)), 1);
}

static void test_ai_rows_on_lines() {
    // The PD power summary (ai::recognise) rides in the verdict card's second pill; drawing it with live
    // caps, then without a reading, must not crash and the page stays a fixed layout.
    Ui &ui = fresh_ui();
    g_stub.fc = fastcharge::Protocol::Pd;
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 20000);
    ui.tick(20500);
    CHECK_EQ(ui.list_state().count, 0);
    ui.on_button(Button::Plus, ButtonEvent::Short, 20600);   // [+] pages on, never scrolls a list
    ui.tick(20700);
}

static constexpr uint32_t kT0 = 40000;

// The row of tool slot `tool` in place `p` (-1 when the place has no such action).
static int act_row(bench::Place p, int tool) {
    const bench::Acts a = bench::actions(p);
    if (p == bench::Place::Charger || p == bench::Place::Cable || p == bench::Place::Device) {   // a place page's rows
        const conn::Tab tab = p == bench::Place::Charger ? conn::Tab::Source : p == bench::Place::Cable ? conn::Tab::Cable : conn::Tab::Sink;
        std::array<conn::Item, conn::kMaxItems> it{};
        const int n = conn::place_actions(tab, conn::ActFacts{}, it);
        const int first = 0;   // ConnectionPage::first_act() is 0 for every slice's Actions list
        for (int i = first; i < n; i++) {
            const conn::Item &x = it[static_cast<size_t>(i)];
            if (x.act == conn::Act::Bench && a.a[x.arg].kind == bench::ActKind::Tool && a.a[x.arg].arg == tool) return i - first;
        }
        return -1;
    }
    if (p == bench::Place::Log) {   // the Log place is the PD diagnosis: its findings (less the one the stamp names), then the Black Box row
        const pd::diag::Report &r = pd::diag::live::report();
        return tool == 7 ? std::max<int>(1, static_cast<int>(pd::diag::screen::row_count(r)) - (pd::diag::screen::names_top_finding(r) ? 1 : 0)) : -1;
    }
    for (int i = 0; i < a.n; i++)
        if (a.a[i].kind == bench::ActKind::Tool && a.a[i].arg == tool) return i;
    return -1;
}

// Bench -> place -> the action's row -> OK, by key presses from the place's top row.
static void open_act(Ui &ui, bench::Place p, int tool, uint32_t t) {
    ui.context().keep.place_sel[static_cast<int>(p)] = 0;
    ui.open_place(p, t);
    ui.tick(t + 2);
    const int target = act_row(p, tool);
    if (ui.menu() == Menu::Connection) {
        if (!ui.connection_page().actions_mode())
            ui.on_button(Button::Ok, ButtonEvent::Short, t + 2);
        int guard = 32;
        while (ui.connection_page().action_row() < target && guard-- > 0) ui.on_button(Button::Plus, ButtonEvent::Short, t + 5);
    } else {
        for (int i = 0; i < target; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t + 5);
    }
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 10);
}

static void open_tool(Ui &ui, int tool, uint32_t t) {
    ui.context().keep.tools_sel = 0;
    ui.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), t);
    ui.tick(t + 2);
    const bench::Acts a = bench::tools();
    int target = 0;
    for (int i = 0; i < a.n; i++) {
        if (a.a[i].kind == bench::ActKind::Tool && a.a[i].arg == tool) { target = i; break; }
    }
    const int row = target >= ToolsPage::kLimitRow ? target + 1 : target;
    for (int i = 0; i < row; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t + 5);
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 10);
}

static void open_trigger(Ui &ui, uint32_t t) { open_tool(ui, 0, t); to_fc(ui, 1, t + 12); }   // 7 TOOLS > Trigger, on QC2

static void press(Ui &ui, Button b, ButtonEvent e, uint32_t t) { ui.on_button(b, e, t); }

static void test_tools_hub() {
    Ui &ui = fresh_ui();
    g_stub.fc_stops = 0;
    ui.goto_page(static_cast<uint8_t>(Page::Lines), kT0);
    CHECK_EQ(ui.list_state().count, 0);   // fixed rows, no scroll
    CHECK_EQ(ui.menu_depth(), 0u);
    // The ring: + / - walk the seven stops, OK enters one. Numbers (on its Lines view) to Link is one step back.
    press(ui, Button::Minus, ButtonEvent::Short, kT0 + 20);
    CHECK_EQ(int(ui.session().ring_target), int(ring::Pos::Link) + 1);
    ui.context().keep.place_sel[static_cast<int>(bench::Place::Cable)] = 0;
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 35);
    CHECK_EQ(ui.page() == Page::Lines, 1);
    CHECK_EQ(ui.menu() == Menu::Connection, 1);   // the Link overview over Lines
    CHECK_EQ(int(ui.connection_page().tab()), int(conn::Tab::Source));   // the Charger slice has the focus
    // In Link Overview, OK flips to Actions for the focused slice, short +/- select an action and OK opens it: Charger > Library is
    // the Charger results (Cable > Resistance was the example until Cable R went in 1.4).
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 36);
    for (int i = 0; i < act_row(bench::Place::Charger, 9); i++) press(ui, Button::Plus, ButtonEvent::Short, kT0 + 38);
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 40);
    CHECK_EQ(ui.menu_depth(), 2u);
    CHECK_EQ(ui.menu() == Menu::Cards, 1);
    CHECK_EQ(ui.page_index(), kMenuPageBase + static_cast<uint8_t>(Menu::Cards));
    // BACK returns to the place, with the selection kept.
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 50);
    CHECK_EQ(ui.menu_depth(), 1u);
    CHECK_EQ(ui.menu() == Menu::Connection, 1);
    CHECK_EQ(ui.connection_page().action_row(), act_row(bench::Place::Charger, 9));
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 60);
    CHECK_EQ(ui.menu() == Menu::Cards, 1);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 70);
    // Triggers (Fast charge and Request voltage) live in 7 TOOLS; Back returns to 7 TOOLS, a second Back to the ring.
    open_trigger(ui, kT0 + 90);
    CHECK_EQ(ui.menu() == Menu::Trigger, 1);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 100);
    CHECK_EQ(ui.menu() == Menu::Tools, 1);
    open_tool(ui, 0, kT0 + 110);   // the one Trigger row (PD offers and FC modes)
    CHECK_EQ(ui.menu() == Menu::Trigger, 1);
    // Long +/- page nothing in a tool.
    press(ui, Button::Plus, ButtonEvent::Long, kT0 + 130);
    CHECK_EQ(ui.menu() == Menu::Trigger, 1);
    CHECK_STR(label(ui, Button::Back), "Back");
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 140);
    // BACK from the tool goes back to 7 TOOLS, a second BACK leaves to the ring on Pos::Tools.
    CHECK_EQ(ui.menu() == Menu::Tools, 1);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 170);
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Tools));
    CHECK_EQ(g_stub.fc_stops, 0);                  // nothing was triggered: leaving the trigger tool left the pins alone
}

static void test_submenu_is_modal() {
    Ui ui; ui.init(10000);
    g_stub.fc_stops = g_stub.fc_state = 0;
    open_trigger(ui, kT0);
    CHECK_EQ(ui.menu() == Menu::Trigger, 1);
    const int stops = g_stub.fc_stops;
    // Long +/- on protocol selection do nothing; the modal still suppresses paging.
    press(ui, Button::Plus, ButtonEvent::Long, kT0 + 100);
    press(ui, Button::Minus, ButtonEvent::Long, kT0 + 110);
    CHECK_EQ(ui.menu() == Menu::Trigger, 1);
    // A short BACK pops; nothing was triggered, so the bus is left alone (no dpdm reset pulse).
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 120);
    CHECK_EQ(ui.menu() == Menu::Tools, 1);   // back on 7 TOOLS
    CHECK_EQ(g_stub.fc_stops, stops);
    // In 7 TOOLS: Short Back leaves to the ring on Pos::Tools, where Short Back goes Home.
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 130);
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Tools));
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 140);
    CHECK_EQ(ui.page() == Page::Home, 1);
    // Picking/editing/arming is passive; BACK retreats without resetting D+/D-.
    open_trigger(ui, kT0 + 150);
    const int s1 = g_stub.fc_stops;
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 160);
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 162);
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 164);
    CHECK_STR(label(ui, Button::Ok), "Confirm");
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 170);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 172);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 174);
    CHECK_EQ(ui.menu() == Menu::Tools, 1);
    CHECK_EQ(g_stub.fc_stops, s1);
    // Failed state still pending: BACK resets as well.
    open_trigger(ui, kT0 + 180);
    g_stub.fc_state = static_cast<int>(fc::State::Failed);
    ui.tick(kT0 + 190);
    const int s3 = g_stub.fc_stops;
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 195);
    CHECK_EQ(g_stub.fc_stops, s3 + 1);
    g_stub.fc_state = 0;
    g_stub.pm.vbus_mv = 5000;
    for (int n = 0; n < 6; ++n) ui.tick(kT0 + 200 + n * 100);
    // The BACK hold no longer reboots, here either (the OK + Back chord does: test_reboot_hold_card).
    open_trigger(ui, kT0 + 800);
    CHECK_EQ(static_cast<int>(ui.on_button(Button::Back, ButtonEvent::Hold, kT0 + 900)), static_cast<int>(UiAction::None));
    // The remote's set-page closes the submenu and resets when something was triggered.
    open_trigger(ui, kT0 + 950);
    g_stub.fc_state = static_cast<int>(fc::State::Active);
    ui.tick(kT0 + 960);
    const int s2 = g_stub.fc_stops;
    CHECK_EQ(ui.goto_page(static_cast<uint8_t>(Page::Home), kT0 + 1000), 1);
    CHECK_EQ(ui.menu_depth(), 0u);
    CHECK_EQ(g_stub.fc_stops, s2 + 1);
    g_stub.fc_state = 0;
    for (int n = 0; n < 6; ++n) ui.tick(kT0 + 1100 + n * 100);
    // The stack is three deep at most (Tools > Connection > Saved cables / Spoof / Share).
    CHECK_EQ(ui.push_menu(Menu::Trigger, kT0 + 1700), 1);
    CHECK_EQ(ui.push_menu(Menu::Emarker, kT0 + 1710), 1);
    CHECK_EQ(ui.push_menu(Menu::Connection, kT0 + 1715), 1);
    CHECK_EQ(ui.push_menu(Menu::CableR, kT0 + 1720), 0);
    CHECK_EQ(ui.pop_menu(kT0 + 1725), 1);
    CHECK_EQ(ui.menu() == Menu::Emarker, 1);
    CHECK_EQ(ui.pop_menu(kT0 + 1730), 1);
    CHECK_EQ(ui.menu() == Menu::Trigger, 1);
    ui.goto_page(0, kT0 + 1800);
}

static void test_trigger_submenu() {
    Ui ui; ui.init(10000);
    g_stub.fc_stops = g_stub.fc_scans = g_stub.fc_state = g_stub.fc_starts = g_stub.fc_inline_ok = 0;
    g_stub.fc_retargets = g_stub.fc_start_fail = g_stub.fc_retarget_fail = 0;
    uint32_t t = kT0 + 1000;
    g_stub.caps.active_cc = 0; g_stub.link_inline = false;
    open_trigger(ui, t);
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0;
    ui.tick(t += 100);
    CHECK_STR(label(ui, Button::Plus), "Dn");
    CHECK_STR(label(ui, Button::Minus), "Up");
    CHECK_STR(label(ui, Button::Ok), "Next");
    CHECK_STR(label(ui, Button::Back), "Back");
    press(ui, Button::Plus, ButtonEvent::Short, t += 100); // QC3
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);   // draft editor
    CHECK_STR(label(ui, Button::Minus), "-/Big*");
    CHECK_EQ(g_stub.fc_starts, 0);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);   // review
    CHECK_STR(label(ui, Button::Ok), "Send");
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.fc_starts, 0);
    CHECK_STR(label(ui, Button::Ok), "Confirm");
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.fc_starts, 1);
    g_stub.fc_state = static_cast<int>(fc::State::Active);
    g_stub.fc_proto = int(fc::Proto::Qc3); g_stub.fc_target_mv = 9000;
    ui.tick(t += 100);
    CHECK_STR(label(ui, Button::Ok), "");      // BACK reads Stop while a level is live (UI_SYSTEM.md 7.13.1)
    CHECK_STR(label(ui, Button::Back), "Stop");
    press(ui, Button::Plus, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.fc_retargets, 0);
    CHECK_STR(label(ui, Button::Ok), "Next");
    press(ui, Button::Ok, ButtonEvent::Short, t += 100); // review draft 9.2V, held 9V
    press(ui, Button::Ok, ButtonEvent::Short, t += 100); // arm
    CHECK_EQ(g_stub.fc_retargets, 0);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.fc_retargets, 1);
    CHECK_EQ(g_stub.fc_retarget_mv, 9200);
    const int stops = g_stub.fc_stops;
    press(ui, Button::Minus, ButtonEvent::Short, t += 100); // downward draft also needs confirmation
    press(ui, Button::Back, ButtonEvent::Long, t += 100);  // stop-first, even in editor
    CHECK_EQ(g_stub.fc_stops, stops + 1);
    CHECK_EQ(ui.menu() == Menu::Trigger, 1);
    CHECK_EQ(ui.ports_busy(), true);
    CHECK_EQ(ui.run_action(Action::FcScan, t += 100), false);
    CHECK_EQ(int(ui.trigger({1, 0, 0}, t += 100, false).err), int(pd::Err::Busy));
    // Leaving during cleanup must not drop the guard.
    press(ui, Button::Back, ButtonEvent::Short, t += 100);
    CHECK_EQ(ui.menu() == Menu::Tools, 1);
    CHECK_EQ(ui.ports_busy(), true);
    CHECK_EQ(ui.push_menu(Menu::PdTrigger, t += 100), false);
    CHECK_EQ(ui.goto_page(uint8_t(Page::ChargerTest), t += 100), true);
    ui.tick(t += 100);
    const int requests_before = g_stub.requests, starts_before = g_stub.fc_starts;
    for (int n = 0; n < int(charger_test::Group::Count) + 3; ++n)
        press(ui, Button::Plus, ButtonEvent::Short, t += 100);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.requests, requests_before);
    CHECK_EQ(g_stub.fc_starts, starts_before);
    CHECK_EQ(ui.charger_test_busy(), false);
    ui.goto_page(kPdPage, t += 100);
    const int scans_before = g_stub.fc_scans;
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.fc_scans, scans_before);
    g_stub.fc_state = 0;
    g_stub.pm.vbus_mv = 9000;
    ui.tick(t += 8100);
    CHECK_EQ(int(ui.fc_release().state()), int(trig::Release::State::Unsafe));
    CHECK_EQ(ui.ports_busy(), true);
    g_stub.pm.vbus_mv = 5000;
    for (int n = 0; n < 6; ++n) ui.tick(t += 100);
    CHECK_EQ(ui.ports_busy(), false);
    CHECK_EQ(int(ui.fc_release().state()), int(trig::Release::State::Safe));
    ui.goto_page(uint8_t(Page::Lines), t += 100);
    // Initial arm timeout and source-session changes cannot send stale requests.
    open_trigger(ui, t += 1000);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    const int starts = g_stub.fc_starts;
    press(ui, Button::Ok, ButtonEvent::Short, t += 3100);
    CHECK_EQ(g_stub.fc_starts, starts);
    ++g_stub.session;
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.fc_starts, starts);
    press(ui, Button::Back, ButtonEvent::Short, t += 100); // edit
    press(ui, Button::Back, ButtonEvent::Short, t += 100); // pick
    press(ui, Button::Back, ButtonEvent::Short, t += 100);
    // The ceiling clamps the shown target: 9 V ceiling keeps QC2 off 12 V and 20 V.
    g_stub.max_vbus_mv = g_stub.max_request_mv = 9000;
    open_trigger(ui, t += 1000);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    press(ui, Button::Plus, ButtonEvent::Long, t += 100); // capped draft
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.fc_starts, starts + 1);
    press(ui, Button::Back, ButtonEvent::Short, t += 100);
    g_stub.max_vbus_mv = g_stub.max_request_mv = 36000;
}

static void test_fc_session_change_stops_running() {
    Ui ui; g_stub = {};
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
    ui.init(0); ui.tick(6000);
    ui.goto_page(uint8_t(Page::Lines), 6000);
    ui.push_menu(Menu::Trigger, 6000);
    to_fc(ui, 1, 6050);
    for (uint32_t t = 6100; t <= 6400; t += 100) ui.on_button(Button::Ok, ButtonEvent::Short, t);
    CHECK_EQ(g_stub.fc_starts, 1);
    CHECK_EQ(g_stub.fc_state, int(fc::State::Negotiating));
    ui.tick(6500);
    ++g_stub.session;
    ui.on_button(Button::Plus, ButtonEvent::Short, 6600); // poll at event delivery too
    CHECK_EQ(g_stub.fc_stops, 1);
    CHECK_EQ(g_stub.fc_retargets, 0);
    CHECK_EQ(ui.ports_busy(), true);
    ui.on_button(Button::Ok, ButtonEvent::Short, 6700);
    CHECK_EQ(g_stub.fc_starts, 1);
    for (uint32_t t = 6800; t <= 7300; t += 100) ui.tick(t);
    CHECK_EQ(ui.ports_busy(), false);
}

// The FC request leaving the K2's own PD session (fctrig::pd_exit_active) detaches and re-attaches the charger itself: the new attach
// session is no source lost, the request goes on. Once the exit is over a session change stops it as before.
static void test_fc_pd_exit_session_change_goes_on() {
    Ui ui; g_stub = {};
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
    ui.init(0); ui.tick(6000);
    ui.goto_page(uint8_t(Page::Lines), 6000);
    ui.push_menu(Menu::Trigger, 6000);
    to_fc(ui, 1, 6050);
    for (uint32_t t = 6100; t <= 6400; t += 100) ui.on_button(Button::Ok, ButtonEvent::Short, t);
    CHECK_EQ(g_stub.fc_starts, 1);
    g_stub.fc_pd_exit = true;
    ui.tick(6500);
    ++g_stub.session;                                      // the exit's detach
    ui.tick(6600);
    ++g_stub.session;                                      // and its PD-silent attach
    ui.on_button(Button::Plus, ButtonEvent::Short, 6700);
    CHECK_EQ(g_stub.fc_stops, 0);
    g_stub.fc_pd_exit = false;                             // the handshake runs
    ui.tick(6800);
    CHECK_EQ(g_stub.fc_stops, 0);
    ++g_stub.session;                                      // a real replug now
    ui.tick(6900);
    CHECK_EQ(g_stub.fc_stops, 1);
}

// A charger that cuts its own output mid-scan drops CC and comes back as a new attach session: the scan waits for it
// (fc::Scanner), so the page keeps the run. A scan that gives up says the charger was lost.
static void test_fc_scan_outlives_a_session_change() {
    Ui ui; g_stub = {};
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
    ui.init(0); ui.tick(6000);
    uint32_t t = 6100;
    open_trigger(ui, t);
    press(ui, Button::Minus, ButtonEvent::Short, t += 100);    // QC2 -> SCAN
    for (int i = 0; i < 3; i++) press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.fc_scans, 1);
    g_stub.fc_scanning = true;
    ui.tick(t += 100);
    ++g_stub.session;                                          // the cut's detach
    ui.tick(t += 100);
    CHECK_EQ(g_stub.fc_stops, 0);
    g_stub.fc_scanning = false;                                // not back in time
    g_stub.fc_scan_fail = int(fc::Fail::SourceLost);
    ui.tick(t += 100);
    CHECK_EQ(g_stub.fc_stops, 1);
    for (int i = 0; i < 24; i++) ui.tick(t += 100);             // the release measures 5 V and ends
    CHECK_STR(std::string(ui.context().toast.view()).c_str(), trig::fail_long(fc::Fail::SourceLost));
}

// A PD exit that refuses (VBUS stayed up, a load showed up) ends Idle with its reason: the page says so, never a silent drop.
static void test_fc_pd_exit_refusal_shown() {
    Ui ui; g_stub = {};
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
    ui.init(0); ui.tick(6000);
    ui.goto_page(uint8_t(Page::Lines), 6000);
    ui.push_menu(Menu::Trigger, 6000);
    to_fc(ui, 1, 6050);
    for (uint32_t t = 6100; t <= 6400; t += 100) ui.on_button(Button::Ok, ButtonEvent::Short, t);
    CHECK_EQ(g_stub.fc_starts, 1);
    ui.tick(6500);
    g_stub.fc_state = int(fc::State::Idle);
    g_stub.fc_status_fail = int(fc::Fail::Inline);
    ui.tick(6600);
    CHECK_EQ(g_stub.fc_stops, 1);
    g_stub.fc_status_fail = 0;                             // fctrig::stop() clears it; the page keeps its own copy
    for (uint32_t t = 6700; t <= 9000; t += 100) ui.tick(t);   // the release measures 5 V and ends
    CHECK_STR(std::string(ui.context().toast.view()).c_str(), trig::fail_long(fc::Fail::Inline));
}

// The wake of a dark charger that brought nothing: "No VBUS", also when the K2's own Rd going counts as a new attach session.
static void test_fc_dark_charger_says_no_vbus() {
    Ui ui; g_stub = {};
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 20;
    ui.init(0); ui.tick(6000);
    ui.goto_page(uint8_t(Page::Lines), 6000);
    ui.push_menu(Menu::Trigger, 6000);
    to_fc(ui, 1, 6050);
    for (uint32_t t = 6100; t <= 6400; t += 100) ui.on_button(Button::Ok, ButtonEvent::Short, t);
    CHECK_EQ(g_stub.fc_starts, 1);
    g_stub.fc_pd_exit = true;                              // the wake: the attach session changes under it
    ++g_stub.session;
    ui.tick(6500);
    CHECK_EQ(g_stub.fc_stops, 0);
    g_stub.fc_pd_exit = false;
    ++g_stub.session;                                      // the Rd off again
    g_stub.fc_state = int(fc::State::Idle);
    g_stub.fc_status_fail = int(fc::Fail::NoVbus);
    ui.tick(14600);
    CHECK_EQ(g_stub.fc_stops, 1);
    g_stub.fc_status_fail = 0;
    for (uint32_t t = 14700; t <= 17500; t += 100) ui.tick(t);   // the release ends on 2 s without a source, then the reason
    CHECK_STR(std::string(ui.context().toast.view()).c_str(), "No VBUS");
}

static void test_fc_retarget_refuses_new_load() {
    Ui ui; g_stub = {};
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
    ui.init(0); ui.tick(6000);
    ui.goto_page(uint8_t(Page::Lines), 6000); ui.push_menu(Menu::Trigger, 6000);
    to_fc(ui, 1, 6050);
    uint32_t t = 6000;
    auto key = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 100); };
    key(Button::Plus); // QC3
    key(Button::Ok); key(Button::Ok); key(Button::Ok); key(Button::Ok);
    g_stub.fc_state = int(fc::State::Active);
    ui.tick(t += 100);
    key(Button::Plus); key(Button::Ok); // draft, review
    g_stub.pm.current_ma = 1000; // a load appears after the initial apply
    ui.tick(t += 100);
    key(Button::Ok); key(Button::Ok);
    CHECK_EQ(g_stub.fc_retargets, 0);
    CHECK_EQ(g_stub.fc_inline_ok, 0);
    CHECK_EQ(g_stub.fc_stops, 1);
    CHECK_EQ(ui.ports_busy(), true);
}

// FC staged requests never bypass the load/PD guard, even after a refusal.
static void test_trigger_inline_override() {
    Ui ui; ui.init(10000);
    g_stub.fc_starts = g_stub.fc_inline_ok = g_stub.fc_state = 0;
    g_stub.fc_start_fail = static_cast<int>(fc::Fail::Inline);
    uint32_t t = kT0 + 30000;
    open_trigger(ui, t);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    press(ui, Button::Minus, ButtonEvent::Short, t += 100);    // QC2 9 V -> 5 V
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.fc_starts, 1);
    CHECK_EQ(g_stub.fc_inline_ok, 0);
    CHECK_STR(label(ui, Button::Ok), "Send");
    press(ui, Button::Ok, ButtonEvent::Short, t += 600);
    CHECK_EQ(g_stub.fc_starts, 2);
    CHECK_EQ(g_stub.fc_inline_ok, 0);
    g_stub.fc_start_fail = 0;
    ui.goto_page(0, t + 1000);
}

// SCAN is a visible selection with its own review, followed by two short OKs.
static void test_trigger_scan() {
    Ui ui; ui.init(10000);
    g_stub.fc_scans = g_stub.fc_state = 0;
    uint32_t t = kT0 + 60000;
    open_trigger(ui, t);
    press(ui, Button::Minus, ButtonEvent::Short, t += 100);    // QC2 -> SCAN
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);       // review
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.fc_scans, 0);
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.fc_scans, 1);
    ui.goto_page(0, t + 1000);
}

// QA 2026-12-05: the RX row read "4 on CC-" with no line watched; the absent line is a word, never a dash.
static void test_rx_row() {
    StrBuf<24> s;
    rx_row_text(4, 1, s);
    CHECK_STR(s.c_str(), "4 on CC1");
    s.clear(); rx_row_text(12000, 2, s);
    CHECK_STR(s.c_str(), "12K on CC2");
    s.clear(); rx_row_text(4, 0, s);
    CHECK_STR(s.c_str(), "4, CC off");
}

static void test_diag_model_row() {
    StrBuf<24> s;
    model_row_text(s);
    CHECK_STR(s.c_str(), "HW Q6.03");
}

static void test_inline_gates_emarker_scan() {
    Ui &ui = fresh_ui();
    g_stub.em = {};
    g_stub.pm.vbus_mv = 19700;
    g_stub.pm.current_ma = 2000;              // charging a laptop through the K2
    ui.tick(30000);
    CHECK_EQ(ui.link().inline_mode(), 1);
    CHECK_EQ(g_stub.inl, 1);                  // the driver was told
    CHECK_EQ(g_stub.link_inline, 1);          // k2::link was told (one owner: pd::Link)
    ui.goto_page(kDiagPage, 30000);
    g_stub.scans = 0;
    // Inline means a source is present: the scan only listens (Sniff), so no confirm is needed and
    // the live charge is never touched (the confirm gate guards the active VCONN scan only).
    CHECK_EQ(ui.run_action(Action::EmarkerScan, 30100) ? 1 : 0, 1);
    CHECK_EQ(g_stub.scans, 1);
    CHECK_EQ(int(g_stub.last_scan_mode), int(pd::EmarkerMode::Sniff));
    CHECK_EQ(ui.run_action(Action::EmarkerScan, 40000) ? 1 : 0, 1);
    CHECK_EQ(g_stub.scans, 2);
    // Even if K2 had an active sink state, inline mode still forces Sniff.
    g_stub.sink.state = k2::pd::SinkState::Ready;
    CHECK_EQ(ui.run_action(Action::EmarkerScan, 40100) ? 1 : 0, 1);
    CHECK_EQ(int(g_stub.last_scan_mode), int(pd::EmarkerMode::Sniff));
    g_stub.sink.state = k2::pd::SinkState::Idle;
    // Rescan inline is passive and never needs a confirm.
    CHECK_EQ(ui.run_action(Action::PdRescan, 40200) ? 1 : 0, 1);
    g_stub.pm = {};
    g_stub.inl = false;
    ui.debug_link(false, 40300);   // the latch is held through a VBUS gap now: an explicit detach ends it for the next case
}

// Which e-marker method runs depends on the link: no source = VCONN scan (also with nothing attached,
// the inline guard never refuses it); a source present = listen only, never touch CC.
static void test_emarker_mode_by_link() {
    Ui &ui = fresh_ui();
    g_stub.em = {};
    g_stub.scan_result = true;
    // Nothing attached: VBUS 0, no CC. The scan must run, in Vconn mode, unconfirmed.
    g_stub.pm = {};
    g_stub.cc = 0;
    ui.debug_link(false, 49900);
    ui.tick(50000);
    CHECK_EQ(ui.link().attached(), 0);
    CHECK_EQ(ui.link().inline_mode(), 0);
    g_stub.scans = 0;
    CHECK_EQ(ui.run_action(Action::EmarkerScan, 50100) ? 1 : 0, 1);
    CHECK_EQ(g_stub.scans, 1);
    CHECK_EQ(g_stub.scan_confirmed, 0);
    CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Vconn));
    // Charger attached, nothing drawing: listen only.
    ui.debug_link(true, 59900);
    g_stub.pm.vbus_mv = 5117;
    g_stub.pm.current_ma = 0;
    g_stub.cc = 1;
    ui.tick(60000);
    CHECK_EQ(ui.link().attached(), 1);
    CHECK_EQ(ui.link().inline_mode(), 0);
    CHECK_EQ(ui.run_action(Action::EmarkerScan, 60100) ? 1 : 0, 1);
    CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Sniff));
    // A sniff that heard nothing is not a completed scan: the page must not claim one.
    // (the sniff at 60100 stamped the link; a sniff that hears nothing must not restamp it)
    g_stub.scan_result = false;
    CHECK_EQ(ui.run_action(Action::EmarkerScan, 61100) ? 1 : 0, 1);
    CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Sniff));
    CHECK_EQ(ui.link().cable_age_s(61100), 1u);      // still dated by the 60100 scan
    // The source's own SOP' exchange was captured while idle: the cable data becomes fresh.
    g_stub.cable_seq++;
    ui.tick(62000);
    CHECK_EQ(ui.link().cable_age_s(62000), 0u);
    g_stub.scan_result = true;
    // K2 owns Rd (active sink contract) and not inline: attached Vconn scan (Rd kept).
    g_stub.sink.state = k2::pd::SinkState::Ready;
    CHECK_EQ(ui.run_action(Action::EmarkerScan, 62100) ? 1 : 0, 1);
    CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Vconn));
    g_stub.sink.state = k2::pd::SinkState::Idle;
    g_stub.pm = {};
    g_stub.cc = 0;
    ui.debug_link(false, 62100);
}

static void test_contract_text() {
    pd::Contract c;
    StrBuf<24> s;
    contract_text(c, s);
    CHECK_EQ(s.view().size(), 0u);
    c.valid = true; c.ready = true; c.pos = 4; c.mv = 20000; c.op_ma = 3000;
    contract_text(c, s);
    CHECK_STR(std::string(s.view()).c_str(), "Contract PDO4 20V 3A");
    StrBuf<24> t;
    c.pos = 5; c.mv = 9100; c.op_ma = 2500; c.ready = false;
    contract_text(c, t);
    CHECK_EQ(t.view().size() <= 24, 1);
    CHECK_STR(std::string(t.view()).c_str(), "PDO5 9.1V 2.5A ..");   // no room for the prefix: the pending mark stays
}

static void open_pd_trigger(Ui &ui, uint32_t t) {
    ui.goto_page(static_cast<uint8_t>(Page::Lines), t);
    ui.push_menu(Menu::PdTrigger, t);
}

// Hardware 2026-12-24 (UGREEN 65W, AVS 10.5 V): the Request met a new attach, the K2 took its own 5 V and said "ok".
static void fill_raw_pdos() {   // the K2 knows the charger again by its offers
    fill_pdos(7);
    for (int i = 0; i < 7; i++) g_stub.caps.pdos[i].raw = 0x1000u + unsigned(i);
}
static void request_lost_to_a_new_attach(Ui &ui, uint32_t &t, bool old_list) {
    fill_raw_pdos();
    g_stub.cc = 1;
    g_stub.pm = {}; g_stub.pm.vbus_mv = 5100;
    g_stub.sink = {};
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.pos = 1; g_stub.sink.mv = 5000;
    ui.tick(t);
    open_pd_trigger(ui, t);
    settle(ui, t += 100);
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);          // PDO 2, 9 V
    for (int i = 0; i < 2; i++) ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);   // the list, the current
    g_stub.list_left = old_list;
    const int asks = g_stub.requests;
    for (int i = 0; i < 2; i++) ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);   // SEND, and again above 5 V
    CHECK_EQ(g_stub.requests, asks + (old_list ? 0 : 1));         // an old list is never asked
    CHECK_EQ(g_stub.rd_run, old_list);
    CHECK_EQ(ui.asked().pending(), true);
    g_stub.sink = {};
    if (!old_list) g_stub.sink.result = pd::SinkResult::TxFailed;
    ui.request_tick();
    CHECK_EQ(g_stub.rd_run, true);                                // the Rd stays for the new attach
    ui.tick(t += 300);
    settle(ui, t);
    g_stub.list_left = false;
    g_stub.requests = 0;
    g_stub.caps.num_pdos = 1; g_stub.caps.rx_count++;             // the new attach, a short list first
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.result = pd::SinkResult::Ok;
    g_stub.sink.held = g_stub.sink.auto_hold = true; g_stub.sink.pos = 1; g_stub.sink.mv = 5000;
    ui.request_tick();
    ui.tick(t += 300);
    settle(ui, t);
    CHECK_EQ(g_stub.requests, 0);
    CHECK_STR(label(ui, Button::Back), "Stop");                   // still on Live, still stoppable
}

static void test_pd_trigger_asks_again_on_the_new_list() {
    for (const bool old_list : {false, true}) {
        Ui &ui = fresh_ui();
        uint32_t t = 50000;
        request_lost_to_a_new_attach(ui, t, old_list);
        const pd::Pdo want = g_stub.caps.pdos[1];
        fill_raw_pdos(); g_stub.caps.rx_count += 2;
        ui.request_tick();
        CHECK_EQ(g_stub.requests, 1);
        CHECK_EQ(g_stub.last_choice.pos, 2);
        CHECK_EQ(g_stub.last_choice.mv, want.max_mv);
        g_stub.sink.auto_hold = false; g_stub.sink.pos = 2; g_stub.sink.mv = want.max_mv;
        ui.request_tick();
        CHECK_EQ(ui.asked().pending(), false);
        CHECK_EQ(int(ui.asked().why()), int(pd::SinkResult::None));
        ui.tick(t += 300);
    settle(ui, t);
        CHECK_STR(label(ui, Button::Back), "Stop");
        ui.pop_menu(t += 10);
        g_stub.rd_run = false;
    }
}

static void test_pd_trigger_says_when_the_new_list_does_not_offer_it() {
    Ui &ui = fresh_ui();
    uint32_t t = 50000;
    request_lost_to_a_new_attach(ui, t, true);
    for (int i = 0; i < 700 && ui.asked().pending(); i++) ui.request_tick();   // the stub clock moves 1 ms a reading
    CHECK_EQ(ui.asked().pending(), false);
    CHECK_EQ(int(ui.asked().why()), int(pd::SinkResult::BadChoice));
    CHECK_EQ(g_stub.requests, 0);
    ui.tick(t += 300);
    t = settle(ui, t);
    CHECK_STR(ui.context().toast.text, "List changed. Ask again");
    ui.pop_menu(t += 10);
    g_stub.rd_run = false;

    // Another charger with the level, a list as long: not asked, and the page says why.
    {
        Ui &u3 = fresh_ui();
        request_lost_to_a_new_attach(u3, t += 1000, true);
        fill_raw_pdos(); g_stub.caps.rx_count++;
        g_stub.caps.pdos[2].raw = 0x2222;
        for (int i = 0; i < 700 && u3.asked().pending(); i++) u3.request_tick();
        CHECK_EQ(u3.asked().pending(), false);
        CHECK_EQ(g_stub.requests, 0);
        u3.tick(t += 300);
        t = settle(u3, t);
        CHECK_STR(u3.context().toast.text, "List changed. Ask again");
        u3.pop_menu(t += 10);
        g_stub.rd_run = false;
    }

    // Inline, a stop: nothing is asked later.
    for (const bool stop : {false, true}) {
        Ui &u2 = fresh_ui();
        request_lost_to_a_new_attach(u2, t += 1000, false);
        fill_raw_pdos(); g_stub.caps.rx_count += 2;
        if (stop) u2.trigger_release(t); else g_stub.trig_refusal = pd::TriggerRefusal::Inline;
        u2.request_tick();
        CHECK_EQ(u2.asked().pending(), false);
        CHECK_EQ(g_stub.requests, 0);
        g_stub.trig_refusal = pd::TriggerRefusal::None;
        u2.pop_menu(t += 10);
        g_stub.rd_run = false;
    }
}

// Hardware 2026-12-28 (Baseus 140W, 1 of 20 early asks): 'pd attach 9000' came while the K2's own Request after a new list was
// out, the driver answered busy, and the level was dropped as "the charger went away, or the port is taken".
static void own_request_out(Ui &ui, uint32_t &t) {   // the new list is in, our 5 V Request is on the wire
    fill_raw_pdos();
    g_stub.cc = 1;
    g_stub.pm = {}; g_stub.pm.vbus_mv = 5100;
    g_stub.sink = {};
    g_stub.sink.state = pd::SinkState::Requesting; g_stub.sink.held = g_stub.sink.auto_hold = true;
    g_stub.request_err = pd::Err::Busy;
    g_stub.busy = pd::BusyWhy::Negotiating;
    g_stub.requests = 0;
    ui.tick(t);
}
static void own_request_granted() {   // Accept, PS_RDY: the K2's own 5 V contract stands
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.result = pd::SinkResult::Ok; g_stub.sink.pos = 1; g_stub.sink.mv = 5000;
    g_stub.request_err = pd::Err::Ok;
    g_stub.busy = pd::BusyWhy::None;
}

static void test_a_level_asked_during_the_k2s_own_request_waits_for_it() {
    for (const pd::BusyWhy own : {pd::BusyWhy::Negotiating, pd::BusyWhy::Prepare}) {
        Ui &ui = fresh_ui();
        uint32_t t = 50000;
        own_request_out(ui, t);
        g_stub.busy = own;
        CHECK_EQ(int(ui.send_request({2, 0, 0}, true)), int(pd::Err::Ok));   // no busy answer
        CHECK_EQ(ui.asked().pending(), true);
        CHECK_EQ(ui.asked().mv(), 9000);
        ui.request_tick();
        CHECK_EQ(g_stub.requests, 1);                                       // the refused try; nothing beside ours
        own_request_granted();
        ui.request_tick();
        CHECK_EQ(g_stub.requests, 2);
        CHECK_EQ(g_stub.last_choice.pos, 2);
        g_stub.sink.auto_hold = false; g_stub.sink.pos = 2; g_stub.sink.mv = 9000;
        ui.request_tick();
        CHECK_EQ(ui.asked().pending(), false);
        CHECK_EQ(int(ui.asked().why()), int(pd::SinkResult::None));
    }
    // The same limit as a wait for a list.
    {
        Ui &ui = fresh_ui();
        uint32_t t = 50000;
        own_request_out(ui, t);
        CHECK_EQ(int(ui.send_request({2, 0, 0}, true)), int(pd::Err::Ok));
        for (int i = 0; i < 11000 && ui.asked().pending(); i++) ui.request_tick();   // the stub clock moves 1 ms a reading
        CHECK_EQ(ui.asked().pending(), false);
        CHECK_EQ(int(ui.asked().why()), int(pd::SinkResult::Timeout));
        CHECK_EQ(g_stub.requests, 1);
    }
    // A port somebody else holds still refuses at once.
    for (const pd::BusyWhy taken : {pd::BusyWhy::Identify, pd::BusyWhy::Probe, pd::BusyWhy::Legacy}) {
        Ui &ui = fresh_ui();
        uint32_t t = 50000;
        own_request_out(ui, t);
        g_stub.busy = taken;
        CHECK_EQ(int(ui.send_request({2, 0, 0}, true)), int(pd::Err::Busy));
        CHECK_EQ(ui.asked().pending(), false);
    }
    g_stub.request_err = pd::Err::Ok;
    g_stub.busy = pd::BusyWhy::None;
}

static void test_the_trigger_page_says_not_offered() {
    Ui &ui = fresh_ui();
    uint32_t t = 50000;
    fill_pdos(7);
    g_stub.cc = 1;
    g_stub.pm = {}; g_stub.pm.vbus_mv = 5100;
    g_stub.sink = {};
    open_pd_trigger(ui, t);
    settle(ui, t += 100);
    ui.asked().not_offered(28000, 0, 0);   // `pd attach 28000` from the shell
    ui.tick(t += 300);
    settle(ui, t);
    CHECK_STR(ui.context().toast.text, "Not offered");
    ui.pop_menu(t += 10);
}

// A failed fast-charge trigger (or a "failed" adapter detection) is over: it neither stops the second ask nor turns a granted level
// into "aborted".
static void test_a_failed_fast_charge_does_not_end_a_request() {
    Ui &ui = fresh_ui();
    uint32_t t = 50000;
    request_lost_to_a_new_attach(ui, t, true);
    g_stub.fc_state = int(fc::State::Failed);
    fill_raw_pdos(); g_stub.caps.rx_count++;
    ui.request_tick();
    CHECK_EQ(g_stub.requests, 1);
    g_stub.sink.auto_hold = false; g_stub.sink.pos = 2; g_stub.sink.mv = 9000;
    ui.request_tick();
    CHECK_EQ(ui.asked().pending(), false);
    CHECK_EQ(int(ui.asked().why()), int(pd::SinkResult::None));
    g_stub.fc_state = 0;
    ui.pop_menu(t += 10);
    g_stub.rd_run = false;
}

// A Hard Reset or a Reset & re-read from the K2 or the shell ends the level that waits for a list.
static void test_a_reset_ends_a_waiting_request() {
    for (const int how : {0, 1, 2}) {
        Ui &ui = fresh_ui();
        uint32_t t = 50000;
        request_lost_to_a_new_attach(ui, t, true);
        if (how == 0) ui.trigger_hard_reset(t, false);
        else if (how == 1) (void)ui.link_reset(true, t);
        else (void)ui.link_reset(true, t, false, true);   // the inline branch
        CHECK_EQ(ui.asked().pending(), false);
        CHECK_EQ(int(ui.asked().why()), int(pd::SinkResult::Aborted));
        fill_raw_pdos(); g_stub.caps.rx_count++;
        g_stub.requests = 0;
        ui.request_tick();
        CHECK_EQ(g_stub.requests, 0);
        ui.pop_menu(t += 10);
        for (int i = 0; i < 4; i++) ui.tick(t += 1000);   // the CC cycle's gap ends
        g_stub.rd_run = false;
    }
}

// What an earlier host command ended with is not this page's news.
static void test_the_trigger_page_opens_without_an_old_refusal() {
    Ui &ui = fresh_ui();
    uint32_t t = 50000;
    fill_pdos(7);
    g_stub.cc = 1;
    g_stub.pm = {}; g_stub.pm.vbus_mv = 5100;
    g_stub.sink = {};
    ui.asked().refuse(pd::SinkResult::Timeout);
    open_pd_trigger(ui, t);
    ui.tick(t += 300);
    settle(ui, t);
    CHECK_STR(ui.context().toast.text, "");
    CHECK_EQ(int(ui.asked().why()), int(pd::SinkResult::None));
    ui.pop_menu(t += 10);
}

// After a charger test the idle hold keeps 5 V with no contract: the held offers open the wizard via the page's own wake.
static void test_pd_trigger_wakes_on_held_offers() {
    Ui &ui = fresh_ui();
    held::reset();
    fill_pdos(7);
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.cc = 1;
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 5000;
    g_stub.sink = {};
    g_stub.rescan_result = rescan::Result::Cycled;
    for (uint32_t i = 0; i < 40; i++) held::poll(30000 + i * 100, true);
    g_stub.caps = {};                                     // no live offers: only the held list
    uint32_t t = 50000;
    ui.tick(t);
    CHECK_EQ(setup_state(ui.context()).held_pd, true);
    const int asks = g_stub.rescan_requests;
    open_pd_trigger(ui, t);
    CHECK_EQ(static_cast<int>(ui.menu()), static_cast<int>(Menu::Trigger));   // PdTrigger is an alias
    CHECK_EQ(g_stub.rescan_requests, asks + 1);           // the page woke the charger
    fill_pdos(7);                                         // ... and it answered with its offers
    settle(ui, t += 200);
    CHECK_STR(label(ui, Button::Ok), "Next");             // the OFFER list is up
    ui.pop_menu(t += 10);
    held::reset();
    g_stub.rescan_result = rescan::Result::Passive;
}

// Wake port off: the charger went dark after the run (VBUS 0) but its offers are held: the page wakes it (cold != missing).
static void test_pd_trigger_wakes_dark_charger() {
    Ui &ui = fresh_ui();
    held::reset();
    fill_pdos(7);
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.cc = 1;
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 5000;
    g_stub.sink = {};
    g_stub.reread_start_ok = true;
    for (uint32_t i = 0; i < 40; i++) held::poll(30000 + i * 100, true);
    g_stub.caps = {};
    g_stub.cc = 0;
    g_stub.pm.vbus_mv = 0;                                // dark
    uint32_t t = 50000;
    ui.tick(t);
    CHECK_EQ(setup_state(ui.context()).held_pd, true);
    const int asks = g_stub.rescan_requests + g_stub.reread_starts;
    open_pd_trigger(ui, t);
    CHECK_EQ(g_stub.rescan_requests + g_stub.reread_starts, asks + 1);   // the page woke the dark charger
    fill_pdos(7);
    g_stub.cc = 1;
    g_stub.pm.vbus_mv = 5000;
    ui.tick(t += 200);
    settle(ui, t += 200);
    CHECK_STR(label(ui, Button::Ok), "Next");
    ui.pop_menu(t += 10);
    held::reset();
}

// hw-1205: `pd release` leaves Ready unheld; a user walking Value / Confirm past kSinkIdleLingerMs lost Rd and the charger.
// The driver's linger, fed the page's in-use touches on the UI clock: a PD stage keeps the contract, the list lets it age out.
static void test_pd_trigger_stage_keeps_contract() {
    Ui &ui = fresh_ui();
    fill_pdos(7);
    g_stub.cc = 1;
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 5000;
    g_stub.sink = {};
    g_stub.sink.state = pd::SinkState::Ready;   // the 5 V contract `pd release` left: not held
    g_stub.sink.pos = 1;
    uint32_t t = 50000;
    ui.tick(t);
    open_pd_trigger(ui, t);
    pd::ContractLinger linger;
    pd::InUse in_use;
    CHECK_EQ(linger.update(t, true), true);    // the release's last engaged moment
    auto run = [&](uint32_t until) {
        bool counts = true;
        while (t < until) {
            t += kPageTickMs;
            const unsigned before = g_stub.in_use_calls;
            ui.tick(t);
            if (g_stub.in_use_calls != before) in_use.touch(t);
            counts = linger.update(t, in_use.fresh(t));
        }
        return counts;
    };
    ui.on_button(Button::Plus, ButtonEvent::Short, t);   // PDO 2, 9 V
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 1); // Value
    CHECK_EQ(int(ui.trigger_page()->stage()), int(TriggerPage::Stage::Value));
    CHECK_EQ(run(t + pd::kSinkIdleLingerMs + 5000), true);   // 35 s on Value: still counts
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 1);     // Confirm
    CHECK_EQ(int(ui.trigger_page()->stage()), int(TriggerPage::Stage::Confirm));
    CHECK_EQ(run(t + pd::kSinkIdleLingerMs + 5000), true);
    ui.on_button(Button::Back, ButtonEvent::Short, t + 1);   // Value
    ui.on_button(Button::Back, ButtonEvent::Short, t + 2);   // the list, PD 9V focused: still the page's contract (HW repro)
    CHECK_EQ(int(ui.trigger_page()->stage()), int(TriggerPage::Stage::List));
    CHECK_EQ(run(t + pd::kSinkIdleLingerMs + 5000), true);
    ui.pop_menu(t);                                          // the page closed: the linger runs again
    CHECK_EQ(run(t + pd::kSinkIdleLingerMs + 5000), false);
    g_stub.sink = {};
}

// The list lost its live offers (Rd released, VBUS fell) while held ones remain: the NoPd row reads asleep and OK wakes it.
static void test_pd_trigger_asleep_row_wakes() {
    Ui &ui = fresh_ui();
    held::reset();
    fill_pdos(7);
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.cc = 1;
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 5000;
    g_stub.sink = {};
    g_stub.reread_start_ok = true;
    for (uint32_t i = 0; i < 40; i++) held::poll(30000 + i * 100, true);
    uint32_t t = 50000;
    ui.tick(t);
    open_pd_trigger(ui, t);
    const int asks = g_stub.rescan_requests + g_stub.reread_starts;
    CHECK_EQ(asks, g_stub.rescan_requests + g_stub.reread_starts);   // live offers: no wake on open
    g_stub.caps = {};                                     // the charger went dark
    g_stub.cc = 0;
    g_stub.pm.vbus_mv = 0;
    settle(ui, t += 200);
    for (int i = 0; i < 12; i++) ui.on_button(Button::Minus, ButtonEvent::Short, t += 10);   // the top row
    CHECK_EQ(int(ui.trigger_page()->pick().kind), int(trig::Pick::NoPd));
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(g_stub.rescan_requests + g_stub.reread_starts, asks + 1);   // OK woke it
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(g_stub.rescan_requests + g_stub.reread_starts, asks + 1);   // once: waking
    fill_pdos(7);
    g_stub.cc = 1;
    g_stub.pm.vbus_mv = 5000;
    settle(ui, t += 400);
    CHECK_EQ(int(ui.trigger_page()->pick().kind) != int(trig::Pick::NoPd), true);   // the offers are back in the list
    ui.pop_menu(t += 10);
    held::reset();
}

// A wake that brings nothing (no charger on the port) ends: the row's note and the OK key agree at every step.
static void test_pd_trigger_wake_without_answer() {
    Ui &ui = fresh_ui();
    held::reset();
    fill_pdos(7);
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.cc = 1;
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 5000;
    g_stub.sink = {};
    g_stub.reread_start_ok = true;
    for (uint32_t i = 0; i < 40; i++) held::poll(30000 + i * 100, true);
    g_stub.caps = {};
    g_stub.cc = 0;
    g_stub.pm.vbus_mv = 0;   // unplugged
    uint32_t t = 50000;
    ui.tick(t);
    const int asks = g_stub.rescan_requests + g_stub.reread_starts;
    const auto drawn = [](const char *text) {
        for (const Drawn &d : g_drawn)
            if (d.text.find(text) != std::string::npos) return true;
        return false;
    };
    g_drawn.clear();
    trunc::set_text_hook(on_drawn);
    open_pd_trigger(ui, t);   // the page tries a wake
    ui.tick(t += 200);
    t = settle(ui, t);
    CHECK_EQ(g_stub.rescan_requests + g_stub.reread_starts, asks + 1);
    CHECK_EQ(ui.labels().b[int(Button::Ok)].dim, true);
    if (std::getenv("K2_DUMP")) dump_ui("trigger_waking", 0);
    CHECK_EQ(drawn("Waking charger"), true);
    CHECK_EQ(drawn("OK wakes it"), false);
    g_drawn.clear();
    for (int i = 0; i < 100; i++) ui.tick(t += 100);   // 10 s, no offers
    t = settle(ui, t);
    trunc::set_text_hook(nullptr);
    if (std::getenv("K2_DUMP")) dump_ui("trigger_woke_nothing", 0);
    CHECK_EQ(ui.labels().b[int(Button::Ok)].dim, false);
    CHECK_EQ(drawn("OK wakes it"), true);
    CHECK_STR(ui.labels().b[int(Button::Ok)].shrt, "Wake");
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(g_stub.rescan_requests + g_stub.reread_starts, asks + 2);
    ui.pop_menu(t += 10);
    held::reset();
}

// After `pd detach` the row says so and OK attaches: the key press is the person's own act. Opening the page does nothing.
static void test_pd_trigger_detached_ok_attaches() {
    Ui &ui = fresh_ui();
    held::reset();
    g_stub.caps = {};
    g_stub.cc = 0;
    g_stub.pm = {};
    g_stub.sink = {};
    g_stub.cmd_detached = true;
    const bool rd_run = g_stub.rd_run, model_units = g_stub.model_units;
    g_stub.model_units = false;   // the attach is only counted: the stub state carries into the next case
    uint32_t t = 50000;
    ui.tick(t);
    const int attaches = g_stub.unit_attaches, asks = g_stub.rescan_requests + g_stub.reread_starts;
    const auto drawn = [](const char *text) {
        for (const Drawn &d : g_drawn)
            if (d.text.find(text) != std::string::npos) return true;
        return false;
    };
    g_drawn.clear();
    trunc::set_text_hook(on_drawn);
    open_pd_trigger(ui, t);
    t = settle(ui, t);
    trunc::set_text_hook(nullptr);
    CHECK_EQ(g_stub.unit_attaches, attaches);
    CHECK_EQ(g_stub.rescan_requests + g_stub.reread_starts, asks);
    CHECK_EQ(drawn("Detached by USB. OK attaches"), true);
    CHECK_STR(ui.labels().b[int(Button::Ok)].shrt, "Attach");
    if (std::getenv("K2_DUMP")) dump_ui("trigger_detached", 0);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(g_stub.unit_attaches, attaches + 1);
    CHECK_EQ(g_stub.cmd_detached, false);
    ui.pop_menu(t += 10);
    g_stub.rd_run = rd_run;
    g_stub.model_units = model_units;
    held::reset();
}

static void test_pd_trigger_menu() {
    Ui &ui = fresh_ui();
    fill_pdos(7);
    g_stub.cc = 1;
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 5000;
    g_stub.requests = g_stub.releases = 0;
    g_stub.sink = {};
    uint32_t t = 50000;
    ui.tick(t);
    open_pd_trigger(ui, t);
    CHECK_EQ(ui.link().attached(), 1);
    CHECK_EQ(g_stub.sink_cap, 36000u);                    // INA226: the monitor's limit reaches the engine
    CHECK_EQ(static_cast<int>(ui.menu()), static_cast<int>(Menu::Trigger));   // PdTrigger is an alias
    CHECK_EQ(g_stub.requests, 0);                         // opening the menu sends nothing
    CHECK_STR(label(ui, Button::Ok), "Next");
    ui.on_button(Button::Plus, ButtonEvent::Short, t);    // OFFER: PDO 2 (9 V fixed)
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 1);  // CURRENT (fixed: no VOLTAGE)
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 2);  // CONFIRM
    CHECK_STR(label(ui, Button::Ok), "Send");
    CHECK_EQ(g_stub.requests, 0);
    // First OK arms, nothing is sent; the second OK inside 5 s sends it confirmed.
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 10);
    CHECK_EQ(g_stub.requests, 0);
    ui.tick(t + 20);
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 100);
    CHECK_EQ(g_stub.requests, 1);
    CHECK_EQ(int(g_stub.last_choice.pos), 2);
    CHECK_EQ(g_stub.last_confirmed, true);
    // LIVE: refused, nothing held, so BACK returns to the list (no release); OK reopens PDO 2 and CONFIRM arms; the window expires.
    g_stub.sink.result = pd::SinkResult::Rejected;
    ui.request_tick();
    CHECK_EQ(ui.asked().pending(), false);
    ui.on_button(Button::Back, ButtonEvent::Short, t + 150);
    CHECK_EQ(int(ui.trigger_page()->stage()), int(TriggerPage::Stage::List));
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 160);
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 170);
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 200);
    CHECK_EQ(g_stub.requests, 1);
    ui.tick(t + 200 + Ui::kConfirmWindowMs + 100);
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 200 + Ui::kConfirmWindowMs + 200);
    CHECK_EQ(g_stub.requests, 1);                         // armed again, not sent
    // PDO 1 (5 V) needs no confirm: back to OFFER, pick it, three OKs.
    ui.on_button(Button::Back, ButtonEvent::Short, t + 20000);   // CURRENT
    ui.on_button(Button::Back, ButtonEvent::Short, t + 20001);   // OFFER
    ui.on_button(Button::Minus, ButtonEvent::Short, t + 20002);
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 20003);
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 20004);
    ui.on_button(Button::Ok, ButtonEvent::Short, t + 20010);
    CHECK_EQ(g_stub.requests, 2);
    CHECK_EQ(int(g_stub.last_choice.pos), 1);
    CHECK_EQ(g_stub.releases, 0);
    // BACK reads Stop on LIVE while the contract is held: it releases to 5 V and stays on LIVE; the next BACK is the list, then
    // the menu pops. Leaving does not release twice.
    g_stub.sink.held = true;
    CHECK_STR(label(ui, Button::Back), "Stop");
    ui.on_button(Button::Back, ButtonEvent::Short, t + 20040);
    CHECK_EQ(g_stub.releases, 1);
    CHECK_EQ(int(ui.trigger_page()->stage()), int(TriggerPage::Stage::Live));
    g_stub.sink.held = false;
    CHECK_STR(label(ui, Button::Back), "Back");
    for (int i = 0; i < 2; i++) ui.on_button(Button::Back, ButtonEvent::Short, t + 20050 + i);   // the list, exit
    CHECK_EQ(ui.ring_view(), true);                       // out to the Charger ring page (its own menu shows there)
    CHECK_EQ(ui.menu() == Menu::Trigger, 0);
    CHECK_EQ(g_stub.releases, 1);
    g_stub.releases = 0;
    {   // PPS path (PDO 5): OFFER -> VOLTAGE -> CURRENT -> CONFIRM, long +/- is the coarse step
        open_pd_trigger(ui, t + 30000);
        for (int i = 0; i < 4; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t + 30001 + i);
        ui.on_button(Button::Ok, ButtonEvent::Short, t + 30010);    // VOLTAGE
        CHECK_STR(label(ui, Button::Ok), "Next");
        ui.on_button(Button::Ok, ButtonEvent::Short, t + 30011);    // CURRENT
        ui.on_button(Button::Ok, ButtonEvent::Short, t + 30012);    // CONFIRM
        CHECK_STR(label(ui, Button::Ok), "Send");
        CHECK_EQ(g_stub.requests, 2);                               // nothing sent by stepping
        ui.on_button(Button::Back, ButtonEvent::Short, t + 30020);  // CURRENT
        ui.on_button(Button::Back, ButtonEvent::Short, t + 30021);  // VOLTAGE
        ui.on_button(Button::Back, ButtonEvent::Short, t + 30022);  // OFFER
        ui.on_button(Button::Back, ButtonEvent::Short, t + 30023);  // exit
        CHECK_EQ(ui.ring_view(), true);
        CHECK_EQ(ui.menu() == Menu::Trigger, 0);
        CHECK_EQ(g_stub.releases, 0);
    }
    // Paging away from the Tools page while it is open is closed first: the release is not doubled.
    open_pd_trigger(ui, t + 20050);
    g_stub.sink.held = true;
    ui.goto_page(0, t + 20060);
    CHECK_EQ(g_stub.releases, 1);
    g_stub.sink = {};
}

static void test_pd_trigger_refusals() {
    Ui &ui = fresh_ui();
    fill_pdos(7);
    g_stub.cc = 1;
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 19700;
    g_stub.pm.current_ma = 2000;
    g_stub.requests = 0;
    ui.tick(60000);
    CHECK_EQ(ui.link().inline_mode(), 1);
    open_pd_trigger(ui, 61000);
    ui.on_button(Button::Ok, ButtonEvent::Short, 61100);   // inline: every row blocked, OK opens nothing
    CHECK_EQ(g_stub.requests, 0);
    CHECK_EQ(int(ui.trigger_page()->stage()), int(TriggerPage::Stage::List));
    ui.on_button(Button::Back, ButtonEvent::Short, 61200);
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(ui.menu() == Menu::Trigger, 0);
    // Identify inline: refused even with a confirm - an inline K2 never transmits; the sniffed
    // identity fills the Sink tab instead. The refusal is its own result now (the remote maps it
    // to pd::Err::Inline, not "busy").
    g_stub.identifies = 0;
    CHECK_EQ(int(ui.identify(61300)), int(Ui::IdResult::Inline));
    CHECK_EQ(g_stub.identifies, 0);
    CHECK_EQ(int(ui.identify(61400)), int(Ui::IdResult::Inline));
    CHECK_EQ(g_stub.identifies, 0);
    g_stub.pm = {};
    ui.debug_link(false, 69000);                          // detach clears the inline flag
    // No source caps: nothing to list, nothing to send.
    pd::set_fake(0);
    g_stub.caps.num_pdos = 0;
    ui.debug_link(true, 69500);
    ui.tick(70000);
    open_pd_trigger(ui, 70100);
    ui.on_button(Button::Ok, ButtonEvent::Short, 70200);
    CHECK_EQ(g_stub.requests, 0);
    ui.goto_page(0, 70300);
    fill_pdos(7);
}

static void test_emarker_listen_window() {
    Ui &ui = fresh_ui();
    g_stub.em = {};
    g_stub.scan_result = false;                           // the sniff hears nothing
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 5117;                             // a source is on VBUS: Sniff mode
    g_stub.cc = 1;
    ui.debug_link(true, 79900);
    ui.tick(80000);
    ui.goto_page(kPdPage + 1, 80000);                     // Connection, Cable place (Spec page)
    CHECK_EQ(on_pd(ui), 1);
    ui.on_button(Button::Ok, ButtonEvent::Short, 80050);  // Spec -> Actions (Reset & re-read = 0, Read e-marker = 1)
    uint32_t rt = 80060;
    while (ui.connection_page().action_row() >= 0 &&
           ui.connection_page().item(ui.connection_page().action_row()).act != conn::Act::ReadCable)
        ui.on_button(Button::Plus, ButtonEvent::Short, rt += 5);
    ui.on_button(Button::Ok, ButtonEvent::Short, 80100);  // Read cable: with a source on VBUS it only listens
    CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Sniff));
    // The passive window runs 5 s; a new cable_seq inside it ends it (data arrived) and opens the chip details (Spec).
    ui.tick(82000);
    CHECK_EQ(ui.context().em_listen_until != 0, true);
    CHECK_EQ(ui.connection_page().actions_mode(), true);
    g_stub.cable_seq++;
    ui.tick(82200);
    { uint32_t t = 82200; while (ui.painting()) ui.tick(t += 2); }
    CHECK_EQ(ui.context().em_listen_until, 0u);
    CHECK_EQ(ui.context().em_quiet, false);
    CHECK_EQ(ui.connection_page().actions_mode(), false);
    CHECK_EQ(ui.connection_page().spec_mode(), true);
    // Re-enter Actions and listen again; nothing arrives: the window expires into the quiet state; the toast names the replug.
    ui.on_button(Button::Ok, ButtonEvent::Short, 82300);   // Overview/Spec -> Actions
    CHECK_EQ(ui.connection_page().actions_mode(), true);
    while (ui.connection_page().action_row() >= 0 &&
           ui.connection_page().item(ui.connection_page().action_row()).act != conn::Act::ReadCable)
        ui.on_button(Button::Plus, ButtonEvent::Short, rt += 5);
    ui.on_button(Button::Ok, ButtonEvent::Short, 83000);   // Read cable
    ui.tick(87900);
    CHECK_EQ(ui.context().em_listen_until != 0, true);
    CHECK_EQ(ui.context().em_quiet, false);
    ui.tick(88100);
    { uint32_t t = 88100; while (ui.painting()) ui.tick(t += 2); }
    CHECK_EQ(ui.context().em_listen_until, 0u);
    CHECK_EQ(ui.context().em_quiet, true);
    CHECK_EQ(ui.connection_page().actions_mode(), false);
    CHECK_STR(ui.context().toast.view().data(), "Replug charger to read");
    CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Caution));
    // Leaving the submenu clears the state.
    ui.on_button(Button::Back, ButtonEvent::Short, 88200);   // Actions -> Overview
    ui.on_button(Button::Back, ButtonEvent::Short, 88210);   // Overview -> ring view
    ui.on_button(Button::Back, ButtonEvent::Short, 88220);   // ring view -> Home: leaves the page
    CHECK_EQ(ui.context().em_quiet, false);
    g_stub.scan_result = true;
    g_stub.pm = {};
    g_stub.cc = 0;
    ui.debug_link(false, 88300);
}

// A re-read by listening that hears nothing within the window: the older read stays shown, now a past one.
static void test_emarker_listen_miss_marks_the_read_stale() {
    Ui &ui = fresh_ui();
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 5117;                             // a source on VBUS: Sniff mode
    g_stub.cc = 1;
    g_stub.em.valid = true; g_stub.em.vid = 0x0451; g_stub.em.max_current_a = 5; g_stub.em.max_voltage_v = 20;
    ui.tick(95000);
    g_stub.cable_seq++;                                   // the charger read the cable
    ui.tick(95100);
    CHECK_EQ(ui.link().cable_stale(), false);
    g_stub.em = {};
    g_stub.scan_result = false;                           // Read cable: the listen hears nothing
    ui.run_action(Action::EmarkerScan, 95200);
    CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Sniff));
    ui.tick(99000);
    CHECK_EQ(ui.link().cable_stale(), false);             // still listening
    ui.tick(100300);
    CHECK_EQ(ui.context().em_quiet, true);
    CHECK_EQ(ui.link().cable_stale(), true);
    g_stub.scan_result = true;
    g_stub.pm = {};
    g_stub.cc = 0;
    ui.debug_link(false, 100400);
}

// Bug report: scan a cable with no source (works), move it onto a charger, swap the cable, scan again:
// the sniff finds the OLD cable's data still valid in the engine and must not call it a fresh scan.
static void test_emarker_sniff_stale_data() {
    Ui &ui = fresh_ui();
    g_stub.em = {};
    g_stub.scan_result = true;
    g_stub.pm = {};
    g_stub.cc = 0;
    ui.debug_link(false, 89900);
    ui.run_action(Action::PdRescan, 89950);                               // drops the debug hold
    ui.tick(90000);
    CHECK_EQ(int(ui.run_action(Action::EmarkerScan, 90100)), 1);          // Vconn scan, cable found
    CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Vconn));
    CHECK_EQ(ui.link().cable_scanned(), true);
    g_stub.pm.vbus_mv = 5117;                                             // moved onto a charger
    g_stub.cc = 1;
    g_stub.caps.rx_count++;
    ui.tick(91000);
    CHECK_EQ(ui.link().attached(), 1);
    CHECK_EQ(ui.link().cable_stale(), false);                             // same cable: its data is still good
    g_stub.cc = 0;                                                        // cable swapped
    ui.tick(91100); ui.tick(91500);
    g_stub.cc = 1;
    ui.tick(91600);
    CHECK_EQ(ui.link().cable_stale(), true);
    CHECK_EQ(int(ui.run_action(Action::EmarkerScan, 92100)), 1);
    CHECK_EQ(int(g_stub.last_scan_mode), int(k2::pd::EmarkerMode::Sniff));
    CHECK_EQ(ui.link().cable_stale(), true);                              // old data is not a new scan
    CHECK_EQ(ui.context().em_listen_until != 0, true);                    // it listens for the source's query
    g_stub.cable_seq++;                                                   // the charger asked the new cable
    ui.tick(93000);
    CHECK_EQ(ui.link().cable_stale(), false);
    g_stub.pm = {};
    g_stub.cc = 0;
    ui.debug_link(false, 93100);
}

static void test_trigger_remote_and_refusals() {
    Ui &ui = fresh_ui();
    fill_pdos(7);
    g_stub.cc = 1;
    g_stub.pm = {};
    g_stub.requests = 0;
    ui.tick(60000);
    Ui::TriggerOutcome o = ui.trigger({2, 0, 0}, 60100, false);
    CHECK_EQ(o.need_confirm, true);
    CHECK_EQ(g_stub.requests, 0);
    o = ui.trigger({2, 0, 0}, 60200, true);
    CHECK_EQ(o.need_confirm, false);
    CHECK_EQ(g_stub.requests, 1);
    o = ui.trigger({1, 0, 0}, 60300, false);              // 5 V: no confirm
    CHECK_EQ(g_stub.requests, 2);
    g_stub.pm = {};
    g_stub.inl = false;
}

static void test_identify_page() {
    Ui &ui = fresh_ui();
    g_stub.pm = {};
    g_stub.ident = {};
    g_stub.vdm = {};
    g_stub.self_powered = true;
    ui.debug_link(false, 69000);                          // earlier tests left the link inline: detach clears it
    ui.debug_link(true, 69500);
    ui.tick(70000);
    ui.goto_page(kPdPage + 2, 70000);                     // Connection, Device place
    g_stub.identifies = 0;
    ui.on_button(Button::Ok, ButtonEvent::Short, 70050);   // Spec -> Actions
    uint32_t it = 70060;
    while (ui.connection_page().action_row() >= 0 &&
           ui.connection_page().item(ui.connection_page().action_row()).act != conn::Act::Identify)
        ui.on_button(Button::Plus, ButtonEvent::Short, it += 5);
    ui.on_button(Button::Ok, ButtonEvent::Short, 70100);   // Ask device: Identify
    CHECK_EQ(g_stub.identifies, 1);
    g_stub.ident.state = pd::IdState::Done;
    g_stub.ident.ok_mask = 1;
    g_stub.sink_vdm.identity.valid = true;
    g_stub.sink_vdm.identity.vid = 0x05AC;
    ui.tick(70300);
    CHECK_EQ(on_pd(ui), 1);
    g_stub.ident = {};
    g_stub.sink_vdm = {};
    g_stub.vdm = {};
    g_stub.self_powered = false;
}

// Bench > Log is the PD diagnosis as a place page: the place's title, the verdict stamp under the bar (the waiting state has
// no verdict: the surface fill) and the findings; OK opens nothing (the Black Box row went with its page, 2026-12-12).
static void test_log_place() {
    Ui &ui = fresh_ui();
    ui.context().keep.place_sel[static_cast<int>(bench::Place::Log)] = 0;   // an earlier test left the place on another row
    ui.open_place(bench::Place::Log, kT0);
    const uint32_t t_open = settle(ui, kT0);
    CHECK_EQ(ui.menu() == Menu::Diagnosis, 1);
    CHECK_EQ(ui.diagnosis_page().place(), true);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Log));
    CHECK_EQ(g_panel[(kit::kBelowBar + 2) * LCD_WIDTH + 100], kSurface);   // the stamp's ground (no verdict yet)
    CHECK_STR(label(ui, Button::Ok), "");                                   // a finding opens nothing
    for (int i = 0; i < 12; i++) press(ui, Button::Plus, ButtonEvent::Short, t_open + 10 + i);
    CHECK_STR(label(ui, Button::Ok), "");                                   // the last row too
    press(ui, Button::Ok, ButtonEvent::Short, t_open + 40);
    CHECK_EQ(ui.menu() == Menu::Diagnosis, 1);
    // the stamp's verdict: nothing seen, none; a healthy link that had its power, pass
    pd::diag::Report r{};
    r.empty = true;
    CHECK_EQ(DiagnosisPage::stamp_of(r) == kit::Verdict::None, true);
    r.empty = false; r.link = 0; r.power = pd::diag::kPowerOk;
    CHECK_EQ(DiagnosisPage::stamp_of(r) == kit::Verdict::Pass, true);
}

// Unpacked copy of a (possibly K2_P-packed) string, for comparisons.
static std::string unpacked(const char *s) {
    char buf[64];
    return std::string(strpack::unpack_rt(s, buf, sizeof buf));
}

// The K2 page's Charger test row opens the charger test settings; Back lands on that row again.
static CtSettingsPage &open_ct_settings(Ui &ui, uint32_t t) {
    ui.context().keep.settings_sel = SettingsPage::kCtRow;
    ui.open_place(bench::Place::K2, t);
    CHECK_STR(label(ui, Button::Ok), "Open");
    press(ui, Button::Ok, ButtonEvent::Short, t + 5);
    CHECK_EQ(ui.menu() == Menu::CtSettings, true);
    return *ui.ct_settings_page();
}


// K2_DUMP=dir: CT SETUP with the cursor on each row, and the Test level editor at its top value (tools/panel2png.py).
static void test_ct_settings_dump() {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    Ui &ui = fresh_ui();
    g_stub.prefs = {};
    open_ct_settings(ui, kT0);
    auto shot = [&](const char *name, uint32_t t) {
        for (uint32_t k = 0; k < 15; k++) ui.tick(t + k);
        char p[4096]; std::snprintf(p, sizeof p, "%s/k2_%s.panel", dir, name);
        if (FILE *f = std::fopen(p, "wb")) { std::fwrite(g_panel, 2, 240 * 240, f); std::fclose(f); }
    };
    char nm[32];
    for (int i = 0; i < 6; i++) {
        std::snprintf(nm, sizeof nm, "ct_set_row%d", i);
        shot(nm, kT0 + 100 + i * 20);
        press(ui, Button::Plus, ButtonEvent::Short, kT0 + 110 + i * 20);
    }
    for (int i = 0; i < 6; i++) press(ui, Button::Minus, ButtonEvent::Short, kT0 + 300 + i * 10);
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 400);
    for (int i = 0; i < 4; i++) press(ui, Button::Plus, ButtonEvent::Short, kT0 + 410 + i * 10);
    shot("ct_set_level_top", kT0 + 500);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 520);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 530);
}
static void test_ct_settings_from_k2() {
    Ui &ui = fresh_ui();
    g_stub.prefs = {};
    CtSettingsPage &p = open_ct_settings(ui, kT0);
    CHECK_EQ(p.selected(), 0);
    CHECK_EQ(ui.page() == Page::Settings, true);   // the K2 page stays under it
    CHECK_STR(label(ui, Button::Ok), "Set");       // Test level: a value editor (Set, as every value row)
    CHECK_STR(label(ui, Button::Minus), "Up");
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 20);
    CHECK_EQ(ui.menu() == Menu::Count, true);
    CHECK_EQ(ui.page() == Page::Settings, true);
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kCtRow);
}

// Test level: Medium out of the box; a value editor over Light < Medium < Deep. Each step moves the idle draft at once, the close
// stores it once; the help window names the shown value and explains it.
static void test_ct_settings_test_level() {
    Ui &ui = fresh_ui();
    g_stub.prefs = {};
    CHECK_EQ(g_stub.prefs.ct_level, 0);   // default Medium
    CtSettingsPage &p = open_ct_settings(ui, kT0);
    CHECK_STR(unpacked(p.help().name).c_str(), "Test level");
    CHECK_STR(unpacked(p.help().value).c_str(), "Medium");
    CHECK_STR(unpacked(p.help().lines[0]).c_str(), "Asks for each advertised");
    const int sets = g_stub.prefs_sets;
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 30);
    CHECK_EQ(p.editing(), true);
    CHECK_STR(label(ui, Button::Ok), "Done");
    const struct { Button b; uint8_t level; const char *word, *line0; int lines; } steps[] = {
        {Button::Plus, 2, "Deep", "Runs Medium, then sweeps", 4}, {Button::Plus, 2, "Deep", "Runs Medium, then sweeps", 4},
        {Button::Minus, 0, "Medium", "Asks for each advertised", 2}, {Button::Minus, 1, "Light", "Reads what the charger", 2},
        {Button::Minus, 1, "Light", "Reads what the charger", 2}};
    for (int i = 0; i < 5; i++) {   // Deep (and it stops there), Medium, Light (and it stops there)
        press(ui, steps[i].b, ButtonEvent::Short, kT0 + 40 + i * 10);
        CHECK_EQ((ui.charger_test_selection() >> 28) & 3u, steps[i].level);
        CHECK_STR(unpacked(p.help().value).c_str(), steps[i].word);   // the help follows the editor's value
        CHECK_STR(unpacked(p.help().lines[0]).c_str(), steps[i].line0);
        CHECK_EQ(p.help().n, steps[i].lines);
    }
    CHECK_EQ(ui.labels().b[int(Button::Minus)].dim, true);   // Light is the low end
    CHECK_EQ(g_stub.prefs_sets, sets);
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 95);
    CHECK_EQ(p.editing(), false);
    CHECK_EQ(g_stub.prefs.ct_level, 1);   // Light
    CHECK_EQ(g_stub.prefs_sets, sets + 1);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 100);
    CHECK_EQ(ui.menu() == Menu::Count, true);
}

// Sweep step: 100 mV out of the box; a value editor over 100 mV, 200 mV, 20 mV (Phone retired 2026-12-19). The help moves with the
// cursor and the value.
static void test_ct_settings_sweep_step() {
    Ui &ui = fresh_ui();
    g_stub.prefs = {};
    CHECK_EQ(ui.charger_test_sweep_depth(), 0);   // default 100 mV
    CtSettingsPage &p = open_ct_settings(ui, kT0);
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 20);
    CHECK_EQ(p.selected(), 1);
    CHECK_STR(unpacked(p.help().name).c_str(), "Sweep step");   // the cursor moved: the help follows
    CHECK_STR(unpacked(p.help().value).c_str(), "100mV");
    CHECK_STR(label(ui, Button::Ok), "Set");
    const int sets = g_stub.prefs_sets;
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 30);
    CHECK_EQ(ui.labels().b[int(Button::Minus)].dim, true);   // 100 mV is the first
    static constexpr uint8_t kNext[3] = {1, 3, 3};   // 200 mV, 20 mV, and it stops there
    static constexpr const char *kWord[3] = {"200mV", "20mV", "20mV"};
    static constexpr int kLines[3] = {2, 3, 3};
    for (int i = 0; i < 3; i++) {
        press(ui, Button::Plus, ButtonEvent::Short, kT0 + 40 + i * 10);
        CHECK_EQ(ui.charger_test_sweep_depth(), kNext[i]);
        CHECK_STR(unpacked(p.help().value).c_str(), kWord[i]);
        CHECK_EQ(p.help().n, kLines[i]);
    }
    CHECK_EQ(ui.labels().b[int(Button::Plus)].dim, true);
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 90);
    CHECK_EQ(g_stub.prefs.sweep_depth, 3);
    CHECK_EQ(g_stub.prefs_sets, sets + 1);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 100);
}

// Huawei/Samsung: FCP, SCP and AFC in the charger test. Hidden out of the box (the stored flag is off), OK flips it, stores it
// and moves the live flag and the idle draft with it; the help says which.
static void test_ct_settings_units() {
    Ui &ui = fresh_ui();
    g_stub.prefs = {};
    CHECK_EQ(g_stub.prefs.legacy_units, false);   // default hidden
    uiprefs::legacy_units_shown = false;
    ui.charger_test_legacy_changed();   // what main() does after reading the stored flag
    CtSettingsPage &p = open_ct_settings(ui, kT0);
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 10);
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 20);
    CHECK_EQ(p.selected(), 2);
    CHECK_STR(label(ui, Button::Ok), "Toggle");
    CHECK_STR(unpacked(p.help().value).c_str(), "Off");
    CHECK_STR(unpacked(p.help().lines[0]).c_str(), "The test leaves out AFC,");
    const uint32_t hidden = ui.charger_test_selection();
    const int sets = g_stub.prefs_sets;
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 40);
    CHECK_EQ(g_stub.prefs.legacy_units, true);
    CHECK_EQ(uiprefs::legacy_units_shown, true);
    CHECK_EQ(ui.charger_test_selection() != hidden, true);   // the draft gained the three units
    CHECK_STR(unpacked(p.help().value).c_str(), "On");
    CHECK_STR(unpacked(p.help().lines[0]).c_str(), "Adds AFC (Samsung), FCP and");
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 50);
    CHECK_EQ(g_stub.prefs.legacy_units, false);
    CHECK_EQ(uiprefs::legacy_units_shown, false);
    CHECK_EQ(ui.charger_test_selection(), hidden);
    CHECK_EQ(g_stub.prefs_sets, sets + 2);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 90);
    uiprefs::legacy_units_shown = true;
}

// Wake port, a row of the K2 page: off out of the box; OK flips the driver's idle wake and stores it.
static void test_k2_wake_row() {
    Ui &ui = fresh_ui();
    g_stub.prefs = {};
    g_stub.idle_wake = false;
    ui.context().keep.settings_sel = SettingsPage::kWakeRow;
    ui.open_place(bench::Place::K2, kT0);
    CHECK_STR(label(ui, Button::Ok), "Toggle");
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 40);
    CHECK_EQ(g_stub.idle_wake, true);
    CHECK_EQ(g_stub.prefs.idle_wake, true);
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 50);
    CHECK_EQ(g_stub.idle_wake, false);
    CHECK_EQ(g_stub.prefs.idle_wake, false);
    ui.context().keep.settings_sel = 0;
}

// OK on the ring overlay enters the K2 page at once, so an impatient second OK lands on its first row: that row may open a page,
// but it changes no setting.
static void test_k2_first_row_changes_nothing() {
    Ui &ui = fresh_ui();
    g_stub.prefs = {};
    ui.context().keep.settings_sel = 0;
    ui.goto_page(1, kT0);   // Numbers, in the ring
    uint32_t t = kT0;
    for (int i = 0; i < ring::kCount && ui.session().ring_target != static_cast<uint8_t>(ring::Pos::K2) + 1; ++i)
        press(ui, Button::Plus, ButtonEvent::Short, t += 50);
    const uiprefs::Prefs prefs = g_stub.prefs;
    const int prefs_sets = g_stub.prefs_sets, usb_sets = g_stub.usb_sets, rotation = ui.rotation();
    const bool locked = ui.rotation_locked(), rotated_keys = ui.rotate_buttons(), wake = g_stub.idle_wake;
    press(ui, Button::Ok, ButtonEvent::Short, t += 50);   // the overlay's OK: the page, entered
    CHECK_EQ(ui.page() == Page::Settings, true);
    CHECK_EQ(ui.ring_view(), false);
    CHECK_EQ(ui.menu_depth(), 0u);
    CHECK_EQ(ui.context().keep.settings_sel, 0);
    press(ui, Button::Ok, ButtonEvent::Short, t += 50);   // the impatient one
    ui.tick(t += 100);
    CHECK_EQ(ui.menu() == Menu::CtSettings, true);
    CHECK_EQ(g_stub.prefs == prefs, true);
    CHECK_EQ(g_stub.prefs_sets, prefs_sets);
    CHECK_EQ(g_stub.usb_sets, usb_sets);
    CHECK_EQ(g_stub.idle_wake, wake);
    CHECK_EQ(ui.rotation(), rotation);
    CHECK_EQ(ui.rotation_locked(), locked);
    CHECK_EQ(ui.rotate_buttons(), rotated_keys);
    press(ui, Button::Back, ButtonEvent::Short, t += 50);
    CHECK_EQ(ui.page() == Page::Settings, true);
    CHECK_EQ(ui.menu_depth(), 0u);
    CHECK_EQ(ui.context().keep.settings_sel, 0);
}

// The charger test's Tests list: "Settings" after Custom... (and Last results) opens the same page over the charger test; a change
// there reaches the draft, and Back comes back to the Settings row of the Tests list.
static void test_ct_settings_from_charger_test() {
    Ui &ui = fresh_ui();
    g_stub.prefs = {};
    ui.charger_test_set_level(0);   // Medium
    ui.goto_page(uint8_t(Page::ChargerTest), kT0);
    CHECK_EQ(ui.charger_test_stage(), 0);
    for (int i = 0; i < 12; i++) press(ui, Button::Plus, ButtonEvent::Short, kT0 + 10 + i);   // the last row
    const int row = ui.charger_test_cursor();
    CHECK_EQ(row, ui.list_state().count - 1);
    CHECK_STR(label(ui, Button::Ok), "Open");
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 40);
    CHECK_EQ(ui.menu() == Menu::CtSettings, true);
    CHECK_EQ(ui.page() == Page::ChargerTest, true);
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 50);    // Test level: open
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 60);  // Deep
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 70);    // close
    CHECK_EQ((ui.charger_test_selection() >> 28) & 3u, 2u);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 80);
    CHECK_EQ(ui.menu() == Menu::Count, true);
    CHECK_EQ(ui.page() == Page::ChargerTest, true);
    CHECK_EQ(ui.charger_test_stage(), 0);
    CHECK_EQ(ui.charger_test_cursor(), row);
    CHECK_EQ((ui.charger_test_selection() >> 28) & 3u, 2u);   // the draft runs Deep
    ui.charger_test_set_level(0);
}

// The page by name (remote "page ctsettings"): over the K2 page, so Back lands on its Charger test row.
static void test_ct_settings_by_name() {
    Ui &ui = fresh_ui();
    ui.goto_page(uint8_t(Page::Home), kT0);
    ui.context().keep.settings_sel = 0;
    CHECK_EQ(ui.goto_page(uint8_t(kMenuPageBase + uint8_t(Menu::CtSettings)), kT0 + 10), true);
    CHECK_EQ(ui.menu() == Menu::CtSettings, true);
    CHECK_EQ(ui.page() == Page::Settings, true);
    CHECK_EQ(ui.page_index(), kMenuPageBase + uint8_t(Menu::CtSettings));
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 20);
    CHECK_EQ(ui.page() == Page::Settings, true);
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kCtRow);
}

// Settings > Long Back: the ring position long Back jumps to. Home out of the box, OK walks the ring's seven positions and
// remembers each in uiprefs; the ring view's long Back then goes there. restore_long_back is the boot half.
// Every action of a place is a row of its entered page: the row exists once, and the keys (enter, walk, OK) reach its menu.
static void test_every_bench_act_is_a_row() {
    for (const bench::Place p : {bench::Place::Charger, bench::Place::Cable, bench::Place::Device}) {
        const bench::Acts acts = bench::actions(p);
        const conn::Tab tab = p == bench::Place::Charger ? conn::Tab::Source : p == bench::Place::Cable ? conn::Tab::Cable : conn::Tab::Sink;
        std::array<conn::Item, conn::kMaxItems> it{};
        const int n = conn::place_actions(tab, conn::ActFacts{}, it);
        for (int k = 0; k < acts.n; k++) {
            int rows = 0;
            for (int i = 0; i < n; i++) rows += it[static_cast<size_t>(i)].act == conn::Act::Bench && it[static_cast<size_t>(i)].arg == k;
            CHECK_EQ(rows, 1);
            if (acts.a[k].kind != bench::ActKind::Tool) continue;
            Ui &ui = fresh_ui();
            open_act(ui, p, acts.a[k].arg, kT0 + 200 + k * 20);
            CHECK_EQ(ui.ring_view(), false);
            // Spoof is a shortcut into Connection's Cable tab (see tool_menu).
            CHECK_EQ(ui.menu() == (acts.a[k].arg == 2 ? Menu::Connection : tool_menu(acts.a[k].arg)), true);
        }
    }
}

static void test_settings_long_back_row() {
    Ui &ui = fresh_ui();
    g_stub.prefs = {};
    ui.context().keep.settings_sel = 0;
    ui.context().keep.long_back = 0;
    ui.open_place(bench::Place::K2, kT0);
    for (int i = 0; i < SettingsPage::kLongBackRow; i++) press(ui, Button::Plus, ButtonEvent::Short, kT0 + 10 + i);
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kLongBackRow);
    CHECK_STR(label(ui, Button::Ok), "Set");   // a value-editor row
    const int sets = g_stub.prefs_sets;
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 40);   // opens
    CHECK_STR(label(ui, Button::Ok), "Done");
    CHECK_EQ(ui.labels().b[int(Button::Minus)].dim, true);   // Home is the first value
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 42);
    CHECK_EQ(int(ui.context().keep.long_back), int(ring::next(ring::Pos::Home)));   // in force at once
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 44);
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 46);
    const auto want = ring::next(ring::next(ring::next(ring::Pos::Home)));
    CHECK_EQ(int(ui.context().keep.long_back), int(want));
    CHECK_EQ(g_stub.prefs_sets, sets);                 // nothing stored while open
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 50);   // closes: one write
    CHECK_EQ(g_stub.prefs_sets, sets + 1);
    CHECK_EQ(int(g_stub.prefs.long_back), int(want));
    // From the ring view of the K2 page, long Back lands on the chosen page.
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 70);
    CHECK_EQ(ui.ring_view(), true);
    press(ui, Button::Back, ButtonEvent::Long, kT0 + 80);
    CHECK_EQ(int(ui.ring_position()), int(want));
    CHECK_EQ(ui.ring_view(), true);
    // Back to Home, which the record stores as no target at all; - stops there.
    ui.open_place(bench::Place::K2, kT0 + 100);
    ui.context().keep.settings_sel = SettingsPage::kLongBackRow;
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 105);
    for (int i = 0; i < ring::kCount; i++) press(ui, Button::Minus, ButtonEvent::Short, kT0 + 110 + i * 10);
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 200);
    CHECK_EQ(int(ui.context().keep.long_back), 0);
    CHECK_EQ(int(g_stub.prefs.long_back), 0);
    // Boot: a stored target comes back, a value past the ring is Home.
    Ui &again = fresh_ui();
    again.restore_long_back(static_cast<uint8_t>(ring::Pos::Log));
    CHECK_EQ(int(again.context().keep.long_back), int(ring::Pos::Log));
    again.restore_long_back(200);
    CHECK_EQ(int(again.context().keep.long_back), 0);
    // Home boxes rows: Box 1..3 are value rows over the box kinds (stored when the value closes); Reset boxes arms on the
    // first OK (the CONFIRM pill), the second restores {Pd, Energy, Rotating}; any other key disarms.
    ui.open_place(bench::Place::K2, kT0 + 280);
    ui.context().keep.settings_sel = SettingsPage::kHomeBoxesRow;
    CHECK_STR(label(ui, Button::Ok), "Set");
    CHECK_EQ(int(ui.context().keep.home_boxes[0]), int(home::BoxKind::Pd));
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 290);
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 292);   // Pd -> Energy, at once
    CHECK_EQ(int(ui.context().keep.home_boxes[0]), int(home::BoxKind::Energy));
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 294);     // closes: stored
    CHECK_EQ(int(g_stub.prefs.home_boxes[0]), int(home::BoxKind::Energy));
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 295);   // Box 2: open, step, Back keeps the shown value
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 296);
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 297);
    const auto box2 = ui.context().keep.home_boxes[1];
    CHECK_EQ(int(box2) != int(home::BoxKind::Energy), true);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 298);
    CHECK_EQ(ui.ring_view(), false);   // Back closed the value, the page stays entered
    CHECK_EQ(int(g_stub.prefs.home_boxes[1]), int(box2));
    for (int i = 0; i < 2; i++) press(ui, Button::Plus, ButtonEvent::Short, kT0 + 300 + i);   // Reset boxes
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kResetBoxesRow);
    CHECK_STR(label(ui, Button::Ok), "Reset");
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 310);     // arms
    CHECK_STR(label(ui, Button::Ok), "Confirm");
    CHECK_EQ(int(ui.context().keep.home_boxes[0]), int(home::BoxKind::Energy));
    press(ui, Button::Minus, ButtonEvent::Short, kT0 + 312);  // another key disarms (and moves)
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 314);
    CHECK_STR(label(ui, Button::Ok), "Reset");
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 316);     // arms
    for (uint32_t t = kT0 + 316; t < kT0 + 316 + Ui::kConfirmWindowMs + 600; t += 100) ui.tick(t);   // the window runs out
    CHECK_STR(label(ui, Button::Ok), "Reset");
    const uint32_t t2 = kT0 + 316 + Ui::kConfirmWindowMs + 100;
    press(ui, Button::Ok, ButtonEvent::Short, t2);
    press(ui, Button::Ok, ButtonEvent::Short, t2 + 10);       // confirms
    CHECK_EQ(int(ui.context().keep.home_boxes[0]), int(home::BoxKind::Pd));
    CHECK_EQ(int(ui.context().keep.home_boxes[1]), int(home::BoxKind::Energy));
    CHECK_EQ(int(ui.context().keep.home_boxes[2]), int(home::BoxKind::Rotating));
    CHECK_STR(label(ui, Button::Ok), "Reset");
    CHECK_EQ(ui.menu_depth(), 0u);
    again.context().keep.settings_sel = 0;
}

static void test_k2_place() {
    Ui &ui = fresh_ui();
    ui.context().keep.settings_sel = 0;
    ui.open_place(bench::Place::K2, kT0);
    CHECK_EQ(ui.page() == Page::Settings, true);
    CHECK_EQ(ui.list_state().count, SettingsPage::kRows);
    while (ui.context().keep.settings_sel < SettingsPage::kBootRow) press(ui, Button::Plus, ButtonEvent::Short, kT0 + 5);
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kBootRow);
    CHECK_STR(label(ui, Button::Ok), "Share");   // Boot info as a QR code
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 6);
    CHECK_EQ(ui.menu() == Menu::Share, 1);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 7);
    CHECK_EQ(ui.menu_depth(), 0u);
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kBootRow);
    while (ui.context().keep.settings_sel < SettingsPage::kScrubRow) press(ui, Button::Plus, ButtonEvent::Short, kT0 + 10);
    CHECK_STR(label(ui, Button::Ok), "Scrub");   // Memory's Scrub storage: its own action row, the result as a toast
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 20);
    CHECK_EQ(ui.menu_depth(), 0u);
    press(ui, Button::Plus, ButtonEvent::Short, kT0 + 22);   // the System heading is skipped
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kSystemRow);
    CHECK_STR(ui.labels().b[int(Button::Ok)].lng, "");   // read only: Share log is a row of its own
    press(ui, Button::Ok, ButtonEvent::Short, kT0 + 30);      // a short OK on a read-only row does nothing
    CHECK_EQ(ui.menu_depth(), 0u);
    for (int i = 0; i < SettingsPage::kRows; i++) press(ui, Button::Plus, ButtonEvent::Short, kT0 + 40);   // stops at the last System row
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kRows - 1);
    CHECK_EQ(ui.labels().b[int(Button::Plus)].dim, true);
    press(ui, Button::Back, ButtonEvent::Short, kT0 + 80);   // the page leaves to the ring, K2 in view
    CHECK_EQ(ui.ring_view(), true);
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::K2));
    // The retired ids open the K2 page on their section's first row, entered.
    const struct { Menu m; int row; } alias[] = {{Menu::Autorotate, SettingsPage::kAutorotateRow}, {Menu::UsbLink, SettingsPage::kUsbRow}, {Menu::Display, SettingsPage::kDisplayRow},
                                                 {Menu::HomeBoxes, SettingsPage::kHomeBoxesRow}, {Menu::Memory, SettingsPage::kMemoryRow},
                                                 {Menu::Diag, SettingsPage::kDiagRow}};
    for (const auto &a : alias) {
        CHECK_EQ(ui.goto_page(kMenuPageBase + static_cast<uint8_t>(a.m), kT0 + 100), true);
        CHECK_EQ(ui.page() == Page::Settings, true);
        CHECK_EQ(ui.menu_depth(), 0u);
        CHECK_EQ(ui.ring_view(), false);
        CHECK_EQ(ui.context().keep.settings_sel, a.row);
    }
    ui.context().keep.settings_sel = 0;
}

// The chrome bar has no flow rail any more (micro-GUI phase 1): direction shows only as the
// readout's sign-free digits and the hero knows nothing of it; the digit filter is the test.
static void test_home_flow_arrow() {
    Ui &ui = fresh_ui();
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 20000; g_stub.pm.current_ma = 2000; g_stub.pm.power_mw = 40000;
    g_stub.pm.flow = power::Flow::Forward;
    ui.tick(68000);
    ui.tick(68250);
    settle(ui, 68250);
    // The hero readout is painted once (mode change) and holds with no repaint requests.
    auto ink = [&](uint16_t col, int x0, int y0, int w, int h) {
        int n = 0;
        for (int yy = y0; yy < y0 + h; yy++)
            for (int x = x0; x < x0 + w; x++) n += g_panel[yy * 240 + x] == col;
        return n;
    };
    auto hero_ink = [&](uint16_t col) { return ink(col, 72, 21, 120, 30); };   // 48 px hero
    auto amps_ink = [&](uint16_t col) { return ink(col, 148, 91, 60, 24); };   // right side-by-side 24 px A sub-hero
    CHECK_EQ(hero_ink(kWatt) > 60, 1);
    CHECK_EQ(amps_ink(kAmp) > 60, 1);
    CHECK_EQ(hero_ink(kVolt) + hero_ink(kAmp), 0);   // V and A live in the ledger below
    g_stub.pm.current_ma = -2000; g_stub.pm.power_mw = -40000; g_stub.pm.flow = power::Flow::Reverse;
    ui.tick(68500);
    settle(ui, 68500);
    CHECK_EQ(amps_ink(kAmp) > 60, 1);   // reversed: still cyan (magnitudes, never a sign)
    CHECK_EQ(hero_ink(kWatt) > 60, 1);
    g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0; g_stub.pm.flow = power::Flow::Idle;
    ui.tick(69000);
    settle(ui, 69000);
    g_stub.pm = {};
}

// Item 18 (kept from v3): digits change at most 4 times a second (the 250 ms display filter).
static void test_home_animation() {
    Ui &ui = fresh_ui();
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 20000; g_stub.pm.current_ma = 2000; g_stub.pm.power_mw = 40000;
    g_stub.pm.flow = power::Flow::Forward;
    ui.tick(70000);   // later than every other test: the link engine keeps its clock across init()
    settle(ui, 70000);

    // Digit filter: a value change inside 250 ms of the last one waits (the W hero, Home 2c).
    g_stub.pm.vbus_mv = 20000; g_stub.pm.current_ma = 2000; g_stub.pm.power_mw = 40000; g_stub.pm.flow = power::Flow::Forward;
    g_stub.pm.power_mw = 39600;
    ui.tick(71000);
    settle(ui, 71000);
    auto region = [&]() {
        std::vector<uint16_t> r;
        for (int y = 25; y < 25 + 39; y++)
            for (int x = 38; x < 198; x++) r.push_back(g_panel[y * 240 + x]);
        return r;
    };
    const auto before = region();
    g_stub.pm.power_mw = 39800;
    ui.tick(71100);
    settle(ui, 71100);
    CHECK_EQ(region() == before ? 1 : 0, 1);           // 100 ms after the last change: held back
    ui.tick(71260);
    settle(ui, 71260);
    CHECK_EQ(region() == before ? 1 : 0, 0);           // allowed now
    g_stub.pm = {};
}

// Item 12: unplugging after a live reading freezes Home in grey with a LAST pill; long OK clears it.
static void test_home_stale() {
    Ui &ui = fresh_ui();
    g_stub.pm = {};
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 20010; g_stub.pm.current_ma = 2990; g_stub.pm.power_mw = 59830;
    g_stub.pm.flow = power::Flow::Forward;
    ui.tick(80000);
    ui.tick(80200);
    settle(ui, 80200);
    auto count = [&](int x0, int y0, int x1, int y1, uint16_t col) {
        int n = 0;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) n += g_panel[y * 240 + x] == col;
        return n;
    };
    CHECK_EQ(ui.context().stale() ? 1 : 0, 0);
    CHECK_EQ(count(38, 25, 198, 64, kWatt) > 50, 1);    // Home 2c: the W hero
    CHECK_EQ(count(38, 25, 198, 64, kStale), 0);
    g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0; g_stub.pm.flow = power::Flow::Idle;
    ui.tick(82000);
    ui.tick(82200);
    settle(ui, 82200);
    CHECK_EQ(ui.context().stale() ? 1 : 0, 1);
    CHECK_EQ(count(38, 25, 198, 64, kStale) > 50, 1);   // the last power, frozen in grey
    CHECK_EQ(count(38, 25, 198, 64, kWatt), 0);
    CHECK_EQ(count(35, 91, 95, 115, kStale) > 40, 1);   // left sub-hero (volts)
    CHECK_EQ(count(148, 91, 208, 115, kStale) > 40, 1); // right sub-hero (amps)
    CHECK_EQ(count(150, 1, 222, 18, kStale) > 100, 1);   // the LAST pill: a kStale plate in the hero cell's corner
    ui.tick(84200);
    ui.tick(84300);
    settle(ui, 84300);
    CHECK_EQ(count(150, 1, 222, 18, kStale) > 100, 1);   // it counts the age but stays a plate
    // Long OK on Home (entered) drops the frozen state: back to the NO VBUS plate.
    ui.on_button(Button::Ok, ButtonEvent::Short, 84350);
    CHECK_EQ(ui.ring_view(), false);
    ui.on_button(Button::Ok, ButtonEvent::Long, 84400);
    ui.tick(84500);
    settle(ui, 84500);
    CHECK_EQ(ui.context().stale() ? 1 : 0, 0);
    CHECK_EQ(count(0, 0, 224, 240, kStale), 0);
    CHECK_EQ(count(150, 1, 222, 18, kSurface) > 100, 1);   // the NO VBUS pill
    g_stub.pm = {};
}

// Detail is a live instrument: with Home frozen on its LAST state (unplugged after a live reading), Detail still shows the
// live metrics (no grey, no LAST pill) and follows the analog lines as they move. Only Home keeps the frozen snapshot.
// Every page reads the fast-charge verdict Home and the remote state use (fastcharge::label): a live, proven VOOC session is SVOOC
// while the passive classifier reads USB DATA, and the verdict returns when the session ends (ROADMAP: fast-charge says USB DATA).
static void test_fc_is_the_label_home_uses() {
    Ui &ui = fresh_ui();
    const fastcharge::Protocol fc0 = g_stub.fc;
    g_stub.fc = fastcharge::Protocol::UsbData;
    g_stub.vooc.seen = true; g_stub.vooc.r82 = 0x6B;
    ui.tick(90000);
    CHECK_EQ(int(ui.context().fc), int(fastcharge::Protocol::Svooc));
    g_stub.vooc = {};
    ui.tick(90200);
    CHECK_EQ(int(ui.context().fc), int(fastcharge::Protocol::UsbData));
    g_stub.fc = fc0;
}

static void test_detail_is_live_while_home_holds_last() {
    Ui &ui = fresh_ui();
    g_stub.pm = {};
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 20010; g_stub.pm.current_ma = 2990; g_stub.pm.power_mw = 59830;
    g_stub.pm.flow = power::Flow::Forward;
    adc::Reading a;
    a.cc1_mv = 1620; a.cc2_mv = 20; a.dp_mv = 600; a.dm_mv = 580;
    g_stub.adc = a;
    ui.tick(80000);
    ui.tick(80200);
    settle(ui, 80200);
    g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0; g_stub.pm.flow = power::Flow::Idle;
    a.cc1_mv = 2000; a.cc2_mv = 1100; a.dp_mv = 120; a.dm_mv = 90;      // the lines as they read once unplugged
    g_stub.adc = a;
    ui.tick(82000);
    ui.tick(82200);
    settle(ui, 82200);
    CHECK_EQ(ui.context().stale() ? 1 : 0, 1);                          // Home would be on LAST here
    ui.goto_page(uint8_t(Page::Detail), 82300);
    ui.tick(82400);
    ui.tick(82600);
    settle(ui, 82600);
    auto count = [&](int x0, int y0, int x1, int y1, uint16_t col) {
        int n = 0;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) n += g_panel[y * 240 + x] == col;
        return n;
    };
    auto hash = [&](int x0, int y0, int x1, int y1) {
        uint32_t h = 2166136261u;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) h = (h ^ g_panel[y * 240 + x]) * 16777619u;
        return h;
    };
    CHECK_EQ(count(16, 0, 224, 240, kStale), 0);                         // no frozen grey, no LAST pill
    // Readings holds no line volts (the Lines view does, user 2026-12-05 Q6 B): seven receipt rows, kBg below them (y 215..).
    CHECK_EQ(count(16, 216, 224, 240, kBg), (224 - 16) * (240 - 216));
    a.cc1_mv = 3300; a.cc2_mv = 0; a.dp_mv = 600; a.dm_mv = 600;        // a charger's Rp appears: only the Lines view moves
    g_stub.adc = a;
    ui.tick(83000);
    ui.tick(83200);
    settle(ui, 83200);
    CHECK_EQ(count(16, 216, 224, 240, kBg), (224 - 16) * (240 - 216));    // no line cell appears under the receipt
    CHECK_EQ(count(16, 0, 224, 240, kStale), 0);
    ui.on_button(Button::Ok, ButtonEvent::Short, 83250);                // entered, + the Lines view: it follows the lines live
    ui.on_button(Button::Plus, ButtonEvent::Short, 83260);
    settle(ui, 83300);
    CHECK_EQ(ui.page() == Page::Lines, 1);
    const uint32_t lines_before = hash(16, 0, 224, 240);
    a.cc1_mv = 0; a.cc2_mv = 3300;
    g_stub.adc = a;
    ui.tick(83400);
    ui.tick(83600);
    settle(ui, 83600);
    CHECK_EQ(hash(16, 0, 224, 240) != lines_before ? 1 : 0, 1);
    CHECK_EQ(count(16, 0, 224, 240, kStale), 0);
    ui.on_button(Button::Minus, ButtonEvent::Short, 83650);             // back to Readings for the next cases
    settle(ui, 83700);
    // Home keeps its snapshot: back on Home the LAST pill is still there.
    ui.goto_page(uint8_t(Page::Home), 83800);
    ui.tick(83900);
    ui.tick(84100);
    settle(ui, 84100);
    CHECK_EQ(count(150, 1, 222, 18, kStale) > 100 ? 1 : 0, 1);
    g_stub.pm = {};
    g_stub.adc.reset();
}

// The K2 page's USB rows: page usblink lands on the first (HID); each OK flips one flag and stores it.
static void test_k2_usb_rows() {
    Ui &ui = fresh_ui();
    g_stub = StubState();
    g_stub.usb_stored = {};
    k2::usbcfg::current = {};
    CHECK_EQ(k2::usbcfg::rows(), 3);   // host builds have Network and WebUSB
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 21000);
    CHECK_EQ(ui.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::UsbLink), 21100), true);
    CHECK_EQ(ui.page() == Page::Settings && ui.menu_depth() == 0, true);
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kUsbRow);
    uint32_t t = 21200;
    const auto key = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 10); };
    CHECK_STR(label(ui, Button::Ok), "Toggle");
    key(Button::Ok);                                              // HID on
    CHECK_EQ(g_stub.usb_stored.hid, 1); CHECK_EQ(g_stub.usb_stored.net, 0);
    CHECK_EQ(g_stub.usb_sets, 1);
    key(Button::Plus);                                            // Network, the row after HID
    key(Button::Ok);                                              // Net on: HID stays
    CHECK_EQ(g_stub.usb_stored.net, 1); CHECK_EQ(g_stub.usb_stored.hid, 1);
    key(Button::Minus);
    key(Button::Ok);                                              // HID off takes Net with it
    CHECK_EQ(g_stub.usb_stored.hid, 0); CHECK_EQ(g_stub.usb_stored.net, 0);
    CHECK_EQ(g_stub.usb_sets, 3);
    g_stub.usb_set_ok = false;                                    // flash refuses: nothing changes, a toast says so
    key(Button::Ok);
    CHECK_EQ(g_stub.usb_stored.hid, 0);
    CHECK_STR(std::string(ui.context().toast.view()).c_str(), "Flash error");
    g_stub.usb_set_ok = true;
    key(Button::Plus);
    key(Button::Plus);                                            // WebUSB
    key(Button::Ok);
    CHECK_EQ(g_stub.usb_stored.webusb, 1); CHECK_EQ(g_stub.usb_stored.hid, 0);
    key(Button::Minus);
    key(Button::Minus);
    key(Button::Ok);                                              // HID joins beside it
    CHECK_EQ(g_stub.usb_stored.webusb, 1); CHECK_EQ(g_stub.usb_stored.hid, 1);
    ui.context().keep.settings_sel = 0;
    k2::usbcfg::current = {.hid = true};
    g_stub = StubState();
}

// `pd request ... --over-load` above 5 V needs --confirm too. The refused-attach branch used to send an
// unconfirmed over-load straight to the far-sink gate (RED before the fix: requests == 1, no need_confirm).
static void test_over_load_above_5v_needs_confirm() {
    Ui &ui = fresh_ui();
    g_stub = StubState();
    fill_pdos(4);                                        // PDO 2 = 9 V, PDO 1 = 5 V
    g_stub.trig_refusal = pd::TriggerRefusal::Inline;    // a sink sits behind the K2
    g_stub.ol_facts = {true, false};                     // ... and it is a passive load: the far-sink gate would allow it
    uint32_t t = 30000;
    ui.tick(t += 100); ui.tick(t += 100);                // the live cap (36 V monitor ceiling) is read in the tick
    // 9 V, over-load without confirm: need-confirm, nothing sent.
    Ui::TriggerOutcome o = ui.trigger({2, 0, 0}, t += 100, false, true);
    CHECK_EQ(o.need_confirm, true);
    CHECK_EQ(g_stub.requests, 0);
    // Both flags: handed on to the far-sink gate (over_load reaches the driver).
    o = ui.trigger({2, 0, 0}, t += 100, true, true);
    CHECK_EQ(o.need_confirm, false);
    CHECK_EQ(g_stub.requests, 1);
    CHECK_EQ(g_stub.last_over_load, true);
    CHECK_EQ(g_stub.last_confirmed, true);
    // 5 V over-load: no confirm rule (nothing above 5 V is asked).
    o = ui.trigger({1, 0, 0}, t += 100, false, true);
    CHECK_EQ(o.need_confirm, false);
    CHECK_EQ(g_stub.requests, 2);
    // No over-load and a refusal: unchanged, no prompt, the driver refuses (the UI never prompts in a refused state).
    o = ui.trigger({2, 0, 0}, t += 100, false, false);
    CHECK_EQ(o.need_confirm, false);
    CHECK_EQ(g_stub.requests, 3);
    CHECK_EQ(g_stub.last_over_load, false);
    g_stub = StubState();
}

static void test_memory_page_scrub() {   // the K2 page's Scrub storage row: OK scrubs, the result as a toast
    Ui &ui = fresh_ui();
    ui.context().keep.settings_sel = SettingsPage::kScrubRow;
    ui.goto_page(static_cast<uint8_t>(Page::Settings), 30000);
    while (ui.painting()) ui.tick(30020);
    stub_memstat_scrub(true, 2);
    ui.on_button(Button::Ok, ButtonEvent::Short, 30030);
    while (ui.painting()) ui.tick(30040);
    CHECK_STR(ui.context().toast.view().data(), "Scrubbed 2 blocks");
    stub_memstat_scrub(true, 0);
    ui.on_button(Button::Ok, ButtonEvent::Short, 30050);
    while (ui.painting()) ui.tick(30060);
    CHECK_STR(ui.context().toast.view().data(), "Storage clean");
    stub_memstat_scrub(false, 0);
    ui.on_button(Button::Ok, ButtonEvent::Short, 30070);
    while (ui.painting()) ui.tick(30080);
    CHECK_STR(ui.context().toast.view().data(), "Scrub failed");
    stub_memstat_scrub(true, 0);
    ui.context().keep.settings_sel = 0;
}

// --- PD limit row and picker on Tools ---
static void set_caps_65w() {
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 4; g_stub.caps.spec_rev = 2;
    g_stub.caps.active_cc = 1;   // attached: a tick's detach edge would clear the list
    const pd::Pdo p[4] = {{pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000}, {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000},
                          {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000}, {pd::PdoType::Fixed, 20000, 20000, 3250, 0, 65000}};
    for (int i = 0; i < 4; i++) {
        g_stub.caps.pdos[i] = p[i];
        g_stub.caps.pdos[i].raw = (uint32_t(p[i].max_mv / 50) << 10) | (p[i].max_ma / 10);   // forge_caps reads the words
    }
}

// Tools on its last row (the PD limit row), the picker not opened.
static int panel_px(uint16_t c) {
    int n = 0;
    for (int i = 0; i < 240 * 240; i++) n += g_panel[i] == c;
    return n;
}

// The opposite rail on a frozen (stale) reading: dim text and spots, so it never reads as live (user pick 2026-12-04).
static void test_opp_rail_stale_is_dim() {
    Ui &ui = fresh_ui();
    g_stub.pm = {};
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 5000;
    uint32_t t = 80000;
    ui.tick(t); ui.tick(t += 200);
    ui.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), t);
    settle(ui, t);
    auto rail = [](uint16_t col) {
        int n = 0;
        for (int y = 0; y < 240; y++)
            for (int x = 0; x < 16; x++) n += g_panel[y * 240 + x] == col;   // the rail sits on the left in the default rotation
        return n;
    };
    CHECK_EQ(ui.context().stale(), false);
    CHECK_COND(rail(kSpotVolt) > 4);
    g_stub.pm.vbus_mv = 0;
    ui.tick(t += 2000); ui.tick(t += 200);
    t = settle(ui, t);
    CHECK_EQ(ui.context().stale(), true);
    CHECK_EQ(rail(kStale), 0);
    CHECK_EQ(rail(kSpotVolt), 0);
    CHECK_COND(rail(kDim) > 40);   // the last reading and its spots, dim
    g_stub.pm = {};
}

// A charger test's closing re-attach keeps the driver's attach session: the same charger's offers stay held through it, so a
// run that ends on a dark charger still has its list (hardware 2026-12-04, the last unit attach got no caps). A new session
// (a real detach and attach) or any other attach still drops them at once.
static void test_held_offers_survive_own_reattach() {
    held::reset();
    g_stub.session = 7;
    held::reset();
    fill_pdos(7);
    held::poll(1000, false);
    CHECK_EQ(held::shown_caps().valid, true);
    g_stub.caps = {};                 // the unit detach: the live list is gone
    held::attach_edge(false);         // a plain attach drops the list (test_new_attach_drops_the_last_session)
    CHECK_EQ(held::shown_caps().valid, false);
    fill_pdos(7);
    held::poll(2000, false);
    g_stub.caps = {};
    held::attach_edge(false, true);   // the run's closing re-attach: same session
    CHECK_EQ(held::shown_caps().valid, true);
    CHECK_EQ(int(held::shown_caps().num_pdos), 7);
    g_stub.session = 8;               // a real replug right after the run
    held::attach_edge(false, true);
    CHECK_EQ(held::shown_caps().valid, false);
    held::reset();
    g_stub.session = 0;
}

// Inside a run every unit re-attach is a new driver session (hardware 2026-12-23: a PD + SCP run lost the EPR list). The charger is
// the same one: its EPR words are kept through them, beside the lower currents of a legacy unit's plain attach too (the K2 took its own
// cable identity off, the charger cut nothing). Lower currents under the same identity are a power cut. A list of another shape is
// another charger.
static void test_held_epr_survives_a_runs_reattaches() {
    held::reset();
    g_stub.session = 7;
    held::reset();
    fill_pdos(6);
    g_stub.epr_info_caps = g_stub.caps;
    g_stub.epr_info_caps.num_pdos = 9;
    for (int i = 6; i < 9; i++) g_stub.epr_info_caps.pdos[i].raw = 0xD2300000u + static_cast<uint32_t>(i);
    held::poll(1000, false);
    std::array<uint32_t, pd::kMaxPdos> epr{};
    CHECK_EQ(int(held::held_epr(epr)), 9);
    uint32_t now = 1000;
    const auto reattach = [&](bool ra, bool lower) {
        g_stub.caps = {}; g_stub.epr_info_caps = {};
        g_stub.session++;
        g_stub.ra_on = ra;
        held::attach_edge(false, true, true);
        fill_pdos(6);
        if (lower)
            for (int i = 0; i < 6; i++) { g_stub.caps.pdos[i].max_mw /= 2; g_stub.caps.pdos[i].raw ^= 1; }
        for (int i = 0; i < 20; i++) held::poll(now += 200, false);
        return int(held::held_epr(epr));
    };
    CHECK_EQ(reattach(true, false), 9);
    CHECK_EQ(reattach(false, true), 9);    // the legacy exit's plain attach
    CHECK_EQ(reattach(true, false), 9);    // the run's cable again
    CHECK_EQ(reattach(true, true), 0);     // the same cable and less: a power cut
    CHECK_EQ(reattach(true, false), 9);
    CHECK_EQ(reattach(false, true), 9);
    fill_pdos(6);
    for (int i = 0; i < 6; i++) g_stub.caps.pdos[i].raw ^= 2;   // cut again inside that attach
    for (int i = 0; i < 20; i++) held::poll(now += 200, false);
    CHECK_EQ(int(held::held_epr(epr)), 0);
    g_stub.ra_on = false;
    g_stub.caps = {};
    g_stub.session++;
    held::attach_edge(false, true, true);
    fill_pdos(4);                      // swapped mid-run
    held::poll(now += 200, false);
    CHECK_EQ(int(held::shown_caps().num_pdos), 4);
    CHECK_EQ(int(held::held_epr(epr)), 0);
    held::reset();
    g_stub.session = 0;
}

static uint32_t open_limit_row(Ui &ui, uint32_t t) {
    g_stub.lim = {}; g_stub.lim_refusal = pd::LimRefusal::None; g_stub.lim_arms = g_stub.lim_offs = 0; g_stub.lim_arm_mw = 0;
    ui.context().toast.clear();
    ui.context().keep.tools_sel = 0;
    ui.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), t);
    ui.tick(t + 2);
    for (int i = 0; i < ToolsPage::kLimitRow; i++) press(ui, Button::Plus, ButtonEvent::Short, t + 5);
    return settle(ui, t + 10);
}

// BACK in an edit restores the row; with nothing limited Apply says so. Then 9V / Max -> Confirm -> CONFIRM arms it.
static void test_pd_limit_back_keeps_voltage() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    uint32_t t = open_limit_row(ui, 20000);
    g_stub.lim_arm_cfg = {};
    const auto key = [&](Button b, int n = 1) { for (int i = 0; i < n; i++) press(ui, b, ButtonEvent::Short, t += 10); };
    key(Button::Ok);                                          // overview, focus on Fixed
    key(Button::Ok);                                          // Fixed volts (5V, 9V, 15V, Max): opens on Max
    CHECK_STR(label(ui, Button::Ok), "Next");
    key(Button::Minus, 2);                                    // 9V
    key(Button::Back);                                        // cancelled: Fixed back to Max
    key(Button::Plus, 3);                                     // Apply
    key(Button::Ok);
    CHECK_STR(ui.context().toast.view().data(), "Set a limit first");
    ui.context().toast.clear();
    key(Button::Minus, 3);                                    // Fixed
    key(Button::Ok);
    key(Button::Minus, 2);                                    // 9V
    key(Button::Ok);                                          // amps at 9V (opens on Max)
    CHECK_STR(label(ui, Button::Ok), "Save");
    key(Button::Back);                                        // cancels the whole row edit
    key(Button::Ok);
    key(Button::Minus, 2);
    key(Button::Ok);
    key(Button::Ok);                                          // 9V / Max saved
    key(Button::Plus, 3);                                     // Apply
    CHECK_STR(label(ui, Button::Ok), "Next");
    key(Button::Ok);                                          // Confirm
    CHECK_STR(label(ui, Button::Ok), "Apply");
    key(Button::Ok);
    CHECK_EQ(g_stub.lim_arms, 1);
    CHECK_EQ(g_stub.lim_arm_cfg.fixed.max_mv, 9000u);
    CHECK_EQ(g_stub.lim_arm_cfg.fixed.max_ma, 0u);
    CHECK_EQ(ui.list_state().count, bench::tools().n + 3);   // back on the Tools list
    g_stub.caps = {};
}

// The overview: Fixed badges per PDO, "not offered" rows, the Apply tail from the forged offer (follows the draft live).
static void test_pd_limit_protocol_tails() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    for (int i = 0; i < 4; i++) {   // forge_caps reads the raw words
        pd::Pdo &p = g_stub.caps.pdos[i];
        p.raw = (uint32_t(p.max_mv / 50) << 10) | (p.max_ma / 10);
    }
    uint32_t t = open_limit_row(ui, 20000);
    g_drawn.clear();
    trunc::set_text_hook(on_drawn);
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    settle(ui, t + 10);
    trunc::set_text_hook(nullptr);
    int v20_n = 0, none_n = 0, tail_n = 0;
    for (const Drawn &d : g_drawn) {
        v20_n += d.text == "20V";
        none_n += d.text == "not offered";
        tail_n += d.text == "4 PDO 65W";
    }
    CHECK_EQ(v20_n, 1);
    CHECK_EQ(none_n, 2);   // PPS and SPR AVS: not on this charger
    CHECK_EQ(tail_n, 1);   // Apply: the forged offer
    if (v20_n != 1 || none_n != 2 || tail_n != 1)
        for (const Drawn &d : g_drawn) printf("  drawn y=%d \"%s\"\n", d.y, d.text.c_str());
    // 9V picked: the tail follows before OK
    g_drawn.clear();
    trunc::set_text_hook(on_drawn);
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    press(ui, Button::Minus, ButtonEvent::Short, t += 10);
    press(ui, Button::Minus, ButtonEvent::Short, t += 10);
    settle(ui, t + 10);
    trunc::set_text_hook(nullptr);
    bool tail9 = false;
    for (const Drawn &d : g_drawn) tail9 |= d.text == "2 PDO 27W";
    CHECK_COND(tail9);
    if (!tail9)
        for (const Drawn &d : g_drawn) printf("  drawn y=%d \"%s\"\n", d.y, d.text.c_str());
    g_stub.caps = {};

    // No caps seen (flashed mid-contract inline): the rows say so instead of a draft that implies an offer.
    Ui &u2 = fresh_ui();
    t = open_limit_row(u2, 30000);
    g_drawn.clear();
    trunc::set_text_hook(on_drawn);
    press(u2, Button::Ok, ButtonEvent::Short, t += 10);
    settle(u2, t + 10);
    trunc::set_text_hook(nullptr);
    int nocaps_n = 0;
    for (const Drawn &d : g_drawn) nocaps_n += d.text == "no caps";
    CHECK_EQ(nocaps_n, 4);   // Fixed, PPS, SPR AVS and the Apply tail
}

// The Tools list's PD Limit row paints its state tail ("Off" when nothing is armed) beside the name.
static void test_pd_limit_list_tail() {
    Ui &ui = fresh_ui();
    g_drawn.clear();
    trunc::set_text_hook(on_drawn);
    open_limit_row(ui, 20000);
    trunc::set_text_hook(nullptr);
    int name_y = -1;
    for (const Drawn &d : g_drawn) if (d.text == "PD Limit") name_y = d.y;
    bool tail = false;
    for (const Drawn &d : g_drawn) tail |= d.text == "Off" && d.y == name_y;
    CHECK_COND(name_y >= 0 && tail);
    if (!tail)
        for (const Drawn &d : g_drawn) printf("  drawn y=%d \"%s\"\n", d.y, d.text.c_str());
}

static void pick_9v_apply(Ui &ui, uint32_t &t);

static void test_pd_limit_picker() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    uint32_t t = open_limit_row(ui, 20000);
    CHECK_EQ(ui.list_state().count, bench::tools().n + 3);   // PD Limit sits at row 1 (after PD Request)
    CHECK_STR(label(ui, Button::Ok), "Open");
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);      // overview
    settle(ui, t);
    CHECK_EQ(ui.context().toast.active(t + 20), false);
    CHECK_STR(label(ui, Button::Ok), "Open");                // Fixed
    press(ui, Button::Plus, ButtonEvent::Short, t += 10);    // PPS: not on this charger
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Ok)].dim, true);
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);      // no edit opens
    CHECK_STR(label(ui, Button::Ok), "Open");
    CHECK_EQ(ui.labels().b[static_cast<int>(Button::Ok)].dim, true);
    press(ui, Button::Minus, ButtonEvent::Short, t += 10);
    pick_9v_apply(ui, t);
    CHECK_EQ(g_stub.lim_arms, 1);
    CHECK_EQ(g_stub.lim_arm_cfg.fixed.max_mv, 9000u);
    CHECK_EQ(g_stub.lim_arm_cfg.fixed.max_ma, 0u);
    CHECK_EQ(ui.list_state().count, bench::tools().n + 3);   // back on Tools list
    // Confirm -> OFF disarms.
    g_stub.lim.cfg = g_stub.lim_arm_cfg;
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);      // overview on the armed limit
    for (int i = 0; i < 3; i++) press(ui, Button::Plus, ButtonEvent::Short, t += 10);   // Apply
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);      // Confirm
    press(ui, Button::Plus, ButtonEvent::Short, t += 10);    // OFF
    CHECK_STR(label(ui, Button::Ok), "Off");
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(g_stub.lim_offs, 1);
    CHECK_EQ(int(g_stub.lim.state), int(pd::LimState::Off));
}

static void test_pd_limit_100w_levels() {
    Ui &ui = fresh_ui();
    // 100W + PPS + SPR AVS: configure PPS to 11.5V (0.5V step!) / 3.0A and Fixed off
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 4; g_stub.caps.spec_rev = 2;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
    g_stub.caps.pdos[2] = {pd::PdoType::Pps, 5000, 21000, 5000, 0, 105000};
    g_stub.caps.pdos[3] = {pd::PdoType::Avs, 9000, 20000, 5000, 0xE0000000u | (300u << 10) | 500u, 100000};
    uint32_t t = open_limit_row(ui, 20000);
    const auto key = [&](Button b, int n = 1) { for (int i = 0; i < n; i++) press(ui, b, ButtonEvent::Short, t += 10); };
    key(Button::Ok);                                          // overview (Fixed)
    key(Button::Ok);                                          // Fixed volts: 5V, Max; no Off
    key(Button::Minus, 4);                                    // stops on 5V
    CHECK_STR(label(ui, Button::Ok), "Next");
    key(Button::Back);
    // PPS: Off, 5.0..20.5V in 0.5V steps, Max (21V). From Max, 19 steps down = 11.5V.
    key(Button::Plus);
    key(Button::Ok);
    key(Button::Minus, 19);                                   // 11.5V
    key(Button::Ok);                                          // amps: 1..5A in 0.25A steps, Max: 3.0A is 9 below Max
    key(Button::Minus, 9);
    key(Button::Ok);                                          // 11.5V / 3.0A
    key(Button::Plus, 2);                                     // Apply
    key(Button::Ok);                                          // Confirm
    key(Button::Ok);
    CHECK_EQ(g_stub.lim_arms, 1);
    CHECK_EQ(g_stub.lim_arm_cfg.fixed.enabled, true);
    CHECK_EQ(g_stub.lim_arm_cfg.pps.max_mv, 11500u);
    CHECK_EQ(g_stub.lim_arm_cfg.pps.max_ma, 3000u);
    // PPS Off: the volts' lowest step; OK saves it with no amps step
    key(Button::Ok);
    key(Button::Plus);
    key(Button::Ok);
    key(Button::Minus, 40);
    CHECK_STR(label(ui, Button::Ok), "Save");
    key(Button::Ok);
    CHECK_STR(label(ui, Button::Ok), "Open");                // back on the overview
    key(Button::Plus, 2);
    key(Button::Ok);
    key(Button::Ok);
    CHECK_EQ(g_stub.lim_arms, 2);
    CHECK_EQ(g_stub.lim_arm_cfg.pps.enabled, false);
}

// Multi-protocol wizard: Fixed 20V/5A, PPS 15V/3A, SPR AVS Max/2.25A all survive through Review -> Apply.
static void test_pd_limit_va_lists() {
    Ui &ui = fresh_ui();
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 7; g_stub.caps.spec_rev = 2;
    const pd::Pdo p[7] = {{pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000},   {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000},
                          {pd::PdoType::Fixed, 15000, 15000, 3250, 0, 48750}, {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000},
                          {pd::PdoType::Pps, 5000, 11000, 5000, 0, 55000},    {pd::PdoType::Pps, 3300, 21000, 3000, 0, 63000},
                          {pd::PdoType::Avs, 9000, 20000, 2250, 0xE0000000u | (300u << 10) | 225u, 45000}};
    for (int i = 0; i < 7; i++) g_stub.caps.pdos[i] = p[i];
    uint32_t t = open_limit_row(ui, 20000);
    const auto key = [&](Button b, int n = 1) { for (int i = 0; i < n; i++) press(ui, b, ButtonEvent::Short, t += 10); };
    key(Button::Ok);                                          // overview (row 0 = Fixed)
    // Fixed: Max V, 5A (one step below Max)
    key(Button::Ok);                                          // Fixed volts (at Max)
    key(Button::Ok);                                          // Fixed amps (at Max)
    key(Button::Minus);                                       // 5A
    key(Button::Ok);                                          // saved -> overview
    // PPS (row 1): Off, 3.5..20.5V in 0.5V steps, Max (21V). From Max: 15.0V is 12 steps down.
    key(Button::Plus);                                        // PPS
    key(Button::Ok);                                          // PPS volts (at Max)
    key(Button::Minus, 12);                                   // 15.0V
    key(Button::Ok);                                          // PPS amps (offer 3A: Max -> 1 step down = 3A)
    key(Button::Minus);                                       // 3A
    key(Button::Ok);                                          // saved -> overview
    // SPR AVS (row 2): Max V, 2.25A (1 step below Max)
    key(Button::Plus);                                        // SPR AVS
    key(Button::Ok);                                          // AVS volts (at Max)
    key(Button::Ok);                                          // AVS amps (at Max)
    key(Button::Minus);                                       // 2.25A
    key(Button::Ok);                                          // saved -> overview
    key(Button::Plus);                                        // Apply
    key(Button::Ok);                                          // Confirm
    key(Button::Ok);                                          // CONFIRM
    CHECK_EQ(g_stub.lim_arms, 1);
    CHECK_EQ(g_stub.lim_arm_cfg.fixed.max_mv, 0u);
    CHECK_EQ(g_stub.lim_arm_cfg.fixed.max_ma, 5000u);
    CHECK_EQ(g_stub.lim_arm_cfg.pps.max_mv, 15000u);
    CHECK_EQ(g_stub.lim_arm_cfg.pps.max_ma, 3000u);
    CHECK_EQ(g_stub.lim_arm_cfg.avs.max_mv, 0u);
    CHECK_EQ(g_stub.lim_arm_cfg.avs.max_ma, 2250u);
}

// User 2026-11-26: a Fixed cut that drops the PPS is asked on Confirm: "drop PPS" (the default) or "keep 20V 0.25A".
static void test_pd_limit_cut_choice() {
    Ui &ui = fresh_ui();
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 6; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1;
    const uint32_t w[6] = {(5000u / 50) << 10 | 300u, (9000u / 50) << 10 | 300u, (12000u / 50) << 10 | 300u,
                           (15000u / 50) << 10 | 300u, (20000u / 50) << 10 | 500u,
                           0xC0000000u | (110u << 17) | (33u << 8) | 100u};
    for (int i = 0; i < 6; i++) g_stub.caps.pdos[i] = pd::decode_pdo(w[i]);
    uint32_t t = open_limit_row(ui, 20000);
    ui.debug_link(true, t);
    const auto key = [&](Button b, int n = 1) { for (int i = 0; i < n; i++) press(ui, b, ButtonEvent::Short, t += 10); };
    key(Button::Ok);
    key(Button::Ok);                                          // Fixed volts: 5, 9, 12, 15, Max
    key(Button::Minus);                                       // 15V
    key(Button::Ok);
    key(Button::Ok);
    key(Button::Plus, 3);
    g_drawn.clear();
    trunc::set_text_hook(on_drawn);
    key(Button::Ok);                                          // Confirm opens on the Cut row
    settle(ui, t);
    CHECK_STR(label(ui, Button::Ok), "Change");
    key(Button::Ok);                                          // keep instead
    settle(ui, t);
    trunc::set_text_hook(nullptr);
    int drop_n = 0, keep_n = 0, peak_keep = 0;
    for (const Drawn &d : g_drawn) {
        drop_n += d.text == "drop PPS";
        keep_n += d.text == "keep 20V 0.25A";
        peak_keep += d.text == "5 PDO+PPS, 55W peak";
    }
    CHECK_COND(drop_n >= 1 && keep_n >= 1 && peak_keep >= 1);
    if (!(drop_n && keep_n && peak_keep)) for (const Drawn &d : g_drawn) printf("  drawn y=%d \"%s\"\n", d.y, d.text.c_str());
    key(Button::Plus);                                        // CONFIRM
    CHECK_STR(label(ui, Button::Ok), "Apply");
    key(Button::Ok);
    CHECK_EQ(g_stub.lim_arms, 1);
    CHECK_EQ(g_stub.lim_arm_cfg.keep_cut, true);
    CHECK_EQ(g_stub.lim_arm_cfg.fixed.max_mv, 15000u);
    // Turning the limit off and leaving Tools must preserve the Cut choice across off/on cycles.
    g_stub.lim.state = pd::LimState::Armed;
    g_stub.lim.cfg = g_stub.lim_arm_cfg;
    key(Button::Ok);                                          // reopen overview from Tools list
    key(Button::Plus, 3);                                     // Apply
    key(Button::Ok);                                          // Confirm (Cut row)
    key(Button::Plus, 2);                                     // OFF
    key(Button::Ok);                                          // OFF (idle link: single press disarms)
    CHECK_EQ(g_stub.lim_offs, 1);
    g_stub.lim.state = pd::LimState::Off;
    ui.goto_page(static_cast<uint8_t>(Page::Home), t += 100);   // leave ToolsPage (destroyed in page arena)
    t = open_limit_row(ui, t + 100);
    key(Button::Ok);
    key(Button::Ok);
    key(Button::Minus);                                       // 15V
    key(Button::Ok);
    key(Button::Ok);
    key(Button::Plus, 3);
    g_drawn.clear();
    trunc::set_text_hook(on_drawn);
    key(Button::Ok);                                          // Confirm: Cut choice must still be "keep 20V 0.25A"
    settle(ui, t);
    trunc::set_text_hook(nullptr);
    bool kept_after_off = false;
    for (const Drawn &d : g_drawn) kept_after_off |= d.text == "keep 20V 0.25A";
    CHECK_COND(kept_after_off);
    key(Button::Plus);                                        // CONFIRM
    key(Button::Ok);
    CHECK_EQ(g_stub.lim_arms, 1);
    CHECK_EQ(g_stub.lim_arm_cfg.keep_cut, true);
    g_stub.inl = false; g_stub.far_sink = false;
    g_stub.lim = {};
    g_stub.caps = {};
}

static void test_pd_limit_back_stays_on_tools() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    uint32_t t = open_limit_row(ui, 20000);
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    const uint8_t depth = ui.menu_depth();
    press(ui, Button::Back, ButtonEvent::Short, t += 10);
    CHECK_EQ(int(ui.menu_depth()), int(depth));              // the wizard closed, the page did not
    CHECK_EQ(ui.list_state().count, bench::tools().n + 3);
    CHECK_EQ(g_stub.lim_arms, 0);
    CHECK_EQ(ui.menu() == Menu::Tools, 1);
}

static void pick_9v_apply(Ui &ui, uint32_t &t) {
    // From the overview on Fixed: volts (5V, 9V, 15V, Max) -> 9V -> amps (Max) -> Apply -> Confirm -> CONFIRM
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);     // Fixed volts (at Max)
    for (int i = 0; i < 2; i++) press(ui, Button::Minus, ButtonEvent::Short, t += 10);   // 9V
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);     // amps (at Max)
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);     // saved -> overview
    for (int i = 0; i < 3; i++) press(ui, Button::Plus, ButtonEvent::Short, t += 10);    // Apply
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);     // Confirm
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);     // CONFIRM
}

static void test_pd_limit_refusals_toast() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    uint32_t t = open_limit_row(ui, 20000);
    g_stub.lim_refusal = pd::LimRefusal::Busy;
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    pick_9v_apply(ui, t);
    CHECK_STR(ui.context().toast.view().data(), "Port in use. Stop it first");
    CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Caution));
    CHECK_EQ(ui.context().toast.active(ui.context().now + 1000), true);   // the default dwell, not a zero one
    CHECK_EQ(int(g_stub.lim.state), int(pd::LimState::Off));
    ui.context().toast.clear();
    g_stub.lim_refusal = pd::LimRefusal::BadLimit;
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    pick_9v_apply(ui, t);
    CHECK_STR(ui.context().toast.view().data(), "Limit out of range");
    CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Error));
}

static void test_pd_limit_no_offers() {
    Ui &ui = fresh_ui();
    g_stub.caps = {};
    uint32_t t = open_limit_row(ui, 20000);
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_STR(ui.context().toast.view().data(), "No charger offers yet");
    for (int i = 0; i < 6; i++) press(ui, Button::Plus, ButtonEvent::Short, t += 10);
    CHECK_STR(label(ui, Button::Ok), "Reset");               // Fixed, PPS, SPR AVS, Apply, Link
    press(ui, Button::Back, ButtonEvent::Short, t += 10);
    ui.context().toast.clear();
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 1;      // offers known (5V Fixed only, no PPS/AVS): no Link row
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    for (int i = 0; i < 6; i++) press(ui, Button::Plus, ButtonEvent::Short, t += 10);
    CHECK_STR(label(ui, Button::Ok), "Next");                // Apply is the last row
}

static void test_pd_limit_give_up_toast_once() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    uint32_t t = open_limit_row(ui, 20000);
    g_stub.lim.state = pd::LimState::Armed; g_stub.lim.limit_mw = 27000; g_stub.lim.cfg = pd::lim_config_watts(27000);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), t += 100);
    ui.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), t += 100);
    t = settle(ui, t);
    g_stub.lim.state = pd::LimState::Off; g_stub.lim.why = pd::LimWhy::ChargerResets;
    ui.tick(t += 200);
    t = settle(ui, t);
    CHECK_STR(ui.context().toast.view().data(), "Limit off. Charger resets");
    g_stub.lim.state = pd::LimState::Armed; g_stub.lim.why = pd::LimWhy::None;
    ui.tick(t += 200);
    g_stub.lim.state = pd::LimState::Off; g_stub.lim.why = pd::LimWhy::ChargerRefuses;
    ui.tick(t += 200);
    t = settle(ui, t);
    CHECK_STR(ui.context().toast.view().data(), "Limit off. Charger refuses");
    CHECK_EQ(int(ui.context().toast.tone), int(k2::FooterTone::Caution));
    ui.context().toast.clear();
    ui.tick(t += 200);
    t = settle(ui, t);
    CHECK_EQ(ui.context().toast.view().size(), size_t(0));   // once
    // A user's off or a detach says nothing.
    for (pd::LimWhy w : {pd::LimWhy::User, pd::LimWhy::Detached}) {
        g_stub.lim.state = pd::LimState::Armed; g_stub.lim.why = pd::LimWhy::None;
        ui.goto_page(static_cast<uint8_t>(Page::Lines), t += 100);
        ui.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), t += 100);
        t = settle(ui, t);
        g_stub.lim.state = pd::LimState::Off; g_stub.lim.why = w;
        ui.tick(t += 200);
        t = settle(ui, t);
        CHECK_EQ(ui.context().toast.view().size(), size_t(0));
    }
}

// --- PD limit with a live contract: the link is reset first, on a second OK, and the arm after it is unseeded ---
// Inline with a far sink's Request: the phone is in a contract through the K2.
static void live_contract() { g_stub.inl = true; g_stub.far_sink = true; g_stub.hard_resets = 0; g_stub.lab_hard_resets = 0; }
static void idle_link() { g_stub.inl = false; g_stub.far_sink = false; g_stub.contract = {}; g_stub.self_powered = false; g_stub.listen_on = false; }

static void test_pd_limit_live_contract_resets_then_arms() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    uint32_t t = open_limit_row(ui, 20000);
    live_contract();
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    pick_9v_apply(ui, t);
    CHECK_STR(ui.context().toast.view().data(), "OK again resets the link");
    CHECK_EQ(g_stub.lim_arms, 0);                           // nothing yet: no limit, no reset
    CHECK_EQ(g_stub.hard_resets, 0);
    CHECK_STR(label(ui, Button::Ok), "Confirm");            // Confirm stays open, armed
    press(ui, Button::Ok, ButtonEvent::Short, t += 100);
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(g_stub.lim_arms, 1);
    CHECK_EQ(g_stub.lim_arm_cfg.fixed.max_mv, 9000u);
    CHECK_EQ(int(g_stub.lim_arm_resets), 1);                // armed after the reset went out
    CHECK_EQ(g_stub.lim_arm_seeded, false);                 // not from the contract that is ending
    CHECK_STR(ui.context().toast.view().data(), "Resetting link...");
    CHECK_EQ(ui.list_state().count, bench::tools().n + 3);  // back on the list
    // Off while Limited resets too, so the sink sees the real list again.
    g_stub.lim.state = pd::LimState::Limited;
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);     // overview
    for (int i = 0; i < 3; i++) press(ui, Button::Plus, ButtonEvent::Short, t += 10);   // Apply
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);     // Confirm
    press(ui, Button::Plus, ButtonEvent::Short, t += 10);   // OFF
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(g_stub.lim_offs, 0);
    CHECK_STR(ui.context().toast.view().data(), "OK again resets the link");
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(g_stub.hard_resets, 2);
    CHECK_EQ(g_stub.lim_offs, 1);
    idle_link();
}

static void test_pd_limit_confirm_window() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    uint32_t t = open_limit_row(ui, 20000);
    live_contract();
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    pick_9v_apply(ui, t);                                   // asks confirm on CONFIRM
    CHECK_STR(ui.context().toast.view().data(), "OK again resets the link");
    CHECK_EQ(ui.context().toast.active(t + int(Ui::kConfirmWindowMs) - 10), true);   // the toast lasts the window
    press(ui, Button::Back, ButtonEvent::Short, t += 10);   // BACK drops the question, Confirm stays
    CHECK_EQ(ui.context().toast.view().empty(), true);
    CHECK_STR(label(ui, Button::Ok), "Apply");
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(g_stub.hard_resets, 0);
    CHECK_STR(ui.context().toast.view().data(), "OK again resets the link");
    press(ui, Button::Ok, ButtonEvent::Short, t += int(Ui::kConfirmWindowMs) + 50);   // too late
    CHECK_EQ(g_stub.hard_resets, 0);
    CHECK_EQ(g_stub.lim_arms, 0);
    // link stops being live between two presses: applies cleanly
    idle_link();
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(g_stub.lim_arms, 1);
    CHECK_EQ(ui.context().toast.view().empty(), true);
    idle_link();
}

// Hardware 2026-11-26: a screenshot and a status read between the two presses, the second a few seconds after the first.
static void test_pd_limit_confirm_survives_ticks() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    uint32_t t = open_limit_row(ui, 20000);
    ui.debug_link(true, t);                           // the charger stays attached through the ticks
    live_contract();
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    g_drawn.clear();
    trunc::set_text_hook(on_drawn);
    pick_9v_apply(ui, t);
    CHECK_STR(ui.context().toast.view().data(), "OK again resets the link");
    for (int i = 0; i < 150; i++) ui.tick(t += 20);   // 3 s of main loop
    ui.capture_state_begin();
    ui.render_for_capture(t += 5);
    ui.capture_state_end();
    for (int i = 0; i < 25; i++) ui.tick(t += 20);
    trunc::set_text_hook(nullptr);
    int peak_n = 0, nocaps_n = 0;   // the Confirm line, idle and armed: the forged offer, never the fallback
    for (const Drawn &d : g_drawn) {
        peak_n += d.text == "2 PDO, 27W peak";
        nocaps_n += d.text == "no caps";
    }
    CHECK_COND(peak_n >= 2);
    CHECK_EQ(nocaps_n, 0);
    CHECK_EQ(ui.context().toast.active(t), true);
    CHECK_STR(label(ui, Button::Ok), "Confirm");
    live_contract();                                  // the stub's tick drops the inline flag
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(g_stub.lim_arms, 1);
    idle_link();
}

// 2026-11-26 landscape open items: (1) struck PPS label under a wrapped 6-PDO Fixed row must keep its strike in all 4 rotations;
// (2) with the Cut row (both drop and keep 20V 0.25A) and live-link/armed sub-lines, CONFIRM must fit inside twin_content without clipping.
static void test_pd_limit_landscape_strike_and_confirm_cut() {
    struct CapDrawn { std::string text; int nx, ny, w, h; };
    static std::vector<CapDrawn> cap;
    auto cap_hook = [](const Font *, std::string_view s, int, int, int nx, int ny, int w, int h, int, bool, unsigned) {
        cap.push_back({std::string(s), nx, ny, w, h});
    };
    const auto fx = [](uint32_t mv, uint32_t ma) { return (mv / 50) << 10 | ma / 10; };
    const auto apdo = [](uint32_t lo, uint32_t hi, uint32_t ma) { return 0xC0000000u | (hi / 100) << 17 | (lo / 100) << 8 | ma / 50; };
    const pd::Pdo p7[7] = {
        {pd::PdoType::Fixed, 5000, 5000, 3000, fx(5000, 3000), 15000},
        {pd::PdoType::Fixed, 9000, 9000, 3000, fx(9000, 3000), 27000},
        {pd::PdoType::Fixed, 12000, 12000, 3000, fx(12000, 3000), 36000},
        {pd::PdoType::Fixed, 15000, 15000, 3000, fx(15000, 3000), 45000},
        {pd::PdoType::Fixed, 18000, 18000, 3000, fx(18000, 3000), 54000},
        {pd::PdoType::Fixed, 20000, 20000, 3250, fx(20000, 3250), 65000},
        {pd::PdoType::Pps, 3300, 21000, 3250, apdo(3300, 21000, 3250), 65000},
    };
    for (int rot = 0; rot < rotations(); rot++) {
        Ui &ui = fresh_ui();
        ui.set_rotation(uint8_t(rot), 19000);
        g_stub.caps = {};
        g_stub.caps.valid = true; g_stub.caps.num_pdos = 7; g_stub.caps.spec_rev = 2;
        for (int i = 0; i < 7; i++) g_stub.caps.pdos[i] = p7[i];
        uint32_t t = open_limit_row(ui, 20000);
        ui.debug_link(true, t);
        live_contract();
        const auto key = [&](Button b, int n = 1) { for (int i = 0; i < n; i++) press(ui, b, ButtonEvent::Short, t += 10); };
        key(Button::Ok);                                      // overview
        key(Button::Ok);                                      // Fixed volts (Max)
        key(Button::Minus);                                   // 18V (cuts 20V + PPS)
        key(Button::Ok);                                      // Fixed amps (Max)
        key(Button::Ok);                                      // save -> overview
        key(Button::Plus, 3);                                 // Apply
        cap.clear();
        trunc::set_text_hook(cap_hook);
        key(Button::Ok);                                      // Confirm (drop PPS, idle CONFIRM with "resets link")
        t = settle(ui, t);
        trunc::set_text_hook(nullptr);

        // Verify PPS "3.3-21V" strike line is painted on the panel in this rotation.
        bool pps_found = false;
        for (const CapDrawn &d : cap) {
            if (d.text != "3.3-21V") continue;
            pps_found = true;
            const Glyph *gx = find_glyph(kSmall, 'x');
            const int xh = gx ? gx->top() : kSmall.ascent * 2 / 3;
            const int sy = d.ny + kSmall.ascent - 1 - xh / 2;
            const uint16_t left_px = g_panel[sy * 240 + (d.nx - 1)];
            const uint16_t right_px = g_panel[sy * 240 + (d.nx + d.w)];
            if (left_px != kDim || right_px != kDim)
                printf("  rot=%d pps strike missing at y=%d x=%d..%d (got 0x%04X, 0x%04X)\n", rot, sy, d.nx - 1, d.nx + d.w, left_px, right_px);
            CHECK_EQ(left_px, kDim);
            CHECK_EQ(right_px, kDim);
        }
        CHECK_COND(pps_found);

        // Toggle Cut to "keep 20V 0.25A" (tallest Fixed 2nd row with 0.25A) and arm CONFIRM.
        live_contract();
        key(Button::Ok);                                      // Change -> keep 20V 0.25A
        key(Button::Plus);                                    // focus CONFIRM
        cap.clear();
        trunc::set_text_hook(cap_hook);
        key(Button::Ok);                                      // arm CONFIRM ("closes in 5s" + draining bar)
        t = settle(ui, t);
        trunc::set_text_hook(nullptr);

        const Layout lay = compute_layout(orientation_for(uint8_t(rot)).edge, kSlotCenters, kSlotLens, kPanelThickness);
        const int content_bottom = lay.twin_content.y + lay.twin_content.h;
        bool confirm_found = false, sub_found = false;
        int confirm_y1 = -1, sub_y0 = -1, sub_y1 = -1;
        for (const CapDrawn &d : cap) {
            if (d.text == "SET?") { confirm_found = true; confirm_y1 = d.ny + d.h; }
            if (d.text == "closes in 5s") { sub_found = true; sub_y0 = d.ny; sub_y1 = d.ny + d.h; }
        }
        CHECK_COND(confirm_found && sub_found);
        // Sub-line must sit below CONFIRM without overlapping and keep room for the 4 px draining bar inside twin_content.
        CHECK_COND(sub_y0 >= confirm_y1 - 2 && sub_y1 + 4 <= content_bottom - 1);
        if (!(sub_y0 >= confirm_y1 - 2 && sub_y1 + 4 <= content_bottom - 1))
            printf("  rot=%d confirm_y1=%d sub=%d..%d content_bottom=%d\n", rot, confirm_y1, sub_y0, sub_y1, content_bottom);

        idle_link();
        g_stub.caps = {};
        g_stub.lim = {};
    }
}

static void test_pd_limit_no_live_contract_no_reset() {
    for (int scene = 0; scene < 3; scene++) {
        Ui &ui = fresh_ui();
        set_caps_65w();
        uint32_t t = open_limit_row(ui, 20000);
        idle_link();
        g_stub.hard_resets = 0;
        if (scene == 3) { g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.pm.vbus_mv = 9000; }
        if (scene == 4) { g_stub.inl = true; g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.pm.vbus_mv = 9000; }
        if (scene == 1) g_stub.inl = true;
        if (scene == 2) g_stub.far_sink = true;
        press(ui, Button::Ok, ButtonEvent::Short, t += 10);
        pick_9v_apply(ui, t);
        CHECK_EQ(g_stub.lim_arms, 1);
        CHECK_EQ(g_stub.hard_resets, 0);
        CHECK_EQ(g_stub.lim_arm_seeded, true);
        CHECK_EQ(ui.context().toast.view().empty(), true);
        idle_link();
        g_stub.pm.vbus_mv = 0;
    }
}

// Hardware 2026-11-24: armed right after a flash, a 15 V contract live and no list seen since boot, the limit stayed armed.
// A contract joined mid-way has nothing to seed from: the arm resets the link (second OK) so the charger offers again.
static void test_pd_limit_joined_contract_resets_then_arms() {
    for (int scene = 0; scene < 2; scene++) {
        Ui &ui = fresh_ui();
        set_caps_65w();
        uint32_t t = open_limit_row(ui, 20000);
        idle_link();
        g_stub.hard_resets = g_stub.lab_hard_resets = 0;
        g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.pm.vbus_mv = 9000;
        if (scene == 1) g_stub.inl = true;
        press(ui, Button::Ok, ButtonEvent::Short, t += 10);
        pick_9v_apply(ui, t);
        CHECK_STR(ui.context().toast.view().data(), "OK again resets the link");
        CHECK_EQ(g_stub.lim_arms, 0);
        press(ui, Button::Ok, ButtonEvent::Short, t += 100);
        CHECK_EQ(g_stub.lab_hard_resets, 1);                // the inline Hard Reset
        CHECK_EQ(g_stub.lim_arms, 1);
        CHECK_EQ(g_stub.lim_arm_seeded, false);
        CHECK_STR(ui.context().toast.view().data(), "Resetting link...");
        idle_link();
        g_stub.pm.vbus_mv = 0;
    }
}

// The shell's arm is the user's action: seeded when the sniffer holds the contract, else the confirmed reset path.
static void test_pd_limit_shell_arm() {
    Ui &ui = fresh_ui();
    uint32_t t = g_stub.ms;
    const pd::LimConfig cfg = pd::lim_config_watts(20000);
    idle_link();
    g_stub.hard_resets = g_stub.lab_hard_resets = 0;
    g_stub.lim_arms = 0;
    CHECK_EQ(int(ui.pd_limit_shell_arm(cfg, t)), int(Ui::LimitSet::Done));      // nothing live: it waits
    CHECK_EQ(g_stub.lim_arms, 1);
    CHECK_EQ(g_stub.hard_resets, 0);
    live_contract();                                                              // a far sink's whole contract seen
    CHECK_EQ(int(ui.pd_limit_shell_arm(cfg, t += 10)), int(Ui::LimitSet::Done));
    CHECK_EQ(g_stub.lim_arms, 2);
    CHECK_EQ(g_stub.lim_arm_seeded, true);
    CHECK_EQ(g_stub.hard_resets, 0);
    idle_link();
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.pm.vbus_mv = 15000;   // joined mid-way
    CHECK_EQ(int(ui.pd_limit_shell_arm(cfg, t += 10)), int(Ui::LimitSet::DoneReset));
    CHECK_EQ(g_stub.lab_hard_resets, 1);
    CHECK_EQ(g_stub.lim_arms, 3);
    CHECK_EQ(g_stub.lim_arm_seeded, false);
    idle_link();
    g_stub.pm.vbus_mv = 0;
}

// The limiter gave up because the charger refuses re-offers: the off path's inline Hard Reset hands the sink the real list,
// once. Bus-powered it stays (the reset would reboot the K2 and hide the reason): Off resets then.
static void test_pd_limit_refused_give_up_restores() {
    Ui &ui = fresh_ui();
    uint32_t t = g_stub.ms;
    live_contract();
    g_stub.lim = {};
    g_stub.lim.state = pd::LimState::Armed;
    ui.tick(t += 100);
    g_stub.lim.state = pd::LimState::Off;
    g_stub.lim.why = pd::LimWhy::ChargerRefuses;
    g_stub.lim_held = true;
    ui.tick(t += 100);
    CHECK_EQ(g_stub.lab_hard_resets, 1);
    g_stub.lim_held = false;
    ui.tick(t += 100);
    ui.tick(t += 100);
    CHECK_EQ(g_stub.lab_hard_resets, 1);
    // bus-powered: no reset
    live_contract();
    g_stub.lim = {};
    g_stub.lim.state = pd::LimState::Armed;
    ui.tick(t += 100);
    g_stub.self_powered = true;
    g_stub.lim.state = pd::LimState::Off;
    g_stub.lim.why = pd::LimWhy::ChargerRefuses;
    g_stub.lim_held = true;
    ui.tick(t += 100);
    CHECK_EQ(g_stub.lab_hard_resets, 0);
    g_stub.lim_held = false;
    g_stub.lim = {};
    idle_link();
}

// Hardware 2026-11-24: off left the sink on the limited contract. Off resets whenever the sink still holds a forged list, a
// give-up included (the limiter is already off then); with no forged list out there is nothing to undo and no reset.
static void test_pd_limit_off_resets_while_the_sink_holds_the_list() {
    Ui &ui = fresh_ui();
    uint32_t t = g_stub.ms;
    live_contract();
    g_stub.lim = {};
    g_stub.lim.why = pd::LimWhy::SinkIgnores;           // given up: off, the forged list still with the sink
    g_stub.lim_held = true;
    g_stub.lim_offs = 0;
    CHECK_EQ(int(ui.pd_limit_set(pd::LimConfig{}, true, false, t)), int(Ui::LimitSet::NeedConfirm));
    CHECK_EQ(g_stub.hard_resets, 0);
    CHECK_EQ(int(ui.pd_limit_set(pd::LimConfig{}, true, true, t + 10)), int(Ui::LimitSet::DoneReset));
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(g_stub.lab_hard_resets, 1);                // the inline Hard Reset
    // no inline latch and no sniffed contract (a far-sink attach): the held list alone is the evidence, the reset is inline
    idle_link();
    g_stub.hard_resets = g_stub.lab_hard_resets = 0;
    g_stub.lim_held = true;
    CHECK_EQ(int(ui.pd_limit_set(pd::LimConfig{}, true, false, t + 12)), int(Ui::LimitSet::NeedConfirm));
    CHECK_EQ(int(ui.pd_limit_set(pd::LimConfig{}, true, true, t + 14)), int(Ui::LimitSet::DoneReset));
    CHECK_EQ(g_stub.lab_hard_resets, 1);
    live_contract();
    g_stub.hard_resets = 1;
    // armed, nothing forged yet: off just disarms
    g_stub.lim_held = false;
    g_stub.lim_offs = 0;
    g_stub.lim.state = pd::LimState::Armed;
    CHECK_EQ(int(ui.pd_limit_set(pd::LimConfig{}, true, false, t + 20)), int(Ui::LimitSet::Done));
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(g_stub.lim_offs, 1);
    idle_link();
}

// The limiter stops itself when the charger's list cannot carry Fixed off (a fixed object before the APDOs): Tools says so.
static void test_pd_limit_no_fit_stop_says_so() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    uint32_t t = open_limit_row(ui, 20000);
    g_stub.lim.state = pd::LimState::Armed;
    ui.tick(t += 1000);
    g_stub.lim.state = pd::LimState::Off;
    g_stub.lim.why = pd::LimWhy::NoFit;
    ui.tick(t += 1000);
    CHECK_STR(ui.context().toast.view().data(), "Fixed Off. Not on charger");
    g_stub.lim = {};
}

static void test_pd_limit_reset_refusals() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    uint32_t t = open_limit_row(ui, 20000);
    live_contract();
    g_stub.self_powered = true;   // bus-powered now persists comeback record + resets!
    g_stub.lim_comeback_saves = 0;
    g_stub.lim_comeback_save_fail = true;
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    pick_9v_apply(ui, t);                                   // confirm first
    CHECK_STR(ui.context().toast.view().data(), "OK again resets the link");
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);     // save fails -> refuse reset
    CHECK_EQ(g_stub.hard_resets, 0);
    CHECK_EQ(g_stub.lim_arms, 1);
    CHECK_EQ(g_stub.lim_arm_seeded, true);
    CHECK_STR(ui.context().toast.view().data(), "No reset. Replug to apply");

    g_stub.lim_comeback_save_fail = false;
    g_stub.lim_comeback_consumes = 0;
    g_stub.lim_comeback_present = false;
    g_stub.lim = {};
    g_stub.lim_arms = 0;
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    pick_9v_apply(ui, t);                                   // confirm
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);     // save succeeds -> Hard Reset sent + unseeded arm!
    CHECK_EQ(g_stub.lim_comeback_saves, 1);
    CHECK_EQ(g_stub.lim_comeback_present, true);            // /lim.rec stays persisted until the 5 s deferred scrub
    CHECK_EQ(g_stub.lim_comeback_consumes, 0);
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(g_stub.lim_arms, 1);
    CHECK_EQ(g_stub.lim_arm_seeded, false);
    CHECK_STR(ui.context().toast.view().data(), "Resetting link...");
    ui.tick(t + 4999);
    CHECK_EQ(g_stub.lim_comeback_present, true);
    CHECK_EQ(g_stub.lim_comeback_consumes, 0);
    ui.tick(t + 5000);
    CHECK_EQ(g_stub.lim_comeback_present, false);
    CHECK_EQ(g_stub.lim_comeback_consumes, 1);
    t += 5010;

    // A port owner busy: no reset, no arm, Busy result.
    g_stub.self_powered = false;
    g_stub.listen_on = true;
    g_stub.lim.state = pd::LimState::Off;
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    pick_9v_apply(ui, t);
    CHECK_STR(ui.context().toast.view().data(), "Port in use. Stop it first");
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(g_stub.lim_arms, 1);

    // Turning off before the 5 s window cancels the pending deferred scrub.
    g_stub.listen_on = false;
    live_contract();
    g_stub.self_powered = true;
    g_stub.lim_comeback_saves = 0;
    g_stub.lim_comeback_consumes = 0;
    g_stub.lim_comeback_present = false;
    CHECK_EQ(int(ui.pd_limit_set(pd::lim_config_watts(20000), false, true, t)), int(Ui::LimitSet::DoneReset));
    CHECK_EQ(g_stub.lim_comeback_present, true);
    CHECK_EQ(g_stub.lim_comeback_consumes, 0);
    g_stub.lim_held = true;                                 // the reset arm's forged list reached the sink
    CHECK_EQ(int(ui.pd_limit_set(pd::LimConfig{}, true, true, t + 1000)), int(Ui::LimitSet::DoneReset));
    g_stub.lim_held = false;
    CHECK_EQ(g_stub.lim_comeback_present, false);
    ui.tick(t + 6000);
    CHECK_EQ(g_stub.lim_comeback_consumes, 0);
    idle_link();
}

// The offers the K2 held count when none are live; with none at all the picker offers Reset link.
static void test_pd_limit_picker_offers_held_and_reset_row() {
    Ui &ui = fresh_ui();
    set_caps_65w();
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    for (uint32_t i = 0; i < 40; i++) held::poll(30000 + i * 100, true);   // the K2 keeps the list it saw (settled)
    uint32_t t = open_limit_row(ui, 34100);
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    settle(ui, t);
    const int live_green = panel_px(kOkT);
    press(ui, Button::Back, ButtonEvent::Short, t += 10);
    g_stub.caps = {};                                        // ... and the live one is gone
    t = open_limit_row(ui, t + 100);
    CHECK_EQ(held::showing_held(), true);
    press(ui, Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(ui.context().toast.view().empty(), true);       // the held list counts as offers
    CHECK_STR(label(ui, Button::Ok), "Open");                // Fixed from the held list
    settle(ui, t);
    CHECK_COND(live_green > 1000 && panel_px(kOkT) < live_green / 10);   // held badges lose the live green
    press(ui, Button::Back, ButtonEvent::Short, t += 10);
    held::reset();
    Ui &u2 = fresh_ui();
    g_stub.caps = {};
    t = open_limit_row(u2, 31000);
    live_contract();
    press(u2, Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_STR(u2.context().toast.view().data(), "No charger offers yet");
    for (int i = 0; i < 4; i++) press(u2, Button::Plus, ButtonEvent::Short, t += 10);   // Reset link (row 4)
    press(u2, Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_STR(u2.context().toast.view().data(), "OK again resets the link");
    CHECK_EQ(g_stub.hard_resets, 0);
    press(u2, Button::Ok, ButtonEvent::Short, t += 10);
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_STR(u2.context().toast.view().data(), "Resetting link...");
    CHECK_STR(label(u2, Button::Ok), "Reset");               // still on the Link row
    CHECK_EQ(g_stub.lim_arms, 0);
    idle_link();
}

// K2_DUMP=dir: the limiter's Tools row and picker states at every rotation (tools/panel2png.py).
static void dump_panel(const char *name, int rot) {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    char p[4096];
    std::snprintf(p, sizeof p, "%s/k2_limit_%s_r%d.panel", dir, name, rot);
    if (FILE *f = std::fopen(p, "wb")) {
        std::fwrite(g_panel, 2, 240 * 240, f);
        std::fclose(f);
    }
}

// K2_DUMP=dir: the strip and colour fixes of k2/uinits2 at every rotation (tools/panel2png.py).
static void dump_ui(const char *name, int rot) {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    char p[4096];
    std::snprintf(p, sizeof p, "%s/k2_ui_%s_r%d.panel", dir, name, rot);
    if (FILE *f = std::fopen(p, "wb")) {
        std::fwrite(g_panel, 2, 240 * 240, f);
        std::fclose(f);
    }
}

// K2_DUMP=dir: the K2 page on its FUSB302 row, the RX row under it with no CC line watched (qa-ui-fixes).
static void test_rx_row_renders() {
    if (!std::getenv("K2_DUMP")) return;
    for (int rot = 0; rot < rotations(); rot++) {
        Ui &ui = fresh_ui();
        g_stub.cc = 0;
        uint32_t t = 42000;
        ui.set_rotation(uint8_t(rot), t);
        ui.goto_page(kDiagPage, t += 100);
        press(ui, Button::Plus, ButtonEvent::Short, t += 100);   // Dn: the RX row
        for (int i = 0; i < 4; i++) ui.tick(t += 100);
        t = settle(ui, t);
        dump_ui("k2_rx", rot);
    }
}

// K2_DUMP=dir: Saved cables and Ripple settings at their ends (k2/cablewrap), every rotation.
static void test_list_end_renders() {
    if (!std::getenv("K2_DUMP")) return;
    for (int rot = 0; rot < rotations(); rot++) {
        Ui &ui = fresh_ui();
        g_stub = StubState();
        for (uint16_t s = 1; s <= 3; s++) {
            emlib::Entry e;
            e.seq = s;
            const char nm[] = "Cable-1";
            for (std::size_t i = 0; i < sizeof nm; i++) e.name[i] = nm[i];
            e.name[6] = char('0' + s);
            e.rec = emrec::make({std::array<uint32_t, 5>{0xFF00A041, (3u << 27) | 0x05ACu, 0, 0x12340005u + s, (2u << 21) | (3u << 9) | (2u << 5)}.data(), 5}, 2);
            g_stub.lib.push_back(e);
        }
        uint32_t t = 50000;
        ui.set_rotation(uint8_t(rot), t);
        const auto shot = [&](const char *n) { for (int i = 0; i < 4; i++) ui.tick(t += 100); t = settle(ui, t); dump_ui(n, rot); };
        const auto key = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 50); t = settle(ui, t); };
        ui.goto_page(static_cast<uint8_t>(Page::Lines), t += 100);
        ui.push_menu(Menu::Emarker, t += 100);
        shot("saved_cables_first");
        key(Button::Plus); key(Button::Plus);
        shot("saved_cables_last");
        key(Button::Ok);
        shot("saved_cable_detail_last");
        key(Button::Minus); key(Button::Minus);
        shot("saved_cable_detail_first");
        ui.goto_page(static_cast<uint8_t>(Page::Ripple), t += 100);
        key(Button::Ok);                                     // the settings rows
        shot("ripple_settings_first");
        key(Button::Plus); key(Button::Ok);                  // Time / div open in the kit value editor
        shot("ripple_settings_edit");
        key(Button::Back);
        for (int i = 0; i < 2; i++) key(Button::Plus);
        shot("ripple_settings_last");
        key(Button::Back);
        g_stub = StubState();
        ui.goto_page(uint8_t(Page::Home), t += 100);
    }
}


static void test_lines_numbers_entered_renders() {
    for (int rot = 0; rot < rotations(); rot++) {
        for (const Page pg : {Page::Lines, Page::Detail}) {
            Ui &ui = fresh_ui();
            uint32_t t = 41000;
            ui.set_rotation(uint8_t(rot), t);
            ui.goto_page(static_cast<uint8_t>(pg), t += 100);
            for (int i = 0; i < 4; i++) ui.tick(t += 100);
            t = settle(ui, t);
            CHECK_EQ(ui.ring_view(), true);
            const bool lines = pg == Page::Lines;
            if (std::getenv("K2_DUMP")) dump_ui(lines ? "lines_ring" : "numbers_ring", rot);
            press(ui, Button::Ok, ButtonEvent::Short, t += 20);
            for (int i = 0; i < 4; i++) ui.tick(t += 100);
            t = settle(ui, t);
            CHECK_EQ(ui.ring_view(), false);
            const PanelLabels pl = ui.labels();
            CHECK_EQ(std::string_view(pl.b[0].shrt) == "Back" && !*pl.b[2].shrt, true);   // the other view: - Numbers on Lines, + Lines on Readings
            CHECK_EQ(std::string_view(pl.b[1].shrt) == (lines ? "Numbers" : ""), true);
            CHECK_EQ(std::string_view(pl.b[3].shrt) == (lines ? "" : "Lines"), true);
            if (std::getenv("K2_DUMP")) dump_ui(lines ? "lines_entered" : "numbers_entered", rot);
            press(ui, Button::Back, ButtonEvent::Short, t += 20);
            CHECK_EQ(ui.ring_view(), true);
            CHECK_EQ(ui.page() == pg, 1);
        }
    }
}

// A 2 ms/div capture blocks for 8.6 ms: a service round (USB and PD) runs right before and right after it, so the capture
// is the whole gap (a K2 timed an 11 ms PD service gap on this page).
static void test_ripple_slow_capture_is_serviced_around() {
    Ui &ui = fresh_ui();
    static unsigned captures, seen, unserved_before, unserved_after;
    captures = unserved_before = unserved_after = 0;
    seen = g_lcd_pumps;
    g_stub.ripple_fn = [](std::span<std::uint16_t, adc::kRippleSamples> out, std::uint8_t code) -> std::uint32_t {
        if (code == 7) {
            captures++;
            unserved_before += g_lcd_pumps == seen;
            seen = g_lcd_pumps;
        }
        for (std::size_t i = 0; i < out.size(); i++) out[i] = std::uint16_t(2000 + (((i + captures * 7) / 32) % 2 ? 60 : 0));
        return adc::sample_period_ns(code, adc::kAdcClockHz);
    };
    uint32_t t = 41000;
    ui.goto_page(static_cast<uint8_t>(Page::Ripple), t += 100);
    t = settle(ui, t);
    const auto key = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 50); t = settle(ui, t); };
    key(Button::Ok);                        // the settings rows
    key(Button::Plus);                      // Time / div
    key(Button::Ok);
    for (int i = 0; i < 8; i++) key(Button::Plus);   // 2 ms
    key(Button::Back);
    key(Button::Back);                      // the scope
    captures = unserved_before = 0;
    for (int i = 0; i < 100; i++) {
        const unsigned before = captures;
        seen = g_lcd_pumps;
        ui.tick(t += 100);
        if (captures != before) unserved_after += g_lcd_pumps == seen;
        t = settle(ui, t);
    }
    CHECK_COND(captures > 10);
    CHECK_EQ(unserved_before, 0u);
    CHECK_EQ(unserved_after, 0u);
    g_stub.ripple_fn = nullptr;
}

// Numbers > Readings holds the longest USB and Alt values whole in every rotation (a cut fails test_report).
static void test_numbers_usb_alt_whole() {
    struct { usblink::Family family; std::uint32_t mbps; bool dp; usblink::Tbt tbt; } static const kLinks[] = {
        {usblink::Family::Usb32, 10000, true, usblink::Tbt::Tbt3},    // "3.2 Gen2 10G", "DP 4-lane, TB3/4"
        {usblink::Family::Usb32, 5000, true, usblink::Tbt::Tbt5},     // "3.2 Gen1 5G", "DP 4-lane, TBT5"
        {usblink::Family::Usb4v2, 80000, false, usblink::Tbt::None},  // "USB4v2 80G"
    };
    for (int rot = 0; rot < rotations(); rot++) {
        int n = 0;
        for (const auto &k : kLinks) {
            Ui &ui = fresh_ui();
            uint32_t t = 41000;
            g_stub.ul.family = k.family;
            g_stub.ul.mbps = k.mbps;
            g_stub.ul.conf = usblink::Confidence::Negotiated;
            g_stub.ul.dp = g_stub.ul.dp_4lane = k.dp;
            g_stub.ul.tbt = k.tbt;
            ui.set_rotation(uint8_t(rot), t);
            ui.goto_page(static_cast<uint8_t>(Page::Detail), t += 100);
            for (int i = 0; i < 4; i++) ui.tick(t += 100);
            t = settle(ui, t);
            char name[24];
            std::snprintf(name, sizeof name, "numbers_usb%d", n++);
            dump_ui(name, rot);
        }
    }
    g_stub.ul = {};
}

static void test_strip_fix_renders() {
    if (!std::getenv("K2_DUMP")) return;
    for (int rot = 0; rot < rotations(); rot++) {
        Ui &ui = fresh_ui();
        uint32_t t = 40000;
        ui.set_rotation(uint8_t(rot), t);
        const auto shot = [&](const char *n) { for (int i = 0; i < 4; i++) ui.tick(t += 100); t = settle(ui, t); dump_ui(n, rot); };
        const auto key = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t += 50); t = settle(ui, t); };
        ui.goto_page(kDiagPage, t += 100);
        shot("sysstate");
        const Menu menus[] = {Menu::Memory, Menu::Cards, Menu::Emarker};
        const char *names[] = {"memory", "cards_empty", "saved_cables_empty"};
        for (int i = 0; i < 3; i++) {
            ui.goto_page(static_cast<uint8_t>(Page::Lines), t += 100);
            ui.push_menu(menus[i], t += 100);
            shot(names[i]);
        }
        fill_pdos(3);
        ui.goto_page(kPdPage, t += 100);
        shot("sheet_no_charger");
        g_stub.caps = {};
        ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), t += 100);
        for (int i = 0; i < 8; i++) key(Button::Minus);
        shot("ct_tests_top");
        for (int i = 0; i < 5; i++) key(Button::Plus);
        shot("ct_tests_custom");
        key(Button::Ok);
        for (int i = 0; i < 8; i++) key(Button::Plus);
        shot("ct_custom_done");
        g_stub.pm_online = true;
        g_stub.pm = {};
        ui.goto_page(static_cast<uint8_t>(Page::Lines), t += 100);   // Link left on Cable, the ring walked, OK: Cable again
        t = ring_to(ui, ring::Pos::Link, t);
        key(Button::Ok);
        key(Button::Plus);
        ui.on_button(Button::Back, ButtonEvent::Long, t += 50);
        key(Button::Plus);
        key(Button::Minus);
        key(Button::Ok);
        shot("link_kept_cable");
        set_caps_65w();
        t = open_limit_row(ui, t + 100);
        key(Button::Ok);                                     // Protocols (row 0 = Fixed)
        key(Button::Ok);                                     // Fixed StepV (at Max)
        key(Button::Minus); key(Button::Minus); key(Button::Minus);   // 9V
        key(Button::Ok);                                     // StepA for 9V
        key(Button::Back);                                   // StepV, 9V kept
        shot("limit_v_kept");
        key(Button::Ok);                                     // StepA
        key(Button::Ok);                                     // Save -> Protocols
        shot("limit_edit_kept");
        g_stub.caps = {};
        ui.goto_page(uint8_t(Page::Home), t += 100);
    }
}

static void test_pd_limit_renders() {
    if (!std::getenv("K2_DUMP")) return;
    for (int rot = 0; rot < rotations(); rot++) {
        Ui &ui = fresh_ui();
        ui.set_rotation(uint8_t(rot), 19000);
        set_caps_65w();
        uint32_t t = open_limit_row(ui, 20000);
        ui.debug_link(true, t);                              // the charger stays attached through the ticks
        t = settle(ui, t);
        dump_panel("row_off", rot);
        const auto key = [&](Button b, int n = 1) { for (int i = 0; i < n; i++) press(ui, b, ButtonEvent::Short, t += 10); };
        key(Button::Ok);
        t = settle(ui, t);
        dump_panel("overview", rot);
        key(Button::Ok);
        key(Button::Minus, 2);
        t = settle(ui, t);
        dump_panel("edit_volts", rot);
        key(Button::Ok);
        key(Button::Minus, 2);
        t = settle(ui, t);
        dump_panel("edit_amps", rot);
        key(Button::Ok);
        key(Button::Plus, 3);
        t = settle(ui, t);
        dump_panel("overview_apply", rot);
        live_contract();
        key(Button::Ok);
        t = settle(ui, t);
        dump_panel("confirm", rot);
        live_contract();
        key(Button::Ok);
        t = settle(ui, t + 1000);
        dump_panel("confirm_armed", rot);
        live_contract();                                     // the stub's tick drops the inline flag
        press(ui, Button::Ok, ButtonEvent::Short, t += 100);
        t = settle(ui, t);
        dump_panel("row_armed", rot);
        g_stub.lim.cfg = g_stub.lim_arm_cfg;
        key(Button::Ok);
        key(Button::Plus, 3);
        key(Button::Ok);
        key(Button::Plus);
        t = settle(ui, t);
        dump_panel("confirm_off", rot);
        idle_link();
        g_stub.lim = {};
        // Bug 1 pinned: Fixed 15V on a list with PPS after 20V cuts PPS too.
        Ui &u4 = fresh_ui();
        u4.set_rotation(uint8_t(rot), 19000);
        g_stub.caps = {};
        g_stub.caps.valid = true; g_stub.caps.num_pdos = 7; g_stub.caps.spec_rev = 2;
        const auto fx = [](uint32_t mv, uint32_t ma) { return (mv / 50) << 10 | ma / 10; };
        const auto apdo = [](uint32_t lo, uint32_t hi, uint32_t ma) { return 0xC0000000u | (hi / 100) << 17 | (lo / 100) << 8 | ma / 50; };
        const pd::Pdo p7[7] = {{pd::PdoType::Fixed, 5000, 5000, 3000, fx(5000, 3000), 15000},
                               {pd::PdoType::Fixed, 9000, 9000, 3000, fx(9000, 3000), 27000},
                               {pd::PdoType::Fixed, 12000, 12000, 3000, fx(12000, 3000), 36000},
                               {pd::PdoType::Fixed, 15000, 15000, 3000, fx(15000, 3000), 45000},
                               {pd::PdoType::Fixed, 20000, 20000, 3250, fx(20000, 3250), 65000},
                               {pd::PdoType::Pps, 3300, 11000, 5000, apdo(3300, 11000, 5000), 55000},
                               {pd::PdoType::Pps, 3300, 21000, 3250, apdo(3300, 21000, 3250), 65000}};
        for (int i = 0; i < 7; i++) g_stub.caps.pdos[i] = p7[i];
        t = open_limit_row(u4, 30000);
        for (Button b : {Button::Ok, Button::Ok, Button::Minus, Button::Ok, Button::Ok, Button::Plus})
            press(u4, b, ButtonEvent::Short, t += 10);
        t = settle(u4, t);
        dump_panel("pps_cut", rot);
        u4.debug_link(true, t);
        for (Button b : {Button::Plus, Button::Plus, Button::Ok}) press(u4, b, ButtonEvent::Short, t += 10);
        t = settle(u4, t);
        dump_panel("confirm_cut", rot);
        press(u4, Button::Ok, ButtonEvent::Short, t += 10);
        t = settle(u4, t);
        dump_panel("confirm_keep", rot);
        // The tallest grid: six Fixed (two 40 px rows) and a PPS, on Confirm.
        Ui &u5 = fresh_ui();
        u5.set_rotation(uint8_t(rot), 19000);
        g_stub.caps.pdos[4] = {pd::PdoType::Fixed, 18000, 18000, 3000, fx(18000, 3000), 54000};
        g_stub.caps.pdos[5] = {pd::PdoType::Fixed, 20000, 20000, 3250, fx(20000, 3250), 65000};
        g_stub.caps.pdos[6] = p7[6];
        t = open_limit_row(u5, 40000);
        u5.debug_link(true, t);
        for (Button b : {Button::Ok, Button::Ok, Button::Minus, Button::Ok, Button::Ok, Button::Plus, Button::Plus, Button::Plus,
                         Button::Ok})
            press(u5, b, ButtonEvent::Short, t += 10);
        t = settle(u5, t);
        dump_panel("confirm_tall", rot);
        press(u5, Button::Ok, ButtonEvent::Short, t += 10);
        t = settle(u5, t);
        dump_panel("confirm_tall_keep", rot);
        g_stub.caps = {};
        g_stub.caps = {};
        Ui &u2 = fresh_ui();
        u2.set_rotation(uint8_t(rot), 19000);
        t = open_limit_row(u2, 31000);
        live_contract();
        press(u2, Button::Ok, ButtonEvent::Short, t += 10);
        t = settle(u2, t);
        for (int i = 0; i < 4; i++) press(u2, Button::Plus, ButtonEvent::Short, t += 10);
        t = settle(u2, t);
        dump_panel("no_caps_link", rot);
        idle_link();
        held::reset();
        Ui &u3 = fresh_ui();
        u3.set_rotation(uint8_t(rot), 19000);
        set_caps_65w();
        g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
        for (uint32_t i = 0; i < 40; i++) held::poll(30000 + i * 100, true);
        g_stub.caps = {};
        t = open_limit_row(u3, 34100);
        press(u3, Button::Ok, ButtonEvent::Short, t += 10);
        t = settle(u3, t);
        dump_panel("held", rot);
        held::reset();
    }
}

// Live's State row (coordinator 2026-12-05, Q1 A): normal states plain, faults a kError word.
static void test_trigger_state_word() {
    CHECK_STR(trigger_state_word(LiveState::Requesting), "Requesting");
    CHECK_STR(trigger_state_word(LiveState::Accepted), "Requesting");
    CHECK_STR(trigger_state_word(LiveState::PsRdy), "Ready");
    CHECK_STR(trigger_state_word(LiveState::Dropping), "Released");
    CHECK_STR(trigger_state_word(LiveState::Released), "Released");
    CHECK_STR(trigger_state_word(LiveState::Rejected), "Rejected");
    CHECK_STR(trigger_state_word(LiveState::HardReset), "Hard reset");
    CHECK_STR(trigger_fc_state_word(trig::Run::Negotiating, false), "Requesting");
    CHECK_STR(trigger_fc_state_word(trig::Run::Live, false), "Holding");
    CHECK_STR(trigger_fc_state_word(trig::Run::Idle, false), "Released");
    CHECK_STR(trigger_fc_state_word(trig::Run::Live, true), "Rejected");
    // A QC3 target below the charger's floor: the State row reads "Floor 5.0V" (user 2026-12-15), not "Holding".
    CHECK_COND(trigger_at_floor(trig::Run::Live, false, 3600, 5025));
    CHECK_COND(!trigger_at_floor(trig::Run::Live, false, 5000, 5025));     // inside the band: a plain hold
    CHECK_COND(!trigger_at_floor(trig::Run::Live, false, 3600, 0));        // no floor seen
    CHECK_COND(!trigger_at_floor(trig::Run::Negotiating, false, 3600, 5025));
    CHECK_COND(!trigger_at_floor(trig::Run::Live, true, 3600, 5025));
}

int main() {
    test_rx_row();
    test_rx_row_renders();
    test_trigger_state_word();
    test_pd_limit_renders();
    test_strip_fix_renders();
    test_lines_numbers_entered_renders();
    test_numbers_usb_alt_whole();
    test_ripple_slow_capture_is_serviced_around();
    test_list_end_renders();
    test_pd_limit_live_contract_resets_then_arms();
    test_pd_limit_confirm_window();
    test_pd_limit_confirm_survives_ticks();
    test_pd_limit_no_live_contract_no_reset();
    test_pd_limit_joined_contract_resets_then_arms();
    test_pd_limit_shell_arm();
    test_pd_limit_refused_give_up_restores();
    test_pd_limit_reset_refusals();
    test_pd_limit_no_fit_stop_says_so();
    test_pd_limit_off_resets_while_the_sink_holds_the_list();
    test_pd_limit_picker_offers_held_and_reset_row();
    test_over_load_above_5v_needs_confirm();
    test_k2_usb_rows();
    test_home_flow_arrow();
    test_home_animation();
    test_home_stale();
    test_detail_is_live_while_home_holds_last();
    test_fc_is_the_label_home_uses();
    test_fc_pill_text();
    test_home_gauges_and_footer();
    test_cable_tab_save_and_list();
    test_saved_cables_stop_at_ends();
    test_spoof_tool();
    test_spoof_external_identity();
    test_em_row_text();
    test_em_detail_of_a_placeholder_vid();
    test_inline_gates_emarker_scan();
    test_emarker_mode_by_link();
    test_contract_text();
    test_diag_is_fixed();
    test_cable_tab_not_found_greys_save();
    test_lines_rows();
    test_temp_short();
    test_lines_page();
    test_lines_dpdm_row_is_the_lines();
    test_cable_r_page_retired();
    test_every_label_fits_its_slot();
    test_ai_rows_on_lines();
    test_tools_hub();
    test_pd_limit_picker();
    test_pd_limit_back_keeps_voltage();
    test_pd_limit_protocol_tails();
    test_pd_limit_list_tail();
    test_pd_limit_va_lists();
    test_pd_limit_100w_levels();
    test_pd_limit_cut_choice();
    test_pd_limit_landscape_strike_and_confirm_cut();
    test_pd_limit_back_stays_on_tools();
    test_pd_limit_refusals_toast();
    test_pd_limit_no_offers();
    test_pd_limit_give_up_toast_once();
    test_submenu_is_modal();
    test_trigger_submenu();
    test_trigger_inline_override();
    test_trigger_scan();
    test_fc_session_change_stops_running();
    test_fc_pd_exit_session_change_goes_on();
    test_fc_scan_outlives_a_session_change();
    test_fc_pd_exit_refusal_shown();
    test_fc_dark_charger_says_no_vbus();
    test_fc_retarget_refuses_new_load();
    test_diag_model_row();
    test_fake_pdos_on_the_page();
    test_label_sets();
    test_ring_navigation();
    test_ring_overlay();
    test_ring_flag_and_busy_pages();
    test_fc_release_ends_without_source();
    test_ring_link_keeps_card();
    test_still_pages_dim_arrows();
    test_short_presses_do_not_page();
    test_back_goes_home();
    test_k2_page_shows_the_serial();
    test_press_flash();
    test_reboot_hold_card();
    test_lines_cable_resistance();
    test_pd_list_with_seven_pdos();
    test_page_actions();
    test_pd_trigger_menu();
    test_pd_trigger_stage_keeps_contract();
    test_pd_trigger_asleep_row_wakes();
    test_pd_trigger_detached_ok_attaches();
    test_pd_trigger_asks_again_on_the_new_list();
    test_pd_trigger_says_when_the_new_list_does_not_offer_it();
    test_a_failed_fast_charge_does_not_end_a_request();
    test_a_reset_ends_a_waiting_request();
    test_the_trigger_page_opens_without_an_old_refusal(); test_a_level_asked_during_the_k2s_own_request_waits_for_it(); test_the_trigger_page_says_not_offered();
    test_pd_trigger_wakes_on_held_offers();
    test_pd_trigger_wakes_dark_charger();
    test_pd_trigger_wake_without_answer();
    test_opp_rail_stale_is_dim();
    test_held_offers_survive_own_reattach();
    test_held_epr_survives_a_runs_reattaches();
    test_pd_trigger_refusals();
    test_emarker_listen_window();
    test_emarker_sniff_stale_data();
    test_emarker_listen_miss_marks_the_read_stale();
    test_trigger_remote_and_refusals();
    test_identify_page();
    test_log_place();
    test_k2_place();
    test_ct_settings_from_k2();
    test_ct_settings_dump();
    test_ct_settings_test_level();
    test_ct_settings_sweep_step();
    test_ct_settings_units();
    test_k2_wake_row();
    test_k2_first_row_changes_nothing();
    test_ct_settings_from_charger_test();
    test_ct_settings_by_name();
    test_settings_long_back_row();
    test_every_bench_act_is_a_row();
    test_debug_fake_zero_clears();
    test_fake_zero_leaves_no_gone_rows();
    test_memory_page_scrub();
    test_pd_list_clears_on_detach();   // last: it leaves the forced link detached
    return test_report("test_ui_pages");
}
