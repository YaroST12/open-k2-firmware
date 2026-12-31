// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Power monitor driver, see k2/drivers/power_monitor.hpp.
#include "k2/core/hot.h"
#include "k2/core/log.hpp"
#include "k2/drivers/power_monitor.hpp"

#include "k2/drivers/i2c.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"

namespace k2::power {

namespace {

// Register map shared by the three chips for the registers used here.
enum Reg : std::uint8_t {
    kConfig = 0x00,
    kAdcConfig = 0x01,    // INA228 / INA237
    kIna226Shunt = 0x01,
    kIna226Bus = 0x02,
    kVshunt = 0x04,       // INA228 / INA237
    kVbus = 0x05,
    kMfgId = 0x3E,        // INA228/INA237 manufacturer ID (INA237 reads 0x5449 "TI")
    kDieId = 0x3F,        // INA228: 0x228x
    kIna226DieId = 0xFF,  // INA226: 0x226x
};

constexpr std::uint16_t kIdTi = 0x5449;

// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    bool fast_valid{};
    bool fast{};   // transition capture's fast VBUS mode is on
    bool restore{};
    std::uint8_t settle_ms{};   // reads fail until more than this has passed since cfg_ms; 0 = settled
    std::uint16_t die_id{};
    std::int32_t fast_raw{};    // VBUS of the latest sample, not averaged
    std::int32_t raw_ma{};      // forward current of the latest sample, not averaged, no dead band
    std::uint32_t last_probe_ms{};
    std::uint32_t init_ms{};
    std::uint32_t cfg_ms{};
    std::uint32_t sample_ms{};  // when raw_ma and fast_raw were read
    Chip chip = Chip::None;
    Average avg_v{}, avg_i{};
};
constinit ModuleState g_st;
smoothing::Readout g_disp;  // One Euro filters behind read_display()
// Leaving the fast mode (INA226 / INA237: 1 -> 16 averages). On the INA226 a config write that lands as a conversion ends can
// publish that one sample divided by the new 16 (soak 2026-12-04: 313 mV read on a 5.0 V bus right after a transcap freeze),
// and the register keeps it until the next full period of the new setup; the INA237 / INA228 get the same care. So fast_end()
// only asks (g_st.restore); poll() writes the normal setup right after its own reads, and the next poll, a loop period (20 ms)
// later, finds a complete average. A read off that cadence within the settle time of the write fails like a bus error (the
// caller keeps its last value).
constexpr std::uint8_t kSettleMs = 6;         // > 16 x 2 x 154 us (INA226 max) and 4.8 ms (INA237), + the pair in flight
constexpr std::uint8_t kSettle228Ms = 10;     // > 2 x 4.12 ms
// Entering it, INA228 / INA237: the registers keep the old average until the first fast pair is done, 0.3 ms after the write;
// more than 1 tick is at least 1 ms. The INA226 reads on: its 0.28 ms is about one bus transaction.
constexpr std::uint8_t kEnterMs = 1;

// The one register per chip that holds conversion times and averaging, normal and fast. INA228 / INA237 ADC_CONFIG, one
// layout: MODE 0xB (continuous shunt + bus) | VBUSCT | VSHCT | VTCT | AVG.
constexpr std::uint16_t kIna226Normal = 0x4407;   // 16 averages, 140 us: 4.48 ms a value
constexpr std::uint16_t kIna226Fast = 0x0007;     // 1 average, 140 us: 0.28 ms
constexpr std::uint16_t kIna228Normal = 0xBFF8;   // 1 average, 4120 us: 8.24 ms
constexpr std::uint16_t kIna237Normal = 0xB492;   // 16 averages, 150 us: 4.8 ms
constexpr std::uint16_t kTiFast = 0xB490;         // 1 average, 150 us: 0.30 ms (INA228: untested, no unit)

bool read16(std::uint8_t reg, std::uint16_t& out) {
    std::uint8_t b[2];
    if (!i2c::read(i2c::Bus::Ina, kI2cAddr, reg, b)) return false;
    out = static_cast<std::uint16_t>(b[0] << 8 | b[1]);
    return true;
}

bool write16(std::uint8_t reg, std::uint16_t val) {
    const std::uint8_t b[2] = {std::uint8_t(val >> 8), std::uint8_t(val)};
    return i2c::write(i2c::Bus::Ina, kI2cAddr, reg, b);
}

// Big-endian 2- or 3-byte register.
bool read_reg(Chip chip, std::uint8_t reg, std::uint32_t& out) {
    if (g_st.settle_ms) {
        if (systick::millis() - g_st.cfg_ms <= g_st.settle_ms) return false;
        g_st.settle_ms = 0;
    }
    std::uint8_t b[3];
    const std::size_t n = static_cast<std::size_t>(reg_bytes(chip));
    if (!i2c::read(i2c::Bus::Ina, kI2cAddr, reg, {b, n})) return false;
    out = n == 3 ? std::uint32_t{b[0]} << 16 | std::uint32_t{b[1]} << 8 | b[2]
                 : std::uint32_t{b[0]} << 8 | b[1];
    return true;
}

bool write_adc(Chip chip, bool fast) {
    if (chip == Chip::Ina226) return write16(kConfig, fast ? kIna226Fast : kIna226Normal);
    return write16(kAdcConfig, fast ? kTiFast : chip == Chip::Ina228 ? kIna228Normal : kIna237Normal);
}

void settle(std::uint8_t ms) {
    g_st.settle_ms = ms;
    g_st.cfg_ms = systick::millis();
}

bool chip_setup(Chip chip) {
    switch (chip) {
    case Chip::Ina228:
        return write16(kConfig, 0x0010)        // ADCRANGE = 1, +-40.96 mV
            && write_adc(chip, false);
    case Chip::Ina237:
        if (!write16(kConfig, 0x8000)) return false;  // reset
        systick::delay_ms(25);   // real ms; 10 nominal was ~27 real
        return write16(kConfig, 0x0010)        // ADCRANGE = 1
            && write_adc(chip, false);
    case Chip::Ina226:
        return write16(kConfig, 0x8000)        // reset
            && write_adc(chip, false);
    default:
        return false;
    }
}

bool detect() {
    std::uint16_t id;
    Chip found = Chip::None;
    if (read16(kDieId, id) && (id >> 4) == 0x0228) found = Chip::Ina228;
    else if (read16(kIna226DieId, id) && (id >> 4) == 0x0226) found = Chip::Ina226;
    else if (read16(kMfgId, id) && id == kIdTi) found = Chip::Ina237;
    if (found == Chip::None || !chip_setup(found)) return false;

    g_st.chip = found;
    g_st.fast = g_st.restore = false;
    g_st.settle_ms = 0;
    g_st.die_id = id;
    g_st.avg_v.reset();
    g_st.avg_i.reset();
    g_disp.reset();
    g_st.fast_valid = false;
    K2LOG("[PWR] detected %s id=%X\n", name(found), static_cast<unsigned>(id));
    return true;
}

}  // namespace

