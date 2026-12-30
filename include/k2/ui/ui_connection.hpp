// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Connection (Tools): one screen for the three parties on the two ports, Source / Cable / Sink, pure logic
// (host-tested in tests/test_ui_connection.cpp). No drawing, no hardware: the page fills Facts from what
// the passive readers already know and these functions decide what to say.
//
// Port-aware empty states use ONLY detection that already exists and never touch a live link:
//   - raguard::classify over the CC levels the ADC already averages (Rp on both lines = a receptacle
//     charger straight on the top port, Rp on one line = a cable in between). It is valid only while the
//     K2 is passive and VBUS is down (a charger waiting for a sink); anything else is Unknown.
//   - the inline-sink detector (pd::Link::inline_mode) and the e-marker data held in the driver.
// Which side the ADC taps is not hardware-proven (docs/hardware/PORTS.md), so the words below name what the
// lines show ("top port", "via cable"), and the Unknown topology gets a generic hint that names no port.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "k2/core/build_config.h"
#include "k2/core/strpack.hpp"
#include "k2/pd/cable_fact.hpp"
#include "k2/pd/cc_crossed.hpp"
#include "k2/pd/pd_probe.hpp"
#include "k2/pd/pd_rdseek.hpp"
#include "k2/pd/pd_survey.hpp"
#include "k2/pd/pd_tabs.hpp"
#include "k2/pd/pd_verdict.hpp"
#include "k2/pd/power_cut.hpp"
#include "k2/pd/ra_guard.hpp"
#include "k2/ui/text/connection.hpp"
#include "k2/ui/ui_labels.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/ui_tools.hpp"

namespace k2::conn {

using Tab = pdtabs::Tab;
using Topology = raguard::Topology;
inline constexpr int kTabs = pdtabs::kTabs;

constexpr const char *tab_name(Tab t) {
    return t == Tab::Source ? K2_P("Source") : t == Tab::Cable ? K2_P("Cable") : "Sink";
}

// What the passive readers say right now.
struct Facts {
    bool inline_sink = false;   // a live sink is attached on the far port (pd::Link::inline_mode)
    bool sink_seen = false;     // a sink's Request / Sink_Capabilities was decoded on CC (roles follow a power-role swap)
    bool charger = false;       // a source is attached or its capabilities were seen
    bool drp_source = false;    // ... and it has a sink side to ask (DRP toggle or PDO1 Dual-Role Power)
    bool cable = false;         // e-marker data is held (read by VCONN or sniffed from the charger's own query)
    // What the last read of a cable that gave no identity says (k2/pd/cable_fact.hpp): a chip is there but silent, no chip,
    // or nothing can be said. Only the empty Cable tab reads it.
    cablefact::Fact cable_fact = cablefact::Fact::NotRead;
    Topology topo = Topology::Unknown;
    raguard::WaitKind wait = raguard::WaitKind::Unknown;   // the one waiting classifier (pd::Link::wait_kind, the Rp trace)
    raguard::CrossKind cross = raguard::CrossKind::None;   // crossed CC through the K2 (pd::Link::cc_cross)
    // The idle "source asleep" evidence (pattern slow-rp-wake): the open (no-Rd) reading of the line that reads the
    // standby signature (fusb302::open_cc_mv, -1 = none), VBUS now (-1 = no monitor) and the Wake sleeping port
    // setting. The page fills them from the passive readers; nothing here drives CC.
    std::int32_t open_cc_mv = -1;
    std::int32_t vbus_mv = -1;
    bool wake_port_off = true;
    bool idle_rd_held = false;   // that setting's idle Rd hold is on a line now (fusb302::idle_wake_line)
    bool detached = false;       // `pd detach` holds the port open (fusb302::cmd_detached)
};

// The idle "source asleep" verdict: an open CC line reading the standby signature (pd::standby_signature: >= 2.8 V
// and < 3.15 V, steady - RdSeek notes only a settled pair) with VBUS dark, no charger and no sink inline, and the
// Wake sleeping port off (no idle Rd hold is running). The sleeping source is there but answers only to an Rd:
// START or Refresh wakes it.
constexpr bool source_asleep(const Facts &f) {
    return !f.charger && !f.inline_sink && f.vbus_mv >= 0 && f.vbus_mv < raguard::kVbusAttachedMv &&
           pd::standby_signature(f.open_cc_mv) && f.wake_port_off;
}

// Pure 600 ms debounced port-sense classifier: prevents rapid flickering across idle states
// (NoCharger / ChargerWaiting / DualRolePort / SourceAsleep / LineInUse / Crossed / FlipHint).
// First sample commits immediately; real charger attach (Attached) commits immediately.
enum class PortSense : std::uint8_t {
    NoCharger,
    ChargerWaiting,
    DualRolePort,
    SourceAsleep,
    LineInUse,
    Crossed,
    FlipHint,
    Attached,
};

constexpr PortSense classify_port_sense(const Facts &f) {
    if (f.charger) return PortSense::Attached;
    if (f.inline_sink) return PortSense::LineInUse;
    if (f.cross == raguard::CrossKind::Crossed) return PortSense::Crossed;
    if (f.cross == raguard::CrossKind::Hint) return PortSense::FlipHint;
    if (source_asleep(f)) return PortSense::SourceAsleep;
    if (f.wait == raguard::WaitKind::ChargerWaiting) return PortSense::ChargerWaiting;
    if (f.wait == raguard::WaitKind::DualRolePort) return PortSense::DualRolePort;
    return PortSense::NoCharger;
}

struct DebouncedSense {
    static constexpr std::uint32_t kHoldMs = 600;
    PortSense state = PortSense::NoCharger;
    PortSense cand = PortSense::NoCharger;
    std::uint32_t since = 0;
    bool primed = false;

