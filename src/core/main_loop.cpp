// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The main loop's work (k2/core/main_loop.hpp): button sampling, the periodic service bodies and the LCD idle hook. main.cpp
// runs it on the device; tests/test_world_replay.cpp runs the same code on the host against a virtual clock.
#include "k2/core/main_loop.hpp"

#include <cstdint>

#include "k2/battery/battery_hw.hpp"
#include "k2/guard/guard_hw.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/chargertest/session_store.hpp"
#include "k2/core/bootinfo_hw.hpp"
#include "k2/core/eekeep.hpp"
#include "k2/core/boottrace_store.hpp"
#include "k2/core/build_config.h"
#include "k2/core/fault.hpp"
#include "k2/core/gap_meter.hpp"
#include "k2/core/handback.hpp"
#include "k2/core/hot.h"
#include "k2/core/idle_hw.hpp"
#include "k2/core/log.hpp"
#include "k2/core/loop_guard.hpp"
#include "k2/core/loop_stats.hpp"
#include "k2/core/memstat.hpp"
#include "k2/core/held.hpp"
#include "k2/core/paint_meter.hpp"
#include "k2/core/pc_prof.hpp"
#include "k2/core/rd_comeback.hpp"
#include "k2/core/remote.hpp"
#include "k2/core/rescan.hpp"
#include "k2/core/shell_hw.hpp"
#include "k2/core/stack_probe.hpp"
#include "k2/core/stage_meter.hpp"
#include "k2/core/survey.hpp"
#include "k2/core/trace_hid_hw.hpp"
#include "k2/drivers/accelerometer.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/buttons.hpp"
#include "k2/drivers/dpdm.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/chargertest/charger_journal_hw.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/drivers/load.hpp"
#include "k2/drivers/pins.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/drivers/usbcfg.hpp"
#include "k2/fastcharge/dpsniff.hpp"
#include "k2/fastcharge/fastcharge.hpp"
#include "k2/fastcharge/fctrig.hpp"
#include "k2/pd/diag_live.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/pd/power_source.hpp"
#include "k2/pd/transcap.hpp"
#include "k2/ui/bootscreen.hpp"
#if K2_SCREENSHOT
#include "k2/ui/capture.hpp"
#endif
#include "k2/ui/ui.hpp"
#if K2_NET
#include "k2/net/http_server.hpp"
#endif
#if K2_HOST_REPORT
#include "k2/loopprobe/host_report_hw.hpp"
#include "k2/core/strpack.hpp"
#endif

extern "C" std::uint32_t k2_stack_free_bytes();

