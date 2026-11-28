// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, resident half (see k2/ui/pd_spec_session.hpp). K2_PDSPEC=1 only.
#include "k2/ui/pd_spec_session.hpp"

#include <algorithm>

#include "k2/core/log.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/chargertest/spec_section.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/core/loop_guard.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/chargertest/ct_cable.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/power_source.hpp"
#include "k2/pd/transcap.hpp"
#include "k2/ui/ui.hpp"

namespace k2 {

namespace sc = pdspec;

// The Deep section's family mask and cell list must follow the engine: the mask selects exactly the families whose checks the cells
// list (plus the Source reset observer, owned by no family).
namespace {
constexpr bool spec_section_matches_engine() {
    for (std::size_t k = 0; k < sc::kChecks; ++k) {
        bool listed = false;
        for (const sc::Check c : specsec::kOrder) listed = listed || static_cast<std::size_t>(c) == k;
        bool owned = false;
        for (std::size_t f = 0; f < sc::kFamilies; ++f)
            owned = owned || ((specsec::kFamilyMask >> f & 1u) && sc::owns(static_cast<sc::Family>(f), static_cast<sc::Check>(k)));
        if (static_cast<sc::Check>(k) == sc::Check::SourceReset || sc::word_check(static_cast<sc::Check>(k))) owned = true;
        if (listed != owned) return false;
    }
    return true;
}
static_assert(spec_section_matches_engine(), "specsec::kOrder / kFamilyMask are out of step with the pdspec engine");
}  // namespace

bool PdSpecSession::self_supplied() const { return fusb302::self_powered() || power_source::bus_powered(); }

// Another tool on the ports (a PD Stress run and a twin proof included: foreign_busy() leaves those to their own callers).
const char* PdSpecSession::foreign_busy() const {
    if (const char* b = ctx_.ui->foreign_busy()) return b;
    if (ctx_.ui->twin_live_busy()) return K2_P("Twin proof: stop it");
    if (ctx_.ui->pdstress_active()) return K2_P("PD Stress: stop it");
    return nullptr;
}

// ---- the Env seam -------------------------------------------------------------------------------------------------------------------

sc::Snapshot PdSpecSession::snapshot() {
    sc::Snapshot s;
    const auto& st = fusb302::sink_status();
    const auto& c = fusb302::caps();
    s.attached = c.valid && c.active_cc != 0;
    s.inline_link = ctx_.inline_mode;
    s.self_powered = self_supplied();
    s.state = st.state; s.result = st.result; s.pos = st.pos; s.mv = st.mv;
    s.epr_mode = st.epr_mode;
    s.req_us = st.req_us; s.accept_us = st.accept_us; s.ps_rdy_us = st.ps_rdy_us;
    s.accept_at = st.accept_at; s.ps_rdy_at = st.ps_rdy_at;
    s.hard_resets = st.hard_resets; s.source_hard_resets = st.source_hard_resets;
    s.rejects_rx = st.rejects_rx; s.waits_rx = st.waits_rx;
    s.epr_ka_at = st.epr_ka_at;
    const pd::PpsAnswer& pa = fusb302::pps_answer();
    s.pps_ask = pa.ask; s.pps_seq = pa.seq; s.pps_ask_us = pa.ask_us; s.pps_rx_us = pa.rx_us;
    s.pps_mv_raw = pa.mv_raw; s.pps_ma_raw = pa.ma_raw; s.pps_flags = pa.flags;
    s.caps_rx = fusb302::caps_count();
    // The monitor's latest sample (never the display filter or the 128-sample average): the test steps are judged on it.
    s.vbus_mv = ctx_.pm_online ? static_cast<std::int32_t>(ctx_.vbus_fast_mv) : -1;
    std::int32_t ibus = ctx_.pm_online ? static_cast<std::int32_t>(std::min<std::uint32_t>(power::magnitude(ctx_.pm_avg.current_ma), INT32_MAX)) : 0;
    // No USB host: the K2 runs on this VBUS and its own draw crosses the shunt; only what is above it is a load.
    if (!usb::configured()) ibus = std::max<std::int32_t>(0, ibus - pd::kSelfSupplyAllowanceMa);
    s.ibus_ma = ibus;
    s.now_us = systick::micros();
    return s;
}

const pd::SourceCaps& PdSpecSession::caps() { return fusb302::caps(); }

// The cable proof for the EPR levels: an e-marker read that says 5 A and above 20 V (the spoof does not count: it is our own answer).
bool PdSpecSession::epr_proof() {
    const auto& p = fusb302::physical_cable();
    return p.observed && p.max_mv > 20000 && p.max_ma >= 5000;
}

pd::Err PdSpecSession::request(const pd::Choice& c) { return fusb302::sink_request(c, true); }
void PdSpecSession::release() { fusb302::sink_release(); }
bool PdSpecSession::hard_reset() { return fusb302::sink_hard_reset(); }

void PdSpecSession::rd_off(bool off) {
    if (off == rd_away_) return;
    rd_away_ = off;
    if (off) fusb302::rd_glitch_begin();
    else fusb302::rd_glitch_end();
}

void PdSpecSession::keepalive_silence(sc::Silence s) { fusb302::sink_keepalive_silence(s); }

pd::Err PdSpecSession::ask_pps_status() {
    return fusb302::request_pps_status();   // no log line: the Black Box shows the message
}

pd::Revision PdSpecSession::source_revision() { return fusb302::source_revision(); }
pd::Err PdSpecSession::ask_revision() { return fusb302::request_revision(); }
// The informational EPR list, only when the charger test already heard it whole (never asked for here).
const pd::SourceCaps* PdSpecSession::epr_list() {
    const pd::SourceCaps& e = fusb302::epr_info_list();
    return e.valid && e.num_pdos > 7 ? &e : nullptr;
}

// The caps power rules: the SCEDB PDP when the source answered one, and a 5 A cable as the source saw it (an e-marker read on the wire,
// or the armed spoof's identity).
std::uint8_t PdSpecSession::ext_pdp_w(bool epr) {
    const pd::SourceCapsExt& x = fusb302::ext().caps_ext;
    return x.valid ? (epr ? x.epr_pdp_w : x.pdp_w) : 0;
}
bool PdSpecSession::caps_after_skedb() { return fusb302::caps_after_skedb(); }
bool PdSpecSession::cable_5a() {
    const auto& p = fusb302::physical_cable();
    return (p.observed && p.max_ma >= 5000) || (emk_spoof::active() && ctcable::facts(emk_spoof::scratch_record()).max_ma >= 5000);
}

// The capture: a fresh recording, triggered at once with the step's own post window, so it freezes on its own once the window is
// over. A capture nobody waits for (frozen and never kept, or already stored) is taken over, and inside the charger test so is the
// recording an earlier row left armed: both would hold the recorder for the whole run (hardware 2026-11-17: every Deep-run
// transition lost its capture). Refused (no capture: the engine falls back to the sink's stamps and live polling) while a kept
// capture waits for its write or another tool records.
bool PdSpecSession::capture_start(std::uint32_t post_us) {
    capture_stop();
    transcap::release_unkept();
    if (test_run_) transcap::disarm_if_armed();
    if (transcap::active()) return false;
    if (transcap::arm() != transcap::ArmResult::Ok) return false;
    captured_ = true;
    if (!transcap::trigger(transcap::Reason::Manual, post_us)) { capture_stop(); return false; }
    return true;
}

bool PdSpecSession::capture_frozen() { return captured_ && transcap::frozen() != nullptr; }

sc::Edges PdSpecSession::capture_edges(std::uint32_t from_us) {
    const transcap::Rec* r = captured_ ? transcap::frozen() : nullptr;
    return r ? sc::find_edges(*r, from_us) : sc::Edges{};
}

sc::TransitionOut PdSpecSession::capture_transition(const sc::TransitionIn& in) {
    const transcap::Rec* r = captured_ ? transcap::frozen() : nullptr;
    return r ? sc::analyze_transition(*r, in) : sc::TransitionOut{};
}

sc::StepOut PdSpecSession::capture_step(const sc::StepIn& in) {
    const transcap::Rec* r = captured_ ? transcap::frozen() : nullptr;
    return r ? sc::analyze_step(*r, in) : sc::StepOut{};
}

void PdSpecSession::capture_stop() {
    if (!captured_) return;
    captured_ = false;
    transcap::disarm();
}

// ---- reporting hooks -----------------------------------------------------------------------------------------------------------------

void PdSpecSession::on_item(sc::Family f, std::uint8_t idx, std::uint8_t total) {
    K2LOG("[PDSPEC] item %s %u/%u\n", sc::family_name(f), unsigned(idx) + 1, unsigned(total));
}

void PdSpecSession::on_note(const char* why) { K2LOG("[PDSPEC] note %s\n", why); }

// A Deep run keeps each range's own spec cells in the charger test's evidence; a standalone run has no range rows.
void PdSpecSession::on_apdo(sc::Check c, const sc::Meas& m) {
    if (test_run_) ctx_.ui->charger_test_spec_apdo(c, m);
}

void PdSpecSession::on_finish(sc::Stop why) {
    const sc::Engine& e = *engine_;
    // The checks, the programmable passes and the caps note are in the blob only (`k2_remote pd-spec result`, report.txt): no log line
    // per check, for the flash budget of the K2_PDSPEC build.
    K2LOG("[PDSPEC] finish %s score=%u elapsed_ms=%u restore=%s\n", sc::stop_name(why), unsigned(e.score()),
          unsigned(e.elapsed_ms(0)), e.release_unconfirmed() ? K2_P("unconfirmed") : "5V");
    save_ = !test_run_ && why == sc::Stop::Done ? Save::Pending : Save::None;
    save_t_ = systick::millis();
    capture_stop();
    rd_off(false);   // the engine already put the Rd back; this only closes a gap the session still thinks open
    // Every end of a run comes through here, after the 5 V release. The run gives the line back the way the charger test does: the
    // sleeping-port wake may act again, and the run's Rd goes off (sink_release keeps the 5 V contract for its linger first).
    if (test_run_) return;   // the charger test gives the line back when its run ends
    fusb302::set_run_owner(false);
    fusb302::rd_for_run(false);
}

// ---- start, cancel, tick ---------------------------------------------------------------------------------------------------------------

sc::StartResult PdSpecSession::start(std::uint8_t families, std::uint32_t now_ms, std::uint8_t opts) {
    epr_pos_ = 0;   // the standalone run sweeps the SPR windows only
    const sc::StartResult r = start_run(families, now_ms, static_cast<std::uint8_t>(opts & sc::kOptFull20), false);
    last_start_ = static_cast<std::uint8_t>(r);
    return r;
}

// The tool's START: a cold charger needs the K2's Rd before it turns VBUS on, so START presents it and waits (the charger test's
// Waiting, poll() carries it); a charger that is up, or anything that refuses, is start() at once.
sc::StartResult PdSpecSession::start_waiting(std::uint8_t families, std::uint32_t now_ms, std::uint8_t opts) {
    if (waiting_) return sc::StartResult::Running;
    const bool cold = !running() && ctx_.pm_online && !ctx_.inline_mode && !self_supplied() && !foreign_busy() && !fusb302::caps().valid &&
                      !fusb302::rd_for_run_on() && pd::start_needs_rd(ctx_.inline_mode, ctx_.vbus_fast_mv);
    if (!cold) return start(families, now_ms, opts);
    // Nothing supplies VBUS yet, so nobody has asked the cable: read its e-marker before the Rd goes on (not while an Rp is on the wire).
    if (pd::start_scan_wanted(ctx_.vbus_fast_mv, fusb302::rp_on_line())) fusb302::read_emarker(false, pd::EmarkerMode::Vconn);
    if (!fusb302::rd_for_run(true)) { last_start_ = static_cast<std::uint8_t>(sc::StartResult::Inline); return sc::StartResult::Inline; }
    wait_ = pd::VbusWait();
    wait_.begin(now_ms);
    wait_t0_ = now_ms;
    wait_slow_ = now_ms - pd::kStartWaitSlowMs;   // the first attach scan is due at once
    wait_retry_ = wait_paused_ = false;
    wait_total_ = fusb302::caps().active_cc ? pd::kStartVbusAttachedWaitMs : pd::kStartVbusWaitMs;
    wait_families_ = families;
    wait_opts_ = opts;
    waiting_ = true;
    last_start_ = 0;
    fusb302::set_run_owner(true);
    return sc::StartResult::Ok;
}

void PdSpecSession::wait_abort() {
    if (!waiting_) return;
    waiting_ = wait_paused_ = wait_retry_ = false;
    wait_ = pd::VbusWait();
    fusb302::set_run_owner(false);
    fusb302::rd_for_run(false);
}

namespace {
// The start's own Request goes out from fusb302's frame handler on the first caps: the wait holds until the sink has settled it.
bool request_pending() {
    const auto s = fusb302::sink_status().state;
    return s == pd::SinkState::Requesting || s == pd::SinkState::Transition || s == pd::SinkState::Aborting;
}
}  // namespace

// One tick of the wait (the charger test's wait_tick / wait_done): the VBUS reading is the tick's own, the PD engine keeps its pace in
// the main loop, only the attach scan is ours. Over = the run starts (Ready) or the START is refused (the Rd goes back).
void PdSpecSession::wait_poll(std::uint32_t now) {
    using State = pd::VbusWait::State;
    fusb302::set_run_owner(true);   // after ChargerTestSession::poll, which clears it when no test runs
    State st = State::Waiting;
    if (ctx_.inline_mode) {          // a load latched during the wait: nothing started
        st = State::Idle;
    } else {
        if (wait_paused_) {           // the retry's 1 s Rd-off: the source sees a clean detach
            if (static_cast<std::int32_t>(now - wait_pause_until_) < 0) return;
            wait_paused_ = false;
            if (fusb302::rd_for_run(true)) {
                wait_ = pd::VbusWait();
                wait_.begin(now);
                wait_slow_ = now - pd::kStartWaitSlowMs;
            }
        }
        if (wait_.state() == State::Waiting) {
            if (pd::start_wait_slow_due(now, wait_slow_)) { fusb302::attach_scan(); wait_slow_ = now; }
            const auto& caps = fusb302::caps();
            st = wait_.update(now, ctx_.vbus_fast_mv, caps.active_cc != 0, caps.valid, request_pending());
            if (st == State::TimedOut && !wait_retry_) {   // a charger that reset right after the Rd gets one more attach
                fusb302::rd_for_run_pause();
                wait_retry_ = wait_paused_ = true;
                wait_pause_until_ = now + 1000;
                return;
            }
        } else {
            st = wait_.state();
        }
        if (st == State::Waiting) return;
    }
    waiting_ = false;
    power::restart_average();   // the averaged reading lags a VBUS step by ~2.5 s: the run's checks would read the old one
    const bool up = st == State::Ready;
    K2LOG("[PDSPEC] wait over: VBUS %d mV (%s)\n", int(ctx_.vbus_fast_mv), up ? "up" : st == State::Idle ? K2_P("inline") : K2_P("timeout"));
    const sc::StartResult r = up ? start(wait_families_, now, wait_opts_) : st == State::Idle ? sc::StartResult::Inline : sc::StartResult::NoCaps;
    last_start_ = static_cast<std::uint8_t>(r);
    if (r != sc::StartResult::Ok) {
        fusb302::set_run_owner(false);
        fusb302::rd_for_run(false);
    }
}

sc::StartResult PdSpecSession::start_in_test(std::uint32_t now_ms, std::uint32_t run_id, const pd::Pdo* epr_avs, std::uint8_t epr_pos) {
    const bool fed = run_id && run_id == fed_run_ && engine_ && test_run_ && !started();
    if (!fed) ctx_.ui->charger_test_spec_apdo_clear();   // the fresh engine judges every range again
    epr_avs_ = epr_avs ? *epr_avs : pd::Pdo{};
    epr_pos_ = epr_avs ? epr_pos : 0;
    return start_run(specsec::kFamilyMask, now_ms, sc::kOptEprAvs, true, fed ? covered_ : 0, fed);
}

// ---- the Deep run's own moves (prog_unify) ---------------------------------------------------------------------------------------------

namespace {
constexpr std::uint32_t kFeedWaitMs = 200;           // a freeze is one recorder sample away
constexpr std::uint32_t kStampMatchUs = 20000;       // the sink's stamps are this capture's exchange (a keep-alive is seconds off)
}  // namespace

bool PdSpecSession::test_move(std::uint32_t run_id, const sc::ProgMove& mv, std::uint8_t flags, std::uint32_t now_ms) {
    if (running() || feed_.pending || mv.pos >= sw_off_.size()) return false;
    if (!engine_ || !test_run_ || fed_run_ != run_id || started()) {
        pool_ = {};
        engine_.emplace(static_cast<sc::Env&>(*this));
        ctx_.ui->charger_test_spec_apdo_clear();
        test_run_ = true;
        fed_run_ = run_id;
        covered_ = 0;
        sw_off_ = {};
        sw_ok_ = {};
        feed_ = {};
    }
    feed_.mv = mv;
    feed_.flags = flags;
    feed_.t = now_ms;
    // A range row's capture froze in its hold and stays the row's (it may keep it); a sweep or walk step's is still recording.
    const transcap::State st = transcap::status().state;
    if (mv.cls == sc::kSlam && st == transcap::State::Frozen) feed_.release = false;
    else if (mv.cls != sc::kSlam && st == transcap::State::Armed && transcap::trigger(transcap::Reason::Manual, 1)) feed_.release = true;
    else { feed_note(false); return false; }
    feed_.pending = true;
    return true;
}

void PdSpecSession::feed_take(std::uint32_t now_ms) {
    const transcap::Rec* r = transcap::frozen();
    if (!r) {
        if (now_ms - feed_.t >= kFeedWaitMs) feed_note(false);
        return;
    }
    bool judged = false;
    const sc::Edges e = r->sample_count() > 1 ? sc::find_edges(*r, r->sample(0).t_us) : sc::Edges{};
    if (e.accept) {
        const sc::StepOut o = sc::analyze_step(*r, {e.accept_us, feed_.mv.from_mv, feed_.mv.to_mv});
        sc::Snapshot s = snapshot();
        if (!(s.accept_us & 1) || s.accept_us - e.accept_us + kStampMatchUs > 2 * kStampMatchUs) s.req_us = s.accept_us = s.ps_rdy_us = 0;
        engine_->judge_test_move(feed_.mv, (feed_.flags & sc::kMoveChain) && feed_.last_ok, e, o, s);
        judged = o.valid;
    }
    if (feed_.release) transcap::release_unkept();
    feed_note(judged);
}

// The move is over (judged or not): the chain and the sweep's coverage follow it.
void PdSpecSession::feed_note(bool judged) {
    feed_.pending = false;
    feed_.last_ok = judged;
    const std::uint8_t p = feed_.mv.pos;
    if (!(feed_.flags & sc::kMoveSweep)) return;
    if (sw_off_[p] < 0xFF) { ++sw_off_[p]; if (judged) ++sw_ok_[p]; }
    if (!(feed_.flags & sc::kMoveLast)) return;
    if (sw_ok_[p] * 4u >= sw_off_[p] * 3u) covered_ = static_cast<std::uint16_t>(covered_ | 1u << p);
    sw_off_[p] = sw_ok_[p] = 0;
}

sc::StartResult PdSpecSession::start_run(std::uint8_t families, std::uint32_t now_ms, std::uint8_t opts, bool in_test, std::uint16_t covered,
                                         bool keep) {
    if (running()) return sc::StartResult::Running;
    if (!ctx_.pm_online) return sc::StartResult::NoMonitor;
    // Refuse before the previous result is replaced: the engine's own checks come after the emplace.
    if (const char* b = in_test ? nullptr : foreign_busy()) {
        K2LOG("[PDSPEC] start refused: %s\n", b);
        return sc::StartResult::Busy;
    }
    const sc::Snapshot s = snapshot();
    if (s.inline_link) return sc::StartResult::Inline;
    if (s.self_powered) return sc::StartResult::SelfPowered;
    if (!s.attached || !fusb302::caps().valid) return sc::StartResult::NoCaps;
    std::span<std::uint8_t> pool;
    if (!in_test) {
        const auto rec = ctx_.ui->charger_test_record();
        if (!rec.empty()) pool = {reinterpret_cast<std::uint8_t*>(rec.data()), std::min(rec.size_bytes(), sc::kPoolBytes)};
    }
    pool_ = pool;
    if (!keep) engine_.emplace(static_cast<sc::Env&>(*this));
    save_ = Save::None;
    test_run_ = in_test;
    fed_run_ = 0;
    feed_.pending = false;
    cancel_asked_ = false;
    captured_ = false;
    rd_away_ = false;
    const sc::StartResult r = engine_->start(now_ms, families, opts, covered);
    if (r != sc::StartResult::Ok) {
        K2LOG("[PDSPEC] start refused: %s\n", sc::start_name(r));
        engine_.reset();
        pool_ = {};
        test_run_ = false;
    } else {
        if (!in_test) run_no_++;
        const sc::Levels& L = engine_->levels();
        // (The move count is the host's to work out from the caps: sc::family_moves; not computed here, for the flash budget.)
        K2LOG("[PDSPEC] start families=0x%x fixed=%u pps=%u prog=%u full20=%u cap_mv=%u\n", unsigned(engine_->families()),
              unsigned(L.n_fixed), unsigned(L.n_pps), unsigned(L.n_prog), unsigned(opts & sc::kOptFull20), unsigned(ctx_.cap_mv));
        // A charger test owns the link and its Rd already; the engine only borrows them.
        if (in_test) { update_footer(); return r; }
        // The run owns the link from here: a pd-reread attach it starts on is the run's, and the re-read's release must not fire
        // inside a step.
        fusb302::reread_take_over();
        // The run presents its own Rd for its whole length, as a charger-test START does; on_finish() gives it back. A run
        // started on a contract (a lingering 5 V one, `pd attach` on a list already there) had Rd only through the sink's
        // demand, which a Hard Reset ends with the contract: the Rd went 300 ms later and the source, back from its reset,
        // saw no sink (Anker IQ4, hardware 2026-11-14). With it the source's caps are acked and PDO 1 requested (the START
        // path), the sink's resume asks for the contract back.
        fusb302::rd_for_run(true);
    }
    update_footer();
    return r;
}

void PdSpecSession::cancel() {
    if (waiting_) { wait_abort(); return; }
    if (!running()) return;
    cancel_asked_ = true;
    engine_->cancel();
    update_footer();
}

void PdSpecSession::yield_record() {
    if (engine_ && !test_run_ && !engine_->running()) {
        engine_.reset();
        pool_ = {};
        if (save_ == Save::Pending) save_ = Save::Failed;   // the result went before the store could take it
    }
}

// The finished run's section into the charger's card. The wire is built from the engine's aggregates into this frame (495 B) beside
// the seed card, so nothing is kept between tries; a store that cannot write yet (link busy, arena held) is asked again next pass.
void PdSpecSession::try_save(std::uint32_t now_ms) {
    if (!engine_ || test_run_) { save_ = Save::None; return; }
    if (now_ms - save_t_ > kSaveGiveUpMs) { K2LOG("[PDSPEC] card save gave up\n"); save_ = Save::Failed; return; }
    if (!report_card::hw::writable()) return;
    report_card::Card seed;   // out of line: the zeroed arrays
    char mfr[13];
    seed.id = live_card_identity(mfr);
    if (seed.id.fp == 0) { save_ = Save::Failed; return; }   // the caps went (a detach): no charger to name
    const auto& caps = fusb302::caps();
    seed.num_pdos = caps.num_pdos;
    const report_card::Context cx = report_card::hw::context();
    seed.fw = cx.fw; seed.boots = cx.boots; seed.uptime_s = cx.uptime_s;
    report_card::set_auto_name(seed, mfr);
    std::array<std::uint8_t, specsec::kToolWireBytes> w;
    specsec::wire_from_aggs(w, engine_->agg(), specsec::End::Done, 0, engine_->release_unconfirmed());
    const report_card::Err e = report_card::hw::put_spec(seed, w);
    if (e == report_card::Err::Busy || e == report_card::Err::Flash) return;   // not now: retried
    save_ = e == report_card::Err::Ok ? Save::Saved : Save::Failed;
    if (e == report_card::Err::Ok) card_no_ = seed.card_no;
}

void PdSpecSession::poll(std::uint32_t now_ms) {
    if (feed_.pending) feed_take(now_ms);
    if (save_ == Save::Pending && !running()) try_save(now_ms);
    if (engine_ && !test_run_ && !engine_->running() && (ctx_.ui->charger_test_busy() || ctx_.ui->pdstress_active())) yield_record();
    if (waiting_) wait_poll(now_ms);
    if (running()) {
        if (!ctx_.pm_online || loopguard::locked()) cancel();   // no VBUS to judge by / the HID-cable loop 5 V lock
        fusb302::set_run_owner(true);   // after ChargerTestSession::poll, which clears it when no test runs
        engine_->poll(now_ms);
    }
    update_footer();
}

// ---- result --------------------------------------------------------------------------------------------------------------------------

std::uint16_t PdSpecSession::blob_len() const {
    return started() ? static_cast<std::uint16_t>(sc::blob_len(engine_->trans().size(), engine_->passes().size())) : 0;
}

PdSpecSession::Status PdSpecSession::status(std::uint32_t now_ms) const {
    Status s;
    s.start = last_start_;
    if (!started()) return s;   // none, or a Deep run's moves before its stage
    const sc::Engine& e = *engine_;
    s.state = e.running() ? State::Running : State::Finished;
    s.stop = static_cast<std::uint8_t>(e.stop());
    s.family = static_cast<std::uint8_t>(e.family());
    s.item = e.item();
    s.items = e.items();
    s.families = e.families();
    for (std::size_t k = 0; k < sc::kChecks; ++k) {
        switch (sc::verdict(static_cast<sc::Check>(k), e.agg()[k])) {
            case sc::Verdict::Pass: ++s.passes; break;
            case sc::Verdict::Fail: ++s.fails; break;
            case sc::Verdict::Skip: ++s.skips; break;
            case sc::Verdict::Pending:
            case sc::Verdict::Unverified: break;   // in none of the three: the remote reads the blob for those
        }
    }
    s.flags = e.release_unconfirmed() ? 1 : 0;
    s.score = e.score();
    s.elapsed_s = static_cast<std::uint16_t>(std::min<std::uint32_t>(e.elapsed_ms(now_ms) / 1000, 0xFFFF));
    s.blob_len = blob_len();
    return s;
}

std::size_t PdSpecSession::result_read(std::size_t off, std::span<std::uint8_t> out) const {
    if (!started()) return 0;
    const sc::Engine& e = *engine_;
    sc::BlobHead h;
    h.state = static_cast<std::uint8_t>(e.running() ? State::Running : State::Finished);
    h.stop = static_cast<std::uint8_t>(e.stop());
    h.n_trans = static_cast<std::uint8_t>(e.trans().size());
    h.n_pass = static_cast<std::uint8_t>(e.passes().size());
    h.caps_note = e.caps_note();
    h.opts = e.opts();
    h.score = e.score();
    h.elapsed_s = static_cast<std::uint16_t>(std::min<std::uint32_t>(e.elapsed_ms(systick::millis()) / 1000, 0xFFFF));
    h.flags = e.release_unconfirmed() ? 1 : 0;
    const sc::BlobReader r(h, e.agg(), e.timers(), e.trans(), e.passes());
    return r.read(off, out);
}

// ---- footer --------------------------------------------------------------------------------------------------------------------------

void PdSpecSession::update_footer() {
    std::uint8_t kind = 0, fam = 0, item = 0, items = 0;
    if (running() && !test_run_) {   // a test's section has no footer: the test page has its own
        if (cancel_asked_) kind = 2;
        else {
            kind = 1;
            fam = static_cast<std::uint8_t>(engine_->family());
            item = engine_->item();
            items = engine_->items();
        }
    }
    if (kind == foot_kind_ && fam == foot_fam_ && item == foot_item_ && items == foot_items_) return;
    foot_kind_ = kind; foot_fam_ = fam; foot_item_ = item; foot_items_ = items;
    foot_.clear();
    switch (kind) {
        case 1:
            foot_.put(K2_P("PD Spec: ")).put(sc::family_name(static_cast<sc::Family>(fam)));
            if (items > 1) foot_.put(" ").put_u32(std::min<unsigned>(item + 1u, items)).put("/").put_u32(items);
            break;
        case 2: foot_.put(kPdSpecFooters[2]); break;
        default: break;
    }
}

}  // namespace k2