    void reset() { *this = {}; }

    PortSense commit(PortSense raw, std::uint32_t now_ms) {
        if (!primed || raw == PortSense::Attached) {
            primed = true;
            state = cand = raw;
            since = now_ms;
            return state;
        }
        if (raw != cand) {
            cand = raw;
            since = now_ms;
        }
        if (cand != state && static_cast<std::uint32_t>(now_ms - since) >= kHoldMs) {
            state = cand;
        }
        return state;
    }
};

// "Try to wake anything connected" (the Charger overview's auto wake): a dark port (VBUS < kVbusAttachedMv, a monitor present)
// with no source seen, no inline or decoded sink, no crossed / flipped lines and no idle Rd hold on a line. A waiting Rp is
// woken automatically; a dual-role port (phone/laptop/power bank toggling Rp) is NOT auto-woken so phones aren't forced into
// OTG reverse-charging (explicit Charger -> Reset & re-read wakes it). It carries no CC-level test on purpose: a bank that
// idles dark (CC1 ~0, CC2 1.55 V) reads like the empty port's own bias net (CC2 1.64-1.71 V), so only the wake itself tells
// them apart. The standby signature is one case of it.
constexpr bool wake_candidate(const Facts &f) {
    // Wake sleeping port on: its idle hold owns a standby line, also in the hold's 600 ms re-read gap (line 0 there).
    if (f.detached || f.sink_seen || (!f.wake_port_off && (f.idle_rd_held || f.open_cc_mv >= 0))) return false;
    if (f.vbus_mv < 0 || f.vbus_mv >= raguard::kVbusAttachedMv) return false;
    const PortSense ps = classify_port_sense(f);
    return ps == PortSense::NoCharger || ps == PortSense::SourceAsleep || ps == PortSense::ChargerWaiting;
}

// Wakes a dark port once per page open of the Charger overview (the same Rd wake + survey as Refresh), and once more per port
// change: an attach edge (the port looked empty, then a waiting Rp, a dual-role toggle, the standby signature or a lit rail) seen
// outside the K2's own wake. `own` (our Rd, the re-read's attach and linger, the line trial) and kSettleMs after it, or after a
// try, only move the baseline: the release of a woken bank is no replug. A dark attach on the bias net is no evidence either way.
// kMaxTries per page open bounds a port that flips between empty and toggling by itself. A manual Refresh spends the try (spend()).
class AutoWake {
public:
    static constexpr std::uint32_t kSettleMs = 3000;
    static constexpr std::uint8_t kMaxTries = 3;

