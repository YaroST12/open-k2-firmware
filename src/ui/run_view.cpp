// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/run_view.hpp"

#include <algorithm>

#include "k2/chargertest/step_label.hpp"
#include "k2/pd/pd.hpp"
#include "k2/pdspec/plan.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui_pages.hpp"

namespace k2::runview {
namespace ct = charger_test;
namespace {
int round10(int mv) { return (mv + 5) / 10 * 10; }
int digits(unsigned v) {
    int n = 1;
    while (v >= 10) { v /= 10; ++n; }
    return n;
}
}  // namespace

Limit limit_of(const ct::Step &s) {
    if (s.hunt) {
        const unsigned w = step_label::mi_watts(s);
        return w ? Limit{LimitKind::Watts, w} : Limit{};
    }
    switch (s.group) {
    case ct::Group::Pd: {
        if (!s.pdo) return {};
        const pd::Pdo p = pd::decode_pdo(s.pdo);
        // An EPR AVS APDO announces its PDP in watts (bits 7:0), an SPR AVS one its current.
        if (p.type == pd::PdoType::Avs && ((s.pdo >> 28) & 3u) == 1u) return {LimitKind::Watts, p.max_mw / 1000u};
        if (p.type == pd::PdoType::Fixed || p.type == pd::PdoType::Pps || p.type == pd::PdoType::Variable || p.type == pd::PdoType::Avs)
            return p.max_ma ? Limit{LimitKind::Amps, p.max_ma} : Limit{};
        return {};
    }
    case ct::Group::Ufcs: {
        const unsigned ma = step_label::ufcs_amps_ma(s);
        return ma ? Limit{LimitKind::Amps, ma} : Limit{};
    }
    case ct::Group::Scp: return s.ma ? Limit{LimitKind::Amps, s.ma} : Limit{};   // the level the charger's capability list gave
    default: return {};
    }
}

void put_limit(StrBufBase &out, Limit l) {
    if (l.kind == LimitKind::None) return;   // no placeholder for an absent value: the phase line shows only the phase
    if (l.kind == LimitKind::Amps) pg::put_exact_unit(out, l.value, 'A');
    else out.put_u32(l.value).put_char('W');
    out.put(K2_P(" max"));
}

int target_decimals(int set_mv, unsigned step_mv) { return step_mv < 100 || set_mv % 100 ? 2 : 1; }

void put_err(StrBufBase &out, int err_mv) {
    out.put("\xce\x94");
    if (err_mv > 0) out.put_char('+');
    else if (err_mv < 0) out.put_char('-');
    const int a = err_mv < 0 ? -err_mv : err_mv;
    if (a < 1000) out.put_u32(static_cast<uint32_t>(a)).put(K2_P("mV"));
    else out.put_fixed(round10(a), 2).put_char('V');
}

Scale ladder_scale(int target_mv, ct::PassBand b) {
    int lo, hi;
    if (b.hi < b.lo) {
        lo = target_mv - target_mv / 10;
        hi = target_mv + target_mv / 10;
    } else if (!b.centred) {
        lo = b.lo - (b.hi - b.lo) / 4;
        hi = b.hi + (b.hi - b.lo) / 4;
    } else {
        lo = target_mv - (target_mv - b.lo) * 12 / 5;
        hi = target_mv + (b.hi - target_mv) * 12 / 5;
    }
    if (hi - lo < 200) {
        const int mid = (lo + hi) / 2;
        lo = mid - 100;
        hi = mid + 100;
    }
    lo = std::max(lo, 0);
    return {lo, std::max(hi, lo + 200)};
}
Scale sweep_range_scale(int lo_mv, int hi_mv) {
    const int m = std::max(200, (hi_mv - lo_mv) / 20);
    return {std::max(lo_mv - m, 0), hi_mv + m};
}
Scale walk_scale(int anchor_mv, unsigned step_mv) {
    const int q = static_cast<int>(step_mv);
    return {std::max(anchor_mv - 2 * q, 0), anchor_mv + (static_cast<int>(ct::kStepWalkCount) + 2) * q};
}
bool walk_fits(Scale s, int base_mv, int step_mv) {
    return base_mv - step_mv >= s.lo_mv && base_mv + (static_cast<int>(ct::kStepWalkCount) + 1) * step_mv <= s.hi_mv;
}
Scale sweep_scale(int hi_mv) { return {0, std::max(hi_mv * 108 / 100, 1000)}; }

bool bounds_as_offsets(const ct::Step &s) {
    return s.algorithm == ct::Algorithm::Pps || s.algorithm == ct::Algorithm::SprAvs || s.algorithm == ct::Algorithm::EprAvs;
}

void put_bounds(Bounds &out, int target_mv, ct::PassBand b, bool offsets) {
    out.lo.clear();
    out.set.clear();
    out.hi.clear();
    if (b.hi < b.lo) return;
    if (!b.centred || target_mv <= 0) {   // a range with no target: its bounds as they are
        out.lo.put_fixed(round10(std::max(b.lo, 0)), 2);
        out.hi.put_fixed(round10(std::max(b.hi, 0)), 2);
        return;
    }
    out.set.put_fixed(round10(target_mv), 2);
    if (!offsets) {
        out.lo.put_fixed(round10(std::max(b.lo, 0)), 2);
        out.hi.put_fixed(round10(b.hi), 2);
        return;
    }
    const int dn = round10(std::max(target_mv - b.lo, 0)), up = round10(std::max(b.hi - target_mv, 0));
    out.lo.put_char('-').put_fixed(dn, 2);
    out.hi.put_char('+').put_fixed(up, 2);
}

int side(int mv, ct::PassBand b) { return mv < b.lo ? -1 : mv > b.hi ? 1 : 0; }

void put_clock(StrBufBase &out, uint32_t secs) {
    secs = std::min<uint32_t>(secs, kClockMaxS);   // the field holds "999:59"
    out.put_u32(secs / 60).put_char(':');
    if (secs % 60 < 10) out.put_char('0');
    out.put_u32(secs % 60);
}

Strip strip_layout(unsigned done, unsigned total, const unsigned (&n)[3], int w) {
    const int lead = 6 + (digits(done) + 1 + digits(total)) * 8;
    Strip st;
    for (uint8_t tier = 0; tier < 3; ++tier) {
        const int adv = tier ? 6 : 8, gap = tier ? 4 : 8, clock_adv = tier == 2 ? 6 : 8;
        int x = lead + gap;
        for (int i = 0; i < 3; ++i) {
            st.glyph_x[i] = static_cast<int16_t>(x);
            st.num_x[i] = static_cast<int16_t>(x + 14);
            x += 14 + digits(n[i]) * adv + gap;
        }
        st.tier = tier;
        st.clock_x = static_cast<int16_t>(w - 6 - kClockCells * clock_adv);
        st.fits = x - gap + 6 <= st.clock_x;
        if (st.fits) break;
    }
    return st;
}

const char *phase_word(ct::State st, ct::Interlude il, bool sweep) {
    if (il == ct::Interlude::Probe) return K2_P("Charger ID");
    switch (st) {
    case ct::State::Baseline: return K2_P("Baseline");
    case ct::State::Requesting: return sweep ? K2_P("Sweep") : K2_P("Request");
    case ct::State::Holding: return sweep ? K2_P("Sweep") : K2_P("Hold");
    case ct::State::Releasing: return K2_P("Release");
    case ct::State::Done: return K2_P("Done");
    case ct::State::Stopped: return K2_P("Stopped");
    case ct::State::Unsafe: return K2_P("Unsafe");
    case ct::State::Detach: return K2_P("Detach");
    case ct::State::Attach: return K2_P("Attach");
    case ct::State::Ceiling: return K2_P("Ceiling");
    case ct::State::Spec: return K2_P("Spec");
    case ct::State::Idle: break;
    }
    return "";
}

static_assert(pdspec::kMaxWalk - 1 < 100 && pdspec::kMaxProg * pdspec::kClasses < 100, "a spec family's count is two digits: \"Spec 56/56\" fits");
int sweep_pct(int lo_mv, int hi_mv, int set_mv) {
    if (set_mv <= 0) return -1;
    if (hi_mv <= lo_mv || set_mv >= hi_mv) return 100;
    return set_mv <= lo_mv ? 0 : (set_mv - lo_mv) * 100 / (hi_mv - lo_mv);
}
void put_phase(StrBufBase &out, ct::State st, ct::Interlude il, bool sweep, const ct::WalkLive &w, const ct::SpecPoint &sp, int pct) {
    if (il == ct::Interlude::Spec && sp.items) {   // at most kMaxWalk - 1 transitions: two digits ("Spec 56/56")
        out.put(K2_P("Spec ")).put_u32(std::min<unsigned>(sp.item + 1u, sp.items)).put_char('/').put_u32(sp.items);
        return;
    }
    if (!w.active || il != ct::Interlude::None) {
        out.put(phase_word(st, il, sweep));
        if (sweep && pct >= 0 && il == ct::Interlude::None && (st == ct::State::Requesting || st == ct::State::Holding))
            out.put_char(' ').put_u32(static_cast<uint32_t>(pct)).put_char('%');
        return;
    }
    out.put(K2_P("Walk ")).put_u32(w.n).put_char('/').put_u32(ct::kStepWalkCount);
}

}  // namespace k2::runview
