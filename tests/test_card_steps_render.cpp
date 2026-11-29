// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Render verification for card per-step ResultGrid: proves that decoded stored steps + build_grid_row
// render pixel-identically to ChargerTestPage's Results grid, and verifies CardsPage Detail + Group modes.
#include "test_util.h"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "card_steps_fixture.h"
#include "k2/chargertest/report_card.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/chargertest/result_layout.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/result_grid_row.hpp"
#include "k2/ui/ui.hpp"
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace k2;
namespace ct = charger_test;

static void settle(Ui& ui, uint32_t& t) {
    ui.tick(t); t += 200; ui.tick(t); t += 200;
    for (int more = 0; more < 60 && ui.painting(); ++more) { ui.tick(t); t += 20; }
}

static ct::Evidence evidence() {
    ct::Evidence ev;
    ev.wire_rev = 3; ev.num_pdos = 6; ev.flags = ct::PpsOffer; ev.cable_mv = 50000; ev.cable_ma = 5000;
    return ev;
}

struct GridCtx {
    result_layout::CompactGrid layout{};
    std::array<result_layout::CompactLine, result_layout::kMaxLines> lines{};
    size_t line_n = 0;
    std::span<const ct::Step> steps;
    GridRowBuf buf{};
    int selection = 0;
};

static void row_fn(void* self, int index, kit::ResultRowSpec& out) {
    GridCtx& g = *static_cast<GridCtx*>(self);
    const GridRowArgs ga{g.layout,
                         std::span<const result_layout::CompactLine>(g.lines.data(), g.line_n),
                         g.steps,
                         {},
                         false,
                         true,
                         -1,
                         g.selection};
    build_grid_row(ga, index, g.buf, out);
}

static std::vector<uint16_t> render_grid_pixels(std::span<const ct::Step> steps, int sel) {
    std::memset(g_panel, 0, sizeof(g_panel));
    GridCtx g;
    g.steps = steps;
    g.selection = sel;
    g.line_n = result_layout::build_compact(g.layout, result_layout::kGridMetrics, g.lines, steps);
    kit::ResultGrid grid;
    const Surface s{0, 0, 224, 240};
    grid.init(s, 0, 180, &row_fn, &g);
    grid.set_count(int(g.line_n));
    grid.show(sel);
    grid.draw();
    return std::vector<uint16_t>(g_panel, g_panel + 224 * 180);
}

int main() {
    const auto steps = stepsfx::example_100w();

    // 1. Store -> decode -> ResultGrid pixel-identical to original run steps across scroll positions.
    g_stub = {};
    stub_cards_reset();
    report_card::Card c = report_card::build(steps, evidence(), {}, {.fp = 0x6B8A1F3C, .vid = 0x2B01, .pid = 0x0001, .pdp_w = 100},
                                             {.fw = 0x0FCB3128, .boots = 41, .uptime_s = 905}, ct::State::Done, ct::Reason::None);
    std::strcpy(c.name, "Example 100W");
    report_card::Card prev;
    bool had = false;
    CHECK_EQ(int(report_card::hw::put(c, prev, had, {}, steps)), int(report_card::Err::Ok));

    std::array<ct::Step, ct::kMaxSteps> decoded{};
    const size_t dec_n = report_card::hw::steps(c.card_no, decoded);
    CHECK_EQ(dec_n, steps.size());

    for (int sel : {0, 2, 5}) {
        const auto px_run = render_grid_pixels(steps, sel);
        const auto px_card = render_grid_pixels(std::span<const ct::Step>(decoded.data(), dec_n), sel);
        CHECK_EQ(px_run == px_card, true);
    }

    // 2. CardsPage opens the card cleanly; OK on a row raises its toast over the card head, and the frame after the toast is the
    //    frame before it (the band under the pill repaints whole), in rot 0, 1 and 3.
    for (uint8_t rot : {uint8_t(0), uint8_t(1), uint8_t(3)}) {
        static Ui ui;
        uint32_t t = 1000;
        ui.init(t); ui.set_rotation(rot, t); settle(ui, t);
        ui.goto_page(uint8_t(Page::Lines), t); settle(ui, t);
        ui.push_menu(Menu::Cards, t); settle(ui, t);
        ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100; settle(ui, t);   // Mode::Detail
        ui.on_button(Button::Plus, ButtonEvent::Short, t); t += 100; settle(ui, t);
        const std::vector<uint16_t> before(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT);
        ui.on_button(Button::Ok, ButtonEvent::Short, t);
        CHECK_EQ(ui.context().toast.len > 0 && ui.context().toast.top, true);
        CHECK_EQ(int(ui.cards_page()->mode()), int(CardsPage::Mode::Detail));
        for (int i = 0; i < 80; ++i) { t += 100; ui.tick(t); }   // the toast runs out
        settle(ui, t);
        CHECK_EQ(ui.context().toast.active(t), false);
        const std::vector<uint16_t> after(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT);
        CHECK_EQ(after == before, true);
    }
    // 3. OK on every row of a card with stored steps raises a toast (facts, folded "No reply" rows, NOTES included).
    {
        static Ui ui;
        uint32_t t = 1000;
        ui.init(t); settle(ui, t);
        ui.goto_page(uint8_t(Page::Lines), t); settle(ui, t);
        ui.push_menu(Menu::Cards, t); settle(ui, t);
        ui.on_button(Button::Ok, ButtonEvent::Short, t); t += 100; settle(ui, t);   // Mode::Detail, the head row
        int rows = 0;
        for (; rows < 60 && ui.cards_page()->mode() == CardsPage::Mode::Detail; ++rows) {
            ui.on_button(Button::Ok, ButtonEvent::Short, t);
            CHECK_EQ(ui.context().toast.len > 0, true);
            std::printf("row %d: %.*s\n", rows, int(ui.context().toast.len), ui.context().toast.text);
            for (int i = 0; i < 80; ++i) { t += 100; ui.tick(t); }
            settle(ui, t);
            ui.on_button(Button::Plus, ButtonEvent::Short, t); t += 100; settle(ui, t);
        }
        CHECK_EQ(rows > 8, true);
    }
    stub_cards_reset();
    return test_report("card_steps_render");
}
