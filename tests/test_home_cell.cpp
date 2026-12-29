// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Home v7 compositor: masks, sweep columns, the pixel under an item, text blending against the sweep,
// the wrapped repaint strip and the digit field's changed-character range.
#include <array>
#include <optional>
#include <string>
#include "fake_lcd.h"
#include "test_util.h"
#include "k2/ui/blend.hpp"
#include "k2/ui/font_aa.hpp"
#include "k2/ui/home_cell.hpp"
#include "k2/ui/pixel_sink.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/ui_viewport.hpp"

using namespace k2;
using namespace k2::home;
using home::link;   // the suite TU has more than one link

static constexpr uint16_t kBgC = 0x0000, kTint = 0x0123, kLine = 0x07E0, kCur = 0x4208, kInk = 0xFFFF;
// Fixed test geometries (the compositor is geometry-agnostic): a 70-row cell whose sweep reaches its bottom row, and a
// second cell under it.
static constexpr CellGeom kVoltCell{0, 69, 2, 69};
static constexpr CellGeom kAmpCell{72, 141, 74, 141};

static void test_arrow_masks() {
    // Up: a two pixel tip on the top row, the shaft only on the bottom row.
    CHECK_EQ(arrow_hit(0, 10, 0), 1);
    CHECK_EQ(arrow_hit(0, 11, 0), 1);
    CHECK_EQ(arrow_hit(0, 9, 0), 0);
    CHECK_EQ(arrow_hit(0, 8, 21), 1);
    CHECK_EQ(arrow_hit(0, 13, 21), 1);
    CHECK_EQ(arrow_hit(0, 7, 21), 0);
    CHECK_EQ(arrow_hit(0, 3, 9), 1);                  // head spans 16 px at its base
    CHECK_EQ(arrow_hit(0, 2, 9), 0);
    // The other three directions are quarter turns of it.
    CHECK_EQ(arrow_hit(1, 0, 10), 1);                 // left: tip on the left column
    CHECK_EQ(arrow_hit(1, 21, 8), 1);                 // shaft end on the right column
    CHECK_EQ(arrow_hit(2, 10, 21), 1);                // down: tip on the bottom row
    CHECK_EQ(arrow_hit(2, 8, 0), 1);
    CHECK_EQ(arrow_hit(3, 21, 10), 1);                // right: tip on the right column
    CHECK_EQ(arrow_hit(3, 0, 8), 1);
    CHECK_EQ(arrow_hit(0, -1, 0), 0);
    CHECK_EQ(arrow_hit(0, 22, 0), 0);
}

static void test_arrow_follows_rotation() {
    CHECK_EQ(arrow_dir(true, 0), 0);                  // forward at rotation 0 points up
    CHECK_EQ(arrow_dir(false, 0), 2);
    CHECK_EQ(arrow_dir(true, 1), 1);
    CHECK_EQ(arrow_dir(true, 2), 2);
    CHECK_EQ(arrow_dir(false, 3), 1);
}

static void test_warn_mask() {
    CHECK_EQ(warn_hit(5, 0), 1);                      // apex
    CHECK_EQ(warn_hit(4, 0), 0);
    CHECK_EQ(warn_hit(0, 10), 1);                     // base corners
    CHECK_EQ(warn_hit(10, 10), 1);
    CHECK_EQ(warn_hit(0, 5), 0);
    CHECK_EQ(warn_hit(5, 5), 2);                      // the exclamation stem
    CHECK_EQ(warn_hit(5, 7), 1);                      // gap between stem and dot
    CHECK_EQ(warn_hit(5, 8), 2);                      // the dot
    CHECK_EQ(warn_hit(11, 10), 0);
}

