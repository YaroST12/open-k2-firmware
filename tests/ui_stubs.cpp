// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host stand-ins for the drivers the real Ui and capture code call (FUSB302, power monitor, USB,
// SysTick), so tests can drive src/ui/ui.cpp and src/ui/capture.cpp unchanged. They share the k2::
// signatures of the real drivers; a signature change breaks this file at compile time.
#include "k2/core/port_cable.hpp"
#include <cstdlib>
#include <memory>
#include <string_view>
#include "ramdisk.hpp"
#include "ramflash.hpp"
#include "k2/core/fs.hpp"
#include "k2/core/fmt.hpp"
#include "k2/core/strpack.hpp"
#include "ui_stubs.h"
#include "k2/core/eekeep.hpp"
#include "k2/core/loop_guard.hpp"
#include "k2/chargertest/charger_journal_hw.hpp"
#include "k2/fastcharge/fctrig.hpp"
#include "k2/fastcharge/svooc_trig.hpp"
#include "k2/pd/link.hpp"
#include "k2/pd/pd_ccmode.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/power_source.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/core/scratch.hpp"
#include "k2/core/rd_comeback.hpp"
#include "k2/core/rescan.hpp"
#include "k2/core/survey.hpp"
#include "k2/twin/twin_hw.hpp"
#include "k2/pdstress/journal_hw.hpp"
#include "k2/pdstress/pdstress_store_hw.hpp"
#include "k2/pd/diag_live.hpp"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/core/version.hpp"
#include "k2/core/fw_id.hpp"
#include "k2/core/bootinfo_hw.hpp"
#include "k2/core/trace_hid_hw.hpp"
#include "k2/loopprobe/loop_probe_hw.hpp"
#include "k2/battery/battery_hw.hpp"
#include "k2/guard/guard_hw.hpp"
#include "k2/core/held.hpp"
#include "k2/core/lim_comeback.hpp"
#include "k2/core/memstat.hpp"
#include "k2/core/hw_revision.hpp"
#include "k2/core/device_serial.hpp"
#include "k2/core/idle_hw.hpp"

StubState::StubState() { k2::held::reset(); }
StubState g_stub;

