// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Remote-control adapter: runs protocol commands (remote_proto.hpp) against the real UI,
// FUSB302 and power monitor. Everything here runs in the main loop; the USB callback only queues.
#include "k2/core/remote.hpp"
#include "k2/core/remote_keys.hpp"
#include "k2/core/device_serial.hpp"
#include "k2/core/held.hpp"
#include "k2/core/survey.hpp"
#include "k2/chargertest/svooc_ceiling.hpp"
#include "k2/battery/battery_hw.hpp"
#include "k2/guard/guard_hw.hpp"
#include "k2/guard/guard_wire.hpp"
#include "k2/ui/capture.hpp"
#include "k2/ui/uiprefs.hpp"
#include "k2/ui/settings_set.hpp"
#include <algorithm>
#include <array>
#include <span>
#include <string_view>
#include "k2/core/eekeep.hpp"
#include "k2/core/log.hpp"
#include "k2/core/loop_guard.hpp"
#include "k2/core/current_warn.hpp"
#include "k2/core/mcu_heat.hpp"
#include "k2/core/gap_meter.hpp"
#include "k2/core/loop_stats.hpp"
#include "k2/core/stage_meter.hpp"
#include "k2/core/paint_meter.hpp"
#include "k2/core/round.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/crm.hpp"
#include "k2/drivers/eeprom.hpp"
#include "k2/pd/attach_pick.hpp"
#include "k2/fastcharge/dpsniff.hpp"
#include "k2/fastcharge/edges.hpp"
#include "k2/drivers/load.hpp"
#include "k2/pd/emk_learn_hw.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/emlib.hpp"
#include "k2/pd/xiaomi_keys.hpp"
#include "k2/core/factory_wipe.hpp"
#include "k2/fastcharge/fastcharge.hpp"
#include "k2/drivers/flash.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/core/fs_put.hpp"
#include "k2/drivers/pin_mark.hpp"
#include "k2/chargertest/result_layout.hpp"
#include "k2/chargertest/session_store.hpp"
#include "k2/core/bootinfo_hw.hpp"
#include "k2/core/boottrace_store.hpp"
#include "k2/core/handback.hpp"
#include "k2/core/hw_revision.hpp"
#include "k2/core/idle_hw.hpp"
#include "k2/fastcharge/fctrig.hpp"
#include "k2/fastcharge/svooc_trig.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/i2c.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/pd/pd_passive.hpp"
#include "k2/pd/power_source.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/chargertest/report_card_remote.hpp"
#include "k2/chargertest/provenance.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/core/storage.hpp"
#include "k2/drivers/sysreset.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/pd/transcap.hpp"
#include "k2/pdspec/plan.hpp"
#include "k2/drivers/usb.hpp"
#if K2_TWIN
#include "k2/twin/twin_hw.hpp"
#endif
#include "k2/twin/wire.hpp"
#include "k2/ui/ui_qrtest.hpp"
#include "k2/core/build_config.h"
#if K2_LOOPPROBE
#include "k2/loopprobe/loop_probe_hw.hpp"
#endif
#if K2_HOST_REPORT
#include "k2/loopprobe/host_report_hw.hpp"
#endif
#include "k2/core/version.hpp"
#include "k2/pd/diag_live.hpp"
#include "k2/pd/diag_wire.hpp"
#include "k2/core/trace_hid_hw.hpp"
#include "k2/core/change_events.hpp"
#include "k2/core/scratch.hpp"
#include "k2/core/strpack.hpp"

