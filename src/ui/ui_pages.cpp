// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_pages.hpp"

#include "k2/ui/readout_fmt.hpp"
#include "k2/ui/trend.hpp"
#include "k2/ui/uiprefs.hpp"
#include "k2/ui/settings_set.hpp"
#include "k2/ui/ui_display.hpp"
#include "k2/ui/value_edit.hpp"
#include "k2/core/held.hpp"
#include "k2/core/idle_hw.hpp"
#include "k2/core/device_serial.hpp"
#include "k2/ui/ui_lines.hpp"
#include "k2/ui/ui_tools.hpp"
#include "k2/ui/text/connection.hpp"
#include "k2/ui/text/tools.hpp"
#include "k2/ui/ui_emarker.hpp"
#include "k2/core/build_config.h"
#include "k2/core/log.hpp"
#include "k2/core/strpack.hpp"
#include "k2/core/math_opt.hpp"
#include "k2/core/round.hpp"
#include "k2/pd/pd_emarker_plan.hpp"
#include "k2/pd/pd_tabs.hpp"
#include <algorithm>
#include <cstring>
#include <string_view>
#include "k2/drivers/adc.hpp"
#include "k2/drivers/dpdm.hpp"
#include "k2/fastcharge/fastcharge.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/drivers/power_calc.hpp"
#include "k2/core/storage.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/ui/qrshare_records.hpp"
#include "k2/ui/qrview.hpp"
#include "k2/ui/ui_viewport.hpp"
#include "k2/core/scratch.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/core/hw_revision.hpp"
#include "k2/core/version.hpp"
#include "k2/core/bootinfo_hw.hpp"
#include "k2/drivers/usbcfg.hpp"
#include "k2/pd/link.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/text.hpp"

