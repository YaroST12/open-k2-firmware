// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PDO list tag of a report card (k2/chargertest/list_tag.hpp): normalising, the list hash, cable classes, the stable id,
// the sidecar codec and the change text.
#include <cstring>
#include <string>

#include "k2/chargertest/list_tag.hpp"
#include "test_util.h"

using namespace k2;
namespace rc = k2::report_card;

static std::uint32_t fixed(unsigned mv, unsigned ma, std::uint32_t flags = 0) { return flags | (mv / 50) << 10 | (ma / 10); }
static std::uint32_t pps(unsigned lo_mv, unsigned hi_mv, unsigned ma, bool limited = false) {
    return 0xC0000000u | (limited ? 1u << 27 : 0) | (hi_mv / 100) << 17 | (lo_mv / 100) << 8 | ma / 50;
}
static std::uint32_t avs(unsigned ma_hi, unsigned ma_lo) { return 0xC0000000u | 2u << 28 | (ma_hi / 10) << 10 | ma_lo / 10; }
static std::uint32_t epr(unsigned lo_mv, unsigned hi_mv, unsigned w) { return 0xC0000000u | 1u << 28 | (hi_mv / 100) << 17 | (lo_mv / 100) << 8 | w; }

static rc::ListTag list(std::initializer_list<std::uint32_t> raw, std::uint32_t mw = 65000, std::uint8_t cls = 0) {
    pd::Pdo p[pd::kMaxPdos];
    unsigned n = 0;
    for (auto r : raw) p[n++].raw = r;
    p[0].max_mw = mw;
    return rc::make_list({p, n}, n, cls);
}

static void test_normalise_masks_flags_and_clamps_current() {
    CHECK_EQ(rc::normalise(fixed(20000, 3000)), fixed(20000, 3000));
    CHECK_EQ(rc::normalise(fixed(20000, 3250)), fixed(20000, 3000));           // a cable lifts 3 A to 3.25 A: the same list
    CHECK_EQ(rc::normalise(fixed(20000, 5000)), fixed(20000, 3000));
    CHECK_EQ(rc::normalise(fixed(20000, 2250)), fixed(20000, 2250));           // a power-sharing drop stays visible
    CHECK_EQ(rc::normalise(fixed(5000, 3000, 0x3FFu << 20)), fixed(5000, 3000));   // PDO0 flags (DRD, DRP, peak current) out
    CHECK_EQ(rc::normalise(pps(3300, 21000, 4500)), pps(3300, 21000, 3000));
    CHECK_EQ(rc::normalise(pps(3300, 21000, 3000, true)), pps(3300, 21000, 3000));
    CHECK_EQ(rc::normalise(pps(3300, 21000, 2000)), pps(3300, 21000, 2000));
    CHECK_EQ(rc::normalise(avs(5000, 4000)), avs(3000, 3000));
    CHECK_EQ(rc::normalise(epr(15000, 28000, 140)), epr(15000, 28000, 140));   // EPR AVS as listed
    CHECK_EQ(rc::normalise(epr(15000, 28000, 140)) != rc::normalise(epr(15000, 28000, 100)), 1);
}

static void test_cable_alone_is_the_same_list_power_sharing_is_not() {
    const auto a = list({fixed(5000, 3000), fixed(20000, 3000), pps(3300, 21000, 3000)});
    const auto b = list({fixed(5000, 3000, 1u << 25), fixed(20000, 3250), pps(3300, 21000, 4500)}, 90000);
    const auto c = list({fixed(5000, 3000), fixed(20000, 2250), pps(3300, 21000, 2250)});
    CHECK_EQ(a.same_list(b), 1);
    CHECK_EQ(rc::list_hash(a), rc::list_hash(b));
    CHECK_EQ(a.same_list(c), 0);
    CHECK_EQ(rc::list_hash(a) != rc::list_hash(c), 1);
    CHECK_EQ(b.w, 90);   // the tag keeps the unclamped power
    CHECK_EQ(a.w, 65);
    CHECK_EQ(list({fixed(5000, 3000)}).same_list(list({fixed(5000, 3000), fixed(9000, 3000)})), 0);
}

