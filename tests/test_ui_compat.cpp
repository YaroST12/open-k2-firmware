// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host UI tests for CompatPage: 3-slice Stack Setup (no CHECK button), Picker, auto-transition to Result
// when all 3 slots are filled, direct-to-Result on live-port pre-fill, BACK flow, missing-PD-list fallback,
// Library Detail entry points (Cards / Emarker / Twin), and portrait + landscape rendering with zero truncation.
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "fake_lcd.h"
#include "k2/chargertest/list_tag.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/core/storage.hpp"
#include "k2/pd/emrec.hpp"
#include "k2/pd/pd.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui.hpp"
#include "test_util.h"
#include "ui_stubs.h"

using namespace k2;

namespace {

uint32_t g_t = 200000;

void press(Ui &ui, Button b, ButtonEvent ev = ButtonEvent::Short) {
    ui.on_button(b, ev, g_t += 40);
    ui.tick(g_t += 20);
}

Ui &fresh_ui() {
    static Ui ui;
    ui.init(g_t += 1000);
    ui.tick(g_t += 50);
    return ui;
}

// K2_DUMP=dir: the panel as <dir>/k2_compat_<what>_rot<r>.panel (tools/panel2png.py).
void dump(const char *what, int rot) {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    char path[256];
    std::snprintf(path, sizeof path, "%s/k2_compat_%s_rot%d.panel", dir, what, rot);
    if (FILE *fp = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, fp); std::fclose(fp); }
}

void settle(Ui &ui) { for (int i = 0; i < 12; i++) ui.tick(g_t += 20); }

std::vector<uint16_t> panel() { return std::vector<uint16_t>(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT); }

// Badge fill pixels of the last rotations() walk: [rot][PD, PPS, AVS, EPR]; g_walk_px: the most seen while result_of() walked
// the rows (the list scrolls, so every row was on the panel once).
int g_badge_px[4][4];
int g_walk_px[4];
int kind_px(int k) {
    int n = 0;
    for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; i++) n += g_panel[i] == kit::kKindFill[k + 1];
    return n;
}

// The view in the four rotations, dumped under `what`.
void rotations(Ui &ui, const char *what) {
    for (uint8_t rot = 0; rot < 4; ++rot) {
        ui.set_rotation(rot, g_t += 50);
        settle(ui);
        dump(what, rot);
        for (int k = 0; k < 4; k++) g_badge_px[rot][k] = kind_px(k);
    }
    ui.set_rotation(0, g_t += 50);
    settle(ui);
}

uint16_t save_charger_card(const char *name, uint16_t vid, uint16_t pid, uint16_t pdp_w,
                           std::initializer_list<uint32_t> pdos) {
    report_card::Card c{};
    c.id.vid = vid;
    c.id.pid = pid;
    c.id.pdp_w = pdp_w;
    c.id.sid = report_card::stable_id(vid, pid, 0, false);
    c.id.fp = (uint32_t(vid) << 16) | pid;
    report_card::set_name(c, name);
    c.group[0].verdict = report_card::GV::Pass;
    c.group[0].max_mv = 200;
    report_card::ListTag tag{};
    if (pdos.size() > 0) {
        pd::SourceCaps caps{};
        caps.valid = true;
        caps.spec_rev = 2;
        uint32_t raw[pd::kMaxPdos]{};
        for (uint32_t w : pdos) {
            raw[caps.num_pdos] = w;
            caps.pdos[caps.num_pdos++] = pd::decode_pdo(w);
        }
        c.id.fp = report_card::fingerprint(std::span<const uint32_t>(raw, caps.num_pdos), caps.spec_rev);
        tag = report_card::make_list(caps.pdos, caps.num_pdos, 0);
        c.id.list = &tag;
    }
    report_card::Card prev{};
    bool had = false;
    const auto err = report_card::hw::put(c, prev, had);
    CHECK_EQ(int(err), int(report_card::Err::Ok));
    return c.card_no;
}

uint8_t save_sink_twin(const char *name, uint16_t vid, uint16_t pid, std::initializer_list<uint32_t> sink_pdos) {
    twin::Twin t{};
    t.vid = vid;
    t.pid = pid;
    std::strncpy(t.name.data(), name, t.name.size() - 1);
    for (uint32_t w : sink_pdos) t.pdos[t.num_pdos++] = w;
    const auto r = storage::twin_save(t);
    CHECK_EQ(int(r.err), int(twin::Err::Ok));
    return r.seq;
}

