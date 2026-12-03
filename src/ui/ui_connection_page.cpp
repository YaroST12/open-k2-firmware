// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Connection page (Tools): the three parties on the two ports as tabs, Source / Cable / Sink, one list of
// compact rows per tab, a status bar at the bottom and a small action pop-up on OK (the pure model is
// ui_connection.hpp). It extends the look of the old PD page: tab row on top, hairline rows (12 px dim key
// at x 4, 16 px value at x 64), nothing scrolls.
//
// Passive: it only reads what the PD engine and the ADC already know. The topology word in the status bar
// and the port-aware empty states come from raguard::classify over the CC levels the ADC already averages;
// reading them never starts an active CC operation. Active work (Refresh, Read cable, Identify) happens only
// from the pop-up, through Ui::run_action and its inline confirm. Opening a tab starts nothing: the tests read the offers.
#include <type_traits>
#include "k2/chargertest/pd_version.hpp"
#include "k2/core/log.hpp"
#include "k2/core/round.hpp"
#include "k2/core/strpack.hpp"
#include "k2/core/held.hpp"
#include "k2/core/rd_intent.hpp"
#include "k2/core/survey.hpp"
#include "k2/pd/cable_full.hpp"
#include "k2/pd/emk_ra.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/emk_variant.hpp"
#include "k2/pd/emrec.hpp"
#include "k2/pd/diag_live.hpp"
#include "k2/pd/diag_screen.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/power_calc.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/pd/pd_tabs.hpp"
#include "k2/pd/pd_vdm.hpp"
#include "k2/ui/qrshare_records.hpp"
#include "k2/core/storage.hpp"
#include "k2/pd/usb_link.hpp"
#include "k2/ui/offer_rows.hpp"
#include "k2/ui/readout_fmt.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/ui_widgets.hpp"

