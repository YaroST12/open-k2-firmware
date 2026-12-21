// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the device twin's prediction (k2::twin::predict): one case per numbered rule of include/k2/twin/predict.hpp,
// then the real devices (sink PDO lists read by Identify) against the real chargers (Source_Capabilities words read on the
// bench, with and without the 5 A cable identity).
#include <array>
#include <cstdint>
#include <initializer_list>

#include "k2/twin/predict.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::twin;

namespace {

pd::SourceCaps caps_of(std::initializer_list<std::uint32_t> words) {
    pd::SourceCaps c;
    c.valid = true;
    c.spec_rev = 2;
    for (std::uint32_t w : words) c.pdos[c.num_pdos++] = pd::decode_pdo(w);
    return c;
}

Twin twin_of(std::initializer_list<std::uint32_t> sink, const char* name = "T") {
    Twin t;
    for (std::size_t i = 0; name[i] && i < kNameMax; ++i) t.name[i] = name[i];
    for (std::uint32_t w : sink) t.pdos[t.num_pdos++] = w;
    return t;
}

// Words: fixed = V/50 mV << 10 | I/10 mA; PPS APDO = 0xC0 << 24 | maxV/100 mV << 17 | minV/100 mV << 8 | I/50 mA.
constexpr std::uint32_t fx(unsigned mv, unsigned ma) { return (mv / 50u) << 10 | ma / 10u; }
constexpr std::uint32_t pps(unsigned lo_mv, unsigned hi_mv, unsigned ma) {
    return 0xC0000000u | (hi_mv / 100u) << 17 | (lo_mv / 100u) << 8 | ma / 50u;
}
constexpr std::uint32_t kHigherCap = 1u << 28;  // sink PDO 1: needs more than vSafe5V for full function

// Real devices: the sink PDO words Identify read from each of them with the K2 alone on the port.
const Twin kPixel = twin_of({0x3601912C, 0x0002D12C, 0xC0DC323C}, "Pixel");               // 5/9 V 3 A, PPS 5-11 V 3 A, higher capability
const Twin kOp15 = twin_of({0x2601912C, 0x0002D12C, 0x0003C12C, 0xC0DC3264}, "OP15");     // 5/9/12 V 3 A, PPS 5-11 V 5 A
const Twin kLaptop = twin_of({0x3601912C}, "Laptop");                                      // 5 V 3 A, higher capability

// Real chargers: Source_Capabilities words, k2_remote pdos, 2026-11-11. "3A" = the plain cable, "5A" = the 5 A cable identity.
const std::array<std::uint32_t, 7> kC1_3a = {0x0A01912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x0006412C, 0xC8DC323C, 0xC990323C};
const std::array<std::uint32_t, 7> kC1_5a = {0x0A01912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000641F4, 0xC8DC3278, 0xC9903278};
const std::array<std::uint32_t, 6> kAsus = {0x0B01912C, 0x0002D12C, 0x0003C0FA, 0x0004B0C8, 0x00064096, 0xC8DC213C};
const std::array<std::uint32_t, 5> kNovoo3a = {0x0801912C, 0x0002D12C, 0x0004B12C, 0x0006412C, 0xC1A4323C};
const std::array<std::uint32_t, 5> kNovoo5a = {0x0801912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC1A43264};

template <std::size_t N>
pd::SourceCaps caps_arr(const std::array<std::uint32_t, N>& a) {
    pd::SourceCaps c;
    c.valid = true;
    c.spec_rev = 2;
    for (std::uint32_t w : a) c.pdos[c.num_pdos++] = pd::decode_pdo(w);
    return c;
}

void expect(const Outcome& o, Kind kind, unsigned pos, unsigned mv, unsigned ma, Limiter lim, bool mismatch, int line) {
    const bool ok = o.kind == kind && o.pos == pos && o.mv == mv && o.ma == ma && o.limiter == lim && o.mismatch == mismatch;
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("FAIL line %d: kind %d pos %u %u mV %u mA limiter %d mismatch %d; expected kind %d pos %u %u mV %u mA limiter %d mismatch %d\n",
               line, int(o.kind), o.pos, o.mv, o.ma, int(o.limiter), o.mismatch, int(kind), pos, mv, ma, int(lim), mismatch);
    }
}
#define EXPECT(o, kind, pos, mv, ma, lim, mm) expect((o), (kind), (pos), (mv), (ma), (lim), (mm), __LINE__)

}  // namespace

// Rule 1: a fixed source level is usable only where the twin has a fixed sink PDO at the same voltage.
static void test_rule1_fixed_needs_a_sink_pdo_at_that_voltage() {
    const auto src = caps_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 3000)});
    EXPECT(predict(twin_of({fx(5000, 3000), fx(9000, 3000)}), src, {}), Kind::Fixed, 2, 9000, 3000, Limiter::Device, false);
    EXPECT(predict(twin_of({fx(5000, 3000), fx(20000, 3000)}), src, {}), Kind::Fixed, 4, 20000, 3000, Limiter::None, false);
    // 12 V is not offered and 15 V is not asked for: only 5 V is common. The 20 V / 3.00 A top level looks like a cable hold, but no
    // better cable adds the 12 V level the twin runs on: the charger (rule 10, the cable must be able to remove the shortfall)
    EXPECT(predict(twin_of({fx(5000, 3000), fx(12000, 3000)}), src, {}), Kind::FiveV, 1, 5000, 3000, Limiter::Charger, false);
}

// Rule 2: the current is the lesser of what the source offers and what the twin's sink PDO says it needs at that voltage.
static void test_rule2_current_is_the_minimum() {
    const auto src = caps_of({fx(5000, 3000), fx(9000, 2000)});
    const Outcome o = predict(twin_of({fx(5000, 3000), fx(9000, 3000)}), src, {});
    EXPECT(o, Kind::Fixed, 2, 9000, 2000, Limiter::Charger, true);   // 18 W beats 15 W; the source gave 2 A of the 3 A it needs
    CHECK_EQ(o.mw, 18000);
    const auto big = caps_of({fx(5000, 3000), fx(9000, 5000)});
    EXPECT(predict(twin_of({fx(5000, 1000), fx(9000, 1500)}), big, {}), Kind::Fixed, 2, 9000, 1500, Limiter::Device, false);
}

// Rule 3: a PPS source range is usable against a twin's PPS APDO when the ranges overlap; the voltage is the top of the overlap.
static void test_rule3_pps_overlap() {
    const auto src = caps_of({fx(5000, 3000), pps(3300, 21000, 3000)});
    const Twin t = twin_of({fx(5000, 3000), pps(5000, 11000, 3000)});
    Outcome o = predict(t, src, {});
    EXPECT(o, Kind::Pps, 2, 11000, 3000, Limiter::Device, false);   // the source reaches 21 V, the twin takes 11 V
    CHECK_EQ(o.mw, 33000);
    // the source range ends below the twin's: the top of the overlap is the source's top
    o = predict(t, caps_of({fx(5000, 3000), pps(3300, 9000, 3000)}), {});
    EXPECT(o, Kind::Pps, 2, 9000, 3000, Limiter::Charger, false);
    // no overlap at all: the PPS is unusable, the contract falls to 5 V
    o = predict(t, caps_of({fx(5000, 3000), pps(12000, 21000, 3000)}), {});
    EXPECT(o, Kind::FiveV, 1, 5000, 3000, Limiter::Charger, false);
    // a twin without a PPS APDO never gets a PPS contract
    o = predict(twin_of({fx(5000, 3000)}), src, {});
    EXPECT(o, Kind::FiveV, 1, 5000, 3000, Limiter::Device, false);
}

