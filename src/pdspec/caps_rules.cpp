// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, the caps power rules of USB PD R2.0 .. R3.3 (plan.hpp caps_rules; docs/features/PD_SPEC_RULES.md): the fixed set, the SPR AVS APDO and the PPS APDOs per Port
// PDP, and the EPR mode caps. Pure code over the lists, judged once per run (cold).
#include "k2/pdspec/plan.hpp"
#include "k2/core/round.hpp"

#include <algorithm>

namespace k2::pdspec {
namespace {

std::size_t count_of(const pd::SourceCaps& c) { return c.num_pdos < c.pdos.size() ? c.num_pdos : c.pdos.size(); }
int find_fixed(const pd::SourceCaps& c, std::size_t k, std::uint16_t mv) {
    for (std::size_t i = 0; i < k; ++i)
        if (c.pdos[i].type == pd::PdoType::Fixed && c.pdos[i].max_mv == mv) return static_cast<int>(i);
    return -1;
}
bool spr_fixed(const pd::Pdo& d) { return d.type == pd::PdoType::Fixed && d.max_mv <= 20000; }
bool is_spr_avs(const pd::Pdo& d) { return d.type == pd::PdoType::Avs && (d.raw >> 28) == 0xE; }
std::size_t find_spr_avs(const pd::SourceCaps& c, std::size_t k) {   // k = none
    std::size_t i = 0;
    while (i < k && !is_spr_avs(c.pdos[i])) ++i;
    return i;
}
// The SPR AVS APDO's 9-15 V and 15-20 V currents (6.4.1.3.10: 10 mA units).
std::uint32_t avs_ma15(std::uint32_t raw) { return (raw >> 10 & 0x3FFu) * 10u; }
std::uint32_t avs_ma20(std::uint32_t raw) { return (raw & 0x3FFu) * 10u; }
bool epr_capable(const pd::SourceCaps& c, std::size_t k) { return k && c.pdos[0].type == pd::PdoType::Fixed && (c.pdos[0].raw >> 23 & 1u); }   // PDO 1
std::uint32_t volts(const pd::Pdo& d) { return (d.max_mv + 500u) / 1000u; }
std::uint8_t amps50(std::uint32_t ma) { return static_cast<std::uint8_t>(std::min<std::uint32_t>((ma + 25) / 50, 255)); }

// A finding: the bit, and the PDO (1-based, 0 = none) and wanted value of the bit the cell names (the best rank seen first, the lowest
// bit of a rank: a fail at the claim, the cable-not-read note, a judged bit, a soft one; CapsFind's masks, all 0 = the lowest bit).
void hit(CapsFind& f, std::int32_t bit, std::size_t pos, std::uint32_t b) {
    if (!(bit & f.sel)) return;
    const auto rank = [&f](std::int32_t x) { return (x & f.fail) ? 0 : (x & f.unread) ? 1 : (x & f.soft) ? 3 : 2; };
    if (!(f.bits & bit) && (!f.bits || rank(bit) < rank(f.named) || (rank(bit) == rank(f.named) && bit < f.named))) {
        f.named = bit;
        f.a = static_cast<std::uint8_t>(pos);
        f.b = static_cast<std::uint8_t>(std::min<std::uint32_t>(b, 255));
    }
    f.bits |= bit;
}

void hit_ma(CapsFind& f, std::int32_t bit, std::size_t pos, std::uint32_t ma) { hit(f, bit, pos, amps50(ma)); }

// Table 3.1: the required fixed voltages, each above its Max PDP (mW).
constexpr std::uint16_t kReqMv[] = {5000, 9000, 15000, 20000};
constexpr std::uint32_t kReqAbove[] = {0, 15000, 27000, 45000};

void fixed_set(const pd::SourceCaps& c, std::size_t k, std::uint32_t pmax, std::uint32_t present, bool epr_src, bool cable5, bool r33,
               bool pre32, std::uint32_t pdp_ext, CapsFind& f) {
    std::uint16_t top = 5000;
    for (std::size_t j = 0; j < 4; ++j) {
        // R3.2 Table 3.2 keeps the Max PDP's set on a throttled port; before R3.2 the present (remaining) PDP's rules apply (R3.1 10.2.4).
        const bool req = (pre32 ? present : pmax) > kReqAbove[j];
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
        if (c.pdos[i].max_ma < want) hit_ma(f, 2, i + 1, want);
    }
    // Not allowed: a required voltage below its PDP (Table 3.1 "-"), a fail. An optional one above 9 V, above the top required one, or on
    // an EPR source (3.2.5.1 items 1, 3, 5) is out of spec but good to have: a note (user, 2026-11-29).
    // Fixed above 20 V belongs to the order check.
    for (std::size_t i = 0; i < k; ++i) {
        const pd::Pdo& d = c.pdos[i];
        if (!spr_fixed(d)) continue;
        std::int32_t bit = !epr_src && d.max_mv <= 9000 && d.max_mv <= top ? 0 : 8;
        for (std::size_t j = 0; j < 4; ++j)
            if (d.max_mv == kReqMv[j]) bit = pmax > kReqAbove[j] ? 0 : 4;
        if (i && bit) hit(f, bit, i + 1, volts(d));
        if (!d.max_mv) continue;
        // Over the PDP: above RoundUp(PDP / V) to 10 mA (R2.0 10.2.3, R3.0 10.2, R3.2 3.2.5.1 item 4a); only against the SCEDB's PDP.
        const std::uint32_t step = d.max_mv * 10u, cap = (pdp_ext * 1000000u + step - 1) / step * 10u;   // mA, up to 10 mA
        if (pdp_ext && d.max_ma > cap) hit_ma(f, 64, i + 1, cap);
        // More power than a higher fixed PDO (R3.2 3.2.1 item 2), beyond the 10 mA rounding both may use (3.2.1 item 1: Table 3.3's rows).
        for (std::size_t j = i + 1; j < k; ++j)
            if (spr_fixed(c.pdos[j]) && c.pdos[j].max_mv > d.max_mv &&
                d.max_mw > c.pdos[j].max_mw + (d.max_mv + c.pdos[j].max_mv) / 100u) {
                hit(f, 128, i + 1, volts(d));
                break;
            }
    }
}

void spr_avs(const pd::SourceCaps& c, std::size_t k, std::uint32_t pmax, std::uint32_t present, bool r33, CapsFind& f) {
    const std::size_t ia = find_spr_avs(c, k);
    if (ia == k) { f.skip = Skip::NoAvs; return; }
    const std::uint32_t raw = c.pdos[ia].raw;
    const std::uint32_t c15 = avs_ma15(raw), c20 = avs_ma20(raw);
    const int i15 = find_fixed(c, k, 15000), i20 = find_fixed(c, k, 20000);
    if (i15 < 0) hit(f, 1, ia + 1, 0);
    // R3.3 Table 3.2: when Present PDP < Max PDP, SPR AVS Max Voltage = Max Fixed PDO Voltage; a >45 W non-EPS source throttled
    // to <= 27 W may omit 20 V fixed (Table 3.2 note 4, matching fixed_set()) and advertise 15 V SPR AVS.
    const bool v20 = pmax > 45000 && !(r33 && present <= 27000 && i20 < 0);   // the 15-20 V current is 0 when the maximum is 15 V
    if ((c20 != 0) != v20) hit(f, 2, ia + 1, v20 ? 20 : 15);
    if (i15 >= 0 && c15 != c.pdos[i15].max_ma) hit_ma(f, 4, ia + 1, c.pdos[i15].max_ma);
    if (c20 && v20) {
        const std::uint32_t want = i20 >= 0 ? c.pdos[i20].max_ma : 0;
        if (c20 != want) hit_ma(f, 8, ia + 1, want);
    }
}

// Table 3.4's current bounds for a Prog of v volts at a Port PDP of pdp (mW): RoundDown(PDP / V) where the row divides (div), else
// at least 3 A and above it only with a 5 A cable.
struct Bounds { std::uint32_t lo, hi; };
std::uint32_t rd50(std::uint32_t pdp, std::uint32_t v) { return pdp / v / 50 * 50; }   // RoundDown(PDP / V) to 50 mA
// cable_hi: the upper bound may take a 5 A cable (one read, or a cable not read: the source saw it, the K2 did not).
Bounds pps_bounds(std::uint32_t v, bool div, std::uint32_t pdp, bool cable5, bool cable_hi) {
    const std::uint32_t rd = rd50(pdp, v);
    if (div) return {rd > 3000 && !cable5 ? 3000 : rd, rd};
    return {3000, cable5 || cable_hi ? std::max<std::uint32_t>(rd, 3000) : 3000};
}

// Table 4.2: the Progs (9, 15, 20 V), by their maximum voltage (11 / 16 / 21 V). Table 3.4: where each is allowed (above < Max PDP < below, mW),
// and up to where its current is RoundDown(PDP / V) (note 1), not at least 3 A, more only with a 5 A cable (note 2).
struct ProgRow { std::uint32_t v, above, below, div; };
constexpr ProgRow kProgs[] = {{9, 15000, 45000, 27000}, {15, 27000, 60000, 45000}, {20, 45000, ~0u, ~0u}};
std::size_t prog_of(const pd::Pdo& d) { return d.max_mv <= 11000 ? 0 : d.max_mv <= 16000 ? 1 : 2; }

void pps(const pd::SourceCaps& c, std::size_t k, std::uint32_t pmax, std::uint32_t present, bool cable5, bool unread, bool r33, bool r30,
         bool skedb, CapsFind& f) {
    bool any = false;
    std::uint32_t have = 0;   // bit per kProgs row
    const auto below = [r33](const ProgRow& p) { return p.below + (r33 && p.v == 9); };   // R3.3 moved the 9 V row to 27 < x <= 45 W
    for (std::size_t i = 0; i < k; ++i) {
        const pd::Pdo& d = c.pdos[i];
        if (d.type != pd::PdoType::Pps) continue;
        any = true;
        const std::size_t j = prog_of(d);
        const ProgRow& p = kProgs[j];
        const std::uint32_t v = p.v;
        if (d.max_mv > 6000) have |= 1u << j;
        // R3.3 Table 3.5 allows the lower Progs of a port whose Guaranteed PDP is under its Max PDP (unknown here): not judged on R3.3.
        if (r33 && pmax >= below(p)) continue;
        if (pmax <= p.above || pmax >= below(p)) {   // the 9 V Prog (Table 3.4 / 3.5) is a note, the others a fail
            hit(f, v == 9 ? 32 : 1, i + 1, v);
            // Before R3.2 a Prog the table does not list was allowed with RoundDown(PDP / V), at most the cable's (R3.0 / R3.1 10.2).
            // With no 5 A cable read, more than 3 A is the cable rule's matter.
            const std::uint32_t rd = rd50(pmax, v), lo = std::min<std::uint32_t>(rd, cable5 ? 5000 : 3000), hi = cable5 ? lo : rd;
            if (d.max_ma < lo || d.max_ma > hi) hit_ma(f, 128, i + 1, d.max_ma < lo ? lo : hi);
            continue;
        }
        // R3.3 bases the current on the Port Reported PDP (the largest fixed PDO, whole watts): either basis passes there.
        // R3.3 Table 3.5 (Guaranteed PDP under the Max PDP, unknown here) divides in every row, so the Reported basis does too.
        Bounds b = pps_bounds(v, pmax < p.div, pmax, cable5, unread);
        if (r33) {
            const Bounds r = pps_bounds(v, true, present / 1000 * 1000, cable5, unread);
            b = {std::min(b.lo, r.lo), std::max(b.hi, r.hi)};
        }
        // A claim of R3.0: V2.0's Table 10-7 above, or V1.1's "3 A or PDP / V" (either passes).
        if (r30) b = {std::min(b.lo, std::min<std::uint32_t>(3000, rd50(pmax, v))), std::max<std::uint32_t>(b.hi, 3000)};
        if (d.max_ma < b.lo || d.max_ma > b.hi) hit_ma(f, 2, i + 1, d.max_ma < b.lo ? b.lo : b.hi);
    }
    if (!any) { f.skip = Skip::NoPps; return; }
    // The Progs the PDP's row lists (R3.0 / R3.1 Table 10-7, R3.2 Table 3.4; the 5 V Prog column of R3.0 / R3.1 is not judged).
    // R3.3: the Progs both Table 3.4 and Table 3.5 list (the Guaranteed PDP is not known here): 9 V up to 45 W, and none Table 3.5
    // note 1 bars (Reported PDP / V under 1 A).
    for (const ProgRow& p : kProgs)
        if (pmax > p.above && pmax < below(p) && !(have >> (&p - kProgs) & 1u) && !(r33 && present < p.v * 1000u)) hit(f, 256, 0, p.v);
    // R3.3 3.2.5.2 item 2: PPS needs the SPR AVS APDO. Below a reported R3.3 (or none heard) allowed: the caps note says so. A fail once
    // the list came after the K2's Sink_Capabilities_Extended (AVS bit, 3.2.4 item 3c), else a note: the source may defer it (item 3a).
    if (r33 && find_spr_avs(c, k) == k) hit(f, skedb ? 4 : 8, 0, 0);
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
    // An EPR level the Max PDP has no place for: 36 V up to 140 W, 48 V up to 180 W (R3.1 Table 10-9 note 4, R3.2 Table 3.5); only
    // against the SCEDB's EPR PDP (the AVS PDP field is the Present PDP, which may sit below it).
    for (std::size_t i = 7, n = count_of(e); i < n && epr_pdp_w; ++i)
        if (e.pdos[i].type == pd::PdoType::Fixed && ((e.pdos[i].max_mv >= 48000 && epr_pdp_w <= 180) || (e.pdos[i].max_mv >= 36000 && epr_pdp_w <= 140)))
            hit(f, 128, i + 1, volts(e.pdos[i]));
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
        if (got + 1000 <= t.max_mw || (t.max_ma < 5000 && !lim3 && got >= t.max_mw + 1000)) hit(f, 8, iavs + 1, round::mw_to_w(t.max_mw));
    }
}

// The presented cable: an offer above its current is a fail whatever revision the source speaks (the cable cannot carry it). The SPR
// objects of the live list, the AVS APDO's currents, the PPS APDOs and the EPR objects of the EPR list. An EPR flag on a cable that
// cannot take 5 A is a note (the source may offer EPR to a cable it cannot know). A cable not read (cable_unread): an offer over 3 A is
// the "cable not read" note instead, and the EPR flag says nothing (the source saw a cable the K2 did not read).
void cable_limit(const pd::SourceCaps& c, std::size_t k, const pd::SourceCaps* e, const CapsIn& in, std::array<CapsFind, kCapsChecks>& f) {
    const std::uint32_t lim = in.cable_unread ? 3000 : in.cable_ma;
    const auto offer = [&](std::size_t x, std::size_t i, std::uint32_t ma) {   // x: Check::PdpFixed + x
        if (ma > lim) hit_ma(f[x], in.cable_unread ? caps_unread_bit(Check(std::size_t(Check::PdpFixed) + x)) : x < 2 ? 32 : 64, i + 1, ma);
    };
    for (std::size_t i = 0; i < k; ++i) {
        const pd::Pdo& d = c.pdos[i];
        if (d.type == pd::PdoType::Fixed) offer(0, i, d.max_ma);
        else if (d.type == pd::PdoType::Pps) offer(2, i, d.max_ma);
        else if (is_spr_avs(d)) offer(1, i, std::max(avs_ma15(d.raw), avs_ma20(d.raw)));
    }
    // An EPR object over the cable fails only on the live EPR list: the source granted EPR mode over it. The list a source answers to an
    // EPR_Get_Source_Cap in SPR mode is information, nothing in it can be asked for (docs/features/PD_SPEC_RULES.md, cable rules).
    if (e && e->valid && (c.epr || in.cable_unread))
        for (std::size_t i = 7, n = count_of(*e); i < n; ++i)
            if (e->pdos[i].type == pd::PdoType::Fixed) offer(3, i, e->pdos[i].max_ma);
    if (epr_capable(c, k) && lim <= 3000 && !in.cable_unread) hit(f[3], 32, 0, 0);
}

const pd::SourceCaps* epr_list(const CapsIn& in) { return in.epr ? in.epr : in.caps && in.caps->epr ? in.caps : nullptr; }

}  // namespace
bool epr_caps_seen(const CapsIn& in) {
    const pd::SourceCaps* e = epr_list(in);
    return e && e->valid && !e->epr_partial && (e->epr || count_of(*e) > 7);
}

