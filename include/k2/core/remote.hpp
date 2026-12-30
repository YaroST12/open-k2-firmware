// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Firmware side of the remote-control channel: queues HID OUT reports, runs the commands from
// the main loop and injects virtual button presses. Protocol and dispatcher: remote_proto.hpp.
#pragma once
#include <array>
#include <cstdint>
#include <span>
#include "k2/core/bss_zero.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/core/remote_proto.hpp"
#include "k2/ui/ui.hpp"
#include "k2/drivers/virtual_button.hpp"

namespace k2 {

enum class RemoteEvent : uint8_t { None, Reboot, Screenshot, Dfu, Fault };

// Ui::IdResult on the wire for Cmd::IdentifyDevice: the frame header carries the Status, the
// payload one byte with the pd::Err of a refusal (like the PD ops), so the host tool can name it.
// The inline refusal answers pd::Err::Inline; a running charger test stays Status::Busy.
struct IdRefusalWire { remote::Status status = remote::Status::Ok; uint8_t err = 0; };
constexpr IdRefusalWire identify_refusal_wire(Ui::IdResult r) {
    switch (r) {
    case Ui::IdResult::Refused:  return {remote::Status::Busy, 0};    // a charger test is running
    case Ui::IdResult::Inline:   return {remote::Status::BadArg, static_cast<uint8_t>(pd::Err::Inline)};
    case Ui::IdResult::NoDevice: return {remote::Status::BadArg, 0};
    default:                     return {remote::Status::Ok, 0};      // Started: not a refusal
    }
}

class Remote {
public:
    explicit Remote(Ui &ui);   // also registers this object as the target of usb::on_remote_report()

    // Main loop, once per pass: answers every queued request. Returns Reboot after the response
    // to a REBOOT command has been queued; the caller then performs the same reset sequence as
    // a long BACK press.
    RemoteEvent poll();

    // Virtual pin level of a button: true while an injected press is active. The caller ORs this
    // with the physical pin before the debouncer, so injected presses take the same path.
    bool button_down(Button b, uint32_t now_ms);

    // Queue one report from the USB stack (called through usb::on_remote_report()). The route (HID or the WebUSB vendor
    // pipe) is remembered with the request: poll() makes it the reply route before the command runs, so the response and
    // whatever stream the command starts go back the way the request came.
    void enqueue(const uint8_t *data, uint16_t len, usb::Route route = usb::Route::Hid);
    uint8_t free_slots() const;

