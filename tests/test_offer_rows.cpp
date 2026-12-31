// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Charger tab's offer rows (SPR / EPR / PPS / AVS) and its headline watts: pure, over PDO values.
#include <algorithm>
#include <string>
#include <vector>
#include "test_util.h"
#include "k2/ui/offer_rows.hpp"

using namespace k2;
#define CHECK(c) CHECK_EQ(int(!!(c)), 1)

static uint32_t fixed(uint32_t mv, uint32_t ma) { return (mv / 50) << 10 | ma / 10; }
static uint32_t pps(uint32_t min_mv, uint32_t max_mv, uint32_t ma) {
    return 3u << 30 | (max_mv / 100) << 17 | (min_mv / 100) << 8 | ma / 50;
}
static uint32_t avs_epr(uint32_t min_mv, uint32_t max_mv, uint32_t w) {
    return 3u << 30 | 1u << 28 | (max_mv / 100) << 17 | (min_mv / 100) << 8 | w;
}
static uint32_t avs_spr15(uint32_t ma) { return 3u << 30 | 2u << 28 | (ma / 10) << 10; }

// Source caps from raw words, by position (a 0 word is an unused slot).
static pd::SourceCaps caps_of(std::initializer_list<uint32_t> raws, bool epr = false) {
    pd::SourceCaps c;
    c.valid = true;
    c.spec_rev = 2;
    c.epr = epr;
    std::size_t i = 0;
    for (uint32_t w : raws) c.pdos[i++] = pd::decode_pdo(w);
    c.num_pdos = uint8_t(i);
    return c;
}

// "PD 5/9V 3A" per row; a dim row gets a leading '~'; the cut and the tail kind are checked apart.
struct Got {
    std::vector<std::string> row;
    std::vector<int> cut;
    std::vector<bool> watts, dim;
    std::size_t widest = 0;
};
static Got rows_of(const pd::SourceCaps &c, std::span<const uint32_t> epr, bool capable, const char *word = "") {
    Got g;
    offers::rows(c, c.num_pdos, epr, capable, word, 19, {&g, [](void *ctx, const offers::Line &l) {
        Got &g = *static_cast<Got *>(ctx);
        g.row.push_back(std::string(l.dim ? "~" : "") + l.key + " " + std::string(l.text));
        g.cut.push_back(l.cut);
        g.watts.push_back(l.tail_watts);
        g.dim.push_back(l.dim);
        g.widest = std::max(g.widest, l.text.size());
    }});
    return g;
}

// The headline watts are the top mode of the live list, never the PDP (user 2026-12-05): ZIMI 50W reads 45W (15V 3A), and 55W once
// a 5 A cable identity lifts PPS 5-11V to 5 A.
static void test_hero_is_the_top_mode() {
    std::array<pd::Pdo, 7> z{};
    const uint32_t words[7] = {fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000), fixed(20000, 2000),
                               pps(5000, 11000, 3000), pps(5000, 20000, 2000)};
    for (std::size_t i = 0; i < z.size(); i++) z[i] = pd::decode_pdo(words[i]);
    CHECK_EQ(offers::top_mode_mw(z), 45000);
    z[5] = pd::decode_pdo(pps(5000, 11000, 5000));
    CHECK_EQ(offers::top_mode_mw(z), 55000);
    CHECK_EQ(offers::top_mode_mw({}), 0);
}

static void test_bank_100w() {
    const pd::SourceCaps c = caps_of({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000),
                                      fixed(20000, 3000), pps(5000, 21000, 3000)});
    const Got g = rows_of(c, {}, false);
    CHECK_EQ(g.row.size(), 4);
    CHECK_STR(g.row[0].c_str(), "PD 5/9/12/15/20V 3A");
    CHECK_STR(g.row[1].c_str(), "~EPR none");
    CHECK_STR(g.row[2].c_str(), "PPS 5-21V 3A");
    CHECK_STR(g.row[3].c_str(), "~AVS none");
    CHECK_EQ(g.cut[0], 13);   // after "5/9/12/15/20V": the current is the tail
    CHECK_EQ(g.cut[2], 5);
    CHECK_EQ(g.cut[1], 0);
}

