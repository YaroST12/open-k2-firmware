// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the UI component kit (include/k2/ui/kit.hpp): the pure style tables, the progress rule, RowList (geometry,
// the opening focus row, caches, thumb, lane), VerdictCell, AlertBand, ActionCell, ProgressBar, KvTable and InfoBlock.
#include "test_util.h"
#include "fake_lcd.h"
#include "k2/ui/kit.hpp"
#include "k2/drivers/pill_hold.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/ui_viewport.hpp"
#include <algorithm>
#include <string>
#include <vector>

using namespace k2;

namespace {
constexpr uint16_t kBase = 0x1234;   // the unpainted panel colour: anything the kit writes differs from it
const Surface kSurf{0, 0, 224, 240};

std::vector<uint16_t> snap() { return std::vector<uint16_t>(g_panel, g_panel + 240 * 240); }
int changed_in(const std::vector<uint16_t> &a, const std::vector<uint16_t> &b, int ya, int yb) {
    int n = 0;
    for (int y = ya; y < yb; y++)
        for (int x = 0; x < 240; x++) n += a[y * 240 + x] != b[y * 240 + x];
    return n;
}
uint16_t px(int x, int y) { return g_panel[y * 240 + x]; }
int ink_in(int xa, int xb, int ya, int yb, uint16_t bg) {   // pixels differing from `bg` in the box
    int n = 0;
    for (int y = ya; y < yb; y++)
        for (int x = xa; x < xb; x++) n += px(x, y) != bg;
    return n;
}
// The Running outline in rows y0..y1 (grid area x61..223): its pixel count when the kFocus pixels there form exactly one
// kRunFrame px rim (count == run_mark_px of their bounding box, the box's corners and mid-edges lit, its inside not), 0 when
// there are none, -1 for anything else (two rims, a dot, a stray pixel).
int one_rim(int y0, int y1) {
    int n = 0, l = 240, r = -1, t = 240, b = -1;
    for (int y = y0; y < y1; y++)
        for (int x = kit::kResultLabelW + 1; x < 224; x++)
            if (px(x, y) == kFocus) { n++; l = std::min(l, x); r = std::max(r, x); t = std::min(t, y); b = std::max(b, y); }
    if (n == 0) return 0;
    const int w = r - l + 1, h = b - t + 1;
    if (n != kit::run_mark_px(w, h)) return -1;
    const int f = kit::kRunFrame;
    if (px(l, t) != kFocus || px(r, b) != kFocus || px(l + w / 2, t + f - 1) != kFocus || px(l + f - 1, t + h / 2) != kFocus) return -1;
    if (w > 2 * f && h > 2 * f && px(l + f, t + f) == kFocus) return -1;
    return n;
}

struct Model {
    std::string text[12], tail[12], note[12];
    int n = 0;
    kit::Marker marker = kit::Marker::Radio;
    int on = -1;      // the picked row (radio / check)
    bool notes = true;
    uint16_t ink = 0;  // a row's text and tail colour (0 = the default)
};
void fill_model(Model &m, int n) {
    m.n = n;
    for (int i = 0; i < n; i++) {
        m.text[i] = "Row " + std::to_string(i);
        m.tail[i] = std::to_string(i * 3);
        m.note[i] = m.notes ? "note " + std::to_string(i) : "";
    }
}
void row_fn(void *ctx, int i, bool focused, kit::RowSpec &out) {
    auto *m = static_cast<Model *>(ctx);
    out.marker = m->marker;
    out.state = static_cast<uint8_t>(i == m->on);
    out.text = m->text[i];
    out.tail = m->tail[i];
    if (m->ink) out.text_color = out.tail_color = m->ink;
    out.note = focused ? std::string_view(m->note[i]) : std::string_view();
}
}  // namespace

static void test_tables() {
    using kit::Verdict;
    CHECK_EQ(kit::kWindowRows, 8);
    CHECK_EQ(kit::kBodyY + kit::kWindowRows * kit::kRowH + kit::kFocusExtra <= kFooterY, 1);
    // pass: green tint + green ink; fail: solid red + black ink; running: the pending look (no fill, faint ink) + a kFocus dot
    CHECK_EQ(kit::verdict_style(Verdict::Pass).fill, kOkT);
    CHECK_EQ(kit::verdict_style(Verdict::Pass).ink, kOk);
    CHECK_EQ(kit::verdict_style(Verdict::Fail).fill, kError);
    CHECK_EQ(kit::verdict_style(Verdict::Fail).ink, kBg);
    CHECK_EQ(kit::verdict_style(Verdict::Running).marked, 1);
    CHECK_EQ(kit::verdict_style(Verdict::Running).mark, kFocus);
    CHECK_EQ(kit::verdict_style(Verdict::Running).filled, 0);
    CHECK_EQ(kit::verdict_style(Verdict::Running).ink, kit::verdict_style(Verdict::Pending).ink);
    for (Verdict o : {Verdict::Pass, Verdict::Fail, Verdict::Partial, Verdict::Skip, Verdict::None, Verdict::Pending, Verdict::Stopped})
        CHECK_EQ(kit::verdict_style(o).marked, 0);       // only the cell under test has the outline: the shape cue is its own
    // partial: amber tint + amber ink (never the red of a fail, never the green of a pass)
    CHECK_EQ(kit::verdict_style(Verdict::Partial).fill, kCautionT);
    CHECK_EQ(kit::verdict_style(Verdict::Partial).ink, kCaution);
    CHECK_EQ(kit::verdict_style(Verdict::Partial).filled, 1);
    CHECK_EQ(kit::verdict_style(Verdict::Partial).marked, 0);
    // none, skip and stopped never get a fill and never go red; pending is fainter than they are
    for (Verdict v : {Verdict::None, Verdict::Skip, Verdict::Stopped}) {
        CHECK_EQ(kit::verdict_style(v).filled, 0);
        CHECK_EQ(kit::verdict_style(v).ink, kDim);
    }
    CHECK_EQ(kit::verdict_style(Verdict::Pending).ink, kFaint);
    CHECK_EQ(kit::verdict_style(Verdict::Pending).filled, 0);
    CHECK_EQ(kit::row_text_y(26, 16), 6);
}

static void test_progress_rule() {
    lcd::fill(kBase);
    kit::draw_progress_rule(kSurf, 2);
    for (int row : {20, 21}) {
        CHECK_EQ(px(0, row), kFocus);
        CHECK_EQ(px(73, row), kFocus);
        CHECK_EQ(px(75, row), kFocus);
        CHECK_EQ(px(148, row), kFocus);
        CHECK_EQ(px(150, row), kRule);
        CHECK_EQ(px(223, row), kRule);
        CHECK_EQ(px(74, row), kBase);   // the gap between segments is not touched
    }
    CHECK_EQ(px(100, 19), kBase);
    CHECK_EQ(px(100, 22), kBase);
    lcd::fill(kBase);
    kit::draw_progress_rule(kSurf, 3);
    CHECK_EQ(px(223, 20), kFocus);
    lcd::fill(kBase);
    kit::draw_top_bar(kSurf, "Tests", 1, "PAS");
    CHECK_EQ(px(10, 21), kFocus);
    CHECK_EQ(px(100, 21), kRule);
    CHECK_EQ(px(2, 2), kBar);
    // A two-step wizard: two segments over the same 224 px, 0..110 and 112..223, the gap at 111.
    lcd::fill(kBase);
    kit::draw_progress_rule(kSurf, 1, 2);
    for (int row : {20, 21}) {
        CHECK_EQ(px(0, row), kFocus);
        CHECK_EQ(px(110, row), kFocus);
        CHECK_EQ(px(111, row), kBase);
        CHECK_EQ(px(112, row), kRule);
        CHECK_EQ(px(223, row), kRule);
    }
    lcd::fill(kBase);
    kit::draw_top_bar(kSurf, "Review", 2, "PAS", false, 2);
    CHECK_EQ(px(10, 21), kFocus);
    CHECK_EQ(px(200, 21), kFocus);
    CHECK_EQ(px(111, 21), kBase);
}

static void test_row_list_geometry() {
    Model m; fill_model(m, 5);
    lcd::fill(kBase);
    kit::RowList l;
    l.init(kSurf, kit::kBodyY, row_fn, &m);
    l.set_count(m.n); l.select(2); l.draw(1);
    CHECK_EQ(l.visible(), 8);
    const int y2 = kit::kBodyY + 2 * 26;                // row 2 top
    CHECK_EQ(px(1, y2 + 3), kFocus);                    // the cyan bar at x0..2
    CHECK_EQ(px(2, y2 + 39), kFocus);                   // runs the whole 40 px (hairline excluded)
    CHECK_EQ(px(150, y2 + 39), kFocusT);                // the open row is one tinted block
    CHECK_EQ(px(150, y2 + 1), kFocusT);
    CHECK_EQ(px(150, y2), kBg);                         // Fieldbook: no hairlines, the row's top line is the ground
    CHECK_EQ(px(100, y2 + 40), kBg);                    // row 3 starts 40 px below row 2: the rows below shifted by 14
    CHECK_EQ(px(1, y2 + 40 + 3) != kFocus, 1);
    CHECK_EQ(px(100, kit::kBodyY + 26), kBg);           // rows above keep the 26 px pitch
    CHECK_EQ(ink_in(28, 120, y2 + 24, y2 + 36, kFocusT) > 0, 1);   // the 12 px note
    CHECK_EQ(ink_in(28, 120, kit::kBodyY + 26 + 14, kit::kBodyY + 26 + 26, kBg) > 0, 1);   // an unfocused row has its text, no note below it
    // Past the last row the rest of the list rect is plain kBg, the band below kListBottom is untouched.
    CHECK_EQ(px(100, kit::kBodyY + 5 * 26 + 14 + 10), kBg);
    CHECK_EQ(px(100, kit::kListBottom), kBase);
}

// A short list (5 rows in an 8 row window): the open row 4 runs over the first empty slot. Reached by walking down or bound
// there directly, it is one solid block with its full-height bar, and the empty slots below it stay plain background.
static void test_last_row_opens_over_empty_slot() {
    for (int walk = 0; walk < 2; walk++) {
        Model m; fill_model(m, 5);
        lcd::fill(kBase);
        kit::RowList l;
        l.init(kSurf, kit::kBodyY, row_fn, &m);
        l.set_count(m.n);
        if (walk) for (int s = 0; s < 5; s++) {
            l.select(s); l.draw(1 + s);
            const int ys = kit::kBodyY + s * 26;
            for (int dy : {1, 20, 39}) CHECK_EQ(px(1, ys + dy), kFocus);   // every step: the open row's bar is whole
        }
        else { l.select(4); l.draw(1); }
        const int y4 = kit::kBodyY + 4 * 26;
        for (int dy : {1, 20, 39}) {
            CHECK_EQ(px(1, y4 + dy), kFocus);
            CHECK_EQ(px(5, y4 + dy), kFocusT);
            CHECK_EQ(px(150, y4 + dy), kFocusT);
        }
        CHECK_EQ(px(100, y4 + 40 + 10), kBg);
    }
}

static void test_row_without_note_stays_26() {
    Model m; m.notes = false; fill_model(m, 5);
    lcd::fill(kBase);
    kit::RowList l;
    l.init(kSurf, kit::kBodyY, row_fn, &m);
    l.set_count(m.n); l.select(2); l.draw(1);
    const int y2 = kit::kBodyY + 2 * 26;
    CHECK_EQ(px(1, y2 + 3), kFocus);
    CHECK_EQ(px(100, y2 + 26), kBg);                    // the next row follows at the plain pitch
    CHECK_EQ(px(1, y2 + 25), kFocus);
    CHECK_EQ(px(1, y2 + 26 + 3) != kFocus, 1);
    // Moving the focus from a noteless to a noted row and back leaves no stale pixels in the 14 px strip.
    for (auto &n : m.note) n.clear();
    m.note[3] = "note 3";
    l.select(3); l.draw(2);
    l.select(1); l.draw(3);
    CHECK_EQ(px(100, kit::kBodyY + 5 * 26 + 10), kBg);
    CHECK_EQ(px(100, kit::kBodyY + 7 * 26), kBg);   // below the last row of 5: nothing of the open row remains
}

static void test_row_list_caches() {
    Model m; fill_model(m, 5);
    lcd::fill(kBase);
    kit::RowList l;
    l.init(kSurf, kit::kBodyY, row_fn, &m);
    l.set_count(m.n); l.select(1); l.draw(1);
    const unsigned pxn = g_lcd_pixels, win = g_lcd_windows;
    for (int i = 0; i < 5; i++) l.draw(10 + i);
    CHECK_EQ(g_lcd_pixels, pxn);                        // idle: nothing
    CHECK_EQ(g_lcd_windows, win);
    auto a = snap();
    l.select(2); l.draw(20);                            // a focus move: rows 1..4 change (the 14 px shift), row 0 does not
    auto b = snap();
    CHECK_EQ(changed_in(a, b, kit::kBodyY, kit::kBodyY + 26), 0);
    CHECK_EQ(changed_in(a, b, kit::kBodyY + 26, kit::kBodyY + 5 * 26 + 14) > 0, 1);
    CHECK_EQ(changed_in(a, b, kit::kBodyY + 5 * 26 + 14, 240), 0);
    a = snap();
    m.tail[0] = "99";                                   // a value change repaints its own row only
    l.draw(30);
    b = snap();
    CHECK_EQ(changed_in(a, b, kit::kBodyY + 26, 240), 0);
    CHECK_EQ(changed_in(a, b, kit::kBodyY, kit::kBodyY + 26) > 0, 1);
    // invalidate reaches the cache: the next draw repaints the same pixels
    a = snap();
    l.invalidate(); l.draw(40);
    b = snap();
    CHECK_EQ(changed_in(a, b, 0, 240), 0);
    CHECK_EQ(g_lcd_pixels > pxn, 1);
}

// Kind words: exactly the four, or a row text's first word (kit::split_kind). A label badges only when its row says so
// (ResultRowSpec::label_kind, the charger test's grids); grey when nothing was offered or run.
static void test_kind_words() {
    using kit::OfferKind;
    CHECK_EQ(int(kit::kind_of_word("PD")), int(OfferKind::Pd));
    CHECK_EQ(int(kit::kind_of_word("PPS")), int(OfferKind::Pps));
    CHECK_EQ(int(kit::kind_of_word("AVS")), int(OfferKind::Avs));
    CHECK_EQ(int(kit::kind_of_word("EPR")), int(OfferKind::Epr));
    for (const char *w : {"", "PD3.1", "QC2", "Fixed", "SPR AVS", "PD ", "pps"}) CHECK_EQ(int(kit::kind_of_word(w)), int(OfferKind::None));
    std::string_view t = "PPS 5-11V 3A";
    CHECK_EQ(int(kit::split_kind(t)), int(OfferKind::Pps));
    CHECK_EQ(t == "5-11V 3A", true);
    for (const char *w : {"PD3.x", "QC2 9V", "PPS", "Mi 55W", "No selected steps"}) {
        std::string_view v = w;
        CHECK_EQ(int(kit::split_kind(v)), int(OfferKind::None));
        CHECK_EQ(v == w, true);
    }
    auto count = [](uint16_t c) { int n = 0; for (int y = 100; y < 126; y++) for (int x = 0; x < kit::kResultLabelW; x++) n += px(x, y) == c; return n; };
    const int box = kit::kBadgeW * kit::kBadgeH;
    const kit::ResultCell pass[1] = {{kit::Verdict::Pass, "9-20V", {}}}, none[1] = {{kit::Verdict::None, "not offered", {}}};
    for (bool focus : {false, true}) {
        lcd::fill(kBase);
        kit::draw_result_row(kSurf, 100, 26, "AVS", pass, 1, focus, false, 0, {}, uint8_t(OfferKind::Avs));
        CHECK_EQ(count(kit::kKindFill[3]) > box / 2 && count(kit::kKindFill[3]) <= box, 1);
        CHECK_EQ(px(kit::kResultLabelW - 4, 100 + (26 - kit::kBadgeH) / 2), kit::kKindFill[3]);   // right-aligned, as the label was
        lcd::fill(kBase);
        kit::draw_result_row(kSurf, 100, 26, "AVS", none, 1, focus, false, 0, {}, uint8_t(OfferKind::Avs));
        CHECK_EQ(count(kit::kKindFill[3]), 0);
        CHECK_EQ(count(kInk2) > box / 2, 1);
        lcd::fill(kBase);
        kit::draw_result_row(kSurf, 100, 26, "QC2", pass, 1, focus);   // not a PD kind: text
        for (int k = 1; k < 5; k++) CHECK_EQ(count(kit::kKindFill[k]), 0);
        lcd::fill(kBase);
        kit::draw_result_row(kSurf, 100, 26, "PPS", pass, 1, focus);   // a kind word with no label_kind (PD Limit, PD Spec): text
        for (int k = 1; k < 5; k++) CHECK_EQ(count(kit::kKindFill[k]), 0);
        // The sweep mark, one rule for SCP, PPS and AVS: the label as always ("SCP" text, the PPS badge), "+S" after it in the verdict's ink.
        const auto cols = [](uint16_t c) { int lo = 1000, hi = -1; for (int y = 100; y < 126; y++) for (int x = 0; x < kit::kResultLabelW; x++)
                                                if (px(x, y) == c) { lo = std::min(lo, x); hi = std::max(hi, x); } return std::pair{lo, hi}; };
        for (const auto [v, ink] : {std::pair{kit::Verdict::Pass, kOk}, std::pair{kit::Verdict::Partial, kCaution}, std::pair{kit::Verdict::Fail, kError}}) {
            lcd::fill(kBase);
            kit::draw_result_row(kSurf, 100, 26, "SCP", pass, 1, focus, false, 0, {}, 0, v);
            CHECK_EQ(count(ink) > 0, true);
            const uint16_t text = focus ? kOnFocus : kDim;
            CHECK_EQ(count(text) > 0, true);
            CHECK_EQ(cols(text).second < cols(ink).first, true);   // "SCP" then "+S"
            CHECK_EQ(count(kBase), 0);   // every pixel of the strip written
            lcd::fill(kBase);
            kit::draw_result_row(kSurf, 100, 26, "PPS", pass, 1, focus, false, 0, {}, uint8_t(OfferKind::Pps), v);
            const uint16_t fill = kit::kKindFill[unsigned(OfferKind::Pps)];
            CHECK_EQ(count(fill) > box / 2, true);
            CHECK_EQ(cols(fill).second + kit::kSweepGap < cols(ink).first, true);   // the badge, a gap, "+S"
            CHECK_EQ(cols(ink).second < kit::kResultLabelW - 2, true);
            CHECK_EQ(count(kBase), 0);
        }
        lcd::fill(kBase);
        kit::draw_result_row(kSurf, 100, 26, "SCP", pass, 1, focus);   // no mark: the plain label
        CHECK_EQ(count(kOk), 0);
    }
}

