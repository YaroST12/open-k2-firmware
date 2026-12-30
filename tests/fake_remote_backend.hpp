// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Fake remote::Backend shared by the dispatcher and the HTTP API host tests.
#pragma once
#include "k2/core/remote_proto.hpp"
#include <array>
#include <string>
#include <string_view>
#include <vector>

using namespace k2::remote;

struct Fake {
    int calls = 0;
    uint8_t last_btn = 0xFF; uint16_t last_ms = 0;
    Status press_status = Status::Ok;
    Status page_status = Status::Ok;
    uint8_t last_action = 0, last_page = 0xFF;
    int reboots = 0;
    bool log_on = true;
    PdoSnapshot snap{};
    EmarkerSnapshot em{};

    PingInfo ping() { calls++; return {0x01020304, "abc1234", "1.0", 0x11, 2, true, 3, 0x4ED13138}; }
    ChargerTestSnapshot test_results{};
    ChargerTestSnapshot charger_test_results() { calls++; return test_results; }
    ChargerTestView view{};
    ChargerTestView charger_test_view() { calls++; return view; }
    int ct_starts = 0; uint8_t ct_start_flags = 0; ChargerTestStartReply ct_start_reply{};   // charger_test_start(): what it got, its answer
    ChargerTestStartReply charger_test_start(uint8_t flags) { calls++; ct_starts++; ct_start_flags = flags; return ct_start_reply; }
    int ct_cancels = 0; uint8_t ct_cancel_what = 0;   // charger_test_cancel(): calls, and what it says it stopped
    uint8_t charger_test_cancel() { calls++; ct_cancels++; return ct_cancel_what; }
    std::vector<uint8_t> units_set; Status units_status = Status::Ok;   // what charger_units() was given, and its answer
    Status charger_units(std::span<const uint8_t> u) { calls++; units_set.assign(u.begin(), u.end()); return units_status; }
    bool sweep_set = false; int sweep_sets = 0; Status sweep_status = Status::Ok;
    Status charger_sweep(bool on) { calls++; sweep_set = on; ++sweep_sets; return sweep_status; }
    bool avs_sweep_set = false; int avs_sweep_sets = 0; Status avs_sweep_status = Status::Ok;
    Status charger_avs_sweep(bool on) { calls++; avs_sweep_set = on; ++avs_sweep_sets; return avs_sweep_status; }
    bool scp_sweep_set = false; int scp_sweep_sets = 0; Status scp_sweep_status = Status::Ok;
    Status charger_scp_sweep(bool on) { calls++; scp_sweep_set = on; ++scp_sweep_sets; return scp_sweep_status; }
    int level_set = -1, level_sets = 0; Status level_status = Status::Ok;
    Status charger_level(uint8_t l) { calls++; level_set = l; ++level_sets; return level_status; }
    uint8_t depth_set = 0xFF, depth_now = 1; int depth_sets = 0; Status depth_status = Status::Ok;   // what charger_sweep_depth() was given, and its answer
    ChargerSweepDepthReply charger_sweep_depth(const uint8_t* set) {
        calls++;
        if (set && *set == 2) return {Status::BadArg, depth_now};   // Phone, retired: the firmware's backend refuses it (Remote::charger_sweep_depth)
        if (set) { depth_set = *set; ++depth_sets; if (depth_status == Status::Ok) depth_now = *set; }
        return {depth_status, depth_now};
    }
    uint8_t svooc_cap_set = 0; int svooc_cap_sets = 0; Status svooc_cap_status = Status::Ok;   // what charger_svooc_cap() was given, and its answer
    ChargerSvoocCap svooc_cap_info{};
    ChargerSvoocCapReply charger_svooc_cap(const uint8_t* set) {
        calls++;
        if (set) { svooc_cap_set = *set; ++svooc_cap_sets; svooc_cap_info.mode = *set; }
        return {svooc_cap_status, svooc_cap_info};
    }
    k2::ctcable::Choice cable_set{}; int cable_sets = 0; Status cable_status = Status::Ok;   // what charger_cable() was given, and its answer
    k2::ctcable::Info cable_info{};
    ChargerCableReply charger_cable(const k2::ctcable::Choice* set) {
        calls++;
        if (set) { cable_set = *set; ++cable_sets; }
        return {cable_status, cable_info};
    }
    ChargerHuntReply hunt_reply{}; uint8_t hunt_asked = 0xFF;   // what charger_hunt() answers, and the slot it was last asked for
    ChargerHuntReply charger_hunt(uint8_t slot) { calls++; hunt_asked = slot; return hunt_reply; }
    Status press(uint8_t b, uint16_t ms) { calls++; last_btn = b; last_ms = ms; return press_status; }
    StateInfo state() {
        calls++;
        StateInfo s;
        s.page = 1; s.active_cc = 2; s.spec_rev = 2; s.num_pdos = 4; s.pd_valid = 1;
        s.chip = 3; s.pm_online = 1; s.log_on = log_on;
        s.vbus_mv = 20000; s.current_ma = -1500; s.power_mw = 0x00012345; s.energy_mwh = 7;
        s.dp_mv = 0x0123; s.dm_mv = 0x0456; s.cc1_mv = 0x0789; s.cc2_mv = 0x0ABC; s.aux_mv = 0x2345;
        s.temp_deci_c = -25; s.fc = 6; s.adc_flags = 11; s.mcu_temp_deci_c = 371;
        s.link_flags = kLinkStale | kLinkInline; s.age_s = 83; s.cable_age_s = 0x0102;
        s.reset_flags = (1u << 27) | (1u << 26);
        s.inline_cause = 5;   // pd::InlineCause::FarRd
        s.survey_flags = 1; s.survey_resolved = 3; s.survey_planned = 7;   // a survey running, 3 of 7 fields read
        return s;
    }
    SessionInfo sess{};
    SessionInfo session() { calls++; return sess; }
    DiagInfo dg{};
    DiagInfo diag() { calls++; return dg; }
    CalibrationInfo cal{};
    CalibrationInfo calibration_info() { calls++; return cal; }
    KeysInfo ky{};
    KeysInfo keys() { calls++; return ky; }
    PdoSnapshot pdos() { calls++; return snap; }
    EmarkerSnapshot emarker() { calls++; return em; }
    IdentitySnapshot id{};
    IdentitySnapshot identity() { calls++; return id; }
    bool last_confirm = false;
    Status action(uint8_t id, bool confirm) { calls++; last_action = id; last_confirm = confirm; return Status::Ok; }
    uint8_t link_reset_answer = 0; int link_resets = 0;   // ACTION 8: what link_reset() answers (Ui::LinkResetResult)
    uint8_t link_reset(bool confirm) { calls++; link_resets++; last_confirm = confirm; return link_reset_answer; }
    uint8_t epr_read() { calls++; epr_reads++; return epr_read_answer; }
    int epr_reads = 0;
    uint8_t epr_read_answer = 0;
    k2::setwire::Values set_values{}; int settings_writes = 0; uint8_t set_id = 0xFF; uint16_t set_value = 0; Status set_status = Status::Ok;
    k2::setwire::Values settings() { calls++; return set_values; }
    Status settings_write(uint8_t id, uint16_t v, bool confirm) {
        calls++; settings_writes++; set_id = id; set_value = v; last_confirm = confirm;
        if (set_status == Status::Ok) set_values.v[id] = v;
        return set_status;
    }
    Status set_page(uint8_t p) { calls++; last_page = p; return page_status; }
    void reboot() { calls++; reboots++; }
    int dfus = 0;
    uint8_t dfu_mode = 255;
    int faults = 0; uint8_t fault_kind = 255;
    void debug_fault(uint8_t kind) { calls++; faults++; fault_kind = kind; }
    void dfu_enter(uint8_t reset_mode) { calls++; dfus++; dfu_mode = reset_mode; }
    int wipes = 0;
    uint8_t wipe_mode = 255;
    FactoryWipeInfo wipe_snap{};
    FactoryWipeInfo factory_wipe(uint8_t reset_mode) { calls++; wipes++; wipe_mode = reset_mode; return wipe_snap; }
    int dump_calls = 0; uint32_t dump_addr = 0;
    void flash_read(uint32_t addr, std::span<uint8_t> out) {
        calls++; dump_calls++; dump_addr = addr;
        for (size_t i = 0; i < out.size(); i++) out[i] = static_cast<uint8_t>((addr + i) ^ 0x5A);
    }
    // BOOT_INFO: a held text (rendered on every offset-0 call, counted) and a list of samples
    std::string boot_line = "K2B1 t=1 vb=0"; int boot_renders = 0;
    std::vector<k2::bootinfo::PowerSample> boot_samples;
    uint16_t boot_text(bool refresh) { calls++; if (refresh) boot_renders++; return uint16_t(boot_line.size()); }
    void boot_text_read(uint16_t off, std::span<uint8_t> out) {
        for (size_t i = 0; i < out.size(); i++) out[i] = uint8_t(boot_line[off + i]);
    }
    uint16_t boot_sample_count() { calls++; return uint16_t(boot_samples.size()); }
    k2::bootinfo::PowerSample boot_sample(uint16_t i) { return boot_samples[i]; }
    Status shot_status = Status::Ok; int shots = 0;
    Status screenshot() { calls++; shots++; return shot_status; }
    bool shot_enabled = true;
    bool screenshot_enabled() { return shot_enabled; }
    ScreenInfo screen_info() { return {}; }
    int fake_n = -1; Status fake_status = Status::Ok;
    int link_arg = -1;
    Status debug_link(bool on) { calls++; link_arg = on; return Status::Ok; }
    int glitches = 0;
    Status debug_vbus_glitch() { calls++; ++glitches; return Status::Ok; }
    int mcu_inject = 0;
    Status debug_mcu_temp(std::int16_t deci_c) { calls++; mcu_inject = deci_c; return Status::Ok; }
    int cc_matrix_arg = -1; int cc_modes_arg = -1;
    Status debug_cc_matrix(uint8_t v, uint16_t m) { calls++; cc_matrix_arg = v; cc_modes_arg = m; return Status::Ok; }
    int vconn_op = -1;
    VconnSnapshot debug_vconn(uint8_t op) { calls++; vconn_op = op; VconnSnapshot s; s.ok = 1; s.state = op; return s; }
    int epr_info_op = -1; EprInfoSnapshot epr_info_snap{};
    EprInfoSnapshot debug_epr_info(uint8_t op) { calls++; epr_info_op = op; return epr_info_snap; }
    k2::ccprobe::Result probe_res{}; Status probe_status = Status::Ok;
    int probe_sw0 = -1, probe_pc = -1, probe_ms = -1, probe_modes = -1;
    Status debug_cc_probe(const k2::ccprobe::Args &a, k2::ccprobe::Result &out) {
        calls++; probe_sw0 = a.sw0; probe_pc = a.pc; probe_ms = a.ms; probe_modes = a.modes;
        if (probe_status != Status::Ok) return probe_status;
        out = probe_res;
        return Status::Ok;
    }
    // DebugEeprom (0x2B): the probe answers ee_probe, a read answers 0x10 + i bytes; ee_err overrides both (Nack / Busy).
    k2::eeprom::Err ee_err = k2::eeprom::Err::Ok; k2::eeprom::Probe ee_probe{};
    int ee_bus = -1; k2::eeprom::Addr ee_addr{}; size_t ee_len = 0;
    k2::eeprom::Err eeprom_probe(uint8_t bus, k2::eeprom::Probe &out) {
        calls++; ee_bus = bus;
        if (ee_err != k2::eeprom::Err::Ok) return ee_err;
        out = ee_probe;
        return k2::eeprom::Err::Ok;
    }
    k2::eeprom::Err eeprom_read(uint8_t bus, const k2::eeprom::Addr &a, std::span<uint8_t> out) {
        calls++; ee_bus = bus; ee_addr = a; ee_len = out.size();
        if (ee_err != k2::eeprom::Err::Ok) return ee_err;
        for (size_t i = 0; i < out.size(); i++) out[i] = uint8_t(0x10 + i);
        return k2::eeprom::Err::Ok;
    }
    // DebugEeprom op 2: records the expected bytes it was handed and answers cal_res (the compare-and-swap itself is tested on the
    // pure cal_clear in test_eeprom_calc.cpp).
    k2::eeprom::CalResult cal_res{}; uint8_t cal_expect[k2::eeprom::kCalLen] = {};
    k2::eeprom::CalResult eeprom_cal_clear(std::span<const uint8_t, k2::eeprom::kCalLen> expected) {
        calls++;
        for (size_t i = 0; i < expected.size(); i++) cal_expect[i] = expected[i];
        return cal_res;
    }
    // DebugEeprom op 3: records the page and both byte sets, answers page_res.
    k2::eeprom::PageResult page_res{}; int page_off = -1; k2::eeprom::Page page_exp{}, page_next{};
    k2::eeprom::PageResult eeprom_page_cas(uint16_t off, const k2::eeprom::Page &expected, const k2::eeprom::Page &next) {
        calls++; page_off = off; page_exp = expected; page_next = next;
        return page_res;
    }
    k2::raprobe::Result ra_res{}; Status ra_status = Status::Ok; int ra_pc = -1;
    Status ra_probe(const k2::raprobe::Args &a, k2::raprobe::Result &out) {
        calls++; ra_pc = a.vconn_pc;
        out = ra_res;
        return ra_status;
    }
    LcdSnapshot lcd_snap{};
    LcdSnapshot debug_lcd() { calls++; return lcd_snap; }
    LoopSnapshot loop_snap{}; unsigned loop_page = 255; bool loop_reset = false;
    LoopSnapshot debug_loop(uint8_t page, bool reset) { calls++; loop_page = page; loop_reset = reset; return loop_snap; }
    StageSnapshot stage_snap{}; bool stage_reset = false;
    StageSnapshot debug_stages(bool reset) { calls++; stage_reset = reset; return stage_snap; }
    FlashSnapshot flash_snap{}; uint8_t flash_op = 255, flash_flags = 0;
    FlashSnapshot debug_flash(uint8_t op, uint8_t flags) { calls++; flash_op = op; flash_flags = flags; FlashSnapshot s = flash_snap; s.op = op; return s; }
    Status debug_fake_pdos(uint8_t n) { calls++; fake_n = n; return fake_status; }
    uint8_t msg_sop = 255; uint16_t msg_header = 0; std::array<uint8_t, 28> msg_body{}; size_t msg_len = 0;
    Status msg_status = Status::Ok;
    Status debug_pd_msg(uint8_t sop, uint16_t h, std::span<const uint8_t> pl) {
        calls++; msg_sop = sop; msg_header = h; msg_len = pl.size();
        std::copy(pl.begin(), pl.end(), msg_body.begin());
        return msg_status;
    }
    bool log_enabled() { return log_on; }
    void set_log(bool on) { calls++; log_on = on; }
    AdcRawSnapshot adc_raw() {
        calls++;
        AdcRawSnapshot a; a.ok = 1;
        for (size_t i = 0; i < a.all.size(); i++) a.all[i] = static_cast<uint16_t>(0x100 + i);
        for (size_t i = 0; i < a.scan.size(); i++) a.scan[i] = static_cast<uint16_t>(0x200 + i);
        return a;
    }
    uint8_t last_code = 0xFF; Status ripple_status = Status::Ok;
    Status ripple(uint8_t code) { calls++; last_code = code; return ripple_status; }
    RippleInfo ripple_info() { return {0x00030201, 512, 0x0010, 0x0FF0, 0x0800}; }
    uint8_t rr_op = 0xFF, rr_mask = 0xFF; int rr_calls = 0; RereadResult rr_result{};
    RereadResult reread(uint8_t op, uint8_t mask) { calls++; rr_calls++; rr_op = op; rr_mask = mask; return rr_result; }
    uint8_t pl_op = 0xFF; uint32_t pl_mw = 0; k2::pd::LimConfig pl_cfg{}; int pl_calls = 0; k2::pd::LimStatus pl_status{}; Status pl_state = Status::Ok; uint8_t pl_refusal = 0;
    LimitView pd_limit(uint8_t op, const k2::pd::LimConfig &cfg) {
        calls++; pl_calls++; pl_op = op; pl_cfg = cfg; pl_mw = cfg.limit_mw;
        return {pl_state, pl_refusal, pl_state == Status::Ok ? &pl_status : nullptr};
    }
    uint8_t ar_op = 0xFF; int ar_calls = 0; AppleReadResult ar_result{};
    AppleReadResult apple_read(uint8_t op) { calls++; ar_calls++; ar_op = op; return ar_result; }
#if K2_OPPO_PROBE
    uint8_t op_op = 0xFF; int op_calls = 0; k2::pd::oppo::Config op_cfg{}; k2::pd::oppo::Result op_res{};
    Status op_status = Status::Ok; uint8_t op_refusal = 0; bool op_running = false;
    OppoView oppo_probe(uint8_t op, const k2::pd::oppo::Config &c) {
        calls++; op_calls++; op_op = op; op_cfg = c;
        return {op_status, op_refusal, op_running, op_status == Status::Ok ? &op_res : nullptr};
    }
    uint16_t opw_mv = 0, opw_ma = 0; bool opw_confirm = false; OppoPowerResult opw_result{};
    OppoPowerResult oppo_power(uint16_t mv, uint16_t ma, bool confirm) {
        calls++; opw_mv = mv; opw_ma = ma; opw_confirm = confirm; return opw_result;
    }
#endif
    uint8_t id_op = 0xFF; IdentifyResult id_result{};
    IdentifyResult identify_device(uint8_t op) { calls++; id_op = op; return id_result; }
    uint8_t rq_pos = 0xFF; uint16_t rq_mv = 0, rq_ma = 0; bool rq_confirm = false, rq_over_load = false; PdOpResult rq_result{};
    PdOpResult pd_request(uint8_t pos, uint16_t mv, uint16_t ma, bool confirm, bool over_load) {
        calls++; rq_pos = pos; rq_mv = mv; rq_ma = ma; rq_confirm = confirm; rq_over_load = over_load; return rq_result;
    }
    int stops = 0; StopInfo stop_result{};
    StopInfo stop() { calls++; stops++; return stop_result; }
    // The dead-man lease (k2/core/lease.hpp): touches and arms are counted apart from `calls` (they are not backend work).
    int lease_touches = 0, lease_arms = 0, lease_calls = 0; uint8_t lease_op = 0xFF; uint16_t lease_secs = 0xFFFF; LeaseInfo lease_result{};
    void lease_touch() { lease_touches++; }
    void lease_arm() { lease_arms++; }
    LeaseInfo lease(uint8_t op, uint16_t secs) { calls++; lease_calls++; lease_op = op; lease_secs = secs; return lease_result; }
    int releases = 0, resets = 0;
    uint8_t reset_flags = 0xFF;
    PdOpResult pd_release() { calls++; releases++; return {}; }
    PdOpResult pd_hard_reset(uint8_t flags = 0) { calls++; resets++; reset_flags = flags; return {}; }
    int hb_calls = 0;
    uint8_t hb_flags = 0xFF;
    HandbackResult hb_result{};
    HandbackResult pd_handback(uint8_t flags = 0) { calls++; hb_calls++; hb_flags = flags; return hb_result; }
    uint8_t trig_pin = 0;   // what pd_trigger() reports as the pinned Rd line
    uint8_t trig_line = 0, trig_moves = 0, trig_auto = 0;   // the direct-plug line trial pd_trigger() reports (line under trial, Rd moves)
    PdTriggerSnapshot pd_trigger() {
        calls++;
        PdTriggerSnapshot t{5, 1, 1, 0, 4, 0x4E20, 0x0BB8, 0x01020304, 0x05060708};
        t.pin = trig_pin;
        t.trial_line = trig_line;
        t.trial_moves = trig_moves;
        t.auto_hold = trig_auto;
        t.detached = trig_detached;
        t.cable = trig_cable;
        t.cable_asked = trig_asked;
        return t;
    }
    uint8_t trig_detached = 0, trig_cable = 0, trig_asked = 0;
    PdDetachResult detach_result{}; int detaches = 0;
    PdDetachResult pd_detach() { calls++; detaches++; return detach_result; }
    uint16_t attach_mv = 0, attach_ma = 0; bool attach_confirm = false; int attaches = 0; PdOpResult attach_verdict{};   // a non-Ok verdict is a refusal: status + err byte [+ why], no snapshot
    bool attach_raised = false;   // the accepted attach started / holds a contract above 5 V (false: only Rd, no PDO, a failed request)
    uint8_t attach_cable = 0;
    uint16_t attach_seq = 0;
    PdAttachResult pd_attach(uint16_t target_mv, uint16_t target_ma, bool confirm, k2::port_cable::Want cable) {
        calls++; attach_mv = target_mv; attach_ma = target_ma; attach_confirm = confirm; attach_cable = cable.cable; attach_seq = cable.seq; attaches++;
        return {attach_verdict.status, attach_verdict.err, pd_trigger(), attach_raised, attach_verdict.why};
    }
    int fc_calls = 0; uint8_t fc_op = 0xFF, fc_proto = 0xFF; uint16_t fc_mv = 0xFFFF; uint8_t fc_flags = 0;
    Status fc_status = Status::Ok;
    Status fc_cmd(uint8_t op, uint8_t proto, uint16_t mv, uint8_t flags) {
        calls++; fc_calls++; fc_op = op; fc_proto = proto; fc_mv = mv; fc_flags = flags; return fc_status;
    }
    int store_calls = 0; uint8_t store_op = 0xFF, store_arg = 0xFF;
    StoreInfo store_cmd(uint8_t op, uint8_t arg) {
        calls++; store_calls++; store_op = op; store_arg = arg;
        StoreInfo i; i.err = 0; i.count = 3; i.flags = 5; i.slot = 2; i.log_len = 0x0102; i.bank = 2; i.native = 4;
        return i;
    }
    FsCheckInfo fs_check() {
        calls++;
        FsCheckInfo c; c.ok = true; c.floor_ok = true; c.used = 40; c.total = 105;
        c.card = {3, 0, 1, 30}; c.emk = {2, 0, 1, 12};
        return c;
    }
    bool fs_busy_value = false;
    bool fs_busy() const { return fs_busy_value; }
    int put_calls = 0, put_last = -1;   // Store op 7: calls and the last sub-op
    uint8_t fs_put(std::span<const uint8_t> p) { calls++; put_calls++; put_last = p[1]; return 0; }
    int scrub_calls = 0;
    FsScrubInfo fs_scrub() {
        calls++; scrub_calls++;
        FsScrubInfo s; s.ok = true; s.erased = 4; s.merged = 2; s.dups = 1; s.tmps = 0; s.used = 38; s.total = 105;
        return s;
    }
    FcInfo fc_info() {
        FcInfo i; i.state = 2; i.proto = 1; i.fail = 0; i.scan_flags = 1; i.scan_step = 3;
        i.target_mv = 9000; i.vbus_mv = 8950; i.num_results = 2;
        i.results[0] = {4, 1, 9010}; i.results[1] = {5, 2, 0};
        return i;
    }
    MemorySnapshot memory() {
        calls++;
        MemorySnapshot s;
        s.ram_total = 98304; s.ram_static = 0x11000; s.psp_size = 10944; s.psp_now = 0x2A10; s.psp_low = 5312;
        s.msp_size = 1344; s.msp_low = 0x0201; s.fs_blocks = 146; s.fs_used = 0x0102; s.image_bytes = 0xA5000;
        s.flash_bytes = 0xB0000 + 0x1234; s.fs_block_bytes = 2048; s.fs_valid = true; s.ok = true;
        s.rings = 1; s.rings_addr = 0x080E5000;
        s.save_ms = 300; s.save_erases = 3; s.save_store = 1; s.save_bytes = 12288;
        return s;
    }
    PowerSnapshot power_state = [] { PowerSnapshot s; s.state = 1; s.force = 2; s.bright_now = 30; s.bright = 100; s.dim_bright = 30;
        s.dim_after_s = 60; s.off_after_s = 300; s.hclk_div = 4; s.force_div = 0; s.blocked = 0x21; s.panel = 1; s.wake_remote = 1; s.idle_s = 0x01020304; s.clock_src = 2; s.hext_wait = 0x3000; return s; }();
    PowerSet last_power_set{}; int power_sets = 0; int seen_wake = 0, seen_quiet = 0;
    PowerSnapshot power() { calls++; return power_state; }
    void power_set(const PowerSet& s) { calls++; power_sets++; last_power_set = s; }
    void request_seen(bool state_changing) { (state_changing ? seen_wake : seen_quiet)++; }
    UsbLinkSnapshot usb_link() {
        UsbLinkSnapshot s; s.family = 5; s.tbt = 2; s.conf = 3; s.source = 4; s.flags = 1; s.mbps = 40000;
        const char t[] = "USB4 40G TBT4 (neg)"; for (unsigned i = 0; i + 1 < sizeof t; i++) s.text[i] = t[i];
        s.text_len = sizeof t - 1;
        s.tbt_seen = 5; s.dp_seen = 6; s.cable = 0x11; s.adv = 3; s.tbt_mode = 1; s.dp_mode = 0x3C46;
        s.cable_tbt = 0x00080001; s.ufp_vdo = 0x01020304; s.dfp_vdo = 0x11121314;
        return s;
    }
    MatchSnapshot match_info() {
        MatchSnapshot m; m.caps_seen = 1; m.request_seen = 1; m.flags = 2; m.verdict = 3; m.rows = 2; m.want_pos = 2;
        m.want_mv = 0x2EE0; m.want_ma = 0x0BB8; m.need_ma = 0x0BB8; m.have_ma = 0x0384;
        m.src_max_mv = 0x3A98; m.src_max_w = 0x0064; m.row[0] = 3; m.row[1] = 1; return m;
    }
    uint8_t lab_duty = 0; uint16_t lab_ms = 0;
    LabResult lab_load(uint8_t duty, uint16_t ms) {
        calls++; lab_duty = duty; lab_ms = ms; LabResult r; r.reason = 6; r.duty = duty; r.ms = ms; r.peak_ma = 120; return r;
    }
    uint8_t sniff_sub = 0xFF;
    uint8_t sniff_status = 0, sniff_refusal = 0;   // a refused arm: remote::Status and remote::SniffRefusal
    SniffInfo lab_sniff(uint8_t sub) {
        calls++; sniff_sub = sub; SniffInfo r; r.state = 2; r.reason = 3; r.flags = 2; r.edges = 0x0123;
        r.status = sniff_status; r.refusal = sniff_refusal; return r;
    }
    uint8_t listen_sub = 0xFF, listen_secs = 0xFF, listen_port = 0xFF, listen_flags = 0xFF;
    uint8_t listen_status = 0, listen_refusal = 0;   // a refused start: remote::Status and pd::ListenRefusal
    uint8_t listen_state = 1;                         // what the status reports: 1 listening, 2 dropping Rd
    ListenInfo lab_listen(uint8_t sub, uint8_t secs, uint8_t port, uint8_t flags) {
        calls++; listen_sub = sub; listen_secs = secs; listen_port = port; listen_flags = flags;
        ListenInfo r; r.state = listen_state; r.end = 2; r.secs = secs; r.left_s = 7; r.port = port; r.frames = 0x0102;
        r.status = listen_status; r.refusal = listen_refusal; return r;
    }
    // --- vooc-monitor (k2/vooc-detect) ---
    int vooc_set = -1;                  // last switch argument (2 = keep)
    VoocSnapshot vooc_snap{};
    VoocSnapshot vooc_monitor(uint8_t set) {
        calls++; vooc_set = set;
        if (set <= 1) vooc_snap.enabled = set == 1;
        return vooc_snap;
    }
    // --- end vooc-monitor ---
    // --- svooc-trigger ---
    int svooc_starts = 0, svooc_stops = 0, svooc_cap = -1;
    k2::svooc::Refusal svooc_refusal = k2::svooc::Refusal::None;   // what the next start answers
    SvoocSnapshot svooc_snap{};
    bool svooc_usb_a = false;           // the waiver flag the last start carried
    std::array<k2::svooc::PairRow, k2::svooc::kLogPairs> svooc_rows{};   // the pair list svooc_pairs serves (svooc_snap.log.n of them)
    k2::svooc::Params svooc_params{};    // the responder parameters the last start carried (as sent: the firmware clamps)
    k2::svooc::Refusal svooc_start(uint8_t cap_s, bool usb_a, const k2::svooc::Params &p) {
        calls++; svooc_starts++; svooc_cap = cap_s; svooc_usb_a = usb_a; svooc_params = p;
        svooc_snap.report.refusal = svooc_refusal;
        svooc_snap.report.usb_a = usb_a;
        if (svooc_refusal == k2::svooc::Refusal::None) svooc_snap.stage = k2::svooc::Stage::Wake;
        return svooc_refusal;
    }
    void svooc_stop() { calls++; svooc_stops++; svooc_snap.report.abort = k2::svooc::Abort::Stopped; }
    SvoocSnapshot svooc_info() { calls++; return svooc_snap; }
    size_t svooc_pairs(uint16_t from, std::span<k2::svooc::PairRow> out) {
        calls++;
        size_t n = 0;
        while (n < out.size() && from + n < svooc_snap.log.n) { out[n] = svooc_rows[from + n]; n++; }
        return n;
    }
    bool locked = false;                // D+/D- locked by a running trigger
    bool lines_locked() { return locked; }
    // --- end svooc-trigger ---
    // UFCS tuner / probe: a RAM field array standing in for the tuner, a canned blob for the read op
    std::uint32_t ufcs_vals[k2::ufcs::kFieldCount] = {};
    Status ufcs_busy = Status::Ok;      // what set / ops answer when forced
    UfcsInfo ufcs_state{};
    std::vector<uint8_t> ufcs_blob;
    std::vector<uint8_t> ufcs_ops;      // every ufcs_op code seen
    UfcsInfo ufcs_info() { calls++; UfcsInfo i = ufcs_state; i.blob_len = uint16_t(ufcs_blob.size()); return i; }
    std::uint32_t ufcs_get(uint8_t f) { calls++; return ufcs_vals[f]; }
    Status ufcs_set(uint8_t f, std::uint32_t v) { calls++; if (ufcs_busy != Status::Ok) return ufcs_busy; ufcs_vals[f] = v; return Status::Ok; }
    std::vector<uint8_t> ufcs_asks;     // every ufcs_ask count seen
    Status ufcs_ask(uint8_t n) { calls++; ufcs_asks.push_back(n); return ufcs_busy; }
    Status ufcs_op(uint8_t op) { calls++; ufcs_ops.push_back(op); return ufcs_busy; }
    size_t ufcs_read(uint16_t off, std::span<uint8_t> out) {
        calls++;
        size_t n = 0;
        for (; n < out.size() && off + n < ufcs_blob.size(); n++) out[n] = ufcs_blob[off + n];
        return n;
    }
    std::vector<uint8_t> ufcs_answers;   // the info op's reply
    size_t ufcs_msgs(std::span<uint8_t> out) {
        calls++;
        size_t n = 0;
        for (; n < out.size() && n < ufcs_answers.size(); n++) out[n] = ufcs_answers[n];
        return n;
    }
    // PD Stress (Cmd::PdStress): a canned status block and result blob; the start options and stops are recorded
    PdStressInfo ps_info{};
    std::vector<uint8_t> ps_blob;
    std::vector<PdStressStart> ps_starts;
    Status ps_start_status = Status::Ok;
    int ps_stops = 0;
    PdStressInfo pdstress_info() { calls++; PdStressInfo i = ps_info; i.blob_len = uint16_t(ps_blob.size()); return i; }
    Status pdstress_start(const PdStressStart &s) { calls++; ps_starts.push_back(s); return ps_start_status; }
    void pdstress_stop() { calls++; ps_stops++; }
    size_t pdstress_read(uint16_t off, std::span<uint8_t> out) {
        calls++;
        size_t n = 0;
        for (; n < out.size() && off + n < ps_blob.size(); n++) out[n] = ps_blob[off + n];
        return n;
    }
    // PD Spec Check (Cmd::PdSpec): a canned status block and result blob; the start options and stops are recorded
    PdSpecInfo pc_info{};
    std::vector<uint8_t> pc_blob;
    std::vector<PdSpecStart> pc_starts;
    Status pc_start_status = Status::Ok;
    int pc_stops = 0;
    PdSpecInfo pdspec_info() { calls++; PdSpecInfo i = pc_info; i.blob_len = uint16_t(pc_blob.size()); return i; }
    Status pdspec_start(const PdSpecStart &s) { calls++; pc_starts.push_back(s); return pc_start_status; }
    void pdspec_stop() { calls++; pc_stops++; }
    size_t pdspec_read(uint16_t off, std::span<uint8_t> out) {
        calls++;
        size_t n = 0;
        for (; n < out.size() && off + n < pc_blob.size(); n++) out[n] = pc_blob[off + n];
        return n;
    }
    // PD Spec saved runs (op 4, and op 2 with no RAM run): card number -> run file; no 0 = pc_saved_newest's
    std::vector<std::pair<uint16_t, std::vector<uint8_t>>> pc_saved;
    uint16_t pc_saved_newest = 0;
    const std::vector<uint8_t> *saved_of(uint16_t no) const {
        if (no == 0) no = pc_saved_newest;
        for (const auto &s : pc_saved) if (s.first == no) return &s.second;
        return nullptr;
    }
    uint16_t pdspec_saved_len(uint16_t no) { calls++; const auto *s = saved_of(no); return s ? uint16_t(s->size()) : 0; }
    size_t pdspec_saved_read(uint16_t no, uint16_t off, std::span<uint8_t> out) {
        calls++;
        const auto *s = saved_of(no);
        size_t n = 0;
        if (s) for (; n < out.size() && off + n < s->size(); n++) out[n] = (*s)[off + n];
        return n;
    }
    // PD Spec op 5: the seen record served for any card (the asked number kept)
    PdSpecSeen pc_seen{};
    int pc_seen_asked = -1;
    PdSpecSeen pdspec_seen(uint16_t no) { calls++; pc_seen_asked = no; return pc_seen; }
    // Store op 8: the saved log snapshot, empty = none.
    std::string saved_log;
    uint16_t saved_log_len() { calls++; return uint16_t(saved_log.size()); }
    size_t saved_log_read(uint16_t off, std::span<uint8_t> out) {
        calls++;
        size_t n = 0;
        for (; n < out.size() && off + n < saved_log.size(); n++) out[n] = uint8_t(saved_log[off + n]);
        return n;
    }
    // Loop probe (Cmd::LoopProbe): the stored result file, empty = none.
    std::vector<uint8_t> lp_file;
    uint16_t loopprobe_len() { calls++; return uint16_t(lp_file.size()); }
    size_t loopprobe_read(uint16_t off, std::span<uint8_t> out) {
        calls++;
        size_t n = 0;
        for (; n < out.size() && off + n < lp_file.size(); n++) out[n] = lp_file[off + n];
        return n;
    }
    // The loop probe's Host report file (Cmd::LoopProbe, selector 1), empty = none.
    std::vector<uint8_t> hr_file;
    uint16_t hostreport_len() { calls++; return uint16_t(hr_file.size()); }
    size_t hostreport_read(uint16_t off, std::span<uint8_t> out) {
        calls++;
        size_t n = 0;
        for (; n < out.size() && off + n < hr_file.size(); n++) out[n] = hr_file[off + n];
        return n;
    }
    // QrTest (Cmd::QrTest): the dispatcher validates and builds the list itself; the backend only opens/pops the page.
    Status qrtest_status = Status::Ok;
    std::array<uint8_t, 3> qrtest_shown{}; bool qrtest_show_called = false; bool qrtest_stopped = false;
    Status qrtest_show(uint8_t version, uint8_t px, uint8_t quiet) {
        calls++; qrtest_show_called = true; qrtest_shown = {version, px, quiet};
        return qrtest_status;
    }
    bool qrtest_stop() { calls++; qrtest_stopped = true; return qrtest_stopped_value; }
    bool qrtest_stopped_value = false;
    uint8_t bb_op = 0xFF; uint32_t bb_arg = 0xFFFFFFFF;
    size_t blackbox(uint8_t op, uint32_t arg, std::span<uint8_t> out) {
        calls++; bb_op = op; bb_arg = arg;
        out[0] = 0xA5; out[1] = 0x78; out[2] = 0x56; out[3] = 0x34; out[4] = 0x12;
        return 5;
    }
    bool ports_busy_value = false;   // a charger test or an FC release owns the link
    bool ports_busy() { return ports_busy_value; }
    bool timing_busy_value = false;   // a PD timing run owns the link: store reads answer Busy
    bool timing_busy() { return timing_busy_value; }
    bool shot_busy_value = false;     // a PD timing run is on the wire: Screenshot answers Busy + kShotRefusedTiming
    bool shot_busy() { return shot_busy_value; }
    std::vector<uint8_t> em_req;
    size_t emlib(std::span<const uint8_t> req, std::span<uint8_t> out) {
        calls++; em_req.assign(req.begin(), req.end());
        out[0] = 0xE0; out[1] = 0x11; out[2] = 0x22;
        return 3;
    }
    std::vector<uint8_t> diag_req;
    size_t diagnose(std::span<const uint8_t> req, std::span<uint8_t> out) {
        calls++; diag_req.assign(req.begin(), req.end());
        out[0] = 0xD1; out[1] = req[0];
        return 2;
    }
    std::vector<uint8_t> batt_req;
    size_t battery(std::span<const uint8_t> req, std::span<uint8_t> out) {
        calls++; batt_req.assign(req.begin(), req.end());
        out[0] = 0xBA; out[1] = req[0];
        return 2;
    }
    std::vector<uint8_t> guard_req;
    uint8_t guard_res = 0;
    size_t guard(std::span<const uint8_t> req, std::span<uint8_t> out) {
        calls++; guard_req.assign(req.begin(), req.end());
        out[0] = 2; out[1] = guard_res;
        return 2;
    }
    std::vector<uint8_t> mi_auth_req;
    size_t mi_cable_auth(std::span<const uint8_t> req, std::span<uint8_t> out) {
        calls++; mi_auth_req.assign(req.begin(), req.end());
        out[0] = 1; out[1] = 7; out[2] = 0; out[3] = 0; out[4] = 0; out[5] = 0; out[6] = 0; out[7] = 0; out[8] = 0;
        return 9;
    }
    std::vector<uint8_t> tc_req;
    size_t transcap(std::span<const uint8_t> req, std::span<uint8_t> out) {
        calls++; tc_req.assign(req.begin(), req.end());
        out[0] = 0x7C; out[1] = req[0];
        return 2;
    }
    std::vector<uint8_t> th_req;
    std::vector<uint8_t> cdc_req;
    size_t cdc_stream(std::span<const uint8_t> req, std::span<uint8_t> out) {
        calls++; cdc_req.assign(req.begin(), req.end());
        out[0] = 0; out[1] = req[0]; out[2] = 0; out[3] = 1;
        return 4;
    }
    size_t trace_hid(std::span<const uint8_t> req, std::span<uint8_t> out) {
        calls++; th_req.assign(req.begin(), req.end());
        out[0] = 0x7D; out[1] = req[0];
        return 2;
    }
    uint8_t events_op = 0xFF;   // EVENTS (0x10): the op the dispatcher passed on
    size_t events(uint8_t op, std::span<uint8_t> out) {
        calls++; events_op = op;
        out[0] = op == 1; out[1] = 0x22; out[2] = 0; out[3] = 0xFF;
        return 4;
    }
    std::vector<uint8_t> cards_req;
    size_t cards(std::span<const uint8_t> req, std::span<uint8_t> out) {
        calls++; cards_req.assign(req.begin(), req.end());
        out[0] = 0xC4; out[1] = 0x33;
        return 2;
    }
    std::vector<uint8_t> twin_req;
    uint8_t twin_first = 0;   // what the fake answers in out[0] (0 = accepted)
    size_t twin(std::span<const uint8_t> req, std::span<uint8_t> out) {
        calls++; twin_req.assign(req.begin(), req.end());
        out[0] = twin_first; out[1] = req[0];
        return 2;
    }
};
