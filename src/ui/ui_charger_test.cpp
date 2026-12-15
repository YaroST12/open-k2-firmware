// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_setup_page.hpp"
#include "k2/core/loop_guard.hpp"
#include "k2/core/math_opt.hpp"
#include "k2/core/round.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/run_layout.hpp"
#include "k2/ui/run_view.hpp"
#include "k2/ui/ui_viewport.hpp"
#include "k2/ui/text.hpp"
#include "k2/core/gap_meter.hpp"
#include "k2/core/log.hpp"
#include "k2/core/strpack.hpp"
#include "k2/core/survey.hpp"
#include "k2/core/paint_meter.hpp"
#include "k2/core/rd_comeback.hpp"
#include "k2/core/rescan_bridge.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/pd/boot_ra.hpp"
#include "k2/pd/cable_fact.hpp"
#include "k2/chargertest/charger_journal_hw.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/pd_ccmode.hpp"
#include "k2/pd/link.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/pd/power_source.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/pd/transcap.hpp"
#include "k2/pd/transcap_reason.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/chargertest/report_card_deep.hpp"
#include "k2/chargertest/report_card_delta.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/ui/ui_cards.hpp"
#include "k2/chargertest/provenance.hpp"
#include "k2/chargertest/run_events.hpp"
#include "k2/ui/result_tone.hpp"
#include "k2/core/scratch.hpp"
#include "k2/chargertest/pd_version.hpp"
#include "k2/chargertest/prog_check.hpp"
#include "k2/chargertest/step_label.hpp"
#include "k2/chargertest/oem_watts.hpp"
#include "k2/core/storage.hpp"
#include "k2/ui/uiprefs.hpp"
#include "k2/chargertest/spec_chain.hpp"
#if K2_PDSPEC
#include "k2/ui/pd_spec_session.hpp"
#endif
#include "k2/drivers/usb.hpp"
#include "k2/fastcharge/fastcharge.hpp"
#include "k2/fastcharge/svooc_trig.hpp"
#include <algorithm>
#include <bit>
#include <cstring>

namespace k2 {
// A reason as the screen words it: charger_test::refusal_words() owns the words (the shared name, shortened where the
// 26-27 cell lines need it); the log line of a START preflight refusal says the same words.
namespace {
namespace ct = charger_test;
using A = ct::Algorithm;
// Run events for the live debug stream (docs/architecture/DEBUG_STREAMING.md, k2/chargertest/run_events.hpp): the row whose RowStart went out last, so a
// row that starts without a hook of its own (the 5 V rows) is still announced exactly once.
constexpr uint16_t kNoRow = 0xFFFF;
uint16_t g_ev_row = kNoRow;
uint8_t ev8(size_t v) { return static_cast<uint8_t>(std::min<size_t>(v, 255)); }
// The families, in the default run order (docs/features/CHARGER_TEST_FLOW.md): OEM vendor modes by company, then USB PD, then the
// legacy / standard D+/D- protocols. Xiaomi / Redmi has no algorithm bit of its own: its rows (the SVID 0x2717 chain row and the
// modes it unlocks) are planned inside the PD unit, so its row follows the PD selection and cannot be toggled alone.
constexpr int kFamHuawei = 0, kFamSamsung = 1, kFamOppo = 2, kFamXiaomi = 3, kFamPd = 4;
constexpr uint32_t kFamilies[] = {
    ct::bit(A::Fcp) | ct::bit(A::Scp),
    ct::bit(A::Afc),
    ct::bit(A::Vooc) | ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65) | ct::bit(A::Vivo),
    0,
    ct::kPdFixedAlgorithms | ct::kPpsAlgorithms,
    ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Qc3Plus) | ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3ClassB) | ct::bit(A::Ufcs)   // Class B (20 V) is part of the QC family
};
using runlay::kFamilyNames;
// A family name is a Custom / Steps row text (16 px, x28 up to the count tail) and the Steps header title ("<name> steps").
static_assert(all_fit(kFamilyNames, kSmallAdvPx, 112), "a family name is wider than its row");
// Running's step chip (run_layout.hpp): the name in font 16 inside the 2 px rim with 2 px each side, else font 12; an interlude
// or a handshake name always takes the 16 px font.
constexpr unsigned kChipBigCells = (runlay::kRightW - 4 * kit::kRunFrame) / kSmallAdvPx;    // 15
constexpr unsigned kChipSmallCells = (runlay::kRightW - 4 * kit::kRunFrame) / kLabelAdv;   // 20
static_assert(step_label::kInterludeCells <= kChipBigCells, "an interlude name is wider than the chip");
static_assert(ChargerTestPage::kAnnouncePx == runlay::kRightW * runlay::kChipH, "the announce budget is the chip");
static_assert(runlay::kLimitCells == runview::kLimitCells && runlay::kPhaseCells == runview::kPhaseCells && runlay::kErrCells == runview::kErrCells,
              "the run_view texts and their boxes");
// A walk's six levels in the cells: two rows of three.
constexpr int kWalkPerRow = 3, kWalkRows = (ct::kStepWalkCount + 1) / kWalkPerRow;
static_assert(kWalkRows * kWalkPerRow == ct::kStepWalkCount + 1, "the walk's levels fill its rows");
// The ladder's parts (run_layout.hpp: the user tunes them).
constexpr kit::LadderGeom kLadderGeom{runlay::kLadLabelX, runlay::kLadScaleX, runlay::kLadAxisX, runlay::kLadAxisW, runlay::kLadBracketX, runlay::kLadBracketW,
                                      runlay::kLadTickX, runlay::kLadTickW, runlay::kLadTickH, runlay::kLadNeedleX, runlay::kLadNeedleW, runlay::kLadNeedleH};
// Running's cells grid wraps the unit's chips to the right column: the cells right of the narrowest label column.
constexpr result_layout::Metrics kRunMetrics{.adv = 8, .pad = 2, .gap = 1, .avail = runlay::kSubW - kit::kResultLabelMinW - 1, .max_groups = 5,
                                             .cells = true};
// Tests rows (wizard step 1): 0..3 the presets, 4 "Custom...", 5 "Last results" once a run exists, then "Settings" (the charger
// test settings page, CtSettingsPage: the same page as the K2 page's Charger test row; the level is set there, 2026-12-05).
// Custom rows: 0..kFamilyCount-1 the families, then "Done" (row kFamilyCount).
constexpr int kFamilyCount = 6, kPresetFirst = 0, kPresets = 4, kCustomRow = 4, kViewRow = 5;
constexpr int settings_row(bool has_run) { return kViewRow + (has_run ? 1 : 0); }
// Review: only START (index 0).
// Review's "Last result": the card and its title, read again when the card database or the charger's list changed. File scope,
// not page members: the page is the arena's largest, and the state is a cache (enter() drops it).
struct LastResult {
    uint16_t no;
    uint16_t open;     // the card the Cards page is asked to open on its results (take_ct_open_card)
    uint32_t gen, fp;
    bool known;
    uint8_t len;
    char name[32];
    std::string_view title() const { return {name, len}; }
};
constinit LastResult g_last{};
constexpr int kStartRow = 0;
// The presets are subsets of "All tests" (the default set, Class B included): PD = the PD family (its Xiaomi rows ride
// along), Legacy = every D+/D- family (OEM vendor modes + QC / UFCS), Vendor modes = the OEM D+/D- families only.
constexpr const char* kPresetNames[kPresets] = {K2_P("All tests"), K2_P("PD only"), K2_P("Legacy only"), K2_P("Vendor modes")};
// The 12 px note under the focused row (x28 .. 202, 29 chars): the protocols the preset covers.
constexpr const char* kPresetNotes[kPresets] = {K2_P("PD, QC, UFCS, vendor modes"), K2_P("PD fixed, PPS, EPR, Xiaomi"),
                                                K2_P("QC, UFCS, vendor modes"), K2_P("Huawei, Samsung, OPPO, vivo")};
static_assert(all_fit_p(kPresetNotes, kLabelAdv, kit::kNoteMaxPx), "a preset note is wider than the row note");
static_assert(all_fit_p(kPresetNames, kSmallAdvPx, 150), "a preset name is wider than its row");
// The count is a byte (ev8 clamps at 255): its three digits fit beside the widest name.
static_assert(all_fit_p(kPresetNames, kSmallAdvPx, kit::kTailX - kit::kTextX - 3 * int(kSmallAdvPx) - 4), "a preset count would touch its name");
// The planned re-attach (rdintent::plan_reattach) is announced on the footer of the START confirmation, never as a warning or a
// stage of its own (27 characters at most): the second press goes straight on.
constexpr const char* kReattachConfirm = K2_P("Press again. K2 blinks once");
static_assert(fits_px_p(kSmallAdvPx, kReattachConfirm, 216), "the re-attach confirmation is wider than the footer");
// The level words on Review (charger_test::Level order: Medium, Light, Deep).
constexpr const char *kLevelItems[ct::kLevelCount] = {K2_P("Light"), K2_P("Medium"), "Deep"};
constexpr int level_segment(ct::Level l) { return l == ct::Level::Light ? 0 : l == ct::Level::Medium ? 1 : 2; }
static_assert(level_segment(ct::next_level(ct::Level::Light)) == 1 && level_segment(ct::next_level(ct::Level::Medium)) == 2 &&
              level_segment(ct::next_level(ct::Level::Deep)) == 0, "OK steps the level to the right and wraps");
static_assert(all_fit_p(kLevelItems, kSmallAdvPx, 18 * kSmallAdvPx), "a Level word is wider than its value cell");
// A row whose engine times its own pulses stops the screen for the length of the handshake (the engine window the LCD idle hook
// does not serve, Runner::paint_blocked; Engine::blocks_paint names the protocols). The step chip says why (announce), painted before
// the engine starts and left alone until the window ends; never a toast over Running. Protocols with no such window say nothing: the
// QC2 / QC3 / QC3+ handshake is served from the idle hook and never stops the screen. The chip's big font holds kChipBigCells.
// k2-plain-begin: tests search the chip for these words
constexpr const char* kFcpWords = "FCP: handshake";
constexpr const char* kScpWords = "SCP: handshake";
constexpr const char* kVoocWords = "OPPO: listening";
constexpr const char* kUfcsWords = "UFCS: handshake";
constexpr const char* kVivoWords = "VIVO: handshake";
// k2-plain-end
constexpr const char* kHandshakeWords[] = {kFcpWords, kScpWords, kVoocWords, kUfcsWords, kVivoWords};
static_assert(all_fit(kHandshakeWords, kSmallAdvPx, kChipBigCells * kSmallAdvPx), "a handshake line is wider than the step chip");
const char* handshake_words(fc::Proto p) {
    switch (p) {
    case fc::Proto::Fcp: return kFcpWords;
    case fc::Proto::Scp: return kScpWords;
    case fc::Proto::Vooc: case fc::Proto::SuperVooc: case fc::Proto::SuperVooc65: return kVoocWords;
    case fc::Proto::Ufcs: return kUfcsWords;
    case fc::Proto::Vivo: return kVivoWords;
    default: return nullptr;
    }
}
// The Rd gap of the planned re-attach (measured on the lab recipe: 30 ms is enough for the charger to drop VBUS, and the cable
// look follows the fresh attach) and how long the charger's new contract is awaited before the run goes on regardless.
constexpr uint32_t kReattachGapMs = 30;
constexpr uint32_t kReattachWaitMs = 5000;
// How long the arm waits for the source's own claim (the probe's own bound is 1 s) before the offer's shape decides alone.
constexpr uint32_t kClaimWaitMs = 1000;
constexpr uint32_t kPresetMasks[kPresets] = {
    ct::kDefaultAlgorithms, ct::kDefaultAlgorithms & kFamilies[kFamPd],
    ct::kDefaultAlgorithms & ~kFamilies[kFamPd],
    kFamilies[kFamHuawei] | kFamilies[kFamSamsung] | kFamilies[kFamOppo]};
// Settings > Huawei/Samsung tests off: the first two families (FCP + SCP, AFC) are in no preset, no Custom row and no draft.
static_assert(kFamHuawei == 0 && kFamSamsung == 1, "the hidden families are the first Custom rows");
constexpr uint32_t kLegacyBits = kFamilies[kFamHuawei] | kFamilies[kFamSamsung];
bool legacy_hidden() { return !uiprefs::legacy_units_shown; }
int fam_skip() { return legacy_hidden() ? 2 : 0; }   // Custom row 0 is family fam_skip()
int family_rows() { return kFamilyCount - fam_skip(); }
uint32_t preset_mask(int p) { return legacy_hidden() ? kPresetMasks[p] & ~kLegacyBits : kPresetMasks[p]; }
// The preset row the selection equals (1-based row), 0 = none: "Custom..." carries the pill then.
int preset_row_of(uint32_t selected) {
    for (int n = 0; n < kPresets; ++n) if (preset_mask(n) == selected) return n + 1;
    return 0;
}
// An explicit unit list names the units the switch hides: their algorithm bit rides along for that run.
uint32_t hidden_unit_bit(ct::Unit u) {
    return u == ct::Unit::Fcp ? ct::bit(A::Fcp) : u == ct::Unit::Scp ? ct::bit(A::Scp) : u == ct::Unit::Afc ? ct::bit(A::Afc) : 0;
}
constexpr int kBestChars = 25;   // the Results best line: 16 px (8 px cells) in the 200 px beside the page margins
// An FC word of 3+ cells is never narrower than its badge (the worst, SVOOC65: 7 cells 56 px, badge 46 px); a 2-cell word takes a spare cell.
static_assert(kit::kind_badge_w(3) <= 3 * int(kSmallAdvPx) && kit::kind_badge_w(7) <= 7 * int(kSmallAdvPx) && kit::kind_badge_w(2) <= 3 * int(kSmallAdvPx));
using result_layout::kGridMetrics;
static_assert((kFamilies[0] | kFamilies[1] | kFamilies[2] | kFamilies[3] | kFamilies[4] | kFamilies[5]) == ct::kDefaultAlgorithms);
static_assert(kPresetMasks[3] != 0 && (kPresetMasks[3] & ct::kDefaultAlgorithms) == kPresetMasks[3]);
int family(A a) {
    for (int n = 0; n < kFamilyCount; ++n) if (kFamilies[n] & ct::bit(a)) return n;
    return -1;
}
// The family a result step belongs to: the Xiaomi rows are PD requests but read under Xiaomi / Redmi.
int family(const ct::Step& s) { return s.hunt ? kFamXiaomi : family(s.algorithm); }
// The Ra guard reads the lines while the identity can still be picked and START pressed, with the K2 passive.
bool guard_stage(ChargerTestPage::Stage s) { return s == ChargerTestPage::Stage::Cable || s == ChargerTestPage::Stage::Review; }
// A step-1 stage: the Tests list, its Custom sub-list, or one family's Group.
bool tests_stage(ChargerTestPage::Stage s) {
    return s == ChargerTestPage::Stage::Algorithms || s == ChargerTestPage::Stage::Custom || s == ChargerTestPage::Stage::Group;
}
unsigned selected(uint32_t mask) { return std::popcount(mask); }
// The footer line for a refused START. "tool busy" alone does not say which tool or what to do: Ui::busy_reason() does.
// A wrong voltage under a live PDO 1 contract names the measured level (the log line carries the full phrase).
void review_refusal(ct::Reason r, const char* busy, int vbus_mv, StrBuf<32>& out) {
    if (r == ct::Reason::Busy && busy) { out.put(busy); return; }
    char buf[32];
    const size_t n = ct::refusal_footer_text(r, vbus_mv, buf);
    out.put(std::string_view(buf, n));
}
unsigned entries(uint32_t mask) {
    return selected(mask & ~kFamilies[kFamPd]) + bool(mask & ct::kPdFixedAlgorithms) + bool(mask & ct::kPpsAlgorithms);
}
// The footer's words for a D+/D- row skipped because the lines read open: both causes (a one-sided plug, a charge-only cable) in the footer's cells.
constexpr std::string_view kLinesOpenFooter = "Open. Flip or data cable";   // k2-plain: size() checked below
static_assert(kLinesOpenFooter.size() <= static_cast<size_t>(kFooterCells), "the lines-open footer is wider than the footer line");
constexpr std::string_view kNotOfferedFooter = "Not offered by charger";   // k2-plain: size() checked below; the "None" row, never a skip
static_assert(kNotOfferedFooter.size() <= static_cast<size_t>(kFooterCells), "the not-offered footer is wider than the footer line");
// The footer pill paints font 12 in the 208 px body less 24 px: kFooterChars (27, the reach + counts bound) fits it (30 cells).
static_assert(result_layout::kFooterChars * kLabelAdv <= 208 - 24, "a kFooterChars footer is wider than the footer pill");
const char* detail_name(const ct::Step& s) { return ct::reason_words(s); }
// A skipped or never-run step measured nothing worth showing: the voltage it carries is the source's idle level, not a reading.
bool measured_shown(const ct::Step& s) {
    return s.measured_mv && s.verdict != ct::Verdict::Skip && s.verdict != ct::Verdict::Pending;
}
[[gnu::noinline]] void put_measured_v(StrBufBase& b, uint16_t& col, const ct::Step& s, int decimals) {
    if (measured_shown(s)) { b.put_fixed(s.measured_mv, decimals).put_char('V'); col = kVolt; }
    else { b.put("n/a"); col = kFaint; }
}
// A caution by tracking (a passing sweep whose worst error passes the pass window, result_layout::deviates): the reason words, "off 450mV".
void put_off(StrBufBase& b, const ctsweep::View& v, const ct::Step& s) {
    b.put("off ").put_u32(result_layout::sweep_worst_mv(v, static_cast<uint8_t>(s.algorithm), s.pos)).put("mV");
}
// A verdict word in sentence case ("CAUTION" -> "Caution", "NOT OFFERED" -> "Not offered"): a note or a toast, never an upper-case head.
void put_sentence(StrBufBase& b, const char* word) {
    bool first = true;
    strpack::for_cstr(word, [&](char c) { b.put_char(first || c < 'A' || c > 'Z' ? c : char(c - 'A' + 'a')); first = false; });
}
// ": <reason>" behind a step's verdict word: the tracking deviation, the walk's caution, else the refusal or skip words (none for a pass).
void put_step_reason(StrBufBase& b, const ct::Step& s, const ctsweep::View& view) {
    const bool listing = result_layout::noted(s), none = result_layout::never_offered(s);
    char wk[28] = {};
    if (result_layout::deviates(s, view)) { b.put(": "); put_off(b, view, s); return; }
    if (ct::caution_text(s, wk)) { b.put(": ").put(wk); return; }
    if (!result_layout::caution(s, view) && (listing || none || (s.verdict != ct::Verdict::Fail && s.verdict != ct::Verdict::Skip))) return;
    const char* r = detail_name(s);
    if (r && *r) b.put(": ").put(r);
}
// pass / fail / skip by verdict; a caution (a Pass that carries Reason::Folded, a voltage fold the sweep found, or a passing sweep
// whose worst error passes 100 mV, result_layout::deviates) is its own count: neither a pass nor a fail. A Capped step stays a fail
// by verdict, as it always counted. The sweep view is the Results grid's: a chip and its counts read one rule.
struct Counts {
    unsigned pass = 0, fail = 0, skip = 0, caution = 0, listed = 0, adv = 0, total = 0;   // listed, adv: a Light run's listing (also in skip)
    unsigned none = 0;   // never offered (result_layout::never_offered, the "None" row), also in skip: the headers' skip count leaves it out
    // The headers' S: steps whose VerdictCell is a skip (vmap), neither the "None" row nor a Light run's listing.
    unsigned skip_cells() const { return skip - none - listed; }
};
// The Steps page's one filter: a PD line or folded row the steps behind it (`line`, result_layout::line_has), else the picked grid
// row (`row`, result_layout::row_has; a fact row its protocol's steps) within its protocol family (`f`, -1 none); neither: every step.
bool listed(std::span<const ct::Step> steps, size_t n, const result_layout::CompactRow* row, int f, const result_layout::LinePick* line) {
    if (line) return result_layout::line_has(*line, steps, n);
    return (!row || result_layout::row_has(*row, steps[n])) && (f < 0 || family(steps[n]) == f);
}
Counts counts(const ct::Runner& runner, const result_layout::CompactRow* row = nullptr, int f = -1, const result_layout::LinePick* line = nullptr) {
    Counts out;
    const auto view = runner.sweep_view();
    const auto steps = runner.steps();
    for (size_t n = 0; n < steps.size(); ++n) {
        const auto& s = steps[n];
        if (!listed(steps, n, row, f, line)) continue;
        ++out.total;
        const bool caution = result_layout::caution(s, view);
        out.caution += caution;
        out.pass += s.verdict == ct::Verdict::Pass && !caution;
        out.fail += s.verdict == ct::Verdict::Fail;
        out.listed += result_layout::noted(s);
        out.adv += result_layout::advertised(s);
        out.none += result_layout::never_offered(s);
        out.skip += s.verdict == ct::Verdict::Skip;
    }
    return out;
}
// One slice of a grid's paint under the page budget: a whole row when the pass is fresh, else what is left. True when the
// budget wants the rest of the page held back until the next tick.
bool draw_grid_slice(kit::ResultGrid& grid, PaintBudget* pbg) {
    const int room = pbg ? (pbg->spent == 0 ? ChargerTestPage::kFlightRowPx : pbg->left()) : (1 << 30);
    const int drawn = grid.draw_some(room, -1, pbg && pbg->spent != 0);
    if (!pbg) return false;
    pbg->spent += drawn;
    if (grid.pending()) pbg->defer();
    return pbg->more;
}
}

// The K2 lives on the measured port: a pinned Rd (boot keys) or no host and VBUS at boot (a charger's A port through an A-to-C cable).
static bool self_supplied() { return fusb302::self_powered() || power_source::bus_powered(); }

pd::CableLimits ChargerTestSession::physical_cable() const {
    const auto& now = fusb302::physical_cable();
    if (now.observed) { seen_cable_mv_ = now.max_mv; seen_cable_ma_ = now.max_ma; seen_cable_ = true; return now; }
    if (!seen_cable_) return now;
    pd::CableLimits kept; kept.max_mv = seen_cable_mv_; kept.max_ma = seen_cable_ma_; kept.observed = true;
    return kept;
}