static void test_cable_class() {
    rc::Cable none;
    CHECK_EQ(rc::cable_class(none), rc::kClsPlain);
    rc::Cable real; real.kind = rc::kCableKindReal; real.flags = rc::kCableObserved; real.max_ma = 3000;
    CHECK_EQ(rc::cable_class(real), rc::kClsPlain);
    real.max_ma = 5000;
    CHECK_EQ(rc::cable_class(real), rc::kClsFiveA);
    rc::Cable epr50; epr50.kind = 1; epr50.flags = rc::kCableSpoofed; epr50.max_ma = 5000;
    CHECK_EQ(rc::cable_class(epr50), rc::kClsFiveA);
    rc::Cable mi; mi.kind = 2; mi.flags = rc::kCableSpoofed; mi.max_ma = 6000;
    CHECK_EQ(rc::cable_class(mi), rc::kClsXiaomi);
    rc::Cable op; op.kind = 4; op.flags = rc::kCableSpoofed; op.max_ma = 5000;
    CHECK_EQ(rc::cable_class(op), rc::kClsOnePlus);
    rc::Cable clone; clone.kind = 0; clone.flags = rc::kCableSpoofed; clone.max_ma = 5000;
    CHECK_EQ(rc::cable_class(clone), rc::kClsFiveA);
    clone.max_ma = 3000;
    CHECK_EQ(rc::cable_class(clone), rc::kClsPlain);
    rc::Cable observed_kind2; observed_kind2.kind = 2; observed_kind2.max_ma = 3000;   // a kind without the spoof flag is not a spoof
    CHECK_EQ(rc::cable_class(observed_kind2), rc::kClsPlain);
    // Saved clones and physical Xiaomi / OnePlus cables also land in their own lanes by VID.
    for (const auto& [kind, flags] : {std::pair{std::uint8_t(0), rc::kCableSpoofed}, {rc::kCableKindReal, rc::kCableObserved}}) {
        rc::Cable c; c.kind = kind; c.flags = flags; c.vid = emrec::kXiaomiVid; c.max_ma = 5000;
        CHECK_EQ(rc::cable_class(c), rc::kClsXiaomi);
        c.vid = emrec::kOnePlusVid;
        CHECK_EQ(rc::cable_class(c), rc::kClsOnePlus);
        c.max_ma = 3000;   // the maker's 3 A cable is a plain cable
        CHECK_EQ(rc::cable_class(c), rc::kClsPlain);
        c.vid = emrec::kXiaomiVid;
        CHECK_EQ(rc::cable_class(c), rc::kClsPlain);
    }
    // The Lenovo slim-tip identity (built-in, saved clone or read) has a lane of its own: a C135 lists 20 V 6.75 A on it.
    rc::Cable slim; slim.kind = 8; slim.flags = rc::kCableSpoofed; slim.vid = 0x17EF; slim.pid = 0xA4AA; slim.max_mv = 20000; slim.max_ma = 5000;
    CHECK_EQ(rc::cable_class(slim), rc::kClsLenovo);
    slim.kind = 0;
    CHECK_EQ(rc::cable_class(slim), rc::kClsLenovo);
    slim.pid = 0xA211;   // Lenovo's C-to-C cable: a 5 A cable like any other
    CHECK_EQ(rc::cable_class(slim), rc::kClsFiveA);
    // The EPR ones (ids 9..11; 9 shares the slim tip's PID) file as any 5 A cable.
    for (const auto& [kind, pid] : {std::pair{9, 0xA4AA}, {0, 0xA4AA}, {10, 0xA721}, {11, 0xA574}}) {
        rc::Cable epr; epr.kind = std::uint8_t(kind); epr.flags = rc::kCableSpoofed; epr.vid = 0x17EF; epr.pid = std::uint16_t(pid);
        epr.max_mv = 50000; epr.max_ma = 5000;
        CHECK_EQ(rc::cable_class(epr), rc::kClsFiveA);
    }
}

static void test_stable_id() {
    CHECK_EQ(rc::stable_id(0, 5, 5, false), 0u);
    CHECK_EQ(rc::stable_id(0xFFFF, 5, 5, false), 0u);
    const auto s = rc::stable_id(0x2B01, 0x0101, 0, false);
    CHECK_COND(s != 0);
    CHECK_EQ(rc::stable_id(0x2B01, 0x0101, 77, false), s);   // the XID does not matter for a strong VID with a PID
    CHECK_EQ(rc::stable_id(0x2B01, 0x0102, 0, false) != s, 1);
    CHECK_EQ(rc::stable_id(0x2B01, 0, 0, false), 0u);          // a VID alone names no charger
    CHECK_COND(rc::stable_id(0x2B01, 0, 77, false) != 0);       // a strong VID with an XID does
    CHECK_EQ(rc::stable_id(0x2FE6, 0x0101, 0, true), 0u);       // a chip maker's VID never merges on the VID/PID alone
    CHECK_EQ(rc::stable_id(0x2FE6, 0, 77, true), 0u);
    CHECK_COND(rc::stable_id(0x2FE6, 0x0101, 77, true) != 0);
    CHECK_EQ(rc::stable_id(0x2FE6, 0x0101, 77, true) != rc::stable_id(0x2FE6, 0x0101, 78, true), 1);
    // PID 0, no XID: the VID and the normalised SPR list (the cable's currents and the EPR part out)
    rc::ListTag a, b, c;
    a.n = b.n = c.n = 2;
    a.pdo[0] = b.pdo[0] = c.pdo[0] = 0x0801912Cu;                             // 5 V 3 A
    a.pdo[1] = 0x0002D000u | 300u; b.pdo[1] = 0x0002D000u | 500u;             // 9 V 3 A, 9 V 5 A: one list (currents clamped at 3 A)
    c.pdo[1] = 0x0002D000u | 150u;                                             // 9 V 1.5 A: another model
    CHECK_COND(rc::stable_id(0x2B01, 0, 0, false, &a) != 0);
    CHECK_EQ(rc::stable_id(0x2B01, 0, 0, false, &a), rc::stable_id(0x2B01, 0, 0, false, &b));
    CHECK_COND(rc::stable_id(0x2B01, 0, 0, false, &a) != rc::stable_id(0x2B01, 0, 0, false, &c));
    CHECK_COND(rc::stable_id(0x2B01, 0, 0, false, &a) != rc::stable_id(0x2B02, 0, 0, false, &a));
    CHECK_EQ(rc::stable_id(0x2B01, 0x0101, 0, false, &a), s);   // a PID: the list does not count
    rc::ListTag none;
    CHECK_EQ(rc::stable_id(0x2B01, 0, 0, false, &none), 0u);
}