static void test_link_item() {
    int line = 0, sand = 0;
    for (int y = 0; y < kLinkBox; y++)
        for (int x = 0; x < kLinkBox; x++) {
            line += link_hit(3, x, y) == 1;
            sand += link_hit(3, x, y) == 2;
            CHECK_EQ(link_hit(1, x, y) != 2 && link_hit(2, x, y) != 2, true);   // only the hourglass has sand
            CHECK_EQ(link_hit(0, x, y), 0);                                     // None draws nothing
        }
    CHECK_EQ(line > 8 && sand > 2, true);
    CHECK_EQ(link_hit(2, -1, 0), 0);
    CHECK_EQ(link_hit(2, kLinkBox, 0), 0);
    // An item composes the glass and the sand in their own inks, inside its 12 x 12 box only.
    const Item it[] = {link(20, 10, 3, 0x1111, 0x2222)};
    Cell c;
    c.bg = 0x0ABC;
    c.items = it;
    uint16_t row[kW];
    int glass = 0, fillc = 0, other = 0;
    for (int y = 8; y < 24; y++) {
        compose_row(c, y, 0, kW - 1, row);
        for (int x = 0; x < kW; x++) {
            const bool inside = x >= 20 && x < 20 + kLinkBox && y >= 10 && y < 10 + kLinkBox;
            if (!inside) { other += row[x] != 0x0ABC; continue; }
            glass += row[x] == 0x1111;
            fillc += row[x] == 0x2222;
        }
    }
    CHECK_EQ(glass, line);
    CHECK_EQ(fillc, sand);
    CHECK_EQ(other, 0);
}

// In a landscape rotation the stretch widens the fills around the PC-link icon, but the icon stays a native 12 x 12.
static void test_link_item_native_in_landscape() {
    const Item it[] = {link(20, 10, 3, 0x1111, 0x2222)};
    Cell c;
    c.bg = 0x0ABC;
    c.items = it;
    c.x0 = 0; c.x1 = 223;
    c.geom = kVoltCell;
    for (auto &p : g_panel) p = 0;
    ContentViewport viewport({0, 16, 240, 224});
    paint(c, 0, 0, 223, 69);
    const Rect m = ContentViewport::native_rect({20, 10, kLinkBox, kLinkBox});
    int bad = 0, glass = 0, sand = 0;
    for (int y = 0; y < LCD_HEIGHT; y++)
        for (int x = 0; x < LCD_WIDTH; x++) {
            const uint16_t p = g_panel[y * LCD_WIDTH + x];
            const bool in = x >= m.x && x < m.x + kLinkBox && y >= m.y && y < m.y + kLinkBox;
            const int h = in ? link_hit(3, x - m.x, y - m.y) : 0;
            glass += p == 0x1111;
            sand += p == 0x2222;
            if (h == 1 && p != 0x1111) bad++;
            if (h == 2 && p != 0x2222) bad++;
            if (h == 0 && (p == 0x1111 || p == 0x2222)) bad++;
        }
    int line = 0, fillc = 0;
    for (int y = 0; y < kLinkBox; y++)
        for (int x = 0; x < kLinkBox; x++) { line += link_hit(3, x, y) == 1; fillc += link_hit(3, x, y) == 2; }
    CHECK_EQ(bad, 0);
    CHECK_EQ(glass, line);
    CHECK_EQ(sand, fillc);
}

static void test_sweep_cursor_and_load() {
    Sweep s;
    CHECK_EQ(s.step(7), 0);
    CHECK_EQ(s.rows[0], 7);
    CHECK_EQ(s.cursor, 1);
    for (int i = 1; i < kCols; i++) s.step(static_cast<uint8_t>(i));
    CHECK_EQ(s.cursor, 0);                            // wrapped
    CHECK_EQ(s.step(9), 0);
    CHECK_EQ(s.rows[0], 9);

    const uint8_t lv[3] = {4, 5, 6};
    s.load(lv);
    CHECK_EQ(s.rows[0], 4);
    CHECK_EQ(s.rows[2], 6);
    CHECK_EQ(s.rows[3], 0);
    CHECK_EQ(s.cursor, 3);
    uint8_t many[kCols];
    for (auto &m : many) m = 1;
    s.load(many);
    CHECK_EQ(s.cursor, 0);                            // all columns loaded: the cursor wraps to the oldest
    CHECK_EQ(s.rows[kCols - 1], 1);
    s.load(std::span<const uint8_t>(many, kCols - 1));
    CHECK_EQ(s.cursor, kCols - 1);                    // no column is held back ahead of the cursor
}

