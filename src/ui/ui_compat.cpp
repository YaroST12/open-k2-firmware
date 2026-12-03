// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Offline compatibility checker UI (Charger x Cable x Sink): 3-slice kit::Stack Setup (no CHECK button),
// per-slot Picker RowList, auto-transition into Result when all 3 slots are filled, and a missing-PD-list fallback.
#include "k2/ui/ui_compat.hpp"

#include <algorithm>
#include <cstring>

#include "k2/chargertest/report_card_hw.hpp"
#include "k2/core/round.hpp"
#include "k2/core/scratch.hpp"
#include "k2/core/storage.hpp"
#include "k2/core/strpack.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/pd.hpp"
#include "k2/ui/home_model.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui_cable_list.hpp"
#include "k2/ui/ui.hpp"

namespace k2 {
namespace {

namespace rc = report_card;

// Setup 3-slice geometry: identical to Link Overview (208 x 240 logical surface, y 2..239).
constexpr int16_t kSliceY[3] = {2, 81, 160};
constexpr int16_t kSliceH[3] = {79, 79, 80};
static_assert(kSliceY[2] + kSliceH[2] == kFooterY, "3-slice Compat Setup tiles y 2..239");

constexpr kit::IdentLayout slice_layout(int idx) {
    return {kSliceY[idx], kSliceH[idx], idx > 0 ? kit::IdentLayout::RuleTop : kit::IdentLayout::GroundTop, false,
            static_cast<int16_t>(idx == 0 ? kSliceY[0] : 0)};
}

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
constexpr const char *kVerdictWords[] = {"FULL", K2_P("LIMITED"), K2_P("5V ONLY"), K2_P("MISMATCH"), K2_P("NO MATCH")};
constexpr const char *kPickEmpty[2] = {K2_P("No saved chargers"), K2_P("No saved sinks")};
constexpr const char *kSavedCable = K2_P("Saved cable");
constexpr const char *kSavedSink = K2_P("Saved sink");
constexpr const char *kNoCapsHead = K2_P("NO PD LIST");
constexpr const char *kNoCapsMsg = K2_P("Re-test charger to save PD list");
constexpr const char *kNoCapsSub = K2_P("BACK to pick another");

static_assert(all_fit_p(kSlotTags, kLabelAdv, kit::kStackChipEnd - 14), "Setup slice tag fits");
static_assert(all_fit_p(kEmptyHints, kLabelAdv, kit::kStackRight - kit::kStackBadgeX), "Setup empty hint fits");
static_assert(all_fit_p(kVerdictWords, kSmallAdvPx, 208 - 5 * int(kSmallAdvPx) - 8), "verdict word + \" 240W\" fits the band");
static_assert(all_fit_p(kPickEmpty, kSmallAdvPx, 208 - ListView::kBarW - kit::kTextX), "Picker empty row fits");
static_assert(fits_px_p(kLabelAdv, kNoCapsMsg, 196), "NoCaps message fits on one font-12 line");
static_assert(fits_px_p(kLabelAdv, kNoCapsSub, 196), "NoCaps sub-line fits on one font-12 line");

void copy_str(char *dst, std::size_t cap, std::string_view src) {
    if (cap == 0) return;
    StrBuf<32> b;
    b.put(src);
    const std::string_view v = b.view();
    const std::size_t n = std::min(v.size(), cap - 1);
    if (n) std::memcpy(dst, v.data(), n);
    dst[n] = '\0';
}

void put_level(StrBufBase &b, uint32_t milli, char unit) {
    char t[12];
    const int n = home::fmt_level(t, milli);
    b.put(std::string_view(t, static_cast<std::size_t>(n))).put_char(unit);
}

// The card's title as the Charger results list shows it (an unnamed card: vendor + power + N<no>).
void format_card_name(const rc::Card &c, char *out, std::size_t cap) {
    StrBuf<32> b;
    cards_title_text(c, b);
    copy_str(out, cap, b.view());
}

void format_pdo_text(const pd::Pdo &p, StrBufBase &b) {
    if (p.type == pd::PdoType::Fixed) {
        if (p.max_mv > 20000) b.put("EPR ");
        put_level(b, p.max_mv, 'V');
        b.put_char(' ');
        put_level(b, p.max_ma, 'A');
    } else if (p.type == pd::PdoType::Pps) {
        b.put("PPS ");
        put_level(b, p.min_mv, '-');
        put_level(b, p.max_mv, 'V');
        b.put_char(' ');
        put_level(b, p.max_ma, 'A');
    } else if (p.type == pd::PdoType::Avs) {
        b.put("AVS ");
        put_level(b, p.min_mv, '-');
        put_level(b, p.max_mv, 'V');
        if (p.max_mw > 0) b.put_char(' ').put_u32(round::mw_to_w(p.max_mw)).put_char('W');
        else if (p.max_ma > 0) { b.put_char(' '); put_level(b, p.max_ma, 'A'); }
    } else {
        b.put("PD");
    }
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
    b.put_u32(w).put_char('W');
    copy_str(dst, cap, b.view());
}

uint16_t cable_watts(uint16_t mv, uint16_t ma) {
    if (mv > 20000 && ma >= 5000) return 240;
    return static_cast<uint16_t>(round::mv_ma_to_w(mv, ma));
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
    if (all_filled()) {
        evaluate_and_show();
    } else {
        view_ = View::Setup;
        slot_ = first_empty_slot();
    }
}

void CompatPage::leave() {
    invalidate();
}

void CompatPage::invalidate() {
    for (uint32_t &s : slice_sig_) s = 0;
    for (uint32_t &s : now_sig_) s = 0;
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
    src_pdos_ = 0;
    src_has_caps_ = false;
    if (src_no_ == 0) return;

    rc::Card c{};
    if (!rc::hw::get(src_no_, c)) {
        src_no_ = 0;
        return;
    }
    format_card_name(c, src_name_, sizeof(src_name_));
    src_w_ = c.id.pdp_w;

    pd::SourceCaps caps{};
    uint16_t pdp_w = 0;
    const int got = source_caps(src_no_, caps, pdp_w);
    if (got == 0) return;
    src_has_caps_ = true;
    src_pdos_ = caps.num_pdos;
    if (got == 2) pdp_w = 0;   // the live list has no stored PDP
    src_w_ = static_cast<uint16_t>(std::max<uint32_t>(rdintent::best_power_w(caps), std::max<uint16_t>(pdp_w, src_w_)));
}

[[gnu::noinline]] void CompatPage::load_cable_meta() {
    cab_name_[0] = '\0';
    if (cab_seq_ != 0) {
        emlib::Entry ent{};
        if (storage::lib_get(cab_seq_, ent)) {
            const compat::CableSpec sp = compat::cable_from_record(ent.rec);
            cab_mv_ = sp.max_mv;
            cab_ma_ = sp.max_ma;
            copy_str(cab_name_, sizeof(cab_name_), ent.name[0] ? ent.name.data() : kSavedCable);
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
    sink_pdos_ = 0;
    if (sink_seq_ == 0) return;

    twin::Twin t{};
    if (!storage::twin_get(sink_seq_, t)) {
        sink_seq_ = 0;
        return;
    }
    copy_str(sink_name_, sizeof(sink_name_), t.name[0] ? t.name.data() : kSavedSink);
    sink_pdos_ = t.num_pdos;
    const uint32_t mw = twin::want_mw(t);
    sink_w_ = static_cast<uint16_t>(round::mw_to_w(mw));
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
        uint32_t w = 0;
        if (pick_slot_ == 0) {
            if (scratch::held()) continue;
            rc::Card c{};
            if (rc::hw::get(id, c)) {
                format_card_name(c, pr.name, sizeof(pr.name));
                w = c.id.pdp_w;
            } else {
                StrBuf<12> nb;
                nb.put(K2_P("Card N")).put_u32(id);
                copy_str(pr.name, sizeof(pr.name), nb.view());
            }
            pr.on = id == src_no_;
        } else if (pick_slot_ == 1) {
            emlib::Entry ent{};
            const char *name = kSavedCable;
            if (storage::lib_get(id, ent)) {
                const compat::CableSpec sp = compat::cable_from_record(ent.rec);
                if (ent.name[0]) name = ent.name.data();
                w = cable_watts(sp.max_mv, sp.max_ma);
            }
            copy_str(pr.name, sizeof(pr.name), name);
            pr.on = id == cab_seq_;
        } else {
            twin::Twin t{};
            const bool have = storage::twin_get(static_cast<uint8_t>(id), t);
            copy_str(pr.name, sizeof(pr.name), have && t.name[0] ? t.name.data() : kSavedSink);
            if (have) w = round::mw_to_w(twin::want_mw(t));
            pr.on = id == sink_seq_;
        }
        pr.w = static_cast<uint16_t>(std::min<uint32_t>(w, 0xFFFFu));
        pr.row = static_cast<uint8_t>(r);
    }
}

[[gnu::noinline]] void CompatPage::select_picked(std::uint8_t idx) {
    if (pick_slot_ == 0) {
        uint16_t ids[kMaxPickIds];
        if (idx >= list_saved(ids)) { view_ = View::Setup; return; }
        src_no_ = ids[idx];
        load_source_meta();
    } else if (pick_slot_ == 1) {
        if (idx < 3) {
            cab_seq_ = 0;
            cab_builtin_ = idx;
        } else {
            uint16_t ids[kMaxPickIds];
            const unsigned si = idx - 3u;
            if (si < list_saved(ids)) cab_seq_ = ids[si];
        }
        load_cable_meta();
    } else {
        uint16_t ids[kMaxPickIds];
        if (idx >= list_saved(ids)) { view_ = View::Setup; return; }
        sink_seq_ = static_cast<uint8_t>(ids[idx]);
        load_sink_meta();
    }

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
    if (got == 0) {
        view_ = View::NoCaps;
        head_elem_.invalidate();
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

    u_.res = ResData{};
    u_.res.res = compat::evaluate(sink, caps, pdp_w, cab_mv_, cab_ma_);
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

bool CompatPage::on_event(Event e) {
    if (e.press != Press::Short) return false;
    switch (view_) {
    case View::Setup:
        if (e.button == Button::Minus || e.button == Button::Plus) {
            slot_ = static_cast<uint8_t>(std::clamp<int>(slot_ + (e.button == Button::Plus ? 1 : -1), 0, 2));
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
            if (n > 0) pick_sel_ = static_cast<uint8_t>(std::clamp<int>(pick_sel_ + (e.button == Button::Plus ? 1 : -1), 0, n - 1));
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
            const int n = u_.res.res.n_rows;
            if (n > 0) res_sel_ = static_cast<uint8_t>(std::clamp<int>(res_sel_ + (e.button == Button::Plus ? 1 : -1), 0, n - 1));
            return true;
        }
        return true;
    case View::NoCaps:
        if (e.button == Button::Back || e.button == Button::Ok) {
            view_ = View::Setup;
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
    case View::NoCaps:
        l[Button::Minus] = l[Button::Plus] = sl::None;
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
    for (uint32_t &s : now_sig_) s = 0;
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
        view_sig_ = vsig;
        if (view_ != View::Setup) pg::clear_body(c, 0);
        for (uint32_t &s : slice_sig_) s = 0;
        for (uint32_t &s : now_sig_) s = 0;
        head_elem_.invalidate();
        if (view_ == View::Pick) {
            ctx_.rows.init(c, kit::kBodyY, &CompatPage::pick_row_fn, this);
        } else if (view_ == View::Result) {
            ctx_.rows.init(c, kResListY, &CompatPage::res_row_fn, this);
        }
    }

    switch (view_) {
    case View::Setup:
        paint_setup(switched);
        break;
    case View::Pick: {
        const int n = pick_n_ > 0 ? pick_n_ : 1;
        ctx_.rows.set_count(n);
        ctx_.rows.select(pick_n_ > 0 ? pick_sel_ : 0);
        if (pick_n_ > 0) fill_pick(CableIdentityList::window_first(ctx_.rows.state().offset, pick_sel_, kPickSlots, pick_n_));
        ctx_.rows.draw(now_ms, ctx_.budget);
        break;
    }
    case View::Result:
        paint_result_head(switched);
        if (ctx_.budget && ctx_.budget->more) return;
        ctx_.rows.set_count(u_.res.res.n_rows > 0 ? u_.res.res.n_rows : 1);
        ctx_.rows.select(u_.res.res.n_rows > 0 ? res_sel_ : 0);
        ctx_.rows.draw(now_ms, ctx_.budget);
        break;
    case View::NoCaps:
        paint_no_caps(switched);
        break;
    }
}

[[gnu::noinline]] void CompatPage::paint_setup(bool full) {
    const Surface &c = ctx_.content;
    char fb[kFitBuf];

    // Slice 0: SOURCE
    {
        kit::Stack s;
        s.tag = kSlotTags[0];
        s.focused = (slot_ == 0);
        if (src_no_ == 0) {
            s.hero.put("none");
            s.hero_faint = true;
            if (auto *r = s.add_row()) {
                r->v.put(kEmptyHints[0]);
                r->tail = kit::StackRow::Dim;
            }
        } else {
            if (src_w_ > 0) s.hero.put_u32(src_w_).put_char('W');
            else s.hero.put("PD");
            s.foot.put("N").put_u32(src_no_);
            if (!src_has_caps_) {
                s.add(K2_P("NO PD"), kit::Ident::Warn);
                if (auto *r = s.add_row()) {
                    r->v.put(K2_P("No saved PD list"));
                    r->tail = kit::StackRow::Warn;
                }
            } else {
                if (auto *r = s.add_row()) {
                    r->v.put(fit_data(kLabelFont, src_name_, 16 * kLabelAdv, fb));
                    r->tail = kit::StackRow::Ink;
                }
                if (auto *r = s.add_row()) {
                    r->v.put_u32(src_pdos_).put(K2_P(" PD offers"));
                    r->tail = kit::StackRow::Dim;
                }
            }
        }
        if (!kit::paint_stack(c, s, full, slice_sig_[0], now_sig_[0], ctx_.budget, slice_layout(0))) return;
    }

    // Slice 1: CABLE
    {
        kit::Stack s;
        s.tag = kSlotTags[1];
        s.focused = (slot_ == 1);
        s.hero.put_u32(cab_ma_ / 1000u).put_char('A');
        s.foot.put(cab_mv_ > 20000 ? K2_P("50V EPR") : "20V");
        if (cab_seq_ != 0) s.add(K2_P("SAVED"), kit::Ident::Plain);
        if (auto *r = s.add_row()) {
            r->badge = cab_ma_ >= 5000 ? kit::StackRow::Amber : kit::StackRow::Grey;
            r->key = cab_ma_ >= 5000 ? "5A" : "3A";
            r->v.put(cab_mv_ > 20000 ? K2_P("50V EPR") : "20V");
            r->cut = static_cast<uint8_t>(r->v.size());
            r->w.put_u32(cable_watts(cab_mv_, cab_ma_)).put_char('W');
        }
        if (auto *r = s.add_row()) {
            r->v.put(fit_data(kLabelFont, cab_name_, 16 * kLabelAdv, fb));
            r->tail = kit::StackRow::Ink;
        }
        if (!kit::paint_stack(c, s, full, slice_sig_[1], now_sig_[1], ctx_.budget, slice_layout(1))) return;
    }

    // Slice 2: SINK
    {
        kit::Stack s;
        s.tag = kSlotTags[2];
        s.focused = (slot_ == 2);
        if (sink_seq_ == 0) {
            s.hero.put("none");
            s.hero_faint = true;
            if (auto *r = s.add_row()) {
                r->v.put(kEmptyHints[1]);
                r->tail = kit::StackRow::Dim;
            }
        } else {
            if (sink_w_ > 0) s.hero.put_u32(sink_w_).put_char('W');
            else s.hero.put("5V");
            s.foot.put(K2_P("saved"));
            if (auto *r = s.add_row()) {
                r->v.put(fit_data(kLabelFont, sink_name_, 16 * kLabelAdv, fb));
                r->tail = kit::StackRow::Ink;
            }
            if (auto *r = s.add_row()) {
                if (sink_pdos_ > 0) r->v.put_u32(sink_pdos_).put(K2_P(" sink PDOs"));
                else r->v.put(K2_P("Sniffed request"));
                r->tail = kit::StackRow::Dim;
            }
        }
        kit::paint_stack(c, s, full, slice_sig_[2], now_sig_[2], ctx_.budget, slice_layout(2));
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
        if (o.kind != twin::Kind::None) band.put_char(' ').put_u32(got_w).put_char('W');
        kit::draw_verdict(c, 0, 0, c.w, kBandH, v, band.view(), kBg);
        gfx_fill(c, 0, kBandH, c.w, 1, kRule);

        // 2. Compact 2-row KvTable (Pick + Limit). Pick carries no watts: the band and the Limit row do.
        StrBuf<24> pick_v;
        if (o.kind == twin::Kind::None) {
            pick_v.put("none");
        } else {
            if (o.kind == twin::Kind::Pps) pick_v.put("PPS ");
            else if (o.mv > 20000) pick_v.put("EPR ");
            put_level(pick_v, o.mv, 'V');
            pick_v.put_char(' ');
            put_level(pick_v, o.ma, 'A');
        }
        kit::kv_row(c, kResKv, kit::kv_row_y(kResKv, 0), "Pick", pick_v.view(),
                    o.kind == twin::Kind::None ? kDim : kText, true);

        StrBuf<24> lim_v;
        uint16_t lim_col = kText;   // colour only where something holds the sink back
        const uint32_t want_w = round::mw_to_w(o.want_mw);
        const uint32_t ref_w = (o.limiter == twin::Limiter::Cable || o.limiter == twin::Limiter::Charger) && want_w > 0
                                   ? want_w
                                   : res.src_max_w;
        switch (o.limiter) {
        case twin::Limiter::None:    lim_v.put("Full"); break;
        case twin::Limiter::Device:  lim_v.put("Sink"); break;
        case twin::Limiter::Cable:   lim_v.put(K2_P("Cable")); lim_col = kCaution; break;
        case twin::Limiter::Charger: lim_v.put(K2_P("Charger")); lim_col = kError; break;
        }
        if (ref_w > 0) lim_v.put_char(' ').put_u32(got_w).put_char('/').put_u32(ref_w).put_char('W');
        kit::kv_row(c, kResKv, kit::kv_row_y(kResKv, 1), K2_P("Limit"), lim_v.view(), lim_col, true);
        gfx_fill(c, 0, kResRuleY, c.w, 1, kRule);
    });
}

[[gnu::noinline]] void CompatPage::paint_no_caps(bool full) {
    const Surface &c = ctx_.content;
    const uint32_t sg = pg::mix_str(mix_u32(src_no_, 0x5Au), src_name_) | 1u;
    if (full) head_elem_.invalidate();
    head_elem_.paint(sg, [&] {
        kit::draw_alert_band(c, 0, false, kNoCapsHead);
        const int16_t y0 = static_cast<int16_t>(kit::kAlertH + kit::kAlertStripeH + 12);
        char fb[kFitBuf];
        gfx_text(c, kSmall, 6, y0, fit_data(kSmall, src_name_[0] ? src_name_ : K2_P("Charger"), 196, fb), kText, kBg);
        gfx_text(c, kLabelFont, 6, static_cast<int16_t>(y0 + 26), kNoCapsMsg, kCaution, kBg);
        gfx_text(c, kLabelFont, 6, static_cast<int16_t>(y0 + 46), kNoCapsSub, kDim, kBg);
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
}

void CompatPage::res_row_fn(void *self_ptr, int index, bool focused, kit::RowSpec &out) {
    auto &self = *static_cast<CompatPage *>(self_ptr);
    auto &rd = self.u_.res;
    rd.text[0] = '\0';
    rd.note[0] = '\0';

    if (rd.res.n_rows == 0 || index < 0 || index >= rd.res.n_rows) {
        out.text = K2_PSV("No PD offers");
        out.text_color = kDim;
        return;
    }

    const compat::PdoRow &row = rd.res.rows[index];
    const pd::Pdo p = pd::decode_pdo(row.raw);
    StrBuf<24> tb;
    format_pdo_text(p, tb);
    copy_str(rd.text, sizeof(rd.text), tb.view());

    out.marker = kit::Marker::Verdict;
    out.text = rd.text;
    switch (row.verdict) {
    case compat::PdoVerdict::Pick:
        out.state = static_cast<uint8_t>(kit::Verdict::Pass);
        break;
    case compat::PdoVerdict::Ok:
        out.state = static_cast<uint8_t>(kit::Verdict::Noted);
        break;
    case compat::PdoVerdict::CableCaps:
        out.state = static_cast<uint8_t>(kit::Verdict::Partial);
        break;
    case compat::PdoVerdict::Unused:
        out.state = static_cast<uint8_t>(kit::Verdict::None);
        out.text_color = kDim;
        break;
    }

    if (focused) {
        StrBuf<32> nb;
        switch (row.verdict) {
        case compat::PdoVerdict::Pick:
        case compat::PdoVerdict::Ok: {
            const uint32_t w = round::mv_ma_to_w(row.got_mv, row.got_ma);
            nb.put(row.verdict == compat::PdoVerdict::Pick ? K2_P("Picked: ") : K2_P("Match: "));
            put_level(nb, row.got_mv, 'V');
            nb.put_char(' ');
            put_level(nb, row.got_ma, 'A');
            nb.put_char(' ').put_u32(w).put_char('W');
            break;
        }
        case compat::PdoVerdict::CableCaps:
            if (row.got_mv == 0) {
                nb.put(K2_P("Blocked by "));
                put_level(nb, self.cab_mv_, 'V');
                nb.put(K2_P(" cable"));
            } else {
                nb.put(K2_P("Capped by "));
                put_level(nb, row.cap_ma ? row.cap_ma : self.cab_ma_, 'A');
                nb.put(K2_P(" cable"));
            }
            break;
        case compat::PdoVerdict::Unused:
            nb.put(K2_P("Not requested by sink"));
            break;
        }
        copy_str(rd.note, sizeof(rd.note), nb.view());
        out.note = rd.note;
    }
}

}  // namespace k2
