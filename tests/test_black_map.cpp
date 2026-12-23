// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The driver's black-over-black filter (include/k2/drivers/black_map.hpp): a panel fed through it shows what one fed directly shows,
// for random windows cut into random runs, and the wire is spared where that is worth a window.
#include "k2/drivers/black_map.hpp"
#include "test_util.h"
#include <cstring>
#include <random>
#include <vector>

using namespace k2::lcd;

namespace {

struct Panel {
    std::uint16_t at[240][240]{};
    unsigned x0 = 0, y0 = 0, x1 = 0, y1 = 0, cx = 0, cy = 0;
    unsigned long px = 0, windows = 0;
    bool pending = false;
    void window(std::uint16_t a, std::uint16_t b, std::uint16_t c, std::uint16_t d) { x0 = cx = a; y0 = cy = b; x1 = c; y1 = d; pending = true; }
    void one(std::uint16_t v) {
        at[cy][cx] = v;
        if (++cx > x1) { cx = x0; if (++cy > y1) cy = y0; }
    }
    void run(std::uint32_t n) { px += n; if (pending) { pending = false; ++windows; } }
    void pixels(const std::uint16_t* p, std::uint32_t n) { run(n); while (n--) one(*p++); }
    void fill(std::uint16_t c, std::uint32_t n) { run(n); while (n--) one(c); }
};

struct Rig {
    Panel want, got;
    BlackSkip skip;
    void begin(unsigned x0, unsigned y0, unsigned x1, unsigned y1) {
        const auto u = [](unsigned v) { return static_cast<std::uint16_t>(v); };
        want.window(u(x0), u(y0), u(x1), u(y1));
        skip.begin(got, u(x0), u(y0), u(x1), u(y1));
    }
    void px(const std::vector<std::uint16_t>& p) { want.pixels(p.data(), std::uint32_t(p.size())); skip.put(got, p.data(), 0, std::uint32_t(p.size())); }
    void fill(std::uint16_t c, std::uint32_t n) { want.fill(c, n); skip.put(got, nullptr, c, n); }
    void rect(unsigned x, unsigned y, unsigned w, unsigned h, std::uint16_t c) { begin(x, y, x + w - 1, y + h - 1); fill(c, w * h); }
    bool same() const { return std::memcmp(want.at, got.at, sizeof want.at) == 0; }
};

void cells() {
    CHECK_EQ(BlackMap::touched(0, 239), 0x7FFFu);
    CHECK_EQ(BlackMap::touched(15, 16), 3u);
    CHECK_EQ(BlackMap::covered(0, 239), 0x7FFFu);
    CHECK_EQ(BlackMap::covered(1, 31), 2u);
    CHECK_EQ(BlackMap::covered(1, 14), 0u);
    CHECK_EQ(BlackMap::covered(16, 31), 2u);
}

void what_it_spares() {
    static Rig r;
    r.rect(0, 0, 240, 240, 0);                  // nothing is known at the start: all of it goes out
    CHECK_EQ(r.got.px, 57600ul);
    r.rect(0, 0, 240, 240, 0);                  // black over black: not even a window
    CHECK_EQ(r.got.px, 57600ul);
    CHECK_EQ(r.got.windows, 1ul);
    r.rect(100, 50, 8, 10, 0xFFFF);
    const unsigned long px = r.got.px;
    r.rect(0, 0, 240, 240, 0);                  // only the cell with ink, on its rows
    CHECK_EQ(r.got.px - px, 160ul);
    CHECK_COND(r.same());
    // rows of a text line: only the cell with ink, in a window of its own per row
    std::vector<std::uint16_t> blank(80, 0), ink(80, 0);
    ink[40] = 0x1234;
    const unsigned long at = r.got.px, win = r.got.windows;
    r.begin(16, 100, 95, 104);
    r.px(blank); r.px(ink); r.px(blank); r.px(ink); r.px(blank);
    CHECK_EQ(r.got.px - at, 32ul);
    CHECK_EQ(r.got.windows - win, 2ul);
    CHECK_COND(r.same());
    r.skip.forget();                            // a rotation, a wake, a lost frame
    const unsigned long all = r.got.px;
    r.rect(0, 0, 240, 240, 0);
    CHECK_EQ(r.got.px - all, 57600ul);
    // a glitch on the panel: black is sent again row by row as the map ages, the whole of it within 5 minutes
    r.skip.heal(1000);
    const unsigned long fresh = r.got.px;
    r.rect(0, 0, 240, 240, 0);
    CHECK_EQ(r.got.px - fresh, 0ul);
    r.skip.heal(1250); r.skip.heal(1300);
    r.rect(0, 0, 240, 240, 0);
    CHECK_EQ(r.got.px - fresh, 240ul);
    for (unsigned i = 2; i <= 241; i++) r.skip.heal(1250 * i);
    r.rect(0, 0, 240, 240, 0);
    CHECK_EQ(r.got.px - fresh, 240ul + 57600ul);
    CHECK_COND(r.same());
}

// A graph over an old page: columns of 1 to 3 px, black but for one of them. Their cells are black afterwards, so the next page's
// clear sends the ink alone.
void black_in_pieces() {
    static Rig r;
    std::mt19937 rng(3);
    r.rect(0, 0, 240, 240, 0xF800);
    for (int round = 0; round < 200; ++round) {
        const unsigned y = 3 + rng() % 60, h = 1 + rng() % 40, x1 = 16 * (2 + rng() % 13);
        const unsigned ink_x = rng() % 4 ? x1 : 16 + rng() % (x1 - 16);
        for (unsigned x = 16 - 16 * (rng() % 2); x < x1;) {
            const unsigned w = std::min(1 + static_cast<unsigned>(rng() % 3), x1 - x);
            std::vector<std::uint16_t> p(w * h, 0);
            if (ink_x >= x && ink_x < x + w) p[(h / 2) * w] = 0xFFFF;
            r.begin(x, y, x + w - 1, y + h - 1);
            r.px(p);
            x += w;
        }
        CHECK_COND(r.same());
        const unsigned long at = r.got.px;
        r.rect(16, y, x1 - 16, h, 0);
        CHECK_COND(r.got.px - at <= (ink_x < x1 ? 32ul : 0ul));   // two cells when the column with the ink crosses their border
        CHECK_COND(r.same());
        r.rect(rng() % 200, y, 20, 5, static_cast<std::uint16_t>(rng()));
    }
}

// Half a cell of black, ink over the whole of it, then the other half: that cell is not black.
void ink_between_the_pieces() {
    static Rig r;
    r.rect(0, 0, 32, 4, 0xF800);
    r.rect(0, 0, 9, 4, 0);
    r.rect(0, 0, 32, 4, 0x07E0);
    r.rect(9, 0, 7, 4, 0);
    r.rect(0, 0, 32, 4, 0);
    CHECK_COND(r.same());
}

void random_streams() {
    static Rig r;
    std::mt19937 rng(20261223);
    const auto pick = [&](unsigned lo, unsigned hi) { return lo + rng() % (hi - lo + 1); };
    std::memset(r.want.at, 0x5A, sizeof r.want.at);   // not known, and not black
    std::memset(r.got.at, 0x5A, sizeof r.got.at);
    int bad = 0;
    for (int i = 0; i < 20000; i++) {
        const unsigned w = pick(0, 3) ? pick(1, 40) : pick(1, 240), h = pick(1, 30);
        const unsigned x = pick(0, 240 - w), y = pick(0, 240 - h);
        const unsigned n = pick(0, 9) == 0 ? pick(0, w * h) : w * h;   // now and then a window left short
        r.begin(x, y, x + w - 1, y + h - 1);
        const unsigned style = pick(0, 5);
        for (unsigned done = 0; done < n;) {
            const unsigned k = style == 0 ? n : std::min<unsigned>(n - done, style < 3 ? w : pick(1, 90));
            if (style == 0 || pick(0, 3) == 0) {
                r.fill(pick(0, 2) ? 0 : 0xF800, k);
            } else {
                std::vector<std::uint16_t> p(k, 0);
                if (pick(0, 1)) p[pick(0, k - 1)] = static_cast<std::uint16_t>(pick(1, 0xFFFF));
                r.px(p);
            }
            done += k;
        }
        if (!r.same()) { ++bad; break; }
    }
    CHECK_EQ(bad, 0);
    CHECK_COND(r.got.px < r.want.px);
}

}  // namespace

int main() {
    cells();
    what_it_spares();
    black_in_pieces();
    ink_between_the_pieces();
    random_streams();
    return test_report("test_black_map");
}