uint16_t save_5a_cable(const char *name) {
    // 5A 50V EPR passive cable VDOs
    std::array<uint32_t, 5> vdos = {0xFF008041u, 0x18002E98u, 0x00000000u, 0x00010000u, 0x11082442u};
    const auto rec = emrec::make(vdos, 2);
    auto r = storage::lib_save(rec);
    CHECK_EQ(int(r.err), int(emlib::Err::Ok));
    for (auto &e : g_stub.lib) {
        if (e.seq == r.seq) std::strncpy(e.name.data(), name, e.name.size() - 1);
    }
    return r.seq;
}

void test_setup_picker_and_auto_result() {
    g_stub = StubState();
    stub_cards_reset();
    stub_twin_reset();
    Ui &ui = fresh_ui();

    // 100W 5A charger (5/9/15/20V 5A) + 100W sink (5V 3A, 20V 5A)
    const uint16_t c_no = save_charger_card("Anker 100W", 0x291Au, 0x3366u, 100,
                                            {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x000641F4u});
    const uint8_t s_seq = save_sink_twin("Laptop 100W", 0x17EFu, 0x608Du, {0x3601912Cu, 0x000641F4u});

    // Open seeded with Source only (no live sink) -> lands on Setup focused on Sink (slot 2)
    CHECK_EQ(ui.open_compat(Ui::CompatSeed::source(c_no), g_t += 50), true);
    ui.tick(g_t += 20);
    CHECK_EQ(ui.menu() == Menu::Compat, true);
    auto *cp = ui.compat_page();
    CHECK_EQ(cp != nullptr, true);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Setup));
    CHECK_EQ(int(cp->source_no()), int(c_no));
    CHECK_EQ(int(cp->sink_seq()), 0);
    CHECK_EQ(int(cp->slot()), 2);

    // Move focus across the 3 slices (clamped 0..2)
    press(ui, Button::Minus);
    CHECK_EQ(int(cp->slot()), 1);
    press(ui, Button::Minus);
    CHECK_EQ(int(cp->slot()), 0);
    press(ui, Button::Minus);
    CHECK_EQ(int(cp->slot()), 0);
    press(ui, Button::Plus);
    press(ui, Button::Plus);
    CHECK_EQ(int(cp->slot()), 2);
    press(ui, Button::Plus);
    CHECK_EQ(int(cp->slot()), 2);

    // OK on Sink opens Picker -> OK picks the 100W sink -> auto-evaluates into Result (capped to 60W by Plain 3A cable!)
    press(ui, Button::Ok);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Pick));
    press(ui, Button::Ok);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Result));
    CHECK_EQ(int(cp->sink_seq()), int(s_seq));
    CHECK_EQ(cp->result().outcome.mv, 20000u);
    CHECK_EQ(cp->result().outcome.ma, 3000u);
    CHECK_EQ(int(cp->result().outcome.limiter), int(twin::Limiter::Cable));

    // BACK from Result returns to Setup (does NOT exit Compat)
    press(ui, Button::Back);
    CHECK_EQ(ui.menu() == Menu::Compat, true);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Setup));

    // Switch Cable to built-in 5A 20V (index 1) -> auto-evaluates into Result at full 100W!
    press(ui, Button::Minus);  // slot 2 -> 1 (Cable)
    CHECK_EQ(int(cp->slot()), 1);
    press(ui, Button::Ok);     // open Cable picker
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Pick));
    press(ui, Button::Plus);   // Plain 3A -> 5A 20V
    press(ui, Button::Ok);     // select -> auto-evaluate into Result
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Result));
    CHECK_EQ(int(cp->cable_builtin()), 1);
    CHECK_EQ(cp->result().outcome.mv, 20000u);
    CHECK_EQ(cp->result().outcome.ma, 5000u);
    CHECK_EQ(int(cp->result().outcome.limiter), int(twin::Limiter::None));

    // BACK -> Setup -> BACK -> exits Compat
    press(ui, Button::Back);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Setup));
    press(ui, Button::Back);
    CHECK_EQ(ui.menu_depth(), 0u);
}