namespace k2 {

namespace device_serial {
std::uint32_t value() { return g_stub.serial; }
}  // namespace device_serial

namespace hw_revision {
Info current() { return {0x11, power::Chip::Ina226, true, 3}; }
std::string_view text() { return "Q6.03"; }
}  // namespace hw_revision

extern const char kGitHash[] = "v1-test-3-gabc1234";

// K2_WORLD_STUBS: the world-replay test (tests/test_world_replay.cpp) links the real FUSB302 and power-monitor drivers and
// its own clock, ADC and USB log (tests/world_sim.cpp), so those stand-ins are left out of its copy of this file.
#ifndef K2_WORLD_STUBS
namespace systick {
uint32_t millis() { return g_stub.ms++; }
uint32_t micros() { return g_stub.ms * 1000; }
void delay_ms(uint32_t ms) { g_stub.ms += ms; g_stub.delays_ms += ms; if (g_stub.delay_hook) g_stub.delay_hook(); }
}  // namespace systick
#endif

namespace link {
#ifndef K2_WORLD_SVOOC   // the SuperVOOC world keeps the cause too (its probe_now reports it to the trigger's guards)
void set_inline_mode(bool on, pd::InlineCause) { g_stub.link_inline = on; }
#endif
int own_ma() { return usb::configured() ? 0 : pd::kSelfSupplyAllowanceMa; }
Reason inline_now() {
    Probe p;
    p.pd_active = g_stub.caps.valid && g_stub.caps.active_cc != 0;
    p.cc_active = g_stub.caps.active_cc != 0;
    p.sticky_inline = g_stub.link_inline;
    p.vbus_known = p.current_known = g_stub.pm_online;
    p.vbus_mv = g_stub.pm.vbus_mv;
    p.current_ma = g_stub.pm.current_ma;
    return inline_reason(p);
}
bool silent_caps_only_now() {
    Probe p;
    p.pd_active = g_stub.caps.valid && g_stub.caps.active_cc != 0;
    p.cc_active = g_stub.caps.active_cc != 0;
    p.sticky_inline = g_stub.link_inline;
    p.vbus_known = p.current_known = g_stub.pm_online;
    p.vbus_mv = g_stub.pm.vbus_mv;
    p.current_ma = g_stub.pm.current_ma;
    return silent_caps_only(p);
}
}  // namespace link

// A dark source the wake brought back (ra_dark): caps, VBUS and the 5 V contract as before the Ra blink. Shared by the fusb302 and rescan stubs.
static void ra_source_back() {
    g_stub.ra_back = false; g_stub.caps = g_stub.ra_held_caps; g_stub.pm.vbus_mv = g_stub.unit_vbus_mv;
    g_stub.sink.state = k2::pd::SinkState::Ready; g_stub.sink.result = k2::pd::SinkResult::Ok; g_stub.sink.mv = 5000; g_stub.sink.pos = 1;
    g_stub.sink.held = g_stub.sink.auto_hold = true;   // the driver's own PDO 1 answer under the run's Rd (pd::auto_own_hold)
}
#ifndef K2_WORLD_STUBS
namespace fusb302 {
const pd::SourceCaps& caps() { return g_stub.caps; }
std::uint32_t rx_count() { return g_stub.caps.rx_count; }
pd::fusberr::Counters error_counts() { return g_stub.fusb_err; }
pd::VconnFault vconn_fault() { return g_stub.vconn_fault; }
const pd::Emarker& emarker() { return g_stub.em; }
const pd::CableLimits& physical_cable() { return g_stub.cable_limits; }
const pd::Revision& source_revision() { return g_stub.source_revision; }
uint8_t device_id() { return 0x92; }
uint8_t active_cc() { return g_stub.cc; }
bool self_powered() { return g_stub.self_powered || g_stub.pin != 0; }
std::uint8_t pin_rd() { return g_stub.pin != 0 ? g_stub.pin : (g_stub.self_powered ? 2 : 0); }
LineTrial line_trial() { return {g_stub.trial_line, g_stub.trial_moves, g_stub.trial_live, g_stub.trial_cut}; }
bool rd_inherited() { return g_stub.rd_inherited; }
void self_power_release() { g_stub.rd_releases++; g_stub.rd_inherited = false; }
const pd::VdmInfo& vdm() { return g_stub.vdm; }
const pd::VdmInfo& sink_vdm() { return g_stub.sink_vdm; }
const pd::AppleInfo& apple_info() { return g_stub.apple; }
bool apple_armed() { return g_stub.apple.valid && g_stub.apple.why == pd::AppleWhy::Running; }
bool answers_sop() { return true; }
usblink::Link usb_link(std::int32_t, std::int32_t) { return g_stub.ul; }
bool cable_thunderbolt() { return g_stub.cable_tb; }
emk_variant::Answered cable_answered() { return g_stub.cable_ans; }
raclass::PullDown pull_down() { return g_stub.pull_down; }
bool presence_start() { g_stub.presence_probes++; g_stub.probe_left = g_stub.probe_steps; return true; }
raclass::PullDown presence_verdict() { return g_stub.presence; }
emk_attached::ReadInfo last_cable_read() { return g_stub.cable_read; }
void rescan() { g_stub.rescans++; }
bool rescan_running() { return false; }
void set_inline(bool on, bool) { g_stub.inl = on; }
bool inline_mode() { return g_stub.inl; }
bool sink_downstream() { return g_stub.inl || g_stub.sink_downstream; }
void set_wait_kind(k2::raguard::WaitKind kind) {
    g_stub.wait_kind = kind;
    if (kind == k2::raguard::WaitKind::DualRolePort) g_stub.drp_seen = true;
    else if (kind == k2::raguard::WaitKind::NoSource || kind == k2::raguard::WaitKind::ChargerWaiting) g_stub.drp_seen = false;
}
k2::raguard::WaitKind wait_kind() { return g_stub.wait_kind; }
bool source_is_drp() {
    return g_stub.source_is_drp || g_stub.drp_seen ||
           (g_stub.caps.valid && g_stub.caps.num_pdos && k2::pd::id_pdo_drp(g_stub.caps.pdos[0].raw));
}
bool caps_this_attach() { return g_stub.caps_this_attach; }
void new_source() { g_stub.new_sources++; }
void clear_source() { g_stub.clear_sources++; g_stub.caps.num_pdos = 0; }
static void set_rd(bool on);
// The modelled Ra driver's source drops off the way the Ra's own detach drops it (ra_set below) and comes back on the next Rd.
bool cc_detach() {
    if (g_stub.inl || g_stub.pin != 0) return false;
    g_stub.cc_detaches++;
    if (g_stub.model_ra && g_stub.ra_detach && g_stub.caps.active_cc != 0) {
        g_stub.ra_back = true; g_stub.ra_held_caps = g_stub.caps;
        if (g_stub.pm.vbus_mv > 0) g_stub.unit_vbus_mv = g_stub.pm.vbus_mv;
        g_stub.caps = {}; g_stub.sink = {};
        if (!g_stub.ra_unseen) g_stub.pm.vbus_mv = 0;
        set_rd(false);
    }
    return true;
}
const pd::Contract& contract() { return g_stub.contract; }
std::uint32_t request_period_ms() { return g_stub.req_period_ms; }
std::uint32_t typec_ma() { return g_stub.typec_ma_val; }
bool pd_traffic() { return g_stub.pd_traffic; }
bool pd_seen_attach() { return g_stub.pd_seen_attach; }
pd::OverLoadFacts over_load_facts() { return g_stub.ol_facts; }
void legacy_only(bool) {}
static emkra::Ctx ra_ctx() {
    const pd::SinkStatus& s = g_stub.sink;
    emkra::Ctx c;
    c.inline_sink = g_stub.inl;
    c.contract = s.state != pd::SinkState::Idle && s.state != pd::SinkState::Failed;
    c.self_hold = pd::auto_own_hold(s) || pd::run_left_hold(s, g_stub.run_left);
    c.busy = g_stub.survey.running() && g_stub.reread_st.state == pd::RereadState::Running;   // the driver's rule: the survey's wire read is busy
    return c;
}
static void set_rd(bool on);
bool ra_allowed(bool take_over) {
    if (g_stub.ra_on) return true;
    if (g_stub.model_ra) {
        emkra::Ctx ctx = ra_ctx();
        if (take_over && pd::plain_5v(g_stub.sink)) ctx.self_hold = true;
        g_stub.ra_why = emkra::check(ctx);
        if (g_stub.ra_why != emkra::Refuse::None) return false;
    }
    return !g_stub.ra_refuse && !g_stub.inl;
}
bool ra_set(bool on, bool take_over) {
    if (on == g_stub.ra_on) return true;
    if (on && !ra_allowed(take_over)) return false;
    if (on && g_stub.model_ra && g_stub.ra_detach && g_stub.caps.active_cc != 0 && !g_stub.self_powered && g_stub.pin == 0) {
        g_stub.ra_detaches++; g_stub.ra_back = true; g_stub.ra_held_caps = g_stub.caps;
        if (g_stub.pm.vbus_mv > 0) g_stub.unit_vbus_mv = g_stub.pm.vbus_mv;
        g_stub.caps = {}; g_stub.sink = {};
        if (!g_stub.ra_unseen) g_stub.pm.vbus_mv = 0;
        set_rd(false);   // detach_reset drops the Rd (the run's intent comes back with the next rd_for_run(true))
        g_stub.rd_off_t0 = g_stub.clock ? *g_stub.clock : 0;
    }
    g_stub.ra_on = on; (on ? g_stub.ra_ons : g_stub.ra_offs)++;
    if (!on) g_stub.ra_run = false;
    g_stub.force_line = on ? 2 : g_stub.force_line;   // like the firmware: the attach scan is forced to CC2, only set_force_line(0) frees it
    return true;
}
// The Ra mode on an attached source: no detach (ra_detaches stays), the source must sit on CC2.
bool ra_set_attached() {
    if (g_stub.ra_on) return true;
    if (g_stub.model_ra) {
        g_stub.ra_why = emkra::check_attached(ra_ctx(), g_stub.caps.active_cc);
        if (g_stub.ra_why != emkra::Refuse::None) return false;
    } else if (g_stub.ra_refuse || g_stub.inl) {
        return false;
    }
    g_stub.ra_on = true; g_stub.ra_ons++; g_stub.ra_attached_ons++;
    g_stub.force_line = 2;
    return true;
}
bool ra_active() { return g_stub.ra_on; }
bool ra_port() { return g_stub.ra_on && g_stub.ra_port; }
std::uint8_t ra_one_wire() { return g_stub.ra_on ? g_stub.one_wire : std::uint8_t(0); }
emkra::Refuse ra_refusal() { return g_stub.model_ra ? g_stub.ra_why : g_stub.inl ? emkra::Refuse::Inline : g_stub.ra_refuse ? emkra::Refuse::Contract : emkra::Refuse::None; }
void ra_run_own() { if (g_stub.ra_on) { g_stub.ra_owned++; g_stub.ra_run = true; } }   // a run takes the Ra mode over (it survives the unit detaches)
void ra_run_release() { g_stub.ra_run = false; }
void run_left_mark() { g_stub.run_left = true; }
void set_force_line(std::uint8_t line) { g_stub.force_line = line; }
void set_idle_wake(bool on) { g_stub.idle_wake = on; }
bool idle_wake() { return g_stub.idle_wake; }
bool chain_settled() { return false; }
bool chain_answered() { return false; }
bool hold_unanswered() { return false; }
bool vdm_chain_active() { return g_stub.xiaomi_chain; }
const pd::vauth::Chain& vendor_login() { static const pd::vauth::Chain none; return none; }
bool vendor_pending() { return false; }
bool vendor_busy() { return g_stub.vendor_busy; }
void set_run_owner(bool on) { g_stub.run_owner = on; }
bool run_owner() { return g_stub.run_owner; }
pd::CmdDetach cmd_detach(pd::CmdDetachFacts f) {
    g_stub.cmd_detaches++;
    f.busy = f.busy || g_stub.run_owner;
    return pd::cmd_detach_verdict(f);
}
void rd_glitch_begin() {
    if (g_stub.ra_ons_at_glitch < 0) { g_stub.ra_ons_at_glitch = g_stub.ra_ons; g_stub.ra_on_at_glitch = g_stub.ra_on; }
    g_stub.glitch_begins++;
}
void rd_glitch_end() { g_stub.glitch_ends++; }
bool rd_gap_begin(std::uint32_t max_ms) { rd_glitch_begin(); g_stub.gap_begins++; g_stub.gap_max_ms = max_ms; return true; }
void rd_gap_end() { g_stub.gap_ends++; rd_glitch_end(); }
static void set_rd(bool on) {
    if (!on && g_stub.rd_run) g_stub.rd_off_t0 = g_stub.clock ? *g_stub.clock : 0;
    if (on != g_stub.rd_run) {
        if (on && g_stub.ra_at_first_rd < 0) g_stub.ra_at_first_rd = g_stub.ra_on ? 1 : 0;
        g_stub.rd_run = on; g_stub.rd_run_changes++;
    }
}
bool rd_for_run(bool on) {
    if (on && g_stub.inl) return false;
    if (on) g_stub.run_left = false;
    if (!on) ra_set(false);   // the Ra mode goes with the run, as in src/drivers/fusb302.cpp
    set_rd(on);
    // A run that ended detached left the source dark (no Rd is presented at the run's end): the next START's Rd brings it back with its
    // caps and a 5 V contract, as a cold charger answers the Rd.
    if (on && g_stub.unit_dark && !g_stub.inl) {
        g_stub.unit_dark = false;
        g_stub.pm.vbus_mv = g_stub.unit_vbus_mv;
        if (g_stub.caps.valid && !g_stub.caps.num_pdos) g_stub.caps = g_stub.unit_caps;   // START forgot the stale list (clear_source): the charger lists it again
        g_stub.sink.state = k2::pd::SinkState::Ready; g_stub.sink.result = k2::pd::SinkResult::Ok; g_stub.sink.mv = 5000; g_stub.sink.pos = 1;
    }
    if (on && g_stub.ra_back && !g_stub.ra_dark && !g_stub.ra_unseen) {   // the detached source sees the Rd again and announces itself
        const bool gap_ok = !g_stub.needs_gap || (g_stub.clock && *g_stub.clock - g_stub.rd_off_t0 >= k2::pd::kRdOffGapMs);
        if (g_stub.needs_gap && !gap_ok) g_stub.rd_on_while_gap++;
        if (gap_ok) {
            ra_source_back();
            if (g_stub.ra_on && g_stub.spoof_on && !g_stub.no_ask) { g_stub.spoof_requests++; g_stub.spoof_replies++; }   // it attaches and asks the cable: the presented one answers
        }
    }
    return true;
}
void rd_for_run_pause() { set_rd(false); g_stub.rd_pauses++; }   // keeps the Ra mode, like the firmware's pause
// A detach drops the source's output, an attach brings it back with a 5 V contract (model_units, on by default), so a unit
// takes the 300 ms dark hold of the real thing instead of the 10 s bound a source that never goes dark would cost.
void unit_detach() {
    set_rd(false); g_stub.unit_detaches++; g_stub.legacy_attach = false;   // a unit detach keeps the Ra mode of a run
    g_stub.unit_dark = g_stub.model_units;
    if (g_stub.model_units) {
        if (g_stub.caps.num_pdos) g_stub.unit_caps = g_stub.caps;
        if (g_stub.pm.vbus_mv > 0) g_stub.unit_vbus_mv = g_stub.pm.vbus_mv;
        g_stub.pm.vbus_mv = 0; g_stub.sink = {};
        if (g_stub.mi_svid) g_stub.xm = {};
    }
}
void try_other_line_once() {}
bool cmd_detached() { return g_stub.cmd_detached; }
bool list_left() { return g_stub.list_left; }
void unit_attach(bool legacy) {
    g_stub.cmd_detached = false;
    g_stub.unit_dark = false;
    const bool gap = !g_stub.rd_run;   // the Rd had been off: the source saw a clean detach
    if (!g_stub.inl) set_rd(true);
    // A dark source (ra_dark) wakes for a plain Rd after a gap with no Ra mode, like `pd attach` on hardware 2026-11-29, and for nothing
    // else: neither the CC cycle nor an immediate Rd while the Rd stays presented did. ra_deaf: not even that.
    if (g_stub.ra_back && g_stub.ra_dark && !g_stub.ra_on && gap && !g_stub.ra_deaf) { g_stub.ra_wakes++; ra_source_back(); }
    g_stub.unit_attaches++; g_stub.legacy_attach = legacy;
    if (!legacy && g_stub.unit_asks && g_stub.ra_on && g_stub.spoof_on && !g_stub.no_ask) { g_stub.spoof_requests++; g_stub.spoof_replies++; }
    if (g_stub.model_units && !(g_stub.ra_back && (g_stub.ra_dark || g_stub.ra_unseen))) {
        g_stub.pm.vbus_mv = g_stub.unit_vbus_mv;
        if (!legacy && g_stub.one_wire == 1 && g_stub.ra_on) return;   // Ra on the cable's only wire: VBUS (an A port), never a contract
        if (!legacy) { g_stub.sink.state = k2::pd::SinkState::Ready; g_stub.sink.result = k2::pd::SinkResult::Ok; g_stub.sink.mv = 5000; g_stub.sink.pos = 1; }
        if (!legacy && g_stub.mi_svid) { g_stub.sink.xiaomi_svid = true; g_stub.sink.xiaomi_authed = g_stub.mi_authed; g_stub.xm = g_stub.mi_xm; }
    }
}
// A self-powered unit boundary: Rd and VBUS untouched; a Pd hold brings the 5 V contract back at once.
void unit_hold(bool legacy) {
    g_stub.unit_holds++; g_stub.legacy_attach = legacy;
    if (g_stub.model_units && !legacy) { g_stub.sink.state = k2::pd::SinkState::Ready; g_stub.sink.result = k2::pd::SinkResult::Ok; g_stub.sink.mv = 5000; g_stub.sink.pos = 1; }
}
bool rd_for_run_on() { return g_stub.rd_run; }
bool reread_own_hold() { return g_stub.reread_hold; }
void reread_take_over() { g_stub.reread_take_overs++; }
const pd::RereadStatus& reread_status() { return g_stub.reread_st; }
bool reread_start(std::uint8_t, bool) { g_stub.reread_starts++; return g_stub.reread_start_ok; }
std::uint8_t idle_wake_line() { return g_stub.idle_wake_hold; }
std::uint8_t floating_cc() { return g_stub.floating_cc; }
std::int32_t open_cc_mv(std::uint8_t line) { return line >= 1 && line <= 2 ? g_stub.open_cc_mv[line - 1] : -1; }
bool rp_on_line() { return false; }
bool own_rd() { return g_stub.rd_run || g_stub.self_powered || g_stub.pin != 0; }
void attach_scan() {}
void service() {
    if (g_stub.rd_run && g_stub.vbus_on_rd) { g_stub.pm.vbus_mv = 5000; g_stub.pm_after_rd = true; }
}
// A Legacy attach that never falls back (pd_chatter): the charger keeps talking PD, so the unit ends as "blocked by PD".
std::uint32_t pd_quiet_ms() { return g_stub.pd_chatter && g_stub.legacy_attach ? 0 : UINT32_MAX; }
std::uint32_t pd_fresh_ms() { return UINT32_MAX; }
pd::TriggerRefusal trigger_refusal() { return g_stub.trig_refusal; }
const pd::SinkCapsSeen& sink_caps() { return g_stub.sink_seen; }
pd::IqRefusal interrogate_start(const pd::IqFacts& f) {
    if (g_stub.iq_refusal != pd::IqRefusal::None) return g_stub.iq_refusal;
    if (g_stub.iq_running) return pd::IqRefusal::Running;
    if (!f.inline_link && !g_stub.link_inline && !g_stub.inl) return pd::IqRefusal::NotInline;
    if (f.busy) return pd::IqRefusal::Busy;
    if (f.self_powered || g_stub.self_powered) return pd::IqRefusal::SelfPowered;
    if (!f.confirmed) return pd::IqRefusal::NeedConfirm;
    g_stub.iq_starts++;
    g_stub.iq_running = true;
    g_stub.iq_status.phase = pd::IqPhase::Ask;
    return pd::IqRefusal::None;
}
void interrogate_abort() {
    g_stub.iq_aborts++;
    g_stub.iq_running = false;
    g_stub.iq_status.phase = pd::IqPhase::Aborted;
    g_stub.iq_status.why = pd::IqWhy::Stopped;
}
bool interrogate_running() { return g_stub.iq_running; }
const pd::IqStatus& interrogate_status() { return g_stub.iq_status; }
pd::LimRefusal limit_arm(const pd::LimConfig& cfg, const pd::LimFacts& f, bool seed) {
    g_stub.lim_arms++;
    g_stub.lim_arm_cfg = cfg;
    g_stub.lim_arm_mw = cfg.limit_mw;
    g_stub.lim_arm_seeded = seed;
    g_stub.lim_arm_resets = g_stub.hard_resets;   // the link resets the arm came after
    if (g_stub.lim_refusal != pd::LimRefusal::None) return g_stub.lim_refusal;
    const pd::LimRefusal why = pd::lim_gate(f, cfg);
    if (why != pd::LimRefusal::None) return why;
    g_stub.lim = {};
    g_stub.lim.state = pd::LimState::Armed;
    g_stub.lim.cfg = cfg;
    g_stub.lim.limit_mw = cfg.limit_mw;
    return pd::LimRefusal::None;
}
pd::LimRefusal limit_arm(std::uint32_t mw, const pd::LimFacts& f, bool seed) {
    return limit_arm(pd::lim_config_watts(mw), f, seed);
}
void limit_disarm() {
    g_stub.lim_offs++;
    g_stub.lim.state = pd::LimState::Off;
    g_stub.lim.why = pd::LimWhy::User;
}
bool limit_armed() { return g_stub.lim.state != pd::LimState::Off; }
bool limit_holds_sink() {
    return g_stub.lim_held || g_stub.lim.state == pd::LimState::Injected || g_stub.lim.state == pd::LimState::Limited;
}
bool far_sink_seen() { return g_stub.far_sink; }
bool limit_seed_ready() { return g_stub.far_sink; }
const pd::LimStatus& limit_status() { return g_stub.lim; }
bool listen_active() { return g_stub.listen_on; }
void feed(uint8_t, uint16_t, std::span<const uint8_t>) {}
pd::Err sink_request(const pd::Choice& c, bool confirmed, bool over_load) {
    g_stub.requests++;
    g_stub.last_choice = c;
    g_stub.last_confirmed = confirmed;
    g_stub.last_over_load = over_load;
    if (g_stub.vbus_ceiling_mv > 0 && g_stub.request_err == pd::Err::Ok && c.pos >= 1 && c.pos <= g_stub.caps.num_pdos) {
        const std::int32_t want = c.mv ? c.mv : g_stub.caps.pdos[c.pos - 1].max_mv;
        g_stub.pm.vbus_mv = g_stub.pm_fast_mv = std::min(want, g_stub.vbus_ceiling_mv);
        g_stub.pm_fast_set = true;
        g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.result = pd::SinkResult::Ok;   // the contract is the one asked for
        g_stub.sink.pos = c.pos; g_stub.sink.mv = static_cast<std::uint16_t>(want); g_stub.sink.held = true;
        if (g_stub.accept_requests) g_stub.sink.accept_at++;   // the source's Accept: PD Spec's fixed steps read it as the answer (a run that finishes)
    }
    return g_stub.request_err;
}
void sink_release() {
    g_stub.releases++;
    if (g_stub.vbus_ceiling_mv > 0) {
        g_stub.pm.vbus_mv = g_stub.pm_fast_mv = 5000; g_stub.pm_fast_set = true;
        g_stub.sink.pos = 1; g_stub.sink.mv = 5000; g_stub.sink.held = false;
    }
}
bool sink_hard_reset(bool lab_inline) {
    if (g_stub.hard_reset_refuses) return false;
    g_stub.hard_resets++;
    if (lab_inline) g_stub.lab_hard_resets++;
    if (g_stub.hr_asks && g_stub.ra_on && g_stub.spoof_on) { g_stub.spoof_requests++; g_stub.spoof_replies++; }   // the restarted source asks the cable again
    if (g_stub.ra_unseen && g_stub.ra_back && !g_stub.ra_deaf) ra_source_back();   // the source restarts and announces itself
    return true;
}
bool sink_soft_reset() { g_stub.ps_soft_resets++; return g_stub.ps_soft_reset_ok; }
void sink_keepalive_silence(pd::KaSilence k) { g_stub.ka_silence = k; }
void sink_in_use() { g_stub.in_use_calls++; }
void sink_set_cap(std::uint32_t mv) { g_stub.sink_cap = mv; }
void sink_vbus(std::int32_t mv) { g_stub.sink_vbus = mv; }
const pd::SinkStatus& sink_status() { return g_stub.sink; }
const pd::XiaomiTrace& xiaomi_trace() { return g_stub.xm; }
pd::Err epr_info_request(bool force) { g_stub.epr_info_asks++; g_stub.epr_info_forced = force; return g_stub.epr_info_err; }
const pd::SourceCaps& epr_info_list() { return g_stub.epr_info_caps; }
bool get_source_caps(bool confirmed) {
    if (g_stub.inl) return false;   // the real driver refuses inline, confirmed or not
    g_stub.getcaps++; g_stub.last_confirmed = confirmed;
    if (g_stub.ra_unseen && g_stub.ra_back && !g_stub.ra_deaf) ra_source_back();   // it answers with its caps; the K2 takes the 5 V contract again
    return true;
}
pd::Err refresh_source_caps() { g_stub.refresh_asks++; return g_stub.refresh_err; }
pd::Err request_pps_status() { return pd::Err::Busy; }
pd::Err request_source_cap_ext() { ++g_stub.sce_asks; return pd::Err::Ok; }   // sent; the stub source never answers (the engine gives up after its attempts)
pd::Err request_revision() { return pd::Err::Ok; }   // sent; the stub source never answers (the engine waits kRevisionMs)
const pd::PpsAnswer& pps_answer() {
    static const pd::PpsAnswer a{};
    return a;
}
std::uint32_t caps_count() { return g_stub.caps.rx_count; }
bool caps_after_skedb() { return false; }
bool legacy_only_active() { return g_stub.legacy_active; }
pd::BusyWhy busy_why() { return g_stub.legacy_active ? pd::BusyWhy::Legacy : g_stub.busy; }
bool identify_start(bool confirmed) {
    if (g_stub.inl) return false;   // the real driver refuses inline even with a confirm
    g_stub.identifies++; g_stub.last_confirmed = confirmed; return g_stub.identify_ok;
}
void identify_abort() {}
bool probe_start(bool, unsigned asks) { g_stub.probes++; g_stub.probe_asks = asks; return g_stub.probe_ok; }
void probe_abort() {}
const pd::ProbeStatus& probe_status() { return g_stub.probe; }
const pd::ExtInfo& ext() { return g_stub.ext; }
const pd::SourceReadout& source_readout() { return g_stub.asked; }
std::uint8_t source_status_rx() { return g_stub.status_rx; }
std::uint8_t source_gen() { return 0; }
const pd::IdStatus& identify_status() { return g_stub.ident; }
bool identify_current() { return g_stub.ident_current; }
bool identify_sink() {
    return g_stub.ident_current && (!g_stub.ident_source || g_stub.self_powered || pd::id_sink_side(g_stub.ident));
}
const pd::Identity& identify_identity() { return g_stub.ident_identity; }
const pd::ExtInfo& identify_ext() { return g_stub.ident_ext; }
std::span<const std::uint16_t> identify_svids() { return {g_stub.ident_svids.data(), g_stub.ident_num_svids}; }
bool identify_busy() { return g_stub.ident_wait || g_stub.ident.state == k2::pd::IdState::Running; }
bool identify_alone_active() { return g_stub.ident_alone_active; }
bool read_emarker(bool confirmed, pd::EmarkerMode mode) {
    g_stub.scans++;
    g_stub.scan_confirmed = confirmed;
    g_stub.last_scan_mode = mode;
    if (g_stub.on_scan) g_stub.on_scan();
    return g_stub.scan_result;
}
bool cable_scan_full(bool confirmed) {
    g_stub.full_scans++;
    return read_emarker(confirmed, pd::EmarkerMode::Vconn);
}
bool cable_scan_start(bool full) {
    if (full) g_stub.full_scans++;
    g_stub.scans++;
    g_stub.scan_confirmed = false;
    g_stub.last_scan_mode = pd::EmarkerMode::Vconn;
    if (g_stub.on_scan) g_stub.on_scan();
    g_stub.scan_live = true;
    g_stub.scan_left = g_stub.scan_steps;
    return true;
}
emk_scan::State cable_scan_poll() {
    if (!g_stub.scan_live) return emk_scan::State::Off;
    if (g_stub.scan_left > 0) { g_stub.scan_left--; return emk_scan::State::Running; }
    return emk_scan::State::Done;
}
emk_scan::Cut cable_scan_cut() { return g_stub.scan_cut; }
bool cable_scan_finish() {
    if (!g_stub.scan_live) return false;
    g_stub.scan_live = false;
    if (!g_stub.scan_result) g_stub.probe_left = g_stub.probe_steps;
    return g_stub.scan_result;
}
bool ra_probe_running() {
    if (g_stub.probe_left <= 0) return false;
    g_stub.probe_left--;
    return true;
}
bool cable_gap_start(std::uint32_t) { return false; }
bool cable_gap_running() {
    if (g_stub.gap_left <= 0) return false;
    g_stub.gap_left--;
    return true;
}
const cable_full::Full& cable_extra() { return g_stub.cable_full; }
bool cable_retry_start(bool direct) {
    g_stub.retry_starts++;
    g_stub.retry_direct = direct;
    if (!g_stub.retry_start_ok) return false;
    g_stub.retry_state = emk_retry::State::Running;
    return true;
}
emk_retry::State cable_retry_poll() { return g_stub.retry_state; }
std::uint16_t cable_retry_tries() { return 7; }
bool cable_retry_running() { return g_stub.retry_state != emk_retry::State::Off; }
bool cable_retry_finish() {
    if (g_stub.retry_state != emk_retry::State::Found) return false;
    g_stub.retry_finishes++;
    g_stub.retry_state = emk_retry::State::Off;
    g_stub.scan_result = true;
    return true;
}
void cable_retry_stop() {
    if (g_stub.retry_state != emk_retry::State::Off) g_stub.retry_stops++;
    g_stub.retry_state = emk_retry::State::Off;
}
std::uint32_t cable_seq() { return g_stub.cable_seq; }
std::uint32_t session() { return g_stub.session; }
void sink_cc(std::int32_t, std::int32_t) {}
}  // namespace fusb302
#endif

#ifndef K2_WORLD_STUBS   // the world links the real src/core/rd_comeback.cpp (its reboot world boots through it)
namespace rdcomeback {
bool pending() { return false; }
const rdintent::Intent& found() { return g_stub.rdc_found; }
bool planned_reattach() { return rdintent::planned_reattach(g_stub.rdc_found.kind); }
void set_run_cable(ctcable::Choice cable) { g_stub.rdc_run_cable = cable; g_stub.rdc_run_sets++; }
void drop_identity() { g_stub.rdc_drops++; }
bool begin_reattach(ctcable::Choice cable) {
    g_stub.rdc_begins++;
    g_stub.rdc_begin_cable = cable;
    return g_stub.rdc_begin_ok;
}
void end_reattach() { g_stub.rdc_ends++; }
bool begin_rescan(ctcable::Choice) { g_stub.rdc_rescan_begins++; return g_stub.rdc_rescan_ok; }
bool rescan_landing() { return g_stub.rdc_rescan_landing; }
}  // namespace rdcomeback
#endif

namespace idle_hw {
// The Display page reads and writes the idle settings; the real glue (src/core/idle_hw.cpp) also drives the hardware.
static idle::Machine g_idle;
const idle::Config &config() { return g_idle.config(); }
void set_config(const idle::Config &c) { g_idle.set_config(c); }
}  // namespace idle_hw

namespace rescan {
// The page's Refresh goes through here; the stub answers what the test set and counts the asks (the real one decides on the
// sink, the link and the marker: tests/test_rescan_bridge.cpp).
Result request() {
    g_stub.rescan_requests++;
    if (g_stub.rescan_result == Result::Passive || g_stub.rescan_result == Result::Cycled) g_stub.rescans++;
    return g_stub.rescan_result;
}
void poll() {}
bool active() { return false; }
bool present(ctcable::Choice c) { g_stub.rescan_presents++; g_stub.rescan_present_cable = c; return g_stub.rescan_present_ok; }
bool emarker_cycle() { g_stub.emk_cycles++; return g_stub.emk_cycle_ok; }
}  // namespace rescan

#ifndef K2_WORLD_STUBS   // the worlds link the real src/core/survey.cpp
namespace survey {
// The page's Refresh starts the survey and the Connection page reads its table; the real runner is core/survey.cpp.
void on_refresh(rescan::Result r, bool) { g_stub.survey_refreshes++; g_stub.survey_last = r; }
void on_link_reset() { g_stub.survey_link_resets++; }
bool user_asked() { return false; }
void poll(bool, pd::SvWhy, bool, bool) {}
bool vendor_open() { return false; }
bool sop_quiet() { return g_stub.sop_quiet; }
const pd::Survey& state() { return g_stub.survey; }
bool running() { return g_stub.survey.running(); }
// The real one aborts the wire read (the driver's Reread stops at once) and abandons the table's run.
bool cancel_for_start() {
    if (!g_stub.survey.running()) return false;
    g_stub.survey_cancels++;
    if (g_stub.reread_st.state == pd::RereadState::Running) g_stub.reread_st.state = pd::RereadState::Aborted;
    g_stub.survey.abandon();
    return true;
}
}  // namespace survey
#endif

namespace storage {
emlib::Result lib_save(const emrec::Record& rec, const emk_quirk::Quirks& quirks) {
    g_stub.lib_saves++;
    if (g_stub.lib_err != emlib::Err::Ok) return {g_stub.lib_err, 0, false};
    for (const emlib::Entry& e : g_stub.lib)
        if (e.rec == rec) return {emlib::Err::Ok, e.seq, true};
    emlib::Entry e;
    e.seq = static_cast<std::uint16_t>(g_stub.lib.empty() ? 1 : g_stub.lib.back().seq + 1);
    e.rec = rec;
    if (!quirks.empty()) g_stub.lib_quirks.emplace_back(e.seq, quirks);
    const char nm[] = "Test-USB2-60W";
    for (std::size_t i = 0; i < sizeof nm; i++) e.name[i] = nm[i];
    g_stub.lib.push_back(e);
    return {emlib::Err::Ok, e.seq, false};
}
bool k2_stub_volume_full = false;   // a test sets it: the volume is down to the journal floor
bool volume_full() { return k2_stub_volume_full; }
emlib::Result lib_save_current() {
    if (g_stub.lib_current) return *g_stub.lib_current;
    const pd::Emarker& em = g_stub.em;
    if (!em.valid || em.num_vdos < 5 || (em.spec_rev != 1 && em.spec_rev != 2))
        return {emlib::Err::Invalid, 0, false};
    return lib_save(emrec::make({em.raw_vdos.data(), 5}, em.spec_rev), {});
}
std::uint16_t lib_find_current() {
    const pd::Emarker& em = g_stub.em;
    if (!em.valid || em.num_vdos < 5 || (em.spec_rev != 1 && em.spec_rev != 2)) return 0;
    const emrec::Record rec = emrec::make({em.raw_vdos.data(), 5}, em.spec_rev);
    for (const emlib::Entry& e : g_stub.lib) {
        if (e.rec == rec) return e.seq;
    }
    return 0;
}
unsigned lib_list(std::span<std::uint16_t> out) {
    unsigned n = 0;
    for (const emlib::Entry& e : g_stub.lib) if (n < out.size()) out[n++] = e.seq;
    return n;
}
bool lib_get(std::uint16_t seq, emlib::Entry& out) {
    ++k2_stub_lib_gets;
    for (const emlib::Entry& e : g_stub.lib) if (e.seq == seq) { out = e; return true; }
    return false;
}
bool lib_get(std::uint16_t seq, emlib::Entry& out, emk_quirk::Quirks& quirks) {
    quirks = {};
    for (const auto& p : g_stub.lib_quirks) if (p.first == seq) quirks = p.second;
    return lib_get(seq, out);
}
emlib::Err lib_remove(std::uint16_t seq) {
    g_stub.lib_removes++;
    if (g_stub.lib_err != emlib::Err::Ok) return g_stub.lib_err;
    for (std::size_t i = 0; i < g_stub.lib.size(); i++)
        if (g_stub.lib[i].seq == seq) { g_stub.lib.erase(g_stub.lib.begin() + static_cast<long>(i)); return emlib::Err::Ok; }
    return emlib::Err::NotFound;
}
emlib::Err lib_rename(std::uint16_t, std::string_view) { return emlib::Err::Ok; }
static void twin_changed(std::uint8_t seq) { g_stub.twin_gen++; twin_hw::live_forget(seq); }   // as storage.cpp's
uint32_t generation() { return static_cast<uint32_t>(g_stub.lib_saves + g_stub.lib_removes + g_stub.twin_gen); }

// The device twin library: g_stub.twins, numbered like the real one (numbers are kept when another twin goes).
unsigned twin_list(std::span<std::uint8_t> out) {
    unsigned n = 0;
    for (const auto& p : g_stub.twins) if (n < out.size()) out[n++] = p.first;
    return n;
}
bool twin_get(std::uint8_t seq, twin::Twin& out) {
    ++k2_stub_twin_gets;
    for (const auto& p : g_stub.twins) if (p.first == seq) { out = p.second; return true; }
    return false;
}
std::uint8_t twin_find(std::uint16_t vid, std::uint16_t pid) {
    if (vid == 0) return 0;
    for (const auto& p : g_stub.twins) {
        if (p.second.vid == vid && p.second.pid == pid) return p.first;
    }
    return 0;
}
twin::Result twin_save(const twin::Twin& in) {   // a new twin takes the lowest free number (twin::Library::next_seq)
    std::uint8_t seq = 1;
    auto at = g_stub.twins.begin();
    for (; at != g_stub.twins.end() && at->first == seq; ++at) seq++;
    g_stub.twins.insert(at, {seq, in});
    twin_changed(seq);
    twin::Result r;
    r.seq = seq;
    return r;
}
twin::Err twin_remove(std::uint8_t seq) {
    for (std::size_t i = 0; i < g_stub.twins.size(); i++)
        if (g_stub.twins[i].first == seq) { g_stub.twins.erase(g_stub.twins.begin() + static_cast<long>(i)); twin_changed(seq); return twin::Err::Ok; }
    return twin::Err::NotFound;
}
twin::Err twin_rename(std::uint8_t, std::string_view) { return twin::Err::Ok; }
}  // namespace storage

}  // namespace k2

