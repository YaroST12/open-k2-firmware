// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Cable presence: a bare cable whose read is shown live is checked every kPeriodMs while the Link overview or the Cable
// place is on screen, so an unplug turns the read LAST. Pure part: the guards, the schedule and the miss debounce. The
// glue is ConnectionPage::cable_presence(); the pulse is fusb302::presence_start() (the pull-down probe, k2/pd/ra_probe.hpp, stepped).
// Orientation A (the chip's Ra on CC2) needs no pulse: the idle CC2 level alone tells. Host-tested in tests/test_cable_presence.cpp.
#pragma once
#include <cstdint>

#include "k2/pd/ra_class.hpp"
#include "k2/pd/ra_probe.hpp"

namespace k2::cablepres {

inline constexpr std::uint32_t kPeriodMs = 3000;   // one check per period while every guard holds
inline constexpr std::uint8_t kMisses = 2;         // "nothing there" this many checks in a row = unplugged (one miss is debounced)

// Every condition a pulse needs. Any one false = no pulse, and the miss count starts over.
struct Gate {
    bool shown = false;        // the Link overview or the Cable place is on screen, the screen on
    bool cable_live = false;   // a cable read is held and shown live (not LAST)
    bool vbus_dark = false;    // a monitor reading below raguard::kVbusAttachedMv
    bool detached = false;     // pd::Link not attached
    bool not_inline = false;   // no inline sink (pd::Link inline_mode / cause)
    bool port_quiet = false;   // no charger, sink, waiting Rp, toggle, crossed lines or idle Rd hold of ours on the port
    bool free = false;         // nothing else owns the port: no session, spoof, Ra mode, scan or listen (Ui::auto_read_block)
};

constexpr bool clear(const Gate &g) {
    return g.shown && g.cable_live && g.vbus_dark && g.detached && g.not_inline && g.port_quiet && g.free;
}

enum class Act : std::uint8_t { None, Pulse, Look };   // Look = read the idle CC2 level only (orientation A)
enum class Seen : std::uint8_t { Unknown, Present, Absent };

// The pull-down probe's verdict: a chip's Ra on either line = the cable is there; none on both = gone. A refusal
// (NotProbed) or an unclear run says nothing.
constexpr Seen seen(raclass::PullDown p) {
    if (p == raclass::PullDown::Cc1 || p == raclass::PullDown::Cc2) return Seen::Present;
    if (p == raclass::PullDown::None) return Seen::Absent;
    return Seen::Unknown;
}

// Orientation A, passive: the chip's Ra holds idle CC2 collapsed; back in the bias band = no Ra any more.
constexpr Seen seen_cc2(std::int32_t cc2_mv) {
    if (cc2_mv < 0) return Seen::Unknown;
    if (cc2_mv < raclass::kCollapseMv) return Seen::Present;
    if (cc2_mv >= raprobe::kBiasMinMv && cc2_mv <= raprobe::kBiasMaxMv) return Seen::Absent;
    return Seen::Unknown;
}

class Watch {
public:
    // ra_on_cc2: the read answered in orientation A. The first check comes a full period after the gate clears.
    Act step(const Gate &g, bool ra_on_cc2, std::uint32_t now_ms) {
        // A gap longer than a period (the page covered, so not updated) restarts like a dropped guard.
        if (!clear(g) || (armed_ && now_ms - last_ > kPeriodMs)) reset();
        if (!clear(g)) return Act::None;
        last_ = now_ms;
        if (!armed_) {
            armed_ = true;
            due_ = now_ms + kPeriodMs;
            return Act::None;
        }
        if (static_cast<std::int32_t>(now_ms - due_) < 0) return Act::None;
        due_ = now_ms + kPeriodMs;
        return ra_on_cc2 ? Act::Look : Act::Pulse;
    }
    // One check's outcome; true once when the cable is gone.
    bool take(Seen s) {
        if (s != Seen::Absent) {
            misses_ = 0;
            return false;
        }
        if (++misses_ < kMisses) return false;
        misses_ = 0;
        return true;
    }
    void reset() { *this = {}; }

private:
    bool armed_ = false;
    std::uint8_t misses_ = 0;
    std::uint32_t due_ = 0, last_ = 0;
};

}  // namespace k2::cablepres
