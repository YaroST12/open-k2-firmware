// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The FUSB302 bus bit timing (k2/drivers/i2c_timing.hpp) against the chip's fast-mode-plus table, computed from the clock
// constants. The header holds the same checks as static_asserts; this restates them as a test of the numbers.
#include "k2/drivers/i2c_timing.hpp"
#include "test_util.h"

using namespace k2::i2c::timing;

int main() {
    const std::uint32_t half_ns = ns_floor(kHalfBitCycles - kSkewCycles);   // what one delay lasts, minus the write skew
    CHECK_EQ(half_ns >= kTLow + kTf, true);
    CHECK_EQ(half_ns >= kTHigh, true);
    CHECK_EQ(half_ns >= kTHdSta && half_ns >= kTSuSta && half_ns >= kTSuSto, true);
    CHECK_EQ(half_ns >= kTSuDat + kTr, true);
    CHECK_EQ(half_ns >= kTVdDat + kTSuDat, true);
    CHECK_EQ(2 * half_ns >= kTBuf, true);
    CHECK_EQ(2 * half_ns >= kPeriod, true);                                  // fSCL <= 1 MHz
    CHECK_EQ(ns_floor(kHalfBitCycles - kSkewCycles - 1) < kNeedNs, true);   // one cycle less breaks a limit: the fastest count
    // The bus is faster than the old loop (about 350 kHz: 30 passes, about 11 cycles each, two delays a bit).
    CHECK_EQ(kHalfBitCycles < kSlowPasses * 11, true);
    // The bus clock this gives: two delays a bit, plus the line writes (a few cycles each).
    const std::uint32_t khz = 1'000'000 / (2 * ns_floor(kHalfBitCycles));
    CHECK_EQ(khz <= 1000, true);
    CHECK_EQ(khz >= 600, true);
    // The cycle helpers round the right way.
    CHECK_EQ(cycles_ceil(0), 0u);
    CHECK_EQ(cycles_ceil(1), 1u);
    CHECK_EQ(ns_floor(cycles_ceil(500)) >= 500, true);
    // Asymmetric FUSB302B Fm+ timing: SCL low >= tLOW+tf, high >= tHIGH+tr, full period <= 1 MHz.
    const std::uint32_t low_ns = ns_floor(kLowCycles - kSkewCycles);
    const std::uint32_t high_ns = ns_floor(kHighCycles - kSkewCycles);
    CHECK_EQ(low_ns >= kTLow + kTf, true);
    CHECK_EQ(low_ns >= kTVdDat + kTSuDat, true);
    CHECK_EQ(high_ns >= kTHigh + kTr, true);
    CHECK_EQ(high_ns >= kTHdSta && high_ns >= kTSuSta && high_ns >= kTSuSto, true);
    CHECK_EQ(2 * high_ns >= kTBuf, true);
    CHECK_EQ(low_ns + high_ns >= kPeriod, true);
    CHECK_EQ(kLowCycles + kHighCycles < 2 * kHalfBitCycles, true);
    // INA 2 us half-bit on DWT cyc().
    CHECK_EQ(ns_floor(kInaHalfBitCycles - kSkewCycles) >= 2000, true);
    return test_report("test_i2c_timing");
}