// The two twin test hooks are global, like stub_cards_reset.
std::uint8_t stub_twin_add_epr(const char *name, std::initializer_list<std::uint32_t> sink_pdos, std::initializer_list<std::uint32_t> epr_pdos) {
    const std::uint8_t seq = stub_twin_add(name, sink_pdos);
    k2::twin::Twin& t = g_stub.twins.back().second;
    for (std::uint32_t w : epr_pdos) if (t.num_epr < t.epr.size()) t.epr[t.num_epr++] = w;
    return seq;
}

std::uint8_t stub_twin_add(const char *name, std::initializer_list<std::uint32_t> sink_pdos, std::uint16_t vid, std::uint16_t pid) {
    k2::twin::Twin t;
    for (std::size_t i = 0; name[i] && i < k2::twin::kNameMax; i++) t.name[i] = name[i];
    for (std::uint32_t w : sink_pdos) if (t.num_pdos < t.pdos.size()) t.pdos[t.num_pdos++] = w;
    t.vid = vid;
    t.pid = pid;
    const std::uint8_t seq = static_cast<std::uint8_t>(g_stub.twins.empty() ? 1 : g_stub.twins.back().first + 1);
    g_stub.twins.emplace_back(seq, t);
    g_stub.twin_gen++;
    return seq;
}