// The blue FC badge (user 2026-12-04): every non-PD fast-charge word the sources produce is its own word in the badge (the Xiaomi
// mode / vendor row reads MI); PD kinds, revisions and plain USB words are not FC. Width: kBadgeW up to 3 chars, then 6 px a char.
static void test_fc_badge() {
    using kit::OfferKind;
    for (const char *w : {"QC2", "QC3", "QC3+", "QC2B", "QC3B", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO"})
        CHECK_EQ(kit::fc_badge_word(w) == w, true);
    CHECK_EQ(kit::fc_badge_word("Mi") == "MI", true);
    CHECK_EQ(kit::fc_badge_word("Xiaomi") == "MI", true);
    CHECK_EQ(kit::fc_badge_word(K2_P("SVOOC")) == "SVOOC", true);   // a packed word decodes
    for (const char *w : {"", "PD", "PPS", "AVS", "EPR", "PD3.0", "CC", "DCP", "..", "Type-C", "QC", "qc3", "55W"})
        CHECK_EQ(kit::fc_badge_word(w).empty(), true);
    CHECK_EQ(kit::kind_badge_w(2), kit::kBadgeW);
    CHECK_EQ(kit::kind_badge_w(3), kit::kBadgeW);
    CHECK_EQ(kit::kind_badge_w(4), kit::kBadgeW + 6);
    CHECK_EQ(kit::kind_badge_w(7), kit::kBadgeW + 24);
    CHECK_EQ(kit::kKindFill[int(OfferKind::Fc)], kit::rgb565(0x5b8cff));
    auto count = [](int x0, int x1, uint16_t c) { int n = 0; for (int y = 100; y < 112; y++) for (int x = x0; x < x1; x++) n += px(x, y) == c; return n; };
    const uint16_t blue = kit::kKindFill[int(OfferKind::Fc)];
    lcd::fill(kBase);
    kit::draw_kind_badge(kSurf, 10, 100, OfferKind::Fc, false, kBg, "UFCS");
    CHECK_EQ(count(10, 10 + kit::kind_badge_w(4), blue) > kit::kind_badge_w(4) * kit::kBadgeH / 2, true);
    CHECK_EQ(count(10 + kit::kind_badge_w(4), 60, blue) + count(0, 10, blue), 0);   // exactly its width
    lcd::fill(kBase);
    kit::draw_kind_badge(kSurf, 10, 100, OfferKind::Fc, true, kBg, "QC3");   // dim: grey
    CHECK_EQ(count(0, 60, blue), 0);
    CHECK_EQ(count(0, 60, kInk2) > kit::kBadgeW * kit::kBadgeH / 2, true);
    // the grid's vendor row: label "MI" with label_kind Fc is the blue badge, right-aligned in the strip
    const kit::ResultCell pass[1] = {{kit::Verdict::Pass, "55W", {}}};
    lcd::fill(kBase);
    kit::draw_result_row(kSurf, 100, 26, "MI", pass, 1, false, false, 0, {}, uint8_t(OfferKind::Fc));
    int n = 0;
    for (int y = 100; y < 126; y++) for (int x = 0; x < kit::kResultLabelW; x++) n += px(x, y) == blue;
    CHECK_EQ(n > kit::kBadgeW * kit::kBadgeH / 2 && n <= kit::kBadgeW * kit::kBadgeH, true);
}

// A kind label's badge follows its row through the grid's cell-only repaint: skipped, it greys like a fresh paint would.
static void test_grid_kind_badge_follows_verdicts() {
    struct M { kit::Verdict v = kit::Verdict::Pending; } m;
    auto fn = [](void *ctx, int, kit::ResultRowSpec &out) {
        out.label = "PPS";
        out.label_kind = uint8_t(kit::OfferKind::Pps);
        out.n = 1;
        out.cells[0] = {static_cast<M *>(ctx)->v, "5-11V", {}};
    };
    kit::ResultGrid g;
    lcd::fill(kBase);
    g.init(kSurf, 100, 222, fn, &m);
    g.set_count(1);
    g.draw();
    auto count = [](uint16_t c) { int n = 0; for (int y = 100; y < 126; y++) for (int x = 0; x < kit::kResultLabelW; x++) n += px(x, y) == c; return n; };
    CHECK_EQ(count(kit::kKindFill[2]) > 0, 1);
    m.v = kit::Verdict::Skip;
    g.draw();
    const auto step = snap();
    CHECK_EQ(count(kit::kKindFill[2]), 0);
    kit::ResultGrid fresh;
    lcd::fill(kBase);
    fresh.init(kSurf, 100, 222, fn, &m);
    fresh.set_count(1);
    fresh.draw();
    CHECK_EQ(changed_in(step, snap(), 0, 240), 0);
    m.v = kit::Verdict::Pass;
    g.invalidate(); g.draw();
    m.v = kit::Verdict::Fail;   // live to live: the cell alone
    const auto a = snap();
    g.draw();
    int strip = 0;
    const auto b = snap();
    for (int y = 100; y < 126; y++) for (int x = 0; x < kit::kResultLabelW; x++) strip += a[size_t(y * 240 + x)] != b[size_t(y * 240 + x)];
    CHECK_EQ(strip, 0);
}

// A cell given a kind wears the kit badge on its label's leading blank cells: the kind's colour, grey on a None or Skip cell; a
// cell with no kind never does, whatever its label reads (the collapsed "EPR AVS" cells stay text).
static void test_verdict_cell_kind_badge() {
    const auto count = [](uint16_t c) {
        int n = 0;
        for (int y = 100; y < 124; ++y)
            for (int x = 10; x < 130; ++x) n += px(x, y) == c;
        return n;
    };
    const int full = kit::kBadgeW * kit::kBadgeH;
    for (const kit::Verdict v : {kit::Verdict::Pending, kit::Verdict::Pass, kit::Verdict::Fail, kit::Verdict::Running, kit::Verdict::None, kit::Verdict::Skip}) {
        lcd::fill(kBase);
        kit::draw_verdict(kSurf, 10, 100, 120, 24, v, "    3.3-11V", kBg, uint8_t(kit::OfferKind::Pps));
        const bool dim = v == kit::Verdict::None || v == kit::Verdict::Skip;
        CHECK_EQ(count(kit::kKindFill[2]) > (dim ? -1 : full / 2), true);
        CHECK_EQ(dim ? count(kit::kKindFill[2]) : 0, 0);
        if (dim) CHECK_EQ(count(kInk2) > full / 2, true);
        int left = 240;   // the badge starts at the label's first cell: 11 cells of 8 px centred in 120
        for (int x = 10; x < 130 && left == 240; ++x) if (px(x, 107) == (dim ? kInk2 : kit::kKindFill[2])) left = x;   // a row clear of the Skip strike
        CHECK_EQ(left, 10 + (120 - 11 * 8) / 2);
    }
    lcd::fill(kBase);
    kit::draw_verdict(kSurf, 10, 100, 120, 24, kit::Verdict::Skip, "EPR AVS", kBg);
    CHECK_EQ(count(kit::kKindFill[3]) + count(kit::kKindFill[4]), 0);
    CHECK_EQ(count(kInk2) < kit::kBadgeW * kit::kBadgeH / 2, true);   // the dim glyphs only, no grey badge
}

static void test_markers() {
    Model m; fill_model(m, 4); m.on = 1;
    lcd::fill(kBase);
    kit::RowList l;
    l.init(kSurf, kit::kBodyY, row_fn, &m);
    l.set_count(m.n); l.select(0); l.draw(1);
    const int cy1 = kit::kBodyY + 40 + 7 + 6;           // row 1 marker centre (row 0 is the open 40 px row)
    CHECK_EQ(px(14, cy1), kFocus);                      // the picked radio's dot
    CHECK_EQ(px(14, kit::kBodyY + 40 + 26 + 7 + 6), kBg);        // row 2 (off): hollow, the centre is the row base
    CHECK_EQ(px(8, kit::kBodyY + 40 + 26 + 7 + 6) != kBg, 1);    // ... with a ring (dim)
    // radio: a square. On is a solid block, off a hollow frame (a shape cue, not only colour). Every pixel of the 12 px square is
    // rewritten on each state, so painting over the other state, or over junk, leaves exactly the fresh drawing.
    for (int pass = 0; pass < 2; pass++) {
        for (int st : {1, 0, 1}) {
            lcd::fill(pass ? kError : kBase);   // junk under the square
            kit::RowSpec r; r.marker = kit::Marker::Radio; r.state = static_cast<uint8_t>(st);
            kit::draw_marker(kSurf, 8, 100, r, kBg);
            int solid = 0, frame = 0, inner = 0;
            for (int yy = 0; yy < kit::kMarkSize; yy++)
                for (int xx = 0; xx < kit::kMarkSize; xx++) {
                    const uint16_t p = px(8 + xx, 100 + yy);
                    const bool edge = xx == 0 || yy == 0 || xx == kit::kMarkSize - 1 || yy == kit::kMarkSize - 1;
                    if (p == (st ? kFocus : kDim)) (edge ? frame : solid)++;
                    else if (!edge && p == kBg) inner++;
                }
            CHECK_EQ(frame, 4 * kit::kMarkSize - 4);                                            // the frame is whole
            CHECK_EQ(solid, st ? (kit::kMarkSize - 2) * (kit::kMarkSize - 2) : 0);             // on: solid
            CHECK_EQ(inner, st ? 0 : (kit::kMarkSize - 2) * (kit::kMarkSize - 2));             // off: hollow
        }
    }
    // three-state box: part = a bar, on = a square, off = outline only
    for (int st : {0, 1, 2}) {
        lcd::fill(kBase);
        kit::RowSpec r; r.marker = kit::Marker::Box3; r.state = static_cast<uint8_t>(st);
        kit::draw_marker(kSurf, 8, 100, r, kBg);
        CHECK_EQ(px(8, 100), st ? kFocus : kDim);       // the outline
        CHECK_EQ(px(11, 105) != kBg, st >= 1);          // the centre row carries ink for part and on
        CHECK_EQ(px(11, 103) != kBg, st == 2);          // the top of the inner square only for on
    }
    lcd::fill(kBase);
    kit::RowSpec c; c.marker = kit::Marker::Check; c.state = 1;
    kit::draw_marker(kSurf, 8, 100, c, kBg);
    CHECK_EQ(ink_in(10, 18, 102, 110, kBg) > 0, 1);
    lcd::fill(kBase);
    kit::RowSpec v; v.marker = kit::Marker::Verdict; v.state = static_cast<uint8_t>(kit::Verdict::Fail);
    kit::draw_marker(kSurf, 8, 100, v, kBg);
    CHECK_EQ(px(8, 100), kError);
}

// A list with no marker on any row starts its text and note at the marker column; one marker anywhere keeps every row at
// kTextX (per list, so a column never zig-zags). Flipping between the two repaints the rows with no leftover pixel.
static void test_text_column_follows_markers() {
    Model m; fill_model(m, 4); m.marker = kit::Marker::None;
    lcd::fill(kBase);
    kit::RowList l;
    l.init(kSurf, kit::kBodyY, row_fn, &m);
    l.set_count(m.n); l.select(0); l.draw(1);
    const int y1 = kit::kBodyY + 40;                    // row 1, below the open row
    CHECK_EQ(ink_in(kit::kMarkX, kit::kMarkX + 8, y1 + 2, y1 + 24, kBg) > 0, 1);              // the text starts at x8
    CHECK_EQ(ink_in(kit::kMarkX, kit::kMarkX + 8, kit::kBodyY + kit::kNoteDy, kit::kBodyY + 38, kFocusFill) > 0, 1);   // so does the note
    CHECK_EQ(kit::text_x(false), kit::kMarkX);
    CHECK_EQ(kit::text_x(true), kit::kTextX);
    const auto unmarked = snap();
    m.marker = kit::Marker::Radio; m.on = 3;            // only row 3 is picked; every row carries the marker
    l.draw(2);
    CHECK_EQ(ink_in(kit::kMarkX + kit::kMarkSize + 1, kit::kTextX, y1 + 2, y1 + 24, kBg), 0);  // text back at kTextX
    CHECK_EQ(ink_in(kit::kTextX, kit::kTextX + 8, y1 + 2, y1 + 24, kBg) > 0, 1);
    m.marker = kit::Marker::None;
    l.draw(3);
    CHECK_EQ(changed_in(unmarked, snap(), 0, kit::kListBottom), 0);   // back to the unmarked look, pixel for pixel
}

static void test_tail_and_chevron() {
    Model m; fill_model(m, 3);
    lcd::fill(kBase);
    kit::RowList l;
    l.init(kSurf, kit::kBodyY, row_fn, &m);
    l.set_count(m.n); l.select(0); l.draw(1);
    const int y1 = kit::kBodyY + 40;                    // row 1 (below the open row)
    CHECK_EQ(ink_in(kit::kTailX + 1, 221, y1 + 2, y1 + 24, kBg), 0);   // the value ends at kTailX
    CHECK_EQ(ink_in(kit::kTailX - 16, kit::kTailX + 1, y1 + 2, y1 + 24, kBg) > 0, 1);
    lcd::fill(kBase);
    kit::RowSpec r; r.chevron = true;
    kit::draw_drill(kSurf, 214, 100, kDim);
    CHECK_EQ(ink_in(208, 215, 95, 105, kBase) > 0, 1);
    CHECK_EQ(ink_in(215, 224, 95, 105, kBase), 0);
}

// A row repainted in place must look as a whole paint of it.
static void check_in_place(kit::RowList &l) {
    l.draw(0);
    const std::vector<uint16_t> live = snap();
    l.invalidate();
    l.draw(0);
    CHECK_EQ(changed_in(live, snap(), 0, 240), 0);
}

static kit::RowSpec g_one;   // the row of a one-row list
static void one_row(void *, int, bool, kit::RowSpec &out) { out = g_one; }

// The old text ran to the lane, where the new row's chevron or edit box comes.
static void test_tail_after_a_long_text() {
    const Surface s{16, 0, 208, 240};
    for (const kit::Marker mark : {kit::Marker::None, kit::Marker::Radio})
        for (const bool edit : {false, true}) {
            lcd::fill(kBg);
            g_one = {};
            g_one.marker = mark;
            g_one.text = mark == kit::Marker::None ? "A row with no tail 24 ch" : "A long row, 21 chars";
            kit::RowList l;
            l.init(s, kit::kBodyY, one_row, nullptr);
            l.select(-1);
            l.set_count(1);
            l.draw(0);
            g_one.text = "Short";
            if (edit) g_one.tail = "20V", g_one.tail_edit = true;
            else g_one.chevron = true;
            check_in_place(l);
        }
}

// The same tail words with and without their unit colours.
static void test_tail_units_repaint() {
    lcd::fill(kBg);
    g_one = {};
    g_one.text = "Row";
    g_one.tail = "20V 3A";
    kit::RowList l;
    l.init({16, 0, 208, 240}, kit::kBodyY, one_row, nullptr);
    l.select(-1);
    l.set_count(1);
    l.draw(0);
    for (const bool units : {true, false}) {
        g_one.tail_units = units;
        check_in_place(l);
    }
}

// Landscape stretches positions by 240/208 but not glyphs, so a tail anchored on its logical origin ends further left the wider
// it is. Every tail must end on the same panel column, the mapped kTailX, to within the 1 px a column owner can round.
static void test_tails_share_a_right_edge_when_scaled() {
    const Rect dest[] = {{16, 0, 208, 240}, {0, 16, 240, 208}, {0, 0, 240, 208}};
    const char *tails[] = {"1", "ON", "Medium", "Display", "Home"};
    for (const Rect &d : dest) {
        Model m; fill_model(m, 6);
        for (int i = 0; i < 5; i++) m.tail[i] = tails[i];
        lcd::fill(kBase);
        const Surface logical{0, 0, 208, 240};
        int lo = 999, hi = -1, want = 0;
        {
            ContentViewport viewport(d, 208, 240);
            kit::RowList l;
            l.init(logical, kit::kBodyY, row_fn, &m);
            l.set_count(m.n); l.select(5); l.draw(1);
            want = ContentViewport::mapped_rect({kit::kTailX, 0, 1, 1}).x;
            for (int i = 0; i < 5; i++) {
                const Rect box = ContentViewport::mapped_rect({0, static_cast<int16_t>(kit::kBodyY + i * 26 + 2), 208, 22});
                int edge = -1;
                for (int x = 239; x >= 150 && edge < 0; x--)
                    for (int y = box.y; y < box.y + box.h; y++)
                        if (px(x, y) != kBg && px(x, y) != kBase) { edge = x + 1; break; }
                CHECK_EQ(edge > 0, true);
                lo = std::min(lo, edge); hi = std::max(hi, edge);
            }
        }
        if (hi - lo > 1) printf("  scaled tails %d,%d: right edges %d..%d, mapped kTailX %d\n", d.x, d.y, lo, hi, want);
        CHECK_EQ(hi - lo <= 1, true);
        CHECK_EQ(hi <= want, true);
        CHECK_EQ(want - hi <= 1, true);
    }
}

// The value editor's open tail (RowSpec::tail_edit): opening it repaints the row, and the kFocus box ends on the mapped kTailX
// in portrait and both landscape maps, at its native size.
static void test_edit_tail() {
    const Rect dest[] = {{16, 0, 208, 240}, {0, 16, 240, 208}};
    struct M { bool edit; } md{false};
    auto fn = [](void *ctx, int i, bool, kit::RowSpec &out) {
        out.text = i == 0 ? "Sweep resolution" : "Box 1";
        out.tail = "100mV";
        out.tail_edit = i == 0 && static_cast<M *>(ctx)->edit;
    };
    for (const Rect &d : dest) {
        lcd::fill(kBase);
        const Surface logical{0, 0, 208, 240};
        ContentViewport viewport(d, 208, 240);
        kit::RowList l;
        md.edit = false;
        l.init(logical, kit::kBodyY, fn, &md);
        l.set_count(2); l.select(0); l.draw(1);
        const Rect row = ContentViewport::mapped_rect({0, kit::kBodyY, 208, 26});
        auto focus_px = [&] { int n = 0; for (int y = row.y; y < row.y + row.h; y++) for (int x = 0; x < 240; x++) n += px(x, y) == kFocus; return n; };
        const int before = focus_px();
        md.edit = true;
        l.draw(2);   // same content but the open tail: the signature must see it
        CHECK_EQ(focus_px() > before + 40, true);
        const int want = ContentViewport::mapped_rect({kit::kTailX, 0, 1, 1}).x;
        int edge = -1;
        for (int x = 239; x >= 120 && edge < 0; x--)
            for (int y = row.y; y < row.y + row.h; y++)
                if (px(x, y) == kFocus) { edge = x + 1; break; }
        CHECK_EQ(std::abs(edge - want) <= 1, true);
    }
}

// The open value's kFocus box and the focused row's note never overlap (user walk 2026-12-05: Test level at Medium). The box is
// drawn at its native size, so under the landscape squeeze it grows into the note line: in portrait and both landscape maps, at
// every focused-row position (the mapped rounding moves with y), the box's bottom edge is whole and a clear row parts it from the
// note's ink.
static void test_edit_tail_clears_the_note() {
    const Rect dest[] = {{16, 0, 208, 240}, {0, 16, 240, 208}, {0, 0, 240, 208}};
    auto fn = [](void *, int, bool focused, kit::RowSpec &out) {
        out.text = "Test level";
        out.tail = "Medium";
        out.tail_edit = focused;
        if (focused) out.note = "Tests each advertised voltage";   // the widest note: it runs under the box
    };
    for (const Rect &d : dest) {
        for (int sel = 0; sel < kit::kWindowRows; sel++) {
            lcd::fill(kBase);
            const Surface logical{0, 0, 208, 240};
            ContentViewport viewport(d, 208, 240);
            kit::RowList l;
            l.init(logical, kit::kBodyY, fn, nullptr);
            l.set_count(kit::kWindowRows); l.select(sel); l.draw(1);
            const int16_t ry = static_cast<int16_t>(kit::kBodyY + sel * kit::kRowH);
            const Rect row = ContentViewport::mapped_rect({0, ry, 208, static_cast<int16_t>(kit::kRowH + kit::kFocusExtra)});
            const int x0 = ContentViewport::mapped_rect({120, 0, 1, 1}).x;
            int bx0 = 999, bx1 = -1, by1 = -1;   // the box: kFocus right of x 120
            for (int y = row.y; y < row.y + row.h; y++)
                for (int x = x0; x < 240; x++)
                    if (px(x, y) == kFocus) { bx0 = std::min(bx0, x); bx1 = std::max(bx1, x); by1 = std::max(by1, y); }
            CHECK_EQ(bx1 > bx0, true);
            int gaps = 0;
            for (int x = bx0; x <= bx1; x++) gaps += px(x, by1) != kFocus;
            int note_top = 999;   // the note's ink under the box's columns
            for (int y = by1 + 1; y < row.y + row.h; y++)
                for (int x = bx0; x <= bx1 && note_top == 999; x++)
                    if (px(x, y) != kFocusFill && px(x, y) != kBase && px(x, y) != kBg) note_top = y;
            int ink_in_box = 0;   // note ink inside the box's rows, left of its frame: the note cell must start below the box
            const int nx0 = ContentViewport::mapped_rect({kit::kTextX, 0, 1, 1}).x;
            for (int y = by1 - 1; y <= by1; y++)
                for (int x = nx0; x < bx0; x++) ink_in_box += px(x, y) != kFocusFill && px(x, y) != kBg && px(x, y) != kBase;
            if (gaps || note_top <= by1 + 1 || ink_in_box)
                printf("  edit box %d,%d sel %d: box x %d..%d bottom %d, %d gaps, note ink from %d, %d note px beside\n", d.x, d.y, sel,
                       bx0, bx1, by1, gaps, note_top, ink_in_box);
            CHECK_EQ(gaps, 0);
            CHECK_EQ(note_top > by1 + 1, true);
            CHECK_EQ(ink_in_box, 0);
        }
    }
}

// A blocked row's ink3 text is near invisible on the focus fill: the focused row lifts it to the focus-dim ink, the rest keep ink3.
static void test_blocked_row_reads_on_the_focus_fill() {
    Model m; fill_model(m, 3);
    m.ink = kInk3;
    lcd::fill(kBase);
    kit::RowList l;
    l.init(kSurf, kit::kBodyY, row_fn, &m);
    l.set_count(m.n); l.select(1); l.draw(1);
    const auto count = [](int y0, int y1, uint16_t c) {
        int n = 0;
        for (int y = y0; y < y1; y++)
            for (int x = 0; x < 224; x++) n += px(x, y) == c;
        return n;
    };
    const int fy = kit::kBodyY + kit::kRowH;   // the focused row, then the one below it
    CHECK_EQ(count(fy, fy + kit::kRowH + kit::kFocusExtra, kInk3), 0);
    CHECK_EQ(count(fy, fy + kit::kRowH + kit::kFocusExtra, kOnFocusDim) > 20, true);
    CHECK_EQ(count(kit::kBodyY, fy, kInk3) > 20, true);
}

static void test_thumb_and_lane() {
    Model m; fill_model(m, 12);
    lcd::fill(kBase);
    kit::RowList l;
    l.init(kSurf, kit::kBodyY, row_fn, &m);
    l.set_count(m.n); l.select(0); l.draw(1);
    CHECK_EQ(l.state().overflows(), 1);
    CHECK_EQ(px(222, 100) != kBase, 1);                 // track / thumb in the lane
    for (int i = 1; i < 12; i++) { l.select(i); l.draw(10 + 200 * i); }
    l.draw(5000);
    CHECK_EQ(l.state().offset, 4);                      // 12 rows, window of 8
    CHECK_EQ(px(100, kit::kListBottom), kBase);         // the band below kListBottom is never touched
    CHECK_EQ(px(222, kit::kListBottom), kBase);
    CHECK_EQ(px(222, kit::kBodyY + 8 * 26 + 14 - 1) != kBase, 1);   // the track ends where the rect ends
    // A list that fits runs its row base under the lane: no notch next to the focused row.
    Model s; fill_model(s, 3);
    lcd::fill(kBase);
    kit::RowList f;
    f.init(kSurf, kit::kBodyY, row_fn, &s);
    f.set_count(s.n); f.select(1); f.draw(1);
    CHECK_EQ(px(222, kit::kBodyY + 26 + 20), kFocusT);
    CHECK_EQ(px(222, kit::kBodyY + 5), kBg);
}

static void test_verdict_cell() {
    using kit::Verdict;
    lcd::fill(kBase);
    kit::draw_verdict(kSurf, 10, 100, 30, 22, Verdict::Pass, "5V", kBg);
    CHECK_EQ(px(11, 101), kOkT);
    kit::draw_verdict(kSurf, 50, 100, 30, 22, Verdict::Fail, "5V", kBg);
    CHECK_EQ(px(51, 101), kError);
    kit::draw_verdict(kSurf, 90, 100, 30, 22, Verdict::None, "", kBg);
    CHECK_EQ(px(91, 101), kBg);                         // no fill: the caller's base
    // Running: the pending cell (no fill) inside a 2 px accent outline along the cell's edge, clear of the label; no dot
    {
        const kit::CellRect cell{130, 100, 30, 22};
        const int rim = kit::run_mark_px(30, 22);
        CHECK_EQ(rim, 2 * 2 * (30 + 22) - 16);
        CHECK_EQ(kit::mark_hits_label(cell, "9V"), false);
        lcd::fill(kBase);
        kit::draw_verdict(kSurf, 130, 100, 30, 22, Verdict::Pending, "9V", kBg);
        const auto pending = snap();
        lcd::fill(kBase);
        g_lcd_pixels = 0;
        kit::draw_verdict(kSurf, 130, 100, 30, 22, Verdict::Running, "9V", kBg);
        CHECK_EQ(g_lcd_pixels, 30u * 22u + unsigned(kit::mark_px(Verdict::Running, true, 30, 22)));   // the cell, the rim over it
        for (const auto [xx, yy] : {std::pair{130, 100}, {131, 101}, {159, 121}, {158, 120}, {130, 110}, {159, 110}, {145, 100}, {145, 121}})
            CHECK_EQ(px(xx, yy), kFocus);                // every edge, 2 px deep
        CHECK_EQ(px(132, 102), kBg);                     // inside the rim: the caller's base, no fill
        CHECK_EQ(changed_in(pending, snap(), 0, 240), rim);   // the rim is the only difference from Pending
        CHECK_EQ(ink_in(132, 157, 102, 119, kBg) > 0, 1);     // the label is intact inside it
        // wiping the outline gives the Pending cell back, pixel for pixel
        kit::draw_run_mark(kSurf, cell, false);
        CHECK_EQ(changed_in(pending, snap(), 0, 240), 0);
        kit::draw_run_mark(kSurf, cell, true);
        CHECK_EQ(px(130, 100), kFocus);
    }
    // A label-less Running cell: a hollow accent square (the glyph of a 12 px marker), nothing else but the base.
    {
        lcd::fill(kBase);
        g_lcd_pixels = 0;
        kit::draw_verdict(kSurf, 100, 150, 12, 12, Verdict::Running, "", kBg);
        CHECK_EQ(g_lcd_pixels, 12u * 12u);
        int marks = 0;
        for (int yy = 150; yy < 162; yy++)
            for (int xx = 100; xx < 112; xx++) marks += px(xx, yy) == kFocus;
        CHECK_EQ(marks, kit::run_mark_px(8, 8));        // the 8 px glyph box (12 - 4), 2 px deep
        CHECK_EQ(px(102, 152) == kFocus, 1);            // the square's corner
        CHECK_EQ(px(105, 155), kBg);                    // hollow
        CHECK_EQ(px(100, 150), kBg);
    }
    // Partial: amber tint, and a 2 px amber bar along the bottom edge that a pass does not have (the shape cue, not the colour).
    lcd::fill(kBase);
    kit::draw_verdict(kSurf, 10, 100, 30, 22, Verdict::Partial, "5-9", kBg);
    CHECK_EQ(px(11, 101), kCautionT);
    CHECK_EQ(px(11, 119), kCautionT);
    CHECK_EQ(px(11, 120), kCaution);
    CHECK_EQ(px(38, 121), kCaution);
    kit::draw_verdict(kSurf, 50, 100, 30, 22, Verdict::Pass, "5-9", kBg);
    CHECK_EQ(px(51, 121), kOkT);
    // Without a label it is a tilde: four 2 px steps (mid, up, down, mid) on the amber tint.
    kit::draw_verdict(kSurf, 100, 150, 12, 12, Verdict::Partial, "", kBg);
    CHECK_EQ(px(102, 155), kCaution);   // column 0 bar
    CHECK_EQ(px(102, 153), kCautionT);
    CHECK_EQ(px(104, 153), kCaution);   // column 1: the crest
    CHECK_EQ(px(104, 155), kCautionT);
    CHECK_EQ(px(106, 157), kCaution);   // column 2: the trough
    CHECK_EQ(px(106, 155), kCautionT);
    CHECK_EQ(px(108, 155), kCaution);   // column 3
    CHECK_EQ(px(101, 151), kCautionT);  // the rest of the cell is the tint
    // Re-painting a cell with a style without fill wipes the old fill.
    kit::draw_verdict(kSurf, 10, 100, 30, 22, Verdict::Skip, "", kBg);
    CHECK_EQ(px(11, 101), kBg);
    // The text sits inside the cell and never outside it.
    CHECK_EQ(ink_in(10, 40, 100, 122, kBg) > 0, 1);
    CHECK_EQ(px(9, 110), kBase);
    CHECK_EQ(px(40, 110), kBase);
}

// Skip is the one verdict that strikes its label through (the shape cue; Pending is faint with no strike, None is dim with no
// strike): a 1 px kDim line across the text at the font's x-height centre, the text width plus 1 px each side, clipped to the cell.
// The line is painted over the text, so a Skip label costs its width + 2 px more than the cell's area.
static void test_skip_strike() {
    using kit::Verdict;
    struct Case { int16_t h; int16_t tw; int16_t hole_y; int16_t strike_dy; };
    // 22 px cell: S16 (adv 8, ascent 12, x-height 7 rows 5..11 of the line: centre row ascent - 1 - 7 / 2 = 8 below the top);
    // 18 px cell: S12 (adv 6, ascent 9, x-height 5 rows 4..8: centre row 9 - 1 - 5 / 2 = 6).
    const Case cases[] = {{22, 24, 103, 8}, {18, 18, 103, 6}};
    for (const Case &c : cases) {
        const int16_t hx = static_cast<int16_t>(70 + (34 - c.tw) / 2), sy = static_cast<int16_t>(c.hole_y + c.strike_dy);
        lcd::fill(kBase);
        g_lcd_pixels = 0;
        kit::draw_verdict(kSurf, 70, 100, 34, c.h, Verdict::Skip, "12V", kBg);
        CHECK_EQ(g_lcd_pixels, 34u * unsigned(c.h) + unsigned(c.tw + 2));
        for (int x = hx - 1; x < hx + c.tw + 1; x++) CHECK_EQ(px(x, sy), kDim);   // the line, text width + 1 px each side
        CHECK_EQ(px(hx - 2, sy), kBg);                                            // and no longer
        CHECK_EQ(px(hx + c.tw + 1, sy), kBg);
        CHECK_EQ(px(hx - 1, sy - 1), kBg);                                        // one pixel thick
        CHECK_EQ(px(hx - 1, sy + 1), kBg);
        CHECK_EQ(px(69, sy), kBase);                                              // inside the cell box
        CHECK_EQ(px(104, sy), kBase);
        // Every other verdict leaves the pad pixel at its base: no strike, whatever its ink.
        const struct { Verdict v; uint16_t base; } others[] = {{Verdict::Pending, kBg}, {Verdict::Pass, kOkT}, {Verdict::Fail, kError},
                                                              {Verdict::Partial, kCautionT}, {Verdict::None, kBg}, {Verdict::Stopped, kBg}};
        for (const auto &o : others) {
            lcd::fill(kBase);
            g_lcd_pixels = 0;
            kit::draw_verdict(kSurf, 70, 100, 34, c.h, o.v, "12V", kBg);
            CHECK_EQ(g_lcd_pixels, 34u * unsigned(c.h));
            CHECK_EQ(px(hx - 1, sy), o.base);
            CHECK_EQ(px(hx + c.tw, sy), o.base);
        }
    }
    // A label that fills the cell: the strike stops at the cell's edges, nothing lands outside.
    lcd::fill(kBase);
    kit::draw_verdict(kSurf, 70, 100, 88, 22, Verdict::Skip, "not offered", kBg);
    CHECK_EQ(px(70, 111), kDim);
    CHECK_EQ(px(157, 111), kDim);
    CHECK_EQ(px(69, 111), kBase);
    CHECK_EQ(px(158, 111), kBase);
    // A label-less Skip is the dash glyph it always was: no extra pixels.
    lcd::fill(kBase);
    g_lcd_pixels = 0;
    kit::draw_verdict(kSurf, 70, 100, 12, 12, Verdict::Skip, "", kBg);
    CHECK_EQ(g_lcd_pixels, 144u);
    // The card's struck name: S12 "PD fixed" (8 cells of 6 px) at (20, 100): the line on the x-height centre (row 100 + 6), the
    // text width + 1 px each side, in the ink, and it costs the text's own pixels plus those 50.
    lcd::fill(kBase);
    kit::draw_struck_text(kSurf, kLabelFont, 20, 100, "PD fixed", kDim, kBg);
    for (int x = 19; x < 20 + 48 + 1; x++) CHECK_EQ(px(x, 106), kDim);
    CHECK_EQ(px(18, 106), kBase);
    CHECK_EQ(px(69, 106), kBase);
    CHECK_EQ(px(19, 105), kBase);
    CHECK_EQ(px(19, 107), kBase);
    // The cost model: a strike is width + 2 px, nothing for any other verdict or an empty label.
    CHECK_EQ(kit::strike_px(Verdict::Skip, "12V", 34, 22), 26);
    CHECK_EQ(kit::strike_px(Verdict::Skip, "12V", 34, 18), 20);
    CHECK_EQ(kit::strike_px(Verdict::Skip, "not offered", 88, 22), 88);
    CHECK_EQ(kit::strike_px(Verdict::Skip, "", 34, 22), 0);
    CHECK_EQ(kit::strike_px(Verdict::None, "12V", 34, 22), 0);
    CHECK_EQ(kit::strike_px(Verdict::Pending, "12V", 34, 22), 0);
}

// In landscape (208x240 -> 240x208), 32 of 240 logical rows are dropped by Y scaling; a 1 px strike must still land on
// the panel across the native glyphs in both draw_verdict(Skip) and draw_struck_text.
static void test_skip_strike_in_landscape() {
    using kit::Verdict;
    const Surface s{0, 0, 208, 240};
    const Rect land{0, 16, 240, 208};
    for (int16_t y = 60; y < 90; ++y) {
        ContentViewport viewport(land, 208, 240);
        lcd::fill(kBase);
        kit::draw_verdict(s, 55, y, 152, 24, Verdict::Skip, "3.3-21V", kBg);
        const int16_t tw = static_cast<int16_t>(text_width(kSmall, "3.3-21V"));
        const int16_t hx = static_cast<int16_t>(55 + (152 - tw) / 2);
        const int16_t hy = static_cast<int16_t>(y + (24 - kSmall.height) / 2);
        const Rect n = ContentViewport::native_rect({hx, hy, tw, kSmall.height});
        const Glyph *gx = find_glyph(kSmall, 'x');
        const int xh = gx ? gx->top() : kSmall.ascent * 2 / 3;
        const int sy = n.y + kSmall.ascent - 1 - xh / 2;
        CHECK_EQ(px(n.x - 1, sy), kDim);
        CHECK_EQ(px(n.x + n.w, sy), kDim);

        lcd::fill(kBase);
        kit::draw_struck_text(s, kLabelFont, 20, y, "PD fixed", kDim, kBg);
        const Rect sn = ContentViewport::native_rect({20, y, static_cast<int16_t>(text_width(kLabelFont, "PD fixed")), kLabelFont.height});
        const Glyph *sgx = find_glyph(kLabelFont, 'x');
        const int sxh = sgx ? sgx->top() : kLabelFont.ascent * 2 / 3;
        const int ssy = sn.y + kLabelFont.ascent - 1 - sxh / 2;
        CHECK_EQ(px(sn.x - 1, ssy), kDim);
        CHECK_EQ(px(sn.x + sn.w, ssy), kDim);
    }
}

static void test_alert_band() {
    lcd::fill(kBase);
    kit::draw_alert_band(kSurf, 30, false, "CAUTION");
    CHECK_EQ(px(200, 33), kCaution);
    CHECK_EQ(px(0, 30 + kit::kAlertH - 1), kCaution);
    {   // compact 2 px rule under the band + ground fill, then nothing below
        for (int x = 0; x < 224; x++) {
            CHECK_EQ(px(x, 30 + kit::kAlertH), kSpotInk);
            CHECK_EQ(px(x, 30 + kit::kAlertH + 1), kSpotInk);
            CHECK_EQ(px(x, 30 + kit::kAlertH + 2), kBg);
        }
        CHECK_EQ(px(100, 30 + kit::kAlertH + kit::kAlertStripeH), kBase);
    }
    CHECK_EQ(ink_in(32, 120, 34, 60, kCaution) > 0, 1);   // the word, in black ink
    kit::draw_alert_band(kSurf, 30, true, "STOPPED");
    CHECK_EQ(px(200, 33), kError);
    // The warning triangle: apex row narrow, base row wide.
    lcd::fill(kBase);
    kit::draw_warn_triangle(kSurf, 10, 100, 20, kBg, kCaution);
    CHECK_EQ(ink_in(10, 30, 119, 120, kBase), 20);
    CHECK_EQ(ink_in(10, 30, 100, 101, kBase) <= 2, 1);
}

static void test_action_cell() {
    kit::ActionCell a;
    a.init(kSurf, 156, 64);
    lcd::fill(kBase);
    a.draw_idle("START", "no load on the port");
    CHECK_EQ(px(0, 156), kBg);                          // the ticket: ground gutters of kTicketInset px
    CHECK_EQ(px(7, 190), kBg);
    CHECK_EQ(px(216, 190), kBg);
    CHECK_EQ(px(8, 156), kTicketFrame);                 // Classic: the 2 px cyan frame (Paper, Night: none)
    CHECK_EQ(px(9, 157), kTicketFrame);
    CHECK_EQ(px(215, 219), kTicketFrame);
    CHECK_EQ(px(13, 160), kTicket);
    const unsigned pxn = g_lcd_pixels;
    a.draw_idle("START", "no load on the port");        // cached
    CHECK_EQ(g_lcd_pixels, pxn);
    a.draw_armed("CONFIRM", "start in 5s window", 1000);
    CHECK_EQ(px(13, 160), kCaution);
    CHECK_EQ(px(100, 219), kBg);                        // the 4 px bar spans the full width
    CHECK_EQ(px(100, 216), kBg);
    CHECK_EQ(px(100, 215), kCaution);
    a.draw_armed("CONFIRM", "start in 5s window", 500);   // drained to half: the right half is amber again
    CHECK_EQ(px(50, 217), kBg);
    CHECK_EQ(px(200, 217), kCaution);
    const unsigned before = g_lcd_pixels;
    a.draw_armed("CONFIRM", "start in 5s window", 500);
    CHECK_EQ(g_lcd_pixels, before);
    a.draw_armed("CONFIRM", "start in 5s window", 400);   // only the vacated columns repaint
    CHECK_EQ(g_lcd_pixels - before < 30 * 8, 1);
    a.invalidate();
    a.draw_idle("START", "");
    CHECK_EQ(px(13, 160), kTicket);
}

// A second of the confirm window: the digit goes out, not the cell, and the panel holds what a whole paint gives.
static void test_armed_seconds_send_their_digit() {
    const Surface s{0, 0, 208, 240};
    for (const Rect at : {Rect{16, 0, 208, 240}, Rect{0, 16, 240, 208}}) {
        ContentViewport viewport(at, 208, 240);
        lcd::fill(kBase);
        kit::ActionCell a;
        a.init(s, 156, 64);
        a.draw_armed("PROVE?", "closes in 5s", 1000);
        int left = 1000;
        for (const char *sub : {"closes in 4s", "closes in 3s", "closes in 2s", "closes in 1s", "closes in 0s"}) {
            const unsigned before = g_lcd_pixels;
            a.draw_armed("PROVE?", sub, left -= 100);
            CHECK_COND(g_lcd_pixels - before <= 6 * 12 + 25 * 4);   // one cell of font 12 and the bar's step
            const std::vector<uint16_t> live = snap();
            a.invalidate();
            a.draw_armed("PROVE?", sub, left);
            CHECK_EQ(changed_in(live, snap(), 0, 240), 0);
        }
        a.draw_armed("DELETE?", "closes in 3s", left);   // another word is another cell
        const std::vector<uint16_t> live = snap();
        a.invalidate();
        a.draw_armed("DELETE?", "closes in 3s", left);
        CHECK_EQ(changed_in(live, snap(), 0, 240), 0);
    }
}

static void test_progress_bar() {
    kit::ProgressBar p;
    p.init(kSurf, 10, 100, 100);
    lcd::fill(kBase);
    p.set(1, 4);
    CHECK_EQ(px(10, 100), kFocus);
    CHECK_EQ(px(34, 102), kFocus);
    CHECK_EQ(px(35, 101), kRule);
    CHECK_EQ(px(109, 100), kRule);
    CHECK_EQ(px(10, 103), kBase);                       // 3 px tall
    const unsigned n = g_lcd_pixels;
    p.set(1, 4);
    CHECK_EQ(g_lcd_pixels, n);                          // between steps only
    CHECK_EQ(p.cost(1, 4), 0);                          // nothing to paint costs nothing
    const int c = p.cost(2, 4);
    const unsigned m = g_lcd_pixels;
    p.set(2, 4);
    CHECK_EQ(c > 0 && g_lcd_pixels - m <= static_cast<unsigned>(c), true);   // the quoted cost bounds what the bar paints
    p.set(4, 4);
    CHECK_EQ(px(109, 101), kFocus);
    p.set(0, 0);
    CHECK_EQ(px(10, 100), kRule);
}

static void test_kv_and_info() {
    kit::KvLayout lay;
    const char *const labels[3] = {"Tests", "Peak", "Cable"};
    lcd::fill(kBase);
    kit::kv_static(kSurf, lay, labels, 3);
    CHECK_EQ(px(100, lay.y0), kBg);                     // receipt rows: white space, no hairlines
    CHECK_EQ(px(100, lay.y0 + 26), kBg);
    CHECK_EQ(px(100, lay.y0 + 3 * 26), kBg);            // the closing line is ground too
    CHECK_EQ(px(100, lay.y0 + 4 * 26), kBase);
    CHECK_EQ(ink_in(6, 60, lay.y0 + 1, lay.y0 + 26, kBg) > 0, 1);   // key
    {   // the dot leader from the key to the value column, 2 x 2 px dots
        int dots = 0;
        for (int y = lay.y0; y < lay.y0 + 26; y++) for (int x = 50; x < lay.value_x - 4; x++) dots += px(x, y) == kFaint;
        CHECK_EQ(dots > 0 && dots % 4 == 0, 1);
    }
    Field cells[3];
    kit::kv_cells(kSurf, lay, cells, 3);
    cells[1].draw("20V 3.25A");
    CHECK_EQ(ink_in(lay.value_x, 150, lay.y0 + 26 + 1, lay.y0 + 2 * 26, kBg) > 0, 1);
    CHECK_EQ(ink_in(lay.value_x, 150, lay.y0 + 1, lay.y0 + 26, kBase), 0);   // the other cells are not touched
    // Per-cell widths: a right-aligned cell narrowed to 5 of 18 chars keeps its right edge and leaves the left of the box alone.
    lcd::fill(kBase);
    const uint8_t narrow[3] = {18, 5, 18};
    kit::KvLayout rl = lay; rl.align = Align::Right;
    kit::kv_cells(kSurf, rl, cells, 3, narrow);
    cells[1].draw("12345");
    const int right = rl.value_x + 18 * kSmall.adv, left5 = right - 5 * kSmall.adv;
    CHECK_EQ(ink_in(left5, right, lay.y0 + 26 + 1, lay.y0 + 2 * 26, kBg) > 0, 1);
    CHECK_EQ(ink_in(rl.value_x, left5, lay.y0 + 26 + 1, lay.y0 + 2 * 26, kBase), 0);
    lcd::fill(kBase);
    kit::kv_row(kSurf, lay, 24, "Header", "PD3.1", kText);
    CHECK_EQ(px(100, 24), kBg);
    CHECK_EQ(ink_in(lay.value_x, 120, 25, 49, kBg) > 0, 1);
    lcd::fill(kBase);
    kit::KvLayout info = {50, kit::kInfoPitch, kit::kInfoTagX, nullptr, nullptr, kit::kInfoValueX, 21, Align::Left, true};
    kit::kv_row(kSurf, info, 50, "PD", "20V5A", kText);
    CHECK_EQ(ink_in(4, 20, 50, 70, kBg) > 0, 1);
    CHECK_EQ(ink_in(52, 100, 50, 70, kBg) > 0, 1);
    CHECK_EQ(px(100, 70), kBase);
}

// ---- wave 2: ResultGrid, HeroReadout --------------------------------------------------------------------------
static void test_result_row() {
    using kit::ResultCell;
    using kit::Verdict;
    // Volt-only row: 26 px, 4 cells flex over x61..223, the strip right-aligns its label, the rule sits at x60.
    kit::ResultRowSpec volts;
    volts.n = 2;
    CHECK_EQ(kit::result_row_h(volts), 26);
    volts.section = true;
    CHECK_EQ(kit::result_row_h(volts), 28);   // the 2 px section rule counts
    kit::ResultRowSpec cur;
    cur.n = 1;
    cur.cells[0].current = "3A";
    CHECK_EQ(kit::result_row_h(cur), 40);

    const ResultCell vc[4] = {{Verdict::Pass, "5V", {}}, {Verdict::Fail, "9V", {}}, {Verdict::Skip, "12V", {}}, {Verdict::Running, "20V", {}}};
    lcd::fill(kBase);
    kit::draw_result_row(kSurf, 100, 26, "QC2", vc, 4);
    CHECK_EQ(px(54, 110), kBg);                         // no label rule: white space
    CHECK_EQ(px(2, 110), kBg);                          // strip is not focused
    CHECK_EQ(ink_in(6, 52, 100, 125, kBg) > 0, 1);      // the 12 px label
    CHECK_EQ(px(65, 102), kOkT);                        // pass cell: tint
    CHECK_EQ(px(55, 100), kOkT);                        // the first cell starts at x55
    CHECK_EQ(px(107, 102), kError);                     // fail cell: solid red (n=4: 169/4 = 42 px pitch, cell 2 at x97)
    CHECK_EQ(px(96, 110), kBg);                         // the 1 px gap between cells
    CHECK_EQ(px(223, 110), kBg);                        // the right edge stays clear
    CHECK_EQ(px(150, 125), kBg);                        // the last line of a row is never painted over
    CHECK_EQ(px(186, 110), kBg);                        // running: the pending look, no fill
    CHECK_EQ(px(190, 110), kBg);
    {   // ... inside a 2 px outline along the 4th cell's edge (x182..222, the row's top edge), no dot
        int marks = 0, left = 224, top = 240;
        for (int yy = 100; yy < 126; yy++)
            for (int xx = 0; xx < 224; xx++)
                if (px(xx, yy) == kFocus) { marks++; left = std::min(left, xx); top = std::min(top, yy); }
        CHECK_EQ(left, 182);
        CHECK_EQ(top, 100);
        CHECK_EQ(px(183, 110), kFocus);
        CHECK_EQ(px(222, 110), kFocus);
        CHECK_EQ(marks >= kit::run_mark_px(30, 20), 1);   // the rim, whatever the cell's exact box
    }
    CHECK_EQ(px(54, 126), kBase);                       // nothing below the row

    // Focused unit: tint, 3 px bar and a cyan label.
    lcd::fill(kBase);
    kit::draw_result_row(kSurf, 100, 26, "QC2", vc, 4, true);
    CHECK_EQ(px(1, 110), kFocus);
    CHECK_EQ(px(30, 102), kFocusT);
    CHECK_EQ(px(53, 110), kFocusT);
    CHECK_EQ(px(54, 110), kBg);

    // Section rule: two kRule lines on the row's top, the content starts under them.
    lcd::fill(kBase);
    kit::draw_result_row(kSurf, 100, 28, "QC2", vc, 4, false, true);
    CHECK_EQ(px(30, 100), kRule);
    CHECK_EQ(px(220, 101), kRule);
    CHECK_EQ(px(65, 102), kOkT);

    // With currents: verdict cells 24 px, under them one bracket per run of equal current.
    const ResultCell cc[4] = {{Verdict::Pass, "5V", "3A"}, {Verdict::Pass, "9V", "3A"}, {Verdict::Fail, "12V", "3A"}, {Verdict::None, "20V", "5A"}};
    lcd::fill(kBase);
    kit::draw_result_row(kSurf, 100, 40, "USB PD", cc, 4);
    CHECK_EQ(px(65, 100 + 23), kOkT);                   // cells are 24 px tall
    CHECK_EQ(px(65, 100 + 24), kBg);                    // and the bracket zone below is plain
    CHECK_EQ(ink_in(55, 224, 100 + 28, 100 + 40, kBg) > 0, 1);   // current labels and brackets
    CHECK_EQ(px(57, 100 + 31), kFaint);                   // the run 5V 9V 12V: bracket line left end
    CHECK_EQ(px(57, 100 + 29), kFaint);                   // its 3 px end tick
    CHECK_EQ(px(57, 100 + 28), kFaint);                   // ... 3 px above the line
    CHECK_EQ(px(57, 100 + 27), kBg);
    // Neutral: the bracket under the failed 12V is dim, never red.
    int reds = 0;
    for (int y = 100 + 24; y < 100 + 40; y++)
        for (int x = 61; x < 224; x++) reds += px(x, y) == kError;
    CHECK_EQ(reds, 0);
    CHECK_EQ(px(100, 100 + 39), kBg);

    // A lone never-ran cell spells its reason (a 16 px label that fits the 162 px cell).
    const ResultCell lone[1] = {{Verdict::None, "not offered", {}}};
    lcd::fill(kBase);
    kit::draw_result_row(kSurf, 100, 26, "Huawei", lone, 1);
    CHECK_EQ(ink_in(61, 224, 100, 125, kBg) > 0, 1);
    CHECK_EQ(px(100, 110) == kError, 0);

    // A fitted label column (Running's unit row): the label reads from x6, the cells start right after the column.
    lcd::fill(kBase);
    kit::draw_result_row(kSurf, 100, 26, "QC2", vc, 4, false, false, 30);   // 6 + 3 x 6 + 6
    CHECK_EQ(ink_in(0, 6, 100, 125, kBg), 0);           // nothing left of x6
    CHECK_EQ(ink_in(6, 24, 100, 125, kBg) > 0, 1);      // the label
    CHECK_EQ(px(30, 110), kBg);                         // the column's gap
    CHECK_EQ(px(31, 102), kOkT);                        // the first cell starts at x31
    CHECK_EQ(kit::result_cell_rect(kSurf, 100, 25, 4, 0, 30).x, 31);
    CHECK_EQ(kit::result_cell_rect(kSurf, 100, 25, 4, 3, 30).x + kit::result_cell_rect(kSurf, 100, 25, 4, 3, 30).w, 223);   // to the right edge
}

// A redraw is bus time: a verdict cell and a result row stream every pixel of their box exactly once (no wipe followed by a
// repaint of the same area), whatever the verdicts, labels, currents, focus and section rule.
static void test_result_rows_stream_each_pixel_once() {
    using kit::ResultCell;
    using kit::Verdict;
    const Verdict all[] = {Verdict::Pending, Verdict::Running, Verdict::Pass, Verdict::Fail, Verdict::None, Verdict::Skip, Verdict::Stopped,
                           Verdict::Partial};
    for (const Verdict v : all) {
        for (const std::string_view label : {std::string_view{}, std::string_view{"20V"}}) {
            for (const int16_t h : {12, 24, 25}) {
                if (h == 12 && !label.empty()) continue;   // a 12 px cell is the row marker: it never carries a label
                lcd::fill(kBase);
                g_lcd_pixels = 0;
                const int16_t cw = 34;
                kit::draw_verdict(kSurf, 70, 100, cw, h, v, label, kBg);
                // A Skip label is struck through: the line (text width 24 + 2 px) is painted twice; a labelled Running cell's
                // outline is painted over its rim (a label-less one paints its square inside the glyph's hole).
                CHECK_EQ(g_lcd_pixels, unsigned(cw) * unsigned(h) + (v == Verdict::Skip && !label.empty() ? 26u : 0u) +
                                           unsigned(kit::mark_px(v, !label.empty(), cw, h)));
            }
        }
    }
    const ResultCell volts[5] = {{Verdict::Pass, "5V", {}}, {Verdict::Fail, "9V", {}}, {Verdict::Skip, "12V", {}},
                                 {Verdict::Running, "15V", {}}, {Verdict::Pending, "20V", {}}};
    const ResultCell cur[5] = {{Verdict::Pass, "5V", "3A"}, {Verdict::Pass, "9V", "3A"}, {Verdict::Fail, "12V", "3A"},
                               {Verdict::None, "15V", "5.25A"}, {Verdict::Running, "20V", "5.25A"}};
    const ResultCell mixed[3] = {{Verdict::Pass, "5V", "3A"}, {Verdict::Pass, "9V", {}}, {Verdict::Pass, "12V", "2.25A"}};
    const ResultCell scp[3] = {{Verdict::Pass, "5V", {}}, {Verdict::Fail, "10V", "2.25A"}, {Verdict::Fail, "4.5V", "5A"}};
    const ResultCell lone[1] = {{Verdict::None, "not offered", {}}};
    const ResultCell swept[2] = {{Verdict::Pass, "3.3-11V", "5A"}, {Verdict::Partial, "3.3-21V", "4.75A"}};   // PPS range chips
    // strike: the struck "12V" of the row (26 px), 0 = no Skip cell in it; run: a Running cell's outline is in it (its rim,
    // measured as one_rim, is painted over the cell)
    struct Case { const ResultCell *cells; int n; const char *label; unsigned strike; bool run; };
    const Case cases[] = {{volts, 5, "QC2", 26, true}, {volts, 2, "Huawei", 0, false}, {cur, 5, "USB PD", 0, true}, {cur, 3, "PPS", 0, false},
                          {mixed, 3, "SPR AVS", 0, false}, {scp, 3, "SCP", 0, false}, {lone, 1, "Huawei", 0, false}, {volts, 0, "Nothing", 0, false},
                          {volts, 5, "", 26, true}, {swept, 2, "PPS", 0, false}};
    for (const Case &c : cases) {
        kit::ResultRowSpec spec;
        spec.n = static_cast<uint8_t>(c.n);
        for (int i = 0; i < c.n; i++) spec.cells[i] = c.cells[i];
        for (const bool focus : {false, true}) {
            for (const bool section : {false, true}) {
                spec.section = section;
                const int16_t h = kit::result_row_h(spec);
                lcd::fill(kBase);
                g_lcd_pixels = 0;
                kit::draw_result_row(kSurf, 100, h, c.label, c.cells, c.n, focus, section);
                const int rim = one_rim(100, 100 + h);
                CHECK_EQ(c.run ? rim > 0 : rim == 0, true);
                CHECK_EQ(g_lcd_pixels, 224u * unsigned(h) + c.strike + unsigned(rim > 0 ? rim : 0));
                CHECK_EQ(px(150, 100 + h), kBase);   // nothing below the row
                unsigned left = 0;   // and no pixel of the row stays unpainted: the repaint needs no erase
                for (int yy = 100; yy < 100 + h; yy++)
                    for (int xx = 0; xx < 224; xx++) left += px(xx, yy) == kBase;
                if (left) printf("  uncovered %u: %s n=%d focus=%d section=%d\n", left, c.label, c.n, focus, section);
                CHECK_EQ(left, 0u);
                unsigned spill = 0;   // nor does any pixel land outside the row
                for (int yy = 0; yy < 240; yy++)
                    for (int xx = 0; xx < 224; xx++) spill += (yy < 100 || yy >= 100 + h) && px(xx, yy) != kBase;
                if (spill) printf("  spill %u: %s n=%d focus=%d section=%d\n", spill, c.label, c.n, focus, section);
                CHECK_EQ(spill, 0u);
            }
        }
    }
}

// The landscape rotations stretch the 224x240 content onto 240x224 while glyphs keep their native size, so a glyph no
// longer fills the box that was left open for it. A row repainted alone must still cover its whole mapped box.
static void test_result_rows_cover_their_box_when_scaled() {
    using kit::ResultCell;
    using kit::Verdict;
    const ResultCell cells[3] = {{Verdict::Pass, "5V", {}}, {Verdict::Fail, "10V", "2.25A"}, {Verdict::Running, "4.5V", "5A"}};
    const Rect dest[] = {{0, 16, 240, 224}, {0, 0, 240, 224}, {16, 0, 224, 240}, {16, 8, 208, 224}};
    for (const Rect &d : dest) {
        for (const bool focus : {false, true}) {
            for (const bool section : {false, true}) {
                kit::ResultRowSpec spec;
                spec.n = 3;
                for (int i = 0; i < 3; i++) spec.cells[i] = cells[i];
                spec.section = section;
                const int16_t h = kit::result_row_h(spec);
                lcd::fill(kBase);
                {
                    ContentViewport viewport(d);
                    kit::draw_result_row(kSurf, 100, h, "SCP", cells, 3, focus, section);
                }
                const Rect box = [&] { ContentViewport viewport(d); return ContentViewport::mapped_rect({0, 100, 224, h}); }();
                unsigned left = 0;
                for (int yy = box.y; yy < box.y + box.h; yy++)
                    for (int xx = box.x; xx < box.x + box.w; xx++) left += px(xx, yy) == kBase;
                if (left) printf("  scaled %d,%d %dx%d focus=%d section=%d: %u unpainted\n", d.x, d.y, d.w, d.h, focus, section, left);
                CHECK_EQ(left, 0u);
            }
        }
    }
}

namespace {
struct GridModel {
    int n = 0;
    int heights_cur[16] = {};   // 1 = the row carries a current (40 px)
    uint8_t pass[16] = {};
};
void grid_fn(void *ctx, int i, kit::ResultRowSpec &out) {
    auto *m = static_cast<GridModel *>(ctx);
    out.label = "Row";
    out.n = 2;
    out.cells[0] = {m->pass[i] == 3   ? kit::Verdict::Skip
                    : m->pass[i] == 2 ? kit::Verdict::Partial
                    : m->pass[i]      ? kit::Verdict::Pass
                                      : kit::Verdict::Pending,
                    "5V", m->heights_cur[i] ? "3A" : ""};
    out.cells[1] = {kit::Verdict::Pending, "9V", m->heights_cur[i] ? "3A" : ""};
    out.section = i == 3;
}
}  // namespace

static void test_result_grid() {
    GridModel m;
    m.n = 8;
    for (int i = 0; i < 8; i++) m.heights_cur[i] = i % 2;   // 26, 40, 26, 40 (+2 section), ...
    kit::ResultGrid g;
    lcd::fill(kBase);
    g.init(kSurf, 100, 222, grid_fn, &m);
    g.set_count(m.n);
    g.draw();
    // 26 + 40 + 26 + 42 = 134 > 122: three whole rows fit, the 4th does not draw.
    CHECK_EQ(g.visible(), 3);
    CHECK_EQ(g.row_y(0), 100);
    CHECK_EQ(g.row_y(1), 126);
    CHECK_EQ(g.row_y(2), 166);
    CHECK_EQ(g.row_y(3), -1);
    CHECK_EQ(px(100, 192 + 5), kBg);                    // the strip under the last whole row is kBg, not left unpainted
    CHECK_EQ(px(100, 221), kBg);
    CHECK_EQ(px(100, 222), kBase);                      // the footer band is not touched
    // An idle redraw writes nothing.
    auto before = snap();
    g.draw();
    CHECK_EQ(changed_in(before, snap(), 0, 240), 0);
    // One cell changes: only its row repaints.
    before = snap();
    m.pass[1] = 1;
    g.draw();
    CHECK_EQ(changed_in(before, snap(), 100, 126) + changed_in(before, snap(), 166, 240), 0);
    CHECK_EQ(changed_in(before, snap(), 126, 166) > 0, 1);
    // Pixel scrolling: showing row 4 moves the window just far enough, and the section rule of the top row is dropped.
    g.show(4);
    CHECK_EQ(g.first() > 0, 1);
    g.draw();
    CHECK_EQ(g.row_y(4) >= 100, 1);
    CHECK_EQ(g.row_y(4) + 26 <= 222, 1);
    g.show(0);
    CHECK_EQ(g.first(), 0);
    // A different ctx restarts at the top.
    GridModel m2 = m;
    g.show(5);
    g.init(kSurf, 100, 222, grid_fn, &m2);
    CHECK_EQ(g.first(), 0);
}

// All nine verdicts round-trip through the grid's per-cell verdict memory: a verdict-only repaint from any verdict to any other, on
// a middle cell and on the fifth, beside cells that are Noted (the last value), paints what a whole repaint paints. (3 bits a cell
// read Noted back as Pending and spilled its high bit into the next cell: a Pending -> Noted change on cell 4 painted nothing.)
struct VerdictRow {
    kit::Verdict v[kit::kResultMaxCells] = {};
};
static void verdict_row_fn(void *ctx, int, kit::ResultRowSpec &out) {
    const auto *m = static_cast<const VerdictRow *>(ctx);
    static constexpr const char *kLabel[kit::kResultMaxCells] = {"5V", "9V", "12V", "15V", "20V"};
    out.label = "Row";
    out.n = kit::kResultMaxCells;
    for (int k = 0; k < kit::kResultMaxCells; k++) out.cells[k] = {m->v[k], kLabel[k], ""};
}
static void test_result_grid_all_verdicts_round_trip() {
    constexpr int kVerdicts = int(kit::kVerdictCount);
    unsigned bad = 0, painted_none = 0;
    for (const int cell : {2, 4}) {
        for (int a = 0; a < kVerdicts; a++) {
            for (int b = 0; b < kVerdicts; b++) {
                if (a == b) continue;
                VerdictRow m;
                for (auto &v : m.v) v = kit::Verdict::Noted;
                m.v[cell] = kit::Verdict(a);
                lcd::fill(kBase);
                kit::ResultGrid g;
                g.init(kSurf, 100, 222, verdict_row_fn, &m);
                g.set_count(1);
                g.draw();
                m.v[cell] = kit::Verdict(b);
                painted_none += g.draw_some(1 << 20) == 0;
                const auto delta = snap();
                lcd::fill(kBase);
                kit::ResultGrid whole;
                whole.init(kSurf, 100, 222, verdict_row_fn, &m);
                whole.set_count(1);
                whole.draw();
                bad += changed_in(delta, snap(), 0, 240) != 0;
            }
        }
    }
    CHECK_EQ(painted_none, 0u);
    CHECK_EQ(bad, 0u);
}

// draw_some: pieces of at most a budget, a verdict-only change repaints just its cells, `prefer` goes first.
static void test_result_grid_budgeted() {
    GridModel m;
    m.n = 8;
    for (int i = 0; i < 8; i++) m.heights_cur[i] = i % 2;
    kit::ResultGrid g;
    lcd::fill(kBase);
    g.init(kSurf, 100, 222, grid_fn, &m);
    g.set_count(m.n);
    // A 1 px budget still admits the first piece (progress), then defers the rest.
    unsigned n0 = g_lcd_pixels;
    int spent = g.draw_some(1);
    CHECK_EQ(spent, 224 * 26);
    CHECK_EQ(g_lcd_pixels - n0, unsigned(spent));
    CHECK_EQ(g.pending(), true);
    // Budget = one 26 px row + a 40 px row: two rows per call.
    int calls = 0;
    while (g.pending() && calls < 10) { g.draw_some(224 * 66); calls++; }
    CHECK_EQ(calls <= 3, 1);
    CHECK_EQ(g.pending(), false);
    // Every call stayed inside budget (or was a single piece).
    // Idle: nothing.
    CHECK_EQ(g.draw_some(224 * 66), 0);
    CHECK_EQ(g.pending(), false);
    // The delta path: only the changed cell's pixels, identical to what a whole repaint paints.
    m.pass[1] = 1;
    n0 = g_lcd_pixels;
    spent = g.draw_some(1 << 20);
    CHECK_EQ(spent > 0, 1);
    CHECK_EQ(spent < 224 * 40 / 2, 1);                  // a cell, not a row
    CHECK_EQ(g_lcd_pixels - n0, unsigned(spent));
    const auto delta = snap();
    lcd::fill(kBase);
    kit::ResultGrid g2;
    g2.init(kSurf, 100, 222, grid_fn, &m);
    g2.set_count(m.n);
    g2.draw();
    CHECK_EQ(changed_in(delta, snap(), 0, 240), 0);     // identical pixels
    // `prefer` paints first: with room for one row only, the preferred (later) row wins over the earlier changed one.
    m.pass[0] = 1; m.pass[2] = 1;
    lcd::fill(kBase);
    kit::ResultGrid g3;
    g3.init(kSurf, 100, 222, grid_fn, &m);
    g3.set_count(m.n);
    g3.draw_some(1, 2);
    CHECK_EQ(g3.pending(), true);
    CHECK_EQ(px(100, 166 + 5) != kBase, 1);             // row 2 (y166..) painted
    CHECK_EQ(px(100, 100 + 5), kBase);                  // row 0 waits
    // A Partial cell goes through the delta path like any verdict (the base-9 cell memory holds it): the pixels equal a whole repaint,
    // the bar included, and what it costs is the cell, not the row.
    GridModel mp;
    mp.n = 8;
    for (int i = 0; i < 8; i++) mp.heights_cur[i] = i % 2;
    lcd::fill(kBase);
    kit::ResultGrid gp;
    gp.init(kSurf, 100, 222, grid_fn, &mp);
    gp.set_count(mp.n);
    gp.draw();
    mp.pass[1] = 2;
    n0 = g_lcd_pixels;
    spent = gp.draw_some(1 << 20);
    CHECK_EQ(spent > 0 && spent < 224 * 40 / 2, true);
    CHECK_EQ(g_lcd_pixels - n0, unsigned(spent));
    const auto pdelta = snap();
    lcd::fill(kBase);
    kit::ResultGrid gq;
    gq.init(kSurf, 100, 222, grid_fn, &mp);
    gq.set_count(mp.n);
    gq.draw();
    CHECK_EQ(changed_in(pdelta, snap(), 0, 240), 0);
    // A Skip cell's strike is in the cost model, on both paths. Row 0 is 26 px (a 25 px verdict part, so the 16 px label): its
    // first cell is 84 px wide ("5V" is 16 px, a strike of 18). The verdict-only repaint costs the cell's area plus the strike.
    mp.pass[0] = 3;
    n0 = g_lcd_pixels;
    spent = gp.draw_some(1 << 20);
    CHECK_EQ(spent, 84 * 25 + 18);
    CHECK_EQ(g_lcd_pixels - n0, unsigned(spent));
    // The whole row of a fresh grid (the first piece of a 1 px budget) costs the row's area plus the same strike.
    lcd::fill(kBase);
    kit::ResultGrid gs;
    gs.init(kSurf, 100, 222, grid_fn, &mp);
    gs.set_count(mp.n);
    n0 = g_lcd_pixels;
    spent = gs.draw_some(1);
    CHECK_EQ(spent, 224 * 26 + 18);
    CHECK_EQ(g_lcd_pixels - n0, unsigned(spent));
    // A budget that fits the row's area but not its strike defers it when strict.
    lcd::fill(kBase);
    kit::ResultGrid gt;
    gt.init(kSurf, 100, 222, grid_fn, &mp);
    gt.set_count(mp.n);
    gt.draw_some(224 * 26, -1, true);
    CHECK_EQ(gt.pending(), true);
    CHECK_EQ(px(100, 105), kBase);                      // row 0 waits (the same budget without the strike would paint it)
    lcd::fill(kBase);
    kit::ResultGrid gu;
    mp.pass[0] = 0;
    gu.init(kSurf, 100, 222, grid_fn, &mp);
    gu.set_count(mp.n);
    gu.draw_some(224 * 26, -1, true);
    CHECK_EQ(px(100, 105) != kBase, 1);
}

namespace {
// Rows of 1..5 labelled cells; the cells before `run` (counted over all rows) are Pass, `run` is Running, the rest Pending.
struct DotModel {
    int rows = 0;
    uint8_t n[16] = {};
    int run = 0;
    bool cur = false;   // a finished cell shows its current (its row grows taller: the shape changes, not the core)
    int frame = -1;     // this cell reads Running whatever its verdict (an outline landing on a finished cell)
    int cell0(int row) const { int c = 0; for (int i = 0; i < row; i++) c += n[i]; return c; }
};
void dot_fn(void *ctx, int i, kit::ResultRowSpec &out) {
    static const char *const kLabels[5] = {"5V", "9V", "12V", "15V", "20V"};
    auto *m = static_cast<DotModel *>(ctx);
    out.label = "Row";
    out.n = m->n[i];
    out.section = i == 2;
    const int base = m->cell0(i);
    for (int k = 0; k < out.n; k++) {
        const int g = base + k;
        out.cells[k] = {g == m->frame ? kit::Verdict::Running : g < m->run ? kit::Verdict::Pass : g == m->run ? kit::Verdict::Running : kit::Verdict::Pending, kLabels[(g + k) % 5], m->cur && g < m->run ? "1.5A" : ""};
    }
}
}  // namespace

// sync_dots: the outline leaves the cell that was under test and lands on the one that is, for a rim each (a cell's worth when
// the rim touches the label), with no budget and no repaint of the rest; once the window has followed and draw_some has
// painted the finished cell's verdict, the pixels equal a fresh paint of the same window.
static void test_result_grid_sync_dots() {
    DotModel m;
    m.rows = 6;
    const uint8_t shape[6] = {5, 3, 4, 1, 2, 5};   // every cell count a row of the Running grid can have: 1..5
    for (int i = 0; i < 6; i++) m.n[i] = shape[i];
    int total = 0;
    for (int i = 0; i < 6; i++) total += shape[i];
    auto row_of = [&](int cell) { int c = 0, i = 0; for (; i < m.rows - 1; i++) { if (cell < c + m.n[i]) break; c += m.n[i]; } return i; };
    kit::ResultGrid g;
    lcd::fill(kBase);
    g.init(kSurf, 100, 222, dot_fn, &m);
    g.set_count(m.rows);
    g.draw();
    CHECK_EQ(one_rim(100, 222) > 0, true);               // one outline on screen, on the running cell
    CHECK_EQ(g.sync_dots(), 0);                          // nothing moved: nothing to do
    for (int step = 1; step < total; step++) {
        m.run = step;
        const int want = row_of(step);
        // 1. the sync alone: the dot has left the old cell and sits on the new one when that row is on screen as it is
        const unsigned n0 = g_lcd_pixels;
        const int spent = g.sync_dots();
        CHECK_EQ(g_lcd_pixels - n0, unsigned(spent));
        CHECK_EQ(spent > 0 && spent < 224 * 26 / 2, true);
        const int rim = one_rim(100, 222);
        CHECK_EQ(g.row_y(want) >= 0 ? rim > 0 : rim == 0, true);
        // 2. then the window scrolls to the row, the rows and cells paint
        g.show(want);
        g.draw_some(1 << 20);
        CHECK_EQ(one_rim(100, 222) > 0, true);
        const auto got = snap();
        lcd::fill(kBase);
        kit::ResultGrid f;
        f.init(kSurf, 100, 222, dot_fn, &m);
        f.set_count(m.rows);
        f.set_first(g.first());
        f.draw();
        CHECK_EQ(changed_in(got, snap(), 0, 240), 0);   // the same pixels as a grid painted fresh
        std::copy(got.begin(), got.end(), g_panel);     // and back to the live grid's panel
    }
}

// The same with finished cells that gain a current (their rows change shape in the very tick the step moves): the dot still
// leaves the old cell and lands on the new one on the sync alone, and never shows twice.
static void test_result_grid_sync_dots_while_rows_change_shape() {
    DotModel m;
    m.rows = 4; m.cur = true;
    const uint8_t shape[4] = {3, 3, 3, 3};
    for (int i = 0; i < 4; i++) m.n[i] = shape[i];
    kit::ResultGrid g;
    lcd::fill(kBase);
    g.init(kSurf, 100, 222, dot_fn, &m);
    g.set_count(m.rows);
    g.draw();
    for (int step = 1; step < 12; step++) {
        m.run = step;
        const int want = step / 3;
        g.sync_dots();
        const int on = one_rim(100, 222);
        CHECK_EQ(on >= 0, true);                                                 // never a second outline, in the stale rows
        CHECK_EQ(on == 0 && g.row_y(want) >= 0 && g.row_y(want) + 26 <= 222, false);   // and one when its row is on screen
        g.show(want);
        g.draw_some(1 << 20);
        CHECK_EQ(one_rim(100, 222) > 0, true);
    }
}

// The frame lands on finished (passed) cells and leaves them, with or without a draw_some between the moves: once the frame is
// gone and draw_some has run, the pixels equal a fresh paint (the frame's wipe never leaves the ground colour on a green fill).
static void test_result_grid_frame_on_passed_cells() {
    DotModel m;
    m.rows = 3; m.run = 100;   // every cell passed
    for (int i = 0; i < 3; i++) m.n[i] = 4;
    for (int between = 0; between < 2; between++) {
        kit::ResultGrid g;
        lcd::fill(kBase);
        m.frame = -1;
        g.init(kSurf, 100, 222, dot_fn, &m);
        g.set_count(m.rows);
        g.draw();
        const auto fresh = snap();
        for (int f : {1, 6, 2, -1}) {
            m.frame = f;
            g.sync_dots();
            if (between) g.draw_some(1 << 20);
        }
        g.draw_some(1 << 20);
        CHECK_EQ(changed_in(snap(), fresh, 0, 240), 0);
    }
}

// The outline lands on a cell that was finished (a finished cell gets the outline): the sync draws the outline
// only, so the cell's verdict must still repaint (its fill leaves for the Running look) and the pixels equal a fresh paint.
static void test_result_grid_dot_lands_on_a_finished_cell() {
    DotModel m;
    m.rows = 2; m.n[0] = 5; m.n[1] = 3; m.run = 6;
    kit::ResultGrid g;
    lcd::fill(kBase);
    g.init(kSurf, 100, 222, dot_fn, &m);
    g.set_count(m.rows);
    g.draw();
    m.run = 2;                                         // a Pass cell is under test again
    g.sync_dots();
    g.draw_some(1 << 20);
    const auto got = snap();
    lcd::fill(kBase);
    kit::ResultGrid f;
    f.init(kSurf, 100, 222, dot_fn, &m);
    f.set_count(m.rows);
    f.draw();
    CHECK_EQ(changed_in(got, snap(), 0, 240), 0);
}

// A field lays out cells, not bytes: the two-byte degree sign takes one cell, so a right-aligned reading ends on the field's
// last cell (the Lines VREF row ended a cell short), a changed digit repaints one cell, and a shorter left-aligned text
// leaves nothing behind.
static void test_field_counts_glyphs() {
    const std::string_view deg = "0.00V 33\xC2\xB0" "C", deg2 = "0.00V 34\xC2\xB0" "C";
    const int x0 = 10, y0 = 100, adv = kSmall.adv, end = x0 + 12 * adv;
    lcd::fill(kBase);
    Field f;
    f.init(kSurf, kSmall, x0, y0, 12, Align::Right, kText, kBase);
    f.draw(deg);
    CHECK_EQ(ink_in(end - adv, end, y0, y0 + kSmall.height, kBase) > 0, true);   // "C" in the last cell
    CHECK_EQ(ink_in(x0, x0 + 2 * adv, y0, y0 + kSmall.height, kBase), 0);       // two blank cells ahead of 10 glyphs
    const auto before = snap();
    f.draw(deg2);
    int cols = 0;
    for (int x = 0; x < 240; x++) {
        bool any = false;
        for (int y = y0; y < y0 + kSmall.height; y++) any = any || g_panel[y * 240 + x] != before[y * 240 + x];
        cols += any;
    }
    CHECK_EQ(cols > 0 && cols <= adv, true);   // only the "3" -> "4" cell
    const auto diffed = snap();
    lcd::fill(kBase);
    Field fresh;
    fresh.init(kSurf, kSmall, x0, y0, 12, Align::Right, kText, kBase);
    fresh.draw(deg2);
    CHECK_EQ(changed_in(diffed, snap(), 0, 240), 0);
    // left-aligned: "33°C" then "5V" blanks the old cells 2..3
    lcd::fill(kBase);
    Field l;
    l.init(kSurf, kSmall, x0, y0, 6, Align::Left, kText, kBase);
    l.draw("33\xC2\xB0" "C");
    CHECK_EQ(ink_in(x0 + 3 * adv, x0 + 4 * adv, y0, y0 + kSmall.height, kBase) > 0, true);
    l.draw("5V");
    CHECK_EQ(ink_in(x0 + 2 * adv, x0 + 6 * adv, y0, y0 + kSmall.height, kBase), 0);
}

// The dot leader's dots stay 2 x 2 under the landscape stretch (stretched fills made every few a 3 px dash).
static void test_leader_dots_native() {
    ContentViewport viewport({0, 16, 240, 208}, 208, 240);
    std::fill(std::begin(g_panel), std::end(g_panel), kBase);
    kit::draw_leader(Surface{0, 0, 208, 240}, 30, 200, 100);
    int dots = 0, bad = 0;
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 240; x++) {
            if (px(x, y) == kBase || (x && px(x - 1, y) != kBase) || (y && px(x, y - 1) != kBase)) continue;
            ++dots;   // a dot's top-left pixel: it must be exactly 2 x 2
            const bool ok = px(x + 1, y) != kBase && px(x + 2, y) == kBase && px(x, y + 1) != kBase && px(x, y + 2) == kBase;
            bad += !ok;
        }
    CHECK_EQ(dots > 10, true);
    CHECK_EQ(bad, 0);
}

static void test_hero() {
    Field f;
    kit::HeroSpec h;
    h.digits = &kBig;
    h.x = 196; h.y = 54; h.chars = 5; h.color = kVolt; h.unit = "V";
    lcd::fill(kBase);
    kit::draw_hero(kSurf, f, h, "5.08", true);
    CHECK_EQ(ink_in(196 - 5 * 24, 196, 54, 84, kBase) > 0, 1);   // the digit box
    CHECK_EQ(ink_in(199, 215, 54, 90, kBase) > 0, 1);            // the unit behind it, 3 px gap
    CHECK_EQ(ink_in(197, 199, 54, 90, kBase), 0);                // ... and the gap stays untouched
    CHECK_EQ(ink_in(0, 196 - 5 * 24, 54, 84, kBase), 0);
    // Only the changed characters repaint.
    const auto before = snap();
    kit::draw_hero(kSurf, f, h, "5.09");
    int cols = 0;
    for (int x = 0; x < 240; x++) {
        bool any = false;
        for (int y = 54; y < 90; y++) any = any || g_panel[y * 240 + x] != before[y * 240 + x];
        cols += any;
    }
    CHECK_EQ(cols > 0 && cols <= 24, 1);
    const auto same = snap();
    kit::draw_hero(kSurf, f, h, "5.09");
    CHECK_EQ(changed_in(same, snap(), 0, 240), 0);
}

// The fine hero: the mV digits past the box and the unit run on in font 24 behind it; only changed tail cells repaint, a cell
// count change moves the unit, and a plain value erases the tail and puts the unit back at its place.
static void test_hero_tail() {
    Field f;
    kit::HeroTail t;
    kit::HeroSpec h;
    h.digits = &kBig;
    h.x = 102; h.y = 54; h.chars = 4; h.color = kVolt; h.unit = "V";
    const int ty = 54 + kBig.ascent - kMid.ascent;
    lcd::fill(kBg);
    kit::draw_hero(kSurf, f, t, h, "7.253", true);
    CHECK_EQ(int(t.n), 2);
    CHECK_EQ(ink_in(6, 102, 54, 84, kBg) > 0, 1);         // "7.25"
    CHECK_EQ(ink_in(102, 114, ty, ty + 24, kBg) > 0, 1);   // "3"
    CHECK_EQ(ink_in(114, 126, ty, ty + 24, kBg) > 0, 1);   // "V"
    CHECK_EQ(ink_in(126, 240, 54, 90, kBg), 0);
    const auto cols = [](const std::vector<uint16_t> &a, int x0, int x1) {
        int n = 0;
        for (int y = 0; y < 240; y++)
            for (int x = x0; x < x1; x++) n += a[y * 240 + x] != g_panel[y * 240 + x];
        return n;
    };
    const auto before = snap();
    kit::draw_hero(kSurf, f, t, h, "7.254");               // one tail cell
    CHECK_EQ(cols(before, 0, 102), 0);
    CHECK_EQ(cols(before, 102, 114) > 0, true);
    CHECK_EQ(cols(before, 114, 240), 0);
    kit::draw_hero(kSurf, f, t, h, "20.043");              // two tail digits: the unit moves one cell on
    CHECK_EQ(int(t.n), 3);
    CHECK_EQ(ink_in(126, 138, ty, ty + 24, kBg) > 0, 1);
    CHECK_EQ(ink_in(138, 240, 54, 90, kBg), 0);
    kit::draw_hero(kSurf, f, t, h, "20.0");                // plain again: the tail goes, the unit sits 3 px behind the box
    CHECK_EQ(int(t.n), 0);
    CHECK_EQ(ink_in(102, 105, 54, 90, kBg), 0);
    CHECK_EQ(ink_in(105, 117, ty, ty + 24, kBg) > 0, 1);
    CHECK_EQ(ink_in(117, 240, 54, 90, kBg), 0);
}

namespace {
struct ColModel { bool pill = false; };
void col_fn(void *ctx, int i, bool, kit::RowSpec &out) {
    const auto *m = static_cast<ColModel *>(ctx);
    out.marker = kit::Marker::Radio;
    out.text = "Clone 123";
    out.col2 = i == 0 ? std::string_view("50V 5A") : std::string_view();
    if (m->pill && i == 0) { out.tail = "ARMED"; out.tail_color = kCaution; out.tail_tint = kCautionT; }
}
}  // namespace

static void test_col2_and_pill() {
    ColModel m;
    lcd::fill(kBase);
    kit::RowList l;
    l.init(kSurf, kit::kBodyY, col_fn, &m);
    l.set_count(2); l.select(1); l.draw(1);
    const int y0 = kit::kBodyY;
    // col2 sits right of x104; a 9-char name ends by x100, the gap stays clear
    CHECK_EQ(ink_in(104, 150, y0 + 2, y0 + 24, kBg) > 0, 1);
    CHECK_EQ(ink_in(100, 104, y0 + 2, y0 + 24, kBg), 0);
    CHECK_EQ(ink_in(28, 100, y0 + 2, y0 + 24, kBg) > 0, 1);
    // the second row has no col2: its name runs on past x104
    CHECK_EQ(ink_in(110, 190, y0 + 26 + 2, y0 + 26 + 24, kBg) > 0, 1);
    // a pill tail: tint behind the text, right edge at kit::kTailX
    m.pill = true;
    l.invalidate(); l.draw(2);
    CHECK_EQ(px(kit::kTailX - 37, y0 + 13), kCautionT);
    CHECK_EQ(ink_in(kit::kTailX + 1, 224, y0 + 2, y0 + 24, kBg), 0);
    // same content again paints nothing
    const auto same = snap();
    l.draw(3);
    CHECK_EQ(changed_in(same, snap(), 0, 240), 0);
}

static void test_draw_key_slot_arrows() {
    // Vertical navigation arrows render as upright triangles (▲ / ▼) in both vertical (column == true) and
    // horizontal (column == false) panels so they match vertical list scrolling rather than pointing sideways.
    struct Case { Surface s; PanelEdge edge; TextDir dir; };
    const Case cases[] = {
        {{224, 70, 16, 58}, PanelEdge::Right, TextDir::Ccw},
        {{0, 54, 16, 58}, PanelEdge::Left, TextDir::Cw},
        {{70, 0, 58, 16}, PanelEdge::Top, TextDir::Ccw},
        {{54, 224, 58, 16}, PanelEdge::Bottom, TextDir::Cw},
    };
    for (const Case &c : cases) {
        for (const bool active : {true, false}) {
            const uint16_t want_ink = active ? kAccent : kInk2;
            for (const bool is_up : {true, false}) {
                lcd::fill(kBase);
                const SlotLabel lab{is_up ? kUp : kDn, "", "", false};
                kit::draw_key_slot(c.s, c.edge, c.dir, 1, lab, false, false, active);
                int min_x = 240, max_x = -1, min_y = 240, max_y = -1, total_ink = 0;
                for (int y = c.s.y; y < c.s.y + c.s.h; ++y) {
                    for (int x = c.s.x; x < c.s.x + c.s.w; ++x) {
                        const uint16_t p = px(x, y);
                        CHECK_EQ(p != kBase, true);
                        if (p == want_ink &&
                            !(active && ((c.edge == PanelEdge::Right && x == c.s.x) ||
                                         (c.edge == PanelEdge::Left && x == c.s.x + c.s.w - 1) ||
                                         (c.edge == PanelEdge::Bottom && y == c.s.y) ||
                                         (c.edge == PanelEdge::Top && y == c.s.y + c.s.h - 1)))) {
                            min_x = std::min(min_x, x); max_x = std::max(max_x, x);
                            min_y = std::min(min_y, y); max_y = std::max(max_y, y);
                            ++total_ink;
                        }
                    }
                }
                CHECK_EQ(max_x - min_x + 1, 9);
                CHECK_EQ(max_y - min_y + 1, 5);
                CHECK_EQ(total_ink, 25);
                for (int row = 0; row < 5; ++row) {
                    int row_ink = 0;
                    for (int x = min_x; x <= max_x; ++x) row_ink += px(x, min_y + row) == want_ink;
                    const int want = 2 * (is_up ? row : 4 - row) + 1;
                    CHECK_EQ(row_ink, want);
                }
                // lit -> dim by the arrow alone: the same pixels as the whole slot, and nothing outside the triangle's box is written
                const SlotLabel dim{is_up ? kUp : kDn, "", "", true};
                kit::draw_key_slot(c.s, c.edge, c.dir, 1, dim, false, false, active);
                const auto whole = snap();
                kit::draw_key_slot(c.s, c.edge, c.dir, 1, lab, false, false, active);
                kit::draw_key_slot(c.s, c.edge, c.dir, 1, dim, false, false, active, true);
                CHECK_EQ(changed_in(whole, snap(), 0, 240), 0);
                lcd::fill(kBase);
                kit::draw_key_slot(c.s, c.edge, c.dir, 1, dim, false, false, active, true);
                int written = 0;
                for (int y = 0; y < 240; ++y) for (int x = 0; x < 240; ++x) written += px(x, y) != kBase;
                CHECK_EQ(written, 45);
            }
        }
    }
}

// A key with nothing to do here has a blank cell: holding it lights nothing (a held Back on the Home ring).
static void test_blank_key_slot_does_not_light() {
    const Surface cell{224, 186, 16, 54};
    const SlotLabel blank{"", "", "", false}, back{"Back", "", "", false};
    for (const bool active : {true, false}) {
        lcd::fill(kBase);
        kit::draw_key_slot(cell, PanelEdge::Right, TextDir::Ccw, 3, blank, false, false, active);
        const auto idle = snap();
        kit::draw_key_slot(cell, PanelEdge::Right, TextDir::Ccw, 3, blank, false, true, active);
        CHECK_EQ(changed_in(idle, snap(), 0, 240), 0);
        kit::draw_key_slot(cell, PanelEdge::Right, TextDir::Ccw, 3, back, false, true, active);
        CHECK_EQ(px(230, 188), kCap);   // a key with a word still lights
    }
}

static void test_option_c_active_states() {
    auto count_col = [](int xa, int xb, int ya, int yb, uint16_t col) {
        int n = 0;
        for (int y = ya; y < yb; ++y)
            for (int x = xa; x < xb; ++x) n += px(x, y) == col;
        return n;
    };
    // 1. draw_key_slot active (teal ground + cyan inner edge + solid OK cap) vs inactive (charcoal + outlined navy [Enter]).
    struct EdgeCase { Surface s; PanelEdge edge; TextDir dir; int edge_x; int edge_y; int body_x; int body_y; };
    const EdgeCase edges[] = {
        {{224, 128, 16, 58}, PanelEdge::Right, TextDir::Ccw, 224, 130, 226, 130},
        {{0, 54, 16, 58}, PanelEdge::Left, TextDir::Cw, 15, 56, 2, 56},
        {{70, 0, 58, 16}, PanelEdge::Top, TextDir::Ccw, 72, 15, 72, 2},
        {{54, 224, 58, 16}, PanelEdge::Bottom, TextDir::Cw, 56, 224, 56, 226},
    };
    const SlotLabel ok_lab{"Enter", "", "", false};
    for (const EdgeCase &e : edges) {
        lcd::fill(kBase);
        kit::draw_key_slot(e.s, e.edge, e.dir, 2, ok_lab, true, false, true);
        CHECK_EQ(px(e.edge_x, e.edge_y), kAccent);
        CHECK_EQ(px(e.body_x, e.body_y), kFocusFill);
        CHECK_EQ(count_col(e.s.x, e.s.x + e.s.w, e.s.y, e.s.y + e.s.h, kCap) > 0, true);

        lcd::fill(kBase);
        kit::draw_key_slot(e.s, e.edge, e.dir, 2, ok_lab, true, false, false);
        CHECK_EQ(px(e.body_x, e.body_y), kBg2);
        CHECK_EQ(count_col(e.s.x, e.s.x + e.s.w, e.s.y, e.s.y + e.s.h, kBar) > 0, true);
        CHECK_EQ(count_col(e.s.x, e.s.x + e.s.w, e.s.y, e.s.y + e.s.h, kAccent) > 0, true);
        CHECK_EQ(count_col(e.s.x, e.s.x + e.s.w, e.s.y, e.s.y + e.s.h, kFocusFill), 0);
    }

    // 2. draw_opp_slot active masthead (navy kBar + 1 px kFocus border + light ink) vs inactive (charcoal + grey ink + rule).
    const Surface mast{0, 0, 16, 64};
    kit::OppCell cell{};
    cell.masthead = true;
    cell.active = true;
    cell.value = "CHARGER";
    cell.value_color = kText;
    cell.dot_count = 3;
    cell.dot_cur = 1;
    lcd::fill(kBase);
    kit::draw_opp_slot(mast, PanelEdge::Left, TextDir::Cw, 0, cell);
    CHECK_EQ(px(1, 1), kBar);
    CHECK_EQ(px(0, 1), kFocus);
    CHECK_EQ(px(15, 1), kFocus);
    CHECK_EQ(px(1, 63), kFocus);
    CHECK_EQ(px(1, 0), kFocus);
    CHECK_EQ(count_col(0, 16, 0, 64, kText) > 0, true);

    cell.active = false;
    cell.value_color = kInk2;
    lcd::fill(kBase);
    kit::draw_opp_slot(mast, PanelEdge::Left, TextDir::Cw, 0, cell);
    CHECK_EQ(px(1, 1), kBg2);
    CHECK_EQ(px(15, 1), kRule);
    CHECK_EQ(px(1, 63), kRule);
    CHECK_EQ(count_col(0, 16, 0, 64, kInk2) > 0, true);
    CHECK_EQ(count_col(0, 16, 0, 64, kAccent), 9);   // only the 3x3 active dot (kFocus == kAccent)

    cell.dot_count = 0;
    lcd::fill(kBase);
    kit::draw_opp_slot(mast, PanelEdge::Left, TextDir::Cw, 0, cell);
    CHECK_EQ(count_col(0, 16, 0, 64, kAccent), 0);

    // The same masthead read bottom-to-top is the mirror image: its end rule is on the top row, the text starts at the bottom.
    cell.active = true;
    cell.value_color = kText;
    cell.dot_count = 3;
    lcd::fill(kBase);
    kit::draw_opp_slot(mast, PanelEdge::Right, TextDir::Ccw, 0, cell);
    CHECK_EQ(px(8, 1), kBar);
    CHECK_EQ(px(8, 63), kFocus);
    CHECK_EQ(px(0, 8), kAccent);   // the content-facing divider is on the Right edge's left side

}

// A list painted fresh with `sel` (-1 = none) after scrolling to `scroll_to`: the reference screens for browse.
static std::vector<uint16_t> fresh_list(Model &m, int scroll_to, int sel) {
    lcd::fill(kBase);
    kit::RowList ref;
    ref.init(kSurf, kit::kBodyY, row_fn, &m);
    ref.set_count(m.n);
    ref.select(scroll_to); ref.draw(1);
    ref.select(sel); ref.invalidate();
    lcd::fill(kBase);
    ref.draw(2);
    return snap();
}

// Browsing a ring page it has not entered: no row is focused. The list paints as if nothing were selected (no tint, no bar,
// no note, every row 26 px) and keeps the selection and window, which light again on entering. Rows above the focus keep
// their pixels both ways.
static void test_row_list_browse() {
    for (const int n : {5, 12}) {
        Model m; fill_model(m, n);
        const int sel = n == 5 ? 2 : 10;
        const auto none = fresh_list(m, sel, -1), lit = fresh_list(m, sel, sel);
        lcd::fill(kBase);
        kit::RowList l;
        l.init(kSurf, kit::kBodyY, row_fn, &m);
        l.set_count(m.n); l.select(sel); l.draw(1);
        CHECK_EQ(snap() == lit, true);
        kit::set_browse(true);
        l.draw(2);
        CHECK_EQ(snap() == none, true);
        CHECK_EQ(l.selected(), sel);
        const int top = l.state().offset;
        const int16_t y_above = static_cast<int16_t>(kit::kBodyY + 1);   // the window's first row, above the focus
        gfx_fill(kSurf, 100, y_above, 10, 10, kError);
        kit::set_browse(false);
        l.draw(3);
        CHECK_EQ(l.state().offset, top);
        CHECK_EQ(px(100, y_above), kError);   // not repainted
        gfx_fill(kSurf, 100, y_above, 10, 10, kBg);
        CHECK_EQ(snap() == lit, true);
        kit::set_browse(true);
        const unsigned before = g_lcd_pixels;
        l.draw(4);
        l.draw(5);   // idle
        CHECK_EQ(snap() == none, true);
        // At most the window from the focused slot down (the rows below it move up 14 px) and the 14 px strip under it.
        const unsigned from_focus = static_cast<unsigned>(224 * ((l.visible() - (sel - top)) * 26 + 14));
        CHECK_EQ(g_lcd_pixels - before <= from_focus + 2u * ListView::kBarW * 240u, true);   // + track and thumb
        kit::set_browse(false);
    }
}

// Browse takes the focus off the ActionCell too: an idle cell reads as one not under the cursor.
static void test_action_cell_browse() {
    kit::ActionCell a;
    a.init(kSurf, 156, 64);
    lcd::fill(kBase);
    a.draw_idle("START", "no load on the port", nullptr, false);
    const auto unfocused = snap();
    a.invalidate();
    lcd::fill(kBase);
    kit::set_browse(true);
    a.draw_idle("START", "no load on the port");
    CHECK_EQ(snap() == unfocused, true);
    kit::set_browse(false);
    a.draw_idle("START", "no load on the port");
    CHECK_EQ(px(8, 156), kTicketFrame);
}

// The rail's last cell with the PC-link icon: the widest last-cell text ("D+ 3.30V") in the narrowest lens still renders whole
// (as many ink pixels as in a roomy cell) on every edge and text direction, and the hourglass sand shows in the cell.
static void test_rail_link_cell_fits() {
    auto count = [](uint16_t col) {
        int n = 0;
        for (int i = 0; i < 240 * 240; ++i) n += g_panel[i] == col;
        return n;
    };
    const PanelEdge edges[4] = {PanelEdge::Left, PanelEdge::Top, PanelEdge::Right, PanelEdge::Bottom};
    for (const PanelEdge e : edges)
        for (const TextDir dir : {TextDir::Cw, TextDir::Ccw})
            for (const int16_t len : {int16_t{58}, int16_t{62}}) {   // the last cell: 58 beside a wide masthead, else 62
                const bool col = panel_is_column(e);
                const Surface tight = col ? Surface{0, 0, 16, len} : Surface{0, 0, len, 16};
                const Surface roomy = col ? Surface{0, 0, 16, 160} : Surface{0, 0, 160, 16};
                kit::OppCell c{};
                c.tag = "D+ ";
                c.value = "3.30V";
                lcd::fill(kBase);
                kit::draw_opp_slot(roomy, e, dir, 3, c);
                const int want_val = count(kInk), want_tag = count(kDim);
                CHECK_EQ(want_val > 5 && want_tag > 2, true);
                c.link = pclink::State::Power;   // socket in kInk2: the text inks stay countable
                lcd::fill(kBase);
                kit::draw_opp_slot(tight, e, dir, 3, c);
                CHECK_EQ(count(kInk), want_val);
                int socket_full = 0;
                for (int y = 0; y < kIconSize; ++y)
                    for (int x = 0; x < kIconSize; ++x) socket_full += icon_alpha(Icon::Socket, y, x) == 3;
                CHECK_EQ(count(kDim), want_tag + socket_full);   // kInk2 == kDim: full socket pixels share the tag ink on tight cell
                c.link = pclink::State::Shell;
                lcd::fill(kBase);
                kit::draw_opp_slot(tight, e, dir, 3, c);
                CHECK_EQ(count(kFocus) > 2, true);   // the sand
                // Nothing leaves the cell's own surface.
                int stray = 0;
                for (int y = 0; y < 240; ++y)
                    for (int x = 0; x < 240; ++x) stray += g_panel[y * 240 + x] != kBase && (x >= tight.w || y >= tight.h);
                CHECK_EQ(stray, 0);
            }
}

// The link icon is upright for the reader on every rail edge and text direction (it never turns with the rail's text):
// the 12x12 window in the dump is the mask row for row.
static void test_rail_link_icon_upright() {
    const PanelEdge edges[4] = {PanelEdge::Left, PanelEdge::Top, PanelEdge::Right, PanelEdge::Bottom};
    struct Case { pclink::State st; Icon icon; uint16_t ink; };
    const Case cases[2] = {{pclink::State::Power, Icon::Socket, kInk2}, {pclink::State::Host, Icon::Monitor, kInk}};
    for (const PanelEdge e : edges)
        for (const TextDir dir : {TextDir::Cw, TextDir::Ccw})
            for (const Case &k : cases) {
                const bool col = panel_is_column(e);
                const Surface s = col ? Surface{0, 0, 16, 62} : Surface{0, 0, 62, 16};
                kit::OppCell c{};
                c.link = k.st;
                lcd::fill(kBase);
                kit::draw_opp_slot(s, e, dir, 3, c);
                int found = 0;
                uint16_t ink_pal[4];
                icon_palette(k.ink, kBg2, ink_pal);
                for (int y0 = 0; y0 + kIconSize <= s.h; ++y0)
                    for (int x0 = 0; x0 + kIconSize <= s.w; ++x0) {
                        bool same = true;
                        for (int y = 0; y < kIconSize && same; ++y)
                            for (int x = 0; x < kIconSize; ++x)
                                if (g_panel[(y0 + y) * 240 + x0 + x] != ink_pal[icon_alpha(k.icon, y, x)]) { same = false; break; }
                        found += same;
                    }
                if (found != 1) std::printf("  link icon %d edge %d dir %d: %d upright matches\n", static_cast<int>(k.icon), static_cast<int>(e), static_cast<int>(dir), found);
                CHECK_EQ(found, 1);
            }
    // Bottom horizontal rail anchors icon at male-plug end (x=1..12) with left-to-right text strictly to its right.
    {
        const Surface s{0, 0, 62, 16};
        kit::OppCell c{};
        c.tag = "D+ ";
        c.value = "3.30V";
        c.link = pclink::State::Power;
        lcd::fill(kBase);
        kit::draw_opp_slot(s, PanelEdge::Bottom, TextDir::Ccw, 3, c);
        int icon_min_x = 999, icon_max_x = -1, text_min_x = 999;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 62; ++x) {
                const uint16_t pxv = g_panel[y * 240 + x];
                if (x >= 1 && x <= 12 && pxv == kInk2) { icon_min_x = std::min(icon_min_x, x); icon_max_x = std::max(icon_max_x, x); }
                if (pxv == kInk) text_min_x = std::min(text_min_x, x);
            }
        CHECK_EQ(icon_min_x >= 1 && icon_max_x <= 12, true);
        CHECK_EQ(text_min_x >= 14, true);
    }
}

