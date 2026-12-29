// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, the plan: which levels a Source_Capabilities list gives the checks (pure, host-tested in tests/test_pdspec_plan.cpp).
//
// Fixed transitions: one walk through every ordered pair of fixed levels (up and down), starting and ending at 5 V, so each pair is
// measured exactly once and no unmeasured step sits between two measured ones (an Euler circuit of the complete directed graph).
// EPR fixed levels at or below the K2's monitor ceiling join the walk when the cable proof is there.
// Programmable windows (SPR PPS APDOs, then the SPR AVS APDO and, in a Deep run with the cable proof, the EPR AVS APDO), modelled on the USB-C Source Power Test Specification SPT.6 procedure
// (E.2.k): per step size, up from the window's minimum while a whole step fits, then the rest up to its maximum, and down the same way;
// then the two slams (minimum to maximum and back). PPS steps 20, 100 and 500 mV (the 20 mV pass in three windows by default, the
// whole range as an option), AVS (SPR and EPR) 100, 500 and 1000 mV.
#pragma once

#include <array>
#include <cstdint>

#include "k2/pd/pd.hpp"
#include "k2/pd/pd_ext.hpp"
#include "k2/pdspec/result.hpp"

namespace k2::pdspec {

inline constexpr std::size_t kMaxNodes = 8;                       // fixed levels in the walk (7 SPR + 1 EPR)
inline constexpr std::size_t kMaxWalk = kMaxNodes * (kMaxNodes - 1) + 1;
inline constexpr std::size_t kMaxApdos = 4;                       // SPR PPS APDOs kept for the keep-alive family
inline constexpr std::size_t kMaxProg = 4;                        // programmable windows swept: up to 4, the AVS ones (SPR, EPR) first kept
inline constexpr std::size_t kClasses = 4;                        // per window: three step sizes, then the slams
inline constexpr std::uint8_t kSlam = 3;                          // the class of the slams
inline constexpr std::uint8_t kWindowSteps = 10;                  // a 20 mV window: this many steps up, as many down
inline constexpr std::int32_t kMinSpanMv = 1000;                  // a window narrower than this is not swept
// The floor of a window: none on a K2 powered from the computer (the run refuses a K2 powered by the charger under test, and the
// passive detach rule only fires under 3.0 V, under every SPR PPS minimum). A caller that has to keep its own rail passes 5000.
inline constexpr std::int32_t kHostFloorMv = 0;
inline constexpr std::int32_t kPpsKaMv = 5000;                    // the PPS keep-alive check holds this level (inside the window)

enum class ProgKind : std::uint8_t { Pps, Avs };
// The step sizes of a kind, by class (the slams have none): PPS 20 / 100 / 500 mV (resolution, a middle step, vPpsSmallStep), SPR AVS
// 100 / 500 / 1000 mV (resolution, a middle step, vAvsSmallStep). Reference: docs/protocols/PD_PPS_AVS_SPEC_REFERENCE.md, sections 1.1 and 4.
constexpr std::int32_t step_mv(ProgKind k, std::uint8_t cls) {
    constexpr std::int32_t pps[3] = {20, 100, 500}, avs[3] = {100, 500, 1000};
    return cls >= kSlam ? 0 : k == ProgKind::Pps ? pps[cls] : avs[cls];
}
constexpr std::int32_t resolution_mv(ProgKind k) { return k == ProgKind::Pps ? 20 : 100; }

struct Prog {
    std::uint8_t pos = 0;           // the APDO's position
    ProgKind kind = ProgKind::Pps;
    std::int32_t lo = 0, hi = 0;    // the swept window (mV, on the kind's resolution)
};

struct Levels {
    std::array<std::uint8_t, kMaxNodes> fixed{};   // positions, ascending voltage, fixed[0] = the 5 V PDO
    std::uint8_t n_fixed = 0;
    std::uint8_t top_spr = 0;                       // the highest SPR fixed position
    std::uint8_t epr = 0;                           // the lowest EPR fixed position at or below the cap (0 = none usable)
    bool epr_offered = false;                       // EPR in PDO 1, or an EPR fixed level in the list
    std::array<std::uint8_t, kMaxApdos> pps{};      // SPR PPS positions with a swept window (the keep-alive family uses the first)
    std::uint8_t n_pps = 0;
    std::array<Prog, kMaxProg> prog{};              // the windows swept: PPS first (list order), then the SPR and the EPR AVS APDO
    std::uint8_t n_prog = 0;
    std::uint8_t n_avs = 0;                         // SPR AVS APDOs in the list (the caps note: PPS with or without AVS)
    std::uint8_t epr_ka = 0;                        // the EPR timeout's level: epr, else the EPR list's (epr_ka_level), not walked
};

// The EPR timeout's level when the live list is the SPR one (the run left EPR mode, or never entered it): the lowest EPR fixed level at
// or below the cap in the EPR list heard on this attach (its position, 0 = none). Not a walk node: only the keep-alive family stands on it.
inline std::uint8_t epr_ka_level(const pd::SourceCaps* el, std::uint32_t cap_mv) {
    std::uint8_t best = 0;
    const std::size_t n = el ? (el->num_pdos < el->pdos.size() ? el->num_pdos : el->pdos.size()) : 0;
    for (std::size_t i = 7; i < n; ++i) {
        const pd::Pdo& d = el->pdos[i];
        if (d.type == pd::PdoType::Fixed && d.max_mv && d.max_mv <= cap_mv && (best == 0 || d.max_mv < el->pdos[best - 1].max_mv))
            best = static_cast<std::uint8_t>(i + 1);
    }
    return best;
}

// The window of a programmable APDO: [max(min, floor), min(max, cap)], rounded inwards to the kind's resolution.
inline Prog prog_window(const pd::Pdo& d, std::uint8_t pos, std::uint32_t cap_mv, std::int32_t floor_mv) {
    Prog p;
    p.pos = pos;
    p.kind = d.type == pd::PdoType::Avs ? ProgKind::Avs : ProgKind::Pps;
    const std::int32_t r = resolution_mv(p.kind);
    const std::int32_t lo = d.min_mv > floor_mv ? d.min_mv : floor_mv;
    const std::int32_t hi = d.max_mv < std::int32_t(cap_mv) ? d.max_mv : std::int32_t(cap_mv);
    p.lo = (lo + r - 1) / r * r;
    p.hi = hi / r * r;
    return p;
}

// cap_mv: the monitor ceiling; epr_proof: the cable proof EPR levels need. EPR levels above the cap are left out. floor_mv: the lowest
// programmable level asked for (kHostFloorMv on a K2 powered from the computer). epr_avs: the EPR AVS APDO a Deep run met at position
// epr_pos (the live list is the SPR one once the run left EPR mode): a window too, with the cable proof (the sink enters EPR mode for
// its Request).
inline Levels scan(const pd::SourceCaps& caps, std::uint32_t cap_mv, bool epr_proof, std::int32_t floor_mv = kHostFloorMv,
                   const pd::Pdo* epr_avs = nullptr, std::uint8_t epr_pos = 0) {
    Levels L;
    if (!caps.valid) return L;
    const std::size_t n = caps.num_pdos < caps.pdos.size() ? caps.num_pdos : caps.pdos.size();
    if (n > 0 && caps.pdos[0].type == pd::PdoType::Fixed && (caps.pdos[0].raw >> 23 & 1)) L.epr_offered = true;
    for (std::size_t i = 0; i < n; ++i) {
        const pd::Pdo& d = caps.pdos[i];
        const auto pos = std::uint8_t(i + 1);
        if (d.type == pd::PdoType::Fixed && d.max_mv <= cap_mv) {
            if (pos <= 7) {
                if (L.n_fixed < kMaxNodes - 1) {
                    std::size_t k = L.n_fixed++;
                    while (k > 0 && caps.pdos[L.fixed[k - 1] - 1].max_mv > d.max_mv) { L.fixed[k] = L.fixed[k - 1]; --k; }
                    L.fixed[k] = pos;
                }
                if (L.top_spr == 0 || d.max_mv >= caps.pdos[L.top_spr - 1].max_mv) L.top_spr = pos;
            } else {
                L.epr_offered = true;
                if (epr_proof && (L.epr == 0 || d.max_mv < caps.pdos[L.epr - 1].max_mv)) L.epr = pos;
            }
        } else if (d.type == pd::PdoType::Fixed && pos >= 8) {
            L.epr_offered = true;
        } else if (d.type == pd::PdoType::Pps && pos <= 7 && L.n_pps < kMaxApdos) {
            const Prog p = prog_window(d, pos, cap_mv, floor_mv);
            if (p.hi - p.lo >= kMinSpanMv) {
                L.pps[L.n_pps++] = pos;
                if (L.n_prog < kMaxProg) L.prog[L.n_prog++] = p;
            }
        } else if (d.type == pd::PdoType::Avs && pos <= 7) {
            ++L.n_avs;
        }
    }
    // The SPR AVS APDO, then the EPR one, after the PPS windows: the last PPS windows give their slots up when every slot is taken.
    std::array<Prog, 2> av{};
    std::size_t n_av = 0;
    for (std::size_t i = 0; i < n && i < 7; ++i) {
        const pd::Pdo& d = caps.pdos[i];
        if (d.type != pd::PdoType::Avs) continue;
        const Prog p = prog_window(d, std::uint8_t(i + 1), cap_mv, floor_mv);
        if (p.hi - p.lo < kMinSpanMv) continue;
        av[n_av++] = p;
        break;
    }
    if (epr_avs && epr_proof && epr_pos >= 8 && epr_avs->type == pd::PdoType::Avs) {
        const Prog p = prog_window(*epr_avs, epr_pos, cap_mv, floor_mv);
        if (p.hi - p.lo >= kMinSpanMv) av[n_av++] = p;
    }
    if (L.n_prog + n_av > kMaxProg) L.n_prog = static_cast<std::uint8_t>(kMaxProg - n_av);
    for (std::size_t k = 0; k < n_av; ++k) L.prog[L.n_prog++] = av[k];
    if (L.epr) L.fixed[L.n_fixed++] = L.epr;   // the EPR level is the walk's highest node
    return L;
}

// The caps note (advisory): which programmable APDOs the SPR list carries, whatever the ceiling.
inline CapsNote caps_note(const pd::SourceCaps& caps) {
    bool pps = false, avs = false;
    const std::size_t n = caps.num_pdos < caps.pdos.size() ? caps.num_pdos : caps.pdos.size();
    for (std::size_t i = 0; i < n && i < 7; ++i) {
        if (caps.pdos[i].type == pd::PdoType::Pps) pps = true;
        if (caps.pdos[i].type == pd::PdoType::Avs) avs = true;
    }
    return pps ? (avs ? CapsNote::PpsAvs : CapsNote::PpsNoAvs) : avs ? CapsNote::AvsOnly : CapsNote::None;
}

// ---- the PDO order (Check::PdoOrder) -------------------------------------------------------------------------------------------
struct Order {
    std::int32_t bits = 0;   // kOrd* (result.hpp)
    std::uint8_t pos = 0;    // the PDO the first judged finding names (else the note's SPR AVS APDO), 1-based; 0 = none
};
namespace detail {
// The SPR type order: fixed, battery, variable, the SPR AVS APDO, PPS; anything else (an EPR AVS APDO, a reserved type, a zero object) 5.
constexpr int spr_rank(const pd::Pdo& d) {
    switch (d.type) {
        case pd::PdoType::Fixed: return 0;
        case pd::PdoType::Battery: return 1;
        case pd::PdoType::Variable: return 2;
        case pd::PdoType::Avs: return (d.raw >> 28) == 0xE ? 3 : 5;
        case pd::PdoType::Pps: return 4;
        default: return 5;
    }
}
constexpr bool epr_only(const pd::Pdo& d) {
    return (d.type == pd::PdoType::Fixed && d.max_mv > 20000) || (d.type == pd::PdoType::Avs && (d.raw >> 28) == 0xD);
}
// The voltage a type is ordered by: fixed and PPS by their maximum, battery and variable by their minimum.
constexpr std::uint16_t order_mv(const pd::Pdo& d) {
    return d.type == pd::PdoType::Battery || d.type == pd::PdoType::Variable ? d.min_mv : d.max_mv;
}
struct OrderAcc {
    Order o;
    std::uint8_t note = 0;
    void hit(std::int32_t bit, std::size_t i) {
        o.bits |= bit;
        std::uint8_t& p = bit == kOrdAvsPps ? note : o.pos;
        if (!p) p = static_cast<std::uint8_t>(i + 1);
    }
};
// The SPR objects p[0..n) (6.4.1.1).
inline void order_spr(const pd::Pdo* p, std::size_t n, OrderAcc& acc) {
    int top = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const pd::Pdo& d = p[i];
        const int r = spr_rank(d);
        if (i == 0) {
            if (r != 0 || d.max_mv != 5000) acc.hit(kOrdFirst, 0);
            top = r;
            continue;
        }
        if (r == 5) { acc.hit(kOrdType, i); continue; }
        if (r < top) acc.hit(r == 3 && top == 4 ? kOrdAvsPps : kOrdType, i);
        else top = r;
        for (std::size_t j = i; j-- > 0;) {
            if (spr_rank(p[j]) != r) continue;
            if (r == 3 || (p[j].min_mv == d.min_mv && p[j].max_mv == d.max_mv)) acc.hit(kOrdDup, i);
            else if (order_mv(d) < order_mv(p[j]) && j + 1 == i) acc.hit(kOrdVolt, i);
        }
    }
}
// The EPR list (6.5.18): positions 1..7 the SPR objects then zeros, from 8 fixed levels above 20 V ascending, then one EPR AVS APDO.
// R3.3 (r33): an EPR source may offer no EPR object at all (20 V only, 3.2.5.3); then padding is optional and no EPR AVS is due.
inline void order_epr(const pd::SourceCaps& e, std::size_t n, OrderAcc& acc, bool r33) {
    if (r33) {
        bool any = false;
        for (std::size_t i = 0; i < n; ++i) any = any || (e.pdos[i].raw && (i >= 7 || epr_only(e.pdos[i])));
        if (!any) return;
    }
    bool fill = false;
    for (std::size_t i = 0; i < n && i < 7; ++i) {
        if (e.pdos[i].raw == 0) fill = true;
        else if (fill || epr_only(e.pdos[i])) { acc.hit(kOrdEpr, i); fill = true; }
    }
    std::uint16_t last = 20000;
    bool avs = false;
    for (std::size_t i = 7; i < n; ++i) {
        const pd::Pdo& d = e.pdos[i];
        if (!avs && d.type == pd::PdoType::Fixed && d.max_mv > last) last = d.max_mv;
        else if (!avs && epr_only(d) && d.type == pd::PdoType::Avs) avs = true;
        else acc.hit(kOrdEpr, i);
    }
    if (!avs) acc.hit(kOrdEpr, n > 7 ? n - 1 : 7);
}
// One list: its SPR part, and when it is a whole EPR list its EPR layout.
inline void order_list(const pd::SourceCaps& c, OrderAcc& acc, bool r33) {
    if (!c.valid || c.epr_partial) return;
    const std::size_t n = c.num_pdos < c.pdos.size() ? c.num_pdos : c.pdos.size();
    const bool epr = c.epr || n > 7;   // more than 7 objects: an EPR list, whatever built it
    std::size_t k = n;
    if (epr) {
        k = 0;
        while (k < n && k < 7 && c.pdos[k].raw && !epr_only(c.pdos[k])) ++k;
    }
    order_spr(c.pdos.data(), k, acc);
    if (epr) order_epr(c, n, acc, r33);
}
}  // namespace detail

