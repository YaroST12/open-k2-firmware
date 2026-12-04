// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The INA226 driver (src/drivers/power_monitor.cpp) across the transition capture's fast-mode switches, against a fake chip.
// The fake encodes the switch artefact inferred from the 2026-12-04 soak (313 mV read on a 5.0 V bus right after a transcap
// freeze, 5000 / 16): a config write that raises the averaging count publishes VBUS / 16 within the pair in flight and keeps it
// until the first complete period of the new setup. On the chip it is a rare race; the fake makes it happen on every switch.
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

namespace {

std::uint64_t g_us;                         // the fake clock
std::function<double(double)> g_vbus;       // true VBUS (mV) at a time (us)
std::uint16_t g_cfg = 0x4127;
double g_cfg_us;                            // last config write
double g_glitch_end = -1;                   // the VBUS / 16 result holds until then
double g_glitch_mv;
int g_cfg_writes;

int avg_of(std::uint16_t cfg) {
    static constexpr int kAvg[] = {1, 4, 16, 64, 128, 256, 512, 1024};
    return kAvg[(cfg >> 9) & 7];
}
double period_us(std::uint16_t cfg) {
    static constexpr double kCt[] = {140, 204, 332, 588, 1100, 2116, 4156, 8244};
    return avg_of(cfg) * (kCt[(cfg >> 6) & 7] + kCt[(cfg >> 3) & 7]);
}
double bus_mv() {
    const double t = double(g_us);
    if (t < g_glitch_end) return g_glitch_mv;
    const double p = period_us(g_cfg);
    const double done = g_cfg_us + std::floor((t - g_cfg_us) / p) * p;   // end of the last complete period
    return g_vbus(done < g_cfg_us + p ? g_cfg_us : done);
}

double mv_per_count() {   // as world_sim.cpp: the driver's own scale
    using namespace k2::power;
    return raw_to_mv(Chip::Ina226, align_vbus(Chip::Ina226, 10000)) / 10000.0;
}

}  // namespace

namespace k2 {
namespace i2c {
bool read(Bus, std::uint8_t, std::uint8_t reg, std::span<std::uint8_t> out) {
    std::uint16_t v = 0;
    if (reg == 0xFF) v = 0x2260;
    else if (reg == 0x00) v = g_cfg;
    else if (reg == 0x02) v = std::uint16_t(std::lround(std::max(0.0, bus_mv()) / mv_per_count()));
    if (out.size() >= 2) { out[0] = std::uint8_t(v >> 8); out[1] = std::uint8_t(v); }
    return true;
}
bool write(Bus, std::uint8_t, std::uint8_t reg, std::span<const std::uint8_t> d) {
    if (reg != 0x00 || d.size() < 2) return true;
    const std::uint16_t v = std::uint16_t(d[0] << 8 | d[1]);
    const std::uint16_t nv = (v & 0x8000) ? 0x4127 : v;
    const double t = double(g_us);
    if (avg_of(nv) > avg_of(g_cfg)) {   // the artefact: the sample in flight divided by the new count
        g_glitch_mv = g_vbus(t) / avg_of(nv);
        g_glitch_end = t + 280 + period_us(nv);
    }
    g_cfg = nv;
    g_cfg_us = t;
    g_cfg_writes++;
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
    g_cfg = 0x4127;
    g_cfg_us = 0;
    g_glitch_end = -1;
    g_cfg_writes = 0;
    power::init();
    g_us += 10000;   // past the setup's own first period
}

// The main loop: power::poll() every 20 ms; transcap samples every 1 ms while fast. Returns the lowest VBUS any consumer saw.
struct Seen { std::int32_t min_mv = 1 << 30; };
void see(Seen& s) {
    if (auto v = power::vbus_fast_mv()) s.min_mv = std::min(s.min_mv, *v);
    if (auto m = power::read_raw()) s.min_mv = std::min(s.min_mv, m->vbus_mv);
}

// fast_end() at every phase of the 20 ms loop: no consumer ever sees the 1/16 sample.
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
            std::int32_t mv;
            if (power::fast_vbus_mv(mv)) s.min_mv = std::min(s.min_mv, mv);
            if (auto m = power::sample_now()) s.min_mv = std::min(s.min_mv, m->vbus_mv);
            g_us += std::uint64_t(std::min(1000, off_us - t));
        }
        for (int i = 0; i < 10; i++) {
            power::poll();
            see(s);
            for (int t = 0; t < 20; t++) {   // off-cadence readers between polls
                std::int32_t mv;
                if (power::fast_vbus_mv(mv)) s.min_mv = std::min(s.min_mv, mv);
                if (auto m = power::sample_now()) s.min_mv = std::min(s.min_mv, m->vbus_mv);
                g_us += 1000;
            }
        }
        if (s.min_mv < 4900) printf("  fast_end %d us before a poll: saw %d mV\n", off_us, int(s.min_mv));
        CHECK_COND(s.min_mv >= 4900);
        CHECK_COND(g_cfg == 0x4407);   // the normal setup is back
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
    CHECK_COND(g_cfg == 0x4407);
}

// A real drop right at the freeze still reaches vbus_fast_mv() at the first poll a conversion period after it (the
// normal setup's own 4.5 ms lag), as before the fix: one 20 ms loop period at most.
void test_real_drop_latency() {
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
        CHECK_COND(seen_after_us >= 0 && seen_after_us <= 20000 + 5000);
    }
    // Off cadence (1 ms polls), the drop just after the restore write: seen once the settle window is over.
    reset_world(9000);
    CHECK_COND(power::fast_begin());
    power::poll();
    power::fast_end();
    power::poll();   // writes the normal setup
    const double drop = double(g_us) + 500;
    g_vbus = [drop](double t) { return t < drop ? 9000.0 : 0.0; };
    int seen_after_us = -1;
    for (int i = 0; i < 30 && seen_after_us < 0; i++) {
        g_us += 1000;
        power::poll();
        if (auto v = power::vbus_fast_mv(); v && *v < 1000) seen_after_us = int(double(g_us) - drop);
    }
    CHECK_COND(seen_after_us >= 0 && seen_after_us <= 8000);
}

// Re-arm before the restore was written: the chip never left the fast setup, no config write at all.
void test_rearm_before_restore() {
    reset_world(5000);
    CHECK_COND(power::fast_begin());
    power::poll();
    const int writes = g_cfg_writes;
    power::fast_end();
    CHECK_COND(power::fast_begin());
    CHECK_EQ(g_cfg_writes, writes);
    CHECK_EQ(g_cfg, 0x0007);
    std::int32_t mv = 0;
    CHECK_COND(power::fast_vbus_mv(mv) && mv >= 4900);
    power::fast_end();
    power::poll();
    CHECK_EQ(g_cfg, 0x4407);
}

}  // namespace

int main() {
    test_no_low_sample_after_fast_end();
    test_no_low_sample_fast_polls();
    test_real_drop_latency();
    test_rearm_before_restore();
    return test_report("test_power_monitor");
}
