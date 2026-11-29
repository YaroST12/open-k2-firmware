// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_cards.hpp"

#include <algorithm>
#include <cstring>

#include "k2/chargertest/card_tone.hpp"
#include "k2/chargertest/mi_unlock.hpp"
#include "k2/chargertest/report_card_delta.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/chargertest/step_label.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/core/scratch.hpp"
#include "k2/core/strpack.hpp"
#include "k2/ui/spec_row.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/result_tone.hpp"
#include "k2/ui/text.hpp"

namespace k2 {

namespace rc = report_card;
namespace tone = report_card::tone;

namespace {

// 100 mV units: "3.3V", "21V", "20.5V".
inline void put_volts(StrBufBase &s, unsigned dv) { pg::put_dv(s, dv); }

// Milliamps in 50 mA steps: "3A", "1.5A", "4.55A".
inline void put_amps(StrBufBase &s, unsigned ma) { pg::put_exact_unit(s, (ma / 10u) * 10u, 'A'); }

// Hex digits of the fingerprint, 8 wide.
inline void put_fp(StrBufBase &s, uint32_t fp) { s.put_hex(fp, 8); }

constexpr unsigned kHandshakeDv = 55;   // a group whose highest passing voltage is 5 V got a handshake, not a charge level

// The open card: a 36 px head, then the verdict grid from kDY (cards_grid) down to the footer.
constexpr int16_t kDY = 60;
constexpr int kPdWhyPx = 120;                   // the PD fixed row's cause: x84 .. the right margin

struct Sel { bool range; unsigned idx; };       // range: index into Card::range, else the ct::Group number

Sel sel_at(const rc::Card &c, int row) {
    if (row <= 0) return {false, 0};
    if (row <= int(c.n_ranges)) return {true, unsigned(row - 1)};
    int k = row - 1 - int(c.n_ranges);
    for (unsigned g = 1; g < rc::kGroups; g++) {
        if (c.group[g].verdict == rc::GV::None || rc::folded(c, g)) continue;
        if (k-- == 0) return {false, g};
    }
    return {false, 0};
}

// Every verdict marker of a card is the Results grid's tone (report_card::tone, result_layout::roll_up): green all passed, amber
// some or capped, red none passed, grey nothing offered or nothing ran.
struct ToneMeta { kit::Verdict verdict; uint16_t color; };
constexpr ToneMeta kToneMeta[8] = {
    {kit::Verdict::Pass,    kOk},       // Pass = 0
    {kit::Verdict::Fail,    kError},    // Fail = 1
    {kit::Verdict::Partial, kCaution},  // Partial = 2
    {kit::Verdict::None,    kDim},      // Pending = 3
    {kit::Verdict::None,    kDim},      // Dim = 4
    {kit::Verdict::None,    kDim},      // Caution = 5
    {kit::Verdict::Skip,    kDim},      // Skip = 6
    {kit::Verdict::Noted,   kText},     // Noted = 7
};
const ToneMeta &tone_meta(tone::Tone t) {
    const unsigned i = static_cast<unsigned>(t);
    return kToneMeta[i < 8 ? i : 4];
}
kit::Verdict to_kit(tone::Tone t) { return tone_meta(t).verdict; }
uint16_t tone_color(tone::Tone t) { return tone_meta(t).color; }
// Every firmware string this screen draws goes through these two (the one place that calls gfx_text; tests/test_ui_no_truncation
// scans this file for any other). `max_px` is the box the text must fit: x to the next thing on the row. On the host a text that
// does not fit is a gate failure (K2_TRUNC_LOG); on the device fit_text is the last-resort cut. Names the user typed use
// fit_data / fit_text_mid in paint_head only.
[[gnu::noinline]] void put_line(const Surface &c, const Font &f, int16_t x, int16_t y, int max_px, std::string_view s, uint16_t fg, uint16_t bg K2_TRUNC_DECL) {
    char buf[kFitBuf];
    const int lim = std::min<int>(max_px, std::max<int>(0, c.w - x));
    const Font &uf = (&f == &kSmall && text_width(kSmall, s) > lim && text_width(kLabelFont, s) <= lim) ? kLabelFont : f;
    gfx_text(c, uf, x, y, fit_text(uf, s, lim, buf K2_TRUNC_ARG), fg, bg);
}
// Text with check / cross marks (draw_marked_text): the width is the marked width, a longer text is reported and not drawn past the box.
[[gnu::noinline]] void put_marked(const Surface &c, const Font &f, int16_t x, int16_t y, int max_px, std::string_view s, uint16_t fg, uint16_t bg K2_TRUNC_DECL) {
    if (marked_width(f, s) > max_px) K2_TRUNC_NOTE(trunc::Kind::Cut, s, max_px);
    draw_marked_text(c, f, x, y, s, fg, bg);
}
// The Verdict word of a sheet: the tone of the card's rows. Grey is "Skipped" for a unit that was skipped, "No reply" for a
// protocol that never answered, "Not run" for a range with no step measured; a Light card's Noted rows are "Detected" (a group
// that answered at 5 V) and "Advertised" (a range it only listed). `listed`: a green row of a Light card that only lists what the
// PD source advertises (its PD group, a range with nothing measured): "Advertised", not "Pass".
const char *verdict_word(tone::Tone t, bool skipped, bool range, bool listed = false) {
    switch (t) {
    case tone::Tone::Pass: return listed ? K2_P("Advertised") : "Pass";
    case tone::Tone::Partial: return K2_P("Partial");
    case tone::Tone::Fail: return "Fail";
    case tone::Tone::Noted: return range ? K2_P("Advertised") : K2_P("Detected");   // a Light card: listed or answered at 5 V, not measured
    default: return skipped ? K2_P("Skipped") : range ? K2_P("Not run") : K2_P("No reply");
    }
}

}  // namespace

// ---- text ---------------------------------------------------------------------------------------

void cards_lists_text(std::span<const uint16_t> w, StrBuf<32> &out) {
    out.clear();
    if (w.size() < 2) return;
    uint16_t s[rc::kMaxLists];
    unsigned n = 0;
    for (uint16_t v : w)
        if (n < std::size(s)) s[n++] = v;
    for (unsigned i = 1; i < n; ++i)   // most power first
        for (unsigned j = i; j && s[j] > s[j - 1]; --j) std::swap(s[j], s[j - 1]);
    for (unsigned i = 0; i < n; ++i) {
        if (i) out.put_char(' ');
        out.put_u32(s[i]).put_char('W');
    }
}

void cards_mi_text(const rc::deep::MiSection &m, StrBuf<32> &out) {
    out.clear();
    if (!m.chain) return;
    if (m.chain != mi_unlock::kCodeVerified && m.chain != mi_unlock::kCodeFinished) { out.put(mi_unlock::chain_text(m.chain).view()); return; }
    if (!m.n) { out.put(K2_P("done, no new modes")); return; }
    constexpr int kBoxPx = kMiBoxPx;   // the value's box on the Notes sheet, beside the "Xiaomi" key
    for (int pass = 0; pass < 2; ++pass) {   // the words for a mode not tested, then the dash when they do not fit
        out.clear();
        for (unsigned i = 0; i < m.n; ++i) {
            if (i) out.put_char(' ');
            out.put_u32(rc::deep::mi_watts(m.mode[i])).put_char('W');
            const auto v = static_cast<charger_test::Verdict>(m.mode[i].verdict);
            if (v == charger_test::Verdict::Pass) out.put_char(kMarkCheck);
            else if (v == charger_test::Verdict::Fail) out.put_char(kMarkCross);
            else out.put(pass ? "-" : K2_P(" skip"));
        }
        if (marked_width(kLabelFont, out.view()) <= kBoxPx) return;
    }
    // Still too wide (four tested modes at three-digit watts): the counts, "4 modes: 3✓ 1✗ 1 skip" (zero counts left out).
    unsigned pass = 0, fail = 0;
    for (unsigned i = 0; i < m.n; ++i) {
        const auto v = static_cast<charger_test::Verdict>(m.mode[i].verdict);
        pass += v == charger_test::Verdict::Pass;
        fail += v == charger_test::Verdict::Fail;
    }
    for (int form = 0; form < 2; ++form) {   // "4 modes: ..." then "4: ..." when the words do not fit the 208 px canvas
        out.clear();
        out.put_u32(m.n).put(form ? ":" : K2_P(" modes:"));
        if (pass) out.put_char(' ').put_u32(pass).put_char(kMarkCheck);
        if (fail) out.put_char(' ').put_u32(fail).put_char(kMarkCross);
        if (m.n - pass - fail) out.put_char(' ').put_u32(m.n - pass - fail).put(K2_P(" skip"));
        if (marked_width(kLabelFont, out.view()) <= kBoxPx) return;
    }
}

void cards_title_text(const rc::Card &c, StrBuf<24> &out) {
    if (c.name[0]) { out.put(c.name); return; }
    if (c.id.vid || c.id.pid) { out.put_hex(c.id.vid, 4).put_char(':').put_hex(c.id.pid, 4); return; }
    out.put_char('#');
    put_fp(out, c.id.fp);
}

namespace {

// A card the charger was tested on again with the same result (rc::same_results) says how often and when it last was: the
// fullest of "x3 last boot 9", "x3 b9", "x3" that fits `room` cells. Nothing for a card seen once; nothing is ever cut.
void put_repeat(StrBuf<32> &out, const rc::Card &c, size_t room) {
    if (c.times <= 1) return;
    for (int form = 0; form < 3; ++form) {
        StrBuf<32> t;
        t.put(" x").put_u32(c.times);
        if (form == 0) t.put(K2_P(" last boot ")).put_u32(c.last_boots);
        else if (form == 1) t.put(" b").put_u32(c.last_boots);
        if (t.view().size() <= room) { out.put(t.view()); return; }
    }
}

}  // namespace

void cards_range_text(const rc::Range &r, StrBuf<32> &out) {
    out.put_u32(r.lo_dv / 10);
    if (r.lo_dv % 10) out.put_char('.').put_u32(r.lo_dv % 10);
    out.put_char('-');
    put_volts(out, r.hi_dv);
}

void cards_amps_text(unsigned ma, StrBuf<8> &out) {
    if (ma) put_amps(out, ma);
}

void cards_fold_text(const rc::Card &c, const rc::Range &r, StrBuf<32> &out) {
    const std::size_t i = std::size_t(&r - c.range.data());
    if (i >= c.n_ranges || i >= c.sweep.size() || !c.sweep[i].fold_dv) return;
    // "folds to 19.4V above 19.9V": the level it fell to, the last good setpoint (one 0.1 V step under the first folded one); the
    // device's note (ctsweep::format_fold) reads the same, both at the nearest 0.1 V
    out.put(K2_P("folds to "));
    put_volts(out, c.sweep[i].fold_dv);
    out.put(K2_P(" above "));
    put_volts(out, unsigned(c.sweep[i].fold_from_dv > 1 ? c.sweep[i].fold_from_dv - 1 : 0));
}

void cards_range_status_text(const rc::Card &c, const rc::Range &r, StrBuf<16> &out) {
    if (tone::folded(c, r)) {   // a fold is a caution: the row says what it fell to ("folds to 19.4V"), the sheet the whole note
        out.put(K2_P("folds to "));
        put_volts(out, c.sweep[std::size_t(&r - c.range.data())].fold_dv);
        return;
    }
    if (tone::deviates(c, r)) { out.put(K2_P("off >100mV")); return; }   // a sweep that tracked worse than the pass window: a caution
    if (r.fail_dv) {
        if (r.max_dv && tone::capped(c)) {
            out.put(K2_P("caps "));
            put_volts(out, r.max_dv);
        } else {
            out.put("at ");
            put_volts(out, r.fail_dv);
        }
    } else if (tone::range(c, r) == tone::Tone::Partial) {
        out.put(K2_P("reached "));
        put_volts(out, r.max_dv);
    }
}

void cards_pd_why_text(const rc::GroupResult &r, StrBuf<24> &out) {
    const char *why = rc::group_why(0, r);
    if (fits_px_p(kLabelFont.adv, why, kPdWhyPx)) out.put(why);
    else out.put(K2_P("see detail"));   // "source shut off (needs replug)" is 30 cells: the detail screen spells it out, nothing is cut
}

// A card holds test results when a group or range was judged (a card a PD Spec run made has none).
bool cards_has_test(const rc::Card &c) {
    const tone::Counts n = tone::counts(c);
    return n.pass || n.partial || n.fail;
}

void cards_spec_counts(const std::uint8_t *w, unsigned (&n)[3]) {
    n[0] = n[1] = n[2] = 0;
    for (std::size_t i = 0; i < specsec::kToolCells; ++i) {
        switch (specsec::get_cell(w, i).verdict()) {
        case pdspec::Verdict::Pass: ++n[0]; break;
        case pdspec::Verdict::Fail: ++n[1]; break;
        case pdspec::Verdict::Skip: ++n[2]; break;
        default: break;
        }
    }
}

unsigned cards_spec_unverified(const std::uint8_t *w) {
    unsigned n = 0;
    for (std::size_t i = 0; i < specsec::kToolCells; ++i) n += specsec::get_cell(w, i).verdict() == pdspec::Verdict::Unverified;
    return n;
}

// The two list-row icons, T (charger test) then S (PD Spec): grey = that kind never ran on the card, red any fail, amber any
// caution (a capped test row; a spec check left unverified), else green. Skips alone never make one amber.
void cards_tail_icons(const rc::Card &c, const std::uint8_t *spec_wire, std::uint8_t (&icon)[2]) {
    icon[0] = icon[1] = std::uint8_t(kit::Verdict::None);
    if (cards_has_test(c)) {
        const tone::Counts n = tone::counts(c);
        icon[0] = std::uint8_t(n.fail ? kit::Verdict::Fail : n.partial ? kit::Verdict::Partial : kit::Verdict::Pass);
    }
    if (spec_wire) {
        unsigned n[3];
        cards_spec_counts(spec_wire, n);
        icon[1] = std::uint8_t(n[1] ? kit::Verdict::Fail : cards_spec_unverified(spec_wire) ? kit::Verdict::Partial : kit::Verdict::Pass);
    }
}

// The focused row's note: "T 5P 0F 0S  S 25P 2F 18S" (pass/fail/skip; a missing section is left out; at most 99 each, 28 cells). A caution counts as a pass.
void cards_tally_note_text(const rc::Card &c, const unsigned (*spec)[3], StrBuf<32> &out) {
    const auto put3 = [&](const unsigned (&n)[3]) {
        out.put_u32(std::min(n[0], 99u)).put("P ").put_u32(std::min(n[1], 99u)).put("F ").put_u32(std::min(n[2], 99u)).put_char('S');
    };
    if (cards_has_test(c)) {
        const tone::Counts t = tone::counts(c);
        const unsigned n[3] = {t.pass + t.partial, t.fail, t.grey};
        out.put("T ");
        put3(n);
    }
    if (spec) {
        if (out.view().size()) out.put("  ");
        out.put("S ");
        put3(*spec);
    }
}

// The verdict of a card with a section: the worse of the test's tone and the section's (a failed check is a fail).
static tone::Tone spec_tone(const rc::Card &c, bool test, const unsigned (&n)[3]) {
    const tone::Tone s = n[1] ? tone::Tone::Fail : n[0] ? tone::Tone::Pass : tone::Tone::Dim;
    if (!test) return s;
    const tone::Tone t = tone::card(c);
    if (t == tone::Tone::Fail || s == tone::Tone::Fail) return tone::Tone::Fail;
    if (t == tone::Tone::Partial) return t;
    return t == tone::Tone::Pass || s == tone::Tone::Pass ? tone::Tone::Pass : t;
}

void cards_group_max_text(const rc::GroupResult &r, StrBuf<16> &out) {
    if (rc::group_handshake_ok(r) || rc::group_detected(r)) return;   // the wording belongs to the group detail screen
    if (!r.max_mv) return;
    out.put("max ");
    put_volts(out, rc::detail::dv_round(r.max_mv));
}

void cards_group_fail_text(const rc::GroupResult &r, StrBuf<16> &out) {
    if (!r.fail_mv) return;
    out.put_char(kMarkCross);
    put_volts(out, rc::detail::dv_round(r.fail_mv));
}

void cards_group_cell_text(const rc::GroupResult &r, StrBuf<16> &out) {
    const unsigned mx = rc::detail::dv_round(r.max_mv), fl = rc::detail::dv_round(r.fail_mv);
    if (rc::group_handshake_ok(r) || rc::group_detected(r)) {
        out.put_char(kMarkCheck);   // both count as a pass; "handshake ok" / "detected" is spelled out in the group detail
    } else if (r.verdict == rc::GV::Pass) {
        if (!mx) out.put_char(kMarkCheck);
        else if (mx <= kHandshakeDv) out.put_char(kMarkCheck).put_u32(mx / 10).put(K2_P("V only"));
        else out.put_char(kMarkCheck), put_volts(out, mx);
    } else if (r.verdict == rc::GV::Fail) {
        if (mx) {
            put_volts(out, mx);
            if (fl) { out.put_char(kMarkCross); put_volts(out, fl); } else out.put_char(kMarkCross);
        } else {
            out.put_char(kMarkCross);
            if (fl) put_volts(out, fl);
        }
    } else {
        out.put("skip");
    }
}

void cards_handover_text(const rc::Card &c, StrBuf<32> &out) {
    using HO = charger_test::HandoverOutcome;
    switch (c.handover) {
    case HO::NotTried: out.put(K2_P("not tried")); return;
    case HO::FellBack: out.put(K2_P("fell back")); break;
    case HO::StayedPd: out.put(K2_P("stayed in PD")); break;
    case HO::Fault:    out.put(K2_P("fault")); break;
    case HO::Reboot:   out.put(K2_P("rebooted")); break;
    case HO::InContract: out.put(K2_P("in PD contract")); break;
    }
    if (c.handover_ds) {
        out.put_char(' ').put_u32(c.handover_ds / 10).put_char('.').put_u32(c.handover_ds % 10).put_char('s');
    }
}

void cards_stats_text(const rc::Card &c, StrBuf<32> &out) {
    out.put("run ").put_u32(c.runs).put(K2_P(" boot ")).put_u32(std::min<uint32_t>(c.boots, 99999));
    // A repeated card ("x3 last boot 9") comes first: it is the newer fact, and it takes the room before the optional tail.
    put_repeat(out, c, static_cast<size_t>(kFooterCells) - out.view().size());
    // One optional tail, the fullest form that still fits the 27-cell footer: a run that went through power losses says so (in
    // place of the firmware), and a run the charger itself powered says so too; the words shorten before anything is cut.
    const bool self = (c.cable.flags & rc::kCableSelfPowered) != 0;
    const size_t room = static_cast<size_t>(kFooterCells) - out.view().size();
    StrBuf<32> tail;
    for (int form = 0; form < 3; ++form) {   // 0 full words, 1 "self-pwr r2", 2 "self r16"
        tail.clear();
        if (self) tail.put(form == 0 ? K2_P(" self-powered") : form == 1 ? K2_P(" self-pwr") : K2_P(" self"));
        if (c.resumed) tail.put(!self && form == 0 ? K2_P(" resumed ") : " r").put_u32(c.resumed);
        else if (c.cable.flags & rc::kCableReattach) tail.put(form == 0 ? K2_P(" re-attach") : form == 1 ? K2_P(" reatt") : " re");   // the planned re-attach, not a resume
        else if (!self && c.fw && form == 0) tail.put(" fw ").put_hex(c.fw, 8);
        if (tail.view().size() <= room) { out.put(tail.view()); break; }
    }
}

void cards_id_text(const rc::Card &c, StrBuf<32> &out) {
    if (c.id.vid || c.id.pid) out.put_hex(c.id.vid, 4).put_char(':').put_hex(c.id.pid, 4).put("  ");
    if (c.id.pdp_w) out.put_u32(c.id.pdp_w).put("W  ");   // rated power from the source probe
    out.put("fp ");
    put_fp(out, c.id.fp);
}

// ---- the detail sheet ---------------------------------------------------------------------------

unsigned cards_wrap(std::string_view text, unsigned cells, std::string_view *lines, unsigned max_lines) {
    K2_EXPECT_PLAIN(text);
    unsigned n = 0;
    for (;;) {
        while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
        if (text.empty()) return n;
        if (n == max_lines) return 0;
        std::size_t len = text.size();
        if (len > cells) {
            const std::size_t sp = text.rfind(' ', cells);   // a space at index <= cells ends a line of at most `cells`
            if (sp == std::string_view::npos || sp == 0) return 0;
            len = sp;
        }
        std::string_view line = text.substr(0, len);
        while (!line.empty() && line.back() == ' ') line.remove_suffix(1);
        lines[n++] = line;
        text.remove_prefix(len);
    }
}

namespace {

// Adds a row (undone by --n when the sheet would outgrow its screen: rows are added most important first, so the last ones go).
SheetRow *sheet_add(CardSheet &s, const char *key, uint16_t color, std::string_view v) {
    if (s.n >= unsigned(kSheetRows)) return nullptr;
    if (strpack::is_packed(v)) {   // a packed name decodes into the row's own box, or a sheet text slot when longer
        char *dst = s.row[s.n].num;
        std::size_t cap = sizeof s.row[s.n].num;
        if (strpack::cells_rt(v.data()) > kSheetBox) {
            if (s.texts == std::size(s.text)) return nullptr;
            dst = s.text[s.texts++];
            cap = sizeof s.text[0];
        }
        v = strpack::unpack_rt(v, dst, cap);
    }
    K2_EXPECT_PLAIN(v);
    SheetRow &r = s.row[s.n++];
    r.key = key;
    r.verdict = false;
    r.marked = false;
    r.glyph = kit::Verdict::None;
    r.color = color;
    if (v.size() <= std::size_t(kSheetBox)) {
        r.below = false;
        r.line[0] = v;
        r.lines = 1;
    } else {
        r.below = true;
        r.lines = uint8_t(cards_wrap(v, kSheetWrap, r.line, kSheetLines));
    }
    if (r.lines && s.height() > kFooterY - kDY) { --s.n; return nullptr; }
    return &r;
}
// A number the row owns (r.num): the view of a temporary would dangle.
SheetRow *sheet_add_num(CardSheet &s, const char *key, uint16_t color, std::string_view v) {
    if (s.n >= unsigned(kSheetRows)) return nullptr;
    char *dst = s.row[s.n].num;
    return sheet_add(s, key, color, pg::stash_str(dst, sizeof s.row[s.n].num, v));
}
void sheet_verdict(CardSheet &s, tone::Tone t, const char *word) {
    SheetRow &r = s.row[s.n++];
    r.key = K2_P("Verdict");
    r.verdict = true;
    r.glyph = to_kit(t);
    r.color = tone_color(t);
    r.below = false;
    r.line[0] = strpack::unpack_rt(word, r.num, sizeof r.num);   // the row owns the decoded word
    r.lines = 1;
}

}  // namespace

[[gnu::noinline]] void cards_sheet(const rc::Card &c, bool range, unsigned idx, CardSheet &out) {
    out.n = 0;
    if (range) {
        const rc::Range &r = c.range[idx];
        const tone::Tone rt = tone::range(c, r);
        sheet_verdict(out, rt, tone::caution(c, r) ? K2_P("Caution") : verdict_word(rt, false, true, c.level == charger_test::Level::Light && !r.max_dv && !r.fail_dv));
        StrBuf<32> rg;
        cards_range_text(r, rg);
        sheet_add_num(out, K2_P("Offered"), kVolt, rg.view());
        StrBuf<16> v;
        if (r.max_dv) { put_volts(v, r.max_dv); sheet_add_num(out, K2_P("Max reached"), kVolt, v.view()); }
        v.clear();
        if (r.fail_dv) { put_volts(v, r.fail_dv); sheet_add_num(out, K2_P("Failed at"), rt == tone::Tone::Fail ? kError : kCaution, v.view()); }
        StrBuf<8> a;
        cards_amps_text(r.ma, a);
        if (a.view().size()) sheet_add_num(out, K2_P("Max current"), kAmp, a.view());
        if (r.pos) { StrBuf<8> p; p.put_char('#').put_u32(r.pos); sheet_add_num(out, "PDO", kText, p.view()); }
        if (tone::folded(c, r)) {   // the caution's own words, kept in the sheet (the value is longer than the box: it sits under the key)
            StrBuf<32> fold;
            cards_fold_text(c, r, fold);
            sheet_add(out, "Note", kCaution, pg::stash_str(out.note, sizeof out.note, fold.view()));
        }
        if (tone::deviates(c, r)) sheet_add(out, "Note", kCaution, K2_P("sweep off >100mV"));   // 16 cells, the value column; a caution by tracking
        // A failing range of a card whose PD group failed only through a range: the group's cause is this range's cause too.
        if (r.fail_dv && tone::fixed_ok_despite_group(c)) sheet_add(out, K2_P("Reason"), kCaution, rc::group_why(0, c.group[0]));
        return;
    }
    const rc::GroupResult &r = c.group[idx];
    const tone::Tone gt = tone::group(c, idx);
    sheet_verdict(out, gt, verdict_word(gt, r.verdict == rc::GV::Skip, false, c.level == charger_test::Level::Light && idx == 0));
    StrBuf<16> v;
    if (rc::group_handshake_ok(r)) sheet_add(out, K2_P("Max reached"), kVolt, K2_P("handshake ok"));
    else if (rc::group_detected(r)) sheet_add(out, K2_P("Max reached"), kVolt, K2_P("detected"));
    else if (r.max_mv) { put_volts(v, rc::detail::dv_round(r.max_mv)); sheet_add_num(out, K2_P("Max reached"), kVolt, v.view()); }
    v.clear();
    if (r.fail_mv) { put_volts(v, rc::detail::dv_round(r.fail_mv)); sheet_add_num(out, K2_P("Failed at"), gt == tone::Tone::Fail ? kError : kCaution, v.view()); }
    if (idx == 0) {
        StrBuf<8> a;
        cards_amps_text(c.pd_ma, a);
        if (a.view().size()) sheet_add_num(out, K2_P("Max current"), kAmp, a.view());
    }
    // The cause, only for a fail or skip of the group's own levels: a pass has nothing to explain, and a PD group that failed
    // only through a range (the range's sheet says so) reads as passed. One row when the engine's detail and the reason repeat
    // each other, else both: the detail (what the engine saw) and the coarse reason.
    const bool own = (r.verdict == rc::GV::Fail || r.verdict == rc::GV::Skip) && !(idx == 0 && tone::fixed_ok_despite_group(c));
    if (own) {
        const char *why = rc::group_why(idx, r);
        // "request failed" under a silent VOOC family's skip would read as a failure: its why says it all
        const bool no_answer = (rc::vooc_group(idx) && r.detail == uint8_t(fc::Fail::NoAnswer)) || rc::silent_skip(idx, r);
        const char *reason = r.reason && !no_answer && r.reason != uint8_t(charger_test::Reason::NoQc3Plus) && r.reason != uint8_t(charger_test::Reason::LinesOpen) ? charger_test::name(charger_test::Reason(r.reason)) : nullptr;
        const uint16_t wc = gt == tone::Tone::Skip ? kDim : kCaution;
        if (!reason || std::strcmp(reason, why) == 0) {
            sheet_add(out, K2_P("Reason"), wc, why);
        } else {
            sheet_add(out, "Why", wc, why);
            sheet_add(out, K2_P("Reason"), kDim, reason);
        }
    }
    // The UFCS modes of a v6 card, one row each ("5-20V 3A"): what the charger advertises, shown for a pass as well. Older cards
    // hold none and show the volts alone. Rows past the screen's height drop, the last mode first.
    if (idx == unsigned(charger_test::Group::Ufcs)) {
        static constexpr const char *kModeKey[rc::kMaxUfcs] = {K2_P("Mode 1"), K2_P("Mode 2"), K2_P("Mode 3"), K2_P("Mode 4")};
        for (unsigned i = 0, n = rc::ufcs_modes(c); i < n; ++i) {
            const rc::UfcsRange &m = c.ufcs[i];
            if (!sheet_add_num(out, kModeKey[i], kAmp, step_label::range(m.lo_dv * 100u, m.hi_dv * 100u, m.ma).view())) break;
        }
    }
    if (own && r.detail) { StrBuf<8> d; d.put_u32(r.detail); sheet_add_num(out, K2_P("Detail code"), kDim, d.view()); }
}

[[gnu::noinline]] void cards_notes_sheet(const rc::Card &c, std::string_view mi, CardSheet &out, std::string_view lists) {
    out.n = 0;
    StrBuf<32> ho;
    cards_handover_text(c, ho);
    const bool ho_bad = c.handover == charger_test::HandoverOutcome::Fault || c.handover == charger_test::HandoverOutcome::Reboot;
    sheet_add(out, K2_P("Handover"), ho_bad ? kError : c.handover != charger_test::HandoverOutcome::NotTried ? kText : kDim,
              pg::stash_str(out.note, sizeof out.note, ho.view()));
    // Each fact owns a text slot (a packed OPPO note decodes into the next free one): no slot is written twice.
    auto own = [&](auto fill, const char *key, uint16_t ink) {
        if (out.texts >= std::size(out.text)) return;
        char *t = out.text[out.texts];
        if (fill(t, sizeof out.text[0])) { ++out.texts; sheet_add(out, key, ink, t); }
    };
    own([&](char *t, std::size_t n) { return rc::qc_label_text(c, t, n) != 0; }, "QC", kText);
    if (const char *note = rc::oppo_note(c)) sheet_add(out, "OPPO", kDim, note);
    own([&](char *t, std::size_t n) { return rc::scp_note(c, t, n); }, "SCP", kDim);
    if (!lists.empty()) sheet_add(out, K2_P("Lists"), kText, lists);
    if (!mi.empty())
        if (SheetRow *r = sheet_add(out, K2_P("Xiaomi"), kText, {})) { r->line[0] = mi; r->marked = true; }
}

// ---- the verdict grid ------------------------------------------------------------------------------

namespace {
// The legacy groups as the charger test's algorithms: the grid's sections (result_layout::section_of) follow the Results'.
constexpr charger_test::Algorithm kGroupAlg[rc::kGroups] = {
    charger_test::Algorithm::Pd3Fixed, charger_test::Algorithm::Qc2, charger_test::Algorithm::Qc3, charger_test::Algorithm::Qc3Plus,
    charger_test::Algorithm::Afc, charger_test::Algorithm::Fcp, charger_test::Algorithm::Scp, charger_test::Algorithm::Vooc,
    charger_test::Algorithm::SuperVooc, charger_test::Algorithm::SuperVooc65, charger_test::Algorithm::Ufcs, charger_test::Algorithm::Vivo};
static_assert(std::size(kGroupAlg) == unsigned(charger_test::Group::Count), "one algorithm per group");

int legacy_count(const rc::Card &c) {
    int n = 0;
    for (unsigned g = 1; g < rc::kGroups; g++) n += c.group[g].verdict != rc::GV::None && !rc::folded(c, g);   // the VOOC family once
    return n;
}
int unit_count(const rc::Card &c) { return 1 + int(c.n_ranges) + legacy_count(c) + 1; }   // PD, ranges, legacy, Notes
bool is_notes(const rc::Card &c, int u) { return u == unit_count(c) - 1; }

// The room of cell i of a line of n (the kit's own geometry).
int16_t cell_room(int16_t width, int n, int i) { return kit::result_cell_rect(Surface{0, 0, width, 0}, 0, 24, n, i).w; }
int cell_need(const GridCell &g) { return text_width(kSmall, g.label) + 4 + (g.sweep ? kit::kSweepMarkW : 0); }
// A cell's own copy of a text (plain or packed).
template <std::size_t N>
void cell_text(char (&dst)[N], std::string_view s) {
    char tmp[kGridLabel];
    s = strpack::unpack_rt(s, tmp, sizeof tmp);
    const std::size_t n = std::min(s.size(), N - 1);
    std::memcpy(dst, s.data(), n);
    dst[n] = 0;
}

// One unit's cells, in order.
struct GridBuild {
    UnitCells &cell;
    int16_t width;
    int n = 0;
    GridCell *add(kit::Verdict v, std::string_view label) {
        if (n >= kit::kResultMaxCells) return nullptr;
        GridCell &c = cell[n++];
        c = GridCell{};
        c.verdict = v;
        cell_text(c.label, label);
        return &c;
    }
    GridCell *add_dv(kit::Verdict v, unsigned dv) {
        StrBuf<12> t;
        put_volts(t, dv);
        return add(v, t.view());
    }
    // A unit that never ran, or ran with no level to show: one cell, its words (or `fallback` when they are wider than the line).
    void add_word(kit::Verdict v, const char *word, const char *fallback) {
        char full[48];
        const std::string_view w = strpack::unpack_rt(word, full, sizeof full);
        add(v, text_width(kSmall, w) + 4 <= cell_room(width, 1, 0) ? w : std::string_view(fallback));
    }
};

// Lays a unit's cells out on lines: as many beside each other as fit, the rest on continuation lines.
void lay_unit(CardGrid &g, const UnitCells &cell, int cells, int unit, bool section, int16_t width) {
    int k = 0;
    bool head = true;
    while (k < cells && g.lines < kGridLines) {
        int n = 1;
        for (; k + n < cells; ++n) {
            bool fit = true;
            for (int i = 0; i <= n; ++i) fit &= cell_need(cell[k + i]) <= cell_room(width, n + 1, i);
            if (!fit) break;
        }
        g.line[g.lines++] = {uint8_t(unit), uint8_t(k), uint8_t(n), head, head && section};
        head = false;
        k += n;
    }
}

// Per-level cells: a level's own verdict (pass, fail, skip) through the Results' tone table.
kit::Verdict level_verdict(rc::GV v) {
    result_layout::Tally t;
    t.pass = v == rc::GV::Pass; t.fail = v == rc::GV::Fail; t.skip = v == rc::GV::Skip;
    return tone_verdict(result_layout::roll_up(t));
}

constexpr unsigned kSprTopDv = 210;   // a fixed level above it is an EPR level (28 V and up)

void pd_cells(GridBuild &b, const rc::Card &c) {
    const rc::GroupResult &r = c.group[0];
    struct Item { unsigned dv; kit::Verdict v; };
    Item items[2 + rc::kEprLevels];
    int n = 0;
    const unsigned top = rc::detail::dv_round(r.max_mv), fail = rc::detail::dv_round(r.fail_mv);
    bool fail_is_epr = false;
    for (const rc::EprLevel &e : c.epr) fail_is_epr |= e.r.verdict != rc::GV::None && e.dv == fail;
    if (top && top <= kSprTopDv) items[n++] = {top, kit::Verdict::Pass};   // the highest SPR level that passed
    if (fail && !fail_is_epr) items[n++] = {fail, kit::Verdict::Fail};
    for (const rc::EprLevel &e : c.epr)
        if (e.r.verdict != rc::GV::None && e.dv) items[n++] = {e.dv, level_verdict(e.r.verdict)};
    std::sort(items, items + n, [](const Item &a, const Item &z) { return a.dv < z.dv; });
    for (int i = 0; i < n; ++i) b.add_dv(items[i].v, items[i].dv);
    if (n) return;
    const tone::Tone t = tone::group(c, 0);
    if (t == tone::Tone::Pass) b.add(tone_verdict(t), K2_PSV("advertised"));   // a Light run lists the PD offer, nothing measured
    else b.add_word(t == tone::Tone::Fail ? kit::Verdict::Fail : kit::Verdict::None, rc::group_why(0, r), K2_P("see detail"));
}

void range_cells(GridBuild &b, const rc::Card &c, unsigned i) {
    const rc::Range &r = c.range[i];
    const tone::Tone t = tone::range(c, r);
    StrBuf<32> rg;
    cards_range_text(r, rg);
    GridCell *cell = b.add(tone_verdict(t), rg.view());
    if (!cell) return;
    StrBuf<8> am;
    cards_amps_text(r.ma, am);
    cell_text(cell->cur, am.view());
    cell->sweep = i < c.sweep.size() && c.sweep[i] != rc::Card::SweepSum{};
    StrBuf<16> st;
    cards_range_status_text(c, r, st);
    if (st.view().size()) b.add(r.fail_dv && !tone::capped(c) ? kit::Verdict::Fail : kit::Verdict::Partial, st.view());
}

void legacy_cells(GridBuild &b, const rc::Card &c, unsigned g) {
    const rc::GroupResult &r = c.group[g];
    const tone::Tone t = tone::group(c, g);
    const unsigned top = rc::detail::dv_round(r.max_mv), fail = rc::detail::dv_round(r.fail_mv);
    if (rc::group_handshake_ok(r)) { b.add(tone_verdict(t), K2_PSV("handshake ok")); return; }
    if (rc::group_detected(r)) { b.add(tone_verdict(t), K2_PSV("detected")); return; }
    if (r.verdict == rc::GV::Pass) {
        if (top) b.add_dv(tone_verdict(t), top);
        else b.add(tone_verdict(t), "pass");
        return;
    }
    if (r.verdict == rc::GV::Fail && top) {   // answered, then a higher level failed
        b.add_dv(kit::Verdict::Pass, top);
        if (fail) b.add_dv(kit::Verdict::Fail, fail);
        else b.add(kit::Verdict::Fail, "fail");
        return;
    }
    // Never answered (a fail with nothing passing: the Results' "no reply"), or skipped: grey, the reason.
    if (t == tone::Tone::Skip && r.verdict == rc::GV::Fail) { b.add(kit::Verdict::None, K2_PSV("no reply")); return; }
    b.add_word(t == tone::Tone::Fail ? kit::Verdict::Fail : kit::Verdict::None, rc::group_why(g, r), K2_P("see detail"));
}

unsigned notes_count(const rc::Card &c, bool mi, bool lists) {
    char t[48];
    return 1u + (rc::qc_label_text(c, t, sizeof t) ? 1u : 0u) + (rc::oppo_note(c) ? 1u : 0u) + (rc::scp_note(c, t, sizeof t) ? 1u : 0u) + (mi ? 1u : 0u) +
           (lists ? 1u : 0u);
}
}  // namespace

int CardGrid::first_line(int unit) const {
    for (int l = 0; l < lines; ++l)
        if (line[l].unit == unit) return l;
    return 0;
}
int CardGrid::last_line(int unit) const {
    int last = 0;
    for (int l = 0; l < lines; ++l)
        if (line[l].unit == unit) last = l;
    return last;
}

std::string_view cards_unit_label(const rc::Card &c, int u) {
    if (u == 0) return K2_PSV("PD");
    if (is_notes(c, u)) return K2_PSV("Notes");
    const Sel s = sel_at(c, u);
    return s.range ? rc::detail::alg_label(c.range[s.idx].alg) : rc::group_word(s.idx);
}

[[gnu::noinline]] int cards_unit_cells(const rc::Card &c, bool mi, int u, int16_t width, UnitCells &out, bool lists) {
    GridBuild b{out, width};
    if (u == 0) {
        pd_cells(b, c);
    } else if (is_notes(c, u)) {
        StrBuf<12> t;
        const unsigned n = notes_count(c, mi, lists);
        t.put_u32(n).put(n == 1 ? K2_P(" note") : K2_P(" notes"));
        b.add(kit::Verdict::None, t.view());
    } else if (u < unit_count(c)) {
        const Sel s = sel_at(c, u);
        if (s.range) range_cells(b, c, s.idx);
        else legacy_cells(b, c, s.idx);
    }
    return b.n;
}

[[gnu::noinline]] void cards_grid(const rc::Card &c, bool mi, int16_t width, CardGrid &out, bool lists) {
    out.lines = 0;
    out.units = uint8_t(unit_count(c));
    UnitCells cells;
    result_layout::Section prev = result_layout::Section::UsbPd;
    for (int u = 0; u < out.units; ++u) {
        bool section = u == 0 || is_notes(c, u);   // PD opens the grid, Notes its own block
        const Sel s = sel_at(c, u);
        if (u > int(c.n_ranges) && !is_notes(c, u)) {   // a legacy protocol: a rule where the Results' section changes
            const result_layout::Section sec = result_layout::section_of(kGroupAlg[s.idx]);
            section = sec != prev;
            prev = sec;
        }
        lay_unit(out, cells, cards_unit_cells(c, mi, u, width, cells, lists), u, section, width);
    }
}

// ---- page ---------------------------------------------------------------------------------------

void CardsPage::refresh() {
    n_ = int(rc::hw::numbers(nums_));
    if (idx_ >= n_) idx_ = n_ > 0 ? n_ - 1 : 0;
    drop_caches();
}

void CardsPage::drop_caches() {
    for (RowCache &r : row_cache_) r.no = 0;
    note_no_ = 0;
    cur_no_ = 0;
    grid_no_ = 0;
    spec_no_ = 0;
    steps_clobbered_ = false;
    steps_n_ = 0;
    compact_line_n_ = 0;
    cache_gen_ = rc::hw::generation();
}

void CardsPage::check_gen() {
    if (rc::hw::generation() != cache_gen_) drop_caches();
}

int CardsPage::rows() const {
    return steps_n_ > 0 ? std::max<int>(int(compact_line_n_), 1) : std::max<int>(grid_data_.units, 1);
}

// Reads only when the selection moved or the store changed; a refused read (arena held) leaves the last card shown.
void CardsPage::load_cur() {
    check_gen();
    if (n_ <= 0 || (nums_[idx_] == grid_no_ && !steps_clobbered_)) return;
    if (cur_no_ != nums_[idx_]) {
        if (!rc::hw::get(nums_[idx_], cur_)) return;
        cur_no_ = nums_[idx_];
    }
    grid_no_ = cur_no_;
    cur_has_spec_ = rc::hw::has_spec(cur_.card_no);
    mi_.clear();
    cards_mi_text(rc::deep::read_mi(rc::hw::ext(cur_.card_no)), mi_);
    lists_.clear();
    {
        std::uint16_t g[rc::kMaxLists + 1], w[rc::kMaxLists];
        const std::size_t gn = rc::hw::group(cur_.card_no, std::span<std::uint16_t>(g, std::size(g)));
        unsigned wn = 0;
        for (std::size_t i = 0; i < gn && wn < std::size(w); ++i) {
            std::uint32_t sid;
            rc::ListTag t;
            if (rc::hw::list_of(g[i], sid, t)) w[wn++] = t.w;
        }
        cards_lists_text(std::span<const std::uint16_t>(w, wn), lists_);
    }
    steps_clobbered_ = false;
    spec_no_ = 0;
    steps_n_ = rc::hw::steps(cur_.card_no, steps_);
    compact_line_n_ = 0;
    if (steps_n_ > 0) {
        result_layout::OemNotes oem;
        oem.headers = false;
        oem.vendor = result_layout::vendor_oem_name(cur_.id.vid);
        char justification[48] = {};
        if (const auto label = rc::qc_label(cur_); label != rc::QcLabel::None) {
            rc::qc_label_justification(cur_, justification, sizeof justification);
            oem.qc_label = rc::qc_label_name(label);
            oem.qc_why = justification;
        }
        compact_line_n_ = result_layout::build_compact(compact_, result_layout::kGridMetrics, compact_lines_,
                                                       std::span<const charger_test::Step>(steps_.data(), steps_n_), oem);
    } else {
        cards_grid(cur_, !mi_.view().empty(), ctx_.content.w, grid_data_, !lists_.view().empty());
    }
}

// The shown card as a share record, then the share view.
void CardsPage::share_cur() {
    load_cur();
    StrBuf<24> title;
    cards_title_text(cur_, title);
    const std::size_t len = qrshare::records::card(cur_, ctx_.ui->share_buffer());
    const auto ext = rc::hw::ext(cur_.card_no);
    if (steps_n_ > 0 && !scratch::held()) {
        const scratch::Lease lease("card.share");   // k2-plain: scratch owner tag
        static_assert(rc::steps::kMaxBlob <= scratch::kSize, "steps blob fits scratch arena");
        const std::span<std::uint8_t> sbuf(scratch::arena(), rc::steps::kMaxBlob);
        const std::size_t sn = rc::steps::encode(std::span<const charger_test::Step>(steps_.data(), steps_n_), sbuf);
        ctx_.ui->open_share(qrshare::Type::Card, qrshare::kSchemaCard, title.view(), len, ctx_.now, ext, sbuf.first(sn));
        return;
    }
    ctx_.ui->open_share(qrshare::Type::Card, qrshare::kSchemaCard, title.view(), len, ctx_.now, ext);
}

void CardsPage::enter() {
    idx_ = 0;
    row_ = 0;
    mode_ = Mode::List;
    from_spec_ = false;
    note_.clear();
    note_until_ = 0;
    refresh();
    const uint16_t want = ctx_.keep.pdspec.open_card;   // PD Spec's "Last result" asked for this card's section
    ctx_.keep.pdspec.open_card = 0;
    for (int i = 0; want != 0 && i < n_; ++i) {
        if (nums_[i] != want) continue;
        idx_ = i;
        load_cur();
        mode_ = Mode::Spec;
        from_spec_ = true;
        break;
    }
    painted_ = false;
    content_sig_ = 0;
    foot_.invalidate();
}

void CardsPage::draw_static() {
    title_bar();
    painted_ = false;
    content_sig_ = 0;
}

void CardsPage::invalidate() {
    painted_ = false;
    content_sig_ = 0;
    foot_.invalidate();
}

bool CardsPage::on_event(Event e) {
    if (e.press == Press::Long && e.button == Button::Ok && mode_ == Mode::Detail) {   // Share: the card as QR
        share_cur();
        return true;
    }
    if (e.press != Press::Short) return false;
    switch (mode_) {
    case Mode::List:
        if (e.button == Button::Ok) {
            if (n_ == 0) return true;
            row_ = 0;
            load_cur();   // the units +/- moves over, before the first paint
            mode_ = spec_only() ? Mode::Spec : Mode::Detail;
            painted_ = false;
            return true;
        }
        if (e.button == Button::Plus || e.button == Button::Minus) {
            if (n_ > 0) idx_ = std::clamp(idx_ + (e.button == Button::Plus ? 1 : -1), 0, n_ - 1);
            painted_ = false;
            return true;
        }
        return false;   // BACK pops the menu
    case Mode::Spec:
        if (e.button == Button::Minus && row_ == 0 && !from_spec_ && cards_has_test(cur_)) {   // up past the first check: the test section's last unit
            load_cur();   // the steps take the section's room back
            mode_ = Mode::Detail;
            row_ = rows() - 1;
            painted_ = false;
            return true;
        }
        if (e.button == Button::Plus && row_ >= int(specsec::kToolCells) - 1) {   // down past the last check: Delete
            back_mode_ = Mode::Spec;
            mode_ = Mode::Delete;
            confirm_until_ = 0;
            painted_ = false;
            return true;
        }
        if (e.button == Button::Plus || e.button == Button::Minus) {
            row_ = std::clamp(row_ + (e.button == Button::Plus ? 1 : -1), 0, int(specsec::kToolCells) - 1);
            painted_ = false;
            return true;
        }
        if (e.button == Button::Back) {
            if (from_spec_) return false;   // BACK pops to PD Spec
            mode_ = Mode::List;
            painted_ = false;
            return true;
        }
        return e.button == Button::Ok;
    case Mode::Detail:
    case Mode::Group:
        if (e.button == Button::Plus && mode_ == Mode::Detail && row_ >= rows() - 1) {   // down past the last unit: the PD SPEC section, else Delete
            if (cur_has_spec_) {
                mode_ = Mode::Spec;
                row_ = 0;
            } else {
                back_mode_ = Mode::Detail;
                mode_ = Mode::Delete;
                confirm_until_ = 0;
            }
            painted_ = false;
            return true;
        }
        if (e.button == Button::Plus || e.button == Button::Minus) {   // move the focus over the units (cur_ and its grid are loaded)
            row_ = std::clamp(row_ + (e.button == Button::Plus ? 1 : -1), 0, rows() - 1);
            painted_ = false;
            return true;
        }
        if (e.button == Button::Ok) {
            if (mode_ == Mode::Detail) { mode_ = Mode::Group; painted_ = false; }
            return true;
        }
        if (e.button == Button::Back) { mode_ = mode_ == Mode::Group ? Mode::Detail : Mode::List; painted_ = false; return true; }
        return false;
    case Mode::Delete: {
        const bool armed = confirm_until_ != 0 && int32_t(ctx_.now - confirm_until_) < 0;
        if (e.button == Button::Ok && !armed) {   // first OK arms, the bar drains over the confirm window
            confirm_until_ = ctx_.now + Ui::kConfirmWindowMs;
            if (confirm_until_ == 0) confirm_until_ = 1;
            return true;
        }
        confirm_until_ = 0;
        if (e.button == Button::Ok) {
            uint16_t g[rc::kMaxLists];
            const bool more = n_ > 0 && rc::hw::group(nums_[idx_], g) > 1;   // other lists of the charger stay
            const bool ok = n_ > 0 && rc::hw::remove(nums_[idx_]) == rc::Err::Ok;
            refresh();
            mode_ = Mode::List;
            from_spec_ = false;
            note_.clear();
            note_.put(ok ? (more ? K2_P("List deleted") : K2_P("Card deleted")) : K2_P("Delete failed"));
            note_color_ = ok ? kOk : kError;
            note_until_ = ctx_.now + 2500;
            painted_ = false;
            return true;
        }
        if (armed) return true;   // any other key only disarms
        if (e.button == Button::Back || e.button == Button::Minus) {
            if (n_ > 0) load_cur();
            mode_ = n_ > 0 ? back_mode_ : Mode::List;
            painted_ = false;
            return true;
        }
        return true;   // + does nothing: Delete is the last page
    }
    }
    return false;
}

Strip CardsPage::labels() const {
    Strip l = base_labels();
    switch (mode_) {
    case Mode::List:
        l = list_strip(l, idx_, n_);
        l[Button::Ok] = n_ > 0 ? sl::Open : sl::None;
        break;
    case Mode::Detail:
        l = {{sl::Back, sl::Up, sl::OpenShare, sl::Dn}};
        break;
    case Mode::Group:
        l = {{sl::Back, sl::Up, sl::Dim, sl::Dn}};
        break;
    case Mode::Spec:
        l = {{sl::Back, sl::Up, sl::Dim, sl::Dn}};
        break;
    case Mode::Delete:
        l = {{sl::Back, sl::Up, confirm_until_ != 0 ? sl::Confirm : sl::Delete, sl::Dim}};
        break;
    }
    return l;
}

void CardsPage::clear_body() {
    pg::clear_body(ctx_.content);
}

void CardsPage::update(uint32_t now_ms) {
    title_badge(false);
    if (note_until_ && int32_t(now_ms - note_until_) >= 0) { note_until_ = 0; note_.clear(); }
    // Content signature: mode, card list, store generation, note -- any change rebuilds the body.
    uint32_t csig = mix_u32(uint32_t(mode_) * 7u + uint32_t(n_) * 1031u + 1u, rc::hw::generation());
    for (int i = 0; i < n_; i++) csig = mix_u32(csig, nums_[i]);
    csig = pg::mix_str(csig, note_.view());
    if (mode_ == Mode::Group) csig = mix_u32(csig, uint32_t(row_ + 1));   // the sub-screen is rebuilt for every row
    // Move signature: +/- navigation only.
    const uint32_t msig = uint32_t(mode_) * 7u + uint32_t(row_) * 211u + uint32_t(idx_) * 31u + 1;
    if (csig != content_sig_) {
        // a blank screen is kBg, unless this page already inked it: a key during a first paint spread over ticks (rotation 3)
        const bool inked = content_sig_ != 0;
        content_sig_ = csig;
        sig_ = msig;
        if ((!ctx_.blank || inked) && !(mode_ == Mode::List && n_ == 0)) clear_body();   // the empty list paints its own ground
        switch (mode_) {
        case Mode::List:    n_ ? paint_list(true) : paint_empty(); break;
        case Mode::Detail:  paint_detail(); break;
        case Mode::Group:   paint_group(); break;
        case Mode::Spec:    paint_spec(); break;
        case Mode::Delete:  paint_delete(now_ms, true); break;
        }
        painted_ = !(ctx_.budget && ctx_.budget->more);
        return;
    }
    if (mode_ == Mode::Delete) { paint_delete(now_ms, false); return; }   // the armed bar drains every tick
    if (painted_ && msig == sig_) return;
    sig_ = msig;
    // Navigation-only change (or continuing a sliced list draw): no body wipe; the list writes only the rows that changed,
    // the card's grid repaints the rows whose focus or place changed.
    if (mode_ == Mode::List) { if (n_ > 0) paint_list(false); }
    else if (mode_ == Mode::Detail || mode_ == Mode::Spec) paint_grid();
    painted_ = !(ctx_.budget && ctx_.budget->more);
}

void CardsPage::paint_empty() {
    const Surface &c = ctx_.content;
    // The body ground and the four constant lines in one pass; the table is width-checked at compile time.
    static constexpr std::string_view kEmptyTitle = K2_PSV("No report cards yet");
    static constexpr std::string_view kEmptyHint[3] = {K2_PSV("Finish a Charger test and the"), K2_PSV("K2 keeps one card per charger"),
                                                       K2_PSV("that offers PD source caps.")};
    // Card storage off (no volume, or the boot's card move failed): nothing is saved, so say that instead of inviting a run.
    static constexpr std::string_view kOffTitle = K2_PSV("Storage off");
    static constexpr std::string_view kOffHint[2] = {K2_PSV("Cards are not saved."), K2_PSV("k2_remote memory tells why.")};
    static_assert(fits_px_p(8, kEmptyTitle, 224 - 16) && all_fit_p(kEmptyHint, 6, 224 - 16), "empty-state copy fits (16 px font: 8 px/cell, 12 px font: 6)");
    static_assert(fits_px_p(8, kOffTitle, 224 - 16) && all_fit_p(kOffHint, 6, 224 - 16), "storage-off copy fits");
    const bool off = !rc::hw::ready();
    const std::string_view *hint = off ? kOffHint : kEmptyHint;
    const kit::TextRun runs[4] = {{8, 30, &kSmall, off ? kOffTitle : kEmptyTitle, off ? kCaution : kText}, {8, 54, &kLabelFont, hint[0], kDim},
                                  {8, 68, &kLabelFont, hint[1], kDim}, {8, 82, &kLabelFont, kEmptyHint[2], kDim}};
    kit::paint_texts(c, {0, kBarH, c.w, static_cast<int16_t>(kFooterY - kBarH)}, runs, off ? 3 : 4, kBg);
    if (note_.view().size()) draw_footer_cached(c, FooterTone::Info, note_.view(), foot_);
}

// One saved charger: the name, then the T and S icons at the right; the open row's note is the pass/fail/skip tallies.
void CardsPage::row_fn(void *self, int index, bool focused, kit::RowSpec &out) {
    CardsPage &p = *static_cast<CardsPage *>(self);
    out = kit::RowSpec{};
    if (index < 0 || index >= p.n_) return;
    p.check_gen();
    const uint16_t no = p.nums_[index];
    RowCache &rc_ = p.row_cache_[unsigned(index) % kRowSlots];
    const bool need_note = focused && p.note_no_ != no;
    if (rc_.no != no || need_note) {   // a miss reads the card into cur_ (List mode: no open card to keep)
        if (p.cur_no_ != no) {
            p.cur_no_ = 0;
            p.grid_no_ = 0;
            if (!rc::hw::get(no, p.cur_)) return;   // refused: draw nothing, cache nothing
            p.cur_no_ = no;
        }
        const rc::Card &cd = p.cur_;
        unsigned sn[3] = {};
        const bool has_spec = rc::hw::has_spec(no);
        const bool spec = has_spec && p.load_spec(no);
        if (has_spec && !spec) return;   // the section is not readable now: draw nothing, cache nothing
        if (spec) cards_spec_counts(p.spec_w(), sn);
        std::uint8_t icon[2];
        cards_tail_icons(cd, spec ? p.spec_w() : nullptr, icon);
        rc_.icon[0] = icon[0];
        rc_.icon[1] = icon[1];
        StrBuf<24> title;
        cards_title_text(cd, title);
        char fitted[kFitBuf];
        pg::stash_str(rc_.text, sizeof rc_.text, fit_text_mid(kSmall, title.view(), kit::kTailIconX0 - 4 - kit::kMarkX, fitted));
        rc_.no = no;
        if (focused) {
            StrBuf<32> note;
            cards_tally_note_text(cd, spec ? &sn : nullptr, note);
            pg::stash_str(p.note_text_, sizeof p.note_text_, note.view());
            p.note_no_ = no;
        }
    }
    out.tail_icons = true;
    out.tail_icon[0] = rc_.icon[0];
    out.tail_icon[1] = rc_.icon[1];
    out.data = true;
    out.text = rc_.text;
    if (focused) out.note = p.note_text_;
}

void CardsPage::paint_list(bool rebuild) {
    const Surface &c = ctx_.content;
    if (rebuild) {
        ctx_.rows.init(c, kit::kBodyY, &CardsPage::row_fn, this);
        ctx_.rows.invalidate();
    }
    ctx_.rows.set_count(n_);
    ctx_.rows.select(idx_);
    ctx_.rows.draw(ctx_.now, ctx_.budget);
    if (note_.view().size())
        draw_footer_cached(c, note_color_ == kError ? FooterTone::Error : FooterTone::Ok, note_.view(), foot_);
}

// The head of the open card and of its sub-screen: a verdict cell and the title (S16), a dim line under them.
// A line that is a name the user typed (title_data / sub_data) is cut by design (fit_text_mid / fit_data: counted by the gate, not
// failed); every other line is ours and put_line fails the host gate when it does not fit.
void CardsPage::paint_head(kit::Verdict v, std::string_view title, std::string_view sub, bool title_data, bool sub_data) {
    const Surface &c = ctx_.content;
    char fitted[kFitBuf];
    kit::draw_verdict(c, 8, 28, 12, 12, v, "", kBg);
    const int tbox = c.w - kit::kTextX - 8;
    if (title_data) gfx_text(c, kSmall, kit::kTextX, 26, fit_text_mid(kSmall, title, tbox, fitted), kText, kBg);
    else put_line(c, kSmall, kit::kTextX, 26, tbox, title, kText, kBg);
    if (sub_data) gfx_text(c, kLabelFont, 8, 44, fit_data(kLabelFont, sub, c.w - 16, fitted), kDim, kBg);
    else put_line(c, kLabelFont, 8, 44, c.w - 16, sub, kDim, kBg);
}

// One line of the open card's grid; when steps are stored, delegates to the shared Results grid painter.
void CardsPage::grid_row_fn(void *self, int index, kit::ResultRowSpec &out) {
    CardsPage &p = *static_cast<CardsPage *>(self);
    if (p.steps_n_ > 0) {
        const GridRowArgs ga{p.compact_,
                             std::span<const result_layout::CompactLine>(p.compact_lines_.data(), p.compact_line_n_),
                             std::span<const charger_test::Step>(p.steps_.data(), p.steps_n_),
                             {},
                             false,
                             true,
                             -1,
                             p.row_};
        build_grid_row(ga, index, p.grid_buf_, out);
        return;
    }
    out = {};
    if (index < 0 || index >= p.grid_data_.lines) return;
    const GridLine &ln = p.grid_data_.line[index];
    if (ln.head) out.label = cards_unit_label(p.cur_, ln.unit);
    const int n = cards_unit_cells(p.cur_, !p.mi_.view().empty(), ln.unit, p.ctx_.content.w, p.cells_, !p.lists_.view().empty());
    for (int k = 0; k < ln.n && ln.first + k < n; ++k) {
        const GridCell &g = p.cells_[ln.first + k];
        out.cells[k] = {g.verdict, g.label, g.cur, g.sweep};
    }
    out.n = ln.n;
    out.section = ln.section;
    out.focus = ln.unit == p.row_;
}

// The focused unit's lines on screen (its first line kept when the unit is taller than the window), then the changed rows.
void CardsPage::paint_grid() {
    if (mode_ == Mode::Spec) {
        grid_.set_count(int(specsec::kToolCells));
        grid_.show(row_);
    } else if (steps_n_ > 0) {
        grid_.set_count(int(compact_line_n_));
        grid_.show(row_);
    } else {
        grid_.set_count(grid_data_.lines);
        grid_.show(grid_data_.last_line(row_));
        grid_.show(grid_data_.first_line(row_));
    }
    PaintBudget *const pbg = ctx_.budget;
    const int room = pbg ? (pbg->spent == 0 ? (1 << 30) : pbg->left()) : (1 << 30);
    const int drawn = grid_.draw_some(room, -1, pbg && pbg->spent != 0);
    if (!pbg) return;
    pbg->spent += drawn;
    if (grid_.pending()) pbg->defer();
}

void CardsPage::paint_detail() {
    const Surface &c = ctx_.content;
    load_cur();
    const rc::Card &cd = cur_;
    row_ = std::clamp(row_, 0, rows() - 1);
    StrBuf<24> t;
    cards_title_text(cd, t);
    StrBuf<32> id;
    if (cur_has_spec_) id.put(K2_P("CHARGER TEST"));   // the section header (a card with a PD SPEC section too)
    else cards_id_text(cd, id);
    paint_head(to_kit(tone::card(cd)), t.view(), id.view(), true, false);
    grid_.init(c, kDY, kFooterY, &CardsPage::grid_row_fn, this);   // every row dirty: the body was cleared
    grid_.pin_heading(false);
    paint_grid();
}

bool CardsPage::load_spec(uint16_t no) {
    if (spec_no_ == no) return true;
    spec_no_ = 0;
    steps_clobbered_ = true;
    steps_n_ = 0;
    static_assert(sizeof(steps_) >= specsec::kToolWireBytes);
    const std::size_t n = rc::hw::spec_blob(no, std::span<std::uint8_t>(spec_w(), specsec::kToolWireBytes));
    if (!specsec::wire_valid(spec_w(), n)) return false;
    spec_n_ = std::uint16_t(n);
    spec_no_ = no;
    return true;
}

// The open card has a section and no test results.
bool CardsPage::spec_only() {
    load_cur();
    return cur_has_spec_ && !cards_has_test(cur_);
}

// One check of the open card's section, as the tool's Results lists it (a section that cannot be read shows every check pending).
void CardsPage::spec_row_fn(void *self, int index, kit::ResultRowSpec &out) {
    CardsPage &p = *static_cast<CardsPage *>(self);
    out = {};
    if (index < 0 || index >= int(specsec::kToolCells)) return;
    const auto t = std::size_t(spectext::view_tool(index));   // grouped rows, the record's cells
    const specsec::Cell cell = p.spec_no_ ? specsec::get_cell(p.spec_w(), p.spec_n_, t) : specsec::Cell{};
    spectext::tool_row(index, cell, index == p.row_, p.spec_text_, out, p.spec_no_ ? specsec::get_fails(p.spec_w(), p.spec_n_, t) : 0u);
}

// The PD SPEC section: a verdict cell and the title, "PD SPEC" with the tally under them, then a row per check (one ResultGrid).
void CardsPage::paint_spec() {
    const Surface &c = ctx_.content;
    if (nums_[idx_] != grid_no_) load_cur();   // not when the section holds the steps' room: load_cur would read them over it
    load_spec(cur_no_);
    // A held scratch arena (a screenshot's strips) refuses the read: draw nothing rather than "0P" with empty rows, and rebuild next tick.
    if (!spec_no_ && scratch::held()) { content_sig_ ^= 1u; return; }
    row_ = std::clamp(row_, 0, int(specsec::kToolCells) - 1);
    unsigned n[3] = {};
    if (spec_no_) cards_spec_counts(spec_w(), n);
    StrBuf<24> t;
    cards_title_text(cur_, t);
    StrBuf<32> sub;
    sub.put(K2_P("PD SPEC  ")).put_u32(n[0]).put_char('P');
    if (n[1]) sub.put_char(' ').put_u32(n[1]).put_char('F');
    if (n[2]) sub.put_char(' ').put_u32(n[2]).put_char('S');
    paint_head(to_kit(spec_tone(cur_, cards_has_test(cur_), n)), t.view(), sub.view(), true, false);
    grid_.init(c, kDY, kFooterY, &CardsPage::spec_row_fn, this);   // every row dirty: the body was cleared
    grid_.pin_heading(true);
    paint_grid();
}

[[gnu::noinline]] static void paint_group_rows(const Surface &c, const CardSheet &sh, bool has_steps) {
    int16_t y = kDY;
    for (unsigned i = 0; i < sh.n; ++i) {
        const SheetRow &r = sh.row[i];
        gfx_fill(c, 0, y, c.w, 1, kRule);
        if (!r.below) {
            put_line(c, kLabelFont, 8, int16_t(y + kit::row_text_y(kSheetPitch, kLabelFont.height)), kSheetValueX - 8 - 4, r.key, kDim, kBg);
            const int16_t ty = int16_t(y + kit::row_text_y(kSheetPitch, kSmall.height));
            if (r.verdict) {
                kit::draw_verdict(c, kSheetValueX, int16_t(y + (kSheetPitch - 12) / 2), 12, 12, r.glyph, "", kBg);
                put_line(c, kSmall, kSheetValueX + 16, ty, c.w - kSheetValueX - 16, r.line[0], r.color, kBg);
            } else if (r.marked) {
                put_marked(c, kLabelFont, kSheetValueX, int16_t(y + kit::row_text_y(kSheetPitch, kLabelFont.height)), kMiBoxPx, r.line[0], r.color, kBg);
            } else {
                put_line(c, kSmall, kSheetValueX, ty, kSheetBox * kSmall.adv, r.line[0], r.color, kBg);
            }
        } else {
            put_line(c, kLabelFont, 8, int16_t(y + 3), c.w - 16, r.key, kDim, kBg);
            for (unsigned k = 0; k < r.lines; ++k)
                put_line(c, kSmall, 8, int16_t(y + kSheetKeyH + int(k) * kSheetLineH), kSheetWrap * kSmall.adv, r.line[k], r.color, kBg);
        }
        y = int16_t(y + r.height());
    }
    gfx_fill(c, 0, y, c.w, 1, kRule);
    if (!has_steps && y + 14 <= kFooterY)
        put_line(c, kLabelFont, 8, int16_t(y + 4), c.w - 16, K2_PSV("Per-step results are not stored"), kFaint, kBg);
}

// Sub-screen of the focused row: every value the card stores for that protocol group or range.
void CardsPage::paint_group() {
    const Surface &c = ctx_.content;
    load_cur();
    const rc::Card &cd = cur_;
    row_ = std::clamp(row_, 0, rows() - 1);
    const bool has_steps = steps_n_ > 0;
    bool notes = false;
    Sel sel{};
    if (has_steps && row_ < int(compact_line_n_)) {
        const auto ln = compact_lines_[static_cast<size_t>(row_)];
        const auto &r = compact_.rows[ln.row()];
        if (r.kind == result_layout::CompactKind::Pd) {
            result_layout::RowTokens rt;
            result_layout::row_tokens(compact_, ln.row(), std::span<const charger_test::Step>(steps_.data(), steps_n_), {}, rt);
            for (int k = 0; k < ln.count() && !sel.range; ++k) {
                const auto &tk = rt.toks[static_cast<size_t>(ln.first() + k)];
                if (tk.kind) {
                    for (unsigned i = 0; i < cd.n_ranges && i < rc::kMaxRanges; ++i)
                        if (cd.range[i].pos == tk.mv) { sel = {true, i}; break; }
                }
            }
        } else if (r.kind == result_layout::CompactKind::Legacy || r.kind == result_layout::CompactKind::Levels ||
                   r.kind == result_layout::CompactKind::NoQc3Plus) {
            using A = charger_test::Algorithm;
            const A raw_alg = static_cast<A>(r.algo);
            const A alg = raw_alg == A::Qc2ClassB ? A::Qc2
                        : raw_alg == A::Qc3ClassB ? A::Qc3
                        : (raw_alg == A::SuperVooc || raw_alg == A::SuperVooc65) ? A::Vooc
                        : raw_alg;
            bool matched = false;
            for (unsigned g = 0; g < rc::kGroups; ++g)
                if (kGroupAlg[g] == alg) { sel = {false, g}; matched = true; break; }
            notes = !matched;
        } else {
            notes = true;
        }
    } else {
        notes = is_notes(cd, row_);
        sel = sel_at(cd, row_);
    }
    StrBuf<24> head;
    cards_title_text(cd, head);
    if (notes) {   // the facts that are not a protocol's result
        paint_head(kit::Verdict::None, K2_PSV("Notes"), head.view(), false, true);
        CardSheet sh;
        cards_notes_sheet(cd, mi_.view(), sh, lists_.view());
        paint_group_rows(c, sh, has_steps);
        return;
    }
    StrBuf<32> title;
    kit::Verdict glyph;
    if (sel.range) {
        const rc::Range &r = cd.range[sel.idx];
        title.put(rc::detail::alg_label(r.alg)).put_char(' ');
        cards_range_text(r, title);
        glyph = to_kit(tone::range(cd, r));
    } else {
        title.put(sel.idx == 0 ? K2_P("PD fixed") : rc::group_word(sel.idx));
        glyph = to_kit(tone::group(cd, sel.idx));
    }
    paint_head(glyph, title.view(), head.view(), false, true);

    {
        CardSheet sh;
        cards_sheet(cd, sel.range, sel.idx, sh);
        paint_group_rows(c, sh, has_steps);
    }
}

// The page past the card's last row: the card's head, then the one thing OK can do here (the kit ActionCell).
void CardsPage::paint_delete(uint32_t now_ms, bool full) {
    const Surface &c = ctx_.content;
    if (full) {
        load_cur();
        StrBuf<24> t;
        cards_title_text(cur_, t);
        StrBuf<32> id;
        cards_id_text(cur_, id);
        paint_head(to_kit(tone::card(cur_)), t.view(), id.view(), true, false);
        action_.init(c, kDY + 8, 64);
    }
    if (confirm_until_ != 0 && int32_t(now_ms - confirm_until_) >= 0) confirm_until_ = 0;   // the window closed
    if (confirm_until_ != 0) {
        const int32_t left = std::max<int32_t>(0, static_cast<int32_t>(confirm_until_ - now_ms));
        const int permille = std::clamp<int>(left * 1000 / static_cast<int32_t>(Ui::kConfirmWindowMs), 0, 1000);
        StrBuf<24> sub;
        sub.put(K2_P("closes in ")).put_u32(static_cast<uint32_t>((left + 999) / 1000)).put_char('s');
        action_.draw_armed(K2_PSV("CONFIRM"), sub.view(), permille);
    } else {
        uint16_t g[rc::kMaxLists];
        const std::size_t lists = n_ > 0 ? rc::hw::group(nums_[idx_], g) : 1;   // the shown list is the one that goes
        action_.draw_idle(K2_PSV("DELETE"), lists > 1 ? K2_PSV("Only this list is lost") : K2_PSV("History is lost for good"));
    }
}

}  // namespace k2
