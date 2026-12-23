// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Hot-path GraphsPage column painters placed in the zero-wait flash window (tools/zw_hot.txt).
#include "k2/ui/ui_graphs.hpp"

#include <algorithm>
#include <iterator>
#include <span>
#include "k2/core/hot.h"
#include "k2/drivers/lcd.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/ui_viewport.hpp"

namespace k2 {

[[gnu::noinline]] void GraphsPage::paint_col(int k, int c, const Col &now, uint8_t lim, uint8_t dot_r, int r0, int r1) const {
    const Surface &S = ctx_.screen;
    const int x0 = g_.col_x(c), cw = g_.col_x(c + 1) - x0;
    uint16_t px0 = 0, py0 = 0, h = 0;
    int off = 0;
    if (!gfx_clip_rect(S, static_cast<int16_t>(x0), static_cast<int16_t>(g_.graph_y0(k) + r0),
                       static_cast<int16_t>(cw), static_cast<int16_t>(r1 - r0 + 1), px0, py0, h, off)) return;
    r0 += off;
    r1 = r0 + h - 1;
    const uint16_t line = tone(static_cast<home::Mode>(mode_), band_color(k));
    const uint16_t dot = mode_ == static_cast<uint8_t>(home::Mode::Stale) ? kDim : kText;
    const int dx0 = dot_x0();
    uint16_t buf[4 * 16];
    const int kRows = cw > 0 ? static_cast<int>(std::size(buf)) / cw : 1;   // whole rows of the column at a time (a column is a few px wide)
    lcd::stream_begin(px0, py0, static_cast<uint16_t>(px0 + cw - 1), static_cast<uint16_t>(py0 + h - 1));
    for (int r = r0; r <= r1; r += kRows) {
        const int re = std::min(r + kRows - 1, r1);
        // Rows a..b of the column, the part of them in this piece, in one colour; the later layer wins.
        const auto lay = [&](int a, int b, int i0, int i1, uint16_t color) {
            for (int y = std::max(a, r), e = std::min(b, re); y <= e; y++)
                for (int i = i0; i < i1; i++) buf[(y - r) * cw + i] = color;
        };
        const int n = (re - r + 1) * cw;
        std::fill(buf, buf + n, kBg);
        if (lim != kNoRow) lay(lim, lim, 0, cw, kWattL);
        if (now.lo != kNoRow) lay(now.lo, now.hi, 0, cw, line);
        if (dot_r != kNoRow) lay(dot_r, dot_r + 2, std::max(dx0 - x0, 0), std::min(dx0 + 3 - x0, cw), dot);
        lcd::stream_pixels({buf, static_cast<size_t>(n)});
    }
    lcd::stream_end();
}

bool GraphsPage::paint_graph(int k) {
    Col now[graphs::kCols];
    uint8_t now_lim[graphs::kCols / 2];
    uint8_t now_dot = kNoRow;
    want(k, now, now_lim, now_dot);
    const int gh = g_.graph_rows();
    const int dx0 = dot_x0();
    if (col_[k][0].lo == kUnknown && col_[k][graphs::kCols - 1].lo == kUnknown) {   // the page opens: the ground at once, then only the trace
        const int x0 = g_.col_x(0), w = g_.col_x(graphs::kCols) - x0;
        if (ctx_.budget && !ctx_.budget->admit(w * gh, true, true)) return false;
        gfx_fill(ctx_.screen, static_cast<int16_t>(x0), static_cast<int16_t>(g_.graph_y0(k)), static_cast<int16_t>(w), static_cast<int16_t>(gh), kBg);
        std::fill(std::begin(col_[k]), std::end(col_[k]), Col{kNoRow, kNoRow});
        if (k == 0) std::fill(std::begin(lim_), std::end(lim_), kNoRow);
        dot_row_[k] = kNoRow;
    }
    const uint8_t was_dot_row = dot_row_[k];
    const uint16_t line = tone(static_cast<home::Mode>(mode_), band_color(k));
    // A column that gains its piece of the trace and nothing else.
    const auto plain = [&](int c) {
        const int x0 = g_.col_x(c), x1 = g_.col_x(c + 1) - 1;
        return col_[k][c].lo == kNoRow && now[c].lo != kNoRow && !(x0 <= dx0 + 2 && x1 >= dx0) &&
               !(k == 0 && (c & 1) && (now_lim[c >> 1] != kNoRow || lim_[c >> 1] != kNoRow));
    };
    for (int c = 0; c < graphs::kCols; c++) {
        Col &was = col_[k][c];
        const Col &is = now[c];
        if (plain(c)) {   // with its neighbours of the same height it is one rectangle
            int e = c + 1;
            while (e < graphs::kCols && now[e].lo == is.lo && now[e].hi == is.hi && plain(e)) e++;
            const int x0 = g_.col_x(c), w = g_.col_x(e) - x0, h = is.hi - is.lo + 1;
            if (!admit(ctx_.budget, w * h)) return false;
            gfx_fill(ctx_.screen, static_cast<int16_t>(x0), static_cast<int16_t>(g_.graph_y0(k) + is.lo), static_cast<int16_t>(w),
                     static_cast<int16_t>(h), line);
            std::fill(col_[k] + c, col_[k] + e, is);
            c = e - 1;
            continue;
        }
        const bool odd_w = k == 0 && (c & 1);
        const uint8_t is_lim = odd_w ? now_lim[c >> 1] : kNoRow;
        const int x0 = g_.col_x(c), cw = g_.col_x(c + 1) - x0;
        const bool covers_dot = x0 <= dx0 + 2 && x0 + cw - 1 >= dx0;
        const uint8_t is_dot = covers_dot ? now_dot : kNoRow;
        const uint8_t was_dot = covers_dot ? was_dot_row : kNoRow;
        int r0 = gh, r1 = -1;
        auto take = [&](int a, int b) { if (a < r0) r0 = a; if (b > r1) r1 = b; };
        if (was.lo == kUnknown) {
            take(0, gh - 1);
        } else {
            if (was.lo != is.lo || was.hi != is.hi) {
                if (was.lo != kNoRow) take(was.lo, was.hi);
                if (is.lo != kNoRow) take(is.lo, is.hi);
            }
            if (odd_w && lim_[c >> 1] != is_lim) {
                if (lim_[c >> 1] != kNoRow) take(lim_[c >> 1], lim_[c >> 1]);
                if (is_lim != kNoRow) take(is_lim, is_lim);
            }
            if (was_dot != is_dot) {
                if (was_dot != kNoRow) take(was_dot, was_dot + 2);
                if (is_dot != kNoRow) take(is_dot, is_dot + 2);
            }
        }
        if (r1 < r0) continue;
        if (!admit(ctx_.budget, cw * (r1 - r0 + 1))) return false;
        paint_col(k, c, is, is_lim, is_dot, r0, r1);
        was = is;
        if (odd_w) lim_[c >> 1] = is_lim;
    }
    dot_row_[k] = now_dot;
    return true;
}

}  // namespace k2
