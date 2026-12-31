// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools hub readiness: the tag must agree with the refusal inside each tool.
#include <string>
#include <cstring>
#include "test_util.h"
#include "k2/core/strpack.hpp"
#include "k2/ui/ui_connection.hpp"
#include "k2/ui/ui_tools.hpp"
#include "k2/ui/ui_types.hpp"
namespace k2 { Menu tool_menu(int i); }   // ui_places.cpp (declared in ui_pages.hpp)
#include "k2/ui/text/tools.hpp"

using namespace k2;

static SetupState st(bool attached, bool inl, bool caps, bool vbus = false, int mv = 0) {
    SetupState s;
    s.attached = attached; s.inline_mode = inl; s.caps_valid = caps; s.vbus_known = vbus; s.vbus_mv = mv;
    return s;
}

static void test_every_tool_has_text() {
    for (int t = 0; t < kToolCount; t++) {
        CHECK_EQ(k2::strpack::cells_rt(tool_hint(t)) <= 24, 1);
        for (int mask = 0; mask < 32; mask++) {
            const Readiness r = tool_readiness(t, st(mask & 1, mask & 2, mask & 4, mask & 8, mask & 16 ? 5000 : 0), mask & 8);
            CHECK_EQ(std::strlen(r.tag) <= 6, 1);
            CHECK_EQ(k2::strpack::cells_rt(r.reason) <= 27, 1);
            CHECK_EQ(std::strlen(r.reason) > 0, r.level != ToolLevel::Ready);   // a ready tool's footer is the hub's fact
        }
    }
    // Hints never name a port by position.
    for (int t = 0; t < kToolCount; t++) {
        const std::string h = tool_hint(t);
        CHECK_EQ(h.find("INPUT") == std::string::npos && h.find("OUTPUT") == std::string::npos, 1);
    }
}

// PD Trigger (slot 1) merged into Trigger (slot 0) on 2026-12-05: the slot is never built and reads ready. Trigger blocks on a
// load only (its FC rows work without PD); PD Stress still needs the live list.
static void test_pd_trigger_matches_refusal() {
    CHECK_EQ(tool_built(kToolRetiredPdTrigger), false);
    for (int mask = 0; mask < 8; mask++) {
        const SetupState s = st(mask & 1, mask & 2, mask & 4);
        CHECK_EQ(tool_readiness(kToolRetiredPdTrigger, s, true).level == ToolLevel::Ready, true);
        CHECK_EQ(tool_readiness(0, s, true).level == ToolLevel::Blocked, s.inline_mode);
    }
    SetupState held = st(false, false, false, true, 5000);
    held.held_pd = true;   // after a charger test: 5 V, no contract, the offers held: Trigger wakes the charger itself
    CHECK_STR(tool_readiness(0, held, true).tag, "ready");
    CHECK_STR(tool_readiness(13, held, true).tag, "no PD");   // PD Stress runs on the live list only
}

static void test_fc() {
    CHECK_EQ(tool_readiness(0, st(false, false, false), true).level == ToolLevel::Ready, 1);
    CHECK_EQ(tool_readiness(0, st(true, true, true), true).level == ToolLevel::Blocked, 1);
    CHECK_STR(tool_readiness(0, st(true, true, true), true).reason, "Load attached. Unplug it");
    CHECK_STR(tool_readiness(0, st(true, true, true), true).tag, "load");
}

// Charger ID, Cable read, Device ID, PD diagnosis, Report cards and Diag never block: Connection's own actions carry the inline confirm.
static void test_always_ready_tools() {
    for (int t = 4; t < kToolCount; t++) {
        if (t == 3 || t == kToolLoopProbe || t == kToolPdStress || t == kToolPdSpec) continue;   // the ones that need the power monitor (and PD Stress a charger)
        for (int mask = 0; mask < 32; mask++) {
            const Readiness r = tool_readiness(t, st(mask & 1, mask & 2, mask & 4, mask & 8, mask & 16 ? 5000 : 0), mask & 8);
            CHECK_EQ(int(r.level), int(ToolLevel::Ready));
        }
    }
}

