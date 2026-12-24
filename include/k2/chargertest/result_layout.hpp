// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Charger-test Results screen, pure layout: the run's steps become one row per protocol (a label plus
// chips), then the rows wrap into display lines. No drawing here; host-tested in tests/test_result_layout.cpp.
//   PD:        ONE block, labelled "PD" on its first line only (later lines have no label). In order: a chip per offered fixed
//              level ("5V 3A": the advertised current, from the PDO in the run evidence; PD2.0, PD3.x and EPR levels together,
//              ascending), then a chip per advertised PPS range ("PPS 3.3-11V" over its "3A"), then one per AVS range (SPR and
//              EPR, "AVS 15-28V"), coloured by the worst of the range's steps and its deep sweep. The range chips of one kind word
//              share lines (every PPS APDO on one "PPS" line, SPR and EPR AVS on one "AVS" line; Token::kind, the word is the
//              line's label, never stored in the text); once a sweep ran, that label wears the "S" mark in the worst sweep tone
//              of its chips (Token::sweep, line_sweep), as the SCP label does (user 2026-12-08). A kind the source never offered has no chip: no "None" rows.
//              Skipped EPR levels (cable, refused, over the monitor cap) have no chip in the Results grid (OemNotes::fold): they and the
//              placeholders of a kind not offered join the "Skipped" row, whose Steps page gives the reasons. The sweep has no chip of its own.
//   Legacy:    one chip per distinct target voltage ("9V"), so QC3 up and down steps collapse; SCP adds its limit ("10V 2.25A").
//   Xiaomi:    one row "Xiaomi" for the unit (the hunt steps): a chip per mode the chain unlocked, by the watts of
//              its new level ("55W"), no auth chip; with none, one "auth" chip: passed (finished, nothing went up) or skipped
//              (no SVID, no answer, stalled: the reason stays on the Steps page).
//   The words are k2/chargertest/step_label.hpp's, the same as the Running / Steps rows and the report card.
//   Protocols with nothing to show (not advertised, or no answer at 5 V) fold into one "No reply" row of words;
//   protocols that were only skipped (PD active, over the cap, ...) fold into one "Skipped" row.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include "k2/chargertest/charger_test.hpp"
#include "k2/chargertest/step_label.hpp"
#include "k2/chargertest/sweep.hpp"

