// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PC sampler of a K2_PCPROF=1 build (off by default): while a store save call or a charger-journal pump runs, SysTick
// records the interrupted PC each millisecond; the main loop logs the samples afterwards as "[PROF] <seq> <word> x8" (seq: words logged since boot, mod 65536), and
// tools/pcprof.py symbolises them against the build's ELF into a profile per kind. K2_PCPROF=2 profiles the whole run instead
// (Kind::Loop): TMR6 samples every kLoopPeriodUs, a period off the 1 ms grid, because the main loop sleeps until SysTick and a
// SysTick sample would see that wfi, never a pass shorter than 1 ms; store and journal windows still mark their samples. A word is a thread PC as an offset from
// kFlashBase, a window mark (kMark | kind, where the samples of one window begin) or kIsr | IRQ (SysTick preempted that
// handler; handlers at SysTick's priority or above are not seen). Flash erases and other masked spans give no samples: SysTick
// waits until they end.
#pragma once
#include <array>
#include <cstdint>

namespace k2::pcprof {

enum class Kind : std::uint8_t { Store = 1, Journal = 2, Loop = 3 };

inline constexpr std::uint32_t kFlashBase = 0x08000000u;
inline constexpr std::uint32_t kMark = 0xE0000000u, kIsr = 0xF0000000u;
inline constexpr std::uint32_t kLoopPeriodUs = 3997;   // K2_PCPROF=2: 250 samples/s, its phase drifts 3 us a sample past the 1 ms grid
inline constexpr std::uint32_t kPerLine = 8;   // a log entry holds 63 bytes: 8 words of up to 5 varint bytes, the index, the header

// The samples since the last drain: open windows append, the main loop logs them once no window is open.
template <std::size_t N>
struct Ring {
    std::array<std::uint32_t, N> w{};
    std::uint16_t n = 0, sent = 0, dropped = 0;
    constexpr void push(std::uint32_t word) {
        if (n < N) w[n++] = word;
        else ++dropped;
    }
    // The next line's words (kPerLine, 0 past the end) and its first index; false when all are sent (then the ring empties).
    constexpr bool next(std::array<std::uint32_t, kPerLine>& out, std::uint16_t& index) {
        if (sent >= n) {
            n = sent = 0;
            return false;
        }
        index = sent;
        for (std::uint32_t i = 0; i < kPerLine; ++i) out[i] = sent < n ? w[sent++] : 0u;
        return true;
    }
};

// One sample: the thread PC when SysTick came straight from thread mode, else the preempted handler's IRQ.
constexpr std::uint32_t word(bool from_thread, std::uint32_t pc, std::uint32_t irq) {
    return from_thread ? pc - kFlashBase : kIsr | irq;
}

#if defined(K2_PCPROF) && K2_PCPROF
void open(Kind k);   // main loop: a window starts (nested opens keep the outer one)
void close();        // main loop: the window ends
void sample();       // SysTick
void drain();        // main loop: logs a few lines of samples while no window is open (K2_PCPROF=2: always)
void start();        // boot: K2_PCPROF=2 starts the TMR6 sampler, otherwise nothing
#else
inline void start() {}
inline void open(Kind) {}
inline void close() {}
inline void drain() {}
#endif

}  // namespace k2::pcprof
