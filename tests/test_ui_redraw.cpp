// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Extra redraws, per page: every page is replayed on a timeline (a meter that wanders at its own rate, cursor moves, run phases,
// a survey, a live proof) in all four rotations, and what went on the panel's wire is metered per frame (tests/fake_lcd.h
// WireUse). Each scene ends with a pixel-exact check against a whole render and holds a budget in bytes per second.
//   K2_REDRAW_ONLY=<prefix>  the scenes whose name starts with it, no budget check for the rest
//   K2_REDRAW_TABLE=1        one line per scene and rotation (REDRAW ...), and the settled panel's hash (PANEL ...)
//   K2_DUMP=<dir>            the settled panel of every scene (tools/panel2png.py)
// A wasted pixel is one that held that colour already or was written a second time in the same frame; a flash pixel showed,
// inside a frame, a colour it had neither before nor after (a wipe, an erase-then-draw).
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "fake_lcd.h"
#include "tier.hpp"
#include "test_util.h"
#include "ui_nav.h"
#include "ui_stubs.h"
#include "k2/chargertest/charger_test.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/guard/guard_hw.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/ui/capture.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_tools.hpp"

using namespace k2;
namespace ct = charger_test;
namespace gd = k2::guard;

namespace {

constexpr uint32_t kStepMs = 20;   // the main loop's pace; the pages decide themselves when to paint
uint32_t g_now = 1000;
uint8_t g_rot = 0;

struct Sim {
    std::unique_ptr<Ui> ui;
    Sim() {
        ui = std::make_unique<Ui>();
        ui->init(g_now);
        ui->set_rotation(g_rot, g_now);
        ui->tick(g_now);
    }
    void step() {
        g_now += kStepMs;
        fusb302::service();
        ui->tick(g_now);
        ui->store_poll(g_now, true);
    }
    void settle() { for (int i = 0; i < 64 && ui->painting(); ++i) ui->tick(g_now); }
    void idle(uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += kStepMs) step();
        settle();
    }
    void press(Button b, ButtonEvent e = ButtonEvent::Short) {
        g_now += 10;
        ui->on_button(b, e, g_now);
        settle();
    }
    void key(Button b, int n = 1) {
        for (int i = 0; i < n; ++i) { press(b); idle(60); }
    }
    void page(uint8_t index) {
        ui->goto_page(index, g_now);
        idle(200);
    }
    void page(Page p) { page(static_cast<uint8_t>(p)); }
    void menu(Menu m) {
        ui->goto_page(static_cast<uint8_t>(Page::Lines), g_now);
        ui->push_menu(m, g_now + 10);
        idle(300);
    }
};

// ---- the meter and the lines ----------------------------------------------------------------------------------------
// What a loaded charger shows: VBUS a few tens of mV around its level, the current a few tens of mA, every reading anew.
void meter(int i, int32_t mv, int32_t ma) {
    g_stub.pm.vbus_mv = mv + (i * 37) % 41 - 20;
    g_stub.pm.current_ma = ma ? ma + (i * 53) % 97 - 48 : 0;
    g_stub.pm.power_mw = g_stub.pm.vbus_mv / 10 * g_stub.pm.current_ma / 100;
}
void lines(int i) {
    adc::Reading r = g_stub.adc.value_or(adc::Reading{});
    r.cc1_mv = 1680 + (i * 7) % 9 - 4;
    r.cc2_mv = 0;
    r.dp_mv = 2700 + (i * 11) % 13 - 6;
    r.dm_mv = 2000 + (i * 13) % 11 - 5;
    g_stub.adc = r;
}

void base_fixture() {
    g_stub = {};
    pd::set_fake(0);
    stub_twin_reset();
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 20030; g_stub.pm.current_ma = 1520; g_stub.pm.power_mw = 30456;
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 7; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1;
    g_stub.caps.raw_header = 0x1181;
    g_stub.pd_seen_attach = true; g_stub.ol_facts.far_pd_message = true;
    const pd::Pdo mix[7] = {
        {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000},   {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000},
        {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000}, {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000},
        {pd::PdoType::Pps, 3300, 11000, 5000, 0, 55000},    {pd::PdoType::Pps, 3300, 21000, 5000, 0, 100000},
        {pd::PdoType::Avs, 15000, 28000, 5000, 0, 140000}};
    for (int i = 0; i < 7; i++) g_stub.caps.pdos[i] = mix[i];
}

