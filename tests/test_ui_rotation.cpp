// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "test_util.h"
#include "trigger_nav.h"
#include "k2/ui/ui.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/ui_viewport.hpp"
#include "k2/ui/ui_style.hpp"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "k2/ui/capture.hpp"
#include "k2/ui/blend.hpp"
#include "k2/ui/text.hpp"
#include <algorithm>
#include <array>

using namespace k2;

static void test_viewport() {
    for (uint8_t r = 0; r < 4; ++r) {
        std::fill(std::begin(g_panel), std::end(g_panel), 0xDEAD);
        const auto layout = compute_layout(orientation_for(r).edge, kSlotCenters, kSlotLens, kPanelThickness);
        {
            ContentViewport map(layout.content);
            lcd::fill_rect(0, 0, 224, 240, 0x1234);
            lcd::fill_rect(0, 222, 224, 18, 0xABCD);
        }
        for (int y = 0; y < 240; ++y) for (int x = 0; x < 240; ++x) {
            const auto &c = layout.content;
            const bool inside = x >= c.x && x < c.x + c.w && y >= c.y && y < c.y + c.h;
            if (!inside) CHECK_EQ(g_panel[y * 240 + x], 0xDEAD);
            else CHECK_EQ(g_panel[y * 240 + x], y >= c.y + 222 * c.h / 240 ? 0xABCD : 0x1234);
        }
        CHECK_EQ(lcd::get_sink(), nullptr);
    }
}

static void test_native_menu_fonts() {
    const Surface logical{0, 0, 224, 240};
    std::array<uint16_t, 240 * 240> expected;
    for (uint8_t r = 0; r < 4; ++r) {
        const auto box = compute_layout(orientation_for(r).edge, kSlotCenters, kSlotLens, kPanelThickness).content;
        std::fill(std::begin(g_panel), std::end(g_panel), 0);
        const Surface native{box.x, box.y, box.w, box.h};
        gfx_text(native, kSmall, static_cast<int16_t>(20 * box.w / 224),
                 static_cast<int16_t>(40 * box.h / 240), "Identify", kText, kBg);
        std::copy(std::begin(g_panel), std::end(g_panel), expected.begin());
        std::fill(std::begin(g_panel), std::end(g_panel), 0);
        {
            ContentViewport viewport(box);
            gfx_text(logical, kSmall, 20, 40, "Identify", kText, kBg);
        }
        CHECK_EQ(std::equal(expected.begin(), expected.end(), std::begin(g_panel)), true);
        {
            ContentViewport viewport(box);
            draw_footer(logical, FooterTone::Caution, "Identify");
        }
        uint16_t lut[16], line[240];
        make_blend_lut(kInk, kCautionT, lut);   // a Caution fact line: ink on the amber tint
        const int text_w = text_width(kLabelFont, "Identify");
        const int pill_w = text_w + 16;
        const int pill_x = (logical.w - pill_w) / 2;
        Rect inner;
        {   // the pill keeps its native size hanging from its mapped box's top row; the label centres inside its 1 px frame
            ContentViewport viewport(box);
            const Rect pill = ContentViewport::native_box({static_cast<int16_t>(pill_x),
                                                           static_cast<int16_t>(logical.h - kToastH - kToastMarginBottom),
                                                           static_cast<int16_t>(pill_w), kToastH}, true);
            inner = {static_cast<int16_t>(pill.x + 1), static_cast<int16_t>(pill.y + 1), static_cast<int16_t>(pill_w - 2),
                     static_cast<int16_t>(kToastH - 2)};
        }
        const TextOrigin origin = center_in_box(inner, badge_text_bounds(kLabelFont, "Identify"));
        for (int row = 0; row < kLabelFont.height; ++row) {
            const int label_width = render_row(kLabelFont, "Identify", row, lut, line, 240);
            CHECK_EQ(std::equal(line, line + label_width, g_panel + (origin.y + row) * 240 + origin.x), true);
        }
        Field field;
        {
            ContentViewport viewport(box);
            field.init(logical, kSmall, 20, 40, 8, Align::Left, kText, kBg);
            field.draw("Identify");
            field.draw("Idle");
        }
        std::copy(std::begin(g_panel), std::end(g_panel), expected.begin());
        {
            ContentViewport viewport(box);
            field.invalidate();
            field.draw("Idle");
        }
        CHECK_EQ(std::equal(expected.begin(), expected.end(), std::begin(g_panel)), true);
        // The changed suffix must use native advances, not independently mapped cell origins.
        {
            ContentViewport viewport(box);
            field.draw("Idle1234");
            field.draw("Idle5678");
        }
        std::copy(std::begin(g_panel), std::end(g_panel), expected.begin());
        {
            ContentViewport viewport(box);
            field.invalidate();
            field.draw("Idle5678");
        }
        CHECK_EQ(std::equal(expected.begin(), expected.end(), std::begin(g_panel)), true);
    }
}

static void test_static_flow_indicator() {
    g_stub = {};
    g_stub.pm_online = true;
    g_stub.pm = {};
    g_stub.pm.vbus_mv = 5000;
    g_stub.pm.current_ma = 1000;
    g_stub.pm.power_mw = 5000;
    g_stub.pm.flow = power::Flow::Forward;
    Ui ui;
    ui.init(0);
    ui.tick(6000);
    // The rail (x 0..14) is driven by a time-based phase: no time passed, no step.
    std::array<uint16_t, 14 * 150> rail{};
    for (int y = 40; y < 190; ++y)
        std::copy(g_panel + y * 240, g_panel + y * 240 + 14, rail.begin() + (y - 40) * 14);
    ui.tick(6000);
    for (int y = 40; y < 190; ++y)
        CHECK_EQ(std::equal(rail.begin() + (y - 40) * 14, rail.begin() + (y - 39) * 14,
                            g_panel + y * 240), true);
}