// Rule 4: a PPS level above 5 V beats every fixed level whatever the power; within a kind the highest power wins, then the higher voltage.
static void test_rule4_pps_first_then_power() {
    const Twin t = twin_of({fx(5000, 3000), fx(9000, 3000), pps(5000, 11000, 3000)});
    // 9 V fixed 27 W vs PPS 11 V 3 A 33 W
    EXPECT(predict(t, caps_of({fx(5000, 3000), fx(9000, 3000), pps(3300, 11000, 3000)}), {}), Kind::Pps, 3, 11000, 3000, Limiter::None, false);   // 33 W, the best the charger has
    // A best offer that is no whole watt (9 V 2.22 A = 19.98 W) taken in full: nothing limits it (a rounded-up 20 W said "device")
    EXPECT(predict(twin_of({fx(5000, 3000), fx(9000, 2220)}), caps_of({fx(5000, 3000), fx(9000, 2220)}), {}), Kind::Fixed, 2, 9000, 2220, Limiter::None, false);
    // PPS capped to 9 V by the source: 27 W tie with the 9 V fixed level -> PPS
    EXPECT(predict(t, caps_of({fx(5000, 3000), fx(9000, 3000), pps(3300, 9000, 3000)}), {}), Kind::Pps, 3, 9000, 3000, Limiter::Charger, false);
    // fixed ties inside the fixed kind: 9 V 2 A (18 W) vs 18 V 1 A (18 W): higher voltage
    const Twin f = twin_of({fx(5000, 3000), fx(9000, 2000), fx(18000, 1000)});
    EXPECT(predict(f, caps_of({fx(5000, 3000), fx(9000, 2000), fx(18000, 1000)}), {}), Kind::Fixed, 3, 18000, 1000, Limiter::None, false);
    // a PPS that offers LESS power than a fixed level still wins: 6 V 3 A = 18 W against 9 V 3 A = 27 W
    Outcome o = predict(t, caps_of({fx(5000, 3000), fx(9000, 3000), pps(3300, 6000, 3000)}), {});
    EXPECT(o, Kind::Pps, 3, 6000, 3000, Limiter::Charger, false);
    CHECK_EQ(o.mw, 18000);
    // the OP15 (5/9/12 V 3 A, PPS 5-11 V 5 A) on a charger with fixed up to 12 V and PPS 5-11 V 3 A: PPS, up to 33 W (not 12 V 3 A = 36 W)
    o = predict(kOp15, caps_of({fx(5000, 3000), fx(9000, 3000), fx(12000, 3000), pps(3300, 11000, 3000)}), {});
    EXPECT(o, Kind::Pps, 4, 11000, 3000, Limiter::Charger, true);
    CHECK_EQ(o.mw, 33000);
    // a big fixed level (20 V 5 A, 100 W) does not beat a small PPS the twin can use
    EXPECT(predict(twin_of({fx(5000, 3000), fx(20000, 5000), pps(5000, 11000, 3000)}), caps_of({fx(5000, 3000), fx(20000, 5000), pps(3300, 11000, 3000)}), {}),
           Kind::Pps, 3, 11000, 3000, Limiter::Charger, false);   // 33 W of the 100 W it wants
    // a PPS that tops out at 5 V is no step up: the fixed level above it wins
    EXPECT(predict(twin_of({fx(5000, 3000), fx(9000, 3000), pps(3300, 5000, 3000)}), caps_of({fx(5000, 3000), fx(9000, 3000), pps(3300, 5000, 3000)}), {}),
           Kind::Fixed, 2, 9000, 3000, Limiter::None, false);
    // the PPS the twin cannot use (no overlap) leaves the fixed levels
    EXPECT(predict(t, caps_of({fx(5000, 3000), fx(9000, 3000), pps(12000, 21000, 3000)}), {}), Kind::Fixed, 2, 9000, 3000, Limiter::Charger, false);
}

// Rule 5: nothing above 5 V usable -> the 5 V PDO; Capability Mismatch when the twin's Higher Capability bit says it needs more.
static void test_rule5_five_volts_and_mismatch() {
    const auto five = caps_of({fx(5000, 3000)});
    EXPECT(predict(twin_of({fx(5000, 3000), fx(9000, 3000)}), five, {}), Kind::FiveV, 1, 5000, 3000, Limiter::Charger, false);
    EXPECT(predict(twin_of({fx(5000, 3000) | kHigherCap, fx(9000, 3000)}), five, {}), Kind::FiveV, 1, 5000, 3000, Limiter::Charger, true);
    // a 5 V-only device that is happy at 5 V: no mismatch, and the device is the limit on a bigger charger
    EXPECT(predict(twin_of({fx(5000, 1500)}), caps_of({fx(5000, 3000), fx(9000, 3000)}), {}), Kind::FiveV, 1, 5000, 1500, Limiter::Device, false);
    // the source offers less than the twin needs at 5 V
    EXPECT(predict(twin_of({fx(5000, 3000)}), caps_of({fx(5000, 900)}), {}), Kind::FiveV, 1, 5000, 900, Limiter::Charger, true);
}

// Rule 6: no usable result at all -> Kind::None (no caps, no sink PDOs, a first sink PDO that is not 5 V).
static void test_rule6_none() {
    CHECK_EQ(int(predict(kPixel, pd::SourceCaps{}, {}).kind), int(Kind::None));
    CHECK_EQ(int(predict(Twin{}, caps_of({fx(5000, 3000)}), {}).kind), int(Kind::None));
    CHECK_EQ(int(predict(twin_of({fx(9000, 3000)}), caps_of({fx(5000, 3000), fx(9000, 3000)}), {}).kind), int(Kind::None));
}

