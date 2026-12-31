// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Charger test settings (CtSettingsPage, k2/ui/ui_pages.hpp): one-line rows (Test level, Sweep step, Huawei/Samsung, Wake port)
// over the kit help window. Opened from the K2
// page's Charger test row and from the Depth row of the charger test's Review; Back pops to whichever opened it.
#include "k2/ui/ui_pages.hpp"

#include "k2/chargertest/charger_test.hpp"
#include "k2/chargertest/sweep.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/ui/settings_set.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/uiprefs.hpp"
#include "k2/ui/value_edit.hpp"

#include <iterator>
#include <string_view>

namespace k2 {

namespace {
using Row = CtSettingsPage::Row;
namespace ct = charger_test;

// The -/+ orders (the stored numbers run in others). Level: small to large.
constexpr uint8_t kLevelOrder[ct::kLevelCount] = {static_cast<uint8_t>(ct::Level::Light), static_cast<uint8_t>(ct::Level::Medium),
                                                  static_cast<uint8_t>(ct::Level::Deep)};
// Sweep step: the default 100 mV first, then the faster 200 mV, then the finest 20 mV.
// Phone retired 2026-12-19 (user): never offered; a stored one reads as 100 mV (uiprefs decode).
constexpr uint8_t kDepthOrder[] = {static_cast<uint8_t>(ctsweep::Depth::Step100), static_cast<uint8_t>(ctsweep::Depth::Step200),
                                   static_cast<uint8_t>(ctsweep::Depth::Step20)};
constexpr int kDepths = static_cast<int>(std::size(kDepthOrder));
int order_of(const uint8_t *order, int n, uint8_t v) {
    for (int i = 0; i < n; i++)
        if (order[i] == v) return i;
    return -1;
}

constexpr auto kNames = strpack::texts<"Test level", "Sweep step", "Huawei/Samsung", "Wake port">;
constexpr const char *kLevelWords[ct::kLevelCount] = {K2_P("Light"), K2_P("Medium"), "Deep"};   // kLevelOrder
constexpr const char *kOnOff[2] = {"Off", "On"};

// What the shown value does, checked against the code: charger_test.hpp with_level (Light keeps VBUS at 5 V, Deep adds the
// QC3, UFCS and SCP sweeps; the PPS / AVS sweeps are PD Spec's since 2026-12-19), sweep.hpp depth_step (QC3 always steps 200 mV,
// SCP 20 mV at 20mV, the rest 100 mV), the legacy families the switch hides, fusb302 set_idle_wake.
struct Text { const char *l[kit::kHelpLines]; uint8_t n; };
constexpr Text kLevelHelp[ct::kLevelCount] = {   // kLevelOrder
    {{K2_P("Reads what the charger"), K2_P("offers. VBUS stays at 5V.")}, 2},
    {{K2_P("Asks for each advertised"), K2_P("voltage once and checks it.")}, 2},
    {{K2_P("Runs Medium, then sweeps"), K2_P("QC3, UFCS and SCP levels."), K2_P("Takes longest. Keep the port"), K2_P("free of any load.")}, 4},
};
constexpr Text kDepthHelp[kDepths] = {   // kDepthOrder
    {{K2_P("Deep sweeps step 100mV on"), K2_P("UFCS and SCP.")}, 2},
    {{K2_P("Deep sweeps step 200mV."), K2_P("This is the fastest sweep.")}, 2},
    {{K2_P("Steps 20mV on SCP, 100mV on"), K2_P("UFCS. It is the slowest and"), K2_P("finds small tracking breaks.")}, 3},
};
constexpr Text kUnitsHelp[2] = {
    {{K2_P("The test leaves out AFC,"), K2_P("FCP and SCP.")}, 2},
    {{K2_P("Adds AFC (Samsung), FCP and"), K2_P("SCP (Huawei) to the test.")}, 2},
};
constexpr Text kWakeHelp[2] = {
    {{K2_P("At idle the top port stays"), K2_P("open. Only Refresh or a"), K2_P("test wakes a sleeping"), K2_P("charger.")}, 4},
    {{K2_P("At idle the top port holds"), K2_P("Rd on a line that reads a"), K2_P("sleeping charger, so it"), K2_P("wakes on its own.")}, 4},
};

template <std::size_t N>
constexpr bool all_fit(const Text (&t)[N]) {
    for (const Text &x : t)
        for (int i = 0; i < x.n; i++)
            if (!fits_px_p(kLabelAdv, x.l[i], kit::kHelpMaxPx)) return false;
    return true;
}
static_assert(all_fit(kLevelHelp) && all_fit(kDepthHelp) && all_fit(kUnitsHelp) && all_fit(kWakeHelp), "a help line is wider than the window");
// The head: the longest name, ": " and the longest value ("Medium") in the window.
static_assert(all_fit_p(kNames, kLabelAdv, kit::kHelpMaxPx - 8 * static_cast<int>(kLabelAdv)), "a help head is wider than the window");
// The rows: the longest name beside an open (boxed) 6-cell value ("Medium").
static_assert(all_fit_p(kNames, kSmallAdvPx, kit::kTailX - (6 * 8 + kit::kEditPadW) - kit::kTailGap - kit::kMarkX), "a row name touches its value");
// Rows, then the help window, inside the body (the landscape map squeezes the same logical layout).
static_assert(CtSettingsPage::kHelpY + kit::kHelpH <= kFooterY, "the help window fits the body");

constexpr bool is_value(Row r) { return r == Row::Level || r == Row::Sweep; }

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

int CtSettingsPage::value_count() const {
    return row() == Row::Level ? ct::kLevelCount : row() == Row::Sweep ? kDepths : 2;
}

int CtSettingsPage::value_index() const {
    switch (row()) {
    case Row::Level: return order_of(kLevelOrder, ct::kLevelCount, level_);
    case Row::Sweep: return order_of(kDepthOrder, kDepths, depth_);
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
    case Row::Sweep: {   // a stray depth reads as 100 mV, the default
        const int k = i < 0 ? 0 : i;
        value = ctsweep::depth_name(static_cast<ctsweep::Depth>(kDepthOrder[k]));
        t = &kDepthHelp[k];
        break;
    }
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
    const bool on = !is_value(self->row()) && self->value_index() == 1;   // a toggle's On is green
    self->sel_ = keep;
    strpack::assign_sv(out.text, h.name);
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
    if (row() == Row::Units) {   // FCP, SCP and AFC leave or rejoin the presets, the Custom list and the draft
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
