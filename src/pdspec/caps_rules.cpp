// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, the caps power rules of USB PD R3.2 / R3.3 (plan.hpp caps_rules): the fixed set, the SPR AVS APDO and the PPS APDOs per Port
// PDP, and the EPR mode caps. Pure code over the lists, judged once per run (cold).
#include "k2/pdspec/plan.hpp"

#include <algorithm>

namespace k2::pdspec {
namespace {

std::size_t count_of(const pd::SourceCaps& c) { return c.num_pdos < c.pdos.size() ? c.num_pdos : c.pdos.size(); }
// The SPR objects of a list: all of an SPR list, the leading SPR part of an EPR one (as pdo_order reads it).
std::size_t spr_count(const pd::SourceCaps& c) {
    const std::size_t n = count_of(c);
    if (!c.epr && n <= 7) return n;
    std::size_t k = 0;
    while (k < n && k < 7 && c.pdos[k].raw && !detail::epr_only(c.pdos[k])) ++k;
    return k;
}
int find_fixed(const pd::SourceCaps& c, std::size_t k, std::uint16_t mv) {
    for (std::size_t i = 0; i < k; ++i)
        if (c.pdos[i].type == pd::PdoType::Fixed && c.pdos[i].max_mv == mv) return static_cast<int>(i);
    return -1;
}
std::uint8_t amps50(std::uint32_t ma) { return static_cast<std::uint8_t>(std::min<std::uint32_t>((ma + 25) / 50, 255)); }

// A finding: the bit, and the PDO (1-based, 0 = none) and wanted value of the lowest bit seen first.
void hit(CapsFind& f, std::int32_t bit, std::size_t pos, std::uint32_t b) {
    if (!f.bits || bit < (f.bits & -f.bits)) {
        f.a = static_cast<std::uint8_t>(pos);
        f.b = static_cast<std::uint8_t>(std::min<std::uint32_t>(b, 255));
    }
    f.bits |= bit;
}

// Table 3.1: the required fixed voltages, each above its Max PDP (mW).
constexpr std::uint16_t kReqMv[] = {5000, 9000, 15000, 20000};
constexpr std::uint32_t kReqAbove[] = {0, 15000, 27000, 45000};

void fixed_set(const pd::SourceCaps& c, std::size_t k, std::uint32_t pmax, std::uint32_t present, bool epr_src, bool cable5, bool r33,
               CapsFind& f) {
    std::uint16_t top = 5000;
    for (std::size_t j = 0; j < 4; ++j) {
        const bool req = pmax > kReqAbove[j];
        if (req) top = kReqMv[j];
        const int i = find_fixed(c, k, kReqMv[j]);
        // Table 3.2 note 3: at a Present PDP up to 15 W only 5 V is required. R3.3 note 4: at 15-27 W 15 V and 20 V are required of an
        // EPS only, which the K2 cannot tell from the caps: not judged.
        if (i < 0) {
            if (req && (j == 0 || present > 15000) && !(r33 && j >= 2 && present <= 27000)) hit(f, 1, 0, kReqMv[j] / 1000);
            continue;
        }
        if (!req) continue;
        // The minimum current at the Present PDP (the generalization after Table 3.2), to 10 mA as Table 3.3 writes it: min(3 A, PDP / V);
        // 20 V min(cable, PDP / 20), and an EPR source in SPR mode may stay under 5 A (3.2.5.3 item 3).
        const std::uint32_t cap = j == 3 && cable5 && !epr_src ? 5000 : 3000;
        const std::uint32_t want = std::min<std::uint32_t>(present / (kReqMv[j] / 1000) / 10 * 10, cap);
        if (c.pdos[i].max_ma < want) hit(f, 2, i + 1, amps50(want));
    }
    // Not allowed: a required voltage below its PDP (Table 3.1 "-"), a fail. An optional one above 9 V, above the top required one, or on
    // an EPR source (3.2.5.1 items 1, 3, 5) is out of spec but good to have: a note (user, 2026-11-29).
    // Fixed above 20 V belongs to the order check.
    for (std::size_t i = 1; i < k; ++i) {
        const pd::Pdo& d = c.pdos[i];
        if (d.type != pd::PdoType::Fixed || d.max_mv > 20000) continue;
        std::int32_t bit = !epr_src && d.max_mv <= 9000 && d.max_mv <= top ? 0 : 8;
        for (std::size_t j = 0; j < 4; ++j)
            if (d.max_mv == kReqMv[j]) bit = pmax > kReqAbove[j] ? 0 : 4;
        if (bit) hit(f, bit, i + 1, (d.max_mv + 500u) / 1000u);
    }
}

void spr_avs(const pd::SourceCaps& c, std::size_t k, std::uint32_t pmax, CapsFind& f) {
    std::size_t ia = k;
    for (std::size_t i = 0; i < k && ia == k; ++i)
        if (c.pdos[i].type == pd::PdoType::Avs && (c.pdos[i].raw >> 28) == 0xE) ia = i;
    if (ia == k) { f.skip = Skip::NoAvs; return; }
    const std::uint32_t raw = c.pdos[ia].raw;
    const std::uint32_t c15 = (raw >> 10 & 0x3FFu) * 10u, c20 = (raw & 0x3FFu) * 10u;   // 6.4.1.3.10: 10 mA units
    const int i15 = find_fixed(c, k, 15000), i20 = find_fixed(c, k, 20000);
    if (i15 < 0) hit(f, 1, ia + 1, 0);
    const bool v20 = pmax > 45000;   // the 15-20 V current is 0 when the maximum is 15 V
    if ((c20 != 0) != v20) hit(f, 2, ia + 1, v20 ? 20 : 15);
    if (i15 >= 0 && c15 != c.pdos[i15].max_ma) hit(f, 4, ia + 1, amps50(c.pdos[i15].max_ma));
    if (c20 && v20) {
        const std::uint32_t want = i20 >= 0 ? c.pdos[i20].max_ma : 0;
        if (c20 != want) hit(f, 8, ia + 1, amps50(want));
    }
}

// Table 3.4's current bounds for a Prog of v volts at a Port PDP of pdp (mW): RoundDown(PDP / V) where the row divides (div), else
// at least 3 A and above it only with a 5 A cable.
struct Bounds { std::uint32_t lo, hi; };
Bounds pps_bounds(std::uint32_t v, bool div, std::uint32_t pdp, bool cable5) {
    const std::uint32_t rd = pdp / v / 50 * 50;
    if (div) return {rd > 3000 && !cable5 ? 3000 : rd, rd};
    return {3000, cable5 ? std::max<std::uint32_t>(rd, 3000) : 3000};
}

void pps(const pd::SourceCaps& c, std::size_t k, std::uint32_t pmax, std::uint32_t present, bool cable5, bool r33, bool skedb,
         CapsFind& f) {
    bool any = false, avs = false;
    for (std::size_t i = 0; i < k; ++i) avs = avs || (c.pdos[i].type == pd::PdoType::Avs && (c.pdos[i].raw >> 28) == 0xE);
    for (std::size_t i = 0; i < k; ++i) {
        const pd::Pdo& d = c.pdos[i];
        if (d.type != pd::PdoType::Pps) continue;
        any = true;
        // Table 4.2: the Prog by its maximum voltage (11 / 16 / 21 V). Table 3.4: where it is allowed, and whether its current is
        // RoundDown(PDP / V) (note 1) or at least 3 A, more only with a 5 A cable (note 2).
        // R3.3 moved the 9 V row to 27 < x <= 45 W, and Table 3.5 allows the lower Progs of a port whose Guaranteed PDP is under its
        // Max PDP (unknown here): those are not judged on R3.3.
        const std::uint32_t v = d.max_mv <= 11000 ? 9 : d.max_mv <= 16000 ? 15 : 20;
        if (r33 && ((v == 9 && pmax > 45000) || (v == 15 && pmax >= 60000))) continue;
        const bool allowed = v == 9 ? pmax > 15000 && (r33 ? pmax <= 45000 : pmax < 45000) : v == 15 ? pmax > 27000 && pmax < 60000
                                                                                                    : pmax > 45000;
        if (!allowed) { hit(f, v == 9 ? 32 : 1, i + 1, v); continue; }   // the 9 V Prog (Table 3.4 / 3.5) is a note, the others a fail
        // R3.3 bases the current on the Port Reported PDP (the largest fixed PDO, whole watts): either basis passes there.
        // R3.3 Table 3.5 (Guaranteed PDP under the Max PDP, unknown here) divides in every row, so the Reported basis does too.
        Bounds b = pps_bounds(v, v == 9 ? pmax < 27000 : v == 15 ? pmax < 45000 : true, pmax, cable5);
        if (r33) {
            const Bounds r = pps_bounds(v, true, present / 1000 * 1000, cable5);
            b = {std::min(b.lo, r.lo), std::max(b.hi, r.hi)};
        }
        if (d.max_ma < b.lo) hit(f, 2, i + 1, amps50(b.lo));
        else if (d.max_ma > b.hi) hit(f, 2, i + 1, amps50(b.hi));
    }
    if (!any) { f.skip = Skip::NoPps; return; }
    // R3.3 3.2.5.2 item 2: PPS needs the SPR AVS APDO. Below a reported R3.3 (or none heard) allowed: the caps note says so. A fail once
    // the list came after the K2's Sink_Capabilities_Extended (AVS bit, 3.2.4 item 3c), else a note: the source may defer it (item 3a).
    if (!avs && r33) hit(f, skedb ? 4 : 8, 0, 0);
}

// lim3: a 3 A cable (no 5 A e-marker, every offer at or below 3 A, a PDP above 60 W): the Present PDP is 60 W there (R3.2 3.2.2 item 2a,
// 3.2.3 item 4a), so no 5 A current is due.
// The SPR objects only: an EPR object at 5 A beside a 3 A 20 V is the source's own matter (the EPR rows judge it), not the cable's.
bool above_3a(const pd::SourceCaps& c) {
    for (std::size_t i = 0, n = spr_count(c); i < n; ++i)
        if ((c.pdos[i].type == pd::PdoType::Fixed || c.pdos[i].type == pd::PdoType::Pps) && c.pdos[i].max_ma > 3000) return true;
    return false;
}

void epr_caps(const pd::SourceCaps& e, bool pps_src, std::uint8_t epr_pdp_w, bool lim3, CapsFind& f) {
    const std::size_t n = count_of(e), ks = spr_count(e);
    std::size_t itop = n, iavs = n;
    std::uint32_t fix_mw = 0;
    for (std::size_t i = 7; i < n; ++i) {
        const pd::Pdo& d = e.pdos[i];
        if (d.type == pd::PdoType::Fixed && d.max_mv > 20000) {
            if (itop == n || d.max_mv > e.pdos[itop].max_mv) itop = i;
            fix_mw = std::max(fix_mw, d.max_mw);
        } else if (iavs == n && d.type == pd::PdoType::Avs && (d.raw >> 28) == 0xD) {
            iavs = i;
        }
    }
    // The Present PDP: the EPR AVS APDO's PDP field, else the EPR rating from Source_Capabilities_Extended, else the largest EPR fixed PDO.
    const std::uint32_t pdp = iavs < n ? (e.pdos[iavs].raw & 0xFFu) * 1000u : epr_pdp_w ? epr_pdp_w * 1000u : fix_mw;
    const int i20 = find_fixed(e, ks, 20000);
    if (i20 < 0) { if (pps_src || pdp >= 100000) hit(f, 1, 0, 0); }
    else if (pdp >= 100000 && e.pdos[i20].max_ma < 5000 && !lim3) hit(f, 2, i20 + 1, 100);
    if (pps_src) {
        bool p20 = false;
        for (std::size_t i = 0; i < ks; ++i) p20 = p20 || (e.pdos[i].type == pd::PdoType::Pps && e.pdos[i].max_mv > 16000);
        if (!p20) hit(f, 4, 0, 0);
    }
    // Table 3.6: each EPR fixed current is min(5 A, PDP / V), so the top one fixes the PDP (to the watt, 10 mA steps) or bounds it at 5 A.
    if (iavs < n && itop < n) {
        const pd::Pdo& t = e.pdos[itop];
        const std::uint32_t got = (e.pdos[iavs].raw & 0xFFu) * 1000u;
        if (got + 1000 <= t.max_mw || (t.max_ma < 5000 && !lim3 && got >= t.max_mw + 1000)) hit(f, 8, iavs + 1, (t.max_mw + 500) / 1000);
    }
}

// The presented cable: an offer above its current is a fail whatever revision the source speaks (the cable cannot carry it). The SPR
// objects of the live list, the AVS APDO's currents, the PPS APDOs and the EPR objects of the EPR list. An EPR flag on a cable that
// cannot take 5 A is a note (the source may offer EPR to a cable it cannot know).
void cable_limit(const pd::SourceCaps& c, std::size_t k, const pd::SourceCaps* e, const CapsIn& in, std::array<CapsFind, kCapsChecks>& f) {
    const std::uint32_t lim = in.cable_ma;
    for (std::size_t i = 0; i < k; ++i) {
        const pd::Pdo& d = c.pdos[i];
        if (d.type == pd::PdoType::Fixed && d.max_ma > lim) hit(f[0], 32, i + 1, amps50(d.max_ma));
        else if (d.type == pd::PdoType::Pps && d.max_ma > lim) hit(f[2], 64, i + 1, amps50(d.max_ma));
        else if (d.type == pd::PdoType::Avs && (d.raw >> 28) == 0xE && ((d.raw >> 10 & 0x3FFu) * 10u > lim || (d.raw & 0x3FFu) * 10u > lim))
            hit(f[1], 32, i + 1, amps50(std::max((d.raw >> 10 & 0x3FFu) * 10u, (d.raw & 0x3FFu) * 10u)));
    }
    if (e && e->valid)
        for (std::size_t i = 7, n = count_of(*e); i < n; ++i)
            if (e->pdos[i].type == pd::PdoType::Fixed && e->pdos[i].max_ma > lim) hit(f[3], 64, i + 1, amps50(e->pdos[i].max_ma));
    const bool epr_flag = k && c.pdos[0].type == pd::PdoType::Fixed && (c.pdos[0].raw >> 23 & 1u);
    if (epr_flag && lim <= 3000) hit(f[3], 32, 0, 0);
}

}  // namespace

CapsRules caps_rules(const CapsIn& in) {
    CapsRules r;
    for (CapsFind& f : r.f) f.skip = Skip::NoData;
    const pd::SourceCaps* c = in.caps;
    if (!c || !c->valid) return r;
    const std::size_t k = spr_count(*c);
    // The Max PDP: Source_Capabilities_Extended's when read, else the largest SPR fixed PDO; the Present PDP: that PDO. SPR tables end at
    // 100 W.
    std::uint32_t present = 0;
    for (std::size_t i = 0; i < k; ++i)
        if (c->pdos[i].type == pd::PdoType::Fixed && c->pdos[i].max_mv <= 20000) present = std::max(present, c->pdos[i].max_mw);
    const std::uint32_t pmax = std::min<std::uint32_t>(in.pdp_w ? in.pdp_w * 1000u : present, 100000);
    present = std::min(present, pmax);
    r.pdp_w = static_cast<std::uint8_t>((pmax + 500) / 1000);
    r.pdp_ext = in.pdp_w != 0;
    r.sce_lost = in.sce_lost && !r.pdp_ext && !in.epr_pdp_w;
    const bool epr_src = k && c->pdos[0].type == pd::PdoType::Fixed && (c->pdos[0].raw >> 23 & 1u);   // PDO 1: EPR Capable
    // A PD 3 source that never answered Get_Source_Cap_Extended (or refused it): no PDP, so no PDP rule is judged.
    const pd::SourceCaps* e = in.epr ? in.epr : c->epr ? c : nullptr;
    // The cable rules need no PDP: with the SCEDB lost they still judge, and a rule with no finding reads "no SCE".
    if (r.sce_lost) {
        if (in.cable_id) cable_limit(*c, k, e, in, r.f);
        for (CapsFind& f : r.f) f.skip = f.bits ? Skip::None : Skip::NoSce;
        return r;
    }
    for (CapsFind& f : r.f) f.skip = Skip::None;
    // The rules R3.3 relaxed apply only on a reported R3.3; with no Revision heard the stricter set stands (every finding a note then).
    const bool r33 = rev_at_least(in.rev, 0x33);
    fixed_set(*c, k, pmax, present, epr_src, in.cable5, r33, r.f[0]);
    spr_avs(*c, k, pmax, r.f[1]);
    pps(*c, k, pmax, present, in.cable5, r33, in.skedb, r.f[2]);
    if (!e || !e->valid || e->epr_partial || !(e->epr || count_of(*e) > 7)) r.f[3].skip = Skip::NoEpr;
    else epr_caps(*e, r.f[2].skip == Skip::None, in.epr_pdp_w, !in.cable5 && pmax > 60000 && !above_3a(*c) && !above_3a(*e), r.f[3]);
    if (in.cable_id) {
        const bool skipped[kCapsChecks] = {false, r.f[1].skip != Skip::None, r.f[2].skip != Skip::None, r.f[3].skip != Skip::None};
        cable_limit(*c, k, e && e->valid && !e->epr_partial ? e : nullptr, in, r.f);
        for (std::size_t i = 0; i < kCapsChecks; ++i)
            if (skipped[i] && r.f[i].bits) r.f[i].skip = Skip::None;
    }
    return r;
}

Meas caps_meas(const CapsRules& r, std::size_t i, const pd::Revision& rev) {
    const CapsFind& f = r.f[i];
    // A bit is a note when its word fails only from a revision the source did not report, or never (soft). Every bit a note: the
    // check passes as a note (value <= hi): kCapsNote below R3.2 or with a revision note, the soft bits alone otherwise. A judged bit: 0.
    const Check c = Check(std::size_t(Check::PdpFixed) + i);
    const std::int32_t soft = caps_soft(c);
    std::int32_t notes = soft;
    std::int32_t hard = 0;
    for (const CapsWord& w : kCapsWords) {
        if (w.check != c) continue;
        if (caps_hard(w)) hard |= w.bit;
        else if (w.rev && !rev_at_least(rev, w.rev)) notes |= w.bit;
    }
    // A hard bit (the cable limit) fails at every revision; the other findings read as notes below R3.2.
    const std::int32_t hi = (f.bits & hard) || (f.bits & ~notes) ? 0 : (!rev_32(rev) || (f.bits & ~soft)) ? kCapsNote : soft;
    return {f.bits, 0, std::int32_t(r.pdp_w) | (r.pdp_ext ? 0x100 : 0), hi, f.a, f.b};
}

}  // namespace k2::pdspec
