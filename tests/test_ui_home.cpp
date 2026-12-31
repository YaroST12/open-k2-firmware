// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Home 2c and Detail pages: the pure readout texts and the states rendered through the real page code.
// K2_DUMP=dir also writes the screens as k2_home2_<page>_<state>.panel for tools/panel2png.py.
#include "tier.hpp"
#include "test_util.h"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/kit.hpp"
#include "k2/pd/pd_source.hpp"
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>

using namespace k2;
#define CHECK_TRUE(c) CHECK_EQ(int(!!(c)), 1)

static std::string contract_of(const pd::Contract &c, fastcharge::Protocol p, int32_t vbus) {
    StrBuf<13> s;
    home_contract_text(c, p, vbus, s);
    return std::string(s.view());
}

static std::string short_of(const pd::Contract &c, fastcharge::Protocol p, int32_t vbus) {
    StrBuf<13> s;
    home_contract_short(c, p, vbus, s);
    return std::string(s.view());
}

static void test_contract_text() {
    pd::Contract c;
    CHECK_STR(contract_of(c, fastcharge::Protocol::NoQuick, 5000).c_str(), "");           // nothing negotiated
    c.valid = true; c.ready = true; c.pos = 2; c.mv = 9000; c.op_ma = 3000; c.max_ma = 3000;
    CHECK_STR(contract_of(c, fastcharge::Protocol::NoQuick, 9000).c_str(), "PD 9V 3A");
    CHECK_STR(short_of(c, fastcharge::Protocol::NoQuick, 9000).c_str(), "9V 3A");          // the charger icon carries "PD"
    c.mv = 20000; c.op_ma = 5000;
    CHECK_STR(contract_of(c, fastcharge::Protocol::NoQuick, 20000).c_str(), "PD 20V 5A");
    CHECK_STR(short_of(c, fastcharge::Protocol::NoQuick, 20000).c_str(), "20V 5A");
    c.mv = 5400; c.op_ma = 2200;                                                          // PPS point
    CHECK_STR(contract_of(c, fastcharge::Protocol::NoQuick, 5400).c_str(), "PD 5.4V 2.2A");
    c.ready = false;
    CHECK_STR(contract_of(c, fastcharge::Protocol::NoQuick, 5000).c_str(), "PD 5.4V ..");  // request not accepted yet
    pd::Contract none;
    CHECK_STR(contract_of(none, fastcharge::Protocol::Qc3, 9000).c_str(), "QC3 9V");       // legacy protocol: name + VBUS
    CHECK_STR(short_of(none, fastcharge::Protocol::Qc3, 9000).c_str(), "QC3 9V");
    CHECK_STR(contract_of(none, fastcharge::Protocol::Svooc, 10000).c_str(), "VOOC 10V");
    CHECK_STR(contract_of(none, fastcharge::Protocol::Pending, 5000).c_str(), "");
    CHECK_STR(contract_of(none, fastcharge::Protocol::Qc3, 400).c_str(), "");              // no VBUS: no contract
}

static void test_cable_and_cc_text() {
    pd::Emarker em;
    StrBuf<12> s;
    home_cable_text(em, s);
    CHECK_STR(s.view().data(), "no e-marker");
    em.valid = true; em.max_current_a = 5; em.max_power_w = 100;
    StrBuf<12> t;
    home_cable_text(em, t);
    CHECK_STR(t.view().data(), "5A 100W");
    em.max_current_a = 3; em.max_power_w = 60;
    StrBuf<12> u;
    home_cable_text(em, u);
    CHECK_STR(u.view().data(), "3A 60W");
    StrBuf<28> d1;
    em.max_voltage_v = 20;
    detail_cable_text(em, d1);
    CHECK_STR(d1.view().data(), "3A 60W 20V");
    StrBuf<28> d2;
    em.max_current_a = 5; em.max_power_w = 240; em.max_voltage_v = 50; em.is_active = true; em.epr_capable = true;
    detail_cable_text(em, d2);
    CHECK_STR(d2.view().data(), "5A 240W 50V EPR active");
    StrBuf<28> d4;   // 50 V and 5 A without the EPR Capable bit: the cable is not EPR (the label follows the flag)
    em.epr_capable = false; em.is_active = false;
    detail_cable_text(em, d4);
    CHECK_STR(d4.view().data(), "5A 240W 50V");
    StrBuf<28> d3;
    detail_cable_text(pd::Emarker{}, d3);
    CHECK_STR(d3.view().data(), "no e-marker");
    StrBuf<10> c;
    home_cc_text(1, 1620, c);
    CHECK_STR(c.view().data(), "CC1 1.62V");
    StrBuf<10> e;
    home_cc_text(1, -1, e);
    CHECK_STR(e.view().data(), "CC1 -.--V");   // no ADC reading
}

static void test_offer_text() {
    pd::SourceCaps caps;
    StrBuf<28> s;
    detail_offer_text(caps, s);
    CHECK_STR(s.view().data(), "");
    caps.valid = true; caps.num_pdos = 2;
    caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    caps.pdos[1] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
    StrBuf<28> t;
    detail_offer_text(caps, t);
    CHECK_STR(t.view().data(), "100W max, 2 PDO");
}

// Idle Home: the idle note stays; the VBUS / IBUS maxima are never derived from the live reading.
static void test_idle_note() {
    CHECK_STR(home_idle_note(1), "No source");
    CHECK_STR(home_idle_note(0), "");
    CHECK_TRUE(home_idle_note(2) == nullptr);
    CHECK_TRUE(home_idle_note(3) == nullptr);
}


static Ui &fresh_ui() {
    static Ui ui;
    ui.~Ui();
    new (&ui) Ui;   // a never-used Ui: no live reading seen yet, rotation 0
    g_stub = StubState();
    g_stub.ms = 10000;
    ui.init(g_stub.ms);
    return ui;
}

static void dump(const char *page, const char *state) {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    char p[4096];
    std::snprintf(p, sizeof p, "%s/k2_home2_%s_%s.panel", dir, page, state);
    if (FILE *f = std::fopen(p, "wb")) {
        std::fwrite(g_panel, 2, 240 * 240, f);
        std::fclose(f);
    }
}

static uint32_t g_t = 100000;

static void settle(Ui &ui) {
    for (int i = 0; i < 4; i++) { g_t += 300; ui.tick(g_t); }
    while (ui.painting()) { g_t += 20; ui.tick(g_t); }
}

static void live_pd(bool reverse, int mv, int ma) {
    g_stub.caps = {};
    static uint32_t rx = 0;
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 3; g_stub.caps.spec_rev = 2;
    g_stub.caps.rx_count = ++rx;   // a new Source_Capabilities: the link leaves "waiting"
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
    g_stub.contract = {};
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 3;
    g_stub.contract.mv = 20000; g_stub.contract.op_ma = 3000; g_stub.contract.max_ma = 3000;
    g_stub.pm = {};
    g_stub.pm.vbus_mv = mv;
    g_stub.pm.current_ma = reverse ? -ma : ma;
    g_stub.pm.power_mw = mv / 1000 * (reverse ? -ma : ma);
    g_stub.pm.flow = reverse ? power::Flow::Reverse : power::Flow::Forward;
    g_stub.em.valid = true; g_stub.em.max_current_a = 5; g_stub.em.max_power_w = 100; g_stub.em.max_voltage_v = 20;
    adc::Reading r;
    r.dp_mv = 600; r.dm_mv = 580; r.cc1_mv = 1620; r.cc2_mv = 70; r.vref_raw = 1489; r.vdd_mv = 3300;
    r.mcu = {312, true, false};
    g_stub.adc = r;
    g_stub.cc = 1;
    g_stub.fc = fastcharge::Protocol::Pd;
}

static int ink(int x0, int y0, int w, int h, uint16_t color) {
    int n = 0;
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++) n += g_panel[y * 240 + x] == color;
    return n;
}

// ink() over a logical 224x240 rect, mapped through the current rotation's content viewport
// (the button strip sits on the physical button edge, which varies with rotation).
static int ink_logical(Ui &ui, int lx, int ly, int lw, int lh, uint16_t color) {
    const Rect box = compute_layout(orientation_for(ui.rotation()).edge, kSlotCenters, kSlotLens,
                                    kPanelThickness).content;
    const int x0 = box.x + lx * box.w / 224, y0 = box.y + ly * box.h / 240;
    const int x1 = box.x + (lx + lw) * box.w / 224, y1 = box.y + (ly + lh) * box.h / 240;
    return ink(x0, y0, x1 - x0, y1 - y0, color);
}

// Blank a logical rect on the panel (same mapping as ink_logical) to prove a later frame does not repaint it.
static void wipe_logical(Ui &ui, int lx, int ly, int lw, int lh) {
    const Rect box = compute_layout(orientation_for(ui.rotation()).edge, kSlotCenters, kSlotLens,
                                    kPanelThickness).content;
    const int x0 = box.x + lx * box.w / 224, y0 = box.y + ly * box.h / 240;
    const int x1 = box.x + (lx + lw) * box.w / 224, y1 = box.y + (ly + lh) * box.h / 240;
    for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) g_panel[y * 240 + x] = 0;
}


