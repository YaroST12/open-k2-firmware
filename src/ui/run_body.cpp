// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/run_body.hpp"

#include <algorithm>

#include "k2/core/math_opt.hpp"
#include "k2/pd/pd.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/wait_plus.hpp"

namespace k2::runbody {

uint32_t strip_sig(const StripIn &s, const runview::Strip &sl) {
    uint32_t h = mix_u32(mix_u32(s.done, s.total), (uint32_t(sl.tier) << 16) | uint16_t(sl.clock_x));
    for (unsigned v : s.n) h = mix_u32(h, v);
    return mix_u32(h, static_cast<uint32_t>(s.mid_v)) | 1u;
}

void paint_strip(const Surface &c, int16_t y, const StripIn &s, const runview::Strip &sl) {
    gfx_fill(c, 0, y, c.w, kStripH, kBg);   // the clock's box too: a tier change moves it and changes its font
    StrBuf<16> t;
    t.put_u32(s.done).put_char('/').put_u32(s.total);
    gfx_text(c, sl.tier == 3 ? kLabelFont : kSmall, runlay::kMargin, static_cast<int16_t>(y + (sl.tier == 3 ? 3 : 0)), t.view(), kText, kBg);
    const kit::Verdict glyphs[runview::kStripSlots] = {kit::Verdict::Pass, s.mid_v, kit::Verdict::Fail, kit::Verdict::Skip};
    static constexpr uint16_t kInks[runview::kStripSlots] = {kOk, kCaution, kError, kDim};
    const Font &f = sl.tier ? kLabelFont : kSmall;
    for (int i = 0; i < runview::kStripSlots; ++i) {
        if (sl.glyph_x[i] < 0) continue;
        kit::draw_verdict(c, sl.glyph_x[i], static_cast<int16_t>(y + 2), 12, 12, glyphs[i], {}, kBg);
        t.clear();
        t.put_u32(s.n[i]);
        gfx_text(c, f, sl.num_x[i], static_cast<int16_t>(y + (sl.tier ? 3 : 0)), t.view(), s.n[i] ? kInks[i] : kDim, kBg);
    }
}

namespace {
constexpr const char *kKeys[] = {K2_P("Step"), K2_P("Phase"), "VBUS", K2_P("Window"), K2_P("Error")};
constexpr int16_t kKeyY[] = {runlay::kStepY + 3, runlay::kPhaseY + 3, runlay::kHeroY + 2, runlay::kSetY + 3, runlay::kErrY + 3};
static_assert(all_fit_p(kKeys, 6, runlay::kKeyCells * 6), "a Running key is wider than its column");
constexpr unsigned kStepBig = runlay::kStepBigCells;
constexpr std::string_view kChecks[3] = {K2_PSV("Rd presented"), K2_PSV("VBUS up"), K2_PSV("Source caps")};
static_assert(all_fit_p(kChecks, 8, 190), "a Waiting checklist item is wider than its row");
constexpr std::string_view kRdOn[2] = {K2_PSV("Rd on CC1"), K2_PSV("Rd on CC2")};   // the first row once the Rd sits on a line
static_assert(all_fit_p(kRdOn, 8, 190), "a Waiting checklist item is wider than its row");
constexpr int16_t kHeroRight = 170, kHeroTop = 34, kLineY0 = 86, kBarY = 138, kCheckY0 = 141;
constexpr uint8_t kHeroChars = 5, kLineCells = 7;   // "20.00V"; "Rp 1.5A"
bool admit(PaintBudget *b, int px) { return !b || b->admit(px); }
}  // namespace

void lay(const Surface &c) {
    for (int i = 0; i < static_cast<int>(std::size(kKeys)); ++i) gfx_text(c, kLabelFont, runlay::kLabelX, kKeyY[i], kKeys[i], kDim, kBg);
    gfx_fill(c, 0, runlay::kRule1Y, c.w, 1, kRule);
    gfx_fill(c, 0, runlay::kRule2Y, c.w, 1, kRule);
    gfx_fill(c, 0, runlay::kRule3Y, c.w, 2, kRule);
}

uint32_t step_sig(std::string_view words, uint8_t kind) { return mix_u32(pg::mix_str(words), kind) | 1u; }

void paint_step(const Surface &c, std::string_view words, uint8_t kind) {
    // the badge's cells lead the text: 4 in font 16, 5 in font 12
    const bool big = static_cast<unsigned>(text_cells(words)) + (kind ? kit::kKindCells : 0u) <= kStepBig;
    StrBuf<56> buf;
    if (kind)
        for (unsigned i = 0; i < kit::kKindCells + (big ? 0u : 1u); ++i) buf.put_char(' ');
    buf.put(words);
    const Font &f = big ? kSmall : kLabelFont;
    const kit::TextRun run{runlay::kValueX, static_cast<int16_t>(runlay::kStepY + (16 - f.height) / 2), &f, buf.view(), kText};
    kit::paint_texts(c, kit::Box{runlay::kValueX, runlay::kStepY, runlay::kValueW, 16}, &run, buf.empty() ? 0 : 1, kBg);
    if (kind) kit::draw_kind_at(c, f, run.x, run.y, 0, kit::OfferKind(kind), false, kBg);
}

void window_of(Window &w, int target_mv, const charger_test::PassBand &b, bool offsets, bool judged, int vbus_mv) {
    runview::put_bounds(w.bd, target_mv, b, offsets);
    const bool band = b.hi >= b.lo;
    judged = judged && band && vbus_mv >= 0;
    const int side = judged ? runview::side(vbus_mv, b) : 0;
    w.out = side != 0;
    w.lo_ink = side < 0 ? kError : kDim;
    w.hi_ink = side > 0 ? kError : kDim;
    w.err.clear();
    w.err_ink = kFaint;
    if (band && b.centred && target_mv > 0) {
        if (judged) {
            runview::put_err(w.err, vbus_mv - target_mv);
            w.err_ink = side ? kError : kOk;
        } else {
            w.err.put("\xce\x94");   // the error's mark alone: not judged yet
        }
    }
    const uint32_t s = mix_u32(mix_u32(pg::mix_str(w.bd.lo.view()), pg::mix_str(w.bd.set.view())), pg::mix_str(w.bd.hi.view()));
    w.sig = mix_u32(s, static_cast<uint32_t>(w.lo_ink) << 16 | w.hi_ink) | 1u;
}

void paint_window(const Surface &c, const Window &w) {
    constexpr int16_t x0 = runlay::kValueX, x1 = runlay::kValueEnd;
    const runview::Bounds &bd = w.bd;
    const int16_t hw = static_cast<int16_t>(text_width(kLabelFont, bd.hi.view()));
    const int16_t sw = static_cast<int16_t>(text_width(kSmall, bd.set.view()));
    kit::TextRun runs[3];
    int n = 0;
    if (!bd.lo.empty()) runs[n++] = {x0, runlay::kBoundY, &kLabelFont, bd.lo.view(), w.lo_ink};
    if (!bd.set.empty()) runs[n++] = {static_cast<int16_t>(x0 + (runlay::kValueW - sw) / 2), runlay::kSetY, &kSmall, bd.set.view(), kText};
    if (!bd.hi.empty()) runs[n++] = {static_cast<int16_t>(x1 - hw), runlay::kBoundY, &kLabelFont, bd.hi.view(), w.hi_ink};
    kit::paint_texts(c, kit::Box{x0, runlay::kSetY, runlay::kValueW, kSmall.height}, runs, n, kBg);
}

kit::BarModel bar_model(const runview::Scale &s, const charger_test::PassBand &b, int target_mv) {
    kit::BarModel m{};
    m.lo_mv = s.lo_mv;
    m.hi_mv = s.hi_mv;
    if (b.hi >= b.lo) {   // a range with no target (VOOC) is a band alone
        m.band_lo = b.lo;
        m.band_hi = b.hi;
        if (b.centred && target_mv > 0) {
            m.mv[0] = static_cast<uint16_t>(target_mv);
            m.ink[0] = kFocus;
            m.n = 1;
        }
    }
    return m;
}

std::string_view cc_word(int mv) {
    using namespace std::string_view_literals;
    if (mv < 0) return "n/a"sv;
    if (mv < 200) return "open"sv;
    if (mv < 660) return K2_PSV("Rp USB");
    if (mv < 1230) return K2_PSV("Rp 1.5A");
    if (mv < 2200) return K2_PSV("Rp 3A");
    return "open"sv;
}

void lay_wait(const Surface &c) {
    gfx_text(c, kLabelFont, 6, 26, "VBUS", kDim, kBg);
    gfx_fill(c, 0, kLineY0 - 2, c.w, 2, kRule);
    static constexpr std::string_view kTags[2][2] = {{"CC1", "CC2"}, {"D+", "D-"}};   // views: no strlen per label
    for (int i = 0; i < 2; ++i) {
        const int16_t y = static_cast<int16_t>(kLineY0 + i * 26);
        gfx_text(c, kSmall, 6, static_cast<int16_t>(y + 6), kTags[i][0], kDim, kBg);
        gfx_text(c, kSmall, 118, static_cast<int16_t>(y + 6), kTags[i][1], kDim, kBg);
        gfx_fill(c, 112, y, 1, 25, kRule);
        gfx_fill(c, 0, static_cast<int16_t>(y + 25), c.w, 1, kRule);
    }
}

bool paint_wait(const UiContext &ctx, Field &hero, uint32_t *sig, const WaitIn &in) {
    const Surface &c = ctx.content;
    PaintBudget *const pb = ctx.budget;
    const int32_t vbus = ctx.vbus_fast_mv;
    // VBUS: amber between 0.5 V and the start threshold, faint at 0
    const uint16_t color = vbus >= pd::kStartVbusMv ? kVolt : vbus > 500 ? kCaution : kFaint;
    StrBuf<12> s;
    if (vbus < 0) s.put("--");
    else s.put_fixed(vbus, 2);
    const uint32_t hsig = mix_u32(pg::mix_str(s.view()), color) | 1u;
    if (hsig != sig[0]) {
        const bool full = color != sig[1];
        if (!admit(pb, full ? 5000 : 2000)) return false;
        kit::draw_hero(c, hero, kit::HeroSpec{&kBig, kHeroRight, kHeroTop, kHeroChars, color, "V"}, s.view(), full);
        sig[0] = hsig;
        sig[1] = color;
    }
    // the lines: CC words (mV while + is held: the key is wired to the CC pins), D+ / D- volts once VBUS is up
    const auto &a = ctx.analog;
    const int vals[4] = {a ? a->cc1_mv : -1, a ? a->cc2_mv : -1, a ? a->dp_mv : -1, a ? a->dm_mv : -1};
    const bool dv = vbus >= pd::kStartVbusMv && a;
    for (int i = 0; i < 4; ++i) {
        std::string_view sv;
        uint16_t ink = kText;
        s.clear();
        if (i < 2) {
            if (ctx.plus_key && vals[i] >= 0) {
                s.put_u32(static_cast<uint32_t>(vals[i])).put("mV");
                sv = s.view();
            } else {
                sv = cc_word(vals[i]);
                if (vals[i] < 0 || waitplus::cc_open(vals[i])) ink = kFaint;
            }
        } else {
            if (dv) s.put_fixed(std::max(vals[i], 0), 2).put_char('V');
            else { s.put("n/a"); ink = kFaint; }
            sv = s.view();
        }
        const uint32_t ls = mix_u32(pg::mix_str(sv), ink) | 1u;
        if (ls == sig[2 + i]) continue;
        if (!admit(pb, kLineCells * kSmall.adv * kSmall.height)) return false;
        sig[2 + i] = ls;
        kit::text_cell(c, kSmall, static_cast<int16_t>((i & 1) ? 148 : 42), static_cast<int16_t>(i < 2 ? kLineY0 + 6 : kLineY0 + 32), kLineCells,
                       kit::CellAlign::Left, false, sv, ink);
    }
    // the give-up clock: a 2 px bar that drains over the wait
    const uint32_t total = in.total_ms ? in.total_ms : 1u;
    const int px = static_cast<int>(math::mul_div_u32(std::min(in.left_ms, total), static_cast<uint32_t>(c.w), total));
    const uint32_t bsig = mix_u32(static_cast<uint32_t>(px)) | 1u;
    if (bsig != sig[6] && admit(pb, c.w * 2)) {
        sig[6] = bsig;
        if (px > 0) gfx_fill(c, 0, kBarY, static_cast<int16_t>(px), 2, kDim);
        if (px < c.w) gfx_fill(c, static_cast<int16_t>(px), kBarY, static_cast<int16_t>(c.w - px), 2, kRule);
    }
    // the checklist; the first row names the line the Rd sits on once one is picked
    for (int i = 0; i < 3; ++i) {
        const uint32_t cs = (in.done[i] ? 2u : 1u) | (i == 0 ? uint32_t(in.rd_line & 3u) << 2 : 0u);
        if (cs == sig[7 + i]) continue;
        if (!admit(pb, static_cast<int>(c.w) * 26)) return false;
        sig[7 + i] = cs;
        const int16_t y = static_cast<int16_t>(kCheckY0 + i * 26);
        gfx_fill(c, 0, y, c.w, 25, kBg);
        kit::draw_verdict(c, 8, static_cast<int16_t>(y + 6), 14, 14, in.done[i] ? kit::Verdict::Pass : kit::Verdict::None, {}, kBg);
        gfx_text(c, kSmall, 28, static_cast<int16_t>(y + 5), i == 0 && (in.rd_line == 1 || in.rd_line == 2) ? kRdOn[in.rd_line - 1] : kChecks[i],
                 in.done[i] ? kText : kDim, kBg);
        gfx_fill(c, 0, static_cast<int16_t>(y + 25), c.w, 1, kRule);
    }
    return true;
}

}  // namespace k2::runbody
