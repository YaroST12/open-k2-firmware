// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The pixel queue in front of the LCD's DMA (include/k2/drivers/wire_queue.hpp): a panel behind it shows what one written directly
// shows, whatever the wire's speed; the caller goes on while the wire works; and it never gets further ahead than kLead.
#include "k2/drivers/wire_queue.hpp"
#include "test_util.h"
#include <cstring>
#include <random>
#include <vector>

using namespace k2::lcd;

namespace {

struct Panel {
    std::uint16_t at[240][240]{};
    unsigned x0 = 0, y0 = 0, x1 = 0, y1 = 0, cx = 0, cy = 0;
    void window(unsigned a, unsigned b, unsigned c, unsigned d) { x0 = cx = a; y0 = cy = b; x1 = c; y1 = d; }
    void one(std::uint16_t v) {
        at[cy][cx] = v;
        if (++cx > x1) { cx = x0; if (++cy > y1) cy = y0; }
    }
};

// A transfer takes some looks to finish, and reads its source as it goes, as DMA does.
struct Hw {
    Panel panel;
    const std::uint16_t* src = nullptr;
    std::uint32_t left = 0, step = 100000, idles = 0, starts = 0, windows = 0;
    bool inc = false, overlap = false;
    void run(std::uint32_t k) {
        for (k = std::min(k, left); k; --k, --left) { panel.one(*src); if (inc) ++src; }
    }
    bool done() { run(step); return left == 0; }
    void window(unsigned a, unsigned b, unsigned c, unsigned d) { overlap |= left != 0; ++windows; panel.window(a, b, c, d); }
    void start(const std::uint16_t* p, std::uint32_t n, bool i) { overlap |= left != 0; ++starts; src = p; left = n; inc = i; }
    void idle() { ++idles; run(7); }
};

void same_picture() {
    std::mt19937 rng(7);
    const auto r = [&](unsigned n) { return static_cast<unsigned>(rng() % n); };
    static Panel want;
    static Hw hw;
    static WireQueue q;
    for (int t = 0; t < 4000; ++t) {
        hw.step = r(4) == 0 ? 100000 : r(60);
        const unsigned x0 = r(240), y0 = r(240), w = 1 + r(std::min(240 - x0, r(3) ? 20u : 240u)), h = 1 + r(std::min(240 - y0, 40u));
        want.window(x0, y0, x0 + w - 1, y0 + h - 1);
        q.window(static_cast<std::uint16_t>(x0), static_cast<std::uint16_t>(y0), static_cast<std::uint16_t>(x0 + w - 1),
                 static_cast<std::uint16_t>(y0 + h - 1));
        if (r(20) == 0) continue;   // an empty window
        for (unsigned left = w * h; left;) {
            const unsigned n = 1 + r(r(3) ? std::min(left, 50u) : left);
            left -= n;
            if (r(2)) {
                const auto c = static_cast<std::uint16_t>(rng());
                for (unsigned i = 0; i < n; ++i) want.one(c);
                q.fill(hw, c, n);
            } else {
                std::vector<std::uint16_t> px(n);
                for (auto& p : px) want.one(p = static_cast<std::uint16_t>(rng()));
                q.pixels(hw, px.data(), n);   // px dies here: the queue keeps its own copy
            }
        }
        if (r(3) == 0) q.seal(hw);
        if (r(50) == 0) {
            q.drain(hw);
            CHECK_COND(q.empty());
            CHECK_EQ(hw.left, 0u);
            CHECK_COND(std::memcmp(want.at, hw.panel.at, sizeof want.at) == 0);
        }
    }
    q.drain(hw);
    CHECK_COND(std::memcmp(want.at, hw.panel.at, sizeof want.at) == 0);
    CHECK_COND(!hw.overlap);
}

void the_caller_goes_on() {
    static Hw hw;
    static WireQueue q;
    hw.step = 0;   // a wire that never ends by itself
    const std::uint16_t px[40]{};
    for (unsigned i = 0; i < 16; ++i) {   // sixteen short windows, as text fields are
        q.window(0, static_cast<std::uint16_t>(i), 39, static_cast<std::uint16_t>(i));
        q.pixels(hw, px, 40);
        q.seal(hw);
    }
    CHECK_EQ(hw.idles, 0u);
    CHECK_EQ(hw.starts, 1u);
    // Two long fills are more than the lead: the caller waits until what is ahead fits it.
    q.window(0, 0, 239, 239);
    q.fill(hw, 1, 57600);
    CHECK_COND(hw.idles > 0);
    CHECK_COND(hw.idles * 7 + WireQueue::kLead + 7 >= 57600 + 640);
    q.drain(hw);
    CHECK_COND(!hw.overlap);
}

void short_runs_travel_together() {
    static Hw hw;
    static WireQueue q;
    const std::uint16_t px[8]{};
    q.window(0, 0, 9, 9);
    for (unsigned i = 0; i < 10; ++i) { q.pixels(hw, px, 8); q.fill(hw, 5, 2); }
    CHECK_EQ(hw.starts, 0u);
    CHECK_COND(!q.empty());
    q.seal(hw);
    CHECK_EQ(hw.starts, 1u);
    CHECK_EQ(hw.left, 100u);
    q.drain(hw);
    CHECK_EQ(hw.windows, 1u);
    CHECK_EQ(hw.panel.at[3][9], 5);
    q.window(3, 3, 4, 4);   // nothing after it: never on the wire
    q.drain(hw);
    CHECK_EQ(hw.windows, 1u);
}

}  // namespace

int main() {
    same_picture();
    the_caller_goes_on();
    short_runs_travel_together();
    return test_report("test_wire_queue");
}
