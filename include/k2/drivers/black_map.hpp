// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Which parts of the panel are known to be black, and a pixel stream that leaves black over black off the wire. The panel has no
// read-back, but every pixel it shows came through lcd.cpp, so one bit per 16 px of a row (480 B) is enough to know that a page's
// black ground lands on black. Most of a page switch is that: 9000 to 30000 of its 57600 px, at 0.53 us each.
//
// The map errs one way only. A bit is set when a run covered all 16 px with black, and cleared by any ink in them; an unknown
// panel (boot, a rotation, a wake, a lost SPI frame) is forget(). Pure logic over a Wire: lcd.cpp puts it on SPI3, the host tests
// (tests/fake_lcd.cpp) hold every stream against what was asked for.
#pragma once
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

namespace k2::lcd {

class BlackMap {
public:
    static constexpr unsigned kRows = 240, kCellPx = 16;
    // The cells x0..x1 touch, and the ones it covers whole.
    static constexpr std::uint32_t touched(unsigned x0, unsigned x1) { return ((2u << (x1 / kCellPx)) - 1) & ~((1u << (x0 / kCellPx)) - 1); }
    static constexpr std::uint32_t covered(unsigned x0, unsigned x1) {
        const unsigned a = (x0 + kCellPx - 1) / kCellPx, b = (x1 + 1) / kCellPx;   // [a, b)
        return a < b ? ((1u << b) - 1) & ~((1u << a) - 1) : 0;
    }
    std::uint32_t row(unsigned y) const { return y < kRows ? row_[y] : 0; }
    void set(unsigned y, std::uint32_t black, std::uint32_t ink) {
        if (y < kRows) row_[y] = static_cast<std::uint16_t>((row_[y] | black) & ~ink);
    }
    void forget() { std::fill(std::begin(row_), std::end(row_), std::uint16_t{0}); }
    void forget_row(unsigned y) { if (y < kRows) row_[y] = 0; }

private:
    std::uint16_t row_[kRows]{};   // bit c: pixels 16c..16c+15 of the row are black; zero = not known
};

// One window's pixels in the order they come, sent without the black that is there already. Wire has window(x0, y0, x1, y1),
// pixels(const uint16_t*, n) and fill(color, n); a window() with nothing after it costs nothing.
class BlackSkip {
public:
    // A new window costs about as much as this many pixels, with the overlap of the DMA lost: a shorter gap is sent.
    static constexpr std::uint32_t kMinSkipPx = 64;

    void forget() { map_.forget(); }
    // One row every kHealMs, so black that a glitch on the wire or the panel spoiled is sent again by a repaint within 5 minutes.
    static constexpr std::uint32_t kHealMs = 1250;
    void heal(std::uint32_t now_ms) {
        if (now_ms - heal_ms_ < kHealMs) return;
        heal_ms_ = now_ms;
        map_.forget_row(heal_row_);
        heal_row_ = heal_row_ + 1u < BlackMap::kRows ? heal_row_ + 1u : 0;
    }
    const BlackMap& map() const { return map_; }

    template <class Wire> void begin(Wire& wire, std::uint16_t x0, std::uint16_t y0, std::uint16_t x1, std::uint16_t y1) {
        x0_ = x0; y0_ = y0; x1_ = x1; y1_ = y1;
        w_ = x1 - x0 + 1u;
        col_ = row_ = 0;
        at_ = wire_ = 0;
        open_ = false;
        wire.window(x0, y0, x1, y1);
    }

    // px = nullptr: n pixels of one color.
    template <class Wire> void put(Wire& wire, const std::uint16_t* px, std::uint16_t color, std::uint32_t n) {
        if (!px && color == 0 && at_ == 0 && n == w_ * (y1_ - y0_ + 1u)) return clear(wire);
        if (px && w_ < BlackMap::kCellPx && col_ == 0 && n % w_ == 0 && y1_ < BlackMap::kRows) return columns(wire, px, n / w_);
        std::uint32_t run = 0, run_at = at_, run_col = col_;   // the pixels to send that wait for the end of their run
        const std::uint16_t* run_px = px;
        while (n) {
            const std::uint32_t seg = std::min(n, w_ - col_);
            const unsigned y = y0_ + row_;
            const unsigned a = x0_ + col_, b = a + seg - 1;
            const std::uint32_t t = BlackMap::touched(a, b);
            const std::uint32_t ink = px ? ink_cells(px, a, b) : color ? t : 0;
            if (ink == 0 && (map_.row(y) & t) == t) {
                if (run) send(wire, run_px, color, run, run_at, run_col);
                run = 0;
            } else {
                map_.set(y, BlackMap::covered(a, b), ink);
                if (run == 0) { run_at = at_; run_col = col_; run_px = px; }
                run += seg;
            }
            at_ += seg;
            n -= seg;
            if (px) px += seg;
            col_ += seg;
            if (col_ == w_) { col_ = 0; ++row_; }
        }
        if (run) send(wire, run_px, color, run, run_at, run_col);
    }

private:
    static constexpr std::uint16_t kBlackPx[32]{};
    // The cells of x a..b with a pixel that is not black.
    static std::uint32_t ink_cells(const std::uint16_t* px, unsigned a, unsigned b) {
        std::uint32_t ink = 0;
        while (a <= b) {
            const unsigned cell = a / BlackMap::kCellPx;
            unsigned n = std::min(b, cell * BlackMap::kCellPx + BlackMap::kCellPx - 1) - a + 1;
            a += n;
            std::uint32_t any = 0;
            for (; n >= 4; n -= 4, px += 4) {
                std::uint32_t two[2];
                std::memcpy(two, px, sizeof two);
                any |= two[0] | two[1];
            }
            for (; n; --n) any |= *px++;
            if (any) ink |= 1u << cell;
        }
        return ink;
    }

