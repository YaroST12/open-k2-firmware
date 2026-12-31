// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Charger tab's offer rows: SPR, EPR, PPS and AVS, one group each, and the headline watts. Pure logic over PDO values
// (host-tested in tests/test_offer_rows.cpp); the page turns each Line into a row.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string_view>

#include "k2/core/round.hpp"
#include "k2/pd/pd.hpp"
#include "k2/ui/ui_match.hpp"

namespace k2::offers {

inline constexpr std::size_t kSprPositions = 7;   // positions 1..7 are SPR, EPR ones start at position 8

enum class Kind : uint8_t { None, Spr, Epr, Pps, Avs };

// Where a PDO of the source belongs. pos0 is the 0-based position. Battery and variable supplies have no row (as before).
constexpr Kind kind_of(const pd::Pdo &p, std::size_t pos0) {
    switch (p.type) {
    case pd::PdoType::Fixed: return pos0 >= kSprPositions ? Kind::Epr : Kind::Spr;
    case pd::PdoType::Pps: return Kind::Pps;
    case pd::PdoType::Avs: return Kind::Avs;
    default: return Kind::None;
    }
}

// PDO1 of a PD 3.x source carries "EPR Mode Capable" in bit 23 (reserved in PD 2.0); EPR chunks prove it too.
inline bool epr_capable(const pd::SourceCaps &c) {
    return c.epr || (c.valid && c.spec_rev == 2 && c.num_pdos && c.pdos[0].type == pd::PdoType::Fixed && (c.pdos[0].raw & (1u << 23)));
}

// The PDO at a 0-based position: the caps' own, else, from position 8, the survey's EPR list (raw words, same positions).
inline pd::Pdo pdo_at(const pd::SourceCaps &c, std::size_t rows, std::span<const uint32_t> epr, std::size_t i) {
    if (i < rows && i < c.pdos.size() && c.pdos[i].type != pd::PdoType::Unknown) return c.pdos[i];
    if (i >= kSprPositions && i < epr.size()) return pd::decode_pdo(epr[i]);
    return {};
}

// How many offers the source lists, the EPR survey's included; the empty slots between the SPR and EPR ones are not offers.
inline std::size_t count(const pd::SourceCaps &c, std::size_t rows, std::span<const uint32_t> epr) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < pd::kMaxPdos; i++) n += pdo_at(c, rows, epr, i).type != pd::PdoType::Unknown;
    return n;
}

inline uint32_t pdo_mw(const pd::Pdo &p);
// The live charger's headline watts (Link Charger slice, Charger page header): its top mode, the largest offer power of the list
// in hand (fixed V x I, PPS max V x max A, AVS its PDP field; the EPR list merged in when the caller has it). Never the
// Source_Capabilities_Extended PDP: a ZIMI 50W lists 45W at most (user 2026-12-05). Cards keep the PDP in their names.
inline uint32_t top_mode_mw(std::span<const pd::Pdo> p) {
    uint32_t mw = 0;
    for (const pd::Pdo &o : p) mw = std::max(mw, pdo_mw(o));
    return mw;
}

struct Summary { bool pps = false, avs = false, epr = false; };   // what the identity chips say

inline Summary summarize(const pd::SourceCaps &c, std::size_t rows, std::span<const uint32_t> epr) {
    Summary s;
    s.epr = c.epr;
    for (std::size_t i = 0; i < pd::kMaxPdos; i++) {
        const Kind k = kind_of(pdo_at(c, rows, epr, i), i);
        s.pps = s.pps || k == Kind::Pps;
        s.avs = s.avs || k == Kind::Avs;
        s.epr = s.epr || k == Kind::Epr;
    }
    return s;
}

// One row. cut > 0 splits the text there: the head in volts, the tail (a current, or the watts of an AVS) in its own colour.
struct Line {
    const char *key;
    std::string_view text;
    uint8_t cut;
    bool tail_watts;
    bool dim;
    bool used = false;                // the offer in use is in this row
    uint8_t use_at = 0, use_n = 0;    // its level's cells when the row holds several ("9" of "5/9/15V 3A"); 0 = the whole row is it
};

