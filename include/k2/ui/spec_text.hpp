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
#include "k2/chargertest/spec_tool.hpp"
#include "k2/pdspec/plan.hpp"
#include "k2/pdspec/prog_shape.hpp"
#include "k2/pdspec/result.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui_widgets.hpp"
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
    "EAV ovs", "EAV tr",  "EAV trk", "PPS stb", "AVS stb", "EAV stb", "PPS gn",  "AVS gn",  "EAV gn",  "PPS stp", "AVS stp",
    "EAV stp", "PPS rng", "AVS rng", "EAV rng", "PPS erl", "AVS erl", "EAV erl", "PPS tgl", "AVS tgl", "EAV tgl", "PPS rep",
    "AVS rep", "EAV rep", "Entry",   "Handoff", "PPS r25", "3A cbl",
};
// k2-plain-end
static_assert(std::size(kCheckShort) == sc::kChecks, "one grid label per check");
static_assert(all_fit(kCheckShort, kLabelAdv, kit::kResultLabelW - 8), "a check label is wider than the label strip");

inline constexpr const char* label(sc::Check c) { return kCheckShort[static_cast<std::size_t>(c)]; }

// ---- the K2's Results groups (display only: the record and the web keep specsec::kToolOrder and kCheckShort) ----------------------
// A heading per group (kit overline), the label without the group's prefix (font 12, at most 7 characters).
inline constexpr const char* kViewGroups[] = {"CAPS", "TIMING", "RESET", "PPS", "AVS", "EPR"};   // k2-plain: the overline draws them raw
inline constexpr std::uint8_t kViewGroupSize[] = {5, 11, 8, 19, 14, 16};
static_assert(std::size(kViewGroups) == std::size(kViewGroupSize), "one size per group");
namespace view_detail {
using C = sc::Check;
inline constexpr C kOrder[] = {
    C::PdoOrder, C::PdpFixed, C::PdpPps, C::PdpAvs, C::PdpEpr,
    C::AcceptTime, C::PsRdyTime, C::SrcStart, C::PsRdyEarly, C::PsRdyLow, C::RiseTime, C::FallTime, C::Overshoot, C::Accuracy,
    C::ApdoEntry, C::ApdoHandoff,
    C::HrSafe0V, C::HrRecover, C::HrTurnOn, C::HrCaps, C::DetachSafe0V, C::Reattach, C::SourceReset, C::ReattachCaps,
    C::PpsMonotonic, C::PpsAccuracy, C::PpsSettle, C::PpsKeepAlive, C::PpsBand, C::PpsPsRdy, C::PpsRdySpec, C::PpsOvershoot,
    C::PpsTransient, C::PpsStatus, C::PpsStatusTime, C::PpsTrack, C::PpsStable, C::PpsGain, C::PpsStep, C::PpsRange, C::PpsRdyEarly, C::PpsToggle,
    C::PpsBacklash,
    C::AvsMonotonic, C::AvsAccuracy, C::AvsBand, C::AvsPsRdy, C::AvsOvershoot, C::AvsTransient, C::AvsTrack, C::AvsStable,
    C::AvsGain, C::AvsStep, C::AvsRange, C::AvsRdyEarly, C::AvsToggle, C::AvsBacklash,
    C::EprKeepAlive, C::EAvsMonotonic, C::EAvsAccuracy, C::EAvsBand, C::EAvsPsRdy, C::EAvsOvershoot, C::EAvsTransient, C::EAvsTrack,
    C::EAvsStable, C::EAvsGain, C::EAvsStep, C::EAvsRange, C::EAvsRdyEarly, C::EAvsToggle, C::EAvsBacklash,
    C::CableLimit,
};
}  // namespace view_detail
inline constexpr std::size_t kViewRows = std::size(view_detail::kOrder);
static_assert(kViewRows == sc::kChecks, "every check has a row");
// k2-plain-begin: char array table, by sc::Check
inline constexpr char kCheckGrid[][8] = {
    "Accept",  "PS_RDY",  "VBUS on", "Early",   "Low",     "Rise",    "Fall",    "Oversh",  "Level",   "Mono",    "Level",
    "Settle",  "Timeout", "Timeout", "To 0V",   "Off",     "Turn-on", "Caps",    "Detach",  "Re-att",  "Src rst", "Band",
    "PS_RDY",  "Oversh",  "Trans",   "Status",  "Stat t",  "Mono",    "Level",   "Band",    "PS_RDY",  "Oversh",  "Trans",
    "Re-caps", "Track",   "Track",   "Order",   "PD",      "AVS",     "PPS",     "EPR",     "AVS mon", "AVS lvl", "AVS bnd", "AVS rdy",
    "AVS ovs", "AVS tr",  "AVS trk", "Stable",  "Stable",  "AVS stb", "Gain",    "Gain",    "AVS gn",  "Step",    "Step",
    "AVS stp", "Range",   "Range",   "AVS rng", "Early",   "Early",   "AVS erl", "Toggle",  "Toggle",  "AVS tgl", "Repeat",
    "Repeat",  "AVS rep", "Entry",   "Handoff", "Rdy25ms", "3A cbl",
};
// k2-plain-end
static_assert(std::size(kCheckGrid) == sc::kChecks, "one grid label per check");
static_assert(all_fit(kCheckGrid, kLabelAdv, kit::kResultLabelW - 8), "a check label is wider than the label strip");
static_assert(all_fit(kViewGroups, kLabelAdv, 208 / 2), "a group heading is too wide");
// Row v of the Results page: its check, its index in kToolOrder (where the cells live), its group and whether it opens the group.
constexpr sc::Check view_check(std::size_t v) { return view_detail::kOrder[v]; }
constexpr std::size_t view_group(std::size_t v) {
    std::size_t end = 0;
    for (std::size_t g = 0; g < std::size(kViewGroupSize); ++g)
        if (v < (end += kViewGroupSize[g])) return g;
    return std::size(kViewGroupSize);
}
constexpr bool view_first(std::size_t v) { return v == 0 || view_group(v - 1) != view_group(v); }
inline constexpr auto kViewTool = [] {
    std::array<std::uint8_t, sc::kChecks> a{};
    for (std::size_t v = 0; v < kViewRows; ++v) a[v] = static_cast<std::uint8_t>(specsec::tool_index(view_detail::kOrder[v]));
    return a;
}();
static_assert([] {
    std::size_t n = 0;
    for (const std::uint8_t g : kViewGroupSize) n += g;
    bool seen[sc::kChecks] = {};
    for (const std::uint8_t t : kViewTool) {
        if (t >= sc::kChecks || seen[t]) return false;
        seen[t] = true;
    }
    return n == kViewRows;
}(), "the Results rows list every check once, and the groups cover them");
constexpr int view_tool(int v) { return kViewTool[static_cast<std::size_t>(v)]; }

