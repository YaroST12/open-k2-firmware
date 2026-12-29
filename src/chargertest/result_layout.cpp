// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/chargertest/result_layout.hpp"
#include "k2/core/math_opt.hpp"
#include "k2/core/strpack.hpp"
#include "k2/pd/pd.hpp"
#include "k2/fastcharge/fc_engine.hpp"
#include "k2/chargertest/step_label.hpp"
#include "k2/chargertest/oem_watts.hpp"
#include "k2/chargertest/mi_unlock.hpp"
#include "k2/chargertest/text_out.hpp"
#include <algorithm>
#include <cstring>
#include <string_view>

namespace k2::result_layout {
namespace ct = charger_test;

bool noted(const ct::Step& s) {
    return s.verdict == ct::Verdict::Skip && (s.reason == ct::Reason::Advertised || s.reason == ct::Reason::LightLevel);
}
// A row skipped because its unit never answered (VOOC no opener after either wake, a protocol that sent no frame): "No reply".
bool is_no_answer(const ct::Step& x) {
    return x.verdict == ct::Verdict::Skip && x.reason == ct::Reason::Request && ct::no_reply(x.group, fc::Fail(x.detail));
}
bool is_lines_open(const ct::Step& x) { return x.verdict == ct::Verdict::Skip && x.reason == ct::Reason::LinesOpen; }
bool advertised(const ct::Step& s) { return s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::Advertised && s.group == ct::Group::Pd; }
bool caution(const ct::Step& s) {
    return s.verdict == ct::Verdict::Pass &&
           (s.reason == ct::Reason::Folded || s.reason == ct::Reason::Dips || s.reason == ct::Reason::StepResolution ||
            s.reason == ct::Reason::ProgCheck || s.reason == ct::Reason::QcFloor || s.reason == ct::Reason::ScpFloor ||
            s.reason == ct::Reason::MaxRefused || s.reason == ct::Reason::Capped);   // Capped on a Pass: a QC3 sweep below its top
}
const char* verdict_word(const ct::Step& s) {
    if (never_offered(s)) return K2_P("NOT OFFERED");
    switch (s.verdict) {
    case ct::Verdict::Pass: return caution(s) ? K2_P("CAUTION") : "PASS";
    case ct::Verdict::Fail: return s.reason == ct::Reason::Capped ? K2_P("CAPPED") : "FAIL";
    case ct::Verdict::Skip: return s.reason == ct::Reason::Advertised ? K2_P("LISTED") : s.reason == ct::Reason::LightLevel ? K2_P("NOT RUN") : "SKIP";
    case ct::Verdict::Running: return K2_P("RUNNING");
    default: return K2_P("PENDING");
    }
}
unsigned sweep_worst_mv(const ctsweep::View& v, uint8_t alg, uint8_t pos) {
    unsigned w = 0;
    for (const bool low : {false, true})
        if (const auto* r = v.find(alg, pos, low)) w = std::max(w, unsigned(std::abs(int(r->sum.worst_err))));
    return w;
}
bool deviates(const ct::Step& s, const ctsweep::View& v) {
    return ct::is_sweep(s) && s.verdict == ct::Verdict::Pass && s.reason != ct::Reason::Folded && s.reason != ct::Reason::Dips &&
           sweep_worst_mv(v, uint8_t(s.algorithm), s.pos) > kSweepPassMv;
}
bool caution(const ct::Step& s, const ctsweep::View& v) { return caution(s) || deviates(s, v); }
const ct::Step* step_caution(std::span<const ct::Step> steps, ct::Algorithm a, uint8_t pos) {
    const ct::Step* prog = nullptr;
    for (const auto& y : steps) {
        if (y.algorithm != a || y.pos != pos || y.hunt || y.verdict != ct::Verdict::Pass) continue;
        if (y.reason == ct::Reason::StepResolution) return &y;   // the walk's words name the whole range; a transition flag only one level
        if (y.reason == ct::Reason::ProgCheck && !prog) prog = &y;
    }
    return prog;
}
const char* verdict_word(const ct::Step& s, const ctsweep::View& v) { return deviates(s, v) ? K2_P("CAUTION") : verdict_word(s); }
Progress run_progress(std::span<const ct::Step> steps) {
    Progress p;
    for (const auto& s : steps) {
        if (s.verdict == ct::Verdict::Skip) continue;
        ++p.total;
        p.done += s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Fail;
    }
    return p;
}
using A = ct::Algorithm;
namespace {
// The card's writer (text_out.hpp) under this file's names: one copy of each helper in the image.
struct Out : report_card::detail::Out {
    Out(char* p, size_t cap) : report_card::detail::Out{p, cap} {}
    void put(char c) { ch(c); }
    void put(const char* s) { str(s); }
    void num(unsigned v) { u(v); }
};
// The chip words come from k2::step_label (one wording for the rows, the chips and the report card).
void put_text(Token& k, const char* s) { Out o{k.text, sizeof k.text}; o.put(s); }
// One step into a chip's tally. A Capped step is its own column: it is a fail by verdict, but the source delivered up to its
// ceiling, so the tone table reads it as "reached something" (amber), never as "none passed" (red).
void count(Tally& t, const ct::Step& y) {
    switch (y.verdict) {
    case ct::Verdict::Pass: caution(y) ? ++t.capped : ++t.pass; break;   // a fold, a step-walk miss or a transition flag is a caution: neither a pass nor a fail
    case ct::Verdict::Fail: y.reason == ct::Reason::Capped ? ++t.capped : ++t.fail; break;
    case ct::Verdict::Skip: noted(y) ? ++t.noted : ++t.skip; t.adv += advertised(y); break;
    default: ++t.pending; break;
    }
}
Tone tone(const ct::Step& x) {   // a chip of one step (a fixed level, a Xiaomi mode)
    if (never_offered(x)) return Tone::Dim;   // not offered, never Skipped (user, 2026-11-28)
    Tally t;
    count(t, x);
    return roll_up(t);
}
// Shared token emitter for Layout (into Layout::tokens), CompactGrid (into a single-row RowTokens before line wrapping),
// and on-demand row regeneration (row_tokens).
struct TokenBuf {
    Token* data = nullptr;
    uint8_t cap = 0;
    uint8_t* count = nullptr;
    uint8_t* cuts = nullptr;

    void put_str(char* dst, size_t dcap, std::string_view s) {
        char dec[48];
        s = strpack::unpack(s, dec);
        const size_t n = std::min(s.size(), dcap - 1);
        std::memcpy(dst, s.data(), n);
        dst[n] = 0;
        if (n < s.size()) cut();
    }
    void cut() { if (cuts && *cuts < 255) ++(*cuts); }
    // Of the tokens from `from` on, keeps the chips something was measured on (`unrun`: only those nothing was), each with its glued
    // tags; a plain word stays with the measured ones.
    [[gnu::noinline]] void split(unsigned from, bool unrun) {
        if (!data || !count) return;
        unsigned n = from;
        bool keep = false;
        for (unsigned i = from; i < *count; ++i) {
            const Token& k = data[i];
            if (!k.glue) keep = (k.chip && k.tone == Tone::Skip) == unrun;
            if (keep) data[n++] = k;
        }
        *count = static_cast<uint8_t>(n);
    }
    [[gnu::noinline]] Token* token(bool chip, Tone t, bool glue = false) {
        if (!data || !count) return nullptr;
        if (*count >= cap) { cut(); return nullptr; }
        Token& k = data[(*count)++];
        k = {}; k.chip = chip; k.tone = t; k.glue = glue;
        return &k;
    }
    void word(std::string_view s, Tone t) { if (Token* k = token(false, t)) put_str(k->text, sizeof k->text, s); }
    [[gnu::noinline]] void word(const char* s, Tone t) { word(std::string_view(s), t); }   // one strlen for every C-string caller
    // `s` as plain tokens: whole words packed into tokens of at most 13 characters (what a grid cell paints), so a long label wraps onto further grid
    // lines instead of being cut. `split_at_number`: the first word that starts with a digit opens a new token ("via PPS" |
    // "5-20V 5A"), keeping a range and its current together.
    [[gnu::noinline]] void phrase(std::string_view s, Tone t, bool split_at_number) {
        constexpr size_t kMax = 13;   // GridRowBuf::txt holds 13 characters; more would be cut on screen
        char dec[64];   // words are split on spaces: decode first
        s = strpack::unpack(s, dec);
        Token* cur = nullptr;
        size_t len = 0;
        bool numbered = false;
        while (!s.empty()) {
            while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
            const size_t sp = std::min(s.find(' '), s.size());
            const std::string_view w = s.substr(0, sp);
            s.remove_prefix(sp);
            if (w.empty()) break;
            if (split_at_number && !numbered && w.front() >= '0' && w.front() <= '9') { numbered = true; cur = nullptr; }
            if (cur && len + 1 + w.size() <= kMax) {
                cur->text[len++] = ' ';
                std::memcpy(cur->text + len, w.data(), w.size());
                len += w.size();
                cur->text[len] = 0;
            } else {
                cur = token(false, t);
                if (!cur) return;
                put_str(cur->text, sizeof cur->text, w);
                len = std::min(w.size(), kMax);
            }
        }
    }
};

[[gnu::noinline]] void wrap_row_tokens(std::span<const Token> toks, const Metrics& m,
                                      void (*emit)(void*, uint8_t first, uint8_t count, bool head), void* ctx, bool one_family = false) {
    if (toks.empty()) { emit(ctx, 0, 0, true); return; }
    uint8_t first = 0, count = 0;
    bool head = true;
    uint8_t word = 0;   // the family of the line's chips: 'P' (PPS), 'A' (AVS), 'E' (EPR fixed), 0 (any other)
    int x = 0, groups = 0, widest = 0;
    for (size_t i = 0; i < toks.size();) {
        size_t end = i + 1;
        int gw = token_width(toks[i], m);
        while (end < toks.size() && toks[end].glue) { gw += m.gap + token_width(toks[end], m); ++end; }
        if (m.cells) gw = cell_width(toks[i], m);   // the verdict grid: equal cells, only the head's volt text counts
        // A line breaks when the chips no longer fit: side by side (x), or in `groups` equal cells of the widest one's width.
        const bool full = m.cells ? (groups + 1) * (std::max(widest, gw) + m.gap) - m.gap > m.avail
                                  : x + m.gap + gw > m.avail;
        // One family, one line (user 2026-12-08): the range chips of one kind word and the EPR levels share lines of their own (the
        // word is the line's label), so a line never mixes PD, EPR, PPS and AVS; it wraps only when the cells do not fit.
        const uint8_t w = one_family ? uint8_t(0) : toks[i].kind ? uint8_t(kind_word(toks[i].kind)[0]) : toks[i].epr ? uint8_t('E') : uint8_t(0);
        if (count && (full || w != word || (m.max_groups && groups >= m.max_groups))) {
            emit(ctx, first, count, head);
            first = static_cast<uint8_t>(i);
            count = 0;
            head = false;
            x = 0; groups = 0; widest = 0;
            if (one_family) {   // a "Skipped" line: the family word leads every wrapped line too, the painter repeats it
                x = widest = m.cells ? cell_width(toks[0], m) : token_width(toks[0], m);
                groups = 1;
            }
        }
        ++groups;
        word = w;
        widest = std::max(widest, gw);
        x += (groups > 1 ? m.gap : 0) + gw;
        count = static_cast<uint8_t>(count + (end - i));
        i = end;
    }
    emit(ctx, first, count, head);
}

// The Layout form is for the host tests; the pages use the CompactGrid. A constant on the device, so its branches take no flash.
#ifdef __arm__
constexpr bool kLayoutForm = false;
#else
constexpr bool kLayoutForm = true;
#endif

struct Sink {
    Layout* l = nullptr;
    CompactGrid* g = nullptr;
    const Metrics* m = nullptr;
    std::span<CompactLine> lines{};
    size_t* line_n = nullptr;
    RowTokens* rt = nullptr;
    Row* lrow = nullptr;
    CompactRow crow{};
    bool active = false;
    uint8_t dummy_cuts = 0;

