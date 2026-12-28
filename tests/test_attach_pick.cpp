// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/pd/attach_pick.hpp"
#include "test_util.h"

using namespace k2::pd;

namespace {

Pdo fixed(std::uint16_t mv, std::uint16_t ma) {
    Pdo p;
    p.type = PdoType::Fixed;
    p.raw = 1;
    p.min_mv = p.max_mv = mv;
    p.max_ma = ma;
    return p;
}
Pdo range(PdoType t, std::uint16_t lo, std::uint16_t hi, std::uint16_t ma) {
    Pdo p;
    p.type = t;
    p.raw = 1;
    p.min_mv = lo;
    p.max_mv = hi;
    p.max_ma = ma;
    return p;
}

// NOVOO RG100 as seen 2026-11-11: 5/9/15 V 3 A, 20 V 5 A, PPS 5-21 V 5 A.
SourceCaps novoo() {
    SourceCaps c;
    c.valid = true;
    c.num_pdos = 5;
    c.pdos[0] = fixed(5000, 3000);
    c.pdos[1] = fixed(9000, 3000);
    c.pdos[2] = fixed(15000, 3000);
    c.pdos[3] = fixed(20000, 5000);
    c.pdos[4] = range(PdoType::Pps, 5000, 21000, 5000);
    return c;
}

}  // namespace

// A Variable or Battery offer gives no chosen voltage: `pd attach <mV>` never asks one for a level.
static void test_no_variable_or_battery() {
    SourceCaps c;
    c.valid = true; c.num_pdos = 3;
    c.pdos[0] = decode_pdo(0x0001912Cu);                                             // 5 V 3 A
    c.pdos[1] = decode_pdo(2u << 30 | (15000 / 50) << 20 | (9000 / 50) << 10 | 300u);   // Variable 9-15 V
    c.pdos[2] = decode_pdo(1u << 30 | (15000 / 50) << 20 | (9000 / 50) << 10 | 120u);   // Battery 9-15 V
    for (const unsigned mv : {9000u, 12000u, 15000u, 20000u}) {
        CHECK_EQ(int(pick_attach_pdo(c, mv, 3000, 36000).pos), 1);
        CHECK_EQ(attach_request(c, mv, 1000, 36000).refused, true);
    }
}