// The offer in use: its row, and its level's cells when the row holds several.
static void test_the_offer_in_use_is_marked() {
    const pd::SourceCaps c = caps_of({fixed(5000, 3000), fixed(9000, 3000), fixed(15000, 3000), fixed(20000, 5000),
                                      pps(5000, 11000, 5000), pps(5000, 21000, 5000)});
    const uint32_t epr[] = {0, 0, 0, 0, 0, 0, 0, fixed(28000, 5000), avs_epr(15000, 28000, 140)};
    const auto marks = [&](int used) {
        std::string s;
        offers::rows(c, c.num_pdos, epr, true, "", 19, {&s, [](void *ctx, const offers::Line &l) {
            std::string &s = *static_cast<std::string *>(ctx);
            if (l.used) s += std::string(l.key) + " " + std::string(l.text) + " [" + std::string(l.text.substr(l.use_at, l.use_n)) + "]";
        }}, used);
        return s;
    };
    CHECK_STR(marks(-1).c_str(), "");                    // no contract
    CHECK_STR(marks(0).c_str(), "PD 5/9/15V 3A [5]");
    CHECK_STR(marks(1).c_str(), "PD 5/9/15V 3A [9]");
    CHECK_STR(marks(2).c_str(), "PD 5/9/15V 3A [15]");
    CHECK_STR(marks(3).c_str(), "PD 20V 5A []");         // alone in its row: the row's mark says it
    CHECK_STR(marks(4).c_str(), "PPS 5-11V 5A []");      // one of two ranges
    CHECK_STR(marks(6).c_str(), "");                     // an empty slot
    CHECK_STR(marks(7).c_str(), "EPR 28V 5A []");
    CHECK_STR(marks(8).c_str(), "AVS 15-28V 140W []");
}

static void test_epr_140w_from_the_epr_list() {
    // SPR offers in the live caps; the EPR list (positions 8 on) read by the survey.
    const pd::SourceCaps c = caps_of({fixed(5000, 3000), fixed(9000, 3000), fixed(15000, 3000), fixed(20000, 5000),
                                      pps(3300, 21000, 5000)});
    const uint32_t epr[] = {0, 0, 0, 0, 0, 0, 0, fixed(28000, 5000), avs_epr(15000, 28000, 140)};
    const Got g = rows_of(c, epr, true);
    CHECK_EQ(g.row.size(), 5);
    CHECK_STR(g.row[0].c_str(), "PD 5/9/15V 3A");
    CHECK_STR(g.row[1].c_str(), "PD 20V 5A");
    CHECK_STR(g.row[2].c_str(), "EPR 28V 5A");
    CHECK_STR(g.row[3].c_str(), "PPS 3.3-21V 5A");
    CHECK_STR(g.row[4].c_str(), "AVS 15-28V 140W");
    CHECK_EQ(g.watts[4], 1);   // the AVS tail is watts, the others amps
    CHECK_EQ(g.watts[3], 0);
    CHECK_EQ(g.cut[4], 6);
}

static void test_epr_140w_from_the_live_caps() {
    // EPR mode entered: the live caps carry the EPR positions themselves, the SPR slots in between zero.
    pd::SourceCaps c = caps_of({fixed(5000, 3000), fixed(9000, 3000), fixed(15000, 3000), fixed(20000, 5000), 0, 0, 0,
                                fixed(28000, 5000), fixed(36000, 5000), fixed(48000, 5000), avs_epr(15000, 48000, 240)},
                               true);
    const Got g = rows_of(c, {}, true);
    CHECK_EQ(g.row.size(), 5);
    CHECK_STR(g.row[2].c_str(), "EPR 28/36/48V 5A");
    CHECK_STR(g.row[3].c_str(), "~PPS none");
    CHECK_STR(g.row[4].c_str(), "AVS 15-48V 240W");
}

static void test_spr_avs_and_epr_avs_share_the_avs_rows() {
    const pd::SourceCaps c = caps_of({fixed(5000, 3000), fixed(9000, 3000), avs_spr15(3000)});
    const uint32_t epr[] = {0, 0, 0, 0, 0, 0, 0, fixed(28000, 5000), avs_epr(15000, 28000, 140)};
    const Got g = rows_of(c, epr, true);
    CHECK_EQ(g.row.size(), 5);
    CHECK_STR(g.row[3].c_str(), "AVS 9-15V 45W");
    CHECK_STR(g.row[4].c_str(), "AVS 15-28V 140W");
}

static void test_every_pps_is_a_row() {
    const pd::SourceCaps c = caps_of({fixed(5000, 3000), pps(3300, 11000, 5000), pps(3300, 21000, 3000)});
    const Got g = rows_of(c, {}, false);
    CHECK_EQ(g.row.size(), 5);
    CHECK_STR(g.row[2].c_str(), "PPS 3.3-11V 5A");
    CHECK_STR(g.row[3].c_str(), "PPS 3.3-21V 3A");
}