// The SPR objects of a list: all of an SPR list, the leading SPR part of an EPR one (as pdo_order reads it).
constexpr std::size_t spr_count(const pd::SourceCaps& c) {
    const std::size_t n = c.num_pdos < c.pdos.size() ? c.num_pdos : c.pdos.size();
    if (!c.epr && n <= 7) return n;
    std::size_t k = 0;
    while (k < n && k < 7 && c.pdos[k].raw && !detail::epr_only(c.pdos[k])) ++k;
    return k;
}
// The Max PDP the caps rules use (mW): Source_Capabilities_Extended's (sce_w, 0 = not read), else the largest SPR fixed PDO up to 20 V;
// SPR tables end at 100 W. The remote's offers (GET_PDOS) report the same number.
constexpr std::uint32_t max_pdp_mw(const pd::SourceCaps& c, std::uint8_t sce_w) {
    std::uint32_t present = 0;
    for (std::size_t i = 0, k = spr_count(c); i < k; ++i)
        if (c.pdos[i].type == pd::PdoType::Fixed && c.pdos[i].max_mv <= 20000 && c.pdos[i].max_mw > present) present = c.pdos[i].max_mw;
    const std::uint32_t p = sce_w ? sce_w * 1000u : present;
    return p < 100000 ? p : 100000;
}

