// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools -> PD Spec (see ui_pdspec_page.hpp). Kit parts only: KvTable, ActionCell, ProgressBar, hero, verdict cells, ResultGrid.
#include "k2/ui/ui_pdspec_page.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>

#include "k2/chargertest/report_card_hw.hpp"
#include "k2/chargertest/sweep.hpp"
#include "k2/core/round.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/pd_ccmode.hpp"
#include "k2/ui/charger_line.hpp"
#include "k2/ui/run_layout.hpp"
#include "k2/ui/run_view.hpp"
#include "k2/ui/pd_spec_session.hpp"
#include "k2/ui/spec_row.hpp"
#include "k2/ui/spec_text.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_cards.hpp"
#include "k2/ui/ui_elem.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/ui_widgets.hpp"

namespace k2 {

namespace {

namespace sc = pdspec;
namespace ct = charger_test;
using Stage = PdSpecPage::Stage;

// ---- the copy (font 16 = 8 px, font 12 = 6 px a character) ---------------------------------------------------------------------------

// Review: a KvTable of the run START makes.
constexpr kit::KvLayout kReviewKv{kit::kBodyY, kit::kRowH, 6, nullptr, nullptr, kit::kKvValueX, 18, Align::Left};
constexpr const char *kReviewKeys[] = {K2_P("Charger"), K2_P("Checks"), K2_P("Output")};
constexpr int kReviewRows = static_cast<int>(std::size(kReviewKeys));
static_assert(all_fit_p(kReviewKeys, kSmallAdvPx, kit::kKvValueX - 6 - 4), "a Review key runs into the value column");
constexpr int16_t kReviewRuleY = kit::kBodyY + kReviewRows * kit::kRowH;
constexpr int16_t kActionY = kReviewRuleY + 2, kActionH = 64;
constexpr int16_t kLastY = kActionY + kActionH + 4;   // "Last result": the one RowList row under START
constexpr const char *kLastText = K2_P("Last result");
constexpr const char *kHint = K2_P("no load on the port");   // the ActionCell's hint (font 12)
constexpr const char *kNoCharger = K2_P("none yet"), *kNoMeter = K2_P("no meter");
static_assert(fits_px_p(kSmallAdvPx, kNoCharger, 18 * 8) && fits_px_p(kSmallAdvPx, kNoMeter, 18 * 8), "a Review word is wider than its cell");

// sc::StartResult as the refusal toast (font 16, 25 characters).
constexpr const char *kRefusal[] = {"", K2_P("Another tool holds port"), K2_P("No PD source"), K2_P("Load inline. Unplug it"), K2_P("K2 powered by charger"), K2_P("No power meter"), K2_P("Already running"), K2_P("Bad source list. Retry"), K2_P("Spoof not shown")};
static_assert(std::size(kRefusal) == static_cast<std::size_t>(sc::StartResult::NoCable) + 1, "one refusal per StartResult");
static_assert(all_fit_p(kRefusal, kSmallAdvPx, kFooterTextPx), "a refusal is wider than the footer line");

// sc::Stop as the Results footer (font 16).
constexpr const char *kStopFoot[] = {K2_P("Not finished"),           "Done",                      K2_P("Stopped"),
                                     K2_P("Stopped. VBUS too high"), K2_P("Stopped. Load on output"),  K2_P("Stopped. Needs a replug"),
                                     K2_P("Stopped. Step stuck"),    K2_P("Stopped. PD contract lost"), K2_P("Stopped. Link inline"),
                                     K2_P("Stopped. Time cap"),      K2_P("Stopped. List changed")};
static_assert(std::size(kStopFoot) == static_cast<std::size_t>(sc::Stop::CapsChanged) + 1, "one footer per Stop");
static_assert(all_fit_p(kStopFoot, kSmallAdvPx, kFooterTextPx), "a stop footer is wider than the footer line");
constexpr const char *kNotSaved = K2_P("Not saved to card");
constexpr const char *kRunFull = K2_P("Storage full. Run unsaved");   // the card has the section, the volume had no room for the run
constexpr const char *kRunNotSaved = K2_P("Full run not saved");        // the same for any other cause (gave up, result gone)
static_assert(fits_px_p(kSmallAdvPx, kRunFull, kFooterTextPx) && fits_px_p(kSmallAdvPx, kRunNotSaved, kFooterTextPx), "the run footer is wider than the footer line");
constexpr const char *kRunNeedsTest = K2_P("Run a charger test first");   // the section is in; only a charger-test card keeps the full run
constexpr const char *kRunSame = K2_P("Same as saved run x");            // + the count (up to 65535): counted, nothing written
static_assert(fits_px_p(kSmallAdvPx, kRunNeedsTest, kFooterTextPx) && fits_px_p(kSmallAdvPx, K2_P("Same as saved run x65535"), kFooterTextPx),
              "a run footer is wider than the footer line");
constexpr const char *kNoShare = K2_P("Too big to share");
constexpr const char *kShareBusy = K2_P("Busy. Share again soon");
static_assert(fits_px_p(kSmallAdvPx, K2_P("Other port in use?"), 208 - 12), "the list-warning hint is wider than the body");
static_assert(report_card::kWarnChars * kSmallAdvPx + 6 <= 208, "a warning line is wider than the body");
static_assert(fits_px_p(kSmallAdvPx, kNoShare, kFooterTextPx), "the share footer is wider than the footer line");
static_assert(fits_px_p(kSmallAdvPx, kShareBusy, kFooterTextPx), "the share footer is wider than the footer line");
static_assert(fits_px_p(kSmallAdvPx, kNotSaved, kFooterTextPx), "the save footer is wider than the footer line");

// Waiting: the checklist (as the charger test's) and the title.
constexpr const char *kWaitTitle = K2_P("Waiting for charger");
constexpr const char *kChecks[] = {K2_P("Rd presented"), K2_P("VBUS up"), K2_P("Source caps")};
static_assert(fits_px_p(kSmallAdvPx, kWaitTitle, 196) && all_fit_p(kChecks, kSmallAdvPx, 208 - 28 - 4), "a Waiting line is too wide");
constexpr int16_t kWaitTitleY = 4, kWaitBarY = 24, kWaitLabelY = 34, kWaitHeroY = 30, kWaitRuleY = 84, kWaitRowY = 86;

// Running: run_layout.hpp ladder + right column (chip, phase/limit, 48 px hero + mV tail, bounds + error, 3 live grid rows).
constexpr const char *kFamNames[] = {K2_P("Fixed steps"), K2_P("PPS and AVS"), K2_P("PPS keep-alive"), K2_P("EPR keep-alive"), K2_P("Hard Reset"), K2_P("Detach")};
static_assert(std::size(kFamNames) == 6, "one name per family");
static_assert(all_fit_p(kFamNames, kSmallAdvPx, 14 * 8), "a family name is wider than its cell");
constexpr int16_t kRunNameX = 6, kRunItemX = 122, kRunClockX = 166;
constexpr int16_t kRunHeroX = 186;   // Waiting's 48 px hero right edge
constexpr kit::LadderGeom kLadderGeom{runlay::kLadLabelX, runlay::kLadScaleX, runlay::kLadAxisX, runlay::kLadAxisW, runlay::kLadBracketX, runlay::kLadBracketW,
                                      runlay::kLadTickX, runlay::kLadTickW, runlay::kLadTickH, runlay::kLadNeedleX, runlay::kLadNeedleW, runlay::kLadNeedleH};
constexpr unsigned kChipBigCells = (runlay::kRightW - 4 * kit::kRunFrame) / kSmallAdvPx;
constexpr unsigned kChipSmallCells = (runlay::kRightW - 4 * kit::kRunFrame) / kLabelAdv;
constexpr uint32_t kHeroMs = 250;   // digits at most 4 times a second
constexpr int kUnbounded = 1 << 30;
constexpr int32_t kHrMv = 2000, kOffMv = 800;

struct LiveChip {
    sc::Check check;
    const char *label;
};
// Running's bottom-right live check chips (at most 4 chars in kLabelFont per 33 px cell).
constexpr LiveChip kChipsFixed[8] = {
    {sc::Check::AcceptTime, "Acc"},  {sc::Check::PsRdyTime, "Rdy"}, {sc::Check::SrcStart, "Go"},   {sc::Check::RiseTime, "Ris"},
    {sc::Check::FallTime, "Fal"},    {sc::Check::Overshoot, "Ovs"}, {sc::Check::Accuracy, "Lvl"},  {sc::Check::PsRdyEarly, "Erl"},
};
constexpr LiveChip kChipsPps[8] = {
    {sc::Check::PpsAccuracy, "Lvl"}, {sc::Check::PpsMonotonic, "Mon"}, {sc::Check::PpsBand, "Bnd"},    {sc::Check::PpsPsRdy, "Rdy"},
    {sc::Check::PpsOvershoot, "Ovs"},{sc::Check::PpsTransient, "Trn"}, {sc::Check::PpsTrack, "Trk"},   {sc::Check::PpsStable, "Stb"},
};
constexpr LiveChip kChipsAvs[8] = {
    {sc::Check::AvsAccuracy, "Lvl"}, {sc::Check::AvsMonotonic, "Mon"}, {sc::Check::AvsBand, "Bnd"},    {sc::Check::AvsPsRdy, "Rdy"},
    {sc::Check::AvsOvershoot, "Ovs"},{sc::Check::AvsTransient, "Trn"}, {sc::Check::AvsTrack, "Trk"},   {sc::Check::AvsStable, "Stb"},
};
constexpr LiveChip kChipsEavs[8] = {
    {sc::Check::EAvsAccuracy, "Lvl"}, {sc::Check::EAvsMonotonic, "Mon"}, {sc::Check::EAvsBand, "Bnd"},  {sc::Check::EAvsPsRdy, "Rdy"},
    {sc::Check::EAvsOvershoot, "Ovs"},{sc::Check::EAvsTransient, "Trn"}, {sc::Check::EAvsTrack, "Trk"}, {sc::Check::EAvsStable, "Stb"},
};
constexpr LiveChip kChipsCtrl[8] = {
    {sc::Check::PpsKeepAlive, "PKA"}, {sc::Check::EprKeepAlive, "EKA"}, {sc::Check::HrSafe0V, "HR0"},    {sc::Check::HrRecover, "Off"},
    {sc::Check::HrTurnOn, "On"},      {sc::Check::HrCaps, "Cap"},       {sc::Check::DetachSafe0V, "Det"},{sc::Check::Reattach, "Rea"},
};
constexpr LiveChip kChipsCaps[8] = {
    {sc::Check::PdoOrder, "Ord"},     {sc::Check::PdpFixed, "Fix"},     {sc::Check::PdpPps, "PPS"},     {sc::Check::PdpAvs, "AVS"},
    {sc::Check::PdpEpr, "EPR"},       {sc::Check::AcceptTime, "Acc"},   {sc::Check::Accuracy, "Lvl"},   {sc::Check::SourceReset, "Rst"},
};

constexpr int kResSumChars = 24;   // Results summary line in kSmall (24 * 8 = 192 <= 196 px)
static_assert(kResSumChars * kSmallAdvPx <= 208 - 12, "Results summary fits body");
static_assert(fits_px_p(kSmallAdvPx, K2_P("STOP  65535pt  999:59"), kResSumChars * kSmallAdvPx), "worst-case summary fits");

constexpr uint32_t kNoteMs = 2500;

struct Budget {
    PaintBudget *pbg = nullptr;
    int cap;
    int spent = 0;
    Budget(int c, int s = 0) : cap(c), spent(s) {}
    Budget(PaintBudget *p, int c) : pbg(p), cap(c) {}
    bool admit(int px) {
        if (pbg) {
            if (!pbg->admit(px)) return false;
            spent = pbg->spent;
            return true;
        }
        if (cap >= (1 << 29) || px <= cap - spent) { spent += px; return true; }
        return false;
    }
    int left() const { return pbg ? pbg->left() : cap >= (1 << 29) ? (1 << 30) : std::max(0, cap - spent); }
};

// A cached text cell under a paint budget: it repaints only when its text or colour changed and the budget admits its box.
[[gnu::noinline]] void put_cell(const Surface &c, const Font &f, int16_t x, int16_t y, uint8_t chars, Align align, uint32_t &sig,
                                std::string_view text, uint16_t color, int box_px, Budget &b K2_TRUNC_DECL) {
    const uint32_t h = mix_u32(mix(text), color) | 1u;
    if (h == sig || !b.admit(box_px)) return;
    sig = h;
    kit::text_cell(c, f, x, y, chars, align == Align::Right ? kit::CellAlign::RightEdge : kit::CellAlign::Left, false, text, color K2_TRUNC_ARG);
}

}  // namespace

PdSpecPage::PdSpecPage(UiContext &c) : PageBase(c, Page::Count, rail::kSpec, Icon::Wave) {}

PdSpecSession &PdSpecPage::session() const { return ctx_.ui->pd_spec(); }

void PdSpecPage::put_kv(const kit::KvLayout &l, int row, int sig_idx, std::string_view text, uint16_t color, int box_px, int &spent, int cap
                        K2_TRUNC_DEF) {
    Budget b{cap, spent};
    const Font &f = l.value_font ? *l.value_font : kSmall;
    const int16_t y = static_cast<int16_t>(kit::kv_row_y(l, row) + kit::row_text_y(l.pitch, f.height));
    put_cell(ctx_.content, f, l.value_x, y, l.value_chars, l.align, sig_[static_cast<std::size_t>(sig_idx)], text, color, box_px, b K2_TRUNC_ARG);
    spent = b.spent;
}

// ---- lifecycle ----------------------------------------------------------------------------------------------------------------------

// A run going on opens on Running (or Waiting), a result nobody closed yet on Results, anything else on Review.
void PdSpecPage::enter() {
    confirm_until_ = 0;
    note_.clear();
    note_until_ = 0;
    res_sel_ = 0;
    const PdSpecSession &ss = session();
    if (ss.list_held()) stage_ = Stage::Warning;
    else if (ss.running()) stage_ = Stage::Running;
    else if (ss.waiting()) stage_ = Stage::Waiting;
    else if (ss.result_ready() && ss.run_no() != ctx_.keep.pdspec.closed_run) {
        count();
        stage_ = Stage::Results;
    } else {
        stage_ = Stage::Review;
    }
    laid_ = false;
    foot_shown_ = false;
    sync_last();
}

// Leaving the page gives up a wait (a run goes on without the page).
void PdSpecPage::leave() {
    if (session().list_held()) session().list_abort();   // gives the Rd back when the wait held it
    else if (session().waiting()) session().wait_abort();
}

void PdSpecPage::draw_static() { invalidate(); }

void PdSpecPage::invalidate() {
    laid_ = false;
    hero_.invalidate();
    hero_tail_.n = 0;
    hero_sig_ = 0;
    hero_fine_ = false;
    for (uint32_t &s : sig_) s = 0;
    action_.invalidate();
    prog_.invalidate();
    grid_.invalidate();
    ladder_.invalidate();
    foot_.invalidate();
    clock_s_ = 0xFFFFFFFF;
    hero_ms_ = 0;
    lad_key_ = 0;
    res_sig_ = 0;
}

void PdSpecPage::go(Stage s) {
    stage_ = s;
    laid_ = false;
    confirm_until_ = 0;
    if (s == Stage::Results || s == Stage::Warning) res_sel_ = 0;
    if (s == Stage::Running || s == Stage::Waiting) {
        clock_s_ = 0xFFFFFFFF;
        hero_ms_ = 0;
        hero_sig_ = 0;
        hero_tail_.n = 0;
        lad_key_ = 0;
    }
    if (s == Stage::Results) res_sig_ = 0;
}

specsec::Cell PdSpecPage::cell_at(int i) const {
    const sc::Engine *e = session().engine();
    const sc::Check c = specsec::kToolOrder[static_cast<std::size_t>(i)];
    return e ? specsec::cell_of(c, e->agg(c)) : specsec::Cell{};
}

unsigned PdSpecPage::fails_at(int i) const {
    const sc::Engine *e = session().engine();
    return e ? e->agg(specsec::kToolOrder[static_cast<std::size_t>(i)]).fails : 0u;
}

// The counters as PdSpecSession::status() counts them (plus unverified / caps notes in tally_note_).
void PdSpecPage::count() {
    tally_ = {};
    tally_note_ = 0;
    // The claim from the Caps cells, raised to R3.1 by any EPR check measured (spec_tool claim_of without an array of every cell).
    std::array<specsec::Cell, specsec::kToolCaps> caps{};
    bool epr = false;
    for (int i = 0; i < kRows; i++) {
        const specsec::Cell c = cell_at(i);
        switch (c.verdict()) {
        case sc::Verdict::Pass:
            tally_[0]++;
            if (i < static_cast<int>(specsec::kToolCaps) && c.value != 0) tally_note_++;
            break;
        case sc::Verdict::Fail: tally_[1]++; break;
        case sc::Verdict::Skip: tally_[2]++; break;
        case sc::Verdict::Unverified: tally_note_++; break;
        default: break;
        }
        if (i < static_cast<int>(specsec::kToolCaps)) caps[static_cast<std::size_t>(i)] = c;
        epr = epr || (sc::epr_check(specsec::kToolOrder[static_cast<std::size_t>(i)]) && c.measured());
    }
    const specsec::Cell &o = caps[0];
    claim_ = specsec::claim_sum(o.measured() && o.detailed() ? sc::claim_of(o.b, o.lo, 0, epr) : sc::Claim{}, caps.data());
    const sc::Engine *e = session().engine();
    res_stop_ = e ? static_cast<uint8_t>(e->stop()) : 0;
    res_secs_ = e ? e->elapsed_ms(ctx_.now) / 1000u : 0u;
}

void PdSpecPage::running_row(int index, kit::ResultRowSpec &out) {
    out = {};
    out.label_w = kit::kResultLabelMinW;
    const sc::Engine *e = session().engine();
    if (index == 2) {
        const unsigned n4[4] = {tally_[0], tally_note_, tally_[1], tally_[2]};
        const char l4[4] = {'P', 'N', 'F', 'S'};
        const kit::Verdict v4[4] = {tally_[0] ? kit::Verdict::Pass : kit::Verdict::None,
                                    tally_note_ ? kit::Verdict::Noted : kit::Verdict::None,
                                    tally_[1] ? kit::Verdict::Fail : kit::Verdict::None,
                                    kit::Verdict::None};
        const int order[4] = {0, 1, 2, 3};
        int k = 0;
        for (int idx : order) {
            if (idx == 1 && tally_note_ == 0) continue;
            StrBuf<8> t;
            t.put_u32(n4[idx]).put_char(l4[idx]);
            const std::size_t len = std::min<std::size_t>(t.view().size(), sizeof(run_txt_[k]) - 1);
            std::memcpy(run_txt_[k], t.view().data(), len);
            run_txt_[k][len] = '\0';
            out.cells[k] = {v4[idx], std::string_view(run_txt_[k], len), {}};
            ++k;
        }
        out.n = k;
        return;
    }
    if (index < 0 || index > 1) return;
    const sc::Engine::Live lv = e ? e->live() : sc::Engine::Live{};
    const sc::Family fam = e ? e->family() : sc::Family::Transitions;
    const LiveChip *chips = kChipsFixed;
    sc::Check active = sc::Check::Count;
    if (lv.phase == sc::Engine::PhaseKind::Setup && fam == sc::Family::Transitions && e && e->item() == 0) {
        chips = kChipsCaps;
        active = sc::Check::PdoOrder;
    } else if (fam == sc::Family::Transitions) {
        chips = kChipsFixed;
        active = lv.phase == sc::Engine::PhaseKind::Measure ? sc::Check::Accuracy : sc::Check::AcceptTime;
    } else if (fam == sc::Family::Pps) {
        if (lv.kind == sc::Engine::Point::Kind::Avs && lv.pos >= 8) {
            chips = kChipsEavs;
            active = sc::Check::EAvsAccuracy;
        } else if (lv.kind == sc::Engine::Point::Kind::Avs) {
            chips = kChipsAvs;
            active = sc::Check::AvsAccuracy;
        } else {
            chips = kChipsPps;
            active = sc::Check::PpsAccuracy;
        }
    } else {
        chips = kChipsCtrl;
        active = fam == sc::Family::PpsKeepAlive ? sc::Check::PpsKeepAlive
               : fam == sc::Family::EprKeepAlive ? sc::Check::EprKeepAlive
               : fam == sc::Family::HardReset    ? sc::Check::HrSafe0V
                                                 : sc::Check::DetachSafe0V;
    }
    out.n = 4;
    for (int k = 0; k < 4; ++k) {
        const LiveChip &ch = chips[index * 4 + k];
        kit::Verdict v = kit::Verdict::Pending;
        if (e) {
            const sc::Agg &a = e->agg(ch.check);
            if (ch.check == active && e->running() && a.skip == sc::Skip::None) {
                v = (a.fails && !sc::def(ch.check).inferred) ? kit::Verdict::Fail : kit::Verdict::Running;
            } else if (a.fails && !sc::def(ch.check).inferred) {
                v = kit::Verdict::Fail;
            } else if (a.n) {
                v = sc::def(ch.check).inferred ? kit::Verdict::Noted : kit::Verdict::Pass;
            } else if (a.skip != sc::Skip::None) {
                v = kit::Verdict::Skip;
            }
        }
        out.cells[k] = {v, ch.label, {}};
    }
}

// ---- rows ---------------------------------------------------------------------------------------------------------------------------

void PdSpecPage::result_row(int i, kit::ResultRowSpec &out) {
    if (stage_ == Stage::Running) { running_row(i, out); return; }
    if (i == 0) { spectext::claim_row(claim_, res_sel_ == 0, row_text_, out); return; }   // the Claim row opens CAPS
    const int t = spectext::view_tool(i - 1);   // the rows are grouped for reading; the cells keep the record's order
    spectext::tool_row(i - 1, cell_at(t), i == res_sel_, row_text_, out, fails_at(t));
    if (i == 1) out.section = false;   // CAPS opened on the Claim row
}

void PdSpecPage::result_row_fn(void *ctx, int index, kit::ResultRowSpec &out) { static_cast<PdSpecPage *>(ctx)->result_row(index, out); }

// ---- footer -------------------------------------------------------------------------------------------------------------------------

void PdSpecPage::say(const char *text, uint16_t color) {
    note_.clear();
    note_.put(text);
    note_color_ = color;
    note_until_ = ctx_.now + kNoteMs;
    if (note_until_ == 0) note_until_ = 1;
}

// Only a Caution or Error line is drawn (the pages carry their own words); a refusal for a moment, a stopped run, a card that failed.
void PdSpecPage::compose_footer(uint32_t now_ms) {
    foot_text_.clear();
    foot_tone_ = FooterTone::Info;
    if (note_until_ && static_cast<int32_t>(now_ms - note_until_) >= 0) {
        note_until_ = 0;
        note_.clear();
    }
    if (!note_.view().empty()) {
        foot_tone_ = note_color_ == kDim ? FooterTone::Info : footer_tone_of(note_color_);
        foot_text_.put(note_.view());
        return;
    }
    if (stage_ != Stage::Results) return;
    const auto st = static_cast<sc::Stop>(res_stop_);
    if (st != sc::Stop::Done && st != sc::Stop::Cancelled && st != sc::Stop::None) {
        foot_tone_ = FooterTone::Caution;
        foot_text_.put(kStopFoot[std::min<std::size_t>(res_stop_, std::size(kStopFoot) - 1)]);
    } else if (session().save() == PdSpecSession::Save::Failed) {
        foot_tone_ = FooterTone::Caution;
        foot_text_.put(kNotSaved);
    } else if (session().save() == PdSpecSession::Save::Partial) {
        foot_tone_ = FooterTone::Caution;
        foot_text_.put(session().run_full() ? kRunFull : kRunNotSaved);
    } else if (session().save() == PdSpecSession::Save::Summary) {
        foot_tone_ = FooterTone::Caution;
        foot_text_.put(kRunNeedsTest);
    } else if (session().save() == PdSpecSession::Save::Same) {
        foot_tone_ = FooterTone::Ok;   // a state, not an alarm
        foot_text_.put(kRunSame).put_u32(session().seen());
    }
}

// ---- start --------------------------------------------------------------------------------------------------------------------------

bool PdSpecPage::start_run() {
    PdSpecSession &ss = session();
    const sc::StartResult r = ss.start_waiting(0, ctx_.now);
    if (r == sc::StartResult::Ok) {
        go(ss.list_held() ? Stage::Warning : ss.running() ? Stage::Running : Stage::Waiting);
        return true;
    }
    if (r == sc::StartResult::NoCable) return false;   // the session's toast names the reason
    say(kRefusal[std::min<std::size_t>(static_cast<std::size_t>(r), std::size(kRefusal) - 1)], kCaution);
    return false;
}

// ---- paint --------------------------------------------------------------------------------------------------------------------------

// VBUS at 48 px, 4 times a second at most. y is the digits' top; the right edge is at kRunHeroX.
void PdSpecPage::paint_hero(int16_t y, uint32_t now_ms, int &spent, int cap) {
    if (hero_ms_ != 0 && now_ms - hero_ms_ < kHeroMs) return;
    const int32_t mv = std::max<int32_t>(0, ctx_.vbus_fast_mv);
    const uint16_t color = stage_ == Stage::Waiting ? (mv >= pd::kStartVbusMv ? kVolt : mv > 500 ? kCaution : kFaint) : kVolt;
    StrBuf<8> t;
    if (mv < 10000) t.put_fixed(mv, 2);
    else t.put_fixed(mv, 1);
    const bool full = hero_ms_ == 0 || color != hero_color_;
    const int cost = full ? 4 * kBig.adv * kBig.height + kMid.adv * kMid.height : 4 * kBig.adv * kBig.height;
    if (cost > cap - spent) return;
    spent += cost;
    kit::draw_hero(ctx_.content, hero_, kit::HeroSpec{&kBig, kRunHeroX, y, 4, color, "V"}, t.view(), full);
    hero_color_ = color;
    hero_ms_ = now_ms ? now_ms : 1;
}

// The card of a stored section: its title (own frame: a Card is large; noinline keeps it off the paint's stack).
[[gnu::noinline]] static bool last_title_of(uint16_t no, StrBuf<32> &out) {
    report_card::Card card;
    if (!report_card::hw::get(no, card)) return false;
    cards_title_text(card, out);
    return true;
}

// "Last result": the newest stored section (Store::last_spec). Read again only when the card database was written; a held scratch
// arena (nothing to read with) asks again at the next paint.
void PdSpecPage::sync_last() {
    const uint32_t gen = report_card::hw::generation();
    if (last_known_ && gen == last_gen_) return;
    uint16_t no = 0;
    if (!report_card::hw::last_spec(no)) return;
    StrBuf<32> name;
    if (no != 0 && !last_title_of(no, name)) return;   // the arena was taken between the two reads: ask again
    last_known_ = true;
    last_gen_ = gen;
    if (no == last_no_ && name.view() == last_name_.view()) return;
    last_no_ = no;
    last_name_.clear();
    last_name_.put(name.view());
    if (no == 0) last_focus_ = false;
    laid_ = false;
}

void PdSpecPage::last_row_fn(void *ctx, int, bool, kit::RowSpec &out) {
    const auto *self = static_cast<const PdSpecPage *>(ctx);
    out.marker = kit::Marker::Icon;
    out.icon = Icon::Report;
    out.text = kLastText;
    out.tail = self->last_name_.view();
    out.tail_yields = true;                  // a long name goes to the note, under the focused row
    out.data = true;
    constexpr int kTextPx = 11 * kSmallAdvPx;   // "Last result"
    static_assert(fits_px_p(kSmallAdvPx, kLastText, kTextPx));
    const bool fits = kit::kTextX + kTextPx + kit::kTailGap + static_cast<int>(self->last_name_.size()) * kSmallAdvPx <= kit::kTailX;
    out.note = fits ? std::string_view{} : self->last_name_.view();   // the note only for a name the tail cannot hold
}

bool PdSpecPage::open_last() {
    ctx_.keep.pdspec.open_card = last_no_;
    if (ctx_.ui->push_menu(Menu::Cards, ctx_.now)) return true;
    ctx_.keep.pdspec.open_card = 0;
    say(kRefusal[1], kCaution);
    update(ctx_.now);
    return true;
}

void PdSpecPage::paint_review(uint32_t now_ms) {
    const Surface &c = ctx_.content;
    sync_last();
    if (!laid_) {
        if (!ctx_.blank) gfx_fill(c, 0, kit::kBelowBar, c.w, static_cast<int16_t>(kFooterY - kit::kBelowBar), kBg);
        kit::kv_static(c, kReviewKv, kReviewKeys, kReviewRows);
        gfx_fill(c, 0, kReviewRuleY, c.w, 2, kRule);
        action_.init(c, kActionY, kActionH);
        if (last_no_ != 0) {
            ctx_.rows.init(c, kLastY, &PdSpecPage::last_row_fn, this);
            ctx_.rows.restart();
            ctx_.rows.invalidate();
        }
        for (uint32_t &s : sig_) s = 0;
        laid_ = true;
    }
    int spent = 0;
    StrBuf<24> t;
    const pd::SourceCaps &caps = fusb302::caps();
    if (caps.valid) put_charger_line(t, caps, kReviewKv.value_chars);
    put_kv(kReviewKv, 0, 0, t.view().empty() ? std::string_view{kNoCharger} : t.view(), t.view().empty() ? kDim : kText, 0, spent, kUnbounded);
    t.clear();
    t.put_u32(static_cast<uint32_t>(kRows)).put(K2_P(" checks"));
    put_kv(kReviewKv, 1, 1, t.view(), kText, 0, spent, kUnbounded);
    t.clear();
    const int32_t ma = ctx_.pm_online ? std::abs(ctx_.pm.current_ma) : 0;
    if (ctx_.pm_online) t.put_fixed(ma, 2).put_char('A');
    else t.put(kNoMeter);
    put_kv(kReviewKv, 2, 2, t.view(), !ctx_.pm_online ? kDim : ma > sc::kLoadAbortMa ? kCaution : kAmp, 0, spent, kUnbounded);

    if (confirm_until_ != 0) {
        pg::draw_countdown(action_, K2_P("CONFIRM"), confirm_until_, now_ms);
    } else {
        action_.draw_idle(K2_P("START"), kHint, nullptr, !session().self_supplied() && !last_focus_);
    }
    if (last_no_ != 0) {
        ctx_.rows.set_count(1);
        ctx_.rows.select(last_focus_ ? 0 : -1);
        ctx_.rows.draw(now_ms, ctx_.budget);
    }
}

void PdSpecPage::paint_waiting(uint32_t now_ms) {
    const Surface &c = ctx_.content;
    const PdSpecSession &ss = session();
    if (!laid_) {
        if (!ctx_.blank) gfx_fill(c, 0, kit::kBelowBar, c.w, static_cast<int16_t>(kFooterY - kit::kBelowBar), kBg);
        gfx_text(c, kSmall, 6, kWaitTitleY, kWaitTitle, kText, kBg);
        prog_.init(c, 6, kWaitBarY, static_cast<int16_t>(c.w - 12));
        gfx_text(c, kLabelFont, 6, kWaitLabelY, "VBUS", kDim, kBg);
        gfx_fill(c, 0, kWaitRuleY, c.w, 2, kRule);
        for (uint32_t &s : sig_) s = 0;
        hero_.invalidate();
        hero_ms_ = 0;
        laid_ = true;
    }
    int spent = 0;
    paint_hero(kWaitHeroY, now_ms, spent, kUnbounded);
    // The give-up clock drains over the wait (a retry reads empty).
    const uint32_t total = ss.wait_total_ms() ? ss.wait_total_ms() : 1u;
    prog_.set(static_cast<int>(std::min<uint32_t>(ss.wait_left_ms(now_ms), total) / 16u), static_cast<int>(total / 16u));
    const int32_t vbus = ctx_.vbus_fast_mv;
    const bool done[3] = {fusb302::rd_for_run_on(), vbus >= pd::kStartVbusMv, fusb302::caps().valid};
    for (int i = 0; i < 3; ++i) {
        const uint32_t s = done[i] ? 2u : 1u;
        if (s == sig_[static_cast<std::size_t>(i)]) continue;
        sig_[static_cast<std::size_t>(i)] = s;
        const int16_t y = static_cast<int16_t>(kWaitRowY + i * kit::kRowH);
        gfx_fill(c, 0, y, c.w, 25, kBg);
        kit::draw_verdict(c, 8, static_cast<int16_t>(y + 6), 14, 14, done[i] ? kit::Verdict::Pass : kit::Verdict::None, {}, kBg);
        gfx_text(c, kSmall, 28, static_cast<int16_t>(y + 5), kChecks[i], done[i] ? kText : kDim, kBg);
        gfx_fill(c, 0, static_cast<int16_t>(y + 25), c.w, 1, kRule);
    }
}

namespace {

void running_chip(const sc::Engine *e, const sc::Engine::Live &lv, StrBufBase &out) {
    if (!e || !e->running()) { out.put(K2_P("Starting")); return; }
    using PK = sc::Engine::PhaseKind;
    using K = sc::Engine::Point::Kind;
    if (lv.phase == PK::Restore) { out.put(K2_P("5V restore")); return; }
    if (lv.phase == PK::Reset && e->family() == sc::Family::HardReset) { out.put(K2_P("Hard Reset")); return; }
    if (lv.phase == PK::Detach || (lv.phase == PK::Reset && e->family() == sc::Family::Detach)) { out.put(K2_P("Detach gap")); return; }
    if (lv.phase == PK::KeepAlive) {
        out.put(e->family() == sc::Family::EprKeepAlive ? K2_P("EPR timeout") : K2_P("PPS timeout"));
        return;
    }
    if (lv.phase == PK::Probe) {
        constexpr const char *kProbeNames[5] = {K2_P("Entry"), K2_P("Handoff"), K2_P("Zoom"), K2_P("Revisit"), K2_P("Backlash")};
        const unsigned st = lv.cls >= 1 && lv.cls <= 5 ? lv.cls - 1u : 0u;
        out.put(kProbeNames[st]);
        if (lv.pos) out.put(" P").put_u32(lv.pos);
        return;
    }
    if (e->family() == sc::Family::Transitions && lv.from_mv && lv.target_mv) {
        pg::put_volts_trim(out, lv.from_mv);
        out.put("->");
        pg::put_volts_trim(out, lv.target_mv);
        out.put_char('V');
        return;
    }
    if (e->family() == sc::Family::Pps && lv.pos && lv.kind != K::Fixed) {
        out.put(lv.kind == K::Avs ? "AVS " : "PPS ").put_u32(lv.pos).put_char(' ');
        if (lv.cls >= sc::kSlam) out.put(K2_P("slam"));
        else {
            const std::int32_t mv = sc::step_mv(lv.kind == K::Avs ? sc::ProgKind::Avs : sc::ProgKind::Pps, lv.cls);
            if (mv >= 1000) out.put_u32(static_cast<uint32_t>(mv / 1000)).put_char('V');
            else out.put_u32(static_cast<uint32_t>(mv)).put("mV");
        }
        return;
    }
    if (lv.pos > 1 && lv.target_mv) {
        out.put("PDO").put_u32(lv.pos).put_char(' ');
        pg::put_volts_trim(out, lv.target_mv);
        out.put_char('V');
        return;
    }
    out.put(K2_P("Caps & 5V"));
}

void running_phase(const sc::Engine *e, const sc::Engine::Live &lv, int32_t vbus, StrBufBase &out) {
    if (!e) return;
    using PK = sc::Engine::PhaseKind;
    switch (lv.phase) {
    case PK::Setup: out.put(K2_P("Setup")); return;
    case PK::Restore: out.put(K2_P("Restore")); return;
    case PK::Probe: out.put(K2_P("Probe")); return;
    case PK::Hold: out.put(K2_P("Hold")); break;
    case PK::Measure:
        if (e->family() == sc::Family::Pps && lv.cls >= sc::kSlam) { out.put(K2_P("Slam")); return; }
        if (e->family() == sc::Family::Pps && lv.lo_mv < lv.hi_mv) { out.put(K2_P("Sweep")); break; }
        out.put(K2_P("Measure"));
        return;
    case PK::KeepAlive: out.put(vbus < kHrMv ? "HR" : K2_P("Wait HR")); return;
    case PK::Reset:
    case PK::Detach:
        if (lv.target_mv == 0) out.put(vbus < kOffMv ? K2_P("VBUS off") : K2_P("To 0V"));
        else out.put(vbus >= static_cast<int32_t>(pd::spec::kVSafe5VMinMv) ? K2_P("VBUS on") : K2_P("Recover"));
        return;
    case PK::None: return;
    }
    if (lv.lo_mv < lv.hi_mv && lv.target_mv) {
        const int pct = ctsweep::range_pct(lv.lo_mv, lv.hi_mv, lv.target_mv);
        if (pct >= 0) out.put_char(' ').put_u32(static_cast<uint32_t>(pct)).put_char('%');
    }
}

ct::PassBand pass_band_of(const sc::Engine::Live &lv) {
    if (lv.band_hi < lv.band_lo) return {1, 0, false};
    return {static_cast<int>(lv.band_lo), static_cast<int>(lv.band_hi), lv.band_centred};
}

runview::Scale ladder_scale_of(const sc::Engine::Live &lv, ct::PassBand pb) {
    if (lv.target_mv > 0 && pb.hi >= pb.lo) return runview::ladder_scale(lv.target_mv, pb);
    if (pb.hi >= pb.lo) return {0, 5800};   // vSafe0V wait: 0..5.8 V
    return {0, 22000};
}

}  // namespace

void PdSpecPage::paint_running(uint32_t now_ms) {
    const Surface &c = ctx_.content;
    const Surface sub{static_cast<int16_t>(c.x + runlay::kSubX), c.y, runlay::kSubW, c.h};
    if (!laid_) {
        if (!ctx_.blank) gfx_fill(c, 0, kit::kBelowBar, c.w, static_cast<int16_t>(kFooterY - kit::kBelowBar), kBg);
        prog_.init(c, 0, runlay::kBarY, c.w);
        gfx_fill(c, runlay::kColRuleX, runlay::kColRuleY, 1, static_cast<int16_t>(c.h - runlay::kColRuleY), kRule);
        gfx_fill(sub, 0, runlay::kRule2Y, sub.w, 2, kRule);
        gfx_fill(sub, 0, runlay::kRule3Y, sub.w, 2, kRule);
        grid_.init(sub, runlay::kCellsY, static_cast<int16_t>(c.h), result_row_fn, this);
        grid_.pin_heading(false);
        grid_.set_first(0);
        grid_.set_count(3);
        ladder_.bind(c, runlay::kLadderX, runlay::kLadderY, runlay::kLadderW, runlay::kLadderH, kLadderGeom);
        for (uint32_t &s : sig_) s = 0;
        hero_.invalidate();
        hero_tail_.n = 0;
        hero_sig_ = 0;
        hero_color_ = 0;
        hero_fine_ = false;
        hero_ms_ = 0;
        clock_s_ = 0xFFFFFFFF;
        lad_key_ = 0;
        laid_ = true;
    }
    const PdSpecSession &ss = session();
    const sc::Engine *e = ss.engine();
    const sc::Engine::Live lv = e ? e->live() : sc::Engine::Live{};
    count();
    PaintBudget *const pbg = ctx_.budget;
    Budget b{pbg, pbg ? pbg->cap : (1 << 30)};
    const int cell16 = kSmall.adv * kSmall.height;
    const int cell12 = kLabelFont.adv * kLabelFont.height;
    const int hero_px = 4 * kBig.adv * kBig.height + kMid.adv * kMid.height;
    const int hero_tail_px = runlay::kTailCellsMax * kMid.adv * kMid.height;
    const int32_t vbus = ctx_.pm_online ? ctx_.vbus_fast_mv : -1;

    // 1. Top strip (y3..24): family name (14 cells), item/items (6 cells), clock (6 cells), full-width progress bar.
    put_cell(c, kSmall, kRunNameX, runlay::kStripY, 14, Align::Left, sig_[0],
             e ? kFamNames[std::min<std::size_t>(static_cast<std::size_t>(e->family()), std::size(kFamNames) - 1)] : "", kText, 14 * cell16, b);
    {
        StrBuf<8> it;
        if (e && e->items()) it.put_u32(std::min<uint32_t>(e->item() + 1u, e->items())).put_char('/').put_u32(e->items());
        put_cell(c, kLabelFont, kRunItemX, static_cast<int16_t>(runlay::kStripY + 3), 6, Align::Right, sig_[1], it.view(), kDim, 6 * cell12, b);
    }
    const uint32_t secs = (e ? e->elapsed_ms(now_ms) : 0u) / 1000u;
    if (secs != clock_s_) {
        StrBuf<8> clk;
        runview::put_clock(clk, secs);
        if (b.admit(runview::kClockCells * cell12)) {
            kit::text_cell(c, kLabelFont, kRunClockX, static_cast<int16_t>(runlay::kStripY + 3), runview::kClockCells, kit::CellAlign::RightEdge, false,
                           clk.view(), kDim);
            clock_s_ = secs;
        }
    }
    unsigned fams = e ? e->families() & sc::kAllFamilies : 0u;
    if (fams == 0) fams = sc::kAllFamilies;
    const int total = std::popcount(fams) * 1000;
    int done = 0;
    if (e) {
        const unsigned below = fams & ((1u << static_cast<unsigned>(e->family())) - 1u);
        done = std::popcount(below) * 1000 + (e->items() ? std::min<int>(e->item(), e->items()) * 1000 / e->items() : 0);
        done = std::min(done, total);
    }
    const int pc = prog_.cost(done, total);
    if (pc == 0 || b.admit(pc)) prog_.set(done, total);

    // 2. Step/target chip (y30..53, framed, plain text).
    {
        StrBuf<24> chip;
        running_chip(e, lv, chip);
        const std::string_view tv = chip.view();
        const bool big = static_cast<unsigned>(text_cells(tv)) <= kChipBigCells;
        const uint32_t csig = mix_u32(mix(tv), big ? 2u : 1u) | 1u;
        if (csig != sig_[2] && b.admit(runlay::kRightW * runlay::kChipH)) {
            sig_[2] = csig;
            const Font &f = big ? kSmall : kLabelFont;
            const unsigned cells = std::min<unsigned>(text_cells(tv), big ? kChipBigCells : kChipSmallCells);
            const kit::TextRun run{static_cast<int16_t>(runlay::kRightX + (runlay::kRightW - static_cast<int>(cells) * f.adv) / 2),
                                   static_cast<int16_t>(runlay::kChipY + (runlay::kChipH - f.height) / 2), &f, tv, kText};
            constexpr int16_t r = kit::kRunFrame;
            kit::paint_texts(c, kit::Box{static_cast<int16_t>(runlay::kRightX + r), static_cast<int16_t>(runlay::kChipY + r),
                                         static_cast<int16_t>(runlay::kRightW - 2 * r), static_cast<int16_t>(runlay::kChipH - 2 * r)},
                             &run, tv.empty() ? 0 : 1, kBg);
            kit::draw_run_mark(c, kit::CellRect{runlay::kRightX, runlay::kChipY, runlay::kRightW, runlay::kChipH}, true, kBg);
        }
    }

    // 3. Phase + PDO limit (y58).
    {
        StrBuf<16> ph;
        running_phase(e, lv, vbus, ph);
        put_cell(c, kLabelFont, runlay::kRightX, runlay::kPhaseY, runlay::kPhaseCells, Align::Left, sig_[3], ph.view(), kDim,
                 runlay::kPhaseCells * cell12, b);
        StrBuf<12> lm;
        const runview::Limit lim = lv.limit_w ? runview::Limit{runview::LimitKind::Watts, lv.limit_w}
                                 : lv.limit_ma ? runview::Limit{runview::LimitKind::Amps, lv.limit_ma}
                                               : runview::Limit{};
        runview::put_limit(lm, lim);
        const uint16_t lc = lim.kind == runview::LimitKind::Amps ? kAmp : lim.kind == runview::LimitKind::Watts ? kWatt : kDim;
        put_cell(c, kLabelFont, static_cast<int16_t>(runlay::kRightEnd - runlay::kLimitCells * kLabelFont.adv), runlay::kPhaseY,
                 runlay::kLimitCells, Align::Right, sig_[4], lm.view(), lc, runlay::kLimitCells * cell12, b);
    }

    // 4. VBUS 48 px hero + 24 px mV tail on PPS / AVS steps (4 Hz).
    const bool fine = lv.kind == sc::Engine::Point::Kind::Pps || lv.kind == sc::Engine::Point::Kind::Avs;
    if (hero_ms_ == 0 || now_ms - hero_ms_ >= kHeroMs || fine != hero_fine_) {
        StrBuf<12> ht;
        if (vbus < 0) ht.put("--");
        else ht.put_fixed(vbus, fine ? 3 : vbus < 10000 ? 2 : 1);
        const int tail = static_cast<int>(ht.view().size()) > runlay::kHeroChars ? static_cast<int>(ht.view().size()) - runlay::kHeroChars + 1 : 0;
        const bool shape = tail != hero_tail_.n;
        const uint32_t hsig = mix(ht.view()) | 1u;
        if ((hsig != hero_sig_ || hero_color_ != kVolt || shape) &&
            b.admit(hero_color_ != kVolt || shape ? hero_px + hero_tail_px : 2000 + (tail ? hero_tail_px : 0))) {
            hero_sig_ = hsig;
            hero_fine_ = fine;
            hero_ms_ = now_ms ? now_ms : 1;
            kit::draw_hero(c, hero_, hero_tail_, kit::HeroSpec{&kBig, runlay::kHeroRight, runlay::kHeroY, runlay::kHeroChars, kVolt, "V"},
                           ht.view(), hero_color_ != kVolt);
            hero_color_ = kVolt;
        }
    }

    // 5. Window bounds (min ── set ── max) and live Δ error.
    const ct::PassBand pb = pass_band_of(lv);
    const bool band = pb.hi >= pb.lo;
    const bool judged = band && lv.judged && vbus >= 0;
    const int side = judged ? runview::side(vbus, pb) : 0;
    const bool out_of_band = side != 0;
    {
        const bool offsets = lv.kind == sc::Engine::Point::Kind::Pps || lv.kind == sc::Engine::Point::Kind::Avs;
        runview::Bounds bd;
        runview::put_bounds(bd, lv.target_mv, pb, offsets);
        const uint16_t lo_ink = side < 0 ? kError : kDim, hi_ink = side > 0 ? kError : kDim;
        uint32_t wsig = mix_u32(mix_u32(mix(bd.lo.view()), mix(bd.set.view())), mix(bd.hi.view()));
        wsig = mix_u32(wsig, static_cast<uint32_t>(lo_ink) << 16 | hi_ink) | 1u;
        if (wsig != sig_[5] && b.admit(runlay::kRightW * kSmall.height)) {
            sig_[5] = wsig;
            constexpr int16_t x0 = runlay::kRightX, x1 = runlay::kRightEnd, g = runlay::kLeaderGap;
            const int16_t lw = static_cast<int16_t>(text_width(kLabelFont, bd.lo.view()));
            const int16_t hw = static_cast<int16_t>(text_width(kLabelFont, bd.hi.view()));
            const int16_t sw = static_cast<int16_t>(text_width(kSmall, bd.set.view()));
            const int16_t sx = static_cast<int16_t>(x0 + (runlay::kRightW - sw) / 2);
            kit::TextRun runs[3];
            int n = 0;
            if (!bd.lo.empty()) runs[n++] = {x0, runlay::kBoundY, &kLabelFont, bd.lo.view(), lo_ink};
            if (!bd.set.empty()) runs[n++] = {sx, runlay::kSetY, &kSmall, bd.set.view(), kText};
            if (!bd.hi.empty()) runs[n++] = {static_cast<int16_t>(x1 - hw), runlay::kBoundY, &kLabelFont, bd.hi.view(), hi_ink};
            kit::paint_texts(c, kit::Box{x0, runlay::kSetY, runlay::kRightW, kSmall.height}, runs, n, kBg);
            const auto leader = [&](int a, int end) {
                if (end - a < 2) return;
                const Rect nr = gfx_native_rect(c, static_cast<int16_t>(a), static_cast<int16_t>(runlay::kSetY + kSmall.ascent - 4),
                                                static_cast<int16_t>(end - a), 1);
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
        StrBuf<16> err;
        uint16_t eink = kFaint;
        if (band && pb.centred && lv.target_mv > 0) {
            if (judged) {
                runview::put_err(err, vbus - static_cast<int>(lv.target_mv));
                eink = side ? kError : kOk;
            } else {
                err.put("\xce\x94");
            }
        }
        StrBuf<24> line;
        const int cells = static_cast<int>(text_cells(err.view())), pad = runlay::kErrCells - cells;
        for (int k = 0; k < pad / 2; ++k) line.put_char(' ');
        line.put(err.view());
        for (int k = 0; k < pad - pad / 2; ++k) line.put_char(' ');
        put_cell(c, kSmall, static_cast<int16_t>(runlay::kRightX + (runlay::kRightW - runlay::kErrCells * kSmall.adv) / 2), runlay::kErrY,
                 runlay::kErrCells, Align::Left, sig_[6], line.view(), eink, runlay::kErrCells * cell16, b);
    }

    // 6. Ladder (left column).
    {
        const uint32_t lk = mix_u32(mix_u32(lv.target_mv, static_cast<uint32_t>(lv.kind) | (static_cast<uint32_t>(lv.band_lo) << 8)),
                                    lv.band_hi) | 1u;
        if (lk != lad_key_) {
            lad_key_ = lk;
            const runview::Scale sc = ladder_scale_of(lv, pb);
            kit::LadderModel m{};
            m.lo_mv = sc.lo_mv;
            m.hi_mv = sc.hi_mv;
            if (pb.hi >= pb.lo) {
                m.band_lo = pb.lo;
                m.band_hi = pb.hi;
            }
            m.dec = (lv.kind == sc::Engine::Point::Kind::Pps && lv.target_mv % 100 != 0) ? 2 : 1;
            if (lv.target_mv > 0) {
                m.mv[0] = lv.target_mv;
                m.ink[0] = kFocus;
                m.n = 1;
            }
            ladder_.set(m);
        }
        ladder_.needle(vbus, out_of_band ? kError : kVolt);
        const int room = b.left();
        if (room > 0) {
            const int px = ladder_.paint(room);
            if (pbg) pbg->spent += px;
            b.spent += px;
        }
        if (pbg && ladder_.pending()) pbg->defer();
    }

    // 7. Live check chips + run tally in bottom-right ResultGrid.
    {
        const int ds = grid_.sync_dots();
        if (pbg) pbg->spent += ds;
        b.spent += ds;
        grid_.set_count(3);
        const int room = b.left();
        const int drawn = room > 0 ? grid_.draw_some(room, -1, pbg && b.spent != 0) : 0;
        if (pbg) {
            pbg->spent += drawn;
            if (grid_.pending()) pbg->defer();
        }
        b.spent += drawn;
    }
}

void PdSpecPage::paint_results() {
    const Surface &c = ctx_.content;
    if (!laid_) {
        if (!ctx_.blank) gfx_fill(c, 0, kit::kBelowBar, c.w, static_cast<int16_t>(kFooterY - kit::kBelowBar), kBg);
        const kit::Verdict kinds[4] = {kit::Verdict::Pass, kit::Verdict::Noted, kit::Verdict::Fail, kit::Verdict::Skip};
        const unsigned n4[4] = {tally_[0], tally_note_, tally_[1], tally_[2]};
        constexpr char kLetters4[4] = {'P', 'N', 'F', 'S'};
        const uint16_t ink4[4] = {kOk, kCaution, kError, kDim};
        const int cols = tally_note_ ? 4 : 3, pitch = c.w / cols;
        for (int i = 0; i < cols; ++i) {
            const int k = tally_note_ || i < 1 ? i : i + 1;
            const int16_t x = static_cast<int16_t>(i * pitch);
            if (i) gfx_fill(c, static_cast<int16_t>(x - 1), 0, 1, runlay::kResBandH, kRule);
            kit::draw_verdict(c, static_cast<int16_t>(x + 2), 6, 12, 12, kinds[k], {}, kBg);
            StrBuf<12> t;
            t.put_u32(n4[k]).put_char(kLetters4[k]);
            gfx_text(c, kSmall, static_cast<int16_t>(x + 16), 4, t.view(), n4[k] ? ink4[k] : kDim, kBg);
        }
        gfx_fill(c, 0, runlay::kResBandH, c.w, 1, kRule);
        gfx_fill(c, 0, runlay::kResRule2Y, c.w, 2, kRule);
        grid_.init(c, runlay::kResGridY, kFooterY, result_row_fn, this);
        grid_.pin_heading(true);
        grid_.set_first(0);
        res_sig_ = 0;
        laid_ = true;
    }
    const sc::Engine *e = session().engine();
    const uint16_t score = e ? e->score() : 0u;
    const sc::Cable cab = e ? e->cable() : sc::Cable{};
    const auto st = static_cast<sc::Stop>(res_stop_);
    const bool fault = st != sc::Stop::Done && st != sc::Stop::Cancelled && st != sc::Stop::None;
    const uint32_t sig = mix_u32(mix_u32(score, res_secs_), (uint32_t(res_stop_) << 16) ^ (uint32_t(tally_[1] > 0) << 15) ^ cab.id ^ cab.epr()) | 1u;
    if (sig != res_sig_) {
        res_sig_ = sig;
        const uint16_t ink = fault || tally_[1] ? kError : st == sc::Stop::Cancelled ? kCaution : kOk;
        StrBuf<32> s;
        s.put(fault ? K2_P("STOP") : tally_[1] ? K2_P("FAIL") : st == sc::Stop::Cancelled ? K2_P("STOP") : K2_P("PASS")).put("  ");
        s.put_u32(score).put("pt  ");
        runview::put_clock(s, res_secs_);
        const char *cstr = (cab.id == sc::kCableUnset || cab.unread()) ? nullptr : cab.epr() ? "EPR" : cab.a5() ? "5A" : "3A";
        if (cstr && static_cast<int>(s.view().size()) + 2 + static_cast<int>(std::string_view(cstr).size()) <= kResSumChars)
            s.put("  ").put(cstr);
        kit::text_cell(c, kSmall, 6, runlay::kResBestY, kResSumChars, kit::CellAlign::Left, false, s.view(), ink);
    }
    grid_.set_count(kGridRows);
    grid_.show(res_sel_);
    grid_.draw();
}

void PdSpecPage::update(uint32_t now_ms) {
    // The session decides Running and Waiting: a run started elsewhere (the remote, the shell) shows here, and its end opens the result.
    const PdSpecSession &ss = session();
    if (ss.list_held()) {
        if (stage_ != Stage::Warning) go(Stage::Warning);
    } else if (stage_ == Stage::Warning && !ss.running() && !ss.waiting()) {   // cancelled elsewhere (the shell, the inline guard)
        go(Stage::Review);
    } else if (ss.running() && stage_ != Stage::Running) {
        go(Stage::Running);
    } else if (ss.waiting() && !ss.running() && stage_ != Stage::Waiting) {
        go(Stage::Waiting);
    } else if (stage_ == Stage::Running && !ss.running()) {
        if (ss.result_ready()) {
            count();
            go(Stage::Results);
        } else {
            go(Stage::Review);
        }
    } else if (stage_ == Stage::Waiting && !ss.waiting() && !ss.running()) {   // the wait gave up
        const auto r = static_cast<std::size_t>(ss.last_start());
        if (r != 0 && r < std::size(kRefusal)) say(kRefusal[r], kCaution);
        go(Stage::Review);
    }
    if (confirm_until_ != 0 && static_cast<int32_t>(now_ms - confirm_until_) >= 0) confirm_until_ = 0;   // the window ran out
    title_badge(false);
    switch (stage_) {
    case Stage::Review: paint_review(now_ms); break;
    case Stage::Waiting: paint_waiting(now_ms); break;
    case Stage::Running: paint_running(now_ms); break;
    case Stage::Results: paint_results(); break;
    case Stage::Detail: break;   // retired (the remote's stage numbers keep the slot)
    case Stage::Warning: paint_warning(); break;
    }
    compose_footer(now_ms);
    if (foot_tone_ != FooterTone::Info) {
        draw_footer_cached(ctx_.content, foot_tone_, foot_text_.view(), foot_);
        foot_shown_ = true;
    } else if (foot_shown_) {   // the line ended: lay the stage again over where it was
        foot_shown_ = false;
        foot_.invalidate();
        laid_ = false;
    }
}

// ---- input --------------------------------------------------------------------------------------------------------------------------

bool PdSpecPage::on_review(Event e) {
    PdSpecSession &ss = session();
    if (e.button != Button::Ok) {
        // Kit rule (ActionCell): any other key only disarms; BACK with nothing armed leaves (the Ui pops the page).
        const bool armed = confirm_until_ != 0 && static_cast<int32_t>(ctx_.now - confirm_until_) < 0;
        confirm_until_ = 0;
        // Plus moves the focus down to "Last result", Minus back up to START (no row: neither key does anything).
        bool moved = false;
        if (last_no_ != 0 && e.button != Button::Back && (e.button == Button::Plus) != last_focus_) {
            last_focus_ = e.button == Button::Plus;
            moved = true;
        }
        return armed || moved;
    }
    if (confirm_until_ != 0 && static_cast<int32_t>(ctx_.now - confirm_until_) < 0) {
        confirm_until_ = 0;
        start_run();
    } else if (const char *busy = ss.busy_reason()) {
        say(busy, kCaution);                    // refuse before the arm: nothing to confirm
    } else {
        confirm_until_ = ctx_.now + Ui::kConfirmWindowMs;
        if (confirm_until_ == 0) confirm_until_ = 1;
        note_.clear();
        note_until_ = 0;
    }
    return true;
}

bool PdSpecPage::on_results(Event e) {
    switch (e.button) {
    case Button::Back:
        ctx_.keep.pdspec.closed_run = session().run_no();
        go(Stage::Review);
        return true;
    case Button::Minus:
        if (res_sel_ > 0) res_sel_--;
        return true;
    case Button::Plus:
        if (res_sel_ + 1 < kGridRows) res_sel_++;
        return true;
    case Button::Ok: {   // the check's value and limit, over the counter strip; the Claim row: the first rule missed
        if (res_sel_ == 0) {
            std::array<specsec::Cell, specsec::kToolCaps> caps{};
            for (std::size_t i = 0; i < caps.size(); i++) caps[i] = cell_at(static_cast<int>(i));
            StrBuf<48> s;
            const FooterTone tone = spectext::claim_toast(claim_, caps.data(), s);
            ctx_.toast.show(tone, s.view(), ctx_.now, kToastDefaultMs, true);
            return true;
        }
        const int t = spectext::view_tool(res_sel_ - 1);
        const int check_id = static_cast<int>(specsec::kToolOrder[static_cast<std::size_t>(t)]);
        const specsec::Cell cell = cell_at(t);
        const unsigned nf = fails_at(t);
        StrBuf<64> s;
        FooterTone tone = spectext::check_toast(check_id, cell, s, nf);
        if (cell.verdict() == sc::Verdict::Unverified && !spectext::is_order(check_id) && cell.detailed()) {
            const sc::CheckDef &d = sc::kDefs[static_cast<std::size_t>(check_id)];
            s.clear();
            spectext::put_value(s, d.unit, specsec::dequantize(d.unit, cell.value));
            const std::size_t bare = s.size();
            s.put(K2_P(" (K2 "));
            spectext::put_limit(s, d, cell);
            s.put_char(')');
            if (s.size() > static_cast<std::size_t>(kToastCells)) {
                s.truncate(bare);
                s.put(K2_P(" (K2 lim)"));
            }
            tone = FooterTone::Info;
        }
        if (cell.measured() && cell.detailed() && (nf > 0 || cell.verdict() == sc::Verdict::Unverified)) {
            StrBuf<32> w;
            if (spectext::put_where(check_id, cell.a, cell.b, w)) {
                if (static_cast<std::size_t>(s.size()) + 2 + static_cast<std::size_t>(w.size()) <= static_cast<std::size_t>(kToastCells)) {
                    s.put(", ").put(w.view());
                } else if (nf > 0) {
                    const sc::CheckDef &d = sc::kDefs[static_cast<std::size_t>(check_id)];
                    StrBuf<48> compact;
                    if (spectext::is_order(check_id)) {
                        spectext::put_word(compact, check_id, cell.value, cell.b, cell.lo);
                    } else {
                        spectext::put_value(compact, d.unit, specsec::dequantize(d.unit, cell.value));
                    }
                    compact.put(", ").put(w.view());
                    if (compact.size() <= static_cast<std::size_t>(kToastCells)) {
                        s.clear();
                        s.put(compact.view());
                    }
                }
            }
        }
        ctx_.toast.show(tone, s.view(), ctx_.now, kToastDefaultMs, true);
        return true;
    }
    }
    return false;
}

void PdSpecPage::warn_row_fn(void *, int index, bool, kit::RowSpec &out) {
    out.text = index == 0 ? K2_PSV("Start anyway") : K2_PSV("Cancel");
    if (index == 0) out.text_color = kCaution;
}

// The charger test's "List changed" warning: the alert band, power now against the card's last run, the first changed PDO, the two choices.
void PdSpecPage::paint_warning() {
    const Surface &c = ctx_.content;
    if (!laid_) {
        if (ctx_.budget && !ctx_.budget->admit(static_cast<int>(c.w) * 44 + 1200, true)) return;
        const report_card::ListWarn &w = session().list_warning();
        char head[report_card::kWarnChars + 1], pair[report_card::kWarnBytes + 1];
        if (!ctx_.blank) gfx_fill(c, 0, kit::kBelowBar, c.w, static_cast<int16_t>(kFooterY - kit::kBelowBar), kBg);
        foot_.invalidate();   // the fill covers the footer's place
        kit::draw_alert_band(c, kit::kBodyY, false, K2_PSV("List changed"));
        gfx_text(c, kSmall, 6, runlay::kRefuseRowsY - 46, std::string_view(head, report_card::warn_head(w, head, sizeof head)), kText, kBg);
        gfx_text(c, kSmall, 6, runlay::kRefuseRowsY - 26, std::string_view(pair, report_card::warn_pair(w, pair, sizeof pair)), kText, kBg);
        gfx_text(c, kSmall, 6, runlay::kRefuseRowsY - 6, K2_PSV("Other port in use?"), kDim, kBg);   // the hint: a line of the band, not a pill
        ctx_.rows.init(c, runlay::kListWarnRowsY, &PdSpecPage::warn_row_fn, this);
        ctx_.rows.restart();
        ctx_.rows.invalidate();
        laid_ = true;
    }
    ctx_.rows.set_count(2);
    ctx_.rows.select(res_sel_);
    ctx_.rows.draw(ctx_.now, ctx_.budget);
}

bool PdSpecPage::on_warning(Event e) {
    PdSpecSession &ss = session();
    switch (e.button) {
    case Button::Minus:
        if (res_sel_ > 0) res_sel_--;
        return true;
    case Button::Plus:
        if (res_sel_ < 1) res_sel_++;
        return true;
    case Button::Back:
        ss.list_abort();               // Rd back, nothing started
        go(Stage::Review);
        return true;
    case Button::Ok:
        if (res_sel_ != 0) {
            ss.list_abort();
            go(Stage::Review);
        } else {
            ss.list_continue(ctx_.now); // Start anyway: the run, or the wait for the charger
            if (ss.running()) go(Stage::Running);
            else if (ss.waiting()) go(Stage::Waiting);
            else go(Stage::Review);     // it did not start: update() names the refusal
        }
        return true;
    }
    return false;
}

// Long OK on Results: the run as a PD Spec QR record (the Share view opens on top).
bool PdSpecPage::share() {
    std::span<std::uint8_t> buf = ctx_.ui->share_lend();   // the page arena's tail: a dense run opens as a two-part link
    if (buf.empty()) buf = ctx_.ui->share_buffer();         // never (ui.hpp static_assert): one code, or no matrix
    const std::size_t len = session().share_record(buf);
    if (len == 0) {
        ctx_.ui->share_release();
        say(kNoShare, kCaution);
        return true;
    }
    if (!ctx_.ui->open_share(qrshare::Type::PdSpec, qrshare::kSchemaPdSpec, "PD Spec", len, ctx_.now))   // k2-plain: share title is memcpy'd
        say(kShareBusy, kCaution);   // a release still running (push_menu refuses every menu then)
    return true;
}

bool PdSpecPage::on_event(Event e) {
    if (stage_ == Stage::Results && e.button == Button::Ok && e.press == Press::Long) return share();
    if (e.press != Press::Short) return false;
    bool used = false;
    switch (stage_) {
    case Stage::Review:
        if (e.button == Button::Ok && last_focus_ && last_no_ != 0) return open_last();   // the Cards page took over: no repaint here
        used = on_review(e);
        break;
    case Stage::Waiting:
        if (e.button == Button::Back) {
            session().wait_abort();   // the Rd goes back; nothing started
            go(Stage::Review);
            used = true;
        } else {
            used = e.button == Button::Ok;
        }
        break;
    case Stage::Running:
        if (e.button == Button::Back) {
            session().cancel();       // the run releases to 5 V first; its end opens Results
            used = true;
        } else {
            used = e.button == Button::Ok;
        }
        break;
    case Stage::Results: used = on_results(e); break;
    case Stage::Detail: break;
    case Stage::Warning: used = on_warning(e); break;
    }
    if (used) update(ctx_.now);
    return used;
}

Strip PdSpecPage::labels() const {
    Strip l = base_labels();
    switch (stage_) {
    case Stage::Review:
        if (last_no_ != 0) l = list_strip(l, last_focus_ ? 1 : 0, 2);   // START, then "Last result"
        else l[Button::Minus] = l[Button::Plus] = sl::None;
        l[Button::Ok] = last_focus_ && last_no_ != 0 ? sl::Open : confirm_until_ != 0 ? sl::Confirm : sl::Start;
        break;
    case Stage::Waiting:
    case Stage::Running:
        l[Button::Back] = sl::Stop;
        l[Button::Minus] = l[Button::Plus] = l[Button::Ok] = sl::None;
        break;
    case Stage::Results:
        l = list_strip(l, res_sel_, kGridRows);
        l[Button::Ok] = sl::ViewShare;   // OK toasts the value and limit, Long OK the share (held OK reads "Share")
        break;
    case Stage::Detail: break;
    case Stage::Warning:
        l = list_strip(l, res_sel_, 2);
        l[Button::Ok] = res_sel_ == 0 ? sl::Start : sl::Cancel;
        break;
    }
    return l;
}

}  // namespace k2
