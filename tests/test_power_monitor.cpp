// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power monitor driver (src/drivers/power_monitor.cpp) across the transition capture's fast-mode switches, against a fake
// INA228 / INA226 / INA237. A config write restarts the conversion: the result register keeps the last complete value until the
// first period of the new setup ends (datasheets). The fake also encodes the switch artefact inferred from the 2026-12-04 INA226
// soak (313 mV read on a 5.0 V bus right after a transcap freeze, 5000 / 16): a write that raises the averaging count publishes
// VBUS / count. On the chip it is a rare race; the fake makes it happen on every switch, on all three chips.
#include "test_util.h"
#include "k2/drivers/i2c.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <vector>

namespace {

using k2::power::Chip;

std::uint64_t g_us;                         // the fake clock
std::function<double(double)> g_vbus;       // true VBUS (mV) at a time (us)
Chip g_chip = Chip::Ina226;
std::uint16_t g_cfg;                        // the register with the conversion times: CONFIG (226) or ADC_CONFIG (228 / 237)
double g_cfg_us;                            // its last write
double g_held_mv;                           // what the result register held then
double g_glitch_end = -1;                   // the VBUS / count result holds until then
double g_glitch_mv;
bool g_dead;                                // the chip stopped answering
struct Write { std::uint8_t reg; std::uint16_t val; };
std::vector<Write> g_writes;

bool is226() { return g_chip == Chip::Ina226; }
int avg_of(std::uint16_t cfg) {
    static constexpr int kAvg[] = {1, 4, 16, 64, 128, 256, 512, 1024};
    return kAvg[is226() ? (cfg >> 9) & 7 : cfg & 7];
}
// One result: AVG x (bus conversion + shunt conversion).
double period_us(std::uint16_t cfg) {
    static constexpr double kCt226[] = {140, 204, 332, 588, 1100, 2116, 4156, 8244};
    static constexpr double kCtTi[] = {50, 84, 150, 280, 540, 1052, 2074, 4120};
    if (is226()) return avg_of(cfg) * (kCt226[(cfg >> 6) & 7] + kCt226[(cfg >> 3) & 7]);
    return avg_of(cfg) * (kCtTi[(cfg >> 9) & 7] + kCtTi[(cfg >> 6) & 7]);
}
double bus_mv() {
    const double t = double(g_us);
    if (t < g_glitch_end) return g_glitch_mv;
    const double p = period_us(g_cfg);
    const double done = g_cfg_us + std::floor((t - g_cfg_us) / p) * p;   // end of the last complete period
    return done < g_cfg_us + p ? g_held_mv : g_vbus(done);
}

double mv_per_count() {   // the driver's own scale
    using namespace k2::power;
    return raw_to_mv(g_chip, align_vbus(g_chip, g_chip == Chip::Ina228 ? 0x100000 : 10000)) / (g_chip == Chip::Ina228 ? 65536.0 : 10000.0);
}

std::uint8_t cfg_reg() { return is226() ? 0x00 : 0x01; }
std::uint16_t normal_cfg() { return g_chip == Chip::Ina226 ? 0x4407 : g_chip == Chip::Ina228 ? 0xBFF8 : 0xB492; }
std::uint16_t fast_cfg() { return is226() ? 0x0007 : 0xB490; }

}  // namespace

