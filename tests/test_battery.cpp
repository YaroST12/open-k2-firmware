// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the battery efficiency recorder (k2/battery/battery.hpp): the integrator with both directions, the phase-end
// rule, the round trip, the curve's decimation, the record format, the efficiency, the store and the boot after a reset.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <vector>

#include "k2/battery/battery.hpp"
#include "k2/battery/battery_wire.hpp"
#include "k2/core/fs.hpp"
#include "k2/core/ringlog.hpp"
#include "ramdisk.hpp"
#include "test_util.h"

using namespace k2::battery;

namespace {

constexpr std::uint64_t kUjPerWh = 3'600'000'000ull, kUcPerAh = 3'600'000'000ull;

// 5 V at 1 A forward for an hour in 1 s steps: 5 Wh and 1 Ah, all forward.
void test_integrate_forward_hour() {
    Flow f;
    for (int i = 0; i < 3600; i++) integrate(f, 5000, 1000, 5000, 1000, 1000);
    CHECK_EQ(f.uj_fwd, 5 * kUjPerWh);
    CHECK_EQ(f.uc_fwd, 1 * kUcPerAh);
    CHECK_EQ(f.uj_rev, 0u);
    CHECK_EQ(f.uc_rev, 0u);
}

// The same backwards lands in the reverse counters, never subtracted from the forward ones.
void test_integrate_reverse() {
    Flow f;
    integrate(f, 5000, 1000, 5000, 1000, 1000);    // 5 J forward
    integrate(f, 9000, -2000, 9000, -2000, 500);   // 18 W x 0.5 s = 9 J back
    CHECK_EQ(f.uj_fwd, 5'000'000u);
    CHECK_EQ(f.uj_rev, 9'000'000u);
    CHECK_EQ(f.uc_fwd, 1'000'000u);
    CHECK_EQ(f.uc_rev, 1'000'000u);
}

// A step from +1 A to -1 A at 5 V crosses zero half way: a quarter of the rectangle each way (the triangles), nothing cancels.
void test_integrate_zero_crossing() {
    Flow f;
    integrate(f, 5000, 1000, 5000, -1000, 1000);
    CHECK_EQ(f.uj_fwd, 1'250'000u);   // 5 W x 0.5 s / 2
    CHECK_EQ(f.uj_rev, 1'250'000u);
    CHECK_EQ(f.uc_fwd, 250'000u);     // 1 A x 0.5 s / 2
    CHECK_EQ(f.uc_rev, 250'000u);
    // off centre: +3 A to -1 A crosses at 3/4 of the step
    Flow g;
    integrate(g, 4000, 3000, 4000, -1000, 400);
    CHECK_EQ(g.uc_fwd, 450'000u);     // 3 A x 300 ms / 2
    CHECK_EQ(g.uc_rev, 50'000u);      // 1 A x 100 ms / 2
}

void test_deadband() {
    CHECK_EQ(deadband(19), 0);
    CHECK_EQ(deadband(-19), 0);
    CHECK_EQ(deadband(20), 20);
    CHECK_EQ(deadband(-25), -25);
}

// Feeds (mv, ma) every `step` ms from t for `ms`; returns the time after.
std::uint32_t feed(Recorder &r, std::uint32_t t, std::uint32_t ms, std::int32_t mv, std::int32_t ma, std::uint32_t step = 100) {
    for (std::uint32_t e = 0; e < ms; e += step, t += step) r.sample(t, mv, ma, true);
    return t;
}

// Charge: forward current is energy into the bank. The phase ends by itself once |I| stayed under 50 mA for 60 s, and its
// time stops where the quiet began.
void test_charge_auto_end() {
    Recorder r;
    CHECK_EQ(int(r.start(Mode::Charge, Wiring::SamePort, Config{}, 7)), int(Recorder::Start::Ok));
    CHECK_EQ(int(r.state()), int(State::Measuring));
    CHECK_EQ(r.dirty(), false);   // the first phase is written when it ends
    std::uint32_t t = feed(r, 0, 3601'000, 5000, 2000, 1000);       // 10 W for an hour (the first sample primes)
    t = feed(r, t, 59'000, 5000, 30, 1000);                          // under the threshold, not long enough yet
    CHECK_EQ(int(r.state()), int(State::Measuring));
    t = feed(r, t, 2'000, 5000, 30, 1000);
    CHECK_EQ(int(r.state()), int(State::Done));
    CHECK_EQ(r.dirty(), true);
    const Phase &p = r.phase(0);
    CHECK_EQ(int(p.end), int(End::Auto));
    CHECK_EQ(p.ms, 3601'000u);                                        // to the first quiet sample: the tail is not phase time
    CHECK_COND(p.uj_in >= 10 * kUjPerWh && p.uj_in < 10 * kUjPerWh + kUjPerWh / 100);   // + the 30 mA tail
    CHECK_EQ(p.uj_out, 0u);
    CHECK_COND(p.uc_in >= 2 * kUcPerAh);
    (void)t;
}

// The end rule waits for the current to reach the threshold first: a phase started before the bank is plugged in does not end.
void test_end_rule_needs_flow_first() {
    Recorder r;
    r.start(Mode::Charge, Wiring::SamePort, Config{}, 1);
    feed(r, 0, 600'000, 5000, 0, 1000);
    CHECK_EQ(int(r.state()), int(State::Measuring));
    // dips shorter than the window do not end it
    std::uint32_t t = feed(r, 600'000, 10'000, 5000, 500, 1000);
    t = feed(r, t, 30'000, 5000, 10, 1000);
    t = feed(r, t, 10'000, 5000, 500, 1000);
    t = feed(r, t, 30'000, 5000, 10, 1000);
    CHECK_EQ(int(r.state()), int(State::Measuring));
    CHECK_EQ(r.end_phase(), true);   // by hand
    CHECK_EQ(int(r.state()), int(State::Done));
    CHECK_EQ(int(r.phase(0).end), int(End::Manual));
    CHECK_EQ(r.end_phase(), false);
    (void)t;
}

// Same port, discharge: the bank on the output side feeds back, reverse current = out of the bank.
void test_discharge_same_port_reverse() {
    Recorder r;
    r.start(Mode::Discharge, Wiring::SamePort, Config{}, 2);
    feed(r, 0, 3600'000 + 1000, 5000, -1000, 1000);
    const Phase &p = r.phase(0);
    CHECK_EQ(int(p.kind), int(Kind::Discharge));
    CHECK_EQ(p.uj_out, 5 * kUjPerWh);
    CHECK_EQ(p.uc_out, 1 * kUcPerAh);
    CHECK_EQ(p.uj_in, 0u);
}

// Moved, discharge: the bank sits on the input side, forward current = out of the bank.
void test_discharge_moved_forward() {
    Recorder r;
    r.start(Mode::Discharge, Wiring::Moved, Config{}, 3);
    feed(r, 0, 3600'000 + 1000, 9000, 1000, 1000);
    CHECK_EQ(r.phase(0).uj_out, 9 * kUjPerWh);
    CHECK_EQ(r.phase(0).uj_in, 0u);
}

// This K2's bench sign: the charger-to-bank flow reads NEGATIVE (the firmware's positive is bottom port to top port, and the
// charger sat on the top port). The column follows the phase's kind, not the sign: charge = in, discharge = out, either wiring.
void test_negative_sign_all_wirings() {
    for (const Wiring w : {Wiring::SamePort, Wiring::Moved}) {
        Recorder c;
        c.start(Mode::Charge, w, Config{}, 20);
        feed(c, 0, 3600'000 + 1000, 5000, -2000, 1000);
        CHECK_EQ(c.phase(0).uj_in, 10 * kUjPerWh);
        CHECK_EQ(c.phase(0).uc_in, 2 * kUcPerAh);
        CHECK_EQ(c.phase(0).uj_out + c.phase(0).uc_out, 0u);
    }
    // same port: the bank stays where the charger fed it and feeds back: positive here
    Recorder s;
    s.start(Mode::Discharge, Wiring::SamePort, Config{}, 21);
    feed(s, 0, 3600'000 + 1000, 20000, 862, 1000);
    CHECK_EQ(s.phase(0).uj_out, 17'240 * kUjPerWh / 1000);
    CHECK_EQ(s.phase(0).uj_in + s.phase(0).uc_in, 0u);
    // moved: the bank on the charger's port feeds a load on the other: negative here (the 2026-11-24 run)
    Recorder m;
    m.start(Mode::Discharge, Wiring::Moved, Config{}, 22);
    feed(m, 0, 3600'000 + 1000, 20000, -862, 1000);
    CHECK_EQ(m.phase(0).uj_out, 17'240 * kUjPerWh / 1000);
    CHECK_EQ(m.phase(0).uc_out, 862ull * kUcPerAh / 1000);
    CHECK_EQ(m.phase(0).uj_in + m.phase(0).uc_in, 0u);
}

// Round trips with that sign: the outflow that starts the discharge is the bank's, found from the charge's direction.
void test_negative_sign_round_trips() {
    Recorder s;
    s.start(Mode::RoundTrip, Wiring::SamePort, Config{.end_ma = 100, .end_s = 30}, 23);
    std::uint32_t t = feed(s, 0, 3601'000, 5000, -2000, 1000);   // 10 Wh in
    t = feed(s, t, 31'000, 5000, 0, 1000);
    CHECK_EQ(int(s.state()), int(State::Between));
    t = feed(s, t, 10'000, 5000, -500, 1000);                     // the charger back on: not an outflow
    CHECK_EQ(int(s.state()), int(State::Between));
    t = feed(s, t, 1'000, 5000, 0, 1000);
    t = feed(s, t, 3600'000, 5000, 1600, 1000);                   // the bank feeds back: out
    CHECK_EQ(int(s.state()), int(State::Measuring));
    CHECK_EQ(s.phases(), 2);
    CHECK_COND(s.phase(1).uj_out > 7 * kUjPerWh);
    CHECK_EQ(s.phase(1).uj_in, 0u);
    Recorder m;
    m.start(Mode::RoundTrip, Wiring::Moved, Config{}, 24);
    t = feed(m, 0, 60'000, 5000, -1000, 1000);
    m.end_phase();
    t = feed(m, t, 20'000, 5000, -1000, 1000);                    // still on the charger: no unplug, no discharge
    CHECK_EQ(int(m.state()), int(State::Between));
    t = feed(m, t, 2'000, 0, 0, 1000);                            // unplugged
    t = feed(m, t, 20'000, 5000, 1000, 1000);                     // the wrong way for a moved bank: not an outflow
    CHECK_EQ(int(m.state()), int(State::Between));
    t = feed(m, t, 1'000, 5000, 0, 1000);
    t = feed(m, t, 7'000, 5000, -1000, 1000);                     // the bank on the charger's port feeding a load
    CHECK_EQ(int(m.state()), int(State::Measuring));
    CHECK_COND(m.phase(1).uj_out > 0);
    CHECK_EQ(m.phase(1).uj_in, 0u);
    CHECK_COND(m.phase(0).uj_in > 0);
    CHECK_EQ(m.phase(0).uj_out, 0u);
    (void)t;
}

// Gaps: a step longer than kGapMs is counted, not integrated; offline samples prime again.
void test_gap_not_integrated() {
    Recorder r;
    r.start(Mode::Charge, Wiring::SamePort, Config{}, 4);
    r.sample(0, 5000, 1000, true);
    r.sample(1000, 5000, 1000, true);         // 5 J
    r.sample(11000, 5000, 1000, true);        // 10 s gap: not integrated
    r.sample(12000, 5000, 1000, false);       // offline
    r.sample(13000, 5000, 1000, true);        // primes
    r.sample(14000, 5000, 1000, true);        // 5 J
    CHECK_EQ(r.phase(0).uj_in, 10'000'000u);
    CHECK_EQ(r.phase(0).gaps, 1u);
}

// Idle noise inside the dead band counts nothing.
void test_deadband_noise_counts_nothing() {
    Recorder r;
    r.start(Mode::Charge, Wiring::SamePort, Config{}, 5);
    std::uint32_t t = 0;
    for (int i = 0; i < 1000; i++, t += 100) r.sample(t, 5000, i % 2 ? 15 : -15, true);
    CHECK_EQ(r.phase(0).uj_in + r.phase(0).uj_out, 0u);
}

// Round trip, same port: charge (forward in), the charger leaves (quiet), a load takes from the bank (reverse); the discharge
// starts by itself once the outflow held 5 s, and those 5 s count. Efficiency = Wh out / Wh in.
void test_round_trip_same_port() {
    Recorder r;
    r.start(Mode::RoundTrip, Wiring::SamePort, Config{.end_ma = 100, .end_s = 30}, 9);
    std::uint32_t t = feed(r, 0, 3601'000, 5000, 2000, 1000);   // 10 Wh in
    t = feed(r, t, 31'000, 5000, 0, 1000);                       // full: quiet 30 s
    CHECK_EQ(int(r.state()), int(State::Between));
    CHECK_EQ(int(r.phase(0).end), int(End::Auto));
    r.clean();
    t = feed(r, t, 3'000, 5000, -1000, 1000);                    // outflow, not held yet
    CHECK_EQ(int(r.state()), int(State::Between));
    t = feed(r, t, 1'000, 5000, 0, 1000);                        // stopped: the 3 s are dropped
    CHECK_EQ(r.phase(1).uj_out, 0u);
    t = feed(r, t, 6'000, 5000, -1600, 1000);                    // 8 W out, held 5 s
    CHECK_EQ(int(r.state()), int(State::Measuring));
    CHECK_EQ(r.phases(), 2);
    CHECK_EQ(r.dirty(), true);
    t = feed(r, t, 3600'000 - 6'000, 5000, -1600, 1000);
    t = feed(r, t, 31'000, 5000, 0, 1000);
    CHECK_EQ(int(r.state()), int(State::Done));
    const Phase &d = r.phase(1);
    CHECK_EQ(int(d.kind), int(Kind::Discharge));
    // the hour of 8 W counted from the first outflow sample (the first step ramps from 0 A)
    CHECK_COND(d.uj_out > 8 * kUjPerWh - 8 * kUjPerWh / 1000 && d.uj_out <= 8 * kUjPerWh);
    Record rec;
    r.to_record(rec);
    CHECK_EQ(has_efficiency(rec), true);
    const Sums s = sums(rec);
    const std::uint16_t eff = ratio_permille(s.uwh_out, s.uwh_in);
    CHECK_COND(eff >= 798 && eff <= 800);    // 8 / 10, the ramp step a hair under
    (void)t;
}

// Moved wiring: after the charge the outflow is forward, and it only starts the discharge once VBUS went away (the bank was
// unplugged to move it); a top-up trickle with the charger still on does not.
void test_round_trip_moved_needs_unplug() {
    Recorder r;
    r.start(Mode::RoundTrip, Wiring::Moved, Config{}, 10);
    std::uint32_t t = feed(r, 0, 60'000, 5000, 1000, 1000);
    CHECK_EQ(r.end_phase(), true);                               // by hand, still charging
    CHECK_EQ(int(r.state()), int(State::Between));
    t = feed(r, t, 20'000, 5000, 1000, 1000);                    // forward flow, no unplug: no discharge
    CHECK_EQ(int(r.state()), int(State::Between));
    t = feed(r, t, 2'000, 0, 0, 1000);                           // unplugged
    t = feed(r, t, 7'000, 5000, 1000, 1000);                     // on the input side now, feeding a load
    CHECK_EQ(int(r.state()), int(State::Measuring));
    CHECK_COND(r.phase(1).uj_out > 0);
    CHECK_EQ(r.phase(1).uj_in, 0u);
    (void)t;
}

// OK in Between starts the discharge at once; finish() in Between closes the run with the charge alone (no efficiency).
void test_round_trip_manual() {
    Recorder a;
    a.start(Mode::RoundTrip, Wiring::SamePort, Config{}, 11);
    feed(a, 0, 10'000, 5000, 1000, 1000);
    a.end_phase();
    CHECK_EQ(a.next(), true);
    CHECK_EQ(int(a.state()), int(State::Measuring));
    CHECK_EQ(a.next(), false);
    Recorder b;
    b.start(Mode::RoundTrip, Wiring::SamePort, Config{}, 12);
    feed(b, 0, 10'000, 5000, 1000, 1000);
    b.end_phase();
    CHECK_EQ(b.finish(), true);
    CHECK_EQ(int(b.state()), int(State::Done));
    Record rec;
    b.to_record(rec);
    CHECK_EQ(rec.phases, 1);
    CHECK_EQ(has_efficiency(rec), false);
    CHECK_EQ(int(b.start(Mode::Charge, Wiring::SamePort, Config{}, 13)), int(Recorder::Start::Ok));   // a new run replaces it
    CHECK_EQ(int(b.start(Mode::Charge, Wiring::SamePort, Config{}, 14)), int(Recorder::Start::Busy));
    CHECK_EQ(int(Recorder{}.start(Mode::Charge, Wiring::SamePort, Config{.end_ma = 5}, 1)), int(Recorder::Start::BadArg));
}

// The curve: 10 s points until 60 are full, then pairs merge and the interval doubles, so a long run always fits.
void test_curve_decimation() {
    Curve c;
    for (int i = 0; i < 60; i++) c.add(10'000, 5000 + 100 * i, 1000);
    CHECK_EQ(c.n, 60);
    CHECK_EQ(c.interval_s, 10);
    c.mark_split();                          // the discharge would start at point 60
    CHECK_EQ(c.split, 60);
    c.add(10'000, 9000, -2000);              // 10 s more: the buffer folds to 30 points of 20 s; the open point waits for 20 s
    CHECK_EQ(c.n, 30);
    CHECK_EQ(c.interval_s, 20);
    CHECK_EQ(c.split, 30);
    std::int32_t mv, ma;
    c.point(0, mv, ma);
    CHECK_EQ(mv, 5050);                      // (5000 + 5100) / 2
    CHECK_EQ(ma, 1000);
    c.add(10'000, 9000, -2000);
    CHECK_EQ(c.n, 31);
    c.point(30, mv, ma);
    CHECK_EQ(mv, 9000);
    CHECK_EQ(ma, -2000);
    // ten hours in 1 s steps still fit
    Curve d;
    for (int i = 0; i < 36000; i++) d.add(1000, 12000, 3000);
    CHECK_COND(d.n <= Curve::kPoints && d.n > Curve::kPoints / 2);
    CHECK_EQ(std::uint32_t(d.n) * d.interval_s <= 36000u, true);
    CHECK_EQ(d.interval_s, 640);
}

// Packing keeps 10 mV and 4 mA and clamps at the field limits.
void test_curve_pack() {
    std::uint8_t p[3];
    std::int32_t mv, ma;
    Curve::pack(p, 20010, -4996);
    Curve::unpack(p, mv, ma);
    CHECK_EQ(mv, 20010);
    CHECK_EQ(ma, -4996);
    Curve::pack(p, 99999, 99999);
    Curve::unpack(p, mv, ma);
    CHECK_EQ(mv, 40950);
    CHECK_EQ(ma, 8188);
}

// The record: every field round-trips, the CRC catches a flipped bit, a short or foreign buffer is refused.
void test_record_round_trip() {
    Record r;
    r.mode = Mode::RoundTrip;
    r.wiring = Wiring::Moved;
    r.state = RunState::Between;
    r.phases = 2;
    r.resumes = 3;
    r.id = 513;
    r.cfg = Config{.end_ma = 120, .end_s = 300};
    r.interval_s = 40;
    r.points = 2;
    r.split = 1;
    r.ph[0] = PhaseRec{Kind::Charge, End::Auto, 2, 7200, 51'000'000, 12, 10'200'000, 3};
    r.ph[1] = PhaseRec{Kind::Discharge, End::Lost, 0, 60, 0, 44'000'000, 0, 8'800'000};
    Curve::pack(&r.pts[0], 5000, 2000);
    Curve::pack(&r.pts[3], 9000, -1500);
    std::uint8_t buf[kRecordBytes];
    CHECK_EQ(encode(r, buf), kRecordBytes);
    CHECK_EQ(buf[0], 'B');
    CHECK_EQ(buf[1], 'R');
    Record d;
    CHECK_EQ(decode(buf, d), true);
    CHECK_EQ(int(d.mode), int(Mode::RoundTrip));
    CHECK_EQ(int(d.wiring), int(Wiring::Moved));
    CHECK_EQ(int(d.state), int(RunState::Between));
    CHECK_EQ(d.phases, 2);
    CHECK_EQ(d.resumes, 3);
    CHECK_EQ(d.id, 513);
    CHECK_EQ(d.cfg.end_ma, 120);
    CHECK_EQ(d.cfg.end_s, 300);
    CHECK_EQ(d.interval_s, 40);
    CHECK_EQ(d.points, 2);
    CHECK_EQ(d.split, 1);
    CHECK_EQ(int(d.ph[0].end), int(End::Auto));
    CHECK_EQ(d.ph[0].gaps, 2);
    CHECK_EQ(d.ph[0].secs, 7200u);
    CHECK_EQ(d.ph[0].uwh_in, 51'000'000u);
    CHECK_EQ(d.ph[0].uwh_out, 12u);
    CHECK_EQ(d.ph[0].uah_in, 10'200'000u);
    CHECK_EQ(int(d.ph[1].kind), int(Kind::Discharge));
    CHECK_EQ(int(d.ph[1].end), int(End::Lost));
    CHECK_EQ(d.ph[1].uwh_out, 44'000'000u);
    CHECK_EQ(d.ph[1].uah_out, 8'800'000u);
    CHECK_EQ(std::memcmp(d.pts.data(), r.pts.data(), 6), 0);
    buf[20] ^= 1;
    CHECK_EQ(decode(buf, d), false);
    buf[20] ^= 1;
    CHECK_EQ(decode(std::span<const std::uint8_t>(buf, kRecordBytes - 1), d), false);
    buf[2] = 9;   // a version this build does not know
    CHECK_EQ(decode(buf, d), false);
    CHECK_EQ(encode(r, std::span<std::uint8_t>(buf, 10)), 0u);
}

// Version 2 keeps what a cold resume needs (each phase's direction, the armed end rule) and the time the resumes are known to
// have lost; a version 1 file an older firmware left still reads (no gap, no flags).
void test_record_v2_resume_fields() {
    Record r;
    r.mode = Mode::Discharge;
    r.state = RunState::Measuring;
    r.phases = 1;
    r.resumes = 2;
    r.id = 7;
    r.armed = true;
    r.gap_s = 70'000;
    r.ph[0] = PhaseRec{Kind::Discharge, End::Running, 2, 3600, 5, 9'000'000, 1, 1'800'000, true};
    std::uint8_t buf[kRecordBytes];
    CHECK_EQ(kRecordBytes, 250u);
    CHECK_EQ(encode(r, buf), kRecordBytes);
    CHECK_EQ(buf[2], 2);
    Record d;
    CHECK_EQ(decode(buf, d), true);
    CHECK_EQ(d.version, 2);
    CHECK_EQ(d.armed, true);
    CHECK_EQ(d.gap_s, 70'000u);
    CHECK_EQ(d.ph[0].in_rev, true);
    CHECK_EQ(int(d.ph[0].kind), int(Kind::Discharge));
    CHECK_EQ(int(d.state), int(RunState::Measuring));
    // the same run as version 1 wrote it: 246 bytes, no flag bits, the CRC at 244
    std::uint8_t v1[kRecordBytesV1];
    std::memcpy(v1, buf, kRecordBytesV1);
    v1[2] = 1;
    v1[4] &= 0x7F;
    v1[16] &= 0x7F;
    const std::uint16_t crc = k2::ringlog::crc16(0xFFFF, {v1, kRecordBytesV1 - 2});
    v1[kRecordBytesV1 - 2] = std::uint8_t(crc);
    v1[kRecordBytesV1 - 1] = std::uint8_t(crc >> 8);
    CHECK_EQ(decode(v1, d), true);
    CHECK_EQ(d.version, 1);
    CHECK_EQ(d.armed, false);
    CHECK_EQ(d.gap_s, 0u);
    CHECK_EQ(d.ph[0].in_rev, false);
    CHECK_EQ(d.ph[0].uwh_out, 9'000'000u);
    v1[4] |= 0x80;   // a flag bit version 1 never had
    CHECK_EQ(decode(v1, d), false);
}

// Efficiency: tenths of a percent, rounded; nothing in = no ratio.
void test_ratio() {
    CHECK_EQ(ratio_permille(873, 1000), 873);
    CHECK_EQ(ratio_permille(2, 3), 667);
    CHECK_EQ(ratio_permille(5, 0), kNoRatio);
    CHECK_EQ(ratio_permille(12'000'000'000ull, 10'000'000'000ull), 1200);
}

// ---- the store and the service, on a RAM volume ---------------------------------------------------------------------------

struct Vol {
    k2test::RamDisk disk{32};
    k2::fs::Fs fs{disk, 32};
    Vol() {
        bool formatted = false;
        fs.mount_or_format(formatted);
    }
};

Record done_record(std::uint16_t id) {
    Record r;
    r.mode = Mode::Charge;
    r.state = RunState::Done;
    r.phases = 1;
    r.id = id;
    r.interval_s = Curve::kFirstIntervalS;
    r.ph[0] = PhaseRec{Kind::Charge, End::Auto, 0, 100, id * 1000u, 0, id * 200u, 0};
    return r;
}

// One file per run, the newest first; prune keeps the newest; next_id follows the highest.
void test_store_list_prune() {
    Vol v;
    std::uint16_t ids[8];
    CHECK_EQ(store::list(v.fs, ids, 8), 0);
    CHECK_EQ(store::next_id(v.fs), 1);
    for (std::uint16_t id = 1; id <= 6; id++) CHECK_EQ(store::save(v.fs, done_record(id)), true);
    CHECK_EQ(store::list(v.fs, ids, 8), 6);
    CHECK_EQ(ids[0], 6);
    CHECK_EQ(ids[5], 1);
    CHECK_EQ(store::list(v.fs, ids, 2), 2);   // the newest two
    CHECK_EQ(ids[0], 6);
    CHECK_EQ(ids[1], 5);
    store::prune(v.fs, 4);
    CHECK_EQ(store::list(v.fs, ids, 8), 4);
    CHECK_EQ(ids[3], 3);
    Record r;
    CHECK_EQ(store::load(v.fs, 3, r), true);
    CHECK_EQ(r.ph[0].uwh_in, 3000u);
    CHECK_EQ(store::load(v.fs, 1, r), false);
    CHECK_EQ(store::next_id(v.fs), 7);
    CHECK_COND(std::string(store::path_of(65535).data()) == "/bt/65535.rec");
    CHECK_EQ(v.fs.exists("/bt6.rec"), false);                // the runs live in their own directory, not the root
    // only <id>.rec counts in it
    const std::uint8_t b[4] = {1, 2, 3, 4};
    CHECK_EQ(int(v.fs.write_file("/bt/9.rec.tmp", b)), int(k2::fs::Err::Ok));
    CHECK_EQ(int(v.fs.write_file("/bt/x.rec", b)), int(k2::fs::Err::Ok));
    CHECK_EQ(int(v.fs.mkdir("/bt/8")), int(k2::fs::Err::Ok));
    CHECK_EQ(store::list(v.fs, ids, 8), 4);
    CHECK_EQ(ids[0], 6);
}

std::uint32_t serve(Service &s, std::uint32_t t, std::uint32_t ms, std::int32_t mv, std::int32_t ma, bool may_write = true,
                    std::uint32_t step = 1000) {
    for (std::uint32_t e = 0; e < ms; e += step, t += step) s.poll(t, mv, ma, true, may_write);
    return t;
}

// The record is written when a phase ends and every kSaveMs while it measures (never at the start: an empty run takes no
// slot); a write the caller does not allow waits.
void test_service_writes_at_boundaries() {
    Vol v;
    Service::Checkpoint ck{};
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::Nothing));
    CHECK_EQ(int(s.start(Mode::Charge, Wiring::SamePort, false)), int(Recorder::Start::NoMonitor));
    CHECK_EQ(int(s.start(Mode::Charge, Wiring::SamePort, true)), int(Recorder::Start::Ok));
    CHECK_EQ(s.rec().id(), 1);
    std::uint32_t t = serve(s, 0, 3000, 5000, 1000);
    Record r;
    CHECK_EQ(store::load(v.fs, 1, r), false);
    v.disk.reset_counters();
    t = serve(s, t, 600'000, 5000, 1000);                     // ten minutes measuring: progress saves (the live file)
    CHECK_EQ(store::load_live(v.fs, r), true);
    CHECK_EQ(int(r.state), int(RunState::Measuring));
    t = serve(s, t, 61'000, 5000, 0, false);                   // the end rule closes it; a charger test owns the flash
    CHECK_EQ(int(s.rec().state()), int(State::Done));
    CHECK_EQ(store::load(v.fs, 1, r), false);
    CHECK_EQ(store::load_live(v.fs, r), true);
    CHECK_EQ(int(r.state), int(RunState::Measuring));
    t = serve(s, t, 1000, 5000, 0);                            // allowed again: the record is written
    CHECK_EQ(store::load(v.fs, 1, r), true);
    CHECK_EQ(int(r.state), int(RunState::Done));
    CHECK_EQ(int(r.ph[0].end), int(End::Auto));
    CHECK_COND(r.ph[0].uwh_in > 830'000 && r.ph[0].uwh_in <= 838'000);   // 5 W x 603 s
    CHECK_EQ(s.write_failed(), false);
    (void)t;
}

// Every new run is a new file; only the newest kKeep stay.
void test_service_keeps_newest() {
    Vol v;
    Service::Checkpoint ck{};
    Service s;
    s.boot(&v.fs, &ck, false);
    std::uint32_t t = 0;
    for (int i = 0; i < 6; i++) {
        CHECK_EQ(int(s.start(Mode::Discharge, Wiring::SamePort, true)), int(Recorder::Start::Ok));
        t = serve(s, t, 10'000, 5000, -500);
        s.rec().finish();
        t = serve(s, t, 1000, 5000, 0);
    }
    std::uint16_t ids[8];
    CHECK_EQ(store::list(v.fs, ids, 8), store::kKeep);
    CHECK_EQ(ids[0], 6);
    Record r;
    CHECK_EQ(store::load(v.fs, 6, r), true);
    CHECK_EQ(int(r.ph[0].end), int(End::Manual));
    CHECK_COND(r.ph[0].uwh_out > 0);
}

// A warm reset keeps the SRAM checkpoint: the run goes on with its totals (the gap counted, not integrated).
void test_service_warm_resume() {
    Vol v;
    Service::Checkpoint ck{};
    std::uint64_t before = 0;
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Charge, Wiring::SamePort, true);
        serve(s, 0, 600'500, 5000, 1000);
        before = s.rec().phase(0).uj_in;
    }
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, true)), int(Service::Boot::ResumedRam));
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
    CHECK_EQ(s.rec().resumes(), 1);
    CHECK_EQ(s.rec().phase(0).gaps, 1);
    CHECK_COND(s.rec().phase(0).uj_in <= before && s.rec().phase(0).uj_in + 5'000'000 >= before);   // within the last second
    // the same SRAM after a cold boot (or a corrupted checkpoint) does not count: the flash's last save resumes instead
    Service c;
    ck.crc ^= 1;
    CHECK_EQ(int(c.boot(&v.fs, &ck, true)), int(Service::Boot::ResumedFlash));
    CHECK_COND(c.rec().phase(0).uj_in < s.rec().phase(0).uj_in);
}

// A run that ended is not resumed by a later warm reset (the checkpoint follows the end, even between its 1 s ticks).
void test_service_warm_after_end() {
    Vol v;
    Service::Checkpoint ck{};
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Discharge, Wiring::SamePort, true);
        std::uint32_t t = serve(s, 0, 10'500, 5000, -1000, true, 500);   // the last tick at 10 s
        s.rec().finish();
        s.poll(t + 100, 5000, 0, true, true);                             // one poll, before the next tick
    }
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, true)), int(Service::Boot::Nothing));
    CHECK_EQ(int(s.rec().state()), int(State::Idle));
}

// A round trip cut between its phases waits again after a cold boot; cut in its discharge, the discharge resumes from its
// last save with the charge kept.
void test_service_cold_boot() {
    Vol v;
    Service::Checkpoint ck{};
    {
        Service s;
        CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::Nothing));
        CHECK_EQ(int(s.start(Mode::RoundTrip, Wiring::Moved, true)), int(Recorder::Start::Ok));
        CHECK_EQ(s.rec().id(), 1);
        std::uint32_t t = serve(s, 0, 600'000, 5000, 1000);
        t = serve(s, t, 61'000, 5000, 0);
        CHECK_EQ(int(s.rec().state()), int(State::Between));
        serve(s, t, 2000, 0, 0);
    }
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::ResumedBetween));
    CHECK_EQ(int(s.rec().state()), int(State::Between));
    CHECK_EQ(s.rec().id(), 1);
    // the bank went to the input port: its outflow held 5 s starts the discharge (the power cut was the swap)
    std::uint32_t t = serve(s, 0, 7000, 5000, 1000);
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
    CHECK_EQ(s.rec().phases(), 2);
    serve(s, t, 30'000, 5000, 1000);
    const std::uint64_t charged = s.rec().phase(0).uj_in;
    Service c;   // cut in the discharge: it goes on from its last save, the charge's totals kept
    CHECK_EQ(int(c.boot(&v.fs, &ck, false)), int(Service::Boot::ResumedFlash));
    CHECK_EQ(int(c.rec().state()), int(State::Measuring));
    CHECK_EQ(c.rec().phases(), 2);
    CHECK_EQ(int(c.rec().phase(0).end), int(End::Auto));
    CHECK_COND(c.rec().phase(0).uj_in + 3600u > charged);
    CHECK_COND(c.rec().phase(1).uj_out > 0);
    t = serve(c, 1000, 20'000, 5000, 1000);
    c.rec().finish();
    serve(c, t, 1000, 0, 0);
    Record r;
    CHECK_EQ(store::load(v.fs, 1, r), true);
    CHECK_EQ(int(r.state), int(RunState::Done));
    CHECK_EQ(int(r.ph[1].end), int(End::Manual));
    CHECK_EQ(has_efficiency(r), true);
}

// A cold boot between the phases: the record gives back the charge's direction (negative here, moved wiring).
void test_service_cold_between_negative() {
    Vol v;
    Service::Checkpoint ck{};
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::RoundTrip, Wiring::Moved, true);
        std::uint32_t t = serve(s, 0, 600'000, 5000, -1000);
        t = serve(s, t, 61'000, 5000, 0);
        CHECK_EQ(int(s.rec().state()), int(State::Between));
        serve(s, t, 2000, 0, 0);
    }
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::ResumedBetween));
    std::uint32_t t = serve(s, 0, 7000, 5000, 1000);   // the wrong way for a moved bank
    CHECK_EQ(int(s.rec().state()), int(State::Between));
    t = serve(s, t, 1000, 5000, 0);
    t = serve(s, t, 7000, 5000, -1000);                 // the bank on the charger's port feeding a load
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
    CHECK_COND(s.rec().phase(1).uj_out > 0);
    CHECK_EQ(s.rec().phase(1).uj_in, 0u);
}

// Without a volume (or a full one) the recorder still measures; the write failure shows.
void test_service_no_volume() {
    Service::Checkpoint ck{};
    Service s;
    CHECK_EQ(int(s.boot(nullptr, &ck, false)), int(Service::Boot::Nothing));
    CHECK_EQ(int(s.start(Mode::Charge, Wiring::SamePort, true)), int(Recorder::Start::Ok));
    CHECK_EQ(s.rec().id(), 1);
    serve(s, 0, 5000, 5000, 1000);
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
    CHECK_COND(s.rec().phase(0).uj_in > 0);
}

// ---- the progress saves and the cold resume -------------------------------------------------------------------------------

// A version 1 record (an older firmware's file): what Record r encodes, rewritten as the 246-byte format.
std::vector<std::uint8_t> v1_bytes(const Record &r) {
    std::uint8_t b[kRecordBytes];
    encode(r, b);
    std::vector<std::uint8_t> v(b, b + kRecordBytesV1);
    v[2] = 1;
    v[4] &= 0x7F;
    v[16] &= 0x7F;
    v[40] &= 0x7F;
    const std::uint16_t crc = k2::ringlog::crc16(0xFFFF, {v.data(), kRecordBytesV1 - 2});
    v[kRecordBytesV1 - 2] = std::uint8_t(crc);
    v[kRecordBytesV1 - 1] = std::uint8_t(crc >> 8);
    return v;
}

// A version 1 discharge keeps its energy in "in" (the columns went by sign then): it reads as out, the phase's own column.
void test_v1_discharge_reads_out() {
    Record d;
    d.id = 3;
    d.mode = Mode::Discharge;
    d.phases = 1;
    d.ph[0] = PhaseRec{Kind::Discharge, End::Auto, 0, 3170, 30'994'272, 0, 1'538'604, 0};
    const auto b = v1_bytes(d);
    Record r;
    CHECK_COND(decode(b, r));
    const Sums s = sums(r);
    CHECK_EQ(s.uwh_out, 30'994'272);
    CHECK_EQ(s.uah_out, 1'538'604);
    CHECK_EQ(s.uwh_in, 0);
    // a version 2 record is taken as written
    d.ph[0] = PhaseRec{Kind::Discharge, End::Auto, 0, 10, 5, 0, 5, 0};
    std::uint8_t buf[kRecordBytes];
    encode(d, buf);
    CHECK_COND(decode(buf, r));
    CHECK_EQ(sums(r).uwh_in, 5);
}

// While a phase measures, the record goes to flash every kSaveMs (once it holds energy), only when writes are allowed.
void test_service_save_cadence() {
    Vol v;
    Service::Checkpoint ck{};
    Service s;
    s.boot(&v.fs, &ck, false);
    s.start(Mode::Charge, Wiring::SamePort, true);
    std::uint32_t t = serve(s, 0, 30'000, 5000, 1000);
    Record r;
    CHECK_EQ(store::load_live(v.fs, r), true);
    CHECK_EQ(int(r.state), int(RunState::Measuring));
    CHECK_COND(r.ph[0].secs >= 18 && r.ph[0].secs <= 29);
    v.disk.reset_counters();
    int saves = 0;
    for (int i = 0; i < 60; i++) {                           // a minute: six saves, one per kSaveMs
        const auto before = v.disk.progs;
        t = serve(s, t, 1000, 5000, 1000);
        if (v.disk.progs != before) saves++;
    }
    CHECK_EQ(saves, int(60'000 / kSaveMs));
    v.disk.reset_counters();
    t = serve(s, t, 60'000, 5000, 1000, false);              // a charger test owns the flash: nothing written
    CHECK_EQ(v.disk.progs + v.disk.erases, 0u);
    t = serve(s, t, 1000, 5000, 1000);                       // allowed again: the late save at once
    CHECK_COND(v.disk.progs > 0);
    CHECK_EQ(store::load_live(v.fs, r), true);
    CHECK_COND(r.ph[0].secs + 2 >= s.rec().phase(0).ms / 1000u);
    // the run's file stays one inline entry of the /bt pair: the root pair and the /bt pair, no data block, no split
    CHECK_EQ(v.fs.used_blocks(), 4u);
}

// The progress saves go to the live file (store::kLive) only: the run's own file in the store is written at the phase end,
// and the live file goes then. The kept runs are never rewritten while a phase measures.
void test_service_progress_in_the_live_file() {
    Vol v;
    Service::Checkpoint ck{};
    Service s;
    s.boot(&v.fs, &ck, false);
    s.start(Mode::Charge, Wiring::SamePort, true);
    std::uint32_t t = serve(s, 0, 60'000, 5000, 1000);
    Record r;
    CHECK_EQ(store::load(v.fs, 1, r), false);                // no store file while the phase measures
    CHECK_EQ(store::load_live(v.fs, r), true);
    CHECK_EQ(r.id, 1);
    CHECK_EQ(int(r.state), int(RunState::Measuring));
    CHECK_EQ(store::next_id(v.fs), 2);                       // the live run's id is taken
    std::uint16_t ids[4];
    CHECK_EQ(store::list(v.fs, ids, 4), 0);                  // and it is not a kept run yet
    s.rec().finish();
    t = serve(s, t, 1000, 5000, 0);
    CHECK_EQ(store::load(v.fs, 1, r), true);
    CHECK_EQ(int(r.state), int(RunState::Done));
    CHECK_EQ(store::load_live(v.fs, r), false);
    CHECK_EQ(v.fs.exists(store::kLive), false);
    (void)t;
}

// A cut after the phase end's kept file and before the live file went: the stale Measuring live record of the same run must
// not reopen the finished run; the boot drops it.
void test_service_cut_between_done_and_live_drop() {
    Vol v;
    {
        Service::Checkpoint ck{};
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Charge, Wiring::SamePort, true);
        serve(s, 0, 30'000, 5000, 1000);                     // progress in the live file
    }
    Record live;
    CHECK_EQ(store::load_live(v.fs, live), true);
    Record done = done_record(1);
    CHECK_EQ(store::save(v.fs, done), true);                  // the kept file written, the drop cut off
    Service::Checkpoint ck{};
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::Nothing));
    CHECK_EQ(int(s.rec().state()), int(State::Idle));
    CHECK_EQ(v.fs.exists(store::kLive), false);
    CHECK_EQ(store::next_id(v.fs), 2);
}

// A volume down to the journal floor refuses the run's new file and says so (storage_full), never silently; freed room
// lets the retry through.
void test_service_storage_full_at_the_floor() {
    Vol v;
    std::array<std::uint8_t, 4096> blk{};
    blk.fill(0x5A);
    for (int i = 0; v.fs.keeps_floor() && i < 32; i++) {
        char p[16];
        std::snprintf(p, sizeof p, "/fill%d", i);
        CHECK_EQ(int(v.fs.write_file(p, blk)), int(k2::fs::Err::Ok));
    }
    CHECK_EQ(v.fs.keeps_floor(), false);
    Service::Checkpoint ck{};
    Service s;
    s.boot(&v.fs, &ck, false);
    s.start(Mode::Charge, Wiring::SamePort, true);
    std::uint32_t t = serve(s, 0, 30'000, 5000, 1000);
    CHECK_EQ(s.write_failed(), true);
    CHECK_EQ(s.storage_full(), true);
    CHECK_EQ(v.fs.exists(store::kLive), false);
    v.fs.remove("/fill0");
    v.fs.remove("/fill1");
    t = serve(s, t, 11'000, 5000, 1000);                     // the retry after 10 s
    CHECK_EQ(s.write_failed(), false);
    CHECK_EQ(s.storage_full(), false);
    CHECK_EQ(v.fs.exists(store::kLive), true);
    (void)t;
}

// A cold boot mid-phase resumes the same phase from the last save: the totals within kSaveMs of the cut, the direction kept
// (a same-port discharge counts the reverse current), the resume and the known gap stored.
void test_service_cold_resume() {
    Vol v;
    Service::Checkpoint ck{};
    std::uint64_t before = 0;
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Discharge, Wiring::SamePort, true);
        serve(s, 0, 605'000, 5000, -1000);
        before = s.rec().phase(0).uj_out;
    }
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::ResumedFlash));
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
    CHECK_EQ(s.rec().id(), 1);
    CHECK_EQ(s.rec().resumes(), 1);
    CHECK_EQ(s.rec().phase(0).gaps, 1);
    const std::uint64_t got = s.rec().phase(0).uj_out;
    CHECK_COND(got <= before && got + 5ull * (kSaveMs + 1000) * 1000 >= before);   // 5 W: at most a save interval lost
    CHECK_EQ(s.rec().phase(0).uj_in, 0u);
    std::uint32_t t = serve(s, 2500, 60'000, 5000, -1000);   // the first sample 2.5 s after the boot
    CHECK_COND(s.rec().phase(0).uj_out > got + 5ull * 58'000 * 1000);
    CHECK_EQ(s.rec().phase(0).uj_in, 0u);                     // the reverse current is still out of the bank
    s.rec().finish();
    serve(s, t, 1000, 5000, 0);
    Record r;
    CHECK_EQ(store::load(v.fs, 1, r), true);
    CHECK_EQ(int(r.state), int(RunState::Done));
    CHECK_EQ(int(r.ph[0].end), int(End::Manual));
    CHECK_EQ(r.resumes, 1);
    CHECK_EQ(r.gap_s, 2u);
    // a finished run never resumes
    Service c;
    CHECK_EQ(int(c.boot(&v.fs, &ck, false)), int(Service::Boot::Nothing));
    CHECK_EQ(int(c.rec().state()), int(State::Idle));
}

// Cut three times: each boot resumes, the resumes and the gaps add up, the totals only grow.
void test_service_repeated_cold_boots() {
    Vol v;
    Service::Checkpoint ck{};
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Charge, Wiring::Moved, true);
        serve(s, 0, 120'000, 9000, 2000);
    }
    std::uint64_t last = 0;
    for (int i = 1; i <= 3; i++) {
        Service s;
        CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::ResumedFlash));
        CHECK_EQ(s.rec().resumes(), i);
        CHECK_COND(s.rec().phase(0).uj_in > last);
        last = s.rec().phase(0).uj_in;
        serve(s, 1000, 65'000, 9000, 2000);
    }
    Service s;
    s.boot(&v.fs, &ck, false);
    CHECK_EQ(s.rec().resumes(), 4);
    CHECK_EQ(s.rec().phase(0).gaps, 4);
    Record r;
    s.rec().to_record(r);
    CHECK_EQ(r.gap_s, 3u);                                    // 1 s known per resume that sampled
    CHECK_COND(r.ph[0].uwh_in > 9 * 2 * (120 + 3 * 55) * 1000 / 3600);
}

// A warm reset prefers the SRAM checkpoint (a second old at most) over the flash record (up to kSaveMs old).
void test_service_warm_prefers_checkpoint() {
    Vol v;
    Service::Checkpoint ck{};
    std::uint64_t live = 0;
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Charge, Wiring::SamePort, true);
        serve(s, 0, 609'000, 5000, 1000);                     // the last save 9 s ago
        live = s.rec().phase(0).uj_in;
    }
    Record r;
    CHECK_EQ(store::load_live(v.fs, r), true);
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, true)), int(Service::Boot::ResumedRam));
    CHECK_COND(s.rec().phase(0).uj_in + 5'000'000 >= live);   // within the checkpoint's second
    CHECK_COND(s.rec().phase(0).uj_in > std::uint64_t(r.ph[0].uwh_in) * 3600u + 5'000'000);
    CHECK_EQ(s.rec().resumes(), 1);
}

// The end rule restarts at the resume: an armed phase whose current stays off ends end_s after the boot, not at once, and its
// time stops at the boot; a phase whose current never reached the threshold keeps waiting.
void test_service_end_rule_after_resume() {
    Vol v;
    Service::Checkpoint ck{};
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Charge, Wiring::SamePort, true);
        std::uint32_t t = serve(s, 0, 300'000, 5000, 1000);
        serve(s, t, 50'000, 5000, 0);                         // quiet for 50 s, then the cut (the rule wanted 60)
    }
    {
        Service s;
        CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::ResumedFlash));
        std::uint32_t t = serve(s, 1000, 59'000, 5000, 0);
        CHECK_EQ(int(s.rec().state()), int(State::Measuring));   // the 50 s before the cut do not count
        t = serve(s, t, 3000, 5000, 0);
        CHECK_EQ(int(s.rec().state()), int(State::Done));
        CHECK_EQ(int(s.rec().phase(0).end), int(End::Auto));
        serve(s, t, 1000, 5000, 0);
        Record r;
        CHECK_EQ(store::load(v.fs, 1, r), true);
        CHECK_EQ(int(r.state), int(RunState::Done));
    }
    Vol w;
    {
        Service s;
        s.boot(&w.fs, &ck, false);
        s.start(Mode::Charge, Wiring::SamePort, true);
        serve(s, 0, 60'000, 5000, 40);                         // under end_ma all along: never armed
    }
    Service s;
    CHECK_EQ(int(s.boot(&w.fs, &ck, false)), int(Service::Boot::ResumedFlash));
    serve(s, 1000, 300'000, 5000, 0);
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
}

// A warm reset in a quiet stretch: the quiet timer ran on the old boot's clock, so it starts again (not an instant end that
// would also cut the phase's time to the wrapped tail).
void test_service_warm_quiet_restarts() {
    Vol v;
    Service::Checkpoint ck{};
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Charge, Wiring::SamePort, true);
        std::uint32_t t = serve(s, 0, 300'000, 5000, 1000);
        serve(s, t, 50'000, 5000, 0);
    }
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, true)), int(Service::Boot::ResumedRam));
    std::uint32_t t = serve(s, 1000, 59'000, 5000, 0);
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
    serve(s, t, 3000, 5000, 0);
    CHECK_EQ(int(s.rec().state()), int(State::Done));
    CHECK_COND(s.rec().phase(0).ms >= 299'000);
}

// The wear a day of progress saves costs on a volume like the device's: the root holds the settings, the stores'
// directories and /log.txt; /bt holds two kept runs and the running one. The saves land in the /bt pair, never the root
// (superblock) pair, so littlefs relocates that pair every block_cycles erases instead of expanding the superblock: the
// blocks in use stay put, the erases spread. Measured: 72 erases/h, 380 B programmed per save.
struct CountingDisk final : k2::fs::BlockDevice {
    k2test::RamDisk d;
    std::vector<std::uint32_t> per;
    explicit CountingDisk(std::uint32_t n) : d(n), per(n) {}
    int read(std::uint32_t b, std::uint32_t o, void *p, std::uint32_t n) override { return d.read(b, o, p, n); }
    int prog(std::uint32_t b, std::uint32_t o, const void *p, std::uint32_t n) override { return d.prog(b, o, p, n); }
    int erase(std::uint32_t b) override {
        per[b]++;
        return d.erase(b);
    }
};
void test_service_day_of_saves_wear() {
    CountingDisk disk{111};
    k2::fs::Fs fs{disk, 111};
    bool fm = false;
    fs.mount_or_format(fm);
    const std::uint8_t cfg[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    for (const char *p : {"/usb.cfg", "/cable.cfg", "/prefs.cfg"}) fs.write_file(p, {cfg, 8});
    fs.write_file("/rd.rec", cfg);
    fs.write_file("/.legacy", {cfg, 1});
    for (const char *d : {"/lp", "/ps", "/twin", "/tcap", "/emk", "/jr"}) fs.mkdir(d);
    const std::vector<std::uint8_t> log(512, 0x55);
    fs.write_file("/log.txt", log);
    for (std::uint16_t id = 1; id <= 2; id++) store::save(fs, done_record(id));
    const std::uint32_t used = fs.used_blocks();
    Service::Checkpoint ck{};
    Service s;
    s.boot(&fs, &ck, false);
    s.start(Mode::Discharge, Wiring::SamePort, true);
    disk.d.reset_counters();
    std::fill(disk.per.begin(), disk.per.end(), 0u);
    std::uint32_t t = serve(s, 0, 3'600'000, 5000, -2000);
    const std::uint64_t saves = 3'600'000 / kSaveMs, hour_erases = disk.d.erases, hour_hw = disk.d.halfwords;
    t = serve(s, t, 23 * 3'600'000u, 5000, -2000);
    std::uint32_t touched = 0, most = 0;
    for (const std::uint32_t n : disk.per) { touched += n != 0; most = n > most ? n : most; }
    std::printf("battery saves: %llu/h, %llu erases in the first hour, %llu B programmed/save, %.0f ms flash time/h; "
                "24 h: %llu erases over %u blocks (at most %u on one), blocks used %u -> %u\n",
                (unsigned long long)saves, (unsigned long long)hour_erases, (unsigned long long)(hour_hw * 2 / saves),
                0.2 * double(hour_hw) + 35.0 * double(hour_erases), (unsigned long long)disk.d.erases, touched, most, used,
                fs.used_blocks());
    CHECK_COND(hour_erases <= 100);
    CHECK_COND(hour_hw * 2 / saves <= 450);
    CHECK_EQ(fs.used_blocks(), used);       // no superblock expansion, no split
    CHECK_COND(touched >= 4);               // the /bt pair moved at least once
    CHECK_COND(most <= 520);                // no block takes more than one block_cycles round
    CHECK_EQ(disk.per[0] + disk.per[1], 0u);   // the root (superblock) pair is never erased by the saves
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
    (void)t;
}

// What cannot resume falls back to the old rule: a record that does not decode is no run; a version 1 measuring record (no
// direction, no end rule state) is closed Lost.
void test_service_unreadable_progress() {
    Vol v;
    Service::Checkpoint ck{};
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Charge, Wiring::SamePort, true);
        serve(s, 0, 60'000, 5000, 1000);
    }
    std::uint8_t b[kRecordBytes];
    std::size_t n = 0;
    CHECK_EQ(int(v.fs.read_file(store::kLive, b, n)), int(k2::fs::Err::Ok));
    b[30] ^= 0x40;
    CHECK_EQ(int(v.fs.write_file(store::kLive, {b, n})), int(k2::fs::Err::Ok));
    {
        Service s;
        CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::Nothing));
        CHECK_EQ(int(s.rec().state()), int(State::Idle));
    }
    Record old = done_record(2);
    old.state = RunState::Measuring;
    old.ph[0].end = End::Running;
    old.ph[0].uwh_in = old.ph[0].uah_in = 0;
    const auto v1 = v1_bytes(old);
    CHECK_EQ(int(v.fs.write_file(store::path_of(2).data(), v1)), int(k2::fs::Err::Ok));
    {   // a version 1 measuring record with no energy (an older firmware's start write): closed, nothing to go on with
        Service s;
        CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::Lost));
        CHECK_EQ(int(s.rec().state()), int(State::Done));
        CHECK_EQ(int(s.rec().phase(0).end), int(End::Lost));
    }
    // a version 2 record that says measuring while its phase says ended does not resume either
    Record odd = done_record(3);
    odd.state = RunState::Measuring;
    CHECK_EQ(store::save(v.fs, odd), true);
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::Lost));
    CHECK_EQ(int(s.rec().state()), int(State::Done));
    CHECK_EQ(int(s.rec().phase(0).end), int(End::Lost));
}

// Runs an older firmware left in the root (/bt<id>.rec, version 1) move into /bt at boot, one rename each: they list and
// read as before, and a measuring one with energy resumes (its direction from its curve, its end rule armed).
void test_store_migrates_root_runs() {
    Vol v;
    for (std::uint16_t id = 3; id <= 5; id++) {
        const auto b = v1_bytes(done_record(id));
        CHECK_EQ(int(v.fs.write_file(store::old_path_of(id).data(), b)), int(k2::fs::Err::Ok));
    }
    Record live = done_record(6);
    live.mode = Mode::Discharge;
    live.state = RunState::Measuring;
    live.ph[0] = PhaseRec{Kind::Discharge, End::Running, 0, 600, 0, 800'000, 0, 160'000};
    live.points = 2;
    Curve::pack(&live.pts[0], 5000, -1000);
    Curve::pack(&live.pts[3], 5000, -1000);
    CHECK_EQ(int(v.fs.write_file("/bt6.rec", v1_bytes(live))), int(k2::fs::Err::Ok));
    CHECK_COND(std::string(store::old_path_of(6).data()) == "/bt6.rec");
    Service::Checkpoint ck{};
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::ResumedFlash));
    for (std::uint16_t id = 3; id <= 6; id++) CHECK_EQ(v.fs.exists(store::old_path_of(id).data()), false);
    std::uint16_t ids[8];
    CHECK_EQ(store::list(v.fs, ids, 8), 4);
    CHECK_EQ(ids[0], 6);
    CHECK_EQ(ids[3], 3);
    Record r;
    CHECK_EQ(store::load(v.fs, 4, r), true);
    CHECK_EQ(r.ph[0].uwh_in, 4000u);
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
    CHECK_EQ(s.rec().id(), 6);
    CHECK_EQ(s.rec().resumes(), 1);
    std::uint32_t t = serve(s, 1000, 30'000, 5000, -1000);   // same port: the reverse current is out of the bank
    CHECK_COND(s.rec().phase(0).uj_out > 800'000ull * 3600u + 5ull * 25'000 * 1000);
    CHECK_EQ(s.rec().phase(0).uj_in, 0u);
    t = serve(s, t, 62'000, 5000, 0);                          // armed: a bank that stopped ends the phase
    CHECK_EQ(int(s.rec().state()), int(State::Done));
    serve(s, t, 1000, 5000, 0);
    CHECK_EQ(store::list(v.fs, ids, 8), 4);                    // the migration deletes nothing: the next new run prunes
    CHECK_EQ(int(s.start(Mode::Charge, Wiring::SamePort, true)), int(Recorder::Start::Ok));
    t = serve(s, t, 30'000, 5000, 1000);
    CHECK_EQ(store::list(v.fs, ids, 8), 4);                    // run 7 measures in the live file: the prune waits for its end
    CHECK_EQ(store::next_id(v.fs), 8);
    s.rec().finish();
    t = serve(s, t, 1000, 5000, 0);
    CHECK_EQ(store::list(v.fs, ids, 8), store::kKeep);
    CHECK_EQ(ids[0], 7);
}

// A power cut anywhere in the migration leaves every run readable in exactly one place, and the next boot finishes it.
void test_store_migration_power_cut() {
    const auto setup = [](k2::fs::Fs &f) {
        bool fm;
        f.mount_or_format(fm);
        for (std::uint16_t id = 3; id <= 5; id++) f.write_file(store::old_path_of(id).data(), v1_bytes(done_record(id)));
    };
    int total = 0;
    {
        Vol v;
        setup(v.fs);
        v.disk.reset_counters();
        store::migrate(v.fs);
        total = v.disk.ops_done();
    }
    CHECK_COND(total > 3);
    for (int cut = 0; cut <= total; ++cut) {
        k2test::RamDisk d(32);
        {
            k2::fs::Fs f(d, 32);
            setup(f);
            d.cut_after(cut);
            store::migrate(f);
        }
        d.revive();
        k2::fs::Fs g(d, 32);
        CHECK_EQ(int(g.mount()), int(k2::fs::Err::Ok));
        for (std::uint16_t id = 3; id <= 5; id++) {
            const bool old = g.exists(store::old_path_of(id).data()), now = g.exists(store::path_of(id).data());
            CHECK_EQ(old != now, true);
        }
        store::migrate(g);
        std::uint16_t ids[4];
        CHECK_EQ(store::list(g, ids, 4), 3);
        Record r;
        for (std::uint16_t id = 3; id <= 5; id++) CHECK_EQ(store::load(g, id, r), true);
    }
}

// ---- the remote protocol (Cmd::Battery) -----------------------------------------------------------------------------------

struct Rsp {
    std::uint8_t b[64]{};
    std::size_t n = 0;
    std::uint16_t u16(std::size_t i) const { return std::uint16_t(b[i] | b[i + 1] << 8); }
    std::uint32_t u32(std::size_t i) const { return u16(i) | std::uint32_t(u16(i + 2)) << 16; }
};

Rsp call(Service &s, std::initializer_list<std::uint8_t> req, bool monitor = true) {
    const std::vector<std::uint8_t> p(req);
    CHECK_EQ(p.size(), wire::req_len(p[0]));
    Rsp r;
    r.n = wire::handle(s, monitor, p, std::span<std::uint8_t>(r.b, 58));
    return r;
}

void test_wire() {
    Vol v;
    Service::Checkpoint ck{};
    Service s;
    s.boot(&v.fs, &ck, false);
    CHECK_EQ(wire::req_len(9), 0u);
    Rsp r = call(s, {wire::kStatus});
    CHECK_EQ(r.n, wire::kStatusBytes);
    CHECK_EQ(r.b[0], 0);                     // idle
    CHECK_EQ(r.u16(8), 50);                  // end_ma
    CHECK_EQ(r.u16(10), 60);                 // end_s
    CHECK_EQ(r.u16(36), kNoRatio);
    CHECK_EQ(r.b[38], 0);                    // runs stored
    r = call(s, {wire::kStart, 0, 0}, false);
    CHECK_EQ(r.b[4], int(wire::Result::NoMonitor));
    CHECK_EQ(r.b[0], 0);
    r = call(s, {wire::kStart, 3, 0});
    CHECK_EQ(r.b[4], int(wire::Result::BadArg));
    r = call(s, {wire::kConfig, 5, 0, 60, 0, 0});           // 5 mA is under the floor
    CHECK_EQ(r.b[4], int(wire::Result::BadArg));
    r = call(s, {wire::kConfig, 100, 0, 30, 0, 1});
    CHECK_EQ(r.b[4], int(wire::Result::Ok));
    CHECK_EQ(r.u16(8), 100);
    CHECK_EQ(r.u16(10), 30);
    CHECK_EQ(r.b[39], 1);                    // the next run's wiring: moved
    r = call(s, {wire::kEndPhase});
    CHECK_EQ(r.b[4], int(wire::Result::NotNow));
    r = call(s, {wire::kStart, 2, 0});       // round trip, same port
    CHECK_EQ(r.b[4], int(wire::Result::Ok));
    CHECK_EQ(r.b[0], 1);
    CHECK_EQ(r.b[1], 2);
    CHECK_EQ(r.b[2], 0);
    CHECK_EQ(r.b[3], 1);
    CHECK_EQ(r.u16(6), 1);
    CHECK_EQ(r.b[5] & wire::kFlagMonitor, wire::kFlagMonitor);
    CHECK_EQ(call(s, {wire::kStart, 0, 0}).b[4], int(wire::Result::Busy));
    std::uint32_t t = serve(s, 0, 3600'000 + 1000, 5000, 2000);   // 10 Wh in
    r = call(s, {wire::kStatus});
    CHECK_COND(r.u32(20) >= 9'990'000 && r.u32(20) <= 10'000'000);
    CHECK_COND(r.u32(12) >= 3599 && r.u32(12) <= 3601);
    CHECK_EQ(call(s, {wire::kNext}).b[4], int(wire::Result::NotNow));
    r = call(s, {wire::kEndPhase});
    CHECK_EQ(r.b[0], 2);                     // between
    r = call(s, {wire::kNext});
    CHECK_EQ(r.b[0], 1);
    CHECK_EQ(r.b[3], 2);
    t = serve(s, t, 3600'000 + 1000, 5000, -1600);                 // 8 Wh out
    r = call(s, {wire::kStatus});
    CHECK_COND(r.u16(36) >= 795 && r.u16(36) <= 800);              // so far
    CHECK_EQ(r.b[5] & wire::kFlagFinalEff, 0);
    r = call(s, {wire::kFinish});
    CHECK_EQ(r.b[0], 3);
    CHECK_EQ(r.b[5] & wire::kFlagFinalEff, wire::kFlagFinalEff);
    CHECK_EQ(r.b[5] & wire::kFlagUnwritten, wire::kFlagUnwritten);
    serve(s, t, 1000, 5000, 0);
    r = call(s, {wire::kStatus});
    CHECK_EQ(r.b[5] & wire::kFlagUnwritten, 0);
    CHECK_EQ(r.b[38], 1);
    r = call(s, {wire::kList});
    CHECK_EQ(r.b[0], 1);
    CHECK_EQ(r.u16(1), 1);
    // the stored record, chunked: off(2) total(2) n(1) data
    std::uint8_t file[kRecordBytes];
    std::size_t got = 0;
    for (std::uint16_t off = 0;;) {
        r = call(s, {wire::kRead, 1, 0, std::uint8_t(off), std::uint8_t(off >> 8)});
        CHECK_EQ(r.u16(0), off);
        CHECK_EQ(r.u16(2), kRecordBytes);
        const std::size_t n = r.b[4];
        CHECK_EQ(r.n, 5 + n);
        if (n == 0) break;
        std::memcpy(file + got, r.b + 5, n);
        got += n;
        off = std::uint16_t(off + n);
    }
    CHECK_EQ(got, kRecordBytes);
    Record rec;
    CHECK_EQ(decode(std::span<const std::uint8_t>(file, got), rec), true);
    CHECK_EQ(has_efficiency(rec), true);
    // id 0 = the run in RAM (the same run here); an unknown id has no bytes
    r = call(s, {wire::kRead, 0, 0, 0, 0});
    CHECK_EQ(r.u16(2), kRecordBytes);
    CHECK_EQ(std::memcmp(r.b + 5, file, wire::kChunk), 0);
    r = call(s, {wire::kRead, 9, 0, 0, 0});
    CHECK_EQ(r.u16(2), 0);
    CHECK_EQ(r.b[4], 0);
    // continue, args id(2): 0 = the newest; an older id or a measuring run is refused with the reason in the result byte
    CHECK_EQ(call(s, {wire::kContinue, 0, 0}, false).b[4], int(wire::Result::NoMonitor));
    CHECK_EQ(call(s, {wire::kContinue, 2, 0}).b[4], int(wire::Result::NotNewest));
    r = call(s, {wire::kContinue, 1, 0});
    CHECK_EQ(r.b[4], int(wire::Result::Ok));
    CHECK_EQ(r.b[0], 1);                     // measuring its discharge again
    CHECK_EQ(r.b[3], 2);
    CHECK_EQ(call(s, {wire::kContinue, 0, 0}).b[4], int(wire::Result::Busy));
    call(s, {wire::kFinish});
    // K2_DUMP: the record for the Python decoder's test (tests/test_battery_rec.py)
    if (const char *dir = std::getenv("K2_DUMP")) {
        const std::string path = std::string(dir) + "/battery_rec.hex";
        if (FILE *f = std::fopen(path.c_str(), "w")) {
            for (std::size_t i = 0; i < got; i++) std::fprintf(f, "%02x", file[i]);
            std::fputc('\n', f);
            std::fclose(f);
        }
    }
}

// A run with under 1 mWh both ways (0.000 Wh on screen) is not saved: no file, no kept run pruned for it, said once in the
// status; a zero-total file an older firmware left measuring goes too.
void test_service_empty_run_not_saved() {
    Vol v;
    Service::Checkpoint ck{};
    Service s;
    s.boot(&v.fs, &ck, false);
    std::uint32_t t = 0;
    for (int i = 0; i < store::kKeep; i++) {
        s.start(Mode::Discharge, Wiring::SamePort, true);
        t = serve(s, t, 10'000, 5000, -500);
        s.rec().finish();
        t = serve(s, t, 1000, 5000, 0);
    }
    CHECK_EQ(int(s.start(Mode::Charge, Wiring::SamePort, true)), int(Recorder::Start::Ok));
    const std::uint16_t empty_id = s.rec().id();
    t = serve(s, t, 30'000, 5000, 0);                        // nothing flows
    Rsp r = call(s, {wire::kFinish});                        // the finish's own reply says so
    CHECK_EQ(r.b[0], 3);
    CHECK_EQ(r.b[5] & wire::kFlagEmpty, wire::kFlagEmpty);
    CHECK_EQ(r.b[5] & wire::kFlagUnwritten, 0);
    CHECK_EQ(s.discarded(), true);
    t = serve(s, t, 1000, 5000, 0);
    CHECK_EQ(int(s.rec().state()), int(State::Done));
    CHECK_EQ(s.rec().dirty(), false);
    CHECK_EQ(s.discarded(), true);
    CHECK_EQ(s.write_failed(), false);
    r = call(s, {wire::kStatus});
    CHECK_EQ(r.b[5] & wire::kFlagEmpty, wire::kFlagEmpty);
    std::uint16_t ids[8];
    CHECK_EQ(store::list(v.fs, ids, 8), store::kKeep);
    CHECK_EQ(ids[store::kKeep - 1], 1);                      // the oldest kept run is still there
    Record rec;
    CHECK_EQ(store::load(v.fs, empty_id, rec), false);
    // 3.5 J = 972 uWh: still 0.000 Wh, not saved; 4 J = 1111 uWh is
    CHECK_EQ(int(s.start(Mode::Charge, Wiring::SamePort, true)), int(Recorder::Start::Ok));
    CHECK_EQ(s.discarded(), false);
    t = serve(s, t, 8000, 5000, 100);
    s.rec().finish();
    CHECK_EQ(s.discarded(), true);
    t = serve(s, t, 1000, 5000, 0, false);                   // no write allowed: an empty run has nothing to wait for
    CHECK_EQ(store::load(v.fs, s.rec().id(), rec), false);
    s.start(Mode::Charge, Wiring::SamePort, true);
    t = serve(s, t, 9000, 5000, 100);
    s.rec().finish();
    serve(s, t, 1000, 5000, 0);
    CHECK_EQ(s.discarded(), false);
    CHECK_EQ(store::load(v.fs, s.rec().id(), rec), true);
    CHECK_EQ(rec.ph[0].uwh_in, 1111u);
    CHECK_EQ(store::list(v.fs, ids, 8), store::kKeep);
    // an older firmware's zero-total record left measuring: closed at boot, then removed, not kept
    Record old{};
    old.mode = Mode::Charge;
    old.state = RunState::Measuring;
    old.phases = 1;
    old.id = 60;
    CHECK_EQ(int(v.fs.write_file(store::old_path_of(60).data(), v1_bytes(old))), int(k2::fs::Err::Ok));   // the root: migrated
    Service b;
    CHECK_EQ(int(b.boot(&v.fs, &ck, false)), int(Service::Boot::Lost));
    serve(b, 0, 1000, 0, 0);
    CHECK_EQ(b.rec().dirty(), false);
    CHECK_EQ(b.discarded(), true);
    CHECK_EQ(store::load(v.fs, 60, rec), false);
}

// ---- continue: a run that ended early goes on ------------------------------------------------------------------------------

// The end rule closed the charge too soon (the bank paused): reopen keeps its totals and curve, counts a resume and a gap,
// waits for the current again (disarmed) and adds the time the run stood still to the known gap.
void test_continue_after_auto_end() {
    Recorder r;
    CHECK_EQ(r.reopen(), false);                                       // no run
    r.start(Mode::Charge, Wiring::SamePort, Config{}, 3);
    CHECK_EQ(r.reopen(), false);                                       // measuring
    std::uint32_t t = feed(r, 0, 600'000, 5000, 2000, 1000);
    t = feed(r, t, 62'000, 5000, 0, 1000);
    CHECK_EQ(int(r.state()), int(State::Done));
    r.clean();
    const Phase before = r.phase(0);
    const int points = r.curve().n;
    CHECK_EQ(r.reopen(), true);
    CHECK_EQ(int(r.state()), int(State::Measuring));
    CHECK_EQ(r.dirty(), true);                                          // flash must say measuring again
    CHECK_EQ(r.phases(), 1);
    CHECK_EQ(int(r.phase(0).kind), int(Kind::Charge));
    CHECK_EQ(int(r.phase(0).end), int(End::Running));
    CHECK_EQ(r.phase(0).uj_in, before.uj_in);
    CHECK_EQ(r.phase(0).ms, before.ms);
    CHECK_EQ(r.phase(0).gaps, before.gaps + 1);
    CHECK_EQ(r.resumes(), 1);
    CHECK_EQ(r.curve().n, points);
    t += 100'000;                                                       // 100 s later
    t = feed(r, t, 300'000, 5000, 0, 1000);                             // still paused: no end before the flow comes back
    CHECK_EQ(int(r.state()), int(State::Measuring));
    CHECK_EQ(r.gap_s(), 102u);                                          // the 2 s after the end + the 100 s stop
    t = feed(r, t, 60'000, 5000, 2000, 1000);
    CHECK_COND(r.phase(0).uj_in > before.uj_in + 10ull * 59'000 * 1000);
    t = feed(r, t, 62'000, 5000, 0, 1000);                              // the end rule works again
    CHECK_EQ(int(r.state()), int(State::Done));
    CHECK_EQ(int(r.phase(0).end), int(End::Auto));
}

// A user End pressed too early: Continue on the service reopens the run in RAM, its direction kept (same-port discharge).
void test_service_continue_after_user_end() {
    Vol v;
    Service::Checkpoint ck{};
    Service s;
    s.boot(&v.fs, &ck, false);
    s.start(Mode::Discharge, Wiring::SamePort, true);
    std::uint32_t t = serve(s, 0, 120'000, 5000, -1000);
    CHECK_EQ(s.rec().end_phase(), true);
    t = serve(s, t, 1000, 5000, 0);
    Record r;
    CHECK_EQ(store::load(v.fs, 1, r), true);
    CHECK_EQ(int(r.state), int(RunState::Done));
    const std::uint64_t out = s.rec().phase(0).uj_out;
    s.wiring() = Wiring::Moved;                                         // the next run's wiring does not touch this one
    CHECK_EQ(int(s.continue_run(0, false)), int(Service::Cont::NoMonitor));
    CHECK_EQ(int(s.continue_run(0, true)), int(Service::Cont::Ok));
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
    CHECK_EQ(int(s.rec().wiring()), int(Wiring::SamePort));
    CHECK_EQ(int(s.wiring()), int(Wiring::SamePort));
    CHECK_EQ(int(s.continue_run(0, true)), int(Service::Cont::Busy));
    t = serve(s, t, 1000, 5000, -1000);
    CHECK_EQ(store::load(v.fs, 1, r), true);                            // written at once: a cut now resumes it
    CHECK_EQ(int(r.state), int(RunState::Measuring));
    CHECK_EQ(int(r.ph[0].end), int(End::Running));
    t = serve(s, t, 60'000, 5000, -1000);
    CHECK_COND(s.rec().phase(0).uj_out > out + 5ull * 59'000 * 1000);
    CHECK_EQ(s.rec().phase(0).uj_in, 0u);
    (void)t;
}

// A charge an older firmware marked Lost (version 1: no direction stored), continued after a boot: the run comes from flash,
// its direction from the curve (negative current into the bank here), the known gap from the uptime.
void test_service_continue_after_lost() {
    Vol v;
    Service::Checkpoint ck{};
    Record old = done_record(4);
    old.ph[0].end = End::Lost;
    old.ph[0].uwh_in = 5'000'000;
    old.points = 3;
    for (int i = 0; i < 3; i++) Curve::pack(&old.pts[i * 3], 5000, -1000);
    const auto v1 = v1_bytes(old);
    CHECK_EQ(int(v.fs.mkdir(store::kDir)), int(k2::fs::Err::Ok));
    CHECK_EQ(int(v.fs.write_file(store::path_of(4).data(), v1)), int(k2::fs::Err::Ok));
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::Nothing));
    CHECK_EQ(int(s.continue_run(4, true)), int(Service::Cont::Ok));
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
    CHECK_EQ(s.rec().id(), 4);
    CHECK_EQ(int(s.rec().phase(0).end), int(End::Running));
    CHECK_EQ(s.rec().resumes(), 1);
    std::uint32_t t = serve(s, 30'000, 120'000, 5000, -1000);         // the first sample 30 s after the boot
    CHECK_EQ(s.rec().phase(0).uj_in, 5'000'000ull * 3600 + 5ull * 119'000 * 1000);   // the first sample primes
    CHECK_EQ(s.rec().phase(0).uj_out, 0u);
    CHECK_EQ(s.rec().gap_s(), 30u);
    s.rec().finish();
    serve(s, t, 1000, 5000, 0);
    Record r;
    CHECK_EQ(store::load(v.fs, 4, r), true);
    CHECK_EQ(int(r.state), int(RunState::Done));
    CHECK_EQ(int(r.ph[0].end), int(End::Manual));
    CHECK_EQ(r.resumes, 1);
}

// Only the newest run continues, and never while one measures or waits between its phases.
void test_service_continue_refusals() {
    Vol v;
    Service::Checkpoint ck{};
    Service s;
    s.boot(&v.fs, &ck, false);
    CHECK_EQ(int(s.continue_run(0, true)), int(Service::Cont::NoRun));
    for (std::uint16_t id = 1; id <= 2; id++) CHECK_EQ(store::save(v.fs, done_record(id)), true);
    Service b;
    b.boot(&v.fs, &ck, false);
    CHECK_EQ(int(b.continue_run(1, true)), int(Service::Cont::NotNewest));
    CHECK_EQ(int(b.rec().state()), int(State::Idle));                  // a refusal leaves the recorder alone
    CHECK_EQ(int(b.continue_run(9, true)), int(Service::Cont::NotNewest));
    b.start(Mode::RoundTrip, Wiring::SamePort, true);                   // run 3
    std::uint32_t t = serve(b, 0, 120'000, 5000, 1000);
    CHECK_EQ(int(b.continue_run(0, true)), int(Service::Cont::Busy));
    t = serve(b, t, 62'000, 5000, 0);
    CHECK_EQ(int(b.rec().state()), int(State::Between));
    CHECK_EQ(int(b.continue_run(0, true)), int(Service::Cont::Busy));
    b.rec().finish();                                                    // closed with its charge only
    t = serve(b, t, 1000, 5000, 0);
    CHECK_EQ(int(b.continue_run(2, true)), int(Service::Cont::NotNewest));
    CHECK_EQ(int(b.continue_run(3, true)), int(Service::Cont::Ok));     // the charge reopens; its end waits for the discharge
    CHECK_EQ(int(b.rec().phase(0).end), int(End::Running));
    t = serve(b, t, 60'000, 5000, 1000);
    t = serve(b, t, 62'000, 5000, 0);
    CHECK_EQ(int(b.rec().state()), int(State::Between));
}

// A warm reset after an end whose write had not gone out (Boot::Closed): a continue counts the uptime as the gap, not the
// old boot's clock.
void test_service_continue_after_closed_boot() {
    Vol v;
    Service::Checkpoint ck{};
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Charge, Wiring::SamePort, true);
        std::uint32_t t = serve(s, 0, 3600'000, 5000, 1000, false);     // late in the old boot, no write allowed
        s.rec().end_phase();
        s.poll(t, 5000, 0, true, false);
    }
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, true)), int(Service::Boot::Closed));
    CHECK_EQ(int(s.continue_run(0, true)), int(Service::Cont::Ok));
    serve(s, 5000, 3000, 5000, 1000);
    CHECK_EQ(s.rec().gap_s(), 5u);
}

// The thresholds the page shows (the service's) apply to the continued run; a cold boot after a continue resumes it.
void test_service_continue_then_cold_boot() {
    Vol v;
    Service::Checkpoint ck{};
    std::uint64_t in = 0;
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Charge, Wiring::SamePort, true);
        std::uint32_t t = serve(s, 0, 120'000, 5000, 1000);
        t = serve(s, t, 62'000, 5000, 0);
        CHECK_EQ(int(s.rec().state()), int(State::Done));
        s.set_config(Config{.end_ma = 100, .end_s = 600});
        CHECK_EQ(int(s.continue_run(0, true)), int(Service::Cont::Ok));
        CHECK_EQ(s.rec().config().end_s, 600);
        t = serve(s, t, 30'000, 5000, 1000);
        in = s.rec().phase(0).uj_in;
    }
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &ck, false)), int(Service::Boot::ResumedFlash));
    CHECK_EQ(int(s.rec().state()), int(State::Measuring));
    CHECK_EQ(s.rec().resumes(), 2);
    CHECK_EQ(s.rec().config().end_s, 600);
    CHECK_COND(s.rec().phase(0).uj_in + 5ull * (kSaveMs + 1000) * 1000 >= in);
}

// A run the end rule closed stays closed at every boot (the 2026-11-25 run 6 reopened unasked): cold, warm with its own
// checkpoint, and warm with a checkpoint taken before the end (an older firmware's SRAM): only Continue reopens it.
void test_service_done_stays_done_at_boot() {
    Vol v;
    Service::Checkpoint ck{}, stale{};
    {
        Service s;
        s.boot(&v.fs, &ck, false);
        s.start(Mode::Charge, Wiring::SamePort, true);
        std::uint32_t t = serve(s, 0, 300'000, 5000, 1000);
        std::memcpy(static_cast<void *>(&stale), &ck, sizeof ck);   // measuring, written to flash at its last save
        CHECK_COND(stale.rec.active() && !stale.rec.dirty());
        t = serve(s, t, 62'000, 5000, 0);
        CHECK_EQ(int(s.rec().state()), int(State::Done));
        serve(s, t, 1000, 5000, 0);
    }
    Record r;
    CHECK_EQ(store::load(v.fs, 1, r), true);
    CHECK_EQ(int(r.state), int(RunState::Done));
    for (int warm = 0; warm < 2; warm++) {
        Service s;
        CHECK_EQ(int(s.boot(&v.fs, &ck, warm != 0)), int(Service::Boot::Nothing));
        CHECK_EQ(int(s.rec().state()), int(State::Idle));
    }
    Service s;
    CHECK_EQ(int(s.boot(&v.fs, &stale, true)), int(Service::Boot::Nothing));
    CHECK_EQ(int(s.rec().state()), int(State::Idle));
    serve(s, 1000, 30'000, 20'000, 2500);
    CHECK_EQ(store::load(v.fs, 1, r), true);
    CHECK_EQ(int(r.state), int(RunState::Done));
    CHECK_EQ(r.resumes, 0);
}

// The version 1 column fix never touches a version 2 record: a charge whose out column carried more stays as written.
void test_v2_columns_as_written() {
    Record d = done_record(6);
    d.ph[0].uwh_in = 13'144'000;
    d.ph[0].uwh_out = 19'726'000;
    d.ph[0].uah_in = 650'000;
    d.ph[0].uah_out = 997'000;
    std::uint8_t buf[kRecordBytes];
    CHECK_EQ(encode(d, buf), kRecordBytes);
    Record r;
    CHECK_COND(decode(buf, r));
    CHECK_EQ(r.ph[0].uwh_in, 13'144'000u);
    CHECK_EQ(r.ph[0].uwh_out, 19'726'000u);
    CHECK_EQ(r.ph[0].uah_out, 997'000u);
}

}  // namespace

int main() {
    test_service_done_stays_done_at_boot();
    test_v2_columns_as_written();
    test_negative_sign_all_wirings();
    test_negative_sign_round_trips();
    test_integrate_forward_hour();
    test_integrate_reverse();
    test_integrate_zero_crossing();
    test_deadband();
    test_charge_auto_end();
    test_end_rule_needs_flow_first();
    test_discharge_same_port_reverse();
    test_discharge_moved_forward();
    test_gap_not_integrated();
    test_deadband_noise_counts_nothing();
    test_round_trip_same_port();
    test_round_trip_moved_needs_unplug();
    test_round_trip_manual();
    test_curve_decimation();
    test_curve_pack();
    test_record_round_trip();
    test_record_v2_resume_fields();
    test_ratio();
    test_store_list_prune();
    test_service_writes_at_boundaries();
    test_service_keeps_newest();
    test_service_warm_resume();
    test_service_warm_after_end();
    test_service_cold_boot();
    test_service_cold_between_negative();
    test_service_empty_run_not_saved();
    test_service_no_volume();
    test_service_save_cadence();
    test_service_progress_in_the_live_file();
    test_service_storage_full_at_the_floor();
    test_service_cut_between_done_and_live_drop();
    test_service_cold_resume();
    test_service_repeated_cold_boots();
    test_service_warm_prefers_checkpoint();
    test_service_end_rule_after_resume();
    test_service_warm_quiet_restarts();
    test_service_day_of_saves_wear();
    test_store_migrates_root_runs();
    test_store_migration_power_cut();
    test_service_unreadable_progress();
    test_wire();
    test_continue_after_auto_end();
    test_service_continue_after_user_end();
    test_service_continue_after_lost();
    test_service_continue_refusals();
    test_service_continue_then_cold_boot();
    test_service_continue_after_closed_boot();
    test_v1_discharge_reads_out();
    return test_report("test_battery");
}
