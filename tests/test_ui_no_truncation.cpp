// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The no-truncation walk: every page, every submenu, every Connection tab and the charger-test wizard are drawn in all four
// rotations over idle, ordinary and extreme device states, and any UI copy that had to be cut (fit_text, a Field cell grid,
// gfx_text's surface clip) fails the test through the recorder in tests/trunc_log.cpp. test_report() prints each string, its
// box width and the call site, and the label set here ("conn-sink rot 1 epr11") says which screen it was on.
// External data (saved names, vendor strings, PDO lists read off the device) uses fit_data and is only counted.
// A truncation is fixed by rewording the copy (docs/ui/UI_DESIGN.md section 6), not by hiding it here.
#include "tier.hpp"
#include "test_util.h"
#include "k2/core/strpack.hpp"
#include "card_fixtures.h"
#include "diag_fixture.h"
#include "fake_lcd.h"
#include "overlap_log.h"
#include "k2/battery/battery_hw.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/core/idle_hw.hpp"
#include "k2/drivers/usb.hpp"
#include "ui_stubs.h"
#include "ui_nav.h"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/text.hpp"
#include "k2/chargertest/resume_text.hpp"
#include "k2/chargertest/result_layout.hpp"
#include "k2/chargertest/svooc_ceiling.hpp"
#include "k2/chargertest/oem_watts.hpp"
#include "k2/fastcharge/fc_engine.hpp"
#include "k2/pd/emrec.hpp"
#include "k2/ui/run_layout.hpp"
#include "k2/pd/pd_sink.hpp"
#include <set>
#include <string>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <iterator>

using namespace k2;
namespace ct = charger_test;

