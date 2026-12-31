// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// A reusable vertical list: fixed row height, a row-draw callback, a total count and a scroll
// offset. Scrolling clamps at both ends (no wrap) and redraws only the list's own rows: a row that
// stays in its place sends only the parts that changed (RowMemo). A thin scrollbar shows
// only while the list overflows; its thumb eases towards the target position.
//
// ListState is the pure part (offset arithmetic, thumb geometry); ListView adds the drawing.
#pragma once
#include <array>
#include <bit>
#include <cstdint>
#include "k2/core/bss_zero.hpp"
#include "k2/ui/gfx.hpp"
#include "k2/ui/ui_types.hpp"

namespace k2 {

struct ListState {
    // count / offset: zero defaults elided on ARM (the only default-initialised instance is ListView::st_ inside the .bss
    // global Ui; every other ListState is a value (`ListState{}`, `{n, v, o}`) or a host test local).
    int count K2_BSS_ZERO;
    int visible = 1;     // rows that fit in the list rect
    int offset K2_BSS_ZERO;      // index of the first shown row

    bool overflows() const { return count > visible; }
    int max_offset() const { return overflows() ? count - visible : 0; }
    int first() const { return offset; }
    int end() const { return offset + visible < count ? offset + visible : count; }   // one past last shown

    // Returns true when the offset changed (a shrinking list can pull it back).
    bool set_count(int n) {
        count = n < 0 ? 0 : n;
        return clamp_offset();
    }
    // Moves by `delta` rows, clamped at the ends. True when the offset changed.
    bool scroll(int delta) {
        const int before = offset;
        offset += delta;
        clamp_offset();
        return offset != before;
    }
    // Scrollbar thumb inside a track `track_h` px tall: start and length.
    void thumb(int track_h, int &pos, int &len) const {
        constexpr int kMinLen = 6;
        if (!overflows()) { pos = 0; len = track_h; return; }
        len = track_h * visible / count;
        if (len < kMinLen) len = kMinLen;
        if (len > track_h) len = track_h;
        pos = (track_h - len) * offset / max_offset();
    }

private:
    bool clamp_offset() {
        const int before = offset;
        if (offset > max_offset()) offset = max_offset();
        if (offset < 0) offset = 0;
        return offset != before;
    }
};

// What a painted row holds, kept per slot for the row painter: its parts (marker, texts, tail) as boxes in the row, each with a
// hash of its look, so a repaint in place sends the parts that changed and wipes only the old ones.
struct RowMemo {
    struct Part {
        uint8_t x = 0, dy = 0, w = 0, h = 0;   // w 0 = nothing there; dy from the row's top
        uint32_t sig = 0;
        bool operator==(const Part &o) const { return std::bit_cast<uint64_t>(*this) == std::bit_cast<uint64_t>(o); }
    };
    static constexpr int kParts = 5;
    bool keep K2_BSS_ZERO;     // the row was painted at this place, height and highlight before: its ground stands
    uint8_t look K2_BSS_ZERO;  // the painter's own: what else must match for the ground to stand
    std::array<Part, kParts> part K2_BSS_ZERO;
};

class ListView {
public:
#ifdef __arm__
    ListView() {}   // K2_BSS_OBJ deletes the implicit default ctor
#endif
    static constexpr int kMaxRows = 14;   // the dense lists (16 px, 14 px timeline) show up to 14 rows
    static constexpr int kBarW = 3;   // scrollbar width: the right-most px of the list surface
    // Paints row `index` into `r` (surface coordinates, as wide as the row spans now). `highlighted` marks the highlight row
    // (-1 = none by default). The painter owns every pixel of `r`, ground included; with `m.keep` the ground of the last paint
    // stands and `m` still says what lies on it.
    using DrawRow = void (*)(void *ctx, int index, const Rect &r, bool highlighted, RowMemo &m);
    // Content signature of row `index`: draw() asks it for every shown row and repaints a row whose signature changed while its
    // index and highlight stayed.
    using RowSig = uint32_t (*)(void *ctx, int index);

    // The list occupies y .. y + rows * row_h over the surface's width. The scrollbar takes the right-most 3 px while the list
    // overflows; otherwise the rows run under that lane (no notch beside a focused row, and the page needs no lane painter).
    void init(const Surface &s, int16_t y, int16_t row_h, int rows, DrawRow fn, RowSig sig, void *ctx);