// Rule 7: a sniffed Request wins when the new list has the same shape of PDO (fixed: same voltage, PPS: the voltage inside the range).
static void test_rule7_observed_request() {
    Twin t = twin_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), pps(5000, 11000, 3000)});
    // the device took 9 V 2 A out of a 9 V 3 A offer although 15 V was there: it asked LESS than it was offered, that is its need
    t.rdo = 2u << 28 | (2000u / 10) << 10 | 2000u / 10;
    t.rdo_pdo = fx(9000, 3000);
    const auto src = caps_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), pps(3300, 11000, 3000)});
    Outcome o = predict(t, src, {});
    EXPECT(o, Kind::Fixed, 2, 9000, 2000, Limiter::Device, false);   // the policy alone would say 15 V 3 A
    CHECK_EQ(o.observed, 1);
    CHECK_EQ(o.want_mw, o.mw);                                        // what the device asked for is what it wants
    // another charger that lacks 9 V: the observation does not apply, the policy picks and says so
    o = predict(t, caps_of({fx(5000, 3000), fx(15000, 3000)}), {});
    EXPECT(o, Kind::Fixed, 2, 15000, 3000, Limiter::None, false);
    CHECK_EQ(o.observed, 0);
    // a source that offers less than it asked: capped, flagged
    o = predict(t, caps_of({fx(5000, 3000), fx(9000, 1000)}), {});
    EXPECT(o, Kind::Fixed, 2, 9000, 1000, Limiter::Charger, true);
    CHECK_EQ(o.observed, 1);
    // PPS observed at 8.6 V 3 A out of a 3 A offer: saturated, so the sink PDO current (3 A) is the need
    Twin p = twin_of({fx(5000, 3000), pps(5000, 11000, 3000)});
    p.rdo = 2u << 28 | (8600u / 20) << 9 | 3000u / 50;
    p.rdo_pdo = pps(3300, 11000, 3000);
    o = predict(p, caps_of({fx(5000, 3000), pps(3300, 21000, 3000)}), {});
    EXPECT(o, Kind::Pps, 2, 8600, 3000, Limiter::Device, false);
    CHECK_EQ(o.observed, 1);
    // PPS observed voltage outside the new charger's range: no match, the policy takes the top of the overlap
    o = predict(p, caps_of({fx(5000, 3000), pps(9000, 21000, 3000)}), {});
    CHECK_EQ(o.observed, 0);
    EXPECT(o, Kind::Pps, 2, 11000, 3000, Limiter::Device, false);
    // a twin made from a sniffed Request alone (no Sink_Capabilities were ever read) predicts from that Request only:
    // a charger with the same shape of PDO answers, any other gets Kind::None (rule 6: there is no sink PDO 1 to judge by)
    Twin r;
    r.rdo = 2u << 28 | (2000u / 10) << 10 | 2000u / 10;
    r.rdo_pdo = fx(9000, 3000);
    o = predict(r, caps_of({fx(5000, 3000), fx(9000, 3000), fx(20000, 3000)}), {});
    EXPECT(o, Kind::Fixed, 2, 9000, 2000, Limiter::Device, false);
    CHECK_EQ(o.observed, 1);
    CHECK_EQ(o.want_mw, o.mw);
    o = predict(r, caps_of({fx(5000, 3000), fx(20000, 3000)}), {});
    CHECK_EQ(int(o.kind), int(Kind::None));
    o = predict(r, caps_of({fx(5000, 3000), fx(9000, 1000)}), {});   // the charger gives less than it asked
    EXPECT(o, Kind::Fixed, 2, 9000, 1000, Limiter::Charger, true);
}

// Rule 8: never above what the charger advertises, and never above the limits of a cable that is known (Facts::cable_*, 0 = unknown).
static void test_rule8_advertised_and_cable_limits() {
    const Twin t = twin_of({fx(5000, 3000), fx(9000, 3000), fx(20000, 3000), pps(5000, 21000, 3000)});
    const auto src = caps_of({fx(5000, 3000), fx(9000, 3000), fx(20000, 3000), pps(3300, 21000, 3000)});
    Facts f;
    f.cable_ma = 2000;   // a cable that carries 2 A: every level is clipped to it, the PPS 21 V x 2 A = 42 W still wins
    EXPECT(predict(t, src, f), Kind::Pps, 4, 21000, 2000, Limiter::Cable, true);
    f.cable_ma = 0;
    f.cable_mv = 12000;  // a cable rated for 12 V: the 20 V level and the top of the PPS range are out
    EXPECT(predict(t, src, f), Kind::Pps, 4, 12000, 3000, Limiter::Cable, false);
    f.cable_mv = 5000;
    EXPECT(predict(t, src, f), Kind::FiveV, 1, 5000, 3000, Limiter::Cable, false);
    // property: over every real device x charger pair the contract is inside the advertised PDO
    for (const Twin* d : {&kPixel, &kOp15, &kLaptop}) {
        for (const pd::SourceCaps& c : {caps_arr(kC1_3a), caps_arr(kC1_5a), caps_arr(kAsus), caps_arr(kNovoo3a), caps_arr(kNovoo5a)}) {
            const Outcome r = predict(*d, c, {});
            CHECK_COND(r.pos >= 1 && r.pos <= c.num_pdos);
            const pd::Pdo& p = c.pdos[r.pos - 1];
            CHECK_COND(r.ma <= p.max_ma);
            CHECK_COND(r.mv <= p.max_mv && r.mv >= p.min_mv);
            CHECK_EQ(r.mw, std::uint32_t(r.mv) * r.ma / 1000);
        }
    }
}

// Rule 9: the limiter. Satisfied twin: the charger offered more (Device) or nothing more (None). Short twin: the cable when the offer
// is held by it (rd_intent's cable_limited, from the source's claim or its no-claim signature), else the charger.
static void test_rule9_limiter() {
    const Twin laptop = twin_of({fx(5000, 3000), fx(20000, 4800)}, "MacBook");
    const auto src3 = caps_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 3000)});
    Facts claim100;
    claim100.claim_w = 100;
    Outcome o = predict(laptop, src3, claim100);
    EXPECT(o, Kind::Fixed, 4, 20000, 3000, Limiter::Cable, true);
    CHECK_EQ(o.mw, 60000);
    CHECK_EQ(o.want_mw, 96000);
    // no claim: the 20 V / 3.00 A signature says the cable
    EXPECT(predict(laptop, src3, {}), Kind::Fixed, 4, 20000, 3000, Limiter::Cable, true);
    // a plain 60 W charger that claims 60 W: nothing held down, the charger is the limit
    Facts claim60;
    claim60.claim_w = 60;
    EXPECT(predict(laptop, src3, claim60), Kind::Fixed, 4, 20000, 3000, Limiter::Charger, true);
    // a 30 W charger: the charger
    EXPECT(predict(laptop, caps_of({fx(5000, 3000), fx(9000, 3000), fx(20000, 1500)}), {}), Kind::Fixed, 3, 20000, 1500, Limiter::Charger, true);
    // exactly what the device wants and the charger offers no more: full
    EXPECT(predict(laptop, caps_of({fx(5000, 3000), fx(20000, 4800)}), {}), Kind::Fixed, 2, 20000, 4800, Limiter::None, false);
    // more on offer than the device takes: the device is the limit
    EXPECT(predict(laptop, caps_of({fx(5000, 3000), fx(20000, 5000)}), {}), Kind::Fixed, 2, 20000, 4800, Limiter::Device, false);
}