namespace k2::result_layout {

// Partial = some steps of the range passed, some did not; Skip = nothing ran or measured (every step skipped, or a Light run only
// listed it). A PD offer the source advertises (advertised()) wears the pass look instead: the source has it, and a Light run says so.
enum class Tone : uint8_t { Pass, Fail, Partial, Pending, Dim, Caution, Skip };
// The shape that says the verdict without the colour: check (pass), cross (fail), tilde (mixed), dash (skip), dot (pending).
// '\x01' / '\x02' are the in-text check / cross markers of k2::draw_marked_text (include/k2/ui/text.hpp); a plain token has none (' ').
char mark(Tone);
// The tone rules, one table for every chip (fixed, range and legacy; docs/ui/UI_DESIGN.md "Charger test"). A chip covers one or
// more steps: a fixed level is one, a PPS / AVS range is all the steps sampling it, a legacy level is its up and down steps.
//   a step still to run                  -> Pending   dim
//   nothing sampled (every step skipped) -> Skip      grey, the glued tag says why
//   only listed (Light: not asked)       -> Skip      as above; beside a measured or skipped step it adds nothing
//                                           (5 V passed + 9 V listed = Pass)
//   a PD offer the source advertises     -> Pass      green, counted as `adv` (a pass for the tone only, never in a count's words)
//   every step passed                    -> Pass      green
//   some passed, or the source capped    -> Partial   amber ("~")
//   none passed                          -> Fail      red
// A Capped step (ct::Reason::Capped: the source plateaued below the target) counts as `capped`, not as `fail`.
// A caution step (a Pass that carries ct::Reason::Folded: the output folded back inside a sweep, ct::Reason::Dips: it dipped at one
// point and climbed back, ct::Reason::StepResolution: a step
// walk the source did not follow at its quantum, or ct::Reason::ProgCheck: a transition that broke a spec limit) counts as `capped` too, never as
// `pass` and never as `fail`: the source delivered every level, and one of them is worth a second look (amber, "CAUTION").
// A Skip step whose reason is Advertised or LightLevel (a Light run's listing) counts as `noted`, not as `skip`; an advertised PD
// offer (advertised()) is also counted in `adv`, which roll_up reads as a pass.
struct Tally { unsigned pass = 0, fail = 0, capped = 0, skip = 0, noted = 0, pending = 0, adv = 0; };
Tone roll_up(const Tally&);
// A Light run's listing: a Skip whose reason is Advertised or LightLevel (counted as `noted`).
bool noted(const charger_test::Step& s);
// A level nothing ran or measured: step `i` is a Skip (not a PD offer the source advertises, which stays green, and not a kind never
// offered), no step of its level ran, and its unit is not one "No reply" / "No D+/D-" / "no QC3+" names. These steps are the finished
// grid's Skipped lines, which list a level once and a family with no result once.
bool in_skipped(std::span<const charger_test::Step> steps, size_t i);
// Does the Steps page of row `r` list plan step `index`: row_has(), and for a unit split in two the part the step sits on (a VOOC level
// row has no level steps to divide).
struct CompactRow;
bool row_lists(const CompactRow& r, std::span<const charger_test::Step> steps, size_t index);
// The skip count of the strips, the shell summary (tools/charger_summary.py) and the web (ctgrid.js tallyOf): steps, as the pass and fail
// counts and "34/34" (run_progress) beside it are. A PD offer a Light run listed and a kind never offered are no skips.
unsigned skipped_count(std::span<const charger_test::Step> steps);
// A row skipped because its unit never answered (Skip, Request, ct::no_reply: VOOC NoAnswer, or a protocol's NoResponse / Unsupported): folds as "No reply", not "Skipped".
bool is_no_answer(const charger_test::Step& s);
// A D+/D- row skipped because the DCP check found the lines open (Reason::LinesOpen): folds as "No D+/D-", the one cause for the family.
bool is_lines_open(const charger_test::Step& s);
// A PD offer a Light run lists without asking for it (a fixed PDO, a PPS / AVS APDO, an EPR level the source listed): the source
// advertises it, so it is drawn with the pass look (kit::Verdict::Pass) while its band word stays LISTED. Not UFCS, SCP or a legacy level.
bool advertised(const charger_test::Step& s);
// A voltage fold the deep sweep found: a Pass that carries Reason::Folded (the sweep row, and the fixed rows of the same APDO
// that sit on the folded side), a step-walk miss (a Pass that carries Reason::StepResolution; an older journal holds it on a Fail,
// which stays a fail) or a transition flag (Reason::ProgCheck on a level row). A caution, drawn kit::Verdict::Partial.
bool caution(const charger_test::Step& s);
// The deep sweep's pass window: a passing sweep whose worst recorded |error| stays within it is a plain pass (green), beyond it a
// caution (amber). A passing sweep is never red: red is a failed step, so the chip, the header, the Steps footer and the report
// card agree (user decision 2026-11-16, the rule of the fold caution).
inline constexpr unsigned kSweepPassMv = 100;
// The worst recorded |error| over both parts of the APDO's sweep, mV (0 when no part closed): what the chip is graded by.
unsigned sweep_worst_mv(const ctsweep::View&, uint8_t alg, uint8_t pos);
// A passing sweep step (no fold or dip caution of its own) whose APDO's worst error passes kSweepPassMv: a caution by deviation. The two
// parts of a split PPS sweep share one APDO summary, so both read the same.
bool deviates(const charger_test::Step& s, const ctsweep::View&);
// The APDO's non-fold caution row: the step-walk miss (Pass + StepResolution) first, else the first level row that carries a transition
// flag (Pass + ProgCheck); null when there is none. Its note is charger_test::caution_text.
const charger_test::Step* step_caution(std::span<const charger_test::Step>, charger_test::Algorithm, uint8_t pos);
// A caution of either kind: the fold (Reason::Folded on the step) or a tracking deviation (the sweep view). Counts, notes and tones
// read this; the one-argument form above sees only the fold.
bool caution(const charger_test::Step& s, const ctsweep::View&);
// verdict_word with the view: a deviating sweep reads CAUTION as well.
const char* verdict_word(const charger_test::Step& s, const ctsweep::View&);
// The word of a step's verdict band (Step detail): PASS, CAUTION (a fold), FAIL, CAPPED (a Capped fail), SKIP, LISTED (Advertised), NOT RUN
// (LightLevel), RUNNING, PENDING. At most 7 characters: the band's font-24 word ends before the step's name.
const char* verdict_word(const charger_test::Step& s);
// A PD step of a kind the charger never offered (a plan placeholder skipped NoOffer with no PDO slot: EPR, SPR AVS, EPR AVS on an
// SPR-only list): it reads "not offered" (dim) on Results, Steps and Detail, never Skipped (user, 2026-11-28). An offer it could not
// use (NoOffer with a slot: no current at the target), a withdrawn offer and a cable or monitor limit stay skips.
bool never_offered(const charger_test::Step& s);

// The Running view's progress bar: rows the run executes. done = Pass and Fail rows (a caution is a pass that ran); total = every row
// that is not a Skip, so a plan-time skip (a Light run's advertised PD rows, a protocol the charger never offered) is never work, a fresh
// run reads 0 and a runtime skip of a pending row leaves the total instead of counting as done. total 0 draws an empty bar.
struct Progress { unsigned done = 0, total = 0; };
Progress run_progress(std::span<const charger_test::Step> steps);

struct Token {
    char text[16] = {};   // the longest chip, "3.3-21V 5.25A", is 13
    Tone tone = Tone::Dim;
    bool chip = false;   // boxed (verdict chip) or plain text (range / collapsed protocol name)
    bool glue = false;   // stays on the line of the previous token
    uint8_t kind = 0;    // a PD range chip: kKindPps / kKindSprAvs / kKindEprAvs (0: any other token). The grid names the kind as the line's
                         // label or as a badge on four cells before the volts: in the cell width but not in `text`
    uint16_t mv = 0;     // the level a fixed or legacy chip stands for (0: a word or a probe); a range chip (kind != 0): its PDO slot.
                         // The Running grid finds the chip of the step in flight by it (a legacy chip merges the up and down steps)
    uint8_t sweep = 0;   // a range chip whose APDO ran (or runs) a deep sweep: 1 + the Tone of its sweep parts (0: none). The chip's
                         // line label wears the "+S" in the worst tone of its chips (line_sweep), as the SCP label does
    bool epr = false;    // a fixed EPR level: a family of its own, its chips share lines under the EPR badge (never a second PD line)
};
static_assert(sizeof(Token) == 24, "RowTokens and the Layout are sized by it");
inline constexpr uint8_t kKindPps = 1, kKindSprAvs = 2, kKindEprAvs = 3;
uint8_t kind_of(charger_test::Algorithm);   // the chip kind of a range algorithm; 0 for any other
charger_test::Algorithm kind_algorithm(uint8_t kind);   // back: Count for 0
const char* kind_word(uint8_t kind);   // "PPS" for kKindPps, "AVS" for both AVS kinds, "" for 0
// A bit per APDO position (1..15) that has a range chip on the Results grid, the block's line or its "Skipped" one.
uint16_t range_positions(std::span<const charger_test::Step>);
// The finished grid splits a unit's chips: Run = its row (something was measured), Unrun = its "Skipped" line (in_skipped).
// Whole = the Running grid and every other kind of row.
enum class Part : uint8_t { Whole, Run, Unrun };
struct Row {
    char label[9] = {};
    Tone label_tone = Tone::Dim;
    bool label_sweep = false;       // an SCP / QC3 / UFCS row: its deep sweep ran; the label wears the "S" mark and label_tone is the sweep's tone
    charger_test::Algorithm algorithm = charger_test::Algorithm::Count;   // Count: a collapsed row or a header
    bool header = false;            // section header row: no tokens, not openable
    bool probe = false;             // the Xiaomi row (algorithm Count): every hunt step (the chain row and its modes)
    bool pd = false;                // the PD block (algorithm = its lead PD algorithm): owns every PD step
    uint8_t pos = 0;                // Levels: the family's first level index, else 0
    uint16_t mv = 0;                // Levels: the claim bits, else 0
    bool levels = false;            // an OEM level row (CompactKind::Levels): the family's first row owns its lead unit, the others the rest
    bool fact = false;              // a fact row (CompactKind::Fact): owns the steps of its protocol (fact_of)
    Part part = Part::Whole;        // Unrun: a family's "Skipped" line: the family word, then the levels nothing was measured on
    uint8_t fact_of = 0;            // FactOf
    uint8_t first = 0, count = 0;   // tokens
};
inline constexpr size_t kMaxTokens = 80, kMaxRows = 31, kMaxLines = 48;   // a row index is 5 bits (CompactLine)
struct Layout {
    size_t token_count = 0, row_count = 0;   // before the arrays: member order is flash
    uint8_t cuts = 0;   // texts build() had to shorten to fit a Row label (8) or a Token (15), and tokens without room: always 0, a gate failure otherwise
    std::array<Token, kMaxTokens> tokens{};
    std::array<Row, kMaxRows> rows{};
};
struct Line {
    uint8_t row = 0, first = 0, count = 0;   // tokens first .. first+count of the layout
    bool head = false;                       // first line of its row: the label is drawn here
};
// glyph advance (the 12 px panel font, 6 px), chip padding, gap, width after the label, the mark cell every chip starts with;
// max_groups = most chips (a chip and the tags glued to it count once) on one line, 0 = no limit (the verdict grid: 5 cells).
// cells = the verdict grid: a line is `groups` EQUAL cells as wide as the widest volt text (a chip's text before its space, a
// word whole; the glued tags are not shown there) plus 2 * pad, one `gap` apart, in `avail` px in all.
// kind_cells = a range chip's kind word ("PPS ") is drawn in its cell (Running's column: no label strip); off, it is the line's label.
struct Metrics { int adv = 6, pad = 2, gap = 2, avail = 158, mark = 11, max_groups = 0; bool cells = false; bool kind_cells = true; };
// The Results / Running verdict grid wraps the layout into lines of at most 5 equal cells (8 px glyphs, 163 px beside the label
// strip, 1 px gaps). Shared with the gate's sweep of every passive label (tests/test_ui_no_truncation.cpp).
inline constexpr Metrics kGridMetrics{.adv = 8, .pad = 2, .gap = 1, .avail = 153, .max_groups = 5, .cells = true, .kind_cells = false};

// Results-tab sections. The finished grid (OemNotes::fold) draws them in display order (user, 2026-12-10): USB PD, QC / UFCS (QC2,
// QC2B, QC3, QC3B, QC3+, UFCS), then the vendor modes Huawei (FCP, SCP), Samsung (AFC), Xiaomi, OPPO (the VOOC family, vivo), then the
// identity facts of a PD source, then the folded rows. The Running grid keeps the run order (docs/features/CHARGER_TEST_FLOW.md: the D+/D-
// vendor modes run before PD) so its live row never jumps. Row labels hold 8 characters, so the headers are the short forms of the
// wizard's family names.
enum class Section : uint8_t { Huawei = 0, Samsung, Oppo, Xiaomi, OemPd, UsbPd, Qc, Count };
const char* section_name(Section);
Section section_of(charger_test::Algorithm);
// The grid's options and the run's facts. The Results show only facts that are a result or a caution about the run (user,
// 2026-12-10): the SV cap and "SOURCE rebalanced". Identity facts (QC label, OEM name, OPPO SVID, SCP cap, Mi auth) stay in the
// record and the shell.
struct OemNotes {
    bool headers = true;   // section separator rows; the dense Results grid leaves them out (a line is a unit there)
    // A legacy unit that never answered at 5 V, or was only skipped, folds into the trailing "No reply" / "Skipped" words row, and
    // the rows stand in display order (PD first). The Running grid keeps such a unit's row where the plan put it (fold = false): a row that jumps to the end when its unit
    // fails would take the finished rows from above the running one and shuffle the window mid-run.
    bool fold = true;
    // The SuperVOOC ceiling stage's result, the words of svooc_ceiling::format_row ("<=11.1V 10.9A 121W", "refused"): the highest
    // current limit the K2 asked for under which the charger kept the session going. Never a drawn current. nullptr = no stage ran.
    const char* svooc_cap = nullptr;
    // The VOOC family's ident command the detection row heard (svooc_ceiling::format_ident: "0xAC"): a passive "VOOC id" row at
    // every level. One ident proves the family, not the variant. nullptr = none heard.
    const char* vooc_ident = nullptr;
    unsigned rebalanced = 0;   // how often the source re-announced its list mid-run (budget-reannounce-mid-run): a passive "SOURCE rebalanced Nx" row
    // The run dropped its cable identity on a one-wire cable (pattern ra-on-the-cable-cc): a "SPOOF off: one-wire cable" caution row.
    bool one_wire = false;
    // Pd attaches whose cable-gated list ask (Get_Source_Cap) went unanswered or was refused: a "SOURCE list ask failed Nx" caution row
    // (the run went on with the list it had). Live only: the card does not carry it.
    unsigned caps_ask_miss = 0;
    // OEM levels by their watts (oem_watts.hpp): the VOOC family's units (VOOC, SVOOC, SVOOC65; one shared detection) read as
    // level rows, "VOOC" [detection, 20W] and "SVOOC" [50W 65W 100W 120W], each level chip claimed (Noted), not reached (Dim) or
    // not tested (Skip) by vooc_claims (oem_watts::claims of the ceiling stage; 0 = every level not tested). A family that never
    // answered folds as one word. Off (the Running grid): the plan's unit rows.
    bool vooc_watts = false;
    uint16_t vooc_claims = 0;
    // The Deep-only checks (user 2026-12-15): "Cable" (the top current offered under no e-marker, a 3 A and a 5 A EPR identity, or
    // skip; a flagged read in Caution), "D+/D-" (the 5 V divider) and "Switch" (PD, the legacy unit, PD back) rows after the facts,
    // before the folded rows; not openable. pdp_w: the charger's PDP for the 5 A note (0 = unknown). nullptr = none.
    const charger_test::DeepChecks* deep = nullptr;
    unsigned pdp_w = 0;
};

// The rows come from the steps alone. With OemNotes::fold (the finished grid) they stand in display order (the Section comment above);
// without it (the Running grid) in the order the runner executes them, so a row stands where the plan first runs one of its steps. A row is a protocol's steps (the PD block: every PD algorithm, Row::pd), or (the Xiaomi row, Row::probe)
// the hunt steps, wherever the planner put them. A PPS / AVS APDO's deep sweep steps belong to its range chip: the chip is the
// worst of the range steps and the sweep (the sweep's tracking error and fold come from `sweep`, the runner's record) and wears the
// "S" mark. The Running grid, the Results page and the Steps page read the same step list, so none keeps an order of its own.
void build(Layout&, std::span<const charger_test::Step>, const OemNotes& = {}, const ctsweep::View& sweep = {});
// Does step `s` belong to layout row `r`? The Xiaomi row owns the hunt steps; the PD block every PD step (fixed, PPS, AVS, sweeps,
// the revision rows of a Custom run); a VOOC level row the units it draws (the first row its lead unit, the later rows the other
// units of the family); any other protocol row the protocol's steps.
bool row_has(const Row& r, const charger_test::Step& s);
// Appends a fact row of plain words after the protocol rows (a note read from PD data: its OK lists the PD steps).
// Dropped when the layout is full.
void add_note(Layout&, const char* label, Tone, std::initializer_list<const char*> words);
// The Results summary card: the best passing mode of each protocol family, as words with volts and amps.
//   PD (fixed and PPS: amps = the advertised PDO current, or the requested one on the full-current PPS row; AVS: volts only,
//   ranked by the offer's limit), Mi (a mode the Xiaomi chain unlocked,
//   amps = its new current), QC / AFC / Huawei / OPPO / UFCS (D+/D- modes: volts only; SCP and UFCS read the claimed watts of
//   the level, oem_watts::step_mw: "SCP 22.5W", "UFCS 60W", never ranked as watts: the K2 drew none).
// Ranked by watts where both are known, then the volts-only families by voltage. A handshake without a voltage proof
// reads "VOOC ok" / "VOOC seen" (the VOOC family's word, never a unit's version). `mw` is 0 when no current is known. Returns the lines written (at most out.size()).
struct SummaryLine { char text[20] = {}; unsigned mw = 0; unsigned mv = 0; };
size_t summarize(std::span<const charger_test::Step>, std::span<SummaryLine> out);
// What a PPS / AVS range delivered, from its steps. The chip keeps the advertised range; this says how far the source got:
// lo = the lowest level that passed, hi = the highest reached (a passed target, or the measured ceiling of a Capped step),
// adv = the advertised maximum. `pos` = the PDO slot, or -1 for the row's most telling range: the first one that is not
// all-pass, else the last. An algorithm with no range steps reads adv_mv 0 and Tone::Skip. needs_load: some level was
// skipped for Reason::NeedsLoad and none failed plainly (pattern pps-off-at-no-load). floored / floor_mv: a low level
// failed because the output held a steady floor above it (Reason::Floored).
struct Reach {
    uint16_t lo_mv = 0, hi_mv = 0, adv_mv = 0;
    bool capped = false;
    bool folded = false;     // some level passed on the folded side of a fold the sweep found (Reason::Folded)
    uint16_t fold_mv = 0;    // the level the lowest such row measured
    bool floored = false;
    uint16_t floor_mv = 0;   // the level a Floored low row measured (the source's floor)
    bool needs_load = false;
    bool listed = false;     // the range was only advertised (a Light run): nothing measured, the source has it
    Tone tone = Tone::Skip;
};
Reach reach(std::span<const charger_test::Step>, charger_test::Algorithm, int pos = -1);
// The footer words after "<label>: " (at most 18 characters, so a 9-character label still fits 27): "caps 19.4V of 21V",
// "reached 5-21V", "max 13V of 21V", "none reached", "not run", "advertised" (a Light run's listing), "needs load" (or "needs load >13V" after some levels passed:
// the highest that did), "floor at 5V" (a low edge the source cannot reach), "folds to 19.4V" (a level passed on the folded side of a sweep's fold). Levels at 0.1 V.
step_label::Text reach_footer(const Reach&);
// A range line's Results footer (user, 2026-11-28): its reach, then the counts of the line's steps ("PPS: 3.3-11V, 38/39 pass"); the
// counts go when they do not fit kFooterChars beside the reach (the reach wins). `line` is the footer so far ("PPS: 3.3-11V").
step_label::Text with_counts(std::string_view line, unsigned pass, unsigned total);
// A Results row's footer and its Steps page's footer, "<row label>: n pass, m caution": the counts of the steps one row owns, the
// non-zero ones in the order pass, fail, caution, listed (a Light run's listing), skip; "no steps" when all are 0. The label goes
// when a count would not fit kFooterChars (the UI's footer band, kFooterCells) beside it; the first count that still does not fit ends the line.
inline constexpr unsigned kFooterChars = 27;
struct FamilyTally { unsigned pass = 0, caution = 0, fail = 0, listed = 0, skip = 0; };
step_label::Text family_footer(const char* label, const FamilyTally&);
// The Detail page's "Reached" value (at most 16): "5-19.4V of 21V", "5-21V"; empty when nothing passed.
step_label::Text reach_span(const Reach&);
int token_width(const Token&, const Metrics&);
int cell_width(const Token&, const Metrics&);   // the grid cell a token needs (Metrics::cells)
size_t wrap(const Layout&, const Metrics&, std::span<Line> out);
const char* display_name(charger_test::Algorithm);

// Compact persistent representation for ChargerTestPage: step-backed rows store only their key (6 B) and regenerate their
// tokens on demand from Runner::steps(), avoiding a 2.2 KB persistent Layout inside the page arena.
inline constexpr size_t kMaxRowTokens = 24;   // the PD "Skipped" line takes 23: the family word, then up to 11 PDO chips, each with a glued tag
inline constexpr size_t kCompactPoolBytes = 200;
inline constexpr size_t kMaxFactTokens = 24;

enum class CompactKind : uint8_t {
    Header, Probe, Pd, Word, Legacy, Fact, Collapsed,   // Word: one neutral word for the unit (row_word: "no QC3+", "Class A")
    Levels   // OEM level row (OemNotes::vooc_watts): algo = the family's lead unit, mv = packed claims, first/count = oem_watts::kLevels slice
};
struct CompactRow {
    CompactKind kind = CompactKind::Header;
    uint8_t algo = 0;      // charger_test::Algorithm, Section (Header), Tone (Collapsed label tone), Fact: bits 0..2 Tone, 3..4 FactOf
    uint16_t mv = 0;       // Pd: bit 0 = fold (skipped EPR levels get no chip), Fact label pool offset, or Collapsed (0=absent, 1=skipped, 2=lines open)
    uint8_t first = 0;     // Fact: first fact_tok index; Levels: first oem_watts::kLevels index
    uint8_t count = 0;     // Fact: fact_tok count; Levels: level count
    Part part = Part::Whole;
};
struct FactToken {
    uint8_t off = 0;       // byte offset in CompactGrid::pool (not null-terminated)
    uint8_t len_tone = 0;  // bits 0..4 length (0..17), bits 5..7 Tone
    uint8_t len() const { return len_tone & 31u; }
    Tone tone() const { return static_cast<Tone>(len_tone >> 5); }
};
struct CompactLine {
    uint16_t raw = 0;      // bits 0..4 row, bits 5..9 row-relative first token, bits 10..14 token count, bit 15 head
    static constexpr CompactLine make(uint8_t row, uint8_t first, uint8_t count, bool head) {
        return {uint16_t((row & 31u) | ((first & 31u) << 5) | ((count & 31u) << 10) | (head ? 0x8000u : 0u))};
    }
    uint8_t row() const { return raw & 31u; }
    uint8_t first() const { return (raw >> 5) & 31u; }
    uint8_t count() const { return (raw >> 10) & 31u; }
    bool head() const { return (raw & 0x8000u) != 0; }
};
struct CompactGrid {
    uint8_t row_count = 0, fact_count = 0, pool_used = 0, cuts = 0;   // before the arrays: member order is flash
    std::array<CompactRow, kMaxRows> rows{};
    std::array<FactToken, kMaxFactTokens> fact_toks{};
    std::array<char, kCompactPoolBytes> pool{};
    std::array<uint32_t, 4> collapsed_masks{};   // [0]=absent, [1]=skipped, [2]=lines open, [3]=not offered (PD steps only: 0)
};
struct RowTokens {
    [[gnu::noinline]] RowTokens();   // seven places make one; on the definition alone GCC ignores it for a constructor
    char label[10] = {};
    Tone label_tone = Tone::Dim;
    bool label_sweep = false;   // as Row::label_sweep
    uint8_t count = 0;
    std::array<Token, kMaxRowTokens> toks{};
};

size_t build_compact(CompactGrid&, const Metrics&, std::span<CompactLine> out_lines,
                     std::span<const charger_test::Step>, const OemNotes& = {}, const ctsweep::View& sweep = {});
bool row_has(const CompactRow&, const charger_test::Step&);   // as row_has(Row): what a Results row's Steps page lists
// The protocol a fact row is about (user, 2026-11-30): its Steps page lists that protocol's steps. Pd: SOURCE (read from PD data),
// every PD step; Vooc: SV cap, the VOOC family's units.
enum class FactOf : uint8_t { Pd, Vooc, Deep, Cable };   // Deep: a Deep check row, no steps of its own; Cable: the cable check's row
inline bool deep_fact(FactOf f) { return f == FactOf::Deep || f == FactOf::Cable; }
// The Cable row's OK toast (user 2026-12-15): what the reads say in words ("Over 3A w/o e-marker", "Same offer on every cable",
// "Offers follow the cable");
// flagged = a read is flagged (a caution toast).
const char* cable_note(const charger_test::DeepChecks&, unsigned pdp_w, bool& flagged);
inline FactOf fact_of(const CompactRow& r) { return static_cast<FactOf>(r.algo >> 3 & 3u); }
int row_section(const CompactGrid&, size_t row);
const char* row_label(const CompactGrid&, size_t row);
void row_tokens(const CompactGrid&, size_t row, std::span<const charger_test::Step>, const ctsweep::View&, RowTokens& out);
// What a Results line's Steps page lists, taken when the line opens (Steps opens only after the run). A PD line: the steps behind
// its chips (a range line its APDO's range steps and sweep parts, a fixed line exactly its levels). A folded row ("No reply",
// "Skipped", "No D+/D-"): the units it names, and on "Skipped" also the PD steps no chip stands for (an EPR level the fold dropped,
// a placeholder of a kind not offered, a revision row), so every PD step sits on exactly one line. All zero: no step.
struct LinePick {
    uint32_t lo = 0, hi = 0;   // the sort keys (level << 10 | plan index) of the line's first and last fixed chip: lo > hi or 0, none
    uint32_t units = 0;        // a folded row: its units (bit = Algorithm)
    uint16_t ranges = 0;       // the APDO slots that have a range chip (bit = PDO position)
    uint8_t pos = 0;           // the line's first range chip: its APDO slot (0: none)
    uint16_t mine = 0;         // the APDO slots of the line's range chips (bit = PDO position)
    bool rest = false;         // the PD steps no chip stands for
    bool none = false;         // with rest: the never-offered ones (the "None" row), else the skipped ones
    bool fold = false;         // the row's fold (CompactRow::mv bit 0): which EPR levels have a chip
    Part part = Part::Whole;   // a finished PD line: Run lists what was measured, Unrun what its "Skipped" line shows
    bool pd = false;           // a folded row that names the whole PD block
};
// `row` = row_tokens() of the PD block, `line` one of its lines; `part` = its CompactRow's.
LinePick line_pick(const RowTokens& row, const CompactLine& line, std::span<const charger_test::Step>, bool fold, Part part = Part::Whole);
// A folded row (CompactKind::Collapsed) of `g`; all zero for any other row.
LinePick collapsed_pick(const CompactGrid& g, size_t row, std::span<const charger_test::Step>);
// Does plan step `index` sit on the picked line? The steps must be the ones the pick read.
bool line_has(const LinePick&, std::span<const charger_test::Step>, size_t index);
// A range line's "S" mark (user 2026-12-08): true when a chip on line `line` of `row` swept, `out` = the worst sweep tone of them.
bool line_sweep(const RowTokens& row, const CompactLine& line, Tone& out);
// The algorithm of a PD line's range chip (the APDO at LinePick::pos; a Xiaomi mode row on the same slot is not it); Algorithm::Count: no
// range line.
charger_test::Algorithm line_algorithm(const LinePick&, std::span<const charger_test::Step>);
// The kind word of a PD line's footer on Results and on its Steps page: "PPS", "AVS", "EPR AVS" for a range line, "PD" otherwise.
const char* line_word(const LinePick&, std::span<const charger_test::Step>);
// A level row's Results footer (at most kFooterChars): "<label>: up to 120W claimed" (the top claimed level; "20W claimed" for a
// one-level row), "<label>: 50-120W not reached" (the ladder ran, no level claimed), "<label>: 50-120W not tested". The label
// goes when the words would not fit beside it. Empty for any other row kind.
step_label::Text levels_footer(const CompactRow&, const char* label);

}  // namespace k2::result_layout