static void test_strip_wraps() {
    Strip a = strip_of(10);
    CHECK_EQ(a.n, 1);
    CHECK_EQ(a.r[0].x0, 24);
    CHECK_EQ(a.r[0].x1, x_of_col(11));                // column 10 (the level) and 11 (the new cursor line)
    Strip b = strip_of(kCols - 1);                    // column 109, then the cursor line wraps to column 0
    CHECK_EQ(b.n, 2);
    CHECK_EQ(b.r[0].x0, x_of_col(109));
    CHECK_EQ(b.r[0].x1, 223);
    CHECK_EQ(b.r[1].x0, 4);
    CHECK_EQ(b.r[1].x1, x_of_col(0));
    CHECK_EQ(strip_of(kCols - 2).n, 1);               // 108 and 109 still fit...
    CHECK_EQ(strip_of(kCols - 2, 2).n, 2);            // ...the cursor line of two steps wraps to column 0
    Strip c = strip_of(10, 3);                        // three steps in a row: columns 10..13
    CHECK_EQ(c.n, 1);
    CHECK_EQ(c.r[0].x0, x_of_col(10));
    CHECK_EQ(c.r[0].x1, x_of_col(13));
}

static Cell sweep_cell(Sweep &sw) {
    Cell c;
    c.geom = kVoltCell;
    c.bg = kBgC;
    c.sweep = true;
    c.tint = kTint;
    c.line = kLine;
    c.cursor_line = kCur;
    c.sw = &sw;
    return c;
}

static void test_bg_at_sweep_columns() {
    Sweep sw;
    sw.cursor = 20;
    sw.rows[10] = 5;
    sw.rows[20] = 6;                                  // the old trace under the cursor column
    sw.rows[21] = 9;                                  // ahead of the cursor: kept, not blanked
    sw.rows[30] = 3;
    const Cell c = sweep_cell(sw);
    const int x = x_of_col(10);
    CHECK_EQ(bg_at(c, x, 69), kTint);                 // bottom sweep row: level 1 of 5
    CHECK_EQ(bg_at(c, x + 1, 66), kTint);             // both pixels of the 2 px column
    CHECK_EQ(bg_at(c, x, 65), kLine);                 // k == rows: the 1 px top line
    CHECK_EQ(bg_at(c, x, 64), kBgC);
    CHECK_EQ(bg_at(c, x, 1), kBgC);                   // above the sweep rows
    CHECK_EQ(bg_at(c, 3, 69), kBgC);                  // left of the first column
    CHECK_EQ(bg_at(c, x_of_col(9), 69), kBgC);        // no sample
    CHECK_EQ(bg_at(c, x_of_col(20), 40), kCur);       // left pixel of the cursor column
    CHECK_EQ(bg_at(c, x_of_col(20) + 1, 40), kBgC);   // the right pixel keeps the old trace: rows[20] = 6, k = 30
    CHECK_EQ(bg_at(c, x_of_col(20) + 1, 69), kTint);
    CHECK_EQ(bg_at(c, x_of_col(20), 1), kBgC);        // the cursor line stays inside the sweep rows
    CHECK_EQ(bg_at(c, x_of_col(21), 69), kTint);      // no blank gap ahead of the cursor: the old trace stays
    CHECK_EQ(bg_at(c, x_of_col(21), 61), kLine);
    CHECK_EQ(bg_at(c, x_of_col(23), 69), kBgC);       // (no sample there)
    CHECK_EQ(bg_at(c, x_of_col(30), 69), kTint);
    // Wrap: the cursor at 109 draws its line in the last column, column 0 keeps its trace.
    sw.cursor = 109;
    sw.rows[0] = 9;
    CHECK_EQ(bg_at(c, x_of_col(0), 69), kTint);
    CHECK_EQ(bg_at(c, x_of_col(109), 40), kCur);
    // An inverted cell draws no sweep at all.
    Cell inv = c;
    inv.sweep = false;
    inv.bg = 0xF800;
    CHECK_EQ(bg_at(inv, x, 69), 0xF800);
}