namespace k2 {
namespace twin_hw {
namespace {
// The live proof, simulated: the REAL twin::live::Runner over a charger that answers with g_stub.caps (grants the Request, or
// rejects it when g_stub.twin_reject), so the page sees genuine slots and phases. Events fire on the caller's clock.
enum class Ev : std::uint8_t { None, Dark, Attach, Reply, Release, Wake, Claim };
// What the real twin_hw::facts_now reads: the cable once observed (an unread one is "unknown").
twin::Facts stub_facts() {
    twin::Facts f;
    f.claim_w = g_stub.twin_claim_w;
    if (g_stub.cable_limits.observed) { f.cable_ma = g_stub.cable_limits.max_ma; f.cable_mv = g_stub.cable_limits.max_mv; }
    return f;
}
struct StubTwinEnv final : twin::live::Env {
    twin::live::Runner run;
    pd::SinkStatus sink;
    int vbus = 5000;
    std::uint32_t seq = 1, now = 0, ev_at = 0, claim = 0;
    Ev ev = Ev::None;
    pd::Choice last{};
    bool woke = false, keep = false, held = false;   // the Rd this run presented / the starter keeps it / a finished run left it

    StubTwinEnv() { sink.state = pd::SinkState::Ready; sink.pos = 1; }
    void set_rd(bool on) {
        if (g_stub.rd_run != on) { g_stub.rd_run = on; g_stub.rd_run_changes++; }
    }
    void rd_back() { set_rd(false); run.rd_released(); }
    bool wake() override {
        if (g_stub.inl) return false;
        set_rd(true);
        woke = true;
        if (g_stub.twin_wake_answers) { ev = Ev::Wake; ev_at = now + g_stub.twin_wake_ms; }
        return true;
    }
    void unwake() override {
        if (!woke) return;
        woke = false;
        ev = Ev::None;
        g_stub.twin_unwakes++;
        rd_back();
    }
    void finished(twin::live::Reason why) override {
        if (!woke) return;
        woke = false;
        if (keep && (why == twin::live::Reason::Done || why == twin::live::Reason::Cancelled)) { held = true; return; }
        rd_back();
    }
    bool load(std::uint8_t n, twin::Twin& out) override { return storage::twin_get(n, out); }
    void impersonate(const twin::Twin*) override {}
    void detach() override { sink.state = pd::SinkState::Idle; ev = Ev::Dark; ev_at = now + 100; }
    void attach() override { ev = Ev::Attach; ev_at = now + 200; }
    void hold() override { ev = Ev::Attach; ev_at = now + 200; }
    pd::Err ask_claim() override { ev = Ev::Claim; ev_at = now + 50; return pd::Err::Ok; }
    pd::Err request(pd::Choice c) override {
        last = c;
        sink.state = pd::SinkState::Requesting;
        sink.result = pd::SinkResult::None;
        ev = Ev::Reply; ev_at = now + 100;
        return pd::Err::Ok;
    }
    void release() override { sink.state = pd::SinkState::Transition; ev = Ev::Release; ev_at = now + 100; }
    void record(std::uint8_t, const twin::live::Slot&) override {}

    void fire(std::uint32_t t) {
        now = t;
        if (ev == Ev::None || now < ev_at) return;
        const Ev e = ev;
        ev = Ev::None;
        switch (e) {
        case Ev::Dark: vbus = 0; ++g_stub.session; break;
        case Ev::Attach:   // (the session moves on every detach and every attach, as the driver's)
            ++g_stub.session;
            // a new attach with the K2's chain off: the source lists what it listed before the chain
            if (const auto before = g_stub.xm.replaced(); !before.empty()) {
                g_stub.caps.num_pdos = static_cast<std::uint8_t>(before.size());
                g_stub.caps.pdos = {};
                for (std::size_t i = 0; i < before.size(); i++) g_stub.caps.pdos[i] = pd::decode_pdo(before[i]);
                g_stub.xm = {};
            }
            if (g_stub.twin_attach_caps.valid) g_stub.caps = g_stub.twin_attach_caps;
            if (g_stub.twin_claim_w) claim = g_stub.twin_claim_w;
            g_stub.twin_claim_w = 0;
            seq++; sink.state = pd::SinkState::Ready; sink.pos = 1; sink.result = pd::SinkResult::None; vbus = 5000; break;
        case Ev::Reply:
            sink.state = pd::SinkState::Ready;
            if (g_stub.twin_reject) { sink.pos = 1; sink.result = pd::SinkResult::Rejected; break; }
            sink.pos = last.pos;
            vbus = last.mv != 0 ? int(last.mv) : int(g_stub.caps.pdos[last.pos - 1].max_mv);
            break;
        case Ev::Release: sink.state = pd::SinkState::Ready; sink.pos = 1; sink.result = pd::SinkResult::None; vbus = 5000; break;
        case Ev::Claim: g_stub.twin_claim_w = claim; break;
        case Ev::Wake:   // the woken charger lists and the K2 takes its 5 V contract
            g_stub.caps = g_stub.twin_offer;
            seq++; sink.state = pd::SinkState::Ready; sink.pos = 1; sink.result = pd::SinkResult::None; vbus = 5000;
            break;
        case Ev::None: break;
        }
    }
    twin::live::Input input(const LiveCtx& c) const {
        twin::live::Input in;
        in.now = c.now;
        in.vbus_mv = g_stub.caps.valid ? vbus : 0;   // a charger that has not listed holds VBUS dark
        in.caps = &g_stub.caps;
        in.before_chain = g_stub.xm.replaced();
        in.epr = g_stub.epr_info_caps.valid ? &g_stub.epr_info_caps : nullptr;
        in.facts = stub_facts();
        in.caps_seq = seq;
        in.session = g_stub.session;
        in.sink = sink;
        in.cap_mv = 36000;
        in.busy = c.busy;
        in.inline_link = c.inline_link;
        in.wakeable = twin::live::may_wake(g_stub.wait_kind, c.vbus_fast_mv, c.inline_link);
        return in;
    }
};
StubTwinEnv g_sim;
}  // namespace

bool source_is_device() {
    return pd::source_is_device(g_stub.inl, g_stub.caps.valid, g_stub.caps.num_pdos ? g_stub.caps.pdos[0].raw : 0u);
}
pd::SourceCaps offered(const twin::Twin& t) {
    return twin::live::offered_caps(t, g_stub.caps, g_stub.xm.replaced());
}
bool predict(const twin::Twin& t, twin::Outcome& out) {
    if (!g_stub.caps.valid || source_is_device()) return false;
    out = twin::predict(t, offered(t), stub_facts(), &g_stub.epr_info_caps);
    return true;
}
std::uint32_t predict_stamp() {
    std::uint32_t h = g_stub.caps.valid ? 2166136261u : 0u;
    for (std::size_t i = 0; g_stub.caps.valid && i < g_stub.caps.num_pdos; i++) h = (h ^ g_stub.caps.pdos[i].raw) * 16777619u;
    if (g_stub.epr_info_caps.valid) h = (h ^ g_stub.epr_info_caps.num_pdos) * 16777619u;
    h = (h ^ g_stub.cable_limits.max_mv) * 16777619u;
    h = (h ^ g_stub.twin_claim_w) * 16777619u;
    return h + g_stub.twin_stamp;
}
bool can_wake(const LiveCtx& ctx) { return !g_stub.caps.valid && g_sim.input(ctx).wakeable; }
void wake_release() {
    if (!g_sim.held) return;
    g_sim.held = false;
    g_stub.twin_wake_releases++;
    g_sim.rd_back();
}
twin::live::Refusal live_start(std::span<const std::uint8_t> seqs, bool confirmed, const LiveCtx& ctx, bool keep_wake) {
    if (g_stub.twin_refusal != twin::live::Refusal::None) return g_stub.twin_refusal;
    g_sim.now = ctx.now;
    g_sim.keep = keep_wake;
    const twin::live::Refusal r = g_sim.run.start(g_sim, seqs, g_sim.input(ctx), confirmed);
    if (r == twin::live::Refusal::None) {
        g_stub.twin_starts++;
        g_stub.twin_start_seqs.assign(seqs.begin(), seqs.end());
        g_stub.twin_start_confirmed = confirmed;
        g_stub.twin_start_keep_wake = keep_wake;
    }
    return r;
}
bool live_running() { return g_sim.run.running(); }
void live_poll(const LiveCtx& ctx) {
    if (!g_sim.run.running()) return;
    g_sim.fire(ctx.now);
    g_sim.run.poll(g_sim.input(ctx));
}
void live_idle() { g_sim.run.attach_now(g_stub.session, g_stub.caps.valid); }
void live_cancel() {
    if (!g_sim.run.running()) return;
    g_stub.twin_cancels++;
    g_sim.run.cancel();
}
void live_forget(std::uint8_t seq) { g_sim.run.forget(seq); }
const twin::live::Runner& live() { return g_sim.run; }
Learned learn_from_identify(std::string_view name, bool save) {
    g_stub.twin_learns++;
    Learned r = g_stub.twin_learned;
    if (r.how != Learn::Ok || !save) return r;
    if (!name.empty()) { r.twin.name = {}; for (std::size_t i = 0; i < name.size() && i < twin::kNameMax; i++) r.twin.name[i] = name[i]; }
    r.store = storage::twin_save(r.twin);
    return r;
}
namespace {
InlineLearn g_iq_learn;
bool g_iq_running = false;
}  // namespace
pd::IqRefusal inline_start(std::string_view, bool save, bool confirmed, const LiveCtx& ctx) {
    g_stub.twin_iq_confirmed = confirmed;
    if (g_stub.twin_iq_refusal != pd::IqRefusal::None) return g_stub.twin_iq_refusal;
    if (ctx.busy || ctx.owners_busy) return pd::IqRefusal::Busy;
    if (!ctx.inline_link) return pd::IqRefusal::NotInline;
    if (!confirmed) return pd::IqRefusal::NeedConfirm;
    g_stub.twin_iq_starts++;
    g_stub.twin_iq_save = save;
    g_iq_learn = InlineLearn{};
    g_iq_learn.pending = true;
    g_iq_learn.save = save;
    g_iq_running = true;
    if (!pd::iq_finished(g_stub.twin_iq_status.phase)) return pd::IqRefusal::None;
    g_stub.twin_iq_status.phase = pd::IqPhase::Reset1;   // a test that left a finished run behind starts a fresh one
    return pd::IqRefusal::None;
}
void inline_poll() {
    if (!g_iq_learn.pending) return;
    if (!pd::iq_finished(g_stub.twin_iq_status.phase)) return;
    g_iq_running = false;
    g_iq_learn.pending = false;
    g_iq_learn.done = true;
    Learned r = g_stub.twin_iq_learned;
    if (r.how == Learn::Ok && g_iq_learn.save) r.store = storage::twin_save(r.twin);
    g_iq_learn.result = r;
}
void inline_cancel() {
    if (!g_iq_learn.pending) return;
    g_stub.twin_iq_cancels++;
    g_iq_learn.pending = false;
    g_iq_running = false;
    g_stub.twin_iq_status.phase = pd::IqPhase::Aborted;
}
bool inline_running() { return g_iq_learn.pending || g_iq_running || g_stub.twin_iq_busy; }
const InlineLearn& inline_learn() { return g_iq_learn; }
const pd::IqStatus& inline_status() { return g_stub.twin_iq_status; }
void mark_interrogated() {}
Learned learn_from_interrogated(std::string_view, bool) { return g_stub.twin_iq_learned; }
bool learned_drp_alone(const Learned& l) {
    return l.how == Learn::Ok && l.twin.method == twin::Method::Alone && fusb302::identify_status().dual_role != 0;
}
SaveOut save_held(const LiveCtx& ctx, bool confirmed) {
    g_stub.twin_saves++;
    SaveOut o;
    if (g_stub.twin_held) {
        const Learned l = learn_from_identify(std::string_view{}, true);
        o.what = SaveOut::What::Saved;
        o.how = l.how;
        o.store = l.store;
        o.drp_alone = learned_drp_alone(l);
        return o;
    }
    if (!ctx.inline_link) return o;
    o.refusal = inline_start(std::string_view{}, true, confirmed, ctx);
    o.what = o.refusal == pd::IqRefusal::None ? SaveOut::What::Asking
           : o.refusal == pd::IqRefusal::NeedConfirm ? SaveOut::What::NeedConfirm : SaveOut::What::Refused;
    return o;
}
}  // namespace twin_hw
}  // namespace k2

