// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Row fuzz: a kit::RowList repaints a row in place by its parts (RowMemo). Random rows go into random slots, the focus moves, and
// after every paint the panel must hold what a whole paint of the same list gives. Portrait and landscape (the rotations of a side
// share one map), the default and the dense look. The seed is fixed; K2_FUZZ_STEPS runs it longer, K2_FUZZ_SEED elsewhere.
#include "test_tier.hpp"
#include "test_util.h"
#include "fake_lcd.h"
#include "k2/ui/kit.hpp"
#include "k2/ui/ui_viewport.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace k2;

namespace {
uint32_t g_rng = 1;
unsigned pick(unsigned n) {   // 0..n-1
    g_rng = g_rng * 1664525u + 1013904223u;
    return (g_rng >> 12) % n;
}

struct Row {
    std::string text, tail, col2, note;
    kit::RowSpec s;
};
constexpr int kRows = 18;
struct Model {
    Row row[kRows];
    int n = kRows;
};

std::string words(unsigned max) {
    static const char kSet[] = "AWMgjpqy08.% -|_[";
    std::string s;
    for (unsigned i = pick(max + 1); i > 0; i--) s += kSet[pick(sizeof kSet - 1)];
    return s;
}

// What pages build: a marker or none, a name, one kind of tail, sometimes a second column, a note, a rule or a heading.
Row random_row(bool dense) {
    static const uint16_t kInks[] = {kText, kDim, kFaint, kCaution, kError, kOk};
    static const kit::Marker kMarks[] = {kit::Marker::Radio, kit::Marker::Box3, kit::Marker::Check, kit::Marker::Verdict, kit::Marker::Icon, kit::Marker::Level};
    Row r;
    r.s.marker = dense ? (pick(3) ? kit::Marker::Verdict : kit::Marker::None) : pick(8) ? kMarks[pick(6)] : kit::Marker::None;
    r.s.state = static_cast<uint8_t>(r.s.marker == kit::Marker::Verdict ? pick(kit::kVerdictCount) : pick(r.s.marker == kit::Marker::Radio || r.s.marker == kit::Marker::Check ? 2 : 3));
    static const Icon kIcons[] = {Icon::Full, Icon::Partial, Icon::Poor, Icon::Chip, Icon::Rotate};
    r.s.icon = kIcons[pick(5)];
    r.s.marker_color = pick(2) ? kInks[pick(6)] : 0;
    r.text = words(30);
    r.s.text_color = kInks[pick(6)];
    r.s.tail_color = kInks[pick(6)];
    switch (pick(7)) {
    case 0: r.s.chevron = true; break;
    case 1: if (!dense) r.tail = words(8) + "x", r.s.tail_edit = true; break;
    case 2: if (!dense) r.tail = words(6) + "x", r.s.tail_tint = kCautionT; break;
    case 3: r.tail = pick(2) ? "20V 3A" : "9V 27W"; r.s.tail_units = pick(2) != 0; break;
    case 4: r.s.tail_icons = !dense; r.s.tail_icon[0] = static_cast<uint8_t>(pick(9)); r.s.tail_icon[1] = static_cast<uint8_t>(pick(9)); break;
    case 5: r.tail = words(12); r.s.tail_yields = pick(2) != 0; break;
    default: break;
    }
    if (pick(4) == 0) r.col2 = words(dense ? 12 : 6);
    if (pick(3)) r.note = words(28);
    r.s.section_before = pick(8) == 0;
    r.s.head = !dense && pick(12) == 0;
    if (dense && r.s.section_before) r.note.clear();   // a heading of a dense list never has the focus
    r.s.data = true;   // random words: fitted and counted, not a gate failure
    return r;
}

void row_fn(void *ctx, int i, bool focused, kit::RowSpec &out) {
    const Row &r = static_cast<Model *>(ctx)->row[i];
    out = r.s;
    out.text = r.text;
    out.tail = r.tail;
    out.col2 = r.col2;
    if (focused) out.note = r.note;
}

std::string look(const Row &r) {
    char b[200];
    std::snprintf(b, sizeof b, "mark %d.%d text %zu tail %zu%s%s%s%s%s%s col2 %zu note %zu%s%s", int(r.s.marker), int(r.s.state), r.text.size(), r.tail.size(),
                  r.s.chevron ? " chevron" : "", r.s.tail_edit ? " edit" : "", r.s.tail_tint ? " pill" : "", r.s.tail_units ? " units" : "",
                  r.s.tail_icons ? " icons" : "", r.s.tail_yields ? " yields" : "", r.col2.size(), r.note.size(), r.s.section_before ? " rule" : "", r.s.head ? " head" : "");
    return b;
}

uint16_t g_live[LCD_WIDTH * LCD_HEIGHT];

int run(bool wide, bool dense, int16_t pitch, int steps) {
    static Model m;
    m = Model{};
    for (Row &r : m.row) r = random_row(dense);
    const Surface c = wide ? Surface{0, 0, 208, 240} : Surface{16, 0, 208, 240};
    int bad = 0;
    kit::RowList l;
    const auto drawn = [&](kit::RowList &on) {
        if (!wide) { on.draw(0); return; }
        ContentViewport viewport({0, 16, 240, 208}, 208, 240);
        on.draw(0);
    };
    std::fill(std::begin(g_panel), std::end(g_panel), kBg);
    if (dense) l.init_dense(c, kit::kBodyY, row_fn, &m, pitch, 100);
    else l.init(c, kit::kBodyY, row_fn, &m);
    l.set_count(m.n);
    drawn(l);
    for (int i = 0; i < steps; i++) {
        const int at = pick(4) ? l.state().offset + static_cast<int>(pick(static_cast<unsigned>(l.visible()))) : static_cast<int>(pick(kRows));
        const int slot = std::min(at, m.n - 1);
        const Row was = m.row[slot];
        unsigned what = pick(16);
        if (what == 0) l.select(static_cast<int>(pick(static_cast<unsigned>(m.n))) - (pick(6) == 0));
        else if (what == 1) l.set_count(m.n = 1 + static_cast<int>(pick(kRows)));
        else if (what < 6) m.row[slot].text = words(30);
        else if (what < 8) m.row[slot].s.tail_units ^= true;
        else m.row[slot] = random_row(dense);
        if (l.selected() >= m.n) l.select(m.n - 1);
        drawn(l);
        std::memcpy(g_live, g_panel, sizeof g_live);
        kit::RowList whole = l;
        whole.invalidate();
        std::fill(std::begin(g_panel), std::end(g_panel), kBg);
        drawn(whole);
        int x0 = 240, y0 = 240, x1 = -1, y1 = -1, n = 0;
        for (int y = 0; y < LCD_HEIGHT; y++)
            for (int x = 0; x < LCD_WIDTH; x++)
                if (g_live[y * LCD_WIDTH + x] != g_panel[y * LCD_WIDTH + x]) { n++; x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
        if (n && ++bad <= 6)
            std::printf("%s %s pitch %d step %d (%u): %d px differ in x%d..%d y%d..%d, row %d (slot %d, focus %d)\n  was %s\n  now %s\n", wide ? "landscape" : "portrait",
                        dense ? "dense" : "default", pitch, i, what, n, x0, x1, y0, y1, slot, slot - l.state().offset, l.selected() - l.state().offset, look(was).c_str(), look(m.row[slot]).c_str());
    }
    std::printf("%s %s pitch %d: %d of %d steps differ\n", wide ? "landscape" : "portrait", dense ? "dense" : "default", pitch, bad, steps);
    return bad;
}
}  // namespace

int main() {
    const char *seed = std::getenv("K2_FUZZ_SEED"), *n = std::getenv("K2_FUZZ_STEPS");
    if (seed) g_rng = static_cast<uint32_t>(std::strtoul(seed, nullptr, 0));
    const int steps = n ? std::atoi(n) : full_gate() ? 1000 : 250;
    trunc::Pause pause;   // random words are cut
    for (const bool wide : {false, true}) {
        CHECK_EQ(run(wide, false, kit::kRowH, steps), 0);
        CHECK_EQ(run(wide, true, kit::kDenseRowH, steps), 0);
    }
    return test_report("test_ui_row_fuzz");
}
