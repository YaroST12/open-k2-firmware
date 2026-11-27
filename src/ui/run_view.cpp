// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/run_view.hpp"

#include <algorithm>

#include "k2/chargertest/step_label.hpp"
#include "k2/pd/pd.hpp"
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
    if (l.kind == LimitKind::Amps) pg::put_exact_unit(out, l.value, 'A');
    else if (l.kind == LimitKind::Watts) out.put_u32(l.value).put_char('W');
    else out.put(K2_P("?A"));
    out.put(K2_P(" max"));
}

int target_decimals(int set_mv, unsigned step_mv) { return step_mv < 100 || set_mv % 100 ? 2 : 1; }

void put_target(StrBufBase &out, int target_mv, ct::PassBand b, int dec) {
    if (!b.centred) {
        pg::put_exact_unit(out, static_cast<uint32_t>(round10(b.lo)));
        out.put_char('-');
        pg::put_exact_unit(out, static_cast<uint32_t>(round10(b.hi)), 'V');
        return;
    }
    out.put("\xe2\x97\x8e");   // the target mark
    if (dec) out.put_fixed(std::max(target_mv, 0), dec).put_char('V');
    else pg::put_exact_unit(out, static_cast<uint32_t>(std::max(target_mv, 0)), 'V');
    const int up = round10(b.hi - target_mv), dn = round10(target_mv - b.lo);
    if (up == dn) {
        out.put("\xc2\xb1");
        pg::put_exact_unit(out, static_cast<uint32_t>(std::max(up, 0)));
        return;
    }
    out.put_char('+');
    pg::put_exact_unit(out, static_cast<uint32_t>(std::max(up, 0)));
    out.put_char('-');
    pg::put_exact_unit(out, static_cast<uint32_t>(std::max(dn, 0)));
}

void put_err(StrBufBase &out, int err_mv) {
    out.put("\xce\x94");
    if (err_mv > 0) out.put_char('+');
    else if (err_mv < 0) out.put_char('-');
    const int a = err_mv < 0 ? -err_mv : err_mv;
    if (a < 1000) out.put_u32(static_cast<uint32_t>(a)).put(K2_P("mV"));
    else out.put_fixed(round10(a), 2).put_char('V');
}

Scale step_scale(int target_mv, ct::PassBand b) {
    const bool band = b.lo <= b.hi;
    const int margin = std::max(target_mv / 20, band ? (b.hi - b.lo) / 10 : 0);
    int lo = target_mv * 55 / 100, hi = target_mv * 120 / 100;
    if (band) {
        lo = std::min(lo, b.lo - margin);
        hi = std::max(hi, b.hi + margin);
    }
    lo = std::max(lo, 0);
    return {lo, std::max(hi, lo + 1000)};
}
Scale walk_scale(int anchor_mv, unsigned step_mv) {
    const int q = static_cast<int>(step_mv);
    return {std::max(anchor_mv - 2 * q, 0), anchor_mv + (static_cast<int>(ct::kStepWalkCount) + 2) * q};
}
bool walk_fits(Scale s, int base_mv, int step_mv) {
    return base_mv - step_mv >= s.lo_mv && base_mv + (static_cast<int>(ct::kStepWalkCount) + 1) * step_mv <= s.hi_mv;
}
Scale sweep_scale(int hi_mv) { return {0, std::max(hi_mv * 108 / 100, 1000)}; }

int row_of(int mv, Scale s, int h) {
    const int span = std::max(s.hi_mv - s.lo_mv, 1);
    const int v = std::clamp(mv, s.lo_mv, s.hi_mv) - s.lo_mv;
    return std::clamp((h - 1) - (v * (h - 1) + span / 2) / span, 0, h - 1);
}

int mv_at_row(int row, Scale s, int h) {
    const int span = std::max(s.hi_mv - s.lo_mv, 1), d = std::max(h - 1, 1);
    return s.lo_mv + ((h - 1 - std::clamp(row, 0, h - 1)) * span + d / 2) / d;
}

Rows band_rows(int lo_mv, int hi_mv, Scale s, int h) {
    Rows r{row_of(hi_mv, s, h), row_of(lo_mv, s, h)};
    if (r.bottom - r.top + 1 < kBandMinRows) {
        const int mid = (r.top + r.bottom) / 2;
        r.top = std::max(mid - kBandMinRows / 2, 0);
        r.bottom = std::min(r.top + kBandMinRows - 1, h - 1);
    }
    return r;
}

int col_of(int set_mv, int lo_mv, int hi_mv, int w) {
    const int span = std::max(hi_mv - lo_mv, 1);
    const int v = std::clamp(set_mv, lo_mv, hi_mv) - lo_mv;
    return std::clamp((v * (w - 1) + span / 2) / span, 0, w - 1);
}
int set_at(int col, int lo_mv, int hi_mv, int w) {
    if (w <= 1) return lo_mv;
    return lo_mv + (col * (hi_mv - lo_mv) + (w - 1) / 2) / (w - 1);
}

void put_clock(StrBufBase &out, uint32_t secs) {
    out.put_u32(secs / 60).put_char(':');
    if (secs % 60 < 10) out.put_char('0');
    out.put_u32(secs % 60);
}

Strip strip_layout(unsigned done, unsigned total, const unsigned (&n)[3], uint32_t secs, int w) {
    const int lead = 6 + (digits(done) + 1 + digits(total)) * 8;
    const int clock_cells = digits(secs / 60) + 3;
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
        st.clock_x = static_cast<int16_t>(w - 6 - clock_cells * clock_adv);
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

void put_phase(StrBufBase &out, ct::State st, ct::Interlude il, bool sweep, const ct::WalkLive &w) {
    if (!w.active || il != ct::Interlude::None) { out.put(phase_word(st, il, sweep)); return; }
    out.put(K2_P("Walk ")).put_u32(w.n).put_char('/').put_u32(ct::kStepWalkCount);
}

}  // namespace k2::runview