// Takes each Line as it closes (a plain function: one copy of the builders below for every caller).
struct Emit {
    void *ctx;
    void (*fn)(void *, const Line &);
    void operator()(const Line &l) const { fn(ctx, l); }
};

// "5/9/15V 3A": the fixed PDOs fed to add() in order, a row per current and per line of `cells`; every row ends with its own
// current (so no row reads as another group's). Emit gets a Line when a row closes.
class FixedRun {
public:
    explicit FixedRun(const char *key) : key_(key) {}
    void add(const pd::Pdo &p, std::size_t cells, Emit emit, bool used = false) {
        StrBuf<12> vs, as;
        vs.put_exact(p.max_mv);
        put_a(as, p.max_ma);
        const std::size_t joined = head_.view().size() + (head_.view().empty() ? 0 : 1) + vs.view().size();
        if (!head_.view().empty() && (p.max_ma != cur_ma_ || joined + 2 + as.view().size() > cells)) flush(emit);
        if (!head_.view().empty()) { head_.put_char('/'); many_ = true; }
        if (used) { used_ = true; use_at_ = static_cast<uint8_t>(head_.size()); use_n_ = static_cast<uint8_t>(vs.size()); }
        head_.put(vs.view());
        cur_ma_ = p.max_ma;
    }
    void flush(Emit emit) {
        if (head_.view().empty()) return;
        StrBuf<28> v;
        v.fmt<"%sV">(head_.c_str());
        const uint8_t cut = static_cast<uint8_t>(v.view().size());
        v.fmt<" %mA">(cur_ma_);
        emit(Line{key_, v.view(), cut, false, false, used_, use_at_, many_ ? use_n_ : uint8_t(0)});
        head_.clear();
        any_ = true;
        used_ = many_ = false;
        use_at_ = use_n_ = 0;
    }
    bool any() const { return any_; }

private:
    const char *key_;
    StrBuf<28> head_;   // the voltages of the open row
    uint16_t cur_ma_ = 0;
    uint8_t use_at_ = 0, use_n_ = 0;
    bool any_ = false, used_ = false, many_ = false;
};

// "3.3-21V 5A", or with `watts` "15-28V 140W" (an AVS range is rated in watts).
inline void range_line(const char *key, const pd::Pdo &p, bool watts, Emit emit, bool used = false) {
    StrBuf<28> v;
    if (p.min_mv != p.max_mv) v.fmt<"%m-">(p.min_mv);
    v.fmt<"%mV">(p.max_mv);
    const uint8_t cut = static_cast<uint8_t>(v.view().size());
    if (watts) v.fmt<" %wW">(p.max_mw);
    else v.fmt<" %mA">(p.max_ma);
    emit(Line{key, v.view(), cut, watts, false, used});
}

inline bool fixed_rows(Kind want, const char *key, const pd::SourceCaps &c, std::size_t rows, std::span<const uint32_t> epr,
                std::size_t cells, Emit emit, int used) {
    FixedRun run(key);
    for (std::size_t i = 0; i < pd::kMaxPdos; i++) {
        const pd::Pdo p = pdo_at(c, rows, epr, i);
        if (kind_of(p, i) == want) run.add(p, cells, emit, int(i) == used);
    }
    run.flush(emit);
    return run.any();
}

// One row per PPS or AVS APDO.
inline bool range_rows(Kind want, const char *key, const pd::SourceCaps &c, std::size_t rows, std::span<const uint32_t> epr, Emit emit,
                       int used) {
    bool any = false;
    for (std::size_t i = 0; i < pd::kMaxPdos; i++) {
        const pd::Pdo p = pdo_at(c, rows, epr, i);
        if (kind_of(p, i) != want) continue;
        range_line(key, p, want == Kind::Avs, emit, int(i) == used);
        any = true;
    }
    return any;
}

