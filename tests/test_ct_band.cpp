// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the charger-test pass window as bounds (charger_test::pass_band): the band the verdict judges, which the Running
// graph draws. Every step shape of a real plan: QC2, QC3, PD fixed, PPS up / down, AVS, legacy with a raised rail, VOOC.
#include "k2/chargertest/charger_test.hpp"
#include "k2/fastcharge/qc.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/pd_sink.hpp"
#include "test_util.h"

using namespace k2;
namespace ct = k2::charger_test;

static ct::Step step(ct::Group g, ct::Algorithm a, unsigned mv) {
    ct::Step s;
    s.group = g; s.algorithm = a; s.mv = static_cast<uint16_t>(mv);
    return s;
}

static void test_fixed_and_qc_windows() {
    using G = ct::Group; using A = ct::Algorithm;
    auto b = ct::pass_band(step(G::Pd, A::Pd3Fixed, 20000));
    CHECK_EQ(b.lo, 19000); CHECK_EQ(b.hi, 21000); CHECK_EQ(b.centred, true);
    b = ct::pass_band(step(G::Pd, A::Pd3Fixed, 5000));   // the vSafe5V window, not +-5 %
    CHECK_EQ(b.lo, pd::kVSafe5MinMv); CHECK_EQ(b.hi, pd::kVSafe5MaxMv);
    b = ct::pass_band(step(G::Qc2, A::Qc2, 9000));       // -2 % / +3 %
    CHECK_EQ(b.lo, 8820); CHECK_EQ(b.hi, 9270);
    b = ct::pass_band(step(G::Qc3, A::Qc3, 12000));
    CHECK_EQ(b.lo, 12000 - qc::kBandBelowMv); CHECK_EQ(b.hi, 12000 + qc::kBandAboveMv);
    b = ct::pass_band(step(G::Vooc, A::Vooc, 10000));    // VOOC asks nothing: a range with no centre
    CHECK_EQ(b.lo, 4250); CHECK_EQ(b.hi, 12100); CHECK_EQ(b.centred, false);
}

static void test_programmable_and_legacy_windows() {
    using G = ct::Group; using A = ct::Algorithm;
    auto b = ct::pass_band(step(G::Pd, A::Pps, 3300), 5000);   // a down-step keeps the unloaded ceiling
    CHECK_EQ(b.lo, 3135); CHECK_EQ(b.hi, pd::programmable_ceiling_mv(3300));
    b = ct::pass_band(step(G::Pd, A::Pps, 11000), 5000);       // an up-step: +-5 %
    CHECK_EQ(b.lo, 10450); CHECK_EQ(b.hi, 11550);
    b = ct::pass_band(step(G::Afc, A::Afc, 9000));             // legacy: +-5 %, 150 mV at least
    CHECK_EQ(b.lo, 8550); CHECK_EQ(b.hi, 9450);
    b = ct::pass_band(step(G::Afc, A::Afc, 9000), 0, 12000);   // below the rail it starts from: the unloaded ceiling
    CHECK_EQ(b.hi, pd::programmable_ceiling_mv(9000));
}

// The verdict's own check is the band: in_band agrees with [lo, hi] at every mV around each window.
static void test_band_is_the_verdict() {
    using G = ct::Group; using A = ct::Algorithm;
    const ct::Step shapes[] = {step(G::Pd, A::Pd3Fixed, 9000), step(G::Pd, A::Pd2Fixed, 5000), step(G::Qc2, A::Qc2, 12000),
                               step(G::Qc2, A::Qc2, 5000), step(G::Qc3, A::Qc3, 7200), step(G::Qc3Plus, A::Qc3Plus, 5000),
                               step(G::Pd, A::Pps, 5900), step(G::Pd, A::SprAvs, 15000), step(G::Scp, A::Scp, 10000),
                               step(G::Ufcs, A::Ufcs, 20000), step(G::SuperVooc, A::SuperVooc, 10000)};
    for (const auto &s : shapes)
        for (const int from : {0, 3000, 25000})
            for (int mv = 0; mv <= 26000; mv += 10) {
                const auto b = ct::pass_band(s, from, 5000);
                CHECK_EQ(ct::in_pass_band(s, mv, from, 5000), mv >= b.lo && mv <= b.hi);
            }
}

int main() {
    test_fixed_and_qc_windows();
    test_programmable_and_legacy_windows();
    test_band_is_the_verdict();
    return test_report("test_ct_band");
}