namespace {

uint32_t g_t = 10000;   // the stub clock this test drives
int g_spec_results = 0;   // walks whose PD Spec run reached its Results
int g_ps_results = 0;   // walks whose PD Stress run reached its Results (the walk must cover them, not only the refusals)

struct Scenario {
    const char *name;
    int pdos;       // 0 none, 1..11 PDOs of the extreme list
    bool epr;       // the source's list carries the EPR levels (28 / 36 / 48 V)
    bool cable;     // an e-marker is on the cable
    bool load;      // a load: high power flowing on VBUS
};
constexpr Scenario kScenarios[] = {
    {"idle", 0, false, false, false},
    {"spr7", 7, false, false, false},
    {"epr11", 11, true, true, true},
    {"spr3-cable", 3, false, true, false},
};

void apply(const Scenario &sc) {
    g_stub = {};
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = sc.load ? 36000 : 5000;
    g_stub.pm.current_ma = sc.load ? 5000 : 1000;
    g_stub.pm.power_mw = static_cast<uint32_t>(sc.load ? 180000 : 5000);
    g_stub.pm.flow = power::Flow::Forward;
    g_stub.caps = {};
    if (sc.pdos) {
        g_stub.caps.valid = true;
        g_stub.caps.num_pdos = static_cast<uint8_t>(sc.pdos);
        g_stub.caps.spec_rev = sc.epr ? 3 : 2;
        const pd::Pdo mix[pd::kMaxPdos] = {
            {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000},      {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000},
            {pd::PdoType::Fixed, 15000, 15000, 3000, 0, 45000},    {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000},
            {pd::PdoType::Pps, 3300, 11000, 5000, 0, 55000},       {pd::PdoType::Pps, 3300, 21000, 5000, 0, 100000},
            {pd::PdoType::Avs, 15000, 28000, 5000, 0, 140000},     {pd::PdoType::Fixed, 28000, 28000, 5000, 0, 140000},
            {pd::PdoType::Fixed, 36000, 36000, 5000, 0, 180000},   {pd::PdoType::Fixed, 48000, 48000, 5000, 0, 240000},
            {pd::PdoType::Avs, 15000, 48000, 5000, 0, 240000}};
        for (int i = 0; i < sc.pdos; ++i) g_stub.caps.pdos[i] = mix[i];
    }
    g_stub.em = {};
    g_stub.cable_ans = {};
    if (sc.cable) {
        g_stub.em.valid = true;
        g_stub.em.vid = 0x2B1D; g_stub.em.pid = 0x1234;
        g_stub.em.max_current_a = 5; g_stub.em.max_voltage_v = 50; g_stub.em.max_power_w = 250;
        g_stub.em.epr_capable = true;
        // The longest vendor name a table row can carry (16 capitals) on the cable and on both sides' identity.
        g_stub.em.vendor_str = "SIXTEEN CHARS OK";
        for (pd::Identity *id : {&g_stub.vdm.identity, &g_stub.sink_vdm.identity, &g_stub.ident_identity, &g_stub.iq_status.id}) {
            id->valid = true; id->vid = 0x0456; id->pid = 0x1234; id->vendor = "SIXTEEN CHARS OK";
        }
        g_stub.cable_ans = k2::emk_variant::answered_from(2, 1);  // orientation B, PD3 + SVDM 1.0
        // The full read at its widest: an active optical cable (3-digit temperatures, hub hops, asymmetric), four SVIDs with
        // the Thunderbolt and DisplayPort modes decoded, a SOP'' plug with raw words.
        pd::Emarker &em = g_stub.em;
        em.is_active = true; em.vdo_version = 3; em.vdo2_valid = true; em.usb_lanes = 2; em.usb_gen2 = true;
        em.usb4_supported = true; em.optical_isolated = true; em.vconn_required = true;
        em.max_temp_c = 255; em.shutdown_temp_c = 255; em.u3_power = 4;
        em.raw_vdos[5] = 3u << 6 | 1u << 10 | 1u << 9 | 1u << 1;
        k2::cable_full::Full &f = g_stub.cable_full;
        f = {};
        f.valid = true;
        f.p1.svids_ack = true; f.p1.nsvid = 4; f.p1.mode_ack = 0xF; f.p1.svid = {0x8087, 0xFF01, 0xFF02, 0x1D45};
        f.p1.mode[0] = 3u << 16 | 1u << 19 | 1u << 21 | 1u << 22 | 1u << 23 | 1u << 25 | 1u;
        f.p1.mode[1] = 3u << 2 | 1u << 26 | 3u << 28 | 0x3Fu << 8 | 0x3Fu << 16;
        f.p1.mode[2] = 0xFFFFFFFFu; f.p1.mode[3] = 0xFFFFFFFFu;
        f.id2_ack = true; f.id2_n = 5; f.id2[0] = 0xFFFF; f.id2[2] = 0xFFFFu << 16;
        f.p2.svids_ack = true; f.p2.nsvid = 4; f.p2.mode_ack = 0xF; f.p2.svid = {0xFFFF, 0xFFFE, 0xFFFD, 0xFFFC};
        f.p2.mode = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    }
    // Device twins: names as long as the library takes (24 cells) next to short ones, one of every outcome kind.
    stub_twin_reset();
    stub_twin_add("ABCDEFGHIJKLMNOPQRSTUVWX", {0x3601912C, 0x0002D12C, 0xC0DC323C});
    stub_twin_add("Laptop", {0x3601912C});
    stub_twin_add("WWWWWWWWWWWWWWWWWWWWWWWW", {0x2601912C, 0x0002D12C, 0x0003C12C, 0xC0DC3264});
    stub_twin_add("Camera", {0x0001912C});
    // The widest Details rows: every PDO kind at odd levels, a battery Request, the longest USB lines, six SVIDs, two modes.
    {
        twin::Twin &w = g_stub.twins[stub_twin_add("WWWWWWWWWWWWWWWWWWWWWWWW",
                                                   {0x3601912Cu, (2u << 30) | (430u << 20) | (95u << 10) | 325u,
                                                    (1u << 30) | (430u << 20) | (95u << 10) | 1023u, 0xC0DC3264u,
                                                    0xD0DC3264u | (1u << 28), (375u << 10) | 495u, (270u << 10) | 325u},
                                                   0xFFFF, 0xFFFF) - 1].second;
        w.pd_rev = 2;
        w.id_hi = (3u << 4) | 3u;
        w.rdo = (3u << 28) | (1023u << 10) | 1000u;
        w.rdo_pdo = (1u << 30) | (430u << 20) | (95u << 10) | 1023u;
        w.revision = 0xFFFF0000u;
        w.method = twin::Method::Alone;                 // learned alone: the PDP row shows
        w.sink_ext_len = 24;                            // the widest PDP row: "SPR 255W EPR 255W PPS AVS" wraps
        w.sink_ext[17] = 0x21; w.sink_ext[18] = 255; w.sink_ext[19] = 255; w.sink_ext[20] = 255; w.sink_ext[23] = 255;
        w.decl.n_pt = 2;
        w.decl.pt = {0xFFFFFFFFu, 0xFFFFFFFFu};
        w.decl.n_svids = 6;
        w.decl.svids = {0xFF01, 0x8087, 0xFFFF, 0xFFFE, 0xFFFD, 0xFFFC};
        w.decl.n_modes = 2;
        w.decl.mode_svid = {0xFF01, 0x8087};
        w.decl.mode_vdo = {0xFFFFFFFFu, 0xFFFFFFFFu};
        w.obs.valid = true;
        w.obs.family = 3;
        w.obs.tbt = 2;
        w.obs.mbps = 40000;
        w.obs.flags = twin::kObsDp | twin::kObsDp4 | twin::kObsCableLimited;
    }
}

// Every distinct screen of the firmware, as the remote's goto_page() names it.
struct Screen { const char *name; uint8_t page; Menu menu; bool is_menu; };

// Names the screen about to be shown: goto_page() and the button presses draw at once, so the label comes first.
void enter(const char *screen, int rot, const char *scenario) {
    char label[64];
    std::snprintf(label, sizeof label, "%s rot %d %s", screen, rot, scenario);
    trunc::context(label);
}
void draw_for_a_while(Ui &ui, const char *screen, int rot, const char *scenario) {
    enter(screen, rot, scenario);    for (int i = 0; i < 6; ++i) { g_t += 150; ui.tick(g_t); }
    // A switch paints over several ticks (budgeted rows, the erase pass): tick on at the same time (a run's clock must not
    // move) until a tick paints nothing.
    for (int i = 0, last = -1; i < 60 && static_cast<int>(g_lcd_windows) != last; ++i) { last = static_cast<int>(g_lcd_windows); ui.tick(g_t); }
    trunc::settled();   // a press's paint runs over several ticks: only the frame it ends on counts
}

void walk_pages(Ui &ui, int rot, const Scenario &sc) {
    constexpr uint8_t pages = static_cast<uint8_t>(Page::Count);
    static const char *const kPageNames[] = {"home", "detail", "charger-test", "lines", "settings", "graphs", "ripple"};
    static_assert(std::size(kPageNames) == pages, "a page without a name here is walked out of bounds");
    for (uint8_t p = 0; p < pages; ++p) {
        enter(kPageNames[p], rot, sc.name);
        CHECK_EQ(ui.goto_page(p, g_t), true);
        draw_for_a_while(ui, kPageNames[p], rot, sc.name);
    }
    static const char *const kMenuNames[] = {"trigger", "emarker", "pd-trigger", "cable-r", "black-box", "spoof", "usb-link",
                                             "autorotate", "cards", "share", "connection", "diag", "qrtest", "twin", "loop-probe",
                                             "pd-stress", "diagnosis", "battery", "memory", "display", "tools", "home-boxes", "pd-spec", "compat", "ct-settings", "supply", "fuse", "charge-limit"};
    static_assert(std::size(kMenuNames) == static_cast<std::size_t>(Menu::Count), "a menu without a name here is walked under another's label");
    for (uint8_t m = 0; m < static_cast<uint8_t>(Menu::Count); ++m) {
        enter(kMenuNames[m], rot, sc.name);
        ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
        if (!ui.push_menu(static_cast<Menu>(m), g_t)) continue;   // a menu that refuses to open has nothing to draw
        draw_for_a_while(ui, kMenuNames[m], rot, sc.name);
    }
    // Device twins: every row has been the focused one (note line open), then the armed confirm and the Learn row's refusal.
    enter("twin-rows", rot, sc.name);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
    if (ui.push_menu(Menu::Twin, g_t)) {
        draw_for_a_while(ui, "twin-rows", rot, sc.name);
        ui.on_button(Button::Ok, ButtonEvent::Short, g_t);                      // arms the first row (or says why not)
        draw_for_a_while(ui, "twin-armed", rot, sc.name);
        for (int i = 0; i < 6; ++i) { ui.on_button(Button::Plus, ButtonEvent::Short, g_t); g_t += 150; ui.tick(g_t); }
        ui.on_button(Button::Ok, ButtonEvent::Short, g_t);                      // Learn from device
        draw_for_a_while(ui, "twin-learn", rot, sc.name);
    }
    // Twin Details of the widest twin (the last one), every row on screen once.
    enter("twin-details", rot, sc.name);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
    if (ui.push_menu(Menu::Twin, g_t)) {
        for (int i = 0; i < 4; ++i) { ui.on_button(Button::Plus, ButtonEvent::Short, g_t); g_t += 150; ui.tick(g_t); }
        ui.on_button(Button::Ok, ButtonEvent::Short, g_t);                      // its detail, Prove live focused
        draw_for_a_while(ui, "twin-detail-wide", rot, sc.name);
        ui.on_button(Button::Minus, ButtonEvent::Short, g_t);
        ui.on_button(Button::Ok, ButtonEvent::Short, g_t);                      // Details
        CHECK_EQ(ui.twin_page().in_details(), true);
        draw_for_a_while(ui, "twin-details", rot, sc.name);
        for (int i = 0; i < 40; ++i) {
            ui.on_button(Button::Plus, ButtonEvent::Short, g_t);
            draw_for_a_while(ui, "twin-details", rot, sc.name);
        }
    }
    // Loop probe: the armed confirm, a run in flight, its end (share view, then back to the table), a BACK stop.
    enter("loop-probe", rot, sc.name);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
    if (ui.push_menu(Menu::LoopProbe, g_t)) {
        ui.on_button(Button::Ok, ButtonEvent::Short, g_t);                      // arms START (or says why not)
        draw_for_a_while(ui, "loop-armed", rot, sc.name);
        ui.on_button(Button::Ok, ButtonEvent::Short, g_t);                      // starts (or the refusal footer)
        draw_for_a_while(ui, "loop-running", rot, sc.name);
        for (int i = 0; i < 80 && ui.loop_probe_busy(); ++i) { g_t += 150; ui.tick(g_t); }
        if (ui.menu() == Menu::Share) ui.on_button(Button::Back, ButtonEvent::Short, g_t);
        draw_for_a_while(ui, "loop-done", rot, sc.name);
        ui.on_button(Button::Ok, ButtonEvent::Short, g_t);
        ui.on_button(Button::Ok, ButtonEvent::Short, g_t + 10);
        draw_for_a_while(ui, "loop-running-again", rot, sc.name);
        ui.on_button(Button::Back, ButtonEvent::Short, g_t);                    // stops a live run (pops an idle page)
        draw_for_a_while(ui, "loop-stopped", rot, sc.name);
    }
    // PD Stress: every Setup row focused (its note open), Review idle and armed, a run, its stop, every result row, both Detail
    // pages, then Save (the saved row shows on Setup) and a saved result opened again.
    // The run refuses a load, so the output is empty for it and the stub converter follows each Request.
    enter("pd-stress", rot, sc.name);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
    const int32_t amps_before = g_stub.pm.current_ma;
    const auto sink_before = g_stub.sink;
    const auto cc_before = g_stub.caps.active_cc;
    g_stub.pm.current_ma = 0;
    if (g_stub.caps.valid) g_stub.caps.active_cc = 1;
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.result = pd::SinkResult::Ok;
    g_stub.sink.pos = 1; g_stub.sink.mv = 5000; g_stub.sink.ps_rdy_inferred = true;
    if (ui.push_menu(Menu::PdStress, g_t)) {
        auto step = [&](Button b, const char *what) {
            ui.on_button(b, ButtonEvent::Short, g_t);
            draw_for_a_while(ui, what, rot, sc.name);
        };
        ui.context().keep.pdstress.sel = 0;
        draw_for_a_while(ui, "ps-setup", rot, sc.name);
        for (int i = 0; i < 24; ++i) step(Button::Plus, "ps-setup-rows");
        ui.context().keep.pdstress.sel = PdStressPage::kDoneRow;
        step(Button::Ok, "ps-review");
        step(Button::Ok, "ps-armed");
        step(Button::Ok, "ps-running");                                          // starts (or the refusal footer)
        for (int i = 0; i < 10; ++i) { g_t += 500; ui.tick(g_t); }
        step(Button::Back, "ps-stopping");                                       // stops a run (Setup on an idle Review)
        for (int i = 0; i < 60 && ui.pd_stress().active(); ++i) { g_t += 500; ui.tick(g_t); }
        draw_for_a_while(ui, "ps-results", rot, sc.name);
        if (ui.pd_stress_page() && ui.pd_stress_page()->stage() == PdStressPage::Stage::Results) {
            g_ps_results++;
            step(Button::Ok, "ps-detail");
            step(Button::Plus, "ps-detail-2");
            step(Button::Back, "ps-results");
            for (int i = 0; i < 16; ++i) step(Button::Plus, "ps-result-rows");
            const int save = ui.pd_stress_page()->result_rows() - 2;
            for (int i = 0; i < 16; ++i) step(Button::Minus, "ps-result-rows");
            for (int i = 0; i < save; ++i) step(Button::Plus, "ps-result-rows");
            step(Button::Ok, "ps-saved");
            ui.context().keep.pdstress.sel = PdStressPage::kSavedRow0;
            step(Button::Ok, "ps-saved-result");
        }
    }
    // PD Spec: Review, the armed confirm, the wait or the run, a stop, then the results and a check's detail.
    if (ui.push_menu(Menu::PdSpec, g_t)) {
        auto step = [&](Button b, const char *what) {
            ui.on_button(b, ButtonEvent::Short, g_t);
            draw_for_a_while(ui, what, rot, sc.name);
        };
        draw_for_a_while(ui, "spec-review", rot, sc.name);
        step(Button::Ok, "spec-armed");
        step(Button::Ok, "spec-started");                                        // Waiting or Running (or the refusal footer)
        for (int i = 0; i < 40; ++i) { g_t += 500; ui.tick(g_t); }                // past the warm Rd gap, the wake and the cable window
        draw_for_a_while(ui, "spec-running", rot, sc.name);
        step(Button::Back, "spec-stopping");
        for (int i = 0; i < 60 && ui.pd_spec().active(); ++i) { g_t += 500; ui.tick(g_t); }
        draw_for_a_while(ui, "spec-results", rot, sc.name);
        if (ui.pd_spec_page() && ui.pd_spec_page()->stage() == PdSpecPage::Stage::Results) {
            g_spec_results++;
            for (int i = 0; i < PdSpecPage::kRows; ++i) step(Button::Plus, "spec-result-rows");
            for (int i = 0; i < PdSpecPage::kRows; ++i) step(Button::Minus, "spec-result-rows");
            step(Button::Ok, "spec-detail");
            for (int i = 0; i < PdSpecPage::kRows; ++i) step(Button::Plus, "spec-detail-rows");
            step(Button::Back, "spec-results");
        }
    }
    g_stub.pm.current_ma = amps_before;
    g_stub.sink = sink_before;
    g_stub.caps.active_cc = cc_before;
    // The K2 page: every row focused (its note open) and every value row opened and stepped end to end in both directions, with
    // the Memory rows at their healthy, caution, error, large and unmeasured readings, the System rows at their worst counters and
    // the Display rows at what the remote can store. What the walk changes is put back after it.
    {
        const uiprefs::Prefs saved = uiprefs::stored();
        const idle::Config saved_cfg = idle_hw::config();
        const auto saved_boxes = ui.context().keep.home_boxes;
        const uint8_t saved_back = ui.context().keep.long_back;
        const uint8_t rot0 = ui.rotation();
        const bool locked0 = ui.rotation_locked();
        const usb::Stats saved_usb = usb::stats;
        usb::stats.resets = usb::stats.isrs = usb::stats.log_sent = usb::stats.log_dropped = usb::stats.poll_gap_max = UINT32_MAX;
        memstat::Snapshot m;
        m.ram_total = 98304; m.ram_static = 98304; m.psp_size = 10944; m.msp_size = 1344;
        m.fs_blocks = 146; m.fs_block_bytes = 2048; m.image_bytes = 944128; m.flash_bytes = 944128; m.ok = true;
        const struct { const char *what; uint32_t psp_now, psp_low, msp_low, fs_used; bool fs_valid, ok; } mem_cases[] = {
            {"mem-ok", 9000, 7400, 1200, 12, true, true},
            {"mem-caution", 6800, 6500, 800, 120, true, true},
            {"mem-error", 5400, 5312, 20, 146, true, true},
            {"mem-big", 10944, 10944, 1344, 0, true, true},
            {"mem-unmeasured", 0, 0, 0, 0, false, false},
        };
        const struct { std::uint8_t pct; std::uint16_t dim_s, off_s; } cfgs[] = {{100, 30, 1800}, {55, 119, 65535}, {7, 1, 59999}};
        const auto is_set = [&] { return std::string_view(ui.labels().b[static_cast<int>(Button::Ok)].shrt) == "Set"; };
        int value_rows = 0;
        for (std::size_t pass = 0; pass < std::size(mem_cases); pass++) {
            const auto &c = mem_cases[pass];
            m.psp_now = c.psp_now; m.psp_low = c.psp_low; m.msp_low = c.msp_low; m.fs_used = c.fs_used;
            m.fs_valid = c.fs_valid; m.ok = c.ok;
            stub_memstat_set(m);
            idle::Config cfg = saved_cfg;
            const auto &d = cfgs[pass % std::size(cfgs)];
            cfg.brightness = d.pct; cfg.dim_after_s = d.dim_s; cfg.off_after_s = d.off_s;
            idle_hw::set_config(cfg);
            ui.context().keep.settings_sel = 0;
            ui.goto_page(static_cast<uint8_t>(Page::Settings), g_t);
            for (int i = 0; i < SettingsPage::kRows; i++) {
                draw_for_a_while(ui, pass == 0 ? "k2-row" : c.what, rot, sc.name);
                if (pass == 0 && ui.context().keep.settings_sel == SettingsPage::kAutorotateRow) {   // Autorotate cycles on OK: each of its 5 values
                    for (int k = 0; k < 5; k++) { ui.on_button(Button::Ok, ButtonEvent::Short, g_t); draw_for_a_while(ui, "k2-autorotate", rot, sc.name); }
                    ui.configure_rotation(!locked0, rot0); ui.set_rotation(rot0, g_t);
                }
                if (pass == 0 && is_set()) {   // the editor once per rotation: every value of the row, both ways
                    value_rows++;
                    ui.on_button(Button::Ok, ButtonEvent::Short, g_t);
                    for (int k = 0; k < 12; k++) { ui.on_button(Button::Plus, ButtonEvent::Short, g_t); draw_for_a_while(ui, "k2-edit", rot, sc.name); }
                    for (int k = 0; k < 12; k++) { ui.on_button(Button::Minus, ButtonEvent::Short, g_t); draw_for_a_while(ui, "k2-edit", rot, sc.name); }
                    ui.on_button(Button::Ok, ButtonEvent::Short, g_t);
                }
                if (ui.context().keep.settings_sel == SettingsPage::kResetBoxesRow && pass == 0) {   // armed: the CONFIRM pill
                    ui.on_button(Button::Ok, ButtonEvent::Short, g_t);
                    draw_for_a_while(ui, "k2-reset-armed", rot, sc.name);
                }
                ui.on_button(Button::Plus, ButtonEvent::Short, g_t);
            }
        }
        CHECK_EQ(value_rows, 8);   // Smoothing, Long Back, the 3 Display and the 3 Box rows (Test level and Sweep step: ct-settings)
        stub_memstat_set(memstat::Snapshot{});
        usb::stats = saved_usb;
        uiprefs::set(saved);
        power::set_smoothing(saved.smoothing);
        ui.charger_test_set_level(saved.ct_level);
        ui.charger_test_set_sweep_depth(saved.sweep_depth);
        ui.set_home_boxes(saved_boxes);
        ui.set_long_back(saved_back);
        idle_hw::set_config(saved_cfg);
        ui.configure_rotation(!locked0, rot0);
        ui.set_rotation(rot0, g_t);
        ui.context().keep.settings_sel = 0;
    }
    // Charger test settings: every row with every value shown in the help window (the editors both ways, each toggle both states).
    enter("ct-settings", rot, sc.name);
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), g_t);
    if (ui.push_menu(Menu::CtSettings, g_t)) {
        const uiprefs::Prefs saved = uiprefs::stored();
        const bool units0 = uiprefs::legacy_units_shown;
        for (int row = 0; row < CtSettingsPage::kRows; row++) {
            draw_for_a_while(ui, "ct-settings-row", rot, sc.name);
            ui.on_button(Button::Ok, ButtonEvent::Short, g_t);   // opens the editor, or flips the toggle
            draw_for_a_while(ui, "ct-settings-ok", rot, sc.name);
            if (row < 2) {
                for (int k = 0; k < 4; k++) { ui.on_button(Button::Plus, ButtonEvent::Short, g_t); draw_for_a_while(ui, "ct-settings-edit", rot, sc.name); }
                for (int k = 0; k < 4; k++) { ui.on_button(Button::Minus, ButtonEvent::Short, g_t); draw_for_a_while(ui, "ct-settings-edit", rot, sc.name); }
            }
            ui.on_button(Button::Ok, ButtonEvent::Short, g_t);   // closes the editor, or flips the toggle back
            draw_for_a_while(ui, "ct-settings-ok", rot, sc.name);
            ui.on_button(Button::Plus, ButtonEvent::Short, g_t);
        }
        uiprefs::set(saved);
        uiprefs::legacy_units_shown = units0;
        ui.charger_test_legacy_changed();
        ui.charger_test_set_level(saved.ct_level);
        ui.charger_test_set_sweep_depth(saved.sweep_depth);
    }
    // Battery: every row focused (note open) idle, then a round trip through its states (charging, the armed hand end, between
    // the phases, discharging, done), the saved runs and a stored run.
    enter("battery", rot, sc.name);
    stub_battery_reset();
    ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
    if (ui.push_menu(Menu::Battery, g_t)) {
        auto step = [&](Button b, const char *what) {
            ui.on_button(b, ButtonEvent::Short, g_t);
            draw_for_a_while(ui, what, rot, sc.name);
        };
        auto all_rows = [&](const char *what) {
            for (int i = 0; i < 14; ++i) step(Button::Plus, what);
            for (int i = 0; i < 14; ++i) step(Button::Minus, what);
        };
        auto go_to = [&](battery::view::Act a) {
            const BatteryPage *p = ui.battery_page();
            for (int i = 0; p && i < 14 && p->act() != a; ++i) step(Button::Plus, "bt-move");
        };
        all_rows("bt-idle");
        go_to(battery::view::Act::StartRoundTrip);
        step(Button::Ok, "bt-start");
        battery::hw::poll(g_t, true);
        all_rows("bt-charging");
        go_to(battery::view::Act::EndPhase);
        step(Button::Ok, "bt-armed");
        step(Button::Ok, "bt-between");
        battery::hw::poll(g_t, true);
        all_rows("bt-between");
        go_to(battery::view::Act::Next);
        step(Button::Ok, "bt-discharging");
        all_rows("bt-discharging");
        go_to(battery::view::Act::EndPhase);
        step(Button::Ok, "bt-armed-2");
        step(Button::Ok, "bt-done");
        battery::hw::poll(g_t, true);
        all_rows("bt-done");
        go_to(battery::view::Act::Runs);
        step(Button::Ok, "bt-runs");
        step(Button::Ok, "bt-stored");
        all_rows("bt-stored");
        step(Button::Back, "bt-runs");
        step(Button::Back, "bt-done");
        ui.on_button(Button::Back, ButtonEvent::Short, g_t);
    }
    // Battery, long values: a 3-digit id, 123.4 Wh, 99999 mAh, 99h59m59s; a discharge measuring, then Saved runs with the
    // efficiency of separate runs (a charge, then a discharge) atop, and each stored run.
    stub_battery_reset();
    if (battery::hw::service().volume()) {
        namespace bt = battery;
        const auto rec = [](std::uint16_t id, bt::Mode m, bt::RunState st) {
            bt::Record r;
            r.mode = m;
            r.state = st;
            r.armed = true;
            r.id = id;
            r.phases = m == bt::Mode::RoundTrip ? 2 : 1;
            const bool dis = m == bt::Mode::Discharge;
            const bt::End e = st == bt::RunState::Measuring ? bt::End::Running : bt::End::Auto;
            r.ph[0] = bt::PhaseRec{dis ? bt::Kind::Discharge : bt::Kind::Charge, e, 0, 359'999, dis ? 0u : 123'456'789u,
                                   dis ? 123'456'789u : 0u, dis ? 0u : 99'999'000u, dis ? 99'999'000u : 0u};
            if (r.phases == 2) r.ph[1] = bt::PhaseRec{bt::Kind::Discharge, e, 0, 359'999, 0, 99'456'789, 0, 99'999'000};
            return r;
        };
        bt::store::save(*battery::hw::service().volume(), rec(997, bt::Mode::RoundTrip, bt::RunState::Done));
        bt::store::save(*battery::hw::service().volume(), rec(998, bt::Mode::Charge, bt::RunState::Done));
        bt::store::save(*battery::hw::service().volume(), rec(999, bt::Mode::Discharge, bt::RunState::Done));
        battery::hw::service().rec().restore(rec(999, bt::Mode::Discharge, bt::RunState::Measuring));
    }
    enter("battery-long", rot, sc.name);
    if (ui.push_menu(Menu::Battery, g_t)) {
        auto step = [&](Button b, const char *what) {
            ui.on_button(b, ButtonEvent::Short, g_t);
            draw_for_a_while(ui, what, rot, sc.name);
        };
        auto all_rows = [&](const char *what) {
            for (int i = 0; i < 14; ++i) step(Button::Plus, what);
            for (int i = 0; i < 14; ++i) step(Button::Minus, what);
        };
        all_rows("bt-long-measuring");
        battery::hw::service().rec().finish();
        all_rows("bt-long-done");
        const BatteryPage *p = ui.battery_page();
        for (int i = 0; p && i < 14 && p->act() != battery::view::Act::Runs; ++i) step(Button::Plus, "bt-long-move");
        step(Button::Ok, "bt-long-runs");
        all_rows("bt-long-runs");
        for (int k = 0; k < 3; ++k) {
            step(Button::Ok, "bt-long-stored");
            all_rows("bt-long-stored");
            step(Button::Back, "bt-long-runs");
            step(Button::Plus, "bt-long-runs");
        }
        step(Button::Back, "bt-long-done");
        ui.on_button(Button::Back, ButtonEvent::Short, g_t);
    }
    stub_battery_reset();
    // PD diagnosis: every row of the fixture reports has been the focused one (note line open), and Home row 1 with each.
    {
        static const char *const kDiagFixtures[] = {"tests/fixtures/bbdiag/hub_rear_60w.raw", "tests/fixtures/bbdiag/ramp_70w.raw",
                                                    "tests/fixtures/bbdiag/stress_soft_resets.raw",
                                                    "tests/fixtures/bbdiag/splitter_rear_left.raw",
                                                    "tests/fixtures/bbdiag/oneplus_usba_svooc_inline.raw"};
        const k2::pd::diag::Report saved = g_stub.diag_report;
        const uint8_t saved_state = g_stub.diag_state;
        for (const char *path : kDiagFixtures) {
            g_stub.diag_report = path == kDiagFixtures[0] ? diag_fixture::case1() : diag_fixture::report(path);
            g_stub.diag_state = 1;
            enter("diagnosis-rows", rot, sc.name);
            ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
            if (ui.push_menu(Menu::Diagnosis, g_t)) {
                draw_for_a_while(ui, "diagnosis-rows", rot, sc.name);
                for (int i = 0; i < 24; ++i) { ui.on_button(Button::Plus, ButtonEvent::Short, g_t); g_t += 150; ui.tick(g_t); }
            }
            enter("home-diag", rot, sc.name);
            CHECK_EQ(ui.goto_page(static_cast<uint8_t>(Page::Home), g_t), true);
            draw_for_a_while(ui, "home-diag", rot, sc.name);
        }
        g_stub.diag_report = saved;
        g_stub.diag_state = saved_state;
    }
    static const char *const kTabNames[] = {"conn-source", "conn-cable", "conn-sink"};
    for (uint8_t tab = 0; tab < 3; ++tab) {
        enter(kTabNames[tab], rot, sc.name);
        if (!ui.goto_page(static_cast<uint8_t>(kConnTabAlias + tab), g_t)) continue;
        draw_for_a_while(ui, kTabNames[tab], rot, sc.name);
        // The tab's own Info rows: scroll the list to its end so every row has been shown.
        for (int i = 0; i < 24; ++i) { ui.on_button(Button::Plus, ButtonEvent::Short, g_t); g_t += 150; ui.tick(g_t); }   // the Cable tab's 24 rows
        draw_for_a_while(ui, kTabNames[tab], rot, sc.name);
        // Switch to the Actions sub-page via Long Back and walk every action row.
        if (ui.connection_page().has_pages()) {
            ui.on_button(Button::Back, ButtonEvent::Long, g_t);
            draw_for_a_while(ui, kTabNames[tab], rot, sc.name);
            for (int i = 0; i < 8; ++i) { ui.on_button(Button::Plus, ButtonEvent::Short, g_t); g_t += 150; ui.tick(g_t); }
            draw_for_a_while(ui, kTabNames[tab], rot, sc.name);
        }
    }
}

