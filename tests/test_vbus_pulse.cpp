// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The pulse detector (k2/pd/vbus_pulse.hpp) on the measured waveform of a USB-A port probing for a sink.
#include "k2/pd/vbus_pulse.hpp"
#include <cstdint>
#include <cstdio>
#include <iterator>
using namespace k2::pd;
static int g_n = 0, g_bad = 0;
#define CHECK(c) do { g_n++; if (!(c)) { g_bad++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {
// Xiaomi 120W A port, no sink, K2 passive (hardware 2026-12-17): the power trace's VBUS records (ms from the first, mV).
// A record holds until the next one.
struct Rec { std::uint32_t ms; std::int32_t mv; };
constexpr Rec kTrace[] = {
    {0, 330}, {64, 5140}, {205, 4010}, {224, 1750}, {245, 1110}, {264, 810}, {325, 380}, {392, 5140}, {535, 3170}, {555, 1640},
    {575, 1050}, {595, 780}, {660, 340}, {724, 5150}, {868, 2260}, {888, 1460}, {908, 1030}, {928, 760}, {994, 1500},
    {1059, 5140}, {1203, 2410}, {1224, 1360}, {1243, 970}, {1264, 720}, {1331, 5140}, {1517, 4920}, {1537, 1870},
    {1557, 1280}, {1577, 920}, {1603, 600}, {1645, 350}, {1712, 5140}, {1856, 2460}, {1876, 1510}, {1896, 1060},
    {1916, 780}, {1976, 340}, {2036, 5140}, {2196, 2120}, {2216, 1290}, {2236, 930}, {2256, 690}, {2321, 5140}};
constexpr std::uint32_t kTraceMs = 2400;
std::int32_t trace_at(std::uint32_t t) {
    t %= kTraceMs;   // the train repeats
    std::int32_t mv = kTrace[0].mv;
    for (const auto& r : kTrace) if (r.ms <= t) mv = r.mv;
    return mv;
}
struct Run { std::uint32_t started_at = 0, ended_at = 0; int starts = 0, ends = 0; };
// Samples every step ms from t0 to t1 with the given level function; a stall [s0, s1) takes no samples (a long paint).
template <typename F>
Run feed(VbusPulse& p, std::uint32_t t0, std::uint32_t t1, F level, std::uint32_t step = 20, std::uint32_t s0 = 0, std::uint32_t s1 = 0) {
    Run r;
    for (std::uint32_t t = t0; t < t1; t += step) {
        if (t >= s0 && t < s1) continue;
        const auto e = p.update(t, level(t));
        if (e == VbusPulse::Edge::Started) { ++r.starts; if (!r.started_at) r.started_at = t; }
        if (e == VbusPulse::Edge::Ended) { ++r.ends; r.ended_at = t; }
    }
    return r;
}
}  // namespace

static void the_measured_train_latches_within_a_second_and_holds() {
    VbusPulse p;
    const auto r = feed(p, 1000, 1000 + 8000, [](std::uint32_t t) { return trace_at(t - 1000); });
    CHECK(r.starts == 1 && r.ends == 0);
    CHECK(r.started_at > 1000 && r.started_at - 1000 <= 1000);
    CHECK(p.active());
    CHECK(p.period_ms() >= 280 && p.period_ms() <= 380);
    CHECK(p.peak_mv() == 5150);
}

static void a_long_paint_stall_does_not_drop_the_latch() {
    VbusPulse p;
    // two 520 ms stalls after the latch: a missed pulse doubles one gap, still inside kMaxGapMs
    const auto r = feed(p, 0, 6000, [](std::uint32_t t) { return trace_at(t); }, 20, 2000, 2520);
    CHECK(r.starts == 1 && r.ends == 0 && p.active());
    VbusPulse q;
    const auto s = feed(q, 0, 6000, [](std::uint32_t t) { return trace_at(t); }, 20, 3000, 4100);   // over kMaxGapMs: may restart
    CHECK(q.active());
    CHECK(s.ends <= 1);
}

static void rd_on_ends_it_once_vbus_holds() {
    VbusPulse p;
    feed(p, 0, 3000, [](std::uint32_t t) { return trace_at(t); });
    CHECK(p.active());
    // the Rd: VBUS stays at 5.14 V from here
    const auto r = feed(p, 3000, 6000, [](std::uint32_t) { return std::int32_t(5140); });
    CHECK(r.ends == 1 && !p.active());
    CHECK(r.ended_at - 3000 <= VbusPulse::kHoldMs + 400);
    CHECK(p.period_ms() == 0);
    // unplugged after the train: VBUS stays low, the latch ends too
    VbusPulse q;
    feed(q, 0, 3000, [](std::uint32_t t) { return trace_at(t); });
    const auto s = feed(q, 3000, 6000, [](std::uint32_t) { return std::int32_t(0); });
    CHECK(s.ends == 1 && !q.active());
}

static void the_slow_auto_off_cut_is_not_a_train() {
    // usb-a-no-load-auto-off: ~4 s up, ~0.6 s cut, repeated
    VbusPulse p;
    const auto r = feed(p, 0, 30000, [](std::uint32_t t) { return std::int32_t((t % 4600) < 4000 ? 5120 : 400); });
    CHECK(r.starts == 0 && !p.active());
}

static void unplugs_and_replugs_are_not_a_train() {
    VbusPulse p;
    // a charger plugged and pulled twice by hand within a second: two falls
    const auto r = feed(p, 0, 4000, [](std::uint32_t t) { return std::int32_t((t >= 100 && t < 400) || (t >= 700 && t < 1000) ? 5000 : 0); });
    CHECK(r.starts == 0 && !p.active());
    // a steady source, then a steady dark port: nothing
    VbusPulse q;
    CHECK(feed(q, 0, 5000, [](std::uint32_t) { return std::int32_t(5000); }).starts == 0);
    CHECK(feed(q, 5000, 9000, [](std::uint32_t) { return std::int32_t(0); }).starts == 0);
    // a stuck middle level never counts as a fall (dip window, a standby port at ~2.3 V)
    VbusPulse m;
    CHECK(feed(m, 0, 5000, [](std::uint32_t t) { return std::int32_t((t / 150) % 2 ? 5100 : 2300); }).starts == 0);
}

static void no_reading_is_ignored() {
    VbusPulse p;
    const auto r = feed(p, 0, 5000, [](std::uint32_t t) { return (t / 200) % 2 ? std::int32_t(5100) : std::int32_t(-1); });
    CHECK(r.starts == 0 && !p.active());
}

static void wraps_with_the_millisecond_clock() {
    VbusPulse p;
    const std::uint32_t t0 = 0xFFFFF000u;
    std::uint32_t t = t0;
    int starts = 0;
    for (int i = 0; i < 300; ++i, t += 20) if (p.update(t, trace_at(t - t0)) == VbusPulse::Edge::Started) ++starts;
    CHECK(starts == 1 && p.active());
}

int main() {
    the_measured_train_latches_within_a_second_and_holds();
    a_long_paint_stall_does_not_drop_the_latch();
    rd_on_ends_it_once_vbus_holds();
    the_slow_auto_off_cut_is_not_a_train();
    unplugs_and_replugs_are_not_a_train();
    no_reading_is_ignored();
    wraps_with_the_millisecond_clock();
    std::printf("test_vbus_pulse: %d checks, %d failed\n", g_n, g_bad);
    return g_bad ? 1 : 0;
}