// The PDO order of the live list and, when one was heard whole, the EPR list beside it (the informational EPR_Get_Source_Cap answer).
// r33: the source reported R3.3 or later (the rules it relaxed apply).
inline Order pdo_order(const pd::SourceCaps& caps, const pd::SourceCaps* epr = nullptr, bool r33 = false) {
    detail::OrderAcc acc;
    detail::order_list(caps, acc, r33);
    if (epr && epr != &caps && epr->epr) detail::order_list(*epr, acc, r33);
    Order o = acc.o;
    if (!o.pos) o.pos = acc.note;
    return o;
}
// The Revision answer as a code (major << 4 | minor, e.g. 0x33); none with no Revision heard.
[[gnu::noinline]] constexpr std::uint8_t rev_code(const pd::Revision& r, std::uint8_t none = 0) {
    return static_cast<std::uint8_t>(r.valid ? (r.rev_major << 4 | (r.rev_minor & 15)) : none);
}
// The source reported at least revision code; false with no Revision heard.
constexpr bool rev_at_least(const pd::Revision& r, std::uint8_t code) { return rev_code(r) >= code; }
// The claim (claim_of): the Revision answer, else the header's claim (header_claim; 0 = not known), raised to R3.1 by an EPR list.
constexpr std::uint8_t claim_code(const pd::Revision& r, std::uint8_t header, bool epr) {
    const std::uint8_t code = rev_code(r, header);
    return epr && code < kEprClaim ? kEprClaim : code;
}
// The check's measurement: the bits, hi = the bits that stay a note at the revision claimed (kOrdWords), a = the PDO, b = the Revision
// the source reported (major << 4 | minor; 0 = no answer), lo = the header's claim | kClaimEpr when an EPR list was read.
inline Meas order_meas(const Order& o, const pd::Revision& r, std::uint8_t header = 0, bool epr = false) {
    return {o.bits, 0, header | (epr ? kClaimEpr : 0), o.bits & ~order_fail_bits(claim_code(r, header, epr)), o.pos, rev_code(r)};
}
// The claim as a Revision (caps_rules, caps_meas): claim_code, minor and all (not valid when nothing is known).
constexpr pd::Revision claim_rev(const pd::Revision& r, std::uint8_t header, bool epr = false) {
    const std::uint8_t code = claim_code(r, header, epr);
    if (code == rev_code(r)) return r;
    pd::Revision c;
    c.valid = true; c.rev_major = static_cast<std::uint8_t>(code >> 4); c.rev_minor = static_cast<std::uint8_t>(code & 15);
    return c;
}

