// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/home_cell.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/ui/blend.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/ui_icons.hpp"
#include "k2/ui/ui_viewport.hpp"
#include <algorithm>

namespace k2::home {
namespace {

// The 22 x 22 arrow pointing up: a 16 px wide head over a 6 px shaft.
bool up_hit(int x, int y) {
    if (x < 0 || y < 0 || x >= kArrowBox || y >= kArrowBox) return false;
    const int u = x * 2 - (kArrowBox - 1);
    const int a = u < 0 ? -u : u;     // odd, 1 at the centre
    if (y <= 9 && a <= 1 + y * 14 / 9) return true;
    return y >= 8 && a <= 5;
}

// Where a text item's line box starts: at its pen, or with its ink centred in its badge box.
TextOrigin text_origin(const Item &it) {
    if (it.w > 0 && it.h > 0) return center_in_box({it.x, it.y, it.w, it.h}, badge_text_bounds(*it.font, it.text));
    return {it.x, it.y};
}

// The glyphs of a row in the order they are drawn, each with its reader: the next row draws the same ones.
constexpr unsigned kReaders = 16;
GlyphReader g_reader[kReaders];

// `slot` counts the glyphs drawn in this row so far.
void put_text_row(const Item &it, TextOrigin orig, int y, int x0, int x1, uint16_t *out, unsigned &slot) {
    const Font &f = *it.font;
    const int ty = y - orig.y;
    if (ty < 0 || ty >= f.height) return;
    uint8_t cov[64];
    for (size_t k = x0 > orig.x ? static_cast<size_t>((x0 - orig.x) / f.adv) : 0; k < it.text.size(); k++) {
        const int cx = orig.x + static_cast<int>(k) * f.adv;
        if (cx > x1) break;
        if (it.text[k] == ' ') continue;
        size_t at = 0;
        const Glyph *g = find_glyph(f, next_codepoint(it.text.substr(k, 1), at));
        if (!g) continue;
        const int gy = ty - (f.ascent - g->top()), gx = cx + g->left;
        if (gy < 0 || gy >= g->h || g->w > sizeof cov) continue;
        g_reader[slot++ % kReaders].row(f, *g, gy, cov);
        for (int i = std::max(0, x0 - gx), e = std::min<int>(g->w, x1 - gx + 1); i < e; i++) {
            if (cov[i] == 0) continue;
            uint16_t &px = out[gx + i - x0];
            px = cov[i] >= 15 ? it.color : blend565(it.color, px, cov[i]);
        }
    }
}

void put_item_row(const Item &it, int y, int x0, int x1, uint16_t *out, unsigned &slot) {
    switch (it.kind) {
    case ItemKind::Fill:
        if (y < it.y || y >= it.y + it.h) return;
        for (int x = it.x < x0 ? x0 : it.x, e = (it.x + it.w - 1) > x1 ? x1 : (it.x + it.w - 1); x <= e; x++) out[x - x0] = it.color;
        break;
    case ItemKind::Text:
        if (it.font && y >= it.y - it.font->height && y < it.y + it.h + it.font->height)   // wherever a badge centres it
            put_text_row(it, text_origin(it), y, x0, x1, out, slot);
        break;
    case ItemKind::Arrow: {
        const int s = arrow_box(it);   // a smaller box samples the 22 px mask (nearest pixel)
        if (y < it.y || y >= it.y + s) return;
        const int my = (y - it.y) * kArrowBox / s;
        for (int x = it.x < x0 ? x0 : it.x, e = (it.x + s - 1) > x1 ? x1 : (it.x + s - 1); x <= e; x++)
            if (arrow_hit(it.aux, (x - it.x) * kArrowBox / s, my)) out[x - x0] = it.color;
        break;
    }
    case ItemKind::Warn:
        if (y < it.y || y >= it.y + kWarnBox) return;
        for (int x = it.x < x0 ? x0 : it.x, e = (it.x + kWarnBox - 1) > x1 ? x1 : (it.x + kWarnBox - 1); x <= e; x++) {
            const int h = warn_hit(x - it.x, y - it.y);
            if (h) out[x - x0] = h == 2 ? it.ink : it.color;
        }
        break;
    case ItemKind::Link:
        if (y < it.y || y >= it.y + kLinkBox) return;
        for (int x = it.x < x0 ? x0 : it.x, e = (it.x + kLinkBox - 1) > x1 ? x1 : (it.x + kLinkBox - 1); x <= e; x++) {
            const int h = link_hit(it.aux, x - it.x, y - it.y);
            if (h) out[x - x0] = h == 2 ? it.ink : it.color;
        }
        break;
    }
}

}  // namespace

bool arrow_hit(uint8_t aux, int x, int y) {
    constexpr int n = kArrowBox;
    if (x < 0 || y < 0 || x >= n || y >= n) return false;
    switch (aux & 7) {
    case 0: return up_hit(x, y);
    case 1: return up_hit(n - 1 - y, x);        // left: the tip at small x
    case 2: return up_hit(n - 1 - x, n - 1 - y);
    case 3: return up_hit(y, n - 1 - x);        // right
    default: return false;
    }
}

int warn_hit(int x, int y) {
    if (x < 0 || y < 0 || x >= kWarnBox || y >= kWarnBox) return 0;
    const int u = x * 2 - (kWarnBox - 1);
    const int a = u < 0 ? -u : u;
    if (a > y) return 0;
    if (x >= 4 && x <= 6 && ((y >= 4 && y <= 6) || y == 8)) return 2;
    return 1;
}

int link_hit(uint8_t state, int x, int y) {
    static_assert(kLinkBox == kIconSize, "the link box is the icon size");
    if (x < 0 || y < 0 || x >= kLinkBox || y >= kLinkBox || state < 1 || state > 3) return 0;
    if (state == 3 && icon_alpha(Icon::Sand, y, x) > 0) return 2;
    const Icon shape = state == 1 ? Icon::Socket : state == 2 ? Icon::Monitor : Icon::Glass;
    return icon_alpha(shape, y, x) > 0 ? 1 : 0;
}

// The ground of columns x0..x1 of one row: bg_at() for each, with what the row decides taken out of the loop.
static void ground_row(const Cell &c, int y, int x0, int x1, uint16_t *out) {
    if (!c.sweep || !c.sw || y < c.geom.t0 || y > c.geom.t1 || x1 < c.sweep_x0) {
        std::fill(out, out + (x1 - x0 + 1), c.bg);
        return;
    }
    int x = x0;
    for (; x < c.sweep_x0; x++) *out++ = c.bg;
    const int k = c.geom.t1 - y + 1;   // 1 at the bottom sweep row
    for (; x <= x1; x++) {
        const int col = col_of_x(x, c.sweep_x0);
        if (col >= c.sw->n) break;
        const int r = c.sw->rows[col];
        *out++ = col == c.sw->cursor && x == x_of_col(col, c.sweep_x0) ? c.cursor_line   // the thin cursor line; the old trace stays beside it
                 : k < r ? c.tint : k == r ? c.line : c.bg;                              // r = 0: no trace here, k is never below 1
    }
    for (; x <= x1; x++) *out++ = c.bg;
}

uint16_t bg_at(const Cell &c, int x, int y) {
    if (!c.sweep || !c.sw || y < c.geom.t0 || y > c.geom.t1 || x < c.sweep_x0) return c.bg;
    const int col = col_of_x(x, c.sweep_x0);
    if (col >= c.sw->n) return c.bg;
    if (col == c.sw->cursor && x == x_of_col(col, c.sweep_x0)) return c.cursor_line;   // the thin cursor line; the old trace stays beside it
    const int r = c.sw->rows[col];
    if (r == 0) return c.bg;
    const int k = c.geom.t1 - y + 1;     // 1 at the bottom sweep row
    return k < r ? c.tint : k == r ? c.line : c.bg;
}

namespace {
// with_text=false leaves the Text items out: the stretched-rotation compositor stretches the rest of the
// row to panel pixels first and lays the glyphs over it at their native size.
// Bit i of `items` clear: item i has nothing between columns x0..x1 (ink_rows).
void compose_row_impl(const Cell &c, int y, int x0, int x1, uint16_t *out, bool with_text, uint32_t items = ~0u) {
    ground_row(c, y, x0, x1, out);
    unsigned slot = 0, i = 0;
    for (const Item &it : c.items) {
        if (i < 32 && !(items >> i++ & 1u)) continue;
        if (!with_text && (it.kind == ItemKind::Text || it.kind == ItemKind::Link)) continue;
        put_item_row(it, y, x0, x1, out, slot);
    }
}

// Which rows of y0..y1 something inks between columns x0..x1 (an item, or the sweep band); the rest are the base colour alone.
// Bit (y - y0); a row past kInkRows reads as inked. with_text=false leaves the Text / Link items out (the stretched path lays
// those over at native size itself). `items` gets a bit for each item that shares a column with x0..x1, on any row.
constexpr int kInkRows = 256;
struct InkRows {
    uint32_t w[kInkRows / 32] = {};
    uint32_t items = 0;
    int y0 = 0;
    void mark(int lo, int hi, int y1) {
        lo = std::max(lo, y0);
        hi = std::min(hi, y1);
        for (int y = lo; y <= hi; y++)
            if (y - y0 < kInkRows) w[(y - y0) >> 5] |= 1u << ((y - y0) & 31);
    }
    bool inked(int y) const { return y - y0 >= kInkRows || (w[(y - y0) >> 5] >> ((y - y0) & 31) & 1u); }
};
void ink_rows(const Cell &c, int x0, int y0, int x1, int y1, bool with_text, InkRows &out) {
    out.y0 = y0;
    if (c.sweep && c.sw && x1 >= c.sweep_x0) out.mark(c.geom.t0, c.geom.t1, y1);
    unsigned i = 0;
    for (const Item &it : c.items) {
        const uint32_t bit = i < 32 ? 1u << i : 0;
        i++;
        int ix0 = it.x, iy0 = it.y, iw = 0, ih = 0;
        switch (it.kind) {
        case ItemKind::Fill: iw = it.w; ih = it.h; break;
        case ItemKind::Arrow: iw = ih = arrow_box(it); break;
        case ItemKind::Warn: iw = ih = kWarnBox; break;
        case ItemKind::Link:
            if (!with_text) continue;
            iw = ih = kLinkBox;
            break;
        case ItemKind::Text: {
            if (!with_text || !it.font || it.text.empty()) continue;
            const Font &f = *it.font;
            const TextOrigin o = text_origin(it);
            ix0 = o.x; iy0 = o.y;
            iw = static_cast<int>(it.text.size()) * f.adv; ih = f.height;
            break;
        }
        }
        if (iw <= 0 || ih <= 0 || ix0 > x1 || ix0 + iw - 1 < x0) continue;
        out.items |= bit;
        out.mark(iy0, iy0 + ih - 1, y1);
    }
}

// One text item's glyph box in panel pixels (native size, origin mapped like gfx_text).
struct TextBox {
    const Item *it;
    Rect r;
};
constexpr size_t kMaxTextBoxes = 16;
// Panel columns composed and streamed at a time. A piece that is black over black is a whole row of its window, which the driver
// leaves out (black_map.hpp); the pieces end on that map's 16 px cells.
constexpr int kRowChunk = 64;
constexpr uint32_t tile_mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

// A landscape rotation maps the 224x240 logical content onto a 240x224 panel box with a non-integer,
// non-square stretch, while a glyph keeps its native pixel size. The rectangle is therefore composed per
// PANEL row and written once: per panel row the logical row that owns it (source_y) is composed without text, widened
// to panel columns in place (source_x, right to left), and the glyph boxes covering the row are overlaid in
// item order. Every panel pixel then depends on its own state only, so a repaint strip equals the same
// pixels of a full-frame paint, and nothing is erased that a glyph does not cover again.

// The native boxes of the cell's text and link items, in item order.
size_t text_boxes(const Cell &c, TextBox *boxes) {
    size_t nb = 0;
    for (const Item &it : c.items) {
        const bool link = it.kind == ItemKind::Link;   // the PC-link icon keeps its native 12 x 12, like a glyph
        if ((!link && (it.kind != ItemKind::Text || !it.font)) || nb == kMaxTextBoxes) continue;
        const int16_t tw = static_cast<int16_t>(link ? kLinkBox : text_width(*it.font, it.text));
        const int16_t th = static_cast<int16_t>(link ? kLinkBox : it.font->height);
        Rect full;
        if (!link && it.w > 0 && it.h > 0) {
            const TextOrigin p = center_in_box(ContentViewport::mapped_rect({it.x, it.y, it.w, it.h}), badge_text_bounds(*it.font, it.text));
            full = {p.x, p.y, tw, th};
        } else {
            full = ContentViewport::native_rect({it.x, it.y, tw, th});
        }
        if (full.w > 0 && full.h > 0) boxes[nb++] = {&it, full};
    }
    return nb;
}

// The panel pixels (inclusive) of a logical rect, inside the cell. `zone`: its texts change with it, so the region takes their native
// boxes too: a glyph is taller than its squeezed box and owns the rows below it (it never gets wider).
struct Panel { int x0, y0, x1, y1; };
bool panel_region(const Cell &c, int x0, int y0, int x1, int y1, const TextBox *boxes, size_t nb, bool zone, Panel &r) {
    x0 = std::max<int>(x0, c.x0); x1 = std::min<int>(x1, c.x1);
    y0 = std::max<int>(y0, c.geom.top); y1 = std::min<int>(y1, c.geom.bottom);
    if (x0 > x1 || y0 > y1) return false;
    const Rect p = ContentViewport::mapped_rect({static_cast<int16_t>(x0), static_cast<int16_t>(y0),
                                                 static_cast<int16_t>(x1 - x0 + 1), static_cast<int16_t>(y1 - y0 + 1)});
    r = {p.x, p.y, p.x + p.w - 1, p.y + p.h - 1};
    for (size_t b = 0; zone && b < nb; b++) {
        const int mid = boxes[b].it->y + boxes[b].r.h / 2;
        if (mid < y0 || mid > y1) continue;
        r.y0 = std::min<int>(r.y0, boxes[b].r.y);
        r.y1 = std::max(r.y1, boxes[b].r.y + boxes[b].r.h - 1);
    }
    const Rect cp = ContentViewport::mapped_rect({c.x0, c.geom.top, 1, static_cast<int16_t>(c.geom.bottom - c.geom.top + 1)});
    r.y0 = std::max<int>(r.y0, cp.y);
    r.y1 = std::min(r.y1, cp.y + cp.h - 1);
    return r.x0 <= r.x1 && r.y0 <= r.y1;
}

// Composes the panel rect `r`, at most kRowChunk columns, and streams it as one window; with `tiles` nothing is sent: each kTilePx
// column's pixels are mixed into tiles[(x >> kTileShift) - (r.x0 >> kTileShift)].
void compose_panel(const Cell &c, Panel r, const TextBox *boxes, size_t nb, uint32_t *tiles) {
    const int w = r.x1 - r.x0 + 1;
    const bool scaled = ContentViewport::scaled();
    uint16_t row[kRowChunk];             // 128 B of stack instead of a 480 B full row
    ContentViewport::Pause unscaled;     // the writes below are panel pixels
    if (!tiles) {   // a capture strip keeps a few panel rows: every pixel depends on its own state only, so compose just those
        uint16_t by = static_cast<uint16_t>(r.y0), bh = static_cast<uint16_t>(r.y1 - r.y0 + 1);
        if (!lcd::clip_to_band(by, bh)) return;
        r.y0 = by;
        r.y1 = by + bh - 1;
    }
    const int lx0 = ContentViewport::source_x(r.x0), lx1 = ContentViewport::source_x(r.x1);
    if (lx0 < 0 || lx1 < lx0 || lx1 - lx0 >= kRowChunk) return;   // (a viewport never narrows the columns)
    InkRows ink;   // the logical rows a non-text item inks; a panel row of none and no glyph box is one solid run
    const int ly0 = ContentViewport::source_y(r.y0), ly1 = ContentViewport::source_y(r.y1);
    ink_rows(c, lx0, ly0 < 0 ? 0 : ly0, lx1, ly1, false, ink);
    const auto solid = [&](int py) {
        const int ly = ContentViewport::source_y(py);
        if (ly >= 0 && ink.inked(ly)) return false;
        for (size_t b = 0; b < nb; b++) {
            const Rect &t = boxes[b].r;
            if (py >= t.y && py < t.y + t.h && t.x <= r.x1 && t.x + t.w - 1 >= r.x0) return false;
        }
        return true;
    };
    const int tile0 = r.x0 >> kTileShift;
    if (!tiles)
        lcd::stream_begin(static_cast<uint16_t>(r.x0), static_cast<uint16_t>(r.y0), static_cast<uint16_t>(r.x1), static_cast<uint16_t>(r.y1));
    for (int py = r.y0; py <= r.y1; py++) {
        if (solid(py)) {
            const int ps = py;
            while (py < r.y1 && solid(py + 1)) py++;
            const uint32_t rows = static_cast<uint32_t>(py - ps + 1);
            if (!tiles) lcd::stream_fill(c.bg, static_cast<uint32_t>(w) * rows);
            else for (int t = 0; t <= (r.x1 >> kTileShift) - tile0; t++) tiles[t] = tile_mix(tiles[t], c.bg | rows << 16);
            continue;
        }
        const int ly = ContentViewport::source_y(py);
        unsigned slot = 0;
        if (ly < 0) {   // no logical row owns it (cannot happen inside the cell's mapped area)
            std::fill(row, row + w, c.bg);
        } else {
            compose_row_impl(c, ly, lx0, lx1, row, false, ink.items);
            for (int i = w - 1; scaled && i >= 0; i--) row[i] = row[std::clamp(ContentViewport::source_x(r.x0 + i), lx0, lx1) - lx0];
        }
        for (size_t b = 0; b < nb; b++) {
            const Rect &t = boxes[b].r;
            const Item &it = *boxes[b].it;
            const int x1 = std::min(t.x + t.w - 1, r.x1);
            if (py < t.y || py >= t.y + t.h || t.x > r.x1 || x1 < r.x0) continue;
            if (it.kind == ItemKind::Link) {
                for (int x = std::max<int>(t.x, r.x0); x <= x1; x++)
                    if (const int h = link_hit(it.aux, x - t.x, py - t.y)) row[x - r.x0] = h == 2 ? it.ink : it.color;
            } else {
                put_text_row(it, {t.x, t.y}, py, r.x0, x1, row, slot);
            }
        }
        if (!tiles) lcd::stream_pixels({row, static_cast<size_t>(w)});
        else for (int i = 0; i < w; i++) {
            uint32_t &t = tiles[((r.x0 + i) >> kTileShift) - tile0];
            t = tile_mix(t, row[i]);
        }
    }
    if (!tiles) lcd::stream_end();
}
}  // namespace

int slice_rows(const Cell &c, int x0, int y0, int x1, int y1, int units, int &cost) {
    InkRows ink;
    ink_rows(c, x0, y0, x1, y1, true, ink);
    const int w = x1 - x0 + 1, solid = (w + 3) / 4;
    int rows = 0;
    cost = 0;
    for (int y = y0; y <= y1; y++) {
        const int u = ink.inked(y) ? w : solid;
        if (rows > 0 && cost + u > units) break;
        cost += u;
        rows++;
    }
    return rows;
}

void compose_row(const Cell &c, int y, int x0, int x1, uint16_t *out) {
    compose_row_impl(c, y, x0, x1, out, true);
}

namespace {
// The pieces of `r`. With `seen` a piece's tiles are composed and compared first, then the runs of changed ones composed again and sent.
void stream_panel(const Cell &c, const Panel &r, const TextBox *boxes, size_t nb, uint32_t *seen) {
    for (int cx0 = r.x0, cx1 = 0; cx0 <= r.x1; cx0 = cx1 + 1) {
        cx1 = std::min(cx0 | (kRowChunk - 1), r.x1);
        if (!seen) {
            compose_panel(c, {cx0, r.y0, cx1, r.y1}, boxes, nb, nullptr);
            continue;
        }
        uint32_t now[kRowChunk >> kTileShift] = {};
        compose_panel(c, {cx0, r.y0, cx1, r.y1}, boxes, nb, now);
        const int t0 = cx0 >> kTileShift, n = (cx1 >> kTileShift) - t0 + 1;
        uint32_t *was = seen + (t0 - (r.x0 >> kTileShift));
        for (int t = 0; t < n; t++) {
            const int from = t;
            for (; t < n && (now[t] | 1u) != was[t]; t++) was[t] = now[t] | 1u;
            if (t > from)
                compose_panel(c, {std::max(cx0, (t0 + from) << kTileShift), r.y0, std::min(cx1, ((t0 + t) << kTileShift) - 1), r.y1}, boxes, nb, nullptr);
        }
    }
}
}  // namespace

void paint(const Cell &c, int x0, int y0, int x1, int y1, uint32_t *seen, bool zone) {
    TextBox boxes[kMaxTextBoxes];
    const size_t nb = text_boxes(c, boxes);
    Panel r;
    if (panel_region(c, x0, y0, x1, y1, boxes, nb, zone || seen, r)) stream_panel(c, r, boxes, nb, seen);
}

void paint_panel(const Cell &c, const Rect &p) {
    TextBox boxes[kMaxTextBoxes];
    if (p.w > 0 && p.h > 0) stream_panel(c, {p.x, p.y, p.x + p.w - 1, p.y + p.h - 1}, boxes, text_boxes(c, boxes), nullptr);
}

}  // namespace k2::home
