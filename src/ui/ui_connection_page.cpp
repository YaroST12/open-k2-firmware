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
#include "k2/guard/guard_hw.hpp"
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
constexpr uint32_t kRetryToastMs = 0x40000000u;   // shown for as long as the retry runs (re-armed if anything clears it)
static_assert(fits_px_p(kLabelAdv, K2_PSV("Reading. Wiggle cable"), kToastTextPx), "the retry toast is wider than the pill");
static_assert(fits_px_p(kLabelAdv, K2_PSV("Replug charger to read"), kToastTextPx), "the listen-miss toast is wider than the pill");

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

// The caps the page paints: the list offered now, without the book's rows that are gone from it.
const pd::SourceCaps &page_caps(const MatchResult &r) { return r.caps_seen ? held::shown_caps() : g_book.caps; }

// The charger itself gives less than it did on this attach: a list with 3 A at most is then its power cut, not the cable.
bool cut_by_charger(const pd::PowerCut &cut) { return cut.watts() && cut.why() != pd::LimitWhy::Cable; }
rdintent::LinkCable list_cable(const pd::SourceCaps &caps, const pd::PowerCut &cut) {
    return cut_by_charger(cut) ? rdintent::LinkCable::Free : rdintent::link_cable(caps, claim_w());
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
    pulse_live_ = false;
    wake_asleep_ = asleep_run_ = false;
    op_.clear();
    op_until_ = 0;
    em_read_pending_ = false;
    reboot_ask_ = false;
    id_asked_ = false;
    iq_asked_ = false;
    iq_armed_until_ = 0;
    ts_disarm();
    reset_armed_until_ = 0;
    first_ = 0;
    res_n_ = 0;
    tot_n_ = 0;
    id_sig_ = thumb_sig_ = 0;
    slice_sig_.fill(0);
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
    spec_log_ = false;
    act_sel_ = -1;
    reset_armed_until_ = 0;
    iq_armed_until_ = 0;
    ts_disarm();
    em_read_pending_ = false;
    reboot_ask_ = false;
    first_ = 0;
    const bench::Place p = conn::place_of(focus);
    title_ = &rail::place(static_cast<unsigned>(p));
    slice_sig_.fill(0);
}

// Direct Spec entry (remote / open_connection): locks to one slice's full scrollable fact sheet.
void ConnectionPage::lock(conn::Tab t) {
    tab_ = t;
    view_ = View::Spec;
    direct_spec_ = true;
    spec_log_ = false;
    act_sel_ = -1;
    reset_armed_until_ = 0;
    iq_armed_until_ = 0;
    ts_disarm();
    em_read_pending_ = false;
    reboot_ask_ = false;
    first_ = 0;
    const bench::Place p = conn::place_of(t);
    title_ = &rail::place(static_cast<unsigned>(p));
}

void ConnectionPage::set_actions_mode(bool on) {
    reboot_ask_ = false;
    spec_log_ = false;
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
    spec_log_ = false;
    act_sel_ = -1;
    reset_armed_until_ = 0;
    iq_armed_until_ = 0;
    ts_disarm();
    em_read_pending_ = false;
    reboot_ask_ = false;
    const bench::Place p = conn::place_of(t);
    title_ = &rail::place(static_cast<unsigned>(p));
    invalidate();
}

void ConnectionPage::enter_actions() {
    view_ = View::Actions;
    spec_log_ = false;
    reset_armed_until_ = 0;
    iq_armed_until_ = 0;
    ts_disarm();
    actions_gap_cleared_ = false;
    const bench::Place p = conn::place_of(tab_);
    title_ = &rail::place(static_cast<unsigned>(p));
    build_items();
    act_sel_ = std::clamp<int>(ctx_.keep.place_sel[static_cast<int>(p)], 0, std::max(0, act_count() - 1));
    ctx_.rows.detach();
    ctx_.rows.init(ctx_.content, kit::kPlaceListY, &ConnectionPage::row_fn, this);
    invalidate();
}

void ConnectionPage::enter_spec(bool log) {
    if (view_ == View::Actions) ctx_.rows.detach();
    ctx_.toast.clear();
    view_ = View::Spec;
    spec_log_ = log;
    first_ = 0;
    act_sel_ = -1;
    reset_armed_until_ = 0;
    iq_armed_until_ = 0;
    ts_disarm();
    em_read_pending_ = false;
    reboot_ask_ = false;
    const bench::Place p = conn::place_of(tab_);
    title_ = &rail::place(static_cast<unsigned>(log ? bench::Place::Log : p));
    invalidate();
}

void ConnectionPage::exit_actions() {
    ctx_.toast.clear();
    enter_spec();
}

void ConnectionPage::leave() {
    ctx_.keep.link_tab = static_cast<uint8_t>(tab_);
    presence_.reset();   // leaving the page stops the pulses
    pulse_live_ = false;
    if (view_ == View::Actions) ctx_.rows.detach();
    op_.clear();
    op_until_ = 0;
    em_read_pending_ = false;
    retry_stop();
    reboot_ask_ = false;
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
    body_ = Body::None;
    body_n_ = 0;
    tail_cleared_ = false;
    body_clear_y_ = kFooterY;
    row_sig_.fill(0);
    slice_sig_.fill(0);
    id_sig_ = thumb_sig_ = 0;
    actions_gap_cleared_ = false;
    status_.invalidate();
    ask_.invalidate();
    if (view_ == View::Actions) ctx_.rows.invalidate();
}

Strip ConnectionPage::labels() const {
    const bool share = (tab_ == conn::Tab::Source && held::shown_caps().valid) || (tab_ == conn::Tab::Cable && held::cable_em().valid);
#if K2_TWIN
    const bool ts_run = ts_wait_ && twin_hw::inline_running();
#else
    constexpr bool ts_run = false;
#endif
    if (reboot_ask_) return {{sl::Back, sl::None, sl::Go, sl::None}};   // no cursor on the alert: Up/Dn blank
    const sl::Id back = ((iq_asked_ && fusb302::interrogate_running()) || ts_run || em_retry_) ? sl::Stop : sl::Back;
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
    if (reboot_ask_) {   // the alert takes every key but a long BACK (Home, as everywhere)
        if (e.button == Button::Back && !shrt) return false;
        if (shrt && e.button == Button::Back) {
            reboot_ask_ = false;
            invalidate();
            set_op(K2_R("Cancelled"), ctx_.now);
            update(ctx_.now);
        } else if (shrt && e.button == Button::Ok) {
            reboot_go(ctx_.now);
            if (ctx_.ui->menu() == Menu::Connection) update(ctx_.now);
        }
        return true;
    }
#if K2_TWIN
    if (shrt && e.button == Button::Back && ts_wait_ && twin_hw::inline_running()) {
        twin_hw::inline_cancel();
        ts_wait_ = false;
        ctx_.toast.show(FooterTone::Caution, K2_PSV("Stopped. Link reset"), ctx_.now);
        update(ctx_.now);
        return true;
    }
#endif
    if (shrt && e.button == Button::Back && em_retry_) {
        retry_stop();
        set_op(K2_R("Cancelled"), ctx_.now);
        update(ctx_.now);
        return true;
    }
    const bool iq_busy = iq_asked_ && fusb302::interrogate_running();
    if (shrt && e.button == Button::Back && iq_busy) {
        fusb302::interrogate_abort();
        iq_asked_ = false;
        set_op(K2_R("Cancelled"), ctx_.now);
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
                title_ = &rail::place(static_cast<unsigned>(conn::place_of(tab_)));
                update(ctx_.now);
                return true;
            case Button::Minus:
                if (tab_ == conn::Tab::Sink) tab_ = conn::Tab::Cable;
                else if (tab_ == conn::Tab::Cable) tab_ = conn::Tab::Source;
                title_ = &rail::place(static_cast<unsigned>(conn::place_of(tab_)));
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
            if (it.act == conn::Act::ProbeLog) {
                enter_spec(true);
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
    op_.set<"%s">(text);
    op_until_ = now_ms + ms;
    if (op_until_ == 0) op_until_ = 1;
    const std::string_view sv = op_.view();
    if (view_ != View::Actions && sv == "Device read") return;
    // The messages with a tone of their own, grouped: 4 Ok, 5 Error, the rest Caution. The same packed strings the callers pass.
    static constexpr std::array<const char *, 13> kToned{
        K2_P("Cable saved"), K2_P("Cable updated"), K2_P("Device read"), K2_P("Rescanned (rebooted)"),
        K2_P("Flash error"), K2_P("Library full"), K2_P("Storage full"), K2_P("Storage full. Not updated"), K2_P("Failed to read"),
        K2_P("Power K2 via USB port"), K2_P("OK again resets the link"), K2_P("Reboot refused. Read again"), K2_P("Replug charger to read")};
    FooterTone tone = FooterTone::Info;
    for (std::size_t i = 0; i < kToned.size(); i++) {
        StrBuf<28> t;
        t.put(kToned[i]);
        if (t.view() == sv) tone = i < 4 ? FooterTone::Ok : i < 9 ? FooterTone::Error : FooterTone::Caution;
    }
    ctx_.toast.show(tone, sv, now_ms, ms);
}

void ConnectionPage::share_caps(uint32_t now_ms) {
    const pd::SourceCaps &caps = held::shown_caps();
    if (!caps.valid) { set_op(K2_R("No caps yet"), now_ms); return; }
    const std::size_t len = qrshare::records::pdcaps(caps, ctx_.ui->share_buffer());
    ctx_.ui->open_share(qrshare::Type::PdCaps, qrshare::kSchemaPdCaps, "Source caps", len, now_ms);   // k2-plain: share title is memcpy'd
}

// The held cable as a share record: its identity and, after a full read, the answers a saved clone of it would hold. The
// quirk table (420 bytes) is leased from scratch::arena() and released before open_share() paints.
void ConnectionPage::share_cable(uint32_t now_ms) {
    const pd::Emarker &em = held::cable_em();
    if (!em.valid || em.num_vdos < 5 || (em.spec_rev != 1 && em.spec_rev != 2)) { set_op(K2_R("No cable read"), now_ms); return; }
    const emrec::Record rec = emrec::make({em.raw_vdos.data(), 5}, em.spec_rev, K2_P("Live cable"));
    std::size_t len = 0;
    {
        const scratch::Lease lease(K2_R("conn.share"));
        auto &quirks = scratch::make<emk_quirk::Quirks>();
        if (const cable_full::Full *full = held::cable_full_of(em)) emk_full::to_quirks(*full, quirks);
        len = qrshare::records::emarker(rec, K2_P("Live cable"), &quirks, ctx_.ui->share_buffer());
    }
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
    a.drp_source = fusb302::source_is_drp();
    a.caps_valid = held::shown_caps().valid;
    a.cable_valid = held::cable_em().valid;
    a.ask_5a = list_cable(held::shown_caps(), ctx_.ui->power_cut()) != rdintent::LinkCable::Free;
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
    if (ran && ctx_.em_scanning) {   // the stepped read goes on from the main loop: read_cable_done() when it is over
        em_wait_ = true;
        return;
    }
    read_cable_done(ran, ctx_.now);
}

void ConnectionPage::read_cable_done(bool ran, uint32_t done_ms) {
    if (ran && ctx_.ui->em_cut()) {   // PD traffic kept taking the chip (the driver restarted the read and gave up), or another end
        const emk_scan::Cut why = fusb302::cable_scan_cut();
        if (why == emk_scan::Cut::Interrupted || why == emk_scan::Cut::Busy) read_failed(done_ms, K2_P("PD link busy. Read again"));
        else read_failed(done_ms);
    } else if (ran && ctx_.ui->take_emk_ask()) {   // the miss is recorded; the CC cycle that would kill this K2 waits for the user's Go
        open_reboot_ask();
    } else if (ran && ctx_.em_found) {
        held::mark_cable_probed();
        if (view_ == View::Actions) exit_actions();   // the chip details are the result of the read
    } else if (ran && ctx_.em_listen_until != 0) {
        em_read_pending_ = true;
        set_op(K2_R("Listening..."), done_ms);
    } else if (ran && ctx_.ui->emarker_is_vconn() &&
               fusb302::last_cable_read().fault == pd::VconnFault::None &&
               ctx_.ui->emk_retry_ok(ctx_.ui->link().attached()) &&
               fusb302::cable_retry_start(fusb302::last_cable_read().mode != emk_attached::Mode::Alone)) {
        held::clear_cable();   // as read_failed: the Cable view shows the miss's verdict under the toast
        if (view_ == View::Actions) exit_actions();
        em_retry_ = true;
        em_retry_attached_ = ctx_.ui->link().attached();
        set_op(K2_R("Reading. Wiggle cable"), done_ms, kRetryToastMs);
    } else {
        read_failed(done_ms);
    }
}

// Every UI tick while the retry runs. A stop that is not the user's (VBUS, inline, a run or the remote taking the link) reads as a
// failed read; the answer is the one-shot read's success.
void ConnectionPage::retry_tick(uint32_t now_ms) {
    const emk_retry::State s = fusb302::cable_retry_poll();
    if (s == emk_retry::State::Running && ctx_.ui->emk_retry_ok(em_retry_attached_)) {
        if (!ctx_.toast.active(now_ms)) set_op(K2_R("Reading. Wiggle cable"), now_ms, kRetryToastMs);
        return;
    }
    em_retry_ = false;
    em_retry_attached_ = false;
    if (s == emk_retry::State::Found && fusb302::cable_retry_finish()) {
        ctx_.toast.clear();
        ctx_.ui->emk_retry_read(ctx_.now > now_ms ? ctx_.now : now_ms);
        return;
    }
    fusb302::cable_retry_stop();
    set_op(K2_R("Failed to read"), now_ms);
}

void ConnectionPage::retry_stop() {
    if (!em_retry_) return;
    em_retry_ = false;
    em_retry_attached_ = false;
    fusb302::cable_retry_stop();
    ctx_.toast.clear();
}

// A failed read clears any stale held cable data and returns to the Cable tab so the user sees the new verdict
// ("Chip, no answer" / "No chip") with the error toast kept visible.
void ConnectionPage::read_failed(uint32_t now_ms, const char *why) {
    held::clear_cable();
    if (view_ == View::Actions) exit_actions();   // clears the toast: say it after
    set_op(why, now_ms);
}

namespace {
// The REBOOT CHARGER alert: band, then five font-16 lines at x6 on a 20 px pitch (UI_SYSTEM 5.x AlertBand).
constexpr std::string_view kAskWord = K2_PSV("REBOOT CHARGER");
constexpr std::string_view kAskLines[] = {K2_PSV("No answer from the cable"), K2_PSV("OK reboots the charger,"),
                                          K2_PSV("the screen goes dark."), K2_PSV("Then hold + until the"),
                                          K2_PSV("Cable page is back.")};
constexpr int kAskN = static_cast<int>(sizeof kAskLines / sizeof kAskLines[0]);
constexpr int16_t kAskX = 6, kAskPitch = 20;
constexpr int16_t kAskY = kit::kBodyY + kit::kAlertH + kit::kAlertStripeH + 6;
constexpr unsigned kAlertWordAdvPx = 12;   // font_24 (kMid) advance: draw_alert_band sets the word at x26
static_assert(fits_px_p(kAlertWordAdvPx, kAskWord, 208 - 26 - 2), "the alert word is wider than its band");
static_assert(all_fit_p(kAskLines, kSmallAdvPx, 208 - kAskX), "a REBOOT CHARGER line is wider than the body");
static_assert(kAskY + (kAskN - 1) * kAskPitch + 16 <= 208, "the REBOOT CHARGER lines run past the 208 px body (landscape)");
}  // namespace

void ConnectionPage::open_reboot_ask() {
    ctx_.toast.clear();
    reboot_ask_ = true;
    invalidate();
}

// OK on the alert: the cycle as run_action runs it. A self-powered K2 dies inside it; still here = something fed it or it refused.
void ConnectionPage::reboot_go(uint32_t now_ms) {
    reboot_ask_ = false;
    invalidate();
    if (ctx_.ui->emk_reboot_go()) {
        em_read_pending_ = true;
        set_op(K2_R("Listening..."), ctx_.now);
        return;
    }
    if (view_ == View::Actions) exit_actions();   // clears the toast: say it after
    set_op(K2_R("Reboot refused. Read again"), now_ms);   // set_op tones it Caution
}

// The whole body, opaque, once per invalidate(): ground above the band, the band, ground below, the lines.
void ConnectionPage::paint_reboot_ask() {
    const Surface &c = ctx_.content;
    ask_.paint_budgeted(1u, ctx_.budget, static_cast<int>(c.w) * static_cast<int>(c.h), [&] {
        gfx_fill(c, 0, 0, c.w, kit::kBodyY, kBg);
        kit::draw_alert_band(c, kit::kBodyY, false, kAskWord);
        const int16_t below = kit::kBodyY + kit::kAlertH + kit::kAlertStripeH;
        if (below < c.h) gfx_fill(c, 0, below, c.w, static_cast<int16_t>(c.h - below), kBg);
        for (int i = 0; i < kAskN; i++)
            gfx_text(c, kSmall, kAskX, static_cast<int16_t>(kAskY + i * kAskPitch), kAskLines[i], kText, kBg);
    });
}

void ConnectionPage::activate(const conn::Item &it, uint32_t now_ms) {
    if (!it.enabled) return;   // the status bar names the reason while the greyed item is selected
    retry_stop();              // any action takes the chip: the retry restores first
    switch (it.act) {
    case conn::Act::ResetLink: {
        if (ctx_.ui->attach_detached()) {
            set_op(conn::tx::kWakingCharger, now_ms, 2500);
            enter_overview(tab_);
            break;
        }
        const bool confirmed = before(now_ms, reset_armed_until_);
        reset_armed_until_ = 0;
        if (confirmed) wake_.spend(now_ms);   // a manual re-read takes the sleeping episode
        if (confirmed && (ctx_.ui->link().inline_mode() || ctx_.inline_mode)) {
            held::clear_for_reset();
            pd::IqFacts f{};
            f.inline_link = true;
            f.busy = ctx_.ui->ports_busy();
            f.confirmed = true;
            switch (fusb302::interrogate_start(f)) {
            case pd::IqRefusal::None:
                iq_asked_ = true;
                iq_have_ = true;
                iq_session_ = fusb302::session();
#if K2_TWIN
                twin_hw::mark_interrogated();
#endif
                set_op(K2_R("Resetting link..."), now_ms, 2500);
                enter_overview(tab_);
                return;
            case pd::IqRefusal::SelfPowered:
                set_op(K2_R("Power K2 via USB port"), now_ms);
                return;
            case pd::IqRefusal::Running:
            case pd::IqRefusal::Busy:
            case pd::IqRefusal::BadSpoof:
                set_op(K2_R("Busy, retry"), now_ms, 1500);
                return;
            case pd::IqRefusal::NoCc:
            case pd::IqRefusal::NotInline:
            case pd::IqRefusal::OwnContract:
            case pd::IqRefusal::NeedConfirm:
                break;
            }
        }
        switch (ctx_.ui->link_reset(confirmed, now_ms)) {
        case Ui::LinkResetResult::NeedConfirm:
            reset_armed_until_ = now_ms + Ui::kConfirmWindowMs;
            set_op(K2_R("OK again resets the link"), now_ms, Ui::kConfirmWindowMs);
            ctx_.rows.invalidate();
            break;
        case Ui::LinkResetResult::SelfPowered:
            set_op(K2_R("Power K2 via USB port"), now_ms);
            break;
        case Ui::LinkResetResult::HardReset:
            wake_.spend(now_ms);
            set_op(K2_R("Resetting link..."), now_ms, 2500);
            enter_overview(tab_);
            break;
        case Ui::LinkResetResult::Cycled:
            wake_.spend(now_ms);
            if (!ctx_.ui->spoof_unshown()) set_op(K2_R("Rescanning..."), now_ms, 2500);   // else run_action has said why
            enter_overview(tab_);
            break;
        case Ui::LinkResetResult::Busy:
            set_op(K2_R("Busy, retry"), now_ms, 1500);
            break;
        case Ui::LinkResetResult::NoLink:
            set_op(K2_R("No active link"), now_ms, 1500);
            break;
        }
        break;
    }
    case conn::Act::ReadEpr:
        switch (ctx_.ui->ask_epr_offers(now_ms)) {
        case Ui::PresentResult::Started:
        case Ui::PresentResult::Comeback:
            enter_overview(tab_);
            set_op(K2_R("Asking for 5A/EPR offers"), now_ms, 6000);
            break;
        case Ui::PresentResult::Inline: set_op(conn::kWhyLiveSink, now_ms); break;
        case Ui::PresentResult::Busy: {   // an owner is named: the supply or its fuse, a trigger, a run
            const guard::Service &g = guard::hw::service();
            const char *why = g.latched() ? K2_P("Fuse tripped. Reset it") : g.holds() ? K2_P("Supply on. Stop it") : ctx_.ui->busy_reason();
            set_op(why ? why : K2_P("Busy, retry"), now_ms, why ? kToastDefaultMs : 1500);
            break;
        }
        case Ui::PresentResult::Refused:   // a K2 the charger powers on CC1 cannot put the Ra there: the driver was never asked
            set_op(emkra::refuse_footer(fusb302::pin_rd() == 1 ? emkra::Refuse::PinnedRd : fusb302::ra_refusal()), now_ms);
            break;
        }
        break;
    case conn::Act::Refresh:
        wake_.spend(now_ms);
        if (ctx_.ui->attach_detached()) {
            set_op(conn::tx::kWakingCharger, now_ms, 2500);
            break;
        }
        // Inline the K2 only listens (a re-read asks nothing of the charger or the device): say so, instead of a rescan that
        // shows nothing. "Ask device" is what asks.
        if (ctx_.ui->run_action(Action::PdRescan, now_ms)) {
            if (!ctx_.ui->spoof_unshown())   // else run_action has said why
                set_op(ctx_.ui->link().inline_mode() || ctx_.inline_mode ? K2_R("Inline. Listens only") : K2_R("Rescanning..."), now_ms, 2500);
        } else set_op(K2_R("Busy, retry"), now_ms, 1500);   // a negotiation in flight: the refresh waits for it
        break;
    case conn::Act::Details:
    case conn::Act::ProbeLog: break;
    case conn::Act::ShareCaps:
        share_caps(now_ms);
        return;
    case conn::Act::ReadCable:
        read_cable(now_ms);
        break;
    case conn::Act::SaveCable: {
        const emlib::Result r = storage::lib_save_current();
        if (r.err == emlib::Err::Ok && r.dropped != 0) {   // a clone holds eight answers: the rest are said to be left out
            StrBuf<28> s;
            s.fmt<"%s. Answers cut: %u">(r.updated ? K2_P("Updated") : K2_P("Saved"), static_cast<unsigned>(r.dropped));
            set_op(s.c_str(), now_ms);
            ctx_.toast.show(FooterTone::Caution, op_.view(), now_ms, kToastDefaultMs);
            break;
        }
        set_op(r.err == emlib::Err::Ok ? (r.existed ? K2_P("Already saved") : r.updated ? K2_P("Cable updated") : K2_P("Cable saved"))
               : r.err == emlib::Err::Exists ? K2_P("Already saved")
               : r.err == emlib::Err::Full ? (r.updated ? K2_P("Storage full. Not updated")
                                              : storage::volume_full() ? K2_P("Storage full") : K2_P("Library full"))
               : r.err == emlib::Err::Invalid ? K2_P("No cable read") : K2_P("Flash error"), now_ms);
        break;
    }
    case conn::Act::SpoofAs:
        if (!ctx_.ui->push_menu(Menu::Spoof, now_ms)) set_op(K2_R("Test running"), now_ms);
        return;
    case conn::Act::SavedCables:
        if (!ctx_.ui->push_menu(Menu::Emarker, now_ms)) set_op(K2_R("Test running"), now_ms);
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
                set_op(K2_R("OK again resets the link"), now_ms, Ui::kConfirmWindowMs);
                break;
            case pd::IqRefusal::SelfPowered: set_op(K2_R("Powered from VBUS"), now_ms); break;
            case pd::IqRefusal::OwnContract: set_op(K2_R("K2 holds contract"), now_ms); break;
            case pd::IqRefusal::Running:
            case pd::IqRefusal::Busy:
            case pd::IqRefusal::BadSpoof: set_op(K2_R("Busy, retry"), now_ms); break;
            case pd::IqRefusal::NoCc:
            case pd::IqRefusal::NotInline: set_op(K2_R("No device inline"), now_ms); break;
            }
            break;
        }
        const bool started = ctx_.ui->run_action(Action::Identify, now_ms);
        id_asked_ = started;
        if (!started) set_op(ctx_.id_no_device ? K2_R("No sink to ask") : K2_R("Identify refused"), now_ms);
        break;
    }
    case conn::Act::Bench: break;   // on_event opens it (it may leave this page)
#if K2_TWIN
    case conn::Act::TwinSave: twin_save(now_ms); break;
#endif
    }
}

