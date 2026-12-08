// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The K2 UI component kit (docs/UI_DESIGN.md "Component kit", skill k2-micro-gui section 6): one implementation of every
// shared piece, so a page states WHAT it shows and never how to draw it. Painters are stateless; the few caches
// (RowList, ActionCell, ProgressBar) are small value types that skip a repaint when nothing changed.
//
// Geometry is the approved 224 x 240 content canvas: top bar y 0..20 (hairline at 20), body from y 24, footer y 222.
// Rows are 26 px with a 1 px kRule line at the TOP of the row, text 16 px at x28, markers at x8, values right-aligned to
// x214 (a list with no marker on any row starts its text at x8, text_x). The focused row is kFocusT with a 3 px cyan bar at x0..2 and opens to 40 px to show its 12 px note.
//
// Pure style and geometry tables (verdict_style, constants) are constexpr so host tests pin them down.
#pragma once
#include <cstdint>
#include <string_view>
#include "k2/core/pc_link.hpp"
#include "k2/core/strpack.hpp"
#include "k2/ui/gfx.hpp"
#include "k2/ui/list_view.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/ui_elem.hpp"
#include "k2/ui/ui_icons.hpp"
#include "k2/ui/ui_labels.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/ui_widgets.hpp"

namespace k2::kit {

// ---- geometry (Option B: 208 x 240 twin-rail canvas, no permanent TopBar or Footer) -----------------------------------
constexpr int16_t kBodyY = 2;             // first body row (no TopBar)
constexpr int16_t kRowH = 26;             // list and key/value row pitch
constexpr int16_t kFocusExtra = 14;       // the focused row opens to kRowH + kFocusExtra = 40 px when it has a note
constexpr int16_t kNoteDy = 24;           // note line top, from the row top
constexpr int16_t kMarkX = 8, kMarkSize = 12;
constexpr int16_t kTextX = 28;            // row text left edge in a list whose rows carry markers
constexpr int16_t kTailIconX1 = 186, kTailIconX0 = 172;   // the two tail verdict markers (12 px each, 2 px apart, right edge kTailX)
constexpr int16_t kTailX = 198;           // right edge of a row's value, count or chevron (208 px canvas)
constexpr int kTailGap = 2;               // gap between a title and the value / chevron beside it
constexpr int16_t kNoteMaxPx = 174;       // note box: x28 .. 202 (29 chars of font 12); the floor every note must fit
// Row text left edge: kTextX when any row of the list (or block) carries a marker, else the marker column, so a list never
// zig-zags and an unmarked one gains the 20 px. The note box follows: it always ends at x202.
constexpr int16_t text_x(bool marked) { return marked ? kTextX : kMarkX; }
constexpr int note_max_px(int16_t tx) { return kNoteMaxPx + (kTextX - tx); }
constexpr int kWindowRows = (kFooterY - kBodyY - kFocusExtra) / kRowH;   // rows in the default body, with the open row: 8
static_assert(kWindowRows == 8, "the focused row's 14 px must fit in the 240 px body");
static_assert(kBodyY + kWindowRows * kRowH + kFocusExtra <= kFooterY, "a RowList never runs off the surface");
constexpr int16_t kListBottom = kBodyY + kWindowRows * kRowH + kFocusExtra;   // where a default RowList (at kBodyY) ends: 224
// Where a RowList that starts at `y` ends (its whole rows, the open one counted, as RowList::init sizes them). A list under an
// identity block or a stamp ends above kListBottom; the page fills the gap once (fill_list_gap) so no old page shows there.
constexpr int16_t list_end(int16_t y) { return static_cast<int16_t>(y + (kFooterY - y - kFocusExtra) / kRowH * kRowH + kFocusExtra); }
void fill_list_gap(const Surface &s, int16_t y);
constexpr int16_t kProgPitch = 75, kProgSegW = 74, kProgY = 20, kProgH = 2;   // wizard progress rule (legacy helper)
constexpr int kProgSegs = 3;
constexpr int16_t kBelowBar = 0;          // top of body (no horizontal TopBar in Option B)
constexpr int16_t kKvValueX = 68;         // key/value tables: value column (208 px canvas)
constexpr int16_t kInfoTagX = 4, kInfoValueX = 52, kInfoPitch = 20;   // InfoBlock columns

// y of a 16 px (or `font_h` px) text line inside a row of `pitch` whose rule is on the top line.
constexpr int16_t row_text_y(int16_t pitch, int16_t font_h) { return static_cast<int16_t>(1 + (pitch - font_h) / 2); }

// ---- single-pass ground ---------------------------------------------------------------------------------------------------
// A box of the surface: what a ground fill leaves to a glyph, a marker or a rule that is drawn over it.
struct Box {
    int16_t x, y, w, h;
};
// Paints `r` in `color` except where `holes` go (clipped to `r`, may touch; at most 6 are used). Whatever is drawn afterwards owns
// its hole, so no pixel is streamed twice: the panel bus is the cost of a redraw. On a scaled page (ContentViewport::scaled())
// a glyph no longer covers its hole (it keeps its native size), so there the whole of `r` is filled and the glyphs paint over it.
void fill_except(const Surface &s, Box r, const Box *holes, int n, uint16_t color);

// The key rail's slot `slot` (0..3 along the edge) on its surface `s` (the whole slot): Up / Dn are drawn triangles, OK an
// inverted cap with its verb (orange while a confirm is armed), BACK a dim word (red `Stop` while a run is in flight), on the
// bg2 rail. `column` = a side rail (the text runs along it in `dir`); `down` = the key is held (the slot flashes in the cap
// colour); a held OK whose long press is Share reads "Share" (held_label). Every pixel of the slot is written once.
void draw_key_slot(const Surface &s, PanelEdge edge, TextDir dir, unsigned slot, const SlotLabel &lab, bool is_ok, bool down,
                   bool active = true);

// ---- Opposite Telemetry Rail (Option B: 16 x 240 opposite edge) --------------------------------------------------------
enum class OppTelemetry : uint8_t {
    Vaw,        // VBUS (kSpotVolt), IBUS (kSpotAmp), Power (kSpotWatt)
    PeakSag,    // PK <W>, SAG <V>, PK <A> (Numbers / Graphs): the session extremes
    WattCcDp,   // <W> (kSpotWatt), CC1 <V>, D+ <V> (Actions / Cable)
    AmpCcDp,    // <A> (kSpotAmp), CC1 <V>, D+ <V> (ChargerTest Running)
};

struct OppRailSpec {
    std::string_view title;
    uint8_t dot_count = 0;
    uint8_t dot_cur = 0;
    OppTelemetry telemetry = OppTelemetry::Vaw;
};

constexpr int kLinkIconPx = kIconSize;   // the PC-link icon's box (a rail cell reserves kLinkIconPx + 2 px for it)

struct OppCell {
    pclink::State link = pclink::State::None;   // the PC-link icon at the end of the reading (the rail's last cell only)
    bool masthead = false;
    bool active = true;
    uint16_t spot = 0;
    std::string_view tag;
    uint16_t tag_color = kDim;
    std::string_view value;
    uint16_t value_color = kInk;
    uint8_t dot_count = 0;
    uint8_t dot_cur = 0;
};

// Draws one slot (0..3) of the Opposite Telemetry Rail on its own surface `s` (single-pass via fill_except). A cell with a
// `link` keeps kLinkIconPx + 2 px of its far end for the icon (turned with the text on a side rail); its text centres in the
// rest and drops the tag's trailing space before it would drop the value.
void draw_opp_slot(const Surface &s, PanelEdge opp_edge, TextDir dir, unsigned slot, const OppCell &cell);

// A text line of a ground: its origin, font, text and ink (the bg is the ground's).
struct TextRun {
    int16_t x, y;
    const Font *font;
    std::string_view text;
    uint16_t ink;
    int16_t dx = 0;   // native pixels past the origin: the landscape map stretches origins, so a run that continues another must not move its own
};
// `ground` in `bg` with every run's text on it, each pixel streamed once: the ground is filled around the runs' boxes
// (the box a gfx_text writes is text_width x font height), then the runs are drawn. At most 6 runs leave a hole; more still draw.
void paint_texts(const Surface &s, Box ground, const TextRun *runs, int n, uint16_t bg);
// One text cell `chars` cells wide on kBg: the text cut to the box (fit_text; `data`: fit_data, counted, not failed), padded with
// blanks so a shorter text leaves nothing behind; a box past the surface edge is cut to it. No signature, no budget: the caller gates.
// Right pads with leading blanks in the one gfx_text (the charger test's cells); RightEdge fills the blanks and draws the text from
// its own origin (PD Spec, PD Stress: in landscape the two differ by the origin stretch).
enum class CellAlign : uint8_t { Left, Right, RightEdge };
void text_cell(const Surface &s, const Font &f, int16_t x, int16_t y, unsigned chars, CellAlign align, bool data, std::string_view text,
               uint16_t color K2_TRUNC_DECL);

// ---- VerdictCell --------------------------------------------------------------------------------------------------------
// pass: green tint + green ink; fail: solid red + black ink; none / stopped: no fill, dim ink (a mode the charger never
// offered is never red); skip: the same dim ink with a 1 px strike-through across the label (a labelled cell; a label-less
// one keeps the dash) so a skipped test never reads as pending; pending: no fill, faint ink, no strike;
// running: the pending look inside a kRunFrame px kAccent outline along the cell's edge (Fieldbook: an outline only, no
// dot), or a hollow accent square in a label-less cell; steady, no blink. The outline is the cell's rim, so it can move from
// cell to cell in the tick the step changes (ResultGrid::sync_dots) without repainting either label;
// partial: amber tint + amber ink, a 2 px amber bar along the bottom edge (a labelled cell) or a tilde (no label): some of the
// steps passed or the source capped below the target. Amber because it is abnormal; the bar / tilde because colour alone never
// carries a state (redundant coding);
// noted: no fill, normal text ink, a 2 px dim bar down the left edge (a labelled cell) or a short vertical bar (no label): only
// listed, measured nothing and failed nothing (a Light run's advertised level, a level it did not ask for, a card group that
// answered at 5 V). Never green, never struck. Appended last: the values travel in RowSpec::state.
enum class Verdict : uint8_t { Pending, Running, Pass, Fail, None, Skip, Stopped, Partial, Noted };
constexpr unsigned kVerdictCount = static_cast<unsigned>(Verdict::Noted) + 1;   // name the last value: ResultGrid packs cells base this
constexpr int16_t kPartialBarH = 2;   // the bar of a labelled Partial cell
constexpr int16_t kNotedBarW = 2;     // the bar of a labelled Noted cell
constexpr int16_t kRunFrame = 2;      // the Running cell's outline: this many px along each edge, inside the cell
// The outline's pixels on a w x h cell (the four edges, the corners once).
constexpr int run_mark_px(int w, int h) {
    return w <= 2 * kRunFrame || h <= 2 * kRunFrame ? w * h : 2 * kRunFrame * (w + h) - 4 * kRunFrame * kRunFrame;
}
struct VerdictStyle {
    uint16_t fill, ink, mark;
    bool filled, marked;
};
// Fieldbook: a verdict is a spot fill with the ink that reads on it (pass green + spot ink, fail red + on-red ink, partial
// orange + spot ink); the states without a verdict are text only.
inline VerdictStyle verdict_style(Verdict v) {
    switch (v) {
    case Verdict::Pass:    return {kPassFill, kOnPass, 0, true, false};
    case Verdict::Fail:    return {kError, kErrInk, 0, true, false};
    case Verdict::Partial: return {kPartFill, kOnPart, 0, true, false};
    case Verdict::Running: return {0, kFaint, kAccent, false, true};   // the pending look + the accent outline (the shape cue)
    case Verdict::Pending: return {0, kFaint, 0, false, false};
    case Verdict::Noted:   return {0, kText, kDim, false, false};     // the left bar (mark colour) is the shape cue
    case Verdict::None:
    case Verdict::Skip:
    case Verdict::Stopped: break;
    }
    return {0, kDim, 0, false, false};
}
// Paints the cell (w x h at x, y): its base (the style's fill, else `under`), the outline, then `label` centred (S12, or
// S16 from 22 px tall) in the ink colour, or the state's glyph (check, cross, tilde, dash, dot) when the label is empty.
// `sweep` adds the small dim "S" mark right of a labelled cell's text (a deep sweep ran on what the chip names; only the card page's
// summary range cells of a card without steps since 2026-12-08: the charger-test grids put it on the line's label): the label is
// centred in the cell minus kSweepMarkW, so label + a fixed kSweepGap (6 px) + mark is the centred group; the mark takes no tone of its own.
// `kind` (an OfferKind): the label starts with kKindCells blank cells and the kit badge sits on them ("[PPS] 3.3-11V"), grey on a
// None or Skip cell.
void draw_verdict(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h, Verdict v, std::string_view label,
                  uint16_t under, bool sweep = false, uint8_t kind = 0);
void draw_verdict(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h, Verdict v, const char *label,
                  uint16_t under, bool sweep = false, uint8_t kind = 0);   // a C string: no strlen per call site
// Pixels a cell streams beyond its area: a Skip label's strike is painted over the text, the label's width + 2 px (clipped to
// the cell). 0 for every other verdict and for an empty label. The budgeted grid adds it to the cell's cost.
int strike_px(Verdict v, std::string_view label, int16_t w, int16_t h);
// A labelled Running cell's outline is painted over the cell's rim: run_mark_px(w, h) more. (A label-less one paints its
// hollow square inside the glyph's hole.)
constexpr int mark_px(Verdict v, bool labelled, int w, int h) {
    return v == Verdict::Running && labelled ? run_mark_px(w, h) : 0;
}
// A name in font `f` at (x, y) with the same strike as a Skip cell's label (text, then the 1 px line in `ink` over it): the
// card's rows of a skipped unit, where the verdict cell is a label-less 12 px glyph. Costs the text width + 2 px more.
void draw_struck_text(const Surface &s, const Font &f, int16_t x, int16_t y, std::string_view text, uint16_t ink, uint16_t bg);

// ---- TopBar -------------------------------------------------------------------------------------------------------------
// Wizard progress rule: the bar's bottom edge (rows 20..21) as `segs` segments over 224 px with a 1 px gap between them
// (three: 74 px each; two: 111 + 112), the first `step` in kFocus and the rest in kRule. step 0 leaves the plain hairline.
void draw_progress_rule(const Surface &s, int step, int segs = kProgSegs);
// Band, title (with "n/<segs> " in front for a wizard step 1..segs), badge behind its rule, and the progress rule. The live
// V x A readout is the page's (PageBase::title_badge), it repaints on its own cache. `readout_follows`: the caller repaints
// the readout area (x 140..223) right after, so the band leaves it alone (one write per pixel). `segs`: the wizard's step
// count, 2 or 3 (the charger test has three, PD Stress two).
void draw_top_bar(const Surface &s, std::string_view title, int step = 0, std::string_view badge = {},
                  bool readout_follows = false, int segs = kProgSegs);

// ---- RowList -------------------------------------------------------------------------------------------------------------
// Level: a fill level by shape (Device twins' prediction): state 0 hollow frame, 1 the frame with its lower half solid, 2 solid.
enum class Marker : uint8_t { None, Radio, Box3, Check, Verdict, Icon, Level };
// ---- Offer-kind badge ----------------------------------------------------------------------------------------------------
// The visual areas only (user 2026-12-04: Home, the Link page, the charger test's Running and Results): a filled font-12 pill
// in the kind's fixed colour (PD #d9c800, PPS #19c7d6, AVS #b47cff, EPR #ff6f8f), grey when `dim` (unused, stale). Everywhere
// else the kind is the plain word in the row text. Native size in every rotation; `ground` is what lies beside it under a stretch.
// Fc: the blue badge of a non-PD fast-charge protocol (QC3, UFCS, SVOOC, MI...), its own word inside (fc_badge_word): Home's
// protocol row, the charger test's best line and its Xiaomi grid row only.
enum class OfferKind : uint8_t { None, Pd, Pps, Avs, Epr, Fc };
constexpr int16_t kBadgeW = 22, kBadgeH = 12;
// A badge's width for a word of `chars` font-12 cells: kBadgeW up to 3, then one 6 px advance more per cell (UFCS 28, SVOOC65 46).
constexpr int16_t kind_badge_w(std::size_t chars) { return static_cast<int16_t>(kBadgeW + (chars > 3 ? (chars - 3) * 6 : 0)); }
constexpr uint16_t rgb565(uint32_t rgb) {
    return static_cast<uint16_t>(((rgb >> 19) & 0x1F) << 11 | ((rgb >> 10) & 0x3F) << 5 | ((rgb >> 3) & 0x1F));
}
// The fixed kind colours (user, 2026-12-01), by OfferKind.
inline constexpr uint16_t kKindFill[6] = {0, rgb565(0xd9c800), rgb565(0x19c7d6), rgb565(0xb47cff), rgb565(0xff6f8f), rgb565(0x5b8cff)};
constexpr int16_t kBadgeGap = 5;                // badge to the value after it in a font-16 row
// `word`: the Fc badge's word (fc_badge_word); a PD kind draws its own. The badge is kind_badge_w(word cells) wide.
void draw_kind_badge(const Surface &s, int16_t x, int16_t y, OfferKind k, bool dim, uint16_t ground, std::string_view word = {});
// The badge inside a line of text: `dx` native pixels past the text's origin (x, y; glyphs keep their advance under a stretch), on
// cells the caller left blank. A font-16 line gives it kKindCells (3 for the badge, 1 space); font 12 needs one more.
inline constexpr unsigned kKindCells = 4;
void draw_kind_at(const Surface &s, const Font &f, int16_t x, int16_t y, int16_t dx, OfferKind k, bool dim, uint16_t ground,
                  std::string_view word = {});
// The Fc badge word of a protocol word the sources produce: itself for QC2, QC3, QC3+, QC2B, QC3B, AFC, FCP, SCP, VOOC, SVOOC,
// SVOOC65, UFCS, VIVO; "MI" for "Mi" (a Xiaomi mode) and "Xiaomi"; empty for anything else (PD kinds, revisions, CC, DCP).
std::string_view fc_badge_word(std::string_view word);
// The kind a label names: exactly "PD", "PPS", "AVS" or "EPR"; anything else ("PD3.1", "QC2", "Fixed") is None and stays text.
OfferKind kind_of_word(std::string_view word);
// The word of a kind ("PD", "PPS", "AVS", "EPR"), as row text where no badge is drawn; empty for None.
std::string_view kind_word(OfferKind k);
// A row text that starts with a kind word and a space ("PPS 5-11V 3A"): the kind, and the text without it; else None, untouched.
OfferKind split_kind(std::string_view &text);
// A value with its quantities in their unit colours (V kVolt, A kAmp, W kWatt), the rest in `ink`; returns its width.
int draw_units_text(const Surface &s, const Font &f, int16_t x, int16_t y, std::string_view text, uint16_t ink, uint16_t bg);
struct KvLayout;
// A kv_row whose value names an offer ("PPS 11V 2.25A"): the value in unit colours, the rest in `ink`.
void kv_row_units(const Surface &s, const KvLayout &l, int16_t y, std::string_view key, std::string_view value, uint16_t ink);

struct RowSpec {
    Marker marker = Marker::None;
    uint8_t state = 0;           // Radio / Check: 0 off, 1 on. Box3 / Level: 0 off, 1 part, 2 on. Verdict: a Verdict value
    Icon icon = Icon::Bolt;      // Marker::Icon
    uint16_t marker_color = 0;   // 0 = derived (kFocus when on, kDim when off; Icon: kDim)
    std::string_view text;
    uint16_t text_color = kText;
    std::string_view tail;       // value or count, right-aligned to kTailX
    uint16_t tail_color = kDim;
    bool chevron = false;        // a drill-in chevron at kTailX instead of tail text
    bool data = false;           // `text` is external data (a saved name): fitted with fit_data, counted instead of a gate failure
    std::string_view note;       // 12 px dim line under the focused row; a focused row with a note opens to 40 px
    std::string_view col2;       // dim second column, left-aligned at kCol2X (the text is cut to fit before it)
    uint16_t tail_tint = 0;      // non-zero: the tail is a 12 px pill on this fill (text in tail_color) instead of plain text
    bool tail_yields = false;    // the tail is a hint: it is left out when `text` would not fit beside it (the text then runs up to the scroll lane)
    bool section_before = false; // draw a 2 px kRule divider at the top of this row (separating a pinned top section)
    bool tail_units = false;     // the tail's quantities wear their unit colours (V kVolt, A kAmp, W kWatt), the rest tail_color
    bool tail_icons = false;     // two verdict markers in a fixed column at the right (kTailIconX0, kTailIconX1) instead of a tail
    uint8_t tail_icon[2] = {};   // their Verdict values (None = the dim empty look); the text runs up to kTailIconX0 - 4
    bool tail_edit = false;      // the open value of the kit value editor (value_edit.hpp): the tail boxed in kFocus between < and >
};
// The value editor's box: a 1 px kFocus frame, a 4 x 7 arrow each side, the font-16 value between them (native size in every
// rotation). kEditPadW is the box's width beyond the value's text.
constexpr int16_t kEditArrowW = 4, kEditPadW = 18;
// Worst case: a 16-cell name from x8 (the old "Sweep resolution"; the K2 page's longest value row is shorter now) beside a boxed
// 5-cell value ("100mV") stays clear of it by kTailGap.
static_assert(kMarkX + 16 * 8 <= kTailX - (5 * 8 + kEditPadW) - kTailGap, "the longest K2 value row fits its open value");
// Dense rows (RowList::init_dense) read a RowSpec so: marker Verdict, Icon or None; text, col2 (at the list's col2 column), tail or chevron, note. Two fields change meaning there: section_before marks a group heading (dim
// text at the marker column, the tail dim, a 1 px rule under it), and marker_color on a row without a marker is col2's ink
// (0 = dim). Dense rows carry no Icon markers (a 12 px icon would touch the next row).
constexpr int16_t kCol2X = 104;
// The run of `s` that starts at `at`: a quantity (digits, '.', '-' and its V, A or W: `unit` = that letter) or the plain text up
// to the next quantity (`unit` = 0). Returns where the run ends.
std::size_t unit_run(std::string_view s, std::size_t at, char &unit);
// The marker at (x, y) on `bg`: 12 x 12, or `size` (a dense row's 10 px square; an Icon keeps its 12 px).
void draw_marker(const Surface &s, int16_t x, int16_t y, const RowSpec &r, uint16_t bg, int16_t size = kMarkSize);
// A drill-in chevron (5 x 9) whose right edge is `right`, centred on `cy`.
void draw_drill(const Surface &s, int16_t right, int16_t cy, uint16_t color);

// Browse: the ring view shows a page that is not entered. Then no list row and no ActionCell shows focus (no tint, bar, note
// or open row); the selection is kept and lights again on entering (docs/UI_SYSTEM.md 0.2). Ui sets it with the ring state.
void set_browse(bool on);
bool browsing();

// Dense rows (user 2026-12-04, the Log and the Black Box; level-2 close-up pages only): font 12 on a 16 px pitch, a 10 px
// marker at kDenseMarkX, the text at kDenseTextX (kDenseMarkX in a list without markers), the tail right-aligned to
// kDenseTailX; the focused row with a note opens kDenseNoteH for one font-12 note line.
// The note line starts 1 px under the row (kDenseNoteH 15 px): the landscape map squeezes rows to 87 %, and the 12 px glyphs
// of the text and the note must not touch there.
constexpr int16_t kDenseRowH = 16, kDenseNoteH = 15, kDenseMarkX = 6, kDenseMark = 10, kDenseTextX = 20, kDenseTailX = 202;
constexpr int kDenseTextPx = kDenseTailX - kDenseTextX;   // 182 px: 30 cells of font 12 from the text edge to the tail edge

// A ListView whose rows share one look. One instance lives in the UiContext (only one page is visible at a time); a
// page binds it with init(), keeps its own selection and re-applies count and selection on every update().
class RowList {
public:
    // Builds row `index` (focused = the selected row). Strings must stay valid until the next call into the page.
    using RowFn = void (*)(void *ctx, int index, bool focused, RowSpec &out);
    // The list sits at (0, y) and shows as many rows as fit above the footer with the open row counted. A different `ctx` than
    // the last bind (another page) restarts the window at the top; the same one keeps count and offset (repaint passes).
    void init(const Surface &s, int16_t y, RowFn fn, void *ctx);
    // The dense look (kDenseRowH, or a tighter pitch for a log of one-line rows): the same list, selection and note; col2 in a
    // fixed column from col2_x.
    void init_dense(const Surface &s, int16_t y, RowFn fn, void *ctx, int16_t pitch, int16_t col2_x) {
        bind(s, y, fn, ctx, pitch, col2_x);
    }
    // A fixed window of `rows` one-line rows (no row opens a note): the list ends at y + rows * kRowH, so the page may paint
    // its own part under it (the help window, kit::paint_help).
    void init_rows(const Surface &s, int16_t y, RowFn fn, void *ctx, int rows) { bind(s, y, fn, ctx, 0, 0, rows); }
    // Clears the surface below the list's window (a page that does not clear its body) once, after init.
    void fill_gap() const;
    void set_count(int n) { count_ = n < 0 ? 0 : n; list_.set_count(count_, false); }
    void select(int index) { sel_ = index; list_.set_highlight(lit()); }
    int selected() const { return sel_; }
    int count() const { return count_; }
    int visible() const { return list_.state().visible; }
    const ListState &state() const { return list_.state(); }
    void set_budget(PaintBudget *bg) { list_.set_budget(bg); }
    // Applies count and selection (the window follows the selection), repaints what changed. An idle call writes nothing.
    void draw(uint32_t now_ms, PaintBudget *bg = nullptr);
    void invalidate();   // after an erase, a capture pass or a page repaint
    void restart() { list_.set_offset(0); }   // a page with several lists on one binding (the wizard's stages): a new list starts on top
    void show_from(int row) { list_.set_offset(row); }   // the window starts at this row (a page opened on a section shows its heading)
    // Clears the body around a default list (one at kBodyY): the strips above and below it. The list repaints every row it
    // owns (opaque rows, the tail strip), so a body fill under it would write those pixels twice.
    static void clear_body_around(const Surface &s);
    void detach() {
        fn_ = nullptr; ctx_ = nullptr; count_ = 0; extra_ = -1;
        list_.set_row_sig(nullptr, nullptr);
        list_.clear_row_bg();
        list_.set_highlight(-1);
        list_.invalidate();
    }
    ListView &raw() { return list_; }
    const ListView &raw() const { return list_; }

private:
    static void draw_row_cb(void *ctx, int index, const Rect &r, bool highlighted, Field &f);
    static uint32_t row_sig_cb(void *ctx, int index);
    // dense_pitch 0: the default look; max_rows > 0: a fixed one-line window of that many rows (init_rows)
    void bind(const Surface &s, int16_t y, RowFn fn, void *ctx, int16_t dense_pitch, int16_t col2_x, int max_rows = 0);
    int16_t extra() const { return fixed_ ? 0 : dense_ ? kDenseNoteH : kFocusExtra; }
    int lit() const { return browsing() ? -1 : sel_; }   // the row that shows focus (-1: none, browse)