// The four groups, in order: PD (SPR fixed), EPR, PPS, AVS. A group with no offer is a dim "none"; an EPR-capable source whose EPR
// list was not read says why in `epr_word` (the survey's word, "" when it has none). `used`: the 0-based position of the offer in
// use, -1 for none.
inline void rows(const pd::SourceCaps &c, std::size_t nrows, std::span<const uint32_t> epr, bool epr_is_capable, const char *epr_word,
          std::size_t cells, Emit emit, int used = -1) {
    auto none = [&](const char *key, const char *text) { emit(Line{key, text, 0, false, true}); };
    if (!fixed_rows(Kind::Spr, "PD", c, nrows, epr, cells, emit, used)) none("PD", "none");   // the keys are the kit's kind words (badges)
    if (!fixed_rows(Kind::Epr, "EPR", c, nrows, epr, cells, emit, used)) none("EPR", epr_is_capable && epr_word[0] ? epr_word : "none");
    if (!range_rows(Kind::Pps, "PPS", c, nrows, epr, emit, used)) none("PPS", "none");
    if (!range_rows(Kind::Avs, "AVS", c, nrows, epr, emit, used)) none("AVS", "none");
}

// ---- The Link Overview's Stack rows (UI_SYSTEM 5.17) --------------------------------------------------------------------
// One row per offer, best first: fixed PDOs of one kind and current share a row ("5/9/12/15V 3A", the watts of the top
// level), PPS / AVS / EPR fixed one row each; the active mode (the live contract, the requested PDO) is always its own row.
enum class StackKind : uint8_t { Pd, Pps, Avs, Epr };
inline constexpr std::size_t kStackCells = 13;   // the value text's cells: "5/9/12/15V 3A", "3.3-21V 3.25A"
inline constexpr char kStackSep = '/';           // between the volts of a shared row

struct StackItem {
    StackKind kind = StackKind::Pd;
    bool live = false;
    uint16_t mask = 0;     // its PDOs (bit i = pdos[i]); 0 = a row from the request alone
    uint16_t ma = 0;       // a fixed row's current; a request row's current
    uint16_t top_mv = 0;   // the highest level (a range's top; a request row's volts)
    uint32_t mw = 0;       // its watts: the top level's, a range's PDP
};
static_assert(sizeof(StackItem) == 12);   // a model holds 12, on the Link pages' paint path
struct StackModel {
    StackItem item[pd::kMaxPdos + 1];
    uint8_t n = 0;
};

[[gnu::noinline]] constexpr StackKind stack_kind(const pd::Pdo &p) {
    return p.type == pd::PdoType::Pps ? StackKind::Pps
         : p.type == pd::PdoType::Avs ? StackKind::Avs
         : p.max_mv > 20000           ? StackKind::Epr
                                      : StackKind::Pd;
}
inline uint32_t pdo_mw(const pd::Pdo &p) { return pd::power_mw(p); }
inline std::size_t volt_cells(uint32_t mv) { StrBuf<8> s; put_v(s, mv); return s.view().size(); }
inline std::size_t amp_cells(uint32_t ma) { StrBuf<8> s; put_a(s, ma); return s.view().size(); }

// Inserts "it" in order: more watts first, equal watts the higher volts first, else after the rows already there.
inline void stack_add(StackModel &m, const StackItem &it) {
    if (m.n >= std::size(m.item)) return;
    std::size_t at = m.n;
    while (at > 0 && (m.item[at - 1].mw < it.mw || (m.item[at - 1].mw == it.mw && m.item[at - 1].top_mv < it.top_mv))) {
        m.item[at] = m.item[at - 1];
        at--;
    }
    m.item[at] = it;
    m.n++;
}