static uint16_t expect_blend(uint16_t fg, uint16_t bg, unsigned cov) {
    return cov == 0 ? bg : cov >= 15 ? fg : blend565(fg, bg, cov);
}

static void test_text_blends_against_the_sweep() {
    Sweep sw;
    sw.cursor = 100;
    for (int i = 0; i < 90; i++) sw.rows[i] = static_cast<uint8_t>(10 + i % 30);
    const Cell flat = [] { Cell c; c.geom = kVoltCell; c.bg = kBgC; return c; }();
    Cell swept = sweep_cell(sw);

    const Font &f = font_24;
    const std::string_view s = "5.1";
    const Item items[1] = {text(f, 30, 20, s, kInk)};
    swept.items = items;
    Cell plain = flat;
    plain.items = items;

    uint16_t kCov[16];
    for (unsigned a = 0; a < 16; a++) kCov[a] = static_cast<uint16_t>(a);
    uint16_t full_s[kW], full_p[kW], part[kW];
    int partial_pixels = 0;
    for (int y = 18; y < 20 + f.height + 1; y++) {
        compose_row(swept, y, 0, kW - 1, full_s);
        compose_row(plain, y, 0, kW - 1, full_p);
        uint16_t cov[kW] = {};
        const int ty = y - 20;
        if (ty >= 0 && ty < f.height) render_row(f, s, ty, kCov, cov + 30, static_cast<int>(s.size()) * f.adv);
        for (int x = 0; x < kW; x++) {
            CHECK_EQ(full_p[x], expect_blend(kInk, kBgC, cov[x]));
            CHECK_EQ(full_s[x], expect_blend(kInk, bg_at(swept, x, y), cov[x]));
            if (cov[x] > 0 && cov[x] < 15) partial_pixels++;
        }
        // A clipped range returns the same pixels as the full row.
        compose_row(swept, y, 33, 61, part);
        for (int x = 33; x <= 61; x++) CHECK_EQ(part[x - 33], full_s[x]);
    }
    CHECK_EQ(partial_pixels > 20, 1);                 // the test saw anti-aliased edge pixels
}

static void test_items_layer_in_order() {
    Sweep sw;
    const Item items[3] = {
        fill(10, 5, 20, 3, 0x1111),
        fill(15, 6, 4, 1, 0x2222),                    // later item wins
        text(font_16, 12, 5, " ", kInk),              // a space paints nothing
    };
    Cell c = sweep_cell(sw);
    c.sweep = false;
    c.items = items;
    uint16_t row[kW];
    compose_row(c, 6, 0, kW - 1, row);
    CHECK_EQ(row[9], kBgC);
    CHECK_EQ(row[10], 0x1111);
    CHECK_EQ(row[15], 0x2222);
    CHECK_EQ(row[18], 0x2222);
    CHECK_EQ(row[19], 0x1111);
    CHECK_EQ(row[29], 0x1111);
    CHECK_EQ(row[30], kBgC);
    compose_row(c, 8, 0, kW - 1, row);
    CHECK_EQ(row[12], kBgC);                          // below the fill
    // Clipping a fill at the edges of the requested range.
    uint16_t cut[8];
    compose_row(c, 5, 8, 15, cut);
    CHECK_EQ(cut[0], kBgC);
    CHECK_EQ(cut[2], 0x1111);
    CHECK_EQ(cut[7], 0x1111);
}

