// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Plausibility of a received Source_Capabilities list. A frame read out of the FUSB302 FIFO before its last byte arrived, or a
// corrupt one, decodes to PDOs no source can offer (0 V APDO, 40.9 V fixed in the SPR list, 0 A, 36 A). Checks that plan or judge
// from the list (PD Spec) refuse such a list instead of limits derived from it. Rules are the PD 3.x field ranges, one step of
// slack for the one proprietary current (the Xiaomi 6 A offers).
#pragma once

#include <cstdint>

#include "k2/core/strpack.hpp"
#include "k2/pd/pd.hpp"

namespace k2::pd {

enum class CapsFault : std::uint8_t {
    None,
    Empty,        // valid but no PDO
    NotSafe5V,    // PDO 1 is not the 5 V fixed object
    FixedRange,   // fixed PDO outside 5..20 V (SPR positions) or 28..48 V (EPR positions)
    ZeroCurrent,  // a Fixed/Variable/PPS/AVS object offering 0 A
    OverCurrent,  // above kCapsMaxMa
    BadRange,     // min 0 V, max below min, or beyond the type's voltage range
};

struct CapsCheck {
    CapsFault fault = CapsFault::None;
    std::uint8_t pos = 0;   // 1-based position of the first bad PDO, 0 when none
    bool ok() const { return fault == CapsFault::None; }
};

inline constexpr std::uint16_t kCapsMaxMa = 6000;   // PD 3.x tops at 5 A; the Xiaomi 6 A offers are real

constexpr const char* caps_fault_name(CapsFault f) {
    switch (f) {
        case CapsFault::None: return "ok";
        case CapsFault::Empty: return K2_P("empty");
        case CapsFault::NotSafe5V: return "pdo1";
        case CapsFault::FixedRange: return K2_P("fixed-v");
        case CapsFault::ZeroCurrent: return K2_P("zero-a");
        case CapsFault::OverCurrent: return K2_P("over-a");
        case CapsFault::BadRange: return K2_P("range");
    }
    return "?";
}

// First fault of `c` (valid lists only; an invalid one is NotSafe5V-free and reported as Empty).
constexpr CapsCheck caps_check(const SourceCaps& c) {
    if (!c.valid || c.num_pdos == 0) return {CapsFault::Empty, 0};
    for (std::size_t i = 0; i < kMaxPdos; i++) {
        const Pdo& p = c.pdos[i];
        const std::uint8_t pos = std::uint8_t(i + 1);
        if (i == 0 && (p.type != PdoType::Fixed || p.max_mv != 5000)) return {CapsFault::NotSafe5V, pos};
        if (p.raw == 0) continue;   // an unused slot (an EPR list zeroes the SPR positions it does not carry)
        const bool epr_pos = i >= 7;
        switch (p.type) {
            case PdoType::Fixed:
                if (epr_pos ? (p.max_mv < 28000 || p.max_mv > 48000) : (p.max_mv < 5000 || p.max_mv > 20000)) return {CapsFault::FixedRange, pos};
                break;
            case PdoType::Variable:
            case PdoType::Battery:
                if (p.min_mv == 0 || p.max_mv < p.min_mv || p.max_mv > (epr_pos ? 48000 : 20000)) return {CapsFault::BadRange, pos};
                break;
            case PdoType::Pps:
                if (p.min_mv < 3000 || p.max_mv < p.min_mv || p.max_mv > 21000) return {CapsFault::BadRange, pos};
                break;
            case PdoType::Avs:
                // SPR AVS (PD 3.2) is 9 V up to 15 or 20 V; EPR AVS 15 V up to 48 V.
                if ((p.raw >> 28) == 0xE ? (p.min_mv != 9000 || p.max_mv < 15000 || p.max_mv > 20000)
                                         : (p.min_mv < 15000 || p.max_mv < p.min_mv || p.max_mv > 48000)) return {CapsFault::BadRange, pos};
                break;
            case PdoType::Unknown: continue;   // a reserved APDO type: not ours to judge
        }
        if (p.type != PdoType::Battery && p.max_ma == 0) return {CapsFault::ZeroCurrent, pos};
        if (p.type != PdoType::Battery && p.max_ma > kCapsMaxMa) return {CapsFault::OverCurrent, pos};
    }
    return {};
}

constexpr bool caps_sane(const SourceCaps& c) { return caps_check(c).ok(); }

// What a plan stands on: PDOs 1-7 whole (full) or only the voltage structure of each (a source may change a current, e.g. the Xiaomi
// 5 -> 6 A after the cable answers, without moving a level). FNV-1a; EPR positions are left out (an SPR re-announce drops them) and so
// are empty slots (an EPR list zeroes the SPR positions it does not carry: the same source, the same signature).
constexpr std::uint32_t caps_sig(const SourceCaps& c, bool full) {
    std::uint32_t h = 2166136261u;
    const auto mix = [&h](std::uint32_t v) {
        for (int i = 0; i < 4; i++) { h ^= (v >> (8 * i)) & 0xFF; h *= 16777619u; }
    };
    const std::size_t n = c.num_pdos < 7 ? c.num_pdos : 7;
    for (std::size_t i = 0; i < n; i++) {
        const Pdo& p = c.pdos[i];
        if (p.raw == 0) continue;
        mix(std::uint32_t(i));
        if (full) { mix(p.raw); continue; }
        mix(std::uint32_t(p.type));
        mix(std::uint32_t(p.min_mv) << 16 | p.max_mv);
    }
    return h;
}

}  // namespace k2::pd
