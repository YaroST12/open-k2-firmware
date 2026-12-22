// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The idle glue (k2/core/idle_hw.hpp): inputs from the live firmware into the idle machine, its outputs onto the backlight,
// the panel, the UI paint gate and the AHB divider.
#include "k2/core/idle_hw.hpp"

#include "k2/core/change_events.hpp"
#include "k2/core/idle_cfg.hpp"
#include "k2/core/log.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/drivers/crm.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/drivers/load.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/uart2.hpp"
#include "k2/fastcharge/dpsniff.hpp"
#include "k2/fastcharge/fctrig.hpp"
#include "k2/fastcharge/svooc_trig.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/ui/ui.hpp"
#include "k2/core/strpack.hpp"

// K2_CLOCKLAB=1 (EXTRA_CFLAGS, measuring builds only): boots at a forced 240 MHz, so `power --hclk auto` starts the policy, and the
// first --hclk starts the watchdog (about 13 s, fed by service()): a clock that hangs the K2 ends in a reset at 240 MHz.
#ifndef K2_CLOCKLAB
#define K2_CLOCKLAB 0
#endif

namespace k2::idle_hw {

namespace {

#if K2_CLOCKLAB
void wdt(std::uint32_t key) { *reinterpret_cast<volatile std::uint32_t*>(0x40003000) = key; }
void wdt_start() {
    wdt(0xCCCC);
    wdt(0x5555);
    *reinterpret_cast<volatile std::uint32_t*>(0x40003004) = 5;   // LICK 40 kHz / 128, reload 4095 (the reset value)
    wdt(0xAAAA);
}
#endif

constexpr std::uint32_t kPassGuardMs = 100;   // PD or VBUS activity this recent pulls a low clock back up

idle::Machine g_m;
// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    bool asleep{};            // we sent the panel to sleep and it has not been fully woken and repainted yet
    bool waking{};            // the wake sequence is running (lcd::panel_poll drives it)
    bool wait_paint{};        // woken and repainting: the backlight comes up when the repaint is done
    std::uint8_t force_div{}; // 0 = automatic
    bool hold{};
    bool tick_seen{};
    bool dirty{};              // the persisted part changed since g_st.saved
    std::uint32_t hold_until_ms{};
    std::uint32_t last_tick_ms{};
    std::uint32_t dirty_ms{};  // when it last changed
    idle::Boost boost;         // the full clock's holds
    idle::VbusRise rise;
    // What /idle.cfg holds (or the defaults when it was missing). load_config() sets it at boot before anything reads it,
    // so it starts all zero (in .bss) instead of at Config's defaults.
    idle::Config saved{.dim_after_s = 0, .off_after_s = 0, .brightness = 0, .dim_brightness = 0, .wake_on_remote = false};
};
constinit ModuleState g_st;

bool before(std::uint32_t t, std::uint32_t now) { return static_cast<std::int32_t>(now - t) < 0; }

std::uint8_t blocked_mask(std::uint32_t now) {
    std::uint8_t m = 0;
    if (load::active()) m |= kBlockLoad;
    if (uart2::claimed()) m |= kBlockUart2;
    if (dpsniff::armed()) m |= kBlockSniff;
    if (dpsniff::monitoring()) m |= kBlockMonitor;
    if (fctrig::svooc_running() || fctrig::scan_running() || fctrig::ufcs_probe_running() || fctrig::ufcs_exiting() || fctrig::ufcs_opening() ||
        svooc_trig::running())
        m |= kBlockFc;
    if (g_st.hold && before(now, g_st.hold_until_ms)) m |= kBlockHold;
    return m;
}

// The divider changes in one place, with the LCD's wire idle. The cycle counter goes on across it (systick::cycles()).
void apply_div(std::uint8_t n) {
    if (crm::hclk_div() == n) return;
    lcd::finish();
    crm::set_hclk_div(n);
}

// Out of the unattended 60 MHz, at once.
void run_clock() {
    if (g_st.force_div == 0 && crm::hclk_div() > idle::kRunDiv) apply_div(idle::kRunDiv);
}

// The full clock now and for `ms`; service() lets it go.
void boost(std::uint32_t now, std::uint32_t ms) {
    if (g_st.force_div != 0) return;
    g_st.boost.hold(now, ms);
    apply_div(idle::kFullDiv);
}

// The sink engine is mid-negotiation: Requesting, Transition, an EPR entry or an Abort (Idle, Ready and Failed are quiet).
bool sink_in_flight() {
    const pd::SinkState s = fusb302::sink_status().state;
    return s != pd::SinkState::Idle && s != pd::SinkState::Ready && s != pd::SinkState::Failed;
}

// A page is about to paint, or paints. In a PD exchange the clock stays where it is, but for the way out of 60 MHz.
void paint_boost(std::uint32_t now) {
    if (idle::pd_settling(sink_in_flight(), pdtrace::since_activity_ms())) run_clock();
    else boost(now, idle::kPaintHoldMs);
}

}  // namespace

