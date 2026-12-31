// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host UI tests for CompatPage: the one page (item rows over the offers) and its picker, the live-port pre-fill, one BACK to
// leave, a charger without a saved PD list, Library entry points (Cards / Emarker / Twin), and portrait + landscape rendering with zero truncation.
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
#include "tier.hpp"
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
    char path[4096];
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
    for (uint8_t rot = 0; rot < ::rotations(); ++rot) {
        ui.set_rotation(rot, g_t += 50);
        settle(ui);
        dump(what, rot);
        for (int k = 0; k < 4; k++) g_badge_px[rot][k] = kind_px(k);
    }
    ui.set_rotation(0, g_t += 50);
    settle(ui);
}

uint16_t save_charger_card(const char *name, uint16_t vid, uint16_t pid, uint16_t pdp_w,
                           std::initializer_list<uint32_t> pdos, bool name_auto = false) {
    report_card::Card c{};
    c.id.vid = vid;
    c.id.pid = pid;
    c.id.pdp_w = pdp_w;
    c.id.sid = report_card::stable_id(vid, pid, 0, false);
    c.id.fp = (uint32_t(vid) << 16) | pid;
    report_card::set_name(c, name);
    c.name_auto = name_auto;   // an auto name prints with its " N<no>"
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

using Need = CompatPage::Need;
void to_row(Ui &ui, int row) {
    CompatPage *cp = ui.compat_page();
    for (int i = 0; i < 40 && cp->row() != row; i++) press(ui, cp->row() < row ? Button::Plus : Button::Minus);
    CHECK_EQ(cp->row(), row);
}

void test_items_picker_and_verdict() {
    g_stub = StubState();
    stub_cards_reset();
    stub_twin_reset();
    Ui &ui = fresh_ui();

    // 100W 5A charger (5/9/15/20V 5A) + 100W sink (5V 3A, 20V 5A)
    const uint16_t c_no = save_charger_card("Anker 100W", 0x291Au, 0x3366u, 100,
                                            {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x000641F4u});
    const uint8_t s_seq = save_sink_twin("Laptop 100W", 0x17EFu, 0x608Du, {0x3601912Cu, 0x000641F4u});

    // Open seeded with Source only (no live sink): the band asks for a sink, the cursor is on its row
    CHECK_EQ(ui.open_compat(Ui::CompatSeed::source(c_no), g_t += 50), true);
    ui.tick(g_t += 20);
    CHECK_EQ(ui.menu() == Menu::Compat, true);
    auto *cp = ui.compat_page();
    CHECK_EQ(cp != nullptr, true);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Result));
    CHECK_EQ(int(cp->need()), int(Need::Sink));
    CHECK_EQ(int(cp->source_no()), int(c_no));
    CHECK_EQ(int(cp->sink_seq()), 0);
    CHECK_EQ(cp->row(), 2);
    CHECK_EQ(int(cp->result().n_rows), 0);
    rotations(ui, "no_sink");

    // The three item rows; no offers yet, so the cursor stops at Sink
    to_row(ui, 0);
    press(ui, Button::Minus);
    CHECK_EQ(cp->row(), 0);
    to_row(ui, 2);
    press(ui, Button::Plus);
    CHECK_EQ(cp->row(), 2);

    // OK on Sink opens the picker, OK picks the 100 W sink: the verdict (60 W by the plain 3 A cable), the cursor on the picked offer
    press(ui, Button::Ok);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Pick));
    press(ui, Button::Ok);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Result));
    CHECK_EQ(int(cp->need()), int(Need::None));
    CHECK_EQ(int(cp->sink_seq()), int(s_seq));
    CHECK_EQ(cp->result().outcome.mv, 20000u);
    CHECK_EQ(cp->result().outcome.ma, 3000u);
    CHECK_EQ(int(cp->result().outcome.limiter), int(twin::Limiter::Cable));
    CHECK_EQ(cp->row(), CompatPage::kItems + 3);
    press(ui, Button::Ok);     // an offer: OK does nothing
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Result));

    // Another cable (the 5 A 20 V built-in): full 100 W at once, the cursor stays on the Cable row for the next try
    to_row(ui, 1);
    press(ui, Button::Ok);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Pick));
    press(ui, Button::Back);   // Back in the picker changes nothing and returns to the row
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Result));
    CHECK_EQ(cp->row(), 1);
    CHECK_EQ(cp->result().outcome.ma, 3000u);
    press(ui, Button::Ok);
    press(ui, Button::Plus);   // Plain 3A -> 5A 20V
    press(ui, Button::Ok);
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Result));
    CHECK_EQ(int(cp->cable_builtin()), 1);
    CHECK_EQ(cp->row(), 1);
    CHECK_EQ(cp->result().outcome.mv, 20000u);
    CHECK_EQ(cp->result().outcome.ma, 5000u);
    CHECK_EQ(int(cp->result().outcome.limiter), int(twin::Limiter::None));
    rotations(ui, "swapped_cable");

    press(ui, Button::Back);   // one Back leaves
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
    rotations(ui, "result_live");
    to_row(ui, 1);             // the saved 5 A EPR cable: its rating is the note
    rotations(ui, "result_live_cable");
    {   // no sniffed sink: the identity "Ask device" read is the sink's only with a sink side, a charger alone answers it too
        g_stub.sink_vdm = {};
        g_stub.ident_identity.valid = true;
        g_stub.ident_identity.vid = 0x18D1u;
        g_stub.ident_identity.pid = 0x4EE7u;
        g_stub.ident.state = pd::IdState::Done;
        for (const bool sink : {false, true}) {
            g_stub.ident.dual_role = sink ? pd::kIdDrpToggle : 0;
            Ui &again = fresh_ui();
            CHECK_EQ(again.open_compat(Ui::CompatSeed::cable(cab_seq), g_t += 50), true);
            again.tick(g_t += 20);
            CHECK_EQ(int(again.compat_page()->sink_seq()), sink ? int(s_seq) : 0);
        }
    }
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
    // No offer list saved for the charger: its row says so, the band says what to do, the cursor is on it, sink or no sink
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Result));
    CHECK_EQ(int(cp->need()), int(Need::List));
    CHECK_EQ(cp->row(), 0);
    rotations(ui, "no_list");
    to_row(ui, 2);
    press(ui, Button::Ok);
    press(ui, Button::Ok);
    CHECK_EQ(int(cp->sink_seq()), int(s_seq));
    CHECK_EQ(int(cp->need()), int(Need::List));
    CHECK_EQ(cp->row(), 0);
    CHECK_EQ(int(cp->result().n_rows), 0);
    rotations(ui, "no_list_sink");
    // A charger with a list answers at once
    save_charger_card("Anker 65W", 0x291Au, 0x3365u, 65, {0x0A01912Cu, 0x0002D12Cu, 0x00064145u});
    for (int row = 0; row < 2 && cp->need() == Need::List; row++) {   // two cards: the one without a list is one of the rows
        press(ui, Button::Ok);
        press(ui, row == 0 ? Button::Minus : Button::Plus);
        press(ui, Button::Ok);
    }
    CHECK_EQ(int(cp->need()), int(Need::None));
    CHECK_COND(cp->source_no() != c_no);
    CHECK_COND(cp->row() >= CompatPage::kItems);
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

    // 2. The cable's page opens on its Compat row -> OK -> Menu::Compat
    CHECK_EQ(ui.push_menu(Menu::Emarker, g_t += 50), true);
    ui.tick(g_t += 20);
    press(ui, Button::Ok);  // the cable's page, on Compat
    rotations(ui, "cable_page");
    const std::vector<uint16_t> acts = panel();
    press(ui, Button::Ok);  // opens Compat
    CHECK_EQ(ui.menu() == Menu::Compat, true);
    CHECK_EQ(int(ui.compat_page()->cable_seq()), int(cab_seq));
    press(ui, Button::Back);
    CHECK_EQ(ui.menu() == Menu::Emarker, true);
    settle(ui);
    CHECK_EQ(panel() == acts, true);   // the cable's rows again, not Compat's
    press(ui, Button::Plus);  // Delete cable
    press(ui, Button::Ok);    // armed
    rotations(ui, "cable_page_armed");
    press(ui, Button::Back);  // disarmed
    press(ui, Button::Back);  // the list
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

    // 4. All rotations across the empty source, the pickers and the verdict (truncation checked by test_report)
    CHECK_EQ(ui.compat_page()->row(), 0);
    rotations(ui, "no_source");
    press(ui, Button::Ok);  // Source picker
    rotations(ui, "pick");
    press(ui, Button::Ok);  // picks charger -> the verdict
    CHECK_EQ(int(ui.compat_page()->need()), int(Need::None));
    rotations(ui, "result");
    to_row(ui, 1);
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
        to_row(ui, 1);
        press(ui, Button::Ok);
        for (int i = 0; i < cable; i++) press(ui, Button::Plus);
        press(ui, Button::Ok);
        CHECK_EQ(int(cp->cable_builtin()), cable);
    }
    if (cp->need() == Need::Sink) {   // pick the sink
        to_row(ui, 2);
        press(ui, Button::Ok);
        for (int i = 0; i < 8 && cp->sink_seq() != s_seq; i++) {
            press(ui, Button::Ok);
            if (cp->sink_seq() == s_seq) break;
            to_row(ui, 2);
            press(ui, Button::Ok);
            for (int k = 0; k <= i; k++) press(ui, Button::Plus);
        }
    }
    CHECK_EQ(int(cp->sink_seq()), int(s_seq));
    CHECK_EQ(int(cp->view()), int(CompatPage::View::Result));
    rotations(ui, what);
    for (int k = 0; k < 4; k++) g_walk_px[k] = 0;
    to_row(ui, 0);   // the focus opened on the pick
    for (int i = 0; i < CompatPage::kItems + cp->result().n_rows; i++) {   // every row in turn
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
    // No kind badges on Compat (2026-12-04): the kind is the row's first word, in every rotation and every scroll position.
    auto no_badges = [] {
        int n = 0;
        for (int rot = 0; rot < ::rotations(); rot++) for (int k = 0; k < 4; k++) n += g_badge_px[rot][k];
        for (int k = 0; k < 4; k++) n += g_walk_px[k];
        return n;
    };
    result_of(ui, pps65, pps_sink, "pps_pick");          // PD 5 V Ok + PPS picked (row and Pick line); 9/15/20 V unused
    CHECK_EQ(no_badges(), 0);
    result_of(ui, pps65, w65_sink, "cable_caps");
    CHECK_EQ(no_badges(), 0);
    result_of(ui, epr140, w65_sink, "epr_avs");
    CHECK_EQ(no_badges(), 0);
    CHECK_EQ(result_of(ui, epr140, big_sink, "epr_3a_cable") > 0, true);    // "Cable caps it" / "Cable blocks it" notes open in the walk
    CHECK_EQ(result_of(ui, epr140, big_sink, "epr_5a_cable", 2), 0);
    CHECK_EQ(no_badges(), 0);
    // A sink that also takes 20 V 5 A fixed: on a 3 A cable an offer is capped, its note names the amps
    const uint8_t cap_sink = save_sink_twin("Laptop 100W", 0x17EFu, 0x6092u, {0x3601912Cu, 0x000641F4u, 0xC1A22163u});
    CHECK_EQ(result_of(ui, epr140, cap_sink, "caps_note") > 0, true);
}