// A survey driven to its end with every action answered as `o` (the plan hands the actions out one by one).
void finish_survey(const pd::SvCtx &c, pd::SvOutcome o) {
    pd::Survey &s = g_stub.survey;
    s.start(c, g_t);
    uint32_t now = g_t;
    for (int guard = 0; guard < 400 && s.running(); guard++) {
        const pd::SvAct a = s.poll(now, true, true);
        now += 10;
        if (a == pd::SvAct::None) continue;
        switch (a) {
        case pd::SvAct::Caps: s.set(pd::SvField::Caps, o); break;
        case pd::SvAct::Wire:
            for (pd::SvField f : {pd::SvField::Identity, pd::SvField::Svids, pd::SvField::Modes, pd::SvField::CapsExt, pd::SvField::MfrInfo}) s.set(f, o);
            break;
        case pd::SvAct::Epr: s.set(pd::SvField::EprList, o); break;
        case pd::SvAct::Cable: s.set(pd::SvField::Cable, o); break;
        default: break;
        }
        s.finish(now);
    }
}

// The worst-case data of every Details row: a 26-char manufacturer name, the longest extended caps, twelve SVIDs, modes and an
// eleven-entry EPR list. The rows must fit whole (external text is copied up to the cells, lists keep whole entries).
void fill_survey_answers() {
    g_stub.ext = {};
    g_stub.ext.mfr.valid = true; g_stub.ext.mfr.vid = 0xFFFF; g_stub.ext.mfr.pid = 0xFFFF;
    std::strcpy(g_stub.ext.mfr.name, "ABCDEFGHIJKLMNOPQRSTUVWXYZ");
    g_stub.ext.caps_ext.valid = true; g_stub.ext.caps_ext.pdp_w = 240; g_stub.ext.caps_ext.epr_pdp_w = 240;
    g_stub.vdm = {};
    g_stub.vdm.num_svids = 12;
    for (int i = 0; i < 12; i++) g_stub.vdm.svids[static_cast<std::size_t>(i)] = static_cast<uint16_t>(0xFF00 + i);
    g_stub.vdm.modes_svid = 0xFF01; g_stub.vdm.num_modes = 6;
    g_stub.epr_info_caps = {};
    g_stub.epr_info_caps.valid = true; g_stub.epr_info_caps.num_pdos = 11; g_stub.epr_info_caps.epr = true;
    const pd::Pdo e[4] = {{pd::PdoType::Fixed, 28000, 28000, 5000, 0x0002D12C, 140000}, {pd::PdoType::Fixed, 36000, 36000, 5000, 0x0003C12C, 180000},
                          {pd::PdoType::Fixed, 48000, 48000, 5000, 0x0004B12C, 240000}, {pd::PdoType::Avs, 15000, 48000, 5000, 0xC0000000u, 240000}};
    for (int i = 0; i < 11; i++) g_stub.epr_info_caps.pdos[static_cast<std::size_t>(i)] = e[i % 4];
}