namespace k2 {

namespace {

Remote *g_instance = nullptr;

constexpr const char *kButtonNames[4] = {"BACK", "-", "OK", "+"};   // Button order

static_assert(pd::kMaxPdos == remote::kMaxPdos, "PDO table size must match the protocol");
static_assert(std::tuple_size_v<decltype(pd::Emarker::raw_vdos)> == remote::kMaxVdos,
              "VDO table size must match the protocol");

constexpr uint32_t kStreamTimeoutMs = 500;
constexpr unsigned kStreamMinFree = 3;

// The ripple samples, in the scratch arena while a capture is held (Remote::ripple() .. the end of stream_ripple()).
using RippleBuf = std::array<uint16_t, adc::kRippleSamples>;
RippleBuf &ripple_buf() { return scratch::as<RippleBuf>(); }

std::string_view sv(const char *s) { return s ? std::string_view(s) : std::string_view(); }

}  // namespace

Remote::Remote(Ui &ui) : ui_(ui) { g_instance = this; }

uint8_t Remote::free_slots() const {
    return static_cast<uint8_t>((tail_ + kQueueDepth - head_ - 1) % kQueueDepth);
}

void Remote::enqueue(const uint8_t *data, uint16_t len, usb::Route route) {
    const unsigned next = (head_ + 1) % kQueueDepth;
    if (next == tail_) {
        dropped_++;
        return;
    }
    Slot &s = queue_[head_];
    s.len = len > remote::kFrameSize ? remote::kFrameSize : len;
    s.route = route;
    for (uint16_t i = 0; i < s.len; i++) s.data[i] = data[i];
    head_ = next;
}

RemoteEvent Remote::poll() {
    lease_tick();
    port_cable::poll(systick::millis(), ui_.ports_busy());
    ui_.request_tick();
    if (dropped_ != dropped_reported_) {
        dropped_reported_ = dropped_;
        K2LOG("[RMT] request queue overflow, dropped=%d\n", static_cast<int>(dropped_));
    }
    while (tail_ != head_) {
        const Slot &s = queue_[tail_];
        usb::set_reply_route(s.route);
        std::array<uint8_t, remote::kFrameSize> out;
        const bool answer = remote::handle_request(std::span<const uint8_t>(s.data, s.len), *this, out);
        if (answer) {
            if (out[4] != 0) {
                K2LOG("[RMT] cmd=%d seq=%d status=%d\n", static_cast<int>(out[2]),
                            static_cast<int>(out[3]), static_cast<int>(out[4]));
            }
            usb::send_report(out.data());
        }
        const uint8_t seq = s.data[3];
        if (ripple_pending_) {
            ripple_pending_ = false;
            stream_ripple(seq);
            scratch::release();                  // taken by ripple(): the samples are gone with the stream
        }
        tail_ = (tail_ + 1) % kQueueDepth;
        if (shot_pending_) {
            shot_pending_ = false;
            shot_seq_ = seq;
            return RemoteEvent::Screenshot;      // the caller streams the strips after the response
        }
        if (fault_pending_) {
            fault_pending_ = false;
            return RemoteEvent::Fault;
        }
        if (dfu_pending_) {
            dfu_pending_ = false;
            return RemoteEvent::Dfu;             // the caller runs dfu::enter() after the response
        }
        if (reboot_pending_) {
            reboot_pending_ = false;
            return RemoteEvent::Reboot;
        }
    }
    return RemoteEvent::None;
}

bool Remote::button_down(Button b, uint32_t now_ms) {
    return virt_[static_cast<unsigned>(b)].down(now_ms);
}

remote::PingInfo Remote::ping() {
    const hw_revision::Info hw = hw_revision::current();
    return {systick::millis(), sv(kGitHash), sv(kFwVersion), hw.accelerometer_id,
            static_cast<std::uint8_t>(hw.monitor), hw.minor_valid, hw.minor, device_serial::value()};
}

remote::CalibrationInfo Remote::calibration_info() {
    const eeprom::CalInfo c = eeprom::calibration();
    remote::CalibrationStatus status = remote::CalibrationStatus::Absent;
    if (c.state == eeprom::CalState::Ok) status = remote::CalibrationStatus::Ok;
    else if (c.state == eeprom::CalState::Corrupt) status = remote::CalibrationStatus::Corrupt;
    return {status, c.voltage_gain, c.current_zero, c.current_gain};
}

remote::Status Remote::press(uint8_t button, uint16_t ms) {
    if (!virt_[button].press(systick::millis(), ms)) return remote::Status::Busy;
    K2LOG("[RMT] button=%s down for %dms\n", kButtonNames[button], static_cast<int>(ms));
    return remote::Status::Ok;
}

remote::ChargerTestSnapshot Remote::charger_test_results() const {
    return remote::charger_test_snapshot(ui_.charger_test_results(), ui_.charger_test_selection(), ui_.charger_test_stage(),
                                                ui_.charger_test_cursor());
}

static uint16_t sat16(uint32_t v) { return v > 0xFFFFu ? uint16_t(0xFFFF) : static_cast<uint16_t>(v); }

remote::ChargerTestView Remote::charger_test_view() {
    const auto v = ui_.charger_test_view();
    remote::ChargerTestView o;
    o.stage = v.stage; o.cursor = v.cursor; o.rows = v.rows;
    // The 16 bools sit in kCtView bit order (on_screen = bit 0 ... legacy_shown = bit 15): one loop, not 16 tests.
    using V = ChargerTestSession::View;
    static_assert(offsetof(V, legacy_shown) - offsetof(V, on_screen) == 15 && remote::kCtViewOnScreen == 1 &&
                  remote::kCtViewLegacyShown == 1u << 15 && remote::kCtViewWaitPaused == 1u << 10, "View bools follow the kCtView bits");
    const auto *b = reinterpret_cast<const uint8_t *>(&v) + offsetof(V, on_screen);
    for (unsigned i = 0; i < 16; i++)
        if (b[i]) o.flags = static_cast<uint16_t>(o.flags | 1u << i);
    o.confirm_left_ms = sat16(v.confirm_left_ms);
    o.wait_elapsed_ms = sat16(v.wait_elapsed_ms);
    o.wait_total_ms = sat16(v.wait_total_ms);
    o.run_elapsed_s = sat16(v.run_elapsed_s);
    o.card_no = v.card_no; o.delta_n = v.delta_n; o.delta_runs = v.delta_runs;
    o.runnable = v.preview.runnable; o.skipped = v.preview.skipped;
    o.refusal = static_cast<uint8_t>(v.preview.refusal); o.refusal_mv = v.preview.refusal_mv;
    o.pps_points = sat16(v.pps_points); o.avs_points = sat16(v.avs_points);
    o.topology = v.topology; o.run_guard = v.run_guard; o.rmdo = v.rmdo;
    const size_t n = v.message_len < o.message.size() ? v.message_len : o.message.size();
    for (size_t i = 0; i < n; ++i) o.message[i] = v.message[i];
    o.message_len = static_cast<uint8_t>(n);
    return o;
}

remote::ChargerTestStartReply Remote::charger_test_start(uint8_t flags) {
    using R = ChargerTestSession::RemoteStart::Result;
    const auto s = ui_.charger_test_start((flags & remote::kCtStartAllTests) != 0, systick::millis());
    remote::ChargerTestStartReply r;
    if (s.result == R::Busy) { K2LOG("[RMT] charger-test start: busy\n"); r.status = remote::Status::Busy; return r; }
    r.result = s.result == R::Refused ? remote::kCtStartRefused : remote::kCtStartAccepted;
    r.reason = static_cast<uint8_t>(s.reason); r.refusal_mv = s.refusal_mv;
    K2LOG("[RMT] charger-test start all=%d -> %s\n", int((flags & remote::kCtStartAllTests) != 0),
          s.result == R::Refused ? K2_P("refused") : K2_P("confirming"));
    return r;
}

static_assert(static_cast<uint8_t>(ChargerTestSession::Stopped::Nothing) == remote::kCtStopNothing &&
              static_cast<uint8_t>(ChargerTestSession::Stopped::Run) == remote::kCtStopRun &&
              static_cast<uint8_t>(ChargerTestSession::Stopped::Wait) == remote::kCtStopWait &&
              static_cast<uint8_t>(ChargerTestSession::Stopped::Confirmation) == remote::kCtStopConfirm &&
              static_cast<uint8_t>(ChargerTestSession::Stopped::Refusal) == remote::kCtStopRefusal &&
              static_cast<uint8_t>(ChargerTestSession::Stopped::Resume) == remote::kCtStopResume,
              "CANCEL's reply byte is the session's Stopped value");

uint8_t Remote::charger_test_cancel() {
    const auto s = static_cast<uint8_t>(ui_.charger_test_stop(systick::millis()));
    K2LOG("[RMT] charger-test cancel -> %d\n", int(s));
    return s;
}

remote::Status Remote::charger_units(std::span<const uint8_t> units) {
    if (ui_.charger_test_busy()) return remote::Status::Busy;
    K2LOG("[TEST] units set n=%u\n", unsigned(units.size()));
    return ui_.charger_test_set_units(units) ? remote::Status::Ok : remote::Status::BadArg;
}

// The PPS / AVS deep sweeps left the charger test for PD Spec (user 2026-12-19): "off" is what every run does, "on" is refused.
remote::Status Remote::charger_sweep(bool on) {
    if (ui_.charger_test_busy()) return remote::Status::Busy;
    if (!on) return remote::Status::Ok;
    K2LOG("[TEST] pps/avs sweep refused: PD Spec runs the sweeps\n");
    return remote::Status::BadArg;
}

remote::Status Remote::charger_avs_sweep(bool on) { return charger_sweep(on); }

remote::Status Remote::charger_scp_sweep(bool on) {
    if (ui_.charger_test_busy()) return remote::Status::Busy;
    if (!ui_.charger_test_set_scp_sweep(on)) {
        K2LOG("[TEST] scp sweep refused: Deep only\n");
        return remote::Status::BadArg;
    }
    K2LOG("[TEST] scp deep sweep %s\n", on ? "on" : "off");
    return remote::Status::Ok;
}

remote::Status Remote::charger_level(uint8_t level) {
    if (ui_.charger_test_busy()) return remote::Status::Busy;
    if (!ui_.charger_test_set_level(level, true)) return remote::Status::BadArg;
    return remote::Status::Ok;
}

size_t Remote::mi_cable_auth(std::span<const uint8_t> p, std::span<uint8_t> out) {
    static_assert(pd::mi::kKeyCount == 10);
    if (!p.empty() && (p[0] == 2 || p[0] == 3)) {   // phone-side sink key: [2] reads, [3, key] sets
        if (p[0] == 3 && p.size() >= 2 && p[1] < pd::mi::kKeyCount) fusb302::set_mi_sink_key(p[1]);
        out[0] = fusb302::mi_sink_key();
        out[1] = uint8_t(pd::mi::kKeyCount);
        out[2] = uint8_t(pd::mi::kHasPrivKeys);
        return 3;
    }
    if (p.size() >= 10 && p[0] == 1) {   // set: [1, on, key, trailing u32 LE, half, reply, payload]
        emk_spoof::MiAuthCfg c;
        c.on = p[1] != 0;
        c.key = p[2];
        c.trailing = remote::detail::rd32(&p[3]);
        c.half = p[7];
        c.reply = p[8];
        c.payload = p[9];
        emk_spoof::set_mi_auth(c);
    }
    const emk_spoof::MiAuthCfg c = emk_spoof::mi_auth();
    out[0] = c.on ? 1 : 0;
    out[1] = c.key;
    remote::detail::wr32(&out[2], c.trailing);
    out[6] = c.half;
    out[7] = c.reply;
    out[8] = c.payload;
    return 9;
}

remote::ChargerSweepDepthReply Remote::charger_sweep_depth(const uint8_t* set) {
    remote::ChargerSweepDepthReply r;
    if (set) {
        if (ui_.charger_test_busy()) { r.status = remote::Status::Busy; return r; }
        if (*set == std::uint8_t(ctsweep::Depth::Phone)) K2LOG("[TEST] sweep step Phone refused: retired, 100 mV steps\n");
        if (!ui_.charger_test_set_sweep_depth(*set)) { r.status = remote::Status::BadArg; return r; }
    }
    r.depth = ui_.charger_test_sweep_depth();
    return r;
}

remote::ChargerSvoocCapReply Remote::charger_svooc_cap(const uint8_t* set) {
    remote::ChargerSvoocCapReply r;
    if (set) {
        if (ui_.charger_test_busy()) { r.status = remote::Status::Busy; return r; }
        if (!ui_.charger_test_set_svooc_cap(*set)) { r.status = remote::Status::BadArg; return r; }
        K2LOG("[TEST] svooc ceiling stage mode=%u\n", unsigned(*set));
    }
    const auto& ev = ui_.charger_test_results().evidence();
    r.info.mode = ui_.charger_test_svooc_cap();
    r.info.end = ev.svooc_end; r.info.why = ev.svooc_why; r.info.asks = ev.svooc_asks; r.info.word = ev.svooc_word;
    r.info.vmax_mv = ev.svooc_vmax_mv; r.info.stop_ms = ev.svooc_stop_ms; r.info.ident = ev.vooc_ident;
    return r;
}

remote::ChargerCableReply Remote::charger_cable(const ctcable::Choice* set) {
    remote::ChargerCableReply r;
    if (set) {
        if (ui_.charger_test_busy()) { r.status = remote::Status::Busy; return r; }
        if (!ui_.charger_test_set_cable(*set)) { r.status = remote::Status::BadArg; return r; }
        K2LOG("[TEST] cable choice set kind=%u seq=%u\n", unsigned(set->kind), unsigned(set->seq));
    }
    r.info = ui_.charger_test_cable_info();
    return r;
}

// Retired with the 6 A hunt rows (the Xiaomi unit asks only what the list advertises): the command keeps its id and layout and
// answers that the run holds no refused hunt row.
remote::ChargerHuntReply Remote::charger_hunt(uint8_t slot) const {
    (void)slot;
    remote::ChargerHuntReply r;
    r.run_id = ui_.charger_test_results().run_id();
    return r;
}

remote::StateInfo Remote::state() {
    remote::StateInfo s;
    const auto pm = power::read();
    const bool online = pm.has_value();
    const pd::SourceCaps *caps = &pd::active_caps();
    s.page = ui_.page_index();
    s.active_cc = fusb302::active_cc();
    s.spec_rev = caps->spec_rev;
    s.num_pdos = caps->num_pdos;
    s.pd_valid = caps->valid;
    s.chip = static_cast<uint8_t>(power::chip());
    s.pm_online = online;
    s.log_on = usb::log_enabled();
    if (online) {
        // VBUS is the latest sample, not read()'s 128-sample (~2.5 s) mean: right after a request the mean still blends in the
        // previous level (UGREEN QA 2026-11-15: a 5 V hold after 20 V bursts read 9.8-10.2 V, the 2.5 s mean of the 20 V / 5 V
        // mix; the stream showed 5.1 V). Current and power stay the means: power_mw is the mean V x mean I, not fast V x I.
        s.vbus_mv = power::vbus_fast_mv().value_or(pm->vbus_mv);
        s.current_ma = pm->current_ma;
        s.power_mw = pm->power_mw;
    }
    s.energy_mwh = ui_.energy_mwh();
    if (const auto a = adc::read()) {
        s.dp_mv = static_cast<uint16_t>(a->dp_mv);
        s.dm_mv = static_cast<uint16_t>(a->dm_mv);
        s.cc1_mv = static_cast<uint16_t>(a->cc1_mv);
        s.cc2_mv = static_cast<uint16_t>(a->cc2_mv);
        s.aux_mv = static_cast<uint16_t>(a->aux_mv);
        s.temp_deci_c = static_cast<int16_t>(a->temp.deci_c);
        s.mcu_temp_deci_c = static_cast<int16_t>(a->mcu.deci_c);
        s.adc_flags = 1u | (a->temp.valid ? 2u : 0u) | (a->temp.calibrated ? 4u : 0u) | (a->mcu.valid ? 8u : 0u);
    }
    s.adc_flags |= (mcuheat::monitor.hot() ? remote::kStateMcuHot : 0u) | (mcuheat::monitor.injected() ? remote::kStateMcuInjected : 0u) |
                   (curwarn::monitor.on(curwarn::kOver6) ? remote::kStateOver6a : 0u) | (curwarn::monitor.on(curwarn::kOver10) ? remote::kStateOver10a : 0u);
    s.fc = static_cast<uint8_t>(fastcharge::label());   // SVOOC while a proven session is live, like Home
    const pd::Link &link = ui_.link();
    const uint32_t now = systick::millis();
    s.link_flags = (link.charger_stale() ? remote::kLinkStale : 0) | (link.waiting() || link.charger_waiting() ? remote::kLinkWaiting : 0) |
                   (link.inline_mode() ? remote::kLinkInline : 0) | (link.cable_stale() ? remote::kLinkCableStale : 0) |
                   (link.cable_scanned() ? remote::kLinkCableScanned : 0) |
                   (link.cc_cross() == raguard::CrossKind::Crossed ? remote::kLinkCrossed : 0) |
                   (link.cc_cross() == raguard::CrossKind::Hint ? remote::kLinkFlipHint : 0) |
                   (link.pd_verdict() == pd::PdVerdict::None ? remote::kLinkNoPd : 0);   // the settled no-PD verdict (Row C)
    s.age_s = link.attached() ? 0 : link.detached_for_s(now);
    s.cable_age_s = link.cable_scanned() ? link.cable_age_s(now) : 0;
    s.reset_flags = sysreset::reset_flags() & 0xFC000000u;   // CTRLSTS reset-cause bits 26..31 only
    s.inline_cause = static_cast<uint8_t>(link.inline_cause());
    const pd::Survey &sv = survey::state();   // the web's "Reading charger n/m", as the Connection page's status line
    s.survey_flags = uint8_t((sv.running() ? 1 : 0) | (survey::auto_due() ? 2 : 0) | (ui_.cable_kept_3a() ? remote::kStateCableKept3a : 0) |
                             (fusb302::cmd_detached() ? remote::kStatePdDetached : 0));
    s.survey_resolved = static_cast<uint8_t>(std::min(sv.resolved(), 255u));
    s.survey_planned = static_cast<uint8_t>(std::min(sv.planned(), 255u));
    return s;
}

// Ui::session() field for field; the page-dependent derivations live in the Ui, next to the screens that show them.
remote::SessionInfo Remote::session() {
    const Ui::Session u = ui_.session();
    remote::SessionInfo s;
    s.mah = u.mah;
    s.elapsed_s = u.elapsed_s;
    s.proto_kind = u.proto_kind;
    s.limit_ma = u.limit_ma; s.max_mv = u.max_mv; s.typec_ma = u.typec_ma;
    s.busy = static_cast<uint8_t>(u.busy);
    s.fc_release = u.fc_release;
    s.topology = u.topology; s.wait_kind = u.wait_kind; s.pd_none_why = u.pd_none_why;
    s.open_cc_mv = u.open_cc_mv;
    s.depth = u.depth;
    for (size_t i = 0; i < s.stack.size(); i++) s.stack[i] = u.stack[i];
    s.sub = u.sub; s.sel = u.sel; s.count = u.count; s.home_window = u.home_window; s.flags = u.flags;
    s.pc_link = u.pc_link;
    s.ring_target = u.ring_target;
    return s;
}

// The Diag page rows as numbers: the same driver reads DiagPage::sample() and update() make (usb::stats_snapshot, fusb302).
remote::DiagInfo Remote::diag() {
    const usb::StatsSnapshot u = usb::stats_snapshot();
    remote::DiagInfo d;
    d.fusb_id = fusb302::device_id();
    d.pd_rx = fusb302::rx_count();
    d.usb_resets = u.resets; d.usb_isrs = u.isrs; d.log_sent = u.log_sent; d.log_dropped = u.log_dropped;
    d.poll_gap_max_ms = u.poll_gap_max;
    d.usb_configured = usb::configured() ? 1 : 0;
    static_assert(unsigned(loopguard::Reason::Certain) == remote::kLoopCertain && unsigned(loopguard::Reason::Suspected) == remote::kLoopSuspected);
    d.loop = static_cast<uint8_t>(static_cast<unsigned>(loopguard::reason()) | (usb::host_active() ? remote::kLoopHost : 0));
    d.loop_events = loopguard::events();
    const pd::fusberr::Counters e = fusb302::error_counts();
    d.collisions = e.collisions; d.alerts = e.alerts; d.rx_full = e.rx_full; d.retry_fail = e.retry_fail; d.tx_timeout = e.tx_timeout;
    d.vconn_ocp = e.vconn_ocp; d.vconn_ovrtemp = e.vconn_ovrtemp;
    d.vconn_fault = static_cast<uint8_t>(fusb302::vconn_fault());
    d.cable_fault = static_cast<uint8_t>(fusb302::last_cable_read().fault);
    const i2c::Stats b = i2c::stats(i2c::Bus::Fusb);
    d.i2c_nacks = b.nacks; d.i2c_stretch = b.stretch_timeouts;
    d.i2c_speed = static_cast<uint8_t>(i2c::fusb_speed());
    d.i2c_nack_fail = b.nack_fail;
    d.i2c_ina_nacks = i2c::stats(i2c::Bus::Ina).nacks;
    return d;
}

// The strip as the page on screen sets it (Ui::labels(), what draw_slot reads), cut to the wire's 7 character words.
remote::KeysInfo Remote::keys() {
    return remote::keys_from_labels(ui_.labels(), ui_.strip_hidden());
}

remote::PdoSnapshot Remote::pdos() {
    remote::PdoSnapshot snap;
    const pd::SourceCaps *caps = &pd::active_caps();
    snap.valid = caps->valid;
    snap.spec_rev = caps->spec_rev;
    snap.num_pdos = caps->num_pdos > pd::kMaxPdos ? pd::kMaxPdos : caps->num_pdos;
    for (unsigned i = 0; i < snap.num_pdos; i++) {
        const pd::Pdo &p = caps->pdos[i];
        snap.pdo[i] = {static_cast<uint8_t>(p.type), p.raw, p.min_mv, p.max_mv, p.max_ma, p.max_mw};
    }
    snap.raw_header = caps->raw_header;
    const pd::SourceCapsExt &x = fusb302::ext().caps_ext;
    const uint8_t sce = x.valid ? x.pdp_w : 0;
    const uint32_t mw = caps->valid ? pdspec::max_pdp_mw(*caps, sce) : 0;
    snap.pdp_w = static_cast<uint8_t>(round::mw_to_w(mw));
    snap.pdp_src = sce ? remote::kPdpSce : snap.pdp_w ? remote::kPdpDerived : remote::kPdpNone;
    snap.epr_pdp_w = x.valid ? x.epr_pdp_w : 0;
    return snap;
}

remote::EmarkerSnapshot Remote::emarker() {
    remote::EmarkerSnapshot e;
    const pd::Emarker *m = &fusb302::emarker();
    e.valid = m->valid;
    e.is_active = m->is_active;
    e.vid = m->vid;
    e.pid = m->pid;
    e.xid = m->xid;
    e.hw_rev = m->hw_rev;
    e.fw_rev = m->fw_rev;
    e.max_a = m->max_current_a;
    e.max_v = m->max_voltage_v;
    e.max_w = m->max_power_w;
    e.num_vdos = m->num_vdos > remote::kMaxVdos ? remote::kMaxVdos : m->num_vdos;
    e.vendor = m->vendor_str.view();
    e.speed = sv(m->speed_str);
    for (unsigned i = 0; i < e.num_vdos; i++) e.vdo[i] = m->raw_vdos[i];
    e.sop = m->sop;
    e.spec_rev = m->spec_rev;
    e.vdo_version = m->vdo_version;
    e.latency_code = m->latency_code;
    e.termination = m->termination;
    e.max_temp_c = m->max_temp_c;
    e.shutdown_temp_c = m->shutdown_temp_c;
    e.u3_power = m->u3_power;
    e.usb_lanes = m->usb_lanes;
    e.flags = (m->type_c_plug ? remote::kEmFlagTypeC : 0) | (m->vconn_required ? remote::kEmFlagVconn : 0) |
              (m->epr_capable ? remote::kEmFlagEpr : 0) | (m->vdo2_valid ? remote::kEmFlagVdo2 : 0) |
              (m->usb4_supported ? remote::kEmFlagUsb4 : 0) | (m->usb_gen2 ? remote::kEmFlagGen2 : 0) |
              (m->optical_isolated ? remote::kEmFlagOptical : 0) |
              (fusb302::cable_thunderbolt() ? remote::kEmFlagThunderbolt : 0);
    const emk_variant::Answered a = fusb302::cable_answered();
    e.answered_orientation = a.orientation;
    e.answered_hdr_rev = a.spec_rev;
    e.answered_svdm = a.svdm;
    e.answered_attempt = a.attempt;
    const emk_attached::ReadInfo ri = fusb302::last_cable_read();
    e.read_mode = static_cast<uint8_t>(ri.mode);
    e.read_acks = ri.acks;
    e.pull_down = static_cast<uint8_t>(fusb302::pull_down());
    e.full = fusb302::cable_extra();
    return e;
}

remote::IdentitySnapshot Remote::identity() {
    remote::IdentitySnapshot s;
    const pd::VdmInfo &v = fusb302::vdm();
    const pd::SourceCaps &c = pd::active_caps();
    // After an alone-Identify's release the detach cleared the live VDM record: fall back to the identity
    // the Identify collected, while it is still current (the phone still on the port).
    const pd::Identity &id = v.identity.valid ? v.identity : (fusb302::identify_current() ? fusb302::identify_identity() : v.identity);
    const pd::VidPid vp = pd::resolve_vid_pid(id, fusb302::ext());
    const bool from_id = id.valid && pd::real_vid(id.vid);
    s.flags = (c.epr ? remote::kIdFlagEpr : 0) | (c.epr_partial ? remote::kIdFlagEprPartial : 0) |
              (v.cuktech ? remote::kIdFlagCuktech : 0) | (v.xiaomi ? remote::kIdFlagXiaomi : 0) |
              static_cast<uint8_t>(static_cast<unsigned>(fusb302::vendor_login().result()) << remote::kIdLoginShift);
    s.valid = vp.valid();
    s.vid = vp.vid;
    s.pid = vp.pid;
    s.bcd = from_id ? id.bcd : 0;
    s.num_svids = v.num_svids > remote::kMaxIdSvids ? remote::kMaxIdSvids : v.num_svids;
    for (unsigned i = 0; i < s.num_svids; i++) s.svids[i] = v.svids[i];
    if (from_id) {
        s.vendor = id.vendor.view();
        s.model = sv(id.model);
    } else if (vp.valid()) {
        static pd::VendorName fallback_vendor;
        fallback_vendor = pd::vendor_find(vp.vid);
        s.vendor = fallback_vendor.view();
    }
    if (s.model.empty()) {   // no model known: the power its vendor protocol named
        static StrBuf<20> rating;
        rating.clear();
        conn::rating_text(v, rating);
        s.model = rating.view();
    }
    return s;
}

remote::Status Remote::action(uint8_t id, bool confirm) {
#if K2_TWIN
    if (id == remote::kActionTwinSave) {   // Link > Sink "Save as twin": the page's code path; the result is `twin learn` status
        const twin_hw::SaveOut o = twin_hw::save_held(ui_.twin_ctx(systick::millis()), confirm);
        switch (o.what) {
        case twin_hw::SaveOut::What::Saved: return o.how == twin_hw::Learn::Ok ? remote::Status::Ok : remote::Status::Busy;
        case twin_hw::SaveOut::What::Asking: return remote::Status::Ok;
        case twin_hw::SaveOut::What::NeedConfirm: return remote::Status::NeedConfirm;
        case twin_hw::SaveOut::What::Refused:
        case twin_hw::SaveOut::What::Nothing: return remote::Status::Busy;
        }
    }
#endif
    if (id < static_cast<uint8_t>(Action::PdRescan) || id > static_cast<uint8_t>(Action::Identify))
        return remote::Status::BadArg;
    K2LOG("[RMT] action=%d confirm=%d\n", static_cast<int>(id), confirm ? 1 : 0);
    // The dispatcher already refuses this; the backend asks again so no other caller can start a VBUS-raising action unconfirmed.
    if (remote::action_needs_confirm(id) && !confirm) return remote::Status::NeedConfirm;
    // A declined run (a charger test or an FC release owns the ports, a negotiation is in flight) is Busy with no
    // payload; NeedConfirm is only the confirm check above.
    return remote::action_start_status(ui_.run_action(static_cast<Action>(id), systick::millis(), confirm));
}

static_assert(static_cast<uint8_t>(Ui::LinkResetResult::NeedConfirm) == remote::kLinkResetNeedConfirm);
uint8_t Remote::link_reset(bool confirm) {   // the K2 row's call; the page's own toast is the host's to show
    return static_cast<uint8_t>(ui_.link_reset(confirm, systick::millis()));   // Ui::link_reset logs what it sent
}

uint8_t Remote::epr_read() {
    return static_cast<uint8_t>(ui_.ask_epr_offers(systick::millis()));
}

setwire::Values Remote::settings() { return settings::read(ui_); }

remote::Status Remote::settings_write(uint8_t id, uint16_t v, bool confirm) {
    switch (settings::write(ui_, static_cast<setwire::Id>(id), v, confirm, usb::reply_route() == usb::Route::Vendor)) {
    case settings::WriteErr::Ok: return remote::Status::Ok;
    case settings::WriteErr::NeedConfirm: return remote::Status::NeedConfirm;
    case settings::WriteErr::BadArg: return remote::Status::BadArg;
    default: return remote::Status::Busy;   // a run owns the ports, or flash refused the write
    }
}

remote::IdentifyResult Remote::identify_device(uint8_t op) {
    remote::IdentifyResult r;
    if (op != 0) {
        K2LOG("[RMT] identify-device op=%d\n", static_cast<int>(op));
        const Ui::IdResult ir = ui_.identify(systick::millis());
        if (ir != Ui::IdResult::Started) {
            const IdRefusalWire w = identify_refusal_wire(ir);   // inline -> pd::Err::Inline, a running test stays Busy
            r.status = w.status;
            r.err = w.err;
            return r;
        }
    }
    const pd::IdStatus &s = fusb302::identify_status();
    r.progress.state = static_cast<uint8_t>(s.state);
    r.progress.step = static_cast<uint8_t>(s.step);
    r.progress.ok_mask = s.ok_mask;
    r.progress.skipped_mask = s.skipped_mask;
    r.progress.retries = s.retries;
    r.progress.num_sink_pdos = s.num_sink_pdos;
    for (unsigned i = 0; i < r.progress.sink_pdos.size(); i++) r.progress.sink_pdos[i] = s.sink_pdos[i];
    r.progress.revision = s.revision;
    r.progress.ok_full = s.ok_mask;
    r.progress.skipped_full = s.skipped_mask;
    r.progress.dual_role = s.dual_role;
    r.progress.sink_ext_len = s.sink_ext_len;
    r.progress.sink_ext = s.sink_ext;
    return r;
}

remote::RereadResult Remote::reread(uint8_t op, uint8_t mask) {
    remote::RereadResult r;
    if (op == remote::kRereadAnswers) {
        r.read = {reinterpret_cast<const uint8_t *>(&fusb302::source_readout()), sizeof(pd::SourceReadout)};
        return r;
    }
    if (op == 1 || op == remote::kRereadEvery) {
        K2LOG("[RMT] reread start mask=0x%02X\n", static_cast<unsigned>(mask));
        if (ui_.ports_busy() || !fusb302::reread_start(mask, op == remote::kRereadEvery)) { r.status = remote::Status::Busy; return r; }
    } else if (op == 2) {   // stop a re-read and release the lab attach, whoever made it; Busy = a run or a far sink owns the line, nothing changed
        K2LOG("[RMT] reread abort\n");
        if (ui_.ports_busy() || !fusb302::reread_abort()) { r.status = remote::Status::Busy; return r; }
    } else if (op == 3) {
        fusb302::set_sink_cap_ext_mode(static_cast<pd::SinkCapExtMode>(mask));
    } else if (op == 4) {   // the next run's attach scan may take only this line (0 = normal)
        if (mask > 2) { r.status = remote::Status::BadArg; return r; }
        fusb302::set_force_line(mask);
    } else if (op == 5) {   // Ra mode (PC13 high, Rd on CC2 alone): the top-plug e-marker spoof
        K2LOG("[RMT] reread ra %u\n", static_cast<unsigned>(mask));
        if (!fusb302::ra_set(mask != 0)) { r.status = remote::Status::Busy; return r; }
    } else if (op == 6) {   // lab: pin the Rd (1 / 2, 0 = release) so a HID-powered K2 stands in for a charger-powered one
        K2LOG("[RMT] reread pin %u\n", static_cast<unsigned>(mask));
        if (!fusb302::debug_pin(mask)) { r.status = remote::Status::Busy; return r; }
    } else if (op == 8) {   // lab: a controlled re-attach, the Rd off for mask x 10 ms (Ra kept), VBUS watched every ms
        if (fusb302::inline_mode()) { r.status = remote::Status::Busy; return r; }   // never drive CC with a host's link inline
        const uint32_t gap = static_cast<uint32_t>(mask) * 10u;
        int32_t vmin = INT32_MAX, vend = -1;
        uint32_t below4 = 0;
        power::poll();
        const int32_t vstart = power::vbus_fast_mv().value_or(-1);
        auto watch = [&](uint32_t ms, bool serve) {
            const uint32_t t0 = systick::millis();
            uint32_t last = t0;
            while (systick::millis() - t0 < ms) {
                const uint32_t t = systick::millis();
                if (t == last) continue;
                last = t;
                power::poll();
                if (serve) fusb302::service();
                const int32_t v = power::vbus_fast_mv().value_or(-1);
                if (v >= 0 && v < vmin) vmin = v;
                if (v >= 0 && v < 4000) below4++;
                vend = v;
            }
        };
        fusb302::rd_glitch_begin();
        watch(gap, false);
        fusb302::rd_glitch_end();
        watch(1500, true);   // the re-attach too
        K2LOG("[RMT] rd glitch %u ms: vbus start %d min %d end %d mV, %u ms below 4 V\n", static_cast<unsigned>(gap),
              static_cast<int>(vstart), static_cast<int>(vmin == INT32_MAX ? -1 : vmin), static_cast<int>(vend), static_cast<unsigned>(below4));
    } else if (op == 7) {   // lab: the unit boundary's Soft_Reset (the source re-announces, the Rd is kept)
        K2LOG("[RMT] reread relook\n");
        fusb302::unit_hold(false);
    }
    const pd::RereadStatus &s = fusb302::reread_status();
    r.info.state = static_cast<uint8_t>(s.state);
    r.info.step = static_cast<uint8_t>(s.step);
    r.info.mask = s.mask;
    r.info.ok_mask = s.ok_mask;
    r.info.skipped_mask = s.skipped_mask;
    r.info.pdos_before = s.pdos_before;
    r.info.pdos_last = s.pdos_last;
    r.info.caps_rx = s.caps_rx;
    r.info.flags = uint8_t((s.avs_seen ? 1 : 0) | (s.attaching ? 2 : 0) | (s.attach_failed ? 4 : 0) | (fusb302::ra_active() ? 8 : 0));
    return r;
}

remote::AppleReadResult Remote::apple_read(uint8_t op) {
    // Lab-only, off by default (k2/pd/apple_readout.hpp): op 1 arms the readout - our SVIDs ACK adds
    // 0x05AC and the sink re-requests the current contract, so the source re-runs its 0x05AC
    // discovery. The gate is the one in pd::apple_read_refusal; the sink double-checks the hard ones.
    remote::AppleReadResult r;
    if (op == 1) {
        const pd::AppleFacts facts{ui_.charger_test_busy(), ui_.link().inline_mode(),
                                   fusb302::trigger_refusal() != pd::TriggerRefusal::None,
                                   fusb302::sink_status().held, fusb302::answers_sop()};
        pd::AppleRefusal ref = pd::apple_read_refusal(facts);
        if (ref == pd::AppleRefusal::None) {
            K2LOG("[RMT] apple-read start\n");
            const pd::Err e = fusb302::apple_read_start();
            if (e != pd::Err::Ok)
                ref = e == pd::Err::Inline ? pd::AppleRefusal::Inline
                    : e == pd::Err::NoCaps ? pd::AppleRefusal::NoContract : pd::AppleRefusal::Busy;
        }
        if (ref != pd::AppleRefusal::None) {
            K2LOG("[RMT] apple-read refused why=%s\n", pd::apple_refusal_name(ref));
            r.status = ref == pd::AppleRefusal::Busy ? remote::Status::Busy : remote::Status::BadArg;
            r.refusal = static_cast<uint8_t>(ref);
            return r;
        }
    }
    const pd::AppleInfo &a = fusb302::apple_info();
    r.info.armed = fusb302::apple_armed() ? 1 : 0;
    r.info.why = static_cast<uint8_t>(a.why);
    r.info.reads = a.reads;
    r.info.ok = a.ok;
    // The field arrays are always NUL-terminated (arm zeroes them, the engine writes < 24 chars).
    r.info.maker = a.maker.data();
    r.info.product = a.product.data();
    r.info.fw = a.fw.data();
    r.info.hw = a.hw.data();
    r.info.field90 = a.field90.data();
    r.info.serial = a.serial.data();
    return r;
}

#if K2_PDLIMIT
// PD limiter: arm / off / status. RAM only (short-lived comeback record if UI resets bus-powered); off resets a held list;
// refusal is pd::LimRefusal, BadArg for invalid config, Busy for port owner.
remote::LimitView Remote::pd_limit(uint8_t op, const pd::LimConfig &cfg) {
    remote::LimitView v;
    if (op == remote::kLimitArm || op == remote::kLimitArmCfg) {
        // a live contract the sniffer cannot seed from is reset first (the shell's arm is the user's confirmation)
        const Ui::LimitSet ls = ui_.pd_limit_shell_arm(cfg, systick::millis());
        if (ls == Ui::LimitSet::BadLimit || ls == Ui::LimitSet::Busy) {
            const pd::LimRefusal why = ls == Ui::LimitSet::BadLimit ? pd::LimRefusal::BadLimit : pd::LimRefusal::Busy;
            v.status = why == pd::LimRefusal::BadLimit ? remote::Status::BadArg : remote::Status::Busy;
            v.refusal = static_cast<uint8_t>(why);
            return v;
        }
    } else if (op == remote::kLimitOff) {
        // the UI's off, confirmed: a forged list the sink still holds is undone by an inline Hard Reset
        ui_.pd_limit_set(pd::LimConfig{}, true, true, systick::millis());
    }
    v.s = &fusb302::limit_status();
    return v;
}
#endif

#if K2_OPPO_PROBE
// Lab-only OPPO / OnePlus probe (k2/pd/oppo_probe.hpp). The remote's half of the gate: the port owners and the UI's inline latch;
// the driver adds the rest.
static pd::oppo::Facts oppo_facts(Ui &ui) {
    pd::oppo::Facts f;
    f.ports_busy = ui.port_owner_busy();
    f.inline_mode = ui.link().inline_mode();
    return f;
}

static remote::Status oppo_status(pd::oppo::Refusal why) {
    return why == pd::oppo::Refusal::Busy || why == pd::oppo::Refusal::Running ? remote::Status::Busy : remote::Status::BadArg;
}

remote::OppoView Remote::oppo_probe(uint8_t op, const pd::oppo::Config &cfg) {
    remote::OppoView v;
    if (op == remote::kOppoStart) {
        const pd::oppo::Refusal why = fusb302::oppo_start(cfg, oppo_facts(ui_));
        if (why != pd::oppo::Refusal::None) {
            v.status = oppo_status(why);
            v.refusal = static_cast<uint8_t>(why);
            return v;
        }
    } else if (op == remote::kOppoStop) {
        fusb302::oppo_stop();
    }
    v.running = fusb302::oppo_running();
    v.r = &fusb302::oppo_result();
    return v;
}

// `pd oppo-power`: one advertised point of the list in force now (pd::oppo::pick_power), through the UI's own trigger (its confirm
// and load rules); nothing is asked that the source does not offer.
remote::OppoPowerResult Remote::oppo_power(uint16_t mv, uint16_t ma, bool confirm) {
    remote::OppoPowerResult r;
    pd::oppo::Refusal why = fusb302::oppo_gate(oppo_facts(ui_), false);
    pd::oppo::Pick pick;
    if (why == pd::oppo::Refusal::None) {
        pick = pd::oppo::pick_power(fusb302::caps(), mv, ma);
        if (pick.pos == 0) why = pd::oppo::Refusal::BadArg;
    }
    K2LOG("[OPPO] power mv=%u ma=%u pos=%u why=%u\n", unsigned(mv), unsigned(ma), unsigned(pick.pos), unsigned(why));
    if (why != pd::oppo::Refusal::None) {
        r.status = oppo_status(why);
        r.why = static_cast<uint8_t>(why);
        return r;
    }
    r.pos = pick.pos; r.mv = pick.mv; r.ma = pick.ma;
    const Ui::TriggerOutcome o = ui_.trigger({pick.pos, pick.mv, pick.ma}, systick::millis(), confirm, false);
    if (o.need_confirm) { r.status = remote::Status::NeedConfirm; return r; }
    r.err = static_cast<uint8_t>(o.err);
    r.status = o.err == pd::Err::Ok ? remote::Status::Ok : o.err == pd::Err::Busy ? remote::Status::Busy : remote::Status::BadArg;
    return r;
}
#endif   // K2_OPPO_PROBE

static remote::PdOpResult pd_result(pd::Err e) {
    remote::PdOpResult r;
    r.err = static_cast<uint8_t>(e);
    r.status = e == pd::Err::Ok ? remote::Status::Ok : e == pd::Err::Busy ? remote::Status::Busy : remote::Status::BadArg;
    return r;
}

// A Busy names its gate: the status alone cannot tell a running test from an identify or a request still in flight.
remote::PdOpResult Remote::refusal(pd::Err e) {
    remote::PdOpResult r = pd_result(e);
    if (e == pd::Err::Busy) {
        const pd::BusyWhy why = ui_.ports_busy() ? pd::BusyWhy::Test : guard::hw::service().holds() ? pd::BusyWhy::Guard : fusb302::busy_why();
        r.why = static_cast<uint8_t>(why);
        K2LOG("[RMT] pd busy: %s\n", pd::busy_why_name(why));
    }
    return r;
}

remote::PdOpResult Remote::pd_request(uint8_t pos, uint16_t mv, uint16_t ma, bool confirm, bool over_load) {
    K2LOG("[RMT] pd request pos=%d mv=%d ma=%d confirm=%d over_load=%d\n", static_cast<int>(pos), static_cast<int>(mv),
                 static_cast<int>(ma), confirm ? 1 : 0, over_load ? 1 : 0);
    const Ui::TriggerOutcome o = ui_.trigger({pos, mv, ma}, systick::millis(), confirm, over_load);
    if (o.need_confirm) return {remote::Status::NeedConfirm, 0};
    return refusal(o.err);
}

remote::PdOpResult Remote::pd_release() {
    K2LOG("[RMT] pd release\n");
    lease_.clear();   // the host let go of the output itself
    ui_.trigger_release(systick::millis());
    return {};
}

// `pd detach`: the driver judges with its own facts plus the three only the Ui and the supply latch know. Done, the host's lease and the
// trigger's arming go with the contract the driver already forgot.
remote::PdDetachResult Remote::pd_detach() {
    pd::CmdDetachFacts f{};
    f.inline_link = ui_.link().inline_mode();
    f.busy = ui_.port_owner_busy();
    f.self_powered = !power_source::decided() || power_source::bus_powered();
    const std::int32_t vbus = power::vbus_fast_mv().value_or(0);
    const pd::CmdDetach r = fusb302::cmd_detach(f);
    if (r == pd::CmdDetach::Done || r == pd::CmdDetach::Already) {
        port_cable::cancel();
        ui_.asked().drop();   // the guard's own detach too
    }
    if (r == pd::CmdDetach::Done) {
        lease_.clear();
        ui_.trigger_forget();
    }
    const bool done = r == pd::CmdDetach::Done || r == pd::CmdDetach::Already;
    return {static_cast<uint8_t>(r), done ? fusb302::cmd_detached_ms() : 0u,
            static_cast<uint16_t>(r == pd::CmdDetach::Done ? std::clamp<std::int32_t>(vbus, 0, 0xFFFF) : 0)};
}

// The host dead-man lease (k2/core/lease.hpp). The dispatcher arms it for the host commands that can hold the output above
// 5 V and refreshes it on every request; poll() ticks it once per main-loop pass and runs the same stop path on expiry or
// an unplug. A charger test is never stopped by it: the lease ends when a test takes the ports.
void Remote::lease_touch() {
    const uint32_t now = systick::millis();
    lease_.touch(now);
    events::hub().touch(now);   // any request keeps the change events armed
}

void Remote::lease_arm() {
    const uint32_t now = systick::millis();
    lease_.arm(now);
    K2LOG("[RMT] lease armed %d\n", static_cast<int>(lease_.info(now).length_s));
}

remote::LeaseInfo Remote::lease(uint8_t op, uint16_t secs) {
    const uint32_t now = systick::millis();
    if (op == 1) lease_.set_length(now, secs);
    return lease_.info(now);
}

void Remote::lease_tick() {
    const uint32_t now = systick::millis();
    const auto vbus = power::vbus_fast_mv();
    const pd::SinkStatus &sk = fusb302::sink_status();
    // Nothing holds or negotiates above 5 V and VBUS reads 5 V: the lease may settle on its own (lease::safe_5v).
    lease::SafeFacts f;
    f.fc_idle = fctrig::status().state == fc::State::Idle && !fctrig::scan_running() && !fctrig::svooc_running();
    f.vbus_known = vbus.has_value();
    f.vbus_mv = vbus ? *vbus : 0;
    f.sink_idle = sk.state == pd::SinkState::Idle;
    f.sink_ready = sk.state == pd::SinkState::Ready;
    f.held = sk.held;
    f.verifying = sk.verifying;
    f.contract_mv = sk.mv;
    // a supply at 5 V is still the host's, and so is a level that waits for its list
    const bool safe_5v = lease::safe_5v(f) && !guard::hw::service().supply().on() && !ui_.asked().pending();
    switch (lease_.tick(now, usb::configured(), safe_5v, ui_.run_busy())) {   // a charger test or a PD Stress run
    case lease::Event::None: break;
    case lease::Event::Expired: K2LOG("[RMT] lease expired: stop\n"); guard::hw::service().supply_off(guard::End::HostGone); stop(); break;
    case lease::Event::HostGone: K2LOG("[RMT] host gone: stop\n"); guard::hw::service().supply_off(guard::End::HostGone); stop(); break;
    }
}

// The one-call stop (k2/core/stop.hpp): the HID `stop` command, the lease expiry and the CDC shell `stop` all land here.
remote::StopInfo Remote::stop() {
    struct RealEnv {
        Remote &r;
        bool test_active() { return r.ui_.run_busy() || r.ui_.twin_live_busy(); }   // a twin live proof and a PD Stress run are tests here
        bool fc_active() { return fctrig::status().state != fc::State::Idle || fctrig::scan_running() || fctrig::svooc_running(); }
        bool pd_held() { return pd::user_hold(fusb302::sink_status()); }   // the driver's own 5 V answer is nobody's trigger
        bool spoof_active() { return emk_spoof::active(); }
        void cancel_test() { r.ui_.cancel_runs(); }
        void stop_fc() { r.ui_.stop_fc(systick::millis()); }
        void release_pd() { r.ui_.trigger_release(systick::millis()); }
        void disarm_spoof() { emk_spoof::disarm(); r.spoof_seq_ = 0; }
        int32_t vbus_mv() { return power::vbus_fast_mv().value_or(-1); }
        bool fc_release_busy() { return r.ui_.fc_release().busy(); }
    } env{*this};
    lease_.clear();   // a stop by the host (or the shell) ends the lease; an expiry has already ended it with its own reason
    ui_.asked().drop();
    guard::hw::service().stop();   // the bench supply: its cut starts at the next pass, the release goes out here
    const remote::StopInfo info = k2::stop::stop_all(env);
    port_cable::clear();
    K2LOG("[RMT] stop active=%d vbus=%d fc_rel=%d\n", static_cast<int>(info.active), static_cast<int>(info.vbus_mv),
          info.fc_release_busy ? 1 : 0);
    return info;
}

remote::PdOpResult Remote::pd_hard_reset(uint8_t flags) {
    // Lab-only inline Hard Reset (`pd reset --inline --confirm`, ROADMAP 2026-11-10 connection-matrix P4): by
    // default a reset is refused while a live sink is attached (it would cut that sink's supply); the lab flags
    // lift exactly that refusal, gated by pd::lab_reset_verdict - refused while a charger test runs, and both
    // flags are required. The shell / UI paths call this with flags 0 and keep today's behaviour.
    const pd::LabResetFacts facts{ui_.charger_test_busy(), ui_.link().inline_mode(),
                                  fusb302::trigger_refusal() != pd::TriggerRefusal::None};
    const bool flag_inline = (flags & remote::kPdFlagResetInline) != 0;
    const bool flag_confirm = (flags & remote::kPdFlagConfirm) != 0;
    switch (pd::lab_reset_verdict(facts, flag_inline, flag_confirm)) {
        case pd::LabResetVerdict::RefusedBusy:
            K2LOG("[RMT] pd reset refused: charger test running\n");
            return {remote::Status::Busy, 0};
        case pd::LabResetVerdict::NeedConfirm:
            return {remote::Status::NeedConfirm, 0};
        case pd::LabResetVerdict::RefusedInline:
            return pd_result(pd::Err::Inline);   // never reset a live sink's supply
        case pd::LabResetVerdict::Allowed: break;
    }
    if (flag_inline) K2LOG("[RMT] pd hard reset lab inline flags=0x%02X\n", static_cast<unsigned>(flags));   // the lab op, logged
    else K2LOG("[RMT] pd hard reset\n");
    // The driver has its own inline guard: only the verdict's lab override lifts it (both flags, checked above).
    if (!ui_.trigger_hard_reset(systick::millis(), flag_inline && flag_confirm)) return pd_result(pd::Err::Inline);
    lease_.clear();   // a Hard Reset returns the source to 5 V
    return {};
}

remote::HandbackResult Remote::pd_handback(uint8_t flags) {
    // Lab hand-back (ROADMAP 2026-11-10 "An inline latch leaves the far sink on Type-C current"): the same sequence the
    // inline latch arms on its own (k2/core/handback.hpp) - wait for /rd.rec to be gone, drop the Rd, one Hard Reset -
    // armed early here when the decision allows it; after the automatic one it refuses "already handed back". The
    // refusal reason goes on the wire (the verdict byte) and in the log. `pd reset --inline --confirm` stays the raw reset.
    const bool confirm = (flags & remote::kPdFlagConfirm) != 0;
    const pd::SinkStatus& sk = fusb302::sink_status();
    const pd::HandbackFacts facts{ui_.charger_test_busy(), ui_.link().inline_mode(),
                                  sk.state == pd::SinkState::Ready || sk.held || handback::contract_at_latch(),   // the K2's own contract (the latch drops the sink state)
                                  fusb302::far_sink_seen(), handback::done()};
    const pd::HandbackVerdict v = pd::handback_verdict(facts, confirm);
    K2LOG("[LINK] handback verdict=%s (busy=%d inline=%d contract=%d far_req=%d done=%d confirm=%d)\n",
          pd::handback_verdict_name(v), int(facts.charger_test_busy), int(facts.inline_mode), int(facts.contract_owned),
          int(facts.far_request_seen), int(facts.handback_done), int(confirm));
    if (v != pd::HandbackVerdict::Allowed) return {remote::Status::Ok, uint8_t(v)};   // the verdict is the refusal reason
    handback::arm(systick::millis());   // the sequence runs from the main loop (the follower needs it to scrub /rd.rec)
    return {remote::Status::Ok, uint8_t(v)};
}

// A saved clone for the port's cable, read here and not kept: its Entry and Quirks stay out of the attach's frames. With
// `at_ms` it goes on the detached port, else it is only checked.
[[gnu::noinline]] static bool saved_cable(uint16_t seq, const uint32_t *at_ms) {
    emlib::Entry ent;
    emk_quirk::Quirks quirks;
    if (!storage::lib_get(seq, ent, quirks)) return false;
    return at_ms ? port_cable::change_saved(seq, ent.rec, quirks, *at_ms) : emk_spoof::usable(ent.rec, quirks);
}

// The port's cable (core/port_cable.hpp): refused before anything changes. Another cable is a detach, the detach gap, then
// the attach (port_cable::poll), all from this one command; with no byte the port keeps what it has.
[[gnu::noinline]] pd::Err Remote::pd_attach_cable(port_cable::Want cable, bool& changed) {
    if (cable.cable == port_cable::kKeep) return pd::Err::Ok;
    if (const pd::Err e = port_cable::check(cable.cable); e != pd::Err::Ok) return e;
    if (!port_cable::differs(cable)) return pd::Err::Ok;
    switch (static_cast<pd::CmdDetach>(pd_detach().result)) {
        case pd::CmdDetach::Done: case pd::CmdDetach::Already: break;
        case pd::CmdDetach::Inline: return pd::Err::Inline;
        case pd::CmdDetach::Busy: return pd::Err::Busy;
        case pd::CmdDetach::SelfPowered: return pd::Err::SelfPowered;
        case pd::CmdDetach::Pinned: return pd::Err::PinnedRd;
    }
    const uint32_t at = fusb302::cmd_detached_ms() + pd::kRdHoldMs;
    changed = cable.cable == port_cable::kSaved ? saved_cable(cable.seq, &at) : port_cable::change(cable.cable, at);
    return changed ? pd::Err::Ok : pd::Err::Inline;
}

// The request half of `pd attach`, on the list that is there.
remote::PdOpResult Remote::attach_select(uint16_t target_mv, uint16_t target_ma, bool confirm, bool own, bool& raised) {
    const pd::SourceCaps& caps = pd::active_caps();
    const std::int32_t cap_mv = power::max_request_mv();
    // A level somebody named is asked as named or refused, 5 V held either way; the bench supply takes the nearest offer.
    const pd::AttachPick p = own ? pd::AttachPick{pd::pick_attach_pdo(caps, target_mv, target_ma, cap_mv)}
                                 : pd::attach_request(caps, target_mv, target_ma, cap_mv);
    const pd::Choice c = p.c;
    if (c.pos == 0) {
        K2LOG("[RMT] pd attach: no suitable PDO for %d mV\n", static_cast<int>(target_mv));
        return {};
    }
    const uint16_t chosen_mv = c.mv != 0 ? c.mv : caps.pdos[c.pos - 1].max_mv;
    if (chosen_mv > pd::kAttachDefaultMv && !confirm) {
        K2LOG("[RMT] pd attach refused: confirm needed (chosen pos=%d %d mV)\n", static_cast<int>(c.pos), static_cast<int>(chosen_mv));
        return {remote::Status::NeedConfirm};
    }
    const pd::Err e = own ? fusb302::sink_request(c, confirm) : ui_.send_request(c, confirm);   // the guard follows its own level
    if (e != pd::Err::Ok) K2LOG("[RMT] pd attach: sink_request err=%s\n", pd::err_name(e));
    if (!own) ui_.asked().any_offer(target_mv, target_ma);   // a level that waits for our own Request is of any list
    raised = e == pd::Err::Ok && chosen_mv > pd::kAttachDefaultMv;
    if (p.refused) {
        ui_.asked().not_offered(target_mv, target_ma, p.top_ma);
        ui_.log_not_offered();
        return {};
    }
    if (own || e == pd::Err::Ok) return {};   // the guard judges its own level itself
    ui_.asked().refuse(pd::SinkResult::Aborted);   // the Trigger page says so; the reply names the reason
    return refusal(e);
}

remote::PdAttachResult Remote::pd_attach(uint16_t target_mv, uint16_t target_ma, bool confirm, port_cable::Want cable, bool own) {
    // The verdict runs before anything touches the link: a refused attach puts no Rd on CC and sends nothing.
    // No target = 5 V; above 5 V needs the confirm flag exactly like `pd request`; inline (a sink behind the K2,
    // a sink Rd or a foreign Request on the wire) and busy (a charger test or an FC release owns the ports) are
    // outright refusals, never a re-attach under a live link.
    target_mv = pd::attach_target_mv(target_mv);
    const pd::AttachFacts facts{ui_.ports_busy(), ui_.link().inline_mode() || fusb302::inline_mode(),
                                fusb302::trigger_refusal() != pd::TriggerRefusal::None};
    // A tripped fuse holds the output off, a running bench supply owns it.
    if (guard::hw::service().latched() || (!own && guard::hw::service().holds())) {
        K2LOG("[GUARD] PD request refused: supply on or fuse tripped\n");
        return {remote::Status::Busy, static_cast<uint8_t>(pd::Err::Busy), {}};
    }
    const pd::AttachVerdict v = pd::attach_verdict(facts, target_mv, confirm);
    if (v != pd::AttachVerdict::Allowed) {
        K2LOG("[RMT] pd attach refused: %s (target_mv=%d busy=%d inline=%d trigger=%d confirm=%d)\n",
              v == pd::AttachVerdict::RefusedBusy ? K2_P("ports busy") : v == pd::AttachVerdict::RefusedInline ? K2_P("inline")
              : K2_P("confirm needed"), static_cast<int>(target_mv), int(facts.ports_busy), int(facts.inline_mode),
              int(facts.trigger_refusal), int(confirm));
        if (v == pd::AttachVerdict::NeedConfirm) return {remote::Status::NeedConfirm, 0, {}};
        const remote::PdOpResult r = pd_result(v == pd::AttachVerdict::RefusedBusy ? pd::Err::Busy : pd::Err::Inline);
        return {r.status, r.err, {}};
    }

    // BadArg with no pd::Err: the id names no cable that can be presented.
    if (cable.cable == port_cable::kSaved && !saved_cable(cable.seq, nullptr)) {
        K2LOG("[RMT] pd attach refused: no saved cable %u\n", static_cast<unsigned>(cable.seq));
        return {remote::Status::BadArg, 0, {}};
    }

    ui_.asked().drop();   // a new attach replaces the level an older one kept
    bool changed = false;
    if (const pd::Err e = pd_attach_cable(cable, changed); e != pd::Err::Ok) {
        K2LOG("[RMT] pd attach refused: cable %u: %s\n", static_cast<unsigned>(cable.cable), pd::err_name(e));
        return {e == pd::Err::Inline ? remote::Status::BadArg : remote::Status::Busy, static_cast<uint8_t>(e), {}};
    }
    port_cable::poll(systick::millis(), false);   // a change whose gap has already passed attaches now
    // The request ceiling of this unit (36 V INA226, 48 V INA228/237), not the chip's absolute rating (85 V: it wraps in 16 bits).
    const std::int32_t cap_mv = power::max_request_mv();
    if (own) target_mv = pd::clamp_attach_target(target_mv, cap_mv);   // a named level above the ceiling is refused, not lowered
    // With no list yet the level is kept and asked when it is in (never for the guard: its supply asks by itself). "raised"
    // arms the host's lease at once, so a host that goes away takes the level with it.
    const auto keep = [&] { return !own && ui_.asked().arm(target_mv, target_ma, systick::millis(), fusb302::caps_count()); };
    // A change's attach is port_cable's: the Rd only, never a Request on the list still in memory from before it.
    if (changed || port_cable::pending()) {
        const bool kept = keep() && target_mv > pd::kAttachDefaultMv;
        return {remote::Status::Ok, 0, pd_trigger(), kept};
    }
    if (fusb302::cmd_detached() && !port_cable::present())
        return {remote::Status::Busy, static_cast<uint8_t>(pd::Err::Busy), {}};

    K2LOG("[RMT] pd attach target_mv=%d target_ma=%d\n", static_cast<int>(target_mv), static_cast<int>(target_ma));

    const pd::SourceCaps& caps = pd::active_caps();

    bool raised = false;
    // After `pd detach` any list still in memory is an old one: start at the Rd. With the Rd gone after an unused contract the list
    // still says which charger is asked: attach_select() keeps the level for its next list. A list that lacks the level does not
    // refuse from there, the next one does; the guard's own ask does not wait.
    if (fusb302::cmd_detached() || (fusb302::list_left() && (own || !pd::pick_exact_pdo(caps, target_mv, target_ma, cap_mv).pos)) ||
        pd::attach_step(caps.valid, caps.num_pdos) == pd::AttachStep::PresentRd) {
        ui_.present_for_list();
        K2LOG("[RMT] pd attach: presented Rd, waiting for caps\n");
        raised = keep() && target_mv > pd::kAttachDefaultMv;
    } else if (const remote::PdOpResult r = attach_select(target_mv, target_ma, confirm, own, raised); r.status != remote::Status::Ok) {
        return {r.status, r.err, {}, false, r.why};
    }
    return {remote::Status::Ok, 0, pd_trigger(), raised};
}

remote::PdTriggerSnapshot Remote::pd_trigger() {
    const pd::SinkStatus &s = fusb302::sink_status();
    remote::PdTriggerSnapshot t;
    t.state = static_cast<uint8_t>(s.state);
    t.result = static_cast<uint8_t>(s.result);
    // A level on its way, or lost: never the "ready, ok" of the 5 V contract the attach itself makes.
    const attach_wait::Wait &asked = ui_.asked();
    if (asked.pending()) {
        t.state = static_cast<uint8_t>(pd::SinkState::Requesting);
        t.result = 0;
    } else if (asked.why() != pd::SinkResult::None) t.result = static_cast<uint8_t>(asked.why());
    if (asked.why() == pd::SinkResult::NotOffered) {
        t.asked_mv = asked.mv();
        t.asked_ma = asked.ma();
        t.offered_ma = asked.top_ma();
    }
    t.held = s.held;
    t.auto_hold = s.auto_hold;
    t.epr = s.epr_mode;
    t.pos = s.pos;
    t.mv = s.mv;
    t.ma = s.ma;
    t.hard_resets = s.hard_resets;
    t.source_hard_resets = s.source_hard_resets;
    t.pin = fusb302::pin_rd();   // a leftover Rd pin (pd-reread --pin) shows here until it clears
    const fusb302::LineTrial lt = fusb302::line_trial();
    t.trial_line = lt.line;      // the line under trial while the direct-plug schedule is live, else 0
    t.trial_moves = lt.moves;
    t.cut_line = lt.cut;         // pattern vbus-cut-rp-stays: the line our Rd is held on after the source cut VBUS
    t.detached = fusb302::cmd_detached();
    t.cable = port_cable::shown();
    t.cable_seq = port_cable::saved_seq();
    t.cable_asked = fusb302::cable_asked();
    const pd::Contract &c = fusb302::contract();
    if (fusb302::inline_mode() && c.valid) {   // inline: the live contract is the sniffed one, not our own sink's
        t.obs_flags = static_cast<uint8_t>(1u | (c.ready ? 2u : 0u));
        t.obs_pos = c.pos;
        t.obs_mv = c.mv;
        t.obs_ma = c.op_ma;
    }
    t.con_valid = c.valid;
    t.con_mv = c.mv;
    t.con_ma = c.op_ma;
    return t;
}

remote::MatchSnapshot Remote::match_info() {
    const MatchResult r = match_live(ui_.link());
    remote::MatchSnapshot m;
    m.caps_seen = r.caps_seen; m.request_seen = r.request_seen; m.sink_ok = r.sink_ok;
    m.flags = static_cast<uint8_t>(r.flags); m.verdict = static_cast<uint8_t>(r.verdict);
    m.want_pos = static_cast<uint8_t>(r.want_pos);
    m.want_mv = static_cast<uint16_t>(r.want_mv); m.want_ma = static_cast<uint16_t>(r.want_ma);
    m.need_ma = static_cast<uint16_t>(r.need_ma); m.have_ma = static_cast<uint16_t>(r.have_ma);
    m.src_max_mv = static_cast<uint16_t>(r.src_max_mv);
    m.src_max_w = static_cast<uint16_t>(std::min<uint32_t>(round::mw_to_w(r.src_max_mw), 0xFFFF));
    m.rows = static_cast<uint8_t>(std::min<int>(r.rows, remote::kMatchMaxRows));
    for (size_t i = 0; i < m.rows; i++) m.row[i] = static_cast<uint8_t>(r.row[i]);
    return m;
}

remote::UsbLinkSnapshot Remote::usb_link() {
    const auto a = adc::read();
    const usblink::Link l = fusb302::usb_link(a ? a->dp_mv : -1, a ? a->dm_mv : -1);
    remote::UsbLinkSnapshot s;
    s.family = static_cast<uint8_t>(l.family); s.tbt = static_cast<uint8_t>(l.tbt);
    s.conf = static_cast<uint8_t>(l.conf); s.source = static_cast<uint8_t>(l.source);
    s.flags = static_cast<uint8_t>((l.cable_limited ? 1 : 0) | (l.dp_4lane ? 2 : 0) | (l.billboard ? 4 : 0) | (l.dp ? 8 : 0));
    s.mbps = l.mbps;
    s.text_len = static_cast<uint8_t>(usblink::format(l, s.text));
    s.tbt_seen = static_cast<uint8_t>(l.tbt_seen); s.dp_seen = static_cast<uint8_t>(l.dp_seen); s.cable = l.cable;
    s.adv = static_cast<uint8_t>((l.tbt_adv ? 1 : 0) | (l.dp_adv ? 2 : 0));
    s.tbt_mode = l.tbt_mode; s.dp_mode = l.dp_mode; s.cable_tbt = l.cable_tbt; s.ufp_vdo = l.ufp_vdo; s.dfp_vdo = l.dfp_vdo;
    return s;
}

remote::MemorySnapshot Remote::memory() { return memstat::snapshot(); }

void Remote::request_seen(bool state_changing) { idle_hw::request(state_changing, systick::millis()); }

void Remote::shell_control_seen() { ui_.shell_control(systick::millis()); }

remote::PowerSnapshot Remote::power() {
    const idle_hw::Status st = idle_hw::status();
    remote::PowerSnapshot s;
    s.state = static_cast<uint8_t>(st.state);
    s.force = static_cast<uint8_t>(st.force);
    s.bright_now = st.brightness_now;
    s.bright = st.cfg.brightness;
    s.dim_bright = st.cfg.dim_brightness;
    s.dim_after_s = st.cfg.dim_after_s;
    s.off_after_s = st.cfg.off_after_s;
    s.hclk_div = st.hclk_div;
    s.force_div = st.force_div;
    s.blocked = st.blocked;
    s.panel = st.panel;
    s.wake_remote = st.cfg.wake_on_remote ? 1 : 0;
    s.idle_s = st.idle_s;
    s.clock_src = std::uint8_t(crm::clock_src());
    s.hext_wait = crm::hext_wait();
    return s;
}

void Remote::power_set(const remote::PowerSet& s) {
    idle::Config c = idle_hw::config();
    if (s.mask & remote::kPowerBright) c.brightness = s.bright;
    if (s.mask & remote::kPowerDimBright) c.dim_brightness = s.dim_bright;
    if (s.mask & remote::kPowerDimAfter) c.dim_after_s = s.dim_after_s;
    if (s.mask & remote::kPowerOffAfter) c.off_after_s = s.off_after_s;
    if (s.mask & remote::kPowerWake) c.wake_on_remote = s.wake_remote != 0;
    if (s.mask & (remote::kPowerBright | remote::kPowerDimBright | remote::kPowerDimAfter | remote::kPowerOffAfter | remote::kPowerWake))
        idle_hw::set_config(c);
    if (s.mask & remote::kPowerForce) idle_hw::force(static_cast<idle::Force>(s.force));
    if (s.mask & remote::kPowerForceDiv) idle_hw::force_div(s.force_div);
    K2LOG("[RMT] power mask=%d\n", static_cast<int>(s.mask));
}

remote::Status Remote::set_page(uint8_t page) {
    idle_hw::page_opens(systick::millis());
    if (!ui_.goto_page(page, systick::millis())) return remote::Status::BadArg;
    K2LOG("[RMT] page=%d\n", static_cast<int>(page));
    return remote::Status::Ok;
}

void Remote::reboot() {
    K2LOG("[RMT] reboot requested\n");
    reboot_pending_ = true;
}

void Remote::debug_fault(uint8_t kind) {
    K2LOG("[RMT] DEBUG_FAULT kind=%d\n", kind);
    fault_kind_ = kind;
    fault_pending_ = true;
}

void Remote::dfu_enter(uint8_t reset_mode) {
    K2LOG("[RMT] DFU_ENTER confirmed, reset=%s\n", reset_mode == 1 ? "iwdg" : "sys");
    dfu_mode_ = reset_mode;
    dfu_pending_ = true;
}

namespace {

// The real wipe environment: the one littlefs volume, memory-mapped reads (ownership proof of the legacy
// pages), the guarded store erase, memory-mapped blank check, this firmware's backup registers.
struct WipeEnv {
    void unmount() { fs::instance().unmount(); }
    uint16_t read16(uint32_t addr) const { return *reinterpret_cast<const volatile uint16_t *>(addr); }
    flash::Status erase(uint32_t addr) { return flash::store_erase(addr); }
    bool blank(uint32_t addr) {
        const uint8_t *p = flash::store_view(addr);
        if (!p) return false;
        for (uint32_t i = 0; i < flash::kSectorSize; i++)
            if (p[i] != 0xFF) return false;
        return true;
    }
    void clear_backup() { session::wipe(); pinmark::write(0); }   // the pin mark too: the next boot must not inherit an Rd
};

}  // namespace

remote::FactoryWipeInfo Remote::factory_wipe(uint8_t reset_mode) {
    if (ui_.charger_test_busy()) K2LOG("[WIPE] note: a charger test was running\n");
    K2LOG("[WIPE] factory wipe: %u sectors, reset=%s\n",
          static_cast<unsigned>(factory_wipe::kFsSectors), reset_mode == 1 ? "iwdg" : "sys");
    WipeEnv env;
    const factory_wipe::Result r = factory_wipe::run(env);
    remote::FactoryWipeInfo i;
    i.err = static_cast<uint8_t>(r.err);
    i.sectors = r.sectors; i.erased = r.erased; i.verified = r.verified; i.failed = r.failed;
    i.first_fail = r.first_fail; i.status = static_cast<uint8_t>(r.status);
    if (r.err == factory_wipe::Err::Ok) {
        K2LOG("[WIPE] done: %u erased, %u verified blank; DFU follows\n", static_cast<unsigned>(r.erased),
              static_cast<unsigned>(r.verified));
        dfu_mode_ = reset_mode;
        dfu_pending_ = true;                  // the response goes out first, then main enters DFU
    } else {
        K2LOG("[WIPE] FAILED err=%u erased=%u verified=%u failed=%u first=%08X status=%u; staying in the app\n",
              static_cast<unsigned>(r.err), static_cast<unsigned>(r.erased), static_cast<unsigned>(r.verified),
              static_cast<unsigned>(r.failed), static_cast<unsigned>(r.first_fail), static_cast<unsigned>(r.status));
    }
    return i;
}

void Remote::flash_read(uint32_t addr, std::span<uint8_t> out) {
    const volatile uint8_t *src = reinterpret_cast<const volatile uint8_t *>(addr);
    for (size_t i = 0; i < out.size(); i++) out[i] = src[i];
}

namespace {
char g_boot_text[bootinfo::kQrMax + 1];   // the K2B1 line a BOOT_INFO read-through holds (rendered at offset 0)
uint16_t g_boot_text_len = 0;
}

uint16_t Remote::boot_text(bool refresh) {
    if (refresh) {
        bootinfo::Snapshot snap;                // ~0.5 KB, one frame
        bootinfo::collect(snap);
        g_boot_text_len = uint16_t(bootinfo::format(snap, g_boot_text));
    }
    return g_boot_text_len;
}

void Remote::boot_text_read(uint16_t off, std::span<uint8_t> out) {
    for (size_t i = 0; i < out.size() && off + i < g_boot_text_len; i++) out[i] = uint8_t(g_boot_text[off + i]);
}

uint16_t Remote::boot_sample_count() { return uint16_t(boottrace::sample_count()); }

bootinfo::PowerSample Remote::boot_sample(uint16_t i) {
    const boottrace::Sample s = boottrace::sample_at(i);
    return {uint16_t(i * boottrace::kPeriodMs), s.vbus_mv, s.cc1_mv, s.cc2_mv, s.aux_mv, s.plus};
}

bool Remote::debug_busy_refuse() const {
    if (!ui_.charger_test_busy()) return false;
    K2LOG("[TEST] debug refused: test running\n");
    return true;
}

remote::Status Remote::debug_fake_pdos(uint8_t n) {
    if (debug_busy_refuse()) return remote::Status::Busy;
    ui_.debug_fake_pdos(n, systick::millis());
    K2LOG("[RMT] debug fake pdos=%d\n", static_cast<int>(n));
    return remote::Status::Ok;
}

// Only into a running charger test: its next VBUS sample reads 0 mV once (the soak's "pd row lost" path on demand).
remote::Status Remote::debug_vbus_glitch() {
    if (!ui_.charger_test_busy()) return remote::Status::Busy;
    ChargerTestSession::debug_vbus_glitch();
    return remote::Status::Ok;
}

// The "K2 is hot" warning's input only: the measured temperature the log and GET_STATE report stays the sensor's.
remote::Status Remote::debug_mcu_temp(std::int16_t deci_c) {
    mcuheat::monitor.inject(deci_c);
    if (deci_c == mcuheat::kNoInject) K2LOG("[HEAT] lab reading off\n");
    else K2LOG("[HEAT] lab reading %d dC\n", int(deci_c));
    return remote::Status::Ok;
}

remote::Status Remote::debug_link(bool attached) {
    if (debug_busy_refuse()) return remote::Status::Busy;
    ui_.debug_link(attached, systick::millis());
    return remote::Status::Ok;
}

remote::Status Remote::debug_pd_msg(uint8_t sop, uint16_t header, std::span<const uint8_t> payload) {
    if (debug_busy_refuse()) return remote::Status::Busy;
    fusb302::feed(sop, header, payload);
    K2LOG("[RMT] debug pd-msg sop=%d header=0x%04X objects=%d\n", sop, header, int((header >> 12) & 7));
    return remote::Status::Ok;
}

remote::Status Remote::debug_cc_matrix(uint8_t v, uint16_t modes) {
    if (debug_busy_refuse()) return remote::Status::Busy;
    if (v > 7) return remote::Status::BadArg;
    fusb302::debug_cc_matrix(v, modes);
    K2LOG("[RMT] debug cc-matrix levels=%u modes=%03x\n", v, modes);
    return remote::Status::Ok;
}

// VBUS for the CC probe: a direct power-monitor read (a fresh value about every 4.5 ms), because the main loop that
// feeds vbus_fast_mv() is blocked while the probe holds. -1 while the monitor is offline.
static std::int32_t cc_probe_vbus_mv() {
    const auto m = power::sample_now();
    return m ? m->vbus_mv : -1;
}

#if K2_DIAG_CMDS
// The dispatcher drops a command its backend lacks, so a changed signature would read as UnknownCmd: hold them here.
static_assert(requires(Remote &r, const ccprobe::Args &a, ccprobe::Result &out) {
    { r.debug_cc_probe(a, out) } -> std::same_as<remote::Status>;
    { r.debug_flash(uint8_t{}, uint8_t{}) } -> std::same_as<remote::FlashSnapshot>;
});

remote::Status Remote::debug_cc_probe(const ccprobe::Args &a, ccprobe::Result &out) {
    if (debug_busy_refuse()) return remote::Status::Busy;
    K2LOG("[CCPROBE] start sw0=%02X pc=%u ms=%u modes=%X\n", a.sw0, a.pc, a.ms, a.modes);
    const ccprobe::Refusal why = fusb302::cc_probe(a, cc_probe_vbus_mv, out);
    if (why != ccprobe::Refusal::None) {
        // 1 attached, 2 contract, 3 Rd presented, 4 an engine or the VCONN experiment running, 5 VBUS unknown, 6 VBUS up, 7 chip bus
        K2LOG("[CCPROBE] refused reason=%u (not passive)\n", unsigned(why));
        return remote::Status::Busy;
    }
    K2LOG("[CCPROBE] done n=%u flags=%u (1 aborted by VBUS, 2 restored) snapshot sw0=%02X sw1=%02X pc=%u modes=%03X\n",
          out.n, out.flags, out.sw0, out.sw1, out.pc, out.modes);
    for (unsigned i = 0; i < out.n; i++) {
        const ccprobe::Sample &s = out.s[i];
        K2LOG("[CCPROBE] #%u t=%uus cc1=%u cc2=%u vbus=%u st0=%02X/%02X\n", i, unsigned(s.t_us), s.cc1_raw, s.cc2_raw,
              s.vbus_mv, s.st0_cc1, s.st0_cc2);
    }
    return remote::Status::Ok;
}
#endif   // K2_DIAG_CMDS

// The silent-cable-chip probe (docs/hardware/PORTS.md, k2/pd/ra_probe.hpp). Raw samples only; the verdict is the classifier's.
remote::Status Remote::ra_probe(const raprobe::Args &a, raprobe::Result &out) {
    if (debug_busy_refuse()) {
        out.refusal = static_cast<uint8_t>(raprobe::Refusal::Running);
        return remote::Status::Busy;
    }
    K2LOG("[RAPROBE] start vconn_pc=%u\n", a.vconn_pc);
    const raprobe::Refusal why = fusb302::ra_probe(a, cc_probe_vbus_mv, out);
    // 1 inline, 2 contract, 3 Rd, 4 Ra mode, 5 an engine or the VCONN experiment running, 6 VBUS unknown, 7 VBUS up, 8 chip bus, 9 a source level on CC
    if (why != raprobe::Refusal::None) K2LOG("[RAPROBE] refused reason=%u n=%u\n", unsigned(why), out.n);
    else K2LOG("[RAPROBE] done n=%u flags=%u (1 aborted by VBUS, 2 restored) snapshot sw0=%02X sw1=%02X pc=%u vconn_pc=%u vbus_max=%u\n",
               out.n, out.flags, out.sw0, out.sw1, out.pc, out.vconn_pc, out.vbus_max_mv);
    for (unsigned i = 0; i < out.n && i < out.s.size(); i++) K2LOG("[RAPROBE] #%u cc1=%u cc2=%u\n", i, out.s[i].cc1_raw, out.s[i].cc2_raw);
    return why == raprobe::Refusal::None ? remote::Status::Ok : remote::Status::Busy;
}

#if K2_EEPROM_READ
// The read-only 24Cxx lab dump (k2/drivers/eeprom.hpp). A bus transaction of a few ms on the main loop; refused (Busy) while a
// charger test owns the port, like the other lab probes.
eeprom::Err Remote::eeprom_probe(uint8_t bus, eeprom::Probe &out) {
    if (ui_.charger_test_busy()) return eeprom::Err::Busy;
    return eeprom::probe(bus, out);
}

eeprom::Err Remote::eeprom_read(uint8_t bus, const eeprom::Addr &a, std::span<uint8_t> out) {
    if (ui_.charger_test_busy()) return eeprom::Err::Busy;
    return eeprom::read(bus, a, out);
}
#endif

#if K2_EEPROM_WRITE
// The backup restore's page write (k2/drivers/eeprom_calc.hpp: page_put with an expectation). The write cycle wait keeps the
// FUSB302 serviced.
eeprom::PageResult Remote::eeprom_page_cas(uint16_t off, const eeprom::Page &expected, const eeprom::Page &next) {
    if (ui_.charger_test_busy()) {
        eeprom::PageResult r;
        r.err = eeprom::PageErr::Busy;
        return r;
    }
    const eeprom::PageResult r = eeprom::page_cas(off, expected, next, [] { fusb302::service(); });
    K2LOG("[EEPROM] page %03x err %u\n", static_cast<unsigned>(off), static_cast<unsigned>(r.err));
    return r;
}
#endif

#if K2_EEPROM_CAL_CLEAR
// The calibration repair (k2/drivers/eeprom_calc.hpp: cal_clear). The write cycle wait keeps the FUSB302 serviced.
eeprom::CalResult Remote::eeprom_cal_clear(std::span<const uint8_t, eeprom::kCalLen> expected) {
    if (ui_.charger_test_busy()) {
        eeprom::CalResult r;
        r.err = eeprom::CalErr::Busy;
        return r;
    }
    const eeprom::CalResult r = eeprom::cal_clear_ina(expected, [] { fusb302::service(); });
    K2LOG("[EEPROM] cal-clear err %u\n", static_cast<unsigned>(r.err));
    return r;
}
#endif

// Copy members first..last of a driver struct into the same run of a reply struct as one block: the run must have the same
// length and its last member the same place in both, which the asserts hold (members between them share names and types).
#define K2_COPY_RUN(dst, d_first, d_last, src, s_first, s_last)                                                          \
    do {                                                                                                                 \
        using D_ = std::remove_cvref_t<decltype(dst)>;                                                                   \
        using S_ = std::remove_cvref_t<decltype(src)>;                                                                   \
        constexpr size_t n_ = offsetof(D_, d_last) + sizeof(D_::d_last) - offsetof(D_, d_first);                         \
        static_assert(n_ == offsetof(S_, s_last) + sizeof(S_::s_last) - offsetof(S_, s_first));                          \
        __builtin_memcpy(reinterpret_cast<uint8_t*>(&(dst)) + offsetof(D_, d_first),                                     \
                         reinterpret_cast<const uint8_t*>(&(src)) + offsetof(S_, s_first), n_);                          \
    } while (0)

bool Remote::fc_ports_busy() { return ui_.ports_busy() || fctrig::status().state != fc::State::Idle; }

remote::VconnSnapshot Remote::debug_vconn(uint8_t op) {
    remote::VconnSnapshot s;
    s.ok = 1;
    if (debug_busy_refuse()) { s.ok = 0; }
    else if (op == 1) s.ok = fusb302::vconn_request() ? 1 : 0;
    else if (op == 2) fusb302::vconn_off();
    else if (op == 3) s.ok = fusb302::vconn_roundtrip() ? 1 : 0;
    else if (op == 4) s.ok = fusb302::data_reset() ? 1 : 0;
    const fusb302::VconnInfo v = fusb302::vconn_info();
    K2_COPY_RUN(s, state, active_cc, v, state, active_cc);
    K2_COPY_RUN(s, cc1_mv, cc2_mv, v, cc1_mv, cc2_mv);
    K2LOG("[RMT] debug vconn op=%u ok=%u state=%u\n", op, s.ok, s.state);
    return s;
}

remote::EprInfoSnapshot Remote::debug_epr_info(uint8_t op) {
    remote::EprInfoSnapshot s;
    s.ok = 1;
    if (debug_busy_refuse()) { s.ok = 0; }
    else if (op != 0) s.err = static_cast<uint8_t>(fusb302::epr_info_request(op == 2));
    s.state = static_cast<uint8_t>(fusb302::sink_status().epr_info);
    const pd::SourceCaps &list = fusb302::epr_info_list();
    if (s.state == static_cast<uint8_t>(pd::EprInfo::Got) && list.valid && !held::epr_raw().empty()) {   // empty: read beside other offers
        s.num_pdos = list.num_pdos;
        for (size_t k = 0; k < s.pdos.size() && k < list.num_pdos; k++) s.pdos[k] = list.pdos[k].raw;
    } else {
        // a run's re-attach clears the live list; serve the one the Offers page still shows, marked held
        s.num_pdos = static_cast<uint8_t>(held::held_epr(s.pdos));
        s.held = s.num_pdos ? 1 : 0;
    }
    K2LOG("[RMT] debug epr-info op=%u ok=%u err=%u state=%u pdos=%u\n", op, s.ok, s.err, s.state, s.num_pdos);
    return s;
}

remote::LcdSnapshot Remote::debug_lcd() {
    const lcd::DmaInfo d = lcd::dma_info();
    remote::LcdSnapshot s;
    s.flags = static_cast<uint8_t>((d.enabled ? 1 : 0) | (d.ok ? 2 : 0));
    s.transfers = d.transfers;
    s.stalls = d.stalls;
    const paint::Reading t = paint::meter.total();
    s.paint_px = t.px;
    s.paint_ms = t.paint_ms;
    s.fs_ms = t.fs_ms;
    s.spi_div = static_cast<uint8_t>(lcd::spi_div());
    s.blocked_ms = static_cast<uint16_t>(std::min<uint32_t>(gap::blocked.run_peak(systick::millis()), 0xFFFFu));
    const flash::Stats fl = flash::stats();
    K2_COPY_RUN(s, erases, prog_words, fl, erases, prog_words);
    s.bank = flash::store_bank();
    s.irq_wait = flash::irq_wait();
    K2LOG("[RMT] debug lcd flags=%u transfers=%u stalls=%u\n", s.flags, unsigned(s.transfers), unsigned(s.stalls));
    return s;
}

// The read happens inside a remote poll, between two passes: the pass that runs it is still open, so its own length lands in
// the counters at its end (after a reset too, the reset keeps the gap references).
#if K2_DIAG_CMDS
remote::FlashSnapshot Remote::debug_flash(uint8_t op, uint8_t flags) {
    remote::FlashSnapshot s;
    s.op = op;
    if (op == remote::kFlashOpReset) {
        flash::stats_reset();
    } else if (op == remote::kFlashOpIrq) {
        flash::set_irq_wait(flags);
    } else if (remote::flash_op_writes(op) && (flags & 1)) {
        if (fc_ports_busy() || fctrig::scan_running() ||
            fctrig::ufcs_probe_running() || dpsniff::armed() || dpsniff::streaming()) {
            s.err = static_cast<uint8_t>(fs::BenchErr::Busy);   // a test, a port owner or a sniff: no flash bench under it
        } else {
            const fs::Bench b = fs::flash_bench(op == remote::kFlashOpBenchWord);
            s.err = static_cast<uint8_t>(b.err);
            s.status = static_cast<uint8_t>(b.flash);
            s.sector = b.sector;
            K2_COPY_RUN(s, prog_us, wait_spins, b, prog_us, wait_spins);
        }
    }
    s.irq_wait = flash::irq_wait();
    K2LOG("[RMT] debug flash op=%u err=%u irq_wait=%u\n", unsigned(op), unsigned(s.err), unsigned(s.irq_wait));
    return s;
}
#endif

remote::LoopSnapshot Remote::debug_loop(uint8_t page, bool reset) {
    static_assert(remote::kLoopBuckets == loopstat::kBuckets);
    loopstat::Stats& st = loopstat::stats;
    const uint32_t now = systick::millis();
    remote::LoopSnapshot s;
    s.elapsed_ms = now - st.since_ms;
    auto sat = [](uint32_t v) { return static_cast<uint16_t>(std::min<uint32_t>(v, 0xFFFFu)); };
    s.loop_max_ms = sat(st.loop.max_ms);
    s.svc_max_ms = sat(st.service.max_ms);
    for (size_t i = 0; i < loopstat::kBuckets; i++) {
        s.loop_hist[i] = sat(st.loop.hist[i]);
        s.svc_hist[i] = sat(st.service.hist[i]);
    }
    const loopstat::Pass p = st.pages.get(page);
    s.page = page;
    s.page_us = p.us;
    s.page_px = p.px;
    s.worst_page = st.pages.worst_page;
    s.worst_us = st.pages.worst.us;
    s.worst_px = st.pages.worst.px;
    if (reset) st.reset(now);
    return s;
}

remote::StageSnapshot Remote::debug_stages(bool reset) {
    static_assert(static_cast<size_t>(stage::Id::Count_) <= remote::kStageSlots);
    stage::Meter& m = stage::meter;
    remote::StageSnapshot s;
    const stage::Peak p = m.peak();
    s.peak_id = static_cast<uint8_t>(p.id);
    s.peak_us = p.us;
    s.stalls = m.stalls();
    s.n = static_cast<uint8_t>(stage::Id::Count_);
    for (size_t i = 0; i < s.n; i++) s.over20[i] = m.long_count(static_cast<stage::Id>(i));
    const loopstat::Stats& st = loopstat::stats;
    s.idle_ms = (reset ? st.idle_before_us : st.idle_us) / 1000u;
#if K2_STAGESUM
    m.log_sums();
#endif
    if (reset) m.shell_reset();
    return s;
}

remote::AdcRawSnapshot Remote::adc_raw() {
    remote::AdcRawSnapshot snap;
    adc::RawAll all{};
    snap.ok = adc::sweep_all(all) ? 1 : 0;
    for (unsigned i = 0; i < snap.all.size(); i++) snap.all[i] = all[i];
    if (const auto a = adc::read())
        for (unsigned i = 0; i < snap.scan.size() && i < a->raw.size(); i++) snap.scan[i] = a->raw[i];
    return snap;
}

// The capture takes the scratch arena and keeps it: poll() streams the samples right after this command's response and
// releases it then (ripple_pending_). Nothing holds the arena inside a remote poll, so held() is only a guard.
remote::Status Remote::ripple(uint8_t sample_code) {
    if (scratch::held()) return remote::Status::Busy;
    scratch::acquire(K2_R("ripple"));
    RippleBuf &buf = ripple_buf();
    const uint32_t period = adc::capture_ripple(buf, sample_code);
    if (period == 0) {
        scratch::release();
        K2LOG("[RMT] ripple capture timed out\n");
        return remote::Status::Busy;
    }
    const adc::Stats st = adc::summarize(buf);
    ripple_info_ = {period, static_cast<uint16_t>(buf.size()), st.min, st.max, st.mean};
    ripple_pending_ = true;
    K2LOG("[RMT] ripple code=%d period=%dns min=%d max=%d\n", static_cast<int>(sample_code),
                 static_cast<int>(period), static_cast<int>(st.min), static_cast<int>(st.max));
    return remote::Status::Ok;
}

// Active fast-charge trigger. The confirm rule is enforced again here (and in fctrig::start): a
// refusal comes back as BadArg, a running trigger as Busy.
remote::Status Remote::fc_cmd(uint8_t op, uint8_t proto, uint16_t mv, uint8_t flags) {
    if (remote::fc_refused(op, ui_.charger_test_busy(), ui_.ports_busy())) {
        K2LOG("[TEST] FC request refused: test running\n");
        return remote::Status::Busy;
    }
    const bool confirm = flags & remote::kFcConfirm, allow_inline = flags & remote::kFcAllowInline;
    fctrig::Fail f = fctrig::Fail::None;
    switch (op) {
    case remote::kFcStatus: return remote::Status::Ok;
    case remote::kFcReset: lease_.clear(); ui_.reset_fc(systick::millis()); return remote::Status::Ok;
    case remote::kFcScan: f = fctrig::scan_start(confirm, allow_inline); break;
    case remote::kFcTrigger:
        if (proto >= remote::kFcProtoCount) return remote::Status::BadArg;
        f = fctrig::start(static_cast<fc::Proto>(proto), mv, confirm, allow_inline);
        break;
    default: return remote::Status::BadArg;
    }
    if (f == fctrig::Fail::None) return remote::Status::Ok;
    return f == fctrig::Fail::Busy ? remote::Status::Busy : remote::Status::BadArg;
}

bool Remote::fs_busy() const { return scratch::held(); }
remote::FsScrubInfo Remote::fs_scrub() {
    const remote::FsScrubInfo r = fs::scrub();
    if (r.ok) events::mark(events::kResync);   // both stores repacked: a host re-reads its lists
    return r;
}
remote::FsCheckInfo Remote::fs_check() { return fs::check(); }
// p = [7, sub, ...]: lengths checked by the dispatcher.
uint8_t Remote::fs_put(std::span<const uint8_t> p) {
    fs::Fs& v = fs::instance();
    if (!v.ready()) return uint8_t(fsput::Err::Fs);
    if (p[1] == remote::kPutBegin) return uint8_t(fsput::begin(v));
    const uint32_t n = remote::detail::rd32(p.data() + 2);
    const auto rest = p.subspan(6);
    if (p[1] == remote::kPutChunk) return uint8_t(fsput::chunk(v, n, rest));
    const fsput::Err e = fsput::commit(v, n, {reinterpret_cast<const char*>(rest.data()), rest.size()});
    if (e == fsput::Err::Ok) events::mark(events::kResync);   // a file replaced under the stores
    return uint8_t(e);
}

uint16_t Remote::saved_log_len() { return static_cast<uint16_t>(storage::saved_log_len()); }

size_t Remote::saved_log_read(uint16_t off, std::span<uint8_t> out) { return storage::read_log(off, out); }

remote::StoreInfo Remote::store_cmd(uint8_t op, uint8_t /*slot*/) {
    storage::Result r;
    switch (op) {
    case remote::kStoreSaveEmarker: r = storage::save_emarker(); break;
    case remote::kStoreSaveLog: r = storage::save_log(); break;
    default: break;   // list
    }
    const store::Brief in = storage::brief();
    remote::StoreInfo i;
    i.err = static_cast<uint8_t>(r.err);
    uint16_t seqs[emlib::kCapacity];
    i.count = static_cast<uint8_t>(storage::lib_list(std::span<uint16_t>(seqs, emlib::kCapacity)));
    i.flags = static_cast<uint8_t>((in.has_single ? remote::kStoreFlagSingle : 0) |
                                   (in.library_foreign ? remote::kStoreFlagForeign : 0) |
                                   (in.log_len ? remote::kStoreFlagLog : 0) | (r.cut ? remote::kStoreFlagCut : 0));
    i.slot = static_cast<uint8_t>(r.slot);
    i.log_len = static_cast<uint16_t>(in.log_len);
    i.bank = storage::bank();
    i.native = in.native_count;
    return i;
}

// PA8 load probe (k2/drivers/load.hpp). Refused while a trigger, scan or test owns the ports.
remote::LabResult Remote::lab_load(uint8_t duty, uint16_t ms) {
    remote::LabResult out;
    if (fc_ports_busy() || dpsniff::armed() || fctrig::svooc_running()) { out.status = static_cast<uint8_t>(remote::Status::Busy); return out; }
    const bool live = duty & 0x80;   // the main loop runs on, so the guard and the meter see the pulse; no current in the reply
    duty &= 0x7F;
    if (duty == 0 || duty > load::kMaxDutyPct || ms == 0 || ms > load::kMaxMs) { out.status = static_cast<uint8_t>(remote::Status::BadArg); return out; }
    load::Result r;
    if (live) { r.duty = duty; r.ms = ms; r.reason = load::start(duty, ms); }
    else r = load::probe(duty, ms);
    K2LOG("[LOAD] pin=%u%% duty=%u ms=%u reason=%u idle=%d peak=%d vmin=%d t=%d>%d\n", r.pin_high_pct, r.duty, r.ms,
                 static_cast<unsigned>(r.reason), static_cast<int>(r.idle_ma), static_cast<int>(r.peak_ma),
                 static_cast<int>(r.min_vbus_mv), r.temp_before_deci_c, r.temp_after_deci_c);
    out.reason = static_cast<uint8_t>(r.reason); out.duty = r.duty; out.ms = r.ms;
    out.idle_ma = static_cast<int16_t>(r.idle_ma); out.peak_ma = static_cast<int16_t>(r.peak_ma);
    out.min_vbus_mv = static_cast<uint16_t>(r.min_vbus_mv); out.vbus_before_mv = static_cast<uint16_t>(r.vbus_before_mv);
    out.temp_before_dc = r.temp_before_deci_c; out.temp_after_dc = r.temp_after_deci_c; out.pin_high_pct = r.pin_high_pct;
    return out;
}

// D+/D- edge capture (k2/fastcharge/dpsniff.hpp). Arming is refused while anything owns the ports; it never drives.
remote::SniffInfo Remote::lab_sniff(uint8_t sub) {
    remote::SniffInfo out;
    if (sub == 1) {
        const auto refuse = [&out](remote::SniffRefusal why) {
            out.status = static_cast<uint8_t>(remote::Status::Busy);
            out.refusal = static_cast<uint8_t>(why);
            return out;
        };
        if (fc_ports_busy() || fctrig::scan_running() || fctrig::ufcs_exiting())
            return refuse(remote::SniffRefusal::Ports);
        switch (dpsniff::arm()) {
        case dpsniff::ArmResult::Ok: break;
        case dpsniff::ArmResult::NoRam: return refuse(remote::SniffRefusal::NoRam);   // the net function or a capture holds the RAM, nothing is busy
        case dpsniff::ArmResult::Busy: return refuse(remote::SniffRefusal::Ports);
        }
    } else if (sub == 0) {
        dpsniff::cancel();
    } else if (sub == 3) {
        if (!dpsniff::selftest()) { out.status = static_cast<uint8_t>(remote::Status::Busy); return out; }
    }
    const dpsniff::Status s = dpsniff::status();
    out.state = static_cast<uint8_t>(s.state); out.reason = static_cast<uint8_t>(s.reason);
    out.flags = static_cast<uint8_t>((s.overflow ? 1 : 0) | (s.stored ? 2 : 0)); out.edges = s.edges;
    return out;
}

// --- vooc-monitor (k2/vooc-detect) ---
// Inline VOOC monitor (k2/fastcharge/dpsniff.hpp): the switch is RAM only and only gates the passive listener; the
// fast-charge poll starts / stops it, so a switch-off releases the lines on the next poll.
remote::VoocSnapshot Remote::vooc_monitor(uint8_t set) {
    if (set <= 1) dpsniff::monitor_enable(set == 1);
    const dpsniff::MonitorInfo m = dpsniff::monitor_info();
    remote::VoocSnapshot v;
    v.enabled = m.enabled; v.running = m.running; v.s = m.s; v.guard = m.guard;
    return v;
}
// --- end vooc-monitor ---

// --- svooc-trigger: the guarded no-load SuperVOOC trigger (k2/fastcharge/svooc_trig.hpp). The dispatcher checked the
// confirm flag and arms the lease on an accepted start; a charger test, PD Stress or twin run owns the ports here. ---
svooc::Refusal Remote::svooc_start(uint8_t cap_s, bool usb_a, const svooc::Params &params) {
    return svooc_trig::start(true, ui_.ports_busy() || ui_.twin_live_busy(), cap_s, usb_a, params);
}

size_t Remote::svooc_pairs(uint16_t from, std::span<svooc::PairRow> out) { return svooc_trig::read_pairs(from, out); }

void Remote::svooc_stop() { svooc_trig::stop(); }

bool Remote::lines_locked() { return fctrig::svooc_running(); }

#if K2_OPPO_PROBE
bool Remote::ports_busy() { return ui_.ports_busy() || fusb302::listen_active() || fusb302::oppo_running(); }
bool Remote::timing_busy() { return ui_.pd_timing_busy() || fusb302::listen_active() || fusb302::oppo_running(); }
bool Remote::shot_busy() { return ui_.pd_timing_live() || fusb302::listen_active() || fusb302::oppo_running(); }
#else
bool Remote::ports_busy() { return ui_.ports_busy() || fusb302::listen_active(); }
bool Remote::timing_busy() { return ui_.pd_timing_busy() || fusb302::listen_active(); }
bool Remote::shot_busy() { return ui_.pd_timing_live() || fusb302::listen_active(); }
#endif

// Listen attach (k2::fusb302::listen_start): detach first, then Rd on, Auto-CRC off, nothing transmitted. flags bit 0 = no detach. The driver adds its own owners
// (identify, probe, reread, boot pin, spoof, Ra) to the remote-side facts composed here.
remote::ListenInfo Remote::lab_listen(uint8_t sub, uint8_t secs, uint8_t port, uint8_t flags) {
    remote::ListenInfo out;
    if (sub == 1) {
        const pd::ListenFacts facts{fc_ports_busy() || fctrig::scan_running() ||
                                        fctrig::ufcs_exiting() || fctrig::svooc_running() || dpsniff::armed(),
                                    ui_.link().inline_mode() || fusb302::inline_mode(), false, false};
        const pd::ListenRefusal why = fusb302::listen_start(secs, port, facts, (flags & 1) == 0);
        if (why != pd::ListenRefusal::None) {
            out.status = static_cast<uint8_t>(remote::Status::Busy);
            out.refusal = static_cast<uint8_t>(why);
            return out;
        }
    } else if (sub == 0) {
        fusb302::listen_stop();
    }
    const pd::Listen& l = fusb302::listen_status();
    out.state = l.state(); out.end = static_cast<uint8_t>(l.end());
    out.secs = l.secs(); out.left_s = l.left_s(systick::millis()); out.port = l.port(); out.frames = l.frames();
    return out;
}

remote::SvoocSnapshot Remote::svooc_info() {
    const svooc_trig::Snapshot s = svooc_trig::snapshot();
    remote::SvoocSnapshot v;
    v.stage = s.stage; v.report = s.report; v.phase = s.phase; v.off_run = s.off_run; v.driving = s.driving; v.log = s.log;
    v.params = s.params; v.escape = s.escape; v.escape_t_ms = s.escape_t_ms;
    v.asks = s.asks; v.n_asks = s.n_asks; v.ceiling_word = s.ceiling_word;
    v.rec_edges = s.rec_edges; v.rec_end = s.rec_end;
    v.stall = s.stall; v.rel_timer = s.rel_timer; v.rel_loop = s.rel_loop; v.rel_edge = s.rel_edge;
    return v;
}
// --- end svooc-trigger ---

// UFCS tuner and 5 V probe (k2/fastcharge/fctrig.hpp). The tuner is RAM only; the probe never raises VBUS and never
// sends a Request. A refused probe start answers Ok with the reason in the status block's `start` byte.
remote::UfcsInfo Remote::ufcs_info() {
    remote::UfcsInfo i;
    const ufcs::ProbeResult &r = fctrig::ufcs_probe_result();
    i.state = fctrig::ufcs_probe_running() ? 1 : fctrig::ufcs_probe_done() ? 2 : 0;
    i.verdict = static_cast<uint8_t>(r.verdict);
    i.hs_class = static_cast<uint8_t>(r.hs_class);
    i.start = ufcs_start_;
    i.blob_len = static_cast<uint16_t>(fctrig::ufcs_probe_blob().size());
    return i;
}

uint32_t Remote::ufcs_get(uint8_t field) {
    return ufcs::get(fctrig::ufcs_tuner(), static_cast<ufcs::Field>(field));
}

remote::Status Remote::ufcs_set(uint8_t field, uint32_t value) {
    if (fc_ports_busy()) return remote::Status::Busy;
    switch (fctrig::ufcs_set(static_cast<ufcs::Field>(field), value)) {
    case fctrig::TuneSet::Ok: return remote::Status::Ok;
    case fctrig::TuneSet::Range: return remote::Status::BadArg;
    default: return remote::Status::Busy;
    }
}

remote::Status Remote::ufcs_ask(uint8_t n) { return remote::action_start_status(!ui_.ports_busy() && fctrig::ufcs_questions(n)); }
remote::Status Remote::ufcs_op(uint8_t op) {
    if (op == remote::kUfcsStop) {
        fctrig::ufcs_probe_stop();
        return remote::Status::Ok;
    }
    if (fc_ports_busy()) return remote::Status::Busy;
    if (op == remote::kUfcsReset) return fctrig::ufcs_tuner_reset() ? remote::Status::Ok : remote::Status::Busy;
    if (op != remote::kUfcsProbe) return remote::Status::BadArg;
    ufcs_start_ = static_cast<uint8_t>(fctrig::ufcs_probe_start());
    return remote::Status::Ok;
}

size_t Remote::ufcs_read(uint16_t off, std::span<uint8_t> out) {
    const std::span<const uint8_t> b = fctrig::ufcs_probe_blob();
    if (off >= b.size()) return 0;
    const size_t n = std::min(out.size(), b.size() - off);
    std::copy_n(b.begin() + off, n, out.begin());
    return n;
}

size_t Remote::ufcs_msgs(std::span<uint8_t> out) {
    const fctrig::Status s = fctrig::status();
    static_assert(1 + sizeof(ufcs::Answers) <= remote::kMaxRspPayload);
    return ufcs::info_reply(out, ui_.ufcs_answers(), s.proto == fc::Proto::Ufcs && (s.state == fc::State::Active || s.state == fc::State::Negotiating));
}

// ---- PD Stress ----
#if K2_PDSTRESS
remote::PdStressInfo Remote::pdstress_info() {
    const PdStressSession::Status s = ui_.pd_stress().status(systick::millis());
    remote::PdStressInfo i;
    i.state = static_cast<uint8_t>(s.state);   // Idle 0, Restoring 1, Running 2, Finished 3: the wire values
    i.stop = s.stop; i.start = s.start;
    i.seq_idx = s.seq_idx; i.seq_total = s.seq_total; i.seq_cur = s.seq_cur;
    i.reboots = s.reboots; i.transitions = s.transitions; i.elapsed_ms = s.elapsed_ms; i.score_cp = s.score_cp; i.blob_len = s.blob_len;
    return i;
}

remote::Status Remote::pdstress_start(const remote::PdStressStart &s) {
    const pdstress::Options o = pdstress::make_options(s.mask, s.cycles_pct, s.pace, s.max_s, s.max_trans);
    const pdstress::StartResult r = ui_.pd_stress().start(o, systick::millis());
    return r == pdstress::StartResult::Busy ? remote::Status::Busy : remote::Status::Ok;
}

void Remote::pdstress_stop() { ui_.pd_stress().cancel(); }

size_t Remote::pdstress_read(uint16_t off, std::span<uint8_t> out) { return ui_.pd_stress().result_read(off, out); }
#else
// K2_PDSTRESS=0: the dispatcher answers the command UnknownCmd and never calls these; they only satisfy the backend concept.
remote::PdStressInfo Remote::pdstress_info() { return {}; }
remote::Status Remote::pdstress_start(const remote::PdStressStart &) { return remote::Status::UnknownCmd; }
void Remote::pdstress_stop() {}
size_t Remote::pdstress_read(uint16_t, std::span<uint8_t>) { return 0; }
#endif
// ---- end PD Stress ----

// ---- PD Spec Check ----
#if K2_PDSPEC
static_assert(remote::kPdSpecFamilyMask == pdspec::kAllFamilies, "the wire's family mask is the engine's");
static_assert(remote::kPdSpecFamilyMaskX == pdspec::kFamAll, "the wire's 1.4 family mask is the engine's");
remote::PdSpecInfo Remote::pdspec_info() {
    const PdSpecSession::Status s = ui_.pd_spec().status(systick::millis());
    remote::PdSpecInfo i;
    K2_COPY_RUN(i, state, chained, s, state, chained);   // state: Idle 0, Running 1, Finished 2, the wire values
    return i;
}

remote::Status Remote::pdspec_start(const remote::PdSpecStart &s) {
    ui_.pd_spec().set_cable(s.cable);
    // The device START's own path: a spoof pick re-attaches a warm source through the Ra mode and a cold charger gets the Rd and a wait for
    // its caps (status flags bit1 while it lasts; the start byte names a refusal once it is over).
    const std::uint8_t opts = static_cast<std::uint8_t>(((s.flags & remote::kPdSpecFlagFull20) ? pdspec::kOptFull20 : 0) |
                                                        ((s.flags & remote::kPdSpecFlagPhone) ? pdspec::kOptPhone : 0) |
                                                        ((s.flags & remote::kPdSpecFlagUnlocks) ? pdspec::kOptUnlocks : 0));
    const pdspec::StartResult r = ui_.pd_spec().start_waiting(s.families, systick::millis(), opts);
    return r == pdspec::StartResult::Busy ? remote::Status::Busy : remote::Status::Ok;
}

void Remote::pdspec_stop() { ui_.pd_spec().cancel(); }

size_t Remote::pdspec_read(uint16_t off, std::span<uint8_t> out) { return ui_.pd_spec().result_read(off, out); }
// no 0: the newest card with a run file (a held arena reads as none for this request; the reader asks again).
static uint16_t saved_no(uint16_t no) {
    if (no == 0 && !report_card::hw::last_run(no)) return 0;
    return no;
}
uint16_t Remote::pdspec_saved_len(uint16_t no) {
    no = saved_no(no);
    return no ? static_cast<uint16_t>(report_card::hw::run_size(no)) : 0;
}
size_t Remote::pdspec_saved_read(uint16_t no, uint16_t off, std::span<uint8_t> out) {
    no = saved_no(no);
    return no ? report_card::hw::run_read(no, off, out) : 0;
}
remote::PdSpecSeen Remote::pdspec_seen(uint16_t no) {
    const report_card::Context cx = report_card::hw::context();
    remote::PdSpecSeen s{.now_boots = static_cast<uint16_t>(cx.boots), .now_uptime_s = cx.uptime_s};
    report_card::RunSeen r;
    s.no = saved_no(no);
    if (s.no && report_card::hw::run_seen(s.no, r)) { s.times = r.times; s.boots = r.boots; s.uptime_s = r.uptime_s; }
    return s;
}
#else
// K2_PDSPEC=0: the dispatcher answers the command UnknownCmd and never calls these; they only satisfy the backend concept.
remote::PdSpecInfo Remote::pdspec_info() { return {}; }
remote::Status Remote::pdspec_start(const remote::PdSpecStart &) { return remote::Status::UnknownCmd; }
void Remote::pdspec_stop() {}
size_t Remote::pdspec_read(uint16_t, std::span<uint8_t>) { return 0; }
uint16_t Remote::pdspec_saved_len(uint16_t) { return 0; }
size_t Remote::pdspec_saved_read(uint16_t, uint16_t, std::span<uint8_t>) { return 0; }
remote::PdSpecSeen Remote::pdspec_seen(uint16_t) { return {}; }
#endif
// ---- end PD Spec Check ----

#if K2_LOOPPROBE
uint16_t Remote::loopprobe_len() { return loopprobe::hw::file_len(); }

size_t Remote::loopprobe_read(uint16_t off, std::span<uint8_t> out) { return loopprobe::hw::file_read(off, out); }
#else
// K2_LOOPPROBE=0: the dispatcher answers the command UnknownCmd and never calls these; they only satisfy the backend concept.
uint16_t Remote::loopprobe_len() { return 0; }
size_t Remote::loopprobe_read(uint16_t, std::span<uint8_t>) { return 0; }
#endif

#if K2_HOST_REPORT
uint16_t Remote::hostreport_len() { return loopprobe::host::hw::file_len(); }
size_t Remote::hostreport_read(uint16_t off, std::span<uint8_t> out) { return loopprobe::host::hw::file_read(off, out); }
#else
uint16_t Remote::hostreport_len() { return 0; }
size_t Remote::hostreport_read(uint16_t, std::span<uint8_t>) { return 0; }
#endif

remote::Status Remote::qrtest_show(uint8_t version, uint8_t px, uint8_t quiet) {
    if (!qrtest::show(ui_, version, px, quiet, systick::millis())) {
        K2LOG("[QRTEST] show refused: v%u px%u q%u\n", unsigned(version), unsigned(px), unsigned(quiet));
        return remote::Status::Busy;
    }
    K2LOG("[QRTEST] show v%u px%u q%u\n", unsigned(version), unsigned(px), unsigned(quiet));
    return remote::Status::Ok;
}

bool Remote::qrtest_stop() {
    const bool was = qrtest::stop(ui_, systick::millis());
    if (was) K2LOG("[QRTEST] stop\n");
    return was;
}

static_assert(remote::kBbRead == pdtrace::kOpRead && remote::kBbClear == pdtrace::kOpClear &&
              remote::kBbFreeze == pdtrace::kOpFreeze && remote::kBbStatus == pdtrace::kOpStatus &&
              remote::kBbCapList == pdtrace::kOpCapList && remote::kBbCapRead == pdtrace::kOpCapRead &&
              remote::kBbCapClear == pdtrace::kOpCapClear);

// Slot kCapSlots (one past the real ones) is the sniffer's whole edge buffer, not a Black Box slot: the
// offset counts EDGES, a read returns one Edges record, `len` in the reply is the edge count.
static_assert(6 + edges::kChunkBytes <= remote::kMaxRspPayload - pdtrace::kReadHeader);
size_t Remote::blackbox(uint8_t op, uint32_t arg, std::span<uint8_t> out) {
    if (op == pdtrace::kOpCapRead && (arg >> 16) == pdtrace::kCapSlots && out.size() >= pdtrace::kReadHeader) {
        std::size_t used = 0, total = 0;
        const std::uint32_t off = arg & 0xFFFF;
        const std::size_t n = dpsniff::read_record(off, out.subspan(pdtrace::kReadHeader), used, total);
        out[0] = 0;
        remote::detail::wr32(&out[1], off + used);
        remote::detail::wr32(&out[5], static_cast<std::uint32_t>(total));
        return pdtrace::kReadHeader + n;
    }
    return pdtrace::remote(op, arg, out);
}

namespace {
// The Cards command's store, bound to the flash-backed report_card::hw.
struct CardsApi {
    std::size_t numbers(std::span<uint16_t> o, bool every) { return every ? report_card::hw::all_numbers(o) : report_card::hw::numbers(o); }   // the sid ties a charger's lists; old clients get its lead
    bool get(uint16_t n, report_card::Card& c) { return report_card::hw::get(n, c); }
    bool list_of(uint16_t n, uint32_t& sid, report_card::ListTag& t) { return report_card::hw::list_of(n, sid, t); }
    report_card::Err rename(uint16_t n, std::string_view v) { return report_card::hw::rename(n, v); }
    report_card::Err remove(uint16_t n) { return report_card::hw::remove(n); }
    report_card::Err set_id(uint16_t n, uint16_t v, uint16_t p) { return report_card::hw::set_id(n, v, p); }
    report_card::Err merge_into(uint16_t src, uint16_t dst) { return report_card::hw::merge_into(src, dst); }
    report_card::Err steps_chunk(uint16_t n, uint8_t chunk, std::size_t chunk_sz, std::span<uint8_t> out, std::size_t& n_out) {
        return report_card::hw::steps_chunk(n, chunk, chunk_sz, out, n_out);
    }
    report_card::Err deep_chunk(uint16_t n, uint8_t chunk, std::size_t chunk_sz, std::span<uint8_t> out, std::size_t& n_out) {
        return report_card::hw::deep_chunk(n, chunk, chunk_sz, out, n_out);
    }
    bool prov_of(uint16_t n, std::span<uint8_t, report_card::kSideProv> o, bool spec) { return report_card::hw::prov_of(n, o, spec); }
    bool ident_of(uint16_t n, std::span<uint8_t, report_card::kSideIdent> o) { return report_card::hw::ident_of(n, o); }
    // A spoof's name: the built-in's label, else the saved clone's name while the library still has it.
    [[gnu::noinline]] std::size_t spoof_name(std::span<const uint8_t, report_card::kSideProv> b, std::span<uint8_t> out) {
        provenance::Prov p;
        if (!provenance::decode(b, p) || p.seen != provenance::Seen::Spoof) return 0;
        std::string_view s;
        emlib::Entry e;
        if (p.builtin) s = emrec::builtin_info(p.builtin - 1u).label;
        else if (p.seq && storage::lib_get(p.seq, e)) s = std::string_view(e.name.data());
        std::size_t n = 0;
        for (; n < s.size() && n < out.size(); ++n) out[n] = uint8_t(s[n]);
        return n;
    }
};
static_assert(remote::kCardsSetId == report_card::remote::kSetId && remote::kCardsSteps == report_card::remote::kSteps &&
              remote::kCardsTag == report_card::remote::kTag && remote::kCardsDeep == report_card::remote::kDeep &&
              remote::kCardsProv == report_card::remote::kProv && remote::kCardsIdent == report_card::remote::kIdent &&
              remote::kCardsMerge == report_card::remote::kMerge);
static_assert(remote::kCardsList == report_card::remote::kList && remote::kCardsGet == report_card::remote::kGet &&
              remote::kCardsRename == report_card::remote::kRename && remote::kCardsDelete == report_card::remote::kDelete &&
              remote::kCardsChunks == report_card::remote::kChunks &&
              remote::kCardsErrBusy == report_card::remote::kErrBusy);
}  // namespace

// Writes (rename, delete) only on these explicit commands. The dispatcher refuses them with kCardsErrBusy
// while a charger test or an FC release owns the link (the run saves its own card at the end and the flash
// is shared), so they never get here then.
size_t Remote::cards(std::span<const uint8_t> p, std::span<uint8_t> out) {
    CardsApi api;
    return report_card::remote::handle(api, p, out);
}

#if K2_TWIN
namespace {
// The Twin command's Api: the library in flash (k2::storage), the live proof and the learning (k2::twin_hw).
struct TwinApi {
    Ui& ui;
    unsigned list(std::span<uint8_t> o) { return storage::twin_list(o); }
    bool get(uint8_t s, twin::Twin& t) { return storage::twin_get(s, t); }
    bool predict(const twin::Twin& t, twin::Outcome& o, twin::Facts& f) {
        f = twin_hw::facts_now();
        return twin_hw::predict(t, o);
    }
    void log_predict(uint8_t seq, const twin::Twin&, const twin::Outcome& o) { twin_hw::log_predict(seq, o); }
    twin_hw::Learned learn(uint8_t how, std::string_view name, bool save) {
        return how == 0 ? twin_hw::learn_from_identify(name, save) : twin_hw::learn_from_sniff(name, save);
    }
    twin::Err rename(uint8_t s, std::string_view n) { return storage::twin_rename(s, n); }
    twin::Err remove(uint8_t s) { return storage::twin_remove(s); }
    twin::live::Refusal run(std::span<const uint8_t> seqs, bool confirmed) {
        return twin_hw::live_start(seqs, confirmed, ui.twin_ctx(systick::millis()));
    }
    const twin::live::Runner& runner() const { return twin_hw::live(); }
    bool running() const { return twin_hw::live_running() || twin_hw::inline_running(); }
    void cancel() { ui.cancel_twin(); }
    pd::IqRefusal inline_start(std::string_view name, bool save, bool confirmed, const twin::wire::InlineSpoof& spoof) {
        if (!spoof.on) return twin_hw::inline_start(name, save, confirmed, ui.twin_ctx(systick::millis()));
        // The cable identity the K2 shows the charger during the run: a built-in or a saved record (`emarker spoof` takes both).
        return twin_hw::inline_start_cable(name, save, confirmed, ui.twin_ctx(systick::millis()),
                                           spoof.kind == twin::wire::kInlineSpoofSaved, spoof.id);
    }
    void inline_cancel() { twin_hw::inline_cancel(); }
#if K2_TWIN_IMPORT
    std::span<uint8_t> import_buf() { return ui.twin_import_buf(); }
    twin::Result import_save(const twin::Twin& t, uint8_t slot) { return storage::twin_import(t, slot); }
#endif
    bool inline_running() const { return twin_hw::inline_running(); }
    const twin_hw::InlineLearn& inline_learn() const { return twin_hw::inline_learn(); }
    const pd::IqStatus& inline_status() const { return twin_hw::inline_status(); }
};
static_assert(remote::kTwList == twin::wire::kOpList && remote::kTwGet == twin::wire::kOpGet &&
              remote::kTwPredict == twin::wire::kOpPredict && remote::kTwLearn == twin::wire::kOpLearn &&
              remote::kTwRename == twin::wire::kOpRename && remote::kTwDelete == twin::wire::kOpDelete &&
              remote::kTwRun == twin::wire::kOpRun && remote::kTwStatus == twin::wire::kOpStatus &&
              remote::kTwResult == twin::wire::kOpResult && remote::kTwUsb == twin::wire::kOpUsb &&
              remote::kTwCancel == twin::wire::kOpCancel && remote::kTwInline == twin::wire::kOpInline &&
              remote::kTwImport == twin::wire::kOpImport);   // the op ids stay reserved without K2_TWIN_IMPORT
static_assert(remote::kTwIqStatus == twin::wire::kInlineStatus && remote::kTwIqStart == twin::wire::kInlineStart &&
              remote::kTwIqAbort == twin::wire::kInlineAbort && remote::kTwIqAnswers == twin::wire::kInlineAnswers &&
              remote::kTwIqDry == twin::wire::kInlineDry && remote::kTwIqConfirm == twin::wire::kInlineConfirm &&
              remote::kTwIqSpoof == twin::wire::kInlineSpoof && remote::kTwIqSpoofHead == twin::wire::kInlineSpoofHead &&
              remote::kTwIqParts == twin::wire::kInlineParts);
static_assert(remote::kTwErrBusy == twin::wire::kErrBusy && remote::kTwNameMax == twin::kNameMax &&
              remote::kTwMax == twin::kCapacity && remote::kTwParts == twin::wire::kMaxParts &&
              remote::kTwRunConfirm == twin::wire::kRunConfirm && remote::kTwImportLast == twin::wire::kImportLast &&
              remote::kTwImportChunk == twin::wire::kChunk && remote::kTwFileMax == twin::kMaxFileBytes);
static_assert(twin::wire::kMaxRsp == remote::kMaxRspPayload);
}  // namespace

// Reads (list, get, predict, usb, status, result, cancel) never write. Writes (learn without the dry bit, rename, delete, run)
// reach here only when no test or FC release owns the link (the dispatcher refuses them with Busy otherwise).
size_t Remote::twin(std::span<const uint8_t> p, std::span<uint8_t> out) {
    TwinApi api{ui_};
    return twin::wire::handle(api, p, out);
}
#else
// K2_TWIN=0: the dispatcher answers Cmd::Twin with UnknownCmd and never calls this; kept only to satisfy the backend concept.
size_t Remote::twin(std::span<const uint8_t>, std::span<uint8_t>) { return 0; }
#endif

// The Black Box diagnosis: read-only, the same report the screen shows.
size_t Remote::diagnose(std::span<const uint8_t> p, std::span<uint8_t> out) {
    namespace live = k2::pd::diag::live;
    const live::State st = live::state();
    return k2::pd::diag::wire::encode(live::report(), static_cast<uint8_t>(st), live::sessions(), p, out);
}

// The Black Box push mode over HID: the session and the report pump live in k2::trace_hid_hw (service() in the main loop).
size_t Remote::trace_hid(std::span<const uint8_t> p, std::span<uint8_t> out) {
    return k2::trace_hid_hw::command(p, out);
}

size_t Remote::events(uint8_t op, std::span<uint8_t> out) {
    events::command(op, static_cast<uint8_t>(usb::reply_route()), systick::millis(), out.first<events::kReplyBytes>());
    return events::kReplyBytes;
}

namespace {
constexpr uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }   // FNV-1a step over words
constexpr uint8_t kEventsKeepFree = 3;   // IN queue slots a change report leaves for responses (as trace_hid_hw)
}  // namespace