// The grid pairs a group's checks two to a row (kit pair rows), left to right; the Results page's Claim takes the first place of CAPS.
// An item is what the cursor steps over: with `claim` 0 is the Claim and i the view row i - 1, else the view row itself.
constexpr int group_rows(std::size_t g) { return (kViewGroupSize[g] + 1) / 2; }
static_assert((kViewGroupSize[0] & 1) == 1, "the Claim fills the odd place of CAPS: as many rows with it as without");
inline constexpr int kPairRows = [] {
    int n = 0;
    for (std::size_t g = 0; g < std::size(kViewGroupSize); ++g) n += group_rows(g);
    return n;
}();
struct PairPos { int row; int half; };
constexpr PairPos pair_pos(int item, bool claim) {
    int row = 0;
    for (std::size_t g = 0; g < std::size(kViewGroupSize); ++g) {
        const int n = kViewGroupSize[g] + (g == 0 && claim ? 1 : 0);
        if (item < n) return {row + item / 2, item & 1};
        item -= n;
        row += group_rows(g);
    }
    return {kPairRows - 1, 0};
}
// The item at a row's half (-1: none), and the row's group.
constexpr int pair_item(int row, int half, bool claim, std::size_t* group = nullptr) {
    int first = 0;
    for (std::size_t g = 0; g < std::size(kViewGroupSize); ++g) {
        const int n = kViewGroupSize[g] + (g == 0 && claim ? 1 : 0);
        if (row < group_rows(g)) {
            if (group) *group = g;
            const int p = row * 2 + half;
            return p < n ? first + p : -1;
        }
        row -= group_rows(g);
        first += n;
    }
    return -1;
}
static_assert([] {
    for (const bool claim : {false, true})
        for (int i = 0; i < static_cast<int>(kViewRows) + claim; ++i) {
            const PairPos p = pair_pos(i, claim);
            if (pair_item(p.row, p.half, claim) != i) return false;
        }
    return true;
}(), "pair_pos and pair_item agree");

