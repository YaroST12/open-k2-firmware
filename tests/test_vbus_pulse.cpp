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
struct Sink { std::int32_t ma = 0; bool inline_sink = false; std::int32_t (*ma_at)(std::uint32_t) = nullptr; bool own_rd = false; };
template <typename F>
Run feed(VbusPulse& p, std::uint32_t t0, std::uint32_t t1, F level, std::uint32_t step = 20, std::uint32_t s0 = 0, std::uint32_t s1 = 0,
         Sink sink = {}) {
    Run r;
    for (std::uint32_t t = t0; t < t1; t += step) {
        if (t >= s0 && t < s1) continue;
        const auto e = p.update(t, level(t), sink.ma_at ? sink.ma_at(t) : sink.ma, sink.inline_sink, sink.own_rd);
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
    const auto train = [](std::uint32_t t) { return trace_at(t); };
    const auto up = [](std::uint32_t) { return std::int32_t(5140); };
    {   // the K2's own Rd: a sink presented, the train is over on that sample
        VbusPulse p;
        feed(p, 0, 3000, train);
        CHECK(p.active());
        Sink rd; rd.own_rd = true;
        const auto r = feed(p, 3000, 6000, up, 20, 0, 0, rd);
        CHECK(r.ends == 1 && r.ended_at == 3000 && !p.active());
        CHECK(p.period_ms() == 0);
    }
    {   // VBUS held up with nothing of ours on the line (someone else's Rd): over once no fall came for kHoldMs
        VbusPulse p;
        feed(p, 0, 3000, train);
        const auto r = feed(p, 3000, 12000, up);
        CHECK(r.ends == 1 && !p.active());
        CHECK(r.ended_at - 3000 <= VbusPulse::kHoldMs + 400);
    }
    {   // unplugged after the train: VBUS stays low, released after kLowEndMs, not kHoldMs
        VbusPulse q;
        feed(q, 0, 3000, train);
        const auto s = feed(q, 3000, 9000, [](std::uint32_t) { return std::int32_t(0); });
        CHECK(s.ends == 1 && !q.active());
        CHECK(s.ended_at - 3000 >= VbusPulse::kLowEndMs && s.ended_at - 3000 <= VbusPulse::kLowEndMs + 40);
    }
}

// Hardware 2026-12-19 (115a305f): the same port paused inside its train (a top held 2.5-4 s, VBUS parked at 1.0-2.1 V for up to
// 3.4 s) and the latch dropped at each pause, so Home repainted. The measured 58 s latch once and hold to the end.
static void the_12_19_train_holds_through_its_pauses() {
    using namespace pulse_trace;
    VbusPulse p;
    const auto r = feed(p, 0, kTrace1219Ms, [](std::uint32_t t) { return at_1219(t); });
    CHECK(r.starts == 1 && r.ends == 0 && p.active());
    CHECK(r.started_at < kTrace1219DropsMs[0]);   // latched before the first place 115a305f let go
    // the logged period is the fall-to-fall gap: 317-348 ms on the device, ~335 ms in this trace
    CHECK(p.period_ms() >= 280 && p.period_ms() <= 380);
    // a 520 ms paint stall on each old drop point changes nothing
    VbusPulse q;
    Run s;
    for (std::uint32_t t = 0; t < kTrace1219Ms; t += 20) {
        bool stalled = false;
        for (const auto d : kTrace1219DropsMs) stalled = stalled || (t >= d - 260 && t < d + 260);
        if (stalled) continue;
        const auto e = q.update(t, at_1219(t), 0, false, false);
        if (e == VbusPulse::Edge::Started) ++s.starts;
        if (e == VbusPulse::Edge::Ended) ++s.ends;
    }
    CHECK(s.starts == 1 && s.ends == 0 && q.active());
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
    for (int i = 0; i < 300; ++i, t += 20) if (p.update(t, trace_at(t - t0), 0, false, false) == VbusPulse::Edge::Started) ++starts;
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
    the_12_19_train_holds_through_its_pauses();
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