// Runs once per events tick (~100 ms) while a host has them armed; nothing while off.
void Remote::push_events() {
    events::Hub &h = events::hub();
    if (h.on() && !usb::configured()) h.off();   // unplugged or reset: the next host has not armed them
    if (!h.tick(systick::millis())) return;
    // A run starts (busy, a new run id) and ends or stops (busy drops); step-by-step progress is not a change.
    const bool ct = ui_.charger_test_busy(), spec = ui_.pdspec_active();
    h.observe(0, ui_.charger_test_results().run_id() * 4u + (ct ? 1u : 0u) + (spec ? 2u : 0u), events::kRun);
    // The contract and attach, as the Link page and the strip show them. Not while a run or tool owns the ports: its steps
    // request level after level (the run bit brackets it), so the one change of the whole run is marked when it ends.
    if (!ui_.ports_busy()) {
        const pd::SourceCaps &caps = pd::active_caps();
        const pd::Contract &c = fusb302::contract();
        const pd::Link &link = ui_.link();
        uint32_t sig = mix(2166136261u, uint32_t(fusb302::active_cc()) | uint32_t(caps.valid) << 2 | uint32_t(caps.num_pdos) << 3 |
                                            uint32_t(caps.spec_rev) << 8 | uint32_t(caps.epr) << 10 | uint32_t(link.attached()) << 11 |
                                            uint32_t(link.inline_mode()) << 12 | uint32_t(c.valid) << 13 | uint32_t(c.pos) << 16);
        sig = mix(sig, uint32_t(c.mv) << 16 | c.op_ma);   // no RDO flags, no PS_RDY: a PPS keep-alive re-Request is no change
        for (size_t i = 0; i < caps.num_pdos && i < caps.pdos.size(); i++) sig = mix(sig, caps.pdos[i].raw);
        h.observe(1, sig, events::kContract);
    }
    std::array<uint8_t, events::kReportBytes> f;
    const bool can = static_cast<uint8_t>(usb::reply_route()) == h.route() && usb::tx_free() > kEventsKeepFree && !trace_hid_hw::active();
    if (h.take(can, f)) usb::send_report(f.data());
}

