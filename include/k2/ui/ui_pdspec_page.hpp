// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools -> PD Spec: the painted half of the charger-vs-PD-spec tool. The run itself lives in PdSpecSession (resident in Ui), so a run
// goes on while the page is closed; this page starts it, follows it and shows the result. No settings: every run does every family.
//
// Stages (kit components only, docs/ui/UI_DESIGN.md):
//   Review   a KvTable (Charger, Checks, Output) and the START ActionCell with the two-press confirm. START calls
//            PdSpecSession::start_waiting(); a refusal lands in the footer (a self-powered K2 reads START dim).
//   Waiting  the Rd is on and the K2 waits for VBUS and the source caps (the charger test's Waiting): VBUS at 48 px, the give-up clock
//            and a three-line checklist. BACK gives up (the Rd goes back).
//   Running  family and item over a ProgressBar, the pass / fail / skip counters, VBUS at 48 px with a word for the keep-alive and reset
//            families, and the item's min / max / time. BACK stops the run.
//   Results  the three counters and a ResultGrid with one row per check (its worst value). OK opens Detail.
//   Detail   the check's verdict band and its worst value, limit, count and place; the strip steps through the checks.
//   Lists    a START that made several runs (a list change, an unlock pass): one row per run with its offers, fails and score. OK opens that
//            run's Results (the run in RAM) or its card; BACK closes the result.
//   Warning  START found the charger's list differing from the card's last run (the charger test's List changed band): Start anyway or
//            Cancel; BACK cancels. The Rd stays on while it waits.
// What must outlive the page (which result was closed) lives in UiContext::keep.pdspec.
#pragma once
#include <array>
#include <cstdint>
#include <string_view>

#include "k2/chargertest/spec_tool.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/ui_pages.hpp"

namespace k2 {

class PdSpecSession;

class PdSpecPage final : public PageBase {
public:
    enum class Stage : uint8_t { Review, Waiting, Running, Results, Detail, Warning, Lists };

    static constexpr int kRows = static_cast<int>(specsec::kToolCells);
    static constexpr int kItems = kRows + 1;   // Results: the Claim first, then the checks, two to a row
    // Running paints at most kRunBudgetPx a tick after its layout (docs/ui/UI_DESIGN.md paint budgets).
    static constexpr int kRunBudgetPx = 6000;

    explicit PdSpecPage(UiContext &c);
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    void enter() override;
    void leave() override;

    // What the page shows now (host tests and the remote's view of it).
    Stage stage() const { return stage_; }
    std::string_view note() const { return note_.view(); }   // host tests: the refusal on show
    std::string_view footer() const { return foot_text_.view(); }
    bool armed() const { return confirm_until_ != 0; }
    int result_selected() const { return res_sel_; }
    unsigned tally(int i) const { return tally_[static_cast<std::size_t>(i ? i + 1 : 0)]; }   // pass, fail, skip
    unsigned tally_note() const { return tally_[1]; }                            // unverified + caps notes
    const specsec::ClaimSum& claim() const { return claim_; }                      // the revision claim (the line and the Claim row)
    // The rows as the ResultGrid gets them (the tests read them the same way).
    void result_row(int index, kit::ResultRowSpec &out);
    // Review's "Last result" row (the newest PD SPEC section on a card; absent when no card has one).
    bool has_last() const { return last_no_ != 0; }
    bool last_focused() const { return focus_ == kFocusLast; }
    bool unlocks_focused() const { return focus_ == kFocusUnlocks; }
    int list_selected() const { return lists_sel_; }
    // The Lists row as the RowList gets it (the tests read it the same way).
    void list_row(int index, kit::RowSpec &out);
    std::string_view last_title() const { return last_name_.view(); }

private:
    enum : uint8_t { kFocusStart, kFocusUnlocks, kFocusLast };   // Review, top to bottom

    PdSpecSession &session() const;
    void go(Stage s);
    void say(const char *text);                    // a refusal in the footer for a moment (Caution)
    void toast(FooterTone tone, std::string_view text);
    void begin_stage();                            // the stage's static part starts: body cleared, every cached cell unknown
    void begin_rows(int16_t y, kit::RowList::RowFn fn);
    void draw_rows(int count, int sel);
    Stage live_stage(Stage idle) const;            // the stage the session is in; `idle` when nothing is going on
    void open_result();                            // Results, or Lists after a START of several runs
    void compose_footer(uint32_t now_ms);
    bool start_run();
    void count();                                  // the pass / fail / skip / note counters of the engine's result
    specsec::Cell cell_at(int i) const;            // the cell of kToolOrder[i] (pending without an engine)
    using CapsCells = std::array<specsec::Cell, specsec::kToolCaps>;
    CapsCells caps_cells() const;                  // the Caps cells, the first of kToolOrder
    bool stop_fault() const { return res_stop_ > static_cast<uint8_t>(pdspec::Stop::Cancelled); }   // not Done, not the operator's stop
    unsigned fails_at(int i) const;                // its true fail count (the cell's saturates at 255)
    void running_row(int index, kit::ResultRowSpec &out);   // Running's bottom-right live check + tally rows