static void test_arrow_and_warn_items() {
    const Item items[2] = {arrow(50, 100, 0, 0x1357), warn(10, 74, 0x2468, 0x0001)};
    Cell c;
    c.geom = kAmpCell;
    c.bg = kBgC;
    c.items = items;
    uint16_t row[kW];
    compose_row(c, 100, 0, kW - 1, row);              // the arrow's top row
    CHECK_EQ(row[50 + 10], 0x1357);
    CHECK_EQ(row[50 + 9], kBgC);
    compose_row(c, 74 + 5, 0, kW - 1, row);           // the warning's stem row
    CHECK_EQ(row[10 + 5], 0x0001);
    CHECK_EQ(row[10 + 3], 0x2468);
}

static void test_paint_streams_the_composed_rows() {
    Sweep sw;
    sw.cursor = 50;
    for (int i = 0; i < 40; i++) sw.rows[i] = static_cast<uint8_t>(5 + i);
    const Item items[1] = {text(font_16, 8, 6, "VBUS", kInk)};
    Cell c = sweep_cell(sw);
    c.items = items;
    for (auto &p : g_panel) p = 0xAAAA;
    const unsigned before = g_lcd_windows;
    paint(c, 4, 2, 60, 30);
    CHECK_EQ(g_lcd_windows - before, 1);
    uint16_t row[kW];
    for (int y = 2; y <= 30; y++) {
        compose_row(c, y, 4, 60, row);
        for (int x = 4; x <= 60; x++) CHECK_EQ(g_panel[y * LCD_WIDTH + x], row[x - 4]);
    }
    CHECK_EQ(g_panel[1 * LCD_WIDTH + 10], 0xAAAA);    // nothing outside the rectangle
    CHECK_EQ(g_panel[2 * LCD_WIDTH + 61], 0xAAAA);
    // The rectangle is clipped to the cell rows.
    for (auto &p : g_panel) p = 0xAAAA;
    paint(c, 0, 60, 223, 100);
    CHECK_EQ(g_panel[69 * LCD_WIDTH + 100] != 0xAAAA, 1);
    CHECK_EQ(g_panel[70 * LCD_WIDTH + 100], 0xAAAA);
}