// ---- Home 2c ---------------------------------------------------------------------------------------
namespace hm = k2::home;

static Ui &home_ui(uint8_t rot = 0) {
    Ui &ui = fresh_ui();
    ui.set_rotation(rot, g_t);
    ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
    while (ui.painting()) { g_t += 20; ui.tick(g_t); }
    return ui;
}

// Run `n` frames 100 ms apart (the display filter lets digits change 4x a second).
static void run(Ui &ui, int n) {
    for (int i = 0; i < n; i++) { g_t += 100; ui.tick(g_t); }
    while (ui.painting()) { g_t += 20; ui.tick(g_t); }
}

static void unplug() {
    g_stub.pm = {};
    g_stub.contract = {}; g_stub.em = {}; g_stub.caps = {};
    g_stub.fc = fastcharge::Protocol::NoInput;
}

// Reorganized Home regions in logical coordinates (W hero by default: V left sub-hero, A right sub-hero, 3x74 boxes below).
static constexpr int kHeroH = 70;                                  // y0..69
static constexpr int kHeroDigits[4] = {43, 21, 120, 30};          // x, y, w, h of the 48 px field
static constexpr int kSubX[2] = {0, 112}, kSubW = 111;
static constexpr int kSubDigitX[2] = {35, 148}, kSubDigitY = 91;   // 24 px digits, 60 x 24
static constexpr int kSubTop = 72, kSubH = 54;
static constexpr int kBoxTop = 128, kBoxH = 66, kBoxW = 74;
static constexpr int kBoxX[3] = {0, 75, 150};

// Both pages render every state (the Detail page keeps its screens in the sheet).
static void test_render_states() {
    for (int pg = 0; pg < 2; pg++) {
        const char *name = pg == 0 ? "big" : "detail";
        Ui &ui = fresh_ui();
        ui.goto_page(static_cast<uint8_t>(pg == 0 ? Page::Home : Page::Detail), g_t);
        settle(ui);
        dump(name, "idle");
        live_pd(false, 20010, 1520);
        settle(ui);
        dump(name, "forward");
        live_pd(true, 9000, 2000);
        g_stub.contract.mv = 9000; g_stub.contract.op_ma = 2000;
        settle(ui);
        dump(name, "reverse");
        g_stub.contract = {}; g_stub.caps = {}; g_stub.fc = fastcharge::Protocol::Qc3;   // legacy QC
        live_pd(false, 9000, 1500);
        g_stub.contract = {}; g_stub.caps = {};
        settle(ui);
        dump(name, "legacy");
        live_pd(false, 20010, 1520);
        g_stub.em = {};
        settle(ui);
        dump(name, "noemarker");
        unplug();
        settle(ui);
        dump(name, "novbus");
        g_stub.pm_online = false;      // meter not found
        settle(ui);
        dump(name, "error");
    }
}

// The live Home 2c: coral W in the hero, yellow V and cyan A in the ledger, PEAK in the upper card, the contract bars, no
// title bar or footer.
static void test_live_home() {
    Ui &ui = home_ui();
    live_pd(false, 20010, 1520);
    run(ui, 40);
    dump("2c", "live_pd");
    CHECK_TRUE(ink_logical(ui, kHeroDigits[0], kHeroDigits[1], kHeroDigits[2], kHeroDigits[3], kWatt) > 50);   // W hero digits
    CHECK_TRUE(ink_logical(ui, kSubDigitX[0], kSubDigitY, 60, 24, kVolt) > 30);   // V in left sub-hero
    CHECK_TRUE(ink_logical(ui, kSubDigitX[1], kSubDigitY, 60, 24, kAmp) > 30);    // A in right sub-hero
    CHECK_TRUE(ink_logical(ui, 0, 0, 4, kHeroH, kWatt) == 4 * kHeroH);    // the hero's status edge is live
    CHECK_TRUE(ink_logical(ui, 10, 63, 205, 3, kWatt) > 0);               // W bar fill against the 100 W contract
    CHECK_TRUE(ink_logical(ui, 10, 63, 205, 3, kRule) > 0);               // ... on the rule-grey track
    CHECK_TRUE(ink_logical(ui, 118, 119, 100, 3, kAmp) > 0);              // A bar fill in right sub-hero
    CHECK_EQ(ink_logical(ui, 6, 119, 99, 3, kVolt), 0);                   // no bar for V
    CHECK_TRUE(ink_logical(ui, kBoxX[0], kBoxTop, kBoxW, kBoxH, kText) > 10);     // Box 1 (PD CHG/SNK)
    CHECK_TRUE(ink_logical(ui, kBoxX[1], kBoxTop, kBoxW, kBoxH, kText) > 10);     // Box 2 (ENERGY)
    CHECK_EQ(ink_logical(ui, 0, 0, 224, 194, kStale), 0);                 // live is never grey
    CHECK_EQ(ink_logical(ui, 0, 0, 224, 240, kError), 0);                 // no alarm, no pill
    CHECK_TRUE(ink_logical(ui, 90, 3, 130, 12, kDim) > 8);                // dim "Max/Peak ..."
    CHECK_TRUE(ink_logical(ui, 40, kSubTop + 3, 68, 12, kDim) > 8);       // dim "20V/20.01V"
    CHECK_TRUE(ink_logical(ui, 152, kSubTop + 3, 68, 12, kDim) > 8);      // dim "5A/1.52A"
    CHECK_TRUE(ink_logical(ui, 4, 201, 36, 16, kDim) > 8);                // regular "10s" window in info row 1
    CHECK_TRUE(ink_logical(ui, 52, 201, 100, 16, kText) > 8);             // protocol mode + CC in info row 1
    CHECK_TRUE(ink_logical(ui, 4, 223, 220, 16, kDim) > 8);               // session row 2: the diagnosis
}

static void test_hero_cycle() {
    Ui &ui = home_ui();
    CHECK_EQ(int(ui.context().keep.home_hero), int(hm::Qty::W));
    live_pd(false, 20010, 1520);
    run(ui, 20);
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Plus)].shrt, "Hero+");
    ui.on_button(Button::Plus, ButtonEvent::Short, g_t);
    run(ui, 20);
    dump("2c", "hero_v");
    CHECK_EQ(int(ui.context().keep.home_hero), int(hm::Qty::V));
    CHECK_EQ(int(uiprefs::stored().home_hero), 1);
    CHECK_TRUE(ink_logical(ui, kHeroDigits[0], kHeroDigits[1], kHeroDigits[2], kHeroDigits[3], kVolt) > 50);
    CHECK_TRUE(ink_logical(ui, 0, 0, 4, kHeroH, kVolt) == 4 * kHeroH);
    CHECK_TRUE(ink_logical(ui, kSubDigitX[0], kSubDigitY, 60, 24, kWatt) > 30);   // W moves to left sub-hero
    CHECK_EQ(ink_logical(ui, 10, 63, 205, 3, kVolt), 0);                  // the V hero has no bar
    ui.on_button(Button::Plus, ButtonEvent::Short, g_t);
    run(ui, 20);
    dump("2c", "hero_a");
    CHECK_EQ(int(uiprefs::stored().home_hero), 2);
    CHECK_TRUE(ink_logical(ui, kHeroDigits[0], kHeroDigits[1], kHeroDigits[2], kHeroDigits[3], kAmp) > 50);
    CHECK_TRUE(ink_logical(ui, kSubDigitX[1], kSubDigitY, 60, 24, kVolt) > 30);   // V in right sub-hero
    CHECK_TRUE(ink_logical(ui, 14, 26, 18, 18, kFlow) > 25);               // the hero's flow arrow, left of the digits
    // A reboot restores the stored hero (main.cpp: restore_home_hero before init). fresh_ui() resets the stub store too.
    const uint8_t kept = uiprefs::stored().home_hero;
    Ui &again = fresh_ui();
    CHECK_EQ(int(again.context().keep.home_hero), int(hm::Qty::W));   // nothing restored: the default
    again.restore_home_hero(kept);
    CHECK_EQ(int(again.context().keep.home_hero), int(hm::Qty::A));
    again.on_button(Button::Ok, ButtonEvent::Short, g_t);    // fresh_ui starts on Home in the ring: enter it
    again.on_button(Button::Plus, ButtonEvent::Short, g_t);  // A -> W
    CHECK_EQ(int(again.context().keep.home_hero), int(hm::Qty::W));
    CHECK_EQ(int(uiprefs::stored().home_hero), 0);
    CHECK_EQ(int(hm::qty_from(7)), int(hm::Qty::W));
}

// A held Rd pin shows the caution badge "Rd pin CC2" in the VBUS cell's upper right (the Home status badge);
// it goes away when the pin clears (e.g. on the far end's detach).
static void test_home_shows_the_rd_pin_badge() {
    Ui &ui = home_ui();
    live_pd(false, 20010, 1520);
    run(ui, 40);
    CHECK_EQ(ink_logical(ui, 131, 1, 91, 17, kCaution), 0);          // no pin: no badge
    g_stub.pin = 2;                                                   // a leftover pin on CC2
    run(ui, 4);
    CHECK_TRUE(ink_logical(ui, 131, 1, 91, 17, kCaution) > 40);      // the "Rd pin CC2" pill
    g_stub.pin = 0;
    run(ui, 4);
    CHECK_EQ(ink_logical(ui, 131, 1, 91, 17, kCaution), 0);           // cleared: the badge is gone
}