#if K2_TWIN
namespace {
// The longest toasts below fill the 25-cell pill exactly: a longer one would be cut.
static_assert(sizeof("Learned. Contract changed") - 1 <= kFooterCells && sizeof("Charger resets when asked") - 1 <= kFooterCells &&
              sizeof("Saved. Best done inline") - 1 <= kFooterCells);
// The learn copy of docs/ui/UI_SYSTEM.md section 9 for what a save stored, or why it stored nothing.
void say_learned(Toast &t, twin_hw::Learn how, const twin::Result &r, bool contract_changed, uint32_t now_ms, bool drp_alone = false) {
    if (how == twin_hw::Learn::Ok) {
        if (contract_changed) t.show(FooterTone::Caution, K2_PSV("Learned. Contract changed"), now_ms);
        else if (drp_alone && !r.unchanged) t.show(FooterTone::Caution, K2_PSV("Saved. Best done inline"), now_ms);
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
                        : st.why == pd::IqWhy::SourceRestarts ? K2_PSV("Charger restarts if asked")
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
    const std::uint8_t fl = fusb302::floating_cc();   // the scan's Rd probe: a floating line is no Rp
    r.cc1_mv = (fl & 1) ? 0 : guard.cc1();
    r.cc2_mv = (fl & 2) ? 0 : guard.cc2();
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
    f.detached = fusb302::cmd_detached();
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
    // pattern vbus-cut-rp-stays: the charger cut VBUS and kept its Rp; a wake's Rd cycle would restart it and cut its other port too
    if (fusb302::line_trial().cut != 0) return;
    // A re-read (Reset & re-read, a woken attach) presents its own Rd: the port is dark until the caps come, and a wake over it
    // would cycle CC and spend the auto read the reset re-armed (HW 2026-12-15: Baseus 140W kept 6 offers, no EPR list).
    if (fusb302::reread_status().state == pd::RereadState::Running) return;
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
    if (!fusb302::identify_alone_active()) held::poll(now_ms, link.inline_mode());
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
    const pd::SourceCaps &caps = held::shown_caps();
    raw_f.drp_source = raw_f.charger && (fusb302::source_is_drp() || (caps.valid && caps.num_pdos && pd::id_pdo_drp(caps.pdos[0].raw)));
    facts_ = raw_f;
    // The one "PD present" verdict of this attach, cached for build_items / paint_body / the tests.
    verdict_ = link.pd_verdict();
    none_why_ = link.pd_none_why();
}

// The bare-cable unplug check (k2/pd/cable_presence.hpp) on the Link overview (the ring view included: it is on screen) and the
// Cable place. Every guard of the inline do-not-disturb rule first; the driver's own ra_probe refusals are the last gate.
void ConnectionPage::cable_presence(uint32_t now_ms) {
    if (pulse_live_) {   // the pulse steps from the driver's tick (it held the main loop ~410 ms every 3 s): its verdict lands here
        if (fusb302::ra_probe_running()) return;
        pulse_live_ = false;
        presence_seen(cablepres::seen(fusb302::presence_verdict()), false);
        return;
    }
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
    if (act == cablepres::Act::Look) {
        presence_seen(cablepres::seen_cc2(ctx_.analog ? ctx_.analog->cc2_mv : -1), true);
        return;
    }
    pulse_live_ = fusb302::presence_start();
    if (!pulse_live_) presence_seen(cablepres::Seen::Unknown, false);   // refused: says nothing
}

void ConnectionPage::presence_seen(cablepres::Seen s, bool look) {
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
constexpr int16_t kRowPitch = 21, kValX = 52, kKeyX = 4, kUsedX = 1;   // kUsedX: the live mark, left of the badge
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
// The full-read rows (Cable and Device): every key fits the 12 px key column and the fixed texts the value column. Appended
// tags go through put_if_fits / put_tag; the table texts (U3 power, TBT speed) are walked by test_ui_no_truncation.
constexpr bool cable_full_rows_fit() {
    for (std::string_view k : {"Temp", "U3 pwr", "Build", "USB", "Lanes", "SVIDs", "SVIDs 2", "TBT3", "TBT ext", "DP", "DP pins",
                               "Mode", "Mode 2", "Plug 2", "Mfr", "Bat mfr", "Health", "Status"})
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
        bool used = false;   // the offer in use: the live mark beside the row, and under its level's cells when it shares the row
        uint8_t use_at = 0, use_n = 0;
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
    StrBuf<28> &add(const char *key, uint16_t c) {
        R &x = push();
        x.key = key; x.c = c;
        open = &x;
        return x.v;
    }
    [[gnu::noinline]] StrBuf<28> &add(const char *key) { return add(key, kText); }
    [[gnu::noinline]] StrBuf<28> &add(strpack::detail::Ref key, uint16_t c = kText) { return add(key.get(), c); }
    // A row and its text in one call: R.row<kDim, "PDP %uW">(K2_R("Ext"), w). The colour travels as the format's first byte.
    static constexpr uint16_t kInk[] = {kText, kFaint, kDim, kOk, kVolt, kAmp, kEnergy, kFocus, kCaution};
    static consteval char ink(uint16_t c) {
        char i = '0';
        for (const uint16_t k : kInk) { if (k == c) return i; i++; }
        textfmt::bad_format("not a row colour");   // k2-plain: compile-time message
        return 0;
    }
    template <uint16_t C, strpack::detail::Lit F, class... A>
    [[gnu::always_inline]] StrBuf<28> &row(strpack::detail::Ref key, A... a) {
        return rowf(key, strpack::detail::ref<textfmt::led_coded<ink(C), F, A...>()>(), textfmt::arg(a)...);
    }
    [[gnu::noinline]] StrBuf<28> &rowf(strpack::detail::Ref key, strpack::detail::Ref coded, ...) {
        std::va_list ap;
        va_start(ap, coded);
        strpack::Reader r(coded.get());
        StrBuf<28> &v = add(key.get(), kInk[r.next() - '0']);
        v.vputf(r, ap);
        va_end(ap);
        return v;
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

// No member defaults: the three painters that hold one only make room for it, fill_tab_data() writes all of it.
struct TabData {
    const MatchResult *r;
    const pd::SourceCaps *caps;
    std::span<const uint32_t> sink;
    usblink::Link ul;
    bool waiting, k2_sink, k2_sink_ok;
    bool k2_holds;         // the voltage on the line is the K2's own asking (its contract, fast charge or run): no second device
    bool in_use;           // possibly inline: the line is live and a device behind the K2 may be using it
    bool replug;           // the hand-back left the far sink on Type-C current: the Sink slice hints a replug
    fastcharge::Protocol fc;
    int32_t vbus_mv;       // the fast VBUS reading in 100 mV steps (what the Type-C row shows), -1 unknown
    int32_t live_vbus_mv;  // Settings-smoothed display VBUS (ctx_.pm, >= 1000 mV), -1 unknown
    int32_t ibus_ma;       // Settings-smoothed |IBUS| magnitude (ctx_.pm), -1 unknown
    uint32_t live_mw;      // Settings-smoothed display power (ctx_.pm) when VBUS >= 1000 mV
    uint32_t vooc;         // the Sink tab's raw VOOC note (ConnectionPage::vooc_), 0 = no live session
    bool iq_ok;            // fusb302::interrogate_status() belongs to the current session
    // The shown data belongs to a session that ended: the charger detached, the cable was read before the last CC detach, the
    // sink that sent the Request left. The slices show it grey with a LAST pill.
    bool stale_charger, stale_cable, stale_sink;
    bool req_ready;        // contract.ready or within the post-Ready PPS/AVS transition grace window
    bool kept_3a;          // Ui::cable_kept_3a
    const pd::PowerCut *cut;       // the charger's power against its own past
    const ufcs::Answers *ufcs;     // the UFCS session's answers of this charger, null = none
};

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
    if (!pd::real_vid(vid)) { v.fmt<"none">(); return; }   // 0 / FFFF is no identity: never printed
    v.fmt<"%x4:%x4">(vid, pid);
    // The ids always show; the vendor name only when the whole name fits the value column (never a cut name).
    if (vendor && pd::vendor_known(vendor) && v.size() + 1 + std::strlen(vendor) <= static_cast<std::size_t>(kValCells))
        v.fmt<" %s">(vendor);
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
        v.fmt<" %s">(tag);
}
// C-string forms: the length is taken here once, not at every call site.
[[gnu::noinline]] void put_if_fits(StrBuf<28> &v, const char *tag) { put_if_fits(v, strpack::sv_of(tag)); }
[[gnu::noinline]] void put_tag(StrBuf<28> &v, const char *tag) { put_tag(v, strpack::sv_of(tag)); }

// Appends a Manufacturer_Info row: VID:PID and the name beside it when both fit; else the ids, and the name whole on the
// rows below (the device's own string can be longer than one row).
void put_mfr_row(Rows &R, const char *key, const pd::ManufacturerInfo &mfr) {
    const std::string_view name(mfr.name, std::find(std::begin(mfr.name), std::end(mfr.name), '\0'));
    if (name.empty()) {
        if (mfr.vid || mfr.pid) put_id(R.add(key), mfr.vid, mfr.pid, nullptr);
        return;
    }
    StrBuf<28> *v = &R.add(key);
    if (pd::real_vid(mfr.vid)) {
        v->fmt<"%x4:%x4">(mfr.vid, mfr.pid);
        if (v->view().size() + 1 + name.size() <= static_cast<std::size_t>(kValCells)) v->put_char(' ');
        else v = &R.add("");
    }
    for (std::size_t at = 0; at < name.size(); at += kValCells) {
        if (at) v = &R.add("");
        v->put(name.substr(at, kValCells));
    }
}

// "9V 3A", "PPS 8.88V 2.05A", "AVS 20V 5A", "BAT 15V 45W": what the sink asked for, the kind of offer for a range or a
// battery one (its position is the shell's: k2_remote identity / trace). The longest, "PPS 21.12V 3.25A", is 16 cells.
void put_request(StrBuf<28> &v, const MatchResult &r, const pd::SourceCaps &caps) {
    const pd::Pdo *p = r.want_pos > 0 && r.want_pos <= caps.num_pdos ? &caps.pdos[r.want_pos - 1] : nullptr;
    const pd::PdoType ty = p ? p->type : pd::PdoType::Fixed;
    if (ty != pd::PdoType::Fixed) v.put(ty == pd::PdoType::Pps ? "PPS " : ty == pd::PdoType::Avs ? "AVS " : "BAT ");
    if (ty == pd::PdoType::Battery) v.fmt<"%mV %wW">(r.want_mv, r.want_mw);
    else v.fmt<"%mV %mA">(r.want_mv, r.want_ma);
}

// The request as a row: volts and amps (a battery offer: watts) in their unit colours, as on the Link slices.
void request_row(Rows &R, const char *key, const MatchResult &r, const pd::SourceCaps &caps) {
    StrBuf<28> &v = R.add(key, kVolt);
    put_request(v, r, caps);
    const std::string_view t = v.view();
    R.cut_at(static_cast<uint8_t>(t.rfind(' ')), t.back() == 'W' ? kWatt : kAmp);
}

// What the cable allows Thunderbolt 3: a partner that lists it makes this worth a row.
void put_tb_max(Rows &R, std::uint8_t cable, std::uint32_t cable_tbt) {
    StrBuf<28> &v = R.add(K2_R("TB max"));
    if (const unsigned g = usblink::tbt_cable_gbps(cable, cable_tbt)) v.fmt<"%uG">(g);
    else { v.put(cable & 1 ? K2_R("not stated") : K2_R("not read")); R.colour(kDim); }
}

// USB / TBT / DP rows of the live link: the data speed always, then each alternate mode the partner lists (entered
// green, else amber), with what the cable allows under TBT.
void link_rows(Rows &R, const TabData &d) {
    std::array<char, usblink::kUiMaxChars + 1> ub{};
    usblink::format_speed(d.ul, ub);
    R.add(K2_R("USB"), conf_colour(d.ul)).put(ub.data());
    std::array<char, kValCells + 1> ab{};
    const auto colour = [](usblink::AltSeen s) { return s == usblink::AltSeen::Entered ? kOk : kCaution; };
    if (usblink::format_tbt(d.ul, ab)) {
        R.add(K2_R("TBT"), colour(d.ul.tbt_seen)).put(ab.data());
        put_tb_max(R, d.ul.cable, d.ul.cable_tbt);
    }
    if (usblink::format_dp(d.ul, ab)) R.add(K2_R("DP"), colour(d.ul.dp_seen)).put(ab.data());
}

// "Proto Xiaomi PD": the vendor PROTOCOL one side lists by SVID (names only; the row is left out when there is none).
// `vdm` is that side's own answers: the source's (fusb302::vdm) on the Source tab, the sink's (sink_vdm) on the Sink tab.
void proto_row(Rows &R, const pd::VdmInfo &vdm) {
    StrBuf<kValCells + 1> t, r;   // protocol_text keeps whole names within what it is given
    if (!conn::protocol_text(std::span<const uint16_t>(vdm.svids.data(), vdm.num_svids), t)) return;
    conn::rating_text(vdm, r);
    if (!r.view().empty() && t.view().size() + 1 + r.view().size() <= kValCells) t.fmt<" %s">(r.c_str());
    R.row<kEnergy, "%s">(K2_R("Proto"), t.view());
}

// One Line of the offer model as a row: volts in kVolt, the tail (a current, or the watts of an AVS) in its own colour.
void put_line(void *rows, const offers::Line &l) {
    Rows &R = *static_cast<Rows *>(rows);
    R.add(l.key, l.dim ? kFaint : kVolt).put(l.text);
    if (l.cut) R.cut_at(l.cut, l.tail_watts ? kWatt : kAmp);
    R.open->used = l.used;
    R.open->use_at = l.use_at;
    R.open->use_n = l.use_n;
}

// The 0-based position of the offer in use: a device's Request, else the K2's own contract (its trigger's or its PDO 1 hold);
// -1 for none.
int used_offer(const MatchResult &r) {
    if (r.request_seen) return r.want_pos - 1;
    const pd::SinkStatus &sk = fusb302::sink_status();
    return (sk.state == pd::SinkState::Ready || sk.held) && sk.mv > 0 ? int(sk.pos) - 1 : -1;
}

// What holds the charger's power down now: "45W, hot", "cable 3A"; no row while nothing does or no reason is known.
void limit_row(Rows &R, const pd::PowerCut &p) {
    if (p.why() == pd::LimitWhy::None) return;
    StrBuf<28> &v = R.add(K2_R("Limit"), kCaution);
    if (p.why() == pd::LimitWhy::Cable) {   // the amps of the cable the charger sees; an armed identity is not the held one
        const pd::Emarker &em = held::cable_em();
        v.fmt<"cable">();
        if (!emk_spoof::active()) v.fmt<" %uA">(em.valid && em.max_current_a ? unsigned(em.max_current_a) : 3u);
        return;
    }
    if (p.watts()) v.fmt<"%uW, ">(p.watts());
    v.put(conn::limit_word(p.why()));
}

// Only one tab builder runs per paint, but inlined all three their locals add up in paint_body()'s frame,
// which already holds the Rows (stack budget, tools/stack_depth.py).
[[gnu::noinline]] void source_rows(Rows &R, const TabData &d) {
    const MatchResult &r = *d.r;
    const pd::Identity &id = fusb302::vdm().identity;
    if (d.waiting) {
        R.row<kFaint, "Waiting for caps...">(K2_R("PD"));
        return;
    }
    const pd::SourceCaps &caps = *d.caps;
    const bool traffic = fusb302::pd_traffic();
    limit_row(R, *d.cut);
    if (r.caps_seen) {
        // The headline and chips carry the revision and the watts; the rows are the four offer groups, then who made them.
        const offers::Emit emit{&R, put_line};
        const std::span<const uint32_t> epr = held::epr_raw();
        const char *word = conn::sv_word(survey::state().entry(pd::SvField::EprList));
        if (!word[0] && epr.empty()) word = K2_P("not asked");   // answered beside other offers than these (a power cut)
        offers::rows(caps, static_cast<std::size_t>(r.offered()), epr, offers::epr_capable(caps), word, kValCells, emit, used_offer(r));
        if (r.request_seen) request_row(R, "Used", r, caps);
    }
    const pd::VidPid vp = pd::resolve_vid_pid(id, fusb302::ext());
    if (vp.valid()) {
        const pd::VendorName vn = (id.valid && pd::real_vid(id.vid)) ? id.vendor : pd::vendor_find(vp.vid);
        put_id(R.add(K2_R("ID")), vp.vid, vp.pid, vn.c_str());
    } else {   // the row says why it is empty: not asked yet (Refresh reads it), asking, no answer, not supported...
        const char *w = conn::sv_word(survey::state().entry(pd::SvField::Identity));
        R.row<kFaint, "%s">(K2_R("ID"), w[0] ? w : K2_P("n/a"));
    }
    if (r.caps_seen) {
        if (caps.spec_rev != 1 && caps.spec_rev != 2) R.row<kFaint, "no PD">(K2_R("PD"));
    } else if (!traffic && (r.typec_ma || r.typec_rp)) {
        R.row<kFaint, "%s">(K2_R("PD"), d.in_use ? K2_R("none, in use") : K2_R("none"));
        // A Type-C Rp advertisement exists (the source is attached): show it with the measured VBUS
        // and the advertised current, a default-USB Rp included.
        StrBuf<28> &v = R.add(K2_R("Type-C"));
        typec_row_text(d.vbus_mv, r.typec_ma, v);
    } else {
        R.row<kFaint, "%s">(K2_R("PD"), traffic ? K2_R("active, no caps") : d.in_use ? K2_R("none, in use") : K2_R("no caps yet"));
    }
    if (!r.caps_seen && legacy_row_protocol(d.fc)) {   // legacy fast-charge protocols the K2 detected
        StrBuf<6> fcn;
        fc_pill_text(d.fc, fcn);
        if (!fcn.view().empty() && d.fc != fastcharge::Protocol::Pending) R.row<kEnergy, "%s">(K2_R("Legacy"), fcn.view());
    }
    link_rows(R, d);
    proto_row(R, fusb302::vdm());
    // Lab-only Apple readout (armed by `k2_remote apple-read`): the product and fw/hw of this attach.
    // The readout resets on detach, so the rows disappear with it.
    const pd::AppleInfo &ap = fusb302::apple_info();
    if (ap.valid) {
        R.row<kEnergy, "%s">(K2_R("Apple"), ap.product[0] ? ap.product.data() : ap.maker.data());
        StrBuf<28> &fw = R.row<kText, "fw %s">(K2_R("fw/hw"), ap.fw.data());
        if (ap.hw[0]) fw.fmt<" hw %s">(ap.hw.data());
    }
}

void cable_full_rows(Rows &R, const pd::Emarker &em);

[[gnu::noinline]] void cable_rows(Rows &R, const TabData &d) {
    const pd::Emarker &em = held::cable_em();
    if (pd::real_vid(em.vid)) put_id(R.add(K2_R("ID")), em.vid, em.pid, em.vendor_str.c_str());
    else R.row<kFaint, "none">(K2_R("ID"));
    StrBuf<28> &sp = R.add(K2_R("Speed"));
    char sb[24];
    pdtabs::speed_short(sb, em.speed_str ? em.speed_str : "n/a");
    sp.put(sb);
    // The lane and Thunderbolt / USB4 tags follow while they fit; the speed itself is always whole.
    if (em.is_active && em.vdo2_valid && em.usb_lanes == 2) put_if_fits(sp, " x2");
    if (em.vid == 0x8087 || held::cable_thunderbolt()) { if (sp.view().substr(0, 2) != "TB") put_if_fits(sp, " TB"); }
    else if (em.usb4_supported && sp.view().substr(0, 4) != "USB4") put_if_fits(sp, K2_P(" USB4"));
    R.row<kAmp, "%uA">(K2_R("Current"), em.max_current_a);
    StrBuf<28> &volt = R.row<kVolt, "%uV">(K2_R("Voltage"), em.max_voltage_v);
    R.cut_at(static_cast<uint8_t>(volt.view().size()), kWatt);
    volt.fmt<" %uW">(em.max_power_w);
    R.add(K2_R("EPR"), em.epr_capable ? kOk : kDim).put(em.epr_capable ? "yes" : "no");
    if (d.ul.tbt_adv) put_tb_max(R, std::uint8_t(1 | (em.raw_vdos[4] & 7) << 2), d.ul.cable_tbt);
    R.row<kText, "%s%s">(K2_R("Type"),
        em.is_active ? K2_R("Active") : K2_R("Passive"), em.type_c_plug ? K2_R(", Type-C") : K2_R(", captive"));
    if (em.vconn_required) R.row<kText, "required">(K2_R("VCONN"));
    R.row<kText, "%s">(K2_R("Length"), em.latency_str ? em.latency_str : "n/a");
    // How the cable answered the read ("A, PD3, SVDM 1.0"): only when this firmware's scan found it (a clone's or
    // an older reading has none). With VCONN required this is the ninth and last row.
    const emk_variant::Text ans = emk_variant::short_text(held::cable_answered());
    if (!ans.view().empty()) R.row<kDim, "%s">(K2_R("Replied"), ans.view());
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
    if (shown) v.fmt<" +%u">(static_cast<uint32_t>(n - shown));
    else v.fmt<"%u unnamed">(static_cast<uint32_t>(n));
}

// The active cable's VDO 2 rows (temperatures, U3 power, build, USB, lanes); each only when the cable stated it.
void cable_active_rows(Rows &R, const pd::Emarker &em) {
    if (em.max_temp_c || em.shutdown_temp_c)
        R.row<kText, "max %uC off %uC">(K2_R("Temp"), em.max_temp_c, em.shutdown_temp_c);
    R.row<kText, "%s">(K2_R("U3 pwr"), cable_full::u3_power_text(em.u3_power));
    const bool v13 = em.vdo_version >= 3;
    const cable_full::ActiveExtra x = cable_full::decode_active_extra(em.raw_vdos[5], v13);
    if (v13) {
        StrBuf<28> &b = R.row<kText, "%s%s">(K2_R("Build"),
            x.optical ? K2_R("Optical") : K2_R("Copper"), x.retimer ? K2_R(" retimer") : K2_R(" redriver"));
        if (em.optical_isolated) put_if_fits(b, " iso");
    }
    StrBuf<28> &u = R.add(K2_R("USB"));
    if (x.usb2) u.fmt<"USB2">();
    if (x.usb32) put_tag(u, "USB3");
    if (em.usb4_supported) put_tag(u, "USB4");
    StrBuf<28> &l = R.row<kText, "%u%s%s">(K2_R("Lanes"),
        em.usb_lanes, em.usb_lanes == 1 ? K2_R(" lane") : K2_R(" lanes"), em.usb_gen2 ? K2_R(" Gen2+") : K2_R(" Gen1"));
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
        StrBuf<28> &v = R.add(second ? K2_R("SVIDs 2") : K2_R("SVIDs"));
        if (p.nsvid) put_svid_list(v, p.svid.data(), p.nsvid);
        else v.fmt<"none">();
    }
    for (unsigned i = 0; i < p.nsvid && i < cable_full::kMaxSvids; i++) {
        if (!(p.mode_ack >> i & 1u)) continue;
        const std::uint32_t m = p.mode[i];
        if (second || (p.svid[i] != cable_full::kSvidTbt && p.svid[i] != cable_full::kSvidDp)) {
            continue;   // an undecoded mode word is the shell's (k2_remote emarker)
        } else if (p.svid[i] == cable_full::kSvidTbt) {
            const cable_full::Tbt t = cable_full::decode_tbt(m);
            StrBuf<28> &v = R.row<kText, "%s%s">(K2_R("TBT3"), cable_full::tbt_speed_text(t.speed), t.active ? K2_R(" active") : K2_R(" passive"));
            if (t.rounded) put_if_fits(v, " rnd");
            StrBuf<28> e;
            if (t.optical) put_tag(e, K2_P("optical"));
            if (t.retimer) put_tag(e, K2_P("retimer"));
            if (t.uni_training) put_tag(e, "uni");
            if (!e.view().empty()) R.row<kText, "%s">(K2_R("TBT ext"), e.view());
        } else {
            const cable_full::Dp d = cable_full::decode_dp(m);
            StrBuf<28> &v = R.row<kText, "%s">(K2_R("DP"), cable_full::dp_rate_text(d));
            put_tag(v, cable_full::dp_cable_text(d.cable));
            if (d.pins) {
                StrBuf<28> &pn = R.add(K2_R("DP pins"));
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
        put_id(R.add(K2_R("Plug 2")), static_cast<std::uint16_t>(f.id2[0]), static_cast<std::uint16_t>(f.id2[2] >> 16), nullptr);
        cable_plug_rows(R, f.p2, true);
    }
}

void sink_pdo_rows(Rows &R, std::span<const uint32_t> sink) {
    const offers::Emit emit{&R, put_line};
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
        StrBuf<28> &v = R.add(K2_R("BatPDO"), kVolt);
        if (p.min_mv != p.max_mv) v.fmt<"%m-">(p.min_mv);
        v.fmt<"%mV %wW">(p.max_mv, p.max_mw);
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
        StrBuf<28> &v = R.add(K2_R("Pwr"));
        if (!attached) v.fmt<"n/a">();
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
            StrBuf<28> &v = R.add(K2_R("Data"));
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
    R.row<kDim, "%s">(K2_R("VOOC"), (note & 0xFFFFu) == vooc::kNoReply ? K2_R("no reply yet") : K2_R("live"));
}

void put_dwh(StrBuf<28> &v, uint16_t dwh) {
    v.fmt<"%u.%u">(dwh / 10u, dwh % 10u);
}

[[gnu::noinline]] void sink_device_rows(Rows &R, bool iq_ok) {
    const pd::IqStatus &iq = fusb302::interrogate_status();
    const pd::ExtInfo &ext = fusb302::ext();
    const bool id_cur = fusb302::identify_current();
    const pd::ExtInfo &id_ext = fusb302::identify_ext();

    // Manufacturer_Info (MIDB): from inline interrogation, standalone Identify snapshot, or live ext.
    const pd::ManufacturerInfo &mfr = (iq_ok && iq.mfr.valid) ? iq.mfr
                                    : (id_cur && id_ext.mfr.valid) ? id_ext.mfr
                                    : ext.mfr;
    if (mfr.valid && (iq_ok || id_cur || mfr.name[0])) put_mfr_row(R, "Mfr", mfr);

    // PD Revision (RMDO): from inline interrogation or Identify.
    const uint32_t rev = (iq_ok && iq.revision) ? iq.revision : (id_cur ? fusb302::identify_status().revision : 0u);
    if (rev != 0) {
        R.row<kText, "PD %r v%r">(K2_R("Rev"), rev >> 24, rev >> 16);
    }

    // Dual-role: the port toggled before the attach, or as the source it answered Get_Sink_Cap (pd::kIdDrp*).
    const pd::IdStatus &ids = fusb302::identify_status();
    if (id_cur && ids.dual_role) R.row<kText, "Dual-role">(K2_R("Role"));

    // Sink_Capabilities_Extended (SKEDB): from inline interrogation, else from Identify of the device alone.
    const uint8_t *skx = nullptr;
    std::size_t skn = 0;
    if (iq_ok && iq.sink_ext_len) { skx = iq.sink_ext.data(); skn = iq.sink_ext_len; }
    else if (id_cur && ids.sink_ext_len) { skx = ids.sink_ext.data(); skn = ids.sink_ext_len; }

    // SPR/EPR operational/max PDP and sink modes.
    if (skn >= 21) {
        StrBuf<28> &v = R.add(K2_R("PDP"));
        const uint8_t spr_min = skx[18];
        const uint8_t spr_op = skx[19];
        const uint8_t spr_max = skx[20];
        const uint8_t epr_max = skn >= 24 ? skx[23] : 0;
        const uint8_t modes = skx[17];
        if (spr_max) {
            if (spr_op && spr_op != spr_max && !epr_max)
                v.fmt<"SPR %u/%uW">(spr_op, spr_max);
            else
                v.fmt<"SPR %uW">(spr_max);
        }
        if (epr_max) {
            StrBuf<12> e;
            e.fmt<"EPR %uW">(epr_max);
            put_tag(v, e.view());
        }
        if (modes & 0x01) put_tag(v, "PPS");
        if (modes & 0x20) put_tag(v, "AVS");
        if (spr_max && spr_min && spr_min != spr_max && !spr_op && !epr_max) {
            StrBuf<12> m;
            m.fmt<"min %u">(spr_min);
            put_tag(v, m.view());
        }
        if (v.view().empty()) v.fmt<"Present">();
    }

    // SKEDB Sink details: FW/HW versions, power source flags, battery count, and load step.
    if (skn >= 18) {
        StrBuf<28> sv;
        const uint8_t fw = skx[8];
        const uint8_t hw = skx[9];
        const uint8_t load_step = skx[11] & 3u;
        const uint8_t batt_info = skx[16];
        const uint8_t modes = skx[17];
        if (fw || hw) sv.fmt<"FW%u HW%u">(fw, hw);
        if (modes & 0x02) put_tag(sv, "VBUS");
        if (modes & 0x04) put_tag(sv, "AC");
        if (modes & 0x08) put_tag(sv, "Batt");
        unsigned nb = 0;
        for (uint8_t x = batt_info; x; x = uint8_t(x & (x - 1u))) nb++;
        if (nb > 0) {
            StrBuf<8> b;
            b.fmt<"%ubat">(nb);
            put_tag(sv, b.view());
        }
        if (load_step & 1u) put_tag(sv, K2_P("500mA/us"));
        if (!sv.view().empty()) R.row<kText, "%s">(K2_R("Sink"), sv.view());
    }

    // Battery_Status (BSDO) + Battery_Capabilities (BCDB): live SoC % + state, and design / full / health.
    const pd::BatteryCaps &bat = (iq_ok && iq.battery.valid) ? iq.battery
                               : (id_cur && id_ext.battery.valid) ? id_ext.battery
                               : ext.battery;
    const pd::BatteryStatus &bst = (iq_ok && iq.battery_status.valid) ? iq.battery_status
                                 : (id_cur && id_ext.battery_status.valid) ? id_ext.battery_status
                                 : ext.battery_status;
    if (bst.valid && !bst.invalid_ref) {
        if (!bst.present) {
            R.row<kFaint, "not present">(K2_R("Batt"));
        } else {
            const int soc = pd::battery_soc_pct(bat, bst);
            const char *st = bst.charging == 0 ? "chg" : bst.charging == 1 ? K2_P("dischg") : bst.charging == 2 ? "idle" : "";
            StrBuf<28> &v = R.add(K2_R("Batt"), bst.charging == 0 ? kOk : kText);
            if (soc >= 0) {
                v.fmt<"%u%%">(static_cast<uint32_t>(soc));
                if (st[0]) v.fmt<" %s">(st);
                if (bst.capacity_known()) {
                    StrBuf<12> wh;
                    wh.fmt<" %u.%uWh">(bst.present_dwh / 10u, bst.present_dwh % 10u);
                    put_if_fits(v, wh.view());
                }
            } else if (bst.capacity_known()) {
                put_dwh(v, bst.present_dwh);
                v.fmt<"Wh">();
                if (st[0]) v.fmt<" %s">(st);
            } else {
                v.put(st[0] ? st : K2_P("Present"));
            }
        }
    }
    if (bat.design_known() || bat.last_full_known()) {
        const int hlth = (bat.design_known() && bat.last_full_known()) ? pd::battery_health_pct(bat) : -1;
        const uint16_t hc = hlth >= 80 ? kOk : hlth >= 0 ? kCaution : kText;
        StrBuf<28> &v = R.add(K2_R("Health"), hc);
        if (bat.design_known() && bat.last_full_known()) {
            put_dwh(v, bat.last_full_dwh);
            v.put_char('/');
            put_dwh(v, bat.design_dwh);
            v.fmt<"Wh">();
            if (hlth >= 0) {
                StrBuf<8> hs;
                hs.fmt<" %u%%">(static_cast<uint32_t>(hlth));
                put_if_fits(v, hs.view());
            }
        } else if (bat.design_known()) {
            put_dwh(v, bat.design_dwh);
            v.fmt<"Wh design">();
        } else {
            put_dwh(v, bat.last_full_dwh);
            v.fmt<"Wh full">();
        }
    }

    // Battery Manufacturer_Info (MIDB target 1).
    const pd::ManufacturerInfo &batt_mfr = (iq_ok && iq.batt_mfr.valid) ? iq.batt_mfr
                                         : (id_cur && id_ext.batt_mfr.valid) ? id_ext.batt_mfr
                                         : ext.batt_mfr;
    if (batt_mfr.valid && (batt_mfr.name[0] || batt_mfr.vid || batt_mfr.pid)) put_mfr_row(R, K2_P("Bat mfr"), batt_mfr);

    // Status (SDB): internal temperature, thermal state, faults, and present power input.
    const pd::Status &st = (iq_ok && iq.status.valid) ? iq.status
                         : (id_cur && id_ext.status.valid) ? id_ext.status
                         : ext.status;
    if (st.valid && (st.internal_temp_c || st.temp_status || st.present_input || st.event_flags)) {
        const bool otp_ts = st.temp_status == 3;
        const uint16_t col = (otp_ts || (st.event_flags & 0x0E) != 0) ? kError : st.temp_status == 2 ? kCaution : kText;
        StrBuf<28> sv;
        if (st.internal_temp_c == 1) sv.fmt<"<2C">();
        else if (st.internal_temp_c >= 2) sv.fmt<"%uC">(st.internal_temp_c);
        if (st.temp_status == 2) put_tag(sv, "Warn");
        else if (otp_ts) put_tag(sv, "OTP");
        else if (st.internal_temp_c == 0 && st.temp_status == 1) put_tag(sv, "Norm");
        if (st.event_flags & 0x02) put_tag(sv, "OCP");
        if ((st.event_flags & 0x04) && !otp_ts) put_tag(sv, "OTP");
        if (st.event_flags & 0x08) put_tag(sv, "OVP");
        if (st.present_input & 0x02) put_tag(sv, (st.present_input & 0x04) ? "AC" : "Ext");
        if (st.present_input & 0x08) put_tag(sv, "Batt");
        if (st.present_input & 0x10) put_tag(sv, "Int");
        if (!sv.view().empty()) R.add(K2_R("Status"), col).put(sv.view());
    }

    // SVIDs (from inline interrogation, sniffed sink_vdm, or Identify snapshot).
    const std::uint16_t *svids = nullptr;
    unsigned n_svids = 0;
    const std::span<const std::uint16_t> id_sv = id_cur ? fusb302::identify_svids() : std::span<const std::uint16_t>{};
    if (iq_ok && iq.num_svids > 0) { svids = iq.svids.data(); n_svids = iq.num_svids; }
    else if (fusb302::sink_vdm().num_svids > 0) { svids = fusb302::sink_vdm().svids.data(); n_svids = fusb302::sink_vdm().num_svids; }
    else if (!id_sv.empty()) { svids = id_sv.data(); n_svids = static_cast<unsigned>(id_sv.size()); }
    else if (id_cur && fusb302::vdm().num_svids > 0) { svids = fusb302::vdm().svids.data(); n_svids = fusb302::vdm().num_svids; }
    if (n_svids > 0) {
        put_svid_list(R.add(K2_R("SVIDs"), kDim), svids, n_svids);
    }

    // EPR_Sink_Capabilities count (from inline interrogation).
    if (iq_ok && iq.num_epr_pdos > 0) {
        StrBuf<28> &v = R.row<kText, "%u%s">(K2_R("EPR"), iq.num_epr_pdos, iq.num_epr_pdos == 1 ? K2_R(" PDO") : K2_R(" PDOs"));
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
        R.row<kFaint, "K2">(K2_R("ID"));
        R.row<kOk, "%s">(K2_R("Sink"), d.k2_sink_ok ? K2_R("K2 (sink mode OK)") : K2_R("K2 (sink mode PLUS)"));
        link_rows(R, d);
        return;
    }
    // The ID row: sniffed when neither Identify nor inline interrogation collected it.
    if (id.valid) {
        StrBuf<28> &v = R.add(K2_R("ID"));
        conn::id_value(v, kValCells, id_cur || (iq_ok && iq.id.valid), id.vid, id.pid, id.vendor.c_str());
    } else R.row<kText, "n/a">(K2_R("ID"));   // until the sink answers a Discover Identity (the charger's own, sniffed)
    if (id_cur && (d.k2_sink || !r.request_seen)) {
        if (!d.sink.empty()) sink_pdo_rows(R, d.sink);
        sink_device_rows(R, iq_ok);
        return;
    }
    if (r.request_seen) {
        request_row(R, K2_P("Request"), r, *d.caps);
        pd::Contract ct = fusb302::contract();
        if (d.req_ready) ct.ready = true;
        StrBuf<28> &st = R.row<kDim, "%s">(K2_R("State"), request_state_name(ct));
        StrBuf<32> fl;
        const std::size_t room = st.view().size() + 2 < static_cast<std::size_t>(kValCells) ? kValCells - st.view().size() - 2 : 0;
        // RDO bit 22 (kRdoFEpr) advertises sink EPR capability even on SPR requests; only show "EPR" on an EPR contract.
        const bool epr_contract = d.caps->valid ? d.caps->epr : ct.epr;
        const uint8_t flags = epr_contract ? ct.flags : static_cast<uint8_t>(ct.flags & ~pd::kRdoFEpr);
        rdo_flags_text(flags, room, fl);
        if (!fl.view().empty()) st.fmt<", %s">(fl.c_str());
    } else {
        R.row<kFaint, "none seen">(K2_R("Request"));
    }
    strip_rows(R, r, d.ul);
    link_rows(R, d);
    proto_row(R, fusb302::sink_vdm());
    vooc_row(R, d.vooc);   // a live session next to a PD contract: the phone holds both (before Caps, which drops first)
    if (!d.sink.empty()) sink_pdo_rows(R, d.sink);
    else R.row<kFaint, "not seen">(K2_R("Caps"));
    sink_device_rows(R, iq_ok);
}

// One survey field as a row of the Details page: what was read, else the word for why it was not (conn::sv_word).
void word_row(Rows &R, strpack::detail::Ref key, pd::SvField f) {
    const char *w = conn::sv_word(survey::state().entry(f));
    R.row<kFaint, "%s">(key, w[0] ? w : K2_P("n/a"));
}

// The Source tab's second page: what the Refresh survey reads beyond the main rows. An answer that is in is shown whatever
// the survey says (a sniffed one counts); a field without one says its status. Values are built to fit the 19 cells: the
// external name is copied up to them, lists keep whole entries.
[[gnu::noinline]] void details_rows(Rows &R) {
    const pd::SourceCaps &caps = held::shown_caps();
    if (!caps.valid) word_row(R, K2_R("Caps"), pd::SvField::Caps);   // the offer itself is the Source tab's rows

    const pd::ManufacturerInfo &mi = fusb302::ext().mfr;
    if (mi.valid && (mi.name[0] || mi.vid || mi.pid)) put_mfr_row(R, "Mfr", mi);
    else word_row(R, K2_R("Mfr"), pd::SvField::MfrInfo);

    // The headline shows the rating; a row only when the source has a separate EPR one or a real VID.
    const pd::SourceCapsExt &ce = fusb302::ext().caps_ext;
    if (ce.valid) {
        if (ce.epr_pdp_w) R.row<kText, "PDP %uW EPR %uW">(K2_R("Ext"), ce.pdp_w, ce.epr_pdp_w);
        if (pd::real_vid(ce.vid)) put_id(R.add(ce.epr_pdp_w ? K2_R("Ext ID") : K2_R("Ext")), ce.vid, ce.pid, pd::vendor_find(ce.vid).c_str());
    } else word_row(R, K2_R("Ext"), pd::SvField::CapsExt);

    const pd::VdmInfo &vdm = fusb302::vdm();
    if (vdm.num_svids > 0) put_svid_list(R.add(K2_R("SVIDs")), vdm.svids.data(), vdm.num_svids);
    else word_row(R, K2_R("SVIDs"), pd::SvField::Svids);

    if (vdm.num_modes > 0) {
        R.row<kText, "%s %u%s">(K2_R("Modes"),
            pd::svid_name(vdm.modes_svid).c_str(), vdm.num_modes, vdm.num_modes == 1 ? K2_R(" mode") : K2_R(" modes"));
    } else word_row(R, K2_R("Modes"), pd::SvField::Modes);
}

// The answers beyond the survey, one row each and none for a question without an answer; a byte that means "not reported" is left out.
[[gnu::noinline]] void answer_rows(Rows &R) {
    const pd::SourceReadout &q = fusb302::source_readout();
    const pd::SourceInfo si = pd::parse_source_info(q.answer(pd::kAskSourceInfo));
    if (si.present_w) {
        StrBuf<28> &v = R.row<kText, "%uW">(K2_R("Power"), si.present_w);
        if (si.max_w) v.fmt<" of %uW">(si.max_w);
    }
    if (si.guaranteed_half_w) R.row<kText, "%mW guaranteed">(K2_R("Min"), si.guaranteed_half_w * 500u);

    // Read from the charger's own answers: ext() also takes what an inline device answers.
    if (pd::Status s; pd::parse_status(q.answer(pd::kAskStatus), s) && (s.internal_temp_c || s.temp_status)) {
        StrBuf<28> &v = R.add(K2_R("Temp"), s.temp_status >= 2 ? kCaution : kText);
        if (s.internal_temp_c == 1) v.fmt<"below 2C">();
        else if (s.internal_temp_c) v.fmt<"%uC">(s.internal_temp_c);
        static constexpr const char *kWord[4] = {"", K2_P("normal"), K2_P("warning"), K2_P("too hot")};
        if (s.temp_status) put_tag(v, kWord[s.temp_status]);
    }
    if (pd::BatteryStatus b; pd::parse_battery_status(q.answer(pd::kAskBatteryStatus), b) && b.present && !b.invalid_ref) {
        pd::BatteryCaps cap;
        pd::parse_battery_caps(q.answer(pd::kAskBatteryCap), cap);
        StrBuf<28> t;
        if (const int soc = pd::battery_soc_pct(cap, b); soc >= 0) t.fmt<"%u%%">(uint32_t(soc));
        else if (b.capacity_known()) t.fmt<"%mWh">(b.present_dwh * 100u);
        static constexpr const char *kWord[4] = {K2_P("charging"), K2_P("discharging"), K2_P("idle"), ""};
        if (b.charging < 3) put_tag(t, kWord[b.charging]);
        if (!t.empty()) R.add(K2_R("Battery")).put(t.view());
    }
    const std::span<const uint8_t> cc = q.answer(pd::kAskCountryCodes);   // count, reserved, two letters each
    StrBuf<28> *v = nullptr;
    for (std::size_t i = 2; i + 1 < cc.size() && i < 2u + 2u * cc[0]; i += 2) {
        if (!v || v->size() + 3 > kValCells) v = &R.add(v ? K2_P("") : K2_P("Country"));
        if (!v->empty()) v->put_char(' ');
        for (std::size_t k = i; k < i + 2; k++) v->put_char(cc[k] > ' ' && cc[k] < 0x7F ? char(cc[k]) : '?');
    }
}

// The UFCS session's answers, under the same rule. ufcs_word: bytes `at` and `at` + 1 of an answer, 0 (not given) without one.
[[gnu::noinline]] unsigned ufcs_word(const ufcs::Answers *q, int ask, unsigned at) {
    const std::span<const uint8_t> p = q->payload(ask);
    return p.size() == ufcs::kAskDefs[unsigned(ask)].len ? unsigned(ufcs::be16(p, at)) : 0u;
}
[[gnu::noinline]] void ufcs_rows(Rows &R, const ufcs::Answers *q) {
    if (!q) return;
    if (const unsigned mv = ufcs_word(q, ufcs::kAskSource, 4) * ufcs::kUnitMv)
        R.row<kText, "%mV %mA">(K2_R("UFCS"), mv, ufcs_word(q, ufcs::kAskSource, 6) * ufcs::kUnitMa);
    if (const unsigned t = ufcs_word(q, ufcs::kAskSource, 2)) {   // internal, port: C + 50, 0 = not given
        StrBuf<28> &v = R.add(K2_R("UF temp"));
        for (unsigned i = 0; i < 2; i++) {
            const int raw = i ? t & 0xFF : t >> 8;
            if (!raw) continue;
            if (i) v.put(v.empty() ? K2_R("port ") : K2_R(", port "));
            const int c = raw + ufcs::kNoTemp;
            if (c < 0) v.put_char('-');
            v.fmt<"%uC">(unsigned(c < 0 ? -c : c));
        }
    }
    const unsigned vid = ufcs_word(q, ufcs::kAskDevice, 0), id = ufcs_word(q, ufcs::kAskDevice, 2);
    if (vid | id) R.row<kText, "%x4:%x4">(K2_R("UF ID"), vid, id);
    const unsigned hw = ufcs_word(q, ufcs::kAskDevice, 4), sw = ufcs_word(q, ufcs::kAskDevice, 6);
    if (hw | sw) {
        StrBuf<28> &v = R.add(K2_R("UF ver"));
        if (hw) v.fmt<"hw %x4">(hw);
        if (sw) v.fmt<"%ssw %x4">(hw ? " " : "", sw);
    }
    if (ufcs::CableInfo c; ufcs::decode_cable_info(q->payload(ufcs::kAskCable), c) && (c.mv || c.ma || c.mohm)) {
        StrBuf<28> &v = R.add(K2_R("UF cbl"));
        if (c.mv) v.fmt<"%lV ">(c.mv);
        if (c.ma) v.fmt<"%lA ">(c.ma);
        StrBuf<12> r;
        if (c.mohm) r.fmt<"%umOhm">(c.mohm);
        v.truncate(uint16_t(v.size() - !v.empty()));
        put_tag(v, r.view());
    }
    if (q->len[ufcs::kAskError] == 4) {
        const unsigned hi = ufcs_word(q, ufcs::kAskError, 0), lo = ufcs_word(q, ufcs::kAskError, 2);
        if (hi | lo) R.row<kCaution, "%x4%x4">(K2_R("UF err"), hi, lo);
        else R.row<kText, "none">(K2_R("UF err"));
    }
}

// How each question ended, one row per question that was asked.
[[gnu::noinline]] void asked_rows(Rows &R, const ufcs::Answers *u) {
    enum : uint8_t { kAnswered, kNoAnswer, kUnsupported, kRefused, kAsking, kCut };
    const auto row = [&](const char *key, unsigned how) {
        static constexpr const char *kWord[6] = {K2_P("answered"), K2_P("no answer"), K2_P("not supported"), K2_P("refused"), K2_P("asking..."), K2_P("cut")};
        static constexpr uint16_t kInk[6] = {kOk, kCaution, kFaint, kFaint, kFocus, kFaint};
        R.add(key, kInk[how]).put(kWord[how]);
    };
    static constexpr const char *kPd[pd::kAskCount] = {K2_P("Power"), K2_P("Status"), K2_P("Bat cap"), K2_P("Battery"), K2_P("Country"), K2_P("Ctry")};
    const pd::SourceReadout &q = fusb302::source_readout();
    static_assert(int(pd::Asked::NoAnswer) == kNoAnswer && int(pd::Asked::NotSupported) == kUnsupported && int(pd::Asked::Rejected) == kRefused);
    for (unsigned i = 0; i < pd::kAskCount; i++)
        if (q.len[i] || q.ask[i] != pd::Asked::No) row(kPd[i], q.len[i] ? unsigned(kAnswered) : unsigned(q.ask[i]));
    if (!u) return;
    static constexpr const char *kUf[ufcs::kAsks] = {K2_P("UF src"), K2_P("UF dev"), K2_P("UF cbl"), K2_P("UF err"), K2_P("UF wdog"), K2_P("UF auth")};
    for (unsigned i = 0; i < ufcs::kAsks; i++) {
        const ufcs::Answer a = u->state[i];
        if (a == ufcs::Answer::NotAsked) continue;
        row(kUf[i], a == ufcs::Answer::Pending ? kAsking : a == ufcs::Answer::Cut ? kCut : a == ufcs::Answer::Silent ? kNoAnswer
                  : a != ufcs::Answer::Refused ? kAnswered : u->reason[i] == ufcs::kRefuseUnsupported ? kUnsupported : kRefused);
    }
}

// k2-plain-begin: constexpr fit checks over plain samples
constexpr bool charger_log_rows_fit() {
    for (std::string_view k : {"Read", "Caps", "ID", "SVIDs", "Modes", "Ext", "Mfr", "EPR", "Cable", "Resets"})
        if (k.size() * 6 + 4 > static_cast<std::size_t>(kValX - kKeyX)) return false;
    return std::string_view("8 ok, 8 unsup, 8 no").size() <= static_cast<std::size_t>(kValCells) &&
           std::string_view("8 ok, 8 no answer").size() <= static_cast<std::size_t>(kValCells) &&
           std::string_view("PDP 140W EPR 240W").size() <= static_cast<std::size_t>(kValCells) &&
           std::string_view("255 tx, 255 rx").size() <= static_cast<std::size_t>(kValCells);
}
static_assert(charger_log_rows_fit(), "Charger Log keys and summary lines fit their columns");
// k2-plain-end

// Link -> Charger -> Log: survey summary plus per-command replies and failures so the status bar stays quiet.
[[gnu::noinline]] void charger_log_rows(Rows &R, const TabData &d) {
    const pd::Survey &sv = survey::state();
    if (sv.running()) {
        R.row<kFocus, "Reading %u/%u">(K2_R("Read"), sv.resolved(), sv.planned());
    } else if (sv.ran()) {
        const unsigned g = sv.got(), r = sv.refused(), s = sv.silent();
        const uint16_t col = s ? kCaution : r ? kText : kOk;
        StrBuf<28> &v = R.add(K2_R("Read"), col);
        if (!r && !s) {
            v.fmt<"%u replied">(g);
        } else {
            v.fmt<"%u ok, ">(g);
            if (r && s) v.fmt<"%u unsup, %u no">(r, s);
            else if (r) v.fmt<"%u unsup">(r);
            else v.fmt<"%u no answer">(s);
        }
    } else {
        R.row<kFaint, "not asked">(K2_R("Read"));
    }

    auto fallback = [&](const char *key, const pd::SvEntry &e) {
        const char *w = conn::sv_word(e);
        const uint16_t col = e.state == pd::SvState::NoAnswer ? kCaution : e.state == pd::SvState::Pending ? kFocus : kFaint;
        R.add(key, col).put(w[0] ? w : K2_P("not asked"));
    };

    {
        const pd::SvEntry e = sv.entry(pd::SvField::Caps);
        if (e.state == pd::SvState::Got) {
            if (d.caps && d.caps->valid && d.caps->num_pdos > 0) {
                StrBuf<28> &v = R.row<kOk, "%u%s">(K2_R("Caps"), d.caps->num_pdos, d.caps->num_pdos == 1 ? K2_R(" PDO") : K2_R(" PDOs"));
                if (d.r && d.r->src_max_mw) v.fmt<", %wW">(d.r->src_max_mw);
            } else {
                R.row<kOk, "replied">(K2_R("Caps"));
            }
        } else {
            fallback(K2_P("Caps"), e);
        }
    }

    const pd::VdmInfo &vdm = fusb302::vdm();
    {
        const pd::SvEntry e = sv.entry(pd::SvField::Identity);
        if (e.state == pd::SvState::Got) {
            const pd::VidPid vp = pd::resolve_vid_pid(vdm.identity, fusb302::ext());
            if (vp.valid()) {
                const pd::VendorName vn = (vdm.identity.valid && pd::real_vid(vdm.identity.vid))
                                          ? vdm.identity.vendor : pd::vendor_find(vp.vid);
                put_id(R.add(K2_R("ID"), kOk), vp.vid, vp.pid, vn.c_str());
            } else {
                R.row<kOk, "replied">(K2_R("ID"));
            }
        } else {
            fallback("ID", e);
        }
    }

    {
        const pd::SvEntry e = sv.entry(pd::SvField::Svids);
        if (e.state == pd::SvState::Got) {
            if (vdm.num_svids > 0)
                R.row<kOk, "%u%s">(K2_R("SVIDs"), vdm.num_svids, vdm.num_svids == 1 ? K2_R(" SVID") : K2_R(" SVIDs"));
            else
                R.row<kOk, "replied">(K2_R("SVIDs"));
        } else {
            fallback(K2_P("SVIDs"), e);
        }
    }

    {
        const pd::SvEntry e = sv.entry(pd::SvField::Modes);
        if (e.state == pd::SvState::Got) {
            if (vdm.num_modes > 0)
                R.row<kOk, "%u%s">(K2_R("Modes"), vdm.num_modes, vdm.num_modes == 1 ? K2_R(" mode") : K2_R(" modes"));
            else
                R.row<kOk, "replied">(K2_R("Modes"));
        } else {
            fallback(K2_P("Modes"), e);
        }
    }

    {
        const pd::SvEntry e = sv.entry(pd::SvField::CapsExt);
        if (e.state == pd::SvState::Got) {
            const pd::SourceCapsExt &ce = fusb302::ext().caps_ext;
            if (ce.valid && ce.epr_pdp_w) {
                R.row<kOk, "PDP %uW EPR %uW">(K2_R("Ext"), ce.pdp_w, ce.epr_pdp_w);
            } else if (ce.valid && ce.pdp_w) {
                R.row<kOk, "PDP %uW">(K2_R("Ext"), ce.pdp_w);
            } else if (ce.valid && pd::real_vid(ce.vid)) {
                put_id(R.add(K2_R("Ext"), kOk), ce.vid, ce.pid, nullptr);
            } else {
                R.row<kOk, "replied">(K2_R("Ext"));
            }
        } else {
            fallback("Ext", e);
        }
    }

    {
        const pd::SvEntry e = sv.entry(pd::SvField::MfrInfo);
        if (e.state == pd::SvState::Got) {
            const pd::ManufacturerInfo &mi = fusb302::ext().mfr;
            if (mi.valid && mi.name[0]) {
                StrBuf<28> &v = R.add(K2_R("Mfr"), kOk);
                for (std::size_t i = 0; i < sizeof mi.name && mi.name[i] && v.view().size() < static_cast<std::size_t>(kValCells); i++)
                    v.put_char(mi.name[i]);
            } else if (mi.valid && (mi.vid || mi.pid)) {
                put_id(R.add(K2_R("Mfr"), kOk), mi.vid, mi.pid, nullptr);
            } else {
                R.row<kOk, "replied">(K2_R("Mfr"));
            }
        } else {
            fallback("Mfr", e);
        }
    }

    {
        const pd::SvEntry e = sv.entry(pd::SvField::EprList);
        if (e.state == pd::SvState::Got) {
            const std::span<const uint32_t> epr = held::epr_raw();
            if (epr.size() > 7)
                R.row<kOk, "%u EPR PDOs">(K2_R("EPR"), uint32_t(epr.size() - 7));
            else
                R.row<kOk, "replied">(K2_R("EPR"));
        } else {
            fallback("EPR", e);
        }
    }

    {
        const pd::SvEntry e = sv.entry(pd::SvField::Cable);
        const pd::Emarker &em = held::cable_em();
        if (e.state == pd::SvState::Got || (e.state == pd::SvState::NotAsked && em.valid)) {
            if (em.valid && em.max_voltage_v && em.max_current_a)
                R.row<kOk, "%uV %uA">(K2_R("Cable"), em.max_voltage_v, em.max_current_a);
            else
                R.row<kOk, "replied">(K2_R("Cable"));
        } else {
            fallback(K2_P("Cable"), e);
        }
    }

    asked_rows(R, d.ufcs);
    const pd::SinkStatus &sk = fusb302::sink_status();
    if (sk.hard_resets > 0 || sk.source_hard_resets > 0)
        R.row<kCaution, "%u tx, %u rx">(K2_R("Resets"), sk.hard_resets, sk.source_hard_resets);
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
        h = mix_u32(h, uint32_t(row.used) | uint32_t(row.use_at) << 8 | uint32_t(row.use_n) << 16);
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
        if (row.used) {
            kit::live_mark(c, kUsedX, static_cast<int16_t>(y + 2), kit::kLiveW, kRowPitch - 4, dim);
            if (row.use_n)
                kit::live_mark(c, static_cast<int16_t>(kValX + row.use_at * kSmall.adv), static_cast<int16_t>(y + kRowPitch - 2),
                               static_cast<int16_t>(row.use_n * kSmall.adv), kit::kLiveW, dim);
        }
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

// A place page's identity: the kit's (kit::Ident, kit::paint_ident), shared with the Battery place.
using kit::Ident;

// "2B01:0001 Anker": the ids, the vendor only when it fits the line whole.
void put_line_id(StrBufBase &l, uint16_t vid, uint16_t pid, const char *vendor) {
    if (!pd::real_vid(vid)) { l.fmt<"none">(); return; }
    l.fmt<"%x4:%x4">(vid, pid);
    if (vendor && vendor[0] && l.view().size() + 1 + std::string_view(vendor).size() <= kit::kIdLineCells) l.fmt<" %s">(
        vendor);
}

// The identity of a place with something on it (the empty and no-PD states are the page's own): Charger = the source's
// power, its PD revision and offer kinds, the contract in use and its ID; Cable = the rating, its power and EPR, the chip's
// ID; Device = what it asks, the request's state and offer, and what that is of the offer.
void put_va(StrBufBase &s, uint32_t mv, uint32_t ma) {
    s.fmt<"%mV %mA">(mv, ma);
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
        sc.fmt<"%u%%">(static_cast<uint32_t>(soc));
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

// The one headline-watts rule of the Charger slice and the Charger page header, live or LAST: the top mode (offers::top_mode_mw),
// never the PDP. Held at 3 A for the cable or behind a live non-EPR cable (no EPR spoof), the SPR list only (the EPR list is
// out of reach, HW 2026-12-03 / 2026-12-06); else the list with the EPR list merged in.
uint32_t charger_hero_mw(const TabData &d, std::span<const pd::Pdo> p, bool limited) {
    const pd::SourceCaps &caps = *d.caps;
    const pd::Emarker &em = held::cable_em();
    const bool non_epr_cable = !d.stale_cable && em.valid && !em.epr_capable && !emk_spoof::active();
    uint32_t mw = (limited || non_epr_cable) ? offers::top_mode_mw({caps.pdos.data(), std::min<std::size_t>(caps.num_pdos, caps.pdos.size())}) : 0u;
    if (mw == 0) mw = offers::top_mode_mw(p);
    return mw ? mw : d.r->src_max_mw;
}

[[gnu::noinline]] void place_ident(Ident &id, conn::Tab tab, const TabData &d) {
    const MatchResult &r = *d.r;
    switch (tab) {
    case conn::Tab::Source: {
        if (d.waiting) { id.head.fmt<"Waiting">(); id.dim = true; id.line.fmt<"for the charger's offers">(); return; }
        if (!r.caps_seen) {
            const bool typec = r.typec_ma || r.typec_rp;
            id.head.put(typec ? K2_P("Type-C") : text::conn::kOffersNone);
            id.dim = true;
            if (typec) id.line.fmt<"no PD offers on the line">();
            return;
        }
        const pd::SourceCaps &caps = *d.caps;
        {   // the slice's rules: one hero and one version label on both views
            std::array<pd::Pdo, pd::kMaxPdos> all{};
            const std::span<const pd::Pdo> p = link_offers(caps, r.offered(), all);
            // Held at 3 A the EPR list is out of reach, kept after asking or not.
            const bool lim = !d.in_use && !d.stale_charger && list_cable(caps, *d.cut) == rdintent::LinkCable::Held;
            char hw[12];
            readout::short_watts(hw, charger_hero_mw(d, p, lim));
            if (const unsigned w = d.cut->watts()) id.head.fmt<"%uW, up to %uW">(w, d.cut->max_w());
            else id.head.put(hw);
            const pd_version::Text vtxt = charger_pd_label(caps, p, fusb302::ext().revision);
            if (vtxt.len) id.add(vtxt.view(), Ident::Plain);
        }
        const offers::Summary sm = offers::summarize(caps, static_cast<std::size_t>(r.offered()), held::epr_raw());
        if (sm.epr) id.add("EPR", Ident::Offer);   // the charger's kinds: filled in the kind colours
        add_pps_avs(id, sm.pps, sm.avs);
        // Not a chip: the heading has no room for it beside "PD3.2 PPS 20V 3.25A".
        if (pd::parse_source_info(fusb302::source_readout().answer(pd::kAskSourceInfo)).dps) id.side.fmt<"DPS">();
        if (r.request_seen) {
            StrBuf<13> t;   // "21.12V 3.25A"
            put_va(t, r.want_mv, r.want_ma);
            id.add(t.view(), Ident::Plain);
        }
        const std::size_t n_offers = offers::count(caps, static_cast<std::size_t>(r.offered()), held::epr_raw());
        id.line.fmt<"%u%s">(uint32_t(n_offers), n_offers == 1 ? K2_R(" offer, ID ") : K2_R(" offers, ID "));
        const pd::Identity &vid = fusb302::vdm().identity;
        const pd::VidPid vp = pd::resolve_vid_pid(vid, fusb302::ext());   // the ID row's rule: the capabilities name a maker too
        if (vp.valid()) {
            const pd::VendorName vn = (vid.valid && pd::real_vid(vid.vid)) ? vid.vendor : pd::vendor_find(vp.vid);
            put_line_id(id.line, vp.vid, vp.pid, vn.c_str());
        } else if (vid.valid) id.line.fmt<"none">();   // answered with VID 0
        else {
            // Mid-line: the field word reads lower case ("ID not asked"), not as a sentence start.
            const char *w = conn::sv_word(survey::state().entry(pd::SvField::Identity));
            StrBuf<20> word;   // unpack first: w may be a packed literal
            word.put(w[0] ? w : K2_P("n/a"));
            const std::string_view wv = word.view();
            if (!wv.empty()) id.line.fmt<"%c%s">(
                static_cast<char>(wv[0] >= 'A' && wv[0] <= 'Z' ? wv[0] + 32 : wv[0]), wv.substr(1));
        }
        return;
    }
    case conn::Tab::Cable: {
        const pd::Emarker &em = held::cable_em();
        if (!em.valid) { id.head.put(text::conn::kCableNone); id.dim = true; id.line.put(text::conn::kCableNoneL); return; }
        id.head.fmt<"%uA %uV">(em.max_current_a, em.max_voltage_v);
        id.dim = d.stale_cable;   // the Overview slice's LAST: a past session's read, grey with one LAST pill
        if (!pd::real_vid(em.vid)) id.line.fmt<"ID ">();
        put_line_id(id.line, em.vid, em.pid, em.vendor_str.c_str());
        const std::string_view kind = em.is_active ? std::string_view(", active") : std::string_view(", passive");   // k2-plain: size() measured
        if (id.line.size() + kind.size() <= kit::kIdLineCells) id.line.put(kind);
        if (d.stale_cable) { id.add("LAST", Ident::Last); return; }
        StrBuf<12> w;
        w.fmt<"%uW">(em.max_power_w);
        id.add(w.view(), Ident::Plain);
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
            else id.head.fmt<"Device read">();
            id.dim = false;

            const uint32_t irev = fusb302::identify_status().revision;
            if (irev != 0) {
                StrBuf<12> rv;
                rv.fmt<"PD %r">(irev >> 24);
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
            const std::string_view tag = d.k2_sink ? std::string_view(", self-powered") : std::string_view(", standalone");   // k2-plain: measured before it is appended
            if (pid.valid) {
                put_line_id(id.line, pid.vid, pid.pid, has_vendor ? nullptr : pid.vendor.c_str());
                // A name that did not fit the head sits on the line; it wins over the tag (whole or not at all).
                if (id.line.size() + tag.size() <= kit::kIdLineCells) id.line.put(tag);
                else if (has_vendor || pid.vendor.empty()) { id.line.set<"%s">(fallback); }
            } else {
                id.line.put(fallback);
            }
            return;
        }
        if (d.k2_sink) { id.head.fmt<"K2">(); id.line.fmt<"The K2 draws the power itself">(); return; }
        if (!r.request_seen) { id.head.fmt<"No request">(); id.dim = true; id.line.fmt<"Not asked yet">(); return; }
        put_va(id.head, r.want_mv, r.want_ma);
        pd::Contract ct = fusb302::contract();
        if (d.req_ready) ct.ready = true;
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
        // Of the offer in use; once for a fixed level asked whole. A Request whose offer is not known: of the charger's best.
        const pd::Pdo use = offers::pdo_at(*d.caps, static_cast<std::size_t>(r.offered()), held::epr_raw(), static_cast<std::size_t>(r.want_pos - 1));
        const uint32_t of = offers::pdo_mw(use);
        id.line.fmt<"Asks %wW">(r.want_mw);
        if (!of) id.line.fmt<" of %wW offered">(r.src_max_mw);
        else if (use.type != pd::PdoType::Fixed || round::mw_to_w(of) != round::mw_to_w(r.want_mw)) id.line.fmt<" of %wW">(of);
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

// The place's heading, as the Link Overview names its section.
const char *place_name(conn::Tab tab) {
    return tab == conn::Tab::Source ? text::conn::kSliceTagCharger : tab == conn::Tab::Cable ? text::conn::kSliceTagCable
                                                                                              : text::conn::kSliceTagSink;
}

[[gnu::noinline]] bool paint_ident_dim(const Surface &c, conn::Tab tab, const char *head, const char *line, uint32_t &sig, PaintBudget *bg) {
    Ident id;
    id.name = place_name(tab);
    id.head.put(head);
    id.dim = true;
    id.line.put(line);
    return kit::paint_ident(c, id, false, sig, bg);
}

// The place shows a past session's data: its head, chips and rows go grey, one LAST pill (the cable has its own, below).
bool place_stale(conn::Tab tab, const TabData &d) {
    return tab == conn::Tab::Source ? d.stale_charger : tab == conn::Tab::Sink && d.stale_sink;
}

[[gnu::noinline]] bool paint_place_ident(const Surface &c, conn::Tab tab, const TabData &d, uint32_t &sig, PaintBudget *bg) {
    Ident id;
    id.name = place_name(tab);
    place_ident(id, tab, d);
    if (place_stale(tab, d)) id.make_stale();
    return kit::paint_ident(c, id, false, sig, bg);
}

struct BodyBuildCtx {
    conn::Tab tab;
    const TabData *d;
    bool log = false;
};
void build_body_rows(Rows &R, const void *p) {
    const auto &ctx = *static_cast<const BodyBuildCtx *>(p);
    if (ctx.log && ctx.tab == conn::Tab::Source) {
        charger_log_rows(R, *ctx.d);
        return;
    }
    switch (ctx.tab) {
    case conn::Tab::Source: source_rows(R, *ctx.d); if (!ctx.d->waiting) { details_rows(R); answer_rows(R); ufcs_rows(R, ctx.d->ufcs); } break;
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
    const ufcs::Answers *ufcs;
};
void build_no_pd_rows(Rows &R, const void *p) {
    const auto &ctx = *static_cast<const NoPdBuildCtx *>(p);
    {
        StrBuf<28> &v = R.add(K2_R("Type-C"));
        typec_row_text(ctx.vbus_mv, ctx.rp_ma, v);   // the debounced VBUS (Row D), like the list body
        if (v.view().empty()) v.fmt<"n/a">();
    }
    if (ctx.tab == conn::Tab::Sink) {
        R.row<kAmp, "%mA">(K2_R("Draw"), uint32_t(power::abs_sat(ctx.current_ma)));
        vooc_row(R, ctx.vooc);
    } else if (legacy_row_protocol(ctx.fc) && ctx.fc != fastcharge::Protocol::Pending) {
        StrBuf<6> fcn;
        fc_pill_text(ctx.fc, fcn);
        if (!fcn.view().empty()) R.row<kEnergy, "%s">(K2_R("Legacy"), fcn.view());
    }
    if (ctx.tab == conn::Tab::Source) ufcs_rows(R, ctx.ufcs);
}

void noop_build_rows(Rows &, const void *) {}

// ---- The Overview: Charger, Cable, Sink as text rows (kit::Section, UI_SYSTEM 5.17), the contract pinned under them ----------
// Unfocused, a section shows one row; the focused one takes the rows the others leave (kLinkFillRows), "+N more" only when its
// rows still overflow. The contract is an outlined info box pinned at the bottom (kPinH, always its one row, never focused).
using kit::SecOut;
using kit::SecRow;
using kit::Section;

constexpr int16_t kPinH = kit::pinned_h(1);
constexpr int16_t kPinY = kFooterY - kPinH;
constexpr int kLinkFillRows = (kPinY - kit::kBodyY - 3 * kit::section_h(1)) / kit::kSecRowH + 1;
static_assert(kit::kSecBadgeX + kIconSize + 4 + 8 * 6 + 6 + 2 * 8 * 6 + 2 <= kit::kSecRight,
              "the box heading holds the icon, CONTRACT and two 8-cell chips (Neg 100W, Act 240W)");
static_assert(kLinkFillRows >= 8, "the focused section shows 8 rows above the pinned contract");
static_assert(kit::kBodyY + 2 * kit::section_h(1) + kit::section_h(kLinkFillRows) <= kPinY, "the filled list ends above the contract box");

struct LinkSec {
    const TabData *d;
    const conn::Facts *f;
    pd::PdVerdict verdict;
    pd::PdNoneWhy none_why;
    int slots;   // the rows this section may show
};

void text_row(SecOut &o, std::string_view t, SecRow::Tone ink) {
    SecRow row;
    row.v.put(t);
    row.ink = ink;
    o.row(row);
}

void offer_row(SecOut &o, const offers::StackItem &it, std::span<const pd::Pdo> p) {
    static constexpr const char *kKey[4] = {"PD", "PPS", "AVS", "EPR"};
    SecRow row;
    row.badge = static_cast<SecRow::Badge>(int(it.kind) + 1);
    row.key = kKey[int(it.kind)];
    uint8_t cut = 0;
    offers::stack_text(it, p, row.v, cut, row.w);
    row.live = it.live;
    o.row(row);
}

// The offer rows in `slots` (best first, the live one always shown, "+N more" last when they overflow). One slot: the top row,
// or the live one when `pin`, and no "+N more" (the heading counts the offers).
void offer_rows(SecOut &o, const offers::StackModel &m, std::span<const pd::Pdo> p, int slots, bool pin) {
    if (slots <= 0 || m.n == 0) return;
    if (slots == 1) {
        int k = 0;
        for (int i = 0; pin && i < m.n; i++)
            if (m.item[i].live) k = i;
        offer_row(o, m.item[k], p);
        return;
    }
    const offers::StackWindow w = offers::stack_window(m, slots);
    for (int i = 0; i < w.n; i++) offer_row(o, m.item[w.idx[i]], p);
    if (w.more) {
        SecRow row;
        row.v.fmt<"+%u more">(w.more);
        row.ink = SecRow::Dim;
        o.row(row);
    }
}

offers::StackKind request_kind(pd::PdoType t, uint32_t mv) {
    return t == pd::PdoType::Pps ? offers::StackKind::Pps
         : t == pd::PdoType::Avs ? offers::StackKind::Avs
         : mv > 20000            ? offers::StackKind::Epr
                                 : offers::StackKind::Pd;
}

// An external name as a heading chip: fitted to its 12 cells (fit_data counts a cut, never fails it).
void add_name(Section &s, std::string_view name) {
    char fb[kFitBuf];
    s.add(fit_data(kLabelFont, name, 12 * kLabelAdv, fb), Ident::Plain);
}

// A section with no data: its state word, then up to two dim lines (the second may be a caution reason). One slot shows the
// second line when it is the one to keep (a caution reason, the replug hint), else the word.
struct StateRows {
    StrBuf<24> head;
    StrBuf<40> line, line2;
    bool line2_warn = false, line2_key = false, head_units = false;
};
void state_rows(SecOut &o, const Section &s, const StateRows &t, int slots) {
    if (slots <= 1 && (t.line2_warn || t.line2_key) && !t.line2.view().empty()) {
        text_row(o, t.line2.view(), t.line2_warn ? SecRow::Warn : SecRow::Dim);
        return;
    }
    text_row(o, t.head.view(), t.head_units ? SecRow::Units : s.dim ? SecRow::Dim : SecRow::Ink);
    if (o.count() < slots && !t.line.view().empty()) text_row(o, t.line.view(), SecRow::Dim);
    if (o.count() < slots && !t.line2.view().empty()) text_row(o, t.line2.view(), t.line2_warn ? SecRow::Warn : SecRow::Dim);
}

// The Charger section's chips, out of charger_rows' frame: that one is under every row it paints.
[[gnu::noinline]] void charger_chips(Section &s, const TabData &d, const conn::Facts &f, std::span<const pd::Pdo> p) {
    const MatchResult &r = *d.r;
    const pd::SourceCaps &caps = *d.caps;
    // First, so the chip cap never drops it: the user's PD limit hides offers (a chip that explains a short list).
#if K2_PDLIMIT
    if (const pd::LimStatus &ls = fusb302::limit_status(); ls.state != pd::LimState::Off) {
        StrBuf<12> lim;
        put_lim_chip(lim, ls.cfg);
        s.add(lim.view(), Ident::Warn);
    }
#endif
    // The charger holds its offers at 3 A for the cable (the K2's own contract: inline the offers are the sink's business). Asked
    // with a 5 A identity and still at 3 A on this attach: the cable was not the limit.
    if (!f.inline_sink && !d.stale_charger && !d.kept_3a && list_cable(caps, *d.cut) == rdintent::LinkCable::Held)
        s.add(K2_P("CABLE 3A"), Ident::Warn);
    uint32_t max_ma = 0;
    for (const pd::Pdo &x : p) max_ma = std::max<uint32_t>(max_ma, x.max_ma);
    const bool sniffed_3a = held::offer_source() == pd::OfferSource::Sniffed && f.inline_sink && max_ma > 0 && max_ma <= 3000u &&
                            !cut_by_charger(*d.cut);
    if (sniffed_3a) s.add("3A?", Ident::Warn);
    const std::size_t n_offers = offers::count(caps, static_cast<std::size_t>(r.offered()), held::epr_raw());
    StrBuf<12> cnt;
    cnt.fmt<"%u%s">(static_cast<uint32_t>(n_offers), n_offers == 1 ? K2_R(" offer") : K2_R(" offers"));
    s.add(cnt.view(), Ident::Plain);
    if (!sniffed_3a) {
        const pd_version::Text vtxt = charger_pd_label(caps, p, fusb302::ext().revision);
        if (vtxt.len) s.add(vtxt.view(), Ident::Plain);
    }
    // Thunderbolt, last so it is the first chip a full heading drops; inline the partner heard is the sink, not this source.
    if (!f.inline_sink && !d.stale_charger && (d.ul.tbt_adv || d.ul.tbt != usblink::Tbt::None))
        s.add(d.ul.tbt_seen >= usblink::AltSeen::Read ? "TB3" : K2_P("TB listed"), Ident::Plain);
}

[[gnu::noinline]] bool charger_rows(Section &s, SecOut &o, const TabData &d, const conn::Facts &f, int slots) {
    if (!d.r->caps_seen) return false;
    std::array<pd::Pdo, pd::kMaxPdos> all{};
    const std::span<const pd::Pdo> p = link_offers(*d.caps, d.r->offered(), all);
    charger_chips(s, d, f, p);
    // the live contract's PDO; a contract outside the listed offers gets a row of its own
    const pd::Contract &ct = fusb302::contract();
    const int live = ct.valid && ct.pos > 0 && ct.pos <= int(p.size()) ? ct.pos - 1 : -1;
    offers::StackModel m = offers::build_stack(p, live);
    if (live < 0 && ct.valid && ct.mv > 0) {
        const uint32_t ma = ct.op_ma ? ct.op_ma : ct.max_ma;
        offers::stack_add(m, {request_kind(pd::PdoType::Fixed, ct.mv), true, 0, uint16_t(ma), ct.mv, round::mv_ma_to_mw(ct.mv, ma)});
    }
    offer_rows(o, m, p, slots, false);
    return true;
}

// "Active, re-timer": an active cable's element when its VDO 2 says it (VDO 1.3), else "Active".
void put_cable_kind(StrBufBase &v, const pd::Emarker &em) {
    if (!em.is_active) { v.fmt<"Passive">(); return; }
    v.fmt<"Active">();
    if (!em.vdo2_valid || em.vdo_version < 3) return;
    const cable_full::ActiveExtra x = cable_full::decode_active_extra(em.raw_vdos[5], true);
    v.put(x.optical ? K2_R(", optical") : x.retimer ? K2_R(", re-timer") : K2_R(", re-driver"));
}

[[gnu::noinline]] bool cable_rows(Section &s, SecOut &o, const TabData &d, const conn::Facts &f, int slots) {
    const MatchResult &r = *d.r;
    const pd::Emarker &em = held::cable_em();
    const bool plain = !em.valid && f.cable_fact == cablefact::Fact::NoChip;
    const bool direct = !em.valid && !plain && f.cable_fact != cablefact::Fact::ChipSilent &&
                        f.cable_fact != cablefact::Fact::VconnOcp && f.cable_fact != cablefact::Fact::ChipHot &&
                        f.topo == raguard::Topology::DirectReceptacle;
    if (!em.valid && !plain && !direct) return false;
    if (direct) {
        text_row(o, K2_P("Direct plug"), SecRow::Dim);
        return true;
    }
    const uint32_t v = em.valid ? em.max_voltage_v : 20u, a = em.valid ? em.max_current_a : 3u;
    const uint32_t cable_w = em.valid ? (em.max_power_w ? uint32_t(em.max_power_w) : v * a) : 60u;
    const bool limits = d.ul.cable_limited || (r.caps_seen && cable_power_limits(r, cable_w, v, a));
    s.warn = limits;
    if (limits) s.add(K2_P("LIMIT"), Ident::Warn);
    if (!em.valid) s.add(K2_P("no e-mark"), Ident::Plain);
    else if (!em.vendor_str.empty()) add_name(s, em.vendor_str.c_str());
    else if (pd::real_vid(em.vid)) {
        StrBuf<10> id;
        id.fmt<"%x4:%x4">(em.vid, em.pid);
        s.add(id.view(), Ident::Plain);
    }
    {   // the rating: EPR, 5 A amber, else grey
        SecRow row;
        row.badge = em.valid && em.epr_capable ? SecRow::Epr : a >= 5 ? SecRow::Amber : SecRow::Grey;
        row.key = em.valid && em.epr_capable ? "EPR" : a >= 5 ? "5A" : "3A";
        row.v.fmt<"%uV %uA">(v, a);
        if (cable_w > 0) row.w.fmt<"%uW">(cable_w);
        o.row(row);
    }
    char sb[24] = {};
    if (em.valid && em.speed_str && em.speed_str[0]) pdtabs::speed_short(sb, em.speed_str);
    if (o.count() < slots && (!em.valid || (sb[0] && sb[0] != '?'))) {
        SecRow row;
        row.badge = SecRow::Grey;
        row.key = "USB";
        row.v.put(em.valid ? std::string_view(sb) : std::string_view(K2_P("unknown")));
        row.ink = em.valid ? SecRow::Ink : SecRow::Dim;
        o.row(row);
    }
    if (o.count() < slots && em.valid) {
        SecRow row;
        row.badge = em.is_active ? SecRow::Act : SecRow::Grey;
        row.key = em.is_active ? "ACT" : "PAS";
        put_cable_kind(row.v, em);
        row.ink = SecRow::Ink;
        o.row(row);
    }
    return true;
}

// The device's name: its Discover Identity vendor, else its VID:PID.
void add_device_name(Section &s, const pd::Identity &id) {
    if (!id.valid) return;
    if (!id.vendor.empty()) { add_name(s, id.vendor.c_str()); return; }
    if (!pd::real_vid(id.vid)) return;
    StrBuf<10> v;
    v.fmt<"%x4:%x4">(id.vid, id.pid);
    s.add(v.view(), Ident::Plain);
}

void add_pd_rev(Section &s, uint32_t irev) {
    if (irev == 0) return;
    StrBuf<10> rv;
    rv.fmt<"PD%r">(irev >> 24);
    s.add(rv.view(), Ident::Plain);
}

[[gnu::noinline]] bool sink_rows(Section &s, SecOut &o, const TabData &d, int slots) {
    const MatchResult &r = *d.r;
    const bool request = r.request_seen && !d.k2_sink;
    if (!request && (!fusb302::identify_current() || d.sink.empty())) return false;
    pd::Pdo p[pd::kMaxPdos];
    const std::size_t np = std::min(d.sink.size(), std::size(p));
    for (std::size_t i = 0; i < np; i++) p[i] = pd::decode_pdo(d.sink[i]);
    const std::span<const pd::Pdo> ps(p, np);
    const pd::Contract &ct = fusb302::contract();
    if (request && ct.rejected && !d.stale_sink) s.add(request_state_name(ct), Ident::Warn);
    if (fusb302::identify_current() && fusb302::identify_status().dual_role) s.add(K2_P("Dual-role"), Ident::Plain);
    if (!request) {   // Identify read the device: its PDOs, none requested
        add_pd_rev(s, fusb302::identify_status().revision);
        add_device_name(s, fusb302::identify_identity());
        offer_rows(o, offers::build_stack(ps, -1), ps, slots, false);
        return true;
    }
    const pd::Identity &sid = fusb302::sink_vdm().identity;
    add_device_name(s, sid.valid ? sid : d.iq_ok ? fusb302::interrogate_status().id : pd::Identity{});
    const uint32_t mv = r.want_mv ? r.want_mv : (d.vbus_mv >= 1000 ? static_cast<uint32_t>(d.vbus_mv) : 0u);
    const uint32_t ma = r.want_ma;
    const uint32_t mw = r.want_mw ? r.want_mw : mv * ma / 1000u;
    // the requested PDO among the sink's own: the fixed level, or the range that holds the requested volts
    const pd::SourceCaps &caps = *d.caps;
    const pd::PdoType kind = ct.pos > 0 && ct.pos <= pd::kMaxPdos ? caps.pdos[ct.pos - 1].type : pd::PdoType::Fixed;
    int live = -1;
    for (std::size_t i = 0; i < np && live < 0; i++) {
        const pd::Pdo &x = p[i];
        const bool range = kind == pd::PdoType::Pps || kind == pd::PdoType::Avs;
        if (x.type == (range ? kind : pd::PdoType::Fixed) && (range ? x.min_mv <= mv && mv <= x.max_mv : x.max_mv == mv)) live = int(i);
    }
    offers::StackModel m = offers::build_stack(ps, live);
    if (live < 0 && (mv > 0 || ma > 0)) offers::stack_add(m, {request_kind(kind, mv), true, 0, uint16_t(ma), uint16_t(mv), mw});
    offer_rows(o, m, ps, slots, true);
    return true;
}

// ---- the state sections (no offers, no read cable, no request) ----
[[gnu::noinline]] void charger_state(Section &s, StateRows &t, const TabData &d, const conn::Facts &f, pd::PdVerdict verdict,
                                     pd::PdNoneWhy none_why) {
    const MatchResult &r = *d.r;
#if K2_PDLIMIT
    if (const pd::LimStatus &ls = fusb302::limit_status(); ls.state != pd::LimState::Off) {
        StrBuf<12> lim;
        put_lim_chip(lim, ls.cfg);
        s.add(lim.view(), Ident::Warn);
    }
#endif
    const bool live_inline = f.inline_sink || d.in_use || (d.vbus_mv > pd::kVSafe5MaxMv && !d.k2_sink && !d.k2_holds);
    if (live_inline) {   // the reading is the contract section's
        s.dim = d.live_vbus_mv < 1000;
        t.head.put((verdict == pd::PdVerdict::None && d.live_vbus_mv <= pd::kVSafe5MaxMv) ? K2_R("No PD seen") : K2_R("PD missed"));
        return;
    }
    if (const uint8_t cut = fusb302::line_trial().cut; cut != 0) {   // pattern vbus-cut-rp-stays: VBUS cut, Rp kept; our Rd stays on the line
        s.dim = false;
        t.head.put(text::conn::kCutHead);
        s.add("WARN", Ident::Warn);
        t.line.put(text::conn::kCutL);
        t.line2.fmt<"%s%u">(text::conn::kCutL2, cut);
        return;
    }
    s.dim = true;
    const uint32_t rp_ma = r.typec_ma ? r.typec_ma : fusb302::typec_ma();
    auto put_legacy_fc = [&] {
        if (legacy_row_protocol(d.fc) && d.fc != fastcharge::Protocol::Pending) {
            StrBuf<6> fcn;
            fc_pill_text(d.fc, fcn);
            if (!fcn.view().empty()) t.line2.fmt<"Legacy %s">(fcn.c_str());
            return true;
        }
        return false;
    };
    // a live Type-C source: its V A and watts on the head row
    auto put_rp_live = [&](const char *chip) {
        s.dim = false;
        s.add(chip, Ident::Neutral);
        put_va(t.head, static_cast<uint32_t>(d.vbus_mv), rp_ma);
        char w[12];
        readout::short_watts(w, static_cast<uint32_t>(d.vbus_mv) * rp_ma / 1000u);
        t.head.fmt<" %s">(w);
        t.head_units = true;
    };
    if (f.detached) {   // `pd detach`: the K2's own doing, before any guess from the lines
        t.head.fmt<"Detached by USB">();
        t.line.put(text::conn::kCableResetL);
    } else if (verdict == pd::PdVerdict::None && none_why == pd::PdNoneWhy::SourceNeverOffered) {
        if (d.vbus_mv >= 1000 && rp_ma > 0) {
            put_rp_live(K2_P("NO PD"));
            if (!put_legacy_fc()) t.line.put(text::conn::kNoPdNeverL);
            return;
        }
        t.head.fmt<"No PD">();
        t.line.put(text::conn::kNoPdNeverL);
        StrBuf<28> tc;
        typec_row_text(d.vbus_mv, rp_ma, tc);
        if (!tc.view().empty()) t.line2.fmt<"Type-C %s">(tc.c_str());
        else put_legacy_fc();
    } else if (r.typec_ma || r.typec_rp) {
        if (d.vbus_mv >= 1000 && rp_ma > 0) {
            put_rp_live(K2_P("TYPE-C"));
            t.line.fmt<"No PD offers on the line">();
            return;
        }
        t.head.fmt<"Type-C">();
        t.line.fmt<"No PD offers on the line">();
        StrBuf<28> tc;
        typec_row_text(d.vbus_mv, r.typec_ma, tc);
        if (!tc.view().empty()) t.line2.put(tc.view());
    } else if (f.cross == raguard::CrossKind::Crossed) {
        t.head.fmt<"CC crossed">();
        s.add("WARN", Ident::Warn);
    } else if (f.cross == raguard::CrossKind::Hint) {
        t.head.fmt<"Flip cable?">();
        s.add("WARN", Ident::Warn);
        t.line.put(text::conn::kFlipL);
    } else if (conn::source_asleep(f)) {
        s.dim = false;
        t.head.fmt<"Ready">();
        s.add(K2_P("ASLEEP"), Ident::Ok);
    } else if (f.wait == raguard::WaitKind::ChargerWaiting) {
        s.dim = false;
        t.head.fmt<"Ready">();
        s.add("WAIT", Ident::Ok);
    } else if (f.wait == raguard::WaitKind::DualRolePort) {
        t.head.fmt<"Dual-role">();
        t.line.put(text::conn::kDualRoleL);
    } else {
        t.head.fmt<"No charger">();
    }
}

[[gnu::noinline]] void cable_state(Section &s, StateRows &t, const TabData &d, const conn::Facts &f) {
    s.warn = d.ul.cable_limited;   // read cables, plain ones and a direct plug have rows (cable_rows)
    s.dim = true;
    if (f.cable_fact == cablefact::Fact::ChipSilent) {
        t.head.fmt<"Silent chip">();
        s.add("CHIP", Ident::Warn);
    } else if (f.cable_fact == cablefact::Fact::VconnOcp || f.cable_fact == cablefact::Fact::ChipHot) {
        t.head.fmt<"Not read">();   // the PD chip cut VCONN: the reason in caution ink
        t.line2_warn = true;
        t.line2.put(f.cable_fact == cablefact::Fact::VconnOcp ? text::conn::kVconnOcpL : text::conn::kChipHotL);
    } else {
        t.head.fmt<"Not read">();
        if (!f.inline_sink && f.vbus_mv >= 0 && f.vbus_mv < raguard::kVbusAttachedMv) {
            s.add(K2_P("VCONN OK"), Ident::Plain);
            t.line.fmt<"No VBUS">();
        } else if (f.inline_sink) {
            t.line.fmt<"Inline link">();
        }
    }
}

[[gnu::noinline]] void sink_state(Section &s, StateRows &t, const TabData &d, const conn::Facts &f, pd::PdVerdict verdict,
                                  pd::PdNoneWhy none_why) {
    if (fusb302::identify_current()) {   // read, no PDOs
        const pd::Identity &pid = fusb302::identify_identity();
        add_pd_rev(s, fusb302::identify_status().revision);
        t.head.fmt<"Device read">();
        if (pid.valid && pd::real_vid(pid.vid)) {
            t.line.fmt<"%x4:%x4">(pid.vid, pid.pid);
            if (!pid.vendor.empty()) {
                StrBuf<36> seg;
                seg.fmt<" %s">(pid.vendor.c_str());
                kit::id_line_put(t.line, seg.view());
            }
        }
        return;
    }
    if (d.k2_sink) {
        t.head.fmt<"K2">();
        s.add("SELF", Ident::Outline);
        if (d.live_vbus_mv >= 1000 && d.ibus_ma >= 0) {
            t.head.put_char(' ');
            put_va(t.head, static_cast<uint32_t>(d.live_vbus_mv), static_cast<uint32_t>(d.ibus_ma));
            t.head_units = true;
        }
        return;
    }
    const bool live_inline = f.inline_sink || d.in_use || (d.vbus_mv > pd::kVSafe5MaxMv && !d.k2_sink && !d.k2_holds);
    if (live_inline) {   // the reading is the contract section's
        t.head.put((verdict == pd::PdVerdict::None && d.live_vbus_mv >= 1000 && d.live_vbus_mv <= pd::kVSafe5MaxMv)
                       ? K2_R("No PD")
                       : d.live_vbus_mv >= 1000 && d.ibus_ma >= 0 ? K2_R("Live draw") : K2_R("In use"));
        if (d.live_vbus_mv < 1000 && verdict == pd::PdVerdict::None) t.line.put(conn::no_pd_line(conn::Tab::Sink, none_why));
        if (d.replug) t.line2.put(text::conn::kReplugFastL);   // a hint, never an alert: no TX, no band
        t.line2_key = d.replug;
        return;
    }
    s.dim = true;
    if (f.wait == raguard::WaitKind::DualRolePort || f.drp_source) {
        t.head.fmt<"Dual-role">();
        t.line.put(text::conn::kDualRoleSinkHint);
    } else {
        t.head.fmt<"No sink">();
    }
}

// Out of line: the texts would sit in the frame under every offer row.
[[gnu::noinline]] void sec_state(Section &s, SecOut &o, const LinkSec &x, conn::Tab tab) {
    StateRows t;
    if (tab == conn::Tab::Source) charger_state(s, t, *x.d, *x.f, x.verdict, x.none_why);
    else if (tab == conn::Tab::Cable) cable_state(s, t, *x.d, *x.f);
    else sink_state(s, t, *x.d, *x.f, x.verdict, x.none_why);
    state_rows(o, s, t, x.slots);
}
void sec_charger(Section &s, SecOut &o, const void *p) {
    const LinkSec &x = *static_cast<const LinkSec *>(p);
    s.name = text::conn::kSliceTagCharger;
    if (!charger_rows(s, o, *x.d, *x.f, x.slots)) sec_state(s, o, x, conn::Tab::Source);
}
void sec_cable(Section &s, SecOut &o, const void *p) {
    const LinkSec &x = *static_cast<const LinkSec *>(p);
    s.name = text::conn::kSliceTagCable;
    if (!cable_rows(s, o, *x.d, *x.f, x.slots)) sec_state(s, o, x, conn::Tab::Cable);
}
void sec_sink(Section &s, SecOut &o, const void *p) {
    const LinkSec &x = *static_cast<const LinkSec *>(p);
    s.name = text::conn::kSliceTagSink;
    if (!sink_rows(s, o, *x.d, x.slots)) sec_state(s, o, x, conn::Tab::Sink);
}

// The contract: a fixed level with the agreed current (as Home, Numbers and Trends), or the range in use and its current, and what the line carries now; the heading reads
// the negotiated and the actual watts. No contract: the reading alone, else "none".
[[gnu::noinline]] void sec_contract(Section &s, SecOut &o, const void *p) {
    const TabData &d = *static_cast<const LinkSec *>(p)->d;
    const MatchResult &r = *d.r;
    const pd::Contract &ct = fusb302::contract();
    const pd::SinkStatus &sk = fusb302::sink_status();
    s.name = K2_P("CONTRACT");
    s.pin = true;
    s.icon = int8_t(Icon::Report);
    const bool reading = d.live_vbus_mv >= 1000 && d.ibus_ma >= 0;
    // The K2's own contract when it is the sink (no device's request seen; QA 2026-12-15: a held 5V 3A read "no PD").
    const bool own = !r.request_seen && used_offer(r) >= 0;
    const bool have = r.request_seen || own || (ct.valid && ct.mv > 0);
    SecRow row;
    uint32_t neg_mw = 0;   // 0: no contract, no alarm
    if (have) {
        const uint32_t mv = r.want_mv ? r.want_mv : own ? sk.mv : ct.mv;
        const uint32_t ma = r.want_ma ? r.want_ma : own ? sk.ma : ct.op_ma ? ct.op_ma : ct.max_ma;
        const uint8_t pos = own ? sk.pos : ct.pos;
        uint32_t mw = r.want_mw ? r.want_mw : round::mv_ma_to_mw(mv, ma);
        neg_mw = mw;   // the alarm keeps the rating, as Home's
        const pd::SourceCaps &caps = *d.caps;
        const std::size_t np = std::min<std::size_t>(caps.num_pdos, caps.pdos.size());
        const std::span<const pd::Pdo> cp(caps.pdos.data(), np);
        offers::StackItem it{request_kind(pd::PdoType::Fixed, mv), true, 0, uint16_t(ma), uint16_t(mv), mw};
        if (pos > 0 && std::size_t(pos) <= np) {
            const pd::Pdo &x = cp[std::size_t(pos - 1)];
            it = {offers::stack_kind(x), true, uint16_t(1u << (pos - 1)), x.max_ma, x.max_mv, offers::pdo_mw(x)};
            if (x.type == pd::PdoType::Fixed) {
                const uint32_t used = own ? sk.ma : ct.op_ma ? ct.op_ma : ma;
                it.ma = uint16_t(x.max_ma && used > x.max_ma ? x.max_ma : used);
                it.mw = mw = round::mv_ma_to_mw(x.max_mv, it.ma);
            }
        }
        static constexpr const char *kKey[4] = {"PD", "PPS", "AVS", "EPR"};
        row.badge = static_cast<SecRow::Badge>(int(it.kind) + 1);
        row.key = kKey[int(it.kind)];
        StrBuf<6> unused;
        uint8_t cut = 0;
        offers::stack_text(it, it.mask ? cp : std::span<const pd::Pdo>{}, row.v, cut, unused);
        char w[12];
        readout::short_watts(w, mw);
        StrBuf<12> neg;
        neg.fmt<"Neg %s">(w);
        s.add(neg.view(), Ident::Plain);
    } else if (reading) {
        row.v.fmt<"no PD">();
    } else {
        row.v.fmt<"none">();
        row.ink = SecRow::Dim;
    }
    if (reading) {   // two decimals, as the rail: "20.04V 1.83A", so the longest range and reading share the row (28 cells)
        row.v.put(" \xE2\x86\x92 ")
            .fmt<"%2V %2A">(
            int32_t(round::snap_u32(static_cast<uint32_t>(d.live_vbus_mv), 10u)),
            int32_t(round::snap_u32(static_cast<uint32_t>(d.ibus_ma), 10u)));
        char w[12];
        readout::short_watts(w, d.live_mw);
        StrBuf<12> act;
        act.fmt<"Act %s">(w);
        s.add(act.view(), home::alarm_of(d.live_mw, neg_mw) == home::Alarm::Over ? Ident::Warn : Ident::Plain);   // Home's over-contract rule
    }
    o.row(row);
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
    d.ul = ul_;                                  // debounced in update (Row D): a flapping link repaints nothing
    d.waiting = link.attached() && link.waiting();
    d.k2_sink = k2_is_sink(link, ctx_.inline_mode);
    d.k2_sink_ok = fusb302::pin_rd() == 1;
    const pd::SinkStatus &own = fusb302::sink_status();
    d.k2_holds = own.held || own.state == pd::SinkState::Ready || fusb302::rd_for_run_on() || fctrig::status().state != fc::State::Idle;
    d.fc = static_cast<fastcharge::Protocol>(fc_);
    d.in_use = link.inline_mode();
    d.replug = ctx_.ui->replug_hint();
    const bool pm_live = ctx_.pm_online && ctx_.pm.vbus_mv >= 1000;
    d.vbus_mv = vbus_;
    d.live_vbus_mv = pm_live ? ctx_.pm.vbus_mv : -1;
    d.ibus_ma = ctx_.pm_online ? static_cast<int32_t>(power::magnitude(ctx_.pm.current_ma)) : -1;
    d.live_mw = pm_live
        ? (ctx_.pm.power_mw != 0 ? power::magnitude(ctx_.pm.power_mw)
                                 : power::magnitude(power::mw(ctx_.pm.vbus_mv, ctx_.pm.current_ma)))
        : 0u;
    d.cut = &ctx_.ui->power_cut();
    d.ufcs = ctx_.ui->ufcs_answers();
    d.vooc = vooc_;
    d.iq_ok = iq_have_ && iq_session_ == fusb302::session() && fusb302::interrogate_status().phase != pd::IqPhase::Idle;
    d.stale_cable = cable_stale_shown(link);
    // A detach (VBUS gone, charger asleep) ends the session: the held contract stays readable, grey with one LAST pill, on the
    // Overview slices and on the Charger / Device places alike, until the next attach.
    d.stale_charger = !link.attached() && r.caps_seen;
    d.kept_3a = ctx_.ui->cable_kept_3a();
    d.stale_sink = link.sink_left() && r.request_seen && !d.k2_sink;
    d.req_ready = req_ready_ || fusb302::contract().ready;
}

bool ConnectionPage::paint_overview(const MatchResult &r, const pd::SourceCaps &caps, std::span<const uint32_t> sink) {
    TabData d;
    fill_tab_data(&d, r, caps, sink);
    d.in_use = ctx_.ui->link_reset_inline();   // the Overview reads the inline latch the link reset keeps

    const int focus = ctx_.ui->ring_view() ? -1 : static_cast<int>(tab_);
    static constexpr kit::SecBuild kBuild[4] = {sec_charger, sec_cable, sec_sink, sec_contract};
    const pd::SinkStatus &sk = fusb302::sink_status();
    const bool held = r.request_seen || (fusb302::contract().valid && fusb302::contract().mv > 0) ||
                      ((sk.state == pd::SinkState::Ready || sk.held) && sk.pos >= 1 && sk.mv > 0);   // a "none" never goes LAST
    const bool stale[4] = {d.stale_charger, d.stale_cable, d.stale_sink, held && (d.stale_charger || d.stale_sink)};
    LinkSec x{&d, &facts_, verdict_, none_why_, 1};
    int16_t y = kit::kBodyY;
    for (int i = 0; i < 3; i++) {
        x.slots = i == focus ? kLinkFillRows : 1;
        int16_t h = 0;
        sec_y_[static_cast<std::size_t>(i)] = y;
        if (!kit::paint_section(ctx_.content, kBuild[i], &x, y, i == focus, stale[i], h, slice_sig_[static_cast<std::size_t>(i)],
                                ctx_.budget))
            return false;
        y = static_cast<int16_t>(y + h);
    }
    sec_y_[3] = y;
    if (slice_sig_[4] != uint32_t(y) + 1u) {   // the ground above the first section and between the list and the contract box
        slice_sig_[4] = uint32_t(y) + 1u;
        gfx_fill(ctx_.content, 0, 0, ctx_.content.w, kit::kBodyY, kBg);
        if (y < kPinY) gfx_fill(ctx_.content, 0, y, ctx_.content.w, static_cast<int16_t>(kPinY - y), kBg);
    }
    // The contract at its fixed place, its own signature: a reading repaints this box alone.
    int16_t h = 0;
    sec_y_[4] = kPinY;
    if (!kit::paint_section(ctx_.content, kBuild[3], &x, kPinY, false, stale[3], h, slice_sig_[3], ctx_.budget, false, &contract_))
        return false;
    g_conn_body_passes++;
    return true;
}

bool ConnectionPage::paint_actions_ident(const MatchResult &r, const pd::SourceCaps &caps, std::span<const uint32_t> sink) {
    const bool empty = conn::tab_empty(tab_, facts_) &&
                       !(tab_ == conn::Tab::Sink && (k2_is_sink(ctx_.ui->link(), ctx_.inline_mode) || fusb302::identify_current()));
    if (empty) {
        const conn::Empty e = conn::empty_state(tab_, facts_);
        return paint_ident_dim(ctx_.content, tab_, e.title, e.hint, id_sig_, ctx_.budget);
    }
    if (no_pd_body()) {
        return paint_ident_dim(ctx_.content, tab_, text::conn::kNoPd, conn::no_pd_line(tab_, none_why_), id_sig_, ctx_.budget);
    }
    TabData d;
    fill_tab_data(&d, r, caps, sink);
    return paint_place_ident(ctx_.content, tab_, d, id_sig_, ctx_.budget);
}

// A body kind or tab change starts the place list over (a list that leaves the empty state starts at its top).
void ConnectionPage::open_body(Body b) {
    if (body_ == b && body_tab_ == tab_) return;
    if (b != Body::Empty && body_ == Body::Empty) first_ = 0;
    body_ = b; body_tab_ = tab_;
    row_sig_.fill(0); body_n_ = 0; tail_cleared_ = ctx_.blank;
    body_clear_y_ = kFooterY; id_sig_ = thumb_sig_ = 0;
}

// The empty Device page's one row: a page never opens blank.
void build_empty_sink_rows(Rows &R, const void *) { R.row<kDim, "not asked">(K2_R("Caps")); }

// An empty Info page: the dim headline and hint in its identity block; the Device page adds what is missing.
bool ConnectionPage::paint_empty(bool) {
    const conn::Empty e = conn::empty_state(tab_, facts_);
    const Surface &c = ctx_.content;
    PaintBudget *const bg = ctx_.budget;
    open_body(Body::Empty);
    if (!paint_ident_dim(c, tab_, e.title, e.hint, id_sig_, bg)) return false;
    ListDrawState st{tail_cleared_, body_clear_y_, bg};
    return paint_place_list(c, false, {first_, res_n_, tot_n_, thumb_sig_, row_sig_, body_n_, st},
                            tab_ == conn::Tab::Sink ? build_empty_sink_rows : noop_build_rows, nullptr);
}

bool ConnectionPage::paint_body(const MatchResult &r, const pd::SourceCaps &caps, std::span<const uint32_t> sink,
                                bool redraw) {
    // The no-PD gate (ROADMAP 2026-11-10, Row C): checked before allocating TabData / Rows on this frame.
    if (!spec_log_ && no_pd_body()) {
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
    open_body(spec_log_ ? Body::Log : Body::Rows);
    if (spec_log_ && conn::tab_empty(tab_, facts_)) {
        const conn::Empty e = conn::empty_state(tab_, facts_);
        if (!paint_ident_dim(c, tab_, e.title, e.hint, id_sig_, bg)) return false;
    } else if (!paint_place_ident(c, tab_, d, id_sig_, bg)) {
        return false;
    }
    ListDrawState st{tail_cleared_, body_clear_y_, bg};
    const BodyBuildCtx bctx{tab_, &d, spec_log_};
    const bool dim = !spec_log_ && ((tab_ == conn::Tab::Cable && d.stale_cable) || place_stale(tab_, d));   // a LAST read: every value grey, no unit colours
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
    open_body(Body::NoPd);
    if (!paint_ident_dim(c, tab_, text::conn::kNoPd, line, id_sig_, bg)) return false;
    ListDrawState st{tail_cleared_, body_clear_y_, bg};
    // The debounced fc and current (Row D): the rows are built every tick, a raw jittering reading would repaint them.
    const NoPdBuildCtx bctx{tab_, static_cast<fastcharge::Protocol>(fc_), draw_ma_, vbus_, vooc_, rp_ma, ctx_.ui->ufcs_answers()};
    return paint_place_list(c, false, {first_, res_n_, tot_n_, thumb_sig_, row_sig_, body_n_, st}, build_no_pd_rows, &bctx);
}

void ConnectionPage::row_fn(void *ctx, int index, bool focused, kit::RowSpec &out) {
    auto *p = static_cast<ConnectionPage *>(ctx);
    kit::reset(out);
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
            out.tail_color = kDim;
            if (focused && p->tab_ == conn::Tab::Source) out.note = text::conn::kNoteResetCharger;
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
        out.chevron = !it.caution && (it.act == conn::Act::Details || it.act == conn::Act::ProbeLog ||
                                      it.act == conn::Act::Bench || it.act == conn::Act::SavedCables ||
                                      it.act == conn::Act::SpoofAs);
    }
    if (focused) {   // a blocked reason, else the setup a tool needs; no explainers
        if ((!it.enabled || it.caution) && it.why && it.why[0]) {
            strpack::assign_sv(out.note, it.why);
        } else if (it.act == conn::Act::ReadEpr) {
            out.note = Ui::present_reboots() ? text::conn::kNoteReadEprSelf : text::conn::kNoteReadEpr;
        } else if (it.act == conn::Act::Details && p->tab_ == conn::Tab::Source) {
            out.note = text::conn::kNoteSpecOffers;
        } else if (it.act == conn::Act::ProbeLog) {
            out.note = text::conn::kNoteChargerLog;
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
    const pd::IdStatus &ids = fusb302::identify_status();
    const int focus = act_sel_ < 0 ? 0 : first_act() + act_sel_;
    const bool focus_off = focus >= 0 && focus < n_items_ && !items_[static_cast<std::size_t>(focus)].enabled;
    // An action row's greyed item names why; the tool's own action says it only when OK is pressed.
    const conn::Item *row = act_sel_ >= 0 && focus < n_items_ ? &items_[static_cast<std::size_t>(focus)] : nullptr;
    if (focus_off && act_sel_ >= 0) {
        txt.put(items_[static_cast<std::size_t>(focus)].why);
    } else if (row && row->caution && row->why && row->why[0]) {
        txt.put(row->why);
    } else if (row && row->act == conn::Act::Bench && !before(now_ms, op_until_)) {   // the focused tool's note
        const bench::Acts b = bench::actions(conn::place_of(tab_));
        if (row->arg >= 0 && row->arg < b.n) {   // the note in footer voice: a sentence
            char dec[64];   // decoded first: the first letter is capitalised, a packed string cannot be sliced
            const std::string_view hint = strpack::unpack(bench::act_hint(b.a[row->arg]), dec);
            if (!hint.empty()) txt.fmt<"%c%s">(
                hint[0] >= 'a' && hint[0] <= 'z' ? static_cast<char>(hint[0] - 'a' + 'A') : hint[0], hint.substr(1));
        }
    } else if (tab_ == conn::Tab::Sink && fusb302::interrogate_running()) {
        const pd::IqPhase p = fusb302::interrogate_status().phase;
        txt.put(p == pd::IqPhase::Reset1 || p == pd::IqPhase::Sniff1 ? K2_R("Resetting link...")
              : p == pd::IqPhase::Reset2 || p == pd::IqPhase::Sniff2 ? K2_R("Restoring link...")
                                                                     : K2_R("Asking device..."));
    } else if (ctx_.em_scanning) {
        txt.fmt<"Reading cable...">();
    } else if (before(now_ms, ctx_.em_listen_until)) {
        txt.fmt<"Listening for cable...">();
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
        }
    }
    // The bottom bar is not painted in the twin-rail chrome: live survey progress reaches the screen as a toast,
    // while finished query counts and per-command replies live under Link -> Charger -> Log.
    if (!before(now_ms, op_until_) && txt.view() != status_txt_.view()) {
        const pd::Survey &sv = survey::state();
        if (sv.running()) ctx_.toast.show(FooterTone::Info, txt.view(), now_ms, 1500);
    }
    status_txt_ = txt;
}

void ConnectionPage::update(uint32_t now_ms) {
    PaintBudget *const bg = ctx_.budget;
    const pd::Link &link = ctx_.ui->link();
    if (em_retry_) {
        retry_tick(now_ms);
    }
    if (em_wait_ && !ctx_.em_scanning) {
        em_wait_ = false;
        read_cable_done(true, ctx_.now);
    }
    title_badge(ctx_.stale());
    if (bg && bg->more) return;
    if (reboot_ask_) {   // the alert owns the body; no pulses or wakes on the port while the user decides
        paint_reboot_ask();
        return;
    }
    if (!em_retry_ && !ctx_.em_scanning) {   // under a read's VCONN the CC levels read as a source: no sensing, wakes or presence pulses
        sense(now_ms);
        auto_wake(now_ms);
        cable_presence(now_ms);
    } else {   // the cable facts still follow the read (cleared at the start): no rows of a cable that is not held
        facts_.cable = held::cable_em().valid;
        facts_.cable_fact = cablefact::classify(fusb302::emarker().valid, fusb302::last_cable_read(), fusb302::pull_down());
    }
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
    if (em_read_pending_ && ctx_.em_listen_until == 0 && !ctx_.em_scanning) {   // (the CC cycle before the window runs stepped)
        em_read_pending_ = false;
        if (ctx_.em_quiet) {   // a listen that heard nothing: standalone VCONN falls into the continuous loop; passive/inline replugs
            if (ctx_.ui->emarker_is_vconn() && ctx_.ui->emk_retry_ok(ctx_.ui->link().attached()) && fusb302::cable_retry_start(true)) {
                held::clear_cable();
                if (view_ == View::Actions) exit_actions();
                em_retry_ = true;
                em_retry_attached_ = ctx_.ui->link().attached();
                set_op(K2_R("Reading. Wiggle cable"), now_ms, kRetryToastMs);
            } else {
                read_failed(now_ms, text::conn::kReplugToRead);
            }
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

    // Row D: debounce the volatile inputs before they reach a signature -- the fast-charge verdict, the
    // ADC levels behind the usb-link family and the Rp reading, and the Type-C row's VBUS. A value must
    // hold kHoldMs to commit, so a flapping input never even runs match_live() on a steady link.
    fc_ = fc_h_.commit(uint32_t(ctx_.fc), now_ms);
    dp_ = static_cast<int32_t>(dp_h_.commit(uint32_t(ctx_.analog ? ctx_.analog->dp_mv : -1), now_ms));
    dm_ = static_cast<int32_t>(dm_h_.commit(uint32_t(ctx_.analog ? ctx_.analog->dm_mv : -1), now_ms));
    cc1_ = static_cast<int32_t>(cc1_h_.commit(uint32_t(ctx_.analog ? ctx_.analog->cc1_mv : -1), now_ms));
    cc2_ = static_cast<int32_t>(cc2_h_.commit(uint32_t(ctx_.analog ? ctx_.analog->cc2_mv : -1), now_ms));
    {   // the USB link from the debounced levels, adopted only once it holds (the classifier can flap on its own)
        const usblink::Link ul = fusb302::usb_link(dp_, dm_);
        const uint32_t bits = uint32_t(ul.family) | uint32_t(ul.tbt) << 4 | uint32_t(ul.conf) << 8 | uint32_t(ul.source) << 12 |
                              uint32_t(ul.cable_limited) << 16 | uint32_t(ul.dp_4lane) << 17 | uint32_t(ul.dp) << 18 |
                              uint32_t(ul.billboard) << 19 | uint32_t(ul.dp_2lane) << 20 | uint32_t(ul.dp_adv) << 21 |
                              uint32_t(ul.tbt_adv) << 22 | uint32_t(ul.tbt_seen) << 23 | uint32_t(ul.dp_seen) << 26;
        const uint32_t uk = mix_u32(mix_u32(mix_u32(ul.mbps, bits), ul.dp_mode), mix_u32(ul.cable_tbt, ul.cable));
        if (ul_h_.commit(uk, now_ms) == uk) ul_ = ul;
    }
    vbus_ = static_cast<int32_t>(vbus_h_.commit(uint32_t(typec_vbus_mv(ctx_.pm_online, ctx_.vbus_fast_mv)), now_ms));
    {   // the no-PD Draw row reads the Settings-smoothed display current taken when the quantized one commits: steady digits, no jitter
        const auto ib = static_cast<int32_t>(ibus_h_.commit(uint32_t(typec_ibus_ma(ctx_.pm_online, ctx_.pm.current_ma)), now_ms));
        if (ib != ibus_) draw_ma_ = ctx_.pm.current_ma;
        ibus_ = ib;
    }
    if (!ctx_.vooc.seen) vooc_ = 0;   // a session end clears the note at once
    else if (!vooc_ || uint32_t(now_ms - vooc_at_) >= kVoocNoteMs) { vooc_ = 1u << 16 | ctx_.vooc.r82; vooc_at_ = now_ms; }
    {   // suppress brief "Accepted" / "Requested" flicker during rapid PPS/AVS step transitions
        const pd::Contract &ct = fusb302::contract();
        const uint32_t sess = fusb302::session();
        if (!ct.valid || sess != req_ready_sess_) {
            req_ready_sess_ = sess;
            req_was_ready_ = false;
            req_inflight_ = false;
        }
        if (ct.valid && ct.ready) {
            req_was_ready_ = true;
            req_inflight_ = false;
            req_ready_ = true;
        } else if (ct.valid && !ct.rejected && req_was_ready_) {
            if (!req_inflight_) {
                req_inflight_ = true;
                req_inflight_at_ = now_ms;
            }
            req_ready_ = uint32_t(now_ms - req_inflight_at_) < kReqGraceMs;
        } else {
            req_inflight_ = false;
            req_ready_ = false;
        }
    }

    // No input signature: the cells are built every tick and each painter below repaints only what its own output hash says
    // moved (paint_ident, paint_section, the place list and its thumb, RowList). A steady link writes no pixel.
    const bool empty = conn::tab_empty(tab_, facts_) && !(tab_ == conn::Tab::Sink && (k2_is_sink(link, ctx_.inline_mode) || fusb302::identify_current()));
    if (view_ == View::Spec && !spec_log_ && empty) {
        paint_empty(false);
        return;
    }
    g_last_match = match_live(link);
    if (!g_last_match.caps_seen && !pd::is_fake() && link.attached() && !fusb302::pd_traffic()) {
        const uint8_t acc = fusb302::active_cc();
        const int32_t cc_mv = acc == 2 ? cc2_ : acc == 1 ? cc1_ : -1;
        if (cc_line_has_rp(cc_mv)) {
            g_last_match.typec_rp = true;
            if (!g_last_match.typec_ma) g_last_match.typec_ma = typec_ma_from_cc_mv(cc_mv);
        }
    }
    const bool iq_ok = iq_have_ && iq_session_ == fusb302::session() && fusb302::interrogate_status().phase != pd::IqPhase::Idle;
    const std::span<const uint32_t> sink = wants_now(iq_ok).pdos;
    if (view_ == View::Actions) {
        if (!paint_actions_ident(g_last_match, page_caps(g_last_match), sink)) return;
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
    if (view_ == View::Overview) {
        paint_overview(g_last_match, page_caps(g_last_match), sink);
        return;
    }
    paint_body(g_last_match, page_caps(g_last_match), sink, false);
}

}  // namespace k2