// The survey on the Connection tabs: its progress, its summary, every blocked reason and the Details page, with the worst-case
// answers, in this rotation. The pop-up is opened on each tab too (the Details / Main page item).
void walk_survey(Ui &ui, int rot, const Scenario &sc) {
    const pd::SvCtx live{.contract = true, .inline_sink = false, .charger_test = false, .xiaomi_chain = false, .pd20 = false, .epr_capable = true};
    pd::SvCtx inl = live; inl.inline_sink = true;
    pd::SvCtx ctest = live; ctest.charger_test = true;
    pd::SvCtx xia = live; xia.xiaomi_chain = true;
    pd::SvCtx pd20 = live; pd20.pd20 = true;
    struct Variant { const char *name; pd::SvCtx ctx; pd::SvOutcome o; bool run_to_end; bool answers; };
    const Variant variants[] = {
        {"sv-running", live, pd::SvOutcome::Answered, false, false},
        {"sv-got", live, pd::SvOutcome::Answered, true, true},
        {"sv-refused", live, pd::SvOutcome::Refused, true, false},
        {"sv-silent", live, pd::SvOutcome::Silent, true, false},
        {"sv-unasked", live, pd::SvOutcome::NotAsked, true, false},
        {"sv-nosvids", live, pd::SvOutcome::NoSvids, true, false},
        {"sv-inline", inl, pd::SvOutcome::Answered, true, false},
        {"sv-ctest", ctest, pd::SvOutcome::Answered, true, false},
        {"sv-xiaomi", xia, pd::SvOutcome::Answered, true, false},
        {"sv-pd20", pd20, pd::SvOutcome::Answered, true, true},
    };
    char name[48];
    for (const Variant &v : variants) {
        g_stub.survey = pd::Survey();
        g_stub.ext = {}; g_stub.vdm = {}; g_stub.epr_info_caps = {};
        if (v.answers) fill_survey_answers();
        if (v.run_to_end) finish_survey(v.ctx, v.o);
        else g_stub.survey.start(v.ctx, g_t);
        for (uint8_t tab = 0; tab < 3; ++tab) {
            std::snprintf(name, sizeof name, "conn-%u %s", unsigned(tab), v.name);
            if (!ui.goto_page(static_cast<uint8_t>(kConnTabAlias + tab), g_t)) continue;
            draw_for_a_while(ui, name, rot, sc.name);
            for (int step = 0; step < 3; ++step) {
                ui.on_button(Button::Plus, ButtonEvent::Short, g_t);
                draw_for_a_while(ui, name, rot, sc.name);
            }
            if (tab == 0) {
                ui.open_place_actions(bench::Place::Charger, g_t += 50);
                draw_for_a_while(ui, name, rot, sc.name);
                const int log_idx = ui.connection_page().act_count() - 1;
                for (int i = 0; i < log_idx; i++) ui.on_button(Button::Plus, ButtonEvent::Short, g_t += 50);
                draw_for_a_while(ui, name, rot, sc.name);
                ui.on_button(Button::Ok, ButtonEvent::Short, g_t += 50);
                draw_for_a_while(ui, "conn-charger-log", rot, sc.name);
                ui.on_button(Button::Plus, ButtonEvent::Short, g_t += 50);
                draw_for_a_while(ui, "conn-charger-log-scroll", rot, sc.name);
                ui.on_button(Button::Back, ButtonEvent::Short, g_t += 50);
                ui.on_button(Button::Back, ButtonEvent::Short, g_t += 50);
            }
        }
    }
    g_stub.survey = pd::Survey();
    g_stub.ext = {}; g_stub.vdm = {}; g_stub.epr_info_caps = {};
}

// The charger test's setup: Review, Tests, Custom, every family Group, the identity list, Review again and its confirmation.
void walk_wizard(Ui &ui, int rot, const Scenario &sc) {
    enter("wizard-tests", rot, sc.name);
    ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), g_t);
    auto press = [&](Button b) { g_t += 150; ui.on_button(b, ButtonEvent::Short, g_t); ui.tick(g_t + 50); g_t += 50; };
    auto step_all_rows = [&](const char *name, int rows) {
        draw_for_a_while(ui, name, rot, sc.name);
        for (int i = 0; i < rows; ++i) { press(Button::Plus); draw_for_a_while(ui, name, rot, sc.name); }
        for (int i = 0; i < rows; ++i) press(Button::Minus);
    };
    const auto top = [&] { for (int i = 0; i < 12; ++i) press(Button::Minus); };
    top();
    step_all_rows("wizard-review", 6);
    press(Button::Ok);   // Review's first row: Tests
    CHECK_EQ(ui.charger_test_stage(), 0);
    top();
    step_all_rows("wizard-tests", 8);
    // Custom, the last row: the families, then each family's Group page (long OK opens, BACK leaves; Xiaomi has none).
    for (int i = 0; i < 5; ++i) press(Button::Plus);
    press(Button::Ok);
    CHECK_EQ(ui.charger_test_stage(), 14);
    step_all_rows("wizard-custom", 10);
    for (int row = 0; row < 6; ++row) {
        top();
        for (int i = 0; i < row; ++i) press(Button::Plus);
        ui.on_button(Button::Ok, ButtonEvent::Long, g_t);
        if (ui.charger_test_stage() != 1) continue;
        step_all_rows("wizard-group", 6);
        press(Button::Back);
    }
    CHECK_EQ(ui.charger_test_stage(), 14);
    press(Button::Back);
    // A preset: Review. Then its Spoof row, the third: the identity list.
    top();
    press(Button::Ok);
    CHECK_EQ(ui.charger_test_stage(), 4);
    top();
    press(Button::Plus); press(Button::Plus); press(Button::Ok);
    CHECK_EQ(ui.charger_test_stage(), 2);
    top();
    step_all_rows("wizard-cable", 6);
    for (int i = 0; i < 12; ++i) press(Button::Minus);
    press(Button::Ok);
    CHECK_EQ(ui.charger_test_stage(), 4);   // on START
    press(Button::Ok);   // the first START press opens the confirmation, nothing is touched
    draw_for_a_while(ui, "wizard-confirm", rot, sc.name);
    press(Button::Back);
    draw_for_a_while(ui, "wizard-back", rot, sc.name);
}

// The PD limit armed at its widest (100 W): the Home protocol row, the LINK chip, the Tools row and every picker row focused.
// The limiter's own state is restored, so the other walks keep their scenario.
void walk_limit(Ui &ui, int rot, const Scenario &sc) {
    auto press = [&](Button b) { g_t += 150; ui.on_button(b, ButtonEvent::Short, g_t); ui.tick(g_t + 50); g_t += 50; };
    g_stub.lim = {};
    g_stub.lim.state = pd::LimState::Armed; g_stub.lim.limit_mw = 100000; g_stub.lim.cfg = pd::lim_config_watts(100000);
    ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
    draw_for_a_while(ui, "limit-home", rot, sc.name);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
    ui.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), g_t);
    ui.context().keep.tools_sel = 0;
    for (int i = 0; i < ToolsPage::kLimitRow; i++) press(Button::Plus);   // PD Limit, right after Trigger
    draw_for_a_while(ui, "limit-tools-row", rot, sc.name);
    press(Button::Ok);     // the overview
    draw_for_a_while(ui, "limit-overview", rot, sc.name);
    for (int i = 0; i < 4; ++i) { press(Button::Plus); draw_for_a_while(ui, "limit-overview", rot, sc.name); }
    // Back to Fixed (row 0), its volts edit, then its amps edit
    for (int i = 0; i < 4; ++i) press(Button::Minus);
    press(Button::Ok);     // Fixed volts
    draw_for_a_while(ui, "limit-fixed-v", rot, sc.name);
    press(Button::Minus);  // step down from Max
    draw_for_a_while(ui, "limit-fixed-v", rot, sc.name);
    press(Button::Ok);     // Fixed amps
    draw_for_a_while(ui, "limit-fixed-a", rot, sc.name);
    press(Button::Minus);
    draw_for_a_while(ui, "limit-fixed-a", rot, sc.name);
    press(Button::Ok);     // back to the overview
    // Apply -> Confirm: CONFIRM, then OFF (a limit is armed)
    for (int i = 0; i < 3; ++i) press(Button::Plus);
    press(Button::Ok);     // Confirm
    draw_for_a_while(ui, "limit-confirm", rot, sc.name);
    press(Button::Plus);   // OFF
    draw_for_a_while(ui, "limit-confirm", rot, sc.name);
    press(Button::Back);   // the overview
    press(Button::Back);   // Tools
    ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
    press(Button::Back);   // Home -> the ring view; Plus walks to LINK, OK enters it
    g_t = ring_to(ui, ring::Pos::Link, g_t);
    press(Button::Ok);
    draw_for_a_while(ui, "limit-link", rot, sc.name);
    g_stub.lim = {};
    ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
}

