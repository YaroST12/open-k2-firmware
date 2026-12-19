// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The pulse detector (k2/pd/vbus_pulse.hpp) on the measured waveform of a USB-A port probing for a sink.
#include "k2/pd/vbus_pulse.hpp"
#include "vbus_pulse_trace.h"
#include <cstdint>
#include <cstdio>
#include <iterator>
using namespace k2::pd;
static int g_n = 0, g_bad = 0;
#define CHECK(c) do { g_n++; if (!(c)) { g_bad++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {
using pulse_trace::kTraceMs;
std::int32_t trace_at(std::uint32_t t) { return pulse_trace::at(t); }
struct Run { std::uint32_t started_at = 0, ended_at = 0; int starts = 0, ends = 0; };
// Samples every step ms from t0 to t1 with the given level function; a stall [s0, s1) takes no samples (a long paint).
// The current with each sample (mA) and the inline verdict; none by default: a port with no sink.
struct Sink { std::int32_t ma = 0; bool inline_sink = false; std::int32_t (*ma_at)(std::uint32_t) = nullptr; };
template <typename F>
Run feed(VbusPulse& p, std::uint32_t t0, std::uint32_t t1, F level, std::uint32_t step = 20, std::uint32_t s0 = 0, std::uint32_t s1 = 0,
         Sink sink = {}) {
    Run r;
    for (std::uint32_t t = t0; t < t1; t += step) {
        if (t >= s0 && t < s1) continue;
        const auto e = p.update(t, level(t), sink.ma_at ? sink.ma_at(t) : sink.ma, sink.inline_sink);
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
    CHECK(s.ended_at - 3000 <= VbusPulse::kHoldMs + 400);
    // a sink drawing current ends it on that sample, as before
    VbusPulse m;
    feed(m, 0, 3000, [](std::uint32_t t) { return trace_at(t); });
    const auto k = feed(m, 3000, 6000, [](std::uint32_t) { return std::int32_t(5100); }, 20, 0, 0, Sink{500});
    CHECK(k.ends == 1 && k.ended_at == 3000);
}

// A loop stall (a USB screenshot) samples nothing: the hold counts sampled time only, so the train survives it, and a steady
// port after it still ends within kHoldMs of samples.
static void a_loop_stall_is_not_a_steady_port() {
    VbusPulse p;
    feed(p, 0, 3000, [](std::uint32_t t) { return trace_at(t); });
    CHECK(p.active());
    // 2.5 s with no sample, then the train goes on from a top (a fall on the first sample would hide the stall)
    std::uint32_t back = 5500;
    while (trace_at(back) < VbusPulse::kTopMv) back += 20;
    const auto r = feed(p, 3000, 8000, [](std::uint32_t t) { return trace_at(t); }, 20, 3000, back);
    CHECK(r.ends == 0 && p.active());
    // a stall, then VBUS steady: over within kHoldMs + the capped step of sampled time after the stall
    const auto s = feed(p, 8000, 14000, [](std::uint32_t) { return std::int32_t(5140); }, 20, 8000, 10500);
    CHECK(s.ends == 1 && !p.active());
    CHECK(s.ended_at - 10500 <= VbusPulse::kHoldMs);
}

// Hardware 2026-12-19 (115a305f, cable not fully seated): the latch dropped three times. Two drops followed a 2.46 s USB
// screenshot that froze the loop (no samples); the trace holds the last record there, so the replay skips those windows as the
// device did. The third is the loose plug's long off phase (VBUS decays 1.43 to 1.12 V over 3.4 s, no rise): a real pause the
// 1.5 s hold ends on, then the train relatches. Holding through it would delay the end after a steady port by over 3.4 s.
static void the_12_19_train_survives_screenshots() {
    using namespace pulse_trace;
    VbusPulse p;
    Run r;
    for (std::uint32_t t = 0; t < kTrace1219Ms; t += 20) {
        bool stalled = false;
        for (const auto& w : kTrace1219StallsMs) stalled = stalled || (t > w[0] && t < w[1]);
        if (stalled) continue;
        const auto e = p.update(t, at_1219(t), 0, false);
        if (e == VbusPulse::Edge::Started) { ++r.starts; if (!r.started_at) r.started_at = t; }
        if (e == VbusPulse::Edge::Ended) { ++r.ends; r.ended_at = t; }
    }
    CHECK(r.starts == 2 && r.ends == 1 && p.active());
    // the one end is the loose plug's off phase, 1.5 s after its last fall
    CHECK(r.ended_at >= kTrace1219LooseMs[0] + VbusPulse::kHoldMs && r.ended_at <= kTrace1219LooseMs[0] + VbusPulse::kHoldMs + 60);
    CHECK(r.ended_at < kTrace1219LooseMs[1]);
    // the logged period is the fall-to-fall gap: 317-348 ms on the device, ~335 ms in this trace
    CHECK(p.period_ms() >= 280 && p.period_ms() <= 380);
    // the sink rules hold on this trace too: a current or a sink inline never latches
    for (const Sink sk : {Sink{120, false}, Sink{0, true}}) {
        VbusPulse m;
        CHECK(feed(m, 0, kTrace1219Ms, [](std::uint32_t t) { return at_1219(t); }, 20, 0, 0, sk).starts == 0 && !m.active());
    }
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
    for (int i = 0; i < 300; ++i, t += 20) if (p.update(t, trace_at(t - t0), 0, false) == VbusPulse::Edge::Started) ++starts;
    CHECK(starts == 1 && p.active());
}

// "No sink" rests on certain evidence (coordinator 2026-12-18): the same train with a sink drawing current, or a sink inline, is
// no probe for a sink and never latches; noise under kNoSinkMaxMa still latches; a sink that appears ends a latched train.
static void a_sink_drawing_current_is_never_a_train() {
    const auto trace = [](std::uint32_t t) { return trace_at(t); };
    for (const std::int32_t ma : {50, 300, 1500, -50, -800}) {   // either direction (a bank feeding back counts too)
        VbusPulse p;
        Sink s; s.ma = ma;
        CHECK(feed(p, 0, 8000, trace, 20, 0, 0, s).starts == 0 && !p.active());
    }
    {   // the current only at the tops, as a sink draws while VBUS is up
        VbusPulse p;
        Sink s; s.ma_at = [](std::uint32_t t) { return trace_at(t) >= 4500 ? std::int32_t(400) : std::int32_t(0); };
        CHECK(feed(p, 0, 8000, trace, 20, 0, 0, s).starts == 0 && !p.active());
    }
    {   // a sink inline, no current through the K2's shunt
        VbusPulse p;
        Sink s; s.inline_sink = true;
        CHECK(feed(p, 0, 8000, trace, 20, 0, 0, s).starts == 0 && !p.active());
    }
    {   // the power monitor's noise floor is no sink
        VbusPulse p;
        Sink s; s.ma_at = [](std::uint32_t t) { return std::int32_t(t % 3 == 0 ? 49 : t % 3 == 1 ? -49 : 12); };
        CHECK(feed(p, 0, 4000, trace, 20, 0, 0, s).starts == 1 && p.active());
        // then a sink draws: the latch ends at once, no hold time
        Sink load; load.ma = 900;
        const auto r = feed(p, 4000, 4100, trace, 20, 0, 0, load);
        CHECK(r.ends == 1 && r.ended_at == 4000 && !p.active());
    }
}

int main() {
    the_12_19_train_survives_screenshots();
    a_loop_stall_is_not_a_steady_port();
    a_sink_drawing_current_is_never_a_train();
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