// ---- the caps power rules (Check::PdpFixed .. PdpEpr; out of line in caps_rules.cpp) --------------------------------------------
// What the rules read: the live list, the EPR list heard whole (nullptr = none), Source_Capabilities_Extended's SPR and EPR PDP (0 = not
// read), whether the source saw a 5 A cable (a physical e-marker or an armed spoof that says 5 A; false = none read or one that says 3 A:
// with every offer at 3 A and a PDP over 60 W the EPR rules then judge a 3 A cable, USB PD R3.2 3.2.2 item 2a), the revision the source claims (claim_rev; not
// valid = not known: the strict superset, every finding a note) and whether the live list came after the K2 sent its Sink_Capabilities_Extended.
struct CapsIn {
    const pd::SourceCaps* caps = nullptr;
    const pd::SourceCaps* epr = nullptr;
    std::uint8_t pdp_w = 0, epr_pdp_w = 0;
    bool cable5 = false;
    pd::Revision rev{};
    bool skedb = false;
    bool sce_lost = false;   // the SCEDB was asked for and never came: pdp_w / epr_pdp_w are 0 for that, not because the source has none
    // The presented cable (the Env's cable choice; cable_id 0 = none chosen, no cable rule): the limit its e-marker states and whether
    // it is EPR-rated. An offer above the limit is a fail at every revision, an EPR flag on a cable without 5 A a note.
    std::uint8_t cable_id = 0;
    std::uint16_t cable_ma = 3000;
    bool cable_epr = false;
    // Cable Off (or a refused spoof) with no cable read on this attach: the source saw a cable the K2 did not read. An offer over 3 A is
    // then the "cable not read" note (caps_unread_bit), never "over cable", and no 3 A cable is assumed where it would fail an offer.
    bool cable_unread = false;
    bool cable_unasked = false;   // Cable::unasked: the source never asked the presented cable (kCapsUnasked)
    // Per-check selected finding bits (default: all bits). Unselected bits are ignored inside caps_rules() so f.a/f.b never latch
    // from a masked-out lower bit.
    std::array<std::uint16_t, kCapsChecks> sel = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
};
// One rule family's finding: the kCapsWords bits, the PDO the first one names (0 = none: a missing PDO) and the value it wants
// (kCapsWords unit); skip != None = the family does not apply (no AVS, no PPS, no EPR list).
struct CapsFind {
    std::int32_t bits = 0;
    std::uint8_t a = 0, b = 0;   // the named bit's
    Skip skip = Skip::None;
    std::int32_t named = 0;      // the bit a / b belong to (caps_meas keeps it in lo: caps_named_lo)
    // CapsRules::named: the naming ranks (a fail at the claim, then the cable-not-read note, then a judged bit, then the soft bits);
    // all 0 (the charger test's Deep stage): the lowest bit names the cell, as before.
    std::int32_t fail = 0, unread = 0, soft = 0;
    std::uint16_t sel = 0xFFFF;   // CapsIn::sel of the check
};
struct CapsRules {
    std::array<CapsFind, kCapsChecks> f{};   // by Check::PdpFixed + i
    std::uint8_t pdp_w = 0;                  // the Max PDP the rules used (SPR, at most 100 W)
    bool pdp_ext = false;                    // ... from Source_Capabilities_Extended (else the largest SPR fixed PDO)
    bool sce_lost = false;                   // ... the SCEDB was asked for and never came (CapsIn::sce_lost): the four rules skip, "no SCE"
    bool named = false;                      // the PD Spec tool's runs: a / b by rank, the named bit kept in lo (caps_named_lo)
    bool any() const { for (const CapsFind& x : f) if (x.bits) return true; return false; }
};
CapsRules caps_rules(const CapsIn& in);
// EPR capable, a PDP over 60 W or an offer over 3 A. A simple charger (false) has no use for the cable's rating: not asking it is fine.
bool cable_matters(const pd::SourceCaps& c, std::uint8_t sce_w);
// The highest SPR offer (fixed, PPS, SPR AVS) above lim_ma (pos 0 = none), and whether PDO 1 flags EPR (Check::CableLimit).
struct LimitFind { std::uint8_t pos = 0; bool epr = false; std::uint16_t ma = 0; };
LimitFind over_cable(const pd::SourceCaps& c, std::uint32_t lim_ma);
// An EPR list was heard whole (the EPR caps rule judges it): the claim is R3.1 at least.
bool epr_caps_seen(const CapsIn& in);
// The check's measurement: lo = the PDP | 0x100 when it came from Source_Capabilities_Extended,
// hi = kCapsNote when every bit set is a note (a word whose revision is above the claim, rev), the soft bits alone (on R3.2+), else 0.
Meas caps_meas(const CapsRules& r, std::size_t i, const pd::Revision& rev);