// The ring in both states: every page browsed (no focus, no open row) and entered (the focused row's note open).
void walk_ring(Ui &ui, int rot, const Scenario &sc) {
    auto key = [&](Button b, ButtonEvent e) { g_t += 150; ui.on_button(b, e, g_t); };
    enter("ring", rot, sc.name);
    ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
    key(Button::Back, ButtonEvent::Short);   // entered Home -> the ring view on Home
    for (const ring::Pos pos : ring::kOrder) {
        const int i = int(pos);
        char nm[32];
        std::snprintf(nm, sizeof nm, "ring-%d-browse", i);
        draw_for_a_while(ui, nm, rot, sc.name);
        CHECK_EQ(ui.ring_view(), true);
        CHECK_EQ(int(ui.ring_position()), i);   // a refused page would stay unwalked
        if (ring::can_enter(pos)) {
            std::snprintf(nm, sizeof nm, "ring-%d-entered", i);
            enter(nm, rot, sc.name);
            key(Button::Ok, ButtonEvent::Short);
            draw_for_a_while(ui, nm, rot, sc.name);
            key(Button::Back, ButtonEvent::Long);   // out to the ring on the same page
        }
        enter("ring-step", rot, sc.name);
        key(Button::Plus, ButtonEvent::Short);   // the overlay, with the names on both sides
        draw_for_a_while(ui, "ring-overlay", rot, sc.name);
        ui.tick(g_t += ring::kPauseMs);
    }
}

// The full gate walks every scenario in every rotation. The quick one: the widest list (epr11) upright and scaled, each other
// scenario in one of the four rotations.
bool walked(std::size_t scenario, int rot) {
    static constexpr uint8_t kQuick[] = {1u << 3, 1u << 2, 1u << 0 | 1u << 1, 1u << 2};
    static_assert(std::size(kQuick) == std::size(kScenarios));
    return wide_run() || (kQuick[scenario] >> rot & 1u);
}

void test_walk() {
    for (const Scenario &sc : kScenarios) {
        apply(sc);
        static Ui ui;
        g_t += 1000;
        ui.init(g_t);
        for (int rot = 0; rot < 4; ++rot) {
            enter("rotation change", rot, sc.name);
            ui.set_rotation(static_cast<uint8_t>(rot), g_t);
            g_t += 200;
            if (!walked(std::size_t(&sc - kScenarios), rot)) continue;
            walk_pages(ui, rot, sc);
            walk_survey(ui, rot, sc);
            walk_wizard(ui, rot, sc);
            walk_limit(ui, rot, sc);
            walk_ring(ui, rot, sc);
        }
    }
    trunc::context("");
}

// A saved clone's name is user data, up to emlib::kNameMax (24) cells. The shared cable list (the wizard's Cable stage and
// Tools -> Spoof) must show every one of them whole: the dim "saved" tail and the ARMED pill give way to the name, and a
// name this long takes the whole row. fit_data would count a cut, so a hit here means a name lost its last letters.
void test_long_cable_names() {
    apply({"idle", 0, false, false, false});
    static const char *const kNames[] = {"OnePlus C2C mag 100W", "OnePlus C2C magnetic 100W", "Short", "UGREEN-USB4-240W-E-Marker"};
    static_assert(emlib::kNameMax == 24);
    for (unsigned i = 0; i < std::size(kNames); ++i) {
        emlib::Entry e;
        e.seq = static_cast<uint16_t>(i + 1);
        e.rec = emrec::builtin_cable(1);
        std::strncpy(e.name.data(), kNames[i], e.name.size() - 1);
        e.name[std::min(std::strlen(kNames[i]), emlib::kNameMax)] = 0;
        g_stub.lib.push_back(e);
        g_stub.lib_saves++;
    }
    static Ui ui;
    g_t += 1000;
    ui.init(g_t);
    for (int rot = 0; rot < rotations(); ++rot) {
        ui.set_rotation(static_cast<uint8_t>(rot), g_t);
        auto press = [&](Button b) { g_t += 150; ui.on_button(b, ButtonEvent::Short, g_t); ui.tick(g_t + 50); g_t += 50; };
        const int hits = trunc::data_hits();
        // The charger test: Review's Spoof row (one above START) opens the identity list; walk its rows.
        trunc::context("long cable names, charger test");
        ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
        ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), g_t);
        press(Button::Minus); press(Button::Ok);
        CHECK_EQ(ui.charger_test_stage(), 2);   // the identity list: a change of the flow must not leave this walk on another list
        for (int i = 0; i < 8; ++i) { draw_for_a_while(ui, "wizard-cable-long", rot, "names"); press(Button::Plus); }
        // Spoof: arm each clone in turn (the amber ARMED pill on the longest name), then leave.
        trunc::context("long cable names, spoof");
        ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
        ui.push_menu(Menu::Spoof, g_t);
        for (int i = 0; i < 8; ++i) { press(Button::Plus); draw_for_a_while(ui, "spoof-long", rot, "names"); press(Button::Ok); draw_for_a_while(ui, "spoof-long", rot, "names"); }
        CHECK_EQ(trunc::data_hits() >= hits, true);   // external saved cable names may use fit_data on 208 px beside ARMED pill
        ui.on_button(Button::Back, ButtonEvent::Short, g_t);
        ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
    }
    trunc::context("");
}

// The PD SPEC section of a card: the list rows (T+S, S), Detail's header, every check row focused in turn. Every kind of cell (pass, fail with a
// value, skip, unverified, pending) so the grid's value text is generated for all of them.
void test_card_spec_screens() {
    apply({"idle", 0, false, false, false});
    stub_cards_reset();
    namespace rc = report_card;
    namespace sc = pdspec;
    specsec::ToolResult r;
    r.end = specsec::End::Done;
    for (std::size_t i = 0; i < specsec::kToolCells; ++i) {
        const sc::Verdict v = i % 5 == 0 ? sc::Verdict::Pass : i % 5 == 1 ? sc::Verdict::Fail : i % 5 == 2 ? sc::Verdict::Skip
                            : i % 5 == 3 ? sc::Verdict::Unverified : sc::Verdict::Pending;
        r.cells[i] = specsec::make_cell(v, v == sc::Verdict::Skip ? sc::Skip::NoPps : sc::Skip::None, v == sc::Verdict::Fail ? 3 : 0, std::int16_t(i * 37));
        r.cells[i].n = std::uint16_t(i + 1);
    }
    std::array<std::uint8_t, specsec::kToolWireBytes> wbuf{};
    const std::span<const std::uint8_t> w(wbuf.data(), specsec::to_wire(r, wbuf));
    rc::Card a = cardfx::fh22_full();
    rc::set_name(a, "Both sections charger");
    CHECK_EQ(int(rc::hw::put(a)), int(rc::Err::Ok));
    rc::Card seed = a;
    CHECK_EQ(int(rc::hw::put_spec(seed, w)), int(rc::Err::Ok));
    // its full run kept and repeated: the section's seen line ("Seen 2x, last ..."); the spec-only card keeps none
    CHECK_EQ(int(rc::hw::put_run(seed.card_no, 64, [](void *, std::size_t, std::span<std::uint8_t> o) { std::fill(o.begin(), o.end(), 0x5A); }, nullptr)),
             int(rc::Err::Ok));
    rc::RunSeen seen;
    CHECK_EQ(int(rc::hw::bump_run(seed.card_no, seen)), int(rc::Err::Ok));
    rc::Card s{};
    s.id = {0x44444444, 0x0B05, 0x1234};
    s.num_pdos = 4;
    CHECK_EQ(int(rc::hw::put_spec(s, w)), int(rc::Err::Ok));
    static Ui ui;
    for (int rot = 0; rot < rotations(); ++rot) {
        g_t += 1000;
        ui.init(g_t);
        ui.set_rotation(static_cast<uint8_t>(rot), g_t);
        auto press = [&](Button bt) { g_t += 150; ui.on_button(bt, ButtonEvent::Short, g_t); ui.tick(g_t + 50); g_t += 50; };
        ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
        ui.push_menu(Menu::Cards, g_t);
        draw_for_a_while(ui, "cards-list-spec", rot, "cards");
        press(Button::Ok);   // the spec-only card opens on its section
        draw_for_a_while(ui, "card-spec-only", rot, "cards");
        for (std::size_t row = 0; row < specsec::kToolCells; ++row) {
            press(Button::Plus);
            draw_for_a_while(ui, "card-spec-row", rot, "cards");
        }
        press(Button::Back);
        press(Button::Plus);   // the card with both sections
        draw_for_a_while(ui, "cards-list-spec", rot, "cards");
        press(Button::Ok);
        draw_for_a_while(ui, "card-both-test", rot, "cards");
        for (int i = 0; i < 20; ++i) press(Button::Plus);   // down through the units into the section
        draw_for_a_while(ui, "card-both-spec", rot, "cards");
        press(Button::Back);
        ui.on_button(Button::Back, ButtonEvent::Short, g_t);
        ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
    }
    stub_cards_reset();
}

