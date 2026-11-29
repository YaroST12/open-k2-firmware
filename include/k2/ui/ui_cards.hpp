// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools -> Report cards: the charger report cards saved by the charger test (k2/chargertest/report_card_hw.hpp).
// A list of the saved chargers (the kit RowList), OK opens one dense card; past its last row is Delete (an ActionCell).
// Own header and source so the tool stays out of the ui_pages.* files other branches edit.
#pragma once
#include <array>
#include <cstdint>
#include <span>

#include "k2/chargertest/report_card.hpp"
#include "k2/chargertest/report_card_deep.hpp"
#include "k2/chargertest/report_card_store.hpp"
#include "k2/chargertest/result_layout.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/result_grid_row.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/ui_elem.hpp"
#include "k2/ui/ui_pages.hpp"

namespace k2 {

// Host-tested text. A card is named by its user name, else "VID:PID", else "#" + fingerprint.
void cards_title_text(const report_card::Card &c, StrBuf<24> &out);
// A card with a PD Spec section (report_card::hw::has_spec): the test part is there when the card holds test results (cards_has_test).
// List row: two icons (kit::Verdict values, T then S; None = that kind never ran) and the focused row's note "T: 5/0/0  S: 25/2/18".
bool cards_has_test(const report_card::Card &c);
void cards_spec_counts(const std::uint8_t *wire, unsigned (&n)[3]);   // pass, fail, skip of a section's wire
unsigned cards_spec_unverified(const std::uint8_t *wire);   // checks left unverified (the amber of the S icon)
// `spec_wire` null = the card has no PD Spec section.
void cards_tail_icons(const report_card::Card &c, const std::uint8_t *spec_wire, std::uint8_t (&icon)[2]);
void cards_tally_note_text(const report_card::Card &c, const unsigned (*spec)[3], StrBuf<32> &out);   // spec: pass, fail, skip or null
// One PPS/AVS range, without its algorithm label: "3.3-21V" (volts from 100 mV units).
void cards_range_text(const report_card::Range &r, StrBuf<32> &out);
// Advertised current, 50 mA steps: "3A", "1.5A"; empty when unknown (0).
void cards_amps_text(unsigned ma, StrBuf<8> &out);
// What became of one range, for the cell beside the verdict marker: "caps 19.4V" when the source plateaued below the target
// (the PD group's reason is Capped), "at 13V" when a step failed, "reached 20V" when it stopped early without a failure; empty
// when the range passed (the marker says so; a 20 V step that measured 19.4 V passed, within the tolerance) or nothing ran.
void cards_range_status_text(const report_card::Card &c, const report_card::Range &r, StrBuf<16> &out);
// The caution a stored voltage fold gives the range (26 cells): "folds to 19.4V above 19.9V"; empty when the sweep found none.
void cards_fold_text(const report_card::Card &c, const report_card::Range &r, StrBuf<32> &out);
// The cause on the PD fixed row when nothing passed and no target is stored (22 cells): the group's reason, or "see detail"
// when the words are longer (the group's detail screen carries them in full).
void cards_pd_why_text(const report_card::GroupResult &r, StrBuf<24> &out);
// One protocol group: the cell of the two column grid ("12V x20V": highest passing, first failing target; "5V only":
// handshake level) and the PD row's "max 20V" / "fail 28V".
void cards_group_cell_text(const report_card::GroupResult &r, StrBuf<16> &out);
void cards_group_max_text(const report_card::GroupResult &r, StrBuf<16> &out);
void cards_group_fail_text(const report_card::GroupResult &r, StrBuf<16> &out);
// Handover value: "fell back 3.2s" (outcome, then the PD give-up time; the time is only known after a try).
void cards_handover_text(const report_card::Card &c, StrBuf<32> &out);
// Footer of the open card: "run 3  boot 4  fw 0FF2C610" (at most 28 characters).
void cards_stats_text(const report_card::Card &c, StrBuf<32> &out);
// "0B05:1234  fp 1A2B3C4D", the id line under the title (at most 32 characters).
void cards_id_text(const report_card::Card &c, StrBuf<32> &out);
// The Xiaomi fact of a card, from the Xiaomi section of its stored block (the value beside the "Xiaomi" key of the Notes sheet,
// at most kMiBoxPx of S12, from x80): each unlocked mode by its watts with a check or cross ("55W✓ 66W✗"; a mode not tested reads "66W skip", or
// "66W-" when the words do not fit; the counts "4 modes: 3✓ 1✗" when even that is too wide), "done, no new modes", or how the
// chain stopped ("no answer", "failed at step 5"). Empty for a card without a section (chain 0: the source never listed 0x2717).
void cards_mi_text(const report_card::deep::MiSection &m, StrBuf<32> &out);

// ---- the detail sheet of a group or range (host-tested) ------------------------------------------------------------------
// OK on a card row opens its sheet: a key (S12, dim) and a value per row, and only rows that carry information (no "none", no
// "not stored", no cause for a group that passed). A value of up to kSheetBox cells (S16) sits beside its key; a longer one
// goes under the key at the left margin, wrapped at spaces into at most kSheetLines lines of kSheetWrap cells. Nothing is cut:
// cards_sheet leaves lines = 0 for a text that cannot wrap into that, and the host gate (tests) fails on it.
constexpr int kSheetRows = 8, kSheetBox = 18, kSheetWrap = 26, kSheetLines = 2;
constexpr int kSheetPitch = 20, kSheetKeyH = 16, kSheetLineH = 17, kSheetValueX = 80;   // px
constexpr int kMiBoxPx = 202 - kSheetValueX;   // the Xiaomi fact: S12 with check / cross marks, x80 .. x202
struct SheetRow {
    const char *key = "";
    bool verdict = false;                    // the Verdict row: glyph, then the word
    kit::Verdict glyph = kit::Verdict::None;
    uint16_t color = 0;
    bool below = false;                      // the text sits under the key
    bool marked = false;                     // line[0] carries check / cross marks: S12, drawn as marked text (the Xiaomi fact)
    uint8_t lines = 0;                       // 0 = nothing fits (a bug the gate catches)
    std::string_view line[kSheetLines];
    char num[kSheetBox + 1] = {};            // the formatted number line[0] views, when there is one (never longer than the box)
    SheetRow() = default;
    SheetRow(const SheetRow &) = delete;
    SheetRow &operator=(const SheetRow &) = delete;
    int height() const { return below ? kSheetKeyH + kSheetLineH * lines + 2 : kSheetPitch; }
};
struct CardSheet {
    SheetRow row[kSheetRows];
    char note[32] = {};                      // the text a row views when it is longer than a row's own number box (the fold note)
    char text[3][kSheetWrap * kSheetLines + 1] = {};   // 3: the Notes sheet's QC label, OPPO note and SCP note   // decoded packed values too long for a row's own box (why, reason)
    unsigned n = 0, texts = 0;
    int height() const { int h = 0; for (unsigned i = 0; i < n; ++i) h += row[i].height(); return h; }
};
// Splits `text` at spaces into at most `max_lines` lines of `cells` cells each; returns the line count, 0 when it cannot.
unsigned cards_wrap(std::string_view text, unsigned cells, std::string_view *lines, unsigned max_lines);
// The sheet of the PD fixed / legacy group `idx` (range = false) or of the PPS / AVS range `idx`.
void cards_sheet(const report_card::Card &c, bool range, unsigned idx, CardSheet &out);
// The Notes sheet: Handover, the QC4+/QC5 label, the OPPO and SCP notes and `mi` (the Xiaomi fact), those the card has.
void cards_notes_sheet(const report_card::Card &c, std::string_view mi, CardSheet &out, std::string_view lists = {});
// The "Lists" fact: the largest power of each list of the charger's card group, the most first ("65W 45W"). Empty for a group of one:
// a charger that always lists the same PDOs has nothing to note. `w` holds the group's powers (unsorted), at most report_card::kMaxLists.
void cards_lists_text(std::span<const uint16_t> w, StrBuf<32> &out);

// ---- the open card's verdict grid (host-tested) --------------------------------------------------------------------------
// The card's results as the charger test's Results grid draws them (kit::ResultGrid, the tone table of report_card::tone through
// the Results' tone -> verdict map). One unit per selectable row: PD fixed, each PPS / AVS range, each tested legacy protocol
// (the VOOC family once), then Notes. A card keeps no per-step results, so a unit's cells are what it stores:
//   PD fixed  the highest SPR level that passed and the first fixed target that failed, then one cell per EPR level (28/36/48 V)
//   range     the offered range with its current bracket and the sweep mark, then what stopped it ("caps 19.4V", "at 13V")
//   legacy    the highest level that passed, the first target that failed; "handshake ok" / "detected" for a 5 V answer
// A unit that never ran is one dim cell with its reason ("No reply", "needs load"); a skipped level is struck through. Cells that
// do not fit one line beside each other continue on the next line (no label), as the Results grid wraps a unit.
// The page keeps only the line table (RAM: the page arena); a line's cells are rebuilt from the card when the grid draws it.
constexpr int kGridLines = 32, kGridLabel = 20;   // a lone cell holds 19 S16 characters
struct GridCell {
    char label[kGridLabel] = {};
    char cur[8] = {};
    kit::Verdict verdict = kit::Verdict::None;
    bool sweep = false;
};
using UnitCells = GridCell[kit::kResultMaxCells];   // a unit has at most 5 cells (PD: SPR top, a failed target, 3 EPR levels)
struct GridLine {
    uint8_t unit = 0, first = 0, n = 0;   // the unit, its cells [first, first + n) (indices into its cards_unit_cells)
    bool head = false, section = false;   // head: the unit's first line (it carries the label); section: a 2 px rule above
};
struct CardGrid {
    GridLine line[kGridLines];
    uint8_t lines = 0, units = 0;
    int first_line(int unit) const;
    int last_line(int unit) const;
};
// `mi`: the card has a Xiaomi fact (a Notes line). `width`: the grid's surface width (the cells' room).
void cards_grid(const report_card::Card &c, bool mi, int16_t width, CardGrid &out, bool lists = false);
// The cells of unit `u`; returns their count.
int cards_unit_cells(const report_card::Card &c, bool mi, int u, int16_t width, UnitCells &out, bool lists = false);
// The label strip word of unit `u` ("PD", "PPS", "QC2", "Notes").
std::string_view cards_unit_label(const report_card::Card &c, int u);

class CardsPage final : public PageBase {
public:
    explicit CardsPage(UiContext &c) : PageBase(c, Page::Count, rail::kCards, Icon::Report) {}
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    void enter() override;
    ListState list_state() const { return mode_ == Mode::List && n_ > 0 ? ctx_.rows.state() : ListState{}; }