namespace k2::mainloop {
namespace detail {
Context* g_ctx = nullptr;
void end_boot_screen(uint32_t now);
void boot_screen_step(uint32_t now);
void heartbeat(uint32_t now, uint32_t press_count, uint32_t heartbeats);
}  // namespace detail

namespace {

constexpr uint32_t kLoopMs = 20;          // service period for the FUSB302 / power monitor / UI tick
constexpr uint32_t kHeartbeatMs = 2000;

struct QueuedButton {
    uint32_t now = 0;
    Button button = Button::Back;
    ButtonEvent ev = ButtonEvent::None;
    bool remote = false;
};
static_assert(sizeof(QueuedButton) == 8);
constexpr int kBtnQueueCap = 16;

// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    uint8_t btn_head = 0;
    uint8_t btn_tail = 0;
    uint8_t btn_count = 0;
    uint8_t stack_tick = 0;
    uint32_t press_count = 0;
    uint32_t last_ms = 0;
    uint32_t last_btn_ms = 0;
    uint32_t last_loop_ms = 0;
    uint32_t last_heartbeat_ms = 0;
    uint32_t heartbeats = 0;
    ButtonDetector det[4]{};                  // indexed by Button: Back, Minus, Ok, Plus
    ButtonDetector vdet[4]{};                 // the remote's keys (logical, separate from the physical pins)
    QueuedButton btn_q[kBtnQueueCap]{};
    bool swallow[4]{};                      // a physical press that only woke the screen: its events are dropped until it is up
    bool was_down[4]{};
};
constinit ModuleState g_st;

// Buttons are active low with pull-ups (pin map in k2/drivers/pins.hpp).
inline bool raw_down(Button b) {
    switch (b) {
    case Button::Plus:  return !k2::pins::key_plus.read();
    case Button::Minus: return !k2::pins::key_minus.read();
    case Button::Ok:    return !k2::pins::key_ok.read();
    case Button::Back:  return !k2::pins::key_back.read();
    }
    return false;
}

void push_btn(Button b, ButtonEvent ev, uint32_t now, bool remote) {
    if (ev == ButtonEvent::None || g_st.btn_count >= kBtnQueueCap) return;
    g_st.btn_q[g_st.btn_tail] = {now, b, ev, remote};
    g_st.btn_tail = static_cast<uint8_t>((g_st.btn_tail + 1) % kBtnQueueCap);
    g_st.btn_count++;
}

bool pop_btn(QueuedButton &out) {
    if (g_st.btn_count == 0) return false;
    out = g_st.btn_q[g_st.btn_head];
    g_st.btn_head = static_cast<uint8_t>((g_st.btn_head + 1) % kBtnQueueCap);
    g_st.btn_count--;
    return true;
}

// Sample physical and remote buttons at 1 ms resolution so presses shorter than a UI paint or driver wait
// are debounced and queued without invoking Ui inside the idle/wait hook (ARCH_REWORK E3).
bool sample_buttons(uint32_t now) {
    Context *const c = detail::g_ctx;
    if (!c || now == g_st.last_btn_ms) return false;
    g_st.last_btn_ms = now;
    for (int i = 0; i < 4; i++) {
        const Button b = static_cast<Button>(i);
        // A remote press is a logical key with its own debouncer: it never mixes into the physical pin level,
        // so the UI does not remap it by the rotation and it cannot join the +/- rotation gesture.
        const bool vdown = c->remote.button_down(b, now);
        const ButtonEvent vev = g_st.vdet[i].update(vdown, now);
        const bool down = raw_down(b);
        const ButtonEvent ev = g_st.det[i].update(down, now);
        if (vev != ButtonEvent::None) push_btn(b, vev, now, true);
        // The key that chose the boot mode is still down (its Long / Hold would reach the UI, and it could be one half of
        // the OK + Back reboot chord): its events are the boot's, not the user's, until it is up. Other keys work at once.
        if (c->boot_key_swallow && b == c->boot_key) {
            if (!down && !g_st.det[i].pressed()) c->boot_key_swallow = false;
            continue;
        }
        // Idle power: a press while the screen is dim or off only wakes it (the whole press is dropped); any other press is activity.
        const bool pr = g_st.det[i].pressed();
        if (pr && !g_st.was_down[i] && !idle_hw::press(now)) g_st.swallow[i] = true;
        g_st.was_down[i] = pr;
        if (g_st.swallow[i]) {
            if (!pr) g_st.swallow[i] = false;
            continue;
        }
        if (ev != ButtonEvent::None) {
            idle_hw::touch(now);
            push_btn(b, ev, now, false);
        }
    }
    return true;
}

void wait_hook() {
    k2::transcap::sample();   // a kept capture is written by pass()'s poll()
    sample_buttons(k2::systick::millis());
}

// The stage meter (k2/core/stage_meter.hpp): the start of each poll below, so a stall is named and timed.
using Stage = k2::stage::Id;
inline void mark(Stage s) { k2::stage::meter.mark(s, k2::dpdm::cycles(), k2::systick::millis()); }

// Stack watermark: one line each time the free application stack reaches a new low below 1 KB (the gate's margin),
// with the page the UI was on. The painted words stay dirty, so a deep excursion is caught on the next call.
constexpr uint32_t kStackLowBytes = 1024;
uint32_t g_stack_lowest = kStackLowBytes;

[[gnu::noinline]] void watch_stack(uint32_t &lowest) {
#if K2_STACKPROBE
    // The PSP probe's newest low: the code SysTick interrupted at the deepest sample (addr2line -f -C on pc and lr).
    k2::stackprobe::Low probe;
    uint32_t probe_free = 0;
    if (k2::stackprobe::take(probe, probe_free))
        K2LOG("[STK] low=%u pc=0x%08X lr=0x%08X\n", static_cast<unsigned>(probe_free), static_cast<unsigned>(probe.pc),
              static_cast<unsigned>(probe.lr));
#endif
    const uint32_t free_bytes = k2_stack_free_bytes();
    if (free_bytes >= lowest) return;
    lowest = free_bytes;
    K2LOG("[STACK] low: free=%u page=%d\n", static_cast<unsigned>(free_bytes), static_cast<int>(detail::g_ctx->ui.page_index()));
}

// A ring-log erase waits for this long without PD traffic or a VBUS change.
constexpr uint32_t kEraseQuietMs = 1000;

// The periodic bodies of the main loop are their own functions: their locals (power readings, log arguments)
// are popped before the loop goes on, instead of widening main's frame, which sits under every call.
[[gnu::noinline]] void slow_tasks(uint32_t now) {
    Context& c = *detail::g_ctx;
    mark(Stage::Fusb302);
    k2::fusb302::poll();
    mark(Stage::Power);
    k2::power::poll();
    k2::load::poll();                           // the rules of a `lab load --live` pulse
    mark(Stage::Guard);
    k2::guard::hw::poll(now, c.remote, c.ui);   // the fuses, the limiter and the supply on the fresh sample
    mark(Stage::PowerSource);
    k2::power_source::poll(now);
    mark(Stage::Dpsniff);
    k2::dpsniff::poll(now, k2::power::read().value_or(k2::power::Metrics{}).vbus_mv);
    mark(Stage::Pdtrace);
    if (const auto pm = k2::power::read()) k2::pdtrace::vbus_sample(k2::power::vbus_fast_mv().value_or(pm->vbus_mv), pm->current_ma);   // black box, gated 50 ms / 100 mV / 20 mA; VBUS un-averaged so its steps carry their real time
    mark(Stage::DiagLive);
    k2::pd::diag::live::poll(now);          // Black Box diagnosis: the fresh sample into its power window, its clock
    mark(Stage::Adc);
    k2::adc::poll();
    mark(Stage::LoopGuard);
    k2::loopguard::poll(now);              // the HID-cable loop 5 V lock: before the UI tick, so its tools see the lock this pass
#if K2_HOST_REPORT
    k2::loopprobe::host::hw::poll(now);    // the loop probe's Host report: the boot journal, the session (prototype)
#endif
    mark(Stage::Accel);
    const bool sensor_was_online = c.accelerometer.online();
    if (c.accelerometer.poll(now)) {
        c.ui.feed_gravity(c.accelerometer.read(), now);
        if (sensor_was_online != c.accelerometer.online())
            K2LOG("[ACCEL] %s\n", c.accelerometer.online() ? K2_P("online") : K2_P("unavailable; retrying"));
    }
    mark(Stage::Fastcharge);
    k2::fastcharge::poll();
    mark(Stage::Boottrace);
    k2::boottrace::flush_log();             // queued [BOOT] trace lines of the first seconds
    mark(Stage::Session);
    k2::session::poll();                    // PD session record into the backup registers on change
    mark(Stage::RdComeback);
    k2::rdcomeback::poll();                 // the Rd intent marker (/rd.rec) in step with the session, written on a quiet link
    mark(Stage::Handback);
    // The hand-back: automatic while the inline latch holds, or the remote's lab arm (k2/core/handback.hpp).
    if (k2::handback::poll(now, c.ui.ports_busy()) == k2::handback::Note::HandedBack) c.ui.note_handback(now);
    c.ui.set_replug_hint(k2::handback::replug_hint());
    mark(Stage::Rescan);
    k2::rescan::poll();                     // a Refresh's Get_Source_Cap: the answer, or the CC cycle when the source stays silent
    mark(Stage::Survey);
    k2::survey::poll(c.ui.charger_test_busy(), c.ui.auto_read_block(k2::survey::user_asked()), c.ui.asked().pending(), c.ui.charger_test_vendor_window());   // the Refresh's or the attach's auto survey, one message at a time
    k2::held::poll();                       // keeps the charger's offers for the Charger tab
    if (c.rescan_landing_due && !k2::rdcomeback::pending()) {   // a Refresh's CC cycle took the K2 down: back on Connection -> Source
        c.rescan_landing_due = false;
        if (k2::rdcomeback::rescan_landing()) c.ui.land_rescanned(now);
        else if (k2::rdcomeback::emarker_landing()) c.ui.land_emarker_read(now);
    }
    // ring maintenance erases (~35 ms each) only with no charger test, PD Stress run or other port owner and a quiet link.
    // No flash at all while the SuperVOOC trigger runs: a flash write stalls this loop for tens of ms (and masks interrupts
    // for every half-word), so the wire's tick cannot let D- go after a reply's hold. Waiting writes go out once it is over.
    if (!k2::fctrig::svooc_running() && !k2::fctrig::ufcs_opening()) {   // nor while a UFCS handshake is stepped (its 4th signal)
        const bool may_erase = !c.ui.flash_ports_busy() && k2::pdtrace::since_activity_ms() >= kEraseQuietMs;
        // A writer that touched the flash takes this pass's flash time: the writers after it wait a pass, so their stalls do not
        // add up. (Stage::Bbpersist keeps its id: the Black Box no longer writes flash.)
        mark(Stage::ReportCard);
        const bool card_wrote = k2::report_card::hw::poll(may_erase);
        mark(Stage::SpecSave);                   // a finished PD Spec run's save, one write a pass (it ran inside the UI tick: stage ui)
        const bool spec_wrote = c.ui.store_poll(now, may_erase && !card_wrote);
        mark(Stage::JStage);                     // the charger-test journal's stage: the last run drained to /jr, then its sectors erased
        const bool staged = !card_wrote && !spec_wrote && may_erase && k2::charger_journal::hw::stage_poll(now);
        mark(Stage::FsPrep);                     // pre-erase of the next free littlefs blocks, so the next saves skip their erases
        const bool prep = !card_wrote && !spec_wrote && !staged && may_erase && k2::fs::pre_erase_poll(now);
        const bool may_rest = !card_wrote && !spec_wrote && !staged && !prep && may_erase;
        mark(Stage::Battery);                    // each flash writer its own stage: a stall names the one that wrote
        k2::battery::hw::poll(now, may_rest);    // battery recorder: every sample; its record only at a phase boundary
        mark(Stage::Memstat);
        k2::memstat::poll(now, may_rest);        // memory readout cache: stacks at most 1 Hz, the littlefs walk only when quiet
        mark(Stage::Eekeep);
        k2::eekeep::poll(now, may_rest);         // settings EEPROM slots (USB link copy, the user's spoof): a ~5 ms page write when quiet
    }
}

// The UI's part of the 20 ms round, not in slow_tasks' frame: every paint of the round runs on top of this one.
inline void ui_task(Context& c, uint32_t now) {
    mark(Stage::BootScreen);
    if (c.bootscreen.active()) detail::boot_screen_step(now);   // waits for the key's 3 s, then owns the panel
    // The QR screen owns the panel: the UI does not draw meanwhile. The UI's tick ends the OK + Back reboot chord.
    mark(Stage::UiTick);
    idle_hw::service(c.ui, c.bootscreen.active(), now);   // dim / off / core clock, before the UI paints
    if (!c.bootscreen.showing() && c.ui.tick(now) == k2::UiAction::Reboot) c.reboot();
}

}  // namespace

