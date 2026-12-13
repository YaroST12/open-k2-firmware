// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The K2_ZWTEST=1 window write test (include/k2/core/zw_test.hpp). Empty in every other build.
#include "k2/core/zw_test.hpp"

#if defined(K2_ZWTEST) && K2_ZWTEST
#include <array>
#include <cstdint>
#include <span>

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

// Fetch-split loops (position independent, so the window copy runs from SRAM too): r0 = iterations, r1 = data address.
// alu: four 32-bit ALU ops; ld: two 32-bit loads from r1 in place of two of them. Same size, same count per iteration.
#define K2_ZW_LOOPS(S, SEC)                                                                                                    \
    ".pushsection " SEC ",\"ax\",%progbits\n .balign 16\n .syntax unified\n .thumb\n"                                     \
    ".global zw_alu_" S "\n .type zw_alu_" S ",%function\n .thumb_func\nzw_alu_" S ":\n"                                   \
    " movs r2, #1\n movs r3, #3\n mov r12, r0\n"                                                                            \
    "1: add.w r2, r2, r3\n eor.w r3, r3, r2, ror #7\n add.w r12, r12, r2\n eor.w r2, r2, r12\n subs r0, r0, #1\n bne 1b\n"  \
    " mov r0, r12\n bx lr\n .balign 16\n"                                                                                    \
    ".global zw_ld_" S "\n .type zw_ld_" S ",%function\n .thumb_func\nzw_ld_" S ":\n"                                      \
    " movs r2, #1\n movs r3, #3\n mov r12, r0\n"                                                                            \
    "1: ldr.w r2, [r1]\n ldr.w r3, [r1, #4]\n add.w r12, r12, r2\n eor.w r12, r12, r3\n subs r0, r0, #1\n bne 1b\n"         \
    " mov r0, r12\n bx lr\n .balign 16\n"                                                                                    \
    ".global zw_loops_end_" S "\nzw_loops_end_" S ":\n .popsection\n"
asm(K2_ZW_LOOPS("w", ".zw_loops_w"));    // link.ld: inside the window, after the page
asm(K2_ZW_LOOPS("b1", ".zw_loops_b1"));  // link.ld: bank 1 past the window
#undef K2_ZW_LOOPS
extern "C" {
std::uint32_t zw_alu_w(std::uint32_t, const void*);
std::uint32_t zw_ld_w(std::uint32_t, const void*);
std::uint32_t zw_alu_b1(std::uint32_t, const void*);
std::uint32_t zw_ld_b1(std::uint32_t, const void*);
extern const std::uint8_t zw_loops_end_w[];
}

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

using LoopFn = std::uint32_t (*)(std::uint32_t, const void*);
constexpr std::uint32_t kLoopN = 4096;

std::uint32_t time_loop(std::uintptr_t fn, const void* data) {
    auto* const cyc = reinterpret_cast<volatile std::uint32_t*>(kDwtCyc);
    const auto f = reinterpret_cast<LoopFn>(fn | 1u);
    std::uint32_t primask, best = 0xFFFFFFFFu;
    asm volatile("mrs %0, primask\n cpsid i\n dsb\n isb" : "=r"(primask)::"memory");
    for (int rep = 0; rep < 3; ++rep) {
        const std::uint32_t t0 = *cyc;
        static_cast<void>(f(kLoopN, data));
        const std::uint32_t t = *cyc - t0;
        best = t < best ? t : best;
    }
    asm volatile("msr primask, %0" ::"r"(primask) : "memory");
    return best;
}

alignas(16) std::uint8_t g_ram_code[128];
alignas(8) std::uint32_t g_ram_data[2] = {1, 2};
volatile std::uint32_t g_mark;