    bool layout() const { return kLayoutForm && l; }
    [[gnu::noinline]] TokenBuf buf() {
        if (layout()) {
            const uint8_t rem = lrow && l->token_count < l->tokens.size()
                                    ? static_cast<uint8_t>(l->tokens.size() - l->token_count) : 0;
            return {lrow ? l->tokens.data() + l->token_count : nullptr, rem, lrow ? &lrow->count : nullptr, &l->cuts};
        }
        return {active ? rt->toks.data() : nullptr, kMaxRowTokens, active ? &rt->count : nullptr, g ? &g->cuts : &dummy_cuts};
    }

    size_t row_count() const { return layout() ? l->row_count : g ? g->row_count : 0u; }
    size_t line_count() const { return line_n ? *line_n : 0; }
    uint8_t open_tok_count() const { return layout() ? (lrow ? lrow->count : 0) : (active ? rt->count : 0); }

    [[gnu::noinline]] void flush() {
        if (!active) return;
        active = false;
        if (layout()) {
            if (lrow) l->token_count += lrow->count;
            lrow = nullptr;
            return;
        }
        if (g->row_count >= g->rows.size()) return;
        const uint8_t r_idx = g->row_count++;
        if (crow.kind == CompactKind::Fact) {
            const size_t llen = std::strlen(rt->label) + 1;
            if (g->pool_used + llen <= g->pool.size()) {
                crow.mv = g->pool_used;
                std::memcpy(g->pool.data() + g->pool_used, rt->label, llen);
                g->pool_used = static_cast<uint8_t>(g->pool_used + llen);
            } else {
                crow.mv = 0;
                if (g->cuts < 255) ++g->cuts;
            }
            crow.first = g->fact_count;
            crow.count = 0;
            for (uint8_t i = 0; i < rt->count; ++i) {
                const Token& k = rt->toks[i];
                const size_t len = std::min<size_t>(std::strlen(k.text), 31);
                if (g->fact_count >= g->fact_toks.size() || g->pool_used + len > g->pool.size()) {
                    if (g->cuts < 255) ++g->cuts;
                    break;
                }
                g->fact_toks[g->fact_count++] = {g->pool_used, static_cast<uint8_t>(len | (unsigned(k.tone) << 5))};
                std::memcpy(g->pool.data() + g->pool_used, k.text, len);
                g->pool_used = static_cast<uint8_t>(g->pool_used + len);
                ++crow.count;
            }
        }
        g->rows[r_idx] = crow;
        struct Ctx { Sink* s; uint8_t r; };
        Ctx c{this, r_idx};
        wrap_row_tokens(std::span<const Token>(rt->toks.data(), rt->count), *m,
                        [](void* p, uint8_t first, uint8_t count, bool head) {
                            auto* cx = static_cast<Ctx*>(p);
                            if (*cx->s->line_n < cx->s->lines.size())
                                cx->s->lines[(*cx->s->line_n)++] = CompactLine::make(cx->r, first, count, head);
                        },
                        &c, crow.part == Part::Unrun);
    }

    [[gnu::noinline]] void begin(CompactKind kind, std::string_view label, Tone label_tone, A a, uint16_t mv = 0) {
        flush();
        if (layout()) {
            if (l->row_count >= l->rows.size()) { lrow = nullptr; return; }
            lrow = &l->rows[l->row_count++];
            *lrow = {};
            TokenBuf tb{nullptr, 0, nullptr, &l->cuts};
            tb.put_str(lrow->label, sizeof lrow->label, label);
            lrow->label_tone = label_tone;
            lrow->algorithm = a;
            lrow->first = static_cast<uint8_t>(l->token_count);
            lrow->probe = kind == CompactKind::Probe;
            lrow->header = kind == CompactKind::Header;
            lrow->levels = kind == CompactKind::Levels;
            lrow->pd = kind == CompactKind::Pd;
            lrow->fact = kind == CompactKind::Fact;
            if (kind == CompactKind::Probe) lrow->mv = mv;
            active = true;
            return;
        }
        if (g->row_count >= g->rows.size()) return;
        rt->count = 0;
        rt->label_tone = label_tone;
        TokenBuf tb{nullptr, 0, nullptr, g ? &g->cuts : &dummy_cuts};
        tb.put_str(rt->label, sizeof rt->label, label);
        crow = {};
        crow.kind = kind;
        crow.algo = kind == CompactKind::Header ? static_cast<uint8_t>(mv) :
                    (kind == CompactKind::Fact || kind == CompactKind::Collapsed) ? static_cast<uint8_t>(label_tone) :
                    static_cast<uint8_t>(a);
        crow.mv = mv;
        active = true;
    }

    // The open fact row's protocol (default Pd): bits 3..4 of CompactRow::algo, above the label Tone.
    void fact(FactOf f) {
        if (!active) return;
        if (layout()) { if (lrow) lrow->fact_of = static_cast<uint8_t>(f); }
        else crow.algo = static_cast<uint8_t>((crow.algo & 7u) | unsigned(f) << 3);
    }

    // Which part of its unit the open row shows (CompactRow::part).
    void part(Part p) {
        if (!active) return;
        if (layout()) { if (lrow) lrow->part = p; }
        else crow.part = p;
    }
    void split(unsigned from, bool unrun) { TokenBuf tb = buf(); tb.split(from, unrun); }

    void levels(uint8_t first, uint8_t count) {
        if (layout()) { if (lrow) lrow->pos = first; }
        else { crow.first = first; crow.count = count; }
    }

    void drop_open() {
        if (!active) return;
        active = false;
        if (layout()) {
            if (lrow) --l->row_count;
            lrow = nullptr;
        } else {
            rt->count = 0;
        }
    }

    void rewind(size_t rc, size_t lc) {
        flush();
        if (layout()) {
            l->row_count = rc;
            l->token_count = rc ? l->rows[rc - 1].first + l->rows[rc - 1].count : 0;
        } else {
            g->row_count = static_cast<uint8_t>(rc);
            if (line_n) *line_n = lc;
        }
    }

    [[gnu::noinline]] void word(std::string_view s, Tone t) { TokenBuf tb = buf(); tb.word(s, t); }
    // C-string forms: a literal or K2_P passes one pointer, the length is taken once here (not inlined per call site).
    [[gnu::noinline]] void word(const char* s, Tone t) { word(std::string_view(s), t); }
    void begin(CompactKind kind, const char* label, Tone label_tone, A a, uint16_t mv = 0) { begin_cstr(kind, label, label_tone, a, mv); }
    [[gnu::noinline]] void phrase(std::string_view s, Tone t, bool split_at_number) { TokenBuf tb = buf(); tb.phrase(s, t, split_at_number); }
    [[gnu::noinline]] void begin_cstr(CompactKind kind, const char* label, Tone label_tone, A a, uint16_t mv = 0) {
        begin(kind, label ? std::string_view(label) : std::string_view{}, label_tone, a, mv);
    }
    [[gnu::noinline]] void phrase_cstr(const char* s, Tone t, bool split_at_number) {
        if (s) phrase(std::string_view(s), t, split_at_number);
    }
};
bool is_revision(A a) { return a >= A::Pd30Revision && a <= A::Pd32Revision; }
// What the steps of one unit say together. An empty unit (no step) is absent and skipped only.
struct Unit {
    A a;
    uint8_t verdicts = 0;   // bit per ct::Verdict seen
    bool none = true;       // every step is "not advertised" or a legacy no-answer
    bool failed_first = false;
    bool open = false, class_a = false, no_qc3plus = false;   // a skipped step says so