void idle_hook() {   // drain PD frames during long draws (tSenderResponse ~30 ms)
    static uint32_t last;
    const uint32_t t = k2::systick::millis();
    if (t != last) {
        last = t;
        k2::loopstat::stats.service.note(t);   // instrumentation: the PD service cadence inside a paint
        k2::fusb302::service(); k2::fctrig::service_ufcs(); k2::fctrig::service_hs();
        k2::fusb302::scan_continue();
    }
    k2::guard::hw::fast(t);   // an armed fuse keeps its sampling through a long draw
    sample_buttons(t);   // capture 1 ms button edges even across long draws (E3)
    // Unattached, poll() does not run during a long redraw (a Home repaint as VBUS appears is ~150 ms): read VBUS here and
    // let a rise kick the CC scan, or the source's offers ~130 ms after its VBUS go by unrouted (fusb302.hpp scan_service).
    static uint32_t last_scan;
    if (k2::fusb302::active_cc() == 0 && t - last_scan >= 10) {
        last_scan = t;
        int32_t mv = -1;
        if (!k2::power::fast_vbus_mv(mv)) mv = -1;
        k2::fusb302::scan_service(mv);
    }
    k2::transcap::sample();   // keep the transition capture's 1 kHz timeline through a redraw
}

void install_hooks() {
    k2::systick::set_wait_hook(wait_hook);   // delay_ms() waits keep transition capture & 1 ms button polling active
    k2::lcd::set_idle_hook(idle_hook);
}

