// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#pragma once
#include "k2/drivers/usbcfg.hpp"
#include "k2/pd/pd_reread.hpp"
#include "k2/pd/emk_scan.hpp"
#include "k2/ui/uiprefs.hpp"
#include "k2/chargertest/cablepref.hpp"
#include "k2/core/memstat.hpp"
#include <stdint.h>
#include <optional>
#include <vector>
#include <string>
#include "k2/fastcharge/fc_scan.hpp"
#include "k2/fastcharge/ufcs_probe.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/dpdm.hpp"
#include "k2/pd/emrec.hpp"
#include "k2/pd/usb_link.hpp"
#include "k2/fastcharge/fastcharge.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/core/storage.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/pd/transcap.hpp"
#include "k2/drivers/mode_ram.hpp"
#include "k2/chargertest/charger_journal.hpp"
#include "k2/core/rd_intent.hpp"
#include "k2/core/rescan.hpp"
#include "k2/pd/pd_survey.hpp"
#include "k2/twin/twin_hw.hpp"
#include "k2/pd/diag.hpp"
#include <initializer_list>
#include <utility>
struct StubState {
    StubState();   // also forgets what the Charger and Cable tabs held (k2/core/held.hpp): a new stub is a new charger and cable
    uint32_t ms = 1000;
    uint32_t serial = 0x4ED13138;   // this K2's serial (device_serial::value)
    // The charger-test journal as the boot finds it (load() answers journal_load) and what the page wrote back.
    k2::charger_journal::Replay journal{};
    bool journal_load = false, rd_inherited = false;
    int journal_finishes = 0, journal_resumes = 0, journal_attempts = 0, journal_metas = 0, rd_releases = 0;
    // The journal's polled jobs (arm = rows and header of a run start, replan = the changed rows). A job needs `arm_pumps` /
    // `replan_pumps` pump() calls to finish (0 = one per row plus the header, as the real one writes them).
    int journal_arms = 0, journal_pumps = 0, journal_cancels = 0, journal_replan_starts = 0;
    int arm_pumps = 0, replan_pumps = 3;
    uint32_t pump_ms = 0;   // how long one journal pump takes
    // The stage at START: `stage_busy` prep steps until it is clear (0 = clean), `stage_fail`: the first step fails (voided, then
    // the erases go on); `prep_steps` counts prep_step() calls.
    int stage_busy = 0, prep_steps = 0;
    bool stage_fail = false;
    bool journal_job = false, journal_job_arm = false, journal_arm_open = false;   // a job runs / it is the arm / arm or meta still due
    int journal_job_left = 0;
    // The noted-but-unwritten state of the real journal: rows whose result is to go into a section file, and a plan whose section
    // files differ from the flash (a replan job: `replan_pumps` pump() calls, one file each, then the header).
    std::vector<size_t> journal_noted;
    bool journal_plan_dirty = false;
    int journal_replan_left = 0;
    int journal_writes_in_arm = 0;   // step / phase / replan writes between arm_start() and meta(): there must be none
    std::string journal_log;         // one letter per hw call: A arm_start, P pump, H arm done, M meta, F phase, S step, R replan done, N finish
    int journal_skips = 0, journal_skips_before_finish = 0;   // Skip rows journaled, and how many came before any Finish
    std::vector<size_t> journal_skip_rows_before_finish;      // which rows those were
    // Every journal write (step / replan / phase) and how many of them landed while the probe said a row was in flight.
    // A test points `journal_quiet` at the page's Runner::quiet(); null = not probing.
    int journal_writes = 0, journal_writes_quiet = 0, journal_phase_writes = 0, journal_replans = 0;
    bool (*journal_quiet)() = nullptr;
    std::vector<uint8_t> journal_verdicts;   // the last verdict journaled for each step index (0xFF = never written)
    k2::charger_journal::RunMeta journal_meta{};   // the last meta the page journaled
    // What the scratch arena looked like while the boot replayed the journal: the holder's tag (null = none) and whether the
    // Replay the caller handed over lies in the arena. The Replay is too big to keep in .bss: it is transient.
    const char* journal_load_owner = nullptr;
    bool journal_load_in_arena = false;
    k2::pd::SourceCaps caps{};
    // PD limiter (fusb302::limit_*): what limit_status() reports, the refusal the next arm gets, and the calls seen.
    k2::pd::LimStatus lim{};
    k2::pd::LimRefusal lim_refusal = k2::pd::LimRefusal::None;
    uint32_t lim_arm_mw = 0;
    k2::pd::LimConfig lim_arm_cfg{};
    int lim_arms = 0, lim_offs = 0;
    bool lim_held = false;               // limit_holds_sink(): set, or implied by Injected / Limited
    bool lim_arm_seeded = true;          // the last arm's seed flag
    int lim_arm_resets = 0;              // hard_resets when the last arm was made (proves reset-then-arm)
    bool lim_comeback_save_fail = false;
    bool lim_comeback_present = false;
    int lim_comeback_saves = 0, lim_comeback_clears = 0, lim_comeback_consumes = 0;
    k2::pd::LimConfig lim_comeback_cfg{};
    bool far_sink = false;               // fusb302::far_sink_seen(): a far sink's Request this attach
    bool listen_on = false;                // fusb302::listen_active()
    k2::pd::Emarker em{};
    k2::cable_full::Full cable_full{};     // what fusb302::cable_extra() returns (the Cable tab's SVID / mode rows)
    int full_scans = 0;                    // cable_scan_full() calls (each also counts in `scans`)
    k2::pd::CableLimits cable_limits{};
    k2::pd::Revision source_revision{};
    k2::pd::VdmInfo vdm{};
    k2::pd::VdmInfo sink_vdm{};
    k2::pd::AppleInfo apple{};             // what fusb302::apple_info() returns (the lab-only readout's last run)
    bool cable_tb = false;
    k2::emk_variant::Answered cable_ans{};   // what fusb302::cable_answered() returns (the Cable tab's Answered row)
    k2::raclass::PullDown pull_down = k2::raclass::PullDown::NotProbed;   // what fusb302::pull_down() returns (a silent cable's chip)
    k2::raclass::PullDown presence = k2::raclass::PullDown::Cc1;          // what fusb302::presence_verdict() returns (the cable is there)
    int presence_probes = 0;
    k2::emk_attached::ReadInfo cable_read{};                              // what fusb302::last_cable_read() returns
    bool retry_start_ok = true;                                           // fusb302::cable_retry_start() takes it
    bool retry_direct = false;
    k2::emk_retry::State retry_state = k2::emk_retry::State::Off;         // fusb302::cable_retry_state()
    int retry_starts = 0, retry_stops = 0, retry_finishes = 0;
    k2::pd::fusberr::Counters fusb_err{};                                 // fusb302::error_counts()
    k2::pd::VconnFault vconn_fault = k2::pd::VconnFault::None;            // fusb302::vconn_fault()
    k2::usblink::Link ul{};               // what fusb302::usb_link() returns (the USB / Data rows of the Connection page)
    uint8_t cc = 1;
    k2::pd::Contract contract{};
    std::uint32_t req_period_ms = 0;      // what fusb302::request_period_ms() returns
    k2::pd::SinkCapsSeen sink_seen{};
    k2::pd::IqStatus iq_status{};
    bool iq_running = false;
    k2::pd::IqRefusal iq_refusal = k2::pd::IqRefusal::None;
    int iq_starts = 0, iq_aborts = 0;
    k2::pd::XiaomiTrace xm{};             // the sink's Request / Xiaomi chain record (fusb302::xiaomi_trace)
    // A source that lists SVID 0x2717 (model_units): a unit detach clears the sink's chain state as the real sink does, a PD attach
    // runs the chain again (mi_authed) and leaves mi_xm as the trace (the list before the chain in mi_xm.pre).
    bool mi_svid = false, mi_authed = false;
    k2::pd::XiaomiTrace mi_xm{};
    k2::pd::SourceCaps epr_info_caps{};   // the list an informational EPR_Get_Source_Cap returned
    int epr_info_asks = 0; bool epr_info_forced = false; k2::pd::Err epr_info_err = k2::pd::Err::Ok;
    bool link_inline = false, inl = false, sink_downstream = false, scan_confirmed = false, self_powered = false;
    k2::raguard::WaitKind wait_kind = k2::raguard::WaitKind::Unknown;   // fusb302::wait_kind / set_wait_kind
    bool caps_this_attach = false;        // fusb302::caps_this_attach()
    uint8_t pin = 0;                         // fusb302::pin_rd() override (0 = derive from self_powered: CC2)
    uint8_t trial_line = 0, trial_moves = 0; bool trial_live = false; uint8_t trial_cut = 0;   // fusb302::line_trial(): the direct-plug fallback's line / moves / live
    bool vendor_busy = false;   // fusb302::vendor_busy(): the vendor question is running
    bool bus_powered = false, supply_decided = true;   // power_source: no host and VBUS at boot / the host window is over
    bool usb_configured = true;              // usb::configured(): a host enumerated the HID link (the reboot world has none)
    bool rd_run = false, vbus_on_rd = false, pm_after_rd = false;
    bool reread_hold = false;                // fusb302::reread_own_hold(): a finished re-read's own leftover PDO 1 hold
    int reread_starts = 0; bool reread_start_ok = true;
    int emk_cycles = 0; bool emk_cycle_ok = false;   // rescan::emarker_cycle(): calls / its answer (false = refused)
    k2::ctcable::Choice eekeep_armed{};   // eekeep::spoof_user_armed (the remembered Spoof-page pick)
    k2::ctcable::Choice eekeep_user{};    // eekeep::spoof_user(): a boot's re-armed spoof
    int rescan_presents = 0; bool rescan_present_ok = true; k2::ctcable::Choice rescan_present_cable{};   // rescan::present (a presented read's comeback)
    k2::pd::RereadStatus reread_st{};   // fusb302::reread_status(): Idle by default (a VID read before START ends on the next tick)   // fusb302::reread_start(): the Rd-presenting wake (asks counted, refusal settable)
    int reread_take_overs = 0;               // fusb302::reread_take_over(): a tool (PD Stress, twin run) took the re-read's attach over
    std::uint8_t idle_wake_hold = 0;         // fusb302::idle_wake_line(): the Wake sleeping port's Rd hold
    std::uint8_t floating_cc = 0;            // fusb302::floating_cc(): lines the scan's Rd probe found floating
    std::int32_t open_cc_mv[2] = {-1, -1};   // fusb302::open_cc_mv(): the settled open readings of CC1 / CC2
    int rd_run_changes = 0;
    int rd_pauses = 0;       // rd_for_run_pause(): Rd off that keeps the scanned cable
    bool xiaomi_chain = false;   // the sink's vendor auth chain is in flight (fusb302::vdm_chain_active)
    bool ra_on = false, ra_refuse = false;   // fusb302::ra_set(): the Ra mode, and a forced refusal
    // model_ra: ra_set judges `sink` with the driver's rule (emkra::check; the own holds incl. pd::run_left_hold), run_left being
    // the driver's mark: set by run_left_mark() at a run's end, cleared by the next run's Rd.
    bool model_ra = false, run_left = false;
    // ra_detach (with model_ra): ra_set(true) on an attached partner (caps.active_cc != 0, no pin) detaches it as the driver does
    // (detach_reset: caps, contract and VBUS gone); the source is back at the next rd_for_run(true), caps and 5 V contract as before.
    bool ra_detach = false, ra_back = false;
    // one_wire: the line of a one-wire cable's CC wire (pattern ra-on-the-cable-cc; 0 = a normal plug). ra_one_wire() names it while the
    // Ra mode is on (the driver's 500 ms hold is test_fusb302_scan's); one_wire 1 under the Ra: a Pd unit's attach brings no contract
    // (the source sees an Ra and no Rd).
    std::uint8_t one_wire = 0;
    int ra_detaches = 0;
    // ra_dark (with ra_detach): a source that stays dark after the Ra blink (a power bank): neither the Rd (rd_for_run) nor the CC cycle
    // (rescan::request) brings it back; a plain unit_attach with no Ra mode after the Rd was off does (what `pd attach` is, counted in
    // ra_wakes), unless ra_deaf. ra_attached_ons counts the Ra arms that left an attached source alone (ra_set_attached).
    bool ra_dark = false, ra_deaf = false;
    // ra_unseen (with ra_detach): a source that never saw the Ra blink detach (a power bank, hardware 2026-11-28): VBUS stays up, the K2 lost its
    // caps and contract, and the source says nothing again until a Hard Reset or a Get_Source_Cap (both bring caps and the 5 V contract back,
    // not the cable read: the test raises spoof_requests), unless ra_deaf (a source that answers neither: a non-PD one).
    bool ra_unseen = false;
    // needs_gap (with ra_detach): a detached source reads the presented cable again (spoof_requests++, as a source that attaches does) at
    // the Rd that follows a real gap only: the Rd must have been off for kRdOffGapMs of *clock (the test's clock) since the Ra detached it
    // (ra_set) or the K2 took the Rd off (rd_for_run_pause / unit_detach); a shorter Rd-off is no detach to the source and it stays as it
    // was (dark, no caps). Without needs_gap the source is back at the first Rd and reads the cable at once.
    bool needs_gap = false;
    bool unit_asks = false;                  // every Pd unit attach makes the source ask the cable (spoof_requests++ with the Ra and the spoof on)
    bool no_ask = false, hr_asks = false;    // the returning source never asks the cable / a Hard Reset makes it ask (spoof_requests++ with the Ra and the spoof on)
    const std::uint32_t* clock = nullptr;
    std::uint32_t rd_off_t0 = 0;
    int rd_on_while_gap = 0;                 // set_rd(true) calls that came before the gap was over (needs_gap)
    int ra_wakes = 0, ra_attached_ons = 0;
    k2::pd::SourceCaps ra_held_caps{};
    k2::emkra::Refuse ra_why = k2::emkra::Refuse::None;
    int ra_ons = 0, ra_offs = 0;             // ra_set(true) / (false) that changed the mode
    int ra_owned = 0;                        // ra_run_own() calls that found the Ra mode on (a run took it over)
    bool ra_port = false;                    // the standing Ra is the port's cable (`pd attach --cable`)
    bool ra_run = false;                     // the Ra mode is run-owned (survives a detach): ra_run_own() sets, ra_run_release() / Ra off clear
    // The Rd comeback (k2/core/rd_comeback.hpp) and the planned re-attach's Rd gap (fusb302::rd_glitch_begin/end).
    k2::rdintent::Intent rdc_found{};        // rdcomeback::found(): what the boot's marker said (None = an ordinary boot)
    k2::ctcable::Choice rdc_run_cable{};     // the last rdcomeback::set_run_cable()
    int rdc_run_sets = 0, rdc_begins = 0, rdc_ends = 0, rdc_drops = 0;
    bool rdc_begin_ok = true;                // begin_reattach()'s answer: the record is on the volume
    k2::ctcable::Choice rdc_begin_cable{};   // the identity begin_reattach() was asked to record
    int ra_at_first_rd = -1;                 // 1 when the Ra mode was already on at the run's first Rd edge, 0 when not, -1 no Rd yet
    int glitch_begins = 0, glitch_ends = 0;  // rd_glitch_begin / rd_glitch_end (rd_gap_begin / rd_gap_end count in both, and in gap_*)
    int gap_begins = 0, gap_ends = 0;        // rd_gap_begin / rd_gap_end: the engine's detach check as a real detach
    std::uint32_t gap_max_ms = 0;            // the last rd_gap_begin's longest gap
    int ra_ons_at_glitch = -1;               // ra_ons when the first gap opened: the Ra went on BEFORE the Rd edge
    bool ra_on_at_glitch = false;
    int force_line = 0;                      // fusb302::set_force_line()
    bool run_owner = false;                  // fusb302::set_run_owner(): a charger-test run owns the line (the idle wake stays off)
    int cmd_detaches = 0;                    // fusb302::cmd_detach(): the run's last resort after a failed 5 V release
    bool idle_wake = false;                 // fusb302::set_idle_wake(): Settings > Wake sleeping port, applied now
    int unit_detaches = 0, unit_attaches = 0, unit_holds = 0; bool legacy_attach = false;   // charger test units
    bool cmd_detached = false;               // fusb302::cmd_detached(): `pd detach`, ended by any unit attach
    bool pd_chatter = false;        // a Legacy attach whose charger never goes PD-quiet
    bool model_units = true; int32_t unit_vbus_mv = 5000;   // detach drops VBUS, attach restores it (and a 5 V contract)
    uint32_t delays_ms = 0;
    void (*delay_hook)() = nullptr;   // runs inside delay_ms, like usb::service() runs remote presses on the K2
    int rescans = 0, scans = 0, new_sources = 0, clear_sources = 0, cc_detaches = 0;
    // Refresh (core/rescan.hpp): what the stub request() answers and how often the page asked; the driver half of it
    int rescan_requests = 0; k2::rescan::Result rescan_result = k2::rescan::Result::Passive;
    int refresh_asks = 0; k2::pd::Err refresh_err = k2::pd::Err::Ok; bool legacy_active = false;
    k2::pd::BusyWhy busy = k2::pd::BusyWhy::None;   // what holds the driver when request_err is Busy
    int rdc_rescan_begins = 0; bool rdc_rescan_ok = true, rdc_rescan_landing = false;
    // The survey (core/survey.hpp): the page reads this table; tests fill it through start()/set(), on_refresh() is counted.
    k2::pd::Survey survey; bool unit_dark = false; k2::pd::SourceCaps unit_caps{};   // a unit detach left the source dark until the next Rd (unit_attach or rd_for_run(true))
    int survey_refreshes = 0, survey_cancels = 0; int survey_link_resets = 0; k2::rescan::Result survey_last = k2::rescan::Result::Busy;
    k2::pd::EmarkerMode last_scan_mode = k2::pd::EmarkerMode::Vconn;
    bool scan_result = true;           // what read_emarker() returns
    void (*on_scan)() = nullptr;   // called inside read_emarker: lets a test capture the scanning screen
    // The stepped read (cable_scan_start/poll/finish): polls that read Running before Done (0: done at the first poll, the
    // synchronous path), whether one is in flight, and cable_gap_running() answers left (true) for the CC cycle.
    int scan_steps = 0, scan_left = 0;
    bool scan_live = false;
    k2::emk_scan::Cut scan_cut{};   // cable_scan_cut() after a read that ended with no result
    int gap_left = 0;
    int probe_steps = 0, probe_left = 0;   // a missed stepped read's pull-down probe: ra_probe_running() answers probe_left (true)
    std::uint32_t session = 1;         // fusb302::session()
    std::uint32_t cable_seq = 0;       // fusb302::cable_seq()
    k2::power::Metrics pm{};
    bool pm_online = true;
    bool pm_fresh = true;         // power::fresh(): false = the chip stopped answering, pm keeps its last values
    int32_t vbus_ceiling_mv = 0;  // > 0: a request moves VBUS to its target, clamped here (a converter that stops short); a release goes back to 5 V
    bool pm_fast_set = false;     // pm_fast_mv overrides power::vbus_fast_mv(); unset it follows pm.vbus_mv
    int32_t pm_fast_mv = 0;       // pm is the 2.5 s average, this the un-averaged latest sample
    bool pm_display_set = false;       // pm_display is what power::read_display() returns; unset it follows pm
    k2::power::Metrics pm_display{};   // the One Euro filtered view; pm above is the 2.5 s average
    k2::power::Chip power_chip = k2::power::Chip::Ina226;
    k2::dpdm::Pair dpdm_drive = k2::dpdm::kIdle;   // what the K2 itself drives on D+/D-
    std::optional<k2::adc::Reading> adc;
    std::uint32_t (*ripple_fn)(std::span<std::uint16_t, k2::adc::kRippleSamples>, std::uint8_t) = nullptr;
    k2::fastcharge::Protocol fc = k2::fastcharge::Protocol::Pending;
    k2::vooc::Live vooc{};             // fastcharge::vooc_live(): the inline VOOC monitor's live view
    int polls = 0;
    k2::pd::SinkStatus sink{};
    k2::pd::IdStatus ident{};
    k2::pd::ProbeStatus probe{};
    k2::pd::ExtInfo ext{};
    std::uint8_t status_rx = 0;      // fusb302::source_status_rx()
    k2::pd::SourceReadout asked{};   // fusb302::source_readout()
    int probes = 0; unsigned probe_asks = 0; bool probe_ok = true;   // probe_start() calls and its answer
    k2::pd::Err request_err = k2::pd::Err::Ok;
    k2::pd::Choice last_choice{};
    bool last_confirmed = false, last_over_load = false;
    bool accept_requests = false;   // sink_request bumps sink.accept_at (PD Spec fixed steps complete: whole runs finish)
    int requests = 0, releases = 0, hard_resets = 0, getcaps = 0, identifies = 0, sce_asks = 0;
    int lab_hard_resets = 0;              // of those, sent with the lab-inline override (sink_hard_reset(true))
    bool hard_reset_refuses = false;      // sink_hard_reset() refuses (no CC): nothing goes out
    bool list_left = false;   // fusb302::list_left(): the K2's Rd is off, the list in hand is the last attach's
    k2::pd::TriggerRefusal trig_refusal = k2::pd::TriggerRefusal::None;   // fusb302::trigger_refusal(): a sink sits behind the K2
    uint32_t sink_cap = 0;
    unsigned in_use_calls = 0;   // fusb302::sink_in_use()
    int32_t sink_vbus = 0;
    bool identify_ok = true;
    bool pd_traffic = false;      // fusb302::pd_traffic(): a PD message was seen this attach
    bool pd_seen_attach = false;  // fusb302::pd_seen_attach(): the same, cleared only by a new attach
    k2::pd::OverLoadFacts ol_facts{};   // fusb302::over_load_facts(): .far_pd_message = the sink answered this attach
    std::uint32_t typec_ma_val = 0;     // fusb302::typec_ma(): the source's advertised Rp current
    bool ident_wait = false;      // identify_busy(): an alone-Identify still waiting for its contract
    bool ident_alone_active = false;   // identify_alone_active(): alone-Identify active / holding Rd
    bool ident_current = false;   // identify_current(): the stored Identify answers belong to this attach
    bool ident_source = false;    // that Identify asked an attached source (false = the device alone on the K2)
    bool drp_seen = false;        // set_wait_kind(DualRolePort) latch
    bool source_is_drp = false;   // source_is_drp() override
    k2::pd::Identity ident_identity{};
    k2::pd::ExtInfo ident_ext{};
    std::array<std::uint16_t, k2::pd::kMaxSvids> ident_svids{};
    std::uint8_t ident_num_svids = 0;
    int fc_stops = 0, fc_scans = 0;
    // The SuperVOOC trigger glue (svooc_trig, stubbed outside the SuperVOOC world): what the charger test's ceiling stage asked.
    int svooc_starts = 0, svooc_stops = 0;
    uint8_t svooc_refusal = 0;        // svooc::Refusal the next start returns (0 = none: it runs)
    bool svooc_usb_a = false;         // the usb_a flag of the last start
    uint8_t svooc_profile = 0;        // svooc::Profile of the last start
    bool svooc_run = false;           // running()
    uint8_t svooc_n_asks = 0;         // the snapshot's asks (100 mA words below) and ceiling word
    uint16_t svooc_ceiling = 0;
    int32_t svooc_vmax_mv = 0;        // the snapshot's report.vbus_max_mv (the top VBUS the trigger saw)
    uint16_t svooc_asks[8] = {};
    uint8_t svooc_after = 0;          // polls the last ask stood for
    int fc_starts = 0, fc_inline_ok = 0;   // fctrig::start calls, and those carrying the override
    int fc_start_mv = 0;
    bool fc_confirmed = false;
    int fc_start_fail = 0;       // k2::fc::Fail returned by fctrig::start while non-zero
    int fc_retargets = 0, fc_retarget_mv = 0, fc_retarget_fail = 0;   // fctrig::set_target calls
    int max_vbus_mv = 36000;     // power::max_vbus_mv() of the stub (INA226)
    int max_request_mv = 36000;  // power::max_request_mv() of the stub (INA226)
    int fc_state = 0;            // k2::fc::State returned by the fctrig stub
    int fc_status_fail = 0, fc_status_ident = 0;   // the status()'s fail (k2::fc::Fail; non-zero: a started session reads Failed) and VOOC ident (0xAC)
    k2::fc::Caps fc_caps;        // fctrig::caps() of the stub: what the SCP / UFCS sessions read
    int fc_lines = -1;           // fastcharge::lines() of the stub (a k2::fastcharge::Protocol), -1: the same as fc
    int dcp_lines = 0;           // fastcharge::dcp_lines() of the stub (k2::fastcharge::DcpCheck: 0 invalid, 1 open, 2 shorted)
    bool fc_critical = false;    // fctrig::paint_critical(): an engine window the idle hook does not service
    bool fc_open_on_start = false;   // fctrig::start opens an engine window (fc_critical) at once for a protocol Engine::blocks_paint names (FCP, SCP, VOOC, UFCS, VIVO; not the QC handshake)
    void (*fc_start_hook)(int proto) = nullptr;   // called at the top of fctrig::start: what the screen holds as the engine is about to start
    bool fc_answers = false;    // fctrig::start reaches Active (the charger answered); false stays Negotiating forever
    int fc_proto = 0, fc_target_mv = 0;   // the fctrig stub's status protocol and target
    bool fc_scanning = false;    // fctrig::scan_running
    bool fc_pd_exit = false;     // fctrig::pd_exit_active: the FC request is leaving the K2's own PD session (the attach session changes)
    bool fc_guard_none = false;  // fctrig::guard_reason: the PD exit's own PD-silent attach reads as no contract
    int fc_scan_step = 0;
    int fc_scan_fail = 0;        // k2::fc::Fail returned by fctrig::scan_fail()
    k2::ufcs::Tuner ufcs_tuner{};            // fctrig::ufcs_tuner(): the stub's RAM tuner
    bool ufcs_probe_run = false;             // fctrig::ufcs_probe_running(): a probe "runs" until the test clears it
    int ufcs_probe_starts = 0, ufcs_probe_stops = 0;
    int ufcs_probe_refuse = 0;               // k2::ufcs::ProbeStart returned by ufcs_probe_start while non-zero
    std::vector<uint8_t> ufcs_blob;          // what ufcs_probe_blob() returns
    k2::ufcs::ProbeResult ufcs_result{};     // what ufcs_probe_result() returns
    k2::fc::Scanner *reader_scanner = nullptr;  // real UI -> scanner -> fake charger seam
    std::vector<k2::fc::ScanResult> fc_scan_res;   // fctrig::scan_results
    std::vector<k2::emlib::Entry> lib;    // storage::lib_*: the stub library, numbers 1.. in order
    k2::emlib::Err lib_err = k2::emlib::Err::Ok;   // forced error for lib_save_current / lib_remove
    std::optional<k2::emlib::Result> lib_current;  // when set, what lib_save_current() answers
    int lib_saves = 0, lib_removes = 0;
    std::uint32_t spoof_requests = 0;
    std::uint32_t spoof_replies = 0;         // emk_spoof::replies(): answers the armed identity sent (provenance: the spoof answered)
    bool sop_quiet = true;   // survey::sop_quiet(): the charger's SOP' talk to the spoof is over
    bool spoof_on = false;
    int spoof_arms = 0, spoof_disarms = 0;
    uint32_t spoof_generation = 0;
    k2::emrec::Record spoof_record{};
    k2::emk_quirk::Quirks spoof_quirks{};                    // what arm() was given
    std::vector<std::pair<std::uint16_t, k2::emk_quirk::Quirks>> lib_quirks;   // per saved clone (seq -> table)
    k2::emk_spoof::Err spoof_err = k2::emk_spoof::Err::Ok;
    k2::usbcfg::Setting usb_stored{};     // usbcfg::stored() / set()
    int usb_sets = 0;
    k2::uiprefs::Prefs prefs{};           // uiprefs::stored() / set()
    int prefs_sets = 0;
    k2::ctcable::Choice cable_pref{};     // cablepref::stored() / set(): the remembered cable selection, kept across a stub "reboot"
    // true = /cable.cfg holds cable_pref (an explicit one: the stub's default is an explicit Off, so the tests that are not about the
    // default keep running on Off); false = no record, the list starts on cablepref::kDefault (the EPR spoof). clear() sets it false.
    bool cable_pref_set = true;
    int cable_pref_sets = 0, cable_pref_clears = 0;
    bool cable_pref_ok = true;            // false = flash refuses the write
    k2::smoothing::Preset smoothing_applied = k2::smoothing::kDefault;   // power::set_smoothing()
    bool usb_set_ok = true;
    // transition capture stub (k2::transcap): the calls the charger test makes, and a stored capture to find
    k2::transcap::State tc_state = k2::transcap::State::Off;
    k2::transcap::ArmResult tc_arm_result = k2::transcap::ArmResult::Ok;
    k2::mode_ram::Tenant ram_owner = k2::mode_ram::Tenant::None;   // who holds the shared RAM behind a refused arm
    bool tc_freeze_on_arm = false;   // an earlier event (the detach of the cut) freezes the capture before the step's verdict
    bool tc_keep_pending = false;    // keep() was called and the (never written) save has not come: status().keep
    int tc_arms = 0, tc_disarms = 0, tc_triggers = 0, tc_keeps = 0;
    int tc_arm_pos = 0, tc_arm_mv = 0;
    k2::transcap::Tag tc_tag{};      // label() / tag_flags(); arm() starts it fresh (Tool::Remote)
    k2::transcap::Reason tc_reason = k2::transcap::Reason::None;
    uint32_t tc_keep_run = 0;
    int tc_keep_step = -1;
    bool tc_has_meta = false;             // find_stored() answers with tc_meta (run / step must match)
    k2::transcap::Meta tc_meta{};
    const k2::transcap::Rec* tc_rec = nullptr;   // frozen() answers with it once the state is Frozen (a test-built ring)
    bool tc_freeze_on_trigger = false;           // the stub has no clock: a trigger freezes at once
    std::vector<std::vector<uint8_t>> reports;
    void (*on_report)() = nullptr;
    void (*on_log)(const char* line) = nullptr;   // every formatted K2LOG line, uncapped (the world-replay test keeps them timed)
    std::vector<uint8_t> bin_log;          // usb::log_bin(): the K2LOG entries the stub ring holds (whole entries, oldest first)
    uint32_t bin_base = 0;
    bool bin_older = false;
    std::string log_text;                  // usb::log_fmt() text (K2LOG on the host builds), capped; tests search it for log lines
    std::string log_fmts;                  // the raw format strings K2LOG was called with, capped; tests assert fixed text lives in the format, not in a %s
    // The device twin library (storage::twin_*, numbers 1..) and the live proof (twin_hw::live_*), simulated.
    std::vector<std::pair<uint8_t, k2::twin::Twin>> twins;
    unsigned twin_gen = 0;                 // bumped by a save / remove / rename, like storage::generation()
    int twin_learns = 0;                   // learn_from_identify() calls
    k2::twin_hw::Learned twin_learned{};   // what learn_from_identify answers; an Ok one also adds its twin to `twins`
    k2::twin::live::Refusal twin_refusal = k2::twin::live::Refusal::None;   // forced answer of live_start (None = the real runner decides)
    bool twin_reject = false;              // the simulated charger answers the next Request with Reject
    int twin_starts = 0, twin_cancels = 0; // live_start() calls the runner accepted, live_cancel() calls
    std::vector<uint8_t> twin_start_seqs;  // the numbers of the last live_start()
    bool twin_start_confirmed = false;     // ... and its confirm flag
    bool twin_start_keep_wake = false;     // ... and whether the page asked to keep the woken Rd after the run
    // A silent charger woken by the run (Env::wake presents Rd = g_stub.rd_run): its list after twin_wake_ms, or never.
    k2::pd::SourceCaps twin_offer{};
    bool twin_wake_answers = true;
    std::uint32_t twin_wake_ms = 400;
    int twin_unwakes = 0;                  // Rd given back by a failed / cut-short wake (Env::unwake)
    int twin_wake_releases = 0;            // wake_release() calls that gave a held Rd back
    // The source's power claim (twin_hw::facts_now, 0 = not read): an attach drops it, the run's last step asks for it again and ends on the answer.
    std::uint32_t twin_claim_w = 0;
    k2::pd::SourceCaps twin_attach_caps{};   // valid: what the charger lists on the run's attaches (a UGREEN adds its AVS level only later)
    unsigned twin_stamp = 0;               // moves the prediction stamp (twin_hw::predict_stamp) like a new charger list would
    // The inline interrogation (twin_hw::inline_*): the refusal inline_start answers (None = started), the run's status as the
    // test drives it (a finished phase ends the run), and what its learning answers (an Ok one with save adds its twin).
    k2::pd::IqRefusal twin_iq_refusal = k2::pd::IqRefusal::None;
    k2::pd::IqStatus twin_iq_status{};
    k2::twin_hw::Learned twin_iq_learned{};
    int twin_iq_starts = 0, twin_iq_cancels = 0;
    bool twin_iq_busy = false;   // inline_running() reads true: the ports are busy (Ui::ports_busy)
    bool twin_iq_confirmed = false, twin_iq_save = false;
    // twin_hw::save_held: true = the K2 holds a record of the device (saved via twin_learned at once); false = asked inline.
    bool twin_held = false;
    int twin_saves = 0;                    // save_held() calls
    // PD Stress: Soft_Reset asks and the journal file (journal_hw::store()) the stand-in keeps in RAM.
    int ps_soft_resets = 0;
    bool ps_soft_reset_ok = true;
    k2::pd::KaSilence ka_silence = k2::pd::KaSilence::Off;   // the last fusb302::sink_keepalive_silence (PD Spec Check)
    std::vector<uint8_t> ps_file;
    bool ps_file_present = false, ps_write_fails = false;
    int ps_writes = 0, ps_removes = 0;
    // PD Stress saved results (pdstress::store::hw, a littlefs RAM disk): a switch that makes Save fail, and the Save count.
    bool ps_save_fails = false;
    int ps_saves = 0;
    // The HID-cable loop guard (k2/core/loop_guard.hpp): loopguard::locked() answers this.
    bool loop_locked = false;
    // The loop probe: what its Env reads (loopprobe::hw::env()) and its result file (loopprobe::hw::store()), kept in RAM.
    bool lp_pm_ok = true;
    int32_t lp_vbus_mv = 5050, lp_aux_mv = 5010;
    std::vector<uint8_t> lp_file;
    bool lp_file_present = false;
    int lp_writes = 0, lp_cc_holds = 0, lp_spins = 0;
    // The Black Box diagnosis (pd::diag::live): the report the screens read and what it is about (0 none, 1 open, 2 last).
    k2::pd::diag::Report diag_report{};
    uint8_t diag_state = 0;
};
extern StubState g_stub;
extern unsigned k2_stub_card_gets;   // hw::get calls (read or refused), for the capture read count
extern unsigned k2_stub_lib_gets;    // storage::lib_get calls (the saved-cable reads)
extern unsigned k2_stub_twin_gets;   // storage::twin_get calls (the device-twin reads)
void stub_cards_reset();   // empties the RAM-backed report card store
unsigned long long stub_card_read_bytes();   // bytes the card store's volume read since the last stub_cards_reset (flash cost proxy)
void stub_card_cost_reset();   // the card volume's RAM disk cost model counters from zero
double stub_card_cost_ms();    // its cost model since then (RamDisk::cost_ms: measured flash rates)
namespace k2::report_card::hw { extern bool k2_stub_card_stepped; }   // the PD Spec save's writes go stepped, as on the K2
void stub_ps_saved_reset();   // empties the RAM-backed PD Stress saved results
void stub_memstat_set(const k2::memstat::Snapshot& s);   // the snapshot k2::memstat::snapshot() returns in host tests
void stub_memstat_scrub(bool ok, uint32_t erased);       // controls k2::memstat::scrub_storage() in host tests
void stub_guard_reset();      // a fresh guard service (k2::guard::hw)
extern bool k2_stub_rings_off;   // a test sets it: card storage / the Black Box ring did not come up (storage off)
void stub_battery_reset();    // a fresh battery recorder over an empty RAM volume (k2::battery::hw)
// Adds a twin to the stub library (the sink PDO words are the device's own); returns its number.
uint8_t stub_twin_add(const char *name, std::initializer_list<uint32_t> sink_pdos, uint16_t vid = 0, uint16_t pid = 0);
uint8_t stub_twin_add_epr(const char *name, std::initializer_list<uint32_t> sink_pdos, std::initializer_list<uint32_t> epr_pdos);
void stub_twin_reset();    // empties the library and the simulated proof (a fresh g_stub does the library; this the runner)
