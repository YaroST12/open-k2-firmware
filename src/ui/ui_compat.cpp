// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Offline compatibility checker UI (Charger x Cable x Sink): 3-slice kit::Stack Setup (no CHECK button),
// per-slot Picker RowList, auto-transition into Result when all 3 slots are filled, and a missing-PD-list fallback.
#include "k2/ui/ui_compat.hpp"

#include <algorithm>
#include <cstring>

#include "k2/chargertest/report_card_hw.hpp"
#include "k2/core/storage.hpp"
#include "k2/core/strpack.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/pd.hpp"
#include "k2/ui/home_model.hpp"
#include "k2/ui/trunc.hpp"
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

// Result view geometry: 28 px VerdictBand + 1 px rule + 2-row KvTable (29..73) + 1 px rule + PDO RowList (74..240).
constexpr int16_t kBandH = 28;
constexpr int16_t kKvY = kBandH + 1;
constexpr int16_t kKvPitch = 22;
constexpr kit::KvLayout kResKv{kKvY, kKvPitch, 6, nullptr, nullptr, 54, 18, Align::Left, true};
constexpr int16_t kResRuleY = kKvY + 2 * kKvPitch;
constexpr int16_t kResListY = kResRuleY + 1;
static_assert(kResListY == 74, "Result PDO RowList starts at y=74 with 166 px height");

// Width-checked static copy tables.
constexpr const char *kSlotTags[3] = {K2_P("SOURCE"), K2_P("CABLE"), "SINK"};
constexpr const char *kEmptyHints[2] = {K2_P("Pick charger"), K2_P("Pick sink")};
constexpr const char *kVerdictWords[] = {"FULL", K2_P("LIMITED"), K2_P("5V ONLY"), K2_P("MISMATCH"), K2_P("NO MATCH")};
constexpr const char *kPickEmpty[2] = {K2_P("No saved chargers"), K2_P("No saved sinks")};
constexpr const char *kPdoTails[4] = {"Pick", "Ok", K2_P("Cable"), "n/a"};
constexpr const char *kNoCapsHead = K2_P("NO PD LIST");
constexpr const char *kNoCapsMsg = K2_P("Re-test charger to save PD list");
constexpr const char *kNoCapsSub = K2_P("BACK to pick another");

static_assert(all_fit_p(kSlotTags, kLabelAdv, kit::kStackChipEnd - 14), "Setup slice tag fits");
static_assert(all_fit_p(kEmptyHints, kLabelAdv, kit::kStackRight - kit::kStackBadgeX), "Setup empty hint fits");
static_assert(all_fit_p(kVerdictWords, kSmallAdvPx, 120), "VerdictBand word fits beside glyph and watts");
static_assert(all_fit_p(kPickEmpty, kSmallAdvPx, 208 - ListView::kBarW - kit::kTextX), "Picker empty row fits");
static_assert(all_fit_p(kPdoTails, kSmallAdvPx, 44), "Result PDO tail fits");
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

void format_card_name(const rc::Card &c, char *out, std::size_t cap) {
    if (c.name[0] != '\0') {
        copy_str(out, cap, c.name);
        return;
    }
    StrBuf<24> b;
    const pd::VendorName vn = pd::real_vid(c.id.vid) ? pd::vendor_find(c.id.vid) : pd::VendorName{};
    if (!vn.empty()) b.put(vn.c_str());
    else b.put(K2_P("Charger"));
    if (c.id.pdp_w > 0) b.put_char(' ').put_u32(c.id.pdp_w).put_char('W');
    b.put(" N").put_u32(c.card_no);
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
        if (p.max_mw > 0) b.put_char(' ').put_u32((p.max_mw + 500u) / 1000u).put_char('W');
        else if (p.max_ma > 0) { b.put_char(' '); put_level(b, p.max_ma, 'A'); }
    } else {
        b.put("PD");
    }
}

uint16_t cable_watts(uint16_t mv, uint16_t ma) {
    if (mv > 20000 && ma >= 5000) return 240;
    return static_cast<uint16_t>((static_cast<uint32_t>(mv) * ma + 500000u) / 1000000u);
}

