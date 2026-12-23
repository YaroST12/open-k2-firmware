// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/text.hpp"
#include <algorithm>

#include "k2/core/hot.h"
#include "k2/core/strpack.hpp"
#include "k2/ui/trunc.hpp"

namespace k2 {

uint32_t next_codepoint(std::string_view s, size_t &i) {
    const auto b0 = static_cast<uint8_t>(s[i++]);
    if (b0 < 0x80) return b0;
    int extra;
    uint32_t cp;
    if ((b0 & 0xE0) == 0xC0)      { extra = 1; cp = b0 & 0x1F; }
    else if ((b0 & 0xF0) == 0xE0) { extra = 2; cp = b0 & 0x0F; }
    else if ((b0 & 0xF8) == 0xF0) { extra = 3; cp = b0 & 0x07; }
    else return '?';
    for (int k = 0; k < extra; k++) {
        if (i >= s.size() || (static_cast<uint8_t>(s[i]) & 0xC0) != 0x80) return '?';
        cp = (cp << 6) | (static_cast<uint8_t>(s[i++]) & 0x3F);
    }
    return cp;
}

static const Glyph *lookup(const Font &f, uint32_t cp) {
    if (cp > 0xFFFF) return nullptr;
    if (cp - 0x20 < f.dense) return &f.glyphs[cp - 0x20];       // the leading run is indexed directly
    const size_t sparse = f.count - f.dense;
    size_t lo = 0, hi = sparse;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (f.codepoints[mid] < cp) lo = mid + 1;
        else hi = mid;
    }
    return (lo < sparse && f.codepoints[lo] == cp) ? &f.glyphs[f.dense + lo] : nullptr;
}

uint32_t g_missing_glyphs = 0;

namespace {

// A reader over the run-length coded pixels of one glyph group (token format: font_aa.hpp). It is
// the whole decoder state: a byte pointer, the nibble phase and the run being handed out, so a
// row is decoded in one pass with no buffer.
struct Pix {
    const uint8_t *p = nullptr;
    uint8_t zmax = 0;
    bool lo = false;     // the next nibble is the low one of *p
    uint8_t lvl = 0;     // level of the current run
    uint8_t left = 0;    // pixels of the current run not handed out yet

    uint8_t nibble() {
        if (!lo) { lo = true; return *p >> 4; }
        lo = false;
        return *p++ & 0x0F;
    }
    void token() {
        const uint8_t t = nibble();
        if (t) { lvl = t; left = 1; return; }
        const uint8_t n = nibble();
        if (n < zmax) { lvl = 0; left = n + 1; }
        else { lvl = 15; left = n - zmax + 3; }
    }
    uint8_t next() {
        if (!left) token();
        left--;
        return lvl;
    }
    void skip(int n) {
        while (n > 0) {
            if (!left) token();
            const int t = left < n ? left : n;
            left = static_cast<uint8_t>(left - t);
            n -= t;
        }
    }
};

// A reader placed on pixel (gx, gy) of a glyph: add up the lengths of the 8-row groups above gy, then
// scan the tokens of the rows of its group that precede it (at most 7 rows plus gx pixels).
Pix open_at(const Font &f, const Glyph &g, int gx, int gy) {
    const uint8_t *len = f.bitmap + g.offset;
    const uint8_t *group = len + ((g.h + 7) >> 3) - 1;   // the length bytes come first
    for (int k = gy >> 3; k > 0; k--) group += *len++;
    Pix px{group, f.zmax};
    px.skip((gy & 7) * g.w + gx);
    return px;
}

}  // namespace

void GlyphReader::row(const Font &f, const Glyph &g, int gy, uint8_t *cov) {
    Pix px{p_, f.zmax, lo_ != 0, lvl_, left_};
    if (g_ != &g || gy != next_ || (gy & 7) == 0) px = open_at(f, g, 0, gy);
    for (int n = g.w; n > 0;) {
        if (!px.left) px.token();
        const int run = std::min<int>(px.left, n);
        for (int i = 0; i < run; i++) *cov++ = px.lvl;
        px.left = static_cast<uint8_t>(px.left - run);
        n -= run;
    }
    g_ = &g;
    next_ = static_cast<uint8_t>(gy + 1);
    p_ = px.p; lo_ = px.lo; lvl_ = px.lvl; left_ = px.left;
}

const Glyph *find_glyph(const Font &f, uint32_t cp) {
    const Glyph *g = lookup(f, cp);
#ifdef K2_TRUNC_LOG
    trunc::glyph_seen(f, cp, g != nullptr);   // host: the census, and a missing glyph fails the test
#endif
    if (g) return g;
    g_missing_glyphs++;
    return lookup(f, '?');
}