    bool has(ct::Verdict v) const { return verdicts >> unsigned(v) & 1; }
    bool skipped_only() const { return !(verdicts & ~(1u << unsigned(ct::Verdict::Skip))); }
    // Nothing to show for this protocol: every step is "not advertised", or a legacy protocol never answered at 5 V: the first step
    // failed (QC3 Class B leads with 20 V after QC3 ran: a fail there is a real failure, not absence).
    bool absent() const { return !has(ct::Verdict::Pass) && (none || (failed_first && a != A::Qc3ClassB)); }
    // Every row is skipped and one says the lines are open (the runner turns all of a unit's rows at once).
    bool lines_open() const { return open && skipped_only(); }
    // A finished QC Class B row of a Class A charger (20 V, and QC3B's down leg, "Class A only", no level failed): any 5 / 12 V passes
    // are plain QC2 / QC3, so the row is one neutral "Class A" word, not partial chips or a struck 20 V (Baseus FH22, 2026-12-08; the
    // web grid reads a lone QC2B skip the same, 2026-12-10).
    bool class_a_ramp() const {
        return (a == A::Qc3ClassB || a == A::Qc2ClassB) && class_a && !has(ct::Verdict::Fail) && !has(ct::Verdict::Pending) && !has(ct::Verdict::Running);
    }
};
[[gnu::noinline]] Unit unit_of(std::span<const ct::Step> s, A a) {
    Unit u{a};
    for (const auto& x : s) {
        if (x.algorithm != a) continue;
        if (!u.verdicts) u.failed_first = x.verdict == ct::Verdict::Fail;
        u.verdicts |= uint8_t(1u << unsigned(x.verdict));
        const ct::Reason why = x.verdict == ct::Verdict::Skip ? x.reason : ct::Reason::None;
        u.none &= why == ct::Reason::NoOffer || is_no_answer(x);
        u.open |= why == ct::Reason::LinesOpen;
        // A QC Class B (20 V) row the charger did not follow: a Class A charger. It keeps its own row with a neutral "Class A" chip.
        u.class_a |= why == ct::Reason::ClassAOnly;
        // A QC3+ run the charger does not do (no movement, or QC3-sized steps): its raised rows are skipped "no QC3+". The row reads as
        // one neutral word instead of chips, so the 5 V baseline that passed does not look like partial QC3+ support.
        u.no_qc3plus |= why == ct::Reason::NoQc3Plus;
    }
    return u;
}
// The source offered no PD at all: every PD step is "not advertised" (a block with no chip that is not this was skipped).
bool pd_absent(std::span<const ct::Step> s) {
    for (const auto& x : s)
        if (!x.hunt && !is_revision(x.algorithm) && ct::group(x.algorithm) == ct::Group::Pd &&
            !(x.verdict == ct::Verdict::Skip && x.reason == ct::Reason::NoOffer))
            return false;
    return true;
}
// The word of a CompactKind::Word row.
const char* row_word(A a) { return a == A::Qc3Plus ? K2_P("no QC3+") : K2_P("Class A"); }
// Why a skipped PD level did not run, in a word that sits next to its chip (the chip's colour alone does not say). Mirrors
// ct::explanation(): the monitor ceiling for an over-cap level (kDetailMonitor*), the source's refusal, the cable limit.
const char* skip_tag(const ct::Step& x) {
    if (x.verdict != ct::Verdict::Skip) return nullptr;
    switch (x.reason) {
    case ct::Reason::OverCap: return x.detail == ct::kDetailMonitor36 ? ">36V" : x.detail == ct::kDetailMonitor48 ? ">48V" : ">cap";
    case ct::Reason::CableLimit: return K2_P("cable");
    case ct::Reason::EprRefused: return K2_P("refused");
    case ct::Reason::NoContract: return K2_P("no PD");
    case ct::Reason::ClassAOnly: return K2_P("Class A");   // neutral: the charger tops out at 12 V, the 20 V level was never expected
    case ct::Reason::NeedsLoad: return K2_P("needs load");   // pattern pps-off-at-no-load: a skip, never a fail (10 chars: fits a token)
    default: return nullptr;
    }
}
void tag(TokenBuf& b, const ct::Step& x) {
    if (const char* t = skip_tag(x))
        if (Token* k = b.token(false, Tone::Caution, true)) {
            char d[sizeof k->text];
            std::strncpy(k->text, strpack::unpack(t, d).data(), sizeof k->text - 1);
        }
}
// The plan runs the fixed levels from the top voltage down, the grid reads them left to right ascending: chips go out in
// (voltage, plan index) order, one selection pass per chip (at most kMaxSteps steps, no scratch array) over the levels of every
// fixed PD algorithm (ct::kPdFixedAlgorithms). `fold`: an EPR level that was skipped (cable, refused, over the monitor
// cap) has no chip; a listed one (a Light run) keeps its pass look. It sits on the "Skipped" row (collapsed_pick).
bool fixed_chip(const ct::Step& x, bool fold) {
    if (!(ct::kPdFixedAlgorithms >> unsigned(x.algorithm) & 1) || !x.mv || x.hunt) return false;   // a Xiaomi row step is a row of its own (probe_row)
    return !(fold && x.algorithm == A::Epr && x.verdict == ct::Verdict::Skip && !noted(x));
}
uint32_t fixed_key(const ct::Step& x, size_t i) { return (uint32_t(x.mv) << 10) | uint32_t(i); }
// A PD step a chip of the block stands for: a fixed level (fixed_chip) or a step of an APDO with a range chip (`ranges`).
bool on_chip(const ct::Step& x, uint16_t ranges, bool fold) {
    if (kind_of(x.algorithm) && x.pdo && x.pos < 16 && (ranges >> x.pos & 1)) return true;
    return fixed_chip(x, fold);
}
// A PD step of the finished grid that no chip stands for, on the block's line or its "Skipped" one (`ranges`: every APDO's, a
// skipped EPR AVS too): it is a word of the "Skipped" row (collapsed_pick).
bool chipless(const ct::Step& x, uint16_t ranges) {
    return !x.hunt && x.verdict == ct::Verdict::Skip && ct::group(x.algorithm) == ct::Group::Pd && !on_chip(x, ranges, false);
}
// The fixed chip after sort key `done` (0: the first): its key, or 0 when there is none. Keys are unique and start above 0.
[[gnu::noinline]] uint32_t next_fixed(std::span<const ct::Step> s, bool fold, uint32_t done, const ct::Step** out = nullptr) {
    uint32_t best = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (!fixed_chip(s[i], fold)) continue;
        const uint32_t key = fixed_key(s[i], i);
        if (key > done && (!best || key < best)) { best = key; if (out) *out = &s[i]; }
    }
    return best;
}
[[gnu::noinline]] void fixed_row(TokenBuf& b, std::span<const ct::Step> s, bool fold) {
    uint32_t done = 0;   // the sort key of the chip emitted last
    for (;;) {
        const ct::Step* next = nullptr;
        const uint32_t best = next_fixed(s, fold, done, &next);
        if (!best) return;
        done = best;
        Token* k = b.token(true, tone(*next));
        if (!k) return;
        k->mv = next->mv;
        k->epr = next->mv > 20000;   // an EPR level by its voltage, as the Offers grid (offer_rows stack_kind): above 20 V
        put_text(*k, step_label::params(*next).c_str());   // "9V 3A", "20V 3.35A", "28V 5A"
        tag(b, *next);
    }
}
// The worse of two chip tones, for the merge of an APDO's range steps with its deep sweep: pending while anything is pending,
// then fail, then partial (a caution is one), then pass; a skip ranks last, so a chip is Skip only when every part skipped.
unsigned tone_rank(Tone t) {
    switch (t) {
    case Tone::Pending: return 5;
    case Tone::Fail: return 4;
    case Tone::Partial: return 3;
    case Tone::Pass: return 2;
    default: return 0;
    }
}
// One chip for one APDO (`pos`), Token::kind and mv = its slot. The range steps roll up by the shared tone table (roll_up); the APDO's deep sweep steps (PPS / AVS sweeps
// have no row of their own) roll up the same way, a pass that deviates or folds counting as a caution (caution(step, view)),
// a skipped part not counting at all; the chip takes the worse of the two, and Token::sweep keeps the sweep parts' own tone when a
// sweep part was planned, ran or runs (the line label's "S", line_sweep). PPS / AVS ranges are continuous; the steps only sample them. The chip text stays the advertised
// range: reach() says how far the source got, the Results footer how the sweep ended. `fold`: an EPR AVS range that was only skipped
// (no EPR cable, entry refused, over the cap) has no chip, like the skipped EPR levels (fixed_row).
[[gnu::noinline]] void range_row(TokenBuf& b, std::span<const ct::Step> s, const ctsweep::View& v, A a, uint8_t pos, bool fold) {
    const ct::Step* x = nullptr;   // the APDO's first range step (else its first sweep part): names the range, tags a skip
    Tally t, w;
    bool has_range = false;
    for (const auto& y : s) {
        if (y.algorithm != a || !y.pdo || y.hunt || y.pos != pos) continue;
        const bool sw = ct::is_sweep(y);
        if (!x || (!sw && ct::is_sweep(*x))) x = &y;
        if (!sw) { count(t, y); has_range = true; }   // probes are rows of their own
        else if (y.verdict == ct::Verdict::Pass && caution(y, v)) ++w.capped;
        else if (y.verdict != ct::Verdict::Skip) count(w, y);
    }
    if (!x) return;
    const bool swept = w.pass + w.fail + w.capped + w.pending != 0;
    Tone tn = has_range ? roll_up(t) : Tone::Skip;
    const Tone sw = w.fail ? Tone::Fail : roll_up(w);   // one failed part (a lost source) fails the chip, whatever the other part did
    if (swept && tone_rank(sw) > tone_rank(tn)) tn = sw;
    if (fold && a == A::EprAvs && tn == Tone::Skip) return;
    Token* k = b.token(true, tn);   // one chip per APDO
    if (!k) return;
    k->kind = kind_of(a);
    k->mv = pos;
    k->sweep = swept ? uint8_t(1 + unsigned(sw)) : 0;
    put_text(*k, step_label::range(x->pdo).c_str());   // "3.3-21V 5A", "15-28V 5A": the PPS / AVS word is drawn from `kind`
    if (tn == Tone::Skip) tag(b, *x);   // every step was skipped: say why
    else {   // some levels ran: a "needs load" level (pattern pps-off-at-no-load) still says so next to the range
        for (const auto& y : s)
            if (y.algorithm == a && y.pos == pos && !y.hunt && y.verdict == ct::Verdict::Skip && y.reason == ct::Reason::NeedsLoad) {
                tag(b, y);
                break;
            }
    }
}
// The PD block: the fixed levels of every PD algorithm ascending, then the PPS ranges, the SPR AVS ranges and the EPR AVS ranges, one chip
// per APDO in plan order. A kind the source never offered has no chip (its steps carry no PDO).
[[gnu::noinline]] void pd_row(TokenBuf& b, std::span<const ct::Step> s, const ctsweep::View& v, bool fold) {
    fixed_row(b, s, fold);
    for (const A a : {A::Pps, A::SprAvs, A::EprAvs}) {
        uint32_t seen = 0;   // PDO slots already looked at
        for (const auto& x : s) {
            if (x.algorithm != a || !x.pdo || x.hunt || x.pos >= 32 || (seen >> x.pos & 1)) continue;
            seen |= 1u << x.pos;
            range_row(b, s, v, a, x.pos, fold);
        }
    }
}
// The VOOC family's units (one shared detection) as OEM level rows (OemNotes::vooc_watts, oem_watts.hpp).
bool is_vooc(A a) { return a == A::Vooc || a == A::SuperVooc || a == A::SuperVooc65; }
// A legacy row's label mark (user 2026-12-08, Q5' b; the CT grid line rule): the SCP, QC3 and UFCS deep sweeps have no chip; once
// unit a's sweep ran (not skipped) its label wears the "S" mark in the sweep's tone, by range_row's rule for a sweep part (a fail is a
// fail; a pass that deviates or folds a caution).
bool fc_sweep_mark(std::span<const ct::Step> s, const ctsweep::View& v, A a, Tone& out) {
    for (const auto& y : s) {
        if (y.algorithm != a || !ct::is_fc_sweep(y) || y.verdict == ct::Verdict::Skip) continue;
        Tally w;
        if (y.verdict == ct::Verdict::Pass && caution(y, v)) ++w.capped;
        else count(w, y);
        out = w.fail ? Tone::Fail : roll_up(w);
        return true;
    }
    return false;
}
// One level chip: the same mv; an SCP level above 5 V also the same current (user 2026-12-17, Q3: "10V 22.5W" and "10V 45W" are two chips).
bool same_level(const ct::Step& x, const ct::Step& y) {
    return y.mv == x.mv && (x.algorithm != A::Scp || x.mv <= 5000 || y.ma == x.ma);
}
// Levels at 0.1 V: 19419 -> "19.4", 21000 -> "21".
void put_level(step_label::Text& t, unsigned mv) {
    const unsigned d = mv / 100;
    report_card::detail::Out o{t.s, step_label::kMax, t.len};
    o.u(d / 10);
    if (d % 10) { o.ch('.'); o.u(d % 10); }
    t.len = o.n;
}
void put_word(step_label::Text& t, const char* w) {
    if (strpack::is_packed(w)) {
        strpack::Reader r(w);
        for (int c; t.len + 1 < step_label::kMax && (c = r.next()) >= 0;) t.s[t.len++] = char(c);
        t.s[t.len] = 0;
        return;
    }
    while (*w && t.len + 1 < step_label::kMax) t.s[t.len++] = *w++;
    t.s[t.len] = 0;
}
// QC3's measured maximum in mV: where the run's 20 V climb (QC3 Class B's 20 V row) ended. 0 when a QC3 level did not pass (the chips
// stay) or nothing climbed: the 12 V row stops within a pulse of 12 V, which is the K2's stop and not the charger's.
[[gnu::noinline]] unsigned qc3_top_mv(std::span<const ct::Step> s) {
    unsigned top = 0, held = 0;
    for (const auto& y : s) {
        const bool pass = y.verdict == ct::Verdict::Pass;
        if (y.algorithm == A::Qc3ClassB && y.mv == 20000) {
            if (pass || (y.verdict == ct::Verdict::Skip && y.reason == ct::Reason::ClassAOnly)) top = y.measured_mv;
        } else if (y.algorithm == A::Qc3) {
            if (pass) held = std::max<unsigned>(held, y.measured_mv);
            else if (!ct::is_fc_sweep(y)) return 0;
        }
    }
    return top >= unsigned(ct::kClassAStuckLoMv) ? std::max(top, held) : 0u;   // under the 12 V band: the reading was lost
}
// The SCP levels never include the sweep row (its mv ends at the peak's setpoint): it is the label's mark.
[[gnu::noinline]] void legacy_row(TokenBuf& b, std::span<const ct::Step> s, A a) {
    // A unit whose detection step got no reply (every row a no-answer skip) is one dim cell, as soon as that step settles: the
    // Running grid reads like the Results fold. Chip mv = its first row's, so a token still finds its step.
    const ct::Step* first = nullptr;
    bool silent = true, open = false;
    for (const auto& y : s) {
        if (y.algorithm != a || !y.mv || ct::is_fc_sweep(y)) continue;
        if (!first) first = &y;
        open |= is_lines_open(y);
        silent &= is_no_answer(y) || is_lines_open(y);
    }
    if (first && silent) {
        if (Token* k = b.token(false, open ? Tone::Caution : Tone::Dim)) { k->mv = first->mv; put_text(*k, open ? K2_P("No D+/D-") : K2_P("No reply")); }   // a word, not a chip: a chip splits at its space
        return;
    }
    if (a == A::Qc3) {
        if (const unsigned top = qc3_top_mv(s)) {   // one word, not a chip (a chip splits at its space): "max 12.3V"
            step_label::Text t;
            put_word(t, K2_P("max "));
            put_level(t, top + 50);   // to the nearest 0.1 V
            put_word(t, "V");
            if (Token* k = b.token(false, Tone::Pass)) put_text(*k, t.c_str());
            return;
        }
    }
    // QC3 Class B climbs to 20 V first; its chips read low to high like every other row (coordinator 2026-12-08).
    const bool up = a == A::Qc3ClassB;
    uint16_t last = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const ct::Step* xp = &s[i];
        if (up) {
            xp = nullptr;
            for (const auto& y : s) if (y.algorithm == a && y.mv > last && (!xp || y.mv < xp->mv)) xp = &y;
            if (!xp) break;
            last = xp->mv;
        } else {
            if (xp->algorithm != a || !xp->mv || ct::is_fc_sweep(*xp)) continue;
            bool seen = false;
            for (size_t j = 0; j < i; ++j) seen |= s[j].algorithm == a && same_level(*xp, s[j]) && !ct::is_fc_sweep(s[j]);
            if (seen) continue;
        }
        const auto& x = *xp;
        bool detected = false, hs_ok = false, class_a = false;
        Tally t;   // the up and down steps of one level roll up through the shared tone table
        for (const auto& y : s) {
            if (y.algorithm != a || !same_level(x, y) || ct::is_fc_sweep(y)) continue;
            class_a |= y.verdict == ct::Verdict::Skip && y.reason == ct::Reason::ClassAOnly;
            hs_ok |= y.verdict == ct::Verdict::Pass && y.detail == uint8_t(fc::Fail::NoVoltage);
            detected |= y.verdict == ct::Verdict::Pass && y.detail == uint8_t(fc::Fail::Detected);
            count(t, y);
        }
        const bool fail = t.fail != 0;
        const bool neutral = class_a && !t.pass && !fail;   // never offered, never Skipped
        Token* k = b.token(true, neutral ? Tone::Dim : roll_up(t));
        if (!k) return;
        k->mv = x.mv;
        Out o{k->text, sizeof k->text};
        if (hs_ok && !fail) o.put(K2_P("handshake ok"));
        else if (detected && !fail) o.put(K2_P("detected"));   // answered SVOOC frames, no voltage proof
        else if (const auto w = oem_watts::chip(x); w.len) put_text(*k, w.c_str());   // SCP / UFCS: "10V 22.5W", the level's claimed watts
        else if (is_vooc(a)) put_text(*k, display_name(a));   // the K2 asks no voltage (detection only): the unit, never "5V"
        else if (a == A::Ufcs) put_text(*k, step_label::ufcs_level(x).c_str());   // "9V": planned before the mode list was read
        else put_text(*k, step_label::params(x).c_str());   // "9V"
        if (neutral) {   // a Class A charger: the neutral chip says why the 20 V level shows no verdict
            if (Token* t = b.token(false, Tone::Dim, true)) std::strncpy(t->text, "Class A", sizeof t->text - 1);
        }
    }
}
// A unit's word in a "No reply" / "Skipped" row: the VOOC family's units read once, as "VOOC" (`vooc`: already said); nullptr = said.
const char* fold_word(A a, bool& vooc) {
    if (ct::group(a) == ct::Group::Pd) return "PD";   // the PD block is one word, never its algorithms
    if (!is_vooc(a)) return display_name(a);
    if (vooc) return nullptr;
    vooc = true;
    return "VOOC";
}
// A claimed level reads as an advertised PD offer does (the adapter says it has it), not reached plain dim, not tested Skip.
Tone level_tone(oem_watts::Claim c) {
    return c == oem_watts::Claim::Claimed ? Tone::Pass : c == oem_watts::Claim::NotReached ? Tone::Dim : Tone::Skip;
}
// One level row, levels first .. first+count of oem_watts::kLevels: the family's first row leads with the detection chip of
// `lead` (the unit the plan runs first), then one chip per level, its watts ("120W") in the tone of its claim.
[[gnu::noinline]] void levels_row(TokenBuf& b, std::span<const ct::Step> s, A lead, uint16_t claims, uint8_t first, uint8_t count) {
    const oem_watts::Span sp = oem_watts::span(oem_watts::kLevels[first].family);
    if (first == sp.first) legacy_row(b, s, lead);
    for (unsigned i = first; i < unsigned(first) + count; ++i) {
        Token* k = b.token(true, level_tone(oem_watts::unpack(claims, i - sp.first)));
        if (!k) return;
        put_text(*k, oem_watts::watts(uint32_t(oem_watts::kLevels[i].w) * 1000u).c_str());
    }
}
// The Xiaomi row: one chip per mode the chain unlocked, by the watts of its new level ("55W", "66W"). With no mode, one "auth" chip:
// passed (the chain finished, nothing raised), skipped (it did not run or failed; the reason stays on the steps page), or as it
// stands while it waits. The chain row's own chip shows only then.
// `run`: the finished grid's row, which keeps the "auth" chip when the chain ran and no mode did (they sit on its "Skipped" line).
[[gnu::noinline]] void probe_row(TokenBuf& b, std::span<const ct::Step> steps, bool run = false) {
    const ct::Step* chain = nullptr;
    bool modes = false, mode_ran = false;
    for (const auto& x : steps) {
        if (!x.hunt) continue;
        if (ct::is_mi_chain(x)) { chain = &x; continue; }
        modes = true;
        mode_ran |= x.verdict != ct::Verdict::Skip;
        Token* k = b.token(true, tone(x));
        if (!k) break;
        put_text(*k, step_label::params(x).c_str());   // the mode's new level by its watts: "55W", "66W"
        tag(b, x);
    }
    if (!chain || (modes && (!run || mode_ran || chain->verdict == ct::Verdict::Skip))) return;
    Token* k = b.token(true, chain->verdict == ct::Verdict::Skip ? Tone::Skip : tone(*chain));
    if (k) put_text(*k, "auth");
}
// Reach of one PDO slot's range steps.
Reach reach_of(std::span<const ct::Step> s, A a, uint8_t pos) {
    Reach r;
    Tally t;
    bool needs_load = false;
    for (const auto& y : s) {
        if (y.algorithm != a || y.pos != pos || y.hunt || ct::is_sweep(y) || !y.pdo || !y.mv) continue;
        count(t, y);
        if (!r.adv_mv) r.adv_mv = uint16_t(pd::decode_pdo(y.pdo).max_mv);
        if (y.verdict == ct::Verdict::Skip && y.reason == ct::Reason::NeedsLoad) needs_load = true;
        if (y.verdict == ct::Verdict::Pass) {
            if (!r.lo_mv || y.mv < r.lo_mv) r.lo_mv = y.mv;
            r.hi_mv = std::max(r.hi_mv, y.mv);
            if (y.reason == ct::Reason::Folded) {   // the other cautions (walk, transition) do not fold the range
                r.folded = true;
                if (!r.fold_mv || y.measured_mv < r.fold_mv) r.fold_mv = y.measured_mv;
            }
        } else if (y.verdict == ct::Verdict::Fail && y.reason == ct::Reason::Capped) {
            r.capped = true;
            r.hi_mv = std::max(r.hi_mv, y.measured_mv);   // the ceiling the source held
        } else if (y.verdict == ct::Verdict::Fail && y.reason == ct::Reason::Floored) {
            r.floored = true;
            r.floor_mv = std::max(r.floor_mv, y.measured_mv);   // the floor the source held
        }
    }
    r.tone = roll_up(t);
    r.listed = t.adv && !t.pass && !t.fail && !t.capped;
    r.needs_load = needs_load && !t.fail;   // a plain failure in the range is the headline, never hidden behind "needs load"
    return r;
}
}  // namespace