void begin(Context& ctx) {
    detail::g_ctx = &ctx;
    ctx.ui.set_paint_clock(k2::systick::micros);   // every paint slice also stops on measured time (PaintBudget::kPassUs)
    for (auto &d : g_st.det) d = {};
    for (auto &d : g_st.vdet) d = {};
    for (auto &s : g_st.swallow) s = false;
    for (auto &w : g_st.was_down) w = false;
    g_st.btn_head = g_st.btn_tail = g_st.btn_count = 0;
    g_st.last_ms = k2::systick::millis();
    g_st.last_btn_ms = g_st.last_ms;
    g_st.last_loop_ms = g_st.last_ms;
    g_st.last_heartbeat_ms = g_st.last_ms;
}

[[gnu::noinline]] bool pass() {   // noinline: main() would otherwise swallow it into its cold boot-time body
    Context& c = *detail::g_ctx;
    bool more_paint = false;
    const uint32_t pass_t0_us = k2::systick::micros();          // instrumentation (k2/core/loop_stats.hpp): this pass's length
    const uint64_t pass_px0 = k2::paint::meter.px_count();      // and the pixels it sent
    k2::loopstat::stats.loop.note(k2::systick::millis());
    k2::gap::loop.note(k2::systick::millis());   // the longest iteration of a charger-test row ([CT] gap)
    mark(Stage::Usb);
    k2::usb::poll();
    mark(Stage::Shell);
    k2::shell_hw::poll();
#if K2_NET
    if (k2::usbcfg::current.net) k2::http_server::service();
#endif
    mark(Stage::Remote);
    idle_hw::pass_guard(c.ui, k2::systick::millis());   // 240 MHz for an attach and a page switch
    switch (c.remote.poll()) {
    case k2::RemoteEvent::Reboot:     c.reboot(); break;
    case k2::RemoteEvent::Screenshot:
#if K2_SCREENSHOT
        mark(Stage::Capture);
        if (c.bootscreen.active()) detail::end_boot_screen(k2::systick::millis());   // a capture repaints the UI's fields over the code
        k2::capture_screen(c.ui, c.remote.screenshot_seq(), k2::systick::millis(), c.remote.screenshot_transport());
#endif
        break;
    case k2::RemoteEvent::Dfu:        c.dfu(); break;
    case k2::RemoteEvent::Fault:      k2::fault::trigger(c.remote.fault_kind()); break;
    case k2::RemoteEvent::None:       break;
    }
    k2::trace_hid_hw::service();                // Black Box push over HID: queues reports while the mode is on (no-op otherwise)
    c.remote.push_events();                     // change events: one report per ~100 ms tick while a host armed them

    mark(Stage::Fctrig);
    k2::fctrig::poll();
    mark(Stage::Transcap);
    k2::transcap::poll();                       // transition capture: one VBUS/CC sample when due (no-op unless armed)

    const uint32_t now = k2::systick::millis();
    const bool tick_due = (now != g_st.last_ms);
    if (tick_due || k2::fusb302::irq_pending()) {      // PD service once per ms, or at once on INT_N wake
        if (tick_due) {
            g_st.last_ms = now;
            k2::loopstat::stats.service.note(now);
        }
        mark(Stage::Service);
        k2::fusb302::service();
    }
    if (tick_due) {   // the CC scan's next step, if one is in flight
        mark(Stage::Fusb302);
        k2::fusb302::scan_continue();
    }
    const bool sampled = sample_buttons(now);
    if (sampled || g_st.btn_count > 0) {
        mark(Stage::Buttons);
        if (!c.bootscreen.showing()) {
            for (int i = 0; i < 4; i++) {
                const Button b = static_cast<Button>(i);
                c.ui.set_remote_pressed(b, g_st.vdet[i].pressed(), now);
                if (!c.boot_key_swallow || b != c.boot_key) c.ui.set_pressed(b, g_st.det[i].pressed() && !g_st.swallow[i], now);
            }
        }
        QueuedButton qb;
        while (pop_btn(qb)) {
            if (c.bootscreen.showing()) {   // the QR screen takes no input but the early close
                if (qb.button == Button::Back && qb.ev == ButtonEvent::Short) detail::end_boot_screen(qb.now);
                continue;
            }
            g_st.press_count++;
            const k2::UiAction act = qb.remote ? c.ui.on_remote_button(qb.button, qb.ev, qb.now)
                                               : c.ui.on_button(qb.button, qb.ev, qb.now);
            if (act == k2::UiAction::Reboot) c.reboot();
        }
    }

    if (now - g_st.last_loop_ms >= kLoopMs) {
        g_st.last_loop_ms = now;
        slow_tasks(now);
        ui_task(c, now);
        if (++g_st.stack_tick >= 5) {
            g_st.stack_tick = 0;
            mark(Stage::Stack);
            watch_stack(g_stack_lowest);
        }
        k2::pcprof::drain();   // K2_PCPROF=1 builds only
    } else {
        if (tick_due && !c.bootscreen.showing()) {
            mark(Stage::UiTick);
            c.ui.charger_test_pass(now);   // a charger test's short steps do not wait for the round
        }
        // A sliced paint goes on at the pass rate: waiting for the next 20 ms tick between slices would stretch a page
        // switch to 20 ms per slice. One slice is bounded by the paint budget (about 8 ms), the pass work above is the
        // same as on any pass, and the button, PD and USB services keep their 1 ms rhythm between slices.
        if (c.ui.painting() && !c.bootscreen.showing()) {
            mark(Stage::UiTick);
            more_paint = c.ui.paint_more(now) && c.ui.painting();
        }
    }

    if (now - g_st.last_heartbeat_ms >= kHeartbeatMs) {
        g_st.last_heartbeat_ms = now;
        mark(Stage::Heartbeat);
        detail::heartbeat(now, g_st.press_count, ++g_st.heartbeats);
    }
    k2::loopstat::stats.note_pass(c.ui.page_index(), k2::systick::micros() - pass_t0_us,
                                  static_cast<uint32_t>(k2::paint::meter.px_count() - pass_px0));
    mark(Stage::Idle);   // the wfi up to the next pass
    return more_paint;
}

}  // namespace k2::mainloop