static void test_nothing_but_5v() {
    const pd::SourceCaps c = caps_of({fixed(5000, 900)});
    const Got g = rows_of(c, {}, false);
    CHECK_EQ(g.row.size(), 4);
    CHECK_STR(g.row[0].c_str(), "PD 5V 0.9A");
    CHECK_STR(g.row[1].c_str(), "~EPR none");
    CHECK_STR(g.row[2].c_str(), "~PPS none");
    CHECK_STR(g.row[3].c_str(), "~AVS none");
}

static void test_epr_capable_but_not_read() {
    const pd::SourceCaps c = caps_of({fixed(5000, 3000), fixed(20000, 5000)});
    CHECK_STR(rows_of(c, {}, true, "Not asked").row[2].c_str(), "~EPR Not asked");
    CHECK_STR(rows_of(c, {}, true, "Asking...").row[2].c_str(), "~EPR Asking...");
    CHECK_STR(rows_of(c, {}, true, "No answer").row[2].c_str(), "~EPR No answer");
    CHECK_STR(rows_of(c, {}, true, "").row[2].c_str(), "~EPR none");   // read, nothing fixed in it
    CHECK_STR(rows_of(c, {}, false, "No EPR bit").row[2].c_str(), "~EPR none");   // not capable: none, whatever the survey says
}

static void test_mixed_currents_and_long_runs() {
    // Current changes split the run; so does the 19-cell value column ("5/9/12/15/20/28V 3A" is 19, one more voltage is not).
    const pd::SourceCaps c = caps_of({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000),
                                      fixed(20000, 5000)});
    const Got g = rows_of(c, {}, false);
    CHECK_STR(g.row[0].c_str(), "PD 5/9/12/15V 3A");
    CHECK_STR(g.row[1].c_str(), "PD 20V 5A");
    const uint32_t epr[] = {0, 0, 0, 0, 0, 0, 0, fixed(28000, 5000), fixed(36000, 5000), fixed(40000, 5000), fixed(48000, 5000)};
    const pd::SourceCaps c2 = caps_of({fixed(5000, 3000)});
    const Got g2 = rows_of(c2, epr, true);
    CHECK_STR(g2.row[1].c_str(), "EPR 28/36/40/48V 5A");
    CHECK(g2.widest <= 19);
}

static void test_every_line_fits_the_value_column() {
    const pd::SourceCaps c = caps_of({fixed(5000, 3000), fixed(9000, 2000), fixed(12000, 1500), fixed(15000, 1000),
                                      fixed(20000, 500), pps(3300, 21000, 3250)});
    const uint32_t epr[] = {0, 0, 0, 0, 0, 0, 0, fixed(28000, 5000), fixed(36000, 4000), fixed(48000, 3000), avs_epr(15000, 48000, 240)};
    const Got g = rows_of(c, epr, true);
    CHECK(g.widest <= 19);
    CHECK(g.row.size() >= 8);
}

static void test_position_decides_spr_or_epr() {
    CHECK_EQ(int(offers::kind_of(pd::decode_pdo(fixed(20000, 5000)), 3)), int(offers::Kind::Spr));
    CHECK_EQ(int(offers::kind_of(pd::decode_pdo(fixed(28000, 5000)), 7)), int(offers::Kind::Epr));
    CHECK_EQ(int(offers::kind_of(pd::decode_pdo(pps(3300, 21000, 3000)), 2)), int(offers::Kind::Pps));
    CHECK_EQ(int(offers::kind_of(pd::decode_pdo(avs_epr(15000, 28000, 140)), 8)), int(offers::Kind::Avs));
    CHECK_EQ(int(offers::kind_of(pd::decode_pdo(0), 4)), int(offers::Kind::None));
}

static void test_summary_flags_for_the_chips() {
    const pd::SourceCaps c = caps_of({fixed(5000, 3000), pps(3300, 21000, 3000)});
    const uint32_t epr[] = {0, 0, 0, 0, 0, 0, 0, fixed(28000, 5000), avs_epr(15000, 28000, 140)};
    const offers::Summary s = offers::summarize(c, c.num_pdos, epr);
    CHECK_EQ(s.pps, 1);
    CHECK_EQ(s.avs, 1);   // the AVS sits in the EPR list only
    CHECK_EQ(s.epr, 1);
    CHECK_EQ(int(offers::count(c, c.num_pdos, epr)), 4);   // two live offers and the two EPR ones, not the empty slots between
    CHECK_EQ(int(offers::count(c, c.num_pdos, {})), 2);
    pd::SourceCaps bare;   // a decoded entry without its raw word still counts (the page tests build them that way)
    bare.valid = true; bare.num_pdos = 1; bare.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    CHECK_EQ(int(offers::count(bare, 1, {})), 1);
    const offers::Summary none = offers::summarize(caps_of({fixed(5000, 3000)}), 1, {});
    CHECK_EQ(none.pps, 0);
    CHECK_EQ(none.avs, 0);
    CHECK_EQ(none.epr, 0);
}