// ---- metering -------------------------------------------------------------------------------------------------------
struct Total {
    WireUse use;
    unsigned long long max_frame = 0;
    uint32_t ms = 0;
};
void add(Total &t, const WireUse &u) {
    t.use.sent += u.sent; t.use.same += u.same; t.use.twice += u.twice; t.use.waste += u.waste; t.use.flash += u.flash;
    t.use.windows += u.windows;
    t.max_frame = std::max(t.max_frame, u.sent);
}
Total g_total;

// `ms` of the timeline: drive(i, t) changes the world (and may press), then one pass of the main loop. A frame is one
// step, or the steps of one paint pass.
template <class Drive> void measure(Sim &s, uint32_t ms, Drive drive) {
    lcd_wire_meter(true);
    int held = 0;
    for (uint32_t t = 0, i = 0; t < ms; t += kStepMs, ++i) {
        drive(static_cast<int>(i), t);
        s.step();
        if (!s.ui->painting() || ++held >= 10) {
            add(g_total, lcd_wire_frame());
            held = 0;
        }
    }
    add(g_total, lcd_wire_frame());
    lcd_wire_meter(false);
    g_total.ms += ms;
}
void live(Sim &s, uint32_t ms, int32_t mv = 20030, int32_t ma = 1520) {
    measure(s, ms, [&](int i, uint32_t) { meter(i, mv, ma); lines(i); });
}
void still(Sim &s, uint32_t ms) {
    measure(s, ms, [](int, uint32_t) {});
}
// A cursor walking: one press every 500 ms, down then up, the meter live under it.
void browse(Sim &s, int down, int32_t ma = 1520) {
    measure(s, static_cast<uint32_t>(down) * 1000u, [&](int i, uint32_t t) {
        meter(i, 20030, ma);
        if (t % 500 == 0) s.press(t < static_cast<uint32_t>(down) * 500u ? Button::Plus : Button::Minus);
    });
}

// ---- the whole-render oracle ----------------------------------------------------------------------------------------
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
uint16_t g_before[LCD_WIDTH * LCD_HEIGHT];
uint32_t g_hash;

// Inputs held until the throttled readouts have caught up; then the panel against a whole render of the same instant.
void finish(Sim &s, const char *name) {
    for (int i = 0; i < 30; ++i) { g_now += 50; fusb302::service(); s.ui->tick(g_now); }
    s.settle();
    std::memcpy(g_before, g_panel, sizeof g_before);
    g_hash = 2166136261u;
    for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) g_hash = (g_hash ^ g_panel[i]) * 16777619u;
    if (const char *dir = std::getenv("K2_DUMP")) {
        char path[4096];
        std::snprintf(path, sizeof path, "%s/k2_%s_r%u.panel", dir, name, unsigned(g_rot));
        if (std::FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
    }
    if (!capture_begin(*s.ui)) return;   // a run that refuses screenshots (PD timing)
    lcd::set_sink(&oracle::kSink);
    s.ui->render_for_capture(g_now);
    lcd::set_sink(nullptr);
    capture_end(*s.ui, g_now);
    unsigned diff = 0;
    for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) diff += g_before[i] != oracle::g_img[i];
    if (diff) {
        int x0 = 240, y0 = 240, x1 = -1, y1 = -1;
        for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i)
            if (g_before[i] != oracle::g_img[i]) {
                x0 = std::min(x0, i % 240); x1 = std::max(x1, i % 240);
                y0 = std::min(y0, i / 240); y1 = std::max(y1, i / 240);
            }
        std::printf("EXACT %s rot %u: %u px differ from a whole render, x %d..%d y %d..%d\n", name, unsigned(g_rot), diff, x0, x1, y0, y1);
        if (const char *dir = std::getenv("K2_DUMP")) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_%s_r%u_full.panel", dir, name, unsigned(g_rot));
            if (std::FILE *f = std::fopen(path, "wb")) { std::fwrite(oracle::g_img, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        }
    }
    CHECK_EQ(diff, 0u);
}