// A chip (solid or outlined) is its native width and the height of its mapped box in every rotation, all four edges whole: a
// landscape viewport squeezes 240 rows into 208, so a stretched 1 px edge could map to no row at all. Every y over a full
// squeeze period is tried.
// A short chip painted over a long one (the caller's ground first, the chip as its hole) leaves nothing of the long one.
static void test_chip_native_in_every_rotation() {
    const Rect dests[4] = {{16, 0, 208, 240}, {0, 16, 240, 208}, {0, 0, 208, 240}, {0, 16, 240, 208}};   // rotations 0..3
    const Surface s{0, 0, 208, 240};
    constexpr uint16_t kFrame = 0xF800, kFill = 0x07E0, kShort = 0x001F, kInkC = 0xFFFF, kGround = 0x2222;
    // The bounding box of colour c; true when it is exactly w x h and its four edges are all c.
    const auto whole_box = [](uint16_t c, int w, int h) {
        int l = 240, r = -1, t = 240, b = -1;
        for (int y = 0; y < 240; y++)
            for (int x = 0; x < 240; x++)
                if (px(x, y) == c) { l = std::min(l, x); r = std::max(r, x); t = std::min(t, y); b = std::max(b, y); }
        if (r < 0 || r - l + 1 != w || b - t + 1 != h) return false;
        for (int x = l; x <= r; x++) if (px(x, t) != c || px(x, b) != c) return false;
        for (int y = t; y <= b; y++) if (px(l, y) != c || px(r, y) != c) return false;
        return true;
    };
    for (int r = 0; r < 4; ++r)
        for (int16_t y = 60; y < 76; ++y) {
            ContentViewport viewport(dests[r], 208, 240);
            const int h = ContentViewport::mapped_rect({20, y, 1, kit::kChipH}).h;   // 14, or 12..13 under the squeeze
            std::fill(std::begin(g_panel), std::end(g_panel), kBase);
            const int wf = kit::draw_chip_frame(s, 20, y, "EPR", kFrame, kInkC, kBg);
            const bool frame_ok = whole_box(kFrame, wf, h);
            std::fill(std::begin(g_panel), std::end(g_panel), kBase);
            const int ws = kit::draw_chip(s, 20, y, "PD3.x", kFill, kInkC);
            const bool solid_ok = whole_box(kFill, ws, h);
            {   // it hangs from its mapped origin like text, so a chip column keeps the key column's left edge
                const Rect o = ContentViewport::native_rect({20, y, 1, 1});
                int l = 240, t = 240;
                for (int i = 0; i < 240 * 240; i++)
                    if (g_panel[i] == kFill) { l = std::min(l, i % 240); t = std::min(t, i / 240); }
                if (l != o.x || t != o.y) std::printf("  rotation %d y %d: chip at %d,%d, origin %d,%d\n", r, y, l, t, o.x, o.y);
                CHECK_EQ(l, o.x);
                CHECK_EQ(t, o.y);
            }
            if (!frame_ok || !solid_ok) std::printf("  rotation %d y %d: outline %d solid %d\n", r, y, frame_ok, solid_ok);
            CHECK_EQ(frame_ok, true);
            CHECK_EQ(solid_ok, true);
            std::fill(std::begin(g_panel), std::end(g_panel), kBase);
            const kit::Box band{0, static_cast<int16_t>(y - 6), 208, 26};
            gfx_fill(s, band.x, band.y, band.w, band.h, kGround);
            kit::draw_chip(s, 20, y, "PD3.x 100W", kFill, kInkC);
            const int16_t sw = static_cast<int16_t>(badge_text_bounds(kLabelFont, "PD").w + 8);
            const kit::Box hole{20, y, sw, kit::kChipH};
            kit::fill_except(s, band, &hole, 1, kGround);
            kit::draw_chip(s, 20, y, "PD", kShort, kInkC);
            int left = 0;
            for (int i = 0; i < 240 * 240; i++) left += g_panel[i] == kFill;
            if (left) std::printf("  rotation %d y %d: %d px of the long chip left\n", r, y, left);
            CHECK_EQ(left, 0);
        }
}