    enum class Mode : uint8_t { List, Detail, Delete, Group, Spec };   // Spec: the PD SPEC section, a row per check; Delete: past the last row
    Mode mode() const { return mode_; }
    int count() const { return n_; }
    int row() const { return row_; }   // focused unit of the open card: PD fixed, ranges, the legacy groups, Notes

private:
    void refresh();                 // re-reads the store
    void paint_list(bool rebuild);  // rebuild: bind and repaint every row; else select + draw (only the changed rows write)
    void paint_empty();
    [[gnu::noinline]] void paint_detail();
    void paint_grid();              // Detail: scroll the focused unit into view, then the grid's changed rows under the budget
    static void grid_row_fn(void *self, int index, kit::ResultRowSpec &out);   // the kit ResultGrid: one line of grid_data_
    void paint_delete(uint32_t now_ms, bool full);   // full: the head and the cell laid anew; then the cell (idle / armed, draining bar)
    [[gnu::noinline]] void paint_spec();              // the PD SPEC section of the open card
    bool load_spec(uint16_t card_no);                 // spec_w() holds the card's section (false: none, or the arena is held)
    static void spec_row_fn(void *self, int index, kit::ResultRowSpec &out);
    [[gnu::noinline]] void paint_group();             // every stored value of the focused row
    // title_data / sub_data: the text is a name the user typed (cut by design, counted by the gate); else it is ours and must fit.
    [[gnu::noinline]] void paint_head(kit::Verdict v, std::string_view title, std::string_view sub, bool title_data, bool sub_data);
    int rows() const;               // selectable rows of cur_
    void clear_body();
    static void row_fn(void *self, int index, bool focused, kit::RowSpec &out);   // the kit RowList: one saved charger