static void test_sidecar_round_trip() {
    const auto t = list({fixed(5000, 3000), fixed(20000, 2250), pps(3300, 21000, 2250)}, 45000, rc::kClsFiveA);
    std::uint8_t buf[rc::kSideMax];
    const size_t n = rc::side_encode(0x11223344u, 0xA1B2C3D4u, t, buf);
    CHECK_EQ(n, rc::kSideHead + 12);
    std::uint32_t fp = 0, sid = 0; rc::ListTag u;
    CHECK_EQ(rc::side_decode({buf, n}, fp, sid, u), 1);
    CHECK_EQ(fp, 0x11223344u); CHECK_EQ(sid, 0xA1B2C3D4u);
    CHECK_EQ(u.same_list(t), 1); CHECK_EQ(u.cls, rc::kClsFiveA); CHECK_EQ(u.w, 45);
    CHECK_EQ(rc::side_decode({buf, n - 1}, fp, sid, u), 0);        // a short record
    buf[0] = 9;
    CHECK_EQ(rc::side_decode({buf, n}, fp, sid, u), 0);            // another version
    buf[0] = 1; buf[2] = 12;
    CHECK_EQ(rc::side_decode({buf, n}, fp, sid, u), 0);            // more PDOs than a list holds
    rc::ListTag full; full.n = pd::kMaxPdos;
    std::uint8_t big[rc::kSideMax];
    CHECK_EQ(rc::side_encode(1, 1, full, big), rc::kSideMax);
    CHECK_EQ(rc::side_encode(1, 1, full, {big, rc::kSideMax - 1}), 0u);
}

static void test_diff_and_describe() {
    const auto a = list({fixed(5000, 3000), fixed(20000, 3000), pps(3300, 21000, 3000)});
    const auto b = list({fixed(5000, 3000), fixed(20000, 2250), pps(3300, 21000, 2250)});
    auto d = rc::diff_lists(a, b);
    CHECK_EQ(d.at, 1); CHECK_EQ(d.more, 1u);
    d = rc::diff_lists(a, a);
    CHECK_EQ(d.at, -1);
    d = rc::diff_lists(list({fixed(5000, 3000)}), list({fixed(5000, 3000), fixed(9000, 3000)}));
    CHECK_EQ(d.at, 1); CHECK_EQ(d.more, 0u);
    char t[32];
    rc::describe_pdo(a.pdo[1], t, sizeof t); CHECK_STR(t, "20V 3A");
    rc::describe_pdo(b.pdo[1], t, sizeof t); CHECK_STR(t, "20V 2.25A");
    rc::describe_pdo(a.pdo[2], t, sizeof t); CHECK_STR(t, "PPS 3.3-21V 3A");
    rc::describe_pdo(rc::normalise(epr(15000, 28000, 140)), t, sizeof t); CHECK_STR(t, "EPR 15-28V 140W");
    rc::describe_pdo(avs(3000, 3000), t, sizeof t); CHECK_STR(t, "AVS 15-20V 3A");
    CHECK_EQ(rc::describe_pdo(0, t, sizeof t), 0u);
    CHECK_EQ(rc::describe_pdo(a.pdo[2], t, 8), 7u);   // cut, never overrun
    CHECK_EQ(strlen(t), 7u);
}

