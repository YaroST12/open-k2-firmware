// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// UI mockup harness: renders every page (and the charger-test results view) 1:1 into $K2_DUMP as
// k2_mock_<name>.panel (240x240 RGB565 LE). Convert with tools/panel2png.py or view as text with
// tools/panel2ascii.py. This is the fast design-iteration loop: edit src/ui*.cpp, rebuild this host
// test, re-render, no flashing needed. Run: K2_DUMP=host-build make host-build/test_ui_mockup && ./host-build/test_ui_mockup
#include "tier.hpp"
#include "test_util.h"
#include "trigger_nav.h"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "k2/battery/battery_hw.hpp"
#include "k2/core/held.hpp"
#include "k2/ui/ui.hpp"
#include "ui_nav.h"
#include "diag_fixture.h"
#include "k2/pd/diag_screen.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/pdtrace.hpp"
#include <cstdio>
#include <cstdlib>
#include "vbus_pulse_trace.h"
#include <cstring>

using namespace k2;
namespace ct = charger_test;

constexpr int kStageReview = 4, kStageResults = 6;   // ChargerTestPage::Stage values

static void dump(const char* name) {
    if (const char* dir = std::getenv("K2_DUMP")) {
        char path[4096];
        std::snprintf(path, sizeof path, "%s/k2_mock_%s.panel", dir, name);
        if (FILE* f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
    }
}

// K2_ROT=0..3 renders the whole run in one rotation (landscape and portrait); unset keeps the legacy mix: rotation 3 for the
// pages, rotation 0 for the charger-test frames.
static int g_rot = -1;
static uint8_t rot_pages() { return g_rot < 0 ? 3 : uint8_t(g_rot); }
static uint8_t rot_ct() { return g_rot < 0 ? 0 : uint8_t(g_rot); }

static void fixture() {
    g_stub = {};
    pd::set_fake(0);
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 20040; g_stub.pm.current_ma = 1834; g_stub.pm.power_mw = 36753;
    g_stub.pm.flow = power::Flow::Forward;   // what power::flow_of derives from the positive current
    g_stub.caps.valid = true; g_stub.caps.active_cc = 1; g_stub.caps.spec_rev = 2; g_stub.caps.raw_header = 0x1181;
    g_stub.caps.num_pdos = 7;
    const pd::Pdo mix[7] = {
        {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000},   {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000},
        {pd::PdoType::Fixed, 12000, 12000, 3000, 0, 36000}, {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000},
        {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000},{pd::PdoType::Pps, 3300, 11000, 5000, 0, 55000},
        {pd::PdoType::Pps, 3300, 20000, 5000, 0, 100000}};
    for (int i = 0; i < 7; i++) g_stub.caps.pdos[i] = mix[i];
    g_stub.cc = 1;
    g_stub.pd_seen_attach = true;   // the attach's PD verdict: present
    g_stub.em.valid = true; g_stub.em.max_voltage_v = 20; g_stub.em.max_current_a = 5; g_stub.em.max_power_w = 100;
    g_stub.em.vendor_str = "ZIMI"; g_stub.em.vid = 0x2B01;   // pd.cpp: vendor_name(vid)
    g_stub.cable_ans = k2::emk_variant::answered_from(1, 0);   // orientation A, PD3 + SVDM 2.0: the first attempt
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 5;
    g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
}

static void render(Ui& ui, uint32_t& t, const char* name) {
    ui.tick(t); t += 200; ui.tick(t); t += 200;
    // A budgeted repaint (a stage change, a page switch) takes more than two ticks: the frame is dumped once it is whole.
    for (int more = 0; more < 40 && ui.painting(); ++more) { ui.tick(t); t += 20; }
    dump(name);
    // A driver that presses its way to another page renders that page under this name: catch it here, not in review.
    static const struct { const char* prefix; Menu menu; } kOn[] = {{"twin_", Menu::Twin}, {"trigger", Menu::Trigger}};
    for (const auto& e : kOn)
        if (std::strncmp(name, e.prefix, std::strlen(e.prefix)) == 0 && ui.menu() != e.menu) {
            std::printf("%s shows another page (menu %d)\n", name, int(ui.menu()));
            CHECK_EQ(int(ui.menu()), int(e.menu));
        }
}

// The Battery place: idle, a round trip charging (the running dot), the Bench with the run on its row, then done. Frames are
// named <prefix>place_battery, <prefix>place_battery_charging, <prefix>bench_battery_running and <prefix>place_battery_done.
static void battery_frames(Ui& ui, uint32_t& t, const char* prefix) {
    namespace bt = battery;
    const auto name = [&](const char* scene) { static char buf[64]; std::snprintf(buf, sizeof buf, "%s%s", prefix, scene); return buf; };
    stub_battery_reset();
    ui.goto_page(uint8_t(Page::Home), t); t += 100;
    ui.open_place(bench::Place::Battery, t); render(ui, t, name("place_battery"));
    uint32_t tb = t;   // the recorder's own clock: the pages after this one keep the UI's
    bt::hw::service().start(bt::Mode::RoundTrip, bt::Wiring::SamePort, true);
    for (int k = 0; k < 600; k++) bt::hw::poll(tb += 1000, true);
    render(ui, t, name("place_battery_charging"));
    ui.goto_page(uint8_t(Page::Lines), t); render(ui, t, name("bench_battery_running"));
    bt::hw::service().rec().end_phase();
    bt::hw::service().rec().next();
    const int32_t ma = g_stub.pm.current_ma;
    g_stub.pm.current_ma = -1500;   // same port: the bank's outflow runs backwards through the K2
    for (int k = 0; k < 600; k++) bt::hw::poll(tb += 1000, true);
    bt::hw::service().rec().finish();
    bt::hw::poll(tb += 1000, true);
    g_stub.pm.current_ma = ma;
    ui.open_place(bench::Place::Battery, t); render(ui, t, name("place_battery_done"));
    // Continue: the row under the facts, armed by the first OK (only on the plain frames: the README keeps its set)
    if (!*prefix) {
        for (int k = 0; k < 4; k++) ui.on_button(Button::Plus, ButtonEvent::Short, t);   // past In, Out, Time, Efficiency
        render(ui, t, name("place_battery_continue"));
        ui.on_button(Button::Ok, ButtonEvent::Short, t);
        render(ui, t, name("place_battery_continue_armed"));
        ui.on_button(Button::Ok, ButtonEvent::Short, t);
        render(ui, t, name("place_battery_continued"));
        // after a boot: Saved runs > the newest run offers it too
        bt::hw::service().rec().finish();
        bt::hw::poll(tb += 1000, true);
        bt::hw::init(false);
        ui.goto_page(uint8_t(Page::Home), t); t += 100;
        ui.open_place(bench::Place::Battery, t);
        for (int k = 0; k < 6; k++) ui.on_button(Button::Plus, ButtonEvent::Short, t);   // to Saved runs
        ui.on_button(Button::Ok, ButtonEvent::Short, t);
        ui.on_button(Button::Ok, ButtonEvent::Short, t);
        for (int k = 0; k < 4; k++) ui.on_button(Button::Plus, ButtonEvent::Short, t);
        render(ui, t, name("place_battery_stored_continue"));
    }
    stub_battery_reset();
}

// The ring (docs/ui/UI_SYSTEM.md 0.2): every page in the ring view (numbered masthead, ring strip), then entered, then the
// action rows of the places. Frames: ring<NN>_<name>, ring<NN>_<name>_in, ring<NN>_<name>_act; the K2 page also scrolled to its
// Long Back row.
static void ring_frames(Ui& ui, uint32_t& t) {
    static const char* const kNames[ring::kCount] = {"home", "numbers", "graph", "link", "tools", "log", "k2"};
    const auto key = [&](Button b, ButtonEvent e = ButtonEvent::Short) { ui.on_button(b, e, t += 100); };
    char nm[48];
    ui.goto_page(uint8_t(Page::Detail), t); ui.goto_page(uint8_t(Page::Graphs), t);   // both two-view stops on their first view
    ui.goto_page(uint8_t(Page::Home), t); key(Button::Back);   // entered Home -> the ring view on Home
    for (const ring::Pos pos : ring::kOrder) {   // the frames keep the ring::Pos numbers
        const int i = int(pos);
        if (pos != ring::Pos::Home) {   // the overlay over the page before, then the page it opens
            key(Button::Plus);
            std::snprintf(nm, sizeof nm, "ringaim%02d_%s", i, kNames[i]); render(ui, t, nm);
            ui.tick(t += ring::kPauseMs);
        }
        std::snprintf(nm, sizeof nm, "ring%02d_%s", i, kNames[i]); render(ui, t, nm);
        if (!ring::can_enter(static_cast<ring::Pos>(i))) continue;
        key(Button::Ok);
        std::snprintf(nm, sizeof nm, "ring%02d_%s_in", i, kNames[i]); render(ui, t, nm);
        if (i == int(ring::Pos::Numbers) || i == int(ring::Pos::Graph)) {   // + the second view (Lines / Ripple), then the ring keeps it
            key(Button::Plus);
            std::snprintf(nm, sizeof nm, "ring%02d_%s_view2_in", i, kNames[i]); render(ui, t, nm);
            key(Button::Back);
            std::snprintf(nm, sizeof nm, "ring%02d_%s_view2", i, kNames[i]); render(ui, t, nm);
            key(Button::Ok); key(Button::Minus);   // back on the first view, entered
        }
        if (i == int(ring::Pos::Link)) {
            key(Button::Ok);   // the focused slice's Actions
            std::snprintf(nm, sizeof nm, "ring%02d_%s_act", i, kNames[i]); render(ui, t, nm);
            key(Button::Back); key(Button::Plus); key(Button::Ok);   // the Cable slice's Actions
            std::snprintf(nm, sizeof nm, "ring%02d_%s_cable_act", i, kNames[i]); render(ui, t, nm);
        }
        if (i == int(ring::Pos::Tools)) {
            for (int k = 0; k < 12; ++k) key(Button::Plus);   // the end of the Other section
            std::snprintf(nm, sizeof nm, "ring%02d_%s_end", i, kNames[i]); render(ui, t, nm);
        }
        if (i == int(ring::Pos::K2)) {
            for (int k = ui.context().keep.settings_sel; k < SettingsPage::kLongBackRow; ++k) key(Button::Plus);
            std::snprintf(nm, sizeof nm, "ring%02d_%s_longback", i, kNames[i]); render(ui, t, nm);
        }
        key(Button::Back, ButtonEvent::Long);   // out to the ring on the same page
    }
}

// The offer in use (Home's V box and PD CHG/SNK box, Link > Charger's mark, Link > Sink's line), a charger with SPR and EPR offers:
// a phone on a PPS range, a fixed level inside a shared row, an EPR AVS, no contract, and the two longest ranges Home's box meets.
// Then the K2's own contract. Frames: offer_<case>_{home,charger,sink,trends,link}.
static void offer_frames() {
    using pd::PdoType;
    struct Case { const char* name; int pos; uint16_t mv, ma; bool epr; pd::Pdo pps; bool own = false; };
    constexpr std::size_t kCases = 8;
    const pd::Pdo pps11 = {PdoType::Pps, 5000, 11000, 5000, 1, 0};
    const Case cases[kCases] = {
        {"phone_pps", 5, 9900, 5000, false, pps11},
        {"fixed_9v", 2, 9000, 3000, false, pps11},
        {"epr_avs", 9, 20000, 5000, true, pps11},
        {"no_contract", 0, 0, 0, false, pps11},
        {"long_5_21", 5, 9900, 3250, false, {PdoType::Pps, 5000, 21000, 3250, 1, 0}},
        {"long_3v3_21", 5, 9900, 3250, false, {PdoType::Pps, 3300, 21000, 3250, 1, 0}},
        {"long_both", 5, 20500, 3250, false, {PdoType::Pps, 3300, 21000, 3250, 1, 0}},
        {"k2_own_9v", 2, 9000, 3000, false, pps11, true}};
    static StubState saved;
    saved = g_stub;
    static Ui uis[kCases];   // a session each: nothing of the case before is LAST here
    uint32_t t = 1000;
    for (std::size_t k = 0; k < kCases; k++) {
        const Case& c = cases[k];
        fixture();
        g_stub.session = 5000 + uint32_t(k);
        held::reset();
        pd::SourceCaps& s = g_stub.caps;
        s.pdos = {};
        s.pdos[0] = {PdoType::Fixed, 5000, 5000, 3000, 1, 15000};
        s.pdos[1] = {PdoType::Fixed, 9000, 9000, 3000, 1, 27000};
        s.pdos[2] = {PdoType::Fixed, 15000, 15000, 3000, 1, 45000};
        s.pdos[3] = {PdoType::Fixed, 20000, 20000, 5000, 1, 100000};
        s.pdos[4] = c.pps;
        s.pdos[5] = {PdoType::Pps, 5000, 21000, 5000, 1, 0};
        s.num_pdos = 6;
        if (c.epr) {
            s.epr = true; s.num_pdos = 9;
            s.pdos[7] = {PdoType::Fixed, 28000, 28000, 5000, 1, 140000};
            s.pdos[8] = {PdoType::Avs, 15000, 28000, 5000, 1, 140000};
        }
        g_stub.contract = {};
        g_stub.sink = {};
        if (c.own) {
            g_stub.sink.state = pd::SinkState::Ready;
            g_stub.sink.pos = uint8_t(c.pos); g_stub.sink.mv = c.mv; g_stub.sink.ma = c.ma;
        } else if (c.pos) {
            g_stub.contract.valid = g_stub.contract.ready = true;
            g_stub.contract.pos = uint8_t(c.pos); g_stub.contract.mv = c.mv;
            g_stub.contract.op_ma = g_stub.contract.max_ma = c.ma;
        }
        g_stub.pm.vbus_mv = c.pos ? c.mv - 20 : 5080; g_stub.pm.current_ma = 1830;
        g_stub.pm.power_mw = g_stub.pm.vbus_mv * 1830 / 1000;
        Ui& ui = uis[k];
        ui.init(t);
        ui.configure_rotation(false, rot_pages());
        char nm[48];
        const auto frame = [&](const char* page) {
            for (int i = 0; i < 40; i++) ui.tick(t += 50);   // past the wake toast and the settling windows
            std::snprintf(nm, sizeof nm, "offer_%s_%s", c.name, page);
            render(ui, t, nm);
        };
        ui.goto_page(uint8_t(Page::Home), t += 100); frame("home");
        ui.goto_page(kConnTabAlias, t += 100); frame("charger");
        ui.goto_page(kConnTabAlias + 2, t += 100); frame("sink");
        ui.goto_page(uint8_t(Page::Graphs), t += 100); frame("trends");
        ui.open_place(bench::Place::Charger, t += 100); frame("link");
    }
    g_stub = saved;
}

int main() {
    if (const char* r = std::getenv("K2_ROT")) g_rot = std::atoi(r) & 3;
    offer_frames();
    fixture();
    Ui ui;
    ui.init(0);
    // The design canvas is the bottom-strip 240x220 layout (rotation 3 = buttons at the bottom);
    // the device boot default is rotation 0 (buttons on the physical right edge).
    ui.configure_rotation(false, rot_pages());
    uint32_t t = 1000;

    // Home / Detail
    ui.goto_page(uint8_t(Page::Home), t); render(ui, t, "home");
    ui.goto_page(uint8_t(Page::Detail), t + 100); render(ui, t, "detail");

    // Connection (the old PD page), three tabs
    ui.goto_page(kPdPage, t + 100);
    static const char* const tabs[] = {"pd_source", "pd_cable", "pd_sink"};
    for (int i = 0; i < 3; i++) { render(ui, t, tabs[i]); ui.on_button(Button::Plus, ButtonEvent::Short, t); t += 100; }

    // The place pages (Fieldbook): Charger, Cable, Device - identity, fact table, actions. Cable again with its third action
    // row focused; Charger with no row focused, scrolled to the top of its table.
    static const char* const places[] = {"place_charger", "place_cable", "place_device"};
    for (int i = 0; i < 3; i++) {
        ui.goto_page(uint8_t(Page::Home), t); t += 100;
        ui.open_place(static_cast<bench::Place>(i + 1), t); render(ui, t, places[i]);
        if (i == 0) {
            for (int k = 0; k < 4; k++) { ui.on_button(Button::Minus, ButtonEvent::Short, t); t += 100; }
            render(ui, t, "place_charger_top");
        }
        if (i == 1) {
            for (int k = 0; k < 3; k++) { ui.on_button(Button::Plus, ButtonEvent::Short, t); t += 100; }
            render(ui, t, "place_cable_row3");
        }
    }
    ui.goto_page(uint8_t(Page::Home), t); t += 100;
    ui.open_place(bench::Place::Log, t); render(ui, t, "place_log");
    ui.goto_page(uint8_t(Page::Home), t); t += 100;
    ui.open_place(bench::Place::K2, t);
    for (int i = 0; i < 400 && ui.painting(); i++) ui.tick(t += 20);   // the identity and the list paint in budgeted steps
    render(ui, t, "place_k2");
    // The Battery place: idle, a round trip charging (the running dot), then done; the Bench with the run on its row.
    battery_frames(ui, t, "");

    // The Cable tab of a cable that gave no identity, alone: a chip's pull-down on a CC line ("chip silent") versus none
    // ("no chip"), and the older / unprobed reading. Charger and contract are gone, as they are with the cable alone.
    {
        static StubState saved;
        saved = g_stub;
        g_stub = {};   // a bare K2: no charger, no contract, no meter (a fresh Ui: the main one latched "inline" from the contract above)
        g_stub.cable_read = {emk_attached::Mode::Alone, 0};
        static Ui bare;
        bare.init(0);
        bare.configure_rotation(false, rot_pages());
        uint32_t tb = 1000;
        static const struct { raclass::PullDown p; const char* name; } kScenes[] = {
            {raclass::PullDown::Cc2, "pd_cable_chip_silent"}, {raclass::PullDown::None, "pd_cable_no_chip"},
            {raclass::PullDown::NotProbed, "pd_cable_not_probed"}};
        for (const auto& s : kScenes) {
            g_stub.pull_down = s.p;
            bare.goto_page(static_cast<uint8_t>(kConnTabAlias + 1), tb + 100); render(bare, tb, s.name);
        }
        // A read the PD chip cut (its VCONN switch tripped, k2/pd/fusb_err.hpp): the tab, the Cable place and the Diag toast.
        static const struct { pd::VconnFault f; const char* tab; const char* place; const char* diag; } kTrips[] = {
            {pd::VconnFault::Ocp, "pd_cable_vconn_ocp", "place_cable_vconn_ocp", "diag_vconn_ocp"},
            {pd::VconnFault::OverTemp, "pd_cable_chip_hot", "place_cable_chip_hot", "diag_chip_hot"}};
        g_stub.pull_down = raclass::PullDown::Cc2;
        for (const auto& s : kTrips) {
            g_stub.cable_read.fault = s.f;
            g_stub.vconn_fault = s.f;
            bare.goto_page(static_cast<uint8_t>(kConnTabAlias + 1), tb += 100); render(bare, tb, s.tab);
            bare.goto_page(uint8_t(Page::Home), tb += 100);
            bare.open_place(bench::Place::Cable, tb += 100); render(bare, tb, s.place);
            bare.goto_page(kDiagPage, tb += 100);   // the K2 page's System rows: down to FUSB302, where the trip reads
            for (int i = 0; i < 5; i++) bare.on_button(Button::Plus, ButtonEvent::Short, tb += 50);
            render(bare, tb, s.diag);
        }
        g_stub.cable_read.fault = pd::VconnFault::None;
        g_stub.vconn_fault = pd::VconnFault::None;
        g_stub.pull_down = raclass::PullDown::NotProbed;
        // The empty places: the dim headline, its line, then the action rows.
        bare.goto_page(uint8_t(Page::Home), tb); tb += 100;
        bare.open_place(bench::Place::Charger, tb); render(bare, tb, "place_charger_empty");
        // a blocked tool focused in 7 TOOLS: its dimmed words stay readable on the focus fill
        bare.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), tb += 100);
        render(bare, tb, "place_charger_blocked_focus");
        bare.goto_page(uint8_t(Page::Home), tb); tb += 100;
        bare.open_place(bench::Place::Cable, tb); render(bare, tb, "place_cable_empty");
        bare.goto_page(uint8_t(Page::Home), tb); tb += 100;
        bare.open_place(bench::Place::Device, tb); render(bare, tb, "place_device_empty");
        g_stub = saved;
    }

    // Lines, then the K2 page: its settings, the Display, Home boxes, Memory and System sections, the value editor
    ui.goto_page(uint8_t(Page::Lines), t + 100); render(ui, t, "lines");
    ui.context().keep.settings_sel = 0;
    ui.goto_page(uint8_t(Page::Settings), t + 100); render(ui, t, "settings");
    ui.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::UsbLink), t + 100); render(ui, t, "usblink");
    ui.on_button(Button::Plus, ButtonEvent::Short, t += 100);
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    render(ui, t, "usblink_replug");   // WebUSB off: applies after a replug
    ui.on_button(Button::Ok, ButtonEvent::Short, t += 100);
    ui.goto_page(uint8_t(Page::Settings), t + 100);
    // Rows by SettingsPage constant, from the top, so a new row cannot shift a frame.
    auto go_row = [&](int r) {
        for (int i = 0; i < SettingsPage::kRows; i++) { ui.on_button(Button::Minus, ButtonEvent::Short, t); t += 100; }
        while (ui.context().keep.settings_sel < r) { ui.on_button(Button::Plus, ButtonEvent::Short, t); t += 100; }
    };
    auto kk = [&](Button b) { ui.on_button(b, ButtonEvent::Short, t); t += 100; };
    {   // Autorotate at its widest value, Fixed 270 (OK cycles; the panel turns with it); then the run's rotation again
        const uint8_t rot0 = ui.rotation();
        const bool locked0 = ui.rotation_locked();
        go_row(SettingsPage::kAutorotateRow);
        ui.configure_rotation(false, 2);   // Fixed 180: the next OK steps to Fixed 270
        kk(Button::Ok);
        render(ui, t, "k2_autorotate");
        ui.configure_rotation(!locked0, rot0);
        ui.set_rotation(rot0, t); t += 200;
    }
    go_row(SettingsPage::kCtRow); render(ui, t, "settings_ct");   // the Charger test row: chevron and its note
    go_row(SettingsPage::kLongBackRow); render(ui, t, "settings_longback");
    {   // The charger test settings: every row with every value (the help window under the rows), editors open on each value
        go_row(SettingsPage::kCtRow);
        kk(Button::Ok);
        render(ui, t, "ctset_level");                                           // Test level, Medium (the default)
        kk(Button::Ok); kk(Button::Minus); render(ui, t, "ctset_level_light_edit");
        kk(Button::Plus); render(ui, t, "ctset_level_medium_edit");
        kk(Button::Plus); render(ui, t, "ctset_level_deep_edit");               // the longest help (3 lines), + dim
        kk(Button::Minus); kk(Button::Ok);                                      // back to Medium
        kk(Button::Plus); render(ui, t, "ctset_sweep");                         // Sweep step, 100mV
        kk(Button::Ok); render(ui, t, "ctset_sweep_100_edit");
        kk(Button::Plus); render(ui, t, "ctset_sweep_200_edit");
        kk(Button::Plus); render(ui, t, "ctset_sweep_20_edit");                 // 3 help lines, + dim (Phone retired 2026-12-19)
        kk(Button::Minus); kk(Button::Minus); kk(Button::Ok);
        const bool units0 = uiprefs::legacy_units_shown;
        uiprefs::legacy_units_shown = false; ui.charger_test_legacy_changed();
        kk(Button::Plus); render(ui, t, "ctset_units_off");
        kk(Button::Ok); render(ui, t, "ctset_units_on");
        uiprefs::legacy_units_shown = units0; ui.charger_test_legacy_changed();
        kk(Button::Back);                                                       // the K2 page again, on the Charger test row
    }
    go_row(SettingsPage::kWakeRow); render(ui, t, "k2_wake_off");
    kk(Button::Ok); render(ui, t, "k2_wake_on");
    kk(Button::Ok);
    go_row(SettingsPage::kDisplayRow); render(ui, t, "k2_display");
    kk(Button::Ok); render(ui, t, "k2_brightness_edit");   // at 100 %: + dim
    kk(Button::Back);
    kk(Button::Plus); kk(Button::Plus); kk(Button::Ok); kk(Button::Plus); kk(Button::Plus); kk(Button::Plus);
    render(ui, t, "k2_screenoff_edit");   // 30 min, the end of the list
    kk(Button::Minus); kk(Button::Minus); kk(Button::Minus); kk(Button::Ok);
    go_row(SettingsPage::kHomeBoxesRow); render(ui, t, "k2_homeboxes");
    kk(Button::Ok);
    while (ui.context().keep.home_boxes[0] < home::BoxKind::Cable) kk(Button::Plus);   // E-Marker
    render(ui, t, "k2_box1_edit");   // the widest kind
    kk(Button::Back);
    go_row(SettingsPage::kResetBoxesRow); kk(Button::Ok); render(ui, t, "k2_reset_armed");
    kk(Button::Ok);   // confirms: the defaults again
    {   // Memory: the store under 20 % free, FS free focused (amber value, the note says what to do)
        memstat::Snapshot m;
        m.ram_total = 98304; m.ram_static = 98201; m.psp_size = 10944; m.msp_size = 1344;
        m.psp_now = 9000; m.psp_low = 7400; m.msp_low = 1000;
        m.fs_blocks = 146; m.fs_block_bytes = 2048; m.fs_used = 133; m.fs_valid = true;
        m.image_bytes = 650035; m.flash_bytes = 718848; m.ok = true;
        stub_memstat_set(m);
        go_row(SettingsPage::kMemoryRow + 5); render(ui, t, "k2_memory_low");
        go_row(SettingsPage::kScrubRow); render(ui, t, "k2_scrub");
        stub_memstat_set(memstat::Snapshot{});
    }
    ui.goto_page(kDiagPage, t + 100); render(ui, t, "diag");   // Diag's id: the System rows
    go_row(SettingsPage::kRows - 1); render(ui, t, "k2_system_end");
    go_row(SettingsPage::kBootRow); render(ui, t, "k2_bootinfo");
    kk(Button::Plus); render(ui, t, "k2_sharelog");

    // ChargerTest: setup page, then a full PD-only run to the results view. START refuses a live load, so the
    // meter reads an idle 5 V line (the same thing the run's own VBUS-safe check needs).
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
    for (uint32_t i = 0; i < k2::pd::kInlineQuietMs / 100 + 20; ++i) { t += 100; ui.tick(t); }   // the inline latch (quiet window) and the readout filters settle
    // OK on a Review row (0 Tests, 1 Depth, 2 Spoof): Review is the first page.
    const auto ct_row = [&](int row) {
        for (int i = 0; i < 6; ++i) ui.on_button(Button::Minus, ButtonEvent::Short, t);
        for (int i = 0; i < row; ++i) ui.on_button(Button::Plus, ButtonEvent::Short, t);
        ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100;
    };
    ui.goto_page(uint8_t(Page::ChargerTest), t + 100); render(ui, t, "ct_open");
    ct_row(0); render(ui, t, "ct_setup");
    uiprefs::legacy_units_shown = false; ui.charger_test_legacy_changed();   // Huawei/Samsung hidden: preset counts and the Custom list lose them
    ui.goto_page(uint8_t(Page::Lines), t + 100);   // leave and re-enter so the page re-reads the switch
    ui.goto_page(uint8_t(Page::ChargerTest), t + 100); ct_row(0); render(ui, t, "ct_setup_hidden");
    for (int i = 0; i < ct::kMaxSteps; ++i) ui.on_button(Button::Minus, ButtonEvent::Short, t);
    for (int i = 0; i < 4; ++i) ui.on_button(Button::Plus, ButtonEvent::Short, t);
    ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100;   // Custom
    render(ui, t, "ct_custom_hidden");
    ui.on_button(Button::Back, ButtonEvent::Short, t); t += 100;
    uiprefs::legacy_units_shown = true; ui.charger_test_legacy_changed();
    ui.goto_page(uint8_t(Page::Lines), t + 100);
    ui.goto_page(uint8_t(Page::ChargerTest), t + 100); ct_row(0); render(ui, t, "ct_setup_shown");
    static const uint8_t kPdOnly[] = {uint8_t(ct::Unit::Pd), uint8_t(ct::Unit::PdLow)};
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    for (int i = 0; i < ct::kMaxSteps; ++i) ui.on_button(Button::Minus, ButtonEvent::Short, t);   // to the top
    for (int i = 0; i < 2; ++i) ui.on_button(Button::Plus, ButtonEvent::Short, t);   // the "PD only" preset row (same units as above)
    ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100;   // a preset picks and returns to Review
    ct_row(2); render(ui, t, "ct_cable");
    ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100;   // the identity in force -> Review
    render(ui, t, "ct_review");
    for (int i = 0; i < 6; ++i) ui.on_button(Button::Minus, ButtonEvent::Short, t);
    render(ui, t, "ct_review_tests");                               // the focus look of a row that opens
    ui.on_button(Button::Plus, ButtonEvent::Short, t); render(ui, t, "ct_review_level");
    ui.on_button(Button::Plus, ButtonEvent::Short, t); render(ui, t, "ct_review_spoof");
    ui.on_button(Button::Plus, ButtonEvent::Short, t); t += 100;    // back to START
    // Review (no alert band; START's hint is the other-port reminder) in all four rotations, idle, then armed for its single confirm.
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        char nm[32];
        ui.set_rotation(rot, t); t += 200;
        std::snprintf(nm, sizeof nm, "ct_review_rot%u", unsigned(rot)); render(ui, t, nm);
        ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100;   // START: the confirm window
        std::snprintf(nm, sizeof nm, "ct_confirm_rot%u", unsigned(rot)); render(ui, t, nm);
        ui.on_button(Button::Back, ButtonEvent::Short, t); t += 100;   // disarm
        for (int i = 0; i < 4 && ui.charger_test_cursor() != 3; ++i) { ui.on_button(Button::Plus, ButtonEvent::Short, t); t += 100; }
    }
    ui.set_rotation(rot_ct(), t); t += 200;
    // Each scene is checked against the stage it is named after, so a change of the START flow cannot silently
    // retitle a scene. The first START press opens the confirm window on Review (no dialog: the cable identity was
    // chosen from Review's Spoof row).
    CHECK_EQ(ui.charger_test_stage(), kStageReview);
    ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100;   // START: the confirm window
    CHECK_EQ(ui.charger_test_stage(), kStageReview);
    render(ui, t, "ct_confirm");
    ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100;   // confirm: the run starts
    CHECK_EQ(ui.charger_test_busy(), true);
    for (; t <= 400000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(ui.charger_test_stage(), kStageResults);
    render(ui, t, "ct_results");

    // Device twins: the list against a CUKTECH C1 (fixed 5-20 V 3 A, PPS 3.3-11 V 3 A), then the confirm, a run and its result.
    fixture();
    stub_twin_reset();
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;   // idle line: the run refuses a device inline
    for (uint32_t i = 0; i < k2::pd::kInlineQuietMs / 100 + 20; ++i) { t += 100; ui.tick(t); }
    g_stub.caps = {}; g_stub.session++;   // another charger, not a cut of the one before
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2;
    for (uint32_t w : {0x0A01912Cu, 0x0002D12Cu, 0x0003C12Cu, 0x0004B12Cu, 0x0006412Cu, 0xC8DC323Cu, 0xC990323Cu})
        g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);
    stub_twin_add("Google 33W", {0x3601912C, 0x0002D12C, 0xC0DC323C});
    stub_twin_add("Lenovo 5V", {0x3601912C});
    stub_twin_add("OnePlus 55W", {0x2601912C, 0x0002D12C, 0x0003C12C, 0xC0DC3264});
    stub_twin_add("Samsung Galaxy S24 Ultra", {0x2601912C, 0x0002D12C, 0xC0DC3264});
    const auto key = [&](Button b, int n = 1) { for (int i = 0; i < n; i++) { ui.on_button(b, ButtonEvent::Short, t); t += 100; } };
    ui.goto_page(uint8_t(Page::Lines), t + 100);
    ui.push_menu(Menu::Twin, t + 100); render(ui, t, "twin_list");      // Google focused: full power
    key(Button::Plus, 2);
    render(ui, t, "twin_cable");                                         // OnePlus focused: limited by the cable
    key(Button::Ok);
    render(ui, t, "twin_detail");                                        // OnePlus: gets / wants, Wants / Offer / USB, Prove live
    key(Button::Plus, 3);
    CHECK_EQ(ui.twin_page().action(), TwinPage::kActDelete);
    render(ui, t, "twin_detail_delete");                                 // the page scrolled to Delete twin
    key(Button::Ok);
    render(ui, t, "twin_delete_confirm");                                // armed: CONFIRM, the 5 s drain
    key(Button::Back);                                                   // disarm
    key(Button::Back);                                                   // the list
    key(Button::Plus);
    key(Button::Ok);
    render(ui, t, "twin_long");                                          // a 24-character name on its body row
    key(Button::Back);
    key(Button::Minus, 2);
    key(Button::Ok);
    render(ui, t, "twin_detail_5v");                                     // Lenovo 5V: sits on 5 V, red numbers
    const auto kept_caps = g_stub.caps;
    g_stub.caps = {};
    t += 400; ui.tick(t);
    render(ui, t, "twin_detail_nocharger");                              // no prediction: faint "--", neutral wants
    g_stub.caps = {};                                                    // an Apple brick: fixed levels only, 15 V 2 A, 20 V 1.5 A
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2;
    for (uint32_t w : {0x0A01912Cu, 0x0002D12Cu, 0x0004B0C8u, 0x00064096u})
        g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);
    t += 400; ui.tick(t);
    render(ui, t, "twin_detail_apple");                                  // Source column: "5 9 15 20V", never "5-20V 3A"
    g_stub.caps = kept_caps;
    t += 400; ui.tick(t);
    key(Button::Back);
    key(Button::Minus);
    key(Button::Ok);                                                     // Google's detail
    CHECK_EQ(ui.twin_page().action(), TwinPage::kActProve);
    key(Button::Ok);
    render(ui, t, "twin_confirm");                                       // Prove live armed
    key(Button::Ok);
    ui.tick(t); t += 150; ui.tick(t);
    dump("twin_running");                                                // Asked / VBUS in the box
    for (int i = 0; i < 600 && twin_hw::live_running(); i++) { t += 25; ui.tick(t); }
    render(ui, t, "twin_done");                                          // proved: the pass cell, "proved 33W"
    key(Button::Back);
    render(ui, t, "twin_list_proved");                                   // the list wears the verdict cell
    g_stub.twin_attach_caps.valid = true;                                // the attach lists nothing the twin can use: skipped
    g_stub.twin_attach_caps.pdos[g_stub.twin_attach_caps.num_pdos++] = pd::decode_pdo(0x0003C12Cu);
    key(Button::Ok); key(Button::Ok); key(Button::Ok);
    for (int i = 0; i < 600 && twin_hw::live_running(); i++) { t += 25; ui.tick(t); }
    g_stub.twin_attach_caps = {};
    g_stub.caps = kept_caps;
    t += 400; ui.tick(t);
    render(ui, t, "twin_skipped");                                       // the dash and "Skipped, nothing usable"
    key(Button::Back);
    render(ui, t, "twin_list_skipped");
    key(Button::Plus, 4);
    render(ui, t, "twin_learn");                                         // the Learn row
    key(Button::Ok);
    render(ui, t, "twin_learn_refused");                                 // nothing identified: the footer says so
    g_stub.caps = {};                                                    // a device inline behind a charger that listed nothing
    g_stub.pm.vbus_mv = 15000; g_stub.pm.current_ma = 1500; g_stub.pm.power_mw = 22500;
    for (int i = 0; i < 6; i++) { t += 100; ui.tick(t); }
    CHECK_EQ(ui.link().inline_mode(), true);
    t += 3000; ui.tick(t);                                               // the refusal note times out
    key(Button::Plus);
    render(ui, t, "twin_ask_again");                                     // the extra row after Learn, "No charger. No predictions"
    key(Button::Ok);
    render(ui, t, "twin_ask_again_confirm");                             // armed: "Resets the link. Confirm"
    key(Button::Ok);
    render(ui, t, "twin_ask_again_wait");                                // the Hard Reset went out: "Asking the charger again"
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;   // the device is gone: the row goes with it
    for (uint32_t i = 0; i < k2::pd::kInlineHoldMs / 100 + 80; ++i) { t += 100; ui.tick(t); }
    g_stub.caps = {};
    stub_twin_reset();
    ui.tick(t); t += 400; ui.tick(t);
    render(ui, t, "twin_empty");

    // Twin Details (UI_SYSTEM 9.10): a rich twin (fixed + variable + PPS, a sniffed Request, identity, USB both ways), then the
    // sniff-only twin 1 of the K2 (fixed 5 V + variable 5-20 V, its Request, nothing else). Each: the top, then scrolled to the end.
    g_stub.caps = kept_caps;
    {
        twin::Twin &r = g_stub.twins[stub_twin_add("Pixel 9 Pro", {0x3601912Cu, (2u << 30) | (400u << 20) | (100u << 10) | 320u, 0xC0DC323Cu},
                                                   0x18D1, 0x4EE7) - 1].second;
        r.pd_rev = 2;
        r.id_hi = 2u << 4;
        r.rdo = (2u << 28) | (300u << 10) | 300u;
        r.rdo_pdo = 0x0002D12Cu;
        r.revision = 0x31100000u;
        r.decl.n_pt = 1;
        r.decl.pt = {0x11000003u, 0};   // UFP VDO: USB 3.2 Gen2
        r.decl.n_svids = 2;
        r.decl.svids = {0xFF01, 0x8087};
        r.obs.valid = true;
        r.obs.family = 2;
        r.obs.mbps = 10000;
        r.obs.flags = twin::kObsDp | twin::kObsDp2;
        twin::Twin &s = g_stub.twins[stub_twin_add("Device 65W", {0x0001912Cu, (2u << 30) | (400u << 20) | (100u << 10) | 320u}) - 1].second;
        s.pd_rev = 2;
        s.rdo = (4u << 28) | (325u << 10) | 325u;
        s.rdo_pdo = (400u << 10) | 325u;
        g_stub.twin_gen++;
    }
    ui.tick(t); t += 400; ui.tick(t);
    while (ui.menu_depth() > 0) key(Button::Back);                       // the ask-again flow left the Twins page
    ui.push_menu(Menu::Twin, t + 100);
    ui.tick(t); t += 400; ui.tick(t);
    key(Button::Minus, 5);                                               // the top of the list
    key(Button::Ok);                                                     // Pixel 9 Pro's detail
    render(ui, t, "twin_detail_var");                                    // the device range row: its PPS wins over the variable PDO
    key(Button::Minus);
    render(ui, t, "twin_detail_details_row");                            // Details focused: chevron, note
    key(Button::Ok);
    render(ui, t, "twin_details_full");
    key(Button::Plus, 30);
    render(ui, t, "twin_details_full_end");
    key(Button::Back);
    key(Button::Back);
    key(Button::Plus);
    key(Button::Ok);                                                     // Device 65W (twin 1)
    render(ui, t, "twin_detail_sparse");                                 // "5V" over "var 5-20V 3.2A"
    key(Button::Minus);
    key(Button::Ok);
    render(ui, t, "twin_details_sparse");
    key(Button::Plus, 30);
    render(ui, t, "twin_details_sparse_end");
    key(Button::Back);
    key(Button::Back);

    // Loop probe: idle (no stored result), the armed START, a step in flight, the CC step, the QR view it ends in, the
    // table after BACK from it, and a refusal (VBUS above 5.5 V).
    fixture();
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
    ui.goto_page(uint8_t(Page::Lines), t + 100);
    CHECK_EQ(ui.push_menu(Menu::LoopProbe, t + 100), true);
    render(ui, t, "loop_idle");
    ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100;
    render(ui, t, "loop_confirm");
    ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100;
    CHECK_EQ(ui.loop_probe_busy(), true);
    for (int i = 0; i < 6; i++) { t += 150; ui.tick(t); }
    dump("loop_running");
    for (int i = 0; i < 400 && ui.loop_probe_busy() && ui.loop_probe_page()->footer() != "CC step may drop VBUS"; i++) { t += 25; ui.tick(t); }
    ui.tick(t); t += 100; ui.tick(t);
    dump("loop_cc");
    for (int i = 0; i < 2000 && ui.loop_probe_busy(); i++) { t += 25; ui.tick(t); }
    CHECK_EQ(ui.menu() == Menu::Share, true);
    render(ui, t, "loop_share");
    ui.on_button(Button::Back, ButtonEvent::Short, t); t += 100;
    render(ui, t, "loop_done");
    g_stub.lp_vbus_mv = 9000;
    ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100;
    ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100;
    render(ui, t, "loop_refused");
    g_stub.lp_vbus_mv = 5050;

    // PD diagnosis: the Tools view of case 1 (Legion rear port on a 60 W hub), its rows focused one by one, the 70 W ramp,
    // a finished session (LAST) and the empty state; then Home row 1 with each of them.
    fixture();
    const pd::diag::Report kCase1 = diag_fixture::case1();
    const pd::diag::Report kRamp = diag_fixture::report("tests/fixtures/bbdiag/ramp_70w.raw");
    const pd::diag::Report kStress = diag_fixture::report("tests/fixtures/bbdiag/stress_soft_resets.raw");
    const pd::diag::Report kInline = diag_fixture::report("tests/fixtures/bbdiag/legion_inline.raw");
    g_stub.diag_report = kCase1;
    g_stub.diag_state = 1;
    ui.goto_page(uint8_t(Page::Lines), t + 100);
    ui.push_menu(Menu::Diagnosis, t + 100); render(ui, t, "diagnosis_case1");
    const unsigned n1 = pd::diag::screen::row_count(kCase1);
    for (unsigned i = 1; i < n1; i++) {
        ui.on_button(Button::Plus, ButtonEvent::Short, t); t += 100;
        char name[40];
        std::snprintf(name, sizeof name, "diagnosis_case1_r%u", i);
        render(ui, t, name);
    }
    g_stub.diag_report = kRamp;
    for (unsigned i = 0; i < n1; i++) { ui.on_button(Button::Minus, ButtonEvent::Short, t); t += 100; }
    render(ui, t, "diagnosis_ramp");
    g_stub.diag_report = kStress;
    render(ui, t, "diagnosis_stress");
    g_stub.diag_report = kCase1;
    g_stub.diag_state = 2;
    render(ui, t, "diagnosis_last");
    g_stub.diag_report = {};
    g_stub.diag_state = 0;
    render(ui, t, "diagnosis_empty");
    {   // a mixed report: the copy of several findings (each row focused in turn shows its note)
        using namespace pd::diag;
        Report mix;
        mix.empty = false;
        mix.vbus_mv = 20000;
        mix.power = kPowerOk;
        mix.snk_noun = "Laptop"; mix.src_noun = "charger";
        const Finding fs[] = {
            {Sev::Warn, Group::Roles, Code::EprFailed, 0, 1, 0, 0, 0},
            {Sev::Warn, Group::Contract, Code::WaitLoop, 0, 5, 0, 0, 0},
            {Sev::Warn, Group::Contract, Code::ManyRequests, 0, 40, 0, 0, 0},
            {Sev::Warn, Group::Contract, Code::Reattach, 127000, 2, 0, 0, 0},
            {Sev::Info, Group::Link, Code::RxBad, 0, 2, 0, 0, 0},
            {Sev::Info, Group::Link, Code::CaptureGap, 0, 3, 0, 0, 0},
        };
        for (const auto& f : fs) mix.f[mix.n++] = f;
        mix.quiet_quality = mix.band_checked = mix.quiet_roles = true;
        g_stub.diag_report = mix;
        g_stub.diag_state = 1;
        ui.on_button(Button::Minus, ButtonEvent::Short, t); t += 100;
        render(ui, t, "diagnosis_mix");
        for (unsigned i = 1; i < 6; i++) {
            ui.on_button(Button::Plus, ButtonEvent::Short, t); t += 100;
            char name[40];
            std::snprintf(name, sizeof name, "diagnosis_mix_r%u", i);
            render(ui, t, name);
        }
        g_stub.diag_report = {};
        g_stub.diag_state = 0;
    }
    // the same reports as the Log place: the stamp over the findings, the Black Box row last
    g_stub.diag_report = kCase1;
    g_stub.diag_state = 1;
    ui.goto_page(uint8_t(Page::Home), t); t += 100;
    ui.open_place(bench::Place::Log, t); render(ui, t, "place_log_case1");
    g_stub.diag_report = kRamp;
    render(ui, t, "place_log_ramp");
    pd::diag::Report sink = kCase1;   // an amber finding, link OK, K2 the sink: the chip is neutral, no standing pill
    for (unsigned i = 0; i < sink.n; i++) sink.f[i].sev = pd::diag::Sev::Warn;
    sink.empty = false; sink.link = 0; sink.power = pd::diag::kPowerActive;
    g_stub.diag_report = sink;
    render(ui, t, "place_log_sink");
    g_stub.diag_report = {};
    g_stub.diag_state = 0;
    static const struct { const pd::diag::Report* r; uint8_t state; const char* name; } kHome[] = {
        {&kCase1, 1, "home_diag_case1"}, {&kRamp, 1, "home_diag_ramp"}, {&kStress, 1, "home_diag_stress"},
        {&kInline, 1, "home_diag_inline"}, {nullptr, 0, "home_diag_none"}};
    ui.goto_page(uint8_t(Page::Home), t + 100);
    for (const auto& h : kHome) {
        g_stub.diag_report = h.r ? *h.r : pd::diag::Report{};
        g_stub.diag_state = h.state;
        render(ui, t, h.name);
        char w[24];
        pd::diag::Sev sev;
        pd::diag::screen::word(g_stub.diag_report, w, sev);
        printf("%-18s Diag %s (sev %d)\n", h.name, w, int(sev));
    }
    // Row 1 one event dwell later (home::kDiagEventDwellMs): an event word (the ramp's over-draw, the stress run's soft
    // resets) falls back to the next finding or the state word; case 1's power short is a condition and stays.
    for (const auto& h : kHome) {
        if (!h.r || h.r == &kInline) continue;
        g_stub.diag_report = pd::diag::Report{};
        ui.tick(t); t += 200;
        g_stub.diag_report = *h.r;
        g_stub.diag_state = h.state;
        for (uint32_t e = 0; e <= home::kDiagEventDwellMs; e += 200) { ui.tick(t); t += 200; }
        for (int i = 0; i < 400 && ui.painting(); i++) { ui.tick(t); t += 20; }
        char name[40];
        std::snprintf(name, sizeof name, "%s_after", h.name);
        render(ui, t, name);    }
    // The Connection page's Source tab with an open case-1 session: the verdict is its bar line.
    g_stub.diag_report = kCase1;
    g_stub.diag_state = 1;
    ui.goto_page(kPdPage, t + 100);
    render(ui, t, "pd_source_diag_case1");
    g_stub.diag_report = {};
    g_stub.diag_state = 0;

    // The Charger tab's offer groups: the 100 W bank (SPR and PPS, no EPR or AVS), then a 140 W EPR source rated by its PDP
    // (SPR split by current, EPR, PPS and an AVS range in watts).
    ui.goto_page(kPdPage, t + 100);
    render(ui, t, "charger_tab_bank");
    {
        const auto kept_caps = g_stub.caps;
        g_stub.caps = {};
        g_stub.caps.valid = true; g_stub.caps.active_cc = 1; g_stub.caps.spec_rev = 2; g_stub.caps.raw_header = 0x1181; g_stub.caps.epr = true;
        g_stub.caps.num_pdos = 9;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
        g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000};
        g_stub.caps.pdos[3] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
        g_stub.caps.pdos[4] = {pd::PdoType::Pps, 3300, 21000, 5000, 0, 105000};
        g_stub.caps.pdos[7] = {pd::PdoType::Fixed, 28000, 28000, 5000, 0, 140000};
        g_stub.caps.pdos[8] = {pd::PdoType::Avs, 15000, 28000, 5000, 0, 140000};
        g_stub.caps.rx_count++;
        g_stub.ext.caps_ext.valid = true; g_stub.ext.caps_ext.pdp_w = 140; g_stub.ext.caps_ext.epr_pdp_w = 140;
        for (int i = 0; i < 60; i++) { ui.tick(t); t += 100; }   // the shown caps settle before the rows follow them
        render(ui, t, "charger_tab_epr");
        g_stub.caps = kept_caps;
        g_stub.ext.caps_ext = {};
    }

    // The README's Home, Numbers, Lines, Bench, Battery and Settings pictures (docs/img/ui, tools/panel2png.py --scale 2): one live
    // session on a fresh Ui at rotation 3 - the 100 W charger's contract flowing, a healthy Black Box report, CC1 at the 3 A Rp level
    // with D+/D- at 0 V, the PD fast-charge verdict - so no row says "no session" or "--" beside a live contract. Frames are
    // named k2_mock_readme_*.
    {
        fixture();
        pd::diag::Report healthy;
        healthy.empty = false; healthy.power = pd::diag::kPowerOk;
        g_stub.diag_report = healthy;
        g_stub.diag_state = 1;
        k2::adc::Reading rd{};
        rd.cc1_mv = 1650; rd.cc2_mv = 0; rd.dp_mv = 0; rd.dm_mv = 0;
        rd.temp = {325, true, true};
        rd.mcu = {325, true, true};   // the Numbers Temp row reads the die sensor
        g_stub.adc = rd;
        g_stub.fc = k2::fastcharge::Protocol::Pd;
        static Ui live;
        live.init(0);
        live.configure_rotation(false, rot_pages());
        uint32_t tl = 1000;
        live.goto_page(uint8_t(Page::Home), tl); render(live, tl, "readme_home");
        live.goto_page(uint8_t(Page::Detail), tl + 100); render(live, tl, "readme_numbers");
        live.goto_page(uint8_t(Page::Lines), tl + 100); render(live, tl, "readme_lines");
        battery_frames(live, tl, "readme_");
        live.open_place(bench::Place::Battery, tl);   // the Bench cursor rests on the place last opened
        live.goto_page(uint8_t(Page::Lines), tl + 100); render(live, tl, "readme_bench");
        ring_frames(live, tl);
        live.goto_page(uint8_t(Page::Home), tl + 100); tl += 100;
        live.open_place(bench::Place::K2, tl);
        for (int i = 0; i < 400 && live.painting(); i++) live.tick(tl += 20);
        render(live, tl, "readme_place_k2");
        g_stub.diag_report = {};
        g_stub.diag_state = 0;
        g_stub.adc.reset();
    }

    // The ring overlay on a page a run keeps out: Link while the port goes back to 5 V.
    {
        fixture();
        static Ui bl;
        bl.init(0);
        bl.configure_rotation(false, rot_pages());
        uint32_t tb = 1000;
        g_stub.pm.vbus_mv = 9000;
        render(bl, tb, "ringaim_blocked_before");
        bl.stop_fc(tb += 100);
        bl.tick(tb += 100);
        bl.on_button(Button::Plus, ButtonEvent::Short, tb += 100);
        CHECK_EQ(bl.ports_busy(), true);
        render(bl, tb, "ringaim_blocked");
    }

    // The Link overview after an unplug: the held session stays readable, grey, with LAST pills (docs/ui/UI_SYSTEM.md).
    {
        fixture();
        static Ui gone;
        gone.init(0);
        gone.configure_rotation(false, rot_pages());
        uint32_t tg = 1000;
        gone.goto_page(uint8_t(Page::Home), tg);
        gone.on_button(Button::Back, ButtonEvent::Short, tg += 100);
        tg = ring_to(gone, ring::Pos::Link, tg, 100);
        gone.on_button(Button::Ok, ButtonEvent::Short, tg += 100);
        g_stub.cable_seq++;   // the cable's SOP' exchange was decoded: a scanned cable
        for (int i = 0; i < 3; i++) gone.tick(tg += 100);
        render(gone, tg, "ring05_link_live");
        g_stub.cc = 0; g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
        g_stub.contract = {}; g_stub.em = {}; g_stub.cable_full = {}; g_stub.cable_ans = {};
        for (int i = 0; i < 80; i++) gone.tick(tg += 100);
        render(gone, tg, "ring05_link_last");
    }

    // The Link overview's sections (docs/ui/UI_SYSTEM.md 5.17) on the worst cases: a 140 W EPR + AVS charger with an active
    // 240 W cable and a laptop asking EPR 28 V; a Xiaomi 120 W with four PPS ranges on a low live 20 V 1.35 A, a request alone;
    // a 45 W port with a phone on PPS and a plain cable. Frames: link_stack_140w, link_stack_mi120, link_stack_pps.
    {
        const auto fx = [](uint16_t mv, uint16_t ma) { return pd::Pdo{pd::PdoType::Fixed, mv, mv, ma, 0, uint32_t(mv) * ma / 1000u}; };
        const auto pps = [](uint16_t lo, uint16_t hi, uint16_t ma) { return pd::Pdo{pd::PdoType::Pps, lo, hi, ma, 0, uint32_t(hi) * ma / 1000u}; };
        const auto fxw = [](uint32_t mv, uint32_t ma) { return (mv / 50) << 10 | ma / 10; };
        const auto ppsw = [](uint32_t lo, uint32_t hi, uint32_t ma) { return 3u << 30 | (hi / 100) << 17 | (lo / 100) << 8 | ma / 50; };
        uint32_t sess = 100;
        const auto open_link = [&](Ui &u, uint32_t &tt, const char *name) {
            g_stub.session = ++sess;   // a new attach: the offer book starts over
            u.init(0);
            u.configure_rotation(false, rot_pages());
            u.goto_page(uint8_t(Page::Home), tt);
            u.on_button(Button::Back, ButtonEvent::Short, tt += 100);
            tt = ring_to(u, ring::Pos::Link, tt, 100);
            u.on_button(Button::Ok, ButtonEvent::Short, tt += 100);
            g_stub.cable_seq++;
            for (int i = 0; i < 3; i++) u.tick(tt += 100);
            render(u, tt, name);
        };
        static Ui st;
        uint32_t ts = 1000;
        fixture();
        const pd::Pdo c140[9] = {fx(5000, 3000), fx(9000, 3000), fx(12000, 3000), fx(15000, 3000), fx(20000, 5000),
                                 pps(3300, 21000, 3250), pps(3300, 11000, 5000), fx(28000, 5000),
                                 {pd::PdoType::Avs, 15000, 28000, 5000, 0, 140000}};
        for (int i = 0; i < 9; i++) g_stub.caps.pdos[i] = c140[i];
        g_stub.caps.num_pdos = 9; g_stub.caps.epr = true;
        g_stub.contract.pos = 8; g_stub.contract.mv = 28000; g_stub.contract.op_ma = g_stub.contract.max_ma = 5000; g_stub.contract.epr = true;
        g_stub.pm.vbus_mv = 28010; g_stub.pm.current_ma = 3430; g_stub.pm.power_mw = 96074;
        g_stub.em.max_voltage_v = 50; g_stub.em.max_current_a = 5; g_stub.em.max_power_w = 240; g_stub.em.epr_capable = true;
        g_stub.em.is_active = true; g_stub.em.vdo2_valid = true; g_stub.em.vdo_version = 3; g_stub.em.raw_vdos[5] = 1u << 9;
        g_stub.em.speed_str = "USB4 Gen3 (40G)"; g_stub.em.vendor_str = "UGREEN";
        const uint32_t lap[6] = {fxw(5000, 3000), fxw(9000, 3000), fxw(12000, 1500), fxw(15000, 3000), fxw(20000, 5000), fxw(28000, 5000)};
        g_stub.sink_seen.valid = true; g_stub.sink_seen.n = 6;
        for (int i = 0; i < 6; i++) g_stub.sink_seen.raw[i] = lap[i];
        g_stub.ident.dual_role = 1;
        g_stub.ident_current = true;
        open_link(st, ts, "link_stack_140w");
        // Each section focused in turn (the focused one fills the screen), then the ring view: every section one row.
        st.on_button(Button::Plus, ButtonEvent::Short, ts += 100);
        render(st, ts, "link_stack_140w_cable");
        st.on_button(Button::Plus, ButtonEvent::Short, ts += 100);
        render(st, ts, "link_stack_140w_sink");
        st.on_button(Button::Back, ButtonEvent::Short, ts += 100);
        render(st, ts, "link_stack_140w_ring");

        // The longest list: 11 PDOs (7 SPR, 4 EPR positions), no two sharing a row: the focused Charger fills the screen and
        // ends in "+N more". Frames: link_stack_11, link_stack_11_ring.
        fixture();
        const pd::Pdo c11[11] = {fx(5000, 3000), fx(9000, 2220), fx(12000, 2500), fx(15000, 1800), fx(20000, 5000),
                                 pps(3300, 21000, 5000), {pd::PdoType::Avs, 9000, 20000, 5000, 0, 100000}, fx(28000, 5000),
                                 fx(36000, 4000), fx(48000, 3000), {pd::PdoType::Avs, 15000, 48000, 5000, 0, 240000}};
        for (int i = 0; i < 11; i++) g_stub.caps.pdos[i] = c11[i];
        g_stub.caps.num_pdos = 11; g_stub.caps.epr = true;
        g_stub.contract.pos = 6; g_stub.contract.mv = 9020; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
        g_stub.pm.vbus_mv = 9020; g_stub.pm.current_ma = 2650; g_stub.pm.power_mw = 23903;
        static Ui u11;
        ts = 1000;
        open_link(u11, ts, "link_stack_11");
        u11.on_button(Button::Back, ButtonEvent::Short, ts += 100);
        render(u11, ts, "link_stack_11_ring");

        // Nothing on the port: every section its state word, the contract "none". Frame: link_empty.
        fixture();
        g_stub.caps = {}; g_stub.contract = {}; g_stub.em = {}; g_stub.cc = 0;
        g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
        static Ui ue;
        ts = 1000;
        open_link(ue, ts, "link_empty");

        fixture();
        const pd::Pdo mi[9] = {fx(5000, 3000), fx(9000, 3000), fx(12000, 2250), fx(15000, 1800), fx(20000, 1350),
                               pps(3300, 5900, 3000), pps(3300, 11000, 6100), pps(3300, 16000, 4100), pps(3300, 21000, 3000)};
        for (int i = 0; i < 9; i++) g_stub.caps.pdos[i] = mi[i];
        g_stub.caps.num_pdos = 9;
        g_stub.contract.pos = 5; g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = 1350;
        g_stub.em.max_voltage_v = 20; g_stub.em.max_current_a = 3; g_stub.em.max_power_w = 60; g_stub.em.speed_str = "USB 2.0 (480M)";
        static Ui mi120;
        ts = 1000;
        open_link(mi120, ts, "link_stack_mi120");

        fixture();
        const pd::Pdo p45[5] = {fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 2250), pps(3300, 11000, 3000)};
        for (int i = 0; i < 5; i++) g_stub.caps.pdos[i] = p45[i];
        g_stub.caps.num_pdos = 5;
        g_stub.contract.pos = 5; g_stub.contract.mv = 9200; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
        g_stub.pm.vbus_mv = 9210; g_stub.pm.current_ma = 2710; g_stub.pm.power_mw = 24959;
        g_stub.em = {};
        g_stub.pull_down = raclass::PullDown::None;
        const uint32_t ph[3] = {fxw(5000, 3000), ppsw(3300, 11000, 3000), fxw(9000, 3000)};
        g_stub.sink_seen.valid = true; g_stub.sink_seen.n = 3;
        for (int i = 0; i < 3; i++) g_stub.sink_seen.raw[i] = ph[i];
        static Ui p45u;
        ts = 1000;
        open_link(p45u, ts, "link_stack_pps");

        // Three requests (the frames keep their old compat-mark names): a bank on its best 20 V 3.25 A, a 65 W laptop on a
        // 45 W charger, the same with the RDO's Capability Mismatch bit. Frames: link_compat_ok/_short/_bad.
        const pd::Pdo c45[4] = {fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 2250)};
        const uint32_t lap65[4] = {fxw(5000, 3000), fxw(9000, 3000), fxw(15000, 3000), fxw(20000, 3250)};
        const uint32_t bank[3] = {fxw(5000, 3000), fxw(9000, 3000), fxw(20000, 3250)};
        for (int v = 0; v < 3; v++) {
            fixture();
            const bool ok = v == 0;
            if (!ok) {
                for (int i = 0; i < 4; i++) g_stub.caps.pdos[i] = c45[i];
                g_stub.caps.num_pdos = 4;
                g_stub.contract.pos = 4; g_stub.contract.op_ma = g_stub.contract.max_ma = 2250;
                g_stub.pm.vbus_mv = 20010; g_stub.pm.current_ma = 2180; g_stub.pm.power_mw = 43622;
            } else {
                g_stub.contract.pos = 5; g_stub.contract.op_ma = g_stub.contract.max_ma = 3250;
                g_stub.pm.vbus_mv = 20010; g_stub.pm.current_ma = 3120; g_stub.pm.power_mw = 62431;
            }
            g_stub.contract.mv = 20000;
            if (v == 2) g_stub.contract.flags = pd::kRdoFMismatch;
            g_stub.sink_seen.valid = true; g_stub.sink_seen.n = ok ? 3 : 4;
            for (int i = 0; i < g_stub.sink_seen.n; i++) g_stub.sink_seen.raw[i] = ok ? bank[i] : lap65[i];
            static Ui cus[3];   // one Ui per scene: the stale unplug of the first must not carry over
            Ui &cu = cus[v];
            ts = 1000;
            open_link(cu, ts, v == 0 ? "link_compat_ok" : v == 1 ? "link_compat_short" : "link_compat_bad");
            if (v == 0) {   // unplugged with the contract still held: grey rows, the LAST pill
                g_stub.cc = 0; g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
                for (int i = 0; i < 80; i++) cu.tick(ts += 100);
                render(cu, ts, "link_compat_stale");
            }
        }
        // A request with no sink caps.
        fixture();
        static Ui ku;
        ts = 1000;
        open_link(ku, ts, "link_compat_nocaps");
        // The contract on fake PDOs (match_live drops it).
        fixture();
        pd::set_fake(1);
        static Ui nu;
        ts = 1000;
        open_link(nu, ts, "link_compat_none");
        pd::set_fake(0);

        // The cable-limited charger (Link "Ask for 5A/EPR offers"): a Baseus 140 W on the bare top plug offers 3 A only, PDO1 EPR bit,
        // SCEDB PDP 100/140 W: the CABLE 3A pill and the best real offer as hero; the worst chip row with the PD limit armed; a spoof
        // presented that the charger still holds at 3 A; the read that worked (20 V 5 A, PPS 5 A, EPR 28 V and AVS); the Actions
        // with the read row on top. Frames: link_epr_bare, link_epr_bare_lim, link_epr_kept, link_epr_read, link_epr_actions.
        const auto baseus = [&](bool five) {
            fixture();
            const uint16_t a = five ? 5000 : 3000;
            const pd::Pdo bp[6] = {fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, a), pps(5000, 11000, a), pps(5000, 21000, a)};
            for (int i = 0; i < 6; i++) g_stub.caps.pdos[i] = bp[i];
            g_stub.caps.pdos[0].raw = fxw(5000, 3000) | 1u << 23;   // EPR capable
            g_stub.caps.num_pdos = 6;
            g_stub.ext.caps_ext.valid = true; g_stub.ext.caps_ext.pdp_w = 100; g_stub.ext.caps_ext.epr_pdp_w = 140;
            g_stub.contract.pos = 4; g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = a;
            g_stub.pm.vbus_mv = 20010; g_stub.pm.current_ma = 40; g_stub.pm.power_mw = 800;   // the K2 alone: its own contract, no load
            g_stub.sink.state = pd::SinkState::Ready;
            g_stub.caps_this_attach = true;
            g_stub.em = {};
            // The EPR list (HW 2026-12-03: listed on the bare plug too) repeats the SPR offers in positions 1..7 (padded), the EPR
            // ones from 8 (the raw words: pdo_at decodes them).
            g_stub.epr_info_caps.valid = true; g_stub.epr_info_caps.num_pdos = 9;
            for (int i = 0; i < 6; i++) g_stub.epr_info_caps.pdos[i] = g_stub.caps.pdos[i];
            g_stub.epr_info_caps.pdos[7].raw = fxw(28000, 5000);
            g_stub.epr_info_caps.pdos[8].raw = 3u << 30 | 1u << 28 | (280u << 17) | (150u << 8) | 140u;
        };
        baseus(false);
        static Ui eb;
        ts = 1000;
        open_link(eb, ts, "link_epr_bare");
        baseus(false);
        g_stub.lim.state = pd::LimState::Armed; g_stub.lim.limit_mw = 27000; g_stub.lim.cfg = pd::lim_config_watts(27000);
        static Ui el;
        ts = 1000;
        open_link(el, ts, "link_epr_bare_lim");
        g_stub.lim = {};
        baseus(false);
        emk_spoof::arm(emrec::builtin_cable(1), {});
        static Ui ek;
        ts = 1000;
        open_link(ek, ts, "link_epr_kept");
        ek.open_place_actions(bench::Place::Charger, ts += 100);
        render(ek, ts, "link_epr_actions");
        emk_spoof::disarm();
        baseus(true);
        static Ui er;
        ts = 1000;
        open_link(er, ts, "link_epr_read");
        fixture();
        g_stub.session = ++sess;
    }

    // The PD limit (docs/ui/UI_SYSTEM.md 5.4, 6.5, 7.4, 7.9): the Tools row armed, the picker for a 100 W and a 65 W charger,
    // the LINK chip and the Home protocol suffix. Frames: pdlimit_*.
    {
        fixture();
        g_stub.lim.state = pd::LimState::Armed; g_stub.lim.limit_mw = 27000; g_stub.lim.cfg = pd::lim_config_watts(27000);
        static Ui pl;
        pl.init(0);
        pl.configure_rotation(false, rot_pages());
        uint32_t tp = 1000;
        const auto key = [&](Button b, ButtonEvent e = ButtonEvent::Short) { pl.on_button(b, e, tp += 100); };
        pl.goto_page(uint8_t(Page::Home), tp); render(pl, tp, "pdlimit_home");
        pl.goto_page(uint8_t(Page::Lines), tp + 100);
        pl.context().keep.tools_sel = 0;
        pl.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), tp + 100);
        for (int i = 0; i < ToolsPage::kLimitRow; i++) key(Button::Plus);   // the PD Limit row, wherever the list ends
        render(pl, tp, "pdlimit_tools_armed");
        key(Button::Ok); render(pl, tp, "pdlimit_picker_100w");
        key(Button::Back);
        g_stub.caps.num_pdos = 4;
        g_stub.caps.pdos[3] = {pd::PdoType::Fixed, 20000, 20000, 3250, 0, 65000};
        pl.goto_page(uint8_t(Page::Lines), tp + 100);
        pl.context().keep.tools_sel = 0;
        pl.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), tp + 100);
        for (int i = 0; i < ToolsPage::kLimitRow; i++) key(Button::Plus);   // the PD Limit row, wherever the list ends
        key(Button::Ok); render(pl, tp, "pdlimit_picker_65w");
        // Max V then that voltage's Max A (0.25 A steps up to the offer): 20 V at 3.25 A, then PPS 9 V on the 100 W list.
        key(Button::Minus); key(Button::Plus); key(Button::Ok); render(pl, tp, "pdlimit_va_fixed_edit");   // Fixed
        key(Button::Plus); key(Button::Ok);
        for (int i = 0; i < 4; i++) key(Button::Plus);
        render(pl, tp, "pdlimit_va_fixed_v");
        key(Button::Ok); render(pl, tp, "pdlimit_va_fixed_a");
        for (int i = 0; i < 10; i++) key(Button::Plus);
        render(pl, tp, "pdlimit_va_fixed_a_end");
        for (int i = 0; i < 3; i++) key(Button::Back);
        g_stub.caps.num_pdos = 7;
        g_stub.caps.pdos[3] = {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000};
        pl.goto_page(uint8_t(Page::Lines), tp + 100);
        pl.context().keep.tools_sel = 0;
        pl.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), tp + 100);
        for (int i = 0; i < ToolsPage::kLimitRow; i++) key(Button::Plus);   // the PD Limit row, wherever the list ends
        key(Button::Ok);
        key(Button::Minus); key(Button::Minus); key(Button::Plus); key(Button::Plus);   // PPS
        key(Button::Ok); key(Button::Plus); key(Button::Ok);
        for (int i = 0; i < 6; i++) key(Button::Plus);
        render(pl, tp, "pdlimit_va_pps_v");
        key(Button::Ok); render(pl, tp, "pdlimit_va_pps_a");
        for (int i = 0; i < 17; i++) key(Button::Plus);
        render(pl, tp, "pdlimit_va_pps_a_end");
        pl.goto_page(uint8_t(Page::Home), tp + 100);
        pl.on_button(Button::Back, ButtonEvent::Short, tp += 100);
        tp = ring_to(pl, ring::Pos::Link, tp, 100);
        key(Button::Ok);
        for (int i = 0; i < 3; i++) pl.tick(tp += 100);
        render(pl, tp, "pdlimit_link_chip");
        g_stub.lim = {};
    }

    // Trigger: the merged list (PD offers, then Scan and the FC modes), the shared Value / Confirm / Live
    // screens for FC and for PD, then the list with a load behind the K2 and with no PD offers.
    {
        fixture();
        g_stub.pm.vbus_mv = 5020; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;   // nothing on the far port
        g_stub.link_inline = false;
        g_stub.contract = {};
        static Ui tg;
        tg.init(0);
        tg.configure_rotation(false, rot_pages());
        uint32_t tt = 1000;
        const auto key = [&](Button b, ButtonEvent e = ButtonEvent::Short) { tg.on_button(b, e, tt += 100); };
        tg.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Trigger), tt += 100); render(tg, tt, "trigger");
        to_fc(tg, 2, tt += 100); render(tg, tt, "trigger_fc");                           // QC3
        key(Button::Ok); render(tg, tt, "trigger_value_fc");
        key(Button::Ok); render(tg, tt, "trigger_confirm_fc");
        key(Button::Ok); render(tg, tt, "trigger_armed_fc");
        key(Button::Ok);
        g_stub.fc_state = static_cast<int>(fc::State::Active); g_stub.fc_proto = static_cast<int>(fc::Proto::Qc3);
        g_stub.fc_target_mv = 9000; g_stub.pm.vbus_mv = 9020; g_stub.pm.current_ma = 1240;
        render(tg, tt, "trigger_live_fc");
        key(Button::Back);                                                               // Stop: the release monitor
        render(tg, tt, "trigger_release_fc");
        g_stub.fc_state = 0; g_stub.pm.vbus_mv = 5010; g_stub.pm.current_ma = 0;
        for (int n = 0; n < 60; ++n) tg.tick(tt += 100);                                 // safe, the toast gone
        for (int i = 0; i < 24 && !(tg.trigger_page()->pick().kind == trig::Pick::Pd && tg.trigger_page()->pick().index == 6); i++)
            key(Button::Minus);                                                          // PPS 3.3-20V
        render(tg, tt, "trigger_pd");
        key(Button::Ok); render(tg, tt, "trigger_value_pd");
        key(Button::Minus, ButtonEvent::Long); key(Button::Ok); render(tg, tt, "trigger_current_pd");
        key(Button::Ok); render(tg, tt, "trigger_confirm_pd");
        key(Button::Ok); render(tg, tt, "trigger_armed_pd");
        key(Button::Ok);
        g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.held = true; g_stub.sink.pos = 7;
        g_stub.sink.mv = 19000; g_stub.sink.ma = 5000;
        g_stub.pm.vbus_mv = 18980; g_stub.pm.current_ma = 2310;
        render(tg, tt, "trigger_live_pd");
        key(Button::Back);                                                               // Stop: released, still Live
        g_stub.sink = {}; g_stub.pm.vbus_mv = 5010; g_stub.pm.current_ma = 0;
        key(Button::Back);                                                               // the list
        tg.goto_page(static_cast<uint8_t>(Page::Home), tt += 100);
        g_stub.caps.num_pdos = 0; g_stub.caps.valid = false;
        tg.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::PdTrigger), tt += 100); render(tg, tt, "trigger_nopd");   // the old id
        g_stub.caps.num_pdos = 7; g_stub.caps.valid = true;
        g_stub.pm.current_ma = 1834; g_stub.trig_refusal = pd::TriggerRefusal::Inline;   // a sink behind the K2
        for (int n = 0; n < 8; ++n) tg.tick(tt += 100);
        render(tg, tt, "trigger_load");
        // The FC scan: three steps done (one gave 9 V, one no reply, one skipped), the fourth running; then all seven done.
        g_stub.trig_refusal = {}; g_stub.pm.current_ma = 0;
        g_stub.fc_scan_res = {{fc::Proto::Fcp, fc::Outcome::Accepted, 9010}, {fc::Proto::Scp, fc::Outcome::Rejected, 0},
                              {fc::Proto::Afc, fc::Outcome::Skipped, 0}};
        g_stub.fc_scanning = true; g_stub.fc_scan_step = 3;
        for (int n = 0; n < 4; ++n) tg.tick(tt += 100);
        render(tg, tt, "trigger_scan_running");
        for (std::size_t k = 3; k < fc::kScanSteps; ++k)
            g_stub.fc_scan_res.push_back({fc::kScanOrder[k], k == 4 ? fc::Outcome::Accepted : fc::Outcome::Rejected, k == 4 ? 12030 : 0});
        g_stub.fc_scanning = false;
        for (int n = 0; n < 4; ++n) tg.tick(tt += 100);
        render(tg, tt, "trigger_scan_done");
        g_stub.fc_scan_res.clear();
    }

    // Home on a USB-A port that pulses VBUS with no sink (pattern usb-a-sink-probe-pulse, the measured train): one steady screen,
    // the info rows name the pulses. Frames home_pulse_rot0..3.
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        const auto line = [](uint32_t at) {
            const int32_t mv = pulse_trace::at(at);
            g_stub.pm.vbus_mv = g_stub.pm_fast_mv = mv; g_stub.pm_fast_set = true;
            adc::Reading a{}; a.cc1_mv = mv >= 3300 ? 3300 : mv; a.cc2_mv = 1700; g_stub.adc = a;
        };
        g_stub = {}; pd::set_fake(0); g_stub.pm_online = true; line(0);
        Ui hp; hp.init(0); hp.configure_rotation(false, rot);
        uint32_t tp = 1000;
        hp.goto_page(uint8_t(Page::Home), tp);
        for (; tp < 4000; tp += 20) { line(tp); hp.tick(tp); }
        char name[24]; std::snprintf(name, sizeof name, "home_pulse_rot%u", unsigned(rot));
        for (int more = 0; more < 40 && hp.painting(); ++more) { line(tp); hp.tick(tp); tp += 20; }
        dump(name);
        if (rot == 0) {   // the ring view, where the K2 rests
            hp.on_button(Button::Back, ButtonEvent::Short, tp);
            for (int k = 0; k < 40; ++k) { line(tp); hp.tick(tp); tp += 20; }
            dump("home_pulse_ring_rot0");
        }
        hp.goto_page(uint8_t(Page::Graphs), tp);   // Graphs holds Idle the same way, its word names the pulses
        for (int k = 0; k < 60; ++k) { line(tp); hp.tick(tp); tp += 20; }
        for (int more = 0; more < 40 && hp.painting(); ++more) { line(tp); hp.tick(tp); tp += 20; }
        std::snprintf(name, sizeof name, "graphs_pulse_rot%u", unsigned(rot));
        dump(name);
    }

    printf("mockups dumped\n");
    return test_report("test_ui_mockup");
}