    // The list holds only the card numbers (newest first); a card is read from the store when it is drawn.
    std::array<std::uint16_t, report_card::kMaxCards> nums_{};
    report_card::Card cur_{};       // the card at idx_ (see load_cur); in List mode also a list row's read (cur_no_ tracks it)
    StrBuf<32> mi_;                 // the open card's Xiaomi fact (cards_mi_text), empty when its block has no Xiaomi section
    StrBuf<32> lists_;              // the open card's lists (cards_lists_text), empty for a charger with one list
    void load_cur();
    void share_cur();
    int n_ = 0;
    int idx_ = 0;
    int row_ = 0;
    Mode mode_ = Mode::List;
    Mode back_mode_ = Mode::Detail; // where the Delete page came from (Detail or Spec)
    uint32_t confirm_until_ = 0;    // the Delete cell is armed until then (0: not armed)
    kit::ActionCell action_;
    bool from_spec_ = false;        // opened on one card's PD SPEC section ("Last result"): BACK leaves the page, no list or Detail
    uint32_t sig_ = 0;              // move signature (mode/row/idx): navigation-only repaints
    uint32_t content_sig_ = 0;      // content signature (mode/count/store generation/note): full rebuild
    bool painted_ = false;
    uint16_t note_color_ = 0;
    StrBuf<24> note_;
    uint32_t note_until_ = 0;
    Elem foot_;                     // the footer band
    CardGrid grid_data_;            // the open card's summary grid lines (cards_grid), when no steps are stored
    UnitCells cells_;               // the cells of the line grid_row_fn hands the grid (the row spec views them)
    std::array<charger_test::Step, charger_test::kMaxSteps> steps_{};
    std::size_t steps_n_ = 0;       // > 0 when per-step results are stored for cur_
    result_layout::CompactGrid compact_{};
    std::array<result_layout::CompactLine, result_layout::kMaxLines> compact_lines_{};
    std::size_t compact_line_n_ = 0;
    // The section of spec_no_ lives in steps_ (a card is read as steps or as a section, never both: no extra page RAM). List rows read it
    // too, for the tally; steps_clobbered_ makes load_cur read the steps again.
    std::uint8_t *spec_w() { return reinterpret_cast<std::uint8_t *>(steps_.data()); }
    uint16_t spec_no_ = 0;          // the card spec_w() belongs to (0: none)
    uint16_t spec_n_ = 0;           // the bytes of its section (the long fail counts ride in the tail)
    bool steps_clobbered_ = false;  // load_spec overwrote steps_
    bool cur_has_spec_ = false;     // the open card (grid_no_) has a PD Spec section
    StrBuf<24> spec_text_;          // a spec row's value text (valid until the next row callback)
    GridRowBuf grid_buf_{};
    kit::ResultGrid grid_;
    // What the visible list rows draw, slot index % kRowSlots, keyed by card number: a paint (and each screenshot strip)
    // reads no card. Cleared by refresh() and by a store write (generation).
    static constexpr int kRowSlots = 10;
    struct RowCache { uint16_t no; uint8_t icon[2]; char text[24]; };
    std::array<RowCache, kRowSlots> row_cache_{};
    uint16_t note_no_ = 0;          // the card note_text_ belongs to (the focused row's note)
    char note_text_[32] = {};
    uint16_t cur_no_ = 0;           // the card cur_ holds (0: none or unknown)
    uint16_t grid_no_ = 0;          // the card mi_ and grid_data_ were built from: load_cur reads only when the selection moves
    uint32_t cache_gen_ = 0;        // hw::generation() the caches were filled at
    bool spec_only();               // the open card has a section and no test: Detail has nothing to show
    void drop_caches();
    void check_gen();
};

}  // namespace k2