bool in_skipped(std::span<const ct::Step> s, size_t i) {
    const ct::Step& x = s[i];
    if (x.verdict != ct::Verdict::Skip || advertised(x) || never_offered(x)) return false;
    if (x.hunt) return true;   // a Xiaomi mode is a chip of its own
    const bool pd = ct::group(x.algorithm) == ct::Group::Pd;
    if (pd && !(kind_of(x.algorithm) && x.pdo)) return true;   // a fixed level: one step, one chip
    if (!pd) {
        const Unit u = unit_of(s, x.algorithm);
        if (u.lines_open() || u.absent() || u.no_qc3plus || u.class_a_ramp()) return false;   // named by a row of their own
    }
    for (const auto& y : s) {   // a level that ran in part keeps its chip (amber): a range and its sweep, a level's up and down legs
        if (y.algorithm != x.algorithm || y.hunt || y.verdict == ct::Verdict::Skip) continue;
        if (pd ? y.pdo && y.pos == x.pos : ct::is_fc_sweep(x) || (!ct::is_fc_sweep(y) && same_level(x, y))) return false;
    }
    return true;
}

Tone roll_up(const Tally& t) {
    if (t.pending) return Tone::Pending;
    const unsigned ok = t.pass + t.adv;   // an advertised PD offer reads as a pass (nothing measured: only the tone)
    if (!ok && !t.fail && !t.capped) return t.skip || t.noted ? Tone::Skip : Tone::Pending;
    if (!t.fail && !t.capped && !t.skip) return Tone::Pass;
    return ok || t.capped ? Tone::Partial : Tone::Fail;
}

Reach reach(std::span<const ct::Step> s, A a, int pos) {
    if (pos >= 0) return reach_of(s, a, uint8_t(pos));
    Reach last;
    uint32_t seen = 0;   // PDO slots already looked at (slots are small: at most 15)
    for (const auto& x : s) {
        if (x.algorithm != a || x.hunt || ct::is_sweep(x) || !x.pdo || x.pos >= 32 || (seen >> x.pos & 1)) continue;
        seen |= 1u << x.pos;
        last = reach_of(s, a, x.pos);
        if (last.tone != Tone::Pass) return last;   // the first range that is not clean tells the story
    }
    return last;
}

step_label::Text reach_footer(const Reach& r) {
    step_label::Text t;
    if (r.floored) {
        put_word(t, K2_P("floor at ")); put_level(t, r.floor_mv); put_word(t, "V");
    } else if (r.capped) {
        put_word(t, K2_P("caps ")); put_level(t, r.hi_mv); put_word(t, K2_P("V of ")); put_level(t, r.adv_mv); put_word(t, "V");
    } else if (r.folded && r.fold_mv) {
        put_word(t, K2_P("folds to ")); put_level(t, r.fold_mv); put_word(t, "V");   // a level the sweep found folded back reads this low
    } else if (r.tone == Tone::Pending) {
        put_word(t, K2_P("not finished"));
    } else if (r.listed) {
        put_word(t, K2_P("advertised"));   // a Light run's listing: never asked, so never a shortfall
    } else if (r.needs_load && r.adv_mv && (r.tone == Tone::Skip || r.tone == Tone::Partial)) {
        // pattern pps-off-at-no-load: the levels were skipped, not failed and not never-run; say why
        put_word(t, K2_P("needs load"));
        if (r.lo_mv) { put_word(t, " >"); put_level(t, r.hi_mv); put_word(t, "V"); }   // the highest level that passed
    } else if (r.tone == Tone::Skip || !r.adv_mv) {
        put_word(t, K2_P("not run"));
    } else if (!r.lo_mv) {
        put_word(t, K2_P("none reached"));
    } else if (r.tone == Tone::Pass) {
        put_word(t, K2_P("reached ")); put_level(t, r.lo_mv); put_word(t, "-"); put_level(t, r.hi_mv); put_word(t, "V");
    } else {
        put_word(t, "max "); put_level(t, r.hi_mv); put_word(t, K2_P("V of ")); put_level(t, r.adv_mv); put_word(t, "V");
    }
    return t;
}

step_label::Text with_counts(std::string_view line, unsigned pass, unsigned total) {
    step_label::Text t;
    step_label::TextOut o{t};
    o.put(line);
    if (!total) return t;
    unsigned digits = 0;
    for (unsigned v : {pass, total}) do { ++digits; v /= 10; } while (v);
    if (line.size() + 2 + digits + 1 + 5 > kFooterChars) return t;   // ", " p "/" t " pass"
    o.put(", "); o.num(pass); o.put('/'); o.num(total); o.put(K2_P(" pass"));
    return t;
}

