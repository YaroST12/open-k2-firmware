// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Offline compatibility checker UI (Charger x Cable x Sink) on one page: the verdict band and its Pick / Limit lines, then one list,
// the Source, Cable and Sink rows (OK opens a picker) over the charger's offers. While an item is missing the band says what to do.
#pragma once
#include <cstdint>

#include "k2/twin/compat.hpp"
#include "k2/ui/ui_pages.hpp"

namespace k2 {

// Initial slot seed passed when opening Menu::Compat from a Library Detail page.
struct CompatSeed {
    enum class Kind : std::uint8_t { None = 0, Source, Cable, Sink };
    Kind kind = Kind::None;
    std::uint8_t pad_ = 0;
    std::uint16_t id = 0;  // card_no (Source), emlib seq (Cable), twin seq (Sink)

    static constexpr CompatSeed source(std::uint16_t card_no) { return {Kind::Source, 0, card_no}; }
    static constexpr CompatSeed cable(std::uint16_t seq) { return {Kind::Cable, 0, seq}; }
    static constexpr CompatSeed sink(std::uint8_t seq) { return {Kind::Sink, 0, seq}; }
};
static_assert(sizeof(CompatSeed) == 4, "CompatSeed stays 4 bytes");

class CompatPage final : public PageBase {
public:
    enum class View : std::uint8_t { Result, Pick };
    enum class Need : std::uint8_t { None, Charger, List, Sink };   // what the verdict waits for (List: the charger has no saved PD list)
    static constexpr int kItems = 3;                                // the first rows: Source, Cable, Sink; the offers follow

    CompatPage(UiContext &c, CompatSeed seed = {})
        : PageBase(c, Page::Count, rail::kCompat), seed_(seed) {}

    void enter() override;
    void leave() override;
    bool on_event(Event e) override;
    void draw_static() override;
    void update(std::uint32_t now_ms) override;
    void invalidate() override;
    Strip labels() const override;

    ListState list_state() const;
    View view() const { return view_; }
    Need need() const { return need_; }
    int row() const { return sel_; }
    std::uint16_t source_no() const { return src_no_; }
    std::uint16_t cable_seq() const { return cab_seq_; }
    std::uint8_t cable_builtin() const { return cab_builtin_; }
    std::uint8_t sink_seq() const { return sink_seq_; }
    const compat::Result &result() const { return u_.res.res; }

private:
    static constexpr std::size_t kMaxPickIds = emlib::kCapacity;   // the longest saved list (cables; cards 64, twins 12)
    static constexpr int kPickSlots = 8;                            // kit::kWindowRows: the rows one picker window shows
    static constexpr std::size_t kNameBytes = emlib::kNameMax + 1;   // a saved cable's or twin's whole name
    static constexpr std::size_t kTitleBytes = 32;                 // a card's title (cards_title_text)

    void prefill();
    void load_source_meta();
    void load_cable_meta();
    void load_sink_meta();
    void open_picker(std::uint8_t slot);
    void select_picked(std::uint8_t idx);
    unsigned list_saved(std::uint16_t (&ids)[kMaxPickIds]) const;
    void fill_pick(int first);
    void show_result(bool stay);   // stay: the cursor on the item just picked, else where the user goes on
    int rows() const { return view_ == View::Pick ? pick_n_ : kItems + u_.res.res.n_rows; }
    void paint_result_head(bool full);
    void item_row(int i, kit::RowSpec &out);

    static void pick_row_fn(void *self, int index, bool focused, kit::RowSpec &out);
    static void res_row_fn(void *self, int index, bool focused, kit::RowSpec &out);

    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    CompatSeed seed_ K2_BSS_ZERO;
    View view_ K2_BSS_INIT(View::Result);
    Need need_ K2_BSS_INIT(Need::None);
    std::uint8_t pick_slot_ K2_BSS_INIT(0);   // Active picker slot: 0 = Source, 1 = Cable, 2 = Sink
    std::uint8_t pick_sel_ K2_BSS_INIT(0);    // Picker cursor
    std::uint8_t pick_n_ K2_BSS_INIT(0);      // Picker total rows (for Cable includes 3 built-ins)
    std::uint8_t sel_ K2_BSS_INIT(0);         // Result cursor: an item row, then the offers
    bool src_has_caps_ K2_BSS_INIT(false);

    std::uint16_t src_no_ K2_BSS_INIT(0);
    std::uint8_t cab_builtin_ K2_BSS_INIT(0); // 0 = Plain 3A, 1 = 5A 20V, 2 = 5A 50V EPR
    std::uint8_t sink_seq_ K2_BSS_INIT(0);

    std::uint16_t src_w_ K2_BSS_INIT(0);
    std::uint16_t cab_mv_ = 20000;
    std::uint16_t cab_ma_ = 3000;
    std::uint16_t sink_w_ K2_BSS_INIT(0);
    std::uint16_t cab_seq_ K2_BSS_INIT(0);

    char cab_name_[kNameBytes] K2_BSS_ZERO;
    char sink_name_[kNameBytes] K2_BSS_ZERO;

    K2_BSS_OBJ(Elem, head_elem_);
    std::uint32_t view_sig_ K2_BSS_INIT(0);

    // Picker IDs and Result rows are mutually exclusive views, so they share one union along with their row_fn backing buffers.
    // A visible saved row, read once in update() (never in row_fn: the RowList calls it ~10 times per repaint). Slot
    // row % kPickSlots; row 0xFF = empty.
    struct PickRow {
        std::uint8_t row = 0xFF;
        bool on = false;
        std::uint16_t w = 0;   // watts, 0 = unknown
        char name[kTitleBytes]{};
    };
    struct PickData {
        PickRow rows[kPickSlots]{};
    };
    struct ResData {
        compat::Result res{};
        StrBuf<24> text;
    };
    union Payload {
        PickData pick;
        ResData res;
        Payload() : pick{} {}
    } u_{};
    char src_name_[kTitleBytes] K2_BSS_ZERO;
    char tail_[8] K2_BSS_ZERO;                // a row's watts (valid until the next row callback)
};

static_assert(sizeof(CompatPage) <= 496, "CompatPage fits the Connection + Cards + Compat arena budget (ui.hpp checks the chain)");

}  // namespace k2