void stub_twin_reset() {
    k2::twin_hw::g_sim = k2::twin_hw::StubTwinEnv();
    g_stub.twins.clear();
    k2::twin_hw::g_iq_learn = k2::twin_hw::InlineLearn{};
    k2::twin_hw::g_iq_running = false;
}

namespace k2 {

namespace emk_spoof {
Err arm(const emrec::Record& rec, const emk_quirk::Quirks& quirks) {
    g_stub.spoof_arms++;
    if (!emrec::valid(rec)) return Err::Invalid;
    if (g_stub.inl) return Err::Inline;
    if (g_stub.spoof_err == Err::Ok) {
        g_stub.spoof_on = true; g_stub.spoof_record = rec; g_stub.spoof_quirks = quirks; ++g_stub.spoof_generation;
    }
    return g_stub.spoof_err;
}
Err arm_run(const emrec::Record& rec, const emk_quirk::Quirks& quirks) { return arm(rec, quirks); }   // the run's arming: same stub
void disarm() {
    g_stub.spoof_disarms++;
    if (g_stub.spoof_on) ++g_stub.spoof_generation;
    g_stub.spoof_on = false;
}
bool active() { return g_stub.spoof_on; }
bool matches(const emrec::Record& rec, const emk_quirk::Quirks& quirks) {
    return g_stub.spoof_on && rec == g_stub.spoof_record && quirks == g_stub.spoof_quirks;
}
std::uint32_t generation() { return g_stub.spoof_generation; }
std::uint32_t replies() { return g_stub.spoof_replies; }
const emrec::Record& record() { return g_stub.spoof_record; }
std::uint32_t requests() { return g_stub.spoof_requests; }
std::uint32_t frames() { return g_stub.spoof_requests; }
std::uint32_t unmatched() { return 0; }
const emk_quirk::SeenLog& seen() { static const emk_quirk::SeenLog none; return none; }
emrec::Record& scratch_record() { return g_stub.spoof_record; }
}  // namespace emk_spoof

#ifndef K2_WORLD_STUBS
namespace power {
Chip chip() { return g_stub.power_chip; }
std::int32_t max_vbus_mv() { return g_stub.max_vbus_mv; }
std::int32_t max_request_mv() { return g_stub.max_request_mv; }
std::optional<Metrics> read() {
    if (!g_stub.pm_online) return std::nullopt;
    return g_stub.pm;
}
std::optional<Metrics> read_display() {   // no filter in the stub: a test sets pm_display itself, else display = pm
    if (!g_stub.pm_online) return std::nullopt;
    return g_stub.pm_display_set ? g_stub.pm_display : g_stub.pm;
}
std::optional<Metrics> read_raw() { return read(); }
bool fresh(std::uint32_t) { return g_stub.pm_online && g_stub.pm_fresh; }
void set_smoothing(smoothing::Preset p) { g_stub.smoothing_applied = p; }
smoothing::Preset smoothing_preset() { return g_stub.smoothing_applied; }
std::optional<std::int32_t> vbus_fast_mv() {
    if (!g_stub.pm_online) return std::nullopt;
    return g_stub.pm_fast_set ? g_stub.pm_fast_mv : g_stub.pm.vbus_mv;
}
std::optional<Metrics> sample_now() {   // a direct read: the un-averaged VBUS
    auto m = read();
    if (m && g_stub.pm_fast_set) m->vbus_mv = g_stub.pm_fast_mv;
    return m;
}
bool fast_vbus_mv(std::int32_t& mv) {   // one VBUS register read
    const auto m = sample_now();
    if (!m) return false;
    mv = m->vbus_mv;
    return true;
}
void restart_average() {}
}  // namespace power
#endif

#ifndef K2_WORLD_SVOOC   // tests/world_svooc.cpp has its own
namespace mode_ram { Tenant owner() { return g_stub.ram_owner; } }
#endif
namespace transcap {
const char* name(ArmResult r) { return r == ArmResult::Ok ? "ok" : r == ArmResult::Busy ? "busy" : "no-monitor"; }
ArmResult arm(std::uint8_t step, std::uint16_t arg) {
    if (g_stub.tc_arm_result != ArmResult::Ok) return g_stub.tc_arm_result;
    g_stub.tc_arms++; g_stub.tc_arm_pos = step; g_stub.tc_arm_mv = arg; g_stub.tc_keep_pending = false;
    g_stub.tc_tag = Tag{0, 0xFFFF, std::uint16_t(g_stub.tc_arms), arg, step, 0};
    g_stub.tc_state = g_stub.tc_freeze_on_arm ? State::Frozen : State::Armed;
    return ArmResult::Ok;
}
void disarm() { g_stub.tc_disarms++; g_stub.tc_state = State::Off; g_stub.tc_keep_pending = false; }
void disarm_if_armed() { if (g_stub.tc_state == State::Armed) disarm(); }
void release_unkept() { if (unkept_frozen(g_stub.tc_state, g_stub.tc_keep_pending, 0)) disarm(); }
bool trigger(Reason r) {
    if (g_stub.tc_state != State::Armed) return false;
    g_stub.tc_triggers++; g_stub.tc_reason = r; g_stub.tc_state = g_stub.tc_freeze_on_trigger ? State::Frozen : State::Post;
    return true;
}
bool trigger(Reason r, std::uint32_t) { return trigger(r); }   // the PD Spec Check's own post window: the stub has no clock
bool triggered() { return g_stub.tc_state == State::Post || g_stub.tc_state == State::Frozen; }
bool active() { return g_stub.tc_state != State::Off; }
// No ring on the host unless a test built one: the PD Spec Check falls back to the sink's stamps.
const Rec* frozen() { return g_stub.tc_state == State::Frozen ? g_stub.tc_rec : nullptr; }
void keep(std::uint32_t run_id, std::uint16_t step) { g_stub.tc_keeps++; g_stub.tc_keep_run = run_id; g_stub.tc_keep_step = step; g_stub.tc_keep_pending = true; }
Status status() { Status s; s.state = g_stub.tc_state; s.keep = g_stub.tc_keep_pending; s.tag = g_stub.tc_tag; return s; }
void label(Tool tool, std::uint32_t run_id, std::uint16_t step, std::uint8_t pos, std::uint16_t mv) {
    if (g_stub.tc_state == State::Off) return;
    g_stub.tc_tag.run_id = run_id; g_stub.tc_tag.step = step; g_stub.tc_tag.pos = pos; g_stub.tc_tag.mv = mv;
    g_stub.tc_tag.flags = std::uint8_t((g_stub.tc_tag.flags & ~kTagToolMask) | std::uint8_t(tool));
}
void tag_flags(std::uint8_t bits) { if (g_stub.tc_state != State::Off) g_stub.tc_tag.flags |= bits; }
Tag tag() { return g_stub.tc_state != State::Off ? g_stub.tc_tag : Tag{}; }
bool find_stored(std::uint32_t run_id, std::uint16_t step, Meta& m) {
    if (!g_stub.tc_has_meta || g_stub.tc_meta.run_id != run_id ||
        (g_stub.tc_meta.step != step && g_stub.tc_meta.step != 0xFFFF)) return false;   // 0xFFFF: any step
    m = g_stub.tc_meta;
    return true;
}
}  // namespace transcap

#ifndef K2_WORLD_STUBS
namespace adc {
std::optional<Reading> read() { return g_stub.adc; }
std::uint32_t capture_ripple(std::span<std::uint16_t, kRippleSamples> out, std::uint8_t sample_code) {
    if (g_stub.ripple_fn) return g_stub.ripple_fn(out, sample_code);
    for (std::uint16_t &v : out) v = 2056;
    return sample_period_ns(sample_code, kAdcClockHz);
}
}  // namespace adc
#endif

namespace dpdm {
[[gnu::weak]] Pair drive() { return g_stub.dpdm_drive; }   // weak: a world that links the real driver keeps it
}  // namespace dpdm

namespace fastcharge {
Protocol read() { return g_stub.fc; }
Protocol lines() { return g_stub.fc_lines < 0 ? g_stub.fc : static_cast<Protocol>(g_stub.fc_lines); }
Protocol label() { return report_label(g_stub.fc, g_stub.vooc.seen); }
vooc::Live vooc_live() { return g_stub.vooc; }
DcpCheck dcp_lines() { return static_cast<DcpCheck>(g_stub.dcp_lines); }
}  // namespace fastcharge

#ifndef K2_WORLD_STUBS   // the worlds define their own (tests/world_sim.cpp, tests/world_svooc.cpp)
namespace dpsniff { bool armed() { return false; } }
#endif

namespace power_source {
bool decided() { return g_stub.supply_decided; }
bool bus_powered() { return g_stub.bus_powered; }
}  // namespace power_source

namespace usb {
Stats stats;
StatsSnapshot stats_snapshot() { return {stats.resets, stats.isrs, stats.log_sent, stats.log_dropped, stats.poll_gap_max}; }
bool configured() { return g_stub.usb_configured; }
bool host_active() { return g_stub.usb_configured; }   // configured and awake: the stand-in never suspends
void poll() { g_stub.polls++; }
void log(std::string_view m) { strpack::expect_plain(m); }   // the device sends these bytes as they are
void log_fmt(const char* fmt, ...) {
    // K2LOG on the host formats the text directly: keep it, so tests can assert on log lines (capped, they look at the tail).
    char buf[256];
    std::va_list ap;
    va_start(ap, fmt);
    const std::size_t n = k2::fmt::vformat(buf, fmt, ap);
    va_end(ap);
    if (n == 0) return;
    if (g_stub.on_log) g_stub.on_log(buf);
    if (g_stub.log_text.size() > 64 * 1024) g_stub.log_text.clear();
    g_stub.log_text.append(buf, n);
    if (g_stub.log_fmts.size() > 64 * 1024) g_stub.log_fmts.clear();
    g_stub.log_fmts.append(fmt); g_stub.log_fmts.push_back('\n');
}
std::size_t log_bin(std::span<std::uint8_t> out, std::uint32_t& base_ms, bool& older) {
    base_ms = g_stub.bin_base;
    older = g_stub.bin_older;
    const std::size_t n = std::min(out.size(), g_stub.bin_log.size());
    std::copy_n(g_stub.bin_log.begin(), n, out.begin());
    return n;
}
std::uint8_t tx_free() { return 16; }
bool cdc_ready() { return false; }
std::uint32_t cdc_free() { return 0; }
std::uint32_t cdc_write(const std::uint8_t*, std::uint32_t n) { return n; }
void cdc_flush() {}
void set_cdc_hold(bool) {}
bool cdc_hold() { return false; }
// Like the firmware, every report handed to the IN endpoint moves the TX counter the Diag page shows.
void send_report(const std::uint8_t* r) {
    g_stub.reports.emplace_back(r, r + 64);
    stats.log_sent = stats.log_sent + 1;
    if (g_stub.on_report) g_stub.on_report();
}
}  // namespace usb

}  // namespace k2