    // Backend interface for remote::handle_request (public so the dispatcher template can call it).
    remote::PingInfo ping();
    [[gnu::noinline]] remote::ChargerTestSnapshot charger_test_results() const;
    remote::ChargerTestView charger_test_view();   // the wizard / Waiting / Running screens as data (0x0B req [3])
    remote::ChargerTestStartReply charger_test_start(uint8_t flags);   // 0x0B req [4, flags]: the device's own START (confirmed)
    uint8_t charger_test_cancel();                                     // 0x0B req [5]: the device's own stop; remote::kCtStop*
    remote::Status charger_units(std::span<const uint8_t> units);   // unit order of the next charger run (empty = default)
    remote::Status charger_sweep(bool on);   // retired (PD Spec runs the PPS sweep): off = Ok, on = BadArg
    remote::Status charger_avs_sweep(bool on);   // retired (PD Spec sweeps): off = Ok, on = BadArg
    remote::Status charger_scp_sweep(bool on);   // the SCP deep sweep of the next charger run (the level sets it; on below Deep = BadArg)
    remote::ChargerSweepDepthReply charger_sweep_depth(const uint8_t* set);   // sweep step of the next run (ctsweep::Depth; null = read)
    remote::Status charger_level(uint8_t level); // the level of the next charger run (charger_test::Level, below kLevelCount)
    remote::ChargerCableReply charger_cable(const ctcable::Choice* set);   // cable identity of the START dialog (null = read)
    remote::ChargerSvoocCapReply charger_svooc_cap(const uint8_t* set);    // SVOOC ceiling stage: mode of the next run (null = read) and the latest result
    remote::ChargerHuntReply charger_hunt(uint8_t slot) const;   // retired: always count 0 (the 6 A hunt rows are gone)
    remote::Status press(uint8_t button, uint16_t ms);
    remote::StateInfo state();
    [[gnu::noinline]] remote::SessionInfo session();   // GET_STATE part 1: Ui::session() on the wire (a read)
    [[gnu::noinline]] remote::DiagInfo diag();   // GET_STATE part 2: the Diag page counters (a read)
    [[gnu::noinline]] remote::KeysInfo keys();   // GET_STATE part 3: the strip labels of the page on screen (a read)
    remote::CalibrationInfo calibration_info();  // GET_STATE part 4: settings EEPROM calibration trims
    remote::PdoSnapshot pdos();
    remote::EmarkerSnapshot emarker();
    remote::IdentitySnapshot identity();
    remote::Status action(uint8_t id, bool confirm);
    uint8_t link_reset(bool confirm);   // ACTION 8: the place pages' Reset & re-read (Ui::link_reset) -> Ui::LinkResetResult
    uint8_t epr_read();                  // ACTION 9: Link > Charger "Ask for 5A/EPR offers" (Ui::present_cable) -> Ui::PresentResult
    setwire::Values settings();         // 0x38: every Settings row (k2/ui/settings_set.hpp)
    remote::Status settings_write(uint8_t id, uint16_t v, bool confirm);   // 0x38 write; the request's route picks the USB guard
    remote::Status set_page(uint8_t page);
    void reboot();
    void dfu_enter(uint8_t reset_mode);   // DFU_ENTER confirmed: poll() returns Dfu after the response
    // FACTORY_WIPE: runs the wipe now (seconds, blocks the loop); only when it fully succeeded does
    // poll() return Dfu after the response, otherwise the K2 stays in the app.
    remote::FactoryWipeInfo factory_wipe(uint8_t reset_mode);
    // FLASH_DUMP: copies memory-mapped flash into `out`; read only. The dispatcher has already limited the
    // window to 0x080E0000..0x08100000.
    void flash_read(uint32_t addr, std::span<uint8_t> out);
    // BOOT_INFO: the K2B1 text is rendered when refresh is set and held in a RAM buffer; the length comes back. See k2/core/bootinfo.hpp.
    uint16_t boot_text(bool refresh);
    void boot_text_read(uint16_t off, std::span<uint8_t> out);
    uint16_t boot_sample_count();
    bootinfo::PowerSample boot_sample(uint16_t i);
    void debug_fault(uint8_t kind);   // DEBUG_FAULT: poll() returns Fault after the response
    uint8_t fault_kind() const { return fault_kind_; }
    uint8_t dfu_reset_mode() const { return dfu_mode_; }   // 0 sys, 1 iwdg
    remote::Status screenshot();                // Busy while a capture is active
    void screenshot_opts(uint8_t flags) {
        shot_want_cdc_ = (flags & remote::kShotOptCdc) != 0;
        shot_want_packed_ = (flags & remote::kShotOptCdcPacked) != 0;
    }
    uint8_t screenshot_transport() const { return shot_transport_; }
    bool screenshot_enabled();
    remote::ScreenInfo screen_info();
    remote::Status debug_fake_pdos(uint8_t n);
    remote::Status debug_link(bool attached);
    remote::Status debug_vbus_glitch();
    remote::Status debug_mcu_temp(std::int16_t deci_c);
    remote::Status debug_pd_msg(uint8_t sop, uint16_t header, std::span<const uint8_t> payload);
    remote::Status debug_cc_matrix(uint8_t v, uint16_t modes);
#if K2_DIAG_CMDS
    remote::Status debug_cc_probe(const ccprobe::Args &a, ccprobe::Result &out);   // passive only, blocks a.ms; Busy for any other state
#endif
    remote::Status ra_probe(const raprobe::Args &a, raprobe::Result &out);   // the silent-cable-chip probe (~330 ms); passive only, Busy + out.refusal otherwise
#if K2_EEPROM_READ
    eeprom::Err eeprom_probe(uint8_t bus, eeprom::Probe &out);   // lab-only, read-only 24Cxx probe (k2/drivers/eeprom.hpp); Busy while a charger test runs
    eeprom::Err eeprom_read(uint8_t bus, const eeprom::Addr &a, std::span<uint8_t> out);
#endif
#if K2_EEPROM_WRITE
    eeprom::PageResult eeprom_page_cas(uint16_t off, const eeprom::Page &expected, const eeprom::Page &next);   // the restore's page write; PageErr::Busy while a charger test runs
#endif
#if K2_EEPROM_CAL_CLEAR
    eeprom::CalResult eeprom_cal_clear(std::span<const uint8_t, eeprom::kCalLen> expected);   // the one write (compare-and-swap); CalErr::Busy while a charger test runs
#endif
    remote::VconnSnapshot debug_vconn(uint8_t op);   // 0 status, 1 send VCONN_Swap, 2 VCONN off
    remote::EprInfoSnapshot debug_epr_info(uint8_t op);   // 0 status, 1 ask (gated on the EPR bit), 2 ask regardless
    remote::LcdSnapshot debug_lcd();
#if K2_DIAG_CMDS
    remote::FlashSnapshot debug_flash(uint8_t op, uint8_t flags);   // DebugLcd op 3: flash stats reset, bench (k2::fs::flash_bench)
#endif
    remote::LoopSnapshot debug_loop(uint8_t page, bool reset);   // the main-loop stall counters (k2/core/loop_stats.hpp)
    remote::StageSnapshot debug_stages(bool reset);              // which stage stalled (k2/core/stage_meter.hpp)
    remote::AdcRawSnapshot adc_raw();
    remote::Status ripple(uint8_t sample_code);   // captures now; poll() streams the samples
    remote::RippleInfo ripple_info() const { return ripple_info_; }
    remote::IdentifyResult identify_device(uint8_t op);   // 0 status, 1 start, 2 start + confirm
    remote::RereadResult reread(uint8_t op, uint8_t mask);   // source-cap re-read: 0 status, 1 start, 2 abort, 3 sink-cap-ext mode, 4 force the scan line, 5 Ra mode
#if K2_OPPO_PROBE
    remote::OppoView oppo_probe(uint8_t op, const pd::oppo::Config &cfg);   // lab-only OPPO probe: 0 status, 1 start, 2 stop (k2/pd/oppo_probe.hpp)
    remote::OppoPowerResult oppo_power(uint16_t mv, uint16_t ma, bool confirm);   // lab-only: an advertised point of the list in force
#endif
#if K2_PDLIMIT
    remote::LimitView pd_limit(uint8_t op, const pd::LimConfig &cfg);   // PD limiter (k2/pd/pd_limiter.hpp): 0 status, 1/3 arm, 2 off
#endif
    remote::AppleReadResult apple_read(uint8_t op);   // lab-only Apple charger readout (SVID 0x05AC): 0 status, 1 arm + re-request the current contract
    // `over_load` is the lab-only bypass (k2_remote `pd request --over-load`); the UI never sets it.
    remote::PdOpResult pd_request(uint8_t pos, uint16_t mv, uint16_t ma, bool confirm, bool over_load = false);
    remote::PdOpResult pd_release();
    remote::PdDetachResult pd_detach();
    pd::Err pd_attach_cable(port_cable::Want cable, bool& changed);   // Ok = go on; changed: the port was detached and port_cable attaches it
    [[gnu::noinline]] remote::StopInfo stop();   // cancel a charger test, stop FC (measured 5 V release), release PD, disarm a spoof (k2/core/stop.hpp)
    // The host dead-man lease (k2/core/lease.hpp): the dispatcher arms / refreshes it, poll() ticks it and runs stop() on expiry or an unplug.
    void lease_touch();
    [[gnu::noinline]] void lease_arm();
    remote::LeaseInfo lease(uint8_t op, uint16_t secs);   // op 0 status, op 1 set the length (seconds, 0 = default)
    remote::PdOpResult pd_hard_reset(uint8_t flags = 0);   // flags: kPdFlagConfirm | kPdFlagResetInline (lab-only inline reset, remote `pd reset` only)
    remote::HandbackResult pd_handback(uint8_t flags = 0); // flags: kPdFlagConfirm only; lab hand-back (arms the automatic sequence early), verdict in the result
    remote::PdAttachResult pd_attach(uint16_t target_mv, uint16_t target_ma, bool confirm, port_cable::Want cable, bool own = false);   // own = the guard's supply itself; pd::attach_verdict: 5 V default, above 5 V needs confirm, inline / busy refused; cable: core/port_cable.hpp
    [[gnu::noinline]] remote::PdTriggerSnapshot pd_trigger();
    remote::MatchSnapshot match_info();
    remote::UsbLinkSnapshot usb_link();
    remote::MemorySnapshot memory();   // the cached memstat figures (k2/core/memstat.hpp)
    remote::PowerSnapshot power();     // idle power state and settings (k2/core/idle_hw.hpp)
    void power_set(const remote::PowerSet& s);
    void request_seen(bool state_changing);   // every request, before it runs: the idle machine counts it as activity
    void shell_control_seen();                // a control request (remote::shell_control): the screen says the shell is driving
    void port_command() { ui_.asked().other_command(); }   // a kept level is not asked any more
    remote::Status fc_cmd(uint8_t op, uint8_t proto, uint16_t mv, uint8_t flags);
    remote::FcInfo fc_info();
    remote::StoreInfo store_cmd(uint8_t op, uint8_t slot);   // explicit flash-store actions (k2::storage)
    bool fs_busy() const;                                    // Store ops 5/6: the scratch arena is leased
    remote::FsScrubInfo fs_scrub();                          // Store op 5 (k2::fs::scrub)
    remote::FsCheckInfo fs_check();                          // Store op 6 (k2::fs::check)
    uint8_t fs_put(std::span<const uint8_t> p);              // Store op 7 (k2/core/fs_put.hpp): a k2::fsput::Err
    uint16_t saved_log_len();                                // Store op 8: bytes of the saved log (/log.txt), 0 = none
    size_t saved_log_read(uint16_t off, std::span<uint8_t> out);   // Store op 8: its bytes from off
    remote::LabResult lab_load(uint8_t duty, uint16_t ms);
    remote::SniffInfo lab_sniff(uint8_t sub);
    remote::ListenInfo lab_listen(uint8_t sub, uint8_t secs, uint8_t port, uint8_t flags);   // listen attach (k2::fusb302::listen_*)
    // --- vooc-monitor (k2/vooc-detect) ---
    remote::VoocSnapshot vooc_monitor(uint8_t set);           // inline VOOC monitor: 0 off, 1 on, 2 keep; never drives
    svooc::Refusal svooc_start(uint8_t cap_s, bool usb_a, const svooc::Params &params);    // guarded no-load SuperVOOC trigger (FC op 5), remote only; usb_a = far-sink waiver; params = responder knobs
    void svooc_stop();
    [[gnu::noinline]] remote::SvoocSnapshot svooc_info();
    size_t svooc_pairs(uint16_t from, std::span<svooc::PairRow> out);   // the run's command>reply pairs (FC op 5 / 3)
    // The SuperVOOC trigger holds D+/D- (or watches VBUS come back): the dispatcher answers Busy to every op that drives or
    // claims D+/D-, the sniffer or the output load (fc scan / trigger, vooc switch, lab sniff 0/1/3, lab load, UFCS probe,
    // the FcScan action) before the backend sees it.
    [[gnu::noinline]] bool lines_locked();
    // --- end vooc-monitor ---
    [[gnu::noinline]] remote::UfcsInfo ufcs_info();                         // UFCS tuner / 5 V probe (k2::fctrig)
    uint32_t ufcs_get(uint8_t field);
    remote::Status ufcs_set(uint8_t field, uint32_t value);
    remote::Status ufcs_op(uint8_t op);                    // kUfcsReset / kUfcsProbe / kUfcsStop
    remote::Status ufcs_ask(uint8_t n);                    // the live session asks its first n questions
    size_t ufcs_read(uint16_t off, std::span<uint8_t> out);
    size_t ufcs_msgs(std::span<uint8_t> out);              // live(1) + the session's ufcs::Answers
    // ---- PD Stress (Cmd::PdStress): thin glue over Ui::pd_stress() (k2/ui/pd_stress_session.hpp) ----
    [[gnu::noinline]] remote::PdStressInfo pdstress_info();
    remote::Status pdstress_start(const remote::PdStressStart &s);   // Busy when another tool owns the ports; other refusals show in info().start
    void pdstress_stop();                                            // never refused: ends a run or drops a pending resume
    size_t pdstress_read(uint16_t off, std::span<uint8_t> out);
    // ---- end PD Stress ----
    // ---- PD Spec Check (Cmd::PdSpec): thin glue over Ui::pd_spec() (k2/ui/pd_spec_session.hpp) ----
    [[gnu::noinline]] remote::PdSpecInfo pdspec_info();
    remote::Status pdspec_start(const remote::PdSpecStart &s);   // Busy when another tool owns the ports; other refusals show in info().start
    void pdspec_stop();                                          // never refused
    size_t pdspec_read(uint16_t off, std::span<uint8_t> out);
    uint16_t pdspec_saved_len(uint16_t no);                                   // the run file of card no (0 = the newest section's card)
    size_t pdspec_saved_read(uint16_t no, uint16_t off, std::span<uint8_t> out);
    remote::PdSpecSeen pdspec_seen(uint16_t no);                             // op 5: the seen record of that run, the K2's now
    // ---- end PD Spec Check ----
    // Cmd::LoopProbe: the last loop probe result file (k2/loopprobe/loop_probe_hw.hpp); read only, the probe starts on the K2.
    uint16_t loopprobe_len();
    size_t loopprobe_read(uint16_t off, std::span<uint8_t> out);
    uint16_t hostreport_len();
    size_t hostreport_read(uint16_t off, std::span<uint8_t> out);
    // Cmd::QrTest: the QR scan-test rig (k2/ui/ui_qrtest.hpp). Op 1 opens the full-screen test QR page
    // (Busy when the arena or the ports refuse it now); op 2 pops it when it is showing.
    remote::Status qrtest_show(uint8_t version, uint8_t px, uint8_t quiet);
    bool qrtest_stop();
    size_t blackbox(uint8_t op, uint32_t arg, std::span<uint8_t> out);   // PD black box ring (k2::pdtrace)
    [[gnu::noinline]] bool ports_busy();   // a charger test or an FC release owns the link
    [[gnu::noinline]] bool fc_ports_busy();   // a port owner runs or the fast-charge trigger is not idle
    [[gnu::noinline]] bool timing_busy();  // a PD timing run or a listen window: store reads answer Busy (remote::store_read)
    bool shot_busy();                      // a PD timing run on the wire now: screenshots answer Busy (remote::kShotRefusedTiming)
    size_t emlib(std::span<const uint8_t> req, std::span<uint8_t> out);   // saved-cable library and spoof (k2::storage, k2::emk_spoof)
    size_t mi_cable_auth(std::span<const uint8_t> req, std::span<uint8_t> out);   // Xiaomi cable-side auth config (k2::emk_spoof::MiAuthCfg); req [0] reads, [1,on,key,trailing(4),half,reply,payload] sets; out [on,key,trailing(4),half,reply,payload]
    size_t cards(std::span<const uint8_t> req, std::span<uint8_t> out);   // charger report cards (k2::report_card::hw)
    size_t twin(std::span<const uint8_t> req, std::span<uint8_t> out);    // device twins (k2::twin::wire over k2::storage and k2::twin_hw)
    size_t transcap(std::span<const uint8_t> req, std::span<uint8_t> out);   // transition capture (k2::transcap)
    size_t diagnose(std::span<const uint8_t> req, std::span<uint8_t> out);   // Black Box diagnosis (k2::pd::diag::live)
    size_t trace_hid(std::span<const uint8_t> req, std::span<uint8_t> out);   // Black Box push over HID (k2::trace_hid_hw)
    size_t events(uint8_t op, std::span<uint8_t> out);   // EVENTS (0x10): arm / keepalive / off on the request's route (k2::events)
    // One main-loop pass, after poll(): the change events' tick (run and contract signatures) and the report, while armed.
    void push_events();
    size_t cdc_stream(std::span<const uint8_t> req, std::span<uint8_t> out);  // CDC stream and log tap (src/core/shell_hw.cpp)
    size_t battery(std::span<const uint8_t> req, std::span<uint8_t> out);    // battery recorder (k2::battery::wire over battery::hw)
    size_t guard(std::span<const uint8_t> req, std::span<uint8_t> out);      // fuse, limiter, bench supply (k2::guard::wire over guard::hw)
    uint8_t screenshot_seq() const { return shot_seq_; }
    bool log_enabled();
    void set_log(bool on);

private:
    bool debug_busy_refuse() const;
    static constexpr unsigned kQueueDepth = 4;
    struct Slot { uint8_t data[remote::kFrameSize]; uint16_t len; usb::Route route; };