// The picker reads a row's name and watts from flash once, in update(), never inside the RowList paint: an idle repaint reads
// nothing and a key reads at most the row it scrolls in (HW: 8 card decodes per repaint stalled the loop past the long press).
unsigned picker_reads() { return k2_stub_card_gets + k2_stub_lib_gets + k2_stub_twin_gets; }

void picker_bounded(Ui &ui, uint8_t slot, int n_rows) {
    CompatPage *cp = ui.compat_page();
    to_row(ui, slot);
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

// Render scenes the other tests do not reach: both slots empty, and a sink twin made from a sniffed Request alone (its
// row and the offers' verdicts).
void test_empty_and_request_only_scenes() {
    g_stub = StubState();
    stub_cards_reset();
    stub_twin_reset();
    Ui &ui = fresh_ui();
    const uint16_t c_no = save_charger_card("Anker 65W", 0x291Au, 0x3365u, 65,
                                            {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x00064145u, 0xC1A42141u});
    twin::Twin t{};
    t.vid = 0x18D1u;
    t.pid = 0x4EE9u;
    std::strncpy(t.name.data(), "Sniffed phone", t.name.size() - 1);
    t.rdo_pdo = 0x0002D12Cu;                        // 9 V 3 A, asked at 2 A
    t.rdo = pd::rdo_fixed(2, 2000, 2000, false);
    const auto r = storage::twin_save(t);
    CHECK_EQ(int(r.err), int(twin::Err::Ok));

    CHECK_EQ(ui.open_compat(Ui::CompatSeed{}, g_t += 50), true);
    settle(ui);
    auto *cp = ui.compat_page();
    CHECK_EQ(int(cp->need()), int(Need::Charger));
    CHECK_EQ(cp->row(), 0);
    rotations(ui, "empty");
    while (ui.menu_depth() > 0) press(ui, Button::Back);

    CHECK_EQ(ui.open_compat(Ui::CompatSeed::sink(r.seq), g_t += 50), true);
    settle(ui);
    cp = ui.compat_page();
    rotations(ui, "req_sink");
    press(ui, Button::Ok);   // Source picker
    press(ui, Button::Ok);   // picks the charger -> Result
    CHECK_EQ(int(cp->need()), int(Need::None));
    CHECK_EQ(int(cp->source_no()), int(c_no));
    rotations(ui, "result_req");
    to_row(ui, 0);
    for (int i = 0; i < CompatPage::kItems + cp->result().n_rows; i++) {
        if (i) press(ui, Button::Plus);
        settle(ui);
        char name[32];
        std::snprintf(name, sizeof name, "result_req_row%d", i);
        dump(name, 0);
    }
    while (ui.menu_depth() > 0) press(ui, Button::Back);
}

}  // namespace

