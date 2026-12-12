// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The K2_PCPROF=1 PC sampler (include/k2/core/pc_prof.hpp). Empty in every other build.
#include "k2/core/pc_prof.hpp"

#if defined(K2_PCPROF) && K2_PCPROF
#include "k2/core/hot.h"
#include "k2/core/log.hpp"
#include "k2/core/stack_probe.hpp"

extern "C" std::uint32_t _eguard, _psp_top;

namespace k2::pcprof {

namespace {
constexpr std::uint32_t kLinesPerDrain = 8;   // 64 samples a 20 ms loop tick: faster than SysTick fills it
Ring<128> g_ring;              // appended by SysTick while g_open, drained by the main loop while not
volatile bool g_open;
std::uint8_t g_depth;

// The lowest active IRQ (NVIC IABR0..2), 0xFFF when SysTick preempted a system exception instead.
std::uint32_t active_irq() {
    const auto* iabr = reinterpret_cast<const volatile std::uint32_t*>(0xE000E300u);
    for (std::uint32_t i = 0; i < 3; ++i)
        if (const std::uint32_t a = iabr[i]; a != 0) return i * 32u + std::uint32_t(__builtin_ctz(a));
    return 0xFFFu;
}
}  // namespace

void open(Kind k) {
    if (g_depth++ != 0) return;
    g_ring.push(kMark | std::uint32_t(k));
    g_open = true;
}

void close() {
    if (g_depth == 0 || --g_depth != 0) return;
    g_open = false;
}

// SysTick (handler mode, MSP). ICSR.RETTOBASE: no other exception is active, so the interrupted frame is the thread's, on the PSP.
K2_HOT void sample() {
    if (!g_open) return;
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

void drain() {
    if (g_open) return;
    if (g_ring.dropped != 0) {
        K2LOG("[PROF] dropped %u", unsigned(g_ring.dropped));
        g_ring.dropped = 0;
    }
    std::array<std::uint32_t, kPerLine> w;
    std::uint16_t at = 0;
    for (std::uint32_t i = 0; i < kLinesPerDrain && g_ring.next(w, at); ++i)
        K2LOG("[PROF] %u %X %X %X %X %X %X %X %X", unsigned(at), unsigned(w[0]), unsigned(w[1]), unsigned(w[2]), unsigned(w[3]),
              unsigned(w[4]), unsigned(w[5]), unsigned(w[6]), unsigned(w[7]));
}

}  // namespace k2::pcprof
#endif