static std::string warn_text(const rc::ListTag& last, const rc::ListTag& now, bool pair) {
    rc::ListWarn w;
    if (!rc::make_warn(last, now, w)) return "same";
    char b[40];
    pair ? rc::warn_pair(w, b, sizeof b) : rc::warn_head(w, b, sizeof b);
    return b;
}
// The START warning's two lines: the power comparison and the changed PDO (the pair when it fits the row, else the new one alone).
static void test_warn_lines() {
    const auto a = list({fixed(5000, 3000), fixed(20000, 3000)}, 65000);
    const auto same = list({fixed(5000, 3000, 1u << 25), fixed(20000, 3250)}, 90000);
    CHECK_STR(warn_text(a, same, false).c_str(), "same");   // a cable alone is no change
    const auto b = list({fixed(5000, 3000), fixed(20000, 2250)}, 45000);
    CHECK_STR(warn_text(a, b, false).c_str(), "45W now, 65W last time");
    CHECK_STR(warn_text(a, b, true).c_str(), "20V 3A \xE2\x86\x92 20V 2.25A");
    CHECK_STR(warn_text(list({fixed(5000, 3000), fixed(20000, 3000)}, 100000), list({fixed(5000, 3000), fixed(20000, 2250)}, 140000), false).c_str(), "140W now, 100W last time");
    const auto c = list({fixed(5000, 3000), fixed(9000, 2250), fixed(20000, 2250)}, 45000);
    CHECK_STR(warn_text(a, c, true).c_str(), "20V 3A \xE2\x86\x92 9V 2.25A +1");   // the changed PDO with the most power and how many more
    // the first change is a low-power one: the 20 V PDO (60 W) is named, the 9 V one counted
    const auto h1 = list({fixed(5000, 3000), fixed(9000, 3000), fixed(20000, 3000)}, 60000), h2 = list({fixed(5000, 3000), fixed(9000, 2250), fixed(20000, 2250)}, 45000);
    CHECK_STR(warn_text(h1, h2, true).c_str(), "20V 3A \xE2\x86\x92 20V 2.25A +1");
    const auto h3 = list({fixed(5000, 2000), fixed(9000, 2250), fixed(20000, 2250)}, 45000);
    CHECK_STR(warn_text(h1, h3, true).c_str(), "20V 3A \xE2\x86\x92 20V 2.25A +2");
    CHECK_EQ(rc::pdo_mw(rc::normalise(fixed(20000, 5000))), 60000u);   // clamped at 3 A
    CHECK_EQ(rc::pdo_mw(rc::normalise(epr(15000, 28000, 140))), 140000u);
    CHECK_EQ(rc::pdo_mw(rc::normalise(pps(3300, 21000, 3000))), 63000u);
    const auto p1 = list({fixed(5000, 3000), pps(3300, 21000, 3000)}, 65000), p2 = list({fixed(5000, 3000), pps(3300, 21000, 2250)}, 45000);
    CHECK_STR(warn_text(p1, p2, true).c_str(), "PPS 3.3-21V 2.25A");   // the pair would not fit the row: the new PDO alone
    CHECK_STR(warn_text(a, list({fixed(5000, 3000)}, 15000), true).c_str(), "20V 3A \xE2\x86\x92 none");   // the list got shorter
    CHECK_STR(warn_text(list({fixed(5000, 3000)}, 65000), a, true).c_str(), "none \xE2\x86\x92 20V 3A");
    // Same power, other PDOs: the head names no power change
    CHECK_STR(warn_text(list({fixed(5000, 3000), fixed(15000, 3000)}, 45000), list({fixed(5000, 3000), fixed(20000, 2250)}, 45000), false).c_str(), "List differs from last");
    // The longest line is what the 208 px body holds at 8 px a character
    CHECK_EQ(warn_text(list({fixed(5000, 3000), fixed(20000, 3000)}, 100000), list({fixed(5000, 3000), fixed(20000, 2250)}, 100000), true).size() <= rc::kWarnChars, 1);
}

// The worst case of both lines, every PDO kind against every other: each fits kWarnChars (a 64 B buffer, so a cut cannot hide), with the
// largest powers (3 digits) and a "+N" of two digits. The pages draw these at 8 px a character into the 208 px body (static_assert there).
static void test_warn_lines_fit_in_the_worst_case() {
    const std::uint32_t kinds[] = {
        fixed(5000, 3000), fixed(20000, 2250), fixed(51000, 10200), fixed(5000, 10), 0x40000000u | 0x3FFu << 20 | 0x3FFu,   // fixed, battery
        0x80000000u | 0x3FFu << 20 | 0x3FFu << 10 | 0x3FFu,                                                              // variable
        pps(3300, 21000, 3000), pps(10000, 25500, 5000), pps(15500, 25500, 2250), avs(3250, 3250), avs(5000, 5000),
        epr(15000, 28000, 140), epr(15500, 51100, 240), epr(10000, 48000, 255), 0};
    const std::uint16_t ws[] = {0, 5, 45, 100, 240, 523, 999};
    unsigned worst_pair = 0, worst_head = 0;
    for (auto la : kinds)
        for (auto lb : kinds)
            for (unsigned more : {0u, 1u, 9u, 10u})
                for (auto wl : ws)
                    for (auto wn : ws) {
                        rc::ListWarn w;
                        w.last_pdo = la; w.now_pdo = lb; w.more = std::uint8_t(more); w.last_w = wl; w.now_w = wn;
                        char p[64], h[64];
                        const std::size_t np = rc::warn_pair(w, p, sizeof p), nh = rc::warn_head(w, h, sizeof h);
                        const std::size_t cells = np - (std::string_view(p, np).find("\xE2\x86\x92") != std::string_view::npos ? 2 : 0);
                        CHECK_EQ(cells <= rc::kWarnChars, 1);
                        CHECK_EQ(np <= rc::kWarnBytes, 1);
                        CHECK_EQ(nh <= rc::kWarnChars, 1);
                        CHECK_EQ(strlen(p), np);
                        worst_pair = std::max<unsigned>(worst_pair, unsigned(np)); worst_head = std::max<unsigned>(worst_head, unsigned(nh));
                    }
    std::printf("[warn] longest pair line %u, longest head line %u of %u chars\n", worst_pair, worst_head, unsigned(rc::kWarnChars));
    CHECK_EQ(worst_head, 24u);   // "523W now, 999W last time" is the worst head
}