// Slot 3 (Cable R) is retired in 1.4: never built, on no Tools or Cable row, and its old menu id never comes out of it.
static void test_cable_r_retired() {
    CHECK_EQ(tool_built(kToolRetiredCableR), false);
    CHECK_EQ(tool_readiness(kToolRetiredCableR, st(false, false, false), false).level == ToolLevel::Ready, 1);
    CHECK_EQ(tool_menu(kToolRetiredCableR) != Menu::CableR, true);
    const bench::Acts t = bench::tools();
    for (int i = 0; i < t.n; i++) CHECK_EQ(t.a[i].kind == bench::ActKind::Tool && t.a[i].arg == kToolRetiredCableR, false);
    const bench::Acts c = bench::actions(bench::Place::Cable);
    for (int i = 0; i < c.n; i++) CHECK_EQ(c.a[i].kind == bench::ActKind::Tool && c.a[i].arg == kToolRetiredCableR, false);
    // Out-of-range tool numbers fall back to ready, not a crash.
    CHECK_EQ(tool_readiness(kToolCount, st(false, false, false), true).level == ToolLevel::Ready, 1);
}

// The loop probe reads everything through the power monitor: without one it is blocked ("no PM"), with one it is
// ready whatever is on the ports (its own start refuses VBUS above 5.5 V).
static void test_loop_probe_tool() {
    CHECK_STR(tool_hint(kToolLoopProbe), "cable into own HID port");
    for (int mask = 0; mask < 16; mask++) {
        const SetupState s = st(mask & 1, mask & 2, mask & 4, mask & 8, mask & 8 ? 5000 : 0);
        CHECK_EQ(int(tool_readiness(kToolLoopProbe, s, true).level), int(ToolLevel::Ready));
        const Readiness r = tool_readiness(kToolLoopProbe, s, false);
        CHECK_EQ(int(r.level), int(ToolLevel::Blocked));
        CHECK_STR(r.tag, "no PM");
        CHECK_STR(r.reason, "Power meter not found");
    }
}

// PD Stress needs the three things its run refuses without: an empty output, the power monitor and a PD source list.
static void test_pd_stress_tool() {
    CHECK_STR(tool_hint(kToolPdStress), "PD charger, no load");
    CHECK_STR(tool_readiness(kToolPdStress, st(true, false, true), true).tag, "ready");
    CHECK_STR(tool_readiness(kToolPdStress, st(true, true, true), true).tag, "load");
    CHECK_STR(tool_readiness(kToolPdStress, st(true, false, true), false).tag, "no PM");
    const Readiness r = tool_readiness(kToolPdStress, st(false, false, false), true);
    CHECK_EQ(int(r.level), int(ToolLevel::Blocked));
    CHECK_STR(r.tag, "no PD");
}

// PD Spec is the last slot, after PD Stress.
static void test_tool_slots_end() {
    CHECK_EQ(kToolSlots, 15);
    CHECK_EQ(kToolPdSpec, kToolSlots - 1);
    CHECK_EQ(kToolPdStress, kToolSlots - 2);
    CHECK_EQ(tool_built(kToolPdStress), true);   // the host tests build the opt-in tools
    CHECK_EQ(tool_built(kToolPdSpec), true);
    CHECK_EQ(tool_built(kToolSlots), false);
    CHECK_EQ(tool_built(-1), false);
}

// PD Spec needs an empty output and the power monitor; a cold charger is no blocker (its Waiting stage wakes it).
static void test_pd_spec_tool() {
    CHECK_STR(tool_hint(kToolPdSpec), "PD charger, no load");   // the setup it needs (explainer notes went 2026-11-29)
    CHECK_STR(tool_readiness(kToolPdSpec, st(true, false, true), true).tag, "ready");
    CHECK_STR(tool_readiness(kToolPdSpec, st(true, true, true), true).tag, "load");
    CHECK_STR(tool_readiness(kToolPdSpec, st(true, false, true), false).tag, "no PM");
    CHECK_EQ(int(tool_readiness(kToolPdSpec, st(false, false, false), true).level), int(ToolLevel::Ready));
}

