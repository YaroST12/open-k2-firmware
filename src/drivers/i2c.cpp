// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Bit-banged I2C, see k2/drivers/i2c.hpp. Timing is by busy loops, not peripherals, because the
// board routes both buses to pins without a hardware I2C function.
#include "k2/drivers/i2c.hpp"

#include "k2/core/hot.h"
#include "k2/drivers/i2c_retry.hpp"
#include "k2/drivers/i2c_timing.hpp"
#include "k2/drivers/pins.hpp"
#include "k2/drivers/regs.hpp"
#include "k2/drivers/systick.hpp"

namespace k2::i2c {

namespace {

using namespace reg;
namespace p = pins;

struct Lines {
    Pin scl, sda;
    bool open_drain;  // true: Fusb (slave may stretch SCL, SDA never leaves output mode)
};
constexpr Lines kLines[] = {
    {p::fusb_scl, p::fusb_sda, true},
    {p::ina_scl, p::ina_sda, false},
};
constexpr const Lines& lines(Bus b) { return kLines[static_cast<unsigned>(b)]; }

Stats g_stats[2];
FusbSpeed g_fusb_speed = FusbSpeed::Unchecked;   // Slow: the old timing (the FUSB302 driver's boot check sets it, or init() when the DWT does not count)

// Core cycle counter (DWT): the Fusb bit delay is measured in real cycles, not counted in loop passes.
constexpr std::uintptr_t kDemcr = 0xE000EDFC, kDwtCtrl = 0xE0001000, kDwtCyccnt = 0xE0001004;
K2_HOT inline std::uint32_t cyc() { return *reinterpret_cast<volatile std::uint32_t*>(kDwtCyccnt); }
K2_HOT void count(std::uint16_t& c) { if (c != 0xFFFFu) c++; }

// Half-bit delay. Ina: SysTick-timed 2 us (~200 kHz). Fusb: at least timing::kHalfBitCycles core cycles (i2c_timing.hpp proves
// it meets the chip's 1 MHz fast-mode-plus limits); slow fallback: the old 30-pass nop loop.
K2_HOT void half_bit(Bus bus) {
    if (bus == Bus::Ina) {
        const std::uint32_t start = systick::ticks();
        constexpr std::uint32_t kHalfBitTicks = 2 * (systick::kSysclkHz / 1'000'000);
        while (systick::ticks() - start < kHalfBitTicks) {}
        return;
    }
    if (g_fusb_speed == FusbSpeed::Slow) {
        for (volatile int i = 0; i < int(timing::kSlowPasses); i++) __asm volatile("nop");
        return;
    }
    const std::uint32_t start = cyc();
    while (cyc() - start < timing::kHalfBitCycles) {}
}

K2_HOT void scl_high_stretch(Bus bus) {
    const Lines& l = lines(bus);
    l.scl.set();
    if (!l.open_drain) return;  // push-pull SCL cannot be stretched
    std::uint32_t timeout = 1000;
    while (!l.scl.read() && --timeout) __asm volatile("nop");
    if (timeout == 0) count(g_stats[static_cast<unsigned>(bus)].stretch_timeouts);
}

// Ina only: SDA is a push-pull output; to read or to receive an ACK it becomes an input with
// pull-up (ODR=1 selects it, set first so the line never glitches low). Back to output keeps
// ODR=1, so the line stays high.
K2_HOT void sda_to_input(Bus bus) {
    if (bus != Bus::Ina) return;
    lines(bus).sda.pull_up();
}
K2_HOT void sda_to_output(Bus bus) {
    if (bus != Bus::Ina) return;
    lines(bus).sda.mode(Mode::OutPp50);
}

K2_HOT void start(Bus bus) {
    const Lines& l = lines(bus);
    l.sda.set();
    scl_high_stretch(bus);
    half_bit(bus);
    l.sda.clear();
    half_bit(bus);
    l.scl.clear();
    half_bit(bus);
}

K2_HOT void stop(Bus bus) {
    const Lines& l = lines(bus);
    l.sda.clear();
    half_bit(bus);
    scl_high_stretch(bus);
    half_bit(bus);
    l.sda.set();
    half_bit(bus);
}

// Clock one byte out MSB first; returns true when the slave ACKs.
K2_HOT bool write_byte(Bus bus, std::uint8_t byte) {
    const Lines& l = lines(bus);
    for (int i = 7; i >= 0; i--) {
        l.sda.write(byte & (1 << i));
        half_bit(bus);
        scl_high_stretch(bus);
        half_bit(bus);
        l.scl.clear();
    }
    l.sda.set();  // release SDA for the ACK bit
    sda_to_input(bus);
    half_bit(bus);
    scl_high_stretch(bus);
    half_bit(bus);
    const bool ack = !l.sda.read();
    l.scl.clear();
    half_bit(bus);
    sda_to_output(bus);
    return ack;
}

K2_HOT std::uint8_t read_byte(Bus bus, bool ack) {
    const Lines& l = lines(bus);
    std::uint8_t byte = 0;
    l.sda.set();
    sda_to_input(bus);
    for (int i = 7; i >= 0; i--) {
        half_bit(bus);
        scl_high_stretch(bus);
        half_bit(bus);
        if (l.sda.read()) byte |= 1 << i;
        l.scl.clear();
    }
    sda_to_output(bus);
    l.sda.write(!ack);  // ACK = SDA low, NACK = high
    half_bit(bus);
    scl_high_stretch(bus);
    half_bit(bus);
    l.scl.clear();
    l.sda.set();
    half_bit(bus);
    return byte;
}

// Send "addr+W, reg" after a START. Caller issues STOP on failure.
K2_HOT bool select_register(Bus bus, std::uint8_t dev, std::uint8_t reg) {
    start(bus);
    return write_byte(bus, dev << 1) && write_byte(bus, reg);
}

}  // namespace

// Bus recovery: 9 SCL pulses with SDA released, then START-less STOP.
void recover(Bus bus) {
    const Lines& l = lines(bus);
    if (bus == Bus::Fusb) l.sda.set(); else sda_to_input(bus);
    for (int i = 0; i < 9; i++) {
        l.scl.clear();
        half_bit(bus);
        l.scl.set();
        half_bit(bus);
    }
    l.scl.clear();
    if (bus == Bus::Ina) sda_to_output(bus); else half_bit(bus);
    l.sda.clear();
    half_bit(bus);
    l.scl.set();
    half_bit(bus);
    l.sda.set();
    half_bit(bus);
}

void init() {
    crm().APB2EN |= Crm::APB2EN_GPIOA | Crm::APB2EN_GPIOB;
    *reinterpret_cast<volatile std::uint32_t*>(kDemcr) |= 1u << 24;   // TRCENA
    *reinterpret_cast<volatile std::uint32_t*>(kDwtCtrl) |= 1u;       // CYCCNTENA
    const std::uint32_t a = cyc();
    for (volatile int i = 0; i < 16; i++) {}
    if (cyc() == a) g_fusb_speed = FusbSpeed::Slow;   // a counter that does not run would hang every delay: keep the old loop

    // PB14 (BACK button) is not touched here: Pin::mode only rewrites its own nibble.
    for (const Pin& pin : {p::ina_scl, p::ina_sda}) pin.mode(Mode::OutPp50);
    p::fusb_scl.mode(Mode::OutOd50);
    p::fusb_sda.mode(Mode::OutOd50);
    p::fusb_int.mode(Mode::InPull);

    // Idle levels: both buses high, FUSB INT_N pull-up (ODR=1).
    for (const Pin& pin : {p::ina_scl, p::ina_sda, p::fusb_scl, p::fusb_sda, p::fusb_int}) pin.set();

    recover(Bus::Fusb);
    recover(Bus::Ina);
}

namespace {
using retry::Phase;

// Tell the chip's bus-free time (datasheet Table 14 tBUF) has passed after the STOP: two delays are at least that (i2c_timing.hpp).
K2_HOT void bus_free(Bus bus) { half_bit(bus); half_bit(bus); }

K2_HOT Phase write_once(Bus bus, std::uint8_t dev, std::uint8_t reg, std::span<const std::uint8_t> data) {
    Phase ph = select_register(bus, dev, reg) ? Phase::Ok : Phase::Setup;
    for (std::size_t i = 0; ph == Phase::Ok && i < data.size(); i++) if (!write_byte(bus, data[i])) ph = Phase::Data;
    stop(bus);
    return ph;
}

// A NAK of the address+R byte also comes before any data byte: the register pointer was only set, nothing was read or popped.
K2_HOT Phase read_once(Bus bus, std::uint8_t dev, std::uint8_t reg, std::span<std::uint8_t> out) {
    Phase ph = Phase::Ok;
    if (!select_register(bus, dev, reg)) ph = Phase::Setup;
    else {
        start(bus);  // repeated start
        if (!write_byte(bus, (dev << 1) | 1)) ph = Phase::Setup;
    }
    for (std::size_t i = 0; ph == Phase::Ok && i < out.size(); i++) out[i] = read_byte(bus, i + 1 < out.size());
    stop(bus);
    return ph;
}
}  // namespace

K2_HOT bool write(Bus bus, std::uint8_t dev, std::uint8_t reg, std::span<const std::uint8_t> data) {
    return retry::run(g_stats[static_cast<unsigned>(bus)], bus == Bus::Fusb,
                      [&] { return write_once(bus, dev, reg, data); }, [&] { bus_free(bus); });
}

K2_HOT bool read(Bus bus, std::uint8_t dev, std::uint8_t reg, std::span<std::uint8_t> out) {
    return retry::run(g_stats[static_cast<unsigned>(bus)], bus == Bus::Fusb,
                      [&] { return read_once(bus, dev, reg, out); }, [&] { bus_free(bus); });
}

Stats stats(Bus bus) { return g_stats[static_cast<unsigned>(bus)]; }
void set_fusb_speed(FusbSpeed s) { g_fusb_speed = s; }
FusbSpeed fusb_speed() { return g_fusb_speed; }

// Cold: the EEPROM lab access only (K2_EEPROM_READ, and the acknowledge polling of K2_EEPROM_CAL_CLEAR). Unused, the linker drops them.
bool probe(Bus bus, std::uint8_t dev) {
    start(bus);
    const bool ack = write_byte(bus, dev << 1);
    stop(bus);
    return ack;
}

bool read_word(Bus bus, std::uint8_t dev, std::span<const std::uint8_t> word, std::span<std::uint8_t> out) {
    start(bus);
    bool ok = write_byte(bus, dev << 1);
    for (std::size_t i = 0; ok && i < word.size(); i++) ok = write_byte(bus, word[i]);
    if (ok) {
        start(bus);  // repeated start
        ok = write_byte(bus, (dev << 1) | 1);
    }
    for (std::size_t i = 0; ok && i < out.size(); i++) out[i] = read_byte(bus, i + 1 < out.size());
    stop(bus);
    return ok;
}

}  // namespace k2::i2c