namespace k2::pdstress::journal_hw {
// Host stand-in for the PD Stress journal file: RAM, with a switch that makes the write fail.
namespace {
class RamStore final : public journal::Store {
public:
    bool read(std::span<std::uint8_t> out, std::size_t& n) override {
        n = 0;
        if (!g_stub.ps_file_present || g_stub.ps_file.size() > out.size()) return false;
        std::copy(g_stub.ps_file.begin(), g_stub.ps_file.end(), out.begin());
        n = g_stub.ps_file.size();
        return true;
    }
    bool write(std::span<const std::uint8_t> in) override {
        if (g_stub.ps_write_fails) return false;
        g_stub.ps_file.assign(in.begin(), in.end());
        g_stub.ps_file_present = true;
        g_stub.ps_writes++;
        return true;
    }
    void remove() override { g_stub.ps_file.clear(); g_stub.ps_file_present = false; g_stub.ps_removes++; }
};
RamStore g_ram;
}  // namespace
journal::Store& store() { return g_ram; }
}  // namespace k2::pdstress::journal_hw

namespace k2 {
const char kFwVersion[] = "1.0.0-0-host";   // what the loop probe records (src/core/version.cpp is firmware-only)
extern const FwId kFwId;
const FwId kFwId = parse_fw("1.4.2-3-abcd1234");   // the build a host save records (provenance)
}  // namespace k2

namespace k2::loopprobe::hw {
// Host stand-in for the loop probe's drivers: fixed readings from g_stub, every line action a no-op, the result file in RAM.
namespace {
class RamStore final : public Store {
public:
    bool read(std::span<std::uint8_t> out, std::size_t& n) override {
        n = 0;
        if (!g_stub.lp_file_present || g_stub.lp_file.size() > out.size()) return false;
        std::copy(g_stub.lp_file.begin(), g_stub.lp_file.end(), out.begin());
        n = g_stub.lp_file.size();
        return true;
    }
    bool write(std::span<const std::uint8_t> in) override {
        g_stub.lp_file.assign(in.begin(), in.end());
        g_stub.lp_file_present = true;
        g_stub.lp_writes++;
        return true;
    }
};
RamStore g_lp_store;

class StubEnv final : public Env {
public:
    Sample sample() override {
        Sample s;
        s.pm_ok = g_stub.lp_pm_ok;
        s.vbus_mv = g_stub.lp_vbus_mv;
        s.ibus_ma = 150;
        s.adc_ok = true;
        s.aux_mv = g_stub.lp_aux_mv;
        s.dp_mv = s.dm_mv = 600;
        s.cc1_mv = 410;
        return s;
    }
    std::int32_t vbus_fast_mv() override { return g_stub.lp_pm_ok ? g_stub.lp_vbus_mv : -1; }
    Hid hid() override { return {}; }
    Link link() override { return {}; }
    void load(Load) override {}
    void spin(std::uint32_t) override { g_stub.lp_spins++; }
    void drive(DpState) override {}
    bool bus_dpdm(std::int32_t& dp_mv, std::int32_t& dm_mv) override { dp_mv = dm_mv = 0; return true; }
    void dpdm_release() override {}
    PullMethod pull(bool) override { return PullMethod::None; }
    void pull_restore() override {}
    Emk emarker() override { return {}; }
    void cc_hold(std::span<const std::uint8_t> plan, std::uint16_t, CcResult& out) override {
        g_stub.lp_cc_holds++;
        out = {};
        out.n = static_cast<std::uint8_t>(std::min(plan.size(), out.rows.size()));
        for (std::size_t i = 0; i < out.n; i++) {
            out.rows[i].cfg = plan[i];
            out.rows[i].vbus_mv = static_cast<std::uint16_t>(g_stub.lp_vbus_mv);
        }
    }
    bool save(const Record& r) override { return loopprobe::save(g_lp_store, r); }
};
StubEnv g_lp_env;
}  // namespace
Env& env() { return g_lp_env; }
Store& store() { return g_lp_store; }
std::uint16_t file_len() { return g_stub.lp_file_present ? static_cast<std::uint16_t>(g_stub.lp_file.size()) : 0; }
std::size_t file_read(std::uint16_t off, std::span<std::uint8_t> out) {
    if (!g_stub.lp_file_present || off >= g_stub.lp_file.size()) return 0;
    const std::size_t n = std::min(out.size(), g_stub.lp_file.size() - off);
    std::copy_n(g_stub.lp_file.begin() + off, n, out.begin());
    return n;
}
}  // namespace k2::loopprobe::hw

namespace k2::fctrig {
// Host stand-in for the trigger driver: idle, never running, records what the UI asked for.
static Status g_status{fc::State::Idle, fc::Proto::Qc2, fc::Fail::None, 0, 0, 0};
Fail start(Proto proto, int mv, bool confirmed, bool allow_inline, int, int) {
    if (g_stub.fc_start_hook) g_stub.fc_start_hook(int(proto));
    g_stub.fc_starts++;
    g_stub.fc_start_mv = mv; g_stub.fc_confirmed = confirmed;
    // Only a protocol the engine keeps the page out of (Engine::blocks_paint) opens a window; the QC handshake is served by the hook.
    if (!g_stub.fc_start_fail && g_stub.fc_open_on_start && fc::Engine::blocks_paint(proto)) g_stub.fc_critical = true;
    if (!g_stub.fc_start_fail) {
        g_stub.fc_proto = int(proto); g_stub.fc_target_mv = mv;
        g_stub.fc_state = int(g_stub.fc_answers ? State::Active : State::Negotiating);
    }
    if (allow_inline) g_stub.fc_inline_ok++;
    return static_cast<Fail>(g_stub.fc_start_fail);
}
void keep(bool) {}
bool early_bias(bool) { return false; }
bool biased() { return false; }
void vooc_vendor(bool) {}
Fail join_scp(int, int) { return Fail::Unsupported; }
Fail join_qc3(Proto, int) { return Fail::Unsupported; }
Fail set_target(int mv, bool confirmed, int, int) {
    g_stub.fc_retargets++;
    g_stub.fc_retarget_mv = mv;
    g_stub.fc_confirmed = confirmed;
    if (!g_stub.fc_retarget_fail) g_stub.fc_target_mv = mv;
    return static_cast<Fail>(g_stub.fc_retarget_fail);
}
void stop(int) {
    g_stub.fc_stops++;
    g_stub.fc_state = int(State::Idle); g_stub.fc_scanning = false;
    if (g_stub.reader_scanner) g_stub.reader_scanner->abort();
}
#ifndef K2_WORLD_SVOOC   // the SuperVOOC world (tests/world_svooc.cpp) runs the real trigger glue behind these two
void poll() {}
bool svooc_running() { return false; }   // the guarded SuperVOOC trigger is remote only: never on in the UI tests
#endif
bool ufcs_exiting() { return false; }   // no UFCS engine behind the UI tests or the SuperVOOC world
bool ufcs_opening() { return false; }   // nor a UFCS handshake
bool paint_critical() { return g_stub.fc_critical; }
const ufcs::Tuner& ufcs_tuner() { return g_stub.ufcs_tuner; }
TuneSet ufcs_set(ufcs::Field f, std::uint32_t v) {
    if (g_stub.ufcs_probe_run) return TuneSet::Busy;
    return ufcs::set(g_stub.ufcs_tuner, f, v) ? TuneSet::Ok : TuneSet::Range;
}
bool ufcs_tuner_reset() {
    if (g_stub.ufcs_probe_run) return false;
    g_stub.ufcs_tuner = ufcs::kDefaultTuner;
    return true;
}
ufcs::ProbeStart ufcs_probe_start() {
    g_stub.ufcs_probe_starts++;
    if (g_stub.ufcs_probe_refuse) return static_cast<ufcs::ProbeStart>(g_stub.ufcs_probe_refuse);
    g_stub.ufcs_probe_run = true;
    return ufcs::ProbeStart::Ok;
}
bool ufcs_probe_running() { return g_stub.ufcs_probe_run; }
bool ufcs_probe_done() { return !g_stub.ufcs_probe_run && !g_stub.ufcs_blob.empty(); }
void ufcs_probe_stop() { g_stub.ufcs_probe_stops++; g_stub.ufcs_probe_run = false; }
std::span<const std::uint8_t> ufcs_probe_blob() { return g_stub.ufcs_blob; }
const ufcs::ProbeResult& ufcs_probe_result() { return g_stub.ufcs_result; }
Fail scan_start(bool confirmed, bool allow_inline) {
    g_stub.fc_scans += confirmed ? 1 : 0;
    if (allow_inline) g_stub.fc_inline_ok++;
    if (g_stub.reader_scanner) return g_stub.reader_scanner->start(confirmed, allow_inline);
    return confirmed ? Fail::None : Fail::NeedConfirm;
}
bool scan_running() { return g_stub.reader_scanner ? g_stub.reader_scanner->running() : g_stub.fc_scanning; }
link::Reason guard_reason() { return g_stub.fc_guard_none ? link::Reason::None : link::inline_now(); }
bool pd_exit_active() { return g_stub.fc_pd_exit; }
bool scan_done() { return g_stub.reader_scanner && g_stub.reader_scanner->done(); }
std::size_t scan_step() { return g_stub.reader_scanner ? g_stub.reader_scanner->step() : static_cast<std::size_t>(g_stub.fc_scan_step); }
Fail scan_fail() { return g_stub.reader_scanner ? g_stub.reader_scanner->fail() : static_cast<Fail>(g_stub.fc_scan_fail); }
std::span<const fc::ScanResult> scan_results() { return g_stub.reader_scanner ? g_stub.reader_scanner->results() : std::span<const fc::ScanResult>(g_stub.fc_scan_res); }
Status status() {
    g_status.state = static_cast<State>(g_stub.fc_state);
    if (g_stub.fc_status_fail && g_status.state != State::Idle) g_status.state = State::Failed;   // a session that ended on that fail
    g_status.proto = static_cast<Proto>(g_stub.fc_proto);
    g_status.target_mv = g_stub.fc_target_mv;
    g_status.fail = static_cast<Fail>(g_stub.fc_status_fail);   // 0: Fail::None, as before the knob
    g_status.ident = g_stub.fc_status_ident;
    return g_status;
}
const fc::Caps& caps() { return g_stub.fc_caps; }
}  // namespace k2::fctrig