void test_direct_to_result_when_all_prefilled() {
    g_stub = StubState();
    stub_cards_reset();
    stub_twin_reset();
    Ui &ui = fresh_ui();

    const uint16_t c_no = save_charger_card("Cuktech 65W", 0x2717u, 0x5011u, 65,
                                            {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x00064145u});
    const uint8_t s_seq = save_sink_twin("Phone 65W", 0x18D1u, 0x4EE7u, {0x3601912Cu, 0x00064145u});
    const uint16_t cab_seq = save_5a_cable("Anker 5A");

    // Live port matches both charger card and saved sink!
    g_stub.caps.valid = true;
    g_stub.caps.spec_rev = 2;
    for (uint32_t w : {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x00064145u})
        g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(w);
    g_stub.vdm.identity.valid = true;
    g_stub.vdm.identity.vid = 0x2717u;
    g_stub.vdm.identity.pid = 0x5011u;
    g_stub.ext.caps_ext.valid = true;
    g_stub.ext.caps_ext.pdp_w = 65;
    g_stub.sink_vdm.identity.valid = true;
    g_stub.sink_vdm.identity.vid = 0x18D1u;
    g_stub.sink_vdm.identity.pid = 0x4EE7u;

    // Open from Cable -> Source and Sink pre-fill from live port -> lands directly on Result!
    CHECK_EQ(ui.open_compat(Ui::CompatSeed::cable(cab_seq), g_t += 50), true);
    ui.tick(g_t += 20);
    auto *cp = ui.compat_page();
    CHECK_EQ(cp != nullptr, true);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Result));
    CHECK_EQ(int(cp->source_no()), int(c_no));
    CHECK_EQ(int(cp->cable_seq()), int(cab_seq));
    CHECK_EQ(int(cp->sink_seq()), int(s_seq));
    CHECK_EQ(cp->result().outcome.mv, 20000u);
}

void test_missing_pd_list_fallback() {
    g_stub = StubState();
    stub_cards_reset();
    stub_twin_reset();
    Ui &ui = fresh_ui();

    // Charger card saved with NO ListTag PDOs and no matching live caps
    const uint16_t c_no = save_charger_card("Legacy 18W", 0x1234u, 0x0001u, 18, {});
    const uint8_t s_seq = save_sink_twin("Pixel 9", 0x18D1u, 0x4EE7u, {0x3601912Cu, 0x0002D12Cu});

    CHECK_EQ(ui.open_compat(Ui::CompatSeed::source(c_no), g_t += 50), true);
    ui.tick(g_t += 20);
    auto *cp = ui.compat_page();
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Setup));
    // Pick the sink -> tries to evaluate -> lands on NoCaps cleanly
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::NoCaps));
    CHECK_EQ(int(cp->sink_seq()), int(s_seq));
    // BACK returns to Setup
    press(ui, Button::Back);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Setup));
}

