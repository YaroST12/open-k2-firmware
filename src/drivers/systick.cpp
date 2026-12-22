// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// SysTick time base: 1 ms interrupt from the 240 MHz core clock, plus real-time busy-wait delays on the DWT cycle counter.
#include "k2/drivers/systick.hpp"

#include "k2/core/hot.h"
#include "k2/drivers/regs.hpp"
#include "k2/drivers/usb.hpp"

namespace k2::systick {

namespace {
constexpr std::uint32_t kIcsrPendstset = 1u << 26;   // SCB ICSR: SysTick exception pending
constexpr std::uintptr_t kDemcr = 0xE000EDFC, kDwtCtrl = 0xE0001000, kDwtCyccnt = 0xE0001004;
// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    volatile std::uint32_t millis = 0;
    CycleScale scale;           // div_m1: the AHB divider SysTick was last programmed for (crm::set_hclk_div), minus 1 so zero is /1
    void (*hook)() = nullptr;
    void (*wait_hook)() = nullptr;
    void (*tick_hook)() = nullptr;
    bool dwt = false;   // the DWT cycle counter runs (checked in init()): the delays' time base
};
constinit ModuleState g_st;
inline std::uint32_t cur_div() { return g_st.scale.div_m1 + 1; }
inline std::uint32_t cyc() { return *reinterpret_cast<volatile std::uint32_t*>(kDwtCyccnt); }

// The pre-2026-12-07 nop loop, kept only for a part whose DWT does not count: 60 passes per nominal us, always long.
void delay_us_loop(std::uint32_t us) {
    volatile std::uint32_t count = us * 60 / cur_div();
    if (us != 0 && count == 0) count = 1;
    while (count--) __asm volatile("nop");
}
}

void set_delay_hook(void (*hook)()) { g_st.hook = hook; }
void set_wait_hook(void (*hook)()) { g_st.wait_hook = hook; }

void init() {
    auto& st = reg::systick();
    st.LOAD = kReload - 1;
    st.VAL = 0;
    st.CTRL = reg::SysTick::CTRL_CLKSOURCE_CORE | reg::SysTick::CTRL_TICKINT | reg::SysTick::CTRL_ENABLE;
    // Cycle counter for the delays (i2c and dpdm enable it again, harmlessly). No delay runs before this point.
    *reinterpret_cast<volatile std::uint32_t*>(kDemcr) |= 1u << 24;   // TRCENA
    *reinterpret_cast<volatile std::uint32_t*>(kDwtCtrl) |= 1u;       // CYCCNTENA
    const std::uint32_t a = cyc();
    for (volatile int i = 0; i < 16; i++) {}
    g_st.dwt = cyc() != a;
}

void set_tick_hook(void (*hook)()) { g_st.tick_hook = hook; }

void tick() {
    g_st.millis = g_st.millis + 1;
    if (g_st.tick_hook) g_st.tick_hook();
}

std::uint32_t millis() { return g_st.millis; }

// Standard pattern: VAL and the ms count are read until no tick handler ran in between, and the
// SysTick pending bit covers a wrap the handler has not counted yet (VAL re-read after seeing it).
Sample sample() {
    Sample s;
    do {
        s.ms = g_st.millis;
        s.val = reg::systick().VAL;
        s.pending = reg::scb().ICSR & kIcsrPendstset;
        if (s.pending) s.val = reg::systick().VAL;
    } while (s.ms != g_st.millis);
    return s;
}

std::uint32_t ticks() {
    const Sample s = sample();
    if (g_st.scale.div_m1 == 0) [[likely]] {
        return (s.ms + (s.pending ? 1u : 0u)) * kReload + (kReload - 1u - s.val);
    }
    return ticks_of(s, cur_div());
}

std::uint32_t micros() {
    const Sample s = sample();
    if (g_st.scale.div_m1 == 0) [[likely]] {
        return (s.ms + (s.pending ? 1u : 0u)) * 1000u + div240_fast(kReload - 1u - s.val);
    }
    return micros_of(s, cur_div());
}

void wait_reload() {
    auto& st = reg::systick();
    std::uint32_t prev = st.VAL;
    for (std::uint32_t i = 0; i < 400'000; i++) {   // about 8 ms of loop at the full clock: far more than one tick
        const std::uint32_t v = st.VAL;
        if (v > prev) return;   // the counter wrapped to the reload value: an edge just passed
        prev = v;
    }
}

void set_div(std::uint32_t div) {
    g_st.scale.switch_to(div, cyc());
    auto& st = reg::systick();
    st.LOAD = reload_for(div) - 1;
    st.VAL = 0;   // the next clock reloads: a full millisecond of the new period starts now
}

std::uint32_t div() { return cur_div(); }
std::uint32_t cycles() { return g_st.scale.at(cyc()); }

void delay_us(std::uint32_t us) {
    if (!g_st.dwt) { delay_us_loop(us); return; }
    while (us != 0) {
        const std::uint32_t chunk = us < kDelayChunkUs ? us : kDelayChunkUs;
        us -= chunk;
        const std::uint32_t t0 = cyc(), n = delay_cycles(chunk, cur_div());
        while (cyc() - t0 < n) {}
    }
}

// One absolute deadline per millisecond: the service and hooks run first and their time counts inside the wait; a pass that
// overran skips the milliseconds it used (ms_step), so the total is ms plus at most one pass, whatever the hooks cost.
void delay_ms(std::uint32_t ms) {
    if (!g_st.dwt) {
        while (ms--) {
            delay_us_loop(1000);
            usb::service();
            if (g_st.hook) g_st.hook();
            if (g_st.wait_hook) g_st.wait_hook();
        }
        return;
    }
    MsWait w{cyc(), ms};
    while (w.left != 0) {
        usb::service();
        if (g_st.hook) g_st.hook();
        if (g_st.wait_hook) g_st.wait_hook();
        ms_step(w, cyc(), delay_cycles(1000, cur_div()));
        while (!reached(cyc(), w.deadline)) {}
    }
}

}  // namespace k2::systick

#include "k2/core/pc_prof.hpp"
#include "k2/core/stack_probe.hpp"
extern "C" void SysTick_Handler() {
    k2::systick::tick();
#if K2_STACKPROBE
    k2::stackprobe::sample();   // the PSP probe's 1 kHz sample
#endif
#if defined(K2_PCPROF) && K2_PCPROF
    k2::pcprof::sample();       // the PC sampler's
#endif
}