static void test_v2_raw_and_unclamp_v1() {
    // v2 encodes raw unclamped PDO words while keeping same_list/list_hash/diff_lists/make_warn normalised.
    const auto raw5a = list({fixed(5000, 3000, 1u << 25), fixed(20000, 5000), pps(3300, 21000, 5000)}, 100000, rc::kClsFiveA);
    CHECK_EQ(raw5a.clamped, false);
    CHECK_EQ(raw5a.pdo[1], fixed(20000, 5000));
    CHECK_EQ(raw5a.pdo[2], pps(3300, 21000, 5000));

    std::uint8_t buf[rc::kSideMax];
    const size_t n = rc::side_encode(0x12345678u, 0xCAFEBABEu, raw5a, buf);
    CHECK_EQ(buf[0], 2u);
    std::uint32_t fp = 0, sid = 0;
    rc::ListTag dec;
    CHECK_EQ(rc::side_decode({buf, n}, fp, sid, dec), 1);
    CHECK_EQ(dec.clamped, false);
    CHECK_EQ(dec.pdo[1], fixed(20000, 5000));
    CHECK_EQ(dec.pdo[2], pps(3300, 21000, 5000));
    CHECK_EQ(dec.same_list(raw5a), 1);

    // Build a legacy v1 (3 A-clamped) sidecar by hand and verify side_decode + unclamp_v1.
    rc::ListTag v1_src;
    v1_src.n = 3;
    v1_src.cls = rc::kClsFiveA;
    v1_src.w = 100;
    v1_src.pdo[0] = rc::normalise(fixed(5000, 3000));
    v1_src.pdo[1] = rc::normalise(fixed(20000, 5000));          // clamped to 3 A
    v1_src.pdo[2] = rc::normalise(pps(3300, 21000, 5000));      // clamped to 3 A
    const size_t n1 = rc::side_encode(0x11111111u, 0x22222222u, v1_src, buf);
    buf[0] = 1;   // simulate legacy v1 sidecar
    rc::ListTag v1_dec;
    CHECK_EQ(rc::side_decode({buf, n1}, fp, sid, v1_dec), 1);
    CHECK_EQ(v1_dec.clamped, true);
    CHECK_EQ(v1_dec.same_list(raw5a), 1);
    CHECK_EQ(rc::list_hash(v1_dec), rc::list_hash(raw5a));

    rc::Card card;
    card.pd_ma = 5000;
    card.n_ranges = 1;
    card.range[0].pos = 3;
    card.range[0].ma = 5000;
    rc::unclamp_v1(v1_dec, card);
    CHECK_EQ(v1_dec.clamped, false);
    CHECK_EQ(v1_dec.pdo[1], fixed(20000, 5000));
    CHECK_EQ(v1_dec.pdo[2], pps(3300, 21000, 5000));

    // Older card without pd_ma: unclamp_v1 falls back to ListTag::w (65 W @ 20 V -> 3.25 A).
    rc::ListTag v1_old = v1_src;
    v1_old.w = 65;
    v1_old.clamped = true;
    rc::Card old_card;
    rc::unclamp_v1(v1_old, old_card);
    CHECK_EQ(v1_old.pdo[1], fixed(20000, 3250));

    // The card says its fixed levels top out at 3 A: the 105 W in the tag is the 5 A PPS range's, the 20 V level stays 3 A.
    rc::ListTag v1_pps = v1_src;
    v1_pps.w = 105;
    v1_pps.clamped = true;
    rc::Card pps_card;
    pps_card.pd_ma = 3000;
    pps_card.n_ranges = 1;
    pps_card.range[0].pos = 3;
    pps_card.range[0].ma = 5000;
    rc::unclamp_v1(v1_pps, pps_card);
    CHECK_EQ(v1_pps.pdo[1], fixed(20000, 3000));
    CHECK_EQ(v1_pps.pdo[2], pps(3300, 21000, 5000));

    // to_source_caps decodes raw PDO words into pd::SourceCaps.
    pd::SourceCaps caps;
    rc::to_source_caps(dec, caps, 2);
    CHECK_EQ(caps.valid, true);
    CHECK_EQ(caps.num_pdos, 3u);
    CHECK_EQ(caps.pdos[1].max_mv, 20000u);
    CHECK_EQ(caps.pdos[1].max_ma, 5000u);
    CHECK_EQ(caps.pdos[2].type, pd::PdoType::Pps);
    CHECK_EQ(caps.pdos[2].max_ma, 5000u);
}