void test_library_entry_points_and_rotations() {
    g_stub = StubState();
    stub_cards_reset();
    stub_twin_reset();
    Ui &ui = fresh_ui();

    const uint16_t c_no = save_charger_card("Anker 65W", 0x291Au, 0x3365u, 65,
                                            {0x0A01912Cu, 0x0002D12Cu, 0x00064145u});
    const uint8_t s_seq = save_sink_twin("Phone", 0x18D1u, 0x4EE7u, {0x3601912Cu, 0x00064145u});
    const uint16_t cab_seq = save_5a_cable("5A Cable");

    // 1. CardsPage Detail -> Mode::Compat -> OK -> Menu::Compat
    CHECK_EQ(ui.push_menu(Menu::Cards, g_t += 50), true);
    ui.tick(g_t += 20);
    press(ui, Button::Ok);  // Detail
    auto *cards = ui.cards_page();
    CHECK_EQ(cards != nullptr, true);
    for (int i = 0; i < 40 && cards->mode() != CardsPage::Mode::Compat; ++i) press(ui, Button::Plus);
    CHECK_EQ(int(cards->mode()), int(CardsPage::Mode::Compat));
    rotations(ui, "cards_compat");
    const std::vector<uint16_t> stop = panel();
    press(ui, Button::Ok);
    CHECK_EQ(ui.menu() == Menu::Compat, true);
    CHECK_EQ(int(ui.compat_page()->source_no()), int(c_no));
    press(ui, Button::Back);  // exits Compat back to Cards
    CHECK_EQ(ui.menu() == Menu::Cards, true);
    settle(ui);
    CHECK_EQ(panel() == stop, true);   // Compat took the shared RowList: the stop's row is its own again
    press(ui, Button::Back);  // Compat -> Detail
    press(ui, Button::Back);  // Detail -> List
    press(ui, Button::Back);  // pop Cards

    // 2. EmarkerPage Detail -> Actions -> Compat -> OK -> Menu::Compat
    CHECK_EQ(ui.push_menu(Menu::Emarker, g_t += 50), true);
    ui.tick(g_t += 20);
    press(ui, Button::Ok);  // Detail
    rotations(ui, "cable_detail");
    press(ui, Button::Ok);  // Actions, on Compat
    rotations(ui, "cable_actions");
    const std::vector<uint16_t> acts = panel();
    press(ui, Button::Ok);  // opens Compat
    CHECK_EQ(ui.menu() == Menu::Compat, true);
    CHECK_EQ(int(ui.compat_page()->cable_seq()), int(cab_seq));
    press(ui, Button::Back);
    CHECK_EQ(ui.menu() == Menu::Emarker, true);
    settle(ui);
    CHECK_EQ(panel() == acts, true);   // the action list again, not Compat's rows
    press(ui, Button::Back);  // Actions -> Detail
    press(ui, Button::Back);  // Detail -> List
    press(ui, Button::Back);  // pop Emarker

    // 3. TwinPage Detail -> kActCompat -> OK -> Menu::Compat
    CHECK_EQ(ui.push_menu(Menu::Twin, g_t += 50), true);
    ui.tick(g_t += 20);
    press(ui, Button::Ok);  // Detail (opens on kActProve = 1)
    press(ui, Button::Plus);  // kActCompat = 2
    CHECK_EQ(ui.twin_page().action(), TwinPage::kActCompat);
    press(ui, Button::Ok);  // opens Compat
    CHECK_EQ(ui.menu() == Menu::Compat, true);
    CHECK_EQ(int(ui.compat_page()->sink_seq()), int(s_seq));

    // 4. Portrait + Landscape rendering (all 4 rotations) across Setup, Pick, Result (truncation checked by test_report)
    rotations(ui, "setup");
    // Pick Source -> auto-transition to Result -> render in all 4 rotations
    press(ui, Button::Ok);  // Source picker
    rotations(ui, "pick");
    press(ui, Button::Ok);  // picks charger -> Result
    CHECK_EQ(int(ui.compat_page()->view()), int(CompatPage::View::Result));
    rotations(ui, "result");
    press(ui, Button::Back);  // Setup
    while (ui.compat_page()->slot() != 1) press(ui, ui.compat_page()->slot() < 1 ? Button::Plus : Button::Minus);
    press(ui, Button::Ok);    // Cable picker: the three built-ins, then the saved cable
    rotations(ui, "pick_cable");
    press(ui, Button::Back);
    press(ui, Button::Plus);
    press(ui, Button::Ok);    // Sink picker
    CHECK_EQ(int(ui.compat_page()->view()), int(CompatPage::View::Pick));
    rotations(ui, "pick_sink");
}

// The Result view's worst-case strings, in the four rotations: a PPS pick with two-decimal volts and amps, a 3 A cable capping
// the 3.25 A offers (the "Cable" tail beside the longest row), and an EPR list with an AVS row.
// Returns the offers the cable caps or blocks.
int result_of(Ui &ui, uint16_t c_no, uint8_t s_seq, const char *what, int cable = 0) {
    CHECK_EQ(ui.open_compat(Ui::CompatSeed::source(c_no), g_t += 50), true);
    settle(ui);
    auto *cp = ui.compat_page();
    if (cable) {                                   // a built-in cable other than Plain 3A
        while (cp->slot() != 1) press(ui, cp->slot() < 1 ? Button::Plus : Button::Minus);
        press(ui, Button::Ok);
        for (int i = 0; i < cable; i++) press(ui, Button::Plus);
        press(ui, Button::Ok);
        CHECK_EQ(int(cp->cable_builtin()), cable);
    }
    if (cp->view() == CompatPage::View::Setup) {   // pick the sink
        while (cp->slot() < 2) press(ui, Button::Plus);
        press(ui, Button::Ok);
        for (int i = 0; i < 8 && cp->sink_seq() != s_seq; i++) {
            press(ui, Button::Ok);
            if (cp->sink_seq() == s_seq) break;
            press(ui, Button::Back);
            while (cp->slot() < 2) press(ui, Button::Plus);
            press(ui, Button::Ok);
            for (int k = 0; k <= i; k++) press(ui, Button::Plus);
        }
    }
    CHECK_EQ(int(cp->sink_seq()), int(s_seq));
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Result));
    rotations(ui, what);
    for (int k = 0; k < 4; k++) g_walk_px[k] = 0;
    for (int i = 0; i < cp->result().n_rows; i++) press(ui, Button::Minus);   // to the top (the focus opens on the pick)
    for (int i = 0; i < cp->result().n_rows; i++) {   // every row's note opens in turn
        if (i) press(ui, Button::Plus);
        settle(ui);
        char name[48];
        std::snprintf(name, sizeof name, "%s_row%d", what, i);
        dump(name, 0);
        for (int k = 0; k < 4; k++) g_walk_px[k] = std::max(g_walk_px[k], kind_px(k));
    }
    int capped = 0;
    for (int i = 0; i < cp->result().n_rows; i++) capped += cp->result().rows[i].verdict == compat::PdoVerdict::CableCaps;
    while (ui.menu_depth() > 0) press(ui, Button::Back);
    return capped;
}

