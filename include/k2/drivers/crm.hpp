// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Clock tree bring-up: 8 MHz HEXT (HICK fallback) -> PLL -> 240 MHz SYSCLK.
#pragma once
#include <cstdint>

namespace k2::crm {

// The AHB divider: HCLK = 240 MHz / n. The bus and ADC dividers move with it (bus_cfg), so the peripherals keep their clocks:
//   n   HCLK   APB1 = APB2   ADC   timers
//   1   240    /2  120       /8 15   240 (a timer on a divided bus runs at twice the bus clock)
//   2   120    /1  120       /8 15   120 (on an undivided bus: the bus clock)
//   4    60    /1   60       /4 15    60
//   8    30    /1   30       /2 15    30
// The timer clock is HCLK in every row. The USB core's 48 MHz comes from the PLL through USBDIV and does not move with it.
// Valid dividers are 1, 2, 4 and 8. /16 would leave APB1 at 15 MHz, but the SPI and the ADC could not keep their rates and
// nothing asks for it.
inline constexpr std::uint32_t kHclkFullHz = 240'000'000;
constexpr bool hclk_div_valid(unsigned n) { return n == 1 || n == 2 || n == 4 || n == 8; }
constexpr unsigned ahbdiv_code(unsigned n) { return n == 1 ? 0u : n == 2 ? 8u : n == 4 ? 9u : 10u; }   // CFG bits 7:4
constexpr std::uint32_t hclk_hz_for(unsigned n) { return kHclkFullHz / n; }
constexpr std::uint32_t apb1_hz_for(unsigned n) { return hclk_hz_for(n) / (n == 1 ? 2 : 1); }
constexpr unsigned adc_div_for(unsigned n) { return n <= 2 ? 8u : n == 4 ? 4u : 2u; }
// CFG with the APB1 (10:8), APB2 (13:11) and ADC (15:14, code n / 2 - 1) fields of divider n; every other bit as it was.
constexpr std::uint32_t kBusCfgMask = 0xFF00;
constexpr std::uint32_t bus_cfg(std::uint32_t cfg, unsigned n) {
    return (cfg & ~kBusCfgMask) | (n == 1 ? 0x2400u : 0u) | (adc_div_for(n) / 2 - 1) << 14;
}
constexpr std::uint32_t timer_hz_for(unsigned n) { return hclk_hz_for(n); }

// The single source of truth for the divider: every driver that derives a rate from the core, bus or timer clock reads
// these (or registers a listener, below) instead of assuming 240 / 120 MHz.
std::uint8_t hclk_div();
std::uint32_t hclk_hz();
std::uint32_t apb1_hz();
std::uint32_t timer_hz();

// Switch the AHB divider (1, 2, 4 or 8; false for anything else, true when already there). SysTick is re-programmed in
// the same step, aligned to a millisecond edge (the call waits for it, up to 1 ms), so millis(), micros() and ticks() keep
// running in real time, and systick::cycles() goes on without a jump; then every listener runs once. No bus runs above its
// 240 MHz-table clock on the way. Call it from the main loop with interrupts enabled. It does not check what is running: a
// one-shot, a load pulse, a UART frame and the LCD stream (lcd::finish()) must be idle (the glue, src/core/idle_hw.cpp).
bool set_hclk_div(std::uint8_t n);

// A driver that programmed a clock-derived value (timer prescaler, baud divisor) registers a function that re-programs it
// from the new divider. Up to kMaxListeners; registering the same function twice is a no-op.
inline constexpr unsigned kMaxListeners = 6;
using Listener = void (*)();
void on_hclk_change(Listener fn);

// "240 MHz before the next line": a driver calls it ahead of its first edge on a wire it times in core cycles (dpdm, uart2, load).
// The clock glue registers the function that raises it; without one the clock is at 240 MHz anyway.
void on_full_clock(Listener fn);
void full_clock();

// Run once, first thing in main(). Leaves SYSCLK 240 MHz, APB2 120 MHz, APB1 120 MHz.
void init();

// Which crystal-or-not the PLL runs from, as init() found it. Never silent: a board whose 8 MHz crystal does not start
// falls back to HICK/2 and its clock is only as good as the internal oscillator (a few thousand ppm).
enum class ClockSrc : std::uint8_t { Unknown = 0, Hext = 1, Hick = 2 };   // Unknown: init() has not run (also the wire value 0)
inline constexpr std::uint16_t kHextTries = 0x3000;   // the stability-flag polls init() allows before it gives up on HEXT
ClockSrc clock_src();
// Failed HEXTSTBL polls before the crystal reported stable (0 = stable at the first read); kHextTries when it never did.
std::uint16_t hext_wait();

// Undo everything the app changed in the clock/USB-clock registers so a system reset hands the
// bootloader the state it saw at power-on: SYSCLK back on HICK, PLL and HEXT off, bus
// dividers and USBDIV cleared, the HICK-to-USB gates (MISC1 bit 25, MISC2 bit 8) closed, ACC
// off with its limits cleared, USB clock off, HICK trim/calibration bits restored to what init()
// found at entry. Call with interrupts off, after usb::detach(); nothing may depend on the
// 240 MHz clock afterwards (delays, USB, LCD). Bounded waits, no hang.
void deinit();

}  // namespace k2::crm

