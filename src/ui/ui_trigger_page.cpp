// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Trigger (Tools; user 2026-12-05): the merged PD and FC trigger. One list (PD offers, then Scan and the nine FC modes), one
// Value, one Confirm and one Live screen for both. The step logic is k2::Wizard (PD) and trig::Model (FC), both host-tested;
// this file only routes keys and draws.
#include "k2/ui/ui_pages.hpp"

#include <algorithm>

#include "k2/core/log.hpp"
#include "k2/core/math_opt.hpp"
#include "k2/core/round.hpp"
#include "k2/core/strpack.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/power_calc.hpp"
#include "k2/core/held.hpp"
#include "k2/fastcharge/fastcharge.hpp"
#include "k2/fastcharge/qc.hpp"
#include "k2/pd/link.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/text/connection.hpp"
#include "k2/ui/text/tools.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_style.hpp"

namespace k2 {

namespace {
// The key/value rows of Value, Confirm and Live: 20 px rows, S12 keys, S16 values from x64.
constexpr kit::KvLayout kTrKv{kit::kBodyY, 20, 6, &kLabelFont, nullptr, 64, 18, Align::Left, true};   // a row repaints whole
constexpr kit::KvLayout kTrRelKv{kit::kBodyY + kit::kAlertH + 4, 20, 6, &kLabelFont, nullptr, 72, 16, Align::Left};
constexpr int16_t kValueHeroY = 112, kRangeY = 162, kRangeX = 10, kRangeW = 188;   // Value: the 48 px value, the range bar
constexpr int16_t kSendY = 76, kSendH = 52;                                        // Confirm: the SEND cell under three rows
constexpr int16_t kLiveHeroY = 112;                                                // Live: the measured VBUS under five rows
constexpr int16_t kScanSumY = kit::kBodyY + 7 * kit::kRowH + 4, kScanSumH = 36;   // Scan: 7 RowList rows, then the summary cell
static_assert(kScanSumY + kScanSumH <= 240, "the scan summary fits under the seven rows");
constexpr uint8_t kHeroChars = 5;

constexpr uint32_t kWakeMs = 5000;   // a wake with no offers by then, and no re-read still attaching, brought nothing

// Row notes and toasts (a note fits the note box, a toast the toast after "Refused: ").
constexpr std::string_view kNoteNoPd = K2_PSV("Charger sent no PD offers");
constexpr std::string_view kNoteDetached = K2_PSV("Detached by USB. OK attaches");
constexpr std::string_view kNoteNoLevel = K2_PSV("No level under the K2 limit");
constexpr std::string_view kNoteOverCap = K2_PSV("Above the K2 limit");
constexpr std::string_view kNoteAsleep = K2_PSV("Charger asleep. OK wakes it");
constexpr std::string_view kNotes[] = {kNoteNoPd, kNoteNoLevel, kNoteOverCap, kNoteAsleep, kNoteDetached};
static_assert(all_fit_p(kNotes, kLabelAdv, kit::kNoteMaxPx), "a Trigger note is wider than its line");
static_assert(fits_px_p(kLabelAdv, text::tools::kLoadAttached, kit::kNoteMaxPx), "the load note is wider than its line");

// Short refusal forms: pd::err_name feeds the remote and the log, its longest ("PDO advertises no current") cannot follow
// "Refused: " in a toast.
constexpr const char *kRefusedPrefix = K2_P("Refused: ");
constexpr auto kErrShort = strpack::texts<"ok", "no PD offers", "bad offer", "above K2 limit", "bad voltage",
                                     "load attached", "busy", "offer has no current">;
static_assert(all_fit_p(kErrShort, kLabelAdv, kToastTextPx - 9 * static_cast<int>(kLabelAdv)), "a refusal is wider than the toast");
const char *err_short(pd::Err e) {
    const auto i = static_cast<std::size_t>(e);
    return i < std::size(kErrShort) ? kErrShort[i] : "?";
}

// A measured quantity that never runs over its cell: two decimals, one from 100, none from 1000 (a broken reading stays
// readable; pdo_line sheds amps the same way).
void put_shed(StrBufBase &s, bool ok, int32_t milli, char unit) {
    if (!ok) { s.fmt<"n/a">(); return; }
    const uint32_t m = milli < 0 ? (milli == INT32_MIN ? 2147483648u : static_cast<uint32_t>(-milli)) : static_cast<uint32_t>(milli);
    if (m < 100000u) s.put_fixed(static_cast<int32_t>(m), 2);
    else if (m < 1000000u) s.put_fixed(static_cast<int32_t>(m), 1);
    else s.put_u32((m + 500u) / 1000u);
    s.put_char(unit);
}

// What an FC entry takes: "3.6-20.0V", "5/9/12/20V", "HV sweep", "5V only".
void fc_offered_text(const trig::Entry &e, StrBufBase &s) {
    if (e.kind == trig::Kind::Range) {
        s.fmt<"%1-%1V">(e.lo, e.hi);
    } else if (e.kind == trig::Kind::Levels) {
        for (int i = 0; i < e.n; ++i) {
            if (i) s.put_char('/');
            s.put_u32(uint32_t(e.mv[static_cast<std::size_t>(i)] / 1000));
        }
        s.put_char('V');
    } else if (e.kind == trig::Kind::Scan) {
        s.fmt<"HV sweep">();
    } else {
        s.fmt<"5V only">();
    }
}
const char *fc_kind_word(const trig::Entry &e) {
    return e.kind == trig::Kind::Scan ? K2_P("HV sweep") : e.kind == trig::Kind::Range ? K2_P("adjustable") :
           e.kind == trig::Kind::Levels ? K2_P("levels") : K2_P("5V only");
}
}  // namespace

// The Live State row's word: the sink's states folded to Requesting / Ready / Released; faults keep their own word.
const char *trigger_state_word(LiveState s) {
    switch (s) {
        case LiveState::Requesting: case LiveState::Accepted: return K2_P("Requesting");
        case LiveState::PsRdy: return K2_P("Ready");
        case LiveState::Dropping: case LiveState::Released: return K2_P("Released");
        default: return live_name(s);
    }
}

const char *trigger_fc_state_word(trig::Run run, bool refused) {
    if (refused) return K2_P("Rejected");
    return run == trig::Run::Negotiating ? K2_P("Requesting") : run == trig::Run::Live ? K2_P("Holding") : K2_P("Released");
}

// A live QC3 session held at the charger's floor because the target lies below it (the State row names the floor).
bool trigger_at_floor(trig::Run run, bool refused, int target_mv, int floor_mv) {
    return !refused && run == trig::Run::Live && floor_mv > 0 && target_mv < floor_mv - qc::kBandAboveMv;
}

// ---- state ------------------------------------------------------------------------------------------------------------

trig::Run TriggerPage::run() const {
    if (scanning_) return trig::Run::Scan;
    if (st_.state == fc::State::Negotiating) return trig::Run::Negotiating;
    if (st_.state == fc::State::Active) return trig::Run::Live;
    return trig::Run::Idle;
}

// A scan that ends starts a measured release; its results stay up while it measures and only an unsafe VBUS takes the body.
bool TriggerPage::scan_view() const {
    return (scanning_ || show_scan_) && ctx_.ui->fc_release().state() != trig::Release::State::Unsafe;
}

bool TriggerPage::fc_open() const { return model_.stage() != trig::Stage::Pick || run() != trig::Run::Idle; }

bool TriggerPage::pd_held() const { return fusb302::sink_status().held || ctx_.ui->asked().pending(); }

int TriggerPage::pdos() const {
    const pd::SourceCaps &caps = pd::active_caps();
    if (pd::is_fake() || !ctx_.ui->link().attached() || !caps.valid) return 0;
    return std::min<int>(caps.num_pdos, pd::kMaxPdos);
}

TriggerPage::Stage TriggerPage::stage() const {
    if (pd_) {
        switch (wiz_.step) {
        case WizStep::Offer: return Stage::List;
        case WizStep::Voltage: case WizStep::Current: return Stage::Value;
        case WizStep::Confirm: return Stage::Confirm;
        case WizStep::Live: return Stage::Live;
        }
    }
    switch (model_.stage()) {
    case trig::Stage::Edit: return Stage::Value;
    case trig::Stage::Review: return Stage::Confirm;
    case trig::Stage::Live: return Stage::Live;
    default: return Stage::List;
    }
}

// `pd detach` holds the port: the NoPd row says so and OK attaches.
bool TriggerPage::detached() const { return fusb302::cmd_detached() && pdos() == 0 && !load_ && !fc_open(); }

// No live offers, but held ones (a charger that went dark: Rd released, VBUS fell): the NoPd row wakes it on OK.
bool TriggerPage::asleep() const {
    const pd::SourceCaps &hc = held::shown_caps();
    return pdos() == 0 && !load_ && !fc_open() && !pd::is_fake() && !ctx_.ui->link().inline_mode() && hc.valid && hc.num_pdos > 0;
}

bool TriggerPage::wake() {
    if (waking_ || fusb302::cmd_detached() || !asleep() || !ctx_.ui->wake_source()) return false;
    waking_ = true;
    wake_at_ = ctx_.now;
    K2LOG("[UI] pd trigger: waking the charger for its offers\n");
    return true;
}

bool TriggerPage::row_blocked(trig::Pick p) const {
    if (load_) return true;
    if (p.kind == trig::Pick::NoPd) return waking_ || !(asleep() || detached());
    if (p.kind == trig::Pick::Fc) return !model_.available_at(p.index);
    return !Wizard::offer_available(pd::active_caps(), p.index, ctx_.cap_mv);
}

// ---- lifecycle ---------------------------------------------------------------------------------------------------------

// Opened from Tools (or as PD Trigger): the cursor on a live FC level, else a held PD contract, else the top row. A dark
// charger with held offers is woken for its list unless an FC session owns the lines.
void TriggerPage::enter() {
    const pd::Link &link = ctx_.ui->link();
    ctx_.trig_armed = false;
    if (!ctx_.ui->asked().pending()) ctx_.ui->asked().drop();   // an earlier command's end is not this page's news
    send_err_ = pd::Err::Ok;
    pd_ = pd_sent_ = pd_retarget_ = false;
    view_ = View::None;
    load_ = fusb302::trigger_refusal() != pd::TriggerRefusal::None || link.inline_mode();
    const int n = pdos();
    const pd::SinkStatus &st = fusb302::sink_status();
    wiz_.enter(pd::active_caps(), n > 0 && st.held ? st.pos : 0);
    sample();
    if (model_.stage() != trig::Stage::Pick) pick_ = {trig::Pick::Fc, static_cast<uint8_t>(model_.sel())};
    else if (n > 0 && st.held && st.pos >= 1) pick_ = {trig::Pick::Pd, static_cast<uint8_t>(st.pos - 1)};
    else pick_ = trig::pick_at(0, n);
    waking_ = false;
    (void)wake();
    K2LOG("[UI] pd trigger wizard\n");
}

void TriggerPage::draw_static() {
    view_ = View::None;   // the model and the cursor survive a repaint, the paint signatures do not
}

void TriggerPage::invalidate() {
    hero_.invalidate(); vbus_v_.invalidate(); range_.invalidate(); send_.invalidate();
    view_ = View::None;
}

void TriggerPage::sample() {
    model_.session(fusb302::session());
    st_ = fctrig::status();
    if (st_.state == fc::State::Active || st_.state == fc::State::Negotiating) {
        model_.observe_live(st_.proto, st_.target_mv);
        if (!pd_) pick_ = {trig::Pick::Fc, static_cast<uint8_t>(model_.sel())};
    }
    scanning_ = fctrig::scan_running();
    scan_step_ = fctrig::scan_step();
    const auto r = fctrig::scan_results();
    res_n_ = r.size() < res_.size() ? r.size() : res_.size();
    for (std::size_t i = 0; i < res_n_; i++) res_[i] = r[i];
    if (scanning_) show_scan_ = true;
}

void TriggerPage::poll() {
    const uint32_t id = fusb302::session();
    const auto status = fctrig::status();
    const auto state = status.state;
    const bool running = fctrig::scan_running() || state == fc::State::Active || state == fc::State::Negotiating;
    // The FC request leaving the K2's own PD session detaches and re-attaches the charger itself: that new session is no source lost.
    // Nor while a scan runs: it waits out a charger's own VBUS cut, which drops CC, and judges the loss itself.
    const bool lost = id != session_ && !fctrig::pd_exit_active() && !fctrig::scan_running();
    if (dirty_ && (lost || state == fc::State::Failed || (was_running_ && !running))) {
        // A wake that brought no VBUS ends with its own reason: the K2's Rd going off again is a new session, no source lost.
        if (status.fail != fc::Fail::NoVbus && (lost || (show_scan_ && fctrig::scan_fail() == fc::Fail::SourceLost))) refused_ = fc::Fail::SourceLost;
        else if (state == fc::State::Failed || status.fail != fc::Fail::None) refused_ = status.fail;   // also a refused PD exit (Idle)
        ctx_.ui->stop_fc(ctx_.now);
        model_.cancel();
        dirty_ = false;
    }
    was_running_ = running;
    session_ = id;
    model_.session(id);
}

// Every way out (BACK, paging, the remote's set-page): FC releases once after a request, PD releases a held contract.
void TriggerPage::leave() {
    const bool touched = dirty_ || scanning_ || fctrig::status().state != fc::State::Idle || fctrig::scan_running();
    if (touched && !ctx_.ui->fc_release().busy()) ctx_.ui->stop_fc(ctx_.now);
    model_.cancel();
    refused_ = fc::Fail::None;
    show_scan_ = false;
    dirty_ = false;
    was_running_ = false;
    ctx_.trig_armed = false;
    pd_ = pd_retarget_ = false;
    const bool held = pd_held();
    ctx_.ui->asked().drop();
    if (held) {
        fusb302::sink_release();
        K2LOG("[UI] pd trigger left, released to 5V\n");
    }
    pd_sent_ = false;
}

// ---- keys --------------------------------------------------------------------------------------------------------------

void TriggerPage::move(int dir) {
    const int n = pdos();
    pick_ = trig::pick_at(trig::row_of(pick_, n) + dir, n);
    if (pick_.kind == trig::Pick::Fc) model_.select(pick_.index);
}

bool TriggerPage::list_ok() {
    if (row_blocked(pick_)) return true;   // the note says why; nothing is sent, no stage opens
    if (pick_.kind == trig::Pick::NoPd) {
        if (!detached()) (void)wake();
        else if (ctx_.ui->attach_detached()) { waking_ = true; wake_at_ = ctx_.now; }
        return true;
    }
    if (pick_.kind == trig::Pick::Fc) {
        model_.select(pick_.index);
        trig::Model::Req r;
        model_.on_event({Button::Ok, Press::Short}, run(), ctx_.now, r);
        return true;
    }
    wiz_.cursor = pick_.index;
    wiz_.step = WizStep::Offer;
    if (wiz_.ok(pd::active_caps(), ctx_.cap_mv) == Wizard::Ok::Next) pd_ = true;
    return true;
}

// The PD stages: [+]/[-] step the value (long = coarse), OK moves on or sends (a second OK above 5 V, Ui::device_trigger),
// BACK goes one stage back. While a contract this page asked for is held BACK reads Stop: it releases to 5 V first and the
// screen stays on Live; the next BACK returns to the list.
bool TriggerPage::pd_event(Event e) {
    const pd::SourceCaps &caps = pd::active_caps();
    const bool step = e.button == Button::Plus || e.button == Button::Minus;
    const bool press = e.press == Press::Short || e.press == Press::Long;
    const bool held = pd_held() && pd_sent_;
    if (e.button == Button::Back && press) {
        ctx_.trig_armed = false;
        send_err_ = pd::Err::Ok;
        if (held && (wiz_.step == WizStep::Live || pd_retarget_)) {
            ctx_.ui->trigger_release(ctx_.now);
            wiz_.step = WizStep::Live;
            pd_retarget_ = false;
            return true;
        }
        if (e.press != Press::Short) return false;
        if (wiz_.step == WizStep::Live) wiz_.step = WizStep::Offer;
        else wiz_.back();
        if (wiz_.step == WizStep::Offer) pd_ = false;
        return true;
    }
    if (step && press) {
        if (wiz_.step == WizStep::Live) {
            // Retarget a held PPS / AVS contract: the Value step again, pre-stepped; Confirm sends (never a navigation key).
            if (!held || !wiz_.adj || e.press != Press::Short || ctx_.ui->asked().pending()) return true;
            pd_retarget_ = true;
            wiz_.step = WizStep::Voltage;
        }
        wiz_.nudge(caps, e.button == Button::Plus ? 1 : -1, e.press == Press::Long, ctx_.cap_mv);
        ctx_.trig_armed = false;
        send_err_ = pd::Err::Ok;
        return true;
    }
    if (e.button == Button::Ok && e.press == Press::Short) {
        if (load_ && wiz_.step != WizStep::Live) return true;   // blocked: no TX, no next step
        switch (wiz_.ok(caps, ctx_.cap_mv)) {
        case Wizard::Ok::Send: {
            const Ui::TriggerOutcome o = ctx_.ui->device_trigger(wiz_.choice(caps), ctx_.now);
            if (o.err != pd::Err::Ok) {
                send_err_ = o.err;
            } else if (!o.need_confirm) {
                send_err_ = pd::Err::Ok;
                pd_sent_ = true;
                pd_retarget_ = false;
                wiz_.sent();
            }
            break;
        }
        case Wizard::Ok::Next:
            ctx_.trig_armed = false;
            send_err_ = pd::Err::Ok;
            break;
        case Wizard::Ok::Stay: break;
        }
        return true;
    }
    return e.button == Button::Ok;   // long OK is free
}

void TriggerPage::fc_request(const trig::Model::Req &r) {
    switch (r.kind) {
    case trig::Model::Req::Start:
        refused_ = fctrig::start(r.proto, r.mv, r.confirmed, false);
        if (refused_ == fc::Fail::None) { dirty_ = true; model_.applied(); }
        show_scan_ = false;
        break;
    case trig::Model::Req::Scan:
        refused_ = fctrig::scan_start(r.confirmed, false);
        if (refused_ == fc::Fail::None) dirty_ = true;
        show_scan_ = refused_ == fc::Fail::None;
        break;
    case trig::Model::Req::Retarget:
        refused_ = fctrig::guard_reason() != link::Reason::None ? fc::Fail::Inline : fctrig::set_target(r.mv, r.confirmed);
        if (refused_ == fc::Fail::None) model_.applied();
        else { ctx_.ui->stop_fc(ctx_.now); model_.cancel(); dirty_ = false; }
        break;
    case trig::Model::Req::Stop:
        ctx_.ui->stop_fc(ctx_.now);
        dirty_ = false;
        break;
    case trig::Model::Req::None:
        break;
    }
    if (dirty_) session_ = fusb302::session();
}

bool TriggerPage::on_event(Event e) {
    poll();
    sample();
    load_ = fusb302::trigger_refusal() != pd::TriggerRefusal::None || ctx_.ui->link().inline_mode();
    model_.set_ceiling(power::max_request_mv());
    if (ctx_.ui->fc_release().busy()) {   // nothing reacts until VBUS is measured safe, PD rows included
        model_.cancel();
        return !(e.button == Button::Back && e.press == Press::Short);
    }
    bool consumed;
    if (pd_) {
        consumed = pd_event(e);
    } else if (fc_open()) {
        trig::Model::Req r;
        consumed = model_.on_event(e, run(), ctx_.now, r);
        fc_request(r);
    } else {
        // The list. A key leaves the scan results and clears the last refusal; BACK pops (a long BACK goes Home).
        consumed = e.button != Button::Back;
        if ((e.button == Button::Plus || e.button == Button::Minus) && e.press == Press::Short) move(e.button == Button::Plus ? 1 : -1);
        else if (e.button == Button::Ok && e.press == Press::Short) list_ok();
        if (consumed) { refused_ = fc::Fail::None; show_scan_ = false; ctx_.ui->asked().drop(); }
    }
    if (consumed) {
        sample();
        ctx_.ui->refresh(ctx_.now);   // not resync: every paint is signature-gated, an invalidate would wipe the body
    }
    return consumed;
}

Strip TriggerPage::labels() const {
    Strip l = base_labels();
    l[Button::Minus] = l[Button::Plus] = sl::None;
    if (ctx_.ui->fc_release().busy()) { l[Button::Ok] = sl::None; return l; }
    const Stage s = stage();
    if (pd_) {
        const bool held = pd_held() && pd_sent_;
        if (held && (s == Stage::Live || pd_retarget_)) l[Button::Back] = sl::Stop;
        switch (s) {
        case Stage::Value: {
            const bool volt = wiz_.step == WizStep::Voltage;
            l[Button::Minus] = volt ? sl::Dec1V : sl::Dec05A;
            l[Button::Plus] = volt ? sl::Inc1V : sl::Inc05A;
            l[Button::Ok] = sl::Next;
            break;
        }
        case Stage::Confirm: l[Button::Ok] = ctx_.trig_armed ? sl::Confirm : sl::Send; break;
        case Stage::Live:
            l[Button::Ok] = sl::None;
            if (held && wiz_.adj) { l[Button::Minus] = sl::Dec; l[Button::Plus] = sl::Inc; }
            break;
        default: break;
        }
        return l;
    }
    if (fc_open()) {
        const trig::Run r = run();
        if (r != trig::Run::Idle || model_.retargeting()) l[Button::Back] = sl::Stop;   // any BACK press stops; one word
        l[Button::Ok] = trig::ok_label(model_, r);
        if (r != trig::Run::Scan && r != trig::Run::Negotiating) {
            l[Button::Plus] = trig::plus_label(model_);
            l[Button::Minus] = trig::minus_label(model_);
        }
        return l;
    }
    const int n = pdos(), row = trig::row_of(pick_, n);
    l[Button::Minus] = row == 0 ? sl::UpDim : sl::Up;
    l[Button::Plus] = row == trig::list_rows(n) - 1 ? sl::DnDim : sl::Dn;
    l[Button::Ok] = row_blocked(pick_) ? sl::NextDim : pick_.kind != trig::Pick::NoPd ? sl::Next : detached() ? sl::Attach : sl::Wake;
    return l;
}

// ---- paint -------------------------------------------------------------------------------------------------------------

void TriggerPage::set_view(View v) {
    fresh_ = v != view_;
    if (!fresh_) return;
    // First paint after an invalidate on a blank screen (ctx_.blank): the body is kBg already. The list writes every row it
    // owns, so it clears only around itself.
    if (!(view_ == View::None && ctx_.blank)) {
        if (v == View::List) kit::RowList::clear_body_around(ctx_.content);
        else pg::clear_body(ctx_.content, kit::kBelowBar);
    }
    view_ = v;
    bsig_ = ysig_ = 0;
    for (uint32_t &s : rsig_) s = 0;
    hero_.invalidate(); vbus_v_.invalidate(); range_.invalidate(); send_.invalidate();
}

void TriggerPage::update(uint32_t now_ms) {
    title_badge(false);
    model_.set_ceiling(power::max_request_mv());
    model_.tick(ctx_.now);
    const pd::Link &link = ctx_.ui->link();
    load_ = fusb302::trigger_refusal() != pd::TriggerRefusal::None || link.inline_mode();
    const int n = pdos();
    // The offers arrived, or the wake is over without them (nothing on the port): the row reads asleep again and OK is live.
    if (waking_ && (n > 0 || (ctx_.now - wake_at_ >= kWakeMs && fusb302::reread_status().state != pd::RereadState::Running))) waking_ = false;
    if (n > 0 && pick_.kind == trig::Pick::NoPd) {   // offers after entry (a woken charger): the held contract's row, else the first offer
        const pd::SinkStatus &st = fusb302::sink_status();
        pick_ = st.held && st.pos >= 1 && st.pos <= n ? trig::Pick{trig::Pick::Pd, static_cast<uint8_t>(st.pos - 1)} : trig::pick_at(0, n);
    }
    if (pd_) {
        // The offers went away, or a live sink appeared: back to the list (a held contract is released).
        // A level that waits for the next list keeps its screen.
        const auto &asked = ctx_.ui->asked();
        const pd::SinkStatus &st = fusb302::sink_status();
        if (pd_sent_ && !pd_retarget_ && !asked.pending() && pd::user_hold(st) && st.state == pd::SinkState::Ready && st.pos) wiz_.cursor = static_cast<uint8_t>(st.pos - 1);
        const bool gone = !(pd_sent_ && asked.pending()) && (n == 0 || wiz_.cursor >= n || asked.why() == pd::SinkResult::BadChoice);
        if (gone || (load_ && wiz_.step != WizStep::Live) || (link.inline_mode() && wiz_.step == WizStep::Live)) {
            if (pd_held() && pd_sent_) fusb302::sink_release();
            pd_ = pd_sent_ = pd_retarget_ = false;
            ctx_.trig_armed = false;
            wiz_.step = WizStep::Offer;
        }
    }
    // The page is open on the contract (list or PD stage): it is in use, the driver's linger must not drop Rd under the user.
    // An FC session owns the lines instead: there the 5 V PD contract may age out as before.
    if (pd_ || (!fc_open() && !scanning_)) fusb302::sink_in_use();
    if (!ctx_.trig_armed) armed_at_ = 0;
    else if (!armed_at_) armed_at_ = now_ms ? now_ms : 1;
    // The scan results stay up while the release after a scan measures; otherwise the release monitor takes the body.
    const bool releasing = ctx_.ui->fc_release().busy();
    if (!pd_ && (scanning_ || (scan_view() && !fc_open()))) {
        set_view(View::Scan);
        paint_scan();
    } else if (!pd_ && releasing) {
        set_view(View::Release);
        paint_release(fresh_);
    } else {
        switch (stage()) {
        case Stage::List: set_view(View::List); paint_list(now_ms); break;
        case Stage::Value: set_view(View::Value); paint_value(); break;
        case Stage::Confirm: set_view(View::Confirm); paint_confirm(now_ms); break;
        case Stage::Live: set_view(View::Live); paint_live(); break;
        }
    }
    if (ctx_.budget && ctx_.budget->more) return;
    // Toasts are facts held while they stay true (re-shown every update, as the old footers): a release, a refusal, a contract
    // the source refused or reset, a scan nobody answered.
    const char *toast = nullptr;
    FooterTone tone = FooterTone::Error;
    StrBuf<40> t;
    if (!pd_ && releasing) {
        const bool unsafe = ctx_.ui->fc_release().state() == trig::Release::State::Unsafe;
        toast = unsafe ? K2_P("Unsafe VBUS. Unplug source") : K2_P("Releasing. Measuring VBUS");
        if (!unsafe) tone = FooterTone::Caution;
    } else if (!pd_ && refused_ != fc::Fail::None) {
        toast = trig::fail_long(refused_);
    } else if (view_ == View::Scan && !scanning_ && trig::scan_accepted(res_.data(), res_n_) <= 0) {
        toast = K2_P("Done. No mode answered");
        tone = FooterTone::Caution;
    } else if (pd_ && wiz_.step == WizStep::Confirm && send_err_ != pd::Err::Ok) {
        t.fmt<"%s%s">(kRefusedPrefix, err_short(send_err_));
        toast = t.c_str();
    }
    if (const pd::SinkResult why = ctx_.ui->asked().why(); !pd_ && why != pd::SinkResult::None)
        toast = why == pd::SinkResult::BadChoice ? K2_P("List changed. Ask again")
              : why == pd::SinkResult::NotOffered ? K2_P("Not offered") : K2_P("Not given. Ask again");
    if (toast) ctx_.toast.show(tone, toast, ctx_.now);
}

// The merged list: the PD offers as kit rows ("PD 9V 3A", the power at the right; the held contract wears the bolt), a 2 px
// divider, then Scan and the FC modes with their kind word. A blocked row is dim and says why in its note.
void TriggerPage::row_fn(void *self, int index, bool focused, kit::RowSpec &out) {
    auto *p = static_cast<TriggerPage *>(self);
    kit::reset(out);
    const int n = p->pdos();
    if (index < 0 || index >= trig::list_rows(n)) return;
    const trig::Pick k = trig::pick_at(index, n);
    const bool blocked = p->row_blocked(k);
    std::string_view note;
    if (k.kind == trig::Pick::NoPd) {
        out.text = K2_PSV("PD offers");
        const bool asleep = p->asleep(), off = p->detached();
        out.tail = p->waking_ ? K2_PSV("waking") : off ? K2_PSV("detached") : asleep ? K2_PSV("asleep") : K2_PSV("no PD");
        note = off ? kNoteDetached : asleep ? kNoteAsleep : kNoteNoPd;
        if (p->waking_) strpack::assign_sv(note, text::conn::kWakingCharger);
        if (focused && !blocked) out.note = note;   // OK wakes it: the note says so
    } else if (k.kind == trig::Pick::Pd) {
        const pd::SourceCaps &caps = pd::active_caps();
        pdo_line(caps.pdos[k.index], p->line_);
        const pd::SinkStatus &st = fusb302::sink_status();
        if (st.held && st.state == pd::SinkState::Ready && st.pos == k.index + 1) {
            out.marker = kit::Marker::Icon;
            out.icon = Icon::Full;
            out.marker_color = kEnergy;
        }
        out.text = p->line_.text.view();
        out.tail = p->line_.tail.view();
        if (blocked && !p->load_) {
            const pd::Err e = pd::plan_request(caps, pd::Choice{static_cast<uint8_t>(k.index + 1), 0, 0}, p->ctx_.cap_mv, k.index >= 7).err;
            note = e == pd::Err::OverCap ? kNoteOverCap : std::string_view(err_short(e));
        }
    } else {
        const trig::Entry &e = trig::entry(k.index);
        strpack::assign_sv(out.text, e.name);
        strpack::assign_sv(out.tail, fc_kind_word(e));
        out.section_before = k.index == 0;
        note = kNoteNoLevel;
    }
    if (blocked) {
        out.text_color = kDim;
        out.tail_color = kDim;
        if (p->load_) strpack::assign_sv(note, text::tools::kLoadAttached);
        if (focused) out.note = note;
    }
}

void TriggerPage::paint_list(uint32_t now_ms) {
    if (fresh_) {
        ctx_.rows.init(ctx_.content, kit::kBodyY, row_fn, this);
        ctx_.rows.invalidate();
    }
    const int n = pdos();
    // A blocked state, the waking word or the K2 limit changes the rows' look: repaint them (the list keeps its place).
    const uint32_t sig = (load_ ? 2u : 1u) + (waking_ ? 4u : 0u) + (asleep() ? 0x8000'0000u : 0u) + (detached() ? 0x4000'0000u : 0u) + 8u * static_cast<uint32_t>(ctx_.cap_mv / 100u) +
                         65536u * static_cast<uint32_t>(power::max_request_mv() / 100);
    if (sig != bsig_) { if (bsig_) ctx_.rows.invalidate(); bsig_ = sig; }
    ctx_.rows.set_count(trig::list_rows(n));
    ctx_.rows.select(trig::row_of(pick_, n));
    ctx_.rows.draw(now_ms, ctx_.budget);
}

// The key/value rows of Value, Confirm and Live: each row repaints when its text or ink changes; quantities wear their unit
// colours (kv_row_units). A hairline closes the table.
void TriggerPage::paint_kv(const Kv *rows, int n) {
    const Surface &c = ctx_.content;
    bool last = fresh_;
    for (int i = 0; i < n; i++) {
        const uint32_t sig = pg::mix_cstr(mix_u32(rows[i].ink), rows[i].key) | 1u;
        const std::string_view was = sig == rsig_[i] ? rval_[i].view() : std::string_view{};
        if (sig == rsig_[i] && was == rows[i].val.view()) continue;
        rsig_[i] = sig;
        kit::kv_row_units(c, kTrKv, kit::kv_row_y(kTrKv, i), rows[i].key, rows[i].val.view(), rows[i].ink, was);
        rval_[i] = rows[i].val;
        last |= i == n - 1;
    }
    if (last) gfx_fill(c, 0, kit::kv_row_y(kTrKv, n), c.w, 1, kRule);
}

// The 48 px value, centred with its 24 px unit; show=false leaves the digits blank (no reading: the row above says n/a).
void TriggerPage::hero(int32_t milli, char unit, uint16_t col, int16_t y, bool show) {
    const Surface &c = ctx_.content;
    if (fresh_) {
        const int16_t x0 = static_cast<int16_t>((c.w - (kHeroChars * kBig.adv + kit::kHeroUnitGap + kMid.adv)) / 2);
        hero_.init(c, kBig, x0, y, kHeroChars, Align::Right, col, kBg);
        const char u[2] = {unit, 0};
        kit::draw_big_unit(c, x0, y, kHeroChars, u, col);
    }
    StrBuf<12> s;
    if (show) s.put_fixed(milli < 0 ? 0 : milli > 99990 ? 99990 : milli, 2);
    hero_.draw(s.view());
}

void TriggerPage::offer_text(StrBufBase &s) const {
    if (pd_ && (wiz_.cursor >= pdos() || (wiz_.step == WizStep::Live && ctx_.ui->asked().unlisted()))) {   // no list has it
        s.put("n/a");
        return;
    }
    if (pd_) {
        PdoLine l;
        pdo_line(pd::active_caps().pdos[wiz_.cursor], l);
        s.put(l.text.view());
        return;
    }
    const trig::Entry &e = trig::entry(model_.sel());
    s.put(e.name);
    if (e.kind != trig::Kind::Scan) { s.put_char(' '); fc_offered_text(e, s); }
}

// Value: three rows (the offer, then what bounds it), the value at 48 px and a range bar with its end labels. PD steps the
// voltage (PPS / AVS) or the current; FC steps the level or the range.
void TriggerPage::paint_value() {
    const Surface &c = ctx_.content;
    Kv r[3]{{K2_P("Offer"), {}, kText}, {"", {}, kText}, {"", {}, kText}};
    offer_text(r[0].val);
    uint32_t value = 0, lo = 0, hi = 0;
    char unit = 'V';
    uint16_t col = kVolt;
    if (pd_) {
        const pd::SourceCaps &caps = pd::active_caps();
        const pd::Pdo &d = caps.pdos[wiz_.cursor];
        const bool volt = wiz_.step == WizStep::Voltage;
        const uint32_t cl = wiz_.current_limit(caps, ctx_.cap_mv);
        const uint32_t mw_v = !volt && d.type == pd::PdoType::Fixed ? d.max_mv : wiz_.mv;   // the voltage the current is drawn at
        r[1].key = volt ? K2_P("Max amps") : K2_P("Voltage");
        pg::put_exact_unit(r[1].val, volt ? d.max_ma : mw_v, volt ? 'A' : 'V');
        r[2].key = volt ? K2_P("Max power") : K2_P("Power");
        r[2].val.fmt<"%1W">(static_cast<int32_t>(math::mw_of(mw_v, volt ? cl : wiz_.ma)));
        value = volt ? wiz_.mv : wiz_.ma;
        lo = volt ? d.min_mv : 0;
        hi = volt ? d.max_mv : cl;
        unit = volt ? 'V' : 'A';
        col = volt ? kVolt : kAmp;
    } else {
        const trig::Entry &e = trig::entry(model_.sel());
        r[1].key = K2_P("Measured");
        put_shed(r[1].val, ctx_.pm_online, ctx_.pm.vbus_mv, 'V');
        if (!ctx_.pm_online) r[1].ink = kDim;
        if (model_.retargeting()) {
            r[2].key = "Held";
            r[2].val.fmt<"%2V">(model_.held_mv());
        } else {
            r[2].key = K2_P("K2 limit");
            r[2].val.fmt<"%1V">(power::max_request_mv());
        }
        value = static_cast<uint32_t>(model_.target_mv());
        lo = e.kind == trig::Kind::Range ? e.lo : e.mv[0];
        hi = e.kind == trig::Kind::Range ? e.hi : e.mv[static_cast<std::size_t>(e.n > 0 ? e.n - 1 : 0)];
    }
    paint_kv(r, 3);
    const uint32_t sig = mix_u32(mix_u32(mix_u32(lo), hi), static_cast<uint32_t>(unit)) | 1u;
    if (sig != bsig_) {   // the unit, the range and its labels follow the offer and the step
        bsig_ = sig;
        StrBuf<8> s;
        const int16_t ly = static_cast<int16_t>(kRangeY + kit::ProgressBar::kH + 5);
        gfx_fill(c, 0, ly, c.w, kLabelFont.height, kBg);
        pg::put_exact_unit(s, lo, unit);
        gfx_text(c, kLabelFont, kRangeX, ly, s.view(), kDim, kBg);
        s.clear();
        pg::put_exact_unit(s, hi, unit);
        gfx_text(c, kLabelFont, static_cast<int16_t>(kRangeX + kRangeW - static_cast<int>(s.view().size()) * kLabelFont.adv), ly, s.view(), kDim, kBg);
        range_.init(c, kRangeX, kRangeY, kRangeW);
        const int16_t x0 = static_cast<int16_t>((c.w - (kHeroChars * kBig.adv + kit::kHeroUnitGap + kMid.adv)) / 2);
        hero_.init(c, kBig, x0, kValueHeroY, kHeroChars, Align::Right, col, kBg);
        const char u[2] = {unit, 0};
        kit::draw_big_unit(c, x0, kValueHeroY, kHeroChars, u, col);
    }
    StrBuf<12> s;
    s.put_fixed(static_cast<int32_t>(value), 2);
    hero_.draw(s.view());
    range_.set(static_cast<int>(value > lo ? value - lo : 0), static_cast<int>(hi > lo ? hi - lo : 0));
}

// Confirm: what will be sent as three rows, then the SEND cell. Up to 5 V one OK sends; above it the first OK arms (CONFIRM,
// the bar draining over the window) and the second sends. PD arms in Ui (device_trigger), FC in its model.
void TriggerPage::paint_confirm(uint32_t now_ms) {
    Kv r[3]{{K2_P("Offer"), {}, kText}, {"Ask", {}, kText}, {"", {}, kText}};
    offer_text(r[0].val);
    bool armed = false, high = false;
    int left = 0;
    StrBuf<32> sub;
    if (pd_) {
        WizSummary s;
        wiz_summary(pd::active_caps(), wiz_.choice(pd::active_caps()), ctx_.cap_mv, s);
        r[1].val.fmt<"%s %s">(s.volts.c_str(), s.amps.c_str());
        r[2].key = K2_P("Power");
        r[2].val.put(s.watts.view());
        armed = ctx_.trig_armed;
        high = s.needs_confirm;
        if (armed) {
            sub.fmt<"Send again: %s %s">(s.volts.c_str(), s.amps.c_str());
            const uint32_t used = armed_at_ && now_ms > armed_at_ ? now_ms - armed_at_ : 0;
            left = used >= Ui::kConfirmWindowMs ? 0 : static_cast<int>(1000u - used * 1000u / Ui::kConfirmWindowMs);
        }
    } else {
        const bool scan = model_.scan_selected();
        if (scan) r[1].val.fmt<"HV sweep">();
        else r[1].val.fmt<"%2V">(model_.target_mv());
        r[2].key = K2_P("Measured");
        put_shed(r[2].val, ctx_.pm_online, ctx_.pm.vbus_mv, 'V');
        if (!ctx_.pm_online) r[2].ink = kDim;
        armed = model_.armed();
        high = model_.needs_confirm();
        if (armed) {
            sub.fmt<"Send again: ">();
            if (scan) sub.fmt<"all modes">(); else sub.fmt<"%2V">(model_.target_mv());
            left = static_cast<int>(model_.arm_left_permille(ctx_.now));
        }
    }
    paint_kv(r, 3);
    if (fresh_) send_.init(ctx_.content, kSendY, kSendH);
    if (armed) {
        send_.draw_armed(K2_PSV("SEND?"), sub.view(), left);
    } else {
        using namespace std::string_view_literals;
        const std::string_view hint = !pd_ && model_.scan_selected() ? K2_PSV("Sends HV requests") :
                                      high ? K2_PSV("Above 5V. Empty other port") : K2_PSV("Other port must be empty");
        send_.draw_idle("SEND"sv, hint);
    }
}

// Live: what was asked and what the K2 measures, PD hard resets (FC: n/a), the state word, the measured VBUS as the 48 px
// hero. Normal states are plain; a lasting fault (Rejected, Hard reset, Failed) reads its word in kError (coordinator 2026-12-05).
void TriggerPage::paint_live() {
    Kv r[5]{{K2_P("Offer"), {}, kText}, {K2_P("Asked"), {}, kText}, {K2_P("Got"), {}, kText}, {K2_P("Resets"), {}, kDim},
            {K2_P("State"), {}, kText}};
    offer_text(r[0].val);
    const bool on = ctx_.pm_online;
    if (pd_) {
        const pd::SinkStatus &st = fusb302::sink_status();
        WizSummary s;
        wiz_summary(pd::active_caps(), wiz_.choice(pd::active_caps()), ctx_.cap_mv, s);
        r[1].val.fmt<"%s %s">(s.volts.c_str(), s.amps.c_str());
        r[3].val.put_u32(st.hard_resets);
        if (st.hard_resets) r[3].ink = kCaution;
        const auto &asked = ctx_.ui->asked();
        if (pd_sent_ && asked.unlisted()) {
            r[1].val.clear();
            r[1].val.fmt<"%2V">(asked.mv());
        }
        LiveState ls = !pd_sent_ ? LiveState::PsRdy : asked.pending() ? LiveState::Requesting : live_state(st);
        if (asked.why() != pd::SinkResult::None && !live_bad(ls)) ls = LiveState::Failed;   // the attach's own 5 V stands instead
        r[4].val.put(trigger_state_word(ls));
        if (live_bad(ls)) r[4].ink = kError;
    } else {
        r[1].val.fmt<"%2V">(model_.target_mv());
        r[3].val.fmt<"n/a">();
        // A QC3 target below the charger's floor (user 2026-12-15, no silent ignores): the engine holds the floor, the row names it.
        if (trigger_at_floor(run(), refused_ != fc::Fail::None, model_.target_mv(), st_.floor_mv))
            r[4].val.fmt<"Floor %1V">(st_.floor_mv);
        else r[4].val.put(trigger_fc_state_word(run(), refused_ != fc::Fail::None));
        if (refused_ != fc::Fail::None) r[4].ink = kError;
    }
    if (on) {
        put_shed(r[2].val, true, ctx_.pm.vbus_mv, 'V');
        r[2].val.put_char(' ');
        put_shed(r[2].val, true, ctx_.pm.current_ma, 'A');
    } else {
        r[2].val.fmt<"n/a">();
        r[2].ink = kDim;
    }
    paint_kv(r, 5);
    hero(ctx_.pm.vbus_mv, 'V', kVolt, kLiveHeroY, on);
}

// The release monitor replaces the body while the measured release runs: an AlertBand (amber while it measures, red once
// VBUS did not settle) over the measured VBUS. Nothing else on the page reacts until it is Safe.
void TriggerPage::paint_release(bool fresh) {
    const Surface &c = ctx_.content;
    const bool unsafe = ctx_.ui->fc_release().state() == trig::Release::State::Unsafe;
    if (fresh || bsig_ != (unsafe ? 2u : 1u)) {
        bsig_ = unsafe ? 2u : 1u;
        kit::draw_alert_band(c, kit::kBodyY, unsafe, unsafe ? K2_PSV("UNSAFE VBUS") : K2_PSV("RELEASING"));
        static const char *const labels[] = {K2_P("Target"), K2_P("Measured")};
        kit::kv_static(c, kTrRelKv, labels, 2);
        const int16_t y0 = static_cast<int16_t>(kTrRelKv.y0 + kit::row_text_y(kTrRelKv.pitch, 16));
        kit::kv_draw_text(c, kTrRelKv, 0, "5V", kVolt);
        vbus_v_.init(c, kSmall, kTrRelKv.value_x, static_cast<int16_t>(y0 + kTrRelKv.pitch), 8, Align::Left, kVolt, kBg);
    }
    StrBuf<12> s;
    pg::put_unit_or_dash(s, ctx_.pm_online, ctx_.pm.vbus_mv, 2, 'V');
    vbus_v_.draw(s.view());
}

// A scan step's row: the verdict marker, the protocol, the voltage it gave (or why it gave none).
void TriggerPage::scan_row_fn(void *self, int index, bool, kit::RowSpec &out) {
    auto *p = static_cast<TriggerPage *>(self);
    const auto k = static_cast<std::size_t>(index);
    const fc::Outcome o = k < p->res_n_ ? p->res_[k].outcome : fc::Outcome::None;
    const bool running = p->scanning_ && k == p->scan_step_ && o == fc::Outcome::None;
    kit::Verdict v = running ? kit::Verdict::Running : kit::Verdict::Pending;
    out.tail_color = kDim;
    p->scan_tail_.clear();
    switch (o) {
    case fc::Outcome::Accepted:
        v = kit::Verdict::Pass;
        if (trig::scan_detected(p->res_[k])) { p->scan_tail_.fmt<"detected">(); break; }   // a word, dim like the others
        p->scan_tail_.fmt<"%uV">(round::mv_to_v(static_cast<uint32_t>(p->res_[k].mv)));
        out.tail_color = kVolt;
        break;
    case fc::Outcome::Rejected: v = kit::Verdict::None; p->scan_tail_.fmt<"no reply">(); break;
    case fc::Outcome::Skipped:  v = kit::Verdict::Skip; p->scan_tail_.fmt<"skipped">(); break;
    case fc::Outcome::None:     if (!p->scanning_) p->scan_tail_.fmt<"not run">(); break;   // the scan ended before this step
    }
    out.marker = kit::Marker::Verdict;
    out.state = static_cast<uint8_t>(v);
    strpack::assign_sv(out.text, fc::name(fc::kScanOrder[k]));
    out.text_color = o == fc::Outcome::None && !running ? kDim : kText;
    out.tail = p->scan_tail_.view();
}

void TriggerPage::paint_scan() {
    const Surface &c = ctx_.content;
    const int acc = trig::scan_accepted(res_.data(), res_n_);
    const int maxmv = trig::scan_max_mv(res_.data(), res_n_);
    // One RowList row per scan step (no cursor); a step finishing repaints only its row.
    if (fresh_) {
        ctx_.rows.init_rows(c, kit::kBodyY, scan_row_fn, this, static_cast<int>(fc::kScanSteps));
        ctx_.rows.invalidate();
    }
    ctx_.rows.set_count(static_cast<int>(fc::kScanSteps));
    ctx_.rows.select(-1);
    ctx_.rows.draw(ctx_.now, ctx_.budget);
    // The summary: one verdict cell under the table.
    uint32_t sig = 7;
    sig = sig * 131 + (scanning_ ? 1u + static_cast<uint32_t>(scan_step_) : 0u) + static_cast<uint32_t>(acc) * 17u +
          static_cast<uint32_t>(maxmv / 100) * 257u + static_cast<uint32_t>(res_n_) * 65537u;
    if (sig != ysig_) {
        ysig_ = sig;
        gfx_fill(c, 0, static_cast<int16_t>(kit::kBodyY + static_cast<int>(fc::kScanSteps) * kit::kRowH), c.w, 1, kRule);
        StrBuf<24> label;
        kit::Verdict sv = kit::Verdict::None;
        if (scanning_) {
            sv = kit::Verdict::Running;
            label.fmt<"STEP %u OF %u">(static_cast<uint32_t>(scan_step_ + 1), fc::kScanSteps);
        } else if (res_n_ < fc::kScanSteps) {   // the charger left or the user stopped it: never a pass
            sv = kit::Verdict::Partial;
            label.fmt<"STOPPED, %u OF %u RUN">(static_cast<uint32_t>(res_n_), fc::kScanSteps);
        } else if (acc > 0) {
            sv = kit::Verdict::Pass;
            trig::scan_summary_text(acc, maxmv, label);
        } else {
            label.fmt<"NONE ANSWERED">();
        }
        kit::draw_verdict(c, 0, kScanSumY, c.w, kScanSumH, sv, label.view(), kBg);
    }
}

}  // namespace k2
