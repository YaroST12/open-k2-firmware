// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/chargertest/step_label.hpp"
#include "k2/core/strpack.hpp"
#include "k2/chargertest/text_out.hpp"
#include "k2/pd/pd.hpp"

namespace k2::step_label {
namespace ct = charger_test;
using A = ct::Algorithm;

void TextOut::put(char c) { if (t.len + 1 < kMax) t.s[t.len++] = c; t.s[t.len] = 0; }
void TextOut::put(const char* s) { t.len = strpack::append(t.s, t.len, kMax - 1, s); t.s[t.len] = 0; }
void TextOut::put(std::string_view s) { t.len = strpack::append(t.s, t.len, kMax - 1, s); t.s[t.len] = 0; }
void TextOut::num(unsigned v) { report_card::detail::Out o{t.s, kMax, t.len}; o.u(v); t.len = o.n; }   // the card's digits
void TextOut::milli(unsigned v) { report_card::detail::Out o{t.s, kMax, t.len}; o.frac(v, 1000); t.len = o.n; }   // "1.5", "20.25"

namespace {
using Out = TextOut;
bool is_avs(const ct::Step& s) { return s.algorithm == A::SprAvs || s.algorithm == A::EprAvs || (s.algorithm == A::Epr && s.avs); }
// The offers whose rows ramp (one sequence of targets per PDO position).
bool is_programmable(const ct::Step& s) { return s.algorithm == A::Pps || is_avs(s); }
}  // namespace

Text protocol(const ct::Step& s) {
    Text t;
    Out o{t};
    if (s.hunt) { o.put(s.mv ? "Mi" : K2_P("Xiaomi")); return t; }   // a mode the Xiaomi chain unlocked; the chain row itself
    switch (s.algorithm) {
    case A::Pd2Fixed: o.put(s.mv ? "PD" : K2_P("PD2.0")); break;
    case A::Pd3Fixed: o.put(s.mv ? "PD" : K2_P("PD3.x")); break;
    case A::Epr: case A::EprAvs:   // a skipped one says which AVS it was: the SPR AVS beside it may have passed
        if (s.algorithm == A::EprAvs || s.avs) o.put(s.verdict == ct::Verdict::Skip ? K2_P("EPR AVS") : "AVS");
        else o.put("EPR");
        break;
    case A::SprAvs: o.put("AVS"); break;
    case A::Pps: o.put("PPS"); break;
    case A::Pd30Revision: o.put(K2_P("PD3.0 rev")); break;
    case A::Pd31Revision: o.put(K2_P("PD3.1 rev")); break;
    case A::Pd32Revision: o.put(K2_P("PD3.2 rev")); break;
    case A::Qc2ClassB: o.put("QC2B"); break;
    case A::Qc3ClassB: o.put("QC3B"); break;
    default: o.put(ct::name(s.group)); break;
    }
    return t;
}

unsigned mi_watts(const ct::Step& s) { return s.hunt ? (s.mv * s.ma + 500000u) / 1000000u : 0u; }

unsigned amps_ma(const ct::Step& s) {
    if (s.hunt) return 0;   // a Xiaomi mode is named by its watts (mi_watts)
    // A PPS row asks the APDO's maximum, cable-clamped, so it can be below the advertised one: the label says what was
    // requested. A row fallen back to 1 A shows the advertised current (its caution names the request).
    if (s.algorithm == A::Pps && s.ma > ct::kFallbackRowMa) return s.ma;
    switch (s.algorithm) {
    case A::Pd2Fixed: case A::Pd3Fixed: case A::Pps: case A::Epr: {
        if (s.avs || !s.pdo) return 0;
        const pd::Pdo p = pd::decode_pdo(s.pdo);
        return p.type == pd::PdoType::Fixed || p.type == pd::PdoType::Pps ? p.max_ma : 0u;
    }
    case A::Scp: return s.ma;
    default: return 0;
    }
}

unsigned ufcs_amps_ma(const ct::Step& s) {
    ct::UfcsMode m;
    return ct::ufcs_mode_of(s, m) ? m.max_ma : 0u;
}

Text ufcs_level(const ct::Step& s) {
    Text t = params(s);
    if (const unsigned ma = ufcs_amps_ma(s); ma && t.len) { Out o{t}; o.put(' '); o.milli(ma); o.put('A'); }
    return t;
}

Text ufcs_range(const ct::Step& s) {
    Text t;
    ct::UfcsMode m;
    if (!ct::ufcs_mode_of(s, m)) return t;
    // "5-20V 0.5-3A"; a mode of one current, or one whose range would not fit the Detail value column (16 cells), reads the top only.
    for (const bool low : {true, false}) {
        t = {};
        Out o{t};
        o.milli(m.min_mv); o.put('-'); o.milli(m.max_mv); o.put('V');
        if (m.max_ma) {
            o.put(' ');
            if (low && m.min_ma && m.min_ma != m.max_ma) { o.milli(m.min_ma); o.put('-'); }
            o.milli(m.max_ma); o.put('A');
        }
        if (!low || t.len <= kUfcsRangeCells) break;
    }
    return t;
}

Text params(const ct::Step& s, const ct::Step* prev) {
    Text t;
    // the VOOC family names no level: the K2 asks it for no voltage (detection only), so its label is the unit word
    const bool vooc = s.algorithm == ct::Algorithm::Vooc || s.algorithm == ct::Algorithm::SuperVooc || s.algorithm == ct::Algorithm::SuperVooc65;
    if (!s.mv || vooc) return t;
    Out o{t};
    const bool ramp = s.continuous && prev && is_programmable(s) && prev->algorithm == s.algorithm && prev->pos == s.pos &&
                      !prev->hunt && !s.hunt && prev->mv && prev->mv != s.mv;
    if (ramp) {
        o.milli(prev->mv); o.put("\xE2\x86\x92"); o.milli(s.mv); o.put('V');   // U+2192
        return t;
    }
    if (s.hunt) { o.num(mi_watts(s)); o.put('W'); return t; }   // a Xiaomi mode: its power level ("55W")
    o.milli(s.mv); o.put('V');
    if (const unsigned ma = amps_ma(s)) { o.put(' '); o.milli(ma); o.put('A'); }
    return t;
}

[[gnu::noinline]] Text interlude_label(ct::Interlude i) {
    Text t;
    Out o{t};
    o.put(i == ct::Interlude::Probe ? K2_P("Charger ID") : i == ct::Interlude::Ceiling ? K2_P("OPPO test") : "");
    return t;
}

Text label(const ct::Step& s, const ct::Step* prev) {
    if (ct::is_sweep(s)) {   // the deep-sweep row names the range it sweeps, not its first point ("PPS 5-21V", "AVS 9-20V")
        Text t = protocol(s);
        Out o{t};
        o.put(' ');
        const auto sp = ct::sweep_span(s);
        if (ct::is_fc_sweep(s)) {   // one row, no split: "SCP 4.5-12V", "QC3 3.6-12V"; the placeholder before the limits are read: "SCP sweep"
            if (!sp.hi) o.put(K2_P("sweep"));
            else o.put(range(sp.lo, sp.hi, 0).c_str());
            return t;
        }
        // its part of the advertised range: a PPS sweep is split at 5 V ("PPS 3.3-4.9V" below, "PPS 5-21V" from 5 V up)
        const auto part = ctsweep::part_range({sp.lo, sp.hi}, ct::sweep_low(s));
        const Text r = part.empty() ? range(sp.lo, sp.hi, 0) : range(part.lo, part.hi, 0);
        o.put(r.c_str());
        return t;
    }
    Text t = protocol(s);
    const Text p = params(s, prev);
    Out o{t};
    if (p.len) { o.put(' '); o.put(p.c_str()); }
    return t;
}

Text range(unsigned min_mv, unsigned max_mv, unsigned ma, unsigned mw) {
    Text t;
    Out o{t};
    o.milli(min_mv); o.put('-'); o.milli(max_mv); o.put('V');
    if (ma) { o.put(' '); o.milli(ma); o.put('A'); }
    else if (mw) { o.put(' '); o.num(mw / 1000); o.put('W'); }
    return t;
}

Text range(uint32_t pdo) {
    if (!pdo) return {};
    const pd::Pdo p = pd::decode_pdo(pdo);
    return range(p.min_mv, p.max_mv, p.max_ma, p.max_mw);
}

}  // namespace k2::step_label
