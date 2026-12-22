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
#include "k2/chargertest/provenance.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/result_grid_row.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/ui_elem.hpp"
#include "k2/ui/ui_pages.hpp"

namespace k2 {

int clamp_row(int row, int last);   // a cursor kept on rows 0..last

// Host-tested text. A card is named by its user name, else "<vendor> <PDP>W N<card no>" ("Anker 100W N3": its auto name, or the
// vendor of its VID, else "VVVV:PPPP"; "Charger N3" with neither). At most 27 characters.
void cards_title_text(const report_card::Card &c, StrBuf<32> &out);
// The Library's name of one list of a charger that has several (multi): a user-named card adds " N<no>" so its lists differ.
void cards_list_title_text(const report_card::Card &c, bool multi, StrBuf<32> &out);
// A card with a PD Spec section (report_card::hw::has_spec): the test part is there when the card holds test results (cards_has_test).
// List row: two icons (kit::Verdict values, T then S; None = that kind never ran) and the focused row's note "Test 3/6 pass, spec 30/37".
bool cards_has_test(const report_card::Card &c);
void cards_spec_counts(const std::uint8_t *wire, std::size_t len, unsigned (&n)[3]);   // pass, fail, skip of a section's wire
unsigned cards_spec_unverified(const std::uint8_t *wire, std::size_t len);   // checks left unverified (the amber of the S icon)
// `spec_wire` null = the card has no PD Spec section.
void cards_tail_icons(const report_card::Card &c, const std::uint8_t *spec_wire, std::size_t spec_len, std::uint8_t (&icon)[2]);
void cards_tally_note_text(const report_card::Card &c, const unsigned (*spec)[3], StrBuf<32> &out);   // spec: pass, fail, skip or null
// The PD SPEC section's seen line (`seen` null: the card keeps no run file): "Seen once", "Seen 3x, last 5m ago" (a repeat this boot,
// from the uptimes), "Seen 3x, last 2 boots ago" (">99 boots ago" past 99 or on a wrapped counter), "Full run not kept". At most 31 chars.
void cards_seen_text(const report_card::RunSeen *seen, uint16_t now_boots, uint32_t now_uptime_s, StrBuf<32> &out);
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
// The head line under the title: "100W  ZIMI" (the rated power, the vendor of the VID or "VVVV:PPPP"); "No PD identity" with neither.
void cards_id_text(const report_card::Card &c, StrBuf<32> &out);

// ---- notes (host-tested) ------------------------------------------------------------------------------------------------
// The rows under a NOTES heading (user, 2026-12-10: only what is needed to read the result): (a card without steps) the Xiaomi
// section, its only Mi result, and the build and cable the test was made with ("1.4.2-3", "5A 50V EPR") when the card stores them
// (provenance.hpp). The handover, QC label, OPPO SVID, SCP readout and lists stay in the record and the shell; a handover fault or
// reboot is the head's warning (charger_test::handover_warning). Order: the charger lists its SPR AVS APDO after a PPS one (R3.2 6.4.1.1;
// twin::predict rule 12): a fact of the list, kept in the card's range positions.
enum class NoteKind : uint8_t { Mi, Firmware, Cable, Order };
// `prov` keeps the record's shown bytes (flags .. commit hash, max A .. built-in id): 15 of its 30 in the page arena.
struct CardNotes { NoteKind kind[4] = {}; uint8_t n = 0; std::array<std::uint8_t, 15> prov{}; };
bool cards_note_prov(const CardNotes &n, provenance::Prov &p);   // the Firmware / Cable rows' record (only those rows read it)
// `prov`: the test part's record (report_card::hw::prov_of), empty when the card has none.
// `avs_late`: cards_avs_late(card).
void cards_notes(bool mi, CardNotes &out, std::span<const std::uint8_t> prov = {}, bool avs_late = false);
bool cards_avs_late(const report_card::Card &c);   // an SPR AVS range at a position after the first PPS range (pdspec::avs_follows_pps)
std::string_view cards_note_label(NoteKind k);
// OK on a row: the toast (at most kToastCells; the tone is the row's). A range: "19.4V max of 5-21V 5A", "Folds to 19.4V above 19.9V",
// "Caps at 19.4V of 3.3-21V"; a group: "Max 20V at 3A", "12V max, failed at 20V", the reason ("No reply: timeout"), the UFCS modes;
// a note: "Xiaomi 55W pass", "Made with 1.4.2-3-abcd1234", "Cable 5A 50V EPR", "AVS after PPS: may be unused".
FooterTone cards_range_toast(const report_card::Card &c, unsigned i, StrBuf<48> &out);
FooterTone cards_group_toast(const report_card::Card &c, unsigned g, StrBuf<48> &out);
FooterTone cards_note_toast(NoteKind k, const report_card::deep::MiSection &mi, StrBuf<48> &out, const provenance::Prov *prov = nullptr);

// ---- the open card's verdict grid (host-tested) --------------------------------------------------------------------------
// The card's results as the charger test's Results grid draws them (kit::ResultGrid, the tone table of report_card::tone through
// the Results' tone -> verdict map). One unit per selectable row: PD fixed, each PPS / AVS range, each tested legacy protocol
// (the VOOC family once), then one per note under the NOTES heading. A card without per-step results shows what it stores:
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
    kit::Verdict sweep = kit::Verdict::None;   // a range's deep sweep ran: its tone, worn by the unit's label as "+S" ("PPS+S")
};
using UnitCells = GridCell[kit::kResultMaxCells];   // a unit has at most 5 cells (PD: SPR top, a failed target, 3 EPR levels)
struct GridLine {
    uint8_t unit = 0, first = 0, n = 0;   // the unit, its cells [first, first + n) (indices into its cards_unit_cells)
    bool head = false, section = false;   // head: the unit's first line (it carries the label); section: a 2 px rule above
    bool heading = false;                 // the first note's line: the NOTES heading replaces the rule
};
struct CardGrid {
    uint8_t lines = 0, units = 0;   // before the array: member order is flash
    GridLine line[kGridLines];
    int first_line(int unit) const;
    int last_line(int unit) const;
};
// `notes` (cards_notes) and `mi` the card's Xiaomi section; `width`: the grid's surface width (the cells' room).
void cards_grid(const report_card::Card &c, const CardNotes &notes, const report_card::deep::MiSection &mi, int16_t width, CardGrid &out);
// The cells of unit `u`; returns their count.
int cards_unit_cells(const report_card::Card &c, const CardNotes &notes, const report_card::deep::MiSection &mi, int u, int16_t width,
                     UnitCells &out);