static void test_captures_and_keys() {
    g_stub = {};
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 5000;
    g_stub.pm.current_ma = 1000;
    g_stub.pm.power_mw = 5000;
    g_stub.pm.flow = power::Flow::Forward;
    Ui ui;
    ui.init(0);
    ui.tick(6000); // expire the discoverability notice before comparing stable captures
    std::array<uint16_t, 240 * 240> expected;
    ui.set_rotation(2, 6000);   // init boots at rotation 0 (right edge, physical button side); force a real transition so set_rotation(0) below is not a no-op
    for (uint8_t r = 0; r < 4; ++r) {
        ui.set_rotation(r, 6000);
        constexpr uint8_t pages = static_cast<uint8_t>(Page::Count);
        for (uint8_t p = 0; p < pages + static_cast<uint8_t>(Menu::Count); ++p) {
            if (p >= pages && static_cast<Menu>(p - pages) == Menu::CableR) continue;   // retired in 1.4: never opens
            CHECK_EQ(ui.goto_page(p < pages ? p : static_cast<uint8_t>(Page::Lines), 6000), true);
            if (p >= pages) CHECK_EQ(ui.push_menu(static_cast<Menu>(p - pages), 6000), true);
            while (ui.painting()) ui.tick(6000);
            // The QR scan-test and share screens cover the whole panel, button strip included (chrome hidden while
            // shown), so the slot pixels are the code's there, not the panel's: skip only that check for them.
            const bool qrtest = p >= pages && (static_cast<Menu>(p - pages) == Menu::QrTest ||
                                               static_cast<Menu>(p - pages) == Menu::Share);
            std::copy(std::begin(g_panel), std::end(g_panel), expected.begin());
            CHECK_EQ(capture_begin(ui), true);
            for (int strip = 0; strip < kCaptureStrips; ++strip) {
                const uint16_t* pixels = capture_strip(ui, strip, 6000);
                const bool same = std::equal(pixels, pixels + kCaptureStripPixels,
                                             expected.begin() + strip * kCaptureStripPixels);
                CHECK_EQ(same, true);
            }
            capture_end(ui, 6000);
            CHECK_EQ(ui.rotation(), r);
            CHECK_EQ(ui.context().content.w, p == 0 || qrtest ? 224 : 208);
            CHECK_EQ(ui.context().content.h, 240);
            ui.set_pressed(Button::Ok, true, 6000);
            CHECK_EQ(ui.lit(Button::Ok), true);
            CHECK_EQ(ui.lit(Button::Plus), false);
            ui.set_pressed(Button::Ok, false, 6200);
            const auto orient = orientation_for(r);
            const auto layout = compute_layout(orient.edge, kSlotCenters, kSlotLens, kPanelThickness);
            for (unsigned key = 0; key < 4; ++key) {
                ui.set_pressed(static_cast<Button>(key), true, 6300);
                for (unsigned slot = 0; slot < 4; ++slot) {
                    const auto& box = layout.slot[slot];
                    const int px = box.x + (panel_is_column(orient.edge) ? (orient.edge == PanelEdge::Right ? box.w - 1 : 0) : 10);   // the outer rail edge: outside the OK cap and inner accent
                    const int py = box.y + (panel_is_column(orient.edge) ? 10 : (orient.edge == PanelEdge::Bottom ? box.h - 1 : 0));
                    const uint16_t idle_bg = ui.ring_view() ? kBg2 : kFocusFill;
                    if (!qrtest)
                        CHECK_EQ(g_panel[py * 240 + px], slot_button(orient, slot) == static_cast<Button>(key) ? kCap : idle_bg);   // a held key flashes in the cap colour
                    // Independently apply the MADCTL coordinate permutation back to physical glass.
                    const int lx = box.x + box.w / 2, ly = box.y + box.h / 2;
                    const int physical_y = r == 0 ? ly : r == 1 ? lx : r == 2 ? 239 - ly : 239 - lx;
                    const auto button = static_cast<unsigned>(slot_button(orient, slot));
                    CHECK_EQ(std::abs(physical_y - kSlotCenters[button]) <= 1, true);
                }
                ui.set_pressed(static_cast<Button>(key), false, 6500);
            }
        }
    }
}

static void chord(Ui &ui, uint32_t now) {
    ui.set_pressed(Button::Minus, true, now);
    ui.set_pressed(Button::Plus, true, now);
    ui.on_button(Button::Minus, ButtonEvent::Long, now + 500);
    ui.on_button(Button::Plus, ButtonEvent::Long, now + 500);
    ui.set_pressed(Button::Minus, false, now + 600);
    ui.set_pressed(Button::Plus, false, now + 600);
    ui.tick(now + 600);
}

static void test_lock_and_feed() {
    g_stub = {};
    Ui ui;
    ui.init(0);
    const auto page = ui.page();
    chord(ui, 1000);
    CHECK_EQ(ui.rotation_locked(), true);
    CHECK_EQ(ui.rotation(), 0);
    for (uint32_t now = 2000; now <= 2400; now += 50)
        ui.feed_gravity(orientation::Gravity{0, -1000, 0}, now);
    CHECK_EQ(ui.rotation(), 0); // lock ignores feed, but tracker retains the current posture
    for (uint32_t n = 0; n < 3; ++n) {
        chord(ui, 3000 + n * 1000);
        CHECK_EQ(ui.rotation(), n + 1);
        CHECK_EQ(ui.rotation_locked(), true);
        CHECK_EQ(ui.page(), page);
    }
    chord(ui, 6000);
    CHECK_EQ(ui.rotation_locked(), false);
    CHECK_EQ(ui.rotation(), 2); // AUTO catches up to gravity seen while locked
    for (uint32_t now = 7000; now <= 7400; now += 50)
        ui.feed_gravity(orientation::Gravity{0, 1000, 0}, now);
    CHECK_EQ(ui.rotation(), 0);
}