// ---- the scenes -----------------------------------------------------------------------------------------------------
void home_live(Sim &s) { s.page(Page::Home); s.idle(3000); live(s, 10000); }
void home_still(Sim &s) { s.page(Page::Home); s.idle(8000); still(s, 4000); }
void home_nocharger(Sim &s) {
    g_stub.caps = {}; g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
    s.page(Page::Home); s.idle(8000); still(s, 4000);
}
void numbers_live(Sim &s) { s.page(Page::Detail); s.idle(2000); live(s, 10000); }
void lines_live(Sim &s) { s.page(Page::Lines); s.idle(2000); live(s, 10000); }
void graphs_live(Sim &s) { s.page(Page::Graphs); s.idle(5000); live(s, 10000); }
void ripple_live(Sim &s) { s.page(Page::Ripple); s.idle(2000); live(s, 6000); }
void link_source(Sim &s) { s.page(kConnTabAlias); s.idle(2000); live(s, 10000); }
void link_cable(Sim &s) { s.page(static_cast<uint8_t>(kConnTabAlias + 1)); s.idle(2000); live(s, 10000); }
void link_sink(Sim &s) { s.page(static_cast<uint8_t>(kConnTabAlias + 2)); s.idle(2000); live(s, 10000); }
void link_overview(Sim &s) {
    s.page(Page::Home);
    s.press(Button::Back);                       // the ring view
    s.key(Button::Plus);                         // the overlay on Link, the ring's second page; the pause opens it
    s.idle(ring::kPauseMs);
    s.idle(2000);
    live(s, 10000);
}
void link_browse(Sim &s) { s.page(kConnTabAlias); s.idle(1000); browse(s, 6); }
void tools_list(Sim &s) { s.page(static_cast<uint8_t>(kMenuPageBase + static_cast<uint8_t>(Menu::Tools))); s.idle(1000); live(s, 5000); browse(s, 12); }
void settings_live(Sim &s) { s.page(Page::Settings); s.idle(2000); live(s, 5000); }
void settings_browse(Sim &s) { s.page(Page::Settings); s.idle(1000); browse(s, 24); }
void settings_edit(Sim &s) {
    s.page(Page::Settings);
    s.ui->context().keep.settings_sel = 0;
    s.page(Page::Home);
    s.page(Page::Settings);
    for (int i = 0; i < 40 && s.ui->context().keep.settings_sel < SettingsPage::kDisplayRow; ++i) s.key(Button::Plus);
    s.press(Button::Ok);
    s.idle(200);
    measure(s, 3000, [&](int i, uint32_t t) {
        meter(i, 20030, 1520);
        if (t % 500 == 0) s.press(t < 1500 ? Button::Minus : Button::Plus);
    });
}
void diagnosis_live(Sim &s) { s.menu(Menu::Diagnosis); s.idle(1000); live(s, 5000); }
void battery_live(Sim &s) {
    stub_battery_reset();
    s.menu(Menu::Battery);
    s.press(Button::Ok); s.idle(300); s.press(Button::Ok);
    s.idle(2000);
    live(s, 10000);
}
void usblink_live(Sim &s) { s.menu(Menu::UsbLink); s.idle(1000); live(s, 5000); }   // the K2 page's USB rows
void ctsettings_browse(Sim &s) { s.menu(Menu::CtSettings); browse(s, 4); }
void spoof_live(Sim &s) { s.menu(Menu::Spoof); s.idle(1000); live(s, 4000); browse(s, 4); }
void emarker_lib(Sim &s) { s.menu(Menu::Emarker); s.idle(1000); live(s, 4000); }
void compat_live(Sim &s) { s.menu(Menu::Compat); s.idle(1000); live(s, 5000); }
void memory_live(Sim &s) {
    memstat::Snapshot m;
    m.ram_total = 98304; m.ram_static = 90000; m.psp_size = 10944; m.msp_size = 1344; m.psp_now = 9000; m.psp_low = 7400;
    m.msp_low = 1000; m.fs_blocks = 146; m.fs_block_bytes = 2048; m.fs_used = 60; m.fs_valid = true; m.image_bytes = 650035;
    m.flash_bytes = 718848; m.ok = true;
    stub_memstat_set(m);
    s.menu(Menu::Memory);
    s.idle(1000);
    live(s, 5000);
    stub_memstat_set(memstat::Snapshot{});
}