charger_test::Input ChargerTestSession::input(uint32_t now) const {
    charger_test::Input in;
    in.now = now; in.session = fusb302::session(); in.cap_mv = ctx_.cap_mv;
    const auto physical = physical_cable();
    in.cable_mv = physical.max_mv; in.cable_ma = physical.max_ma; in.cable_observed = physical.observed;
    in.reported = fusb302::source_revision(); in.pd_traffic = fusb302::pd_traffic(); in.pd_seen_attach = fusb302::pd_seen_attach();
    in.spoof_on = emk_spoof::active();
    in.oppo_auth = oppo_challenges();
    if (in.spoof_on && run_cable_.kind != ctcable::Kind::Off) { in.spoof_mv = run_facts_.max_mv; in.spoof_ma = run_facts_.max_ma; }   // the identity this run armed
    in.self_powered = self_supplied();
    in.vbus_mv = ctx_.pm_online ? ctx_.vbus_fast_mv : -1;
    in.ibus_ma = ctx_.pm_online ? static_cast<int>(std::min<uint32_t>(power::magnitude(ctx_.pm_avg.current_ma), INT32_MAX)) : 0;
    // No USB host: the K2 runs on this VBUS and its own draw crosses the shunt; only what is above it is a load.
    if (!usb::configured()) in.ibus_ma = std::max(0, in.ibus_ma - static_cast<int>(pd::kSelfSupplyAllowanceMa));
    in.inline_load = ctx_.inline_mode; in.fake = pd::is_fake(); in.busy = ctx_.ui->spoof_busy();
    in.loop_lock = loopguard::locked();   // the HID-cable loop 5 V lock: refuses the start, ends a run (Reason::Loop)
    in.pd = fusb302::sink_status();
    in.epr_info = &fusb302::epr_info_list();
    in.xm = &fusb302::xiaomi_trace();
    in.fc_caps = &fctrig::caps();
    const auto fs = fctrig::status();
    in.fc_state = fs.state; in.fc_fail = fs.fail; in.fc_tries = static_cast<uint8_t>(fs.tries);
    in.fc_ident = static_cast<uint8_t>(fs.ident);
    in.fc_adapter_mv = fs.adapter_mv; in.fc_held = fs.held;
    { const auto d = fastcharge::dcp_lines(); in.lines = d == fastcharge::DcpCheck::Open ? ct::Lines::Open : d == fastcharge::DcpCheck::Shorted ? ct::Lines::Short : ct::Lines::Unknown; }
    if constexpr (ct::kDividerCheck) in.divider = runner_.level() == ct::Level::Deep ? ct::divider_of(fastcharge::lines()) : ct::Divider::Unknown;
    in.pd_quiet_ms = fusb302::pd_quiet_ms();
    in.caps_rx = fusb302::caps_count(); in.cable_quiet = survey::sop_quiet(); in.cable_read = cable_read();
    in.probe_done = fusb302::probe_status().state != pd::ProbeState::Running;
    // D+/D- free for the ceiling stage (only the release before it waits on this).
    if (runner_.state() == ct::State::Releasing) in.lines_free = svooc_trig::lines_free();
    // The SVOOC ceiling stage's view of the trigger (the snapshot is a copy: only while that stage is the state).
    if (runner_.state() == ct::State::Ceiling) {
        const auto sv = svooc_trig::snapshot();
        in.svooc.running = svooc_trig::running();
        in.svooc.judged = svooc_ceiling::ladder_judged(std::span<const svooc::Responder::Ask>(sv.asks.data(), sv.n_asks));
        in.svooc.abort = static_cast<uint8_t>(sv.report.abort);
        in.svooc.commands = static_cast<uint8_t>(std::min<uint32_t>(sv.report.commands, 255u));
        in.svooc_word = sv.ceiling_word; in.svooc_asks = sv.n_asks;
        in.svooc.quiet_ms = sv.quiet_ms;
        in.svooc_vmax_mv = static_cast<uint16_t>(std::clamp<int32_t>(sv.report.vbus_max_mv, 0, 0xFFFF));
        in.svooc_last_ms = sv.log.last_edge_ms;
    }
    return in;
}
// The transition capture records every request that moves the rail off the 5 V default (a PPS / AVS step, a fixed
// 9 V and up): the C135-style shut-offs happen right after an Accept and need VBUS and CC at sub-millisecond
// resolution. arm() is cheap and refuses by itself while another tool owns the overlay.
pd::Err ChargerTestSession::request_pd(pd::Choice c) {
    if (c.pos > 1 || c.mv > 5000) {
        const auto st = transcap::status();
        const auto run = runner_.run_id();
        const auto row = static_cast<uint16_t>(runner_.index());
        // Not over a capture still being written, nor over one an event of this row froze (its evidence: the step's verdict keeps it);
        // another row's finished capture (held for the web) is recorded over.
        if (transcap::may_record_over(st.state, st.keep, st.saved_seq, st.tag, run, row) && transcap::arm(c.pos, c.mv) == transcap::ArmResult::Ok) {
            capture_kept_ = false;   // a new recording: its row may keep it
            transcap::label(transcap::Tool::Charger, run, row, c.pos, c.mv);
        }
    }
    return fusb302::sink_request(c, true);
}
fc::Fail ChargerTestSession::request_fc(fc::Proto p, int mv, bool retarget, int ma) {
    const int ufcs_ma = p == fc::Proto::Ufcs ? ma : 0;   // a UFCS row's ma is its Request current (0 = the no-cable 2 A)
    if (!retarget) {
        fc_words_ = handshake_words(p);
        if (fc_words_ && view_) view_->announce(fc_words_);   // before the engine starts: nothing can be painted once it has
    }
    if (retarget) return fctrig::set_target(mv, true, ufcs_ma, p == fc::Proto::Scp ? ma : -1);
    // A PD-silent attach whose source is still announcing (quiet_ms below the caps' stale time) is not a contract; a load or a foreign sink still refuses.
    const bool silent_caps = ct::legacy_guard_override() && link::silent_caps_only_now();
    return fctrig::start(p, mv, true, silent_caps, ma, ufcs_ma);
}
fc::Fail ChargerTestSession::join_fc(fc::Proto p, int mv, int ma) {
    if (p == fc::Proto::Qc3 || p == fc::Proto::Qc3Plus) {
        const fc::Fail f = fctrig::join_qc3(p, mv);
        if (f != fc::Fail::None) fctrig::stop();   // the Runner's fallback opens the row's own session: the old one must not be live
        return f;
    }
    if (p != fc::Proto::Scp) return fc::Fail::Unsupported;
    fc_words_ = handshake_words(p);   // a fallback inside the engine opens SCP's own handshake window
    if (fc_words_ && view_) view_->announce(fc_words_);
    return fctrig::join_scp(mv, ma);
}
void ChargerTestSession::fc_keep(bool on) { fctrig::keep(on); }
void ChargerTestSession::legacy_only(bool on) { fusb302::legacy_only(on); }
void ChargerTestSession::pd_rescan() { fusb302::rescan(); }
// One unit's ends (docs/features/CHARGER_TEST_FLOW.md): detach = Rd off, the 5 V default, VBUS dark; attach = Rd on as a fresh attach, the
// sink either PD-active (the next caps get the automatic PDO 1 request, the START path) or PD-silent (legacy units).
void ChargerTestSession::detach() {
    K2LOG("[TEST] unit detach: Rd off, waiting for VBUS to go dark\n");
    runev::emit(runev::Code::Detach, ctx_.now, 1);
    fusb302::unit_detach();
}
void ChargerTestSession::attach(ct::Mode m) {
    K2LOG("[TEST] unit attach: Rd on, %s\n", m == ct::Mode::Legacy ? K2_P("PD-silent") : "PD");
    runev::emit(runev::Code::Attach, ctx_.now, static_cast<uint8_t>(m));
    att_req0_ = emk_spoof::requests();   // after identity(): a re-arm has just zeroed the count
    fusb302::unit_attach(m == ct::Mode::Legacy);
}
// A self-powered K2's boundary: the pinned Rd stays, CC stays closed, VBUS stays up (Soft_Reset for a Pd unit, PD-silent for a Legacy one).
void ChargerTestSession::hold(ct::Mode m) {
    K2LOG("[TEST] unit hold: Rd kept, %s\n", m == ct::Mode::Legacy ? K2_P("PD-silent") : K2_P("Soft_Reset"));
    runev::emit(runev::Code::Hold, ctx_.now, static_cast<uint8_t>(m));
    fusb302::unit_hold(m == ct::Mode::Legacy);
}
// The runner asks the charger who it is once, at 5 V in the live contract (fusb302 probe, one try per question,
// over in under a second). The answers are copied into the card identity before anything can wipe the caps.
// The source's own power claim in whole watts: the Source_Caps_Ext PDP of this attach, 0 when it was never asked or never answered
// (the probe's fallback PDP, the largest PDO, is no claim).
static uint32_t source_claim_w() {
    const auto& e = fusb302::ext().caps_ext;
    return e.valid ? e.pdp_w : 0u;
}
void ChargerTestSession::set_ident(pd::IdOut out, std::span<const uint32_t> vdos) {
    report_card::ident_encode(out, vdos, ident_);
}
bool ChargerTestSession::probe_identity(bool on) {
    if (on) {
        if (fusb302::probe_start()) return true;
        K2LOG("[PROBE] identity not asked: the probe was refused (sink busy or inline)\n");
        return false;   // ident_ stays NotAsked
    }
    fusb302::probe_abort();
    const auto st = fusb302::probe_status();
    // The Identity step's own outcome; an ACK keeps this probe's VDOs (an older answer the engine heard does not count).
    const pd::IdOut out = st.id == pd::IdOut::None ? pd::IdOut::NotAsked : st.id;
    set_ident(out, std::span<const uint32_t>(st.id_vdo.data(), st.id_n));
    K2LOG("[PROBE] identity %u (1 ack 2 nak 3 busy 4 not-supported 5 reject 6 wait 7 no-reply 8 tx-fail 9 reset 10 stopped 11 not-asked) "
          "vdos=%u id_header=%08X product=%08X\n", unsigned(out), unsigned(st.id_n), unsigned(st.id_vdo[0]), unsigned(st.id_vdo[2]));
    const auto r = pd::probe_result(st, fusb302::vdm(), fusb302::ext(), fusb302::caps());
    // After a 5 A identity was read the offer should have grown to the claim: when it did not, the run's evidence says so.
    if (run_cable_.kind != ctcable::Kind::Off && run_facts_.max_ma >= 5000 && source_claim_w() != 0) {
        const uint32_t best = rdintent::best_power_w(fusb302::caps());
        if (best != 0 && source_claim_w() >= best + rdintent::kClaimMarginW)
            K2LOG("[CT] offer still below the claim after the cable read: %u W of %u W\n", unsigned(best), unsigned(source_claim_w()));
    }
    if (card_id_.fp != 0) {
        if (r.vid != 0) { card_id_.vid = r.vid; card_id_.pid = r.pid; card_id_.sid = live_sid(r.vid, r.pid); }   // an unanswered probe keeps what capture_identity found
        card_id_.pdp_w = r.pdp_w;
        std::memcpy(mfr_, r.mfr, sizeof mfr_);
    }
    K2LOG("[PROBE] card id vid=%04X pid=%04X pdp=%uW mfr=\"%s\" ok=%u skipped=%u\n", unsigned(r.vid), unsigned(r.pid),
                 unsigned(r.pdp_w), r.mfr, unsigned(st.ok_mask), unsigned(st.skipped_mask));
    return false;
}
// EPR_Get_Source_Cap in SPR mode: the charger lists its EPR levels without an EPR entry (a cable that cannot carry EPR).
pd::Err ChargerTestSession::epr_info_ask() { return fusb302::epr_info_request(); }
// A source that read the cable may send its first list without the cable-gated PDOs (pd/caps_ask.hpp): the presented identity's SOP'
// Discover Identity was asked since this attach (a hold keeps the count: a Soft_Reset does not make the source forget the cable). A
// real e-marker is not asked for: the driver cannot tell a read on this attach from one kept across the re-attach (emark_keep).
bool ChargerTestSession::cable_read() const { return emk_spoof::active() && emk_spoof::requests() > att_req0_; }
pd::Err ChargerTestSession::ask_caps() {
    const pd::Err e = fusb302::refresh_source_caps();
    if (e == pd::Err::Ok) K2LOG("[CT] Get_Source_Cap: cable read (%u PDOs held)\n", unsigned(fusb302::caps().num_pdos));
    return e;
}
void ChargerTestSession::release(bool pd) {
    if (pd) fusb302::sink_release();
    else fctrig::stop();
}
// The SVOOC ceiling stage (docs/features/CHARGER_TEST_FLOW.md): the no-load trigger with the Probe responder (the 0x86 ladder asked
// of the adapter, never answered with a draw). `ports_busy` is false: this session is the owner and has released the family
// session before it asks. The trigger's own guards (50 mA, 5 V, the far-sink check, no PD) refuse by themselves.
uint8_t ChargerTestSession::ceiling_start() {
    svooc::Params p;
    p.profile = svooc::Profile::Probe;
    return static_cast<uint8_t>(svooc_trig::start(true, false, svooc_ceiling::kCapS, false, p));
}
void ChargerTestSession::ceiling_stop() { svooc_trig::stop(); }
// The hold start of every PD row (the Deep transition check reads it, the web reads every row's curve after the row): the row's own
// request armed the recorder (request_pd); the hold's start freezes it kPostMs on, so it holds the Accept, the ramp and the first of
// the hold. Not over a capture an earlier event of this row already froze.
static_assert(transcap::kPostUs == ct::progcheck::kPostMs * 1000, "the runner's hold timing assumes the recorder's post window");
bool ChargerTestSession::prog_begin(const ct::Step&) {
    if (transcap::status().state != transcap::State::Armed) return false;
    transcap::trigger(transcap::Reason::Voltage);   // a hold that then fails keeps this capture as its evidence
    if (!transcap::triggered()) return false;
    transcap::tag_flags(transcap::kTagHold);
    return true;
}
uint8_t ChargerTestSession::prog_take(const ct::Step& s) {
    const auto* rec = transcap::frozen();
    if (!rec) return 0;
    const bool avs = s.algorithm != ct::Algorithm::Pps;
    const auto o = ct::progcheck::measure(*rec, {avs, 0, int32_t(s.mv), ct::progcheck::kSpanMs * 1000, s.pos});
    if (!o.measured) return 0;
    K2LOG("[PCHK] PDO%u %umV flags=%u over=%d band=%d lag=%d out=%d err=%d creep=%d slew=%d\n", unsigned(s.pos), unsigned(s.mv), unsigned(o.flags),
          int(o.over_mv), int(o.band_us), o.lag_known ? int(o.lag_us) : 0, int(o.out_us), int(o.err_mv), o.creep_known ? int(o.creep_mv) : 0, int(o.slew_mv_ms));
    return o.flags;
}
// A row whose verdict stands but whose reason changed afterwards (the sweep closing marks its APDO's fixed rows, Reason::Folded): only
// the journal follows (the row's section is dirty, no flash here); the row's own events and log line went out when it ended.
void ChargerTestSession::amend(const ct::Step& s) {
    const auto idx = static_cast<size_t>(&s - runner_.steps().data());
    if (journal_active_ && !journal_closed_ && idx < runner_.steps().size()) charger_journal::hw::note(runner_.steps(), idx);
}
void ChargerTestSession::record(const ct::Step& s) {
    const auto idx = static_cast<size_t>(&s - runner_.steps().data());
    // The record is a flash write (a section file: an erase and some programs, with interrupts masked): never while a row is in
    // flight, and never inside this call either (the Runner is mid-decision, the PD link may be mid-exchange). It is only noted
    // here (the row's section is marked dirty, no flash); journal_pump() rewrites it, one file per tick, in the gap behind the row
    // once the link is quiet.
    if (journal_active_ && !journal_closed_ && idx < runner_.steps().size()) charger_journal::hw::note(runner_.steps(), idx);
    if (s.verdict == ct::Verdict::Pending) return;   // a withdrawn row a later re-announce brought back: the journal is dirty, no event
    // A failure skips every row behind it in one pass (55 on a full run): those rows are one run event and one log line per
    // range of equal reason, not one each, which overflowed the 16-event ring and the 1 KB log ring (hardware 2026-11-07).
    if (s.verdict == ct::Verdict::Skip) {
        if (idx < runner_.steps().size() && runev::skip(ctx_.now, static_cast<uint16_t>(idx), static_cast<uint16_t>(s.reason)))
            K2LOG("[TEST] rows from %u skipped: %s\n", unsigned(idx), detail_name(s));
        if (idx == g_ev_row) log_row_gap(idx, ctx_.now);   // a row that began and then ended as a skip (QC2 Class B "Class A") still ran
        return;
    }
    if (idx < runner_.steps().size()) {
        runev::emit(runev::Code::RowEnd, ctx_.now, ev8(idx), static_cast<uint16_t>(s.verdict), static_cast<uint16_t>(s.reason), s.measured_mv);
        runev::emit(runev::Code::RowEnd2, ctx_.now, ev8(idx), s.tries, s.mv, s.ma);
    }
    note_transition(s);
    K2LOG("[TEST] %s PDO%u target=%umV request=%umA measured=%umV %s %s\n",
        ct::name(s.algorithm), unsigned(s.pos), unsigned(s.mv), unsigned(s.ma), unsigned(s.measured_mv),
        ct::name(s.verdict), detail_name(s));
    // A deep-sweep row closes with its summary as numbers: the points, the peak and a fold-back (the summary text
    // would ride a %s, which the binlog cuts at 12 bytes - the numbers are the log, the prose is the strip footer).
    if (ct::is_sweep(s))
        if (const auto* rw = runner_.sweep_view().find(uint8_t(s.algorithm), s.pos, ct::sweep_low(s)))
            K2LOG("[SWEEP] PDO%u %u..%umV %u pts measured of %u 100mV cells %s %s peak=%umV at=%umV fold=%umV from=%umV\n",
                  unsigned(s.pos), unsigned(rw->lo_mv), unsigned(rw->hi_mv), runner_.sweep_view().measured(*rw), unsigned(rw->n),
                  ct::name(s.verdict), ct::name(s.reason),
                  unsigned(rw->sum.peak_mv), unsigned(rw->sum.peak_at_mv), unsigned(rw->sum.fold_mv), unsigned(rw->sum.fold_from_mv));
    log_row_gap(idx, ctx_.now);
}
// What held the loop while the row was in flight: the longest main-loop iteration (1 ms when healthy) and the longest
// gap between two UI ticks (20 ms when healthy), in ms since the row began. A big number names a blocking path.
// Same window: what painting cost the row (ms inside the lcd stream calls, wire wait included; pixels sent to the panel),
// what the file-system flash writes cost (ms inside page program / sector erase), and the longest continuous time the page
// wanted to paint and could not (an engine window the idle hook does not serve): the screen held still that long.
void ChargerTestSession::log_row_gap(size_t idx, uint32_t now) {
    const paint::Reading pw = paint::meter.window();
    K2LOG("[CT] gap row=%u loop=%ums ui=%ums paint=%ums px=%u fs=%ums blocked=%ums\n", unsigned(idx), unsigned(gap::loop.peak()),
          unsigned(gap::ui.peak()), unsigned(pw.paint_ms), unsigned(pw.px), unsigned(pw.fs_ms), unsigned(gap::blocked.peak(now)));
}
// pattern budget-reannounce-mid-run: the source re-announced its list mid-run and the PD rows were re-planned per row (the row in
// flight finished or was withdrawn, the still-offered rows follow the new list, the dropped ones read "withdrawn by source").
void ChargerTestSession::replan(unsigned follow, unsigned withdrawn, unsigned back) {
    K2LOG("[TEST] re-plan: %u rows follow, %u withdrawn, %u back\n", follow, withdrawn, back);
}
// The PD rows were planned again from a list heard later and the rows behind them moved: the section files that now hold other
// rows (count or layout) are rewritten, and the header that names them. Only noted here (a hash pass, no flash); journal_pump()
// writes them, one file per tick. The Runner does not request above 5 V before they are on flash (journal_ready()).
void ChargerTestSession::plan_changed() {
    if (journal_active_ && !journal_closed_) charger_journal::hw::note_plan(runner_.steps());
}
// The phase marker names a row by its place in the section files: until a replan's files are written an above-5 V request waits in
// the Baseline (no contract is held there), the page pumping them. A journal that is not live holds nothing back.
bool ChargerTestSession::journal_ready() {
    return !journal_active_ || journal_closed_ || !charger_journal::hw::plan_pending();
}
void ChargerTestSession::journal_waited(uint32_t ms) { K2LOG("[CJRN] wait-for-replan ms=%u\n", unsigned(ms)); }
// Behind the row (the Runner out of Requesting/Holding): ONE file per tick, only through charger_journal::write_ok - no PD message
// or VBUS change for kWriteQuietMs and the last Accept / PS_RDY kAfterContractMs old - so the main loop is never away from a
// live exchange (2026-11-08: a 2.2 s begin with a contract up cost the link) nor from the requests a source makes after a
// contract (2026-11-15: a Get_Sink_Cap 226 ms after PS_RDY waited for an arm write, 14.8 ms). A source that never goes quiet
// does not keep the records out for ever: after kJrWaitMs of waiting they go in one per tick regardless. A run that has ended writes without waiting (nothing is being negotiated any more). Nothing ever drains: no call
// writes more than one file, so no tick is longer than the slowest section (about 250 ms with a compaction, 100 to 150 ms usual).
namespace {
constexpr uint32_t kJrWaitMs = 1000;   // past the 95th percentile of the post-contract requests (charger_journal.hpp)
constexpr uint32_t kArmWaitMs = 5000;
// The journal's write gate on the live link (charger_journal::write_ok), `waited` ms after the write began to wait
bool journal_may_write(uint32_t now, uint32_t waited, uint32_t max_wait) {
    const pd::SinkStatus& s = fusb302::sink_status();
    return charger_journal::write_ok(pdtrace::since_activity_ms(), charger_journal::contract_age_ms(now, s.accept_at, s.ps_rdy_at),
                                     waited, max_wait);
}
}
void ChargerTestSession::journal_pump(uint32_t now) {
    if (!journal_active_ || journal_closed_ || arm_) return;
    if (!charger_journal::hw::pending()) { jr_wait_ms_ = 0; return; }
    if (runner_.quiet()) return;
    const bool ended = runner_.state() == ct::State::Done || runner_.state() == ct::State::Stopped;
    if (!ended) {
        if (!jr_wait_ms_) jr_wait_ms_ = now | 1u;
        if (!journal_may_write(now, now - jr_wait_ms_, kJrWaitMs)) return;
    }
    pump_journal();
}
// The journal's pump: the rows and the header in pieces.
void ChargerTestSession::pump_journal() {
    namespace cj = charger_journal;
    cj::hw::pump(runner_.run_id(), journal_options(), runner_.evidence(), runner_.steps());
}
// The run's journal: rows and header in pieces (hw::pump), one per tick on a quiet link, the Runner held in its Baseline so that
// the first above-5 V request (and the phase marker ahead of it) comes after the header. Then the meta record, one more tick.
void ChargerTestSession::arm_step(uint32_t now) {
    namespace cj = charger_journal;
    if (!arm_) return;
    if (arm_ == 4) { claim_step(now); return; }   // no flash write: the wait is the probe's own, it does not wait for a quiet link
    if (!journal_may_write(now, now - arm_t0_, kArmWaitMs)) return;
    if (arm_ == 1 && prep_) {   // the stage still holds the last run: drained to /jr and erased first, one step per quiet tick
        const cj::hw::Prep p = cj::hw::prep_step();
        if (p == cj::hw::Prep::Failed) prep_note_until_ = now + kPrepNoteMs;
        if (p != cj::hw::Prep::Done && ++prep_steps_ < kPrepMaxSteps) return;
        if (p != cj::hw::Prep::Done) { K2LOG("[TEST] last run not saved: the stage did not clear in %u steps\n", unsigned(prep_steps_)); prep_note_until_ = now + kPrepNoteMs; }
        else K2LOG("[TEST] last run saved in %u ms\n", unsigned(now - arm_t0_));
        prep_ = false;
        arm_t0_ = now; jr_wait_ms_ = 0;   // the arm's own wait starts now (its kArmWaitMs override is not spent on the drain)
        cj::hw::arm_start(runner_.run_id());
        return;
    }
    if (arm_ == 1) {
        pump_journal();
        if (!cj::hw::working()) arm_ = 2;
        return;
    }
    if (arm_ == 2) {
        cj::hw::meta(arm_meta_);
        K2LOG("[TEST] journal armed in %u ms\n", unsigned(now - arm_t0_));
        if (reattach_ask_) { arm_ = 4; arm_t0_ = now; claim_asked_ = false; return; }   // the claim decides whether the K2 blinks
        if (reattach_plan_) { arm_ = 3; return; }   // decided at START: the marker and the gap are the next quiet tick's, one flash write per tick
        arm_ = 0;
        runner_.hold(false);
        return;
    }
    arm_ = 0;
    reattach_begin(now);
}
// The blink is decided here, from the source's own claim. The Runner is held in its Baseline, so the quick probe (Source_Caps_Ext and
// the rest) is ours to ask: it answers in under a second or the wait ends (kClaimWaitMs) and the offer's own shape decides
// (rdintent::cable_limited_no_claim). A claim already in hand from this attach (a re-read) is used as it is.
void ChargerTestSession::claim_step(uint32_t now) {
    const bool have = source_claim_w() != 0;
    const bool timed_out = now - arm_t0_ >= kClaimWaitMs;
    if (!have && !timed_out) {
        if (!claim_asked_) claim_asked_ = fusb302::probe_start();   // refused while the sink is busy: asked again next tick
        if (!claim_asked_ || fusb302::probe_status().state == pd::ProbeState::Running) return;
    }
    if (claim_asked_) fusb302::probe_abort();
    claim_asked_ = false;
    decide_reattach();
    if (reattach_plan_) { arm_ = 3; return; }   // the marker and the gap are the next quiet tick's: one flash write per tick
    arm_ = 0;
    runner_.hold(false);
}
// The blink's verdict: the static conditions held at START (reattach_ask_), the source's offer decides now.
void ChargerTestSession::decide_reattach() {
    const uint32_t claim = source_claim_w();
    const bool held = rdintent::offer_held_by_cable(fusb302::caps(), claim);
    reattach_ask_ = false;
    reattach_plan_ = held && rdintent::plan_reattach(run_cable_, run_facts_, fusb302::pin_rd(), fusb302::self_powered(), true);
    K2LOG("[CT] re-attach decision: claim %u W, best offer %u W, nothing above 3 A=%u -> %s\n", unsigned(claim),
          unsigned(rdintent::best_power_w(fusb302::caps())), unsigned(!rdintent::offers_above_ceiling(fusb302::caps())),
          reattach_plan_ ? K2_P("blink") : K2_P("no blink"));
}
// The planned re-attach (the K2 lives on the charger's VBUS and the charger skipped the cable at its attach): the run is journaled,
// the identity armed. The intent marker goes to the volume first, then the Rd drops for kReattachGapMs with the Ra kept. The
// charger sees a detach and cuts VBUS, which the K2 does not outlive (about 165 ms dark); the comeback boot keeps the Rd and the
// Ra from its first instruction and the journal resumes the run. A K2 that does outlive it (a host on the other port) goes on
// as it is once the charger's new contract is up (reattach_step). The Runner stays held until then.
void ChargerTestSession::reattach_begin(uint32_t now) {
    if (!rdcomeback::begin_reattach(run_cable_)) {
        K2LOG("[TEST] planned re-attach skipped: the intent marker is not on the volume\n");
        reattach_plan_ = false;
        runner_.hold(false);
        return;
    }
    fusb302::rd_glitch_begin();
    reattach_ = 1; reattach_t0_ = now;
    K2LOG("[TEST] planned re-attach: Rd off for %u ms, cable %u/%u\n", unsigned(kReattachGapMs), unsigned(run_cable_.kind), unsigned(run_cable_.seq));
}
void ChargerTestSession::reattach_step(uint32_t now) {
    if (reattach_ == 1) {
        if (now - reattach_t0_ < kReattachGapMs) return;
        fusb302::rd_glitch_end();
        reattach_ = 2; reattach_t0_ = now;
        return;
    }
    if (reattach_ != 2) return;
    // rd_glitch_end forgot the old contract, so Ready here is the charger's new one: this K2 outlived the gap.
    const bool ready = fusb302::sink_status().state == pd::SinkState::Ready;
    if (!ready && now - reattach_t0_ < kReattachWaitMs) return;
    K2LOG("[TEST] planned re-attach: %s after %u ms, the run goes on\n", ready ? K2_P("new contract") : K2_P("no new contract"), unsigned(now - reattach_t0_));
    reattach_drop();
    runner_.hold(false);
}
// The planned re-attach is over (or the run ended inside it): the Rd is given back if the gap is still open and the marker is the
// follower's again.
void ChargerTestSession::reattach_drop() {
    if (reattach_ == 1) fusb302::rd_glitch_end();
    if (reattach_) rdcomeback::end_reattach();
    reattach_ = 0;
    reattach_plan_ = false;
}
// The run ended before its plan was on flash: the header goes in last, so no run of this one is there to resume, and there is
// nothing to close either.
void ChargerTestSession::arm_abort() {
    charger_journal::hw::cancel();
    arm_ = 0; journal_active_ = false; reattach_plan_ = false; reattach_ask_ = false; claim_asked_ = false; prep_ = false;
    runner_.hold(false);
    K2LOG("[TEST] journal arm abandoned: the run ended before its plan was written\n");
}
// The run ends for good: Finish goes into the journal FIRST, then the Runner writes the skip rows. A reset (or a flash that gives
// up) between those rows leaves a closed run with a few rows still Pending, never a stopped run that the next boot resumes.
// A suspended run never comes here (it is only interrupted, and resumes).
void ChargerTestSession::closing(ct::Reason r) {
    if (!journal_active_ || journal_closed_) return;
    if (arm_ == 1) { arm_abort(); return; }
    if (arm_ >= 2) {
        if (arm_ == 4 && claim_asked_) fusb302::probe_abort();
        arm_ = 0; reattach_plan_ = false; reattach_ask_ = false; claim_asked_ = false; runner_.hold(false);
    }   // the header is in; the meta record of a run that ends here is not worth a write
    // Nothing is drained: the section files still to be written are moot for a run that is over (Finish closes it, a closed
    // run is never resumed, and no write here may take more than its own one file).
    charger_journal::hw::cancel();
    charger_journal::hw::finish(static_cast<uint8_t>(ct::State::Stopped), static_cast<uint8_t>(r));
    journal_closed_ = true;
}
// A failed step freezes the capture and asks for it to be stored with the run; a passed step's frozen capture stays readable for the
// web until the next arm (another row's request, the PD spec section, a tenant that claims the overlay). A recording that never
// froze (a walk) just ends. Skip rows (the followers of a failure) change nothing.
void ChargerTestSession::note_transition(const ct::Step& s) {
    if (s.verdict == ct::Verdict::Pass) { transcap::disarm_if_armed(); return; }
    if (s.verdict != ct::Verdict::Fail) return;
    const transcap::Reason r = ct::capture_reason(s.reason);
    if (r == transcap::Reason::None) { transcap::disarm_if_armed(); return; }
    const auto idx = static_cast<size_t>(&s - runner_.steps().data());
    if (idx >= runner_.steps().size()) return;
    // The units no longer end on the PD rows: a Legacy row that fails after a PD failure finds that failure's frozen capture still
    // waiting to be written and must not re-key it to itself; nor may a row that recorded nothing (5 V, legacy) take a passed row's.
    const auto st = transcap::status();
    if (capture_kept_ || !st.tag.is(transcap::Tool::Charger, runner_.run_id(), static_cast<uint16_t>(idx))) return;
    const bool early = transcap::ends_early(st.tag, st.state);   // the hold start froze it before this failure came
    transcap::trigger(r);   // refused when an earlier event (the detach of the cut, the hold start) already froze the capture...
    if (transcap::triggered()) {   // ...which is still this step's
        if (early) transcap::tag_flags(transcap::kTagEarly);
        transcap::keep(runner_.run_id(), static_cast<uint16_t>(idx));
        capture_kept_ = true;
    }
}
// A Deep-only check landed: the meta record carries it (one write per change). At every phase marker and once more before the
// journal closes (the switching check ends after the last marker).
void ChargerTestSession::sync_deep() {
    if (runner_.evidence().deep == arm_meta_.deep) return;
    arm_meta_.deep = runner_.evidence().deep;
    charger_journal::hw::meta(arm_meta_);
}
void ChargerTestSession::phase(ct::Phase p, size_t index) {
    runev::emit(runev::Code::Phase, ctx_.now, static_cast<uint8_t>(p), ev8(index));
    if (!journal_active_) return;
    sync_deep();
    // Written BEFORE the request / handover: the marker is what a power loss inside the exchange is told by, so it is the one
    // journal write a row makes ahead of its own protocol exchange: one small record, never a drain. The marker names the row by
    // its place in the section files, which the Runner has already waited for (journal_ready()) before an above-5 V request.
    charger_journal::hw::phase(p, runner_.steps(), index);
}
// A power loss inside this step was seen `count` times (the Runner decides what that means; this only persists it).
void ChargerTestSession::attempt(size_t index, uint8_t count) {
    if (journal_active_) charger_journal::hw::attempt(index, count);
}
// `cancel` = BACK held at power-up. A warm reset on a charger-powered K2 left the Rd pin in the chip (inherited); nothing that
// resumes needs it any more once the run is dropped or there is none, so it is released then (a run keeps it until its end).
bool ChargerTestSession::boot_restore(bool cancel) {
    const bool resume = boot_load(cancel);
    boot_arm_cable();   // after the Rd decision above: a released inherited pin is no longer a self-powered boot
    // A comeback boot armed the recorded identity before there was a page. When no run takes it over (the journal is gone, closed
    // or cancelled, and the boot did not arm the selection) it ends here, with its Ra; the Rd stays (the comeback's judge decides).
    if (!resume && !dialog_spoof_) rdcomeback::drop_identity();
    return resume;
}
bool ChargerTestSession::boot_load(bool cancel) {
    namespace cj = charger_journal;
    cj::hw::mount();
    {
        // The replay (~2.6 KB) is transient: it is leased from the scratch arena only while its fields move into the Runner and
        // the page (steps, options, cable identity); a pending resume keeps those copies, never the Replay. The lease covers
        // pure copies and a log line, nothing that leases again; the journal write below runs after it is released.
        const scratch::Lease lease(K2_P("cjrn.boot"));
        auto& r = scratch::make<cj::Replay>();
        if (!cj::hw::load(r)) {
            if (fusb302::rd_inherited()) fusb302::self_power_release();
            return false;
        }
        options_ = r.options;
        legacy_hidden_seen_ = legacy_hidden();
        run_extra_ = legacy_hidden_seen_ ? options_.selected & kLegacyBits : 0;   // an interrupted run keeps its rows; the draft does not
        options_.selected &= ~run_extra_;
        journal_active_ = true; journal_closed_ = false;   // the interrupted-step marks are journaled too
        // A comeback boot whose marker said Reattach (the planned re-attach) resumes without counting a resume.
        const bool planned = rdcomeback::planned_reattach();
        runner_.restore(r.options, r.evidence, r.run_id, std::span<const ct::Step>(r.steps.data(), r.count),
                        r.phase, r.phase_index, r.resumed, r.attempt_index, r.attempts, planned);
        if (planned) K2LOG("[TEST] planned re-attach boot: the resume is not counted as a power loss\n");
        resume_pending_ = runner_.resumable() && !cancel;
        auto_resume_ = resume_pending_;   // every interrupted run resumes by itself once VBUS has been steady (BACK at boot cancels)
        self_run_ = r.has_meta && r.meta.unattended;   // unattended is what self_powered() was when the run started
        run_guard_ = r.has_meta ? r.meta.guard : uint8_t(0);   // the guard's reading at START stays with the run (its card)
        resume_cable_ = r.has_meta ? ctcable::Choice{static_cast<ctcable::Kind>(r.meta.cable_kind), r.meta.cable_seq} : ctcable::Choice{};
        // The run's identity rides in the intent marker from this boot on (a second power loss before the resume re-arms it).
        if (resume_pending_) rdcomeback::set_run_cable(resume_cable_);
        gate_.reset();
        resume_rd_ = resume_hold_ = resume_refused_ = false; resume_judged_ = 0; guard_.clear();
        K2LOG("[TEST] journal: run %u unfinished, %u steps, phase %u, lost %u, resumed %u -> %s\n", unsigned(r.run_id), unsigned(r.count),
                     unsigned(r.phase), unsigned(r.attempts), unsigned(r.resumed),
                     cancel ? K2_P("cancelled (BACK held)") : !resume_pending_ ? K2_P("nothing to resume") : auto_resume_ ? K2_P("auto-resume") : K2_P("resume?"));
    }
    if (!resume_pending_) {
        // A run that cannot go on is closed in the journal, so the next boot does not find it again.
        cj::hw::finish(static_cast<uint8_t>(runner_.state()), static_cast<uint8_t>(runner_.reason()));
        journal_active_ = false;
        if (fusb302::rd_inherited()) fusb302::self_power_release();
    }
    return resume_pending_;
}
// The journaled Ra mode / spoof identity goes back on before the resumed run asks the charger anything. False = refused.
bool ChargerTestSession::reapply_cable() {
    if (resume_cable_.kind == ctcable::Kind::Off) return true;
    if (!ctcable::valid(resume_cable_)) return false;
    if (run_cable_ == resume_cable_ && dialog_spoof_ && dialog_ra_ && emk_spoof::active()) return true;   // boot_arm_cable did it
    return arm_cable(resume_cable_);
}
// A source asks the cable (SOP' Discover Identity) when it attaches, and a key-mode boot attaches at plug-in: an identity armed
// at START comes seconds too late. So a self-powered boot (key mode or inherited pin) that wants an identity (the journaled one
// of a run that resumes, else the shared selection) arms it and puts the Ra on right here, before the 5 V contract and before
// anything else asks. Only self-powered: a HID-powered boot keeps START's detach / re-attach arming. The Ra guard cannot judge
// a pinned K2 (its own Rd is not "passive"), so the line the pin leaves free decides: an open Rp on CC1 is a receptacle charger,
// anything lower a cable in between (k2/pd/boot_ra.hpp). A refusal is logged with its reason and arms nothing.
void ChargerTestSession::boot_arm_cable() {
    bootra::In in;
    in.self_powered = fusb302::self_powered();
    // chosen(), not selected(): the default (EPR spoof) is START's, a boot with nothing ever picked arms nothing and stays passive.
    const ctcable::Choice c = resume_pending_ ? resume_cable_ : ctx_.cables.chosen();
    in.identity = c.kind != ctcable::Kind::Off && ctcable::valid(c);
    in.journaled = resume_pending_ && in.identity;
    in.inline_sink = fusb302::inline_mode();
    in.pinned_rd = fusb302::pin_rd();
    // A comeback boot (k2/core/rd_comeback.hpp) has had its own Ra on CC1 since its first instruction, so CC1 reads low: that is not a
    // cable in between, and the run's START already passed the guard (journaled): no reading, the journaled identity arms. A Rescan
    // comeback (the Connection page's Refresh) never had an Ra and was never a run: its CC1 reading is a real one.
    const bool comeback = rescanbridge::supports_run_resume(rdcomeback::found().kind);
    if (!(comeback && in.journaled)) {
        if (const auto a = adc::read()) { in.cc1_mv = a->cc1_mv; in.cc2_mv = a->cc2_mv; }
    }
    bootra::Verdict v = bootra::decide(in);
    if (v == bootra::Verdict::Arm && !arm_cable(c)) v = bootra::Verdict::Failed;   // the reason is on the footer
    bootra::note(v);
    if (in.self_powered && in.identity)
        K2LOG("[BOOTRA] %s cc1=%d pin=%u journaled=%u\n", bootra::name(v), int(in.cc1_mv), unsigned(in.pinned_rd), unsigned(in.journaled));
}
void ChargerTestSession::resume_run(uint32_t now) {
    if (!gate_.ready(now)) { message(K2_P("Waiting for stable 5V")); return; }
    if (!reapply_cable()) { auto_resume_ = false; return; }   // the reason is on the footer; the OK press decides from here
#if K2_PDSPEC
    ctx_.ui->pd_spec().yield_record();   // as begin_run: a finished PD Spec result in the sweep buffer goes before the run writes it
#endif
    const auto r = runner_.resume(input(now), true);    K2LOG("[TEST] resume -> %s\n", ct::name(r));
    if (r != ct::Reason::None) { auto_resume_ = false; message(ct::refusal_words(r)); return; }
    resume_pending_ = false; auto_resume_ = false;
    resume_rd_ = resume_hold_ = false;   // the Rd (if we presented it) belongs to the run now; release_run() ends it with the run
    wait_.end();
    capture_identity();
    set_ident(pd::IdOut::Resumed);   // a resumed run does not ask again: what the lost part heard went with the power
    K2LOG("[PROBE] identity not asked: resumed run\n");
    fusb302::set_run_owner(true);
    charger_journal::hw::resumed(runner_.resumed());
    g_ev_row = kNoRow;
    gap::blocked.begin_run(now);
    runev::emit(runev::Code::Resume, now, ev8(runner_.index()));
    set_stage(Stage::Running);
}
// The Rd of a K2 that nothing but the host powers (see the header): the identity first (only for a charger directly on the
// plug, the Ra guard reads the lines while the K2 is passive), then the e-marker scan and the Rd exactly as START does it, then
// the same VBUS / caps wait. The resume itself stays the gate's business (poll()).
void ChargerTestSession::resume_rd_step(uint32_t now) {
    using State = pd::VbusWait::State;
    if (resume_rd_) {
        if (!wait_.paused() && wait_.state() != State::Waiting) return;   // settled: the gate decides from here
        if (wait_tick(now) != State::Waiting) K2LOG("[TEST] resume: charger wait over (%s), VBUS %d mV\n",
                                                    wait_.state() == State::Ready ? "up" : K2_P("timeout"), int(ctx_.vbus_fast_mv));
        return;
    }
    // Self-supplied (pinned Rd, or fed through the A port): VBUS comes without our help. Not decided: the supply is unknown.
    // A sink inline gets no Rd, as for START; VBUS already up needs none.
    if (resume_hold_ || !power_source::decided() || self_supplied() || !ctx_.pm_online || ctx_.inline_mode ||
        fusb302::rd_for_run_on() || !pd::start_needs_rd(ctx_.inline_mode, ctx_.vbus_fast_mv)) return;
    if (resume_cable_.kind != ctcable::Kind::Off) {
        if (resume_judged_ != 0 && static_cast<int32_t>(now - resume_judged_) < static_cast<int32_t>(raguard::kSampleMs)) return;
        resume_judged_ = now;
        const auto t = guard_topology(now, false);
        if (t != topology_) K2LOG("[TEST] resume: lines say %s, identity %s\n", raguard::name(t), raguard::spoof_allowed(t) ? K2_P("armed") : K2_P("waits"));
        topology_ = t;
        resume_refused_ = !raguard::spoof_allowed(t);
        if (resume_refused_) return;   // behind a cable (or nothing plugged in): the identity cannot answer, wait for a direct plug
        if (!ctcable::valid(resume_cable_) || !arm_cable(resume_cable_)) { resume_hold_ = true; auto_resume_ = false; return; }   // reason on the footer
    }
    if (!present_rd(now)) { release_run(); resume_hold_ = true; auto_resume_ = false; message(K2_P("Rd refused. Sink inline")); return; }
    resume_rd_ = true;
    K2LOG("[TEST] resume: Rd presented, waiting for the charger\n");
}
// BACK: nothing is presented again, whatever the resume had put on the line goes back.
void ChargerTestSession::resume_rd_drop() {
    wait_.end();
    resume_rd_ = resume_hold_ = resume_refused_ = false;
}
resumetext::In ChargerTestSession::resume_words(uint32_t now) const {
    resumetext::In in;
    in.self_now = self_supplied();
    in.gate_ready = gate_.ready(now);
    in.rd_on = resume_rd_;
    in.wait_over = !wait_.paused() && wait_.state() != pd::VbusWait::State::Waiting;
    in.behind_cable = resume_refused_ && !resume_rd_;
    in.held = resume_hold_;
    return in;
}
void ChargerTestSession::abandon_run() {
    K2LOG("[TEST] resume abandoned\n");
    // The run ends here, so what it armed ends with it: the resume's own Rd and identity, and the START's (or the self-powered
    // boot's) identity of a run that was suspended and never resumed. Hardware 2026-11-07: an identity a run armed stayed armed.
    release_run();
    resume_rd_drop();
    charger_journal::hw::finish(static_cast<uint8_t>(runner_.state()), static_cast<uint8_t>(runner_.reason()));
    resume_pending_ = false; journal_active_ = false; auto_resume_ = false;
    arm_ = 0;
    if (fusb302::rd_inherited()) fusb302::self_power_release();
    set_stage(Stage::Results);
}
report_card::ListTag live_list(std::uint8_t cls) {
    const auto& caps = fusb302::caps();
    if (!caps.valid) return {};
    return report_card::make_list(std::span<const pd::Pdo>(&caps.pdos[0], caps.num_pdos), caps.num_pdos, cls);
}
std::uint32_t live_sid(std::uint16_t vid, std::uint16_t pid) {
    bool weak = false;
    (void)pd::vendor_find(vid, &weak);
    const auto& e = fusb302::ext().caps_ext;
    const auto list = live_list(report_card::kClsPlain);   // PID 0: the list names the model (the class is not part of the id)
    return report_card::stable_id(vid, pid, e.valid ? e.xid : 0u, weak, &list);
}
// The list now offered through cable class `cls` differs from what the charger's card ran on last: `w` says how. Only the identity decoded
// now names the charger (stable id): the PD default voltages (5/9/15/20 V) are shared by most chargers, so a list says nothing (user, 2026-11-30).
// False with no caps, no stable id, no earlier list of that lane (an OEM lane falls back to the plain one), or the same list.
bool live_list_changed(std::uint8_t cls, report_card::ListWarn& w) {
    const auto id = live_card_identity();
    const auto now = live_list(cls);
    if (now.n == 0) return false;
    report_card::ListTag last;
    return id.sid != 0 && report_card::hw::last_list(id.sid, now.cls, last) && report_card::make_warn(last, now, w);
}
report_card::Identity live_card_identity(std::span<char> mfr) {
    report_card::Identity id;
    if (!mfr.empty()) mfr[0] = 0;
    const auto& caps = fusb302::caps();
    if (!caps.valid || caps.num_pdos == 0) return id;   // no PD source caps: nothing to recognise the charger by
    std::array<uint32_t, pd::kMaxPdos> raw{};
    const size_t n = std::min<size_t>(caps.num_pdos, raw.size());
    for (size_t i = 0; i < n; ++i) raw[i] = caps.pdos[i].raw;
    id.fp = report_card::fingerprint({raw.data(), n}, caps.spec_rev);
    raw[0] ^= 1u << 25;   // the Dual-Role Data bit of PDO0 comes and goes between listings of one charger (a Xiaomi bank): the card is found by either
    id.fp_alt = report_card::fingerprint({raw.data(), n}, caps.spec_rev);
    // Accept any already-decoded identity, Manufacturer_Info, or Source_Cap_Extended (e.g. from an earlier survey or sniff).
    pd::ProbeStatus st;
    st.ok_mask = pd::probe_bit(pd::ProbeStep::MfrInfo) | pd::probe_bit(pd::ProbeStep::CapsExt);
    const auto r = pd::probe_result(st, fusb302::vdm(), fusb302::ext(), caps);
    id.vid = r.vid; id.pid = r.pid; id.pdp_w = r.pdp_w;
    id.sid = live_sid(r.vid, r.pid);
    if (mfr.size() >= sizeof r.mfr) std::memcpy(mfr.data(), r.mfr, sizeof r.mfr);
    return id;
}
void ChargerTestSession::capture_identity() {
    card_no_ = 0; delta_n_ = 0; mfr_[0] = 0; card_name_[0] = 0;
    set_ident(pd::IdOut::NotAsked);   // until the probe says otherwise (a run with no Pd unit never asks)
    card_id_ = live_card_identity();
    list_ = live_list(0);   // SPR at the start; take_epr_list() widens it once the run is in EPR
    epr_differs_ = epr_info_done_ = false;
}
// Out of line: the card under construction is a large local, and LTO inlining it into poll() (it did once the main loop moved
// to its own unit) put poll()'s frame over the 1 KB budget.
[[gnu::noinline]] void ChargerTestSession::save_card() {
    card_no_ = 0; delta_n_ = 0; card_off_ = false;
    if (runner_.state() != ct::State::Done) return;
    if (card_id_.fp == 0) card_id_.fp = report_card::legacy_fingerprint(runner_.steps());   // no PD caps: identify by the legacy answers
    // V5: the cable the run went through — the physically read e-marker, else the physical limits, and the
    // spoofed library identity when one was armed (its limits are what the run actually used).
    report_card::Cable cable;
    if (run_cable_.kind != ctcable::Kind::Off) {   // the dialog's identity answered the charger: its limits are what the run used
        cable.seq = run_cable_.seq; cable.vid = run_facts_.vid; cable.pid = run_facts_.pid;
        cable.max_mv = run_facts_.max_mv; cable.max_ma = run_facts_.max_ma;
        cable.kind = run_cable_.kind == ctcable::Kind::Builtin ? uint8_t(run_cable_.seq) : uint8_t(0);   // the built-in's id
        cable.flags = report_card::kCableSpoofed;
    } else {
        const auto& em = fusb302::emarker();
        if (em.valid) {
            cable.flags |= report_card::kCableObserved;
            cable.vid = em.vid; cable.pid = em.pid;
            cable.max_mv = uint16_t(em.max_voltage_v * 1000u); cable.max_ma = uint16_t(em.max_current_a * 1000u);
            cable.kind = report_card::kCableKindReal;
        } else {
            const auto pc = physical_cable();
            cable.max_mv = pc.max_mv; cable.max_ma = pc.max_ma;
            if (pc.observed) cable.flags |= report_card::kCableObserved;
        }
        if (emk_spoof::active()) cable.flags |= report_card::kCableSpoofed;
    }
    if (self_run_) cable.flags |= report_card::kCableSelfPowered;
    if (run_guard_ & 0x7F) {   // the Ra guard read the plug when the identity was started; bit 7 = started anyway
        cable.flags |= uint8_t(((run_guard_ & 0x7F) << report_card::kCableGuardShift) & report_card::kCableGuardMask);
        if (run_guard_ & 0x80) cable.flags |= report_card::kCableGuardBypassed;
    }
    if (runner_.reattach_count()) cable.flags |= report_card::kCableReattach;   // the run went through the planned re-attach (its reboot is not a resume)
    // A fresh card per run (the fields build_into does not set: name, card_no, runs, ...); the NSDMI values
    // (format, times) come back through the default constructor.
    list_.cls = report_card::cable_class(cable);
    card_id_.list = list_.n != 0 ? &list_ : nullptr;
    card_ = report_card::Card{};
    report_card::build_into(card_, runner_.steps(), runner_.evidence(), runner_.handover(), card_id_,
                            report_card::hw::context(), runner_.state(), runner_.reason(), cable, runner_.resumed(),
                            runner_.sweep_view());
    if (card_.num_pdos > report_card::kSprSlots && list_.n != 0 && list_.n <= report_card::kSprSlots && !epr_differs_)   // a resume, or no complete EPR list heard
        K2LOG("[CARD] EPR list not kept: the run saw %u PDOs, the list keeps %u\n", unsigned(card_.num_pdos), unsigned(list_.n));
    card_.level = runner_.level();             // the card names a Light / Deep run (v8 spare byte)
    report_card::set_auto_name(card_, mfr_);   // "<Brand> <PDP>W"; hw::put keeps a name the user gave
    // The run's block (a Deep run's SVOOC ceiling and sweep graphs; the Xiaomi section of any run whose chain row ran) is
    // built now, while the sweep is in RAM, into the share buffer (no share view is open under a finishing run); it is stored beside
    // the card and the share link carries it.
    static_assert(ShareRecord::kBuffer >= report_card::deep::kMaxBlob, "build() needs the whole worst-case block");
    const std::size_t blk = report_card::deep::build(card_, runner_.steps(), runner_.evidence(), runner_.sweep_view(), ctx_.ui->share_buffer(),
                                                       runner_.sweep_depth());
    save_card_store(std::span<const uint8_t>(ctx_.ui->share_buffer()).first(blk), true);
}
// save_card's tail, on its own frame: it holds the charger's previous Card (292 B) that save_card used to keep
// beside the new one — with both on save_card's stack the frame was stack-gated (tools/stack_depth.py). The one
// previous Card is filled by the store's own read before the write (after put the file holds the new card) and
// handed back, so the store keeps none of its own; the delta is taken after the write.
[[gnu::noinline]] void ChargerTestSession::save_card_store(std::span<const uint8_t> blk, bool first) {
    report_card::Card prev;
    bool had = false;
    // This build and the cable the charger saw, captured as the run ends and kept at the share buffer's tail (past the block) for a busy
    // store's retry: by then the spoof may be re-armed (its counters reset) or the cable gone.
    static_assert(ShareRecord::kBuffer >= report_card::deep::kMaxBlob + provenance::kBytes, "the provenance record fits past the block");
    // The charger's identity record rides behind it (a version 4 sidecar).
    static_assert(ShareRecord::kBuffer >= report_card::deep::kMaxBlob + report_card::kSideTail, "the provenance + identity tail fits past the block");
    const std::span<uint8_t, report_card::kSideTail> tail = ctx_.ui->share_buffer().last<report_card::kSideTail>();
    const std::span<uint8_t, provenance::kBytes> prov = tail.first<provenance::kBytes>();
    if (first) {
        std::copy(ident_.begin(), ident_.end(), tail.last<report_card::kSideIdent>().begin());
        if (ident_[1] == uint8_t(pd::IdOut::NotAsked)) K2LOG("[CARD] charger identity: not asked this run (saved as such)\n");
        const bool spoof = run_cable_.kind != ctcable::Kind::Off;
        const auto pc = physical_cable();   // the e-marker limits the run kept when the last session dropped the reading
        provenance::capture(spoof, run_cable_.kind == ctcable::Kind::Builtin ? uint8_t(run_cable_.seq + 1u) : uint8_t(0),
                            run_cable_.kind == ctcable::Kind::Saved ? run_cable_.seq : uint16_t(0), prov, pc.observed ? pc.max_mv : uint16_t(0),
                            pc.observed ? pc.max_ma : uint16_t(0));
    }
    const auto err = report_card::hw::put(card_, prev, had, blk, runner_.steps(), tail, runner_.evidence().plan_dropped,
                                         &runner_.evidence().deep);
    card_retry_ = err == report_card::Err::Busy;
    card_retry_blk_ = static_cast<uint16_t>(blk.size());
    if (err != report_card::Err::Ok) { if (!card_retry_) K2LOG("[CARD] save failed %d\n", int(err)); card_off_ = !report_card::hw::ready(); return; }
    card_no_ = card_.card_no;
    std::memcpy(card_name_, card_.name, std::min(sizeof card_name_ - 1, sizeof card_.name)); card_name_[sizeof card_name_ - 1] = 0;
    if (had) { delta_n_ = report_card::delta(prev, card_, delta_); delta_runs_ = prev.runs; }
}
// A charger alone on the bottom port never turns VBUS on without Rd and plain boot presents none: the START
// presents it (no sink inline) and enters Waiting, which poll() carries until VBUS and the caps are up (or the wait
// gave up), then the usual preflight runs on the fresh reading. True = Waiting entered; false = nothing to wait for.
bool ChargerTestSession::start_begin() {
    vid_read_ = 0;
    // A dialog identity (Ra mode on) takes the Rd path whatever VBUS shows: the Rd is what the run owns the Ra mode through.
    if (!ctx_.pm_online || fusb302::rd_for_run_on() || !(dialog_ra_ || pd::start_needs_rd(ctx_.inline_mode, ctx_.vbus_fast_mv))) {
        // Rd already on: a finished re-read's attach is still lingering. The run takes the Rd and the contract over
        // now (rd_for_run(true) clears the re-read's ownership), so its linger cannot release them mid-run.
        if (fusb302::rd_for_run_on()) fusb302::rd_for_run(true);
        K2LOG("[TEST] START without Rd: pm=%d rd_on=%d inline=%d vbus=%d mV\n", int(ctx_.pm_online), int(fusb302::rd_for_run_on()),
              int(ctx_.inline_mode), int(ctx_.vbus_fast_mv));
        return false;
    }
    if (!present_rd(ctx_.now)) return false;
    // The wait is a stage of its own, carried by poll(): the main loop keeps running (the PD engine's service() every
    // millisecond, the UI tick every 20 ms) and BACK cancels. A blocking loop here froze the UI for up to 21 s.
    fusb302::set_run_owner(true);
    set_stage(Stage::Waiting);
    return true;
}
// The Rd presentation shared by START and a resume on a host-powered K2. False = refused (a sink is inline), nothing changed.
bool ChargerTestSession::present_rd(uint32_t now) {
    if (ctx_.inline_mode) return false;   // a load behind the K2: nothing is read, presented or armed (the latch is the one verdict)
    // Nothing supplies VBUS yet, so nobody has asked the cable: read its e-marker now, VCONN from us, before Rd goes on
    // (the C135 cable is 20 V 5 A, VCONN required; "assumed 3 A" cost the run its 5 A rows, hardware 2026-11-03).
    // Not while a source's Rp is on the wire: it hears our SOP' and the cable's replies (C135: Hard Reset right after).
    const bool rp = fusb302::rp_on_line();
    if (dialog_ra_) K2LOG("[TEST] START: no e-marker scan, the spoofed identity answers (Ra mode)\n");   // VCONN from us would fight the Ra
    else if (pd::start_scan_wanted(ctx_.vbus_fast_mv, rp)) {
        const bool found = fusb302::read_emarker(false, pd::EmarkerMode::Vconn);
        const auto& cable = fusb302::physical_cable();
        // The log says what the cable turned out to be, not only whether it was read: a chip that stayed silent (pull-down
        // seen, no answer) is not "no e-marker". Log only: the limits still treat an unread cable as unread (cable_observed).
        K2LOG("[TEST] START e-marker scan (VCONN, VBUS %d mV): %s, cable %s %u mV %u mA\n", int(ctx_.vbus_fast_mv),
              found ? K2_P("found") : K2_P("no answer"),
              cablefact::name(cablefact::classify(cable.observed, fusb302::last_cable_read(), fusb302::pull_down())),
              unsigned(cable.max_mv), unsigned(cable.max_ma));
    } else K2LOG("[TEST] START: no e-marker scan (VBUS %d mV, Rp on the wire %d), cable not read\n", int(ctx_.vbus_fast_mv), int(rp));
    // A live source the Ra mode just detached (arm_cable) needs a real Rd-off for the shared gap before the Rd, or it never sees a
    // new plug and does not read the presented cable (hardware 2026-11-29). The wait below runs the gap and puts the Rd on.
    const bool gapped = ra_live_;
    ra_live_ = false;
    if (gapped) {
        fusb302::rd_for_run_pause();   // the Rd stays off (the Ra mode stays on)
        K2LOG("[TEST] START: warm, Ra + identity armed, Rd off %u ms (VBUS %d mV)\n", unsigned(pd::kRdOffGapMs), int(ctx_.vbus_fast_mv));
        wait_.begin_gapped(now, wait_gap_);
    } else {
        if (!fusb302::rd_for_run(true)) { K2LOG("[TEST] START: Rd refused (sink inline)\n"); return false; }
        wait_.begin(now);   // the first attach scan is due at once
    }
    wait_t0_ = now;
    return true;
}
// The start's own Request (PDO 1) goes out from fusb302's frame handler on the first caps: the wait holds until the sink
// engine has settled it, so the preview / a refusal's release never touch a sink mid-exchange.
bool ChargerTestSession::request_pending() const {
    const auto s = fusb302::sink_status().state;
    return s == pd::SinkState::Requesting || s == pd::SinkState::Transition || s == pd::SinkState::Aborting;
}
// One tick of Waiting. The VBUS reading is the tick's own (ctx_.vbus_fast_mv, the latest sample); the PD engine's
// service() keeps its own pace in the main loop (the source's SenderResponseTimer is ~30 ms: Baseus 140W sent a Hard Reset
// when the old blocking loop took 56 ms a pass), so only the attach scan is ours, every kStartWaitSlowMs.
void ChargerTestSession::wait_step(uint32_t now) {
    if (ctx_.inline_mode) {   // the latch set while START waited: the Rd, the identity and the VCONN read go back, the charge is left alone
        K2LOG("[TEST] START cancelled in the wait: load attached\n");
        wait_.end();
        start_failed(ct::Reason::Inline, ctx_.ui->busy_reason(), ctx_.vbus_fast_mv);
        return;
    }
    if (wait_tick(now) != pd::VbusWait::State::Waiting) wait_done(now);
}
// Waiting while the wait goes on (also during the retry's Rd-off); anything else = the wait is over (Ready or TimedOut).
pd::VbusWait::State ChargerTestSession::wait_tick(uint32_t now) {
    using State = pd::VbusWait::State;
    if (wait_.paused()) {   // the Rd-off gap of the retry: the source sees a clean detach
        if (wait_gap_.mid(now)) K2LOG("[TEST] START: gap mid (VBUS %d mV)\n", int(ctx_.vbus_fast_mv));
        if (!wait_.gap_over(now, wait_gap_)) return State::Waiting;
        if (!fusb302::rd_for_run(true)) return wait_.state();   // refused: the wait ends with the state it had
        wait_.restart(now);
        K2LOG("[TEST] START: Rd gap over, Rd on (VBUS %d mV)\n", int(ctx_.vbus_fast_mv));
    }
    if (wait_.scan_due(now)) fusb302::attach_scan();   // notice the charger's Rp
    const auto& caps = fusb302::caps();
    const auto state = wait_.update(now, ctx_.vbus_fast_mv, caps.active_cc != 0, caps.valid, request_pending());
    if (state == State::Waiting) return state;
    // A charger that hard-resets right after the Rd and stays silent (C135 after the e-marker scan, hardware 2026-11-03)
    // gets one more attach: Rd off for the shared gap so it sees a clean detach, then Rd on again.
    if (wait_.retry_due()) {
        K2LOG("[TEST] START: no VBUS after Rd, re-presenting Rd once\n");
        fusb302::rd_for_run_pause();   // not rd_for_run(false): that forgets the cable scanned in start_begin()
        wait_.pause(now, wait_gap_);
        return State::Waiting;
    }
    return state;
}
void ChargerTestSession::wait_done(uint32_t now) {
    const bool up = wait_.state() == pd::VbusWait::State::Ready;
    // The averaged reading lags a VBUS step by ~2.5 s (the C135 switches on right after the Rd): the second START press
    // and the run's preflight would still read the old ~0.5 V and refuse (hardware 2026-11-03, run 5).
    power::restart_average();
    {   // the black box has no K2LOG: when and why the wait ended
        const uint32_t waited = std::min<uint32_t>(now - wait_t0_, 0x7FFF);
        pdtrace::mark(pdtrace::kMarkStartWait, uint16_t(std::clamp<int32_t>(ctx_.vbus_fast_mv, 0, 0xFFFF)),
                      uint16_t(waited | (up ? 0x8000u : 0u)));
    }
    K2LOG("[TEST] Rd for the start: VBUS %d mV (%s)\n", int(ctx_.vbus_fast_mv), up ? "up" : K2_P("timeout"));
    launch();   // the wait was the last stage: the run starts by itself (or the preflight refuses, back on Review)
}
// BACK, a second OK or leaving the page during the wait: nothing started, the Rd (and the dialog's identity) goes back.
void ChargerTestSession::wait_abort() {
    K2LOG("[TEST] START cancelled in the wait (%u ms)\n", unsigned(ctx_.now - wait_t0_));
    wait_.end();
    release_run();
    set_stage(Stage::Review, kStartRow);
}
namespace { bool g_vbus_glitch = false; }
void ChargerTestSession::debug_vbus_glitch() { g_vbus_glitch = true; }
void ChargerTestSession::runner_tick(uint32_t now) {
    auto in = input(now);
    if (g_vbus_glitch) { g_vbus_glitch = false; K2LOG("[TEST] debug vbus glitch: %d mV read as 0\n", int(in.vbus_mv)); in.vbus_mv = 0; }
    runner_.poll(in, fusb302::caps());
    take_epr_list();
}
// The live list is the whole EPR_Source_Capabilities only while the run is in EPR, and SPR again by the save: kept as it is heard.
// A list heard in SPR mode (the informational EPR_Get_Source_Cap answer of this attach) is kept marked listed; an entry replaces it.
void ChargerTestSession::take_epr_list() {
    using report_card::EprTake;
    if ((list_.n <= report_card::kSprSlots || list_.listed) && !epr_differs_) {
        switch (report_card::take_epr(list_, fusb302::caps())) {
        case EprTake::Kept: K2LOG("[CARD] EPR list kept: %u PDOs, %u W\n", unsigned(list_.n), unsigned(list_.w)); break;
        case EprTake::Differs: epr_differs_ = true; K2LOG("[CARD] EPR list not kept: its SPR part is not the start list\n"); break;
        case EprTake::None: break;
        }
    }
    if (epr_info_done_ || list_.n > report_card::kSprSlots || fusb302::sink_status().epr_info != pd::EprInfo::Got) return;
    epr_info_done_ = true;
    const pd::SourceCaps& info = fusb302::epr_info_list();
    switch (report_card::take_epr(list_, info, true)) {
    case EprTake::Kept: K2LOG("[CARD] EPR list kept, listed only: %u PDOs, %u W\n", unsigned(list_.n), unsigned(list_.w)); break;
    case EprTake::Differs: K2LOG("[CARD] listed EPR list not kept: its SPR part is not the start list\n"); break;
    case EprTake::None:   // Got means whole and EPR: the checks refuse only an invalid list or one without an EPR part
        K2LOG("[CARD] listed EPR list not kept: valid %u, %u PDOs\n", unsigned(info.valid), unsigned(info.num_pdos));
        break;
    }
}
// Then PD Spec (Charger test settings, uiprefs spec_after): decided once as a run ends. Only a complete Deep run chains
// (spec_chain::decide); the start waits for the card (chain_spec). With the toggle off nothing is logged.
void ChargerTestSession::chain_decide() {
    spec_chain_ = false;
#if K2_PDSPEC
    if (!uiprefs::stored().spec_after) return;
    const auto skip = spec_chain::decide(true, runner_.level(), runner_.state(), runner_.reason(), runner_.handover().outcome);
    auto& spec = ctx_.ui->pd_spec();
    if (skip == spec_chain::Skip::None) { spec_chain_ = true; spec.chain_note(PdSpecSession::kChainPending); return; }
    K2LOG("[CT] then PD Spec skipped: %s\n", spec_chain::skip_word(skip));
    spec.chain_note(PdSpecSession::kChainSkipped);
#endif
}
constexpr const char* kChainNotStarted = K2_P("PD Spec not started");
static_assert(fits_px_p(kLabelAdv, kChainNotStarted, kToastTextPx), "the chain-refused toast is wider than the pill");
void ChargerTestSession::chain_spec(uint32_t now) {
    spec_chain_ = false;
#if K2_PDSPEC
    auto& spec = ctx_.ui->pd_spec();
    if (card_no_ == 0) {   // its run file needs this run's card
        K2LOG("[CT] then PD Spec skipped: %s\n", K2_P("no card"));
        spec.chain_note(PdSpecSession::kChainSkipped);
        message(kChainNotStarted);   // never a silent drop: the user asked for it
        return;
    }
    // The identity this run presented (Off: the real cable, no re-attach): the charger's view and the card's lane stay the run's.
    const std::uint8_t pick = spec_chain::pick_of(run_cable_);
    const auto r = pick ? spec.start_chained(now, pick, card_no_) : pdspec::StartResult::Busy;
    if (r != pdspec::StartResult::Ok) {
        K2LOG("[CT] then PD Spec refused: start %u\n", unsigned(r));
        spec.chain_note(PdSpecSession::kChainRefused);
        message(kChainNotStarted);
        return;
    }
    chain_live_ = true;   // chain_watch: a list warning after the wait cancels it, said here
    if (spec.chain_out() == PdSpecSession::kChainCancelled) return;
    K2LOG("[CT] then PD Spec started: card %u\n", unsigned(card_no_));
    ctx_.ui->push_menu(Menu::PdSpec, now);   // over the Results: its Back stops the run first, then comes back here
#else
    (void)now;
#endif
}
constexpr const char* kChainCancelToast = K2_P("PD Spec cancelled. New list");
static_assert(fits_px_p(kLabelAdv, kChainCancelToast, kToastTextPx), "the chain-cancel toast is wider than the pill");
// The chained START until it runs: a list warning (the start's or the one after the wait) cancelled it, or the wait ended refused (the
// line never brought caps), so the K2 comes back to the Results and says why (the user may have walked away: never a silent drop).
void ChargerTestSession::chain_watch(uint32_t now) {
#if K2_PDSPEC
    const auto& spec = ctx_.ui->pd_spec();
    const auto out = spec.chain_out();
    if (out != PdSpecSession::kChainCancelled && spec.active() && !spec.running()) return;   // still waiting
    chain_live_ = false;
    if (out != PdSpecSession::kChainCancelled && out != PdSpecSession::kChainRefused) return;
    if (ctx_.ui->menu() == Menu::PdSpec) ctx_.ui->pop_menu(now);
    message(out == PdSpecSession::kChainCancelled ? kChainCancelToast : kChainNotStarted);   // the Results' message: toasted, and kept in the view (remote) until a key moves on
#else
    (void)now;
#endif
}
void ChargerTestSession::poll(uint32_t now) {
    if (card_retry_) save_card_store(std::span<const uint8_t>(ctx_.ui->share_buffer()).first(card_retry_blk_));
    if (spec_chain_ && !card_retry_) chain_spec(now);
    if (chain_live_) chain_watch(now);
    // The run owns the line in every phase, the unit cycle's Rd-off / VBUS-dark gaps included: the idle wake (a sleeping-port
    // helper) must never read them as a sleeping port (bench 2026-11-10: every PD row "no PD after re-attach" with the setting on).
    // Derived each tick, so no path out of a run can leave it set; release_run() clears it at once.
    fusb302::set_run_owner(resume_pending_ || stage_ == Stage::Waiting || stage_ == Stage::ListWarn || vid_read_ == 1 || runner_.busy());
    if (resume_pending_) {
        gate_.update(now, input(now).vbus_mv);
        // An interrupted run goes on by itself once VBUS has been steady (no OK press in any power mode).
        // (Not before the supply is known: a bus-powered K2 resumes as a self-powered one.)
        // A host-powered K2 has no Rd on the line, so it presents one (resume_rd_step) and resumes once that wait is over too.
        if (auto_resume_) resume_rd_step(now);
        const bool wait_over = !resume_rd_ || (!wait_.paused() && wait_.state() != pd::VbusWait::State::Waiting);
        if (auto_resume_ && ct::resume_wanted(false, wait_over && gate_.ready(now) && power_source::decided())) resume_run(now);
        return;
    }
    // The + key is wired to the CC pins and wakes a sleeping charger when held: while it is down in Waiting (and 2 s after) the
    // lines it pulls go to the log, so the shell sees what the hold did (CC1 / CC2 / VBUS, ~10 Hz, fixed phrase + %d numbers).
    {
        using Act = waitplus::PlusWatch::Act;
        const Act act = plus_watch_.step(now, stage_ == Stage::Waiting, ctx_.plus_key);
        if (act != Act::None) {
            const int cc1 = ctx_.analog ? ctx_.analog->cc1_mv : -1, cc2 = ctx_.analog ? ctx_.analog->cc2_mv : -1;
            const int vbus = static_cast<int>(ctx_.vbus_fast_mv);
            const int ms = static_cast<int>(plus_watch_.held_ms(now));
            if (act == Act::Press) K2LOG("[WAKE] + pressed: CC1 %d mV CC2 %d mV VBUS %d mV\n", cc1, cc2, vbus);
            else if (act == Act::Release) K2LOG("[WAKE] + released after %d ms: CC1 %d mV CC2 %d mV VBUS %d mV\n", ms, cc1, cc2, vbus);
            else K2LOG("[WAKE] t=%d ms key=%d CC1 %d mV CC2 %d mV VBUS %d mV\n", ms, plus_watch_.down() ? 1 : 0, cc1, cc2, vbus);
        }
    }
    if (vid_read_ == 1) { if (!vid_wait()) launch(); }   // the VID read before the run: the start goes on once it is in
    else if (stage_ == Stage::Waiting) wait_step(now);
    // The confirm window ran out without the second START press: nothing was touched (no Rd, no identity), so only the window goes.
    if (confirming_ && static_cast<int32_t>(now - confirm_until_) >= 0) invalidate_confirmation();
    if (guard_stage(stage_) && static_cast<int32_t>(now - guard_t_) >= static_cast<int32_t>(raguard::kSampleMs)) guard_sample(now);
    // A remote START is confirmed like the second OK, once the Ra guard holds a full window of passive readings (~0.8 s, as long
    // as a person takes at the least) and the window still describes the proposal it opened on.
    if (remote_confirm_ && guard_.count() >= raguard::PeakWindow::kSamples) {
        remote_confirm_ = false;
        if (stage_ == Stage::Review && confirm_live()) { K2LOG("[TEST] remote START confirmed\n"); confirmed_start(); }
        else invalidate_confirmation();
    }
    if (runner_.attaching()) fusb302::attach_scan();   // Rd is back on: notice the charger's Rp (START's blocking loop does the same)
    const auto before = runner_.state();
    // The journal's own plan write (still arming) goes before the Runner: it is held in Baseline until the header is on flash.
    if (arm_) arm_step(now);
    if (reattach_) reattach_step(now);
    runner_tick(now);
    journal_pump(now);   // out of the row: the held-back records go in now, one file per tick on a quiet link
    // The row that just began (the Runner has no hook for it): its first pass as Running names it for the live stream.
    if (const auto idx = runner_.index(); idx < runner_.steps().size() && idx != g_ev_row && runner_.steps()[idx].verdict == ct::Verdict::Running) {
        const auto& s = runner_.steps()[idx];
        g_ev_row = static_cast<uint16_t>(idx);
        gap::loop.begin_window(); gap::ui.begin_window(); paint::meter.begin_window();   // the row's own longest gaps and paint cost (read by record())
        gap::blocked.begin_window(now);
        runev::emit(runev::Code::RowStart, now, ev8(idx), static_cast<uint16_t>(s.group), static_cast<uint16_t>(s.algorithm), s.pos);
    }
    if (runner_.suspended()) {
        runev::emit(runev::Code::Suspend, now, ev8(runner_.index()));
        // A self-powered K2 lost VBUS but still runs (a reset normally ends it before this line): the run is not over. The journal
        // stays open with its phase marker, the rows stay Pending, and the usual unattended resume waits for VBUS to be steady.
        // (Hardware 2026-11-06: finalizing here is what turned a lost brick into "stopped (source lost)" with every row skipped.)
        K2LOG("[TEST] suspended: VBUS lost on a self-powered K2, resume when steady\n");
        resume_pending_ = true; auto_resume_ = true; gate_.reset();
        resume_rd_ = resume_hold_ = resume_refused_ = false;
        set_stage(Stage::Resume);
        return;
    }
    if (journal_active_ && (runner_.state() == ct::State::Done || runner_.state() == ct::State::Stopped)) {
        if (arm_ == 1) arm_abort();
        else {
            if (!journal_closed_) {
                arm_ = 0; runner_.hold(false);
                charger_journal::hw::cancel();
                sync_deep();
                charger_journal::hw::finish(static_cast<uint8_t>(runner_.state()), static_cast<uint8_t>(runner_.reason()));
                journal_closed_ = true;
            }
            // Finish closed the run: the skip rows the Runner wrote after it are not journaled (a closed run is never resumed).
            journal_active_ = false;
        }
    }
    if (runner_.state() != before) {
        // The state's full name is fixed text: it belongs in the format string, not in a %s (the binlog cuts %s at 12 bytes).
        // One emit through a table of the formats (their ids on the device: the same msg# lines as one K2LOG per state).
#if defined(__arm__) && !defined(K2_LOG_TEXT)
#define K2_STATE_LOG(f) ::k2::logdb::id(f)
        using StateLog = uint16_t;
#else
#define K2_STATE_LOG(f) f
        using StateLog = const char*;
#endif
        static constexpr StateLog kStateLog[] = {   // ct::State order
            K2_STATE_LOG("[TEST] Setup %s\n"),   // k2-plain: log format (its id on the device)
            K2_STATE_LOG("[TEST] Verify 5V %s\n"),   // k2-plain: log format (its id on the device)
            K2_STATE_LOG("[TEST] Negotiating %s\n"),   // k2-plain: log format (its id on the device)
            K2_STATE_LOG("[TEST] Hold %s\n"),   // k2-plain: log format (its id on the device)
            K2_STATE_LOG("[TEST] Return to 5V %s\n"),   // k2-plain: log format (its id on the device)
            K2_STATE_LOG("[TEST] Complete %s\n"),   // k2-plain: log format (its id on the device)
            K2_STATE_LOG("[TEST] Stopped %s\n"),   // k2-plain: log format (its id on the device)
            K2_STATE_LOG("[TEST] UNSAFE: unplug source %s\n"),   // k2-plain: log format (its id on the device)
            K2_STATE_LOG("[TEST] Detach charger %s\n"),   // k2-plain: log format (its id on the device)
            K2_STATE_LOG("[TEST] Initializing... %s\n"),   // k2-plain: log format (its id on the device)
            K2_STATE_LOG("[TEST] SVOOC ceiling %s\n")};   // k2-plain: log format (its id on the device)
#undef K2_STATE_LOG
        static_assert(std::size(kStateLog) == unsigned(ct::State::Ceiling) + 1, "one line per runner state");
        const char* reason_name = ct::name(runner_.reason());
        const unsigned st = static_cast<unsigned>(runner_.state());
        if (st < std::size(kStateLog)) {
#if defined(__arm__) && !defined(K2_LOG_TEXT)
            usb::log_packed(kStateLog[st], logfmt::signature("%s"), reason_name);
#else
            usb::log_fmt(kStateLog[st], reason_name);
#endif
        }
        if (runner_.state() == ct::State::Done) save_card();
        if (runner_.state() == ct::State::Done || runner_.state() == ct::State::Stopped) {
            emit_end(now);
            release_run();   // the run is over: passive again (Ra mode and the dialog's spoof end with it)
            fusb302::run_left_mark();   // its 5 V contract lingers: the next START may take it over
            transcap::disarm_if_armed();   // the last row's frozen capture stays readable (the web)
            set_stage(Stage::Results);
            chain_decide();
        }
    }
}
void ChargerTestSession::invalidate_confirmation() {
    if (confirming_ && view_) view_->on_confirmation_dropped();   // the footer and the START cell show the confirmation
    if (remote_confirm_) K2LOG("[TEST] remote START dropped: the confirmation closed\n");
    confirming_ = false; confirm_until_ = 0; confirm_proposal_ = {}; remote_confirm_ = false;
}
// The remote START: Review (the "All tests" preset first when asked), then the first press's path. A refusal there is the
// device's own (start_failed: the log line, the reason recorded on the runner, the footer words) and comes back at once.
ChargerTestSession::RemoteStart ChargerTestSession::remote_start(bool all_tests) {
    RemoteStart r;
    if (stage_ == Stage::ListWarn) {   // the warning is up: the remote's START confirms past it, as OK on "Start anyway"
        K2LOG("[TEST] remote START confirms past the list warning\n");
        list_ok_ = true;
        launch();
        return r;
    }
    if (start_held()) { r.result = RemoteStart::Result::Busy; return r; }
    if (all_tests) options_.selected = preset_mask(0);
    if (stage_ != Stage::Review) set_stage(Stage::Review, kStartRow);
    else { invalidate_confirmation(); selection_ = kStartRow; }
    open_confirmation();
    if (!confirming_) {
        r.result = RemoteStart::Result::Refused;
        r.reason = runner_.reason(); r.refusal_mv = runner_.refusal_mv();
        return r;
    }
    remote_confirm_ = true;   // poll() confirms it once the Ra guard's window is full
    K2LOG("[TEST] remote START: confirm window open, selected=%u units=%u\n", unsigned(options_.selected), unsigned(options_.units.n));
    return r;
}
// BACK's order: a resume offer, a live run, the confirm window, the wait, the Refuse warning.
ChargerTestSession::Stopped ChargerTestSession::stop() {
    if (stage_ == Stage::Resume) { abandon_run(); return Stopped::Resume; }
    if (runner_.busy()) { cancel(); return Stopped::Run; }
    if (vid_read_ == 1) { K2LOG("[TEST] START cancelled in the VID read\n"); invalidate_confirmation(); release_run(); return Stopped::Wait; }
    if (confirming_) { invalidate_confirmation(); return Stopped::Confirmation; }   // nothing was touched
    if (stage_ == Stage::Waiting) { wait_abort(); return Stopped::Wait; }           // Rd back, nothing started
    if (stage_ == Stage::Refuse) { set_stage(Stage::Review, kStartRow); return Stopped::Refusal; }   // nothing was touched
    if (stage_ == Stage::ListWarn) { list_abort(); return Stopped::Wait; }          // Rd back, nothing started
    return Stopped::Nothing;
}
void ChargerTestSession::cancel() {
    if (stage_ == Stage::Waiting) { wait_abort(); return; }   // release_run() and the stage are its business
    if (stage_ == Stage::ListWarn) { list_abort(); return; }
    if (vid_read_ == 1) { release_run(); return; }   // the VID read before START: nothing started
    if (resume_pending_ && resume_rd_) return;   // a page change keeps the resume's Rd: the resume goes on in the background, only BACK on its page ends it
    const auto before = runner_.state();
    runner_.cancel(input(ctx_.now)); invalidate_confirmation();
    const bool ended = runner_.state() != before && (runner_.state() == ct::State::Done || runner_.state() == ct::State::Stopped);
    if (ended) emit_end(ctx_.now);
    release_run();
    if (ended) fusb302::run_left_mark();
    transcap::disarm_if_armed();
}
// The run is over (Done or Stopped): how it ended and how many rows got a verdict, for the live stream.
void ChargerTestSession::emit_end(uint32_t now) {
    uint16_t finished = 0;
    for (const auto& s : runner_.steps()) if (s.verdict != ct::Verdict::Pending && s.verdict != ct::Verdict::Running) finished++;
    runev::emit(runev::Code::End, now, static_cast<uint8_t>(runner_.state()), finished, static_cast<uint16_t>(runner_.reason()));
}
// Passive again. The dialog's Ra mode and spoof end with the Rd; the identity of the run stays for the card header.
// `rd_for_run(false)` already drops the Ra mode of a run that owns it; the explicit off covers a START that never got
// as far as the Rd, and the forced scan line goes with it.
void ChargerTestSession::release_run() {
    reattach_drop();   // a run that ends inside the planned re-attach gives the Rd back and the marker to the follower first
    rdcomeback::set_run_cable({});   // no run: the intent marker follows a session without an identity
    vid_read_ = 0;                   // a VID read in flight starts nothing now
    fusb302::set_run_owner(false);   // the sleeping-port wake may act again
    fusb302::rd_for_run(false);
    drop_identity();
}
// The Ra mode, the forced scan line and the spoof off. The identity the run was started with (run_cable_) is kept: the card
// header names it and identity(true) arms it again.
void ChargerTestSession::drop_identity() {
    ra_live_ = false;
    const bool back_to_user = oppo_forced_ && oppo_user_;
    if (oppo_forced_) { oppo_seen_ = static_cast<uint16_t>(std::min<unsigned>(0xFFFFu, unsigned(oppo_seen_) + (emk_spoof::oppo_auth() - oppo_base_))); oppo_forced_ = oppo_user_ = false; }
    if (dialog_ra_) { fusb302::ra_set(false); fusb302::set_force_line(0); }
    if (dialog_spoof_ && !spoof_user_ && !back_to_user) ctx_.cables.disarm();   // what a run armed goes with it; the user's own Tools spoof stays
    dialog_ra_ = dialog_spoof_ = spoof_user_ = false;
    if (back_to_user) {   // the OPPO window had taken the user's Tools spoof over: its record goes back (no Ra), armed as the user left it
        ctcable::Facts facts{};
        char name[emlib::kNameMax + 1] = {};
        if (ctx_.cables.arm(run_cable_, facts, name) != CableIdentityList::ArmErr::Ok) K2LOG("[TEST] Tools spoof: could not be put back after the OPPO unit\n");
    }
}
// The identity per unit mode (charger_test::Env::identity): on for the Pd-mode units, off for the Legacy ones. Baseus 70W
// (2026-11-07): under the Ra mode every D+/D- handshake got no answer; with plain Rd 27 of 54 rows passed. Called by the runner
// while detached (Rd off), so the Ra and the spoof are in place before the Rd of the next attach. No identity selected = no-op.
// Re-arming fails only when a tool or the 5 V handover is busy (footer message): the Pd unit then runs without the identity.
void ChargerTestSession::identity(bool on) {
    if (cc_armed_) { cc_armed_ = false; drop_identity(); }   // the cable check's last read: its identity goes before the run's own
    if (run_cable_.kind == ctcable::Kind::Off && !oppo_forced_) return;
    if (!on) { drop_identity(); runev::emit(runev::Code::Identity, ctx_.now, 0); return; }
    if (!oppo_forced_ && dialog_spoof_ && dialog_ra_ && emk_spoof::active()) return;   // still armed (the START's, or a Pd unit after a Pd unit)
    drop_identity();   // an OPPO identity goes here: the run's own choice (none: nothing) is what the next unit wears
    if (run_cable_.kind == ctcable::Kind::Off) { runev::emit(runev::Code::Identity, ctx_.now, 0); return; }
    if (arm_cable(run_cable_, true)) { fusb302::ra_run_own(); runev::emit(runev::Code::Identity, ctx_.now, 1); }
    else K2LOG("[TEST] cable identity: could not be re-armed for the Pd unit\n");
}
// The OPPO units (VOOC family, D+/D-) always present the built-in OnePlus cable (VID 22D9, 20 V 5 A) on SOP', whatever the run's
// cable step picked (docs/features/CHARGER_TEST_FLOW.md). Called by the runner while detached, like identity(). run_cable_, run_facts_
// and the card header's name stay the run's own: the next identity(true) / identity(false) puts the run's choice back.
// The charger's SOP' AUTH challenge stays unanswered (no keys); the spoof counts the ones it sees.
bool ChargerTestSession::oppo_available() const { return !ctx_.inline_mode; }
bool ChargerTestSession::identity_oppo() {
    if (oppo_forced_ && dialog_spoof_ && dialog_ra_ && emk_spoof::active()) return true;   // OPPO unit after an OPPO unit
    // The Tools spoof the run presents as its own pick: armed and the run's choice, but not armed by the run (an earlier drop_identity()
    // cleared the flags and left it armed).
    const bool user = oppo_user_ || (!oppo_forced_ && run_cable_.kind != ctcable::Kind::Off && emk_spoof::active() &&
                                     (spoof_user_ || !dialog_spoof_) && ctx_.cables.armed_choice() == run_cable_);
    drop_identity();
    const auto keep_cable = run_cable_;
    const auto keep_facts = run_facts_;
    char keep_name[sizeof run_cable_name_];
    std::memcpy(keep_name, run_cable_name_, sizeof keep_name);
    const bool ok = arm_cable(ctcable::Choice{ctcable::Kind::Builtin, static_cast<uint16_t>(emrec::kOnePlusId)}, true);
    run_cable_ = keep_cable; run_facts_ = keep_facts;
    std::memcpy(run_cable_name_, keep_name, sizeof keep_name);
    if (!ok) { K2LOG("[TEST] OPPO cable identity: could not be armed\n"); return false; }
    fusb302::ra_run_own();
    oppo_forced_ = true; oppo_user_ = user;
    oppo_base_ = emk_spoof::oppo_auth();
    runev::emit(runev::Code::Identity, ctx_.now, 1);
    return true;
}
// The cable check (charger_test::Env::cable_identity): no e-marker = no spoof and no Ra mode; the 3 A read presents the generic cable
// with its current field at 3 A, the 5 A read the built-in EPR 50 V 5 A cable (the identity proven on hardware). Called while detached;
// a self-powered K2 keeps its pinned Ra (only the spoof changes). The run's own identity comes back with identity(true).
ct::CableSkip ChargerTestSession::cable_identity(ct::CableId k) {
    if (ctx_.inline_mode) return ct::CableSkip::Inline;
    drop_identity();
    cc_armed_ = false;
    const bool pinned = self_supplied();
    if (k == ct::CableId::None) {
        if (physical_cable().observed) return ct::CableSkip::EMarker;   // the cable's own e-marker would answer
        if (fusb302::ra_active() && !fusb302::ra_set(false)) return ct::CableSkip::RaRefused;
        if (emk_spoof::active()) ctx_.cables.disarm();
        return ct::CableSkip::Ran;
    }
    emrec::Record rec;
    if (k == ct::CableId::Cable5AEpr) rec = emrec::builtin_cable(emrec::kEprId);
    else {
        const auto& g = emrec::builtin_info(0);   // the generic passive cable, its VBUS current field (bits 6:5) at 3 A, Max VBUS 20 V
        auto v = g.vdos;
        v[4] = (v[4] & ~((3u << 5) | (3u << 9) | (1u << 17))) | (1u << 5);
        rec = emrec::make(v, g.spec_rev, g.record_name);
    }
    if (emk_spoof::arm_run(rec) != emk_spoof::Err::Ok) return ct::CableSkip::NoSpoof;
    if (!pinned && !fusb302::ra_set(true)) { emk_spoof::disarm(); return ct::CableSkip::RaRefused; }
    if (!pinned) fusb302::ra_run_own();
    dialog_spoof_ = true; dialog_ra_ = !pinned; cc_armed_ = true;
    runev::emit(runev::Code::Identity, ctx_.now, 1);
    return ct::CableSkip::Ran;
}
uint16_t ChargerTestSession::oppo_challenges() const {
    const unsigned open = oppo_forced_ ? emk_spoof::oppo_auth() - oppo_base_ : 0u;
    return static_cast<uint16_t>(std::min<unsigned>(0xFFFFu, unsigned(oppo_seen_) + open));
}
// The Ra guard (include/k2/pd/ra_guard.hpp): the lines are read while the dialog is open, with the K2 passive, so the
// Ra mode is never turned on across a cable. A sample every raguard::kSampleMs; the verdict follows the peak of the last 8.
void ChargerTestSession::guard_sample(uint32_t now) {
    guard_t_ = now;
    guard_.add(ctx_.analog ? ctx_.analog->cc1_mv : -1, ctx_.analog ? ctx_.analog->cc2_mv : -1);
}
raguard::Topology ChargerTestSession::guard_topology(uint32_t now, bool log) {
    guard_sample(now);   // the freshest reading counts too: a dialog answered within one sample period still has two
    raguard::Reading r;
    r.cc1_mv = guard_.cc1(); r.cc2_mv = guard_.cc2();
    r.vbus_mv = ctx_.pm_online ? ctx_.vbus_fast_mv : -1;
    // Passive = nothing of ours on the lines: no run Rd, no Ra mode, no boot Rd, no sink inline. Anything else
    // changes what the lines read and the guard cannot judge.
    r.passive = !fusb302::rd_for_run_on() && !fusb302::ra_active() && !fusb302::self_powered() && !ctx_.inline_mode;
    const auto t = raguard::classify(r);
    if (log) K2LOG("[GUARD] cc1 %d cc2 %d vbus %d mV passive %d -> %s\n", int(r.cc1_mv), int(r.cc2_mv), int(r.vbus_mv), int(r.passive), raguard::name(t));
    return t;
}
int ChargerTestPage::last_row() const { return std::max(0, row_count() - 1); }
result_layout::LinePick ChargerTestPage::pick_line(int line) const {
    if (line < 0 || static_cast<size_t>(line) >= line_n_) return {};
    const auto ln = lines_[static_cast<size_t>(line)];
    const auto& row = layout_.rows[ln.row()];
    if (row.kind != result_layout::CompactKind::Pd) return {};
    result_layout::RowTokens rt;
    result_layout::row_tokens(layout_, ln.row(), s_.runner_.steps(), s_.runner_.sweep_view(), rt);
    return result_layout::line_pick(rt, ln, s_.runner_.steps(), row.mv & 1u);
}
bool ChargerTestSession::confirm_live() const {
    return confirming_ && static_cast<int32_t>(ctx_.now - confirm_until_) < 0 && proposal(input(ctx_.now)) == confirm_proposal_;
}
// The remote / test seam: select an identity in the shared list. A clone that is not in the library is refused.
bool ChargerTestSession::set_cable_choice(ctcable::Choice c) {
    if (!ctx_.cables.select(c)) return false;
    invalidate_confirmation();
    if (stage_ == Stage::Cable) {
        selection_ = ctx_.cables.index_of(ctx_.cables.selected());
        if (view_) view_->on_cable_changed();
    }
    return true;
}
// The saved clones' names of the rows the Cable list is about to show (same window arithmetic as update()). A clone that
// cannot be read keeps its slot empty and the row says "Clone #n".
void ChargerTestSession::fill_cable_names() {
    if (stage_ != Stage::Cable) return;
    const int r = std::max(ctx_.rows.visible(), kit::kWindowRows);
    const int first = CableIdentityList::window_first(ctx_.rows.state().offset, selection_, r, ctx_.cables.count());
    ctx_.cables.fill_names(first, r);
}
ctcable::Info ChargerTestSession::cable_info() const {
    ctcable::Info i;
    i.choice = ctx_.cables.selected(); i.run = run_cable_;
    std::memcpy(i.run_name.data(), run_cable_name_, std::min(i.run_name.size(), sizeof run_cable_name_));
    return i;
}
// The dialog's OK: the identity answers the charger's SOP' Discover Identity (spoof) and the Ra mode makes the charger
// ask (PC13 high = an Ra on CC1, Rd on CC2 alone, from before the Rd until the run ends). START takes the spoof over:
// whatever is armed now (a Tools -> Spoof arming, a boot arming, the remote) is disarmed unless it is the pick, which
// arms again below; Off arms nothing, so a START with Off leaves nothing armed. False = refused with the reason on
// the footer, nothing left armed by this call.
// A source attached and powered with the K2 on a host (not pinned, not charger-fed): the Ra mode detaches it.
static bool live_attach(const UiContext& ctx) {
    return !self_supplied() && fusb302::caps().active_cc != 0 && fusb302::pin_rd() == 0 &&
           !pd::start_needs_rd(ctx.inline_mode, ctx.vbus_fast_mv);
}
bool ChargerTestSession::apply_cable(ctcable::Choice c) {
    const bool applied = c == run_cable_ &&
        (c.kind == ctcable::Kind::Off ? !dialog_spoof_ && !emk_spoof::active() : dialog_spoof_ && dialog_ra_ && emk_spoof::active());
    if (applied) return true;   // the confirm window was dropped and START is pressed again: same identity, nothing to redo
    const bool live = live_attach(ctx_) && (!fusb302::ra_active() || dialog_ra_);   // sampled before the release: it may end the attach's bookkeeping
    release_run();
    // A released 5 V contract is START's to take over, a user's own (pd attach, pd release) too (user, 2026-11-29). A held one is not.
    if (pd::run_left_hold(fusb302::sink_status(), true)) fusb302::run_left_mark();
    if (emk_spoof::active() && !(ctx_.cables.armed() && ctx_.cables.armed_choice() == c)) ctx_.cables.disarm();
    if (!arm_cable(c)) return false;
    ra_live_ = ra_live_ || (live && dialog_ra_);
    return true;
}
// The arming half of apply_cable (also the resume path, which must not drop the Rd the run already owns).
// `in_run`: the run itself re-arms the identity for a Pd unit. Its own run is "busy" to spoof_busy() and must not refuse it, and a
// refusal leaves the run's identity (card header, facts) as it was.
__attribute__((noinline)) bool ChargerTestSession::arm_cable(ctcable::Choice c, bool in_run) {
    ra_live_ = false;   // the flag belongs to the arm that set it (present_rd consumes it right after)
    if (!in_run) { run_cable_ = {}; run_facts_ = {}; run_cable_name_[0] = 0; }
    if (c.kind == ctcable::Kind::Off) return true;
    c = ctcable::canonical(c);   // a journal written before id 3 was retired resumes as id 4 (the card kind records the canonical id)
    if (!in_run) {
        if (const char* busy = ctx_.ui->busy_reason()) {
            K2LOG("[TEST] cable arm refused: %s\n", busy);   // the footer alone was invisible to ct_start.py (2026-11-10, 72c2e28)
            message(busy);
            return false;
        }
    }
    ctcable::Facts facts{};
    char name[emlib::kNameMax + 1] = {};
    // The Ra mode on an attached source detaches it (the driver's rule): START then holds the Rd off for the gap (present_rd).
    // (A source whose VBUS is down is cold already: the Rd it needs goes on at once.)
    const bool detaches = !in_run && live_attach(ctx_) && !fusb302::ra_active();
    // Callers drop the run's own arming first (release_run / identity), so an identity still armed for `c` is the user's
    // (Tools -> Spoof): it is presented, not owned, and the run's end must not disarm it.
    bool already = false, ra_ok = false;
    const auto r = ctx_.cables.present(c, facts, name, already, ra_ok);   // the one arming path (Tools -> Spoof and the PD Spec use it too)
    if (r != CableIdentityList::ArmErr::Ok) {
        message(r == CableIdentityList::ArmErr::Gone ? K2_P("Saved clone gone")
                : r == CableIdentityList::ArmErr::Inline ? K2_P("Live sink. Unplug load") : K2_P("Bad saved record"));
        return false;
    }
    if (!ra_ok) {
        message(emkra::refuse_footer(fusb302::ra_refusal()));   // the reason: a contract, a tool, a pin, a live sink
        return false;
    }
    dialog_spoof_ = dialog_ra_ = true;
    ra_live_ = detaches;
    spoof_user_ = already;
    run_cable_ = c; run_facts_ = facts;
    std::strncpy(run_cable_name_, name, sizeof run_cable_name_ - 1);
    K2LOG("[TEST] cable identity: %s (Ra mode)\n", name);
    return true;
}
// The limits of a choice that is not armed yet (the planned re-attach is announced before the START arms anything).
__attribute__((noinline)) static bool selected_facts(ctcable::Choice c, ctcable::Facts& f) {
    c = ctcable::canonical(c);
    if (!ctcable::valid(c) || c.kind == ctcable::Kind::Off) return false;
    if (c.kind == ctcable::Kind::Builtin) { f = ctcable::facts(emrec::builtin_cable(c.seq)); return true; }
    emlib::Entry e;
    emk_quirk::Quirks quirks;
    if (!storage::lib_get(c.seq, e, quirks)) return false;
    f = ctcable::facts(e.rec);
    return true;
}
// START is two OK presses on Review, in this order: the confirmation (the "no load" warning, nothing touched), then the
// guard, the identity, and last of all the Rd with the wait for the charger; the run starts by itself when VBUS is ready.
// The first press: open the confirm window. No Rd, no identity, no guard, no e-marker scan. A source that is not up
// yet is what the Rd is for, so a "no source" / "not safe 5 V" preview is not refused here; the preflight judges it again
// when the wait ends. Every other refusal shows on the footer at once, with no window.
void ChargerTestSession::open_confirmation() {
    list_ok_ = false;   // the warning is answered per START
    const auto in = input(ctx_.now);
    const auto preview = ct::Runner::preview(fusb302::caps(), plan_options(), in);
    const bool later = (preview.refusal == ct::Reason::NoSource || preview.refusal == ct::Reason::Release) &&
                       pd::start_needs_rd(ctx_.inline_mode, ctx_.vbus_fast_mv);
    // One reading inside the fall of a USB-A port's auto-off cut (1 V up to vSafe5V) is not a refusal: START's own check waits for it.
    const bool in_cut = preview.refusal == ct::Reason::Release && ct::dip_reading(in.vbus_mv);
    if (preview.refusal != ct::Reason::None && !later && !in_cut) {
        start_failed(preview.refusal, ctx_.ui->busy_reason(), in.vbus_mv);   // the log line + footer + recorded reason
        return;
    }
    // The same rule begin_run applies to the identity the START arms: the footer says so when the K2 is going to blink off.
    const auto sel = ctx_.cables.selected();
    ctcable::Facts fx;
    // The footer promises the blink only when the facts are in hand: the source's claim (Source_Caps_Ext) was read in this attach.
    // The preview touches nothing, so a claim it does not have is not asked for here; the run asks it in its arm (claim_step).
    confirm_reattach_ = selected_facts(sel, fx) && source_claim_w() != 0 &&
        rdintent::plan_reattach(sel, fx, fusb302::pin_rd(), fusb302::self_powered(),
                                rdintent::cable_limited(fusb302::caps(), source_claim_w()));
    confirming_ = true; confirm_until_ = ctx_.now + Ui::kConfirmWindowMs; confirm_proposal_ = proposal(in);
}
// The second press: an identity needs the charger directly on the plug (include/k2/pd/ra_guard.hpp), so the guard judges
// the lines first and a refusal opens the Refuse stage; then the identity is armed — whatever was armed is disarmed
// first and the pick takes over (Off arms nothing) — and the start goes on with the Rd and the wait.
void ChargerTestSession::confirmed_start() {
    spec_chain_ = chain_live_ = false;   // a new run: the last one's Then PD Spec is no longer due
#if K2_PDSPEC
    ctx_.ui->pd_spec().chain_note(PdSpecSession::kChainNone);   // the web follows this run's outcome, not the last one's
#endif
    const bool skip_spoof = skip_spoof_run_;   // "Start, skip spoof" on the Refuse stage: this run without the identity
    skip_spoof_run_ = false;                  // the stored pick stays; only this run carries no identity
    const auto choice = skip_spoof ? ctcable::Choice{} : ctx_.cables.selected();
    const bool bypass = guard_bypass_;   // "Start anyway" on the Cable-connected warning: the identity runs, the reading is recorded
    guard_bypass_ = false;
    run_guard_ = 0;
    if (choice.kind != ctcable::Kind::Off) {
        topology_ = guard_topology(ctx_.now);
        const bool refused = !raguard::spoof_allowed(topology_);
        if (refused && !bypass) { set_stage(Stage::Refuse); return; }
        run_guard_ = static_cast<uint8_t>((1 + static_cast<uint8_t>(topology_)) | (refused ? 0x80 : 0));
        if (refused) K2LOG("[GUARD] started anyway against a %s reading\n", raguard::name(topology_));
    }
    // A self-powered K2 is attached to the charger before it can show a cable, and a charger that reads the e-marker does so at its
    // attach: no warning for that. The run goes straight on; begin_run plans the re-attach when it pays (plan_reattach).
    if (apply_cable(choice)) press_start();
    else invalidate_confirmation();   // refused (message on the footer): the next OK is a first one again
}
// After the identity is settled: Rd (and the wait for VBUS) as the last stage, then the run.
void ChargerTestSession::press_start() {
    if (start_begin()) { wait_step(ctx_.now); return; }   // Waiting; a charger already up ends it on this very call
    launch();
}
// Back to a passive K2 on Review with the reason on the footer: nothing started.
void ChargerTestSession::start_failed(const char* why) {
    release_run();
    if (stage_ != Stage::Review) set_stage(Stage::Review, kStartRow);   // from Waiting; set_stage clears the message, so it comes after
    message(why);
}
// A START the preflight refused: one [TEST] log line with the reason (a remote START, tools/ct_start.py, prints it
// when the run id stays 0), the reason + measured VBUS recorded on the runner (the remote summary reads them), and
// the footer words on screen.
void ChargerTestSession::start_failed(ct::Reason r, const char* busy, int vbus_mv) {
    // The log line names the holding tool when busy, and what latched the inline state on "load attached".
    const pd::InlineCause cause = ctx_.ui->link().inline_cause();
    const char* detail = r != ct::Reason::Inline ? busy : cause != pd::InlineCause::None ? pd::inline_cause_name(cause) : nullptr;
    runner_.note_preflight_refusal(r, vbus_mv, detail);
    StrBuf<32> t;
    review_refusal(r, busy, vbus_mv, t);
    start_failed(t.c_str());
}
// The preflight on the final reading (the wait changed it), then the run itself.
void ChargerTestSession::launch() {
    const bool list_ok = list_ok_;   // answered once: a refusal below starts over
    list_ok_ = false;
    const auto in = input(ctx_.now);
    const auto preview = ct::Runner::preview(fusb302::caps(), plan_options(), in);
    // A reading inside a port cut's fall is waited for by the runner's own 5 V check (Runner::start), not refused here.
    const bool in_cut = preview.refusal == ct::Reason::Release && ct::dip_reading(in.vbus_mv);
    if (preview.refusal != ct::Reason::None && !in_cut) {
        start_failed(preview.refusal, ctx_.ui->busy_reason(), in.vbus_mv);   // the wait ended in a refusal: the log says why
        return;
    }
    if (vid_wait()) return;   // reading the charger's ID first: poll() calls launch() again once it is in
    if (!list_ok && list_changed()) {   // the caps are in and the charger is attached: say what changed before the run takes its slot
        K2LOG("[TEST] list changed since the card's last run: %uW now, %uW before\n", unsigned(warn_.now_w), unsigned(warn_.last_w));
        set_stage(Stage::ListWarn);
        return;
    }
    begin_run();
}
// The charger's list against what its card ran on last time (same stable id, same cable class). Only an identity already decoded
// names the charger; with none known there is nothing to compare and the run starts (the card is found by its list then).
bool ChargerTestSession::list_changed() { return live_list_changed(provisional_cls(), warn_); }
// The cable class before the run: the armed identity (the built-in Xiaomi and OnePlus ones by id, any other a 5 A one) or what the
// plug reads. save_card() takes the final one from the run's facts.
uint8_t ChargerTestSession::provisional_cls() const {
    report_card::Cable c;
    if (run_cable_.kind != ctcable::Kind::Off) {
        c.flags = report_card::kCableSpoofed;
        c.kind = run_cable_.kind == ctcable::Kind::Builtin ? uint8_t(run_cable_.seq) : uint8_t(0);
        c.max_ma = 5000;
    } else {
        const auto& em = fusb302::emarker();
        c.max_ma = em.valid ? uint16_t(em.max_current_a * 1000u) : physical_cable().max_ma;
    }
    return report_card::cable_class(c);
}
// START on a PD source whose VID is not decoded yet asks the charger first (Discover Identity, Source_Capabilities_Extended), bounded:
// the list check knows the charger only by its id (user, 2026-11-30), and the VOOC family and VIVO rows run only on OPPO / OnePlus / vivo
// chargers (ct::bbk_vid, user 2026-11-29). No answer leaves the VID unknown: no list warning, and those rows run (with the quick give-up).
// true = still reading.
VidRead vid_read_start() {
    if (!fusb302::caps().valid || pd::real_vid(live_card_identity().vid)) return VidRead::Skip;
    if (!fusb302::reread_start(pd::kRereadIdentity | pd::kRereadCapsExt)) return VidRead::Refused;
    return fusb302::reread_status().state == pd::RereadState::Running ? VidRead::Started : VidRead::Skip;   // over at once: nothing to ask
}
bool vid_read_busy(std::uint32_t elapsed_ms) { return fusb302::reread_status().state == pd::RereadState::Running && elapsed_ms < kVidReadMs; }
bool ChargerTestSession::vid_wait() {
    if (vid_read_ == 2) return false;
    if (vid_read_ == 1) {
        if (vid_read_busy(ctx_.now - vid_t0_)) return true;
        vid_read_ = 2;
        K2LOG("[TEST] VID read: 0x%04X (%u ms)\n", unsigned(live_card_identity().vid), unsigned(ctx_.now - vid_t0_));
        return false;
    }
    vid_read_ = 2;
    const VidRead g = vid_read_start();
    if (g == VidRead::Refused) K2LOG("[TEST] VID read refused\n");
    if (g != VidRead::Started) return false;
    vid_read_ = 1; vid_t0_ = ctx_.now;
    message(K2_P("Reading charger VID"));
    return true;
}
void ChargerTestSession::list_abort() {
    K2LOG("[TEST] START cancelled at the list warning\n");
    release_run();
    set_stage(Stage::Review, kStartRow);
}
void ChargerTestSession::begin_run() {
#if K2_PDSPEC
    ctx_.ui->pd_spec().yield_record();
#endif
    seen_cable_ = false;   // a new run reads its own cable
    oppo_seen_ = 0;        // the OPPO challenge count is per run
    att_req0_ = 0;         // until the first unit attach: the reads since the arm
    auto in = input(ctx_.now);
    // VBUS up with no Rp anywhere on the line: a USB-A style port, whose output a detach never turns off.
    in.no_cc = in.vbus_mv >= pd::kVSafe0Mv && !in.self_powered && !fusb302::rp_on_line();
    journal_active_ = false; capture_kept_ = false; reattach_plan_ = false; reattach_ask_ = false; reattach_ = 0;
    capture_identity();
    in.src_vid = pd::real_vid(card_id_.vid) ? card_id_.vid : 0;   // the VOOC / VIVO rows' vendor gate (ct::bbk_vid)
    const auto run_options = plan_options();
    run_extra_ = run_options.selected & ~options_.selected;
    const auto r = runner_.start(fusb302::caps(), run_options, in, true);
    K2LOG("[TEST] start selected=%u units=%u level=%s -> %s\n", unsigned(run_options.selected), unsigned(options_.units.n),
          ct::name(options_.level), ct::name(r));
    charger_journal::RunMeta meta;
    meta.units = options_.units;
    meta.pps_sweep = options_.pps_sweep;   // a resumed run re-plans the sweep rows from the journaled options
    meta.avs_sweep = options_.avs_sweep;
    meta.scp_sweep = options_.scp_sweep;
    meta.level = options_.level;           // a resumed Light run stays Light (never replanned as Medium)
    meta.sweep_depth = options_.sweep_depth;
    meta.unattended = self_supplied();   // the K2 runs on the measured port (pinned Rd or bus-powered): the run never detaches
    self_run_ = meta.unattended;
    meta.cable_kind = static_cast<uint8_t>(run_cable_.kind); meta.cable_seq = run_cable_.seq;
    meta.guard = run_guard_;   // the Ra guard's reading when the identity was started (and whether the user went on anyway)
    options_.units = {};   // an explicit unit list serves one run; the next START uses the default order
    if (remote_level_) {   // a remote charger-level serves one run; the next on-device run uses Settings > Test level
        remote_level_ = false;
        const uint8_t saved = uiprefs::stored().ct_level;
        options_ = ct::with_level(options_, saved < ct::kLevelCount ? ct::Level(saved) : ct::Level::Medium);
    }
    invalidate_confirmation();
    if (r == ct::Reason::None || runner_.state() == ct::State::Unsafe) {
        fusb302::set_run_owner(true);   // from the START itself, not from the next tick
        g_ev_row = kNoRow;
        gap::blocked.begin_run(ctx_.now);
        runev::emit(runev::Code::Start, ctx_.now, ev8(meta.units.n), ev8(runner_.steps().size()), 0);
        // The plan goes to flash in pieces, one file per tick on a quiet link (a synchronous begin held the main loop 1.5-2.2 s with
        // the charger's contract up, 2026-11-08: no GoodCRC, hard reset). The Runner waits in its Baseline for it (hold), so no
        // request, and no phase marker, comes before the header; the meta record follows the header.
        // The identity rides in the intent marker for the whole run (a charger Hard Reset or a lost VBUS brings the K2 back as the
        // same sink, k2/core/rd_comeback.hpp). The planned re-attach comes after the journal is armed, before any row.
        rdcomeback::set_run_cable(run_cable_);
        // Whether the blink pays depends on the source's own claim: in hand from this attach, it decides now; otherwise the arm asks
        // the source once the journal is on flash (claim_step).
        reattach_ask_ = r == ct::Reason::None &&
            rdintent::plan_reattach(run_cable_, run_facts_, fusb302::pin_rd(), fusb302::self_powered(), true);
        claim_asked_ = false;
        if (reattach_ask_ && source_claim_w() != 0) decide_reattach();
        arm_meta_ = meta; arm_ = 1; arm_t0_ = ctx_.now; jr_wait_ms_ = 0;
        // The stage must be clear for the run: a last run still on it goes to /jr first ("Saving last run"), else the arm starts now.
        prep_ = !charger_journal::hw::stage_clean(); prep_steps_ = 0; prep_note_until_ = 0;
        if (prep_) K2LOG("[TEST] saving last run before the arm\n");
        else charger_journal::hw::arm_start(runner_.run_id());
        runner_.hold(true);
        journal_active_ = true; journal_closed_ = false;
        set_stage(Stage::Running);
    }
    else start_failed(r, ctx_.ui->busy_reason(), in.vbus_mv);   // the runner's own preflight refused the START
}
void ChargerTestSession::leave() { cancel(); }
bool ChargerTestSession::set_units(std::span<const uint8_t> units) {
    ct::UnitList list;
    uint32_t seen = 0;
    for (const uint8_t u : units) {
        if (u >= static_cast<uint8_t>(ct::Unit::Count) || (seen & (1u << u)) || !list.add(static_cast<ct::Unit>(u))) return false;
        seen |= 1u << u;
    }
    options_.units = list;
    invalidate_confirmation();   // the preview's runnable count follows the list
    return true;
}
void ChargerTestSession::sync_legacy() {
    if (legacy_hidden() == legacy_hidden_seen_) return;
    legacy_hidden_seen_ = legacy_hidden();
    if (legacy_hidden_seen_) options_.selected &= ~kLegacyBits;
    else if (options_.selected == (ct::kDefaultAlgorithms & ~kLegacyBits)) options_.selected = ct::kDefaultAlgorithms;   // a picked set stays as picked
    invalidate_confirmation();
}
ct::Options ChargerTestSession::plan_options() const {
    ct::Options o = options_;
    if (legacy_hidden()) for (size_t n = 0; n < o.units.n; ++n) o.selected |= hidden_unit_bit(o.units.u[n]);
    return o;
}
void ChargerTestSession::set_level(ct::Level l, bool remote) {
    options_ = ct::with_level(options_, l);
    remote_level_ = remote;
    invalidate_confirmation();   // the preview's step count follows the level
}
void ChargerTestSession::enter() {
    sync_legacy();
    ctx_.cables.sync();
    entering_ = true;   // the screen still shows the previous page, which the redraw erases: no body wipe here
    if (resume_pending_) set_stage(Stage::Resume);
    else set_stage(Stage::Algorithms, kPresetFirst);
    entering_ = false;
}
void ChargerTestSession::set_stage(Stage s, int selection) {
    invalidate_confirmation();
    // Entering the identity / review pair from elsewhere starts the Ra guard's window afresh (the Waiting stage ends in
    // Review with the old, still passive samples: its Rd-on readings are never sampled).
    if (guard_stage(s) && !guard_stage(stage_) && stage_ != Stage::Waiting) { guard_.clear(); guard_sample(ctx_.now); }
    if (s != stage_) runev::emit(runev::Code::Stage, ctx_.now, static_cast<uint8_t>(s));
    if (s == Stage::Running && stage_ != Stage::Running) run_t0_ = ctx_.now;
    stage_ = s; selection_ = selection; message_.clear();
    if (view_) view_->on_stage(entering_);   // the page repaints the new stage (no page on screen: nothing to paint)
}
// A stage owns the whole body: wipe the old one (a (re)draw of the page needs no wipe: the screen is clean or being erased),
// then every element of the new stage paints once. ctx_.rows is shared with the other pages, so it starts afresh too.