// Rule 11: the kind the device last chose while both were offered (Twin::pref, set by a sniff) replaces rule 4's default on any charger.
static void test_rule11_kind_preference() {
    const auto src = caps_of({fx(5000, 3000), fx(9000, 3000), fx(12000, 3000), pps(3300, 11000, 3000)});
    Twin t = kOp15;
    CHECK_EQ(int(t.pref), int(KindPref::None));
    EXPECT(predict(t, src, {}), Kind::Pps, 4, 11000, 3000, Limiter::Charger, true);   // no preference: rule 4
    t.pref = KindPref::Pps;
    EXPECT(predict(t, src, {}), Kind::Pps, 4, 11000, 3000, Limiter::Charger, true);
    t.pref = KindPref::Fixed;                                                          // it took fixed 12 V with PPS on offer
    Outcome o = predict(t, src, {});
    EXPECT(o, Kind::Fixed, 3, 12000, 3000, Limiter::Charger, false);
    CHECK_EQ(o.mw, 36000);
    CHECK_EQ(o.observed, 0);
    // on a charger of another shape: the preference still applies (the best fixed level there)
    EXPECT(predict(t, caps_of({fx(5000, 3000), fx(9000, 2000), pps(3300, 21000, 5000)}), {}), Kind::Fixed, 2, 9000, 2000, Limiter::Charger, true);
    // no usable fixed level above 5 V: the PPS is what it gets
    EXPECT(predict(t, caps_of({fx(5000, 3000), fx(20000, 3000), pps(3300, 11000, 3000)}), {}), Kind::Pps, 3, 11000, 3000, Limiter::Cable, true);   // 20 V 3 A: the cable signature
    // a charger with no PPS: fixed either way
    EXPECT(predict(t, caps_of({fx(5000, 3000), fx(9000, 3000)}), {}), Kind::Fixed, 2, 9000, 3000, Limiter::Charger, false);
    // a preference for PPS when the charger has none: the fixed levels
    t.pref = KindPref::Pps;
    EXPECT(predict(t, caps_of({fx(5000, 3000), fx(9000, 3000)}), {}), Kind::Fixed, 2, 9000, 3000, Limiter::Charger, false);
    // rule 7 wins: an exact-shape Request applies whatever the preference says
    t.pref = KindPref::Fixed;
    t.rdo = 2u << 28 | (8600u / 20) << 9 | 3000u / 50;
    t.rdo_pdo = pps(3300, 11000, 3000);
    o = predict(t, src, {});
    EXPECT(o, Kind::Pps, 4, 8600, 3000, Limiter::Charger, true);   // it asked 3 A from a 3 A offer: the OP15 needs 5
    CHECK_EQ(o.observed, 1);
}

// The twin's wish: the best power any of its sink PDOs says it can take.
// Rule 1b: a Variable sink PDO is a voltage range the device runs on; a Battery sink PDO the same range at a power. A fixed source
// level inside the range is usable (current min(source, twin), the Battery's current = its power / the level's voltage), and both
// count toward what the device wants. (The Lenovo 15W laptop: 5 V 3 A fixed, Variable 5-20 V 3.25 A, took 20 V 3 A on the wire.)
constexpr std::uint32_t var(unsigned lo_mv, unsigned hi_mv, unsigned ma) { return 0x80000000u | (hi_mv / 50u) << 20 | (lo_mv / 50u) << 10 | ma / 10u; }
constexpr std::uint32_t bat(unsigned lo_mv, unsigned hi_mv, unsigned mw) { return 0x40000000u | (hi_mv / 50u) << 20 | (lo_mv / 50u) << 10 | mw / 250u; }

static Twin lenovo15(bool with_request) {
    Twin t = twin_of({0x3601912C, 0x99019145}, "Lenovo 15W");   // 5 V 3 A fixed, Variable 5-20 V 3.25 A
    if (with_request) {
        t.rdo = 0x5384B12C;       // PDO 5, op 3 A, max 3 A
        t.rdo_pdo = 0x0006412C;   // 20 V 3 A fixed
    }
    return t;
}

static void test_rule1b_variable_and_battery_sink_pdos() {
    // the exact word decodes as a Variable PDO, 5-20 V, 3.25 A
    const pd::Pdo v = pd::decode_pdo(0x99019145);
    CHECK_EQ(int(v.type), int(pd::PdoType::Variable));
    CHECK_EQ(v.min_mv, 5000);
    CHECK_EQ(v.max_mv, 20000);
    CHECK_EQ(v.max_ma, 3250);
    CHECK_EQ(want_mw(lenovo15(false)), 65000);                   // not the 5 V level's 15 W
    CHECK_EQ(want_mw(lenovo15(true)), 65000);
    // a 20 V 3 A charger: 60 W of the 65 W it wants, short of its need (3 A against 3.25 A). The limiter says Cable: a 20 V 3.00 A
    // list with no power claim is the signature of an offer held down by a cable (rule 10), and the K2 cannot tell it from a 60 W brick.
    const auto c20 = caps_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 3000)});
    Outcome o = predict(lenovo15(false), c20, {});
    EXPECT(o, Kind::Fixed, 4, 20000, 3000, Limiter::Cable, true);
    CHECK_EQ(o.mw, 60000);
    CHECK_EQ(o.want_mw, 65000);
    CHECK_EQ(o.observed, 0);
    o = predict(lenovo15(true), c20, {});                         // the sniffed Request points the same way
    EXPECT(o, Kind::Fixed, 4, 20000, 3000, Limiter::Cable, true);
    CHECK_EQ(o.mw, 60000);
    CHECK_EQ(o.want_mw, 65000);
    CHECK_EQ(o.observed, 1);
    // the Apple list (5 V 3 A, 9 V 3 A, 15 V 2 A, 20 V 1.5 A): 15 V and 20 V both give 30 W; the higher voltage wins the tie (rule 4:
    // less current in the cable), with or without the sniffed Request
    const auto apple = caps_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 2000), fx(20000, 1500)});
    o = predict(lenovo15(false), apple, {});
    EXPECT(o, Kind::Fixed, 4, 20000, 1500, Limiter::Charger, true);
    CHECK_EQ(o.mw, 30000);
    CHECK_EQ(o.want_mw, 65000);
    o = predict(lenovo15(true), apple, {});
    EXPECT(o, Kind::Fixed, 4, 20000, 1500, Limiter::Charger, true);
    CHECK_EQ(o.observed, 1);
    // a level outside the range is not usable: 12 V sink range, 15 V and 20 V on offer
    const Twin narrow = twin_of({fx(5000, 3000), var(5000, 12000, 3000)});
    o = predict(narrow, caps_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 2000)}), {});
    EXPECT(o, Kind::Fixed, 2, 9000, 3000, Limiter::Charger, false);   // 27 W of the 36 W its 12 V level would take
    CHECK_EQ(want_mw(narrow), 36000);
    // a Variable range is no PPS APDO: a PPS source level gives it nothing
    o = predict(lenovo15(false), caps_of({fx(5000, 3000), fx(20000, 3000), pps(3300, 11000, 3000)}), {});
    CHECK_EQ(int(o.kind), int(Kind::Fixed));
    // a Battery sink PDO: 5-21 V at 60 W -> 3 A at 20 V, 4 A at 15 V; the charger's lower current caps it
    const Twin batt = twin_of({fx(5000, 3000), bat(5000, 21000, 60000)}, "Batt");
    CHECK_EQ(want_mw(batt), 60000);
    o = predict(batt, c20, {});
    EXPECT(o, Kind::Fixed, 4, 20000, 3000, Limiter::None, false);
    CHECK_EQ(o.mw, 60000);
    o = predict(batt, caps_of({fx(5000, 3000), fx(20000, 2000)}), {});
    EXPECT(o, Kind::Fixed, 2, 20000, 2000, Limiter::Charger, true);
    // a cable that cannot carry 20 V clips the range candidate like a fixed one
    Facts f;
    f.cable_mv = 15000;
    o = predict(lenovo15(false), c20, f);
    EXPECT(o, Kind::Fixed, 3, 15000, 3000, Limiter::Cable, true);
}

