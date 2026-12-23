// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Home measurement cell compositor: a cell is a base colour, an optional patient-monitor sweep
// behind it, and an ordered list of items (fills, text, arrows, the warning triangle) drawn over it.
// Text blends its anti-aliased edge against the pixel underneath, so digits can sit on the sweep and
// survive a column passing under them. No framebuffer: one row of at most 224 pixels is composed on the
// stack and streamed. compose_row() is pure and host-tested (tests/test_home_cell.cpp); paint() streams
// through lcd:: (so the erase pass, the rotated-layout viewport and the host capture all see it).
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include "k2/core/strpack.hpp"
#include "k2/ui/font_aa.hpp"
#include "k2/ui/home_model.hpp"
#include "k2/ui/ui_layout.hpp"

namespace k2::home {

// ---- items -----------------------------------------------------------------------------------
enum class ItemKind : uint8_t { Fill, Text, Arrow, Warn, Link };

constexpr int kArrowBox = 22;     // flow arrow box, px
constexpr int kWarnBox = 11;      // warning triangle box, px
constexpr int kLinkBox = 12;      // PC-link icon box, px (ui_icons kIconSize)

struct Item {
    ItemKind kind = ItemKind::Fill;
    uint8_t aux = 0;              // Arrow: 0 up, 1 left, 2 down, 3 right (screen); Link: pclink::State
    int16_t x = 0, y = 0;         // Fill: top-left; Text: pen x and line-box top (or badge box when w,h > 0)
    int16_t w = 0, h = 0;         // Fill size; Text: >0 centers ink inside badge box (x,y,w,h); Arrow: box size in w
    uint16_t color = 0;           // Fill colour, Text foreground, Arrow colour, Warn triangle colour
    uint16_t ink = 0;             // Warn: the exclamation mark; Link: the hourglass sand
    const Font *font = nullptr;
    std::string_view text;        // Text: points at storage the page keeps alive while the item is painted
};

[[gnu::noinline]] constexpr Item fill(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
    Item i;
    i.kind = ItemKind::Fill; i.x = x; i.y = y; i.w = w; i.h = h; i.color = color;
    return i;
}
[[gnu::noinline]] constexpr Item text(const Font &f, int16_t x, int16_t top, std::string_view s, uint16_t color) {
    Item i;
    i.kind = ItemKind::Text; i.x = x; i.y = top; i.font = &f; i.text = s; i.color = color;
    return i;
}
[[gnu::noinline]] constexpr Item badge_text(const Font &f, int16_t bx, int16_t by, int16_t bw, int16_t bh, std::string_view s, uint16_t color) {
    Item i;
    i.kind = ItemKind::Text; i.x = bx; i.y = by; i.w = bw; i.h = bh; i.font = &f; i.text = s; i.color = color;
    return i;
}
constexpr Item arrow(int16_t x, int16_t y, uint8_t aux, uint16_t color, int16_t size = 0) {
    Item i;
    i.kind = ItemKind::Arrow; i.x = x; i.y = y; i.aux = aux; i.color = color; i.w = size;
    return i;
}
// The same items built straight into their slot (the caller's `it[n++]`): `it[n++] = fill(...)` keeps one 28 B return temporary per call
// site alive in the caller's frame (measured: 9 in HomePage::paint_qty, about 250 B of a 1000 B frame).
[[gnu::noinline]] inline void set_fill(Item &i, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
    i = {};
    i.kind = ItemKind::Fill; i.x = x; i.y = y; i.w = w; i.h = h; i.color = color;
}
[[gnu::noinline]] inline void set_text(Item &i, const Font &f, int16_t x, int16_t top, std::string_view s, uint16_t color) {
    i = {};
    i.kind = ItemKind::Text; i.x = x; i.y = top; i.font = &f; i.text = s; i.color = color;
}
[[gnu::noinline]] inline void set_badge_text(Item &i, const Font &f, int16_t bx, int16_t by, int16_t bw, int16_t bh, std::string_view s, uint16_t color) {
    i = {};
    i.kind = ItemKind::Text; i.x = bx; i.y = by; i.w = bw; i.h = bh; i.font = &f; i.text = s; i.color = color;
}
[[gnu::noinline]] inline void set_arrow(Item &i, int16_t x, int16_t y, uint8_t aux, uint16_t color, int16_t size = 0) {
    i = {};
    i.kind = ItemKind::Arrow; i.x = x; i.y = y; i.aux = aux; i.color = color; i.w = size;
}
[[gnu::noinline]] inline void set_warn(Item &i, int16_t x, int16_t y, uint16_t color, uint16_t ink) {
    i = {};
    i.kind = ItemKind::Warn; i.x = x; i.y = y; i.color = color; i.ink = ink;
}
[[gnu::noinline]] inline void set_link(Item &i, int16_t x, int16_t y, uint8_t state, uint16_t color, uint16_t sand) {
    i = {};
    i.kind = ItemKind::Link; i.x = x; i.y = y; i.aux = state; i.color = color; i.ink = sand;
}
constexpr int arrow_box(const Item &i) { return i.w > 0 ? i.w : kArrowBox; }
constexpr Item warn(int16_t x, int16_t y, uint16_t color, uint16_t ink) {
    Item i;
    i.kind = ItemKind::Warn; i.x = x; i.y = y; i.color = color; i.ink = ink;
    return i;
}
// The PC-link icon of state `state` (a pclink::State value, 1..3): socket / monitor / hourglass, `color` the glass, `sand` the fill.
constexpr Item link(int16_t x, int16_t y, uint8_t state, uint16_t color, uint16_t sand) {
    Item i;
    i.kind = ItemKind::Link; i.x = x; i.y = y; i.aux = state; i.color = color; i.ink = sand;
    return i;
}

// ---- masks -----------------------------------------------------------------------------------
// Arrow direction on the screen from the physical flow: forward (toward the top port) points up at
// rotation 0; each quarter turn of the device turns the arrow with the ports.
constexpr uint8_t arrow_dir(bool toward_top, uint8_t rotation) { return static_cast<uint8_t>((rotation + (toward_top ? 0 : 2)) & 3); }
// Is pixel (x, y) of the 22 x 22 arrow / dash box inked? `aux` as in Item.
bool arrow_hit(uint8_t aux, int x, int y);
// 0 = outside, 1 = triangle body, 2 = the exclamation mark, for pixel (x, y) of the 11 x 11 box.
int warn_hit(int x, int y);
// 0 = outside, 1 = the icon's line, 2 = the hourglass sand (state 3 only), for pixel (x, y) of the 12 x 12 link box.
int link_hit(uint8_t state, int x, int y);

// ---- sweep -----------------------------------------------------------------------------------
// Column heights (rows above the sweep bottom, 0 = no sample) of one cell and the cursor that wraps
// over them. The cursor is a thin line (1 px) in the column about to be written; the old trace stays
// beside it, nothing is blanked ahead of it. `n` columns are used (kCols for the hero, kLedgerCols for a ledger row).
struct Sweep {
    uint8_t rows[kCols] = {};
    uint8_t cursor = 0;
    uint8_t n = kCols;
    uint16_t steps = 0;   // steps taken (wraps): the painter's lag in whole laps too, which the cursor alone cannot show

