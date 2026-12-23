// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools -> Device twins: what each stored device would get from the charger on the port, and the live proof of it.
// Layout and wording: docs/ui/UI_SYSTEM.md section 9 (the user's design, 2026-11-12).
//
// Two views on one page.
//  List: a kit RowList, a row per twin (its full name, never cut) with a shape marker for the prediction against this charger
//    (solid = full power, half = limited, hollow = 5 V only; half and hollow in amber ink), then "Learn from device". The
//    focused row opens a note ("gets 36 of 55W, cable"). Once a live proof ran on this charger the marker is the kit verdict
//    cell and the note reads the result ("proved 36W", "charger refused 12V"). Footer: the charger's top offer and the count
//    ("PD 20V3A: 2 of 5 full"). OK on a twin opens its detail; OK on Learn reads a device alone on the K2, or (confirm first)
//    interrogates a device inline behind its charger: the K2 resets the link, asks the device, resets it again
//    (twin_hw::inline_start; the footer says "Resetting the link" / "Asking the device").
//  Detail: TopBar "Twin"; the name; the gets / wants block (font 24 watts, a bar of what it gets against what it wants, the
//    contract and what limits it, numbers graded green / amber / red); a header "Source" | name and a 1 px hairline split the
//    block: the charger's facts left, the device's right (fixed levels, PPS ranges); then action rows Prove live, Re-learn from device,
//    Delete twin. The page scrolls by whole lines so the focused action is on screen. Prove live and Delete arm a kit
//    ActionCell (CONFIRM, 5 s drain) like the charger test's START; the proof then shows Asked / VBUS in that box.
// A device inline behind a charger that listed nothing (the K2 joined after the contract): the list gets a last row, "Ask charger
//  again". OK arms (the Hard Reset drops VBUS), the second OK sends the one inline Hard Reset (the lab override of `pd reset
//  --inline --confirm`); the footer says "Asking the charger again", then "Charger offered again" (the predictions fill in) or
//  "Charger did not offer" after kRenegWaitMs.
// The page keeps a small cache of the library (name + prediction per twin, 12 at most) and repredicts only when the library
// or the charger's list (twin_hw::predict_stamp) changed; painting never reads flash. The detail's twin is read once when it
// opens (and again after the library changes).
#pragma once
#include <array>
#include <cstdint>
#include <string_view>

#include "k2/twin/library.hpp"
#include "k2/twin/predict.hpp"
#include "k2/twin/twin_hw.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/twin_rows.hpp"
#include "k2/ui/ui_pages.hpp"

namespace k2 {

class TwinPage final : public PageBase {
public:
    explicit TwinPage(UiContext &c) : PageBase(c, Page::Count, rail::kTwins) {}
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    void enter() override;
    void leave() override;
    const ListState &list_state() const { return ctx_.rows.state(); }
    int cursor() const { return sel_; }
    bool in_detail() const { return detail_; }
    bool in_details() const { return details_; }     // the read-only Details page over the detail
    int details_first() const { return dfirst_; }     // Details scroll index (grid lines, then rows) off the top
    int details_max() const { return dmax_; }         // ... its last value
    int details_grid() const { return dgrid_n_; }     // the sink PDO grid's lines
    const kit::ResultGrid &details_grid_view() const { return dgrid_; }
    int action() const { return act_; }            // the focused action row of the detail (kActDetails .. kActDelete)
    int first_line() const { return first_; }      // detail lines scrolled off the top
    int body_lines() const { return line_count(); }   // the detail's KvTable lines (tests)
    bool avs_late_row() const { return late_lines() != 0; }   // the AVS order caution row is in the detail
    bool armed() const { return arm_ != Arm::None; }
    bool reading() const { return learn_wait_; }
    bool asking_again() const { return renego_wait_; }   // this page's inline Hard Reset was sent; the charger has not listed yet
    bool asking() const { return iq_wait_; }       // this page's inline interrogation is running
    std::string_view footer() const { return foot_text_.view(); }   // what the footer shows now (tests, remote screenshots)
    // The detail's facts rows (0 fixed levels, 1 PPS ranges when listed): the charger's text on the left, the device's on the right.
    std::string_view info_left(int i) const { return info_l_[static_cast<std::size_t>(i)].view(); }
    std::string_view info_right(int i) const { return info_r_[static_cast<std::size_t>(i)].view(); }
    // The dim word a detail line shows without a prediction (1 gets, 3 contract): never "--".
    std::string_view empty_word(int line) const;
    // Row `index` as the list (or the detail's action list) paints it (views stay valid until the next call into the page).
    void peek(int index, bool focused, kit::RowSpec &out) { build_row(index, focused, out); }