// The rows of a PDO list (a source's caps or a sink's PDOs). live = the 0-based index of the active PDO, -1 for none.
// Battery and variable PDOs have no row. A shared row takes its levels from the lowest up while its text stays within
// "cells", so a long run splits ("5/9/12/15V 3A" + "20V 3A").
inline StackModel build_stack(std::span<const pd::Pdo> p, int live, std::size_t cells = kStackCells) {
    StackModel m;
    const std::size_t np = p.size() < 16 ? p.size() : 16;
    uint16_t done = 0;
    for (std::size_t i = 0; i < np; i++)
        if (p[i].type != pd::PdoType::Fixed && p[i].type != pd::PdoType::Pps && p[i].type != pd::PdoType::Avs)
            done = uint16_t(done | 1u << i);   // no row
    for (;;) {
        int lo = -1;   // the lowest open PDO starts the next row
        for (std::size_t i = 0; i < np; i++)
            if (!(done & 1u << i) && (lo < 0 || p[i].max_mv < p[std::size_t(lo)].max_mv)) lo = int(i);
        if (lo < 0) break;
        const pd::Pdo &a = p[std::size_t(lo)];
        StackItem it{stack_kind(a), lo == live, uint16_t(1u << lo), a.max_ma, a.max_mv, pdo_mw(a)};
        done = uint16_t(done | it.mask);
        if (a.type == pd::PdoType::Fixed && !it.live) {
            std::size_t used = volt_cells(a.max_mv);
            for (;;) {   // the next level up of the same kind and current
                int nx = -1;
                for (std::size_t i = 0; i < np; i++) {
                    const pd::Pdo &b = p[i];
                    if ((done & 1u << i) || int(i) == live || b.type != pd::PdoType::Fixed || b.max_ma != a.max_ma ||
                        stack_kind(b) != it.kind)
                        continue;
                    if (nx < 0 || b.max_mv < p[std::size_t(nx)].max_mv) nx = int(i);
                }
                if (nx < 0) break;
                const pd::Pdo &b = p[std::size_t(nx)];
                const std::size_t more = used + 1 + volt_cells(b.max_mv);
                if (more + 2 + amp_cells(a.max_ma) > cells) break;
                used = more;
                done = uint16_t(done | 1u << nx);
                it.mask = uint16_t(it.mask | 1u << nx);
                it.top_mv = b.max_mv;
                it.mw = pdo_mw(b);
            }
        }
        stack_add(m, it);
    }
    return m;
}

// The rows a slice of "slots" shows: all when they fit, else slots - 1 rows and "+N more" in the last slot, the live row
// pinned into the last item slot when it would be hidden.
struct StackWindow {
    uint8_t idx[pd::kMaxPdos + 1];
    uint8_t n = 0, more = 0;
};
inline StackWindow stack_window(const StackModel &m, int slots) {
    StackWindow w;
    const int n = m.n, shown = n <= slots ? n : slots - 1;
    for (int i = 0; i < shown; i++) w.idx[w.n++] = uint8_t(i);
    if (shown < n) {
        w.more = uint8_t(n - shown);
        for (int i = shown; i < n && shown > 0; i++)
            if (m.item[i].live) w.idx[shown - 1] = uint8_t(i);
    }
    return w;
}

// A row's text: v = the volts ("5/9/12/15V", "3.3-21V"), cut = their length, then the amps ("3A"; an AVS row's PDP over
// its top volts); w = the right-hand watts ("45W").
inline void stack_text(const StackItem &it, std::span<const pd::Pdo> p, StrBufBase &v, uint8_t &cut, StrBufBase &w) {
    const std::size_t np = p.size() < 16 ? p.size() : 16;
    int first = -1;
    for (std::size_t i = 0; i < np && first < 0; i++)
        if (it.mask & 1u << i) first = int(i);
    if ((it.kind == StackKind::Pps || it.kind == StackKind::Avs) && first >= 0) {
        const pd::Pdo &a = p[std::size_t(first)];
        if (a.min_mv != a.max_mv) v.fmt<"%m-">(a.min_mv);
        put_v(v, a.max_mv);
    } else if (first >= 0) {
        uint16_t last = 0;   // the levels upwards
        for (;;) {
            int nx = -1;
            for (std::size_t i = 0; i < np; i++)
                if ((it.mask & 1u << i) && p[i].max_mv > last && (nx < 0 || p[i].max_mv < p[std::size_t(nx)].max_mv)) nx = int(i);
            if (nx < 0) break;
            if (last) v.put_char(kStackSep);
            last = p[std::size_t(nx)].max_mv;
            put_v(v, last);
        }
    } else {
        put_v(v, it.top_mv);
    }
    v.put_char('V');
    cut = static_cast<uint8_t>(v.view().size());
    v.fmt<" %mA">(it.ma);
    w.fmt<"%uW">((it.mw + 500u) / 1000u);
}

}  // namespace k2::offers
