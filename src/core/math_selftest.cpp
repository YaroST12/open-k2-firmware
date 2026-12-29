// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// On-device correctness check and DWT cycle benchmark of the hot paths (see docs/dev/MATH_SELFTEST.md).
//
// Every check calls production functions that ship out of line, through a volatile pointer (opaque), so the cycles are those of
// the shipping code at its shipping address and the image gains no copies; it feeds them deterministic input laundered through
// keep() so the compiler cannot fold the loop, validates the result against an independent reference or invariants, and hashes everything it saw into
// one FNV sum. A deterministic check passes only when its sum equals the golden below (harvested on the host from this very
// code, so a device FAIL is a real host/target difference); the float check one_euro and the device-only systick check are
// judged by their own tolerance or invariants, and so are the device-only hardware reads (ina_read, adc_poll, lfs_read).
// Hardware: reads only (the INA226 over I2C, littlefs on the internal flash, the ADC ring); nothing is written, transmitted or
// switched. Drawing goes to a RAM sink (the previous lcd::Sink is put back), buffers come from the scratch arena, and each check
// runs with IRQs masked.
#include "k2/core/math_selftest.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <span>
#include <string_view>

#include "k2/chargertest/sweep.hpp"
#include "k2/core/fmt.hpp"
#include "k2/core/hot.h"
#include "k2/core/scratch.hpp"
#include "k2/core/version.hpp"
#include "k2/chargertest/charger_test.hpp"
#include "k2/chargertest/result_layout.hpp"
#include "k2/core/zw_test.hpp"
#include "k2/drivers/adc_calc.hpp"
#include "k2/drivers/buttons.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/drivers/power_calc.hpp"
#include "k2/fastcharge/accp.hpp"
#include "k2/fastcharge/afc.hpp"
#include "k2/fastcharge/fastcharge_classify.hpp"
#include "k2/fastcharge/qc.hpp"
#include "k2/fastcharge/ufcs.hpp"
#include "k2/pd/pd.hpp"
#include "k2/pd/pd_sink.hpp"
#include "k2/pd/pd_vdm.hpp"
#include "k2/ui/blend.hpp"
#include "k2/ui/font_aa.hpp"
#include "k2/ui/gfx.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/qr.hpp"
#include "k2/ui/smoothing.hpp"
#include "k2/ui/text.hpp"

// k2/core/math_opt.hpp (the 32-bit divide helpers) does not exist before the optimisation commit: the math_opt check is
// compiled out and reported as [SKIP] there, so one source runs on every bench image.
#if __has_include("k2/core/math_opt.hpp")
#include "k2/core/math_opt.hpp"
#define K2_SELFTEST_MATH_OPT 1
#else
#define K2_SELFTEST_MATH_OPT 0
#endif

#if defined(__arm__) && !defined(__unix__)
#include "k2/core/fs.hpp"
#include "k2/core/main_loop.hpp"
#include "k2/core/trace_stream.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/drivers/i2c.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/regs.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/ui/ui.hpp"
#include "tusb.h"
extern "C" std::uint32_t k2_stack_free_bytes();   // startup.cpp: the PSP stack's unpainted bytes (the heartbeat's stack_free)
extern std::uint32_t _eguard;                      // link.ld: the PSP stack's low end (above its guard)
namespace k2::mainloop::detail {
extern Context* g_ctx;                             // main_loop.cpp: the running loop's context (the Ui the paint check restores)
}  // namespace k2::mainloop::detail
// The device-only checks: tu_fifo, systick and the hardware reads (ina_read ... lcd_paint); the host links none of them.
#define K2_SELFTEST_TUFIFO 1
#else
#define K2_SELFTEST_TUFIFO 0
#endif

// The cold-probe section sits at the very end of .text (link.ld), above the 256 KB zero-wait window.
#if defined(__arm__)
#define K2_COLD_PROBE [[gnu::section(".cold_probe")]]
// A table at the far end of flash (link.ld KEEPs .cold_probe.* next to .cold_probe): a function and an object cannot share one
// section name in a translation unit (section type conflict), so the data canary has its own.
#define K2_COLD_DATA [[gnu::section(".cold_probe.data")]]
#else
#define K2_COLD_PROBE
#define K2_COLD_DATA
#endif

// The other memories (ws_b1, ws_ram, rd_b1, rd_ram): link.ld puts .ws_probe_b1 right after the zero-wait fill, which always
// runs on past 0x08040000, so it sits in bank 1 past the window; .ws_ramcode is only the flash copy of a loop the check copies
// into the scratch arena and runs from SRAM (no .data cost: the image has no RAM to spare).
#if defined(__arm__)
#define K2_B1_PROBE [[gnu::section(".ws_probe_b1")]]
#define K2_B1_DATA [[gnu::section(".ws_probe_b1.data")]]
#define K2_RAM_CODE [[gnu::section(".ws_ramcode")]]
extern "C" const std::uint8_t __ws_ramcode_end[];
#else
#define K2_B1_PROBE
#define K2_B1_DATA
#define K2_RAM_CODE
#endif

// The checks take no window room of their own: bodies go to K2_ST_BODY sections (below) and nothing is placed by name here;
// the wait-state and data-read canaries keep their own window sections. K2_SELFTEST_COLD=0 (EXTRA_CFLAGS, study builds)
// leaves every body in its plain section.
#if defined(__arm__) && K2_HOT_BLOCK
#define K2_PROBE_HOT_WS [[gnu::section(".text.hot.selftest_probe_ws")]]
#define K2_PROBE_HOT_RD [[gnu::section(".text.hot.selftest_probe_rd")]]
#else
#define K2_PROBE_HOT_WS
#define K2_PROBE_HOT_RD
#endif
// Check bodies (the timed loops and their setup, with the production code they inline) and fnv_step, the helper most of them
// call. A DEADLINE or HOT check (its class: tools/perf_baseline.json, docs/dev/MATH_SELFTEST.md) sits in
// ".text.selftest_body.<rank>_<name>": tools/zw_place.py --match puts these in the zero-wait slack after the listed copies, in
// rank order, as many as fit (the rest stay in wait-state flash). Rank: fnv_step, the DEADLINE checks, then the HOT ones by
// profile share. A COLD check (K2_ST_COLD) never takes the slack: ".text.selftest_cold.<name>" is plain .text to the link.
#if defined(__arm__) && K2_HOT_BLOCK && (!defined(K2_SELFTEST_COLD) || K2_SELFTEST_COLD)
#define K2_ST_BODY(rank) [[gnu::section(".text.selftest_body." rank)]]
#define K2_ST_COLD(name) [[gnu::section(".text.selftest_cold." name)]]
#else
#define K2_ST_BODY(rank)
#define K2_ST_COLD(name)
#endif

// The two private Sink members the pd_sink check names (it reaches them through the public trigger()): a friend of pd::Sink.
namespace k2::pd {
struct SinkSelftest {
    static constexpr auto send_request() { return &Sink::send_request; }
    static constexpr auto queue() { return &Sink::queue; }
};
}  // namespace k2::pd

namespace k2::selftest {
namespace {

using u64 = std::uint64_t;  // k2-allow-64bit
using i64 = std::int64_t;   // k2-allow-64bit
using kit::Box;
using kit::fill_except;

constexpr std::uint32_t kFnvBasis = 2166136261u;
constexpr std::uintptr_t kZeroWaitEnd = 0x08040000u;

// What a check hands back: its sum, and how many of the production functions (or the canary's table) it names with touch()
// sit in the zero-wait window: zw=in/n. A check that names none reports its own body, where its inlined code runs.
struct Out {
    std::uint32_t crc = 0;
    std::uint8_t n = 0;
    std::uint8_t in = 0;
};

// A production function called through a volatile pointer: link-time optimisation cannot fold a copy of it into the check, so the
// cycles and zw are those of the out-of-line shipping code at its shipping address (docs/dev/MATH_SELFTEST.md, "Entry points").
template <class F>
F* opaque(F* f) {
    F* volatile p = f;
    return p;
}
template <class M>
M opaque_m(M m) {   // the same for a member function
    M volatile p = m;
    return p;
}

[[gnu::noinline]] K2_ST_BODY("00_touch") void touch_at(Out& o, std::uintptr_t a) {   // in the timed part: beside the bodies
    ++o.n;
    if (a < kZeroWaitEnd) ++o.in;
}

template <class F>
[[gnu::always_inline]] inline void touch(Out& o, F* fn) {
    touch_at(o, reinterpret_cast<std::uintptr_t>(fn));
}

// A non-virtual member function: the Itanium (and ARM) member pointer holds its address first.
template <class M>
[[gnu::always_inline]] inline void touch_member(Out& o, M fn) {
    struct Pmf {
        std::uintptr_t ptr;
        std::ptrdiff_t adj;
    };
    static_assert(sizeof(fn) == sizeof(Pmf));
    Pmf p;
    std::memcpy(&p, &fn, sizeof p);
    touch_at(o, p.ptr);
}

K2_ST_BODY("00_fnv_step") inline std::uint32_t fnv_step(std::uint32_t h, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        h ^= (v & 0xFFu);
        h *= 16777619u;
        v >>= 8;
    }
    return h;
}

inline std::uint32_t fnv_str(std::uint32_t h, const char* s) {
    while (*s) {
        h ^= static_cast<std::uint8_t>(*s++);
        h *= 16777619u;
    }
    return h;
}

inline std::uint32_t fnv_u64(std::uint32_t h, u64 v) {
    return fnv_step(fnv_step(h, static_cast<std::uint32_t>(v)), static_cast<std::uint32_t>(v >> 32));
}

template <typename T>
inline T keep(T v) {
#if defined(__GNUC__) || defined(__clang__)
    if constexpr (sizeof(T) <= 4) {
        asm volatile("" : "+r"(v) :: "memory");
        return v;
    }
#endif
    volatile T vv = v;
    return vv;
}

inline void enable_dwt() {
#if defined(__arm__) && !defined(__unix__)
    auto* const demcr = reinterpret_cast<volatile std::uint32_t*>(0xE000EDFCu);
    auto* const dwt_ctrl = reinterpret_cast<volatile std::uint32_t*>(0xE0001000u);
    *demcr |= (1u << 24);
    *dwt_ctrl |= 1u;
#endif
}

inline std::uint32_t read_cycles() {
#if defined(__arm__) && !defined(__unix__)
    return *reinterpret_cast<volatile std::uint32_t*>(0xE0001004u);
#else
    return 0;
#endif
}

// The cycles of one check, IRQs masked unless it needs them. In the window beside the bodies: with the runner past it every check, the
// fixed ws_fast loop too, read 0 to 5 steps of about 184 cycles more from image to image (docs/dev/MATH_SELFTEST.md).
[[gnu::noinline]] K2_ST_BODY("00_timed") std::uint32_t timed(bool (*fn)(Out&), Out& res, bool irq_on, bool& ran) {
#if defined(__arm__)
    std::uint32_t primask;
    __asm volatile("mrs %0, primask" : "=r"(primask)::"memory");
    if (!irq_on) __asm volatile("cpsid i" ::: "memory");
#else
    (void)irq_on;
#endif
    const std::uint32_t t0 = read_cycles();
    ran = fn(res);
    const std::uint32_t cyc = read_cycles() - t0;
#if defined(__arm__)
    __asm volatile("msr primask, %0" ::"r"(primask) : "memory");
#endif
    return cyc;
}

// ---------------------------------------------------------------------------------------------------------------------
// adc_calc, power_calc: the original arithmetic checks


K2_ST_COLD("adc_calc") bool check_adc(Out& o) {
    // adc::make_reading: the conversion adc::poll() runs on each averaged sweep (its averaging, average_sweeps, ships only as a
    // clone bound to the live DMA ring: the device-only adc_poll check runs it there).
    const auto make = opaque(&adc::make_reading);
    bool ok = true;
    std::uint32_t acc = kFnvBasis;
    for (std::uint32_t i = 0; i < 32u; ++i) {
        adc::Raw avg{};
        for (std::size_t c = 0; c < adc::kSlots; ++c) avg[c] = static_cast<std::uint16_t>(1400u + c * 150u + (i & 3u));
        avg[adc::Vref] = keep(static_cast<std::uint16_t>(1480u + (i & 7u)));
        const adc::Reading rd = make(avg);
        ok = ok && rd.vdd_mv > 3200 && rd.vdd_mv < 3400;
        acc = fnv_step(acc, static_cast<std::uint32_t>(rd.aux_mv));
        acc = fnv_step(acc, static_cast<std::uint32_t>(rd.dp_mv));
        acc = fnv_step(acc, static_cast<std::uint32_t>(rd.temp.deci_c));
        acc = fnv_step(acc, static_cast<std::uint32_t>(rd.vdd_mv));
    }
    touch(o, &adc::make_reading);
    o.crc = acc;
    return ok;
}

K2_ST_BODY("05_power") bool check_power(Out& o) {
    bool ok = true;
    ok = ok && power::implied_shunt_uohm(power::Chip::Ina226) == power::kShuntUohm;
    ok = ok && power::implied_shunt_uohm(power::Chip::Ina228) == power::kShuntUohm;
    ok = ok && power::implied_shunt_uohm(power::Chip::Ina237) == power::kShuntUohm;
    ok = ok && power::mw(19100, 3250) == 62075;
    ok = ok && power::mw(20000, -1500) == -30000;

    std::uint32_t acc = kFnvBasis;
    constexpr power::Chip kChips[3] = {power::Chip::Ina226, power::Chip::Ina228, power::Chip::Ina237};
    for (std::uint32_t i = 0; i < 64u; ++i) {
        const power::Chip ch = kChips[i % 3u];
        const std::int32_t rv = keep(static_cast<std::int32_t>(512000 + i * 4096u));
        const std::int32_t ri = keep(static_cast<std::int32_t>(153600 + i * 2048u) * ((i & 1u) ? 1 : -1));
        const std::int32_t mv = power::raw_to_mv(ch, rv);
        const std::int32_t ma = power::raw_to_ma(ch, ri);
        const std::int32_t w = power::mw(mv, ma);
        acc = fnv_step(acc, static_cast<std::uint32_t>(mv));
        acc = fnv_step(acc, static_cast<std::uint32_t>(ma));
        acc = fnv_step(acc, static_cast<std::uint32_t>(w));
    }

    // The 64-bit slow paths. mV x mA above 2^32 reaches math::div_u64_u16 with hi != 0 (the loop above never does).
    ok = ok && power::mw(keep(85000), keep(54000)) == 4'590'000;
    ok = ok && power::mw(keep(-85000), keep(54000)) == -4'590'000;
    ok = ok && power::mw(keep(80000), keep(-60000)) == -4'800'000;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        const std::int32_t mv = keep(static_cast<std::int32_t>(40000u + i * 3000u));
        const std::int32_t ma = keep(static_cast<std::int32_t>(30000u + i * 1500u));
        const std::int32_t w = power::mw(mv, ma);
        const u64 prod = u64{static_cast<std::uint32_t>(mv)} * static_cast<std::uint32_t>(ma);
        const u64 q = static_cast<std::uint32_t>(w);
        ok = ok && q * 1000u <= prod && prod - q * 1000u < 1000u;   // exact floor, checked without a 64-bit divide
        acc = fnv_step(acc, static_cast<std::uint32_t>(w));
    }

