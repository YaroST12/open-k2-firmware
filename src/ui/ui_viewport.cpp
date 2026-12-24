// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_viewport.hpp"
#include "k2/drivers/pill_hold.hpp"
#include "k2/core/hot.h"
#include <algorithm>

namespace k2 {
namespace {
ContentViewport* active;
uint16_t g_line[240];   // the retained output row, shared: only `active` writes it
int mapped(int coordinate, int extent, int logical) { return coordinate * extent / logical; }
}

Rect ContentViewport::native_rect(Rect source, int cell_offset) {
    if (!active || lcd::get_sink() == active->previous_) {
        source.x = static_cast<int16_t>(source.x + cell_offset);
        return source;
    }
    const Rect &d = active->destination_;
    const int x = d.x + mapped(source.x, d.w, active->logical_w_) + cell_offset;
    const int y = d.y + mapped(source.y, d.h, active->logical_h_);
    return {static_cast<int16_t>(x), static_cast<int16_t>(y),
            static_cast<int16_t>(std::min<int>(source.w, d.x + d.w - x)),
            static_cast<int16_t>(std::min<int>(source.h, d.y + d.h - y))};
}

bool ContentViewport::to_panel() { return (active ? active->previous_ : lcd::get_sink()) == nullptr; }

bool ContentViewport::stretched() { return active && lcd::get_sink() != active->previous_; }

bool ContentViewport::scaled() {
    return stretched() && (active->destination_.w != active->logical_w_ || active->destination_.h != active->logical_h_);
}

bool ContentViewport::panel_band(uint16_t& first, uint16_t& last) {
    if (!stretched()) return lcd::sink_band(first, last);
    Pause unscaled;
    return lcd::sink_band(first, last);
}

// The rows the painters under this viewport may skip: a strip capture's and a pill restore's, in the page's own rows. A squeezed
// page skips them row by row itself (row_in_band).
void ContentViewport::band(uint16_t* first, uint16_t* last) {
    uint16_t a = 0, b = 0;
    if (scaled() || !panel_band(a, b)) { *first = 0; *last = 0xFFFF; return; }
    const int dy = active->destination_.y;
    *first = static_cast<uint16_t>(std::max(a - dy, 0));
    *last = static_cast<uint16_t>(std::max(b - dy, 0));
}

namespace {
// The logical index c in 0..logical-1 with mapped(c) <= q < mapped(c + 1), or -1. The first guess is off by at most one.
int owner(int q, int extent, int logical) {
    const int guess = q * logical / extent;
    for (int c = guess - 1; c <= guess + 2; ++c)
        if (c >= 0 && c < logical && mapped(c, extent, logical) <= q && q < mapped(c + 1, extent, logical)) return c;
    return -1;
}
}  // namespace

int ContentViewport::source_x(int panel_x) {
    if (!active) return panel_x;
    return owner(panel_x - active->destination_.x, active->destination_.w, active->logical_w_);
}

int ContentViewport::source_y(int panel_y) {
    if (!active) return panel_y;
    return owner(panel_y - active->destination_.y, active->destination_.h, active->logical_h_);
}

Rect ContentViewport::mapped_rect(Rect source) {
    if (!active || lcd::get_sink() == active->previous_) return source;
    const Rect &d = active->destination_;
    const int x = mapped(source.x, d.w, active->logical_w_), y = mapped(source.y, d.h, active->logical_h_);
    return {static_cast<int16_t>(d.x + x), static_cast<int16_t>(d.y + y),
            static_cast<int16_t>(mapped(source.x + source.w, d.w, active->logical_w_) - x),
            static_cast<int16_t>(mapped(source.y + source.h, d.h, active->logical_h_) - y)};
}

Rect ContentViewport::native_box(Rect source, bool centred) {
    if (!active || lcd::get_sink() == active->previous_) return source;
    const Rect m = mapped_rect(source), &d = active->destination_;
    const int x = std::clamp<int>(centred ? m.x + (m.w - source.w) / 2 : m.x, d.x, d.x + d.w - source.w);
    const int y = std::clamp<int>(m.y, d.y, d.y + d.h - source.h);
    return {static_cast<int16_t>(x), static_cast<int16_t>(y), source.w, source.h};
}

ContentViewport::ContentViewport(Rect destination, int16_t logical_w, int16_t logical_h)
    : destination_(destination), logical_w_(logical_w), logical_h_(logical_h) {
    static constexpr lcd::Sink sink{begin, pixels, fill, band};
    const lcd::Sink* cur_sink = lcd::get_sink();
    if (active && cur_sink == &sink &&
        active->destination_.x == destination.x && active->destination_.y == destination.y &&
        active->destination_.w == destination.w && active->destination_.h == destination.h &&
        active->logical_w_ == logical_w_ && active->logical_h_ == logical_h_) return;
    const bool identity = destination.x == 0 && destination.y == 0 &&
                          destination.w == logical_w_ && destination.h == logical_h_;
    if (!active && identity) return;
    owns_ = true;
    prev_active_ = active;
    saved_sink_ = cur_sink;
    previous_ = (active && cur_sink == &sink) ? active->previous_ : cur_sink;
    if (identity) {
        active = nullptr;
        lcd::set_sink(previous_);
    } else {
        active = this;
        lcd::set_sink(&sink);
    }
}

ContentViewport::~ContentViewport() {
    if (!owns_) return;
    active = prev_active_;
    lcd::set_sink(saved_sink_);
}

ContentViewport::Pause::Pause() : saved_(lcd::get_sink()) {
    if (active) lcd::set_sink(active->previous_);
}
ContentViewport::Pause::~Pause() { lcd::set_sink(saved_); }

bool ContentViewport::row_in_band() const {
    if (!has_band_) return true;
    const int y0 = destination_.y + mapped(y0_ + row_, destination_.h, logical_h_);
    const int y1 = destination_.y + mapped(y0_ + row_ + 1, destination_.h, logical_h_);
    return y1 > band_first_ && y0 <= band_last_;
}

void ContentViewport::begin(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    if (active->destination_.w == active->logical_w_ && active->destination_.h == active->logical_h_) {
        const lcd::Sink* saved = lcd::get_sink();
        lcd::set_sink(active->previous_);
        lcd::stream_begin(static_cast<uint16_t>(x0 + active->destination_.x),
                          static_cast<uint16_t>(y0 + active->destination_.y),
                          static_cast<uint16_t>(x1 + active->destination_.x),
                          static_cast<uint16_t>(y1 + active->destination_.y));
        lcd::set_sink(saved);
        return;
    }
    active->x0_ = x0;
    active->y0_ = y0;
    active->width_ = static_cast<uint16_t>(x1 - x0 + 1);
    active->column_ = active->row_ = 0;
    if (!active->previous_) active->has_band_ = lcd::pill_hold.rows(active->band_first_, active->band_last_);   // a restore pass
    else {
        active->has_band_ = active->previous_->band != nullptr;
        if (active->has_band_) active->previous_->band(&active->band_first_, &active->band_last_);
    }
}
void ContentViewport::pixels(const uint16_t* px, uint32_t count) {
    if (active->destination_.w == active->logical_w_ && active->destination_.h == active->logical_h_) {
        const lcd::Sink* saved = lcd::get_sink();
        lcd::set_sink(active->previous_);
        lcd::stream_pixels({px, count});
        lcd::set_sink(saved);
        return;
    }
    for (uint32_t i = 0; i < count; ++i) active->push(px[i]);
}
void ContentViewport::fill(uint16_t color, uint32_t count) {
    if (active->destination_.w == active->logical_w_ && active->destination_.h == active->logical_h_) {
        const lcd::Sink* saved = lcd::get_sink();
        lcd::set_sink(active->previous_);
        if (active->previous_ && active->previous_->fill) active->previous_->fill(color, count);
        else lcd::stream_fill(color, count);
        lcd::set_sink(saved);
        return;
    }
    if (active->has_band_) {
        while (count) {
            if (active->column_ == 0 && count >= active->width_ && !active->row_in_band()) {
                count -= active->width_;
                ++active->row_;
                continue;
            }
            active->push(color);
            --count;
        }
        return;
    }
    for (uint32_t i = 0; i < count; ++i) active->push(color);
}
void ContentViewport::push(uint16_t color) {
    if (has_band_ && !row_in_band()) {
        if (++column_ == width_) {
            column_ = 0;
            ++row_;
        }
        return;
    }
    const int x = x0_ + column_;
    const int start = mapped(x, destination_.w, logical_w_);
    const int end = mapped(x + 1, destination_.w, logical_w_);
    for (int i = start; i < end && i < 240; ++i) g_line[i] = color;
    if (++column_ == width_) {
        flush();
        column_ = 0;
        ++row_;
    }
}
void ContentViewport::flush() {
    const int x0 = mapped(x0_, destination_.w, logical_w_);
    const int x1 = std::min<int>(mapped(x0_ + width_, destination_.w, logical_w_), destination_.w);   // g_line holds no more
    int y0 = mapped(y0_ + row_, destination_.h, logical_h_);
    int y1 = mapped(y0_ + row_ + 1, destination_.h, logical_h_);
    if (has_band_) {
        const int b0 = static_cast<int>(band_first_) - destination_.y;
        const int b1 = static_cast<int>(band_last_) + 1 - destination_.y;
        if (b0 > y0) y0 = b0;
        if (b1 < y1) y1 = b1;
    }
    if (x1 <= x0 || y1 <= y0) return;
    const lcd::Sink* saved = lcd::get_sink();
    lcd::set_sink(previous_);
    for (int y = y0; y < y1; ++y) {
        lcd::stream_begin(static_cast<uint16_t>(destination_.x + x0),
                          static_cast<uint16_t>(destination_.y + y),
                          static_cast<uint16_t>(destination_.x + x1 - 1),
                          static_cast<uint16_t>(destination_.y + y));
        lcd::stream_pixels({g_line + x0, static_cast<size_t>(x1 - x0)});
        lcd::stream_end();
    }
    lcd::set_sink(saved);
}

}  // namespace k2