void cards_fixture() {
    namespace rc = report_card;
    stub_cards_reset();
    rc::Card a;
    a.id = {0x1A2B3C4D, 0x0B05, 0x1234};
    a.num_pdos = 5; a.spec_rev = 2; a.boots = 4; a.runs = 3; a.fw = 0x0FF2C610;
    a.group[0] = {rc::GV::Pass, 20000, 0, 0};
    a.group[1] = {rc::GV::Pass, 12000, 0, 0};
    a.group[2] = {rc::GV::Fail, 0, 0, uint8_t(ct::Reason::Timeout)};
    a.n_ranges = 1;
    a.range[0] = {uint8_t(ct::Algorithm::Pps), 0, 33, 210, 200, 130};
    rc::set_name(a, "Anker 735");
    rc::hw::put(a);
    a.id = {0x55667788, 0, 0};
    rc::set_name(a, "Bench brick");
    rc::hw::put(a);
}
void cards_view(Sim &s) {
    cards_fixture();
    s.menu(Menu::Cards);
    s.idle(500);
    browse(s, 2);
    s.press(Button::Ok);
    s.idle(500);
    live(s, 4000);
    browse(s, 4);
    stub_cards_reset();
}
void share_view(Sim &s) {
    cards_fixture();
    s.menu(Menu::Cards);
    s.press(Button::Ok);
    s.press(Button::Ok, ButtonEvent::Long);
    s.idle(2000);
    live(s, 5000);
    stub_cards_reset();
}

// Tools > Trigger: the offers, the value editor, a held PPS contract, a held QC3 session, the fast-charge scan.
void trigger_list(Sim &s) { s.menu(Menu::Trigger); g_stub.pm.current_ma = 0; live(s, 4000, 5020, 0); browse(s, 6, 0); }
void trigger_live_pd(Sim &s) {
    g_stub.pm.vbus_mv = 5020; g_stub.pm.current_ma = 0; g_stub.contract = {};
    s.menu(Menu::Trigger);
    s.key(Button::Ok, 1);   // value
    s.key(Button::Ok, 1);   // confirm
    s.key(Button::Ok, 1);   // armed
    s.press(Button::Ok);
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.held = true; g_stub.sink.pos = 6;
    g_stub.sink.mv = 9000; g_stub.sink.ma = 3000;
    s.idle(1500);
    live(s, 10000, 9020, 2310);
}
void trigger_live_fc(Sim &s) {
    g_stub.pm.vbus_mv = 5020; g_stub.pm.current_ma = 0; g_stub.contract = {};
    s.menu(Menu::Trigger);
    for (int i = 0; i < 24; ++i) s.press(Button::Plus);
    s.key(Button::Ok, 4);
    g_stub.fc_state = static_cast<int>(fc::State::Active); g_stub.fc_proto = static_cast<int>(fc::Proto::Qc3);
    g_stub.fc_target_mv = 9000;
    s.idle(1500);
    live(s, 10000, 9020, 1240);
}
void trigger_scan(Sim &s) {
    s.menu(Menu::Trigger);
    g_stub.fc_scanning = true; g_stub.fc_scan_step = 0;
    measure(s, 10000, [&](int i, uint32_t t) {
        meter(i, 5020, 0);
        if (t && t % 1500 == 0) {
            g_stub.fc_scan_res.push_back({fc::kScanOrder[g_stub.fc_scan_res.size() % fc::kScanSteps], fc::Outcome::Rejected, 0});
            g_stub.fc_scan_step++;
        }
    });
}

// Bench supply / Fuse / Charge limit: the service polled beside the page, as the main loop does.
gd::Facts g_f;
void guard_fixture() {
    stub_guard_reset();
    static pd::SourceCaps caps;
    caps = {};
    caps.valid = true;
    caps.num_pdos = 2;
    caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0x0801912C, 15000};
    caps.pdos[1] = {pd::PdoType::Pps, 5000, 21000, 3000, 0xC9A4323C, 63000};
    g_stub.pm.vbus_mv = 5000;
    g_f = {};
    g_f.now = 1000;
    g_f.meter = g_f.host = g_f.ready = true;
    g_f.own = gd::Own::Pd;
    g_f.mv = 5000; g_f.pos = 1; g_f.c_mv = g_f.r_mv = 5000; g_f.c_ma = 3000; g_f.cap_mv = 36000;
    g_f.caps = &caps;
    static pd::SourceCaps info;
    g_f.info = &info;
    gd::hw::service().poll(g_f);
}
void guard_live(Sim &s, Menu m, bool on) {
    guard_fixture();
    s.menu(m);
    if (on) s.key(Button::Ok, 2);
    measure(s, 10000, [&](int i, uint32_t) {
        meter(i, 5000, 1520);
        g_f.now += kStepMs;
        g_f.ma = g_stub.pm.current_ma;
        const gd::Act a = gd::hw::service().poll(g_f);
        if (a.k == gd::Act::K::Request) { g_f.pos = a.pos; g_f.c_mv = g_f.r_mv = a.mv; g_f.mv = a.mv; g_f.c_ma = a.ma; }
    });
    stub_guard_reset();
}
void supply_live(Sim &s) { guard_live(s, Menu::Supply, true); }
void fuse_live(Sim &s) { guard_live(s, Menu::Fuse, true); }
void limit_live(Sim &s) { guard_live(s, Menu::ChargeLimit, true); }