// A chip row that shrinks wipes the old tail with a plain fill at chip height: under the squeeze the chip ends with its
// mapped rows, so the fill takes all of it.
static void test_chip_tail_erase() {
    const Surface s{0, 0, 208, 240};
    constexpr uint16_t kFill = 0x07E0, kShort = 0x001F, kInkC = 0xFFFF;
    for (int16_t y = 120; y < 136; ++y) {   // rotations 1 and 3 share the landscape map
            ContentViewport viewport({0, 16, 240, 208}, 208, 240);
            std::fill(std::begin(g_panel), std::end(g_panel), kBg);
            kit::draw_chip(s, 20, y, "PD3.x 100W", kFill, kInkC);
            const int w = kit::draw_chip(s, 20, y, "PD", kShort, kInkC);
            gfx_fill(s, static_cast<int16_t>(20 + w), y, static_cast<int16_t>(208 - 20 - w), kit::kChipH, kBg);
            int left = 0;
            for (int i = 0; i < 240 * 240; i++) left += g_panel[i] == kFill;
            if (left) std::printf("  y %d: %d px of the long chip left\n", y, left);
            CHECK_EQ(left, 0);
    }
}

// A squeeze drops rows under a chip, and whatever is painted below starts at the chip's logical bottom: the chip must end
// there too, its frame closed and its word whole (the Cable heading's EPR and USB4 80G chips had no bottom edge).
static void test_chip_frame_closed_in_landscape() {
    const Surface s{0, 0, 208, 240};
    constexpr uint16_t kFrameC = 0x07E0, kInkC = 0xF800, kBelow = 0x001F;
    for (const char *word : {"EPR", "USB4 80G", "chg"}) {
        std::fill(std::begin(g_panel), std::end(g_panel), kBase);
        kit::draw_chip_frame(s, 20, 40, word, kFrameC, kInkC, kBg);
        int native_ink = 0;   // the word's pixels unsqueezed (every blend of the ink over kBg has red)
        for (int i = 0; i < 240 * 240; i++) native_ink += g_panel[i] != kBase && g_panel[i] != kFrameC && g_panel[i] != kBg;
        for (int16_t y = 0; y < 60; ++y) {
            ContentViewport viewport({0, 16, 240, 208}, 208, 240);
            std::fill(std::begin(g_panel), std::end(g_panel), kBase);
            const int w = kit::draw_chip_frame(s, 20, y, word, kFrameC, kInkC, kBg);
            gfx_fill(s, 0, static_cast<int16_t>(y + kit::kChipH), 208, 20, kBelow);
            const Rect m = ContentViewport::mapped_rect({20, y, static_cast<int16_t>(w), kit::kChipH});
            int open = 0, ink = 0;
            for (int x = 0; x < w; x++) open += (px(m.x + x, m.y) != kFrameC) + (px(m.x + x, m.y + m.h - 1) != kFrameC);
            for (int r = 1; r + 1 < m.h; r++) open += (px(m.x, m.y + r) != kFrameC) + (px(m.x + w - 1, m.y + r) != kFrameC);
            for (int i = 0; i < 240 * 240; i++)
                ink += g_panel[i] != kBase && g_panel[i] != kFrameC && g_panel[i] != kBg && g_panel[i] != kBelow;
            if (open || ink != native_ink) std::printf("  %s y %d: %d frame px open, ink %d of %d\n", word, y, open, ink, native_ink);
            CHECK_EQ(open, 0);
            CHECK_EQ(ink, native_ink);
        }
    }
}

