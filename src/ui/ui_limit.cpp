// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools > PD Limit: the overview of badge rows (the charger test's results grid: the kept voltages filled, the ones over the
// cut dim, an Off kind struck), edited in place (volts, then amps), and the Confirm view with the live-link second press. The
// numbers come from k2/ui/limit_rows.hpp, one forge of the draft, so they match the list the limiter would send.
#include <algorithm>

#include "k2/core/held.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/ui/limit_rows.hpp"
#include "k2/ui/text/tools.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui_style.hpp"

namespace k2 {

namespace {

using limrows::Tech;
namespace tx = text::tools;

std::span<const pd::Pdo> shown_pdos() {
    const pd::SourceCaps &c = held::shown_caps();
    if (!c.valid) return {};
    return {c.pdos.data(), std::min<std::size_t>(c.num_pdos, c.pdos.size())};
}

// Held offers (none live) read grey: a kept badge loses its green fill, so the screen never looks like a live list.
kit::Verdict verdict_of(limrows::Badge b) {
    switch (b) {
    case limrows::Badge::Kept: return held::showing_held() ? kit::Verdict::Stopped : kit::Verdict::Pass;
    case limrows::Badge::Over: return kit::Verdict::Pending;
    case limrows::Badge::Off:
    case limrows::Badge::Dropped: return kit::Verdict::Skip;
    case limrows::Badge::None: break;
    }
    return kit::Verdict::None;
}

uint32_t mix_cell(uint32_t k, const kit::ResultCell &c) {
    return mix(mix(mix_u32(k, static_cast<uint32_t>(c.verdict)), c.label), c.current);
}

// A limiter result toast, indexed by the result enum; no text = no toast, dwell 0 = the default.
struct LimToast {
    std::string_view msg;
    FooterTone tone;
    uint16_t dwell_ms;
};
void show_lim_toast(Toast &toast, const LimToast &t, uint32_t now) {
    if (!t.msg.empty()) toast.show(t.tone, t.msg, now, t.dwell_ms ? t.dwell_ms : kToastDefaultMs);
}

constexpr int16_t kHintH = 16, kSumH = 22, kTicketMaxH = 64, kOffTicketW = 80;

}  // namespace

bool ToolsPage::lim_caps() const { return held::shown_caps().valid; }

void ToolsPage::lim_inval() {
    for (uint32_t &s : seg_sig_) s = 0;
    act_sig_ = 0;
    lim_end_ = -1;
    go_.invalidate();
    off_.invalidate();
}

// The three kinds' rows from y (a Fixed list of more than five levels takes a continuation row). The row under the cursor
// lights its label strip; the volts edit outlines the cut (the highest kept badge), the amps edit every kept badge.
int16_t ToolsPage::lim_grid(int16_t y, bool overview) {
    const Surface &c = ctx_.content;
    const auto p = shown_pdos();
    const limrows::Offer o = limrows::offer_of(p);
    const limrows::Forged f = limrows::forge(p, draft_);
    for (int t = 0; t < limrows::kTechs; t++) {
        int seg = t == 0 ? 0 : t + 1;
        if (!overview && !limrows::offered(o, Tech(t))) {
            seg_sig_[seg] = 0;
            continue;
        }
        limrows::Row r;
        limrows::row_of(o, Tech(t), draft_, f, r);
        kit::ResultCell cells[limrows::kMaxCells];
        int last_kept = -1;
        for (int i = 0; i < r.n; i++) {
            cells[i] = {verdict_of(r.cells[i].badge), r.cells[i].label, r.cells[i].cur};
            if (r.cells[i].badge == limrows::Badge::Kept) last_kept = i;
        }
        const bool focus = overview && lrow_ == t;
        const Edit mark = focus ? edit_ : Edit::None;
        for (int k = 0; k < r.n; k += kit::kResultMaxCells) {
            const int n = std::min(int(r.n) - k, kit::kResultMaxCells);
            bool cur = false;
            for (int i = k; i < k + n; i++) cur = cur || !cells[i].current.empty();
            const bool section = t > 0 && k == 0;
            const int16_t h = static_cast<int16_t>((cur ? kit::kResultRowHCur : kit::kResultRowH) + (section ? kit::kResultSectionH : 0));
            uint32_t sig = mix_u32(mix_init(), static_cast<uint32_t>(y) | (uint32_t(h) << 10) | (uint32_t(focus) << 20) |
                                                   (uint32_t(mark) << 21) | (uint32_t(c.w) << 23));
            for (int i = k; i < k + n; i++) sig = mix_cell(sig, cells[i]);
            if (sig == 0) sig = 1;
            const int s = std::min(seg++, kLimSegs - 1);
            if (seg_sig_[s] != sig) {
                seg_sig_[s] = sig;
                kit::draw_result_row(c, y, h, k == 0 ? tx::kLimGridLabels[t] : std::string_view{}, cells + k, n, focus, section);
                const int16_t vy = static_cast<int16_t>(y + (section ? kit::kResultSectionH : 0));
                const int16_t vh = static_cast<int16_t>(cur ? 24 : h - 1 - (section ? kit::kResultSectionH : 0));
                for (int i = k; i < k + n; i++) {
                    const bool on = (mark == Edit::Volts && i == last_kept) ||
                                    (mark == Edit::Amps && r.cells[i].badge == limrows::Badge::Kept);
                    if (on) kit::draw_run_mark(c, kit::result_cell_rect(c, vy, vh, n, i - k), true);
                }
            }
            y = static_cast<int16_t>(y + h);
        }
    }
    return y;
}

void ToolsPage::lim_paint() {
    const Surface &c = ctx_.content;
    int16_t y = lim_grid(kit::kBodyY, view_ == View::Limit);
    const auto p = shown_pdos();
    const limrows::Offer o = limrows::offer_of(p);
    const limrows::Forged f = limrows::forge(p, draft_);
    char sum[limrows::kSummaryMax + 1]{};
    const std::string_view sv(sum, limrows::summary(o, f, view_ == View::Confirm, sum));
    if (view_ == View::Limit) {
        // Apply (the offer the draft leaves), then Reset link while no offers are known.
        const kit::ResultCell apply{kit::Verdict::Noted, sv, {}};
        const kit::ResultCell reset{kit::Verdict::Noted, tx::kLimRowReset, {}};
        const kit::ResultCell *rc[2] = {&apply, &reset};
        for (int i = 0; i < lim_rows() - 3; i++) {
            const int16_t h = kit::kResultRowH + kit::kResultSectionH;
            const bool focus = lrow_ == 3 + i;
            uint32_t sig = mix_cell(mix_u32(mix_init(), static_cast<uint32_t>(y) | (uint32_t(focus) << 10) | (uint32_t(c.w) << 12)), *rc[i]);
            if (seg_sig_[4 + i] != sig) {
                seg_sig_[4 + i] = sig;
                kit::draw_result_row(c, y, h, tx::kLimGridLabels[3 + i], rc[i], 1, focus, true);
            }
            y = static_cast<int16_t>(y + h);
        }
        // The hint under the grid: what the focused row or the edit does.
        std::string_view hint;
        char nb[pd::kLimNoteMax + 1];
        const bool kind = lrow_ < 3;
        const bool offered = kind && limrows::offered(o, Tech(lrow_));
        if (edit_ == Edit::Volts) hint = limrows::volt_at(o, Tech(lrow_), step_) < 0 ? tx::kLimHintOff : tx::kLimHintVolts;
        else if (edit_ == Edit::Amps) hint = tx::kLimHintAmps;
        else if (kind && !offered) hint = tx::kLimNoteNoOffer;
        else if (kind && lrow_ > 0 && lim_caps() && tech(lrow_).enabled && !(lrow_ == 1 ? f.pps : f.avs)) hint = tx::kLimHintCut;
        else if (lrow_ == 0) hint = std::string_view(nb, pd::lim_fixed_note(draft_.fixed, nb));
        else if (lrow_ == 1) hint = tx::kLimNotePps;
        else if (lrow_ == 2) hint = tx::kLimNoteAvs;
        else if (lrow_ == 3) hint = tx::kLimNoteApply;
        else hint = tx::kLimNoteReset;
        if (y + kHintH <= c.h) {
            const uint32_t sig = mix(mix_u32(mix_init(), static_cast<uint32_t>(y) | (uint32_t(c.w) << 12)), hint) | 1u;
            if (seg_sig_[6] != sig) {
                seg_sig_[6] = sig;
                gfx_fill(c, 0, y, c.w, kHintH, kBg);
                gfx_text(c, kLabelFont, 6, static_cast<int16_t>(y + 3), hint, kDim, kBg);
            }
            y = static_cast<int16_t>(y + kHintH);
        }
    } else {
        // Confirm: the offer and its peak, then CONFIRM (and OFF while a limit is armed) side by side.
        // A Fixed cut that drops an APDO asks which: the "Cut" row (OK changes it) carries the choice and the offer under it.
        const bool armed = fusb302::limit_status().state != pd::LimState::Off;
        const int16_t sum_h = f.can_keep ? static_cast<int16_t>(kit::kResultRowHCur + kit::kResultSectionH) : kSumH;
        const int16_t ty = static_cast<int16_t>(y + sum_h);
        const int16_t th = static_cast<int16_t>(std::min<int>(std::max<int>(0, c.h - ty - 2), kTicketMaxH));
        const int16_t gw = armed ? static_cast<int16_t>(c.w - kOffTicketW) : c.w;
        char ch[limrows::kChoiceMax + 1]{};
        const std::string_view cv(ch, f.can_keep ? limrows::choice(p, draft_, draft_.keep_cut, ch) : 0);
        const uint32_t sig = mix(mix(mix_u32(mix_init(), static_cast<uint32_t>(y) | (uint32_t(th) << 10) | (uint32_t(armed) << 18) |
                                                             (uint32_t(c.w) << 19) | (uint32_t(csel_ == 2) << 31)), sv), cv) | 1u;
        if (act_sig_ != sig) {
            act_sig_ = sig;
            if (f.can_keep) {
                const kit::ResultCell cut{kit::Verdict::Noted, cv, sv};
                kit::draw_result_row(c, y, sum_h, tx::kLimRowCut, &cut, 1, csel_ == 2, true);
            } else {
                gfx_fill(c, 0, y, c.w, kSumH, kBg);
                gfx_text(c, kSmall, 6, static_cast<int16_t>(y + 3), sv, kText, kBg);
            }
            go_.init({c.x, c.y, gw, c.h}, ty, th);
            off_.init({static_cast<int16_t>(c.x + gw), c.y, static_cast<int16_t>(c.w - gw), c.h}, ty, th);
        }
        const auto armed_draw = [&](kit::ActionCell &cell, std::string_view word) {
            const int32_t left = std::max<int32_t>(0, static_cast<int32_t>(confirm_until_ - ctx_.now));
            StrBuf<16> sub;
            sub.put(tx::kLimClosesIn).put_u32(static_cast<uint32_t>((left + 999) / 1000)).put_char('s');
            cell.draw_armed(word, sub.view(), std::clamp<int>(left * 1000 / static_cast<int32_t>(Ui::kConfirmWindowMs), 0, 1000));
        };
        if (confirmed_for(1u)) armed_draw(go_, tx::kLimGo);
        else go_.draw_idle(tx::kLimGo, ctx_.ui->pd_limit_link_live() ? tx::kLimGoLive : std::string_view{}, nullptr, csel_ == 0);
        if (armed) {
            if (confirmed_for(0u)) armed_draw(off_, tx::kLimGoOff);
            else off_.draw_idle(tx::kLimGoOff, {}, nullptr, csel_ == 1);
        }
        y = static_cast<int16_t>(ty + th);
    }
    if (y != lim_end_ && y < c.h) gfx_fill(c, 0, y, c.w, static_cast<int16_t>(c.h - y), kBg);
    lim_end_ = y;
}

// The volts edit starts on the row's draft; the amps edit on its current at the volts picked (the offer's there as the ceiling).
void ToolsPage::edit_open(Edit e) {
    const auto p = shown_pdos();
    const limrows::Offer o = limrows::offer_of(p);
    const Tech t = Tech(lrow_);
    if (e == Edit::Volts) {
        saved_ = draft_;
        draft_.limit_mw = 0;   // a per-kind edit replaces a watt ceiling set from the shell
        step_ = limrows::volt_index(o, t, tech(lrow_));
    } else {
        pend_mv_ = tech(lrow_).max_mv;
        amp_offer_ = limrows::amp_offer(p, o, t, pend_mv_);
        step_ = limrows::amp_index(amp_offer_, tech(lrow_).max_ma);
    }
    edit_ = e;
}

// The draft follows the step live, so the badges and the Apply tail show the result before OK.
void ToolsPage::edit_commit() {
    const limrows::Offer o = limrows::offer_of(shown_pdos());
    pd::LimTech &lt = tech(lrow_);
    if (edit_ == Edit::Volts) {
        const int32_t v = limrows::volt_at(o, Tech(lrow_), step_);
        if (v < 0) lt = {false, 0, 0};
        else lt = {true, static_cast<uint16_t>(v), lt.enabled ? lt.max_ma : uint16_t(0)};
    } else {
        lt.max_ma = limrows::amp_at(amp_offer_, step_);
    }
}

void ToolsPage::reset_link() {
    constexpr uint32_t kResetKey = 0xFFFFFFFFu;
    const bool confirmed = confirmed_for(kResetKey);
    drop_confirm();
    const Ui::LinkResetResult lr = ctx_.ui->link_reset(confirmed, ctx_.now);
    if (lr == Ui::LinkResetResult::NeedConfirm) {
        ask_confirm(kResetKey);
        return;
    }
    static constexpr LimToast kLrToast[] = {
        {tx::kLimToastRescan, FooterTone::Info, 2500},        // Cycled
        {tx::kLimToastResetting, FooterTone::Info, 2500},     // HardReset
        {{}, FooterTone::Info, 0},                            // NeedConfirm
        {tx::kLimToastSelfPowered, FooterTone::Caution, 0},   // SelfPowered
        {tx::kLimToastRetry, FooterTone::Caution, 1500},      // Busy
        {tx::kLimToastNoLink, FooterTone::Info, 1500},        // NoLink
    };
    static_assert(std::size(kLrToast) == static_cast<size_t>(Ui::LinkResetResult::NoLink) + 1);
    show_lim_toast(ctx_.toast, kLrToast[static_cast<unsigned>(lr)], ctx_.now);
}

bool ToolsPage::lim_event(Button b) {
    const bool armed = fusb302::limit_status().state != pd::LimState::Off;
    if (view_ == View::Confirm) {
        // Focus order: the Cut row (when asked), CONFIRM, OFF (while armed).
        uint8_t order[3], n = 0;
        if (limrows::forge(shown_pdos(), draft_).can_keep) order[n++] = 2;
        order[n++] = 0;
        if (armed) order[n++] = 1;
        if (b == Button::Plus || b == Button::Minus) {
            int at = 0;
            while (at < n - 1 && order[at] != csel_) at++;
            at = std::clamp(at + (b == Button::Plus ? 1 : -1), 0, n - 1);
            if (order[at] != csel_) drop_confirm();   // another ticket is another question
            csel_ = order[at];
        } else if (b == Button::Ok && csel_ == 2) {
            draft_.keep_cut = !draft_.keep_cut;   // the other answer to the cut
            ctx_.keep.lim_keep_cut = draft_.keep_cut;
            drop_confirm();
        } else if (b == Button::Ok) {
            if (!apply_limit(csel_ == 1)) {
                show(View::List);
                return true;
            }
        } else if (b == Button::Back) {
            if (confirm_until_ != 0) drop_confirm();
            else {
                show(View::Limit);
                return true;
            }
        } else {
            return false;
        }
        update(ctx_.now);
        return true;
    }
    if (edit_ != Edit::None) {
        const limrows::Offer o = limrows::offer_of(shown_pdos());
        const int n = edit_ == Edit::Volts ? limrows::volt_count(o, Tech(lrow_)) : limrows::amp_count(amp_offer_);
        if (b == Button::Plus || b == Button::Minus) {
            step_ = std::clamp(step_ + (b == Button::Plus ? 1 : -1), 0, n - 1);
            edit_commit();
        } else if (b == Button::Ok) {
            edit_commit();
            // Off ends the row's edit (no amps for a kind left out); volts go on to amps, amps back to the overview.
            if (edit_ == Edit::Volts && tech(lrow_).enabled) edit_open(Edit::Amps);
            else edit_ = Edit::None;
        } else if (b == Button::Back) {
            draft_ = saved_;   // BACK cancels the edit: the row as it was
            edit_ = Edit::None;
        } else {
            return false;
        }
        update(ctx_.now);
        return true;
    }
    if (b == Button::Plus || b == Button::Minus) {
        lrow_ = static_cast<uint8_t>(std::clamp(lrow_ + (b == Button::Plus ? 1 : -1), 0, lim_rows() - 1));
        drop_confirm();
    } else if (b == Button::Ok) {
        if (lrow_ < 3) {
            if (limrows::offered(limrows::offer_of(shown_pdos()), Tech(lrow_))) edit_open(Edit::Volts);
        } else if (lrow_ == 3) {
            if (!pd::lim_config_active(draft_) && !armed) {
                ctx_.toast.show(FooterTone::Caution, tx::kLimToastNoLimit, ctx_.now);
            } else {
                csel_ = limrows::forge(shown_pdos(), draft_).can_keep ? 2 : 0;   // the cut question first
                show(View::Confirm);
                return true;
            }
        } else {
            reset_link();
        }
    } else if (b == Button::Back) {
        show(View::List);
        return true;
    } else {
        return false;
    }
    update(ctx_.now);
    return true;
}

Strip ToolsPage::lim_labels() const {
    if (edit_ != Edit::None) {
        const limrows::Offer o = limrows::offer_of(shown_pdos());
        const int n = edit_ == Edit::Volts ? limrows::volt_count(o, Tech(lrow_)) : limrows::amp_count(amp_offer_);
        Strip l = base_labels();
        l[Button::Minus] = step_ > 0 ? sl::Dec : sl::DecDim;
        l[Button::Plus] = step_ + 1 < n ? sl::Inc : sl::IncDim;
        l[Button::Ok] = edit_ == Edit::Volts && limrows::volt_at(o, Tech(lrow_), step_) >= 0 ? sl::Next : sl::Save;
        return l;
    }
    if (view_ == View::Confirm) {
        const bool armed = fusb302::limit_status().state != pd::LimState::Off;
        const bool cut = limrows::forge(shown_pdos(), draft_).can_keep;
        const int at = csel_ == 2 ? 0 : csel_ + cut;   // position in Cut, CONFIRM, OFF
        Strip l = list_strip(base_labels(), at, (armed ? 2 : 1) + cut);
        if (csel_ == 2) l[Button::Ok] = sl::Change;
        else l[Button::Ok] = csel_ == 0 ? (confirmed_for(1u) ? sl::Confirm : sl::Apply) : (confirmed_for(0u) ? sl::Confirm : sl::Off);
        return l;
    }
    Strip l = list_strip(base_labels(), lrow_, lim_rows());
    if (lrow_ < 3) l[Button::Ok] = sl::dim_if(sl::Open, !limrows::offered(limrows::offer_of(shown_pdos()), Tech(lrow_)));
    else l[Button::Ok] = lrow_ == 3 ? sl::Next : (confirmed_for(0xFFFFFFFFu) ? sl::Confirm : sl::Reset);
    return l;
}

// The limiter ended on its own (it gave up): say why once, if this page is on screen. A user's off or a detach says nothing.
void ToolsPage::limit_edge() {
    const pd::LimStatus &s = fusb302::limit_status();
    if (seen_ != pd::LimState::Off && s.state == pd::LimState::Off) {
        std::string_view m;
        switch (s.why) {
        case pd::LimWhy::Rate: m = tx::kLimToastRate; break;
        case pd::LimWhy::ChargerResets: m = tx::kLimToastChargerResets; break;
        case pd::LimWhy::SinkResets: m = tx::kLimToastSinkResets; break;
        case pd::LimWhy::SinkIgnores: m = tx::kLimToastSinkIgnores; break;
        case pd::LimWhy::Epr: m = tx::kLimToastEpr; break;
        case pd::LimWhy::NoFit: m = tx::kLimToastNoFit; break;
        case pd::LimWhy::ChargerRefuses: m = tx::kLimToastChargerRefuses; break;
        default: break;
        }
        if (!m.empty()) ctx_.toast.show(FooterTone::Caution, m, ctx_.now);
    }
    seen_ = s.state;
}

void ToolsPage::drop_confirm() {
    if (confirm_until_ != 0 && ctx_.toast.view() == tx::kLimToastConfirm) ctx_.toast.clear();
    confirm_until_ = 0;
}

// The window and its toast share one length: the toast says "OK again" exactly as long as the second press counts.
void ToolsPage::ask_confirm(uint32_t key) {
    confirm_key_ = key;
    confirm_until_ = ctx_.now + Ui::kConfirmWindowMs;
    if (confirm_until_ == 0) confirm_until_ = 1;
    ctx_.toast.show(FooterTone::Caution, tx::kLimToastConfirm, ctx_.now, Ui::kConfirmWindowMs);
}

// true: stay on this view (a question or a refusal is up); false: done, back to the list.
bool ToolsPage::apply_limit(bool off) {
    const uint32_t key = off ? 0u : 1u;
    if (!off) {
        if (!draft_.fixed.enabled && !draft_.pps.enabled && !draft_.avs.enabled) {
            ctx_.toast.show(FooterTone::Caution, tx::kLimToastKeepOne, ctx_.now);
            return true;
        }
        if (!pd::lim_config_active(draft_)) {
            ctx_.toast.show(FooterTone::Caution, tx::kLimToastNoLimit, ctx_.now);
            return true;
        }
        const auto p = shown_pdos();   // refused before any reset: the list could not carry it
        if (!p.empty() && !pd::lim_fits(p, draft_)) {
            ctx_.toast.show(FooterTone::Caution, tx::kLimToastNoFit, ctx_.now);
            return true;
        }
        const pd::LimStatus &s = fusb302::limit_status();
        if (s.state != pd::LimState::Off && s.cfg == draft_) return false;
    }
    const bool confirmed = confirmed_for(key);
    drop_confirm();
    const Ui::LimitSet ls = ctx_.ui->pd_limit_set(off ? pd::LimConfig{} : draft_, off, confirmed, ctx_.now);
    if (ls == Ui::LimitSet::NeedConfirm) {
        ask_confirm(key);
        return true;
    }
    static constexpr LimToast kSetToast[] = {
        {{}, FooterTone::Info, 0},                         // Done
        {tx::kLimToastResetting, FooterTone::Info, 2500},  // DoneReset
        {{}, FooterTone::Info, 0},                         // NeedConfirm
        {tx::kLimToastNoReset, FooterTone::Caution, 0},    // NoReset
        {tx::kLimToastBusy, FooterTone::Caution, 0},       // Busy
        {tx::kLimToastBadLimit, FooterTone::Error, 0},     // BadLimit
    };
    static_assert(std::size(kSetToast) == static_cast<size_t>(Ui::LimitSet::BadLimit) + 1);
    show_lim_toast(ctx_.toast, kSetToast[static_cast<unsigned>(ls)], ctx_.now);
    return false;
}

}  // namespace k2