void loopprobe_run(Sim &s) {
    s.menu(Menu::LoopProbe);
    s.press(Button::Ok); s.idle(200); s.press(Button::Ok);
    live(s, 6000, 5050, 0);
}
void stress_fixture() {
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.result = pd::SinkResult::Ok;
    g_stub.sink.pos = 1; g_stub.sink.mv = 5000; g_stub.sink.ps_rdy_inferred = true;
    g_stub.vbus_ceiling_mv = 36000;
}
void pdstress_run(Sim &s) {
    stress_fixture();
    s.menu(Menu::PdStress);
    s.ui->context().keep.pdstress.sel = PdStressPage::kDoneRow;
    s.key(Button::Ok, 2);
    s.press(Button::Ok);
    measure(s, 20000, [](int, uint32_t) {});
    s.press(Button::Back);
    s.idle(20000);
    live(s, 4000, 5000, 0);
}
void pdspec_fixture() {
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
    g_stub.vbus_ceiling_mv = 20000;
    g_stub.caps.num_pdos = 4;
    g_stub.caps.pdos[0] = pd::decode_pdo((100u << 10) | 300);
    g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300);
    g_stub.caps.pdos[2] = pd::decode_pdo((300u << 10) | 300);
    g_stub.caps.pdos[3] = pd::decode_pdo((400u << 10) | 300);
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.result = pd::SinkResult::Ok;
    g_stub.sink.pos = 1; g_stub.sink.mv = 5000; g_stub.sink.ps_rdy_inferred = true;
    g_stub.tc_arm_result = transcap::ArmResult::Busy;
    g_stub.model_ra = g_stub.ra_detach = true;
    g_stub.needs_gap = true; g_stub.clock = &g_now;
}
void pdspec_run(Sim &s) {
    pdspec_fixture();
    s.idle(k2::pd::kInlineQuietMs + 2000);   // the meter was loaded at init: the inline latch lets go
    s.menu(Menu::PdSpec);
    s.press(Button::Ok);
    s.press(Button::Ok);
    measure(s, 20000, [](int, uint32_t) {});
}
void pdspec_results(Sim &s) {
    pdspec_fixture();
    s.idle(k2::pd::kInlineQuietMs + 2000);   // the meter was loaded at init: the inline latch lets go
    s.menu(Menu::PdSpec);
    s.press(Button::Ok);
    s.press(Button::Ok);
    CHECK_EQ(s.ui->pd_spec().active(), true);
    s.idle(4000);
    s.press(Button::Back);
    for (int i = 0; i < 200 && s.ui->pd_spec().active(); ++i) s.idle(200);
    s.idle(3000);
    CHECK_EQ(int(s.ui->pd_spec_page()->stage()), int(PdSpecPage::Stage::Results));
    live(s, 3000, 5000, 0);
    browse(s, 6, 0);
}