// The Diagnosis stamp's fail cell (a label-less 20 x 20 VerdictCell) draws the icon table's 12 px cross, native and whole, in
// every rotation.
static void test_stamp_cross_is_the_icon() {
    const Rect dests[4] = {{16, 0, 208, 240}, {0, 16, 240, 208}, {0, 0, 208, 240}, {0, 16, 240, 208}};
    const Surface s{0, 0, 208, 240};
    const kit::VerdictStyle st = kit::verdict_style(kit::Verdict::Fail);
    uint16_t pal[4];
    icon_palette(st.ink, st.fill, pal);
    for (int r = 0; r < 4; ++r) {
        ContentViewport viewport(dests[r], 208, 240);
        std::fill(std::begin(g_panel), std::end(g_panel), kBase);
        kit::draw_verdict(s, 4, 30, 20, 20, kit::Verdict::Fail, "", kBg);
        const Rect cell = ContentViewport::native_rect({4, 30, 20, 20});
        const Rect m{static_cast<int16_t>(cell.x + 4), static_cast<int16_t>(cell.y + 4), kIconSize, kIconSize};   // centred in the cell
        int bad = 0;
        for (int y = 0; y < kIconSize; y++)
            for (int x = 0; x < kIconSize; x++)
                bad += px(m.x + x, m.y + y) != pal[icon_alpha(Icon::Cross, y, x)];
        if (bad) std::printf("  stamp cross rotation %d: %d px off the icon\n", r, bad);
        CHECK_EQ(bad, 0);
        // the cell itself is a native 20 x 20 square of the fail fill round the glyph, like a row marker
        int outside = 0, hole = 0;
        for (int y = 0; y < 240; y++)
            for (int x = 0; x < 240; x++) {
                const bool in = x >= cell.x && x < cell.x + 20 && y >= cell.y && y < cell.y + 20;
                const bool glyph = x >= m.x && x < m.x + kIconSize && y >= m.y && y < m.y + kIconSize;
                if (!in) outside += px(x, y) == st.fill;
                else if (!glyph) hole += px(x, y) != st.fill;
            }
        if (outside || hole) std::printf("  stamp cell rotation %d: %d fill px outside, %d holes\n", r, outside, hole);
        CHECK_EQ(outside, 0);
        CHECK_EQ(hole, 0);
    }
}