static void test_spoof_tool() {
    SetupState st;
    CHECK_EQ(int(tool_readiness(kToolSpoof, st, true).level), int(ToolLevel::Ready));
    st.inline_mode = true;
    CHECK_EQ(int(tool_readiness(kToolSpoof, st, true).level), int(ToolLevel::Blocked));
}

// Each tool owns its predicate and declares what it is hurt by: a tool that draws or asks for power
// (FC trigger, PD trigger, Spoof) is hurt by a load downstream (tag LOAD, blocked); the rest do not care
// (Connection's active actions, Identify and Read cable, carry their own inline confirm). The declaration and
// the live tag must agree.
static void test_hurt_table() {
    const ToolHurt kExpect[kToolCount] = {
        ToolHurt::Load,      // 0 Trigger: a PD contract or a D+/D- handshake, a load would take the new voltage
        ToolHurt::Nothing,   // 1 retired (PD Trigger, merged into Trigger): never built
        ToolHurt::Load,      // 2 Spoof: answers as a cable with Auto-CRC off, a live sink is cut
        ToolHurt::Nothing,   // 3 Cable R: measures under the user's own load
        ToolHurt::Nothing,   // 4 Charger ID: reads, Refresh confirms on its own
        ToolHurt::Nothing,   // 5 Cable read: its read carries the inline confirm
        ToolHurt::Nothing,   // 6 Device ID: Identify carries the inline confirm
        ToolHurt::Nothing,   // 7 retired (Black Box page, 2026-12-12): never built
        ToolHurt::Nothing,   // 8 PD diagnosis: reads the Black Box records
        ToolHurt::Nothing,   // 9 Report cards: read-only
        ToolHurt::Nothing,   // 10 Diag: counters
        ToolHurt::Nothing,   // 11 Device twins: the live proof refuses a live sink itself
        ToolHurt::Nothing,   // 12 Loop probe: its far end is the K2's own HID port; it refuses above 5.5 V itself
        ToolHurt::Load,      // 13 PD Stress: asks the charger for every level, a load would take each one
        ToolHurt::Load,      // 14 PD Spec: steps the charger through its levels, a load would take each one
    };
    for (int t = 0; t < kToolCount; t++) {
        CHECK_EQ(int(tool_hurt_by(t)), int(kExpect[t]));
        // A PD charger on one port, the far port empty vs occupied; power monitor present.
        const Readiness quiet = tool_readiness(t, st(true, false, true, true, 5000), true);
        const Readiness inl = tool_readiness(t, st(true, true, true, true, 5000), true);
        CHECK_EQ(std::strcmp(inl.tag, "load") == 0, kExpect[t] == ToolHurt::Load);
        CHECK_EQ(std::strcmp(inl.tag, "INLINE") == 0, kExpect[t] == ToolHurt::Inline);
        if (kExpect[t] == ToolHurt::Nothing) CHECK_EQ(int(inl.level), int(quiet.level));
        if (kExpect[t] == ToolHurt::Load) CHECK_EQ(int(inl.level), int(ToolLevel::Blocked));
        if (kExpect[t] == ToolHurt::Inline) CHECK_EQ(int(inl.level), int(ToolLevel::Caution));
    }
    CHECK_EQ(int(tool_hurt_by(-1)), int(ToolHurt::Nothing));
    CHECK_EQ(int(tool_hurt_by(kToolCount)), int(ToolHurt::Nothing));
}