namespace k2 {
namespace i2c {
bool read(Bus, std::uint8_t, std::uint8_t reg, std::span<std::uint8_t> out) {
    if (g_dead) return false;
    std::uint32_t v = 0;
    if (reg == 0x3F) v = g_chip == Chip::Ina228 ? 0x2281 : 0;
    else if (reg == 0xFF) v = is226() ? 0x2260 : 0;
    else if (reg == 0x3E) v = is226() ? 0 : 0x5449;
    else if (reg == (is226() ? 0x02 : 0x05)) {
        v = std::uint32_t(std::lround(std::max(0.0, bus_mv()) / mv_per_count()));
        if (g_chip == Chip::Ina228) v <<= 4;   // 20 bits in 23..4
    }
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = std::uint8_t(v >> (8 * (out.size() - 1 - i)));
    return true;
}
bool write(Bus, std::uint8_t, std::uint8_t reg, std::span<const std::uint8_t> d) {
    if (d.size() < 2) return true;
    const std::uint16_t v = std::uint16_t(d[0] << 8 | d[1]);
    g_writes.push_back({reg, v});
    if (reg != cfg_reg() || (reg == 0x00 && (v & 0x8000))) return true;   // a reset, or CONFIG of an INA228 / 237
    const double t = double(g_us);
    const double held = bus_mv();
    if (avg_of(v) > avg_of(g_cfg)) {   // the artefact: the sample in flight divided by the new count
        g_glitch_mv = g_vbus(t) / avg_of(v);
        g_glitch_end = t + 280 + period_us(v);
    } else {
        g_glitch_end = -1;
    }
    g_held_mv = held;
    g_cfg = v;
    g_cfg_us = t;
    return true;
}
}  // namespace i2c
namespace systick {
std::uint32_t millis() { return std::uint32_t(g_us / 1000); }
std::uint32_t micros() { return std::uint32_t(g_us); }
void delay_ms(std::uint32_t ms) { g_us += ms * 1000ull; }
}  // namespace systick
namespace usb {
void log_fmt(const char*, ...) {}
}  // namespace usb
}  // namespace k2

