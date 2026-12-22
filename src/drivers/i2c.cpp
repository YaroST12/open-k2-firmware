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

static_assert(p::fusb_scl.port == Port::B && p::fusb_sda.port == Port::B &&
              p::ina_scl.port == Port::B && p::ina_sda.port == Port::B,
              "fast I2C loops assume all bus pins are on GPIOB");

struct Lines {
    Pin scl, sda;
    bool open_drain;  // true: Fusb (slave may stretch SCL, SDA never leaves output mode)
};
constexpr Lines kLines[] = {
    {p::fusb_scl, p::fusb_sda, true},
    {p::ina_scl, p::ina_sda, false},
};
constexpr const Lines& lines(Bus b) { return kLines[static_cast<unsigned>(b)]; }

struct ModuleState {
    Stats stats[2]{};
    FusbSpeed fusb_speed = FusbSpeed::Unchecked;  // Slow: the old timing (boot check or DWT dead)
    bool dwt_ok = false;
};
constinit ModuleState g_st;

// Core cycle counter (DWT): both buses measure bit delays in real cycles, falling back to ticks()/nops if DWT is off.
constexpr std::uintptr_t kDemcr = 0xE000EDFC, kDwtCtrl = 0xE0001000, kDwtCyccnt = 0xE0001004;
inline std::uint32_t cyc() { return *reinterpret_cast<volatile std::uint32_t*>(kDwtCyccnt); }
void count(std::uint16_t& c) { if (c != 0xFFFFu) c++; }
#ifdef K2_HOST_PINS
constexpr std::uint32_t at_clock(std::uint32_t full) { return full; }
#else
inline std::uint32_t at_clock(std::uint32_t full) { return timing::cycles_at(full, systick::div()); }   // the AHB divider in force
#endif

[[gnu::noinline]] void half_bit_slow(Bus bus) {
    if (bus == Bus::Ina) {
        const std::uint32_t start = systick::ticks();
        constexpr std::uint32_t kHalfBitTicks = 2 * (systick::kSysclkHz / 1'000'000);
        while (systick::ticks() - start < kHalfBitTicks) {}
        return;
    }
    for (volatile int i = 0; i < int(timing::kSlowPasses); i++) __asm volatile("nop");
}

// Half-bit delay (used by recover() and bus_free()). Ina: 2 us on DWT cyc() (~200 kHz). Fusb: kHalfBitCycles (1 MHz Fm+).
void half_bit(Bus bus) {
    if (bus == Bus::Ina) {
        if (!g_st.dwt_ok) [[unlikely]] { half_bit_slow(bus); return; }
        const std::uint32_t start = cyc();
        const std::uint32_t n = at_clock(timing::kInaHalfBitCycles);
        while (cyc() - start < n) {}
        return;
    }
    if (g_st.fusb_speed == FusbSpeed::Slow) [[unlikely]] { half_bit_slow(bus); return; }
    const std::uint32_t n = at_clock(timing::kHalfBitCycles), start = cyc();
    while (cyc() - start < n) {}
}

[[gnu::noinline]] void count_stretch_timeout(Bus bus) {
    count(g_st.stats[static_cast<unsigned>(bus)].stretch_timeouts);
}

// Ina only: SDA is a push-pull output; to read or to receive an ACK it becomes an input with
// pull-up (ODR=1 selects it, set first so the line never glitches low). Back to output keeps
// ODR=1, so the line stays high.
void sda_to_input(Bus bus) {
    if (bus != Bus::Ina) return;
    lines(bus).sda.pull_up();
}
void sda_to_output(Bus bus) {
    if (bus != Bus::Ina) return;
    lines(bus).sda.mode(Mode::OutPp50);
}

struct BusCtx {
    Bus bus;
    bool ina;
    bool use_dwt;
    std::uint32_t scl;
    std::uint32_t sda;
    std::uint32_t stretch;
    std::uint32_t low_cyc;
    std::uint32_t high_cyc;
#ifndef K2_HOST_PINS
    Gpio& port;
    volatile std::uint32_t* cyccnt;
#endif

    [[gnu::always_inline]] static BusCtx make(Bus b) {
        const bool is_ina = (b == Bus::Ina);
        const std::uint32_t scl_m = is_ina ? p::ina_scl.mask() : p::fusb_scl.mask();
        const std::uint32_t sda_m = is_ina ? p::ina_sda.mask() : p::fusb_sda.mask();
        return {
            b,
            is_ina,
            is_ina ? g_st.dwt_ok : (g_st.fusb_speed != FusbSpeed::Slow),
            scl_m,
            sda_m,
            is_ina ? 0u : scl_m,
            at_clock(is_ina ? timing::kInaLowCycles : timing::kLowCycles),
            at_clock(is_ina ? timing::kInaHighCycles : timing::kHighCycles),
#ifndef K2_HOST_PINS
            gpio(Port::B),
            reinterpret_cast<volatile std::uint32_t*>(kDwtCyccnt),
#endif
        };
    }

    [[gnu::always_inline]] void wait_cyc(std::uint32_t cycles) const {
#ifdef K2_HOST_PINS
        (void)cycles;
        half_bit(bus);
#else
        if (!use_dwt) [[unlikely]] { half_bit_slow(bus); return; }
        const std::uint32_t t0 = *cyccnt;
        while (*cyccnt - t0 < cycles) {}
#endif
    }