static void test_settings_rotation_modes() {
    g_stub = {};
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 5000;
    g_stub.pm.current_ma = 1000;
    g_stub.pm.power_mw = 5000;
    g_stub.pm.flow = power::Flow::Forward;
    Ui ui;
    ui.init(0);
    ui.tick(6000);
    ui.open_place(bench::Place::K2, 6100);   // Bench > K2: the settings are the place page
    CHECK_EQ(ui.page() == Page::Settings, true);
    CHECK_EQ(ui.list_state().count, SettingsPage::kRows);   // ... Wake sleeping port, System state, Boot info
    {   // Smoothing row: Medium by default; a value-editor row: each -/+ step applies at once, the close stores it once
        g_stub.prefs = {true, false}; g_stub.prefs_sets = 0; g_stub.smoothing_applied = smoothing::Preset::Medium;
        for (int i = 0; i < 4; ++i) ui.on_button(Button::Plus, ButtonEvent::Short, 6205 + i);
        ui.on_button(Button::Ok, ButtonEvent::Short, 6210);   // opens
        const struct { Button b; smoothing::Preset want; } steps[] = {
            {Button::Plus, smoothing::Preset::High}, {Button::Plus, smoothing::Preset::High},   // stops at the end
            {Button::Minus, smoothing::Preset::Medium}, {Button::Minus, smoothing::Preset::Low}, {Button::Minus, smoothing::Preset::Off}};
        for (int i = 0; i < 5; ++i) {
            ui.on_button(steps[i].b, ButtonEvent::Short, 6220 + i);
            CHECK_EQ(g_stub.smoothing_applied == steps[i].want, true);
        }
        CHECK_EQ(g_stub.prefs_sets, 0);   // nothing stored while the value is open
        ui.on_button(Button::Ok, ButtonEvent::Short, 6226);   // closes: one write
        CHECK_EQ(g_stub.prefs_sets, 1);
        CHECK_EQ(g_stub.prefs.smoothing == smoothing::Preset::Off, true);
        CHECK_EQ(g_stub.prefs.qc_after_pd, true);      // the other stored flags ride along
        CHECK_EQ(g_stub.prefs.screenshot, false);
        ui.on_button(Button::Ok, ButtonEvent::Short, 6227);   // back to Medium, closed by Back (it keeps the value)
        ui.on_button(Button::Plus, ButtonEvent::Short, 6228);
        ui.on_button(Button::Plus, ButtonEvent::Short, 6229);
        ui.on_button(Button::Back, ButtonEvent::Short, 6229);
        CHECK_EQ(g_stub.prefs_sets, 2);
        CHECK_EQ(g_stub.prefs.smoothing == smoothing::Preset::Medium, true);
        CHECK_EQ(ui.page() == Page::Settings, true);
        ui.on_button(Button::Plus, ButtonEvent::Short, 6230);   // the Wake sleeping port row follows (then System state, Boot info)
        for (int i = 0; i < 5; ++i) ui.on_button(Button::Minus, ButtonEvent::Short, 6240 + i);   // back to the top
        g_stub.prefs = {};
    }
    {   // Wake sleeping port row (row 5, before System state): Off by default, OK toggles it, stores it with the other flags, applies it now
        g_stub.prefs = {true, false}; g_stub.prefs_sets = 0; g_stub.idle_wake = false;
        for (int i = 0; i < 5; ++i) ui.on_button(Button::Plus, ButtonEvent::Short, 6250 + i);
        CHECK_EQ(g_stub.idle_wake, false);
        ui.on_button(Button::Ok, ButtonEvent::Short, 6260);
        CHECK_EQ(g_stub.idle_wake, true);
        CHECK_EQ(g_stub.prefs.idle_wake, true);
        CHECK_EQ(g_stub.prefs.qc_after_pd, true); CHECK_EQ(g_stub.prefs.screenshot, false);
        CHECK_EQ(g_stub.prefs_sets, 1);
        ui.on_button(Button::Ok, ButtonEvent::Short, 6261);
        CHECK_EQ(g_stub.idle_wake, false); CHECK_EQ(g_stub.prefs.idle_wake, false);
        ui.on_button(Button::Plus, ButtonEvent::Short, 6262); ui.on_button(Button::Minus, ButtonEvent::Short, 6262);   // System state follows; back
        ui.on_button(Button::Ok, ButtonEvent::Short, 6263);
        CHECK_EQ(g_stub.idle_wake, true);
        ui.on_button(Button::Ok, ButtonEvent::Short, 6264);
        CHECK_EQ(g_stub.idle_wake, false);
        CHECK_EQ(g_stub.prefs_sets, 4);
        for (int i = 0; i < 5; ++i) ui.on_button(Button::Minus, ButtonEvent::Short, 6270 + i);
        g_stub.prefs = {};
    }
    {   // Screenshot row: default on, OK toggles it and stores it, the stored prefs keep the other flag
        uiprefs::screenshot_enabled = true; g_stub.prefs = {true}; g_stub.prefs_sets = 0;
        for (int i = 0; i < 3; ++i) ui.on_button(Button::Plus, ButtonEvent::Short, 6210 + i * 10);
        ui.on_button(Button::Ok, ButtonEvent::Short, 6250);
        CHECK_EQ(uiprefs::screenshot_enabled, false);
        CHECK_EQ(g_stub.prefs.screenshot, false); CHECK_EQ(g_stub.prefs.qc_after_pd, true);
        CHECK_EQ(g_stub.prefs_sets, 1);
        ui.on_button(Button::Ok, ButtonEvent::Short, 6260);
        CHECK_EQ(uiprefs::screenshot_enabled, true); CHECK_EQ(g_stub.prefs.screenshot, true);
        for (int i = 0; i < 3; ++i) ui.on_button(Button::Minus, ButtonEvent::Short, 6270 + i * 10);
        g_stub.prefs = {};
    }
    ui.on_button(Button::Ok, ButtonEvent::Short, 6300);
    CHECK_EQ(ui.menu() == Menu::UsbLink, true);
    ui.on_button(Button::Back, ButtonEvent::Short, 6400);
    CHECK_EQ(ui.page() == Page::Settings, true);
    CHECK_EQ(ui.menu_depth(), 0);
    ui.on_button(Button::Plus, ButtonEvent::Short, 6500);   // Autorotate: an OK-cycle row (Auto, Fixed 0 .. Fixed 270)
    CHECK_EQ(ui.context().keep.settings_sel, 1);
    CHECK_EQ(ui.page() == Page::Settings, true);
    CHECK_EQ(ui.menu_depth(), 0);
    uint32_t now = 7000;
    for (uint8_t rotation = 0; rotation < 4; ++rotation) {   // each OK turns the panel at once
        ui.on_button(Button::Ok, ButtonEvent::Short, now);
        while (ui.painting()) ui.tick(now);
        CHECK_EQ(ui.rotation_locked(), true);
        CHECK_EQ(ui.rotation(), rotation);
        for (uint32_t t = now + 200; t <= now + 600; t += 50)
            ui.feed_gravity(orientation::Gravity{0, -1000, 0}, t);
        while (ui.painting()) ui.tick(now + 600);
        CHECK_EQ(ui.rotation(), rotation);   // a fixed rotation ignores gravity
        std::array<uint16_t, 240 * 240> expected;
        std::copy(std::begin(g_panel), std::end(g_panel), expected.begin());
        CHECK_EQ(capture_begin(ui), true);
        for (int strip = 0; strip < kCaptureStrips; ++strip) {
            const uint16_t *pixels = capture_strip(ui, strip, now + 600);
            const bool same = std::equal(pixels, pixels + kCaptureStripPixels,
                                         expected.begin() + strip * kCaptureStripPixels);
            CHECK_EQ(same, true);
        }
        capture_end(ui, now + 600);
        now += 1000;
    }
    CHECK_EQ(ui.context().keep.settings_sel, 1);   // the cursor held through every turn
    ui.on_button(Button::Ok, ButtonEvent::Short, now + 100);   // wraps to Auto
    CHECK_EQ(ui.rotation_locked(), false);
    for (uint32_t t = now + 200; t <= now + 600; t += 50)
        ui.feed_gravity(orientation::Gravity{0, 1000, 0}, t);
    CHECK_EQ(ui.rotation(), 0);
    ui.on_button(Button::Back, ButtonEvent::Short, now + 700);
    CHECK_EQ(ui.page() == Page::Settings, true);
    CHECK_EQ(ui.menu_depth(), 0);
}