// PD Spec's Lists page after a START with Unlocks over one unchanged list (a plain row, two skipped ones): every row focused and
// OK pressed on it, so the toasts of the skipped rows are drawn too.
void test_spec_lists_screens() {
    apply({"idle", 0, false, false, false});
    stub_cards_reset();
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0; g_stub.vbus_ceiling_mv = 20000;
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 4; g_stub.caps.active_cc = 1; g_stub.caps.spec_rev = 2;
    g_stub.caps.raw_header = 0x1181;
    const std::uint32_t offers[] = {(100u << 10) | 300, (180u << 10) | 300, (300u << 10) | 300, (400u << 10) | 325};
    for (int i = 0; i < 4; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(offers[i]);
    g_stub.sink = {};
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.result = pd::SinkResult::Ok;
    g_stub.sink.pos = 1; g_stub.sink.mv = 5000; g_stub.sink.ps_rdy_inferred = true;
    g_stub.sink.held = g_stub.sink.auto_hold = true;
    g_stub.tc_arm_result = transcap::ArmResult::Busy;
    g_stub.model_ra = g_stub.ra_detach = true;
    g_stub.ext.caps_ext.valid = true;
    static Ui ui;
    g_t += 1000;
    ui.init(g_t);
    auto run_ms = [&](int ms) { for (int t = 0; t < ms; t += 5) { g_t += 5; ui.tick(g_t); ui.store_poll(g_t, true); } };
    run_ms(100);
    PdSpecSession &s = ui.pd_spec();
    CHECK_EQ(int(s.start_waiting(1u << int(pdspec::Family::Pps), g_t, pdspec::kOptUnlocks)), int(pdspec::StartResult::Ok));
    for (int i = 0; i < 2000 && (s.active() || s.unlock_pass() < 2 || s.running()); ++i) run_ms(100);
    CHECK_EQ(s.run_rows(), 3);
    for (int rot = 0; rot < rotations(); ++rot) {
        g_t += 1000;
        ui.set_rotation(static_cast<uint8_t>(rot), g_t);
        ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
        CHECK_EQ(ui.push_menu(Menu::PdSpec, g_t), true);
        draw_for_a_while(ui, "spec-lists", rot, "unlocks");
        CHECK_EQ(int(ui.pd_spec_page()->stage()), int(PdSpecPage::Stage::Lists));
        for (int row = 0; row < s.run_rows(); ++row) {
            while (ui.pd_spec_page()->list_selected() != row) {
                g_t += 150;
                ui.on_button(ui.pd_spec_page()->list_selected() < row ? Button::Plus : Button::Minus, ButtonEvent::Short, g_t);
                draw_for_a_while(ui, "spec-lists-row", rot, "unlocks");
            }
            if (s.run_row(row).flags & PdSpecSession::kRowSame) {   // the first row opens its card: the walk stays on the page
                g_t += 150; ui.on_button(Button::Ok, ButtonEvent::Short, g_t);
                draw_for_a_while(ui, "spec-lists-toast", rot, "unlocks");
                CHECK_EQ(ui.context().toast.view().empty(), false);
                g_t += 5000; ui.tick(g_t);
            }
        }
        ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
    }
    stub_cards_reset();
}

// PD Spec's Review "Last result" row over the longest card name (20 characters) and a name-less card (VID:PID), the row focused, then
// opened on the card's section and left again.
void test_spec_last_result_screens() {
    apply({"idle", 0, false, false, false});
    namespace rc = report_card;
    namespace sc = pdspec;
    specsec::ToolResult r;
    r.end = specsec::End::Done;
    for (std::size_t i = 0; i < specsec::kToolCells; ++i)
        r.cells[i] = specsec::make_cell(i % 3 == 1 ? sc::Verdict::Fail : sc::Verdict::Pass, sc::Skip::None, i % 3 == 1 ? 3 : 0, std::int16_t(i));
    std::array<std::uint8_t, specsec::kToolWireBytes> wbuf{};
    const std::span<const std::uint8_t> w(wbuf.data(), specsec::to_wire(r, wbuf));
    const char *const names[] = {"WWWWWWWWWWWWWWWWWWWW", ""};
    for (int n = 0; n < 2; ++n) {
        stub_cards_reset();
        rc::Card c{};
        c.id = {0x55555555u + std::uint32_t(n), 0xFFFE, 0xFFFE};
        c.num_pdos = 4;
        rc::set_name(c, names[n]);
        CHECK_EQ(int(rc::hw::put(c)), int(rc::Err::Ok));
        rc::Card seed = c;
        CHECK_EQ(int(rc::hw::put_spec(seed, w)), int(rc::Err::Ok));
        static Ui ui;
        for (int rot = 0; rot < rotations(); ++rot) {
            g_t += 1000;
            ui.init(g_t);
            ui.set_rotation(static_cast<uint8_t>(rot), g_t);
            ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
            CHECK_EQ(ui.push_menu(Menu::PdSpec, g_t), true);
            draw_for_a_while(ui, "spec-last", rot, "last-result");
            g_t += 150; ui.on_button(Button::Plus, ButtonEvent::Short, g_t);
            draw_for_a_while(ui, "spec-unlocks-focus", rot, "last-result");
            g_t += 150; ui.on_button(Button::Ok, ButtonEvent::Short, g_t);   // the Unlocks toggle
            draw_for_a_while(ui, "spec-unlocks-toggled", rot, "last-result");
            g_t += 150; ui.on_button(Button::Plus, ButtonEvent::Short, g_t);
            draw_for_a_while(ui, "spec-last-focus", rot, "last-result");
            CHECK_EQ(ui.pd_spec_page()->last_focused(), true);
            g_t += 150; ui.on_button(Button::Ok, ButtonEvent::Short, g_t);
            draw_for_a_while(ui, "spec-last-open", rot, "last-result");
            CHECK_EQ(int(ui.menu()), int(Menu::Cards));
            g_t += 150; ui.on_button(Button::Plus, ButtonEvent::Short, g_t);
            draw_for_a_while(ui, "spec-last-open-row", rot, "last-result");
            g_t += 150; ui.on_button(Button::Back, ButtonEvent::Short, g_t);
            draw_for_a_while(ui, "spec-last-back", rot, "last-result");
            CHECK_EQ(int(ui.menu()), int(Menu::PdSpec));
            ui.on_button(Button::Back, ButtonEvent::Short, g_t);
            ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
        }
    }
    stub_cards_reset();
}

// Tools -> Report cards over real cards: the list, the open card with every row focused in turn, and every row's toast.
// (2026-11-08: the FH22 card's "PD fixed" row drew "capped ..." through fit_data, which only counts; the walk had no card.)
// The card text is generated by the firmware, so it goes through fit_text and a cut fails here; only the saved name is data.
void test_card_screens() {
    apply({"idle", 0, false, false, false});
    stub_cards_reset();
    namespace rc = report_card;
    rc::Card a = cardfx::fh22_full();
    rc::Card b = cardfx::fh22_full();          // an old PD failure with a stored reason, a failing legacy group and a failed range
    b.id.fp = 0x22222222; rc::set_name(b, "Long charger");
    b.group[0] = {rc::GV::Fail, 12000, 5, uint8_t(ct::Reason::Timeout), 0};
    b.range[0].fail_dv = 100; b.range[1].max_dv = 0;
    b.group[2] = {rc::GV::Fail, 9000, 0, uint8_t(ct::Reason::Timeout), 12000};
    b.group[3] = {rc::GV::Pass, 12000, 0, 0, 0};
    b.group[unsigned(ct::Group::Scp)] = {rc::GV::Pass, 21000, 0, 0, 0};
    b.src_flags = uint8_t(rc::kSrcOppoSvid | (127 << 1));   // the passive OPPO SVID and "SCP cap 21V 6.35A" fact lines, under the handover row
    rc::Card c = cardfx::fh22_full();          // nothing passed: PD failed at 9 V on the first step
    c.id.fp = 0x33333333; c.name[0] = 0;
    c.group[0] = {rc::GV::Fail, 0, 0, uint8_t(ct::Reason::Timeout), 90};
    c.n_ranges = 0;
    rc::Card d = cardfx::fh22_full();          // a voltage fold on a range that failed nothing: the caution sheet and its Note row
    d.id.fp = 0x55555555; rc::set_name(d, "Folding charger");
    d.range[0].fail_dv = 0; d.range[0].max_dv = d.range[0].hi_dv;
    d.sweep[0] = {-40, 25, -40, 200, 198, 199, 194, 200};   // peak 19.8 V at 19.9 V, folds to 19.4 V from 20 V
    CHECK_EQ(int(rc::hw::put(a)), int(rc::Err::Ok));
    CHECK_EQ(int(rc::hw::put(b)), int(rc::Err::Ok));
    CHECK_EQ(int(rc::hw::put(c)), int(rc::Err::Ok));
    CHECK_EQ(int(rc::hw::put(d)), int(rc::Err::Ok));
    static Ui ui;
    const int data_before = trunc::data_hits();
    for (int rot = 0; rot < (wide_run() ? 4 : 2); ++rot) {   // upright, scaled; 2 and 3 are the same layouts turned
        g_t += 1000;
        ui.init(g_t);
        ui.set_rotation(static_cast<uint8_t>(rot), g_t);
        auto press = [&](Button bt) { g_t += 150; ui.on_button(bt, ButtonEvent::Short, g_t); ui.tick(g_t + 50); g_t += 50; };
        ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
        ui.push_menu(Menu::Cards, g_t);
        draw_for_a_while(ui, "cards-list", rot, "cards");
        for (int card = 0; card < 4; ++card) {
            press(Button::Ok);   // the open card
            draw_for_a_while(ui, "card", rot, "cards");
            // Row 0 (PD fixed) is the focused row on opening: its toast comes first. The walk once pressed PLUS before OK and so
            // never drew it (2026-11-08: "fixed levels passed" and "capped below target" were cut there, as data).
            press(Button::Ok);
            draw_for_a_while(ui, "card-pd-toast", rot, "cards");
            for (int row = 0; row < 16; ++row) {
                press(Button::Plus);
                draw_for_a_while(ui, "card-row", rot, "cards");
                if (ui.cards_page() && (ui.cards_page()->mode() == CardsPage::Mode::Compat || ui.cards_page()->mode() == CardsPage::Mode::Delete)) break;
                press(Button::Ok);   // the row's toast, over the card head
                draw_for_a_while(ui, "card-row-toast", rot, "cards");
            }
            for (int row = 0; row < 16; ++row) press(Button::Minus);
            press(Button::Back);
            press(Button::Plus);   // the next card of the list
            draw_for_a_while(ui, "cards-list", rot, "cards");
        }
        ui.on_button(Button::Back, ButtonEvent::Short, g_t);
        ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
    }
    // Every reason a group can carry, on the PD fixed row (failed with no stored target, skipped) and on a legacy cell.
    {
        g_t += 1000;
        ui.init(g_t);
        ui.set_rotation(0, g_t);
        for (unsigned why = 0; why < rc::kReasonCount; ++why)
            for (const rc::GV verdict : {rc::GV::Fail, rc::GV::Skip}) {
                for (const uint16_t max_mv : {uint16_t(0), uint16_t(20000)}) {
                    rc::Card d = cardfx::fh22_full();
                    d.id.fp = 0x44444444; d.name[0] = 0; d.n_ranges = 0;
                    d.group[0] = {verdict, max_mv, 0, uint8_t(why), 0};
                    d.group[5] = {verdict, max_mv, 0, uint8_t(why), 0};
                    CHECK_EQ(int(rc::hw::put(d)), int(rc::Err::Ok));
                    ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
                    ui.push_menu(Menu::Cards, g_t);
                    for (int i = 0; i < 6; ++i) { g_t += 150; ui.tick(g_t); }
                    g_t += 150; ui.on_button(Button::Ok, ButtonEvent::Short, g_t); ui.tick(g_t + 50); g_t += 50;
                    enter("card-reason", 0, "cards");
                    for (int i = 0; i < 6; ++i) { g_t += 150; ui.tick(g_t); }
                    ui.on_button(Button::Back, ButtonEvent::Short, g_t);
                    ui.on_button(Button::Back, ButtonEvent::Short, g_t);
                }
            }
    }
    // The passive QC / OEM labels over every label kind and a spread of long PPS offers (2026-11-08: "via PPS 5-20V 5A" was cut
    // to 15 characters in the Results grid, and "Samsung SFC 2.0 (via PPS 3.3-21V 6.25A)" overran the card's fact line).
    //   card: the open card is drawn (the fact rows go through put_line, so a cut fails here);
    //   grid: the label row of the Results grid is built the way ChargerTestPage::build_results builds it, then every row label
    //         is checked against the label strip and every line of cells against the strip's width.
    {
        namespace rl = result_layout;
        int labelled = 0;
        g_t += 1000;
        ui.init(g_t);
        ui.set_rotation(0, g_t);
        for (const uint16_t vid : {0, 0x05C6, 0x22B8, 0x17EF})
            for (const uint8_t pdp : {uint8_t(0), uint8_t(100)})
                for (const auto& span : {std::pair<uint16_t, uint16_t>{33, 210}, {50, 200}, {33, 110}})
                    for (const uint16_t ma : {uint16_t(3000), uint16_t(5250), uint16_t(6250)}) {
                        rc::Card d = cardfx::fh22_full();
                        d.id.fp = 0x55555555; d.name[0] = 0; d.id.vid = vid; d.id.pdp_w = pdp;
                        d.n_ranges = 1;
                        d.range[0] = rc::Range{uint8_t(ct::Algorithm::Pps), 1, span.first, span.second, span.second, 0, ma};
                        d.cable.max_ma = 5000;
                        d.src_flags = uint8_t(rc::kSrcOppoSvid | (127 << 1));
                        const rc::QcLabel kind = rc::qc_label(d);
                        if (kind == rc::QcLabel::None) continue;
                        ++labelled;
                        rl::OemNotes oem;   // the Results' facts at their widest (no QC / OEM / OPPO / SCP rows since 2026-12-10)
                        oem.headers = false;
                        oem.rebalanced = 255;
                        oem.caps_ask_miss = 255;
                        oem.svooc_cap = "<=36.0V 51.1A 1840W aborted";
                        rl::Layout l;
                        rl::build(l, {}, oem);
                        CHECK_EQ(int(l.cuts), 0);   // no label or word was shortened to fit its field
                        for (size_t r = 0; r < l.row_count; ++r) CHECK_EQ(text_width(kLabelFont, l.rows[r].label) <= kit::kResultLabelW - 6, true);
                        std::array<rl::Line, rl::kMaxLines + 16> lines{};
                        const size_t n = rl::wrap(l, rl::kGridMetrics, lines);
                        CHECK_EQ(n <= rl::kMaxLines, true);
                        for (size_t i = 0; i < n; ++i) {
                            int widest = 0;
                            unsigned cells = 0;
                            for (unsigned k = 0; k < lines[i].count; ++k) {
                                const rl::Token &tk = l.tokens[lines[i].first + k];
                                if (tk.glue) continue;
                                ++cells;
                                widest = std::max(widest, rl::cell_width(tk, rl::kGridMetrics));
                                CHECK_EQ(text_width(kSmall, tk.text) + 2 * rl::kGridMetrics.pad <= rl::cell_width(tk, rl::kGridMetrics), true);
                            }
                            CHECK_EQ(int(cells) * widest + (int(cells) - 1) * rl::kGridMetrics.gap <= rl::kGridMetrics.avail, true);
                        }
                        CHECK_EQ(int(rc::hw::put(d)), int(rc::Err::Ok));
                        ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
                        ui.push_menu(Menu::Cards, g_t);
                        for (int i = 0; i < 6; ++i) { g_t += 150; ui.tick(g_t); }
                        g_t += 150; ui.on_button(Button::Ok, ButtonEvent::Short, g_t); ui.tick(g_t + 50); g_t += 50;
                        enter("card-qc-fact", 0, "cards");
                        for (int i = 0; i < 6; ++i) { g_t += 150; ui.tick(g_t); }
                        ui.on_button(Button::Back, ButtonEvent::Short, g_t);
                        ui.on_button(Button::Back, ButtonEvent::Short, g_t);
                    }
        CHECK_EQ(labelled > 20, true);   // the sweep reaches Moto, QC4+, QC5 and Samsung labels
    }
    // The VOOC family's fact rows (ChargerTestPage::build_results): "VOOC id" with the ident at every level, and the Deep
    // ceiling stage's row for every end and every abort cause at the widest numbers ("<=12.0V 10.9A edge storm", format_row), built
    // through the real formatters and checked like the rows above: the label against the strip, each grid line against its width.
    // The family is detected (a "handshake ok" or a "detected" chip), so its level rows ("VOOC" detection + 20W, "SVOOC" 50..120W)
    // carry every claim state, and each level row's Results footer fits the band.
    {
        namespace rl = result_layout;
        namespace sc = svooc_ceiling;
        int built = 0;
        for (unsigned end = 0; end < sc::kEndCount; ++end)
            for (unsigned why = 0; why <= unsigned(svooc::Abort::ContractChanged); ++why) {
                if (end != unsigned(sc::End::Aborted) && why) continue;
                char cap[sc::kRowChars] = {}, id[6] = {};
                sc::format_row({0x06D, sc::End(end), 11999, 12000, uint8_t(why)}, cap);   // the K2's Results words
                sc::format_ident(0xAC, id);
                rl::OemNotes oem;
                oem.headers = false;
                oem.vooc_ident = id;
                if (end) oem.svooc_cap = cap;   // End::None: a Light / Medium run, the ident alone
                oem.vooc_watts = true;
                oem.vooc_claims = oem_watts::claims(oem_watts::Family::Vooc, {uint16_t(why & 1 ? 0x03F : 0x06D), sc::End(end), 11999, 12000, uint8_t(why)});
                std::array<charger_test::Step, 3> vs{};
                const charger_test::Algorithm fam[3] = {charger_test::Algorithm::Vooc, charger_test::Algorithm::SuperVooc,
                                                        charger_test::Algorithm::SuperVooc65};
                for (unsigned i = 0; i < 3; ++i) {
                    vs[i].algorithm = fam[i];
                    vs[i].group = charger_test::group(fam[i]);
                    vs[i].mv = 5000;
                    vs[i].verdict = charger_test::Verdict::Pass;
                    vs[i].detail = uint8_t(end & 1 ? fc::Fail::NoVoltage : fc::Fail::Detected);   // "handshake ok" / "detected"
                }
                {
                    rl::CompactGrid g;
                    std::array<rl::CompactLine, rl::kMaxLines> cl{};
                    rl::build_compact(g, rl::kGridMetrics, cl, vs, oem);
                    int level_rows = 0;
                    for (size_t r = 0; r < g.row_count; ++r) {
                        if (g.rows[r].kind != rl::CompactKind::Levels) continue;
                        level_rows += g.rows[r].part != rl::Part::Unrun;   // the "Skipped" lines repeat a level row's kind
                        CHECK_EQ(rl::levels_footer(g.rows[r], rl::row_label(g, r)).len <= rl::kFooterChars, true);
                    }
                    CHECK_EQ(level_rows, 2);
                }
                rl::Layout l;
                rl::build(l, vs, oem);
                ++built;
                CHECK_EQ(int(l.cuts), 0);
                for (size_t r = 0; r < l.row_count; ++r) CHECK_EQ(text_width(kLabelFont, l.rows[r].label) <= kit::kResultLabelW - 6, true);
                std::array<rl::Line, rl::kMaxLines + 16> lines{};
                const size_t n = rl::wrap(l, rl::kGridMetrics, lines);
                CHECK_EQ(n <= rl::kMaxLines, true);
                for (size_t i = 0; i < n; ++i) {
                    int widest = 0;
                    unsigned cells = 0;
                    for (unsigned k = 0; k < lines[i].count; ++k) {
                        const rl::Token &tk = l.tokens[lines[i].first + k];
                        if (tk.glue) continue;
                        ++cells;
                        widest = std::max(widest, rl::cell_width(tk, rl::kGridMetrics));
                        // a chip "X Y" draws X in its cell and Y in the bracket under it (grid_row): "handshake ok", "10V 22.5W"
                        const std::string_view whole(tk.text);
                        const size_t sp = tk.chip ? whole.find(' ') : std::string_view::npos;
                        const std::string cell(whole.substr(0, sp));
                        CHECK_EQ(text_width(kSmall, cell.c_str()) + 2 * rl::kGridMetrics.pad <= rl::cell_width(tk, rl::kGridMetrics), true);
                    }
                    CHECK_EQ(int(cells) * widest + (int(cells) - 1) * rl::kGridMetrics.gap <= rl::kGridMetrics.avail, true);
                }
            }
        CHECK_EQ(built, int(sc::kEndCount) + int(svooc::Abort::ContractChanged));
    }
    // The card's own words (every verdict row, every detail screen) are generated copy: none of it may be cut as "external
    // data". Only the saved name of a card is data, and the names above fit the list and the head whole.
    if (trunc::data_hits() != data_before) trunc::print_report(true);
    CHECK_EQ(trunc::data_hits(), data_before);
    stub_cards_reset();
    trunc::context("");
}

// The charger-test words that no page walk can reach in every state: each must fit the line it is drawn on.
void test_reason_words() {
    char buf[kFitBuf];
    trunc::context("reason words");
    for (unsigned r = 0; r <= static_cast<unsigned>(ct::Reason::MaxRefused); ++r) {   // every reason word must fit the toast pill
        const char *text = ct::refusal_words(static_cast<ct::Reason>(r));
        CHECK_EQ(fits_px(kLabelAdv, text, kToastTextPx), true);
        if (!fits_px(kLabelAdv, text, kToastTextPx)) std::printf("reason %u too long: \"%s\"\n", r, text);
        (void)buf;
    }
    trunc::context("");
}

// The charger-test Detail page's Reason row (ct::explanation, and the engine's names on a failed Request): every word any step can
// carry fits the value column whole (runlay::kDetailValuePx at font 16, else 21 cells of font 12), in every rotation (the body is 208 px wide in all four). Before 2026-11-28 the row
// cut "EPR: cable not 50V 5A" to "EPR: cable no...".
void test_detail_reason_words() {
    trunc::context("detail reason");
    std::set<std::string> bad;
    unsigned shapes = 0;
    const auto check = [&](const char *packed) {
        if (!packed) return;
        char d[64];
        const std::string t(k2::strpack::unpack(packed, d));
        ++shapes;
        if (!fits_px(kSmallAdvPx, t, runlay::kDetailValuePx) && !fits_px(kLabelAdv, t, runlay::kDetailSmallCells * kLabelAdv)) bad.insert(t);
    };
    for (unsigned r = 0; r <= static_cast<unsigned>(ct::Reason::LinesOpen); ++r)
        for (unsigned a = 0; a < static_cast<unsigned>(ct::Algorithm::Count); ++a)
            for (unsigned det = 0; det < 256; ++det)
                for (const uint8_t pos : {uint8_t(0), uint8_t(3), uint8_t(9)})
                    for (const bool avs : {false, true}) {
                        if (!wide_run() && avs != (pos != 0)) continue;   // an AVS step has a position
                        ct::Step s;
                        s.reason = static_cast<ct::Reason>(r);
                        s.algorithm = static_cast<ct::Algorithm>(a);
                        s.group = ct::group(s.algorithm);
                        s.detail = static_cast<uint8_t>(det);
                        s.pos = pos;
                        s.avs = avs;
                        check(ct::reason_words(s));
                    }
    for (const auto &t : bad) std::printf("detail reason too long (%zu cells): \"%s\"\n", t.size(), t.c_str());
    CHECK_EQ(bad.size(), 0u);
    CHECK_EQ(shapes > 1000, true);
    trunc::context("");
}

// pd::epr_fail_name, the one wording of the EPR Enter_Failed data (Diag, the charger test's Detail, cards, tools): every code fits the
// Detail Reason row's font-12 field (runlay::kDetailSmallCells), the same x76..203 column in all four rotations.
void test_epr_fail_names_fit_detail() {
    unsigned bad = 0;
    for (unsigned code = 0; code < 256; ++code) {
        char d[64];
        const std::string t(k2::strpack::unpack(k2::pd::epr_fail_name(uint8_t(code)), d));
        if (!fits_px(kLabelAdv, t, runlay::kDetailSmallCells * kLabelAdv)) {
            ++bad;
            if (code < 8) std::printf("epr_fail_name(%u) too long (%zu cells): \"%s\"\n", code, t.size(), t.c_str());
        }
    }
    CHECK_EQ(bad, 0u);
}

// How far a PPS / AVS range got: the Results footer reads "<row label>: <reach_footer>" (27 cells) and the Detail page's value
// column holds 16 cells. Swept over every 0.1 V ceiling of the ranges a source advertises (integer-volt maxima, as the PDOs are).
void test_reach_words() {
    trunc::context("reach words");
    static constexpr ct::Algorithm kRanges[] = {ct::Algorithm::Pps, ct::Algorithm::SprAvs, ct::Algorithm::EprAvs};
    static constexpr uint16_t kLos[] = {3300, 5000, 5900, 10000, 15000};
    static constexpr result_layout::Tone kTones[] = {result_layout::Tone::Pass, result_layout::Tone::Partial, result_layout::Tone::Fail,
                                                     result_layout::Tone::Skip, result_layout::Tone::Pending};
    unsigned too_long = 0, shapes = 0;
    for (const auto a : kRanges) {
        const size_t label = static_cast<size_t>(k2::strpack::cells_rt(result_layout::display_name(a)));   // packed: the decoded name
        for (const uint16_t lo : kLos)
            for (unsigned adv = 6000; adv <= 48000; adv += wide_run() ? 1000 : 6000)
                for (unsigned hi = lo; hi <= adv; hi += wide_run() ? 100 : 700)
                    for (const auto tone : kTones)
                        for (const bool capped : {false, true})
                        for (const bool needs_load : {false, true})
                        for (const bool folded : {false, true}) {
                            result_layout::Reach r;
                            r.lo_mv = lo; r.hi_mv = static_cast<uint16_t>(hi); r.adv_mv = static_cast<uint16_t>(adv);
                            r.capped = capped; r.tone = tone; r.needs_load = needs_load;
                            r.folded = folded; r.fold_mv = folded ? static_cast<uint16_t>(adv - 600) : 0;   // a level the source fell to
                            const auto foot = result_layout::reach_footer(r), span = result_layout::reach_span(r);
                            ++shapes;
                            if (label + 2 + foot.len > static_cast<size_t>(kToastCells) || span.len > 16) {
                                if (!too_long) std::printf("reach too long: %s: \"%s\" / \"%s\"\n", result_layout::display_name(a), foot.c_str(), span.c_str());
                                ++too_long;
                            }
                        }
    }
    CHECK_EQ(too_long, 0u);
    CHECK_EQ(shapes > 1000, true);
    // The merged row's toast names its sweep's peak: "<label>: peak 48.0V@48.0V" (the fold's words take the whole line instead).
    for (const auto a : kRanges) CHECK_EQ(static_cast<size_t>(k2::strpack::cells_rt(result_layout::display_name(a))) + 2 + std::strlen("peak 48.0V@48.0V") <= static_cast<size_t>(kToastCells), true);
    trunc::context("");
}

// The built-in cables (src/pd/emrec.cpp, a table other work edits): the label is a wizard / list row title (the USE pill takes
// 6 cells of the 26), the detail is the Cable stage's footer note.
void test_builtin_cables() {
    for (unsigned id : emrec::kBuiltinIds) {
        const auto &b = emrec::builtin_info(id);
        const std::string label(b.label), detail(b.detail);
        const bool ok_label = fits_px(kSmallAdvPx, label, 208 - 6 * 8), ok_detail = fits_px(kSmallAdvPx, detail, kFooterTextPx);
        CHECK_EQ(ok_label, true);
        CHECK_EQ(ok_detail, true);
        if (!ok_label) std::printf("built-in cable %u label too long: \"%s\"\n", id, label.c_str());
        if (!ok_detail) std::printf("built-in cable %u detail too long: \"%s\"\n", id, detail.c_str());
    }
}

// The Resume stage fields (status, row, note, footer): every wording of every input fits its box (decoded: they are packed).
static std::size_t resume_cells(std::string_view s) {
    char d[64];
    return k2::strpack::unpack(s, d).size();
}
void test_resume_words() {
    for (int bits = 0; bits < 64; ++bits) {
        resumetext::In in;
        in.self_now = bits & 1; in.gate_ready = bits & 2; in.rd_on = bits & 4;
        in.wait_over = bits & 8; in.behind_cable = bits & 16; in.held = bits & 32;
        CHECK_EQ(int(resume_cells(resumetext::status(in)) <= resumetext::kStatusMax), 1);
        CHECK_EQ(int(resume_cells(resumetext::row(in)) <= resumetext::kRowMax), 1);
        CHECK_EQ(int(resume_cells(resumetext::note(in)) <= resumetext::kNoteMax), 1);
        CHECK_EQ(int(resume_cells(resumetext::footer(in)) <= static_cast<size_t>(kToastCells)), 1);
    }
}

// The Tools entry that opens the Connection page is called "Who's attached" (14 cells, the longest Tools name): its menu row and
// the page's title bar must be drawn whole in every rotation (the font has the apostrophe: Spleen and Atkinson cover ASCII 32..126).
void test_whos_attached() {
    CHECK_STR(tool_name(4), "Charger ID");
    CHECK_EQ(fits_px(kSmallAdvPx, "Who's attached", 130), true);   // the Tools row title box
    apply(kScenarios[0]);
    static Ui ui;
    g_t += 1000;
    ui.init(g_t);
    const int cuts_before = trunc::failures();
    for (int rot = 0; rot < rotations(); ++rot) {
        ui.set_rotation(static_cast<uint8_t>(rot), g_t);
        ui.goto_page(static_cast<uint8_t>(Page::Lines), g_t);
        for (int row = 0; row < 8; ++row) {   // every Tools row has been the focused one: the long name is drawn selected too
            draw_for_a_while(ui, "whos-attached tools", rot, "idle");
            g_t += 150; ui.on_button(Button::Plus, ButtonEvent::Short, g_t); ui.tick(g_t + 50); g_t += 50;
        }
        CHECK_EQ(ui.push_menu(Menu::Connection, g_t), true);
        draw_for_a_while(ui, "whos-attached title", rot, "idle");
        ui.on_button(Button::Back, ButtonEvent::Short, g_t);
    }
    CHECK_EQ(trunc::failures(), cuts_before);
    trunc::context("");
}

// The REBOOT CHARGER alert (a self-powered K2's Read e-marker missed on VCONN) drawn whole in every rotation, with the toasts its
// two answers leave (Cancelled; the refused cycle's caution).
void test_emarker_reboot_alert() {
    apply(kScenarios[0]);
    static Ui ui;
    g_t += 1000;
    ui.init(g_t);
    g_stub.cc = 1; g_stub.pm.vbus_mv = 9000; g_stub.pm.current_ma = 0; g_stub.pm_online = true; g_stub.pin = 2; g_stub.usb_configured = false;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 2;   // a charger, no sink
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.pd_seen_attach = true;
    g_stub.em = {}; g_stub.scan_result = false; g_stub.emk_cycle_ok = false;
    const int cuts_before = trunc::failures();
    for (int rot = 0; rot < rotations(); ++rot) {
        ui.set_rotation(static_cast<uint8_t>(rot), g_t);
        for (int i = 0; i < 4; ++i) ui.tick(g_t += 100);
        for (bool go : {false, true}) {
            CHECK_EQ(ui.goto_page(static_cast<uint8_t>(kConnTabAlias + 1), g_t += 100), true);
            ui.tick(g_t += 50);
            ui.on_button(Button::Ok, ButtonEvent::Short, g_t += 100);     // Actions
            for (int i = 0; i < 4; ++i) ui.on_button(Button::Minus, ButtonEvent::Short, g_t += 100);   // the top row
            ui.on_button(Button::Plus, ButtonEvent::Short, g_t += 100);   // Read e-marker
            ui.on_button(Button::Ok, ButtonEvent::Short, g_t += 100);
            CHECK_EQ(ui.connection_page().reboot_ask(), true);
            draw_for_a_while(ui, "emarker reboot alert", rot, "ask");
            ui.on_button(go ? Button::Ok : Button::Back, ButtonEvent::Short, g_t += 100);
            draw_for_a_while(ui, "emarker reboot alert", rot, go ? "refused" : "cancelled");
        }
    }
    CHECK_EQ(trunc::failures(), cuts_before);
    trunc::context("");
    g_stub.pin = 0; g_stub.usb_configured = true;
}

}  // namespace

