// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools -> PD Spec (see ui_pdspec_page.hpp). Kit parts only: KvTable, ActionCell, ProgressBar, hero, verdict cells, ResultGrid.
#include "k2/ui/ui_pdspec_page.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>

#include "k2/chargertest/report_card_hw.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/pd_ccmode.hpp"
#include "k2/ui/charger_line.hpp"
#include "k2/ui/run_layout.hpp"
#include "k2/ui/pd_spec_session.hpp"
#include "k2/ui/spec_row.hpp"
#include "k2/ui/spec_text.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_cards.hpp"
#include "k2/ui/ui_elem.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/ui_widgets.hpp"

namespace k2 {

namespace {

namespace sc = pdspec;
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
constexpr const char *kRefusal[] = {"", K2_P("Another tool holds port"), K2_P("No PD source"), K2_P("Load inline: unplug it"), K2_P("K2 powered by charger"), K2_P("No power meter"), K2_P("Already running"), K2_P("Bad source list: retry")};
static_assert(std::size(kRefusal) == static_cast<std::size_t>(sc::StartResult::BadCaps) + 1, "one refusal per StartResult");
static_assert(all_fit_p(kRefusal, kSmallAdvPx, kFooterTextPx), "a refusal is wider than the footer line");

// sc::Stop as the Results footer (font 16).
constexpr const char *kStopFoot[] = {K2_P("Not finished"),           "Done",                      K2_P("Stopped"),
                                     K2_P("Stopped: VBUS too high"), K2_P("Stopped: load on output"),  K2_P("Stopped: needs a replug"),
                                     K2_P("Stopped: step stuck"),    K2_P("Stopped: PD contract lost"), K2_P("Stopped: link inline"),
                                     K2_P("Stopped: time cap"),      K2_P("Stopped: list changed")};
static_assert(std::size(kStopFoot) == static_cast<std::size_t>(sc::Stop::CapsChanged) + 1, "one footer per Stop");
static_assert(all_fit_p(kStopFoot, kSmallAdvPx, kFooterTextPx), "a stop footer is wider than the footer line");
constexpr const char *kNotSaved = K2_P("Not saved to card");
constexpr const char *kNoShare = K2_P("Too big to share");
constexpr const char *kListFoot = K2_P("Other port in use?");
static_assert(fits_px_p(kSmallAdvPx, kListFoot, kFooterTextPx), "the list-warning footer is wider than the footer line");
static_assert(report_card::kWarnChars * kSmallAdvPx + 6 <= 208, "a warning line is wider than the body");
static_assert(fits_px_p(kSmallAdvPx, kNoShare, kFooterTextPx), "the share footer is wider than the footer line");
static_assert(fits_px_p(kSmallAdvPx, kNotSaved, kFooterTextPx), "the save footer is wider than the footer line");

// Waiting: the checklist (as the charger test's) and the title.
constexpr const char *kWaitTitle = K2_P("Waiting for charger");
constexpr const char *kChecks[] = {K2_P("Rd presented"), K2_P("VBUS up"), K2_P("Source caps")};
static_assert(fits_px_p(kSmallAdvPx, kWaitTitle, 196) && all_fit_p(kChecks, kSmallAdvPx, 208 - 28 - 4), "a Waiting line is too wide");
constexpr int16_t kWaitTitleY = 4, kWaitBarY = 24, kWaitLabelY = 34, kWaitHeroY = 30, kWaitRuleY = 84, kWaitRowY = 86;

// Running: family, item n/N and the clock over a bar; the three counters; VBUS at 48 px with a word; the item's min / max / time.
constexpr const char *kFamNames[] = {K2_P("Fixed steps"), K2_P("PPS and AVS"), K2_P("PPS keep-alive"), K2_P("EPR keep-alive"), K2_P("Hard Reset"), K2_P("Detach")};
static_assert(std::size(kFamNames) == 6, "one name per family");
static_assert(all_fit_p(kFamNames, kSmallAdvPx, 14 * 8), "a family name is wider than its cell");
constexpr int16_t kRunNameX = 6, kRunItemX = 120, kRunClockX = 164, kRunY = 4, kRunBarY = 24;
constexpr int16_t kRunTallyY = 30, kRunRuleY = 54, kRunLabelY = 60, kRunWordY = 76, kRunHeroY = 58, kRunHeroX = 186, kRunKvRuleY = 108;
constexpr const char *kTallyWords[] = {"P", "F", "S"};   // "25P 2F 18S": the number right against its letter cell (skip = S, as on the cards)
constexpr int16_t kTallyW = 69, kTallyNumX = 2, kTallyCellX = 20, kTallyCellW = 16, kTallyCellH = 20;
static_assert(3 * kTallyW <= 208, "the counters fit across 208 px");
static_assert(all_fit_p(kTallyWords, kLabelAdv, kTallyCellW - 4), "a counter word is wider than its cell");
constexpr kit::KvLayout kRunKv{kRunKvRuleY + 2, kit::kRowH, 6, nullptr, nullptr, 110, 12, Align::Right};
constexpr const char *kRunKeys[] = {"Min", "Max", K2_P("In item")};
constexpr int kRunKvRows = static_cast<int>(std::size(kRunKeys));
static_assert(all_fit_p(kRunKeys, kSmallAdvPx, 110 - 6 - 4), "a Running key runs into its value");
constexpr uint32_t kHeroMs = 250;   // digits at most 4 times a second
constexpr int kUnbounded = 1 << 30;
// The words under VBUS for the families whose answer is VBUS itself (font 12, at most 9 characters).
constexpr const char *kWords[] = {K2_P("no HR"), "HR", K2_P("VBUS on"), K2_P("VBUS off")};
static_assert(all_fit_p(kWords, kLabelAdv, 9 * static_cast<int>(kLabelAdv)), "a VBUS word is too wide");
constexpr int32_t kHrMv = 2000, kOffMv = 800;

// Results: the three counters (the Running band's look), then the grid.
constexpr int16_t kResTallyY = 2, kResRuleY = 26, kResGridY = 28;

// Detail: the verdict band, then four rows (Worst, Limit, Count, At: spectext's rows 1, 2, 3, 5).
constexpr kit::KvLayout kDetailKv{42, kit::kRowH, 6, nullptr, nullptr, 70, 17, Align::Left};
constexpr const char *kDetailKeys[] = {K2_P("Worst"), K2_P("Limit"), K2_P("Count"), "At"};
constexpr int kDetailRows = static_cast<int>(std::size(kDetailKeys));
constexpr int kDetailRowOf[kDetailRows] = {1, 2, 3, 5};
static_assert(all_fit_p(kDetailKeys, kSmallAdvPx, 70 - 6 - 4), "a Detail key runs into the value column");
constexpr const char *kBandWords[] = {K2_P("PENDING"), "PASS", "FAIL", "SKIP", "NOTE"};   // by BandWord
enum BandWord : uint8_t { kWPending, kWPass, kWFail, kWSkip, kWNote };

constexpr uint32_t kNoteMs = 2500;

struct Budget {
    int cap;
    int spent = 0;
    bool admit(int px) {
        if (px <= cap - spent) { spent += px; return true; }
        return false;
    }
};

[[gnu::noinline]] void put_cell_raw(const Surface &c, const Font &f, int16_t x, int16_t y, uint8_t chars, Align align, std::string_view text,
                                    uint16_t color K2_TRUNC_DECL) {
    char dec[24];
    text = strpack::unpack(text, dec);   // the copy tables are packed text; a cell paints plain characters
    const int16_t bw = static_cast<int16_t>(chars * f.adv);
    if (text.size() > chars) K2_TRUNC_NOTE(trunc::Kind::Cut, text, bw);
    const std::size_t len = text.size() < chars ? text.size() : chars;
    const int16_t tw = static_cast<int16_t>(len * f.adv);
    const std::string_view shown = text.substr(0, len);
    if (align == Align::Right) {
        if (tw < bw) gfx_fill(c, x, y, static_cast<int16_t>(bw - tw), f.height, kBg);
        gfx_text(c, f, static_cast<int16_t>(x + bw - tw), y, shown, color, kBg, 0 K2_TRUNC_ARG);
    } else {
        gfx_text(c, f, x, y, shown, color, kBg, 0 K2_TRUNC_ARG);
        if (tw < bw) gfx_fill(c, static_cast<int16_t>(x + tw), y, static_cast<int16_t>(bw - tw), f.height, kBg);
    }
}

// A cached text cell under a paint budget: it repaints only when its text or colour changed and the budget admits its box.
[[gnu::noinline]] void put_cell(const Surface &c, const Font &f, int16_t x, int16_t y, uint8_t chars, Align align, uint32_t &sig,
                                std::string_view text, uint16_t color, int box_px, Budget &b K2_TRUNC_DECL) {
    const uint32_t h = mix_u32(mix(text), color) | 1u;
    if (h == sig || !b.admit(box_px)) return;
    sig = h;
    put_cell_raw(c, f, x, y, chars, align, text, color K2_TRUNC_ARG);
}

// The verdict band of the detail page (y2..37): the fill and glyph, the word (font 24) and the check's label on the right.
void draw_band(const Surface &c, kit::Verdict v, std::string_view word, std::string_view right) {
    const auto vs = kit::verdict_style(v);
    const uint16_t fill = vs.filled ? vs.fill : kSurface;
    gfx_fill(c, 0, 2, c.w, 36, fill);
    kit::draw_verdict(c, 6, 10, 20, 20, v, {}, fill);
    gfx_text(c, kMid, 32, 8, word, vs.ink, fill);
    const uint16_t ink = vs.ink == kDim || vs.ink == kFaint ? kText : vs.ink;
    gfx_text(c, kSmall, static_cast<int16_t>(c.w - 6 - static_cast<int>(right.size()) * kSmallAdvPx), 12, right, ink, fill);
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
    for (uint32_t &s : sig_) s = 0;
    action_.invalidate();
    prog_.invalidate();
    grid_.invalidate();
    foot_.invalidate();
    clock_s_ = 0xFFFFFFFF;
    hero_ms_ = 0;
}

void PdSpecPage::go(Stage s) {
    stage_ = s;
    laid_ = false;
    confirm_until_ = 0;
    if (s == Stage::Results || s == Stage::Warning) res_sel_ = 0;
    if (s == Stage::Running || s == Stage::Waiting) {
        item_fam_ = item_no_ = 0xFF;
        clock_s_ = 0xFFFFFFFF;
        hero_ms_ = 0;
    }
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

// The counters as PdSpecSession::status() counts them (a pending or unverified check is in none).
void PdSpecPage::count() {
    tally_ = {};
    for (int i = 0; i < kRows; i++) {
        switch (cell_at(i).verdict()) {
        case sc::Verdict::Pass: tally_[0]++; break;
        case sc::Verdict::Fail: tally_[1]++; break;
        case sc::Verdict::Skip: tally_[2]++; break;
        default: break;
        }
    }
    const sc::Engine *e = session().engine();
    res_stop_ = e ? static_cast<uint8_t>(e->stop()) : 0;
}

// Running: what VBUS did in the item in flight.
void PdSpecPage::track(uint32_t now_ms) {
    const sc::Engine *e = session().engine();
    if (!e) return;
    const auto fam = static_cast<uint8_t>(e->family());
    const int32_t mv = std::max<int32_t>(0, ctx_.vbus_fast_mv);
    if (fam != item_fam_ || e->item() != item_no_) {
        item_fam_ = fam;
        item_no_ = e->item();
        item_t0_ = now_ms;
        vmin_ = vmax_ = mv;
        return;
    }
    vmin_ = std::min(vmin_, mv);
    vmax_ = std::max(vmax_, mv);
}

// ---- rows ---------------------------------------------------------------------------------------------------------------------------

void PdSpecPage::result_row(int i, kit::ResultRowSpec &out) { spectext::tool_row(i, cell_at(i), i == res_sel_, row_text_, out, fails_at(i)); }

void PdSpecPage::result_row_fn(void *ctx, int index, kit::ResultRowSpec &out) { static_cast<PdSpecPage *>(ctx)->result_row(index, out); }

// ---- footer -------------------------------------------------------------------------------------------------------------------------

void PdSpecPage::say(std::string_view text, uint16_t color) {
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
    if (stage_ == Stage::Warning) {
        foot_tone_ = FooterTone::Caution;
        foot_text_.put(kListFoot);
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
[[gnu::noinline]] static bool last_title_of(uint16_t no, StrBuf<24> &out) {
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
    StrBuf<24> name;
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
    out.note = self->last_name_.view();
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
        const int32_t left = std::max<int32_t>(0, static_cast<int32_t>(confirm_until_ - now_ms));
        const int permille = std::clamp<int>(left * 1000 / static_cast<int32_t>(Ui::kConfirmWindowMs), 0, 1000);
        StrBuf<24> sub;
        sub.put(K2_P("closes in ")).put_u32(static_cast<uint32_t>((left + 999) / 1000)).put_char('s');
        action_.draw_armed(K2_P("CONFIRM"), sub.view(), permille);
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

void PdSpecPage::paint_running(uint32_t now_ms) {
    const Surface &c = ctx_.content;
    if (!laid_) {
        if (!ctx_.blank) gfx_fill(c, 0, kit::kBelowBar, c.w, static_cast<int16_t>(kFooterY - kit::kBelowBar), kBg);
        prog_.init(c, 6, kRunBarY, static_cast<int16_t>(c.w - 12));
        constexpr kit::Verdict kLook[3] = {kit::Verdict::Pass, kit::Verdict::Fail, kit::Verdict::Skip};
        for (int i = 0; i < 3; i++)
            kit::draw_verdict(c, static_cast<int16_t>(i * kTallyW + kTallyCellX), static_cast<int16_t>(kRunTallyY + 2), kTallyCellW, kTallyCellH,
                              kLook[i], kTallyWords[i], kBg);
        gfx_fill(c, 0, kRunRuleY, c.w, 2, kRule);
        gfx_text(c, kLabelFont, 6, kRunLabelY, "VBUS", kDim, kBg);
        gfx_fill(c, 0, kRunKvRuleY, c.w, 2, kRule);
        kit::kv_static(c, kRunKv, kRunKeys, kRunKvRows);
        for (uint32_t &s : sig_) s = 0;
        hero_.invalidate();
        hero_ms_ = 0;
        clock_s_ = 0xFFFFFFFF;
        laid_ = true;
    }
    const PdSpecSession &ss = session();
    const sc::Engine *e = ss.engine();
    track(now_ms);
    count();
    Budget b{kRunBudgetPx};
    const int cell16 = kSmall.adv * kSmall.height;

    // VBUS first: the walk-by value.
    paint_hero(kRunHeroY, now_ms, b.spent, b.cap);

    // The clock, once a second.
    const uint32_t secs = (e ? e->elapsed_ms(now_ms) : 0u) / 1000u;
    if (secs != clock_s_) {
        StrBuf<8> t;
        t.put_u32(std::min<uint32_t>(secs / 60u, 99u)).put_char(':');
        if (secs % 60u < 10u) t.put_char('0');
        t.put_u32(secs % 60u);
        if (b.admit(5 * cell16)) {
            put_cell_raw(c, kSmall, kRunClockX, kRunY, 5, Align::Right, t.view(), kText);
            clock_s_ = secs;
        }
    }

    // The bar: families done plus the share of this one's items.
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

    // Family and item.
    put_cell(c, kSmall, kRunNameX, kRunY, 14, Align::Left, sig_[0],
             e ? kFamNames[std::min<std::size_t>(static_cast<std::size_t>(e->family()), std::size(kFamNames) - 1)] : "", kText, 14 * cell16, b);
    StrBuf<8> t;
    if (e && e->items()) t.put_u32(std::min<uint32_t>(e->item() + 1u, e->items())).put_char('/').put_u32(e->items());
    put_cell(c, kSmall, kRunItemX, kRunY, 5, Align::Right, sig_[1], t.view(), kText, 5 * cell16, b);

    // The counters.
    for (int i = 0; i < 3; i++) {
        StrBuf<4> n;
        n.put_u32(tally_[static_cast<std::size_t>(i)]);
        put_cell(c, kSmall, static_cast<int16_t>(i * kTallyW + kTallyNumX), static_cast<int16_t>(kRunTallyY + 4), 2, Align::Right,
                 sig_[static_cast<std::size_t>(2 + i)], n.view(), kText, 2 * cell16, b);
    }

    // The word under VBUS: what the keep-alive and the reset families wait for.
    std::string_view word;
    if (e) {
        const int32_t mv = std::max<int32_t>(0, ctx_.vbus_fast_mv);
        switch (e->family()) {
        case sc::Family::PpsKeepAlive:
        case sc::Family::EprKeepAlive: word = mv < kHrMv ? kWords[1] : kWords[0]; break;
        case sc::Family::HardReset:
        case sc::Family::Detach: word = mv < kOffMv ? kWords[3] : kWords[2]; break;
        default: break;
        }
    }
    put_cell(c, kLabelFont, 6, kRunWordY, 9, Align::Left, sig_[5], word, kText, 9 * kLabelFont.adv * kLabelFont.height, b);

    // The item's min, max and time.
    StrBuf<12> v;
    v.put_fixed(vmin_, 2).put_char('V');
    put_kv(kRunKv, 0, 6, v.view(), kVolt, 12 * cell16, b.spent, b.cap);
    v.clear();
    v.put_fixed(vmax_, 2).put_char('V');
    put_kv(kRunKv, 1, 7, v.view(), kVolt, 12 * cell16, b.spent, b.cap);
    v.clear();
    v.put_fixed(static_cast<int32_t>(std::min<uint32_t>((now_ms - item_t0_) / 100u, 99999u)), 1).put_char('s');
    put_kv(kRunKv, 2, 8, v.view(), kText, 12 * cell16, b.spent, b.cap);
}

void PdSpecPage::paint_results() {
    const Surface &c = ctx_.content;
    if (!laid_) {
        if (!ctx_.blank) gfx_fill(c, 0, kit::kBelowBar, c.w, static_cast<int16_t>(kFooterY - kit::kBelowBar), kBg);
        constexpr kit::Verdict kLook[3] = {kit::Verdict::Pass, kit::Verdict::Fail, kit::Verdict::Skip};
        for (int i = 0; i < 3; i++) {
            const int16_t x = static_cast<int16_t>(i * kTallyW);
            StrBuf<4> n;
            n.put_u32(tally_[static_cast<std::size_t>(i)]);
            gfx_text(c, kSmall, static_cast<int16_t>(x + kTallyNumX + (2 - static_cast<int>(n.view().size())) * kSmall.adv), static_cast<int16_t>(kResTallyY + 4), n.view(), kText, kBg);
            kit::draw_verdict(c, static_cast<int16_t>(x + kTallyCellX), static_cast<int16_t>(kResTallyY + 2), kTallyCellW, kTallyCellH, kLook[i],
                              kTallyWords[i], kBg);
        }
        gfx_fill(c, 0, kResRuleY, c.w, 2, kRule);
        grid_.init(c, kResGridY, kFooterY, result_row_fn, this);
        grid_.invalidate();
        laid_ = true;
    }
    grid_.set_count(kRows);
    grid_.show(res_sel_);
    grid_.draw();
}

void PdSpecPage::paint_detail() {
    const Surface &c = ctx_.content;
    const specsec::Cell cell = cell_at(res_sel_);
    const sc::Check chk = specsec::kToolOrder[static_cast<std::size_t>(res_sel_)];
    if (!laid_) {
        if (!ctx_.blank) gfx_fill(c, 0, kit::kBelowBar, c.w, static_cast<int16_t>(kFooterY - kit::kBelowBar), kBg);
        kit::Verdict v = kit::Verdict::Pending;
        BandWord w = kWPending;
        switch (cell.verdict()) {
        case sc::Verdict::Pass: v = kit::Verdict::Pass; w = kWPass; break;
        case sc::Verdict::Fail: v = kit::Verdict::Fail; w = kWFail; break;
        case sc::Verdict::Skip: v = kit::Verdict::Skip; w = kWSkip; break;
        case sc::Verdict::Unverified: v = kit::Verdict::Noted; w = kWNote; break;
        case sc::Verdict::Pending: break;
        }
        draw_band(c, v, kBandWords[w], spectext::label(chk));
        kit::kv_static(c, kDetailKv, kDetailKeys, kDetailRows);
        for (uint32_t &s : sig_) s = 0;
        laid_ = true;
    }
    int spent = 0;
    for (int i = 0; i < kDetailRows; i++) {
        StrBuf<24> s;
        uint16_t color = kText;
        spectext::detail_value(kDetailRowOf[i], static_cast<int>(chk), cell, s, color, fails_at(res_sel_));
        put_kv(kDetailKv, i, i, s.view(), color, 0, spent, kUnbounded);
    }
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
    case Stage::Detail: paint_detail(); break;
    case Stage::Warning: paint_warning(); break;
    }
    compose_footer(now_ms);
    if (stage_ == Stage::Warning && !foot_text_.view().empty()) {   // the rows repaint below the footer's place: a toast, as the charger test's
        if (!foot_shown_) {
            foot_shown_ = true;
            ctx_.toast.show(foot_tone_, foot_text_.view(), ctx_.now);
            if (ctx_.toast.erase_pending) {
                erase_toast(ctx_.content);
                ctx_.toast.erase_pending = false;
                ctx_.rows.invalidate();
            }
        }
    } else if (foot_tone_ == FooterTone::Caution || foot_tone_ == FooterTone::Error) {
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
        if (res_sel_ + 1 < kRows) res_sel_++;
        return true;
    case Button::Ok: {
        const int keep = res_sel_;
        go(Stage::Detail);
        res_sel_ = keep;
        return true;
    }
    }
    return false;
}

bool PdSpecPage::on_detail(Event e) {
    switch (e.button) {
    case Button::Back: {
        const int keep = res_sel_;
        go(Stage::Results);
        res_sel_ = keep;
        return true;
    }
    case Button::Minus:
        if (res_sel_ > 0) { res_sel_--; laid_ = false; }
        return true;
    case Button::Plus:
        if (res_sel_ + 1 < kRows) { res_sel_++; laid_ = false; }
        return true;
    case Button::Ok: return true;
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
        char head[report_card::kWarnChars + 1], pair[report_card::kWarnChars + 1];
        if (!ctx_.blank) gfx_fill(c, 0, kit::kBelowBar, c.w, static_cast<int16_t>(kFooterY - kit::kBelowBar), kBg);
        foot_.invalidate();   // the fill covers the footer's place
        kit::draw_alert_band(c, kit::kBodyY, false, K2_PSV("List changed"));
        gfx_text(c, kSmall, 6, runlay::kRefuseRowsY - 46, std::string_view(head, report_card::warn_head(w, head, sizeof head)), kText, kBg);
        gfx_text(c, kSmall, 6, runlay::kRefuseRowsY - 26, std::string_view(pair, report_card::warn_pair(w, pair, sizeof pair)), kText, kBg);
        ctx_.rows.init(c, runlay::kRefuseRowsY, &PdSpecPage::warn_row_fn, this);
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
    const std::size_t len = session().share_record(ctx_.ui->share_buffer());
    if (len == 0) { say(kNoShare, kCaution); return true; }
    ctx_.ui->open_share(qrshare::Type::PdSpec, qrshare::kSchemaPdSpec, "PD Spec", len, ctx_.now);   // k2-plain: share title is memcpy'd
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
    case Stage::Detail: used = on_detail(e); break;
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
        l = list_strip(l, res_sel_, kRows);
        l[Button::Ok] = sl::OpenShare;   // OK opens the Detail, Long OK the share (held OK reads "Share")
        break;
    case Stage::Detail:
        l = list_strip(l, res_sel_, kRows);
        l[Button::Ok] = sl::None;
        break;
    case Stage::Warning:
        l = list_strip(l, res_sel_, 2);
        l[Button::Ok] = res_sel_ == 0 ? sl::Start : sl::Cancel;
        break;
    }
    return l;
}

}  // namespace k2