    // Expanding focus (the kit's RowList): the highlighted row is `px` taller than the others and the rows below it
    // shift down by `px`. The list rect is rows * row_h + px tall, whichever row has the focus, so a focus move only
    // repaints the rows whose position or highlight changed; the part of the rect no row covers (the highlight is outside
    // the window) is wiped once. Reset to 0 by init().
    void set_focus_extra(int16_t px) { extra_ = px; }
    // Moves the window to `offset` (clamped) without drawing: the caller's next draw() paints it once.
    void set_offset(int offset) { st_.scroll(offset - st_.offset); }

    // Sets the total row count; redraws when the visible rows changed.
    // `redraw` = false leaves the drawing to the caller's next draw() / scroll() (a page that is about to re-scroll the
    // view would otherwise paint every row twice, once at the stale offset).
    void set_count(int n, bool redraw = true);
    // Scrolls by `delta` rows and redraws the rows. False (and no drawing) when clamped.
    // `now_ms` (0 = none) drives the scrollbar thumb easing.
    bool scroll(int delta, uint32_t now_ms = 0, PaintBudget *bg = nullptr);
    void set_highlight(int index) { highlight_ = index; }
    void set_budget(PaintBudget *bg) { budget_ = bg; }
    // Draws the visible rows that changed and the scrollbar.
    void draw(uint32_t now_ms = 0, PaintBudget *bg = nullptr);
    // Forget what is on screen (after a capture pass or a repaint of the surrounding page).
    void invalidate();
    // Forget only the scrollbar (its track height follows the focus expansion).
    void invalidate_bar() { bar_drawn_ = false; bar_count_ = bar_offset_ = -1; tail_used_ = -1; }
    // Forget the last slot: the caller wiped a part of it (the focus expansion closed over it).
    void invalidate_last() { if (st_.visible > 0) slot_[st_.visible - 1].y = -1; }

    const ListState &state() const { return st_; }
    // The thumb is between two places: draw() again, or it stays there.
    bool gliding() const { return bar_anim_start_ != 0; }

private:
    void draw_bar(uint32_t now_ms, PaintBudget *bg);

    // The one firmware instance is RowList::list_ (UiContext::rows in the .bss global Ui; the host tests build locals,
    // which keep the zeroing), so the zero defaults are elided on ARM. The non-zero defaults (-1 = unknown) stay.
    Surface surf_ K2_BSS_ZERO;
    int16_t y_ K2_BSS_ZERO, row_h_ K2_BSS_ZERO;
    DrawRow fn_ K2_BSS_ZERO;
    RowSig sig_fn_ K2_BSS_ZERO;
    void *ctx_ K2_BSS_ZERO;
    int highlight_ = -1;
    ListState st_;
    // What each slot shows: the row (-1 = an empty tail slot), its place and highlight, its signature. A slot that already
    // shows its row in that state is not repainted.
    struct Slot {
        int16_t index, y;    // y -1 = never painted: a shift repaints
        uint8_t h;
        bool hi;
        uint32_t sig;
        RowMemo memo;
    };
    int16_t extra_ K2_BSS_ZERO;               // focus expansion (set_focus_extra)
    int16_t tail_used_ = -1;          // list height the rows covered at the last draw (-1 = unknown)
    // What the scrollbar currently shows, to redraw it only when it changes.
    bool bar_drawn_ K2_BSS_ZERO;
    int16_t bar_drawn_len_ K2_BSS_ZERO;
    int bar_count_ = -1, bar_offset_ = -1;
    // Thumb easing: displayed position animates towards the target over kThumbAnimMs.
    int bar_pos_ = -1, bar_target_ = -1, bar_drawn_pos_ = -1, bar_anim_from_ K2_BSS_ZERO;
    uint32_t bar_anim_start_ K2_BSS_ZERO;
    static constexpr uint32_t kThumbAnimMs = 160;
    PaintBudget *budget_ K2_BSS_ZERO;
    uint8_t chars_ K2_BSS_ZERO;
    int16_t text_dy_ K2_BSS_ZERO;
    K2_BSS_OBJ(Slot, slot_[kMaxRows]);
};

}  // namespace k2