static void test_request_counts_toward_want() {
    // a device that takes more than its sink PDOs list: the Request is what it wants
    Twin t = twin_of({fx(5000, 1500)}, "Odd");
    t.rdo_pdo = fx(20000, 3000);
    t.rdo = 5u << 28 | (3000u / 10) << 10 | 3000u / 10;
    CHECK_EQ(want_mw(t), 60000);
    // a twin made from a Request alone has no PDO power: want stays 0 (the outcome carries what it asked)
    Twin r;
    r.rdo = t.rdo;
    r.rdo_pdo = t.rdo_pdo;
    CHECK_EQ(want_mw(r), 0);
}

static void test_want_mw() {
    CHECK_EQ(want_mw(kPixel), 33000);
    CHECK_EQ(want_mw(kOp15), 55000);
    CHECK_EQ(want_mw(kLaptop), 15000);
    CHECK_EQ(want_mw(Twin{}), 0);
}

// The grade of a prediction: power it gets against the power it wants. Full at 100 % and over, Partial from 60 %, else Poor;
// no contract is Poor; every other kind, 5 V only included, is graded by the ratio alone.
static void test_grade() {
    Outcome o;
    o.kind = Kind::Fixed;
    o.mw = 33000;
    CHECK_EQ(int(grade(o, 33000)), int(Grade::Full));     // exactly 100 %
    o.mw = 36000;
    CHECK_EQ(int(grade(o, 33000)), int(Grade::Full));     // more than it wants
    o.mw = 19800;
    CHECK_EQ(int(grade(o, 33000)), int(Grade::Partial));  // exactly 60 %
    o.mw = 32999;
    CHECK_EQ(int(grade(o, 33000)), int(Grade::Partial));  // just under 100 %
    o.mw = 599;
    CHECK_EQ(int(grade(o, 1000)), int(Grade::Poor));      // 59.9 %
    o.mw = 600;
    CHECK_EQ(int(grade(o, 1000)), int(Grade::Partial));   // 60.0 %
    o.mw = 0;
    CHECK_EQ(int(grade(o, 33000)), int(Grade::Poor));
    o.mw = 15000;
    CHECK_EQ(int(grade(o, 0)), int(Grade::Full));         // it wants nothing: nothing is missing
    o.kind = Kind::FiveV;
    o.mw = 15000;
    CHECK_EQ(int(grade(o, 15000)), int(Grade::Full));     // 5 V only is graded by ratio: a 15 W device getting 15 W is Full
    o.mw = 15000;
    CHECK_EQ(int(grade(o, 55000)), int(Grade::Poor));     // a 55 W device held at 5 V (27 %)
    o.mw = 33000;
    CHECK_EQ(int(grade(o, 55000)), int(Grade::Partial));  // 60 %: by ratio, whatever the kind
    o.kind = Kind::None;
    o.mw = 33000;
    CHECK_EQ(int(grade(o, 33000)), int(Grade::Poor));     // no contract
    // The real pairs: the 5 A cable identity lifts the OP15 from 36 W (65 %, Partial) to its 55 W
    CHECK_EQ(int(grade(predict(kOp15, caps_arr(kC1_3a), {}), want_mw(kOp15))), int(Grade::Partial));
    CHECK_EQ(int(grade(predict(kOp15, caps_arr(kC1_5a), {}), want_mw(kOp15))), int(Grade::Full));
    CHECK_EQ(int(grade(predict(kLaptop, caps_arr(kC1_3a), {}), want_mw(kLaptop))), int(Grade::Full));   // 5 V 3 A is its 15 W
}

// The Request the live proof sends: the position and the voltage and current this prediction chose.
static void test_to_choice() {
    const Outcome o = predict(kOp15, caps_arr(kC1_5a), {});
    const pd::Choice c = to_choice(o);
    CHECK_EQ(c.pos, 6);
    CHECK_EQ(c.mv, 11000);
    CHECK_EQ(c.ma, 5000);
    CHECK_EQ(int(c.hunt), 0);
    CHECK_EQ(to_choice(Outcome{}).pos, 0);
    // a PPS prediction up to 33 W: the proof asks the PPS position at the top of the overlap (11 V, in range of the PPS APDO), not 12 V fixed
    const Outcome p = predict(kOp15, caps_arr(kC1_3a), {});
    const pd::Choice pc = to_choice(p);
    CHECK_EQ(pc.pos, 6);
    CHECK_EQ(pc.mv, 11000);
    CHECK_EQ(pc.ma, 3000);
}

// The real data: Pixel / OP15 / Laptop x the five bench chargers. The values are worked out by hand from the PDO words.
static void test_real_matrix() {
    const auto c1_3 = caps_arr(kC1_3a), c1_5 = caps_arr(kC1_5a), asus = caps_arr(kAsus), n3 = caps_arr(kNovoo3a), n5 = caps_arr(kNovoo5a);
    // Pixel: PPS 11 V 3 A = 33 W everywhere a PPS reaches 11 V; the charger's own 30 W brick has nothing above 33 W to give
    EXPECT(predict(kPixel, c1_3, {}), Kind::Pps, 6, 11000, 3000, Limiter::Device, false);
    EXPECT(predict(kPixel, c1_5, {}), Kind::Pps, 6, 11000, 3000, Limiter::Device, false);
    EXPECT(predict(kPixel, asus, {}), Kind::Pps, 6, 11000, 3000, Limiter::None, false);
    EXPECT(predict(kPixel, n3, {}), Kind::Pps, 5, 11000, 3000, Limiter::Device, false);
    EXPECT(predict(kPixel, n5, {}), Kind::Pps, 5, 11000, 3000, Limiter::Device, false);
    // OP15: 55 W needs the PPS at 5 A; the 3 A cable holds C1 and NOVOO at 33 W, the 5 A identity lifts both
    EXPECT(predict(kOp15, c1_3, {}), Kind::Pps, 6, 11000, 3000, Limiter::Cable, true);   // PPS up to 33 W, not the 12 V 36 W level (rule 4)
    EXPECT(predict(kOp15, c1_5, {}), Kind::Pps, 6, 11000, 5000, Limiter::Device, false);
    EXPECT(predict(kOp15, asus, {}), Kind::Pps, 6, 11000, 3000, Limiter::Charger, true);
    EXPECT(predict(kOp15, n3, {}), Kind::Pps, 5, 11000, 3000, Limiter::Cable, true);
    EXPECT(predict(kOp15, n5, {}), Kind::Pps, 5, 11000, 5000, Limiter::Device, false);
    // Laptop: its one sink PDO is 5 V 3 A with the Higher Capability bit: 5 V with Capability Mismatch on every charger
    for (const pd::SourceCaps* c : {&c1_3, &c1_5, &asus, &n3, &n5}) EXPECT(predict(kLaptop, *c, {}), Kind::FiveV, 1, 5000, 3000, Limiter::Device, true);
}

