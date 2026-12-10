// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_blackbox.hpp"

#include <algorithm>
#include <cstring>

#include "k2/core/bbpersist.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/pd/pd_vdm.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/ui_widgets.hpp"
#include "k2/ui/ui_style.hpp"

namespace k2 {

namespace {
namespace view = pdtrace::view;

// Timeline geometry (content surface coordinates, 208 x 240; the landscape map squeezes it into 240 x 208): the head lines,
// a rule, the VBUS strip, a rule, then the event rows (dense, a tighter pitch: one line each, no note).
constexpr int16_t kHeadY = 2, kHeadY2 = 15, kStripBoxY = 28, kStripBoxH = 29;
constexpr int16_t kStripX = 8, kStripY = 30, kStripH = 24;
constexpr int16_t kTlY = 58, kTlRowH = 14;
constexpr int16_t kTlEventX = 60;   // the time since the previous event right-aligned in view::kDtCells, then the event
static_assert(kit::kDenseMarkX + static_cast<int>(view::kDtCells) * kLabelAdv < kTlEventX, "the timeline's time runs into its event");
// Link page: a font-12 heading at y2, then five dense key/value rows (value column from x84).
constexpr kit::KvLayout kLinkLayout = {16, kit::kDenseRowH, 6, &kLabelFont, &kLabelFont, 84, 19, Align::Left};
static_assert(84 + 19 * 6 <= kit::kDenseTailX, "a link value runs off the page");

// A capture row: the trigger's marker and name, then "#id span" at kCapIdX (span right-aligned in kCapIdCells), the age right.
constexpr int16_t kCapIdX = 98;
constexpr std::size_t kCapIdCells = 10, kAgeCells = 3;
constexpr const char *kTriggerNames[] = {K2_P("Contract"), K2_P("Hard reset"), K2_P("VBUS dip"), K2_P("Detach"), K2_P("D+/D- edges"), K2_P("6 A refused"), "-"};
static_assert(all_fit_p(kTriggerNames, kLabelAdv, kCapIdX - kLabelAdv - kit::kDenseTextX), "a trigger name runs into the capture id");
static_assert(kCapIdX + static_cast<int>((kCapIdCells + 1 + kAgeCells) * kLabelAdv) <= kit::kDenseTailX, "a capture row's id, span and age overrun it");
constexpr const char *kLinkNames[] = {"USB", K2_P("Thunderbolt"), K2_P("DisplayPort"), K2_P("Cable"), K2_P("Partner USB")};
static_assert(all_fit_p(kLinkNames, kLabelAdv, 84 - 6 - 6), "a link key is wider than its column");

// The trigger's marker by its weight: a hard reset or a refusal red, a VBUS dip amber, the rest the dim empty mark.
constexpr kit::Verdict kTrigVerdict[7] = {kit::Verdict::None, kit::Verdict::None, kit::Verdict::Fail, kit::Verdict::Partial,
                                          kit::Verdict::None, kit::Verdict::None, kit::Verdict::Fail};
unsigned trig_index(pdtrace::Trigger t) { const unsigned i = static_cast<unsigned>(t); return i < 7 ? i : 0; }
const char *trigger_name(pdtrace::Trigger t) { const unsigned i = trig_index(t); return kTriggerNames[i ? i - 1 : 6]; }
kit::Verdict trigger_verdict(pdtrace::Trigger t) { return kTrigVerdict[trig_index(t)]; }

// "05AC:1234 Apple" / "67W 5PDO+2PPS" / "?": the key text and, apart, the vendor name (may be empty).
struct KeyText {
    char key[28];
    std::size_t n = 0;
    char vendor[pd::kVendorMax + 1] = "";   // a copy: the name is decoded per lookup
    bool identity = false;
};

KeyText key_text(const view::Identity &id) {
    KeyText k;
    k.n = view::format_key(id, std::span<char>(k.key, sizeof k.key - 1));
    k.key[k.n] = 0;
    const uint16_t vid = view::key_vid(id);
    if (vid) {
        k.identity = true;
        const pd::VendorName v = pd::svid_name(vid);
        if (pd::vendor_known(v.view())) std::memcpy(k.vendor, v.c_str(), sizeof k.vendor);   // the fallback stays out of the header
    }
    return k;
}

// "#7 2.5s 5 msg" (sequence number, time span, messages) as its three parts. Absolute, so it does not change while the
// screen stays up. A capture still recording has no span yet: `rec` is set and the parts stay empty.
struct CaptureParts {
    char text[24];
    std::string_view all, seq, span, count;
    bool rec = false;
};
void capture_parts(CaptureParts &p, const pdtrace::CaptureInfo &info, std::span<const uint8_t> data) {
    if (info.filling) { p.rec = true; return; }
    const std::string_view all(p.text, view::format_capture(data, info.seq, p.text));
    p.all = all;
    const std::size_t a = all.find(' ');
    const std::size_t b = a == std::string_view::npos ? a : all.find(' ', a + 1);
    p.seq = all.substr(0, a);
    if (b == std::string_view::npos) return;
    p.span = all.substr(a + 1, b - a - 1);
    p.count = all.substr(b + 1);
}

}  // namespace

// ---- model: identities, groups ------------------------------------------------------------------

void BlackBoxPage::refresh_model() {
    uint32_t age[pdtrace::kCapSlots] = {};
    uint8_t byage[pdtrace::kCapSlots];
    uint8_t n = 0;
    for (uint8_t i = 0; i < pdtrace::kCapSlots; i++) {
        const auto info = pdtrace::capture_info(i);
        SlotId &s = ids_[i];
        if (info.trigger == pdtrace::Trigger::None) { s.valid = false; continue; }
        if (!s.valid || s.len != info.len || s.pre != info.pre || s.filling != info.filling ||
            s.trigger != static_cast<uint8_t>(info.trigger)) {
            s.valid = true;
            s.len = info.len; s.pre = info.pre; s.filling = info.filling;
            s.trigger = static_cast<uint8_t>(info.trigger);
            s.id = view::identify(pdtrace::capture_data(i));
        }
        age[i] = info.age_ms;
        uint8_t k = n++;
        while (k > 0 && age[byage[k - 1]] > age[i]) { byage[k] = byage[k - 1]; k--; }
        byage[k] = i;
    }
    // Groups in order of their newest capture; members newest first.
    uint8_t leader[pdtrace::kCapSlots];     // group -> newest slot
    uint8_t gcount[pdtrace::kCapSlots] = {};
    uint8_t group_of[pdtrace::kCapSlots] = {};
    uint8_t ng = 0;
    for (uint8_t k = 0; k < n; k++) {
        const uint8_t s = byage[k];
        uint8_t g = 0;
        while (g < ng && !view::same_key(ids_[leader[g]].id, ids_[s].id)) g++;
        if (g == ng) leader[ng++] = s;
        group_of[s] = g;
        gcount[g]++;
    }
    nrows_ = 0;
    norder_ = 0;
    for (uint8_t g = 0; g < ng; g++) {
        rows_[nrows_++] = {true, leader[g], gcount[g]};
        for (uint8_t k = 0; k < n; k++) {
            if (group_of[byage[k]] != g) continue;
            rows_[nrows_++] = {false, byage[k], 0};
            order_[norder_++] = byage[k];
        }
    }
    bool have = sel_slot_ == kLive;
    for (uint8_t k = 0; k < norder_; k++) have = have || order_[k] == sel_slot_;
    if (!have || select_first_) sel_slot_ = norder_ ? order_[0] : kLive;
    if (norder_) select_first_ = false;
}

// ---- list ---------------------------------------------------------------------------------------------------

int BlackBoxPage::sel_row() const {
    if (sel_slot_ != kLive)
        for (int i = 0; i < nrows_; i++)
            if (!rows_[i].header && rows_[i].slot == sel_slot_) return i;
    return live_row();
}

// Row i of the list: a group heading (the key and vendor dim, the capture count at the right), a capture (the trigger's
// marker and name, "#id span" in a fixed column, the age at the right) or, last, the live link.
void BlackBoxPage::row_fn(void *ctx, int i, bool, kit::RowSpec &out) {
    using namespace std::string_view_literals;
    auto &p = *static_cast<BlackBoxPage *>(ctx);
    // The RowSpec views the page scratch (shared with the timeline's strip columns, which the list never needs).
    char *const abuf = p.sc_.row.a, *const tbuf = p.sc_.row.tail;
    constexpr std::size_t acap = sizeof p.sc_.row.a, tcap = sizeof p.sc_.row.tail;
    if (i >= p.nrows_) {
        if (i == 0) {   // no captures: a heading says why, the live row under it
            out.section_before = true;
            out.text = fs::rings_ready() ? K2_PSV("No captures yet") : K2_PSV("Storage off. Not kept");
            return;
        }
        out.text = K2_PSV("Live link");
        out.chevron = true;
        return;
    }
    const Row &r = p.rows_[i];
    if (r.header) {
        // "05AC:1234 Apple": the vendor is dropped (not cut) when the row has no room for it.
        const KeyText k = key_text(p.ids_[r.slot].id);
        StrBuf<acap> a;
        StrBuf<tcap> t;
        a.put(std::string_view(k.key, k.n));
        if (k.vendor[0] && text_cells(std::string_view(k.key, k.n)) + 1 + text_cells(k.vendor) <= 23) a.put(" ").put(k.vendor);
        t.put_char('x').put_u32(r.count);
        out.section_before = true;   // dense: the group heading
        out.text = pg::stash_str(abuf, acap, a.view());
        out.tail = pg::stash_str(tbuf, tcap, t.view());
        return;
    }
    const auto info = pdtrace::capture_info(r.slot);
    out.marker = kit::Marker::Verdict;
    out.state = static_cast<uint8_t>(trigger_verdict(info.trigger));
    strpack::assign_sv(out.text, trigger_name(info.trigger));
    if (info.filling) {
        out.tail = "REC"sv;
        out.tail_color = kCaution;
        return;
    }
    CaptureParts cp;
    capture_parts(cp, info, pdtrace::capture_data(r.slot));
    StrBuf<acap> a;   // "#2479 4.2s": the span right-aligned in the id column
    a.put(cp.seq).put_char(' ');
    while (a.size() + cp.span.size() < kCapIdCells) a.put_char(' ');
    a.put(cp.span);
    out.col2 = pg::stash_str(abuf, acap, a.view());
    if (!info.stored) {   // the age, coarse so the row stays still: "<1m", "46m", "2h", "3d" (a capture read back from flash has none)
        const uint32_t m = info.age_ms / 60000;
        StrBuf<tcap> t;
        if (m == 0) t.put("<1m");
        else if (m < 60) t.put_u32(m).put_char('m');
        else if (m < 24 * 60) t.put_u32(m / 60).put_char('h');
        else t.put_u32(std::min<uint32_t>(m / (24 * 60), 99)).put_char('d');
        out.tail = pg::stash_str(tbuf, tcap, t.view());
    }
}

void BlackBoxPage::paint_list() {
    const Surface &c = ctx_.content;
    if (bound_ != 0) {                                // first paint
        if (!ctx_.blank) pg::clear_body(c);   // a blank screen is kBg already
        ctx_.rows.init_dense(c, kit::kBodyY, row_fn, this, kit::kDenseRowH, kCapIdX);
        ctx_.rows.invalidate();
        bound_ = 0;
    }
    ctx_.rows.set_count(live_row() + 1);              // the groups and captures (or the empty heading), then the live row
    ctx_.rows.select(sel_row());
    ctx_.rows.draw(ctx_.now, ctx_.budget);
}

// ---- timeline -----------------------------------------------------------------------------------

// Two font-12 lines: the trigger's marker and name, its #id dim, "4.2s 118 msg" dim at the right; then the group key dim.
void BlackBoxPage::paint_timeline_head() {
    const Surface &c = ctx_.content;
    const auto info = pdtrace::capture_info(slot_);
    const KeyText k = key_text(ids_[slot_].id);
    CaptureParts cp;
    capture_parts(cp, info, data());
    const std::string_view at = cp.rec ? std::string_view("REC") : cp.all;
    uint32_t sig = pg::mix_str(at);
    sig = pg::mix_str(sig, std::string_view(k.key, k.n));
    sig = mix_u32(sig, static_cast<uint8_t>(info.trigger));
    if (head_painted_ && sig == head_sig_) return;
    gfx_fill(c, 0, 0, c.w, kStripBoxY, kBg);
    kit::draw_verdict(c, kit::kDenseMarkX, kHeadY + 1, kit::kDenseMark, kit::kDenseMark, trigger_verdict(info.trigger), {}, kBg);
    std::string_view name;
    strpack::assign_sv(name, trigger_name(info.trigger));
    gfx_text(c, kLabelFont, kit::kDenseTextX, kHeadY, name, kText, kBg);
    const std::string_view right = cp.rec ? at : at.substr(std::min(at.size(), cp.seq.size() + 1));   // "4.2s 118 msg"
    gfx_text(c, kLabelFont, kit::kDenseTextX, kHeadY, cp.seq, kDim, kBg, static_cast<int16_t>(text_width(kLabelFont, name) + kLabelAdv));
    gfx_text(c, kLabelFont, static_cast<int16_t>(kit::kDenseTailX - text_width(kLabelFont, right)), kHeadY, right,
             cp.rec ? kCaution : kDim, kBg);
    gfx_text(c, kLabelFont, kit::kDenseMarkX, kHeadY2, std::string_view(k.key, k.n), kDim, kBg);   // the group key (the list names the vendor)
    head_painted_ = true;
    head_sig_ = sig;
}

void BlackBoxPage::paint_link() {
    const Surface &c = ctx_.content;
    const view::Link l = link_live_ ? pdtrace::live_link() : view::link_of(data());
    const view::LinkText t = view::link_text(l);
    StrBuf<16> dp;
    if (t.dp[0]) dp.put(K2_P("DP alt ")).put_char(t.dp[0]);
    const char *const rows[5] = {t.usb, t.tbt, dp.c_str(), t.cable, t.peer};
    uint32_t sig = 2166136261u ^ (link_live_ ? 1u : 0u);
    for (int i = 0; i < 5; i++) sig = pg::mix_cstr(sig, rows[i]);
    if (link_painted_ && sig == link_sig_) return;
    pg::clear_body(c);
    gfx_text(c, kLabelFont, kit::kDenseMarkX, kHeadY, link_live_ ? K2_PSV("Live link") : std::string_view("Link"), kText, kBg);
    for (int i = 0; i < 5; i++) {
        const bool seen = rows[i][0] != 0;
        std::string_view key, val = K2_PSV("not seen");
        strpack::assign_sv(key, kLinkNames[i]);
        if (seen) strpack::assign_sv(val, rows[i]);
        kit::kv_row(c, kLinkLayout, kit::kv_row_y(kLinkLayout, i), key, val, seen ? kText : kDim);
    }
    gfx_fill(c, 0, kit::kv_row_y(kLinkLayout, 5), c.w, 1, kRule);
    link_painted_ = true;
    link_sig_ = sig;
}

// The VBUS strip sits on the page background between two hairlines (no card).
void BlackBoxPage::draw_strip() {
    const Surface &c = ctx_.content;
    const auto recs = data();
    gfx_fill(c, 0, kStripBoxY, c.w, kStripBoxH, kBg);
    gfx_fill(c, 0, kStripBoxY, c.w, 1, kRule);
    gfx_fill(c, 0, kStripBoxY + kStripBoxH - 1, c.w, 1, kRule);
    const view::Strip st =
        view::vbus_strip(recs, std::span<uint8_t>(sc_.heights, size_t(strip_w_)), uint8_t(kStripH - 1));
    if (!st.valid) {
        gfx_text(c, kLabelFont, kStripX, kStripY + 6, K2_PSV("no VBUS samples"), kDim, kBg);
        return;
    }
    for (int x = 0; x < strip_w_; x++) {
        if (sc_.heights[x] == 0xFF) continue;
        const int h = sc_.heights[x] + 1;
        gfx_fill(c, int16_t(kStripX + x), int16_t(kStripY + kStripH - h), 1, int16_t(h), kVolt);
    }
    const int mx = int(view::column_of(st, view::time_at(recs, pdtrace::capture_info(slot_).pre), size_t(strip_w_)));
    gfx_fill(c, int16_t(kStripX + mx), kStripY, 1, kStripH, kCaution);
}

// One event: the time since the previous one right-aligned and dim, then the event: received white ("RX SrcCap"), sent in
// the focus cyan ("TX Request"), an event (a reset, a failed send, attach or detach) red.
void BlackBoxPage::tl_row_fn(void *self, int index, bool, kit::RowSpec &out) {
    auto &p = *static_cast<BlackBoxPage *>(self);
    view::Row r;
    if (!view::row_at(p.data(), size_t(index), r)) return;
    char *const a = p.sc_.row.a, *const t = p.sc_.row.tail;
    out.text = std::string_view(t, view::format_dt(r, std::span<char>(t, sizeof p.sc_.row.tail)));
    out.text_color = kDim;
    std::size_t k = 0;
    if (r.dir != '!') { a[k++] = r.dir == '<' ? 'R' : 'T'; a[k++] = 'X'; a[k++] = ' '; }
    for (const char *s = r.name; *s && k < sizeof p.sc_.row.a; s++) a[k++] = *s;
    out.col2 = std::string_view(a, k);
    out.marker_color = r.dir == '!' ? kError : r.dir == '>' ? kFocus : kText;   // dense, no marker: col2's ink
}

// ---- page ---------------------------------------------------------------------------------------

void BlackBoxPage::enter_mode(Mode m) {
    mode_ = m;
    const Surface &c = ctx_.content;
    if (!ctx_.blank) pg::clear_body(c);   // keep the status bar; a blank screen is kBg already
    bound_ = -1;
    head_painted_ = false;
    link_painted_ = false;
    ctx_.rows.detach();
    if (m == Mode::Timeline) {
        ctx_.rows.init_dense(c, kTlY, &BlackBoxPage::tl_row_fn, this, kTlRowH, kTlEventX);
        strip_w_ = std::min<int>(kStripMax, std::max(16, int(c.w) - 16));
        strip_dirty_ = true;
        shown_len_ = 0xFFFF;
    } else if (m == Mode::List) {
        tl_sel_ = 0;
    }
}

void BlackBoxPage::draw_static() {
    title_bar();
    for (auto &s : ids_) s.valid = false;     // rescan: the slots may have changed while away
    enter_mode(mode_);
}

void BlackBoxPage::update(uint32_t) {
    title_badge(false);
    if (mode_ == Mode::List) {
        refresh_model();
        paint_list();
        return;
    }
    if (mode_ == Mode::Link) { paint_link(); return; }
    const auto info = pdtrace::capture_info(slot_);
    refresh_model();
    paint_timeline_head();
    if (info.len != shown_len_) {          // still recording, or replaced: recount and repaint
        shown_len_ = info.len;
        strip_dirty_ = true;
        ctx_.rows.invalidate();
    }
    if (strip_dirty_) { draw_strip(); strip_dirty_ = false; }
    const int n = int(view::count_rows(data()));
    tl_sel_ = std::clamp(tl_sel_, 0, std::max(0, n - 1));
    ctx_.rows.set_count(n);
    ctx_.rows.select(tl_sel_);
    ctx_.rows.draw(ctx_.now, ctx_.budget);
}

bool BlackBoxPage::on_event(Event e) {
    if (e.press != Press::Short) return false;
    if (mode_ == Mode::Link) {
        if (e.button != Button::Back) return false;
        enter_mode(link_from_);
        update(ctx_.now);
        return true;
    }
    if (mode_ == Mode::List) {
        refresh_model();
        if (e.button == Button::Ok) {
            if (sel_slot_ == kLive) {
                link_live_ = true;
                link_from_ = Mode::List;
                enter_mode(Mode::Link);
            } else {
                slot_ = sel_slot_;
                tl_sel_ = 0;
                enter_mode(Mode::Timeline);
            }
            update(ctx_.now);
            return true;
        }
        if (e.button == Button::Plus || e.button == Button::Minus) {
            const int total = norder_ + 1;                      // the captures, then the live row
            int pos = norder_;
            for (uint8_t k = 0; k < norder_; k++) if (order_[k] == sel_slot_) pos = k;
            const int n = pos + (e.button == Button::Plus ? 1 : -1);
            if (n >= 0 && n < total) { sel_slot_ = n < norder_ ? order_[n] : kLive; update(ctx_.now); }
            return true;
        }
        return false;
    }
    if (e.button == Button::Ok) {
        link_live_ = false;
        link_from_ = Mode::Timeline;
        enter_mode(Mode::Link);
        update(ctx_.now);
        return true;
    }
    if (e.button == Button::Back) {
        enter_mode(Mode::List);
        update(ctx_.now);
        return true;
    }
    if (e.button == Button::Plus || e.button == Button::Minus) {   // the focus walks the events; the window follows it
        tl_sel_ += e.button == Button::Plus ? 1 : -1;
        update(ctx_.now);
        return true;
    }
    return false;
}

Strip BlackBoxPage::labels() const {
    Strip l = base_labels();
    if (mode_ == Mode::List) {   // the captures, then the live row; the list stops at its ends
        int pos = norder_;
        for (uint8_t k = 0; k < norder_; k++) if (order_[k] == sel_slot_) pos = k;
        l = list_strip(l, pos, norder_ + 1);
    } else if (mode_ == Mode::Timeline) {
        l = list_strip(l, tl_sel_, int(view::count_rows(data())));   // not the list's count: a capture pass asks before update()
    } else {
        l[Button::Minus] = l[Button::Plus] = sl::None;   // five static rows: no cursor, no arrows
    }
    l[Button::Ok] = mode_ == Mode::List ? sl::Open : mode_ == Mode::Timeline ? sl::Link : sl::Dim;
    return l;
}

void BlackBoxPage::invalidate() {
    ctx_.rows.invalidate();
    bound_ = -1;
    head_painted_ = false;
    link_painted_ = false;
    strip_dirty_ = true;
}

}  // namespace k2