namespace {

using namespace k2;

void reset_world(double mv) {
    g_us += 1000000;   // monotonic, as the device's clock: the driver's settle stamp survives init()
    g_vbus = [mv](double) { return mv; };
    g_cfg = is226() ? 0x4127 : 0xFB68;
    g_cfg_us = double(g_us);
    g_held_mv = mv;
    g_glitch_end = -1;
    power::init();
    g_us += 100000;   // past the setup's own first period
    g_writes.clear();
}

// One write of the conversion-time register and nothing else.
bool only_wrote(std::uint16_t val) { return g_writes.size() == 1 && g_writes[0].reg == cfg_reg() && g_writes[0].val == val; }

// Every reader at this instant; lowers min_mv to what any of them saw.
struct Seen { std::int32_t min_mv = 1 << 30; };
void off_cadence(Seen& s) {   // the direct readers
    std::int32_t mv;
    if (power::fast_vbus_mv(mv)) s.min_mv = std::min(s.min_mv, mv);
    if (auto m = power::sample_now()) s.min_mv = std::min(s.min_mv, m->vbus_mv);
}
void see(Seen& s) {   // poll()'s stored sample
    if (auto v = power::vbus_fast_mv()) s.min_mv = std::min(s.min_mv, *v);
    if (auto m = power::read_raw()) s.min_mv = std::min(s.min_mv, m->vbus_mv);
}

// init, fast_begin, fast_end and the restore write exactly the conversion-time register, with this chip's values.
void test_register_writes() {
    reset_world(5000);
    CHECK_EQ(g_cfg, normal_cfg());
    CHECK_COND(power::fast_begin());
    CHECK_COND(only_wrote(fast_cfg()));
    g_writes.clear();
    CHECK_COND(power::fast_begin());   // already fast
    g_us += 20000;
    power::poll();
    power::fast_end();
    CHECK_EQ(g_writes.size(), 0u);     // the restore is poll()'s
    g_us += 20000;
    power::poll();
    CHECK_COND(only_wrote(normal_cfg()));
    g_writes.clear();
    g_us += 20000;
    power::poll();
    power::fast_end();                 // not fast: nothing to restore
    power::poll();
    CHECK_EQ(g_writes.size(), 0u);
}

// The fast values: a new one on every 1 ms read of a moving VBUS.
void test_fast_values_fresh() {
    reset_world(5000);
    const double t0 = double(g_us);
    g_vbus = [t0](double t) { return 5000 + (t - t0) * 0.02; };   // 20 mV/ms
    CHECK_COND(power::fast_begin());
    g_us += 3000;
    std::int32_t prev = -1;
    for (int i = 0; i < 50; i++) {
        std::int32_t mv = 0;
        CHECK_COND(power::fast_vbus_mv(mv) && mv != prev);
        prev = mv;
        g_us += 1000;
    }
}

// Entering (INA228 / 237): the register holds the old average until the first fast pair is done, so no reader may get it.
void test_no_old_average_after_fast_begin() {
    for (int off_us = 0; off_us < 3000; off_us += 50) {
        reset_world(5000);
        for (int i = 0; i < 5; i++) { power::poll(); g_us += 20000; }
        const double step = double(g_us);
        g_vbus = [step](double t) { return t < step ? 5000.0 : 9000.0; };
        CHECK_COND(power::fast_begin());   // the held value is still 5000
        g_us += std::uint64_t(off_us);
        std::int32_t mv = 0;
        if (power::fast_vbus_mv(mv)) CHECK_COND(mv > 8900);
        if (auto m = power::sample_now()) CHECK_COND(m->vbus_mv > 8900);
        const int polled = int(double(g_us) - step);
        power::poll();   // may skip its sample: the stored one is then still the pre-switch reading
        if (polled > 2000) {
            auto v = power::vbus_fast_mv();
            CHECK_COND(v && *v > 8900);
        }
    }
    // And it is short: a fast value within 2 ms of the switch.
    reset_world(5000);
    CHECK_COND(power::fast_begin());
    g_us += 2000;
    std::int32_t mv = 0;
    CHECK_COND(power::fast_vbus_mv(mv) && mv > 4900);
}

// fast_end() at every phase of the 20 ms loop: no consumer ever sees the scaled sample.
void test_no_low_sample_after_fast_end() {
    for (int off_us = 0; off_us < 20000; off_us += 250) {
        reset_world(5000);
        for (int i = 0; i < 10; i++) { power::poll(); g_us += 20000; }
        CHECK_COND(power::fast_begin());
        for (int i = 0; i < 5; i++) { power::poll(); g_us += 20000; }
        // The freeze: fast_end() off_us before the next poll; the 1 ms readers (scan service, sample_now) run in between.
        g_us -= std::uint64_t(off_us);
        power::fast_end();
        Seen s;
        for (int t = 0; t < off_us; t += 1000) {
            off_cadence(s);
            g_us += std::uint64_t(std::min(1000, off_us - t));
        }
        for (int i = 0; i < 10; i++) {
            power::poll();
            see(s);
            for (int t = 0; t < 20; t++) {   // off-cadence readers between polls
                off_cadence(s);
                g_us += 1000;
            }
        }
        if (s.min_mv < 4900) printf("  %s fast_end %d us before a poll: saw %d mV\n", power::name(g_chip), off_us, int(s.min_mv));
        CHECK_COND(s.min_mv >= 4900);
        CHECK_EQ(g_cfg, normal_cfg());   // the normal setup is back
    }
}

// The same with power::poll() every millisecond (remote op 8's watch loop): still no low sample.
void test_no_low_sample_fast_polls() {
    reset_world(5000);
    CHECK_COND(power::fast_begin());
    for (int i = 0; i < 5; i++) { power::poll(); g_us += 1000; }
    power::fast_end();
    Seen s;
    for (int i = 0; i < 40; i++) { power::poll(); see(s); g_us += 1000; }
    CHECK_COND(s.min_mv >= 4900);
    CHECK_EQ(g_cfg, normal_cfg());
}

// A real drop right at the freeze still reaches vbus_fast_mv() at the first poll a conversion period after it (the
// normal setup's own lag), as before the fix: one 20 ms loop period at most.
void test_real_drop_latency() {
    const int period = int(period_us(normal_cfg()));
    for (int off_us = 0; off_us < 20000; off_us += 500) {
        reset_world(9000);
        CHECK_COND(power::fast_begin());
        for (int i = 0; i < 5; i++) { power::poll(); g_us += 20000; }
        g_us -= std::uint64_t(off_us);
        const double drop = double(g_us);
        g_vbus = [drop](double t) { return t < drop ? 9000.0 : 0.0; };
        power::fast_end();
        g_us += std::uint64_t(off_us);
        int seen_after_us = -1;
        for (int i = 0; i < 5 && seen_after_us < 0; i++) {
            power::poll();
            if (auto v = power::vbus_fast_mv(); v && *v < 1000) seen_after_us = int(double(g_us) - drop);
            g_us += 20000;
        }
        CHECK_COND(seen_after_us >= 0 && seen_after_us <= 20000 + period + 500);
    }
    // Off cadence (1 ms polls), the drop just after the restore write: seen once the settle window is over.
    reset_world(9000);
    CHECK_COND(power::fast_begin());
    g_us += 20000;
    power::poll();
    power::fast_end();
    power::poll();   // writes the normal setup
    const double drop = double(g_us) + 500;
    g_vbus = [drop](double t) { return t < drop ? 9000.0 : 0.0; };
    int seen_after_us = -1;
    for (int i = 0; i < 40 && seen_after_us < 0; i++) {
        g_us += 1000;
        power::poll();
        if (auto v = power::vbus_fast_mv(); v && *v < 1000) seen_after_us = int(double(g_us) - drop);
    }
    CHECK_COND(seen_after_us >= 0 && seen_after_us <= (g_chip == Chip::Ina228 ? 12000 : 8000));
}

// Re-arm before the restore was written: the chip never left the fast setup, no config write at all.
void test_rearm_before_restore() {
    reset_world(5000);
    CHECK_COND(power::fast_begin());
    g_us += 20000;
    power::poll();
    g_writes.clear();
    power::fast_end();
    CHECK_COND(power::fast_begin());
    CHECK_EQ(g_writes.size(), 0u);
    CHECK_EQ(g_cfg, fast_cfg());
    std::int32_t mv = 0;
    CHECK_COND(power::fast_vbus_mv(mv) && mv >= 4900);
    power::fast_end();
    power::poll();
    CHECK_EQ(g_cfg, normal_cfg());
}

// Re-arm right after the restore write (a new capture within the settle window): the fast values come, none scaled or old.
void test_rearm_in_settle() {
    for (int off_us = 0; off_us < 8000; off_us += 250) {
        reset_world(5000);
        CHECK_COND(power::fast_begin());
        g_us += 20000;
        power::poll();
        power::fast_end();
        power::poll();   // writes the normal setup
        g_us += std::uint64_t(off_us);
        CHECK_COND(power::fast_begin());
        Seen s;
        for (int i = 0; i < 20; i++) { off_cadence(s); power::poll(); see(s); g_us += 500; }
        CHECK_COND(s.min_mv >= 4900);
        std::int32_t mv = 0;
        CHECK_COND(power::fast_vbus_mv(mv) && mv >= 4900);
        CHECK_EQ(g_cfg, fast_cfg());
    }
}

// A chip that stops answering: the readers keep its last values, fresh() says so.
void test_fresh() {
    reset_world(5000);
    power::poll();
    const auto now = [] { return systick::millis(); };
    CHECK_COND(power::fresh(now()));
    CHECK_COND(power::fresh(now() - 3));   // the caller's time stamp from before the sample
    g_dead = true;
    for (int i = 0; i < 24; ++i) { g_us += 20000; power::poll(); }
    CHECK_COND(power::fresh(now()));       // 480 ms
    g_us += 20000;
    power::poll();
    CHECK_COND(!power::fresh(now()));
    CHECK_COND(power::read_raw().has_value());
    g_dead = false;
    power::poll();
    CHECK_COND(power::fresh(now()));
}

}  // namespace

int main() {
    for (const Chip c : {Chip::Ina226, Chip::Ina237, Chip::Ina228}) {
        g_chip = c;
        test_register_writes();
        test_fast_values_fresh();
        if (c != Chip::Ina226) test_no_old_average_after_fast_begin();   // the INA226 reads on, its 0.28 ms is one transaction
        test_no_low_sample_after_fast_end();
        test_no_low_sample_fast_polls();
        test_real_drop_latency();
        test_rearm_before_restore();
        test_rearm_in_settle();
        test_fresh();
    }
    return test_report("test_power_monitor");
}
