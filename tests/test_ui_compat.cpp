// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host UI tests for CompatPage: 3-slice Stack Setup (no CHECK button), Picker, auto-transition to Result
// when all 3 slots are filled, direct-to-Result on live-port pre-fill, BACK flow, missing-PD-list fallback,
// Library Detail entry points (Cards / Emarker / Twin), and portrait + landscape rendering with zero truncation.
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>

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
    press(ui, Button::Ok);
    CHECK_EQ(ui.menu() == Menu::Compat, true);
    CHECK_EQ(int(ui.compat_page()->source_no()), int(c_no));
    press(ui, Button::Back);  // exits Compat back to Cards
    CHECK_EQ(ui.menu() == Menu::Cards, true);
    press(ui, Button::Back);  // Compat -> Detail
    press(ui, Button::Back);  // Detail -> List
    press(ui, Button::Back);  // pop Cards

    // 2. EmarkerPage Detail -> act 0 (Compat) -> OK -> Menu::Compat
    CHECK_EQ(ui.push_menu(Menu::Emarker, g_t += 50), true);
    ui.tick(g_t += 20);
    press(ui, Button::Ok);  // Detail (act = 0 = Compat)
    press(ui, Button::Ok);  // opens Compat
    CHECK_EQ(ui.menu() == Menu::Compat, true);
    CHECK_EQ(int(ui.compat_page()->cable_seq()), int(cab_seq));
    press(ui, Button::Back);
    CHECK_EQ(ui.menu() == Menu::Emarker, true);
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
    for (uint8_t rot = 0; rot < 4; ++rot) {
        ui.set_rotation(rot, g_t += 50);
        ui.tick(g_t += 20);
    }
    // Pick Source -> auto-transition to Result -> render in all 4 rotations
    press(ui, Button::Ok);  // Source picker
    for (uint8_t rot = 0; rot < 4; ++rot) {
        ui.set_rotation(rot, g_t += 50);
        ui.tick(g_t += 20);
    }
    press(ui, Button::Ok);  // picks charger -> Result
    CHECK_EQ(int(ui.compat_page()->view()), int(CompatPage::View::Result));
    for (uint8_t rot = 0; rot < 4; ++rot) {
        ui.set_rotation(rot, g_t += 50);
        ui.tick(g_t += 20);
    }
}

}  // namespace

int main() {
    std::printf("sizeof(CompatPage) = %zu B\n", sizeof(CompatPage));
    test_setup_picker_and_auto_result();
    test_direct_to_result_when_all_prefilled();
    test_missing_pd_list_fallback();
    test_library_entry_points_and_rotations();
    return test_report("test_ui_compat");
}