size_t Remote::guard(std::span<const uint8_t> p, std::span<uint8_t> out) { return k2::guard::wire::handle(k2::guard::hw::service(), p, out); }

// The battery recorder: the same Service the Battery place drives.
size_t Remote::battery(std::span<const uint8_t> p, std::span<uint8_t> out) {
    return k2::battery::wire::handle(k2::battery::hw::service(), k2::battery::hw::monitor_online(), p, out);
}

// The transition capture. Arming changes the power monitor's mode and stores nothing; a charger test that is
// running owns the capture (it re-arms before each step), so a manual arm is refused while one runs.
// The stored-capture list: the Meta array lives in this helper's frame, not transcap()'s.
[[gnu::noinline]] static size_t tc_list(std::span<uint8_t> out) {
    namespace tc = k2::transcap;
    using remote::detail::wr16;
    using remote::detail::wr32;
    if (scratch::held()) { out[0] = 0; return 1; }
    const scratch::Lease lease(K2_R("tc"));
    auto &m = scratch::make<std::array<tc::Meta, tc::kMaxStored>>();
    const size_t n = std::min(tc::list_stored(m), remote::kMaxRspPayload / remote::kTcListEntry);
    out[0] = static_cast<uint8_t>(n);
    for (size_t i = 0; i < n; i++) {
        const size_t at = 1 + i * remote::kTcListEntry;
        wr32(&out[at], m[i].seq); wr32(&out[at + 4], m[i].run_id); wr16(&out[at + 8], m[i].step);
        out[at + 10] = static_cast<uint8_t>(m[i].reason);
    }
    return 1 + n * remote::kTcListEntry;
}