bool glyph_change_box(const Font &f, uint32_t was, uint32_t now, CellBox &box) {
    bool any = false;
    for (const uint32_t cp : {was, now}) {
        const Glyph *g = find_glyph(f, cp);
        if (!g || !g->w || !g->h) continue;
        const int x0 = std::max<int>(g->left, 0), y0 = std::max<int>(f.ascent - g->top(), 0);
        const int x1 = std::min<int>(g->left + g->w - 1, f.adv - 1), y1 = std::min<int>(f.ascent - g->top() + g->h - 1, f.height - 1);
        if (!any) box = {static_cast<int16_t>(x0), static_cast<int16_t>(y0), static_cast<int16_t>(x1), static_cast<int16_t>(y1)};
        else box = {static_cast<int16_t>(std::min<int>(box.x0, x0)), static_cast<int16_t>(std::min<int>(box.y0, y0)),
                    static_cast<int16_t>(std::max<int>(box.x1, x1)), static_cast<int16_t>(std::max<int>(box.y1, y1))};
        any = true;
    }
    return any && box.x0 <= box.x1 && box.y0 <= box.y1;
}

int text_width(const Font &f, const char *s) { return text_width(f, strpack::sv_of(s)); }

int text_width(const Font &f, std::string_view s) {
    if (strpack::is_packed(s)) return strpack::cells_rt(s.data()) * f.adv;
    int n = 0;
    for (size_t i = 0; i < s.size();) { next_codepoint(s, i); n++; }
    return n * f.adv;
}

TextBounds badge_text_bounds(const Font &f, std::string_view s) {
    char dec[64];
    s = strpack::unpack(s, dec);
    const Glyph *cap = lookup(f, 'H');
    const int cap_y0 = cap ? f.ascent - cap->top() : 0;
    const int cap_h = cap ? cap->h : f.height;
    int pen = 0;
    int min_x = 0, max_x = -1, min_y = 0, max_y = -1;
    for (size_t i = 0; i < s.size();) {
        const Glyph *g = find_glyph(f, next_codepoint(s, i));
        if (g && g->w > 0 && g->h > 0) {
            const int x0 = pen + g->left, x1 = x0 + g->w;
            const int y0 = f.ascent - g->top(), y1 = y0 + g->h;
            if (max_x < 0 || x0 < min_x) min_x = x0;
            if (max_x < 0 || x1 > max_x) max_x = x1;
            if (max_y < 0 || y0 < min_y) min_y = y0;
            if (max_y < 0 || y1 > max_y) max_y = y1;
        }
        pen += f.adv;
    }
    if (max_x < 0) return {0, pen, cap_y0, cap_h};
    const bool has_cap = cap && min_y <= cap_y0 + 1;
    return {min_x, max_x - min_x, has_cap ? cap_y0 : min_y, has_cap ? cap_h : (max_y - min_y)};
}

int render_row_span(const Font &f, std::string_view s, int row, const uint16_t (&lut)[16],
                    uint16_t *out, int x0, int count) {
    const int width = text_width(f, s);
    const int x1 = x0 + count < width ? x0 + count : width;   // one past the last column served
    const int n = x1 > x0 ? x1 - x0 : 0;
    for (int x = 0; x < n; x++) out[x] = lut[0];

    int pen = 0;
    for (size_t i = 0; i < s.size() && pen < x1;) {
        const Glyph *g = find_glyph(f, next_codepoint(s, i));
        if (g) {
            // The ink box starts (ascent - top) rows below the top of the line box.
            int gy = row - (f.ascent - g->top());
            if (gy >= 0 && gy < g->h) {
                // The columns of the ink box inside the window [x0, x1); the decoder starts on the first.
                const int gx0 = x0 - pen - g->left > 0 ? x0 - pen - g->left : 0;
                const int gx1 = x1 - pen - g->left < g->w ? x1 - pen - g->left : g->w;
                if (gx0 < gx1) {
                    Pix px = open_at(f, *g, gx0, gy);
                    uint16_t *dst = out + (pen + g->left - x0);
                    for (int gx = gx0; gx < gx1; gx++) {
                        const uint8_t l = px.next();
                        if (l) dst[gx] = lut[l];   // glyph ink lies inside its cell: no overlap to merge
                    }
                }
            }
        }
        pen += f.adv;
    }
    return n;
}

int render_row(const Font &f, std::string_view s, int row, const uint16_t (&lut)[16],
               uint16_t *out, int max_px) {
    return render_row_span(f, s, row, lut, out, 0, max_px);
}