// The remote session block reads the Home protocol row's source through Ui::proto_now(): one derive_proto call
// site, the same inputs, no page needed (the Detail page is on screen here, not Home).
static void test_proto_now_is_the_homes_protocol() {
    Ui &ui = fresh_ui();
    ui.goto_page(static_cast<uint8_t>(Page::Detail), g_t);
    live_pd(false, 20010, 1520);
    run(ui, 40);
    const home::ProtoInfo p = ui.proto_now();
    CHECK_EQ(int(p.kind), int(home::ProtoKind::PdFixed));
    CHECK_EQ(int(p.mv), 20000);
    CHECK_EQ(int(p.max_mv), 20000);
    CHECK_EQ(int(p.ma), 5000);   // the 20 V PDO's current
    g_stub.contract = {}; g_stub.caps = {}; g_stub.fc = fastcharge::Protocol::Qc3;
    g_stub.pm.vbus_mv = 9000;
    run(ui, 10);
    CHECK_EQ(int(ui.proto_now().kind), int(home::ProtoKind::Qc3));
    CHECK_EQ(int(ui.proto_now().max_mv), 12000);
    unplug();
    run(ui, 40);
    CHECK_EQ(int(ui.proto_now().kind), int(home::ProtoKind::None));
}

// The blue FC badge in every rotation (2026-12-04): QC3 (range value) and the inline SVOOC readout (the 5-cell word, the longest
// value "9.0V6.5A"); the badge sits where the tag was and the row never cuts (the UI tests fail on a cut).
static void test_fc_badge_rotations() {
    for (int c = 0; c < 2; c++)
        for (uint8_t rot = 0; rot < rotations(); rot++) {
            Ui &ui = home_ui();
            ui.set_rotation(rot, g_t);
            live_pd(false, 8962, 6460);
            g_stub.caps = {}; g_stub.contract = {}; g_stub.em = {};
            if (c == 0) g_stub.fc = fastcharge::Protocol::Qc3;
            else { g_stub.fc = fastcharge::Protocol::UsbData; g_stub.vooc.seen = true; g_stub.vooc.r82 = 0x6B; }
            run(ui, 40);
            char st[24];
            std::snprintf(st, sizeof st, "%s_r%u", c ? "svooc" : "qc3", unsigned(rot));
            dump("fc", st);
            CHECK_TRUE(ink_logical(ui, 4, 201, 220, 16, kit::kKindFill[int(kit::OfferKind::Fc)]) > kit::kBadgeW * kit::kBadgeH / 2);
            CHECK_TRUE(ink_logical(ui, 4, 201, 220, 16, kText) > 8);   // the value after it
            g_stub.vooc = {};
        }
}

// A PPS contract and a Quick Charge source (no PD caps, the D+/D- verdict only) fill the protocol row.
static void test_protocol_states() {
    {
        Ui &ui = home_ui();
        live_pd(false, 9100, 2000);
        g_stub.caps.pdos[1] = {pd::PdoType::Pps, 3300, 11000, 3000, 0, 33000};
        g_stub.contract.pos = 2; g_stub.contract.mv = 9100; g_stub.contract.op_ma = 2000; g_stub.contract.max_ma = 3000;
        run(ui, 40);
        dump("2c", "pps");
        CHECK_TRUE(ink_logical(ui, 0, 0, 4, kHeroH, kWatt) == 4 * kHeroH);
        CHECK_TRUE(ink_logical(ui, 4, 201, 220, 16, kText) > 8);        // protocol row
        CHECK_TRUE(ink_logical(ui, 4, 201, 220, 16, kit::kKindFill[2]) > kit::kBadgeW * kit::kBadgeH / 2);   // the PPS kind badge
        CHECK_TRUE(ink_logical(ui, 10, 63, 205, 3, kWatt) > 0);         // 33 W bar (the APDO's 11 V x 3 A)
        CHECK_TRUE(ink_logical(ui, 118, 119, 100, 3, kAmp) > 0);        // 3 A limit bar
    }
    {
        Ui &ui = home_ui();
        live_pd(false, 9000, 1200);
        g_stub.caps = {}; g_stub.contract = {}; g_stub.em = {};
        g_stub.fc = fastcharge::Protocol::Qc2_9V;
        run(ui, 40);
        dump("2c", "qc");
        CHECK_TRUE(ink_logical(ui, 0, 0, 4, kHeroH, kWatt) == 4 * kHeroH);
        CHECK_TRUE(ink_logical(ui, kHeroDigits[0], kHeroDigits[1], kHeroDigits[2], kHeroDigits[3], kWatt) > 60);
        CHECK_TRUE(ink_logical(ui, 4, 201, 220, 16, kText) > 8);        // "QC2 9V"-style row
        for (int k = 1; k < 5; k++) CHECK_EQ(ink_logical(ui, 4, 201, 220, 16, kit::kKindFill[k]), 0);   // not a PD kind
        CHECK_TRUE(ink_logical(ui, 4, 201, 220, 16, kit::kKindFill[int(kit::OfferKind::Fc)]) > kit::kBadgeW * kit::kBadgeH / 2);   // the blue QC2 badge
        CHECK_EQ(ink_logical(ui, 10, 68, 205, 3, kWatt), 0);            // no current rating: no W bar
        CHECK_EQ(ink_logical(ui, 0, 0, 224, 240, kError), 0);           // no limit known: no alarm
    }
    {   // inline VOOC monitor: a live session, no PD; the row is "SVOOC 9.0V3.6A" from the readings, and the measured
        // current is no rating, so no limit bar and no alarm even at 6.5 A
        Ui &ui = home_ui();
        live_pd(false, 8962, 6460);
        g_stub.caps = {}; g_stub.contract = {}; g_stub.em = {};
        g_stub.fc = fastcharge::Protocol::UsbData;
        g_stub.vooc.seen = true; g_stub.vooc.r82 = 0x6B;
        run(ui, 40);
        dump("2c", "svooc_inline");
        CHECK_EQ(int(ui.proto_now().kind), int(home::ProtoKind::Svooc));
        CHECK_EQ(int(ui.proto_now().ma), 0);
        CHECK_TRUE(ink_logical(ui, 4, 201, 220, 16, kText) > 8);        // protocol row
        CHECK_EQ(ink_logical(ui, 6, 190, 128, 3, kAmp), 0);             // no limit bar
        CHECK_EQ(ink_logical(ui, 10, 68, 205, 3, kWatt), 0);
        CHECK_EQ(ink_logical(ui, 0, 0, 224, 240, kError), 0);           // no alarm
        g_stub.vooc = {};
    }
    {   // the phone on the USB-C port: a 5 V PD contract AND a live SuperVOOC session; the session wins the row, the PD
        // row returns when it ends
        Ui &ui = home_ui();
        live_pd(false, 9130, 2810);
        g_stub.contract.pos = 1; g_stub.contract.mv = 5000; g_stub.contract.op_ma = 3000; g_stub.contract.max_ma = 3000;
        g_stub.fc = fastcharge::Protocol::UsbData;
        g_stub.vooc.seen = true; g_stub.vooc.r82 = 0x6F;
        run(ui, 40);
        dump("2c", "svooc_over_pd");
        CHECK_EQ(int(ui.proto_now().kind), int(home::ProtoKind::Svooc));
        CHECK_EQ(int(ui.proto_now().ma), 0);
        CHECK_EQ(ink_logical(ui, 0, 0, 224, 240, kError), 0);           // no alarm
        g_stub.vooc = {};
        run(ui, 40);
        CHECK_EQ(int(ui.proto_now().kind), int(home::ProtoKind::PdFixed));
    }
}

// The sweep paints the faint trend line behind the digits once samples arrive and nothing while idle.
static void test_sweep() {
    Ui &ui = home_ui();
    run(ui, 4);
    CHECK_EQ(ink_logical(ui, 4, 2, 220, 70, kWattL) + ink_logical(ui, 4, 2, 220, 70, kWattT), 0);   // idle: no sweep
    live_pd(false, 20010, 1520);
    run(ui, 60);
    // The old trend (restored 2026-11-13): a dark tint column under a brighter 1 px level line, on the black field.
    CHECK_TRUE(ink_logical(ui, 4, 2, 220, 66, kWattL) > 10);            // the hero's line
    CHECK_TRUE(ink_logical(ui, 4, 2, 220, 66, kWattT) > 100);           // and its tint under it
    CHECK_TRUE(ink_logical(ui, kSubX[0], kSubTop, kSubW, kSubH, kVoltL) > 10);   // left sub-hero sweep
    CHECK_TRUE(ink_logical(ui, kSubX[1], kSubTop, kSubW, kSubH, kAmpL) > 10);    // right sub-hero sweep
    CHECK_TRUE(ink_logical(ui, kSubX[0], kSubTop, kSubW, kSubH, kVoltT) > 80);
    CHECK_TRUE(ink_logical(ui, kSubX[1], kSubTop, kSubW, kSubH, kAmpT) > 80);
    CHECK_EQ(ink_logical(ui, 0, kBoxTop, 224, kBoxH, kVoltL) + ink_logical(ui, 0, kBoxTop, 224, kBoxH, kAmpL)
                 + ink_logical(ui, 0, kBoxTop, 224, kBoxH, kVoltT) + ink_logical(ui, 0, kBoxTop, 224, kBoxH, kAmpT), 0);   // never under the boxes
    CHECK_TRUE(ink_logical(ui, 4, 2, 220, 64, kRule) > 0);              // the cursor line
}

