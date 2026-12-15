// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/strpack.hpp"
#include "k2/ui/kit.hpp"
#include "kit_internal.hpp"
#include "k2/core/math_opt.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/ui_viewport.hpp"
#include <algorithm>

namespace k2::kit {

namespace {
bool g_browse;   // .bss zero: boot paints entered until Ui sets the ring state
// Text centred in a box (x, w) on the line whose top is `y`.
void centred_text(const Surface &s, const Font &f, int16_t x, int16_t w, int16_t y, std::string_view text, uint16_t fg, uint16_t bg) {
    char buf[kFitBuf];
    const std::string_view t = fit_text(f, text, w, buf);
    gfx_text(s, f, static_cast<int16_t>(x + (w - text_width(f, t)) / 2), y, t, fg, bg);
}
void draw_strike(const Surface &s, const Font &f, int16_t tx, int16_t ty, int16_t tw, int16_t cx, int16_t cw, uint16_t ink) {
    if (ContentViewport::scaled()) {
        const Rect n = gfx_native_rect(s, tx, ty, tw, f.height);
        const Rect m = ContentViewport::mapped_rect({static_cast<int16_t>(s.x + cx), static_cast<int16_t>(s.y + ty), cw, f.height});
        if (n.w <= 0 || n.h <= 0) return;
        const Box k = detail::strike_line(f, static_cast<int16_t>(n.x), static_cast<int16_t>(n.y), n.w, m.x, m.w);
        if (k.w > 0) gfx_fill_panel({k.x, k.y, k.w, 1}, ink);
        return;
    }
    const Box k = detail::strike_line(f, tx, ty, tw, cx, cw);
    if (k.w > 0) gfx_fill(s, k.x, k.y, k.w, k.h, ink);
}
}  // namespace

void text_cell(const Surface &s, const Font &f, int16_t x, int16_t y, unsigned chars, CellAlign align, bool data, std::string_view text,
               uint16_t color K2_TRUNC_DEF) {
    // A box wider than the surface keeps the cells that are on it (the blanks past the edge would be a clip).
    const unsigned room = s.w > x ? static_cast<unsigned>(s.w - x) / f.adv : 0u;
    if (chars > room) chars = room;
    char buf[kFitBuf];
    const int px = static_cast<int>(chars * static_cast<unsigned>(f.adv));
    const std::string_view t = data ? fit_data(f, text, px, buf K2_TRUNC_ARG) : fit_text(f, text, px, buf K2_TRUNC_ARG);
    const size_t cells = static_cast<size_t>(text_cells(t));   // cells, not bytes: a "Δ" is two bytes and one cell
    const size_t pad = chars > cells ? chars - cells : 0;
    if (align == CellAlign::RightEdge) {   // blank ground, then the text from its own origin (the landscape map stretches origins)
        const int16_t bw = static_cast<int16_t>(pad * f.adv);
        if (bw) gfx_fill(s, x, y, bw, f.height, kBg);
        gfx_text(s, f, static_cast<int16_t>(x + bw), y, t, color, kBg);
        return;
    }
    StrBuf<40> line;   // text and blanks in one gfx_text: one LCD window per cell
    if (align == CellAlign::Right) for (size_t i = 0; i < pad; ++i) line.put_char(' ');
    line.put(t);
    if (align == CellAlign::Left) for (size_t i = 0; i < pad; ++i) line.put_char(' ');
    gfx_text(s, f, x, y, line.view(), color, kBg);
}

void set_browse(bool on) { g_browse = on; }
bool browsing() { return g_browse; }

namespace detail {
LabelLayout label_layout(int16_t x, int16_t y, int16_t w, int16_t h, std::string_view label, char (&buf)[kFitBuf]) {
    const Font &f = h >= 22 ? kSmall : kLabelFont;
    const std::string_view t = fit_text(f, label, w, buf);
    const int16_t tw = static_cast<int16_t>(text_width(f, t));
    return {&f, t, {static_cast<int16_t>(x + (w - tw) / 2), static_cast<int16_t>(y + (h - f.height) / 2), tw, f.height}};
}

Box strike_line(const Font &f, int16_t tx, int16_t ty, int16_t tw, int16_t cx, int16_t cw) {
    const Glyph *gx = find_glyph(f, 'x');
    const int xh = gx ? gx->top : f.ascent * 2 / 3;
    int16_t x0 = static_cast<int16_t>(tx - 1), x1 = static_cast<int16_t>(tx + tw + 1);
    if (x0 < cx) x0 = cx;
    if (x1 > cx + cw) x1 = static_cast<int16_t>(cx + cw);
    return {x0, static_cast<int16_t>(ty + f.ascent - 1 - xh / 2), static_cast<int16_t>(x1 > x0 ? x1 - x0 : 0), 1};
}

// Drawn in panel pixels at the mapped origin (the pill's way), so the box keeps its size in landscape and the arrows hug the
// value. The row's ground is already under it.
[[gnu::noinline]] void draw_edit_tail(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h, const Font &f, std::string_view value,
                                      int16_t floor_y) {
    // right-aligned on the mapped tail edge and centred on the mapped row, as a plain tail ends there in every rotation; the
    // native box outgrows a squeezed row, so it ends a clear row above the mapped note line (the note never cuts its edge)
    const Rect m = ContentViewport::mapped_rect({static_cast<int16_t>(s.x + x), static_cast<int16_t>(s.y + y), w, h});
    const int16_t floor = ContentViewport::mapped_rect({0, static_cast<int16_t>(s.y + floor_y), 1, 1}).y;
    const Rect n{static_cast<int16_t>(m.x + m.w - w), static_cast<int16_t>(std::min<int>(m.y + (m.h - h) / 2, floor - 1 - h)), w, h};
    ContentViewport::Pause unscaled;
    const Surface p{0, 0, kScreenW, kScreenH};
    draw_frame(p, n.x, n.y, w, h, 1, kFocus);
    const int16_t tw = static_cast<int16_t>(text_width(f, value));
    const int16_t tx = static_cast<int16_t>(n.x + (w - tw) / 2), ty = static_cast<int16_t>(n.y + (h - f.height) / 2);
    const Box hole{tx, ty, tw, f.height};
    fill_except(p, {static_cast<int16_t>(n.x + 1), static_cast<int16_t>(n.y + 1), static_cast<int16_t>(w - 2), static_cast<int16_t>(h - 2)},
                &hole, 1, kTicket);
    const int16_t cy = static_cast<int16_t>(n.y + h / 2);
    for (int16_t i = 0; i < kEditArrowW; i++) {   // < and >: columns 7, 5, 3, 1 px tall towards the points
        const int16_t len = static_cast<int16_t>(1 + 2 * i);
        gfx_fill(p, static_cast<int16_t>(n.x + 3 + i), static_cast<int16_t>(cy - i), 1, len, kFocus);
        gfx_fill(p, static_cast<int16_t>(n.x + w - 4 - i), static_cast<int16_t>(cy - i), 1, len, kFocus);
    }
    gfx_text(p, f, tx, ty, value, kFocus, kTicket);
}
}  // namespace detail

int strike_px(Verdict v, std::string_view label, int16_t w, int16_t h) {
    if (v != Verdict::Skip || label.empty()) return 0;
    char buf[kFitBuf];
    const detail::LabelLayout l = detail::label_layout(0, 0, w, h, label, buf);
    return l.text.empty() ? 0 : detail::strike_line(*l.font, l.hole.x, l.hole.y, l.hole.w, 0, w).w;
}

void draw_struck_text(const Surface &s, const Font &f, int16_t x, int16_t y, std::string_view text, uint16_t ink, uint16_t bg) {
    gfx_text(s, f, x, y, text, ink, bg);
    if (text.empty()) return;
    draw_strike(s, f, x, y, static_cast<int16_t>(text_width(f, text)), 0, s.w, ink);
}

// ---- VerdictCell --------------------------------------------------------------------------------------------------------
void draw_run_mark(const Surface &s, const CellRect &cell, bool on, uint16_t under) {
    draw_frame(s, cell.x, cell.y, cell.w, cell.h, kRunFrame, on ? verdict_style(Verdict::Running).mark : under);
}

// Every pixel of the cell is streamed once: the fill leaves a hole for the label or the glyph. The exceptions are a Skip
// label's strike, a 1 px line painted over the text (strike_px), and a Running label's outline over the cell's rim (mark_px).
void draw_verdict(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h, Verdict v, const char *label,
                  uint16_t under, uint8_t kind) {
    draw_verdict(s, x, y, w, h, v, strpack::sv_of(label), under, kind);
}

void draw_verdict(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h, Verdict v, std::string_view label,
                  uint16_t under, uint8_t kind) {
    const VerdictStyle st = verdict_style(v);
    const uint16_t base = st.filled ? st.fill : under;
    Box inner{x, y, w, h};
    if (!label.empty()) {
        char buf[kFitBuf];
        const detail::LabelLayout lay = detail::label_layout(x, y, w, h, label, buf);
        const Box hole = lay.hole;
        if (v == Verdict::Partial) {   // the shape cue: a bar along the bottom edge, so a partial never reads as a pass in grey
            inner.h = static_cast<int16_t>(inner.h - kPartialBarH);
            gfx_fill(s, x, static_cast<int16_t>(y + h - kPartialBarH), w, kPartialBarH, st.ink);
        } else if (v == Verdict::Noted) {   // the shape cue: a dim bar down the left edge (listed, not measured)
            inner.x = static_cast<int16_t>(inner.x + kNotedBarW);
            inner.w = static_cast<int16_t>(inner.w - kNotedBarW);
            gfx_fill(s, x, y, kNotedBarW, h, st.mark);
        }
        fill_except(s, inner, &hole, 1, base);
        gfx_text(s, *lay.font, hole.x, hole.y, lay.text, st.ink, base);
        if (v == Verdict::Skip && !lay.text.empty()) draw_strike(s, *lay.font, hole.x, hole.y, hole.w, x, w, st.ink);
        if (kind) draw_kind_at(s, *lay.font, hole.x, hole.y, 0, OfferKind(kind), v == Verdict::None || v == Verdict::Skip, base);
        if (st.marked) draw_run_mark(s, {x, y, w, h}, true);   // over the cell's rim, after the text
        return;
    }
    // No label: the state's glyph, centred, in a square cell kept at its native size like a row marker (a squeeze dropped rows of
    // the cell and of its 1 px rims); `under` fills the rest of the mapped box.
    if (ContentViewport::scaled()) {
        const Rect m = ContentViewport::mapped_rect({static_cast<int16_t>(s.x + x), static_cast<int16_t>(s.y + y), w, h});
        const Rect n = gfx_native_rect(s, x, y, w, h);
        if (n.w != w || n.h != h) return;
        ContentViewport::Pause unscaled;
        const Surface panel{0, 0, kScreenW, kScreenH};
        if (m.x + m.w > n.x + w) gfx_fill(panel, static_cast<int16_t>(n.x + w), m.y, static_cast<int16_t>(m.x + m.w - n.x - w), m.h, under);
        if (m.y + m.h > n.y + h) gfx_fill(panel, m.x, static_cast<int16_t>(n.y + h), m.w, static_cast<int16_t>(m.y + m.h - n.y - h), under);
        draw_verdict(panel, n.x, n.y, w, h, v, label, under);
        return;
    }
    int sz = (w < h ? w : h) - 4;
    if (sz > 12) sz = 12;
    const int16_t gx = static_cast<int16_t>(x + (w - sz) / 2), gy = static_cast<int16_t>(y + (h - sz) / 2);
    const int16_t mx = static_cast<int16_t>(gx + sz / 2 - 1), my = static_cast<int16_t>(gy + sz / 2 - 1);
    Box hole{gx, gy, static_cast<int16_t>(sz), static_cast<int16_t>(sz)};
    bool solid_hole = false;
    switch (v) {
    case Verdict::None:
    case Verdict::Skip:
    case Verdict::Stopped: hole = {gx, my, static_cast<int16_t>(sz), 2}; solid_hole = true; break;
    case Verdict::Pending: hole = {mx, my, 2, 2}; solid_hole = true; break;
    case Verdict::Noted:   hole = {mx, gy, 2, static_cast<int16_t>(sz)}; solid_hole = true; break;
    case Verdict::Partial: hole = {gx, static_cast<int16_t>(my - 2), static_cast<int16_t>(sz), 6}; break;
    case Verdict::Running:
    case Verdict::Pass:
    case Verdict::Fail: break;
    }
    fill_except(s, inner, &hole, sz < 4 ? 0 : 1, base);
    if (sz < 4) return;
    if (solid_hole) {
        gfx_fill(s, hole.x, hole.y, hole.w, hole.h, st.ink);
    } else if (v == Verdict::Partial) {
        // A tilde: four columns of 2 px bars stepping mid, up, down, mid inside the 6 px strip, each column painted once.
        const int16_t q = static_cast<int16_t>(sz / 4);
        static constexpr int8_t kStep[4] = {0, -2, 2, 0};
        for (int i = 0; i < 4; i++) {
            const int16_t cx = static_cast<int16_t>(gx + i * q), cw = i == 3 ? static_cast<int16_t>(sz - 3 * q) : q;
            const int16_t above = static_cast<int16_t>(2 + kStep[i]), below = static_cast<int16_t>(2 - kStep[i]);
            if (above) gfx_fill(s, cx, static_cast<int16_t>(my - 2), cw, above, base);
            gfx_fill(s, cx, static_cast<int16_t>(my + kStep[i]), cw, 2, st.ink);
            if (below) gfx_fill(s, cx, static_cast<int16_t>(my + kStep[i] + 2), cw, below, base);
        }
    } else if (v == Verdict::Running) {
        const int16_t t = sz >= 8 ? kRunFrame : 1;
        draw_frame(s, gx, gy, static_cast<int16_t>(sz), static_cast<int16_t>(sz), t, st.mark);
        gfx_fill(s, static_cast<int16_t>(gx + t), static_cast<int16_t>(gy + t), static_cast<int16_t>(sz - 2 * t),
                 static_cast<int16_t>(sz - 2 * t), base);
    } else {
        draw_mark(s, gx, gy, sz, v == Verdict::Pass, st.ink, base);
    }
}

// ---- TopBar -------------------------------------------------------------------------------------------------------------
void draw_progress_rule(const Surface &s, int step, int segs) {
    constexpr int kSpan = kProgSegs * kProgPitch;   // 225: the segments plus one gap after the last, over 224 px
    for (int i = 0; i < segs; i++) {
        const int x0 = i * kSpan / segs, x1 = (i + 1) * kSpan / segs;
        gfx_fill(s, static_cast<int16_t>(x0), kProgY, static_cast<int16_t>(x1 - x0 - 1), kProgH, i < step ? kFocus : kRule);
    }
}

void draw_top_bar(const Surface &s, std::string_view title, int step, std::string_view badge, bool readout_follows, int segs) {
    char buf[40];
    size_t n = 0;
    if (step >= 1 && step <= segs) {
        buf[n++] = static_cast<char>('0' + step);
        buf[n++] = '/';
        buf[n++] = static_cast<char>('0' + segs);
        buf[n++] = ' ';
    }
    strpack::for_chars(title, [&](char c) { if (n < sizeof(buf)) buf[n++] = c; });
    draw_status_left(s, false, Icon::Bolt, std::string_view(buf, n), 132, badge, readout_follows);
    if (step > 0) draw_progress_rule(s, step, segs);
    else gfx_fill(s, 0, kProgY + 1, s.w, kProgH - 1, kBg);
}

// ---- RowList -------------------------------------------------------------------------------------------------------------
void draw_drill(const Surface &s, int16_t right, int16_t cy, uint16_t color) {
    // A 2 px stroke chevron, 6 wide and 9 tall: the arm rows step one px per row towards the point.
    constexpr int16_t kChevW = 6;
    for (int i = 0; i < 5; i++) {
        const int16_t x = static_cast<int16_t>(right - kChevW + i);
        gfx_fill(s, x, static_cast<int16_t>(cy - 4 + i), 2, 1, color);
        if (i < 4) gfx_fill(s, x, static_cast<int16_t>(cy + 4 - i), 2, 1, color);
    }
}

void draw_marker(const Surface &s, int16_t x, int16_t y, const RowSpec &r, uint16_t bg, int16_t size) {
    const bool on = r.state != 0;
    const uint16_t col = r.marker_color ? r.marker_color : on ? kFocus : kDim;
    // The square is drawn at its native size, clipped to the viewport (not squeezed with the row body like a plain
    // fill): in a landscape rotation the row mapping can squeeze a 1 px border line away to zero physical rows,
    // and which lines vanish moves as the rows scroll — the selection squares then lose their top or bottom edge.
    // The whole square is mapped once and every sub-rect is offset in native pixels, so the 1 px frame survives.
    const Rect m = gfx_native_rect(s, x, y, size, size);
    if (m.w <= 0 || m.h <= 0) return;
    const auto fill = [&](int16_t ox, int16_t oy, int16_t fw, int16_t fh, uint16_t c) {
        gfx_fill_panel({static_cast<int16_t>(m.x + ox), static_cast<int16_t>(m.y + oy), fw, fh}, c);
    };
    const auto frame = [&] {
        fill(0, 0, m.w, 1, col);
        fill(0, static_cast<int16_t>(m.h - 1), m.w, 1, col);
        fill(0, 1, 1, static_cast<int16_t>(m.h - 2), col);
        fill(static_cast<int16_t>(m.w - 1), 1, 1, static_cast<int16_t>(m.h - 2), col);
    };
    switch (r.marker) {
    case Marker::None: break;
    case Marker::Radio:
        if (on) {
            fill(0, 0, m.w, m.h, col);
            break;
        }
        [[fallthrough]];
    case Marker::Box3:
    case Marker::Check:
        frame();
        fill(1, 1, static_cast<int16_t>(m.w - 2), static_cast<int16_t>(m.h - 2), bg);
        if (r.marker == Marker::Box3) {
            if (r.state >= 2) fill(3, 3, 6, 6, col);
            else if (r.state == 1) fill(3, 5, 6, 2, col);
        } else if (r.marker == Marker::Check && on) {
            draw_mark(s, static_cast<int16_t>(x + 2), static_cast<int16_t>(y + 2), 8, true, col, bg);
        }
        break;
#if K2_TWIN
    case Marker::Level: {
        const int16_t in = static_cast<int16_t>(m.h - 2);
        const int16_t ink = r.state >= 2 ? in : r.state == 1 ? static_cast<int16_t>(in / 2) : 0;
        frame();
        if (in - ink > 0) fill(1, 1, static_cast<int16_t>(m.w - 2), static_cast<int16_t>(in - ink), bg);
        if (ink > 0) fill(1, static_cast<int16_t>(1 + in - ink), static_cast<int16_t>(m.w - 2), ink, col);
        break;
    }
#else
    case Marker::Level: break;
#endif
    case Marker::Verdict:
        draw_verdict(s, x, y, size, size, static_cast<Verdict>(r.state), {}, bg);
        break;
    case Marker::Icon:
        draw_icon(s, x, y, r.icon, r.marker_color ? r.marker_color : kDim, bg);
        break;
    }
}

void RowList::init(const Surface &s, int16_t y, RowFn fn, void *ctx) { bind(s, y, fn, ctx, 0, 0); }

void RowList::bind(const Surface &s, int16_t y, RowFn fn, void *ctx, int16_t dense_pitch, int16_t col2_x, int max_rows) {
    const bool rebind = ctx != ctx_;
    surf_ = s; y_ = y; fn_ = fn; ctx_ = ctx;
    dense_ = dense_pitch != 0;
    fixed_ = max_rows > 0;
    pitch_ = dense_ ? dense_pitch : kRowH;
    col2_x_ = col2_x;
    int rows = (kFooterY - y - extra()) / pitch_;
    if (fixed_ && rows > max_rows) rows = max_rows;
    if (rows > ListView::kMaxRows) rows = ListView::kMaxRows;
    list_.init(s, 0, y, 1, pitch_, rows, kSmall, draw_row_cb, this);
    list_.set_row_sig(row_sig_cb, this);
    list_.set_row_bg(kBg, kFocusFill, kBg);   // Fieldbook: white space between rows, no hairlines
    list_.set_full_lane(true);
    list_.set_self_ground(true);   // draw_row_cb paints the row's ground itself, around its text and marker
    list_.set_highlight(lit());
    if (rebind) list_.set_offset(0);
    extra_ = -1;
}

void RowList::invalidate() {
    list_.invalidate();
    extra_ = -1;
}

void RowList::fill_gap() const {
    const int16_t end = static_cast<int16_t>(y_ + list_.state().visible * pitch_ + extra());
    if (end < kFooterY) gfx_fill(surf_, 0, end, surf_.w, static_cast<int16_t>(kFooterY - end), kBg);
}

void RowList::clear_body_around(const Surface &s) {
    gfx_fill(s, 0, kBelowBar, s.w, static_cast<int16_t>(kBodyY - kBelowBar), kBg);
    gfx_fill(s, 0, kListBottom, s.w, static_cast<int16_t>(kFooterY - kListBottom), kBg);
}

// ---- HelpBox ---------------------------------------------------------------------------------------------------------------
bool paint_help(const Surface &s, int16_t y, const char *name, const char *value, const char *const *lines, int n,
                uint32_t (&sig)[kHelpSlots], PaintBudget *bg) {
    if (n > kHelpLines) n = kHelpLines;
    StrBuf<32> head;
    head.put(name).put(": ").put(value);
    constexpr int16_t w = kHelpX + kHelpMaxPx;   // the ground: x0 .. the widest line's end (the page clears the rest once)
    for (int k = 0; k < kHelpSlots; k++) {
        TextRun run{kHelpX, 0, &kLabelFont, {}, kText};
        int16_t top, h;
        if (k == 0) {
            run.y = static_cast<int16_t>(y + kHelpHeadDy);
            run.text = head.view();
            run.ink = kFocus;
            top = static_cast<int16_t>(y + kHelpRuleH);
            h = kHelpBodyDy - kHelpRuleH;
        } else {
            top = static_cast<int16_t>(y + kHelpBodyDy + (k - 1) * kHelpPitch);
            run.y = top;
            h = kHelpPitch;
            if (k <= n) strpack::assign_sv(run.text, lines[k - 1]);
        }
        const uint32_t hs = mix(k, run.text) | 1u;   // 0 means "repaint"
        if (hs == sig[k]) continue;
        const int text_px = text_width(kLabelFont, run.text) * kLabelFont.height;
        const int ground_px = w * h - text_px + (k == 0 ? s.w * kHelpRuleH : 0);
        if (bg && !bg->admit(text_px + PaintBudget::units(ground_px, true), true)) return false;
        if (k == 0) gfx_fill(s, 0, y, s.w, kHelpRuleH, kRule);
        paint_texts(s, Box{0, top, w, h}, &run, run.text.empty() ? 0 : 1, kBg);
        sig[k] = hs;
    }
    return true;
}

// ---- KvTable -------------------------------------------------------------------------------------------------------------
void kv_static_row(const Surface &s, const KvLayout &l, const char *label, int i, bool trailing_line) {
    const Font &f = detail::font_or_small(l.label_font);
    const int16_t y = kv_row_y(l, i);
    gfx_fill(s, 0, y, s.w, 1, kBg);
    const int16_t ty = static_cast<int16_t>(y + row_text_y(l.pitch, f.height));
    gfx_text(s, f, l.label_x, ty, label, kInk2, kBg);
    draw_leader(s, static_cast<int16_t>(l.label_x + text_width(f, label) + 5), static_cast<int16_t>(l.value_x - kLeaderGap),
                static_cast<int16_t>(ty + f.ascent - 2));
    if (trailing_line) gfx_fill(s, 0, kv_row_y(l, i + 1), s.w, 1, kBg);
}

void draw_dashed(const Surface &s, int16_t x0, int16_t x1, int16_t y, uint16_t ink, uint16_t bg) {
    for (int16_t x = x0; x < x1; x = static_cast<int16_t>(x + kDashOn + kDashOff)) {
        const int16_t on = static_cast<int16_t>(std::min<int>(kDashOn, x1 - x));
        gfx_fill(s, x, y, on, 1, ink);
        const int16_t off = static_cast<int16_t>(std::min<int>(kDashOff, x1 - x - on));
        if (off > 0) gfx_fill(s, static_cast<int16_t>(x + on), y, off, 1, bg);
    }
}

void kv_cells(const Surface &s, const KvLayout &l, Field *cells, int n, const uint8_t *chars) {
    const Font &f = detail::font_or_small(l.value_font);
    for (int i = 0; i < n; i++) {
        const uint8_t w = chars && chars[i] < l.value_chars ? chars[i] : l.value_chars;
        const int16_t x = l.align == Align::Right ? static_cast<int16_t>(l.value_x + (l.value_chars - w) * f.adv) : l.value_x;
        cells[i].init(s, f, x, static_cast<int16_t>(kv_row_y(l, i) + row_text_y(l.pitch, f.height)), w, l.align, kText, kBg);
    }
}

void kv_ground_row(const Surface &s, const KvLayout &l, const char *label, int i, const uint8_t *chars, uint32_t marks) {
    const Font &kf = detail::font_or_small(l.label_font), &vf = detail::font_or_small(l.value_font);
    const int16_t y = kv_row_y(l, i);
    const uint8_t w = chars && chars[i] < l.value_chars ? chars[i] : l.value_chars;
    const int16_t vx = l.align == Align::Right ? static_cast<int16_t>(l.value_x + (l.value_chars - w) * vf.adv) : l.value_x;
    Box holes[3];
    int h = 0;
    if (marks >> i & 1u)
        holes[h++] = {kMarkX, static_cast<int16_t>(y + 1 + (l.pitch - 1 - kMarkSize) / 2), kMarkSize, kMarkSize};
    holes[h++] = {l.label_x, static_cast<int16_t>(y + row_text_y(l.pitch, kf.height)), static_cast<int16_t>(text_width(kf, label)), kf.height};
    holes[h++] = {vx, static_cast<int16_t>(y + row_text_y(l.pitch, vf.height)), static_cast<int16_t>(w * vf.adv), vf.height};
    fill_except(s, {0, static_cast<int16_t>(y + 1), s.w, static_cast<int16_t>(l.pitch - 1)}, holes, h, kBg);
}

void kv_row(const Surface &s, const KvLayout &l, int16_t y, std::string_view key, std::string_view value, uint16_t value_color,
            bool ours K2_TRUNC_DEF) {
    const Font &kf = detail::font_or_small(l.label_font), &vf = detail::font_or_small(l.value_font);
    char buf[kFitBuf];
    gfx_fill(s, 0, y, s.w, l.clear ? l.pitch : 1, kBg);
    gfx_text(s, kf, l.label_x, static_cast<int16_t>(y + row_text_y(l.pitch, kf.height)), key, kInk2, kBg);
    const int box = l.value_chars * vf.adv;
    gfx_text(s, vf, l.value_x, static_cast<int16_t>(y + row_text_y(l.pitch, vf.height)),
             ours ? fit_text(vf, value, box, buf K2_TRUNC_ARG) : fit_data(vf, value, box, buf K2_TRUNC_ARG), value_color, kBg);
}

void kv_row_units(const Surface &s, const KvLayout &l, int16_t y, std::string_view key, std::string_view value, uint16_t ink) {
    kv_row(s, l, y, key, {}, ink, true);   // the ground and the key
    draw_units_text(s, kSmall, l.value_x, static_cast<int16_t>(y + row_text_y(l.pitch, kSmall.height)), value, ink, kBg);
}

void kv_static(const Surface &s, const KvLayout &l, const char *const *labels, int n) {
    for (int i = 0; i < n; i++) kv_static_row(s, l, labels[i], i, i + 1 == n);
}

[[gnu::noinline]] void kv_draw_text(const Surface &s, const KvLayout &l, int row, std::string_view text,
                                    uint16_t fg, uint16_t bg) {
    gfx_text(s, kSmall, l.value_x, static_cast<int16_t>(kv_row_y(l, row) + row_text_y(l.pitch, kSmall.height)),
             text, fg, bg);
}

[[gnu::noinline]] void draw_big_unit(const Surface &s, int16_t x, int16_t y, uint8_t num_chars,
                                     std::string_view unit, uint16_t col) {
    gfx_text(s, kMid, static_cast<int16_t>(x + num_chars * kBig.adv + 2),
             static_cast<int16_t>(y + kBig.ascent - kMid.ascent), unit, col, kBg);
}

// Native dots at their mapped origins: a stretched 2 px fill came out 3 px wide every few dots in landscape.
void draw_leader(const Surface &s, int16_t x0, int16_t x1, int16_t y) {
    for (int x = (x0 + kLeaderPitch - 1) / kLeaderPitch * kLeaderPitch; x + kLeaderDot <= x1; x += kLeaderPitch)
        gfx_fill_panel(gfx_native_rect(s, static_cast<int16_t>(x), y, kLeaderDot, kLeaderDot), kInk3);
}

int draw_chip(const Surface &s, int16_t x, int16_t y, std::string_view text, uint16_t fill, uint16_t ink, int16_t min_w,
              uint16_t ground) {
    const int16_t w = std::max<int16_t>(static_cast<int16_t>(badge_text_bounds(kLabelFont, text).w + 8), min_w);
    draw_pill_box(s, x, y, w, kChipH, text, ink, fill, fill, ground);
    return w;
}

void erase_chips(const Surface &s, int16_t x, int16_t y, int16_t w, uint16_t ground) {
    gfx_fill(s, x, y, w, kChipH, ground);
    if (!ContentViewport::scaled() || w <= 0) return;
    const Rect m = ContentViewport::mapped_rect({static_cast<int16_t>(s.x + x), static_cast<int16_t>(s.y + y), w, kChipH});
    if (m.h < kChipH) gfx_fill_panel({m.x, static_cast<int16_t>(m.y + m.h), m.w, static_cast<int16_t>(kChipH - m.h)}, ground);
}

int draw_chip_frame(const Surface &s, int16_t x, int16_t y, std::string_view text, uint16_t frame, uint16_t ink, uint16_t bg) {
    const int16_t w = static_cast<int16_t>(badge_text_bounds(kLabelFont, text).w + 8);
    draw_pill_box(s, x, y, w, kChipH, text, ink, bg, frame, bg);
    return w;
}

static_assert(8 + 32 * 6 <= 208 - 4, "the identity line's 32 cells of font 12 fit beside the lane");

namespace {
// The end of the quantity starting at `i` (its unit letter included), or 0 when none starts there. A quantity starts a word or
// follows another one ("12V3A") and ends a word or runs into the next quantity.
std::size_t quantity_end(std::string_view s, std::size_t i, bool after_unit) {
    const auto num = [](char c) { return (c >= '0' && c <= '9') || c == '.' || c == '-'; };
    if (i >= s.size() || s[i] < '0' || s[i] > '9' || (i > 0 && s[i - 1] != ' ' && !after_unit)) return 0;
    std::size_t j = i;
    while (j < s.size() && num(s[j])) j++;
    if (j >= s.size() || (s[j] != 'V' && s[j] != 'A' && s[j] != 'W')) return 0;
    if (j + 1 < s.size() && s[j + 1] != ' ' && (s[j + 1] < '0' || s[j + 1] > '9')) return 0;
    return j + 1;
}
}  // namespace

std::size_t unit_run(std::string_view s, std::size_t at, char &unit) {
    const bool after = at > 0 && (s[at - 1] == 'V' || s[at - 1] == 'A' || s[at - 1] == 'W');
    if (const std::size_t e = quantity_end(s, at, after)) {
        unit = s[e - 1];
        return e;
    }
    unit = 0;
    std::size_t j = at + 1;
    while (j < s.size() && !quantity_end(s, j, false)) j++;
    return j;
}

bool id_line_put(StrBufBase &line, std::string_view seg) {
    if (seg.empty()) return true;
    if (text_width(kLabelFont, line.view()) + text_width(kLabelFont, seg) > static_cast<int>(kIdLineCells) * 6) return false;
    line.put(seg);
    return true;
}

namespace {
// One identity chip by its kind: a fill and ink, Outline a frame, Plain dim text on the ground (no pill).
void draw_ident_chip(const Surface &c, int16_t x, int16_t y, const Ident::Chip &ch, uint16_t ground, bool inv, bool dim) {
    if (ch.k == Ident::Offer) {   // the kind badge's colours in the chip's box; grey on a stale block
        draw_chip(c, x, y, ch.t.view(), dim ? kInk2 : kKindFill[static_cast<unsigned>(kind_of_word(ch.t.view()))], kOnChip, 0, ground);
        return;
    }
    static constexpr struct { uint16_t fill, ink; } kChipCols[8] = {
        {kChip, kOnChip}, {kInk2, kInk}, {kPassFill, kOnPass}, {kSpotVolt, kSpotInk}, {kStale, kBg},
        {kCautionT, kCaution}, {kBg2, kInk}, {kBg, kInk2},
    };
    const auto &cc = kChipCols[ch.k];
    if (ch.k == Ident::Plain) draw_chip(c, x, y, ch.t.view(), ground, inv ? kOnFocusDim : cc.ink, 0, ground);
    else if (ch.k == Ident::Outline) draw_chip_frame(c, x, y, ch.t.view(), cc.fill, cc.ink, ground);
    else draw_chip(c, x, y, ch.t.view(), cc.fill, cc.ink, 0, ground);
}
int16_t chip_w(const Ident::Chip &ch) { return static_cast<int16_t>(badge_text_bounds(kLabelFont, ch.t.view()).w + 8); }
}  // namespace

bool paint_identity(const Surface &c, const Ident &id, bool full, uint32_t &sig, PaintBudget *bg, const IdentLayout &l) {
    uint32_t h = mix_u32(uint32_t(id.dim) | uint32_t(id.n) << 1 | uint32_t(id.focused) << 3 | uint32_t(id.warn) << 4 |
                         uint32_t(id.line2_warn) << 5 | uint32_t(l.y) << 8);
    h = mix(h, id.tag);
    h = mix(h, id.head.view());
    for (int i = 0; i < id.n; i++) {
        h = mix_u32(h, 0x100u | id.chip[i].k);
        h = mix(h, id.chip[i].t.view());
    }
    h = mix(mix_u32(h, 0x200u), id.line.view());
    h = mix(mix_u32(h, 0x300u), id.line2.view()) | 1u;
    if (!full && h == sig) return true;
    if (bg && !bg->admit(static_cast<int>(c.w) * (l.h + l.lead), true)) return false;
    sig = h;

    const bool focus_bar = id.focused && kFocusBar != 0;
    const bool has_bar = focus_bar || (!id.focused && id.warn);
    const bool inv = id.focused && !focus_bar;   // a theme without a focus bar inverts the focused block
    const uint16_t ground = id.focused ? kFocusFill : (id.warn ? kCautionT : kBg);
    const uint16_t head_col = inv ? kOnFocus : (id.dim ? kInk2 : kInk);
    const uint16_t line_col = inv ? kOnFocus : kInk2;
    const uint16_t line2_col = inv ? kOnFocusDim : (id.line2_warn ? kCaution : kInk2);
    const uint16_t tag_col = inv ? kOnFocusDim : (id.warn ? kCaution : kInk2);

    const bool tagged = id.tag[0] != '\0';
    const int16_t body_y = static_cast<int16_t>(l.y + (l.top != IdentLayout::NoTop ? 1 : 0));
    const int16_t body_end = static_cast<int16_t>(l.y + l.h - (l.dash ? 2 : 0));
    const int16_t tag_y = static_cast<int16_t>(l.y + 5);
    const int16_t head_y = static_cast<int16_t>(l.y + (tagged ? 19 : 2));
    const int16_t chip_y = static_cast<int16_t>(head_y + (kMid.height - kChipH) / 2);
    const int16_t line_y = static_cast<int16_t>(head_y + 28), line2_y = static_cast<int16_t>(head_y + 42);

    char lbuf[kFitBuf], lbuf2[kFitBuf];
    const std::string_view line_v = id.line.view().empty() ? std::string_view{} : fit_data(kLabelFont, id.line.view(), c.w - 12, lbuf);
    const std::string_view line2_v = id.line2.view().empty() ? std::string_view{} : fit_data(kLabelFont, id.line2.view(), c.w - 12, lbuf2);
    const int16_t tw = tagged ? static_cast<int16_t>(text_width(kLabelFont, id.tag)) : int16_t(0);
    const int16_t hw = static_cast<int16_t>(text_width(kMid, id.head.view()));
    const int16_t lw = static_cast<int16_t>(text_width(kLabelFont, line_v));
    const int16_t lw2 = static_cast<int16_t>(text_width(kLabelFont, line2_v));
    Box holes[8];
    int nh = 0;
    if (tw > 0) holes[nh++] = {8, tag_y, tw, static_cast<int16_t>(kLabelFont.height)};
    if (hw > 0) holes[nh++] = {8, head_y, hw, static_cast<int16_t>(kMid.height)};
    int16_t cx[3] = {};
    int shown = 0;
    for (int16_t x = static_cast<int16_t>(8 + hw + 8); shown < id.n; shown++) {   // a chip that does not fit is left out whole
        const int16_t cw = chip_w(id.chip[shown]);
        if (x + cw > c.w - 8) break;
        cx[shown] = x;
        holes[nh++] = {x, chip_y, cw, kChipH};
        x = static_cast<int16_t>(x + cw + 4);
    }
    if (lw > 0) holes[nh++] = {8, line_y, lw, static_cast<int16_t>(kLabelFont.height)};
    if (lw2 > 0) holes[nh++] = {8, line2_y, lw2, static_cast<int16_t>(kLabelFont.height)};

    if (l.lead > 0) gfx_fill(c, 0, static_cast<int16_t>(l.y - l.lead), c.w, l.lead, kBg);
    if (l.top != IdentLayout::NoTop) {
        const uint16_t top = id.focused ? (kFocusBar ? kFocusBar : kFocusFill) : (l.top == IdentLayout::RuleTop ? kRule : kBg);
        gfx_fill(c, 0, l.y, c.w, 1, top);
    }
    const int16_t gx = has_bar ? 3 : 0;
    if (has_bar) gfx_fill(c, 0, body_y, 3, static_cast<int16_t>(body_end - body_y), focus_bar ? kFocusBar : kCaution);
    fill_except(c, {gx, body_y, static_cast<int16_t>(c.w - gx), static_cast<int16_t>(body_end - body_y)}, holes, nh, ground);
    if (tw > 0) gfx_text(c, kLabelFont, 8, tag_y, id.tag, tag_col, ground);
    if (id.focused) draw_drill(c, kTailX, static_cast<int16_t>(l.y + 11), inv ? kOnFocus : kFocusBar);
    if (hw > 0) gfx_text(c, kMid, 8, head_y, id.head.view(), head_col, ground);
    for (int i = 0; i < shown; i++) draw_ident_chip(c, cx[i], chip_y, id.chip[i], ground, inv, id.dim);
    if (lw > 0) gfx_text(c, kLabelFont, 8, line_y, line_v, line_col, ground);
    if (lw2 > 0) gfx_text(c, kLabelFont, 8, line2_y, line2_v, line2_col, ground);
    if (l.dash) ident_dash(c, static_cast<int16_t>(l.y + l.h - 2));
    return true;
}

void ident_dash(const Surface &c, int16_t dy) {
    gfx_fill(c, 0, dy, 8, 1, kBg);
    draw_dashed(c, 8, static_cast<int16_t>(c.w - 8), dy, kInk3, kBg);
    gfx_fill(c, static_cast<int16_t>(c.w - 8), dy, 8, 1, kBg);
    gfx_fill(c, 0, static_cast<int16_t>(dy + 1), c.w, 1, kBg);
}

// ---- Stack slice ---------------------------------------------------------------------------------------------------------
namespace {
// Offer-kind badges (user 2026-12-01, an accepted deviation from exception-only colour): PD, PPS, AVS, EPR; the cable's
// 5 A amber, 3 A / USB / PAS / R grey, an active cable violet.
constexpr uint16_t kBadgeFill[8] = {0, kKindFill[1], kKindFill[2], kKindFill[3], kKindFill[4], kCaution, kInk2, kKindFill[3]};

void pill(const Surface &c, int16_t x, int16_t y, int16_t w, uint16_t fill, std::string_view word, bool dim, uint16_t ground) {
    const uint16_t f = dim ? kInk2 : fill;
    draw_pill_box(c, x, y, w, kBadgeH, word, kOnChip, f, f, ground);
}
void badge_box(const Surface &c, int16_t x, int16_t y, unsigned fill, std::string_view word, bool dim, uint16_t ground) {
    pill(c, x, y, kBadgeW, kBadgeFill[fill & 7], word, dim, ground);
}
}  // namespace

static_assert(int(StackRow::Epr) == int(OfferKind::Epr) && int(StackRow::Pd) == int(OfferKind::Pd), "the Stack's offer badges are OfferKind");

namespace {
constexpr const char *kKindWord[5] = {"", "PD", "PPS", "AVS", "EPR"};
// The non-PD fast-charge words the Home row (home_model format_proto) and the charger test (step_label::protocol, result_layout)
// produce; "Mi" / "Xiaomi" read MI.
constexpr const char *kFcWord[] = {"QC2", "QC3", "QC3+", "QC2B", "QC3B", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO"};   // k2-plain: compared to the unpacked word
}
[[gnu::noinline]] void draw_kind_badge(const Surface &s, int16_t x, int16_t y, OfferKind k, bool dim, uint16_t ground, std::string_view word) {
    const unsigned i = unsigned(k) < 6 ? unsigned(k) : 0;
    if (i < 5) word = kKindWord[i];
    pill(s, x, y, kind_badge_w(word.size()), kKindFill[i], word, dim, ground);
}
std::string_view fc_badge_word(std::string_view word) {
    char dec[8];   // a K2_P word arrives packed; a longer word clips and matches nothing
    word = strpack::unpack(word, dec);
    if (word == "Mi" || word == "Xiaomi") return "MI";
    for (const char *w : kFcWord)
        if (word == w) return w;
    return {};
}
void draw_kind_at(const Surface &s, const Font &f, int16_t x, int16_t y, int16_t dx, OfferKind k, bool dim, uint16_t ground,
                  std::string_view word) {
    const Rect n = gfx_native_rect(s, x, y, 1, 1);
    ContentViewport::Pause unscaled;
    draw_kind_badge(Surface{0, 0, kScreenW, kScreenH}, static_cast<int16_t>(n.x + dx), static_cast<int16_t>(n.y + (f.height - kBadgeH) / 2), k, dim,
                    ground, word);
}
std::string_view kind_word(OfferKind k) { return kKindWord[unsigned(k) < 5 ? unsigned(k) : 0]; }
OfferKind kind_of_word(std::string_view word) {
    char dec[8];   // a K2_P label arrives packed; a longer word clips and matches nothing
    word = strpack::unpack(word, dec);
    for (unsigned k = 1; k < 5; k++)
        if (word == kKindWord[k]) return OfferKind(k);
    return OfferKind::None;
}
OfferKind split_kind(std::string_view &text) {
    const std::size_t sp = text.find(' ');
    if (sp == std::string_view::npos || sp > 3) return OfferKind::None;
    const OfferKind k = kind_of_word(text.substr(0, sp));
    if (k != OfferKind::None) text.remove_prefix(sp + 1);
    return k;
}

int draw_units_text(const Surface &s, const Font &f, int16_t x, int16_t y, std::string_view text, uint16_t ink, uint16_t bg) {
    for (std::size_t at = 0; at < text.size();) {
        char u = 0;
        const std::size_t end = unit_run(text, at, u);
        // dx, not a moved origin: the landscape map stretches origins, a continued run must not move
        gfx_text(s, f, x, y, text.substr(at, end - at), u == 'V' ? kVolt : u == 'A' ? kAmp : u == 'W' ? kWatt : ink, bg,
                 static_cast<int16_t>(text_width(f, text.substr(0, at))));
        at = end;
    }
    return text_width(f, text);
}

namespace {
uint32_t stack_hash(const Stack &s, const IdentLayout &l) {
    uint32_t h = mix_u32(uint32_t(s.dim) | uint32_t(s.focused) << 1 | uint32_t(s.warn) << 2 | uint32_t(s.hero_faint) << 3 |
                         uint32_t(s.rows) << 4 | uint32_t(s.n) << 8 | uint32_t(l.y) << 12 |
                         (uint32_t(uint8_t(s.now_row)) << 20) | (uint32_t(s.mark) << 28));
    h = mix(mix(mix(mix(h, s.tag), s.hero.view()), s.neg.view()), s.foot.view());
    for (int i = 0; i < s.n; i++) h = mix(mix_u32(h, 0x100u | s.chip[i].k), s.chip[i].t.view());
    for (int i = 0; i < s.rows; i++) {
        const StackRow &r = s.row[i];
        h = mix_u32(h, 0x200u | r.badge | uint32_t(r.tail) << 4 | uint32_t(r.cut) << 8 | uint32_t(r.live) << 16);
        h = mix(mix(mix(h, r.key), r.v.view()), r.w.view());
    }
    return h | 1u;
}

// The Sink power row ("Neg: XW, Act: YW"): its own box, so a reading tick repaints only that row, not the slice.
// When `linked_above` is true, it sits directly below the active protocol row and continues its 3 px bar + tint.
void paint_stack_power_row(const Surface &c, const Stack &s, int16_t y, uint16_t ground, bool linked_above) {
    static constexpr uint16_t kMarkBar[4] = {kInk2, kOk, kCaution, kError};
    static constexpr uint16_t kMarkFill[4] = {0, kOkT, kCautionT, kErrorT};
    const int mark = s.dim ? 0 : int(s.mark);
    const bool tint = linked_above && mark && !s.focused;
    const uint16_t fill = tint ? kMarkFill[mark] : ground;
    const char *kNeg = K2_P("Neg: "), *kAct = K2_P(", Act: ");
    const std::string_view neg = s.neg.view(), act = s.now.view();
    const int16_t w0 = static_cast<int16_t>(text_width(kLabelFont, kNeg));
    const int16_t w1 = static_cast<int16_t>(text_width(kLabelFont, neg));
    const int16_t w2 = static_cast<int16_t>(text_width(kLabelFont, kAct));
    const int16_t w3 = static_cast<int16_t>(text_width(kLabelFont, act));
    const int16_t ty = static_cast<int16_t>(y + 1);
    const Box hole{kStackBadgeX, ty, static_cast<int16_t>(w0 + w1 + w2 + w3), static_cast<int16_t>(kLabelFont.height)};
    if (!linked_above) {
        fill_except(c, {kStackRowX, y, static_cast<int16_t>(c.w - kStackRowX), kStackRowH}, &hole, 1, ground);
    } else {
        const int16_t bar_h = static_cast<int16_t>(kStackRowH - 1);   // y .. y + 12, leaving bottom 1 px in ground
        const int16_t bar_end = static_cast<int16_t>(kStackBarX + kStackBarW);
        const int16_t fill_end = tint ? kStackFillEnd : static_cast<int16_t>(c.w);
        gfx_fill(c, kStackRowX, y, static_cast<int16_t>(kStackBarX - kStackRowX), bar_h, ground);
        gfx_fill(c, kStackBarX, y, kStackBarW, bar_h, kMarkBar[mark]);
        gfx_fill(c, kStackRowX, static_cast<int16_t>(y + bar_h), static_cast<int16_t>(c.w - kStackRowX), 1, ground);
        if (tint) gfx_fill(c, kStackFillEnd, y, static_cast<int16_t>(c.w - kStackFillEnd), bar_h, ground);
        fill_except(c, {bar_end, y, static_cast<int16_t>(fill_end - bar_end), bar_h}, &hole, 1, fill);
    }
    const uint16_t neg_ink = (s.dim || neg == "n/a") ? kInk2 : kWatt;
    const uint16_t act_ink = s.dim ? kInk2 : kWatt;
    gfx_text(c, kLabelFont, kStackBadgeX, ty, kNeg, kInk2, fill);
    gfx_text(c, kLabelFont, kStackBadgeX, ty, neg, neg_ink, fill, w0);
    gfx_text(c, kLabelFont, kStackBadgeX, ty, kAct, kInk2, fill, static_cast<int16_t>(w0 + w1));
    gfx_text(c, kLabelFont, kStackBadgeX, ty, act, act_ink, fill, static_cast<int16_t>(w0 + w1 + w2));
}

void paint_stack_row(const Surface &c, const Stack &s, const StackRow &r, int16_t y, uint16_t ground, bool has_now_below) {
    static constexpr uint16_t kMarkBar[4] = {kInk2, kOk, kCaution, kError};
    static constexpr uint16_t kMarkFill[4] = {0, kOkT, kCautionT, kErrorT};
    const bool live = r.live;
    const int mark = s.dim ? 0 : int(s.mark);
    const bool tint = live && mark && !s.focused;
    const uint16_t fill = tint ? kMarkFill[mark] : ground;
    const std::string_view v = r.v.view();
    const std::string_view v1 = v.substr(0, r.cut), v2 = v.substr(r.cut);
    const int16_t tx = r.badge == StackRow::None ? kStackBadgeX : kStackValX;
    const int16_t w1 = static_cast<int16_t>(text_width(kLabelFont, v1)), w2 = static_cast<int16_t>(text_width(kLabelFont, v2));
    const int16_t ww = static_cast<int16_t>(text_width(kLabelFont, r.w.view()));
    const int16_t ty = static_cast<int16_t>(y + 1);
    Box holes[3];
    int nh = 0;
    if (r.badge != StackRow::None) holes[nh++] = {kStackBadgeX, ty, kStackBadgeW, kStackBadgeH};
    if (w1 + w2) holes[nh++] = {tx, ty, static_cast<int16_t>(w1 + w2), static_cast<int16_t>(kLabelFont.height)};   // one run
    if (ww) holes[nh++] = {static_cast<int16_t>(kStackRight - ww), ty, ww, static_cast<int16_t>(kLabelFont.height)};
    if (!live) {
        fill_except(c, {kStackRowX, y, static_cast<int16_t>(c.w - kStackRowX), kStackRowH}, holes, nh, ground);
    } else {
        const int16_t top = static_cast<int16_t>(y + 1);
        const int16_t bot = static_cast<int16_t>(y + kStackRowH - (has_now_below ? 0 : 1));
        const int16_t bar_h = static_cast<int16_t>(bot - top);
        const int16_t bar_end = static_cast<int16_t>(kStackBarX + kStackBarW);
        const int16_t fill_end = tint ? kStackFillEnd : static_cast<int16_t>(c.w);
        const int16_t edge_w = tint ? static_cast<int16_t>(c.w - kStackRowX) : static_cast<int16_t>(bar_end - kStackRowX);
        gfx_fill(c, kStackRowX, y, edge_w, 1, ground);
        gfx_fill(c, kStackRowX, top, static_cast<int16_t>(kStackBarX - kStackRowX), bar_h, ground);
        gfx_fill(c, kStackBarX, top, kStackBarW, bar_h, kMarkBar[mark]);
        if (!has_now_below) gfx_fill(c, kStackRowX, bot, edge_w, 1, ground);
        if (tint) gfx_fill(c, kStackFillEnd, top, static_cast<int16_t>(c.w - kStackFillEnd), bar_h, ground);
        const int16_t body_top = tint ? top : y;
        const int16_t body_h = tint ? bar_h : kStackRowH;
        fill_except(c, {bar_end, body_top, static_cast<int16_t>(fill_end - bar_end), body_h}, holes, nh, fill);
    }
    if (r.badge != StackRow::None)
        badge_box(c, kStackBadgeX, ty, r.badge, r.key, s.dim, fill);
    static constexpr uint16_t kTailInk[5] = {kAmp, kWatt, kInk, kInk2, kCaution};
    if (w1) gfx_text(c, kLabelFont, tx, ty, v1, s.dim ? kInk2 : kVolt, fill);
    if (w2) gfx_text(c, kLabelFont, tx, ty, v2, s.dim ? kInk2 : kTailInk[r.tail], fill, w1);
    if (ww) gfx_text(c, kLabelFont, static_cast<int16_t>(kStackRight - ww), ty, r.w.view(), kInk2, fill);
}
}  // namespace

bool paint_stack(const Surface &c, const Stack &s, bool full, uint32_t &sig, uint32_t &now_sig, PaintBudget *bg,
                 const IdentLayout &l) {
    const uint32_t h = stack_hash(s, l);
    const bool now_linked = s.now_row > 0 && s.now_row <= s.rows && s.row[s.now_row - 1].live;
    const uint32_t hn = mix(mix(mix_u32(uint32_t(s.dim) | (uint32_t(s.focused) << 1) | (uint32_t(s.warn) << 2) |
                                         (uint32_t(now_linked) << 3) | (uint32_t(uint8_t(s.now_row)) << 4) |
                                         (uint32_t(s.mark) << 12) | 0x400u),
                                s.neg.view()),
                            s.now.view()) | 1u;
    const bool body = full || h != sig;
    if (!body && hn == now_sig) return true;
    const bool focus_bar = s.focused && kFocusBar != 0;
    const bool has_bar = focus_bar || (!s.focused && s.warn);
    const uint16_t ground = s.focused ? kFocusFill : (s.warn ? kCautionT : kBg);
    const int16_t gx = has_bar ? 3 : 0;
    if (!body) {
        if (s.now_row >= 0 && s.now_row < kStackRows) {
            if (bg && !bg->admit(static_cast<int>(c.w - kStackRowX) * kStackRowH, true)) return false;
            now_sig = hn;
            paint_stack_power_row(c, s, static_cast<int16_t>(l.y + kStackRowDy + s.now_row * kStackRowH), ground, now_linked);
            return true;
        }
        now_sig = hn;
        return true;
    }
    if (bg && !bg->admit(static_cast<int>(c.w) * (l.h + l.lead), true)) return false;
    sig = h;
    now_sig = hn;

    const int16_t body_y = static_cast<int16_t>(l.y + (l.top != IdentLayout::NoTop ? 1 : 0));
    const int16_t body_end = static_cast<int16_t>(l.y + l.h);
    const int16_t top_y = static_cast<int16_t>(l.y + kStackRowDy);
    if (l.lead > 0) gfx_fill(c, 0, static_cast<int16_t>(l.y - l.lead), c.w, l.lead, kBg);
    if (l.top != IdentLayout::NoTop)
        gfx_fill(c, 0, l.y, c.w, 1, s.focused ? (kFocusBar ? kFocusBar : kFocusFill) : (l.top == IdentLayout::RuleTop ? kRule : kBg));
    if (has_bar) gfx_fill(c, 0, body_y, 3, static_cast<int16_t>(body_end - body_y), focus_bar ? kFocusBar : kCaution);

    // the tag line: the overline, then the chips that fit, right-aligned before the drill lane
    const int16_t tag_y = static_cast<int16_t>(l.y + 5), chip_y = static_cast<int16_t>(l.y + 4);
    const int16_t tw = static_cast<int16_t>(text_width(kLabelFont, s.tag));
    int shown = 0;
    int16_t used = 0;
    for (; shown < s.n; shown++) {
        const int16_t cw = static_cast<int16_t>(chip_w(s.chip[shown]) + (shown ? 4 : 0));
        if (kStackChipEnd - used - cw < 8 + tw + 6) break;
        used = static_cast<int16_t>(used + cw);
    }
    Box holes[4];
    int nh = 0;
    if (tw) holes[nh++] = {8, tag_y, tw, static_cast<int16_t>(kLabelFont.height)};
    int16_t cx[3] = {};
    for (int i = 0, x = kStackChipEnd - used; i < shown; i++) {
        cx[i] = static_cast<int16_t>(x);
        holes[nh++] = {cx[i], chip_y, chip_w(s.chip[i]), kChipH};
        x += chip_w(s.chip[i]) + 4;
    }
    fill_except(c, {gx, body_y, static_cast<int16_t>(c.w - gx), static_cast<int16_t>(top_y - body_y)}, holes, nh, ground);
    if (tw) gfx_text(c, kLabelFont, 8, tag_y, s.tag, s.warn ? kCaution : kInk2, ground);
    for (int i = 0; i < shown; i++) draw_ident_chip(c, cx[i], chip_y, s.chip[i], ground, false, s.dim);
    if (s.focused) draw_drill(c, kTailX, static_cast<int16_t>(l.y + 11), kFocusBar ? kFocusBar : kOnFocus);

    // the hero column
    char fb[kFitBuf];
    const std::string_view foot = s.foot.view().empty() ? std::string_view{} : fit_data(kLabelFont, s.foot.view(), kStackColW, fb);
    const int16_t hw = static_cast<int16_t>(text_width(kMid, s.hero.view()));
    const int16_t fw = static_cast<int16_t>(text_width(kLabelFont, foot));
    const int16_t foot_y = static_cast<int16_t>(l.y + kStackFootDy);
    nh = 0;
    if (hw) holes[nh++] = {8, top_y, hw, static_cast<int16_t>(kMid.height)};
    if (fw) holes[nh++] = {8, foot_y, fw, static_cast<int16_t>(kLabelFont.height)};
    fill_except(c, {gx, top_y, static_cast<int16_t>(kStackRuleX - gx), static_cast<int16_t>(body_end - top_y)}, holes, nh, ground);
    if (hw) gfx_text(c, kMid, 8, top_y, s.hero.view(), s.hero_faint ? kInk3 : (s.dim ? kInk2 : kInk), ground);
    if (fw) gfx_text(c, kLabelFont, 8, foot_y, foot, kInk2, ground);
    gfx_fill(c, kStackRuleX, top_y, 1, static_cast<int16_t>(kStackRows * kStackRowH), kRule);

    // the rows, then the ground under them
    for (int i = 0; i < kStackRows; i++) {
        const int16_t y = static_cast<int16_t>(top_y + i * kStackRowH);
        if (i == s.now_row) paint_stack_power_row(c, s, y, ground, now_linked);
        else if (i < s.rows) paint_stack_row(c, s, s.row[i], y, ground, now_linked && i + 1 == s.now_row);
        else gfx_fill(c, kStackRowX, y, static_cast<int16_t>(c.w - kStackRowX), kStackRowH, ground);
    }
    const int16_t rows_end = static_cast<int16_t>(top_y + kStackRows * kStackRowH);
    if (rows_end < body_end) gfx_fill(c, kStackRuleX, rows_end, static_cast<int16_t>(c.w - kStackRuleX), static_cast<int16_t>(body_end - rows_end), ground);
    return true;
}

void fill_list_gap(const Surface &s, int16_t y) {
    const int16_t end = list_end(y);
    if (end < kListBottom) gfx_fill(s, 0, end, s.w, static_cast<int16_t>(kListBottom - end), kBg);
}

void kv_ground(const Surface &s, const KvLayout &l, const char *const *labels, int n, const uint8_t *chars, uint32_t marks) {
    for (int i = 0; i < n; i++) kv_ground_row(s, l, labels[i], i, chars, marks);
}

// ---- AlertBand -----------------------------------------------------------------------------------------------------------
void draw_warn_triangle(const Surface &s, int16_t x, int16_t y, int16_t sz, uint16_t color, uint16_t ink) {
    for (int r = 0; r < sz; r++) {
        const int w = 2 + r * (sz - 2) / (sz - 1);
        gfx_fill(s, static_cast<int16_t>(x + (sz - w) / 2), static_cast<int16_t>(y + r), static_cast<int16_t>(w), 1, color);
    }
    const int16_t cx = static_cast<int16_t>(x + sz / 2 - 1);
    gfx_fill(s, cx, static_cast<int16_t>(y + sz * 7 / 20), 2, static_cast<int16_t>(sz * 7 / 20), ink);
    gfx_fill(s, cx, static_cast<int16_t>(y + sz * 15 / 20), 2, 2, ink);
}

void draw_alert_band(const Surface &s, int16_t y, bool error, std::string_view word) {
    const uint16_t fill = error ? kError : kCaution, ink = error ? kErrInk : kSpotInk;
    gfx_fill(s, 0, y, s.w, kAlertH, fill);
    draw_warn_triangle(s, 4, static_cast<int16_t>(y + 8), 20, ink, fill);
    char buf[kFitBuf];
    gfx_text(s, kMid, 26, static_cast<int16_t>(y + (kAlertH - kMid.height) / 2), fit_text(kMid, word, s.w - 26 - 2, buf), ink, fill);
    gfx_fill(s, 0, static_cast<int16_t>(y + kAlertH), s.w, 2, ink);
    gfx_fill(s, 0, static_cast<int16_t>(y + kAlertH + 2), s.w, static_cast<int16_t>(kAlertStripeH - 2), kBg);
}

namespace {
void ticket_ground(const Surface &s, int16_t y, int16_t h, int16_t w, uint16_t fill) {
    gfx_fill(s, 0, y, kTicketInset, h, kBg);
    gfx_fill(s, static_cast<int16_t>(kTicketInset + w), y, kTicketInset, h, kBg);
    gfx_fill(s, kTicketInset, y, w, h, fill);
}
}  // namespace

// ---- ActionCell ----------------------------------------------------------------------------------------------------------
bool ActionCell::draw_ticket(uint32_t tag, std::string_view head, std::string_view sub,
                             uint16_t fill, uint16_t ink, uint16_t frame, bool armed, PaintBudget *bg) {
    uint32_t sig = mix_u32(tag);
    sig = mix(mix(sig, head), sub);
    const int16_t w = static_cast<int16_t>(surf_.w - 2 * kTicketInset);
    return e_.paint_budgeted(sig, bg, static_cast<int>(surf_.w) * h_, [&] {
        bar_px_ = -1;
        ticket_ground(surf_, y_, h_, w, fill);
        if (frame) draw_frame(surf_, kTicketInset, y_, w, h_, 2, frame);
        const int gap = armed ? 4 : 6;
        const int content = kMid.height + (armed || !sub.empty() ? gap + kLabelFont.height : 0);
        const int16_t top = static_cast<int16_t>(y_ + (h_ - (armed ? kBarH : 0) - content) / 2);
        centred_text(surf_, kMid, 4, static_cast<int16_t>(surf_.w - 8), top, head, ink, fill);
        if (sub.empty()) return;
        const int16_t ly = static_cast<int16_t>(top + kMid.height + gap);
        if (armed) {
            centred_text(surf_, kLabelFont, 4, static_cast<int16_t>(surf_.w - 8), ly, sub, ink, fill);
        } else {
            char buf[kFitBuf];
            constexpr int16_t kTri = 11;
            const std::string_view t = fit_text(kLabelFont, sub, surf_.w - 40, buf);
            const int tw = kTri + 4 + text_width(kLabelFont, t);
            const int16_t x0 = static_cast<int16_t>((surf_.w - tw) / 2);
            draw_warn_triangle(surf_, x0, static_cast<int16_t>(ly + (kLabelFont.height - kTri) / 2), kTri, kCaution, fill);
            gfx_text(surf_, kLabelFont, static_cast<int16_t>(x0 + kTri + 4), ly, t, ink, fill);
        }
    });
}

[[gnu::noinline]] bool ActionCell::draw_idle(std::string_view verb, std::string_view hint, PaintBudget *bg, bool focused) {
    focused = focused && !g_browse;
    return draw_ticket(focused ? 0 : 2, verb, hint,
                       focused ? kTicket : kBg, focused ? kOnTicket : kInk2, focused ? kTicketFrame : kRule, false, bg);
}

bool ActionCell::draw_armed(std::string_view word, std::string_view sub, int left_permille, PaintBudget *bg) {
    if (!draw_ticket(1, word, sub, kCaution, kSpotInk, 0, true, bg)) return false;
    const int16_t w = static_cast<int16_t>(surf_.w - 2 * kTicketInset);
    if (left_permille < 0) left_permille = 0;
    if (left_permille > 1000) left_permille = 1000;
    const int16_t span = static_cast<int16_t>(w - 1);
    const int16_t px = static_cast<int16_t>((span * left_permille + 500) / 1000);
    if (px == bar_px_) return true;
    const int16_t by = static_cast<int16_t>(y_ + h_ - kBarH);
    const int16_t x0 = kTicketInset;
    if (bar_px_ < 0) gfx_fill(surf_, x0, by, px, kBarH, kSpotInk);
    else if (px < bar_px_) gfx_fill(surf_, static_cast<int16_t>(x0 + px), by, static_cast<int16_t>(bar_px_ - px), kBarH, kCaution);
    else gfx_fill(surf_, static_cast<int16_t>(x0 + bar_px_), by, static_cast<int16_t>(px - bar_px_), kBarH, kSpotInk);
    bar_px_ = px;
    return true;
}

// ---- ProgressBar ---------------------------------------------------------------------------------------------------------
int ProgressBar::px_for(int done, int total) const {
    int px = total > 0 ? w_ * done / total : 0;
    if (px < 0) px = 0;
    if (px > w_) px = w_;
    return px;
}

int ProgressBar::cost(int done, int total) const {
    const int px = px_for(done, total);
    if (px == px_) return 0;
    if (px_ < 0) return w_ * kH;
    return (px > px_ ? px - px_ : px_ - px) * kH;
}

void ProgressBar::set(int done, int total) {
    const int px = px_for(done, total);
    if (px == px_) return;
    if (px_ < 0) {
        gfx_fill(surf_, static_cast<int16_t>(x_ + px), y_, static_cast<int16_t>(w_ - px), kH, kRule);
        gfx_fill(surf_, x_, y_, static_cast<int16_t>(px), kH, kFocus);
    } else if (px > px_) {
        gfx_fill(surf_, static_cast<int16_t>(x_ + px_), y_, static_cast<int16_t>(px - px_), kH, kFocus);
    } else {
        gfx_fill(surf_, static_cast<int16_t>(x_ + px), y_, static_cast<int16_t>(px_ - px), kH, kRule);
    }
    px_ = static_cast<int16_t>(px);
}

// ---- ResultGrid ----------------------------------------------------------------------------------------------------------
namespace {
// Cell i of n: first column and one past the last (a 1 px gap separates neighbours; the right edge stays clear).
// lw: the label column's width (ResultRowSpec::label_w; 0 = kResultLabelW); the 1 px gap after it starts the cells.
int16_t cell_x0(const Surface &s, int n, int i, int16_t lw) {
    if (!lw) lw = kResultLabelW;
    const int span = s.w - (lw + 1);
    return static_cast<int16_t>(lw + 1 + (span * i * 2 + n) / (2 * n));
}

// Verdict cell i of n in a row whose cell part starts at y and is vh tall (the 1 px gap column after it is not part of the box).
CellRect verdict_cell_rect(const Surface &s, int16_t y, int16_t vh, int n, int i, int16_t lw) {
    const int16_t x0 = cell_x0(s, n, i, lw), x1 = static_cast<int16_t>(cell_x0(s, n, i + 1, lw) - 1);
    return {x0, y, static_cast<int16_t>(x1 - x0), vh};
}

// The bracket of one run of cells that share a current, under their volt cells: the current text centred, a line either side
// of it with a tick at each end. The boxes are what the caller leaves unpainted when it wipes the run's column.
int bracket_holes(const Surface &s, int16_t y, int n, int i, int j, std::string_view cur, Box (&holes)[5], int16_t lw) {
    const int16_t gx0 = static_cast<int16_t>(cell_x0(s, n, i, lw) + 2), gx1 = static_cast<int16_t>(cell_x0(s, n, j + 1, lw) - 4);
    const int16_t gx = static_cast<int16_t>((gx0 + gx1) / 2), by = static_cast<int16_t>(y + 31);
    const int tw = text_width(kLabelFont, cur);
    holes[0] = {static_cast<int16_t>(gx - tw / 2), static_cast<int16_t>(y + 25), static_cast<int16_t>(tw), kLabelFont.height};
    const int half = tw / 2 + 4;
    if (gx1 - gx0 <= half * 2 + 8) return 1;
    holes[1] = {gx0, by, static_cast<int16_t>(gx - half - gx0), 1};
    holes[2] = {static_cast<int16_t>(gx + half), by, static_cast<int16_t>(gx1 - gx - half + 1), 1};
    holes[3] = {gx0, static_cast<int16_t>(by - 3), 1, 3};
    holes[4] = {gx1, static_cast<int16_t>(by - 3), 1, 3};
    return 5;
}
}  // namespace

CellRect result_cell_rect(const Surface &s, int16_t y, int16_t vh, int n, int i, int16_t label_w) { return verdict_cell_rect(s, y, vh, n, i, label_w); }

// Every pixel of the row is streamed once (the row tiles into the label strip, the rule, the volt cells with their gap
// columns, the bracket band and the closing line), so a repaint needs no erase and costs the row's area, not twice it.
void draw_overline(const Surface &s, int16_t y, std::string_view text) {
    const int16_t tw = static_cast<int16_t>(text_width(kLabelFont, text));
    const Box tb{4, static_cast<int16_t>(y + 2), tw, kLabelFont.height};
    fill_except(s, {0, y, s.w, kResultHeadH}, &tb, 1, kBg);
    gfx_text(s, kLabelFont, tb.x, tb.y, text, kDim, kBg);
    const int16_t rx = static_cast<int16_t>(tb.x + tw + 4);
    if (s.w - 4 > rx) gfx_fill(s, rx, static_cast<int16_t>(y + 8), static_cast<int16_t>(s.w - 4 - rx), 1, kRule);
}

static_assert(kind_badge_w(3) + kSweepGap + kSweepMarkW <= kResultLabelW - 6, "a PPS / AVS badge and its \"+S\" fit the label strip");
static_assert(3 * 6 + kSweepMarkW <= kResultLabelW - 6, "\"SCP+S\" fits the label strip");
void draw_result_row(const Surface &s, int16_t y, int16_t h, std::string_view row_label, const ResultCell *cells, int n,
                     bool focus, bool section, int16_t label_w, std::string_view heading, uint8_t label_kind, Verdict label_mark) {
    const int16_t lw = label_w ? label_w : kResultLabelW;
    if (section) {
        const int16_t sh = heading.empty() ? kResultSectionH : kResultHeadH;
        if (heading.empty()) gfx_fill(s, 0, y, s.w, kResultSectionH, kRule);
        else draw_overline(s, y, heading);
        y = static_cast<int16_t>(y + sh);
        h = static_cast<int16_t>(h - sh);
    }
    const int16_t body = static_cast<int16_t>(h - 1);   // the last line stays kBg: rows never touch
    gfx_fill(s, 0, static_cast<int16_t>(y + body), s.w, 1, kBg);
    // Label strip: the focus bar and tint, or the plain ground, with the right-aligned unit label on top.
    char buf[kFitBuf];
    const OfferKind kind = OfferKind(label_kind);
    const bool mark = label_mark != Verdict::None;   // the sweep mark: "PPS+S" / "SCP+S", the "+S" in the worst sweep's tone
    const int16_t gap = kind != OfferKind::None ? kSweepGap : 0;   // a badge is a box: the "+S" stands off it; text runs on ("SCP+S")
    const int16_t mw = mark ? static_cast<int16_t>(gap + kSweepMarkW) : 0;
    const std::string_view lab = row_label.empty() ? row_label : fit_text(kLabelFont, row_label, lw - 6 - mw, buf);
    // A kind label is its badge (grey when the row has nothing offered or run), in the label's place.
    // The badge's own word sets its width (an "EAVS" / "EPR AVS" label draws the AVS badge), an FC badge's is the label.
    const int16_t tw = kind != OfferKind::None ? kind_badge_w(kind < OfferKind::Fc ? kind_word(kind).size() : row_label.size())
                                               : static_cast<int16_t>(text_width(kLabelFont, lab));
    const int16_t lx = static_cast<int16_t>(label_w ? 6 : kResultLabelW - 3 - tw - mw);   // a fitted column reads from the body edge
    const Box lab_box{lx, static_cast<int16_t>(y + (h - kLabelFont.height) / 2), tw, kLabelFont.height};
    const Box mark_box{static_cast<int16_t>(lx + tw + gap), lab_box.y, kSweepMarkW, kLabelFont.height};
    // Focus is inversion: the label cell is a focus block (Classic: its tint behind the 3 px bar).
    const int16_t bar = focus && kFocusBar ? 3 : 0;
    if (bar) gfx_fill(s, 0, y, bar, body, kFocusBar);
    const Box holes[2] = {lab_box, mark_box};
    const uint16_t ground = focus ? kFocusFill : kBg;
    fill_except(s, {bar, y, static_cast<int16_t>(lw - bar), body}, holes, mark ? 2 : 1, ground);
    // One rule for PPS, AVS and SCP: the label (badge or text) as always, the "+S" in the sweep's verdict ink (pass / caution / fail).
    if (mark) {
        const uint16_t ink = label_mark == Verdict::Pass ? kOk : label_mark == Verdict::Partial ? kCaution : label_mark == Verdict::Fail ? kError
                             : focus ? kOnFocusDim : kDim;   // a part still pending
        gfx_text(s, kLabelFont, mark_box.x, mark_box.y, "+S", ink, ground);
    }
    if (kind != OfferKind::None) {
        bool live = false;
        for (int i = 0; i < n; i++) live = live || (cells[i].verdict != Verdict::None && cells[i].verdict != Verdict::Skip);
        draw_kind_badge(s, lab_box.x, lab_box.y, kind, !live, focus ? kFocusFill : kBg, row_label);
    } else {
        gfx_text(s, kLabelFont, lab_box.x, lab_box.y, lab, focus ? kOnFocus : kDim, ground);
    }
    gfx_fill(s, lw, y, 1, body, kBg);   // Fieldbook: white space between the label strip and the cells
    if (n <= 0) {
        gfx_fill(s, static_cast<int16_t>(lw + 1), y, static_cast<int16_t>(s.w - lw - 1), body, kBg);
        return;
    }
    bool two = false;
    for (int i = 0; i < n; i++) two = two || !cells[i].current.empty();
    const int16_t vh = two ? 24 : body;
    for (int i = 0; i < n; i++) {
        const CellRect cr = verdict_cell_rect(s, y, vh, n, i, label_w);
        draw_verdict(s, cr.x, cr.y, cr.w, cr.h, cells[i].verdict, cells[i].label, kBg, cells[i].kind);
        gfx_fill(s, static_cast<int16_t>(cr.x + cr.w), y, 1, vh, kBg);   // the gap column between neighbours
    }
    if (!two) return;
    // One bracket per run of equal current, under the volt cells: the run's column is wiped around the bracket, then drawn.
    const int16_t zy = static_cast<int16_t>(y + vh), zh = static_cast<int16_t>(body - vh);
    for (int i = 0; i < n;) {
        int j = i;
        while (j + 1 < n && cells[j + 1].current == cells[i].current) j++;
        const int16_t zx = cell_x0(s, n, i, label_w), zw = static_cast<int16_t>(cell_x0(s, n, j + 1, label_w) - zx);
        if (cells[i].current.empty()) {
            gfx_fill(s, zx, zy, zw, zh, kBg);
        } else {
            Box holes[5];
            const int nh = bracket_holes(s, y, n, i, j, cells[i].current, holes, label_w);
            fill_except(s, {zx, zy, zw, zh}, holes, nh, kBg);
            gfx_text(s, kLabelFont, holes[0].x, holes[0].y, cells[i].current, focus ? kInk : kDim, kBg);
            for (int k = 1; k < nh; k++) gfx_fill(s, holes[k].x, holes[k].y, holes[k].w, holes[k].h, kInk3);
        }
        i = j + 1;
    }
}

[[gnu::noinline]] void ResultGrid::init(const Surface &s, int16_t y, int16_t bottom, RowFn fn, void *ctx) {
    if (ctx != ctx_) first_ = 0;
    surf_ = s; y_ = y; bottom_ = bottom; fn_ = fn; ctx_ = ctx;
    dot_on_ = false;   // a fresh bind: whatever was on screen is the caller's to clear
    invalidate();
}

void ResultGrid::invalidate() {
    for (bool &v : valid_) v = false;
    end_y_ = -1;
    head_sig_ = 0;
}

namespace {
uint32_t row_hash(const ResultRowSpec &r, int16_t y, int16_t h, bool with_cur) {
    uint32_t k = mix_u32(static_cast<uint32_t>(r.n) | (static_cast<uint32_t>(r.section) << 4) |
                                         (static_cast<uint32_t>(r.focus) << 5) | (static_cast<uint32_t>(y) << 8) |
                                         (with_cur ? static_cast<uint32_t>(h) << 20 : 0u));
    // A kind label's badge is grey until a cell is offered or run: that state is part of the shape (a verdict change alone
    // repaints only its cells).
    bool live = false;
    for (int i = 0; i < r.n; i++) live = live || (r.cells[i].verdict != Verdict::None && r.cells[i].verdict != Verdict::Skip);
    k = mix_u32(k, static_cast<uint32_t>(r.label_w) | (live ? 0x10000u : 0u));
    k = mix(k, r.label);
    if (r.label_kind) k = mix_u32(k, r.label_kind);
    if (r.label_mark != Verdict::None) k = mix_u32(k, 0x100u | static_cast<uint32_t>(r.label_mark));
    if (r.section) k = mix(k, r.heading);
    for (int i = 0; i < r.n; i++) {
        k = mix(k, r.cells[i].label);
        k = mix_u32(k, static_cast<uint32_t>(r.cells[i].kind));   // the badge moves the label: a new shape
        if (with_cur) k = mix(k, r.cells[i].current);
    }
    return k;
}
uint32_t row_shape(const ResultRowSpec &r, int16_t y, int16_t h) { return row_hash(r, y, h, true); }
uint32_t row_core(const ResultRowSpec &r, int16_t y) { return row_hash(r, y, 0, false); }
// The cells' verdicts as base-kVerdictCount digits, cell 0 lowest: 9^5 fits the slot's 16 bits where 4 bits a cell would not. Same
// shape and other verdicts: only those cells repaint.
constexpr uint32_t vd_pow(int k) { return k ? kVerdictCount * vd_pow(k - 1) : 1u; }
static_assert(vd_pow(kResultMaxCells) - 1 <= 0xFFFFu, "a row's verdicts fit ResultGrid::vd_");
constexpr uint16_t kVdPow[kResultMaxCells] = {vd_pow(0), vd_pow(1), vd_pow(2), vd_pow(3), vd_pow(4)};
static_assert(kResultMaxCells == 5, "kVdPow has a power per cell");
unsigned vd_cell(uint16_t vd, int k) { return vd / kVdPow[k] % kVerdictCount; }
uint16_t vd_with(uint16_t vd, int k, unsigned v) { return static_cast<uint16_t>(vd + (v - vd_cell(vd, k)) * kVdPow[k]); }
uint16_t row_verdicts(const ResultRowSpec &r) {
    uint16_t v = 0;
    for (int i = 0; i < r.n; i++) v = static_cast<uint16_t>(v + static_cast<unsigned>(r.cells[i].verdict) * kVdPow[i]);
    return v;
}
// Height of the verdict part of a row of total height h (the volts of a two-line row, else the whole body).
int16_t verdict_part_h(const ResultRowSpec &r, int16_t h) {
    bool two = false;
    for (int i = 0; i < r.n; i++) two = two || !r.cells[i].current.empty();
    return two ? 24 : static_cast<int16_t>(h - result_section_h(r) - 1);
}
// The pixels painted over the cell area by the Skip cells' strikes and the Running cell's dot; `only` is a bit per cell
// (the changed ones in a verdict-only repaint), ~0 for the whole row.
int row_overlay_px(const Surface &s, const ResultRowSpec &r, int16_t h, unsigned only) {
    const int16_t vh = verdict_part_h(r, h);
    int px = 0;
    for (int k = 0; k < r.n; k++) {
        if (!((only >> k) & 1)) continue;
        const int16_t cw = verdict_cell_rect(s, 0, vh, r.n, k, r.label_w).w;
        px += strike_px(r.cells[k].verdict, r.cells[k].label, cw, vh);
        px += mark_px(r.cells[k].verdict, !r.cells[k].label.empty(), cw, vh);
        if (r.cells[k].kind) px += kBadgeW * kBadgeH;
    }
    return px;
}
// The cells whose verdict differs between two row_verdicts() values, one bit per cell.
unsigned changed_cells(uint16_t a, uint16_t b, int n) {
    unsigned m = 0;
    for (int k = 0; k < n; k++)
        if (vd_cell(a, k) != vd_cell(b, k)) m |= 1u << k;
    return m;
}
int16_t grid_row(ResultGrid::RowFn fn, void *ctx, int first, int i, ResultRowSpec &r) {
    fn(ctx, i, r);
    if (i == first) r.section = false;
    return result_row_h(r);
}
}  // namespace

void ResultGrid::invalidate_from(int16_t y) {
    if (pinned_ && y < top()) head_sig_ = 0;
    int16_t yy = top();
    int slot = 0;
    for (int i = first_; i < count_ && slot < kMaxSlots; i++, slot++) {
        ResultRowSpec r;
        const int16_t h = grid_row(fn_, ctx_, first_, i, r);
        if (yy + h > bottom_) break;
        yy = static_cast<int16_t>(yy + h);
        if (yy > y) valid_[slot] = false;
    }
}

void ResultGrid::show(int index, int lead) {
    if (index < 0 || index >= count_) return;
    if (first_ >= count_) first_ = count_ > 0 ? count_ - 1 : 0;
    if (index < first_) {
        first_ = index > lead ? index - lead : 0;
        return;
    }
    const int avail = bottom_ - top();
    while (first_ < index) {
        int sum = 0;
        for (int i = first_; i <= index; i++) {
            ResultRowSpec r;
            sum += grid_row(fn_, ctx_, first_, i, r);
        }
        if (sum <= avail) break;
        first_++;
    }
}

int ResultGrid::row_y(int index) const {
    int16_t yy = top();
    for (int i = first_; i < count_; i++) {
        ResultRowSpec r;
        const int16_t h = grid_row(fn_, ctx_, first_, i, r);
        if (yy + h > bottom_) break;
        if (i == index) return yy;
        yy = static_cast<int16_t>(yy + h);
    }
    return -1;
}

// Whether the outline's rim of a labelled cell overlaps the ink box of one of its glyphs (then wiping the outline would wipe
// label pixels, so the caller repaints the cell instead). The ink boxes are exact: in a grid cell the line box starts 4 px
// down and the ink 7, and a label is narrower than its cell by more than the rim, so the cheap wipe applies.
bool mark_hits_label(const CellRect &cr, std::string_view label) {
    char buf[kFitBuf];
    const detail::LabelLayout lay = detail::label_layout(cr.x, cr.y, cr.w, cr.h, label, buf);
    const int x0 = cr.x + kRunFrame, x1 = cr.x + cr.w - kRunFrame, y0 = cr.y + kRunFrame, y1 = cr.y + cr.h - kRunFrame;
    const Font &f = *lay.font;
    int pen = lay.hole.x;
    for (const char c : lay.text) {
        const Glyph *g = find_glyph(f, static_cast<uint8_t>(c));
        if (g && g->w > 0 && g->h > 0) {
            const int gx = pen + g->left, gy = lay.hole.y + f.ascent - g->top;
            if (gx < x0 || gx + g->w > x1 || gy < y0 || gy + g->h > y1) return true;
        }
        pen += f.adv;
    }
    return false;
}

// The grid's dot bookkeeping after a paint: the cell was painted (so a dot that was on it is gone), and a Running one has its
// dot again (draw_verdict paints it).
void ResultGrid::note_dot(const CellRect &cell, bool running, const ResultCell &c, int slot, int k) {
    if (dot_on_ && dot_cell_.x == cell.x && dot_cell_.y == cell.y) dot_on_ = false;
    if (!running || c.label.empty()) return;
    dot_on_ = true; dot_cell_ = cell; dot_slot_ = slot; dot_k_ = k;
    dot_hit_ = mark_hits_label(cell, c.label);
}

int ResultGrid::sync_dots() {
    int spent = 0;
    // 1. Where the rows put the dot: the Running labelled cell of a row that is on screen where the rows put it.
    bool have = false, want_hit = false;
    CellRect want{};
    int wslot = 0, wk = 0;
    int16_t yy = top();
    int slot = 0;
    for (int i = first_; i < count_ && slot < kMaxSlots; i++, slot++) {
        ResultRowSpec r;
        const int16_t h = grid_row(fn_, ctx_, first_, i, r);
        if (yy + h > bottom_) break;
        if (valid_[slot] && core_[slot] == row_core(r, yy)) {
            const int16_t cy = static_cast<int16_t>(yy + result_section_h(r)), vh = verdict_part_h(r, h);
            for (int k = 0; k < r.n; k++) {
                if (r.cells[k].verdict != Verdict::Running || r.cells[k].label.empty()) continue;
                want = verdict_cell_rect(surf_, cy, vh, r.n, k, r.label_w);
                want_hit = mark_hits_label(want, r.cells[k].label);
                wslot = slot; wk = k; have = true;
            }
        }
        yy = static_cast<int16_t>(yy + h);
    }
    const unsigned run = static_cast<unsigned>(Verdict::Running), pend = static_cast<unsigned>(Verdict::Pending);
    auto set_vd = [&](int s, int k, unsigned v) {
        vd_[s] = vd_with(vd_[s], k, v);
    };
    // 2. The old dot leaves, wherever it is on screen. Its cell reads Pending until draw_some paints the verdict it has now.
    if (dot_on_ && !(have && want.x == dot_cell_.x && want.y == dot_cell_.y)) {
        if (dot_hit_) {
            valid_[dot_slot_] = false;   // a cell too short for the cheap wipe: its row repaints with the budgeted rows
        } else {
            draw_run_mark(surf_, dot_cell_, false);
            spent += run_mark_px(dot_cell_.w, dot_cell_.h);
            const unsigned was = vd_cell(vd_[dot_slot_], dot_k_);
            if (valid_[dot_slot_] && was == run) set_vd(dot_slot_, dot_k_, pend);
            // A framed finished cell (a passed PD level) the rows moved on from before draw_some repainted it: the wipe left the
            // ground colour on its fill, so its row repaints.
            else if (was != pend) valid_[dot_slot_] = false;
        }
        dot_on_ = false;
    }
    // 3. The new dot arrives. Only a Pending cell is then the Running look; any other fill (a finished cell)
    // keeps its verdict on record, so draw_some repaints the cell.
    if (have && !dot_on_) {
        draw_run_mark(surf_, want, true);
        spent += run_mark_px(want.w, want.h);
        dot_on_ = true; dot_cell_ = want; dot_slot_ = wslot; dot_k_ = wk; dot_hit_ = want_hit;
        // A pending cell has the Running look once its rim is on; any other (a finished cell) still shows its
        // old verdict, so draw_some repaints it as the rows say (the same pixels a full repaint gives).
        if (vd_cell(vd_[wslot], wk) == pend) set_vd(wslot, wk, run);
    }
    return spent;
}

// One pass over the visible rows. A row whose shape changed repaints whole (w * h px); a row that only changed verdicts repaints
// just those cells (draw_verdict with the same box draw_result_row uses, so the pixels are the same). `prefer` goes first.
// A piece that does not fit in what is left of `budget_px` waits for the next call (pending()); the first piece of a call
// always paints (so a call makes progress whatever the budget) unless `strict`, where nothing may exceed the budget.
int ResultGrid::draw_some(int budget_px, int prefer, bool strict) {
    int spent = 0;
    pending_ = false;
    auto fits_budget = [&](int cost) {
        if ((strict || spent > 0) && spent + cost > budget_px) { pending_ = true; return false; }
        return true;
    };
    if (pinned_ && first_ < count_) {   // the top row's group, above the rows
        ResultRowSpec r;
        fn_(ctx_, first_, r);
        const uint32_t hs = mix(0x4EADu, r.heading) | 1u;
        if (hs != head_sig_ && fits_budget(surf_.w * kResultHeadH)) {
            draw_overline(surf_, y_, r.heading);
            spent += surf_.w * kResultHeadH;
            head_sig_ = hs;
        }
    }
    int16_t yy = top();
    int slot = 0;
    for (int pass = prefer >= first_ ? 0 : 1; pass < 2; pass++) {
        yy = top();
        slot = 0;
        for (int i = first_; i < count_ && slot < kMaxSlots; i++, slot++) {
            ResultRowSpec r;
            const int16_t h = grid_row(fn_, ctx_, first_, i, r);
            if (yy + h > bottom_) break;
            if ((i == prefer) == (pass == 0)) {
                const uint32_t sh = row_shape(r, yy, h);
                const uint16_t vd = row_verdicts(r);
                const int16_t cy = static_cast<int16_t>(yy + result_section_h(r));
                const int16_t vh = verdict_part_h(r, h);
                if (!valid_[slot] || sig_[slot] != sh) {
                    const int cost = surf_.w * h + row_overlay_px(surf_, r, h, ~0u);
                    if (fits_budget(cost)) {
                        draw_result_row(surf_, yy, h, r.label, r.cells, r.n, r.focus, r.section, r.label_w, r.heading, r.label_kind, r.label_mark);
                        spent += cost;
                        sig_[slot] = sh; vd_[slot] = vd; core_[slot] = row_core(r, yy); valid_[slot] = true;
                        if (dot_on_ && dot_cell_.y >= yy && dot_cell_.y < yy + h) dot_on_ = false;   // the row covers the whole width
                        for (int k = 0; k < r.n; k++)
                            if (r.cells[k].verdict == Verdict::Running)
                                note_dot(verdict_cell_rect(surf_, cy, vh, r.n, k, r.label_w), true, r.cells[k], slot, k);
                    }
                } else if (vd_[slot] != vd) {
                    const unsigned chg = changed_cells(vd_[slot], vd, r.n);
                    int cost = row_overlay_px(surf_, r, h, chg);
                    for (int k = 0; k < r.n; k++)
                        if ((chg >> k) & 1) cost += verdict_cell_rect(surf_, cy, vh, r.n, k, r.label_w).w * vh;
                    if (fits_budget(cost)) {
                        for (int k = 0; k < r.n; k++) {
                            if (!((chg >> k) & 1)) continue;
                            const CellRect cr = verdict_cell_rect(surf_, cy, vh, r.n, k, r.label_w);
                            draw_verdict(surf_, cr.x, cr.y, cr.w, cr.h, r.cells[k].verdict, r.cells[k].label, kBg, r.cells[k].kind);
                            note_dot(cr, r.cells[k].verdict == Verdict::Running, r.cells[k], slot, k);
                        }
                        spent += cost;
                        vd_[slot] = vd;
                    }
                }
            }
            yy = static_cast<int16_t>(yy + h);
        }
    }
    vis_ = slot;
    for (int k = slot; k < kMaxSlots; k++) valid_[k] = false;
    if (yy != end_y_) {
        const int cost = bottom_ > yy ? (bottom_ - yy) * surf_.w : 0;
        if (fits_budget(cost)) {
            if (cost) gfx_fill(surf_, 0, yy, surf_.w, static_cast<int16_t>(bottom_ - yy), kBg);
            if (dot_on_ && dot_cell_.y >= yy) dot_on_ = false;   // under the last row: wiped
            spent += cost;
            end_y_ = yy;
        }
    }
    return spent;
}

void ResultGrid::draw() { draw_some(1 << 30); }

// ---- HeroReadout ---------------------------------------------------------------------------------------------------------
void draw_hero(const Surface &s, Field &digits, const HeroSpec &h, std::string_view value, bool full) {
    const Font &f = *h.digits;
    if (full) {
        digits.init(s, f, static_cast<int16_t>(h.x - h.chars * f.adv), h.y, h.chars, Align::Right, h.color, kBg);
        if (!h.unit.empty())
            gfx_text(s, kMid, static_cast<int16_t>(h.x + 3), top_for_baseline(kMid, static_cast<int16_t>(h.y + f.ascent)), h.unit, h.color, kBg);
    }
    digits.draw(value);
}

void draw_hero(const Surface &s, Field &digits, HeroTail &tail, const HeroSpec &h, std::string_view value, bool full) {
    const Font &f = *h.digits;
    const int16_t fx = static_cast<int16_t>(h.x - h.chars * f.adv), off = static_cast<int16_t>(h.chars * f.adv);
    const int16_t ty = top_for_baseline(kMid, static_cast<int16_t>(h.y + f.ascent));
    const std::string_view big = value.substr(0, std::min<size_t>(value.size(), h.chars)), rest = value.substr(big.size());
    [[maybe_unused]] const unsigned key = 0x7A11u ^ static_cast<unsigned>((s.x + fx) * 257 + s.y + ty);   // the tail cells: one field
    if (rest.empty()) {   // plain: the tail cells go, then the unit at its own place
        if (tail.n) {
            K2_FIELD_SCOPE(key);
            gfx_text(s, kMid, fx, ty, std::string_view("    ", tail.n), h.color, kBg, off);
            tail.n = 0;
            full = true;
        }
        draw_hero(s, digits, h, value, full);
        return;
    }
    char next[sizeof tail.cur];
    int n = 0;
    for (const char ch : rest) if (n < int(sizeof next)) next[n++] = ch;
    for (const char ch : h.unit) if (n < int(sizeof next)) next[n++] = ch;
    if (full || !tail.n) {
        if (!tail.n && !h.unit.empty())   // the plain unit's place, which the tail does not cover in every mapping
            gfx_text(s, kMid, static_cast<int16_t>(h.x + 3), ty, std::string_view("    ", h.unit.size()), h.color, kBg);
        digits.init(s, f, fx, h.y, h.chars, Align::Right, h.color, kBg);
    }
    digits.draw(big);
    const int m = std::max<int>(n, tail.n);
    for (int i = n; i < m; ++i) next[i] = ' ';
    int first = 0, last = m - 1;
    if (!full && tail.n) {
        while (first <= last && first < tail.n && next[first] == tail.cur[first]) ++first;
        while (last >= first && last < tail.n && next[last] == tail.cur[last]) --last;
    }
    if (first <= last) {
        K2_FIELD_SCOPE(key);   // after digits.draw: a Field's own scope ends at its return
        gfx_text(s, kMid, fx, ty, std::string_view(next + first, static_cast<size_t>(last - first + 1)), h.color, kBg,
                 static_cast<int16_t>(off + first * kMid.adv));
    }
    std::copy(next, next + n, tail.cur);
    tail.n = static_cast<uint8_t>(n);
}

// ---- Ladder ---------------------------------------------------------------------------------------------------------------
int ladder_end_top(int h, bool top) { return top ? 0 : std::max(h - kLabelFont.height, 0); }
void ladder_label_tops(const LadderModel &m, int h, int tick_h, int16_t (&top)[kLadderMarks]) {
    int last = -1000;
    const int lh = kLabelFont.height, e0 = ladder_end_top(h, true), e1 = ladder_end_top(h, false);
    for (int i = 0; i < kLadderMarks; ++i) {
        top[i] = -1;
        if (i >= m.n) continue;
        const int c = ladder_row(m.mv[i], m.lo_mv, m.hi_mv, h) + tick_h / 2;
        const int t = std::clamp(c - kLabelFont.height / 2, 0, std::max(h - kLabelFont.height, 0));
        if (last - t < lh && t - last < lh) continue;   // too close to the label below it
        if (std::abs(t - e0) < lh || std::abs(t - e1) < lh) continue;   // an end label wins
        top[i] = static_cast<int16_t>(t);
        last = t;
    }
}

void Ladder::bind(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h, const LadderGeom &g) {
    surf_ = s; x_ = x; y_ = y; w_ = w; h_ = h; g_ = g;
    nat_ = {};
    scaled_ = false;
    for (auto &l : lab_sig_) l = 0;
    sync_size();
}
void Ladder::sync_size() {
    const Rect r = ContentViewport::mapped_rect({static_cast<int16_t>(surf_.x + x_), static_cast<int16_t>(surf_.y + y_), w_, h_});
    if (r.x == nat_.x && r.y == nat_.y && r.w == nat_.w && r.h == nat_.h) return;
    nat_ = r;
    mark_all();
}
void Ladder::mark_all() {
    full_ = true;
    exact_ = false;
    for (auto &l : lab_sig_) l = 0;
    for (auto &d : dirty_) d = 0;   // rows past a box that shrank (a rotation) are no longer ours: pending() would never clear
    mark(0, nat_.h - 1);
}
void Ladder::mark(int a, int b) {
    for (int r = std::max(a, 0); r <= b && r < nat_.h && r < 256; ++r) dirty_[r >> 5] |= 1u << (r & 31);
}
int Ladder::tick_top(const LadderModel &m, int mv) const {
    return std::clamp(ladder_row(mv, m.lo_mv, m.hi_mv, nat_.h) - g_.tick_h / 2, 0, std::max(nat_.h - g_.tick_h, 0));
}
int Ladder::needle_top(const LadderModel &m, int mv) const {
    if (mv < 0) return -1;
    return std::clamp(ladder_row(mv, m.lo_mv, m.hi_mv, nat_.h) - g_.needle_h / 2, 0, std::max(nat_.h - g_.needle_h, 0));
}
void Ladder::bracket_rows(const LadderModel &m, int &a, int &b) const {
    a = 0; b = -1;
    if (m.band_hi < m.band_lo) return;
    a = ladder_row(m.band_hi, m.lo_mv, m.hi_mv, nat_.h);
    b = ladder_row(m.band_lo, m.lo_mv, m.hi_mv, nat_.h);
    if (b - a < 2) {   // at least one tinted row between the rules
        a = std::clamp((a + b) / 2 - 1, 0, std::max(nat_.h - 3, 0));
        b = a + 2;
    }
}
void Ladder::set(const LadderModel &m) {
    const bool same = m.lo_mv == m_.lo_mv && m.hi_mv == m_.hi_mv && m.dec == m_.dec;
    if (!scaled_ && same && m_.hi_mv > m_.lo_mv) scaled_ = true;   // bind() kept the model: its scale is no new one
    if (!scaled_ || !same) {
        if (scaled_) ++rescales_;
        // A new zoom on a known panel (same decimals): every scale row goes dirty, but the rows still diff against what they show
        // (most of the scale is axis and ground either way), and the labels move by their own signatures (the label column holds
        // nothing else). Otherwise (the first scale, new decimals, a box the panel lost) the whole box repaints.
        // Rows still dirty are fine: they show shown_, or are blind and repaint whole.
        const bool rezoom = scaled_ && m.dec == m_.dec && exact_ && !full_;
        scaled_ = true;
        m_ = m;
        if (rezoom) mark(0, nat_.h - 1);
        else mark_all();
        relabel_ = true;
        return;
    }
    relabel_ = true;   // a mark's label may move or go
    // the old rows of what moves, then the new ones
    int a0, b0, a1, b1;
    bracket_rows(a0, b0);
    const LadderModel old = m_;
    m_ = m;
    bracket_rows(a1, b1);
    if (a0 != a1 || b0 != b1) {
        mark(std::min(a0, a1), std::max(a0, a1));
        mark(std::min(b0, b1), std::max(b0, b1));
        if (b0 < a0) mark(a1, b1);
        if (b1 < a1) mark(a0, b0);
    }
    for (int i = 0; i < kLadderMarks; ++i) {
        const bool was = i < old.n, is = i < m.n;
        if (was == is && (!is || (old.mv[i] == m.mv[i] && old.ink[i] == m.ink[i]))) continue;
        if (was) { const int t = std::clamp(ladder_row(old.mv[i], old.lo_mv, old.hi_mv, nat_.h) - g_.tick_h / 2, 0, std::max(nat_.h - g_.tick_h, 0)); mark(t, t + g_.tick_h - 1); }
        if (is) { const int t = tick_top(m.mv[i]); mark(t, t + g_.tick_h - 1); }
    }
}
void Ladder::needle(int mv, uint16_t ink) {
    const int t0 = needle_top();
    needle_mv_ = mv < 0 ? -1 : mv;
    const int t1 = needle_top();
    if (t0 == t1 && (ink == needle_ink_ || t1 < 0)) { needle_ink_ = ink; return; }
    needle_ink_ = ink;
    if (t0 >= 0) mark(t0, t0 + g_.needle_h - 1);
    if (t1 >= 0) mark(t1, t1 + g_.needle_h - 1);
}
bool Ladder::pending() const {
    for (const uint32_t d : dirty_) if (d) return true;
    return full_ || labels_due_ || relabel_;
}
// One row's content: which parts cross it (a band of equal rows paints as one set of fills).
uint32_t Ladder::row_key(const View &v, int r) const {
    const int nt = needle_top(v.m, v.needle_mv);
    uint32_t k = nt >= 0 && r >= nt && r < nt + g_.needle_h ? 1u : 0u;
    int a, b;
    bracket_rows(v.m, a, b);
    if (b >= a && r >= a && r <= b) k |= r == a || r == b ? 4u : 2u;
    for (int i = 0; i < v.m.n; ++i) {
        const int t = tick_top(v.m, v.m.mv[i]);
        if (r >= t && r < t + g_.tick_h) k = (k & 7u) | (static_cast<uint32_t>(i) + 1u) << 3;   // the later mark (above) wins
    }
    return k;
}
uint16_t Ladder::ink_at(const View &v, uint32_t k, int sx) const {
    const auto in = [sx](int x, int w) { return sx >= x && sx < x + w; };
    if ((k & 1u) && in(g_.needle_x, g_.needle_w)) return v.needle_ink;
    if ((k >> 3) && in(g_.tick_x, g_.tick_w)) return v.m.ink[(k >> 3) - 1];
    if ((k & 4u) && in(g_.bracket_x, g_.bracket_w)) return kOk;
    if ((k & 2u) && in(g_.bracket_x, g_.bracket_w)) return kOkT;
    if (in(g_.axis_x, g_.axis_w)) return kRule;
    return kBg;
}
int Ladder::paint(int budget_px) {
    sync_size();
    if (nat_.w <= 0 || nat_.h <= 0) return 0;
    ContentViewport::Pause unscaled;   // panel pixels: a 1 px rule keeps its row in every rotation
    const Surface ps{nat_.x, nat_.y, nat_.w, nat_.h};
    const int x0 = full_ ? 0 : g_.scale_x, wp = nat_.w - x0;
    const View now = view();
    // A dirty row's old ink is known where it still shows shown_ (not blind): only its changed columns go out.
    const auto bit = [](const uint32_t *b, int r) { return (b[r >> 5] >> (r & 31)) & 1u; };
    int spent = 0;
    for (int r = 0; r < nat_.h;) {
        if (!bit(dirty_, r)) { ++r; continue; }
        const bool diff = exact_ && !full_ && !bit(blind_, r);
        const uint32_t key = row_key(now, r), was = diff ? row_key(shown_, r) : 0;
        int e = r + 1;
        while (e < nat_.h && bit(dirty_, e) && bit(blind_, e) == bit(blind_, r) && row_key(now, e) == key && (!diff || row_key(shown_, e) == was)) ++e;
        const int afford = (budget_px - spent) / std::max(wp, 1);
        if (afford <= 0) return spent;
        e = std::min(e, r + afford);
        const int16_t hh = static_cast<int16_t>(e - r);
        const auto ink_now = [&](int x) { return x < g_.scale_x ? kBg : ink_at(now, key, x - g_.scale_x); };
        const auto same = [&](int x) { return diff && x >= g_.scale_x && ink_at(shown_, was, x - g_.scale_x) == ink_now(x); };
        int sent = 0;
        for (int x = x0; x < nat_.w;) {   // runs of one ink across the band, skipping what the panel already shows
            if (same(x)) { ++x; continue; }
            const uint16_t ink = ink_now(x);
            int xe = x + 1;
            while (xe < nat_.w && ink_now(xe) == ink && !same(xe)) ++xe;
            gfx_fill(ps, static_cast<int16_t>(x), static_cast<int16_t>(r), static_cast<int16_t>(xe - x), hh, ink);
            sent += (xe - x) * hh;
            x = xe;
        }
        for (int k = r; k < e; ++k) { dirty_[k >> 5] &= ~(1u << (k & 31)); blind_[k >> 5] |= 1u << (k & 31); }
        if (!x0)   // the label column went with the rows: a label in them is gone
            for (int i = 0; i < kLabels; ++i)
                if (lab_sig_[i] && lab_top_[i] < e && lab_top_[i] + kLabelFont.height > r) lab_sig_[i] = 0;
        spent += diff ? sent : hh * wp;   // the budget counts what went to the wire
        r = e;
    }
    shown_ = now;    // every row is down: the panel shows the model
    exact_ = true;
    for (auto &b : blind_) b = 0;
    // the labels, once the rows under them are down
    int16_t marks[kLadderMarks], top[kLabels];
    ladder_label_tops(m_, nat_.h, g_.tick_h, marks);
    std::copy(std::begin(marks), std::end(marks), top);
    top[kLadderMarks] = static_cast<int16_t>(ladder_end_top(nat_.h, false));
    top[kLadderMarks + 1] = static_cast<int16_t>(ladder_end_top(nat_.h, true));
    constexpr int kCells = 5, kLabelPx = kCells * 6 * 12;
    uint32_t want[kLabels];
    uint16_t ink[kLabels];
    uint16_t val[kLabels];
    for (int i = 0; i < kLabels; ++i) {
        val[i] = i < kLadderMarks ? m_.mv[i] : static_cast<uint16_t>(std::max(i == kLadderMarks ? m_.lo_mv : m_.hi_mv, 0));
        ink[i] = i < m_.n && m_.ink[i] == kFaint ? kFaint : kDim;
        want[i] = top[i] < 0 ? 0u : ((static_cast<uint32_t>(val[i]) | static_cast<uint32_t>(ink[i]) << 16) ^ (static_cast<uint32_t>(top[i]) * 2654435761u)) | 1u;
    }
    // first the labels that leave their place go (so none erases a neighbour drawn this pass), then the new ones
    for (int i = 0; i < kLabels; ++i) {
        if (!lab_sig_[i] || want[i] == lab_sig_[i] || (want[i] && lab_top_[i] == top[i])) continue;
        if (spent + kLabelPx > budget_px) { labels_due_ = true; return spent; }
        gfx_text(ps, kLabelFont, g_.label_x, lab_top_[i], "     ", kBg, kBg);   // k2-plain: the old label's cells
        lab_sig_[i] = 0;
        spent += kLabelPx;
    }
    for (int i = 0; i < kLabels; ++i) {
        if (want[i] == lab_sig_[i]) continue;
        if (spent + kLabelPx > budget_px) { labels_due_ = true; return spent; }
        StrBuf<12> t;
        t.put_fixed(val[i], i < kLadderMarks ? m_.dec : 2);   // the scale's ends to 10 mV ("8.28"): they are rarely round
        StrBuf<12> line;
        for (int k = static_cast<int>(t.size()); k < kCells; ++k) line.put_char(' ');
        line.put(t.view());
        gfx_text(ps, kLabelFont, g_.label_x, top[i], line.view(), ink[i], kBg);
        lab_sig_[i] = want[i];
        lab_top_[i] = top[i];
        spent += kLabelPx;
    }
    full_ = labels_due_ = relabel_ = false;
    return spent;
}

}  // namespace k2::kit