// The Baseus EnerFill 140W (2026-12-08, deep run through a 5 A EPR cable): its SPR Source_Caps (6 words) and its EPR_Source_Capabilities
// (positions 1-7 the SPR part with the empty slot 7, then EPR 28 V 5 A and AVS 15-28 V 140 W).
static constexpr std::uint32_t kBaseusSpr[] = {176263468u, 184620u, 307500u, 410100u, 3369874020u, 3382981220u};
static constexpr std::uint32_t kBaseusEpr[] = {176263468u, 184620u, 307500u, 410100u, 3369874020u, 3382981220u, 0u, 0x0008C1F4u, 0xD230968Cu};
static pd::SourceCaps caps_of(std::span<const std::uint32_t> w, bool epr, bool partial = false) {
    pd::SourceCaps c;
    c.valid = true; c.epr = epr; c.epr_partial = partial; c.spec_rev = 2;
    c.num_pdos = std::uint8_t(w.size());
    for (std::size_t i = 0; i < w.size(); ++i) c.pdos[i] = pd::decode_pdo(w[i]);
    return c;
}
static rc::ListTag list_of_caps(const pd::SourceCaps& c, std::uint8_t cls = 0) { return rc::make_list({&c.pdos[0], c.num_pdos}, c.num_pdos, cls); }

static void test_epr_list_is_kept_whole() {
    const auto spr = caps_of(kBaseusSpr, false), eprc = caps_of(kBaseusEpr, true);
    const rc::ListTag start = list_of_caps(spr, rc::kClsFiveA);
    CHECK_EQ(start.n, 6); CHECK_EQ(start.w, 105);
    rc::ListTag l = start;
    CHECK_EQ(int(rc::take_epr(l, spr)), int(rc::EprTake::None));        // the SPR list: nothing to take
    CHECK_EQ(int(rc::take_epr(l, caps_of(kBaseusEpr, true, true))), int(rc::EprTake::None));   // a partial EPR list never
    CHECK_EQ(l.n, 6);
    CHECK_EQ(int(rc::take_epr(l, eprc)), int(rc::EprTake::Kept));
    CHECK_EQ(l.n, 9); CHECK_EQ(l.w, 140); CHECK_EQ(l.cls, rc::kClsFiveA);
    for (unsigned i = 0; i < 9; ++i) CHECK_EQ(l.pdo[i], kBaseusEpr[i]);
    CHECK_EQ(int(rc::take_epr(l, eprc)), int(rc::EprTake::None));       // once whole, kept
    // the list key stays the SPR part: the same entry, the same hash, no START warning against the 6-word live list
    CHECK_EQ(l.same_list(start), 1); CHECK_EQ(start.same_list(l), 1);
    CHECK_EQ(rc::list_hash(l), rc::list_hash(start));
    rc::ListWarn w;
    CHECK_EQ(rc::make_warn(l, start, w), 0);
    CHECK_EQ(rc::diff_lists(l, start).at, -1);
    // a changed SPR part against a stored whole list: the warning compares SPR power (105 W), never the EPR 140 W
    std::uint32_t cut[6]; std::copy(std::begin(kBaseusSpr), std::end(kBaseusSpr), cut); cut[3] = fixed(20000, 2250);
    const rc::ListTag now = list_of_caps(caps_of(cut, false), rc::kClsFiveA);
    CHECK_EQ(rc::make_warn(l, now, w), 1);
    CHECK_EQ(w.last_w, 105); CHECK_EQ(w.now_w, 105);
    // an EPR list whose SPR part is another list is not this run's: left as it was
    rc::ListTag other = list_of_caps(caps_of(std::span<const std::uint32_t>(kBaseusSpr).first(5), false));
    CHECK_EQ(int(rc::take_epr(other, eprc)), int(rc::EprTake::Differs));
    CHECK_EQ(other.n, 5);
    rc::ListTag none;
    CHECK_EQ(int(rc::take_epr(none, eprc)), int(rc::EprTake::Differs));   // no start list: nothing proves the SPR part
}