// Orientation settings are remembered: Settings > Rotate buttons, Settings > Autorotate and the +/- hold
// gesture write the uiprefs record (the other stored fields ride along), and a boot applies it before the first draw.
static void test_rotation_prefs_persist() {
    {   // Rotate buttons row: OK toggles it and stores it
        g_stub = {};
        g_stub.prefs = {true, false};   // Try QC on, Screenshot off: must survive the write
        Ui ui;
        ui.init(0);
        ui.goto_page(static_cast<uint8_t>(Page::Settings), 1000);
        ui.on_button(Button::Plus, ButtonEvent::Short, 1100);
        ui.on_button(Button::Plus, ButtonEvent::Short, 1200);
        ui.on_button(Button::Ok, ButtonEvent::Short, 1300);
        CHECK_EQ(ui.rotate_buttons(), true);
        CHECK_EQ(g_stub.prefs_sets, 1);
        CHECK_EQ(g_stub.prefs.rotate_buttons, true);
        CHECK_EQ(g_stub.prefs.qc_after_pd, true); CHECK_EQ(g_stub.prefs.screenshot, false);
        ui.on_button(Button::Ok, ButtonEvent::Short, 1400);
        CHECK_EQ(ui.rotate_buttons(), false);
        CHECK_EQ(g_stub.prefs_sets, 2);
        CHECK_EQ(g_stub.prefs.rotate_buttons, false);
    }
    {   // Autorotate row: each OK stores its choice at once (Fixed 90 = manual + rotation 1), Auto clears manual
        g_stub = {};
        g_stub.prefs = {true, false};
        Ui ui;
        ui.init(0);
        ui.goto_page(static_cast<uint8_t>(Page::Settings), 1000);
        CHECK_EQ(ui.push_menu(Menu::Autorotate, 1100), true);   // the retired page id: the K2 page on the Autorotate row
        CHECK_EQ(ui.context().keep.settings_sel, 1);
        ui.on_button(Button::Ok, ButtonEvent::Short, 1200);     // Fixed 0
        ui.on_button(Button::Ok, ButtonEvent::Short, 1300);     // Fixed 90
        while (ui.painting()) ui.tick(1300);
        CHECK_EQ(ui.rotation(), 1); CHECK_EQ(ui.rotation_locked(), true);
        CHECK_EQ(g_stub.prefs_sets, 2);                         // one write per press
        CHECK_EQ(g_stub.prefs.rotation_manual, true); CHECK_EQ(g_stub.prefs.rotation, 1);
        CHECK_EQ(g_stub.prefs.qc_after_pd, true); CHECK_EQ(g_stub.prefs.screenshot, false);
        ui.on_button(Button::Ok, ButtonEvent::Short, 1400);     // Fixed 180
        ui.on_button(Button::Ok, ButtonEvent::Short, 1500);     // Fixed 270
        ui.on_button(Button::Ok, ButtonEvent::Short, 1600);     // Auto
        CHECK_EQ(ui.rotation_locked(), false);
        CHECK_EQ(g_stub.prefs_sets, 5);
        CHECK_EQ(g_stub.prefs.rotation_manual, false);
    }
    {   // the +/- hold gesture stores the lock and each quarter-turn, and the return to Auto
        g_stub = {};
        Ui ui;
        ui.init(0);
        chord(ui, 1000);
        CHECK_EQ(g_stub.prefs.rotation_manual, true); CHECK_EQ(g_stub.prefs.rotation, 0);
        chord(ui, 3000);
        CHECK_EQ(g_stub.prefs.rotation_manual, true); CHECK_EQ(g_stub.prefs.rotation, 1);
        chord(ui, 4000); chord(ui, 5000);
        CHECK_EQ(g_stub.prefs.rotation, 3);
        chord(ui, 6000);
        CHECK_EQ(ui.rotation_locked(), false);
        CHECK_EQ(g_stub.prefs.rotation_manual, false);
        CHECK_EQ(g_stub.prefs_sets, 5);
    }
    {   // boot: a stored manual 180 deg + rotated buttons is in force before the first draw, and nothing is rewritten
        g_stub = {};
        Ui ui;
        ui.restore_orientation(true, 2, true);
        ui.init(0);
        CHECK_EQ(ui.rotation(), 2); CHECK_EQ(ui.rotation_locked(), true); CHECK_EQ(ui.rotate_buttons(), true);
        CHECK_EQ(g_stub.prefs_sets, 0);
        for (uint32_t t = 2000; t <= 2400; t += 50) ui.feed_gravity(orientation::Gravity{0, 1000, 0}, t);
        CHECK_EQ(ui.rotation(), 2);   // locked: gravity does not move it
        ui.tick(5000);
        while (ui.painting()) ui.tick(5000);
        std::array<uint16_t, 240 * 240> booted;   // what the restored boot drew ...
        std::copy(std::begin(g_panel), std::end(g_panel), booted.begin());
        Ui reference;                             // ... is what a plain boot rotated to 180 deg draws
        reference.init(0);
        reference.set_rotate_buttons(true);       // the strip labels follow the setting too
        reference.set_rotation(2, 100);
        reference.tick(5000);
        while (reference.painting()) reference.tick(5000);
        CHECK_EQ(std::equal(booted.begin(), booted.end(), std::begin(g_panel)), true);
    }
    {   // boot with the defaults (an old record): automatic, buttons as printed, rotation 0
        g_stub = {};
        Ui ui;
        ui.restore_orientation(false, 0, false);
        ui.init(0);
        CHECK_EQ(ui.rotation(), 0); CHECK_EQ(ui.rotation_locked(), false); CHECK_EQ(ui.rotate_buttons(), false);
    }
}

static void check_physical_slot_label(Ui &ui, uint8_t rotation, unsigned slot, Button action) {
    const auto orient = orientation_for(rotation);
    const auto layout = compute_layout(orient.edge, kSlotCenters, kSlotLens, kPanelThickness);
    const Rect box = layout.slot[slot];
    std::array<uint16_t, 240 * 240> actual;
    std::copy(std::begin(g_panel), std::end(g_panel), actual.begin());
    const SlotLabel lab = ui.labels().b[static_cast<int>(action)];
    Surface s{box.x, box.y, box.w, box.h};
    // The reference: the kit's slot painter fed the label of `action` (the mapping under test is which action's label
    // lands in which physical slot; the painter itself is pinned in test_kit).
    kit::draw_key_slot(s, orient.edge, panel_text_dir(orient.edge), slot, lab, action == Button::Ok, false, !ui.ring_view());
    for (int y = box.y; y < box.y + box.h; ++y)
        CHECK_EQ(std::equal(g_panel + y * 240 + box.x, g_panel + y * 240 + box.x + box.w,
                            actual.begin() + y * 240 + box.x), true);
    std::copy(actual.begin(), actual.end(), std::begin(g_panel));
}

