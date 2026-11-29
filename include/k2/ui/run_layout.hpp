// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger-test Running view's layout in the 208 x 240 body ("ladder", lab runs/running-view/blank-lab.html concept 6b), as
// constants the page and its tests share. Under the run strip the body splits in two columns at a 1 px rule (x66):
//   Run strip : "done/total", the pass / fail / skip counters, the clock (y3), the progress bar as its rule (y22..24, 3 px).
//   Ladder    : x0..65, y28..237: a vertical volts axis zoomed on the step (kit::Ladder): the pass window as a bracket, the
//               target tick(s), the live VBUS needle, 12 px volt labels left of the scale.
//   Right     : x72..204: the step chip (y30..53), the phase word and the limit (y58), the VBUS hero (y74), a 2 px rule (y112),
//               min ... set ... max (y120), the error under the set (y140), a 2 px rule (y160), the unit's levels as verdict
//               cells (a ResultGrid on the column, y162..239: three 26 px rows).
// In the landscape rotations the 208 x 240 content is drawn into 240 x 208: a fill is stretched (13/15 in y), a glyph cell keeps
// its native height and only its origin moves. The boxes are listed with that flag and proven apart in both mappings below.
// The ladder paints in panel pixels (its own rows), so its 1 px rules survive the squeeze.
#pragma once
#include <cstdint>