// Draws a 12 px verdict glyph inside the VerdictBand (check for ok, triangle for caution/error).
void draw_band_glyph(const Surface &c, int16_t x, int16_t y, uint16_t ink, uint16_t fill, bool ok) {
    if (ok) {
        // Simple crisp 12 px checkmark.
        gfx_fill(c, static_cast<int16_t>(x + 1), static_cast<int16_t>(y + 6), 2, 3, ink);
        gfx_fill(c, static_cast<int16_t>(x + 3), static_cast<int16_t>(y + 8), 2, 3, ink);
        gfx_fill(c, static_cast<int16_t>(x + 5), static_cast<int16_t>(y + 6), 2, 3, ink);
        gfx_fill(c, static_cast<int16_t>(x + 7), static_cast<int16_t>(y + 4), 2, 3, ink);
        gfx_fill(c, static_cast<int16_t>(x + 9), static_cast<int16_t>(y + 2), 2, 3, ink);
    } else {
        kit::draw_warn_triangle(c, x, y, 12, ink, fill);
    }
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
    if (rc::hw::load_caps(src_no_, caps, pdp_w) && caps.valid && caps.num_pdos > 0) {
        src_has_caps_ = true;
        src_pdos_ = caps.num_pdos;
        const uint32_t w = rdintent::best_power_w(caps);
        src_w_ = static_cast<uint16_t>(std::max<uint32_t>(w, std::max<uint16_t>(pdp_w, src_w_)));
    } else if (fusb302::caps().valid && fusb302::caps().num_pdos > 0 &&
               rc::hw::entry_for(live_card_identity()) == src_no_) {
        src_has_caps_ = true;
        src_pdos_ = fusb302::caps().num_pdos;
        const uint32_t w = rdintent::best_power_w(fusb302::caps());
        src_w_ = static_cast<uint16_t>(std::max<uint32_t>(w, src_w_));
    }
}

[[gnu::noinline]] void CompatPage::load_cable_meta() {
    cab_name_[0] = '\0';
    if (cab_seq_ != 0) {
        emlib::Entry ent{};
        if (storage::lib_get(cab_seq_, ent)) {
            const compat::CableSpec sp = compat::cable_from_record(ent.rec);
            cab_mv_ = sp.max_mv;
            cab_ma_ = sp.max_ma;
            copy_str(cab_name_, sizeof(cab_name_), ent.name[0] ? ent.name.data() : K2_P("Saved cable"));
            return;
        }
        cab_seq_ = 0;
    }
    const compat::CableSpec sp = compat::builtin_cable(static_cast<compat::BuiltinCable>(cab_builtin_));
    cab_mv_ = sp.max_mv;
    cab_ma_ = sp.max_ma;
    copy_str(cab_name_, sizeof(cab_name_), sp.label ? sp.label : K2_P("Plain 3A"));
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
    copy_str(sink_name_, sizeof(sink_name_), t.name[0] ? t.name.data() : K2_P("Saved sink"));
    sink_pdos_ = t.num_pdos;
    const uint32_t mw = twin::want_mw(t);
    sink_w_ = static_cast<uint16_t>((mw + 500u) / 1000u);
}

[[gnu::noinline]] void CompatPage::open_picker(std::uint8_t slot) {
    pick_slot_ = slot;
    pick_sel_ = 0;
    pick_n_ = 0;
    u_.pick = PickData{};

    if (slot == 0) {
        const std::size_t n = rc::hw::numbers(std::span<uint16_t>(u_.pick.ids, kMaxPickIds));
        pick_n_ = static_cast<uint8_t>(std::min<std::size_t>(n, kMaxPickIds));
        for (uint8_t i = 0; i < pick_n_; ++i) {
            if (u_.pick.ids[i] == src_no_) { pick_sel_ = i; break; }
        }
    } else if (slot == 1) {
        const unsigned n = storage::lib_list(std::span<uint16_t>(u_.pick.ids, kMaxPickIds));
        const std::size_t saved = std::min<std::size_t>(n, kMaxPickIds);
        pick_n_ = static_cast<uint8_t>(std::min<std::size_t>(3u + saved, 255u));
        if (cab_seq_ == 0) {
            pick_sel_ = cab_builtin_;
        } else {
            for (std::size_t i = 0; i < saved; ++i) {
                if (u_.pick.ids[i] == cab_seq_) { pick_sel_ = static_cast<uint8_t>(3u + i); break; }
            }
        }
    } else {
        uint8_t tmp[twin::kCapacity]{};
        const unsigned n = storage::twin_list(std::span<uint8_t>(tmp));
        const std::size_t cnt = std::min<std::size_t>(n, kMaxPickIds);
        pick_n_ = static_cast<uint8_t>(cnt);
        for (uint8_t i = 0; i < pick_n_; ++i) {
            u_.pick.ids[i] = tmp[i];
            if (tmp[i] == sink_seq_) pick_sel_ = i;
        }
    }
    view_ = View::Pick;
    ctx_.rows.invalidate();
}

