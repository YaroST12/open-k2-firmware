// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Source_Capabilities plausibility (k2/pd/caps_sane.hpp): the real lists recorded in the hardware runs pass; the
// corrupt list a mid-frame FIFO read produced (UGREEN Nexode Air 65 W, 2026-11-28: 0 V AVS, 40.9 V fixed in the SPR list, 0 A) and each
// impossible PDO are refused; the signature a plan stands on ignores the MessageID and the EPR positions.
#include <initializer_list>

#include "k2/pd/caps_sane.hpp"
#include "test_util.h"

#define CHECK(cond) CHECK_EQ((cond) ? 1 : 0, 1)

using namespace k2::pd;

namespace {

SourceCaps make(std::initializer_list<std::uint32_t> raws, std::uint16_t header = 0x2161) {
    SourceCaps c;
    c.valid = true;
    c.raw_header = header;
    c.spec_rev = 2;
    for (std::uint32_t r : raws) c.pdos[c.num_pdos++] = decode_pdo(r);
    return c;
}

constexpr std::uint32_t F5 = 0x0001912C, F9 = 0x0002D12C, F15 = 0x0004B12C;

}  // namespace

int main() {
    const std::uint32_t f20_325 = (400u << 10) | 325u;
    // The UGREEN Nexode Air 65 W as it announces itself (hardware 2026-11-28): 4 fixed, 2 PPS, SPR AVS 9-20 V.
    {
        SourceCaps c = make({F5, F9, F15, f20_325,
                             0xC0000000u | (110u << 17) | (50u << 8) | 90u,    // PPS 5-11 V 4.5 A
                             0xC0000000u | (210u << 17) | (50u << 8) | 60u,    // PPS 5-21 V 3 A
                             0xE0000000u | 325u});                             // SPR AVS 9-20 V 3.25 A
        CHECK(caps_sane(c));
    }
    // Xiaomi 55 W bank (recorded 2026-11-29, no spoof).
    CHECK(caps_sane(make({0x0001912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000640C8, 0xC0DC323C, 0xC1903228})));
    // The same UGREEN on its 60 W setting (3 A at 20 V), clean; and its corrupt announce of 2026-11-28 (off run): 7.15 V 0 A, 2.5 V in
    // the SPR list, a PPS from 0 V. The first bad one is PDO 5.
    CHECK(caps_sane(make({F5, F9, F15, (400u << 10) | 300u, 0xC0000000u | (110u << 17) | (50u << 8) | 60u,
                          0xC0000000u | (210u << 17) | (50u << 8) | 60u, 0xE0000000u | 300u})));
    {
        const CapsCheck r = caps_check(make({F5, F9, F15, (400u << 10) | 300u, 143u << 10, (50u << 10) | 220u,
                                             0xC0000000u | (210u << 17) | 50u}));
        CHECK_EQ(int(r.pos), 5);
        CHECK(r.fault == CapsFault::ZeroCurrent);
    }
    // The Xiaomi 55 W bank's short announce (5 objects, the PPS ones not yet in): sane.
    CHECK(caps_sane(make({F5, F9, 0x0003C12C, F15, 0x000640C8})));
    // OEM offers above 5 A (Xiaomi 6 A, Motorola 6.25 A, Lenovo 6.75 / 7 / 8.5 A) are real; 9.5 A is not.
    for (std::uint32_t c10 : {600u, 625u, 675u, 700u, 850u})
        CHECK(caps_sane(make({F5, (400u << 10) | c10})));
    CHECK(caps_check(make({F5, (400u << 10) | 950u})).fault == CapsFault::OverCurrent);
    // The corrupt UGREEN list of 2026-11-28 (epr run): PDO 5 AVS 0-2 V 36 A, PDO 6 fixed 40.90 V 0 A.
    {
        const SourceCaps c = make({F5, F9, F15, f20_325, 0xD0000000u | (20u << 17) | 90u, 818u << 10});
        const CapsCheck r = caps_check(c);
        CHECK(!r.ok());
        CHECK_EQ(int(r.pos), 5);   // the first bad one
        CHECK(r.fault == CapsFault::BadRange);
    }
    // Each impossible PDO on its own.
    CHECK(caps_check(make({F5, 818u << 10 | 300u})).fault == CapsFault::FixedRange);           // 40.9 V in the SPR list
    CHECK(caps_check(make({F5, (180u << 10)})).fault == CapsFault::ZeroCurrent);                 // 9 V, 0 A
    CHECK(caps_check(make({F5, 0xC0000000u | (210u << 17) | 60u})).fault == CapsFault::BadRange);   // PPS min 0 V
    CHECK(caps_check(make({F5, 0xC0000000u | (50u << 17) | (110u << 8) | 60u})).fault == CapsFault::BadRange);   // PPS max < min
    CHECK(caps_check(make({F5, 0xD0000000u | (480u << 17) | (150u << 8) | 100u})).ok());        // EPR AVS 15-48 V 100 W
    CHECK(caps_check(make({F5, 0xD0000000u | (20u << 17) | 90u})).fault == CapsFault::BadRange);   // EPR AVS 0-2 V
    CHECK(caps_check(make({(180u << 10) | 300u, F9})).fault == CapsFault::NotSafe5V);            // PDO 1 not 5 V
    CHECK(caps_check(make({0xC0DC323Cu, F9})).fault == CapsFault::NotSafe5V);                    // PDO 1 an APDO
    CHECK(caps_check(SourceCaps{}).fault == CapsFault::Empty);
    // EPR positions (8 and on): fixed 28-48 V is right there, 15 V is not; an SPR slot an EPR list zeroed is skipped.
    {
        SourceCaps c = make({F5, F9, F15, f20_325});
        c.num_pdos = 11;
        c.pdos[7] = decode_pdo((560u << 10) | 500u);   // 28 V 5 A
        c.pdos[8] = decode_pdo((960u << 10) | 500u);   // 48 V 5 A
        CHECK(caps_sane(c));
        c.pdos[9] = decode_pdo((300u << 10) | 500u);   // 15 V in an EPR position
        CHECK(caps_check(c).fault == CapsFault::FixedRange);
        CHECK_EQ(int(caps_check(c).pos), 10);
    }
    // The signature: the MessageID in the header does not move it, a PDO does, a current moves only the full one, EPR slots never.
    {
        SourceCaps a = make({F5, F9, F15, f20_325}, 0x2161), b = make({F5, F9, F15, f20_325}, 0x2361);
        CHECK(caps_sig(a, true) == caps_sig(b, true));
        b.pdos[3] = decode_pdo((400u << 10) | 300u);   // 3 A instead of 3.25 A
        CHECK(caps_sig(a, true) != caps_sig(b, true));
        CHECK(caps_sig(a, false) == caps_sig(b, false));
        b.pdos[3] = decode_pdo((300u << 10) | 300u);   // 15 V instead of 20 V
        CHECK(caps_sig(a, false) != caps_sig(b, false));
        SourceCaps e = make({F5, F9, F15, f20_325});
        e.pdos[8] = decode_pdo((960u << 10) | 500u);
        CHECK(caps_sig(a, true) == caps_sig(e, true));
    }
    return test_report("test_caps_sane");
}