inline void put_int(StrBufBase& s, std::int32_t v) {
    if (v < 0) s.put_char('-');
    s.put_u32(v < 0 ? 0u - static_cast<std::uint32_t>(v) : static_cast<std::uint32_t>(v));   // INT32_MIN included
}

// One measured value in its unit: us as ms with one decimal, ms whole, mV as volts with two decimals, a count bare.
inline void put_value(StrBufBase& s, sc::Unit u, std::int32_t v) {
    if (v >= static_cast<std::int32_t>(sc::kNever)) { s.fmt<"not seen">(); return; }
    switch (u) {
        case sc::Unit::Us: s.fmt<"%1ms">(v); return;
        case sc::Unit::Ms: put_int(s, v); s.fmt<"ms">(); return;
        case sc::Unit::Mv: s.fmt<"%2V">(v); return;
        case sc::Unit::Count: put_int(s, v); return;
        case sc::Unit::Pct: s.fmt<"%2%%">(v * 10); return;   // hundredths of a percent
        case sc::Unit::Mv1: s.fmt<"%3V">(v); return;          // a step's move: whole mV
    }
}

// The limit a check was judged against, from its bounds in the check's unit.
inline void put_limit(StrBufBase& s, const sc::CheckDef& d, std::int32_t lo, std::int32_t hi) {
    switch (d.kind) {
        case sc::Kind::Max: s.fmt<"max ">(); put_value(s, d.unit, hi); return;
        case sc::Kind::Min: s.fmt<"min ">(); put_value(s, d.unit, lo); return;
        case sc::Kind::Range:
            // One open side (an overshoot): only the bound that applies.
            if (lo <= -sc::kOpenLimit) { s.fmt<"max ">(); put_value(s, d.unit, hi); return; }
            if (hi >= sc::kOpenLimit) { s.fmt<"min ">(); put_value(s, d.unit, lo); return; }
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
static_assert(fits_px_p(kSmallAdvPx, K2_P("note, R3.0-3.1"), 208 - kit::kKvValueX - 4), "the caps note text is wider than the Detail value box");
static_assert(fits_px_p(kSmallAdvPx, K2_P("PDP 100W, no SCE"), 208 - kit::kKvValueX - 4), "the caps limit text is wider than the Detail value box");
// The finding in words: the PDO order's name, or a caps rule's words with b in place of '#' ("15-20V want 5A"), "fits PDP" when none.
// lo: the cell's lo (sc::caps_named_bit: which bit the cell names and b belongs to).
inline void put_word(StrBufBase& s, int check, std::int32_t value, std::uint8_t b, std::int32_t lo = 0) {
    if (!is_caps(check)) { s.put(sc::order_name(value)); return; }
    const sc::CapsWord* w = sc::caps_word(static_cast<sc::Check>(check), value, lo);
    if (!w) { s.put(sc::kCapsPass); return; }
    strpack::for_chars(w->text, [&](char ch) {
        if (ch != '#') { s.put_char(ch); return; }
        if (w->unit == 'A') {   // 50 mA steps: "3A", "3.25A", "2.2A"
            s.put_u32(b / 20u);
            if (const unsigned f = (b % 20u) * 5u) { s.fmt<".%c">(char('0' + f / 10u)); if (f % 10u) s.put_char(char('0' + f % 10u)); }
        } else {
            s.put_u32(b);
        }
        s.put_char(w->unit);
    });
}

// A word check's note: the soft bits alone name their finding; else "note, R3.x rule", the revision the named finding fails from (the
// caps word's rev; the PDO order's AVS after PPS is R3.2).
inline void put_note(StrBufBase& s, int check, std::int32_t value, std::uint8_t b, std::int32_t lo = 0) {
    const sc::Check c = static_cast<sc::Check>(check);
    if (is_caps(check) && (value & sc::kCapsNoSce)) { s.fmt<"no SCE">(); return; }   // the PDOs' PDP is a bound: every finding a note
    const sc::CapsWord* w = is_caps(check) ? sc::caps_word(c, value, lo) : nullptr;
    const unsigned rev = w && w->rev ? w->rev : is_caps(check) ? 0x32u : sc::order_rev(value);
    if (is_caps(check) && !(value & ~sc::caps_soft(c))) {   // the soft bits alone: the finding; an out of spec offer names its revision
        put_word(s, check, value, b, lo);
        if (w && w->note) s.fmt<" (R%r)">(rev);
        return;
    }
    s.fmt<"note, R%r">(rev);
    if (w && w->until) { s.fmt<"-%r">(w->until); return; }   // a rule a later revision replaced
    s.fmt<" rule">();
}

// The pass-shape checks whose cell carries more than its value (result.hpp kDefs): the gain's offset in b, the range's ends.
constexpr bool gain_check(int k) {
    return k == static_cast<int>(sc::Check::PpsGain) || k == static_cast<int>(sc::Check::AvsGain) || k == static_cast<int>(sc::Check::EAvsGain);
}
constexpr bool range_check(int k) {
    return k == static_cast<int>(sc::Check::PpsRange) || k == static_cast<int>(sc::Check::AvsRange) || k == static_cast<int>(sc::Check::EAvsRange);
}
// Volts to one decimal ("20.9V"); a level kept at 10 mV.
inline void put_v1(StrBufBase& s, std::int32_t mv) { s.fmt<"%1V">(mv); }
// A gain cell's finding: "+1.50%, off -0.05V", with ", units bug" for an AVS line near 0.80 or 1.25 (prog_shape.hpp units_bug).
inline void put_gain(StrBufBase& s, int k, const specsec::Cell& c) {
    const std::int32_t e4 = specsec::dequantize(sc::Unit::Pct, c.value), off = sc::offset_of_byte(c.b);
    if (e4 > 0) s.put_char('+');
    put_value(s, sc::Unit::Pct, e4);
    s.fmt<", off ">();
    if (off > 0) s.put_char('+');
    put_value(s, sc::Unit::Mv, off);
    if (k != static_cast<int>(sc::Check::PpsGain) && sc::units_bug(e4)) s.fmt<", units bug">();
}
// A range cell's finding: "adv 5.0-21.0V, eff 5.0-20.9V" (the advertised top is the limit plus the pass's step, its bottom in hi, the
// effective bottom in b). A window cut at the K2's ceiling (a bit 6) reads "K2 max 36.0V, eff 15.0-35.0V": the 30-cell toast has no
// room for both the advertised bottom and the mark (the web keeps both: "adv 15.0-36.0 V, eff 15.0-35.0 V, K2 max").
inline void put_range(StrBufBase& s, int k, const specsec::Cell& c) {
    const sc::ProgKind kind = k == static_cast<int>(sc::Check::PpsRange) ? sc::ProgKind::Pps : sc::ProgKind::Avs;
    const std::int32_t lim = specsec::dequantize(sc::Unit::Mv, c.lo), step = sc::step_mv(kind, static_cast<std::uint8_t>((c.a >> 4) & 3u));
    if (c.a & sc::kRangeK2Max) {
        s.fmt<"K2 max ">();
    } else {
        s.fmt<"adv %1-">(specsec::dequantize(sc::Unit::Mv, c.hi));
    }
    put_v1(s, lim + step);
    s.fmt<", eff %1-">(std::int32_t(c.b) * 100);
    put_v1(s, specsec::dequantize(sc::Unit::Mv, c.value));
}

// source_reset's finding: how often the source dropped the link, how, the level (a / b, result.hpp kLossPos) and whether what was
// left there was not run: "3x cut 3.3V, rest not run", "1x reset 15.0V".
inline void put_loss(StrBufBase& s, const specsec::Cell& c) {
    const std::int32_t n = specsec::dequantize(sc::Unit::Count, c.value);
    s.fmt<"%ux%s">(static_cast<std::uint32_t>(n < 99 ? n : 99), c.a & sc::kLossCut ? K2_R(" cut ") : K2_R(" reset "));
    put_v1(s, sc::loss_mv(c.a, c.b));
    if (c.a & sc::kLossEnded) s.fmt<", rest not run">();
}

// The cable limit's finding: "PDO 4: 5A over 3A cable", "EPR entered on 3A cable"; a pass "EPR refused, reason 1", "Offers within 3A".
constexpr bool limit_check(int k) { return k == static_cast<int>(sc::Check::CableLimit); }
inline void put_limit_word(StrBufBase& s, std::int32_t value, std::uint8_t a, std::uint8_t b) {
    if (value & sc::kLimEpr) { s.fmt<"EPR entered on 3A cable">(); return; }
    if (value & sc::kLimOffer) { s.fmt<"PDO %u: %2A over 3A cable">(a, std::int32_t(b) * 50); return; }
    if (b == 0) { s.fmt<"Offers within 3A">(); return; }
    s.fmt<"EPR refused, ">();
    if (b == sc::kLimNoReply) s.fmt<"no reply">();
    else s.fmt<"reason %u">(b);
}

// Where the worst measurement happened (the aggregate's a / b, result.hpp "where"). false = no object ("the source").
inline bool put_where(int k, std::uint8_t a, std::uint8_t b, StrBufBase& s) {
    if (is_order(k)) {   // a = the PDO; the order's b = the source's Revision (major << 4 | minor, 0 = no answer), a caps rule's the want
        if (!a) { s.fmt<"the source">(); return false; }
        s.fmt<"PDO %u">(a);
        if (b && !is_caps(k)) s.fmt<", rev %r">(b);
        return true;
    }
    if (k == static_cast<int>(sc::Check::SourceReset) || limit_check(k)) { s.fmt<"the source">(); return false; }   // its level: put_loss
    const bool fixed_walk = k < static_cast<int>(sc::Check::PpsMonotonic);
    if (gain_check(k) || range_check(k)) {   // a whole pass: its APDO and step class (b is the offset / the effective bottom)
        s.fmt<"APDO %u c%u">(a & 0x0Fu, (a >> 4) & 3u);
        return true;
    }
    if (fixed_walk && b < 16) {
        s.fmt<"PDO %u to %u">(a, b);
    } else if (fixed_walk || k < static_cast<int>(sc::Check::PpsKeepAlive) ||
               (k >= static_cast<int>(sc::Check::PpsBand) && k <= static_cast<int>(sc::Check::AvsTransient)) ||
               k >= static_cast<int>(sc::Check::PpsTrack)) {
        // A programmable move: APDO, step class, direction and the level asked for ("APDO 5 c2 dn 10.9V").
        s.fmt<"APDO %u c%u%s">(a & 0x0Fu, (a >> 4) & 7u, a & 0x80u ? K2_R(" dn ") : K2_R(" up "));
        s.fmt<"%u.%uV">(b / 10u, b % 10u);
    } else if (a) {
        s.fmt<"PDO %u">(a);
    } else {
        s.fmt<"the source">();
        return false;
    }
    return true;
}

// One measured value for a half-row cell: at most 6 characters for what a charger does (a whole ms from 100 ms on), 8 at worst.
inline void put_short(StrBufBase& s, sc::Unit u, std::int32_t v) {
    if (v >= static_cast<std::int32_t>(sc::kNever)) { s.fmt<"never">(); return; }
    if (u == sc::Unit::Us && (v >= 99950 || v <= -99950)) { put_int(s, (v + (v < 0 ? -500 : 500)) / 1000); s.fmt<"ms">(); return; }
    put_value(s, u, v);
}

// The grid cell of one check (a half-row VerdictCell). `text` holds the number; `shown` is what the cell prints.
//   skip: the dash the counter strip counts skips with. pending: empty. pass / fail / unverified (an inferred limit, a note): the worst value.
//   A word check: "ok", "fail" or "note". The reason, the limit, the fail count and the words are the OK toast's.
// `fails`: the true count of a tool cell (the Cell's own saturates at 255); kCellFails = the cell's own.
inline constexpr unsigned kCellFails = ~0u;
inline kit::Verdict cell_view(int check, const specsec::Cell& c, StrBufBase& text, std::string_view& shown, unsigned fails = kCellFails) {
    const unsigned nf = fails == kCellFails ? c.fails : fails;
    const sc::Unit u = sc::kDefs[static_cast<std::size_t>(check)].unit;
    text.clear();
    shown = {};
    const sc::Verdict v = c.verdict();
    if (v == sc::Verdict::Skip) return kit::Verdict::Skip;
    if (v == sc::Verdict::Pending) return kit::Verdict::Pending;
    if (is_order(check) || limit_check(check)) {
        shown = v == sc::Verdict::Pass ? "ok" : v == sc::Verdict::Fail ? "fail" : "note";
        return v == sc::Verdict::Pass ? kit::Verdict::Pass : v == sc::Verdict::Fail ? kit::Verdict::Fail : kit::Verdict::Noted;
    }
    put_short(text, u, specsec::dequantize(u, c.value));
    shown = text.view();
    return v == sc::Verdict::Unverified ? kit::Verdict::Noted : nf ? kit::Verdict::Fail : kit::Verdict::Pass;
}

// What OK on a check toasts (at most kToastCells): the worst value and its limit ("18.2ms, max 15.0ms", "20.85V, wants
// 19.00-21.00V"), a word check's finding, "Skipped: <reason>", "Unverified. K2's own limit", "Marginal 278.0ms, max 277.0ms".
// Returns the toast's tone.
inline FooterTone check_toast(int check, const specsec::Cell& c, StrBufBase& s, unsigned fails = kCellFails) {
    const unsigned nf = fails == kCellFails ? c.fails : fails;
    const sc::CheckDef& d = sc::kDefs[static_cast<std::size_t>(check)];
    const sc::Verdict v = c.verdict();
    s.clear();
    if (v == sc::Verdict::Skip) { s.fmt<"Skipped: %s">(sc::skip_name(c.skip())); return FooterTone::Info; }
    if (v == sc::Verdict::Pending) { s.fmt<"Not reached">(); return FooterTone::Info; }
    if (is_order(check) && c.measured()) {
        if (v == sc::Verdict::Unverified) put_note(s, check, c.value, c.b, c.lo);
        else put_word(s, check, c.value, c.b, c.lo);
        return v == sc::Verdict::Fail ? FooterTone::Error : v == sc::Verdict::Pass ? FooterTone::Ok : FooterTone::Info;
    }
    if (limit_check(check) && c.detailed()) {
        put_limit_word(s, c.value, c.a, c.b);
        return v == sc::Verdict::Fail ? FooterTone::Error : FooterTone::Ok;
    }
    if (check == static_cast<int>(sc::Check::SourceReset) && c.detailed() && c.a) {
        put_loss(s, c);
        return FooterTone::Error;
    }
    const bool marg = v == sc::Verdict::Unverified && sc::marginal_check(static_cast<sc::Check>(check));
    if (marg) s.fmt<"Marginal ">();
    else if (v == sc::Verdict::Unverified) { s.fmt<"Unverified. K2's own limit">(); return FooterTone::Info; }
    const bool shape = c.detailed() && (gain_check(check) || range_check(check));
    if (shape && gain_check(check)) put_gain(s, check, c);
    else if (shape) put_range(s, check, c);
    else put_value(s, d.unit, specsec::dequantize(d.unit, c.value));
    const std::size_t bare = s.size();
    auto clip = [&](std::size_t to) { if (s.size() > static_cast<std::size_t>(kToastCells)) s.truncate(to); };
    if (c.detailed() && !shape) {
        const std::int32_t lo = specsec::dequantize_limit(d.unit, c.lo, false), hi = specsec::dequantize_limit(d.unit, c.hi, true);
        s.fmt<", ">();
        if (d.kind == sc::Kind::Range && lo > -sc::kOpenLimit && hi < sc::kOpenLimit) s.fmt<"wants ">();
        put_limit(s, d, lo, hi);
        clip(bare);
    }
    if (nf > 1) {   // a repeat fail: its count when it fits
        const std::size_t at = s.size();
        s.fmt<", %u%s">(nf, marg ? K2_R(" over") : K2_R(" fails"));
        if (s.size() > static_cast<std::size_t>(kToastCells)) {
            s.truncate(at);
            if (at > bare && !marg) {   // the limit and the count: the cell already reads the value
                s.clear();
                put_limit(s, d, c);
                s.fmt<", %u fails">(nf);
            }
        }
    }
    return marg ? FooterTone::Info : nf ? FooterTone::Error : FooterTone::Ok;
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
        g.set<"%s: ">(label(c));
        if (part != 1) put_value(g, u, specsec::dequantize(u, cell.value));
        if (part == 2) g.fmt<", ">();
        if (part >= 1) g.fmt<"%u%s">(cell.fails,
            sc::def(c).inferred || cell.verdict() == sc::Verdict::Unverified ? K2_R(" over") : K2_R(" fail"));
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
    if (!c.measured()) { s.fmt<"not judged">(); return; }
    if (!c.detailed()) { s.fmt<"-">(); return; }
    StrBuf<48> g;
    for (int part = 2; part >= 0; --part) {
        g.clear();
        put_limit(g, sc::kDefs[static_cast<std::size_t>(check)], c);
        if (part) g.fmt<", %u">(c.n);
        if (part == 2) g.fmt<" measured">();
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
    if (a < 100u) s.fmt<"%1ms">(static_cast<std::int32_t>(a * 100u));
    else if (a < 9950u) s.fmt<"%ums">((a + 5u) / 10u);
    else s.fmt<"%1s">(static_cast<std::int32_t>((a + 500u) / 1000u * 100u));
}

// Millivolts as volts, 'V' included, 6 cells at most.
inline void put_volts(StrBufBase& s, std::int32_t mv, bool plus) {
    StrBuf<16> t;
    fit_fixed(t, mv, 2, kNumCells - 1, plus);
    s.fmt<"%sV">(t.c_str());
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
        s.fmt<"V ">();
        const std::uint8_t cls = specsec::row_class(r);
        if (cls >= sc::kSlam) {
            s.fmt<"slam">();
        } else {
            const bool avs = row_known(r) && sc::avs_check(static_cast<sc::Check>(r.check));
            const std::int32_t mv = sc::step_mv(avs ? sc::ProgKind::Avs : sc::ProgKind::Pps, cls);
            if (mv >= 1000) s.fmt<"%uV">(static_cast<std::uint32_t>(mv / 1000));
            else s.fmt<"%umV">(static_cast<std::uint32_t>(mv));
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

// A percentage (0.01 % units) in 6 cells: -9.99%, -99.9%, -327%.
inline void put_row_pct(StrBufBase& s, std::int32_t v, bool sign) {
    if (sign && v > 0) s.put_char('+');
    const std::int32_t a = v < 0 ? -v : v;
    if (a < 1000) s.put_fixed(v * 10, 2);
    else if (a < 10000) s.put_fixed(v * 10, 1);
    else put_int(s, v / 100);
    s.put_char('%');
}

// The value in the check's unit: 9.21V, 4.5ms, 169ms, 1.5s; signed millivolts for a programmable pass's error; `never` for no event.
inline void put_row_value(const specsec::Row& r, StrBufBase& s) {
    if (!row_known(r)) return;
    if (r.value == specsec::kUnseen) { s.fmt<"never">(); return; }
    const std::int32_t v = r.value;
    switch (sc::kDefs[r.check].unit) {
        case sc::Unit::Us: rowtext::put_time(s, v, false); return;
        case sc::Unit::Ms: rowtext::put_time(s, v * 10, false); return;
        case sc::Unit::Mv:
            if (!(r.flags & specsec::kRowProg)) { rowtext::put_volts(s, v * 10, false); return; }
            if (v > -100 && v < 100) {   // under a volt: whole millivolts with their sign
                if (v > 0) s.put_char('+');
                put_int(s, v * 10);
                s.fmt<"mV">();
            } else {
                rowtext::put_volts(s, v * 10, true);
            }
            return;
        case sc::Unit::Count: put_int(s, v); return;
        case sc::Unit::Pct: put_row_pct(s, v, false); return;
        case sc::Unit::Mv1:
            if (v > -1000 && v < 1000) { if (v > 0) s.put_char('+'); put_int(s, v); s.fmt<"mV">(); }
            else rowtext::put_volts(s, v, true);
            return;
    }
}

// The margin past the nearest limit, signed (positive = outside), in the value's unit; a programmable pass: how many of its steps failed.
inline void put_row_tail(const specsec::Row& r, StrBufBase& s) {
    if (!row_known(r)) return;
    if (r.flags & specsec::kRowProg) {
        const std::int32_t n = r.margin < 0 ? 0 : r.margin;
        if (n > 99) s.fmt<">99">();
        else if (n) s.fmt<"%u bad">(static_cast<std::uint32_t>(n));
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
        case sc::Unit::Pct: put_row_pct(s, m, true); return;
        case sc::Unit::Mv1: rowtext::put_volts(s, m, true); return;
    }
}
#endif  // K2_SPECROWS

}  // namespace k2::spectext