// The Bench: every tool of the old hub is exactly one place's action, the Meter has none, every name fits a row. Battery, Log
// and K2 are pages of their own (Battery: the efficiency recorder, no tool of the old hub): the PD diagnosis (tool 8; the Black Box, tool 7, is retired), the settings with System state (tool 10).
static void test_bench_places_cover_every_tool() {
    using namespace bench;
    int seen[kToolSlots] = {};
    for (int p = 0; p < kPlaces; p++) {
        const Acts a = actions(static_cast<Place>(p));
        const Place pl = static_cast<Place>(p);
        if (pl == Place::Meter || pl == Place::Battery || pl == Place::Log || pl == Place::K2 || (pl == Place::Cable && !K2_LOOPPROBE)) { CHECK_EQ(a.n, 0); continue; }   // Cable: Loop probe only since Cable R went
        CHECK_EQ(a.n > 0, true);
        CHECK_EQ(a.n <= 6, true);   // a place's action list fits under its identity without a long scroll
        for (int i = 0; i < a.n; i++) {
            char nb[40], hb[40];   // names and hints are packed
            CHECK_EQ(strpack::unpack(a.a[i].name, nb).size() <= 22, true);   // font 16 from x28 to the chevron
            CHECK_EQ(strpack::unpack(act_hint(a.a[i]), hb).size() <= 27, true);
            if (a.a[i].kind == ActKind::Tool) seen[a.a[i].arg]++;
        }
    }
    // Trigger (0; 1 retired) lives at the top of 7 TOOLS; Spoof, Charger ID, Cable read and Device ID are the place pages
    // themselves (conn::place_actions below); PD diagnosis (8) and System state (10) are Log / K2 rows; 7 (Black Box) is retired.
    for (int t = 0; t < kToolCount; t++) {
        const int want = (t == 0 || t == 1 || t == kToolSpoof || t == kToolRetiredCableR || (t >= kToolChargerId && t <= kToolDeviceId) || t == 7 || t == 8 || t == 10) ? 0
                       : (t == kToolPdSpec && !K2_PDSPEC) ? 0 : 1;
        CHECK_EQ(seen[t], want);
    }
    const Acts tl = tools();
    CHECK_EQ(tl.n >= 6, true);
    CHECK_STR(tl.a[0].name, "Scan protocols");   // the main job first
    CHECK_EQ(tl.a[0].kind == ActKind::Page && tl.a[0].arg == static_cast<uint8_t>(Page::ChargerTest), true);
    CHECK_STR(tl.a[1].name, "Trigger");   // PD offers and FC modes in one tool (2026-12-05)
    CHECK_EQ(tl.a[1].kind == ActKind::Tool && tl.a[1].arg == 0, true);
    CHECK_STR(tl.a[kToolsPdBase].name, "Charger library");   // the libraries head the second section, side by side
    CHECK_EQ(tl.a[kToolsPdBase].arg, 9);
    CHECK_STR(tl.a[kToolsPdBase + 1].name, "Cable library");
    CHECK_EQ(tl.a[kToolsPdBase + 1].kind == ActKind::Menu && tl.a[kToolsPdBase + 1].arg == static_cast<uint8_t>(Menu::Emarker), true);
    if (K2_TWIN) CHECK_STR(tl.a[kToolsPdBase + 2].name, "Sink library");
    const int bat = kToolsPdBase + 2 + K2_TWIN;
    CHECK_STR(tl.a[bat].name, "Battery");
    CHECK_EQ(tl.a[bat].kind == ActKind::Menu && tl.a[bat].arg == static_cast<uint8_t>(Menu::Battery), true);
    CHECK_STR(tl.a[bat + 1].name, "Bench supply");   // the power guard's three pages side by side
    CHECK_STR(tl.a[bat + 2].name, "Fuse");
    CHECK_STR(tl.a[bat + 3].name, "Charge limit");
    CHECK_STR(tl.a[bat + 4].name, "Spoof");   // Resistance (Cable R) went in 1.4
    for (int i = 0; i < tl.n; i++) CHECK_EQ(tl.a[i].kind == ActKind::Tool && tl.a[i].arg == kToolRetiredBlackBox, false);
    for (int i = 0; i < tl.n; i++) CHECK_EQ(tl.a[i].kind == ActKind::Tool && tl.a[i].arg == kToolRetiredPdTrigger, false);
    for (int i = 0; i < tl.n; i++) {
        CHECK_EQ(std::strlen(tl.a[i].name) <= 16, true);
        CHECK_EQ(k2::strpack::cells_rt(act_hint(tl.a[i])) <= 27, true);
    }
    CHECK_EQ(std::strcmp(place_name(Place::Battery), "Battery"), 0);
    CHECK_EQ(std::strcmp(place_name(Place::K2), "K2"), 0);
}