// A unit-coloured tail splits into runs: each quantity (number + its V, A or W) is one run in its unit's colour, the rest plain.
std::string runs_of(std::string_view s) {
    std::string out;
    for (std::size_t at = 0; at < s.size();) {
        char u = 0;
        const std::size_t end = kit::unit_run(s, at, u);
        out += "[" + std::string(s.substr(at, end - at)) + (u ? std::string(1, u) : "") + "]";
        at = end;
    }
    return out;
}

void test_unit_runs() {
    CHECK_STR(runs_of("5-20V 3.2A").c_str(), "[5-20VV][ ][3.2AA]");
    CHECK_STR(runs_of("12V3A").c_str(), "[12VV][3AA]");
    CHECK_STR(runs_of("5-20V 60W").c_str(), "[5-20VV][ ][60WW]");
    CHECK_STR(runs_of("more than 5V").c_str(), "[more than ][5VV]");
    CHECK_STR(runs_of("USB 3.2 Gen2").c_str(), "[USB 3.2 Gen2]");   // no unit letter: one plain run
}

namespace {
// The Running window bar (portrait, no viewport): the band, its kOk ends, the tick and the needle land on their columns; nothing
// repaints until the model or the needle's column moves; a budget below the bar waits; a new scale counts, the same one does not.
void test_window_bar() {
    std::fill(std::begin(g_panel), std::end(g_panel), kBase);
    constexpr int16_t X = 6, Y = 125, Wd = 196, H = 8;
    kit::WindowBar bar;
    bar.bind(kSurf, X, Y, Wd, H);
    kit::BarModel m;
    m.lo_mv = 8000; m.hi_mv = 10000; m.band_lo = 8550; m.band_hi = 9450; m.n = 1; m.mv[0] = 9000; m.ink[0] = kFocus;
    bar.set(m);
    bar.needle(9300, kVolt);
    CHECK_EQ(bar.paint(Wd * H - 1), 0);          // the whole bar or nothing
    CHECK_COND(bar.pending());
    CHECK_EQ(bar.paint(1 << 20), Wd * H);
    CHECK_COND(!bar.pending());
    CHECK_EQ(bar.paint(1 << 20), 0);             // nothing moved
    const int row = Y + 1;
    const auto col = [&](int mv) { return X + kit::bar_col(mv, m.lo_mv, m.hi_mv, Wd); };
    CHECK_EQ(px(col(8550), row), kOk);
    CHECK_EQ(px(col(9450), row), kOk);
    CHECK_EQ(px(col(8800), row), kOkT);
    CHECK_EQ(px(col(9000), row), kFocus);
    CHECK_EQ(px(col(9300), row), kVolt);
    CHECK_EQ(px(col(8100), Y + H / 2), kRule);   // the track outside the band
    CHECK_EQ(px(col(8100), Y), kBg);
    CHECK_EQ(px(X - 1, row), kBase);             // nothing left of the box
    bar.needle(9301, kVolt);                      // the same column: no repaint
    CHECK_EQ(bar.paint(1 << 20), 0);
    bar.needle(9700, kError);                     // out of the window: red, and the old column is band again
    CHECK_EQ(bar.paint(1 << 20), 2 * kit::WindowBar::kNeedleW * H);   // only the needle's two places
    CHECK_EQ(px(col(9700), row), kError);
    CHECK_EQ(px(col(9300), row), kOkT);
    CHECK_EQ(bar.rescales(), 0u);
    bar.set(m);
    CHECK_EQ(bar.rescales(), 0u);
    m.hi_mv = 11000;
    bar.set(m);
    CHECK_EQ(bar.rescales(), 1u);
    // out of the scale: clamped to the ends
    CHECK_EQ(kit::bar_col(0, 8000, 10000, Wd), 0);
    CHECK_EQ(kit::bar_col(20000, 8000, 10000, Wd), Wd - 1);
    // landscape: the stretched bar paints whole
    bar.invalidate();
    ContentViewport viewport({0, 16, 240, 208}, 208, 240);
    CHECK_COND(bar.paint(1 << 20) > 0);
    CHECK_COND(!bar.pending());
    // ... and a needle that walks it leaves what one whole paint would, stretched or not
    static uint16_t walked[LCD_WIDTH * LCD_HEIGHT];
    for (int mv = 8300; mv <= 10900; mv += 137) {
        bar.needle(mv, kVolt);
        bar.paint(1 << 20);
        std::copy(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT, walked);
        kit::WindowBar whole;
        whole.bind(kSurf, X, Y, Wd, H);
        whole.set(m);
        whole.needle(mv, kVolt);
        whole.paint(1 << 20);
        CHECK_COND(std::equal(walked, walked + LCD_WIDTH * LCD_HEIGHT, g_panel));
    }
}
} // namespace