void init() {}

void load_config() {
#if K2_CLOCKLAB
    g_st.force_div = idle::kFullDiv;
#endif
    idle::Config c = g_m.config();
    const idle::Config s = idle_cfg::load(fs::instance());
    c.brightness = s.brightness;
    c.dim_brightness = s.dim_brightness;
    c.dim_after_s = s.dim_after_s;
    c.off_after_s = s.off_after_s;
    g_m.set_config(c);
    g_st.saved = g_m.config();
    g_st.dirty = false;
    K2LOG("[IDLE] settings bright=%u dim=%u dim_after=%u off_after=%u\n", unsigned(g_st.saved.brightness), unsigned(g_st.saved.dim_brightness),
          unsigned(g_st.saved.dim_after_s), unsigned(g_st.saved.off_after_s));
}

const idle::Config& config() { return g_m.config(); }

void set_config(const idle::Config& c) {
    g_m.set_config(c);
    events::mark(events::kSettings);   // the Display rows (brightness, dim, off)
    g_st.dirty = !idle_cfg::same(idle_cfg::persisted(g_m.config(), g_st.saved), g_st.saved);
    if (g_st.dirty) g_st.dirty_ms = systick::millis();
}

void force(idle::Force f) { g_m.force(f); }

void force_div(std::uint8_t n) {
    if (n != 0 && !crm::hclk_div_valid(n)) return;
#if K2_CLOCKLAB
    wdt_start();
#endif
    g_st.force_div = n;
}

// A button wakes the machine and the clock goes up here, not at the next 20 ms service pass.
bool press(std::uint32_t now) {
    const bool deliver = g_m.press(now);
    paint_boost(now);   // the page it opens comes with the release
    return deliver;
}

void touch(std::uint32_t now) {
    g_m.touch(now);
    run_clock();
}

void request(bool state_changing, std::uint32_t now) {
    if (!state_changing) return;
    g_m.remote_activity(now);
    g_st.hold = true;
    g_st.hold_until_ms = now + kClockHoldMs;
    run_clock();
}

void pass_guard(const Ui& ui, std::uint32_t now) {
    if (g_st.force_div != 0) return;
    if (const auto v = power::vbus_fast_mv(); v && g_st.rise.step(*v)) boost(now, idle::kBoostHoldMs);
    if (ui.opening()) paint_boost(now);
    if (crm::hclk_div() > idle::kRunDiv && (pdtrace::since_activity_ms() < kPassGuardMs || sink_in_flight())) boost(now, idle::kBoostHoldMs);
}

Status status() {
    Status s;
    s.state = g_m.state();
    s.force = g_m.force_mode();
    s.brightness_now = lcd::brightness();
    s.panel = g_st.waking ? 2 : g_st.asleep ? 1 : 0;
    s.hclk_div = crm::hclk_div();
    s.force_div = g_st.force_div;
    s.blocked = blocked_mask(systick::millis());
    s.idle_s = g_m.idle_s();
    s.cfg = g_m.config();
    return s;
}