// Every repaint strip of the moving sweep must leave the panel exactly as a full-frame render of the same state would.
// The reference is Ui::resync() at the same instant (every cell repainted whole, no sweep step: the frame is a replay);
// the incremental panel is put back afterwards and carried from frame to frame, so a strip that erases a pixel nobody
// draws again, or draws text twice, shows up as a mismatch on that frame.
// Rotations 1 and 3 are the stretched landscape ones (glyphs go through the native second pass).
// With `dump_as` set (and K2_DUMP), both panels are written as k2_home2_<dump_as>_{inc,full}.panel.
static int sweep_mismatches(Ui &ui, const char *dump_as, int *first_x, int *first_y) {
    static uint16_t inc[240 * 240];
    for (int i = 0; i < 240 * 240; i++) inc[i] = g_panel[i];
    ui.resync(g_t);
    int bad = 0;
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 240; x++) {
            if (g_panel[y * 240 + x] == inc[y * 240 + x]) continue;
            if (bad++ == 0) { *first_x = x; *first_y = y; }
        }
    if (dump_as) {
        char state[48];
        std::snprintf(state, sizeof state, "%s_full", dump_as);
        dump("sweep", state);
        for (int i = 0; i < 240 * 240; i++) g_panel[i] = inc[i];
        std::snprintf(state, sizeof state, "%s_inc", dump_as);
        dump("sweep", state);
    }
    for (int i = 0; i < 240 * 240; i++) g_panel[i] = inc[i];   // carry the incremental panel on
    return bad;
}

static void test_sweep_strips_match_full_render() {
    for (uint8_t rot = 0; rot < rotations(); rot++) {
        Ui &ui = home_ui(rot);
        live_pd(false, 20010, 1520);
        run(ui, 6);
        int bad_frames = 0, first_x = -1, first_y = -1, first_frame = -1;
        for (int f = 0; f < 130; f++) {    // a full wrap of the 110 columns and then some
            // The level changes every 25 frames (the trace gets steps); the digits and the band follow the display filter
            // with a lag the full render does not have, so the frames right after a change are not compared.
            const int block = f / 25;
            live_pd(false, 18000 + (block % 3) * 1500, 700 + (block % 4) * 700);
            run(ui, 1);
            if (f % 25 < 12) continue;
            char name[16];
            std::snprintf(name, sizeof name, "rot%d", int(rot));
            int x = 0, y = 0;
            if (sweep_mismatches(ui, f == 70 ? name : nullptr, &x, &y) > 0 && bad_frames++ == 0) { first_x = x; first_y = y; first_frame = f; }
        }
        if (bad_frames) std::printf("sweep strips differ from the full render: rotation %d, %d of 130 frames (first: frame %d at panel %d,%d)\n",
                                    int(rot), bad_frames, first_frame, first_x, first_y);
        CHECK_EQ(bad_frames, 0);
    }
}

// OK (Zoom) steps the window of all three sweeps 10 s -> 60 s -> 10 min -> 10 s; its label sits in info row 1 (x=4).
static void test_window_cycle() {
    Ui &ui = home_ui();
    live_pd(false, 20010, 1520);
    run(ui, 10);
    const int a = ink_logical(ui, 4, 201, 36, 16, kDim);   // the window label in info row 1
    CHECK_TRUE(a > 8);
    ui.on_button(Button::Ok, ButtonEvent::Short, g_t);
    run(ui, 10);
    CHECK_TRUE(ui.context().keep.home_window == trend::Window::S60);
    dump("2c", "window_60s");
    ui.on_button(Button::Ok, ButtonEvent::Short, g_t);
    run(ui, 10);
    dump("2c", "window_10m");
    ui.on_button(Button::Ok, ButtonEvent::Short, g_t);
    run(ui, 10);
    CHECK_TRUE(ui.context().keep.home_window == trend::Window::S10);   // around
    CHECK_TRUE(ui.page() == Page::Home);
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Ok)].shrt, "Zoom");
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Ok)].lng, "Reset");
}

// The old non-PD row printed "max 1.0V 3A" while unplugged. The maxima come from the contract or
// protocol and only while live.
static void test_max_text_never_comes_from_live_vbus() {
    // A 1.0 V leak with a current reading: no "max" text anywhere in the cells.
    Ui &ui = home_ui();
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 1000 - 1; g_stub.pm.current_ma = 3; g_stub.pm.power_mw = 3;
    g_stub.fc = fastcharge::Protocol::NoInput;
    run(ui, 20);
    CHECK_EQ(ink_logical(ui, 100, 3, 55, 12, kDim), 0);                 // left of the NO VBUS pill: no "max"
    CHECK_EQ(ink_logical(ui, 40, kSubTop + 3, 66, 12, kDim), 0);
    CHECK_EQ(ink_logical(ui, 152, kSubTop + 3, 66, 12, kDim), 0);
}

// Idle: grey zeros, a NO VBUS pill, a faint edge, "No source".
static void test_idle_home() {
    Ui &ui = home_ui();
    unplug();
    run(ui, 20);
    dump("2c", "idle");
    CHECK_TRUE(ink_logical(ui, 190, 1, 30, 17, kSurface) > 100);        // the NO VBUS pill fill
    CHECK_EQ(ink_logical(ui, 0, 0, 4, kHeroH, kWatt), 0);
    CHECK_EQ(ink_logical(ui, 0, 0, 4, kHeroH, kFaint), 4 * kHeroH);
    for (uint16_t c : {kVolt, kAmp, kWatt, kEnergy, kCharge})            // no live colours above the session rule (y194 is rule, not cyan)
        CHECK_EQ(ink_logical(ui, 0, 0, 224, 194, c), 0);
    CHECK_EQ(ink_logical(ui, 0, hm::kRule3Y, hm::kW, 2, kAccent), 0);
    CHECK_EQ(ink_logical(ui, 0, hm::kRule3Y, hm::kW, 2, kRule), hm::kW * 2);
    CHECK_TRUE(ink_logical(ui, 52, 201, 120, 16, kDim) > 8);            // "No source" (session row 1)
    CHECK_EQ(ink_logical(ui, 14, 26, 18, 18, kFlow), 0);                 // no arrow on hero
    CHECK_EQ(ink_logical(ui, 120, 95, 13, 13, kFlow), 0);                // no arrow on sub-hero
    CHECK_EQ(ink_logical(ui, 10, 61, 205, 7, kRule), 0);                // no bars
    CHECK_EQ(ink_logical(ui, 118, 117, 100, 7, kRule), 0);
}

// Idle with the rig's CC levels (a charger on one cable, a phone toggling on the other, crossed): row 2 says so in the error
// colour instead of "No source"; the case-3 hint is amber; a charger alone or a phone alone keeps "No source".
static void feed_cc(Ui &ui, int frames, int (*cc1)(int), int (*cc2)(int)) {
    for (int k = 0; k < frames; k++) {
        adc::Reading r;
        r.cc1_mv = uint16_t(cc1(k)); r.cc2_mv = uint16_t(cc2(k));
        g_stub.adc = r;
        run(ui, 1);
    }
}
static int cc_pixel(int k) { static const int c[6] = {3300, 0, 1800, 3300, 1200, 0}; return c[k % 6]; }
static int cc_loaded(int k) { return 480 + (k % 4) * 20; }
static int cc_zero(int) { return 0; }
static int cc_rp(int) { return 3290; }
static void test_idle_home_says_crossed() {
    Ui &ui = home_ui();
    unplug();
    feed_cc(ui, 25, cc_pixel, cc_loaded);
    dump("2c", "idle-crossed");
    CHECK_TRUE(ink_logical(ui, 52, 223, 170, 16, kError) > 8);          // "CROSSED. Flip one"
    CHECK_EQ(ink_logical(ui, 52, 223, 120, 16, kDim), 0);               // not "No source"
    Ui &hint = home_ui();
    unplug();
    feed_cc(hint, 25, cc_zero, cc_loaded);
    dump("2c", "idle-flip-hint");
    CHECK_TRUE(ink_logical(hint, 52, 223, 170, 16, kCaution) > 8);      // "Flip a cable?"
    Ui &charger = home_ui();
    unplug();
    feed_cc(charger, 25, cc_zero, cc_rp);
    CHECK_EQ(ink_logical(charger, 52, 223, 170, 16, kError), 0);
    CHECK_EQ(ink_logical(charger, 52, 223, 170, 16, kCaution), 0);
    Ui &phone = home_ui();
    unplug();
    feed_cc(phone, 25, cc_pixel, cc_zero);
    CHECK_EQ(ink_logical(phone, 52, 223, 170, 16, kError), 0);
    CHECK_EQ(ink_logical(phone, 52, 223, 170, 16, kCaution), 0);
    g_stub.adc.reset();
}

