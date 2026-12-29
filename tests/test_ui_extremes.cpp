// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include <cstdio>
#include <cstdlib>
#include "test_tier.hpp"
#include "test_util.h"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "k2/ui/ui.hpp"
#include "ui_nav.h"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/ui_viewport.hpp"
#include "k2/ui/capture.hpp"
#include "k2/ui/blend.hpp"
#include "k2/ui/text.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/pd/pd_source.hpp"
#include <algorithm>
#include <array>
#include <cstdint>

using namespace k2;

static void check_text(Ui &ui, int x, int y, int right, int bottom, const Font &font,
                       std::string_view text, uint16_t fg, uint16_t bg, int rows = 0, bool right_anchored = false, int dx = 0) {
    const Rect box = compute_layout(orientation_for(ui.rotation()).edge, kSlotCenters,
                                    kSlotLens, kPanelThickness).twin_content;   // every page but Home: 208 x 240 logical
    const int edge = box.x + right * box.w / 208, floor = box.y + bottom * box.h / 240;
    int px = box.x + x * box.w / 208 + dx;   // dx: a continued run sits native pixels past its head's mapped origin
    const int py = box.y + y * box.h / 240;
    if (right_anchored) {   // a tail ends on the mapped right edge; the column that owns it may start one panel column earlier
        uint16_t lut0[16], line0[240];
        make_blend_lut(fg, bg, lut0);
        const int n0 = render_row(font, text, 5, lut0, line0, 240);
        px = edge - text_width(font, text);
        if (!std::equal(line0, line0 + n0, g_panel + (py + 5) * LCD_WIDTH + px)) px--;
    }
    CHECK_EQ(px + text_width(font, text) <= edge, true);
    CHECK_EQ(py + font.height <= floor, true);
    uint16_t lut[16], line[240];
    make_blend_lut(fg, bg, lut);
    // `rows` limits the compare to the first glyph rows: at the compressed rotations the next row's hairline
    // lands on the blank last glyph row.
    for (int row = 0; row < (rows ? rows : font.height); ++row) {
        const int n = render_row(font, text, row, lut, line, 240);
        const bool same = std::equal(line, line + n, g_panel + (py + row) * LCD_WIDTH + px);
        if (!same && row == 5) {
            for (int i = 0; i < n; ++i) if (line[i] != g_panel[(py + row) * LCD_WIDTH + px + i]) {
                printf("text '%.*s' rot %u x %d got %04x expected %04x\n", int(text.size()), text.data(),
                       ui.rotation(), i, g_panel[(py + row) * LCD_WIDTH + px + i], line[i]);
                break;
            }
        }
        if (!same && row == 0 && std::getenv("XDBG") && ui.rotation() == 0) { static int k; char p[64]; std::snprintf(p, sizeof p, "/tmp/xd_%d.panel", k++); if (FILE *f = std::fopen(p, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); } printf("XDBG %s '%.*s' px %d py %d\n", p, int(text.size()), text.data(), px, py); }
        CHECK_EQ(same, true);
    }
}

static void settle(Ui &ui, uint32_t now) { while (ui.painting()) ui.tick(now); }

static void parity(Ui &ui, uint32_t now) {
    settle(ui, now);
    std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> panel;
    std::copy_n(g_panel, panel.size(), panel.begin());
    CHECK_EQ(capture_begin(ui), true);
    for (int strip = 0; strip < kCaptureStrips; ++strip) {
        const uint16_t *pixels = capture_strip(ui, strip, now);
        const bool same = std::equal(pixels, pixels + kCaptureStripPixels,
                                     panel.begin() + strip * kCaptureStripPixels);
        if (!same) printf("capture page %u rot %u strip %d\n", unsigned(ui.page()), ui.rotation(), strip);
        CHECK_EQ(same, true);
    }
    capture_end(ui, now);
}