// The walk: node indices into Levels::fixed. Every ordered pair (a, b), a != b, appears exactly once as consecutive entries; the walk
// starts and ends at node 0 (5 V). Length n*(n-1)+1, or 0 with fewer than two nodes. Hierholzer's algorithm on fixed arrays.
struct Walk {
    std::array<std::uint8_t, kMaxWalk> node{};
    std::uint8_t len = 0;
};

inline Walk make_walk(std::uint8_t n) {
    Walk w;
    if (n < 2 || n > kMaxNodes) return w;
    std::array<std::uint8_t, kMaxNodes> next{};     // per node: the next out-edge target to use (skipping itself)
    std::array<std::uint8_t, kMaxWalk> stack{};
    std::size_t sp = 0;
    stack[sp++] = 0;
    std::array<std::uint8_t, kMaxWalk> out{};
    std::size_t no = 0;
    while (sp > 0) {
        const std::uint8_t v = stack[sp - 1];
        if (next[v] == v) ++next[v];
        if (next[v] < n) {
            const std::uint8_t u = next[v]++;
            if (next[v] == v) ++next[v];
            stack[sp++] = u;
        } else {
            out[no++] = v;
            --sp;
        }
    }
    // Hierholzer emits the circuit in reverse.
    for (std::size_t i = 0; i < no; ++i) w.node[i] = out[no - 1 - i];
    w.len = std::uint8_t(no);
    return w;
}