[[gnu::noinline]] size_t Remote::transcap(std::span<const uint8_t> p, std::span<uint8_t> out) {
    namespace tc = k2::transcap;
    using remote::detail::rd32;
    using remote::detail::wr16;
    using remote::detail::wr32;
    switch (p[0]) {
    case remote::kTcStatus: {
        const auto s = tc::status();
        out[0] = static_cast<uint8_t>(s.state); out[1] = static_cast<uint8_t>(s.reason);
        out[2] = static_cast<uint8_t>((s.fast ? 1 : 0) | (s.keep ? 2 : 0));
        wr16(&out[3], static_cast<uint16_t>(s.samples)); out[5] = s.markers;
        wr32(&out[6], s.lost); wr32(&out[10], s.span_us);
        wr32(&out[14], s.max_gap_us); wr32(&out[18], s.trigger_age_ms); wr32(&out[22], s.saved_seq);
        wr32(&out[26], s.tag.run_id); wr16(&out[30], s.tag.step); wr16(&out[32], s.tag.seq); out[34] = s.tag.pos;
        wr16(&out[35], s.tag.mv); out[37] = s.tag.flags;
        static_assert(remote::kTcStatusBytes == 38 && remote::kTcStatusBytes <= remote::kMaxRspPayload);
        return remote::kTcStatusBytes;
    }
    case remote::kTcArm:
        out[0] = static_cast<uint8_t>(ui_.charger_test_busy() ? tc::ArmResult::Busy : tc::arm());
        return 1;
    case remote::kTcTrigger: out[0] = tc::trigger(tc::Reason::Manual) ? 1 : 0; return 1;
    case remote::kTcDisarm: tc::disarm(); out[0] = 0; return 1;
    case remote::kTcSave: wr32(out.data(), tc::save_now(0, 0xFFFF)); return 4;
    case remote::kTcLive: return tc::read_live(rd32(&p[1]), out.first(std::min(out.size(), remote::kMaxRspPayload)));
    case remote::kTcStored: return tc::read_stored(rd32(&p[1]), rd32(&p[5]), out.first(std::min(out.size(), remote::kMaxRspPayload)));
    case remote::kTcList: return tc_list(out);
    default: tc::clear_stored(); out[0] = 0; return 1;   // kTcClear
    }
}

