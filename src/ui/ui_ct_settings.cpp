// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Charger test settings (CtSettingsPage, k2/ui/ui_pages.hpp): one-line rows (Test level, Sweep step, Then PD Spec when PD Spec is
// built, Huawei/Samsung, Wake port) over the kit help window. Opened from the K2
// page's Charger test row and from the charger test's Tests > Settings; Back pops to whichever opened it.
#include "k2/ui/ui_pages.hpp"

#include "k2/chargertest/charger_test.hpp"
#include "k2/chargertest/sweep.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/ui/settings_set.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/uiprefs.hpp"
#include "k2/ui/value_edit.hpp"

#include <string_view>

namespace k2 {

namespace {
using Row = CtSettingsPage::Row;
namespace ct = charger_test;

// The -/+ order (the stored numbers run in another order): small to large, coarse to fine.
constexpr uint8_t kLevelOrder[ct::kLevelCount] = {static_cast<uint8_t>(ct::Level::Light), static_cast<uint8_t>(ct::Level::Medium),
                                                  static_cast<uint8_t>(ct::Level::Deep)};
constexpr uint8_t kDepthOrder[ctsweep::kDepthCount] = {
    static_cast<uint8_t>(ctsweep::Depth::Step200), static_cast<uint8_t>(ctsweep::Depth::Step100), static_cast<uint8_t>(ctsweep::Depth::Phone),
    static_cast<uint8_t>(ctsweep::Depth::Step20)};
int order_of(const uint8_t *order, int n, uint8_t v) {
    for (int i = 0; i < n; i++)
        if (order[i] == v) return i;
    return -1;
}

constexpr const char *kNames[CtSettingsPage::kRows] = {K2_P("Test level"), K2_P("Sweep step"),
#if K2_PDSPEC
                                                       K2_P("Then PD Spec"),
#endif
                                                       K2_P("Huawei/Samsung"), K2_P("Wake port")};
constexpr const char *kDeepOnly = K2_P("Deep only");                    // Then PD Spec's value while Test level is not Deep
constexpr const char *kDeepOnlyToast = K2_P("Deep only. Set Test level");   // OK on it then (toast: [state]. [action])
constexpr const char *kLevelWords[ct::kLevelCount] = {K2_P("Light"), K2_P("Medium"), "Deep"};   // kLevelOrder
constexpr const char *kOnOff[2] = {"Off", "On"};

// What the shown value does, checked against the code: charger_test.hpp with_level (Light keeps VBUS at 5 V, Deep adds the
// PPS / AVS deep sweeps over every APDO), sweep.hpp Depth and kWinMv, the legacy families the switch hides, fusb302 set_idle_wake.
struct Text { const char *l[kit::kHelpLines]; uint8_t n; };
constexpr Text kLevelHelp[ct::kLevelCount] = {   // kLevelOrder
    {{K2_P("Reads what the charger"), K2_P("offers. VBUS stays at 5V.")}, 2},
    {{K2_P("Asks for each advertised"), K2_P("voltage once and checks it.")}, 2},
    {{K2_P("Runs Medium, then sweeps"), K2_P("PPS/AVS over every APDO."), K2_P("Takes longest. Keep the port"), K2_P("free of any load.")}, 4},
};
constexpr Text kDepthHelp[ctsweep::kDepthCount] = {   // kDepthOrder
    {{K2_P("Deep sweeps step 200mV."), K2_P("This is the fastest sweep.")}, 2},
    {{K2_P("Deep sweeps step 100mV on"), K2_P("PPS and AVS.")}, 2},
    {{K2_P("Steps 100mV, 20mV on PPS in"), K2_P("6.8-11V and 12.5-19V, where"), K2_P("phones fast-charge. One run"),
      K2_P("per window, on the best APDO.")}, 4},
    {{K2_P("Steps 20mV on PPS, 100mV on"), K2_P("AVS. It is the slowest and"), K2_P("finds small tracking breaks.")}, 3},
};
constexpr Text kUnitsHelp[2] = {
    {{K2_P("The test leaves out AFC,"), K2_P("FCP and SCP.")}, 2},
    {{K2_P("Adds AFC (Samsung), FCP and"), K2_P("SCP (Huawei) to the test.")}, 2},
};
constexpr Text kWakeHelp[2] = {
    {{K2_P("Refresh or a test wakes a"), K2_P("sleeping charger.")}, 2},
    {{K2_P("At idle the top port holds"), K2_P("Rd on a line that reads a"), K2_P("sleeping charger, so it"), K2_P("wakes on its own.")}, 4},
};
#if K2_PDSPEC
// Then PD Spec, checked against the code: ChargerTestSession::chain_spec (spec_chain::decide: a Deep run that completed) starts
// PdSpecSession::start_chained (every family) once the card is stored; the run's save path keeps it on the charger's card.
constexpr Text kSpecHelp[2] = {
    {{K2_P("PD Spec runs alone, from"), K2_P("Tools > PD Spec.")}, 2},
    {{K2_P("After a Deep test completes,"), K2_P("PD Spec runs on the same"), K2_P("charger; its run is kept on"), K2_P("the charger's card.")}, 4},
};
constexpr Text kSpecDeepOnly[1] = {{{K2_P("Runs PD Spec after a test."), K2_P("Set Test level to Deep"), K2_P("to use it.")}, 3}};
#endif
static_assert(ctsweep::kWinMv[0][0] == 6800 && ctsweep::kWinMv[0][1] == 11000 && ctsweep::kWinMv[1][0] == 12500 &&
              ctsweep::kWinMv[1][1] == 19000, "the Phone help names the phone windows");

template <std::size_t N>
constexpr bool all_fit(const Text (&t)[N]) {
    for (const Text &x : t)
        for (int i = 0; i < x.n; i++)
            if (!fits_px_p(kLabelAdv, x.l[i], kit::kHelpMaxPx)) return false;
    return true;
}
static_assert(all_fit(kLevelHelp) && all_fit(kDepthHelp) && all_fit(kUnitsHelp) && all_fit(kWakeHelp), "a help line is wider than the window");
#if K2_PDSPEC
static_assert(all_fit(kSpecHelp) && all_fit(kSpecDeepOnly), "a help line is wider than the window");
// Then PD Spec's head and row carry the 9-cell "Deep only": the head "Then PD Spec: Deep only", the row's name beside it unboxed
// (a toggle never opens the editor).
static_assert(fits_px_p(kLabelAdv, kNames[static_cast<int>(Row::SpecAfter)], kit::kHelpMaxPx - 11 * static_cast<int>(kLabelAdv)),
              "the Then PD Spec help head is wider than the window");
static_assert(fits_px_p(kSmallAdvPx, kNames[static_cast<int>(Row::SpecAfter)], kit::kTailX - 9 * 8 - kit::kTailGap - kit::kMarkX),
              "the Then PD Spec row touches its Deep only tail");
static_assert(fits_px_p(kLabelAdv, kDeepOnlyToast, kToastTextPx), "the Deep only toast is wider than the pill");
#endif
// The head: the longest name, ": " and the longest value ("Medium") in the window.
static_assert(all_fit_p(kNames, kLabelAdv, kit::kHelpMaxPx - 8 * static_cast<int>(kLabelAdv)), "a help head is wider than the window");
// The rows: the longest name beside an open (boxed) 6-cell value ("Medium").
static_assert(all_fit_p(kNames, kSmallAdvPx, kit::kTailX - (6 * 8 + kit::kEditPadW) - kit::kTailGap - kit::kMarkX), "a row name touches its value");
// Rows, then the help window, inside the body (the landscape map squeezes the same logical layout).
static_assert(CtSettingsPage::kHelpY + kit::kHelpH <= kFooterY, "the help window fits the body");

constexpr bool is_value(Row r) { return r == Row::Level || r == Row::Sweep; }
#if K2_PDSPEC
constexpr bool is_spec(Row r) { return r == Row::SpecAfter; }
#else
constexpr bool is_spec(Row) { return false; }
#endif

void store_prefs(const uiprefs::Prefs &p) {
    if (p != uiprefs::stored()) uiprefs::set(p);   // one flash write, none when nothing changed
}
}  // namespace

void CtSettingsPage::enter() {
    if (editing_) commit();
    sel_ = 0;
    const auto stored = uiprefs::stored();
    level_ = stored.ct_level;
    depth_ = stored.sweep_depth;
    epoch_ = settings::remote_epoch;
    forget_help();
}

void CtSettingsPage::leave() {
    if (editing_) commit();
    if (!ctx_.ui->charger_test_busy()) ctx_.ui->charger_test_set_level(level_);
}

void CtSettingsPage::sync_stored() {
    if (epoch_ == settings::remote_epoch) return;   // the remote wrote a setting: take the stored copies again
    const auto stored = uiprefs::stored();
    level_ = stored.ct_level;
    depth_ = stored.sweep_depth;
    epoch_ = settings::remote_epoch;
}

void CtSettingsPage::draw_static() {
    if (!ctx_.blank) gfx_fill(ctx_.content, 0, kHelpY, ctx_.content.w, static_cast<int16_t>(ctx_.content.h - kHelpY), kBg);
    ctx_.rows.init_rows(ctx_.content, kit::kBodyY, row_fn, this, kRows);
    ctx_.rows.set_count(kRows);
    ctx_.rows.select(sel_);
    forget_help();
}

bool CtSettingsPage::deep() const { return level_ == static_cast<uint8_t>(ct::Level::Deep); }

int CtSettingsPage::value_count() const {
    return row() == Row::Level ? ct::kLevelCount : row() == Row::Sweep ? static_cast<int>(ctsweep::kDepthCount) : 2;
}

int CtSettingsPage::value_index() const {
    switch (row()) {
    case Row::Level: return order_of(kLevelOrder, ct::kLevelCount, level_);
    case Row::Sweep: return order_of(kDepthOrder, ctsweep::kDepthCount, depth_);
#if K2_PDSPEC
    case Row::SpecAfter: return uiprefs::stored().spec_after ? 1 : 0;
#endif
    case Row::Units: return uiprefs::legacy_units_shown ? 1 : 0;
    default: return fusb302::idle_wake() ? 1 : 0;
    }
}

CtSettingsPage::Help CtSettingsPage::help() const {
    const int i = value_index();
    const char *value = nullptr;
    const Text *t = nullptr;
    switch (row()) {
    case Row::Level: {   // a stray stored level reads as Medium, the default
        const int k = i < 0 ? 1 : i;
        value = kLevelWords[k];
        t = &kLevelHelp[k];
        break;
    }
    case Row::Sweep: {   // a stray depth reads as 200 mV, the default
        const int k = i < 0 ? 0 : i;
        value = ctsweep::depth_name(static_cast<ctsweep::Depth>(kDepthOrder[k]));
        t = &kDepthHelp[k];
        break;
    }
#if K2_PDSPEC
    case Row::SpecAfter:   // the stored value stays; it shows (and acts) only while the level is Deep
        if (deep()) { value = kOnOff[i]; t = &kSpecHelp[i]; }
        else { value = kDeepOnly; t = &kSpecDeepOnly[0]; }
        break;
#endif
    case Row::Units: value = kOnOff[i]; t = &kUnitsHelp[i]; break;
    default: value = kOnOff[i]; t = &kWakeHelp[i]; break;
    }
    return {kNames[sel_], value, t->l, t->n};
}

void CtSettingsPage::row_fn(void *ctx, int i, bool focused, kit::RowSpec &out) {
    auto *self = static_cast<CtSettingsPage *>(ctx);
    const int keep = self->sel_;
    self->sel_ = i;   // help() and value_index() read the focused row: borrow it for this row
    const Help h = self->help();
    const bool blocked = is_spec(self->row()) && !self->deep();   // Then PD Spec under a level that is not Deep: dim
    const bool on = !is_value(self->row()) && !blocked && self->value_index() == 1;   // a toggle's On is green
    self->sel_ = keep;
    strpack::assign_sv(out.text, h.name);
    if (blocked) out.text_color = kDim;
    strpack::assign_sv(out.tail, h.value);
    out.tail_color = on ? kOk : kDim;
    out.tail_edit = focused && self->editing_;
}

void CtSettingsPage::update(uint32_t) {
    PaintBudget *const bg = ctx_.budget;
    sync_stored();
    ctx_.rows.select(sel_);
    ctx_.rows.draw(ctx_.now, bg);
    if (bg && bg->more) return;
    const Help h = help();
    kit::paint_help(ctx_.content, kHelpY, h.name, h.value, h.lines, h.n, help_sig_, bg);
}

void CtSettingsPage::step(int dir) {
    const int i = kit::edit_step(value_index(), value_count(), dir);
    if (row() == Row::Level) {
        level_ = kLevelOrder[i];
        if (!ctx_.ui->charger_test_busy()) ctx_.ui->charger_test_set_level(level_);
    } else {
        depth_ = kDepthOrder[i];
        if (!ctx_.ui->charger_test_busy()) ctx_.ui->charger_test_set_sweep_depth(depth_);
    }
}

void CtSettingsPage::commit() {
    editing_ = false;
    uiprefs::Prefs p = uiprefs::stored();
    if (row() == Row::Level) p.ct_level = level_;
    else if (row() == Row::Sweep) p.sweep_depth = depth_;
    store_prefs(p);
}

bool CtSettingsPage::on_event(Event e) {
    sync_stored();
    const kit::EditKey k = kit::edit_key(editing_, is_value(row()), e);
    switch (k.act) {
    case kit::EditAct::Open: editing_ = true; update(ctx_.now); return true;
    case kit::EditAct::Step: step(k.dir); update(ctx_.now); return true;
    case kit::EditAct::Close: commit(); update(ctx_.now); return true;
    case kit::EditAct::Leave: commit(); return false;   // long Back: the editor closes, the page goes on to the ring
    case kit::EditAct::Swallow: return true;
    case kit::EditAct::None: break;
    }
    if (e.press != Press::Short) return false;
    if (e.button == Button::Plus || e.button == Button::Minus) {
        const int n = sel_ + (e.button == Button::Plus ? 1 : -1);
        if (n >= 0 && n < kRows) sel_ = n;   // stops at the ends, as every list
        update(ctx_.now);
        return true;
    }
    if (e.button != Button::Ok) return false;   // Back: the page pops to its opener
    uiprefs::Prefs p = uiprefs::stored();
    if (is_spec(row())) {
        if (!deep()) {   // no silent ignore: the stored value stays, the toast says why nothing changed
            ctx_.toast.show(FooterTone::Info, kDeepOnlyToast, ctx_.now);
            return true;
        }
        p.spec_after = !p.spec_after;
    } else if (row() == Row::Units) {   // FCP, SCP and AFC leave or rejoin the presets, the Custom list and the draft
        p.legacy_units = !uiprefs::legacy_units_shown;
        uiprefs::legacy_units_shown = p.legacy_units;
        ctx_.ui->charger_test_legacy_changed();
    } else {   // the opt-in exception to "no Rd at idle"
        p.idle_wake = !fusb302::idle_wake();
        fusb302::set_idle_wake(p.idle_wake);
    }
    uiprefs::set(p);
    update(ctx_.now);
    return true;
}

Strip CtSettingsPage::labels() const {
    Strip l = base_labels();
    if (editing_) {
        const int i = value_index(), n = value_count();
        return kit::edit_strip(l, kit::edit_can_step(i, n, -1), kit::edit_can_step(i, n, 1));
    }
    l = list_strip(l, sel_, kRows);
    l[Button::Ok] = is_value(row()) ? sl::Set : sl::Toggle;
    return l;
}

}  // namespace k2
