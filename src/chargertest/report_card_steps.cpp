// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/chargertest/report_card_steps.hpp"

#include "k2/chargertest/bit_reader.hpp"

#include <array>
#include <cstring>

namespace k2::report_card::steps {
namespace {

constexpr ct::Group group_of(ct::Algorithm a) {
    using A = ct::Algorithm;
    using G = ct::Group;
    switch (a) {
    case A::Qc2:
    case A::Qc2ClassB: return G::Qc2;
    case A::Qc3:
    case A::Qc3ClassB: return G::Qc3;
    case A::Qc3Plus: return G::Qc3Plus;
    case A::Afc: return G::Afc;
    case A::Fcp: return G::Fcp;
    case A::Scp: return G::Scp;
    case A::Vooc: return G::Vooc;
    case A::SuperVooc: return G::SuperVooc;
    case A::SuperVooc65: return G::SuperVooc65;
    case A::Ufcs: return G::Ufcs;
    case A::Vivo: return G::Vivo;
    default: return G::Pd;
    }
}

struct BitW {
    std::uint8_t* p;
    unsigned cap_bits;
    unsigned pos = 0;
    bool over = false;
    void put(std::uint32_t v, unsigned n) {
        for (unsigned i = 0; i < n; ++i, ++pos) {
            if (pos >= cap_bits) { over = true; return; }
            if (v >> i & 1u) p[pos >> 3] = static_cast<std::uint8_t>(p[pos >> 3] | (1u << (pos & 7u)));
        }
    }
};

using detail::BitR;

constexpr unsigned word_mv(std::uint32_t w) { return (w >> 30) == 0 ? ((w >> 10) & 0x3FFu) * 50u : 0u; }
constexpr unsigned word_ma(std::uint32_t w) {
    return (w >> 30) == 0 ? (w & 0x3FFu) * 10u : (w >> 30) == 3 ? (w & 0x7Fu) * 50u : 0u;
}

constexpr bool has_pos(ct::Group g) { return g == ct::Group::Pd; }
constexpr bool has_word(ct::Group g, unsigned ver) {
    return g == ct::Group::Pd || g == ct::Group::Ufcs || (ver >= 2 && g == ct::Group::Scp) || (ver >= 3 && g == ct::Group::Qc3);
}
constexpr unsigned widx_bits(unsigned nw) { return nw == 0 ? 0u : nw == 1 ? 1u : nw <= 3 ? 2u : nw <= 7 ? 3u : 4u; }

constexpr bool same_key(const ct::Step& a, const ct::Step& b) {
    return a.algorithm == b.algorithm && a.group == b.group && a.pos == b.pos && a.continuous == b.continuous &&
           a.avs == b.avs && a.hunt == b.hunt && a.pdo == b.pdo;
}

}  // namespace

std::size_t encode(std::span<const ct::Step> steps, std::span<std::uint8_t> out, std::uint8_t dropped, const ct::DeepChecks* deep) {
    if (steps.size() > ct::kMaxSteps || out.size() < 2) return 0;
    std::array<std::uint32_t, kMaxWords> words{};
    unsigned nw = 0;
    for (const ct::Step& s : steps) {
        if (!s.pdo) continue;
        bool seen = false;
        for (unsigned i = 0; i < nw; ++i) seen |= words[i] == s.pdo;
        if (seen) continue;
        if (nw == kMaxWords) return 0;
        words[nw++] = s.pdo;
    }
    // 3 only when a QC3 row carries a word (the Deep QC3 sweep's range): a card without one stays readable by format-2 readers
    dropped = std::min<std::uint8_t>(dropped, 127);
    const bool dk = deep && deep->any();
    const unsigned ver = dk ? 5u : dropped ? 4u : std::any_of(steps.begin(), steps.end(), [](const ct::Step& s) { return s.group == ct::Group::Qc3 && s.pdo; }) ? 3u : 2u;
    std::memset(out.data(), 0, out.size());
    BitW w{out.data() + 2, unsigned(out.size() - 2) * 8u};
    w.put(ver, 3);
    w.put(unsigned(steps.size()), 7);
    w.put(nw, 4);
    if (ver >= 4) w.put(dropped, 7);
    if (ver >= 5) {
        w.put(unsigned(deep->divider), 3); w.put(unsigned(deep->switching), 4); w.put(deep->sw_unit, 4);
        for (const auto& c : deep->cable) { w.put(unsigned(c.st), 4); w.put(c.epr ? 1u : 0u, 1); w.put(c.top_50ma, 8); w.put(c.fp, 16); }
    }
    for (unsigned i = 0; i < nw; ++i) {
        w.put(words[i] & 0xFFFFu, 16);
        w.put(words[i] >> 16, 16);
    }
    const unsigned wb = widx_bits(nw);
    const ct::Step* prev = nullptr;
    for (const ct::Step& s : steps) {
        unsigned widx = 0;
        for (unsigned i = 0; i < nw && s.pdo; ++i)
            if (words[i] == s.pdo) widx = i + 1;
        if (s.ma % 10 || s.ma > 10230 || s.tries > 7 || s.pos > 15) return 0;
        if ((!has_pos(s.group) && s.pos) || (!has_word(s.group, ver) && s.pdo)) return 0;

        const bool k = prev && same_key(*prev, s);
        w.put(k ? 1u : 0u, 1);
        if (!k) {
            w.put(unsigned(s.algorithm), 5);
            const bool g = s.group != group_of(s.algorithm);
            w.put(g ? 1u : 0u, 1);
            if (g) w.put(unsigned(s.group), 4);
            if (has_pos(s.group)) w.put(s.pos, 4);
            w.put(s.continuous ? 1u : 0u, 1);
            w.put(s.avs ? 1u : 0u, 1);
            w.put(s.hunt ? 1u : 0u, 1);
            if (has_word(s.group, ver) && wb) w.put(widx, wb);
        }

        if (s.verdict == ct::Verdict::Pass) w.put(0, 2);
        else if (s.verdict == ct::Verdict::Fail) w.put(1, 2);
        else if (s.verdict == ct::Verdict::Skip) w.put(2, 2);
        else { w.put(3, 2); w.put(unsigned(s.verdict), 3); }

        const unsigned wmv = s.pdo ? word_mv(s.pdo) : 0u;
        const unsigned def_mv = wmv ? wmv : (prev ? prev->mv : 5000u);
        const int dmv = prev ? int(s.mv) - int(prev->mv) : 0;
        if (s.mv == def_mv) {
            w.put(0, 2);
        } else if (prev && dmv % 20 == 0 && dmv >= -640 && dmv <= 620) {
            w.put(1, 2);
            w.put(std::uint32_t(dmv / 20) & 0x3Fu, 6);
        } else if (s.mv % 100 == 0 && s.mv / 100 < 512) {
            w.put(2, 2);
            w.put(s.mv / 100u, 9);
        } else {
            w.put(3, 2);
            w.put(s.mv, 16);
        }

        const int d = int(s.measured_mv) - int(s.mv);
        if (!s.measured_mv) w.put(0, 2);
        else if (d >= -64 && d < 64) { w.put(1, 2); w.put(std::uint32_t(d) & 0x7Fu, 7); }
        else if (d >= -1024 && d < 1024) { w.put(2, 2); w.put(std::uint32_t(d) & 0x7FFu, 11); }
        else { w.put(3, 2); w.put(s.measured_mv, 16); }

        if (!s.ma) w.put(0, 2);
        else if (s.pdo && word_ma(s.pdo) == s.ma) w.put(1, 2);
        else if (prev && s.ma == prev->ma) w.put(2, 2);
        else { w.put(3, 2); w.put(s.ma / 10u, 10); }

        const bool x = s.reason != ct::Reason::None || s.detail || s.tries;
        w.put(x ? 1u : 0u, 1);
        if (x) {
            w.put(unsigned(s.reason), 6);
            w.put(s.detail, 8);
            w.put(s.tries, 3);
        }
        prev = &s;
    }
    if (w.over || w.pos == 0 || w.pos > 0xFFFFu) return 0;
    out[0] = std::uint8_t(w.pos);
    out[1] = std::uint8_t(w.pos >> 8);
    return 2 + (w.pos + 7) / 8;
}

static_assert(unsigned(ct::Unit::Count) < 16 && ct::kDividerMax < 8 && ct::kSwitchingMax < 16 && ct::kCableSkipMax < 16, "format 5 field widths");
std::size_t decode(std::span<const std::uint8_t> blob, std::span<ct::Step> out, std::uint8_t* dropped, ct::DeepChecks* deep) {
    if (!blob_valid(blob)) return 0;
    const unsigned nbits = blob_bits(blob);
    BitR r{blob.data() + 2, nbits};
    const unsigned ver = r.get(3);
    if (ver < 1 || ver > kVer) return 0;
    const unsigned n = r.get(7), nw = r.get(4);
    const unsigned drop = ver >= 4 ? r.get(7) : 0u;
    if (dropped) *dropped = std::uint8_t(drop);
    ct::DeepChecks dc{};
    if (ver >= 5) {
        const unsigned dv = r.get(3), sw = r.get(4), su = r.get(4);
        dc.divider = dv <= ct::kDividerMax ? ct::Divider(dv) : ct::Divider::Unknown;
        dc.switching = sw <= ct::kSwitchingMax ? ct::Switching(sw) : ct::Switching::NotRun;
        dc.sw_unit = std::uint8_t(su <= unsigned(ct::Unit::Count) ? su : 0u);
        for (auto& c : dc.cable) {
            const unsigned st = r.get(4);
            c.st = st <= ct::kCableSkipMax ? ct::CableSkip(st) : ct::CableSkip::NotRun;
            c.epr = r.get(1) != 0; c.top_50ma = std::uint8_t(r.get(8)); c.fp = std::uint16_t(r.get(16));
        }
    }
    if (deep) *deep = dc;
    if (n > out.size() || nw > kMaxWords) return 0;
    std::array<std::uint32_t, kMaxWords> words{};
    for (unsigned i = 0; i < nw; ++i) {
        const std::uint32_t lo = r.get(16);
        words[i] = lo | r.get(16) << 16;
    }
    const unsigned wb = widx_bits(nw);
    ct::Step key{};
    for (unsigned i = 0; i < n; ++i) {
        ct::Step s{};
        if (r.get(1) && i) {
            s = key;
        } else {
            s.algorithm = ct::Algorithm(r.get(5));
            s.group = r.get(1) ? ct::Group(r.get(4)) : group_of(s.algorithm);
            if (has_pos(s.group)) s.pos = std::uint8_t(r.get(4));
            s.continuous = r.get(1) != 0;
            s.avs = r.get(1) != 0;
            s.hunt = r.get(1) != 0;
            if (has_word(s.group, ver) && wb) {
                const unsigned wi = r.get(wb);
                s.pdo = wi && wi <= nw ? words[wi - 1] : 0;
            }
            key = s;
        }
        const unsigned vc = r.get(2);
        s.verdict = vc == 0 ? ct::Verdict::Pass
                  : vc == 1 ? ct::Verdict::Fail
                  : vc == 2 ? ct::Verdict::Skip
                            : ct::Verdict(r.get(3));

        const unsigned wmv = s.pdo ? word_mv(s.pdo) : 0u;
        const unsigned prev_mv = i ? out[i - 1].mv : 5000u;
        switch (r.get(2)) {
        case 0: s.mv = std::uint16_t(wmv ? wmv : prev_mv); break;
        case 1: s.mv = std::uint16_t(int(prev_mv) + r.get_signed(6) * 20); break;
        case 2: s.mv = std::uint16_t(r.get(9) * 100u); break;
        default: s.mv = std::uint16_t(r.get(16)); break;
        }

        switch (r.get(2)) {
        case 1: s.measured_mv = std::uint16_t(int(s.mv) + r.get_signed(7)); break;
        case 2: s.measured_mv = std::uint16_t(int(s.mv) + r.get_signed(11)); break;
        case 3: s.measured_mv = std::uint16_t(r.get(16)); break;
        default: break;
        }

        switch (r.get(2)) {
        case 1: s.ma = std::uint16_t(word_ma(s.pdo)); break;
        case 2: s.ma = i ? out[i - 1].ma : 0; break;
        case 3: s.ma = std::uint16_t(r.get(10) * 10u); break;
        default: break;
        }

        if (r.get(1)) {
            s.reason = ct::Reason(r.get(6));
            s.detail = std::uint8_t(r.get(8));
            s.tries = std::uint8_t(r.get(3));
        }
        out[i] = s;
    }
    return r.bad ? 0 : n;
}

bool same(const ct::Step& a, const ct::Step& b) {
    return same_key(a, b) && a.tries == b.tries && a.mv == b.mv && a.ma == b.ma && a.measured_mv == b.measured_mv &&
           a.verdict == b.verdict && a.reason == b.reason && a.detail == b.detail;
}

}  // namespace k2::report_card::steps