[[gnu::noinline]] void CompatPage::select_picked(std::uint8_t idx) {
    if (pick_slot_ == 0) {
        if (pick_n_ == 0 || idx >= pick_n_) { view_ = View::Setup; return; }
        src_no_ = u_.pick.ids[idx];
        load_source_meta();
    } else if (pick_slot_ == 1) {
        if (idx < 3) {
            cab_seq_ = 0;
            cab_builtin_ = idx;
        } else {
            const uint8_t si = static_cast<uint8_t>(idx - 3);
            if (si < kMaxPickIds) cab_seq_ = u_.pick.ids[si];
        }
        load_cable_meta();
    } else {
        if (pick_n_ == 0 || idx >= pick_n_) { view_ = View::Setup; return; }
        sink_seq_ = static_cast<uint8_t>(u_.pick.ids[idx]);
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
    bool have_caps = rc::hw::load_caps(src_no_, caps, pdp_w) && caps.valid && caps.num_pdos > 0;
    if (!have_caps && fusb302::caps().valid && fusb302::caps().num_pdos > 0 &&
        rc::hw::entry_for(live_card_identity()) == src_no_) {
        caps = fusb302::caps();
        pdp_w = src_w_;
        have_caps = true;
    }
    if (!have_caps) {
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
        // 1. VerdictBand: green full / amber limited / red 5V-only or mismatch
        const twin::Grade g = twin::grade(o, o.want_mw);
        uint16_t fill = kPassFill;
        uint16_t ink = kOnPass;
        const char *word = kVerdictWords[0];
        bool ok_glyph = true;
        if (o.kind == twin::Kind::None) {
            fill = kError; ink = kErrInk; word = kVerdictWords[4]; ok_glyph = false;
        } else if (o.mismatch) {
            fill = kError; ink = kErrInk; word = kVerdictWords[3]; ok_glyph = false;
        } else if (g == twin::Grade::Full) {
            fill = kPassFill; ink = kOnPass; word = kVerdictWords[0]; ok_glyph = true;
        } else if (o.kind == twin::Kind::FiveV) {
            fill = kError; ink = kErrInk; word = kVerdictWords[2]; ok_glyph = false;
        } else {
            fill = kPartFill; ink = kOnPart; word = kVerdictWords[1]; ok_glyph = false;
        }

        gfx_fill(c, 0, 0, c.w, kBandH, fill);
        draw_band_glyph(c, 6, 8, ink, fill, ok_glyph);
        gfx_text(c, kSmall, 22, 6, word, ink, fill);

        const uint32_t got_w = (o.mw + 500u) / 1000u;
        StrBuf<8> wbuf;
        if (o.kind != twin::Kind::None) wbuf.put_u32(got_w).put_char('W');
        else wbuf.put("0W");
        const int16_t ww = static_cast<int16_t>(wbuf.size() * kSmallAdvPx);
        gfx_text(c, kSmall, static_cast<int16_t>(c.w - 6 - ww), 6, wbuf.view(), ink, fill);
        gfx_fill(c, 0, kBandH, c.w, 1, kRule);

        // 2. Compact 2-row KvTable (Pick + Limit)
        StrBuf<24> pick_v;
        if (o.kind == twin::Kind::None) {
            pick_v.put("none");
        } else {
            if (o.kind == twin::Kind::Pps) pick_v.put("PPS ");
            else if (o.mv > 20000) pick_v.put("EPR ");
            put_level(pick_v, o.mv, 'V');
            pick_v.put_char(' ');
            put_level(pick_v, o.ma, 'A');
            pick_v.put_char(' ');
            pick_v.put_u32(got_w).put_char('W');
        }
        kit::kv_row(c, kResKv, kit::kv_row_y(kResKv, 0), "Pick", pick_v.view(),
                    o.kind == twin::Kind::None ? kDim : kVolt, true);

        StrBuf<24> lim_v;
        uint16_t lim_col = kText;
        const uint32_t want_w = (o.want_mw + 500u) / 1000u;
        const uint32_t ref_w = (o.limiter == twin::Limiter::Cable || o.limiter == twin::Limiter::Charger) && want_w > 0
                                   ? want_w
                                   : res.src_max_w;
        switch (o.limiter) {
        case twin::Limiter::None:    lim_v.put("Full"); lim_col = kOk; break;
        case twin::Limiter::Device:  lim_v.put("Sink"); lim_col = kOk; break;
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
    pk.text[0] = '\0';
    pk.tail[0] = '\0';

    if (self.pick_slot_ == 0) {
        if (self.pick_n_ == 0) {
            out.text = kPickEmpty[0];
            out.text_color = kDim;
            return;
        }
        const uint16_t no = pk.ids[index];
        rc::Card c{};
        if (rc::hw::get(no, c)) {
            format_card_name(c, pk.text, sizeof(pk.text));
            if (c.id.pdp_w > 0) {
                StrBuf<8> tb;
                tb.put_u32(c.id.pdp_w).put_char('W');
                copy_str(pk.tail, sizeof(pk.tail), tb.view());
            }
        } else {
            StrBuf<12> nb;
            nb.put(K2_P("Card N")).put_u32(no);
            copy_str(pk.text, sizeof(pk.text), nb.view());
        }
        out.marker = kit::Marker::Radio;
        out.state = (no == self.src_no_) ? 1 : 0;
        out.text = pk.text;
        out.tail = pk.tail;
        out.data = true;
        return;
    }

    if (self.pick_slot_ == 1) {
        out.marker = kit::Marker::Radio;
        if (index < 3) {
            const compat::CableSpec sp = compat::builtin_cable(static_cast<compat::BuiltinCable>(index));
            copy_str(pk.text, sizeof(pk.text), sp.label ? sp.label : K2_P("Plain 3A"));
            StrBuf<8> tb;
            tb.put_u32(cable_watts(sp.max_mv, sp.max_ma)).put_char('W');
            copy_str(pk.tail, sizeof(pk.tail), tb.view());
            out.state = (self.cab_seq_ == 0 && self.cab_builtin_ == index) ? 1 : 0;
            out.text = pk.text;
            out.tail = pk.tail;
            return;
        }
        const int si = index - 3;
        const uint16_t seq = (si >= 0 && si < int(kMaxPickIds)) ? pk.ids[si] : 0;
        emlib::Entry ent{};
        if (seq != 0 && storage::lib_get(seq, ent)) {
            copy_str(pk.text, sizeof(pk.text), ent.name[0] ? ent.name.data() : K2_P("Saved cable"));
            const compat::CableSpec sp = compat::cable_from_record(ent.rec);
            StrBuf<8> tb;
            tb.put_u32(cable_watts(sp.max_mv, sp.max_ma)).put_char('W');
            copy_str(pk.tail, sizeof(pk.tail), tb.view());
        } else {
            copy_str(pk.text, sizeof(pk.text), K2_P("Saved cable"));
        }
        out.state = (seq != 0 && seq == self.cab_seq_) ? 1 : 0;
        out.text = pk.text;
        out.tail = pk.tail;
        out.data = true;
        return;
    }

    // Slot 2: Sink
    if (self.pick_n_ == 0) {
        out.text = kPickEmpty[1];
        out.text_color = kDim;
        return;
    }
    const uint8_t seq = static_cast<uint8_t>(pk.ids[index]);
    twin::Twin t{};
    if (storage::twin_get(seq, t)) {
        copy_str(pk.text, sizeof(pk.text), t.name[0] ? t.name.data() : K2_P("Saved sink"));
        const uint32_t w = (twin::want_mw(t) + 500u) / 1000u;
        if (w > 0) {
            StrBuf<8> tb;
            tb.put_u32(w).put_char('W');
            copy_str(pk.tail, sizeof(pk.tail), tb.view());
        }
    } else {
        copy_str(pk.text, sizeof(pk.text), K2_P("Saved sink"));
    }
    out.marker = kit::Marker::Radio;
    out.state = (seq == self.sink_seq_) ? 1 : 0;
    out.text = pk.text;
    out.tail = pk.tail;
    out.data = true;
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
        out.tail = kPdoTails[0];
        break;
    case compat::PdoVerdict::Ok:
        out.state = static_cast<uint8_t>(kit::Verdict::Noted);
        out.tail = kPdoTails[1];
        break;
    case compat::PdoVerdict::CableCaps:
        out.state = static_cast<uint8_t>(kit::Verdict::Partial);
        out.tail = kPdoTails[2];
        break;
    case compat::PdoVerdict::Unused:
        out.state = static_cast<uint8_t>(kit::Verdict::None);
        out.tail = kPdoTails[3];
        out.text_color = kDim;
        break;
    }

    if (focused) {
        StrBuf<32> nb;
        switch (row.verdict) {
        case compat::PdoVerdict::Pick: {
            const uint32_t w = (math::mw_of(row.got_mv, row.got_ma) + 500u) / 1000u;
            nb.put(K2_P("Picked: "));
            put_level(nb, row.got_mv, 'V');
            nb.put_char(' ');
            put_level(nb, row.got_ma, 'A');
            nb.put_char(' ').put_u32(w).put_char('W');
            break;
        }
        case compat::PdoVerdict::Ok: {
            const uint32_t w = (math::mw_of(row.got_mv, row.got_ma) + 500u) / 1000u;
            nb.put(K2_P("Match: "));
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