// One move of a sweep: the level to ask for and whether it is a measured step (false: a move between two 20 mV zones).
struct Move {
    std::int32_t mv = 0;
    bool measured = false;
};

// The 20 mV PPS pass: Zones (the default: the part's start, middle and top 10-step windows, the APDO's top 2 V and +-200 mV around 9,
// 12, 15 and 20 V, where phones sit and chargers switch ranges), Full (the whole range, --pps-full) or Phone (the Zones plus 6.6-11 V and
// 13.6-21 V, the bands phones ask for). The 100 / 500 mV passes and the slams cover the whole window in every preset.
enum class Fine : std::uint8_t { Zones, Full, Phone };
inline constexpr std::size_t kMaxZones = 8;
inline constexpr std::int32_t kTopFineMv = 2000;                  // the APDO's top this wide runs at 20 mV (Zones)
inline constexpr std::int32_t kAroundMv = 200;                    // ... and this far either side of each kFineAt level
inline constexpr std::array<std::int32_t, 4> kFineAt{9000, 12000, 15000, 20000};
inline constexpr std::array<std::int32_t, 4> kPhoneBands{6600, 11000, 13600, 21000};   // lo, hi pairs

// The 20 mV stretches of a pass, ascending and apart: a stretch that touches or overlaps another (within one step) joins it.
struct Zones {
    std::array<std::uint16_t, kMaxZones> a{}, b{};
    std::uint8_t n = 0;
    // [lo, hi] clipped to [w_lo, w_hi] on the step grid; under two steps after the clip it adds nothing.
    constexpr void add(std::int32_t lo, std::int32_t hi, std::int32_t w_lo, std::int32_t w_hi, std::int32_t step) {
        lo = lo < w_lo ? w_lo : lo / step * step;
        hi = hi > w_hi ? w_hi : (hi + step - 1) / step * step;
        if (hi - lo < 2 * step) return;
        std::size_t k = 0;
        while (k < n && b[k] + step < lo) ++k;               // the first zone that does not end before this one starts
        std::size_t j = k;
        while (j < n && a[j] <= hi + step) {                 // every zone it touches joins it
            if (a[j] < lo) lo = a[j];
            if (b[j] > hi) hi = b[j];
            ++j;
        }
        const std::size_t gone = j - k;
        if (gone == 0 && n == kMaxZones) return;             // never with the presets (7 stretches at most)
        if (gone == 0) {
            for (std::size_t i = n; i > k; --i) { a[i] = a[i - 1]; b[i] = b[i - 1]; }
            ++n;
        } else {
            for (std::size_t i = j; i < n; ++i) { a[i - gone + 1] = a[i]; b[i - gone + 1] = b[i]; }
            n = static_cast<std::uint8_t>(n - gone + 1);
        }
        a[k] = static_cast<std::uint16_t>(lo);
        b[k] = static_cast<std::uint16_t>(hi);
    }
};