// The charger test: Review as it opens, the Tests list, Review armed, a Deep legacy-only run (phase by phase) and its results.
void ct_to_review(Sim &s) {
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
    g_stub.vbus_ceiling_mv = 36000;
    const uint32_t raw[7] = {0x0A81912Cu, (180u << 10) | 300u, (300u << 10) | 300u, (400u << 10) | 500u,
                             0xC0000000u | (110u << 17) | (33u << 8) | 100u, 0xC0000000u | (210u << 17) | (33u << 8) | 100u, 0xE004B145u};
    for (int i = 0; i < 7; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(raw[i]);
    s.idle(k2::pd::kInlineQuietMs + 2000);   // the meter was loaded at init: the inline latch lets go
    s.page(Page::ChargerTest);
    CHECK_EQ(s.ui->charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    const auto top = [&] { for (int i = 0; i < 8; ++i) s.press(Button::Minus); };
    top(); s.press(Button::Ok);                      // Review's Tests row
    top(); s.press(Button::Plus); s.press(Button::Plus); s.press(Button::Ok);   // Legacy only: back on START
    CHECK_EQ(s.ui->charger_test_stage(), 4);
    s.idle(500);
}
void ct_open(Sim &s) { s.page(Page::ChargerTest); s.idle(1000); live(s, 3000, 5000, 0); browse(s, 6, 0); }   // the VBUS status pill comes up in the browse
void ct_setup(Sim &s) {
    s.page(Page::ChargerTest);
    for (int i = 0; i < 6; ++i) s.press(Button::Minus);
    s.press(Button::Ok);
    CHECK_EQ(s.ui->charger_test_stage(), 0);
    s.idle(1000); live(s, 3000, 5000, 0); browse(s, 6, 0);
}
bool cell_armed() { return std::count(std::begin(g_panel), std::end(g_panel), kCaution) > 8000; }   // the amber ActionCell is up
void ct_review(Sim &s) {
    ct_to_review(s);
    live(s, 3000, 5000, 0);
    s.press(Button::Ok);   // armed: the confirm window drains
    CHECK_COND(cell_armed());
    still(s, 3000);
    s.press(Button::Back);
    s.idle(500);
}
// The run with a source that follows every Request: VBUS wanders around the level the stub set.
void ct_drive(Sim &s, uint32_t ms) {
    int32_t level = g_stub.pm.vbus_mv, written = level;
    measure(s, ms, [&](int i, uint32_t) {
        if (g_stub.pm.vbus_mv != written) level = g_stub.pm.vbus_mv;
        g_stub.pm.vbus_mv = level > 4000 ? level + (i * 37) % 41 - 20 : level;
        g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
        written = g_stub.pm.vbus_mv;
    });
}
void ct_running(Sim &s) {
    ct_to_review(s);
    s.press(Button::Ok);
    s.press(Button::Ok);
    CHECK_EQ(s.ui->charger_test_busy(), true);
    ct_drive(s, 60000);
}
void ct_results(Sim &s) {
    ct_to_review(s);
    s.press(Button::Ok);
    s.press(Button::Ok);
    s.idle(6000);
    s.press(Button::Back);
    for (int i = 0; i < 400 && s.ui->charger_test_busy(); ++i) s.idle(200);
    s.idle(3000);
    live(s, 3000, 5000, 0);
    browse(s, 6, 0);
}
// Waiting for a charger: VBUS dark, no list.
void ct_waiting(Sim &s) {
    ct_to_review(s);
    g_stub.caps.valid = false; g_stub.pm.vbus_mv = 0;
    s.press(Button::Ok);
    s.press(Button::Ok);
    still(s, 8000);
}

// Tools > Device twins, and Prove live in each phase.
void charger_c1() {
    g_stub.caps = {};
    g_stub.caps.valid = true;
    g_stub.caps.spec_rev = 2;
    for (uint32_t w : {0x0A01912Cu, 0x0002D12Cu, 0x0003C12Cu, 0x0004B12Cu, 0x0006412Cu, 0xC8DC323Cu, 0xC990323Cu})
        g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);
}
void twins_fixture() {
    charger_c1();
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
    stub_twin_add("Pixel 9", {0x3601912C, 0x0002D12C, 0xC0DC323C});
    stub_twin_add("Laptop", {0x3601912C});
    stub_twin_add("OP15", {0x2601912C, 0x0002D12C, 0x0003C12C, 0xC0DC3264});
}
void open_twin(Sim &s) {
    twins_fixture();
    s.menu(Menu::Twin);
    s.press(Button::Ok);
    s.idle(500);
}
void twin_list(Sim &s) { twins_fixture(); s.menu(Menu::Twin); live(s, 3000, 5000, 0); browse(s, 5, 0); }
void twin_detail(Sim &s) { open_twin(s); live(s, 5000, 5000, 0); browse(s, 4, 0); }
void twin_details_scroll(Sim &s) {
    open_twin(s);
    s.press(Button::Minus);
    s.press(Button::Ok);
    s.idle(500);
    browse(s, 4, 0);
}
void twin_drawing(Sim &s) {   // a request-only twin shows the live draw
    charger_c1();
    twin::Twin t;
    const char nm[] = "Phone";
    for (std::size_t i = 0; nm[i] != 0; i++) t.name[i] = nm[i];
    t.rdo = 4u << 28 | (3000u / 10) << 10 | 3000u / 10;
    t.rdo_pdo = 0x0004B12Cu;
    g_stub.twins.emplace_back(uint8_t(1), t);
    g_stub.twin_gen++;
    s.menu(Menu::Twin);
    s.press(Button::Ok);
    s.idle(500);
    live(s, 10000, 9000, 1500);
}
void prove_armed(Sim &s) { open_twin(s); s.press(Button::Ok); still(s, 3000); }
void proof_closes(Sim &s) { open_twin(s); s.press(Button::Ok); s.settle(); CHECK_COND(cell_armed()); still(s, 6000); }   // the window runs out
// Confirm, then the whole proof: dark, attach, request, hold, release, verdict. VBUS follows the runner's requests.
void prove_run(Sim &s) {
    open_twin(s);
    s.press(Button::Ok);
    s.press(Button::Ok);
    int32_t level = g_stub.pm.vbus_mv, written = level;
    measure(s, 8000, [&](int i, uint32_t) {
        if (g_stub.pm.vbus_mv != written) level = g_stub.pm.vbus_mv;
        g_stub.pm.vbus_mv = level > 4000 ? level + (i * 37) % 41 - 20 : level;
        written = g_stub.pm.vbus_mv;
    });
}
void make_waiting(Sim &s) {
    g_stub.twin_offer = g_stub.caps;
    g_stub.caps = {};
    g_stub.caps_this_attach = false;
    g_stub.cc = 0;
    g_stub.pm.vbus_mv = 0;
    adc::Reading r;
    r.cc1_mv = 3300;
    g_stub.adc = r;
    s.idle(1500);
}
void prove_wake(Sim &s) {
    twins_fixture();
    g_stub.twin_wake_ms = 3000;
    s.menu(Menu::Twin);
    make_waiting(s);
    s.press(Button::Ok);
    s.idle(300);
    s.press(Button::Ok);
    s.press(Button::Ok);
    measure(s, 9000, [](int, uint32_t) {});
}
void prove_list(Sim &s) {   // the list while the proof is running: back from the detail is Stop, so watch it from the footer of the detail's end
    open_twin(s);
    s.press(Button::Ok);
    s.press(Button::Ok);
    s.idle(8000);
    s.press(Button::Back);
    s.idle(500);
    live(s, 3000, 5000, 0);
}

struct Scene {
    const char *name;
    void (*run)(Sim &);
    uint32_t sent_bps, waste_bps, flash_bps;   // budgets: bytes per second of the timeline, the worst of the four rotations
    bool alone = false;   // no load from the start: a link latched inline (the base fixture's 1.5 A) makes Prove live refuse
    unsigned proofs = 0;  // live proofs the scene starts
};
const Scene kScenes[] = {
    {"home.live", home_live, 24500, 10500, 100},
    {"home.still", home_still, 8000, 3500, 0},
    {"home.nocharger", home_nocharger, 2500, 2000, 0},
    {"numbers.live", numbers_live, 23000, 7000, 0},
    {"lines.live", lines_live, 5500, 1500, 0},
    {"graphs.live", graphs_live, 7500, 3000, 0},
    {"ripple.live", ripple_live, 6000, 1500, 0},
    // Opened from Home, the ring's neighbour since 2026-12-31: 10.7 to 12.3 kB/s by the phase of the readings. From Graph, as before,
    // the contract box repaints a few digits less (10.3 to 10.8 kB/s).
    {"link.overview", link_overview, 12500, 8000, 0},
    {"link.source", link_source, 3500, 1000, 0},
    {"link.cable", link_cable, 3500, 1000, 0},
    {"link.sink", link_sink, 3500, 1000, 0},
    {"link.browse", link_browse, 94500, 69000, 4000},   // one page: every press of the walk moves the action or the facts
    {"tools.list", tools_list, 60000, 27000, 100},
    {"settings.live", settings_live, 5000, 2500, 0},
    {"settings.browse", settings_browse, 71500, 36500, 100},
    {"settings.edit", settings_edit, 9000, 6000, 300},
    {"log.live", diagnosis_live, 5500, 1000, 0},
    {"battery.live", battery_live, 5500, 2000, 0},
    {"usblink.live", usblink_live, 4000, 1500, 0},
    {"ctsettings.browse", ctsettings_browse, 56000, 15000, 500},
    {"spoof", spoof_live, 29000, 4000, 300},   // 5 rows with no saved cable: all 8 presses of the walk move (4 rows: 6 did)
    {"emarker.lib", emarker_lib, 4000, 1500, 0},
    {"compat", compat_live, 4000, 1500, 0},
    {"memory", memory_live, 4000, 1500, 0},
    {"cards", cards_view, 38000, 22500, 2750},   // the last stop holds Compat and the Delete cell
    {"share", share_view, 0, 0, 0},
    {"trigger.list", trigger_list, 37500, 10000, 800},
    {"trigger.pd", trigger_live_pd, 4500, 1500, 0},
    {"trigger.fc", trigger_live_fc, 18000, 7000, 0},
    {"trigger.scan", trigger_scan, 22500, 17000, 1600},
    {"supply.live", supply_live, 15500, 6000, 0},
    {"fuse.live", fuse_live, 15000, 5500, 0},
    {"limit.live", limit_live, 15000, 5500, 0},
    {"loopprobe", loopprobe_run, 15500, 10500, 0},
    {"pdstress", pdstress_run, 1500, 1000, 0},
    {"pdspec.run", pdspec_run, 14500, 10500, 500},
    {"pdspec.results", pdspec_results, 18500, 10500, 100},
    {"ct.open", ct_open, 18000, 6000, 350},
    {"ct.setup", ct_setup, 34500, 8500, 100},
    {"ct.review", ct_review, 4000, 1500, 300},
    {"ct.waiting", ct_waiting, 6000, 2500, 700},
    {"ct.running", ct_running, 13000, 7000, 600},
    {"ct.results", ct_results, 1500, 1000, 0},
    {"twin.list", twin_list, 25500, 6500, 100},
    {"twin.detail", twin_detail, 45500, 24500, 100},
    {"twin.details", twin_details_scroll, 44500, 27000, 100},
    {"twin.drawing", twin_drawing, 7000, 3000, 0},
    // Prove live refused, with the action rows left as they were: "Load attached. Unplug it" (the fixture's load), with no charger
    // "No charger to run against", and the list after a refusal.
    {"refused.load", prove_armed, 5000, 2000, 1200},
    {"refused.load.live", prove_run, 4500, 1500, 500},
    {"refused.nocharger", prove_wake, 3000, 2000, 400},
    {"refused.list", prove_list, 3500, 1000, 0},
    {"proof.closes", proof_closes, 8500, 2000, 700, true},
    {"proof.run", prove_run, 10500, 5500, 100, true, 1},
    {"proof.wake", prove_wake, 8500, 5500, 100, true, 1},
};

}  // namespace