    [[gnu::noinline]] void paint_review(uint32_t now_ms);
    [[gnu::noinline]] void paint_waiting(uint32_t now_ms);
    [[gnu::noinline]] void paint_running(uint32_t now_ms);
    [[gnu::noinline]] void paint_results();
    [[gnu::noinline]] void paint_lists();           // a START of several runs: one row each
    bool on_lists(Event e);
    bool open_list_card(int index);
    [[gnu::noinline]] void paint_warning();         // the list differs from the card's last run: Start anyway / Cancel
    bool on_warning(Event e);
    void put_kv(int row, std::string_view text, uint16_t color K2_TRUNC_DECL);   // a Review row

    void sync_last();                              // Review: the "Last result" card (re-read when the card database changed)
    bool open_card(uint16_t no);                   // the Cards page on that card's PD SPEC section; false: refused, the footer says so

    bool on_review(Event e);
    bool on_results(Event e);
    bool share();                                  // Long OK on Results: the QR record

    static void result_row_fn(void *ctx, int index, kit::ResultRowSpec &out);
    static void last_row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);   // Review's rows: Unlocks, then Last result
    static void lists_row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);
    static void warn_row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);

    // Member order is flash: 1-byte, 2-byte, 4-byte scalars first (Thumb-1 ldrb/ldrh/ldr), buffers/widgets last.
    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    Stage stage_ K2_BSS_INIT(Stage::Review);
    bool laid_ K2_BSS_INIT(false);                  // the stage's static part is on screen
    bool hero_fine_ K2_BSS_INIT(false);
    bool foot_shown_ K2_BSS_INIT(false);            // a Caution / Error footer is on screen (its end repaints the stage)
    bool foot_stays_ K2_BSS_INIT(false);            // Results: a status holds the footer, the grid ends above it
    uint8_t res_sel_ K2_BSS_INIT(0);                // Results: the unit under the cursor (spectext::pair_item); Warning: the choice
    uint8_t res_stop_ K2_BSS_INIT(0);               // pdspec::Stop of the result on show
    FooterTone foot_tone_ K2_BSS_INIT(FooterTone::Info);
    bool last_known_ K2_BSS_INIT(false);            // last_no_ was read (false: ask again, the first read or the arena was held)
    uint8_t focus_ K2_BSS_INIT(kFocusStart);        // Review: START, the Unlocks row or "Last result"
    bool from_lists_ K2_BSS_INIT(false);            // Results was opened from Lists: BACK returns there
    uint8_t lists_sel_ K2_BSS_INIT(0);              // Lists: the row
    uint16_t hero_color_ K2_BSS_INIT(0);
    uint16_t res_done_ K2_BSS_INIT(0);              // checks with a verdict (the Results strip's done of kRows)
    uint16_t last_no_ K2_BSS_INIT(0);               // "Last result": the card number (0 = no card has a section: no row)
    uint32_t confirm_until_ K2_BSS_INIT(0);
    uint32_t hero_ms_ K2_BSS_INIT(0);               // the last VBUS repaint (4 Hz)
    uint32_t hero_sig_ K2_BSS_INIT(0);
    uint32_t res_secs_ K2_BSS_INIT(0);              // Results: elapsed seconds
    uint32_t lad_key_ K2_BSS_INIT(0);               // Running: the window bar's scale key
    uint32_t res_sig_ K2_BSS_INIT(0);               // Results: summary line signature
    uint32_t note_until_ K2_BSS_INIT(0);
    uint32_t last_gen_ K2_BSS_INIT(0);              // the card generation last_no_ was read at
    std::array<uint16_t, 4> tally_ K2_BSS_ZERO;    // pass, noted (unverified + caps notes), fail, skip: the strip's order
    specsec::ClaimSum claim_ K2_BSS_ZERO;          // count(): the claim over the Caps cells

    StrBuf<28> note_;                    // a refusal for a moment
    StrBuf<28> foot_text_;
    K2_BSS_OBJ(Elem, foot_);

    StrBuf<12> row_text_[2];             // a grid row's value texts (valid until the next callback)
    StrBuf<28> run_txt_;                 // Running: the live tally labels end to end ("12P2N0F60S")
    StrBuf<24> ltext_;                   // a Lists row's offers (valid until the next callback)
    StrBuf<32> lnote_;                   // and its note
    StrBuf<4> ltail_;                    // and its tail
    StrBuf<32> last_name_;               // that card's title

    K2_BSS_OBJ(Field, hero_);            // the 4 Hz VBUS hero (per-digit redraw)
    K2_BSS_OBJ(kit::HeroTail, hero_tail_); // Running: 24 px mV tail on PPS / AVS steps
    std::array<uint32_t, 10> sig_ K2_BSS_ZERO;     // Review 0..2, Waiting 0..9 (runbody::kWaitSigs), Running 0..7
    kit::ActionCell action_;
    kit::ProgressBar prog_;
    kit::ResultGrid grid_;
    kit::WindowBar bar_;
};

}  // namespace k2