    [[gnu::always_inline]] void scl_high() const {
#ifdef K2_HOST_PINS
        const Lines& l = lines(bus);
        l.scl.set();
        if (!l.open_drain) return;
        std::uint32_t timeout = 1000;
        while (!l.scl.read() && --timeout) __asm volatile("nop");
        if (timeout == 0) count_stretch_timeout(bus);
#else
        port.BSRR = scl;
        if (stretch) {
            if (!(port.IDR & scl)) {
                std::uint32_t timeout = 1000;
                while (!(port.IDR & scl) && --timeout) {}
                if (timeout == 0) count_stretch_timeout(bus);
            }
        }
#endif
    }

    [[gnu::always_inline]] void sda_set() const {
#ifdef K2_HOST_PINS
        lines(bus).sda.set();
#else
        port.BSRR = sda;
#endif
    }
    [[gnu::always_inline]] void sda_clear() const {
#ifdef K2_HOST_PINS
        lines(bus).sda.clear();
#else
        port.BRR = sda;
#endif
    }
    [[gnu::always_inline]] void sda_write(bool high) const {
        if (high) sda_set(); else sda_clear();
    }
    [[gnu::always_inline]] bool sda_read() const {
#ifdef K2_HOST_PINS
        return lines(bus).sda.read();
#else
        return (port.IDR & sda) != 0;
#endif
    }
    [[gnu::always_inline]] void scl_clear() const {
#ifdef K2_HOST_PINS
        lines(bus).scl.clear();
#else
        port.BRR = scl;
#endif
    }
};

void start(Bus bus) {
    const BusCtx c = BusCtx::make(bus);
    c.sda_set();
    c.scl_high();
    c.wait_cyc(c.high_cyc);
    c.sda_clear();
    c.wait_cyc(c.high_cyc);
    c.scl_clear();
}

void stop(Bus bus) {
    const BusCtx c = BusCtx::make(bus);
    c.sda_clear();
    c.wait_cyc(c.low_cyc);
    c.scl_high();
    c.wait_cyc(c.high_cyc);
    c.sda_set();
    c.wait_cyc(c.high_cyc);
}

// Clock one byte out MSB first; returns true when the slave ACKs.
bool write_byte(Bus bus, std::uint8_t byte) {
    const BusCtx c = BusCtx::make(bus);
    for (int i = 7; i >= 0; i--) {
        c.sda_write((byte >> i) & 1u);
        c.wait_cyc(c.low_cyc);
        c.scl_high();
        c.wait_cyc(c.high_cyc);
        c.scl_clear();
    }
    c.sda_set();  // release SDA for the ACK bit
    if (c.ina) p::ina_sda.pull_up();
    c.wait_cyc(c.low_cyc);
    c.scl_high();
    c.wait_cyc(c.high_cyc);
    const bool ack = !c.sda_read();
    c.scl_clear();
    c.wait_cyc(c.low_cyc);
    if (c.ina) p::ina_sda.mode(Mode::OutPp50);
    return ack;
}

std::uint8_t read_byte(Bus bus, bool ack) {
    const BusCtx c = BusCtx::make(bus);
    std::uint8_t byte = 0;
    c.sda_set();
    if (c.ina) p::ina_sda.pull_up();
    for (int i = 7; i >= 0; i--) {
        c.wait_cyc(c.low_cyc);
        c.scl_high();
        c.wait_cyc(c.high_cyc);
        if (c.sda_read()) byte |= static_cast<std::uint8_t>(1u << i);
        c.scl_clear();
    }
    if (c.ina) p::ina_sda.mode(Mode::OutPp50);
    c.sda_write(!ack);  // ACK = SDA low, NACK = high
    c.wait_cyc(c.low_cyc);
    c.scl_high();
    c.wait_cyc(c.high_cyc);
    c.scl_clear();
    c.sda_set();
    c.wait_cyc(c.low_cyc);
    return byte;
}

// Send "addr+W, reg" after a START. Caller issues STOP on failure.
bool select_register(Bus bus, std::uint8_t dev, std::uint8_t reg) {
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
    g_st.dwt_ok = cyc() != a;
    if (!g_st.dwt_ok) g_st.fusb_speed = FusbSpeed::Slow;   // a counter that does not run would hang every delay: keep the old loop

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
void bus_free(Bus bus) { half_bit(bus); half_bit(bus); }

Phase write_once(Bus bus, std::uint8_t dev, std::uint8_t reg, std::span<const std::uint8_t> data) {
    Phase ph = select_register(bus, dev, reg) ? Phase::Ok : Phase::Setup;
    for (std::size_t i = 0; ph == Phase::Ok && i < data.size(); i++) if (!write_byte(bus, data[i])) ph = Phase::Data;
    stop(bus);
    return ph;
}

// A NAK of the address+R byte also comes before any data byte: the register pointer was only set, nothing was read or popped.
Phase read_once(Bus bus, std::uint8_t dev, std::uint8_t reg, std::span<std::uint8_t> out) {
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

bool write(Bus bus, std::uint8_t dev, std::uint8_t reg, std::span<const std::uint8_t> data) {
    return retry::run(g_st.stats[static_cast<unsigned>(bus)], bus == Bus::Fusb,
                      [&] { return write_once(bus, dev, reg, data); }, [&] { bus_free(bus); });
}

[[gnu::noipa]] bool read(Bus bus, std::uint8_t dev, std::uint8_t reg, std::span<std::uint8_t> out) {
    return retry::run(g_st.stats[static_cast<unsigned>(bus)], bus == Bus::Fusb,
                      [&] { return read_once(bus, dev, reg, out); }, [&] { bus_free(bus); });
}

Stats stats(Bus bus) { return g_st.stats[static_cast<unsigned>(bus)]; }
void set_fusb_speed(FusbSpeed s) { g_st.fusb_speed = s; }
FusbSpeed fusb_speed() { return g_st.fusb_speed; }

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