    void clear() {
        for (auto &r : rows) r = 0;
        cursor = 0;
    }
    // Write `level` at the cursor column and advance. Returns the first column that changed: the old
    // cursor column; the strip to repaint runs from it to the new cursor column (wrapping).
    int step(uint8_t level) {
        const int first = cursor;
        rows[cursor] = level;
        cursor = static_cast<uint8_t>((cursor + 1) % n);
        steps++;
        return first;
    }
    // Place up to n levels, oldest first, from column 0; the cursor lands after them (wrapping to 0 when full).
    void load(std::span<const uint8_t> levels) {
        clear();
        const size_t k = levels.size() < static_cast<size_t>(n) ? levels.size() : static_cast<size_t>(n);
        for (size_t i = 0; i < k; i++) rows[i] = levels[i];
        cursor = static_cast<uint8_t>(k % n);
    }
};

// Pixel x ranges (inclusive) of the strip a step() touched, as one or two pieces when it wraps (`cols` = the sweep's n). It ends on
// the cursor's line, the first px of the new cursor column: the old trace beside it stays.
struct XRange { int16_t x0, x1; };
// The columns a late repaint covers: the steps since the painted count, at most n (a lap or more: the whole strip).
constexpr int catch_up_steps(uint16_t painted, uint16_t now, int n) {
    const int lag = static_cast<uint16_t>(now - painted);
    return lag < n ? lag : n;
}

struct Strip { XRange r[2]; int n; };
constexpr Strip strip_of(int first_col, int steps = 1, int cols = kCols, int16_t x0 = kColX0) {
    Strip s{{{0, 0}, {0, 0}}, 0};
    const int last = first_col + steps;   // the new cursor column (after `steps` steps in a row)
    if (last < cols) {
        s.r[0] = {x_of_col(first_col, x0), x_of_col(last, x0)};
        s.n = 1;
    } else {
        s.r[0] = {x_of_col(first_col, x0), static_cast<int16_t>(x_of_col(cols - 1, x0) + 1)};
        s.r[1] = {x_of_col(0, x0), x_of_col(last - cols, x0)};
        s.n = 2;
    }
    return s;
}

// ---- cell ------------------------------------------------------------------------------------
// A cell owns the rows geom.top..geom.bottom and the columns x0..x1 (the full width by default; a sub-hero or box
// cell is narrower). paint() never writes outside it.
struct Cell {
    CellGeom geom{};
    uint16_t bg = 0;                   // base colour of the cell
    bool sweep = false;                // draw the sweep (false: inverted over-limit cell, no trend)
    uint16_t tint = 0, line = 0, cursor_line = 0;
    const Sweep *sw = nullptr;
    std::span<const Item> items;
    int16_t x0 = 0, x1 = kW - 1;
    int16_t sweep_x0 = kColX0;
};

// Pixel under the items at (x, y): base colour, or the sweep column state.
uint16_t bg_at(const Cell &c, int x, int y);
// Compose pixels x0..x1 of row y into out[0 .. x1-x0] (bg, then every item in order).
void compose_row(const Cell &c, int y, int x0, int x1, uint16_t *out);
// Stream the rectangle (inclusive, logical content coordinates) through lcd:: in ONE write: every
// intersecting item is composed back to front, so nothing is drawn under a glyph that the glyph does not
// cover again. Through a stretched (landscape) ContentViewport the rectangle is composed per panel pixel:
// the non-text items keep the stretch, the Text items are laid over at their native pixel size (native_rect
// origin, like gfx_text), so glyphs render at the same pixel size in every rotation.
// `seen`: a zone whose pixels mostly stand, a hash of the pixels of each kTilePx wide panel column of it as last sent (0: not known,
// zone_tiles() entries); only the columns that differ go out. `zone` (or `seen`): the texts in the rect changed, their glyphs that reach
// below its squeezed rows are part of it; without it the rects of a sliced paint add up to the cell.
constexpr int kTileShift = 4, kTilePx = 1 << kTileShift;
constexpr int zone_tiles(int w) { return (w * 15 / 14 + kTilePx - 1) / kTilePx + 1; }   // stretched 224 -> 240, unaligned
void paint(const Cell &c, int x0, int y0, int x1, int y1, uint32_t *seen = nullptr, bool zone = false);
// The same for a rect of panel pixels, exactly: a part whose place on the panel the caller knows (a digit's change box at its native
// size, a sweep column). It takes no glyph rows along.
void paint_panel(const Cell &c, const Rect &panel);
// How many rows from y0 (at least 1, at most to y1) paint() streams within `units` paint units (PaintBudget::units: a composed
// row costs its width, a row no item or sweep inks a quarter, as it goes out as one solid stream); `cost` gets their units.
int slice_rows(const Cell &c, int x0, int y0, int x1, int y1, int units, int &cost);

// ---- digit field -----------------------------------------------------------------------------
// A right-aligned text of fixed width whose repaint is limited to the characters that changed.
struct DigitField {
    const Font *font = nullptr;
    int16_t x = 0, top = 0;            // left edge of the first cell, line-box top
    uint8_t chars = 0;                 // <= 8
    bool valid = false;
    char cur[9] = {};