step_label::Text family_footer(const char* label, const FamilyTally& c) {
    static constexpr const char* kWords[5] = {" pass", " fail", " caution", " listed", " skip"};  // k2-plain: strlen sizes the footer fit
    const unsigned n[5] = {c.pass, c.fail, c.caution, c.listed, c.skip};
    step_label::Text t;
    put_word(t, label); put_word(t, ": ");
    size_t head = t.len;
    for (int pass = 0; pass < 2; ++pass) {   // the second pass, when a count did not fit beside the label: the counts alone
        if (pass) t.len = head = 0;
        bool cut = false;
        for (unsigned i = 0; i < 5; ++i) {   // every non-zero count, in order, while it fits the band
            if (!n[i]) continue;
            char d[12]; unsigned k = 0;
            for (unsigned v = n[i]; v; v /= 10) d[k++] = char('0' + v % 10);
            const bool first = t.len == head;
            if (t.len + (first ? 0 : 2) + k + std::strlen(kWords[i]) > kFooterChars) { cut = i < 3; break; }   // the first that does not fit ends the line (never a lesser count in its place); only a pass, fail or caution count that would be lost sends the label away (a lost skip or listed count is no loss)
            if (!first) put_word(t, ", ");
            while (k) t.s[t.len++] = d[--k];
            t.s[t.len] = 0;
            put_word(t, kWords[i]);
        }
        if (!cut) break;
    }
    if (t.len == head) put_word(t, K2_P("no steps"));
    return t;
}

step_label::Text reach_span(const Reach& r) {
    step_label::Text t;
    if (!r.hi_mv) return t;
    if (r.lo_mv && r.lo_mv != r.hi_mv) { put_level(t, r.lo_mv); put_word(t, "-"); }
    put_level(t, r.hi_mv); put_word(t, "V");
    if (r.hi_mv < r.adv_mv) { put_word(t, " of "); put_level(t, r.adv_mv); put_word(t, "V"); }
    return t;
}

const char* section_name(Section s) {
    return strpack::names<"?",
        strpack::Of<Section::Huawei, "Huawei">, strpack::Of<Section::Samsung, "Samsung">,
        strpack::Of<Section::Oppo, "OPPO">, strpack::Of<Section::Xiaomi, "Xiaomi">, strpack::Of<Section::OemPd, "OEM / PD">,
        strpack::Of<Section::UsbPd, "USB PD">, strpack::Of<Section::Qc, "QC/UFCS">>(s);
}
Section section_of(A a) {
    switch (a) {
    case A::Fcp: case A::Scp: return Section::Huawei;
    case A::Afc: return Section::Samsung;
    case A::Vooc: case A::SuperVooc: case A::SuperVooc65: case A::Vivo: return Section::Oppo;
    default: return ct::group(a) == ct::Group::Pd ? Section::UsbPd : Section::Qc;   // QC2 / QC3 / QC3+ / Class B / UFCS
    }
}
const char* display_name(A a) {
    return strpack::names<"?",
        strpack::Of<A::Pd2Fixed, "PD2.0">, strpack::Of<A::Pd3Fixed, "PD3.x">, strpack::Of<A::Epr, "EPR">,
        strpack::Of<A::SprAvs, "SPR AVS">, strpack::Of<A::Pps, "PPS">, strpack::Of<A::EprAvs, "EPR AVS">,
        strpack::Of<A::Qc2, "QC2">, strpack::Of<A::Qc3, "QC3">, strpack::Of<A::Qc3Plus, "QC3+">,
        strpack::Of<A::Qc2ClassB, "QC2B">, strpack::Of<A::Qc3ClassB, "QC3B">, strpack::Of<A::Afc, "AFC">,
        strpack::Of<A::Fcp, "FCP">, strpack::Of<A::Scp, "SCP">, strpack::Of<A::Vooc, "VOOC">,
        strpack::Of<A::SuperVooc, "SVOOC">, strpack::Of<A::SuperVooc65, "SVOOC65">, strpack::Of<A::Ufcs, "UFCS">,
        strpack::Of<A::Vivo, "VIVO">>(a);
}

