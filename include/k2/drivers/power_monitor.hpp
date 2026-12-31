// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// TI power monitor on the PB8/PB9 bus at 0x40: INA228, INA226 or INA237, auto-detected.
// Conversion maths lives in power_calc.hpp; this is the bus-facing driver.
#pragma once
#include <cstdint>
#include <optional>

#include "k2/drivers/power_calc.hpp"
#include "k2/ui/smoothing.hpp"

namespace k2::power {

inline constexpr std::uint8_t kI2cAddr = 0x40;

struct Metrics {
    std::uint16_t die_id = 0;  // DIE_ID / MFG_ID register read during detection
    std::int32_t vbus_mv = 0;
    std::int32_t current_ma = 0;  // signed; 0 inside the +-kDeadbandMa idle band
    std::int32_t power_mw = 0;    // signed; 0 when idle
    Flow flow = Flow::Idle;       // Forward = positive current (see power_calc.hpp)
};

// Probe for INA228, INA226, INA237 (in that order) and set up the one found.
// Logs "[PWR] detected ..." or "[PWR] no INA228/INA226/INA237 at 0x40". True if one answered.
bool init();

Chip chip();  // Chip::None until detection succeeds

// Highest VBUS the detected chip survives (absolute rating, 85 V on INA228/237), in mV; 0 while no chip is present.
// Not a request limit and not 16-bit safe: requests and the trigger ceilings use max_request_mv().
std::int32_t max_vbus_mv();
// Highest voltage a request may reach on the detected chip (36 V INA226, 48 V INA228/237); 0 while no chip is present.
// The fast-charge triggers never request or tolerate more than this.
std::int32_t max_request_mv();

// Take one sample into the averages; call every ~20 ms. With no chip present, retries detection (every 100 ms for the first six
// seconds after init(), then once a second: probe_period_ms in power_calc.hpp).
void poll();

// Averaged readings (128-sample window, ~2.5 s), or nullopt while offline or before the first sample. For
// everything that is not a screen: logs, link detection, the charger test's current, and the remote and web state's current
// and power. NOT a VBUS to read right after a level change: the window still holds the old level for ~2.5 s (the remote
// state's vbus_mv is vbus_fast_mv() for that reason).
std::optional<Metrics> read();

// What the screen shows: VBUS and current smoothed by the One Euro filter of the chosen preset
// (k2/ui/smoothing.hpp; Settings > Smoothing), power = smoothed VBUS x smoothed current. Quiet jitter is calmed
// while a step or drop passes within a sample or two, so it never hides a transient the way read()'s window
// does. Off = the latest sample as read. Used by the readouts, the graphs and the trends. Nullopt while
// offline or before the first sample.
std::optional<Metrics> read_display();

// The latest sample with no filtering at all (current dead band applied): the energy meter and anything
// that must see every dip. Nullopt while offline or before the first sample.
std::optional<Metrics> read_raw();

// A sample came in within the last kFreshMs. The readers above keep the last values of a chip that no longer answers.
inline constexpr std::uint32_t kFreshMs = 500;
bool fresh(std::uint32_t now_ms);   // now_ms may be a little older than the sample: the loop takes its time stamp first

// Choose the preset read_display() uses. Changing it re-seeds the filter from the next sample.
void set_smoothing(smoothing::Preset preset);
smoothing::Preset smoothing_preset();

// VBUS of the latest poll() sample (at most one main-loop pass old): no software average, so no lag. Every decision
// about a VBUS transition (landed, band, dark, source lost, timeout) reads this; read() is for display. Nullopt while
// offline or before the first sample.
std::optional<std::int32_t> vbus_fast_mv();

// Forget the averaging window and start it from one direct reading. The window is 128 samples (~2.5 s):
// after a step on VBUS (a source switching on) the average ramps for that long. No-op while offline.
void restart_average();

// One direct register read: no software average, no deadband (the chip's own average still applies: a fresh value
// about every 4.5 ms on an INA226, 4.8 ms on an INA237, 8.2 ms on an INA228). For short-pulse probes.
std::optional<Metrics> sample_now();

// Fast VBUS sampling for the transition capture (k2/pd/transcap.hpp).
// fast_begin() switches the chip to single conversions, no averaging: a fresh VBUS value every ~280 us on an INA226 (140 us
// conversions), ~300 us on an INA237 / INA228 (150 us), so both kinds of K2 capture alike. On INA228 / INA237 reads then fail
// for 1-2 ms (the registers still hold the old average). fast_end() has the next poll() restore the normal setup after its
// reads (a sample right after that switch can read 1/16 of VBUS, power_monitor.cpp). While fast the readings are noisier, the
// current's more so (far fewer samples per value). Returns false without a chip.
bool fast_begin();
void fast_end();
bool fast_active();

// One direct VBUS register read (one bus transaction, ~215 us), in mV. False without a chip or on a bus error.
bool fast_vbus_mv(std::int32_t& mv);

}  // namespace k2::power