// Rows no item or sweep inks go out as one solid stream: the same pixels as composing them, in portrait and through the stretched
// landscape viewport. The reference cell is the same cell under a full-cell fill of its own base colour, which inks every row
// (the composed path) and changes no pixel.
static void test_solid_rows_stream_as_fills() {
    Sweep sw;
    sw.cursor = 30;
    for (int i = 0; i < 30; i++) sw.rows[i] = static_cast<uint8_t>(3 + i % 20);
    const uint16_t bg = 0x0ABC;
    const Item fast[] = {fill(10, 5, 30, 3, 0x1234), text(font_16, 8, 20, "20V", kInk), badge_text(font_16, 120, 40, 40, 14, "OK", 0x5555),
                         arrow(180, 45, 1, 0x07E0, 16), warn(60, 58, 0xF800, 0x0001), link(200, 2, 2, 0x1111, 0x2222)};
    Item ref[1 + sizeof fast / sizeof fast[0]];
    for (size_t i = 0; i < sizeof fast / sizeof fast[0]; i++) ref[i + 1] = fast[i];
    struct R { int x0, y0, x1, y1; };
    static constexpr R kRects[] = {{0, 0, kW - 1, 69}, {150, 10, 170, 60}, {0, 30, kW - 1, 30}, {0, 8, 100, 19}, {130, 0, kW - 1, 69}};
    for (int sweep = 0; sweep < 2; sweep++)
        for (int land = 0; land < 2; land++)
            for (const R &r : kRects) {
                Cell a;
                a.geom = kVoltCell;
                a.bg = bg;
                a.tint = kTint; a.line = kLine; a.cursor_line = kCur;
                a.sweep = sweep != 0;
                a.sw = sweep ? &sw : nullptr;
                a.sweep_x0 = 140;
                Cell b = a;
                ref[0] = fill(0, 0, sweep ? 140 : kW, 70, bg);   // never over the sweep (x140..): the sweep inks its own rows
                a.items = ref;
                b.items = fast;
                std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> want;
                {
                    std::optional<ContentViewport> vp;
                    if (land) vp.emplace(Rect{0, 16, 240, 224});
                    for (auto &p : g_panel) p = 0xAAAA;
                    paint(a, r.x0, r.y0, r.x1, r.y1);
                    std::copy_n(g_panel, want.size(), want.begin());
                    for (auto &p : g_panel) p = 0xAAAA;
                    paint(b, r.x0, r.y0, r.x1, r.y1);
                }
                int bad = 0;
                for (size_t i = 0; i < want.size(); i++) bad += g_panel[i] != want[i];
                CHECK_EQ(bad, 0);
                if (bad) std::printf("  sweep=%d land=%d rect %d,%d..%d,%d\n", sweep, land, r.x0, r.y0, r.x1, r.y1);
                // The budget weighs the same rows: the reference pays every row whole, the cell a quarter for its empty ones.
                int ca = 0, cb = 0;
                const int na = slice_rows(a, r.x0, r.y0, r.x1, r.y1, 1 << 30, ca), nb = slice_rows(b, r.x0, r.y0, r.x1, r.y1, 1 << 30, cb);
                CHECK_EQ(na, r.y1 - r.y0 + 1);
                CHECK_EQ(nb, na);
                CHECK_EQ(ca, (r.x1 - r.x0 + 1) * na);
                CHECK_EQ(cb <= ca, true);
            }
    // Rows the item boxes leave empty are cheap: rows 9..19 between the fill and the text hold nothing at x0..100.
    Cell c;
    c.geom = kVoltCell;
    c.bg = bg;
    c.items = fast;
    int cost = 0;
    CHECK_EQ(slice_rows(c, 0, 9, 100, 19, 1 << 30, cost), 11);
    CHECK_EQ(cost, 11 * ((101 + 3) / 4));
    CHECK_EQ(slice_rows(c, 0, 9, 100, 19, 3 * 26, cost), 3);   // the units bound the rows
    CHECK_EQ(slice_rows(c, 0, 9, 100, 19, 1, cost), 1);        // never fewer than one
}

// A screenshot renders the page once per 6-row strip: the stretched cell composes the rows the strip keeps, not all of them
// (Home at 90 deg blocked the loop 4.9 s a screenshot), and each strip equals those rows of the panel paint.
namespace {
uint16_t g_shot_rows[LCD_WIDTH * 6];
PixelSink g_shot;
uint32_t g_shot_px;
void shot_begin(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) { g_shot.window(x0, y0, x1, y1); }
void shot_pixels(const uint16_t *px, uint32_t n) { g_shot_px += n; g_shot.push(px, n); }
void shot_fill(uint16_t c, uint32_t n) { g_shot_px += n; g_shot.fill(c, n); }
void shot_band(uint16_t *first, uint16_t *last) {
    *first = static_cast<uint16_t>(g_shot.first_row());
    *last = static_cast<uint16_t>(g_shot.last_row());
}
constexpr lcd::Sink kShot = {shot_begin, shot_pixels, shot_fill, shot_band};
}  // namespace