namespace {

// The finished grid's display order (user, 2026-12-10): USB PD, then QC (QC2, QC2B, QC3, QC3B, QC3+), UFCS, then the vendor modes
// (FCP, SCP, AFC, Xiaomi, the VOOC family, vivo). The plan runs the D+/D- vendor modes before PD; only the drawing reorders.
// The Xiaomi unit (the hunt steps) ranks kRankXiaomi.
constexpr uint8_t kRankXiaomi = 10, kRanks = 13;
uint8_t display_rank(A a) {
    switch (a) {
    case A::Qc2: return 1;
    case A::Qc2ClassB: return 2;
    case A::Qc3: return 3;
    case A::Qc3ClassB: return 4;
    case A::Qc3Plus: return 5;
    case A::Ufcs: return 6;
    case A::Fcp: return 7;
    case A::Scp: return 8;
    case A::Afc: return 9;
    case A::Vooc: case A::SuperVooc: case A::SuperVooc65: return 11;
    case A::Vivo: return 12;
    default: return 0;   // every PD algorithm: the one PD block
    }
}

// The run's facts after every unit row (user, 2026-12-10): the source re-split its budget mid-run (a caution), and the SuperVOOC
// ceiling stage's result (the stage's only output). Identity facts stay in the record and the shell.
[[gnu::noinline]] void emit_facts(Sink& b, const OemNotes& oem, void (*header)(Sink&, const OemNotes&, Section)) {
    if (!(oem.svooc_cap || oem.rebalanced || oem.caps_ask_miss || oem.one_wire)) return;
    header(b, oem, Section::OemPd);
    if (oem.one_wire) {   // user 2026-12-17: the header says why the run went without the picked identity
        b.begin(CompactKind::Fact, K2_P("SPOOF"), Tone::Caution, A::Count);
        b.phrase(K2_PSV("off: one-wire cable"), Tone::Caution, false);
    }
    // "SOURCE <word> [<lead>]Nx", a caution (N up to 255): two grid cells, the count joined to the second ("failed 2x").
    auto times = [&b](const char* word, const char* lead, unsigned v) {
        b.begin(CompactKind::Fact, K2_P("SOURCE"), Tone::Caution, A::Count);
        b.word(word, Tone::Caution);
        char nx[12] = {}, dec[12];
        unsigned n = 0;
        const std::string_view l = lead ? strpack::unpack(lead, dec) : std::string_view{};
        for (; n < l.size() && n < 7; ++n) nx[n] = l[n];
        char rev[3] = {};
        unsigned k = 0;
        do { rev[k++] = char('0' + v % 10); v /= 10; } while (v && k < sizeof rev);
        while (k) nx[n++] = rev[--k];
        nx[n] = 'x';
        b.word(nx, Tone::Caution);
    };
    if (oem.rebalanced) times(K2_P("rebalanced"), nullptr, oem.rebalanced);
    if (oem.caps_ask_miss) times(K2_P("list ask"), K2_P("failed "), oem.caps_ask_miss);
    if (oem.svooc_cap) { b.begin(CompactKind::Fact, K2_PSV("SV cap"), Tone::Dim, A::Count); b.fact(FactOf::Vooc); b.phrase_cstr(oem.svooc_cap, Tone::Dim, false); }
}

// The Deep-only checks' rows (OemNotes::deep), in the user's order: Cable, D+/D-, Switch. Words only: a fact row of FactOf::Deep.
[[gnu::noinline]] void emit_deep(Sink& b, const OemNotes& oem) {
    if (!oem.deep) return;
    const ct::DeepChecks& d = *oem.deep;
    bool cable = false;
    for (const auto& c : d.cable) cable |= c.st != ct::CableSkip::NotRun;
    if (cable) {
        const uint8_t flags = ct::cable_flags(d.cable, oem.pdp_w);
        b.begin(CompactKind::Fact, K2_P("Cable"), flags ? Tone::Caution : Tone::Dim, A::Count);
        b.fact(FactOf::Cable);
        // One chip per identity, its label under it as the PD row's current bracket (user 2026-12-15): "3A none", "3.25A 3A", "5A EPR"
        static constexpr const char* kId[] = {"none", "3A", "EPR"};   // k2-plain: grid bracket words
        TokenBuf tb = b.buf();
        for (unsigned i = 0; i < ct::kCableIds; ++i) {
            const auto& c = d.cable[i];
            char t[16] = {};
            unsigned n = 0;
            if (c.st != ct::CableSkip::Ran) {
                for (const char* p = "skip"; *p; ++p) t[n++] = *p;   // k2-plain: grid word
            } else {   // "3A", "3.25A"
                const unsigned ma = unsigned(c.top_50ma) * 50u, cent = ma % 1000u / 10u;
                if (ma >= 10000u) t[n++] = char('0' + ma / 10000u);
                t[n++] = char('0' + ma / 1000u % 10u);
                if (cent) { t[n++] = '.'; t[n++] = char('0' + cent / 10u); if (cent % 10u) t[n++] = char('0' + cent % 10u); }
                t[n++] = 'A';
            }
            t[n++] = ' ';
            for (const char* p = kId[i]; *p; ++p) t[n++] = *p;
            const Tone tone = c.st != ct::CableSkip::Ran ? Tone::Skip : ct::cable_cell_flagged(d.cable, i, oem.pdp_w) ? Tone::Partial : Tone::Dim;
            if (Token* k = tb.token(true, tone)) tb.put_str(k->text, sizeof k->text, std::string_view(t, n));
        }
    }
    if (d.divider != ct::Divider::Unknown) {
        static constexpr auto kDiv = strpack::texts<"", "none", "Apple 1A", "Apple 2.1A", "Apple 2.4A", "Samsung 2A", "DCP short">;
        static_assert(std::size(kDiv) == ct::kDividerMax + 1u);
        b.begin(CompactKind::Fact, K2_P("D+/D-"), Tone::Dim, A::Count);
        b.fact(FactOf::Deep);
        b.word(kDiv[unsigned(d.divider)], Tone::Dim);
    }
    using S = ct::Switching;
    if (d.switching == S::NotRun) return;
    const bool bad = ct::switching_failed(d.switching);
    b.begin(CompactKind::Fact, K2_P("Switch"), bad ? Tone::Caution : Tone::Dim, A::Count);
    b.fact(FactOf::Deep);
    if (d.switching == S::Back || bad) {   // [PD][<the legacy unit>][PD back]
        static constexpr A kUnitAlg[] = {A::Count, A::Qc2, A::Qc3, A::Qc3Plus, A::Afc, A::Fcp, A::Scp, A::Vooc, A::SuperVooc, A::SuperVooc65, A::Ufcs, A::Vivo, A::Count};
        static_assert(std::size(kUnitAlg) == unsigned(ct::Unit::Count));
        const unsigned u = d.sw_unit ? d.sw_unit - 1u : unsigned(ct::Unit::Count);
        b.word("PD", Tone::Pass);
        b.word(u < std::size(kUnitAlg) && kUnitAlg[u] != A::Count ? display_name(kUnitAlg[u]) : K2_P("legacy"), Tone::Pass);
        b.word(d.switching == S::Back ? "PD" : d.switching == S::NoPd ? K2_P("no PD") : K2_P("PD ?V"), bad ? Tone::Caution : Tone::Pass);
        return;
    }
    static constexpr auto kWhy = strpack::texts<"", "", "", "", "no legacy", "no PD src", "self pwr", "PD held", "rebooted">;
    static_assert(std::size(kWhy) == ct::kSwitchingMax + 1u);
    b.word(kWhy[unsigned(d.switching)], Tone::Skip);
}

}  // namespace
const char* cable_note(const ct::DeepChecks& d, unsigned pdp_w, bool& flagged) {
    flagged = false;
    bool ran = false;
    for (unsigned i = 0; i < ct::kCableIds; ++i) {
        const auto& c = d.cable[i];
        ran |= c.st == ct::CableSkip::Ran;
        if (!ct::cable_cell_flagged(d.cable, i, pdp_w)) continue;
        flagged = true;
        const bool over = unsigned(c.top_50ma) * 50u > ct::kCable3AMa;
        switch (ct::CableId(i)) {
        case ct::CableId::None: return over ? K2_P("Over 3A w/o e-marker") : K2_P("EPR w/o e-marker");
        case ct::CableId::Cable3A: return over ? K2_P("Over 3A on a 3A cable") : K2_P("EPR on a 3A cable");
        default: return K2_P("5A cable, still 3A max");
        }
    }
    if (!ran) return K2_P("Cable check skipped");
    // Identical offers on every read identity (user 2026-12-15): the charger does not look at the cable at all.
    const ct::CableRead* first = nullptr;
    bool same = true;
    unsigned n = 0;
    for (const auto& c : d.cable) {
        if (c.st != ct::CableSkip::Ran) continue;
        ++n;
        if (!first) { first = &c; continue; }
        same &= c.fp == first->fp && c.top_50ma == first->top_50ma && c.epr == first->epr;
    }
    return n >= 2 && same ? K2_P("Same offer on every cable") : K2_P("Offers follow the cable");
}
namespace {
// The words of a folded row: each unit of `mask` once (fold_word), in display order (display_rank), then with `rest` (the "Skipped" row of a block that
// shows chips) the PD kinds whose steps no chip stands for, in short words ("EPR": the fixed levels, "AVS": SPR AVS, "EPR AVS"; a revision row reads "PD"). The build and
// row_tokens() both call it, so the wrapped lines and the regenerated tokens agree.
// rest: 0 none, 1 the skipped chipless PD steps, 2 the never-offered ones.
[[gnu::noinline]] void collapsed_words(TokenBuf& b, std::span<const ct::Step> steps, uint32_t mask, uint8_t rest, Tone t) {
    bool said[unsigned(A::Count)] = {};
    bool vooc = false;   // the VOOC family folds as one word, its family's ("VOOC"), never three versions
    for (uint8_t r = 0; r < kRanks; ++r)
        for (const auto& s : steps) {
            if (r == kRankXiaomi && (mask >> unsigned(A::Count) & 1)) {
                b.word(K2_P("Xiaomi"), t);
                mask &= ~(1u << unsigned(A::Count));
            }
            if (s.hunt || is_revision(s.algorithm) || display_rank(s.algorithm) != r) continue;
            const unsigned a = unsigned(s.algorithm);
            if (a < 32 && (mask >> a & 1) && !said[a]) {
                said[a] = true;
                if (const char* w = fold_word(s.algorithm, vooc)) b.word(w, t);
            }
        }
    if (!rest) return;
    const uint16_t ranges = range_positions(steps);
    const char* words[8] = {};   // each once
    size_t n = 0;
    for (const auto& s : steps) {
        if (!chipless(s, ranges) || never_offered(s) != (rest == 2)) continue;
        const char* w = s.algorithm == A::EprAvs ? K2_P("EPR AVS") : kind_of(s.algorithm) ? kind_word(kind_of(s.algorithm)) : is_revision(s.algorithm) ? "PD" : display_name(s.algorithm);
        bool dup = false;
        for (size_t i = 0; i < n && !dup; ++i) dup = std::strcmp(words[i], w) == 0;
        if (dup || n == std::size(words)) continue;
        words[n++] = w;
        b.word(w, t);
    }
}

// The units that fold into the "No reply", "Skipped" and "No D+/D-" rows, a bit per algorithm; bit A::Count: the Xiaomi modes.
struct Folded { uint32_t absent = 0, skipped = 0, open = 0; };
static_assert(unsigned(A::Count) < 32);
// The "Skipped" line of a family with levels of both kinds: open it, name the family in its first cell, then (after the row's own
// chips) keep only the ones nothing was measured on. Nothing left: no line.
void unrun_open(Sink& b, CompactKind kind, A a, const char* word, uint16_t mv = 0) {
    b.begin(kind, K2_P("Skipped"), Tone::Caution, a, mv);
    b.part(Part::Unrun);
    b.word(word, Tone::Dim);
}
void unrun_close(Sink& b) {
    b.split(1, true);
    if (b.open_tok_count() <= 1) b.drop_open();
}

// The VOOC family as level rows (OemNotes::vooc_watts): "VOOC" then "SVOOC", one row per run of equal words in the level table.
// A family that never answered (no step passed) folds as its lead unit's one word into "No reply" / "Skipped", never three words.
[[gnu::noinline]] void vooc_rows(Sink& b, std::span<const ct::Step> steps, const OemNotes& oem, A lead,
                                 Folded& folded, bool unrun) {
    bool pass = false, gone = false, skipped_only = true, open_only = true;
    for (const A a : {A::Vooc, A::SuperVooc, A::SuperVooc65}) {
        const Unit u = unit_of(steps, a);
        if (!u.verdicts) continue;   // not planned
        pass |= u.has(ct::Verdict::Pass);
        gone |= u.absent();
        skipped_only &= u.skipped_only();
        open_only &= u.lines_open();
    }
    if (!pass && oem.fold && (open_only || gone || skipped_only)) {
        (open_only ? folded.open : gone ? folded.absent : folded.skipped) |= 1u << unsigned(lead);
        return;
    }
    const oem_watts::Span sp = oem_watts::span(oem_watts::Family::Vooc);
    for (unsigned i = sp.first; i < unsigned(sp.first) + sp.count;) {
        unsigned j = i + 1;
        while (j < unsigned(sp.first) + sp.count && std::strcmp(oem_watts::kLevels[j].word, oem_watts::kLevels[i].word) == 0) ++j;
        const char* word = oem_watts::kLevels[i].word;
        if (unrun) unrun_open(b, CompactKind::Levels, lead, word, oem.vooc_claims);
        else b.begin_cstr(CompactKind::Levels, word, Tone::Dim, lead, oem.vooc_claims);
        b.levels(uint8_t(i), uint8_t(j - i));
        {
            TokenBuf tb = b.buf();
            levels_row(tb, steps, lead, oem.vooc_claims, uint8_t(i), uint8_t(j - i));
        }
        if (unrun) unrun_close(b);
        else if (oem.fold) {
            b.part(Part::Run);
            b.split(0, false);
            if (!b.open_tok_count()) b.drop_open();
        }
        i = j;
    }
}

void build_impl(Sink& b, std::span<const ct::Step> steps, const OemNotes& oem, const ctsweep::View& sweep) {
    // keys are filled in plan order below; the finished grid (oem.fold) then sorts them by display_rank (stable)
    struct Key { A a; bool probe, pd, rows; };   // a: the protocol, or the PD block's lead (the first PD algorithm the plan runs);
                                                 // rows: it has a line of its own, so it may have a "Skipped" one too
    Key keys[unsigned(A::Count) + 2];
    size_t key_n = 0;
    Folded folded;
    for (const auto& s : steps) {
        if (is_revision(s.algorithm)) continue;
        const bool pd = !s.hunt && ct::group(s.algorithm) == ct::Group::Pd;
        const Key k{s.hunt ? A::Count : s.algorithm, s.hunt, pd, false};   // every PD step shares one key (the block); the Xiaomi unit is one row
        bool seen = false;
        for (size_t i = 0; i < key_n && !seen; ++i)
            seen = pd ? keys[i].pd : (!keys[i].pd && keys[i].a == k.a && keys[i].probe == k.probe);
        if (seen || key_n == std::size(keys)) continue;
        keys[key_n++] = k;
    }
    if (oem.fold) {   // the finished grid in display order; the Running grid keeps the plan's, so the live row never jumps
        auto rank = [](const Key& x) { return x.probe ? kRankXiaomi : display_rank(x.a); };
        for (size_t i = 1; i < key_n; ++i)
            for (size_t j = i; j > 0 && rank(keys[j]) < rank(keys[j - 1]); --j) std::swap(keys[j], keys[j - 1]);
    }
    auto section_of_key = [](const Key& k) { return k.probe ? Section::Xiaomi : section_of(k.a); };
    auto header = [](Sink& s, const OemNotes& o, Section sec) {
        if (!o.headers) return;
        s.begin_cstr(CompactKind::Header, section_name(sec), Tone::Caution, A::Count, static_cast<uint16_t>(sec));
        s.flush();
    };
    bool vooc_done = false, pd_chips = false;
    for (size_t at = 0; at < key_n;) {
        size_t end = at + 1;
        while (end < key_n && section_of_key(keys[end]) == section_of_key(keys[at])) ++end;
        const Section sec = section_of_key(keys[at]);
        const size_t before_row = b.row_count();
        const size_t before_line = b.line_count();
        header(b, oem, sec);
        const size_t after_header = b.row_count();
        for (size_t i = at; i < end; ++i) {
            Key& key = keys[i];
            if (key.probe) {
                b.begin(CompactKind::Probe, K2_P("Xiaomi"), Tone::Dim, A::Count, 0);
                TokenBuf tb = b.buf();
                probe_row(tb, steps, oem.fold);
                key.rows = true;
                if (oem.fold) {
                    b.part(Part::Run);
                    b.split(0, false);
                    if (!b.open_tok_count()) {
                        b.drop_open();
                        folded.skipped |= 1u << unsigned(A::Count);
                        key.rows = false;
                    }
                }
                continue;
            }
            const A a = key.a;
            const uint32_t bit = 1u << unsigned(a);
            if (oem.vooc_watts && is_vooc(a)) {   // the family's rows stand where the plan first runs one of its units
                if (!vooc_done) {
                    vooc_rows(b, steps, oem, a, folded, false);
                    key.rows = !((folded.open | folded.absent | folded.skipped) & bit);
                }
                vooc_done = true;
                continue;
            }
            if (key.pd) {   // one block for every PD algorithm; a source that offered none of it folds as the one word "PD"
                b.begin(CompactKind::Pd, "PD", Tone::Dim, a, oem.fold ? 1 : 0);
                TokenBuf tb = b.buf();
                pd_row(tb, steps, sweep, oem.fold);
                if (oem.fold) {
                    b.part(Part::Run);
                    b.split(0, false);
                }
                if (b.open_tok_count() == 0) {
                    b.drop_open();
                    (pd_absent(steps) ? folded.absent : folded.skipped) |= bit;
                } else pd_chips = key.rows = true;
                continue;
            }
            const Unit u = unit_of(steps, a);
            if (oem.fold && u.lines_open()) { folded.open |= bit; continue; }
            if (oem.fold && u.absent()) { folded.absent |= bit; continue; }
            if (u.no_qc3plus || u.class_a_ramp()) {
                b.begin(CompactKind::Word, display_name(a), Tone::Dim, a);
                b.word(row_word(a), Tone::Dim);
                continue;
            }
            if (oem.fold && u.skipped_only() && !u.class_a) { folded.skipped |= bit; continue; }
            b.begin(CompactKind::Legacy, display_name(a), Tone::Dim, a);
            if (b.layout() && b.lrow) b.lrow->label_sweep = fc_sweep_mark(steps, sweep, a, b.lrow->label_tone);
            TokenBuf tb = b.buf();
            legacy_row(tb, steps, a);
            key.rows = true;
            if (oem.fold) {
                b.part(Part::Run);
                b.split(0, false);
            }
            if (b.open_tok_count() == 0 && u.skipped_only()) {   // nothing was measured on any level: the "Skipped" row names the unit
                b.drop_open();
                folded.skipped |= bit;
                key.rows = false;
            }
        }
        b.flush();
        if (after_header > before_row && b.row_count() == after_header) b.rewind(before_row, before_line);
        at = end;
    }
    emit_facts(b, oem, header);
    emit_deep(b, oem);
    // The PD steps no chip stands for (skipped EPR levels, placeholders of a kind not offered) join the "Skipped" row (slot 1).
    bool rest = false, none = false;   // the skipped ones on "Skipped", the never-offered ones on "None"
    if (oem.fold && pd_chips) {
        const uint16_t ranges = range_positions(steps);
        for (const auto& s : steps)
            if (chipless(s, ranges)) (never_offered(s) ? none : rest) = true;
    }
    auto collapsed = [&](uint32_t mask, const char* label, Tone t, uint16_t slot) {
        const bool r = (slot == 1 && rest) || (slot == 3 && none);
        if (!mask && !r) return;
        if (b.g) b.g->collapsed_masks[slot] = mask;
        b.begin(CompactKind::Collapsed, label, t, A::Count, slot);
        b.levels(r, 0);   // CompactRow::first: the row also lists the chipless PD steps
        TokenBuf tb = b.buf();
        collapsed_words(tb, steps, mask, r ? (slot == 3 ? 2 : 1) : 0, t);
    };
    collapsed(folded.absent, K2_P("No reply"), Tone::Dim, 0);
    // The levels nothing was measured on, a "Skipped" line per unit (family word, then the levels): the units with a line of their own.
    vooc_done = false;
    for (size_t i = 0; oem.fold && i < key_n; ++i) {
        const Key& key = keys[i];
        if (!key.rows) continue;
        if (key.probe) {
            unrun_open(b, CompactKind::Probe, A::Count, K2_P("Xiaomi"));
            {
                TokenBuf tb = b.buf();
                probe_row(tb, steps);
            }
            unrun_close(b);
        } else if (oem.vooc_watts && is_vooc(key.a)) {
            vooc_rows(b, steps, oem, key.a, folded, true);
        } else {
            unrun_open(b, key.pd ? CompactKind::Pd : CompactKind::Legacy, key.a, key.pd ? "PD" : display_name(key.a));
            {
                TokenBuf tb = b.buf();
                if (key.pd) pd_row(tb, steps, sweep, false);
                else legacy_row(tb, steps, key.a);
            }
            unrun_close(b);
        }
    }
    collapsed(folded.skipped, K2_P("Skipped"), Tone::Caution, 1);
    collapsed(0, K2_P("None"), Tone::Dim, 3);
    collapsed(folded.open, K2_P("No D+/D-"), Tone::Caution, 2);
    b.flush();
}
}  // namespace