bool init() {
    g_st.chip = Chip::None;
    g_st.init_ms = g_st.last_probe_ms = systick::millis();
    if (detect()) return true;
    K2LOG("[PWR] no INA228/INA226/INA237 at 0x40\n");
    return false;
}

Chip chip() { return g_st.chip; }

std::int32_t max_vbus_mv() { return max_vbus_mv(g_st.chip); }
std::int32_t max_request_mv() { return max_request_mv(g_st.chip); }

void poll() {
    if (g_st.chip == Chip::None) {
        const std::uint32_t now = systick::millis();
        if (now - g_st.last_probe_ms >= probe_period_ms(now - g_st.init_ms)) {
            g_st.last_probe_ms = now;
            detect();
        }
        return;
    }
    const bool ina226 = g_st.chip == Chip::Ina226;
    std::uint32_t reg_i, reg_v;
    if (!read_reg(g_st.chip, ina226 ? kIna226Shunt : kVshunt, reg_i) ||
        !read_reg(g_st.chip, ina226 ? kIna226Bus : kVbus, reg_v))
        return;  // a failed sample is skipped; the window keeps the old values
    if (g_st.restore) {   // after the reads (still the fast setup's, valid): see g_st.restore
        g_st.restore = false;
        write_adc(g_st.chip, false);
        settle(g_st.chip == Chip::Ina228 ? kSettle228Ms : kSettleMs);
    }
    g_st.avg_i.push(align_shunt(g_st.chip, reg_i));
    g_st.avg_v.push(align_vbus(g_st.chip, reg_v));
    g_st.fast_raw = align_vbus(g_st.chip, reg_v);
    g_st.raw_ma = forward_ma(raw_to_ma(g_st.chip, align_shunt(g_st.chip, reg_i)));
    g_st.sample_ms = systick::millis();
    g_disp.push(raw_to_mv(g_st.chip, g_st.fast_raw), g_st.raw_ma, g_st.sample_ms);
    g_st.fast_valid = true;
}