#ifndef K2_WORLD_SVOOC   // the SuperVOOC world links the real glue
namespace k2::svooc_trig {
svooc::Refusal start(bool, bool, std::uint32_t, bool usb_a, const svooc::Params& p) {
    g_stub.svooc_starts++; g_stub.svooc_usb_a = usb_a; g_stub.svooc_profile = static_cast<uint8_t>(p.profile);
    const auto r = static_cast<svooc::Refusal>(g_stub.svooc_refusal);
    g_stub.svooc_run = r == svooc::Refusal::None;
    return r;
}
void stop() { g_stub.svooc_stops++; g_stub.svooc_run = false; }
void poll() {}
void service() {}
bool running() { return g_stub.svooc_run; }
bool lines_held() { return g_stub.svooc_run; }
bool lines_free() { return !g_stub.svooc_run; }
Snapshot snapshot() {
    Snapshot s;
    s.n_asks = g_stub.svooc_n_asks; s.ceiling_word = g_stub.svooc_ceiling;
    s.report.vbus_max_mv = g_stub.svooc_vmax_mv;
    for (unsigned i = 0; i < g_stub.svooc_n_asks && i < s.asks.size(); i++) {
        s.asks[i].word = g_stub.svooc_asks[i];
        s.asks[i].after = i + 1 == g_stub.svooc_n_asks ? g_stub.svooc_after : svooc::kAcceptPolls;
    }
    return s;
}
std::size_t read_pairs(std::uint16_t, std::span<svooc::PairRow>) { return 0; }
}  // namespace k2::svooc_trig
#endif

namespace k2::usbcfg {
void init() { current = g_stub.usb_stored; }
Setting stored() { return g_stub.usb_stored; }
bool set(Setting s) {
    g_stub.usb_sets++;
    if (g_stub.usb_set_ok) g_stub.usb_stored = s;
    return g_stub.usb_set_ok;
}
}  // namespace k2::usbcfg

namespace k2::eekeep {   // the settings EEPROM's spoof slot: nothing kept on the host
void spoof_user_armed(ctcable::Choice c) { g_stub.eekeep_armed = c; }
ctcable::Choice spoof_user() { return g_stub.eekeep_user; }   // the boot / remote arm the Spoof page adopts
void poll(std::uint32_t, bool) {}
}  // namespace k2::eekeep

#ifndef K2_WORLD_STUBS   // the world links the real src/core/loop_guard.cpp (its HID-loop variants assert the lock)
namespace k2::loopguard {
void poll(std::uint32_t) {}
bool locked() { return g_stub.loop_locked; }
Reason reason() { return g_stub.loop_locked ? Reason::Suspected : Reason::None; }
std::uint16_t events() { return 0; }
}  // namespace k2::loopguard
#endif

namespace k2::uiprefs {
Prefs stored() { return g_stub.prefs; }
bool set(Prefs p) { g_stub.prefs_sets++; g_stub.prefs = p; return true; }
}  // namespace k2::uiprefs

namespace k2::cablepref {
std::optional<ctcable::Choice> stored() {
    if (!g_stub.cable_pref_set) return std::nullopt;
    return g_stub.cable_pref;
}
bool set(ctcable::Choice c) {
    g_stub.cable_pref_sets++;
    if (g_stub.cable_pref_ok) { g_stub.cable_pref = c; g_stub.cable_pref_set = true; }
    return g_stub.cable_pref_ok;
}
bool clear() {
    g_stub.cable_pref_clears++;
    if (g_stub.cable_pref_ok) g_stub.cable_pref_set = false;
    return g_stub.cable_pref_ok;
}
}  // namespace k2::cablepref

// Charger journal: host UI tests keep it in memory-free no-op form (the journal itself has its own tests).
namespace k2::charger_journal::hw {
void mount() {}
bool load(Replay& into) {
    g_stub.journal_load_owner = scratch::owner();
    g_stub.journal_load_in_arena = scratch::held() && static_cast<void*>(&into) == static_cast<void*>(scratch::arena());
    if (g_stub.journal_load) into = g_stub.journal;
    return g_stub.journal_load;
}
static void note_write() {
    g_stub.journal_writes++;
    if (g_stub.journal_quiet && g_stub.journal_quiet()) g_stub.journal_writes_quiet++;
}
// The polled jobs: a stand-in with the same shape as the real one (one write per pump, working() until the last).
bool stage_clean() { return g_stub.stage_busy == 0 && !g_stub.stage_fail; }
Prep prep_step() {
    ++g_stub.prep_steps;
    if (g_stub.stage_fail) { g_stub.stage_fail = false; g_stub.stage_busy = std::max(g_stub.stage_busy, 1); return Prep::Failed; }
    if (g_stub.stage_busy > 0) --g_stub.stage_busy;
    return g_stub.stage_busy ? Prep::Busy : Prep::Done;
}
bool stage_poll(std::uint32_t) { return false; }
void arm_start(std::uint32_t) {
    g_stub.journal_arms++;
    g_stub.journal_job = true; g_stub.journal_job_arm = true; g_stub.journal_arm_open = true;
    g_stub.journal_job_left = g_stub.arm_pumps ? g_stub.arm_pumps : -1;   // -1: sized by the plan at the first pump
    g_stub.journal_log += 'A';
}
bool working() { return g_stub.journal_job; }
bool pending() { return g_stub.journal_job || g_stub.journal_plan_dirty || !g_stub.journal_noted.empty(); }
bool plan_pending() { return g_stub.journal_job || g_stub.journal_plan_dirty; }
void cancel() {
    const bool had = g_stub.journal_job || g_stub.journal_plan_dirty;
    g_stub.journal_noted.clear(); g_stub.journal_plan_dirty = false;
    if (!had) return;
    g_stub.journal_job = false; g_stub.journal_cancels++;
    g_stub.journal_arm_open = false;
}
// A row's result / the plan's shape is only noted (no write), as in the real journal; pump() writes one file.
void note(std::span<const charger_test::Step>, std::size_t index) {
    for (const auto i : g_stub.journal_noted) if (i == index) return;
    g_stub.journal_noted.push_back(index);
}
void note_plan(std::span<const charger_test::Step>, const charger_test::Evidence&) {
    if (g_stub.journal_job && g_stub.journal_job_arm) return;   // the arm writes the plan as it stands when its last file goes in
    if (!g_stub.journal_plan_dirty) { g_stub.journal_replan_starts++; g_stub.journal_replan_left = g_stub.replan_pumps; }
    g_stub.journal_plan_dirty = true;
}
static void publish(std::span<const charger_test::Step> steps) {
    for (const auto index : g_stub.journal_noted) {
        if (index >= steps.size()) continue;
        if (g_stub.journal_verdicts.size() <= index) g_stub.journal_verdicts.resize(index + 1, 0xFF);
        g_stub.journal_verdicts[index] = static_cast<std::uint8_t>(steps[index].verdict);
        if (steps[index].verdict != charger_test::Verdict::Skip) continue;
        g_stub.journal_skips++;
        if (g_stub.journal_finishes == 0) { g_stub.journal_skips_before_finish++; g_stub.journal_skip_rows_before_finish.push_back(index); }
    }
    g_stub.journal_noted.clear();
}
void pump(std::uint32_t, const charger_test::Options&, const charger_test::Evidence&, std::span<const charger_test::Step> steps) {
    if (!pending()) return;
    note_write(); g_stub.journal_pumps++;
    g_stub.ms += g_stub.pump_ms;   // a slow flash write
    if (g_stub.journal_job) {
        if (g_stub.journal_job_left < 0) g_stub.journal_job_left = int(steps.size()) + 1;
        g_stub.journal_log += 'P';
        if (--g_stub.journal_job_left > 0) return;
        g_stub.journal_job = false; g_stub.journal_log += 'H';
        publish(steps);   // the files were written from the rows as they stood at the last piece
        return;
    }
    if (g_stub.journal_plan_dirty) {
        g_stub.journal_log += 'P';
        if (--g_stub.journal_replan_left > 0) return;
        g_stub.journal_plan_dirty = false; g_stub.journal_replans++; g_stub.journal_log += 'R';
        return;
    }
    g_stub.journal_log += 'S';
    if (g_stub.journal_arm_open) g_stub.journal_writes_in_arm++;
    publish(steps);   // one section file carries every row noted in it
}
void phase(Phase, std::span<const charger_test::Step>, std::size_t) {
    g_stub.journal_phase_writes++; g_stub.journal_log += 'F';
    if (g_stub.journal_arm_open) g_stub.journal_writes_in_arm++;
}
void resumed(std::uint8_t) { g_stub.journal_resumes++; }
void meta(const RunMeta& m) {
    g_stub.journal_metas++; g_stub.journal_meta = m; g_stub.journal_log += 'M';
    if (g_stub.journal_job) g_stub.journal_writes_in_arm++;   // the meta follows the header, never the rows
    g_stub.journal_arm_open = false;
}
void attempt(std::size_t, std::uint8_t) { g_stub.journal_attempts++; }
void finish(std::uint8_t, std::uint8_t) { g_stub.journal_finishes++; g_stub.journal_log += 'N'; g_stub.journal_arm_open = false; }
}  // namespace k2::charger_journal::hw

// Report cards: a real Store over its own RAM volume (power-cut behaviour is tested in tests/test_report_card_store.cpp).
// The stub saves straight into the database (the device stages a run's card and merges it in the main loop).
bool k2_stub_rings_off = false;   // a test sets it: card storage / the Black Box ring did not come up (storage off)
namespace {
std::array<std::uint8_t, k2::report_card::kWork> g_card_work;
std::span<std::uint8_t> card_work() { return g_card_work; }
struct CardFs {
    k2test::RamDisk disk{64};
    k2::fs::Fs fs{disk, 64};
    k2::report_card::Store store{fs, card_work};
    CardFs() { bool fm = false; fs.mount_or_format(fm); }
};
std::unique_ptr<CardFs> g_cf = std::make_unique<CardFs>();
std::uint32_t g_card_gen = 0;
}  // namespace
void stub_cards_reset() { g_cf = std::make_unique<CardFs>(); ++g_card_gen; }
unsigned long long stub_card_read_bytes() { return g_cf->disk.read_bytes + g_cf->fs.lfs_count().map_bytes; }
void stub_card_cost_reset() { g_cf->disk.reset_counters(); }
double stub_card_cost_ms() { return g_cf->disk.cost_ms(); }   // the RAM disk cost model since stub_card_cost_reset()

// PD Stress saved results: the real store over littlefs on its own RAM disk.
namespace {
struct PsFs {
    k2test::RamDisk disk{32};
    k2::fs::Fs fs{disk, 32};
    k2::pdstress::store::Store store{fs};
    PsFs() { bool fm = false; fs.mount_or_format(fm); }
};
std::unique_ptr<PsFs> g_psf = std::make_unique<PsFs>();
}  // namespace
void stub_ps_saved_reset() { g_psf = std::make_unique<PsFs>(); }
namespace k2::pdstress::store::hw {
Err put(fs::Fs::Fill fill, void* ctx, std::uint16_t& id) {
    if (g_stub.ps_save_fails) return Err::Full;
    g_stub.ps_saves++;
    return g_psf->store.put(fill, ctx, id);
}
std::size_t list(std::span<std::uint16_t> out) { return g_psf->store.list(out); }
std::size_t read(std::uint16_t id, std::size_t off, std::span<std::uint8_t> out) { return g_psf->store.read(id, off, out); }
Err remove(std::uint16_t id) { return g_psf->store.remove(id); }
}  // namespace k2::pdstress::store::hw