    void sense(PortSense stable, bool lit, bool own, std::uint32_t now_ms) {
        if (own) quiet_from(now_ms);
        bool present = present_;
        if (stable == PortSense::NoCharger) present = false;
        else if (stable == PortSense::ChargerWaiting || stable == PortSense::DualRolePort || stable == PortSense::SourceAsleep ||
                 (stable == PortSense::Attached && lit)) present = true;
        const bool settling = own_seen_ && static_cast<std::uint32_t>(now_ms - own_at_) < kSettleMs;
        if (primed_ && !settling && present && !present_) armed_ = true;
        primed_ = true;
        present_ = present;
    }
    bool step(bool asleep, bool page_open, bool blocked, std::uint32_t now_ms) {
        if (!asleep || !armed_ || !page_open || blocked || tries_ >= kMaxTries) return false;
        tries_++;
        spend(now_ms);
        return true;
    }
    void spend(std::uint32_t now_ms) { armed_ = false; quiet_from(now_ms); }
    void rearm() { armed_ = true; }   // the line trial let a new attach go dark: the replug is the page's to wake
    void reset() { *this = {}; }

private:
    void quiet_from(std::uint32_t now_ms) { own_seen_ = true; own_at_ = now_ms; }
    bool armed_ = true, primed_ = false, present_ = false, own_seen_ = false;
    std::uint8_t tries_ = 0;
    std::uint32_t own_at_ = 0;
};

// Projects a debounced idle PortSense back onto Facts when raw port sense has not held long enough.
constexpr void apply_port_sense(Facts &f, PortSense stable) {
    if (classify_port_sense(f) == stable || stable == PortSense::Attached) return;
    f.charger = false;
    f.inline_sink = (stable == PortSense::LineInUse);
    f.cross = stable == PortSense::Crossed ? raguard::CrossKind::Crossed
            : stable == PortSense::FlipHint ? raguard::CrossKind::Hint
                                            : raguard::CrossKind::None;
    if (stable == PortSense::ChargerWaiting) f.wait = raguard::WaitKind::ChargerWaiting;
    else if (stable == PortSense::DualRolePort) f.wait = raguard::WaitKind::DualRolePort;
    else if (f.wait == raguard::WaitKind::ChargerWaiting || f.wait == raguard::WaitKind::DualRolePort)
        f.wait = raguard::WaitKind::Unknown;
    if (stable == PortSense::SourceAsleep) {
        if (!pd::standby_signature(f.open_cc_mv)) f.open_cc_mv = 2950;
        if (f.vbus_mv < 0 || f.vbus_mv >= raguard::kVbusAttachedMv) f.vbus_mv = 0;
        f.wake_port_off = true;
    } else if (pd::standby_signature(f.open_cc_mv)) {
        f.open_cc_mv = -1;
    }
}

namespace tx = text::conn;   // the page copy (include/k2/ui/text/connection.hpp)

// The tab to open on: Sink when a device is inline or was seen on CC, else Source when a charger is seen,
// else Cable when a cable is present, else Source (empty).
constexpr Tab default_tab(const Facts &f) {
    if (f.inline_sink || f.sink_seen) return Tab::Sink;
    if (f.charger) return Tab::Source;
    if (f.cable) return Tab::Cable;
    return Tab::Source;
}

constexpr bool tab_empty(Tab t, const Facts &f) {
    return t == Tab::Source ? !f.charger : t == Tab::Cable ? !f.cable : !(f.inline_sink || f.sink_seen);
}

// "top port" / "via cable" when the lines say so, "" otherwise (status bar).
constexpr const char *topology_word(Topology t) {
    return t == Topology::DirectReceptacle ? K2_P("top port") : t == Topology::CableSingleCc ? K2_P("via cable") : "";
}

// Empty state of a tab: the verdict band's word and the one line under it (text::conn, width-checked there).
struct Empty { const char *title; const char *hint; };

// The two ports share one CC network and one rail (docs/hardware/PORTS.md), so no text names one port as the device's.
// A K2 that is possibly inline (a live line it did not make: VBUS or a sink's Rd on the far side, no contract of its own)
// never says "no device" or "no charger": something is on the line, the K2 just cannot see it talk.
constexpr Empty empty_state(Tab t, const Facts &f) {
    const bool direct = f.topo == Topology::DirectReceptacle, via_cable = f.topo == Topology::CableSingleCc;
    switch (t) {
    case Tab::Source:
        if (f.detached) return {tx::kDetached, tx::kCableResetL};   // the K2's own doing: it outranks every guess from the lines
        if (f.inline_sink) return {tx::kLineInUse, tx::kLineInUseL};
        // Crossed CC (pd::Link::cc_cross): the two cables' CC wires land on different K2 lines, so neither far end finds a
        // partner. It outranks the waiting words, which would read the loaded Rp as a charger and the toggle as a phone.
        if (f.cross == raguard::CrossKind::Crossed) return {tx::kCrossed, tx::kCrossedL};
        if (f.cross == raguard::CrossKind::Hint) return {tx::kFlip, tx::kFlipL};
        // A sleeping source (pattern slow-rp-wake): an open line in the standby-signature window with VBUS dark
        // and no idle Rd hold. It outranks the waiting words: the standby pull-up also reads as an Rp to the
        // trace, but it never answers - only an Rd (START or Refresh) wakes it.
        if (source_asleep(f)) return {tx::kAsleep, tx::kAsleepL};
        // The one waiting classifier (f.wait, the Rp trace): a steady Rp = a charger waiting for a sink; a toggling
        // Rp = a dual-role port (a phone alone) looking for a partner, not a charger.
        if (f.wait == raguard::WaitKind::ChargerWaiting) return {tx::kWaiting, tx::kWaitingL};
        if (f.wait == raguard::WaitKind::DualRolePort) return {tx::kDualRole, tx::kDualRoleL};
        return {tx::kNoCharger, tx::kNoChargerL};
    case Tab::Sink:
        if (f.inline_sink) return {tx::kDevInUse, tx::kDevInUseL};
        // A phone alone, or a dual-role charger: the port has a sink side, "Ask device" reads it (the Link slice's words).
        if (f.wait == raguard::WaitKind::DualRolePort || f.drp_source) return {tx::kDualRole, tx::kDualRoleSinkHint};
        if (direct) return {tx::kNoDevice, tx::kNoDevDirectL};
        if (via_cable) return {tx::kNoDevice, tx::kNoDevViaL};
        return {tx::kNoDevice, tx::kNoDevL};
    case Tab::Cable:
        if (f.inline_sink) return {tx::kCableNotRead, tx::kReplugToRead};   // a Hard Reset is not proven to make chargers re-ask SOP'
        if (f.cable_fact == cablefact::Fact::VconnOcp) return {tx::kCableNotRead, tx::kVconnOcpL};   // the read was cut, the line says why
        if (f.cable_fact == cablefact::Fact::ChipHot) return {tx::kCableNotRead, tx::kChipHotL};
        // A silent chip is not "no e-marker": its pull-down is on the cable, it only did not answer alone (it answers once a
        // source powers it). No pull-down at all means no chip. Both come from the Ra probe of an alone read (pull_down()).
        // The fact outlives the alone read: with VBUS up now, the attached read is the action, not "use a charger".
        if (f.cable_fact == cablefact::Fact::ChipSilent)
            return {tx::kChipSilent, f.vbus_mv >= raguard::kVbusAttachedMv ? tx::kCableNoneL : via_cable ? tx::kCableResetL : tx::kChipSilentL};
        if (f.cable_fact == cablefact::Fact::NoChip)
            return {tx::kNoChip, tx::kNoChipL};
        if (direct) return {tx::kNoCable, tx::kNoCableL};
        return {tx::kNoCableRead, tx::kNoCableReadL};   // a charger waiting on the cable too: the VCONN read runs with it in
    }
    return {"", ""};
}

// Greedy word wrap into at most lines.size() lines of `width` characters; a word longer than the width is
// cut. Returns the number of lines used.
template <std::size_t N>
int wrap(std::string_view text, std::size_t width, std::array<std::string_view, N> &lines) {
    K2_EXPECT_PLAIN(text);
    int n = 0;
    std::size_t pos = 0;
    while (pos < text.size() && n < int(N)) {
        while (pos < text.size() && text[pos] == ' ') pos++;
        if (pos >= text.size()) break;
        std::size_t end = pos;
        std::size_t last_space = std::string_view::npos;
        while (end < text.size() && end - pos < width) {
            if (text[end] == ' ') last_space = end;
            end++;
        }
        if (end < text.size() && text[end] != ' ' && last_space != std::string_view::npos) end = last_space;
        std::size_t stop = end;
        while (stop > pos && text[stop - 1] == ' ') stop--;
        lines[std::size_t(n++)] = text.substr(pos, stop - pos);
        pos = end;
    }
    return n;
}

// ---- survey (what Refresh reads, ui side) ------------------------------------------------------------
// The survey fields a tab shows: the Source tab everything the wire answers, the Cable tab the cable, the Sink tab none (its side
// is passive; Identify is refused inline and shows the sniffed identity instead).
constexpr bool tab_shows(Tab t, pd::SvField f) {
    return t == Tab::Source ? f != pd::SvField::Cable : t == Tab::Cable ? f == pd::SvField::Cable : false;
}

// True while a field the tab shows has not been asked yet (the status bar then says how to ask).
inline bool tab_unasked(Tab t, const pd::Survey &s) {
    for (unsigned i = 0; i < pd::kSvFields; i++) {
        const pd::SvField f = pd::SvField(i);
        if (tab_shows(t, f) && s.entry(f).state == pd::SvState::NotAsked) return true;
    }
    return false;
}

// One word for a field that has no value: why the row is empty (<= 19 cells, the value column). Got has no word.
constexpr const char *sv_word(const pd::SvEntry &e) {
    switch (e.state) {
    case pd::SvState::NotAsked: return K2_P("not asked");
    case pd::SvState::Pending: return K2_P("asking...");
    case pd::SvState::Got: return "";
    case pd::SvState::NotSupported: return K2_P("not supported");
    case pd::SvState::NoAnswer: return K2_P("no answer");
    case pd::SvState::Blocked:
        switch (e.why) {
        case pd::SvWhy::Inline: return K2_P("inline: blocked");
        case pd::SvWhy::ChargerTest: return K2_P("protocol scan");
        case pd::SvWhy::XiaomiChain: return K2_P("Xiaomi chain");
        case pd::SvWhy::Pd20: return K2_P("not in PD 2.0");
        case pd::SvWhy::NoEpr: return K2_P("no EPR bit");
        case pd::SvWhy::NoSvids: return K2_P("no SVIDs");
        case pd::SvWhy::None: break;
        }
        return K2_P("blocked");
    }
    return "";
}

// What holds the charger's power down, as the Limit row and the pop-up say it; the cable has its own words.
constexpr const char *limit_word(pd::LimitWhy w) {
    switch (w) {
    case pd::LimitWhy::Hot: return K2_P("hot");
    case pd::LimitWhy::Shared: return K2_P("shared");
    case pd::LimitWhy::Input: return K2_P("low input");
    case pd::LimitWhy::None:
    case pd::LimitWhy::Cable: break;
    }
    return "";
}

// A field of the open tab was never asked: the fact per tab; the Source one names the action that asks (no key name).
constexpr const char *unread_text(Tab t) {
    return t == Tab::Source ? tx::kSourceUnread : t == Tab::Cable ? tx::kCableUnread : tx::kSinkUnread;
}
inline constexpr std::size_t kStatusCells = 27;                            // the footer line (static_asserted against it by the page)

// "Read: 5 got, 2 unsupported": the footer holds 27 cells, "2 not supported" would make the line 28, so the short word. A
// ", 1 no answer" follows only while it still fits.
inline void read_summary(const pd::Survey &s, StrBufBase &out) {
    out.fmt<"Read: %u got">(s.got());
    if (s.refused()) out.fmt<", %u unsupported">(s.refused());
    if (s.silent()) {
        StrBuf<24> t;
        t.fmt<", %u no answer">(s.silent());
        if (out.view().size() + t.view().size() <= kStatusCells) out.put(t.view());
    }
}

// The state of each tab in footer words, lower case (the footer capitalises the first): what an empty tab's footer says
// about the other two.
constexpr const char *source_word(const Facts &f) {
    return f.charger ? K2_P("charger") : f.wait == raguard::WaitKind::ChargerWaiting ? K2_P("charger waiting")
           : f.wait == raguard::WaitKind::DualRolePort ? K2_P("dual-role port") : K2_P("no charger");
}
constexpr const char *cable_word(const Facts &f) {
    return f.cable ? K2_P("cable read") : f.cable_fact == cablefact::Fact::ChipSilent ? K2_P("chip silent")
           : f.cable_fact == cablefact::Fact::NoChip ? K2_P("no e-marker") : K2_P("no cable read");
}
constexpr const char *sink_word(const Facts &f) {
    return f.inline_sink ? K2_P("device inline") : f.sink_seen ? K2_P("sink on CC") : K2_P("no sink");
}

// ---- status bar -------------------------------------------------------------------------------------
struct StatusIn {
    Tab tab = Tab::Source;
    Facts f;
    std::string_view op;        // what the last action says ("Reading cable...", "Live sink: OK again"), "" = none
    bool spoof_armed = false;   // a saved cable is armed for the next charger test or attach
    const pd::Survey *sv = nullptr;   // the Refresh survey (nullptr: none, the old status only)
    std::string_view diag;      // the PD diagnosis verdict of the session (pd::diag::screen::verdict), "" = no PD session
    bool no_pd = false;         // the tab shows the no-PD body: there are no caps to read, so no "not read yet"
};

// The bottom bar: an action message wins; then the spoof note when a charger is already attached (the
// identity is presented at the next attach); then a running survey's progress; then, on the Source tab, the PD diagnosis
// verdict of an open session; then the rest of the survey (the hint while a field of the open tab was never asked, the
// summary after a run); else the state of the shown tab and the topology word.
inline void status_text(const StatusIn &s, StrBufBase &out) {
    out.clear();
    if (!s.op.empty()) { out.put(s.op); return; }
    if (s.spoof_armed && s.f.charger) { out.put(tx::kArmedBar); return; }
    if (s.sv && s.sv->running()) { out.fmt<"%s%u/%u">(tx::kReadingCharger, s.sv->resolved(), s.sv->planned()); return; }
    if (s.tab == Tab::Source && !s.diag.empty()) { out.put(s.diag); return; }
    if (s.sv) {
        if (!s.no_pd && !tab_empty(s.tab, s.f) && tab_unasked(s.tab, *s.sv)) { out.put(unread_text(s.tab)); return; }
        if (s.sv->ran() && s.tab != Tab::Sink && !tab_empty(s.tab, s.f)) { read_summary(*s.sv, out); return; }
    }
    // An empty tab's band already names its own state: the footer never repeats it (user, 2026-11-12) and states what the
    // other two tabs hold instead, the nearer one first ("Charger, no device"), the second only while it fits.
    if (tab_empty(s.tab, s.f)) {
        char da[20], db[20];
        const std::string_view a = strpack::unpack(s.tab == Tab::Source ? sink_word(s.f) : source_word(s.f), da);
        const std::string_view b = strpack::unpack(s.tab == Tab::Cable ? sink_word(s.f) : cable_word(s.f), db);
        out.fmt<"%c%s">(static_cast<char>(a[0] - ('a' - 'A')), a.substr(1));
        if (a.size() + 2 + b.size() <= kStatusCells) out.fmt<", %s">(b);
        return;
    }
    out.put(s.tab == Tab::Source ? K2_R("Charger") : s.tab == Tab::Cable ? K2_R("Cable read") : s.f.inline_sink ? K2_R("Device inline") : K2_R("Sink seen on CC"));
    const char *w = topology_word(s.f.topo);
    if (w[0]) out.fmt<", %s">(w);
}

// ---- action pop-up ----------------------------------------------------------------------------------
// Bench: a place page's tool (bench::actions of the place, `arg` its index there); the page fills its readiness.
// TwinSave: Sink "Save as twin" (K2_TWIN only).
enum class Act : std::uint8_t { Refresh, ShareCaps, ReadCable, SaveCable, SpoofAs, SavedCables, ShareCable, Identify, Details, Bench, ResetLink,
                                ReadEpr,   // Charger, maybe cable-limited: present the EPR identity and re-attach (Ui::present_cable)
                                ProbeLog,  // Charger: PD query summary and per-command replies
#if K2_TWIN
                                TwinSave,
#endif
};
struct Item {
    Act act = Act::Refresh;
    const char *label = "";
    bool enabled = true;
    const char *why = "";       // shown in the status bar when a greyed item is chosen
    int8_t arg = -1;            // Act::Bench: the index into bench::actions(place)
    bool caution = false;       // usable, but the footer names a caution (a Bench tool's readiness)
    const char *tag = "";       // the row's tail word (a Bench tool's readiness tag), "" = none
};
inline constexpr int kMaxItems = 9;

struct ActFacts {
    bool more = false;          // the Source tab shows its second page (Details): the item goes back
    bool inline_sink = false;   // a live sink is inline: active tools that would reach it are refused
    bool reset_inline = false;  // Reset & re-read will take the inline Hard Reset path (includes mid-session links)
    bool attached = false;      // a charger or a device answers on a port
    bool alone = false;         // a device is alone on the K2 (dual-role port, VBUS dark, no caps): active Identify is offered
    bool drp_source = false;    // attached source advertises Dual-Role Power (DRP toggle or PDO1 bit 29)
    bool caps_valid = false;    // Source_Capabilities received
    bool cable_valid = false;   // e-marker data held
    bool pd_none = false;       // the settled verdict is "no PD this attach": a no-PD device cannot be identified
    bool ask_5a = false;        // the cable may be what holds the charger at 3 A (rdintent::link_cable is not Free)
};

// The strip slot of an action (the kOkVerbs word): a single tool's OK names the action it runs; `share` adds the long Share.
constexpr sl::Id act_slot(Act a, bool more, bool share) {
    switch (a) {
    case Act::Refresh: return share ? sl::RefreshShare : sl::Refresh;
    case Act::Details: return more ? (share ? sl::CancelShare : sl::Cancel) : (share ? sl::ViewShare : sl::View);
    case Act::ProbeLog: return share ? sl::ViewShare : sl::View;
    case Act::ShareCaps: case Act::ShareCable: return share ? sl::ShareShare : sl::Share;
    case Act::ReadCable: return share ? sl::ReadShare : sl::Read;
    case Act::SaveCable: return share ? sl::SaveShare : sl::Save;
#if K2_TWIN
    case Act::TwinSave: return share ? sl::SaveShare : sl::Save;
#endif
    case Act::SpoofAs: case Act::SavedCables: case Act::Bench: return share ? sl::OpenShare : sl::Open;
    case Act::Identify: case Act::ReadEpr: return share ? sl::AskShare : sl::Ask;
    case Act::ResetLink: return share ? sl::ResetShare : sl::Reset;
    }
    return share ? sl::ShareLong : sl::None;
}

inline constexpr const char *kWhyLiveSink = K2_P("Live sink. Unplug load");
// The no-PD gate's own refusal word (fits the 24-cell pop-up "why"): the same sentence the tab shows.
inline constexpr const char *kWhyNoPd = K2_P("No PD from this device");

constexpr int actions(Tab t, const ActFacts &a, std::array<Item, kMaxItems> &out) {
    int n = 0;
    switch (t) {
    case Tab::Source:
        out[std::size_t(n++)] = {Act::Refresh, K2_P("Refresh"), true, ""};
        out[std::size_t(n++)] = {Act::Details, a.more ? K2_P("Main page") : K2_P("Details"), a.attached, K2_P("No charger")};
        out[std::size_t(n++)] = {Act::ShareCaps, K2_P("Share (QR)"), a.caps_valid, K2_P("No caps yet")};
        break;
    case Tab::Cable:   // Refresh last: the cable's own items keep their place
        out[std::size_t(n++)] = {Act::ReadCable, K2_P("Read cable"), true, ""};
        out[std::size_t(n++)] = {Act::SaveCable, K2_P("Save cable"), a.cable_valid, K2_P("No cable read")};
        out[std::size_t(n++)] = {Act::SpoofAs, K2_P("Spoof as..."), !a.inline_sink, kWhyLiveSink};
        out[std::size_t(n++)] = {Act::SavedCables, K2_P("Library"), true, ""};
        out[std::size_t(n++)] = {Act::ShareCable, K2_P("Share (QR)"), a.cable_valid, K2_P("No cable read")};
        out[std::size_t(n++)] = {Act::Refresh, K2_P("Refresh"), true, ""};
        break;
    case Tab::Sink: {
        // No PD this attach: a device that never talks PD cannot be identified - refuse with the same
        // words the tab shows. The alone path (a dual-role phone alone) is PD-capable and stays offered.
        const bool seen = a.attached || a.alone;
        const bool id_ok = seen && !(a.pd_none && !a.alone);
        out[std::size_t(n++)] = {Act::Identify, K2_P("Identify"), id_ok, !id_ok && seen ? kWhyNoPd : K2_P("No sink seen")};
        out[std::size_t(n++)] = {Act::Refresh, K2_P("Refresh"), true, ""};
        break;
    }
    }
    return n;
}

// ---- place pages (Fieldbook CONCEPT 8): Charger = Source, Cable = Cable, Device = Sink --------------------------------
constexpr bench::Place place_of(Tab t) {
    return t == Tab::Source ? bench::Place::Charger : t == Tab::Cable ? bench::Place::Cable : bench::Place::Device;
}

// A slice's Actions menu: the pinned top section is "Reset & re-read" (separated from the rest by a 2 px rule), led by "Ask for
// 5A/EPR offers" on a Charger the cable may hold at 3 A; then the slice's own spec/read/tool actions in order. Share is long OK, so it has no row.
inline int place_actions(Tab t, const ActFacts &a, std::array<Item, kMaxItems> &out) {
    int n = 0;
    auto put = [&](const Item &it) { if (n < kMaxItems) out[std::size_t(n++)] = it; };
    const bench::Acts b = bench::actions(place_of(t));
    if (t == Tab::Source && a.ask_5a)   // inline it stays, blocked (no tail: the name takes the row): nothing is sent past a live sink
        put({Act::ReadEpr, K2_P("Ask for 5A/EPR offers"), !a.inline_sink, kWhyLiveSink});
    const bool sink_reset = t != Tab::Sink || a.inline_sink || a.reset_inline;
    if (sink_reset)
        put({Act::ResetLink, tx::kActResetLink, true, "", -1, a.inline_sink || a.reset_inline, "Link"});
    switch (t) {
    case Tab::Source:
        put({Act::Details, tx::kActSpecOffers, true, ""});
        for (int i = 0; i < b.n; i++) put({Act::Bench, b.a[i].name, true, "", static_cast<int8_t>(i)});
        put({Act::ProbeLog, tx::kActChargerLog, true, ""});
        break;
    case Tab::Cable:
        put({Act::ReadCable, tx::kReadEmarker, true, ""});
        for (int i = 0; i < b.n; i++) put({Act::Bench, b.a[i].name, true, "", static_cast<int8_t>(i)});
        put({Act::SaveCable, K2_P("Save cable"), a.cable_valid, K2_P("No cable read"), -1, false, a.cable_valid ? "" : K2_P("no cable")});
        put({Act::SavedCables, K2_P("Library"), true, ""});
        put({Act::SpoofAs, K2_P("Spoof as..."), !a.inline_sink, kWhyLiveSink, -1, false, a.inline_sink ? "load" : ""});
        break;
    case Tab::Sink: {
        const bool seen = a.attached || a.alone || a.drp_source;
        const bool id_ok = seen && !(a.pd_none && !a.alone);
        const Item ask{Act::Identify, K2_P("Ask device"), id_ok, !id_ok && seen ? kWhyNoPd : K2_P("No device seen"), -1, false,
                       id_ok ? "" : seen ? K2_P("no PD") : K2_P("no sink")};
        const Item details{Act::Details, tx::kActSinkDetails, true, ""};
        if (sink_reset) {
            put(details);
            put(ask);
        } else {
            put(ask);   // standalone / DRP Sink: Ask device is primary at row 0 (no Charger Reset & re-read trap)
            put(details);
        }
#if K2_TWIN
        {   // a device behind the K2 or alone on it: a charger alone is no device to save
            const bool dev = a.inline_sink || a.alone;
            const bool ok = dev && !(a.pd_none && !a.alone);
            put({Act::TwinSave, K2_P("Save as twin"), ok, !ok && dev ? kWhyNoPd : K2_P("No sink seen"), -1, false,
                 ok ? "" : dev ? K2_P("no PD") : K2_P("no sink")});
        }
#endif
        for (int i = 0; i < b.n; i++) put({Act::Bench, b.a[i].name, true, "", static_cast<int8_t>(i)});
        break;
    }
    }
    return n;
}

// The note of the focused "Reset & re-read" row: the inline Hard Reset reads the same on every tab; the stand-alone
// reset says what the tab's own data does (Charger: the source caps; Cable: the held read; Sink: the device link).
// ---- the no-PD body (ROADMAP 2026-11-10, Row C) --------------------------------------------------------
// With the settled verdict "no PD" the tab drops its placeholder rows and says so in one short message,
// then keeps only the 2-3 rows that are actually measured. The words fit the 240x240 kit (wrapped at 26
// cells, no truncation in any rotation - tests/test_ui_connection.cpp checks the wrap).
// The band word is tx::kNoPd on both tabs; the line says which case it is.
constexpr const char *no_pd_line(Tab t, pd::PdNoneWhy w) {
    return t == Tab::Sink && w == pd::PdNoneWhy::SinkSilentSourceOffered ? tx::kNoPdUnansweredL : tx::kNoPdNeverL;
}

// ---- protocol line ----------------------------------------------------------------------------------
// A vendor SVID names the vendor PROTOCOL the partner speaks (never the chip): "Xiaomi PD", "OPPO PD".
// nullptr for every other SVID (standard ones, DisplayPort, Thunderbolt and unknown values are not protocols).
constexpr const char *protocol_name(std::uint16_t svid) {
    switch (svid) {
    case 0x2717: return K2_P("Xiaomi PD");
    case 0x22D9: return K2_P("OPPO PD");
    case 0x22B8: return K2_P("Motorola PD");
    case 0x29CF: return K2_P("Richtek DC");
    case 0x12D1: return K2_P("Huawei PD");
    case 0x2D95: return K2_P("Vivo PD");
    case 0x2E87: return K2_P("Injoinic PD");
    case 0x413C: return K2_P("Dell PD");
    case 0x17EF: return K2_P("Lenovo PD");
    case 0x0B05: return K2_P("ASUS PD");
    case 0x05AC: return K2_P("Apple PD");
    case 0x5FC9: return "UFCS";
    default:     return nullptr;
    }
}

// "Xiaomi PD, OPPO PD": the names only, each once, no hex. False (out left empty) when no SVID is a protocol.
template <std::size_t N>
bool protocol_text(std::span<const std::uint16_t> svids, StrBuf<N> &out) {
    out.clear();
    const char *seen[8] = {};
    int n = 0;
    for (const std::uint16_t sv : svids) {
        const char *nm = protocol_name(sv);
        if (!nm || n >= 8) continue;
        bool dup = false;
        for (int i = 0; i < n; i++) dup = dup || seen[i] == nm;
        if (dup) continue;
        seen[n++] = nm;
        if (out.view().size() + (n > 1 ? 2 : 0) + std::string_view(nm).size() > N - 1) break;
        if (n > 1) out.put(", ");
        out.put(nm);
    }
    return !out.view().empty();
}

// The power a vendor protocol's charger named (VdmInfo::rating): Motorola's four characters as sent, OPPO's volts and amps. Left
// empty when it named none.
inline void rating_text(const pd::VdmInfo &v, StrBufBase &out) {
    if (v.rating_svid == 0x22B8) {
        char t[5] = {};
        for (int i = 0; i < 4; i++) {
            const char c = static_cast<char>(v.rating >> (24 - 8 * i));
            t[i] = c >= 0x20 && c <= 0x7E ? c : '?';
        }
        out.put(t);
    } else if (v.rating != 0) {
        const unsigned ma = (v.rating & 0xFF) * 50;
        out.fmt<"%u V %u.%u%u A">(unsigned(v.rating >> 16) / 100, ma / 1000, ma / 100 % 10, ma / 10 % 10);
    }
}

// The ID row's value on the Sink tab: "VID:PID" always; the vendor name only when this session's
// Identify collected the answer (`asked`), and a "sniff " prefix when the identity was only heard
// on the wire - an inline K2 never asks, so the phone's answer to the charger's own Discover
// Identity is shown as sniffed. `val_cells` is the value column's width; the mark and the name are
// kept whole or left out, never cut.
inline void id_value(StrBufBase &out, int val_cells, bool asked, std::uint16_t vid, std::uint16_t pid, const char *vendor) {
    out.clear();
    if (!pd::real_vid(vid)) { out.put(K2_P("none")); return; }   // 0 / FFFF is no identity: never printed
    if (!asked && out.view().size() + 6 + 9 <= static_cast<std::size_t>(val_cells)) out.fmt<"sniff ">();
    out.fmt<"%x4:%x4">(vid, pid);
    if (asked && vendor && pd::vendor_known(vendor) &&
        out.view().size() + 1 + std::string_view(vendor).size() <= static_cast<std::size_t>(val_cells)) {
        out.fmt<" %s">(vendor);
    }
}

}  // namespace k2::conn