// Autorotate is an OK-cycle row (2026-12-05): a live -/+ editor under Rotate buttons swapped the keys at 180 and the
// next + stepped back. With Rotate buttons on, the key labelled OK walks Auto, 0, 90, 180, 270 and wraps; no editor.
static void test_autorotate_ok_cycles() {
    g_stub = {};
    Ui ui;
    ui.init(0);
    ui.set_rotate_buttons(true);
    ui.goto_page(static_cast<uint8_t>(Page::Settings), 1000);
    CHECK_EQ(ui.push_menu(Menu::Autorotate, 1100), true);
    CHECK_EQ(ui.rotation_locked(), false);
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Ok)].shrt, "Toggle");
    const auto physical = [&](Button logical) {   // the key that acts as logical in the current rotation
        for (Button b : {Button::Back, Button::Minus, Button::Ok, Button::Plus})
            if (oriented_button(b, ui.rotation(), true) == logical) return b;
        return Button::Ok;
    };
    uint32_t t = 2000;
    for (int i = 0; i < 10; ++i) {
        ui.on_button(physical(Button::Ok), ButtonEvent::Short, t);
        while (ui.painting()) ui.tick(t);
        const int c = (i + 1) % 5;   // 1..4 = Fixed 0..270, 0 = Auto
        CHECK_EQ(ui.rotation_locked(), c != 0);
        if (c != 0) CHECK_EQ(ui.rotation(), c - 1);
        CHECK_EQ(g_stub.prefs.rotation_manual, c != 0);   // stored at once
        if (c != 0) CHECK_EQ(g_stub.prefs.rotation, c - 1);
        CHECK_EQ(ui.context().keep.settings_sel, 1);
        CHECK_STR(ui.labels().b[static_cast<int>(Button::Ok)].shrt, "Toggle");   // never the editor's Done
        t += 500;
    }
    ui.on_button(physical(Button::Ok), ButtonEvent::Short, t);   // Fixed 0, then 90: -/+ still move the cursor
    ui.on_button(physical(Button::Ok), ButtonEvent::Short, t + 100);
    while (ui.painting()) ui.tick(t + 100);
    ui.on_button(physical(Button::Plus), ButtonEvent::Short, t + 200);
    CHECK_EQ(ui.context().keep.settings_sel, 2);
    ui.on_button(physical(Button::Minus), ButtonEvent::Short, t + 300);
    CHECK_EQ(ui.context().keep.settings_sel, 1);
    CHECK_EQ(ui.rotation(), 1);
    const Button ok = physical(Button::Ok);   // two presses inside one tick: the second steps from the first's choice
    ui.on_button(ok, ButtonEvent::Short, t + 400);
    ui.on_button(ok, ButtonEvent::Short, t + 410);
    while (ui.painting()) ui.tick(t + 410);
    CHECK_EQ(ui.rotation_locked(), true);
    CHECK_EQ(ui.rotation(), 3);
}

static void test_optional_rotated_buttons() {
    g_stub = {};
    Ui ui;
    ui.init(0);
    CHECK_EQ(ui.rotate_buttons(), false);
    ui.goto_page(static_cast<uint8_t>(Page::Settings), 1000);
    ui.on_button(Button::Plus, ButtonEvent::Short, 1100);
    ui.on_button(Button::Plus, ButtonEvent::Short, 1200);
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Ok)].shrt, "Toggle");
    ui.on_button(Button::Ok, ButtonEvent::Short, 1300);
    CHECK_EQ(ui.rotate_buttons(), true);

    constexpr Button actions[4][4] = {
        {Button::Back, Button::Minus, Button::Ok, Button::Plus},
        {Button::Back, Button::Minus, Button::Ok, Button::Plus},
        {Button::Minus, Button::Ok, Button::Plus, Button::Back},
        {Button::Minus, Button::Ok, Button::Plus, Button::Back},
    };
    for (uint8_t r = 0; r < 4; ++r) {
        ui.set_rotation(r, 2000 + r * 1000);
        ui.goto_page(static_cast<uint8_t>(Page::Lines), 2100 + r * 1000);
        while (ui.painting()) ui.tick(2100 + r * 1000);
        const auto orient = orientation_for(r);
        for (unsigned slot = 0; slot < 4; ++slot) {
            const Button physical = slot_button(orient, slot);
            CHECK_EQ(oriented_button(physical, r, true), actions[r][slot]);
            check_physical_slot_label(ui, r, slot, actions[r][slot]);
            ui.set_pressed(physical, true, 2200 + r * 1000);
            CHECK_EQ(ui.lit(physical), true);
            ui.set_pressed(physical, false, 2400 + r * 1000);
        }
        std::array<uint16_t, 240 * 240> expected;
        std::copy(std::begin(g_panel), std::end(g_panel), expected.begin());
        CHECK_EQ(capture_begin(ui), true);
        for (int strip = 0; strip < kCaptureStrips; ++strip) {
            const uint16_t *pixels = capture_strip(ui, strip, 2500 + r * 1000);
            CHECK_EQ(std::equal(pixels, pixels + kCaptureStripPixels,
                                expected.begin() + strip * kCaptureStripPixels), true);
        }
        capture_end(ui, 2500 + r * 1000);
    }

    ui.set_rotation(2, 7000);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 7100);
    ui.on_button(Button::Plus, ButtonEvent::Short, 7200);
    CHECK_EQ(ui.page(), Page::Home);   // rotation 2 swaps the direction: Plus walks the ring back
    ui.on_button(Button::Minus, ButtonEvent::Short, 7300);
    CHECK_EQ(ui.page(), Page::Lines);

    ui.open_place(bench::Place::Charger, 7400);
    ui.on_button(Button::Back, ButtonEvent::Short, 7450);                // out to the ring on Link
    ui.on_button(Button::Minus, ButtonEvent::Short, 7500);
    ui.on_button(Button::Ok, ButtonEvent::Short, 7600);
    CHECK_EQ(ui.menu() == Menu::Tools, true);                            // Tools ring page ...
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Tools));            // rotation 2 swaps the direction: [-] walks on (Link -> Tools)
    ui.on_button(Button::Back, ButtonEvent::Short, 7700);
    CHECK_EQ(ui.ring_view(), true);   // Tools -> out to the ring

    const auto before_chord = ui.page();
    chord(ui, 7800);
    CHECK_EQ(ui.page(), before_chord);
    CHECK_EQ(ui.rotation_locked(), true);

    ui.goto_page(static_cast<uint8_t>(Page::Lines), 8000);
    ui.set_pressed(Button::Plus, true, 8100);
    ui.set_rotation(0, 8200);
    ui.on_button(Button::Plus, ButtonEvent::Short, 8300);   // the press that crossed the rotation does nothing
    CHECK_EQ(ui.page(), Page::Lines);
    ui.set_pressed(Button::Plus, false, 8400);
    ui.set_pressed(Button::Plus, true, 8500);
    ui.on_button(Button::Plus, ButtonEvent::Short, 9100);   // a fresh one at rotation 0: Plus walks the ring on (Numbers -> Graph)
    CHECK_EQ(ui.page(), Page::Graphs);
    ui.set_pressed(Button::Plus, false, 9200);

    ui.set_rotation(2, 9300);
    ui.goto_page(static_cast<uint8_t>(Page::Settings), 9350);
    CHECK_STR(ui.labels().b[static_cast<int>(Button::Ok)].shrt, "Toggle");
    ui.on_button(Button::Ok, ButtonEvent::Short, 9375);
    CHECK_EQ(ui.rotate_buttons(), false);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 9400);
    ui.on_button(Button::Plus, ButtonEvent::Short, 9500);
    CHECK_EQ(ui.page(), Page::Graphs);
    Ui fresh;
    fresh.init(10000);
    CHECK_EQ(fresh.rotate_buttons(), false);
    fresh.set_rotate_buttons(true);
    for (uint32_t t = 10100; t <= 10500; t += 50)
        fresh.feed_gravity(orientation::Gravity{0, -1000, 0}, t);
    CHECK_EQ(fresh.rotation(), 2);
    fresh.goto_page(static_cast<uint8_t>(Page::Lines), 10600);
    fresh.on_button(Button::Plus, ButtonEvent::Short, 10700);
    CHECK_EQ(fresh.page(), Page::Home);   // rotation 2 with swapped keys: Plus walks back
}