std::optional<Metrics> sample_now() {
    if (g_st.chip == Chip::None) return std::nullopt;
    const bool ina226 = g_st.chip == Chip::Ina226;
    std::uint32_t reg_i, reg_v;
    if (!read_reg(g_st.chip, ina226 ? kIna226Shunt : kVshunt, reg_i) ||
        !read_reg(g_st.chip, ina226 ? kIna226Bus : kVbus, reg_v))
        return std::nullopt;
    const std::int32_t vbus_mv = raw_to_mv(g_st.chip, align_vbus(g_st.chip, reg_v));
    const std::int32_t current_ma = forward_ma(raw_to_ma(g_st.chip, align_shunt(g_st.chip, reg_i)));
    return Metrics{g_st.die_id, vbus_mv, current_ma, mw(vbus_mv, current_ma), flow_of(current_ma)};
}

bool fast_begin() {
    if (g_st.chip == Chip::None) return false;
    // A restore still pending: the chip never left the fast setup.
    if (!g_st.fast && !g_st.restore) {
        if (!write_adc(g_st.chip, true)) return false;
        if (g_st.chip != Chip::Ina226) settle(kEnterMs);
    }
    g_st.fast = true;
    g_st.restore = false;
    return true;
}

void fast_end() {
    if (!g_st.fast) return;
    g_st.fast = false;
    g_st.restore = true;
}

bool fast_active() { return g_st.fast; }

bool fast_vbus_mv(std::int32_t& mv) {
    if (g_st.chip == Chip::None) return false;
    std::uint32_t reg_v;
    if (!read_reg(g_st.chip, g_st.chip == Chip::Ina226 ? kIna226Bus : kVbus, reg_v)) return false;
    mv = raw_to_mv(g_st.chip, align_vbus(g_st.chip, reg_v));
    return true;
}

void restart_average() {
    if (g_st.chip == Chip::None) return;
    const bool ina226 = g_st.chip == Chip::Ina226;
    std::uint32_t reg_i, reg_v;
    if (!read_reg(g_st.chip, ina226 ? kIna226Shunt : kVshunt, reg_i) ||
        !read_reg(g_st.chip, ina226 ? kIna226Bus : kVbus, reg_v))
        return;
    g_st.avg_i.restart(align_shunt(g_st.chip, reg_i));
    g_st.avg_v.restart(align_vbus(g_st.chip, reg_v));
    g_st.fast_raw = align_vbus(g_st.chip, reg_v);
    g_st.raw_ma = forward_ma(raw_to_ma(g_st.chip, align_shunt(g_st.chip, reg_i)));
    g_disp.reset();   // the display restarts from this direct reading too
    g_st.sample_ms = systick::millis();
    g_disp.push(raw_to_mv(g_st.chip, g_st.fast_raw), g_st.raw_ma, g_st.sample_ms);
    g_st.fast_valid = true;
}

std::optional<std::int32_t> vbus_fast_mv() {
    if (g_st.chip == Chip::None || !g_st.fast_valid) return std::nullopt;
    return raw_to_mv(g_st.chip, g_st.fast_raw);
}

std::optional<Metrics> read() {
    if (g_st.chip == Chip::None || g_st.avg_v.count() == 0) return std::nullopt;
    const std::int32_t vbus_mv = raw_to_mv(g_st.chip, g_st.avg_v.mean());
    const std::int32_t current_ma = apply_deadband(forward_ma(raw_to_ma(g_st.chip, g_st.avg_i.mean())));
    return Metrics{g_st.die_id, vbus_mv, current_ma, mw(vbus_mv, current_ma), flow_of(current_ma)};
}

namespace {
Metrics metrics_of(std::int32_t vbus_mv, std::int32_t forward_current_ma) {
    const std::int32_t current_ma = apply_deadband(forward_current_ma);
    return Metrics{g_st.die_id, vbus_mv, current_ma, mw(vbus_mv, current_ma), flow_of(current_ma)};
}
}  // namespace

std::optional<Metrics> read_display() {
    if (g_st.chip == Chip::None || !g_st.fast_valid) return std::nullopt;
    return metrics_of(g_disp.vbus_mv(), g_disp.current_ma());
}

std::optional<Metrics> read_raw() {
    if (g_st.chip == Chip::None || !g_st.fast_valid) return std::nullopt;
    return metrics_of(raw_to_mv(g_st.chip, g_st.fast_raw), g_st.raw_ma);
}

bool fresh(std::uint32_t now_ms) { return g_st.chip != Chip::None && g_st.fast_valid && static_cast<std::int32_t>(now_ms - g_st.sample_ms) < static_cast<std::int32_t>(kFreshMs); }

void set_smoothing(smoothing::Preset preset) { g_disp.set(preset); }

smoothing::Preset smoothing_preset() { return g_disp.preset(); }

}  // namespace k2::power