ChargerTestPage::ChargerTestPage(UiContext& c, ChargerTestSession& s) : PageBase(c, Page::ChargerTest, rail::kTest), s_(s) {
    g_last.known = false;   // a new page reads the card database again
    s_.bind_view(this);
}
void ChargerTestPage::on_stage(bool entering) {
    const bool laid = laid_;   // a dense stage laid out within a pass still clearing the screen (ctx_.blank) left ink all the same
    ctx_.toast.clear();
    invalidate();
    grid_ = kit::ResultGrid{};
    if (!entering && (!ctx_.blank || laid)) clear_y_ = kit::kBelowBar;
    if (s_.stage_ == Stage::Results) build_results();
    if (s_.stage_ == Stage::Running) {   // a new run: no reading, no window, no scale yet
        step_key_ = 0; hero_ms_ = 0; hero_mv_ = -1; hero_stale_ = true;
        run_state_ = 0xFF; window_due_ = true; lad_key_ = 0; lad_base_ = -1;
    }
}
void ChargerTestPage::on_confirmation_dropped() { foot_.invalidate(); action_.invalidate(); }
void ChargerTestPage::on_cable_changed() { ctx_.ui->refresh(ctx_.now); }
void ChargerTestPage::build_grid(bool running_grid, bool note_cuts) {
    result_layout::OemNotes oem;
    if (running_grid) {
        oem.headers = false;   // the rows are the plan's steps, in the order the runner walks them
        oem.fold = false;      // a unit keeps its row when it fails or is skipped: the finished rows stay above the running one
        line_n_ = result_layout::build_compact(layout_, kRunMetrics, lines_, s_.runner_.steps(), oem, s_.runner_.sweep_view());
        return;
    }
    // The run's facts that are a result or a caution (user, 2026-12-10): the source re-split its budget mid-run, the SuperVOOC ceiling.
    // Identity facts (QC label, OEM name, OPPO SVID, SCP cap, Mi auth) stay in the record and the shell.
    oem.headers = false;   // the grid is units only: no separator rows between the sections
    oem.rebalanced = s_.runner_.evidence().rebalanced;
    oem.caps_ask_miss = s_.runner_.evidence().caps_ask_miss;
    oem.deep = &s_.runner_.evidence().deep;   // the Deep-only checks' rows (user 2026-12-15)
    oem.pdp_w = s_.card_id_.pdp_w;
    char svooc_note[svooc_ceiling::kRowChars] = {};
    const auto& ev = s_.runner_.evidence();
    const svooc_ceiling::Outcome sr{ev.svooc_word, static_cast<svooc_ceiling::End>(ev.svooc_end),
                                    ev.svooc_vmax_mv, ev.svooc_stop_ms, ev.svooc_why};
    if (ev.svooc_end != 0) {
        svooc_ceiling::format_row(sr, svooc_note);
        oem.svooc_cap = svooc_note;
    }
    // The VOOC family by its levels' watts: what the ceiling stage claimed of each (every level not tested without one)
    oem.vooc_watts = true;
    oem.vooc_claims = oem_watts::claims(oem_watts::Family::Vooc, sr);
    line_n_ = result_layout::build_compact(layout_, kGridMetrics, lines_, s_.runner_.steps(), oem, s_.runner_.sweep_view());
    // build_compact() counts a row label or word it had to shorten: the gate fails on it like on any other cut.
    if (note_cuts && layout_.cuts) K2_TRUNC_NOTE_HERE(trunc::Kind::Cut, "results grid label or word", layout_.cuts);   // k2-plain: host truncation note
#ifdef K2_TRUNC_LOG
    // Every fact row fits two grid lines (user, 2026-11-30): its Steps header shows at most two, so a third would be lost.
    for (size_t i = 0, run = 0; note_cuts && i < line_n_; ++i) {
        run = lines_[i].head() ? 1 : run + 1;
        if (run == 3 && layout_.rows[lines_[i].row()].kind == result_layout::CompactKind::Fact)
            K2_TRUNC_NOTE_HERE(trunc::Kind::Cut, "results fact row over two lines", 3);   // k2-plain: host truncation note
    }
#endif
}
void ChargerTestPage::build_results() {
    build_grid(false, true);
    compose_best();
}
// The best passing mode per protocol family as one line. Families are dropped from the end (lowest watts first) when the
// strip is full. Empty when nothing passed.
// The PD version leads the line ("PD3.0  PPS 11V 5A  Mi 55W", two spaces: the font has no middle dot); the trailing items go first
// when it is full, never the version (pd_version::headline).
__attribute__((noinline)) void ChargerTestPage::compose_best() {
    best_.clear();
    // A handover that explains a bad run takes the line (user, 2026-12-10), in kError, at the same place.
    if (const char* w = ct::handover_warning(s_.runner_.handover().outcome)) {
        best_warn_ = true;
        best_none_ = false;
        char d[32];
        best_.put(strpack::unpack(w, d));
        return;
    }
    best_warn_ = false;
    std::array<result_layout::SummaryLine, 3> best{};
    const size_t n = result_layout::summarize(s_.runner_.steps(), best);
    best_none_ = n == 0;
    std::array<std::string_view, 3> items{};
    for (size_t i = 0; i < n; ++i) items[i] = best[i].text;
    char none[16];   // headline() copies bytes: decode first
    if (best_none_) { items[0] = strpack::unpack(K2_PSV("No passing mode"), none); }
    static_assert(pd_version::kMaxLabel + 2 + 15 <= kBestChars, "the version and \"No passing mode\" fit one line");
    char line[40];
    pd_version::headline(line, sizeof line, pd_version::label(ct::run_version(s_.runner_.evidence())).view(), items.data(),
                         best_none_ ? 1 : n, size_t(kBestChars));
    best_.put(line);
}
void ChargerTestSession::message(const char* s) {
    message_.clear(); message_.put(s); invalidate_confirmation();
    if (view_) view_->on_message();
}
// The algorithm a Group row stands for (rows are 0-based: the family's own entries, nothing else).
A ChargerTestSession::algorithm_at(int row) const {
    if (row < 0) return A::Count;
    if (family_ == kFamPd) return row == 0 ? A::Pd3Fixed : row == 1 ? A::Pps : A::Count;   // rows 2/3 are the deep sweeps, no algorithm
    for (unsigned n = 0; n < unsigned(A::Count); ++n) {
        const auto a = static_cast<A>(n);
        if (!(kFamilies[family_] & ct::bit(a))) continue;
        if (!row--) return a;
    }
    return A::Count;
}
// Every protocol row (PD, Xiaomi, a legacy unit, a VOOC level row) opens its own steps under its grid line, never its family's
// (user, 2026-11-30); a fact row (family -1) its protocol's steps (result_layout::FactOf); a folded row lists through picked_line().
[[gnu::noinline]] const result_layout::CompactRow* ChargerTestSession::picked() const {
    return result_family_ >= 0 || result_row_.kind == result_layout::CompactKind::Fact ? &result_row_ : nullptr;
}
const result_layout::LinePick* ChargerTestSession::picked_line() const {
    return (result_family_ == kFamPd && result_row_.kind == result_layout::CompactKind::Pd) ||
                   result_row_.kind == result_layout::CompactKind::Collapsed ? &result_line_ : nullptr;
}
bool ChargerTestSession::shows(size_t index) const { return listed(runner_.steps(), index, picked(), result_family_, picked_line()); }
int ChargerTestSession::step_index(int row) const {
    if (stage_ == Stage::Running) return row;
    const auto steps = runner_.steps();
    for (size_t n = 0; n < steps.size(); ++n) {
        if (!shows(n)) continue;
        if (!row--) return static_cast<int>(n);
    }
    return -1;
}
// The deep sweeps' own lines in the PD family's Entries list, after the two offer rows (0 PD fixed, 1 PPS): the
// PPS sweep first when the source offers PPS APDOs, then the AVS sweep when it offers AVS APDOs. Never pinned at
// rows 2/3 - an AVS-only source reaches its AVS sweep at row 2. Returns 0 = PPS, 1 = AVS, -1 = not a sweep row.
constexpr int kSweepRowsBase = 2;
int sweep_kind_at(int row, unsigned pps_points, unsigned avs_points) {
    if (row < kSweepRowsBase) return -1;
    if (pps_points > 0) {
        if (row == kSweepRowsBase) return 0;
        if (avs_points > 0 && row == kSweepRowsBase + 1) return 1;
        return -1;
    }
    return avs_points > 0 && row == kSweepRowsBase ? 1 : -1;
}
bool sweep_row_shown(int family, int row, unsigned pps_points, unsigned avs_points) {
    return family == kFamPd && sweep_kind_at(row, pps_points, avs_points) >= 0;
}