    static constexpr int kActions = 5;
    static constexpr int kActDetails = 0, kActProve = 1, kActCompat = 2, kActLearn = 3, kActDelete = 4;
    static constexpr uint32_t kRenegWaitMs = 10000;   // after the Hard Reset: VBUS back and the charger's Source_Capabilities

private:
    struct Entry {                                           // all-zero by default: list_ has no constructor on the K2
        uint8_t seq = 0;
        bool have = false;                                   // a prediction exists (the charger listed something)
        twin::Outcome out{};
        std::array<char, twin::kNameMax + 1> name{};
    };
    enum class Arm : uint8_t { None, Prove, Delete, Learn, Renego };   // Learn: an inline interrogation (it resets the link twice); Renego: one inline Hard Reset
    static void row_fn(void *self, int index, bool focused, kit::RowSpec &out);
    void build_row(int index, bool focused, kit::RowSpec &out);
    void build_list_row(int index, bool focused, kit::RowSpec &out);
    void build_action_row(int index, bool focused, kit::RowSpec &out);
    void build_details_row(int index, kit::RowSpec &out);
    int details_rows() const;
    void show_details(bool on);                              // OK on Details / BACK from it
    void entry_note(const Entry &e, bool running_this, StrBuf<40> &out) const;
    void reload();                                           // the library and the predictions
    [[gnu::noinline]] void compose_footer();
    void say(const char *text, uint16_t color);
    void learn();
    void learned(const twin_hw::Learned &r, bool contract_changed);
    void learn_row(uint32_t now_ms);                         // OK on Learn / Re-learn: read a device alone first, then learn
    void learn_wait_end();
    void learn_inline();                                     // OK on Learn with a device inline: arm, then interrogate it
    void learn_inline_end();                                 // the interrogation this page started is over: say what it learned
    void renego_poll(uint32_t now_ms);                       // each tick: the wait for the list, and the row's visibility
    void renegotiate();                                    // OK on "Ask charger again": arm, then one inline Hard Reset; the charger relists
    void run_entry(const Entry &e);
    void open_detail();
    void close_detail();
    void delete_twin();
    void repaint();                                          // title, body and footer of the current view
    // Detail layout: the body lines (name, gets, bar, contract, rule, InfoBlock) and where the action box starts.
    int late_lines() const { const Entry *e = det_entry(); return e && e->have && e->out.avs_late ? 1 : 0; }   // the AVS order caution row
    int line_count() const { return 4 + late_lines() + 2 * info_n_; }
    int16_t line_h(int i) const;
    [[gnu::noinline]] bool paint_line(int i, int16_t y, uint32_t &sig);
    void layout_detail();                                    // first_ and the action box for the focused action
    [[gnu::noinline]] void paint_detail(uint32_t now_ms);
    [[gnu::noinline]] void build_info(const twin::Twin &det);                  // the charger (left) and device (right) fact columns of the open twin
    int rows() const { return details_ ? details_rows() : detail_ ? kActions : n_ + 1 + (renego_ok_ ? 1 : 0); }   // twins + the Learn row (+ "Ask charger again")
    int list_last() const { return n_ + (renego_ok_ ? 1 : 0); }                         // the last list row
    bool running() const;
    const Entry *entry_by_seq(uint8_t seq) const;
    const Entry *det_entry() const { return entry_by_seq(det_seq_); }