// SPR AVS APDO (PD 3.2): 11:0b11 10 type, 15 V current in 19:10 and 20 V current in 9:0, 10 mA units. EPR AVS APDO: 0xD type,
// max V 25:17 and min V 15:8 in 100 mV, PDP in W.
constexpr std::uint32_t savs(unsigned ma15, unsigned ma20) { return 0xE0000000u | (ma15 / 10u) << 10 | ma20 / 10u; }
constexpr std::uint32_t eavs(unsigned lo_mv, unsigned hi_mv, unsigned pdp_w) { return 0xD0000000u | (hi_mv / 100u) << 17 | (lo_mv / 100u) << 8 | pdp_w; }
constexpr std::uint32_t avs_rdo(unsigned pos, unsigned mv, unsigned ma) { return pos << 28 | (mv / 25u) << 9 | ma / 50u; }

pd::SourceCaps epr_caps_of(std::initializer_list<std::uint32_t> words) {   // an EPR list: positions 1..7 SPR (zero padded), then 8..
    pd::SourceCaps c = caps_of(words);
    c.epr = true;
    return c;
}

#define EXPECT_K(o, kind, pos, mv, ma) do { const Outcome o_ = (o); expect(o_, (kind), (pos), (mv), (ma), o_.limiter, o_.mismatch, __LINE__); } while (0)

// Rule 3b: AVS against AVS of the same class, the top of the overlap, the current of the APDO's field at that voltage.
static void test_rule3b_avs_overlap() {
    const Twin t = twin_of({fx(5000, 3000), savs(2000, 2250)});   // 9-15 V 2 A, 15-20 V 2.25 A
    pd::SourceCaps src = caps_of({fx(5000, 3000), fx(9000, 3000), savs(3000, 5000)});
    EXPECT_K(predict(t, src, {}), Kind::Avs, 3, 20000, 2250);   // 45 W: its own need, the charger lists 100 W
    src = caps_of({fx(5000, 3000), savs(3000, 0)});   // a 15 V APDO: the 15 V field, the top of the overlap is 15 V
    EXPECT_K(predict(t, src, {}), Kind::Avs, 2, 15000, 2000);
    Facts f;
    f.cable_ma = 1500;
    src = caps_of({fx(5000, 3000), savs(3000, 5000)});
    EXPECT_K(predict(t, src, f), Kind::Avs, 2, 20000, 1500);
    // no AVS word in the twin, or an AVS APDO of the other class: no AVS result
    EXPECT_K(predict(twin_of({fx(5000, 3000), fx(9000, 3000)}), caps_of({fx(5000, 3000), savs(3000, 5000)}), {}), Kind::FiveV, 1, 5000, 3000);
    Twin te = twin_of({fx(5000, 3000)});
    te.num_epr = 1;
    te.epr[0] = eavs(15000, 36000, 140);
    EXPECT_K(predict(te, caps_of({fx(5000, 3000), savs(3000, 5000)}), {}), Kind::FiveV, 1, 5000, 3000);
    // to_choice carries the AVS voltage
    const Outcome o = predict(t, caps_of({fx(5000, 3000), savs(3000, 5000)}), {});
    const pd::Choice c = to_choice(o);
    CHECK_EQ(int(c.pos), 2);
    CHECK_EQ(int(c.mv), 20000);
    CHECK_EQ(int(c.ma), 2250);
}

// Rule 4 and 11: PPS, SPR AVS and fixed.
static void test_rule4_avs_group_and_pref() {
    Twin t = twin_of({fx(5000, 3000), fx(9000, 3000), pps(5000, 11000, 5000), savs(2000, 2250)});
    const auto src = caps_of({fx(5000, 3000), fx(9000, 3000), pps(3300, 11000, 5000), savs(3000, 2250)});
    // PPS 11 V x 5 A = 55 W against AVS 20 V x 2.25 A = 45 W: one group, power decides
    EXPECT_K(predict(t, src, {}), Kind::Pps, 3, 11000, 5000);
    CHECK_EQ(int(predict(t, src, {}).mw), 55000);
    t.pref = KindPref::Avs;   // a twin seen taking AVS ranks it above PPS and fixed
    EXPECT_K(predict(t, src, {}), Kind::Avs, 4, 20000, 2250);
    t.pref = KindPref::Pps;
    EXPECT_K(predict(t, src, {}), Kind::Pps, 3, 11000, 5000);
    t.pref = KindPref::Fixed;   // fixed above 5 V first, even against 45 W of AVS
    EXPECT_K(predict(t, src, {}), Kind::Fixed, 2, 9000, 3000);
    // a pref Avs with no AVS level on offer falls back to the other kinds
    t.pref = KindPref::Avs;
    EXPECT_K(predict(t, caps_of({fx(5000, 3000), fx(9000, 3000)}), {}), Kind::Fixed, 2, 9000, 3000);
    CHECK_EQ(int(want_mw(t)), 55000);   // the PPS word's 55 W (the AVS word is 45 W)
    // equal power: the higher voltage wins, AVS (20 V) over PPS (11 V)
    const Twin eq = twin_of({fx(5000, 3000), pps(5000, 11000, 3000), savs(1650, 1650)});
    EXPECT_K(predict(eq, caps_of({fx(5000, 3000), pps(3300, 11000, 3000), savs(1650, 1650)}), {}), Kind::Avs, 3, 20000, 1650);
}

// Rules 3 and 3c: EPR levels need the charger's EPR list, the twin's EPR words and a cable known to carry them.
static void test_rule3c_epr() {
    Twin t = twin_of({fx(5000, 3000), fx(20000, 5000)});
    t.num_epr = 2;
    t.epr[0] = fx(28000, 5000);
    t.epr[1] = eavs(15000, 36000, 140);
    const auto spr = caps_of({fx(5000, 3000), fx(20000, 5000)});
    auto eprl = epr_caps_of({fx(5000, 3000), fx(20000, 5000), 0, 0, 0, 0, 0, fx(28000, 5000), eavs(15000, 48000, 240)});
    Facts f;
    f.cable_ma = 5000;
    f.cable_mv = 50000;
    // the programmable EPR AVS level (140 W class: 36 V x 3.88 A) outranks the fixed ones (rule 4), from the informational list
    Outcome o = predict(t, spr, f, &eprl);
    CHECK_EQ(int(o.kind), int(Kind::EprAvs));
    CHECK_EQ(int(o.pos), 9);
    CHECK_EQ(int(o.mv), 36000);
    CHECK_EQ(int(o.ma), 3888);
    CHECK_EQ(int(to_choice(o).pos), 9);
    CHECK_EQ(int(to_choice(o).mv), 36000);
    // the live list itself is the EPR one: the same answer without the pointer
    CHECK_EQ(int(predict(t, eprl, f).kind), int(Kind::EprAvs));
    // a pref Fixed: the 28 V 5 A level
    t.pref = KindPref::Fixed;
    o = predict(t, spr, f, &eprl);
    EXPECT_K(o, Kind::EprFixed, 8, 28000, 5000);
    CHECK_EQ(int(o.mw), 140000);
    t.pref = KindPref::None;
    // no EPR list read: 20 V fixed. A list not heard whole: its levels are not offered either
    EXPECT_K(predict(t, spr, f), Kind::Fixed, 2, 20000, 5000);
    // a cable of unknown capability never gets EPR; one at 20 V refuses it
    Facts unknown;
    EXPECT_K(predict(t, spr, unknown, &eprl), Kind::Fixed, 2, 20000, 5000);
    Facts c20;
    c20.cable_ma = 5000;
    c20.cable_mv = 20000;
    EXPECT_K(predict(t, spr, c20, &eprl), Kind::Fixed, 2, 20000, 5000);   // a cable at 20 V is no EPR cable: no AVS at 20 V either
    // a 3 A EPR cable clips the current of a level, not the voltage
    Facts c3 = f;
    c3.cable_ma = 3000;
    o = predict(t, spr, c3, &eprl);
    CHECK_EQ(int(o.kind), int(Kind::EprAvs));
    CHECK_EQ(int(o.ma), 3000);
    CHECK_EQ(int(o.limiter), int(Limiter::Cable));
    // the twin without EPR words (a phone that never answered EPR_Get_Sink_Cap): never EPR
    Twin plain = twin_of({fx(5000, 3000), fx(20000, 5000)});
    EXPECT_K(predict(plain, spr, f, &eprl), Kind::Fixed, 2, 20000, 5000);   // the charger lists 140 W
    // a source list in SPR mode with an EPR list that is not one (epr flag clear): ignored
    auto notepr = eprl;
    notepr.epr = false;
    EXPECT_K(predict(t, spr, f, &notepr), Kind::Fixed, 2, 20000, 5000);
    CHECK_EQ(int(want_mw(t)), 140000);
}

