// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Fixtures for the card's per-step block (report_card_steps.hpp): step lists as the planner writes them.
#pragma once
#include <cstdint>
#include <vector>

#include "k2/chargertest/charger_test.hpp"
#include "k2/fastcharge/fc_engine.hpp"

namespace stepsfx {
namespace ct = k2::charger_test;
using A = ct::Algorithm;
using G = ct::Group;
using V = ct::Verdict;
using R = ct::Reason;
using F = k2::fc::Fail;

constexpr uint32_t fixed(unsigned mv, unsigned ma) { return (mv / 50u) << 10 | ma / 10u; }
constexpr uint32_t pps(unsigned lo, unsigned hi, unsigned ma) { return 3u << 30 | (hi / 100u) << 17 | (lo / 100u) << 8 | ma / 50u; }

inline ct::Step st(A a, G g, uint8_t pos, unsigned mv, V v, unsigned meas = 0, R why = R::None, uint32_t pdo = 0, unsigned ma = 0,
                   bool cont = false, bool avs = false, uint8_t detail = 0, uint8_t tries = 0) {
    ct::Step s;
    s.algorithm = a; s.group = g; s.pos = pos; s.mv = uint16_t(mv); s.verdict = v; s.measured_mv = uint16_t(meas);
    s.reason = why; s.pdo = pdo; s.ma = uint16_t(ma); s.continuous = cont; s.avs = avs; s.detail = detail; s.tries = tries;
    return s;
}

inline constexpr const char* kExampleName =
    "100W PD+PPS+QC charger (PD ladder and PPS cap as the FH22 hardware run of 2026-11-08, card #18; QC2/QC3/AFC/FCP/SCP rows "
    "added as the planner writes them; synthetic legacy verdicts)";

// A full Medium run of a 100 W brick: 5/9/12/15 V 3 A + 20 V 5 A, PPS 3.3-21 V 5 A (capped at 19.4 V), QC2 to 12 V,
// QC3 up to 12 V, QC3+ skipped (no QC3+), AFC and FCP 9 V pass, SCP 5 V passes then 10 V fails (Voltage), the VOOC family and
// UFCS / VIVO never answer.
inline std::vector<ct::Step> example_100w() {
    constexpr uint32_t kPps = pps(3300, 21000, 5000);
    auto dead = [](A a, G g, F why, R r = R::Timeout) { return st(a, g, 0, 5000, V::Fail, 0, r, 0, 0, false, false, uint8_t(why)); };
    return {
        st(A::Pd3Fixed, G::Pd, 1, 5000, V::Pass, 5030, R::None, fixed(5000, 3000), 3000),
        st(A::Pd3Fixed, G::Pd, 2, 9000, V::Pass, 9010, R::None, fixed(9000, 3000), 3000),
        st(A::Pd3Fixed, G::Pd, 3, 12000, V::Pass, 12010, R::None, fixed(12000, 3000), 3000),
        st(A::Pd3Fixed, G::Pd, 4, 15000, V::Pass, 15020, R::None, fixed(15000, 3000), 3000),
        st(A::Pd3Fixed, G::Pd, 5, 20000, V::Pass, 19413, R::None, fixed(20000, 5000), 5000),
        st(A::Pps, G::Pd, 6, 3300, V::Pass, 3320, R::None, kPps, 5000, true),
        st(A::Pps, G::Pd, 6, 5000, V::Pass, 5040, R::None, kPps, 5000, true),
        st(A::Pps, G::Pd, 6, 9000, V::Pass, 8990, R::None, kPps, 5000, true),
        st(A::Pps, G::Pd, 6, 13000, V::Pass, 12965, R::None, kPps, 5000, true),
        st(A::Pps, G::Pd, 6, 21000, V::Fail, 19419, R::Capped, kPps, 4750, true),
        st(A::Qc2, G::Qc2, 0, 5000, V::Pass, 5040),
        st(A::Qc2, G::Qc2, 0, 9000, V::Pass, 9020),
        st(A::Qc2, G::Qc2, 0, 12000, V::Pass, 12030),
        st(A::Qc3, G::Qc3, 0, 3600, V::Pass, 3620),
        st(A::Qc3, G::Qc3, 0, 9000, V::Pass, 9010),
        st(A::Qc3, G::Qc3, 0, 12000, V::Pass, 11980),
        st(A::Qc3Plus, G::Qc3Plus, 0, 9000, V::Skip, 5010, R::NoQc3Plus),
        st(A::Afc, G::Afc, 0, 9000, V::Pass, 9030),
        st(A::Fcp, G::Fcp, 0, 9000, V::Pass, 9020),
        st(A::Scp, G::Scp, 0, 5000, V::Pass, 5010),
        st(A::Scp, G::Scp, 0, 10000, V::Fail, 5010, R::Voltage),
        dead(A::Vooc, G::Vooc, F::NoAnswer),
        dead(A::SuperVooc, G::SuperVooc, F::NoAnswer),
        dead(A::SuperVooc65, G::SuperVooc65, F::NoAnswer),
        dead(A::Ufcs, G::Ufcs, F::NoResponse),
        dead(A::Vivo, G::Vivo, F::NoResponse),
    };
}

// A typical PD-only 65 W run: 5/9/15/20 V 3.25 A and PPS 3.3-11 V 5 A, three PPS levels.
inline std::vector<ct::Step> pd_only_65w() {
    constexpr uint32_t kPps = pps(3300, 11000, 5000);
    return {
        st(A::Pd3Fixed, G::Pd, 1, 5000, V::Pass, 5040, R::None, fixed(5000, 3000), 3000),
        st(A::Pd3Fixed, G::Pd, 2, 9000, V::Pass, 9020, R::None, fixed(9000, 3000), 3000),
        st(A::Pd3Fixed, G::Pd, 3, 15000, V::Pass, 15030, R::None, fixed(15000, 3000), 3000),
        st(A::Pd3Fixed, G::Pd, 4, 20000, V::Pass, 20010, R::None, fixed(20000, 3250), 3250),
        st(A::Pps, G::Pd, 5, 3300, V::Pass, 3310, R::None, kPps, 5000, true),
        st(A::Pps, G::Pd, 5, 5000, V::Pass, 5020, R::None, kPps, 5000, true),
        st(A::Pps, G::Pd, 5, 11000, V::Pass, 10980, R::None, kPps, 5000, true),
    };
}

// Realistic full 112-step run: example_100w() + monotonic 20 mV / 100 mV PPS ladder to kMaxSteps.
inline std::vector<ct::Step> realistic_112() {
    auto v = example_100w();
    constexpr uint32_t kPps = pps(3300, 21000, 5000);
    unsigned mv = 3300;
    while (v.size() < ct::kMaxSteps) {
        v.push_back(st(A::Pps, G::Pd, 6, mv, V::Pass, mv + 10, R::None, kPps, 3000, true));
        mv += 100;
    }
    return v;
}

// kMaxSteps rows, every escape taken (other group, explicit mv, far measured, a current, reason + detail + tries) over 15 words.
inline std::vector<ct::Step> worst() {
    std::vector<ct::Step> v;
    for (unsigned i = 0; i < ct::kMaxSteps; ++i)
        v.push_back(st(A::Qc2, G::Pd, uint8_t(1 + i % 15), 1001 + 333 * i, V::Fail, 60000 - 7 * i, R::Voltage,
                       0x80000000u + i % 15, 10230, true, true, uint8_t(200 + i % 50), 7));
    return v;
}
}  // namespace stepsfx