    [[gnu::noinline]] void init(const Font &f, int16_t x0, int16_t top_y, uint8_t n) {
        font = &f; x = x0; top = top_y; chars = n > 8 ? 8 : n; valid = false;
        for (auto &ch : cur) ch = ' ';
    }
    void invalidate() { valid = false; }
    int16_t right() const { return static_cast<int16_t>(x + chars * font->adv - 1); }
    std::string_view view() const { return {cur, chars}; }
    // Takes the new text (right-aligned, space-padded). Returns false when nothing needs a repaint;
    // otherwise [px0, px1] is the pixel x range of the changed characters (the whole field when invalid).
    bool set(std::string_view s, int16_t &px0, int16_t &px1) {
        K2_EXPECT_PLAIN(s);   // hot: cell text stays plain
        char next[9];
        const size_t len = s.size() < chars ? s.size() : chars;
        for (size_t i = 0; i < chars; i++) next[i] = ' ';
        for (size_t i = 0; i < len; i++) next[chars - len + i] = s[i];
        int first = 0, last = chars - 1;
        if (valid) {
            while (first <= last && next[first] == cur[first]) first++;
            while (last >= first && next[last] == cur[last]) last--;
            if (first > last) return false;
        }
        for (int i = 0; i < chars; i++) cur[i] = next[i];
        valid = true;
        px0 = static_cast<int16_t>(x + first * font->adv);
        px1 = static_cast<int16_t>(x + (last + 1) * font->adv - 1);
        return true;
    }
};

}  // namespace k2::home