static void test_stretched_paint_keeps_to_the_capture_band() {
    const Item items[] = {fill(10, 5, 30, 3, 0x1234), text(font_16, 8, 20, "20V", kInk), badge_text(font_16, 120, 40, 40, 14, "OK", 0x5555),
                          arrow(180, 45, 1, 0x07E0, 16), warn(60, 58, 0xF800, 0x0001), link(200, 2, 2, 0x1111, 0x2222)};
    Cell c;
    c.geom = kVoltCell;
    c.bg = 0x0ABC;
    c.items = items;
    for (auto &p : g_panel) p = 0xAAAA;
    {
        ContentViewport viewport({0, 16, 240, 224});
        paint(c, 0, 0, 223, 69);
    }
    int bad = 0, over = 0;
    uint32_t sent = 0;
    for (int y0 = 0; y0 < LCD_HEIGHT; y0 += 6) {
        for (auto &p : g_shot_rows) p = 0xAAAA;
        g_shot.attach(g_shot_rows, LCD_WIDTH, y0, 6);
        g_shot_px = 0;
        lcd::set_sink(&kShot);
        {
            ContentViewport viewport({0, 16, 240, 224});
            paint(c, 0, 0, 223, 69);
        }
        lcd::set_sink(nullptr);
        over += g_shot_px > LCD_WIDTH * 6u;
        sent += g_shot_px;
        for (int i = 0; i < LCD_WIDTH * 6; i++) bad += g_shot_rows[i] != g_panel[y0 * LCD_WIDTH + i];
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(over, 0);
    CHECK_EQ(sent > 0, true);
}

// 2c: a ledger row's sweep uses 66 columns (x4..135), a smaller arrow samples the 22 px mask, and a narrow cell never
// paints outside its columns.
static void test_ledger_sweep_and_narrow_cell() {
    Sweep s;
    s.n = kLedgerCols;
    for (int i = 0; i < kLedgerCols; i++) s.step(1);
    CHECK_EQ(s.cursor, 0);                            // wrapped after 66 columns
    uint8_t many[kCols];
    for (auto &m : many) m = 2;
    s.load(many);
    CHECK_EQ(s.cursor, 0);                            // capped at 66
    CHECK_EQ(s.rows[kLedgerCols], 0);
    Strip w = strip_of(kLedgerCols - 1, 1, kLedgerCols);
    CHECK_EQ(w.n, 2);
    CHECK_EQ(w.r[0].x1, x_of_col(kLedgerCols - 1) + 1);   // x135: inside the ledger column
    CHECK_EQ(w.r[1].x0, 4);

    Cell c = sweep_cell(s);
    c.x0 = 0;
    c.x1 = kLedgerX1;
    s.rows[kLedgerCols - 1] = 9;
    s.cursor = 3;
    CHECK_EQ(bg_at(c, x_of_col(kLedgerCols - 1), 69), kTint);
    {
        Sweep t = s;
        t.rows[kLedgerCols] = 9;                      // a stale value past n is never shown
        Cell d = c;
        d.sw = &t;
        CHECK_EQ(bg_at(d, x_of_col(kLedgerCols), 69), kBgC);
    }
    for (auto &p : g_panel) p = 0xAAAA;
    paint(c, 0, 60, kW - 1, 69);
    CHECK_EQ(g_panel[69 * LCD_WIDTH + kLedgerX1] != 0xAAAA, 1);
    CHECK_EQ(g_panel[69 * LCD_WIDTH + kLedgerX1 + 1], 0xAAAA);   // the vertical rule and the cards stay untouched

    // A 13 px arrow: the scaled mask keeps the tip on the top row and the shaft on the bottom row.
    const Item items[1] = {arrow(50, 100, 0, 0x1357, 13)};
    Cell a;
    a.geom = kAmpCell;
    a.bg = kBgC;
    a.items = items;
    uint16_t row[kW];
    compose_row(a, 100, 0, kW - 1, row);
    CHECK_EQ(row[50 + 6], 0x1357);
    CHECK_EQ(row[50], kBgC);
    compose_row(a, 112, 0, kW - 1, row);
    CHECK_EQ(row[50 + 6], 0x1357);
    compose_row(a, 113, 0, kW - 1, row);              // below the 13 px box
    for (int x = 50; x < 63; x++) CHECK_EQ(row[x], kBgC);
    CHECK_EQ(arrow_box(items[0]), 13);
    CHECK_EQ(arrow_box(arrow(0, 0, 0, 0)), kArrowBox);
}

static void test_digit_field_changed_range() {
    DigitField f;
    f.init(font_64, 38, 24, 5);
    int16_t a = 0, b = 0;
    CHECK_EQ(f.set("5.123", a, b), 1);                // first draw: the whole field
    CHECK_EQ(a, 38);
    CHECK_EQ(b, 38 + 5 * 32 - 1);
    CHECK_EQ(f.set("5.123", a, b), 0);                // nothing changed
    CHECK_EQ(f.set("5.124", a, b), 1);                // the last digit
    CHECK_EQ(a, 38 + 4 * 32);
    CHECK_EQ(b, 38 + 5 * 32 - 1);
    CHECK_EQ(f.set("5.224", a, b), 1);                // an inner digit only
    CHECK_EQ(a, 38 + 2 * 32);
    CHECK_EQ(b, 38 + 3 * 32 - 1);
    CHECK_EQ(f.set("6.230", a, b), 1);                // first and last change: one span from first to last
    CHECK_EQ(a, 38);
    CHECK_EQ(b, 38 + 5 * 32 - 1);
    CHECK_EQ(f.set("9.9", a, b), 1);                  // right aligned and padded
    CHECK_STR(std::string(f.view()).c_str(), "  9.9");
    f.invalidate();
    CHECK_EQ(f.set("  9.9", a, b), 1);
    CHECK_EQ(a, 38);
    CHECK_EQ(f.right(), 38 + 5 * 32 - 1);
}

// The strip a late sweep repaint covers: the steps taken since the painted count, a whole lap or more being the full strip
// (ROADMAP: Home sweep strip may lose a lap). The cursor alone wraps every n steps, so a lag of n read as 0 and n + 3 as 3.
static void test_catch_up_counts_laps() {
    home::Sweep s;
    s.n = 10;
    const uint16_t painted = s.steps;
    for (int i = 0; i < 10; i++) s.step(1);
    CHECK_EQ(int(s.cursor), 0);                                          // a whole lap: the cursor is back where it was painted
    CHECK_EQ(home::catch_up_steps(painted, s.steps, s.n), 10);           // and the whole strip is due
    for (int i = 0; i < 3; i++) s.step(1);
    CHECK_EQ(home::catch_up_steps(painted, s.steps, s.n), 10);
    CHECK_EQ(home::catch_up_steps(uint16_t(s.steps - 2), s.steps, s.n), 2);
    CHECK_EQ(home::catch_up_steps(s.steps, s.steps, s.n), 0);
    CHECK_EQ(home::catch_up_steps(0xFFFF, 1, 110), 2);                   // the count wraps
    const home::Strip st = home::strip_of(3, 10, 10);                    // a full strip covers every column
    CHECK_EQ(st.n, 2);
    CHECK_EQ(int(st.r[0].x0), int(home::x_of_col(3)));
    CHECK_EQ(st.r[1].x1 >= home::x_of_col(3) ? 1 : 0, 1);
}

int main() {
    test_catch_up_counts_laps();
    test_arrow_masks();
    test_arrow_follows_rotation();
    test_warn_mask();
    test_sweep_cursor_and_load();
    test_strip_wraps();
    test_bg_at_sweep_columns();
    test_text_blends_against_the_sweep();
    test_items_layer_in_order();
    test_arrow_and_warn_items();
    test_link_item();
    test_link_item_native_in_landscape();
    test_paint_streams_the_composed_rows();
    test_solid_rows_stream_as_fills();
    test_stretched_paint_keeps_to_the_capture_band();
    test_ledger_sweep_and_narrow_cell();
    test_digit_field_changed_range();
    return test_report("test_home_cell");
}