// (f) why code from SRAM is slow: the same loops from the window, bank 1 and SRAM, pure ALU and with loads from each region.
void fetch_split(std::span<char> line, const auto& out) {
    const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(&zw_alu_w) & ~std::uintptr_t{1};
    const std::size_t n = reinterpret_cast<std::uintptr_t>(zw_loops_end_w) - base;
    const std::uintptr_t ld_off = (reinterpret_cast<std::uintptr_t>(&zw_ld_w) & ~std::uintptr_t{1}) - base;
    if (n > sizeof g_ram_code) {
        out(fmt::format(line, "zwfetch: loops %u B do not fit\r\n", unsigned(n)));
        return;
    }
    for (std::size_t i = 0; i < n; ++i) g_ram_code[i] = reinterpret_cast<const std::uint8_t*>(base)[i];
    asm volatile("dsb\n isb" ::: "memory");
    const std::uintptr_t ram = reinterpret_cast<std::uintptr_t>(g_ram_code);
    struct Code { const char* name; std::uintptr_t alu, ld; };
    const Code codes[] = {{"window", reinterpret_cast<std::uintptr_t>(&zw_alu_w), reinterpret_cast<std::uintptr_t>(&zw_ld_w)},
                          {"bank1", reinterpret_cast<std::uintptr_t>(&zw_alu_b1), reinterpret_cast<std::uintptr_t>(&zw_ld_b1)},
                          {"sram", ram, ram + ld_off}};
    const void* const data[] = {g_ram_data, k2_zw_page, reinterpret_cast<const void*>(0x08060000u),
                                reinterpret_cast<const void*>(0x080A0000u)};
    out(fmt::format(line, "zwfetch n=%u code at window=%08X bank1=%08X sram=%08X\r\n", unsigned(kLoopN), unsigned(codes[0].alu),
                    unsigned(codes[1].alu), unsigned(ram)));
    for (const Code& c : codes)
        out(fmt::format(line, "zwfetch %s: alu=%u ld_sram=%u ld_window=%u ld_bank1=%u ld_bank2=%u\r\n", c.name,
                        unsigned(time_loop(c.alu, nullptr)), unsigned(time_loop(c.ld, data[0])), unsigned(time_loop(c.ld, data[1])),
                        unsigned(time_loop(c.ld, data[2])), unsigned(time_loop(c.ld, data[3]))));
}

// (g) an SRAM alias in the code region: which 1 MB blocks of 0x00000000..0x1FFFFFFF answer, and whether a marker word in
// SRAM shows through any 64 KB-aligned base there.
void alias_scan(std::span<char> line, const auto& out) {
    std::uint32_t cfsr = 0, first = 0, open = 0, ranges = 0;
    for (std::uint32_t mb = 0; mb <= 512; ++mb) {
        const bool ok = mb < 512 && (static_cast<void>(guarded_read(mb << 20, cfsr)), cfsr == 0);
        if (ok && !open) { first = mb; open = 1; }
        if (!ok && open) {
            open = 0;
            if (++ranges <= 12) out(fmt::format(line, "zwalias answers: %08X..%08X\r\n", unsigned(first << 20), unsigned((mb << 20) - 1)));
        }
    }
    // What the answering blocks past the flash return (the scan above only tells fault from no fault).
    static constexpr std::uint32_t kPeek[] = {0x08100000u, 0x08400000u, 0x08400100u, 0x08800000u, 0x10000000u, 0x18000000u,
                                              0x1FFF0000u, 0x1FFFB000u, 0x1FFFF800u};
    for (const std::uint32_t a : kPeek) {
        const std::uint32_t v = guarded_read(a, cfsr), w = guarded_read(a + 4, cfsr);
        out(fmt::format(line, "zwalias peek %08X: %08X %08X bfsr=%02X\r\n", unsigned(a), unsigned(v), unsigned(w), unsigned(cfsr >> 8)));
    }
    std::uint32_t c0 = 0, c8 = 0;
    const std::uint32_t v0 = guarded_read(0, c0), v8 = guarded_read(0x08000000u, c8);
    out(fmt::format(line, "zwalias 0x00000000=%08X (bfsr %02X) 0x08000000=%08X ranges=%u\r\n", unsigned(v0), unsigned(c0 >> 8),
                    unsigned(v8), unsigned(ranges)));
    const std::uint32_t off = reinterpret_cast<std::uintptr_t>(&g_mark) - 0x20000000u;
    std::uint32_t hits = 0;
    for (std::uint32_t y = 0; y < 0x20000000u; y += 0x10000u) {
        g_mark = 0x6B2A9C51u ^ y;
        asm volatile("dsb" ::: "memory");
        const std::uint32_t v = guarded_read(y + off, cfsr);
        if (cfsr != 0 || v != (0x6B2A9C51u ^ y)) continue;
        g_mark = ~(0x6B2A9C51u ^ y);
        asm volatile("dsb" ::: "memory");
        if (guarded_read(y + off, cfsr) == ~(0x6B2A9C51u ^ y) && cfsr == 0) {
            ++hits;
            out(fmt::format(line, "zwalias SRAM shows at %08X (base %08X)\r\n", unsigned(y + off), unsigned(y)));
        }
    }
    out(fmt::format(line, "zwalias SRAM marker at %08X: %u aliases in 0x00000000..0x1FFFFFFF (64 KB steps)\r\n",
                    unsigned(0x20000000u + off), unsigned(hits)));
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
    fetch_split(line, out);
    alias_scan(line, out);
}

}  // namespace k2::zwtest
#endif
