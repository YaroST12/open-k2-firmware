// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Paint census: where the pixels sent to the panel go, by scenario and by the call stack of each stream window
// (tests/fake_lcd.h lcd_census_*). Not a pass/fail test: it prints CENSUS / FRAMES lines for tools/paint_census.py.
//   host-build/test_ui_paint_census > runs/draw-protocol/census.txt
//   python3 tools/paint_census.py host-build/test_ui_paint_census runs/draw-protocol/census.txt
// K2_CENSUS_ONLY=<prefix> runs only the scenarios whose label starts with it; K2_CENSUS_FAST=1 cuts the charger-test run short.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>

#include "fake_lcd.h"
#include "test_util.h"
#include "ui_nav.h"
#include "ui_stubs.h"
#include "ui_walk.h"
#include "k2/chargertest/charger_test.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/ui/capture.hpp"
#include "k2/ui/ui.hpp"

using namespace k2;
namespace ct = charger_test;

namespace {

uint32_t g_now = 1000;
// The settled panel at a scenario's end, as FNV-1a: a redraw scheme must leave every scenario on the same pixels.
void panel_hash(const char *label) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) h = (h ^ g_panel[i]) * 16777619u;
    std::printf("PANEL %s %08x\n", label, unsigned(h));
}
// Pixel-exactness of the incremental paint: the panel against the page rendered whole at the same instant into a full-screen
// sink (Ui::render_for_capture, the screenshot path; no tick, no time passes). Any retained diff state that went stale shows here.
// capture_end() resyncs the real panel, so the census is paused around it.
namespace oracle {
uint16_t g_img[LCD_WIDTH * LCD_HEIGHT];
unsigned g_x0, g_y0, g_x1, g_y1, g_x, g_y;
void begin(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) { g_x0 = g_x = x0; g_y0 = g_y = y0; g_x1 = x1; g_y1 = y1; }
void put(uint16_t c) {
    if (g_x < 240 && g_y < 240) g_img[g_y * 240 + g_x] = c;
    if (++g_x > g_x1) { g_x = g_x0; if (++g_y > g_y1) g_y = g_y0; }
}
void pixels(const uint16_t *px, uint32_t n) { for (uint32_t i = 0; i < n; i++) put(px[i]); }
void fill(uint16_t c, uint32_t n) { for (uint32_t i = 0; i < n; i++) put(c); }
const lcd::Sink kSink = {begin, pixels, fill};
}  // namespace oracle
uint16_t g_before[LCD_WIDTH * LCD_HEIGHT];   // the incremental panel, taken before the capture resyncs it
void exactness_check(Ui &ui, const char *label) {
    // Inputs held: the throttled readouts (at most 4 updates a second) catch up with the values a whole render reads.
    for (int i = 0; i < 30; ++i) { g_now += 50; fusb302::service(); ui.tick(g_now); lcd_census_frame(); }
    for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(g_now);
    const bool was_on = lcd_census_on();
    lcd_census_enable(false);
    std::memcpy(g_before, g_panel, sizeof g_before);
    CHECK_EQ(capture_begin(ui), true);
    lcd::set_sink(&oracle::kSink);
    ui.render_for_capture(g_now);
    lcd::set_sink(nullptr);
    capture_end(ui, g_now);
    unsigned diff = 0;
    int x0 = 240, y0 = 240, x1 = -1, y1 = -1;
    for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i)
        if (g_before[i] != oracle::g_img[i]) {
            ++diff;
            x0 = std::min(x0, i % 240); x1 = std::max(x1, i % 240);
            y0 = std::min(y0, i / 240); y1 = std::max(y1, i / 240);
        }
    if (diff) {
        std::printf("EXACT %s: %u px differ from a whole render, x %d..%d y %d..%d\n", label, diff, x0, x1, y0, y1);
        if (const char *dir = std::getenv("K2_CENSUS_DUMP")) {   // raw RGB565 panels: <label>.inc and <label>.full
            char path[256];
            std::snprintf(path, sizeof path, "%s/%s.inc", dir, label);
            if (std::FILE *f = std::fopen(path, "wb")) { std::fwrite(g_before, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
            std::snprintf(path, sizeof path, "%s/%s.full", dir, label);
            if (std::FILE *f = std::fopen(path, "wb")) { std::fwrite(oracle::g_img, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        }
    }
    // Mid-run Running frames (ct.t*) already differ from a whole render at k2/integ 0299bed3 (the delta line and, right after a
    // new request, the hero and window line): reported, not failed here; a redraw scheme must leave the same EXACT lines.
    if (std::strncmp(label, "ct.t", 4) != 0) CHECK_EQ(diff, 0u);
    if (was_on) lcd_census_enable(true);
}
// The meter's wander in mV (K2_CENSUS_JITTER, default 20): how many hero digits move per update follows it.
int jitter_mv() {
    const char *e = std::getenv("K2_CENSUS_JITTER");
    return e ? std::atoi(e) : 20;
}
bool wanted(const char *label) {
    const char *only = std::getenv("K2_CENSUS_ONLY");
    return !only || std::strncmp(label, only, std::strlen(only)) == 0;
}
void settle(Ui &ui) { for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(g_now); }
void tick(Ui &ui, int n = 1) {
    for (int i = 0; i < n; ++i) { g_now += kPageTickMs; ui.tick(g_now); lcd_census_frame(); }
}
void press(Ui &ui, Button b, ButtonEvent ev = ButtonEvent::Short) {
    ui.on_button(b, ev, g_now);
    g_now += 10;
    settle(ui);
    lcd_census_frame();
}

void meter_fixture() {
    g_stub = {};
    pd::set_fake(0);
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 20030; g_stub.pm.current_ma = 1520; g_stub.pm.power_mw = 30456;
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 7; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1;
    g_stub.caps.raw_header = 0x1181;
    g_stub.pd_seen_attach = true; g_stub.ol_facts.far_pd_message = true;
    const pd::Pdo mix[7] = {
        {pd::PdoType::Fixed, 0, 5000, 5000, 3000, 15000},   {pd::PdoType::Fixed, 0, 9000, 9000, 3000, 27000},
        {pd::PdoType::Fixed, 0, 15000, 15000, 3000, 45000}, {pd::PdoType::Fixed, 0, 20000, 20000, 5000, 100000},
        {pd::PdoType::Pps, 0, 3300, 11000, 5000, 55000},    {pd::PdoType::Pps, 0, 3300, 21000, 5000, 100000},
        {pd::PdoType::Avs, 0, 15000, 28000, 5000, 140000}};
    for (int i = 0; i < 7; i++) g_stub.caps.pdos[i] = mix[i];
}
// A live meter: VBUS wanders a few mV around its level, the current a few tens of mA (what a loaded charger shows).
void jitter(int i, int32_t vbus_mv, int32_t ma) {
    const int j = jitter_mv();
    g_stub.pm.vbus_mv = vbus_mv + (j ? (i * 37) % (2 * j + 1) - j : 0);
    g_stub.pm.current_ma = ma + (i * 53) % 97 - 48;
    g_stub.pm.power_mw = g_stub.pm.vbus_mv / 10 * g_stub.pm.current_ma / 100;
}

// A page with the meter live: settled first, then `steady` ticks of unchanged inputs and `live` ticks of a wandering reading.
void live_page(uint8_t page, uint8_t rot, const char *steady_label, const char *live_label) {
    if (!wanted(steady_label) && !wanted(live_label)) return;
    meter_fixture();
    static Ui ui;
    ui.init(g_now); ui.set_rotation(rot, g_now); ui.tick(g_now);
    ui.goto_page(page, g_now);
    for (int i = 0; i < 140; i++) { g_now += kPageTickMs; ui.tick(g_now); }   // settle and fill the traces
    settle(ui);
    lcd_census_enable(true);
    lcd_census_label(steady_label);
    tick(ui, 50);
    lcd_census_label(live_label);
    for (int i = 0; i < 100; ++i) { jitter(i, 20030, 1520); tick(ui); }
    lcd_census_enable(false);
    panel_hash(live_label);
    exactness_check(ui, live_label);
}

void list_scroll(uint8_t page, const char *label, int moves) {
    if (!wanted(label)) return;
    meter_fixture();
    static Ui ui;
    ui.init(g_now); ui.set_rotation(0, g_now); ui.tick(g_now);
    ui.goto_page(page, g_now); settle(ui); tick(ui, 4);
    lcd_census_enable(true);
    lcd_census_label(label);
    for (int i = 0; i < moves; ++i) { press(ui, Button::Plus); tick(ui); }
    for (int i = 0; i < moves; ++i) { press(ui, Button::Minus); tick(ui); }
    lcd_census_enable(false);
    panel_hash(label);
    exactness_check(ui, label);
}

void page_switches() {
    if (!wanted("switch")) return;
    meter_fixture();
    static Ui ui;
    ui.init(g_now); ui.set_rotation(0, g_now); ui.tick(g_now);
    settle(ui); tick(ui, 4);
    lcd_census_enable(true);
    lcd_census_label("switch");
    for (unsigned n = 1; n <= kWalkN; ++n) {
        ui.goto_page(kWalkDests[n % kWalkN].index, g_now);
        settle(ui);
        lcd_census_frame();
        tick(ui, 3);   // what the incoming page paints while it settles
    }
    lcd_census_enable(false);
    panel_hash("switch");
    exactness_check(ui, "switch");
}

void rotations(uint8_t page, const char *label) {
    if (!wanted(label)) return;
    meter_fixture();
    static Ui ui;
    ui.init(g_now); ui.set_rotation(0, g_now); ui.tick(g_now);
    ui.goto_page(page, g_now); settle(ui); tick(ui, 4);
    lcd_census_enable(true);
    lcd_census_label(label);
    for (uint8_t r : {1, 2, 3, 0}) {
        ui.set_rotation(r, g_now);
        settle(ui);
        lcd_census_frame();
        tick(ui, 3);
    }
    lcd_census_enable(false);
    panel_hash(label);
    exactness_check(ui, label);
}

// ---- a Deep charger-test run (the stub source moves VBUS to every request) ----
void ct_settle(Ui &ui) { for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(g_now); }
void ct_press(Ui &ui, Button b) { ui.on_button(b, ButtonEvent::Short, g_now); ct_settle(ui); }
void ct_move(Ui &ui, unsigned n) { for (unsigned i = 0; i < n; ++i) ct_press(ui, Button::Plus); }
void ct_top(Ui &ui) { for (unsigned i = 0; i < ct::kMaxSteps; ++i) ct_press(ui, Button::Minus); }

const char *step_label(const Ui &ui) {
    const auto &r = ui.charger_test_results();
    switch (r.interlude()) {
    case ct::Interlude::Probe: return "ct.probe";
    case ct::Interlude::Ceiling: return "ct.ceiling";
    case ct::Interlude::Spec: return "ct.spec";
    default: break;
    }
    if (r.index() >= r.steps().size()) return "ct.other";
    const ct::Step &s = r.steps()[r.index()];
    if (ct::is_sweep(s)) return "ct.sweep";
    if (ct::is_step_walk(s)) return "ct.walk";
    if (s.group != ct::Group::Pd) return "ct.legacy";
    if (ct::kPpsAlgorithms & ct::bit(s.algorithm)) return "ct.pps";
    if (s.algorithm == ct::Algorithm::SprAvs || s.algorithm == ct::Algorithm::EprAvs) return "ct.avs";
    return "ct.fixed";
}

void ct_deep(uint8_t rot, const char *prefix) {
    if (!wanted(prefix)) return;
    meter_fixture();
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
    g_stub.vbus_ceiling_mv = 36000;
    // 5 / 9 / 15 / 20 V fixed, PPS 3.3-11 V and 3.3-21 V 5 A, SPR AVS 9-20 V (the shape of a 100 W GaN brick).
    const uint32_t raw[7] = {0x0A81912Cu, (180u << 10) | 300u, (300u << 10) | 300u, (400u << 10) | 500u,
                             0xC0000000u | (110u << 17) | (33u << 8) | 100u, 0xC0000000u | (210u << 17) | (33u << 8) | 100u, 0xE004B145u};
    for (int i = 0; i < 7; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(raw[i]);
    static Ui ui;
    ui.init(g_now); ui.set_rotation(rot, g_now); ui.tick(g_now);
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), g_now); ct_settle(ui);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    ct_top(ui); ct_move(ui, 2); ct_press(ui, Button::Ok);   // the "PD only" preset (fixed, PPS, AVS; walks, sweeps, spec): Cable step
    ct_press(ui, Button::Ok);                              // keep the cable: Review
    CHECK_EQ(ui.charger_test_stage(), 4);
    ct_press(ui, Button::Ok);                              // START arms
    g_now += 100;
    lcd_census_enable(true);
    lcd_census_label("ct.start");
    ct_press(ui, Button::Ok);                              // START confirms
    lcd_census_frame();
    const bool fast = std::getenv("K2_CENSUS_FAST") != nullptr;
    const uint32_t end = g_now + (fast ? 60000u : 1800000u);
    int32_t level = g_stub.pm.vbus_mv, written = level;
    unsigned ticks = 0;
    for (int i = 0; g_now < end && ui.charger_test_busy(); ++i) {
        g_now += 20;   // the main loop's pace; the page decides itself when to paint
        fusb302::service();
        if (g_stub.pm.vbus_mv != written) level = g_stub.pm.vbus_mv;   // the stub moved VBUS: a new level
        const int j = jitter_mv();
        g_stub.pm.vbus_mv = level > 4000 && j ? level + (i * 37) % (2 * j + 1) - j : level;   // no load on the port: VBUS wanders, no current
        g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
        written = g_stub.pm.vbus_mv;
        lcd_census_label(step_label(ui));
        ui.tick(g_now);
        lcd_census_frame();
        ++ticks;
        if (ticks % 500 == 0) {   // every 10 s: the hash, and the incremental frame against a forced repaint
            static char name[24];
            std::snprintf(name, sizeof name, "ct.t%u", ticks / 50);
            panel_hash(name);
            exactness_check(ui, name);
        }
        if (std::getenv("K2_CENSUS_DEBUG") && ticks % 250 == 0) {
            const auto &r = ui.charger_test_results();
            const ct::Step *s = r.index() < r.steps().size() ? &r.steps()[r.index()] : nullptr;
            std::printf("t=%u idx=%zu/%zu state=%d inter=%d alg=%d mv=%d verdict=%d vbus=%d req=%d\n", unsigned(g_now), size_t(r.index()),
                        r.steps().size(), int(r.state()), int(r.interlude()), s ? int(s->algorithm) : -1, s ? s->mv : 0,
                        s ? int(s->verdict) : -1, int(g_stub.pm.vbus_mv), g_stub.requests);
        }
    }
    std::printf("ct_deep rot %u: %u ticks, %u s, stage %d, busy %d, %zu steps\n", rot, ticks, unsigned((g_now) / 1000),
                ui.charger_test_stage(), ui.charger_test_busy(), ui.charger_test_results().steps().size());
    lcd_census_label("ct.results");
    tick(ui, 10);
    lcd_census_enable(false);
    panel_hash("ct.results");
    exactness_check(ui, "ct.results");
}

}  // namespace

int main() {
    live_page(0, 0, "home.steady", "home.live");
    live_page(1, 0, "detail.steady", "detail.live");
    live_page(static_cast<uint8_t>(Page::Graphs), 0, "graphs.steady", "graphs.live");
    live_page(0, 1, "home90.steady", "home90.live");
    list_scroll(static_cast<uint8_t>(Page::Settings), "list.settings", 20);
    list_scroll(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), "list.tools", 12);
    page_switches();
    rotations(0, "rotate.home");
    rotations(static_cast<uint8_t>(Page::Settings), "rotate.settings");
    ct_deep(0, "ct");
    lcd_census_dump(stdout);
    return test_report("test_ui_paint_census");
}
