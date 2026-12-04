// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD Limit editor's model: see include/k2/ui/limit_rows.hpp.
#include "k2/ui/limit_rows.hpp"

#include <algorithm>
#include <array>

#include "k2/core/round.hpp"
#include "k2/core/strpack.hpp"
#include "k2/pd/pd.hpp"

namespace k2::limrows {

namespace {

constexpr std::uint16_t kDefFx[] = {5000, 9000, 12000, 15000, 20000};
constexpr std::uint16_t kDefPpsLo = 5000, kDefPpsHi = 21000;

struct Out {   // a writer that never runs past its span
    std::span<char> d;
    std::size_t n = 0;
    void ch(char c) {
        if (n < d.size()) d[n++] = c;
    }
    void str(const char *s) {   // plain or K2_P
        strpack::for_chars(s, [this](char c) { ch(c); });
    }
    void u(std::uint32_t v) {
        char t[10];
        std::size_t k = 0;
        do { t[k++] = static_cast<char>('0' + v % 10); } while ((v /= 10) != 0);
        while (k) ch(t[--k]);
    }
    void volts(std::uint16_t mv, bool unit) {
        const unsigned t = round::milli_to_tenths(mv);
        u(t / 10u);
        if (t % 10u) {
            ch('.');
            ch(static_cast<char>('0' + t % 10u));
        }
        if (unit) ch('V');
    }
    void amps(std::uint16_t ma) {   // exact to 10 mA
        u(ma / 1000u);
        const unsigned c = ma % 1000u / 10u;
        if (c) {
            ch('.');
            ch(static_cast<char>('0' + c / 10u));
            if (c % 10u) ch(static_cast<char>('0' + c % 10u));
        }
        ch('A');
    }
};

// Cell text: written through a span one short of the array, so the trailing NUL of the value-initialised array stays.
template <std::size_t N> Out cell_out(char (&a)[N]) { return Out{std::span<char>(a, N - 1)}; }

const pd::LimTech &tech_of(const pd::LimConfig &c, Tech t) { return t == Tech::Fixed ? c.fixed : t == Tech::Pps ? c.pps : c.avs; }

Tech kind_of(pd::PdoType p) { return p == pd::PdoType::Pps ? Tech::Pps : p == pd::PdoType::Avs ? Tech::Avs : Tech::Fixed; }

// A kept cell's bracket: the offer clamped by the limit, or the limit alone (no caps), or "no caps".
void put_cur(Cell &c, std::uint16_t offer_ma, std::uint16_t lim_ma, bool caps) {
    Out o = cell_out(c.cur);
    if (caps && offer_ma) o.amps(lim_ma ? std::min(offer_ma, lim_ma) : offer_ma);
    else if (lim_ma) o.amps(lim_ma);
    else if (!caps) o.str(K2_P("no caps"));
}

void put_label(Cell &c, const char *s) {
    Out o = cell_out(c.label);
    o.str(s);
}

void dropped(Cell &c, Tech by) {
    c.badge = Badge::Dropped;
    Out o = cell_out(c.cur);
    o.str(K2_P("cut by "));
    o.str(by == Tech::Fixed ? "PD" : by == Tech::Pps ? "PPS" : "AVS");
}

std::uint16_t pps_grid_lo(const Offer &o) {
    const std::uint16_t lo = std::max<std::uint16_t>(o.pps_lo, pd::kLimMinMv);
    return static_cast<std::uint16_t>((lo + pd::kLimPpsStepMv - 1u) / pd::kLimPpsStepMv * pd::kLimPpsStepMv);
}
int pps_grid_n(const Offer &o) {   // the 0.5 V steps below the top
    const std::uint16_t lo = pps_grid_lo(o);
    return o.pps_hi > lo ? (o.pps_hi - lo - 1) / pd::kLimPpsStepMv + 1 : 0;
}

}  // namespace

std::size_t put_volts(std::span<char> out, std::uint16_t mv) {
    Out o{out};
    o.volts(mv, true);
    return o.n;
}

std::size_t put_amps(std::span<char> out, std::uint16_t ma) {
    Out o{out};
    o.amps(ma);
    return o.n;
}

Offer offer_of(std::span<const pd::Pdo> pdos) {
    Offer o;
    for (const pd::Pdo &p : pdos) {
        if (p.type == pd::PdoType::Fixed && p.max_mv >= 5000 && p.max_mv <= pd::kLimMaxMv) {
            int k = 0;
            while (k < o.nfx && o.fx_mv[k] != p.max_mv) k++;
            if (k == o.nfx) {
                if (o.nfx >= pd::kMaxPdos) continue;
                o.fx_mv[o.nfx] = p.max_mv;
                o.fx_ma[o.nfx++] = p.max_ma;
            } else {
                o.fx_ma[k] = std::max(o.fx_ma[k], p.max_ma);
            }
        } else if (p.type == pd::PdoType::Pps) {
            o.pps_lo = o.pps ? std::min(o.pps_lo, p.min_mv) : p.min_mv;
            o.pps_hi = std::max(o.pps_hi, p.max_mv);
            o.pps_ma = std::max(o.pps_ma, p.max_ma);
            o.pps = true;
        } else if (p.type == pd::PdoType::Avs && (p.raw >> 28) == 0xE) {
            o.avs = true;
            o.avs15_ma = std::max<std::uint16_t>(o.avs15_ma, static_cast<std::uint16_t>(((p.raw >> 10) & 0x3FFu) * 10u));
            o.avs20_ma = std::max(o.avs20_ma, p.max_ma);
        }
    }
    for (int i = 1; i < o.nfx; i++)
        for (int j = i; j > 0 && o.fx_mv[j] < o.fx_mv[j - 1]; j--) {
            std::swap(o.fx_mv[j], o.fx_mv[j - 1]);
            std::swap(o.fx_ma[j], o.fx_ma[j - 1]);
        }
    o.caps = !pdos.empty();
    if (o.caps) return o;
    o.nfx = static_cast<std::uint8_t>(std::size(kDefFx));
    std::copy(std::begin(kDefFx), std::end(kDefFx), o.fx_mv);
    o.pps = o.avs = true;
    o.pps_lo = kDefPpsLo;
    o.pps_hi = kDefPpsHi;
    return o;
}

bool offered(const Offer &o, Tech t) { return t == Tech::Fixed || (t == Tech::Pps ? o.pps : o.avs); }

namespace {
using Words = std::array<std::uint32_t, 7>;
std::size_t forge_words(std::span<const pd::Pdo> pdos, const pd::LimConfig &cfg, Words &out) {
    Words raw{};
    const std::size_t rn = std::min(pdos.size(), raw.size());
    for (std::size_t i = 0; i < rn; i++) raw[i] = pdos[i].raw;
    return pd::forge_caps({raw.data(), rn}, cfg, out);
}
[[gnu::noinline]] pd::LimConfig with_keep(pd::LimConfig c, bool keep) {
    c.keep_cut = keep;
    return c;
}
}  // namespace

std::size_t choice(std::span<const pd::Pdo> pdos, const pd::LimConfig &cfg, bool keep, std::span<char> out) {
    Out s{out.first(std::min(out.size(), kChoiceMax))};
    const Forged d = forge(pdos, with_keep(cfg, false)), k = forge(pdos, with_keep(cfg, true));
    if (keep) {   // the fixed objects only the keep forge carries: positions d.nfx .. k.nfx-1 of the fixed run
        s.str(K2_P("keep "));
        Words w{};
        const std::size_t n = forge_words(pdos, with_keep(cfg, true), w);
        std::uint16_t lo = 0, hi = 0;
        for (std::size_t i = 0, fx = 0; i < n; i++) {
            if (kind_of(pdos[i].type) != Tech::Fixed) continue;
            if (fx++ >= d.nfx) {
                lo = lo ? lo : pdos[i].max_mv;
                hi = pdos[i].max_mv;
            }
        }
        if (lo != hi) {
            s.volts(lo, false);
            s.ch('-');
        }
        s.volts(hi, true);
        s.ch(' ');
        s.amps(pd::kLimStepMa);
    } else {
        s.str(K2_P("drop "));
        const bool pps = k.pps && !d.pps, avs = k.avs && !d.avs;
        if (pps) s.str("PPS");
        if (pps && avs) s.ch('+');
        if (avs) s.str("AVS");
    }
    return s.n;
}

Forged forge(std::span<const pd::Pdo> pdos, const pd::LimConfig &cfg) {
    Forged f;
    Words out{};
    const std::size_t rn = std::min(pdos.size(), out.size());
    const std::size_t fn = forge_words(pdos, cfg, out);
    if (rn) {
        Words other{};
        const std::size_t on = forge_words(pdos, with_keep(cfg, !cfg.keep_cut), other);
        f.can_keep = (cfg.keep_cut ? fn > on : on > fn);
    }
    for (std::size_t i = 0; i < fn; i++) {
        const pd::Pdo p = pd::decode_pdo(out[i]);
        const Tech k = kind_of(p.type);
        f.nfx = static_cast<std::uint8_t>(f.nfx + (k == Tech::Fixed));
        f.pps = f.pps || k == Tech::Pps;
        f.avs = f.avs || k == Tech::Avs;
        f.peak_mw = std::max(f.peak_mw, p.max_mw);
    }
    if (cfg.limit_mw) f.peak_mw = std::min(f.peak_mw, cfg.limit_mw);
    if (fn < rn) {
        f.cut = true;
        f.cut_by = kind_of(pdos[fn].type);
    }
    return f;
}

void row_of(const Offer &o, Tech t, const pd::LimConfig &cfg, const Forged &f, Row &out) {
    out = Row{};
    if (!offered(o, t)) {
        out.n = 1;
        out.cells[0].badge = Badge::None;
        put_label(out.cells[0], K2_P("not offered"));
        return;
    }
    const pd::LimTech &lt = tech_of(cfg, t);
    if (t == Tech::Fixed) {
        for (int i = 0; i < o.nfx && out.n < kMaxCells; i++) {
            Cell &c = out.cells[out.n++];
            cell_out(c.label).volts(o.fx_mv[i], true);
            // the watt ceiling ends the list too (never the 5 V object: it stays, clamped)
            const bool over = (lt.max_mv && o.fx_mv[i] > lt.max_mv) ||
                              (cfg.limit_mw && o.caps && i > 0 && std::uint32_t(o.fx_mv[i]) * o.fx_ma[i] / 1000u > cfg.limit_mw);
            c.badge = !lt.enabled ? Badge::Off : over ? Badge::Over : Badge::Kept;
            if (c.badge == Badge::Kept) put_cur(c, o.fx_ma[i], lt.max_ma, o.caps);
            else if (over && cfg.keep_cut && i < f.nfx) {   // kept past the cut for an APDO, at one step
                c.badge = Badge::Kept;
                put_cur(c, pd::kLimStepMa, 0, true);
            }
        }
        return;
    }
    // A kind the draft keeps that the forged list still loses: an earlier object outside the limit ends the list before it.
    const bool lost = lt.enabled && o.caps && !(t == Tech::Pps ? f.pps : f.avs);
    if (t == Tech::Pps) {   // one range badge, split at the cut
        Cell &a = out.cells[out.n++];
        const bool split = lt.enabled && !lost && lt.max_mv && lt.max_mv < o.pps_hi;
        Out l = cell_out(a.label);
        l.volts(o.pps_lo, false);
        l.ch('-');
        l.volts(split ? lt.max_mv : o.pps_hi, true);
        if (split) {
            Cell &b = out.cells[out.n++];
            cell_out(b.label).volts(o.pps_hi, true);
            b.badge = Badge::Over;
        }
        if (!lt.enabled) a.badge = Badge::Off;
        else if (lost) dropped(a, f.cut_by);
        else put_cur(a, o.pps_ma, lt.max_ma, o.caps);
        return;
    }
    out.n = 2;   // SPR AVS: its 9-15 V and 15-20 V current fields
    put_label(out.cells[0], K2_P("9-15V"));
    put_label(out.cells[1], K2_P("15-20V"));
    const std::uint16_t ma[2] = {o.avs15_ma, o.avs20_ma};
    for (int i = 0; i < 2; i++) {
        Cell &c = out.cells[i];
        if (!lt.enabled) c.badge = Badge::Off;
        else if (lost) dropped(c, f.cut_by);
        else if (i == 1 && lt.max_mv == 15000) c.badge = Badge::Over;
        else put_cur(c, ma[i], lt.max_ma, o.caps);
    }
}

std::size_t summary(const Offer &o, const Forged &f, bool peak, std::span<char> out) {
    Out s{out.first(std::min(out.size(), kSummaryMax))};
    if (!o.caps) {
        s.str(K2_P("no caps"));
        return s.n;
    }
    s.u(f.nfx);
    s.str(" PDO");
    if (f.pps) s.str("+PPS");
    if (f.avs) s.str("+AVS");
    s.str(peak ? ", " : " ");
    s.u(pd::lim_watts(f.peak_mw));
    s.str(peak ? K2_P("W peak") : "W");
    return s.n;
}

int volt_count(const Offer &o, Tech t) {
    if (t == Tech::Fixed) return std::max(1, int(o.nfx));
    if (t == Tech::Pps) return 2 + pps_grid_n(o);
    return 3;
}

std::int32_t volt_at(const Offer &o, Tech t, int i) {
    const int n = volt_count(o, t);
    if (i < 0 || i >= n - 1) return 0;   // Max
    if (t == Tech::Fixed) return o.fx_mv[i];
    if (i == 0) return -1;               // Off
    if (t == Tech::Pps) return pps_grid_lo(o) + (i - 1) * pd::kLimPpsStepMv;
    return 15000;
}

int volt_index(const Offer &o, Tech t, const pd::LimTech &lt) {
    const int n = volt_count(o, t);
    if (!lt.enabled) return 0;   // Off (Fixed: its lowest step)
    if (lt.max_mv == 0) return n - 1;
    for (int i = 0; i < n - 1; i++)
        if (volt_at(o, t, i) == lt.max_mv) return i;
    return n - 1;
}

std::uint16_t volt_top(const Offer &o, Tech t) {
    if (t == Tech::Fixed) return o.nfx ? o.fx_mv[o.nfx - 1] : 5000;
    return t == Tech::Pps ? o.pps_hi : 20000;
}

std::uint16_t amp_offer(std::span<const pd::Pdo> pdos, const Offer &o, Tech t, std::uint16_t mv) {
    std::uint16_t m = 0;
    if (o.caps)
        m = t == Tech::Fixed ? pd::lim_fixed_offer_ma(pdos, mv) : t == Tech::Pps ? pd::lim_pps_offer_ma(pdos, mv)
                                                                                 : pd::lim_avs_offer_ma(pdos, mv);
    return m ? std::min(m, pd::kLimMaxMa) : pd::kLimMaxMa;
}

int amp_count(std::uint16_t offer_ma) { return pd::lim_amp_count(offer_ma); }

std::uint16_t amp_at(std::uint16_t offer_ma, int i) {
    return i >= 0 && i < amp_count(offer_ma) - 1 ? pd::lim_amp_at(offer_ma, i + 1) : 0;
}

int amp_index(std::uint16_t offer_ma, std::uint16_t ma) {
    const int n = amp_count(offer_ma);
    for (int i = 0; ma && i < n - 1; i++)
        if (amp_at(offer_ma, i) == ma) return i;
    return n - 1;
}

}  // namespace k2::limrows
