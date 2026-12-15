// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Charger test settings (CtSettingsPage, k2/ui/ui_pages.hpp): one-line rows (Test level, Huawei/Samsung, Wake port) over the
// kit help window. Opened from the K2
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
// Deep + Spec (ct::kPickDeepSpec, K2_PDSPEC builds) is the last pick: Deep, then PD Spec on the same charger.
constexpr uint8_t kLevelOrder[4] = {static_cast<uint8_t>(ct::Level::Light), static_cast<uint8_t>(ct::Level::Medium),
                                    static_cast<uint8_t>(ct::Level::Deep), ct::kPickDeepSpec};
int order_of(const uint8_t *order, int n, uint8_t v) {
    for (int i = 0; i < n; i++)
        if (order[i] == v) return i;
    return -1;
}

constexpr const char *kNames[CtSettingsPage::kRows] = {K2_P("Test level"), K2_P("Huawei/Samsung"), K2_P("Wake port")};
constexpr const char *kLevelWords[4] = {K2_P("Light"), K2_P("Medium"), "Deep", K2_P("Deep + Spec")};   // kLevelOrder
constexpr const char *kOnOff[2] = {"Off", "On"};

// What the shown value does, checked against the code: charger_test.hpp with_level (Light keeps VBUS at 5 V, Deep adds the
// PPS / AVS deep sweeps over every APDO), the legacy families the switch hides, fusb302 set_idle_wake.
struct Text { const char *l[kit::kHelpLines]; uint8_t n; };
// Deep + Spec, checked against the code: ChargerTestSession::chain_ready (no PD sweep in the plan, host-powered only) and
// chain_spec (PdSpecSession::start_chained once the card is stored; the run's save path keeps it on the charger's card).
constexpr Text kLevelHelp[4] = {   // kLevelOrder
    {{K2_P("Reads what the charger"), K2_P("offers. VBUS stays at 5V.")}, 2},
    {{K2_P("Asks for each advertised"), K2_P("voltage once and checks it.")}, 2},
    {{K2_P("Runs Medium, then sweeps"), K2_P("PPS/AVS over every APDO."), K2_P("Takes longest. Keep the port"), K2_P("free of any load.")}, 4},
    {{K2_P("Deep, then PD Spec on the"), K2_P("same charger; it sweeps"), K2_P("PPS/AVS. Self-powered:"), K2_P("Deep only.")}, 4},
};
constexpr Text kUnitsHelp[2] = {
    {{K2_P("The test leaves out AFC,"), K2_P("FCP and SCP.")}, 2},
    {{K2_P("Adds AFC (Samsung), FCP and"), K2_P("SCP (Huawei) to the test.")}, 2},
};
constexpr Text kWakeHelp[2] = {
    {{K2_P("Refresh or a test wakes a"), K2_P("sleeping charger.")}, 2},
    {{K2_P("At idle the top port holds"), K2_P("Rd on a line that reads a"), K2_P("sleeping charger, so it"), K2_P("wakes on its own.")}, 4},
};

template <std::size_t N>
constexpr bool all_fit(const Text (&t)[N]) {
    for (const Text &x : t)
        for (int i = 0; i < x.n; i++)
            if (!fits_px_p(kLabelAdv, x.l[i], kit::kHelpMaxPx)) return false;
    return true;
}
static_assert(all_fit(kLevelHelp) && all_fit(kUnitsHelp) && all_fit(kWakeHelp), "a help line is wider than the window");
// The head: "Test level: Deep + Spec" (13 cells after the name), the other rows' names with ": Medium".
static_assert(fits_px_p(kLabelAdv, kNames[0], kit::kHelpMaxPx - 13 * static_cast<int>(kLabelAdv)), "the Test level help head is wider than the window");
static_assert(all_fit_p(kNames, kLabelAdv, kit::kHelpMaxPx - 8 * static_cast<int>(kLabelAdv)), "a help head is wider than the window");
// The rows: Test level beside its open (boxed) 11-cell value ("Deep + Spec"), the toggles beside "Off".
static_assert(fits_px_p(kSmallAdvPx, kNames[0], kit::kTailX - (11 * 8 + kit::kEditPadW) - kit::kTailGap - kit::kMarkX), "Test level touches its value");
static_assert(all_fit_p(kNames, kSmallAdvPx, kit::kTailX - (6 * 8 + kit::kEditPadW) - kit::kTailGap - kit::kMarkX), "a row name touches its value");
// Rows, then the help window, inside the body (the landscape map squeezes the same logical layout).
static_assert(CtSettingsPage::kHelpY + kit::kHelpH <= kFooterY, "the help window fits the body");

constexpr bool is_value(Row r) { return r == Row::Level; }

void store_prefs(const uiprefs::Prefs &p) {
    if (p != uiprefs::stored()) uiprefs::set(p);   // one flash write, none when nothing changed
}
}  // namespace

void CtSettingsPage::enter() {
    if (editing_) commit();
    sel_ = 0;
    level_ = uiprefs::level_pick(uiprefs::stored());
    epoch_ = settings::remote_epoch;
    forget_help();
}

void CtSettingsPage::leave() {
    if (editing_) commit();
    if (!ctx_.ui->charger_test_busy()) ctx_.ui->charger_test_set_level(level_);
}

void CtSettingsPage::sync_stored() {
    if (epoch_ == settings::remote_epoch) return;   // the remote wrote a setting: take the stored copies again
    level_ = uiprefs::level_pick(uiprefs::stored());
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
    return row() == Row::Level ? static_cast<int>(ct::kPickCount) : 2;
}

int CtSettingsPage::value_index() const {
    switch (row()) {
    case Row::Level: return order_of(kLevelOrder, static_cast<int>(ct::kPickCount), level_);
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
    level_ = kLevelOrder[i];   // the one value row
    if (!ctx_.ui->charger_test_busy()) ctx_.ui->charger_test_set_level(level_);
}

void CtSettingsPage::commit() {
    editing_ = false;
    uiprefs::Prefs p = uiprefs::stored();
    if (row() == Row::Level) uiprefs::set_level_pick(p, level_);   // both fields: no stale Deep + Spec bit under another level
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
