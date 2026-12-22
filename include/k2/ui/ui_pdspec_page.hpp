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
    unsigned tally(int i) const { return tally_[static_cast<std::size_t>(i)]; }   // pass, fail, skip
    unsigned tally_note() const { return tally_note_; }                            // unverified + caps notes
    const specsec::ClaimSum& claim() const { return claim_; }                      // the revision claim (the line and the Claim row)
    // The rows as the ResultGrid gets them (the tests read them the same way).
    void result_row(int index, kit::ResultRowSpec &out);
    // Review's "Last result" row (the newest PD SPEC section on a card; absent when no card has one).
    bool has_last() const { return last_no_ != 0; }
    bool last_focused() const { return last_focus_; }
    bool unlocks_focused() const { return unl_focus_; }
    int list_selected() const { return lists_sel_; }
    // The Lists row as the RowList gets it (the tests read it the same way).
    void list_row(int index, kit::RowSpec &out);
    std::string_view last_title() const { return last_name_.view(); }

private:
    PdSpecSession &session() const;
    void go(Stage s);
    void say(const char *text, uint16_t color);
    void compose_footer(uint32_t now_ms);
    bool start_run();
    void count();                                  // the pass / fail / skip / note counters of the engine's result
    specsec::Cell cell_at(int i) const;            // the cell of kToolOrder[i] (pending without an engine)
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
    void put_kv(const kit::KvLayout &l, int row, int sig_idx, std::string_view text, uint16_t color, int box_px, int &spent, int cap
                K2_TRUNC_DECL);

    void sync_last();                              // Review: the "Last result" card (re-read when the card database changed)
    bool open_last();                              // OK on the row: the Cards page on that card's PD SPEC section

    bool on_review(Event e);
    bool on_results(Event e);
    bool share();                                  // Long OK on Results: the QR record

    static void result_row_fn(void *ctx, int index, kit::ResultRowSpec &out);
    static void last_row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);   // Review's rows: Unlocks, then Last result
    static void lists_row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);
    static void warn_row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);

    Stage stage_ = Stage::Review;
    bool laid_ = false;                  // the stage's static part is on screen
    uint32_t confirm_until_ = 0;
    uint32_t hero_ms_ = 0;               // the last VBUS repaint (4 Hz)
    uint16_t hero_color_ = 0;
    uint32_t hero_sig_ = 0;
    bool hero_fine_ = false;
    bool foot_shown_ = false;            // a Caution / Error footer is on screen (its end repaints the stage)
    uint32_t clock_s_ = 0xFFFFFFFF;      // Running: the elapsed second last painted
    int res_sel_ = 0;                    // Results: the unit under the cursor (spectext::pair_item)
    std::array<uint16_t, 3> tally_{};    // pass, fail, skip
    uint16_t tally_note_ = 0;            // unverified + caps notes
    uint16_t res_done_ = 0;              // checks with a verdict (the Results strip's done of kRows)
    uint32_t res_secs_ = 0;              // Results: elapsed seconds
    uint32_t lad_key_ = 0;               // Running: the window bar's scale key
    specsec::ClaimSum claim_{};          // count(): the claim over the Caps cells
    uint32_t res_sig_ = 0;               // Results: summary line signature
    uint8_t res_stop_ = 0;               // pdspec::Stop of the result on show

    StrBuf<28> note_;                    // a refusal for a moment
    uint16_t note_color_ = 0;
    uint32_t note_until_ = 0;
    StrBuf<28> foot_text_;
    FooterTone foot_tone_ = FooterTone::Info;
    Elem foot_;

    StrBuf<12> row_text_[2];             // a grid row's value texts (valid until the next callback)
    std::array<char[8], 4> run_txt_{};   // Running: live tally cell labels ("12P", "0F", "60S", "2N")

    uint16_t last_no_ = 0;               // "Last result": the card number (0 = no card has a section: no row)
    uint32_t last_gen_ = 0;              // the card generation last_no_ was read at
    bool last_known_ = false;            // last_no_ was read (false: ask again, the first read or the arena was held)
    bool last_focus_ = false;            // Review: "Last result" has the focus, not START
    bool unl_focus_ = false;             // Review: the Unlocks row has the focus
    bool from_lists_ = false;            // Results was opened from Lists: BACK returns there
    uint8_t lists_sel_ = 0;              // Lists: the row
    StrBuf<24> ltext_;                   // a Lists row's offers (valid until the next callback)
    StrBuf<32> lnote_;                   // and its note
    StrBuf<4> ltail_;                    // and its tail
    StrBuf<32> last_name_;               // that card's title

    Field hero_;                         // the 4 Hz VBUS hero (per-digit redraw)
    kit::HeroTail hero_tail_;            // Running: 24 px mV tail on PPS / AVS steps
    std::array<uint32_t, 10> sig_{};     // Review 0..2, Waiting 0..9 (runbody::kWaitSigs), Running 0..7
    kit::ActionCell action_;
    kit::ProgressBar prog_;
    kit::ResultGrid grid_;
    kit::WindowBar bar_;
};

}  // namespace k2