static void check_menu_mini(Ui &ui, std::string_view text, bool volts = false) {
    // In Option B, OppRail is horizontal in rotations 1 and 3 (panel_text_dir == 0); check the telemetry text there.
    const Orientation o = orientation_for(ui.rotation());
    if (panel_is_column(opposite_edge(o.edge))) return;
    const Rect r = compute_layout(o.edge, kSlotCenters, kSlotLens, kPanelThickness).opp_rail;
    const Rect sr = opp_slot_rect(r, opposite_edge(o.edge), rail_text_dir(o.edge), volts ? 1 : 2);   // the same cells on every page
    const int16_t slot_len = sr.w;
    const int16_t slot_x = sr.x;
    // OppRail telemetry cells (slots 1..3) are centred in slot_len: spot_w (5) + text_width.
    const int tw = text_width(kLabelFont, text);
    const int a0 = (slot_len - (5 + tw)) / 2;
    const int x = slot_x + a0 + 5;
    const int y = r.y + (opposite_edge(o.edge) == PanelEdge::Top ? 1 : 3);
    uint16_t lut[16], line[240];
    make_blend_lut(kInk, kBg2, lut);
    for (int row = 0; row < kLabelFont.height; ++row) {
        const int n = render_row(kLabelFont, text, row, lut, line, 240);
        const bool same = std::equal(line, line + n, g_panel + (y + row) * LCD_WIDTH + x);
        CHECK_EQ(same, true);
    }
}

static void fixture(Ui &ui) {
    g_stub = {};
    pd::set_fake(0);
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 5000;
    g_stub.caps.valid = true;
    g_stub.caps.active_cc = 1;
    g_stub.caps.spec_rev = 2;
    g_stub.cc = 1;
    ui.init(0);
    ui.debug_link(true, 1000);
}

// Home v7 has no chrome bar (the layout fills the content area): capture parity in every rotation
// with a self-powered source, and nothing is transmitted.
static void test_home_self_power_status_bar() {
    Ui ui; fixture(ui);
    g_stub.self_powered = true;
    g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = pd::decode_pdo((100u << 10) | 300u);
    g_stub.caps.pdos[0].max_mw = 240000;
    ui.tick(1400);
    ui.set_rotation(2, 1400);   // force a real transition so the r=0 pass below starts from a full redraw
    for (uint8_t r = 0; r < rotations(); ++r) {
        ui.set_rotation(r, 1400);
        parity(ui, 1400);
    }
    CHECK_EQ(g_stub.requests + g_stub.scans + g_stub.rescans, 0);
}

// The K2 page's System rows (Diag's id opens them) at their worst: every 32-bit counter in full, in all four rotations, on
// every row as the cursor walks it (a cut fails the run). Dropped log lines are the one amber counter.
static void test_diag_counters() {
    Ui ui; fixture(ui);
    usb::stats.resets = UINT32_MAX;
    usb::stats.isrs = UINT32_MAX;
    usb::stats.log_sent = UINT32_MAX;
    usb::stats.log_dropped = UINT32_MAX;
    usb::stats.poll_gap_max = UINT32_MAX;
    g_stub.caps.rx_count = UINT32_MAX;
    ui.goto_page(kDiagPage, 1100);
    ui.tick(1300);
    CHECK_EQ(ui.page() == Page::Settings, true);
    CHECK_EQ(ui.context().keep.settings_sel, SettingsPage::kDiagRow);
    uint32_t t = 1300;
    while (ui.context().keep.settings_sel > SettingsPage::kSystemRow) ui.on_button(Button::Minus, ButtonEvent::Short, t += 50);
    for (uint8_t r = 0; r < rotations(); ++r) {
        ui.set_rotation(r, t);
        settle(ui, t);
        for (int i = 0; i < 10; i++) {   // USB link .. Model, then back up
            ui.on_button(Button::Plus, ButtonEvent::Short, t += 50);
            settle(ui, t);
        }
        for (int i = 0; i < 10; i++) ui.on_button(Button::Minus, ButtonEvent::Short, t += 50);
        settle(ui, t);
    }
    auto amber = [] { int n = 0; for (int i = 0; i < 240 * 240; i++) n += g_panel[i] == kCaution; return n; };
    usb::stats = {};
    usb::stats.log_sent = 5000; usb::stats.log_dropped = 12;
    ui.set_rotation(0, t);
    for (int i = 0; i < 4; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t += 50);   // Log dropped focused
    ui.tick(t += 300);
    settle(ui, t);
    CHECK_EQ(amber() > 10, true);
    usb::stats = {};
    g_stub.caps.rx_count = 0;
    ui.tick(t += 300);
    settle(ui, t);
    CHECK_EQ(amber(), 0);
}