// A status that stays floats over the foot of the page (Spoof, Battery, the twin list). A row list ends above it by its geometry:
// the last row, focused and open, keeps its name, tail and note clear of the pill (the landscape squeeze lets the pill touch the
// lowest row of the note's descenders, no more).
static void test_last_row_clears_a_lasting_pill() {
    Model m;
    fill_model(m, 12);
    for (int i = 0; i < 12; i++) m.text[i] = "Copy gjpqy", m.note[i] = "Copy gjpqy gjpqy gjpqy gjp";
    for (const bool wide : {false, true})
        for (const int16_t y : {kit::kBodyY, static_cast<int16_t>(kit::kBodyY + kit::kRowH), kit::kPlaceListY}) {
            std::fill(std::begin(g_panel), std::end(g_panel), kBase);
            kit::RowList l;
            const Surface c = wide ? Surface{0, 0, 208, 240} : Surface{16, 0, 208, 240};
            std::vector<uint16_t> before;
            const auto draw = [&] {
                l.init(c, y, row_fn, &m);
                l.set_count(12);
                l.select(11);
                l.draw(1000);
                before = snap();
                draw_toast(c, FooterTone::Ok, "Same as saved run x65535");
            };
            if (wide) { ContentViewport viewport({0, 16, 240, 208}, 208, 240); draw(); }
            else draw();
            lcd::pill_hold = {};
            int rows = 0;
            for (int py = 0; py < 240; py++) {
                bool lost = false;
                for (int x = wide ? 8 : 24; x < (wide ? 232 : 216); x++) {   // between the focus bar and the scroll lane
                    const uint16_t was = before[py * 240 + x];
                    lost |= was != px(x, py) && was != kFocusFill && was != kBg && was != kBase;
                }
                rows += lost;
            }
            CHECK_EQ(rows <= (wide ? 1 : 0), 1);
        }
}