// kEmList / kEmGet keep their buffers (the seq array, an Entry) out of emlib()'s frame.
[[gnu::noinline]] static size_t em_list(std::span<const uint8_t> p, std::span<uint8_t> out) {
    using remote::detail::wr16;
    std::array<uint16_t, emlib::kCapacity> all{};
    const unsigned total = storage::lib_list(all);
    const unsigned start = p.size() > 1 ? p[1] : 0;
    const unsigned n = start >= total ? 0 : std::min<unsigned>(total - start, remote::kEmListMax);
    out[0] = 0; out[1] = static_cast<uint8_t>(std::min(total, 255u)); out[2] = static_cast<uint8_t>(n);
    for (unsigned i = 0; i < n; i++) wr16(&out[3 + 2 * i], all[start + i]);
    return 3 + 2 * n;
}

[[gnu::noinline]] static size_t em_get(std::span<const uint8_t> p, std::span<uint8_t> out) {
    using remote::detail::rd16;
    using remote::detail::wr16;
    emlib::Entry e;
    if (!storage::lib_get(rd16(&p[1]), e)) { out[0] = static_cast<uint8_t>(emlib::Err::NotFound); return 1; }
    out[0] = 0; wr16(&out[1], e.seq);
    for (size_t i = 0; i < remote::kEmNameMax; i++) out[3 + i] = static_cast<uint8_t>(e.name[i]);
    wr16(&out[27], static_cast<uint16_t>(emrec::vdo(e.rec, 1) & 0xFFFF));
    wr16(&out[29], static_cast<uint16_t>(emrec::vdo(e.rec, 3) >> 16));
    return 31;
}

