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
#include "k2/pdspec/result.hpp"
#include "k2/twin/present.hpp"
#include "k2/core/log.hpp"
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

// The open card: a 36 px head, then the verdict grid from kDY (cards_grid) down to the footer; the PD SPEC section adds its seen line.
constexpr int16_t kDY = 60;
constexpr int16_t kSeenH = 14;   // the PD SPEC section's seen line (font 12) between the head and its grid

struct Sel { bool range; unsigned idx; };       // range: index into Card::range, else the ct::Group number

// A step-less card's legacy groups in the Results' display order (result_layout display_rank, user 2026-12-10): QC, UFCS, then the
// vendor modes FCP, SCP, AFC, the VOOC family, VIVO.
constexpr uint8_t kGroupOrder[] = {1, 2, 3, 10, 5, 6, 4, 7, 8, 9, 11};
static_assert(std::size(kGroupOrder) == rc::kGroups - 1, "every legacy group once");

Sel sel_at(const rc::Card &c, int row) {
    if (row <= 0) return {false, 0};
    if (row <= int(c.n_ranges)) return {true, unsigned(row - 1)};
    int k = row - 1 - int(c.n_ranges);
    for (const unsigned g : kGroupOrder) {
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
// "Abc def" from "abc def" (a reason word list in lower case): the first letter of what was put since `at` goes up.
void cap_from(StrBufBase &s, std::size_t at) {
    if (at >= s.size()) return;
    char *const p = const_cast<char *>(s.c_str()) + at;
    if (*p >= 'a' && *p <= 'z') *p = char(*p - 'a' + 'A');
}
// The vendor of the card's VID (the USB-IF registrant's short name), else "VVVV:PPPP"; nothing without a real VID.
void put_vendor(StrBufBase &out, const rc::Card &c) {
    if (!pd::real_vid(c.id.vid)) return;
    const pd::VendorName vn = pd::vendor_find(c.id.vid);
    if (!vn.empty()) out.put(vn.view());
    else out.put_hex(c.id.vid, 4).put_char(':').put_hex(c.id.pid, 4);
}
bool toast_fits(std::size_t cells) { return cells <= std::size_t(kToastCells); }
// A reason longer than a toast keeps its lead clause ("No answer to either wake, unloaded" -> "No answer to either wake"), else its
// first words: whole words, never a cut one.
void clause_fit(StrBufBase &s) {
    while (!toast_fits(s.size())) {
        const std::string_view v = s.view().substr(0, std::size_t(kToastCells) + 1);
        std::size_t at = v.find_last_of(",;(");
        if (at == std::string_view::npos || at == 0) at = v.rfind(' ');
        if (at == std::string_view::npos || at == 0) { s.truncate(uint16_t(kToastCells)); return; }
        while (at > 0 && s.view()[at - 1] == ' ') --at;
        s.truncate(uint16_t(at));
    }
}
FooterTone verdict_tone(kit::Verdict v) {
    return v == kit::Verdict::Pass ? FooterTone::Ok : v == kit::Verdict::Fail ? FooterTone::Error
         : v == kit::Verdict::Partial ? FooterTone::Caution : FooterTone::Info;
}

}  // namespace

// ---- text ---------------------------------------------------------------------------------------

void cards_title_text(const rc::Card &c, StrBuf<32> &out) {
    if (c.name[0] && !c.name_auto) { out.put(c.name); return; }
    const std::size_t at = out.size();
    // An auto name (the brand or the charger's own maker text, then its PDP) stays; an old "VID xxxx 65W" one is rebuilt from the ids.
    if (c.name[0] && std::strncmp(c.name, "VID ", 4) != 0) {   // k2-plain: compared
        out.put(c.name);
    } else {
        put_vendor(out, c);
        if (c.id.pdp_w) {
            if (out.size() > at) out.put_char(' ');
            out.put_u32(c.id.pdp_w).put_char('W');
        }
    }
    if (out.size() == at) out.put(K2_P("Charger"));
    out.put(" N").put_u32(c.card_no);
}

// The Library's name of one list of a charger that has several: the lists share the card's name, so a user-named one adds its card
// number ("Desk brick N4"); an auto name reads "Anker 65W N4" already.
void cards_list_title_text(const rc::Card &c, bool multi, StrBuf<32> &out) {
    cards_title_text(c, out);
    if (multi && c.name[0] && !c.name_auto) out.put(" N").put_u32(c.card_no);
}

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

// A card holds test results when a group or range was judged (a card a PD Spec run made has none).
bool cards_has_test(const rc::Card &c) {
    const tone::Counts n = tone::counts(c);
    return n.pass || n.partial || n.fail;
}

void cards_spec_counts(const std::uint8_t *w, std::size_t len, unsigned (&n)[3]) {
    n[0] = n[1] = n[2] = 0;
    for (std::size_t i = 0, e = specsec::wire_cells(w, len); i < e; ++i) {
        switch (specsec::cell_raw(w, len, i).verdict()) {
        case pdspec::Verdict::Pass: ++n[0]; break;
        case pdspec::Verdict::Fail: ++n[1]; break;
        case pdspec::Verdict::Skip: ++n[2]; break;
        default: break;
        }
    }
}

unsigned cards_spec_unverified(const std::uint8_t *w, std::size_t len) {
    unsigned n = 0;
    for (std::size_t i = 0, e = specsec::wire_cells(w, len); i < e; ++i) n += specsec::cell_raw(w, len, i).verdict() == pdspec::Verdict::Unverified;
    return n;
}

// The two list-row icons, T (charger test) then S (PD Spec): grey = that kind never ran on the card, red any fail, amber any
// caution (a capped test row; a spec check left unverified), else green. Skips alone never make one amber.
void cards_tail_icons(const rc::Card &c, const std::uint8_t *spec_wire, std::size_t spec_len, std::uint8_t (&icon)[2]) {
    icon[0] = icon[1] = std::uint8_t(kit::Verdict::None);
    if (cards_has_test(c)) {
        const tone::Counts n = tone::counts(c);
        icon[0] = std::uint8_t(n.fail ? kit::Verdict::Fail : n.partial ? kit::Verdict::Partial : kit::Verdict::Pass);
    }
    if (spec_wire) {
        unsigned n[3];
        cards_spec_counts(spec_wire, spec_len, n);
        icon[1] = std::uint8_t(n[1] ? kit::Verdict::Fail : cards_spec_unverified(spec_wire, spec_len) ? kit::Verdict::Partial : kit::Verdict::Pass);
    }
}

// The focused row's note: "Scan 3/6 pass, spec 30/37" (the protocol scan, then PD Spec: what passed of what ran; a missing side is left
// out, the other leads). test / spec: {passed, ran}, or null for a side that never ran.
static void put_tally(const unsigned (*test)[2], const unsigned (*spec)[2], StrBuf<32> &out) {
    if (test) out.put(K2_P("Scan ")).put_u32(std::min((*test)[0], 99u)).put_char('/').put_u32(std::min((*test)[1], 99u)).put(K2_P(" pass"));
    if (spec) {
        const bool lead = !out.size();
        out.put(lead ? K2_P("Spec ") : K2_P(", spec ")).put_u32(std::min((*spec)[0], 99u)).put_char('/').put_u32(std::min((*spec)[1], 99u));
        if (lead) out.put(K2_P(" pass"));
    }
}

static void test_tally(const rc::Card &c, unsigned (&n)[2]) {
    const tone::Counts t = tone::counts(c);
    n[0] = unsigned(t.pass) + unsigned(t.partial);   // a caution passed its level
    n[1] = n[0] + unsigned(t.fail);
}

void cards_seen_text(const rc::RunSeen *seen, uint16_t now_boots, uint32_t now_uptime_s, StrBuf<32> &out) {
    if (!seen) { out.put(K2_P("Full run not kept")); return; }
    if (seen->times <= 1) { out.put(K2_P("Seen once")); return; }
    out.put(K2_P("Seen ")).put_u32(seen->times).put(K2_P("x, last "));
    const uint16_t boots = static_cast<uint16_t>(now_boots - seen->boots);
    if (boots == 0) {   // this boot: the age from the uptimes (a stamp ahead of now reads as fresh)
        const uint32_t s = now_uptime_s > seen->uptime_s ? now_uptime_s - seen->uptime_s : 0;
        if (s < 60) out.put(K2_P("<1m"));
        else if (s < 3600) out.put_u32(s / 60).put_char('m');
        else out.put_u32(s / 3600).put_char('h');
        out.put(K2_P(" ago"));
    } else if (boots > 99) {
        out.put(K2_P(">99 boots ago"));
    } else {
        out.put_u32(boots).put(boots == 1 ? K2_P(" boot ago") : K2_P(" boots ago"));
    }
}

void cards_tally_note_text(const rc::Card &c, const unsigned (*spec)[3], StrBuf<32> &out) {
    unsigned t[2], s[2];
    if (cards_has_test(c)) test_tally(c, t);
    if (spec) { s[0] = (*spec)[0]; s[1] = (*spec)[0] + (*spec)[1]; }
    put_tally(cards_has_test(c) ? &t : nullptr, spec ? &s : nullptr, out);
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

void cards_id_text(const rc::Card &c, StrBuf<32> &out) {
    if (c.id.pdp_w) out.put_u32(c.id.pdp_w).put_char('W');
    const std::size_t at = out.size();
    if (at) out.put("  ");
    const std::size_t v = out.size();
    put_vendor(out, c);
    if (out.size() == v) out.truncate(uint16_t(at));
    if (!out.size()) out.put(K2_P("No PD identity"));
}

// ---- notes: the facts that are not a protocol's result -----------------------------------------------------------------

bool cards_avs_late(const rc::Card &c) {
    unsigned pps = 0, avs = 0;
    for (unsigned i = 0; i < c.n_ranges && i < c.range.size(); ++i) {
        const rc::Range &r = c.range[i];
        if (r.alg == unsigned(charger_test::Algorithm::Pps)) pps = pps && pps < r.pos ? pps : r.pos;
        else if (r.alg == unsigned(charger_test::Algorithm::SprAvs) && r.pos > avs) avs = r.pos;
    }
    return pdspec::avs_follows_pps(pps, avs);
}

void cards_notes(bool mi, CardNotes &out, std::span<const std::uint8_t> prov, bool avs_late) {
    out.n = 0;
    if (mi) out.kind[out.n++] = NoteKind::Mi;
    if (avs_late) out.kind[out.n++] = NoteKind::Order;
    provenance::Prov p;
    if (!prov.empty() && provenance::decode(prov, p)) {
        std::memcpy(out.prov.data(), &prov[1], 11);       // flags, version, iteration, hash
        std::memcpy(out.prov.data() + 11, &prov[24], 4);  // max A, max V, speed, built-in id
        out.kind[out.n++] = NoteKind::Firmware;
        out.kind[out.n++] = NoteKind::Cable;
    }
}

bool cards_note_prov(const CardNotes &n, provenance::Prov &p) {
    std::array<std::uint8_t, provenance::kBytes> r{};
    r[0] = provenance::kVersion;
    std::memcpy(&r[1], n.prov.data(), 11);
    std::memcpy(&r[24], n.prov.data() + 11, 4);
    return provenance::decode(r, p);
}

std::string_view cards_note_label(NoteKind k) {
    switch (k) {
    case NoteKind::Mi: return K2_PSV("Xiaomi");
    case NoteKind::Firmware: return K2_PSV("Firmware");
    case NoteKind::Cable: return K2_PSV("Cable");
    case NoteKind::Order: return K2_PSV("Order");
    }
    return {};
}

namespace {
// The card's Xiaomi section, parsed from its Deep block under a lease of its own (the block lives in the arena at kExtOff);
// a held arena reads as no section, as the card reads do.
rc::deep::MiSection read_card_mi(std::uint16_t card_no) {
    if (scratch::held()) {
        K2LOG("[CARD] Xiaomi section not read: scratch held by %s\n", scratch::owner() ? scratch::owner() : "?");
        return rc::deep::read_mi({});
    }
    const scratch::Lease lease(K2_P("card.mi"));
    return rc::deep::read_mi(rc::hw::ext(card_no));
}
bool mi_done(const rc::deep::MiSection &m) { return m.chain == mi_unlock::kCodeVerified || m.chain == mi_unlock::kCodeFinished; }
kit::Verdict mi_mode_verdict(const rc::deep::MiMode &m) {
    const auto v = static_cast<charger_test::Verdict>(m.verdict);
    return v == charger_test::Verdict::Pass ? kit::Verdict::Pass : v == charger_test::Verdict::Fail ? kit::Verdict::Fail : kit::Verdict::Skip;
}
}  // namespace

// ---- toasts: what OK on a row says (host-tested: at most kToastCells, every form) ---------------------------------------

FooterTone cards_range_toast(const rc::Card &c, unsigned i, StrBuf<48> &out) {
    out.clear();
    if (i >= c.n_ranges) return FooterTone::Info;
    const rc::Range &r = c.range[i];
    const kit::Verdict v = to_kit(tone::range(c, r));
    StrBuf<32> span;
    cards_range_text(r, span);
    if (tone::folded(c, r)) {   // "Folds to 19.4V above 19.9V"
        StrBuf<32> f;
        cards_fold_text(c, r, f);
        out.put(f.view());
        cap_from(out, 0);
        return FooterTone::Caution;
    }
    if (tone::deviates(c, r)) { out.put(K2_P("Sweep off >100mV on ")).put(span.view()); return FooterTone::Caution; }
    if (r.fail_dv && r.max_dv && tone::capped(c)) { out.put(K2_P("Caps at ")); put_volts(out, r.max_dv); out.put(K2_P(" of ")); }
    else if (r.fail_dv) { out.put(K2_P("Failed at ")); put_volts(out, r.fail_dv); out.put(K2_P(" of ")); }
    else if (r.max_dv) { put_volts(out, r.max_dv); out.put(K2_P(" max of ")); }
    else if (tone::range(c, r) == tone::Tone::Pass || c.level == charger_test::Level::Light) out.put(K2_P("Advertised "));
    else out.put(K2_P("Not run: "));
    out.put(span.view());
    StrBuf<8> a;
    cards_amps_text(r.ma, a);
    if (a.size() && toast_fits(out.size() + 1u + a.size())) out.put_char(' ').put(a.view());
    return verdict_tone(v);
}

FooterTone cards_group_toast(const rc::Card &c, unsigned g, StrBuf<48> &out) {
    out.clear();
    if (g >= rc::kGroups) return FooterTone::Info;
    const rc::GroupResult &r = c.group[g];
    const kit::Verdict v = to_kit(tone::group(c, g));
    const FooterTone tn = verdict_tone(v);
    const unsigned top = rc::detail::dv_round(r.max_mv), fail = rc::detail::dv_round(r.fail_mv);
    if (rc::group_handshake_ok(r)) { out.put(K2_P("Handshake ok at 5V")); return tn; }
    if (rc::group_detected(r)) { out.put(K2_P("Detected at 5V")); return tn; }
    // The cause, for a fail or skip of the group's own levels (a PD group that failed only through a range reads as passed).
    const bool own = (r.verdict == rc::GV::Fail || r.verdict == rc::GV::Skip) && !(g == 0 && tone::fixed_ok_despite_group(c));
    if (own) {
        StrBuf<48> why;
        why.put(rc::group_why(g, r));
        if (!why.size()) why.put(r.verdict == rc::GV::Fail ? K2_P("failed") : K2_P("skipped"));
        if (top) {   // answered, then a higher level failed: "12V max, failed at 20V", else the reason
            put_volts(out, top);
            out.put(K2_P(" max"));
            if (fail) { out.put(K2_P(", failed at ")); put_volts(out, fail); }
            return tn;
        }
        if (fail) {   // "20V: no PS_RDY", else the words alone
            put_volts(out, fail);
            out.put(": ").put(why.view());
            if (toast_fits(out.size())) return tn;
            out.clear();
        }
        out.put(why.view());
        cap_from(out, 0);
        clause_fit(out);
        return tn;
    }
    // The UFCS modes the charger advertises ("5-20V 3A, 5-11V 4A"), as many as fit.
    if (g == unsigned(charger_test::Group::Ufcs) && rc::ufcs_modes(c)) {
        for (unsigned i = 0, n = rc::ufcs_modes(c); i < n; ++i) {
            const auto t = step_label::range(c.ufcs[i].lo_dv * 100u, c.ufcs[i].hi_dv * 100u, c.ufcs[i].ma);
            if (!toast_fits(out.size() + (i ? 2u : 0u) + t.view().size())) break;
            if (i) out.put(", ");
            out.put(t.view());
        }
        return tn;
    }
    if (g == 0 && c.level == charger_test::Level::Light && !top) { out.put(K2_P("Advertised")); return tn; }
    if (top) {
        out.put(K2_P("Max "));
        put_volts(out, top);
        StrBuf<8> a;
        if (g == 0) cards_amps_text(c.pd_ma, a);
        if (a.size()) out.put(K2_P(" at ")).put(a.view());
        return tn;
    }
    out.put(r.verdict == rc::GV::Pass ? "Pass" : K2_P("Not run"));
    return tn;
}

FooterTone cards_note_toast(NoteKind k, const rc::deep::MiSection &mi, StrBuf<48> &out, const provenance::Prov *prov) {
    out.clear();
    char t[48];
    switch (k) {
    case NoteKind::Firmware:   // "Made with 1.4.2-3-abcd1234", the build alone when both do not fit, the short form past that
        if (prov) {
            std::size_t n = provenance::fw_long(prov->fw, t, sizeof t);
            if (!toast_fits(n)) n = provenance::fw_short(prov->fw, t, sizeof t);
            if (toast_fits(n + 10u)) out.put(K2_P("Made with "));
            out.put(std::string_view(t, n));
        }
        return FooterTone::Info;
    case NoteKind::Cable:      // "Cable 5A 50V EPR", "Cable Spoof Xiaomi 6A"
        if (prov) {
            const std::size_t n = provenance::cable_short(*prov, t, sizeof t);
            if (toast_fits(n + 6u)) out.put(K2_P("Cable "));
            out.put(std::string_view(t, n));
        }
        return FooterTone::Info;
    case NoteKind::Order:      // the twin page's short caution, one string
        out.put(twin::present::avs_late_text(true));
        return FooterTone::Caution;
    case NoteKind::Mi: {
        out.put(K2_P("Xiaomi "));
        if (!mi_done(mi)) { out.put(mi_unlock::chain_text(mi.chain).view()); return FooterTone::Caution; }
        if (!mi.n) { out.put(K2_P("done, no new modes")); return FooterTone::Info; }
        unsigned pass = 0, fail = 0;
        StrBuf<64> w;   // every mode's words; four of them do not fit a toast
        w.put(out.view());
        for (unsigned i = 0; i < mi.n; ++i) {
            const kit::Verdict v = mi_mode_verdict(mi.mode[i]);
            pass += v == kit::Verdict::Pass;
            fail += v == kit::Verdict::Fail;
            if (i) w.put(", ");
            w.put_u32(rc::deep::mi_watts(mi.mode[i])).put_char('W').put_char(' ');
            w.put(v == kit::Verdict::Pass ? "pass" : v == kit::Verdict::Fail ? "fail" : "skip");
        }
        if (toast_fits(w.size())) { out.clear(); out.put(w.view()); }
        else {   // the counts
            out.clear();
            out.put(K2_P("Xiaomi ")).put_u32(mi.n).put(K2_P(" modes, ")).put_u32(pass).put(K2_P(" pass"));
            if (fail) out.put(", ").put_u32(fail).put(K2_P(" fail"));
        }
        return fail ? FooterTone::Error : pass ? FooterTone::Ok : FooterTone::Info;
    }
    }
    return FooterTone::Info;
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
int base_units(const rc::Card &c) { return 1 + int(c.n_ranges) + legacy_count(c); }   // PD, ranges, legacy; then the notes
// The room of cell i of a line of n (the kit's own geometry).
int16_t cell_room(int16_t width, int n, int i) { return kit::result_cell_rect(Surface{0, 0, width, 0}, 0, 24, n, i).w; }
int cell_need(const GridCell &g) { return text_width(kSmall, g.label) + 4; }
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
    for (int i = 1; i < n; ++i) {
        for (int j = i; j > 0 && items[j].dv < items[j - 1].dv; --j) {
            const Item tmp = items[j];
            items[j] = items[j - 1];
            items[j - 1] = tmp;
        }
    }
    for (int i = 0; i < n; ++i) b.add_dv(items[i].v, items[i].dv);
    if (n) return;
    const tone::Tone t = tone::group(c, 0);
    if (t == tone::Tone::Pass) b.add(tone_verdict(t), K2_PSV("advertised"));   // a Light run lists the PD offer, nothing measured
    else b.add_word(t == tone::Tone::Fail ? kit::Verdict::Fail : kit::Verdict::None, rc::group_why(0, r), t == tone::Tone::Fail ? "fail" : "skip");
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
    // The card keeps no sweep verdict: a failed range lends the mark its own tone (never a green beside red), a fold or deviation is
    // amber, else green.
    if (i < c.sweep.size() && c.sweep[i] != rc::Card::SweepSum{})
        cell->sweep = r.fail_dv ? tone_verdict(t) : tone::caution(c, r) ? kit::Verdict::Partial : kit::Verdict::Pass;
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
    const bool vooc = rc::vooc_group(g);   // no voltage asked (detection only): the unit's word, never "5V"
    if (r.verdict == rc::GV::Pass) {
        if (vooc) b.add(tone_verdict(t), rc::group_word(g));
        else if (top) b.add_dv(tone_verdict(t), top);
        else b.add(tone_verdict(t), "pass");
        return;
    }
    if (r.verdict == rc::GV::Fail && top && vooc) { b.add(kit::Verdict::Fail, rc::group_word(g)); return; }
    if (r.verdict == rc::GV::Fail && top) {   // answered, then a higher level failed
        b.add_dv(kit::Verdict::Pass, top);
        if (fail) b.add_dv(kit::Verdict::Fail, fail);
        else b.add(kit::Verdict::Fail, "fail");
        return;
    }
    // Never answered (a fail with nothing passing: the Results' "no reply"), or skipped: grey, the reason.
    if (t == tone::Tone::Skip && r.verdict == rc::GV::Fail) { b.add(kit::Verdict::None, K2_PSV("no reply")); return; }
    b.add_word(t == tone::Tone::Fail ? kit::Verdict::Fail : kit::Verdict::None, rc::group_why(g, r), t == tone::Tone::Fail ? "fail" : "skip");
}

// A note's cells: one word, or a Xiaomi mode each ("55W" passed, failed or skipped).
int note_cells(GridBuild &b, NoteKind k, const rc::deep::MiSection &mi) {
    switch (k) {
    case NoteKind::Firmware: case NoteKind::Cable: break;   // the caller holds the record
    case NoteKind::Order: b.add_word(kit::Verdict::Noted, pdspec::order_name(pdspec::kOrdAvsPps), K2_P("AVS late")); break;   // "AVS after PPS"
    case NoteKind::Mi:
        if (mi_done(mi) && mi.n) {
            for (unsigned i = 0; i < mi.n; ++i) {
                StrBuf<8> w;
                w.put_u32(rc::deep::mi_watts(mi.mode[i])).put_char('W');
                b.add(mi_mode_verdict(mi.mode[i]), w.view());
            }
        } else {
            b.add_word(kit::Verdict::None, mi_done(mi) ? K2_P("no new modes") : mi_unlock::chain_text(mi.chain).c_str(), K2_P("stopped"));
        }
        break;
    }
    return b.n;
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

std::string_view cards_unit_label(const rc::Card &c, const CardNotes &notes, int u) {
    if (u == 0) return K2_PSV("PD");
    if (u >= base_units(c)) return u - base_units(c) < notes.n ? cards_note_label(notes.kind[u - base_units(c)]) : std::string_view{};
    const Sel s = sel_at(c, u);
    return s.range ? rc::detail::alg_label(c.range[s.idx].alg) : rc::group_word(s.idx);
}

[[gnu::noinline]] int cards_unit_cells(const rc::Card &c, const CardNotes &notes, const rc::deep::MiSection &mi, int u, int16_t width,
                                       UnitCells &out) {
    GridBuild b{out, width};
    const int base = base_units(c);
    if (u == 0) {
        pd_cells(b, c);
    } else if (u >= base) {
        if (u - base >= notes.n) return 0;
        const NoteKind k = notes.kind[u - base];
        if (k == NoteKind::Firmware || k == NoteKind::Cable) {   // "1.4.2-3", "5A 50V EPR"
            provenance::Prov p;
            if (!cards_note_prov(notes, p)) return 0;
            char t[24];
            std::size_t n = k == NoteKind::Firmware ? provenance::fw_short(p.fw, t, sizeof t) : provenance::cable_short(p, t, sizeof t);
            if (text_width(kSmall, std::string_view(t, n)) + 4 > cell_room(width, 1, 0)) {   // a long spoof label: its rating, "Spoof 5A 20V"
                StrBuf<24> r;
                r.put(K2_P("Spoof"));
                if (p.max_a) r.put_char(' ').put_u32(p.max_a).put(K2_P("A ")).put_u32(p.max_v).put_char('V');
                n = std::min<std::size_t>(r.size(), sizeof t);
                std::memcpy(t, r.view().data(), n);
            }
            b.add(kit::Verdict::None, std::string_view(t, n));
        } else {
            note_cells(b, k, mi);
        }
    } else {
        const Sel s = sel_at(c, u);
        if (s.range) range_cells(b, c, s.idx);
        else legacy_cells(b, c, s.idx);
    }
    return b.n;
}

[[gnu::noinline]] void cards_grid(const rc::Card &c, const CardNotes &notes, const rc::deep::MiSection &mi, int16_t width, CardGrid &out) {
    out.lines = 0;
    const int base = base_units(c);
    out.units = uint8_t(base + notes.n);
    UnitCells cells;
    result_layout::Section prev = result_layout::Section::UsbPd;
    for (int u = 0; u < out.units; ++u) {
        bool section = u == 0 || u == base;   // PD opens the grid, the NOTES heading its own block
        if (u > int(c.n_ranges) && u < base) {   // a legacy protocol: a rule where the Results' section changes
            const result_layout::Section sec = result_layout::section_of(kGroupAlg[sel_at(c, u).idx]);
            section = sec != prev;
            prev = sec;
        }
        const int first = out.lines;
        lay_unit(out, cells, cards_unit_cells(c, notes, mi, u, width, cells), u, section, width);
        if (u == base && out.lines > first) out.line[first].heading = true;
    }
}

// ---- page ---------------------------------------------------------------------------------------

void CardsPage::refresh() {
    n_ = int(rc::hw::numbers_with_lists(nums_, multi_));   // every list of a charger is a row: a saved run's card is always there
    if (idx_ >= n_) idx_ = n_ > 0 ? n_ - 1 : 0;
    drop_caches();
}

void CardsPage::cur_title(StrBuf<32> &out) const { cards_list_title_text(cur_, (multi_ >> idx_) & 1u, out); }

void CardsPage::drop_caches() {
    rows_ok_ = false;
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
    return steps_n_ > 0 ? std::max<int>(int(compact_line_n_) + notes_.n, 1) : std::max<int>(grid_data_.units, 1);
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
    mi_ = read_card_mi(cur_.card_no);
    steps_clobbered_ = false;
    spec_no_ = 0;
    rows_ok_ = false;   // steps_ holds the list's row records until now
    steps_n_ = rc::hw::steps(cur_.card_no, steps_, &deep_);
    compact_line_n_ = 0;
    if (steps_n_ > 0) {
        result_layout::OemNotes oem;
        oem.headers = false;
        oem.deep = &deep_; oem.pdp_w = cur_.id.pdp_w;
        oem.one_wire = (cur_.cable.flags & rc::kCableGuardMask) >> rc::kCableGuardShift == rc::kCableGuardOneWire;
        compact_line_n_ = result_layout::build_compact(compact_, result_layout::kGridMetrics, compact_lines_,
                                                       std::span<const charger_test::Step>(steps_.data(), steps_n_), oem);
    }
    // The Xiaomi row of a card with steps is the steps' own unit; else the stored section is a note.
    std::array<std::uint8_t, rc::kSideProv> prov;
    const bool has_prov = rc::hw::prov_of(cur_.card_no, prov);
    cards_notes(steps_n_ == 0 && mi_.chain != 0, notes_, has_prov ? std::span<const std::uint8_t>(prov) : std::span<const std::uint8_t>{},
                cards_avs_late(cur_));
    if (steps_n_ == 0) cards_grid(cur_, notes_, mi_, ctx_.content.w, grid_data_);
}

// The shown card as a share record, then the share view.
void CardsPage::share_cur() {
    load_cur();
    StrBuf<32> title;
    cards_title_text(cur_, title);
    const std::size_t len = qrshare::records::card(cur_, ctx_.ui->share_buffer());
    if (scratch::held()) {   // no Deep block nor steps without the arena: the plain card, as before
        K2LOG("[SHARE] card without its Deep block and steps: scratch held by %s\n", scratch::owner() ? scratch::owner() : "?");
        ctx_.ui->open_share_busy(qrshare::Type::Card, qrshare::kSchemaCard, title.view(), len, ctx_.now);
        return;
    }
    {   // one lease: the Deep block (at kExtOff) and the steps blob (arena start), read only by stage_share()
        const scratch::Lease lease(K2_P("card.share"));
        const auto ext = rc::hw::ext(cur_.card_no);
        std::span<const std::uint8_t> blk;
        if (steps_n_ > 0) {
            const std::span<std::uint8_t> sbuf(scratch::arena(), rc::steps::kMaxBlob);
            blk = sbuf.first(rc::steps::encode(std::span<const charger_test::Step>(steps_.data(), steps_n_), sbuf, 0, &deep_));
        }
        ctx_.ui->stage_share(qrshare::Type::Card, qrshare::kSchemaCard, title.view(), len, ext, blk);
    }
    ctx_.ui->show_share(len, ctx_.now);
}

void CardsPage::enter() {
    idx_ = 0;
    row_ = 0;
    mode_ = Mode::List;
    from_spec_ = false;
    note_.clear();
    note_until_ = 0;
    refresh();
    from_ct_ = false;
    if (const uint16_t ct = take_ct_open_card(); ct != 0) {   // the charger test's "Last result": this card's results
        for (int i = 0; i < n_; ++i)
            if (nums_[i] == ct) { idx_ = i; row_ = 0; load_cur(); mode_ = Mode::Detail; from_ct_ = true; break; }
    }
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
    if (e.press == Press::Long && e.button == Button::Ok && (mode_ == Mode::Detail || mode_ == Mode::Spec)) {   // Share: the card as QR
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
        if (e.button == Button::Plus && row_ >= int(specsec::kToolCells) - 1) {   // down past the last check: Compat (then Delete)
            back_mode_ = Mode::Spec;
            mode_ = compat_stop() ? Mode::Compat : Mode::Delete;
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
        if (e.button == Button::Ok) {   // the check's value and limit, over the card head
            const int t = spectext::view_tool(row_);
            StrBuf<48> s;
            const specsec::Cell cell = spec_no_ ? specsec::get_cell(spec_w(), spec_n_, std::size_t(t)) : specsec::Cell{};
            const FooterTone tone = spectext::check_toast(static_cast<int>(specsec::kToolOrder[std::size_t(t)]), cell, s,
                                                          spec_no_ ? specsec::get_fails(spec_w(), spec_n_, std::size_t(t)) : spectext::kCellFails);
            ctx_.toast.show(tone, s.view(), ctx_.now, kToastDefaultMs, true);
            return true;
        }
        return false;
    case Mode::Detail:
        if (e.button == Button::Plus && row_ >= rows() - 1) {   // down past the last unit: the PD SPEC section, else Compat (then Delete)
            if (cur_has_spec_) {
                mode_ = Mode::Spec;
                row_ = 0;
            } else {
                back_mode_ = Mode::Detail;
                mode_ = compat_stop() ? Mode::Compat : Mode::Delete;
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
        if (e.button == Button::Ok) {   // the focused row's toast, over the card head
            StrBuf<48> s;
            const FooterTone tone = row_toast(s);
            if (s.size()) ctx_.toast.show(tone, s.view(), ctx_.now, kToastDefaultMs, true);
            return true;
        }
        if (e.button == Button::Back) {
            if (from_ct_) return false;   // BACK pops to the charger test's Review
            mode_ = Mode::List; painted_ = false; return true;
        }
        return false;
    case Mode::Compat:
        if (e.button == Button::Ok) {
#if K2_TWIN
            if (n_ > 0) ctx_.ui->open_compat(Ui::CompatSeed::source(nums_[idx_]), ctx_.now);
#endif
            return true;
        }
        if (e.button == Button::Plus) {
            mode_ = Mode::Delete;
            confirm_until_ = 0;
            painted_ = false;
            return true;
        }
        if (e.button == Button::Back || e.button == Button::Minus) {
            if (n_ > 0) load_cur();
            mode_ = n_ > 0 ? back_mode_ : Mode::List;
            painted_ = false;
            return true;
        }
        return true;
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
            from_spec_ = from_ct_ = false;
            note_.clear();
            note_.put(ok ? (more ? K2_P("List deleted") : K2_P("Card deleted")) : K2_P("Delete failed"));
            note_color_ = ok ? kOk : kError;
            note_until_ = ctx_.now + 2500;
            painted_ = false;
            return true;
        }
        if (armed) return true;   // any other key only disarms
        if (e.button == Button::Minus && compat_stop()) {
            mode_ = Mode::Compat;
            painted_ = false;
            return true;
        }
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
    case Mode::Spec:
        l = {{sl::Back, sl::Up, sl::ViewShare, sl::Dn}};
        break;
    case Mode::Compat:
        l = {{sl::Back, sl::Up, sl::Open, sl::Dn}};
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
        case Mode::Spec:    paint_spec(); break;
        case Mode::Compat:  paint_compat(true); break;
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
    else if (mode_ == Mode::Compat) paint_compat(false);
    painted_ = !(ctx_.budget && ctx_.budget->more);
}

void CardsPage::paint_empty() {
    const Surface &c = ctx_.content;
    // The body ground and the four constant lines in one pass; the table is width-checked at compile time.
    static constexpr std::string_view kEmptyTitle = K2_PSV("No report cards yet");
    static constexpr std::string_view kEmptyHint[3] = {K2_PSV("Finish either test and the K2"), K2_PSV("keeps one card per charger"),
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

// Row record flags (byte 2): the entry's card was read, it has test results, it has a PD Spec section.
static constexpr std::uint8_t kRowCard = 1, kRowTest = 2, kRowSpec = 4;

// One saved charger: the name, then the T and S icons at the right; the open row's note is the pass/fail/skip tallies.
// Everything comes from the row records (fill_rows): no store read per row or per cursor move.
void CardsPage::row_fn(void *self, int index, bool focused, kit::RowSpec &out) {
    CardsPage &p = *static_cast<CardsPage *>(self);
    out = kit::RowSpec{};
    if (index < 0 || index >= p.n_ || !p.fill_rows()) return;   // refused: draw nothing
    const std::uint8_t *r = p.row_rec(index);
    if (!(r[2] & kRowCard)) return;   // the store gave no card for this number
    out.tail_icons = true;
    out.tail_icon[0] = r[0];
    out.tail_icon[1] = r[1];
    out.data = true;
    out.text = reinterpret_cast<const char *>(r + 7);
    if (focused) {
        const unsigned t[2] = {r[3], r[4]}, s[2] = {r[5], r[6]};
        StrBuf<32> note;
        put_tally(r[2] & kRowTest ? &t : nullptr, r[2] & kRowSpec ? &s : nullptr, note);
        pg::stash_str(p.note_text_, sizeof p.note_text_, note.view());
        out.note = p.note_text_;
    }
}

// One pass over the store fills every row record (List mode only: the records share steps_ with the open card).
bool CardsPage::fill_rows() {
    check_gen();
    if (rows_ok_) return true;
    if (mode_ != Mode::List) return false;
    static_assert(sizeof(steps_) >= std::size_t(rc::kMaxCards) * kRowBytes, "the row records fit the open card's steps");
    std::memset(spec_w(), 0, std::size_t(n_) * kRowBytes);
    for (int i = 0; i < n_; ++i) row_rec(i)[0] = row_rec(i)[1] = std::uint8_t(kit::Verdict::None);   // never ran, until a visit says so
    steps_n_ = 0;   // steps_ is the rows' now: the open card reads its steps again
    compact_line_n_ = 0;
    spec_no_ = 0;
    steps_clobbered_ = true;
    if (!rc::hw::each_row(&CardsPage::row_visit, this)) return false;
    rows_ok_ = true;
    return true;
}

void CardsPage::row_visit(void *self, std::uint16_t no, const rc::Card *card, std::span<const std::uint8_t> spec) {
    CardsPage &p = *static_cast<CardsPage *>(self);
    int i = 0;
    while (i < p.n_ && p.nums_[i] != no) ++i;
    if (i == p.n_) return;   // not in the list (the card database changed since refresh())
    std::uint8_t *r = p.row_rec(i);
    if (card) {
        if (r[2] & kRowCard) return;   // a stale copy after the first: get() reads the first one too
        std::uint8_t icon[2];
        cards_tail_icons(*card, nullptr, 0, icon);
        r[0] = icon[0];
        r[2] |= kRowCard;
        if (cards_has_test(*card)) {
            unsigned t[2];
            test_tally(*card, t);
            r[2] |= kRowTest;
            r[3] = std::uint8_t(std::min(t[0], 99u));
            r[4] = std::uint8_t(std::min(t[1], 99u));
        }
        StrBuf<32> title;
        cards_list_title_text(*card, (p.multi_ >> i) & 1u, title);
        char fitted[kFitBuf];
        pg::stash_str(reinterpret_cast<char *>(r + 7), kRowText, fit_text_mid(kSmall, title.view(), kit::kTailIconX0 - 4 - kit::kMarkX, fitted));
        return;
    }
    if (r[2] & kRowSpec) return;
    // As cards_spec_counts / cards_tail_icons over the record in place: an older record's missing cells read pending.
    const std::size_t cells = specsec::wire_cells(spec.data(), spec.size());
    unsigned n[3] = {}, unverified = 0;
    for (std::size_t k = 0; k < cells; ++k) {
        switch (specsec::cell_raw(spec.data(), spec.size(), k).verdict()) {
        case pdspec::Verdict::Pass: ++n[0]; break;
        case pdspec::Verdict::Fail: ++n[1]; break;
        case pdspec::Verdict::Unverified: ++unverified; break;
        default: break;
        }
    }
    r[1] = std::uint8_t(n[1] ? kit::Verdict::Fail : unverified ? kit::Verdict::Partial : kit::Verdict::Pass);
    r[2] |= kRowSpec;
    r[5] = std::uint8_t(std::min(n[0], 99u));
    r[6] = std::uint8_t(std::min(n[0] + n[1], 99u));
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
void CardsPage::paint_head(kit::Verdict v, std::string_view title, std::string_view sub, bool title_data, bool sub_data, uint16_t sub_ink) {
    const Surface &c = ctx_.content;
    char fitted[kFitBuf];
    kit::draw_verdict(c, 8, 28, 12, 12, v, "", kBg);
    const int tbox = c.w - kit::kTextX - 8;
    if (title_data) gfx_text(c, kSmall, kit::kTextX, 26, fit_text_mid(kSmall, title, tbox, fitted), kText, kBg);
    else put_line(c, kSmall, kit::kTextX, 26, tbox, title, kText, kBg);
    if (sub_data) gfx_text(c, kLabelFont, 8, 44, fit_data(kLabelFont, sub, c.w - 16, fitted), sub_ink, kBg);
    else put_line(c, kLabelFont, 8, 44, c.w - 16, sub, sub_ink, kBg);
}

// One line of the open card's grid; when steps are stored, delegates to the shared Results grid painter.
void CardsPage::grid_row_fn(void *self, int index, kit::ResultRowSpec &out) {
    CardsPage &p = *static_cast<CardsPage *>(self);
    if (p.steps_n_ > 0 && index >= int(p.compact_line_n_)) {   // the NOTES rows under the steps' grid: one unit, one line each
        out = {};
        const int k = index - int(p.compact_line_n_);
        if (k >= p.notes_.n) return;
        const int u = base_units(p.cur_) + k;
        out.label = cards_unit_label(p.cur_, p.notes_, u);
        const int n = std::min<int>(cards_unit_cells(p.cur_, p.notes_, p.mi_, u, p.ctx_.content.w, p.cells_), kit::kResultMaxCells);
        for (int i = 0; i < n; ++i) out.cells[i] = {p.cells_[i].verdict, p.cells_[i].label, p.cells_[i].cur};
        out.n = uint8_t(n);
        out.section = k == 0;
        if (k == 0) out.heading = K2_PSV("NOTES");
        out.focus = index == p.row_;
        return;
    }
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
    if (ln.head) {
        out.label = cards_unit_label(p.cur_, p.notes_, ln.unit);
        out.label_kind = static_cast<uint8_t>(kit::kind_of_word(out.label));
    }
    const int n = cards_unit_cells(p.cur_, p.notes_, p.mi_, ln.unit, p.ctx_.content.w, p.cells_);
    for (int k = 0; k < ln.n && ln.first + k < n; ++k) {
        const GridCell &g = p.cells_[ln.first + k];
        out.cells[k] = {g.verdict, g.label, g.cur};
    }
    for (int k = 0; ln.head && k < n; ++k)   // the range's sweep: "PPS+S" on the unit's label, as the charger-test grid
        if (p.cells_[k].sweep != kit::Verdict::None) out.label_mark = p.cells_[k].sweep;
    out.n = ln.n;
    out.section = ln.section;
    if (ln.heading) out.heading = K2_PSV("NOTES");
    out.focus = ln.unit == p.row_;
}

// The focused unit's lines on screen (its first line kept when the unit is taller than the window), then the changed rows.
void CardsPage::paint_grid() {
    if (mode_ == Mode::Spec) {
        grid_.set_count(spectext::kPairRows);
        grid_.show(spectext::pair_pos(row_, false).row);
    } else if (steps_n_ > 0) {
        grid_.set_count(int(compact_line_n_) + notes_.n);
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
    StrBuf<32> t;
    cur_title(t);
    StrBuf<32> id;
    // A handover fault or reboot takes the line (user, 2026-12-10: the Results' warning, kError at the same place), over the PD SPEC
    // card's section header too: no other K2 screen says it.
    const char *warn = charger_test::handover_warning(cd.handover);
    if (warn) id.put(warn);
    else if (cur_has_spec_) id.put(K2_P("PROTOCOLS"));   // the protocol scan's section header (a card with a PD SPEC section too)
    else cards_id_text(cd, id);
    paint_head(to_kit(tone::card(cd)), t.view(), id.view(), true, !cur_has_spec_ && !warn, warn ? kError : kDim);   // a vendor name is data
    grid_.init(c, kDY, kFooterY, &CardsPage::grid_row_fn, this);   // every row dirty: the body was cleared
    grid_.pin_heading(false);
    paint_grid();
}

bool CardsPage::load_spec(uint16_t no) {
    if (spec_no_ == no) return true;
    spec_no_ = 0;
    steps_clobbered_ = true;
    steps_n_ = 0;
    rows_ok_ = false;
    static_assert(sizeof(steps_) >= rc::kMaxSpecStore);
    const std::size_t n = rc::hw::spec_blob(no, std::span<std::uint8_t>(spec_w(), rc::kMaxSpecStore));
    if (!specsec::wire_valid(spec_w(), n)) return false;
    spec_n_ = std::uint16_t(n);
    spec_no_ = no;
    spec_run_ = rc::hw::run_seen(no, spec_seen_);
    spec_now_ = rc::hw::context();
    return true;
}

// The open card has a section and no test results.
bool CardsPage::spec_only() {
    load_cur();
    return cur_has_spec_ && !cards_has_test(cur_);
}

// Two checks of the open card's section, as the tool's Results lists it (a section that cannot be read shows every check pending).
void CardsPage::spec_row_fn(void *self, int index, kit::ResultRowSpec &out) {
    CardsPage &p = *static_cast<CardsPage *>(self);
    out = {};
    spectext::pair_head(index, out);
    for (int h = 0; h < 2; h++) {
        const int v = spectext::pair_item(index, h, false);
        if (v < 0) return;
        const auto t = std::size_t(spectext::view_tool(v));   // grouped rows, the record's cells
        const specsec::Cell cell = p.spec_no_ ? specsec::get_cell(p.spec_w(), p.spec_n_, t) : specsec::Cell{};
        spectext::tool_unit(v, cell, v == p.row_, p.spec_text_[h], out, h, p.spec_no_ ? specsec::get_fails(p.spec_w(), p.spec_n_, t) : 0u);
    }
}

// The PD SPEC section: a verdict cell and the title, "PD SPEC" with the tally under them, then the checks two to a row (one ResultGrid).
void CardsPage::paint_spec() {
    const Surface &c = ctx_.content;
    if (nums_[idx_] != grid_no_) load_cur();   // not when the section holds the steps' room: load_cur would read them over it
    load_spec(cur_no_);
    // A held scratch arena (a screenshot's strips) refuses the read: draw nothing rather than "0P" with empty rows, and rebuild next tick.
    if (!spec_no_ && scratch::held()) { content_sig_ ^= 1u; return; }
    row_ = std::clamp(row_, 0, int(specsec::kToolCells) - 1);
    unsigned n[3] = {};
    if (spec_no_) cards_spec_counts(spec_w(), spec_n_, n);
    StrBuf<32> t;
    cur_title(t);
    StrBuf<32> sub;
    sub.put(K2_P("PD SPEC  ")).put_u32(n[0]).put_char('P');
    if (n[1]) sub.put_char(' ').put_u32(n[1]).put_char('F');
    if (n[2]) sub.put_char(' ').put_u32(n[2]).put_char('S');
    paint_head(to_kit(spec_tone(cur_, cards_has_test(cur_), n)), t.view(), sub.view(), true, false);
    StrBuf<32> seen;   // a fixed third head line on every card's section (static layout), the grid under it
    cards_seen_text(spec_no_ && spec_run_ ? &spec_seen_ : nullptr, std::uint16_t(spec_now_.boots), spec_now_.uptime_s, seen);
    put_line(c, kLabelFont, 8, kDY - 2, c.w - 16, seen.view(), kDim, kBg);
    grid_.init(c, kDY + kSeenH, kFooterY, &CardsPage::spec_row_fn, this);   // every row dirty: the body was cleared
    grid_.pin_heading(true);
    paint_grid();
}

// The focused row's toast: a protocol's result (a range, PD fixed or a legacy group, as the steps' grid maps its line to the card), or
// a note. Empty for a line with nothing to add (a section's words row).
namespace {
// The card's range (or, for the fixed levels, the PD group) a compact PD line's chips name. The RowTokens (about 600 B) live
// in this frame only, so row_toast's frame, and the toast builders under it, do not carry them.
[[gnu::noinline]] Sel pd_line_sel(const rc::Card &cd, const result_layout::CompactGrid &g, std::span<const charger_test::Step> steps,
                                  result_layout::CompactLine ln) {
    result_layout::RowTokens rt;
    result_layout::row_tokens(g, ln.row(), steps, {}, rt);
    for (int k = 0; k < ln.count(); ++k) {
        const auto &tk = rt.toks[static_cast<size_t>(ln.first() + k)];
        if (!tk.kind) continue;
        for (unsigned i = 0; i < cd.n_ranges && i < rc::kMaxRanges; ++i)
            if (cd.range[i].pos == tk.mv) return {true, i};
    }
    return {false, 0};
}
// A compact line no group stands for, in its own words: "Label: chip chip" (same RowTokens rule as pd_line_sel).
[[gnu::noinline]] void line_words(const result_layout::CompactGrid &g, std::span<const charger_test::Step> steps,
                                  result_layout::CompactLine ln, StrBuf<48> &s) {
    result_layout::RowTokens rt;
    result_layout::row_tokens(g, ln.row(), steps, {}, rt);
    s.put(result_layout::row_label(g, ln.row()));
    const char *sep = ": ";
    for (int k = 0; k < ln.count(); ++k) {
        const auto &tk = rt.toks[static_cast<size_t>(ln.first() + k)];
        if (!tk.text[0]) continue;
        s.put(sep);
        sep = " ";
        if (tk.kind) s.put(result_layout::kind_word(tk.kind)).put_char(' ');
        s.put(tk.text);
    }
    clause_fit(s);
}
}  // namespace

FooterTone CardsPage::row_toast(StrBuf<48> &s) {
    load_cur();
    const rc::Card &cd = cur_;
    const int base = base_units(cd);
    int note = -1;
    Sel sel{false, 0};
    bool any = true;
    int words = -1;   // a compact line no group stands for (facts, folded rows, the Xiaomi probe): its own words
    if (steps_n_ > 0) {
        if (row_ >= int(compact_line_n_)) {
            note = row_ - int(compact_line_n_);
        } else {
            const auto ln = compact_lines_[static_cast<size_t>(row_)];
            const auto &r = compact_.rows[ln.row()];
            any = false;
            words = row_;
            if (r.kind == result_layout::CompactKind::Pd) {   // a range's chip names its PDO position: the card's range at that position
                sel = pd_line_sel(cd, compact_, std::span<const charger_test::Step>(steps_.data(), steps_n_), ln);   // none: the fixed levels, the PD group
                any = true;
            } else if (r.kind == result_layout::CompactKind::Legacy || r.kind == result_layout::CompactKind::Levels ||
                       r.kind == result_layout::CompactKind::Word) {
                using A = charger_test::Algorithm;
                const A raw = static_cast<A>(r.algo);
                const A alg = raw == A::Qc2ClassB ? A::Qc2 : raw == A::Qc3ClassB ? A::Qc3
                            : (raw == A::SuperVooc || raw == A::SuperVooc65) ? A::Vooc : raw;
                for (unsigned g = 0; g < rc::kGroups && !any; ++g)
                    if (kGroupAlg[g] == alg) { sel = {false, g}; any = true; }
            }
        }
    } else if (row_ >= base) {
        note = row_ - base;
    } else {
        sel = sel_at(cd, row_);
    }
    s.clear();
    provenance::Prov pv;
    if (note >= 0) return note < notes_.n ? cards_note_toast(notes_.kind[note], mi_, s, cards_note_prov(notes_, pv) ? &pv : nullptr)
                                          : FooterTone::Info;
    if (!any && words >= 0) {
        const auto ln = compact_lines_[static_cast<size_t>(words)];
        if (compact_.rows[ln.row()].kind == result_layout::CompactKind::Probe && mi_.chain)
            return cards_note_toast(NoteKind::Mi, mi_, s);
        if (compact_.rows[ln.row()].kind == result_layout::CompactKind::Fact &&
            result_layout::fact_of(compact_.rows[ln.row()]) == result_layout::FactOf::Cable) {   // the cable reads in words
            bool flagged = false;
            s.put(result_layout::cable_note(deep_, cd.id.pdp_w, flagged));
            return flagged ? FooterTone::Caution : FooterTone::Info;
        }
        line_words(compact_, std::span<const charger_test::Step>(steps_.data(), steps_n_), ln, s);
        return FooterTone::Info;
    }
    if (!any) return FooterTone::Info;
    return sel.range ? cards_range_toast(cd, sel.idx, s) : cards_group_toast(cd, sel.idx, s);
}

// The open card's head for the stops past its last row: verdict, title, id.
void CardsPage::paint_card_head() {
    load_cur();
    StrBuf<32> t;
    cur_title(t);
    StrBuf<32> id;
    const char *warn = charger_test::handover_warning(cur_.handover);   // as paint_detail: the warning stays on every stop of the card
    if (warn) id.put(warn);
    else cards_id_text(cur_, id);
    paint_head(to_kit(tone::card(cur_)), t.view(), id.view(), true, !warn, warn ? kError : kDim);
}

bool CardsPage::compat_stop() const { return K2_TWIN && ctx_.ui->menu_room(); }

// The stop past the card's last row: the card's head, then one drill-in row (OK opens Compat with this card as the source).
void CardsPage::paint_compat(bool full) {
    const Surface &c = ctx_.content;
    if (full) {
        paint_card_head();
        ctx_.rows.init(c, kDY, [](void *, int, bool, kit::RowSpec &out) { out.text = K2_PSV("Compat"); out.chevron = true; }, nullptr);
        ctx_.rows.invalidate();
    }
    ctx_.rows.set_count(1);
    ctx_.rows.select(0);
    ctx_.rows.draw(ctx_.now, ctx_.budget);
}

// The page past the card's last row: the card's head, then the one thing OK can do here (the kit ActionCell).
void CardsPage::paint_delete(uint32_t now_ms, bool full) {
    const Surface &c = ctx_.content;
    if (full) {
        paint_card_head();
        action_.init(c, kDY + 8, 64);
    }
    if (confirm_until_ != 0 && int32_t(now_ms - confirm_until_) >= 0) confirm_until_ = 0;   // the window closed
    if (confirm_until_ != 0) {
        pg::draw_countdown(action_, K2_PSV("DELETE?"), confirm_until_, now_ms);
    } else {
        uint16_t g[rc::kMaxLists];
        const std::size_t lists = n_ > 0 ? rc::hw::group(nums_[idx_], g) : 1;   // the shown list is the one that goes
        action_.draw_idle(K2_PSV("DELETE"), lists > 1 ? K2_PSV("Only this list is lost") : K2_PSV("History is lost for good"));
    }
}

}  // namespace k2