    // Scalars grouped by access width (u8/bool < 32 B, u16 < 64 B, u32/int < 128 B) for 16-bit Thumb-1 offsets; buffers last.
    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    bool have_caps_ K2_BSS_INIT(false);
    bool dev_src_ K2_BSS_INIT(false);                        // the partner powering the K2 is a device alone (twin_hw::source_is_device)
    bool loaded_ K2_BSS_INIT(false);
    bool wake_ok_ K2_BSS_INIT(false);                        // no list, a charger waits on the plug: Prove live may wake it (twin_hw::can_wake)
    bool hide_proof_ K2_BSS_INIT(false);                     // another charger since the last run: its verdicts no longer apply
    bool learn_wait_ K2_BSS_INIT(false);                     // this page started an Identify and learns when it ends
    bool iq_wait_ K2_BSS_INIT(false);                        // this page started an inline interrogation (twin_hw::inline_*)
    bool renego_ok_ K2_BSS_INIT(false);                      // a device is inline and the charger listed nothing: the "Ask charger again" row shows
    bool renego_wait_ K2_BSS_INIT(false);                    // this page sent the Hard Reset and waits for the charger's list
    bool started_ K2_BSS_INIT(false);                        // this page started the run in flight (leave() stops only that one)
    bool toast_drawn_ K2_BSS_INIT(false);                    // floating toast pill is currently on screen
    bool detail_ K2_BSS_INIT(false);
    bool details_ K2_BSS_INIT(false);                        // the Details page is open (over the detail)
    Arm arm_ K2_BSS_INIT(Arm::None);
    FooterTone foot_tone_ K2_BSS_INIT(FooterTone::Info);
    uint8_t det_seq_ K2_BSS_INIT(0);
    uint8_t det_pdos_ K2_BSS_INIT(0);                        // sink PDO count of open twin
    uint16_t note_color_ K2_BSS_INIT(0);
    int16_t box_y_ = kit::kListBottom;                       // top of the action box (rows, the armed cell, the proof)
    int16_t drows_y_ = kit::kBodyY;                          // where the rows start (under the grid while it shows)
    int n_ K2_BSS_INIT(0);
    int full_ K2_BSS_INIT(0);
    int sel_ K2_BSS_INIT(0);                                 // list cursor
    int act_ K2_BSS_INIT(0);                                 // focused action row
    int first_ K2_BSS_INIT(0);                               // body lines scrolled off the top
    int info_n_ K2_BSS_INIT(0);                              // InfoBlock lines: 2..3 (fixed levels, PPS ranges)
    int dfirst_ K2_BSS_INIT(0);                              // its first shown row (PLUS / MINUS scroll)
    int dgrid_n_ K2_BSS_INIT(0);                             // grid lines of det_
    int dmax_ K2_BSS_INIT(0);                                // the last scroll index (grid lines + the rows' own range)
    uint32_t learn_wait_until_ K2_BSS_INIT(0);
    uint32_t renego_until_ K2_BSS_INIT(0);
    uint32_t gen_ K2_BSS_INIT(0), stamp_ K2_BSS_INIT(0);
    uint32_t armed_until_ K2_BSS_INIT(0);
    uint32_t note_until_ K2_BSS_INIT(0);
    uint32_t proof_session_ K2_BSS_INIT(0);                  // the attach (fusb302::session) the last run ended on: its verdicts hold there
    uint32_t det_want_mw_ K2_BSS_INIT(0);                    // what the open twin wants (0 if no sink PDOs)
    uint32_t det_sig_ K2_BSS_INIT(0);                        // what the body was last painted from (0 = repaint, 1 = in work)
    uint32_t vbus_sig_ K2_BSS_INIT(0);                       // proof box VBUS signature (0 = unpainted)
    uint32_t vbus_next_ K2_BSS_INIT(0);
    uint32_t draw_mw_ K2_BSS_INIT(0);                        // the live draw of a twin with no sink PDOs, as last painted (milliwatts)
    uint32_t draw_sig_mw_ = 0xFFFFFFFFu;                     // draw_mw_ last painted on line 1
    uint32_t draw_next_ K2_BSS_INIT(0);                      // next time the draw is sampled for the body's repaint signature
    uint32_t step_sig_ K2_BSS_INIT(0);                       // proof box Step/Asked signature (0 = unpainted)
    uint32_t box_sig_ K2_BSS_INIT(0);                        // where the action box is and what it holds (0 = unpainted)
    std::array<uint32_t, 12> line_sig_ K2_BSS_ZERO;          // what each body line on the panel says (0 = unpainted)
    void arm(Arm a);   // the confirm window opens: a second OK within Ui::kConfirmWindowMs acts
    static void grid_fn(void *ctx, int index, kit::ResultRowSpec &out);
    void layout_details();                                   // places the grid and the rows for dfirst_
    StrBuf<16> offer_;                                       // the charger's top offer ("PD 20V3A"), empty without a list
    StrBuf<28> foot_text_;   // kFooterCells (27) characters and the NUL
    StrBuf<28> note_;                                        // refusal / result line (a footer text: up to 27 characters)
    StrBuf<40> row_note_;                                    // the row row_fn is building (RowSpec views point into it)
    K2_BSS_OBJ(Elem, foot_);                                 // footer element cache (draw_footer_cached)
    std::array<StrBuf<24>, 2> info_l_;                       // the charger's facts, left column
    std::array<StrBuf<24>, 2> info_r_;                       // the device's facts, right column
    kit::ActionCell cell_;
    kit::ResultGrid dgrid_;
    twin_rows::Row drow_;                                    // the Details row row_fn is building (RowSpec views point into it)
    twin_rows::GridText gtxt_;                               // the grid line grid_fn is building
    K2_BSS_OBJ(twin::Twin, det_);                            // the open twin's record, read once on open and on reload()
    using EntryList = std::array<Entry, twin::kCapacity>;
    K2_BSS_OBJ(EntryList, list_);
};

}  // namespace k2