static void test_rotated_fc_draft() {
    g_stub = {};
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 5000;
    Ui ui;
    ui.init(0);
    ui.tick(1000);
    ui.set_rotate_buttons(true);
    ui.set_rotation(2, 1100);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 1200);
    CHECK_EQ(ui.push_menu(Menu::Trigger, 1300), true);
    to_fc(ui, 1, 1350);
    ui.on_button(Button::Minus, ButtonEvent::Short, 1400);
    ui.on_button(Button::Ok, ButtonEvent::Short, 1500);
    ui.on_button(Button::Minus, ButtonEvent::Short, 1600);
    ui.on_button(Button::Minus, ButtonEvent::Long, 1700);
    CHECK_EQ(g_stub.fc_starts, 0);
    ui.on_button(Button::Ok, ButtonEvent::Short, 1800);
    ui.on_button(Button::Ok, ButtonEvent::Short, 1900);
    CHECK_EQ(g_stub.fc_starts, 0);
    ui.set_rotation(0, 1950);
    ui.on_button(Button::Ok, ButtonEvent::Short, 2000);
    CHECK_EQ(g_stub.fc_starts, 0);
    ui.on_button(Button::Ok, ButtonEvent::Short, 2100);
    CHECK_EQ(g_stub.fc_starts, 1);
    CHECK_EQ(g_stub.fc_start_mv, 10200);
    CHECK_EQ(g_stub.fc_confirmed, true);
}

static void test_fc_stages_in_four_rotations() {
    for (uint8_t rotation = 0; rotation < 4; ++rotation) {
        g_stub = {};
        g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
        Ui ui; ui.init(0);
        uint32_t now = 6000;
        ui.tick(now);
        ui.set_rotation(rotation, now);
        ui.goto_page(static_cast<uint8_t>(Page::Lines), now);
        CHECK_EQ(ui.push_menu(Menu::Trigger, now), true);
        to_fc(ui, 1, now);
        auto key = [&](Button b, ButtonEvent p = ButtonEvent::Short) { ui.on_button(b, p, now += 100); };
        auto snapshot = [&]() {
            while (ui.painting()) ui.tick(now);
            std::array<uint16_t, 240 * 240> expected;
            std::copy(std::begin(g_panel), std::end(g_panel), expected.begin());
            CHECK_EQ(capture_begin(ui), true);
            for (int strip = 0; strip < kCaptureStrips; ++strip) {
                const auto *pixels = capture_strip(ui, strip, now);
                CHECK_EQ(std::equal(pixels, pixels + kCaptureStripPixels,
                                    expected.begin() + strip * kCaptureStripPixels), true);
            }
            capture_end(ui, now);
            CHECK_EQ(ui.rotation(), rotation);
        };
        snapshot();
        key(Button::Plus); key(Button::Ok); // QC3 editor
        char label[24];
        label_text(label, ui.labels().b[int(Button::Minus)], label_max_chars(Button::Minus));
        CHECK_STR(label, "-/Big*");
        key(Button::Plus); key(Button::Plus, ButtonEvent::Long); key(Button::Plus, ButtonEvent::Hold);
        CHECK_EQ(g_stub.fc_starts, 0);
        snapshot();
        key(Button::Ok); key(Button::Ok);   // review, arm
        chord(ui, now);
        now += 700;
        key(Button::Ok);
        CHECK_EQ(g_stub.fc_starts, 0);       // chord invalidated the arm
        key(Button::Ok);
        CHECK_EQ(g_stub.fc_starts, 1);
        CHECK_EQ(g_stub.fc_start_mv, 10200); // same physical +/- meaning in all orientations
        CHECK_EQ(g_stub.fc_confirmed, true);
        ui.tick(now += 100);
        snapshot();                         // negotiating: no live adjustment
        g_stub.fc_state = int(fc::State::Active);
        g_stub.pm.vbus_mv = 10200;
        ui.tick(now += 100);
        key(Button::Minus);                 // draft 10V, held10.2V
        CHECK_EQ(g_stub.fc_retargets, 0);
        snapshot();
        key(Button::Ok); key(Button::Ok);
        CHECK_EQ(g_stub.fc_retargets, 0);
        snapshot();
        key(Button::Ok);
        CHECK_EQ(g_stub.fc_retargets, 1);
        CHECK_EQ(g_stub.fc_retarget_mv, 10000);
        key(Button::Back, ButtonEvent::Long);
        CHECK_EQ(g_stub.fc_stops, 1);
        CHECK_EQ(ui.ports_busy(), true);
        key(Button::Back);
        snapshot();                         // cleanup warning also captures after exit
        g_stub.pm.vbus_mv = 5000;
        for (int n = 0; n < 6; ++n) ui.tick(now += 100);
        CHECK_EQ(ui.ports_busy(), false);
    }
}