static void test_emarker_unpowered_setup() {
    Ui ui;
    g_stub = {};
    pd::set_fake(0);
    g_stub.pm_online = true;
    ui.init(0);
    ui.debug_link(false, 1000);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 1100);
    ui.push_menu(Menu::Emarker, 1200);
    ui.tick(1300);
    for (uint8_t r = 0; r < rotations(); ++r) {
        ui.set_rotation(r, 1300);
        settle(ui, 1300);
        const Rect box = compute_layout(orientation_for(ui.rotation()).edge, kSlotCenters,
                                        kSlotLens, kPanelThickness).content;
        const int top = box.y + 22 * box.h / 240, bottom = box.y + 94 * box.h / 240;
        unsigned ink = 0;
        for (int y = top; y < bottom; ++y)
            for (int x = box.x; x < box.x + box.w; ++x)
                ink += g_panel[y * LCD_WIDTH + x] != kBg;
        CHECK_EQ(ink > 100, true);
        parity(ui, 1300);
    }
    CHECK_EQ(g_stub.requests + g_stub.scans + g_stub.rescans, 0);
}

static void test_pd_tabs_text() {
    Ui ui; fixture(ui);
    constexpr uint32_t fixed = (400u << 10) | 300u;   // 20 V 3 A
    g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = pd::decode_pdo(fixed);
    ui.goto_page(kPdPage, 1100);
    ui.tick(1200);
    // Release action focus and scroll to the top of the fact list (PD at y 48, "ID" at y 132).
    ui.on_button(Button::Minus, ButtonEvent::Short, 1220);
    ui.on_button(Button::Minus, ButtonEvent::Short, 1240);
    ui.tick(1300);
    for (uint8_t r = 0; r < rotations(); ++r) {
        ui.set_rotation(r, 1300);
        settle(ui, 1300);
        check_text(ui, 4, 137, 50, 153, kLabelFont, "ID", kDim, kBg);   // key at x 4, row_y+5 (row 4 at y 132; rows 0-3 wear kind badges)
        int pd = 0, off = 0;   // the offer keys are kind badges: PD in its colour, the three absent kinds grey
        for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) pd += g_panel[i] == kit::kKindFill[1], off += g_panel[i] == kInk2;
        CHECK_EQ(pd > kit::kBadgeW * kit::kBadgeH / 2 && pd <= kit::kBadgeW * kit::kBadgeH, true);
        CHECK_EQ(off > 3 * kit::kBadgeW * kit::kBadgeH / 2, true);
        parity(ui, 1300);
    }
    // Cable place: no cable read, so the identity headline row names it (under the CABLE heading).
    ui.goto_page(kConnTabAlias + 1, 1400);
    ui.tick(1700);
    for (uint8_t r = 0; r < rotations(); ++r) {
        ui.set_rotation(r, 1700);
        settle(ui, 1700);
        check_text(ui, 8, kit::kSecHeadH + 1, 204, kit::kSecHeadH + kit::kSecRowH, kLabelFont, "Not read", kInk2, kBg);
        parity(ui, 1700);
    }
    CHECK_EQ(g_stub.requests + g_stub.scans + g_stub.rescans, 0);
}

// A charger with more fixed voltages than fit one line (22 cells): the line breaks at the 19-cell limit and
// each line keeps its own current, so no PDO is cut and no line is left without its A.
static void test_source_fixed_rows_wrap() {
    Ui ui; fixture(ui);
    constexpr uint16_t mv[] = {5, 9, 12, 15, 18, 20, 24};
    g_stub.caps.num_pdos = 7;
    for (int i = 0; i < 7; ++i) g_stub.caps.pdos[i] = pd::decode_pdo((uint32_t(mv[i]) * 1000 / 50 << 10) | 300u);
    ui.goto_page(kPdPage, 1100);
    ui.tick(1200);
    ui.on_button(Button::Minus, ButtonEvent::Short, 1220);
    ui.on_button(Button::Minus, ButtonEvent::Short, 1240);
    ui.tick(1300);
    for (uint8_t r = 0; r < rotations(); ++r) {
        ui.set_rotation(r, 1300);
        settle(ui, 1300);
        // rows: SPR (y 48), SPR (69), EPR, PPS, AVS ...; value column x 52, text 3 px below the row top; the wrapped line's
        // tail continues its head at a native offset (the landscape map stretches origins, never glyph advances)
        check_text(ui, 52, 51, 204, 71, kSmall, "5/9/12/15/18/20V", kVolt, kBg);
        check_text(ui, 52, 51, 204, 71, kSmall, " 3A", kAmp, kBg, 0, false, 16 * kSmall.adv);
        check_text(ui, 52, 72, 204, 92, kSmall, "24V", kVolt, kBg, 15);
        parity(ui, 1300);
    }
}

