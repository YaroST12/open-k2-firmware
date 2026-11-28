// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD spec section's words and numbers, as pure text over a specsec::Cell: the ResultGrid label of each check, the value in
// its unit, the grid cell, and the rows of the spec check's detail page. No driver, no UI state: the charger-test page draws what
// these return, the host tests read it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string_view>

#include "k2/chargertest/spec_rows.hpp"   // empty without K2_SPECROWS
#include "k2/core/strpack.hpp"
#include "k2/chargertest/spec_section.hpp"
#include "k2/pdspec/plan.hpp"
#include "k2/pdspec/result.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/ui_style.hpp"

namespace k2::spectext {

namespace sc = pdspec;

// The ResultGrid's label strip (font 12, kResultLabelW - 8 = 46 px): at most 7 characters, by sc::Check.
// k2-plain-begin: char array table, strlen()ed by callers
inline constexpr char kCheckShort[][8] = {
    "Accept",  "PS_RDY",  "VBUS go", "Rdy hi",  "Rdy low", "Rise",    "Fall",    "Oversh",  "Level",   "PPS mon", "PPS lvl",
    "PPS set", "PPS t/o", "EPR t/o", "HR 0V",   "HR off",  "HR on",   "HR caps", "Detach",  "Re-att",  "Src rst", "PPS bnd",
    "PPS rdy", "PPS ovs", "PPS tr",  "PPS st",  "Stat t",  "AVS mon", "AVS lvl", "AVS bnd", "AVS rdy", "AVS ovs", "AVS tr",
    "Re-caps", "PPS trk", "AVS trk", "PDO ord", "Fix PDP", "AVS PDP", "PPS PDP", "EPR PDP", "EAV mon", "EAV lvl", "EAV bnd", "EAV rdy",
    "EAV ovs", "EAV tr",  "EAV trk",
};
// k2-plain-end
static_assert(std::size(kCheckShort) == sc::kChecks, "one grid label per check");
static_assert(all_fit(kCheckShort, kLabelAdv, kit::kResultLabelW - 8), "a check label is wider than the label strip");

inline constexpr const char* label(sc::Check c) { return kCheckShort[static_cast<std::size_t>(c)]; }

// The detail page's keys (a KvTable at x72, 18 characters of value).
inline constexpr const char* kDetailKeys[] = {K2_P("Verdict"), K2_P("Worst"), K2_P("Limit"), K2_P("Count"), K2_P("Fails"), "At", K2_P("Penalty")};
inline constexpr int kDetailRows = static_cast<int>(std::size(kDetailKeys));
static_assert(all_fit_p(kDetailKeys, kSmallAdvPx, kit::kKvValueX - 6 - 4), "a Detail key runs into the value column");
// A skip reason as a Detail value (18 characters) and as the lone grid cell (font 16, 150 px).
static_assert(fits_px_p(kSmallAdvPx, sc::skip_name(sc::Skip::NoEprProof), 150), "a skip reason is wider than its cell");

inline void put_int(StrBufBase& s, std::int32_t v) {
    if (v < 0) s.put_char('-');
    s.put_u32(v < 0 ? 0u - static_cast<std::uint32_t>(v) : static_cast<std::uint32_t>(v));   // INT32_MIN included
}

// One measured value in its unit: us as ms with one decimal, ms whole, mV as volts with two decimals, a count bare.
inline void put_value(StrBufBase& s, sc::Unit u, std::int32_t v) {
    if (v >= static_cast<std::int32_t>(sc::kNever)) { s.put(K2_P("not seen")); return; }
    switch (u) {
        case sc::Unit::Us: s.put_fixed(v, 1).put("ms"); return;
        case sc::Unit::Ms: put_int(s, v); s.put("ms"); return;
        case sc::Unit::Mv: s.put_fixed(v, 2).put_char('V'); return;
        case sc::Unit::Count: put_int(s, v); return;
    }
}

// The limit a check was judged against, from its bounds in the check's unit.
inline void put_limit(StrBufBase& s, const sc::CheckDef& d, std::int32_t lo, std::int32_t hi) {
    switch (d.kind) {
        case sc::Kind::Max: s.put("max "); put_value(s, d.unit, hi); return;
        case sc::Kind::Min: s.put("min "); put_value(s, d.unit, lo); return;
        case sc::Kind::Range:
            // One open side (an overshoot): only the bound that applies.
            if (lo <= -sc::kOpenLimit) { s.put("max "); put_value(s, d.unit, hi); return; }
            if (hi >= sc::kOpenLimit) { s.put("min "); put_value(s, d.unit, lo); return; }
            put_value(s, d.unit, lo);
            s.put_char('-');
            put_value(s, d.unit, hi);
            return;
    }
}
// The limit the cell kept (live and restored alike).
inline void put_limit(StrBufBase& s, const sc::CheckDef& d, const specsec::Cell& c) {
    put_limit(s, d, specsec::dequantize_limit(d.unit, c.lo, false), specsec::dequantize_limit(d.unit, c.hi, true));
}

// The PDO order and the caps power rules read in words (their finding and the PDO it names), not as a number.
constexpr bool is_order(int check) { return sc::word_check(static_cast<sc::Check>(check)); }
constexpr bool is_caps(int check) { return sc::caps_check(static_cast<sc::Check>(check)); }
// A caps rule's '#' in the worst case per unit ("20V", "3.25A", "240W"): every finding fits the Detail value box and the footer.
constexpr unsigned caps_unit_cells(char u) { return u == 'A' ? 5 : u == 'W' ? 4 : u == 'V' ? 3 : 1; }
static_assert([] {
    for (const sc::CapsWord& w : sc::kCapsWords)
        if (!fits_px_p(kSmallAdvPx, w.text, (208 - kit::kKvValueX - 4) - kSmallAdvPx * (caps_unit_cells(w.unit) - 1))) return false;
    return fits_px_p(kSmallAdvPx, sc::kCapsPass, 208 - kit::kKvValueX - 4);
}(), "a caps rule finding is wider than the Detail value box");
static_assert(fits_px_p(kSmallAdvPx, K2_P("Fail, R3.2 rule"), 208 - kit::kKvValueX - 4), "the caps fail text is wider than the Detail value box");
static_assert(fits_px_p(kSmallAdvPx, K2_P("PDP 100W, no SCE"), 208 - kit::kKvValueX - 4), "the caps limit text is wider than the Detail value box");
// The finding in words: the PDO order's name, or a caps rule's words with b in place of '#' ("15-20V want 5A"), "fits PDP" when none.
inline void put_word(StrBufBase& s, int check, std::int32_t value, std::uint8_t b) {
    if (!is_caps(check)) { s.put(sc::order_name(value)); return; }
    const sc::CapsWord* w = sc::caps_word(static_cast<sc::Check>(check), value);
    if (!w) { s.put(sc::kCapsPass); return; }
    strpack::for_chars(w->text, [&](char ch) {
        if (ch != '#') { s.put_char(ch); return; }
        if (w->unit == 'A') {   // 50 mA steps: "3A", "3.25A", "2.2A"
            s.put_u32(b / 20u);
            if (const unsigned f = (b % 20u) * 5u) { s.put_char('.').put_char(char('0' + f / 10u)); if (f % 10u) s.put_char(char('0' + f % 10u)); }
        } else {
            s.put_u32(b);
        }
        s.put_char(w->unit);
    });
}

// A word check's note: the soft bits alone name their finding; else "note, R3.x rule", the revision the named finding fails from (the
// caps word's rev; the PDO order's AVS after PPS is R3.2).
inline void put_note(StrBufBase& s, int check, std::int32_t value, std::uint8_t b) {
    const sc::Check c = static_cast<sc::Check>(check);
    if (is_caps(check) && (value & sc::kCapsNoSce)) { s.put(K2_P("no SCE")); return; }   // the PDOs' PDP is a bound: every finding a note
    const sc::CapsWord* w = is_caps(check) ? sc::caps_word(c, value) : nullptr;
    const unsigned rev = w && w->rev ? w->rev : 0x32u;
    if (is_caps(check) && !(value & ~sc::caps_soft(c))) {   // the soft bits alone: the finding; an out of spec offer names its revision
        put_word(s, check, value, b);
        if (w && w->note) s.put(K2_P(" (R")).put_u32(rev >> 4).put_char('.').put_u32(rev & 15u).put_char(')');
        return;
    }
    s.put(K2_P("note, R")).put_u32(rev >> 4).put_char('.').put_u32(rev & 15u).put(K2_P(" rule"));
}

// Where the worst measurement happened (the aggregate's a / b, result.hpp "where"). false = no object ("the source").
inline bool put_where(int k, std::uint8_t a, std::uint8_t b, StrBufBase& s) {
    if (is_order(k)) {   // a = the PDO; the order's b = the source's Revision (major << 4 | minor, 0 = no answer), a caps rule's the want
        if (!a) { s.put(K2_P("the source")); return false; }
        s.put("PDO ").put_u32(a);
        if (b && !is_caps(k)) s.put(K2_P(", rev ")).put_u32(b >> 4u).put_char('.').put_u32(b & 15u);
        return true;
    }
    const bool fixed_walk = k < static_cast<int>(sc::Check::PpsMonotonic);
    if (fixed_walk && b < 16) {
        s.put("PDO ").put_u32(a).put(" to ").put_u32(b);
    } else if (fixed_walk || k < static_cast<int>(sc::Check::PpsKeepAlive) ||
               (k >= static_cast<int>(sc::Check::PpsBand) && k <= static_cast<int>(sc::Check::AvsTransient)) ||
               k >= static_cast<int>(sc::Check::PpsTrack)) {
        // A programmable move: APDO, step class, direction and the level asked for ("APDO 5 c2 dn 10.9V").
        s.put(K2_P("APDO ")).put_u32(a & 0x0Fu).put(" c").put_u32((a >> 4) & 7u).put(a & 0x80u ? " dn " : " up ");
        s.put_u32(b / 10u).put(".").put_u32(b % 10u).put("V");
    } else if (a) {
        s.put("PDO ").put_u32(a);
    } else {
        s.put(K2_P("the source"));
        return false;
    }
    return true;
}

// The grid cell of one check (one wide VerdictCell). `text` holds the number; `shown` is what the cell prints.
//   skip: the reason, struck out. pending: empty. unverified (an inferred limit): the number, no pass/fail look.
//   pass / fail: the number, then ", N fail" when it failed.
// `fails`: the true count of a tool cell (the Cell's own saturates at 255); kCellFails = the cell's own.
inline constexpr unsigned kCellFails = ~0u;
inline kit::Verdict cell_view(int check, const specsec::Cell& c, StrBufBase& text, std::string_view& shown, unsigned fails = kCellFails) {
    const unsigned nf = fails == kCellFails ? c.fails : fails;
    const sc::Unit u = sc::kDefs[static_cast<std::size_t>(check)].unit;
    text.clear();
    shown = {};
    if (is_order(check) && c.measured()) {
        put_word(text, check, c.value, c.b);
        shown = text.view();
        return c.verdict() == sc::Verdict::Fail ? kit::Verdict::Fail : c.verdict() == sc::Verdict::Pass ? kit::Verdict::Pass : kit::Verdict::None;
    }
    switch (c.verdict()) {
        case sc::Verdict::Skip: shown = sc::skip_name(c.skip()); return kit::Verdict::Skip;
        case sc::Verdict::Pending: return kit::Verdict::Pending;
        case sc::Verdict::Unverified:
            put_value(text, u, specsec::dequantize(u, c.value));
            shown = text.view();
            return kit::Verdict::None;
        case sc::Verdict::Pass:
        case sc::Verdict::Fail:
            put_value(text, u, specsec::dequantize(u, c.value));
            if (nf) text.put(", ").put_u32(nf).put(K2_P(" fail"));
            shown = text.view();
            return nf ? kit::Verdict::Fail : kit::Verdict::Pass;
    }
    return kit::Verdict::None;
}

// One Detail row. The limit, the count and the place come from the cell (live run and journal resume alike); a cell restored from a
// journal written before the detail record has none (n = 0) and reads a dim "-".
inline void detail_value(int row, int check, const specsec::Cell& c, StrBufBase& s, std::uint16_t& color, unsigned fails = kCellFails) {
    const unsigned nf = fails == kCellFails ? c.fails : fails;
    color = kText;
    const sc::CheckDef& d = sc::kDefs[static_cast<std::size_t>(check)];
    const sc::Verdict v = c.verdict();
    const bool measured = c.measured();
    const bool judged = v == sc::Verdict::Pass || v == sc::Verdict::Fail;
    if (is_order(check) && measured) {   // the finding, and the rule: an R3.2 rule is judged only on a reported R3.2
        if (row == 0 && v == sc::Verdict::Unverified) { s.put(K2_P("Note")); return; }
        if (row == 1) { put_word(s, check, c.value, c.b); return; }
        if (row == 2 && c.detailed() && is_caps(check)) {   // the PDP the rules used and where it came from (caps_meas lo)
            s.put("PDP ").put_u32(static_cast<std::uint16_t>(c.lo) & 0xFFu).put(c.lo & 0x200 ? K2_P("W, no SCE") : c.lo & 0x100 ? K2_P("W, ext") : K2_P("W, PDOs"));
            return;
        }
        if (row == 2 && c.detailed()) { s.put(c.hi ? K2_P("AVS: fail if R3.2") : K2_P("spec order")); return; }
    }
    switch (row) {
        case 0:
            switch (v) {
                case sc::Verdict::Pass: s.put("Pass"); color = kOk; return;
                case sc::Verdict::Fail:   // a caps rule names the revision it fails from: "Fail, R3.2 rule"
                    s.put("Fail");
                    if (is_caps(check) && measured) {
                        const sc::Check cc = static_cast<sc::Check>(check);
                        const std::int32_t hard = c.value & ~sc::caps_soft(cc) & ~sc::kCapsNoSce;
                        const sc::CapsWord* w = hard ? sc::caps_word(cc, hard) : nullptr;
                        const unsigned rev = w && w->rev ? w->rev : 0x32u;
                        s.put(K2_P(", R")).put_u32(rev >> 4).put_char('.').put_u32(rev & 15u).put(K2_P(" rule"));
                    }
                    color = kError;
                    return;
                case sc::Verdict::Unverified: s.put(K2_P("Unverified")); return;
                case sc::Verdict::Skip: s.put("Skip"); color = kDim; return;
                case sc::Verdict::Pending: s.put(K2_P("Pending")); color = kDim; return;
            }
            return;
        case 1:
            if (measured) put_value(s, d.unit, specsec::dequantize(d.unit, c.value));
            else { s.put(sc::skip_name(c.skip())); color = kDim; }
            return;
        case 2:
            if (measured && c.detailed()) put_limit(s, d, c);
            else { s.put(measured ? "-" : K2_P("not judged")); color = kDim; }
            return;
        case 3:
            if (c.detailed()) {
                s.put_u32(c.n);
                // A caps check failed on a judged bit that names the cell; its always-note bit (an optional voltage) is listed here.
                const std::int32_t soft = is_caps(check) ? sc::caps_soft(static_cast<sc::Check>(check)) : 0;
                if ((c.value & soft) && (c.value & ~soft & ~sc::kCapsNoSce)) s.put(K2_P(", 1 note"));
            }
            else { s.put(measured ? "-" : "0"); color = kDim; }   // a skipped or not-yet-seen check counts nothing: dim like its siblings
            return;
        case 4: s.put_u32(nf); color = nf && judged ? kCaution : judged ? kText : kDim; return;
        case 5:
            if (!measured) { s.put("none"); color = kDim; return; }
            if (!c.detailed()) { s.put("-"); color = kDim; return; }
            if (!put_where(check, c.a, c.b, s)) color = kDim;
            return;
        case 6: {
            const std::uint32_t pts = judged ? static_cast<std::uint32_t>(d.weight) * nf : 0;
            s.put_u32(pts);
            color = pts ? kCaution : judged ? kText : kDim;
            return;
        }
        default: return;
    }
}

// ---- Layout B: a range's own checks -------------------------------------------------------------------------------------------
// A range line's footer when its word is not "spec": the check behind the word, its worst value and its fails ("PPS ovs: 9.90V, 2 fail";
// over an inferred limit "2 over"), shortened to the 27 footer cells by dropping the value, then the count.
inline void range_footer(StrBufBase& f, const specsec::Apdo& p, const specsec::RangeSpec& rs) {
    const sc::Check c = specsec::apdo_check(p.avs, rs.slot);
    if (c == sc::Check::Count) return;
    const specsec::Cell& cell = p.cells[rs.slot];
    const sc::Unit u = sc::def(c).unit;
    StrBuf<48> g;
    for (int part = 2; part >= 0; --part) {
        g.clear();
        g.put(label(c)).put(": ");
        if (part != 1) put_value(g, u, specsec::dequantize(u, cell.value));
        if (part == 2) g.put(", ");
        if (part >= 1) g.put_u32(cell.fails).put(sc::def(c).inferred ? K2_P(" over") : K2_P(" fail"));
        if (text_cells(g.view()) <= 27) break;
    }
    f.put(g.view());
}
// A range's spec row on its Steps page: the worst value as the tail (none when nothing was measured) ...
inline void slot_tail(int check, const specsec::Cell& c, StrBufBase& s) {
    const sc::Unit u = sc::kDefs[static_cast<std::size_t>(check)].unit;
    if (c.measured()) put_value(s, u, specsec::dequantize(u, c.value));
}
// ... and the limit and count as its note (31 cells): "max 9.65V, 14 measured", the skip reason, or "not judged".
inline void slot_note(int check, const specsec::Cell& c, StrBufBase& s) {
    if (c.verdict() == sc::Verdict::Skip) { s.put(sc::skip_name(c.skip())); return; }
    if (!c.measured()) { s.put(K2_P("not judged")); return; }
    if (!c.detailed()) { s.put("-"); return; }
    StrBuf<48> g;
    for (int part = 2; part >= 0; --part) {
        g.clear();
        put_limit(g, sc::kDefs[static_cast<std::size_t>(check)], c);
        if (part) g.put(", ").put_u32(c.n);
        if (part == 2) g.put(K2_P(" measured"));
        if (text_cells(g.view()) <= static_cast<int>(kit::kNoteMaxPx / kLabelAdv)) break;
    }
    s.put(g.view());
}

#if K2_SPECROWS
// ---- the per-transition rows (specsec::Row): name, value, tail ----------------------------------------------------------------------
// A row of the spec detail list reads  5->9V      9.21V  -0.29V : the pair (or the programmable window and step) at x28, the value in the
// check's own unit at x104, the margin right-aligned to x214. Every text keeps its column for any row (a row read back from a journal
// can hold anything): the name 9 cells (fixed) / 16 (programmable), the value and the tail 6.

namespace rowtext {

inline constexpr int kNameFixedCells = 9, kNameProgCells = 16, kNumCells = 6;

// The number part of a fixed-point text (a '+' before a positive one when asked), as precise as the room allows: max_dec decimals,
// then fewer until it fits `width` characters.
inline void fit_fixed(StrBufBase& out, std::int32_t milli, int max_dec, int width, bool plus) {
    for (int d = max_dec;; --d) {
        out.clear();
        if (plus && milli > 0) out.put_char('+');
        out.put_fixed(milli, d);
        if (static_cast<int>(out.view().size()) <= width || d == 0) return;
    }
}

// A time given in tenths of a millisecond: 4.5ms, 12ms, 169ms, 1.5s. `plus` prefixes '+' to a positive one (a margin). 6 cells at most.
inline void put_time(StrBufBase& s, std::int32_t tenths, bool plus) {
    const bool neg = tenths < 0;
    const std::uint32_t a = neg ? 0u - static_cast<std::uint32_t>(tenths) : static_cast<std::uint32_t>(tenths);
    if (neg) s.put_char('-');
    else if (plus && a) s.put_char('+');
    if (a < 100u) s.put_fixed(static_cast<std::int32_t>(a * 100u), 1).put("ms");
    else if (a < 9950u) s.put_u32((a + 5u) / 10u).put("ms");
    else s.put_fixed(static_cast<std::int32_t>((a + 500u) / 1000u * 100u), 1).put_char('s');
}

// Millivolts as volts, 'V' included, 6 cells at most.
inline void put_volts(StrBufBase& s, std::int32_t mv, bool plus) {
    StrBuf<16> t;
    fit_fixed(t, mv, 2, kNumCells - 1, plus);
    s.put(t.view()).put_char('V');
}

// One level of a pair, with the decimals it has (at most `dec`): 9, 9.5, 9.25.
inline void put_level(StrBufBase& s, std::uint16_t mv, int dec) {
    const int nat = mv % 100u ? 2 : mv % 1000u ? 1 : 0;
    s.put_fixed(mv, nat < dec ? nat : dec);
}

}  // namespace rowtext

constexpr bool row_known(const specsec::Row& r) { return r.check < sc::kChecks; }

// 5->9V, 12->15V, 5->9.5V. A programmable pass: its window and step class, 3.3-11V 100mV, 15-28V slam.
inline void put_row_name(const specsec::Row& r, StrBufBase& s) {
    if (r.flags & specsec::kRowProg) {
        rowtext::put_level(s, r.a, 1);
        s.put_char('-');
        rowtext::put_level(s, r.b, 1);
        s.put_char('V').put_char(' ');
        const std::uint8_t cls = specsec::row_class(r);
        if (cls >= sc::kSlam) {
            s.put("slam");
        } else {
            const bool avs = row_known(r) && sc::avs_check(static_cast<sc::Check>(r.check));
            const std::int32_t mv = sc::step_mv(avs ? sc::ProgKind::Avs : sc::ProgKind::Pps, cls);
            if (mv >= 1000) s.put_u32(static_cast<std::uint32_t>(mv / 1000)).put_char('V');
            else s.put_u32(static_cast<std::uint32_t>(mv)).put("mV");
        }
        return;
    }
    // The pair keeps its decimals while it fits the 9 cells, then loses them.
    for (int dec = 2;; --dec) {
        StrBuf<24> t;
        rowtext::put_level(t, r.a, dec);
        t.put("\xE2\x86\x92");
        rowtext::put_level(t, r.b, dec);
        t.put_char('V');
        if (text_cells(t.view()) <= rowtext::kNameFixedCells || dec == 0) { s.put(t.view()); return; }
    }
}

// The value in the check's unit: 9.21V, 4.5ms, 169ms, 1.5s; signed millivolts for a programmable pass's error; `never` for no event.
inline void put_row_value(const specsec::Row& r, StrBufBase& s) {
    if (!row_known(r)) return;
    if (r.value == specsec::kUnseen) { s.put(K2_P("never")); return; }
    const std::int32_t v = r.value;
    switch (sc::kDefs[r.check].unit) {
        case sc::Unit::Us: rowtext::put_time(s, v, false); return;
        case sc::Unit::Ms: rowtext::put_time(s, v * 10, false); return;
        case sc::Unit::Mv:
            if (!(r.flags & specsec::kRowProg)) { rowtext::put_volts(s, v * 10, false); return; }
            if (v > -100 && v < 100) {   // under a volt: whole millivolts with their sign
                if (v > 0) s.put_char('+');
                put_int(s, v * 10);
                s.put("mV");
            } else {
                rowtext::put_volts(s, v * 10, true);
            }
            return;
        case sc::Unit::Count: put_int(s, v); return;
    }
}

// The margin past the nearest limit, signed (positive = outside), in the value's unit; a programmable pass: how many of its steps failed.
inline void put_row_tail(const specsec::Row& r, StrBufBase& s) {
    if (!row_known(r)) return;
    if (r.flags & specsec::kRowProg) {
        const std::int32_t n = r.margin < 0 ? 0 : r.margin;
        if (n > 99) s.put(">99");
        else if (n) s.put_u32(static_cast<std::uint32_t>(n)).put(" bad");
        else s.put((r.flags & specsec::kRowFail) ? "bad" : "ok");
        return;
    }
    if (r.value == specsec::kUnseen || r.margin == specsec::kUnseen) return;
    const std::int32_t m = r.margin;
    switch (sc::kDefs[r.check].unit) {
        case sc::Unit::Us: rowtext::put_time(s, m, true); return;
        case sc::Unit::Ms: rowtext::put_time(s, m * 10, true); return;
        case sc::Unit::Mv: rowtext::put_volts(s, m * 10, true); return;
        case sc::Unit::Count: if (m > 0) s.put_char('+'); put_int(s, m); return;
    }
}
#endif  // K2_SPECROWS

}  // namespace k2::spectext