// A place page's rows: index 0 is always Reset & re-read, followed by the slice's spec/read/tool actions.
static std::string place_rows(conn::Tab t, const conn::ActFacts &a) {
    std::array<conn::Item, conn::kMaxItems> it{};
    const int n = conn::place_actions(t, a, it);
    char b[64];
    std::string s = std::string(strpack::unpack(it[0].label, b)) + ":";
    for (int i = 1; i < n; i++) s += std::string(i > 1 ? "," : "") + std::string(strpack::unpack(it[static_cast<size_t>(i)].label, b));
    return s;
}

static void test_place_actions() {
    conn::ActFacts a;
    CHECK_EQ(place_rows(conn::Tab::Source, a) == std::string("Reset & re-read:Spec & offers,Scan protocols") +
                                                      (K2_PDSPEC ? ",Validate PD Spec" : "") + ",Library" +
                                                      (K2_PDSTRESS ? ",PD Stress" : "") + ",Log",
             true);
    CHECK_EQ(place_rows(conn::Tab::Cable, a) == std::string("Reset & re-read:Read e-marker") +
                                                    (K2_LOOPPROBE ? ",Loop probe" : "") + ",Save cable,Library,Spoof as...",
             true);
    CHECK_EQ(place_rows(conn::Tab::Sink, a) == (K2_TWIN ? "Ask device:Sink details,Save as twin,Library" : "Ask device:Sink details"), true);
    std::array<conn::Item, conn::kMaxItems> it{};
    const int n = conn::place_actions(conn::Tab::Cable, a, it);
    const int cb_n = bench::actions(bench::Place::Cable).n;
    const int save_i = 2 + cb_n;
    CHECK_EQ(it[2].act == conn::Act::Bench && it[2].arg == 0, true);  // Resistance: the Cable place's first tool
    CHECK_EQ(it[static_cast<size_t>(save_i)].enabled, false);          // Save cable: no cable read
    CHECK_EQ(it[static_cast<size_t>(save_i + 2)].act == conn::Act::SpoofAs && it[static_cast<size_t>(save_i + 2)].enabled, true);
    CHECK_EQ(n, save_i + 3);
    a.inline_sink = true;
    conn::place_actions(conn::Tab::Cable, a, it);
    CHECK_EQ(it[static_cast<size_t>(save_i + 2)].enabled, false);
    CHECK_EQ(std::strcmp(it[static_cast<size_t>(save_i + 2)].tag, "load"), 0);
    a.inline_sink = false;
    a.attached = true;
    conn::place_actions(conn::Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, true);                                    // Ask device: a device to ask (row 0 standalone)
    a.pd_none = true;
    conn::place_actions(conn::Tab::Sink, a, it);
    CHECK_EQ(it[0].enabled, false);
    CHECK_EQ(std::strcmp(it[0].why, conn::kWhyNoPd), 0);
}

// The shipping build has no Loop probe (K2_LOOPPROBE=0): the Cable place then shows no tools of its own, never the Device
// place's Library (the Sink library), which it used to fall through to (user walk 2026-12-05: "Cable library goes to Sink library").
static void test_place_list_never_borrows() {
    using bench::Place, bench::PlaceList, bench::place_list;
    CHECK_EQ(place_list(Place::Cable, false, true) == PlaceList::None, true);
    CHECK_EQ(place_list(Place::Cable, true, true) == PlaceList::Cable, true);
    CHECK_EQ(place_list(Place::Cable, false, false) == PlaceList::None, true);
    CHECK_EQ(place_list(Place::Device, false, true) == PlaceList::Device, true);
    CHECK_EQ(place_list(Place::Device, true, false) == PlaceList::None, true);
    CHECK_EQ(place_list(Place::Charger, false, false) == PlaceList::Charger, true);
    for (const Place p : {Place::Meter, Place::Battery, Place::Log, Place::K2}) CHECK_EQ(place_list(p, true, true) == PlaceList::None, true);
}