// A remote press is a logical key: plus = next/down, minus = previous/up, whatever the rotation and the
// Rotate buttons setting. A physical key keeps the rotated mapping, and the remote can never make the
// rotation gesture.
static void test_remote_keys_are_logical() {
    g_stub = {};
    Ui ui;
    ui.init(0);
    ui.tick(1000);
    ui.set_rotate_buttons(true);
    ui.set_rotation(2, 1100);
    CHECK_EQ(ui.rotation(), 2);

    // Each key goes to a fresh UI at rotation 2 with Rotate buttons on and the ring place it opens is compared. Remote plus
    // walks on (Charger -> Cable), as in the default orientation.
    auto pick = [](bool remote, Button key) {
        g_stub = {};
        Ui u;
        u.init(0);
        u.tick(1000);
        u.set_rotate_buttons(true);
        u.set_rotation(2, 1100);
        u.open_place(bench::Place::Charger, 1200);
        u.on_button(Button::Back, ButtonEvent::Short, 1250);    // out to the ring on Link
        if (remote) { u.on_remote_button(key, ButtonEvent::Short, 1300); u.on_remote_button(Button::Ok, ButtonEvent::Short, 1400); }
        else        { u.on_button(key, ButtonEvent::Short, 1300);        u.on_button(Button::Ok, ButtonEvent::Short, 1400); }
        return !u.ring_view() ? static_cast<int>(u.ring_position()) : -1;   // entered page opened from the ring
    };
    const int tools = static_cast<int>(ring::Pos::Tools);
    CHECK_EQ(pick(true, Button::Plus) == tools, true);    // remote plus = on (Link -> Tools)
    CHECK_EQ(pick(false, Button::Minus) == tools, true);  // physical minus at rotation 2 = on
    CHECK_EQ(pick(false, Button::Plus) == tools, false);  // physical plus at rotation 2 = back (Link -> Graph)
    CHECK_EQ(pick(true, Button::Minus) == pick(false, Button::Plus), true);   // remote minus = back, like physical plus

    // Remote plus walks the ring on (Numbers -> Graph) at rotation 2, where a physical plus walks back.
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 3000);
    ui.on_remote_button(Button::Plus, ButtonEvent::Short, 3100);
    CHECK_EQ(ui.page(), Page::Graphs);
    ui.on_remote_button(Button::Minus, ButtonEvent::Short, 3200);
    CHECK_EQ(ui.page(), Page::Lines);
    ui.on_button(Button::Plus, ButtonEvent::Short, 3300);
    CHECK_EQ(ui.page(), Page::Home);

    // Remote plus and minus together (overlapping long presses) are two logical keys, never the rotation gesture.
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 4000);
    ui.set_remote_pressed(Button::Plus, true, 4000);
    ui.set_remote_pressed(Button::Minus, true, 4000);
    ui.on_remote_button(Button::Minus, ButtonEvent::Long, 4500);
    ui.on_remote_button(Button::Plus, ButtonEvent::Long, 4500);
    ui.set_remote_pressed(Button::Plus, false, 4600);
    ui.set_remote_pressed(Button::Minus, false, 4600);
    ui.tick(4700);
    CHECK_EQ(ui.rotation(), 2);
    CHECK_EQ(ui.rotation_locked(), false);
    ui.tick(5000);
    CHECK_EQ(ui.lit(Button::Plus), false);
    CHECK_EQ(ui.lit(Button::Minus), false);

    // A remote key held while a physical one is pressed does not join it into a chord.
    ui.set_pressed(Button::Minus, true, 5100);
    ui.set_remote_pressed(Button::Plus, true, 5100);
    ui.on_button(Button::Minus, ButtonEvent::Long, 5600);
    CHECK_EQ(ui.rotation_locked(), false);
    ui.set_remote_pressed(Button::Plus, false, 5700);
    ui.set_pressed(Button::Minus, false, 5700);

    // The key that lights on the strip is the one that carries the action: remote plus at rotation 2 with
    // Rotate buttons lights the physical minus slot.
    ui.set_remote_pressed(Button::Plus, true, 6000);
    CHECK_EQ(ui.lit(Button::Minus), true);
    CHECK_EQ(ui.lit(Button::Plus), false);
    ui.set_rotation(0, 6050);                 // the rotation changes under a held remote key
    ui.set_remote_pressed(Button::Plus, false, 6100);
    ui.tick(6300);
    CHECK_EQ(ui.lit(Button::Minus), false);
    CHECK_EQ(ui.lit(Button::Plus), false);

    // Back and OK are the same key either way, and Back still counts as held for the reboot card.
    ui.set_remote_pressed(Button::Back, true, 7000);
    CHECK_EQ(ui.lit(Button::Back), true);
    ui.set_remote_pressed(Button::Back, false, 7010);
    ui.tick(7300);
    CHECK_EQ(ui.lit(Button::Back), false);

    // Rotation 0 with the setting on or off: logical equals physical.
    ui.set_rotation(0, 8000);
    ui.open_place(bench::Place::Charger, 8100);
    ui.on_button(Button::Back, ButtonEvent::Short, 8150);   // out to the ring on Link
    ui.on_remote_button(Button::Plus, ButtonEvent::Short, 8200);
    ui.on_remote_button(Button::Ok, ButtonEvent::Short, 8300);
    CHECK_EQ(ui.menu() == Menu::Tools, true);   // the Tools ring page
    CHECK_EQ(int(ui.ring_position()), int(ring::Pos::Tools));
}

// A live Ui turned into a rotation paints the same telemetry rail as one booted there: a turn leaves no rail cell of the
// old layout behind (the rail's cell signatures carry the edge and the position, so the reversed side rails repaint whole).
static void test_rail_after_turn_matches_fresh() {
    for (uint8_t to = 0; to < 4; ++to) {
        g_stub = {};
        g_stub.pm_online = true;
        g_stub.pm.vbus_mv = 20000;
        g_stub.pm.current_ma = 1830;
        g_stub.pm.power_mw = 36600;
        const auto settle = [](Ui &u, uint32_t t) { u.tick(t); while (u.painting()) u.tick(t); };
        Ui fresh;
        fresh.init(0);
        CHECK_EQ(fresh.goto_page(static_cast<uint8_t>(Page::Lines), 100), true);
        fresh.set_rotation(to ^ 1, 200);
        fresh.set_rotation(to, 300);
        settle(fresh, 6000);
        std::array<uint16_t, 240 * 240> want;
        std::copy(std::begin(g_panel), std::end(g_panel), want.begin());
        Ui turned;
        turned.init(0);
        CHECK_EQ(turned.goto_page(static_cast<uint8_t>(Page::Lines), 100), true);
        for (uint8_t r = 0; r < 4; ++r) {   // every other rotation first, painted out, then the one under test
            if (r == to) continue;
            turned.set_rotation(r, 200 + r);
            settle(turned, 1000 + r * 100);
        }
        turned.set_rotation(to, 2000);
        settle(turned, 6000);
        const Rect rail = compute_layout(orientation_for(to).edge, kSlotCenters, kSlotLens, kPanelThickness).opp_rail;
        int bad = 0;
        for (int y = rail.y; y < rail.y + rail.h; ++y)
            for (int x = rail.x; x < rail.x + rail.w; ++x) bad += g_panel[y * 240 + x] != want[y * 240 + x];
        if (bad) std::printf("  rotation %u: %d rail px differ from a fresh boot\n", unsigned(to), bad);
        CHECK_EQ(bad, 0);
    }
}