// The stored record of a saved cable from `off`, as much as fits the response.
[[gnu::noinline]] static size_t em_record(std::span<const uint8_t> p, std::span<uint8_t> out) {
    using remote::detail::rd16;
    using remote::detail::wr16;
    size_t total = 0;
    const size_t n = storage::lib_record(rd16(&p[1]), rd16(&p[3]), out.subspan(3), total);
    if (total == 0) { out[0] = static_cast<uint8_t>(emlib::Err::NotFound); return 1; }
    out[0] = 0; wr16(&out[1], static_cast<uint16_t>(total));
    return 3 + n;
}

// kEmLearnRun: the parsed Options (the seed array) stay in this frame, not in emlib()'s.
[[gnu::noinline]] static size_t em_learn_run(bool busy, std::span<const uint8_t> p, std::span<uint8_t> out) {
    emk_learn::Options opt;
    bool confirm = false;
    if (!emk_learn::parse_options(p.subspan(2), opt, confirm)) { out[0] = static_cast<uint8_t>(emlib::Err::Invalid); return 1; }
    if (busy || emk_spoof::active()) {
        K2LOG("[EMK] learn refused: tool busy or a spoof is armed\n");
        out[0] = remote::kEmErrBusy;
        return 1;
    }
    emk_learn_hw::run(opt, confirm);
    return emk_learn::encode_summary(emk_learn_hw::last(), out);
}

