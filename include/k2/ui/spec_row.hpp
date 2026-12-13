// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// One check of a PD Spec tool result as a ResultGrid row: the tool's Results page and the charger card's PD SPEC section draw the same row.
#pragma once

#include <cstddef>
#include <string_view>

#include "k2/chargertest/spec_tool.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/spec_text.hpp"

namespace k2::spectext {

// Results row v (kViewOrder; cell is the one of kToolOrder[view_tool(v)]): its label within the group and one cell with the worst value
// (an inferred limit is a note, not a pass or a fail; a skip a struck "skip", its reason in the OK toast). The group's first row opens
// with its heading (a pinned grid shows the top row's). text holds the value's characters until the grid has drawn the row.
// fails: the cell's true fail count when the caller has it (the card's section, the live engine); the Cell's own saturates at 255.
[[gnu::noinline]] inline void tool_row(int v, const specsec::Cell &cell, bool focus, StrBufBase &text, kit::ResultRowSpec &out, unsigned fails = kCellFails) {
    const auto gv = static_cast<std::size_t>(v);
    out.n = 1;
    out.focus = focus;
    out.section = view_first(gv);
    out.heading = kViewGroups[view_group(gv)];
    const sc::Check c = view_check(gv);
    out.label = kCheckGrid[static_cast<std::size_t>(c)];
    std::string_view shown;
    kit::Verdict k = cell_view(static_cast<int>(c), cell, text, shown, fails);
    if (cell.verdict() == sc::Verdict::Unverified) k = kit::Verdict::Noted;
    if (k == kit::Verdict::Skip) shown = "skip";
    out.cells[0] = {k, shown, {}};
}

// ---- the revision claim (docs/features/PD_SPEC_RULES.md "The claim"): the Results line over the grid and the Claim row first in CAPS ----------
inline constexpr const char* kClaimFrom[] = {"", K2_P(" (header)"), K2_P(" (Revision)"), K2_P(" (EPR)")};   // by sc::ClaimFrom
inline void put_rev(StrBufBase& s, std::uint8_t code) { s.put_char('R').put_u32(code >> 4u).put_char('.').put_u32(code & 15u); }
// "Claims R3.2 (Revision): meets", "Claims R3.0 (header): 2 missed", "No claim. Caps not judged" (no caps heard, or the caps rules not
// selected; font 12, x4 on the 208 px body).
inline void claim_line(StrBufBase& s, const specsec::ClaimSum& c) {
    if (!c.claim.code) { s.put(K2_P("No claim. Caps not judged")); return; }
    s.put(K2_P("Claims "));
    put_rev(s, c.claim.code);
    s.put(kClaimFrom[static_cast<std::size_t>(c.claim.from)]).put(": ");
    if (c.missed) s.put_u32(c.missed).put(K2_P(" missed"));
    else s.put(K2_P("meets"));
}
static_assert(fits_px_p(kLabelAdv, K2_P("Claims R3.3 (Revision): 99 missed"), 208 - 6), "the claim line is wider than the body");
// The Claim row: the claimed revision in a verdict cell (pass: meets, fail: a rule missed, none: no claim).
[[gnu::noinline]] inline void claim_row(const specsec::ClaimSum& c, bool focus, StrBufBase& text, kit::ResultRowSpec& out) {
    out.n = 1;
    out.focus = focus;
    out.section = true;
    out.heading = kViewGroups[0];
    out.label = K2_P("Claim");
    text.clear();
    if (c.claim.code) put_rev(text, c.claim.code);
    else text.put(K2_P("none"));
    const kit::Verdict k = !c.claim.code ? kit::Verdict::None : c.missed ? kit::Verdict::Fail : kit::Verdict::Pass;
    out.cells[0] = {k, text.view(), {}};
}
// OK on the Claim row: the first rule missed ("PD rule: needs 3A, +1 more"; a value the cell does not keep reads "?"), else that it meets
// the claim, or why the PDP rules were not judged. cells: the Caps cells (kToolOrder's first kToolCaps).
inline FooterTone claim_toast(const specsec::ClaimSum& c, const specsec::Cell* cells, StrBufBase& s) {
    s.clear();
    if (!c.claim.code) return check_toast(static_cast<int>(sc::Check::PdoOrder), cells[0], s);   // why the order was not judged
    if (!c.missed) {
        if (!c.caps_judged && c.caps_skip != sc::Skip::None) { s.put(K2_P("PDP rules skipped: ")).put(sc::skip_name(c.caps_skip)); return FooterTone::Info; }
        s.put(K2_P("Meets every "));
        put_rev(s, c.claim.code);
        s.put(K2_P(" rule"));
        return FooterTone::Ok;
    }
    const sc::Check k = specsec::kToolOrder[c.first];
    const specsec::Cell& cell = cells[c.first];
    s.put(kCheckGrid[static_cast<std::size_t>(k)]).put(K2_P(" rule: "));   // the grid's label (kCheckShort is not linked on the K2)
    const sc::CapsWord* w = sc::caps_check(k) ? sc::caps_word(k, c.first_bit) : nullptr;
    if (!w || c.first_bit == sc::caps_named_bit(k, cell.value, cell.lo)) put_word(s, static_cast<int>(k), c.first_bit, cell.b);   // b is the named bit's
    else strpack::for_chars(w->text, [&](char ch) { if (ch == '#') s.put_char('?').put_char(w->unit); else s.put_char(ch); });
    if (c.missed > 1) {
        const std::size_t at = s.size();
        s.put(", +").put_u32(c.missed - 1u).put(K2_P(" more"));
        if (s.size() > static_cast<std::size_t>(kToastCells)) s.truncate(at);
    }
    return FooterTone::Error;
}

}  // namespace k2::spectext