    // The raw_to_ma clamp branch (|raw| >= 20'000'000 gives the chip limit directly) and the rounding clamp below it.
    struct MaRow {
        power::Chip chip;
        std::int32_t raw, want;
    };
    static constexpr MaRow kMa[] = {
        {power::Chip::Ina226, 25'000'000, 26660},   {power::Chip::Ina226, -25'000'000, -26660},
        {power::Chip::Ina226, 10'000'000, 26660},   {power::Chip::Ina228, 9'000'000, 54000},
        {power::Chip::Ina237, 19'000'000, 54000},   {power::Chip::Ina237, -30'000'000, -54000},
        {power::Chip::Ina226, 3'072'000, 20000},
    };
    for (const MaRow& r : kMa) {
        const std::int32_t got = power::raw_to_ma(r.chip, keep(r.raw));
        ok = ok && got == r.want;
        acc = fnv_step(acc, static_cast<std::uint32_t>(got));
    }

    // Average: a sum past 2^32 (div_u64_u16 with hi != 0), a negative one, and the full 128-deep ring (shift path).
    power::Average avg;
    for (int k = 0; k < 5; ++k) avg.push(keep(std::int32_t{1'073'741'824}));
    ok = ok && avg.count() == 5 && avg.mean() == 1'073'741'824;
    acc = fnv_step(acc, static_cast<std::uint32_t>(avg.mean()));
    avg.reset();
    for (int k = 0; k < 5; ++k) avg.push(keep(std::int32_t{-1'500'000'000}));
    ok = ok && avg.mean() == -1'500'000'000;
    acc = fnv_step(acc, static_cast<std::uint32_t>(avg.mean()));
    avg.reset();
    for (std::int32_t k = 0; k < 128; ++k) avg.push(keep(k * 1000));
    ok = ok && avg.count() == power::kAvgLen && avg.mean() == 63500;
    acc = fnv_step(acc, static_cast<std::uint32_t>(avg.mean()));

    touch(o, &power::mw);
    touch(o, &power::raw_to_ma);
    touch(o, &power::raw_to_mv);
    touch_member(o, &power::Average::mean);   // the profile's third-hottest function (docs/dev/MATH_SELFTEST.md)
    o.crc = acc;
    return ok;
}

#if K2_SELFTEST_MATH_OPT
// math_opt: the 64-bit divide helpers the loops above stay clear of.
K2_ST_COLD("math_opt") bool check_math_opt(Out& o) {
    struct Div {
        u64 n;
        std::uint32_t d;
    };
    static constexpr Div kDiv[] = {
        {0xFFFFFFFE00000001ull, 0xFFFFFFFFu}, {0x123456789ABCDEF0ull, 1000003u}, {1ull << 40, 3u},
        {(1ull << 32) + 5u, 7u},             {~0ull, 1u},                        {1ull << 63, 0xFFFFFFFFu},
        {5'000'000'000ull, 65535u},          {0x1'0000'0000ull, 0x10000u},
    };
    // The out-of-line helpers only (mul_div_i32 / mul_div_u32 ship inlined into their callers).
    const auto div = opaque(&math::div_u64_u32);
    const auto div_slow = opaque(&math::div_u64_u32_slow);
    const auto div_i = opaque(&math::div_i64_to_i32);
    const auto div_u = opaque(&math::div_u64_to_u32);
    const auto mw = opaque(&math::mw_of);
    bool ok = true;
    std::uint32_t acc = kFnvBasis;
    for (const Div& c : kDiv) {
        const u64 n = keep(c.n);
        const std::uint32_t d = keep(c.d);
        const u64 q = div(n, d);
        const u64 qs = div_slow(n, d);
        const u64 back = q * d;
        ok = ok && q == qs && back <= n && n - back < d;   // exact floor, checked without a 64-bit divide
        acc = fnv_u64(acc, q);
    }
    ok = ok && div(keep(u64{7}), 0u) == 0 && div_slow(keep(5'000'000'000ull), 0u) == 0;
    ok = ok && div_slow(keep(u64{3}), 7u) == 0 && div_slow(keep(u64{100}), 7u) == 14;

    ok = ok && div_i(keep(i64{-5'000'000'000}), 3) == -1'666'666'666;
    ok = ok && div_i(keep(i64{4'000'000'000}), 7) == 571'428'571;
    ok = ok && div_i(keep(i64{-9}), 2) == -4;
    ok = ok && mw(keep(85000u), keep(54000u)) == 4'590'000u;
    ok = ok && div_u(keep(5'000'000'000ull), 65535u) == 76295u;
    acc = fnv_step(acc, mw(keep(85000u), keep(54000u)));

    touch(o, &math::div_u64_u32_slow);
    touch(o, &math::div_u64_u32);
    touch(o, &math::mw_of);
    touch(o, &math::div_i64_to_i32);
    o.crc = acc;
    return ok;
}
#endif


// ---------------------------------------------------------------------------------------------------------------------
// float check (tolerance, no golden: the target FPU and the host may round differently)

K2_ST_COLD("one_euro") bool check_one_euro(Out& o) {
    // smoothing::OneEuro::update, the filter under the readout (the Readout wrapper ships as a clone bound to the live one).
    const auto update = opaque_m(&smoothing::OneEuro::update);
    smoothing::OneEuro v, i;
    v.configure(smoothing::params(smoothing::Preset::Low));
    i.configure(smoothing::params(smoothing::Preset::Low));
    std::uint32_t acc = kFnvBasis;
    float fv = 0.0f, fi = 0.0f;
    for (std::uint32_t k = 0; k < 32u; ++k) {
        const std::int32_t jitter = static_cast<std::int32_t>(k & 1u ? 15 : -15);
        fv = (v.*update)(static_cast<float>(keep(5000 + jitter)), k * 10u);
        fi = (i.*update)(static_cast<float>(keep(2000 - jitter)), k * 10u);
        acc = fnv_step(acc, static_cast<std::uint32_t>(static_cast<std::int32_t>(fv)));
        acc = fnv_step(acc, static_cast<std::uint32_t>(static_cast<std::int32_t>(fi)));
    }
    touch_member(o, &smoothing::OneEuro::update);
    // The filter state is float, so a tolerance (not a golden) judges the finals: host 5014.95 / 1985.05 (the Low preset follows
    // a 15 mV step at 10 ms), +-3.
    o.crc = acc;
    return fv >= 5012.0f && fv <= 5018.0f && fi >= 1982.0f && fi <= 1988.0f;
}

K2_ST_COLD("blend565") bool check_blend565(Out& o) {
    constexpr std::uint16_t kColors[6] = {0x0000u, 0xFFFFu, 0xF800u, 0x07E0u, 0x001Fu, 0x52AAu};
    const auto blend = opaque(&blend565);
    bool ok = true;
    auto ref_ch = [](unsigned f, unsigned b, unsigned a) { return (f * a + b * (15u - a) + 7u) / 15u; };
    std::uint32_t acc = kFnvBasis;
    for (unsigned i = 0; i < 6u; ++i) {
        const std::uint16_t fg = keep(kColors[i]);
        const std::uint16_t bg = keep(kColors[(i + 2u) % 6u]);
        for (unsigned a = 0; a < 16u; ++a) {
            const std::uint16_t got = blend(fg, bg, a);
            const unsigned er = ref_ch(fg >> 11, bg >> 11, a);
            const unsigned eg = ref_ch((fg >> 5) & 0x3Fu, (bg >> 5) & 0x3Fu, a);
            const unsigned eb = ref_ch(fg & 0x1Fu, bg & 0x1Fu, a);
            ok = ok && got == static_cast<std::uint16_t>((er << 11) | (eg << 5) | eb);
            acc = fnv_step(acc, got);
        }
    }
    touch(o, &blend565);
    o.crc = acc;
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Drawing into RAM. The text / fill paths stream into the lcd sink; here the sink is the selftest's own RAM target (no
// production pixel-sink code, so the image gains no copies of it), and the previous sink (normally none) is put back on every
// exit, so nothing reaches the panel. It mimics the panel's write pointer: row by row inside the window, wrapping at its end.

struct RamTarget {
    std::uint16_t* buf;
    std::uint32_t w, h, x0, y0, x1, y1, cx, cy;
};
RamTarget g_ram{};

K2_ST_BODY("10_ram_sink") void ram_begin(std::uint16_t x0, std::uint16_t y0, std::uint16_t x1, std::uint16_t y1) {
    g_ram.x0 = g_ram.cx = x0;
    g_ram.y0 = g_ram.cy = y0;
    g_ram.x1 = x1;
    g_ram.y1 = y1;
}
[[gnu::always_inline]] inline void ram_put(std::uint16_t c) {
    RamTarget& t = g_ram;
    if (t.cx < t.w && t.cy < t.h) t.buf[t.cy * t.w + t.cx] = c;
    if (++t.cx > t.x1) {
        t.cx = t.x0;
        if (++t.cy > t.y1) t.cy = t.y0;
    }
}
K2_ST_BODY("10_ram_sink") void ram_pixels(const std::uint16_t* px, std::uint32_t n) {
    for (; n; --n) ram_put(*px++);
}
K2_ST_BODY("10_ram_sink") void ram_fill(std::uint16_t c, std::uint32_t n) {
    for (; n; --n) ram_put(c);
}
constexpr lcd::Sink kRamSink{ram_begin, ram_pixels, ram_fill};

struct SinkGuard {
    const lcd::Sink* prev;
    [[gnu::always_inline]] SinkGuard(std::uint16_t* buf, unsigned w, unsigned h) : prev(lcd::get_sink()) {
        g_ram = RamTarget{buf, w, h, 0, 0, 0, 0, 0, 0};
        lcd::set_sink(&kRamSink);
    }
    ~SinkGuard() {
        lcd::set_sink(prev);
        g_ram.buf = nullptr;
    }
    SinkGuard(const SinkGuard&) = delete;
    SinkGuard& operator=(const SinkGuard&) = delete;
};

constexpr std::uint16_t kSentinel = 0xA5A5u;
struct Px {
    std::uint16_t v[1440];   // font_24 "5.00V" is 60 x 24
};

// Where a check's big buffer lives: in the leased scratch arena. An arena smaller than the buffer (2816 B before it was
// grown to 3432 B) cannot hold it; the buffer then lives in one static shared by the checks (they run one at a time), so a
// build with the grown arena has no such static. Init = true value-initialises the object (scratch::make).
inline constexpr std::size_t kSpareBytes = 2880;
template <class T, bool Init = false>
T& big_buffer() {
    if constexpr (sizeof(T) <= scratch::kSize) {
        if constexpr (Init) return scratch::make<T>();
        else return scratch::as<T>();
    } else {
        static_assert(sizeof(T) <= kSpareBytes && alignof(T) <= 8);
        alignas(8) static std::uint8_t spare[kSpareBytes];
        if constexpr (Init) return *::new (static_cast<void*>(spare)) T();
        else return *std::launder(reinterpret_cast<T*>(spare));
    }
}

#ifdef K2_TRUNC_LOG
#define K2_ST_SITE , std::source_location::current()   // a call through a pointer takes no default arguments
#else
#define K2_ST_SITE
#endif
// The view form (a C-string overload exists too, shipped only as a clone): the one the text checks time.
constexpr void (*kGfxTextView)(const Surface &, const Font &, std::int16_t, std::int16_t, std::string_view, std::uint16_t, std::uint16_t,
                               std::int16_t K2_TRUNC_DEF) = &gfx_text;

// One text run drawn at (0,0) of an exactly sized surface, fg white on bg black: every pixel must be one of the 16 blend levels
// (nothing left of the sentinel, so every cell was written), both ends of the ramp must occur, and no glyph may be missing.
// In the window like the other timed helpers: its loop over the pixels is most of the check, and past the window its time
// followed its address (+16k cycles of text_aa from 12 to 8 mod 16, same code).
[[gnu::noinline]] K2_ST_BODY("10_run_text") bool run_text(std::uint32_t& acc, const Font& f, std::string_view text, unsigned cps, Px& buf) {
    const unsigned w = cps * f.adv;
    const unsigned h = f.height;
    const unsigned n = w * h;
    if (n > sizeof(buf.v) / sizeof(buf.v[0])) return false;
    for (unsigned i = 0; i < n; ++i) buf.v[i] = kSentinel;
    const std::uint32_t missing0 = g_missing_glyphs;
    {
        const SinkGuard guard(buf.v, w, h);
        const Surface s{0, 0, static_cast<std::int16_t>(w), static_cast<std::int16_t>(h)};
        opaque(kGfxTextView)(s, f, 0, 0, text, 0xFFFFu, 0u, 0 K2_ST_SITE);
    }
    std::uint16_t lut[16]{};
    for (unsigned a = 0; a < 16u; ++a) lut[a] = opaque(&blend565)(0xFFFFu, 0u, a);
    bool ok = g_missing_glyphs == missing0;
    unsigned fg = 0, bg = 0;
    std::uint16_t prev = lut[0];
    for (unsigned i = 0; i < n; ++i) {
        const std::uint16_t px = buf.v[i];
        if (px != prev) {   // runs of one level are the common case: look the level up only on a change
            bool known = false;
            for (const std::uint16_t l : lut) known = known || l == px;
            ok = ok && known;
            prev = px;
        }
        fg += px == lut[15];
        bg += px == lut[0];
        acc = fnv_step(acc, px);
    }
    return ok && fg > 0 && bg > 0;
}

K2_ST_BODY("10_text_aa") bool check_text_aa(Out& o) {
    if (scratch::held()) return false;
    const scratch::Lease lease("selftest");
    Px& buf = big_buffer<Px>();
    std::uint32_t acc = kFnvBasis;
    bool ok = true;
    // 10 code points: ASCII, the degree sign and the ohm sign (the two-byte UTF-8 path and the compressed font decode).
    // gfx_text_rot ships only as a clone, so the rotated runs are gone.
    ok = ok && run_text(acc, font_16, "9.0V 3A \xC2\xB0\xCE\xA9", 10, buf);
    ok = ok && run_text(acc, font_12, "PDO 20V 5A", 10, buf);
    touch(o, kGfxTextView);
    o.crc = acc;
    return ok;
}

K2_ST_BODY("11_text_big") bool check_text_big(Out& o) {
    if (scratch::held()) return false;
    const scratch::Lease lease("selftest");
    Px& buf = big_buffer<Px>();
    std::uint32_t acc = kFnvBasis;
    bool ok = true;
    ok = ok && run_text(acc, font_24, "5.00V", 5, buf);
    ok = ok && run_text(acc, font_48, "-1", 2, buf);
    // font_48 again, not font_64: the shipping image has no font_64 (kHero is font_48), and linking it only for this
    // check put 2 KB of bitmap in the hot block (the selftest image overflowed it).
    ok = ok && run_text(acc, font_48, "8", 1, buf);
    touch(o, kGfxTextView);
    o.crc = acc;
    return ok;
}

K2_ST_COLD("gfx_fill") bool check_gfx_fill(Out& o) {
    if (scratch::held()) return false;
    const scratch::Lease lease("selftest");
    Px& buf = big_buffer<Px>();
    constexpr int kW = 100, kH = 12;
    const Surface s{0, 0, kW, kH};
    bool ok = true;
    std::uint32_t acc = kFnvBasis;

    // fill_except: a ground with holes (overlapping, clipped at the right and at the top-left).
    {
        for (int i = 0; i < kW * kH; ++i) buf.v[i] = kSentinel;
        static constexpr Box kHoles[4] = {{10, 2, 20, 4}, {25, 3, 10, 6}, {90, 8, 30, 10}, {-5, -3, 8, 6}};
        {
            const SinkGuard guard(buf.v, kW, kH);
            opaque(&fill_except)(s, Box{0, 0, kW, kH}, kHoles, 4, 0x1234u);
        }
        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                bool hole = false;
                for (const Box& b : kHoles) hole = hole || (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h);
                const std::uint16_t want = hole ? kSentinel : 0x1234u;
                ok = ok && buf.v[y * kW + x] == want;
                acc = fnv_step(acc, buf.v[y * kW + x]);
            }
        }
    }
    // gfx_fill: three rectangles, the last two cut by the surface edges, applied in order.
    {
        for (int i = 0; i < kW * kH; ++i) buf.v[i] = kSentinel;
        struct R {
            int x, y, w, h;
            std::uint16_t c;
        };
        static constexpr R kR[3] = {{5, 1, 30, 4, 0x07E0u}, {-4, 9, 20, 6, 0xF800u}, {95, 0, 20, 3, 0x001Fu}};
        {
            const SinkGuard guard(buf.v, kW, kH);
            const auto fill = opaque(&gfx_fill_packed);   // the body that ships out of line; gfx_fill itself is inline
            for (const R& r : kR) {
                fill(s, gfx_pair(static_cast<std::int16_t>(keep(r.x)), static_cast<std::int16_t>(keep(r.y))),
                     gfx_pair(static_cast<std::int16_t>(r.w), static_cast<std::int16_t>(r.h)), r.c);
            }
        }
        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                std::uint16_t want = kSentinel;
                for (const R& r : kR) {
                    if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) want = r.c;
                }
                ok = ok && buf.v[y * kW + x] == want;
                acc = fnv_step(acc, buf.v[y * kW + x]);
            }
        }
    }
    touch(o, &gfx_fill_packed);
    touch(o, &fill_except);
    o.crc = acc;
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// memcpy / memmove / memset / strlen: small and ~1 KB, aligned and not. The reference is a volatile byte loop (a plain one
// would be turned back into a mem* call).

K2_ST_BODY("06_mem_ops") bool check_mem_ops(Out& o) {
    if (scratch::held()) return false;
    const scratch::Lease lease("selftest");
    // Two halves of the arena. The checks below touch at most 1035 B of each, so a smaller arena (2816 B before the
    // arena was grown) only shrinks the halves; the sums do not depend on the offsets.
    constexpr std::size_t kHalf = scratch::kSize / 2 < 1716 ? scratch::kSize / 2 : 1716;
    static_assert(kHalf >= 1100);
    std::uint8_t* const a = scratch::arena();
    std::uint8_t* const b = a + kHalf;
    volatile std::uint8_t* const va = a;
    volatile std::uint8_t* const vb = b;
    auto pat = [](unsigned k) { return static_cast<std::uint8_t>(k * 37u + 11u); };
    constexpr unsigned kGuard = 8;
    std::uint32_t acc = kFnvBasis;
    bool ok = true;
    auto eat = [&](std::uint8_t v) { acc = (acc ^ v) * 16777619u; };

    struct Cp {
        unsigned n, so, d;
    };
    static constexpr Cp kCp[] = {{7, 0, 0}, {33, 1, 2}, {255, 3, 1}, {1024, 0, 0}, {1024, 1, 3}};
    for (const Cp& c : kCp) {
        for (unsigned k = 0; k < c.so + c.n; ++k) va[k] = pat(k + c.n);
        for (unsigned k = 0; k < c.d + c.n + kGuard; ++k) vb[k] = 0xEE;
        std::memcpy(b + keep(c.d), a + keep(c.so), keep(c.n));
        for (unsigned k = 0; k < c.d + c.n + kGuard; ++k) {
            const bool in = k >= c.d && k < c.d + c.n;
            const std::uint8_t want = in ? pat(c.so + (k - c.d) + c.n) : std::uint8_t{0xEE};
            const std::uint8_t got = vb[k];
            ok = ok && got == want;
            eat(got);
        }
    }

    struct Set {
        unsigned n, off;
        std::uint8_t val;
    };
    static constexpr Set kSet[] = {{9, 1, 0x5A}, {1024, 0, 0xC3}, {1021, 3, 0x7E}};
    for (const Set& c : kSet) {
        for (unsigned k = 0; k < c.off + c.n + kGuard; ++k) vb[k] = 0x11;
        std::memset(b + keep(c.off), keep(static_cast<int>(c.val)), keep(c.n));
        for (unsigned k = 0; k < c.off + c.n + kGuard; ++k) {
            const bool in = k >= c.off && k < c.off + c.n;
            const std::uint8_t got = vb[k];
            ok = ok && got == (in ? c.val : std::uint8_t{0x11});
            eat(got);
        }
    }

    constexpr unsigned kMv = 590, kSpan = 600;
    for (unsigned k = 0; k < kSpan; ++k) va[k] = pat(k);
    std::memmove(a + keep(3u), a + keep(0u), keep(kMv));   // overlap, destination above the source: copied backwards
    for (unsigned k = 0; k < kSpan; ++k) {
        const std::uint8_t want = k < 3 ? pat(k) : k < 3 + kMv ? pat(k - 3) : pat(k);
        const std::uint8_t got = va[k];
        ok = ok && got == want;
        eat(got);
    }
    for (unsigned k = 0; k < kSpan; ++k) va[k] = pat(k);
    std::memmove(a + keep(0u), a + keep(5u), keep(kMv));   // overlap, destination below the source: copied forwards
    for (unsigned k = 0; k < kSpan; ++k) {
        const std::uint8_t want = k < kMv ? pat(k + 5) : pat(k);
        const std::uint8_t got = va[k];
        ok = ok && got == want;
        eat(got);
    }

    for (unsigned off : {1u, 3u}) {
        for (unsigned k = 0; k < 40; ++k) vb[off + k] = static_cast<std::uint8_t>('a' + k % 26);
        vb[off + 40] = 0;
        const std::size_t n = std::strlen(reinterpret_cast<const char*>(b + keep(off)));
        ok = ok && n == 40;
        eat(static_cast<std::uint8_t>(n));
    }
    vb[0] = 0;
    ok = ok && std::strlen(reinterpret_cast<const char*>(b + keep(0u))) == 0;

    touch(o, static_cast<void* (*)(void*, const void*, std::size_t)>(&std::memcpy));
    touch(o, static_cast<void* (*)(void*, const void*, std::size_t)>(&std::memmove));
    touch(o, static_cast<void* (*)(void*, int, std::size_t)>(&std::memset));
    touch(o, static_cast<std::size_t (*)(const char*)>(&std::strlen));
    o.crc = acc;
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// fmt::format against a 32-bit reference formatter

// Reference for one integer conversion: digits, then a sign and padding (zero padding puts the sign first).
std::size_t ref_num(char* out, bool neg, std::uint32_t mag, unsigned base, unsigned width, bool zero) {
    char d[12];
    unsigned nd = 0;
    do {
        const unsigned r = mag % base;
        d[nd++] = static_cast<char>(r < 10 ? '0' + r : 'A' + (r - 10));
        mag /= base;
    } while (mag);
    const unsigned len = nd + (neg ? 1u : 0u);
    unsigned pad = width > len ? width - len : 0u;
    std::size_t k = 0;
    if (zero) {
        if (neg) out[k++] = '-';
        while (pad--) out[k++] = '0';
    } else {
        while (pad--) out[k++] = ' ';
        if (neg) out[k++] = '-';
    }
    while (nd) out[k++] = d[--nd];
    out[k] = '\0';
    return k;
}

template <class... A>
bool fmt_is(const char* want, const char* f, A... a) {
    char b[48];
    const std::size_t n = fmt::format(b, f, a...);
    return n == std::strlen(want) && std::strcmp(b, want) == 0;
}

K2_ST_COLD("fmt_line") bool check_fmt_line(Out& o) {
    bool ok = true;
    ok = ok && fmt_is("-5", "%d", keep(-5));
    ok = ok && fmt_is("   42|", "%5d|", keep(42));
    ok = ok && fmt_is("00042", "%05d", keep(42));
    ok = ok && fmt_is("-0042", "%05d", keep(-42));
    ok = ok && fmt_is("  -42", "%5d", keep(-42));
    ok = ok && fmt_is("4000000000 BEEF 1F Q%", "%u %x %X %c%%", keep(4000000000u), keep(0xBEEFu), keep(0x1Fu), static_cast<int>('Q'));
    ok = ok && fmt_is("abc|(null)", "%s|%s", "abc", static_cast<const char*>(nullptr));
    ok = ok && fmt_is("DEADBEEF", "%08X", keep(0xDEADBEEFu));
    ok = ok && fmt_is("-2147483648", "%d", keep(-2147483647 - 1));
    {
        char small[8];
        const std::size_t n = fmt::format(small, "%d%d", keep(12345), keep(678901));
        ok = ok && n == 7 && std::strcmp(small, "1234567") == 0;   // cut to size-1, NUL-terminated
    }

    std::uint32_t acc = kFnvBasis;
    char got[64], want[64];
    for (std::uint32_t i = 0; i < 24u; ++i) {
        const int mv = keep(static_cast<int>(-5000 + static_cast<int>(i) * 1237));
        const int ma = keep(static_cast<int>(i) * 313 - 2000);
        const std::uint32_t hex = keep(0x1F2E3Du * (i + 1u));
        const char* const s = (i & 1u) ? "on" : "off";
        const char c = static_cast<char>('a' + i % 26u);
        const std::size_t n = fmt::format(got, "%2u. %5d mV %4d mA %06X %s%c", i, mv, ma, hex, s, c);
        // The reference, piece by piece.
        std::size_t k = ref_num(want, false, i, 10, 2, false);
        want[k++] = '.';
        want[k++] = ' ';
        k += ref_num(want + k, mv < 0, mv < 0 ? 0u - static_cast<std::uint32_t>(mv) : static_cast<std::uint32_t>(mv), 10, 5, false);
        std::memcpy(want + k, " mV ", 4);
        k += 4;
        k += ref_num(want + k, ma < 0, ma < 0 ? 0u - static_cast<std::uint32_t>(ma) : static_cast<std::uint32_t>(ma), 10, 4, false);
        std::memcpy(want + k, " mA ", 4);
        k += 4;
        k += ref_num(want + k, false, hex, 16, 6, true);
        want[k++] = ' ';
        for (const char* p = s; *p; ++p) want[k++] = *p;
        want[k++] = c;
        want[k] = '\0';
        ok = ok && n == k && std::strcmp(got, want) == 0;
        acc = fnv_step(acc, static_cast<std::uint32_t>(n));
        acc = fnv_str(acc, got);
    }
    touch(o, &fmt::format);
    o.crc = acc;
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// PD codec: Source_Capabilities decode, PDO / RDO decode, VDM and e-marker parsing

constexpr std::uint32_t kPdoFixed5 = (100u << 10) | 300u | (1u << 23);      // 5 V 3 A, EPR mode capable
constexpr std::uint32_t kPdoFixed9 = (180u << 10) | 300u;                   // 9 V 3 A
constexpr std::uint32_t kPdoFixed15 = (300u << 10) | 300u;                  // 15 V 3 A
constexpr std::uint32_t kPdoFixed20 = (400u << 10) | 500u;                  // 20 V 5 A
constexpr std::uint32_t kPdoPps = (3u << 30) | (210u << 17) | (33u << 8) | 100u;   // 3.3..21 V 5 A
constexpr std::uint32_t kPdoEprAvs = (3u << 30) | (1u << 28) | (300u << 17) | (150u << 8) | 140u;   // 15..30 V, 140 W
constexpr std::uint32_t kPdoSprAvs15 = (3u << 30) | (2u << 28) | (300u << 10);
constexpr std::uint32_t kPdoSprAvs20 = (3u << 30) | (2u << 28) | (300u << 10) | 500u;
constexpr std::uint32_t kFivePdos[5] = {kPdoFixed5, kPdoFixed9, kPdoFixed15, kPdoFixed20, kPdoPps};

inline void put32(std::uint8_t* p, std::uint32_t v) { __builtin_memcpy(p, &v, 4); }

// A SourceCaps of the first n of kFivePdos, laid out the way the engine's decoder leaves it (that decoder, decode_source_caps,
// ships inlined into the engine's clone bound to the live link): each PDO through the out-of-line pd::decode_pdo.
void make_caps(pd::SourceCaps& caps, unsigned n) {
    caps = {};
    for (unsigned i = 0; i < n; ++i) caps.pdos[i] = opaque(&pd::decode_pdo)(kFivePdos[i]);
    caps.valid = true;
    caps.num_pdos = static_cast<std::uint8_t>(n);
    caps.active_cc = 1;
    caps.spec_rev = 2;
}

K2_ST_BODY("02_pd_codec") bool check_pd_codec(Out& o) {
    // The decoders pd::Engine::on_message runs on each message (on_message itself ships only as a clone bound to the live
    // engine): PDO and RDO decode, the current limit, VDM and e-marker parsing.
    const auto pdo = opaque(&pd::decode_pdo);
    const auto rdo = opaque(&pd::decode_rdo);
    const auto limit = opaque(&pd::current_limit_ma);
    const auto vdm = opaque(&pd::parse_vdm);
    bool ok = true;
    std::uint32_t acc = kFnvBasis;

    for (unsigned i = 0; i < 24u; ++i) {
        const unsigned k = keep(i) % 5u;
        const std::uint32_t raw = kFivePdos[k];
        const pd::Pdo p = pdo(raw);
        ok = ok && p.raw == raw;
        if (k < 4) {
            ok = ok && p.type == pd::PdoType::Fixed && p.max_mv == ((raw >> 10) & 0x3FFu) * 50u && p.max_ma == (raw & 0x3FFu) * 10u;
        } else {
            ok = ok && p.type == pd::PdoType::Pps && p.max_mv == ((raw >> 17) & 0xFFu) * 100u &&
                 p.min_mv == ((raw >> 8) & 0xFFu) * 100u && p.max_ma == (raw & 0x7Fu) * 50u;
        }
        acc = fnv_step(acc, p.max_mv);
        acc = fnv_step(acc, p.max_ma);
        acc = fnv_step(acc, p.min_mv);
    }

    // PDO flavours the five above do not cover.
    const pd::Pdo epr = pdo(keep(kPdoEprAvs));
    ok = ok && epr.type == pd::PdoType::Avs && epr.max_mv == 30000 && epr.min_mv == 15000 && epr.max_ma == 4666;
    const pd::Pdo avs15 = pdo(keep(kPdoSprAvs15)), avs20 = pdo(keep(kPdoSprAvs20));
    ok = ok && avs15.type == pd::PdoType::Avs && avs15.max_mv == 15000 && avs15.min_mv == 9000 && avs15.max_ma == 3000;
    ok = ok && avs20.type == pd::PdoType::Avs && avs20.max_mv == 20000 && avs20.max_ma == 5000;
    const pd::Pdo f20 = pdo(kPdoFixed20);
    ok = ok && limit(f20, keep<std::uint16_t>(12000)) == 5000;
    acc = fnv_step(acc, epr.max_ma);
    acc = fnv_step(acc, avs15.max_mv);
    acc = fnv_step(acc, avs20.max_ma);
    acc = fnv_step(acc, limit(avs15, keep<std::uint16_t>(12000)));
    acc = fnv_step(acc, limit(avs20, keep<std::uint16_t>(18000)));

    // RDOs as a sink sends them: fixed PDO 3 at 3 A with the EPR bit, PPS PDO 5 at 9 V 2 A.
    {
        const pd::Pdo f15 = pdo(kPdoFixed15), pps = pdo(kPdoPps);
        const std::uint32_t r1 = (3u << 28) | (1u << 22) | (keep(300u) << 10) | 300u;
        const pd::Rdo d1 = rdo(r1, &f15);
        ok = ok && d1.pos == 3 && d1.kind == pd::PdoType::Fixed && d1.mv == 15000 && d1.op_ma == 3000 && d1.max_ma == 3000 &&
             (d1.flags & pd::kRdoFEpr) != 0;
        const std::uint32_t r2 = (5u << 28) | (keep(9000u / 20u) << 9) | (2000u / 50u);
        const pd::Rdo d2 = rdo(r2, &pps);
        ok = ok && d2.pos == 5 && d2.kind == pd::PdoType::Pps && d2.mv == 9000 && d2.op_ma == 2000 && (d2.flags & pd::kRdoFEpr) == 0;
        acc = fnv_step(fnv_step(acc, r1), r2);
        acc = fnv_step(fnv_step(acc, d1.mv), d2.mv);
    }

    // Vendor_Defined messages: Discover Identity, SVIDs and Modes ACKs.
    {
        constexpr std::uint32_t kAck = (1u << 15) | (1u << 6);
        pd::VdmInfo info;
        std::uint8_t m[16];
        put32(m, (0xFF00u << 16) | kAck | 1u);
        put32(m + 4, 0x05ACu);
        put32(m + 8, 0u);
        put32(m + 12, (static_cast<std::uint32_t>(keep<std::uint16_t>(0x7517)) << 16) | 0x0001u);
        vdm(info, std::span<const std::uint8_t>(m, 16));
        ok = ok && info.identity.valid && info.identity.vid == 0x05AC && info.identity.pid == 0x7517 && info.identity.model != nullptr;
        std::uint8_t sv[12];
        put32(sv, (0xFF00u << 16) | kAck | 2u);
        put32(sv + 4, (0x05ACu << 16) | 0x2E87u);
        put32(sv + 8, 0xFF01u << 16);
        vdm(info, std::span<const std::uint8_t>(sv, 12));
        ok = ok && info.num_svids == 3 && info.svids[0] == 0x05AC && info.svids[1] == 0x2E87 && info.svids[2] == 0xFF01;
        std::uint8_t md[8];
        put32(md, (0x2E87u << 16) | kAck | 3u);
        put32(md + 4, 0x42u);
        vdm(info, std::span<const std::uint8_t>(md, 8));
        ok = ok && info.modes_svid == 0x2E87 && info.num_modes == 1 && info.modes[0] == 0x42;
        acc = fnv_step(acc, info.identity.vid);
        acc = fnv_step(acc, info.identity.pid);
        acc = fnv_step(acc, info.num_svids);
        acc = fnv_step(acc, info.modes[0]);
    }

    // An e-marker: a 5 A / 50 V passive cable.
    {
        std::uint8_t b[20];
        put32(b, (0xFF00u << 16) | (1u << 15) | (1u << 13) | (1u << 6) | 1u);   // SVDM 2.0 ACK: the cable VDO with the EPR bit
        put32(b + 4, (3u << 27) | 0x2E87u);
        put32(b + 8, 0u);
        put32(b + 12, 0u);
        put32(b + 16, 0x640u | (2u << 18) | (1u << 13) | (1u << 17));
        // A direct call with literal sizes, not through a pointer: the shipping copy is specialised for its callers' argument ranges
        // (a pointer call would undo that and change its size).
        const pd::Emarker e = pd::parse_emarker(std::span<const std::uint8_t>(b, 20), 5u);
        ok = ok && e.valid && e.max_current_a == 5 && e.max_voltage_v == 50 && e.epr_capable && e.max_power_w == 240;
        acc = fnv_step(acc, e.max_power_w);
        acc = fnv_step(acc, e.max_voltage_v);
    }

    touch(o, &pd::decode_pdo);
    touch(o, &pd::decode_rdo);
    touch(o, &pd::parse_vdm);   // past the window: an accepted gap (docs/dev/MATH_SELFTEST.md, "Known gaps")
    o.crc = acc;
    return ok;
}

// PD sink planning: Request decisions over a SourceCaps, RDO encoders, lookup and the Sink Capabilities Extended block.
// The pd_sink rig (and the result_rows grid) built in the arena with every constructor inlined here (flatten): the shipping
// image builds its one Sink in place and inlines the grid's constructor, so it has no out-of-line constructor for this to call.
// Out of line and outside the slack (its section is cold): the constructors are setup, not the code the check times.
template <class R>
[[gnu::noinline, gnu::flatten]] K2_ST_COLD("pd_sink_rig") R& make_rig() {
    return scratch::make<R>();
}

K2_ST_BODY("01_pd_sink") bool check_pd_sink(Out& o) {
    // A local pd::Sink, bound to local caps and never wired to the driver: trigger() plans and queues each Request
    // (send_request, queue), tick() runs its timers, detach() resets it. Nothing reaches the wire: the driver alone takes
    // queued messages, and only from the live sink. Plus pd::lookup_held, the held-level lookup of a re-announce.
    if (scratch::held()) return false;
    const scratch::Lease lease("selftest");
    struct Rig {
        pd::SourceCaps caps;   // the five PDOs, then an EPR AVS PDO at position 8
        pd::SourceCaps none;   // nothing bound to plan against
        pd::Sink sink;
    };
    static_assert(sizeof(Rig) <= scratch::kSize, "the rig fits the arena");
    Rig& r = make_rig<Rig>();
    make_caps(r.caps, 5);
    r.caps.pdos[7] = opaque(&pd::decode_pdo)(kPdoEprAvs);
    r.caps.num_pdos = 8;
    pd::Sink& s = r.sink;
    s.bind(&r.caps);
    s.set_never_hard_reset(true);
    const auto trigger = opaque_m(&pd::Sink::trigger);
    const auto tick = opaque_m(&pd::Sink::tick);
    const auto detach = opaque_m(&pd::Sink::detach);

    struct Row {
        std::uint8_t pos;
        std::uint16_t mv, ma;
        bool hunt;
        std::uint32_t cap;
        pd::Err err;
        std::uint16_t want_mv, want_ma;   // 0 = not checked
    };
    static constexpr Row kRows[] = {
        {1, 0, 0, false, 20000, pd::Err::Ok, 5000, 3000},
        {3, 0, 2000, false, 20000, pd::Err::Ok, 15000, 2000},
        {3, 0, 0, false, 20000, pd::Err::Ok, 15000, 3000},
        {4, 0, 0, false, 9000, pd::Err::OverCap, 0, 0},
        {4, 0, 0, false, 20000, pd::Err::Ok, 20000, 5000},
        {4, 0, 6000, true, 20000, pd::Err::Ok, 20000, 6000},
        {4, 0, 12000, true, 20000, pd::Err::Ok, 20000, 10230},
        {5, 5000, 2000, false, 20000, pd::Err::Ok, 5000, 2000},
        {5, 30000, 0, false, 36000, pd::Err::Ok, 21000, 5000},
        {5, 1000, 500, false, 36000, pd::Err::Ok, 3300, 500},
        {5, 0, 0, false, 12000, pd::Err::Ok, 12000, 5000},
        {6, 0, 0, false, 36000, pd::Err::BadPos, 0, 0},
        {9, 0, 0, false, 36000, pd::Err::Ok, 0, 0},   // EPR position: the EPR entry is queued first
    };
    bool ok = true;
    std::uint32_t acc = kFnvBasis;
    std::uint32_t now = 1000;
    for (const Row& w : kRows) {
        pd::Choice c;
        c.pos = w.pos;
        c.mv = keep(w.mv);
        c.ma = w.ma;
        c.hunt = w.hunt;
        s.set_cap_mv(keep(w.cap));
        const pd::Err e = (s.*trigger)(c, now);
        ok = ok && e == w.err;
        const pd::Plan& p = s.plan();
        if (e == pd::Err::Ok && w.pos < 8) {
            ok = ok && s.status().state == pd::SinkState::Requesting && p.pos == w.pos && (p.rdo >> 28) == w.pos;
            ok = ok && (w.want_mv == 0 || p.mv == w.want_mv) && (w.want_ma == 0 || p.ma == w.want_ma);
            ok = ok && (p.rdo & (1u << 22)) != 0;   // caps offer EPR: every RDO says so
            acc = fnv_step(acc, p.rdo);
        } else if (e == pd::Err::Ok) {
            ok = ok && s.status().state == pd::SinkState::EprEntering;
        }
        acc = fnv_step(acc, static_cast<std::uint32_t>(e));
        acc = fnv_step(acc, static_cast<std::uint32_t>(s.status().state));
        (s.*tick)(now + 1);
        acc = fnv_step(acc, static_cast<std::uint32_t>(s.status().state));
        (s.*detach)();
        ok = ok && s.status().state == pd::SinkState::Idle;
        now += 50;
    }
    // A Request left unanswered: past tSenderResponse tick() gives up (never a Hard Reset: set_never_hard_reset).
    {
        pd::Choice c;
        c.pos = 3;
        ok = ok && (s.*trigger)(c, now) == pd::Err::Ok;
        for (std::uint32_t t = 1; t <= 64u; t += 9u) (s.*tick)(now + t);
        (s.*tick)(now + 1000);
        acc = fnv_step(acc, static_cast<std::uint32_t>(s.status().state));
        acc = fnv_step(acc, static_cast<std::uint32_t>(s.status().result));
        (s.*detach)();
    }
    s.bind(&r.none);
    {
        pd::Choice c;
        c.pos = 1;
        ok = ok && (s.*trigger)(c, now) == pd::Err::NoCaps;
    }

    // The held-level lookup. A table, not six unrolled calls: the body must fit the zero-wait slack (about 100 B less).
    struct Held {
        std::uint16_t mv;
        pd::PdoType type;
        std::uint8_t pos;
    };
    static constexpr Held kHeld[] = {
        {15000, pd::PdoType::Fixed, 3}, {12000, pd::PdoType::Fixed, 0}, {9000, pd::PdoType::Pps, 5},
        {25000, pd::PdoType::Pps, 0},   {20000, pd::PdoType::Avs, 8},   {40000, pd::PdoType::Avs, 0},
    };
    const auto held = opaque(&pd::lookup_held);
    for (const Held& h : kHeld) ok = ok && held(r.caps, keep(h.mv), 3000, h.type).pos == h.pos;

    touch_member(o, pd::SinkSelftest::send_request());
    touch_member(o, pd::SinkSelftest::queue());
    touch_member(o, &pd::Sink::tick);
    touch(o, &pd::lookup_held);   // past the window: an accepted gap (docs/dev/MATH_SELFTEST.md, "Known gaps")
    o.crc = acc;
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------

#if K2_SELFTEST_TUFIFO
// TinyUSB's FIFO (the HID log / CDC path): config, wrap-around write and read, overflow refused.
K2_ST_BODY("08_tu_fifo") bool check_tu_fifo(Out& o) {
    if (scratch::held()) return false;
    const scratch::Lease lease("selftest");
    struct Buf {
        tu_fifo_t f;
        std::uint8_t store[256];
        std::uint8_t in[300];
        std::uint8_t out[300];
    };
    Buf& b = scratch::as<Buf>();
    auto pat = [](unsigned k) { return static_cast<std::uint8_t>(k * 37u + 11u); };
    for (unsigned k = 0; k < 300u; ++k) {
        b.in[k] = pat(k);
        b.out[k] = 0;
    }
    bool ok = true;
    std::uint32_t acc = kFnvBasis;
    tu_fifo_config(&b.f, b.store, 256, false);
    ok = ok && tu_fifo_write_n(&b.f, b.in, keep<std::uint16_t>(200)) == 200;
    ok = ok && tu_fifo_read_n(&b.f, b.out, keep<std::uint16_t>(80)) == 80;
    ok = ok && tu_fifo_write_n(&b.f, b.in + 200, 100) == 100;   // wraps the storage
    ok = ok && tu_fifo_count(&b.f) == 220;
    ok = ok && tu_fifo_write_n(&b.f, b.in + 100, 100) == 36;   // only the room left is taken
    ok = ok && tu_fifo_count(&b.f) == 256 && tu_fifo_remaining(&b.f) == 0;
    ok = ok && tu_fifo_read_n(&b.f, b.out + 80, 256) == 256;
    for (unsigned j = 0; j < 256u; ++j) {
        const std::uint8_t want = j < 120 ? pat(80 + j) : j < 220 ? pat(200 + (j - 120)) : pat(100 + (j - 220));
        ok = ok && b.out[80 + j] == want;
        acc = fnv_step(acc, b.out[80 + j]);
    }
    ok = ok && tu_fifo_empty(&b.f) && tu_fifo_count(&b.f) == 0;
    touch(o, &tu_fifo_write_n_access_mode);
    touch(o, &tu_fifo_read_n_access_mode);
    o.crc = acc;
    return ok;
}

// systick: ticks() and micros(), the clock every wait and deadline loop polls (ticks() is the profile's second-hottest
// function). Invariants, no golden: the values depend on when the check runs. With IRQs masked the tick handler cannot run,
// sample() covers one pending wrap, and the 512 reads take far less than the 1 ms reload, so neither sequence steps back.
K2_ST_BODY("04_systick") bool check_systick(Out& o) {
    bool ok = true;
    std::uint32_t steps = 0;
    std::uint32_t t = systick::ticks();
    for (unsigned i = 0; i < 256u; ++i) {
        const std::uint32_t n = systick::ticks();
        ok = ok && n - t < 0x8000'0000u;
        steps += n != t;
        t = n;
    }
    std::uint32_t u = systick::micros();
    for (unsigned i = 0; i < 256u; ++i) {
        const std::uint32_t n = systick::micros();
        ok = ok && n - u < 0x8000'0000u;
        u = n;
    }
    touch(o, &systick::ticks);
    touch(o, &systick::micros);
    o.crc = fnv_step(kFnvBasis, ok ? 1u : 0u);
    return ok && steps > 0;
}
#endif

// buttons: ButtonDetector::update, which the main loop calls for every key on every pass, over a scripted 2 ms-step timeline:
// a 6 ms bounce (no event), a short press (Short on the debounced release), a long press (Long at 500 ms, no Short) and a
// 5 s hold (Long, then Hold).
K2_ST_BODY("12_buttons") bool check_buttons(Out& o) {
    struct Seg {
        bool down;
        std::uint16_t ms;
    };
    static constexpr Seg kScript[] = {{false, 40}, {true, 6},   {false, 30},  {true, 80}, {false, 60},
                                      {true, 700}, {false, 60}, {true, 5200}, {false, 60}};
    ButtonDetector d;
    std::uint32_t now = 0;
    std::uint32_t acc = kFnvBasis;
    std::uint32_t count[4] = {};
    for (const Seg& s : kScript) {
        for (std::uint32_t t = 0; t < s.ms; t += 2u, now += 2u) {
            const ButtonEvent e = d.update(keep(s.down), now);
            ++count[static_cast<unsigned>(e) & 3u];
            if (e != ButtonEvent::None) acc = fnv_step(acc, (now << 2) | static_cast<unsigned>(e));
        }
    }
    const bool ok = count[unsigned(ButtonEvent::Short)] == 1 && count[unsigned(ButtonEvent::Long)] == 2 &&
                    count[unsigned(ButtonEvent::Hold)] == 1 && !d.pressed();
    touch_member(o, &ButtonDetector::update);
    o.crc = acc;
    return ok;
}

// result_rows: result_layout::row_tokens, the Results grid's row builder (the charger-test page calls it for every row it paints),
// over a canned compact grid: the PD row of a 5-level fixed + 2-APDO PPS charger (test_result_layout's baseus fixture, its PD
// steps), an FCP legacy row, a folded "Skipped" row and a header. build_compact, which makes the grid from the steps, ships
// only as a clone bound to its callers (.constprop), so the grid is written by hand here, in build_compact's row format.
// The sum hashes the fields (label, tones, each token's text, tone, chip, kind, level), not the struct bytes: no padding in it.
namespace rl_fixture {
using A = charger_test::Algorithm;
using V = charger_test::Verdict;
using G = charger_test::Group;
constexpr charger_test::Step step(A a, unsigned mv, V v, std::uint8_t pos = 0, std::uint32_t pdo = 0,
                                  charger_test::Reason r = charger_test::Reason::None) {
    charger_test::Step s;
    s.group = a == A::Qc2 ? G::Qc2 : a == A::Qc3 ? G::Qc3 : a == A::Fcp ? G::Fcp : G::Pd;   // charger_test::group(), for these
    s.algorithm = a;
    s.pos = pos;
    s.mv = static_cast<std::uint16_t>(mv);
    s.verdict = v;
    s.reason = r;
    s.pdo = pdo;
    return s;
}
constexpr charger_test::Step kSteps[] = {
    step(A::Pd3Fixed, 5000, V::Pass, 1, 167874860u),   step(A::Pd3Fixed, 9000, V::Pass, 2, 184620u),
    step(A::Pd3Fixed, 12000, V::Fail, 3, 246060u),     step(A::Pd3Fixed, 15000, V::Pass, 4, 307500u),
    step(A::Pd3Fixed, 20000, V::Skip, 5, 409935u, charger_test::Reason::CableLimit),
    step(A::Pps, 5000, V::Pass, 6, 3235656292u),       step(A::Pps, 8000, V::Fail, 6, 3235656292u),
    step(A::Pps, 11000, V::Pass, 6, 3235656292u),      step(A::Pps, 5000, V::Pass, 7, 3248763456u),
    step(A::Pps, 21000, V::Pass, 7, 3248763456u),
    step(A::Qc2, 5000, V::Skip, 0, 0, charger_test::Reason::PdActive),
    step(A::Qc3, 5000, V::Skip, 0, 0, charger_test::Reason::PdActive),
    step(A::Fcp, 5000, V::Pass),                       step(A::Fcp, 9000, V::Fail),
};
}  // namespace rl_fixture

K2_ST_BODY("14_result_rows") bool check_result_rows(Out& o) {
    namespace rl = result_layout;
    using rl_fixture::A;
    if (scratch::held()) return false;
    const scratch::Lease lease("selftest");
    struct Rig {
        rl::CompactGrid g;
        rl::RowTokens rt;
    };
    static_assert(sizeof(Rig) <= scratch::kSize, "the grid and one row's tokens fit the arena");
    Rig& r = make_rig<Rig>();   // the grid's constructor ships inlined only: built in the flattened helper
    r.g.rows[0] = {rl::CompactKind::Header, static_cast<std::uint8_t>(rl::Section::UsbPd), 0, 0, 0};
    r.g.rows[1] = {rl::CompactKind::Pd, 0, 0, 0, 0};
    r.g.rows[2] = {rl::CompactKind::Header, static_cast<std::uint8_t>(rl::Section::Huawei), 0, 0, 0};
    r.g.rows[3] = {rl::CompactKind::Legacy, static_cast<std::uint8_t>(A::Fcp), 0, 0, 0};
    r.g.rows[4] = {rl::CompactKind::Collapsed, static_cast<std::uint8_t>(rl::Tone::Caution), 1, 0, 0};
    r.g.collapsed_masks[1] = charger_test::bit(A::Qc2) | charger_test::bit(A::Qc3);
    r.g.row_count = 5;
    const std::span<const charger_test::Step> steps(rl_fixture::kSteps);
    std::uint32_t acc = kFnvBasis;
    bool ok = true;
    for (std::size_t row = 0; row < r.g.row_count; ++row) {
        opaque(&rl::row_tokens)(r.g, row, steps, ctsweep::View{}, r.rt);
        acc = fnv_step(acc, (static_cast<std::uint32_t>(r.rt.count) << 8) | static_cast<std::uint32_t>(r.rt.label_tone) |
                                (r.rt.label_sweep ? 0x10000u : 0u));
        for (const char* p = r.rt.label; *p; ++p) acc = fnv_step(acc, static_cast<std::uint8_t>(*p));
        for (std::size_t k = 0; k < r.rt.count; ++k) {
            const rl::Token& t = r.rt.toks[k];
            for (const char* p = t.text; *p; ++p) acc = fnv_step(acc, static_cast<std::uint8_t>(*p));
            acc = fnv_step(acc, static_cast<std::uint32_t>(t.tone) | (t.chip ? 0x100u : 0u) | (t.glue ? 0x200u : 0u) |
                                    (t.epr ? 0x400u : 0u) | (static_cast<std::uint32_t>(t.kind) << 12) |
                                    (static_cast<std::uint32_t>(t.sweep) << 16) | (static_cast<std::uint32_t>(t.mv) << 20));
        }
        ok = ok && (row == 0 || row == 2 || r.rt.count > 0);   // every non-header row says something
    }
    touch(o, &rl::row_tokens);
    o.crc = acc;
    return ok;
}

#if K2_SELFTEST_TUFIFO
// ---------------------------------------------------------------------------------------------------------------------
// Hardware reads (class io: the bus sets the time, so the gate judges their placement, zw, not their cycles). Reads only: no
// register they touch changes on a read, and nothing is written.

// ina_read: power::sample_now(), two INA226 register reads (shunt and bus voltage) over the bit-banged I2C bus and their
// conversion, once; then power::read(), the averaged readout the pages show. Once only: the INA bus times its half-bits on
// systick::ticks(), whose wrap is seen for one missed SysTick (the pending bit) and not two, so the IRQ-masked read must stay
// well under 1 ms (one sample is about 0.3 ms of wire).
K2_ST_COLD("ina_read") bool check_ina_read(Out& o) {
    const bool got = opaque(&power::sample_now)().has_value();
    const bool avg = opaque(&power::read)().has_value();
    touch(o, &power::sample_now);
    touch(o, &power::read);
    o.crc = fnv_step(fnv_step(kFnvBasis, got), avg);
    return got;
}

// adc_poll: adc::poll() once on the live DMA ring: the sweep averaging (average_sweeps, shipped as a clone bound to that
// ring) and make_reading. It refreshes the reading the main loop refreshes on its next pass, so nothing is left changed; it
// returns early while the ring fills after a start (15 ms) or while D+/D- belong to UART2, so its cycles depend on the
// device state (class io: zw judged, cycles info).
K2_ST_COLD("adc_poll") bool check_adc_poll(Out& o) {
    opaque(&adc::poll)();
    touch(o, &adc::poll);
    o.crc = fnv_step(kFnvBasis, 1u);
    return true;
}

// lfs_read: fs::Fs::read_file of the UI preferences record (/prefs.cfg, 11 bytes) through littlefs from the internal flash: the
// path walk and the block reads. A volume without the file answers NotFound after the same walk, which passes too.
K2_ST_COLD("lfs_read") bool check_lfs_read(Out& o) {
    const auto read_file = opaque_m(&fs::Fs::read_file);
    std::array<std::uint8_t, 16> buf{};
    std::size_t n = 0;
    const fs::Err e = (fs::instance().*read_file)("/prefs.cfg", buf, n);
    touch_member(o, &fs::Fs::read_file);
    o.crc = fnv_step(fnv_step(kFnvBasis, static_cast<std::uint32_t>(e)), static_cast<std::uint32_t>(n));
    return (e == fs::Err::Ok && n > 0) || e == fs::Err::NotFound;
}

// stack_free: k2_stack_free_bytes(), the heartbeat's stack watermark: a scan of the PSP stack's painted words from its low end.
// Invariants: a whole number of words, more than none, and no more than lies below this frame. Its cycles follow the watermark
// (the scan stops at the first used word), so they change with what ran before: class io (zw judged, cycles info).
K2_ST_COLD("stack_free") bool check_stack_free(Out& o) {
    const std::uint32_t free = opaque(&k2_stack_free_bytes)();
    std::uint32_t sp;
    __asm volatile("mov %0, sp" : "=r"(sp));
    const std::uint32_t below = sp - static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&_eguard));
    touch(o, &k2_stack_free_bytes);
    o.crc = free;
    return free > 0 && free % 4u == 0 && free <= below;
}

// trace_body: trace_stream::Streamer::next_body over the live PD trace ring (pdtrace::live_ring(), read only), from the oldest
// record to the head: the Start body, then Data bodies of up to two records each, as the CDC and HID trace streams send them.
// IRQs are masked, so the ring holds still; the Data bodies must carry exactly the ring's bytes. seal_frame (the CRC framing)
// ships only as a clone bound to its caller (.constprop) and is not called. The ring's fill sets the cycles: class io. The sum
// is the record count.
K2_ST_COLD("trace_body") bool check_trace_body(Out& o) {
    constexpr std::size_t kChunk = trace_stream::kChunk;
    const auto next = opaque_m(&trace_stream::Streamer::next_body<pdtrace::kRingBytes>);
    const pdtrace::Ring<pdtrace::kRingBytes>& ring = pdtrace::live_ring();
    trace_stream::Streamer s;
    s.start(ring, true);
    std::array<std::uint8_t, 4 + kChunk> pl{};
    const std::uint32_t span = ring.head() - ring.tail();
    std::uint32_t frames = 0, data = 0;
    bool ok = true;
    for (;;) {
        const trace_stream::Streamer::Body b = (s.*next)(ring, pl.data(), kChunk);
        if (b.len == 0) break;
        if (frames == 0) ok = ok && b.kind == trace_stream::Kind::Start && b.len == 13;
        else if (b.kind == trace_stream::Kind::Data) data += static_cast<std::uint32_t>(b.len - 4);
        else ok = false;   // a Lost body: the ring moved under masked IRQs
        if (++frames > pdtrace::kRingBytes / 4) { ok = false; break; }
    }
    touch_member(o, &trace_stream::Streamer::next_body<pdtrace::kRingBytes>);
    o.crc = s.stats().records;
    return ok && frames > 0 && data == span;
}

// fusb_read: three register reads of the FUSB302 over its bit-banged I2C bus (i2c::read), with IRQs on as the main loop reads
// it: DEVICE_ID twice (the driver's bus check: not 0, not 0xFF, the same twice) and STATUS0..1. None of them clears on a read
// (the three interrupt registers do, and stay unread) and nothing is written. Bus-bound: class io.
K2_ST_COLD("fusb_read") bool check_fusb_read(Out& o) {
    constexpr std::uint8_t kFusb = 0x22, kDeviceId = 0x01, kStatus0 = 0x40;   // the chip's address, its two read-only registers
    const auto rd = opaque(&i2c::read);
    std::array<std::uint8_t, 1> id{}, again{};
    std::array<std::uint8_t, 2> status{};
    const bool got = rd(i2c::Bus::Fusb, kFusb, kDeviceId, id) && rd(i2c::Bus::Fusb, kFusb, kDeviceId, again) &&
                     rd(i2c::Bus::Fusb, kFusb, kStatus0, status);
    touch(o, &i2c::read);
    o.crc = id[0];
    return got && id[0] != 0 && id[0] != 0xFF && again[0] == id[0];
}

// lcd_paint: one full-panel lcd::fill_rect over SPI3 + DMA, then Ui::repaint(), which puts the current page back the way the
// main loop paints it (lcd::stream_pixels / stream_fill, the queue behind them). Runs with IRQs on: a full queue serves USB and the
// idle hook while the wire runs, and the stall timeout reads millis(). The screen flickers once. The time is the wire's (about 31 ms for
// the fill at the 30 MHz SPI clock) plus ISRs and idle-hook rounds: class io, a placement guard (zw), never a cycle limit.
K2_ST_COLD("lcd_paint") bool check_lcd_paint(Out& o) {
    mainloop::Context* const ctx = mainloop::detail::g_ctx;
    if (!ctx) return false;
    opaque(&lcd::fill_rect)(0, 0, 240, 240, 0x0000u);
    const auto repaint = opaque_m(&Ui::repaint);
    (ctx->ui.*repaint)(systick::millis());
    touch(o, &lcd::fill_rect);
    touch(o, &lcd::stream_fill);
    touch(o, &lcd::stream_pixels);
    touch_member(o, &reg::Pin::set);
    touch_member(o, &Ui::repaint);
    o.crc = fnv_step(kFnvBasis, 1u);
    return true;
}
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Fast-flash candidates (docs/dev/MATH_SELFTEST.md, "Kernel Coverage"): heavy optional modules, measured where they are
// linked today.

// qr_encode: the share page's encoder (qr::encode_placed, with the vendored generator under it, every one of its eight mask
// candidates) on a 14-byte text: a version 1 symbol (21 modules), the smallest full pass, so the IRQ-masked window stays
// short. The work grows with the module count: a share link (version 13..21, 69..101 modules) costs about 10..25 times this.
K2_ST_BODY("13_qr_encode") bool check_qr_encode(Out& o) {
    if (scratch::held()) return false;
    const scratch::Lease lease("selftest");
    constexpr std::size_t kLen = qr::buf_len_for(21);   // the share link's buffers (version 21): each must hold that version
    static_assert(2 * kLen <= scratch::kSize, "the code and the temp buffer of a version 21 symbol fit the arena");
    std::uint8_t* const code = scratch::arena();
    std::uint8_t* const temp = code + kLen;
    constexpr char kText[] = "K2 qr bench 01";            // 14 bytes, byte mode: version 1 at level L (17 bytes at most)
    std::memcpy(temp, kText, sizeof kText - 1);
    // A direct call with literal arguments, not named with touch(): the shipping copy is specialised for its callers' argument
    // ranges (a non-zero length, a version in range), which a call through a pointer or a taken address would undo. So zw
    // reports the check body; the gate's placement step guards encode_placed's own side of the window.
    const int n = qr::encode_placed(code, temp, sizeof kText - 1, 21);
    std::uint32_t h = fnv_step(kFnvBasis, static_cast<std::uint32_t>(n));
    for (std::size_t i = 0; i < qr::buf_len_for(1); ++i) h = fnv_step(h, code[i]);
    o.crc = h;
    return n == 21;   // the symbol itself is judged by the golden (dark_code ships inlined into the share page)
}

// sweep_sum: the deep-sweep summary of a 3.3-21 V PPS APDO (178 points, the two-segment ctsweep::summarize, the one that ships
// out of line, with an empty second segment), the FH22 shape: tracks -150 mV, peaks at 19.9 V, folds back to 19.42 V from 20.0 V.
K2_ST_COLD("sweep_sum") bool check_sweep_sum(Out& o) {
    constexpr unsigned kLo = 3300, kN = 178;
    std::array<std::int16_t, kN> err{};
    for (unsigned i = 0; i < kN; ++i) {
        const unsigned set = kLo + i * ctsweep::kStepMv;
        err[i] = static_cast<std::int16_t>(set >= 20000 ? 19420 - int(set) : -150 + int(i % 7) * 3);
    }
    using SummarizeTwo = ctsweep::Summary (*)(std::span<const std::int16_t>, unsigned, std::span<const std::int16_t>, unsigned);
    const SummarizeTwo summarize = &ctsweep::summarize;
    const ctsweep::Summary s = opaque(summarize)(std::span<const std::int16_t>(err.data(), keep(kN)), kLo, {}, 0);
    touch(o, summarize);
    std::uint32_t h = fnv_step(kFnvBasis, s.points);
    h = fnv_step(h, static_cast<std::uint16_t>(s.min_err));
    h = fnv_step(h, static_cast<std::uint16_t>(s.max_err));
    h = fnv_step(h, static_cast<std::uint16_t>(s.worst_err));
    h = fnv_step(h, s.worst_mv);
    h = fnv_step(h, s.peak_mv);
    h = fnv_step(h, s.peak_at_mv);
    h = fnv_step(h, s.fold_mv);
    h = fnv_step(h, s.fold_from_mv);
    o.crc = h;
    return s.points == kN && s.peak_at_mv == 19900 && s.fold_from_mv == 20000 && s.fold_mv == 19420;
}

// ---------------------------------------------------------------------------------------------------------------------
// Charging-protocol hot paths: passive D+/D- classifier, UFCS frame codec/cap picker, and ACCP/QC/AFC protocol math.

K2_ST_BODY("09_fc_classify") bool check_fc_classify(Out& o) {
    // fastcharge::bucket, the waveform reader under the D+/D- classifier (classify, handshake_pattern and equal_pair_moving ship
    // only as clones bound to the live sampler; Ring::push and the DCP check helpers ship inlined).
    const auto bucket = opaque(&fastcharge::bucket);
    struct Vec {
        int dp_mv, dm_mv;
        int want_dp, want_dm;
    };
    static constexpr Vec kVecs[] = {
        {2700, 2700, 2, 2}, {3300, 600, 3, 1}, {3300, 3300, 3, 3}, {600, 600, 1, 1}, {0, 0, 0, 0}, {1600, 0, 8, 0},
    };
    bool ok = true;
    std::uint32_t acc = kFnvBasis;
    fastcharge::Ring ring;
    auto dv = [](int mv) { return static_cast<std::uint8_t>(mv / 100 > 255 ? 255 : mv / 100); };
    for (const Vec& v : kVecs) {
        for (std::size_t i = 0; i < fastcharge::kRingSize; ++i) {
            ring.dp[i] = dv(keep(v.dp_mv));
            ring.dm[i] = dv(v.dm_mv);
        }
        const int b_dp = bucket(ring.dp);
        const int b_dm = bucket(ring.dm);
        ok = ok && b_dp == v.want_dp && b_dm == v.want_dm;
        acc = fnv_step(acc, static_cast<std::uint32_t>(b_dp));
        acc = fnv_step(acc, static_cast<std::uint32_t>(b_dm));
    }
    // A pulse train (QC3 steps) and a rail with ripple.
    for (std::size_t i = 0; i < fastcharge::kRingSize; ++i) {
        ring.dp[i] = dv((i / 3) % 2 ? 3300 : 600);
        ring.dm[i] = dv(3300 - static_cast<int>(i % 4) * 150);
    }
    const int b_pulse = bucket(ring.dp), b_ripple = bucket(ring.dm);
    acc = fnv_step(acc, static_cast<std::uint32_t>(b_pulse));
    acc = fnv_step(acc, static_cast<std::uint32_t>(b_ripple));
    touch(o, &fastcharge::bucket);
    o.crc = acc;
    return ok;
}

K2_ST_BODY("03_ufcs_codec") bool check_ufcs_codec(Out& o) {
    // ufcs::encode_control and ufcs::frame_crc, the out-of-line codec entries (decode, encode_data, decode_caps and pick ship only as
    // clones bound to the live fast-charge engine, which drives D+/D-).
    const auto enc = opaque(&ufcs::encode_control);
    const auto crc = opaque(&ufcs::frame_crc);
    bool ok = true;
    std::uint32_t acc = kFnvBasis;
    std::uint8_t buf[ufcs::kFrameMax]{};
    for (unsigned k = 0; k < 16u; ++k) {
        const std::uint8_t cmd = static_cast<std::uint8_t>(keep(k) % 12u);
        const std::size_t cn = enc(std::span<std::uint8_t>(buf), cmd, static_cast<std::uint8_t>(k & 7u), ufcs::kDefaultTuner);
        ok = ok && cn == 5 && buf[0] == ufcs::kSync;
        for (std::size_t i = 0; i < cn; ++i) acc = fnv_step(acc, buf[i]);
        acc = fnv_step(acc, crc(std::span<const std::uint8_t>(buf, 4), ufcs::kDefaultTuner));
    }
    // The CRC over a longer frame: an Output_Capabilities payload of two modes.
    const std::uint8_t caps_payload[16] = {
        0x10, 0x04, 0x4C, 0x01, 0xF4, 0x01, 0x2C, 0x64, 0x22, 0x07, 0xD0, 0x01, 0xF4, 0x00, 0xFA, 0x32,
    };
    acc = fnv_step(acc, crc(std::span<const std::uint8_t>(caps_payload, keep(sizeof caps_payload)), ufcs::kDefaultTuner));
    touch(o, &ufcs::encode_control);
    touch(o, &ufcs::frame_crc);
    o.crc = acc;
    return ok;
}

K2_ST_COLD("fc_proto") bool check_fc_proto(Out& o) {
    // The out-of-line protocol helpers (the ACCP frame builders and parsers, the SCP caps decode and QC3 pulses_for ship inlined into
    // the D+/D- engine).
    bool ok = true;
    std::uint32_t acc = kFnvBasis;
    const auto crc8 = opaque(&accp::crc8);
    const std::uint8_t frame[2] = {accp::kAck, keep<std::uint8_t>(0x5Au)};
    acc = fnv_step(acc, crc8(std::span<const std::uint8_t>(frame, 2)));

    const auto q9 = opaque(&qc::qc2_levels)(keep(9000));
    const auto afc9 = opaque(&afc::afc_byte)(keep(9000));
    const auto fcp9 = opaque(&accp::fcp_vout_code)(keep(9000));
    ok = ok && q9.has_value() && q9->dp == fc::Drive::V3p3 && afc9 == 0x46u && fcp9 == 90u;
    acc = fnv_step(acc, *afc9);
    acc = fnv_step(acc, *fcp9);
    acc = fnv_step(acc, static_cast<std::uint32_t>(q9->dm));

    touch(o, &accp::crc8);
    touch(o, &accp::fcp_vout_code);
    touch(o, &qc::qc2_levels);
    touch(o, &afc::afc_byte);
    o.crc = acc;
    return ok;
}

// Data-read canary: the same 128 B table read byte by byte (the way a glyph decode reads a font bitmap) from the zero-wait
// window (K2_HOT_DATA) and from the far end of flash, 32 passes (4096 reads, as the 1 KB table had in 4). Identical sums; the cycle
// ratio is what a data read from slow flash costs, the question for font tables and other K2_HOT_DATA candidates.
constexpr std::size_t kRdBytes = 128, kRdPasses = 32;   // 128 B: the hot copy takes window room the check bodies could use
constexpr std::array<std::uint8_t, kRdBytes> make_rd_table() {
    std::array<std::uint8_t, kRdBytes> t{};
    std::uint32_t x = 0x9E3779B9u;
    for (auto& b : t) {
        x = x * 1664525u + 1013904223u;
        b = static_cast<std::uint8_t>(x >> 24);
    }
    return t;
}
K2_HOT_DATA const std::array<std::uint8_t, kRdBytes> kRdHot = make_rd_table();
K2_COLD_DATA const std::array<std::uint8_t, kRdBytes> kRdCold = make_rd_table();

[[gnu::noinline]] K2_PROBE_HOT_RD std::uint32_t rd_sum(const std::uint8_t* t, std::uint32_t passes) {
    std::uint32_t h = kFnvBasis;
    for (std::uint32_t p = 0; p < passes; ++p)
        for (std::size_t i = 0; i < kRdBytes; ++i) h = (h ^ t[i]) * 16777619u;
    return h;
}

bool data_placed_ok(bool fast, std::uintptr_t addr);

bool check_rd_fast(Out& o) {
    o.crc = rd_sum(keep(kRdHot.data()), keep(std::uint32_t{kRdPasses}));
    touch(o, kRdHot.data());
    return data_placed_ok(true, reinterpret_cast<std::uintptr_t>(kRdHot.data()));
}

bool check_rd_slow(Out& o) {
    o.crc = rd_sum(keep(kRdCold.data()), keep(std::uint32_t{kRdPasses}));
    touch(o, kRdCold.data());
    return data_placed_ok(false, reinterpret_cast<std::uintptr_t>(kRdCold.data()));
}

// ---------------------------------------------------------------------------------------------------------------------
// Placement canary: the same integer loop run from the zero-wait window and from the far end of flash (link.ld puts
// .cold_probe past 0x08040000). Identical sums; the cycle counts show what the wait states cost.

[[gnu::always_inline]] inline std::uint32_t ws_body(std::uint32_t h, std::uint32_t n) {
#pragma GCC unroll 16
    for (std::uint32_t i = 0; i < n; ++i) {
        h = h * 1664525u + 1013904223u;
        h ^= h >> 13;
        h += i;
    }
    return h;
}

[[gnu::noinline]] K2_PROBE_HOT_WS std::uint32_t ws_fast_fn(std::uint32_t n) { return ws_body(0xC0FFEEu, n); }
[[gnu::noipa, gnu::aligned(16)]] K2_B1_PROBE std::uint32_t ws_b1_fn(std::uint32_t n) { return ws_body(0xC0FFEEu, n); }
// Copied byte for byte into SRAM (literal pool included: the section holds this function alone), so no clone and no call.
[[gnu::noipa, gnu::aligned(16)]] K2_RAM_CODE std::uint32_t ws_ram_fn(std::uint32_t n) { return ws_body(0xC0FFEEu, n); }
// Pinned: slow-flash fetch time depends on the address mod 16 (1168 drift = +6.5 %).
[[gnu::noinline, gnu::aligned(16)]] K2_COLD_PROBE std::uint32_t ws_slow_fn(std::uint32_t n) { return ws_body(0xC0FFEEu, n); }

bool placed_ok(bool fast, std::uintptr_t addr) {
#if defined(__arm__)
    // Without the hot block (K2_HOT_BLOCK=0) nothing pins ws_fast: its address is reported through zw, not asserted.
    if (fast) return !K2_HOT_BLOCK || addr < kZeroWaitEnd;
    return addr >= kZeroWaitEnd;
#else
    (void)fast;
    (void)addr;
    return true;
#endif
}

bool data_placed_ok(bool fast, std::uintptr_t addr) { return placed_ok(fast, addr); }

bool check_ws_fast(Out& o) {
    o.crc = ws_fast_fn(keep(4096u));
    touch(o, &ws_fast_fn);
    return placed_ok(true, reinterpret_cast<std::uintptr_t>(&ws_fast_fn));
}

bool check_ws_slow(Out& o) {
    o.crc = ws_slow_fn(keep(4096u));
    touch(o, &ws_slow_fn);
    return placed_ok(false, reinterpret_cast<std::uintptr_t>(&ws_slow_fn));
}

// Bank 1 past the window: [0x08040000, 0x08080000). Not asserted without the hot block (nothing then places the fill).
bool in_bank1_slow(std::uintptr_t addr) {
#if defined(__arm__)
    return !K2_HOT_BLOCK || (addr >= kZeroWaitEnd && addr < 0x08080000u);
#else
    (void)addr;
    return true;
#endif
}

K2_B1_DATA const std::array<std::uint8_t, kRdBytes> kRdB1 = make_rd_table();

bool check_ws_b1(Out& o) {
    o.crc = ws_b1_fn(keep(4096u));
    touch(o, &ws_b1_fn);
    return in_bank1_slow(reinterpret_cast<std::uintptr_t>(&ws_b1_fn));
}

bool check_rd_b1(Out& o) {
    o.crc = rd_sum(keep(kRdB1.data()), keep(std::uint32_t{kRdPasses}));
    touch(o, kRdB1.data());
    return in_bank1_slow(reinterpret_cast<std::uintptr_t>(kRdB1.data()));
}

// SRAM: the copy (a few hundred bytes, about 0.3 % of the cycles) is inside the timed call.
bool check_ws_ram(Out& o) {
#if defined(__arm__)
    const std::uintptr_t from = reinterpret_cast<std::uintptr_t>(&ws_ram_fn) & ~std::uintptr_t{1};
    const std::size_t n = reinterpret_cast<std::uintptr_t>(__ws_ramcode_end) - from;
    if (n == 0 || n + 16 > scratch::kSize) return false;
    scratch::Lease lease("selftest");
    std::uint8_t* const a = scratch::arena();
    std::uint8_t* const dst = a + ((16u - (reinterpret_cast<std::uintptr_t>(a) & 15u)) & 15u);   // same alignment as in flash
    std::memcpy(dst, reinterpret_cast<const void*>(from), n);
    asm volatile("dsb\n isb" ::: "memory");
    const auto fn = reinterpret_cast<std::uint32_t (*)(std::uint32_t)>(reinterpret_cast<std::uintptr_t>(dst) | 1u);
    o.crc = fn(keep(4096u));
    touch(o, dst);   // zw=0/1: SRAM, not the window
    return true;
#else
    o.crc = ws_ram_fn(keep(4096u));
    return true;
#endif
}

bool check_rd_ram(Out& o) {
    scratch::Lease lease("selftest");
    std::uint8_t* const a = scratch::arena();
    std::memcpy(a, kRdHot.data(), kRdBytes);
    o.crc = rd_sum(keep(static_cast<const std::uint8_t*>(a)), keep(std::uint32_t{kRdPasses}));
#if defined(__arm__)
    touch(o, a);
#endif
    return true;
}

}  // namespace

// Not placed: the driver runs outside the timed window (timed()).
bool run_math(WriteFn write, void* ctx, Summary* out) {
    enable_dwt();

    // gold: the expected sum of a deterministic check; tol: a float check, judged by its own tolerance.
    struct Case {
        const char* name;
        bool (*fn)(Out&);
        std::uint32_t gold;
        bool tol;
        bool irq_on = false;   // runs with IRQs on (a check that waits on DMA and millis(): lcd_paint, fusb_read)
    };
    static constexpr Case kCases[] = {
        {"adc_calc", check_adc, 0x1706B4F5u, false},
        {"power_calc", check_power, 0xB2F07723u, false},
#if K2_SELFTEST_MATH_OPT
        {"math_opt", check_math_opt, 0xEBB71BCEu, false},
#else
        {"math_opt", nullptr, 0u, false},   // no math_opt.hpp on this branch: reported as [SKIP]
#endif
        {"one_euro", check_one_euro, 0u, true},    // float: tolerance
        {"blend565", check_blend565, 0x2B0E04E3u, false},
        {"text_aa", check_text_aa, 0xB8B65FCEu, false},
        {"text_big", check_text_big, 0x19E1B5F5u, false},
        {"gfx_fill", check_gfx_fill, 0x041E7430u, false},
        {"mem_ops", check_mem_ops, 0x8B0882C5u, false},
        {"fmt_line", check_fmt_line, 0x0F171019u, false},
        {"pd_codec", check_pd_codec, 0xD2F661A5u, false},
        {"pd_sink", check_pd_sink, 0x94898A62u, false},
        {"qr_encode", check_qr_encode, 0xE5CB2E43u, false},
        {"sweep_sum", check_sweep_sum, 0x0BE6ED52u, false},
        {"fc_classify", check_fc_classify, 0x9000DB2Eu, false},
        {"ufcs_codec", check_ufcs_codec, 0xCDFA2E27u, false},
        {"fc_proto", check_fc_proto, 0xE9AB8120u, false},
        {"result_rows", check_result_rows, 0x05E003CDu, false},
        {"rd_fast", check_rd_fast, 0xD589A245u, false},
        {"rd_slow", check_rd_slow, 0xD589A245u, false},
#if K2_SELFTEST_TUFIFO
        {"tu_fifo", check_tu_fifo, 0x100A6715u, false},   // device only: computed from the pattern, not run on the host
        {"systick", check_systick, 0u, true},              // device only: invariants (the values depend on the time)
#endif
        {"buttons", check_buttons, 0x8DED5CE2u, false},
#if K2_SELFTEST_TUFIFO
        {"ina_read", check_ina_read, 0u, true},   // device only, io: reads the INA226 (invariants: the read answers)
        {"adc_poll", check_adc_poll, 0u, true},   // device only, io: averages the live ADC ring
        {"lfs_read", check_lfs_read, 0u, true},   // device only, io: reads a littlefs file (invariants: Ok or NotFound)
        {"trace_body", check_trace_body, 0u, true},       // device only, io: trace bodies of the live PD ring (invariants)
        {"fusb_read", check_fusb_read, 0u, true, true},   // device only, io, IRQs on: FUSB302 ID and status reads
        {"lcd_paint", check_lcd_paint, 0u, true, true},   // device only, io, IRQs on: a panel fill and the page repaint
        {"stack_free", check_stack_free, 0u, true},       // device only, io: the stack watermark, after lcd_paint's deep repaint
#endif
        {"ws_fast", check_ws_fast, 0x7B1CE946u, false},
        {"ws_slow", check_ws_slow, 0x7B1CE946u, false},   // bank 2 (.cold_probe sits at the end of .text)
        {"ws_b1", check_ws_b1, 0x7B1CE946u, false},
        {"ws_ram", check_ws_ram, 0x7B1CE946u, false},
        {"rd_b1", check_rd_b1, 0xD589A245u, false},
        {"rd_ram", check_rd_ram, 0xD589A245u, false},
    };

#if defined(__OPTIMIZE_SIZE__)
    constexpr const char* kOpt = "Os";
#elif defined(__OPTIMIZE__)
    constexpr const char* kOpt = "O2+";
#else
    constexpr const char* kOpt = "O0";
#endif
#ifdef __NO_MATH_ERRNO__
    constexpr const char* kErrno = "off";
#else
    constexpr const char* kErrno = "on";
#endif
#if defined(__arm__)
    constexpr const char* kArch = "m4f";
    const char* const kFw = kFwVersion;
#else
    constexpr const char* kArch = "host";
    constexpr const char* kFw = "host";
#endif

    char line[96];
    auto emit = [&](std::size_t n) {
        if (write && n) write(std::string_view(line, n), ctx);
    };

    // fw= is how tools/gate.py (perf step) and the bench scripts know which image produced the numbers; hot= says whether
    // the zero-wait placement (K2_HOT_BLOCK) was built in.
    zwtest::run(write, ctx);   // K2_ZWTEST=1 study builds only
    emit(fmt::format(line, "math selftest (arch=%s opt=%s math_errno=%s hot=%d fw=%s):\r\n", kArch, kOpt, kErrno,
                     int(K2_HOT_BLOCK), kFw));
#if defined(__arm__) && !defined(__unix__)
    {   // the option bytes (user system data at 0x1FFFF800, read only) and the flash controller's loaded copy (USD register)
        const auto* u = reinterpret_cast<const volatile std::uint32_t*>(0x1FFFF800u);
        const auto usd = *reinterpret_cast<const volatile std::uint32_t*>(0x4002201Cu);
        emit(fmt::format(line, "  usd %08X %08X %08X %08X %08X %08X %08X %08X reg=%08X\r\n", unsigned(u[0]), unsigned(u[1]),
                         unsigned(u[2]), unsigned(u[3]), unsigned(u[4]), unsigned(u[5]), unsigned(u[6]), unsigned(u[7]), unsigned(usd)));
    }
#endif

    std::uint8_t passed = 0;
    std::uint8_t skipped = 0;
    std::uint32_t total_cycles = 0;
    for (const Case& c : kCases) {
        if (!c.fn) {   // a check whose production code does not exist on this branch
            char skip_pad[13];
            const std::size_t sl = std::strlen(c.name);
            for (std::size_t i = 0; i < 12u; ++i) skip_pad[i] = i < sl ? c.name[i] : ' ';
            skip_pad[12] = '\0';
            emit(fmt::format(line, "  [SKIP] %s\r\n", skip_pad));
            ++skipped;
            continue;
        }
        Out res;
        bool ran = false;
        const std::uint32_t cyc = timed(c.fn, res, c.irq_on, ran);
        total_cycles += cyc;
        const bool ok = ran && (c.tol || res.crc == c.gold);
        if (ok) ++passed;
        char name_pad[13];
        const std::size_t nl = std::strlen(c.name);
        for (std::size_t i = 0; i < 12u; ++i) name_pad[i] = i < nl ? c.name[i] : ' ';
        name_pad[12] = '\0';
        if (res.n == 0) touch(res, c.fn);   // nothing named: the body's own placement
        emit(fmt::format(line, "  [%s] %s sum=0x%08X  cyc=%u zw=%u/%u\r\n", ok ? "PASS" : "FAIL", name_pad, res.crc, cyc,
                         unsigned(res.in), unsigned(res.n)));
        if (ran && !c.tol && res.crc != c.gold) emit(fmt::format(line, "         want=0x%08X\r\n", c.gold));
    }

    const std::uint8_t kTotal = static_cast<std::uint8_t>(sizeof(kCases) / sizeof(kCases[0]) - skipped);   // skips count in neither
    if (skipped) {
        emit(fmt::format(line, "%s %u/%u checks (%u skipped), total_cyc=%u\r\n", passed == kTotal ? "PASS" : "FAIL",
                         unsigned(passed), unsigned(kTotal), unsigned(skipped), total_cycles));
    } else {
        emit(fmt::format(line, "%s %u/%u checks, total_cyc=%u\r\n",
                         passed == kTotal ? "PASS" : "FAIL", unsigned(passed), unsigned(kTotal), total_cycles));
    }

    if (out) *out = {passed, kTotal, total_cycles};
    return passed == kTotal;
}

}  // namespace k2::selftest