unsigned ChargerTestSession::sweep_points() const {
    return ctsweep::plan_total_capped(fusb302::caps(), ctx_.cap_mv, fusb302::physical_cable().max_mv, ctsweep::Kind::Pps, options_.sweep_depth);
}
unsigned ChargerTestSession::scp_sweep_points() const { return ct::scp_sweep_points(options_.sweep_depth, ctx_.cap_mv); }
unsigned ChargerTestSession::avs_sweep_points() const {
    return ctsweep::plan_total_capped(fusb302::caps(), ctx_.cap_mv, fusb302::physical_cable().max_mv, ctsweep::Kind::Avs, options_.sweep_depth);
}

uint32_t ChargerTestSession::wait_total_ms() {
    return pd::start_vbus_wait_ms(fusb302::caps().active_cc != 0);
}

void ChargerTestSession::update_summary(const ct::Input& in) {
    if (stage_ <= Stage::Review || stage_ == Stage::Custom) {
        const auto& caps = fusb302::caps();
        const auto o = plan_options();
        summary_ = ct::Runner::preview(caps, o, in);
        // No list yet: Review counts the nominal source, the same plan as the picker's "All tests N" (ct::planned_tests); refusals stay real
        if (!caps.valid) {
            const auto n = ct::Runner::preview(ct::nominal_caps(), o, in);
            summary_.total = n.total; summary_.runnable = n.runnable; summary_.skipped = n.skipped; summary_.estimate_ms = n.estimate_ms;
        }
    }
    if (stage_ == Stage::Algorithms) update_preset_counts(in);
}

