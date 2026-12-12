// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The K2_ZWTEST=1 window write test (include/k2/core/zw_test.hpp). Empty in every other build.
#include "k2/core/zw_test.hpp"

#if defined(K2_ZWTEST) && K2_ZWTEST
#include <array>
#include <cstdint>

#include "k2/core/fmt.hpp"
#include "k2/drivers/regs.hpp"

// The reserved page: 2 KB of 0xFF, page aligned, linked right after the hot block (link.ld .zw_page, asserted inside the window).
extern "C" [[gnu::section(".zw_page"), gnu::used, gnu::aligned(2048)]] const std::uint8_t k2_zw_page[2048] = {
#define K2_FF16 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
#define K2_FF128 K2_FF16, K2_FF16, K2_FF16, K2_FF16, K2_FF16, K2_FF16, K2_FF16, K2_FF16
    K2_FF128, K2_FF128, K2_FF128, K2_FF128, K2_FF128, K2_FF128, K2_FF128, K2_FF128,
    K2_FF128, K2_FF128, K2_FF128, K2_FF128, K2_FF128, K2_FF128, K2_FF128, K2_FF128,
#undef K2_FF128
#undef K2_FF16
};

namespace k2::zwtest {

namespace {

constexpr std::uint32_t kFlash = 0x40022000, kDwtCyc = 0xE0001004;
constexpr std::uint32_t kKey1 = 0x45670123, kKey2 = 0xCDEF89AB;
constexpr std::uint32_t kBusy = 1u << 0, kPrgm = 1u << 0, kSecErs = 1u << 1, kStart = 1u << 6, kLock = 1u << 7;
constexpr std::uint32_t kStsFlags = (1u << 2) | (1u << 4) | (1u << 5);
constexpr std::uint32_t kCodeOff = 0x400, kCode = 0x4770202Au;   // movs r0, #42 ; bx lr
constexpr std::uint32_t kWords = 32;

enum : std::uint32_t { kOpProgram = 0, kOpErase = 1 };

struct OpResult {
    std::uint32_t sts, cyc, read_after, read_cyc;
};

// Bank-1 program (one half-word) or sector erase, all from RAM with interrupts masked: bank 1 is busy throughout, so no
// fetch from it may happen. The word at addr is read back before returning (still from RAM).
[[gnu::section(".ramfunc"), gnu::noinline]] void ram_op(std::uint32_t op, std::uint32_t addr, std::uint16_t v, OpResult& r) {
    auto* const unlock = reinterpret_cast<volatile std::uint32_t*>(kFlash + 0x04);
    auto* const sts = reinterpret_cast<volatile std::uint32_t*>(kFlash + 0x0C);
    auto* const ctrl = reinterpret_cast<volatile std::uint32_t*>(kFlash + 0x10);
    auto* const fadr = reinterpret_cast<volatile std::uint32_t*>(kFlash + 0x14);
    auto* const cyc = reinterpret_cast<volatile std::uint32_t*>(kDwtCyc);
    std::uint32_t primask;
    asm volatile("mrs %0, primask\n cpsid i" : "=r"(primask)::"memory");
    while (*sts & kBusy) {}
    if (*ctrl & kLock) {
        *unlock = kKey1;
        *unlock = kKey2;
    }
    *sts = kStsFlags;
    const std::uint32_t t0 = *cyc;
    if (op == kOpProgram) {
        *ctrl |= kPrgm;
        *reinterpret_cast<volatile std::uint16_t*>(addr) = v;
        while (*sts & kBusy) {}
        *ctrl &= ~kPrgm;
    } else {
        *ctrl |= kSecErs;
        *fadr = addr;
        *ctrl |= kStart;
        while (*sts & kBusy) {}
        *ctrl &= ~kSecErs;
    }
    const std::uint32_t t1 = *cyc;
    r.sts = *sts;
    *sts = kStsFlags;
    *ctrl |= kLock;
    const std::uint32_t t2 = *cyc;
    r.read_after = *reinterpret_cast<const volatile std::uint32_t*>(addr & ~3u);
    r.read_cyc = *cyc - t2;
    r.cyc = t1 - t0;
    asm volatile("msr primask, %0" ::"r"(primask) : "memory");
}

// Cycles to read n words from addr, timed from RAM code (so the fetch side is the same for every region).
[[gnu::section(".ramfunc"), gnu::noinline]] std::uint32_t ram_read(std::uint32_t addr, std::uint32_t n, std::uint32_t& sum) {
    auto* const cyc = reinterpret_cast<volatile std::uint32_t*>(kDwtCyc);
    const auto* p = reinterpret_cast<const volatile std::uint32_t*>(addr);
    std::uint32_t primask;
    asm volatile("mrs %0, primask\n cpsid i" : "=r"(primask)::"memory");
    std::uint32_t s = 0;
    const std::uint32_t t0 = *cyc;
    for (std::uint32_t i = 0; i < n; ++i) s += p[i];
    const std::uint32_t t = *cyc - t0;
    asm volatile("msr primask, %0" ::"r"(primask) : "memory");
    sum = s;
    return t;
}

std::uint32_t pattern(std::uint32_t i) { return 0x5A00A500u ^ (i * 0x01010101u); }

const volatile std::uint32_t* page() { return reinterpret_cast<const volatile std::uint32_t*>(k2_zw_page); }
std::uint32_t page_addr() { return reinterpret_cast<std::uint32_t>(k2_zw_page); }

struct State {
    std::uint32_t non_ff, pattern_ok;
};
State state() {
    State s{0, 0};
    for (std::uint32_t i = 0; i < 512; ++i) {
        const std::uint32_t w = page()[i];
        if (w != 0xFFFFFFFFu) ++s.non_ff;
        if (i < kWords && w == pattern(i)) ++s.pattern_ok;
    }
    return s;
}

std::uint32_t call_code() {
    const auto fn = reinterpret_cast<std::uint32_t (*)()>((page_addr() + kCodeOff) | 1u);
    asm volatile("dsb\n isb" ::: "memory");
    return fn();
}

// One word read at a, with precise data bus faults ignored (FAULTMASK + CCR.BFHFNMIGN): the CFSR bus-fault bits after it.
std::uint32_t guarded_read(std::uint32_t a, std::uint32_t& cfsr) {
    auto& ccr = *reinterpret_cast<volatile std::uint32_t*>(0xE000ED14u);
    auto& cfsr_r = *reinterpret_cast<volatile std::uint32_t*>(0xE000ED28u);
    cfsr_r = 0xFF00u;   // clear the bus-fault status byte (write 1 to clear)
    const std::uint32_t old = ccr;
    ccr = old | (1u << 8);
    std::uint32_t v;
    asm volatile("cpsid f\n dsb\n ldr %0, [%1]\n dsb\n cpsie f" : "=r"(v) : "r"(a) : "memory");
    ccr = old;
    cfsr = cfsr_r & 0xFF00u;
    cfsr_r = 0xFF00u;
    return v;
}

// The same word read by DMA1 channel 7 (memory to memory): a bus error sets the channel's transfer error flag, no fault.
std::uint32_t dma_read(std::uint32_t a, std::uint32_t& err) {
    struct Ch { reg::R32 CTRL, DTCNT, PADDR, MADDR; std::uint32_t r; };
    struct Dma { reg::R32 STS, CLR; Ch ch[7]; };
    auto& d = reg::at<Dma>(0x40020000);
    reg::crm().AHBEN |= 1u;   // DMA1 clock (ADC and USART2 keep it on anyway)
    static volatile std::uint32_t dst;
    dst = 0xDEADBEEFu;
    Ch& c = d.ch[6];
    c.CTRL = 0;
    d.CLR = 0xFu << 24;
    c.PADDR = a;
    c.MADDR = reinterpret_cast<std::uint32_t>(&dst);
    c.DTCNT = 1;
    c.CTRL = (1u << 14) | (2u << 10) | (2u << 8) | 1u;   // memory to memory, 32-bit both sides, on
    std::uint32_t n = 100000;
    while (!(d.STS & (0xAu << 24)) && --n) {}            // transfer complete or transfer error
    err = (d.STS >> 27) & 1u;
    if (n == 0) err = 2;
    c.CTRL = 0;
    d.CLR = 0xFu << 24;
    return dst;
}

}  // namespace

void run(Emit emit, void* ctx) {
    char line[100];
    auto out = [&](std::size_t n) { emit(std::string_view(line, n), ctx); };
    const std::uint32_t pa = page_addr();
    if ((pa & 0x7FFu) != 0 || pa < 0x08004800u || pa + 2048u > 0x08040000u) {
        out(fmt::format(line, "zwtest: page 0x%08X not a whole page inside the window: not run\r\n", unsigned(pa)));
        return;
    }
    // (c) what a reset left: the pattern and the code stub of the last run, read through the window.
    const State e = state();
    out(fmt::format(line, "zwtest page=0x%08X entry: w0=%08X code=%08X nonff=%u pattern=%u/%u\r\n", unsigned(pa), unsigned(page()[0]),
                    unsigned(page()[kCodeOff / 4]), unsigned(e.non_ff), unsigned(e.pattern_ok), unsigned(kWords)));
    if (page()[kCodeOff / 4] == kCode) out(fmt::format(line, "zwtest entry: code stub returned %u (want 42)\r\n", unsigned(call_code())));
    std::uint32_t sum;
    const std::uint32_t rd_entry = ram_read(pa, 512, sum);
    std::uint32_t sum_w, sum_b1, sum_ram;
    const std::uint32_t rd_window = ram_read(0x08010000u, 512, sum_w);
    const std::uint32_t rd_b1 = ram_read(0x08060000u, 512, sum_b1);
    const std::uint32_t rd_ram = ram_read(0x20004000u, 512, sum_ram);
    out(fmt::format(line, "zwtest read 2KB cyc: page=%u window=%u bank1=%u sram=%u\r\n", unsigned(rd_entry), unsigned(rd_window),
                    unsigned(rd_b1), unsigned(rd_ram)));

    // (b) erase, read through the window at once.
    OpResult r{};
    ram_op(kOpErase, pa, 0, r);
    State s = state();
    const std::uint32_t rd_erased = ram_read(pa, 512, sum);
    out(fmt::format(line, "zwtest erase: sts=%02X cyc=%u (%u us) read0=%08X in %u cyc; nonff=%u read2KB=%u cyc\r\n",
                    unsigned(r.sts & 0xFF), unsigned(r.cyc), unsigned(r.cyc / 240u), unsigned(r.read_after), unsigned(r.read_cyc),
                    unsigned(s.non_ff), unsigned(rd_erased)));

    // (a) program the pattern half-word by half-word; every word read back from RAM at once.
    std::uint32_t pmax = 0, ptot = 0, rd_first_bad = 0xFFFFFFFFu, rd_max = 0;
    for (std::uint32_t i = 0; i < kWords; ++i) {
        const std::uint32_t w = pattern(i);
        ram_op(kOpProgram, pa + 4 * i, static_cast<std::uint16_t>(w), r);
        ptot += r.cyc;
        pmax = r.cyc > pmax ? r.cyc : pmax;
        ram_op(kOpProgram, pa + 4 * i + 2, static_cast<std::uint16_t>(w >> 16), r);
        ptot += r.cyc;
        pmax = r.cyc > pmax ? r.cyc : pmax;
        rd_max = r.read_cyc > rd_max ? r.read_cyc : rd_max;
        if (r.read_after != w && rd_first_bad == 0xFFFFFFFFu) rd_first_bad = i;
    }
    s = state();
    const std::uint32_t rd_prog = ram_read(pa, 512, sum);
    out(fmt::format(line, "zwtest program %u hw: sts=%02X avg=%u max=%u cyc; first bad readback=%d rd max=%u cyc\r\n",
                    unsigned(2 * kWords), unsigned(r.sts & 0xFF), unsigned(ptot / (2 * kWords)), unsigned(pmax),
                    int(rd_first_bad == 0xFFFFFFFFu ? -1 : int(rd_first_bad)), unsigned(rd_max)));
    out(fmt::format(line, "zwtest after program: pattern=%u/%u nonff=%u w0=%08X read2KB=%u cyc\r\n", unsigned(s.pattern_ok),
                    unsigned(kWords), unsigned(s.non_ff), unsigned(page()[0]), unsigned(rd_prog)));

    // Instruction side: a two-instruction stub programmed into the page, read as data, then called.
    ram_op(kOpProgram, pa + kCodeOff, static_cast<std::uint16_t>(kCode), r);
    ram_op(kOpProgram, pa + kCodeOff + 2, static_cast<std::uint16_t>(kCode >> 16), r);
    const std::uint32_t code_seen = page()[kCodeOff / 4];
    out(fmt::format(line, "zwtest code stub: read %08X (want %08X)%s\r\n", unsigned(code_seen), unsigned(kCode),
                    code_seen == kCode ? ", calling" : ", not called"));
    if (code_seen == kCode) out(fmt::format(line, "zwtest code stub returned %u (want 42)\r\n", unsigned(call_code())));

    // (e) the SRAM past 96 KB and the window's flash range read by the CPU (faults ignored) and by DMA.
    static constexpr std::uint32_t kProbe[] = {0x20017FFCu, 0x20018000u, 0x2001C000u, 0x20020000u, 0x20030000u, 0x20037FFCu,
                                               0x20038000u, 0x20040000u, 0x08000000u, 0x0803FFFCu};
    for (const std::uint32_t a : kProbe) {
        std::uint32_t cfsr = 0, derr = 0;
        const std::uint32_t v = guarded_read(a, cfsr);
        const std::uint32_t dv = dma_read(a, derr);
        out(fmt::format(line, "zwtest probe %08X: cpu=%08X bfsr=%02X dma=%08X dma_err=%u\r\n", unsigned(a), unsigned(v),
                        unsigned(cfsr >> 8), unsigned(dv), unsigned(derr)));
    }
}

}  // namespace k2::zwtest
#endif