namespace {
constexpr int kFastMaxChars = 40;
constexpr int kFastMaxPx = 240;
const Glyph *g_fast_glyphs[kFastMaxChars];
Pix g_fast_pix[kFastMaxChars];
uint16_t g_fast_line[kFastMaxPx];
bool g_fast_busy = false;

[[gnu::noinline]] void render_rows_slow(const Font &f, std::string_view s, int row0, int row1, int px,
                                        const uint16_t (&lut)[16], RowEmitFn emit, void *ctx) {
    constexpr int kChunk = 80;
    uint16_t line[kChunk];
    for (int r = row0; r < row1; r++) {
        for (int x0 = 0; x0 < px; x0 += kChunk) {
            const int n = render_row_span(f, s, r, lut, line, x0, kChunk < px - x0 ? kChunk : px - x0);
            if (n <= 0) break;
            emit(line, n, ctx);
        }
    }
}
}  // namespace

void render_rows_fast(const Font &f, std::string_view s, int row0, int row1, int px,
                             const uint16_t (&lut)[16], RowEmitFn emit, void *ctx) {
    if (g_fast_busy || px <= 0 || px > kFastMaxPx || f.adv <= 0) {
        render_rows_slow(f, s, row0, row1, px, lut, emit, ctx);
        return;
    }
    int n_chars = 0;
    int pen = 0;
    for (size_t i = 0; i < s.size() && pen < px;) {
        if (n_chars >= kFastMaxChars) {
            render_rows_slow(f, s, row0, row1, px, lut, emit, ctx);
            return;
        }
        g_fast_glyphs[n_chars++] = find_glyph(f, next_codepoint(s, i));
        pen += f.adv;
    }
    const int render_px = pen < px ? pen : px;
    g_fast_busy = true;
    for (int r = row0; r < row1; r++) {
        for (int x = 0; x < render_px; x++) g_fast_line[x] = lut[0];
        for (int c = 0; c < n_chars; c++) {
            const Glyph *g = g_fast_glyphs[c];
            if (!g) continue;
            const int gy = r - (f.ascent - g->top());
            if (gy < 0 || gy >= g->h) continue;
            const int cpen = c * f.adv;
            const int gx0 = -cpen - g->left > 0 ? -cpen - g->left : 0;
            const int gx1 = render_px - cpen - g->left < g->w ? render_px - cpen - g->left : g->w;
            if (gx0 >= gx1) continue;
            Pix &p = g_fast_pix[c];
            if (r == row0 || (gy & 7) == 0) {
                p = open_at(f, *g, gx0, gy);
            } else if (gx0 > 0) {
                p.skip(gx0);
            }
            uint16_t *dst = g_fast_line + (cpen + g->left);
            for (int gx = gx0; gx < gx1; gx++) {
                const uint8_t l = p.next();
                if (l) dst[gx] = lut[l];
            }
            if (gx1 < g->w) p.skip(g->w - gx1);
        }
        emit(g_fast_line, render_px, ctx);
    }
    g_fast_busy = false;
}

int render_column(const Font &f, std::string_view s, int col, const uint16_t (&lut)[16], uint16_t *out) {
    for (int y = 0; y < f.height; y++) out[y] = lut[0];
    if (col < 0) return f.height;
    size_t i = 0;
    for (int idx = col / f.adv; ; idx--) {
        if (i >= s.size()) return f.height;
        uint32_t cp = next_codepoint(s, i);
        if (idx > 0) continue;
        const Glyph *g = find_glyph(f, cp);
        if (!g) return f.height;
        int gx = col - (col / f.adv) * f.adv - g->left;
        if (gx < 0 || gx >= g->w) return f.height;
        // One column of the box, top to bottom: each 8-row group is its own stream, entered at row start.
        const uint8_t *len = f.bitmap + g->offset;
        const uint8_t *group = len + ((g->h + 7) >> 3) - 1;
        Pix px{group, f.zmax};
        for (int gy = 0; gy < g->h; gy++) {
            if (gy && !(gy & 7)) { group += *len++; px = Pix{group, f.zmax}; }
            px.skip(gx);
            const uint8_t l = px.next();
            px.skip(g->w - gx - 1);
            const int y = f.ascent - g->top() + gy;
            if (l && y >= 0 && y < f.height) out[y] = lut[l];
        }
        return f.height;
    }
}

void render_rotated_row(const Font &f, std::string_view s, TextDir d, int sy, const uint16_t (&lut)[16],
                        uint16_t *out) {
    const int text_w = text_width(f, s);
    // Window row sy shows source column sx-independent: Ccw -> column text_w-1-sy read top-down,
    // Cw -> column sy read bottom-up (rot_source gives the per-pixel form of the same mapping).
    const SrcPos p0 = rot_source(d, text_w, f.height, 0, sy);
    render_column(f, s, p0.x, lut, out);
    if (d == TextDir::Cw) {
        for (int a = 0, b = f.height - 1; a < b; a++, b--) { uint16_t t = out[a]; out[a] = out[b]; out[b] = t; }
    }
}

}  // namespace k2
