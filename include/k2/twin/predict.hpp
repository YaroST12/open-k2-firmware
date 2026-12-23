// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Device twin prediction, pure logic (host-tested in tests/test_twin_predict.cpp): given a twin (a device's sink PDOs, optionally
// its sniffed Request) and a charger's Source_Capabilities, which contract would that device end up in, and what holds it there.
//
// SELECTION POLICY. Each rule has a test of the same number in tests/test_twin_predict.cpp.
//  1. A fixed source PDO is usable when the twin has a fixed sink PDO at the same voltage. (A sink's Sink_Capabilities list the
//     voltages it can run on; the K2 does not guess that a device with a 5 V and a PPS entry would also take 9 V.) A Variable or
//     Battery sink PDO declares a voltage RANGE the device runs on: a fixed source level inside it is usable too, the current
//     being the PDO's operational current (Variable) or its power over the level's voltage (Battery). Both, a PPS APDO and the
//     sniffed Request count toward what the device wants (want_mw: the laptop with a 5 V 3 A level and a 5-20 V 3.25 A Variable
//     entry wants 65 W, not 15 W).
//  2. Its current is min(the source PDO's maximum, the twin's operational current at that voltage): the 10 mA field of the
//     sink PDO, the current the device says it needs there (USB PD 3.1 6.4.1.3.1). Never more than the charger advertises.
//  3. A programmable (PPS) source PDO is usable against each PPS APDO of the twin whose voltage range overlaps it; the voltage is
//     the top of the overlap, the current min(source, twin) as in rule 2, the power voltage x current.
//  3b. An AVS source PDO (SPR AVS 9-15/20 V, EPR AVS 15-48 V) is usable against each AVS sink PDO of the SAME class (SPR with SPR,
//     EPR with EPR; the twin's EPR words are twin.hpp epr[]) whose range overlaps it, as rule 3: the voltage is the top of the
//     overlap, the current min(source, twin) at that voltage (SPR: the APDO's 15 V / 20 V current field; EPR: its PDP over the
//     voltage, at most 5 A), the power voltage x current. A fixed source level above 20 V (EPR fixed) takes the twin's EPR fixed
//     word of the same voltage, rule 1.
//  3c. EPR (any level above 20 V) needs all three: the charger lists it (its EPR list, positions 8..: the live list when it is the
//     EPR one, else the informational EPR_Get_Source_Cap list the caller passes), the twin has the matching EPR sink word, and a
//     cable known to carry it (Facts::cable_mv at the level: an unknown cable never gets EPR; a cable at 20 V or less refuses it).
//     It holds for rule 7's seen EPR Request too: on such a cable the policy answers instead.
//  4. Kind first, then power. A programmable level above 5 V (PPS, SPR AVS or EPR AVS: one group, the device ranges over a
//     window) beats every fixed level whatever the power: a device that lists a PPS or AVS APDO takes it (direct charge), so a
//     range that overlaps the twin's wins even against a fixed level of more watts. Fixed and EPR fixed levels rank together.
//     Inside a group the highest power wins, then the higher voltage (less current in the cable), then the lower position: AVS
//     against PPS is settled by power alone (an AVS range runs higher and carries more watts; at equal watts the higher voltage
//     wins), because the twin declared both and the charger can only serve what it lists. A PPS answer is
//     a RANGE, not an operating point: its voltage is the top of the overlap and its power the most the device could be given
//     ("PPS, up to 33W"); the device picks its own voltage inside the range (a direct-charge phone runs ~8-9 V). The live proof
//     asks for that top. A PPS range that tops out at 5 V is no step up and ranks with the 5 V level.
//  5. Nothing above 5 V usable: the contract is the 5 V PDO (Kind::FiveV). The RDO then carries Capability Mismatch when the
//     twin's sink PDO 1 has Higher Capability set: the device said it needs more than vSafe5V.
//  6. No usable result (no valid source list, no sink PDOs and no sniffed Request, a first sink PDO that is not 5 V): Kind::None.
//     A twin made from a sniffed Request alone (no sink PDOs) answers by rule 7 only.
//  7. A sniffed Request wins over rules 4, 5 and 11 when the new list has a PDO of the same shape as the one the device asked from
//     (fixed: the same voltage; PPS: a range that contains the voltage it asked for), flagged `observed`. Its current is what the
//     device asked for when it asked for LESS than that PDO then offered (that is its real need); when it asked for everything
//     (it took all it was given) the current is the larger of the Request and the sink PDO, so a weak first charger does not
//     cap the prediction on a stronger one. Positions are never compared: a charger lists its levels in its own order.
//  8. Never more than the charger advertises, and never more than a known cable carries: Facts::cable_ma / cable_mv clip every
//     level (0 = cable unknown). The K2's own monitor ceiling is the live proof's business (it refuses a level above it), not
//     the prediction's: an SPR twin never asks above 21 V.
//  9. Capability Mismatch (Outcome::mismatch) is the offer being below the twin's declared need: the source's current (after the
//     cable) is below the need at that voltage, or rule 5.
// 10. Limiter, in this order. The contract meets what the device wants (the best power of its own sink PDOs; for an observed
//     Request, what it asked for): `Device` when the charger advertises more than the contract (the device takes no more), `None`
//     ("full") when it advertises no more. Otherwise `Cable` when a known cable clipped the contract or the offer looks held down by
//     the cable the charger read (rdintent::offer_held_by_cable: its own power claim, else the 20 V / 3.00 A signature) AND a better
//     cable could remove the shortfall (detail::cable_may_help: a listed level of the twin, at the current the twin needs there, would beat the
//     contract; or a level of the twin that the charger lists is held back by a cable not known to carry it), else `Charger`. A level the charger does not
//     list (an SPR AVS APDO, a 12 V level) is the charger's, never the cable's (2026-12-21: a PPS 33 W contract of an AVS phone said
//     "limited by the cable" on a charger with no SPR AVS).
// 11. A learned kind preference (Twin::pref) replaces rule 4's default: a twin whose last sniff saw it take a fixed level above 5 V
//     while a PPS range was offered ranks fixed above 5 V before PPS (it still falls back to the other kind when its own has no
//     usable level); a twin that took PPS with fixed levels on offer, and a twin never seen choosing, rank PPS first. A twin that
//     took AVS (SPR or EPR) while fixed or PPS levels were on offer ranks its AVS levels above PPS and fixed (pref Avs); a pref
//     Fixed moves EPR fixed with the fixed levels. It applies to any charger, not only an exact-shape match; rule 7's exact-shape
//     Request still wins when it applies. A learned pref overrides rule 4's power order.
// 12. AVS ordering caution (Outcome::avs_late): the charger lists an SPR AVS APDO after a PPS APDO (USB PD R3.2 6.4.1.1 order:
//     fixed, battery, variable, SPR AVS, then PPS: PD Spec's pdo_order, kOrdAvsPps) and the twin wants AVS (a pref Avs, an SPR AVS
//     sink word, or a sniffed AVS Request). The prediction still states its result; the flag says the device may not use the AVS
//     level at that charger. Reported by users for newer phones, not verified on a device.
//
// WHERE THIS DEVIATES FROM THE SPEC. USB PD lets a sink Request any source PDO that meets its needs, and real sinks do not
// stay inside their own Sink_Capabilities (a phone with a PPS APDO may take a 9 V fixed level it did not list; a laptop may
// request below its listed current). The policy above is the conservative reading of what the device declared; rule 7 is the
// correction from what it actually did. Two more deviations are deliberate: rule 4 puts PPS before power (the OnePlus 15, with a
// PPS APDO among its sink PDOs, always takes PPS even when a fixed level offers more watts), and a PPS prediction is "up to" its
// top-of-overlap power, not the point the device settles on. Rule 11 is the per-device correction from a sniff that saw it choose.
// Not modelled: Variable and Battery PDOs on the CHARGER's side (the twin's are, rule 1), the SPR AVS level in EPR mode,
// and anything a vendor protocol adds (Xiaomi 6 A, SuperVOOC, Apple's own steps).
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "k2/core/math_opt.hpp"
#include "k2/core/rd_intent.hpp"
#include "k2/pd/pd.hpp"
#include "k2/pd/pd_sink.hpp"
#include "k2/pdspec/plan.hpp"
#include "k2/twin/twin.hpp"