// K2_DUMP=dir writes the three places of a 100 W charger through a 5 A cable and a 45 W request.
static void test_pd_tabs_dump() {
    const char *dir = std::getenv("K2_DUMP");
    Ui ui; fixture(ui);
    g_stub.caps.num_pdos = 3;
    g_stub.caps.pdos[0] = pd::decode_pdo((100u << 10) | 300u);
    g_stub.caps.pdos[1] = pd::decode_pdo((300u << 10) | 300u);
    g_stub.caps.pdos[2] = pd::decode_pdo((400u << 10) | 500u);
    g_stub.em.valid = true; g_stub.em.max_voltage_v = 50; g_stub.em.max_current_a = 5; g_stub.em.max_power_w = 250;
    g_stub.em.speed_str = "USB 3.2 Gen2 (10G)"; g_stub.em.vendor_str = "Apple"; g_stub.em.vid = 0x05AC;
    g_stub.em.latency_str = "10-20 ns (~2 m)";
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 3;
    g_stub.contract.mv = 20000; g_stub.contract.op_ma = g_stub.contract.max_ma = 2250;
    uint32_t t = 1300;
    static const char *const names[] = {"source", "cable", "sink"};
    for (int i = 0; i < 3; i++) {
        ui.goto_page(static_cast<uint8_t>(kConnTabAlias + i), t);
        ui.tick(t); t += 300; ui.tick(t); t += 300;
        if (dir) {
            char path[4096];
            std::snprintf(path, sizeof path, "%s/k2_pdtab_%s.panel", dir, names[i]);
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
        }
    }
    CHECK_EQ(on_pd(ui), true);
}

// K2_DUMP=dir: the panel as <dir>/k2_<name>_r<rot>.panel (tools/panel2png.py).
static void dump_panel(const char *name, unsigned rot) {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    char path[4096];
    std::snprintf(path, sizeof path, "%s/k2_%s_r%u.panel", dir, name, rot);
    if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
}

static void test_trigger_ranges() {
    Ui ui; fixture(ui);
    const uint32_t avs = 0xD0000000u | (511u << 17) | (255u << 8) | 255u;
    const uint32_t spr_avs = 0xE0000000u | 1023u;
    g_stub.caps.num_pdos = 2;
    g_stub.caps.pdos[0] = pd::decode_pdo(avs);
    g_stub.caps.pdos[1] = pd::decode_pdo(spr_avs);
    ui.tick(1000);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 1100);
    CHECK_EQ(ui.push_menu(Menu::PdTrigger, 1150), true);
    ui.tick(1300);
    for (uint8_t r = 0; r < rotations(); ++r) {
        ui.set_rotation(r, 1300);
        settle(ui, 1300);
        dump_panel("pdtrig_offers", r);
        // The widest AVS row: text from x8 (an unmarked list), the power at the right edge (x166..198), on the focused row (y2..28).
        check_text(ui, 8, 8, 198, 27, kSmall, "AVS 25.5-51.1V", kText, kFocusT);
        check_text(ui, 166, 8, 198, 27, kSmall, "255W", kDim, kFocusT, 0, true);
        parity(ui, 1300);
    }
    ui.on_button(Button::Plus, ButtonEvent::Short, 1300);
    CHECK_EQ(ui.list_state().offset, 0);
    CHECK_EQ(g_stub.requests + g_stub.scans + g_stub.rescans, 0);
}

