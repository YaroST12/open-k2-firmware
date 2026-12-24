// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/list_view.hpp"
#include "k2/ui/theme.hpp"
#include <algorithm>

namespace k2 {

namespace {
// The ground, and the scroll lane: a thumb in ink2 on the ground (no track).
constexpr uint16_t kBg = theme::pal.bg;
constexpr uint16_t kTrack = theme::pal.bg;
constexpr uint16_t kThumb = theme::pal.ink2;
}

void ListView::init(const Surface &s, int16_t y, int16_t row_h, int rows, DrawRow fn, RowSig sig, void *ctx) {
    surf_ = s; y_ = y; row_h_ = row_h; fn_ = fn; sig_fn_ = sig; ctx_ = ctx;
    // The count and the scroll offset survive a re-init, so a repaint of the page (a screenshot
    // pass, a return to the page) keeps the list where it was; so does the thumb's animation state:
    // a capture pass at the same instant must render the thumb where the live screen has it.
    st_.visible = std::min(rows, kMaxRows);
    st_.set_count(st_.count);
    highlight_ = -1;
    extra_ = 0;
    invalidate();
}

void ListView::invalidate() {
    for (Slot &s : slot_) s.y = -1;
    invalidate_bar();   // the thumb keeps its position
}

void ListView::set_count(int n, bool redraw) {
    if (n == st_.count) return;
    st_.set_count(n);
    if (redraw) draw();
}

bool ListView::scroll(int delta, uint32_t now_ms, PaintBudget *bg) {
    if (!st_.scroll(delta)) return false;
    draw(now_ms, bg);
    return true;
}

void ListView::draw(uint32_t now_ms, PaintBudget *bg) {
    PaintBudget *const b = bg ? bg : budget_;
    // The rows run under the lane while the list does not overflow; a list that just started to overflow
    // paints its thumb over them (draw_bar), one that stopped must give the lane back to every row.
    // (Its last place says so: a focus that opened or closed in the same pass has reset bar_drawn_.)
    if (bar_drawn_pos_ >= 0 && !st_.overflows()) {
        for (Slot &s : slot_) s.y = -1;
        bar_drawn_ = false;
        bar_drawn_pos_ = -1;
    }
    // The focus expansion shifts the rows below it.
    const int16_t rw = static_cast<int16_t>(surf_.w - (st_.overflows() ? ListView::kBarW : 0));
    const int hi_slot = highlight_ >= st_.first() && highlight_ < st_.count && highlight_ < st_.first() + st_.visible
                            ? highlight_ - st_.first() : -1;
    for (int slot = 0; slot < st_.visible; slot++) {
        Slot &sl = slot_[slot];
        const int index = st_.first() + slot;
        const int shown = index < st_.count ? index : -1;   // -1 = empty tail slot
        const bool hi = slot == hi_slot;
        const Rect r{0, static_cast<int16_t>(y_ + slot * row_h_ + (hi_slot >= 0 && slot > hi_slot ? extra_ : 0)), rw,
                     static_cast<int16_t>(row_h_ + (hi ? extra_ : 0))};
        const uint32_t sig = sig_fn_ && shown >= 0 ? sig_fn_(ctx_, shown) : 0;
        const bool placed = sl.y == r.y && sl.h == r.h && sl.hi == hi;
        if (placed && sl.index == shown && sl.sig == sig)
            continue;   // this slot already shows exactly this state: nothing to repaint
        if (b && !b->admit(static_cast<int>(rw) * r.h, true)) return;
        sl.memo.keep = placed && sl.index >= 0;
        // An open row that just took its place reaches over the slots below: they repaint even if the focus closes again
        // before their turn (a paint cut by the budget would leave the note band over a row whose cache says it is drawn).
        if (hi && extra_ && !placed)   // (only a slot still cached at its unshifted place lies under the band)
            for (int below = slot + 1; below < st_.visible; below++)
                if (slot_[below].y == static_cast<int16_t>(y_ + below * row_h_)) slot_[below].y = -1;
        sl.index = static_cast<int16_t>(shown);
        sl.y = r.y;
        sl.h = static_cast<uint8_t>(r.h);
        sl.hi = hi;
        sl.sig = sig;
        // Became empty: wipe the whole row once, the previous content must not stay. While
        // it stays empty, skip (the page may paint other content over the tail area).
        if (shown < 0) gfx_fill(surf_, r.x, r.y, r.w, r.h, kBg);
        else fn_(ctx_, index, r, hi, sl.memo);
    }
    if (extra_) {
        // The rect is rows * row_h + extra tall; with no highlighted row in the window the last `extra_` px belong to
        // nobody and are wiped once (the rows themselves tile the rest).
        const int16_t used = static_cast<int16_t>(st_.visible * row_h_ + (hi_slot >= 0 ? extra_ : 0));
        if (used != tail_used_) {
            if (hi_slot < 0) {
                if (b && !b->admit(static_cast<int>(rw) * extra_, true)) return;
                gfx_fill(surf_, 0, static_cast<int16_t>(y_ + used), rw, extra_, kBg);
            }
            tail_used_ = used;
        }
    }
    draw_bar(now_ms, b);
}

void ListView::draw_bar(uint32_t now_ms, PaintBudget *b) {
    const int16_t bx = static_cast<int16_t>(surf_.w - ListView::kBarW);
    const int16_t track_h = static_cast<int16_t>(st_.visible * row_h_ + extra_);
    if (!st_.overflows()) {
        bar_drawn_ = false; bar_count_ = st_.count; bar_offset_ = st_.offset;
        bar_pos_ = bar_target_ = bar_drawn_pos_ = -1; bar_anim_start_ = 0;
        return;
    }
    int pos, len;
    st_.thumb(track_h, pos, len);
    // Ease the thumb towards its target so a scroll reads as a glide, not a jump. now_ms == 0
    // (no clock at this call site) jumps straight to the target.
    // The thumb state survives a re-init, so after a page re-lays the list on a shorter track (the charger wizard's
    // Results look) the old position can lie below the new track; it would paint over whatever is under the list.
    if (bar_pos_ > track_h - len) bar_pos_ = track_h - len;
    if (bar_anim_from_ > track_h - len) bar_anim_from_ = track_h - len;
    if (bar_pos_ < 0 || now_ms == 0) {
        bar_pos_ = bar_target_ = pos;
        bar_anim_start_ = 0;
    } else if (pos != bar_target_) {
        bar_anim_from_ = bar_pos_;
        bar_target_ = pos;
        bar_anim_start_ = now_ms;
    }
    if (bar_anim_start_) {
        const uint32_t el = now_ms - bar_anim_start_;
        if (el >= kThumbAnimMs) { bar_pos_ = bar_target_; bar_anim_start_ = 0; }
        else bar_pos_ = bar_anim_from_ + (bar_target_ - bar_anim_from_) * static_cast<int>(el) /
                                     static_cast<int>(kThumbAnimMs);
    }
    if (bar_drawn_ && bar_count_ == st_.count && bar_offset_ == st_.offset &&
        bar_pos_ == bar_drawn_pos_)
        return;   // the thumb on screen is already at this position
    if (b && !b->admit(ListView::kBarW * track_h, true)) return;
    // The span [a, b) of the lane less [c, d): what the thumb left, then what it took.
    const auto paint = [&](int a, int b1, int c, int d, uint16_t color) {
        gfx_fill(surf_, bx, static_cast<int16_t>(y_ + a), ListView::kBarW, static_cast<int16_t>(std::min(b1, c) - a), color);
        a = std::max(a, d);
        gfx_fill(surf_, bx, static_cast<int16_t>(y_ + a), ListView::kBarW, static_cast<int16_t>(b1 - a), color);
    };
    const int was = bar_drawn_ ? bar_drawn_pos_ : 0, was_end = bar_drawn_ ? was + bar_drawn_len_ : 0;
    paint(was, bar_drawn_ ? was_end : track_h, bar_pos_, bar_pos_ + len, kTrack);
    paint(bar_pos_, bar_pos_ + len, was, was_end, kThumb);
    bar_drawn_len_ = static_cast<int16_t>(len);
    bar_drawn_ = true; bar_count_ = st_.count; bar_offset_ = st_.offset; bar_drawn_pos_ = bar_pos_;
}

}  // namespace k2
