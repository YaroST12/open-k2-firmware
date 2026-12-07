// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// What a saved charger result was made with: the firmware build and the cable identity the charger saw. The charger-test part rides on
// the card's list sidecar (list_tag.hpp, version 3), the PD Spec part on its section (spec_tool.hpp, version 4); each part keeps its own
// copy (the two can come from different builds and cables). Pure; host-tested by tests/test_provenance.cpp.
//
// Record (kBytes, little endian):
//   0 u8 version (1)   1 u8 flags: bits 0..1 Seen, bit2 active cable, bit3 EPR cable, bit4 fw dirty, bit5 fw known
//   2 major  3 minor  4 patch  5 u24 iteration  8 u32 commit hash   12 u16 cable VID  14 u16 PID  16 u32 cable VDO1  20 u32 VDO2 (active)
//   24 u8 max A  25 u8 max V  26 u8 speed code (0 USB 2.0 .. 4 USB4 Gen4, 5 Thunderbolt)  27 u8 built-in spoof id + 1 (0 = a saved clone or none)
//   28 u16 saved clone's library entry (0 = none)
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/core/fw_id.hpp"
#include "k2/pd/pd.hpp"

namespace k2::provenance {

// The cable the charger saw: nobody asked or unknown, a real e-marker heard or read, asked with no answer, or a spoof that answered.
enum class Seen : std::uint8_t { NotRead = 0, Emarker = 1, NoEmarker = 2, Spoof = 3 };

inline constexpr std::size_t kBytes = 30;
inline constexpr std::uint8_t kVersion = 1;

struct Prov {
    FwId fw{};
    Seen seen = Seen::NotRead;
    bool active = false, epr = false;
    std::uint8_t max_a = 0, max_v = 0, speed = 0;
    std::uint8_t builtin = 0;   // the spoof's built-in id + 1 (emrec::builtin_info; the generic cable is id 0); 0 = a saved clone or none
    std::uint16_t vid = 0, pid = 0, seq = 0;
    std::uint32_t vdo1 = 0, vdo2 = 0;
    constexpr bool operator==(const Prov&) const = default;
};

void encode(const Prov& p, std::span<std::uint8_t, kBytes> out);
bool decode(std::span<const std::uint8_t> in, Prov& p);   // false: not kBytes, an unknown version or a bad field

// What the run knew when it ended. `spoof_run`: the run armed a spoof (its counters since that arm are `asked` Discover Identity requests
// and `answered` replies, `spoof` the armed identity parsed as an e-marker); `real`: the physical cable's e-marker (valid = heard or read).
struct Facts {
    bool spoof_run = false;
    std::uint32_t asked = 0, answered = 0;
    const pd::Emarker* spoof = nullptr;
    const pd::Emarker* real = nullptr;
    std::uint8_t builtin = 0;   // the spoof's built-in id + 1 (0 = a saved clone)
    std::uint16_t seq = 0;      // the saved clone's library entry
    std::uint16_t kept_mv = 0, kept_ma = 0;   // an e-marker's limits the run kept after its session dropped the reading (0: none)
};
// A spoof the charger asked and that answered is the spoof; asked and unanswered is "no e-marker"; else the real e-marker when one was
// heard or read (else the limits the run kept, without an identity); else not read (the K2 hears no SOP' request without a spoof, so
// "nobody asked" and "asked, no cable" are one case there).
Prov classify(const Facts& f, const FwId& fw);

// "1.4.2-3" (no hash), "n/a" when unknown; the length. `cap` >= 16.
std::size_t fw_short(const FwId& fw, char* out, std::size_t cap);
// "1.4.2-3-abcd1234[-dirty]", "n/a" when unknown; the length. `cap` >= 32.
std::size_t fw_long(const FwId& fw, char* out, std::size_t cap);
// The cable as one cell: "5A 50V EPR", "3A 20V", "Spoof <built-in label>", "Spoof clone", "No e-marker", "Not read". `cap` >= 24.
std::size_t cable_short(const Prov& p, char* out, std::size_t cap);

// ---- hardware part (src/chargertest/provenance_hw.cpp) ----

// The record of a run ending now: this build, and the cable the charger saw. `spoof_run`: the run armed a spoof (built-in id + 1 `builtin`, or
// the saved clone `seq` when builtin is 0); its counters and armed identity are emk_spoof's, the real e-marker fusb302::emarker().
// `kept_mv` / `kept_ma`: Facts' kept limits.
void capture(bool spoof_run, std::uint8_t builtin, std::uint16_t seq, std::span<std::uint8_t, kBytes> out, std::uint16_t kept_mv = 0,
             std::uint16_t kept_ma = 0);

}  // namespace k2::provenance