// One pass over a range (pure, no buffer): next() hands out the moves in order, starting from the range's minimum (the caller is
// there before the pass) and ending back at it. With zones the pass goes up through them in order and down through them in reverse,
// a setup move (not measured) into each; the last one ends with a setup move back to the minimum.
class Sweep {
public:
    Sweep() = default;
    Sweep(std::int32_t lo, std::int32_t hi, std::int32_t step, const Zones& z = {})
        : lo_(lo), hi_(hi), step_(step), cur_(lo), half_(0), z_(z) {}
    // half(): 0 while the moves go up, 1 once they come down, 2 when the pass is over.
    std::uint8_t half() const { return half_; }
    bool next(Move& m) {
        if (step_ == 0) {   // the slams: the maximum, then the minimum
            if (half_ >= 2) return false;
            m = {half_ == 0 ? hi_ : lo_, true};
            ++half_;
            return true;
        }
        if (!z_.n) {
            if (half_ == 0) {
                if (cur_ < hi_) { cur_ = cur_ + step_ <= hi_ ? cur_ + step_ : hi_; m = {cur_, true}; return true; }
                half_ = 1;
            }
            if (half_ == 1 && cur_ > lo_) { cur_ = cur_ - step_ >= lo_ ? cur_ - step_ : lo_; m = {cur_, true}; return true; }
            half_ = 2;
            return false;
        }
        while (half_ < 2) {
            if (win_ >= z_.n) {
                win_ = 0;
                in_ = false;
                if (++half_ < 2) continue;
                if (cur_ != lo_) { cur_ = lo_; m = {cur_, false}; return true; }
                return false;
            }
            const std::size_t zi = half_ == 0 ? win_ : z_.n - 1u - win_;
            const std::int32_t start = half_ == 0 ? z_.a[zi] : z_.b[zi], end = half_ == 0 ? z_.b[zi] : z_.a[zi];
            if (!in_) {
                in_ = true;
                if (cur_ != start) { cur_ = start; m = {cur_, false}; return true; }
            }
            if (cur_ != end) {
                cur_ = half_ == 0 ? (cur_ + step_ < end ? cur_ + step_ : end) : (cur_ - step_ > end ? cur_ - step_ : end);
                m = {cur_, true};
                return true;
            }
            ++win_;
            in_ = false;
        }
        return false;
    }

