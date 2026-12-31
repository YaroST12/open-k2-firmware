// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui.hpp"
#include "k2/battery/battery_hw.hpp"
#include "k2/guard/guard_hw.hpp"
#include "k2/core/gap_meter.hpp"
#include "k2/core/held.hpp"
#if K2_PDLIMIT
#include "k2/core/lim_comeback.hpp"
#endif
#include "k2/core/log.hpp"
#include "k2/core/loop_guard.hpp"
#include "k2/core/paint_meter.hpp"
#include "k2/core/port_cable.hpp"
#include "k2/core/eekeep.hpp"
#include "k2/core/rd_comeback.hpp"
#include "k2/core/rd_intent.hpp"
#include "k2/core/rescan.hpp"
#include "k2/core/rescan_bridge.hpp"
#include "k2/core/strpack.hpp"
#include "k2/core/survey.hpp"
#include "k2/fastcharge/dpsniff.hpp"
#include "k2/fastcharge/fctrig.hpp"
#include "k2/fastcharge/svooc_trig.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/drivers/pill_hold.hpp"
#include "k2/core/current_warn.hpp"
#include "k2/pd/diag_live.hpp"
#include "k2/ui/ui_lines.hpp"
#include "k2/pd/emk_ra.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/link.hpp"
#include "k2/pd/pd_emarker_plan.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/pd/power_source.hpp"
#include "k2/drivers/power_calc.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/drivers/buttons.hpp"
#if K2_LOOPPROBE
#include "k2/loopprobe/loop_probe_hw.hpp"
#endif
#include "k2/ui/kit.hpp"
#include "k2/ui/text/connection.hpp"
#include "k2/ui/readout_fmt.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/uiprefs.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/ui_widgets.hpp"
#include "k2/ui/ui_viewport.hpp"