static void test_epr_capable_bit() {
    pd::SourceCaps c = caps_of({fixed(5000, 3000) | 1u << 23, fixed(20000, 5000)});
    CHECK_EQ(offers::epr_capable(c), 1);   // PDO1 bit 23 on a PD 3.x source
    c.spec_rev = 1;
    CHECK_EQ(offers::epr_capable(c), 0);   // reserved in PD 2.0
    CHECK_EQ(offers::epr_capable(caps_of({fixed(5000, 3000), fixed(20000, 5000)})), 0);
    CHECK_EQ(offers::epr_capable(caps_of({fixed(5000, 3000)}, true)), 1);   // built from EPR chunks
}

// A hand-built fixture has raw = 0; the live caps carry real decoded words, and a zero raw slot is no offer.
static void test_real_words_and_empty_raw_slots() {
    const pd::SourceCaps c = caps_of({fixed(5000, 3000), fixed(9000, 3000), avs_spr15(3000)});
    CHECK(c.pdos[2].type != pd::PdoType::Unknown);
    const uint32_t epr[] = {0, 0, 0, 0, 0, 0, 0, 0, fixed(28000, 5000), 0, avs_epr(15000, 28000, 140)};
    const Got g = rows_of(c, epr, true);
    CHECK_EQ(g.row.size(), 5);
    CHECK_STR(g.row[3].c_str(), "AVS 9-15V 45W");
    CHECK(g.watts[3]);
    CHECK_STR(g.row[4].c_str(), "AVS 15-28V 140W");
    CHECK_EQ(offers::count(c, c.num_pdos, epr), 5);   // the two empty raw slots (7, 9) add nothing
}

// ---- the Link Overview's Stack rows ----
static std::vector<std::string> stack_of(std::initializer_list<uint32_t> raws, int live, int slots = 0, int *more = nullptr) {
    std::vector<pd::Pdo> p;
    for (uint32_t w : raws) p.push_back(pd::decode_pdo(w));
    const offers::StackModel m = offers::build_stack(p, live);
    std::vector<std::string> out;
    offers::StackWindow win;
    if (slots) win = offers::stack_window(m, slots);
    else for (int i = 0; i < m.n; i++) win.idx[win.n++] = uint8_t(i);
    if (more) *more = win.more;
    static const char *const kKey[] = {"PD", "PPS", "AVS", "EPR"};
    for (int k = 0; k < win.n; k++) {
        const offers::StackItem &it = m.item[win.idx[k]];
        StrBuf<32> v, w;
        uint8_t cut = 0;
        offers::stack_text(it, p, v, cut, w);
        CHECK(v.view().size() <= offers::kStackCells);
        CHECK(v.view()[cut - 1] == 'V');
        std::string s = std::string(it.live ? "*" : "") + kKey[int(it.kind)] + " " + std::string(v.view());
        if (!w.view().empty()) s += " | " + std::string(w.view());
        out.push_back(s);
    }
    return out;
}

static void test_stack_compacts_equal_currents_and_sorts_by_watts() {
    // the Baseus bank: 20V 5A live, 5..15V 3A share a row
    const auto r = stack_of({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000), fixed(20000, 5000),
                             pps(5000, 21000, 5000)}, 4);
    CHECK_EQ(r.size(), 3);
    CHECK_STR(r[0].c_str(), "PPS 5-21V 5A | 105W");
    CHECK_STR(r[1].c_str(), "*PD 20V 5A | 100W");
    CHECK_STR(r[2].c_str(), "PD 5/9/12/15V 3A | 45W");
}

static void test_stack_live_level_splits_out_of_its_group() {
    const auto r = stack_of({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000)}, 1);
    CHECK_EQ(r.size(), 2);
    CHECK_STR(r[0].c_str(), "PD 5/12/15V 3A | 45W");
    CHECK_STR(r[1].c_str(), "*PD 9V 3A | 27W");
    // no contract: one row
    const auto n = stack_of({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000)}, -1);
    CHECK_EQ(n.size(), 1);
    CHECK_STR(n[0].c_str(), "PD 5/9/12/15V 3A | 45W");
}

