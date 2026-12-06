// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The e-marker scan with a source attached. A cable chip that lives on the charger's supply (the Baseus 100 W
// C-to-C cable: silent to a K2 that reads it alone, answers the charger) starves when the scan drops the K2's Rd:
// the charger sees a detach and takes VBUS and VCONN away mid-scan. So with a source attached the scan keeps the Rd on
// the live CC line, tries only the orientation whose BMC line is that live line, and never puts VCONN on it. With the
// cable alone (no source) the scan is the two-orientation one without Rd, unchanged.
// Pure constexpr code, host-tested in tests/test_emk_attached.cpp; the register work is in src/drivers/fusb302.cpp.
#pragma once
#include <array>
#include <cstdint>
#include <string_view>

#include "k2/pd/pd_link.hpp"
#include "k2/pd/fusb_err.hpp"
#include "k2/pd/pd_phy.hpp"

namespace k2::emk_attached {

// What the driver knows before the scan. The chip's own VBUS comparator (STATUS0 VBUSOK) and the passive contract flag
// are not inputs: on hardware (2026-11-11, 5.02 V on the line, a Ready 5 V contract) the first read 0 and the second
// was never set, because the K2's own Request does not go through the passive decoder.
struct Facts {
    std::uint8_t active_cc = 0;     // the line the driver locked (0 = none)
    std::uint8_t sw0 = 0;           // SWITCHES0 before the scan
    std::int32_t vbus_mv = -1;      // the power monitor's latest VBUS (-1 = unknown), the firmware's one source of truth
    bool caps_valid = false;        // valid Source_Capabilities of this attach
    bool sink_busy = false;         // the sink engine is not idle
};

// A source is attached when the K2 presents Rd on the line it talks on and any one of: VBUS at vSafe5V or above on
// the power monitor, valid source caps, or a sink engine that is not idle.
constexpr bool attached(const Facts& f) {
    if (f.active_cc != 1 && f.active_cc != 2) return false;
    const std::uint8_t pdwn = f.active_cc == 1 ? pd::phy::kPdwn1 : pd::phy::kPdwn2;
    if ((f.sw0 & pdwn) == 0) return false;
    return f.vbus_mv >= pd::kVSafe5MinMv || f.caps_valid || f.sink_busy;
}

// One orientation of the scan: A (BMC on CC1, VCONN on CC2) or B (BMC on CC2, VCONN on CC1).
struct Step {
    std::uint8_t orientation = 0;   // 1 = A, 2 = B (the emk_variant::Answered numbering)
    std::uint8_t sw0 = 0;
    std::uint8_t sw1 = 0;
};

struct Plan {
    bool attached = false;
    std::uint8_t count = 0;         // steps to run
    std::array<Step, 2> steps{};
    bool pc13 = false;              // drive PC13 high during the scan (always false: PC13 is Ra on CC1, not VCONN)
};

// PC13 high is an Ra (~1 kohm to ground) on the CC1 net (src/pd/emk_ra.hpp), not a VCONN supply switch. Driving it
// high during a scan loads CC1 in both cable-alone scans (BMC on CC1 in A, VCONN on CC1 in B) and attached-on-CC2
// scans (VCONN_CC1), so every scan keeps PC13 low.
constexpr Plan plan(bool is_attached, std::uint8_t active_cc) {
    namespace phy = pd::phy;
    constexpr std::uint8_t kSw1Cc1 = phy::sw1(1, true), kSw1Cc2 = phy::sw1(2, true);   // BMC on the line, Auto-CRC, SPECREV1
    Plan p;
    p.attached = is_attached;
    if (!is_attached) {
        p.count = 2;
        // Bias CC1 into the normal USB-C Rp/Rd idle band (~0.92 V = 180 uA * 5.1 kohm) during Orientation A;
        // Orientation B's CC2 already has the K2's ~1.68 V PLUS-key bias.
        p.steps[0] = {1, std::uint8_t(phy::kPuEn1 | phy::kPdwn1 | phy::kMeasCc1 | phy::kVconnCc2), kSw1Cc1};
        p.steps[1] = {2, std::uint8_t(phy::kVconnCc1 | phy::kMeasCc2), kSw1Cc2};
        return p;
    }
    p.count = 1;
    if (active_cc == 1) {
        p.steps[0] = {1, std::uint8_t(phy::kPdwn1 | phy::kMeasCc1 | phy::kVconnCc2), kSw1Cc1};
    } else {
        p.steps[0] = {2, std::uint8_t(phy::kPdwn2 | phy::kMeasCc2 | phy::kVconnCc1), kSw1Cc2};
    }
    return p;
}

// What the last read did, for the readers that must tell "the cable was silent alone" from "silent with the source
// attached" (the held 5 A finding's "cable not read" facts) and for the learn summary.
enum class Mode : std::uint8_t { None = 0, Alone = 1, Attached = 2 };

struct ReadInfo {
    Mode mode = Mode::None;         // None = no read since the attach
    std::uint8_t acks = 0;          // query variants the cable acknowledged (GoodCRC) in the last read, saturating
    pd::VconnFault fault = pd::VconnFault::None;   // the read was cut: the chip's VCONN switch tripped (overcurrent) or overheated
    // The chip acknowledged but never answered: only meaningful when the read found no cable.
    constexpr bool acked_no_answer(bool answered) const { return !answered && acks != 0; }
    constexpr bool operator==(const ReadInfo&) const = default;
};

// k2-plain-begin: string_view, tests compare it
constexpr std::string_view mode_text(Mode m) {
    switch (m) {
        case Mode::Alone: return "alone";
        case Mode::Attached: return "attached";
        default: return "none";
    }
}
// k2-plain-end

// Sleeping/waiting source on the far end (VBUS = 0, Rp on CC1 or CC2): assert Rd on that line with Auto-CRC OFF and
// ENSOP1/2 ON so the source wakes, powers VCONN, and asks the cable SOP' Discover Identity.
inline constexpr std::int32_t kWakeRpMinMv = 250;
inline constexpr std::uint32_t kWakeSniffMs = 700;
inline constexpr std::uint32_t kWakeRpConfirmMs = 100;
constexpr std::uint8_t wake_rp_line(std::int32_t cc1_mv, std::int32_t cc2_mv, std::uint8_t active_cc) {
    const bool c1 = cc1_mv >= kWakeRpMinMv;
    const bool c2 = cc2_mv >= kWakeRpMinMv;
    if (c1 && !c2) return 1;
    if (c2 && !c1) return 2;
    if (c1 && c2) return active_cc == 1 ? 1 : 2;
    return active_cc == 1 || active_cc == 2 ? active_cc : 0;
}

}  // namespace k2::emk_attached
