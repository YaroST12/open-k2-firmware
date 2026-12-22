// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_tools.hpp"
#include "k2/ui/rail_title.hpp"
#include "k2/core/round.hpp"
#include "k2/core/strpack.hpp"
#include "k2/pd/pd_emarker_plan.hpp"
#include "k2/ui/text/tools.hpp"

namespace k2 {

const char *tool_hint(int tool) { return text::tools::kHints[tool_built(tool) ? tool : 0]; }

// Each tool owns its predicate (a function of its own) and declares what it is hurt by. Whether the far
// port is occupied is the same fact for all of them (SetupState::inline_mode); what it means differs:
//   Load:   the tool draws or asks for power, so a sink downstream would take what it asks for.
//   Inline: the tool only talks to the cable or the partner, so something downstream hides or hijacks the far end.
//   Nothing: the tool is passive, or measures under the user's own load.
namespace {
using namespace text::tools;

// Trigger (PD offers and FC modes in one list): only a load blocks it; its FC rows work without PD.
Readiness fc_trigger(const SetupState &st, bool) {   // no on-device inline override
    if (st.inline_mode) return {ToolLevel::Blocked, kTagLoad, kLoadAttached};
    return {};
}

Readiness needs_pm(const SetupState &, bool pm_online) {   // reads V and I from the power monitor
    if (!pm_online) return {ToolLevel::Blocked, kTagNoPm, kNoPm};
    return {};
}

// Connection (reads what the engine holds; its active actions carry their own inline confirm), Black Box and PD diagnosis
// (passive reads), Report cards (read-only) and Diag (counters).
Readiness always_ready(const SetupState &, bool) { return {}; }

Readiness spoof(const SetupState &st, bool) {   // refused while a live sink is inline (Auto-CRC is off then)
    if (st.inline_mode) return {ToolLevel::Blocked, kTagLoad, kLiveSink};
    return {};
}

// PD Stress asks the charger for every level it offers: nothing may sit on the output, it reads VBUS and IBUS from the power
// monitor, and it needs a PD source list (the run itself refuses the same three; this only tags the row).
Readiness pd_stress(const SetupState &st, bool pm_online) {
    if (st.inline_mode) return {ToolLevel::Blocked, kTagLoad, kLoadAttached};
    if (!pm_online) return {ToolLevel::Blocked, kTagNoPm, kNoPm};
    SetupState live = st;
    live.held_pd = false;   // the run reads the live list only: held offers do not open it (PD Trigger wakes, Stress does not)
    if (!pd_source_ready(live)) return {ToolLevel::Blocked, kTagNoPd, kNoPd};
    return {};
}

// PD Spec grades the charger's own behaviour with nothing on the output and reads VBUS and IBUS from the power monitor. A cold
// charger is no blocker: its Waiting stage wakes it, so unlike PD Stress there is no PD-source check here.
Readiness pd_spec(const SetupState &st, bool pm_online) {
    if (st.inline_mode) return {ToolLevel::Blocked, kTagLoad, kLoadAttached};
    if (!pm_online) return {ToolLevel::Blocked, kTagNoPm, kNoPm};
    return {};
}

struct ToolRule {
    ToolHurt hurt;
    Readiness (*check)(const SetupState &, bool pm_online);
};

constexpr ToolRule kRules[kToolSlots] = {
    {ToolHurt::Load, fc_trigger},        // 0 Trigger (PD and FC)
    {ToolHurt::Nothing, always_ready},   // 1 retired (PD Trigger, merged into Trigger 2026-12-05): never built
    {ToolHurt::Load, spoof},             // 2 Spoof (shortcut into Cable read's Spoof list)
    {ToolHurt::Nothing, always_ready},   // 3 retired (Cable R, 1.4): never built
    {ToolHurt::Nothing, always_ready},   // 4 Charger ID (reads; Refresh confirms on its own)
    {ToolHurt::Nothing, always_ready},   // 5 Cable read (its read carries the inline confirm)
    {ToolHurt::Nothing, always_ready},   // 6 Device ID (Identify carries the inline confirm)
    {ToolHurt::Nothing, always_ready},   // 7 Black Box
    {ToolHurt::Nothing, always_ready},   // 8 PD diagnosis (passive: reads the Black Box records)
    {ToolHurt::Nothing, always_ready},   // 9 Report cards
    {ToolHurt::Nothing, always_ready},   // 10 Diag
    {ToolHurt::Nothing, always_ready},   // 11 Device twins (the live proof refuses a live sink itself)
    {ToolHurt::Nothing, needs_pm},       // 12 Loop probe (every reading comes from the power monitor; it refuses above 5.5 V itself)
    {ToolHurt::Load, pd_stress},         // 13 PD Stress
    {ToolHurt::Load, pd_spec},           // 14 PD Spec
};

}  // namespace

ToolHurt tool_hurt_by(int tool) {
    return tool_built(tool) ? kRules[tool].hurt : ToolHurt::Nothing;
}

Readiness tool_readiness(int tool, const SetupState &st, bool pm_online) {
    if (!tool_built(tool)) return {};
    return kRules[tool].check(st, pm_online);
}

// ---- the Bench ------------------------------------------------------------------------------------------------------------

namespace bench {
namespace {
using K = ActKind;
constexpr uint8_t pg(Page p) { return static_cast<uint8_t>(p); }

// Tool slots (ui_tools.hpp / text/tools.hpp): 0 Trigger, 1 retired (PD Trigger), 2 Spoof, 3 retired (Cable R), 4 Charger ID, 5 Cable read,
// 6 Device ID, 7 retired (Black Box, 2026-12-12), 8 PD diagnosis, 9 Charger library (the cards), 10 Diag, 11 Sink library (twins), 12 Loop probe, 13 PD Stress, 14 PD Spec.
// Charger, Cable and Device are the place pages (the Connection page in place mode, conn::place_actions): their own reads
// (Charger ID, Cable read, Device ID) are the page itself; these are the tools it adds.
constexpr Act kCharger[] = {
    {text::kTestChg, K::Page, pg(Page::ChargerTest), K2_P("Test PD and FC, no load")},
#if K2_PDSPEC
    {text::kTestSpec, K::Tool, 14, nullptr},
#endif
    {K2_P("Library"), K::Tool, 9, K2_P("Saved charger cards")},
#if K2_PDSTRESS
    {K2_P("PD Stress"), K::Tool, 13, nullptr},
#endif
};
constexpr Act kTools[] = {
    // Charger section (ToolsPage inserts PD Limit right after Trigger)
    {text::kTestChg, K::Page, pg(Page::ChargerTest), K2_P("Test PD and FC, no load")},
    {K2_P("Trigger"), K::Tool, 0, nullptr},
#if K2_PDSPEC
    {text::kTestSpec, K::Tool, 14, nullptr},
#endif
#if K2_PDSTRESS
    {K2_P("PD Stress"), K::Tool, 13, nullptr},
#endif
    // Other section
    {K2_P("Battery"), K::Menu, static_cast<uint8_t>(Menu::Battery), nullptr},
    {K2_P("Bench supply"), K::Menu, static_cast<uint8_t>(Menu::Supply), K2_P("volts and amps, PPS or AVS")},
    {K2_P("Fuse"), K::Menu, static_cast<uint8_t>(Menu::Fuse), K2_P("cuts output over a limit")},
    {K2_P("Charge limit"), K::Menu, static_cast<uint8_t>(Menu::ChargeLimit), K2_P("ends at Wh, Ah, time, tail")},
    {K2_P("Spoof"), K::Tool, 2, nullptr},
    {K2_P("Charger library"), K::Tool, 9, nullptr},   // the libraries side by side
#if K2_TWIN
    {K2_P("Sink library"), K::Tool, 11, nullptr},
#endif
#if K2_LOOPPROBE
    {K2_P("Loop probe"), K::Tool, 12, nullptr},
#endif
};
static_assert(kTools[0].kind == K::Page && kTools[1].kind == K::Tool && kTools[1].arg == 0, "Scan protocols, then Trigger, head the Charger section");
static_assert(kTools[kToolsPdBase].kind == K::Menu && kTools[kToolsPdBase].arg == static_cast<uint8_t>(Menu::Battery), "kToolsPdBase ends right before Battery");
#if K2_LOOPPROBE
constexpr Act kCable[] = {
    {K2_P("Loop probe"), K::Tool, 12, nullptr},
};
#endif
#if K2_TWIN
constexpr Act kDevice[] = {
    {K2_P("Library"), K::Tool, 11, nullptr},
};
#endif
// Battery, Log and K2 are pages of their own (the efficiency recorder, the PD diagnosis, the settings
// with System state and Boot info): they add no Bench tools.
// k2-plain-begin: tests strcmp/print place names
constexpr const char *kPlaceNames[kPlaces] = {"Meter", "Charger", "Cable", "Sink", "Battery", "Log", "K2"};
// k2-plain-end

template <size_t N> constexpr Acts acts(const Act (&a)[N]) { return {a, static_cast<int>(N)}; }

void put_volts(StrBuf<kStatusChars + 1> &s, int32_t mv) {
    if (mv % 1000 == 0) s.put_u32(static_cast<uint32_t>(mv / 1000));
    else s.put_fixed(mv, mv % 100 == 0 ? 1 : 2);
    s.put_char('V');
}
void put_amps(StrBuf<kStatusChars + 1> &s, int32_t ma) {
    if (ma % 1000 == 0) s.put_u32(static_cast<uint32_t>(ma / 1000));
    else s.put_fixed(ma, ma % 100 == 0 ? 1 : 2);
    s.put_char('A');
}
// "1.0.1-6" of "1.0.1-6-e67edd0e[-dirty]": the release and the iteration, the hash stays in Boot info.
std::string_view short_version(const char *v) {
    const std::string_view s = v ? v : "";
    const size_t a = s.find('-');
    if (a == std::string_view::npos) return s;
    const size_t b = s.find('-', a + 1);
    return b == std::string_view::npos ? s : s.substr(0, b);
}
}  // namespace

Acts actions(Place p) {
    switch (place_list(p, K2_LOOPPROBE, K2_TWIN)) {
    case PlaceList::Charger: return acts(kCharger);
#if K2_LOOPPROBE
    case PlaceList::Cable: return acts(kCable);
#endif
#if K2_TWIN
    case PlaceList::Device: return acts(kDevice);
#endif
    default: break;
    }
    return {nullptr, 0};
}

Acts tools() { return acts(kTools); }

static_assert(kPlaces == static_cast<int>(rail::kPlaceCount), "one rail name per place");

const char *place_name(Place p) { return kPlaceNames[static_cast<int>(p) < kPlaces ? static_cast<int>(p) : 0]; }

const char *act_hint(const Act &a) { return a.hint ? a.hint : a.kind == ActKind::Tool ? tool_hint(a.arg) : ""; }

Row row(Place p, const Facts &f) {
    Row r;
    auto &s = r.status;
    switch (p) {
    case Place::Meter:
        r.known = f.vbus;
        if (!f.vbus) { s.put(K2_P("No VBUS")); break; }
        s.put_abs_fixed(f.mw, f.mw >= 99995 ? 1 : 2).put("W  ").put_fixed(f.mv, 2).put("V  ").put_abs_fixed(f.ma, 3).put_char('A');
        break;
    case Place::Charger:
        r.known = f.caps || f.fc;
        if (f.caps) {
            s.put(f.spec_rev >= 2 ? K2_P("PD3.x ") : f.spec_rev == 1 ? K2_P("PD2.0 ") : "PD ");
            s.put_u32(round::mw_to_w(f.max_mw)).put("W, ").put_u32(f.offers).put(f.offers == 1 ? K2_P(" offer") : K2_P(" offers"));
        } else if (f.fc) {
            s.put(f.fc).put(K2_P(" on the lines"));
        } else {
            s.put(K2_P("None on either port"));
        }
        break;
    case Place::Cable:
        r.known = f.cable;
        if (!f.cable) { s.put(K2_P("Not read")); break; }
        s.put_u32(f.cable_a).put("A ").put_u32(f.cable_v).put_char('V');
        if (f.cable_w) s.put(", ").put_u32(f.cable_w).put_char('W');
        break;
    case Place::Device:
        r.known = f.contract;
        if (!f.contract) { s.put(K2_P("None inline")); break; }
        s.put(K2_P("Asks "));
        put_volts(s, f.ctr_mv);
        s.put_char(' ');
        put_amps(s, f.ctr_ma);
        if (f.vbus && f.mw >= 1000) s.put(K2_P(", gets ")).put_u32(round::mw_to_w(static_cast<uint32_t>(f.mw))).put_char('W');
        break;
    case Place::Battery:
        r.known = f.batt;
        s.put(f.batt_status.view().empty() ? std::string_view(K2_P("No run")) : f.batt_status.view());
        break;
    case Place::Log:
        r.known = true;
        s.put(f.diag.view().empty() ? std::string_view(K2_P("No session")) : f.diag.view());
        if (f.captures) s.put(", ").put_u32(f.captures).put(f.captures == 1 ? K2_P(" capture") : K2_P(" captures"));
        break;
    case Place::K2:
        r.known = true;
        s.put(short_version(f.version)).put(f.hid ? K2_P(", HID on") : f.webusb ? K2_P(", WebUSB on") : K2_P(", HID off"));
        break;
    }
    return r;
}

void fact(const Facts &f, StrBuf<28> &out) {
    if (f.caps) out.put(K2_P("Charger on a port, PD"));
    else if (f.fc) out.put(K2_P("Charger on a port, ")).put(f.fc);
    else if (f.vbus) out.put(K2_P("Power on the line"));
    else out.put(K2_P("Nothing attached"));
}

}  // namespace bench

}  // namespace k2