    // Hot scalars & flags first (offsets 0..96 B -> 16-bit Thumb ldr/str/ldrb/strb/ldrh/strh);
    // large arrays (virt_[4], queue_[4]) sit at the tail.
    Ui &ui_;
    unsigned head_ K2_BSS_INIT(0), tail_ K2_BSS_INIT(0);
    uint8_t ufcs_start_ K2_BSS_INIT(0);   // ufcs::ProbeStart of the last probe op, for the UFCS status block
    bool reboot_pending_ K2_BSS_INIT(false);
    bool dfu_pending_ K2_BSS_INIT(false);
    uint8_t dfu_mode_ K2_BSS_INIT(0);
    bool fault_pending_ K2_BSS_INIT(false);
    uint8_t fault_kind_ K2_BSS_INIT(0);
    bool shot_pending_ K2_BSS_INIT(false);
    bool shot_want_cdc_ K2_BSS_INIT(false), shot_want_packed_ K2_BSS_INIT(false);
    uint8_t shot_transport_ = remote::kShotViaHid;
    uint8_t shot_strip_rows_ = 4;
    // A capture holds the scratch arena (k2/core/scratch.hpp) from ripple() to the end of its stream in poll(): the 1 KB of
    // samples are live only inside the one poll() call that runs the command.
    bool ripple_pending_ K2_BSS_INIT(false);
    uint8_t shot_seq_ K2_BSS_INIT(0);
    uint16_t spoof_seq_ K2_BSS_INIT(0);   // library number armed through the remote, for the status reply
    uint32_t dropped_ K2_BSS_INIT(0), dropped_reported_ K2_BSS_INIT(0);
    remote::RippleInfo ripple_info_ K2_BSS_ZERO;
    lease::Lease lease_;
    VirtualButton virt_[4] K2_BSS_ZERO;
    Slot queue_[kQueueDepth];
    void stream_ripple(uint8_t seq);
    void lease_tick();
    remote::PdOpResult attach_select(uint16_t target_mv, uint16_t target_ma, bool confirm, bool own, bool& raised);   // pick and Request
    [[gnu::noinline]] remote::PdOpResult refusal(pd::Err e);   // the reply of a PD command, Busy with its pd::BusyWhy
};

}  // namespace k2