    // The one firmware instance is UiContext::rows in the .bss global Ui (host tests build locals: zeroing kept there).
    ListView list_;
    Surface surf_ K2_BSS_ZERO;
    int16_t y_ = kBodyY;
    RowFn fn_ K2_BSS_ZERO;
    void *ctx_ K2_BSS_ZERO;
    int count_ K2_BSS_ZERO, sel_ K2_BSS_ZERO;
    int16_t extra_ = -1;          // the focus expansion last applied (-1 = unknown)
    int16_t text_x_ = kTextX;     // text_x(any row has a marker), re-read on every draw
    int16_t pitch_ = kRowH;
    int16_t col2_x_ K2_BSS_ZERO;
    bool dense_ K2_BSS_ZERO;
    bool fixed_ K2_BSS_ZERO;      // init_rows: no note expansion, the window is exactly its rows
};

// ---- HelpBox ---------------------------------------------------------------------------------------------------------------
// A fixed help window under a short one-line list (init_rows) that explains the focused row and the value it shows (lab
// runs/ui-ct-settings): a 2 px kRule rule at y, a kFocus font-12 head "<Setting>: <value>", then up to kHelpLines font-12
// lines in kText. One paint per new signature (head and lines); the ground is laid around the text, each pixel once.
constexpr int kHelpLines = 4;
constexpr int16_t kHelpX = kMarkX;
constexpr int kHelpMaxPx = kNoteMaxPx;             // 29 cells of font 12: every head and line fits it (static_assert per table)
constexpr int16_t kHelpRuleH = 2, kHelpHeadDy = 6, kHelpBodyDy = 24, kHelpPitch = 15;
constexpr int16_t kHelpH = kHelpBodyDy + kHelpLines * kHelpPitch;   // rule to the last line's slot end: 84 px
// `lines`: n (<= kHelpLines) packed or plain strings. One slot per line (the head with the rule, then each line on its own
// band of the ground), each with its signature in `sig` (0 forces it: after an erase) and its own budget item, so a change
// paints over several passes when the budget asks. Returns false while a slot is still deferred.
constexpr int kHelpSlots = 1 + kHelpLines;
bool paint_help(const Surface &s, int16_t y, const char *name, const char *value, const char *const *lines, int n,
                uint32_t (&sig)[kHelpSlots], PaintBudget *bg = nullptr);

// ---- KvTable -------------------------------------------------------------------------------------------------------------
// Rows of `pitch` px under the body top, a hairline at the top of every row and one closing the table, the key dim at
// label_x and the value in a fixed Field box. The caller keeps the Field array (a page already needs its live cells).
struct KvLayout {
    int16_t y0 = kBodyY, pitch = kRowH;
    int16_t label_x = 6;
    const Font *label_font = nullptr;   // nullptr = kSmall
    const Font *value_font = nullptr;   // nullptr = kSmall
    int16_t value_x = kKvValueX;        // left edge of the value box
    uint8_t value_chars = 18;
    Align align = Align::Left;
    bool clear = false;                 // wipe the full row (l.pitch) before drawing, instead of just the 1 px top hairline
};
constexpr int16_t kv_row_y(const KvLayout &l, int i) { return static_cast<int16_t>(l.y0 + i * l.pitch); }
// The static part (Fieldbook receipt): keys in ink2, a dot leader from each key to the value column, white space
// between the rows (the row lines stay owned, in the ground colour). `labels` holds n strings.
void kv_static(const Surface &s, const KvLayout &l, const char *const *labels, int n);
// Paint a kSmall static value at row `row`'s value column.
[[gnu::noinline]] void kv_draw_text(const Surface &s, const KvLayout &l, int row, std::string_view text,
                                    uint16_t fg = kText, uint16_t bg = kBg);
// Paint a kMid unit label baseline-aligned beside a kBig `num_chars`-wide value field at (x, y).
[[gnu::noinline]] void draw_big_unit(const Surface &s, int16_t x, int16_t y, uint8_t num_chars,
                                     std::string_view unit, uint16_t col);
// Single-row version for progressive drawing; draws trailing 1 px bottom line under row `i` when `trailing_line` is true.
void kv_static_row(const Surface &s, const KvLayout &l, const char *label, int i, bool trailing_line);
// Same as kv_ground for a single row `i`.
void kv_ground_row(const Surface &s, const KvLayout &l, const char *label, int i, const uint8_t *chars, uint32_t marks);
// A receipt's dot leader: 2 x 2 px ink3 dots every kLeaderPitch px between x0 and x1 (the dot's top row is y).
// A KvTable row's leader ends kLeaderGap px before the value box: one font-16 character of ground, so a value that fills
// its box (right-aligned, the Memory page's "212 KB (106 blk)") never reads as part of the leader (at 4 px it did: the gap
// equalled the space between two dots).
constexpr int16_t kLeaderPitch = 6, kLeaderDot = 2, kLeaderGap = 8;
void draw_leader(const Surface &s, int16_t x0, int16_t x1, int16_t y);

// Fieldbook chip (draw_pill_box: native size in every rotation, `ground` beside it under a stretch): a square kChipH px block in
// `fill` with a font 12 word in `ink`, 4 px padding (at least `min_w` wide, the word
// centred). Every pixel once: the ground goes round the word's box. Returns the width. A tag (D+, CC1, PD) or a verdict word.
constexpr int16_t kChipH = 14;
int draw_chip(const Surface &s, int16_t x, int16_t y, std::string_view text, uint16_t fill, uint16_t ink, int16_t min_w = 0,
              uint16_t ground = kBg);
// The outline chip (PPS, OFF, no EPR): a 1 px `frame` round the word on `bg`, the same box as draw_chip. Returns the width.
int draw_chip_frame(const Surface &s, int16_t x, int16_t y, std::string_view text, uint16_t frame, uint16_t ink, uint16_t bg);
// Wipes w px of a chip row from x to `ground` (the tail a shorter row leaves), with the rows a native chip hangs below its
// mapped box under a squeeze.
void erase_chips(const Surface &s, int16_t x, int16_t y, int16_t w, uint16_t ground);
constexpr int chip_w(std::string_view text) {
    if !consteval { K2_EXPECT_PLAIN(text); }
    return static_cast<int>(text.size()) * 6 + 8;   // font 12: 6 px a cell
}   // font 12: 6 px a cell
// A 1 px dashed rule (the perforation under an identity block, above a place's actions): 4 px of `ink`, 2 px of `bg`, from x0
// to x1 (exclusive), every pixel once.
constexpr int16_t kDashOn = 4, kDashOff = 2;
void draw_dashed(const Surface &s, int16_t x0, int16_t x1, int16_t y, uint16_t ink, uint16_t bg);

// A place page's identity block (CONCEPT 6; the Connection places and the Battery place): the band y22..67 - the headline in
// font 24 at x8 with up to three chips beside it, one line of font 12 under it and the dashed rule - and the list under it from
// kPlaceListY. An empty or idle state is a dim headline and the line saying what to do. A chip that does not fit is left out
// whole.
constexpr int16_t kIdY = kBelowBar, kIdHeadY = kIdY + 2, kIdLineY = kIdY + 30, kIdDashY = kIdY + 44;
constexpr int16_t kPlaceListY = kIdY + 46;
struct Ident {
    // Last: the LAST pill of a past session's read; Warn: a caution chip; Neutral: a plain fact chip (cable R);
    // Plain: a normal state as dim text, no pill (pills are for exceptions)
    // Offer: an offer kind the source has (PPS, AVS, EPR), filled in the kind's colour like the kit badge
    enum Kind : uint8_t { Solid, Outline, Ok, Volt, Last, Warn, Neutral, Plain, Offer };
    struct Chip { StrBuf<13> t; Kind k = Solid; };   // 12 cells: "21.12V 3.25A", "3.2 Gen2 10G"
    const char *tag = "";   // optional overline in font 12 above the headline (a Link slice: CHARGER, CABLE, DEVICE)
    StrBuf<16> head;   // 15 cells of font 24: the longest empty-state word
    bool dim = false;
    bool focused = false;     // focus ground, bar and drill chevron
    bool warn = false;        // caution ground and bar (not focused)
    bool line2_warn = false;  // the second line in caution ink
    Chip chip[3];
    int n = 0;
    StrBuf<40> line;
    StrBuf<40> line2;   // optional second line (a Link slice)
    void add(std::string_view t, Kind k) {
        if (n >= 3 || t.empty()) return;
        chip[n].t.clear();
        chip[n].t.put(t);
        chip[n++].k = k;
    }
    [[gnu::noinline]] void add(const char *t, Kind k) { add(strpack::sv_of(t), k); }   // one strlen here, not per call site
    // A past session's data: the words stay, the exception colours and chips go, a LAST pill ends the row.
    void make_stale() {
        n = 0;
        add("LAST", Last);
        dim = true;
        warn = false;
        line2_warn = false;
    }
};
constexpr std::size_t kIdLineCells = 32;   // font 12 cells of the identity line; text past it is dropped whole by the caller
static_assert(8 + kIdLineCells * 6 <= 208 - 4, "the identity line's 32 cells of font 12 fit beside a place list's scroll lane");
// Appends `seg` to an identity line only when the whole line stays within kIdLineCells of font 12; false = left out whole.
bool id_line_put(StrBufBase &line, std::string_view seg);
// Where the block sits: the place band (y22, dashed rule under it) or a Link slice (a top rule, `lead` ground rows above).
struct IdentLayout {
    enum Top : uint8_t { NoTop, GroundTop, RuleTop };
    int16_t y, h;
    Top top = NoTop;      // the block's first row: none, ground colour or a kRule hairline (focus colour when focused)
    bool dash = true;     // the dashed rule on the block's second last row, ground on its last
    int16_t lead = 0;     // ground rows painted above y
};
inline constexpr IdentLayout kIdBand{kIdY, static_cast<int16_t>(kPlaceListY - kIdY)};
// The three slices of the Link Overview (and Compat Setup) on the 208 x 238 body: y 2..80, 81..159, 160..239.
inline constexpr IdentLayout kSlices[3] = {{2, 79, IdentLayout::GroundTop, false, 2},
                                           {81, 79, IdentLayout::RuleTop, false, 0},
                                           {160, 80, IdentLayout::RuleTop, false, 0}};
static_assert(kSlices[2].y + kSlices[2].h == kFooterY, "the three slices tile y 2..239");
// Paints the block when its content hash moved from `sig` (or `full`); sig is updated.
bool paint_identity(const Surface &c, const Ident &id, bool full, uint32_t &sig, PaintBudget *bg = nullptr,
                    const IdentLayout &l = kIdBand);
// The identity block's closing rows at dy: the dashed rule, then a ground row.
void ident_dash(const Surface &c, int16_t dy);

// ---- Stack slice: a Link Overview slice (UI_SYSTEM 5.17, the Stack layout of runs/ui-link-offers) ----------------------
// The tag line (the overline left, chips right-aligned before the drill lane), a left column (the hero in font 24, a dim
// "now " + live watts, a dim foot line), a 1 px rule, then up to kStackRows rows of font 12: a filled kind badge, the value
// (volts in kVolt, then the tail), the watts right-aligned and dim. The active row carries the compat mark (Stack::mark): a
// 5 px bar in kOk / kCaution / kError with the matching tint fill, or a grey kInk2 bar and no tint when undecided or stale.
// The caller sorts the rows; a list longer than the slots ends in a "+N more" row (offers::stack_window).
constexpr int16_t kStackRuleX = 66;                       // the divider; the hero column is x 8..65
constexpr int16_t kStackColW = kStackRuleX - 8 - 1;       // hero / now / foot text width
constexpr int16_t kStackRowX = kStackRuleX + 1;           // a row's left edge: the active row's bar, then its fill
constexpr int16_t kStackBarW = 5;                        // the verdict bar (user 2026-12-01: 5 px), then 1 px clear
constexpr int16_t kStackBadgeX = kStackRowX + kStackBarW + 1, kStackBadgeW = kBadgeW, kStackBadgeH = kBadgeH;
constexpr int16_t kStackValX = kStackBadgeX + kStackBadgeW + 3;
constexpr int16_t kStackRight = 205;                      // the watts' right edge
constexpr int16_t kStackRowDy = 19, kStackRowH = 14;      // the first row under the tag line; the row pitch
constexpr int kStackRows = 4;
constexpr int16_t kStackNowDy = 47, kStackFootDy = 61;
constexpr int16_t kStackChipEnd = kTailX - 6 - 4;         // the tag line's chips end before the drill chevron
static_assert(kStackValX + 13 * 6 + 4 + 4 * 6 <= kStackRight, "a 13-cell value and 4-cell watts share a row, 4 px apart");
static_assert(kStackBadgeX + 16 * 6 <= kStackRight, "a 16-cell row with no badge or watts fits (Active, re-timer)");
static_assert(kStackRowDy + kStackRows * kStackRowH <= 79 - 2, "four rows fit a 79 px slice");
static_assert(8 + 4 * 12 <= kStackRuleX - 2, "a 4-cell hero in font 24 (240W, none) fits its column");
static_assert(9 * 6 <= kStackColW, "a 9-cell now / foot line fits (now 36.8W, no e-mark)");

struct StackRow {
    // the badge fill: the offer kinds, then the cable's (amber 5 A, grey 3 A / USB / PAS / R, violet active); None = no badge
    enum Badge : uint8_t { None, Pd, Pps, Avs, Epr, Amber, Grey, Act };   // Pd..Epr = OfferKind
    enum Tail : uint8_t { Amp, Watt, Ink, Dim, Warn };
    Badge badge = None;
    const char *key = "";   // the badge word: PD, PPS, 5A, USB, R ...
    StrBuf<20> v;           // "5/9/12/15V 3A", "Active, re-timer", "+4 more"
    uint8_t cut = 0;        // v[0..cut) in kVolt, the rest in the tail's ink
    Tail tail = Amp;
    StrBuf<6> w;            // "100W": dim, right-aligned
    bool live = false;      // the active mode
};
struct Stack {
    const char *tag = "";
    Ident::Chip chip[3];
    int n = 0;
    StrBuf<6> hero;          // 4 cells of font 24: "140W", "none"
    bool hero_faint = false;
    StrBuf<8> now;           // the live watts after a dim "now "; empty = no line
    StrBuf<24> foot;         // dim; external names are fitted (fit_data)
    StackRow row[kStackRows];
    int rows = 0;
    bool dim = false, focused = false, warn = false;
    // the live row's compat verdict (live_compat, an accepted deviation: exception colours as a verdict, UI_SYSTEM 5.17)
    enum Mark : uint8_t { Neutral, Ok, Caution, Error };
    Mark mark = Neutral;
    void add(std::string_view t, Ident::Kind k) {
        if (n >= 3 || t.empty()) return;
        chip[n].t.clear();
        chip[n].t.put(t);
        chip[n++].k = k;
    }
    [[gnu::noinline]] void add(const char *t, Ident::Kind k) { add(strpack::sv_of(t), k); }   // one strlen here, not per call site
    StackRow *add_row() { return rows < kStackRows ? &row[rows++] : nullptr; }
    // A past session's data: grey everywhere, the chips go, a LAST pill on the tag line.
    void make_stale() {
        n = 0;
        add("LAST", Ident::Last);
        dim = true;
        warn = false;
    }
};
// Paints the slice when its content moved from `sig` (or `full`); the "now" watts alone repaint their own box (`now_sig`).
bool paint_stack(const Surface &c, const Stack &s, bool full, uint32_t &sig, uint32_t &now_sig, PaintBudget *bg,
                 const IdentLayout &l);
// Initialises n value cells (white on kBg) at the layout's value box of each row.
// `chars` (optional, n entries) narrows each cell to its own worst-case width; a right-aligned cell keeps the layout's right
// edge (value_x + value_chars * advance), so a repaint never reaches a long key to its left.
void kv_cells(const Surface &s, const KvLayout &l, Field *cells, int n, const uint8_t *chars = nullptr);
// The ground of the n rows (under each row's hairline) around the key, the value cell (same `chars` as kv_cells) and, for a row
// whose bit is set in `marks`, the verdict marker at kMarkX: every pixel the static part and the cells leave, laid once. A page
// calls it before kv_static when it opens over a live screen, so it covers its rows with no erase pass.
void kv_ground(const Surface &s, const KvLayout &l, const char *const *labels, int n, const uint8_t *chars = nullptr, uint32_t marks = 0);
// One static key/value row at y (no cache): the key at label_x, the value clipped to the box, then the hairline.
// `ours`: the value is firmware text (fit_text: a cut fails the host gate); default false = it may be a name or a vendor string
// (fit_data: cut by design, only counted).
void kv_row(const Surface &s, const KvLayout &l, int16_t y, std::string_view key, std::string_view value, uint16_t value_color,
            bool ours = false K2_TRUNC_DECL);

// ---- AlertBand -----------------------------------------------------------------------------------------------------------
// Full-width band, kCaution or kError fill: a 20 px black triangle and the word in S24 (black ink). Short lines below it
// are the page's (S16 on kBg), choices below those are a RowList.
constexpr int16_t kAlertH = 36;
constexpr int16_t kAlertStripeH = 6;   // the hazard stripe painted under the band (y + kAlertH .. + 5): the page's lines start below it
void draw_alert_band(const Surface &s, int16_t y, bool error, std::string_view word);
// A warning triangle of `sz` px (the lab's glyph): solid `color`, exclamation mark in `ink`.
void draw_warn_triangle(const Surface &s, int16_t x, int16_t y, int16_t sz, uint16_t color, uint16_t ink);

// ---- ActionCell ----------------------------------------------------------------------------------------------------------
// The one thing OK can do on a page (START). Idle: 2 px kFocus outline, kFocusT fill, the verb in S24 centred and an
// optional caution hint (triangle + S12) under it. Armed: kCaution fill, black word (CONFIRM), a S12 line and a 4 px
// black bar along the bottom that drains over the confirm window (only the vacated columns repaint).
// Fieldbook dress: the ticket, an inverted block inset by the 8 px side gutters (the gutters are painted in the ground).
constexpr int16_t kTicketInset = 8;
class ActionCell {
public:
    static constexpr int16_t kBarH = 4;
    void init(const Surface &s, int16_t y, int16_t h) { surf_ = s; y_ = y; h_ = h; invalidate(); }
    // `focused` false: the cell is not under the cursor (another row of the page is): plain ground, a 2 px kRule outline and
    // the verb and hint in kInk2, so the focus is never on two things at once.
    bool draw_idle(std::string_view verb, std::string_view hint, PaintBudget *bg = nullptr, bool focused = true);
    // `left_permille` 1000..0: the share of the window still left; `sub` is the line under the word.
    bool draw_armed(std::string_view word, std::string_view sub, int left_permille, PaintBudget *bg = nullptr);
    void invalidate() { e_.invalidate(); bar_px_ = -1; }

private:
    bool draw_ticket(uint32_t tag, std::string_view head, std::string_view sub,
                     uint16_t fill, uint16_t ink, uint16_t frame, bool armed, PaintBudget *bg);
    Surface surf_{};
    int16_t y_ = 0, h_ = 0;
    Elem e_;
    int16_t bar_px_ = -1;   // bar width drawn so far
};

// ---- ProgressBar ---------------------------------------------------------------------------------------------------------
// 3 px kRule track with a kFocus fill of done / total. Repaints only when the fill width changes (between steps).
class ProgressBar {
public:
    static constexpr int16_t kH = 3;
    void init(const Surface &s, int16_t x, int16_t y, int16_t w) { surf_ = s; x_ = x; y_ = y; w_ = w; px_ = -1; }
    void set(int done, int total);
    // The pixels set(done, total) would write now: 0 when the bar is already there (a budget asks before it paints).
    int cost(int done, int total) const;
    void invalidate() { px_ = -1; }

private:
    int px_for(int done, int total) const;
    Surface surf_{};
    int16_t x_ = 0, y_ = 0, w_ = 0, px_ = -1;
};

// ---- ResultGrid ----------------------------------------------------------------------------------------------------------
// A 60 px label strip (S12, dim, right-aligned at x55, 1 px rule at x60) and up to 5 verdict cells per row that flex-fill the
// rest (1 px gaps). A row whose cells carry a current is 40 px tall: the cell part is 24 px and under it one bracket per run
// of equal current (S12, dim, neutral: the verdict belongs to each voltage). A volt-only row is 26 px. A family's first row
// opens with a 2 px kRule section rule, counted in its height. A row that is the only cell of its unit and never ran spells
// the reason as the cell label. The focused unit lights the label strip (kFocusT, 3 px kFocus bar, kFocus label).
constexpr int kResultMaxCells = 5;
constexpr int16_t kResultLabelW = 54;                       // label strip, x0..53, rule at x54 (208 px canvas -> 5 cells x 30 px)
constexpr int16_t kResultLabelMinW = 5;                     // the narrowest fitted column (ResultRowSpec::label_w): cells from x6
// Worst case of strike_px in one 208 px grid row: a strike never exceeds its own cell and the cells tile what is right of the
// rule, so all five struck at once is the cell span (the headroom the page's one-row budget adds, ui_pages.hpp kFlightRowPx).
constexpr int kStrikeRowMaxPx = 208 - kResultLabelMinW - 1;
constexpr int16_t kSweepGap = 6;                           // the fixed gap between a chip's label and its "S" mark: one 12 px advance
constexpr int16_t kSweepMarkW = 12;                        // the "S" mark group: kSweepGap + one 6 px label glyph (ctx: result_layout cell_width)
constexpr int16_t kResultRowH = 26, kResultRowHCur = 40;    // volt-only and with-current row heights
// Worst case of the outlines in one row: the running step is one cell (a row never wears two), at most the whole span right
// of the rule and the tallest verdict part (a volt-only row under a section rule: 26 - 1).
constexpr int kMarkRowMaxPx = run_mark_px(208 - kResultLabelMinW - 1, kResultRowH - 1);
constexpr int16_t kResultSectionH = 2;                      // the rule above a family's first row
struct ResultCell {
    Verdict verdict = Verdict::Pending;
    std::string_view label;     // the volt text ("5V"), or the reason on a lone never-ran cell
    std::string_view current;   // "3A": brackets are drawn under the run of cells that share it; empty = volt-only
    bool sweep = false;         // a deep sweep ran on this chip's APDO: the dim "S" mark after the label (card summary cells only)
    uint8_t kind = 0;           // an OfferKind: the label leads with kKindCells blanks and the cell paints the badge on them
};
struct ResultRowSpec {
    std::string_view label;     // unit label, up to 9 chars at S12
    ResultCell cells[kResultMaxCells];
    uint8_t n = 0;
    bool section = false;       // 2 px rule above
    bool focus = false;         // the unit under the cursor
    int16_t label_w = 0;        // 0: the kResultLabelW strip, label right-aligned; else a column this wide, label left-aligned at x6
    std::string_view heading;   // the row's group: with section, a kResultHeadH overline replaces the 2 px rule (a pinned grid shows it on top)
    uint8_t label_kind = 0;     // an OfferKind: the label is that badge, grey while no cell is offered or run (the charger test's grids only)
    Verdict label_mark = Verdict::None;   // not None: the unit's deep sweep ran: the label in the verdict's ink + the dim "S" (SCP), or the
                                          // kind badge + the "S" in the verdict's ink (a PPS / AVS line)
};
constexpr int16_t kResultHeadH = 16;                        // a group heading: font-12 overline at x4 + hairline to the edge
constexpr int16_t result_section_h(const ResultRowSpec &r) {
    return r.section ? (r.heading.empty() ? kResultSectionH : kResultHeadH) : int16_t(0);
}
constexpr int16_t result_row_h(const ResultRowSpec &r) {
    bool cur = false;
    for (int i = 0; i < r.n; i++) cur = cur || !r.cells[i].current.empty();
    return static_cast<int16_t>((cur ? kResultRowHCur : kResultRowH) + result_section_h(r));
}
// A group heading band at y (kResultHeadH tall, every pixel written): the dim font-12 word at x4, a kRule hairline after it.
void draw_overline(const Surface &s, int16_t y, std::string_view text);
// A verdict cell's box on the surface.
struct CellRect {
    int16_t x = 0, y = 0, w = 0, h = 0;
};
// The Running outline of a labelled cell, on its own: `on` paints the kRunFrame px rim in kAccent, else the rim is wiped to
// `under` (the cell has no fill, so its base is the caller's background). run_mark_px(cell) pixels either way; the label is
// not touched as long as its ink stays off the rim (mark_hits_label; the grid's cells clear it: tests/test_kit.cpp).
void draw_run_mark(const Surface &s, const CellRect &cell, bool on, uint16_t under = kBg);
bool mark_hits_label(const CellRect &cell, std::string_view label, bool sweep = false);
// Cell i of n in a row whose verdict part starts at y and is vh tall (24 in a row with currents): for a mark over one cell.
CellRect result_cell_rect(const Surface &s, int16_t y, int16_t vh, int n, int i, int16_t label_w = 0);
// One row at y (h from result_row_h). Every pixel of the row is streamed exactly once, so repainting it needs no erase.
void draw_result_row(const Surface &s, int16_t y, int16_t h, std::string_view row_label, const ResultCell *cells, int n,
                     bool focus = false, bool section = false, int16_t label_w = 0, std::string_view heading = {},
                     uint8_t label_kind = 0, Verdict label_mark = Verdict::None);

// The scrolling body: rows of different heights from `first`, only whole rows draw. Each visible slot has a signature, so a
// repaint writes the rows that changed and nothing else (the grid repaints between steps, never inside one).
class ResultGrid {
public:
    using RowFn = void (*)(void *ctx, int index, ResultRowSpec &out);
    static constexpr int kMaxSlots = 8;
    // The grid fills y .. bottom of the surface. A different ctx than the last bind restarts at the top.
    void init(const Surface &s, int16_t y, int16_t bottom, RowFn fn, void *ctx);
    // A pinned heading: a kResultHeadH band at y names the group of the top row (ResultRowSpec::heading); rows start below it.
    void pin_heading(bool on) { pinned_ = on; head_sig_ = 0; }
    void set_count(int n) { count_ = n < 0 ? 0 : n; }
    int count() const { return count_; }
    // Scrolls (in whole rows, by pixel height) until `index` is fully visible; `lead` rows above it stay visible when they fit.
    void show(int index, int lead = 0);
    int first() const { return first_; }
    void set_first(int i) { first_ = i < 0 ? 0 : i; }
    void draw();
    // draw() in pieces of at most `budget_px` (a changed row costs width * height, a row whose verdicts alone changed only
    // its changed cells, the blank under the last row its area). `prefer` (a row index, -1 = none) is painted first. The
    // first piece of a call always paints, so a call progresses with any budget (`strict`: unless it exceeds the budget).
    // Returns the pixels painted; pending() says that something was left for the next call.
    int draw_some(int budget_px, int prefer = -1, bool strict = false);
    bool pending() const { return pending_; }
    void invalidate();
    // Marks dirty the visible rows that reach down to y or below (a toast pill floats over the bottom of the window: only the
    // rows under its band repaint, not the whole grid).
    void invalidate_from(int16_t y);
    // Rows fully visible from first(); y of the row `index` (-1 when it is not visible).
    int visible() const { return vis_; }
    int row_y(int index) const;
    // The Running outline's cheap path (the code still calls it the dot): the grid remembers where its one outline is on
    // screen, and moves it to the labelled cell the rows now call Running, run_mark_px of the cell an arrival and of the old
    // cell a departure, no budget. The caller runs it first in a tick (before
    // first() moves) so the dot moves with the step. The old dot leaves wherever it is (the cell then reads Pending until the
    // budgeted draw_some repaints its verdict); the new one arrives when its row is on screen where the rows put it, whether or
    // not its currents changed (they do not move the cell's top edge). A cell whose row is not on screen yet gets its dot from
    // draw_some, with the row. One Running cell at a time. Returns the pixels painted.
    int sync_dots();

private:
    Surface surf_{};
    int16_t y_ = 0, bottom_ = 0;
    bool pinned_ = false;
    uint32_t head_sig_ = 0;             // the pinned heading on screen (0: none)
    int16_t top() const { return static_cast<int16_t>(y_ + (pinned_ ? kResultHeadH : 0)); }
    RowFn fn_ = nullptr;
    void *ctx_ = nullptr;
    int count_ = 0, first_ = 0, vis_ = 0;
    int16_t end_y_ = -1;        // where the last drawn row ended
    uint32_t sig_[kMaxSlots] = {};      // the shape of the row painted in each slot (everything but the verdicts)
    uint16_t vd_[kMaxSlots] = {};       // ... and its cells' verdicts, base-9 digits (kit.cpp row_verdicts)
    uint32_t core_[kMaxSlots] = {};     // the place and cells of the row (sig_ without its height and currents): where a dot goes
    bool valid_[kMaxSlots] = {};
    bool pending_ = false;
    bool dot_on_ = false;               // the Running dot is on screen,
    bool dot_hit_ = false;              // ... its box touches the label's ink (a cell too short for the cheap erase),
    CellRect dot_cell_{};               // ... on this cell,
    int dot_slot_ = 0, dot_k_ = 0;      // ... of this slot's row, cell k
    void note_dot(const CellRect &cell, bool running, const ResultCell &c, int slot, int k);
};

// ---- HeroReadout ---------------------------------------------------------------------------------------------------------
// 48 / 64 px digits right-aligned in a `chars`-wide Field box whose RIGHT edge is `x`, with the unit in S24 on the digits'
// baseline 3 px behind it. `full` (first paint, a colour change, a repaint after an erase) re-initialises the field and draws
// the unit; otherwise only the characters that changed repaint.
struct HeroSpec {
    const Font *digits = nullptr;
    int16_t x = 0, y = 0;       // right edge of the digit box, top of the digit line
    uint8_t chars = 0;
    uint16_t color = kText;
    std::string_view unit;
};
void draw_hero(const Surface &s, Field &digits, const HeroSpec &h, std::string_view value, bool full = false);
// The fine hero (Running's walk and sweep rows): what `value` holds past the `chars` cells ("20.0" + "43") runs on in S24 on
// the digits' baseline, right behind the box at native cell offsets, the unit last; `tail` keeps those cells for the char diff.
// A value that fits the box is the plain hero (the tail cells erased first).
struct HeroTail {
    char cur[4] = {};
    uint8_t n = 0;   // cells on screen (digits + unit), 0 = plain
};
void draw_hero(const Surface &s, Field &digits, HeroTail &tail, const HeroSpec &h, std::string_view value, bool full = false);

// ---- Ladder ------------------------------------------------------------------------------------------------------------
// The charger test's Running volts axis (run_layout.hpp): a vertical scale zoomed on the step, the pass window as a bracket
// (kOkT fill, kOk top and bottom rules), the target tick(s) (2 px, each its own ink), the live VBUS as a horizontal needle, and
// font-12 volt labels left of the scale (a label closer than one text line to the one below it is dropped), and the scale's two ends
// (lo_mv, hi_mv) labelled at the axis' bottom and top (a mark's label closer than a line to an end label is dropped). It paints in
// panel pixels (ContentViewport::Pause) on the mapped box, so a 1 px rule keeps its row when a landscape rotation squeezes the
// content. Rows are repainted only where something moved: a needle move costs its old and new rows of the scale column, a
// new scale (rescales()) the columns of every row that differ plus the labels that moved (the whole box, label column included,
// after bind() or invalidate()), under the caller's budget, over several ticks if need be.
struct LadderGeom {   // native px from the box's left edge; the parts' x and w are from scale_x
    int16_t label_x, scale_x, axis_x, axis_w, bracket_x, bracket_w, tick_x, tick_w, tick_h, needle_x, needle_w, needle_h;
};
constexpr int kLadderMarks = 6;
struct LadderModel {
    int lo_mv = 0, hi_mv = 1;       // the scale: bottom .. top
    int band_lo = 0, band_hi = -1;  // the bracket; hi < lo = none
    uint8_t n = 0, dec = 1;         // marks, ascending in mV; the labels' decimals
    uint16_t mv[kLadderMarks] = {};
    uint16_t ink[kLadderMarks] = {};
};
// The row of mv on an axis h rows tall (0 = top, hi_mv), clamped to it.
constexpr int ladder_row(int mv, int lo_mv, int hi_mv, int h) {
    const int span = hi_mv > lo_mv ? hi_mv - lo_mv : 1;
    const int v = (mv < lo_mv ? lo_mv : mv > hi_mv ? hi_mv : mv) - lo_mv;
    const int r = (h - 1) - (v * (h - 1) + span / 2) / span;
    return r < 0 ? 0 : r > h - 1 ? h - 1 : r;
}
// The labels' tops on an axis h rows tall, in the marks' order (-1 = dropped: closer than the font's height to the last kept or to
// an end label).
void ladder_label_tops(const LadderModel &m, int h, int tick_h, int16_t (&top)[kLadderMarks]);
// The end labels' tops: hi_mv against the axis' top, lo_mv against its bottom.
int ladder_end_top(int h, bool top);
class Ladder {
public:
    // The box in logical coordinates of s; everything repaints (labels included).
    void bind(const Surface &s, int16_t x, int16_t y, int16_t w, int16_t h, const LadderGeom &g);
    void set(const LadderModel &m);       // what the scale shows: the rows that changed go dirty; a new scale, all of them
    void needle(int mv, uint16_t ink);    // the live reading, -1 = none
    int paint(int budget_px);             // the dirty rows, then the labels, within budget_px; returns the pixels painted
    bool pending() const;
    void invalidate() { mark_all(); }     // something else painted over the box (a toast's erase): all of it again
    unsigned rescales() const { return rescales_; }
    const LadderModel &model() const { return m_; }

private:
    void sync_size();
    void mark(int a, int b);
    void mark_all();
    // What a row shows is a function of the model and the needle; `shown_` is what the panel holds where no row is dirty, so a
    // dirty row repaints only the columns whose ink differs between the two (the needle's own columns, a tick's, a rule's).
    struct View {
        LadderModel m{};
        int needle_mv = -1;
        uint16_t needle_ink = 0;
    };
    View view() const { return {m_, needle_mv_, needle_ink_}; }
    uint32_t row_key(const View &v, int r) const;
    uint16_t ink_at(const View &v, uint32_t key, int sx) const;
    void bracket_rows(const LadderModel &m, int &a, int &b) const;
    void bracket_rows(int &a, int &b) const { bracket_rows(m_, a, b); }
    int tick_top(const LadderModel &m, int mv) const;
    int tick_top(int mv) const { return tick_top(m_, mv); }
    int needle_top(const LadderModel &m, int mv) const;
    int needle_top() const { return needle_top(m_, needle_mv_); }
    Surface surf_{};
    int16_t x_ = 0, y_ = 0, w_ = 0, h_ = 0;
    LadderGeom g_{};
    LadderModel m_{};
    Rect nat_{};                    // the mapped box the rows count in
    int needle_mv_ = -1;
    uint16_t needle_ink_ = 0;
    uint32_t dirty_[8] = {};        // native rows still to paint
    uint32_t blind_[8] = {};        // rows painted since shown_ was taken (a pass the budget cut short): they show a later model
    View shown_{};                  // what the panel shows on every row that is not dirty (valid when exact_)
    bool exact_ = false;            // shown_ holds: dirty rows repaint only their changed columns
    bool relabel_ = false;          // the model moved since the labels were last brought in line (pending until they are)
    bool full_ = true;              // the label column paints with the rows, the labels after them (bind, a new scale)
    bool scaled_ = false;           // a scale was set since bind (the next different one counts as a rescale)
    bool labels_due_ = false;       // the budget refused a label after the rows were down: still pending()
    static constexpr int kLabels = kLadderMarks + 2;   // the marks', then the bottom and the top end's
    int16_t lab_top_[kLabels] = {};
    uint32_t lab_sig_[kLabels] = {};
    unsigned rescales_ = 0;
};

}  // namespace k2::kit