void test_result_worst_case_strings() {
    g_stub = StubState();
    stub_cards_reset();
    stub_twin_reset();
    Ui &ui = fresh_ui();
    // 65 W PPS charger: 5/9/15 V 3 A, 20 V 3.25 A, PPS 3.3-21 V 3.25 A
    const uint16_t pps65 = save_charger_card("TOPADRE 65W", 0x1234u, 0x0065u, 65,
                                             {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x00064145u, 0xC1A42141u});
    // 140 W EPR charger: 5/9/15 V 3 A, 20 V 5 A, PPS 3.3-21 V 5 A, 28 V 5 A, AVS 15-28 V 140 W
    const uint16_t epr140 = save_charger_card("Baseus 140W", 0x2B01u, 0x0140u, 140,
                                              {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x000641F4u, 0xC1A42164u, 0x0008C1F4u, 0xD230968Cu});
    const uint8_t pps_sink = save_sink_twin("Phone PPS", 0x18D1u, 0x4EE8u, {0x3601912Cu, 0xC0DC212Du});   // 5 V 3 A, PPS 3.3-11 V 2.25 A
    const uint8_t w65_sink = save_sink_twin("Laptop 65W", 0x17EFu, 0x6090u, {0x3601912Cu, 0x00064145u});
    // PPS 3.3-20.9 V 4.95 A and 28 V 5 A: the longest pick digits, and offers a 3 A cable caps or blocks
    const uint8_t big_sink = save_sink_twin("Laptop 140W", 0x17EFu, 0x6091u, {0x3601912Cu, 0x0008C1F4u, 0xC1A22163u});
    // Kind badges: one coloured box per used offer, grey on an unused one, the same pixels in every rotation.
    constexpr int kBox = kit::kBadgeW * kit::kBadgeH;
    result_of(ui, pps65, pps_sink, "pps_pick");          // PD 5 V Ok + PPS picked (row and Pick line); 9/15/20 V unused
    const int pps_picked = g_badge_px[0][1];
    CHECK_EQ(pps_picked > kBox && pps_picked <= 2 * kBox, true);
    CHECK_EQ(g_badge_px[0][0] > kBox / 2 && g_badge_px[0][0] <= kBox, true);
    CHECK_EQ(g_badge_px[0][2] + g_badge_px[0][3], 0);
    for (int rot = 1; rot < 4; rot++)
        for (int k = 0; k < 4; k++) CHECK_EQ(g_badge_px[rot][k], g_badge_px[0][k]);
    result_of(ui, pps65, w65_sink, "cable_caps");        // a fixed-only sink: the PPS offer is unused, its badge grey
    CHECK_EQ(g_badge_px[0][1], 0);
    result_of(ui, epr140, w65_sink, "epr_avs");
    CHECK_EQ(g_walk_px[2] + g_walk_px[3], 0);            // AVS and 28 V unused by a 65 W sink: grey on every scroll position
    CHECK_EQ(result_of(ui, epr140, big_sink, "epr_3a_cable") > 0, true);    // "Cable caps it" / "Cable blocks it" notes open in the walk
    CHECK_EQ(g_walk_px[3] > kBox / 2 && g_walk_px[3] <= kBox, true);   // 28 V blocked by the cable, not unused: its badge keeps the colour
    CHECK_EQ(result_of(ui, epr140, big_sink, "epr_5a_cable", 2), 0);
    CHECK_EQ(g_walk_px[3] > kBox / 2 && g_walk_px[3] <= kBox, true);   // 28 V usable: one EPR badge
    CHECK_EQ(g_walk_px[2], 0);                           // the AVS offer stays unused
    // A sink that also takes 20 V 5 A fixed: on a 3 A cable an offer is capped, its note names the amps
    const uint8_t cap_sink = save_sink_twin("Laptop 100W", 0x17EFu, 0x6092u, {0x3601912Cu, 0x000641F4u, 0xC1A22163u});
    CHECK_EQ(result_of(ui, epr140, cap_sink, "caps_note") > 0, true);
}

