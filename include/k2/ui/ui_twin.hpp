// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools -> Device twins: saved device predictions against the attached charger and live proof.
// Lean kit-based layout (208x240 portrait and 240x208 landscape):
//  List: kit RowList of saved twins (prediction marker + name + focused note) + "Learn from device".
//  Detail: compact kit::kv_row summary (Power, Contract, Limit, Offer, Wants) + 3 action rows
//          (Prove live, Re-learn, Delete twin) / armed CONFIRM cell / live proof Asked+VBUS box.
#pragma once
#include <array>
#include <cstdint>
#include <string_view>

#include "k2/twin/library.hpp"
#include "k2/twin/predict.hpp"
#include "k2/twin/twin_hw.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/ui_pages.hpp"

namespace k2 {

class TwinPage final : public PageBase {
public:
    explicit TwinPage(UiContext &c) : PageBase(c, Page::Count, rail::kTwins, Icon::Phone) {}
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
    int action() const { return act_; }            // 0 Prove live, 1 Re-learn, 2 Delete
    bool armed() const { return arm_ != Arm::None; }
    bool reading() const { return learn_wait_; }
    bool asking() const { return iq_wait_; }
    std::string_view footer() const { return foot_text_.view(); }
    std::string_view offer_text() const { return det_offer_.view(); }
    std::string_view wants_text() const { return det_wants_.view(); }
    void peek(int index, bool focused, kit::RowSpec &out) { build_row(index, focused, out); }

    static constexpr int kActions = 3;

private:
    struct Entry {
        uint8_t seq = 0;
        bool have = false;
        twin::Outcome out{};
        std::array<char, twin::kNameMax + 1> name{};
    };
    enum class Arm : uint8_t { None, Prove, Delete, Learn };
    static void row_fn(void *self, int index, bool focused, kit::RowSpec &out);
    void build_row(int index, bool focused, kit::RowSpec &out);
    void entry_note(const Entry &e, bool running_this, StrBuf<40> &out) const;
    [[gnu::noinline]] void reload();
    [[gnu::noinline]] void compose_footer();
    void clear_note();
    bool check_confirm(Arm a);
    void arm_confirm(Arm a);
    void say(std::string_view text, uint16_t color);
    void learn();
    void learned(const twin_hw::Learned &r, bool contract_changed);
    void learn_row(uint32_t now_ms);
    void learn_wait_end();
    void learn_inline();
    void learn_inline_end();
    void run_entry(const Entry &e);
    void open_detail();
    void close_detail();
    void delete_twin();
    void repaint();
    [[gnu::noinline]] void paint_detail(uint32_t now_ms);
    void build_caps_summary(const twin::Twin &det);
    int rows() const { return detail_ ? kActions : n_ + 1; }
    bool running() const;
    const Entry *entry_by_seq(uint8_t seq) const;
    const Entry *det_entry() const { return entry_by_seq(det_seq_); }

    std::array<Entry, twin::kCapacity> list_{};
    int n_ = 0;
    int full_ = 0;
    bool have_caps_ = false;
    bool loaded_ = false;
    bool wake_ok_ = false;
    bool hide_proof_ = false;
    bool learn_wait_ = false;
    uint32_t learn_wait_until_ = 0;
    bool iq_wait_ = false;
    bool started_ = false;
    uint32_t gen_ = 0, stamp_ = 0;
    int sel_ = 0;
    Arm arm_ = Arm::None;
    uint32_t armed_until_ = 0;
    StrBuf<16> offer_;
    StrBuf<28> foot_text_;
    FooterTone foot_tone_ = FooterTone::Info;
    StrBuf<28> note_;
    uint16_t note_color_ = 0;
    uint32_t note_until_ = 0;
    StrBuf<40> row_note_;
    Elem foot_;

    // ---- detail ----
    bool detail_ = false;
    uint8_t det_seq_ = 0;
    uint8_t det_pdos_ = 0;
    uint32_t det_want_mw_ = 0;
    int act_ = 0;
    uint32_t det_sig_ = 0;
    StrBuf<24> det_offer_;
    StrBuf<24> det_wants_;
    kit::ActionCell cell_;
    uint32_t vbus_sig_ = 0;
    uint32_t vbus_next_ = 0;
    uint32_t step_sig_ = 0;
};

}  // namespace k2