// Unplugged after a live reading: everything grey, the LAST pill counts the age.
static void test_stale_home() {
    Ui &ui = home_ui();
    live_pd(false, 20010, 1520);
    run(ui, 40);
    unplug();
    g_stub.pm.vbus_mv = 0;
    run(ui, 20);
    dump("2c", "stale");
    CHECK_TRUE(ink_logical(ui, 150, 1, 70, 17, kStale) > 100);          // the LAST pill fill
    CHECK_EQ(ink_logical(ui, 4, 201, 220, 16, kit::kKindFill[1]), 0);   // the PD badge is grey too
    CHECK_TRUE(ink_logical(ui, 4, 201, 220, 16, kInk2) > kit::kBadgeW * kit::kBadgeH / 2);
    CHECK_EQ(ink_logical(ui, 0, 0, 4, kHeroH, kStale), 4 * kHeroH);
    for (uint16_t c : {kVolt, kAmp, kWatt, kEnergy, kCharge})            // grey everywhere above the session rule
        CHECK_EQ(ink_logical(ui, 0, 0, 224, 194, c), 0);
    CHECK_TRUE(ink_logical(ui, kHeroDigits[0], kHeroDigits[1], kHeroDigits[2], kHeroDigits[3], kStale) > 50);   // the frozen digits
    CHECK_TRUE(ink_logical(ui, kBoxX[0], kBoxTop, kBoxW, kBoxH, kStale) > 10);   // Box 1 stays, grey
    CHECK_TRUE(ink_logical(ui, kBoxX[1], kBoxTop, kBoxW, kBoxH, kStale) > 10);   // Box 2 (Energy) stays, grey
}

// The limit stays armed after a detach, but the stale Home row carries no "lim" suffix.
static void test_stale_home_has_no_limit_suffix() {
    Ui &ui = home_ui();
    live_pd(false, 20010, 1520);
    g_stub.lim = {};
    run(ui, 40);
    unplug();
    g_stub.pm.vbus_mv = 0;
    run(ui, 20);
    const int plain = ink_logical(ui, 52, 201, 128, 16, kStale);
    g_stub.lim.state = pd::LimState::Limited; g_stub.lim.limit_mw = 27000; g_stub.lim.cfg = pd::lim_config_watts(27000);
    run(ui, 10);
    CHECK_EQ(ink_logical(ui, 52, 201, 128, 16, kStale), plain);
    CHECK_EQ(ink_logical(ui, 52, 201, 128, 16, kText), 0);
}

// Near (>= 90 %) and over (> 100 %) of the contract: the hero's W against 20 V x 5 A = 100 W in full ("94% OF 100W"),
// the ledger's A in its short form ("94%").
static void test_alarms() {
    Ui &ui = home_ui();
    live_pd(false, 20010, 4700);                                        // 94 W of 100 W, 4.7 A of 5 A
    run(ui, 20);
    dump("2c", "near");
    CHECK_TRUE(ink_logical(ui, 0, 0, 4, kHeroH, kCaution) == 4 * kHeroH);   // near: the hero's edge turns orange ...
    CHECK_TRUE(ink_logical(ui, 10, 0, 200, 18, kCaution) > 20);         // ... with the orange "94% OF 100W" chip
    CHECK_TRUE(ink_logical(ui, kSubX[1], kSubTop, kSubW, 18, kCaution) > 10); // right sub-hero: the "94%" chip
    CHECK_TRUE(ink_logical(ui, kSubDigitX[1], kSubDigitY, 60, 24, kCaution) > 30);   // and its digits
    CHECK_TRUE(ink_logical(ui, 10, 63, 205, 3, kCaution) > 0);          // and the bars turn orange
    CHECK_TRUE(ink_logical(ui, 118, 119, 100, 3, kCaution) > 0);
    CHECK_EQ(ink_logical(ui, 0, 0, 224, 194, kError), 0);
    CHECK_EQ(ink_logical(ui, kSubX[0], kSubTop, kSubW, kSubH, kCaution), 0);     // V never alarms
    live_pd(false, 20010, 5400);                                        // 108 %
    run(ui, 20);
    dump("2c", "over");
    CHECK_TRUE(ink_logical(ui, 0, 0, 224, kHeroH, kError) > 224 * kHeroH / 2);   // the whole hero cell is filled
    CHECK_TRUE(ink_logical(ui, kSubX[1], kSubTop, kSubW, kSubH, kError) > kSubW * kSubH / 2);  // and the A sub-hero
    CHECK_EQ(ink_logical(ui, 0, kBoxTop, 224, kBoxH, kError), 0);       // the 3 boxes stay out of it
    live_pd(false, 20010, 1520);
    run(ui, 20);
    CHECK_EQ(ink_logical(ui, 0, 0, 224, 194, kError), 0);               // back to normal: nothing left behind
    CHECK_EQ(ink_logical(ui, 0, 0, 224, 194, kCaution), 0);
}

// PPS: the sink asks for its current and the source limits at it, so A at or just over the limit never alarms (2026-11-29).
static void test_pps_current_never_alarms() {
    Ui &ui = home_ui();
    live_pd(false, 9100, 2950);                                         // 98 % of the APDO's 3 A, 27 W of 33 W
    g_stub.caps.pdos[1] = {pd::PdoType::Pps, 3300, 11000, 3000, 0, 33000};
    g_stub.contract.pos = 2; g_stub.contract.mv = 9100; g_stub.contract.op_ma = 2950; g_stub.contract.max_ma = 3000;
    run(ui, 20);
    CHECK_EQ(ink_logical(ui, kSubX[1], kSubTop, kSubW, kSubH, kCaution), 0);
    CHECK_EQ(ink_logical(ui, 0, 0, 224, 194, kError), 0);
    g_stub.pm.current_ma = 3050; g_stub.pm.power_mw = 9 * 3050;          // meter tolerance over the limit
    run(ui, 20);
    CHECK_EQ(ink_logical(ui, kSubX[1], kSubTop, kSubW, kSubH, kError), 0);
    CHECK_EQ(ink_logical(ui, kSubX[1], kSubTop, kSubW, kSubH, kCaution), 0);
}

// The meter is missing: dashes and a red message.
static void test_nometer_home() {
    Ui &ui = home_ui();
    g_stub.pm_online = false;
    run(ui, 20);
    dump("2c", "nometer");
    CHECK_TRUE(ink_logical(ui, 4, 201, 220, 16, kError) > 20);          // Fieldbook: the message sits on row 1
    for (uint16_t c : {kVolt, kAmp, kWatt}) CHECK_EQ(ink_logical(ui, 0, 0, 224, 194, c), 0);
}

// The first seconds of a boot: the meter is still being found, so the row says "starting" in the neutral colour and only a meter
// still missing after hm::kMeterGraceMs is the red error (hardware 2026-11-09: a key-mode boot showed the error for seconds, then the
// chip answered by itself).
static void test_nometer_grace() {
    CHECK_EQ(hm::meter_starting(false, 0), true);
    CHECK_EQ(hm::meter_starting(false, hm::kMeterGraceMs - 1), true);
    CHECK_EQ(hm::meter_starting(false, hm::kMeterGraceMs), false);
    CHECK_EQ(hm::meter_starting(true, 0), false);
    const uint32_t saved = g_t;
    g_t = 1000;
    Ui &ui = home_ui();
    g_stub.pm_online = false;
    run(ui, 10);                                                        // 2 s of uptime
    CHECK_EQ(ink_logical(ui, 4, 201, 220, 16, kError), 0);              // no red yet
    CHECK_TRUE(ink_logical(ui, 4, 201, 220, 16, kDim) > 20);            // "Power meter starting"
    g_t = hm::kMeterGraceMs + 100;
    run(ui, 4);
    CHECK_TRUE(ink_logical(ui, 4, 201, 220, 16, kError) > 20);          // the grace is over: the error
    g_t = saved;
}

// ---- direction arrow: an 18 px glyph permanently on the hero graph (x=14, y=26, 18x18) ------------

static constexpr int kAx = 14, kAy = 26, kAs = 18;

// Per half of the box, the widest physical ink line across the arrow's axis: the head's base is far wider than the
// shaft. Physical pixels, so the landscape stretch (a logical column can cover two panel columns) counts nothing twice.
struct ArrowInk { int top, bottom, left, right, total; };
static ArrowInk arrow_ink(Ui &ui, uint16_t color) {
    const Rect box = compute_layout(orientation_for(ui.rotation()).edge, kSlotCenters, kSlotLens, kPanelThickness).content;
    const int x0 = box.x + kAx * box.w / 224, y0 = box.y + kAy * box.h / 240;
    const int x1 = box.x + (kAx + kAs) * box.w / 224, y1 = box.y + (kAy + kAs) * box.h / 240;
    const int w = x1 - x0, h = y1 - y0;
    ArrowInk a{};
    for (int i = 0; i < h / 2; i++) {
        a.top = std::max(a.top, ink(x0, y0 + i, w, 1, color));
        a.bottom = std::max(a.bottom, ink(x0, y1 - 1 - i, w, 1, color));
    }
    for (int i = 0; i < w / 2; i++) {
        a.left = std::max(a.left, ink(x0 + i, y0, 1, h, color));
        a.right = std::max(a.right, ink(x1 - 1 - i, y0, 1, h, color));
    }
    a.total = ink(x0, y0, w, h, color);
    return a;
}