bool cable_matters(const pd::SourceCaps& c, std::uint8_t sce_w) {
    const LimitFind f = over_cable(c, 3000);
    return f.epr || f.pos || max_pdp_mw(c, sce_w) > 60000;
}

LimitFind over_cable(const pd::SourceCaps& c, std::uint32_t lim_ma) {
    LimitFind f;
    const std::size_t k = spr_count(c);
    f.epr = epr_capable(c, k);
    for (std::size_t i = 0; i < k; ++i) {
        const pd::Pdo& d = c.pdos[i];
        const std::uint32_t ma = is_spr_avs(d) ? std::max(avs_ma15(d.raw), avs_ma20(d.raw))
                               : d.type == pd::PdoType::Fixed || d.type == pd::PdoType::Pps ? d.max_ma : 0;
        if (ma > lim_ma && ma > f.ma) { f.pos = static_cast<std::uint8_t>(i + 1); f.ma = static_cast<std::uint16_t>(ma); }
    }
    return f;
}

CapsRules caps_rules(const CapsIn& in) {
    CapsRules r;
    // The PD Spec tool (a cable chosen) names its cells by rank and keeps the bit in lo (caps_named_lo); the charger test's Deep stage
    // keeps the lowest bit: its card forms carry no lo.
    r.named = in.cable_id != 0;
    const std::uint8_t heard = rev_code(in.rev);
    for (std::size_t i = 0; i < kCapsChecks; ++i) {
        const Check c = Check(std::size_t(Check::PdpFixed) + i);
        r.f[i].skip = Skip::NoData;
        r.f[i].sel = in.sel[i];
        if (!r.named) continue;
        for (const CapsWord& w : kCapsWords)
            if (w.check == c && caps_fails(w, heard)) r.f[i].fail |= w.bit;
        r.f[i].unread = in.cable_unasked && (c == Check::PdpFixed || c == Check::PdpEpr) ? kCapsUnasked : caps_unread_bit(c);
        r.f[i].soft = caps_soft(c) | kCapsNoSce;
    }
    const pd::SourceCaps* c = in.caps;
    if (!c || !c->valid) return r;
    const std::size_t k = spr_count(*c);
    // The Max PDP: Source_Capabilities_Extended's when read, else the largest SPR fixed PDO; the Present PDP: that PDO. SPR tables end at
    // 100 W.
    const std::uint32_t pmax = max_pdp_mw(*c, in.pdp_w);
    const std::uint32_t present = std::min(max_pdp_mw(*c, 0), pmax);
    r.pdp_w = static_cast<std::uint8_t>(round::mw_to_w(pmax));
    r.pdp_ext = in.pdp_w != 0;
    r.sce_lost = in.sce_lost && !r.pdp_ext && !in.epr_pdp_w;
    // A PD 3 source that never answered Get_Source_Cap_Extended (or refused it): no PDP, so no PDP rule is judged.
    const pd::SourceCaps* e = epr_list(in);
    for (CapsFind& f : r.f) f.skip = r.sce_lost ? Skip::NoSce : Skip::None;
    if (!r.sce_lost) {
        // The claim (claim_rev: the Revision answer, else the header's R2.0 / R3.0) picks each revision's form of a rule; with neither known
        // the strictest set stands (every finding a note then). R3.3's relaxed rules need a reported R3.3.
        const bool r33 = heard >= 0x33;
        const bool pre32 = in.rev.valid && heard < 0x32;
        const bool r30 = heard == 0x30;
        fixed_set(*c, k, pmax, present, epr_capable(*c, k), in.cable5, r33, pre32, r.pdp_ext ? std::min<std::uint32_t>(in.pdp_w, 100) : 0, r.f[0]);
        spr_avs(*c, k, pmax, present, r33, r.f[1]);
        pps(*c, k, pmax, present, in.cable5, in.cable_unread, r33, r30, in.skedb, r.f[2]);
        if (!epr_caps_seen(in)) r.f[3].skip = Skip::NoEpr;
        else epr_caps(*e, r.f[2].skip == Skip::None, in.epr_pdp_w, !in.cable5 && pmax > 60000 && !above_3a(*c) && !above_3a(*e), r.f[3]);
    }
    // The cable rules need no PDP: with the SCEDB lost they still judge, and a rule with no finding reads "no SCE".
    if (in.cable_id) cable_limit(*c, k, e && (r.sce_lost || !e->epr_partial) ? e : nullptr, in, r.f);
    if (in.cable_unasked && cable_matters(*c, in.pdp_w)) hit(r.f[r.f[0].bits & r.f[0].fail ? 3 : 0], kCapsUnasked, 0, 0);
    for (CapsFind& f : r.f)
        if (f.bits) f.skip = Skip::None;
    return r;
}

Meas caps_meas(const CapsRules& r, std::size_t i, const pd::Revision& rev) {
    const CapsFind& f = r.f[i];
    // A bit is a note when its word fails only from a revision the source did not report, or never (soft). Every bit a note: the
    // check passes as a note (value <= hi): kCapsNote below R3.2 or with a revision note, the soft bits alone otherwise. A judged bit: 0.
    const Check c = Check(std::size_t(Check::PdpFixed) + i);
    const std::int32_t soft = caps_soft(c);
    const std::uint8_t code = rev_code(rev);
    const auto [hard, notes] = caps_judge(c, code);
    // A hard bit (the cable limit) fails at every revision; the other findings read as notes below R3.2.
    const std::int32_t hi = (f.bits & hard) || (f.bits & ~notes) ? 0 : (code < 0x32 || (f.bits & ~soft)) ? std::max(kCapsNote, f.bits) : soft;
    return {f.bits, 0, std::int32_t(r.pdp_w) | (r.pdp_ext ? 0x100 : 0) | (r.named && f.named ? caps_named_lo(f.named) : 0), hi, f.a, f.b};
}

}  // namespace k2::pdspec
