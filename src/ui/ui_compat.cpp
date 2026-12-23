// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Offline compatibility checker UI (Charger x Cable x Sink): 3-section kit::Section Setup (no CHECK button),
// per-slot Picker RowList, auto-transition into Result when all 3 slots are filled, and Setup on SOURCE when the charger has no saved PD list.
#include "k2/ui/ui_compat.hpp"

#include <algorithm>
#include <cstring>
#include <new>

#include "k2/chargertest/report_card_hw.hpp"
#include "k2/core/round.hpp"
#include "k2/core/scratch.hpp"
#include "k2/core/storage.hpp"
#include "k2/core/strpack.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/pd.hpp"
#include "k2/ui/home_model.hpp"
#include "k2/ui/offer_rows.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui_cable_list.hpp"
#include "k2/ui/ui.hpp"

namespace k2 {
namespace {

namespace rc = report_card;

// Setup: three sections on the Link Overview's text rows (kit::Section).

// Result view geometry: 28 px verdict band (kit::draw_verdict) + 1 px rule + 2-row KvTable (29..73) + 1 px rule + PDO RowList (74..240).
constexpr int16_t kBandH = 28;
constexpr int16_t kKvY = kBandH + 1;
constexpr int16_t kKvPitch = 22;
// Value worst cases: "PPS 20.98V 4.95A" (16), "Charger 240/240W" (16).
constexpr kit::KvLayout kResKv{kKvY, kKvPitch, 6, nullptr, nullptr, 54, 16, Align::Left, true};
static_assert(kResKv.value_x + kResKv.value_chars * int(kSmallAdvPx) <= 208 - 6, "Result value box stays on the body");
constexpr int16_t kResRuleY = kKvY + 2 * kKvPitch;
constexpr int16_t kResListY = kResRuleY + 1;
static_assert(kResListY == 74, "Result PDO RowList starts at y=74 with 166 px height");

// Width-checked static copy tables.
constexpr const char *kSlotTags[3] = {K2_P("SOURCE"), K2_P("CABLE"), "SINK"};
constexpr const char *kEmptyHints[2] = {K2_P("Pick charger"), K2_P("Pick sink")};
constexpr auto kVerdictWords = strpack::texts<"FULL", "LIMITED", "5V ONLY", "MISMATCH", "NO MATCH">;
constexpr auto kLimitWords = strpack::texts<"Full", "Sink", "Charger", "Cable">;   // by twin::Limiter
static_assert(int(twin::Limiter::None) == 0 && int(twin::Limiter::Device) == 1 && int(twin::Limiter::Charger) == 2 &&
              int(twin::Limiter::Cable) == 3, "kLimitWords follows twin::Limiter");
constexpr const char *kPickEmpty[2] = {K2_P("No saved chargers"), K2_P("No saved sinks")};
constexpr const char *kSavedCable = K2_P("Saved cable");
constexpr const char *kSavedSink = K2_P("Saved sink");

static_assert(all_fit_p(kSlotTags, kLabelAdv, kit::kSecChipEnd - kit::kSecBadgeX - 60), "Setup section name fits beside its chips");
static_assert(all_fit_p(kEmptyHints, kLabelAdv, kit::kSecRight - kit::kSecBadgeX), "Setup empty hint fits");
static_assert(all_fit_p(kVerdictWords, kSmallAdvPx, 208 - 5 * int(kSmallAdvPx) - 8), "verdict word + \" 240W\" fits the band");
static_assert(all_fit_p(kPickEmpty, kSmallAdvPx, 208 - ListView::kBarW - kit::kTextX), "Picker empty row fits");

void copy_str(char *dst, std::size_t cap, std::string_view src) {
    if (cap == 0) return;
    StrBuf<32> b;
    b.put(src);
    const std::string_view v = b.view();
    const std::size_t n = std::min(v.size(), cap - 1);
    if (n) std::memcpy(dst, v.data(), n);
    dst[n] = '\0';
}

// The card's title as the Charger results list shows it (an unnamed card: vendor + power + N<no>).
void format_card_name(const rc::Card &c, char *out, std::size_t cap) {
    StrBuf<32> b;
    cards_title_text(c, b);
    copy_str(out, cap, b.view());
}

// An offer's kind word (offers::stack_kind) and value: "PD 20V 5A", "PPS 3.3-21V 5A", "AVS 15-28V 140W".
void format_pdo_text(const pd::Pdo &p, StrBufBase &b) {
    b.fmt<"%s ">(kit::kind_word(static_cast<kit::OfferKind>(static_cast<int>(offers::stack_kind(p)) + 1)));
    if (p.min_mv != p.max_mv && p.type != pd::PdoType::Fixed) b.fmt<"%l-">(p.min_mv);
    b.fmt<"%lV ">(p.max_mv);
    if (p.type == pd::PdoType::Avs && p.max_mw > 0) b.fmt<"%wW">(p.max_mw);
    else b.fmt<"%lA">(p.max_ma);
}

// The card's PD list: 1 = the saved one (with its PDP), 2 = the live one when the card is the charger on the port, 0 = none.
[[gnu::noinline]] int source_caps(uint16_t no, pd::SourceCaps &caps, uint16_t &pdp_w) {
    if (rc::hw::load_caps(no, caps, pdp_w) && caps.valid && caps.num_pdos > 0) return 1;
    const pd::SourceCaps &live = fusb302::caps();
    if (!live.valid || live.num_pdos == 0 || rc::hw::entry_for(live_card_identity()) != no) return 0;
    caps = live;
    return 2;
}

void put_watts(char *dst, std::size_t cap, uint32_t w) {
    StrBuf<8> b;
    b.fmt<"%uW">(w);
    copy_str(dst, cap, b.view());
}

uint16_t cable_watts(uint16_t mv, uint16_t ma) {
    if (mv > 20000 && ma >= 5000) return 240;
    return static_cast<uint16_t>(round::mv_ma_to_w(mv, ma));
}

// What a saved item of picker slot `slot` (0 cards, 1 cables, 2 twins) carries for the page: its watts (card PDP, cable rating, the
// twin's want) and a cable's rating.
struct ItemMeta {
    uint16_t w = 0, mv = 0, ma = 0;
};

// One saved item: its name (the fallback words when unnamed or unread) and meta; false when the record could not be read.
[[gnu::noinline]] bool read_item(uint8_t slot, uint16_t id, char *name, std::size_t cap, ItemMeta &m) {
    m = ItemMeta{};
    if (slot == 0) {
        rc::Card c{};
        if (rc::hw::get(id, c)) {
            format_card_name(c, name, cap);
            m.w = c.id.pdp_w;
            return true;
        }
        StrBuf<12> nb;
        nb.fmt<"Card N%u">(id);
        copy_str(name, cap, nb.view());
        return false;
    }
    if (slot == 1) {
        emlib::Entry ent{};
        const bool ok = storage::lib_get(id, ent);
        copy_str(name, cap, ok && ent.name[0] ? ent.name.data() : kSavedCable);
        if (ok) {
            const compat::CableSpec sp = compat::cable_from_record(ent.rec);
            m.mv = sp.max_mv;
            m.ma = sp.max_ma;
            m.w = cable_watts(sp.max_mv, sp.max_ma);
        }
        return ok;
    }
    twin::Twin t{};
    const bool ok = storage::twin_get(static_cast<uint8_t>(id), t);
    copy_str(name, cap, ok && t.name[0] ? t.name.data() : kSavedSink);
    if (ok) {
        m.w = static_cast<uint16_t>(std::min<uint32_t>(round::mw_to_w(twin::want_mw(t)), 0xFFFFu));
    }
    return ok;
}

}  // namespace

void CompatPage::enter() {
    view_ = View::Setup;
    slot_ = 0;
    pick_slot_ = 0;
    pick_sel_ = 0;
    pick_n_ = 0;
    res_sel_ = 0;
    src_no_ = 0;
    cab_seq_ = 0;
    cab_builtin_ = 0;
    sink_seq_ = 0;
    invalidate();
    prefill();
    load_source_meta();
    load_cable_meta();
    load_sink_meta();
    show_filled();
}

void CompatPage::leave() {
    invalidate();
}

void CompatPage::invalidate() {
    for (uint32_t &s : slice_sig_) s = 0;
    end_sig_ = 0;
    head_elem_.invalidate();
    view_sig_ = 0;
    ctx_.rows.invalidate();
}

[[gnu::noinline]] void CompatPage::prefill() {
    if (seed_.kind == CompatSeed::Kind::Source) src_no_ = seed_.id;
    else if (seed_.kind == CompatSeed::Kind::Cable) cab_seq_ = seed_.id;
    else if (seed_.kind == CompatSeed::Kind::Sink) sink_seq_ = static_cast<uint8_t>(seed_.id);

    // Pre-fill the other two slots from the live port when a saved library item matches.
    if (src_no_ == 0) {
        const rc::Identity live_id = live_card_identity();
        if (live_id.pdp_w != 0 || pd::real_vid(live_id.vid) || fusb302::caps().valid) {
            const uint16_t hit = rc::hw::entry_for(live_id);
            if (hit != 0) src_no_ = hit;
        }
    }
    if (seed_.kind != CompatSeed::Kind::Cable) {
        const uint16_t hit = storage::lib_find_current();
        if (hit != 0) cab_seq_ = hit;
    }
    if (sink_seq_ == 0) {
        const pd::Identity &sid = fusb302::sink_vdm().identity.valid ? fusb302::sink_vdm().identity : fusb302::identify_identity();
        if (sid.valid && pd::real_vid(sid.vid)) {
            const uint8_t hit = storage::twin_find(sid.vid, sid.pid);
            if (hit != 0) sink_seq_ = hit;
        }
    }
}

[[gnu::noinline]] void CompatPage::load_source_meta() {
    src_name_[0] = '\0';
    src_w_ = 0;
    src_has_caps_ = false;
    if (src_no_ == 0) return;

    ItemMeta m;
    if (!read_item(0, src_no_, src_name_, sizeof(src_name_), m)) {
        src_no_ = 0;
        src_name_[0] = '\0';
        return;
    }
    src_w_ = m.w;

    pd::SourceCaps caps{};
    uint16_t pdp_w = 0;
    const int got = source_caps(src_no_, caps, pdp_w);
    if (got == 0) return;
    src_has_caps_ = true;
    if (got == 2) pdp_w = 0;   // the live list has no stored PDP
    src_w_ = static_cast<uint16_t>(std::max<uint32_t>(rdintent::best_power_w(caps), std::max<uint16_t>(pdp_w, src_w_)));
}

[[gnu::noinline]] void CompatPage::load_cable_meta() {
    cab_name_[0] = '\0';
    if (cab_seq_ != 0) {
        ItemMeta m;
        if (read_item(1, cab_seq_, cab_name_, sizeof(cab_name_), m)) {
            cab_mv_ = m.mv;
            cab_ma_ = m.ma;
            return;
        }
        cab_seq_ = 0;
    }
    const compat::CableSpec sp = compat::builtin_cable(static_cast<compat::BuiltinCable>(cab_builtin_));
    cab_mv_ = sp.max_mv;
    cab_ma_ = sp.max_ma;
    copy_str(cab_name_, sizeof(cab_name_), sp.label);
}

[[gnu::noinline]] void CompatPage::load_sink_meta() {
    sink_name_[0] = '\0';
    sink_w_ = 0;
    if (sink_seq_ == 0) return;

    ItemMeta m;
    if (!read_item(2, sink_seq_, sink_name_, sizeof(sink_name_), m)) {
        sink_seq_ = 0;
        sink_name_[0] = '\0';
        return;
    }
    sink_w_ = m.w;
}

// The saved ids of the open picker, in list order (cards, saved cables, twins): one listing, no record read.
[[gnu::noinline]] unsigned CompatPage::list_saved(std::uint16_t (&ids)[kMaxPickIds]) const {
    if (pick_slot_ == 0) return static_cast<unsigned>(rc::hw::numbers(std::span<uint16_t>(ids, kMaxPickIds)));
    if (pick_slot_ == 1) return std::min<unsigned>(storage::lib_list(std::span<uint16_t>(ids, kMaxPickIds)), kMaxPickIds);
    uint8_t tmp[twin::kCapacity]{};
    const unsigned n = std::min<unsigned>(storage::twin_list(std::span<uint8_t>(tmp)), twin::kCapacity);
    for (unsigned i = 0; i < n; ++i) ids[i] = tmp[i];
    return n;
}

[[gnu::noinline]] void CompatPage::open_picker(std::uint8_t slot) {
    pick_slot_ = slot;
    pick_sel_ = 0;
    pick_n_ = 0;
    u_.pick = PickData{};

    uint16_t ids[kMaxPickIds];
    const unsigned n = list_saved(ids);
    const unsigned base = slot == 1 ? 3u : 0u;   // the cable list opens with the three built-ins
    pick_n_ = static_cast<uint8_t>(std::min(base + n, 254u));
    const uint16_t cur = slot == 0 ? src_no_ : slot == 1 ? cab_seq_ : sink_seq_;
    if (slot == 1 && cab_seq_ == 0) pick_sel_ = cab_builtin_;
    else if (cur != 0)
        for (unsigned i = 0; base + i < pick_n_; ++i)
            if (ids[i] == cur) { pick_sel_ = static_cast<uint8_t>(base + i); break; }
    view_ = View::Pick;
    ctx_.rows.invalidate();
}

// Reads the saved rows of the window [first, first + kPickSlots) that are not cached yet: one listing and one record per
// new row. A card read refused while the scratch arena is busy stays empty and is retried on the next tick.
[[gnu::noinline]] void CompatPage::fill_pick(int first) {
    static_assert(kPickSlots == kit::kWindowRows, "one cache slot per visible picker row");
    const int base = pick_slot_ == 1 ? 3 : 0;
    const int lo = std::max(first, base), end = std::min<int>(first + kPickSlots, pick_n_);
    bool miss = false;
    for (int r = lo; r < end; ++r) miss = miss || u_.pick.rows[r % kPickSlots].row != r;
    if (!miss) return;
    uint16_t ids[kMaxPickIds];
    const unsigned n = list_saved(ids);
    for (int r = lo; r < end; ++r) {
        PickRow &pr = u_.pick.rows[r % kPickSlots];
        if (pr.row == r || unsigned(r - base) >= n) continue;
        const uint16_t id = ids[r - base];
        if (pick_slot_ == 0 && scratch::held()) continue;
        ItemMeta m;
        read_item(pick_slot_, id, pr.name, sizeof(pr.name), m);
        pr.on = id == (pick_slot_ == 0 ? src_no_ : pick_slot_ == 1 ? cab_seq_ : sink_seq_);
        pr.w = m.w;
        pr.row = static_cast<uint8_t>(r);
    }
}

[[gnu::noinline]] void CompatPage::select_picked(std::uint8_t idx) {
    const unsigned base = pick_slot_ == 1 ? 3u : 0u;   // the cable list opens with the three built-ins
    if (idx < base) {
        cab_seq_ = 0;
        cab_builtin_ = idx;
    } else {
        uint16_t ids[kMaxPickIds];
        const unsigned si = idx - base;
        if (si < list_saved(ids)) {
            if (pick_slot_ == 0) src_no_ = ids[si];
            else if (pick_slot_ == 1) cab_seq_ = ids[si];
            else sink_seq_ = static_cast<uint8_t>(ids[si]);
        } else if (pick_slot_ != 1) {   // the saved list shrank under the picker
            view_ = View::Setup;
            return;
        }
    }
    if (pick_slot_ == 0) load_source_meta();
    else if (pick_slot_ == 1) load_cable_meta();
    else load_sink_meta();
    show_filled();
}

// The Result when both lists are in, else Setup on the first empty slot.
void CompatPage::show_filled() {
    if (all_filled()) {
        evaluate_and_show();
    } else {
        view_ = View::Setup;
        slot_ = first_empty_slot();
    }
}

[[gnu::noinline]] void CompatPage::evaluate_and_show() {
    pd::SourceCaps caps{};
    uint16_t pdp_w = 0;
    const int got = source_caps(src_no_, caps, pdp_w);
    if (got == 2) pdp_w = src_w_;
    if (got == 0) {   // no saved PD list: Setup on SOURCE, whose slice says so (NO PD, "No saved PD list")
        view_ = View::Setup;
        slot_ = 0;
        return;
    }

    twin::Twin sink{};
    if (!storage::twin_get(sink_seq_, sink)) {
        sink_seq_ = 0;
        load_sink_meta();
        view_ = View::Setup;
        slot_ = 2;
        return;
    }

    ResData &rd = *new (&u_.res) ResData;   // the Result view's half of the union, built in place
    compat::evaluate_into(rd.res, sink, caps, pdp_w, cab_mv_, cab_ma_);
    res_sel_ = 0;
    // Focus the picked PDO by default if one was chosen.
    for (uint8_t i = 0; i < u_.res.res.n_rows; ++i) {
        if (u_.res.res.rows[i].verdict == compat::PdoVerdict::Pick) {
            res_sel_ = i;
            break;
        }
    }
    view_ = View::Result;
    head_elem_.invalidate();
    ctx_.rows.invalidate();
}

namespace {
// A list cursor moved by -/+ inside 0..n-1 (unchanged when n = 0).
[[gnu::noinline]] void step(uint8_t &sel, Button b, int n) {
    if (n > 0) sel = static_cast<uint8_t>(clamp_row(sel + (b == Button::Plus ? 1 : -1), n - 1));
}
}  // namespace

bool CompatPage::on_event(Event e) {
    if (e.press != Press::Short) return false;
    switch (view_) {
    case View::Setup:
        if (e.button == Button::Minus || e.button == Button::Plus) {
            step(slot_, e.button, 3);
            return true;
        }
        if (e.button == Button::Ok) {
            open_picker(slot_);
            return true;
        }
        return false;  // BACK pops Menu::Compat
    case View::Pick: {
        if (e.button == Button::Back) {
            view_ = View::Setup;
            return true;
        }
        const int n = pick_n_;
        if (e.button == Button::Minus || e.button == Button::Plus) {
            step(pick_sel_, e.button, n);
            return true;
        }
        if (e.button == Button::Ok) {
            if (n > 0) select_picked(pick_sel_);
            else view_ = View::Setup;
            return true;
        }
        return false;
    }
    case View::Result:
        if (e.button == Button::Back) {
            view_ = View::Setup;
            return true;
        }
        if (e.button == Button::Minus || e.button == Button::Plus) {
            step(res_sel_, e.button, u_.res.res.n_rows);
            return true;
        }
        return true;
    }
    return false;
}

Strip CompatPage::labels() const {
    Strip l = base_labels();
    switch (view_) {
    case View::Setup:
        l = list_strip(l, slot_, 3);
        l[Button::Ok] = sl::Pick;
        break;
    case View::Pick:
        l = list_strip(l, pick_sel_, pick_n_);
        l[Button::Ok] = pick_n_ > 0 ? sl::Pick : sl::None;
        break;
    case View::Result:
        l = list_strip(l, res_sel_, u_.res.res.n_rows);
        l[Button::Ok] = sl::None;
        break;
    }
    return l;
}

ListState CompatPage::list_state() const {
    if (view_ == View::Pick && pick_n_ > 0) return ctx_.rows.state();
    if (view_ == View::Result && u_.res.res.n_rows > 0) return ctx_.rows.state();
    return {};
}

void CompatPage::draw_static() {
    view_sig_ = 0;
    for (uint32_t &s : slice_sig_) s = 0;
    end_sig_ = 0;
    head_elem_.invalidate();
    if (view_ == View::Pick) {
        ctx_.rows.init(ctx_.content, kit::kBodyY, &CompatPage::pick_row_fn, this);
    } else if (view_ == View::Result) {
        ctx_.rows.init(ctx_.content, kResListY, &CompatPage::res_row_fn, this);
    }
}

void CompatPage::update(std::uint32_t now_ms) {
    title_badge(false);
    const Surface &c = ctx_.content;
    const uint32_t vsig = static_cast<uint32_t>(view_) + 1u;
    const bool switched = vsig != view_sig_;
    if (switched) {
        if (view_ != View::Setup) pg::clear_body(c, 0);
        draw_static();   // the caches and the view's RowList
        view_sig_ = vsig;
    }

    switch (view_) {
    case View::Setup:
        paint_setup(switched);
        break;
    case View::Pick:
    case View::Result: {
        const bool pick = view_ == View::Pick;
        if (!pick) {
            paint_result_head(switched);
            if (ctx_.budget && ctx_.budget->more) return;
        }
        const int n = pick ? pick_n_ : u_.res.res.n_rows;   // an empty list shows its one placeholder row
        const uint8_t sel = pick ? pick_sel_ : res_sel_;
        ctx_.rows.set_count(n > 0 ? n : 1);
        ctx_.rows.select(n > 0 ? sel : 0);
        if (pick && n > 0) fill_pick(CableIdentityList::window_first(ctx_.rows.state().offset, sel, kPickSlots, n));
        ctx_.rows.draw(now_ms, ctx_.budget);
        break;
    }
    }
}

namespace {

// The name's box: the whole row up to its watts. The longest stored names fit it: a sink or cable name, a card's auto name with its number.
constexpr int kNamePx = kit::kSecRight - kit::kSecBadgeX - (4 + 1) * kLabelAdv;
static_assert(fits_px(kLabelAdv, "123456789012345678901234", kNamePx) && twin::kNameMax == 24 && emlib::kNameMax == 24);
static_assert(fits_px(kLabelAdv, "12345678901234567890 N65535", kNamePx) && rc::kNameMax == 20);

// A Setup row of text: a saved item's name (fitted: external data) with its watts, or a state line.
void name_row(kit::SecOut &o, const char *name, uint16_t w) {
    kit::SecRow row;
    char fb[kFitBuf];
    row.v.put(fit_data(kLabelFont, name, kNamePx, fb));
    row.ink = kit::SecRow::Ink;
    if (w > 0) row.w.fmt<"%uW">(w);
    o.row(row);
}
void state_row(kit::SecOut &o, const char *text, kit::SecRow::Tone ink) {
    kit::SecRow row;
    row.v.put(text);
    row.ink = ink;
    o.row(row);
}

struct SlotRef {
    const CompatPage *page;
    int i;
};

}  // namespace

void CompatPage::fill_section(kit::Section &s, kit::SecOut &o, const void *ctx) {
    const SlotRef &ref = *static_cast<const SlotRef *>(ctx);
    const CompatPage &p = *ref.page;
    const int i = ref.i;
    s.name = kSlotTags[i];
    if (i == 1) {   // CABLE: always filled (a built-in by default)
        if (p.cab_seq_ != 0) s.add(K2_P("SAVED"), kit::Ident::Plain);
        kit::SecRow r;
        r.badge = p.cab_ma_ >= 5000 ? kit::SecRow::Amber : kit::SecRow::Grey;
        r.key = p.cab_ma_ >= 5000 ? "5A" : "3A";
        r.v.put(p.cab_mv_ > 20000 ? K2_R("50V EPR") : K2_R("20V"));
        r.w.fmt<"%uW">(cable_watts(p.cab_mv_, p.cab_ma_));
        o.row(r);
        name_row(o, p.cab_name_, 0);
        return;
    }
    const bool src = i == 0;
    if ((src ? p.src_no_ : p.sink_seq_) == 0) {   // an empty slot
        state_row(o, kEmptyHints[i / 2], kit::SecRow::Dim);
        return;
    }
    if (!src) {   // SINK
        s.add(K2_P("saved"), kit::Ident::Plain);
        name_row(o, p.sink_name_, p.sink_w_);
        return;
    }
    StrBuf<8> no;
    no.fmt<"N%u">(p.src_no_);
    s.add(no.view(), kit::Ident::Plain);
    if (!p.src_has_caps_) {
        s.add(K2_P("NO PD"), kit::Ident::Warn);
        kit::SecRow row;
        row.v.fmt<"No saved PD list">();
        row.ink = kit::SecRow::Warn;
        if (p.src_w_ > 0) row.w.fmt<"%uW">(p.src_w_);
        o.row(row);
        return;
    }
    name_row(o, p.src_name_, p.src_w_);
}

[[gnu::noinline]] void CompatPage::paint_setup(bool full) {
    int16_t y = kit::kBodyY;
    for (int i = 0; i < 3; ++i) {
        const SlotRef ref{this, i};
        int16_t h = 0;
        if (!kit::paint_section(ctx_.content, &CompatPage::fill_section, &ref, y, slot_ == i, false, h, slice_sig_[i], ctx_.budget, full))
            return;
        y = static_cast<int16_t>(y + h);
    }
    if (full || end_sig_ != uint32_t(y) + 1u) {   // the ground above the first section and under the last
        end_sig_ = uint32_t(y) + 1u;
        gfx_fill(ctx_.content, 0, 0, ctx_.content.w, kit::kBodyY, kBg);
        gfx_fill(ctx_.content, 0, y, ctx_.content.w, static_cast<int16_t>(kFooterY - y), kBg);
    }
}

[[gnu::noinline]] void CompatPage::paint_result_head(bool full) {
    const Surface &c = ctx_.content;
    const compat::Result &res = u_.res.res;
    const twin::Outcome &o = res.outcome;
    const uint32_t sg = mix_u32(mix_u32(mix_u32(static_cast<uint32_t>(o.kind), o.mw), o.want_mw),
                                (static_cast<uint32_t>(o.limiter) << 8) | (o.mismatch ? 1u : 0u) | (static_cast<uint32_t>(res.src_max_w) << 16)) | 1u;
    if (full) head_elem_.invalidate();
    head_elem_.paint_budgeted(sg, ctx_.budget, static_cast<int>(c.w) * kResListY, [&] {
        // 1. Verdict band: FULL pass, LIMITED partial, the rest fail; the word, then the watts the sink gets
        const twin::Grade g = twin::grade(o, o.want_mw);
        const uint32_t got_w = round::mw_to_w(o.mw);
        kit::Verdict v = kit::Verdict::Fail;
        int word = 2;                                   // 5V ONLY
        if (o.kind == twin::Kind::None) word = 4;
        else if (o.mismatch) word = 3;
        else if (g == twin::Grade::Full) { v = kit::Verdict::Pass; word = 0; }
        else if (o.kind != twin::Kind::FiveV) { v = kit::Verdict::Partial; word = 1; }
        StrBuf<16> band;
        band.put(kVerdictWords[word]);
        if (o.kind != twin::Kind::None) band.fmt<" %uW">(got_w);
        kit::draw_verdict(c, 0, 0, c.w, kBandH, v, band.view(), kBg);
        gfx_fill(c, 0, kBandH, c.w, 1, kRule);

        // 2. Compact 2-row KvTable (Pick + Limit). Pick carries no watts: the band and the Limit row do.
        StrBuf<24> kv;   // the Pick value, then the Limit value
        if (o.kind == twin::Kind::None) {
            kv.fmt<"none">();
        } else {
            kv.fmt<"%s%lV %lA">(
                o.kind == twin::Kind::Pps ? K2_R("PPS ") : o.kind == twin::Kind::Avs ? K2_R("AVS ") : o.kind == twin::Kind::EprAvs ? K2_R("EPR AVS ")
                   : o.kind == twin::Kind::EprFixed ? K2_R("EPR ") : K2_R("PD "),
                o.mv, o.ma);
        }
        kit::kv_row_units(c, kResKv, kit::kv_row_y(kResKv, 0), "Pick", kv.view(), o.kind == twin::Kind::None ? kDim : kText);

        kv.clear();
        uint16_t lim_col = kText;   // colour only where something holds the sink back
        const uint32_t want_w = round::mw_to_w(o.want_mw);
        const uint32_t ref_w = (o.limiter == twin::Limiter::Cable || o.limiter == twin::Limiter::Charger) && want_w > 0
                                   ? want_w
                                   : res.src_max_w;
        const int li = static_cast<int>(o.limiter);   // None, Device, Charger, Cable
        kv.put(kLimitWords[li]);
        if (li >= 2) lim_col = li == 2 ? kError : kCaution;
        if (ref_w > 0) kv.fmt<" %u/%uW">(got_w, ref_w);
        kit::kv_row(c, kResKv, kit::kv_row_y(kResKv, 1), K2_P("Limit"), kv.view(), lim_col, true);
        gfx_fill(c, 0, kResRuleY, c.w, 1, kRule);
    });
}

void CompatPage::pick_row_fn(void *self_ptr, int index, bool, kit::RowSpec &out) {
    auto &self = *static_cast<CompatPage *>(self_ptr);
    auto &pk = self.u_.pick;
    pk.tail[0] = '\0';
    const uint8_t slot = self.pick_slot_;
    if (slot != 1 && self.pick_n_ == 0) {
        out.text = kPickEmpty[slot / 2];
        out.text_color = kDim;
        return;
    }
    uint32_t w = 0;   // the tail: the row's watts, none when unknown
    bool on = false;
    out.data = true;
    if (slot == 1 && index < 3) {   // a built-in cable: no flash read
        const compat::CableSpec sp = compat::builtin_cable(static_cast<compat::BuiltinCable>(index));
        out.text = sp.label;
        w = cable_watts(sp.max_mv, sp.max_ma);
        on = self.cab_seq_ == 0 && self.cab_builtin_ == index;
        out.data = false;
    } else if (const PickRow &pr = pk.rows[index % kPickSlots]; pr.row == index) {   // filled by update(); else blank
        out.text = pr.name;
        w = pr.w;
        on = pr.on;
    }
    if (w > 0) put_watts(pk.tail, sizeof(pk.tail), w);
    out.marker = kit::Marker::Radio;
    out.state = on ? 1 : 0;
    out.tail = pk.tail;
    out.tail_yields = true;   // the name is what the user picks by: a long one takes the room of the watts, a longer one goes to the note
    if (!fits_px(kSmallAdvPx, out.text, 208 - ListView::kBarW - kit::kTextX)) out.note = out.text;
}

// No note: the marker carries the verdict (user, 2026-12-04).
void CompatPage::res_row_fn(void *self_ptr, int index, bool, kit::RowSpec &out) {
    auto &rd = static_cast<CompatPage *>(self_ptr)->u_.res;
    rd.text.clear();

    if (rd.res.n_rows == 0 || index < 0 || index >= rd.res.n_rows) {
        out.text = K2_PSV("No PD offers");
        out.text_color = kDim;
        return;
    }

    const compat::PdoRow &row = rd.res.rows[index];
    format_pdo_text(pd::decode_pdo(row.raw), rd.text);

    // The marker by compat::PdoVerdict (Unused, Pick, Ok, CableCaps); an unused offer reads dim.
    static constexpr kit::Verdict kMarks[] = {kit::Verdict::None, kit::Verdict::Pass, kit::Verdict::Noted, kit::Verdict::Partial};
    out.marker = kit::Marker::Verdict;
    out.text = rd.text.view();
    out.state = static_cast<uint8_t>(kMarks[static_cast<int>(row.verdict)]);
    if (row.verdict == compat::PdoVerdict::Unused) out.text_color = kDim;
}

}  // namespace k2