int main() {
    test_armed_seconds_send_their_digit();
    test_tail_after_a_long_text();
    test_tail_units_repaint();
    test_last_row_clears_a_lasting_pill();
    test_edit_tail();
    test_edit_tail_clears_the_note();
    test_verdict_cell_kind_badge();
    test_window_bar();
    test_unit_runs();
    test_chip_tail_erase();
    test_leader_dots_native();
    test_field_counts_glyphs();
    test_stamp_cross_is_the_icon();
    test_chip_native_in_every_rotation();
    test_rail_link_icon_upright();
    test_rail_link_cell_fits();
    test_draw_key_slot_arrows();
    test_blank_key_slot_does_not_light();
    test_option_c_active_states();
    test_col2_and_pill();
    test_result_row();
    test_result_rows_stream_each_pixel_once();
    test_result_rows_cover_their_box_when_scaled();
    test_result_grid();
    test_result_grid_budgeted();
    test_result_grid_all_verdicts_round_trip();
    test_result_grid_sync_dots();
    test_result_grid_sync_dots_while_rows_change_shape();
    test_result_grid_frame_on_passed_cells();
    test_result_grid_dot_lands_on_a_finished_cell();
    test_hero();
    test_hero_tail();
    test_tables();
    test_progress_rule();
    test_row_list_geometry();
    test_last_row_opens_over_empty_slot();
    test_row_without_note_stays_26();
    test_row_list_caches();
    test_kind_words();
    test_grid_kind_badge_follows_verdicts();
    test_fc_badge();
    test_row_list_browse();
    test_action_cell_browse();
    test_markers();
    test_text_column_follows_markers();
    test_tail_and_chevron();
    test_tails_share_a_right_edge_when_scaled();
    test_blocked_row_reads_on_the_focus_fill();
    test_thumb_and_lane();
    test_verdict_cell();
    test_skip_strike();
    test_skip_strike_in_landscape();
    test_chip_frame_closed_in_landscape();
    test_alert_band();
    test_action_cell();
    test_progress_bar();
    test_kv_and_info();
    return test_report("test_kit");
}