    // Whole rows of a window narrower than a cell (a graph's column, often 1 or 2 px wide): only the black rows at both ends of the
    // run are left out.
    template <class Wire> void columns(Wire& wire, const std::uint16_t* px, std::uint32_t rows) {
        const std::uint32_t t = BlackMap::touched(x0_, x1_), w = w_;
        const unsigned y0 = y0_ + row_;
        const auto black = [&](std::uint32_t r) {
            std::uint32_t any = 0;
            for (std::uint32_t i = r * w; i < (r + 1) * w; ++i) any |= px[i];
            return any == 0;
        };
        const auto blank = [&](std::uint32_t r) { return (~map_.row(y0 + r) & t) == 0 && black(r); };
        std::uint32_t a = 0, b = rows;
        while (a < b && blank(a)) ++a;
        while (b > a && blank(b - 1)) --b;
        for (std::uint32_t r = a; r < b; ++r)
            if (!black(r)) map_.set(y0 + r, 0, t);
        if (a < b) send(wire, px + a * w, 0, (b - a) * w, at_ + a * w, 0);
        row_ += rows;
        at_ += rows * w;
    }

    // Whole rows left out before the run move the window down; what is left out of the run's own row goes out as black.
    template <class Wire> void send(Wire& wire, const std::uint16_t* px, std::uint16_t color, std::uint32_t n, std::uint32_t at, std::uint32_t col) {
        const std::uint32_t row_at = at - col;
        if (row_at > wire_ && (!open_ || row_at - wire_ >= kMinSkipPx)) {
            wire.window(x0_, static_cast<std::uint16_t>(y0_ + row_at / w_), x1_, y1_);
            wire_ = row_at;
        }
        for (std::uint32_t gap = at - wire_; gap;) {   // as pixels: a fill would break up the batch of short runs
            const std::uint32_t k = std::min<std::uint32_t>(gap, std::size(kBlackPx));
            wire.pixels(kBlackPx, k);
            gap -= k;
        }
        if (px) wire.pixels(px, n);
        else wire.fill(color, n);
        wire_ = at + n;
        open_ = true;
    }

    // The window is one black rectangle: only the boxes that may hold ink.
    template <class Wire> void clear(Wire& wire) {
        const std::uint32_t t = BlackMap::touched(x0_, x1_), c = BlackMap::covered(x0_, x1_);
        constexpr unsigned kJoinRows = 2;   // clean rows between two boxes that are cheaper to send than a window
        std::uint32_t cells = 0;
        unsigned from = 0, last = 0;
        const auto box = [&] {
            const unsigned lo = static_cast<unsigned>(std::countr_zero(cells)), hi = 31u - static_cast<unsigned>(std::countl_zero(cells));
            const unsigned a = std::max<unsigned>(x0_, lo * BlackMap::kCellPx), b = std::min<unsigned>(x1_, hi * BlackMap::kCellPx + BlackMap::kCellPx - 1);
            wire.window(static_cast<std::uint16_t>(a), static_cast<std::uint16_t>(from), static_cast<std::uint16_t>(b), static_cast<std::uint16_t>(last));
            wire.fill(0, (b - a + 1) * (last - from + 1));
        };
        for (unsigned y = y0_; y <= y1_; ++y) {
            const std::uint32_t dirty = t & ~map_.row(y);
            if (!dirty) continue;
            if (cells && y - last > kJoinRows + 1) { box(); cells = 0; }
            if (!cells) from = y;
            cells |= dirty;
            last = y;
            map_.set(y, c, 0);
        }
        if (cells) box();
    }

    BlackMap map_;
    std::uint32_t heal_ms_ = 0, heal_row_ = 0;
    std::uint16_t x0_ = 0, y0_ = 0, x1_ = 0, y1_ = 0;
    std::uint32_t w_ = 1, col_ = 0, row_ = 0;
    std::uint32_t at_ = 0, wire_ = 0;   // pixels of the window asked for, and where the wire stands
    bool open_ = false;                 // the window took pixels already
};

}  // namespace k2::lcd