static void test_trigger_edit_caption() {
    Ui ui; fixture(ui);
    const uint32_t pps = 0xC0000000u | (255u << 17) | (33u << 8) | 127u;
    g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = pd::decode_pdo(pps);
    ui.tick(1000);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 1100);
    CHECK_EQ(ui.push_menu(Menu::PdTrigger, 1150), true);
    ui.tick(1300);
    ui.on_button(Button::Ok, ButtonEvent::Short, 1400);
    for (uint8_t r = 0; r < rotations(); ++r) {
        ui.set_rotation(r, 1400);
        settle(ui, 1400);
        dump_panel("pdtrig_edit", r);
        // VOLTAGE: the offer (amps dropped when text+tail > 20 cells) and its exact current limit in the table.
        check_text(ui, 64, 5, 208, 25, kSmall, "PPS", kText, kBg);   // the kind word as text, no badge (2026-12-04)
        if (r % 2 == 0)   // portrait: a continued unit run keeps its native advance (draw_units_text dx), so its x maps 1:1 only here
            check_text(ui, 64 + 4 * int(kSmallAdvPx), 5, 208, 25, kSmall, "3.3-25.5V", kVolt, kBg);   // the volts in their colour
        check_text(ui, 64, 25, 208, 45, kSmall, "6.35A", kAmp, kBg);
        parity(ui, 1400);
    }
    ui.on_button(Button::Back, ButtonEvent::Short, 1500);
    CHECK_EQ(g_stub.requests + g_stub.scans + g_stub.rescans, 0);
}

static void test_live_measurements() {
    Ui ui; fixture(ui);
    constexpr uint32_t fixed = (100u << 10) | 300u;
    g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = pd::decode_pdo(fixed);
    ui.tick(1000);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 1100);
    CHECK_EQ(ui.push_menu(Menu::PdTrigger, 1150), true);
    ui.tick(1300);
    // The test uses only the fake host sink; no device or real voltage request is involved.
    for (uint32_t t : {1400u, 1500u, 1600u}) ui.on_button(Button::Ok, ButtonEvent::Short, t);
    CHECK_EQ(g_stub.requests, 1);
    g_stub.sink.state = pd::SinkState::Ready;
    g_stub.sink.held = true;
    // The Got row (row 2 of the Live table, y42): measured V, then A; a reading sheds decimals so the row never cuts.
    struct Measurement { int32_t ma; const char *text; };
    const Measurement cases[] = {
        {9990, "9.99A"},
        {10000, "10.00A"},
        {123450, "123.5A"},
        {INT32_MAX, "2147484A"},
        {INT32_MIN, "2147484A"},
    };
    uint32_t now = 2000;
    for (const auto &value : cases) for (auto flow : {power::Flow::Forward, power::Flow::Reverse, power::Flow::Idle}) {
        g_stub.pm.current_ma = value.ma;
        g_stub.pm.flow = flow;
        now += 200;
        ui.tick(now);
        const char *mini = value.ma == 9990 ? "9.99A" : value.ma == 10000 ? "10.0A"
                         : value.ma == 123450 ? "123A" : "2147484A";
        for (uint8_t r = 0; r < rotations(); ++r) {
            ui.set_rotation(r, now);
            settle(ui, now);
            check_text(ui, 64, 45, 208, 65, kSmall, "5.00V", kVolt, kBg);
            if (r % 2 == 0)   // portrait: a continued unit run keeps its native advance, so its x maps 1:1 only here
                check_text(ui, 64 + 6 * int(kSmallAdvPx), 45, 208, 65, kSmall, value.text, kAmp, kBg);
            check_menu_mini(ui, mini);
            parity(ui, now);
        }
    }
    g_stub.pm.vbus_mv = INT32_MAX;
    g_stub.pm.current_ma = 10000;
    g_stub.pm.flow = power::Flow::Forward;
    ui.tick(now += 200);
    for (uint8_t r = 0; r < rotations(); ++r) {
        ui.set_rotation(r, now);
        settle(ui, now);
        check_text(ui, 64, 45, 208, 65, kSmall, "2147484V", kVolt, kBg);
        check_menu_mini(ui, "10.0A");   // amps slot: 10000 mA fits
        check_menu_mini(ui, "2147484V", true);   // volts slot: fmt3 formats INT32_MAX in OppRail
        parity(ui, now);
    }
    CHECK_EQ(g_stub.requests, 1);
}

int main() {
    if (std::getenv("ONLY_LIVE")) { test_live_measurements(); return test_report("test_ui_extremes"); }
    test_home_self_power_status_bar();
    test_diag_counters();
    test_emarker_unpowered_setup();
    test_pd_tabs_text();
    test_source_fixed_rows_wrap();
    test_pd_tabs_dump();
    test_trigger_ranges();
    test_trigger_edit_caption();
    test_live_measurements();
    return test_report("test_ui_extremes");
}