static std::string brow(bench::Place p, const bench::Facts &f) {
    const bench::Row r = bench::row(p, f);
    return std::string(r.status.view());
}

static void test_bench_rows() {
    using namespace bench;
    Facts f;
    f.version = "1.0.1-6-e67edd0e-dirty";
    CHECK_EQ(brow(Place::Meter, f) == "No VBUS", true);
    CHECK_EQ(row(Place::Meter, f).known, false);
    CHECK_EQ(brow(Place::Charger, f) == "None on either port", true);
    CHECK_EQ(brow(Place::Cable, f) == "Not read", true);
    CHECK_EQ(brow(Place::Device, f) == "None inline", true);
    CHECK_EQ(brow(Place::Battery, f) == "No run", true);
    CHECK_EQ(row(Place::Battery, f).known, false);
    CHECK_EQ(brow(Place::Log, f) == "No session", true);
    f.captures = 3;
    CHECK_EQ(brow(Place::Log, f) == "No session, 3 captures", true);
    f.captures = 0;
    CHECK_EQ(brow(Place::K2, f) == "1.0.1-6, HID off", true);
    StrBuf<28> fl;
    fact(f, fl);
    CHECK_EQ(std::string(fl.view()) == "Nothing attached", true);

    f.vbus = true; f.mv = 20040; f.ma = 1834; f.mw = 36753;
    f.caps = true; f.spec_rev = 2; f.max_mw = 100000; f.offers = 7;
    f.cable = true; f.cable_a = 5; f.cable_v = 20; f.cable_w = 100;
    f.contract = true; f.ctr_mv = 20000; f.ctr_ma = 3000;
    f.diag.put("Healthy"); f.captures = 1; f.hid = true;
    f.batt = true; f.batt_status.put("Round trip 80.0%");
    CHECK_EQ(brow(Place::Battery, f) == "Round trip 80.0%", true);
    CHECK_EQ(brow(Place::Meter, f) == "36.75W  20.04V  1.834A", true);
    CHECK_EQ(brow(Place::Charger, f) == "PD3.x 100W, 7 offers", true);
    CHECK_EQ(brow(Place::Cable, f) == "5A 20V, 100W", true);
    CHECK_EQ(brow(Place::Device, f) == "Asks 20V 3A, gets 37W", true);
    CHECK_EQ(brow(Place::Log, f) == "Healthy, 1 capture", true);
    CHECK_EQ(brow(Place::K2, f) == "1.0.1-6, HID on", true);
    f.hid = false; f.webusb = true;
    CHECK_EQ(brow(Place::K2, f) == "1.0.1-6, WebUSB on", true);
    f.hid = true; f.webusb = false;
    f.ctr_mv = 9000; f.ctr_ma = 2220;
    CHECK_EQ(brow(Place::Device, f) == "Asks 9V 2.22A, gets 37W", true);
    for (int p = 0; p < kPlaces; p++) CHECK_EQ(row(static_cast<Place>(p), f).known, true);
    fl.clear();
    fact(f, fl);
    CHECK_EQ(std::string(fl.view()) == "Charger on a port, PD", true);
    f.caps = false; f.fc = "QC3";
    CHECK_EQ(brow(Place::Charger, f) == "QC3 on the lines", true);
}

int main() {
    test_bench_places_cover_every_tool();
    test_place_actions();
    test_place_list_never_borrows();
    test_bench_rows();
    test_hurt_table();
    test_every_tool_has_text();
    test_pd_trigger_matches_refusal();
    test_fc();
    test_always_ready_tools();
    test_cable_r_retired();
    test_spoof_tool();
    test_loop_probe_tool();
    test_pd_stress_tool();
    test_pd_spec_tool();
    test_tool_slots_end();
    return test_report("test_ui_tools");
}
