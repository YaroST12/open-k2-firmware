// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Drawing on the ST7789 without a framebuffer: anti-aliased text and fixed-width fields,
// streamed row by row through one 240-pixel line buffer.
#pragma once
#include <cstdint>
#include <string_view>
#include "k2/ui/font_aa.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui_layout.hpp"

namespace k2 {

// A screen-space rectangle that acts as origin and clip for everything drawn through it.
// Coordinates passed to the functions below are relative to its top-left corner.
struct Surface { int16_t x, y, w, h; };

constexpr Surface surface_of(const Rect &r) { return {r.x, r.y, r.w, r.h}; }

// gfx_fill's body. The rect travels as two words (x | y << 16, w | h << 16): all four arguments sit in registers, so none
// of the ~200 call sites stores arguments on the stack (about 300 B of code). Call gfx_fill.
constexpr uint32_t gfx_pair(int16_t lo, int16_t hi) {
    return static_cast<uint16_t>(lo) | static_cast<uint32_t>(static_cast<uint16_t>(hi)) << 16;
}
void gfx_fill_packed(const Surface &s, uint32_t xy, uint32_t wh, uint16_t color);
[[gnu::always_inline]] inline void gfx_fill(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
    gfx_fill_packed(s, gfx_pair(x, y), gfx_pair(w, h), color);
}

// Single-burst band-clipped column stream (1 px wide, h px tall) in native surface coordinates.
void gfx_stream_col(const Surface &s, int16_t x, int16_t y, int16_t h, const uint16_t *px);
// The same for a row (1 px tall, w px wide).
void gfx_stream_row(const Surface &s, int16_t x, int16_t y, int16_t w, const uint16_t *px);
// Clip a native-coordinate rect [x, y, w, h] to the active screenshot band; returns false if outside.
bool gfx_clip_rect(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h,
                   uint16_t &px0, uint16_t &py0, uint16_t &ph, int &r0);

// Map a logical rect to its NATIVE panel rect: the origin goes through the ContentViewport
// mapping, the size never scales, and the box is clipped to the viewport's destination rectangle
// (exactly like a glyph box in gfx_text). Identity when no viewport is active (a 1:1 rotation).
// An empty rect (w or h <= 0) comes back when the box lies outside the surface or the viewport.
Rect gfx_native_rect(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h);
// Fill an already-mapped native rect straight to the panel, at its native size in every rotation.
// Frames and marker squares must keep all four border lines: a fill through the viewport mapping
// can have a 1 px edge squeezed away to zero physical rows in a landscape rotation, and which
// edges vanish moves as the rows scroll.
void gfx_fill_panel(const Rect &r, uint16_t color);

// Draw UTF-8 text with its line box's top-left at (x, y); the box is painted in `bg`
// (glyphs are blended between fg and bg), so no separate clear is needed.
// Text that runs past the surface's right edge is clipped there; host builds report that to the no-truncation
// gate (trunc.hpp), because clipped copy is truncated copy.
void gfx_text(const Surface &s, const Font &f, int16_t x, int16_t y, std::string_view text,
              uint16_t fg, uint16_t bg, int16_t cell_offset = 0 K2_TRUNC_DECL);
// A C string: the length is taken once inside, not at every call site.
void gfx_text(const Surface &s, const Font &f, int16_t x, int16_t y, const char *text,
              uint16_t fg, uint16_t bg, int16_t cell_offset = 0 K2_TRUNC_DECL);

// Same, rotated by 90 degrees (see TextDir). (x, y) is the top-left of the rotated box, which is
// f.height wide and text_width tall. The glyphs are streamed transposed through one window; the
// panel's MADCTL is not touched. Nothing is drawn when the box does not fit the surface (reported to the gate).
void gfx_text_rot(const Surface &s, const Font &f, int16_t x, int16_t y, std::string_view text,
                  uint16_t fg, uint16_t bg, TextDir dir K2_TRUNC_DECL);
// A reading that stands on the panel as `was` moved by digits alone: same length, same words, units and runs.
bool digits_moved(std::string_view was, std::string_view now);
// A reading moved: the panel holds `was` at this place, font and colours and `now` is as long (both ASCII where they differ).
// Sends only what the changed glyphs moved (rotated: as gfx_text_rot, no offset) and returns true; false (nothing sent) when that
// does not hold: the caller paints in full. Only for a pass that draws to the panel (not a capture, not the erase replay).
bool gfx_text_change(const Surface &s, const Font &f, int16_t x, int16_t y, std::string_view was, std::string_view now,
                     uint16_t fg, uint16_t bg, bool rotated, TextDir dir, int16_t cell_offset = 0);

// y of the line-box top so that the text baseline lands on `baseline`.
constexpr int16_t top_for_baseline(const Font &f, int16_t baseline) {
    return static_cast<int16_t>(baseline - f.ascent);
}

// A fixed-width ASCII text field. draw() pads/aligns the text to `chars` cells and repaints
// only the cells that changed since the last call, inside its own box.
enum class Align : uint8_t { Left, Right };

// Diffing fixed-width text field helper shared by Field/SmallField and compact cell arrays.
void field_draw_buf(const Surface &s, const Font &f, int16_t x, int16_t y, uint8_t chars, Align a,
                    uint16_t fg, uint16_t bg, bool &valid, char *cur,
                    std::string_view text K2_TRUNC_DECL);

class FieldBase {
public:
    static constexpr int kMaxChars = 32;   // the charger-test list rows are 29 chars wide

    void set_colors(uint16_t fg, uint16_t bg);   // takes effect with the next invalidate()/draw
    void invalidate() { valid_ = false; }        // next draw repaints the whole box
    bool valid() const { return valid_; }
    int16_t width_px() const { return static_cast<int16_t>(chars_ * font_->adv); }
    int box_px() const { return font_ ? static_cast<int>(chars_) * font_->adv * font_->height : 0; }
    void draw_buf(char *cur, std::string_view text K2_TRUNC_DECL);
    void draw(std::string_view text K2_TRUNC_DECL);
    char *cur_data() { return reinterpret_cast<char *>(this) + sizeof(FieldBase); }

protected:
    void init_base(const Surface &s, const Font &f, int16_t x, int16_t y, uint8_t chars, uint8_t max_chars,
                   Align a, uint16_t fg, uint16_t bg);

private:
    const Font *font_ = nullptr;
    Surface surf_{};
    int16_t x_ = 0, y_ = 0;
    uint16_t fg_ = 0, bg_ = 0;
    uint8_t chars_ = 0;
    Align align_ = Align::Left;
    bool valid_ = false;
    // Fills FieldBase tail padding so SmallField::cur_ always sits at sizeof(FieldBase) on 32- and 64-bit ABIs.
    uint8_t pad_[sizeof(void *) - 3];
};

template <uint8_t MaxChars>
class SmallField : public FieldBase {
public:
    static_assert(MaxChars <= kMaxChars);
    static constexpr int kFieldChars = MaxChars;

    [[gnu::noinline]] void init(const Surface &s, const Font &f, int16_t x, int16_t y, uint8_t chars, Align a,
              uint16_t fg, uint16_t bg) {
        init_base(s, f, x, y, chars, MaxChars, a, fg, bg);
    }

private:
    // valid_ starts false and field_draw_buf overwrites cur_[0..chars-1] before setting valid_ = true.
    char cur_[MaxChars];
};

using Field = SmallField<32>;

}  // namespace k2