namespace k2 {

namespace {

// The charger's claim for the CABLE 3A rule: the Source_Capabilities_Extended PDP, the EPR one when it is larger (0 = not read).
uint32_t claim_w() {
    const pd::SourceCapsExt &ce = fusb302::ext().caps_ext;
    return ce.valid ? std::max<uint32_t>(ce.pdp_w, ce.epr_pdp_w) : 0u;
}

template <typename T>
inline uint32_t mix_pod(uint32_t h, const T &v) {
    static_assert(std::has_unique_object_representations_v<T>);
    return pg::mix_bytes(h, &v, sizeof(v));
}
template <typename T>
inline uint32_t mix_pod(const T &v) {
    static_assert(std::has_unique_object_representations_v<T>);
    return pg::mix_bytes(&v, sizeof(v));
}

// The sink's wants list of the current attach: its Sink_Capabilities sniffed when the source asked for them
// (cleared by the driver on every attach), the ones Identify collected in this attach session, or inline interrogation's.
WantsList wants_now(bool iq_ok = false) {
    WantsList w = pick_wants(fusb302::sink_caps(), fusb302::identify_current(), fusb302::identify_status());
    if (w.pdos.empty() && iq_ok) {
        const pd::IqStatus &iq = fusb302::interrogate_status();
        if (iq.num_sink_pdos > 0) {
            w.pdos = std::span<const uint32_t>(iq.sink_pdos.data(), iq.num_sink_pdos);
            w.src = WantsSrc::Identify;
        }
    }
    return w;
}
std::span<const uint32_t> sniffed_sink_caps() { return wants_now().pdos; }
// The mismatch bit is part of the RDO we sniffed; unknown while no Request was seen.
Tri sniffed_mismatch() {
    const pd::Contract &c = fusb302::contract();
    if (!c.valid || pd::is_fake()) return Tri::Unknown;
    return (c.flags & pd::kRdoFMismatch) ? Tri::Yes : Tri::No;
}

// `until` is a deadline in millis(); 0 = none. Wrap-safe.
bool before(uint32_t now, uint32_t until) { return until != 0 && int32_t(until - now) > 0; }

// The offers of the current source, append-only (ui_match.hpp). It starts over on every new attach and
// on every debug fake list, and a detach empties it: the page never shows a charger that is gone.
OfferBook g_book;

const OfferBook &sync_book(const pd::Link &link) {
    static bool was_attached = false, was_fake = false;
    static uint32_t was_session = 0;
    const bool attached = link.attached();
    const uint32_t session = fusb302::session();
    // A new attach, a detach, a new attach session (even when the detach went unseen) or the fake list
    // coming or going starts over: nothing of the previous source may render, not even as GONE rows.
    if (attached != was_attached || pd::is_fake() || was_fake || session != was_session) g_book.clear();
    was_attached = attached;
    was_fake = pd::is_fake();
    was_session = session;
    if (attached && link.waiting()) g_book.clear();   // the new source has not sent caps yet
    else g_book.merge(held::shown_caps());   // the live caps, else the held offers (core/held)
    return g_book;
}

}  // namespace

uint32_t g_match_live_calls = 0;
uint32_t g_conn_body_passes = 0;
static MatchResult g_last_match{};

MatchResult match_live(const pd::Link &link) {
    g_match_live_calls++;
    static const pd::Contract kNoContract{};
    const OfferBook &b = sync_book(link);
    const bool none = pd::is_fake() || (link.attached() && link.waiting());
    MatchResult r = match_compute({b.caps, none ? kNoContract : fusb302::contract(), sniffed_mismatch(), sniffed_sink_caps(), b.offered});
    // An attached source that sent no PD caps is a plain Type-C source: its Rp is on the active line
    // (attach latched the comparator), shown with its advertised current when it is decided.
    if (!r.caps_seen && !pd::is_fake() && link.attached()) {
        r.typec_ma = fusb302::typec_ma();
        r.typec_rp = true;
    }
    return r;
}

// ---------------------------------------------------------------------------------------
// Page lifecycle and events
// ---------------------------------------------------------------------------------------

void ConnectionPage::enter() {
    guard_.clear();
    guard_primed_ = false;
    port_sense_.reset();
    wake_sense_.reset();
    wake_.reset();
    presence_.reset();
    wake_asleep_ = asleep_run_ = false;
    op_.clear();
    op_until_ = 0;
    em_read_pending_ = false;
    id_asked_ = false;
    iq_asked_ = false;
    iq_armed_until_ = 0;
    ts_disarm();
    reset_armed_until_ = 0;
    sig_valid_ = false;
    match_valid_ = false;
    first_ = 0;
    res_n_ = 0;
    tot_n_ = 0;
    id_sig_ = thumb_sig_ = 0;
    slice_sig_.fill(0);
    now_sig_.fill(0);
    actions_gap_cleared_ = false;
    sense(ctx_.now);                   // facts only; the topology window starts with this one sample
    build_items();
    if (view_ == View::Actions) {
        act_sel_ = std::clamp<int>(ctx_.keep.place_sel[static_cast<int>(conn::place_of(tab_))], 0, std::max(0, act_count() - 1));
    } else {
        act_sel_ = -1;
    }
}

void ConnectionPage::set_overview(conn::Tab focus) {
    tab_ = focus;
    view_ = View::Overview;
    direct_spec_ = false;
    act_sel_ = -1;
    reset_armed_until_ = 0;
    iq_armed_until_ = 0;
    ts_disarm();
    em_read_pending_ = false;
    first_ = 0;
    const bench::Place p = conn::place_of(focus);
    title_ = rail::place(static_cast<unsigned>(p));
    icon_ = place_icon(p);
    bar_icon_ = true;
    sig_valid_ = false;
    slice_sig_.fill(0);
    now_sig_.fill(0);
}

// Direct Spec entry (remote / open_connection): locks to one slice's full scrollable fact sheet.
void ConnectionPage::lock(conn::Tab t) {
    tab_ = t;
    view_ = View::Spec;
    direct_spec_ = true;
    act_sel_ = -1;
    reset_armed_until_ = 0;
    iq_armed_until_ = 0;
    ts_disarm();
    em_read_pending_ = false;
    first_ = 0;
    const bench::Place p = conn::place_of(t);
    title_ = rail::place(static_cast<unsigned>(p));
    icon_ = place_icon(p);
    bar_icon_ = true;
    sig_valid_ = false;
}

void ConnectionPage::set_actions_mode(bool on) {
    if (on) {
        if (view_ == View::Actions) return;
        view_ = View::Actions;
        direct_spec_ = false;
        reset_armed_until_ = 0;
        actions_gap_cleared_ = false;
        if (act_count() > 0)
            act_sel_ = std::clamp<int>(ctx_.keep.place_sel[static_cast<int>(conn::place_of(tab_))], 0, act_count() - 1);
        else act_sel_ = 0;
        invalidate();
    } else {
        if (view_ != View::Actions) return;
        view_ = View::Spec;
        act_sel_ = -1;
        reset_armed_until_ = 0;
        ctx_.rows.detach();
        invalidate();
    }
}

void ConnectionPage::enter_overview(conn::Tab t) {
    if (view_ == View::Actions) ctx_.rows.detach();
    tab_ = t;
    view_ = View::Overview;
    direct_spec_ = false;
    act_sel_ = -1;
    reset_armed_until_ = 0;
    iq_armed_until_ = 0;
    ts_disarm();
    em_read_pending_ = false;
    const bench::Place p = conn::place_of(t);
    title_ = rail::place(static_cast<unsigned>(p));
    icon_ = place_icon(p);
    invalidate();
}

void ConnectionPage::enter_actions() {
    view_ = View::Actions;
    reset_armed_until_ = 0;
    iq_armed_until_ = 0;
    ts_disarm();
    actions_gap_cleared_ = false;
    const bench::Place p = conn::place_of(tab_);
    title_ = rail::place(static_cast<unsigned>(p));
    icon_ = place_icon(p);
    build_items();
    act_sel_ = std::clamp<int>(ctx_.keep.place_sel[static_cast<int>(p)], 0, std::max(0, act_count() - 1));
    ctx_.rows.detach();
    ctx_.rows.init(ctx_.content, kit::kPlaceListY, &ConnectionPage::row_fn, this);
    invalidate();
}

void ConnectionPage::enter_spec() {
    if (view_ == View::Actions) ctx_.rows.detach();
    ctx_.toast.clear();
    view_ = View::Spec;
    first_ = 0;
    act_sel_ = -1;
    reset_armed_until_ = 0;
    iq_armed_until_ = 0;
    ts_disarm();
    em_read_pending_ = false;
    const bench::Place p = conn::place_of(tab_);
    title_ = rail::place(static_cast<unsigned>(p));
    icon_ = place_icon(p);
    invalidate();
}

void ConnectionPage::exit_actions() {
    ctx_.toast.clear();
    enter_spec();
}

void ConnectionPage::leave() {
    ctx_.keep.link_tab = static_cast<uint8_t>(tab_);
    presence_.reset();   // leaving the page stops the pulses
    if (view_ == View::Actions) ctx_.rows.detach();
    op_.clear();
    op_until_ = 0;
    em_read_pending_ = false;
    id_asked_ = false;
    if (iq_asked_ && fusb302::interrogate_running()) fusb302::interrogate_abort();
    iq_asked_ = false;
    iq_armed_until_ = 0;
    ts_disarm();
#if K2_TWIN
    if (ts_wait_) twin_hw::inline_cancel();   // a stopped run saves nothing
    ts_wait_ = false;
    ts_armed_until_ = 0;
#endif
    reset_armed_until_ = 0;
    ctx_.em_listen_until = 0;    // nor does a listen window or its "heard nothing" verdict
    ctx_.em_quiet = false;
}

void ConnectionPage::draw_static() {
    if (view_ == View::Actions) {
        ctx_.rows.init(ctx_.content, kit::kPlaceListY, &ConnectionPage::row_fn, this);
        actions_gap_cleared_ = false;
    }
    invalidate();
}

void ConnectionPage::invalidate() {
    bar_valid_ = false;
    sig_valid_ = false;
    body_pending_ = false;
    match_valid_ = false;
    body_ = Body::None;
    body_n_ = 0;
    tail_cleared_ = false;
    close_done_ = false;
    body_clear_y_ = kFooterY;
    row_sig_.fill(0);
    slice_sig_.fill(0);
    now_sig_.fill(0);
    id_sig_ = thumb_sig_ = 0;
    actions_gap_cleared_ = false;
    status_.invalidate();
    if (view_ == View::Actions) ctx_.rows.invalidate();
}

Strip ConnectionPage::labels() const {
    const bool share = (tab_ == conn::Tab::Source && held::shown_caps().valid) || (tab_ == conn::Tab::Cable && held::cable_em().valid);
#if K2_TWIN
    const bool ts_run = ts_wait_ && twin_hw::inline_running();
#else
    constexpr bool ts_run = false;
#endif
    const sl::Id back = ((iq_asked_ && fusb302::interrogate_running()) || ts_run) ? sl::Stop : sl::Back;
    if (view_ == View::Overview) {
        const sl::Id up = tab_ == conn::Tab::Source ? sl::UpDim : sl::Up;
        const sl::Id dn = tab_ == conn::Tab::Sink ? sl::DnDim : sl::Dn;
        return {{back, up, share ? sl::OpenShare : sl::Open, dn}};
    }
    if (view_ == View::Spec) {
        return list_strip({{back, sl::Up, share ? sl::ActionsShare : sl::Actions, sl::Dn}}, first_, std::max(1, res_n_ - kPlaceRows + 1));
    }
    const int i = act_sel_;
    const bool valid = i >= 0 && i < n_items_;
    const bool reset_confirm = valid && items_[static_cast<std::size_t>(i)].act == conn::Act::ResetLink &&
                               before(ctx_.now, reset_armed_until_);
    const bool iq_confirm = tab_ == conn::Tab::Sink && valid && items_[static_cast<std::size_t>(i)].act == conn::Act::Identify &&
                            before(ctx_.now, iq_armed_until_);
#if K2_TWIN
    const bool ts_confirm = tab_ == conn::Tab::Sink && valid && items_[static_cast<std::size_t>(i)].act == conn::Act::TwinSave &&
                            before(ctx_.now, ts_armed_until_);
#else
    constexpr bool ts_confirm = false;
#endif
    const sl::Id ok = (reset_confirm || iq_confirm || ts_confirm) ? (share ? sl::ConfirmShare : sl::Confirm)
                    : valid ? sl::dim_if(conn::act_slot(items_[static_cast<std::size_t>(i)].act, false, share),
                                         !items_[static_cast<std::size_t>(i)].enabled)   // a greyed row: its verb greys too
                    : share ? sl::ShareLong : sl::None;
    Strip l = list_strip({{back, sl::Up, ok, sl::Dn}}, i, act_count());
    return l;
}

bool ConnectionPage::on_event(Event e) {
    const bool shrt = e.press == Press::Short;
#if K2_TWIN
    if (shrt && e.button == Button::Back && ts_wait_ && twin_hw::inline_running()) {
        twin_hw::inline_cancel();
        ts_wait_ = false;
        ctx_.toast.show(FooterTone::Caution, K2_PSV("Stopped. Link reset"), ctx_.now);
        sig_valid_ = false;
        update(ctx_.now);
        return true;
    }
#endif
    const bool iq_busy = iq_asked_ && fusb302::interrogate_running();
    if (shrt && e.button == Button::Back && iq_busy) {
        fusb302::interrogate_abort();
        iq_asked_ = false;
        set_op(K2_P("Cancelled"), ctx_.now);
        sig_valid_ = false;
        update(ctx_.now);
        return true;
    }
    if (shrt && e.button == Button::Back) {
        if (view_ == View::Spec) {
            if (!direct_spec_) {
                enter_actions();
                update(ctx_.now);
                return true;
            }
            return false;   // direct Spec (open_connection): let Ui leave cleanly
        }
        if (view_ == View::Actions) {
            ctx_.toast.clear();
            enter_overview(tab_);
            update(ctx_.now);
            return true;
        }
        return false;   // View::Overview: let Ui leave back to ring view
    }
    if (shrt && e.button != Button::Back) {
        if (view_ == View::Overview) {
            switch (e.button) {
            case Button::Plus:
                if (tab_ == conn::Tab::Source) tab_ = conn::Tab::Cable;
                else if (tab_ == conn::Tab::Cable) tab_ = conn::Tab::Sink;
                title_ = rail::place(static_cast<unsigned>(conn::place_of(tab_)));
                icon_ = place_icon(conn::place_of(tab_));
                sig_valid_ = false;
                update(ctx_.now);
                return true;
            case Button::Minus:
                if (tab_ == conn::Tab::Sink) tab_ = conn::Tab::Cable;
                else if (tab_ == conn::Tab::Cable) tab_ = conn::Tab::Source;
                title_ = rail::place(static_cast<unsigned>(conn::place_of(tab_)));
                icon_ = place_icon(conn::place_of(tab_));
                sig_valid_ = false;
                update(ctx_.now);
                return true;
            case Button::Ok:
                enter_actions();
                update(ctx_.now);
                return true;
            default: return false;
            }
        }
        switch (e.button) {
        case Button::Plus:
            if (view_ == View::Actions) {
                if (act_sel_ + 1 < act_count()) act_sel_++;
                ctx_.keep.place_sel[static_cast<int>(conn::place_of(tab_))] = static_cast<uint8_t>(act_sel_);
            } else if (first_ + kPlaceRows < res_n_) {
                first_++;
            }
            break;
        case Button::Minus:
            if (view_ == View::Actions) {
                if (act_sel_ > 0) act_sel_--;
                ctx_.keep.place_sel[static_cast<int>(conn::place_of(tab_))] = static_cast<uint8_t>(act_sel_);
            } else if (first_ > 0) {
                first_--;
            }
            break;
        case Button::Ok: {
            if (view_ == View::Spec) {
                enter_actions();
                update(ctx_.now);
                return true;
            }
            const int i = act_sel_;
            if (i < 0 || i >= n_items_) break;
            const conn::Item &it = items_[static_cast<std::size_t>(i)];
            if (it.act == conn::Act::Details) {
                enter_spec();
                update(ctx_.now);
                return true;
            }
            if (it.act == conn::Act::Bench) {   // a tool or a page of the place: it may replace this page, so nothing here is touched after
                const bench::Acts b = bench::actions(conn::place_of(tab_));
                if (it.arg >= 0 && it.arg < b.n) open_bench_act(*ctx_.ui, b.a[it.arg], ctx_.now);   // a blocked tool opens and says why
                return true;
            }
            if (it.enabled) activate(it, ctx_.now);
            else set_op(it.why, ctx_.now);
            if (ctx_.ui->menu() != Menu::Connection) return true;
            break;
        }
        default: return false;
        }
        if (view_ == View::Actions && (e.button == Button::Plus || e.button == Button::Minus)) {
            if (act_sel_ != 0) reset_armed_until_ = 0;
            const int at = act_sel_;
            if (at >= 0 && at < n_items_) {
                if (items_[static_cast<std::size_t>(at)].act != conn::Act::Identify) iq_armed_until_ = 0;
#if K2_TWIN
                if (items_[static_cast<std::size_t>(at)].act != conn::Act::TwinSave) ts_armed_until_ = 0;
#endif
                if (!items_[static_cast<std::size_t>(at)].enabled)
                    set_op(items_[static_cast<std::size_t>(at)].why, ctx_.now);
            }
        }
        sig_valid_ = false;
        update(ctx_.now);
        return true;
    }
    if (e.press == Press::Long && e.button == Button::Ok) {   // Share (QR): the shown tab's record
        if (tab_ == conn::Tab::Source) {
            share_caps(ctx_.now);
            if (ctx_.ui->menu() == Menu::Connection) update(ctx_.now);
            return true;
        }
        if (tab_ == conn::Tab::Cable) {
            share_cable(ctx_.now);
            if (ctx_.ui->menu() == Menu::Connection) update(ctx_.now);
            return true;
        }
        return false;
    }
    return false;
}

void ConnectionPage::set_op(const char *text, uint32_t now_ms, uint32_t ms) {
    op_.clear();
    op_.put(text);
    op_until_ = now_ms + ms;
    if (op_until_ == 0) op_until_ = 1;
    const std::string_view sv = op_.view();
    if (view_ != View::Actions && sv == "Device read") return;
    const FooterTone tone = (sv == "Cable saved" || sv == "Device read" || sv == "Rescanned (rebooted)") ? FooterTone::Ok
                          : (sv == "Flash error" || sv == "Library full" || sv == "Storage full" || sv == "Failed to read") ? FooterTone::Error
                          : (sv == "Power K2 via USB port" || sv == "OK again: resets link") ? FooterTone::Caution
                          : FooterTone::Info;
    ctx_.toast.show(tone, sv, now_ms, ms);
}

void ConnectionPage::share_caps(uint32_t now_ms) {
    const pd::SourceCaps &caps = held::shown_caps();
    if (!caps.valid) { set_op(K2_P("No caps yet"), now_ms); return; }
    const std::size_t len = qrshare::records::pdcaps(caps, ctx_.ui->share_buffer());
    ctx_.ui->open_share(qrshare::Type::PdCaps, qrshare::kSchemaPdCaps, "Source caps", len, now_ms);   // k2-plain: share title is memcpy'd
}

// The held cable as a share record (no quirk table: that belongs to a saved clone).
void ConnectionPage::share_cable(uint32_t now_ms) {
    const pd::Emarker &em = held::cable_em();
    if (!em.valid || em.num_vdos < 5 || (em.spec_rev != 1 && em.spec_rev != 2)) { set_op(K2_P("No cable read"), now_ms); return; }
    const emrec::Record rec = emrec::make({em.raw_vdos.data(), 5}, em.spec_rev, K2_P("Live cable"));
    const std::size_t len = qrshare::records::emarker(rec, K2_P("Live cable"), nullptr, ctx_.ui->share_buffer());
    ctx_.ui->open_share(qrshare::Type::Emarker, qrshare::kSchemaEmarker, "Live cable", len, now_ms);   // k2-plain: share title is memcpy'd
}

void ConnectionPage::build_items() {
    conn::ActFacts a;
    const pd::Link &link = ctx_.ui->link();
    a.inline_sink = link.inline_mode() || ctx_.inline_mode;
    a.reset_inline = ctx_.ui->link_reset_inline();
    a.attached = facts_.charger || facts_.inline_sink;
    // A device alone on the K2 (a dual-role phone): offer the active Identify there too (the driver presents Rd)
    a.alone = pd::identify_alone(a.inline_sink, ctx_.pm_online, ctx_.pm_online ? ctx_.vbus_fast_mv : -1,
                                 fusb302::caps_this_attach(), link.wait_kind());
    a.caps_valid = held::shown_caps().valid;
    a.cable_valid = held::cable_em().valid;
    a.cable_limited = rdintent::link_cable_limited(held::shown_caps(), claim_w());
    // The no-PD gate (ROADMAP 2026-11-10, Row C): with the settled verdict "no PD" a device on the line
    // cannot be identified. The alone path (a dual-role phone) is PD-capable and stays offered.
    a.pd_none = verdict_ == pd::PdVerdict::None && (facts_.inline_sink || facts_.sink_seen) && !a.alone;
    n_items_ = conn::place_actions(tab_, a, items_);
    // The place's tools carry the Bench's readiness: a blocked one is dimmed with its tag and the fact line says why.
    const SetupState ss = setup_state(ctx_);
    const bench::Acts b = bench::actions(conn::place_of(tab_));
    for (int i = 0; i < n_items_; i++) {
        conn::Item &it = items_[static_cast<std::size_t>(i)];
        if (it.act != conn::Act::Bench || it.arg < 0 || it.arg >= b.n || b.a[it.arg].kind != bench::ActKind::Tool) continue;
        const Readiness rd = tool_readiness(b.a[it.arg].arg, ss, ctx_.pm_online);
        it.enabled = rd.level != ToolLevel::Blocked;
        it.caution = rd.level == ToolLevel::Caution;
        it.why = rd.reason;
        it.tag = rd.level == ToolLevel::Ready ? "" : rd.tag;
    }
}

// Inline the Vconn read is refused by the driver (an inline K2 never transmits); the sniff method stays available and
// touches nothing.
void ConnectionPage::read_cable(uint32_t now_ms) {
    em_read_pending_ = false;
    const bool ran = ctx_.ui->run_action(Action::EmarkerScan, now_ms);
    if (ran && ctx_.em_found) {
        held::mark_cable_probed();
        if (view_ == View::Actions) exit_actions();   // the chip details are the result of the read
    } else if (ran && ctx_.em_listen_until != 0) {
        em_read_pending_ = true;
        set_op(K2_P("Listening..."), now_ms);
    } else {
        read_failed(now_ms);
    }
}

// A read that found nothing still opens the chip details when a cable record is held (they were one press away before
// Chip details merged into Read e-marker). The footer says it failed; with no record the menu stays.
void ConnectionPage::read_failed(uint32_t now_ms) {
    if (view_ == View::Actions && held::cable_em().valid) enter_spec();   // clears the toast: say it after
    set_op(K2_P("Failed to read"), now_ms);
}

void ConnectionPage::activate(const conn::Item &it, uint32_t now_ms) {
    if (!it.enabled) return;   // the status bar names the reason while the greyed item is selected
    switch (it.act) {
    case conn::Act::ResetLink: {
        const bool confirmed = before(now_ms, reset_armed_until_);
        reset_armed_until_ = 0;
        if (confirmed) wake_.spend(now_ms);   // a manual re-read takes the sleeping episode
        switch (ctx_.ui->link_reset(confirmed, now_ms)) {
        case Ui::LinkResetResult::NeedConfirm:
            reset_armed_until_ = now_ms + Ui::kConfirmWindowMs;
            set_op(K2_P("OK again: resets link"), now_ms, Ui::kConfirmWindowMs);
            ctx_.rows.invalidate();
            break;
        case Ui::LinkResetResult::SelfPowered:
            set_op(K2_P("Power K2 via USB port"), now_ms);
            break;
        case Ui::LinkResetResult::HardReset:
            set_op(K2_P("Resetting link..."), now_ms, 2500);
            enter_overview(tab_);
            break;
        case Ui::LinkResetResult::Cycled:
            set_op(K2_P("Rescanning..."), now_ms, 2500);
            enter_overview(tab_);
            break;
        case Ui::LinkResetResult::Busy:
            set_op(K2_P("Busy, retry"), now_ms, 1500);
            break;
        case Ui::LinkResetResult::NoLink:
            set_op(K2_P("No active link"), now_ms, 1500);
            break;
        }
        break;
    }
    case conn::Act::ReadEpr:
        switch (ctx_.ui->present_cable({ctcable::Kind::Builtin, 1}, now_ms)) {   // the built-in EPR 50V 5A, the CT dialog's default
        case Ui::PresentResult::Started:
        case Ui::PresentResult::Comeback:
            enter_overview(tab_);
            set_op(K2_P("Reading as EPR cable"), now_ms, 6000);
            break;
        case Ui::PresentResult::Inline: set_op(conn::kWhyLiveSink, now_ms); break;
        case Ui::PresentResult::Busy: set_op(K2_P("Busy, retry"), now_ms, 1500); break;
        case Ui::PresentResult::Refused: set_op(emkra::refuse_footer(fusb302::ra_refusal()), now_ms); break;
        }
        break;
    case conn::Act::Refresh:
        wake_.spend(now_ms);
        // Inline the K2 only listens (a re-read asks nothing of the charger or the device): say so, instead of a rescan that
        // shows nothing. "Ask device" is what asks.
        if (ctx_.ui->run_action(Action::PdRescan, now_ms))
            set_op(ctx_.ui->link().inline_mode() || ctx_.inline_mode ? K2_P("Inline: listens only") : K2_P("Rescanning..."), now_ms, 2500);
        else set_op(K2_P("Busy, retry"), now_ms, 1500);   // a negotiation in flight: the refresh waits for it
        break;
    case conn::Act::Details: break;
    case conn::Act::ShareCaps:
        share_caps(now_ms);
        return;
    case conn::Act::ReadCable:
        read_cable(now_ms);
        break;
    case conn::Act::SaveCable: {
        const emlib::Result r = storage::lib_save_current();
        set_op(r.err == emlib::Err::Ok ? (r.existed ? K2_P("Already saved") : K2_P("Cable saved"))
               : r.err == emlib::Err::Exists ? K2_P("Already saved")
               : r.err == emlib::Err::Full ? (storage::volume_full() ? K2_P("Storage full") : K2_P("Library full"))
               : r.err == emlib::Err::Invalid ? K2_P("No cable read") : K2_P("Flash error"), now_ms);
        break;
    }
    case conn::Act::SpoofAs:
        if (!ctx_.ui->push_menu(Menu::Spoof, now_ms)) set_op(K2_P("Test running"), now_ms);
        return;
    case conn::Act::SavedCables:
        if (!ctx_.ui->push_menu(Menu::Emarker, now_ms)) set_op(K2_P("Test running"), now_ms);
        return;
    case conn::Act::ShareCable:
        share_cable(now_ms);
        return;
    case conn::Act::Identify: {
        const bool inl = ctx_.ui->link().inline_mode() || ctx_.inline_mode;
        if (inl) {
            const bool confirm = before(now_ms, iq_armed_until_);
            iq_armed_until_ = 0;
            pd::IqFacts f{};
            f.inline_link = true;
            f.busy = ctx_.ui->ports_busy();
            f.confirmed = confirm;
            switch (fusb302::interrogate_start(f)) {
            case pd::IqRefusal::None:
                iq_asked_ = true;
                iq_have_ = true;
                iq_session_ = fusb302::session();
#if K2_TWIN
                twin_hw::mark_interrogated();   // "Save as twin" saves these answers without asking again
#endif
                op_.clear();
                op_until_ = 0;
                ctx_.toast.clear();
                break;
            case pd::IqRefusal::NeedConfirm:
                iq_armed_until_ = now_ms + Ui::kConfirmWindowMs;
                set_op(K2_P("OK again: resets link"), now_ms, Ui::kConfirmWindowMs);
                break;
            case pd::IqRefusal::SelfPowered: set_op(K2_P("Powered from VBUS"), now_ms); break;
            case pd::IqRefusal::OwnContract: set_op(K2_P("K2 holds contract"), now_ms); break;
            case pd::IqRefusal::Running:
            case pd::IqRefusal::Busy:
            case pd::IqRefusal::BadSpoof: set_op(K2_P("Busy, retry"), now_ms); break;
            case pd::IqRefusal::NoCc:
            case pd::IqRefusal::NotInline: set_op(K2_P("No device inline"), now_ms); break;
            }
            break;
        }
        const bool started = ctx_.ui->run_action(Action::Identify, now_ms);
        id_asked_ = started;
        if (!started) set_op(ctx_.id_no_device ? K2_P("No sink to ask") : K2_P("Identify refused"), now_ms);
        break;
    }
    case conn::Act::Bench: break;   // on_event opens it (it may leave this page)
#if K2_TWIN
    case conn::Act::TwinSave: twin_save(now_ms); break;
#endif
    }
    sig_valid_ = false;
}

#if K2_TWIN
namespace {
// The longest toasts below fill the 25-cell pill exactly: a longer one would be cut.
static_assert(sizeof("Learned. Contract changed") - 1 <= kFooterCells && sizeof("Charger resets when asked") - 1 <= kFooterCells &&
              sizeof("Saved. Best: learn inline") - 1 <= kFooterCells);
// The learn copy of docs/UI_SYSTEM.md section 9 for what a save stored, or why it stored nothing.
void say_learned(Toast &t, twin_hw::Learn how, const twin::Result &r, bool contract_changed, uint32_t now_ms, bool drp_alone = false) {
    if (how == twin_hw::Learn::Ok) {
        if (contract_changed) t.show(FooterTone::Caution, K2_PSV("Learned. Contract changed"), now_ms);
        else if (drp_alone && !r.unchanged) t.show(FooterTone::Caution, K2_PSV("Saved. Best: learn inline"), now_ms);
        else if (r.unchanged) t.show(FooterTone::Info, K2_PSV("Already known"), now_ms);
        else t.show(FooterTone::Ok, r.existed ? K2_PSV("Twin updated") : K2_PSV("Twin learned"), now_ms);
    } else if (how == twin_hw::Learn::Store) {
        t.show(FooterTone::Error, r.err == twin::Err::Full ? K2_PSV("Library full") : r.err == twin::Err::Floor ? K2_PSV("Storage full") : K2_PSV("Twin not stored"), now_ms);
    } else {
        t.show(FooterTone::Caution, K2_PSV("Nothing to learn from"), now_ms);
    }
}
}  // namespace

// OK on "Save as twin": what the K2 holds of the device is saved at once; else the device is asked inline (twin_hw::save_held),
// armed by the first OK because the run resets the link.
[[gnu::noinline]] void ConnectionPage::twin_save(uint32_t now_ms) {
    const bool confirm = before(now_ms, ts_armed_until_);
    ts_armed_until_ = 0;
    const twin_hw::SaveOut o = twin_hw::save_held(ctx_.ui->twin_ctx(now_ms), confirm);
    Toast &t = ctx_.toast;
    switch (o.what) {
    case twin_hw::SaveOut::What::Saved: say_learned(t, o.how, o.store, false, now_ms, o.drp_alone); break;
    case twin_hw::SaveOut::What::Asking:
        ts_wait_ = true;
        iq_have_ = true;   // the Sink tab shows the answers as they come, as after Ask device
        iq_session_ = fusb302::session();
        op_.clear();
        op_until_ = 0;
        t.clear();
        break;
    case twin_hw::SaveOut::What::NeedConfirm:
        ts_armed_until_ = now_ms + Ui::kConfirmWindowMs;
        t.show(FooterTone::Caution, K2_PSV("Resets the link. Confirm"), now_ms, Ui::kConfirmWindowMs);
        break;
    case twin_hw::SaveOut::What::Refused:
        t.show(FooterTone::Caution,
               o.refusal == pd::IqRefusal::SelfPowered ? K2_PSV("K2 runs on this VBUS")
               : o.refusal == pd::IqRefusal::OwnContract ? K2_PSV("K2 holds the contract")
               : (o.refusal == pd::IqRefusal::NoCc || o.refusal == pd::IqRefusal::NotInline) ? K2_PSV("Nothing to learn from")
                                                                                                : K2_PSV("Tool or test running"),
               now_ms);
        break;
    case twin_hw::SaveOut::What::Nothing: t.show(FooterTone::Caution, K2_PSV("Nothing to learn from"), now_ms); break;
    }
}

// The inline run "Save as twin" started is over: twin_hw::inline_poll saved what it learned, else the device never answered.
[[gnu::noinline]] void ConnectionPage::twin_save_end(uint32_t now_ms) {
    ts_wait_ = false;
    const twin_hw::InlineLearn &l = twin_hw::inline_learn();
    const pd::IqStatus &st = twin_hw::inline_status();
    if (!l.done || l.result.how == twin_hw::Learn::NoContract) {
        ctx_.toast.show(FooterTone::Caution,
                        st.why == pd::IqWhy::SourceResets     ? K2_PSV("Charger resets when asked")
                        : st.why == pd::IqWhy::SourceRestarts ? K2_PSV("Charger restarts on ask")
                                                              : K2_PSV("Device did not answer"),
                        now_ms);
        return;
    }
    say_learned(ctx_.toast, l.result.how, l.result.store, st.match == pd::IqMatch::Differs, now_ms);
}
#endif

// ---------------------------------------------------------------------------------------
// Sensing: facts and the passive topology
// ---------------------------------------------------------------------------------------

void conn::sense_passive(Facts &f, const UiContext &ctx, const pd::Link &link, const raguard::PeakWindow &guard) {
    // The same passive recipe the charger test's Ra guard uses: valid only while the K2 holds nothing on the
    // lines and VBUS is down (a charger waiting for a sink). Anything else is Unknown. Nothing here drives CC.
    raguard::Reading r;
    r.cc1_mv = guard.cc1();
    r.cc2_mv = guard.cc2();
    r.vbus_mv = ctx.pm_online ? ctx.vbus_fast_mv : -1;
    r.passive = !fusb302::rd_for_run_on() && !fusb302::ra_active() && !fusb302::self_powered() && !ctx.inline_mode && !link.inline_mode();
    f.topo = raguard::classify(r);
    f.wait = link.wait_kind();   // the one waiting classifier: the tab, the bar and the remote state read this
    f.cross = link.cc_cross();   // crossed CC through the K2: the same single verdict for the tab, the bar, Home and the remote
    f.charger = link.attached();
    f.cable = fusb302::emarker().valid;
    f.cable_fact = cablefact::classify(f.cable, fusb302::last_cable_read(), fusb302::pull_down());   // a silent chip is not "no e-marker"
    f.inline_sink = link.inline_mode();
    // A decoded Request or Sink_Capabilities was received from a sink (the engine only sees received
    // frames, so the K2's own trigger requests never set these): the sink stays seen after a power-role
    // swap and after the inline latch expires.
    f.sink_seen = fusb302::contract().valid || fusb302::sink_caps().valid;
    // The idle "source asleep" evidence: the settled open reading of the line that reads the standby signature
    // (the CC2 bias net at 1.69 V and a waiting charger's 3.3 V open Rp are outside the window), VBUS now, and
    // the Wake sleeping port setting (off = no idle Rd hold is running).
    const std::int32_t o1 = fusb302::open_cc_mv(1), o2 = fusb302::open_cc_mv(2);
    f.open_cc_mv = pd::standby_signature(o1) ? o1 : pd::standby_signature(o2) ? o2 : -1;
    f.vbus_mv = ctx.pm_online ? ctx.vbus_fast_mv : -1;
    f.wake_port_off = !fusb302::idle_wake();
    f.idle_rd_held = fusb302::idle_wake_line() != 0;
}

// No page on screen, so no peak window: one window holding the latest CC levels (the page's window holds up to 8).
// The verdicts that read the lines can differ from the page's for one sag; everything else is identical.
conn::Facts Ui::passive_facts() const {
    raguard::PeakWindow one;
    one.add(ctx_.analog ? ctx_.analog->cc1_mv : -1, ctx_.analog ? ctx_.analog->cc2_mv : -1);
    conn::Facts f;
    conn::sense_passive(f, ctx_, link_, one);
    return f;
}

// The Charger overview wakes a dark port (conn::wake_candidate: a sleeping source, a bank, or nothing at all) once per page open and per replug, through the Refresh path:
// the woken attach is a new session, so the survey's auto read runs on it once. Never while anything blocks the auto read.
void ConnectionPage::auto_wake(uint32_t now_ms) {
    if (fusb302::line_trial().live) return;   // the direct-plug fallback is moving our Rd on this attach: its own wake, not ours
    // Scrolling the ring past the page is not opening it (a cycle there would hold the ring for the toast): OK enters.
    const bool open = view_ == View::Overview && tab_ == conn::Tab::Source && !ctx_.ui->ring_view();
    // A spoof armed: the wake presents it (Ra + re-attach); a plain Rd would let the charger read no cable (Ui::present_armed).
    const bool spoof = emk_spoof::active();
    if (!wake_.step(wake_asleep_, open, ctx_.ui->auto_read_block(false, spoof) != pd::SvWhy::None, now_ms)) return;
    K2LOG("[UI] dark port: waking it from the Charger overview\n");
    if (spoof) {
        const Ui::PresentResult r = ctx_.ui->present_armed(now_ms);
        if (r == Ui::PresentResult::Started || r == Ui::PresentResult::Comeback) set_op(conn::tx::kWakingCharger, now_ms, 2500);
    } else if (ctx_.ui->wake_source()) {
        set_op(conn::tx::kWakingCharger, now_ms, 2500);   // a refusal stays silent: the episode is spent
    }
}

void ConnectionPage::sense(uint32_t now_ms) {
    const pd::Link &link = ctx_.ui->link();
    if (!guard_primed_ || uint32_t(now_ms - guard_t_) >= raguard::kSampleMs) {
        guard_.add(ctx_.analog ? ctx_.analog->cc1_mv : -1, ctx_.analog ? ctx_.analog->cc2_mv : -1);
        guard_t_ = now_ms;
        guard_primed_ = true;
    }
    held::poll(now_ms, link.inline_mode());
    if (survey::state().ran() && survey::state().got() > 0) held::mark_charger_probed();
    conn::Facts raw_f;
    conn::sense_passive(raw_f, ctx_, link, guard_);
    // Before the held offers count as a charger below: a charger pulled with the cable left in is the scene the check is for.
    port_quiet_ = conn::classify_port_sense(raw_f) == conn::PortSense::NoCharger && !raw_f.sink_seen && !raw_f.idle_rd_held;
    // The wake reads the port too, not the held list: a read charger whose attach was released shows LAST and is dark (HW 2026-12-03).
    const bool wakeable = conn::wake_candidate(raw_f);
    const conn::PortSense wake_ps = wake_sense_.commit(conn::classify_port_sense(raw_f), now_ms);
    // The charger went quiet but its offers are held: the Overview and Source views keep showing them.
    if ((view_ == View::Overview || tab_ == conn::Tab::Source) && !raw_f.charger && held::showing_held()) raw_f.charger = true;
    if (held::cable_em().valid) raw_f.cable = true;   // a read cable stays after it is unplugged
    // The wake rule is the facts of this tick held 600 ms (a page opened on a dark port waits too); the sense below stays the words.
    const conn::PortSense stable_ps = port_sense_.commit(conn::classify_port_sense(raw_f), now_ms);
    if (wakeable) {
        if (!asleep_run_) { asleep_run_ = true; asleep_since_ = now_ms; }
        wake_asleep_ = uint32_t(now_ms - asleep_since_) >= conn::DebouncedSense::kHoldMs;
    } else {
        asleep_run_ = wake_asleep_ = false;
    }
    // A replug re-arms the wake; our own Rd, re-read attach and its release do not.
    const bool trial = fusb302::line_trial().live;
    const bool own = fusb302::rd_for_run_on() || fusb302::reread_own_hold() || trial;
    // A trial that let go on a dark port woke nothing (HW 2026-12-03: Baseus replug): the overview's wake gets the attach.
    if (trial_was_live_ && !trial && raw_f.vbus_mv >= 0 && raw_f.vbus_mv < raguard::kVbusAttachedMv) wake_.rearm();
    trial_was_live_ = trial;
    wake_.sense(wake_ps, raw_f.vbus_mv >= raguard::kVbusAttachedMv, own, now_ms);
    conn::apply_port_sense(raw_f, stable_ps);
    facts_ = raw_f;
    // The one "PD present" verdict of this attach, cached for build_items / paint_body / the tests.
    verdict_ = link.pd_verdict();
    none_why_ = link.pd_none_why();
}

// The bare-cable unplug check (k2/pd/cable_presence.hpp) on the Link overview (the ring view included: it is on screen) and the
// Cable place. Every guard of the inline do-not-disturb rule first; the driver's own ra_probe refusals are the last gate.
void ConnectionPage::cable_presence(uint32_t now_ms) {
    const pd::Link &link = ctx_.ui->link();
    cablepres::Gate g;
    g.shown = (view_ == View::Overview || (view_ == View::Spec && tab_ == conn::Tab::Cable)) && ctx_.ui->paint_enabled();
    g.cable_live = link.cable_scanned() && !link.cable_stale() && held::cable_em().valid;
    g.vbus_dark = ctx_.pm_online && ctx_.vbus_fast_mv >= 0 && ctx_.vbus_fast_mv < raguard::kVbusAttachedMv;
    g.detached = !link.attached();
    g.not_inline = !link.inline_mode() && link.inline_cause() == pd::InlineCause::None && !ctx_.inline_mode &&
                   !fusb302::sink_downstream();
    g.port_quiet = port_quiet_;
    g.free = true;
    if (cablepres::clear(g))   // the costlier owners only once the cheap guards hold
        g.free = ctx_.ui->auto_read_block() == pd::SvWhy::None && !emk_spoof::active() && !ctx_.em_scanning && ctx_.em_listen_until == 0 &&
                 !em_read_pending_ && !id_asked_ && !iq_asked_ && !ts_busy() && !survey::running();
    const cablepres::Act act = presence_.step(g, fusb302::cable_answered().orientation == 1, now_ms);
    if (act == cablepres::Act::None) return;
    const bool look = act == cablepres::Act::Look;
    const cablepres::Seen s = look ? cablepres::seen_cc2(ctx_.analog ? ctx_.analog->cc2_mv : -1)
                                   : cablepres::seen(fusb302::presence_probe());
    if (!presence_.take(s)) return;
    K2LOG("[CABLE] presence: cable gone, the read is LAST (idle cc2=%u)\n", unsigned(look));   // 0 = the pull-down probe
    ctx_.ui->cable_gone();
}

// ---------------------------------------------------------------------------------------
// Rows
// ---------------------------------------------------------------------------------------

namespace {

// Layout (Option B 208x240): identity block (kit::kIdY..kPlaceListY-1), then a place list of 9 x 21 px rows
// (12 px dim key at x 4, 16 px value at x 52) with a 4 px scrollbar lane on the right.
constexpr int16_t kRowPitch = 21, kValX = 52, kKeyX = 4;
constexpr int kMaxList = 9;
constexpr int kValCells = (208 - kValX - 4) / 8;   // 19 cells of S16 in the value column
constexpr int kVisRows = kMaxList;   // row_sig_ capacity in ConnectionPage
static_assert(conn::kStatusCells <= 27, "the survey texts fit the status buffer");
// The Cable tab's Replied row: every orientation and table row fits the value column, and the 12 px key fits the
// 48 px before it (6 px per cell) with a 4 px gap.
// k2-plain-begin: constexpr fit checks over plain samples
constexpr bool answered_rows_fit() {
    for (std::uint8_t o = 1; o <= 2; o++)
        for (std::size_t i = 0; i < emk_variant::kAttempts; i++)
            if (emk_variant::short_text(emk_variant::answered_from(o, i)).view().size() > static_cast<std::size_t>(kValCells)) return false;
    return std::string_view("Replied").size() * 6 + 4 <= static_cast<std::size_t>(kValX - kKeyX);
}
static_assert(answered_rows_fit(), "the Replied row's key and value fit their columns");
// The Cable tab's full-read rows: every key fits the 12 px key column and the fixed texts the value column. Appended
// tags go through put_if_fits / put_tag; the table texts (U3 power, TBT speed) are walked by test_ui_no_truncation.
constexpr bool cable_full_rows_fit() {
    for (std::string_view k : {"Temp", "U3 pwr", "Build", "USB", "Lanes", "SVIDs", "SVIDs 2", "TBT3", "TBT ext", "DP", "DP pins",
                               "Mode", "Mode 2", "Plug 2"})
        if (k.size() * 6 + 4 > static_cast<std::size_t>(kValX - kKeyX)) return false;
    return std::string_view("max 255C off 255C").size() <= static_cast<std::size_t>(kValCells) &&
           std::string_view("Optical retimer").size() <= static_cast<std::size_t>(kValCells);
}
static_assert(cable_full_rows_fit(), "the Cable tab's full-read rows fit their columns");
// k2-plain-end

// A value row. `cut` > 0 splits the value there: the head in `c`, the tail (a current, or watts) in `ct`; so a "20/28V 5A" line
// reads in unit colours. 0 = one colour.
// The rows are built in order and only the window is kept: `skip` rows are counted and dropped, the next kCap stored, the rest
// counted. A place page builds twice - once to count (skip = kCountOnly), once for the window it then shows.
struct Rows {
    struct R {
        const char *key = ""; StrBuf<28> v; uint16_t c = kText, ct = kAmp; uint8_t cut = 0;
    };
    static constexpr int kCap = kMaxList;
    static constexpr int kCountOnly = 1 << 14;
    R r[kCap];
    R spill;   // rows outside the window land here and are dropped
    R *open = &spill;
    int n = 0;       // rows stored (the window)
    int total = 0;   // rows built
    int skip = 0;    // rows before the window
    void reset(int from) { n = 0; total = 0; skip = from; open = &spill; }
    StrBuf<28> &add(const char *key, uint16_t c = kText) {
        R &x = push();
        x.key = key; x.c = c;
        open = &x;
        return x.v;
    }
    R &push() {
        const bool in = total++ >= skip && n < kCap;
        R &x = in ? r[n++] : spill;
        x = R{};
        open = &x;
        return x;
    }
    void cut_at(uint8_t n, uint16_t tail) { open->cut = n; open->ct = tail; }   // the open row's tail (a current, or watts) from cell n
    void colour(uint16_t c) { open->c = c; }                                       // recolours the open row
};

struct TabData {
    const MatchResult *r;
    const pd::SourceCaps *caps;
    std::span<const uint32_t> sink;
    usblink::Link ul;
    bool waiting, k2_sink, k2_sink_ok;
    bool in_use = false;    // possibly inline: the line is live and a device behind the K2 may be using it
    fastcharge::Protocol fc;
    int32_t vbus_mv = -1;   // the fast VBUS reading in 100 mV steps (what the Type-C row shows), -1 unknown
    int32_t ibus_ma = -1;   // debounced |IBUS| magnitude (50 mA < 1 A, 100 mA >= 1 A), -1 unknown
    uint32_t live_mw = 0;   // vbus_mv * ibus_ma / 1000 when both are known
    uint32_t vooc = 0;      // the Sink tab's raw VOOC note (ConnectionPage::vooc_), 0 = no live session
    bool iq_ok = false;     // fusb302::interrogate_status() belongs to the current session
    int32_t cable_mohm = -1;   // measured cable resistance in milliohms, -1 = none
    // The shown data belongs to a session that ended: the charger detached, the cable was read before the last CC detach, the
    // sink that sent the Request left. The slices show it grey with a LAST pill.
    bool stale_charger = false, stale_cable = false, stale_sink = false;
};

int32_t current_cable_mohm(const UiContext &ctx) {
    if (ctx.cable_mode == cable_r::Mode::Kelvin && ctx.kelvin) return ctx.kelvin->total_mohm;
    if (const auto est = ctx.cable.estimate()) return static_cast<int32_t>(est->mohm);
    return -1;
}

// The Type-C row's VBUS: the un-averaged reading, 100 mV steps (the row's resolution), -1 when the
// monitor is offline or VBUS is down.
int32_t typec_vbus_mv(bool pm_online, int32_t vbus_fast_mv) {
    if (!pm_online || vbus_fast_mv < 1000) return -1;
    return (vbus_fast_mv / 100) * 100;
}

// Quantized live current magnitude for Overview inline power fallbacks (50 mA steps < 1 A, 100 mA >= 1 A).
int32_t typec_ibus_ma(bool pm_online, int32_t current_ma) {
    if (!pm_online) return -1;
    const uint32_t ma = power::abs_sat(current_ma);
    if (ma < 25u) return 0;
    if (ma < 1000u) return static_cast<int32_t>(round::snap_u32(ma, 50u));
    return static_cast<int32_t>(round::snap_u32(ma, 100u));
}

uint16_t conf_colour(const usblink::Link &l) {
    return l.conf == usblink::Confidence::Negotiated ? kOk : l.conf == usblink::Confidence::Advertised ? kCaution : kFaint;
}

void put_id(StrBuf<28> &v, uint16_t vid, uint16_t pid, const char *vendor) {
    v.put_hex(vid, 4).put_char(':').put_hex(pid, 4);
    // The ids always show; the vendor name only when the whole name fits the value column (never a cut name).
    if (vendor && pd::vendor_known(vendor) && v.size() + 1 + std::strlen(vendor) <= static_cast<std::size_t>(kValCells))
        v.put_char(' ').put(vendor);
}

// Appends `tag` only when it fits the value column whole.
void put_if_fits(StrBuf<28> &v, std::string_view tag) {
    char dec[24];
    tag = strpack::unpack(tag, dec);   // measured below
    if (v.view().size() + tag.size() <= static_cast<std::size_t>(kValCells)) v.put(tag);
}

// Appends `tag` with a separating space when `v` is non-empty, only if it fits `kValCells`.
void put_tag(StrBuf<28> &v, std::string_view tag) {
    char dec[24];
    tag = strpack::unpack(tag, dec);   // measured below
    if (v.view().empty()) {
        put_if_fits(v, tag);
        return;
    }
    if (v.view().size() + 1 + tag.size() <= static_cast<std::size_t>(kValCells))
        v.put_char(' ').put(tag);
}

// Appends a Manufacturer_Info row (VID:PID alongside name clipped to kValCells, or VID:PID alone).
void put_mfr_row(Rows &R, const char *key, const pd::ManufacturerInfo &mfr) {
    if (mfr.name[0]) {
        StrBuf<28> &v = R.add(key, kText);
        if (pd::real_vid(mfr.vid)) v.put_hex(mfr.vid, 4).put_char(':').put_hex(mfr.pid, 4).put_char(' ');
        for (std::size_t i = 0; i < sizeof mfr.name && mfr.name[i] && v.view().size() < static_cast<std::size_t>(kValCells); i++)
            v.put_char(mfr.name[i]);
    } else if (mfr.vid || mfr.pid) {
        put_id(R.add(key, kText), mfr.vid, mfr.pid, nullptr);
    }
}

// "9V 3A", "PPS 8.88V 2.05A", "AVS 20V 5A", "BAT 15V 45W": what the sink asked for, the kind of offer for a range or a
// battery one (its position is the shell's: k2_remote identity / trace). The longest, "PPS 21.12V 3.25A", is 16 cells.
void put_request(StrBuf<28> &v, const MatchResult &r, const pd::SourceCaps &caps) {
    const pd::Pdo *p = r.want_pos > 0 && r.want_pos <= caps.num_pdos ? &caps.pdos[r.want_pos - 1] : nullptr;
    const pd::PdoType ty = p ? p->type : pd::PdoType::Fixed;
    if (ty != pd::PdoType::Fixed) v.put(ty == pd::PdoType::Pps ? "PPS " : ty == pd::PdoType::Avs ? "AVS " : "BAT ");
    put_v(v, r.want_mv);
    v.put("V ");
    if (ty == pd::PdoType::Battery) v.put_u32(round::mw_to_w(r.want_mw)).put_char('W');
    else put_a(v, r.want_ma);
}

// USB / Alt rows of the live link: the data speed always, then the alt mode (entered green, advertised
// amber). With no alt mode at all the Alt row would only show "-", so it is dropped and the freed row
// lets the Proto row survive the 9-row cap.
void link_rows(Rows &R, const TabData &d) {
    std::array<char, usblink::kUiMaxChars + 1> ub{}, ab{};
    usblink::format_speed(d.ul, ub);
    R.add("USB", conf_colour(d.ul)).put(ub.data());
    const usblink::AltState as = usblink::format_alt(d.ul, ab);
    if (as == usblink::AltState::None) return;
    R.add("Alt", as == usblink::AltState::Entered ? kOk : kCaution).put(ab.data());
}

// "Proto Xiaomi PD": the vendor PROTOCOL one side lists by SVID (names only; the row is left out when there is none).
// `vdm` is that side's own answers: the source's (fusb302::vdm) on the Source tab, the sink's (sink_vdm) on the Sink tab.
void proto_row(Rows &R, const pd::VdmInfo &vdm) {
    StrBuf<kValCells + 1> t;   // protocol_text keeps whole names within what it is given
    if (conn::protocol_text(std::span<const uint16_t>(vdm.svids.data(), vdm.num_svids), t)) R.add(K2_P("Proto"), kEnergy).put(t.view());
}

// One Line of the offer model as a row: volts in kVolt, the tail (a current, or the watts of an AVS) in its own colour.
void put_line(Rows &R, const offers::Line &l) {
    R.add(l.key, l.dim ? kFaint : kVolt).put(l.text);
    if (l.cut) R.cut_at(l.cut, l.tail_watts ? kWatt : kAmp);
}

// Only one tab builder runs per paint, but inlined all three their locals add up in paint_body()'s frame,
// which already holds the Rows (stack budget, tools/stack_depth.py).
[[gnu::noinline]] void source_rows(Rows &R, const TabData &d) {
    const MatchResult &r = *d.r;
    const pd::Identity &id = fusb302::vdm().identity;
    if (d.waiting) {
        R.add("PD", kFaint).put(K2_P("Waiting for caps..."));
        return;
    }
    const pd::SourceCaps &caps = *d.caps;
    const bool traffic = fusb302::pd_traffic();
    if (r.caps_seen) {
        // The headline and chips carry the revision and the watts; the rows are the four offer groups, then who made them.
        auto emit = [&R](const offers::Line &l) { put_line(R, l); };
        offers::rows(caps, static_cast<std::size_t>(r.rows), held::epr_raw(), offers::epr_capable(caps),
                     conn::sv_word(survey::state().entry(pd::SvField::EprList)), kValCells, emit);
        if (r.request_seen) put_request(R.add("Used", kOk), r, caps);
    }
    const pd::VidPid vp = pd::resolve_vid_pid(id, fusb302::ext());
    if (vp.valid()) {
        const pd::VendorName vn = (id.valid && pd::real_vid(id.vid)) ? id.vendor : pd::vendor_find(vp.vid);
        put_id(R.add("ID"), vp.vid, vp.pid, vn.c_str());
    } else {   // the row says why it is empty: not asked yet (Refresh reads it), asking, no answer, not supported...
        const char *w = conn::sv_word(survey::state().entry(pd::SvField::Identity));
        R.add("ID", kFaint).put(w[0] ? w : K2_P("n/a"));
    }
    if (r.caps_seen) {
        if (caps.spec_rev != 1 && caps.spec_rev != 2) R.add("PD", kFaint).put(K2_P("no PD"));
    } else if (!traffic && (r.typec_ma || r.typec_rp)) {
        R.add("PD", kFaint).put(d.in_use ? K2_P("none, in use") : "none");
        // A Type-C Rp advertisement exists (the source is attached): show it with the measured VBUS
        // and the advertised current, a default-USB Rp included.
        StrBuf<28> &v = R.add(K2_P("Type-C"), kText);
        typec_row_text(d.vbus_mv, r.typec_ma, v);
    } else {
        R.add("PD", kFaint).put(traffic ? K2_P("active, no caps") : d.in_use ? K2_P("none, in use") : K2_P("no caps yet"));
    }
    if (!r.caps_seen && legacy_row_protocol(d.fc)) {   // legacy fast-charge protocols the K2 detected
        StrBuf<6> fcn;
        fc_pill_text(d.fc, fcn);
        if (!fcn.view().empty() && d.fc != fastcharge::Protocol::Pending) R.add(K2_P("Legacy"), kEnergy).put(fcn.view());
    }
    link_rows(R, d);
    proto_row(R, fusb302::vdm());
    // Lab-only Apple readout (armed by `k2_remote apple-read`): the product and fw/hw of this attach.
    // The readout resets on detach, so the rows disappear with it.
    const pd::AppleInfo &ap = fusb302::apple_info();
    if (ap.valid) {
        R.add(K2_P("Apple"), kEnergy).put(ap.product[0] ? ap.product.data() : ap.maker.data());
        StrBuf<28> &fw = R.add(K2_P("fw/hw"), kText);
        fw.put("fw ").put(ap.fw.data());
        if (ap.hw[0]) fw.put(" hw ").put(ap.hw.data());
    }
}

void cable_full_rows(Rows &R, const pd::Emarker &em);

[[gnu::noinline]] void cable_rows(Rows &R, const TabData &d) {
    const pd::Emarker &em = held::cable_em();
    put_id(R.add("ID"), em.vid, em.pid, em.vendor_str.c_str());
    StrBuf<28> &sp = R.add(K2_P("Speed"), kText);
    char sb[24];
    pdtabs::speed_short(sb, em.speed_str ? em.speed_str : "n/a");
    sp.put(sb);
    // The lane and Thunderbolt / USB4 tags follow while they fit; the speed itself is always whole.
    if (em.is_active && em.vdo2_valid && em.usb_lanes == 2) put_if_fits(sp, " x2");
    if (em.vid == 0x8087 || held::cable_thunderbolt()) { if (sp.view().substr(0, 2) != "TB") put_if_fits(sp, " TB"); }
    else if (em.usb4_supported && sp.view().substr(0, 4) != "USB4") put_if_fits(sp, K2_P(" USB4"));
    put_a(R.add(K2_P("Current"), kAmp), uint32_t(em.max_current_a) * 1000);
    StrBuf<28> &volt = R.add(K2_P("Voltage"), kVolt);
    volt.put_u32(em.max_voltage_v).put_char('V').put_char(' ').put_u32(em.max_power_w).put_char('W');
    R.add("EPR", em.epr_capable ? kOk : kDim).put(em.epr_capable ? "yes" : "no");
    StrBuf<28> &ty = R.add("Type", kText);
    ty.put(em.is_active ? K2_P("Active") : K2_P("Passive"));
    ty.put(em.type_c_plug ? K2_P(", Type-C") : K2_P(", captive"));
    if (em.vconn_required) R.add(K2_P("VCONN"), kText).put(K2_P("required"));
    if (d.cable_mohm >= 0) {
        char rb[16];
        cable_r::fmt_mohm(rb, static_cast<uint32_t>(d.cable_mohm));
        R.add("Res.", kText).put(rb);
    }
    R.add(K2_P("Length"), kText).put(em.latency_str ? em.latency_str : "n/a");
    // How the cable answered the read ("A, PD3, SVDM 1.0"): only when this firmware's scan found it (a clone's or
    // an older reading has none). With VCONN required this is the ninth and last row.
    const emk_variant::Text ans = emk_variant::short_text(held::cable_answered());
    if (!ans.view().empty()) R.add(K2_P("Replied"), kDim).put(ans.view());
    cable_full_rows(R, em);
}

// "INTEL/TB +3", "2 unnamed": the named SVIDs as whole names, then how many more (unnamed or past the row); the numbers are the shell's
// (k2_remote identity / emarker). The Source, Sink and Cable tabs' SVIDs rows.
void put_svid_list(StrBuf<28> &v, const std::uint16_t *s, std::size_t n) {
    std::size_t shown = 0;
    for (std::size_t i = 0; i < n; i++) {
        const pd::VendorName nm = pd::svid_find(s[i]);
        if (nm.empty()) continue;
        const std::size_t after = v.view().size() + (shown ? 1 : 0) + nm.view().size();
        if (after + (shown + 1 < n ? 3 : 0) > static_cast<std::size_t>(kValCells)) continue;
        if (shown) v.put_char(' ');
        v.put(nm.view());
        shown++;
    }
    if (shown == n) return;
    if (shown) v.put(" +").put_u32(static_cast<uint32_t>(n - shown));
    else v.put_u32(static_cast<uint32_t>(n)).put(K2_P(" unnamed"));
}

// The active cable's VDO 2 rows (temperatures, U3 power, build, USB, lanes); each only when the cable stated it.
void cable_active_rows(Rows &R, const pd::Emarker &em) {
    if (em.max_temp_c || em.shutdown_temp_c)
        R.add("Temp", kText).put("max ").put_u32(em.max_temp_c).put(K2_P("C off ")).put_u32(em.shutdown_temp_c).put_char('C');
    R.add(K2_P("U3 pwr"), kText).put(cable_full::u3_power_text(em.u3_power));
    const bool v13 = em.vdo_version >= 3;
    const cable_full::ActiveExtra x = cable_full::decode_active_extra(em.raw_vdos[5], v13);
    if (v13) {
        StrBuf<28> &b = R.add(K2_P("Build"), kText);
        b.put(x.optical ? K2_P("Optical") : K2_P("Copper")).put(x.retimer ? K2_P(" retimer") : K2_P(" redriver"));
        if (em.optical_isolated) put_if_fits(b, " iso");
    }
    StrBuf<28> &u = R.add("USB", kText);
    if (x.usb2) u.put("USB2");
    if (x.usb32) put_tag(u, "USB3");
    if (em.usb4_supported) put_tag(u, "USB4");
    StrBuf<28> &l = R.add(K2_P("Lanes"), kText);
    l.put_u32(em.usb_lanes).put(em.usb_lanes == 1 ? K2_P(" lane") : K2_P(" lanes")).put(em.usb_gen2 ? K2_P(" Gen2+") : K2_P(" Gen1"));
    if (x.hub_hops) {
        const char hub[] = {' ', 'h', 'u', 'b', ' ', static_cast<char>('0' + x.hub_hops), 0};   // hops are 1..3
        put_if_fits(l, hub);
    }
    if (x.asym) put_if_fits(l, K2_P(" asym"));
}

// What a plug answered after its identity: SVIDs, then the decoded Thunderbolt and DisplayPort modes or raw words.
// SOP'' (`second`) keeps raw words and the "2" keys.
void cable_plug_rows(Rows &R, const cable_full::Plug &p, bool second) {
    if (p.svids_ack) {
        StrBuf<28> &v = R.add(second ? K2_P("SVIDs 2") : K2_P("SVIDs"), kText);
        if (p.nsvid) put_svid_list(v, p.svid.data(), p.nsvid);
        else v.put("none");
    }
    for (unsigned i = 0; i < p.nsvid && i < cable_full::kMaxSvids; i++) {
        if (!(p.mode_ack >> i & 1u)) continue;
        const std::uint32_t m = p.mode[i];
        if (second || (p.svid[i] != cable_full::kSvidTbt && p.svid[i] != cable_full::kSvidDp)) {
            continue;   // an undecoded mode word is the shell's (k2_remote emarker)
        } else if (p.svid[i] == cable_full::kSvidTbt) {
            const cable_full::Tbt t = cable_full::decode_tbt(m);
            StrBuf<28> &v = R.add("TBT3", kText);
            v.put(cable_full::tbt_speed_text(t.speed)).put(t.active ? K2_P(" active") : K2_P(" passive"));
            if (t.rounded) put_if_fits(v, " rnd");
            StrBuf<28> e;
            if (t.optical) put_tag(e, K2_P("optical"));
            if (t.retimer) put_tag(e, K2_P("retimer"));
            if (t.uni_training) put_tag(e, "uni");
            if (!e.view().empty()) R.add(K2_P("TBT ext"), kText).put(e.view());
        } else {
            const cable_full::Dp d = cable_full::decode_dp(m);
            StrBuf<28> &v = R.add("DP", kText);
            v.put(cable_full::dp_rate_text(d));
            put_tag(v, cable_full::dp_cable_text(d.cable));
            if (d.pins) {
                StrBuf<28> &pn = R.add(K2_P("DP pins"), kText);
                for (unsigned k = 0; k < 6; k++)
                    if (d.pins >> k & 1u) { if (!pn.view().empty()) pn.put_char(' '); pn.put_char(char('A' + k)); }
            }
        }
    }
}

void cable_full_rows(Rows &R, const pd::Emarker &em) {
    if (em.is_active && em.vdo2_valid) cable_active_rows(R, em);
    const cable_full::Full &f = held::cable_extra();
    if (!f.valid) return;
    cable_plug_rows(R, f.p1, false);
    if (f.id2_ack) {
        put_id(R.add(K2_P("Plug 2"), kText), static_cast<std::uint16_t>(f.id2[0]), static_cast<std::uint16_t>(f.id2[2] >> 16), nullptr);
        cable_plug_rows(R, f.p2, true);
    }
}

void sink_pdo_rows(Rows &R, std::span<const uint32_t> sink) {
    auto emit = [&R](const offers::Line &l) { put_line(R, l); };
    offers::FixedRun run("PD");
    for (uint32_t raw : sink) {
        const pd::Pdo p = pd::decode_pdo(raw);
        if (p.type == pd::PdoType::Fixed) run.add(p, kValCells, emit);
    }
    run.flush(emit);

    for (uint32_t raw : sink) {
        const pd::Pdo p = pd::decode_pdo(raw);
        if (p.type == pd::PdoType::Pps || p.type == pd::PdoType::Avs) offers::range_line(p.type == pd::PdoType::Pps ? "PPS" : "AVS", p, false, emit);
    }

    for (uint32_t raw : sink) {
        const pd::Pdo p = pd::decode_pdo(raw);
        if (p.type != pd::PdoType::Battery) continue;
        StrBuf<28> &v = R.add(K2_P("BatPDO"), kVolt);
        if (p.min_mv != p.max_mv) { put_v(v, p.min_mv); v.put_char('-'); }
        put_v(v, p.max_mv);
        v.put("V ");
        v.put_u32(round::mw_to_w(p.max_mw)).put_char('W');
    }
}

// The match summary as two list rows, worded by who holds the number down (pdtabs::power_line / data_line):
// "Pwr 18W of 100W" (the sink draws part of the offer), "Pwr 60W by cable", "Data 5G of 10G". On a link
// without a decoded PD contract the Pwr row is the Type-C default budget instead, labelled as a budget
// ("Pwr up to 2.5W", pdtabs::budget_line): never a bare wattage that reads as a measurement. The row is
// amber only when the cable is what limits the link; a sink that draws less than it is offered is the
// normal state.
// The cable holds the power down, judged in the kind of the live contract (pdtabs::cable_limits_power): a 105W charger whose
// best fixed offer is 100W is not held down by a 100W cable on a fixed contract.
bool cable_power_limits(const MatchResult &r, uint32_t cable_w, uint32_t cable_v, uint32_t cable_a) {
    return pdtabs::cable_limits_power(r.kind_mw, r.kind_mv, r.kind_ma, cable_w, cable_v, cable_a);
}

[[gnu::noinline]] void strip_rows(Rows &R, const MatchResult &r, const usblink::Link &ul) {
    const pd::Emarker &em = fusb302::emarker();
    const bool attached = r.caps_seen || r.typec_ma;
    {   // power
        StrBuf<28> &v = R.add("Pwr", kText);
        if (!attached) v.put(K2_P("n/a"));
        else if (!r.caps_seen) {
            // No decoded PD contract: the only figure is the Type-C default budget (5 V x the advertised
            // current), and without PD there is no e-marker either, so no cable term. Budget wording, exact.
            char line[24];
            pdtabs::budget_line(line, r.typec_ma);
            v.put(line);
        } else {
            pdtabs::Terms t;
            t.source = static_cast<int32_t>(round::mw_to_w(r.src_max_mw));
            if (em.valid) t.cable = em.max_power_w ? em.max_power_w : em.max_voltage_v * em.max_current_a;
            else t.cable = 60;   // no e-marker: 3 A at 20 V assumed
            // Judged in the contract's kind: a cable that carries the kind's best offer is not a term ("65W of 105W").
            if (!(em.valid ? cable_power_limits(r, uint32_t(t.cable), em.max_voltage_v, em.max_current_a) : cable_power_limits(r, 60, 20, 3)))
                t.cable = pdtabs::kUnknown;
            if (r.request_seen) t.sink = static_cast<int32_t>(round::mw_to_w(r.want_mw));
            char line[24];
            bool warn = false;
            pdtabs::power_line(line, t, !em.valid, warn);
            v.put(line);
            if (warn) R.colour(kCaution);
        }
    }
    {   // data: only when it says something the USB row does not. A plain rate ("480M": sink-only known,
        // or cable and sink agree) or "?" would just repeat the USB row, so the row is omitted; "5G of 10G",
        // "5G by cable", "10G cable" and "+DP" stay.
        pdtabs::Terms t;
        if (em.valid) t.cable = pdtabs::cable_mbps(em.raw_vdos[4] & 7, em.vid);
        if (ul.family != usblink::Family::Unknown && ul.mbps > 0) t.sink = static_cast<int32_t>(ul.mbps);
        const pdtabs::Limited lim = pdtabs::limit(t);
        const bool informative = lim.value >= 0 &&
            (lim.limit != pdtabs::Who::None || ul.dp || (t.cable >= 0 && t.sink < 0));
        // The Data row only when it says something the USB row does not (nothing known -> no row at
        // all, the same rule as the plain-rate case above).
        if (attached && informative) {
            StrBuf<28> &v = R.add("Data", kText);
            char line[24];
            bool warn = false;
            pdtabs::data_line(line, t, ul.dp, warn);
            v.put(line);
            if (warn) R.colour(kCaution);
        }
    }
}

// The inline VOOC monitor (`note` = ConnectionPage::vooc_: 1<<16 | the last r82 word; 0 = no live session): a live session
// in words; the raw words are the shell's (k2_remote vooc).
void vooc_row(Rows &R, uint32_t note) {
    if (!note) return;
    R.add("VOOC", kDim).put((note & 0xFFFFu) == vooc::kNoReply ? K2_P("no reply yet") : K2_P("live"));
}

void put_dwh(StrBuf<28> &v, uint16_t dwh) {
    v.put_u32(dwh / 10u).put_char('.').put_u32(dwh % 10u);
}

[[gnu::noinline]] void sink_device_rows(Rows &R, bool iq_ok) {
    const pd::IqStatus &iq = fusb302::interrogate_status();
    const pd::ExtInfo &ext = fusb302::ext();
    const bool id_cur = fusb302::identify_current();
    const pd::ExtInfo &id_ext = fusb302::identify_ext();

    // Manufacturer_Info (MIDB): from inline interrogation, live ext, or standalone Identify snapshot.
    const pd::ManufacturerInfo &mfr = (iq_ok && iq.mfr.valid) ? iq.mfr
                                    : ext.mfr.valid ? ext.mfr
                                    : id_cur ? id_ext.mfr : ext.mfr;
    if (mfr.valid && (iq_ok || id_cur || mfr.name[0])) put_mfr_row(R, "Mfr", mfr);

    // PD Revision (RMDO): from inline interrogation or Identify.
    const uint32_t rev = (iq_ok && iq.revision) ? iq.revision : (id_cur ? fusb302::identify_status().revision : 0u);
    if (rev != 0) {
        StrBuf<28> &v = R.add("Rev", kText);
        v.put("PD ").put_u32((rev >> 28) & 0xFu).put_char('.').put_u32((rev >> 24) & 0xFu)
         .put(" v").put_u32((rev >> 20) & 0xFu).put_char('.').put_u32((rev >> 16) & 0xFu);
    }

    // Dual-role: the port toggled before the attach, or as the source it answered Get_Sink_Cap (pd::kIdDrp*).
    const pd::IdStatus &ids = fusb302::identify_status();
    if (id_cur && ids.dual_role) R.add("Role", kText).put(K2_P("Dual-role"));

    // Sink_Capabilities_Extended (SKEDB): from inline interrogation, else from Identify of the device alone.
    const uint8_t *skx = nullptr;
    std::size_t skn = 0;
    if (iq_ok && iq.sink_ext_len) { skx = iq.sink_ext.data(); skn = iq.sink_ext_len; }
    else if (id_cur && ids.sink_ext_len) { skx = ids.sink_ext.data(); skn = ids.sink_ext_len; }

    // SPR/EPR operational/max PDP and sink modes.
    if (skn >= 21) {
        StrBuf<28> &v = R.add("PDP", kText);
        const uint8_t spr_min = skx[18];
        const uint8_t spr_op = skx[19];
        const uint8_t spr_max = skx[20];
        const uint8_t epr_max = skn >= 24 ? skx[23] : 0;
        const uint8_t modes = skx[17];
        if (spr_max) {
            if (spr_op && spr_op != spr_max && !epr_max)
                v.put("SPR ").put_u32(spr_op).put_char('/').put_u32(spr_max).put_char('W');
            else
                v.put("SPR ").put_u32(spr_max).put_char('W');
        }
        if (epr_max) {
            StrBuf<12> e;
            e.put("EPR ").put_u32(epr_max).put_char('W');
            put_tag(v, e.view());
        }
        if (modes & 0x01) put_tag(v, "PPS");
        if (modes & 0x20) put_tag(v, "AVS");
        if (spr_max && spr_min && spr_min != spr_max && !spr_op && !epr_max) {
            StrBuf<12> m;
            m.put("min ").put_u32(spr_min);
            put_tag(v, m.view());
        }
        if (v.view().empty()) v.put(K2_P("Present"));
    }

    // SKEDB Sink details: FW/HW versions, power source flags, battery count, and load step.
    if (skn >= 18) {
        StrBuf<28> sv;
        const uint8_t fw = skx[8];
        const uint8_t hw = skx[9];
        const uint8_t load_step = skx[11] & 3u;
        const uint8_t batt_info = skx[16];
        const uint8_t modes = skx[17];
        if (fw || hw) sv.put("FW").put_u32(fw).put(" HW").put_u32(hw);
        if (modes & 0x02) put_tag(sv, "VBUS");
        if (modes & 0x04) put_tag(sv, "AC");
        if (modes & 0x08) put_tag(sv, "Batt");
        unsigned nb = 0;
        for (uint8_t x = batt_info; x; x = uint8_t(x & (x - 1u))) nb++;
        if (nb > 0) {
            StrBuf<8> b;
            b.put_u32(nb).put("bat");
            put_tag(sv, b.view());
        }
        if (load_step & 1u) put_tag(sv, K2_P("500mA/us"));
        if (!sv.view().empty()) R.add("Sink", kText).put(sv.view());
    }

    // Battery_Status (BSDO) + Battery_Capabilities (BCDB): live SoC % + state, and design / full / health.
    const pd::BatteryCaps &bat = (iq_ok && iq.battery.valid) ? iq.battery
                               : ext.battery.valid ? ext.battery
                               : id_cur ? id_ext.battery : ext.battery;
    const pd::BatteryStatus &bst = (iq_ok && iq.battery_status.valid) ? iq.battery_status
                                 : ext.battery_status.valid ? ext.battery_status
                                 : id_cur ? id_ext.battery_status : ext.battery_status;
    if (bst.valid && !bst.invalid_ref) {
        if (!bst.present) {
            R.add("Batt", kFaint).put(K2_P("not present"));
        } else {
            const int soc = pd::battery_soc_pct(bat, bst);
            const char *st = bst.charging == 0 ? "chg" : bst.charging == 1 ? K2_P("dischg") : bst.charging == 2 ? "idle" : "";
            StrBuf<28> &v = R.add("Batt", bst.charging == 0 ? kOk : kText);
            if (soc >= 0) {
                v.put_u32(static_cast<uint32_t>(soc)).put_char('%');
                if (st[0]) v.put_char(' ').put(st);
                if (bst.capacity_known()) {
                    StrBuf<12> wh;
                    wh.put_char(' ');
                    wh.put_u32(bst.present_dwh / 10u).put_char('.').put_u32(bst.present_dwh % 10u).put("Wh");
                    put_if_fits(v, wh.view());
                }
            } else if (bst.capacity_known()) {
                put_dwh(v, bst.present_dwh);
                v.put("Wh");
                if (st[0]) v.put_char(' ').put(st);
            } else {
                v.put(st[0] ? st : K2_P("Present"));
            }
        }
    }
    if (bat.design_known() || bat.last_full_known()) {
        const int hlth = (bat.design_known() && bat.last_full_known()) ? pd::battery_health_pct(bat) : -1;
        const uint16_t hc = hlth >= 80 ? kOk : hlth >= 0 ? kCaution : kText;
        StrBuf<28> &v = R.add(K2_P("Health"), hc);
        if (bat.design_known() && bat.last_full_known()) {
            put_dwh(v, bat.last_full_dwh);
            v.put_char('/');
            put_dwh(v, bat.design_dwh);
            v.put("Wh");
            if (hlth >= 0) {
                StrBuf<8> hs;
                hs.put_char(' ').put_u32(static_cast<uint32_t>(hlth)).put_char('%');
                put_if_fits(v, hs.view());
            }
        } else if (bat.design_known()) {
            put_dwh(v, bat.design_dwh);
            v.put(K2_P("Wh design"));
        } else {
            put_dwh(v, bat.last_full_dwh);
            v.put(K2_P("Wh full"));
        }
    }

    // Battery Manufacturer_Info (MIDB target 1).
    const pd::ManufacturerInfo &batt_mfr = (iq_ok && iq.batt_mfr.valid) ? iq.batt_mfr
                                         : ext.batt_mfr.valid ? ext.batt_mfr
                                         : id_cur ? id_ext.batt_mfr : ext.batt_mfr;
    if (batt_mfr.valid && (batt_mfr.name[0] || batt_mfr.vid || batt_mfr.pid)) put_mfr_row(R, K2_P("Batt mfr"), batt_mfr);

    // Status (SDB): internal temperature, thermal state, faults, and present power input.
    const pd::Status &st = (iq_ok && iq.status.valid) ? iq.status
                         : ext.status.valid ? ext.status
                         : id_cur ? id_ext.status : ext.status;
    if (st.valid && (st.internal_temp_c || st.temp_status || st.present_input || st.event_flags)) {
        const bool otp_ts = st.temp_status == 3;
        const uint16_t col = (otp_ts || (st.event_flags & 0x0E) != 0) ? kError : st.temp_status == 2 ? kCaution : kText;
        StrBuf<28> sv;
        if (st.internal_temp_c == 1) sv.put("<2C");
        else if (st.internal_temp_c >= 2) sv.put_u32(st.internal_temp_c).put_char('C');
        if (st.temp_status == 2) put_tag(sv, "Warn");
        else if (otp_ts) put_tag(sv, "OTP");
        else if (st.internal_temp_c == 0 && st.temp_status == 1) put_tag(sv, "Norm");
        if (st.event_flags & 0x02) put_tag(sv, "OCP");
        if ((st.event_flags & 0x04) && !otp_ts) put_tag(sv, "OTP");
        if (st.event_flags & 0x08) put_tag(sv, "OVP");
        if (st.present_input & 0x02) put_tag(sv, (st.present_input & 0x04) ? "AC" : "Ext");
        if (st.present_input & 0x08) put_tag(sv, "Batt");
        if (st.present_input & 0x10) put_tag(sv, "Int");
        if (!sv.view().empty()) R.add(K2_P("Status"), col).put(sv.view());
    }

    // SVIDs (from inline interrogation or sniffed sink_vdm).
    const std::uint16_t *svids = nullptr;
    unsigned n_svids = 0;
    if (iq_ok && iq.num_svids > 0) { svids = iq.svids.data(); n_svids = iq.num_svids; }
    else if (fusb302::sink_vdm().num_svids > 0) { svids = fusb302::sink_vdm().svids.data(); n_svids = fusb302::sink_vdm().num_svids; }
    else if (id_cur && fusb302::vdm().num_svids > 0) { svids = fusb302::vdm().svids.data(); n_svids = fusb302::vdm().num_svids; }
    if (n_svids > 0) {
        put_svid_list(R.add(K2_P("SVIDs"), kDim), svids, n_svids);
    }

    // EPR_Sink_Capabilities count (from inline interrogation).
    if (iq_ok && iq.num_epr_pdos > 0) {
        StrBuf<28> &v = R.add("EPR", kText);
        v.put_u32(iq.num_epr_pdos).put(iq.num_epr_pdos == 1 ? " PDO" : K2_P(" PDOs"));
        if (iq.epr_partial) put_if_fits(v, K2_P(" (part)"));
    }
}

[[gnu::noinline]] void sink_rows(Rows &R, const TabData &d) {
    const MatchResult &r = *d.r;
    const pd::IqStatus &iq = fusb302::interrogate_status();
    const bool iq_ok = d.iq_ok;
    const bool id_cur = fusb302::identify_current();
    const pd::Identity &id = (iq_ok && iq.id.valid) ? iq.id
                           : (id_cur && fusb302::identify_identity().valid) ? fusb302::identify_identity()
                           : fusb302::sink_vdm().identity;
    if (d.k2_sink && !id_cur) {   // the K2 draws the power itself (before Identify)
        R.add("ID", kFaint).put("K2");
        R.add("Sink", kOk).put(d.k2_sink_ok ? K2_P("K2 (sink mode OK)") : K2_P("K2 (sink mode PLUS)"));
        link_rows(R, d);
        return;
    }
    // The ID row: sniffed when neither Identify nor inline interrogation collected it.
    if (id.valid) {
        StrBuf<28> &v = R.add("ID");
        conn::id_value(v, kValCells, id_cur || (iq_ok && iq.id.valid), id.vid, id.pid, id.vendor.c_str());
    } else R.add("ID").put(K2_P("n/a"));   // until the sink answers a Discover Identity (the charger's own, sniffed)
    if (id_cur && (d.k2_sink || !r.request_seen)) {
        if (!d.sink.empty()) sink_pdo_rows(R, d.sink);
        sink_device_rows(R, iq_ok);
        return;
    }
    if (r.request_seen) {
        put_request(R.add(K2_P("Request"), kAmp), r, *d.caps);
        const pd::Contract &ct = fusb302::contract();
        StrBuf<28> &st = R.add(K2_P("State"), kDim);
        st.put(request_state_name(ct));
        StrBuf<32> fl;
        const std::size_t room = st.view().size() + 2 < static_cast<std::size_t>(kValCells) ? kValCells - st.view().size() - 2 : 0;
        // RDO bit 22 (kRdoFEpr) advertises sink EPR capability even on SPR requests; only show "EPR" on an EPR contract.
        const bool epr_contract = d.caps->valid ? d.caps->epr : ct.epr;
        const uint8_t flags = epr_contract ? ct.flags : static_cast<uint8_t>(ct.flags & ~pd::kRdoFEpr);
        rdo_flags_text(flags, room, fl);
        if (!fl.view().empty()) st.put(", ").put(fl.view());
    } else {
        R.add(K2_P("Request"), kFaint).put(K2_P("none seen"));
    }
    strip_rows(R, r, d.ul);
    link_rows(R, d);
    proto_row(R, fusb302::sink_vdm());
    vooc_row(R, d.vooc);   // a live session next to a PD contract: the phone holds both (before Caps, which drops first)
    if (!d.sink.empty()) sink_pdo_rows(R, d.sink);
    else R.add("Caps", kFaint).put(K2_P("not seen"));
    sink_device_rows(R, iq_ok);
}

// One survey field as a row of the Details page: what was read, else the word for why it was not (conn::sv_word).
void word_row(Rows &R, const char *key, pd::SvField f) {
    const char *w = conn::sv_word(survey::state().entry(f));
    R.add(key, kFaint).put(w[0] ? w : K2_P("n/a"));
}

// The Source tab's second page: what the Refresh survey reads beyond the main rows. An answer that is in is shown whatever
// the survey says (a sniffed one counts); a field without one says its status. Values are built to fit the 19 cells: the
// external name is copied up to them, lists keep whole entries.
[[gnu::noinline]] void details_rows(Rows &R) {
    const pd::SourceCaps &caps = held::shown_caps();
    if (!caps.valid) word_row(R, "Caps", pd::SvField::Caps);   // the offer itself is the Source tab's rows

    const pd::ManufacturerInfo &mi = fusb302::ext().mfr;
    if (mi.valid && (mi.name[0] || mi.vid || mi.pid)) put_mfr_row(R, "Mfr", mi);
    else word_row(R, "Mfr", pd::SvField::MfrInfo);

    // The headline shows the rating; a row only when the source has a separate EPR one or a real VID.
    const pd::SourceCapsExt &ce = fusb302::ext().caps_ext;
    if (ce.valid) {
        if (ce.epr_pdp_w) R.add("Ext", kText).put("PDP ").put_u32(ce.pdp_w).put(K2_P("W EPR ")).put_u32(ce.epr_pdp_w).put_char('W');
        if (pd::real_vid(ce.vid)) put_id(R.add(ce.epr_pdp_w ? K2_P("Ext ID") : "Ext", kText), ce.vid, ce.pid, pd::vendor_find(ce.vid).c_str());
    } else word_row(R, "Ext", pd::SvField::CapsExt);

    const pd::VdmInfo &vdm = fusb302::vdm();
    if (vdm.num_svids > 0) put_svid_list(R.add(K2_P("SVIDs"), kText), vdm.svids.data(), vdm.num_svids);
    else word_row(R, K2_P("SVIDs"), pd::SvField::Svids);

    if (vdm.num_modes > 0) {
        StrBuf<28> &v = R.add(K2_P("Modes"), kText);
        v.put(pd::svid_name(vdm.modes_svid).view()).put_char(' ').put_u32(vdm.num_modes).put(vdm.num_modes == 1 ? K2_P(" mode") : K2_P(" modes"));
    } else word_row(R, K2_P("Modes"), pd::SvField::Modes);
}

// What the Details page and the status line read from the survey and the extended answers, hashed for the paint signatures.
uint32_t survey_sig(bool more) {
    const pd::Survey &sv = survey::state();
    const pd::ExtInfo &ex = fusb302::ext();
    const pd::SourceCaps &epr = fusb302::epr_info_list();
    const pd::SourceCaps &kept = held::shown_caps();
    struct S {
        uint16_t mfr_vid, mfr_pid, caps_vid, caps_pid;
        uint8_t more, running, ran, resolved, planned;
        uint8_t mfr_valid, caps_valid, pdp_w, epr_pdp_w;
        uint8_t epr_valid, epr_num, showing_held, kept_valid, kept_num;
    } s{
        ex.mfr.vid, ex.mfr.pid, ex.caps_ext.vid, ex.caps_ext.pid,
        uint8_t(more), uint8_t(sv.running()), uint8_t(sv.ran()), uint8_t(sv.resolved()), uint8_t(sv.planned()),
        uint8_t(ex.mfr.valid), uint8_t(ex.caps_ext.valid), ex.caps_ext.pdp_w, ex.caps_ext.epr_pdp_w,
        uint8_t(epr.valid), epr.num_pdos, uint8_t(held::showing_held()), uint8_t(kept.valid), kept.num_pdos,
    };
    uint32_t h = mix_pod(s);
    for (unsigned i = 0; i < pd::kSvFields; i++) {
        const pd::SvEntry &e = sv.entry(static_cast<pd::SvField>(i));
        h = mix_u32(h, uint32_t(e.state) | uint32_t(e.why) << 8);
    }
    h = pg::mix_cstr(h, ex.mfr.name, sizeof ex.mfr.name);
    for (std::size_t i = 0; i < epr.num_pdos && i < pd::kMaxPdos; i++) h = mix_u32(h, epr.pdos[i].raw);
    return pg::mix_u32s(h, held::epr_raw().data(), held::epr_raw().size());
}

}  // namespace

// ---------------------------------------------------------------------------------------
// Painting
// ---------------------------------------------------------------------------------------

namespace {

// A place page's Info list: the identity block's band (y22..67, kit::kIdY) and the fact list under it, with a 4 px lane on
// the right for the scroll thumb. Actions live on the Actions sub-page (kit::RowList).
using kit::kPlaceListY;
constexpr int16_t kLane = 4;
constexpr int kPlaceSlots = (kFooterY - kPlaceListY) / kRowPitch;   // 9
static_assert(kPlaceSlots == ConnectionPage::kPlaceRows && kPlaceSlots <= kVisRows, "a place page shows nine list rows under its identity block");
static_assert(kValX + kValCells * 8 <= 208 - kLane, "the value column ends before the scroll lane");

// The window of R (already windowed by the builder), painted from kPlaceListY down to the footer: one 21 px row per
// slot, a slot repainted alone when its hash moved (Row D), the vacated slots cleared, and a 4 px lane at the right edge
// for its scroll thumb.
struct ListDrawState {
    bool &tail_cleared;
    int16_t &clear_y;
    PaintBudget *bg = nullptr;
};

bool paint_list(const Surface &c, const Rows &R, bool dim,
                std::array<uint32_t, kVisRows> &sig_io, uint8_t &n_io, ListDrawState &st) {
    constexpr int16_t y0 = kPlaceListY;
    constexpr int slots = kPlaceSlots;
    const int n = std::clamp(R.n, 0, slots);
    const int16_t w = static_cast<int16_t>(c.w - kLane);
    constexpr int16_t kKeyDy = kit::row_text_y(kRowPitch, 12), kValDy = kit::row_text_y(kRowPitch, 16);
    std::array<uint32_t, kVisRows> sigs{};
    for (int i = 0; i < n; i++) {
        const Rows::R &row = R.r[i];
        uint32_t h = mix_u32(uint32_t(row.c) | uint32_t(row.cut) << 16 | uint32_t(dim) << 24 | uint32_t(row.ct == kWatt) << 25);
        h = pg::mix_cstr(h, row.key);
        h = mix_u32(h, 0x100u);   // key / value separator
        h = pg::mix_str(h, row.v.view());
        sigs[static_cast<std::size_t>(i)] = h | 1u;
    }
    if (!st.tail_cleared) {
        const int16_t tail = static_cast<int16_t>(y0 + n * kRowPitch);
        if (kFooterY > tail) {
            if (st.clear_y < tail || st.clear_y >= kFooterY) st.clear_y = tail;
            while (st.clear_y < kFooterY) {
                const int16_t h = std::min<int16_t>(PaintBudget::kStripRows, static_cast<int16_t>(kFooterY - st.clear_y));
                if (st.bg && !st.bg->admit(static_cast<int>(w) * h, true)) return false;
                gfx_fill(c, 0, st.clear_y, w, h, kBg);
                st.clear_y = static_cast<int16_t>(st.clear_y + h);
            }
        }
        st.clear_y = kFooterY;
        st.tail_cleared = true;
    }
    if (n_io > n) {
        const int16_t clear_from = static_cast<int16_t>(y0 + n * kRowPitch);
        const int16_t clear_to = static_cast<int16_t>(y0 + n_io * kRowPitch);
        while (clear_from < clear_to && n_io > n) {
            if (st.clear_y < clear_from || st.clear_y >= clear_to) st.clear_y = clear_from;
            while (st.clear_y < clear_to) {
                const int16_t h = std::min<int16_t>(PaintBudget::kStripRows, static_cast<int16_t>(clear_to - st.clear_y));
                if (st.bg && !st.bg->admit(static_cast<int>(w) * h, true)) return false;
                gfx_fill(c, 0, st.clear_y, w, h, kBg);
                st.clear_y = static_cast<int16_t>(st.clear_y + h);
            }
            st.clear_y = kFooterY;
            break;
        }
        for (int i = n; i < n_io && i < kVisRows; i++) sig_io[static_cast<std::size_t>(i)] = 0;
        n_io = static_cast<uint8_t>(n);
    }
    char buf[kFitBuf];
    for (int i = 0; i < n; i++) {
        const int16_t y = static_cast<int16_t>(y0 + i * kRowPitch);
        if (sigs[static_cast<std::size_t>(i)] == sig_io[static_cast<std::size_t>(i)]) continue;
        if (st.bg && !st.bg->admit(static_cast<int>(c.w) * kRowPitch, true)) return false;
        sig_io[static_cast<std::size_t>(i)] = sigs[static_cast<std::size_t>(i)];
        const Rows::R &row = R.r[i];
        gfx_fill(c, 0, y, w, 1, kBg);
        const kit::Box body{0, static_cast<int16_t>(y + 1), w, static_cast<int16_t>(kRowPitch - 1)};
        kit::TextRun runs[3];
        int nr = 0;
        // A key that is an offer kind is the kit badge (grey on a dim or stale row), painted on the row's ground below.
        const kit::OfferKind kind = kit::kind_of_word(row.key);
        if (kind == kit::OfferKind::None) runs[nr++] = {kKeyX, static_cast<int16_t>(y + kKeyDy), &kLabelFont, row.key, kDim};
        const std::string_view all = row.v.view();
        const int16_t vy = static_cast<int16_t>(y + kValDy);
        if (row.cut > 0 && all.size() <= static_cast<std::size_t>(kValCells)) {   // built to fit: head in its colour, current in kAmp
            runs[nr++] = {kValX, vy, &kSmall, all.substr(0, row.cut), dim ? kStale : row.c};
            runs[nr++] = {kValX, vy, &kSmall, all.substr(row.cut), dim ? kStale : row.ct, static_cast<int16_t>(row.cut * kSmall.adv)};
        } else {
            // Every row is built to fit the value column (vendor names, tags and flags are added whole or not at all),
            // so a cut here is a copy bug: fit_text fails the host gate on it.
            runs[nr++] = {kValX, vy, &kSmall, fit_text(kSmall, all, c.w - kValX - 4, buf), dim ? kStale : row.c};
        }
        kit::paint_texts(c, body, runs, nr, kBg);
        if (kind != kit::OfferKind::None)
            kit::draw_kind_badge(c, kKeyX, static_cast<int16_t>(y + kKeyDy), kind, dim || row.c == kFaint, kBg);
    }
    n_io = static_cast<uint8_t>(n);
    return true;
}

// Clamped so the Info fact list never ends above the last slot.
int place_first(int first, int total) {
    return std::clamp(first, 0, std::max(0, total - kPlaceSlots));
}

// The scroll thumb in the lane (x220..223 of the list band): a 3 px (ListView::kBarW) kInk3 bar for the window's share
// of the list, only when the list overflows; the lane's ground otherwise. Painted when (first, total) moved.
bool paint_thumb(const Surface &c, int first, int total, uint32_t &sig, PaintBudget *bg) {
    const uint32_t h = (uint32_t(first) << 8 | uint32_t(total)) + 1u;
    if (h == sig) return true;
    const int16_t x = static_cast<int16_t>(c.w - kLane), band = static_cast<int16_t>(kFooterY - kPlaceListY);
    if (bg && !bg->admit(static_cast<int>(kLane) * band, true)) return false;
    sig = h;
    const ListState st{total, kPlaceSlots, first};
    if (!st.overflows()) { gfx_fill(c, x, kPlaceListY, kLane, band, kBg); return true; }
    int pos = 0, len = 0;
    st.thumb(band, pos, len);
    const kit::Box thumb{static_cast<int16_t>(x + 1), static_cast<int16_t>(kPlaceListY + pos),
                         ListView::kBarW, static_cast<int16_t>(len)};
    kit::fill_except(c, {x, kPlaceListY, kLane, band}, &thumb, 1, kBg);
    gfx_fill(c, thumb.x, thumb.y, thumb.w, thumb.h, kInk3);
    return true;
}

// A place page's identity block: the kit's (kit::Ident, kit::paint_identity), shared with the Battery place.
using kit::Ident;
using kit::paint_identity;

// "2B01:0001 Anker": the ids, the vendor only when it fits the line whole.
void put_line_id(StrBufBase &l, uint16_t vid, uint16_t pid, const char *vendor) {
    l.put_hex(vid, 4).put_char(':').put_hex(pid, 4);
    if (vendor && vendor[0] && l.view().size() + 1 + std::string_view(vendor).size() <= kit::kIdLineCells) l.put_char(' ').put(vendor);
}

// The identity of a place with something on it (the empty and no-PD states are the page's own): Charger = the source's
// power, its PD revision and offer kinds, the contract in use and its ID; Cable = the rating, its power and EPR, the chip's
// ID; Device = what it asks, the request's state and offer, and what that is of the offer.
void put_va(StrBufBase &s, uint32_t mv, uint32_t ma) {
    put_v(s, mv);
    s.put("V ");
    put_a(s, ma);
}

void add_pps_avs(Ident &id, bool pps, bool avs) {   // an offer kind: filled in the kind colour
    if (pps) id.add("PPS", Ident::Offer);
    else if (avs) id.add("AVS", Ident::Offer);
}

void add_soc_chip(Ident &id, const pd::BatteryCaps &bat, const pd::BatteryStatus &bst, bool chg_fallback) {
    if (!bst.valid || bst.invalid_ref || !bst.present) return;
    const int soc = pd::battery_soc_pct(bat, bst);
    if (soc >= 0) {
        StrBuf<8> sc;
        sc.put_u32(static_cast<uint32_t>(soc)).put_char('%');
        id.add(sc.view(), bst.charging == 0 ? Ident::Ok : Ident::Outline);
    } else if (chg_fallback && bst.charging == 0) {
        id.add("chg", Ident::Ok);
    }
}

// The offers with the survey's EPR list merged in (positions 8 on: 28 V, the EPR AVS), as Spec & offers and the web show them.
std::span<const pd::Pdo> link_offers(const pd::SourceCaps &caps, int rows, std::array<pd::Pdo, pd::kMaxPdos> &all) {
    std::size_t np = 0;
    for (std::size_t i = 0; i < all.size(); i++)
        if ((all[i] = offers::pdo_at(caps, static_cast<std::size_t>(rows > 0 ? rows : 0), held::epr_raw(), i)).type != pd::PdoType::Unknown)
            np = i + 1;
    return {all.data(), np};
}

// The one PD-version rule of the Charger slice and the Charger page header: EPR (PD3.1) once the EPR list was seen (an offer
// at an EPR position, 8 on), SPR AVS PD3.2, PPS PD3.0, a Revision message; a bare rev-2 header reads the wire name (PD3.x).
pd_version::Text charger_pd_label(const pd::SourceCaps &caps, std::span<const pd::Pdo> p, const pd::Revision &rev) {
    pd_version::Inputs in;
    in.wire_rev = caps.spec_rev;
    if (rev.valid) { in.rmdo = true; in.rmdo_major = rev.rev_major; in.rmdo_minor = rev.rev_minor; }
    in.epr = pd_version::epr_list_seen(caps.epr, p.size());
    for (std::size_t i = 0; i < p.size(); ++i) {
        if (p[i].type == pd::PdoType::Pps) in.pps = true;
        else if (p[i].type == pd::PdoType::Avs) {
            if (i < 7 && (p[i].raw >> 28) == 0xEu) in.spr_avs = true;
            else in.epr = true;
        }
    }
    const pd_version::Version v = pd_version::derive(in);
    if (v.basis != pd_version::Basis::Header3) return pd_version::label(v);
    pd_version::Text t;   // a bare rev-2 header proves no minor: the wire name ("PD3.x"), as the other views
    for (const char *s = pd::wire_revision_name(2); *s; s++) t.s[t.len++] = *s;
    return t;
}

// The one headline-watts rule of the Charger slice and the Charger page header, live or LAST: held at 3 A for the cable, the best SPR
// offer (the EPR list is out of reach, HW 2026-12-03: 28V 5A listed, 63W real); else the rating when the extended caps were read;
// else the best offer with the EPR list merged in.
uint32_t charger_hero_mw(const TabData &d, std::span<const pd::Pdo> p, bool limited) {
    const pd::SourceCaps &caps = *d.caps;
    const pd::SourceCapsExt &ce = fusb302::ext().caps_ext;
    uint32_t mw = 0;
    if (limited) {
        for (std::size_t i = 0; i < caps.num_pdos && i < caps.pdos.size(); i++) mw = std::max(mw, offers::pdo_mw(caps.pdos[i]));
    } else if (ce.valid && (ce.epr_pdp_w || ce.pdp_w)) {
        mw = offers::hero_w(true, ce.pdp_w, ce.epr_pdp_w, 0) * 1000u;
    }
    if (mw == 0)
        for (const pd::Pdo &o : p) mw = std::max(mw, offers::pdo_mw(o));
    return mw ? mw : d.r->src_max_mw;
}

[[gnu::noinline]] void place_ident(Ident &id, conn::Tab tab, const TabData &d) {
    const MatchResult &r = *d.r;
    switch (tab) {
    case conn::Tab::Source: {
        if (d.waiting) { id.head.put(K2_P("Waiting")); id.dim = true; id.line.put(K2_P("for the charger's offers")); return; }
        if (!r.caps_seen) {
            const bool typec = r.typec_ma || r.typec_rp;
            id.head.put(typec ? K2_P("Type-C") : text::conn::kOffersNone);
            id.dim = true;
            id.line.put(typec ? K2_P("no PD offers on the line") : text::conn::kOffersNoneL);
            return;
        }
        const pd::SourceCaps &caps = *d.caps;
        {   // the slice's rules: one hero and one version label on both views
            std::array<pd::Pdo, pd::kMaxPdos> all{};
            const std::span<const pd::Pdo> p = link_offers(caps, r.rows, all);
            const bool lim = !d.in_use && !d.stale_charger && rdintent::link_cable_limited(caps, claim_w());
            char hw[12];
            readout::short_watts(hw, charger_hero_mw(d, p, lim));
            id.head.put(hw);
            const pd_version::Text vtxt = charger_pd_label(caps, p, fusb302::ext().revision);
            if (vtxt.len) id.add(vtxt.view(), Ident::Plain);
        }
        const offers::Summary sm = offers::summarize(caps, static_cast<std::size_t>(r.rows), held::epr_raw());
        if (sm.epr) id.add("EPR", Ident::Offer);   // the charger's kinds: filled in the kind colours
        add_pps_avs(id, sm.pps, sm.avs);
        if (r.request_seen) {
            StrBuf<13> t;   // "21.12V 3.25A"
            put_va(t, r.want_mv, r.want_ma);
            id.add(t.view(), Ident::Plain);
        }
        const std::size_t n_offers = offers::count(caps, static_cast<std::size_t>(r.rows), held::epr_raw());
        id.line.put_u32(uint32_t(n_offers)).put(n_offers == 1 ? K2_P(" offer, ID ") : K2_P(" offers, ID "));
        const pd::Identity &vid = fusb302::vdm().identity;
        if (vid.valid) put_line_id(id.line, vid.vid, vid.pid, vid.vendor.c_str());
        else {
            // Mid-line: the field word reads lower case ("ID not asked"), not as a sentence start.
            const char *w = conn::sv_word(survey::state().entry(pd::SvField::Identity));
            StrBuf<20> word;   // unpack first: w may be a packed literal
            word.put(w[0] ? w : K2_P("n/a"));
            const std::string_view wv = word.view();
            if (!wv.empty()) id.line.put_char(static_cast<char>(wv[0] >= 'A' && wv[0] <= 'Z' ? wv[0] + 32 : wv[0])).put(wv.substr(1));
        }
        return;
    }
    case conn::Tab::Cable: {
        const pd::Emarker &em = held::cable_em();
        if (!em.valid) { id.head.put(text::conn::kCableNone); id.dim = true; id.line.put(text::conn::kCableNoneL); return; }
        id.head.put_u32(em.max_current_a).put("A ").put_u32(em.max_voltage_v).put_char('V');
        id.dim = d.stale_cable;   // the Overview slice's LAST: a past session's read, grey with one LAST pill
        put_line_id(id.line, em.vid, em.pid, em.vendor_str.c_str());
        const std::string_view kind = em.is_active ? std::string_view(", active") : std::string_view(", passive");   // k2-plain: size() measured
        if (id.line.size() + kind.size() <= kit::kIdLineCells) id.line.put(kind);
        if (d.stale_cable) { id.add("LAST", Ident::Last); return; }
        StrBuf<12> w;
        w.put_u32(em.max_power_w).put_char('W');
        id.add(w.view(), Ident::Solid);
        if (em.epr_capable) id.add("EPR", Ident::Outline);
        if (em.speed_str && em.speed_str[0]) {
            char sb[24];
            pdtabs::speed_short(sb, em.speed_str);
            if (sb[0] && sb[0] != '?') id.add(sb, Ident::Outline);
        }
        return;
    }
    case conn::Tab::Sink: {
        if ((!r.request_seen || d.k2_sink) && fusb302::identify_current()) {
            const pd::Identity &pid = fusb302::identify_identity();
            // The name is the headline when it fits the head (15 cells, and the band's width); else the ID line carries it.
            const bool has_vendor = pid.valid && !pid.vendor.empty() && pid.vendor.view().size() < 16 &&
                                    text_width(kMid, pid.vendor.c_str()) <= 224;
            if (has_vendor) id.head.put(pid.vendor.c_str());
            else id.head.put(K2_P("Device read"));
            id.dim = false;

            const uint32_t irev = fusb302::identify_status().revision;
            if (irev != 0) {
                StrBuf<12> rv;
                rv.put("PD ").put_u32((irev >> 28) & 0xFu).put_char('.').put_u32((irev >> 24) & 0xFu);
                id.add(rv.view(), Ident::Plain);
            }
            bool pps = false, avs = false;
            for (uint32_t raw : d.sink) {
                const pd::Pdo p = pd::decode_pdo(raw);
                pps = pps || p.type == pd::PdoType::Pps;
                avs = avs || p.type == pd::PdoType::Avs;
            }
            add_pps_avs(id, pps, avs);

            const pd::ExtInfo &ext = fusb302::ext();
            const pd::ExtInfo &iext = fusb302::identify_ext();
            const pd::BatteryCaps &bat = ext.battery.valid ? ext.battery : iext.battery;
            const pd::BatteryStatus &bst = ext.battery_status.valid ? ext.battery_status : iext.battery_status;
            add_soc_chip(id, bat, bst, true);

            const char *fallback = d.k2_sink ? K2_P("Self-powered PD read") : K2_P("Standalone PD read");
            const std::string_view tag = d.k2_sink ? std::string_view(" \xC2\xB7 self-powered") : std::string_view(" \xC2\xB7 standalone");
            if (pid.valid) {
                put_line_id(id.line, pid.vid, pid.pid, has_vendor ? nullptr : pid.vendor.c_str());
                // A name that did not fit the head sits on the line; it wins over the tag (whole or not at all).
                if (id.line.size() + tag.size() <= kit::kIdLineCells) id.line.put(tag);
                else if (has_vendor || pid.vendor.empty()) { id.line.clear(); id.line.put(fallback); }
            } else {
                id.line.put(fallback);
            }
            return;
        }
        if (d.k2_sink) { id.head.put("K2"); id.line.put(K2_P("The K2 draws the power itself")); return; }
        if (!r.request_seen) { id.head.put(K2_P("No request")); id.dim = true; id.line.put(K2_P("Not asked yet")); return; }
        put_va(id.head, r.want_mv, r.want_ma);
        const pd::Contract &ct = fusb302::contract();
        const char *st = request_state_name(ct);
        if (st[0]) id.add(st, ct.ready ? Ident::Plain : Ident::Outline);
        const pd::Pdo *p = r.want_pos > 0 && r.want_pos <= d.caps->num_pdos ? &d.caps->pdos[r.want_pos - 1] : nullptr;
        if (p && (p->type == pd::PdoType::Pps || p->type == pd::PdoType::Avs)) id.add(p->type == pd::PdoType::Pps ? "PPS" : "AVS", Ident::Outline);
        if (d.iq_ok) {
            const pd::IqStatus &iq = fusb302::interrogate_status();
            const pd::ExtInfo &ext = fusb302::ext();
            const pd::BatteryCaps &bat = iq.battery.valid ? iq.battery : ext.battery;
            const pd::BatteryStatus &bst = iq.battery_status.valid ? iq.battery_status : ext.battery_status;
            add_soc_chip(id, bat, bst, false);
        }
        id.line.put(K2_P("Asks ")).put_u32(round::mw_to_w(r.want_mw)).put(K2_P("W of ")).put_u32(round::mw_to_w(r.src_max_mw)).put(K2_P("W offered"));
        return;
    }
    }
}

}  // namespace

namespace {
// What the Info page paints under its identity block: the fact rows `build` adds (no action rows). Built once to
// count, then for the window.
struct PlaceList {
    int &first;
    uint8_t &res_n, &tot_n;
    uint32_t &thumb_sig;
    std::array<uint32_t, kVisRows> &sig;
    uint8_t &n_io;
    ListDrawState &st;
};
using BuildRowsFn = void (*)(Rows &, const void *);
[[gnu::noinline]] bool paint_place_list(const Surface &c, bool dim, PlaceList s, BuildRowsFn build, const void *ctx) {
    Rows R;
    R.reset(Rows::kCountOnly);
    build(R, ctx);
    const int total = R.total;
    s.first = place_first(s.first, total);
    s.res_n = static_cast<uint8_t>(total);
    s.tot_n = static_cast<uint8_t>(total);
    R.reset(s.first);
    build(R, ctx);
    if (!paint_list(c, R, dim, s.sig, s.n_io, s.st)) return false;
    return paint_thumb(c, s.first, total, s.thumb_sig, s.st.bg);
}

[[gnu::noinline]] bool paint_ident_dim(const Surface &c, const char *head, const char *line, uint32_t &sig, PaintBudget *bg) {
    Ident id;
    id.head.put(head);
    id.dim = true;
    id.line.put(line);
    return paint_identity(c, id, false, sig, bg);
}

// The place shows a past session's data: its head, chips and rows go grey, one LAST pill (the cable has its own, below).
bool place_stale(conn::Tab tab, const TabData &d) {
    return tab == conn::Tab::Source ? d.stale_charger : tab == conn::Tab::Sink && d.stale_sink;
}

[[gnu::noinline]] bool paint_place_ident(const Surface &c, conn::Tab tab, const TabData &d, uint32_t &sig, PaintBudget *bg) {
    Ident id;
    place_ident(id, tab, d);
    if (place_stale(tab, d)) id.make_stale();
    return paint_identity(c, id, false, sig, bg);
}

struct BodyBuildCtx {
    conn::Tab tab;
    const TabData *d;
};
void build_body_rows(Rows &R, const void *p) {
    const auto &ctx = *static_cast<const BodyBuildCtx *>(p);
    switch (ctx.tab) {
    case conn::Tab::Source: source_rows(R, *ctx.d); if (!ctx.d->waiting) details_rows(R); break;
    case conn::Tab::Cable: cable_rows(R, *ctx.d); break;
    case conn::Tab::Sink: sink_rows(R, *ctx.d); break;
    }
}

struct NoPdBuildCtx {
    conn::Tab tab;
    fastcharge::Protocol fc;
    int32_t current_ma;
    int32_t vbus_mv;
    uint32_t vooc;
    uint32_t rp_ma;
};
void build_no_pd_rows(Rows &R, const void *p) {
    const auto &ctx = *static_cast<const NoPdBuildCtx *>(p);
    {
        StrBuf<28> &v = R.add(K2_P("Type-C"), kText);
        typec_row_text(ctx.vbus_mv, ctx.rp_ma, v);   // the debounced VBUS (Row D), like the list body
        if (v.view().empty()) v.put(K2_P("n/a"));
    }
    if (ctx.tab == conn::Tab::Sink) {
        put_a(R.add("Draw", kAmp), uint32_t(power::abs_sat(ctx.current_ma)));
        vooc_row(R, ctx.vooc);
    } else if (legacy_row_protocol(ctx.fc) && ctx.fc != fastcharge::Protocol::Pending) {
        StrBuf<6> fcn;
        fc_pill_text(ctx.fc, fcn);
        if (!fcn.view().empty()) R.add(K2_P("Legacy"), kEnergy).put(fcn.view());
    }
}

void noop_build_rows(Rows &, const void *) {}

// ---- 3-slice Overview (Charger / Cable / Sink on 208 x 238, y 2..239) ------------------------------------------------
constexpr int16_t kSliceY[3] = {2, 81, 160};
constexpr int16_t kSliceH[3] = {79, 79, 80};
static_assert(kSliceY[2] + kSliceH[2] == kFooterY, "3-slice Overview tiles y 2..239");

// A slice is a kit identity block with an overline tag and a second line (kit::Ident, kit::paint_identity).
constexpr kit::IdentLayout slice_layout(int idx) {
    return {kSliceY[idx], kSliceH[idx], idx > 0 ? kit::IdentLayout::RuleTop : kit::IdentLayout::GroundTop, false,
            static_cast<int16_t>(idx == 0 ? kSliceY[0] : 0)};
}

void put_mohm_chip(StrBuf<10> &out, int32_t mohm) {
    char t[16];
    cable_r::fmt_mohm(std::span<char>(t), static_cast<uint32_t>(mohm < 0 ? 0 : mohm));
    out.put(t);
}

void put_w_hero(StrBuf<16> &out, uint32_t mw) {
    char t[12];
    readout::short_watts(t, mw);
    out.put(t);
}

// ---- the Stack slices (kit::paint_stack): a slice with offers, a read cable or a request ---------------------------------
using kit::Stack;
using kit::StackRow;

void put_hero_w(Stack &s, uint32_t mw) {
    char t[12];
    readout::short_watts(t, mw);
    s.hero.put(t);
}
void put_now(Stack &s, const TabData &d) {
    char t[12];
    readout::short_watts(t, d.live_mw);
    s.now.put(t);
}

void put_offer_row(StackRow &row, const offers::StackItem &it, std::span<const pd::Pdo> p) {
    static constexpr StackRow::Badge kBadge[4] = {StackRow::Pd, StackRow::Pps, StackRow::Avs, StackRow::Epr};
    static constexpr const char *kKey[4] = {"PD", "PPS", "AVS", "EPR"};
    row.badge = kBadge[int(it.kind)];
    row.key = kKey[int(it.kind)];
    offers::stack_text(it, p, row.v, row.cut, row.w);
    row.tail = StackRow::Amp;
    row.live = it.live;
}

// The offer rows into the slots left (best first, the live one always shown, "+N more" last when they overflow).
void put_offer_rows(Stack &s, const offers::StackModel &m, std::span<const pd::Pdo> p, int slots) {
    const offers::StackWindow w = offers::stack_window(m, slots);
    for (int i = 0; i < w.n; i++)
        if (StackRow *row = s.add_row()) put_offer_row(*row, m.item[w.idx[i]], p);
    if (w.more)
        if (StackRow *row = s.add_row()) {
            row->v.put_char('+').put_u32(w.more).put(K2_P(" more"));
            row->tail = StackRow::Dim;
        }
}

offers::StackKind request_kind(pd::PdoType t, uint32_t mv) {
    return t == pd::PdoType::Pps ? offers::StackKind::Pps
         : t == pd::PdoType::Avs ? offers::StackKind::Avs
         : mv > 20000            ? offers::StackKind::Epr
                                 : offers::StackKind::Pd;
}

// The live row's compat mark (ui_match live_compat). No mark while the match saw no request the slices show (fake PDOs, a
// waiting link: match_live drops the contract the builders still read).
Stack::Mark live_mark(const TabData &d) {
    if (!d.r->request_seen) return Stack::Neutral;
    const Compat c = live_compat({*d.r, *d.caps, fusb302::contract(), sniffed_mismatch(), d.sink, d.k2_sink});
    static constexpr Stack::Mark kMark[4] = {Stack::Neutral, Stack::Ok, Stack::Caution, Stack::Error};
    return kMark[int(c)];
}

[[gnu::noinline]] bool stack_charger(Stack &s, const TabData &d, const conn::Facts &f) {
    const MatchResult &r = *d.r;
    if (!r.caps_seen) return false;
    s.tag = text::conn::kSliceTagCharger;
    const pd::SourceCaps &caps = *d.caps;
    std::array<pd::Pdo, pd::kMaxPdos> all{};
    const std::span<const pd::Pdo> p = link_offers(caps, r.rows, all);
    // First, so the 3-chip cap never drops it: the user's PD limit hides offers (a chip that explains a short list).
    if (const pd::LimStatus &ls = fusb302::limit_status(); ls.state != pd::LimState::Off) {
        StrBuf<12> lim;
        put_lim_chip(lim, ls.cfg);
        s.add(lim.view(), Ident::Warn);
    }
    // The charger holds its offers at 3 A for the cable (the K2's own contract: inline the offers are the sink's business).
    const bool limited = !f.inline_sink && !d.stale_charger && rdintent::link_cable_limited(caps, claim_w());
    if (limited) s.add(K2_P("CABLE 3A"), Ident::Warn);
    const bool throttled = held::offer_throttled() && !d.stale_charger;
    if (throttled) s.add("PEAK", Ident::Ok);
    uint32_t max_ma = 0;
    for (const pd::Pdo &o : p) max_ma = std::max<uint32_t>(max_ma, o.max_ma);
    if (held::offer_source() == pd::OfferSource::Sniffed && f.inline_sink && max_ma > 0 && max_ma <= 3000u) s.add("3A?", Ident::Warn);
    else {
        const pd_version::Text vtxt = charger_pd_label(caps, p, fusb302::ext().revision);
        if (vtxt.len) s.add(vtxt.view(), Ident::Plain);
    }
    put_hero_w(s, charger_hero_mw(d, p, limited));
    put_now(s, d);
    const std::size_t n_offers = offers::count(caps, static_cast<std::size_t>(r.rows), held::epr_raw());
    s.foot.put_u32(static_cast<uint32_t>(n_offers)).put(n_offers == 1 ? K2_P(" offer") : K2_P(" offers"));
    // the live contract's PDO; a contract outside the listed offers gets a row of its own
    const pd::Contract &ct = fusb302::contract();
    s.mark = live_mark(d);
    const int live = ct.valid && ct.pos > 0 && ct.pos <= int(p.size()) ? ct.pos - 1 : -1;
    offers::StackModel m = offers::build_stack(p, live);
    if (live < 0 && ct.valid && ct.mv > 0) {
        const uint32_t ma = ct.op_ma ? ct.op_ma : ct.max_ma;
        offers::stack_add(m, {request_kind(pd::PdoType::Fixed, ct.mv), 0, uint16_t(ma), ct.mv, round::mv_ma_to_mw(ct.mv, ma), true});
    }
    put_offer_rows(s, m, p, throttled ? kit::kStackRows - 1 : kit::kStackRows);
    if (throttled)
        if (StackRow *row = s.add_row()) {
            row->v.put(K2_P("Now offering ")).put_u32(round::mw_to_w(held::live_offer_mw())).put_char('W');
            row->tail = StackRow::Warn;
        }
    return true;
}

// "Active, re-timer": an active cable's element when its VDO 2 says it (VDO 1.3), else "Active".
void put_cable_kind(StrBufBase &v, const pd::Emarker &em) {
    if (!em.is_active) { v.put(K2_P("Passive")); return; }
    v.put(K2_P("Active"));
    if (!em.vdo2_valid || em.vdo_version < 3) return;
    const cable_full::ActiveExtra x = cable_full::decode_active_extra(em.raw_vdos[5], true);
    v.put(x.optical ? K2_P(", optical") : x.retimer ? K2_P(", re-timer") : K2_P(", re-driver"));
}

[[gnu::noinline]] bool stack_cable(Stack &s, const TabData &d, const conn::Facts &f) {
    const MatchResult &r = *d.r;
    const pd::Emarker &em = held::cable_em();
    const bool plain = !em.valid && f.cable_fact == cablefact::Fact::NoChip;
    const bool direct = !em.valid && !plain && f.cable_fact != cablefact::Fact::ChipSilent &&
                        f.cable_fact != cablefact::Fact::VconnOcp && f.cable_fact != cablefact::Fact::ChipHot &&
                        f.topo == raguard::Topology::DirectReceptacle;
    if (!em.valid && !plain && !direct) return false;
    s.tag = text::conn::kSliceTagCable;
    if (direct) {
        s.hero.put(K2_P("none"));
        s.hero_faint = true;
        if (StackRow *row = s.add_row()) {
            row->v.put(K2_P("Direct plug"));
            row->tail = StackRow::Dim;
        }
        return true;
    }
    const uint32_t v = em.valid ? em.max_voltage_v : 20u, a = em.valid ? em.max_current_a : 3u;
    const uint32_t cable_w = em.valid ? (em.max_power_w ? uint32_t(em.max_power_w) : v * a) : 60u;
    const bool limits = d.ul.cable_limited || (r.caps_seen && cable_power_limits(r, cable_w, v, a));
    s.warn = limits;
    if (limits) s.add(K2_P("LIMIT"), Ident::Warn);
    if (cable_w > 0) s.hero.put_u32(cable_w).put_char('W');
    else s.hero.put("n/a");
    if (!em.valid) s.foot.put(K2_P("no e-mark"));
    else if (!em.vendor_str.empty()) s.foot.put(em.vendor_str.c_str());
    else s.foot.put_hex(em.vid, 4).put_char(':').put_hex(em.pid, 4);
    if (StackRow *row = s.add_row()) {   // the rating: EPR, 5 A amber, else grey
        row->badge = em.valid && em.epr_capable ? StackRow::Epr : a >= 5 ? StackRow::Amber : StackRow::Grey;
        row->key = em.valid && em.epr_capable ? "EPR" : a >= 5 ? "5A" : "3A";
        row->v.put_u32(v).put_char('V');
        row->cut = static_cast<uint8_t>(row->v.view().size());
        row->v.put_char(' ').put_u32(a).put_char('A');
        if (cable_w > 0) row->w.put_u32(cable_w).put_char('W');
    }
    char sb[24] = {};
    if (em.valid && em.speed_str && em.speed_str[0]) pdtabs::speed_short(sb, em.speed_str);
    if (!em.valid || (sb[0] && sb[0] != '?'))
        if (StackRow *row = s.add_row()) {
            row->badge = StackRow::Grey;
            row->key = "USB";
            row->v.put(em.valid ? std::string_view(sb) : std::string_view(K2_P("unknown")));
            row->tail = em.valid ? StackRow::Ink : StackRow::Dim;
        }
    if (em.valid)
        if (StackRow *row = s.add_row()) {
            row->badge = em.is_active ? StackRow::Act : StackRow::Grey;
            row->key = em.is_active ? "ACT" : "PAS";
            put_cable_kind(row->v, em);
            row->tail = StackRow::Ink;
        }
    if (d.cable_mohm >= 0)
        if (StackRow *row = s.add_row()) {
            row->badge = StackRow::Grey;
            row->key = "R";
            char t[16];
            cable_r::fmt_mohm(std::span<char>(t), static_cast<uint32_t>(d.cable_mohm));
            row->v.put(t);
            row->tail = StackRow::Dim;
        }
    return true;
}

// The device's name for the foot: its Discover Identity vendor, else its VID:PID.
void put_device_name(StrBufBase &out, const pd::Identity &id) {
    if (!id.valid) return;
    if (!id.vendor.empty()) out.put(id.vendor.c_str());
    else out.put_hex(id.vid, 4).put_char(':').put_hex(id.pid, 4);
}

[[gnu::noinline]] bool stack_sink(Stack &s, const TabData &d) {
    const MatchResult &r = *d.r;
    const bool request = r.request_seen && !d.k2_sink;
    if (!request && (!fusb302::identify_current() || d.sink.empty())) return false;
    s.tag = text::conn::kSliceTagSink;
    pd::Pdo p[pd::kMaxPdos];
    const std::size_t np = std::min(d.sink.size(), std::size(p));
    for (std::size_t i = 0; i < np; i++) p[i] = pd::decode_pdo(d.sink[i]);
    const std::span<const pd::Pdo> ps(p, np);
    if (fusb302::identify_current() && fusb302::identify_status().dual_role) s.add(K2_P("Dual-role"), Ident::Plain);
    put_now(s, d);
    if (!request) {   // Identify read the device: its PDOs, none requested
        const uint32_t irev = fusb302::identify_status().revision;
        if (irev != 0) {
            StrBuf<10> rv;
            rv.put("PD").put_u32((irev >> 28) & 0xFu).put_char('.').put_u32((irev >> 24) & 0xFu);
            s.add(rv.view(), Ident::Plain);
        }
        uint32_t smw = 0;
        for (const pd::Pdo &o : ps) smw = std::max(smw, offers::pdo_mw(o));
        put_hero_w(s, smw);
        put_device_name(s.foot, fusb302::identify_identity());
        put_offer_rows(s, offers::build_stack(ps, -1), ps, kit::kStackRows);
        return true;
    }
    const pd::Contract &ct = fusb302::contract();
    if (!ct.ready && !d.stale_sink) s.add(request_state_name(ct), Ident::Plain);
    s.mark = live_mark(d);
    const uint32_t mv = r.want_mv ? r.want_mv : (d.vbus_mv >= 1000 ? static_cast<uint32_t>(d.vbus_mv) : 0u);
    const uint32_t ma = r.want_ma;
    const uint32_t mw = r.want_mw ? r.want_mw : mv * ma / 1000u;
    if (mw > 0) put_hero_w(s, mw);
    else s.hero.put("n/a");
    const pd::Identity &sid = fusb302::sink_vdm().identity;
    put_device_name(s.foot, sid.valid ? sid : d.iq_ok ? fusb302::interrogate_status().id : pd::Identity{});
    // the requested PDO among the sink's own: the fixed level, or the range that holds the requested volts
    const pd::SourceCaps &caps = *d.caps;
    const pd::PdoType kind = ct.pos > 0 && ct.pos <= pd::kMaxPdos ? caps.pdos[ct.pos - 1].type : pd::PdoType::Fixed;
    int live = -1;
    for (std::size_t i = 0; i < np && live < 0; i++) {
        const pd::Pdo &o = p[i];
        const bool range = kind == pd::PdoType::Pps || kind == pd::PdoType::Avs;
        if (o.type == (range ? kind : pd::PdoType::Fixed) && (range ? o.min_mv <= mv && mv <= o.max_mv : o.max_mv == mv)) live = int(i);
    }
    offers::StackModel m = offers::build_stack(ps, live);
    if (live < 0 && (mv > 0 || ma > 0)) offers::stack_add(m, {request_kind(kind, mv), 0, uint16_t(ma), uint16_t(mv), mw, true});
    put_offer_rows(s, m, ps, kit::kStackRows);
    if (np == 0)
        if (StackRow *row = s.add_row()) {
            row->v.put(K2_P("Request only"));
            row->tail = StackRow::Dim;
        }
    return true;
}

[[gnu::noinline]] void build_slice_charger(Ident &sl, const TabData &d, const conn::Facts &f,
                                           pd::PdVerdict verdict, pd::PdNoneWhy none_why) {
    sl.tag = text::conn::kSliceTagCharger;
    const MatchResult &r = *d.r;
    // First, so the 3-chip cap never drops it: the user's PD limit hides offers (a chip that explains a short list).
    if (const pd::LimStatus &ls = fusb302::limit_status(); ls.state != pd::LimState::Off) {
        StrBuf<12> lim;
        put_lim_chip(lim, ls.cfg);
        sl.add(lim.view(), Ident::Warn);
    }
    const bool live_inline = f.inline_sink || d.in_use || (d.vbus_mv > pd::kVSafe5MaxMv && !d.k2_sink);
    if (live_inline) {
        if (d.vbus_mv >= 1000 && d.live_mw >= 500u) {
            put_w_hero(sl.head, d.live_mw);
            put_va(sl.line, static_cast<uint32_t>(d.vbus_mv), static_cast<uint32_t>(d.ibus_ma));
            kit::id_line_put(sl.line, (verdict == pd::PdVerdict::None && d.vbus_mv <= pd::kVSafe5MaxMv)
                                         ? " \xC2\xB7 no PD seen"
                                         : " \xC2\xB7 PD missed");
            return;
        }
        sl.dim = (d.vbus_mv < 1000);
        sl.head.put(K2_P("Missed PD"));
        if (d.vbus_mv >= 1000 && d.ibus_ma >= 0) {
            put_va(sl.line, static_cast<uint32_t>(d.vbus_mv), static_cast<uint32_t>(d.ibus_ma));
            kit::id_line_put(sl.line, " \xC2\xB7 0W live");
        } else if (d.vbus_mv >= 1000) {
            put_v(sl.line, static_cast<uint32_t>(d.vbus_mv));
            sl.line.put_char('V');
        }
        return;
    }
    sl.dim = true;
    const uint32_t rp_ma = r.typec_ma ? r.typec_ma : fusb302::typec_ma();
    auto put_legacy_fc = [&] {
        if (legacy_row_protocol(d.fc) && d.fc != fastcharge::Protocol::Pending) {
            StrBuf<6> fcn;
            fc_pill_text(d.fc, fcn);
            if (!fcn.view().empty()) sl.line2.put(K2_P("Legacy ")).put(fcn.view());
            return true;
        }
        return false;
    };
    auto put_rp_live = [&](const char *chip, const char *l2_txt) {
        sl.dim = false;
        put_w_hero(sl.head, static_cast<uint32_t>(d.vbus_mv) * rp_ma / 1000u);
        sl.add(chip, Ident::Neutral);
        put_va(sl.line, static_cast<uint32_t>(d.vbus_mv), rp_ma);
        if (l2_txt) sl.line2.put(l2_txt);
    };
    if (verdict == pd::PdVerdict::None && none_why == pd::PdNoneWhy::SourceNeverOffered) {
        if (d.vbus_mv >= 1000 && rp_ma > 0) {
            put_rp_live(K2_P("NO PD"), nullptr);
            if (!put_legacy_fc()) sl.line2.put(text::conn::kNoPdNeverL);
            return;
        }
        sl.head.put(K2_P("No PD"));
        sl.line.put(text::conn::kNoPdNeverL);
        StrBuf<28> tc;
        typec_row_text(d.vbus_mv, rp_ma, tc);
        if (!tc.view().empty()) sl.line2.put(K2_P("Type-C ")).put(tc.view());
        else put_legacy_fc();
    } else if (r.typec_ma || r.typec_rp) {
        if (d.vbus_mv >= 1000 && rp_ma > 0) {
            put_rp_live(K2_P("TYPE-C"), K2_P("No PD offers on the line"));
            return;
        }
        sl.head.put(K2_P("Type-C"));
        sl.line.put(K2_P("No PD offers on the line"));
        StrBuf<28> tc;
        typec_row_text(d.vbus_mv, r.typec_ma, tc);
        if (!tc.view().empty()) sl.line2.put(tc.view());
    } else if (f.cross == raguard::CrossKind::Crossed) {
        sl.head.put(K2_P("CC crossed"));
        sl.add("WARN", Ident::Warn);
    } else if (f.cross == raguard::CrossKind::Hint) {
        sl.head.put(K2_P("Flip cable?"));
        sl.add("WARN", Ident::Warn);
        sl.line.put(text::conn::kFlipL);
    } else if (conn::source_asleep(f)) {
        sl.dim = false;
        sl.head.put(K2_P("Ready"));
        sl.add(K2_P("ASLEEP"), Ident::Ok);
    } else if (f.wait == raguard::WaitKind::ChargerWaiting) {
        sl.dim = false;
        sl.head.put(K2_P("Ready"));
        sl.add("WAIT", Ident::Ok);
    } else if (f.wait == raguard::WaitKind::DualRolePort) {
        sl.head.put(K2_P("Dual-role"));
        sl.line.put(text::conn::kDualRoleL);
    } else {
        sl.head.put(K2_P("No charger"));
    }
}

[[gnu::noinline]] void build_slice_cable(Ident &sl, const TabData &d, const conn::Facts &f) {
    sl.tag = text::conn::kSliceTagCable;
    sl.warn = d.ul.cable_limited;   // read cables, plain ones and a direct plug are Stack slices (stack_cable)
    sl.dim = true;
    if (f.cable_fact == cablefact::Fact::ChipSilent) {
        sl.head.put(K2_P("Silent chip"));
        sl.add("CHIP", Ident::Warn);
    } else if (f.cable_fact == cablefact::Fact::VconnOcp || f.cable_fact == cablefact::Fact::ChipHot) {
        sl.head.put(K2_P("Not read"));   // the PD chip cut VCONN: the reason in caution ink
        sl.line2_warn = true;
        sl.line2.put(f.cable_fact == cablefact::Fact::VconnOcp ? text::conn::kVconnOcpL : text::conn::kChipHotL);
    } else {
        sl.head.put(K2_P("Not read"));
        if (!f.inline_sink && f.vbus_mv >= 0 && f.vbus_mv < raguard::kVbusAttachedMv) {
            sl.add(K2_P("VCONN OK"), Ident::Plain);
            sl.line.put(K2_P("No VBUS"));
        } else if (f.inline_sink) {
            sl.line.put(K2_P("Inline link"));
        }
        if (d.cable_mohm >= 0) {
            StrBuf<10> rc;
            put_mohm_chip(rc, d.cable_mohm);
            sl.add(rc.view(), Ident::Neutral);
        }
    }
}

[[gnu::noinline]] void build_slice_sink(Ident &sl, const TabData &d, const conn::Facts &f,
                                        pd::PdVerdict verdict, pd::PdNoneWhy none_why) {
    sl.tag = text::conn::kSliceTagSink;
    if (fusb302::identify_current()) {
        const pd::Identity &pid = fusb302::identify_identity();
        uint32_t smw = 0, smv = 0, sma = 0;
        for (uint32_t raw : d.sink) {
            const pd::Pdo p = pd::decode_pdo(raw);
            const uint32_t mw = p.max_mw ? p.max_mw : (p.max_mv > 0 && p.max_ma > 0 ? uint32_t(p.max_mv) * p.max_ma / 1000u : 0u);
            if (mw > smw) { smw = mw; smv = p.max_mv; sma = p.max_ma; }
        }
        const bool head_vendor = smw == 0 && pid.valid && !pid.vendor.empty() && text_width(kMid, pid.vendor.c_str()) <= 132;
        if (smw > 0) put_w_hero(sl.head, smw);
        else if (head_vendor) sl.head.put(pid.vendor.c_str());
        else sl.head.put(K2_P("Device read"));
        const uint32_t irev = fusb302::identify_status().revision;
        if (irev != 0) {
            StrBuf<10> rv;
            rv.put("PD").put_u32((irev >> 28) & 0xFu).put_char('.').put_u32((irev >> 24) & 0xFu);
            sl.add(rv.view(), Ident::Plain);
        }
        if (smv > 0 && sma > 0) put_va(sl.line, smv, sma);
        if (pid.valid) {
            StrBuf<36> seg;
            if (!sl.line.view().empty()) seg.put(" \xC2\xB7 ");
            seg.put_hex(pid.vid, 4).put_char(':').put_hex(pid.pid, 4);
            if (!pid.vendor.empty() && !head_vendor) seg.put_char(' ').put(pid.vendor.c_str());
            if (!kit::id_line_put(sl.line, seg.view())) {
                seg.clear();
                if (!sl.line.view().empty()) seg.put(" \xC2\xB7 ");
                seg.put_hex(pid.vid, 4).put_char(':').put_hex(pid.pid, 4);
                kit::id_line_put(sl.line, seg.view());
            }
        }
        if (!d.sink.empty()) {
            StrBuf<32> ss;
            sink_summary(d.sink, ss);
            sl.line2.put(ss.view());
        }
        return;
    }
    if (d.k2_sink) {
        sl.head.put("K2");
        sl.add("SELF", Ident::Solid);
        if (d.vbus_mv >= 1000 && d.ibus_ma >= 0) {
            put_va(sl.line, static_cast<uint32_t>(d.vbus_mv), static_cast<uint32_t>(d.ibus_ma));
            StrBuf<16> ws;
            put_w_hero(ws, d.live_mw);
            StrBuf<20> seg;
            seg.put(" \xC2\xB7 ").put(ws.view());
            kit::id_line_put(sl.line, seg.view());
        }
        return;
    }
    const bool live_inline = f.inline_sink || d.in_use || (d.vbus_mv > pd::kVSafe5MaxMv && !d.k2_sink);
    if (live_inline) {
        if (d.vbus_mv >= 1000 && d.ibus_ma >= 0) {
            put_w_hero(sl.head, d.live_mw);
            put_va(sl.line, static_cast<uint32_t>(d.vbus_mv), static_cast<uint32_t>(d.ibus_ma));
            kit::id_line_put(sl.line, (verdict == pd::PdVerdict::None && d.vbus_mv <= pd::kVSafe5MaxMv)
                                         ? " \xC2\xB7 no PD"
                                         : " \xC2\xB7 live draw");
            return;
        }
        sl.head.put(K2_P("In use"));
        if (d.vbus_mv >= 1000) {
            put_v(sl.line, static_cast<uint32_t>(d.vbus_mv));
            sl.line.put_char('V');
        } else if (verdict == pd::PdVerdict::None) {
            sl.line.put(conn::no_pd_line(conn::Tab::Sink, none_why));
        }
        return;
    }
    sl.dim = true;
    if (f.wait == raguard::WaitKind::DualRolePort) {
        sl.head.put(K2_P("Dual-role"));
        sl.line.put(K2_P("Phone or tablet on port?"));
    } else {
        sl.head.put(K2_P("No sink"));
    }
}


}  // namespace

namespace {
// The K2 is the sink only when no device is inline: self_powered() is the boot pin latch, which stays set while the
// driver has the switches open for a device behind the K2.
bool k2_is_sink(const pd::Link &link, bool ctx_inline) {
    return fusb302::self_powered() && !link.inline_mode() && !ctx_inline;
}
// The one cable staleness the Overview slice (LAST) and the Cable place (dim head) both show.
bool cable_stale_shown(const pd::Link &link) { return link.cable_stale() && held::cable_em().valid; }
}  // namespace

void ConnectionPage::fill_tab_data(void *tab_data, const MatchResult &r, const pd::SourceCaps &caps,
                                   std::span<const uint32_t> sink) const {
    auto &d = *static_cast<TabData *>(tab_data);
    const pd::Link &link = ctx_.ui->link();
    d.r = &r; d.caps = &caps; d.sink = sink;
    d.ul = fusb302::usb_link(dp_, dm_);          // the debounced ADC levels (Row D): a jittering pair repaints nothing
    d.waiting = link.attached() && link.waiting();
    d.k2_sink = k2_is_sink(link, ctx_.inline_mode);
    d.k2_sink_ok = fusb302::pin_rd() == 1;
    d.fc = static_cast<fastcharge::Protocol>(fc_);
    d.in_use = link.inline_mode();
    d.vbus_mv = vbus_;
    d.ibus_ma = ibus_;
    d.live_mw = (vbus_ >= 1000 && ibus_ >= 0) ? (static_cast<uint32_t>(vbus_) * static_cast<uint32_t>(ibus_) / 1000u) : 0u;
    d.vooc = vooc_;
    d.iq_ok = iq_have_ && iq_session_ == fusb302::session() && fusb302::interrogate_status().phase != pd::IqPhase::Idle;
    d.cable_mohm = current_cable_mohm(ctx_);
    d.stale_cable = cable_stale_shown(link);
    // A detach (VBUS gone, charger asleep) ends the session: the held contract stays readable, grey with one LAST pill, on the
    // Overview slices and on the Charger / Device places alike, until the next attach.
    d.stale_charger = !link.attached() && r.caps_seen;
    d.stale_sink = link.sink_left() && r.request_seen && !d.k2_sink;
}

// A slice with data in the Stack layout; false = a state slice (kit::Ident). painted = false when the budget ran out.
[[gnu::noinline]] bool ConnectionPage::paint_slice_stack(int i, const void *tab_data, bool focused, bool &painted) {
    const TabData &d = *static_cast<const TabData *>(tab_data);
    kit::Stack s;
    s.focused = focused;
    if (!(i == 0 ? stack_charger(s, d, facts_) : i == 1 ? stack_cable(s, d, facts_) : stack_sink(s, d))) return false;
    if (i == 0 ? d.stale_charger : i == 1 ? d.stale_cable : d.stale_sink) s.make_stale();
    const auto k = static_cast<std::size_t>(i);
    painted = kit::paint_stack(ctx_.content, s, false, slice_sig_[k], now_sig_[k], ctx_.budget, slice_layout(i));
    return true;
}

bool ConnectionPage::paint_overview(const MatchResult &r, const pd::SourceCaps &caps, std::span<const uint32_t> sink) {
    TabData d;
    fill_tab_data(&d, r, caps, sink);
    d.in_use = ctx_.ui->link_reset_inline();   // the Overview reads the inline latch the link reset keeps

    const int focus_slice = ctx_.ui->ring_view() ? -1 : static_cast<int>(tab_);
    for (int i = 0; i < 3; i++) {
        bool painted = true;
        if (paint_slice_stack(i, &d, i == focus_slice, painted)) {
            if (!painted) return false;
            continue;
        }
        Ident sl;
        sl.focused = (i == focus_slice);
        if (i == 0) build_slice_charger(sl, d, facts_, verdict_, none_why_);
        else if (i == 1) build_slice_cable(sl, d, facts_);
        else build_slice_sink(sl, d, facts_, verdict_, none_why_);
        if (sl.line.view().empty() && !sl.line2_warn) {   // facts only: a lone second line moves up (line has no warn ink)
            sl.line.put(sl.line2.view());
            sl.line2.clear();
        }
        if (i == 0 ? d.stale_charger : i == 1 ? d.stale_cable : d.stale_sink) sl.make_stale();
        if (!paint_identity(ctx_.content, sl, false, slice_sig_[static_cast<std::size_t>(i)], ctx_.budget, slice_layout(i)))
            return false;
    }
    g_conn_body_passes++;
    return true;
}

bool ConnectionPage::paint_actions_ident(const MatchResult &r, const pd::SourceCaps &caps, std::span<const uint32_t> sink) {
    const bool empty = conn::tab_empty(tab_, facts_) &&
                       !(tab_ == conn::Tab::Sink && (k2_is_sink(ctx_.ui->link(), ctx_.inline_mode) || fusb302::identify_current()));
    if (empty) {
        const conn::Empty e = conn::empty_state(tab_, facts_);
        return paint_ident_dim(ctx_.content, e.title, e.hint, id_sig_, ctx_.budget);
    }
    if (no_pd_body()) {
        return paint_ident_dim(ctx_.content, text::conn::kNoPd, conn::no_pd_line(tab_, none_why_), id_sig_, ctx_.budget);
    }
    TabData d;
    fill_tab_data(&d, r, caps, sink);
    return paint_place_ident(ctx_.content, tab_, d, id_sig_, ctx_.budget);
}

// An empty Info page: the dim headline and hint in its identity block, no fact or action rows.
bool ConnectionPage::paint_empty(bool) {
    const conn::Empty e = conn::empty_state(tab_, facts_);
    const Surface &c = ctx_.content;
    PaintBudget *const bg = ctx_.budget;
    const bool full = body_ != Body::Empty || body_tab_ != tab_;
    if (full) {
        body_ = Body::Empty; body_tab_ = tab_;
        row_sig_.fill(0); body_n_ = 0; tail_cleared_ = ctx_.blank; close_done_ = false;
        body_clear_y_ = kFooterY; id_sig_ = thumb_sig_ = 0;
    }
    if (!paint_ident_dim(c, e.title, e.hint, id_sig_, bg)) return false;
    ListDrawState st{tail_cleared_, body_clear_y_, bg};
    return paint_place_list(c, false, {first_, res_n_, tot_n_, thumb_sig_, row_sig_, body_n_, st}, noop_build_rows, nullptr);
}

bool ConnectionPage::paint_body(const MatchResult &r, const pd::SourceCaps &caps, std::span<const uint32_t> sink,
                                bool redraw) {
    // The no-PD gate (ROADMAP 2026-11-10, Row C): checked before allocating TabData / Rows on this frame.
    if (no_pd_body()) {
        const bool done = paint_no_pd_body(r, redraw);
        if (done) g_conn_body_passes++;
        return done;
    }
    TabData d;
    fill_tab_data(&d, r, caps, sink);
    const bool done = paint_body_locked(&d);
    if (done) g_conn_body_passes++;
    return done;
}

bool ConnectionPage::paint_body_locked(const void *tab_data) {
    const auto &d = *static_cast<const TabData *>(tab_data);
    const Surface &c = ctx_.content;
    PaintBudget *const bg = ctx_.budget;
    const bool full = body_ != Body::Rows || body_tab_ != tab_;
    if (full) {
        if (body_ == Body::Empty) first_ = 0;
        body_ = Body::Rows; body_tab_ = tab_;
        row_sig_.fill(0); body_n_ = 0; tail_cleared_ = ctx_.blank; close_done_ = false;
        body_clear_y_ = kFooterY; id_sig_ = thumb_sig_ = 0;
    }
    if (!paint_place_ident(c, tab_, d, id_sig_, bg)) return false;
    ListDrawState st{tail_cleared_, body_clear_y_, bg};
    const BodyBuildCtx bctx{tab_, &d};
    const bool dim = (tab_ == conn::Tab::Cable && d.stale_cable) || place_stale(tab_, d);   // a LAST read: every value grey, no unit colours
    return paint_place_list(c, dim, {first_, res_n_, tot_n_, thumb_sig_, row_sig_, body_n_, st}, build_body_rows, &bctx);
}

// The no-PD body (ROADMAP 2026-11-10, Row C): the dim identity headline (NO PD) and its one line, then only the rows
// that are actually measured - the Type-C advertisement (Rp level + VBUS), the draw on the Sink tab, a legacy fast-charge
// answer on the Source tab. paint_body only calls this when the paint signature moved.
bool ConnectionPage::paint_no_pd_body(const MatchResult &r, bool) {
    const char *line = conn::no_pd_line(tab_, none_why_);
    // The measured rows (at most three). The Type-C row uses the match's Rp reading (the active CC line driven into the
    // Rp window counts even before typec_ma()'s 3 s mark).
    const uint32_t rp_ma = r.typec_ma ? r.typec_ma : fusb302::typec_ma();
    return paint_no_pd_locked(line, rp_ma);
}

bool ConnectionPage::paint_no_pd_locked(const char *line, uint32_t rp_ma) {
    const Surface &c = ctx_.content;
    PaintBudget *const bg = ctx_.budget;
    const bool full = body_ != Body::NoPd || body_tab_ != tab_;
    if (full) {
        if (body_ == Body::Empty) first_ = 0;
        body_ = Body::NoPd; body_tab_ = tab_;
        row_sig_.fill(0); body_n_ = 0; tail_cleared_ = ctx_.blank; close_done_ = false;
        body_clear_y_ = kFooterY; id_sig_ = thumb_sig_ = 0;
    }
    if (!paint_ident_dim(c, text::conn::kNoPd, line, id_sig_, bg)) return false;
    ListDrawState st{tail_cleared_, body_clear_y_, bg};
    const NoPdBuildCtx bctx{tab_, static_cast<fastcharge::Protocol>(ctx_.fc), ctx_.pm_avg.current_ma, vbus_, vooc_, rp_ma};
    return paint_place_list(c, false, {first_, res_n_, tot_n_, thumb_sig_, row_sig_, body_n_, st}, build_no_pd_rows, &bctx);
}

void ConnectionPage::row_fn(void *ctx, int index, bool focused, kit::RowSpec &out) {
    auto *p = static_cast<ConnectionPage *>(ctx);
    out = kit::RowSpec{};
    const int idx = index;
    if (idx < 0 || idx >= p->n_items_) return;
    const conn::Item &it = p->items_[static_cast<std::size_t>(idx)];
    strpack::assign_sv(out.text, it.label);
    out.section_before = idx > 0 && p->items_[static_cast<std::size_t>(idx - 1)].act == conn::Act::ResetLink;
    if (it.act == conn::Act::ResetLink) {
        const bool armed = before(p->ctx_.now, p->reset_armed_until_);
        if (armed) {
            out.text_color = kCaution;
            out.tail = K2_PSV("ARMED");
            out.tail_color = kCaution;
            out.tail_tint = kCautionT;
            if (focused) out.note = text::conn::kNoteResetArmed;
        } else {
            out.text_color = kText;
            strpack::assign_sv(out.tail, it.tag);
            out.tail_color = kDim;   // no note until armed: the row says it (explainers go, user 2026-11-29)
        }
        return;
    }
    if (!it.enabled) {
        out.text_color = kInk3;
        strpack::assign_sv(out.tail, it.tag);
        out.tail_color = kInk3;
        out.chevron = false;
    } else {
        if (it.caution) {
            strpack::assign_sv(out.tail, it.tag);
            out.tail_color = kCaution;
        }
        out.chevron = !it.caution && (it.act == conn::Act::Details || it.act == conn::Act::Bench ||
                                      it.act == conn::Act::SavedCables || it.act == conn::Act::SpoofAs);
    }
    if (focused) {   // a blocked reason, else the setup a tool needs; no explainers
        if ((!it.enabled || it.caution) && it.why && it.why[0]) {
            strpack::assign_sv(out.note, it.why);
        } else if (it.act == conn::Act::Bench) {
            const bench::Acts b = bench::actions(conn::place_of(p->tab_));
            if (it.arg >= 0 && it.arg < b.n) strpack::assign_sv(out.note, bench::act_hint(b.a[it.arg]));
        }
#if K2_TWIN
        else if (it.act == conn::Act::TwinSave) {
            out.note = text::conn::kNoteLearnInline;   // the setup a learn needs (user 2026-12-01)
        }
#endif
    }
}

// The bottom bar: what the last action says, else the state of the shown place and the topology word. It goes
// through the footer cache, so a steady state writes nothing.
void ConnectionPage::paint_status(uint32_t now_ms) {
    StrBuf<40> txt;
    FooterTone tone = FooterTone::Info;
    const pd::IdStatus &ids = fusb302::identify_status();
    const int focus = act_sel_ < 0 ? 0 : first_act() + act_sel_;
    const bool focus_off = focus >= 0 && focus < n_items_ && !items_[static_cast<std::size_t>(focus)].enabled;
    // An action row's greyed item names why; the tool's own action says it only when OK is pressed.
    const conn::Item *row = act_sel_ >= 0 && focus < n_items_ ? &items_[static_cast<std::size_t>(focus)] : nullptr;
    if (focus_off && act_sel_ >= 0) {
        txt.put(items_[static_cast<std::size_t>(focus)].why);
        tone = row && row->act == conn::Act::Bench ? FooterTone::Error : FooterTone::Caution;   // a blocked tool, as on the Bench
    } else if (row && row->caution && row->why && row->why[0]) {
        txt.put(row->why);
        tone = FooterTone::Caution;
    } else if (row && row->act == conn::Act::Bench && !before(now_ms, op_until_)) {   // the focused tool's note
        const bench::Acts b = bench::actions(conn::place_of(tab_));
        if (row->arg >= 0 && row->arg < b.n) {   // the note in footer voice: a sentence
            char dec[64];   // decoded first: the first letter is capitalised, a packed string cannot be sliced
            const std::string_view hint = strpack::unpack(bench::act_hint(b.a[row->arg]), dec);
            if (!hint.empty()) txt.put_char(hint[0] >= 'a' && hint[0] <= 'z' ? static_cast<char>(hint[0] - 'a' + 'A') : hint[0]).put(hint.substr(1));
        }
    } else if (tab_ == conn::Tab::Sink && fusb302::interrogate_running()) {
        const pd::IqPhase p = fusb302::interrogate_status().phase;
        txt.put(p == pd::IqPhase::Reset1 || p == pd::IqPhase::Sniff1 ? K2_P("Resetting link...")
              : p == pd::IqPhase::Reset2 || p == pd::IqPhase::Sniff2 ? K2_P("Restoring link...")
                                                                     : K2_P("Asking device..."));
    } else if (ctx_.em_scanning) {
        txt.put(K2_P("Reading cable..."));
    } else if (before(now_ms, ctx_.em_listen_until)) {
        txt.put(K2_P("Listening for cable..."));
    } else {
        bool showed_id = false;
        if (id_asked_) {
            StrBuf<24> t;
            identify_status_text(ids, t);
            if (ids.state == pd::IdState::Running) {
                txt.put(t.view());
                showed_id = true;
            } else {   // Identify ended: its result stays a few seconds
                id_asked_ = false;
                set_op(t.c_str(), now_ms, 4000);
            }
        }
        if (!showed_id) {
            conn::StatusIn s;
            s.tab = tab_;
            s.f = facts_;
            s.spoof_armed = ctx_.cables.armed();
            s.sv = &survey::state();
            s.no_pd = no_pd_body();
            const bool op = before(now_ms, op_until_);
            if (op) s.op = op_.view();
            // The PD diagnosis verdict, only while its session is open: a finished one would contradict the tab's live state.
            char dv[pd::diag::screen::kVerdictChars + 8];
            const pd::diag::Report &dr = pd::diag::live::report();
            const bool diag_on = pd::diag::live::state() == pd::diag::live::State::Open && !dr.empty && !dr.no_pd;
            if (diag_on) {
                pd::diag::screen::verdict(dr, dv);
                s.diag = dv;
            }
            conn::status_text(s, txt);
            if (!op && s.spoof_armed && facts_.charger) tone = FooterTone::Caution;
            else if (diag_on && txt.view() == s.diag) tone = DiagnosisPage::tone_of(dr);
        }
    }
    // The bottom bar is not painted in the twin-rail chrome: the survey's progress and summary reach the screen as a toast.
    if (!before(now_ms, op_until_) && txt.view() != status_txt_.view()) {
        const pd::Survey &sv = survey::state();
        if (sv.running()) {
            ctx_.toast.show(FooterTone::Info, txt.view(), now_ms, 1500);
        } else if (status_txt_.view().substr(0, 8) == "Reading " && sv.ran()) {
            StrBuf<conn::kStatusCells + 1> sum;
            conn::read_summary(sv, sum);
            ctx_.toast.show(sv.silent() ? FooterTone::Caution : FooterTone::Ok, sum.view(), now_ms, 3000);
        }
    }
    status_txt_ = txt;
    (void)tone;
}

[[gnu::noinline]] static uint32_t mix_plug(uint32_t h, const cable_full::Plug &p) {
    h = mix_u32(h, uint32_t(p.svids_ack) | uint32_t(p.nsvid) << 1 | uint32_t(p.mode_ack) << 8);
    h = pg::mix_u16s(h, p.svid.data(), p.svid.size());
    return pg::mix_u32s(h, p.mode.data(), p.mode.size());
}

// The Cable tab's full-read data (SVIDs, modes, SOP'' identity): a finished read repaints the rows.
[[gnu::noinline]] static uint32_t mix_cable_full(uint32_t h, const cable_full::Full &f) {
    h = mix_u32(h, uint32_t(f.valid) | uint32_t(f.id2_ack) << 1 | uint32_t(f.id2_n) << 2);
    h = pg::mix_u32s(h, f.id2.data(), f.id2.size());
    return mix_plug(mix_plug(h, f.p1), f.p2);
}

[[gnu::noinline]] static uint32_t mix_identity(uint32_t h, const pd::Identity &id) {
    h = mix_u32(h, uint32_t(id.valid) | uint32_t(id.vid) << 8 | uint32_t(id.pid) << 16);
    return mix_u32(h, id.id_header);
}

[[gnu::noinline]] static uint32_t mix_mfr_info(uint32_t h, const pd::ManufacturerInfo &mfr) {
    h = mix_u32(h, uint32_t(mfr.valid));
    h = mix_u32(h, uint32_t(mfr.vid) | (uint32_t(mfr.pid) << 16));
    return pg::mix_cstr(h, mfr.name, sizeof mfr.name);
}

[[gnu::noinline]] static uint32_t mix_bat_mfr(uint32_t h, const pd::BatteryCaps &bat, const pd::BatteryStatus &bst,
                                            const pd::ManufacturerInfo &mfr) {
    struct S {
        uint16_t design_dwh, last_full_dwh, present_dwh;
        uint8_t bat_valid, bat_invalid_ref, bst_valid, bst_present, bst_invalid_ref, bst_charging;
    } s{
        bat.design_dwh, bat.last_full_dwh, bst.present_dwh,
        uint8_t(bat.valid), uint8_t(bat.invalid_ref), uint8_t(bst.valid),
        uint8_t(bst.present), uint8_t(bst.invalid_ref), bst.charging,
    };
    return mix_mfr_info(mix_pod(h, s), mfr);
}

[[gnu::noinline]] static uint32_t mix_dev_extra(uint32_t h, const pd::ManufacturerInfo &batt_mfr, const pd::Status &st) {
    struct S {
        uint8_t valid, internal_temp_c, present_input, battery_input, event_flags, temp_status, power_status;
    } s{
        uint8_t(st.valid), st.internal_temp_c, st.present_input, st.battery_input,
        st.event_flags, st.temp_status, st.power_status,
    };
    return mix_pod(mix_mfr_info(h, batt_mfr), s);
}

[[gnu::noinline]] static uint32_t mix_cable_state(uint32_t h, const pd::Emarker &em) {
    const pd::Emarker &hem = held::cable_em();
    struct S {
        uint32_t vdo4, cable_seq, held_vdo3, held_vdo4;
        uint16_t vid, max_power_w, held_vid;
        uint8_t valid, active, num_vdos, sop, held_valid, orient;
    } s{
        em.raw_vdos[4], fusb302::cable_seq(), hem.raw_vdos[3], hem.raw_vdos[4],
        em.vid, em.max_power_w, hem.vid,
        uint8_t(em.valid), uint8_t(em.is_active), em.num_vdos, uint8_t(em.sop),
        uint8_t(hem.valid), uint8_t(held::cable_answered().orientation),
    };
    return mix_cable_full(mix_pod(h, s), held::cable_extra());
}

[[gnu::noinline]] static uint32_t mix_vdm_svids(uint32_t h, const pd::VdmInfo &v) {
    h = mix_identity(h, v.identity);
    h = mix_u32(h, v.num_svids);
    return pg::mix_u16s(h, v.svids.data(), v.num_svids);
}

void ConnectionPage::update(uint32_t now_ms) {
    PaintBudget *const bg = ctx_.budget;
    const pd::Link &link = ctx_.ui->link();
    title_badge(ctx_.stale());
    if (bg && bg->more) return;
    sense(now_ms);
    auto_wake(now_ms);
    cable_presence(now_ms);
    if (iq_asked_ && !fusb302::interrogate_running()) {
        iq_asked_ = false;
        const pd::IqStatus &iq = fusb302::interrogate_status();
        const char *msg = iq.why == pd::IqWhy::SourceResets ? K2_P("Charger resets")
                        : iq.why == pd::IqWhy::SourceRestarts ? K2_P("Charger restarts")
                        : iq.ok_mask != 0 ? K2_P("Device read") : K2_P("No answer");
        set_op(msg, now_ms, 4000);
    }
#if K2_TWIN
    if (ts_wait_ && !twin_hw::inline_running()) twin_save_end(now_ms);
#endif
    build_items();   // the action rows and the OK verb follow the live state
    if (em_read_pending_ && ctx_.em_listen_until == 0) {
        em_read_pending_ = false;
        if (ctx_.em_quiet) {
            read_failed(now_ms);
        } else if (view_ == View::Actions) {
            exit_actions();
        }
    }
    if (view_ == View::Actions) {
        if (act_sel_ < 0) act_sel_ = 0;
        if (act_sel_ >= act_count()) act_sel_ = std::max(0, act_count() - 1);
    } else {
        act_sel_ = -1;
    }
    paint_status(now_ms);
    if (bg && bg->more) return;

    // Cheap pre-check: hash only the inputs that can reach the screen -- view, ring focus, link state,
    // settled/shown caps (not live rx_count/raw_header so rapid renegotiation storms before settle do
    // not churn), displayed contract fields, sink/identify headers, e-marker & cable resistance, VDM,
    // debounced fc/ADC/VBUS, and debounced port-sense facts.
    const pd::SourceCaps &shown_caps = held::shown_caps();
    const pd::Contract &ct = fusb302::contract();
    const pd::SinkCapsSeen &sniffed = fusb302::sink_caps();
    const pd::IdStatus &idst = fusb302::identify_status();
    const pd::Emarker &em = fusb302::emarker();
    const pd::VdmInfo &vdm = fusb302::vdm();
    const pd::VdmInfo &snk = fusb302::sink_vdm();
    const int32_t cable_mohm = current_cable_mohm(ctx_);
    // Row D: debounce the volatile inputs before they reach a signature -- the fast-charge verdict, the
    // ADC levels behind the usb-link family and the Rp reading, and the Type-C row's VBUS. A value must
    // hold kHoldMs to commit, so a flapping input never even runs match_live() on a steady link.
    fc_ = fc_h_.commit(uint32_t(ctx_.fc), now_ms);
    dp_ = static_cast<int32_t>(dp_h_.commit(uint32_t(ctx_.analog ? ctx_.analog->dp_mv : -1), now_ms));
    dm_ = static_cast<int32_t>(dm_h_.commit(uint32_t(ctx_.analog ? ctx_.analog->dm_mv : -1), now_ms));
    cc1_ = static_cast<int32_t>(cc1_h_.commit(uint32_t(ctx_.analog ? ctx_.analog->cc1_mv : -1), now_ms));
    cc2_ = static_cast<int32_t>(cc2_h_.commit(uint32_t(ctx_.analog ? ctx_.analog->cc2_mv : -1), now_ms));
    const int32_t vbus_mv = static_cast<int32_t>(
        vbus_h_.commit(uint32_t(typec_vbus_mv(ctx_.pm_online, ctx_.vbus_fast_mv)), now_ms));
    vbus_ = vbus_mv;
    ibus_ = static_cast<int32_t>(
        ibus_h_.commit(uint32_t(typec_ibus_ma(ctx_.pm_online, ctx_.pm_avg.current_ma)), now_ms));
    if (!ctx_.vooc.seen) vooc_ = 0;   // a session end clears the note at once
    else if (!vooc_ || uint32_t(now_ms - vooc_at_) >= kVoocNoteMs) { vooc_ = 1u << 16 | ctx_.vooc.r82; vooc_at_ = now_ms; }
    const pd::AppleInfo &ap = fusb302::apple_info();
    struct CheapSig {
        uint32_t vooc, live_offer_mw, cable_mohm, session, fc, dp, dm, cc1, cc2, vbus;
        uint16_t ct_mv, ct_op_ma, ct_max_ma, id_ok, vdm_modes_svid;
        uint8_t view, ring, charger, inline_sink, sink_seen, cable, asleep, cross, vbus_att;
        uint8_t offer_src, offer_thr, cable_src, attached, waiting, inline_mode, fake, active_cc, tab;
        uint8_t topo, wait, self_pwr, cable_stale, sink_left, verdict, none_why, cable_fact;
        uint8_t caps_valid, caps_num, caps_epr, caps_rev, caps_epr_part;
        uint8_t ct_valid, ct_ready, ct_acc, ct_rej, ct_pos, ct_flags;
        uint8_t sniff_valid, sniff_n, id_cur, id_num, pd_traffic, pin_rd, has_analog;
        uint8_t vdm_num_modes, vdm_cuk, vdm_mi, vdm_mi_cmd;
        uint8_t ap_valid, ap_why, ap_reads, ap_ok, ct_epr, pad1;
    } cs{
        vooc_, held::live_offer_mw(), static_cast<uint32_t>(cable_mohm), fusb302::session(), fc_,
        uint32_t(dp_), uint32_t(dm_), uint32_t(cc1_), uint32_t(cc2_), uint32_t(vbus_),
        ct.mv, ct.op_ma, ct.max_ma, idst.ok_mask, vdm.modes_svid,
        uint8_t(view_), uint8_t(ctx_.ui->ring_view()), uint8_t(facts_.charger), uint8_t(facts_.inline_sink),
        uint8_t(facts_.sink_seen), uint8_t(facts_.cable), uint8_t(conn::source_asleep(facts_)),
        uint8_t(facts_.cross), uint8_t(facts_.vbus_mv >= raguard::kVbusAttachedMv),
        uint8_t(held::offer_source()), uint8_t(held::offer_throttled()), uint8_t(held::cable_source()),
        uint8_t(link.attached()), uint8_t(link.waiting()), uint8_t(link.inline_mode()), uint8_t(pd::is_fake()),
        fusb302::active_cc(), uint8_t(tab_),
        uint8_t(facts_.topo), uint8_t(facts_.wait), uint8_t(fusb302::self_powered()),
        uint8_t(link.cable_stale()), uint8_t(link.sink_left()), uint8_t(verdict_), uint8_t(none_why_),
        uint8_t(facts_.cable_fact),
        uint8_t(shown_caps.valid), shown_caps.num_pdos, uint8_t(shown_caps.epr), shown_caps.spec_rev,
        uint8_t(shown_caps.epr_partial),
        uint8_t(ct.valid), uint8_t(ct.ready), uint8_t(ct.accepted), uint8_t(ct.rejected), ct.pos, ct.flags,
        uint8_t(sniffed.valid), sniffed.n, uint8_t(fusb302::identify_current()),
        idst.num_sink_pdos, uint8_t(fusb302::pd_traffic()), fusb302::pin_rd(), uint8_t(ctx_.analog.has_value()),
        vdm.num_modes, uint8_t(vdm.cuktech), uint8_t(vdm.xiaomi), vdm.xiaomi_cmd,
        uint8_t(ap.valid), uint8_t(ap.why), ap.reads, ap.ok, uint8_t(ct.epr), 0,
    };
    uint32_t c = mix_pod(cs);
    if (shown_caps.valid) {
        const std::size_t np = std::min<std::size_t>(shown_caps.num_pdos, pd::kMaxPdos);
        for (std::size_t i = 0; i < np; i++) {
            c = mix_u32(c, shown_caps.pdos[i].raw);
            c = mix_u32(c, uint32_t(shown_caps.pdos[i].max_mv) | uint32_t(shown_caps.pdos[i].max_ma) << 16);
        }
    }
    c = pg::mix_u32s(c, sniffed.raw.data(), sniffed.n);
    c = pg::mix_u32s(c, idst.sink_pdos.data(), idst.num_sink_pdos);
    c = mix_cable_state(c, em);
    c = mix_vdm_svids(c, vdm);
    c = pg::mix_u32s(c, vdm.modes.data(), vdm.num_modes);
    {   // the lab-only Apple readout's rows (the serial is never displayed nor hashed)
        c = pg::mix_cstr(c, ap.product.data(), ap.product.size());
        c = pg::mix_cstr(c, ap.fw.data(), ap.fw.size());
        c = pg::mix_cstr(c, ap.hw.data(), ap.hw.size());
    }
    c = mix_vdm_svids(c, snk);
    if (view_ == View::Overview) {   // the Charger slice's LIM chip
        const pd::LimStatus &ls = fusb302::limit_status();
        std::array<uint8_t, pd::kLimPackBytes> lb{};   // Off hashes as all zero: an armed limit keeps one tech on
        if (ls.state != pd::LimState::Off) pd::lim_pack(ls.cfg, lb);
        c = pg::mix_bytes(c, lb.data(), lb.size());
    }
    if (view_ == View::Overview && (!shown_caps.valid || !ct.valid || fusb302::self_powered())) {
        c = mix_u32(c, uint32_t(ibus_));
        c = mix_u32(c, uint32_t(ctx_.ui->link_reset_inline()));
    }
    const uint32_t svs = survey_sig(view_ == View::Overview || tab_ == conn::Tab::Source);
    c = mix_u32(c, svs);
    const bool iq_ok = iq_have_ && iq_session_ == fusb302::session() && fusb302::interrogate_status().phase != pd::IqPhase::Idle;
    uint32_t dev_sig = 2166136261u;
    {
        const pd::ExtInfo &ext = fusb302::ext();
        dev_sig = mix_bat_mfr(dev_sig, ext.battery, ext.battery_status, ext.mfr);
        dev_sig = mix_dev_extra(dev_sig, ext.batt_mfr, ext.status);
        dev_sig = mix_u32(dev_sig, uint32_t(ext.revision.valid) | uint32_t(ext.revision.rev_major) << 8 | uint32_t(ext.revision.rev_minor) << 16);
        if (iq_ok) {
            const pd::IqStatus &iq = fusb302::interrogate_status();
            dev_sig = mix_u32(dev_sig, uint32_t(iq.phase) | uint32_t(iq.ok_mask) << 8 | uint32_t(iq.num_sink_pdos) << 24);
            dev_sig = pg::mix_u32s(dev_sig, iq.sink_pdos.data(), iq.num_sink_pdos);
            dev_sig = mix_u32(dev_sig, uint32_t(iq.num_epr_pdos) | uint32_t(iq.epr_partial) << 8
                                     | uint32_t(iq.sink_ext_len) << 16 | uint32_t(iq.num_svids) << 24);
            const std::size_t n_ext = std::min<std::size_t>(iq.sink_ext_len, iq.sink_ext.size());
            for (std::size_t i = 0; i < n_ext; i++) dev_sig = mix_u32(dev_sig, iq.sink_ext[i]);
            dev_sig = mix_u32(dev_sig, iq.revision);
            dev_sig = mix_u32(dev_sig, uint32_t(iq.id.valid) | uint32_t(iq.id.vid) << 8 | uint32_t(iq.id.pid) << 16);
            dev_sig = mix_bat_mfr(dev_sig, iq.battery, iq.battery_status, iq.mfr);
            dev_sig = mix_dev_extra(dev_sig, iq.batt_mfr, iq.status);
        }
        if (fusb302::identify_current()) {
            const pd::Identity &iid = fusb302::identify_identity();
            const pd::ExtInfo &iext = fusb302::identify_ext();
            dev_sig = mix_u32(dev_sig, idst.revision);
            dev_sig = mix_u32(dev_sig, uint32_t(idst.dual_role) | uint32_t(idst.sink_ext_len) << 8);
            for (std::size_t i = 0; i < std::min<std::size_t>(idst.sink_ext_len, idst.sink_ext.size()); i++) dev_sig = mix_u32(dev_sig, idst.sink_ext[i]);
            dev_sig = mix_u32(dev_sig, uint32_t(iid.valid) | uint32_t(iid.vid) << 8 | uint32_t(iid.pid) << 16);
            if (iid.valid && !iid.vendor.empty()) dev_sig = pg::mix_cstr(dev_sig, iid.vendor.c_str());
            dev_sig = mix_bat_mfr(dev_sig, iext.battery, iext.battery_status, iext.mfr);
            dev_sig = mix_dev_extra(dev_sig, iext.batt_mfr, iext.status);
        }
    }
    const uint32_t c_base = mix_u32(c, dev_sig);
    const uint32_t fsig = static_cast<uint32_t>(first_);
    c = mix_u32(c_base, fsig);

    auto ensure_match = [&] {
        g_last_match = match_live(link);
        if (!g_last_match.caps_seen && !pd::is_fake() && link.attached() && !fusb302::pd_traffic()) {
            const uint8_t acc = fusb302::active_cc();
            const int32_t cc_mv = acc == 2 ? cc2_ : acc == 1 ? cc1_ : -1;
            if (cc_line_has_rp(cc_mv)) {
                g_last_match.typec_rp = true;
                if (!g_last_match.typec_ma) g_last_match.typec_ma = typec_ma_from_cc_mv(cc_mv);
            }
        }
        match_valid_ = true;
    };

    if (view_ == View::Actions) {
        const bool need_ident = !sig_valid_ || !match_valid_ || c != cheap_sig_ || id_sig_ == 0;
        if (need_ident) {
            if (!match_valid_ || c != cheap_sig_) ensure_match();
            if (!paint_actions_ident(g_last_match, g_book.caps, wants_now(iq_ok).pdos)) return;
            cheap_sig_ = c;
            sig_valid_ = true;
        }
        if (!actions_gap_cleared_) {
            const int16_t gap_y = kit::list_end(kit::kPlaceListY);
            if (gap_y < kFooterY) {
                if (bg && !bg->admit(static_cast<int>(ctx_.content.w) * (kFooterY - gap_y), true)) return;
                gfx_fill(ctx_.content, 0, gap_y, ctx_.content.w, static_cast<int16_t>(kFooterY - gap_y), kBg);
            }
            actions_gap_cleared_ = true;
        }
        ctx_.rows.set_count(act_count());
        ctx_.rows.select(act_sel_);
        ctx_.rows.draw(now_ms, bg);
        return;
    }

    if (!body_pending_ && sig_valid_ && c == cheap_sig_) return;   // nothing changed: skip match_live + the full sig
    const bool inputs_changed = !match_valid_ || c != cheap_sig_;
    cheap_sig_ = c;

    if (view_ == View::Overview) {
        if (inputs_changed) ensure_match();
        body_pending_ = true;
        const bool painted_all = paint_overview(g_last_match, g_book.caps, wants_now(iq_ok).pdos);
        if (painted_all) {
            sig_valid_ = true;
            body_pending_ = false;
        }
        return;
    }

    const bool empty = conn::tab_empty(tab_, facts_) && !(tab_ == conn::Tab::Sink && (k2_is_sink(ctx_.ui->link(), ctx_.inline_mode) || fusb302::identify_current()));
    if (empty) {
        match_valid_ = false;
        struct EmptySig {
            uint8_t tab, topo, inline_sink, wait, asleep, cross, wake_off, vbus_att, cable_fact;
        } es{
            uint8_t(tab_), uint8_t(facts_.topo), uint8_t(facts_.inline_sink), uint8_t(facts_.wait),
            uint8_t(conn::source_asleep(facts_)), uint8_t(facts_.cross), uint8_t(facts_.wake_port_off),
            uint8_t(facts_.vbus_mv >= raguard::kVbusAttachedMv), uint8_t(facts_.cable_fact),
        };
        const uint32_t h_base = mix_pod(es);
        const uint32_t h = mix_u32(h_base, fsig);
        if (!body_pending_ && sig_valid_ && h == sig_) return;
        const bool redraw = !sig_valid_;
        body_pending_ = true;
        const bool painted_all = paint_empty(redraw);
        const uint32_t new_fsig = static_cast<uint32_t>(first_);
        cheap_sig_ = mix_u32(c_base, new_fsig);   // reflect any first_ clamping done by paint_place_list()
        if (painted_all) {
            sig_ = mix_u32(h_base, new_fsig);
            sig_valid_ = true;
            body_pending_ = false;
        }
        return;
    }

    if (inputs_changed) ensure_match();
    const MatchResult &r = g_last_match;
    const pd::SourceCaps *caps = &g_book.caps;   // filled by match_live above
    const WantsList wl = wants_now(iq_ok);
    const std::span<const uint32_t> sink = wl.pdos;
    const usblink::Link ul = fusb302::usb_link(dp_, dm_);   // debounced levels (Row D)

    struct BodySig {
        uint32_t vbus_mv, cable_mohm, want_mv, want_ma, want_mw, want_pos;
        uint32_t gone, offered, src_max_mw, sink_max_mv, typec_ma;
        uint32_t svs, fsig, mbps, fc, vooc, dev_sig;
        uint8_t verdict, none_why, tab, waiting, caps_epr, caps_rev, r_verdict, r_flags;
        uint8_t pd_traffic, inline_mode, typec_rp, wl_src, ct_flags, ct_acc, ct_ready, ct_rej;
        uint8_t id_cur, ul_fam, ul_tbt, ul_dp, ul_clim, ul_dpa, ul_tbta, ul_dp2;
        uint8_t ul_dp4, self_pwr, pin_rd1, pad;
    } bs{
        uint32_t(vbus_mv), static_cast<uint32_t>(cable_mohm), r.want_mv, r.want_ma, r.want_mw, uint32_t(r.want_pos),
        uint32_t(r.gone), g_book.offered, r.src_max_mw, r.sink_max_mv, r.typec_ma,
        svs, fsig, ul.mbps, fc_, vooc_, dev_sig,
        uint8_t(verdict_), uint8_t(none_why_), uint8_t(tab_), uint8_t(link.waiting()),
        uint8_t(caps->epr), caps->spec_rev, uint8_t(r.verdict), uint8_t(r.flags),
        uint8_t(fusb302::pd_traffic()), uint8_t(link.inline_mode()), uint8_t(r.typec_rp), uint8_t(wl.src),
        ct.flags, uint8_t(ct.accepted), uint8_t(ct.ready), uint8_t(ct.rejected),
        uint8_t(fusb302::identify_current()), uint8_t(ul.family), uint8_t(ul.tbt), uint8_t(ul.dp),
        uint8_t(ul.cable_limited), uint8_t(ul.dp_adv), uint8_t(ul.tbt_adv), uint8_t(ul.dp_2lane),
        uint8_t(ul.dp_4lane), uint8_t(fusb302::self_powered()), uint8_t(fusb302::pin_rd() == 1), 0,
    };
    uint32_t h = mix_pod(bs);
    for (int i = 0; i < r.rows; i++) {
        const pd::Pdo &p = caps->pdos[i];
        h = mix_u32(h, uint32_t(r.row[i]) | uint32_t(p.type) << 8);
        h = mix_u32(h, uint32_t(p.min_mv) | uint32_t(p.max_mv) << 16);
        h = mix_u32(h, p.max_ma);
    }
    h = pg::mix_u32s(h, sink.data(), sink.size());
    h = mix_cable_state(h, em);
    h = mix_vdm_svids(h, vdm);
    h = mix_vdm_svids(h, snk);
    if (!body_pending_ && sig_valid_ && h == sig_) return;
    const bool redraw = !sig_valid_;   // invalidated (page entered, tab, pop-up closed, repaint pass): the area is stale
    body_pending_ = true;
    const bool painted_all = paint_body(r, *caps, sink, redraw);
    cheap_sig_ = mix_u32(c_base, static_cast<uint32_t>(first_));   // reflect any scroll clamping done by place_first() during paint
    if (painted_all) {
        sig_ = h;
        sig_valid_ = true;
        body_pending_ = false;
    }
}

}  // namespace k2
