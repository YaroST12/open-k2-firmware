// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/gfx.hpp"
#include <algorithm>
#include "k2/core/hot.h"
#include "k2/core/strpack.hpp"
#include "k2/ui/blend.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/ui_viewport.hpp"

#include "k2/drivers/lcd.hpp"

namespace k2 {

namespace {
constexpr int kMaxLineH = 32;
constexpr int kBlendCacheSize = 4;
struct BlendCacheEntry {
    uint16_t fg = 0;
    uint16_t bg = 0;
    bool valid = false;
    uint16_t lut[16]{};
};
BlendCacheEntry g_blend_cache[kBlendCacheSize];
uint8_t g_blend_next = 0;

const uint16_t (&cached_blend_lut(uint16_t fg, uint16_t bg))[16] {
    for (int i = 0; i < kBlendCacheSize; i++) {
        if (g_blend_cache[i].valid && g_blend_cache[i].fg == fg && g_blend_cache[i].bg == bg) {
            return g_blend_cache[i].lut;
        }
    }
    BlendCacheEntry &e = g_blend_cache[g_blend_next];
    g_blend_next = static_cast<uint8_t>((g_blend_next + 1) & (kBlendCacheSize - 1));
    e.fg = fg;
    e.bg = bg;
    e.valid = true;
    make_blend_lut(fg, bg, e.lut);
    return e.lut;
}

void emit_lcd_row(const uint16_t *row, int n, void *) {
    lcd::stream_pixels({row, static_cast<std::size_t>(n)});
}

// Columns [c0, c0 + n) of each rendered row: the damage box of one field cell.
struct Slice { int c0, n; };
void emit_lcd_slice(const uint16_t *row, int, void *ctx) {
    const Slice &sl = *static_cast<const Slice *>(ctx);
    lcd::stream_pixels({row + sl.c0, static_cast<std::size_t>(sl.n)});
}
}  // namespace

void gfx_fill_packed(const Surface &s, uint32_t xy, uint32_t wh, uint16_t color) {
    int16_t x = static_cast<int16_t>(xy), y = static_cast<int16_t>(xy >> 16);
    int16_t w = static_cast<int16_t>(wh), h = static_cast<int16_t>(wh >> 16);
    if (x < 0) { w = static_cast<int16_t>(w + x); x = 0; }
    if (y < 0) { h = static_cast<int16_t>(h + y); y = 0; }
    if (x + w > s.w) w = static_cast<int16_t>(s.w - x);
    if (y + h > s.h) h = static_cast<int16_t>(s.h - y);
    if (w <= 0 || h <= 0) return;
    lcd::fill_rect(static_cast<uint16_t>(s.x + x), static_cast<uint16_t>(s.y + y),
                     static_cast<uint16_t>(w), static_cast<uint16_t>(h), color);
}

bool gfx_clip_rect(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h,
                          uint16_t &px0, uint16_t &py0, uint16_t &ph, int &r0) {
    if (w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > s.w || y + h > s.h) return false;
    const uint16_t base_y = static_cast<uint16_t>(s.y + y);
    py0 = base_y;
    ph = static_cast<uint16_t>(h);
    if (!lcd::clip_to_band(py0, ph)) return false;
    px0 = static_cast<uint16_t>(s.x + x);
    r0 = static_cast<int>(py0 - base_y);
    return true;
}

void gfx_stream_col(const Surface &s, int16_t x, int16_t y, int16_t h, const uint16_t *px) {
    uint16_t px0 = 0, py0 = 0, ph = 0;
    int r0 = 0;
    if (!gfx_clip_rect(s, x, y, 1, h, px0, py0, ph, r0)) return;
    lcd::stream_begin(px0, py0, px0, static_cast<uint16_t>(py0 + ph - 1));
    lcd::stream_pixels({px + r0, static_cast<std::size_t>(ph)});
    lcd::stream_end();
}

void gfx_stream_row(const Surface &s, int16_t x, int16_t y, int16_t w, const uint16_t *px) {
    uint16_t px0 = 0, py0 = 0, ph = 0;
    int r0 = 0;
    if (!gfx_clip_rect(s, x, y, w, 1, px0, py0, ph, r0)) return;
    lcd::stream_begin(px0, py0, static_cast<uint16_t>(px0 + w - 1), py0);
    lcd::stream_pixels({px, static_cast<std::size_t>(w)});
    lcd::stream_end();
}

Rect gfx_native_rect(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h) {
    if (x < 0 || y < 0) return {0, 0, 0, 0};
    if (x + w > s.w) w = static_cast<int16_t>(s.w - x);
    if (y + h > s.h) h = static_cast<int16_t>(s.h - y);
    if (w <= 0 || h <= 0) return {0, 0, 0, 0};
    return ContentViewport::native_rect(
        {static_cast<int16_t>(s.x + x), static_cast<int16_t>(s.y + y), w, h});
}

void gfx_fill_panel(const Rect &r, uint16_t color) {
    if (r.w <= 0 || r.h <= 0) return;
    ContentViewport::Pause unscaled;   // the box is already in panel pixels: draw it directly
    lcd::fill_rect(static_cast<uint16_t>(r.x), static_cast<uint16_t>(r.y),
                   static_cast<uint16_t>(r.w), static_cast<uint16_t>(r.h), color);
}

void gfx_text(const Surface &s, const Font &f, int16_t x, int16_t y, const char *text,
              uint16_t fg, uint16_t bg, int16_t cell_offset K2_TRUNC_DEF) {
    gfx_text(s, f, x, y, strpack::sv_of(text), fg, bg, cell_offset K2_TRUNC_ARG);
}

void gfx_text(const Surface &s, const Font &f, int16_t x, int16_t y, std::string_view text,
              uint16_t fg, uint16_t bg, int16_t cell_offset K2_TRUNC_DEF) {
    if (x < 0 || y < 0 || x >= s.w || y >= s.h || text.empty()) return;
    char dec[80];
    text = strpack::unpack(text, dec);
    K2_EXPECT_PLAIN(text);   // host: packed bytes that were copied before decoding would show as junk glyphs
    int px = text_width(f, text);
    int room = s.w - x - cell_offset;
    // Landscape stretches origins but not glyphs: text anchored on the mapped right edge may start in the last source columns
    // yet still end inside the panel region, so the room is what the stretched span leaves.
    if (px > room && ContentViewport::scaled())
        room = ContentViewport::mapped_rect({static_cast<int16_t>(s.x + x), static_cast<int16_t>(s.y + y),
                                             static_cast<int16_t>(s.w - x), 1}).w - cell_offset;
    if (px > room) {
        K2_TRUNC_NOTE(trunc::Kind::Clip, text, room);
        px = room;
    }
    int rows = f.height;
    if (rows > s.h - y) rows = s.h - y;
    const Rect native = ContentViewport::native_rect(
        {static_cast<int16_t>(s.x + x), static_cast<int16_t>(s.y + y),
         static_cast<int16_t>(px), static_cast<int16_t>(rows)}, cell_offset);
    px = native.w;
    rows = native.h;
    if (px <= 0 || rows <= 0) return;
    ContentViewport::Pause unscaled_glyphs;
    int cr0 = 0, cr1 = rows;
    {   // a strip capture keeps only a few rows and re-renders the screen per strip: skip rows outside it
        uint16_t band_y = static_cast<uint16_t>(native.y), band_h = static_cast<uint16_t>(rows);
        if (!lcd::clip_to_band(band_y, band_h)) return;
        cr0 = static_cast<int>(band_y) - native.y;
        cr1 = cr0 + static_cast<int>(band_h);
    }

    const uint16_t (&lut)[16] = cached_blend_lut(fg, bg);

    lcd::stream_begin(static_cast<uint16_t>(native.x), static_cast<uint16_t>(native.y + cr0),
                     static_cast<uint16_t>(native.x + px - 1), static_cast<uint16_t>(native.y + cr1 - 1));
    render_rows_fast(f, text, cr0, cr1, px, lut, emit_lcd_row, nullptr);
    lcd::stream_end();
    K2_TEXT_DRAWN(f, text, s.x + x, s.y + y, native.x, native.y, px, rows, -1);
}

void gfx_text_rot(const Surface &s, const Font &f, int16_t x, int16_t y, std::string_view text,
                  uint16_t fg, uint16_t bg, TextDir dir K2_TRUNC_DEF) {
    if (text.empty()) return;
    char dec[80];
    text = strpack::unpack(text, dec);
    K2_EXPECT_PLAIN(text);
    const int tw = text_width(f, text);
    if (f.height > kMaxLineH || x < 0 || y < 0 || x + f.height > s.w || y + tw > s.h) {
        K2_TRUNC_NOTE(trunc::Kind::Clip, text, s.h - y);   // nothing is drawn at all
        return;
    }
    int sy0 = 0, sy1 = tw;
    {   // as in gfx_text: skip rotated rows outside the capture strip
        uint16_t band_y = static_cast<uint16_t>(s.y + y), band_h = static_cast<uint16_t>(tw);
        if (!lcd::clip_to_band(band_y, band_h)) return;
        sy0 = static_cast<int>(band_y) - (s.y + y);
        sy1 = sy0 + static_cast<int>(band_h);
    }
    const uint16_t (&lut)[16] = cached_blend_lut(fg, bg);
    uint16_t col[kMaxLineH];

    lcd::stream_begin(static_cast<uint16_t>(s.x + x), static_cast<uint16_t>(s.y + y + sy0),
                     static_cast<uint16_t>(s.x + x + f.height - 1), static_cast<uint16_t>(s.y + y + sy1 - 1));
    for (int sy = sy0; sy < sy1; sy++) {
        render_rotated_row(f, text, dir, sy, lut, col);
        lcd::stream_pixels({col, static_cast<std::size_t>(f.height)});
    }
    lcd::stream_end();
    K2_TEXT_DRAWN(f, text, s.x + x, s.y + y, s.x + x, s.y + y, f.height, tw, static_cast<int>(dir));
}

namespace {
// One changed cell of a string: only its glyph_change_box (text.hpp) is rendered and sent. (x, y): the string's place as gfx_text
// takes it and `at` the cell's px in it (native in every rotation); `turn`: the top-left of a gfx_text_rot cell, f.height wide.
void paint_cell_damage(const Surface &s, const Font &f, int16_t x, int16_t y, int at, char was, char now,
                       uint16_t fg, uint16_t bg, const TextDir *turn = nullptr) {
    CellBox b{};
    if (!glyph_change_box(f, static_cast<unsigned char>(was), static_cast<unsigned char>(now), b)) return;   // two inkless keys
    Rect cell = {static_cast<int16_t>(s.x + x), static_cast<int16_t>(s.y + y), f.height, f.adv};
    struct { int x0, y0, x1, y1; } u{b.x0, b.y0, b.x1, b.y1};
    if (!turn) {
        cell = ContentViewport::native_rect({cell.x, cell.y, static_cast<int16_t>(f.adv), std::min<int16_t>(f.height, static_cast<int16_t>(s.h - y))}, at);
    } else if (*turn == TextDir::Ccw) {
        u = {b.y0, f.adv - 1 - b.x1, b.y1, f.adv - 1 - b.x0};
    } else {
        u = {f.height - 1 - b.y1, b.x0, f.height - 1 - b.y0, b.x1};
    }
    u.x1 = std::min<int>(u.x1, cell.w - 1); u.y1 = std::min<int>(u.y1, cell.h - 1);
    if (u.x0 > u.x1 || u.y0 > u.y1) return;
    ContentViewport::Pause unscaled_glyphs;
    const uint16_t (&lut)[16] = cached_blend_lut(fg, bg);
    Slice sl{u.x0, u.x1 - u.x0 + 1};
    lcd::stream_begin(static_cast<uint16_t>(cell.x + u.x0), static_cast<uint16_t>(cell.y + u.y0),
                      static_cast<uint16_t>(cell.x + u.x1), static_cast<uint16_t>(cell.y + u.y1));
    const std::string_view glyph(&now, 1);
    if (!turn) render_rows_fast(f, glyph, u.y0, u.y1 + 1, f.adv, lut, emit_lcd_slice, &sl);
    for (int r = u.y0; turn && r <= u.y1; r++) {
        uint16_t col[kMaxLineH];
        render_rotated_row(f, glyph, *turn, r, lut, col);
        emit_lcd_slice(col, f.height, &sl);
    }
    lcd::stream_end();
    K2_TEXT_DRAWN(f, glyph, s.x + x + (turn ? 0 : at), s.y + y, cell.x, cell.y, cell.w, cell.h, turn ? static_cast<int>(*turn) : -1);
}

// One diff key per cell: ASCII as is, a wider glyph folded into 0x80..0xFF (the fonts' few, the arrows and the degree sign,
// fold apart).
char cell_key(uint32_t cp) { return static_cast<char>(cp < 0x80 ? cp : 0x80 | ((cp ^ (cp >> 7)) & 0x7F)); }
constexpr char kBlanks[FieldBase::kMaxChars + 1] = "                                ";   // k2-plain: char array
static_assert(sizeof kBlanks == FieldBase::kMaxChars + 1);
}  // namespace

bool digits_moved(std::string_view was, std::string_view now) {
    if (was.empty() || was.size() != now.size()) return false;
    for (std::size_t i = 0; i < now.size(); i++)
        if (was[i] != now[i] && (was[i] < '0' || was[i] > '9' || now[i] < '0' || now[i] > '9')) return false;
    return true;
}

bool gfx_text_change(const Surface &s, const Font &f, int16_t x, int16_t y, std::string_view was, std::string_view now,
                     uint16_t fg, uint16_t bg, bool rotated, TextDir dir, int16_t cell_offset) {
    if (was.size() != now.size()) return false;
    for (std::size_t i = 0; i < now.size(); i++)
        if (was[i] != now[i] && static_cast<unsigned char>(was[i] | now[i]) >= 0x80) return false;
    K2_OVERLAP_OK;   // a glyph takes its own cell of the string on the panel
    // a string turned to read up starts at its end
    int at = rotated && dir == TextDir::Ccw ? text_width(f, now) - f.adv : cell_offset;
    for (std::size_t i = 0; i < now.size(); i++) {
        if ((now[i] & 0xC0) == 0x80) continue;   // the rest of a wider glyph: one cell
        if (was[i] != now[i]) {
            paint_cell_damage(s, f, x, static_cast<int16_t>(rotated ? y + at : y), at, was[i], now[i], fg, bg, rotated ? &dir : nullptr);
        }
        at += rotated && dir == TextDir::Ccw ? -f.adv : f.adv;
    }
    return true;
}

// Cells, not bytes: a two-byte glyph (the degree sign) takes one cell, so right-aligned text still ends on the last one.
void field_draw_buf(const Surface &s, const Font &f, int16_t x, int16_t y, uint8_t chars, Align a,
                           uint16_t fg, uint16_t bg, bool &valid, char *cur,
                           std::string_view text K2_TRUNC_DEF) {
    K2_EXPECT_PLAIN(text);   // a Field diffs raw bytes: callers decode first
    if (chars > FieldBase::kMaxChars) chars = FieldBase::kMaxChars;
    char next[FieldBase::kMaxChars];
    int len = 0;
    size_t bytes = 0;
    bool ascii = true;
    while (bytes < text.size() && len < chars) {
        const uint32_t cp = next_codepoint(text, bytes);
        ascii = ascii && cp < 0x80;
        next[len++] = cell_key(cp);
    }
    if (bytes < text.size())
        K2_TRUNC_NOTE(trunc::Kind::Cut, text, static_cast<int>(chars) * f.adv);   // a field never wraps or grows
    text = text.substr(0, bytes);
    const int pad = a == Align::Right ? chars - len : 0;
    for (int i = len - 1; i >= 0 && pad; i--) next[pad + i] = next[i];
    for (int i = 0; i < pad; i++) next[i] = ' ';
    for (int i = pad + len; i < chars; i++) next[i] = ' ';

    int first = 0, last = chars - 1;
    if (valid) {
        while (first <= last && next[first] == cur[first]) first++;
        while (last >= first && next[last] == cur[last]) last--;
        if (first > last) return;                       // nothing changed
    }
    // A valid ASCII field that fits its surface, drawn to the panel: only the changed cells, each only where its glyphs differ.
    // A capture sink or the erase replay redraws whole (their pass owns every pixel), as does a wider glyph (folded key).
    bool damage = valid && x >= 0 && y >= 0 && x + chars * f.adv <= s.w && y < s.h && ContentViewport::to_panel() && !lcd::get_erase();
    for (int i = first; damage && i <= last; i++)
        damage = static_cast<unsigned char>(cur[i]) < 0x80 && static_cast<unsigned char>(next[i]) < 0x80;
    char was[FieldBase::kMaxChars];
    for (int i = 0; i < chars; i++) { was[i] = cur[i]; cur[i] = next[i]; }
    valid = true;
    K2_FIELD_SCOPE(static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(&f)) * 31u + static_cast<unsigned>((s.x + x) * 257 + s.y + y));
    if (damage) {
        for (int i = first; i <= last; i++)
            if (was[i] != next[i]) paint_cell_damage(s, f, x, y, i * f.adv, was[i], next[i], fg, bg);
        return;
    }
    if (ascii) {
        gfx_text(s, f, x, y,
                 std::string_view(next + first, static_cast<size_t>(last - first + 1)), fg, bg,
                 static_cast<int16_t>(first * f.adv) K2_TRUNC_ARG);
        return;
    }
    // a wider glyph: the keys are not the bytes, so the blanks and the text's own bytes each go to their cells
    auto blanks = [&](int c0, int c1) {
        if (c0 <= c1)
            gfx_text(s, f, x, y, std::string_view(kBlanks, static_cast<size_t>(c1 - c0 + 1)), fg, bg,
                     static_cast<int16_t>(c0 * f.adv) K2_TRUNC_ARG);
    };
    const int t0 = first > pad ? first : pad, t1 = last < pad + len - 1 ? last : pad + len - 1;
    if (t0 > t1) {
        blanks(first, last);
        return;
    }
    blanks(first, t0 - 1);
    size_t b0 = 0;
    for (int g = pad; g < t0; g++) next_codepoint(text, b0);
    size_t b1 = b0;
    for (int g = t0; g <= t1; g++) next_codepoint(text, b1);
    gfx_text(s, f, x, y, text.substr(b0, b1 - b0), fg, bg, static_cast<int16_t>(t0 * f.adv) K2_TRUNC_ARG);
    blanks(t1 + 1, last);
}

[[gnu::noinline]] void FieldBase::init_base(const Surface &s, const Font &f, int16_t x, int16_t y, uint8_t chars, uint8_t max_chars,
                          Align a, uint16_t fg, uint16_t bg) {
    surf_ = s; font_ = &f; x_ = x; y_ = y; align_ = a;
    chars_ = chars > max_chars ? max_chars : chars;
    fg_ = fg; bg_ = bg;
    valid_ = false;
}

void FieldBase::set_colors(uint16_t fg, uint16_t bg) {
    if (fg != fg_ || bg != bg_) valid_ = false;
    fg_ = fg;
    bg_ = bg;
}

void FieldBase::draw_buf(char *cur, std::string_view text K2_TRUNC_DEF) {
    field_draw_buf(surf_, *font_, x_, y_, chars_, align_, fg_, bg_, valid_, cur, text K2_TRUNC_ARG);
}

void FieldBase::draw(std::string_view text K2_TRUNC_DEF) {
    field_draw_buf(surf_, *font_, x_, y_, chars_, align_, fg_, bg_, valid_, cur_data(), text K2_TRUNC_ARG);
}

}  // namespace k2