// The longest names the stores hold: in a row (the page's items and the picker, font 16) a long name takes the room of the watts, and one
// past the row (23 and 24 characters) shows whole in the focused row's note.
void test_long_names_fit() {
    g_stub = StubState();
    stub_cards_reset();
    stub_twin_reset();
    Ui &ui = fresh_ui();
    const uint16_t c_no = save_charger_card("ISMARTWARE-LONG 100W", 0x1234u, 0x0065u, 100, {0x0A01912Cu, 0x0002D12Cu}, true);
    save_sink_twin("Samsung Galaxy S24 Ultra", 0x04E8u, 0x6860u, {0x3601912Cu, 0x000641F4u});
    const int cut = trunc::data_hits();
    CHECK_EQ(ui.open_compat(Ui::CompatSeed::source(c_no), g_t += 50), true);
    ui.tick(g_t += 20);
    rotations(ui, "long_name");
    CHECK_COND(trunc::data_hits() > cut);   // the row's own text is cut; the note below holds the whole name
    const auto note_ink = [&ui] {   // the focused first row's note line
        int n = 0;
        for (int y = kit::kBodyY + kit::kRowH; y < kit::kBodyY + kit::kRowH + kit::kFocusExtra; ++y)
            for (int x = 16 + kit::kTextX; x < 200; ++x) n += g_panel[y * LCD_WIDTH + x] != kFocusFill;
        return n;
    };
    press(ui, Button::Ok);
    settle(ui);
    rotations(ui, "pick_long_name");
    CHECK_EQ(note_ink() > 0, true);
    press(ui, Button::Back);
    stub_twin_reset();
    save_sink_twin("Samsung Galaxy S24 Ult", 0x04E8u, 0x6860u, {0x3601912Cu, 0x000641F4u});
    const int cut22 = trunc::data_hits();
    press(ui, Button::Ok);
    rotations(ui, "pick_22_name");
    CHECK_EQ(trunc::data_hits(), cut22);
}

int main() {
    std::printf("sizeof(CompatPage) = %zu B\n", sizeof(CompatPage));
    test_items_picker_and_verdict();
    test_direct_to_result_when_all_prefilled();
    test_missing_pd_list_fallback();
    test_library_entry_points_and_rotations();
    test_result_worst_case_strings();
    test_picker_reads_bounded();
    test_empty_and_request_only_scenes();
    test_long_names_fit();
    return test_report("test_ui_compat");
}