// The head is the wide end. Toward the physical TOP port: up at rotation 0, left at 1, down at 2,
// right at 3; toward the BOTTOM port the opposite.
static void expect_points(const ArrowInk &a, int dir /*0 up, 1 left, 2 down, 3 right*/) {
    const int toward = dir == 0 ? a.top : dir == 1 ? a.left : dir == 2 ? a.bottom : a.right;
    const int away = dir == 0 ? a.bottom : dir == 1 ? a.right : dir == 2 ? a.top : a.left;
    if (!(toward > away + 2) || a.total <= 20)
        std::printf("arrow dir %d: toward %d away %d total %d\n", dir, toward, away, a.total);
    CHECK_EQ(toward > away + 2, 1);
    CHECK_EQ(a.total > 20, 1);
}

static void test_flow_arrow() {
    for (uint8_t r = 0; r < rotations(); r++) {
        Ui &ui = home_ui(r);
        live_pd(false, 20010, 1520);
        run(ui, 20);
        expect_points(arrow_ink(ui, kFlow), r);
        const char rot_name[2] = {static_cast<char>('0' + r), 0};
        dump("2c_flow_rot", rot_name);

        live_pd(true, 20010, 1520);                       // reverse: toward the physical bottom
        run(ui, 20);
        expect_points(arrow_ink(ui, kFlow), (r + 2) & 3);

        live_pd(false, 20010, 0);                          // deadband: the arrow slot is empty (a dash read as minus)
        g_stub.pm.flow = power::Flow::Idle; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
        run(ui, 20);
        CHECK_EQ(ink_logical(ui, kAx, kAy, kAs, kAs, kFlow), 0);
        CHECK_EQ(ink_logical(ui, kAx, kAy, kAs, kAs, kFaint), 0);

        live_pd(false, 20010, 1520);
        run(ui, 20);
        g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;   // unplugged: the last direction, grey
        g_stub.pm.flow = power::Flow::Idle;
        run(ui, 20);
        CHECK_EQ(ink_logical(ui, kAx, kAy, kAs, kAs, kFlow), 0);
        expect_points(arrow_ink(ui, kStale), r);
        // A steady screen does not repaint the arrow: wipe it, run more frames, it stays blank. (Stale, so no sweep strip
        // passes over the arrow's columns: a live strip repaints them, arrow included, by design.)
        wipe_logical(ui, kAx, kAy, kAs, kAs);
        CHECK_EQ(arrow_ink(ui, kStale).total, 0);
        run(ui, 20);
        CHECK_EQ(arrow_ink(ui, kStale).total, 0);

        Ui &none = home_ui(r);                             // nothing seen: no arrow at all
        g_stub.pm = {};
        run(none, 20);
        CHECK_EQ(ink_logical(none, kAx, kAy, kAs, kAs, kFlow), 0);
        CHECK_EQ(ink_logical(none, kAx, kAy, kAs, kAs, kFaint), 0);
    }
}

// The hero flow arrow box lies inside the hero cell (x=14, y=26, 18x18), clears status edge & digits,
// and stays on the hero graph for W, V, and A heroes (never on sub-heroes).
static void test_flow_arrow_geometry() {
    CHECK_EQ(kAx >= 4, 1);
    CHECK_EQ(kAy >= hm::kHeroY0 + 18 && kAy + kAs <= hm::kHeroBar.y - 2, 1);
    CHECK_EQ(kAx + kAs <= kHeroDigits[0], 1);
    for (int i = 0; i < 3; i++) {
        Ui &ui = home_ui(0);
        for (int s = 0; s < i; s++) { ui.on_button(Button::Plus, ButtonEvent::Short, g_t); g_t += 50; }
        live_pd(false, 20010, 1520);
        run(ui, 20);
        CHECK_TRUE(ink_logical(ui, kAx, kAy, kAs, kAs, kFlow) > 20);
        CHECK_EQ(ink_logical(ui, hm::kSubX0[0], hm::kSubY0, 111, 54, kFlow), 0);
        CHECK_EQ(ink_logical(ui, hm::kSubX0[1], hm::kSubY0, 112, 54, kFlow), 0);
    }
}

// Three consecutive frames of the live screen, for the animation strip.
static void test_animation_frames() {
    Ui &ui = home_ui();
    live_pd(false, 20010, 1520);
    run(ui, 40);
    for (int i = 0; i < 3; i++) {
        g_t += 250;
        ui.tick(g_t);
        char n[8];
        std::snprintf(n, sizeof n, "anim%d", i);
        dump("2c", n);
    }
}

// The 3 configurable boxes: default PD | Energy | Rotating; Rotating excludes pinned metrics and steps every dwell;
// long OK resets extremes and the cycler; an attach starts over.
static void test_cards_on_the_page() {
    Ui &ui = home_ui();
    live_pd(false, 20010, 1520);
    run(ui, 10);                                                        // 1 s live
    CHECK_EQ(int(ui.context().keep.boxes.shown(0)), int(hm::BoxKind::Pd));
    CHECK_EQ(int(ui.context().keep.boxes.shown(1)), int(hm::BoxKind::Energy));
    CHECK_TRUE(ui.context().keep.boxes.shown(2) != hm::BoxKind::Pd && ui.context().keep.boxes.shown(2) != hm::BoxKind::Energy);
    CHECK_TRUE(ink_logical(ui, kBoxX[1], kBoxTop, kBoxW, kBoxH, kText) > 20);
    CHECK_EQ(ui.context().extremes.peak_mw(), 30400u);
    CHECK_EQ(ui.context().extremes.peak_mv(), 20010u);
    // A bigger load raises the peak; long OK resets the peaks and the cycler.
    live_pd(false, 20010, 3000);
    run(ui, 10);
    CHECK_EQ(ui.context().extremes.peak_mw(), 60000u);
    ui.on_button(Button::Ok, ButtonEvent::Long, g_t);
    CHECK_EQ(ui.context().extremes.peak_mw(), 0u);
    CHECK_EQ(ui.context().extremes.peak_mv(), 0u);
    unplug();
    g_stub.pm.vbus_mv = 0;
    run(ui, 10);
    live_pd(false, 5000, 500);
    run(ui, 2);
    CHECK_EQ(ui.context().extremes.peak_mw(), 2500u);
}

// Drop/Sag attention pulls Drop into the Rotating box and marks it with the running dot for 5 seconds.
static void test_drop_and_sag_cards() {
    Ui &ui = home_ui();
    live_pd(false, 20000, 100);
    run(ui, 30);
    live_pd(false, 19850, 3000);                                        // 150 mV drop, 0.75 % below 20 V
    run(ui, 40);
    const hm::Extremes &x = ui.context().extremes;
    CHECK_EQ(x.has_sag() ? 1 : 0, 1);
    CHECK_EQ(x.sag_level_mv(), 20000u);
    CHECK_EQ(x.sag_bp(), 75u);
    ui.context().keep.boxes.trigger_attention(g_t, hm::BoxKind::Drop, ui.context().keep.home_boxes, 0xFFFF);
    run(ui, 2);
    dump("2c", "card_drop");
    CHECK_EQ(int(ui.context().keep.boxes.shown(2)), int(hm::BoxKind::Drop));
    CHECK_TRUE(ui.context().keep.boxes.attn_dot(2, g_t));
    CHECK_EQ(ink_logical(ui, kBoxX[2] + kBoxW - 5, kBoxTop + 1, 5, 5, kFocus), 25);   // the 5x5 running dot, no border
    CHECK_EQ(ink_logical(ui, kBoxX[2], kBoxTop + 10, 2, 40, kFocus), 0);
    CHECK_TRUE(ink_logical(ui, kBoxX[2] + 4, kBoxTop + 20, kBoxW - 8, 16, kInk) > 10);   // drop voltage rendered (not "--")

    // DROP box shows the drop voltage when plugged in under load (the sag-based drop: settled level minus VBUS).
    {
        unplug();
        Ui &u2 = home_ui();
        u2.set_home_boxes({hm::BoxKind::Pd, hm::BoxKind::Energy, hm::BoxKind::Drop});
        live_pd(false, 19800, 600);                                      // already 600 mA at attach
        run(u2, 30);
        CHECK_TRUE(ink_logical(u2, kBoxX[2] + 4, kBoxTop + 20, kBoxW - 8, 16, kInk) > 10);   // 0.20 V from sag_level_mv
    }
    // A unit takes no space from its number (user 2026-12-23): 3 px behind a hero or sub-hero field, flush in a box.
    {
        Ui &u4 = home_ui();
        u4.set_home_boxes({hm::BoxKind::Pd, hm::BoxKind::Dpdm, hm::BoxKind::Energy});
        live_pd(false, 20000, 3000);
        g_stub.adc->dp_mv = g_stub.adc->dm_mv = 50;
        run(u4, 40);
        dump("2c", "units");
        const auto first_ink = [&](int lx, int ly, int lh, uint16_t c) {   // first inked column from lx on
            for (int x = lx; x < 224; ++x)
                if (ink_logical(u4, x, ly, 1, lh, c)) return x;
            return -1;
        };
        const int w_ink = first_ink(163, 32, 24, kWatt);                   // "60.00W": the digit field ends x162
        CHECK_TRUE(w_ink >= 166 && w_ink <= 167);                          // the glyph's cell starts 3 px behind it
        CHECK_TRUE(first_ink(hm::kSubX1[0] - 15, 98, 16, kVolt) <= hm::kSubX1[0] - 11);
        CHECK_TRUE(first_ink(hm::kSubX1[1] - 15, 98, 16, kAmp) <= hm::kSubX1[1] - 11);
        // Box rows: "0.05V" ends at the decimal column plus two decimals and the unit follows, as "5.79Wh" does.
        CHECK_TRUE(ink_logical(u4, kBoxX[1] + 58, kBoxTop + 21, 6, 16, k2::kDim) > 0);
        CHECK_EQ(ink_logical(u4, kBoxX[1] + 64, kBoxTop + 21, 6, 16, k2::kDim), 0);
    }
    // Centered hero text: unit at x166..177, no stale pixels when digit count changes (60.00 -> --).
    {
        Ui &u3 = home_ui();
        live_pd(false, 20000, 3000);                                      // 60.00 W (5 chars, kWatt)
        run(u3, 15);
        CHECK_TRUE(ink_logical(u3, 166, 32, 12, 24, kWatt) > 20);         // centered unit W
        CHECK_EQ(ink_logical(u3, 178, 21, 45, 30, kWatt), 0);             // right margin clear
        g_stub.pm_online = false;                                         // NoMeter: "--" (2 chars)
        run(u3, 15);
        CHECK_EQ(ink_logical(u3, 43, 21, 72, 30, kWatt), 0);              // leading char slots cleared cleanly
        CHECK_EQ(ink_logical(u3, 43, 21, 72, 30, kFaint), 0);             // leading char slots empty in NoMeter too
    }
}