void build(Layout& l, std::span<const ct::Step> steps, const OemNotes& oem, const ctsweep::View& sweep) {
    // Reset in place: `l = {}` builds a whole Layout on the stack first (about 2 KB, over the frame limit).
    for (Token& k : l.tokens) k = {};
    for (Row& r : l.rows) r = {};
    l.token_count = l.row_count = 0;
    l.cuts = 0;
    Sink s;
    s.l = &l;
    build_impl(s, steps, oem, sweep);
}

unsigned skipped_count(std::span<const ct::Step> steps) {
    unsigned n = 0;
    for (const auto& s : steps) n += ct::counts_as_skip(s);
    return n;
}

size_t build_compact(CompactGrid& g, const Metrics& m, std::span<CompactLine> out_lines,
                     std::span<const ct::Step> steps, const OemNotes& oem, const ctsweep::View& sweep) {
    g.row_count = g.fact_count = g.cuts = 0;
    g.pool[0] = 0;
    g.pool_used = 1;
    g.collapsed_masks = {};
    size_t line_n = 0;
    RowTokens rt;
    Sink s;
    s.g = &g;
    s.m = &m;
    s.lines = out_lines;
    s.line_n = &line_n;
    s.rt = &rt;
    build_impl(s, steps, oem, sweep);
    return line_n;
}

namespace {
static_assert(unsigned(Tone::Skip) < 8, "a fact row packs its label Tone in 3 bits");
bool fact_has(FactOf f, const ct::Step& s) {
    switch (f) {
    case FactOf::Vooc: return !s.hunt && oem_watts::in_family(oem_watts::Family::Vooc, s.algorithm);
    case FactOf::Deep: case FactOf::Cable: return false;
    default: return !s.hunt && ct::group(s.algorithm) == ct::Group::Pd;
    }
}
}  // namespace

bool row_has(const CompactRow& r, const ct::Step& s) {
    if (r.kind == CompactKind::Fact) return fact_has(fact_of(r), s);
    if (r.kind == CompactKind::Header || r.kind == CompactKind::Collapsed) return false;
    if (r.kind == CompactKind::Probe) return s.hunt;
    if (r.kind == CompactKind::Levels) {   // the family's first row draws its lead unit's chips, the later rows the other units
        const auto fam = oem_watts::kLevels[r.first].family;
        if (s.hunt || !oem_watts::in_family(fam, s.algorithm)) return false;
        return (r.first == oem_watts::span(fam).first) == (s.algorithm == static_cast<A>(r.algo));
    }
    if (s.hunt) return false;
    if (r.kind == CompactKind::Pd) return ct::group(s.algorithm) == ct::Group::Pd;   // every PD step: fixed, PPS, AVS, sweeps, revisions
    return !ct::is_pd_sweep(s) && static_cast<A>(r.algo) == s.algorithm;   // the SCP sweep is the SCP row's step
}

bool row_lists(const CompactRow& r, std::span<const ct::Step> s, size_t i) {
    if (!row_has(r, s[i])) return false;
    return r.part == Part::Whole || r.kind == CompactKind::Levels || in_skipped(s, i) == (r.part == Part::Unrun);
}

int row_section(const CompactGrid& g, size_t row) {
    for (size_t r = row + 1; r-- > 0;) {
        const CompactRow& cr = g.rows[r];
        if (cr.kind == CompactKind::Probe) return static_cast<int>(Section::Xiaomi);
        if (cr.kind != CompactKind::Header && cr.kind != CompactKind::Fact && cr.kind != CompactKind::Collapsed)
            return static_cast<int>(section_of(static_cast<A>(cr.algo)));
    }
    return -1;
}

const char* row_label(const CompactGrid& g, size_t row) {
    const CompactRow& cr = g.rows[row];
    if (cr.part == Part::Unrun) return K2_P("Skipped");
    switch (cr.kind) {
    case CompactKind::Header: return section_name(static_cast<Section>(cr.algo));
    case CompactKind::Probe: return K2_P("Xiaomi");
    case CompactKind::Fact: return g.pool.data() + cr.mv;
    case CompactKind::Collapsed: return cr.mv == 3 ? K2_P("None") : cr.mv == 2 ? K2_P("No D+/D-") : cr.mv ? K2_P("Skipped") : K2_P("No reply");
    case CompactKind::Levels: return oem_watts::kLevels[cr.first].word;
    case CompactKind::Pd: return "PD";
    default: return display_name(static_cast<A>(cr.algo));
    }
}

RowTokens::RowTokens() = default;
void row_tokens(const CompactGrid& g, size_t row, std::span<const ct::Step> steps, const ctsweep::View& sweep, RowTokens& out) {
    out.count = 0;
    const CompactRow& cr = g.rows[row];
    out.label_tone = cr.kind == CompactKind::Fact ? static_cast<Tone>(cr.algo & 7u) : cr.kind == CompactKind::Collapsed ? static_cast<Tone>(cr.algo)
                     : cr.kind == CompactKind::Header ? Tone::Caution : Tone::Dim;
    const char* lbl = row_label(g, row);
    uint8_t dummy_cuts = 0;
    TokenBuf tb{out.toks.data(), kMaxRowTokens, &out.count, &dummy_cuts};
    tb.put_str(out.label, sizeof out.label, lbl);
    const bool unrun = cr.part == Part::Unrun;
    if (unrun)   // the family word of its "Skipped" line
        tb.word(cr.kind == CompactKind::Pd ? "PD" : cr.kind == CompactKind::Probe ? K2_P("Xiaomi") :
                    cr.kind == CompactKind::Levels ? oem_watts::kLevels[cr.first].word : display_name(static_cast<A>(cr.algo)),
                Tone::Dim);
    switch (cr.kind) {
    case CompactKind::Header: break;
    case CompactKind::Probe: probe_row(tb, steps, cr.part == Part::Run); break;
    case CompactKind::Pd: pd_row(tb, steps, sweep, cr.mv & 1u); break;
    case CompactKind::Word: tb.word(row_word(static_cast<A>(cr.algo)), Tone::Dim); break;
    case CompactKind::Legacy:
        legacy_row(tb, steps, static_cast<A>(cr.algo));
        if (!unrun) out.label_sweep = fc_sweep_mark(steps, sweep, static_cast<A>(cr.algo), out.label_tone);
        break;
    case CompactKind::Levels: levels_row(tb, steps, static_cast<A>(cr.algo), cr.mv, cr.first, cr.count); break;
    case CompactKind::Fact:
        for (uint8_t i = 0; i < cr.count; ++i) {
            const FactToken& ft = g.fact_toks[cr.first + i];
            tb.word(std::string_view(g.pool.data() + ft.off, ft.len()), ft.tone());
            if (fact_of(cr) == FactOf::Cable && out.count) out.toks[out.count - 1].chip = true;   // its cells carry the identity bracket
        }
        break;
    case CompactKind::Collapsed:
        collapsed_words(tb, steps, g.collapsed_masks[cr.mv], cr.first ? (cr.mv == 3 ? 2 : 1) : 0, cr.mv == 1 || cr.mv == 2 ? Tone::Caution : Tone::Dim);
        break;
    }
    if (cr.part != Part::Whole) tb.split(unrun ? 1u : 0u, unrun);
}

LinePick line_pick(const RowTokens& row, const CompactLine& line, std::span<const ct::Step> s, bool fold, Part part) {
    LinePick p;
    p.fold = fold;
    p.part = part;
    unsigned before = 0, on = 0;   // fixed chips before the line, on it
    for (unsigned k = 0; k < row.count; ++k) {
        const Token& t = row.toks[k];
        const bool here = k >= line.first() && k < unsigned(line.first()) + line.count();
        if (t.kind) {
            if (t.mv < 16) p.ranges = uint16_t(p.ranges | 1u << t.mv);
            if (here && t.mv < 16) {
                if (!p.pos) p.pos = uint8_t(t.mv);
                p.mine = uint16_t(p.mine | 1u << t.mv);
            }
        } else if (t.chip && t.mv) {
            before += k < line.first();
            on += here;
        }
    }
    uint32_t key = 0;
    for (unsigned n = 0; on && n < before + on;) {   // the chips come out in fixed_row's order: walk to the line's first and last
        const ct::Step* x = nullptr;
        key = next_fixed(s, fold, key, &x);
        if (!key) break;
        if (part != Part::Whole && in_skipped(s, size_t(x - s.data())) != (part == Part::Unrun)) continue;   // not this line's part
        if (n == before) p.lo = key;
        p.hi = key;
        ++n;
    }
    return p;
}
bool line_has(const LinePick& p, std::span<const ct::Step> s, size_t i) {
    if (i >= s.size()) return false;
    const ct::Step& x = s[i];
    if (p.part != Part::Whole && in_skipped(s, i) != (p.part == Part::Unrun)) return false;
    if (x.hunt) return p.units >> unsigned(A::Count) & 1;
    if (unsigned(x.algorithm) < 32 && (p.units >> unsigned(x.algorithm) & 1)) return true;   // a unit the folded row names
    if (ct::group(x.algorithm) != ct::Group::Pd) return false;
    if (p.pd) return true;   // the PD block folded as one word
    if (on_chip(x, p.ranges, p.fold)) {
        if (kind_of(x.algorithm)) return x.pos < 16 && (p.mine >> x.pos & 1);   // the line's APDOs: their steps and sweeps
        const uint32_t k = fixed_key(x, i);
        return p.lo && p.lo <= k && k <= p.hi;
    }
    return p.rest && never_offered(x) == p.none;
}