// Each preset row counts the tests that preset would make at the chosen depth (ct::planned_tests: the real list, else the nominal
// one). The previews run only when what they plan from changed: the depth and its switches, the list, the cable, the monitor cap.
void ChargerTestSession::update_preset_counts(const ct::Input& in) {
    static_assert(std::tuple_size_v<decltype(preset_n_)> == kPresets);
    const auto& caps = fusb302::caps();
    uint32_t key = mix_init();
    const uint32_t w[] = {
        uint32_t(options_.level), options_.pps_sweep, options_.avs_sweep, options_.scp_sweep,
        in.cap_mv, in.cable_mv, in.cable_ma, in.cable_observed, in.pd.xiaomi_svid,
        in.spoof_on, in.spoof_mv, in.spoof_ma, legacy_hidden(),
        caps.valid, caps.num_pdos, uint32_t(options_.units.n),
    };
    key = pg::mix_u32s(key, w, std::size(w));
    for (size_t n = 0; n < options_.units.n; ++n) key = mix_u32(key, uint32_t(options_.units.u[n]) + 1);   // a remote START's unit list narrows every preset
    for (size_t n = 0; caps.valid && n < std::min<size_t>(caps.num_pdos, caps.pdos.size()); ++n) key = mix_u32(key, caps.pdos[n].raw);
    key |= 1;   // 0 is "not computed"
    if (key == preset_key_) return;
    preset_key_ = key;
    for (int p = 0; p < kPresets; ++p) {
        ct::Options o = options_; o.selected = preset_mask(p);
        preset_n_[p] = ev8(ct::planned_tests(caps, o, in));
    }
}

// The session half of the remote view; the page adds rows and the footer's words below. Every field is a read of RAM that
// the screens already keep, except the preview, which is refreshed here the same way the page tick does.
ChargerTestSession::View ChargerTestSession::view() {
    View v;
    const uint32_t now = ctx_.now;
    update_summary(input(now));
    v.stage = static_cast<uint8_t>(stage_);
    v.cursor = static_cast<uint8_t>(selection_ < 0 ? 0 : selection_ > 255 ? 255 : selection_);
    v.confirming = confirming_ && static_cast<int32_t>(now - confirm_until_) < 0;
    v.confirm_left_ms = v.confirming ? confirm_until_ - now : 0;
    v.confirm_reattach = v.confirming && confirm_reattach_;
    v.self_supplied = self_supplied();
    v.resume_pending = resume_pending_;
    v.auto_resume = auto_resume_;
    v.gate_ready = gate_.ready(now);
    v.resume_held = resume_hold_;
    v.behind_cable = resume_refused_;
    v.resume_rd = resume_rd_;
    if (stage_ == Stage::Waiting) {
        v.wait_elapsed_ms = now - wait_t0_;
        v.wait_total_ms = wait_total_ms();
        v.wait_paused = wait_.paused();
        v.wait_retry = wait_.retried();
    }
    if (stage_ == Stage::Running) v.run_elapsed_s = (now - run_t0_) / 1000;
    v.card_no = card_no_;
    v.delta_n = static_cast<uint8_t>(delta_n_ > 255 ? 255 : delta_n_);
    v.delta_runs = delta_runs_;
    v.preview = summary_;
    if (!(stage_ <= Stage::Review || stage_ == Stage::Custom)) {   // past Review the summary is the one START took: no refusal now
        v.preview.refusal = ct::Reason::None;
        v.preview.refusal_mv = 0;
    }
    v.pps_points = sweep_points();
    v.avs_points = avs_sweep_points();
    v.armed_is_pick = ctx_.cables.armed() && ctx_.cables.armed_choice() == ctx_.cables.selected();
    v.cable_armed = ctx_.cables.armed();
    v.legacy_shown = !legacy_hidden();
    v.topology = static_cast<uint8_t>(topology_);
    v.run_guard = run_guard_;
    const pd::Revision& rev = fusb302::source_revision();
    v.rmdo_valid = rev.valid;
    v.rmdo = rev.valid ? static_cast<uint8_t>((rev.rev_major << 4) | (rev.rev_minor & 0x0F)) : uint8_t(0);
    if (view_) view_->describe(v);
    return v;
}

void ChargerTestPage::describe(ChargerTestSession::View& v) {
    v.on_screen = true;
    v.rows = static_cast<uint8_t>(std::min(row_count(), 255));
    StrBuf<32> f;
    footer_line(f);
    const std::string_view t = f.view().substr(0, sizeof(v.message) - 1);
    for (size_t i = 0; i < t.size(); ++i) v.message[i] = t[i];
    v.message[t.size()] = 0;
    v.message_len = static_cast<uint8_t>(t.size());
}

int ChargerTestPage::row_count() const {
    switch (s_.stage_) {
    case Stage::Algorithms: return settings_row(s_.runner_.run_id() != 0) + 1;
    case Stage::Custom: return family_rows() + 1;   // the families, then "Done"
    case Stage::Group: {
        if (s_.family_ != kFamPd) return static_cast<int>(selected(kFamilies[s_.family_])) + (s_.family_ == kFamHuawei ? 1 : 0);
        const unsigned pps_pts = s_.sweep_points(), avs_pts = s_.avs_sweep_points();
        return 2 + (pps_pts ? 1 : 0) + (avs_pts ? 1 : 0);
    }
    case Stage::Cable: return ctx_.cables.count();
    case Stage::Review: return g_last.no ? 2 : 1;   // START, then "Last result" when a card has charger test results
    case Stage::Running: return static_cast<int>(s_.runner_.steps().size());
    case Stage::Results: return delta_row() + (s_.delta_n_ ? 1 : 0);
    case Stage::Changes: return static_cast<int>(s_.delta_n_);
    case Stage::Steps: return static_cast<int>(counts(s_.runner_, s_.picked(), s_.result_family_, s_.picked_line()).total);
    case Stage::Detail: return 0;
    case Stage::Resume: return 3;
    case Stage::Identity: case Stage::Ask: return 0;   // retired, never entered
    case Stage::Refuse: return 2;   // Start anyway, Start, skip spoof
    case Stage::Waiting: return 1;
    case Stage::ListWarn: return 2;   // Start anyway, Cancel
    }
    return 0;
}
ListState ChargerTestPage::list_state() const {
    if (s_.stage_ == Stage::Results) return {row_count(), grid_.visible(), grid_.first()};   // the grid scrolls by pixel height, not by row slots
    return {row_count(), ctx_.rows.visible(), ctx_.rows.state().offset};
}

ChargerTestSession::Proposal ChargerTestSession::proposal(ct::Input in) const {
    const auto& caps = fusb302::caps();
    Proposal out{options_.selected, in.session, in.cap_mv, uint32_t(in.cable_mv), uint32_t(in.cable_ma),
                 uint32_t(in.cable_observed), uint32_t(in.inline_load), uint32_t(in.fake),
                 uint32_t(in.busy), uint32_t(pd::is_vsafe5(in.vbus_mv)),
                 uint32_t(in.pd_traffic), emk_spoof::generation(), uint32_t(emk_spoof::active()),
                 uint32_t(caps.valid), uint32_t(caps.num_pdos), uint32_t(caps.active_cc),
                 uint32_t(caps.spec_rev), uint32_t(caps.epr), uint32_t(caps.epr_partial),
                 uint32_t(in.reported.valid), uint32_t(in.reported.rev_major), uint32_t(in.reported.rev_minor),
                 uint32_t(in.reported.ver_major), uint32_t(in.reported.ver_minor)};
    out[23] = 0;
    for (size_t n = 0; n < caps.pdos.size(); ++n) out[24 + n] = caps.pdos[n].raw;
    return out;
}

// ====================================================================================================================
// The view (docs/ui/UI_DESIGN.md "Charger test"): the shared kit, one painter per stage.
// ====================================================================================================================
namespace {
// ---- copy that is not a preset (every 12 px note fits the kit's 190 px note box; the assert below pins it)
// (a note stays only for a blocked reason, a needed action or a data value: no explainers on Custom..., Last results, a family)
constexpr const char *kNoteXiaomi = K2_P("Runs in PD. Nothing to toggle"),
                     *kNotePdFixed = K2_P("Fixed offers: SPR + EPR"), *kNotePps = K2_P("PPS + SPR/EPR AVS offers"),
                     *kNoteClassB = K2_P("20 V. Class A shows a skip"), *kNoteUfcs = K2_P("UART 5/9/12V. Needs UFCS"),
                     *kNoteVivo = K2_P("UART 5/9/11V, unproven"), *kNoteHs = K2_P("Handshake at 5V only"),
                     *kNoteSweep = K2_P("Every 100mV at 1A. Opt-in"),
                     *kNoteSweep200 = K2_P("Every 200mV at 1A. Opt-in"), *kNoteSweepPhone = K2_P("100mV, 20mV in phone zones"), *kNoteSweep20 = K2_P("Every 20mV at 1A. Opt-in"),
                     *kNoteScp = K2_P("Every 100mV, no load"), *kNoteScp200 = K2_P("Every 200mV, no load"), *kNoteScp20 = K2_P("Every 20mV, no load");
constexpr const char *kNotes[] = {kNoteXiaomi, kNotePdFixed, kNotePps, kNoteClassB,
                                  kNoteUfcs, kNoteVivo, kNoteHs, kNoteSweep,
                                  kNoteSweep200, kNoteSweepPhone, kNoteSweep20, kNoteScp, kNoteScp200, kNoteScp20};
// The SCP sweep line's note: its step at the depth (no phone windows: Phone steps 100 mV).
const char *scp_sweep_note(ctsweep::Depth d) {
    return d == ctsweep::Depth::Step200 ? kNoteScp200 : d == ctsweep::Depth::Step20 ? kNoteScp20 : kNoteScp;
}
// The Huawei family's Entries list ends with the SCP deep sweep's own line (an Options flag, no algorithm bit).
bool scp_sweep_row(int family, int row) { return family == kFamHuawei && row == int(selected(kFamilies[kFamHuawei])); }
// A deep sweep line's note names the step; the AVS sweep steps 100 mV (its Request quantum) at Phone and 20 mV.
const char *sweep_note(ctsweep::Depth d, bool avs) {
    if (d == ctsweep::Depth::Step200) return kNoteSweep200;
    if (avs || d == ctsweep::Depth::Step100) return kNoteSweep;
    return d == ctsweep::Depth::Phone ? kNoteSweepPhone : kNoteSweep20;
}
// The words the Review value and the Running family label append: "Medium 200 mV" in 18 value cells, "USB PD 200 mV" in 16 label cells.
constexpr const char *kDepthWords[ctsweep::kDepthCount] = {ctsweep::depth_name(ctsweep::Depth::Step100), ctsweep::depth_name(ctsweep::Depth::Step200),
                                                           ctsweep::depth_name(ctsweep::Depth::Phone), ctsweep::depth_name(ctsweep::Depth::Step20)};
static_assert(all_fit_p(kDepthWords, kSmallAdvPx, 6 * kSmallAdvPx), "a depth word is wider than its tail");
static_assert(all_fit_p(kLevelItems, kSmallAdvPx, 11 * kSmallAdvPx), "a Level word and a depth word are wider than the Review value");
static_assert(all_fit_p(kDepthWords, kLabelAdv, 9 * kLabelAdv), "a depth word after the family label is wider than its cells");
static_assert(all_fit_p(kNotes, kLabelAdv, kit::kNoteMaxPx), "a note is wider than the row note");

// The Group page's mask for row `row` of family `fam` (the PD family has two algorithm rows - fixed offers, the PPS /
// AVS offers - and, when the source offers PPS / AVS APDOs, two more: the deep sweeps, which are Options flags, not
// algorithm bits, so their mask is 0 and they are toggled by their own rows).
uint32_t group_mask(int fam, int row, A a) {
    if (fam == kFamPd) return row == 0 ? ct::kPdFixedAlgorithms : row == 1 ? ct::kPpsAlgorithms : 0;
    return ct::bit(a);
}
const char *group_note(int fam, int row, A a) {
    if (fam == kFamPd) return row == 0 ? kNotePdFixed : kNotePps;
    switch (a) {
    case A::Qc2ClassB: case A::Qc3ClassB: return kNoteClassB;
    case A::Ufcs: return kNoteUfcs;
    case A::Vivo: return kNoteVivo;
    case A::Vooc: case A::SuperVooc: case A::SuperVooc65: return kNoteHs;
    default: return nullptr;
    }
}
// A Custom family row's box: 0 off, 1 part, 2 on. Xiaomi / Redmi follows the PD mask (its rows run in PD).
uint8_t family_state(uint32_t sel, int f) {
    const uint32_t m = kFamilies[f == kFamXiaomi ? kFamPd : f];
    const uint32_t on = sel & m;
    return on == 0 ? 0 : on == m ? 2 : 1;
}
kit::Verdict vmap(ct::Verdict v) {
    switch (v) {
    case ct::Verdict::Running: return kit::Verdict::Running;
    case ct::Verdict::Pass: return kit::Verdict::Pass;
    case ct::Verdict::Fail: return kit::Verdict::Fail;
    case ct::Verdict::Skip: return kit::Verdict::Skip;
    default: return kit::Verdict::Pending;
    }
}
// A step held a plateau below its target: amber (Partial), the same tone its chip wears (result_layout::tone). A caution (a voltage fold) is
// amber too: vmap(Step) below.
bool is_capped(const ct::Step& s) { return s.verdict == ct::Verdict::Fail && s.reason == ct::Reason::Capped; }
// A Light run's listing is never a skip mark: a PD offer the source advertises wears the pass look, any other listing (LightLevel,
// UFCS, SCP) is Noted: the same tones its chip wears. A kind the charger never offered is None: dim, no strike.
kit::Verdict vmap(const ct::Step& s, const ctsweep::View& view) {
    if (result_layout::never_offered(s)) return kit::Verdict::None;
    return is_capped(s) || result_layout::caution(s, view) ? kit::Verdict::Partial : result_layout::advertised(s) ? kit::Verdict::Pass :
           result_layout::noted(s) ? kit::Verdict::Noted : vmap(s.verdict);
}
// A CC line's reading as the Waiting page words it (the Rp ladder of a source's pull-up; "open" = no pull-up or above it).
std::string_view cc_word(int mv) {
    using namespace std::string_view_literals;
    if (mv < 0) return "n/a"sv;
    if (mv < 200) return "open"sv;
    if (mv < 660) return K2_PSV("Rp USB");
    if (mv < 1230) return K2_PSV("Rp 1.5A");
    if (mv < 2200) return K2_PSV("Rp 3A");
    return "open"sv;
}
using waitplus::cc_open;   // the same ladder cut as cc_word's "open" (and the footer's choice)
// One line of the Running grid's step counters: the unit of step `at`, and which of its steps this is.
void unit_progress(const ct::Runner &runner, size_t at, unsigned &i, unsigned &n, const char *&unit) {
    const auto &steps = runner.steps();
    const auto u = ct::unit_of(steps[at]);
    unit = ct::name(u);
    i = n = 0;
    for (size_t k = 0; k < steps.size(); ++k) {
        if (ct::unit_of(steps[k]) != u) continue;
        ++n;
        if (k <= at) ++i;
    }
}
}  // namespace

kit::OppRailSpec ChargerTestPage::opp_rail() const {
    const Stage st = s_.stage_;
    if (st == Stage::Algorithms || st == Stage::Custom || st == Stage::Group)
        return {rail::kTest, 3, 0, kit::OppTelemetry::Vaw};
    if (st == Stage::Cable)
        return {rail::kTest, 3, 1, kit::OppTelemetry::Vaw};
    if (st == Stage::Review || st == Stage::Refuse || st == Stage::ListWarn)
        return {rail::kTest, 3, 2, kit::OppTelemetry::Vaw};
    if (st == Stage::Running)
        return {rail::kTest, 0, 0, kit::OppTelemetry::AmpCcDp};
    if (st == Stage::Waiting)
        return {rail::kWait, 0, 0, kit::OppTelemetry::WattCcDp};
    if (st == Stage::Results)
        return {rail::kResult, 0, 0, kit::OppTelemetry::Vaw};
    if (st == Stage::Steps)   // the strip's and the footer's name for the list
        return {rail::kSteps, 0, 0, kit::OppTelemetry::Vaw};
    return {rail::kTest, 0, 0, kit::OppTelemetry::Vaw};
}

void ChargerTestPage::bar() {
    bar_valid_ = true;
    bar_key_ = static_cast<uint8_t>(static_cast<unsigned>(s_.stage_) + 1u);
}

// The footer's signature (tone + text; never 0): the same value whoever painted it, so a repaint finds its words already there.
static uint32_t footer_sig(FooterTone tone, std::string_view text) {
    return mix_u32(pg::mix_str(text), static_cast<uint32_t>(tone)) | 1u;
}
bool ChargerTestPage::foot(FooterTone tone, std::string_view text) {
    const bool show = !text.empty() && s_.stage_ != Stage::Running && s_.stage_ != Stage::Algorithms;
    const uint32_t sig = show ? footer_sig(tone, text) : 1u;
    if (!show && sig == foot_sig_) return true;
    if (show && sig == foot_sig_) return true;
    foot_sig_ = sig;
    if (show) {
        ctx_.toast.show(tone, text, ctx_.now);
        if (ctx_.toast.erase_pending) {
            const int16_t band_y = erase_toast(ctx_.content);
            ctx_.toast.erase_pending = false;
            grid_.invalidate_from(band_y);
            action_.invalidate();
            ctx_.rows.invalidate();
        }
    }
    return true;
}

// The footer of the stage (no key names: the strip says what the keys do). Returns its tone; a message takes it on every stage.
static void put_of(StrBufBase &f, unsigned a, unsigned b, const char *tail) {
    f.put_u32(a).put(" of ").put_u32(b).put(tail);
}

