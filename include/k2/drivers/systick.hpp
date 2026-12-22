// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// 1 ms SysTick time base and busy-wait delays.
#pragma once
#include <cstdint>

namespace k2::systick {

inline constexpr std::uint32_t kSysclkHz = 240'000'000;
inline constexpr std::uint32_t kReload = kSysclkHz / 1000;  // ticks per millisecond

void init();

// One consistent reading of the time base: the millisecond count, SysTick VAL, and whether the
// SysTick interrupt was pending (VAL wrapped but the handler has not counted it yet, as with
// interrupts masked or inside a higher-priority ISR). When pending, `val` was re-read after the
// flag was seen, so it belongs to millisecond ms + 1.
struct Sample {
    std::uint32_t ms, val;
    bool pending;
};
// SysTick counts the core clock, which the AHB divider (crm::set_hclk_div) can lower to 240 MHz / div: the reload then
// shrinks to kReload / div counts per millisecond. ticks() and micros() stay in nominal 240 MHz units whatever the divider
// (one count is `div` nominal ticks), so every caller's arithmetic and every elapsed-time measurement keeps its meaning.
constexpr std::uint32_t reload_for(std::uint32_t div) { return kReload / div; }
constexpr std::uint32_t ticks_of(Sample s, std::uint32_t div = 1) {
    return (s.ms + (s.pending ? 1u : 0u)) * kReload + (reload_for(div) - 1 - s.val) * div;
}
// Exact elapsed / 240 for elapsed in [0, kReload): q = elapsed >> 4 <= 14999, 15 * 4369 = 65535.
constexpr std::uint32_t div240_fast(std::uint32_t elapsed) {
    return (((elapsed >> 4) + 1u) * 4369u) >> 16;
}
constexpr std::uint32_t micros_of(Sample s, std::uint32_t div = 1) {
    return (s.ms + (s.pending ? 1u : 0u)) * 1000u + (reload_for(div) - 1 - s.val) * div / (kSysclkHz / 1'000'000);
}

// The AHB divider switch, called only by crm::set_hclk_div: wait_reload() spins (bounded) until SysTick has just reloaded,
// so the switch lands within microseconds of a millisecond edge; set_div() then reloads SysTick for the new core clock.
// Both run with the divider the clock tree already has; ticks()/micros() may step back by the few microseconds the
// switch took, once.
void wait_reload();
void set_div(std::uint32_t div);
std::uint32_t div();

// The DWT cycle counter in nominal 240 MHz cycles, whatever the divider: CYCCNT x div + off, where a switch picks off so the
// count goes on. For whoever times edges or code in cycles: 240 of them are 1 us at every clock. Runs with interrupts masked.
struct CycleScale {
    std::uint32_t div_m1 = 0, off = 0;
    constexpr std::uint32_t at(std::uint32_t cyccnt) const { return cyccnt + cyccnt * div_m1 + off; }
    constexpr void switch_to(std::uint32_t div, std::uint32_t cyccnt) {
        const std::uint32_t now = at(cyccnt);
        div_m1 = div - 1;
        off = now - cyccnt * div;
    }
};
std::uint32_t cycles();

// Called from SysTick_Handler once per millisecond.
void tick();

// Milliseconds since init(); wraps after ~49.7 days.
std::uint32_t millis();

// Microseconds from the same clock (millis * 1000 + elapsed ticks / 240); wraps every ~71 min.
std::uint32_t micros();

// Core clock cycles since init(), wrapping modulo 2^32. kReload is a whole number of ms, so the
// wrap is seamless: subtract two readings to time an interval shorter than ~17 s.
std::uint32_t ticks();

// Busy-waits in real time on the DWT cycle counter (core clock, 240 MHz / AHB divider), so they hold with interrupts
// masked, in any ISR and in the fault handler, where millis()/micros() stop. delay_ms(ms) lasts ms in total: usb::service()
// and both hooks run once per millisecond inside it (a hook that overruns eats into the next ones, never adds on top).
// Until 2026-12-07 both were nop loops in wait-state flash that ran 2.7-5.3x long; callers tuned on that were rescaled.
// A part whose DWT does not count falls back to the old nop loop (long, never short).
// delay_ms() calls usb::service() every iteration so that long waits (LCD init, e-marker scan) do not starve the USB device.
// A hook (set_delay_hook) runs once per millisecond of delay_ms() too: the boot power trace samples
// through it while the slow init steps (LCD, USB) wait. It must not call delay_ms() itself.
void set_delay_hook(void (*hook)());
// A second, permanent hook of delay_ms() (once per millisecond as well): main.cpp registers the transition
// capture's poll, so the FUSB302's blocking CC scan (about 17 ms, twice a second) leaves no hole in
// the 1 kHz timeline. Same rule: it must not call delay_ms().
void set_wait_hook(void (*hook)());
// Runs in the SysTick interrupt every millisecond (k2::load's hard timeout). Must be short (SysTick shares the top
// preemption tier, so it delays the protocol ISRs) and must not touch anything but its own registers.
void set_tick_hook(void (*hook)());
void delay_us(std::uint32_t us);
void delay_ms(std::uint32_t ms);

// Core cycles of a us-microsecond wait at 240 MHz / div; delay_us() waits in chunks of kDelayChunkUs so the product fits.
inline constexpr std::uint32_t kDelayChunkUs = 1'000'000;
constexpr std::uint32_t delay_cycles(std::uint32_t us, std::uint32_t div = 1) {
    return us * (kSysclkHz / 1'000'000) / div;
}
// A wrapping cycle count has reached a deadline set less than 2^31 cycles (~8.9 s at 240 MHz) earlier.
constexpr bool reached(std::uint32_t now, std::uint32_t deadline) {
    return static_cast<std::int32_t>(now - deadline) >= 0;
}
// delay_ms() bookkeeping: the next millisecond deadline and the milliseconds still to go.
struct MsWait {
    std::uint32_t deadline, left;
};
// After one pass (usb::service() and the hooks, finished at cycle now): consume this millisecond and every one the pass
// overran, so slow hooks run less often instead of stretching the total. Needs w.left > 0.
constexpr void ms_step(MsWait& w, std::uint32_t now, std::uint32_t cycles_per_ms) {
    do {
        w.deadline += cycles_per_ms;
        w.left--;
    } while (w.left != 0 && reached(now, w.deadline));
}

}  // namespace k2::systick