static void test_stack_long_run_splits_at_the_cell_cap() {
    // a 60 W charger with every level at 3 A: "5/9/12/15/20V 3A" is 16 cells, the top level gets its own row
    const auto r = stack_of({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000), fixed(20000, 3000)}, -1);
    CHECK_EQ(r.size(), 2);
    CHECK_STR(r[0].c_str(), "PD 20V 3A | 60W");
    CHECK_STR(r[1].c_str(), "PD 5/9/12/15V 3A | 45W");
}

static void test_stack_groups_equal_currents_apart_in_the_list() {
    // a laptop's sink PDOs: 12V 1.5A between the 3 A levels; EPR 28V its own kind
    const auto r = stack_of({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 1500), fixed(15000, 3000), fixed(20000, 5000),
                             fixed(28000, 5000)}, 5);
    CHECK_EQ(r.size(), 4);
    CHECK_STR(r[0].c_str(), "*EPR 28V 5A | 140W");
    CHECK_STR(r[1].c_str(), "PD 20V 5A | 100W");
    CHECK_STR(r[2].c_str(), "PD 5/9/15V 3A | 45W");
    CHECK_STR(r[3].c_str(), "PD 12V 1.5A | 18W");
}

static void test_stack_ranges_and_avs_tail() {
    const auto r = stack_of({fixed(5000, 3000), pps(3300, 21000, 3250), avs_epr(15000, 28000, 140)}, -1);
    CHECK_EQ(r.size(), 3);
    CHECK_STR(r[0].c_str(), "AVS 15-28V 5A | 140W");   // amps = PDP / top volts, like every row
    CHECK_STR(r[1].c_str(), "PPS 3.3-21V 3.25A | 68W");
    CHECK_STR(r[2].c_str(), "PD 5V 3A | 15W");
}

static void test_stack_window_pins_the_live_row() {
    // Xiaomi 120W: 4 PPS ranges above a live 20V 1.35A
    int more = 0;
    const auto r = stack_of({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 2250), fixed(15000, 1800), fixed(20000, 1350),
                             pps(3300, 5900, 3000), pps(3300, 11000, 6100), pps(3300, 16000, 4100), pps(3300, 21000, 3000)},
                            4, 4, &more);
    CHECK_EQ(r.size(), 3);
    CHECK_STR(r[0].c_str(), "PPS 3.3-11V 6.1A | 67W");
    CHECK_STR(r[1].c_str(), "PPS 3.3-16V 4.1A | 66W");
    CHECK_STR(r[2].c_str(), "*PD 20V 1.35A | 27W");   // pinned into the last item slot
    CHECK_EQ(more, 5);   // 8 rows: 4 PPS, "5/9V 3A", 12V, 15V, 20V; 3 shown
    // everything fits: no "+N more"
    more = -1;
    const auto f = stack_of({fixed(5000, 3000), fixed(9000, 2000)}, 0, 4, &more);
    CHECK_EQ(f.size(), 2);
    CHECK_EQ(more, 0);
}

static void test_stack_request_row() {
    offers::StackModel m;
    offers::stack_add(m, {offers::StackKind::Pd, true, 0, 3000, 20000, 60000});
    offers::stack_add(m, {offers::StackKind::Pd, false, 0, 3000, 9000, 27000});
    CHECK_EQ(m.n, 2);
    CHECK_EQ(m.item[0].top_mv, 20000);
    StrBuf<32> v, w;
    uint8_t cut = 0;
    offers::stack_text(m.item[0], {}, v, cut, w);
    CHECK_STR(std::string(v.view()).c_str(), "20V 3A");
    CHECK_STR(std::string(w.view()).c_str(), "60W");
    CHECK_EQ(cut, 3);
}

int main() {
    test_stack_compacts_equal_currents_and_sorts_by_watts();
    test_stack_live_level_splits_out_of_its_group();
    test_stack_long_run_splits_at_the_cell_cap();
    test_stack_groups_equal_currents_apart_in_the_list();
    test_stack_ranges_and_avs_tail();
    test_stack_window_pins_the_live_row();
    test_stack_request_row();
    test_real_words_and_empty_raw_slots();
    test_hero_is_the_top_mode();
    test_bank_100w();
    test_the_offer_in_use_is_marked();
    test_epr_140w_from_the_epr_list();
    test_epr_140w_from_the_live_caps();
    test_spr_avs_and_epr_avs_share_the_avs_rows();
    test_every_pps_is_a_row();
    test_nothing_but_5v();
    test_epr_capable_but_not_read();
    test_mixed_currents_and_long_runs();
    test_every_line_fits_the_value_column();
    test_position_decides_spr_or_epr();
    test_summary_flags_for_the_chips();
    test_epr_capable_bit();
    return test_report("test_offer_rows");
}