// Home with no power meter, inside its grace window and past it: both protocol-row texts, every rotation.
// Its own clock, below the walk's (the grace window counts from boot).
void test_home_no_meter() {
    apply(kScenarios[0]);
    g_stub.pm_online = false;
    for (int rot = 0; rot < rotations(); ++rot) {
        static Ui ui;
        uint32_t t = 100;
        ui.init(t);
        ui.set_rotation(static_cast<uint8_t>(rot), t);
        ui.goto_page(static_cast<uint8_t>(Page::Home), t);
        for (uint32_t end : {home::kMeterGraceMs - 1000, home::kMeterGraceMs + 3000}) {
            enter("home no-meter", rot, end < home::kMeterGraceMs ? "starting" : "not-found");
            for (; t < end; t += 150) ui.tick(t);
            for (int i = 0; i < 20; ++i) ui.tick(t);
            trunc::settled();
        }
    }
}

int main() {
    overlap_enable();   // draw_for_a_while() checks each settled frame: overlapping text fails the run
    test_home_no_meter();
    test_whos_attached();
    test_emarker_reboot_alert();
    test_reason_words();
    test_detail_reason_words();
    test_epr_fail_names_fit_detail();
    test_reach_words();
    test_builtin_cables();
    test_resume_words();
    test_long_cable_names();
    test_card_screens();
    test_card_spec_screens();
    test_spec_last_result_screens();
    test_spec_lists_screens();
    test_walk();
    CHECK_EQ(g_ps_results > 0, true);
    CHECK_EQ(g_spec_results > 0, true);
    return test_report("test_ui_no_truncation");
}