int main() {
    const char *only = std::getenv("K2_REDRAW_ONLY");
    const bool table = std::getenv("K2_REDRAW_TABLE") != nullptr;
    for (const Scene &sc : kScenes) {
        if (only && std::strncmp(sc.name, only, std::strlen(only)) != 0) continue;
        uint32_t worst[3] = {0, 0, 0};
        for (g_rot = 0; g_rot < rotations(); ++g_rot) {
            base_fixture();
            if (sc.alone) { g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0; g_stub.ol_facts = {}; }
            g_now += 100000;   // nothing the last scene left behind is still "recent"
            g_total = {};
            {
                lcd::fill(0);
                Sim s;
                sc.run(s);
                CHECK_EQ(g_stub.twin_starts, sc.proofs);
                finish(s, sc.name);
            }
            lcd_wire_trace_dump(sc.name);
            const double sec = g_total.ms / 1000.0;
            const WireUse &u = g_total.use;
            const uint32_t bps[3] = {static_cast<uint32_t>(2 * u.sent / sec), static_cast<uint32_t>(2 * u.waste / sec),
                                     static_cast<uint32_t>(2 * u.flash / sec)};
            for (int i = 0; i < 3; ++i) worst[i] = std::max(worst[i], bps[i]);
            if (table) {
                std::printf("REDRAW %s rot=%u ms=%u sent=%u waste=%u flash=%u same=%llu twice=%llu max_frame=%llu windows=%llu\n", sc.name,
                            unsigned(g_rot), g_total.ms, bps[0], bps[1], bps[2], u.same, u.twice, g_total.max_frame, u.windows);
                std::printf("PANEL %s rot=%u %08x\n", sc.name, unsigned(g_rot), unsigned(g_hash));
            }
        }
        const uint32_t cap[3] = {sc.sent_bps, sc.waste_bps, sc.flash_bps};
        static const char *const kWhat[3] = {"sent", "wasted", "flashed"};
        for (int i = 0; i < 3; ++i) {
            if (worst[i] > cap[i]) std::printf("BUDGET %s: %u B/s %s, budget %u\n", sc.name, unsigned(worst[i]), kWhat[i], unsigned(cap[i]));
            CHECK_COND(worst[i] <= cap[i]);
        }
    }
    return test_report("test_ui_redraw");
}