namespace k2::twin {

// Append-only: the numbers are the wire's (wire.hpp) and the tools' (twin_proto.py KINDS, k2proto.js TWIN_KINDS).
enum class Kind : std::uint8_t { None, Fixed, Pps, FiveV, Avs, EprFixed, EprAvs };
enum class Limiter : std::uint8_t { None, Device, Charger, Cable };

// What the caller knows besides the lists. 0 = not known.
struct Facts {
    std::uint32_t claim_w = 0;   // the source's own power claim (Source_Capabilities_Extended PDP), whole watts
    std::uint16_t cable_ma = 0;  // the cable in the path, from its e-marker: current / voltage it carries
    std::uint16_t cable_mv = 0;
};

struct Outcome {
    Kind kind = Kind::None;
    std::uint8_t pos = 0;      // 1-based source PDO position
    std::uint16_t mv = 0, ma = 0;
    std::uint32_t mw = 0;      // mv x ma
    std::uint32_t want_mw = 0; // what the device wants: the best power of its sink PDOs ("of 96W")
    bool mismatch = false;     // the RDO would carry Capability Mismatch
    bool observed = false;     // from the device's own sniffed Request (rule 7), not the policy
    Limiter limiter = Limiter::None;
    bool avs_late = false;     // rule 12: the charger lists SPR AVS after PPS and the twin wants AVS
};

inline constexpr std::uint16_t kSprMaxMv = 20000;   // above this a level is an EPR one (rule 3c)
inline constexpr std::uint32_t kSrcEprCapable = 1u << 23;   // source PDO 1 (fixed): EPR Mode Capable

namespace detail {

constexpr std::uint32_t mw_of(std::uint32_t mv, std::uint32_t ma) { return math::mw_of(mv, ma); }

struct Cand {
    Kind kind = Kind::None;
    std::uint8_t pos = 0;
    std::uint16_t mv = 0, ma = 0;
    std::uint32_t mw = 0;
    std::uint16_t need_ma = 0;   // what the twin needs there
    std::uint16_t lim_ma = 0;    // what the source gives there, after the cable
    bool observed = false;
    bool cable_clip = false;     // the cable, not the source or the twin, set the current or the voltage
};

constexpr bool epr_avs(const pd::Pdo& p) { return (p.raw >> 28) == 0xD; }
constexpr bool programmable(Kind k) { return k == Kind::Pps || k == Kind::Avs || k == Kind::EprAvs; }
constexpr bool epr_kind(Kind k) { return k == Kind::EprFixed || k == Kind::EprAvs; }   // PPS may top 20 V (21 V) and is still SPR
// Rule 3c: an EPR level needs a cable known to carry more than 20 V (0 = not known: no EPR).
constexpr bool epr_blocked(Kind k, const Facts& f) { return epr_kind(k) && f.cable_mv <= kSprMaxMv; }

constexpr Kind kind_at(const pd::Pdo& p, std::uint16_t mv) {
    if (p.type == pd::PdoType::Pps) return Kind::Pps;
    if (p.type == pd::PdoType::Avs) return epr_avs(p) ? Kind::EprAvs : Kind::Avs;
    return mv == pd::kVsafe5vMv ? Kind::FiveV : mv > kSprMaxMv ? Kind::EprFixed : Kind::Fixed;
}

// The current an AVS APDO gives at `mv` (rule 3b): an SPR one from its 15 V / 20 V field, an EPR one its PDP over the voltage, at most 5 A.
inline std::uint16_t avs_ma(const pd::Pdo& p, std::uint16_t mv) {
    if (!epr_avs(p)) return pd::current_limit_ma(p, mv);
    if (mv == 0) return 0;
    return std::uint16_t(std::min<std::uint32_t>(p.max_mw * 1000u / mv, 5000u));
}

// Rules 4 and 11 order: the group a level is in. 0 = the 5 V level; 1 fixed (EPR fixed too) and 2 programmable (PPS, AVS) above 5 V;
// a learned pref lifts its own kind to 3 (Pps: PPS only; Avs: both AVS kinds; Fixed: fixed and EPR fixed).
constexpr int group(const Cand& c, KindPref pref) {
    if (c.mv <= pd::kVsafe5vMv) return 0;
    const bool prog = programmable(c.kind);
    const bool lifted = (pref == KindPref::Fixed && !prog) || (pref == KindPref::Pps && c.kind == Kind::Pps) ||
                        (pref == KindPref::Avs && (c.kind == Kind::Avs || c.kind == Kind::EprAvs));
    return lifted ? 3 : prog ? 2 : 1;
}
// Inside a group more power, then the higher voltage; an equal candidate keeps the earlier position.
constexpr bool better(const Cand& a, const Cand& b, KindPref pref) {
    if (b.kind == Kind::None) return true;
    const int ga = group(a, pref), gb = group(b, pref);
    if (ga != gb) return ga > gb;
    if (a.mw != b.mw) return a.mw > b.mw;
    return a.mv > b.mv;
}

inline std::uint16_t clip_ma(std::uint16_t src_ma, const Facts& f) { return f.cable_ma != 0 ? std::min(src_ma, f.cable_ma) : src_ma; }

// Rule 1b. A fixed sink PDO takes its own voltage only; a Variable or Battery sink PDO takes any voltage inside its range.
constexpr bool sink_takes(const pd::Pdo& s, std::uint16_t mv) {
    if (s.type == pd::PdoType::Fixed) return s.max_mv == mv;
    if (s.type == pd::PdoType::Variable || s.type == pd::PdoType::Battery) return mv != 0 && mv >= s.min_mv && mv <= s.max_mv;
    return false;
}
// The current a sink PDO says the device needs at `mv` (sink_takes): its operational current; a Battery PDO's power over the voltage.
[[gnu::noinline]] constexpr std::uint16_t sink_ma_at(const pd::Pdo& s, std::uint16_t mv) {
    if (s.type != pd::PdoType::Battery) return s.max_ma;
    const std::uint32_t ma = mv != 0 ? s.max_mw * 1000u / mv : 0;
    return std::uint16_t(ma > 0xFFFFu ? 0xFFFFu : ma);
}

// Every level of the source by position (1-based): the live list's own, then, when that is the SPR list, the informational EPR list's
// positions 8.. (the levels above 20 V). `fn(pdo, pos)` returns true to stop.
template <class Fn>
inline void each_source(const pd::SourceCaps& caps, const pd::SourceCaps* epr, Fn&& fn) {
    const std::size_t n = std::min<std::size_t>(caps.num_pdos, caps.pdos.size());
    for (std::size_t i = 0; i < n; ++i)
        if (fn(caps.pdos[i], std::uint8_t(i + 1))) return;
    if (epr == nullptr || epr == &caps || caps.epr || !epr->valid || !epr->epr) return;
    const std::size_t m = std::min<std::size_t>(epr->num_pdos, epr->pdos.size());
    for (std::size_t i = 7; i < m; ++i)   // the EPR list's positions 8..
        if (fn(epr->pdos[i], std::uint8_t(i + 1))) return;
}

// Fills `c` for source PDO `p` at position `pos` against sink PDO `s` (a decoded word); false when unusable (rules 1-3b, 8).
inline bool candidate(const pd::Pdo& p, std::uint8_t pos, const pd::Pdo& s, const Facts& f, Cand& c) {
    c = Cand{};
    c.pos = pos;
    if (p.type == pd::PdoType::Fixed && (s.type == pd::PdoType::Fixed || s.type == pd::PdoType::Variable || s.type == pd::PdoType::Battery)) {
        if (!sink_takes(s, p.max_mv)) return false;
        if (f.cable_mv != 0 && p.max_mv > f.cable_mv) return false;
        c.mv = p.max_mv;
        c.need_ma = sink_ma_at(s, p.max_mv);
        c.lim_ma = clip_ma(p.max_ma, f);
        c.cable_clip = c.lim_ma < std::min(p.max_ma, c.need_ma);
    } else if ((p.type == pd::PdoType::Pps && s.type == pd::PdoType::Pps) ||
               (p.type == pd::PdoType::Avs && s.type == pd::PdoType::Avs && (p.raw >> 28) == (s.raw >> 28))) {
        const bool avs = p.type == pd::PdoType::Avs;
        const std::uint16_t lo = std::max(p.min_mv, s.min_mv);
        std::uint16_t hi = std::min(p.max_mv, s.max_mv);
        c.cable_clip = f.cable_mv != 0 && f.cable_mv < hi;
        if (c.cable_clip) hi = f.cable_mv;
        if (hi < lo) return false;
        c.mv = hi;
        const std::uint16_t src = avs ? avs_ma(p, hi) : p.max_ma;
        c.need_ma = avs ? avs_ma(s, hi) : s.max_ma;
        c.lim_ma = clip_ma(src, f);
        c.cable_clip = c.cable_clip || c.lim_ma < std::min(src, c.need_ma);
    } else {
        return false;
    }
    c.ma = std::min(c.lim_ma, c.need_ma);
    if (c.ma == 0) return false;
    c.kind = kind_at(p, c.mv);
    c.mw = mw_of(c.mv, c.ma);
    return true;
}

// Rule 7: the candidate the device's sniffed Request names in the new list, or false when the list has no PDO of that shape.
inline bool observed_candidate(const Twin& t, const pd::SourceCaps& caps, const pd::SourceCaps* epr, const pd::Pdo* sink, std::size_t n_sink,
                               const Facts& f, Cand& c) {
    if (!t.has_request()) return false;
    const pd::Pdo sp = pd::decode_pdo(t.rdo_pdo);
    const pd::Rdo r = pd::decode_rdo(t.rdo, &sp);
    const bool avs = sp.type == pd::PdoType::Avs;
    if (r.op_ma == 0 || (sp.type != pd::PdoType::Fixed && sp.type != pd::PdoType::Pps && !avs)) return false;
    std::uint16_t sink_ma = 0;   // the twin's own figure for that voltage, when it listed one (a Variable / Battery range counts, rule 1b)
    for (std::size_t i = 0; i < n_sink; ++i) {
        const pd::Pdo& s = sink[i];
        if (sp.type == pd::PdoType::Fixed) {
            if (sink_takes(s, sp.max_mv)) sink_ma = std::max(sink_ma, sink_ma_at(s, sp.max_mv));
        } else if (s.type == sp.type && r.mv >= s.min_mv && r.mv <= s.max_mv && (!avs || (s.raw >> 28) == (sp.raw >> 28))) {
            sink_ma = std::max(sink_ma, avs ? avs_ma(s, r.mv) : s.max_ma);
        }
    }
    const std::uint16_t asked_of = avs ? avs_ma(sp, r.mv) : sp.max_ma;
    const std::uint16_t need = r.op_ma < asked_of ? r.op_ma : std::max(r.op_ma, sink_ma);
    bool found = false;
    each_source(caps, epr, [&](const pd::Pdo& p, std::uint8_t pos) {
        if (p.type != sp.type || (avs && (p.raw >> 28) != (sp.raw >> 28))) return false;
        std::uint16_t mv;
        if (sp.type == pd::PdoType::Fixed) {
            if (p.max_mv != sp.max_mv) return false;
            mv = p.max_mv;
        } else {
            if (r.mv < p.min_mv || r.mv > p.max_mv) return false;
            mv = r.mv;
        }
        if (f.cable_mv != 0 && mv > f.cable_mv) return false;
        if (epr_blocked(kind_at(p, mv), f)) return true;   // rule 3c holds for a seen EPR Request too: the policy decides then
        c = Cand{};
        c.pos = pos;
        c.mv = mv;
        c.need_ma = need;
        c.lim_ma = clip_ma(avs ? avs_ma(p, mv) : p.max_ma, f);
        c.cable_clip = c.lim_ma < std::min(avs ? avs_ma(p, mv) : p.max_ma, need);
        c.ma = std::min(c.lim_ma, need);
        if (c.ma != 0) {
            c.kind = kind_at(p, c.mv);
            c.mw = mw_of(c.mv, c.ma);
            c.observed = true;
            found = true;
        }
        return true;   // the first PDO of that shape decides, usable or not
    });
    return found;
}

// Rule 12's wish: the twin wants an SPR AVS level (a pref, a sink word of that class, or a sniffed AVS Request).
inline bool wants_spr_avs(const Twin& t) {
    if (t.pref == KindPref::Avs) return true;
    for (std::size_t i = 0; i < t.num_pdos && i < t.pdos.size(); ++i)
        if ((t.pdos[i] >> 28) == 0xE) return true;
    return t.has_request() && (t.rdo_pdo >> 28) == 0xE;
}
// Rule 12's order: PD Spec's judgement of the list (the one implementation), kept out of line.
[[gnu::noinline]] inline bool avs_after_pps(const pd::SourceCaps& caps) {
    return (pdspec::pdo_order(caps).bits & pdspec::kOrdAvsPps) != 0;
}

// Rule 10: could a better cable remove the shortfall? Yes when a level the twin runs on is listed at less current than it needs AND that
// level at the current it needs would beat the contract (a level that only reaches the contract's power, like the 2.75 A PPS beside a
// 3 A one, is no shortfall), or when a level of the twin that the charger lists beats the contract on a cable that carries everything (a
// known cable's own limit, an EPR level held back by a cable not known to carry it; PDO 1's EPR bit stands for the EPR list while that is
// unread). A level the charger does not list at all is the charger's: no cable adds it.
inline bool cable_may_help(const Twin& t, const pd::SourceCaps& caps, const pd::SourceCaps* epr, const pd::Pdo* sink, std::size_t ns,
                           const Facts& f, const Cand& best) {
    if (best.lim_ma < best.need_ma) return true;
    Facts ideal = f;   // a cable with no limit of its own
    ideal.cable_ma = 0;
    ideal.cable_mv = 50000;
    bool help = false;
    each_source(caps, epr, [&](const pd::Pdo& p, std::uint8_t pos) {
        for (std::size_t j = 0; j < ns && !help; ++j) {
            Cand c, ci;
            const bool now = candidate(p, pos, sink[j], f, c) && !epr_blocked(c.kind, f);
            if (now && c.lim_ma < c.need_ma) {   // raised to what the twin needs there: would that level beat the contract?
                c.ma = c.need_ma;
                c.mw = mw_of(c.mv, c.ma);
                help = better(c, best, t.pref);
            }
            if (!help && candidate(p, pos, sink[j], ideal, ci) && (!now || ci.mw > c.mw)) help = better(ci, best, t.pref);
        }
        return help;
    });
    if (help || t.num_epr == 0 || f.cable_mv > kSprMaxMv || caps.num_pdos == 0) return help;
    const bool listed = caps.epr || (epr != nullptr && epr->valid && epr->epr);
    return !listed && caps.pdos[0].type == pd::PdoType::Fixed && (caps.pdos[0].raw & kSrcEprCapable) != 0;
}

}  // namespace detail

// The best power the twin says it can take: any sink PDO (fixed V x I, PPS and Variable top voltage x current, Battery and AVS their power;
// the EPR words too), and, when it has sink PDOs, its sniffed Request (the voltage it asked at x the operating current it asked for: a
// device may take more than it lists). 0 for an empty twin; a twin made from a Request alone stays 0 (the outcome carries what it asked).
inline std::uint32_t sink_power_mw(const pd::Pdo& s) {
    if (s.type == pd::PdoType::Fixed || s.type == pd::PdoType::Pps || s.type == pd::PdoType::Variable) return detail::mw_of(s.max_mv, s.max_ma);
    if (s.type == pd::PdoType::Battery || s.type == pd::PdoType::Avs) return s.max_mw;
    return 0;
}
inline std::uint32_t want_mw(const Twin& t) {
    std::uint32_t best = 0;
    for (std::size_t i = 0; i < t.num_pdos && i < t.pdos.size(); ++i) best = std::max(best, sink_power_mw(pd::decode_pdo(t.pdos[i])));
    for (std::size_t i = 0; i < t.num_epr && i < t.epr.size(); ++i) best = std::max(best, sink_power_mw(pd::decode_pdo(t.epr[i])));
    if (best != 0 && t.has_request()) {
        const pd::Pdo sp = pd::decode_pdo(t.rdo_pdo);
        const pd::Rdo r = pd::decode_rdo(t.rdo, &sp);
        if (sp.type == pd::PdoType::Fixed || sp.type == pd::PdoType::Pps || sp.type == pd::PdoType::Avs) best = std::max(best, detail::mw_of(r.mv, r.op_ma));
    }
    return best;
}

// How well a prediction serves the device: the power it gets (o.mw) against the power it wants (`want`, from want_mw).
//   Full    gets at least what it wants
//   Partial gets at least 60 % of it
//   Poor    below 60 %, or no contract at all
// By power ratio only: a 5 V device that gets its 15 W is Full; a charger that falls back to 5 V for a 55 W device is Poor.
enum class Grade : std::uint8_t { Full, Partial, Poor };

inline Grade grade(const Outcome& o, std::uint32_t want) {
    if (o.kind == Kind::None) return Grade::Poor;
    if (o.mw >= want) return Grade::Full;
    if (static_cast<std::uint64_t>(o.mw) * 100u >= static_cast<std::uint64_t>(want) * 60u) return Grade::Partial;
    return Grade::Poor;
}

// Rules 1-12. `caps` is the charger's list as in hand (SourceCaps::pdos by position); `epr` the informational EPR list read beside an SPR
// list (nullptr = none read: the charger then offers no EPR level, rule 3c).
inline Outcome predict(const Twin& t, const pd::SourceCaps& caps, const Facts& f, const pd::SourceCaps* epr = nullptr) {
    Outcome out;
    if (!caps.valid || caps.num_pdos == 0 || (t.num_pdos == 0 && !t.has_request())) return out;
    out.avs_late = detail::wants_spr_avs(t) && detail::avs_after_pps(caps);   // rule 12
    pd::Pdo sink[kMaxSinkPdos + kMaxEprPdos];   // the SPR words, then the EPR ones
    const std::size_t nspr = std::min<std::size_t>(t.num_pdos, kMaxSinkPdos);
    std::size_t ns = nspr;
    for (std::size_t i = 0; i < nspr; ++i) sink[i] = pd::decode_pdo(t.pdos[i]);
    for (std::size_t i = 0; i < t.num_epr && i < kMaxEprPdos; ++i) sink[ns++] = pd::decode_pdo(t.epr[i]);
    // Rule 6. A twin with no sink PDOs (made from a sniffed Request alone) has only rule 7 to go by.
    if (nspr != 0 && (sink[0].type != pd::PdoType::Fixed || sink[0].max_mv != pd::kVsafe5vMv)) return out;
    const bool higher_cap = nspr != 0 && (t.pdos[0] & kPdoHigherCapability) != 0;

    detail::Cand best;
    const bool seen = detail::observed_candidate(t, caps, epr, sink, ns, f, best);   // rule 7
    if (!seen && ns != 0) {
        detail::each_source(caps, epr, [&](const pd::Pdo& p, std::uint8_t pos) {
            for (std::size_t j = 0; j < ns; ++j) {
                detail::Cand c;
                if (!detail::candidate(p, pos, sink[j], f, c)) continue;
                if (detail::epr_blocked(c.kind, f)) continue;   // rule 3c: no EPR on a cable not known to carry it
                if (detail::better(c, best, t.pref)) best = c;
            }
            return false;
        });
    }
    if (best.kind == Kind::None) return out;

    out.kind = best.kind;
    out.pos = best.pos;
    out.mv = best.mv;
    out.ma = best.ma;
    out.mw = best.mw;
    out.observed = best.observed;
    out.want_mw = want_mw(t);
    out.mismatch = best.lim_ma < best.need_ma || (best.mv == pd::kVsafe5vMv && higher_cap);   // rules 5 and 9

    // Rule 10.
    const bool met = best.observed ? best.lim_ma >= best.need_ma : out.mw >= out.want_mw;
    if (best.observed && (met || out.want_mw == 0)) out.want_mw = detail::mw_of(best.mv, best.need_ma);   // what it asked for
    if (met) {
        out.limiter = rdintent::best_power_mw(caps) > out.mw ? Limiter::Device : Limiter::None;
    } else {
        out.limiter = best.cable_clip || (rdintent::offer_held_by_cable(caps, f.claim_w) && detail::cable_may_help(t, caps, epr, sink, ns, f, best))
                          ? Limiter::Cable : Limiter::Charger;
    }
    return out;
}

// The Request the live proof sends for this outcome: the position, and for a PPS level the voltage; the current is the one chosen.
inline pd::Choice to_choice(const Outcome& o) {
    pd::Choice c;
    if (o.kind == Kind::None) return c;
    c.pos = o.pos;
    c.mv = detail::programmable(o.kind) ? o.mv : 0;   // a programmable level carries its voltage
    c.ma = o.ma;
    return c;
}

}  // namespace k2::twin
