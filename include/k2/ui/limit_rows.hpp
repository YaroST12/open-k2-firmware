// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD Limit editor's model, pure (host-tested in tests/test_limit_rows.cpp): what the charger offers per kind, the badge
// rows a draft limit leaves (kept, over the cut, off, or dropped because an earlier object ends the forged list), the steps
// of the volts and amps edits, and the summary of the list pd::forge_caps would send. Every number on the page comes from
// that one forge, so the rows, the Apply tail and the confirm line agree with the wire.
#pragma once

#include <cstdint>
#include <span>

#include "k2/pd/pd_limiter.hpp"

namespace k2::limrows {

enum class Tech : std::uint8_t { Fixed, Pps, Avs };
inline constexpr int kTechs = 3;

// The charger's offer per kind (shown caps), or the defaults when none were seen (`caps` false).
struct Offer {
    bool caps = false;
    std::uint8_t nfx = 0;
    std::uint16_t fx_mv[pd::kMaxPdos]{}, fx_ma[pd::kMaxPdos]{};   // fixed levels, ascending, 5..21 V
    bool pps = false;
    std::uint16_t pps_lo = 0, pps_hi = 0, pps_ma = 0;             // the APDOs' joint range and best current
    bool avs = false;
    std::uint16_t avs15_ma = 0, avs20_ma = 0;                      // SPR AVS 9-15 V and 15-20 V current fields
};
Offer offer_of(std::span<const pd::Pdo> pdos);   // empty: the no-caps defaults
bool offered(const Offer &o, Tech t);

// The forged list's shape for a draft.
struct Forged {
    std::uint8_t nfx = 0;
    bool pps = false, avs = false;
    std::uint32_t peak_mw = 0;   // the highest object's power (the watt ceiling applied)
    Tech cut_by = Tech::Fixed;   // the kind of the first real object the list ends before
    bool cut = false;
    bool can_keep = false;       // keep_cut saves an APDO the plain cut drops: the confirm asks which
};
Forged forge(std::span<const pd::Pdo> pdos, const pd::LimConfig &cfg);

// The confirm's cut choice, as a verdict cell label: "drop PPS" (or AVS, PPS+AVS) / "keep 20V 0.25A" (the cut fixed range).
inline constexpr std::size_t kChoiceMax = 18;
std::size_t choice(std::span<const pd::Pdo> pdos, const pd::LimConfig &cfg, bool keep, std::span<char> out);

enum class Badge : std::uint8_t { Kept, Over, Off, Dropped, None };   // None: the lone "not offered" cell
inline constexpr int kMaxCells = 7;
inline constexpr std::size_t kLabelLen = 12, kCurLen = 13;
struct Cell {
    char label[kLabelLen]{};   // "20V", "3.3-10.5V", "15-20V", or "not offered" on a None row
    char cur[kCurLen]{};       // the bracket under it: "3A", "no caps", "cut by Fixed"; empty = no bracket
    Badge badge = Badge::Kept;
};
struct Row {
    Cell cells[kMaxCells];
    std::uint8_t n = 0;
};
// One kind's badges under `cfg` (the draft), given the forge of that draft.
void row_of(const Offer &o, Tech t, const pd::LimConfig &cfg, const Forged &f, Row &out);

// "4 PDO+PPS 55W" (the Apply row; at most 18 chars) or, `peak` set, "4 PDO+PPS, 55W peak" (the confirm line; at most 24).
// No caps: "no caps".
inline constexpr std::size_t kSummaryMax = 24;
std::size_t summary(const Offer &o, const Forged &f, bool peak, std::span<char> out);

// The volts edit: index 0 is Off for PPS and SPR AVS (Fixed has none: its lowest is 5 V); the last step is the top of the
// offer, stored as 0 (Max). Values: -1 Off, 0 Max, else mV.
int volt_count(const Offer &o, Tech t);
std::int32_t volt_at(const Offer &o, Tech t, int i);
int volt_index(const Offer &o, Tech t, const pd::LimTech &lt);   // the step a draft sits on (Max when off the grid)
std::uint16_t volt_top(const Offer &o, Tech t);                   // the mV Max stands for

// The amps edit at a picked voltage: steps of pd::kLimStepMa from the floor up to the offer's current there, then Max (0).
std::uint16_t amp_offer(std::span<const pd::Pdo> pdos, const Offer &o, Tech t, std::uint16_t mv);
int amp_count(std::uint16_t offer_ma);
std::uint16_t amp_at(std::uint16_t offer_ma, int i);
int amp_index(std::uint16_t offer_ma, std::uint16_t ma);

// Text helpers: "9V", "3.3V" (tenths when not whole), "3A", "3.25A".
std::size_t put_volts(std::span<char> out, std::uint16_t mv);
std::size_t put_amps(std::span<char> out, std::uint16_t ma);

}  // namespace k2::limrows