LinePick collapsed_pick(const CompactGrid& g, size_t row, std::span<const ct::Step> s) {
    LinePick p;
    if (row >= g.row_count || g.rows[row].kind != CompactKind::Collapsed) return p;
    const CompactRow& cr = g.rows[row];
    p.units = g.collapsed_masks[cr.mv];
    for (unsigned a = 0; a < unsigned(A::Count); ++a) {
        if (!(p.units >> a & 1)) continue;
        p.pd |= ct::group(static_cast<A>(a)) == ct::Group::Pd;   // the PD block folded as one word
        if (is_vooc(static_cast<A>(a)))   // the VOOC family folds as its lead's one word: the row opens all three units
            for (const A v : {A::Vooc, A::SuperVooc, A::SuperVooc65}) p.units |= 1u << unsigned(v);
    }
    if (cr.first) { p.rest = true; p.none = cr.mv == 3; p.ranges = range_positions(s); }   // the PD steps no chip stands for
    return p;
}
A line_algorithm(const LinePick& p, std::span<const ct::Step> s) {
    if (p.pos)
        for (const auto& x : s)
            if (kind_of(x.algorithm) && x.pdo && !x.hunt && x.pos == p.pos) return x.algorithm;
    return A::Count;
}
const char* line_word(const LinePick& p, std::span<const ct::Step> s) {
    const A a = line_algorithm(p, s);
    if (a == A::Count && p.lo) {   // a fixed line: "EPR" when every level on it is an EPR one
        bool epr = true;
        for (size_t i = 0; i < s.size() && epr; ++i)
            if (fixed_chip(s[i], p.fold) && fixed_key(s[i], i) >= p.lo && fixed_key(s[i], i) <= p.hi) epr = s[i].mv > 20000;
        if (epr) return "EPR";
    }
    if (a == A::EprAvs)   // "EPR AVS" only when every AVS chip of the line is EPR
        for (const auto& x : s)
            if (x.algorithm == A::SprAvs && x.pdo && !x.hunt && x.pos < 16 && (p.mine >> x.pos & 1)) return "AVS";
    return a == A::Count ? "PD" : a == A::EprAvs ? K2_P("EPR AVS") : kind_word(kind_of(a));
}
bool line_sweep(const RowTokens& row, const CompactLine& line, Tone& out) {
    bool any = false;
    for (unsigned k = line.first(); k < unsigned(line.first()) + line.count() && k < row.count; ++k) {
        const Token& t = row.toks[k];
        if (!t.sweep) continue;
        const Tone tn = Tone(t.sweep - 1);
        if (!any || tone_rank(tn) > tone_rank(out)) out = tn;
        any = true;
    }
    return any;
}

bool row_has(const Row& r, const ct::Step& s) {
    if (r.header) return false;
    if (r.fact) return fact_has(static_cast<FactOf>(r.fact_of), s);
    if (r.probe) return s.hunt;
    if (r.levels) {   // pos: its first level; the family's first row its lead unit, the later rows the other units (as CompactRow)
        const auto fam = oem_watts::kLevels[r.pos].family;
        return !s.hunt && oem_watts::in_family(fam, s.algorithm) && (r.pos == oem_watts::span(fam).first) == (r.algorithm == s.algorithm);
    }
    if (s.hunt) return false;
    if (r.pd) return ct::group(s.algorithm) == ct::Group::Pd;
    return !ct::is_pd_sweep(s) && r.algorithm == s.algorithm;
}

step_label::Text levels_footer(const CompactRow& r, const char* label) {
    step_label::Text t;
    if (r.kind != CompactKind::Levels || !r.count) return t;
    const oem_watts::Span sp = oem_watts::span(oem_watts::kLevels[r.first].family);
    unsigned top = 0;   // the highest claimed level + 1; 0: none claimed
    bool ran = false;   // some level not reached: the ladder ran its course below it
    for (unsigned i = r.first; i < unsigned(r.first) + r.count; ++i) {
        const oem_watts::Claim c = oem_watts::unpack(r.mv, i - sp.first);
        if (c == oem_watts::Claim::Claimed) top = i + 1;
        ran |= c == oem_watts::Claim::NotReached;
    }
    char w[24] = {};
    Out o{w, sizeof w};
    if (top) {   // "up to 120W claimed"; a one-level row names its level: "20W claimed"
        if (r.count > 1) o.put(K2_P("up to "));
        o.num(oem_watts::kLevels[top - 1].w);
        o.put(K2_P("W claimed"));
    } else {   // "50-120W not reached" / "20W not tested"
        o.num(oem_watts::kLevels[r.first].w);
        if (r.count > 1) { o.put('-'); o.num(oem_watts::kLevels[r.first + r.count - 1].w); }
        o.put(ran ? K2_P("W not reached") : K2_P("W not tested"));
    }
    if (std::strlen(label) + 2 + o.n <= kFooterChars) { put_word(t, label); put_word(t, ": "); }
    put_word(t, w);
    return t;
}

void add_note(Layout& l, const char* label, Tone t, std::initializer_list<const char*> words) {
    Sink b;
    b.l = &l;
    b.begin(CompactKind::Fact, label, t, A::Count);
    if (!b.lrow) return;
    for (const char* w : words) b.word(w, Tone::Dim);
    b.flush();
}

namespace {
enum class Fam : uint8_t { Pd, Mi, Qc, Afc, Huawei, Oppo, Ufcs, Count };
Fam family_of(const ct::Step& x) {
    if (x.hunt) return Fam::Mi;
    switch (x.algorithm) {
    case A::Qc2: case A::Qc3: case A::Qc3Plus: case A::Qc2ClassB: case A::Qc3ClassB: return Fam::Qc;
    case A::Afc: return Fam::Afc;
    case A::Fcp: case A::Scp: return Fam::Huawei;
    case A::Vooc: case A::SuperVooc: case A::SuperVooc65: return Fam::Oppo;
    case A::Ufcs: case A::Vivo: return Fam::Ufcs;
    default: return ct::group(x.algorithm) == ct::Group::Pd ? Fam::Pd : Fam::Count;
    }
}
// The current a step is ranked by: what its label shows, or for an AVS offer (no amps in the words) the offer's limit at the
// step's voltage, so a 28 V AVS offer is not outranked by a 20 V fixed one.
unsigned rank_ma(const ct::Step& x) {
    if (x.hunt) return x.ma;   // a Xiaomi mode: the current it asks (its label words the watts)
    if (const unsigned ma = step_label::amps_ma(x)) return ma;
    return x.avs && x.pdo ? pd::current_limit_ma(pd::decode_pdo(x.pdo), x.mv) : 0u;
}
struct Best { bool have = false; const ct::Step* step = nullptr; unsigned mw = 0, mv = 0, ma = 0; bool hs = false; unsigned cw = 0; };
}  // namespace

size_t summarize(std::span<const ct::Step> steps, std::span<SummaryLine> out) {
    Best best[unsigned(Fam::Count)];
    for (const auto& x : steps) {
        const Fam f = family_of(x);
        if (f == Fam::Count || x.verdict != ct::Verdict::Pass || is_revision(x.algorithm) || ct::is_sweep(x)) continue;
        const Unit u = unit_of(steps, x.algorithm);
        if (x.algorithm == A::Qc3Plus && u.no_qc3plus) continue;   // the 5 V baseline of a charger without QC3+
        if (u.class_a_ramp()) continue;   // plain QC2 / QC3 levels: never "QC3B 12V"
        const bool pd = f == Fam::Pd;
        const unsigned ma = pd || x.hunt ? rank_ma(x) : 0;
        // A D+/D- handshake that proved no voltage (VOOC 5 V handshake, SVOOC frames seen) has no voltage to rank by.
        const bool unproven = !pd && !x.hunt && (x.detail == uint8_t(fc::Fail::NoVoltage) || x.detail == uint8_t(fc::Fail::Detected));
        const unsigned mv = unproven ? 0 : x.mv;
        if (!unproven && !mv) continue;
        const unsigned mw = math::mw_of(mv, ma);
        const unsigned cw = oem_watts::step_mw(x);   // SCP / UFCS: the level's claimed watts, its line's words; never ranked across families
        Best& b = best[unsigned(f)];
        // Within the family the claimed watts lead the volts (the line names them); on a tie the later (more capable) protocol wins.
        if (!b.have || mw > b.mw || (mw == b.mw && cw > b.cw) || (mw == b.mw && cw == b.cw && mv > b.mv) ||
            (mw == b.mw && cw == b.cw && mv == b.mv && x.algorithm >= b.step->algorithm))
            b = {true, &x, mw, mv, ma, unproven && x.detail == uint8_t(fc::Fail::NoVoltage), cw};
    }
    Fam order[unsigned(Fam::Count)];
    size_t n = 0;
    for (unsigned f = 0; f < unsigned(Fam::Count); ++f) if (best[f].have) order[n++] = Fam(f);
    // Insertion sort, stable and allocation-free (std::stable_sort would pull in the heap): watts, then volts, descending.
    const auto before = [&](Fam a, Fam b) {
        const Best& x = best[unsigned(a)];
        const Best& y = best[unsigned(b)];
        return x.mw != y.mw ? x.mw > y.mw : x.mv > y.mv;
    };
    for (size_t i = 1; i < n; ++i)
        for (size_t j = i; j > 0 && before(order[j], order[j - 1]); --j) std::swap(order[j], order[j - 1]);
    size_t written = 0;
    for (size_t i = 0; i < n && written < out.size(); ++i) {
        const Best& b = best[unsigned(order[i])];
        SummaryLine& line = out[written++];
        line = {};
        Out o{line.text, sizeof line.text};
        o.put(order[i] == Fam::Oppo ? "VOOC" : step_label::protocol(*b.step).c_str());   // the family's word, never a version
        const step_label::Text t = b.cw ? oem_watts::watts(b.cw) : b.mv ? step_label::params(*b.step) : step_label::Text{};
        if (b.cw || b.mv) { if (t.len) { o.put(' '); o.put(t.c_str()); } }   // "SCP 22.5W", "20V 3.35A"; a VOOC level: the word alone
        else { o.put(' '); o.put(b.hs ? "ok" : "seen"); }
        line.mw = b.mw; line.mv = b.mv;
    }
    return written;
}

uint8_t kind_of(A a) { return a == A::Pps ? kKindPps : a == A::SprAvs ? kKindSprAvs : a == A::EprAvs ? kKindEprAvs : uint8_t(0); }
A kind_algorithm(uint8_t kind) { return kind == kKindPps ? A::Pps : kind == kKindSprAvs ? A::SprAvs : kind == kKindEprAvs ? A::EprAvs : A::Count; }
const char* kind_word(uint8_t kind) { return kind == kKindPps ? "PPS" : kind ? "AVS" : ""; }
// range_row's chip rule: any step names the range (a skipped one's chip sits on the PD "Skipped" line).
uint16_t range_positions(std::span<const ct::Step> s) {
    uint16_t m = 0;
    for (const auto& x : s) {
        if (!kind_of(x.algorithm) || !x.pdo || x.hunt || !x.pos || x.pos > 15) continue;
        m = uint16_t(m | 1u << x.pos);
    }
    return m;
}
int token_width(const Token& t, const Metrics& m) {
    const int word = t.kind && m.kind_cells ? int(std::strlen(kind_word(t.kind)) + 1) : 0;   // "PPS " drawn before a range chip's volts
    return (int(std::strlen(t.text)) + word) * m.adv + (t.chip ? 2 * m.pad + m.mark : 0);
}
int cell_width(const Token& t, const Metrics& m) {
    int n = t.kind && m.kind_cells ? int(std::strlen(kind_word(t.kind)) + 1) : 0;
    for (int i = 0; t.text[i] && (!t.chip || t.text[i] != ' '); ++i) ++n;   // a chip's volt text; a word is whole
    return n * m.adv + 2 * m.pad;
}
char mark(Tone t) {
    switch (t) {
    case Tone::Pass: return '\x01';
    case Tone::Fail: return '\x02';
    case Tone::Partial: return '~';
    case Tone::Skip: return '-';
    case Tone::Pending: return '.';
    default: return ' ';
    }
}

size_t wrap(const Layout& l, const Metrics& m, std::span<Line> out) {
    struct Ctx { std::span<Line> out; size_t n; uint8_t r; uint8_t rfirst; };
    Ctx c{out, 0, 0, 0};
    for (size_t r = 0; r < l.row_count; ++r) {
        const Row& row = l.rows[r];
        if (row.header) {
            if (c.n < out.size()) out[c.n++] = {static_cast<uint8_t>(r), row.first, 0, true};
            continue;
        }
        c.r = static_cast<uint8_t>(r);
        c.rfirst = row.first;
        wrap_row_tokens(std::span<const Token>(l.tokens.data() + row.first, row.count), m,
                        [](void* p, uint8_t first, uint8_t count, bool head) {
                            auto* cx = static_cast<Ctx*>(p);
                            if (cx->n < cx->out.size())
                                cx->out[cx->n++] = {cx->r, static_cast<uint8_t>(cx->rfirst + first), count, head};
                        },
                        &c, row.part == Part::Unrun);
    }
    return c.n;
}
}  // namespace k2::result_layout