void service(Ui& ui, bool boot_screen, std::uint32_t now) {
#if K2_CLOCKLAB
    wdt(0xAAAA);   // does nothing until wdt_start()
#endif
    const bool ripple_boost = ui.page() == Page::Ripple && ui.menu_depth() == 0;
    idle::Inputs in;
    in.now_ms = now;
    in.busy = boot_screen || ui.ports_busy() || ripple_boost || fusb302::cable_retry_running();   // the Link cable retry: the user is wiggling
    in.alarm = ui.alert_active();
    // A PD message or VBUS move after the last tick: its age is shorter than the time since that tick.
    const std::uint32_t since = pdtrace::since_activity_ms();
    in.pd_negotiating = idle::pd_settling(sink_in_flight(), since);
    in.pd_event = g_st.tick_seen && since < now - g_st.last_tick_ms;
    g_st.last_tick_ms = now;
    g_st.tick_seen = true;
    if (const auto v = power::vbus_fast_mv()) {
        in.vbus_known = true;
        in.vbus_mv = *v;
    }
    if (const auto pm = power::read()) {
        if (!in.vbus_known) {
            in.vbus_known = true;
            in.vbus_mv = pm->vbus_mv;
        }
        in.ibus_ma = pm->current_ma;
    }
    const std::uint8_t blocked = blocked_mask(now);
    const idle::Output o = g_m.tick(in);

    // The panel: off stops the paint first, then sleeps; on wakes, repaints, and only then the backlight comes up.
    if (!o.panel_on) {
        if (!g_st.asleep) {
            ui.set_paint_enabled(false, now);
            lcd::panel_sleep(true);
            g_st.asleep = true;
        }
        g_st.waking = false;
        g_st.wait_paint = false;
    } else if (g_st.asleep && !g_st.waking) {
        run_clock();
        lcd::panel_sleep(false);
        g_st.waking = true;
    }
    lcd::panel_poll();
    if (g_st.waking && lcd::panel_awake()) {
        ui.set_paint_enabled(true, now);
        g_st.waking = false;
        g_st.asleep = false;
        g_st.wait_paint = true;
    }
    if (g_st.wait_paint && !ui.painting()) g_st.wait_paint = false;
    const std::uint8_t target_bright = ripple_boost ? 100u : o.brightness;
    if (idle::backlight_write_due(!g_st.asleep && !g_st.waking && !g_st.wait_paint && !ui.loop_probe_busy(), lcd::brightness(), target_bright))
        lcd::set_brightness(target_bright);

    // The clock (idle::clock_div). The low one waits in Off for the panel to be asleep, in Dim for the wake repaint to finish.
    idle::ClockIn ck;
    ck.now = crm::hclk_div();
    ck.forced = g_st.force_div;
    ck.cycle_user = (blocked & ~kBlockHold) != 0 || ripple_boost;
    ck.busy = in.busy;
    if (ck.cycle_user || ck.busy) g_st.boost.hold(now, idle::kBoostHoldMs);
    ck.boosted = g_st.boost.active(now);
    ck.low_ok = o.low_clock_ok && !g_st.waking && !g_st.wait_paint && (o.state != idle::State::Off || g_st.asleep) && blocked == 0;
    ck.pd_negotiating = in.pd_negotiating;
    apply_div(idle::clock_div(ck));

    // Deferred save: one flash write per burst, never while a test owns the ports.
    if (g_st.dirty && !in.busy && now - g_st.dirty_ms >= kSaveDelayMs) {
        const idle::Config c = idle_cfg::persisted(g_m.config(), g_st.saved);
        const bool ok = idle_cfg::save(fs::instance(), c);
        g_st.dirty = false;
        if (ok) g_st.saved = c;
        K2LOG("[IDLE] saved bright=%u dim=%u dim_after=%u off_after=%u (%s)\n", unsigned(c.brightness), unsigned(c.dim_brightness),
              unsigned(c.dim_after_s), unsigned(c.off_after_s), ok ? "ok" : K2_P("FLASH ERROR"));
    }
}

}  // namespace k2::idle_hw