[[gnu::noinline]] FooterTone ChargerTestPage::footer_line(StrBuf<32> &f) {
    if (!s_.message_.view().empty()) {
        f.put(s_.message_.view().substr(0, kToastCells));
        return FooterTone::Caution;
    }
    const char *msg = nullptr;
    FooterTone tone = FooterTone::Info;
    switch (s_.stage_) {
    case Stage::Algorithms: {
        const int pr = preset_row_of(s_.options_.selected);
        f.put(K2_P("Picked: ")).put(pr ? kPresetNames[pr - 1] : K2_P("custom set"));
        return tone;
    }
    case Stage::Review: {
        const auto in = input(ctx_.now);
        if (s_.summary_.refusal != ct::Reason::None) {
            review_refusal(s_.summary_.refusal, ctx_.ui->busy_reason(),
                           s_.summary_.refusal_mv ? int(s_.summary_.refusal_mv) : in.vbus_mv, f);
            return FooterTone::Caution;
        }
        if (!s_.summary_.runnable) { msg = K2_P("Nothing to run. All skip"); tone = FooterTone::Caution; }
        else if (s_.confirming_) { msg = s_.confirm_reattach_ ? kReattachConfirm : K2_P("Press again to start"); tone = FooterTone::Caution; }
        else if (in.cable_mv == 20000 && s_.summary_.max_mv == 21000) msg = K2_P("PPS 21V on a 20V cable");
        else if (self_supplied()) msg = K2_P("Self-powered. VBUS stays up");
        break;
    }
    case Stage::Refuse: msg = K2_P("Direct plug is the sure way"); tone = FooterTone::Caution; break;
    case Stage::Waiting: {
        const int cc1 = ctx_.analog ? ctx_.analog->cc1_mv : -1, cc2 = ctx_.analog ? ctx_.analog->cc2_mv : -1;
        const fusb302::LineTrial lt = fusb302::line_trial();
        const auto line = waitplus::footer(s_.wait_.state() == pd::VbusWait::State::Ready, cc1, cc2, ctx_.vbus_fast_mv,
                                           static_cast<uint32_t>(std::max<int32_t>(0, static_cast<int32_t>(ctx_.now - s_.wait_t0_))),
                                           lt.live ? lt.line : uint8_t(0), lt.moves);
        f.put(line.text);
        return line.tone == waitplus::Tone::Ok ? FooterTone::Ok : line.tone == waitplus::Tone::Caution ? FooterTone::Caution : FooterTone::Info;
    }
    case Stage::Running: {
        const auto &steps = s_.runner_.steps();
        if (s_.runner_.state() == ct::State::Unsafe) { msg = K2_P("Unplug. Verify 5V measured"); tone = FooterTone::Error; }
        else if (s_.runner_.reason() != ct::Reason::None) { msg = ct::refusal_words(s_.runner_.reason()); tone = FooterTone::Caution; }
        else if (steps.empty()) msg = K2_P("Starting");
        else if (s_.prep_) msg = K2_P("Saving last run");
        else if (s_.prep_note_until_ && static_cast<int32_t>(ctx_.now - s_.prep_note_until_) < 0) { msg = K2_P("Last run not saved"); tone = FooterTone::Caution; }
        else if (s_.fc_words_ && fctrig::paint_critical()) msg = s_.fc_words_;
        if (msg) break;
        unsigned i, n;
        const char *unit;
        unit_progress(s_.runner_, std::min(s_.runner_.index(), steps.size() - 1), i, n, unit);
        f.put(unit).put(K2_P(": step "));
        put_of(f, i, n, "");
        return tone;
    }
    case Stage::Results:
    case Stage::Steps:   // the storage state only (no cursor summaries: the counts are the page's)
        if (s_.card_off_) { f.put(K2_P("Card not saved. Storage off")); return FooterTone::Caution; }
        if (report_card::hw::full()) { f.put(K2_P("Card waits. Storage full")); return FooterTone::Error; }
        return tone;
    case Stage::Changes: f.put_u32(s_.delta_n_).put(K2_P(" changed, was run ")).put_u32(s_.delta_runs_); return tone;
    case Stage::Resume: {
        const auto w = resume_words(ctx_.now);
        f.put(resumetext::footer(w));
        return w.held ? FooterTone::Caution : FooterTone::Info;
    }
    default: break;
    }
    if (msg) f.put(msg);
    return tone;
}

void ChargerTestPage::row_fn(void *p, int index, bool focused, kit::RowSpec &out) {
    static_cast<ChargerTestPage *>(p)->list_row(index, focused, out);
}

// Row `index` of the stage's list. The text lives in the page's shared buffers (consumed at once by the kit's paint).
void ChargerTestPage::list_row(int index, bool focused, kit::RowSpec &out) {
    using namespace std::string_view_literals;
    out = {};
    row_text_.clear();
    row_tail_.clear();
    row_note_.clear();
    const char *note = nullptr;
    switch (s_.stage_) {
    case Stage::Algorithms:
        if (index < kCustomRow) {
            const int p = index - kPresetFirst;
            out.marker = kit::Marker::Radio;
            out.state = p + 1 == preset_row_of(s_.options_.selected);
            strpack::assign_sv(out.text, kPresetNames[p]);
            row_tail_.put_u32(s_.preset_n_[p]);
            note = kPresetNotes[p];
        } else if (index == kCustomRow) {
            const bool custom = preset_row_of(s_.options_.selected) == 0;
            out.marker = kit::Marker::Radio;
            out.state = custom;
            out.text = K2_PSV("Custom...");
            out.text_color = custom ? kFocus : kText;
            out.chevron = true;
        } else if (index == settings_row(s_.runner_.run_id() != 0)) {
            out.text = K2_PSV("Settings");
            out.chevron = true;
        } else {
            out.text = K2_PSV("Last results");
            out.chevron = true;
        }
        break;
    case Stage::Custom: {
        if (index >= family_rows()) {
            out.text = "Done"sv;
            out.text_color = kFocus;
            break;
        }
        const int fam = index + fam_skip();
        out.marker = kit::Marker::Box3;
        out.state = family_state(s_.options_.selected, fam);
        strpack::assign_sv(out.text, kFamilyNames[fam]);
        if (fam == kFamXiaomi) {
            out.text_color = kDim;
            out.tail = "PD"sv;
            note = kNoteXiaomi;
        } else {
            row_tail_.put_u32(entries(s_.options_.selected & kFamilies[fam])).put_char('/').put_u32(entries(kFamilies[fam]));
        }
        break;
    }
    case Stage::Group: {
        const A a = algorithm_at(index);
        const uint32_t m = group_mask(s_.family_, index, a);
        out.marker = kit::Marker::Check;
        if (sweep_row_shown(s_.family_, index, s_.sweep_points(), s_.avs_sweep_points())) {   // a deep sweep's own line, with its point count
            const bool avs = sweep_kind_at(index, s_.sweep_points(), s_.avs_sweep_points()) == 1;
            out.state = avs ? s_.options_.avs_sweep : s_.options_.pps_sweep;
            out.text = avs ? K2_PSV("AVS sweep") : K2_PSV("PPS sweep");
            row_tail_.put_u32(avs ? s_.avs_sweep_points() : s_.sweep_points()).put(" pts");
            note = sweep_note(s_.options_.sweep_depth, avs);
            break;
        }
        if (scp_sweep_row(s_.family_, index)) {
            out.state = s_.options_.scp_sweep;
            out.text = K2_PSV("SCP sweep");
            row_tail_.put_u32(s_.scp_sweep_points()).put(" pts");
            note = scp_sweep_note(s_.options_.sweep_depth);
            break;
        }
        out.state = (s_.options_.selected & m) == m;
        if (s_.family_ == kFamPd) out.text = index == 0 ? K2_PSV("PD fixed") : "PPS"sv;
        else strpack::assign_sv(out.text, ct::name(a));
        note = group_note(s_.family_, index, a);
        break;
    }
    case Stage::Cable:
        row_ = ctx_.cables.row(index, CableIdentityList::View::CableStep);
        CableIdentityList::fill_spec(row_, out);
        if (focused) out.note = row_.note;
        break;
    case Stage::Refuse:
        out.text = index == 0 ? K2_PSV("Start anyway") : K2_PSV("Start, skip spoof");
        if (index == 0) out.text_color = kCaution;
        break;
    case Stage::ListWarn:
        out.text = index == 0 ? K2_PSV("Start anyway") : K2_PSV("Cancel");
        if (index == 0) out.text_color = kCaution;
        break;
    case Stage::Resume:
        if (index == 0) {
            const auto c = counts(s_.runner_);
            row_text_.put("Run ").put_u32(s_.runner_.run_id()).put(": ").put_u32(c.pass + c.fail + c.skip + c.caution).put_char('/').put_u32(c.total).put(K2_P(" done"));
        } else if (index == 1) {
            strpack::assign_sv(out.text, ct::refusal_words(s_.runner_.reason()));
            out.text_color = kCaution;
            out.data = true;
        } else {
            const auto w = resume_words(ctx_.now);
            out.text = resumetext::row(w);
            out.text_color = w.gate_ready ? kOk : kCaution;
            if (focused) out.note = resumetext::note(w);
        }
        break;
    case Stage::Changes: {
        const auto &d = s_.delta_[static_cast<size_t>(index)];
        using DL = report_card::DeltaLine;
        if (d.kind == DL::Group) {
            strpack::assign_sv(out.text, report_card::detail::group_label(d.index));
            row_tail_.put(report_card::detail::gv_label(d.was)).put(" > ").put(report_card::detail::gv_label(d.now));
            out.tail_color = d.now == report_card::GV::Pass ? kOk : kError;
        } else {
            row_text_.put(report_card::detail::alg_label(d.index));
            if (d.kind == DL::RangeMax || (d.was_dv && d.now_dv)) {
                row_text_.put(d.kind == DL::RangeMax ? " max" : K2_P(" fail"));
                pg::put_dv(row_tail_, d.was_dv);
                row_tail_.put(" > ");
                pg::put_dv(row_tail_, d.now_dv);
            } else {
                row_text_.put_char(' ');
                pg::put_dv(row_text_, d.was_dv ? d.was_dv : d.now_dv);
                row_tail_.put(d.was_dv ? K2_P("FAIL > PASS") : K2_P("PASS > FAIL"));
            }
            out.tail_color = (d.was_dv && !d.now_dv) ? kOk : kCaution;
        }
        break;
    }
    case Stage::Steps: {
        const int si = step_index(index);
        if (si < 0) { out.text = K2_PSV("No selected steps"); out.text_color = kDim; break; }
        const auto &steps = s_.runner_.steps();
        const auto &s = steps[static_cast<size_t>(si)];
        out.marker = kit::Marker::Verdict;
        const auto view = s_.runner_.sweep_view();
        out.state = static_cast<uint8_t>(vmap(s, view));
        // The step's label; a mode the Xiaomi chain unlocked reads by its watts ("Mi 55W"), its before -> after is the step's toast.
        row_text_.put(step_label::label(s, si > 0 ? &steps[static_cast<size_t>(si) - 1] : nullptr).view());
        out.data = true;
        put_measured_v(row_tail_, out.tail_color, s, 1);
        if (focused) {   // the verdict and its reason in sentence case ("Caution: overshoot +1", "Skip: no VCONN from source"); a plain pass has none
            const bool listing = result_layout::noted(s), caution = result_layout::caution(s, view), none = result_layout::never_offered(s);
            const bool plain = s.verdict == ct::Verdict::Pass && !caution && !listing && !none && !result_layout::deviates(s, view);
            if (!plain && s.verdict != ct::Verdict::Pending && s.verdict != ct::Verdict::Running) {
                put_sentence(row_note_, result_layout::verdict_word(s, view));
                const size_t at = row_note_.size();
                put_step_reason(row_note_, s, view);
                if (row_note_.size() == at && s.verdict == ct::Verdict::Skip && !listing && !none) row_note_.put(K2_P(": not run"));
            }
            out.note = row_note_.view().substr(0, kit::kNoteMaxPx / kLabelAdv);
        }
        break;
    }
    default: break;
    }
    if (focused && note) strpack::assign_sv(out.note, note);
    if (!row_text_.empty()) out.text = row_text_.view();
    if (!row_tail_.empty()) out.tail = row_tail_.view();
}

// RowList stages: bind the list on first paint after an invalidate, then apply count and selection (the window follows).
// The Steps stage of a protocol or fact row has the row's own grid lines on top (a range, level chips or a fact's words as the Results
// grid shows them, at most two lines: every fact fits two; the PD block shows the line that was opened); a folded row, and every other
// list, has no header.
void ChargerTestPage::paint_list() {
    if (!laid_) {
        int16_t y = s_.stage_ == Stage::Resume ? runlay::kResumeRowsY : s_.stage_ == Stage::Refuse ? runlay::kRefuseRowsY : s_.stage_ == Stage::ListWarn ? runlay::kListWarnRowsY : kit::kBodyY;
        hdr_n_ = 0;
        if (s_.stage_ == Stage::Steps && s_.picked() && results_row_ >= 0 &&
            static_cast<size_t>(results_row_) < line_n_) {
            size_t first = static_cast<size_t>(results_row_);
            const bool block = layout_.rows[lines_[first].row()].kind == result_layout::CompactKind::Pd;   // the PD block: the opened line alone
            while (!block && first > 0 && !lines_[first].head()) --first;
            hdr_first_ = static_cast<uint8_t>(first);
            while (hdr_n_ < (block ? 1 : 2) && first + hdr_n_ < line_n_ && lines_[first + hdr_n_].row() == lines_[first].row()) {   // a row's lines
                kit::ResultRowSpec spec;
                grid_row(hdr_n_, spec);
                y = static_cast<int16_t>(y + kit::result_row_h(spec));
                ++hdr_n_;
            }
            grid_.init(ctx_.content, kit::kBodyY, y, &ChargerTestPage::result_row_fn, this);
        }
        ctx_.rows.init(ctx_.content, y, &ChargerTestPage::row_fn, this);
        ctx_.rows.restart();
        ctx_.rows.invalidate();
        laid_ = true;
    }
    if (hdr_n_) {
        grid_.set_count(hdr_n_);
        if (draw_grid_slice(grid_, ctx_.budget)) return;
    }
    ctx_.rows.set_count(row_count());
    ctx_.rows.select(s_.selection_);
    ctx_.rows.draw(ctx_.now, ctx_.budget);
}

// The "Cable connected" warning: the alert band, two lines saying why, then the two choices.
void ChargerTestPage::paint_warning() {
    if (!laid_) {
        const Surface &c = ctx_.content;
        if (ctx_.budget && !ctx_.budget->admit(static_cast<int>(c.w) * 44 + 1200, true)) return;
        if (s_.stage_ == Stage::ListWarn) {   // what the charger lists now against the card's last run: power, then the first changed PDO
            static_assert(report_card::kWarnChars * kSmallAdvPx + 6 <= 208, "a warning line is wider than the body");
            char head[report_card::kWarnChars + 1], pair[report_card::kWarnBytes + 1];
            kit::draw_alert_band(c, kit::kBodyY, false, K2_PSV("List changed"));
            gfx_text(c, kSmall, 6, runlay::kRefuseRowsY - 46, std::string_view(head, report_card::warn_head(s_.warn_, head, sizeof head)), kText, kBg);
            gfx_text(c, kSmall, 6, runlay::kRefuseRowsY - 26, std::string_view(pair, report_card::warn_pair(s_.warn_, pair, sizeof pair)), kText, kBg);
            gfx_text(c, kSmall, 6, runlay::kRefuseRowsY - 6, K2_PSV("Other port in use?"), kDim, kBg);   // the hint: a line, not a pill
        } else {
            kit::draw_alert_band(c, kit::kBodyY, false, K2_PSV("Cable connected"));
            gfx_text(c, kSmall, 6, runlay::kRefuseRowsY - 46, K2_PSV("the spoof won't reach"), kText, kBg);
            gfx_text(c, kSmall, 6, runlay::kRefuseRowsY - 26, K2_PSV("the charger."), kText, kBg);
        }
        ctx_.rows.init(c, s_.stage_ == Stage::ListWarn ? runlay::kListWarnRowsY : runlay::kRefuseRowsY, &ChargerTestPage::row_fn, this);
        ctx_.rows.restart();
        ctx_.rows.invalidate();
        hdr_n_ = 0;
        laid_ = true;
    }
    paint_list();
}

// ====================================================================================================================
// The dense stages: Review, Waiting, Running, Results, Detail. Each lays its static part out once (laid_) and then repaints
// only what changed, every dynamic piece behind its own signature (cell_sig_) so an idle update writes nothing.
// ====================================================================================================================
namespace {
using result_layout::Tone;
constexpr std::string_view kChecks[3] = {K2_PSV("Rd presented"), K2_PSV("VBUS up"), K2_PSV("Source caps")};
static_assert(all_fit_p(kChecks, kSmallAdvPx, 190), "a Waiting checklist item is wider than its row");
constexpr std::string_view kRdOn[2] = {K2_PSV("Rd on CC1"), K2_PSV("Rd on CC2")};   // the checklist's first row once the Rd sits on a line
static_assert(all_fit_p(kRdOn, kSmallAdvPx, 190), "a Waiting checklist item is wider than its row");
// The Review table: five rows of 26 px from the body top, the key at x6 and the value from x68 (17 cells).
constexpr kit::KvLayout kKv{kit::kBodyY, kit::kRowH, 6, nullptr, nullptr, 68, 17, Align::Left};
// Review: five kKv rows from the body top (Tests, Depth, Spoof, Peak, Power), the rule under them, the START ticket (smaller since
// user 2026-12-15: the screen is not touch) and the "Last result" row under it, as PD Spec's. The other port is START's hint only.
constexpr int16_t kReviewRuleY = kit::kBodyY + 5 * kit::kRowH, kReviewCellY = kReviewRuleY + 2, kReviewCellH = 48;   // 48: the landscape squeeze keeps the hint's glyphs inside it
constexpr int16_t kReviewLastY = kReviewCellY + kReviewCellH + 4;
constexpr const char *kLastText = K2_P("Last result");
static_assert(kReviewLastY + kit::kRowH + kit::kFocusExtra <= kFooterY, "Review: the table, START and Last result fit 240 px");

[[gnu::noinline]] void put_clip_n(char *dst, size_t cap, std::string_view s) {
    const size_t n = std::min<size_t>(s.size(), cap - 1);
    std::memcpy(dst, s.data(), n);
    dst[n] = 0;
}
template <size_t N>
inline void put_clip(char (&dst)[N], std::string_view s) { put_clip_n(dst, N, s); }
// The row-relative token of `rt` that the step in flight stands for: a range or sweep step, the still-pending chip of its
// (kind, PDO slot), none when that chip is not there; any other step, the still-pending chip of its level, else the first
// still-pending chip of the row. -1 = none.
// `spec`: the step is an interlude's point (identity probe, SVOOC ceiling), whose row has long been judged: a chip of any tone matches,
// and a point with no chip of its own matches none.
int pending_chip(const result_layout::RowTokens &rt, const ct::Step &st, bool spec = false) {
    if (ct::is_fc_sweep(st)) {   // no chip of its own and no label on Running: the dot rests on the closing 5V cell, still pending
        for (int k = 0; k < rt.count; ++k) {
            const auto &t = rt.toks[static_cast<size_t>(k)];
            if (t.chip && !t.glue && !t.kind && t.mv == 5000 && (spec || t.tone == Tone::Pending)) return k;
        }
        return -1;
    }
    const uint8_t kind = result_layout::kind_of(st.algorithm);
    int first = -1;
    for (int k = 0; k < rt.count; ++k) {
        const auto &t = rt.toks[static_cast<size_t>(k)];
        if (!t.chip || t.glue || (!spec && t.tone != Tone::Pending)) continue;
        if (kind) {
            if (t.kind == kind && t.mv == st.pos) return k;
            continue;
        }
        if (t.kind) continue;
        if (t.mv && t.mv == st.mv) return k;
        if (first < 0 && !spec) first = k;
    }
    return first;
}
// The step the Running page names. The SuperVOOC ceiling stage is no step either: it keeps the family of the last finished row and carries no target. The identity
// probe is nobody's row (the last finished one can be another family's): no step, so no family label. nullptr = no step.
const ct::Step *shown_step(const ct::Runner &runner, ct::Step &scratch) {
    const auto &steps = runner.steps();
    if (steps.empty()) return nullptr;
    switch (runner.interlude()) {
    case ct::Interlude::Probe: return nullptr;
    case ct::Interlude::Ceiling:
        scratch = runner.window_step();
        scratch.mv = 0;
        return &scratch;
    case ct::Interlude::None: break;
    }
    return &steps[std::min(runner.index(), steps.size() - 1)];
}
// The step dot's row-relative token: the step the runner is on, Pending or Running, so the dot moves in the tick the index does.
int running_token(const result_layout::RowTokens &rt, const result_layout::CompactRow &row, const ct::Runner &runner) {
    const auto &steps = runner.steps();
    if (runner.interlude() != ct::Interlude::None || runner.index() >= steps.size()) return -1;   // no step is under test
    const ct::Verdict v = steps[runner.index()].verdict;
    if (v != ct::Verdict::Running && v != ct::Verdict::Pending) return -1;
    if (!result_layout::row_has(row, steps[runner.index()])) return -1;   // a Xiaomi step has a row of its own
    return pending_chip(rt, steps[runner.index()]);
}
// The row an interlude's window rests on (Runner::window_step), but the identity probe, which follows the Pd unit, rests on the
// unit's fixed levels: its last row done can be the Xiaomi chain ("auth"), which is not the PD cells.
ct::Step probe_rest(const ct::Runner &runner) {
    const auto &steps = runner.steps();
    if (runner.interlude() == ct::Interlude::Probe)
        for (size_t i = std::min(runner.index(), steps.size()); i-- > 0;)
            if (steps[i].group == ct::Group::Pd && !steps[i].hunt &&
                (steps[i].algorithm == ct::Algorithm::Pd2Fixed || steps[i].algorithm == ct::Algorithm::Pd3Fixed || steps[i].algorithm == ct::Algorithm::Epr))
                return steps[i];
    return runner.window_step();
}
// The grid line the step `index` belongs to, known as soon as the runner moves to it.
int follow_line(const result_layout::CompactGrid &l, std::span<const result_layout::CompactLine> lines, const ct::Runner &runner) {
    const auto &steps = runner.steps();
    if (steps.empty()) return 0;
    // An interlude holds the window on the level the previous point had (a reset has no chip; the probe and the ceiling stage
    // sit after a finished row): a chip of any tone, never a jump to the next unit.
    const bool spec = runner.interlude() != ct::Interlude::None;
    ct::Step pt;
    const ct::Step &now = spec ? (pt = probe_rest(runner)) : *shown_step(runner, pt);
    int head = 0;
    result_layout::RowTokens rt;
    bool built = false;
    int tk = -1;
    for (size_t i = 0; i < lines.size(); ++i) {
        const uint8_t r = lines[i].row();
        if (!result_layout::row_has(l.rows[r], now)) continue;
        if (!built) {
            result_layout::row_tokens(l, r, steps, runner.sweep_view(), rt);
            tk = pending_chip(rt, now, spec);
            built = true;
        }
        if (tk >= lines[i].first() && tk < lines[i].first() + lines[i].count()) return static_cast<int>(i);
        if (lines[i].head()) head = static_cast<int>(i);
    }
    return head;
}
// The pixels one update may still paint. Delegates to the page PaintBudget when active so every item shares one pass
// budget (and defers to the next tick when refused).
}  // namespace
struct PaintSlice {
    PaintBudget *parent = nullptr;
    int cap = 1 << 30;
    int spent = 0;
    bool admit(int px, bool force_first = true) {
        if (parent) {
            const bool ok = parent->admit(px, force_first);
            if (ok) spent += px;
            return ok;
        }
        if (px <= cap - spent || (force_first && spent == 0)) { spent += px; return true; }
        return false;
    }
};
namespace {
using Budget = PaintSlice;
// One cached text cell: `chars` cells wide, padded with blanks (left or right) so a shorter text leaves nothing behind. `sig`
// is the cell's signature (0 = not drawn); `data` marks external text (clipped and counted, not a gate failure). With a
// budget a changed cell that does not fit waits (its signature stays old, so it is still dirty on the next call): false.
[[gnu::noinline]] bool put_line(const Surface &c, const Font &f, int16_t x, int16_t y, std::string_view text, uint16_t color, unsigned chars,
                                uint32_t &sig, bool right = false, bool data = false, Budget *bg = nullptr) {
    uint32_t h = pg::mix_str(text);
    h = mix_u32(mix_u32(h, color), chars * 2u + (right ? 1u : 0u)) | 1u;
    if (h == sig) return true;
    if (bg && !bg->admit(static_cast<int>(chars) * f.adv * f.height)) return false;
    sig = h;
    kit::text_cell(c, f, x, y, chars, right ? kit::CellAlign::Right : kit::CellAlign::Left, data, text, color);
    return true;
}
// The hero reading: 2 decimals below 10 V, 1 above; an unknown reading is two dashes. `fine` is every mV ("7.253", "20.043"):
// Running's walk and sweep rows show its first 4 cells at 48 px and the rest in font 24 (kit::HeroTail).
void hero_text(StrBuf<12> &b, int32_t mv, bool fine) {
    if (mv < 0) { b.put("--"); return; }
    b.put_fixed(mv, fine ? 3 : mv < 10000 ? 2 : 1);
}
// The volt scale of a graph with no target of its own (an interlude): up to the plan's highest level, at least 6 V.
int plan_top_mv(std::span<const ct::Step> steps) {
    int top = 6000;
    for (const auto &s : steps) top = std::max<int>(top, s.mv);
    return top;
}
// What Running's window line and ladder show: a sweep's set point and its +-kErrOkMv window (none between points), judged at every
// point; a walk level's band, judged once its base is recorded; a row's band; the SuperVOOC ceiling, its family's range (nothing asked: no set); else the vSafe5V baseline
// (the identity probe, the run's start), never judged. judge: the reading may be judged against it.
using Win = RunWindow;
Win window_of(const ct::Runner &r, const ct::Step *st) {
    const ct::Interlude il = r.interlude();
    if (const ctsweep::Live live = r.sweep_live(); live.active) {
        const int t = live.set_mv, m = static_cast<int>(ctsweep::kErrOkMv);
        return {t, t ? ct::PassBand{t - m, t + m, true} : ct::PassBand{}, true, true, true};
    }
    if (const ct::WalkLive w = r.walk_live(); w.active) return {w.set_mv, r.band_now(), true, true, w.base_mv >= 0};
    if (st && il == ct::Interlude::None) return {static_cast<int>(st->mv), r.band_now(), runview::bounds_as_offsets(*st), true, false};
    if (st && il == ct::Interlude::Ceiling) {
        const ct::PassBand b = ct::pass_band(*st);
        if (!b.centred) return {0, b, false, false, false};
    }
    return {5000, {pd::kVSafe5MinMv, pd::kVSafe5MaxMv, true}, false, false, false};
}
}  // namespace

[[gnu::noinline]] bool ChargerTestPage::review_kv(int i, const char *key, std::string_view v, uint16_t color) {
    const uint32_t h = mix_u32(pg::mix_str(pg::mix_cstr(mix_init(), key), v), color) | 1u;
    if (h == cell_sig_[i]) return true;
    const Surface &c = ctx_.content;
    if (ctx_.budget && !ctx_.budget->admit(static_cast<int>(c.w) * kit::kRowH, true)) return false;
    cell_sig_[i] = h;
    const int16_t y = kit::kv_row_y(kKv, i);
    gfx_fill(c, 0, static_cast<int16_t>(y + 1), c.w, kit::kRowH - 1, kBg);
    kit::kv_row(c, kKv, y, key, v, color);
    return true;
}

uint16_t take_ct_open_card() { const uint16_t n = g_last.open; g_last.open = 0; return n; }

// "Last result": the card's title (own frame: a Card is large).
[[gnu::noinline]] static bool ct_title_of(uint16_t no, StrBuf<32> &out) {
    report_card::Card card;
    if (!report_card::hw::get(no, card)) return false;
    cards_title_text(card, out);
    return true;
}
// Read again when the card database was written or the charger's list changed; a held scratch arena asks again at the next paint.
void ChargerTestPage::sync_last() {
    const uint32_t gen = report_card::hw::generation();
    const auto id = live_card_identity();
    if (g_last.known && gen == g_last.gen && id.fp == g_last.fp) return;
    uint16_t no = 0;
    if (!report_card::hw::last_ct(id, no)) return;
    StrBuf<32> name;
    if (no != 0 && !ct_title_of(no, name)) return;
    g_last.known = true;
    g_last.gen = gen;
    g_last.fp = id.fp;
    if (no == g_last.no && name.view() == g_last.title()) return;
    g_last.no = no;
    g_last.len = static_cast<uint8_t>(std::min(name.view().size(), sizeof g_last.name));
    std::copy_n(name.view().data(), g_last.len, g_last.name);
    if (no == 0 && s_.selection_ > 0) s_.selection_ = 0;
    laid_ = false;
}
void ChargerTestPage::last_row_fn(void *, int, bool, kit::RowSpec &out) {
    out.marker = kit::Marker::Icon;
    out.icon = Icon::Report;
    out.text = kLastText;
    out.tail = g_last.title();
    out.tail_yields = true;   // a long name goes to the note, under the focused row
    out.data = true;
    constexpr int kTextPx = 11 * kSmallAdvPx;   // "Last result"
    static_assert(fits_px_p(kSmallAdvPx, kLastText, kTextPx));
    const bool fits = kit::kTextX + kTextPx + kit::kTailGap + static_cast<int>(g_last.len) * kSmallAdvPx <= kit::kTailX;
    out.note = fits ? std::string_view{} : g_last.title();
}
bool ChargerTestPage::open_last() {
    g_last.open = g_last.no;
    if (ctx_.ui->push_menu(Menu::Cards, ctx_.now)) return true;
    g_last.open = 0;
    return false;
}

void ChargerTestPage::paint_review() {
    const Surface &c = ctx_.content;
    PaintBudget *const pbg = ctx_.budget;
    sync_last();
    if (!laid_) {
        if (pbg && !pbg->admit(300, true)) return;
        gfx_fill(c, 0, kReviewRuleY, c.w, 1, kRule);
        gfx_fill(c, 0, kReviewCellY + kReviewCellH, c.w, kReviewLastY - kReviewCellY - kReviewCellH, kBg);   // the gap under START
        action_.init(c, kReviewCellY, kReviewCellH);
        if (g_last.no != 0) {
            ctx_.rows.init(c, kReviewLastY, &ChargerTestPage::last_row_fn, this);
            ctx_.rows.restart();
            ctx_.rows.invalidate();
        } else {
            gfx_fill(c, 0, kReviewLastY, c.w, static_cast<int16_t>(kFooterY - kReviewLastY), kBg);
        }
        laid_ = true;
    }
    StrBuf<48> buf;
    buf.put_u32(s_.summary_.runnable).put(K2_P(" run, ")).put_u32(s_.summary_.skipped).put(K2_P(" skip"));
    if (!review_kv(0, K2_P("Tests"), buf.view(), s_.summary_.runnable ? kText : kCaution)) return;
    buf.clear();
    buf.put(kLevelItems[level_segment(s_.options_.level)]);
    if (s_.options_.pps_sweep || s_.options_.avs_sweep) buf.put_char(' ').put(ctsweep::depth_name(s_.options_.sweep_depth));   // the sweep's step, when a sweep runs
    if (!review_kv(1, K2_P("Depth"), buf.view(), kText)) return;

    buf.clear();
    const auto sel = ctx_.cables.selected();
    if (sel.kind == ctcable::Kind::Off) buf.put("Off");   // plain: a START with Off disarms whatever is armed
    else {
        row_ = ctx_.cables.row(ctx_.cables.index_of(sel), CableIdentityList::View::CableStep);
        buf.put(row_.text.view());
        if (!row_.rating.empty()) buf.put_char(' ').put(row_.rating);
    }
    if (!review_kv(2, K2_P("Spoof"), buf.view(), kText)) return;

    // The best advertised level (what the charger offers), then who powers the K2.
    buf.clear();
    const auto &caps = fusb302::caps();
    const pd::Pdo *best = nullptr;
    if (caps.valid)
        for (size_t n = 0; n < caps.num_pdos && n < caps.pdos.size(); ++n)
            if (!best || caps.pdos[n].max_mw > best->max_mw) best = &caps.pdos[n];
    if (best) {
        pg::put_volts_trim(buf, best->max_mv);
        buf.put("V ");
        pg::put_volts_trim(buf, best->max_ma);
        buf.put_char('A');
        if (best->max_mw) buf.put_char(' ').put_u32(round::mw_to_w(best->max_mw)).put_char('W');
    } else if (s_.summary_.max_mv) {
        pg::put_volts_trim(buf, static_cast<int32_t>(s_.summary_.max_mv));
        buf.put_char('V');
    } else {
        buf.put("n/a");
    }
    if (!review_kv(3, "Peak", buf.view(), buf.view() == "n/a" ? kDim : kText)) return;
    if (!review_kv(4, K2_P("Power"), self_supplied() ? K2_PSV("From the charger") : K2_PSV("K2 on USB"), kText)) return;

    if (s_.confirming_) {
        const int32_t left = std::max<int32_t>(0, static_cast<int32_t>(s_.confirm_until_ - ctx_.now));
        const int permille = std::clamp<int>(left * 1000 / static_cast<int32_t>(Ui::kConfirmWindowMs), 0, 1000);
        buf.clear();
        buf.put(K2_P("closes in ")).put_u32(static_cast<uint32_t>((left + 999) / 1000)).put_char('s');
        action_.draw_armed(K2_PSV("CONFIRM"), buf.view(), permille, pbg);
    } else {
        action_.draw_idle("START",   // k2-plain: verb measured by the ticket
                          K2_PSV("other port must be empty"), pbg, s_.selection_ == 0);
    }
    if (g_last.no != 0) {
        ctx_.rows.set_count(1);
        ctx_.rows.select(s_.selection_ == 1 ? 0 : -1);
        ctx_.rows.draw(ctx_.now, pbg);
    }
}