static void test_epr_list_survives_a_shorter_save() {
    const rc::ListTag spr = list_of_caps(caps_of(kBaseusSpr, false), rc::kClsFiveA);
    rc::ListTag whole = spr;
    CHECK_EQ(int(rc::take_epr(whole, caps_of(kBaseusEpr, true))), int(rc::EprTake::Kept));
    rc::ListTag now = spr;                         // a Light run or a PD Spec save of the same list: the stored EPR words stay
    CHECK_EQ(rc::keep_epr(now, whole), 1);
    CHECK_EQ(now.n, 9); CHECK_EQ(now.w, 140); CHECK_EQ(now.pdo[8], kBaseusEpr[8]);
    rc::ListTag again = whole;                     // a whole list replaces, never merges
    CHECK_EQ(rc::keep_epr(again, whole), 0);
    rc::ListTag five = spr; five.cls = rc::kClsPlain;   // another cable class: another entry
    CHECK_EQ(rc::keep_epr(five, whole), 0); CHECK_EQ(five.n, 6);
    rc::ListTag changed = list_of_caps(caps_of(std::span<const std::uint32_t>(kBaseusSpr).first(5), false), rc::kClsFiveA);
    CHECK_EQ(rc::keep_epr(changed, whole), 0); CHECK_EQ(changed.n, 5);
}

static void test_sidecar_v5_carries_the_epr_list() {
    rc::ListTag l = list_of_caps(caps_of(kBaseusSpr, false), rc::kClsFiveA);
    CHECK_EQ(int(rc::take_epr(l, caps_of(kBaseusEpr, true))), int(rc::EprTake::Kept));
    std::array<std::uint8_t, rc::kSideTail> tail{};
    tail[0] = 0x5A; tail[rc::kSideTail - 1] = 0xA5;
    std::array<std::uint8_t, rc::kSideMaxV4> b{};
    const std::size_t n = rc::side_encode(0xF9B73CB9u, 0, l, b, tail);
    CHECK_EQ(n, rc::kSideHead + 4 * 9 + rc::kSideTail); CHECK_EQ(b[0], 5);
    std::uint32_t fp = 0, sid = 1; rc::ListTag d; std::span<const std::uint8_t> pv;
    CHECK_EQ(rc::side_decode(std::span<const std::uint8_t>(b).first(n), fp, sid, d, &pv), 1);
    CHECK_EQ(fp, 0xF9B73CB9u); CHECK_EQ(sid, 0u); CHECK_EQ(d.n, 9); CHECK_EQ(d.w, 140); CHECK_EQ(d.pdo[7], 0x0008C1F4u);
    CHECK_EQ(rc::side_tail(std::span<const std::uint8_t>(b).first(n), 0xF9B73CB9u).size(), rc::kSideTail);
    CHECK_EQ(rc::side_ident(std::span<const std::uint8_t>(b).first(n), 0xF9B73CB9u)[rc::kSideIdent - 1], 0xA5);
    // a v4 sidecar (the 6-word list a 1.4.2 build stored) still reads, list and tail
    const rc::ListTag spr = list_of_caps(caps_of(kBaseusSpr, false), rc::kClsFiveA);
    std::size_t n4 = rc::side_encode(0xF9B73CB9u, 0, spr, b, tail);
    b[0] = 4;
    CHECK_EQ(rc::side_decode(std::span<const std::uint8_t>(b).first(n4), fp, sid, d), 1);
    CHECK_EQ(d.n, 6); CHECK_EQ(d.w, 105);
    CHECK_EQ(rc::side_ident(std::span<const std::uint8_t>(b).first(n4), 0xF9B73CB9u).size(), rc::kSideIdent);
    b[0] = 6;   // a version this build does not know
    CHECK_EQ(rc::side_decode(std::span<const std::uint8_t>(b).first(n4), fp, sid, d), 0);
}

