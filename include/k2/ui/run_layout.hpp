// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger-test Running view's stack in the 208 x 240 body, as constants the page and its tests share. Four sections, each
// edge to edge, top to bottom:
//   Run strip : "done/total", the pass / fail / skip counters, the clock (y3), the progress bar as its rule (y22..24, 3 px).
//   Unit row  : the unit under test, one grid row with a fitted label column (y26..65), a 2 px rule (y66).
//   Readout   : the live VBUS hero (48 px, x6, y74), the mode badge (y74) and the limit line (y92) right-aligned, a 2 px rule (y112).
//   Step graph: y114 to the body's bottom edge, rail to rail, no frame.
// In the landscape rotations the 208 x 240 content is drawn into 240 x 208: a fill is stretched (13/15 in y), a glyph cell keeps
// its native height and only its origin moves, so a box below a text cell needs room for the cell's native rows. The boxes are
// listed with that flag and proven apart in both mappings below.
#pragma once
#include <cstdint>

namespace k2::runlay {

inline constexpr int16_t kW = 208, kH = 240;
inline constexpr int16_t kStripY = 3, kBarY = 22, kBarH = 3;
inline constexpr int16_t kUnitY = 26, kUnitH = 40, kRule1Y = kUnitY + kUnitH;   // 66
inline constexpr int16_t kHeroY = 74, kHeroChars = 4, kHeroRight = 6 + kHeroChars * 24;   // digits x6..101, "V" after them
inline constexpr int16_t kBadgeY = 74, kLimitY = 92;
inline constexpr int16_t kRule2Y = 112, kGraphY = kRule2Y + 2, kGraphH = kH - kGraphY;   // 114, 126 rows
inline constexpr int16_t kMargin = 6;   // text keeps 6 px from the body's edges
// Graph labels: the phase word at its top-left; the target above the band and the error under it, right-aligned, clamped
// between kLabelTop and kLabelBottom (graph rows: the top of a 12 px cell).
inline constexpr int16_t kLabelTop = 2, kLabelBottom = kGraphH - 15, kLabelH = 12;
// A label stands on a plate of kPlateH graph rows the columns paint around: 12 rows of text and the rows a squeezed rotation
// still maps a native 12 px cell onto (14 x 13/15 >= 12), so no column fill ever lands on a label in any rotation.
inline constexpr int16_t kPlateH = 14;
static_assert(kPlateH * 208 / 240 >= kLabelH, "a plate covers a native label cell in landscape");

// A walk or sweep row's hero (kit::HeroTail): the mV digits past the 4 cells, then the unit, run on in font 24 (12 px cells)
// right behind the digit box, at native offsets from its mapped origin, on the unit's row. The limit line (right-aligned font-16
// cells ending at kW - kMargin) must start past them in both mappings, else the hero stays plain.
inline constexpr int16_t kTailAdv = 12, kLimitAdv = 8;
constexpr bool tail_fits(int cells, int limit_cells) {
    for (const int ext : {208, 240}) {
        const int end = kMargin * ext / kW + kHeroChars * 24 + cells * kTailAdv;
        if (end > (kW - kMargin - limit_cells * kLimitAdv) * ext / kW) return false;
    }
    return true;
}
// The tail cells (digits + unit) for a fine reading of `len` characters, 0 = plain: they must clear both the limit on screen
// (`shown` cells) and the one to come (`want`), so a limit that waits for the tail to go is never waited on by the tail.
constexpr int tail_cells(int len, int shown, int want) {
    const int n = len > kHeroChars ? len - kHeroChars + 1 : 0;
    return n && tail_fits(n, shown > want ? shown : want) ? n : 0;
}
// The limit line paints once the tail on screen (`tail` cells, 0 = plain) clears it.
constexpr bool limit_may_paint(int tail, int want) { return !tail || tail_fits(tail, want); }
// The tail's 24 px cells (top = the 48 px digits' ascent 30 minus font 24's 19) end above rule 2 in both mappings.
static_assert(kHeroY + 30 - 19 + 24 <= kRule2Y && (kHeroY + 30 - 19) * 208 / kH + 24 <= kRule2Y * 208 / kH, "the hero tail reaches rule 2");

// Results: the counts band (y0..23) and its rule, the best-line row, a 2 px rule, then the grid takes the rest of the body.
// Resume: the status line (y2..25) and its three rows; Refuse: the alert band at y2, two lines, then the two choices.
inline constexpr int16_t kResumeY = 2, kResumeRowsY = 30, kRefuseRowsY = 90;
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
};
// k2-plain-begin: box tags named in layout test messages
inline constexpr Box kBoxes[] = {
    {"strip", 0, kStripY, kW, 16, true},
    {"bar", 0, kBarY, kW, kBarH, false},
    {"unit row", 0, kUnitY, kW, kUnitH, false},
    {"rule 1", 0, kRule1Y, kW, 2, false},
    {"hero", kMargin, kHeroY, kHeroChars * 24 + 3 + 12, 30, true},
    {"badge", kW - kMargin - 26, kBadgeY, 26, 14, true},
    {"limit", kW - kMargin - 9 * 8, kLimitY, 9 * 8, 16, true},
    {"rule 2", 0, kRule2Y, kW, 2, false},
    {"graph", 0, kGraphY, kW, kGraphH, false},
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
            if (overlap(kBoxes[i], kBoxes[j], ext_w, ext_h)) return false;
    return true;
}
static_assert(stack_clear(208, 240), "Running: two boxes overlap in portrait");
static_assert(stack_clear(240, 208), "Running: two boxes overlap in landscape");
// The graph's labels stay inside it in both mappings: a 12 px cell at the lowest clamp ends on the panel's last row.
static_assert((kGraphY + kLabelBottom) * 208 / kH + kLabelH <= 208 && kGraphY + kLabelBottom + kPlateH <= kH, "a graph label leaves the body");

}  // namespace k2::runlay