void ChargerTestPage::paint_hero(bool full, int16_t x, int16_t y, uint8_t chars, int32_t vbus_mv, uint16_t color) {
    StrBuf<12> t;
    hero_text(t, vbus_mv, chars > 5);
    kit::draw_hero(ctx_.content, hero_, kit::HeroSpec{&kBig, x, y, chars, color, "V"}, t.view(), full);
}

void ChargerTestPage::toast_erased(int16_t band_y) {
    if (s_.stage_ != Stage::Running || !laid_) return;   // the other stages keep the band clean themselves
    grid_.invalidate_from(band_y);
    ladder_.invalidate();
    rule_from_ = std::max<int16_t>(band_y, runlay::kColRuleY);
}

void ChargerTestPage::lay_running() {
    const Surface &c = ctx_.content;
    const Surface sub{static_cast<int16_t>(c.x + runlay::kSubX), c.y, runlay::kSubW, c.h};
    prog_.init(c, 0, runlay::kBarY, c.w);
    gfx_fill(c, runlay::kColRuleX, runlay::kColRuleY, 1, static_cast<int16_t>(c.h - runlay::kColRuleY), kRule);
    gfx_fill(sub, 0, runlay::kRule2Y, sub.w, 2, kRule);
    gfx_fill(sub, 0, runlay::kRule3Y, sub.w, 2, kRule);
    grid_.init(sub, runlay::kCellsY, static_cast<int16_t>(c.h), &ChargerTestPage::result_row_fn, this);   // every row dirty again
    grid_.set_count(0);
    ladder_.bind(c, runlay::kLadderX, runlay::kLadderY, runlay::kLadderW, runlay::kLadderH, kLadderGeom);   // keeps its model
    rule_from_ = -1;
    window_paint_ = true;
    hero_color_ = 0;   // the next hero paints whole, at once, the reading it holds
    hero_sig_ = 0;
    hero_tail_.n = 0;  // on an erased body: no tail
    grid_key_ = 0;     // and the cells are rebuilt
}

void ChargerTestPage::paint_waiting(uint32_t now) {
    const Surface &c = ctx_.content;
    PaintBudget *const pbg = ctx_.budget;
    Budget bg{pbg, (1 << 30)};
    const int32_t vbus = ctx_.vbus_fast_mv;
    const auto &caps = fusb302::caps();
    if (!laid_) {
        if (!bg.admit(1600)) return;
        gfx_text(c, kLabelFont, 6, 26, "VBUS", kDim, kBg);
        gfx_fill(c, 0, 84, c.w, 2, kRule);
        static constexpr std::string_view kTags[2][2] = {{"CC1", "CC2"}, {"D+", "D-"}};   // views: no strlen per label
        for (int i = 0; i < 2; ++i) {
            const int16_t y = static_cast<int16_t>(86 + i * 26);
            gfx_text(c, kSmall, 6, static_cast<int16_t>(y + 6), kTags[i][0], kDim, kBg);
            gfx_text(c, kSmall, 118, static_cast<int16_t>(y + 6), kTags[i][1], kDim, kBg);
            gfx_fill(c, 112, y, 1, 25, kRule);
            gfx_fill(c, 0, static_cast<int16_t>(y + 25), c.w, 1, kRule);
        }
        laid_ = true;
    }
    const uint16_t color = vbus >= pd::kStartVbusMv ? kVolt : vbus > 500 ? kCaution : kFaint;
    StrBuf<12> s;
    hero_text(s, vbus, false);
    const uint32_t hsig = mix_u32(pg::mix_str(s.view()), color) | 1u;
    if (hsig != hero_sig_) {
        if (!bg.admit(color != hero_color_ ? kHeroPx : 2000)) return;
        paint_hero(color != hero_color_, 170, 34, 5, vbus, color);
        hero_color_ = color;
        hero_sig_ = hsig;
    }

    const int cc1 = ctx_.analog ? ctx_.analog->cc1_mv : -1, cc2 = ctx_.analog ? ctx_.analog->cc2_mv : -1;
    const bool dv = vbus >= pd::kStartVbusMv && ctx_.analog;
    const int vals[4] = {cc1, cc2, ctx_.analog ? ctx_.analog->dp_mv : -1, ctx_.analog ? ctx_.analog->dm_mv : -1};
    for (int i = 0; i < 4; ++i) {
        std::string_view sv;
        uint16_t ink = kText;
        s.clear();
        if (i < 2) {
            if (ctx_.plus_key && vals[i] >= 0) {
                s.put_u32(static_cast<uint32_t>(vals[i])).put("mV");
                sv = s.view();
            } else {
                sv = cc_word(vals[i]);
                if (vals[i] < 0 || cc_open(vals[i])) ink = kFaint;
            }
        } else {
            if (dv) s.put_fixed(std::max(vals[i], 0), 2).put_char('V');
            else { s.put("n/a"); ink = kFaint; }
            sv = s.view();
        }
        put_line(c, kSmall, static_cast<int16_t>((i & 1) ? 148 : 42), static_cast<int16_t>(i < 2 ? 92 : 118), sv, ink, 7, cell_sig_[i], false,   // 7 cells: "Rp 1.5A"; 6 px after the label
                 false, &bg);
    }

    // The give-up clock: a 2 px bar that drains over the wait (the whole wait of the first attempt; a retry reads empty).
    const uint32_t total = ChargerTestSession::wait_total_ms();
    const uint32_t spent = now - s_.wait_t0_;
    const uint32_t left = (s_.wait_.paused() || spent >= total) ? 0 : total - spent;
    const int px = static_cast<int>(math::mul_div_u32(left, static_cast<uint32_t>(c.w), total));
    const uint32_t bsig = mix_u32(static_cast<uint32_t>(px)) | 1u;
    if (bsig != cell_sig_[4] && bg.admit(c.w * 2)) {
        cell_sig_[4] = bsig;
        if (px > 0) gfx_fill(c, 0, 138, static_cast<int16_t>(px), 2, kDim);
        if (px < c.w) gfx_fill(c, static_cast<int16_t>(px), 138, static_cast<int16_t>(c.w - px), 2, kRule);
    }

    const bool done[3] = {true, vbus >= pd::kStartVbusMv, caps.valid};
    // The first row names the line the Rd sits on ("Rd on CC2") once one is picked; the signature carries it, so a move repaints
    // the row and an idle tick writes nothing.
    const uint8_t rd_line = fusb302::active_cc();
    for (int i = 0; i < 3; ++i) {
        const uint32_t s = (done[i] ? 2u : 1u) | (i == 0 ? uint32_t(rd_line & 3u) << 2 : 0u);
        if (s == cell_sig_[5 + i]) continue;
        if (!bg.admit(static_cast<int>(c.w) * 26)) return;
        cell_sig_[5 + i] = s;
        const int16_t y = static_cast<int16_t>(141 + i * 26);
        gfx_fill(c, 0, y, c.w, 25, kBg);
        kit::draw_verdict(c, 8, static_cast<int16_t>(y + 6), 14, 14, done[i] ? kit::Verdict::Pass : kit::Verdict::None, {}, kBg);
        gfx_text(c, kSmall, 28, static_cast<int16_t>(y + 5), i == 0 && (rd_line == 1 || rd_line == 2) ? kRdOn[rd_line - 1] : kChecks[i],
                 done[i] ? kText : kDim, kBg);
        gfx_fill(c, 0, static_cast<int16_t>(y + 25), c.w, 1, kRule);
    }
}

// The ladder's key: the run, and the step or interlude on screen (an interlude keeps one scale however its points move).
static uint32_t ladder_key(const ct::Runner &r) {
    const ct::Interlude il = r.interlude();
    const uint32_t at = il != ct::Interlude::None ? 0x40000000u | static_cast<uint32_t>(il) : static_cast<uint32_t>(r.index());
    return mix_u32(mix_u32(r.run_id(), at), (r.sweep_live().active ? 2u : 1u) | (r.walk_live().active ? 4u : 0u)) | 1u;
}

// What the ladder shows for the row in flight. The scale is chosen when the row starts (and once more when a walk's measured base
// leaves it); the bracket, the ticks and the needle follow every tick (kit::Ladder repaints only the rows that moved).
void ChargerTestPage::ladder_update(int32_t vbus, bool judged_out) {
    const ct::Runner &r = s_.runner_;
    const ctsweep::Live live = r.sweep_live();
    const ct::WalkLive w = r.walk_live();
    const Win &wn = win_;   // latched with this model
    const ct::PassBand b = wn.b;
    // A sweep point zooms on its set point like a fixed row (user, 2026-11-28: the +-100 mV bracket stays readable); each point is a
    // scale of its own, painted as the rezoom diff.
    kit::LadderModel m = ladder_.model();
    uint32_t key = ladder_key(r);
    if (live.active) key = mix_u32(key, static_cast<uint32_t>(wn.target)) | 1u;
    runview::Scale sc{m.lo_mv, m.hi_mv};
    if (key != lad_key_) {
        lad_key_ = key;
        lad_base_ = w.active ? w.base_mv : -1;
        sc = runview::sweep_scale(plan_top_mv(r.steps()));
        if (live.active && (wn.target <= 0 || b.hi < b.lo)) sc = runview::sweep_range_scale(live.lo_mv, live.hi_mv);
        else if (w.active) sc = runview::walk_scale(w.base_mv >= 0 ? w.base_mv : w.set_mv - w.n * w.step_mv, w.step_mv);
        else if (b.hi >= b.lo) sc = runview::ladder_scale(wn.target, b);
    } else if (w.active && w.base_mv >= 0 && w.base_mv != lad_base_) {   // the base the walk measured: re-anchor once if it left
        lad_base_ = w.base_mv;
        if (!runview::walk_fits(sc, w.base_mv, w.step_mv)) sc = runview::walk_scale(w.base_mv, w.step_mv);
    }
    m = {};
    m.lo_mv = sc.lo_mv;
    m.hi_mv = sc.hi_mv;
    if (w.active) {   // the walk's six levels: passed, the one asked, the ones to come
        m.band_lo = b.lo;
        m.band_hi = b.hi;
        m.dec = static_cast<uint8_t>(runview::target_decimals(w.set_mv, w.step_mv));
        m.n = ct::kStepWalkCount + 1;
        for (int k = 0; k < m.n; ++k) {
            m.mv[k] = static_cast<uint16_t>(std::max(0, w.set_mv + (k - w.n) * w.step_mv));
            m.ink[k] = k < w.n ? kOk : k == w.n ? kFocus : kFaint;
        }
    } else if (b.hi >= b.lo) {   // a sweep's set point in its zoomed window; a range with no target (VOOC) is a bracket alone
        m.band_lo = b.lo;
        m.band_hi = b.hi;
        if (live.active) m.dec = 2;   // 20 mV points and an 11.02 V top: one decimals setting for the whole row
        if (b.centred && wn.target > 0) {
            m.mv[0] = static_cast<uint16_t>(wn.target);
            m.ink[0] = kFocus;
            m.n = 1;
        }
    }
    ladder_.set(m);
    ladder_.needle(vbus, judged_out ? kError : kVolt);
}

// The step chip: the unit row's running cell ("3.3-21V" and its kind, returned for the badge; a bare level gets the unit's word:
// "QC2 9V", or the PD / EPR kind), or the stage the run is in (a handshake window, an interlude, the run's start).
uint8_t ChargerTestPage::chip_text(StrBufBase &out) {
    const ct::Runner &r = s_.runner_;
    const ct::Interlude il = r.interlude();
    if (hs_) { out.put(hs_); return 0; }
    if (s_.prep_) { out.put(K2_P("Saving last run")); return 0; }   // START waits for the last run's drain (no toast over Running)
    if (s_.prep_note_until_ && static_cast<int32_t>(ctx_.now - s_.prep_note_until_) < 0) { out.put(K2_P("Last run not saved")); return 0; }
    if (r.steps().empty()) { out.put(K2_P("Starting")); return 0; }
    if (il != ct::Interlude::None) { out.put(step_label::interlude_label(il).view()); return 0; }
    if (line_n_ == 0) return 0;
    const int line = std::clamp(unit_line_, 0, static_cast<int>(line_n_) - 1);
    const auto ln = lines_[static_cast<size_t>(line)];
    result_layout::RowTokens rt;
    result_layout::row_tokens(layout_, ln.row(), r.steps(), r.sweep_view(), rt);
    const int tk = running_token(rt, layout_.rows[ln.row()], r);
    const GridRowArgs ga{layout_, std::span<const result_layout::CompactLine>(lines_.data(), line_n_), r.steps(), r.sweep_view(),
                         true, false, tk, -1, true};   // the cell keeps its kind
    kit::ResultRowSpec rs;
    build_grid_row(ga, line, grid_buf_, rs);
    std::string_view cell;
    uint8_t kind = 0;
    for (int i = 0; i < rs.n && cell.empty(); ++i)
        if (rs.cells[i].verdict == kit::Verdict::Running) { cell = rs.cells[i].label; kind = rs.cells[i].kind; }
    if (!r.steps().empty() && r.index() < r.steps().size() && ct::is_fc_sweep(r.steps()[r.index()])) cell = {};   // the dot borrows 5V; the chip names the sweep
    if (cell.empty()) {   // the step has no chip of its own here (merged into a decided one): its name
        ct::Step pt;
        const ct::Step *st = shown_step(r, pt);
        if (!st) return 0;
        // the VOOC family asks no voltage (detection only): the unit's word alone, never "VOOC 5V"
        const bool vooc = st->algorithm == A::Vooc || st->algorithm == A::SuperVooc || st->algorithm == A::SuperVooc65;
        const auto name = vooc ? step_label::protocol(*st) : step_label::label(*st);
        std::string_view v = name.view();
        kind = static_cast<uint8_t>(kit::split_kind(v));   // "AVS 12V": the name leads with the offer's kind
        out.put(v);
        return kind;
    }
    if (kind) cell.remove_prefix(kit::kKindCells);
    else if (cell[0] >= '0' && cell[0] <= '9') {
        if (layout_.rows[ln.row()].kind == result_layout::CompactKind::Pd)   // a fixed level of the PD block, on any of its lines
            kind = static_cast<uint8_t>(tk >= 0 && rt.toks[static_cast<size_t>(tk)].mv > 20000 ? kit::OfferKind::Epr : kit::OfferKind::Pd);
        else if (!rs.label.empty() && text_cells(rs.label) + 1u + text_cells(cell) <= kChipSmallCells) out.put(rs.label).put_char(' ');
    }
    out.put(cell);
    return kind;
}

void ChargerTestPage::paint_chip(PaintSlice &bg) {
    constexpr unsigned kPad = kit::kKindCells + 1;   // the badge's cells lead the text: 4 in font 16, 5 in font 12
    StrBuf<56> buf;
    buf.put("     ");   // k2-plain: blank cells
    const uint8_t kind = chip_text(buf);
    std::string_view t = buf.view().substr(kPad);
    const bool big = text_cells(t) + (kind ? kit::kKindCells : 0) <= kChipBigCells;
    if (kind) t = buf.view().substr(big ? 1 : 0);
    const unsigned cells = text_cells(t);
    const uint32_t sig = mix_u32(pg::mix_str(t), (big ? 2u : 1u) | static_cast<uint32_t>(kind) << 2) | 1u;
    if (sig == cell_sig_[3] || !bg.admit(runlay::kRightW * runlay::kChipH + (kind ? kit::kBadgeW * kit::kBadgeH : 0))) return;
    cell_sig_[3] = sig;
    const Surface &c = ctx_.content;
    const Font &f = big ? kSmall : kLabelFont;
    constexpr int16_t r = kit::kRunFrame;
    const kit::TextRun run{static_cast<int16_t>(runlay::kRightX + (runlay::kRightW - static_cast<int>(cells) * f.adv) / 2),
                           static_cast<int16_t>(runlay::kChipY + (runlay::kChipH - f.height) / 2), &f, t, kDim};
    kit::paint_texts(c, kit::Box{static_cast<int16_t>(runlay::kRightX + r), static_cast<int16_t>(runlay::kChipY + r),
                                 static_cast<int16_t>(runlay::kRightW - 2 * r), static_cast<int16_t>(runlay::kChipH - 2 * r)}, &run, t.empty() ? 0 : 1, kBg);
    if (kind) kit::draw_kind_at(c, f, run.x, run.y, 0, kit::OfferKind(kind), false, kBg);
    kit::draw_run_mark(c, kit::CellRect{runlay::kRightX, runlay::kChipY, runlay::kRightW, runlay::kChipH}, true, kBg);
}

// A handshake window is about to open (ChargerTestSession::request_fc, before fctrig::start): the chip names it now, since the
// screen stays still until the window is over (kAnnouncePx).
void ChargerTestPage::announce(const char* words) {
    if (s_.stage_ != Stage::Running || !laid_) return;
    hs_ = words;
    PaintSlice all{};
    paint_chip(all);
}

// The window line: min ... set ... max (absolute bounds on a fixed-voltage row, offsets from the set on PPS / AVS rows, the
// bounds alone on a range with no target), the crossed bound red once judged; the error under the set (green inside, red
// outside, a dim mark before the reading is judged).
bool ChargerTestPage::paint_window(int32_t vbus, PaintSlice &bg, bool &out) {
    const Surface &c = ctx_.content;
    const Win &wn = win_;
    const int target = wn.target;
    const ct::PassBand b = wn.b;
    runview::Bounds bd;
    runview::put_bounds(bd, target, b, wn.offsets);
    const bool band = b.hi >= b.lo;
    const bool judged = band && wn.judge && runview::judged(vbus, static_cast<ct::State>(wn.state), wn.moving);
    const int side = judged ? runview::side(vbus, b) : 0;
    out = side != 0;
    const uint16_t lo_ink = side < 0 ? kError : kDim, hi_ink = side > 0 ? kError : kDim;
    uint32_t sig = mix_u32(mix_u32(pg::mix_str(bd.lo.view()), pg::mix_str(bd.set.view())), pg::mix_str(bd.hi.view()));
    sig = mix_u32(sig, static_cast<uint32_t>(lo_ink) << 16 | hi_ink) | 1u;
    if (sig != cell_sig_[5] && bg.admit(runlay::kRightW * kSmall.height)) {
        cell_sig_[5] = sig;
        constexpr int16_t x0 = runlay::kRightX, x1 = runlay::kRightEnd, g = runlay::kLeaderGap;
        const int16_t lw = static_cast<int16_t>(text_width(kLabelFont, bd.lo.view())), hw = static_cast<int16_t>(text_width(kLabelFont, bd.hi.view()));
        const int16_t sw = static_cast<int16_t>(text_width(kSmall, bd.set.view())), sx = static_cast<int16_t>(x0 + (runlay::kRightW - sw) / 2);
        kit::TextRun runs[3];
        int n = 0;
        if (!bd.lo.empty()) runs[n++] = {x0, runlay::kBoundY, &kLabelFont, bd.lo.view(), lo_ink};
        if (!bd.set.empty()) runs[n++] = {sx, runlay::kSetY, &kSmall, bd.set.view(), kText};
        if (!bd.hi.empty()) runs[n++] = {static_cast<int16_t>(x1 - hw), runlay::kBoundY, &kLabelFont, bd.hi.view(), hi_ink};
        kit::paint_texts(c, kit::Box{x0, runlay::kSetY, runlay::kRightW, kSmall.height}, runs, n, kBg);
        // the leaders: 1 px kOk at native size (a squeezed rotation keeps the row), from bound to set to bound
        const auto leader = [&](int a, int e) {
            if (e - a < 2) return;
            const Rect nr = gfx_native_rect(c, static_cast<int16_t>(a), static_cast<int16_t>(runlay::kSetY + kSmall.ascent - 4), static_cast<int16_t>(e - a), 1);
            if (nr.w > 0 && nr.h > 0) gfx_fill_panel(nr, kOk);
        };
        if (!bd.lo.empty()) {
            if (bd.set.empty()) leader(x0 + lw + g, x1 - hw - g);
            else {
                leader(x0 + lw + g, sx - g);
                leader(sx + sw + g, x1 - hw - g);
            }
        }
    }
    StrBuf<16> e;
    uint16_t ink = kFaint;
    if (band && b.centred && target > 0) {
        if (judged) {
            runview::put_err(e, vbus - target);
            ink = side ? kError : kOk;
        } else {
            e.put("\xce\x94");   // the error's mark alone: not judged yet
        }
    }
    StrBuf<24> line;   // centred in its kErrCells box: the blanks wipe a longer error
    const int cells = static_cast<int>(text_cells(e.view())), pad = runlay::kErrCells - cells;
    for (int k = 0; k < pad / 2; ++k) line.put_char(' ');
    line.put(e.view());
    for (int k = 0; k < pad - pad / 2; ++k) line.put_char(' ');
    const bool err = put_line(c, kSmall, static_cast<int16_t>(runlay::kRightX + (runlay::kRightW - runlay::kErrCells * kSmall.adv) / 2), runlay::kErrY,
                              line.view(), ink, runlay::kErrCells, cell_sig_[6], false, false, &bg);
    return err && sig == cell_sig_[5];
}

// Running (run_layout.hpp): the run strip with the progress bar as its rule; the ladder on the left; the chip, the phase and
// limit, the VBUS hero, the window line and the unit's cells on the right. Every item but the cells shares one budget in
// flight; the cells take what is left, or a whole row on a tick where nothing else painted.
void ChargerTestPage::paint_running(uint32_t now) {
    const Surface &c = ctx_.content;
    const ct::Runner &r = s_.runner_;
    const auto &steps = r.steps();
    PaintBudget *const pbg = ctx_.budget;
    const bool flight = r.quiet() && laid_;
    Budget bg{pbg, flight ? kFlightPx : (1 << 30)};
    if (!laid_) {
        if (!bg.admit(c.w * 4)) return;
        lay_running();
        laid_ = true;
    }
    if (rule_from_ >= 0 && bg.admit(c.h - rule_from_)) {
        gfx_fill(c, runlay::kColRuleX, rule_from_, 1, static_cast<int16_t>(c.h - rule_from_), kRule);
        rule_from_ = -1;
    }
    ct::Step pt;
    const ct::Step *st = shown_step(r, pt);
    const ct::Interlude il = r.interlude();
    const ctsweep::Live live = r.sweep_live();
    const ct::WalkLive walk = r.walk_live();
    const int32_t vbus = ctx_.pm_online ? ctx_.pm.vbus_mv : -1;
    // the cells follow the runner (rebuilt only when its revision, step or walk moved); the outline moves at once
    const uint32_t at_key = il != ct::Interlude::None ? 0x40000000u | static_cast<uint32_t>(il) : static_cast<uint32_t>(r.index());
    const uint32_t key = mix_u32(mix_u32(mix_u32(r.revision()), at_key), walk.active ? 2u : 1u) | 1u;
    // a new sweep point is a new level: the window and the ladder's zoom follow it at once, not on the hero's next beat (a retarget
    // inside one Requesting state left the last point's zoom up for a tick)
    if (key != step_key_ || live.set_mv != sweep_set_) {   // the model's, not the paint's: a relaid page (a screenshot) judges nothing anew
        step_key_ = key;
        sweep_set_ = live.set_mv;
        window_due_ = true;
        hero_stale_ = true;   // the next beat repaints the hero even on the same reading: the error waits for it
        level_ms_ = now;
    }
    if (key != grid_key_) {
        grid_key_ = key;
        build_grid(true);
        unit_line_ = line_n_ ? follow_line(layout_, std::span<const result_layout::CompactLine>(lines_.data(), line_n_), r) : 0;
        walk_cells_ = walk.active && il == ct::Interlude::None;
        int first = 0, n = 0;
        if (line_n_ && !steps.empty()) {   // the unit's lines: every line of the running line's row (an interlude: the row it rests on)
            const uint8_t row = lines_[static_cast<size_t>(unit_line_)].row();
            first = unit_line_;
            while (first > 0 && lines_[static_cast<size_t>(first - 1)].row() == row) --first;
            n = unit_line_ - first + 1;
            while (first + n < static_cast<int>(line_n_) && lines_[static_cast<size_t>(first + n)].row() == row) ++n;
        }
        unit_first_ = static_cast<uint8_t>(first);
        unit_n_ = static_cast<uint8_t>(n);
        grid_.set_count(walk_cells_ ? kWalkRows : n);
        grid_.show(walk_cells_ ? 0 : unit_line_ - first);
    }
    if (hs_ && !fctrig::paint_critical()) hs_ = nullptr;   // the handshake window is over: the chip names the step again
    {
        const int dot_px = grid_.sync_dots();
        if (pbg) pbg->spent += dot_px;
        else bg.spent += dot_px;
    }
    const uint8_t rs = static_cast<uint8_t>(static_cast<uint8_t>(r.state()) | (walk.active ? (walk.n + 1u) << 4 : 0u));
    if (rs != run_state_) {   // a new phase or walk level: the window line at once, the error on the hero's next beat
        run_state_ = rs;
        window_due_ = true;
        hero_stale_ = true;
        level_ms_ = now;
    }
    // 1. the chip
    paint_chip(bg);
    // 2. the run strip: done/total, the pass / fail / skip counters, the clock; the progress bar under it
    const auto work = result_layout::run_progress(steps);
    const Counts all = counts(r);
    const unsigned n[3] = {all.pass, all.fail + all.caution, all.skip_cells()};
    const uint32_t secs = (now - s_.run_t0_) / 1000;
    const runview::Strip sl = runview::strip_layout(work.done, work.total, n, c.w);
    const kit::Verdict fail_v = !all.fail && all.caution ? kit::Verdict::Partial : kit::Verdict::Fail;
    uint32_t ssig = mix_u32(mix_u32(work.done, work.total), (uint32_t(sl.tier) << 16) | uint16_t(sl.clock_x));
    for (unsigned v : n) ssig = mix_u32(ssig, v);
    ssig = mix_u32(ssig, static_cast<uint32_t>(fail_v)) | 1u;
    StrBuf<16> t;
    if (ssig != cell_sig_[0] && bg.admit(c.w * 18 + 900)) {
        cell_sig_[0] = ssig;
        cell_sig_[1] = 0;   // the clock paints again where the layout puts it
        gfx_fill(c, 0, runlay::kStripY, c.w, 18, kBg);   // the clock's box too: a tier change moves it and changes its font
        t.put_u32(work.done).put_char('/').put_u32(work.total);
        gfx_text(c, kSmall, runlay::kMargin, runlay::kStripY, t.view(), kText, kBg);
        static constexpr kit::Verdict kGlyph[3] = {kit::Verdict::Pass, kit::Verdict::Fail, kit::Verdict::Skip};
        const uint16_t inks[3] = {kOk, fail_v == kit::Verdict::Partial ? kCaution : kError, kDim};
        for (int i = 0; i < 3; ++i) {
            kit::draw_verdict(c, sl.glyph_x[i], runlay::kStripY + 2, 12, 12, i == 1 ? fail_v : kGlyph[i], {}, kBg);
            t.clear();
            t.put_u32(n[i]);
            const Font &f = sl.tier ? kLabelFont : kSmall;
            gfx_text(c, f, sl.num_x[i], static_cast<int16_t>(runlay::kStripY + (sl.tier ? 3 : 0)), t.view(), n[i] ? inks[i] : kDim, kBg);
        }
    }
    t.clear();
    runview::put_clock(t, secs);
    if (ssig == cell_sig_[0])   // never at a layout the strip has not laid (and erased) yet
        put_line(c, sl.tier >= 2 ? kLabelFont : kSmall, sl.clock_x, static_cast<int16_t>(runlay::kStripY + (sl.tier >= 2 ? 3 : 0)), t.view(), kDim,
                 runview::kClockCells, cell_sig_[1], true, false, &bg);
    if (bg.admit(prog_.cost(static_cast<int>(work.done), static_cast<int>(work.total)))) prog_.set(static_cast<int>(work.done), static_cast<int>(work.total));
    // 3. the phase line: what the run is doing (a PD retry names its try) left, the limit the charger announced right
    {
        t.clear();
        uint16_t pc = kDim;
        if (st && il == ct::Interlude::None && st->group == ct::Group::Pd && st->tries > 1 && r.state() == ct::State::Requesting) {
            t.put(K2_P("Retry ")).put_u32(st->tries - 1u);
            pc = kCaution;
        } else {
            runview::put_phase(t, r.state(), il, live.active, walk, runview::sweep_pct(live.lo_mv, live.hi_mv, live.set_mv));
        }
        put_line(c, kLabelFont, runlay::kRightX, runlay::kPhaseY, t.view(), pc, runlay::kPhaseCells, cell_sig_[4], false, false, &bg);
        t.clear();
        const bool limited = st && il == ct::Interlude::None;
        const runview::Limit lim = limited ? runview::limit_of(*st) : runview::Limit{};
        if (limited) runview::put_limit(t, lim);
        const uint16_t lc = lim.kind == runview::LimitKind::Amps ? kAmp : lim.kind == runview::LimitKind::Watts ? kWatt : kDim;
        put_line(c, kLabelFont, static_cast<int16_t>(runlay::kRightEnd - runlay::kLimitCells * kLabelFont.adv), runlay::kPhaseY, t.view(), lc,
                 runlay::kLimitCells, cell_sig_[2], true, false, &bg);
    }
    // 4. VBUS (2 Hz in flight): a walk or sweep row to the mV, its tail in font 24 behind the 48 px cells. A new reading is taken on
    // the clock alone (never because the stage was relaid); otherwise the hero paints the reading it holds.
    const bool quiet = r.quiet();
    {
        const bool fine = live.active || walk.active;
        StrBuf<12> ht, held;
        hero_text(ht, vbus, fine);
        hero_text(held, hero_mv_, hero_fine_);   // as it was taken: a walk or sweep starting changes the digits on the next beat
        const bool due = hero_ms_ == 0 || (now != hero_ms_ && (!quiet || now - hero_ms_ >= kHeroMs));
        const bool take = due && (ht.view() != held.view() || fine != hero_fine_ || (hero_stale_ && now != level_ms_));
        const std::string_view shown = take ? ht.view() : held.view();
        const int tail = static_cast<int>(shown.size()) > runlay::kHeroChars ? static_cast<int>(shown.size()) - runlay::kHeroChars + 1 : 0;
        const bool shape = tail != hero_tail_.n;
        const uint32_t hsig = pg::mix_str(shown) | 1u;
        if ((take || hsig != hero_sig_) && bg.admit(hero_color_ != kVolt || shape ? kHeroPx + kHeroTailPx : 2000 + (tail ? kHeroTailPx : 0))) {
            if (take) {
                hero_ms_ = now;
                hero_mv_ = vbus;
                hero_fine_ = fine;
                hero_stale_ = now == level_ms_;   // a reading taken in the tick the Request went out is the old level's
                window_due_ = true;
            }
            hero_sig_ = hsig;
            kit::draw_hero(c, hero_, hero_tail_, kit::HeroSpec{&kBig, runlay::kHeroRight, runlay::kHeroY, runlay::kHeroChars, kVolt, "V"},
                           shown, hero_color_ != kVolt);
            hero_color_ = kVolt;
        }
    }
    // 5. the window line and the ladder's model, latched on the hero's beat (a new step, phase or level at once): the error, the
    // crossed bound and the needle all read the value the hero shows, so the screen never disagrees with itself. A relaid stage
    // paints the latch again.
    const bool latch = window_due_ || !quiet || now - window_ms_ >= kHeroMs;
    if (latch) {
        window_ms_ = now;
        window_due_ = false;
        win_ = window_of(r, st);
        win_.state = static_cast<uint8_t>(r.state());
    }
    if (latch || window_paint_) {
        const int32_t shown = hero_stale_ ? -1 : hero_mv_;   // a reading from before this step or level judges nothing
        bool out = false;   // judged outside the window: the needle turns red with the crossed bound
        window_paint_ = !paint_window(shown, bg, out);   // a line the budget refused paints on the next tick
        if (latch) ladder_update(hero_mv_, out);
    }
    // 6. the ladder's dirty rows and labels with what the budget leaves
    {
        const int room = pbg ? pbg->left() : 1 << 30;   // no budget (a capture, a host frame): the whole box, nobody would come back for it
        if (room > 0) {
            const int px = ladder_.paint(room);
            if (pbg) pbg->spent += px;
            bg.spent += px;
        }
        if (pbg && ladder_.pending()) pbg->defer();
    }
    // 7. the cells: their share of what is left (a whole row when the tick is fresh)
    if (pbg) {
        draw_grid_slice(grid_, pbg);
    } else {
        const int room = flight ? (bg.spent == 0 ? kFlightRowPx : bg.cap - bg.spent) : (1 << 30);
        bg.spent += grid_.draw_some(room, -1, flight && bg.spent != 0);
    }
}