static void check_badge_centered(Ui &ui, int lx0, int ly0, int lx1, int ly1, uint16_t fill, const char *name) {
    const Rect box = compute_layout(orientation_for(ui.rotation()).edge, kSlotCenters, kSlotLens,
                                    kPanelThickness).content;
    const int sx0 = box.x + lx0 * box.w / 224, sy0 = box.y + ly0 * box.h / 240;
    const int sx1 = box.x + (lx1 + 1) * box.w / 224 - 1, sy1 = box.y + (ly1 + 1) * box.h / 240 - 1;
    int bx0 = 240, bx1 = -1, by0 = 240, by1 = -1;
    for (int y = sy0; y <= sy1; y++)
        for (int x = sx0; x <= sx1; x++)
            if (g_panel[y * 240 + x] == fill) {
                bx0 = std::min(bx0, x); bx1 = std::max(bx1, x);
                by0 = std::min(by0, y); by1 = std::max(by1, y);
            }
    CHECK_TRUE(bx1 > bx0 && by1 > by0);
    int ix0 = 240, ix1 = -1, iy0 = 240, iy1 = -1;
    for (int y = by0; y <= by1; y++)
        for (int x = bx0; x <= bx1; x++)
            if (g_panel[y * 240 + x] != fill) {
                ix0 = std::min(ix0, x); ix1 = std::max(ix1, x);
                iy0 = std::min(iy0, y); iy1 = std::max(iy1, y);
            }
    const int pad_l = ix0 - bx0, pad_r = bx1 - ix1, pad_t = iy0 - by0, pad_b = by1 - iy1;
    if (std::abs(pad_l - pad_r) > 1 || std::abs(pad_t - pad_b) > 1)
        std::printf("badge '%s' rot %d off-center: L=%d R=%d T=%d B=%d\n", name, int(ui.rotation()), pad_l, pad_r, pad_t, pad_b);
    CHECK_TRUE(std::abs(pad_l - pad_r) <= 1);
    CHECK_TRUE(std::abs(pad_t - pad_b) <= 1);
}

// Null / 0 values for DROP and SAG must keep Card::Drop out of rotation, and Card::Energy has a title while Card::Lines
// stays clear of rule3 in both portrait and landscape rotations.
static void test_rework_guards_energy_lines_and_badges() {
    // 1. DROP + SAG zero/null guard: NeedLoad or 0 mV drop + 0.0% sag -> Card::Drop skipped cleanly.
    {
        unplug();
        Ui &ui = home_ui();
        run(ui, 2);
        live_pd(false, 20000, 100);
        run(ui, 30);                                            // idle_mv = 20000, idle_ma = 100, has_sag=1 with sag_bp=0
        CHECK_EQ(ui.context().extremes.has_sag() ? 1 : 0, 1);
        CHECK_EQ(ui.context().extremes.sag_bp(), 0u);
        live_pd(false, 20000, 1200);                            // has_sag=1 with sag_bp=0, and Drop=Value(0 mV) / NeedLoad
        run(ui, 120);
        CHECK_EQ(ui.context().extremes.has_sag() ? 1 : 0, 1);
        CHECK_EQ(ui.context().extremes.sag_bp(), 0u);
        for (int i = 0; i < 6; i++) {
            run(ui, 25);
            CHECK_TRUE(ui.context().keep.boxes.shown(2) != hm::BoxKind::Drop);
        }
    }

    // 2. ENERGY label + CC1/2 box clears rule3 cleanly in portrait and landscape; no cyan on rule3.
    for (uint8_t rot : {uint8_t(0), uint8_t(1)}) {
        Ui &ui = home_ui(rot);
        live_pd(false, 20010, 1520);
        run(ui, 10);
        CHECK_EQ(int(ui.context().keep.boxes.shown(1)), int(hm::BoxKind::Energy));
        CHECK_TRUE(ink_logical(ui, kBoxX[1] + 4, kBoxTop + 2, 42, 12, kDim) > 15);   // ENERGY title
        const Rect cbox = compute_layout(orientation_for(ui.rotation()).edge, kSlotCenters, kSlotLens,
                                         kPanelThickness).content;
        const int r3y0 = hm::kRule3Y * cbox.h / 240, r3y1 = (hm::kRule3Y + 2) * cbox.h / 240;
        const int r3_area = cbox.w * (r3y1 - r3y0);
        CHECK_EQ(ink_logical(ui, 0, hm::kRule3Y, hm::kW, 2, kAccent), 0);
        CHECK_EQ(ink_logical(ui, 0, hm::kRule3Y, hm::kW, 2, kRule), r3_area);
    }

    // 3. Badge centering across idle, stale, held-pin, near-alarm in portrait (rot 0) and landscape (rot 1).
    for (uint8_t rot : {uint8_t(0), uint8_t(1)}) {
        Ui &idle = home_ui(rot);
        unplug();
        run(idle, 20);
        check_badge_centered(idle, 140, 0, 223, 19, kSurface, "NO VBUS");

        Ui &pinned = home_ui(rot);
        unplug();
        g_stub.pin = 2;
        run(pinned, 6);
        g_stub.pin = 0;
        check_badge_centered(pinned, 120, 0, 223, 19, kCaution, "Rd pin CC2");

        Ui &stale = home_ui(rot);
        live_pd(false, 20010, 1520);
        run(stale, 10);
        g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
        run(stale, 5);
        check_badge_centered(stale, 130, 0, 223, 19, kStale, "LAST");

        Ui &near_ui = home_ui(rot);
        live_pd(false, 20010, 4700);
        run(near_ui, 20);
        check_badge_centered(near_ui, 120, 0, 223, 16, kCaution, "94% OF 100W");
        check_badge_centered(near_ui, kSubX[1] + 50, kSubTop, kSubX[1] + kSubW - 1, kSubTop + 16, kCaution, "94%");
    }
}

// Row 2's diagnosis word through the real page: an event (a hard reset) names the row in red for one dwell
// (home::kDiagEventDwellMs, counted from when Home first shows it), then the row falls back to the state word, dim; a
// condition (power short) stays amber however long it holds.
static void test_diag_event_word_falls_back() {
    Ui &ui = home_ui();
    live_pd(false, 20010, 1520);
    pd::diag::Report r;
    r.empty = false; r.live = true; r.power = pd::diag::kPowerOk; r.start_us = 777; r.n = 1;
    r.f[0].sev = pd::diag::Sev::Fail; r.f[0].code = pd::diag::Code::HardReset; r.f[0].t_ms = 1200; r.f[0].a = 1;
    g_stub.diag_report = r;
    g_stub.diag_state = 1;
    run(ui, 10);
    const uint32_t shown = g_t;
    dump("2c", "diag_event");
    CHECK_TRUE(ink_logical(ui, 0, 222, 224, 16, kError) > 1000);       // "Hard reset" on the red band
    while (g_t - shown < hm::kDiagEventDwellMs - 1500) run(ui, 1);
    CHECK_TRUE(ink_logical(ui, 0, 222, 224, 16, kError) > 1000);       // still inside its dwell
    while (g_t - shown < hm::kDiagEventDwellMs + 1500) run(ui, 1);
    dump("2c", "diag_event_after");
    CHECK_EQ(ink_logical(ui, 0, 222, 224, 16, kError), 0);             // the band is gone ...
    CHECK_TRUE(ink_logical(ui, 52, 223, 120, 16, kDim) > 8);            // ... "Healthy", dim
    r.start_us = 778;
    r.f[0].sev = pd::diag::Sev::Warn; r.f[0].code = pd::diag::Code::PowerShort; r.f[0].t_ms = 0;
    g_stub.diag_report = r;
    run(ui, 10);
    const uint32_t cond = g_t;
    while (g_t - cond < 3 * hm::kDiagEventDwellMs) run(ui, 10);
    CHECK_TRUE(ink_logical(ui, 0, 222, 224, 16, kCaution) > 1000);     // a condition never times out
    g_stub.diag_report = {};
    g_stub.diag_state = 0;
}