namespace k2::runlay {

inline constexpr int16_t kW = 208, kH = 240;
// The Detail page's KvTable (not Running, shared with its tests): the value column from x76, 16 cells of font 16; a Reason that
// does not fit them reads in font 12 (21 cells, the step chip's rule), and every reason fits that (test_ui_no_truncation).
inline constexpr int16_t kDetailValueX = 76;
inline constexpr uint8_t kDetailValueCells = 16, kDetailSmallCells = 21;
inline constexpr int kDetailValuePx = kDetailValueCells * 8;   // font 16 advance
static_assert(kDetailSmallCells * 6 <= kDetailValuePx && kDetailValueX + kDetailValuePx <= kW, "the Detail value column: x76..203 in either font");
inline constexpr int16_t kStripY = 3, kBarY = 22, kBarH = 3;
inline constexpr int16_t kMargin = 6;   // the run strip's text keeps 6 px from the body's edges
// The column rule and the two columns.
inline constexpr int16_t kColRuleX = 66, kColRuleY = kBarY + kBarH;          // x66, y25 to the bottom edge
inline constexpr int16_t kLadderX = 0, kLadderY = 28, kLadderW = kColRuleX, kLadderH = kH - 2 - kLadderY;   // y28..237
inline constexpr int16_t kRightX = 72, kRightEnd = 204, kRightW = kRightEnd - kRightX;   // text x72..203
inline constexpr int16_t kSubX = kColRuleX + 1, kSubW = kW - kSubX;          // the right column's surface (rules, the cells)
inline constexpr int16_t kChipY = 30, kChipH = 24;                            // the step chip: a running cell, font 16 inside
inline constexpr int16_t kPhaseY = 58;                                        // the phase word left, the limit right (font 12)
inline constexpr int16_t kHeroY = 74, kHeroChars = 4, kHeroRight = kRightX + kHeroChars * 24;   // digits x72..167
inline constexpr int16_t kRule2Y = 112;
inline constexpr int16_t kSetY = kRule2Y + 8, kBoundY = kSetY + 3;           // set font 16 (y120), bounds font 12 (y123)
inline constexpr int16_t kErrY = kSetY + 20;                                  // the error, font 16, centred under the set (y140)
inline constexpr int16_t kRule3Y = kErrY + 20, kCellsY = kRule3Y + 2;        // y160, the cells y162..239
inline constexpr int16_t kSetCells = 6, kBoundCells = 6, kErrCells = 8;      // "+17.70" (a PPS hold asked down), "Δ-12.34V"
inline constexpr int16_t kLeaderGap = 3;                                      // px between a bound or the set and its leader
inline constexpr int16_t kTailCellsMax = 3;                                   // the hero's mV tail: "43" + "V" (20.043V)
inline constexpr int16_t kPhaseCells = 10, kLimitCells = 9;                   // "Charger ID", "3.25A max"

// The ladder's parts in native px from its box's left edge (kit::LadderGeom): the labels (font 12, five cells: "20.94"), then
// the scale column. The user tunes these (2026-11-27): the tick spans the green bracket, a long needle that never reads as a minus
// sign beside the hero.
inline constexpr int16_t kLadLabelX = 4, kLadScaleX = 34;
inline constexpr int16_t kLadAxisX = 13, kLadAxisW = 2;          // the axis line, kRule
inline constexpr int16_t kLadBracketX = 7, kLadBracketW = 14;    // the pass window: kOkT fill, kOk top and bottom rules
inline constexpr int16_t kLadTickX = 7, kLadTickW = 14, kLadTickH = 2;   // spans the bracket exactly
inline constexpr int16_t kLadNeedleX = 0, kLadNeedleW = 30, kLadNeedleH = 3;   // the live VBUS, kVolt (kError judged out)
static_assert(kLadLabelX + 5 * 6 <= kLadScaleX, "a five-cell label reaches the scale");
static_assert(kLadScaleX + kLadNeedleX + kLadNeedleW <= kLadderW - 2, "the needle reaches the column rule");
static_assert(kLadBracketW <= kLadTickW && kLadTickW < kLadNeedleW, "the bracket no wider than a tick, the needle the longest");
static_assert(kLadAxisX * 2 + kLadAxisW == kLadBracketX * 2 + kLadBracketW, "the axis centred under the bracket");

// Results: the counts band (y0..23) and its rule, the best-line row, a 2 px rule, then the grid takes the rest of the body.
// Resume: the status line (y2..25) and its three rows; Refuse: the alert band at y2, two lines, then the two choices.
inline constexpr int16_t kResumeY = 2, kResumeRowsY = 30, kRefuseRowsY = 90;
inline constexpr int16_t kListWarnRowsY = kRefuseRowsY + 18;   // List changed: a dim third line (the hint) above the choices
inline constexpr int16_t kResBandH = 24, kResBestY = kResBandH + 5, kResRule2Y = kResBestY + 19, kResGridY = kResRule2Y + 2;   // 24, 29, 48, 50

// The families by company, in the run order (the Custom rows and the Steps title).
// k2-plain-begin: text_cells() measures them (tests)
inline constexpr const char *kFamilyNames[] = {"Huawei/Honor", "Samsung", "OPPO/vivo", "Xiaomi/Redmi", "USB PD", "QC/UFCS"};
// k2-plain-end

// One painted box in logical coordinates. glyphs: text cells (native height in every rotation); else fills (stretched).
struct Box {
    const char *name;
    int16_t x, y, w, h;
    bool glyphs;
    uint8_t item = 0;   // boxes of one painted item (the chip and its text, the hero and its tail) share a non-zero id
};
inline constexpr int16_t kBoundsW = kRightW;   // the min ... set ... max line, its leaders included
// k2-plain-begin: box tags named in layout test messages
inline constexpr Box kBoxes[] = {
    {"strip", 0, kStripY, kW, 16, true},
    {"bar", 0, kBarY, kW, kBarH, false},
    {"ladder", kLadderX, kLadderY, kLadderW, kLadderH, false},
    {"column rule", kColRuleX, kColRuleY, 1, kH - kColRuleY, false},
    {"chip", kRightX, kChipY, kRightW, kChipH, false, 1},
    {"chip text", kRightX + 2, kChipY + (kChipH - 16) / 2, kRightW - 4, 16, true, 1},
    {"phase", kRightX, kPhaseY, kPhaseCells * 6, 12, true},
    {"limit", kRightEnd - kLimitCells * 6, kPhaseY, kLimitCells * 6, 12, true},
    {"hero", kRightX, kHeroY, kHeroChars * 24 + 3 + 12, 30, true, 2},
    {"hero tail", kHeroRight, kHeroY + 30 - 19, kTailCellsMax * 12, 24, true, 2},
    {"rule 2", kSubX, kRule2Y, kSubW, 2, false},
    {"bounds", kRightX, kSetY, kBoundsW, 16, true},
    {"error", kRightX + (kRightW - kErrCells * 8) / 2, kErrY, kErrCells * 8, 16, true},
    {"rule 3", kSubX, kRule3Y, kSubW, 2, false},
    {"cells", kSubX, kCellsY, kSubW, kH - kCellsY, false},
};
// k2-plain-end
inline constexpr int kBoxCount = sizeof(kBoxes) / sizeof(kBoxes[0]);

// What a box really covers on the panel when the 208 x 240 content is drawn into ext_w x ext_h (ContentViewport's arithmetic:
// mapped(c) = c * extent / logical). A fill is stretched, a text cell keeps its native size and moves only its origin.
struct Painted { int x0, y0, x1, y1; };
constexpr Painted painted(const Box &b, int ext_w, int ext_h) {
    const int x0 = b.x * ext_w / kW, y0 = b.y * ext_h / kH;
    if (b.glyphs) return {x0, y0, x0 + b.w, y0 + b.h};
    return {x0, y0, (b.x + b.w) * ext_w / kW, (b.y + b.h) * ext_h / kH};
}
constexpr bool overlap(const Painted &a, const Painted &b) { return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1; }
constexpr bool overlap(const Box &a, const Box &b, int ext_w, int ext_h) { return overlap(painted(a, ext_w, ext_h), painted(b, ext_w, ext_h)); }
constexpr bool stack_clear(int ext_w, int ext_h) {
    for (int i = 0; i < kBoxCount; ++i)
        for (int j = i + 1; j < kBoxCount; ++j)
            if (!(kBoxes[i].item && kBoxes[i].item == kBoxes[j].item) && overlap(kBoxes[i], kBoxes[j], ext_w, ext_h)) return false;
    return true;
}
static_assert(stack_clear(208, 240), "Running: two boxes overlap in portrait");
static_assert(stack_clear(240, 208), "Running: two boxes overlap in landscape");
// The chip's text stays inside its 2 px rim in both mappings; the hero and its tail stay in the body.
static_assert(painted(kBoxes[5], 240, 208).y1 <= (kChipY + kChipH - 2) * 208 / kH, "the chip text reaches the rim in landscape");
static_assert(painted(kBoxes[9], 208, 240).x1 <= kW && painted(kBoxes[9], 240, 208).x1 <= 240, "the hero tail leaves the body");

}  // namespace k2::runlay