    bool windowed() const { return z_.n != 0; }   // 20 mV zones with unmeasured moves between them: no one upward pass

private:
    std::int32_t lo_ = 0, hi_ = 0, step_ = 0, cur_ = 0;
    std::uint8_t half_ = 2, win_ = 0;
    bool in_ = false;
    Zones z_{};
};

// The part of a window a pass covers: the whole of it, or for an APDO that starts under 5 V its part from 5 V up (Main) and, after
// every pass of that, its part under 5 V (Sub); the slams always span the whole window, last.
inline constexpr std::int32_t kSubFiveMv = 5000;
enum class Part : std::uint8_t { Whole, Main, Sub };
constexpr bool split5(const Prog& p) { return p.lo < kSubFiveMv && p.hi > kSubFiveMv; }
constexpr std::int32_t part_lo(const Prog& p, Part t) { return t == Part::Main ? kSubFiveMv : p.lo; }
constexpr std::int32_t part_hi(const Prog& p, Part t) { return t == Part::Sub ? kSubFiveMv : p.hi; }
// The passes of a window in order: (class, part). A whole window: classes 0..3. A split one: 0..2 Main, 0..2 Sub, then the slams.
inline constexpr std::uint8_t kMaxWindowPasses = 7;
constexpr std::uint8_t window_passes(const Prog& p) { return split5(p) ? 7 : kClasses; }
struct PassStep { std::uint8_t cls; Part part; };
constexpr PassStep pass_step(const Prog& p, std::uint8_t i) {
    if (!split5(p)) return {i, Part::Whole};
    if (i >= 6) return {kSlam, Part::Whole};
    return {static_cast<std::uint8_t>(i % 3), i < 3 ? Part::Main : Part::Sub};
}

// The 20 mV zones of a part [lo, hi] of window p (Fine::Zones / Phone); none (the whole part) when the part is too narrow for three
// 10-step windows or the preset is Full.
inline Zones fine_zones(const Prog& p, std::int32_t lo, std::int32_t hi, Fine fine, std::int32_t step) {
    Zones z;
    const std::int32_t span = kWindowSteps * step;
    if (fine == Fine::Full || hi - lo < 3 * span) return z;
    if (fine == Fine::Phone)   // the bands on top of the zones (the top 2 V is where folds start): 7 stretches at most
        for (std::size_t i = 0; i < kPhoneBands.size(); i += 2) z.add(kPhoneBands[i], kPhoneBands[i + 1], lo, hi, step);
    const std::int32_t mid = ((lo + hi) / 2 - span / 2) / step * step;
    z.add(lo, lo + span, lo, hi, step);
    z.add(mid, mid + span, lo, hi, step);
    z.add(hi - span, hi, lo, hi, step);
    z.add(p.hi - kTopFineMv, p.hi, lo, hi, step);
    for (const std::int32_t at : kFineAt) z.add(at - kAroundMv, at + kAroundMv, lo, hi, step);
    return z;
}

// The pass of class cls over part t of window p. The 20 mV PPS pass runs in zones unless the preset asks for the whole range (or the
// part is too narrow for three windows).
inline Sweep make_sweep(const Prog& p, std::uint8_t cls, Fine fine, Part t = Part::Whole) {
    const std::int32_t step = step_mv(p.kind, cls);
    const std::int32_t lo = part_lo(p, t), hi = part_hi(p, t);
    if (p.kind != ProgKind::Pps || cls != 0) return Sweep(lo, hi, step);
    return Sweep(lo, hi, step, fine_zones(p, lo, hi, fine, step));
}

// How many measured moves a pass / the whole family makes: a run's time budget is about this many capture windows.
inline std::uint32_t measured_moves(Sweep s) {
    std::uint32_t n = 0;
    Move m;
    while (s.next(m)) n += m.measured;
    return n;
}
inline std::uint32_t window_moves(const Prog& p, Fine fine) {
    std::uint32_t n = 0;
    for (std::uint8_t i = 0; i < window_passes(p); ++i) {
        const PassStep s = pass_step(p, i);
        n += measured_moves(make_sweep(p, s.cls, fine, s.part));
    }
    return n;
}
inline std::uint32_t family_moves(const Levels& L, Fine fine) {
    std::uint32_t n = 0;
    for (std::size_t w = 0; w < L.n_prog; ++w) n += window_moves(L.prog[w], fine);
    return n;
}

}  // namespace k2::pdspec