// The picker reads a row's name and watts from flash once, in update(), never inside the RowList paint: an idle repaint reads
// nothing and a key reads at most the row it scrolls in (HW: 8 card decodes per repaint stalled the loop past the long press).
unsigned picker_reads() { return k2_stub_card_gets + k2_stub_lib_gets + k2_stub_twin_gets; }

void picker_bounded(Ui &ui, uint8_t slot, int n_rows) {
    CompatPage *cp = ui.compat_page();
    if (cp->view() != CompatPage::View::Setup) press(ui, Button::Back);
    while (cp->slot() != slot) press(ui, cp->slot() < slot ? Button::Plus : Button::Minus);
    press(ui, Button::Ok);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Pick));
    for (int i = 0; i < n_rows; i++) press(ui, Button::Minus);   // the top row
    settle(ui);
    unsigned before = picker_reads();
    for (int i = 0; i < 10; i++) ui.tick(g_t += 20);
    CHECK_EQ(int(picker_reads() - before), 0);                     // an idle repaint reads nothing
    for (int i = 1; i < kit::kWindowRows; i++) {               // the cursor moves inside the window: nothing new to read
        before = picker_reads();
        press(ui, Button::Plus);
        CHECK_EQ(int(picker_reads() - before), 0);
    }
    for (int i = kit::kWindowRows; i < n_rows; i++) {          // each step scrolls one row in: at most that row is read
        before = picker_reads();
        press(ui, Button::Plus);
        settle(ui);
        CHECK_COND(picker_reads() - before <= 1u);
    }
    CHECK_EQ(cp->list_state().offset, n_rows - cp->list_state().visible);   // scrolled to the last row
    rotations(ui, slot == 0 ? "pick_many" : slot == 1 ? "pick_many_cable" : "pick_many_sink");
    press(ui, Button::Back);
}

void test_picker_reads_bounded() {
    g_stub = StubState();
    stub_cards_reset();
    stub_twin_reset();
    Ui &ui = fresh_ui();
    uint16_t first = 0;
    for (uint16_t i = 0; i < 12; i++) {
        char name[16];
        std::snprintf(name, sizeof name, "Brick %u", unsigned(i));
        const uint16_t no = save_charger_card(name, 0x291Au, uint16_t(0x3300u + i), uint16_t(30 + 5 * i),
                                              {0x0A019000u + i, 0x0002D12Cu});
        if (i == 0) first = no;
    }
    std::array<uint32_t, 5> vdos = {0xFF008041u, 0x18002E98u, 0x00000000u, 0x00010000u, 0x11082442u};
    for (uint16_t i = 0; i < 12; i++) {
        emlib::Entry e{};
        e.seq = uint16_t(40 + i);
        e.rec = emrec::make(vdos, 2);
        std::snprintf(e.name.data(), e.name.size(), "Cable %u", unsigned(i));
        g_stub.lib.push_back(e);
    }
    for (uint16_t i = 0; i < 11; i++) {
        char name[16];
        std::snprintf(name, sizeof name, "Phone %u", unsigned(i));
        save_sink_twin(name, 0x18D1u, uint16_t(0x4E00u + i), {0x3601912Cu, 0x00064145u});
    }
    CHECK_EQ(ui.open_compat(Ui::CompatSeed::source(first), g_t += 50), true);
    ui.tick(g_t += 20);
    picker_bounded(ui, 0, 12);
    picker_bounded(ui, 1, 15);   // three built-ins, then the twelve saved cables
    picker_bounded(ui, 2, 11);
}

}  // namespace

int main() {
    std::printf("sizeof(CompatPage) = %zu B\n", sizeof(CompatPage));
    test_setup_picker_and_auto_result();
    test_direct_to_result_when_all_prefilled();
    test_missing_pd_list_fallback();
    test_library_entry_points_and_rotations();
    test_result_worst_case_strings();
    test_picker_reads_bounded();
    return test_report("test_ui_compat");
}