namespace k2 {

[[gnu::noinline]] PageBase::PageBase(UiContext &c, Page id, const rail::Title &title) : ctx_(c), id_(id), title_(&title) {}

namespace pg {
bool put_field_buf(FieldBase &f, char *cur, PaintBudget *bg, std::string_view s, uint16_t fg, uint16_t bg_col) {
    if (bg && !f.valid() && !bg->admit(f.box_px(), true)) return false;
    f.set_colors(fg, bg_col);
    char dec[FieldBase::kMaxChars + 1];
    f.draw_buf(cur, strpack::unpack(s, dec));   // a Field diffs raw bytes
    return true;
}

void invalidate_fields(Field *f, int n) {
    for (int i = 0; i < n; i++) f[i].invalidate();
}

void clear_body(const Surface &c, int16_t y0) {
    if (y0 < kFooterY) gfx_fill(c, 0, y0, c.w, static_cast<int16_t>(kFooterY - y0), kBg);
}

std::string_view stash_str(char *dst, std::size_t cap, std::string_view s) {
    K2_EXPECT_PLAIN(s);
    const std::size_t n = std::min(s.size(), cap - 1);
    std::memcpy(dst, s.data(), n);
    dst[n] = 0;
    return {dst, n};
}

[[gnu::noinline]] uint32_t mix_cstr(uint32_t h, const char *s, std::size_t max_len) {
    if (!s) return h;
    for (std::size_t i = 0; i < max_len && s[i]; i++) h = (h ^ static_cast<uint8_t>(s[i])) * 16777619u;
    return h;
}

[[gnu::noinline]] uint32_t mix_u32s(uint32_t h, const uint32_t *w, std::size_t n) {
    for (std::size_t i = 0; i < n; i++) h = (h ^ w[i]) * 16777619u;
    return h;
}

[[gnu::noinline]] uint32_t mix_u16s(uint32_t h, const uint16_t *w, std::size_t n) {
    for (std::size_t i = 0; i < n; i++) h = (h ^ w[i]) * 16777619u;
    return h;
}

[[gnu::noinline]] uint32_t mix_bytes(uint32_t h, const void *p, std::size_t n) {
    const auto *b = static_cast<const uint8_t *>(p);
    for (std::size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}

[[gnu::noinline]] uint32_t mix_bytes(const void *p, std::size_t n) {
    return mix_bytes(mix_init(), p, n);
}

[[gnu::noinline]] void put_exact_unit(StrBufBase &out, uint32_t milli, char unit) {
    out.put_exact(milli);
    if (unit) out.put_char(unit);
}

[[gnu::noinline]] void put_unit_or_dash(StrBufBase &out, bool ok, int32_t val, int dec, char unit, bool abs_val) {
    out.clear();
    if (!ok) { out.fmt<"n/a">(); return; }
    if (abs_val) out.put_abs_fixed(val, dec);
    else out.put_fixed(val < 0 ? 0 : val, dec);
    if (unit) out.put_char(unit);
}

[[gnu::noinline]] std::string_view trim_left(std::string_view s) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    return s;
}
}  // namespace pg


void lines_row_text(int i, const std::optional<adc::Reading> &r, fastcharge::Protocol p, StrBuf<24> &s) {
    auto mv_row = [&](const char *label, int32_t mv) {
        s.put(label);
        if (r) s.fmt<"%umV">(static_cast<uint32_t>(mv < 0 ? 0 : mv));
        else s.fmt<"n/a">();   // empty fields: a short word, never "--"
    };
    switch (i) {
    case 0: mv_row(K2_P("D+   "), r ? r->dp_mv : 0); break;
    case 1: mv_row(K2_P("D-   "), r ? r->dm_mv : 0); break;
    case 2: mv_row(K2_P("CC1  "), r ? r->cc1_mv : 0); break;
    case 3: mv_row(K2_P("CC2  "), r ? r->cc2_mv : 0); break;
    case 4:
        s.fmt<"AUX  ">();
        if (r) s.fmt<"%3V">(r->aux_mv); else s.fmt<"n/a">();
        break;
    case 5:
        s.fmt<"MCU  ">();
        if (r && r->mcu.valid) {
            s.fmt<"%1C">(r->mcu.deci_c * 100);
            if (!r->mcu.calibrated) s.fmt<" uncal">();
        } else {
            s.fmt<"n/a">();
        }
        break;
    case 6:   // board temperature: live data showed no exposed channel (ch1/ch6/ch7) tracks it
        s.fmt<"BRD  n/a (no sensor)">();
        break;
    case 7:
        s.fmt<"VREF ">();
        if (r) s.fmt<"%u %2V">(r->vref_raw, r->vdd_mv); else s.fmt<"n/a">();
        break;
    default:
        s.fmt<"FC   %s">(fastcharge::name(p));
    }
}

void temp_short_text(const std::optional<adc::Reading> &r, StrBuf<8> &s) {
    if (!r || !r->mcu.valid) {
        s.fmt<"MCU n/a">();
        return;
    }
    const int32_t d = r->mcu.deci_c;
    const int32_t whole = round::div10_i32(d);   // round half away from zero
    if (whole > 99) s.fmt<"MCU>99">();        // keep the field at 6 characters
    else if (whole < -9) s.fmt<"MCU<-9">();
    else s.fmt<"MCU%0C">(whole * 1000);
}

void model_row_text(StrBuf<24> &s) {
    s.fmt<"HW %s">(hw_revision::text());
}

void rx_row_text(uint32_t rx_count, uint8_t cc, StrBuf<24> &s) {
    s.put_count_capped(rx_count).put(cc == 1 ? K2_R(" on CC1") : cc == 2 ? K2_R(" on CC2") : K2_R(", CC off"));
}

// ---------------------------------------------------------------------------------------
// Shared page helpers
// ---------------------------------------------------------------------------------------

kit::OppRailSpec PageBase::opp_rail() const {
    return {*title_, 0, 0, kit::OppTelemetry::Vaw};
}


void pg::draw_countdown(kit::ActionCell &cell, std::string_view word, uint32_t until, uint32_t now, PaintBudget *bg) {
    const int32_t left = std::max<int32_t>(0, static_cast<int32_t>(until - now));
    StrBuf<24> sub;
    sub.fmt<"closes in %us">(static_cast<uint32_t>((left + 999) / 1000));
    cell.draw_armed(word, sub.view(), std::clamp<int>(left * 1000 / static_cast<int32_t>(Ui::kConfirmWindowMs), 0, 1000), bg);
}

bool PageBase::scroll_event(ListView &lv, Event e, uint32_t now_ms) {
    if (e.press != Press::Short) return false;
    if (e.button != Button::Plus && e.button != Button::Minus) return false;
    if (!lv.state().overflows()) return false;
    lv.scroll(e.button == Button::Plus ? 1 : -1, now_ms, ctx_.budget);
    return true;
}

void PageBase::pick_list_init(kit::RowList::RowFn fn, int n, int cur) {
    title_bar();
    ctx_.rows.init(ctx_.content, kit::kBodyY, fn, this);
    ctx_.rows.set_count(n);
    ctx_.rows.select(cur);
}

void PageBase::pick_list_reshow(int n, int cur) {
    if (!ctx_.blank) pg::clear_body(ctx_.content, kit::kBelowBar);
    title_bar();
    ctx_.rows.set_count(n);
    ctx_.rows.select(cur);
}

void PageBase::pick_list_draw(int cur) {
    title_badge(false);
    ctx_.rows.select(cur);
    ctx_.rows.draw(ctx_.now, ctx_.budget);
}

bool PageBase::pick_list_step(Event e, int &cur, int n) {
    if (e.button != Button::Plus && e.button != Button::Minus) return false;
    cur = std::clamp(cur + (e.button == Button::Plus ? 1 : -1), 0, n - 1);
    pick_list_draw(cur);
    return true;
}

Strip PageBase::base_labels() const {
    return nav_strip();   // modal menus too: short [+] / [-] scroll or step, BACK leaves
}

// ---------------------------------------------------------------------------------------
// Home v2: chips bar, three badge + D48 + gauge rows, the flow rail, lines and totals cards, footer.
// Pixel positions come from the v2 mockups (docs/ui/render_mockups.py renders them, home_live).
// ---------------------------------------------------------------------------------------

void fc_pill_text(fastcharge::Protocol p, StrBuf<6> &out) {
    using P = fastcharge::Protocol;
    switch (p) {
    case P::NoInput: case P::NoQuick: return;
    case P::Pending: out.fmt<"AI..">(); return;
    case P::Svooc: out.fmt<"VOOC">(); return;
    case P::PdLikely: out.fmt<"PD?">(); return;
    default: break;
    }
    char dec[12];
    const std::string_view n = strpack::unpack(fastcharge::short_name(p), dec);
    std::size_t len = 0;
    while (len < n.size() && n[len] != ' ' && len < 4) len++;
    if (len == 4 && n[3] == '.') len = 3;                           // "QC3.0" -> "QC3"
    if (len >= 3 && n[len - 1] == '.') len--;
    out.put(n.substr(0, len));
}

void home_contract_text(const pd::Contract &c, fastcharge::Protocol p, int32_t vbus_mv, StrBuf<13> &out) {
    if (vbus_mv < 1000) return;
    if (c.valid) {
        out.fmt<"PD ">();
        if (c.mv) { out.fmt<"%dV">(round::milli_to_tenths(c.mv)); } else out.fmt<"?V">();
        if (!c.ready) { out.fmt<" ..">(); return; }
        out.put_char(' ');
        if (c.op_ma % 1000 == 0) out.put_u32(c.op_ma / 1000); else out.put_fixed(static_cast<int32_t>(c.op_ma), 1, 0);
        out.put_char('A');
        return;
    }
    if (p == fastcharge::Protocol::Pending) return;
    StrBuf<6> name;
    fc_pill_text(p, name);
    if (name.view().empty()) return;
    out.fmt<"%s %uV">(name.c_str(), round::mv_to_v(static_cast<uint32_t>(vbus_mv)));
}


void home_contract_short(const pd::Contract &c, fastcharge::Protocol p, int32_t vbus_mv, StrBuf<13> &out) {
    StrBuf<13> t;
    home_contract_text(c, p, vbus_mv, t);
    std::string_view v = t.view();
    if (v.starts_with("PD ")) v.remove_prefix(3);
    out.put(v);
}

void home_cable_text(const pd::Emarker &em, StrBuf<12> &out) {
    if (!em.valid) { out.fmt<"no e-marker">(); return; }
    out.fmt<"%uA %uW">(em.max_current_a, em.max_power_w);
}

void detail_cable_text(const pd::Emarker &em, StrBuf<28> &out) {
    if (!em.valid) { out.fmt<"no e-marker">(); return; }
    out.fmt<"%uA %uW %uV">(em.max_current_a, em.max_power_w, em.max_voltage_v);
    if (em.epr_capable) out.fmt<" EPR">();
    if (em.is_active) out.fmt<" active">();
}

void detail_offer_text(const pd::SourceCaps &caps, StrBuf<28> &out) {
    if (!caps.valid || caps.num_pdos == 0) return;
    uint32_t mw = 0;
    for (int i = 0; i < caps.num_pdos; i++) mw = caps.pdos[i].max_mw > mw ? caps.pdos[i].max_mw : mw;
    out.fmt<"%uW max, %u PDO">(mw / 1000, static_cast<uint32_t>(caps.num_pdos));
}


void home_cc_text(int cc, int32_t mv, StrBuf<10> &out) {
    out.fmt<"CC%c ">(cc == 1 ? '1' : cc == 2 ? '2' : '-');
    if (mv < 0) out.fmt<"-.--">(); else out.put_fixed(mv, 2, 0);
    out.put_char('V');
}

const char *home_idle_note(uint8_t mode) { return mode == 1 ? K2_P("No source") : mode == 0 ? "" : nullptr; }

// ---------------------------------------------------------------------------------------
// PD source capabilities
// ---------------------------------------------------------------------------------------

void contract_text(const pd::Contract &c, StrBuf<24> &out) {
    if (!c.valid) return;
    StrBuf<24> t;
    t.fmt<"PDO%u ">(c.pos);
    if (c.mv) { t.fmt<"%dV">(round::milli_to_tenths(c.mv)); } else t.fmt<"?V">();
    t.put_char(' ');
    if (c.op_ma % 1000 == 0) t.put_u32(c.op_ma / 1000); else t.put_fixed(c.op_ma, 3 - 2, 0);
    t.put_char('A');
    if (!c.ready) t.fmt<" ..">();
    if (t.view().size() + 9 <= std::min<std::size_t>(kContentChars, 23)) out.fmt<"Contract ">();   // 23: out's room
    out.put(t.view());
}


// ---------------------------------------------------------------------------------------
// E-marker
// ---------------------------------------------------------------------------------------

// Live setup for the tool readiness (ui_tools): the link and the power monitor, nothing else.
SetupState setup_state(const UiContext &c) {
    const pd::Link &link = c.ui->link();
    const pd::SourceCaps &caps = pd::active_caps();
    SetupState st;
    st.attached = link.attached();
    st.inline_mode = link.inline_mode();
    st.caps_valid = caps.valid && caps.num_pdos > 0;
    st.vbus_known = c.pm_online;
    st.vbus_mv = c.pm.vbus_mv;
    const pd::SourceCaps &hc = held::shown_caps();
    st.held_pd = hc.valid && hc.num_pdos > 0;   // cold != missing: the page wakes a dark charger too
    return st;
}


// ---- Saved cables: the list (kit RowList), one cable's table (kit KvTable) and the delete question (kit AlertBand) ----------
namespace {
// Detail table: S12 keys at x28, S16 values at x104 (14 chars, to x216). Row 0 is the name, which spans the width under the
// e-marker icon instead of a key.
constexpr kit::KvLayout kEmKv{kit::kBodyY, kit::kRowH, kit::kTextX, &kLabelFont, nullptr, 104, 14, Align::Left};
constexpr kit::KvLayout kEmNameKv{kit::kBodyY, kit::kRowH, kit::kTextX, &kLabelFont, nullptr, kit::kTextX, 24, Align::Left};
constexpr auto kEmKey = strpack::texts<"", "VID:PID", "Vendor", "PD", "Rating", "Type", "Speed">;
static_assert(all_fit_p(kEmKey, kLabelAdv, 104 - kit::kTextX - 4), "a saved-cable key is wider than its column");
static_assert(kit::kBodyY + kEmDetailRows * kit::kRowH < kFooterY, "the saved-cable table reaches the footer");
constexpr int16_t kEmConfirmY = kit::kBodyY + kit::kAlertH + 10;   // first line under the delete band
}  // namespace

void EmarkerPage::draw_static() {
    title_bar();
    view_sig_ = ~0u;   // a repaint wipes and redraws the body of the current view
    body_.invalidate();
    foot_.invalidate();
    ctx_.rows.init(ctx_.content, kit::kBodyY, row_fn, this);
    ctx_.rows.invalidate();
}

// The saved cable's name for list row `i`, from the slot cache (a window is at most 7 rows, so i % 7 never collides).
std::string_view EmarkerPage::name_of(int i) {
    const int slot = i % kNameSlots;
    if (name_idx_[slot] != i) {
        name_idx_[slot] = static_cast<uint8_t>(i);
        names_[slot][0] = 0;
        cur_seq_ = 0;   // cur_ is the read buffer: the detail reloads it
        if (i >= 0 && i < n_seqs_ && storage::lib_get(seqs_[i], cur_)) {
            for (std::size_t k = 0; k < sizeof names_[slot]; k++) names_[slot][k] = cur_.name[k];
            names_[slot][sizeof names_[slot] - 1] = 0;
        }
    }
    return names_[slot].data();
}

void EmarkerPage::row_fn(void *ctx, int i, bool, kit::RowSpec &out) {
    auto *self = static_cast<EmarkerPage *>(ctx);
    if (self->menu_.view == EmView::Actions) {   // the shown cable's actions: Compat drills in, Delete cable asks first
        const bool compat = i + self->menu_.act_lo == 0;
        out.text = compat ? K2_PSV("Compat") : K2_PSV("Delete cable");
        out.chevron = compat;
        return;
    }
    out.marker = kit::Marker::Icon;
    out.icon = Icon::Emark;
    if (self->n_seqs_ == 0) {   // the list is one dim row, not a selectable cable
        out.marker = kit::Marker::None;
        out.text = K2_PSV("No saved cables");
        out.text_color = kDim;
        out.note = "Read a cable, then Save cable";   // k2-plain: string_view note
        return;
    }
    out.text = self->name_of(i);
    out.data = true;
    out.chevron = true;
}

void EmarkerPage::update(uint32_t now_ms) {
    title_badge(false);
    if (note_until_ && static_cast<int32_t>(now_ms - note_until_) >= 0) { note_until_ = 0; note_.clear(); }
    const Surface &c = ctx_.content;
    const int n = n_seqs_;
    const int idx = menu_.idx;
    const uint32_t vsig = static_cast<uint32_t>(menu_.view);
    if (vsig != view_sig_) {   // a view change wipes the body once and forgets every cached piece
        view_sig_ = vsig;
        pg::clear_body(c, kit::kBodyY);
        body_.invalidate();
        ctx_.rows.invalidate();
    }
    if (menu_.view != EmView::List) load_cur();
    if (menu_.view == EmView::List || menu_.view == EmView::Actions) {
        const bool acts = menu_.view == EmView::Actions;
        ctx_.rows.set_count(acts ? 2 - menu_.act_lo : n > 0 ? n : 1);
        ctx_.rows.select(acts ? menu_.act - menu_.act_lo : n > 0 ? idx : 0);
        ctx_.rows.draw(now_ms, ctx_.budget);
    } else {
        const bool confirm = menu_.view == EmView::Confirm;
        uint32_t sg = vsig + static_cast<uint32_t>(have_cur_) * 3u;
        if (have_cur_) sg = pg::mix_str(mix_u32(sg, cur_.seq), cur_.name.data());
        body_.paint(sg, [&] {
            if (!have_cur_) return;
            if (confirm) {
                kit::draw_alert_band(c, kit::kBodyY, false, K2_PSV("DELETE CABLE?"));
                char buf[kFitBuf];
                gfx_text(c, kSmall, kit::text_x(false), kEmConfirmY, fit_data(kSmall, cur_.name.data(), 192, buf), kText, kBg);
                gfx_text(c, kSmall, kit::text_x(false), static_cast<int16_t>(kEmConfirmY + 22), K2_PSV("Erased for good"), kDim, kBg);
                return;
            }
            StrBuf<24> v;
            for (int i = 0; i < kEmDetailRows; i++) {
                v.clear();
                em_detail_value(i, cur_, v);
                kit::kv_row(c, i == 0 ? kEmNameKv : kEmKv, kit::kv_row_y(kEmKv, i), kEmKey[i], v.view(), kText);
            }
            const int16_t rule_y = kit::kv_row_y(kEmKv, kEmDetailRows);
            gfx_fill(c, 0, rule_y, c.w, 1, kRule);
            draw_icon(c, kit::kMarkX, static_cast<int16_t>(kit::kBodyY + 7), Icon::Emark, kDim, kBg);
        });
    }
    if (ctx_.budget && ctx_.budget->more) return;
    StrBuf<27> st;
    FooterTone tone = FooterTone::Info;   // counts and positions are neutral facts
    if (note_until_) {
        st.put(note_.view());
        tone = note_caution_ ? FooterTone::Caution : FooterTone::Info;
    } else if (n == 0) {
        st.fmt<"Nothing saved yet">();
    } else {
        st.fmt<"Cable %u of %u">(static_cast<uint32_t>(idx + 1), static_cast<uint32_t>(n));
        if (menu_.view == EmView::Confirm) { st.fmt<". Not deleted">(); tone = FooterTone::Caution; }
    }
    if (note_until_ || menu_.view == EmView::Confirm) {
        draw_footer_cached(c, tone, st.view(), foot_);
    } else {
        foot_.paint_budgeted(1, ctx_.budget, static_cast<int>(c.w) * 20, [&] {
            gfx_fill(c, 0, static_cast<int16_t>(c.h - 20), c.w, 20, kBg);
        });
    }
}

// The shown cable's entry, re-read when the selection or the library changed.
void EmarkerPage::load_cur() {
    const std::uint16_t seq = menu_.idx >= 0 && menu_.idx < n_seqs_ ? seqs_[menu_.idx] : 0;
    if (seq == cur_seq_ && (seq == 0 ? !have_cur_ : have_cur_)) return;
    cur_seq_ = seq;
    have_cur_ = seq != 0 && storage::lib_get(seq, cur_);
}

// The shown saved cable (with its quirk table) as a share record, then the share view. The record goes straight into the
// view's buffer. The quirk table (420 bytes) is leased from scratch::arena() and released before open_share() paints.
void EmarkerPage::share_cur() {
    if (menu_.idx < 0 || menu_.idx >= n_seqs_) return;
    std::size_t len = 0;
    {
        const scratch::Lease lease(K2_R("emk.share"));
        auto &quirks = scratch::make<emk_quirk::Quirks>();
        if (!storage::lib_get(seqs_[menu_.idx], cur_, quirks)) return;
        cur_seq_ = seqs_[menu_.idx];
        have_cur_ = true;
        len = qrshare::records::emarker(cur_.rec, cur_.name.data(), quirks, ctx_.ui->share_buffer());
    }
    ctx_.ui->open_share(qrshare::Type::Emarker, qrshare::kSchemaEmarker, cur_.name.data(), len, ctx_.now);
}

void EmarkerPage::refresh_lib() {
    n_seqs_ = static_cast<int>(storage::lib_list(std::span<std::uint16_t>(seqs_)));
    menu_.set_count(n_seqs_);
    cur_seq_ = 0;
    for (uint8_t &i : name_idx_) i = 0xFF;
}

// What the Detail table shows on row `i` (0 = the name): the saved cable's own record, decoded. The raw words (XID, ID and
// cable VDOs) are the shell's (k2_remote em-lib get).
void em_detail_value(int index, const emlib::Entry &ent, StrBuf<24> &out) {
    const emrec::Record &rec = ent.rec;
    const uint32_t id = emrec::vdo(rec, 1), prod = emrec::vdo(rec, 3), cab = emrec::vdo(rec, 4);
    switch (index) {
    case 0: out.put(ent.name.data()); break;
    case 1:
        if (pd::real_vid(static_cast<uint16_t>(id))) out.fmt<"%x4:%x4">(id & 0xFFFF, prod >> 16);
        else out.put(K2_P("none"));
        break;
    case 2: {
        const pd::VendorName vn = pd::vendor_find(static_cast<uint16_t>(id & 0xFFFF));
        out.put(vn.empty() ? K2_P("n/a") : vn.c_str());
        break;
    }
    case 3: out.put(rec[0x14] == 1 ? "2.0" : "3.x"); break;
    case 4: {   // cable VDO 1: bits 6:5 current (1 = 3 A, 2 = 5 A), bits 10:9 max VBUS (20/30/40/50 V)
        const uint32_t cur = (cab >> 5) & 3, volt = (cab >> 9) & 3;
        out.fmt<"%s%uV">(cur == 2 ? K2_R("5A ") : cur == 1 ? K2_R("3A ") : K2_R("?A "), 20 + 10 * volt);
        break;
    }
    default: {   // 5 Type, 6 Speed: the record parsed as the e-marker it copied
        std::array<uint8_t, 6 * 4> raw{};
        for (unsigned i = 0; i < 5; i++)
            for (unsigned b = 0; b < 4; b++) raw[4 * i + b] = static_cast<uint8_t>(emrec::vdo(rec, i) >> (8 * b));
        const pd::Emarker em = pd::parse_emarker(raw, 5);
        if (index == 5) { out.put(em.is_active ? K2_R("active") : K2_R("passive")); break; }
        char sp[20];
        out.put(std::string_view(sp, pdtabs::speed_short(sp, em.speed_str ? em.speed_str : "")));   // k2-plain: empty
        break;
    }
    }
}

void EmarkerPage::run_cmd(EmCmd cmd) {
    if (cmd == EmCmd::Compat) {
#if K2_TWIN
        load_cur();
        if (have_cur_) ctx_.ui->open_compat(Ui::CompatSeed::cable(cur_.seq), ctx_.now);
#endif
        return;
    }
    if (cmd != EmCmd::Delete) return;
    const int i = menu_.idx;
    if (i >= 0 && i < n_seqs_) {
        const bool ok = storage::lib_remove(seqs_[i]) == emlib::Err::Ok;
        note_.set<"%s">(ok ? K2_R("Deleted") : K2_R("Flash error"));
        note_caution_ = !ok;
        note_until_ = ctx_.now + 2500;
        if (note_until_ == 0) note_until_ = 1;
    }
    refresh_lib();
}

// Pushed from Connection's "Saved cables": the list view, a fresh library read, the first cable selected.
void EmarkerPage::enter() {
    menu_ = EmMenu();
    menu_.act_lo = K2_TWIN ? 0 : 1;   // Compat ships with Device twins
    note_.clear();
    note_until_ = 0;
    refresh_lib();
}

bool EmarkerPage::on_event(Event e) {
    // BACK in the list leaves the page (the Ui pops it); deeper views step out one level at a time.
    if (menu_.view == EmView::Detail && e.button == Button::Ok && e.press == Press::Long) {   // Share: the saved cable as QR
        share_cur();
        return true;
    }
    EmCmd cmd;
    if (menu_.on_event(e, cmd)) {
        run_cmd(cmd);
        return true;
    }
    return false;
}

Strip EmarkerPage::labels() const {
    Strip l = base_labels();
    switch (menu_.view) {
    case EmView::List:
        l = list_strip(l, menu_.idx, menu_.count);
        l[Button::Ok] = n_seqs_ > 0 ? sl::View : sl::None;
        break;
    case EmView::Detail:
        l = list_strip(l, menu_.idx, menu_.count);
        l[Button::Ok] = sl::ActionsShare;
        break;
    case EmView::Actions:
        l = list_strip(l, menu_.act - menu_.act_lo, 2 - menu_.act_lo);
        l[Button::Ok] = menu_.act == 0 ? sl::Open : sl::Delete;
        break;
    case EmView::Confirm:
        l[Button::Ok] = sl::Delete;
        l[Button::Minus] = l[Button::Plus] = sl::None;
        break;
    }
    return l;
}

// BACK or the remote's set-page: the next visit starts on the list again.
void EmarkerPage::leave() {
    const int lo = menu_.act_lo;
    menu_ = EmMenu();
    menu_.act_lo = lo;
    note_.clear();
    note_until_ = 0;
}

void EmarkerPage::invalidate() {
    ctx_.rows.invalidate();
    body_.invalidate();
    foot_.invalidate();
    view_sig_ = ~0u;
}

// The ground under a KvTable's last row; false = the budget refused it.
bool PageBase::kv_below(const kit::KvLayout &L, int rows, bool admit_last) {
    const Surface &c = ctx_.content;
    const int16_t below = static_cast<int16_t>(kit::kv_row_y(L, rows) + 1);
    if (!ctx_.blank && below < c.h) {
        const int cost = static_cast<int>(c.w) * (c.h - below);
        if (ctx_.budget && !ctx_.budget->admit(cost, true, admit_last)) return false;
        gfx_fill(c, 0, below, c.w, static_cast<int16_t>(c.h - below), kBg);
    }
    return true;
}

// ---------------------------------------------------------------------------------------
// Lines: the analog front end
// ---------------------------------------------------------------------------------------

namespace {
// Meter > Lines (KvTable, 208x240): the four line volts as a 2x2 block (D+ D-, CC1 CC2, each cell a half-width table), then Rp,
// the D+/D- classifier, VREF + MCU temp and the verdict, one 26 px row each from y 4 (ends y 160). Values right-aligned to x 202
// in 12 cells after a dot leader; the verdict row (the last) takes 18 cells and no leader (kLnKvWide).
constexpr int kLnRows = 6, kLnPairRows = 2, kLnVolts = 4;
constexpr int16_t kLnHalfW = 104;
[[gnu::noinline]] constexpr kit::KvLayout ln_pair(int row) {   // on a half surface (ln_half)
    return {static_cast<int16_t>(4 + row * 26), 26, 6, nullptr, nullptr, static_cast<int16_t>(98 - 5 * 8), 5, Align::Right};
}
[[gnu::noinline]] constexpr Surface ln_half(const Surface &c, int col) { return {static_cast<int16_t>(c.x + col * kLnHalfW), c.y, static_cast<int16_t>(col ? c.w - kLnHalfW : kLnHalfW), c.h}; }
constexpr kit::KvLayout kLnKv{4, 26, 6, nullptr, nullptr, static_cast<int16_t>(202 - 12 * 8), 12, Align::Right};
constexpr kit::KvLayout kLnKvWide{4, 26, 6, nullptr, nullptr, static_cast<int16_t>(202 - 18 * 8), 18, Align::Right};
constexpr kit::KvLayout kLnKvKey{kit::kv_row_y(kLnKvWide, kLnRows - 1), 26, 6, nullptr, nullptr, 6, 6};   // the last row's key: Result, Cable or Last
constexpr kit::KvLayout kLnKvLast{kit::kv_row_y(kLnKvWide, kLnRows - 1), 26, 6, nullptr, nullptr, kLnKvWide.value_x, 18, Align::Right};
static_assert(kit::kv_row_y(kLnKv, kLnRows) <= 240, "the Lines rows fit the 240 px body");
static_assert(6 + 6 * 8 < kLnKvWide.value_x, "the verdict key (Result) ends before its value box");
constexpr const char *kLnVoltKeys[kLnVolts] = {"D+", "D-", "CC1", "CC2"};
constexpr auto kLnLabels = strpack::texts<"Rp", "D+/D-", "VREF", "Result">;
constexpr uint8_t kLnVerdictChars = 18;
static_assert(sizeof("999mOhm V999 G999") - 1 <= kLnVerdictChars, "the cable resistance fits the Result row");
constexpr int32_t kLnFaintMv = 100;                         // a line under 0.1 V reads as nothing on it

uint16_t tone_ink(Tone t) { return t == Tone::Caution ? kCaution : t == Tone::Dim ? kDim : kText; }
}  // namespace

void LinesPage::draw_static() {
    const Surface &c = ctx_.content;
    PaintBudget *const bg = ctx_.budget;
    if (static_step_ == 0) {
        if (bg && !bg->admit(140 * kBarH, true)) return;
        title_bar();
        if (!ctx_.blank) gfx_fill(c, 0, 0, c.w, kLnKv.y0, kBg);
        for (int i = 0; i < kLnVolts; i++) kit::kv_cells(ln_half(c, i & 1), ln_pair(i >> 1), &cells_[i], 1);
        for (int r = kLnPairRows; r < kLnRows; r++) {
            const bool last = r == kLnRows - 1;
            kit::KvLayout l = last ? kLnKvLast : kLnKv;
            if (!last) l.y0 = kit::kv_row_y(kLnKv, r);
            kit::kv_cells(c, l, &cells_[kLnVolts + r - kLnPairRows], 1);
        }
        kit::kv_cells(c, kLnKvKey, &cells_[8], 1);
        static_step_ = 1;
    }
    while (static_step_ >= 1 && static_step_ <= kLnRows) {
        const int r = static_step_ - 1;
        if (bg && !bg->admit(ctx_.blank ? 600 : 3800, true)) return;
        if (r < kLnPairRows) {
            for (int col = 0; col < 2; col++) {
                const Surface half = ln_half(c, col);
                const char *key = kLnVoltKeys[r * 2 + col];
                if (!ctx_.blank) kit::kv_ground_row(half, ln_pair(r), key, 0, nullptr, 0);
                kit::kv_static_row(half, ln_pair(r), key, 0, false);
            }
        } else {
            const kit::KvLayout &l = r == kLnRows - 1 ? kLnKvWide : kLnKv;
            const char *key = kLnLabels[r - kLnPairRows];
            if (!ctx_.blank) kit::kv_ground_row(c, l, key, r, nullptr, 0);
            kit::kv_static_row(c, l, key, r, r == kLnRows - 1);
        }
        static_step_++;
    }
    if (static_step_ == kLnRows + 1) {
        if (!kv_below(kLnKv, kLnRows, false)) return;
        static_step_ = kLnRows + 2;
    }
}

// Rp, D+/D-, VREF and the verdict word (the decoded result, then its detail when both fit, else the detail alone).
bool LinesPage::paint_verdict(const std::optional<adc::Reading> &r, uint32_t now_ms) {
    PaintBudget *const bg = ctx_.budget;
    const fastcharge::Protocol fp = ctx_.fc;
    const pd::SourceCaps &caps = pd::active_caps();
    // The PD verdict follows a decoded PD message (a contract or source caps), not just the line levels.
    const bool pd_decoded = fusb302::contract().valid || caps.valid;
    LinesVerdict v = lines_verdict(fp, pd_decoded);
    if (caps.valid && caps.num_pdos > 0 && v.extra.view().empty()) {   // a live PD source: its power summary
        const ai::Banner b = ai::recognise(fp, caps, now_ms);
        if (b.source == ai::Source::Pd) v.extra.put(b.line1.view());
    }
    StrBuf<24> rp;
    rp_text(rp, r.has_value(), fusb302::active_cc(), r ? r->cc1_mv : 0, r ? r->cc2_mv : 0);
    if (!pg::put_field(cells_[4], bg, rp.view(), r ? kText : kDim)) return false;
    const DpDmWord dd = dpdm_word(ctx_.fc_lines);   // the pair itself: a PD summary stays in the verdict row
    if (!pg::put_field(cells_[5], bg, dd.text, dd.dim ? kDim : kText)) return false;
    StrBuf<16> vref;
    if (r) {
        vref.fmt<"%2V">(r->aux_mv);
        if (r->mcu.valid) {
            StrBuf<24> t;
            mcu_text(t, true, r->mcu.deci_c);
            vref.fmt<" %s">(t.c_str());
        }
    } else {
        vref.fmt<"n/a">();   // a dim word, never "--"
    }
    if (!pg::put_field(cells_[6], bg, vref.view(), r ? kText : kDim)) return false;
    // The CT003 load on: the cable's resistance takes the row, and stays a few seconds after it, grey and named Last.
    const kelvin::Show cable = meter_.show(now_ms);
    const bool live = cable == kelvin::Show::Live;
    if (!pg::put_field(cells_[8], bg, cable == kelvin::Show::None ? kLnLabels[3] : live ? K2_P("Cable") : "Last", kInk2)) return false;
    if (cable != kelvin::Show::None) {
        StrBuf<24> t;
        cable_r_text(t, meter_.result());
        return pg::put_field(cells_[7], bg, t.view(), live ? kText : kStale);
    }
    const std::string_view m = v.main.view(), ex = v.extra.view();
    StrBuf<40> w;
    if (ex.empty() || ex.size() > kLnVerdictChars) w.put(m);
    else if (m == "PD" && ex.starts_with("PD")) w.put(ex);   // "PD3.x 15W" says PD already
    else if (m.size() + 1 + ex.size() <= kLnVerdictChars) w.fmt<"%s %s">(m, ex);
    else w.put(ex);
    return pg::put_field(cells_[7], bg, w.view(), tone_ink(v.tone));
}

// The cable meter's sample: the newest unaveraged current, because the lines settle at once and the averages ramp for 2.5 s.
void LinesPage::sample_cable(uint32_t now_ms) {
    const std::optional<adc::Reading> &r = ctx_.analog;
    const std::optional<power::Metrics> pm = power::read_raw();
    kelvin::Sample s{};
    const bool usable = r && pm && !fusb302::contract().valid && !pd::active_caps().valid && dpdm::drive() == dpdm::kIdle;
    if (usable) s = {pm->vbus_mv, pm->current_ma, r->dp_mv, r->dm_mv, {r->cc1_mv, r->cc2_mv}};
    meter_.step(now_ms, usable, s);
}

void LinesPage::update(uint32_t now_ms) {
    PaintBudget *const bg = ctx_.budget;
    sample_cable(now_ms);
    if (bg && bg->more) return;
    const std::optional<adc::Reading> &r = ctx_.analog;
    const int32_t mv[4] = {r ? r->dp_mv : 0, r ? r->dm_mv : 0, r ? r->cc1_mv : 0, r ? r->cc2_mv : 0};
    StrBuf<8> s;
    for (int i = 0; i < 4; i++) {
        pg::put_unit_or_dash(s, r.has_value(), mv[i], 2, 'V');
        if (!pg::put_field(cells_[i], bg, s.view(), r && mv[i] >= kLnFaintMv ? kText : kFaint)) return;   // a line with nothing on it reads faint
    }
    paint_verdict(r, now_ms);
}

bool LinesPage::on_event(Event) {
    return false;   // entered: BACK leaves to the ring, - the Readings view, strip "Numbers" (Ui::view_switch)
}

Strip LinesPage::labels() const {
    return {{sl::Back, sl::ViewNumbers, sl::None, sl::None}};   // the Numbers stop's second view
}

void LinesPage::invalidate() {
    static_step_ = 0;
    pg::invalidate_fields(cells_, 9);
}

// ---------------------------------------------------------------------------------------
// Trigger (PD offers and FC modes in one list): src/ui/ui_trigger_page.cpp.
// ---------------------------------------------------------------------------------------

// ---------------------------------------------------------------------------------------
// The K2 page: identity, settings, Display, Home boxes, Memory, System (Diag), Boot info
// ---------------------------------------------------------------------------------------

namespace {
int rotation_choice(const Ui &ui) {
    return ui.rotation_locked() ? 1 + ui.target_rotation() : 0;   // the turn lands a tick later: two quick OKs still step twice
}

enum class K2Row : uint8_t {
    UsbLink,
    Autorotate,
    RotateButtons,
    Smoothing,
    ChargerTest,
    LongBack,
    HeadDisplay, Brightness, DimAfter, ScreenOff,
    HeadBoxes, Box1, Box2, Box3, ResetBoxes,
    HeadMemory, MemFirst, MemLast = MemFirst + memstat::kRows - 1, Scrub,
    HeadSystem, UsbState, Resets, Isrs, LogSent, LogDropped, Fusb, Rx, PollGap, Meter, Model,
    BootInfo,
    Count
};
constexpr int kK2Rows = static_cast<int>(K2Row::Count);
// The page's public constants must follow the enum.
static_assert(kK2Rows == SettingsPage::kRows);
static_assert(static_cast<int>(K2Row::ChargerTest) == SettingsPage::kCtRow);
static_assert(static_cast<int>(K2Row::LongBack) == SettingsPage::kLongBackRow);
static_assert(static_cast<int>(K2Row::Brightness) == SettingsPage::kDisplayRow);
static_assert(static_cast<int>(K2Row::Box1) == SettingsPage::kHomeBoxesRow);
static_assert(static_cast<int>(K2Row::ResetBoxes) == SettingsPage::kResetBoxesRow);
static_assert(static_cast<int>(K2Row::MemFirst) == SettingsPage::kMemoryRow);
static_assert(static_cast<int>(K2Row::Scrub) == SettingsPage::kScrubRow);
static_assert(static_cast<int>(K2Row::UsbState) == SettingsPage::kSystemRow);
static_assert(static_cast<int>(K2Row::Fusb) == SettingsPage::kDiagRow);
static_assert(static_cast<int>(K2Row::BootInfo) == SettingsPage::kBootRow);

constexpr bool is_head(K2Row r) {
    return r == K2Row::HeadDisplay || r == K2Row::HeadBoxes || r == K2Row::HeadMemory || r == K2Row::HeadSystem;
}
constexpr bool is_box(K2Row r) { return r >= K2Row::Box1 && r <= K2Row::Box3; }
constexpr bool is_value(K2Row r) {
    return r == K2Row::Smoothing || r == K2Row::LongBack ||
           (r >= K2Row::Brightness && r <= K2Row::ScreenOff) || is_box(r);
}
constexpr bool is_toggle(K2Row r) {
    // Autorotate cycles on OK: a live -/+ editor under Rotate buttons swapped the keys at 180 under the user's thumb.
    return r == K2Row::Autorotate || r == K2Row::RotateButtons;
}
constexpr bool is_system(K2Row r) { return r >= K2Row::UsbState && r <= K2Row::Model; }

constexpr auto kRotNames = strpack::texts<"Auto", "Fixed 0", "Fixed 90", "Fixed 180", "Fixed 270">;

// One flash write per close, and none when the value came back to the stored one.
void store_prefs(const uiprefs::Prefs &p) {
    if (p != uiprefs::stored()) uiprefs::set(p);
}
}  // namespace

int SettingsPage::alias_row(Menu m) {
    switch (m) {
    case Menu::Autorotate: return static_cast<int>(K2Row::Autorotate);
    case Menu::Display: return kDisplayRow;
    case Menu::HomeBoxes: return kHomeBoxesRow;
    case Menu::Memory: return kMemoryRow;
    case Menu::Diag: return kDiagRow;
    default: return -1;
    }
}

void SettingsPage::bind_list() {
    laid_headed_ = headed();
    ctx_.rows.init(ctx_.content, list_y(), row_fn, this);
    ctx_.rows.set_count(kK2Rows);
    ctx_.rows.select(sel_);
}

void SettingsPage::enter() {
    if (editing_) commit();
    armed_at_ = 0;
    sel_ = std::clamp(sel_, 0, kK2Rows - 1);
    if (is_head(static_cast<K2Row>(sel_))) sel_++;   // a heading is never focused (the last row is not one)
    epoch_ = settings::remote_epoch;
    sample();
    bind_list();
    if (sel_ > 0 && is_head(static_cast<K2Row>(sel_ - 1))) ctx_.rows.show_from(sel_ - 1);   // a section's first row: its heading on top
    ctx_.rows.invalidate();
    static_step_ = 0;
}

// Every way off the page stores an open value (a remote page switch, long Back from the editor).
void SettingsPage::leave() {
    if (editing_) commit();
    armed_at_ = 0;
}

void SettingsPage::draw_static() {
    PaintBudget *const bg = ctx_.budget;
    if (static_step_ == 0) {
        if (bg && !bg->admit(140 * kBarH, true)) return;
        title_bar();
        bind_list();
        foot_.invalidate();
        id_sig_ = 0;
        static_step_ = 1;
    }
    if (static_step_ == 1) {
        const int16_t end = kit::list_end(list_y());
        if (!ctx_.blank && end < ctx_.content.h) {
            const int cost = static_cast<int>(ctx_.content.w) * (ctx_.content.h - end);
            if (bg && !bg->admit(cost, true, true)) return;
            gfx_fill(ctx_.content, 0, end, ctx_.content.w, static_cast<int16_t>(ctx_.content.h - end), kBg);
        }
        static_step_ = 2;
    }
}

// The K2's identity, the kit's section over y0..47: K2 and the hash chip (amber on a dirty build), the version with this
// K2's serial, then "up 1h05m  USB HID+WebUSB" (minutes, so it repaints once a minute).
void SettingsPage::paint_identity() {
    const std::string_view ver(kFwVersion);
    const std::size_t d1 = ver.find('-'), d2 = d1 == std::string_view::npos ? d1 : ver.find('-', d1 + 1);
    kit::Ident id;
    id.name = "K2";
    id.head.put(ver.substr(0, d2));
    id.side.fmt<"serial %s">(device_serial::text(device_serial::value()).data());
    if (d2 != std::string_view::npos) {
        std::string_view hash = ver.substr(d2 + 1);
        const std::size_t d3 = hash.find('-');
        id.add(hash.substr(0, d3), d3 == std::string_view::npos ? kit::Ident::Plain : kit::Ident::Warn);
    }
    const uint32_t up_min = ctx_.now / 60000u;
    StrBuf<40> line;
    line.fmt<"up ">();
    if (up_min >= 60) {
        line.fmt<"%uh">(up_min / 60);
        if (up_min % 60 < 10) line.put_char('0');
    }
    line.fmt<"%um  USB %s">(up_min % 60, usbcfg::describe(usbcfg::current));   // this boot's mode, the words the USB Link note uses
    kit::id_line_put(id.line, line.view());
    kit::paint_ident(ctx_.content, id, false, id_sig_, ctx_.budget, kit::kBelowBar);
}

namespace {
// Out of line: the Snapshot lives only while the record is written, not under the Share page's paint.
[[gnu::noinline]] std::size_t boot_info_record(std::span<std::uint8_t> buf) {
    bootinfo::Snapshot snap;
    bootinfo::collect(snap);
    return bootinfo::format(snap, {reinterpret_cast<char *>(buf.data()), bootinfo::kQrMax + 1});
}
}  // namespace

// Boot info: the K2B1 record (the boot screen's QR) of this boot, shared as QR codes.
bool SettingsPage::share_boot_info() {
    std::span<std::uint8_t> buf = ctx_.ui->share_buffer();
    if (buf.size() < bootinfo::kQrMax + 1) return false;
    const std::size_t len = boot_info_record(buf);
    return ctx_.ui->open_share(qrshare::Type::BootInfo, qrshare::kSchemaBootInfo, "Boot info", len, ctx_.now);   // k2-plain: share title is memcpy'd
}

// The newest log entries as QR codes (k2/core/binlog.hpp): long OK on a System row.
bool SettingsPage::share_log() {
    std::span<std::uint8_t> buf = ctx_.ui->share_buffer();
    if (buf.size() <= qrshare::records::kLogHeadMax) return false;
    std::uint32_t base = 0;
    bool older = false;
    const std::size_t n = usb::log_bin(buf.subspan(qrshare::records::kLogHeadMax), base, older);
    const std::size_t len = qrshare::records::log(kGitHash, systick::millis(), base, older, n, buf);
    return ctx_.ui->open_share(qrshare::Type::Log, qrshare::kSchemaLog, "Log", len, ctx_.now);
}

void SettingsPage::sample() {
    const usb::StatsSnapshot u = usb::stats_snapshot();
    live_.resets = u.resets; live_.isrs = u.isrs;
    live_.log_sent = u.log_sent; live_.log_dropped = u.log_dropped;
    live_.poll_gap_max = u.poll_gap_max;
    live_.configured = usb::configured();
    live_.rx_count = fusb302::rx_count();
    live_.cc = fusb302::active_cc();
    mem_ = memstat::snapshot();   // the cached figures; the main loop refreshes them
}

// Row i: the name, its value at the right (dim; On green; a fault amber or red), a chevron on a row that opens a page, the
// boxed value of the open editor row, and on the focused row a note only where it says what a value means or what to do.
// Everything is read live, so the rows keep no value text of their own beyond the one row being built.
void SettingsPage::row_fn(void *ctx, int i, bool focused, kit::RowSpec &out) {
    using namespace std::string_view_literals;
    static constexpr auto kTitles = strpack::texts<
        "USB Link", "Autorotate", "Rotate buttons",
        "Smoothing", "Scan setup", "Long Back",
        "DISPLAY", "Brightness", "Dim after", "Screen off",
        "HOME BOXES", "Box 1", "Box 2", "Box 3", "Reset boxes",
        "MEMORY", "", "", "", "", "", "", "", "", "", "Scrub storage",
        "SYSTEM", "PC link", "Resets", "ISRs", "Log sent", "Log dropped", "FUSB302", "RX", "Poll gap",
        "Meter", "Model",
        "Boot info">;
    static constexpr auto kPresets = strpack::texts<"Off", "Low", "Medium", "High">;
    static constexpr auto kPresetNotes = strpack::texts<"Raw readings", "Light calming", "Balanced", "Steady, slower">;
    // The Charger test row's note: what its page holds (the help window there explains each value).
    static constexpr const char *kCtNote = K2_P("Level, sweep, AFC/FCP, wake");
    static_assert(fits_px_p(kLabelAdv, kCtNote, kit::kNoteMaxPx), "the Charger test note is wider than the row note");
    const auto *self = static_cast<const SettingsPage *>(ctx);
    const auto row = static_cast<K2Row>(i);
    const bool mem = row >= K2Row::MemFirst && row <= K2Row::MemLast;
    if (mem) strpack::assign_sv(out.text, memstat::row_label(static_cast<memstat::Row>(i - static_cast<int>(K2Row::MemFirst))));
    else strpack::assign_sv(out.text, kTitles[i]);
    if (is_head(row)) {   // a group heading under a 2 px divider (as Tools' PD / OTHER)
        out.section_before = out.head = true;
        return;
    }
    out.tail_edit = focused && self->editing_;
    const std::span<char> tb(self->tail_, sizeof self->tail_);
    const idle::Config &disp = idle_hw::config();
    // The tail after the switch: a constant (possibly packed) word used in place, or a runtime text copied into the row's
    // buffer; color goes with either.
    std::string_view word;
    StrBuf<24> t;
    std::uint16_t color = kDim;
    switch (row) {
    case K2Row::UsbLink:
        out.chevron = true;
        // The truth the USB Link page shows: this boot's mode against the stored one (its "Replug to apply" footer).
        self->usb_note_ = usbcfg::link_note(usbcfg::current, usbcfg::stored());
        out.note = self->usb_note_.view();
        break;
    case K2Row::Autorotate: {
        strpack::assign_sv(out.tail, kRotNames[rotation_choice(*self->ctx_.ui)]);
        break;
    }
    case K2Row::RotateButtons: {
        const bool on = self->ctx_.ui->rotate_buttons();
        word = on ? "On"sv : "Off"sv;
        if (on) color = kOk;
        break;
    }
    case K2Row::Smoothing: {
        const auto p = static_cast<unsigned>(power::smoothing_preset());
        const unsigned idx = p < smoothing::kPresetCount ? p : 0;
        strpack::assign_sv(out.tail, kPresets[idx]);
        strpack::assign_sv(out.note, kPresetNotes[idx]);
        break;
    }
    case K2Row::ChargerTest:   // Test level, Sweep step, Huawei/Samsung, Wake port: their own page
        out.chevron = true;
        strpack::assign_sv(out.note, kCtNote);
        break;
    case K2Row::LongBack:   // the ring view's long Back target (ring::view_key)
        strpack::assign_sv(out.tail, ring::name(ring::sanitize_target(self->ctx_.keep.long_back)));
        break;
    case K2Row::Brightness: out.tail = {tb.data(), uidisp::format_percent(tb, disp.brightness)}; break;
    case K2Row::DimAfter: out.tail = {tb.data(), uidisp::format_span(tb, disp.dim_after_s, false)}; break;
    case K2Row::ScreenOff: out.tail = {tb.data(), uidisp::format_span(tb, disp.off_after_s, false)}; break;
    case K2Row::Box1: case K2Row::Box2: case K2Row::Box3:
        strpack::assign_sv(out.tail, home::box_short_name(self->ctx_.keep.home_boxes[static_cast<std::size_t>(i - static_cast<int>(K2Row::Box1))]));
        break;
    case K2Row::ResetBoxes:   // kit ActionCell in a row: the first OK arms (the amber RESET? pill), the second resets
        if (self->armed_at_) {
            out.tail = K2_PSV("RESET?");
            out.tail_color = kSpotInk;
            out.tail_tint = kCaution;
        }
        break;
    case K2Row::Scrub: case K2Row::BootInfo: break;
    case K2Row::UsbState: {
        const usbcfg::Setting u = usbcfg::current;
        if (!u.hid && !u.net && !u.webusb) word = "off";   // the user turned USB off: nothing to configure
        else if (self->live_.configured) word = K2_PSV("ready");
        else word = K2_PSV("not configured"), color = kCaution;
        break;
    }
    case K2Row::Resets: t.put_u32(self->live_.resets); break;
    case K2Row::Isrs: t.put_u32(self->live_.isrs); break;
    case K2Row::LogSent: t.put_u32(self->live_.log_sent); break;
    case K2Row::LogDropped:
        t.put_u32(self->live_.log_dropped);
        if (self->live_.log_dropped) color = kCaution;
        break;
    case K2Row::Fusb: {
        // The last VCONN trip (the PD chip cut VCONN; cleared by the next VCONN cable read) holds after the subsystem faults.
        const uint8_t id = fusb302::device_id();
        const pd::VconnFault vf = fusb302::vconn_fault();
        if (id == 0) word = K2_PSV("no answer");
        else if (vf == pd::VconnFault::Ocp) word = K2_PSV("VCONN trip");
        else if (vf == pd::VconnFault::OverTemp) word = K2_PSV("chip hot");
        else { t.fmt<"ID 0x%x2">(id); break; }
        color = kError;
        break;
    }
    case K2Row::Rx:
        rx_row_text(self->live_.rx_count, self->live_.cc, t);
        break;
    case K2Row::PollGap: t.fmt<"%ums">(self->live_.poll_gap_max); break;
    case K2Row::Meter: {
        const bool on = self->ctx_.pm_online;
        if (on) strpack::assign_sv(out.tail, power::name(power::chip()));
        else if (home::meter_starting(on, self->ctx_.now)) word = "wait";   // still being found: not yet an error
        else word = K2_PSV("missing"), color = kError;
        break;
    }
    case K2Row::Model: model_row_text(t); break;
    default: {   // a Memory row: the compact value; FS free takes the exception colour and says what to do
        const auto r = static_cast<memstat::Row>(i - static_cast<int>(K2Row::MemFirst));
        out.tail = {tb.data(), memstat::row_short(r, self->mem_, tb)};
        const memstat::Level lv = memstat::row_level(r, self->mem_);
        out.tail_color = lv == memstat::Level::Error ? kError : lv == memstat::Level::Caution ? kCaution : kDim;
        if (lv != memstat::Level::Ok)
            out.note = {self->note_, memstat::footer_text(self->mem_, std::span<char>(self->note_, sizeof self->note_))};
        break;
    }
    }
    if (!t.empty()) {
        const std::size_t n = std::min<std::size_t>(t.size(), tb.size());
        std::copy_n(t.c_str(), n, tb.data());
        word = {tb.data(), n};
    }
    if (!word.empty()) {
        out.tail = word;
        out.tail_color = color;
    }
}

void SettingsPage::sync_stored() {
    if (epoch_ == settings::remote_epoch) return;   // the remote wrote a row: paint them again
    epoch_ = settings::remote_epoch;
    ctx_.rows.invalidate();
}

void SettingsPage::update(uint32_t now_ms) {
    PaintBudget *const bg = ctx_.budget;
    sync_stored();
    if (armed_at_ && now_ms - armed_at_ >= Ui::kConfirmWindowMs) disarm();
    title_badge(false);
    if (bg && bg->more) return;
    if (laid_headed_ != headed()) {   // the cursor crossed DISPLAY: the header goes or comes back, the rows move
        bind_list();
        ctx_.rows.invalidate();
        id_sig_ = 0;
        kit::fill_list_gap(ctx_.content, list_y());
    }
    if (headed()) paint_identity();
    if (bg && bg->more) return;
    ctx_.rows.select(sel_);
    ctx_.rows.draw(ctx_.now, bg);
}

void SettingsPage::move(int dir) {
    int n = sel_;
    do n += dir;
    while (n >= 0 && n < kK2Rows && is_head(static_cast<K2Row>(n)));
    if (n >= 0 && n < kK2Rows) sel_ = n;
}

int SettingsPage::value_count() const {
    switch (static_cast<K2Row>(sel_)) {
    case K2Row::Smoothing: return smoothing::kPresetCount;
    case K2Row::LongBack: return ring::kCount;
    case K2Row::DimAfter: return static_cast<int>(uidisp::kDimAfter.size());
    case K2Row::ScreenOff: return static_cast<int>(uidisp::kOffAfter.size());
    case K2Row::Box1: case K2Row::Box2: case K2Row::Box3: return static_cast<int>(home::BoxKind::Count);
    default: return 0;   // Brightness steps by uidisp, not by index
    }
}

int SettingsPage::value_index() const {
    const idle::Config &c = idle_hw::config();
    switch (static_cast<K2Row>(sel_)) {
    case K2Row::Smoothing: return static_cast<int>(power::smoothing_preset());
    case K2Row::LongBack: return static_cast<int>(ring::sanitize_target(ctx_.keep.long_back));
    case K2Row::DimAfter: return uidisp::index_of(uidisp::kDimAfter, c.dim_after_s);
    case K2Row::ScreenOff: return uidisp::index_of(uidisp::kOffAfter, c.off_after_s);
    case K2Row::Box1: case K2Row::Box2: case K2Row::Box3:
        return static_cast<int>(ctx_.keep.home_boxes[static_cast<std::size_t>(sel_ - static_cast<int>(K2Row::Box1))]);
    default: return 0;
    }
}

bool SettingsPage::can_step(int dir) const {
    if (static_cast<K2Row>(sel_) == K2Row::Brightness) return uidisp::can_step(idle_hw::config().brightness, dir);
    return kit::edit_can_step(value_index(), value_count(), dir);
}

void SettingsPage::step(int dir) {
    const auto row = static_cast<K2Row>(sel_);
    const int i = kit::edit_step(value_index(), value_count(), dir);
    idle::Config c = idle_hw::config();   // the Display rows: idle_hw keeps them and saves them itself, later
    switch (row) {
    case K2Row::Smoothing: power::set_smoothing(smoothing::preset_from_index(static_cast<unsigned>(i))); break;
    case K2Row::LongBack: ctx_.keep.long_back = static_cast<uint8_t>(i); break;   // in force at once; stored on close
    case K2Row::Brightness: c.brightness = uidisp::step_brightness(c.brightness, dir); idle_hw::set_config(c); break;
    case K2Row::DimAfter: c.dim_after_s = uidisp::kDimAfter[static_cast<std::size_t>(i)]; idle_hw::set_config(c); break;
    case K2Row::ScreenOff: c.off_after_s = uidisp::kOffAfter[static_cast<std::size_t>(i)]; idle_hw::set_config(c); break;
    case K2Row::Box1: case K2Row::Box2: case K2Row::Box3:
        ctx_.keep.home_boxes[static_cast<std::size_t>(sel_ - static_cast<int>(K2Row::Box1))] = static_cast<home::BoxKind>(i);
        ctx_.keep.boxes.reset();
        break;
    default: break;
    }
}

// The steps applied in RAM; the uiprefs record is written here, once, and only when the value differs from the stored one.
void SettingsPage::commit() {
    editing_ = false;
    switch (static_cast<K2Row>(sel_)) {
    case K2Row::Smoothing: {
        uiprefs::Prefs p = uiprefs::stored();
        p.smoothing = smoothing::preset_from_index(static_cast<uint8_t>(power::smoothing_preset()));
        store_prefs(p);
        break;
    }
    case K2Row::LongBack: ctx_.ui->set_long_back(ctx_.keep.long_back); break;
    case K2Row::Box1: case K2Row::Box2: case K2Row::Box3: ctx_.ui->set_home_boxes(ctx_.keep.home_boxes); break;
    default: break;
    }
}

void SettingsPage::disarm() { armed_at_ = 0; }

bool SettingsPage::on_event(Event e) {
    sync_stored();
    if (armed_at_ && ctx_.now - armed_at_ >= Ui::kConfirmWindowMs) disarm();   // the window ran out before this key
    const auto row = static_cast<K2Row>(sel_);
    const kit::EditKey k = kit::edit_key(editing_, is_value(row), e);
    switch (k.act) {
    case kit::EditAct::Open: editing_ = true; update(ctx_.now); return true;
    case kit::EditAct::Step: step(k.dir); update(ctx_.now); return true;
    case kit::EditAct::Close: commit(); update(ctx_.now); return true;
    case kit::EditAct::Leave: commit(); return false;   // long Back: the editor closes, the page goes on to the ring
    case kit::EditAct::Swallow: return true;
    case kit::EditAct::None: break;
    }
    const bool confirm = armed_at_ && row == K2Row::ResetBoxes && e.press == Press::Short && e.button == Button::Ok;
    if (armed_at_ && !confirm) disarm();   // any other key disarms (kit ActionCell)
    if (e.press == Press::Long && e.button == Button::Ok && is_system(row)) return share_log();
    if (e.press != Press::Short) return false;
    if (e.button == Button::Plus || e.button == Button::Minus) {
        move(e.button == Button::Plus ? 1 : -1);
        update(ctx_.now);
        return true;
    }
    if (e.button != Button::Ok) return false;
    if (is_toggle(row)) {
        if (row == K2Row::Autorotate) {   // Auto, Fixed 0 .. Fixed 270, wrapping; applied and stored at once
            const int c = (rotation_choice(*ctx_.ui) + 1) % static_cast<int>(std::size(kRotNames));
            ctx_.ui->configure_rotation(c == 0, c == 0 ? 0 : static_cast<uint8_t>(c - 1));
        } else {   // RotateButtons
            ctx_.ui->set_rotate_buttons(!ctx_.ui->rotate_buttons());   // stores it with the orientation
        }
    } else {
        switch (row) {
        case K2Row::UsbLink: ctx_.ui->push_menu(Menu::UsbLink, ctx_.now); return true;
        case K2Row::ChargerTest: ctx_.ui->push_menu(Menu::CtSettings, ctx_.now); return true;
        case K2Row::ResetBoxes:
            if (confirm) {
                disarm();
                ctx_.ui->set_home_boxes(home::kDefaultBoxes);
            } else {
                armed_at_ = ctx_.now ? ctx_.now : 1;
            }
            break;
        case K2Row::Scrub: {
            std::uint32_t erased = 0;
            if (!memstat::scrub_storage(erased)) {
                ctx_.toast.show(FooterTone::Error, K2_PSV("Scrub failed"), ctx_.now);
            } else if (erased == 0) {
                ctx_.toast.show(FooterTone::Ok, K2_PSV("Storage clean"), ctx_.now);
            } else {
                StrBuf<24> msg;
                msg.fmt<"Scrubbed %u%s">(erased, erased == 1 ? K2_R(" block") : K2_R(" blocks"));
                ctx_.toast.show(FooterTone::Ok, msg.view(), ctx_.now);
            }
            break;
        }
        case K2Row::BootInfo: share_boot_info(); return true;
        default: return true;   // a read-only row: OK does nothing
        }
    }
    update(ctx_.now);
    return true;
}

Strip SettingsPage::labels() const {
    const auto row = static_cast<K2Row>(sel_);
    Strip l = base_labels();
    if (editing_) return kit::edit_strip(l, can_step(-1), can_step(1));
    l = list_strip(l, sel_, kK2Rows);
    l[Button::Ok] = is_toggle(row) ? sl::Toggle : is_value(row) ? sl::Set : row == K2Row::UsbLink || row == K2Row::ChargerTest ? sl::Open
                  : row == K2Row::ResetBoxes ? (armed_at_ ? sl::Confirm : sl::Reset) : row == K2Row::Scrub ? sl::Scrub
                  : is_system(row) ? sl::ShareLong : row == K2Row::BootInfo ? sl::Share : sl::None;
    return l;
}

// ---------------------------------------------------------------------------------------
// Ring position 7 TOOLS: charger tools (Scan protocols, Trigger, PD Limit, PD Spec, PD Stress) and Other tools (Battery, ...)
// ---------------------------------------------------------------------------------------

int ToolsPage::items() const { return bench::tools().n + kLimRows; }   // Scan protocols, Trigger, PD Limit (K2_PDLIMIT=1), then the remaining tools
static_assert(ToolsPage::tool_index(0) == 0 && ToolsPage::tool_index(ToolsPage::kPdItems) == bench::kToolsPdBase,
              "the Tools list maps around the PD Limit row only when it is built");
int ToolsPage::rows() const { return items() + 2; }             // +2 non-selectable section header rows (CHARGER, OTHER)

void ToolsPage::enter() {
    view_ = View::List;
    edit_ = Edit::None;
    title_ = &rail::kTools;
    sel_ = std::clamp(sel_, 0, items() - 1);
#if K2_PDLIMIT
    seen_ = fusb302::limit_status().state;   // a give-up while elsewhere shows on the Charger slice, not as a late result
#endif
}

kit::OppRailSpec ToolsPage::opp_rail() const {
#if K2_PDLIMIT
    if (view_ != View::List) return {rail::kLimit, 2, static_cast<uint8_t>(view_ == View::Confirm), kit::OppTelemetry::Vaw};
#endif
    return {rail::kTools, 0, 0, kit::OppTelemetry::Vaw};
}

#if K2_PDLIMIT
// A view change repaints the body: the List is a RowList, the limit views paint their grid.
void ToolsPage::show(View v) {
    view_ = v;
    edit_ = Edit::None;
    drop_confirm();
    title_ = v == View::List ? &rail::kTools : &rail::kLimit;
    if (!ctx_.blank) pg::clear_body(ctx_.content, kit::kBelowBar);
    title_bar();
    if (v == View::List) {
        pick_list_init(&ToolsPage::row_fn, rows(), sel_);
    } else {
        ctx_.rows.detach();
    }
    invalidate();
    update(ctx_.now);
}
#endif  // K2_PDLIMIT

void ToolsPage::draw_static() {
    title_bar();
#if K2_PDLIMIT
    lim_inval();
#endif
    if (view_ == View::List) pick_list_init(&ToolsPage::row_fn, rows(), sel_);
}

#if K2_PDLIMIT
// The PD Limit row of the Tools list: the armed limit's label as its tail, Off without one.
void ToolsPage::list_limit_row(bool focused, kit::RowSpec &out) const {
    namespace tx = text::tools;
    const pd::LimStatus &s = fusb302::limit_status();
    const bool armed = s.state != pd::LimState::Off;
    out.text = tx::kLimName;   // no chevron: the kit paints it instead of the tail
    tail_.clear();
    if (armed) {
        char lb[pd::kLimLabelMax + 1]{};
        const std::size_t ln = pd::lim_label(s.cfg, lb);
        tail_.put(std::string_view{lb, ln});
        out.tail_color = kCaution;
    } else {
        tail_.put(tx::kLimOff);
    }
    out.tail = tail_.view();
    if (focused) {
        if (armed) {
            note_.set<"%s%s">(tx::kLimNoteAbove, tail_.c_str());
            out.note = note_.view();
        } else {
            out.note = tx::kLimNoteOff;
        }
    }
}
#endif  // K2_PDLIMIT
void ToolsPage::row_fn(void *ctx, int index, bool focused, kit::RowSpec &out) {
    auto *self = static_cast<ToolsPage *>(ctx);
    if (index == 0 || index == kPdItems + 1) {
        out.section_before = (index > 0);
        out.marker = kit::Marker::None;
        out.text = index == 0 ? text::tools::kSecCharger : text::tools::kSecOther;
        out.head = true;
        return;
    }
    const int item = row_to_item(index);
#if K2_PDLIMIT
    if (item == kLimitRow) {
        self->list_limit_row(focused, out);
        return;
    }
#endif
    const bench::Acts b = bench::tools();
    const int ti = tool_index(item);
    if (ti < 0 || ti >= b.n) return;
    const bench::Act &a = b.a[ti];
    strpack::assign_sv(out.text, a.name);
    const SetupState ss = setup_state(self->ctx_);
    const Readiness rd = a.kind == bench::ActKind::Tool ? tool_readiness(a.arg, ss, self->ctx_.pm_online) : Readiness{};
    if (rd.level == ToolLevel::Blocked) {
        out.text_color = kInk3;
        strpack::assign_sv(out.tail, rd.tag);
        out.tail_color = kInk3;
        out.chevron = false;
    } else {
        if (rd.level == ToolLevel::Caution) {
            strpack::assign_sv(out.tail, rd.tag);
            out.tail_color = kCaution;
        }
        out.chevron = rd.level != ToolLevel::Caution;
    }
    if (focused) {
        strpack::assign_sv(out.note, (rd.level != ToolLevel::Ready && rd.reason && rd.reason[0]) ? rd.reason : bench::act_hint(a));
    }
}

void ToolsPage::update(uint32_t) {
    title_badge(false);
#if K2_PDLIMIT
    limit_edge();
    if (view_ != View::List) {
        lim_paint();
        return;
    }
#endif
    sel_ = std::clamp(sel_, 0, items() - 1);
    if (sel_ == 0 && ctx_.rows.state().offset > 0) ctx_.rows.restart();
    ctx_.rows.set_count(rows());
    ctx_.rows.select(visual_row(sel_));
    ctx_.rows.draw(ctx_.now, ctx_.budget);
}

bool ToolsPage::on_event(Event e) {
    if (e.press != Press::Short) return false;
#if K2_PDLIMIT
    if (view_ != View::List) return lim_event(e.button);
#endif
    if (e.button == Button::Plus || e.button == Button::Minus) {
        sel_ = std::clamp(sel_ + (e.button == Button::Plus ? 1 : -1), 0, items() - 1);
        update(ctx_.now);
        return true;
    }
    if (e.button != Button::Ok) return false;
#if K2_PDLIMIT
    if (sel_ == kLimitRow) {
        const pd::LimStatus &s = fusb302::limit_status();
        if (s.state != pd::LimState::Off) {
            draft_ = s.cfg;
            ctx_.keep.lim_keep_cut = s.cfg.keep_cut;
        } else {
            draft_ = pd::LimConfig{};
            draft_.keep_cut = ctx_.keep.lim_keep_cut;
        }
        lrow_ = 0;
        show(View::Limit);
        if (!lim_caps()) ctx_.toast.show(FooterTone::Info, text::tools::kLimToastNoOffers, ctx_.now);
        return true;
    }
#endif
    const bench::Acts b = bench::tools();
    const int ti = tool_index(sel_);
    if (ti >= 0 && ti < b.n) open_bench_act(*ctx_.ui, b.a[ti], ctx_.now);
    return true;
}

Strip ToolsPage::labels() const {
#if K2_PDLIMIT
    if (view_ != View::List) return lim_labels();
#endif
    Strip l = list_strip(base_labels(), sel_, items());
    const bench::Acts b = bench::tools();
    bool blocked = false;
    const int ti = tool_index(sel_);
    if (sel_ != kLimitRow && ti >= 0 && ti < b.n && b.a[ti].kind == bench::ActKind::Tool)
        blocked = tool_readiness(b.a[ti].arg, setup_state(ctx_), ctx_.pm_online).level == ToolLevel::Blocked;
    l[Button::Ok] = sel_ == kLimitRow ? sl::Open : sl::dim_if(sl::Open, blocked);
    return l;
}

// ---------------------------------------------------------------------------------------
// USB link submenu (what enumerates at the next boot)
// ---------------------------------------------------------------------------------------

namespace {
constexpr int kUlRows = usbcfg::rows();   // 1 without the network function (K2_NET=0) and the WebUSB transport (K2_WEBUSB=0)
constexpr usbcfg::Row ul_row(int i) { return usbcfg::row_at(i); }
struct UlMeta { const char *name, *hint; };
constexpr UlMeta kUlMeta[3] = {
    {"HID", K2_P("logs and remote")},
    {K2_P("Network"), K2_P("web 192.168.7.1")},
    {K2_P("WebUSB"), K2_P("web + remote")},
};
bool ul_on(const usbcfg::Setting &s, usbcfg::Row r) {
    switch (r) {
        case usbcfg::Row::Hid: return s.hid;
        case usbcfg::Row::Net: return s.net;
        case usbcfg::Row::Webusb: return s.webusb;
    }
    return false;
}
}  // namespace

void UsbLinkPage::enter() {
    pending_ = usbcfg::stored();
    epoch_ = settings::remote_epoch;
    sel_ = 0;
}

void UsbLinkPage::draw_static() {
    pick_list_init(row_fn, kUlRows, sel_);
    foot_.invalidate();
}

// One row per USB function: the name, ON / OFF at the right and, focused, what it carries.
void UsbLinkPage::row_fn(void *ctx, int i, bool, kit::RowSpec &out) {
    using namespace std::string_view_literals;
    const auto *self = static_cast<const UsbLinkPage *>(ctx);
    const usbcfg::Row r = ul_row(i);
    const UlMeta &m = kUlMeta[static_cast<unsigned>(r)];
    const bool on = ul_on(self->pending_, r);
    strpack::assign_sv(out.text, m.name);
    out.tail = on ? "On"sv : "Off"sv;
    out.tail_color = on ? kOk : kDim;
    if (usbcfg::same_mode(self->pending_, usbcfg::current)) strpack::assign_sv(out.note, m.hint);
    else out.note = K2_PSV("Replug to apply");
}

void UsbLinkPage::sync_stored() {
    if (epoch_ == settings::remote_epoch) return;   // the remote wrote the next-boot mode
    pending_ = usbcfg::stored();
    epoch_ = settings::remote_epoch;
    ctx_.rows.invalidate();
}

void UsbLinkPage::update(uint32_t) {
    sync_stored();
    title_badge(false);
    ctx_.rows.select(sel_);
    ctx_.rows.draw(ctx_.now, ctx_.budget);
}

bool UsbLinkPage::on_event(Event e) {
    if (e.press != Press::Short) return false;
    sync_stored();
    if (e.button == Button::Plus || e.button == Button::Minus) {
        sel_ = std::clamp(sel_ + (e.button == Button::Plus ? 1 : -1), 0, kUlRows - 1);   // stops at the ends, as every list
        update(ctx_.now);
        return true;
    }
    if (e.button == Button::Ok) {
        const usbcfg::Setting n = usbcfg::toggle(pending_, ul_row(sel_));
        if (usbcfg::set(n)) pending_ = n;   // flash refused: keep showing what is stored
        update(ctx_.now);
        return true;
    }
    return false;
}

Strip UsbLinkPage::labels() const {
    Strip l = list_strip(base_labels(), sel_, kUlRows);
    l[Button::Ok] = sl::Toggle;
    return l;
}

void UsbLinkPage::invalidate() {
    ctx_.rows.invalidate();
    foot_.invalidate();
}

// ---------------------------------------------------------------------------------------
// QR scan-test screen (see k2/ui/ui_qrtest.hpp)
// ---------------------------------------------------------------------------------------

void QrTestPage::enter() {
    const UiContext::QrTestReq r = ctx_.qrtest;   // set by the remote before the page is pushed
    version_ = r.version;
    px_ = r.px;
    quiet_ = r.quiet;
    n_ = 0;
    link_len_ = 0;
    encodes_ = 0;
    code_n_ = 0;   // a new request: nothing in the arena is ours
    painted_ = false;
}

void QrTestPage::draw_static() {
    // Nothing here: the code is drawn in update(), which runs after draw_panel(), so it covers the button strip
    // (chrome hidden while the test screen is shown). The erase pass replays update() the same way.
}

void QrTestPage::update(uint32_t) {
    if (!painted_) paint();
}

void QrTestPage::paint() {
    ContentViewport::Pause unscaled;   // the code is drawn in panel pixels over the whole 240x240
    struct PaintWork {
        union {
            std::uint8_t temp[qrtest::kWsBufLen];
            std::uint16_t line[qrview::kPanelPx];
        };
        std::uint8_t code[qrtest::kWsBufLen];
    };
    static_assert(sizeof(PaintWork) <= scratch::kSize, "qrtest paint fits the scratch arena");
    scratch::Lease lease(K2_R("qrtest"));
    auto &pw = scratch::as<PaintWork>();
    const std::uint16_t key = static_cast<std::uint16_t>((version_ << 8) | (px_ & 0xFF));
    const bool kept = code_n_ != 0 && code_key_ == key && scratch::epoch() == code_epoch_ + 1;
    if (kept) {
        n_ = code_n_;
    } else {
        link_len_ = qrtest::build_link(version_, px_, std::span<char>(reinterpret_cast<char*>(pw.temp), qrtest::kWsBufLen));
        n_ = link_len_ != 0 && version_ >= qrtest::kVersionMin && version_ <= qrtest::kMaxShownVersion
                 ? qr::encode_placed(pw.code, pw.temp, link_len_, version_)
                 : 0;
        encodes_++;
    }
    code_epoch_ = scratch::epoch();
    code_key_ = key;
    code_n_ = static_cast<std::uint8_t>(n_ > 0 && n_ < 256 ? n_ : 0);
    lcd::fill(qrview::kWhite);   // the whole panel, button strip included (erase pass: to the background)
    if (n_ != 0)
        qrview::draw_code_raw_in(qrview::Area{}, pw.code, n_, 0, px_, pw.line, quiet_, px_);
    painted_ = true;
}

bool QrTestPage::on_event(Event) {
    return false;   // every button is declined: a short BACK pops the page (the Ui does it)
}

Strip QrTestPage::labels() const {
    Strip l = base_labels();
    l[Button::Ok] = l[Button::Minus] = l[Button::Plus] = sl::None;
    return l;
}

}  // namespace k2