// The battery recorder: the real Service over its own RAM volume and the stubbed (or, in the world, real) power monitor.
namespace {
struct BattFs {
    k2test::RamDisk disk{32};
    k2::fs::Fs fs{disk, 32};
    k2::battery::Service::Checkpoint ckpt{};
    k2::battery::Service service;
    BattFs() { bool fm = false; fs.mount_or_format(fm); service.boot(&fs, &ckpt, false); }
};
std::unique_ptr<BattFs> g_batt = std::make_unique<BattFs>();
}  // namespace
void stub_battery_reset() { g_batt = std::make_unique<BattFs>(); }
namespace k2::battery::hw {
void init(bool warm_reset) { g_batt->service.boot(&g_batt->fs, &g_batt->ckpt, warm_reset); }
void poll(std::uint32_t now_ms, bool may_write) {
    const auto m = k2::power::read_raw();
    g_batt->service.poll(now_ms, m ? m->vbus_mv : 0, m ? m->current_ma : 0, m.has_value(), may_write);
}
Service& service() { return g_batt->service; }
bool monitor_online() { return k2::power::read_raw().has_value(); }
}  // namespace k2::battery::hw
// The power guard: the real Service, polled by the tests themselves.
static std::unique_ptr<k2::guard::Service> g_guard = std::make_unique<k2::guard::Service>();
void stub_guard_reset() { g_guard = std::make_unique<k2::guard::Service>(); }
k2::guard::Service& k2::guard::hw::service() { return *g_guard; }
void k2::guard::hw::poll(uint32_t, k2::Remote&, k2::Ui&) {}   // the worlds' main loop: no guard armed
void k2::guard::hw::fast(uint32_t) {}
// The memory readout cache (k2/core/memstat.hpp): the device poll is a no-op here, tests set the snapshot the pages read.
namespace {
k2::memstat::Snapshot g_memstat = [] {
    k2::memstat::Snapshot s;
    s.ram_total = 98304; s.ram_static = 70000; s.psp_size = 10944; s.psp_now = 9000; s.psp_low = 7400;
    s.msp_size = 1344; s.msp_low = 1000; s.fs_blocks = 146; s.fs_used = 12; s.fs_block_bytes = 2048;
    s.image_bytes = 650000; s.flash_bytes = 718848; s.fs_valid = true; s.ok = true;
    return s;
}();
}  // namespace
static bool g_scrub_ok = true;
static std::uint32_t g_scrub_erased = 0;
void stub_memstat_set(const k2::memstat::Snapshot& s) { g_memstat = s; }
void stub_memstat_scrub(bool ok, std::uint32_t erased) { g_scrub_ok = ok; g_scrub_erased = erased; }
namespace k2::memstat {
void poll(std::uint32_t, bool) {}
Snapshot snapshot() { return g_memstat; }
bool scrub_storage(std::uint32_t& erased) { erased = g_scrub_erased; return g_scrub_ok; }
}  // namespace k2::memstat
unsigned k2_stub_card_gets = 0;
unsigned k2_stub_lib_gets = 0;
unsigned k2_stub_twin_gets = 0;
namespace k2::report_card::hw {
// The reads follow report_card_hw.cpp: a held scratch arena (a screenshot's strips) reads as no card.
std::size_t list(std::span<Card> out) { return scratch::held() ? 0 : g_cf->store.list(out); }
std::size_t numbers(std::span<std::uint16_t> out) { return scratch::held() ? 0 : g_cf->store.numbers(out); }
std::size_t all_numbers(std::span<std::uint16_t> out) { return scratch::held() ? 0 : g_cf->store.all_numbers(out); }
std::size_t numbers_with_lists(std::span<std::uint16_t> out, std::uint64_t& multi) { multi = 0; return scratch::held() ? 0 : g_cf->store.numbers_with_lists(out, &multi); }
bool list_of(std::uint16_t no, std::uint32_t& sid, ListTag& t) { return !scratch::held() && g_cf->store.list_of(no, sid, t); }
std::size_t group(std::uint16_t no, std::span<std::uint16_t> out) { return scratch::held() ? 0 : g_cf->store.group(no, out); }
bool last_list(std::uint32_t sid, std::uint8_t cls, ListTag& t) { return !scratch::held() && g_cf->store.last_list(sid, cls, t); }
std::uint16_t entry_for(const Identity& id) { return scratch::held() ? 0 : g_cf->store.entry_for(id); }
bool load_caps(std::uint16_t no, pd::SourceCaps& out, std::uint16_t& pdp_w) {
    out = {};
    pdp_w = 0;
    if (scratch::held() || no == 0) return false;
    std::uint32_t sid = 0;
    ListTag tag{};
    if (!g_cf->store.list_of(no, sid, tag) || tag.n == 0) return false;
    Card c{};
    const bool have_c = g_cf->store.get(no, c);
    if (tag.clamped && have_c) unclamp_v1(tag, c);
    to_source_caps(tag, out);
    pdp_w = have_c && c.id.pdp_w ? c.id.pdp_w : tag.w;
    return out.valid && out.num_pdos > 0;
}
std::uint32_t generation() { return g_card_gen; }
bool find(std::uint32_t fp, Card& c) { return !scratch::held() && g_cf->store.find(fp, c); }
bool get(std::uint16_t no, Card& c) { ++k2_stub_card_gets; return !scratch::held() && g_cf->store.get(no, c); }
std::span<const std::uint8_t> ext(std::uint16_t no) {   // as report_card_hw.cpp: under the caller's lease, at kExtOff
    if (!scratch::held()) return {};
    return g_cf->store.ext(no, {scratch::arena() + kExtOff, deep::kMaxBlob});
}
std::span<const std::uint8_t> steps_blob(std::uint16_t no, std::span<std::uint8_t> buf) {
    if (scratch::held()) return {};
    return g_cf->store.steps_blob(no, buf);
}
std::size_t steps(std::uint16_t no, std::span<ct::Step> out, ct::DeepChecks* deep) {
    return scratch::held() ? 0 : g_cf->store.steps(no, out, deep);
}
Err put(Card& c) { const Err e = g_cf->store.put(c); if (e == Err::Ok) ++g_card_gen; return e; }
bool locked_out();
int k2_stub_card_busy = 0;   // a test sets it: that many puts find the scratch arena held (Err::Busy)
Err put(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk, std::span<const ct::Step> steps_list, std::span<const std::uint8_t> prov,
        std::uint8_t dropped, const ct::DeepChecks* deep) {
    if (k2_stub_card_busy > 0) { --k2_stub_card_busy; return Err::Busy; }
    if (locked_out()) return Err::Busy;
    const Err e = g_cf->store.put(c, prev, had, blk, steps_list, prov, dropped, deep);
    if (e == Err::Ok) ++g_card_gen;
    return e;
}
int k2_stub_spec_busy = 0;   // a test sets it: writable() reads false that many times
bool writable() { if (k2_stub_spec_busy > 0) { --k2_stub_spec_busy; return false; } return !scratch::held() && !locked_out(); }
Err put_spec(Card& seed, std::span<const std::uint8_t> blob) { const Err e = g_cf->store.put_spec(seed, blob); if (e == Err::Ok) ++g_card_gen; return e; }
Err put_spec_fill(Card& seed, SpecFill fill, void* ctx) { const Err e = g_cf->store.put_spec(seed, fill, ctx); if (e == Err::Ok) ++g_card_gen; return e; }
bool ident_of(std::uint16_t no, std::span<std::uint8_t, kSideIdent> out) { return !scratch::held() && g_cf->store.ident_of(no, out); }
bool prov_of(std::uint16_t no, std::span<std::uint8_t, kSideProv> out, bool spec) {
    return !scratch::held() && (spec ? g_cf->store.spec_prov(no, out) : g_cf->store.prov_of(no, out));
}
bool k2_stub_card_stepped = false;   // a test sets it: a Scope's writes go stepped (one flash step a call, Again), as on the K2
WriterLock g_card_lock;              // the real lock (k2/chargertest/card_lock.hpp) on the stub clock
bool locked_out() {
    switch (g_card_lock.gate(g_cf->store.busy(), g_stub.ms)) {
    case WriterLock::Gate::Open: return false;
    case WriterLock::Gate::Wait: return true;
    case WriterLock::Gate::Drop: break;
    }
    g_cf->store.abandon();
    g_card_lock.dropped();
    return false;
}
Scope::Scope(Owner o) {
    g_card_lock.enter(o);
    g_cf->store.stepped(k2_stub_card_stepped);
}
Scope::~Scope() {
    g_cf->store.stepped(false);
    g_card_lock.leave(g_cf->store.busy(), g_stub.ms);
}
bool busy() { return g_cf->store.busy(); }
void abandon(Owner o) {
    if (!g_cf->store.busy() || (o != Owner::None && g_card_lock.owner() != o)) return;
    g_cf->store.abandon();
    g_card_lock.dropped();
}
Err spec_card(Card& seed, bool& wrote) {
    wrote = false;
    if (scratch::held()) return Err::Busy;
    const Err e = g_cf->store.spec_card(seed, wrote);
    if (wrote && e != Err::Again) ++g_card_gen;
    return e;
}
Err spec_section(std::uint16_t no, SpecFill fill, void* ctx) {
    if (scratch::held()) return Err::Busy;
    const Err e = g_cf->store.spec_section(no, fill, ctx);
    if (e == Err::Ok) ++g_card_gen;
    return e;
}
Err trim_step(std::uint16_t keep) {
    if (scratch::held()) return Err::Busy;
    if (!g_cf->store.trim_step(keep)) return Err::NotFound;
    ++g_card_gen;
    return Err::Ok;
}
int k2_stub_run_full = 0;   // a test sets it: put_run answers Full that many times
Err put_run(std::uint16_t no, std::size_t total, fs::Fs::Fill fill, void* ctx, bool trim) {
    if (k2_stub_run_full > 0) { --k2_stub_run_full; return Err::Full; }
    if (scratch::held()) return Err::Busy;
    return g_cf->store.put_run(no, total, fill, ctx, trim);
}
std::size_t run_size(std::uint16_t no) { return g_cf->store.run_size(no); }
std::size_t run_read(std::uint16_t no, std::size_t off, std::span<std::uint8_t> out) { return g_cf->store.run_read(no, off, out); }
bool run_seen(std::uint16_t no, RunSeen& out) { return g_cf->store.run_seen(no, out); }
bool has_spec(std::uint16_t no) { return !scratch::held() && g_cf->store.has_spec(no); }
bool each_row(RowVisit v, void* ctx) { if (scratch::held()) return false; g_cf->store.each_row(v, ctx); return true; }
bool last_spec(std::uint16_t& no) { if (scratch::held()) return false; no = g_cf->store.last_spec(); return true; }
bool last_ct(const Identity& id, std::uint16_t& no) { if (scratch::held()) return false; no = g_cf->store.last_ct(id); return true; }
bool spec_families(std::uint16_t no, std::uint16_t& families) { if (scratch::held()) return false; families = g_cf->store.spec_families(no); return true; }
bool card_of(const Identity& id, std::uint16_t& no) { if (scratch::held()) return false; no = g_cf->store.card_of(id); return true; }
bool last_run(std::uint16_t& no) { if (scratch::held()) return false; no = g_cf->store.last_run(); return true; }
Err bump_run(std::uint16_t no, RunSeen& out) {
    if (scratch::held()) return Err::Busy;
    const Context cx = context();
    return g_cf->store.bump_run(no, std::uint16_t(cx.boots), cx.uptime_s, out);
}
std::size_t spec_blob(std::uint16_t no, std::span<std::uint8_t> buf) { return scratch::held() ? 0 : g_cf->store.spec_blob(no, buf).size(); }
Err rename(std::uint16_t no, std::string_view n) { const Err e = g_cf->store.rename(no, n); if (e == Err::Ok) ++g_card_gen; return e; }
Err remove(std::uint16_t no) { const Err e = g_cf->store.remove(no); if (e == Err::Ok) ++g_card_gen; return e; }
Context context() { return {.fw = 0x0FF2C610, .boots = 4, .uptime_s = g_stub.ms / 1000}; }
bool poll(bool, bool) { return false; }
bool ready() { return !k2_stub_rings_off; }
bool full() { return false; }
}  // namespace k2::report_card::hw

namespace k2::fs {
bool rings_ready() { return !k2_stub_rings_off; }
}  // namespace k2::fs

// The Black Box diagnosis on the K2: the screens read g_stub.diag_report (a test feeds a fixture through the real analyser).
namespace k2::pd::diag::live {
void poll(std::uint32_t) {}
const Report& report() { return g_stub.diag_report; }
State state() { return static_cast<State>(g_stub.diag_state); }
std::uint16_t sessions() { return g_stub.diag_state == 2 ? 1 : 0; }
std::uint32_t session_ms() { return 0; }
void verdict_text(std::span<char> out) { k2::pd::diag::verdict(g_stub.diag_report, out); }
}  // namespace k2::pd::diag::live

// The HID Black Box push mode: the main loop calls its service pass; the worlds never start it.
namespace k2::trace_hid_hw {
void service() {}
bool active() { return false; }
}  // namespace k2::trace_hid_hw

// K2 > Boot info: the record of this boot (the default snapshot, a fixed firmware string).
namespace k2::bootinfo {
void collect(Snapshot& s) { s = Snapshot{}; }
}  // namespace k2::bootinfo

#ifndef K2_WORLD_STUBS   // the worlds link the real src/core/lim_comeback.cpp
namespace k2::limcomeback {
bool save(const pd::LimConfig& cfg) {
    if (g_stub.lim_comeback_save_fail || !pd::lim_config_valid(cfg)) return false;
    g_stub.lim_comeback_saves++;
    g_stub.lim_comeback_cfg = cfg;
    g_stub.lim_comeback_present = true;
    return true;
}
void clear() {
    g_stub.lim_comeback_clears++;
    g_stub.lim_comeback_present = false;
    g_stub.lim_comeback_cfg = {};
}
bool begin(bootmode::Mode, bool) { return false; }
bool pending() { return false; }
const pd::LimConfig& config() { return g_stub.lim_comeback_cfg; }
void consume() {
    g_stub.lim_comeback_consumes++;
    g_stub.lim_comeback_present = false;
}
}  // namespace k2::limcomeback
#endif

// core/port_cable.cpp is not in the UI test library: no port cable is held on these screens.
namespace k2::port_cable {
bool present() { return true; }
void cancel() {}
}  // namespace k2::port_cable