namespace k2 {

namespace {
uint32_t now_us() { return systick::micros(); }
}

// ---------------------------------------------------------------------------------------
// Setup and paging
// ---------------------------------------------------------------------------------------

// The content map for this layout, one out-of-line copy for the cold paths (the hot ones build it in place).
ContentViewport Ui::content_viewport() const { return ContentViewport(active_dest(), ctx_.content.w, ctx_.content.h); }

Ui::Ui() : charger_test_(ctx_)
#if K2_PDSTRESS
           , pdstress_(ctx_, charger_test_)
#endif
#if K2_PDSPEC
           , pdspec_(ctx_)
#endif
{
    ctx_.ui = this;
    build_base(Page::Home);   // the arena is never empty: page_ starts on Home, and init() and the restore_ calls before it use current()
}

// The rotation page, built on an empty arena (set_page has popped the old one).
PageIf *Ui::build_base(Page p) {
    switch (p) {
    case Page::Detail: return pages_.push<DetailPage>(ctx_);
    case Page::ChargerTest: return pages_.push<ChargerTestPage>(ctx_, charger_test_);
    case Page::Lines: return pages_.push<LinesPage>(ctx_);
    case Page::Settings: return pages_.push<SettingsPage>(ctx_);
    case Page::Graphs: return pages_.push<GraphsPage>(ctx_);
    case Page::Ripple: return pages_.push<RipplePage>(ctx_);
    default: return pages_.push<HomePage>(ctx_);
    }
}

[[gnu::noinline]] PageIf *Ui::build_menu(Menu m) {   // its page constructors would widen push_menu, on the deepest stack path
    switch (m) {
    case Menu::Trigger: return pages_.push<TriggerPage>(ctx_);
    case Menu::Emarker: return pages_.push<EmarkerPage>(ctx_);
    case Menu::Connection: {
        ConnectionPage *p = pages_.push<ConnectionPage>(ctx_);
        if (p) {
            const conn::Tab t = conn_lock_ ? static_cast<conn::Tab>(conn_lock_ - 1) : conn::Tab::Source;
            if (conn_overview_next_) {
                p->set_overview(t);
            } else {
                p->lock(t);
                if (conn_actions_next_) p->set_actions_mode(true);
            }
        }
        conn_lock_ = 0;
        conn_actions_next_ = false;
        conn_overview_next_ = false;
        return p;
    }
    case Menu::Spoof: return pages_.push<SpoofPage>(ctx_);
    case Menu::Cards: return pages_.push<CardsPage>(ctx_);
    case Menu::Share: return pages_.push<SharePage>(ctx_, share_rec_);
    case Menu::CtSettings: return pages_.push<CtSettingsPage>(ctx_);
    case Menu::QrTest: return pages_.push<QrTestPage>(ctx_);
#if K2_TWIN
    case Menu::Twin: return pages_.push<TwinPage>(ctx_);
    case Menu::Compat: {
        const CompatSeed seed = compat_seed_;
        compat_seed_ = {};
        return pages_.push<CompatPage>(ctx_, seed);
    }
#endif
#if K2_LOOPPROBE
    case Menu::LoopProbe: return pages_.push<LoopProbePage>(ctx_);
#endif
#if K2_PDSTRESS
    case Menu::PdStress: return pages_.push<PdStressPage>(ctx_);
#endif
#if K2_PDSPEC
    case Menu::PdSpec: return pages_.push<PdSpecPage>(ctx_);
#endif
    case Menu::Diagnosis: {
        DiagnosisPage *p = pages_.push<DiagnosisPage>(ctx_);
        if (p && place_next_) p->as_place();   // the Log place, before enter() and the first paint
        return p;
    }
    case Menu::Battery: return pages_.push<BatteryPage>(ctx_);
    case Menu::Supply: case Menu::Fuse: case Menu::ChargeLimit:
        return pages_.push<GuardPage>(ctx_, static_cast<GuardPage::Kind>(static_cast<int>(m) - static_cast<int>(Menu::Supply)));
    case Menu::Tools: return pages_.push<ToolsPage>(ctx_);
    default: return pages_.push<TriggerPage>(ctx_);   // Menu::PdTrigger is remapped in push_menu
    }
}

ListState Ui::list_state() {
    if (depth_) {
        switch (menu()) {
        case Menu::Trigger: return top_as<TriggerPage>().list_state();
        case Menu::Emarker: return top_as<EmarkerPage>().list_state();
        case Menu::Connection: return top_as<ConnectionPage>().list_state();
        case Menu::Cards: return top_as<CardsPage>().list_state();
#if K2_TWIN
        case Menu::Twin: return top_as<TwinPage>().list_state();
        case Menu::Compat: return top_as<CompatPage>().list_state();
#endif
        case Menu::Diagnosis: return top_as<DiagnosisPage>().list_state();
        case Menu::Battery: return top_as<BatteryPage>().list_state();
        case Menu::Supply: case Menu::Fuse: case Menu::ChargeLimit: return top_as<GuardPage>().list_state();
        case Menu::Tools: return top_as<ToolsPage>().list_state();
        default: return ListState{};
        }
    }
    switch (page_) {
    case Page::ChargerTest: return top_as<ChargerTestPage>().list_state();
    case Page::Lines: return top_as<LinesPage>().list_state();
    case Page::Settings: return top_as<SettingsPage>().list_state();
    default: return ListState{};
    }
}

void Ui::sync_surface() {
    if (uses_opp_rail()) {
        ctx_.content = {0, 0, kTwinContentW, kTwinContentH};
        ctx_.screen = surface_of(layout_.twin_content);
    } else {
        ctx_.content = {0, 0, 224, 240};
        ctx_.screen = surface_of(layout_.content);
    }
}

void Ui::init(uint32_t now_ms, bool cancel_resume) {
    lcd::set_rotation(orient_.rotation);
    layout_ = compute_layout(orient_.edge, kSlotCenters, kSlotLens, kPanelThickness);
    sync_surface();
    ctx_.meter.reset(now_ms);
    current_filter_.reset();

    booting_ = true;
    lcd::fill(kBg);
    ring_landing_ = true;   // boots in the ring view, on Home
    views_ = 0;             // Numbers and Graph open on their first view
    set_page(Page::Home, now_ms);
    ring_landing_ = false;
    ctx_.cables.load();   // the remembered cable selection, before boot_restore's boot-time arming reads it
    if (charger_test_.boot_restore(cancel_resume)) set_page(Page::ChargerTest, now_ms);   // reboot-resume: "Resume run?" (or by itself)
#if K2_PDSTRESS
    else pdstress_.boot_restore(cancel_resume, now_ms);   // a PD Stress journal resumes by itself once VBUS is steady
#endif
    booting_ = false;
#if K2_LOOPPROBE
    // A loop probe record still marked in progress: the K2 restarted inside its CC step. Close it (CC Interrupted / Rebooted);
    // Tools -> Loop probe and `k2_remote loop-probe` report it. The probe itself never resumes.
    if (const auto step = loopprobe::boot_check(loopprobe::hw::store()))
        K2LOG("[LPRB] boot: closed the run interrupted in %s\n", loopprobe::step_name(*step));
#endif
    K2LOG("[ROT] Settings > Autorotate: auto or manual\n");
}

void Ui::suppress_flipped_arrows() {
    ctx_.keep.trigger.invalidate_confirmation();
    suppress_rotated_press_[static_cast<int>(Button::Minus)] = down_[static_cast<int>(Button::Minus)];
    suppress_rotated_press_[static_cast<int>(Button::Plus)] = down_[static_cast<int>(Button::Plus)];
}

void Ui::set_rotation(uint8_t rotation, uint32_t now_ms) {
    rotation &= 3;
    // orient_ is only ever assigned from orientation_for() (and kDefaultOrientation ==
    // orientation_for(0)), so the edge always matches the rotation: a plain compare suffices and
    // the button strip stays attached to the physical button edge in every rotation.
    if (rotation == orient_.rotation) return;
    charger_test_.invalidate_confirmation();
    if (rotate_buttons_ && (rotation >= 2) != (orient_.rotation >= 2)) suppress_flipped_arrows();
    orient_ = orientation_for(rotation);
    ctx_.rotation = rotation;
    layout_ = compute_layout(orient_.edge, kSlotCenters, kSlotLens, kPanelThickness);
    sync_surface();
    BudgetScope scope(*this);
    lcd::set_rotation(rotation);
    start_full_clear();
    hold_shown_ = false;
    redraw(now_ms);
    K2LOG("[ROT] rotation=%u mode=%s\n", unsigned(rotation), rotation_lock_ ? "lock" : "auto");
}

void Ui::set_rotate_buttons(bool enabled) {
    if (rotate_buttons_ == enabled) return;
    if (orient_.rotation >= 2) {
        charger_test_.invalidate_confirmation();
        suppress_flipped_arrows();
    }
    rotate_buttons_ = enabled;
    sync_panel();
    store_orientation(orient_.rotation);
}

void Ui::restore_orientation(bool manual, uint8_t rotation, bool rotate_buttons) {
    rotate_buttons_ = rotate_buttons;
    rotation_lock_ = manual;
    if (!manual) return;
    rotation &= 3;
    orient_ = orientation_for(rotation);   // init() sets the panel, layout and first frame from these
    ctx_.rotation = rotation;
}

// Keeps the other stored fields; a write only when something changed (the gesture and the pages may repeat a value).
void Ui::store_orientation(uint8_t rotation) {
    uiprefs::Prefs p = uiprefs::stored();
    const uiprefs::Prefs before = p;
    p.rotation_manual = rotation_lock_;
    p.rotation = rotation_lock_ ? static_cast<uint8_t>(rotation & 3) : 0;   // the value means nothing in auto: keep the file canonical
    p.rotate_buttons = rotate_buttons_;
    if (p != before) uiprefs::set(p);
}

void Ui::set_home_hero(home::Qty q) {
    ctx_.keep.home_hero = q;
    K2LOG("[UI] home hero=%u\n", unsigned(home::qty_byte(q)));
    current().invalidate();   // Home paints its new layout progressively via tick()
    paint_pending_ = true;
    uiprefs::Prefs p = uiprefs::stored();
    const uiprefs::Prefs before = p;
    p.home_hero = home::qty_byte(q);
    if (p != before) uiprefs::set(p);
}

void Ui::set_home_boxes(const std::array<home::BoxKind, home::kBoxCount> &boxes) {
    ctx_.keep.home_boxes = boxes;
    ctx_.keep.boxes.reset();
    uiprefs::Prefs p = uiprefs::stored();
    const uiprefs::Prefs before = p;
    for (int i = 0; i < home::kBoxCount; i++) p.home_boxes[i] = static_cast<uint8_t>(boxes[i]);
    if (p != before) uiprefs::set(p);
}

void Ui::set_long_back(uint8_t pos) {
    ctx_.keep.long_back = static_cast<uint8_t>(ring::sanitize_target(pos));
    K2LOG("[UI] long back=%u\n", unsigned(ctx_.keep.long_back));
    uiprefs::Prefs p = uiprefs::stored();
    const uiprefs::Prefs before = p;
    p.long_back = ctx_.keep.long_back;
    if (p != before) uiprefs::set(p);
}

void Ui::feed_gravity(std::optional<orientation::Gravity> gravity, uint32_t now_ms) {
    const auto changed = gravity_.update(gravity, now_ms);
    if (!rotation_lock_ && changed) set_rotation(*changed, now_ms);
}

void Ui::configure_rotation(bool automatic, uint8_t rotation) {
    rotation_lock_ = !automatic;
    rotation_steps_ = 0;
    rotation_notice_until_ = 0;
    notice_ = nullptr;
    rotation_notice_drawn_ = false;
    lcd::pill_hold.drop(false, lcd::Pill::Status);   // (with no turn to make, nothing else clears the screen)
    const uint8_t target = automatic ? gravity_.rotation() : static_cast<uint8_t>(rotation & 3);
    requested_rotation_ = static_cast<uint8_t>(target + 1);
    K2LOG("[ROT] settings=%s degrees=%u\n", automatic ? "auto" : K2_P("manual"), unsigned(target) * 90);
    store_orientation(target);
}

void Ui::rotation_gesture(uint32_t now_ms) {
    if (!rotation_lock_) {
        rotation_lock_ = true;
        rotation_steps_ = 0;
    } else if (++rotation_steps_ < 4) {
        set_rotation(static_cast<uint8_t>(rotation() + 1), now_ms);
    } else {
        rotation_lock_ = false;
        set_rotation(gravity_.rotation(), now_ms);
    }
    notice_ = nullptr;
    rotation_notice_until_ = now_ms + 5000;
    rotation_notice_drawn_ = false;
    draw_rotation_notice(now_ms);
    K2LOG("[ROT] %s %u; hold +/- together to cycle\n", rotation_lock_ ? "LOCK" : "AUTO", unsigned(rotation()));
    store_orientation(rotation());   // the chord is the same setting as Settings > Autorotate: remembered the same way
}

void Ui::draw_rotation_notice(uint32_t now_ms) {
    if (!rotation_notice_until_ ||
        static_cast<int32_t>(now_ms - rotation_notice_until_) >= 0 || release_line_up()) return;
    ContentViewport viewport = content_viewport();
    StrBuf<24> notice;
    if (notice_) notice.put(notice_);   // a refusal note (refuse_menu) shares the toast and its timer
    else if (rotation_lock_) notice.fmt<"Manual %u deg">(rotation() * 90);
    else notice.fmt<"Autorotate: Auto">();
    if (notice_ == kCalibrationNotice && page_ == Page::Home) return;
    draw_toast(ctx_.content, notice_ == kCalibrationNotice ? FooterTone::Caution
                         : notice_ ? FooterTone::Error : FooterTone::Info, notice.view());
    rotation_notice_drawn_ = true;
}

// A pill that went leaves its rectangle on the panel, and there is no framebuffer to restore it from: the page under it is
// painted again in one pass with only that rectangle open (pill_hold.hpp), wiped and drawn before the loop goes on. Unbudgeted:
// the painters skip the rows outside it, so little more than the rectangle goes on the wire. Call it only right after a whole
// pump_paint: what this pass "paints" outside the rectangle never reaches the panel, so it has to be there already.
void Ui::restore_pills(uint32_t now_ms) {
    if (paint_off_ || !lcd::pill_hold.restore_begin()) return;
    PaintBudget *const saved_budget = ctx_.budget;
    ctx_.budget = nullptr;
    ctx_.rows.set_budget(nullptr);
    {
        ContentViewport viewport = content_viewport();
        gfx_fill_panel({0, 0, kScreenW, kScreenH}, kBg);   // panel rows: the pill's only (clip_to_band)
        current().invalidate_for_capture();
        ctx_.blank = true;
        ctx_.keep_status = true;   // a status that showed once stays shown (status_toast)
        current().draw_static();
        ctx_.keep_status = false;
        kit::set_browse(ring_view_);
        current().update(now_ms);
        ctx_.blank = false;
        draw_release_notice();   // the notices and a live toast that share the rectangle go back on top
        draw_rotation_notice(now_ms);
        ctx_.toast.drawn = false;
        draw_toast_overlay(now_ms);
    }
    lcd::pill_hold.restore_end();
    ctx_.budget = saved_budget;
    ctx_.rows.set_budget(saved_budget);
}

void Ui::draw_toast_overlay(uint32_t now_ms) {
    if (ctx_.toast.erase_pending) {   // dropped, or moved to the other edge: its old rectangle is owed to the page
        lcd::pill_hold.drop(ctx_.toast.ink_top, lcd::Pill::Toast);
        ctx_.toast.drop_erase();
    }
    if (!ctx_.toast.active(now_ms) || release_line_up()) return;   // the FC release line owns the band while it is up
    uint16_t first = 0, last = 0;
    if (ctx_.toast.drawn && !ContentViewport::panel_band(first, last)) return;
    const lcd::PillHold::As as(lcd::pill_hold, lcd::Pill::Toast);
    draw_toast_at(ctx_.content, ctx_.toast.tone, ctx_.toast.view(), ctx_.toast.top);
    ctx_.toast.drawn = true;
    ctx_.toast.ink_top = ctx_.toast.top;
}

// Opaque pages: the full paint (draw_static + update with ctx_.blank false) writes every content pixel, panel strip aside
// (draw_panel owns it). A page that is not listed is erased before it paints. The pixel-exact walk of every switch in
// tests/test_ui_capture.cpp proves each entry: it compares the switch against a clean paint, in all four rotations.
bool Ui::page_opaque(Page p, bool entering) const {
    switch (p) {
    case Page::Home: case Page::Detail: case Page::Settings: case Page::Graphs: case Page::Ripple: return true;
    case Page::ChargerTest: return charger_test_.paints_opaque(entering);   // the stage decides what its paint covers
    default: return false;
    }
}

bool Ui::menu_opaque(Menu m) {
    switch (m) {
    case Menu::Connection: case Menu::Trigger: case Menu::PdTrigger:
    case Menu::Tools: case Menu::Battery: return true;
    default: return false;   // Spoof and Cards leave parts of their bar to the clear, CtSettings and Diagnosis paint 1.1 to 1.4x
    }
}

// The one part these two lists do not paint is the band under their last row: cleared alone, 16 rows.
void Ui::clear_menu_gap() {
    if (depth_ == 0) return;
    const Menu m = menu();
    if (m != Menu::Tools && m != Menu::Battery) return;
    clear_pending_ = true;
    clear_full_lcd_ = false;
    clear_y_ = kit::list_end(kit::kBodyY);
    clear_y1_ = ctx_.content.h;
}

void Ui::set_page(Page p, uint32_t now_ms) {
    // Every way out of a page or submenu lands here (paging, BACK, the remote): a trigger never survives.
    const uint32_t t0 = now_us();
    PageIf *const outgoing = &current();   // the top menu when one is open; its ink is what is on screen
    while (depth_ > 0) {                   // menu stack_[i] lives at arena index i + 1
        PageIf *const menu_page = pages_.at(depth_);
        --depth_;
        menu_page->leave();
    }
    const bool changed = p != page_;
    if (changed) pages_.at(0)->leave();
    page_ = p;
    ring_view_ = ring_landing_;
    kit::set_browse(ring_view_);
    if (p != Page::Home && notice_ == kCalibrationNotice && rotation_notice_until_ == 0)
        rotation_notice_until_ = now_ms + 5000;   // one boot warning, deferred until a page with a footer is visible
    const bool blank = clear_for_incoming(now_ms, *outgoing, page_opaque(p, true));   // the outgoing pages are still alive for a replay
    pages_.pop_to(changed ? 0 : 1);        // the menus go; so does the rotation page unless it is the one asked for
    if (changed) build_base(p);
    if (p == Page::ChargerTest || p == Page::Settings) pages_.at(0)->enter();
    paint_incoming(now_ms, t0, blank);
}

bool Ui::port_owner_busy(bool own_test) const {
    const bool owners = own_test ? fc_release_.busy() || twin_live_busy() || pdstress_active() || pdspec_active() || loop_probe_busy()
                                 : ports_busy();
    return owners || reset_gap_ || fusb302::listen_active() || fctrig::status().state != fc::State::Idle || fctrig::scan_running() ||
           fctrig::ufcs_exiting() || fctrig::svooc_running() || dpsniff::armed();
}

pd::SvWhy Ui::auto_read_block(bool asked, bool spoof_ok, bool own_test) const {
    if (link_reset_inline()) return pd::SvWhy::Inline;
    // The Ra up (a tool's, or a presented read's until its survey), or the charger talking to an armed spoof (an SOP' message within
    // pd::kSopQuietMs: the survey's SOP questions share the transmitter with the spoof's answers): the read is not ours. A spoof
    // armed with no SOP' traffic (no Ra, nobody asks the cable) blocks nothing.
    if (port_owner_busy(own_test) || busy_why(asked || own_test, own_test) != BusyWhy::None || survey::attach_blocks(spoof_ok) || present_.ra_phase())
        return pd::SvWhy::ChargerTest;
    return pd::SvWhy::None;
}

#if K2_PDLIMIT
pd::LimRefusal Ui::pd_limit_arm(const pd::LimConfig &cfg, bool seed) const {
    pd::LimFacts f;
    f.busy = port_owner_busy();
    return fusb302::limit_arm(cfg, f, seed);
}

pd::LimRefusal Ui::pd_limit_arm(uint32_t limit_mw, bool seed) const {
    return pd_limit_arm(pd::lim_config_watts(limit_mw), seed);
}

bool Ui::pd_limit_link_live() const {
    return link_reset_inline() && fusb302::far_sink_seen();   // certain evidence only: a Request from a sink behind the K2
}

Ui::LimitSet Ui::pd_limit_set(const pd::LimConfig &cfg, bool off, bool confirmed, uint32_t now_ms) {
    if (off) lim_comeback_scrub_ = false;
    // Off undoes a forged list the sink still holds (a give-up's included); with none out there is nothing to reset.
    const bool held = off && fusb302::limit_holds_sink();   // our list on the wire: inline, whatever the latch says
    const bool undo = !off || held;
    if (off && !undo && !fusb302::limit_armed()) return LimitSet::Done;
    if (!off) {   // the gate before the reset: a refused limit never costs a link reset
        pd::LimFacts f;
        f.busy = port_owner_busy();
        switch (pd::lim_gate(f, cfg)) {
        case pd::LimRefusal::None: break;
        case pd::LimRefusal::BadLimit: return LimitSet::BadLimit;
        case pd::LimRefusal::Busy: return LimitSet::Busy;
        }
    }
    bool seed = true;
    LimitSet res = LimitSet::Done;
    // a contract joined mid-way (no Request heard since boot or attach): nothing to seed from, the reset makes the charger offer
    const bool joined = !off && link_reset_inline() &&
                        (fusb302::contract().valid || (ctx_.pm_online && ctx_.vbus_fast_mv > pd::kVSafe5MaxMv));
    if (undo && (pd_limit_link_live() || held || joined)) {
        const bool bus_pwr = fusb302::self_powered() || power_source::bus_powered();
        if (confirmed && bus_pwr && !off && !limcomeback::save(cfg)) {
            res = LimitSet::NoReset;   // never cut VBUS unless comeback persisted: arm seeded and ask to replug
        } else {
            if (confirmed && bus_pwr && off) limcomeback::clear();
            switch (link_reset(confirmed, now_ms, /*allow_bus_powered=*/true, held)) {
            case LinkResetResult::HardReset:
            case LinkResetResult::Cycled: seed = false; res = LimitSet::DoneReset; break;   // the contract the sniffer holds is ending
            case LinkResetResult::NeedConfirm: return LimitSet::NeedConfirm;
            case LinkResetResult::Busy:
                res = LimitSet::NoReset;
                if (!off) {
                    if (bus_pwr) limcomeback::clear();
                    return LimitSet::Busy;
                }
                break;
            case LinkResetResult::SelfPowered:   // non-bypassable or fallback
            case LinkResetResult::NoLink:
                res = LimitSet::NoReset;
                break;
            }
            if (bus_pwr && res != LimitSet::DoneReset) limcomeback::clear();
            if (!off && bus_pwr && res == LimitSet::DoneReset) {
                lim_comeback_scrub_ = true;
                lim_comeback_scrub_at_ms_ = now_ms + 5000;
            }
        }
    }
    if (off) {
        limcomeback::clear();
        fusb302::limit_disarm();
        return res;
    }
    switch (pd_limit_arm(cfg, seed)) {
    case pd::LimRefusal::None: return res;
    case pd::LimRefusal::BadLimit: return LimitSet::BadLimit;
    case pd::LimRefusal::Busy: return LimitSet::Busy;
    }
    return LimitSet::Busy;
}

Ui::LimitSet Ui::pd_limit_shell_arm(const pd::LimConfig &cfg, uint32_t now_ms) {
    if (!fusb302::limit_seed_ready()) return pd_limit_set(cfg, false, true, now_ms);
    switch (pd_limit_arm(cfg)) {
    case pd::LimRefusal::None: return LimitSet::Done;
    case pd::LimRefusal::BadLimit: return LimitSet::BadLimit;
    case pd::LimRefusal::Busy: return LimitSet::Busy;
    }
    return LimitSet::Busy;
}

// Once per give-up. Bus-powered the reset would reboot the K2 and hide the reason: the sink keeps the list until Off.
void Ui::lim_refused_poll() {
    const pd::LimStatus &s = fusb302::limit_status();
    const bool refused = s.state == pd::LimState::Off && s.why == pd::LimWhy::ChargerRefuses;
    if (refused && !lim_refused_ && fusb302::limit_holds_sink() && !fusb302::self_powered() && !power_source::bus_powered())
        pd_limit_set(pd::LimConfig{}, true, true, ctx_.now);
    lim_refused_ = refused;
}

Ui::LimitSet Ui::pd_limit_set(uint32_t limit_mw, bool confirmed, uint32_t now_ms) {
    return pd_limit_set(limit_mw == 0 ? pd::LimConfig{} : pd::lim_config_watts(limit_mw), limit_mw == 0, confirmed, now_ms);
}
#endif  // K2_PDLIMIT

bool Ui::twin_live_busy() const {
#if K2_TWIN
    return twin_hw::live_running() || twin_hw::inline_running();   // a proof or an inline interrogation
#else
    return fusb302::interrogate_running();
#endif
}

#if K2_TWIN
twin_hw::LiveCtx Ui::twin_ctx(uint32_t now_ms) const {
    twin_hw::LiveCtx c;
    c.now = now_ms;
    c.vbus_fast_mv = ctx_.pm_online ? ctx_.vbus_fast_mv : -1;
    c.cap_mv = ctx_.cap_mv;
    c.busy = charger_test_busy() || fc_release_.busy() || loop_probe_busy();
    c.inline_link = link_.inline_mode() || ctx_.inline_mode;
    c.owners_busy = pdstress_active() || pdspec_active() || fctrig::svooc_running() || fctrig::scan_running();
    return c;
}

[[gnu::noinline]] void Ui::poll_twin(uint32_t now_ms) {
    if (twin_hw::live_running()) twin_hw::live_poll(twin_ctx(now_ms));
    else twin_hw::live_idle();
    twin_hw::inline_poll();
}
#endif

void Ui::cancel_twin() {
#if K2_TWIN
    twin_hw::live_cancel();
    twin_hw::inline_cancel();
#else
    fusb302::interrogate_abort();
#endif
}

void Ui::cancel_runs() {
    cancel_charger_test();
    cancel_twin();
#if K2_PDSTRESS
    pdstress_.cancel();
#endif
#if K2_PDSPEC
    pdspec_.cancel();
#endif
#if K2_LOOPPROBE
    if (LoopProbePage *probe = find<LoopProbePage>(Menu::LoopProbe)) probe->cancel(ctx_.now);
#endif
}

#if K2_LOOPPROBE
bool Ui::loop_probe_busy() const {
    const LoopProbePage *probe = find<LoopProbePage>(Menu::LoopProbe);
    return probe && probe->running();
}
#endif

// The hold that START's own PDO 1 request puts on the sink (Rd presented for a run) is not a foreign tool, and neither is the
// self-hold of a self-powered or bus-powered K2 (its own plain 5 V contract): that hold is the K2's supply, so releasing it
// would cut the K2's power and it never blocks. Neither is a finished re-read's own leftover PDO 1 contract inside its
// linger (fusb302::reread_own_hold): START takes that over like the self-hold (hardware 2026-11-10, b14c1b9).
// What keeps an identity (or a START) out, said as a footer line (at most 24 characters) that names the cause and the way out;
// nullptr = nothing does. An identity armed in Tools -> Spoof is not one of them either: START disarms whatever is armed and
// the pick takes over ("Off" arms nothing).
BusyWhy Ui::busy_why(bool hold_ok, bool own_test) const {
    const auto& sink = fusb302::sink_status();
    const auto fs = fctrig::status();
    if (!own_test && charger_test_busy()) return BusyWhy::TestRunning;
    if (twin_live_busy()) return BusyWhy::TwinRun;
    if (pdstress_active()) return BusyWhy::PdStress;   // PD Stress: running or resuming
    if (pdspec_active()) return BusyWhy::PdSpec;
    if (loop_probe_busy()) return BusyWhy::LoopProbe;
    if (fc_release_.busy()) return BusyWhy::FcRelease;
    if (fctrig::scan_running() || fs.state == fc::State::Negotiating || fs.state == fc::State::Active ||
        fctrig::svooc_running())
        return BusyWhy::QcTrigger;
    if (!hold_ok && pd::user_hold(sink) && !fusb302::rd_for_run_on() && !fusb302::reread_own_hold() && !fusb302::self_powered() && !power_source::bus_powered())
        return BusyWhy::PdHold;
    if (sink.epr_mode) return BusyWhy::Epr;
    if (sink.state != pd::SinkState::Idle && sink.state != pd::SinkState::Ready && sink.state != pd::SinkState::Failed)
        return BusyWhy::PdRequest;
    if (ctx_.em_scanning) return BusyWhy::EmScan;
    if (fusb302::identify_status().state == pd::IdState::Running) return BusyWhy::Identify;
    return BusyWhy::None;
}

const char *Ui::busy_reason() const {
    switch (busy_why()) {
    case BusyWhy::TestRunning: return K2_P("Test running. Stop it");
    case BusyWhy::FcRelease: return K2_P("Releasing to 5V. Wait");
    case BusyWhy::QcTrigger: return K2_P("QC trigger on. Stop it");
    case BusyWhy::PdHold: return K2_P("Holding PD. Release it");
    case BusyWhy::Epr: return K2_P("EPR contract on. Exit it");
    case BusyWhy::PdRequest: return K2_P("Requesting PD. Wait");
    case BusyWhy::EmScan: return K2_P("Scanning e-marker. Wait");
    case BusyWhy::Identify: return K2_P("Identifying. Wait");
    case BusyWhy::TwinRun: return K2_P("Twin proof on. Stop it");
#if K2_PDSTRESS
    case BusyWhy::PdStress: return pdstress_.busy_reason();   // "PD Stress on. Stop it" / "PD Stress resuming"
#else
    case BusyWhy::PdStress: return K2_P("PD Stress on. Stop it");   // unreachable: pdstress_active() is false
#endif
    case BusyWhy::LoopProbe: return K2_P("Loop probe on. Stop it");
    case BusyWhy::PdSpec: return K2_P("PD Spec on. Stop it");
    case BusyWhy::None: break;
    }
    return nullptr;
}

// The session block of the remote (GET_STATE part 1). Every value is read from the helper the screen reads it through, so
// the host sees what the panel shows without a second copy of the logic. The list cursor is the shared RowList's, valid
// only on the pages that bind it (and, for the pages that fall back to a non-list view, only while their list is up).
Ui::Session Ui::session() {
    const auto clamp16 = [](uint32_t v) { return static_cast<uint16_t>(v > 0xFFFFu ? 0xFFFFu : v); };
    Session s;
    s.mah = ctx_.meter.mah();
    s.elapsed_s = ctx_.pm_online && ctx_.pm.vbus_mv >= 1000 ? ctx_.meter.elapsed_s(ctx_.now)
                : ctx_.stale() ? ctx_.last.elapsed_s : 0;
    const home::ProtoInfo p = proto_now();
    s.proto_kind = static_cast<uint8_t>(p.kind);
    s.limit_ma = clamp16(p.ma);
    s.max_mv = clamp16(p.max_mv);
    s.typec_ma = clamp16(fusb302::typec_ma());
    s.busy = busy_why();
    s.fc_release = fc_release_.busy();
    const conn::Facts f = passive_facts();
    s.topology = static_cast<uint8_t>(f.topo);
    s.wait_kind = static_cast<uint8_t>(f.wait);
    s.pd_none_why = static_cast<uint8_t>(link_.pd_none_why());
    s.open_cc_mv = f.open_cc_mv < 0 ? 0xFFFF : static_cast<uint16_t>(f.open_cc_mv > 0xFFFE ? 0xFFFE : f.open_cc_mv);
    s.depth = static_cast<uint8_t>(depth_);
    for (unsigned i = 0; i < depth_; i++) s.stack[i] = static_cast<uint8_t>(stack_[i]);
    bool rows = false;
    if (depth_) {
        switch (menu()) {
        case Menu::Trigger: case Menu::Emarker: case Menu::Cards: case Menu::PdTrigger: case Menu::Twin: case Menu::Diagnosis:
        case Menu::Battery: case Menu::Compat:
            rows = list_state().count > 0;
            break;
        case Menu::Spoof: case Menu::Tools: case Menu::CtSettings: case Menu::Supply: case Menu::Fuse: case Menu::ChargeLimit:
            rows = true; break;
        case Menu::Connection: {
            const ConnectionPage &cp = connection_page();
            s.sub = static_cast<uint8_t>(static_cast<uint8_t>(cp.tab()) & kSubTabMask);
            break;
        }
        default: break;
        }
    } else {
        rows = page_ == Page::Settings && !ring_view_;
    }
    if (depth_ && ring_view_) rows = false;   // the ring view moves between pages: no list is being scrolled
    if (rows) {
        const int n = ctx_.rows.count(), c = ctx_.rows.selected();
        s.count = static_cast<uint8_t>(n > 255 ? 255 : n < 0 ? 0 : n);
        s.sel = static_cast<uint8_t>(c < 0 ? 0 : c > 254 ? 254 : c);
    }
    s.home_window = static_cast<uint8_t>(ctx_.keep.home_window);
    s.flags = static_cast<uint8_t>((hold_shown_ ? kSessionHoldCard : 0) | (rotation_notice_until_ ? kSessionRotationNotice : 0) |
                                   (ctx_.em_scanning ? kSessionEmScanning : 0) | (ctx_.em_listen_until ? kSessionEmListening : 0) |
                                   (ctx_.em_quiet ? kSessionEmQuiet : 0) | (ctx_.id_no_device ? kSessionIdNoDevice : 0) |
                                   (ring_view_ ? kSessionRingView : 0));
    s.pc_link = static_cast<uint8_t>(pc_state_);
    s.ring_target = aim_;
    return s;
}

// The loop lock's footer line (8 px a character in the 220 px footer band).
static_assert(fits_px_p(8, loopguard::kLockText, 220), "the loop lock line is wider than the footer band");

// PD Stress asks this one: the same owners as busy_reason() minus the ones a run causes itself (a held contract, the sink state, an
// EPR contract). Its own run is not "foreign".
const char *Ui::foreign_busy() const {
    const auto fs = fctrig::status();
    if (loopguard::locked()) return loopguard::kLockText;   // a run starts nothing above 5 V, a restore waits (k2/core/loop_guard.hpp)
    if (charger_test_busy()) return K2_P("Test running. Stop it");
    if (pdspec_active()) return K2_P("PD Spec on. Stop it");   // PD Stress and the charger test ask this; a remote-started spec run asks nothing while it goes on
    if (loop_probe_busy()) return K2_P("Loop probe on. Stop it");
    if (fc_release_.busy()) return K2_P("Releasing to 5V. Wait");
    if (fctrig::scan_running() || fs.state == fc::State::Negotiating || fs.state == fc::State::Active ||
        fctrig::svooc_running())
        return K2_P("QC trigger on. Stop it");
    if (ctx_.em_scanning) return K2_P("Scanning e-marker. Wait");
    if (fusb302::identify_status().state == pd::IdState::Running) return K2_P("Identifying. Wait");
    return nullptr;
}

void Ui::redraw(uint32_t now_ms) {
    rotation_notice_drawn_ = false;
    paint_incoming(now_ms, now_us(), true);   // the callers have just filled the screen
}

void Ui::erase_outgoing(uint32_t now_ms, PageIf &outgoing) {
    const Rect out_dest = ctx_.content.w == kTwinContentW ? layout_.twin_content : layout_.content;
    ContentViewport viewport(out_dest, ctx_.content.w, ctx_.content.h);
    rotation_notice_drawn_ = false;
    // Erase the outgoing page's ink by replaying its own paint with every pixel forced to
    // kBg: only the pixels it actually drew are rewritten, not the whole screen. The hold
    // card and the notices are part of the screen too, so they go through the same pass.
    lcd::set_erase(true);
    outgoing.invalidate();
    outgoing.sample();
    outgoing.draw_static();
    outgoing.update(now_ms);
    draw_release_notice();
    if (hold_shown_) gfx_fill(ctx_.content, static_cast<int16_t>((ctx_.content.w - 200) / 2), 70, 200, 84, kBg);
    draw_rotation_notice(now_ms);
    draw_toast_overlay(now_ms);
    if (aim_) draw_ring_aim(out_dest);
    lcd::set_erase(false);
    lcd::pill_hold.forget();   // the pills above were drawn in black: nothing is theirs any more
}

void Ui::reset_paint_pipeline() {
    // Only invalidate the row cache here: set_rotation/repaint call start_full_clear() on the
    // same live page and must keep ctx_.rows's ctx_ binding and scroll offset intact.
    ctx_.rows.invalidate();
    footer_error_clear();   // a page switch or full clear: the incoming page's footer says again whether an error is showing
    paint_pending_ = false;
    paint_blank_ = false;
    clear_pending_ = false;
    clear_full_lcd_ = false;
    clear_y_ = clear_y1_ = 0;
    chrome_gaps_pending_ = false;
    toast_clear_pending_ = false;
    lcd::pill_hold.forget();   // a clear or another page: the incoming paint takes the whole panel
    static_pending_ = false;
    ctx_.keep_status = false;
    panel_pending_ = false;
    opp_pending_ = false;
    timing_in_flight_ = false;
    panel_mask_ = 0;
    opp_mask_ = 0;
}

void Ui::forget_chrome() {
    for (uint32_t &s : slot_sig_) s = 0;
    for (uint32_t &s : opp_sig_) s = 0;
}

void Ui::start_full_clear() {
    reset_paint_pipeline();
    forget_chrome();
    if (ctx_.toast.active(ctx_.now)) ctx_.toast.drawn = false;   // the full clear below erases the old pill
    clear_pending_ = true;
    clear_full_lcd_ = true;
    clear_y_ = 0;
    clear_y1_ = static_cast<int16_t>(lcd::kHeight);
    if (aim_ && !paint_off_) draw_ring_aim(active_dest());   // a turn of the screen keeps the ring overlay: the clear goes round it
}

// Clears what the incoming page must not find under it; false = nothing was cleared and the page paints over live ink.
bool Ui::clear_for_incoming(uint32_t now_ms, PageIf &outgoing, bool incoming_opaque, bool detach_rows) {
    const bool clear_toast = ctx_.toast.drawn || fc_release_.busy() || loopguard::locked() || lcd::pill_hold.held(false, lcd::Pill::Warning)
#if K2_PDSTRESS
        || pdstress_.footer() != nullptr
#endif
#if K2_PDSPEC
        || pdspec_.footer() != nullptr
#endif
        ;
    const uint32_t content_px = static_cast<uint32_t>(ctx_.content.w) * static_cast<uint32_t>(ctx_.content.h);
    const int16_t next_w = uses_opp_rail() ? kTwinContentW : 224;
    reset_paint_pipeline();
    toast_clear_pending_ = clear_toast;
    ctx_.toast.clear();
    ctx_.toast.drop_erase();
    if (!incoming_opaque) {
        if (ctx_.content.w == next_w && full_px_ < content_px &&
            (!ctx_.budget || full_px_ <= static_cast<uint32_t>(PaintBudget::kDefaultPx))) {
            PaintBudget *const saved_budget = ctx_.budget;
            ctx_.budget = nullptr;   // small outgoing erase replays completely without slicing
            erase_outgoing(now_ms, outgoing);
            ctx_.budget = saved_budget;
            if (ctx_.budget) ctx_.budget->spent += static_cast<int>(full_px_);
        } else {
            clear_pending_ = true;
            clear_full_lcd_ = false;
            clear_y_ = 0;
            clear_y1_ = ctx_.content.h;
        }
    }
    if (detach_rows) ctx_.rows.detach();
    // Whatever the card and the notice drew is gone now (wiped, or painted over by the opaque page): redraw them on demand.
    rotation_notice_drawn_ = false;
    aim_ = 0;
    hold_shown_ = false;
    hold_px_ = hold_left_ = -1;
    return !incoming_opaque;
}

bool Ui::paint_more(uint32_t now_ms) {
    if (!paint_pending_ || hold_shown_ || paint_off_) return false;
    BudgetScope scope(*this);
    const uint32_t t0 = now_us();
    ctx_.now = now_ms;
    ctx_.slice = true;
    pump_paint(now_ms);
    ctx_.slice = false;
    const uint32_t dt = now_us() - t0;
    if (dt > field_max_us_) field_max_us_ = dt;
    if (timing_pending_) log_timing(now_ms);
    return true;
}

void Ui::paint_incoming(uint32_t now_ms, uint32_t t0, bool blank) {
    BudgetScope scope(*this);
    ring_settle();
    sync_surface();
    if (!blank) clear_menu_gap();
    last_update_ms_ = now_ms;
    current().invalidate();   // the erase pass erased everything the field caches remember; a built page has drawn nothing
    current().sample();
    paint_blank_ = blank;
    chrome_gaps_pending_ = !blank && uses_opp_rail() && kit::kBodyY > 0;
    static_pending_ = true;
    panel_pending_ = true;
    panel_mask_ = 0x0Fu;
    opp_pending_ = uses_opp_rail();
    opp_mask_ = opp_pending_ ? 0x0Fu : 0u;
    // The strip and the rail hold what their signatures say: a slot that shows the same on this page stays. Not after a full clear,
    // a page that covered them, or a minute (a glitch on the wire does not stay for good).
    if (chrome_covered_ || now_ms - chrome_ms_ >= kChromeKeepMs) {
        forget_chrome();
        chrome_ms_ = now_ms;
    }
    chrome_covered_ = current().hides_strip();
    if (!opp_pending_)
        for (uint32_t &s : opp_sig_) s = 0;   // the page paints where the rail was
    paint_t0_us_ = t0;
    paint_px0_ = paint::meter.px_count();
    full_px_ = static_cast<uint32_t>(ctx_.content.w) * static_cast<uint32_t>(ctx_.content.h);
    timing_in_flight_ = true;
    paint_pending_ = true;
    pump_paint(now_ms);
}

// A menu that could not open (stack depth or arena full) is never silent: a log line and a footer notice on the page that stays.
void Ui::refuse_menu(Menu m, const char *why, uint32_t now_ms) {
    K2LOG("[UI] menu %u refused: %s (depth %u, arena %u/%u B)\n", unsigned(m), why, depth_, unsigned(pages_.used()),
          unsigned(kPageArenaBytes));
    notice_ = K2_P("Can't open that here");
    rotation_notice_until_ = now_ms + 3000;
    rotation_notice_drawn_ = false;
    draw_rotation_notice(now_ms);
}

bool Ui::push_menu(Menu m, uint32_t now_ms) {
    // The PD Stress page opens over its own run (a run the remote started shows there, and its BACK stops it); it only reads the session.
    if (ports_busy() && !(m == Menu::PdStress && pdstress_active()) && !(m == Menu::PdSpec && pdspec_active())) {
        K2LOG("[TEST] menu refused: test/release in progress\n");
        return false;
    }
    if (m >= Menu::Count || m == Menu::CableR) return false;   // CableR: retired in 1.4, the id stays reserved
    if (m == Menu::BlackBox) return false;   // the page went 2026-12-12 (captures on the web and k2_remote); the id stays reserved
    // Autorotate, Display, Home boxes, USB Link, Memory and Diag are K2 page rows: their ids (remote page names, tool slot 10)
    // open the K2 page on their section (Diag on its FUSB302 row).
    if (const int row = SettingsPage::alias_row(m); row >= 0) {
        ctx_.keep.settings_sel = row;
        set_page(Page::Settings, now_ms);
        return true;
    }
    if (m == Menu::PdTrigger) m = Menu::Trigger;   // merged into Trigger (2026-12-05): the id stays an alias (remote, web)
    if (depth_ >= kMaxMenuDepth) {
        refuse_menu(m, K2_P("depth"), now_ms);
        return false;
    }
    const uint32_t t0 = now_us();
    PageIf *const outgoing = &current();   // stays alive under the new menu
    PageIf *const page = build_menu(m);
    if (!page) {                           // the arena is full (the static_asserts in ui.hpp keep this unreachable)
        refuse_menu(m, K2_P("arena"), now_ms);
        return false;
    }
    stack_[depth_++] = m;
    ring_view_ = ring_landing_;
    kit::set_browse(ring_view_);
    ctx_.now = now_ms;   // what the page samples as it enters is dated now, not at the last tick
    page->enter();
    const bool blank = clear_for_incoming(now_ms, *outgoing, menu_opaque(m));
    paint_incoming(now_ms, t0, blank);
    return true;
}

bool Ui::open_share(qrshare::Type type, std::uint8_t schema, std::string_view title, std::size_t len, uint32_t now_ms,
                    std::span<const std::uint8_t> ext, std::span<const std::uint8_t> steps_blk) {
    stage_share(type, schema, title, len, ext, steps_blk);
    return show_share(len, now_ms);
}

[[gnu::noinline]] void Ui::stage_share(qrshare::Type type, std::uint8_t schema, std::string_view title, std::size_t len, std::span<const std::uint8_t> ext,
                     std::span<const std::uint8_t> steps_blk) {
    share_rec_.stage(type, schema, title, len, ext, steps_blk);
}

bool Ui::show_share(std::size_t len, uint32_t now_ms) {
    if (!share_rec_.finish()) {
        K2LOG("[SHARE] nothing to share (%u bytes)\n", unsigned(len));
        share_release();
        return false;
    }
    ctx_.now = now_ms;   // enter() times the first part from it
    if (!push_menu(Menu::Share, now_ms)) {
        share_release();   // push_menu logged why
        return false;
    }
    K2LOG("[SHARE] type=%u %uB in %u part(s)\n", unsigned(share_rec_.type()), unsigned(len), share_rec_.parts());
    const qrshare::records::LeftOut &lo = share_rec_.left_out();   // no silent drop: what the one code had no room for
    if (lo.busy) return true;   // the opener logged why (scratch held)
    if (lo.deep)
        K2LOG("[SHARE] card %u: Deep block left out, needs %u bits, one code holds %u\n", unsigned(lo.card_no), unsigned(lo.deep_need_bits),
              unsigned(lo.cap_bits));
    if (lo.steps)
        K2LOG("[SHARE] card %u: steps left out, needs %u bits, one code holds %u\n", unsigned(lo.card_no), unsigned(lo.steps_need_bits),
              unsigned(lo.cap_bits));
    return true;
}

bool Ui::open_share_busy(qrshare::Type type, std::uint8_t schema, std::string_view title, std::size_t len, uint32_t now_ms) {
    stage_share(type, schema, title, len, {}, {});
    share_rec_.mark_busy();
    return show_share(len, now_ms);
}

#if K2_TWIN
bool Ui::open_compat(CompatSeed seed, uint32_t now_ms) {
    compat_seed_ = seed;
    ctx_.now = now_ms;
    if (!push_menu(Menu::Compat, now_ms)) {
        compat_seed_ = {};
        return false;
    }
    return true;
}
#endif

std::span<std::uint8_t> Ui::share_lend() {
    share_release();
    const std::span<std::uint8_t> b = pages_.lend(ShareRecord::kLend);
    share_rec_.use_lent(b);
    return b;
}

void Ui::share_release() {
    if (!share_rec_.lent()) return;
    share_rec_.drop();
    pages_.unlend();
}

bool Ui::pop_menu(uint32_t now_ms) { return depth_ > 0 && pop_to(depth_ - 1, now_ms); }

// Closes every menu above keep_depth in one paint (the top one's ink is what is on screen).
bool Ui::pop_to(unsigned keep_depth, uint32_t now_ms) {
    if (depth_ <= keep_depth) return false;
    const uint32_t t0 = now_us();
    PageIf *const outgoing = pages_.at(depth_);   // the top menu
    while (depth_ > keep_depth) pages_.at(depth_--)->leave();   // menu stack_[i] lives at arena index i + 1
    const bool incoming_opaque = depth_ > 0 ? menu_opaque(stack_[depth_ - 1]) : page_opaque(page_);   // the page below
    const bool blank = clear_for_incoming(now_ms, *outgoing, incoming_opaque);
    pages_.pop_to(depth_ + 1);                     // the page below is the one that was kept
    paint_incoming(now_ms, t0, blank);
    return true;
}

// ---------------------------------------------------------------------------------------
// Button label panel
// ---------------------------------------------------------------------------------------

void Ui::draw_panel() {
    for (unsigned i = 0; i < 4; i++) draw_slot(i);
}

void Ui::sync_panel() {
    for (unsigned i = 0; i < 4; i++)
        if (slot_sig(i) != slot_sig_[i]) draw_slot(i, true);
}

namespace {
struct OppCells {
    kit::OppCell c[4];
    StrBuf<12> txt[4];
};

// fmt3 of a magnitude ("12.3V"), "n/a" when the reading is absent.
void fmt_opp(StrBuf<12> &out, bool ok, uint32_t v, char unit) {
    if (!ok) { out.fmt<"n/a">(); return; }
    char buf[12];
    const std::size_t n = readout::fmt3(buf, v, unit);
    out.put({buf, n});
}
void fmt_opp_adc_v(StrBuf<12> &out, const std::optional<adc::Reading> &r, int32_t mv) {
    if (!r || mv < 0) { out.fmt<"n/a">(); return; }
    out.fmt<"%2V">(mv);
}

// The absent word in every rotation: tag + "n/a" in the narrowest unlinked slot (62 px less 4 of padding).
static_assert((sizeof("SAG n/a") - 1) * kLabelAdv <= static_cast<unsigned>(kOppSlotLen[1] - 4), "the rail n/a fits its cell");

// Slot i of the rail: a spot-coloured reading (no tag) or a dim tag before it (spot 0); its text is oc.txt[i].
void opp_cell(OppCells &oc, unsigned i, std::string_view tag, uint16_t spot, uint16_t ink) {
    kit::OppCell &c = oc.c[i];
    c.tag = tag;
    c.spot = spot;
    c.value = oc.txt[i].view();
    c.value_color = ink;
}

OppCells build_opp_cells(const UiContext &ctx, const kit::OppRailSpec &spec, bool active, pclink::State link) {
    OppCells oc{};
    // Slot 0: uppercase MastheadCell; the names come from rail_title.hpp (at most 8 characters, checked at compile time)
    static_assert(rail::kTitleMax * 6 <= kOppSlotLen[0] - 4, "a rail name fits the title cell");
    for (char ch : spec.title) {
        if (oc.txt[0].view().size() >= rail::kTitleMax) break;
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        oc.txt[0].put_char(ch);
    }
    oc.c[3].link = link;   // the PC-link icon ends the rail, after the readout
    oc.c[0].masthead = true;
    oc.c[0].active = active;
    oc.c[0].value = oc.txt[0].view();
    oc.c[0].value_color = active ? kText : kInk2;
    oc.c[0].dot_count = spec.dot_count;
    oc.c[0].dot_cur = spec.dot_cur;

    const bool stale = ctx.stale();
    const bool ok = ctx.pm_online || stale;
    const power::Metrics &pm = stale ? ctx.last.pm : ctx.pm;
    const uint16_t ink = stale ? kDim : kInk;   // a frozen reading reads dim, never as live (Home keeps its kStale + LAST)
    const auto spot = [stale](uint16_t c) { return stale ? kDim : c; };

    switch (spec.telemetry) {
    case kit::OppTelemetry::Vaw:
        fmt_opp(oc.txt[1], ok, static_cast<uint32_t>(pm.vbus_mv < 0 ? 0 : pm.vbus_mv), 'V');
        opp_cell(oc, 1, {}, spot(kSpotVolt), ink);
        fmt_opp(oc.txt[2], ok, power::magnitude(pm.current_ma), 'A');
        opp_cell(oc, 2, {}, spot(kSpotAmp), ink);
        fmt_opp(oc.txt[3], ok, power::magnitude(pm.power_mw), 'W');
        opp_cell(oc, 3, {}, spot(kWattFill), ink);
        break;

    case kit::OppTelemetry::PeakSag: {
        fmt_opp(oc.txt[1], ctx.extremes.peak_mw() > 0, power::magnitude(static_cast<int32_t>(ctx.extremes.peak_mw())), 'W');
        opp_cell(oc, 1, "PK ", 0, spot(kWattFill));

        const bool has_sag = ctx.extremes.has_sag();
        const uint32_t sag_mv = has_sag ? (ctx.extremes.sag_bp() * ctx.extremes.sag_level_mv() + 5000u) / 10000u : 0u;
        fmt_opp(oc.txt[2], has_sag, static_cast<uint32_t>(static_cast<int32_t>(sag_mv) < 0 ? 0 : static_cast<int32_t>(sag_mv)), 'V');
        opp_cell(oc, 2, "SAG ", 0, spot(kSpotVolt));

        // The cable resistance estimate held this slot until 1.4; the session's highest |A| fills it (Extremes::peak_ma).
        fmt_opp(oc.txt[3], ctx.extremes.peak_ma() > 0, ctx.extremes.peak_ma(), 'A');
        opp_cell(oc, 3, "PK ", 0, spot(kSpotAmp));
        break;
    }

    case kit::OppTelemetry::WattCcDp:
    case kit::OppTelemetry::AmpCcDp:
        if (spec.telemetry == kit::OppTelemetry::WattCcDp) {
            fmt_opp(oc.txt[1], ok, power::magnitude(pm.power_mw), 'W');
            opp_cell(oc, 1, {}, spot(kWattFill), ink);
        } else {
            fmt_opp(oc.txt[1], ok, power::magnitude(pm.current_ma), 'A');
            opp_cell(oc, 1, {}, spot(kSpotAmp), ink);
        }
        fmt_opp_adc_v(oc.txt[2], ctx.analog, ctx.analog ? ctx.analog->cc1_mv : -1);
        opp_cell(oc, 2, "CC1 ", 0, ink);
        fmt_opp_adc_v(oc.txt[3], ctx.analog, ctx.analog ? ctx.analog->dp_mv : -1);
        opp_cell(oc, 3, "D+ ", 0, ink);
        break;
    }
    // An absent reading is the dim word "n/a" (a stale rail keeps its stale ink).
    for (unsigned i = 1; i < 4; i++)
        if (!stale && oc.c[i].value == "n/a") oc.c[i].value_color = kDim;
    return oc;
}

// All of a rail cell's look but its reading; opp_cell_sig adds that.
[[gnu::noinline]] uint32_t opp_cell_layout(PanelEdge opp_edge, int16_t pos, const kit::OppCell &c) {
    uint32_t h = mix_u32(static_cast<uint32_t>(opp_edge) | (static_cast<uint32_t>(pos) << 4) |
                   (static_cast<uint32_t>(c.masthead) << 24) |
                   (static_cast<uint32_t>(c.dot_count) << 25) | (static_cast<uint32_t>(c.dot_cur) << 28) |
                   (static_cast<uint32_t>(c.active) << 31));
    h = mix_u32(h, static_cast<uint32_t>(c.spot) | (static_cast<uint32_t>(c.value_color) << 16));
    h = mix_u32(h, c.tag_color | (static_cast<uint32_t>(c.link) << 16));
    return mix(h, c.tag);
}
uint32_t opp_cell_sig(PanelEdge opp_edge, int16_t pos, const kit::OppCell &c) { return mix(opp_cell_layout(opp_edge, pos, c), c.value) | 1u; }
}  // namespace

// Draws rail slot i. A reading that moved inside an unchanged cell (same tag, colours, length) sends only its glyphs.
void Ui::paint_opp(unsigned i, const Surface &s, PanelEdge opp_edge, TextDir dir, const kit::OppCell &c, uint32_t sig) {
    RailText *t = nullptr;
    std::string_view was;
    if (i > 0 && c.value.size() <= sizeof t->value) {   // not the title cell
        t = &opp_text_[i - 1];
        const uint32_t layout = mix_u32(opp_cell_layout(opp_edge, panel_is_column(opp_edge) ? s.y : s.x, c), static_cast<uint32_t>(c.value.size()));
        // the record is of the paint opp_sig_ speaks for (a capture, or a longer value, leaves it behind); a capture paints all
        if (t->sig == opp_sig_[i] && t->layout == layout && ContentViewport::to_panel()) was = {t->value, c.value.size()};
        t->sig = sig;
        t->layout = layout;
    }
    opp_sig_[i] = sig;
    kit::draw_opp_slot(s, opp_edge, dir, i, c, was);
    if (t) std::memcpy(t->value, c.value.data(), c.value.size());
}

void Ui::draw_opp_slot(unsigned slot) {
    if (slot > 3 || !uses_opp_rail()) return;
    ContentViewport::Pause unscaled_rail;
    const PanelEdge opp_edge = opposite_edge(orient_.edge);
    const OppCells oc = build_opp_cells(ctx_, opp_spec(), !ring_view_, pc_state_);
    const TextDir dir = rail_text_dir(orient_.edge);
    const Rect sr = opp_slot_rect(layout_.opp_rail, opp_edge, dir, slot);   // slot 0 is the title in every rotation
    paint_opp(slot, surface_of(sr), opp_edge, dir, oc.c[slot], opp_cell_sig(opp_edge, panel_is_column(opp_edge) ? sr.y : sr.x, oc.c[slot]));
}

bool Ui::opp_shown(unsigned slot) const {
    if (opp_sig_[slot] == 0) return false;
    const PanelEdge opp_edge = opposite_edge(orient_.edge);
    const OppCells oc = build_opp_cells(ctx_, opp_spec(), !ring_view_, pc_state_);
    const Rect sr = opp_slot_rect(layout_.opp_rail, opp_edge, rail_text_dir(orient_.edge), slot);
    return opp_sig_[slot] == opp_cell_sig(opp_edge, panel_is_column(opp_edge) ? sr.y : sr.x, oc.c[slot]);
}

void Ui::draw_opp_rail() {
    if (!uses_opp_rail()) return;
    for (unsigned i = 0; i < 4; i++) draw_opp_slot(i);
}

void Ui::sync_opp_rail() {
    if (!uses_opp_rail()) return;
    ContentViewport::Pause unscaled_rail;
    const PanelEdge opp_edge = opposite_edge(orient_.edge);
    const OppCells oc = build_opp_cells(ctx_, opp_spec(), !ring_view_, pc_state_);
    const TextDir dir = rail_text_dir(orient_.edge);
    for (unsigned i = 0; i < 4; i++) {
        const Rect sr = opp_slot_rect(layout_.opp_rail, opp_edge, dir, i);
        const uint32_t sig = opp_cell_sig(opp_edge, panel_is_column(opp_edge) ? sr.y : sr.x, oc.c[i]);
        if (sig == opp_sig_[i]) continue;
        paint_opp(i, surface_of(sr), opp_edge, dir, oc.c[i], sig);
    }
}

void Ui::update_lit(int k, bool was_held, uint32_t now_ms) {
    const bool is_held = held(k);
    bool lit = pressed_[k];
    if (is_held && !was_held) { lit = true; lit_since_[k] = now_ms; }
    else if (!is_held && lit && now_ms - lit_since_[k] >= kPressFlashMs) lit = false;
    if (lit == pressed_[k]) return;
    pressed_[k] = lit;
    for (unsigned i = 0; i < 4; i++)
        if (static_cast<int>(slot_button(orient_, i)) == k) draw_slot(i);
}

void Ui::set_pressed(Button b, bool down, uint32_t now_ms) {
    const int k = static_cast<int>(b);
    const bool was_held = held(k);
    if (down && !down_[k]) suppress_rotated_press_[k] = false;
    if (down && !was_held) suppress_chord_[k] = false;
    down_[k] = down;
    update_lit(k, was_held, now_ms);
    feed_chord(now_ms);
}

void Ui::feed_chord(uint32_t now_ms) {
    constexpr int ok = static_cast<int>(Button::Ok), back = static_cast<int>(Button::Back);
    chord_.keys(held(ok), held(back), now_ms);
    if (!chord_.active()) return;
    suppress_chord_[ok] = suppress_chord_[back] = true;   // neither key's own Short / Long / Hold, until pressed afresh
    ring_drop();   // the reboot card takes the middle of the screen
    ctx_.keep.trigger.invalidate_confirmation();
    charger_test_.invalidate_confirmation();
}

void Ui::set_remote_pressed(Button logical, bool down, uint32_t now_ms) {
    const int l = static_cast<int>(logical);
    if (down) {
        if (remote_key_[l]) return;   // already held
        // Back and OK never move; plus / minus light the key that shows their action.
        remote_key_[l] = static_cast<uint8_t>(static_cast<uint8_t>(oriented_button(logical, orient_.rotation, rotate_buttons_)) + 1);
    } else if (!remote_key_[l]) {
        return;
    }
    const int k = remote_key_[l] - 1;
    const bool was_held = held(k);
    if (down && !was_held) suppress_chord_[k] = false;
    remote_down_[k] = down;
    if (!down) remote_key_[l] = 0;
    update_lit(k, was_held, now_ms);
    feed_chord(now_ms);
}

// Reboot HoldCard (design 6.5): shown from kHoldCardMs of the OK + Back chord, counts down to the kChordRebootMs
// reboot, and releasing either key before that removes it and repaints the page. Pixels in content coordinates.
void Ui::update_hold_card(uint32_t now_ms, RebootChord::Step step) {
    const uint32_t ms = chord_.held_ms(now_ms);
    if (step == RebootChord::Step::None) {
        if (hold_shown_) {   // cancelled: wipe the card (an opaque page just paints over it) and repaint the page
            const uint32_t t0 = now_us();
            const bool opaque = depth_ > 0 ? menu_opaque(menu()) : page_opaque(page_);
            const bool blank = clear_for_incoming(now_ms, current(), opaque, false);   // the replay sees hold_shown_ still set
            paint_incoming(now_ms, t0, blank);
        }
        return;
    }
    draw_hold_card(ms);
}

// Fieldbook: an orange card with a 2 px ink frame, the count in font 24 and "release to cancel" in font 12 centred on it,
// and an ink bar filling along its bottom edge towards the reboot. Square corners, like every Fieldbook block.
void Ui::draw_hold_card(uint32_t ms) {
    const Surface &c = ctx_.content;
    constexpr int16_t kY = 70, kW = 200, kH = 84, kF = 2;               // the card, its frame inside (fits 208 and 224)
    const int16_t kX = static_cast<int16_t>((c.w - kW) / 2);
    constexpr int16_t kIn = kW - 2 * kF, kBarH = 10, kBarY = kY + kH - kF - kBarH;
    const int16_t kCountX = static_cast<int16_t>(kX + (kW - 11 * 12) / 2);
    const int16_t kNoteX = static_cast<int16_t>(kX + (kW - 17 * 6) / 2);
    const uint32_t total = kChordRebootMs;
    const int left = hold_secs_left(ms, total);
    const int px = hold_fill_px(ms, total, kIn);
    hold_ms_ = ms;
    if (!hold_shown_) {
        hold_shown_ = true;
        hold_px_ = hold_left_ = -1;
        gfx_fill(c, kX, kY, kW, kF, kInk);
        gfx_fill(c, kX, kY + kH - kF, kW, kF, kInk);
        gfx_fill(c, kX, kY + kF, kF, kH - 2 * kF, kInk);
        gfx_fill(c, kX + kW - kF, kY + kF, kF, kH - 2 * kF, kInk);
        gfx_fill(c, kX + kF, kY + kF, kIn, kH - 2 * kF, kCaution);
        gfx_text(c, kLabelFont, kNoteX, 116, K2_PSV("release to cancel"), kSpotInk, kCaution);
    }
    if (left != hold_left_) {
        hold_left_ = left;
        char t[12] = "Reboot in ";   // k2-plain: char array
        t[10] = static_cast<char>('0' + left);
        t[11] = 0;
        gfx_text(c, kMid, kCountX, 84, t, kSpotInk, kCaution);
    }
    if (px != hold_px_) {
        hold_px_ = px;
        if (px > 0) gfx_fill(c, kX + kF, kBarY, static_cast<int16_t>(px), kBarH, kSpotInk);
    }
}

void Ui::show_rebooting() {
    ContentViewport viewport = content_viewport();
    gfx_text(ctx_.content, kMid, 14, 100, K2_PSV("Rebooting..."), kWarn, kBg);
}

// ---------------------------------------------------------------------------------------
// Input and periodic work
// ---------------------------------------------------------------------------------------

UiAction Ui::on_button(Button b, ButtonEvent ev, uint32_t now_ms) {
    BudgetScope scope(*this);
    const auto event = to_event(b, ev);
    if (!event) return UiAction::None;
    const bool both = down_[static_cast<int>(Button::Minus)] && down_[static_cast<int>(Button::Plus)];
    if ((b == Button::Minus || b == Button::Plus) && both && event->press == Press::Long) {
        ctx_.keep.trigger.invalidate_confirmation();
        charger_test_.invalidate_confirmation();
        if (!rotation_chord_) { rotation_chord_ = true; rotation_gesture(now_ms); }
        return UiAction::None;
    }
    if (rotation_chord_ && (b == Button::Minus || b == Button::Plus)) return UiAction::None;
    if (suppress_rotated_press_[static_cast<int>(b)] || suppress_chord_[static_cast<int>(b)]) return UiAction::None;
    Event mapped = *event;
    mapped.button = oriented_button(b, orient_.rotation, rotate_buttons_);
    return finish_button(dispatch_button(mapped, now_ms), now_ms);
}

UiAction Ui::on_remote_button(Button logical, ButtonEvent ev, uint32_t now_ms) {
    BudgetScope scope(*this);
    const auto event = to_event(logical, ev);
    if (!event) return UiAction::None;
    // Logical key: no orientation mapping, no rotation chord (a remote has no physical key pair to hold). OK and Back
    // never move, so the reboot chord's suppression is indexed the same for both.
    if ((logical == Button::Ok || logical == Button::Back) && suppress_chord_[static_cast<int>(logical)]) return UiAction::None;
    return finish_button(dispatch_button(*event, now_ms), now_ms);
}

UiAction Ui::finish_button(UiAction action, uint32_t now_ms) {
    if (requested_rotation_) {
        const uint8_t target = static_cast<uint8_t>(requested_rotation_ - 1);
        requested_rotation_ = 0;
        set_rotation(target, now_ms);
    }
    return action;
}

UiAction Ui::dispatch_button(Event event, uint32_t now_ms) {
    ContentViewport viewport = content_viewport();
    static const char *const names[4] = {"BACK", "-", "OK", "+"};
    K2LOG("[KEY] [%s] %s page=%d\n", names[static_cast<int>(event.button)],
                event.press == Press::Long ? "long" : event.press == Press::Hold ? "hold" : K2_P("short"), static_cast<int>(page_index()));

    ctx_.now = now_ms;
    if (event.button == Button::Back && event.press == Press::Hold && menu() == Menu::Trigger)
        top_as<TriggerPage>().on_event({Button::Back, Press::Long});
    if (event.button == Button::Back && event.press == Press::Hold && !depth_ && page_ == Page::ChargerTest)
        charger_test_.cancel();
    if (ring_view_) {   // in the ring the keys only move; the page below sees none of them
        ring_key(event, now_ms);
        if (ctx_.toast.active(now_ms)) {
            ctx_.toast.drawn = false;
            draw_toast_overlay(now_ms);
            paint_pending_ = true;
        }
        return UiAction::None;
    }
    // An entered page sees everything first. A short BACK it declines pops its menu, or at the top level (the ring page itself)
    // leaves to the ring; a long BACK nobody takes leaves to the ring from any depth.
    const bool prep_was_pending = clear_pending_ || static_pending_;
    const Dispatch d = depth_ ? dispatch_modal(event, current()) : dispatch(event, current());
    const bool short_back = event.button == Button::Back && event.press == Press::Short;
    // The place pages are menus over Lines (depth 1 is their top level); a menu over any other page is one level down from it.
    const bool top_level = depth_ <= (page_ == Page::Lines || (depth_ == 1 && stack_[0] == Menu::Tools) ? 1 : 0);
    if (d.route == Route::Pop && ring::entered_back(Press::Short, top_level) == ring::Do::None) pop_menu(now_ms);
    else if (page_ == Page::ChargerTest && !depth_ && d.route == Route::Unhandled && short_back) {   // up one level: the list it was opened from
        if (!ct_from_tools_) open_place_actions(bench::Place::Charger, now_ms);
        else if (ring_show(ring::Pos::Tools, now_ms)) ring_enter(now_ms);
    }
    else if (!depth_ && d.route == Route::Unhandled && ring::view_flip(page_, event) != Page::Count) view_switch(ring::view_flip(page_, event), now_ms);
    else if (d.route == Route::Pop || d.global == Global::ToMeter || (d.route == Route::Unhandled && short_back && !depth_)) ring_leave(now_ms);
    else {
        if (prep_was_pending && (clear_pending_ || static_pending_)) {
            current().invalidate();
            paint_pending_ = true;
        }
        if (ctx_.budget && ctx_.budget->more) paint_pending_ = true;
        sync_panel();
        if (uses_opp_rail()) sync_opp_rail();
    }
    if (ctx_.toast.active(now_ms)) {
        ctx_.toast.drawn = false;
        draw_toast_overlay(now_ms);
        paint_pending_ = true;
    }
    return UiAction::None;
}

// ---- the page ring (ui_ring.hpp) -------------------------------------------------------------------------------------------

ring::Pos Ui::ring_position() const {
    const Menu first = depth_ ? stack_[0] : Menu::Count;
    const uint8_t tab = first == Menu::Connection ? static_cast<uint8_t>(connection_page().tab()) : 0;
    if (page_ == Page::ChargerTest && !depth_ && ct_from_tools_) return ring::Pos::Tools;
    return ring::owner(page_, first, tab);
}

Strip Ui::strip_now() const {
    if (!ring_view_) return current().labels();
    Strip l = ring::view_strip(ring_position(), ring::sanitize_target(ctx_.keep.long_back), aim_ != 0);
    l[Button::Ok] = sl::dim_if(l[Button::Ok], aim_ && aim_blocked_);
    return l;
}

kit::OppRailSpec Ui::opp_spec() const {
    kit::OppRailSpec s = current().opp_rail();
    if (ring_view_) {   // the position number replaces the page's dots; an entered page shows its own title
        s.title = ring::mast_name(ring_position(), page_);
        s.dot_count = 0;
        s.dot_cur = 0;
    }
    return s;
}

// Publish the browse state after a build or a repaint (a rotation keeps an entered page entered).
void Ui::ring_settle() {
    kit::set_browse(ring_view_);
}

void Ui::view_switch(Page to, uint32_t now_ms) {
    views_ = ring::note_view(views_, to);
    set_page(to, now_ms);   // ring_landing_ is false: the new view is entered
}

bool Ui::ring_show(ring::Pos pos, uint32_t now_ms) {
    const ring::Target t = ring::target(pos, views_);
    if (ring_blocked(pos)) return false;   // a menu would be refused: change nothing
    BudgetScope scope(*this);
    ring_landing_ = true;
    set_page(t.page, now_ms);
    bool ok = true;
    if (t.menu != Menu::Count) {
        if (t.menu == Menu::Connection) {
            if (!conn_lock_) conn_lock_ = static_cast<uint8_t>(ctx_.keep.link_tab + 1);   // the card it was left on
            conn_overview_next_ = !conn_actions_next_;
        }
        place_next_ = t.menu == Menu::Diagnosis;   // the PD diagnosis opens as the Log place
        ok = push_menu(t.menu, now_ms);
        place_next_ = false;
        if (!ok) { conn_lock_ = 0; conn_actions_next_ = false; conn_overview_next_ = false; }
    }
    ring_landing_ = false;
    return ok;
}

bool Ui::ring_blocked(ring::Pos to) const { return ring::target(to, views_).menu != Menu::Count && ports_busy(); }

void Ui::ring_aim(ring::Pos to, uint32_t now_ms) {
    aim_ = static_cast<uint8_t>(static_cast<uint8_t>(to) + 1);
    aim_ms_ = now_ms;
    aim_blocked_ = to != ring_position() && ring_blocked(to);
    draw_ring_aim(active_dest());
    sync_panel();   // Back reads Cancel
}

void Ui::ring_drop() {
    if (!aim_) return;
    aim_ = 0;
    lcd::pill_hold.drop(lcd::PillHold::kMid, lcd::Pill::Toast);
    paint_pending_ = true;   // the next tick puts the page back in that rectangle (restore_pills)
    sync_panel();
}

// The overlay is up: with no key for ring::kPauseMs its page opens in the ring view. The page already in view only loses the
// overlay, and so does one a run keeps out, after the time its reason takes to read.
void Ui::ring_tick(uint32_t now_ms) {
    const ring::Pos to = static_cast<ring::Pos>(aim_ - 1);
    for (int k = 0; k < 4; k++)
        if (held(k)) aim_ms_ = now_ms;
    const bool here = to == ring_position(), blocked = !here && ring_blocked(to);
    if (blocked != aim_blocked_) return ring_aim(to, now_ms);   // a run started or ended meanwhile
    if (now_ms - aim_ms_ < (blocked ? kToastDefaultMs : ring::kPauseMs)) return;
    ctx_.now = now_ms;
    if (here || !ring_show(to, now_ms)) ring_drop();
}

// The ring overlay: the page before, the aimed page and the page after, over the place in the ring or what keeps the page out.
// At its native size in every rotation, in the middle of the content: clear of the pills' bands.
void Ui::draw_ring_aim(const Rect &dest) {
    constexpr int16_t kW = 208, kH = 44, kSideW = 53, kMidW = kW - 2 - 2 * kSideW, kNameH = 28, kDot = 6, kDotStep = 12;
    static_assert(7 * 12 <= kMidW && 7 * 6 <= kSideW, "a ring page name (7 characters) in font 24 and 12");
    K2_OVERLAP_OK;
    ContentViewport::Pause native;
    const Surface s{static_cast<int16_t>(dest.x + (dest.w - kW) / 2), static_cast<int16_t>(dest.y + (dest.h - kH) / 2), kW, kH};
    const lcd::PillHold::As as(lcd::pill_hold, lcd::Pill::Toast);
    lcd::pill_hold.pill_begin();
    draw_frame(s, 0, 0, kW, kH, 1, kFocus);
    // One line of text centred in a box of kBar, every pixel once; the baseline is `base` under the box's top.
    const auto line = [&s](int16_t x, int16_t y, int16_t w, int16_t h, int16_t base, const Font &f, const char *text, uint16_t ink) {
        const int16_t tw = static_cast<int16_t>(text_width(f, text)), tx = static_cast<int16_t>(x + (w - tw) / 2);
        const int16_t ty = static_cast<int16_t>(y + base - f.ascent), end = static_cast<int16_t>(ty + f.height);
        gfx_fill(s, x, y, w, static_cast<int16_t>(ty - y), kBar);
        gfx_fill(s, x, ty, static_cast<int16_t>(tx - x), f.height, kBar);
        gfx_text(s, f, tx, ty, text, ink, kBar);
        gfx_fill(s, static_cast<int16_t>(tx + tw), ty, static_cast<int16_t>(x + w - tx - tw), f.height, kBar);
        gfx_fill(s, x, end, w, static_cast<int16_t>(y + h - end), kBar);
    };
    const ring::Pos to = static_cast<ring::Pos>(aim_ - 1), here = ring_position();
    const auto name = [&](ring::Pos p, int16_t x, int16_t w, const Font &f, uint16_t ink) {
        line(x, 1, w, kNameH, 22, f, ring::name(p), p != here && ring_blocked(p) ? kFaint : ink);
    };
    name(ring::prev(to), 1, kSideW, kLabelFont, kDim);
    name(to, 1 + kSideW, kMidW, kMid, kInk);
    name(ring::next(to), 1 + kSideW + kMidW, kSideW, kLabelFont, kDim);
    constexpr int16_t kLowY = 1 + kNameH, kLowH = kH - 2 - kNameH;
    if (const char *why = aim_blocked_ ? busy_reason() : nullptr) {
        line(1, kLowY, kW - 2, kLowH, 9, kLabelFont, why, kInk);
    } else {
        gfx_fill(s, 1, kLowY, kW - 2, kLowH, kBar);
        for (int i = 0; i < ring::kCount; i++)
            gfx_fill(s, static_cast<int16_t>((kW - (ring::kCount - 1) * kDotStep - kDot) / 2 + i * kDotStep), kLowY + 3, kDot, kDot,
                     i == ring::place_of(to) ? kFocus : kFaint);
    }
    lcd::pill_hold.pill_end(lcd::PillHold::kMid);
}

void Ui::ring_enter(uint32_t now_ms) {
    ring_view_ = false;
    kit::set_browse(false);
    sync_panel();
    if (uses_opp_rail()) sync_opp_rail();
    if (!paint_pending_) {
        ContentViewport viewport = content_viewport();
        current().update(now_ms);
    }
}

// Depth 1 and already the ring target's own menu, tab and base page, at rest: leaving then only flips the view and repaints
// the strip, the rail and the list focus. Every other chain (a tool page, a deeper menu, an Actions sub-page) is rebuilt at its top.
bool Ui::ring_page_rests() const {
    if (depth_ != 1) return false;
    const ring::Target t = ring::target(ring_position(), views_);
    if (t.menu == Menu::Count || t.menu != stack_[0] || t.page != page_) return false;
    switch (t.menu) {
    case Menu::Connection: return connection_page().ring_rest();
    case Menu::Tools: return true;
    case Menu::Diagnosis: return diagnosis_page().ring_rest();
    default: return false;
    }
}

void Ui::ring_leave(uint32_t now_ms) {
    if (page_ == Page::ChargerTest && !depth_) (void)charger_test_.stop();   // leaving the run's page ends it, and frees the ports for the place
    if ((depth_ > 0 && !ring_page_rests()) || page_ == Page::ChargerTest) {
        if (ring_show(ring_position(), now_ms)) return;   // the ring page again, at its top
        if (depth_ > 0) {   // refused (a run owns the ports): the menu goes, the base page (a two-view stop: its kept view) shows in the ring
            const ring::Target bt = ring::target(ring::owner(page_, Menu::Count, 0), views_);
            ring_landing_ = true;
            set_page(bt.menu == Menu::Count ? bt.page : page_, now_ms);
            ring_landing_ = false;
            return;
        }
    }
    ring_view_ = true;
    kit::set_browse(true);
    sync_panel();
    if (uses_opp_rail()) sync_opp_rail();
    if (!paint_pending_) {
        ContentViewport viewport = content_viewport();
        current().update(now_ms);
    }
}

void Ui::ring_key(Event e, uint32_t now_ms) {
    const ring::Pos cur = ring_position();
    const ring::Step s = ring::view_key(cur, aim_ != 0, aim_ ? static_cast<ring::Pos>(aim_ - 1) : cur, e, ring::sanitize_target(ctx_.keep.long_back));
    switch (s.what) {
    case ring::Do::Aim: ring_aim(s.to, now_ms); break;
    case ring::Do::Show: case ring::Do::Open:
        if (!ring_show(s.to, now_ms)) ring_aim(s.to, now_ms);   // a run keeps it out: the overlay says so
        else if (s.what == ring::Do::Open) ring_enter(now_ms);
        break;
    case ring::Do::Enter: ring_drop(); ring_enter(now_ms); break;
    case ring::Do::Drop: ring_drop(); break;
    case ring::Do::None: case ring::Do::Leave: break;
    }
}

void Ui::open_place(bench::Place p, uint32_t now_ms) {
    BudgetScope scope(*this);
    if (p == bench::Place::Battery) {
        if (ring_show(ring::Pos::Tools, now_ms)) {
            ring_enter(now_ms);
            push_menu(Menu::Battery, now_ms);
        }
        return;
    }
    constexpr ring::Pos kPos[bench::kPlaces] = {ring::Pos::Home, ring::Pos::Link, ring::Pos::Link, ring::Pos::Link,
                                                ring::Pos::Tools, ring::Pos::Log, ring::Pos::K2};
    const ring::Pos pos = kPos[static_cast<int>(p) < bench::kPlaces ? static_cast<int>(p) : 0];
    if (pos == ring::Pos::Link) {
        const conn::Tab tab = p == bench::Place::Cable ? conn::Tab::Cable
                            : p == bench::Place::Device ? conn::Tab::Sink
                            : conn::Tab::Source;
        conn_lock_ = static_cast<uint8_t>(static_cast<uint8_t>(tab) + 1);
    }
    const bool shown = ring_show(pos, now_ms);
    if (!shown) {
        conn_lock_ = 0;
        conn_overview_next_ = false;
    } else if (ring::can_enter(pos)) {
        ring_enter(now_ms);
    }
}

void Ui::open_place_actions(bench::Place p, uint32_t now_ms) {
    conn_actions_next_ = true;
    open_place(p, now_ms);
    conn_actions_next_ = false;
}

bool Ui::run_action(Action a, uint32_t now_ms, bool confirm) {
    BudgetScope scope(*this);
    ContentViewport viewport = content_viewport();
    // The confirm flag overrides no refusal: inline, every active TX (Identify, the VCONN cable read) is refused
    // outright - an inline K2 has no PD role of its own (2026-11-10). It is only the remote's "yes" for an action that
    // can raise the output above 5 V (remote::action_needs_confirm: FcScan), handed on to the driver.
    // FcReset still ends a stuck release, but never a charger test (it cancelled one silently, 2026-12-08: stop is the way).
    if (ports_busy() && (a != Action::FcReset || charger_test_busy())) {
        K2LOG("[TEST] action refused: charger test owns ports\n");
        return false;
    }
    switch (a) {
    case Action::PdRescan: {
        // A spoof armed: a Get_Source_Cap would keep the list of the cable the charger read at its attach; present the identity.
        // A press: like the Ask it takes over a 5 V contract nobody holds; a level somebody asked for and the supply's 5 V keep the Ra off.
        const PresentResult pr = present_armed(now_ms, !pd::user_hold(fusb302::sink_status()) && !guard::hw::service().holds());
        if (pr == PresentResult::Busy) return false;
        spoof_unshown_ = pr == PresentResult::Refused && ctx_.cables.armed();   // then the plain one
        if (const char *why = spoof_unshown()) present_say(why, now_ms);
        const bool ok = pr == PresentResult::Started || pr == PresentResult::Comeback || wake_source();
        if (menu() == Menu::Connection) top_as<ConnectionPage>().update(now_ms);
        if (!ok) return false;
        break;
    }
    case Action::EmarkerScan: {
        if (em_step_ != EmStep::Off) return false;   // a read (or its CC cycle) in flight
        const pd::EmarkerMode mode = emarker_is_vconn() ? pd::EmarkerMode::Vconn : pd::EmarkerMode::Sniff;
        K2LOG("[EMK] mode=%s attached=%d inline=%d stale=%d pm_online=%d vbus=%dmV cable_seq=%u seen=%u\n",
                    mode == pd::EmarkerMode::Sniff ? K2_P("sniff") : K2_P("vconn"), int(link_.attached()), int(link_.inline_mode()),
                    int(link_.cable_stale()), int(ctx_.pm_online), int(ctx_.vbus_fast_mv),
                    unsigned(fusb302::cable_seq()), unsigned(cable_seq_seen_));
        ctx_.em_scanning = true;
        ctx_.em_listen_until = 0;
        emk_ask_ = false;
        em_cut_ = false;
        ctx_.em_found = false;
        ctx_.em_quiet = false;
        refresh_action_views(now_ms);
        // The VCONN scan also reads the cable's SVIDs and modes (and SOP'' on an active one); a sniff only reports. The VCONN scan
        // steps from the driver's service tick (it held the main loop ~684 ms, 2026-12-10): em_poll() lands its result.
        if (mode == pd::EmarkerMode::Vconn && fusb302::cable_scan_start(true)) {
            em_step_ = EmStep::Scan;
            em_poll(now_ms);
            break;
        }
        // A refused VCONN read (inline, the Ra mode) or a sniff: no scan ran, the result is here now.
        em_done(mode == pd::EmarkerMode::Sniff && fusb302::read_emarker(false, mode), now_ms, mode);
        break;
    }
    case Action::Identify:
        // Inline there is no confirm: an inline K2 never transmits (a second sink on a live wire
        // resets the link, 2026-11-10). The driver refuses; the Sink tab shows the sniffed identity.
        {
            const IdResult r = identify(now_ms);
            refresh_action_views(now_ms);
            return r == IdResult::Started;
        }
    case Action::EnergyReset:
        ctx_.meter.reset(now_ms);
        ctx_.trend.clear();
        ctx_.extremes.reset();     // and Home's PEAK / SAG and the card cycle
        ctx_.keep.boxes.reset();
        ctx_.keep.attention.reset();
        ctx_.live.clear();   // OK on Home also drops the frozen LAST state
        K2LOG("[UI] energy meter reset\n");
        current().update(now_ms);
        break;
    case Action::FcScan:     // only the remote reaches this: the dispatcher and Remote::action refuse it without the confirm byte,
                             // and the driver asks again (a screen scan goes through the Review page, never here)
        fctrig::scan_start(confirm);
        break;
    case Action::FcReset:
        reset_fc(now_ms);
        break;
    }
    return true;
}

// ---------------------------------------------------------------------------------------
// Active PD: trigger and identify
// ---------------------------------------------------------------------------------------

static bool same_choice(const pd::Choice &a, const pd::Choice &b) {
    return a.pos == b.pos && a.mv == b.mv && a.ma == b.ma;
}

Ui::TriggerOutcome Ui::trigger(const pd::Choice &c, uint32_t now_ms, bool confirm, bool over_load) {
    ContentViewport viewport = content_viewport();
    if (ports_busy()) {
        K2LOG("[TEST] PD request refused: test running\n");
        return {pd::Err::Busy, false};
    }
    if (pd::is_fake()) return {pd::Err::NoCaps, false};
    if (guard::hw::service().holds()) {
        K2LOG("[GUARD] PD request refused: supply on or fuse tripped\n");
        return {pd::Err::Busy, false};
    }
    const bool above_5v = trigger_needs_confirm(pd::active_caps(), c, ctx_.cap_mv);
    if (above_5v && loopguard::locked()) {   // before the confirm prompt: nothing to confirm (the sink refuses the same, OverCap)
        K2LOG("[LOOP] trigger PDO%u refused: 5V lock\n", c.pos);
        ctx_.trig_armed = false;
        return {pd::Err::OverCap, false};
    }
    // Lab over-load: the confirm rule is judged first, so a refused-attach state cannot skip it (both flags needed).
    if (pd::over_load_verdict(over_load, above_5v, confirm) == pd::OverLoadVerdict::NeedConfirm) {
        K2LOG("[UI] trigger PDO%u over-load above 5V needs confirm\n", c.pos);
        return {pd::Err::Ok, true};
    }
    if (fusb302::trigger_refusal() != pd::TriggerRefusal::None) {   // before any confirm prompt: no TX ever
        const pd::Err e = fusb302::sink_request(c, confirm, over_load);     // logs [PD] trigger refused: inline (reason) / over-load allowed
        ctx_.trig_armed = false;
        return {e, false};
    }
    if (above_5v && !confirm) {
        K2LOG("[UI] trigger PDO%u needs confirm\n", c.pos);
        return {pd::Err::Ok, true};
    }
    const pd::Err e = send_request(c, confirm, over_load);
    K2LOG("[UI] trigger PDO%u %umV %umA -> %s\n", c.pos, c.mv, c.ma, pd::err_name(e));
    ctx_.trig_armed = false;
    current().update(now_ms);
    return {e, false};
}

pd::Err Ui::send_request(const pd::Choice &c, bool confirm, bool over_load) {
    const pd::SourceCaps &caps = pd::active_caps();
    asked_.drop();
    const bool listed = !over_load && c.pos != 0 && c.pos <= caps.num_pdos;
    const bool old_list = listed && fusb302::list_left();   // the last attach's: nobody hears a Request, the level waits for the next one
    if (!old_list)
        if (const pd::Err e = fusb302::sink_request(c, confirm, over_load); e != pd::Err::Ok || !listed) {
            // Busy with a Request, EPR entry or re-announce of our own: the level waits for it. Anyone else's hold refuses.
            const pd::BusyWhy why = fusb302::busy_why();
            if (e != pd::Err::Busy || !listed || (why != pd::BusyWhy::Negotiating && why != pd::BusyWhy::Prepare)) return e;
            asked_.queue(caps, c, systick::millis(), fusb302::caps_count());
            K2LOG("[PD] asked %u mV: waits for our own Request\n", unsigned(asked_.mv()));
            return pd::Err::Ok;
        }
    asked_.follow(caps, c, systick::millis(), fusb302::caps_count(), old_list);
    if (old_list) present_for_list();
    return pd::Err::Ok;
}

void Ui::log_not_offered() {
    K2LOG("[PD] pd attach refused: %u mV at %u mA is not offered (offered %u mA, ceiling %d mV), 5 V held\n", unsigned(asked_.mv()),
          unsigned(asked_.ma()), unsigned(asked_.top_ma()), int(ctx_.cap_mv));
}

void Ui::present_for_list() {
    fusb302::unit_attach(false);
    fusb302::try_other_line_once();
}

void Ui::follow_request() {
    const pd::SinkStatus &sk = fusb302::sink_status();
    attach_wait::Facts f;
    f.now = systick::millis();
    f.vbus_mv = power::vbus_fast_mv().value_or(-1);
    f.caps_seq = fusb302::caps_count();
    f.cap_mv = ctx_.cap_mv;
    f.preparing = fusb302::busy_why() == pd::BusyWhy::Prepare;
    f.rp = fusb302::active_cc() != 0;
    const fc::State fcs = fctrig::status().state;   // Failed is over (also a "failed" adapter detection)
    f.blocked = ports_busy() || link_.inline_mode() || fusb302::trigger_refusal() != pd::TriggerRefusal::None ||
                fcs == fc::State::Negotiating || fcs == fc::State::Active || fctrig::scan_running() || guard::hw::service().holds();
    pd::Choice c;
    switch (asked_.poll(f, sk, pd::active_caps(), c)) {
    case attach_wait::Act::None:
    case attach_wait::Act::Wait: return;
    case attach_wait::Act::Listen:
        if (sk.state == pd::SinkState::Idle && !fusb302::self_powered()) present_for_list();   // else the new list is answered, or the Rd is pinned
        return;
    case attach_wait::Act::Ask: {
        const pd::Err e = fusb302::sink_request(c, true);   // confirmed when it was asked: only a confirmed level above 5 V gets here
        if (e == pd::Err::Busy) return;
        if (e == pd::Err::Ok) asked_.asked();
        else asked_.refuse(pd::SinkResult::OverCap);
        break;
    }
    case attach_wait::Act::Ended: break;
    }
    if (asked_.why() == pd::SinkResult::NotOffered) log_not_offered();
    else K2LOG("[PD] asked %u mV: PDO%u %s\n", unsigned(asked_.mv()), unsigned(c.pos), asked_.pending() ? K2_P("sent again") : pd::result_name(asked_.why()));
}

Ui::TriggerOutcome Ui::device_trigger(const pd::Choice &c, uint32_t now_ms) {
    ContentViewport viewport = content_viewport();
    if (!pd::is_fake() && trigger_needs_confirm(pd::active_caps(), c, ctx_.cap_mv)) {
        const bool armed = ctx_.trig_armed && same_choice(c, trig_choice_) && now_ms < trig_until_;
        if (!armed) {
            ctx_.trig_armed = true;
            trig_choice_ = c;
            trig_until_ = now_ms + kConfirmWindowMs;
            K2LOG("[UI] trigger PDO%u above 5V: OK again to confirm\n", c.pos);
            current().update(now_ms);
            return {pd::Err::Ok, true};
        }
        return trigger(c, now_ms, true);
    }
    return trigger(c, now_ms, false);
}

void Ui::trigger_release(uint32_t now_ms) {
    ContentViewport viewport = content_viewport();
    cancel_charger_test();
    cancel_twin();
    fusb302::sink_release();
    trigger_forget();
    K2LOG("[UI] trigger release to 5V\n");
    current().update(now_ms);
}

void Ui::stop_fc(uint32_t now_ms) {
    fctrig::stop();
    const bool was = fc_release_.busy();
    fc_release_.start(now_ms);
    if (!was) K2LOG("[UI] fc release start vbus=%d\n", static_cast<int>(ctx_.vbus_fast_mv));
}

void Ui::reset_fc(uint32_t now_ms) {
    if (fc_release_.state() != trig::Release::State::Unsafe) return stop_fc(now_ms);
    fctrig::stop();
    fc_release_.reset(now_ms);                        // Unsafe ends here, whatever VBUS reads
    fc_release_changed(trig::Release::State::Unsafe);   // repaint and log: tick sees no change (this ran outside it)
}

void Ui::fc_release_changed(trig::Release::State previous) {
    const auto now = fc_release_.state();
    const bool was_busy = previous == trig::Release::State::Releasing || previous == trig::Release::State::Unsafe;
    if (now != trig::Release::State::Safe && now != trig::Release::State::Unsafe && !was_busy) return;
    current().invalidate();   // the toast / footer goes or changes
    paint_pending_ = true;
    const auto end = fc_release_.end();
    K2LOG("[UI] fc release %s vbus=%d\n", now == trig::Release::State::Safe ? K2_P("safe") : now == trig::Release::State::Unsafe ?
          K2_P("unsafe") : end == trig::Release::End::Timeout ? K2_P("ended: timeout") : end == trig::Release::End::Reset ?
          K2_P("ended: reset") : K2_P("ended: no source"), static_cast<int>(ctx_.vbus_fast_mv));
}

bool Ui::trigger_hard_reset(uint32_t now_ms, bool lab_inline) {
    ContentViewport viewport = content_viewport();
    cancel_charger_test();
    cancel_twin();
    const bool ok = fusb302::sink_hard_reset(lab_inline);
    ctx_.trig_armed = false;
    asked_.other_command();
    K2LOG("[UI] trigger hard reset%s: %s\n", lab_inline ? K2_P(" (lab inline)") : "", ok ? "sent" : K2_P("refused"));
    current().update(now_ms);
    return ok;
}

bool Ui::link_reset_inline() const {
    if (link_.inline_mode() || ctx_.inline_mode || fusb302::inline_mode() || fusb302::sink_downstream())
        return true;
    const pd::SinkStatus &sk = fusb302::sink_status();
    const bool k2_owns = sk.state == pd::SinkState::Ready || sk.held ||
                         fusb302::pin_rd() != 0 || fusb302::rd_for_run_on() || fusb302::self_powered();
    if (k2_owns) return false;
    if (fusb302::contract().valid) return true;   // foreign contract sniffed on the wire
    const uint8_t acc = fusb302::active_cc();
    if (!link_.attached() || acc == 0) return false;
    // Live VBUS above vSafe5V with no K2-owned contract, or an Rp/Rd divider in the sink band while K2
    // is not pulling Rd, means an active downstream sink sits inline even if K2 attached mid-session.
    if (ctx_.pm_online && ctx_.vbus_fast_mv > pd::kVSafe5MaxMv) return true;
    const int32_t acc_mv = (ctx_.analog && acc == 1) ? ctx_.analog->cc1_mv
                         : (ctx_.analog && acc == 2) ? ctx_.analog->cc2_mv : -1;
    return acc_mv >= 0 && pd::sink_present(acc_mv);
}

Ui::LinkResetResult Ui::link_reset(bool confirmed, uint32_t now_ms, bool allow_bus_powered, bool inline_known) {
    spoof_unshown_ = false;
    if (ports_busy() || reset_gap_) return LinkResetResult::Busy;
    asked_.other_command();   // inline (its only refusals) no level waits either
    const bool inl = inline_known || link_reset_inline();
    if (inl) {
        if (!allow_bus_powered && (fusb302::self_powered() || power_source::bus_powered())) return LinkResetResult::SelfPowered;
        if (!confirmed) return LinkResetResult::NeedConfirm;
        held::clear_for_reset();
        const bool sent = fusb302::sink_hard_reset(true);
        K2LOG("[UI] link reset (inline Hard Reset): %s\n", sent ? "sent" : K2_P("refused"));
        return sent ? LinkResetResult::HardReset : LinkResetResult::NoLink;
    }
    const pd::SinkStatus &sk = fusb302::sink_status();
    // An armed spoof stays out of the bare Hard Reset shortcut so PdRescan presents it via Ra + attach.
    if (!emk_spoof::active() && sk.state == pd::SinkState::Ready && !fusb302::self_powered() && !power_source::bus_powered()) {
        const bool need_cable = !fusb302::emarker().valid || link_.cable_stale();
        if (need_cable) {
            held::clear_for_reset();
            hr_recover_.cancel();
            survey::on_link_reset();
            fusb302::unit_detach();
            reset_gap_ = true;
            reset_gap_until_ = now_ms + pd::kRdOffGapMs;
            K2LOG("[UI] link reset (CC cycle for cable): detaching %u ms\n", unsigned(pd::kRdOffGapMs));
            return LinkResetResult::Cycled;
        }
        held::clear_source_for_reset();
        const bool epr = sk.epr_mode;
        if (fusb302::sink_hard_reset(false)) {
            hr_recover_.arm(now_ms, epr);
            survey::on_link_reset();   // the new contract is read again, SCEDB included (an on_refresh would spend the attach)
            K2LOG("[UI] link reset (sink Hard Reset): sent\n");
            return LinkResetResult::HardReset;
        }
    }
    held::clear_for_reset();
    if (run_action(Action::PdRescan, now_ms)) return LinkResetResult::Cycled;
    return LinkResetResult::Busy;
}

Ui::IdResult Ui::identify(uint32_t now_ms) {
    ContentViewport viewport = content_viewport();
    if (ports_busy()) {
        K2LOG("[TEST] Identify refused: test running\n");
        return IdResult::Refused;
    }
    // Inline the driver refuses below (identify_start never transmits inline); what the wire already
    // showed - the phone's Discover Identity ACK, Sink_Capabilities, Requests - fills the Sink tab,
    // marked as sniffed.
    // A device ALONE on the K2 (a dual-role phone; VBUS dark, no source caps this attach, wait_kind
    // DualRolePort) is identified actively: the link state decides, not the ADC precheck below - mid-toggle
    // both CC lines can read low for a moment, which is not "no device". The driver presents Rd for it.
    const bool alone = pd::identify_alone(link_.inline_mode() || ctx_.inline_mode, ctx_.pm_online,
                                          ctx_.pm_online ? ctx_.vbus_fast_mv : -1, fusb302::caps_this_attach(),
                                          link_.wait_kind());
    ctx_.id_no_device = !alone && ctx_.no_device();
    if (ctx_.id_no_device) {   // nothing on CC and no VBUS: transmitting would only burn the retries
        K2LOG("[UI] identify refused: no device (no Rp on CC, VBUS low)\n");
        refresh_action_views(now_ms);
        return IdResult::NoDevice;
    }
    const bool ok = fusb302::identify_start();
    // An inline K2 never transmits, not even confirmed: the wire's own sniffed identity
    // (Discover Identity ACK, Sink_Capabilities, Requests) is what the Sink tab shows.
    const bool inline_refusal = !ok && fusb302::inline_mode();
    // Fixed phrases stay in the format string: a %s is cut at 12 bytes by the binlog.
    if (ok) {
        if (alone) K2LOG("[UI] identify started (device alone on the K2)\n");
        else K2LOG("[UI] identify started\n");
    } else if (inline_refusal) {
        K2LOG("[UI] identify refused: inline (no TX; the Sink tab shows the sniffed identity)\n");
    } else {
        K2LOG("[UI] identify refused\n");
    }
    refresh_action_views(now_ms);
    return ok ? IdResult::Started : inline_refusal ? IdResult::Inline : IdResult::Refused;
}

void Ui::debug_fake_pdos(uint8_t n, uint32_t now_ms) {
    BudgetScope scope(*this);
    ContentViewport viewport = content_viewport();
    pd::set_fake(n);
    if (n == 0) {
        link_.clear_force();
        fusb302::clear_source();   // the driver's list goes too, so the remote state agrees
        held::clear_for_reset();
    }
    K2LOG("[UI] debug fake pdos: %d\n", int(n));
    current().update(now_ms);
}

void Ui::debug_link(bool attached, uint32_t now_ms) {
    BudgetScope scope(*this);
    ContentViewport viewport = content_viewport();
    if (attached) link_.force_attached(now_ms);
    else link_.force_detached(now_ms);
    if (!attached) {
        fusb302::clear_source();
        held::clear_for_reset();
        // A real detach at the CC level too: every owner of Rd is dropped and Rd stays off for the hold, so the charger
        // sees the sink leave (a display-only override left a stuck Rd in place, hardware 2026-11-06).
        const bool cc = fusb302::cc_detach();
        K2LOG("[UI] debug detach: CC level %d\n", int(cc));
    }
    K2LOG("[UI] debug link: %s\n", attached ? K2_P("attach") : K2_P("detach"));
    current().update(now_ms);
}

// The views an action reports into: the Connection page (status bar) and the saved-cables browser.
void Ui::refresh_action_views(uint32_t now_ms) {
    ContentViewport viewport = content_viewport();   // rotated layouts scale the logical content onto the panel
    if (menu() == Menu::Connection) top_as<ConnectionPage>().update(now_ms);
    else if (menu() == Menu::Emarker) top_as<EmarkerPage>().update(now_ms);
}

// The person's own act. A tripped fuse or a running supply holds the output, as it refuses `pd attach`.
bool Ui::attach_detached() {
    if (!fusb302::cmd_detached() || ports_busy() || guard::hw::service().latched() || guard::hw::service().holds() || !port_cable::present()) return false;
    pd::set_fake(0); link_.clear_force();
    port_cable::cancel();
    K2LOG("[UI] attaching again after pd detach\n");
    fusb302::unit_attach(false);
    fusb302::try_other_line_once();
    survey::on_link_reset();
    return true;
}

bool Ui::wake_source() {
    // A running re-read is the wake already: a rescan over it would cycle CC in its attach.
    if (ports_busy()) return false;   // run_action logged it
    if (reset_gap_ || fusb302::rescan_running() || fusb302::reread_status().state == pd::RereadState::Running) {
        K2LOG("[RESCAN] busy: a re-read or a link reset is in flight\n");
        return false;
    }
    pd::set_fake(0); link_.clear_force();   // as rescan_source: a press drops a debug / forced link first
    const bool dark = ctx_.pm_online && ctx_.vbus_fast_mv >= 0 && ctx_.vbus_fast_mv < raguard::kVbusAttachedMv;
    if (dark && fusb302::sink_status().state != pd::SinkState::Ready && auto_read_block() == pd::SvWhy::None &&
        fusb302::reread_start(pd::kRereadGetCap)) {
        survey::on_link_reset();   // let the attach's auto-read survey query ID/SVIDs/Modes/CapsExt/Mfr/Epr
        return true;
    }
    return rescan_source();
}

void Ui::hr_recover_poll(uint32_t now_ms) {
    const bool blocked = ports_busy() || auto_read_block() != pd::SvWhy::None || emk_spoof::active();   // a plain wake under a spoof: no cable read
    if (hr_recover_.step(now_ms, ctx_.pm_online ? ctx_.vbus_fast_mv : -1, blocked) != pd::HrRecovery::Act::Wake) return;
    K2LOG("[UI] link reset: VBUS did not come back, waking the source\n");
    (void)wake_source();
}

void Ui::reset_gap_poll(uint32_t now_ms) {
    if (!reset_gap_) return;
    if (ports_busy() || link_.inline_mode() || fusb302::inline_mode() || fusb302::sink_downstream()) {
        reset_gap_ = false;
        if (!ports_busy()) fusb302::rd_gap_end();
        K2LOG("[UI] link reset: CC cycle cancelled\n");
        return;
    }
    if (static_cast<int32_t>(now_ms - reset_gap_until_) < 0) return;
    reset_gap_ = false;
    fusb302::rd_gap_end();
    const bool ok = fusb302::reread_start(pd::kRereadGetCap);
    if (ok) survey::on_link_reset();
    K2LOG("[UI] link reset: CC cycle done, re-read %s\n", ok ? K2_P("started") : K2_P("refused"));
}

bool Ui::rescan_source() {
    if (ports_busy()) return false;
    pd::set_fake(0); link_.clear_force();
    // core/rescan.cpp decides: passive inline, a Get_Source_Cap on a live contract, else the CC cycle (bridged by the Rescan
    // marker on a K2 that lives on the charger). Busy = a negotiation is in flight: nothing happened.
    // The survey (core/survey.cpp) runs from the same press: the questions the page cannot answer from what it heard. A survey
    // still reading owns the sink's gate, so a second press waits for it.
    const bool reading = survey::running();
    if (reading) K2LOG("[RESCAN] busy: the charger read is still running\n");   // the attach's auto read, or an earlier press
    const rescan::Result res = reading ? rescan::Result::Busy : rescan::request();
    if (!reading) survey::on_refresh(res, false);   // ports_busy() was refused above: no charger test
    return res != rescan::Result::Busy;
}

bool Ui::open_connection(conn::Tab tab, bool spoof, uint32_t now_ms) {
    BudgetScope scope(*this);
    if (menu() == Menu::Connection && !spoof && connection_page().spec_mode() && connection_page().tab() == tab) {   // already on this place
        ring_drop();
        ContentViewport viewport = content_viewport();
        pump_paint(now_ms);
        return true;
    }
    if (depth_ > 0) set_page(page_, now_ms);   // a single Connection over the page, whatever was open
    ctx_.now = now_ms;
    conn_lock_ = static_cast<uint8_t>(static_cast<uint8_t>(tab) + 1);
    conn_actions_next_ = spoof;
    conn_overview_next_ = false;
    if (!push_menu(Menu::Connection, now_ms)) { conn_lock_ = 0; conn_actions_next_ = false; conn_overview_next_ = false; return false; }
    if (spoof) return push_menu(Menu::Spoof, now_ms);
    pump_paint(now_ms);
    return true;
}

bool Ui::land_rescanned(uint32_t now_ms) {
    BudgetScope scope(*this);
    if (!open_connection(conn::Tab::Source, false, now_ms)) return false;
    ContentViewport viewport = content_viewport();
    ConnectionPage &conn = top_as<ConnectionPage>();
    conn.say(K2_P("Rescanned (rebooted)"), now_ms);
    // A presented read's comeback (rescan::present): the boot armed the identity and the Ra, the charger has read the cable.
    if (rdcomeback::found().cable.kind != ctcable::Kind::Off && fusb302::ra_active()) {
        present_req0_ = 0;
        present_.begin_wait(now_ms);
    }
    pump_paint(now_ms);
    return true;
}

namespace {
rescanbridge::EmkFacts emk_facts(const pd::Link &link, bool busy, bool owner_busy) {
    rescanbridge::EmkFacts f;
    f.attached = link.attached();
    f.inline_mode = link.inline_mode() || fusb302::inline_mode();
    f.ra_active = fusb302::ra_active();
    f.sink_downstream = fusb302::sink_downstream();
    f.ports_busy = busy;
    f.port_owner_busy = owner_busy;
    f.legacy_only = fusb302::legacy_only_active();
    f.pin = fusb302::pin_rd();
    f.host = usb::configured();
    return f;
}
}  // namespace

bool Ui::emk_cycle_allowed_now() const {
    return rescanbridge::emk_cycle_allowed(emk_facts(link_, ports_busy(), port_owner_busy()));
}

bool Ui::emk_ask_now() const { return rescanbridge::emk_ask_first(emk_facts(link_, ports_busy(), port_owner_busy())); }

bool Ui::emk_reboot_go() {
    if (!emk_cycle_allowed_now() || !rescan::emarker_cycle()) return false;   // a self-powered K2 dies inside the cycle
    if (fusb302::cable_gap_running()) {   // the cycle runs from the driver's tick: the read stays "scanning" through it
        ctx_.em_scanning = true;
        em_step_ = EmStep::Gap;
        refresh_action_views(systick::millis());
        return true;
    }
    em_cycle_over(systick::millis());   // the blocking cycle (a pinned Rd) is over already
    return true;
}

void Ui::em_cycle_over(uint32_t now_ms) {
    ctx_.em_scanning = false;
    ctx_.em_listen_until = now_ms + 3000;
    ctx_.now = now_ms;
    refresh_action_views(now_ms);
}

// Each tick while Read cable is in flight (and once right after its start).
void Ui::em_poll(uint32_t now_ms) {
    if (em_step_ == EmStep::Gap) {
        if (fusb302::cable_gap_running()) return;
        em_step_ = EmStep::Off;
        em_cycle_over(now_ms);
        return;
    }
    if (em_step_ == EmStep::Probe) {   // the alone miss's pull-down probe steps from the driver's tick; its verdict, then the result
        if (fusb302::ra_probe_running()) return;
        em_step_ = EmStep::Off;
        em_done(false, now_ms, pd::EmarkerMode::Vconn);
        return;
    }
    const emk_scan::State st = fusb302::cable_scan_poll();
    if (st == emk_scan::State::Running) return;
    em_step_ = EmStep::Off;
    if (st == emk_scan::State::Off) {   // something else took the chip (the driver logged who): no result, no scan mark
        K2LOG("[UI] e-marker read cut short: no result\n");
        em_cut_ = true;
        ctx_.em_scanning = false;
        refresh_action_views(now_ms);
        return;
    }
    const bool found = fusb302::cable_scan_finish();
    if (!found && fusb302::ra_probe_running()) { em_step_ = EmStep::Probe; return; }
    em_done(found, now_ms, pd::EmarkerMode::Vconn);
}

void Ui::em_done(bool found, uint32_t now_ms, pd::EmarkerMode mode) {
    const std::uint32_t t_after = systick::millis();
    const std::uint32_t done_ms = t_after > now_ms ? t_after : now_ms;
    ctx_.now = done_ms;
    // A sniff only reports what the engine still holds. After a cable swap that is the OLD cable's
    // data: it is not a scan, so it must not clear the stale flag (a new cable_seq does, in tick()).
    if (found && mode == pd::EmarkerMode::Sniff && link_.cable_stale() && fusb302::cable_seq() == cable_seq_seen_) {
        K2LOG("[UI] e-marker sniff: held data belongs to the previous cable, waiting for the new one\n");
        found = false;
    }
    ctx_.em_scanning = false;
    if (mode == pd::EmarkerMode::Vconn && (link_.inline_mode() || fusb302::ra_active())) {
        // refused by the driver (an inline K2 never transmits; the Ra mode blocks VCONN): no scan ran, so no scan mark
        // and no listen window either
    } else if (found || mode == pd::EmarkerMode::Vconn) {   // a listen that heard nothing is not a scan
        ctx_.em_found = found;
        ctx_.em_scanned = true;
        link_.emarker_scanned(done_ms, found);   // a miss leaves the older read shown, stale
        cable_seq_seen_ = fusb302::cable_seq();
        if (mode == pd::EmarkerMode::Vconn && found) {
            held::poll(done_ms, link_.inline_mode());
            held::mark_cable_probed();
        } else if (mode == pd::EmarkerMode::Vconn) {
            // The VCONN miss: cycle CC so the source re-queries SOP' on attach. A K2 on the charger's VBUS dies in the cycle,
            // so it asks first (the Connection page's REBOOT CHARGER alert).
            if (emk_ask_now()) {
                emk_ask_ = true;
            } else if (emk_reboot_go()) {
                return;
            }
        }
    } else {   // sniff, nothing decoded yet: keep listening for the source's own query
        ctx_.em_listen_until = done_ms + kListenWindowMs;
        K2LOG("[UI] e-marker sniff: nothing yet, listening 5 s\n");
    }
    refresh_action_views(done_ms);
}

bool Ui::emarker_is_vconn() const {
    const bool own_rd = fusb302::pin_rd() != 0 || fusb302::rd_for_run_on() || fusb302::reread_own_hold() ||
                        fusb302::sink_status().state != pd::SinkState::Idle;
    return pd::emarker_mode(link_.attached(), ctx_.pm_online, ctx_.vbus_fast_mv, own_rd, link_.inline_mode()) ==
           pd::EmarkerMode::Vconn;
}

bool Ui::emk_retry_ok(bool allow_attached) const {
    return !ports_busy() && !port_owner_busy() && !link_.inline_mode() && !ctx_.inline_mode && !fusb302::ra_active() &&
           (allow_attached || !(ctx_.pm_online && ctx_.vbus_fast_mv >= raguard::kVbusAttachedMv));
}

// No refresh_action_views: the Connection page calls this from its own update, which goes on to paint the read.
[[gnu::noinline]] void Ui::emk_retry_read(uint32_t now_ms) {
    ctx_.em_found = true;
    ctx_.em_scanned = true;
    link_.emarker_scanned(now_ms, true);
    cable_seq_seen_ = fusb302::cable_seq();
    held::poll(now_ms, link_.inline_mode());
    held::mark_cable_probed();
}

bool Ui::land_emarker_read(uint32_t now_ms) {
    BudgetScope scope(*this);
    if (!open_connection(conn::Tab::Cable, false, now_ms)) return false;
    ConnectionPage &conn = top_as<ConnectionPage>();
    if (fusb302::emarker().valid) {
        held::mark_cable_probed();
        conn.say(K2_P("Cable read (rebooted)"), now_ms);
    } else {
        conn.say(K2_P("Listening..."), now_ms);
    }
    pump_paint(now_ms);
    return true;
}

bool Ui::present_reboots() { return fusb302::pin_rd() != 0 && !usb::configured(); }

bool Ui::cable_kept_3a() const { return present_kept_ != 0 && present_kept_ == fusb302::session(); }

Ui::PresentResult Ui::ask_epr_offers(uint32_t now_ms) {
    return present_cable({ctcable::Kind::Builtin, 1}, now_ms, true);   // the built-in EPR 50V 5A, the CT dialog's default
}

Ui::PresentResult Ui::present_cable(ctcable::Choice c, uint32_t now_ms, bool take_over) {
    if (link_reset_inline() || link_.inline_mode() || ctx_.inline_mode) return PresentResult::Inline;   // inline never transmits
    const char *const busy = port_owner_busy()   ? K2_P("a run or a tool has the port")
                             : survey::running() ? K2_P("the charger read runs")
                             : present_.active() || fusb302::reread_status().state == pd::RereadState::Running ? K2_P("a re-read runs")
                             : take_over && guard::hw::service().holds() ? K2_P("the supply is on")   // its 5 V is not the K2's to drop
                                                                         : nullptr;
    if (busy) {   // a remote caller sees only the status
        K2LOG("[LINK] present refused: %s\n", busy);
        return PresentResult::Busy;
    }
    present_why_ = emkra::Refuse::None;
    ctcable::Facts f{};
    char name[emlib::kNameMax + 1] = {};
    // A K2 the charger powers dies in the gap: the bridged Refresh carries the identity through its comeback boot.
    if (present_reboots()) {
        ctx_.cables.sync();   // a boot's or a remote arm gets its name here, or the way back would not know it
        const ctcable::Choice prev = ctx_.cables.armed_choice();
        if (ctx_.cables.arm(c, f, name) != CableIdentityList::ArmErr::Ok) return PresentResult::Refused;
        eekeep::spoof_user_armed(c);
        if (rescan::present(c)) return PresentResult::Comeback;
        if (ctx_.cables.arm(prev, f, name) == CableIdentityList::ArmErr::Ok) eekeep::spoof_user_armed(prev);   // back as it was
        else ctx_.cables.disarm();   // none was armed (Off is Invalid)
        return PresentResult::Refused;
    }
    bool already = false, ra_ok = false;
    if (ctx_.cables.present(c, f, name, already, ra_ok, take_over) != CableIdentityList::ArmErr::Ok || !ra_ok) {
        if (!ra_ok) present_why_ = fusb302::ra_refusal();
        K2LOG("[LINK] present refused: %s\n", ra_ok ? K2_P("identity") : emkra::refuse_name(fusb302::ra_refusal()));
        return PresentResult::Refused;   // present() changed nothing
    }
    eekeep::spoof_user_armed(c);
    if (take_over) trigger_forget();   // a 5 V pick of the trigger page went with the contract
    fusb302::rd_gap_begin(pd::kRdOffGapMs);   // the Ra already detached the attach; the CC path opens so the source sees a real one
    present_.begin_gap(now_ms);
    K2LOG("[LINK] present: identity %u/%u + Ra, Rd off %u ms (VBUS %d mV)\n", unsigned(c.kind), unsigned(c.seq), unsigned(pd::kRdOffGapMs),
          int(ctx_.vbus_fast_mv));
    return PresentResult::Started;
}

static_assert([] {
    for (unsigned r = 0; r <= unsigned(emkra::Refuse::Line); r++)
        if (!fits_px_p(kLabelAdv, emkra::spoof_not_shown(emkra::Refuse(r)), kToastTextPx)) return false;
    return true;
}(), "a refused-spoof toast must fit the toast");

const char *Ui::spoof_unshown() const { return spoof_unshown_ ? emkra::spoof_not_shown(present_why_) : nullptr; }

Ui::PresentResult Ui::present_armed(uint32_t now_ms, bool take_over) {
    ctx_.cables.sync();
    return ctx_.cables.armed() ? present_cable(ctx_.cables.armed_choice(), now_ms, take_over) : PresentResult::Refused;
}

void Ui::present_say(const char *text, uint32_t now_ms) {
    if (menu() == Menu::Connection) top_as<ConnectionPage>().say(text, now_ms);
}

void Ui::present_poll(uint32_t now_ms) {
    if (link_.inline_mode() || fusb302::inline_mode()) {   // a load came along: nothing more goes out, the Ra goes
        if (present_.gap()) fusb302::rd_gap_end();
        present_.cancel();
        fusb302::ra_set(false);
        fusb302::set_force_line(0);
        K2LOG("[LINK] present: stopped, inline\n");
        present_say(K2_P("Read stopped. Load on"), now_ms);
        return;
    }
    pd::PresentRead::In in;
    in.now = now_ms;
    in.ready = fusb302::sink_status().state == pd::SinkState::Ready && fusb302::caps().valid && fusb302::caps_this_attach();
    in.reread_running = fusb302::reread_status().state == pd::RereadState::Running;
    in.survey_running = survey::running();
    in.sop_quiet = survey::sop_quiet();
    switch (present_.step(in)) {
    case pd::PresentRead::Act::None: break;
    case pd::PresentRead::Act::RdBack: {
        fusb302::rd_gap_end();
        present_req0_ = emk_spoof::requests();
        // The attach, Rd on CC2 under the Ra (as `pd attach` with the Ra mode). Only one Get_Source_Cap under the Ra: the charger may
        // still talk to the cable; the survey asks the rest once the Ra is off and SOP' is quiet.
        const bool ok = fusb302::reread_start(pd::kRereadGetCap);
        K2LOG("[LINK] present: Rd back, re-read %s (VBUS %d mV)\n", ok ? K2_P("started") : K2_P("refused"), int(ctx_.vbus_fast_mv));
        break;
    }
    case pd::PresentRead::Act::Release:
        present_asked_ = emk_spoof::requests() > present_req0_;
        // The cable is read (or never will be on this attach): the Ra and the forced line go (a forced CC2 left behind keeps a
        // charger replugged the other way round from attaching); the spoof stays armed, the user's pick.
        fusb302::ra_set(false);
        fusb302::set_force_line(0);
        K2LOG("[LINK] present: cable %s, contract %d, Ra off\n", present_asked_ ? K2_P("asked") : K2_P("not asked"), int(in.ready));
        present_noisy_ = in.ready && !in.sop_quiet;   // the wait's bound with the charger still talking to the cable: nothing is asked
        if (in.ready && in.sop_quiet) (void)rescan_source();   // the Refresh survey on the new contract: caps, wire fields, EPR list
        break;
    case pd::PresentRead::Act::Done: {
        const pd::SourceCaps &c = fusb302::caps();
        const bool limited = !rdintent::offers_above_ceiling(c);
        const bool read = c.valid && in.ready && !present_noisy_ && present_asked_;
        const char *msg = !c.valid || !in.ready ? K2_P("No contract. Retry")
                        : present_noisy_       ? K2_P("Cable busy. Retry")
                        : !present_asked_      ? K2_P("Cable not asked")
                        : limited              ? K2_P("Charger kept 3A")
                                               : K2_P("EPR cable read");
        // Only a 5 A identity rules the cable out.
        present_kept_ = read && limited && ctcable::facts(emk_spoof::record()).max_ma >= 5000 ? fusb302::session() : 0;
        K2LOG("[LINK] present: done, asked %d, limited %d\n", int(present_asked_), int(limited));
        present_say(msg, now_ms);
        break;
    }
    }
}

ChargerTestSession::RemoteStart Ui::charger_test_start(bool all_tests, uint32_t now_ms) {
    if (charger_test_.start_held() && !charger_test_.list_warning()) return {ChargerTestSession::RemoteStart::Result::Busy};   // nothing moves, the page stays
    BudgetScope scope(*this);
    ContentViewport viewport = content_viewport();
    ctx_.now = now_ms;
    if (page_ != Page::ChargerTest || depth_) set_page(Page::ChargerTest, now_ms);   // the run lives on its page (leaving stops it)
    const auto r = charger_test_.remote_start(all_tests);
    current().update(now_ms);
    return r;
}

ChargerTestSession::Stopped Ui::charger_test_stop(uint32_t now_ms) {
    BudgetScope scope(*this);
    ContentViewport viewport = content_viewport();
    ctx_.now = now_ms;
    const auto s = charger_test_.stop();
    if (s != ChargerTestSession::Stopped::Nothing) current().update(now_ms);
    return s;
}

bool Ui::goto_page(uint8_t page, uint32_t now_ms) {
    BudgetScope scope(*this);
    if (page < static_cast<uint8_t>(Page::Count)) {
        if (page == static_cast<uint8_t>(Page::ChargerTest)) ct_from_tools_ = menu() == Menu::Tools;
        views_ = ring::note_view(views_, static_cast<Page>(page));   // "lines" / "ripple" are the views of their stops
        ring_landing_ = page == static_cast<uint8_t>(Page::Lines) || page == static_cast<uint8_t>(Page::Detail);   // asked for by name: the ring view; OK enters
        set_page(static_cast<Page>(page), now_ms);
        ring_landing_ = false;
        return true;
    }
    if (page >= kConnTabAlias && page < kConnTabAlias + conn::kTabs)   // "pd" / "emarker" / "identify" of the old numbering
        return open_connection(static_cast<conn::Tab>(page - kConnTabAlias), false, now_ms);
    if (page < kMenuPageBase + static_cast<uint8_t>(Menu::Count)) {
        const Menu m = static_cast<Menu>(page - kMenuPageBase);
        if (m == Menu::Share || m == Menu::QrTest) return false;   // Share needs a record, QrTest its params: only their openers make them
        if (m == Menu::CableR) return false;   // retired in 1.4 (the passive cable resistance meter); the slot stays reserved
        if (m == Menu::BlackBox) return false;   // retired 2026-12-12 (the Black Box page; captures on the web and k2_remote)
        if (m == Menu::Connection && menu() == Menu::Connection) {   // already there
            ring_drop();
            return true;
        }
        if ((m == Menu::Trigger || m == Menu::PdTrigger) && menu() == Menu::Trigger) return true;   // one Trigger (PdTrigger: its alias)
        if (m == Menu::CtSettings && menu() == Menu::CtSettings) return true;
        if (m == Menu::CtSettings && page_ != Page::ChargerTest) {   // by name: over the K2 page, so Back lands on its Charger test row
            ctx_.keep.settings_sel = SettingsPage::kCtRow;
            set_page(Page::Settings, now_ms);
        } else if (depth_ > 0) {
            set_page(page_, now_ms);
        }
        return push_menu(m, now_ms);
    }
    return false;
}

bool Ui::capture_needs_scratch() const {
    const Menu m = menu();
    return m == Menu::Share || m == Menu::QrTest || m == Menu::PdStress;
}

void Ui::capture_state_begin() {
    capture_state_ = true;
    capture_toast_visible_ = ctx_.toast.drawn;
    capture_paint_critical_ = fctrig::paint_critical();
}

void Ui::capture_state_end() {
    capture_state_ = false;
}

void Ui::render_for_capture(uint32_t now_ms) {
    PaintBudget *const saved_budget = ctx_.budget;
    uint32_t saved_slot[4], saved_opp[4];
    const Toast saved_toast = ctx_.toast;
    const bool toast_was_visible = capture_state_ ? capture_toast_visible_ : ctx_.toast.drawn;
    const bool paint_critical = capture_state_ ? capture_paint_critical_ : fctrig::paint_critical();
    for (int i = 0; i < 4; i++) { saved_slot[i] = slot_sig_[i]; saved_opp[i] = opp_sig_[i]; }
    ctx_.budget = nullptr;   // captures always render the complete frame atomically
    ctx_.rows.set_budget(nullptr);
    ctx_.now = now_ms;
    sync_surface();
    if (ctx_.toast.active(now_ms)) ctx_.toast.drawn = false;
    ctx_.toast.erase_pending = false;
    ContentViewport viewport = content_viewport();
    rotation_notice_drawn_ = false;
    gfx_fill(ctx_.content, 0, 0, ctx_.content.w, ctx_.content.h, kBg);
    current().invalidate_for_capture();   // the clear erased everything the field caches remember
    ctx_.blank = true;
    current().draw_static();
    draw_panel();
    draw_opp_rail();
    kit::set_browse(ring_view_);
    current().update(now_ms);
    ctx_.blank = false;
    draw_release_notice();
    if (hold_shown_) { hold_shown_ = false; draw_hold_card(hold_ms_); }   // the card is part of the screen
    if (!hold_shown_) {
        draw_rotation_notice(now_ms);
        ctx_.toast.erase_pending = false;
        if (toast_was_visible || (!capture_state_ && !paint_critical)) draw_toast_overlay(now_ms);
        if (aim_) draw_ring_aim(active_dest());
    }
    for (int i = 0; i < 4; i++) { slot_sig_[i] = saved_slot[i]; opp_sig_[i] = saved_opp[i]; }
    ctx_.toast = saved_toast;
    ctx_.budget = saved_budget;
    ctx_.rows.set_budget(saved_budget);
}

void Ui::resync(uint32_t now_ms) {
    PaintBudget *const saved_budget = ctx_.budget;
    ctx_.budget = nullptr;
    ctx_.rows.set_budget(nullptr);
    ctx_.now = now_ms;
    sync_surface();
    ContentViewport viewport = content_viewport();
    rotation_notice_drawn_ = false;
    current().invalidate();
    pump_paint(now_ms);
    ctx_.budget = saved_budget;
    ctx_.rows.set_budget(saved_budget);
}

void Ui::refresh(uint32_t now_ms) {
    BudgetScope scope(*this);
    ctx_.now = now_ms;
    ContentViewport viewport = content_viewport();
    pump_paint(now_ms);
}

// Home and Graphs say "K2 is hot" or "Over 6A" in their own warning row. The shared line says it elsewhere, but not over a
// charger test or a PD Spec / PD Stress run and its results, a stored card or a twin's Details, a QR code, or a red diagnosis.
// A page's own status pill goes over it.
bool Ui::warning_line_wanted() const {
    if (!curwarn::warning() || page_ == Page::ChargerTest || current().hides_strip()) return false;
    if (!depth_) return page_ != Page::Home && page_ != Page::Graphs;
    const Menu m = menu();
    if (m == Menu::Diagnosis) return DiagnosisPage::stamp_of(pd::diag::live::report()) != kit::Verdict::Fail;
    // A results grid runs to the bottom: an open card, a twin's Details.
    if (m == Menu::Cards) return find<CardsPage>(Menu::Cards)->mode() == CardsPage::Mode::List;
#if K2_TWIN
    if (m == Menu::Twin) return !find<TwinPage>(Menu::Twin)->in_details();
#endif
    return m != Menu::PdSpec && m != Menu::PdStress && m != Menu::Share && m != Menu::QrTest;
}

void Ui::draw_release_notice(bool if_gone) {
    const bool releasing = release_line_up();
    if (!releasing) lcd::pill_hold.drop(false, lcd::Pill::Safety);
    const bool warn = warning_line_wanted();
    if (!warn) lcd::pill_hold.drop(false, lcd::Pill::Warning);
    if (releasing) {
        const lcd::PillHold::As as(lcd::pill_hold, lcd::Pill::Safety);   // a passing toast never hides it
        const bool unsafe = fc_release_.state() == trig::Release::State::Unsafe;
        draw_toast(ctx_.content, unsafe ? FooterTone::Error : FooterTone::Caution,
                   unsafe ? K2_PSV("Unsafe VBUS. Unplug source") : K2_PSV("FC releasing. Verify 5V"));
    } else if (loopguard::locked() && menu() != Menu::Trigger) {
        draw_toast(ctx_.content, FooterTone::Caution, loopguard::kLockText);   // on whatever page is up, while the lock holds
    }
#if K2_PDSTRESS
    else if (const char *line = pdstress_.footer(); line && menu() != Menu::Trigger && menu() != Menu::PdStress) {
        draw_toast(ctx_.content, FooterTone::Info, line);   // the run's one line, on whatever page is up
    }
#endif
#if K2_PDSPEC
    else if (const char *line = pdspec_.footer(); line && menu() != Menu::Trigger && menu() != Menu::PdSpec) {
        draw_toast(ctx_.content, FooterTone::Info, line);
    }
#endif
    else if (warn) {
        const curwarn::Warning w = curwarn::warning();
        if (!if_gone || w != warn_drawn_ || !lcd::pill_hold.held(false, lcd::Pill::Warning)) {
            warn_drawn_ = w;
            StrBuf<20> line;
            warning_text(line, w);
            const lcd::PillHold::As as(lcd::pill_hold, lcd::Pill::Warning);
            draw_toast(ctx_.content, FooterTone::Caution, line.view());
        }
    }
    // A battery run in progress: the 5 x 5 accent dot (the charger test's running dot) in the content's top-right corner, on
    // every page but a QR code (it could land on the code).
    if (battery_dot()) gfx_fill(ctx_.content, static_cast<int16_t>(ctx_.content.w - kBattDot), 0, kBattDot, kBattDot, kFocus);
}

// k2-plain-begin: constexpr fit checks over plain samples
static_assert(sizeof "Charger cut to 240W: low input" - 1 <= kToastCells && sizeof "Charger cuts power: low input" - 1 <= kToastCells,
              "the power-cut toast fits the pill");
// k2-plain-end
void Ui::power_cut_tick(uint32_t now_ms) {
    const ufcs::Answer u = fctrig::caps().msgs.state[0];   // a session starts with nothing asked
    if (u == ufcs::Answer::NotAsked || u == ufcs::Answer::Pending) ufcs_old_ = false;
    const pd::SourceCaps &caps = fusb302::caps();
    const unsigned e = cut_.step({now_ms, fusb302::session() << 8 | fusb302::source_gen(), emk_spoof::generation() << 1 | unsigned(caps.epr),
                                  pd_timing_busy(), fusb302::vdm_chain_active() || rescan::active(), caps, fusb302::source_status_rx(),
                                  fusb302::source_readout()});
    if (!e) return;
    K2LOG("[PD] charger power %s: now %uW (0 = not told) of %uW, reason %u (0 none given 1 hot 2 shared 3 low input 4 cable)\n",
          cut_.cut() ? "cut" : "back", cut_.watts(), cut_.max_w(), unsigned(cut_.why()));
    if (!(e & pd::PowerCut::kTell)) return;
    StrBuf<32> t;
    if (cut_.watts()) t.fmt<"Charger cut to %uW">(cut_.watts());
    else t.fmt<"Charger cuts power">();
    if (const char *w = conn::limit_word(cut_.why()); w[0]) t.fmt<": %s">(w);
    ctx_.toast.show(FooterTone::Caution, t.view(), now_ms);
}

void Ui::note_handback(uint32_t now_ms) {
    static_assert(fits_px_p(kLabelAdv, text::conn::kHandedBackToast, kToastTextPx), "the hand-back toast is wider than the pill");
    ctx_.toast.show(FooterTone::Info, text::conn::kHandedBackToast, now_ms);
}

bool Ui::battery_dot() const {
    return battery::hw::service().rec().active() && menu() != Menu::Share && menu() != Menu::QrTest;
}

void Ui::log_timing(uint32_t now_ms) {
    if (now_ms - page_since_ms_ < 1000) return;
    timing_pending_ = false;
    StrBuf<12> full, fld;
    full.put_fixed(static_cast<int32_t>(full_us_), 1);    // us as thousandths of a ms, 1 decimal
    fld.put_fixed(static_cast<int32_t>(field_max_us_), 1);
    K2LOG("[UI] full=%sms field=%sms page=%d\n", full.c_str(), fld.c_str(), static_cast<int>(page_index()));
}

}  // namespace k2
