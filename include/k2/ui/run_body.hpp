// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Running body and the Waiting panel the charger test and PD Spec share (run_layout.hpp, UI_SYSTEM 5.16 "Live run" and
// "Wait"): the keys and rules, the Step and Window rows, the Error text and the window bar's model on Running; the VBUS hero,
// the CC / D+ / D- line cells, the give-up bar and the checklist on Waiting. The pages keep their own strips, heroes' pacing,
// cells and footers.
#pragma once
#include <cstdint>
#include <string_view>

#include "k2/ui/kit.hpp"
#include "k2/ui/run_layout.hpp"
#include "k2/ui/run_view.hpp"

namespace k2 {
struct UiContext;
}

namespace k2::runbody {

// ---- Running ----
// The run strip (Running, the charger test's and PD Spec's Results): "done/total" at x6, then the counters pass / caution / fail /
// skip, each a 12 px verdict glyph and its count (dim at 0; the amber caution slot only when non-zero), where runview::strip_layout
// puts them. The clock, when there is one, is the caller's.
struct StripIn {
    unsigned done = 0, total = 0;
    unsigned n[runview::kStripSlots] = {};          // pass, caution, fail, skip
    kit::Verdict mid_v = kit::Verdict::Partial;     // the caution slot's glyph: Partial (charger test), Noted (PD Spec)
};
inline constexpr int16_t kStripH = 18;
inline constexpr int kStripPx = 208 * kStripH + 900;
uint32_t strip_sig(const StripIn &s, const runview::Strip &sl);
void paint_strip(const Surface &c, int16_t y, const StripIn &s, const runview::Strip &sl);
// The keys (font 12, kDim at x6) and the three rules: once per laid stage.
void lay(const Surface &c);
inline constexpr int kLayPx = 208 * 4 + 5 * 6 * 6 * 12;
// The Step row: `words` in font 16 (font 12 when long), an offer kind's badge first (kind 0: none).
uint32_t step_sig(std::string_view words, uint8_t kind);
inline constexpr int step_px(uint8_t kind) { return runlay::kValueW * 16 + (kind ? kit::kBadgeW * kit::kBadgeH : 0); }
void paint_step(const Surface &c, std::string_view words, uint8_t kind);
// The Window row (min ... set ... max) and the Error text, judged against `b` (offsets: PPS / AVS bounds as +- the set).
struct Window {
    runview::Bounds bd;
    uint16_t lo_ink = 0, hi_ink = 0;
    StrBuf<16> err;
    uint16_t err_ink = 0;
    bool out = false;   // judged outside: the needle and the crossed bound turn red
    uint32_t sig = 0;   // of the Window row (bounds, set, inks)
};
void window_of(Window &w, int target_mv, const charger_test::PassBand &b, bool offsets, bool judged, int vbus_mv);
inline constexpr int kWindowPx = runlay::kValueW * 16;
void paint_window(const Surface &c, const Window &w);
// The bar's model of a fixed row, a sweep point or a range (no target): the band and the target's kFocus tick.
kit::BarModel bar_model(const runview::Scale &s, const charger_test::PassBand &b, int target_mv);

// ---- Waiting ----
inline constexpr int kWaitSigs = 10;   // the panel's signatures in the page's array: hero, its colour, 4 lines, bar, 3 checks
struct WaitIn {
    uint32_t left_ms = 0, total_ms = 1;   // the give-up clock
    bool done[3] = {};                    // Rd presented, VBUS up, Source caps
    uint8_t rd_line = 0;                  // 1 / 2: the line the Rd sits on (the first row names it), else 0
};
// The fixed parts: the VBUS overline, the line cells' tags and rules.
void lay_wait(const Surface &c);
inline constexpr int kLayWaitPx = 1600;
// Paints what changed under the page budget (ctx.budget); false when the budget stopped it (the rest waits for the next tick).
bool paint_wait(const UiContext &ctx, Field &hero, uint32_t *sig, const WaitIn &in);
// A CC line's reading as Waiting words it (the Rp ladder of a source's pull-up; "open" = no pull-up or above it).
std::string_view cc_word(int mv);

}  // namespace k2::runbody
