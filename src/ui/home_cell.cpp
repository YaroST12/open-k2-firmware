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

// The glyphs of a row in the order they are drawn, each with its reader: the next row draws the same ones.
constexpr unsigned kReaders = 16;
GlyphReader g_reader[kReaders];

// `slot` counts the glyphs drawn in this row so far.
void put_text_row(const Item &it, int y, int x0, int x1, uint16_t *out, unsigned &slot) {
    const Font &f = *it.font;
    if (y < it.y - f.height || y >= it.y + it.h + f.height) return;   // wherever a badge centres it
    TextOrigin orig{it.x, it.y};
    if (it.w > 0 && it.h > 0) orig = center_in_box({it.x, it.y, it.w, it.h}, badge_text_bounds(f, it.text));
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
        if (it.font) put_text_row(it, y, x0, x1, out, slot);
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
            TextOrigin o{it.x, it.y};   // as put_text_row places it
            if (it.w > 0 && it.h > 0) o = center_in_box({it.x, it.y, it.w, it.h}, badge_text_bounds(f, it.text));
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
// Panel pixels composed and streamed at a time (160 B of stack instead of a 480 B full row).
constexpr int kRowChunk = 64;

// A landscape rotation maps the 224x240 logical content onto a 240x224 panel box with a non-integer,
// non-square stretch, while a glyph keeps its native pixel size. The rectangle is therefore composed per
// PANEL row and written once. The written region is the stretched rectangle plus the native boxes of the
// glyphs inside it (a glyph is taller than its stretched box, so a changed digit also owns the rows below it),
// clipped to the cell. Per panel row the logical row that owns it (source_y) is composed without text, widened
// to panel columns in place (source_x, right to left), and the glyph boxes covering the row are overlaid in
// item order. Every panel pixel then depends on its own state only, so a repaint strip equals the same
// pixels of a full-frame paint, and nothing is erased that a glyph does not cover again.
// `row` holds kRowChunk pixels.
void paint_stretched(const Cell &c, int x0, int y0, int x1, int y1, uint16_t *row) {
    const Rect pr = ContentViewport::mapped_rect({static_cast<int16_t>(x0), static_cast<int16_t>(y0),
                                                  static_cast<int16_t>(x1 - x0 + 1), static_cast<int16_t>(y1 - y0 + 1)});
    const Rect cp = ContentViewport::mapped_rect({c.x0, c.geom.top, static_cast<int16_t>(c.x1 - c.x0 + 1),
                                                  static_cast<int16_t>(c.geom.bottom - c.geom.top + 1)});
    if (pr.w <= 0 || pr.h <= 0 || cp.w <= 0 || cp.h <= 0) return;
    int rx0 = pr.x, ry0 = pr.y, rx1 = pr.x + pr.w - 1, ry1 = pr.y + pr.h - 1;
    TextBox boxes[kMaxTextBoxes];
    size_t nb = 0;
    for (const Item &it : c.items) {
        const bool link = it.kind == ItemKind::Link;   // the PC-link icon keeps its native 12 x 12, like a glyph
        if (!link && (it.kind != ItemKind::Text || !it.font)) continue;
        if (nb == kMaxTextBoxes) continue;
        const Font *fp = link ? nullptr : it.font;
        const int tw = link ? kLinkBox : text_width(*fp, it.text);
        const int th = link ? kLinkBox : fp->height;
        const bool badge = !link && it.w > 0 && it.h > 0;
        Rect full;
        if (link) {
            full = ContentViewport::native_rect({it.x, it.y, kLinkBox, kLinkBox});
        } else if (badge) {
            const Font &f = *fp;
            const Rect box = ContentViewport::mapped_rect({it.x, it.y, it.w, it.h});
            const TextOrigin p = center_in_box(box, badge_text_bounds(f, it.text));
            full = {p.x, p.y, static_cast<int16_t>(tw), static_cast<int16_t>(f.height)};
        } else {
            full = ContentViewport::native_rect({it.x, it.y, static_cast<int16_t>(tw), static_cast<int16_t>(th)});
        }
        if (full.w <= 0 || full.h <= 0) continue;
        boxes[nb++] = {&it, full};
        // The part of this glyph box inside the logical rect lands at native size from the mapped box origin.
        const int bw = badge ? it.w : tw, bh = badge ? it.h : th;
        const int ix0 = it.x > x0 ? it.x : x0, ix1 = it.x + bw - 1 < x1 ? it.x + bw - 1 : x1;
        const int iy0 = it.y > y0 ? it.y : y0, iy1 = it.y + bh - 1 < y1 ? it.y + bh - 1 : y1;
        if (ix0 > ix1 || iy0 > iy1) continue;
        const int nx = badge ? full.x : full.x + (ix0 - it.x);
        const int ny = badge ? full.y : full.y + (iy0 - it.y);
        const int nx1 = badge ? full.x + full.w - 1 : (nx + (ix1 - ix0) < full.x + full.w - 1 ? nx + (ix1 - ix0) : full.x + full.w - 1);
        const int ny1 = badge ? full.y + full.h - 1 : (ny + (iy1 - iy0) < full.y + full.h - 1 ? ny + (iy1 - iy0) : full.y + full.h - 1);
        if (nx > nx1 || ny > ny1) continue;
        if (nx < rx0) rx0 = nx;
        if (ny < ry0) ry0 = ny;
        if (nx1 > rx1) rx1 = nx1;
        if (ny1 > ry1) ry1 = ny1;
    }
    if (rx0 < cp.x) rx0 = cp.x;
    if (ry0 < cp.y) ry0 = cp.y;
    if (rx1 > cp.x + cp.w - 1) rx1 = cp.x + cp.w - 1;
    if (ry1 > cp.y + cp.h - 1) ry1 = cp.y + cp.h - 1;
    const int w = rx1 - rx0 + 1;
    if (w <= 0 || w > 240 || ry0 > ry1) return;
    {   // a capture strip keeps a few panel rows: every pixel depends on its own state only, so compose just those
        ContentViewport::Pause unscaled;
        uint16_t by = static_cast<uint16_t>(ry0), bh = static_cast<uint16_t>(ry1 - ry0 + 1);
        if (!lcd::clip_to_band(by, bh)) return;
        ry0 = by;
        ry1 = by + bh - 1;
    }
    const int lx0 = ContentViewport::source_x(rx0), lx1 = ContentViewport::source_x(rx1);
    if (lx0 < 0 || lx1 < lx0) return;
    InkRows ink;   // the logical rows a non-text item inks; a panel row of none and no glyph box is one solid run
    const int ly0 = ContentViewport::source_y(ry0), ly1 = ContentViewport::source_y(ry1);
    ink_rows(c, lx0, ly0 < 0 ? 0 : ly0, lx1, ly1, false, ink);
    const auto solid = [&](int py) {
        const int ly = ContentViewport::source_y(py);
        if (ly >= 0 && ink.inked(ly)) return false;
        for (size_t b = 0; b < nb; b++) {
            const Rect &r = boxes[b].r;
            if (py >= r.y && py < r.y + r.h && r.x <= rx1 && r.x + r.w - 1 >= rx0) return false;
        }
        return true;
    };
    ContentViewport::Pause unscaled;     // the writes below are panel pixels
    lcd::stream_begin(static_cast<uint16_t>(rx0), static_cast<uint16_t>(ry0), static_cast<uint16_t>(rx1), static_cast<uint16_t>(ry1));
    for (int py = ry0; py <= ry1; py++) {
        if (solid(py)) {
            const int ps = py;
            while (py < ry1 && solid(py + 1)) py++;
            lcd::stream_fill(c.bg, static_cast<uint32_t>(w) * static_cast<uint32_t>(py - ps + 1));
            continue;
        }
        const int ly = ContentViewport::source_y(py);
        unsigned slot = 0;
        // The row goes out in windows of at most kRowChunk panel pixels (consecutive stream_pixels calls continue
        // the open window); every pixel depends on its own column only, so the windows equal one full-width pass.
        for (int cx0 = rx0; cx0 <= rx1;) {
            int cx1 = cx0 + kRowChunk - 1 < rx1 ? cx0 + kRowChunk - 1 : rx1;
            const int clo = ContentViewport::source_x(cx0);
            // The logical columns behind the window must fit the buffer too (a down-scaling viewport would not).
            while (cx1 > cx0 && ContentViewport::source_x(cx1) - clo + 1 > kRowChunk) cx1--;
            const int chi = ContentViewport::source_x(cx1);
            const int cw = cx1 - cx0 + 1;
            if (ly < 0 || clo < 0 || chi < clo) {   // no logical row/column owns it (cannot happen inside the cell's mapped area)
                for (int i = 0; i < cw; i++) row[i] = c.bg;
            } else {
                compose_row_impl(c, ly, clo, chi, row, false);
                for (int i = cw - 1; i >= 0; i--) {
                    const int lx = ContentViewport::source_x(cx0 + i);
                    row[i] = row[(lx < clo || lx > chi ? clo : lx) - clo];
                }
            }
            for (size_t b = 0; b < nb; b++) {
                const Rect &r = boxes[b].r;
                if (py < r.y || py >= r.y + r.h || r.x > cx1 || r.x + r.w - 1 < cx0) continue;
                if (boxes[b].it->kind == ItemKind::Link) {
                    for (int x = std::max<int>(r.x, cx0), xe = std::min<int>(r.x + r.w - 1, cx1); x <= xe; x++)
                        if (const int h = link_hit(boxes[b].it->aux, x - r.x, py - r.y)) row[x - cx0] = h == 2 ? boxes[b].it->ink : boxes[b].it->color;
                    continue;
                }
                Item glyphs = *boxes[b].it;
                glyphs.x = r.x;
                glyphs.y = r.y;
                glyphs.w = 0;
                glyphs.h = 0;
                put_text_row(glyphs, py, cx0, r.x + r.w - 1 < cx1 ? r.x + r.w - 1 : cx1, row, slot);
            }
            lcd::stream_pixels({row, static_cast<size_t>(cw)});
            cx0 = cx1 + 1;
        }
    }
    lcd::stream_end();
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

void paint(const Cell &c, int x0, int y0, int x1, int y1) {
    if (x0 < c.x0) x0 = c.x0;
    if (x1 > c.x1) x1 = c.x1;
    if (y0 < c.geom.top) y0 = c.geom.top;
    if (y1 > c.geom.bottom) y1 = c.geom.bottom;
    if (x0 > x1 || y0 > y1) return;
    if (!ContentViewport::scaled()) {   // a capture strip keeps 4 rows: compose only the rows it keeps
        uint16_t by = static_cast<uint16_t>(y0), bh = static_cast<uint16_t>(y1 - y0 + 1);
        if (!lcd::clip_to_band(by, bh)) return;
        y0 = by;
        y1 = by + bh - 1;
    }
    uint16_t row[kRowChunk];
    if (!ContentViewport::scaled()) {
        // One window per kRowChunk columns, not one with every row in pieces: a piece that is black over black is then a whole
        // row of its window, which the driver leaves out (black_map.hpp).
        // The pieces end on that map's 16 px cells.
        const int px0 = ContentViewport::mapped_rect({static_cast<int16_t>(x0), static_cast<int16_t>(y0), 1, 1}).x;
        for (int x = x0, cx1 = 0; x <= x1; x = cx1 + 1) {
            cx1 = std::min(x + kRowChunk - 1 - ((px0 + x - x0) & 15), x1);
            const uint32_t w = static_cast<uint32_t>(cx1 - x + 1);
            InkRows ink;   // rows nothing inks go out as one solid stream
            ink_rows(c, x, y0, cx1, y1, true, ink);
            lcd::stream_begin(static_cast<uint16_t>(x), static_cast<uint16_t>(y0), static_cast<uint16_t>(cx1), static_cast<uint16_t>(y1));
            for (int y = y0; y <= y1; y++) {
                if (!ink.inked(y)) {
                    const int ys = y;
                    while (y < y1 && !ink.inked(y + 1)) y++;
                    lcd::stream_fill(c.bg, w * static_cast<uint32_t>(y - ys + 1));
                    continue;
                }
                compose_row_impl(c, y, x, cx1, row, true, ink.items);
                lcd::stream_pixels({row, w});
            }
            lcd::stream_end();
        }
        return;
    }
    paint_stretched(c, x0, y0, x1, y1, row);
}

}  // namespace k2::home