// The label strip word of unit `u` ("PD", "PPS", "QC2", "Firmware").
std::string_view cards_unit_label(const report_card::Card &c, const CardNotes &notes, int u);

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

    enum class Mode : uint8_t { List, Detail, Delete, Spec, Compat };   // Spec: PD SPEC section; Compat / Delete: actions past the last row
    Mode mode() const { return mode_; }
    int count() const { return n_; }
    int row() const { return row_; }   // focused unit of the open card: PD fixed, ranges, the legacy groups, the notes
    std::uint16_t card_no() const { return n_ > 0 ? nums_[idx_] : std::uint16_t(0); }   // the card the list cursor / the open page is on

private:
    void refresh();                 // re-reads the store
    void paint_list(bool rebuild);  // rebuild: bind and repaint every row; else select + draw (only the changed rows write)
    void paint_empty();
    [[gnu::noinline]] void paint_detail();
    void paint_grid();              // Detail: scroll the focused unit into view, then the grid's changed rows under the budget
    static void grid_row_fn(void *self, int index, kit::ResultRowSpec &out);   // the kit ResultGrid: one line of grid_data_
    void paint_delete(uint32_t now_ms, bool full);   // full: the head and the cell laid anew; then the cell (idle / armed, draining bar)
    void paint_compat(bool full);
    void paint_card_head();                     // Compat entry past the last row (before Delete)
    [[gnu::noinline]] void paint_spec();              // the PD SPEC section of the open card
    bool load_spec(uint16_t card_no);                 // spec_w() holds the card's section (false: none, or the arena is held)
    static void spec_row_fn(void *self, int index, kit::ResultRowSpec &out);
    [[gnu::noinline]] FooterTone row_toast(StrBuf<48> &s);   // OK on the focused row (empty: nothing to say)
    // title_data / sub_data: the text is a name the user typed (cut by design, counted by the gate); else it is ours and must fit.
    [[gnu::noinline]] void paint_head(kit::Verdict v, std::string_view title, std::string_view sub, bool title_data, bool sub_data,
                                      uint16_t sub_ink = kDim);
    int rows() const;               // selectable rows of cur_
    void clear_body();
    static void row_fn(void *self, int index, bool focused, kit::RowSpec &out);   // the kit RowList: one saved charger

    // Member order is flash: the small state first, where a load or store takes 2 bytes, the arrays last.
    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    bool painted_ K2_BSS_INIT(false);
    Mode mode_ K2_BSS_INIT(Mode::List);
    Mode back_mode_ = Mode::Detail; // where the Delete page came from (Detail or Spec)
    bool steps_clobbered_ K2_BSS_INIT(false);  // load_spec overwrote steps_
    bool cur_has_spec_ K2_BSS_INIT(false);     // the open card (grid_no_) has a PD Spec section
    bool spec_run_ K2_BSS_INIT(false);         // spec_no_ keeps its run file; spec_seen_ its seen record (read with the section)
    bool rows_ok_ K2_BSS_INIT(false);          // the row records are current (store generation cache_gen_)
    bool from_ct_ K2_BSS_INIT(false);          // opened on one card's charger test results (the charger test's "Last result"): BACK leaves the page
    bool from_spec_ K2_BSS_INIT(false);        // opened on one card's PD SPEC section ("Last result"): BACK leaves the page, no list or Detail
    uint16_t spec_no_ K2_BSS_INIT(0);          // the card spec_w() belongs to (0: none)
    uint16_t spec_n_ K2_BSS_INIT(0);           // the bytes of its section (the long fail counts ride in the tail)
    uint16_t cur_no_ K2_BSS_INIT(0);           // the card cur_ holds (0: none or unknown)
    uint16_t grid_no_ K2_BSS_INIT(0);          // the card mi_, notes_ and grid_data_ were built from: load_cur reads only when the selection moves
    uint16_t note_color_ K2_BSS_INIT(0);
    int n_ K2_BSS_INIT(0);
    int idx_ K2_BSS_INIT(0);
    int row_ K2_BSS_INIT(0);
    std::size_t steps_n_ K2_BSS_INIT(0);       // > 0 when per-step results are stored for cur_
    std::size_t compact_line_n_ K2_BSS_INIT(0);
    uint32_t confirm_until_ K2_BSS_INIT(0);    // the Delete cell is armed until then (0: not armed)
    uint32_t sig_ K2_BSS_INIT(0);              // move signature (mode/row/idx): navigation-only repaints
    uint32_t content_sig_ K2_BSS_INIT(0);      // content signature (mode/count/store generation/note): full rebuild
    uint32_t note_until_ K2_BSS_INIT(0);
    uint32_t cache_gen_ K2_BSS_INIT(0);        // hw::generation() the caches were filled at
    void load_cur();
    void cur_title(StrBuf<32> &out) const;   // the open card's title as the list names it
    void share_cur();
    kit::ActionCell action_;
    StrBuf<24> note_;
    K2_BSS_OBJ(Elem, foot_);        // the footer band
    K2_BSS_OBJ(CardGrid, grid_data_);// the open card's summary grid lines (cards_grid), when no steps are stored
    UnitCells cells_;               // the cells of the line grid_row_fn hands the grid (the row spec views them)
    // The section of spec_no_ lives in steps_ (a card is read as steps or as a section, never both: no extra page RAM). List rows read it
    // too, for the tally; steps_clobbered_ makes load_cur read the steps again.
    std::uint8_t *spec_w() { return reinterpret_cast<std::uint8_t *>(steps_.data()); }
    report_card::RunSeen spec_seen_ K2_BSS_ZERO;
    K2_BSS_OBJ(report_card::Context, spec_now_);  // the K2's boots / uptime when the section was read: the seen line's age holds still across repaints
    StrBuf<12> spec_text_[2];       // a spec row's value texts (valid until the next row callback)
    kit::ResultGrid grid_;
    K2_BSS_OBJ(report_card::deep::MiSection, mi_);  // the open card's Xiaomi section (chain 0: none)
    K2_BSS_OBJ(CardNotes, notes_);  // the open card's NOTES rows
    K2_BSS_OBJ(charger_test::DeepChecks, deep_);  // the Deep-only checks the steps blob carries (format 5): the Cable, D+/D-, Switch rows
    report_card::Card cur_ K2_BSS_ZERO;           // the card at idx_ (see load_cur); in List mode also a list row's read (cur_no_ tracks it)
    // The list holds only the card numbers (a charger's lead, then its other lists; chargers newest first); a card is read from the store
    // when it is drawn. multi_: bit i = row i is one of several lists of a charger.
    std::array<std::uint16_t, report_card::kMaxCards> nums_ K2_BSS_ZERO;
    std::uint64_t multi_ K2_BSS_INIT(0);
    K2_BSS_OBJ(result_layout::CompactGrid, compact_);
    using CompactLines = std::array<result_layout::CompactLine, result_layout::kMaxLines>;
    K2_BSS_OBJ(CompactLines, compact_lines_);
    K2_BSS_OBJ(GridRowBuf, grid_buf_);
    std::array<charger_test::Step, charger_test::kMaxSteps> steps_ K2_BSS_ZERO;
    // What every list row draws, one kRowBytes record per list index, filled by one pass over the store (rc::hw::each_row): a
    // cursor move (and each screenshot strip) reads no flash. The records live in steps_' bytes (List mode has no open card):
    // load_cur / load_spec drop them, a refill drops the open card's steps. Byte layout: [0] T icon, [1] S icon, [2] flags,
    // [3..6] test ok/ran, spec ok/ran, [7..] the fitted title (NUL-terminated).
    static constexpr std::size_t kRowBytes = 34;
    static constexpr std::size_t kRowText = kRowBytes - 7;
    std::uint8_t *row_rec(int index) { return spec_w() + std::size_t(index) * kRowBytes; }
    bool fill_rows();               // the row records of nums_ (true: filled; false: the arena is held, rows draw nothing)
    static void row_visit(void *self, std::uint16_t no, const report_card::Card *card, std::span<const std::uint8_t> spec);
    char note_text_[32] K2_BSS_ZERO; // the focused row's note (valid until the next row callback)
    bool spec_only();               // the open card has a section and no test: Detail has nothing to show
    // The Compat stop between the last row and Delete: only where Compat can open (Device twins built, a menu level left; a card
    // opened from PD Spec > Last result is already the third menu).
    bool compat_stop() const;
    void drop_caches();
    void check_gen();
    bool select(uint16_t no, Mode m);
    bool go(Mode m);         // show `m` and repaint; true: the key is consumed
    bool go_tail(Mode from);
    bool leave_tail();
};

}  // namespace k2