// A Light run hears the EPR list in SPR mode (EPR_Get_Source_Cap): kept whole, marked listed only; an entry always wins over it.
static void test_listed_epr_list() {
    const auto spr = caps_of(kBaseusSpr, false), eprc = caps_of(kBaseusEpr, true);
    const rc::ListTag start = list_of_caps(spr, rc::kClsPlain);
    rc::ListTag l = start;
    CHECK_EQ(int(rc::take_epr(l, caps_of(kBaseusEpr, true, true), true)), int(rc::EprTake::None));   // partial: never
    CHECK_EQ(int(rc::take_epr(l, spr, true)), int(rc::EprTake::None));                               // no EPR part
    CHECK_EQ(int(rc::take_epr(l, eprc, true)), int(rc::EprTake::Kept));
    CHECK_EQ(l.n, 9); CHECK_EQ(l.w, 140); CHECK_EQ(l.listed, true); CHECK_EQ(l.cls, rc::kClsPlain);
    CHECK_EQ(rc::list_hash(l), rc::list_hash(start)); CHECK_EQ(l.same_list(start), 1);
    CHECK_EQ(int(rc::take_epr(l, eprc, true)), int(rc::EprTake::None));   // once listed, kept
    CHECK_EQ(int(rc::take_epr(l, eprc)), int(rc::EprTake::Kept));         // the run then entered EPR: entered replaces listed
    CHECK_EQ(l.n, 9); CHECK_EQ(l.listed, false);
    CHECK_EQ(int(rc::take_epr(l, eprc, true)), int(rc::EprTake::None));   // and listed never replaces entered
    CHECK_EQ(l.listed, false);
    rc::ListTag other = list_of_caps(caps_of(std::span<const std::uint32_t>(kBaseusSpr).first(5), false));
    CHECK_EQ(int(rc::take_epr(other, eprc, true)), int(rc::EprTake::Differs)); CHECK_EQ(other.n, 5); CHECK_EQ(other.listed, false);
    // the save rules: listed over stored entered keeps the stored; entered over stored listed replaces; SPR over stored listed keeps it
    rc::ListTag entered = start; rc::take_epr(entered, eprc);
    rc::ListTag listed = start; rc::take_epr(listed, eprc, true);
    rc::ListTag now = listed;
    CHECK_EQ(rc::keep_epr(now, entered), 1); CHECK_EQ(now.listed, false); CHECK_EQ(now.n, 9);
    now = entered;
    CHECK_EQ(rc::keep_epr(now, listed), 0); CHECK_EQ(now.listed, false);
    now = start;
    CHECK_EQ(rc::keep_epr(now, listed), 1); CHECK_EQ(now.listed, true); CHECK_EQ(now.n, 9);
    now = listed;
    CHECK_EQ(rc::keep_epr(now, listed), 0); CHECK_EQ(now.listed, true);
    // the flag rides the sidecar's spare byte 3 (no version bump); an older sidecar (byte 3 zero) of 9 words reads as entered
    std::array<std::uint8_t, rc::kSideMaxV4> b{};
    std::array<std::uint8_t, rc::kSideTail> tail{};
    std::size_t n = rc::side_encode(0xF9B73CB9u, 7, listed, b, tail);
    CHECK_EQ(b[0], 5); CHECK_EQ(b[3], 1);
    std::uint32_t fp = 0, sid = 0; rc::ListTag d;
    CHECK_EQ(rc::side_decode(std::span<const std::uint8_t>(b).first(n), fp, sid, d), 1);
    CHECK_EQ(d.n, 9); CHECK_EQ(d.listed, true);
    CHECK_EQ(rc::side_with_prov(b, n, 0xF9B73CB9u, tail), int(n)); CHECK_EQ(b[3], 1);   // a provenance-only save keeps the flag
    b[3] = 0;
    CHECK_EQ(rc::side_decode(std::span<const std::uint8_t>(b).first(n), fp, sid, d), 1); CHECK_EQ(d.listed, false);
    n = rc::side_encode(0xF9B73CB9u, 7, start, b, tail);
    b[3] = 1;   // the flag means nothing on an SPR-only list
    CHECK_EQ(rc::side_decode(std::span<const std::uint8_t>(b).first(n), fp, sid, d), 1); CHECK_EQ(d.listed, false);
}

// pattern extra-apdo-on-get-source-cap (OnePlus 120W, 2026-12-15/16): the attach list is 6 PDOs, a Get_Source_Cap on a held contract lists PPS
// 5-5.9V 3A more (5.1 A under a cable identity). The (retired) Then PD Spec chain took it for the same charger; any other change is one.
static void test_adds_apdos_only() {
    const auto card = list({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000), fixed(20000, 3000), pps(5000, 21000, 3000)});
    const auto asked = list({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000), fixed(20000, 3000), pps(5000, 21000, 3000),
                             pps(5000, 5900, 5100)});
    CHECK_EQ(rc::adds_apdos_only(card, asked), true);
    const auto between = list({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000), fixed(20000, 3000), pps(5000, 5900, 3000),
                               pps(5000, 21000, 3000)});
    CHECK_EQ(rc::adds_apdos_only(card, between), true);   // the extra APDO before the card's
    CHECK_EQ(rc::adds_apdos_only(asked, card), false);    // a dropped APDO is a change
    CHECK_EQ(rc::adds_apdos_only(card, card), false);     // the same list: nothing added
    const auto fixed_more = list({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000), fixed(20000, 3000), pps(5000, 21000, 3000),
                                  fixed(28000, 5000)});
    CHECK_EQ(rc::adds_apdos_only(card, fixed_more), false);   // an extra fixed PDO is a change
    const auto other = list({fixed(5000, 3000), fixed(9000, 3000), fixed(12000, 3000), fixed(15000, 3000), fixed(20000, 2250), pps(5000, 21000, 3000),
                             pps(5000, 5900, 3000)});
    CHECK_EQ(rc::adds_apdos_only(card, other), false);   // a changed PDO with the extra APDO: another list
}

int main() {
    test_adds_apdos_only();
    test_listed_epr_list();
    test_warn_lines();
    test_warn_lines_fit_in_the_worst_case();
    test_normalise_masks_flags_and_clamps_current();
    test_cable_alone_is_the_same_list_power_sharing_is_not();
    test_cable_class();
    test_stable_id();
    test_sidecar_round_trip();
    test_diff_and_describe();
    test_v2_raw_and_unclamp_v1();
    test_epr_list_is_kept_whole();
    test_epr_list_survives_a_shorter_save();
    test_sidecar_v5_carries_the_epr_list();
    return test_report("test_list_tag");
}
