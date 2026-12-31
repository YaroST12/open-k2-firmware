// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools hub v2, pure logic: which of the tools can do its full job right now, the tag and the
// reason for it, from the same live SetupState the tool's own page reads.
#pragma once
#include <cstdint>
#include "k2/core/build_config.h"
#include "k2/core/strpack.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/ui_pdtrig.hpp"
#include "k2/ui/ui_types.hpp"

namespace k2 {

enum class ToolLevel : uint8_t { Ready, Caution, Blocked };

struct Readiness {
    ToolLevel level = ToolLevel::Ready;
    const char *tag = K2_P("ready");      // the row's tail when not ready, at most 6 characters (text/tools.hpp)
    const char *reason = "";         // footer sentence when not ready, at most 27 characters; empty when ready
};

constexpr int kToolSlots = 15;       // the per-tool tables: Loop probe, PD Stress and PD Spec are the last three slots (each built in by its flag)
constexpr int kToolCount = K2_PDSPEC ? 15 : K2_PDSTRESS ? 14 : K2_LOOPPROBE ? 13 : K2_TWIN ? 12 : 11;   // slots up to the last one built: FC trigger, PD trigger, Spoof, (retired Cable R), Charger ID, Cable read, Device ID, (retired Black Box), PD diagnosis, Report cards, Diag, Device twins, Loop probe, PD Stress, PD Spec (tool_menu maps to Menu)
constexpr int kToolSpoof = 2;        // the Spoof row opens Cable read's Spoof list, not a menu of its own
constexpr int kToolChargerId = 4;    // Charger ID, Cable read, Device ID: the Connection page on one tab each (Tab order)
constexpr int kToolRetiredCableR = 3;   // the passive cable resistance meter, retired in 1.4: the slot stays, never built
constexpr int kToolRetiredPdTrigger = 1;   // merged into Trigger (slot 0) on 2026-12-05: the slot stays, never built
constexpr int kToolRetiredBlackBox = 7;    // the Black Box page, removed 2026-12-12 (captures on the web and k2_remote): never built
constexpr int kToolCableRead = 5;
constexpr int kToolDeviceId = 6;
constexpr int kToolTwin = 11;        // Device twins (opt-in: K2_TWIN)
constexpr int kToolLoopProbe = 12;   // the HID-cable loop probe (needs the power monitor)
constexpr int kToolPdSpec = 14;      // PD Spec: the charger against the PD spec, no load on the port
constexpr int kToolPdStress = 13;    // renegotiation stress: a PD charger, the power monitor, nothing on the output
// A slot whose tool is in this build (Device twins, Loop probe and PD Stress are opt-in: K2_TWIN, K2_LOOPPROBE, K2_PDSTRESS).
constexpr bool tool_built(int t) {
    return t >= 0 && t < kToolSlots && t != kToolRetiredCableR && t != kToolRetiredPdTrigger && t != kToolRetiredBlackBox && (t != kToolTwin || K2_TWIN) && (t != kToolLoopProbe || K2_LOOPPROBE) && (t != kToolPdStress || K2_PDSTRESS) && (t != kToolPdSpec || K2_PDSPEC);
}
constexpr int kToolRows = 12;        // one row per tool (the list scrolls: not all of them fit above the footer at once)

// Port-neutral setup hint under the tool name (at most 24 characters; never says which port).
const char *tool_hint(int tool);

// What the tool is hurt by when the far port is occupied (SetupState::inline_mode). Load: it draws or
// asks for power (the tag is LOAD, blocked). Inline: it only talks to the cable or the partner, so a
// device downstream hides or hijacks the far end (tag INLINE, caution). Nothing: passive or load-tolerant.
enum class ToolHurt : uint8_t { Nothing, Load, Inline };
ToolHurt tool_hurt_by(int tool);

// `pm_online`: the power monitor answers (Loop probe, PD Stress and PD Spec need it).
Readiness tool_readiness(int tool, const SetupState &st, bool pm_online);

// ---- the places: each a list of actions ---------------------------------------------------------------------------------
// The places are the ring's Charger, Cable, Device, Battery, Log and K2 pages (ui_ring.hpp); Meter is Home. Every tool of the
// old hub is one place's action; a place adds the pages that used to sit in the carousel (Test charger, Settings) and the
// lists that hid behind a tool (the Cable library). Battery is the efficiency recorder's page (BatteryPage, k2/ui/ui_battery.hpp).
// Pure: the tables and the row texts.
namespace bench {

enum class Place : uint8_t { Meter, Charger, Cable, Device, Battery, Log, K2 };
inline constexpr int kPlaces = 7;
// A row's second line (font 12, at most kStatusChars) and whether its node is solid (something known) or hollow.
inline constexpr int kStatusChars = 28;

enum class ActKind : uint8_t { Tool, Page, Menu };   // arg: a tool slot (ui_tools), a Page, a Menu
struct Act {
    const char *name;
    ActKind kind;
    uint8_t arg;
    const char *hint;   // the fact line while the row is focused; nullptr = the tool's own (tool_hint)
};
struct Acts { const Act *a; int n; };

Acts actions(Place p);
// Which place's own tool list a place shows, given what the build holds (K2_LOOPPROBE, K2_TWIN): a place whose tools are built
// out shows none, never another place's list.
enum class PlaceList : uint8_t { None, Charger, Cable, Device };
constexpr PlaceList place_list(Place p, bool loopprobe, bool twin) {
    switch (p) {
    case Place::Charger: return PlaceList::Charger;
    case Place::Cable: return loopprobe ? PlaceList::Cable : PlaceList::None;
    case Place::Device: return twin ? PlaceList::Device : PlaceList::None;
    case Place::Battery: case Place::Log: case Place::K2: case Place::Meter: break;
    }
    return PlaceList::None;
}
Acts tools();
inline constexpr int kToolsPdBase = 2 + K2_PDSPEC + K2_PDSTRESS;   // charger entries at the front of tools() (ToolsPage adds PD Limit)
const char *place_name(Place p);
const char *act_hint(const Act &a);

// What a Bench row reads. The Ui fills it from the drivers; the texts below are pure.
struct Facts {
    bool vbus = false;                  // the meter reads a live VBUS
    int32_t mv = 0, ma = 0, mw = 0;
    bool caps = false;                  // PD source capabilities heard
    uint8_t spec_rev = 0;               // their header's revision (2 = PD 3.x)
    uint32_t max_mw = 0;
    uint8_t offers = 0;
    const char *fc = nullptr;           // the passive fast-charge verdict's short name; nullptr when none
    bool cable = false;                 // an e-marker read
    uint8_t cable_a = 0, cable_v = 0;
    uint16_t cable_w = 0;
    bool contract = false;              // a PD contract in force
    int32_t ctr_mv = 0, ctr_ma = 0;
    StrBuf<17> diag;                    // the PD diagnosis word (home::format_diag); empty without a session
    uint8_t captures = 0;               // Black Box captures held
    const char *version = "";           // kFwVersion
    bool hid = false;                   // the HID function enumerates
    bool webusb = false;                // the WebUSB vendor function enumerates (K2_WEBUSB builds)
    bool batt = false;                  // the battery recorder has a run since boot (running or done)
    StrBuf<kStatusChars + 1> batt_status;   // its line (battery::view::bench_status); empty = "No run"
};
struct Row { bool known = false; StrBuf<kStatusChars + 1> status; };
Row row(Place p, const Facts &f);
// The Bench's fact line (at most 27 characters): what is attached.
void fact(const Facts &f, StrBuf<28> &out);

}  // namespace bench

}  // namespace k2