// Rule 7 for AVS and EPR Requests.
static void test_rule7_avs_epr_observed() {
    Twin r;   // asked an SPR AVS level at 15 V 2 A (4th object) of a charger that lists 3 A there
    r.rdo = avs_rdo(3, 15000, 2000);
    r.rdo_pdo = savs(3000, 2250);
    Outcome o = predict(r, caps_of({fx(5000, 3000), fx(9000, 3000), savs(3000, 2250)}), {});
    EXPECT_K(o, Kind::Avs, 3, 15000, 2000);
    CHECK_EQ(int(o.observed), 1);
    // a charger without that shape of PDO answers None; one with the APDO in another position still matches
    CHECK_EQ(int(predict(r, caps_of({fx(5000, 3000), fx(9000, 3000)}), {}).kind), int(Kind::None));
    o = predict(r, caps_of({fx(5000, 3000), savs(3000, 5000), fx(9000, 3000)}), {});
    EXPECT_K(o, Kind::Avs, 2, 15000, 2000);
    // an EPR Request: 28 V 5 A fixed, found at position 8 of the informational list
    Twin e;
    e.rdo = 8u << 28 | (5000u / 10) << 10 | 5000u / 10 | 1u << 22;
    e.rdo_pdo = fx(28000, 5000);
    const auto spr = caps_of({fx(5000, 3000), fx(20000, 5000)});
    const auto eprl = epr_caps_of({fx(5000, 3000), fx(20000, 5000), 0, 0, 0, 0, 0, fx(28000, 5000)});
    Facts f;
    f.cable_ma = 5000;
    f.cable_mv = 50000;
    o = predict(e, spr, f, &eprl);
    EXPECT_K(o, Kind::EprFixed, 8, 28000, 5000);
    CHECK_EQ(int(o.observed), 1);
    CHECK_EQ(int(predict(e, spr, f).kind), int(Kind::None));   // no EPR list: nothing of that shape
    // an EPR AVS Request
    Twin ea;
    ea.rdo = avs_rdo(9, 30000, 3000) | 1u << 22;
    ea.rdo_pdo = eavs(15000, 48000, 240);
    const auto eprl2 = epr_caps_of({fx(5000, 3000), fx(20000, 5000), 0, 0, 0, 0, 0, fx(28000, 5000), eavs(15000, 48000, 240)});
    o = predict(ea, spr, f, &eprl2);
    EXPECT_K(o, Kind::EprAvs, 9, 30000, 3000);
}

// Rule 12: SPR AVS listed after a PPS APDO, for a twin that wants AVS.
static void test_rule12_avs_after_pps() {
    const Twin avs_twin = twin_of({fx(5000, 3000), fx(9000, 3000), savs(2000, 2250)});
    const auto late = caps_of({fx(5000, 3000), fx(9000, 3000), pps(3300, 11000, 3000), savs(3000, 2250)});
    const auto ordered = caps_of({fx(5000, 3000), fx(9000, 3000), savs(3000, 2250), pps(3300, 11000, 3000)});
    Outcome o = predict(avs_twin, late, {});
    CHECK_EQ(int(o.avs_late), 1);
    CHECK_EQ(int(o.kind), int(Kind::Avs));   // the prediction itself does not change
    CHECK_EQ(int(predict(avs_twin, ordered, {}).avs_late), 0);
    CHECK_EQ(int(predict(kPixel, late, {}).avs_late), 0);   // a twin with no AVS wish: no caution
    Twin pref = twin_of({fx(5000, 3000), fx(9000, 3000)});
    pref.pref = KindPref::Avs;
    CHECK_EQ(int(predict(pref, late, {}).avs_late), 1);
    Twin seen;
    seen.rdo = avs_rdo(4, 12000, 1500);
    seen.rdo_pdo = savs(3000, 2250);
    CHECK_EQ(int(predict(seen, late, {}).avs_late), 1);
    CHECK_EQ(int(predict(avs_twin, caps_of({fx(5000, 3000), pps(3300, 11000, 3000)}), {}).avs_late), 0);   // no AVS in the list
}

// Rule 3c holds for a sniffed EPR Request too (rule 7): a cable of unknown capability gets the policy's SPR answer, not the seen level.
static void test_rule3c_observed_epr() {
    Twin t = twin_of({fx(5000, 3000), fx(20000, 5000)});
    t.rdo = 8u << 28 | (5000u / 10u) << 10 | 5000u / 10u;   // EPR_Request at position 8, 5 A
    t.rdo_pdo = fx(28000, 5000);
    const auto spr = caps_of({fx(5000, 3000), fx(20000, 5000)});
    const auto eprl = epr_caps_of({fx(5000, 3000), fx(20000, 5000), 0, 0, 0, 0, 0, fx(28000, 5000)});
    Facts f;
    f.cable_ma = 5000;
    f.cable_mv = 50000;
    Outcome o = predict(t, spr, f, &eprl);
    EXPECT_K(o, Kind::EprFixed, 8, 28000, 5000);
    CHECK_EQ(o.observed, true);
    o = predict(t, spr, Facts{}, &eprl);
    EXPECT_K(o, Kind::Fixed, 2, 20000, 5000);
    CHECK_EQ(o.observed, false);
}