static void test_battery_card_on_home() {
    Ui &ui = home_ui();
    live_pd(false, 9000, 2000);
    // Without battery data, BoxKind::Battery never enters the Rotating box.
    for (int i = 0; i < 12; i++) {
        run(ui, 25);
        CHECK_EQ(ui.context().keep.boxes.shown(2) != hm::BoxKind::Battery, true);
    }
    // With valid BatteryCaps + BatteryStatus, BoxKind::Battery rotates into Box 3 and paints cleanly.
    g_stub.ext.battery.valid = true;
    g_stub.ext.battery.design_dwh = 200;
    g_stub.ext.battery.last_full_dwh = 190;
    g_stub.ext.battery_status.valid = true;
    g_stub.ext.battery_status.present = true;
    g_stub.ext.battery_status.charging = 0;
    g_stub.ext.battery_status.present_dwh = 152;   // 80%
    bool saw = false;
    for (int i = 0; i < 40 && !saw; i++) {
        run(ui, 25);
        if (ui.context().keep.boxes.shown(2) == hm::BoxKind::Battery) saw = true;
    }
    CHECK_EQ(saw, true);
    g_stub.ext = {};
}

// An armed PD limit adds the amber "LIM 27W" pill after the protocol (as on Link), and it leaves with the limit.
static void test_limit_suffix_on_the_protocol_row() {
    Ui &ui = home_ui();
    live_pd(false, 20010, 1520);
    g_stub.lim = {};
    run(ui, 40);
    const int plain = ink_logical(ui, 52, 201, 128, 16, kText);
    CHECK_TRUE(plain > 0);
    CHECK_EQ(ink_logical(ui, 52, 199, 114, 18, kCautionT), 0);
    g_stub.lim.state = pd::LimState::Armed; g_stub.lim.limit_mw = 27000; g_stub.lim.cfg = pd::lim_config_watts(27000);
    run(ui, 10);
    dump("2c", "lim_armed");
    CHECK_TRUE(ink_logical(ui, 52, 199, 114, 18, kCautionT) > 200);     // the pill's fill
    CHECK_TRUE(ink_logical(ui, 52, 199, 114, 18, kCaution) > 20);       // its word
    CHECK_EQ(ink_logical(ui, 52, 201, 128, 16, kText), plain);          // the protocol text is unchanged
    CHECK_EQ(ink_logical(ui, 180, 201, 16, 16, kText), 0);              // and the elapsed time column stays clear
    g_stub.lim.state = pd::LimState::Off;
    run(ui, 10);
    CHECK_EQ(ink_logical(ui, 52, 199, 114, 18, kCautionT), 0);
}

// The PD CHG/SNK box in every slot and rotation: a text longer than the box puts its amps on a second line inside its own half,
// the two halves stay apart, and going between one and two lines leaves the box as a fresh page paints it.
static void test_pd_box_long_texts() {
    struct State { uint16_t lo, hi, ma, req_mv, req_ma; int chg, snk; };   // chg, snk: lines expected
    static constexpr State kStates[] = {
        {3300, 21000, 3250, 9900, 3250, 2, 1}, {5000, 11000, 5000, 9900, 5000, 1, 1}, {3300, 21000, 3250, 20500, 3250, 2, 2},
        {5000, 21000, 3250, 9900, 3250, 1, 1}, {5000, 11000, 3250, 10500, 3250, 1, 2}, {3300, 21000, 3250, 9000, 3000, 2, 1}};
    constexpr int kN = int(std::size(kStates));
    static uint16_t seen[kN + 1][LCD_WIDTH * LCD_HEIGHT];
    const auto set = [](const State &s) {
        live_pd(false, s.req_mv, 1500);
        g_stub.caps.num_pdos = 4;
        g_stub.caps.pdos[3] = {pd::PdoType::Pps, s.lo, s.hi, s.ma, 0, 0};
        g_stub.contract.pos = 4; g_stub.contract.mv = s.req_mv;
        g_stub.contract.op_ma = g_stub.contract.max_ma = s.req_ma;
    };
    for (uint8_t rot = 0; rot < 4; rot++)
        for (int slot = 0; slot < 4; slot++) {   // 3: pulled in by the Rotating box
            std::array<hm::BoxKind, 3> boxes = {hm::BoxKind::Energy, hm::BoxKind::Drop, hm::BoxKind::Rotating};
            if (slot < 3) { boxes = {hm::BoxKind::Energy, hm::BoxKind::Drop, hm::BoxKind::Cable}; boxes[std::size_t(slot)] = hm::BoxKind::Pd; }
            const int bi = slot < 3 ? slot : 2;
            const auto show = [&](Ui &ui, const State &s) {
                set(s);
                run(ui, 8);
                for (int i = 0; i < 400 && ui.context().keep.boxes.shown(bi) != hm::BoxKind::Pd; i++) run(ui, 1);
                CHECK_EQ(int(ui.context().keep.boxes.shown(bi)), int(hm::BoxKind::Pd));
            };
            Ui &ui = home_ui(rot);
            ui.set_home_boxes(boxes);
            for (int k = 0; k <= kN; k++) {   // back to the first at the end
                show(ui, kStates[k % kN]);
                std::copy(std::begin(g_panel), std::end(g_panel), seen[k]);
            }
            for (int k = 0; k <= kN; k++) {
                const State &s = kStates[k % kN];
                Ui &fresh = home_ui(rot);
                fresh.set_home_boxes(boxes);
                show(fresh, s);
                const Rect r = compute_layout(orientation_for(fresh.rotation()).edge, kSlotCenters, kSlotLens, kPanelThickness).content;
                const int x0 = r.x + kBoxX[bi] * r.w / 224, x1 = r.x + (kBoxX[bi] + kBoxW) * r.w / 224;
                const int y0 = r.y + kBoxTop * r.h / 240, y1 = r.y + (kBoxTop + kBoxH) * r.h / 240;
                int diff = 0, edge = 0, lines[2] = {}, last[2] = {}, inner = 0, first_snk = 0;
                bool was[2] = {};
                for (int y = y0; y < y1; y++) {
                    bool has[2] = {};
                    for (int x = x0; x < x1; x++) {
                        const uint16_t p = g_panel[y * LCD_WIDTH + x];
                        diff += p != seen[k][y * LCD_WIDTH + x];
                        if (p == kBg || y < y0 + (y1 - y0) / 4) continue;   // the ground, the title
                        const int c = p >> 11 ? 0 : 1;                      // white has red in every shade, the accent none
                        has[c] = true;
                        edge += x < x0 + 3;
                    }
                    for (int c = 0; c < 2; c++) {
                        if (has[c] && !was[c]) {
                            if (lines[c]++) inner = std::max(inner, y - last[c] - 1);
                            else if (c) first_snk = y;
                        }
                        if (has[c]) last[c] = y;
                        was[c] = has[c];
                    }
                }
                CHECK_EQ(diff, 0);
                CHECK_EQ(edge, 0);
                CHECK_EQ(lines[0], s.chg);
                CHECK_EQ(lines[1], s.snk);
                CHECK_TRUE(first_snk - last[0] - 1 >= inner + 2);   // two groups, not equal lines
            }
        }
}

int main() {
    test_pd_box_long_texts();
    test_limit_suffix_on_the_protocol_row();
    test_contract_text();
    test_cable_and_cc_text();
    test_offer_text();
    test_idle_note();
    test_render_states();
    test_live_home();
    test_home_shows_the_rd_pin_badge();
    test_protocol_states();
    test_fc_badge_rotations();
    test_proto_now_is_the_homes_protocol();
    test_sweep();
    test_sweep_strips_match_full_render();
    test_window_cycle();
    test_max_text_never_comes_from_live_vbus();
    test_idle_home();
    test_idle_home_says_crossed();
    test_stale_home();
    test_stale_home_has_no_limit_suffix();
    test_alarms();
    test_pps_current_never_alarms();
    test_nometer_home();
    test_nometer_grace();
    test_flow_arrow_geometry();
    test_flow_arrow();
    test_animation_frames();
    test_hero_cycle();
    test_cards_on_the_page();
    test_drop_and_sag_cards();
    test_rework_guards_energy_lines_and_badges();
    test_diag_event_word_falls_back();
    test_battery_card_on_home();
    return test_report("test_ui_home");
}
