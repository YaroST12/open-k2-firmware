// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger-test and PD Spec Running view's layout in the 208 x 240 body, as constants the pages and their tests share: a
// key/value stack on the full width (user, 2026-12-15: kit parts and text instead of the ladder):
//   Run strip : "done/total", the pass / fail / skip counters, the clock (y3), the progress bar as its rule (y22..24, 3 px).
//   Step      : what runs (font 16, else font 12, an offer kind's badge first) (y27).
//   Phase     : what the run is doing (font 16) (y45); a 1 px rule (y64).
//   VBUS      : the 48 px hero, a walk's or sweep's mV tail in font 24 behind it (y67); a 1 px rule (y105).
//   Window    : min ... set ... max (y107), then the window bar (kit::WindowBar, y125..132): the reading against its pass window.
//   Error     : the reading - the target (y135); a 2 px rule (y154).
//   Cells     : the unit's levels as verdict cells, full width (y156..239: three 26 px rows).
// Each row's key is font 12 at x6 (kLabelX), its value at x68 (kValueX). In the landscape rotations the 208 x 240 content is drawn
// into 240 x 208: a fill is stretched (13/15 in y), a glyph cell keeps its native height and only its origin moves. The boxes are
// listed with that flag and proven apart in both mappings below.
#pragma once
#include <cstdint>

namespace k2::runlay {

inline constexpr int16_t kW = 208, kH = 240;
// The Detail page's KvTable (not Running, shared with its tests): the value column from x76, 16 cells of font 16; a Reason that
// does not fit them reads in font 12 (21 cells, the Step row's rule), and every reason fits that (test_ui_no_truncation).
inline constexpr int16_t kDetailValueX = 76;
inline constexpr uint8_t kDetailValueCells = 16, kDetailSmallCells = 21;
inline constexpr int kDetailValuePx = kDetailValueCells * 8;   // font 16 advance
static_assert(kDetailSmallCells * 6 <= kDetailValuePx && kDetailValueX + kDetailValuePx <= kW, "the Detail value column: x76..203 in either font");
inline constexpr int16_t kStripY = 3, kBarY = 22, kBarH = 3;
inline constexpr int16_t kMargin = 6;   // the run strip's text keeps 6 px from the body's edges
inline constexpr int16_t kLabelX = 6, kValueX = 68, kValueEnd = 204, kValueW = kValueEnd - kValueX;   // keys x6, values x68..203
inline constexpr int16_t kStepY = 27, kPhaseY = 45, kRule1Y = 64;
inline constexpr int16_t kHeroY = 67, kHeroChars = 4, kHeroRight = kValueX + kHeroChars * 24;   // digits x68..163
inline constexpr int16_t kRule2Y = 105;
inline constexpr int16_t kSetY = 107, kBoundY = kSetY + 3;                     // set font 16, bounds font 12
inline constexpr int16_t kWinBarX = kLabelX, kWinBarY = 125, kWinBarW = kW - 2 * kLabelX, kWinBarH = 8;
inline constexpr int16_t kErrY = 135;
inline constexpr int16_t kRule3Y = 154, kCellsY = kRule3Y + 2;               // the cells y156..239
inline constexpr int16_t kStepBigCells = kValueW / 8, kStepSmallCells = kValueW / 6;   // 17 in font 16, 22 in font 12
inline constexpr int16_t kSetCells = 6, kBoundCells = 6, kErrCells = 8;      // "+17.70" (a PPS hold asked down), "Δ-12.34V"
inline constexpr int16_t kTailCellsMax = 3;                                   // the hero's mV tail: "43" + "V" (20.043V)
inline constexpr int16_t kPhaseCells = 10;                                    // "Charger ID"
inline constexpr int16_t kKeyCells = 6;                                       // "Window"

// Results: the run strip (Running's, no clock, y3..20) and its rule at y24, the best-line row, a 2 px rule, then the grid takes the rest of the body.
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
    uint8_t item = 0;   // boxes of one painted item (the hero and its tail) share a non-zero id
};
inline constexpr int16_t kBoundsW = kValueW;   // the min ... set ... max line
// k2-plain-begin: box tags named in layout test messages
inline constexpr Box kBoxes[] = {
    {"strip", 0, kStripY, kW, 16, true},
    {"bar", 0, kBarY, kW, kBarH, false},
    {"step key", kLabelX, kStepY + 3, kKeyCells * 6, 12, true},
    {"step", kValueX, kStepY, kValueW, 16, true},
    {"phase key", kLabelX, kPhaseY + 3, kKeyCells * 6, 12, true},
    {"phase", kValueX, kPhaseY, kPhaseCells * 8, 16, true},
    {"rule 1", 0, kRule1Y, kW, 1, false},
    {"vbus key", kLabelX, kHeroY + 2, kKeyCells * 6, 12, true},
    {"hero", kValueX, kHeroY, kHeroChars * 24 + 3 + 12, 30, true, 2},
    {"hero tail", kHeroRight, kHeroY + 30 - 19, kTailCellsMax * 12, 24, true, 2},
    {"rule 2", 0, kRule2Y, kW, 1, false},
    {"window key", kLabelX, kSetY + 3, kKeyCells * 6, 12, true},
    {"bounds", kValueX, kSetY, kBoundsW, 16, true},
    {"window bar", kWinBarX, kWinBarY, kWinBarW, kWinBarH, false},
    {"error key", kLabelX, kErrY + 3, kKeyCells * 6, 12, true},
    {"error", kValueX, kErrY, kErrCells * 8, 16, true},
    {"rule 3", 0, kRule3Y, kW, 2, false},
    {"cells", 0, kCellsY, kW, kH - kCellsY, false},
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
// The hero tail and the keys stay in the body and off the value column.
static_assert(painted(kBoxes[9], 208, 240).x1 <= kW && painted(kBoxes[9], 240, 208).x1 <= 240, "the hero tail leaves the body");
static_assert(kLabelX + kKeyCells * 6 < kValueX, "a key runs into the value column");

}  // namespace k2::runlay