// Rule 10, attribution: "limited by the cable" only when a better cable could remove the shortfall (the twin needs more current than a
// listed level gives, or an EPR level of the twin is held back by the cable). A level the charger does not list at all is the charger's.
// Real case (2026-12-21, 36 V K2, no cable on the plug): a charger of 100 W (PDP) lists 5/9/15/20 V 3 A, PPS 5-11 V 3 A, PPS 5-21 V 3 A
// and EPR 28 V 5 A + EPR AVS; the cable is unread. The twin that wants SPR AVS got "limited by the cable" for its PPS 33 W.
static void test_rule10_cable_needs_a_shortfall_it_can_remove() {
    Facts claim;
    claim.claim_w = 100;
    const auto spr = caps_of({fx(5000, 3000) | (1u << 23), fx(9000, 3000), fx(15000, 3000), fx(20000, 3000), pps(5000, 11000, 3000), pps(5000, 21000, 3000)});
    const auto eprl = epr_caps_of({fx(5000, 3000) | (1u << 23), fx(9000, 3000), fx(15000, 3000), fx(20000, 3000), pps(5000, 11000, 3000),
                                   pps(5000, 21000, 3000), 0, fx(28000, 5000), eavs(15000, 28000, 140)});
    // AVS phone: fixed 5/9/15/20 V 3 A, PPS 3.3-11 V 3 A, SPR AVS 9-20 V 3 A (60 W at 20 V); the charger has no SPR AVS
    Twin avs = twin_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 3000), pps(3300, 11000, 3000), savs(3000, 3000)}, "AVS phone");
    Outcome o = predict(avs, spr, claim, &eprl);   // the live case: the PPS group first (rule 4)
    EXPECT(o, Kind::Pps, 5, 11000, 3000, Limiter::Charger, false);   // PPS up to 33 W of the 60 W it wants: the charger lists no AVS
    CHECK_EQ(o.mw, 33000);
    CHECK_EQ(o.want_mw, 60000);
    // the same without the claim: the 20 V / 3.00 A signature does not turn it into the cable either
    EXPECT(predict(avs, spr, {}, &eprl), Kind::Pps, 5, 11000, 3000, Limiter::Charger, false);
    // the twin needs more current than a listed level gives: the cable (a PPS twin that takes 5 A, the OP15 shape)
    const Twin pps5 = twin_of({fx(5000, 3000), pps(5000, 11000, 5000)}, "PPS 5A");
    EXPECT(predict(pps5, spr, claim, &eprl), Kind::Pps, 5, 11000, 3000, Limiter::Cable, true);
    // an SPR AVS twin that takes 5 A at 20 V against a charger whose AVS APDO gives 3 A: the cable; with no AVS APDO listed: the charger
    const Twin avs5 = twin_of({fx(5000, 3000), savs(3000, 5000)}, "AVS 5A");
    const auto with_avs = caps_of({fx(5000, 3000), fx(9000, 3000), fx(20000, 3000), savs(3000, 3000)});
    o = predict(avs5, with_avs, claim);
    EXPECT(o, Kind::Avs, 4, 20000, 3000, Limiter::Cable, true);
    EXPECT(predict(avs5, spr, claim, &eprl), Kind::FiveV, 1, 5000, 3000, Limiter::Charger, false);
    // a fixed level the twin takes at more current than listed: the cable (rule 9's laptop); a level it runs on that is not listed: the charger
    const Twin laptop = twin_of({fx(5000, 3000), fx(20000, 4800)}, "MacBook");
    EXPECT(predict(laptop, spr, claim, &eprl), Kind::Fixed, 4, 20000, 3000, Limiter::Cable, true);
    const Twin v12 = twin_of({fx(5000, 3000), fx(12000, 3000)}, "12 V");
    EXPECT(predict(v12, spr, claim, &eprl), Kind::FiveV, 1, 5000, 3000, Limiter::Charger, false);
    // EPR twins on an unread cable: the contract is the SPR level and the EPR level the charger lists is held back by the cable: Cable
    Twin e140 = twin_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 3000)}, "EPR 140W");
    e140.num_epr = 2;
    e140.epr[0] = fx(28000, 5000);
    e140.epr[1] = eavs(15000, 28000, 140);
    o = predict(e140, spr, claim, &eprl);
    EXPECT(o, Kind::Fixed, 4, 20000, 3000, Limiter::Cable, false);
    // with the EPR list unread too (PDO 1 says EPR capable): still the cable
    EXPECT(predict(e140, spr, claim), Kind::Fixed, 4, 20000, 3000, Limiter::Cable, false);
    // a charger that is not EPR capable at all: an EPR twin's missing 28 V is the charger's
    const auto plain = caps_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 3000)});
    EXPECT(predict(e140, plain, claim), Kind::Fixed, 4, 20000, 3000, Limiter::Charger, false);
}

// The same list gives the same limiter whatever ran before. 2026-12-21, an A120M-class charger after its vendor chain: fixed 5/9/15/20 V 3 A, PPS
// 5-11 V 3 A, PPS 5-16 V 3 A, PPS 4.5-20 V 2.75 A, PDP 65 W, no SPR AVS, no EPR. Before a proof the claim was known (65 W: the offer is no
// cable hold); after it the claim was gone and the 20 V / 3.00 A signature said "held by the cable", and the 2.75 A PPS (3 A needed there, but
// 33 W at most at the twin's 11 V ceiling, the contract's own power) counted as a shortfall a cable could remove.
static void test_rule10_claim_known_or_not_same_limiter_when_no_cable_could_help() {
    const auto after_chain = caps_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 3000), pps(5000, 11000, 3000), pps(5000, 16000, 3000),
                                      pps(4500, 20000, 2750)});
    const Twin avs = twin_of({fx(5000, 3000), fx(9000, 3000), fx(15000, 3000), fx(20000, 3000), pps(3300, 11000, 3000), savs(3000, 3000)}, "AVS phone");
    Facts claim65;
    claim65.claim_w = 65;
    const Outcome known = predict(avs, after_chain, claim65), unknown = predict(avs, after_chain, {});
    EXPECT(known, Kind::Pps, 5, 11000, 3000, Limiter::Charger, false);
    EXPECT(unknown, Kind::Pps, 5, 11000, 3000, Limiter::Charger, false);
    // a PPS twin that does need 5 A there: a cable could lift the 3 A levels, with or without the claim it is the signature or the claim
    // that says so; here the 65 W claim says the charger is the limit, no claim leaves the signature
    const Twin pps5 = twin_of({fx(5000, 3000), pps(5000, 11000, 5000)}, "PPS 5A");
    EXPECT(predict(pps5, after_chain, claim65), Kind::Pps, 5, 11000, 3000, Limiter::Charger, true);
    EXPECT(predict(pps5, after_chain, {}), Kind::Pps, 5, 11000, 3000, Limiter::Cable, true);
}

int main() {
    test_rule10_claim_known_or_not_same_limiter_when_no_cable_could_help();
    test_rule3b_avs_overlap();
    test_rule4_avs_group_and_pref();
    test_rule3c_epr();
    test_rule3c_observed_epr();
    test_rule7_avs_epr_observed();
    test_rule12_avs_after_pps();
    test_rule1_fixed_needs_a_sink_pdo_at_that_voltage();
    test_rule2_current_is_the_minimum();
    test_rule3_pps_overlap();
    test_rule4_pps_first_then_power();
    test_rule5_five_volts_and_mismatch();
    test_rule6_none();
    test_rule7_observed_request();
    test_rule8_advertised_and_cable_limits();
    test_rule9_limiter();
    test_rule10_cable_needs_a_shortfall_it_can_remove();
    test_rule11_kind_preference();
    test_rule1b_variable_and_battery_sink_pdos();
    test_request_counts_toward_want();
    test_want_mw();
    test_grade();
    test_to_choice();
    test_real_matrix();
    return test_report("test_twin_predict");
}