// QA 2026-12-05 (180 deg): the Trigger list's first frame lacked the held contract's bolt. A contract that turns held and
// Ready after the list painted must repaint its row: the settled panel equals a full repaint, in every rotation.
static void test_trigger_bolt_after_entry() {
    for (uint8_t rotation = 0; rotation < 4; ++rotation) {
        g_stub = {};
        g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 2;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 0, 5000, 5000, 3000, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 0, 9000, 9000, 3000, 27000};
        g_stub.cc = 1;
        Ui ui; ui.init(0);
        uint32_t now = 6000;
        ui.tick(now);
        ui.set_rotation(rotation, now);
        ui.goto_page(static_cast<uint8_t>(Page::Lines), now);
        CHECK_EQ(ui.push_menu(Menu::Trigger, now), true);
        while (ui.painting()) ui.tick(now);
        auto bolt_px = [] { int n = 0; for (uint16_t p : g_panel) n += p == kEnergy; return n; };
        CHECK_EQ(bolt_px(), 0);   // the charger still waking: no contract held yet
        g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.held = true; g_stub.sink.pos = 1; g_stub.sink.mv = 5000;
        for (int i = 0; i < 4; i++) ui.tick(now += 100);
        while (ui.painting()) ui.tick(now);
        std::array<uint16_t, 240 * 240> shown;
        std::copy(std::begin(g_panel), std::end(g_panel), shown.begin());
        CHECK_EQ(capture_begin(ui), true);
        int diff = 0;
        for (int strip = 0; strip < kCaptureStrips; ++strip) {
            const auto *pixels = capture_strip(ui, strip, now);
            for (int i = 0; i < kCaptureStripPixels; i++) diff += pixels[i] != shown[strip * kCaptureStripPixels + i];
        }
        capture_end(ui, now);
        CHECK_EQ(diff, 0);
        CHECK_EQ(bolt_px() > 10, true);
    }
}

// QA 2026-12-05 (180 deg): Trigger opened on a sleeping charger (no offers: the pick is the "PD offers" row) and the charger
// woke with its list and a held 5 V contract. The cursor showed on PD 5V but the pick stayed the old row: OK read a dim
// "Next" and the first frame had no bolt. Offers that arrive re-resolve the pick: the held contract's row, else the top.
static void test_trigger_offers_after_wake() {
    for (uint8_t rotation = 0; rotation < 4; ++rotation) {
        g_stub = {};
        g_stub.pm_online = true; g_stub.pm.vbus_mv = 0;
        g_stub.cc = 1;
        Ui ui; ui.init(0);
        uint32_t now = 6000;
        ui.tick(now);
        ui.set_rotation(rotation, now);
        ui.goto_page(static_cast<uint8_t>(Page::Lines), now);
        CHECK_EQ(ui.push_menu(Menu::Trigger, now), true);
        while (ui.painting()) ui.tick(now);
        CHECK_EQ(int(ui.trigger_page()->pick().kind), int(trig::Pick::NoPd));
        g_stub.pm.vbus_mv = 5000;   // awake: the offers and the held 5 V contract
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 2;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 0, 5000, 5000, 3000, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 0, 9000, 9000, 3000, 27000};
        g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.held = true; g_stub.sink.pos = 1; g_stub.sink.mv = 5000;
        for (int i = 0; i < 4; i++) ui.tick(now += 100);
        while (ui.painting()) ui.tick(now);
        if (const char *dir = std::getenv("K2_DUMP")) {   // tools/panel2png.py
            char path[256];
            std::snprintf(path, sizeof path, "%s/k2_trigger_woken_r%u.panel", dir, unsigned(rotation));
            if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, 240 * 240, f); std::fclose(f); }
        }
        const trig::Pick p = ui.trigger_page()->pick();
        CHECK_EQ(int(p.kind), int(trig::Pick::Pd));
        CHECK_EQ(int(p.index), 0);
        CHECK_EQ(ui.labels().b[int(Button::Ok)].dim, false);
        std::array<uint16_t, 240 * 240> shown;
        std::copy(std::begin(g_panel), std::end(g_panel), shown.begin());
        CHECK_EQ(capture_begin(ui), true);
        int diff = 0;
        for (int strip = 0; strip < kCaptureStrips; ++strip) {
            const auto *pixels = capture_strip(ui, strip, now);
            for (int i = 0; i < kCaptureStripPixels; i++) diff += pixels[i] != shown[strip * kCaptureStripPixels + i];
        }
        capture_end(ui, now);
        CHECK_EQ(diff, 0);
    }
}

// The contract already held at entry: the first settled frame wears the bolt, the cursor on its row.
static void test_trigger_bolt_held_at_entry() {
    for (uint8_t rotation = 0; rotation < 4; ++rotation) {
        g_stub = {};
        g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 2;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 0, 5000, 5000, 3000, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 0, 9000, 9000, 3000, 27000};
        g_stub.cc = 1;
        g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.held = true; g_stub.sink.pos = 1; g_stub.sink.mv = 5000;
        Ui ui; ui.init(0);
        uint32_t now = 6000;
        ui.tick(now);
        ui.set_rotation(rotation, now);
        ui.goto_page(static_cast<uint8_t>(Page::Lines), now);
        CHECK_EQ(ui.push_menu(Menu::Trigger, now), true);
        while (ui.painting()) ui.tick(now);
        int bolt = 0;
        for (uint16_t px : g_panel) bolt += px == kEnergy;
        CHECK_EQ(bolt > 10, true);
        CHECK_EQ(int(ui.trigger_page()->pick().kind), int(trig::Pick::Pd));
        CHECK_EQ(ui.labels().b[int(Button::Ok)].dim, false);
    }
}

int main() {
    test_trigger_bolt_after_entry();
    test_trigger_offers_after_wake();
    test_trigger_bolt_held_at_entry();
    test_rail_after_turn_matches_fresh();
    test_remote_keys_are_logical();
    test_native_menu_fonts();
    test_static_flow_indicator();
    test_viewport();
    test_captures_and_keys();
    test_lock_and_feed();
    test_settings_rotation_modes();
    test_rotation_prefs_persist();
    test_optional_rotated_buttons();
    test_autorotate_ok_cycles();
    test_rotated_fc_draft();
    test_fc_stages_in_four_rotations();
    return test_report("test_ui_rotation");
}