// Running's cells: the unit's lines (index from its first), without the label column or the current brackets (the limit line
// names the current); a walk's six levels in two rows of three. Every row is a volt-only ResultGrid row.
void ChargerTestPage::unit_row(int index, kit::ResultRowSpec &out) {
    out = {};
    out.label_w = kit::kResultLabelMinW;
    const ct::Runner &r = s_.runner_;
    if (walk_cells_) {
        static constexpr const char *kLevels[ct::kStepWalkCount + 1] = {"+0", "+1", "+2", "+3", "+4", "+5"};
        const ct::WalkLive w = r.walk_live();
        out.n = kWalkPerRow;
        for (int k = 0; k < kWalkPerRow; ++k) {
            const int lv = index * kWalkPerRow + k;
            const kit::Verdict v = !w.active ? kit::Verdict::Pending : lv < w.n ? kit::Verdict::Pass : lv == w.n ? kit::Verdict::Running : kit::Verdict::Pending;
            out.cells[k] = {v, kLevels[lv], {}};
        }
        return;
    }
    if (index < 0 || index >= unit_n_ || line_n_ == 0) return;
    const int line = std::min(unit_first_ + index, static_cast<int>(line_n_) - 1);
    const auto ln = lines_[static_cast<size_t>(line)];
    result_layout::RowTokens rt;
    result_layout::row_tokens(layout_, ln.row(), r.steps(), r.sweep_view(), rt);
    const GridRowArgs ga{layout_,
                         std::span<const result_layout::CompactLine>(lines_.data(), line_n_),
                         r.steps(),
                         r.sweep_view(),
                         false,   // no label: the chip names the unit
                         false,   // no focus
                         running_token(rt, layout_.rows[ln.row()], r),
                         -1,
                         true};   // no label strip here: the cell keeps its kind word
    build_grid_row(ga, line, grid_buf_, out);
    out.label = {};
    out.section = false;
    out.label_w = kit::kResultLabelMinW;
    for (int i = 0; i < out.n; ++i) out.cells[i].current = {};
}

void ChargerTestPage::result_row_fn(void *p, int index, kit::ResultRowSpec &out) {
    static_cast<ChargerTestPage *>(p)->grid_row(index, out);
}

// Row `index` of the verdict grid (a layout line, or the Changes pseudo-row after them). The text lives in the page's cell buffers.
void ChargerTestPage::grid_row(int index, kit::ResultRowSpec &out) {
    if (s_.stage_ == Stage::Running) { unit_row(index, out); return; }
    out = {};
    const bool header = s_.stage_ == Stage::Steps;   // the Steps page's header: the picked row's own lines, never focused, no section rule
    const int hdr_line = index;
    if (header) index += hdr_first_;
    const bool results = s_.stage_ == Stage::Results;
    if (index >= static_cast<int>(line_n_)) {
        StrBuf<12> t;
        t.put_u32(static_cast<uint32_t>(s_.delta_n_)).put(K2_P(" changed"));
        put_clip(grid_buf_.txt[0][0], t.view());
        out.label = K2_PSV("Changes");
        out.cells[0] = {kit::Verdict::None, grid_buf_.txt[0][0], {}};
        out.n = 1;
        out.focus = results && s_.selection_ == index;
        return;
    }
    const GridRowArgs ga{layout_,
                         std::span<const result_layout::CompactLine>(lines_.data(), line_n_),
                         s_.runner_.steps(),
                         s_.runner_.sweep_view(),
                         header,
                         results,
                         -1,
                         s_.selection_};
    build_grid_row(ga, index, grid_buf_, out);
    if (header && hdr_line > 0) {   // a row's second header line reads as on the grid: no label (nor sweep mark) of its own
        out.label = {};
        out.label_mark = kit::Verdict::None;
    }
}

void ChargerTestPage::paint_results() {
    const Surface &c = ctx_.content;
    PaintBudget *const pbg = ctx_.budget;
    Budget bg{pbg, (1 << 30)};
    const auto all = counts(s_.runner_);
    if (!laid_) {
        if (!bg.admit(1600)) return;
        // pass / fail / skip; a run that found a voltage fold adds a fourth cell, "caution" (amber tilde), between pass and fail
        const kit::Verdict kinds[4] = {kit::Verdict::Pass, kit::Verdict::Partial, kit::Verdict::Fail, kit::Verdict::Skip};
        const int cols = all.caution ? 4 : 3, pitch = c.w / cols;
        for (int i = 0; i < cols; ++i) {
            const int16_t x = static_cast<int16_t>(i * pitch);
            if (i) gfx_fill(c, static_cast<int16_t>(x - 1), 0, 1, runlay::kResBandH, kRule);
            kit::draw_verdict(c, static_cast<int16_t>(x + 2), 6, 12, 12, kinds[all.caution || i < 1 ? i : i + 1], {}, kBg);
        }
        gfx_fill(c, 0, runlay::kResBandH, c.w, 1, kRule);
        gfx_fill(c, 0, runlay::kResRule2Y, c.w, 2, kRule);
        grid_.init(c, runlay::kResGridY, kFooterY, &ChargerTestPage::result_row_fn, this);
        laid_ = true;
    }
    const unsigned n4[4] = {all.pass, all.caution, all.fail, all.skip_cells()};
    static constexpr char kLetters4[4] = {'P', 'C', 'F', 'S'};   // "34P 3F 9S": a count and its letter, one style with the cards and PD Spec
    const uint16_t ink4[4] = {kOk, kCaution, kError, kDim};
    const int cols = all.caution ? 4 : 3, pitch = c.w / cols, chars = (pitch - 18) / kSmallAdvPx;   // the text ends 2 px short of the next cell's rule
    for (int i = 0; i < cols; ++i) {
        const int k = all.caution || i < 1 ? i : i + 1;   // without a caution the cell is skipped: pass, fail, skip
        StrBuf<12> t;
        t.put_u32(n4[k]);
        t.put_char(kLetters4[k]);
        const unsigned cw = std::max<unsigned>(static_cast<unsigned>(chars), static_cast<unsigned>(t.view().size()));
        put_line(c, kSmall, static_cast<int16_t>(i * pitch + 16), 4, t.view(), ink4[k], cw, cell_sig_[i], false, false, &bg);
    }
    // The best line ([0..3] are the header's cells, four with a caution). A kind or fast-charge word is the kit badge on the word's
    // own cells; a 2-letter word ("PD", "Mi") takes a third cell when the line has one to spare.
    if (const uint32_t h = mix_u32(pg::mix_str(best_.view()), best_warn_ ? 4u : best_none_ ? 2u : 3u) | 1u;
        h != cell_sig_[4] && bg.admit(kBestChars * kSmall.adv * kSmall.height)) {
        cell_sig_[4] = h;
        StrBuf<40> shown;
        int16_t bx[3];
        kit::OfferKind bk[3];
        std::string_view bw[3];   // an Fc badge's word ("QC3", "MI")
        int nb = 0;
        const std::string_view t = best_.view();
        size_t spare = t.size() < size_t(kBestChars) ? size_t(kBestChars) - t.size() : 0;
        for (size_t at = 0; at <= t.size();) {
            const size_t e = std::min(t.find(' ', at), t.size());
            const std::string_view w = t.substr(at, e - at);
            const bool plain = best_none_ || best_warn_;   // "No passing mode" and the warning wear no badges
            kit::OfferKind k = plain ? kit::OfferKind::None : kit::kind_of_word(w);
            const std::string_view fw = plain || k != kit::OfferKind::None ? std::string_view{} : kit::fc_badge_word(w);
            if (!fw.empty()) k = kit::OfferKind::Fc;   // QC3, UFCS, MI...: the blue badge on the word's cells (3+ cells: never wider)
            if (k != kit::OfferKind::None && nb < 3) {
                bx[nb] = static_cast<int16_t>(int(shown.view().size()) * kSmall.adv);
                bw[nb] = fw;
                bk[nb++] = k;
                size_t cells = w.size();
                if (cells < 3 && spare) { cells = 3; spare--; }
                for (size_t i = 0; i < cells; i++) shown.put_char(' ');
            } else {
                shown.put(w);
            }
            if (e < t.size()) shown.put_char(' ');
            at = e + 1;
        }
        while (shown.view().size() < size_t(kBestChars)) shown.put_char(' ');
        char fb[kFitBuf];
        gfx_text(c, kSmall, 6, runlay::kResBestY, fit_data(kSmall, shown.view(), kBestChars * kSmall.adv, fb), best_warn_ ? kError : best_none_ ? kDim : kText, kBg);
        for (int i = 0; i < nb; i++) kit::draw_kind_at(c, kSmall, 6, runlay::kResBestY, bx[i], bk[i], false, kBg, bw[i]);
    }
    if (pbg && pbg->more) return;
    grid_.set_count(delta_row() + (s_.delta_n_ ? 1 : 0));
    grid_.show(s_.selection_, 1);
    draw_grid_slice(grid_, pbg);
}

void ChargerTestPage::paint_resume() {
    const Surface &c = ctx_.content;
    PaintBudget *const pbg = ctx_.budget;
    Budget bg{pbg, (1 << 30)};
    if (!laid_) {
        if (!bg.admit(static_cast<int>(c.w) * 24 + 25 * 8 * 16)) return;
        gfx_fill(c, 0, runlay::kResumeY, c.w, 24, kBg);
        put_line(c, kSmall, 4, runlay::kResumeY + 2, resumetext::status(resume_words(ctx_.now)), kCaution, 25, cell_sig_[0]);
        ctx_.rows.init(c, runlay::kResumeRowsY, &ChargerTestPage::row_fn, this);
        ctx_.rows.restart();
        ctx_.rows.invalidate();
        laid_ = true;
    } else {
        put_line(c, kSmall, 4, runlay::kResumeY + 2, resumetext::status(resume_words(ctx_.now)), kCaution, 25, cell_sig_[0], false, false, &bg);
    }
    paint_list();
}

void ChargerTestPage::sync_proposal(uint32_t now) {
    const auto in = input(now);
    if (s_.confirming_ && (static_cast<int32_t>(now - s_.confirm_until_) >= 0 || proposal(in) != s_.confirm_proposal_)) invalidate_confirmation();
    s_.update_summary(in);
}

void ChargerTestPage::share_card() {
    report_card::Card card;
    if (!report_card::hw::get(s_.card_no_, card)) return;
    const std::size_t len = qrshare::records::card(card, ctx_.ui->share_buffer());
    const char *const title = s_.card_name_[0] ? s_.card_name_ : "Card";
    if (scratch::held()) {   // no Deep block nor steps without the arena: the plain card, as before
        K2LOG("[SHARE] card without its Deep block and steps: scratch held by %s\n", scratch::owner() ? scratch::owner() : "?");
        ctx_.ui->open_share_busy(qrshare::Type::Card, qrshare::kSchemaCard, title, len, ctx_.now);
        return;
    }
    {   // one lease: the Deep block (at kExtOff) and the steps blob (arena start), read only by stage_share()
        const scratch::Lease lease(K2_P("ct.share"));
        const auto ext = report_card::hw::ext(s_.card_no_);
        std::span<const std::uint8_t> blk;
        if (!s_.runner_.steps().empty()) {
            const std::span<std::uint8_t> sbuf(scratch::arena(), report_card::steps::kMaxBlob);
            blk = sbuf.first(report_card::steps::encode(s_.runner_.steps(), sbuf, s_.runner_.evidence().plan_dropped,
                                                          &s_.runner_.evidence().deep));
        }
        ctx_.ui->stage_share(qrshare::Type::Card, qrshare::kSchemaCard, title, len, ext, blk);
    }
    ctx_.ui->show_share(len, ctx_.now);
}

void ChargerTestPage::draw_static() {
    invalidate();
    if (!ctx_.blank && s_.stage_ != Stage::Algorithms) clear_y_ = kit::kBelowBar;
    if (!ctx_.blank && s_.stage_ == Stage::Algorithms) kit::RowList::clear_body_around(ctx_.content);
    if (ctx_.budget && !ctx_.budget->admit(static_cast<int>(ctx_.content.w) * kit::kBelowBar, true)) return;
    bar();
}

// The page's tick. Each stage's painter is its own small frame; every stage shares the page PaintBudget.
void ChargerTestPage::update(uint32_t now) {
    ctx_.cables.sync();   // the library changed: the list is read again (a chosen clone that is gone falls back to Off)
    sync_proposal(now);
    s_.selection_ = std::clamp(s_.selection_, 0, last_row());
    fill_cable_names();
    if (s_.stage_ != Stage::Running) {
        StrBuf<32> f;
        const FooterTone tone = footer_line(f);
        foot(tone, f.view());
    }
    // A step in flight inside an engine window the idle hook does not serve (the handshake pulses, the VOOC receive slices,
    // the UFCS/VIVO windows): nothing paints. The tick is dropped, the next one repaints what is dirty. Every tick tells the
    // blocked-paint meter whether it was sat out: its longest window is the `[CT] gap ... blocked=` of the row.
    const bool blocked = s_.stage_ == Stage::Running && laid_ && s_.runner_.paint_blocked(fctrig::paint_critical());
    gap::blocked.note(now, blocked);
    if (blocked) return;
    PaintBudget *const pbg = ctx_.budget;
    if (bar_key_ != static_cast<uint8_t>(static_cast<uint8_t>(s_.stage_) + 1)) {
        if (pbg && !pbg->admit(static_cast<int>(ctx_.content.w) * kit::kBelowBar, true)) return;
        bar();
    }
    title_badge(false);
    if (pbg && pbg->more) return;
    while (clear_y_ < kFooterY) {
        const int16_t h = std::min<int16_t>(PaintBudget::kStripRows, static_cast<int16_t>(kFooterY - clear_y_));
        if (pbg && !pbg->admit(static_cast<int>(ctx_.content.w) * h, true)) return;
        gfx_fill(ctx_.content, 0, clear_y_, ctx_.content.w, h, kBg);
        clear_y_ = static_cast<int16_t>(clear_y_ + h);
    }
    switch (s_.stage_) {
    case Stage::Review: paint_review(); break;
    case Stage::Refuse: case Stage::ListWarn: paint_warning(); break;
    case Stage::Waiting: paint_waiting(now); break;
    case Stage::Running: paint_running(now); break;
    case Stage::Results: paint_results(); break;
    case Stage::Resume: paint_resume(); break;
    default: paint_list(); break;
    }
}

bool ChargerTestPage::on_event(Event e) {
    // Waiting: + and - do nothing in any press length. The + key is wired to the CC pins (holding it wakes a sleeping charger),
    // so a press of it must never be navigation; the paging lock in dispatch() lets the long ones reach this far.
    // BACK and OK (cancel) are untouched.
    if (s_.stage_ == Stage::Waiting && (e.button == Button::Plus || e.button == Button::Minus)) return true;
    // Running shows the unit under test only: + and - have nothing to move (their strip cells are blank).
    if (s_.stage_ == Stage::Running && (e.button == Button::Plus || e.button == Button::Minus)) return true;
    const bool long_ok = e.press == Press::Long && e.button == Button::Ok;
    // Long OK on the Results is Share: the run's report card as QR (a card exists once the run is saved).
    if (long_ok && s_.stage_ == Stage::Results && !s_.runner_.busy() && s_.card_no_ != 0) {
        share_card();
        return true;
    }
    // Long OK on a Custom family opens its entries; on an entries page it toggles the whole group.
    const bool open_group = long_ok && s_.stage_ == Stage::Custom && s_.selection_ < family_rows() && s_.selection_ + fam_skip() != kFamXiaomi;
    const bool toggle_group = long_ok && s_.stage_ == Stage::Group;
    if (e.press != Press::Short && !open_group && !toggle_group && !(e.press == Press::Long && e.button == Button::Back)) return false;
    // A long BACK stops first (a run, a resume offer, an armed START, the wait); with nothing to stop it goes to the Meter (the Ui).
    if (e.press == Press::Long && e.button == Button::Back && s_.stage_ != Stage::Resume && s_.stage_ != Stage::Waiting && s_.stage_ != Stage::ListWarn && !s_.runner_.busy() &&
        !s_.confirming_)
        return false;
    if (open_group) {
        s_.family_ = s_.selection_ + fam_skip();
        set_stage(Stage::Group, 0);
        update(ctx_.now);
        return true;
    }
    if (toggle_group) {
        const uint32_t group = kFamilies[s_.family_];
        s_.options_.selected = (s_.options_.selected & group) == group ? s_.options_.selected & ~group : s_.options_.selected | group;
        invalidate_confirmation();
        update(ctx_.now);
        return true;
    }
    if (e.button == Button::Back) {
        // The stop first (a resume offer, a run, the confirm window, the wait, the Refuse warning: the remote CANCEL is the same
        // call); with nothing to stop BACK walks the wizard back.
        if (s_.stop() != ChargerTestSession::Stopped::Nothing) { update(ctx_.now); return true; }
        switch (s_.stage_) {
        case Stage::Algorithms: return false;   // the Ui leaves to the ring
        case Stage::Group: set_stage(Stage::Custom, s_.family_ - fam_skip()); break;
        case Stage::Custom: set_stage(Stage::Algorithms, kCustomRow); break;
        case Stage::Cable: {
            const int pr = preset_row_of(s_.options_.selected);
            set_stage(Stage::Algorithms, pr ? kPresetFirst + pr - 1 : kCustomRow);
            break;
        }
        case Stage::Review: set_stage(Stage::Cable, ctx_.cables.index_of(ctx_.cables.selected())); break;
        case Stage::Identity: case Stage::Ask: set_stage(Stage::Cable, ctx_.cables.index_of(ctx_.cables.selected())); break;   // retired, never entered
        case Stage::Steps: set_stage(Stage::Results, results_row_); break;
        case Stage::Changes: set_stage(Stage::Results, delta_row()); break;
        default: set_stage(Stage::Algorithms, kPresetFirst); break;
        }
        update(ctx_.now);
        return true;
    }
    if (e.button == Button::Plus || e.button == Button::Minus) {
        if (s_.stage_ == Stage::Review) {   // any key disarms START; -/+ move between START and "Last result"
            invalidate_confirmation();
            s_.message_.clear();
            s_.selection_ = std::clamp(s_.selection_ + (e.button == Button::Plus ? 1 : -1), 0, row_count() - 1);
            update(ctx_.now);
            return true;
        }
        const int dir = e.button == Button::Plus ? 1 : -1;
        if (s_.stage_ == Stage::Results) {   // the cursor steps unit by unit: a wrapped row's later lines are skipped (the PD block's lines are not)
            int i = s_.selection_ + dir;
            const auto stops = [&](int k) {   // the PD block stops at each of its lines (its range chips have a line each)
                const auto ln = lines_[static_cast<size_t>(k)];
                return ln.head() || layout_.rows[ln.row()].kind == result_layout::CompactKind::Pd;
            };
            while (i >= 0 && i < static_cast<int>(line_n_) && !stops(i)) i += dir;
            s_.selection_ = std::clamp(i, 0, last_row());
        } else {
            s_.selection_ = std::clamp(s_.selection_ + dir, 0, last_row());
        }
        invalidate_confirmation();
        s_.message_.clear();
        update(ctx_.now);
        return true;
    }
    if (e.button != Button::Ok) return false;
    ok_event();
    return true;
}

// OK on a Steps row: the step's reading against its window ("7.14V in 6.78-7.50V"), or why it has none ("Not run: no VCONN from
// source", "Not offered by charger", a fold, a walk's caution), in the verdict's tone. At most kToastCells: a long reason drops its head.
[[gnu::noinline]] static FooterTone step_toast(const ct::Runner& runner, size_t si, StrBuf<48>& t) {
    const auto steps = runner.steps();
    const auto& s = steps[si];
    const auto view = runner.sweep_view();
    const kit::Verdict v = vmap(s, view);
    const FooterTone tone = v == kit::Verdict::Pass ? FooterTone::Ok : v == kit::Verdict::Partial ? FooterTone::Caution
                          : v == kit::Verdict::Fail ? FooterTone::Error : FooterTone::Info;
    t.clear();
    char wk[28] = {};
    if (result_layout::never_offered(s)) { t.put(kNotOfferedFooter); return FooterTone::Info; }
    if (result_layout::is_lines_open(s)) { t.put(kLinesOpenFooter); return FooterTone::Caution; }
    if (result_layout::is_no_answer(s)) { t.put(trig::fail_long(fc::Fail(s.detail))); return tone; }
    // an SCP set the readback never showed ran but proved nothing: the engine's words, not "Not run"
    if (s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::Request && s.group == ct::Group::Scp &&
        s.detail == uint8_t(fc::Fail::SetIgnored)) { t.put(trig::fail_long(fc::Fail::SetIgnored)); return tone; }
    if (s.reason == ct::Reason::Folded) {
        const auto rw = view.apdo(uint8_t(s.algorithm), s.pos);
        char nb[ctsweep::kFoldTextMax];
        if (const size_t n = rw && rw->sum.points ? ctsweep::format_fold(rw->sum, nb) : 0) { t.put(std::string_view(nb, n)); return FooterTone::Caution; }
    }
    if (s.reason == ct::Reason::Dips) {   // "dips to 12.3V at 13.04V"
        const auto rw = view.apdo(uint8_t(s.algorithm), s.pos);
        char nb[ctsweep::kFoldTextMax];
        if (const size_t n = rw && rw->sum.points ? ctsweep::format_dip(rw->sum, nb) : 0) { t.put(std::string_view(nb, n)); return FooterTone::Caution; }
    }
    if (const size_t n = ct::caution_text(s, wk)) { t.put(std::string_view(wk, n)); return tone; }
    if (result_layout::deviates(s, view)) { t.put(K2_P("Sweep ")); put_off(t, view, s); return FooterTone::Caution; }
    if (is_capped(s)) { t.put(K2_P("Reached ")).put(result_layout::reach_span(result_layout::reach(steps, s.algorithm, s.pos)).view()); return tone; }
    if (ct::is_mi_chain(s)) { t.put(K2_P("Auth ")).put(mi_unlock::chain_text(s.detail).view()); return tone; }
    if (result_layout::noted(s)) { put_sentence(t, result_layout::verdict_word(s, view)); return FooterTone::Info; }
    const char* r = detail_name(s);
    if (s.verdict == ct::Verdict::Skip || s.verdict == ct::Verdict::Pending) {
        t.put(K2_P("Not run"));
        if (r && *r) t.put(": ").put(r);
    } else if (const ct::PassBand b = ct::step_band(steps, si);   // the window the verdict judged (charger_test.cpp pass_band)
               s.mv && measured_shown(s) && (s.verdict == ct::Verdict::Fail) != (int(s.measured_mv) >= b.lo && int(s.measured_mv) <= b.hi)) {
        // the reading form only when the word and the span agree (a timing fail inside the band reads its reason instead)
        t.put_fixed(s.measured_mv, 2).put_char('V').put(s.verdict == ct::Verdict::Fail ? K2_P(" out of ") : K2_P(" in "));
        t.put_fixed(b.lo, 2).put_char('-').put_fixed(b.hi, 2).put_char('V');
    } else {
        put_sentence(t, result_layout::verdict_word(s, view));
        if (s.verdict == ct::Verdict::Fail && r && *r) t.put(": ").put(r);
    }
    if (t.size() > static_cast<size_t>(kToastCells)) {   // the reason alone
        const auto at = t.view().find(": ");
        if (at != std::string_view::npos) {
            StrBuf<48> rest;
            rest.put(t.view().substr(at + 2));
            t.clear();
            t.put(rest.view());
        }
    }
    return tone;
}

__attribute__((noinline)) void ChargerTestPage::ok_event() {
    if (s_.stage_ == Stage::Resume) {
        if (s_.resume_hold_) { s_.resume_hold_ = false; s_.auto_resume_ = true; }   // the identity / Rd that could not go on: try again, on OK's say
        resume_run(ctx_.now);
        update(ctx_.now);
        return;
    }
    if (s_.runner_.busy() || s_.vid_read_ == 1) return;   // BACK reads Stop while a run (or START's ID read) is live (UI_SYSTEM.md 7.13.1); OK is free
    switch (s_.stage_) {
    case Stage::Algorithms:   // a preset picks and advances; "Custom..." opens the per-family list; Settings opens its page
        if (s_.selection_ < kCustomRow) {
            s_.options_.selected = preset_mask(s_.selection_ - kPresetFirst);
            invalidate_confirmation();
            set_stage(Stage::Cable, ctx_.cables.index_of(ctx_.cables.selected()));
        } else if (s_.selection_ == kCustomRow) {
            set_stage(Stage::Custom, 0);
        } else if (s_.selection_ == settings_row(s_.runner_.run_id() != 0)) {
            ctx_.ui->push_menu(Menu::CtSettings, ctx_.now);   // over this page: Back comes back to this row
            return;
        } else {
            set_stage(Stage::Results);
        }
        break;
    case Stage::Custom:
        if (s_.selection_ >= family_rows()) {   // Done
            set_stage(Stage::Cable, ctx_.cables.index_of(ctx_.cables.selected()));
        } else if (s_.selection_ + fam_skip() != kFamXiaomi) {   // Xiaomi rides the PD unit: nothing to toggle
            const uint32_t mask = kFamilies[s_.selection_ + fam_skip()];
            s_.options_.selected = (s_.options_.selected & mask) == mask ? s_.options_.selected & ~mask : s_.options_.selected | mask;
            invalidate_confirmation();
        }
        break;
    case Stage::Group:
        if (sweep_row_shown(s_.family_, s_.selection_, s_.sweep_points(), s_.avs_sweep_points())) {   // a deep sweep's own line: an Options flag, not an algorithm bit
            if (sweep_kind_at(s_.selection_, s_.sweep_points(), s_.avs_sweep_points()) == 1) s_.options_.avs_sweep = !s_.options_.avs_sweep;
            else s_.options_.pps_sweep = !s_.options_.pps_sweep;
            invalidate_confirmation();
        } else if (scp_sweep_row(s_.family_, s_.selection_)) {
            s_.options_.scp_sweep = !s_.options_.scp_sweep;
            invalidate_confirmation();
        } else if (const A a = algorithm_at(s_.selection_); a != A::Count) {
            const uint32_t mask = group_mask(s_.family_, s_.selection_, a);
            s_.options_.selected ^= (s_.options_.selected & mask) == mask ? mask : mask & ~s_.options_.selected;
            invalidate_confirmation();
        }
        break;
    case Stage::Cable:   // a pick selects and advances: nothing is armed until START
        ctx_.cables.select(ctx_.cables.choice_at(s_.selection_));
        invalidate_confirmation();
        set_stage(Stage::Review, kStartRow);
        break;
    case Stage::Review:
        if (s_.selection_ == 1 && g_last.no) { open_last(); break; }   // the Cards page on that card's results
        if (confirm_live()) confirmed_start();   // the second press: guard, identity, then Rd and the wait last
        else open_confirmation();                // the first press: the confirm window, nothing touched
        break;
    case Stage::Waiting: break;   // BACK stops the wait (it reads Stop); OK is free
    case Stage::Identity: case Stage::Ask: break;   // retired, never entered
    case Stage::Refuse:
        if (s_.selection_ == 0) {   // Start anyway: the identity runs armed, the guard's reading goes to the journal
            s_.guard_bypass_ = true;
            confirmed_start();
        } else {                 // Start, skip spoof: this run without the identity; the stored pick (/cable.cfg) is NOT changed
            s_.skip_spoof_run_ = true;
            invalidate_confirmation();
            set_stage(Stage::Review, kStartRow);
            confirmed_start();
        }
        break;
    case Stage::ListWarn:
        if (s_.selection_ == 0) { s_.list_ok_ = true; s_.launch(); }   // Start anyway: the preflight again on the reading now, then the run
        else s_.list_abort();                                            // Cancel
        break;
    case Stage::Changes: set_stage(Stage::Results, delta_row()); break;
    case Stage::Results:
        if (s_.selection_ >= delta_row()) {
            if (s_.delta_n_) set_stage(Stage::Changes);
        } else {
            int fam = -2;
            const auto &row = layout_.rows[lines_[static_cast<size_t>(s_.selection_)].row()];
            const bool deep_row = row.kind == result_layout::CompactKind::Fact && result_layout::deep_fact(result_layout::fact_of(row));
            if (deep_row && result_layout::fact_of(row) == result_layout::FactOf::Cable) {   // the reads in words (user 2026-12-15)
                bool flagged = false;
                const char *note = result_layout::cable_note(s_.runner_.evidence().deep, s_.card_id_.pdp_w, flagged);
                StrBuf<32> t;
                t.put(note);
                ctx_.toast.show(flagged ? FooterTone::Caution : FooterTone::Info, t.view(), ctx_.now, kToastDefaultMs, true);
            }
            if (row.kind != result_layout::CompactKind::Header && !deep_row) {   // section headers and the Deep check rows are not openable
                fam = row.kind == result_layout::CompactKind::Probe ? kFamXiaomi :
                      (row.kind == result_layout::CompactKind::Fact || row.kind == result_layout::CompactKind::Collapsed) ? -1 :
                      family(static_cast<A>(row.algo));
            }
            if (fam != -2) {
                results_row_ = s_.selection_;
                s_.result_family_ = fam;
                const size_t r_idx = lines_[static_cast<size_t>(s_.selection_)].row();
                // a PD line opens the steps behind its chips (a range with its sweep, fixed levels), a folded row its units
                s_.result_line_ = row.kind == result_layout::CompactKind::Collapsed ? result_layout::collapsed_pick(layout_, r_idx, s_.runner_.steps())
                                                                                     : pick_line(s_.selection_);
                s_.result_row_ = row;   // every protocol row its own steps (row_has)
                char dec[sizeof s_.result_label_];
                const std::string_view lbl = strpack::unpack(row.kind == result_layout::CompactKind::Pd ? result_layout::line_word(s_.result_line_, s_.runner_.steps())
                                                                                                       : result_layout::row_label(layout_, r_idx), dec);
                std::memset(s_.result_label_, 0, sizeof s_.result_label_);
                std::memcpy(s_.result_label_, lbl.data(), std::min(lbl.size(), sizeof s_.result_label_ - 1));
                set_stage(Stage::Steps);
            }
        }
        break;
    case Stage::Steps:   // the step's reading as a toast over the unit header (the Detail page is gone)
        if (const int index = step_index(s_.selection_); index >= 0) {
            StrBuf<48> t;
            const FooterTone tone = step_toast(s_.runner_, static_cast<size_t>(index), t);
            ctx_.toast.show(tone, t.view(), ctx_.now, kToastDefaultMs, true);
        }
        break;
    case Stage::Detail: break;   // retired
    case Stage::Running: set_stage(Stage::Results); break;
    case Stage::Resume: break;
    }
    update(ctx_.now);
}

Strip ChargerTestPage::labels() const {
    sl::Id ok = sl::None;   // while a run is busy BACK reads Stop (UI_SYSTEM.md 7.13.1) and OK is blank
    if (!s_.runner_.busy()) {
        switch (s_.stage_) {
        case Stage::Algorithms: ok = s_.selection_ < kCustomRow ? sl::Pick : sl::Open; break;
        case Stage::Custom:
            ok = s_.selection_ >= family_rows() ? sl::Next : s_.selection_ + fam_skip() == kFamXiaomi ? sl::None : sl::ToggleOpen;
            break;
        case Stage::Group: ok = sl::SetGrp; break;
        case Stage::Cable: ok = sl::Pick; break;
        case Stage::Review: ok = s_.selection_ == 1 && g_last.no ? sl::Open : s_.confirming_ ? sl::Confirm : sl::Start; break;
        case Stage::Refuse: ok = sl::Start; break;
        case Stage::ListWarn: ok = s_.selection_ == 0 ? sl::Start : sl::Cancel; break;
        case Stage::Waiting: break;   // BACK reads Stop
        case Stage::Results:
            ok = s_.selection_ >= delta_row() ? (s_.card_no_ != 0 ? sl::DiffShare : sl::Diff)
               : (s_.card_no_ != 0 ? sl::StepsShare : sl::Steps);
            break;
        case Stage::Changes: ok = sl::View; break;
        case Stage::Steps: ok = row_count() ? sl::View : sl::None; break;   // an empty list has no cursor
        case Stage::Resume: ok = sl::Resume; break;
        case Stage::Running: ok = sl::View; break;
        default: break;   // Identity / Ask are retired
        }
    }
    Strip l = setup::labels(base_labels(), tests_stage(s_.stage_) ? setup::Step::Tests : setup::Step::Cable, ok);
    if (s_.stage_ != Stage::Running && s_.stage_ != Stage::Results) l = list_strip(l, s_.selection_, row_count());   // the cursor stops at the ends
    if ((s_.stage_ == Stage::Review && row_count() < 2) || s_.stage_ == Stage::Waiting ||
        s_.stage_ == Stage::Running || (s_.stage_ == Stage::Steps && row_count() == 0)) {   // nothing to move the cursor over
        l[Button::Minus] = sl::None;
        l[Button::Plus] = sl::None;
    }
    if (s_.runner_.busy() || s_.stage_ == Stage::Waiting) l[Button::Back] = sl::Stop;
    return l;
}

void ChargerTestPage::invalidate() {
    ctx_.rows.invalidate();
    grid_.invalidate();   // a forced repaint keeps the scroll position; set_stage() starts a stage at the top
    action_.invalidate();
    prog_.invalidate();
    foot_.invalidate();
    body_.invalidate();
    std::fill(std::begin(cell_sig_), std::end(cell_sig_), 0u);
    laid_ = false;
    grid_key_ = 0;
    foot_sig_ = 0;
    hero_sig_ = 0;
    bar_key_ = 0;
    bar_valid_ = false;
    hero_color_ = 0;
    clear_y_ = kFooterY;
}

void ChargerTestPage::invalidate_for_capture() {
    const uint32_t foot_sig = foot_sig_;
    invalidate();
    foot_sig_ = foot_sig;
}

}  // namespace k2