// The kEmSpoof arm step: the Entry and Quirks live here, not in emlib()'s frame. Returns the reply status byte.
[[gnu::noinline]] static uint8_t em_spoof_arm(bool is_arm, std::span<const uint8_t> p, uint16_t &spoof_seq) {
    using remote::detail::rd16;
    emlib::Entry ent;
    emk_quirk::Quirks quirks;
    if (is_arm && !storage::lib_get(rd16(&p[2]), ent, quirks)) return static_cast<uint8_t>(emlib::Err::NotFound);
    if (!is_arm) {
        ent.rec = emrec::builtin_cable(p[2]);
        emk_quirk::builtin_quirks(p[2], quirks);
    }
    const emk_spoof::Err a = emk_spoof::arm(ent.rec, quirks);
    const uint8_t e = a == emk_spoof::Err::Ok ? 0 : a == emk_spoof::Err::Inline ? remote::kEmErrInline : static_cast<uint8_t>(emlib::Err::Invalid);
    spoof_seq = (is_arm && e == 0) ? ent.seq : 0;
    if (e == 0) {
        const ctcable::Choice c{is_arm ? ctcable::Kind::Saved : ctcable::Kind::Builtin, is_arm ? ent.seq : uint16_t(p[2])};
        if (is_arm || ctcable::valid(c)) eekeep::spoof_user_armed(c);
    }
    return e;
}

// True when the library entry armed through the remote is gone or no longer the armed record.
[[gnu::noinline]] static bool em_spoof_stale(uint16_t seq) {
    emlib::Entry ent;
    emk_quirk::Quirks quirks;
    return !storage::lib_get(seq, ent, quirks) || !emk_spoof::matches(ent.rec, quirks);
}

[[gnu::noinline]] size_t Remote::emlib(std::span<const uint8_t> p, std::span<uint8_t> out) {
    using remote::detail::rd16;
    using remote::detail::wr16;
    auto err = [&out](emlib::Err e) { out[0] = static_cast<uint8_t>(e); return size_t{1}; };
    auto save_rsp = [&](const emlib::Result &r) {
        out[0] = static_cast<uint8_t>(r.err); wr16(&out[1], r.seq); out[3] = r.existed ? 1 : 0;
        out[4] = r.updated ? 1 : 0; out[5] = r.dropped;
        return size_t{6};
    };
    switch (p[0]) {
    case remote::kEmList: return em_list(p, out);
    case remote::kEmGet: return em_get(p, out);
    case remote::kEmSave: return save_rsp(storage::lib_save_current());
    case remote::kEmDelete: return err(storage::lib_remove(rd16(&p[1])));
    case remote::kEmRename: {
        const uint16_t seq = rd16(&p[1]);
        const emlib::Err e = storage::lib_rename(seq, std::string_view(reinterpret_cast<const char *>(&p[3]), p.size() - 3));
        out[0] = static_cast<uint8_t>(e); wr16(&out[1], seq);
        return 3;
    }
    case remote::kEmLearn: {
        switch (p[1]) {
        case remote::kEmLearnRun: return em_learn_run(ui_.spoof_busy(), p, out);
        case remote::kEmLearnEntry: {
            const auto *r = emk_learn_hw::last();
            if (r == nullptr) { out[0] = static_cast<uint8_t>(emlib::Err::NotFound); return 1; }
            return emk_learn::encode_entry(*r, p[2], out, p.size() > 3 ? p[3] : 0);
        }
        case remote::kEmLearnSave: return save_rsp(emk_learn_hw::save());
        default:   // kEmLearnStatus
            return emk_learn::encode_summary(emk_learn_hw::last(), out);
        }
    }
    case remote::kEmUnmatched:
        return emk_quirk::encode_seen(emk_spoof::seen(), p[1], out);
    case remote::kEmRecord: return em_record(p, out);
    default: {   // kEmSpoof
        uint8_t e = 0;
        if (p[1] == remote::kEmSpoofArm || p[1] == remote::kEmSpoofBuiltin) {
            const bool is_arm = p[1] == remote::kEmSpoofArm;
            if (ui_.spoof_busy()) {
                if (is_arm) K2LOG("[TEST] spoof refused: tool busy\n");
                e = remote::kEmErrBusy;
            } else {
                e = em_spoof_arm(is_arm, p, spoof_seq_);
            }
        } else if (p[1] == remote::kEmSpoofDisarm) {
            emk_spoof::disarm();
            spoof_seq_ = 0;
        }
        const bool on = emk_spoof::active();
        if (on && spoof_seq_) {
            if (em_spoof_stale(spoof_seq_)) spoof_seq_ = 0;
        }
        out[0] = e; out[1] = on ? 1 : 0;
        wr16(&out[2], static_cast<uint16_t>(std::min<uint32_t>(emk_spoof::requests(), 0xFFFF)));
        wr16(&out[4], static_cast<uint16_t>(std::min<uint32_t>(emk_spoof::replies(), 0xFFFF)));
        wr16(&out[6], on ? spoof_seq_ : 0);
        // the built-in a user arm answers with, id + 1 (0 = a saved cable or not known); older clients read 8 bytes
        const ctcable::Choice uc = on && !spoof_seq_ ? eekeep::spoof_user() : ctcable::Choice{};
        out[8] = uc.kind == ctcable::Kind::Builtin ? static_cast<uint8_t>(emrec::canonical_builtin_id(uc.seq) + 1) : 0;
        return 9;
    }
    }
}

remote::FcInfo Remote::fc_info() {
    const auto st = fctrig::status();
    remote::FcInfo i;
    i.state = static_cast<uint8_t>(st.state);
    i.proto = static_cast<uint8_t>(st.proto);
    i.fail = static_cast<uint8_t>(st.fail);
    i.target_mv = static_cast<uint16_t>(st.target_mv);
    i.vbus_mv = static_cast<uint16_t>(st.vbus_mv < 0 ? 0 : st.vbus_mv);
    i.scan_flags = static_cast<uint8_t>((fctrig::scan_running() ? 1 : 0) | (fctrig::scan_done() ? 2 : 0));
    i.scan_step = static_cast<uint8_t>(fctrig::scan_step());
    const auto res = fctrig::scan_results();
    const size_t n = std::min<size_t>(res.size(), i.results.size());
    for (size_t k = 0; k < n; ++k)
        i.results[k] = {static_cast<uint8_t>(res[k].proto), static_cast<uint8_t>(res[k].outcome),
                        static_cast<uint16_t>(res[k].mv < 0 ? 0 : res[k].mv)};
    i.num_results = static_cast<uint8_t>(n);
    return i;
}

// Streams the captured samples as 0x8B frames behind the response; waits for IN queue room like
// the screenshot streamer so no frame overwrites an unsent one.
void Remote::stream_ripple(uint8_t seq) {
    const RippleBuf &samples = ripple_buf();
    for (size_t off = 0; off < samples.size(); off += remote::kRippleChunk) {
        const uint32_t t0 = systick::millis();
        while (usb::tx_free() < kStreamMinFree) {
            usb::poll();
            if (systick::millis() - t0 > kStreamTimeoutMs) {
                K2LOG("[RMT] ripple stream stalled\n");
                return;
            }
        }
        std::array<uint8_t, remote::kFrameSize> frame;
        const size_t n = std::min(remote::kRippleChunk, samples.size() - off);
        remote::build_ripple_frame(frame, seq, static_cast<uint16_t>(off),
                                   std::span<const uint16_t>(samples.data() + off, n));
        usb::send_report(frame.data());
    }
}

#if K2_SCREENSHOT
bool Remote::screenshot_enabled() { return true; }   // built in: always allowed (no Settings switch since 2026-12-05)

remote::Status Remote::screenshot() {
    if (shot_pending_ || capture_busy()) return remote::Status::Busy;
    shot_pending_ = true;
    if (shot_want_cdc_ && usb::cdc_ready())
        shot_transport_ = shot_want_packed_ ? remote::kShotViaCdcBulk : remote::kShotViaCdc;
    else
        shot_transport_ = remote::kShotViaHid;
    shot_strip_rows_ = ui_.capture_needs_scratch() ? 1 : kScreenStripRows;
    return remote::Status::Ok;
}
#else
bool Remote::screenshot_enabled() { return false; }

remote::Status Remote::screenshot() { return remote::Status::UnknownCmd; }
#endif

remote::ScreenInfo Remote::screen_info() {
    remote::ScreenInfo i;
    i.strip_rows = shot_strip_rows_;
    i.num_strips = static_cast<uint8_t>(240 / shot_strip_rows_);
    i.transport = shot_transport_;
    return i;
}

bool Remote::log_enabled() { return usb::log_enabled(); }

void Remote::set_log(bool on) {
    if (!on) K2LOG("[RMT] log off\n");
    usb::log_enable(on);
    if (on) K2LOG("[RMT] log on\n");
}

}  // namespace k2

void k2::usb::on_remote_report(const uint8_t *buffer, uint16_t length, Route route) {
    if (k2::g_instance) k2::g_instance->enqueue(buffer, length, route);
}

uint8_t k2::usb::remote_free() { return k2::g_instance ? k2::g_instance->free_slots() : 0; }

// The one handle_request<Remote>: http_server.cpp (built without LTO for the .mode_net overlay)
// declares it extern instead of carrying its own 4 KB copy.
template bool k2::remote::handle_request<k2::Remote>(std::span<const uint8_t>, k2::Remote &,
                                                     std::span<uint8_t, k2::remote::kFrameSize>);