int main() {
    test_no_variable_or_battery();
    const SourceCaps n = novoo();
    {   // the hardware case: 5 V is fixed PDO 1, never the PPS range
        const Choice c = pick_attach_pdo(n, 5000, 0, 36000);
        CHECK_EQ(int(c.pos), 1);
        CHECK_EQ(int(c.mv), 0);
        CHECK_EQ(int(c.ma), 0);
    }
    {   // exact fixed levels win at every voltage the source names
        CHECK_EQ(int(pick_attach_pdo(n, 9000, 0, 36000).pos), 2);
        CHECK_EQ(int(pick_attach_pdo(n, 15000, 0, 36000).pos), 3);
        CHECK_EQ(int(pick_attach_pdo(n, 20000, 2000, 36000).pos), 4);
        CHECK_EQ(int(pick_attach_pdo(n, 20000, 2000, 36000).ma), 2000);
    }
    {   // a voltage no fixed PDO names goes to the range, at the target
        const Choice c = pick_attach_pdo(n, 12000, 1500, 36000);
        CHECK_EQ(int(c.pos), 5);
        CHECK_EQ(int(c.mv), 12000);
        CHECK_EQ(int(c.ma), 1500);
    }
    {   // no range: the lowest fixed within 1 V above, else the highest below
        SourceCaps c = n;
        c.num_pdos = 4;
        CHECK_EQ(int(pick_attach_pdo(c, 8500, 0, 36000).pos), 2);    // 9 V is 0.5 V above
        CHECK_EQ(int(pick_attach_pdo(c, 12000, 0, 36000).pos), 2);   // 15 V is 3 V above: highest below is 9 V
        CHECK_EQ(int(pick_attach_pdo(c, 4000, 0, 36000).pos), 1);    // 5 V is 1 V above
    }
    {   // the monitor ceiling: a 28 V target on a 20 V-capped monitor is clamped, the 20 V fixed PDO answers
        CHECK_EQ(int(pick_attach_pdo(n, 28000, 0, 20000).pos), 4);
    }
    {   // the 48 V units (INA228/237): the ceiling is the request ceiling, never the 85 V chip rating narrowed to 16 bits
        SourceCaps b = n;   // Baseus 140 W bench charger: fixed 5/9/15/20 V + PPS 5-11 V and 5-21 V
        b.num_pdos = 6;
        b.pdos[4] = range(PdoType::Pps, 5000, 11000, 5000);
        b.pdos[5] = range(PdoType::Pps, 5000, 21000, 5000);
        CHECK_EQ(int(clamp_attach_target(20000, 48000)), 20000);
        CHECK_EQ(int(clamp_attach_target(28000, 48000)), 28000);
        CHECK_EQ(int(clamp_attach_target(60000, 48000)), 48000);
        CHECK_EQ(int(clamp_attach_target(60000, 36000)), 36000);
        CHECK_EQ(int(clamp_attach_target(20000, 85000)), 20000);    // an 85 V rating never narrows the target
        CHECK_EQ(int(clamp_attach_target(65535, 85000)), 65535);
        CHECK_EQ(int(clamp_attach_target(20000, 0)), 20000);
        for (const std::int32_t cap : {48000, 85000}) {
            const Choice c = pick_attach_pdo(b, clamp_attach_target(20000, cap), 0, cap);
            CHECK_EQ(int(c.pos), 4);                                // fixed 20 V, not PPS 19.46 V
            CHECK_EQ(int(c.mv), 0);
            const Choice d = pick_attach_pdo(b, clamp_attach_target(28000, cap), 0, cap);
            CHECK_EQ(int(d.pos), 4);                                // above the list: the highest fixed below
        }
        SourceCaps e = n;   // SPR list with PPS 5-21 V and a fixed 28 V
        e.num_pdos = 6;
        e.pdos[4] = fixed(28000, 5000);
        e.pdos[5] = range(PdoType::Avs, 15000, 36000, 5000);
        CHECK_EQ(int(pick_attach_pdo(e, clamp_attach_target(28000, 48000), 0, 48000).pos), 5);
        CHECK_EQ(int(pick_attach_pdo(e, clamp_attach_target(48000, 48000), 0, 48000).pos), 5);  // above AVS 36 V: fixed 28 V
        CHECK_EQ(int(pick_attach_pdo(e, clamp_attach_target(32000, 48000), 0, 48000).pos), 6);
    }
    {   // AVS range on an EPR list, no fixed level at the target
        SourceCaps c = n;
        c.num_pdos = 6;
        c.pdos[4] = fixed(28000, 5000);
        c.pdos[5] = range(PdoType::Avs, 15000, 28000, 5000);
        const Choice a = pick_attach_pdo(c, 24000, 0, 36000);
        CHECK_EQ(int(a.pos), 6);
        CHECK_EQ(int(a.mv), 24000);
        CHECK_EQ(int(pick_attach_pdo(c, 28000, 0, 36000).pos), 5);  // the fixed 28 V wins over AVS
    }
    {   // `pd attach <mv> [ma]`: only an offer that has the level and the current, never the nearest
        SourceCaps c = n;
        c.num_pdos = 4;
        std::uint16_t top = 1;
        CHECK_EQ(int(pick_exact_pdo(c, 9000, 0, 36000).pos), 2);
        CHECK_EQ(int(pick_exact_pdo(c, 9000, 3000, 36000).ma), 3000);
        CHECK_EQ(int(pick_exact_pdo(c, 8500, 0, 36000, &top).pos), 0);    // 9 V is another level
        CHECK_EQ(int(top), 0);
        CHECK_EQ(int(pick_exact_pdo(c, 4000, 0, 36000).pos), 0);
        CHECK_EQ(int(pick_exact_pdo(c, 9000, 3500, 36000, &top).pos), 0); // the level, not the current
        CHECK_EQ(int(top), 3000);
        // a range that holds the level counts, a fixed offer of it wins
        CHECK_EQ(int(pick_exact_pdo(n, 12000, 0, 36000).pos), 5);
        CHECK_EQ(int(pick_exact_pdo(n, 12000, 0, 36000).mv), 12000);
        CHECK_EQ(int(pick_exact_pdo(n, 12010, 0, 36000).mv), 12010);      // within the PPS step
        CHECK_EQ(int(pick_exact_pdo(n, 9000, 0, 36000).pos), 2);
        CHECK_EQ(int(pick_exact_pdo(n, 9000, 4000, 36000).pos), 5);       // the 9 V offer has 3 A, the range 5 A
        CHECK_EQ(int(pick_exact_pdo(n, 9000, 6000, 36000, &top).pos), 0);
        CHECK_EQ(int(top), 5000);
        CHECK_EQ(int(pick_exact_pdo(n, 22000, 0, 36000).pos), 0);
        CHECK_EQ(int(pick_exact_pdo(n, 20000, 0, 15000).pos), 0);         // above the K2's ceiling
        CHECK_EQ(int(pick_exact_pdo(n, 5000, 0, 36000).pos), 1);
        CHECK_EQ(int(pick_exact_pdo(n, 5000, 4000, 36000).pos), 5);
        // an EPR list once held: the fixed 28 V, and EPR AVS by its power at the level
        SourceCaps e = c;
        e.num_pdos = 9;
        e.pdos[7] = fixed(28000, 5000);
        e.pdos[8] = decode_pdo(0xC0000000u | 1u << 28 | 360u << 17 | 150u << 8 | 140u);   // EPR AVS 15-36 V 140 W
        CHECK_EQ(int(pick_exact_pdo(e, 28000, 5000, 48000).pos), 8);
        CHECK_EQ(int(pick_exact_pdo(e, 32000, 0, 48000).pos), 9);
        CHECK_EQ(int(pick_exact_pdo(e, 32000, 5000, 48000, &top).pos), 0);
        CHECK_EQ(int(top), 4375);
    }
    {   // the request half: a refused level still ends the attach at 5 V
        SourceCaps c = n;
        c.num_pdos = 4;
        const AttachPick r = attach_request(c, 24000, 0, 36000);
        CHECK_EQ(int(r.refused), 1);
        CHECK_EQ(int(r.c.pos), 1);
        CHECK_EQ(int(r.c.ma), 0);
        const AttachPick ok = attach_request(c, 9000, 0, 36000);
        CHECK_EQ(int(ok.refused), 0);
        CHECK_EQ(int(ok.c.pos), 2);
        CHECK_EQ(int(attach_request(c, 5000, 0, 36000).refused), 0);      // plain `pd attach`
        CHECK_EQ(int(attach_request(SourceCaps{}, 9000, 0, 36000).c.pos), 0);
    }
    {   // no list, no monitor: nothing
        SourceCaps c;
        CHECK_EQ(int(pick_attach_pdo(c, 5000, 0, 36000).pos), 0);
        CHECK_EQ(int(pick_attach_pdo(n, 5000, 0, 0).pos), 0);
    }
    return test_report("attach_pick");
}
