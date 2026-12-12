// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The K2_PCPROF PC sampler (include/k2/core/pc_prof.hpp). Empty in every other build.
#include "k2/core/pc_prof.hpp"

#if defined(K2_PCPROF) && K2_PCPROF
#include <cstddef>

#include "k2/core/critical.hpp"
#include "k2/core/hot.h"
#include "k2/core/log.hpp"
#include "k2/core/stack_probe.hpp"
#include "k2/drivers/crm.hpp"
#include "k2/drivers/regs.hpp"

extern "C" std::uint32_t _eguard, _psp_top;

namespace k2::pcprof {

namespace {
constexpr bool kLoop = K2_PCPROF == 2;
constexpr std::uint32_t kLinesPerDrain = 8;   // 64 samples a 20 ms loop tick: faster than SysTick fills it
Ring<128> g_ring;              // appended by the sampler while g_open, drained by the main loop while not (K2_PCPROF=2: any time)
volatile bool g_open;
std::uint8_t g_depth;
std::uint16_t g_seq;           // words logged so far (wraps): the first index of each line, so a lost line shows as a gap

// The lowest active IRQ (NVIC IABR0..2), 0xFFF when the sampler preempted a system exception instead.
std::uint32_t active_irq() {
    const auto* iabr = reinterpret_cast<const volatile std::uint32_t*>(0xE000E300u);
    for (std::uint32_t i = 0; i < 3; ++i)
        if (const std::uint32_t a = iabr[i]; a != 0) return i * 32u + std::uint32_t(__builtin_ctz(a));
    return 0xFFFu;
}

// The sampler's own IRQ is active while it runs: ignore it when looking for the preempted one.
K2_HOT void take() {
    const bool from_thread = (*reinterpret_cast<const volatile std::uint32_t*>(0xE000ED04u) >> 11 & 1u) != 0;
    if (!from_thread) {
        g_ring.push(word(false, 0, active_irq()));
        return;
    }
    std::uint32_t sp;
    asm volatile("mrs %0, psp" : "=r"(sp));
    if (!stackprobe::in_frame(sp, reinterpret_cast<std::uint32_t>(&_eguard), reinterpret_cast<std::uint32_t>(&_psp_top))) return;
    g_ring.push(word(true, reinterpret_cast<const volatile std::uint32_t*>(sp)[6], 0));
}

void push_mark(Kind k) {
    Critical cs;   // K2_PCPROF=2: the TMR6 sampler pushes at any time
    g_ring.push(kMark | std::uint32_t(k));
}

// Basic timer TMR6 (the TMR7 layout of src/drivers/oneshot.cpp), free-running: overflow every kLoopPeriodUs.
struct Tmr {
    reg::R32 CTRL1, CTRL2;
    std::uint32_t r0;
    reg::R32 IDEN, ISTS, SWEVT;
    std::uint32_t r1[3];
    reg::R32 CVAL, DIV, PR;
};
static_assert(offsetof(Tmr, IDEN) == 0x0C && offsetof(Tmr, CVAL) == 0x24 && offsetof(Tmr, PR) == 0x2C);
inline Tmr& tmr6() { return reg::at<Tmr>(0x40001000); }
constexpr std::uint32_t kApb1EnTmr6 = 1u << 4;
constexpr unsigned kIrq = 54;   // TMR6 global
}  // namespace

void open(Kind k) {
    if (g_depth++ != 0) return;
    push_mark(k);
    g_open = true;
}

void close() {
    if (g_depth == 0 || --g_depth != 0) return;
    if (kLoop) push_mark(Kind::Loop);   // the samples after this are the loop's again
    else g_open = false;
}

// SysTick (handler mode, MSP). ICSR.RETTOBASE: no other exception is active, so the interrupted frame is the thread's, on the PSP.
K2_HOT void sample() {
    if (!kLoop && g_open) take();
}

void drain() {
    if (g_open && !kLoop) return;
    std::uint16_t dropped;
    {
        Critical cs;
        dropped = g_ring.dropped;
        g_ring.dropped = 0;
    }
    if (dropped != 0) K2LOG("[PROF] dropped %u", unsigned(dropped));
    std::array<std::uint32_t, kPerLine> w;
    std::uint16_t at = 0;
    for (std::uint32_t i = 0; i < kLinesPerDrain; ++i) {
        bool more;
        {
            Critical cs;
            more = g_ring.next(w, at);
        }
        if (!more) break;
        (void)at;
        K2LOG("[PROF] %u %X %X %X %X %X %X %X %X", unsigned(g_seq), unsigned(w[0]), unsigned(w[1]), unsigned(w[2]), unsigned(w[3]),
              unsigned(w[4]), unsigned(w[5]), unsigned(w[6]), unsigned(w[7]));
        g_seq = std::uint16_t(g_seq + kPerLine);
    }
}

void start() {
    if (!kLoop) return;
    push_mark(Kind::Loop);
    g_open = true;
    reg::crm().APB1EN |= kApb1EnTmr6;
    (void)reg::crm().APB1EN;
    Tmr& t = tmr6();
    t.CTRL1 = 0;
    t.DIV = crm::timer_hz() / 1'000'000 - 1;   // 1 us a count at boot clocks (an idle clock drop only slows the sampling)
    t.PR = kLoopPeriodUs - 1;
    t.SWEVT = 1;   // load DIV and PR
    t.ISTS = 0;
    t.IDEN = 1;    // overflow interrupt
    reg::nvic().ISER[kIrq / 32] = 1u << (kIrq % 32);
    t.CTRL1 = 1u << 2 | 1u;   // OVFS (only overflows raise the flag), counter on
}

}  // namespace k2::pcprof

#if K2_PCPROF == 2
// The interrupted frame, whichever stack it is on (EXC_RETURN bit 2: PSP = thread, MSP = a preempted handler such as USB),
// so handler code at a lower tier shows up by its PC too. Tier-0 handlers (SysTick, FUSB302, TMR7, D+/D-) never nest under it.
extern "C" [[gnu::used]] K2_HOT void k2_pcprof_tmr6(const std::uint32_t* frame, std::uint32_t exc_return) {
    using namespace k2::pcprof;
    tmr6().ISTS = 0;
    const std::uint32_t sp = reinterpret_cast<std::uint32_t>(frame);
    if ((exc_return & 4u) != 0 && !k2::stackprobe::in_frame(sp, reinterpret_cast<std::uint32_t>(&_eguard),
                                                              reinterpret_cast<std::uint32_t>(&_psp_top)))
        return;
    g_ring.push(word(true, frame[6], 0));
}

extern "C" [[gnu::naked]] K2_HOT void TMR6_GLOBAL_IRQHandler() {
    asm volatile(
        "tst lr, #4\n"
        "ite eq\n"
        "mrseq r0, msp\n"
        "mrsne r0, psp\n"
        "mov r1, lr\n"
        "b k2_pcprof_tmr6\n");
}
#endif
#endif
