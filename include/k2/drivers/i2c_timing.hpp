// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// k2::i2c::timing: the bit timing of the FUSB302 bus as constants, checked against the chip's fast-mode-plus table at compile
// time (and again in tests/test_i2c_timing.cpp). Pure values: no hardware.
#pragma once
#include <cstdint>

#include "k2/drivers/systick.hpp"

namespace k2::i2c::timing {

inline constexpr std::uint32_t kCoreMhz = systick::kSysclkHz / 1'000'000;
static_assert(systick::kSysclkHz % 1'000'000 == 0, "cycle counts below are whole cycles per nanosecond-thousand");
constexpr std::uint32_t cycles_ceil(std::uint32_t ns) { return (ns * kCoreMhz + 999) / 1000; }   // fewest cycles that last >= ns
constexpr std::uint32_t ns_floor(std::uint32_t cycles) { return cycles * 1000 / kCoreMhz; }      // what the cycles last, rounded down

// FUSB302B datasheet Table 14 (I2C specifications, fast mode plus; the two datasheet revisions list the same numbers), in ns.
inline constexpr std::uint32_t kTLow = 500;     // SCL low period
inline constexpr std::uint32_t kTHigh = 260;    // SCL high period
inline constexpr std::uint32_t kTHdSta = 260;   // (repeated) START hold time
inline constexpr std::uint32_t kTSuSta = 260;   // repeated START set-up time
inline constexpr std::uint32_t kTSuSto = 260;   // STOP set-up time
inline constexpr std::uint32_t kTBuf = 500;     // bus free time, STOP to START
inline constexpr std::uint32_t kTSuDat = 50;    // data set-up time
inline constexpr std::uint32_t kTr = 120;       // rise time, max
inline constexpr std::uint32_t kTf = 120;       // fall time, max
inline constexpr std::uint32_t kTVdDat = 450;   // slave data valid after SCL low, max (inside tLOW: 450 + 50 set-up)
inline constexpr std::uint32_t kPeriod = 1000;  // 1 / fSCL max (1 MHz)

// One delay (half_bit) between two edges of SCL or SDA; every interval of start(), stop(), write_byte() and read_byte() is one
// of these or longer (the line writes in between only add). The binding interval is the SCL low period: it is timed from our
// write that pulls SCL low to our write that releases it, but the chip measures it from SCL crossing VIL, up to tf after the
// first write, to crossing VIH, which only comes after the second. So tLOW + tf is needed; the other intervals need less:
//   high phases: tHIGH, tHD;STA, tSU;STA, tSU;STO (260); SDA settled before SCL rises: tSU;DAT + tr; tBUF over the two
//   delays around a STOP/START; the SCL period (fSCL <= 1 MHz) over two delays; slave data valid + set-up (inside tLOW).
constexpr std::uint32_t max_of(std::uint32_t a, std::uint32_t b) { return a > b ? a : b; }
inline constexpr std::uint32_t kNeedNs =
    max_of(max_of(max_of(kTLow + kTf, kTHigh), max_of(kTHdSta, kTSuSta)),
           max_of(max_of(kTSuSto, kTSuDat + kTr), max_of(max_of((kTBuf + 1) / 2, (kPeriod + 1) / 2), kTVdDat + kTSuDat)));
// Two APB2 cycles (120 MHz bus, 2 core cycles each): two posted GPIO writes can land that much closer than they were issued.
inline constexpr std::uint32_t kSkewCycles = 2;
// Symmetric half-bit delay (used by recover() / bus_free()).
inline constexpr std::uint32_t kHalfBitCycles = cycles_ceil(kNeedNs) + kSkewCycles;

// Asymmetric bit timing for FUSB302B Fm+: SCL low period must cover tLOW + tf (620 ns -> 151 cycles) and
// tVD;DAT + tSU;DAT (500 ns), while SCL high / START / STOP only need tHIGH + tr / tSU;STA / tSU;STO (380 ns)
// and enough total period so tLOW_eff + tHIGH_eff >= kPeriod (1000 ns -> 1 MHz max).
inline constexpr std::uint32_t kLowCycles = cycles_ceil(kTLow + kTf) + kSkewCycles;
inline constexpr std::uint32_t kHighNeedNs =
    max_of(max_of(max_of(kTHigh + kTr, kTHdSta), max_of(kTSuSta, kTSuSto)),
           max_of(kTSuDat + kTr, kPeriod - ns_floor(kLowCycles - kSkewCycles)));
// Rise-time margin on the high phase (coordinator 2026-12-15): at the bare minimum (94 cycles, ~383 ns) the FUSB302 NACKed
// about once in 2 h of PD traffic (retried, none lost); a slower real SCL edge than tr = 120 ns eats that phase first.
inline constexpr std::uint32_t kHighMarginNs = 110;
inline constexpr std::uint32_t kHighCycles = cycles_ceil(kHighNeedNs + kHighMarginNs) + kSkewCycles;

// INA bus (INA226 SBOS547A §7.6, INA228/INA237 SBOSA10/SBOSA11, LIS2DH12/SC7A20 at 0x18, 24C16 at 3.3 V):
// standard I2C Fast-mode (400 kHz max), timed on DWT cyc().
inline constexpr std::uint32_t kInaTLow = 1300;    // SCL low period
inline constexpr std::uint32_t kInaTHigh = 600;    // SCL high period
inline constexpr std::uint32_t kInaTHdSta = 600;   // (repeated) START hold time
inline constexpr std::uint32_t kInaTSuSta = 600;   // repeated START set-up time
inline constexpr std::uint32_t kInaTSuSto = 600;   // STOP set-up time
inline constexpr std::uint32_t kInaTBuf = 1300;    // bus free time, STOP to START
inline constexpr std::uint32_t kInaTSuDat = 100;   // data set-up time
inline constexpr std::uint32_t kInaTr = 300;       // rise time, max
inline constexpr std::uint32_t kInaTf = 300;       // fall time, max
inline constexpr std::uint32_t kInaTVdDat = 900;   // slave data valid after SCL low, max
inline constexpr std::uint32_t kInaPeriod = 2500;  // 1 / fSCL max (400 kHz)

inline constexpr std::uint32_t kInaLowNeedNs = max_of(kInaTLow + kInaTf, kInaTVdDat + kInaTSuDat);
inline constexpr std::uint32_t kInaLowCycles = cycles_ceil(kInaLowNeedNs) + kSkewCycles;
inline constexpr std::uint32_t kInaHighNeedNs =
    max_of(max_of(max_of(kInaTHigh + kInaTr, kInaTHdSta), max_of(kInaTSuSta, kInaTSuSto)),
           max_of(kInaTSuDat + kInaTr, kInaPeriod - ns_floor(kInaLowCycles - kSkewCycles)));
inline constexpr std::uint32_t kInaHighCycles = cycles_ceil(kInaHighNeedNs) + kSkewCycles;
// Symmetric INA delay (used by recover() / bus_free()).
inline constexpr std::uint32_t kInaHalfBitCycles = kInaLowCycles;

static_assert(ns_floor(kHalfBitCycles - kSkewCycles) >= kTLow + kTf, "SCL low period");
static_assert(ns_floor(kHalfBitCycles - kSkewCycles) >= kTHigh && ns_floor(kHalfBitCycles - kSkewCycles) >= kTHdSta &&
              ns_floor(kHalfBitCycles - kSkewCycles) >= kTSuSta && ns_floor(kHalfBitCycles - kSkewCycles) >= kTSuSto, "SCL high / START / STOP");
static_assert(ns_floor(kHalfBitCycles - kSkewCycles) >= kTSuDat + kTr, "SDA settles before SCL rises");
static_assert(2 * ns_floor(kHalfBitCycles - kSkewCycles) >= kTBuf, "bus free time");
static_assert(2 * ns_floor(kHalfBitCycles - kSkewCycles) >= kPeriod, "fSCL <= 1 MHz");
static_assert(ns_floor(kHalfBitCycles - kSkewCycles) >= kTVdDat + kTSuDat, "slave data valid before SCL rises");
static_assert(ns_floor(kHalfBitCycles - kSkewCycles - 1) < kNeedNs, "one cycle less would break a limit: this is the fastest count");

static_assert(ns_floor(kLowCycles - kSkewCycles) >= kTLow + kTf, "asymmetric SCL low period");
static_assert(ns_floor(kLowCycles - kSkewCycles) >= kTVdDat + kTSuDat, "asymmetric slave data valid before SCL rises");
static_assert(ns_floor(kHighCycles - kSkewCycles) >= kTHigh + kTr, "asymmetric SCL high period");
static_assert(ns_floor(kHighCycles - kSkewCycles) >= kTHdSta && ns_floor(kHighCycles - kSkewCycles) >= kTSuSta &&
              ns_floor(kHighCycles - kSkewCycles) >= kTSuSto, "asymmetric START / STOP");
static_assert(ns_floor(kHighCycles - kSkewCycles) >= kTSuDat + kTr, "asymmetric SDA settles before SCL rises");
static_assert(2 * ns_floor(kHighCycles - kSkewCycles) >= kTBuf, "asymmetric bus free time");
static_assert(ns_floor(kLowCycles - kSkewCycles) + ns_floor(kHighCycles - kSkewCycles) >= kPeriod, "asymmetric fSCL <= 1 MHz");
static_assert(ns_floor(kLowCycles - kSkewCycles - 1) < kTLow + kTf, "asymmetric low count is minimal");
static_assert(ns_floor(kHighCycles - kSkewCycles - 1) < kHighNeedNs + kHighMarginNs, "asymmetric high count is minimal (with its margin)");
static_assert(ns_floor(kInaLowCycles - kSkewCycles) >= kInaTLow + kInaTf, "INA Fast-mode SCL low period");
static_assert(ns_floor(kInaLowCycles - kSkewCycles) >= kInaTVdDat + kInaTSuDat, "INA Fast-mode slave data valid");
static_assert(ns_floor(kInaHighCycles - kSkewCycles) >= kInaTHigh + kInaTr, "INA Fast-mode SCL high period");
static_assert(ns_floor(kInaHighCycles - kSkewCycles) >= kInaTHdSta &&
              ns_floor(kInaHighCycles - kSkewCycles) >= kInaTSuSta &&
              ns_floor(kInaHighCycles - kSkewCycles) >= kInaTSuSto, "INA Fast-mode START / STOP");
static_assert(ns_floor(kInaHighCycles - kSkewCycles) >= kInaTSuDat + kInaTr, "INA Fast-mode SDA set-up");
static_assert(2 * ns_floor(kInaHighCycles - kSkewCycles) >= kInaTBuf, "INA Fast-mode bus free time");
static_assert(ns_floor(kInaLowCycles - kSkewCycles) + ns_floor(kInaHighCycles - kSkewCycles) >= kInaPeriod, "INA Fast-mode fSCL <= 400 kHz");
static_assert(ns_floor(kInaLowCycles - kSkewCycles - 1) < kInaLowNeedNs, "INA Fast-mode low count is minimal");
static_assert(ns_floor(kInaHighCycles - kSkewCycles - 1) < kInaHighNeedNs, "INA Fast-mode high count is minimal");

// A delay above, in cycles of a core at 240 MHz / div: never shorter than at the full clock (rounded up; the skew stays inside,
// since from /2 on a GPIO write is one core cycle, crm::bus_cfg).
constexpr std::uint32_t cycles_at(std::uint32_t full, std::uint32_t div) { return div == 1 ? full : (full + div - 1) / div; }

// The fallback keeps the old bit-bang: 30 passes of a volatile-counter loop with a nop (about 11 core cycles a pass in the
// shipping build, so about 1.4 us a delay, about 350 kHz).
inline constexpr std::uint32_t kSlowPasses = 30;

}  // namespace k2::i2c::timing
