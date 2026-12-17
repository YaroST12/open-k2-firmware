// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Top-plug e-marker spoof: the Ra mode (pure rules, host-tested in tests/test_emk_ra.cpp; the pin and register work
// is in src/drivers/fusb302.cpp, fusb302::ra_set).
//
// Measured on hardware (2026-11-06, `debug cc-probe` sweeps): with a charger waiting (Rp on both CC pins) and the K2
// passive, driving PC13 high pulls the CC1 net to ~322 mV, the same level a real e-marked cable's Ra gives. So PC13 is
// an Ra on CC1 (~1 kohm to ground), not a VCONN supply switch. The mode holds PC13 high and presents Rd on CC2 alone:
// the source sees a sink plus a powered cable, supplies VCONN on its Ra-side pin and sends SOP' Discover Identity on
// the CC2 line, which the FUSB302 (ENSOP1 on, spoof armed) answers. The chip's own VCONN switches stay open.
#pragma once
#include <cstdint>

#include <span>

#include "k2/pd/pd_ccmode.hpp"
#include "k2/pd/pd_ccscan.hpp"
#include "k2/core/strpack.hpp"

namespace k2::emkra {

// The only line the attach scan may take while the Ra is on CC1 (CC1 reads ~322 mV, above the scan's 210 mV threshold).
inline constexpr std::uint8_t kLine = 2;

// PC13 level: the Ra mode, or the (experimental, remote-only) VCONN rail control.
constexpr bool pc13_high(bool vconn_rail, bool ra) { return vconn_rail || ra; }

struct Ctx {
    bool inline_sink = false;   // a real sink is attached downstream
    bool contract = false;      // a contract or negotiation is running
    // The only contract is the K2's own: the self-hold (pd::self_hold_wanted: a pinned Rd that lives on the source it
    // tests), or a finished re-read's own leftover PDO 1 contract inside its linger (pd::reread_own_hold, take-over-able
    // by a run), or a finished run's leftover inside the same linger (pd::run_left_hold). It sits on the Rd line, the Ra goes
    // on the other one and the Rd is never touched, so it does not refuse the mode.
    bool self_hold = false;
    bool busy = false;          // identify / probe / re-read / prepare is running
    // The boot mode's pinned Rd bits (bit0 = CC1, bit1 = CC2; 0 = none). PLUS pins CC2 alone: the very line this mode
    // presents Rd on, so a charger-powered run can spoof. A pin that reaches CC1 (OK key, or PLUS's Rd moved there when
    // the charger sits on the other orientation) collides with the Ra and refuses.
    std::uint8_t pinned_rd = 0;
    bool vconn = false;         // a VCONN role (the experiment) is running or applied
};

enum class Refuse : std::uint8_t { None, Inline, Contract, Busy, PinnedRd, Vconn, Line };

constexpr Refuse check(const Ctx& c) {
    if (c.inline_sink) return Refuse::Inline;
    if (c.contract && !c.self_hold) return Refuse::Contract;
    if (c.busy) return Refuse::Busy;
    if (c.pinned_rd & 1) return Refuse::PinnedRd;
    if (c.vconn) return Refuse::Vconn;
    return Refuse::None;
}

// The mode armed on a source that is already attached (no detach): the Ra goes on CC1, so the source must sit on CC2 (kLine).
constexpr Refuse check_attached(const Ctx& c, std::uint8_t active_cc) {
    const Refuse r = check(c);
    if (r != Refuse::None) return r;
    return active_cc == kLine ? Refuse::None : Refuse::Line;
}

constexpr const char* refuse_name(Refuse r) {
    switch (r) {
        case Refuse::None: return "ok";
        case Refuse::Inline: return K2_P("inline");
        case Refuse::Contract: return K2_P("contract");
        case Refuse::Busy: return "busy";
        case Refuse::PinnedRd: return K2_P("pinned-rd");
        case Refuse::Vconn: return K2_P("vconn");
        case Refuse::Line: return "line";
    }
    return "?";
}

// The footer for a refused arming (27 characters at most): the reason the mode says no, never a bare "tool busy".
constexpr const char* refuse_footer(Refuse r) {
    switch (r) {
        case Refuse::None: return "";
        case Refuse::Inline: return K2_P("Live sink. Unplug load");
        case Refuse::Contract: return K2_P("Ra refused. Contract live");
        case Refuse::Busy: return K2_P("Ra refused. Tool running");
        case Refuse::PinnedRd: return K2_P("Ra refused. Rd on CC1");
        case Refuse::Vconn: return K2_P("Ra refused. VCONN role");
        case Refuse::Line: return K2_P("Ra refused. Source on CC1");
    }
    return "";
}

// The Link Refresh's toast when the armed spoof could not be presented (the plain Refresh runs anyway). None: not the Ra.
constexpr const char* spoof_not_shown(Refuse r) {
    switch (r) {
        case Refuse::None: return K2_P("Spoof not shown");
        case Refuse::Inline: return K2_P("Spoof not shown. Load on");
        case Refuse::Contract: return K2_P("Spoof not shown. Contract");
        case Refuse::Busy: return K2_P("Spoof not shown. Tool on");
        case Refuse::PinnedRd: return K2_P("Spoof not shown. Rd pinned");
        case Refuse::Vconn: return K2_P("Spoof not shown. VCONN");
        case Refuse::Line: return K2_P("Spoof not shown. CC1 in use");
    }
    return K2_P("Spoof not shown");
}

// Rd lines a run start presents: with the mode on, CC2 alone (CC1 carries the Ra); otherwise the plain run-start rule.
constexpr std::uint8_t run_rd_lines(bool ra, bool inline_sink, std::uint8_t cc) {
    if (!ra) return pd::start_rd_lines(inline_sink, cc);
    return inline_sink ? std::uint8_t(0) : std::uint8_t(2);
}

// pattern ra-on-the-cable-cc (Xiaomi 120W USB-A port, its own A-to-C cable in the bottom receptacle, 2026-12-17): a cable carries
// the source's one CC wire. Landed on CC1 it sits under our Ra: an attach scan reads the source's Rp over the Ra on CC1 (COMP,
// BC_LVL 1) and nothing over the Rd on CC2, and the source, seeing an Ra and no Rd, never offers. A receptacle charger shows its
// Rp on both lines, so CC1 alone is never a direct plug. The scan must see it for kUnderRaMs before it counts.
inline constexpr std::uint32_t kUnderRaMs = 500;
constexpr bool source_under_ra(std::span<const pd::CcSample> samples) {
    bool ra_line = false;
    for (const pd::CcSample& s : samples) {
        if (!s.comp) continue;
        if (s.line == kLine) return false;
        ra_line = true;
    }
    return ra_line;
}
// The other orientation: the wire on CC2 (attached there) and CC1 under the Ra reads dead. A direct plug's Rp over the ~1 kohm Ra reads
// 64-96 mV at the default USB current, ~0.32 V at 3 A, or VCONN; an open CC1 net under the Ra reads 0-6 mV (ADC, hardware 2026-11-11).
inline constexpr std::int32_t kWireDeadMv = 40;
// fusb302's per-arming fact: 1 / 2 = the one-wire cable's line, kCc1Alive = CC1 read alive under the Ra while attached on CC2 (a plug
// whose pin may go quiet later, VCONN cycled at a Hard Reset or an EPR entry: never judged one-wire for the rest of the arming).
inline constexpr std::uint8_t kCc1Alive = 3;
// The hold of that reading over successive scans; reset by any scan that does not show it.
class UnderRa {
public:
    bool feed(std::uint32_t now, bool under) {
        if (!under) { since_ = 0; return false; }
        if (since_ == 0) since_ = now | 1u;   // 0 = no hold (the 1 ms the bit costs is far under the hold)
        return now - since_ + 1u >= kUnderRaMs;
    }
    void reset() { since_ = 0; }
private:
    std::uint32_t since_ = 0;   // 4 bytes: it lives in fusb302's State, which sits at its 12-bit offset limit
};

// A detach ends the mode, except inside a charger-test run that owns it: its units detach and re-attach on purpose.
constexpr bool survives_detach(bool run_owned) { return run_owned; }

// The chip's VCONN switches never close while the Ra is on CC1 (its supply on that net would fight the Ra).
constexpr bool vconn_switch_allowed(bool ra) { return !ra; }

}  // namespace k2::emkra
