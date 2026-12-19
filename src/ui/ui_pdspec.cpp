// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, resident half (see k2/ui/pd_spec_session.hpp). K2_PDSPEC=1 only.
#include "k2/ui/pd_spec_session.hpp"

#include <algorithm>
#include <cstring>
#include <memory>

#include "k2/core/log.hpp"
#include "k2/core/survey.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/chargertest/provenance.hpp"
#include "k2/chargertest/spec_section.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/chargertest/sweep.hpp"
#include "k2/core/loop_guard.hpp"
#include "k2/core/stage_meter.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/chargertest/ct_cable.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/power_source.hpp"
#include "k2/pd/transcap.hpp"
#include "k2/ui/qrshare_records.hpp"
#include "k2/ui/ui.hpp"

namespace k2 {

namespace sc = pdspec;

namespace {
constexpr const char* kReattachToast = K2_P("Re-attaching to show cable");
constexpr const char* kNotAskedToast = K2_P("Cable not asked. Run as Off");
static_assert(fits_px_p(kLabelAdv, kReattachToast, kToastTextPx) && fits_px_p(kLabelAdv, kNotAskedToast, kToastTextPx), "a PD Spec toast must fit");
}  // namespace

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
        // The EPR AVS walk, the stable checks and the analysis are the PD Spec tool's alone (the Deep section's wire is frozen), as the caps rules.
        if (sc::eavs_check(static_cast<sc::Check>(k)) || sc::tool_only(static_cast<sc::Check>(k))) continue;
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
    if (ctx_.ui->twin_live_busy()) return K2_P("Twin proof on. Stop it");
    if (ctx_.ui->pdstress_active()) return K2_P("PD Stress on. Stop it");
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
    s.rejects_rx = st.rejects_rx; s.waits_rx = st.waits_rx; s.sce_refusals = st.sce_refusals;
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

// The cable proof for the EPR levels: an e-marker read that says 5 A and above 20 V, or the spoof this tool presented as an EPR cable (the
// user's choice: the PD Spec's default cable is the EPR one, so its own answer counts here).
bool PdSpecSession::epr_proof() {
    if (spoofed() && emk_spoof::active()) return cable_v_ > 20 && cable_ma50_ >= 100;
    const auto& p = fusb302::physical_cable();
    return p.observed && p.max_mv > 20000 && p.max_ma >= 5000;
}

pd::Err PdSpecSession::request(const pd::Choice& c) { return fusb302::sink_request(c, true); }
void PdSpecSession::release() { fusb302::sink_release(); }
bool PdSpecSession::hard_reset() { return fusb302::sink_hard_reset(); }

void PdSpecSession::rd_off(bool off) {
    if (off == rd_away_) return;
    rd_away_ = off;
    if (off) fusb302::rd_gap_begin(sc::kDetachMaxMs);   // a real detach: the CC path opens with the Rd (a pinned or inline K2 keeps the Rd-only gap)
    else fusb302::rd_gap_end();
}

void PdSpecSession::keepalive_silence(sc::Silence s) { fusb302::sink_keepalive_silence(s); }

pd::Err PdSpecSession::ask_pps_status() {
    return fusb302::request_pps_status();   // no log line: the Black Box shows the message
}

pd::Revision PdSpecSession::source_revision() { return fusb302::source_revision(); }
pd::Err PdSpecSession::ask_revision() { return fusb302::request_revision(); }
// The informational EPR list of this attach, heard whole (asked by the run's EPR stage, or earlier by another command).
const pd::SourceCaps* PdSpecSession::epr_list() {
    const pd::SourceCaps& e = fusb302::epr_info_list();
    return e.valid && e.num_pdos > 7 ? &e : nullptr;
}

pd::Err PdSpecSession::ask_epr_list() { return fusb302::epr_info_request(); }
bool PdSpecSession::epr_list_pending() { return fusb302::sink_status().epr_info == pd::EprInfo::Pending; }
// The EPR AVS APDO of the heard EPR list (position 8 and up): the EPR AVS walk's window.
std::uint8_t PdSpecSession::epr_avs(pd::Pdo& out) {
    const pd::SourceCaps* e = epr_list();
    for (std::size_t k = 7; e && k < e->num_pdos; ++k)
        if (e->pdos[k].type == pd::PdoType::Avs) { out = e->pdos[k]; return static_cast<std::uint8_t>(k + 1); }
    return 0;
}

// The caps power rules: the SCEDB PDP when the source answered one, and a 5 A cable as the source saw it (an e-marker read on the wire,
// or the armed spoof's identity).
std::uint8_t PdSpecSession::ext_pdp_w(bool epr) {
    const pd::SourceCapsExt& x = fusb302::ext().caps_ext;
    return x.valid ? (epr ? x.epr_pdp_w : x.pdp_w) : 0;
}
bool PdSpecSession::sce_heard() { return fusb302::ext().caps_ext.valid; }
pd::Err PdSpecSession::ask_sce() { return fusb302::request_source_cap_ext(); }   // no log line: the Black Box shows the message
// The cable-gated list (pd/caps_ask.hpp): only for a presented cable the source read (a SOP' Discover Identity answered since this START
// armed it), and not again for the list the wait's own ask brought.
bool PdSpecSession::cable_read() const { return spoofed() && emk_spoof::active() && emk_spoof::requests() > 0; }
bool PdSpecSession::caps_gated() {
    return cable_read() && !(fresh_.end() == pd::CapsAsk::End::Fresh && fusb302::caps_count() == fresh_rx_);
}
bool PdSpecSession::cable_quiet() { return survey::sop_quiet(); }
// The K2's own traffic that re-announces a source's list: the sink's vendor auth chain (to its re-announce) and a survey read.
bool PdSpecSession::settle_busy() { return fusb302::xiaomi_chain_active() || survey::running(); }
// The list a window closed on, by its signature, and how long it waited for the K2's own traffic (0 = none).
void PdSpecSession::on_settled(const pd::SourceCaps& list, std::uint16_t busy_ms) {
    K2LOG("[PDSPEC] settled list: %u PDOs, sig=%08x, waited %u ms for the K2's own reads\n", unsigned(list.num_pdos),
          unsigned(pd::caps_sig(list, true)), unsigned(busy_ms));
}
pd::Err PdSpecSession::ask_caps() {
    const pd::Err e = fusb302::refresh_source_caps();
    if (e == pd::Err::Ok) K2LOG("[PDSPEC] Get_Source_Cap: presented cable read (%u PDOs held)\n", unsigned(fusb302::caps().num_pdos));
    return e;
}
// The wait's ask, before the list check and the plan. True = still asking (the wait holds).
bool PdSpecSession::fresh_poll(std::uint32_t now) {
    if (!fresh_.active() && fresh_.end() != pd::CapsAsk::End::None) return false;
    if (!fresh_.active()) fresh_.begin(now);
    const pd::CapsAsk::In in{.now = now, .caps_rx = fusb302::caps_count(),
                             .ready = fusb302::sink_status().state == pd::SinkState::Ready && fusb302::caps().valid, .quiet = survey::sop_quiet()};
    if (fresh_.due()) {
        const bool want = cable_read() && fusb302::caps().valid;
        if (want && !fresh_.ripe(in)) return true;
        fresh_.sent(want ? ask_caps() : pd::Err::BadChoice, in);
        if (fresh_.active()) return true;
    } else if (fresh_.poll(in) == pd::CapsAsk::End::None) {
        return true;
    }
    using E = pd::CapsAsk::End;
    const E e = fresh_.end();
    if (e == E::Fresh) fresh_rx_ = fusb302::caps_count();
    if (e != E::Skipped)
        K2LOG("[PDSPEC] Get_Source_Cap %s: %u PDOs\n", e == E::Fresh ? K2_P("answered") : e == E::Unanswered ? K2_P("unanswered") : K2_P("refused"),
              unsigned(fusb302::caps().num_pdos));
    return false;
}
bool PdSpecSession::caps_after_skedb() { return fusb302::caps_after_skedb(); }
bool PdSpecSession::cable_5a() {
    const auto& p = fusb302::physical_cable();
    return (p.observed && p.max_ma >= 5000) || (emk_spoof::active() && ctcable::facts(emk_spoof::scratch_record()).max_ma >= 5000);
}
sc::Cable PdSpecSession::cable() {
    sc::Cable c;
    c.id = cable_id_;
    c.max_ma = static_cast<std::uint16_t>(cable_ma50_ * 50);
    c.max_mv = static_cast<std::uint16_t>(cable_v_ * 1000);
    return c;
}

// The picked cable as the source will see it. Off and 3 A present nothing: the source sees the physical cable (its e-marker read when
// there is one, else a 3 A one). A spoof is armed as the charger test arms its identity (CableIdentityList::present: the record, then the
// Ra mode) and taken off again when the run ends; one the Ra mode refuses (a contract, a tool, a live sink) leaves the cable unknown
// runs as Off does (cable_real: the physical cable's e-marker when one was read, else 3 A / 20 V) under the id "refused", so the result
// says why. A source already attached has read the cable (or not) before this: a warm START (start_waiting) re-attaches through the Ra
// mode, so the source's next look is the presented cable; start() alone cannot, and arming the Ra there would only detach the source.
// Off and refused with no cable read on this attach keep 0 / 0 (pdspec::Cable::unread): the cable rules read notes; 3 A assumes 3 A / 20 V.
void PdSpecSession::cable_real(std::uint8_t id) {
    const auto& p = fusb302::physical_cable();
    cable_id_ = id;
    const bool guess = id == sc::kCable3A;
    cable_ma50_ = guess ? 60 : 0; cable_v_ = guess ? 20 : 0;
    if (p.observed) {
        cable_ma50_ = static_cast<std::uint8_t>(std::min<unsigned>(p.max_ma / 50, 255));
        cable_v_ = static_cast<std::uint8_t>(std::min<unsigned>(p.max_mv / 1000, 255));
    }
    cable_cls_ = cable_ma50_ * 50u > report_card::kClampMa ? report_card::kClsFiveA : report_card::kClsPlain;
    if (p.observed) K2LOG("[PDSPEC] cable: e-marker read on this attach, %u mA %u V\n", unsigned(p.max_ma), unsigned(p.max_mv));
    else K2LOG("[PDSPEC] cable: none read on this attach%s\n", guess ? K2_P(", 3 A / 20 V assumed") : K2_P(", cable rules are notes"));
}
void PdSpecSession::present_cable(bool may_detach) {
    if (cable_own_ && cable_id_) return;   // the cold START armed it before the Rd went on
    const std::uint8_t pick = this->pick();
    if (pick == sc::kPickOff || pick == sc::kPick3A) { cable_real(pick == sc::kPickOff ? sc::kCableOff : sc::kCable3A); return; }
    ctcable::Choice c{ctcable::Kind::Builtin, 0};
    if (pick == sc::kPick5A) c.seq = 0;
    else if (pick == sc::kPickEpr) c.seq = 1;
    else if (pick >= sc::kPickSaved) c = {ctcable::Kind::Saved, static_cast<std::uint16_t>(pick - sc::kPickSaved)};
    else c.seq = static_cast<std::uint16_t>(pick - sc::kPickBuiltin);
    if (!ctcable::valid(c) || (!may_detach && !fusb302::ra_active())) {
        K2LOG("[PDSPEC] cable not presented: %s\n", ctcable::valid(c) ? K2_P("source attached") : K2_P("no such cable"));
        cable_why_ = kCableWhyNotShown;
        cable_real(sc::kCableRefused);
        return;
    }
    ctcable::Facts f{};
    char name[emlib::kNameMax + 1] = {};
    bool already = false, ra_ok = false;
    const auto r = ctx_.cables.present(c, f, name, already, ra_ok);
    if (r != CableIdentityList::ArmErr::Ok || !ra_ok) {
        K2LOG("[PDSPEC] cable not presented: %u\n", unsigned(ra_ok ? unsigned(r) : 9u));
        const emkra::Refuse ra = fusb302::ra_refusal();
        cable_why_ = ra_ok || ra == emkra::Refuse::None ? kCableWhyNotShown : static_cast<std::uint8_t>(ra);
        cable_real(sc::kCableRefused);
        return;
    }
    cable_own_ = !already;
    cable_why_ = 0;
    cable_shown_ = true;
    cable_req0_ = emk_spoof::requests();
    fusb302::ra_run_own();   // the Ra mode survives the run's Hard Reset and re-attach (the twin does the same)
    cable_id_ = pick == sc::kPick5A ? sc::kCable5A : pick == sc::kPickEpr ? sc::kCableEpr : sc::kCableVendor;
    cable_ma50_ = static_cast<std::uint8_t>(std::min<unsigned>(f.max_ma / 50, 255));
    cable_v_ = static_cast<std::uint8_t>(std::min<unsigned>(f.max_mv / 1000, 255));
    cable_cls_ = c.kind == ctcable::Kind::Builtin && c.seq == 2 ? report_card::kClsXiaomi
               : c.kind == ctcable::Kind::Builtin && c.seq == 4 ? report_card::kClsOnePlus
               : cable_ma50_ * 50u > report_card::kClampMa ? report_card::kClsFiveA : report_card::kClsPlain;
}
// The run's own claims on the line go: the Ra mode it owned and the spoof it armed, the run ownership of one the user armed, and the
// forced attach line the Ra mode set (ra_set(false) leaves it, as the charger test's end frees it too): left on CC2 a charger
// replugged the other way round, or on another port, never attached until a reboot (hardware 2026-11-29).
void PdSpecSession::drop_cable() {
    const bool read = cable_shown_ && emk_spoof::requests() != cable_req0_;   // the charger asked the presented cable
    cable_shown_ = false;
    if (spoofed()) fusb302::ra_run_release();
    if (cable_own_) {
        fusb302::ra_set(false);
        ctx_.cables.disarm();
    }
    if (spoofed() && !fusb302::ra_active()) fusb302::set_force_line(0);
    cable_own_ = false;
    if (read && !waiting_) forget_cable();
}
// A charger keeps the cable it read until it reads one again: after an EPR run every attach and re-read got 20 V 3.25 A and PPS 4.5 A,
// until a detach (mixed soak 2026-12-10, UGREEN 65W). So the run's end detaches it (Ra off, path open) and the shared gap's plain attach
// (dark_gap_poll) is its next look: the K2's own state. An inline or charger-powered K2 cannot detach (cc_detach refuses): it says so.
void PdSpecSession::forget_cable() {
    if (!fusb302::cc_detach()) {
        K2LOG("[PDSPEC] end: no detach (inline or charger-powered), the charger keeps the presented cable until a replug\n");
        return;
    }
    fusb302::rd_for_run_pause();
    gap_.arm();
    forget_ = true;
    K2LOG("[PDSPEC] end: charger read the presented cable, K2 detaches it for a plain re-attach\n");
}

// The capture: a fresh recording, triggered at once with the step's own post window, so it freezes on its own once the window is
// over. A capture nobody waits for (frozen and never kept, or already stored) is taken over, and inside the charger test so is the
// recording an earlier row left armed: both would hold the recorder for the whole run (hardware 2026-11-17: every Deep-run
// transition lost its capture). Refused (no capture: the engine falls back to the sink's stamps and live polling) while a kept
// capture waits for its write or another tool records.
bool PdSpecSession::capture_start(std::uint32_t post_us) {
    capture_stop();
    transcap::release_unkept();
    if (transcap::active()) return false;
    if (transcap::arm() != transcap::ArmResult::Ok) return false;
    captured_ = true;
    if (!transcap::trigger(transcap::Reason::Manual, post_us)) { capture_stop(); return false; }
    return true;
}

bool PdSpecSession::capture_frozen() { return captured_ && transcap::frozen() != nullptr; }

sc::LoopStall PdSpecSession::loop_stall() {
    const stage::Peak p = stage::meter.run_worst();
    return {p.us, static_cast<std::uint8_t>(p.id)};
}
void PdSpecSession::loop_stall_reset() { stage::meter.run_reset(); }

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

// A frozen capture stays readable (the web reads each step's curve) until the next arm; one still recording is dropped, or the next
// capture_start would find the recorder busy.
void PdSpecSession::capture_stop() {
    if (!captured_) return;
    captured_ = false;
    if (!transcap::frozen()) transcap::disarm();
}

void PdSpecSession::capture_label(std::uint8_t pos, std::uint16_t mv, std::size_t row, bool pass) {
    const auto step = static_cast<std::uint16_t>((pass ? transcap::kTagPass : 0u) | (row & 0x7FFFu));
    transcap::label(transcap::Tool::PdSpec, run_id_, step, pos, mv);
}

// ---- reporting hooks -----------------------------------------------------------------------------------------------------------------

void PdSpecSession::on_item(sc::Family f, std::uint8_t idx, std::uint8_t total) {
    if (id_.vid == 0) note_identity(false);   // the run's own Source_Cap_Extended read has landed by the first item
    K2LOG("[PDSPEC] item %s %u/%u\n", sc::family_name(f), unsigned(idx) + 1, unsigned(total));
}

void PdSpecSession::on_note(const char* why) { K2LOG("[PDSPEC] note %s\n", why); }
// A level watched longer (Engine::hold_poll): which, how far it spread, how long it took. The stable check's evidence in the log.
void PdSpecSession::on_hold(std::uint8_t pos, std::uint16_t mv, std::int32_t spread_mv, std::uint32_t ms) {
    K2LOG("[PDSPEC] hold APDO %u %u mV: spread %d mV in %u ms\n", unsigned(pos), unsigned(mv), int(spread_mv), unsigned(ms));
}

// A pass's shape (Engine::judge_pass): the step and gain checks' evidence (the record keeps the worst only).
void PdSpecSession::on_shape(std::uint8_t pos, std::uint8_t cls, std::int32_t res_mv, std::uint16_t flat, std::int32_t jump_mv, std::int32_t gain_e4,
                             std::int32_t offset_mv) {
    K2LOG("[PDSPEC] shape APDO %u c%u: res %d mV, flat %u then %d mV, gain %d e-4, offset %d mV\n", unsigned(pos), unsigned(cls), int(res_mv),
          unsigned(flat), int(jump_mv), int(gain_e4), int(offset_mv));
}
// The toggle map (Engine::toggles): one line per window at its APDO's end. The carrier of the map today (ROADMAP "Toggle map").
void PdSpecSession::on_toggle(const sc::Toggle& t) {
    K2LOG("[PDSPEC] toggle APDO %u %u-%u mV at %u: %d mV, trend %d, %s, %u of %u looks\n", unsigned(t.pos), unsigned(t.lo_mv), unsigned(t.hi_mv),
          unsigned(t.at_mv), int(t.size_mv), int(t.trend_mv), sc::toggle_phase_name(t.phase), unsigned(t.seen), unsigned(t.looks));
}
// The levels whose step window spread in doubt after the pass's holds ran out: P25 took them as settling (no spread hit).
void PdSpecSession::on_unheld(std::uint8_t pos, std::uint16_t n) {
    K2LOG("[PDSPEC] toggle APDO %u: %u levels in doubt not held, spread not judged\n", unsigned(pos), unsigned(n));
}
// P55's up/down span: the requests whose level on the way down differs from the way up, named by the leg that landed high (down
// minus up > 0: the down leg).
void PdSpecSession::on_span(const sc::UdSpan& u) {
    K2LOG("[PDSPEC] up/down APDO %u %u-%u mV: %s leg %d mV high, %u levels\n", unsigned(u.pos), unsigned(u.lo_mv), unsigned(u.hi_mv),
          u.worst_mv < 0 ? K2_P("up") : K2_P("down"), std::abs(int(u.worst_mv)), unsigned(u.n));
}
void PdSpecSession::on_hit(bool updown, std::uint8_t pos, std::int32_t req_mv, std::int32_t size_mv, bool kept) {
    const char* full = kept ? "" : K2_P(", list full");
    if (updown)
        K2LOG("[PDSPEC] up/down hit APDO %u %d mV: %s leg %d mV high%s\n", unsigned(pos), int(req_mv), size_mv < 0 ? K2_P("up") : K2_P("down"),
              int(size_mv < 0 ? -size_mv : size_mv), full);
    else
        K2LOG("[PDSPEC] toggle hit APDO %u %d mV: %d mV%s\n", unsigned(pos), int(req_mv), int(size_mv), full);
}
void PdSpecSession::on_resume(std::uint8_t pos, std::uint16_t mv, std::uint8_t n) {
    K2LOG("[PDSPEC] reset at PDO %u %u mV: resume %u\n", unsigned(pos), unsigned(mv), unsigned(n));
}

void PdSpecSession::on_caps(sc::CapsEv, pd::CapsFault why, std::uint8_t pos) {
    K2LOG("[PDSPEC] caps refused: %s pdo=%u\n", pd::caps_fault_name(why), unsigned(pos));
}

// The first window is the start's: the list it settled on is the one the run plans and judges, so the card is keyed on it, not on the list
// on the wire at start_run (a charger that adds its AVS ~0.4 s after the attach sent a shorter list first: hardware 2026-12-09, UGREEN 65W,
// the section went to a new card made from that list and the run file was refused there).
void PdSpecSession::on_settle(std::uint8_t lists, std::uint16_t ms) {
    K2LOG("[PDSPEC] caps settle: %u lists, %u ms\n", unsigned(lists), unsigned(ms));
    if (keyed_) return;
    keyed_ = true;
    const std::uint32_t fp0 = id_.fp;
    note_identity(true);
    if (id_.fp != fp0) K2LOG("[PDSPEC] card key: settled list fp=%08x (start fp=%08x)\n", unsigned(id_.fp), unsigned(fp0));
}

namespace {
constinit PdSpecSession::RunRow g_rows[PdSpecSession::kRunRows] = {};
}
const PdSpecSession::RunRow& PdSpecSession::run_row(int i) const { return g_rows[static_cast<std::size_t>(i)]; }
std::uint16_t PdSpecSession::run_card(int i) const { return i + 1 == n_rows_ ? saved_card() : g_rows[static_cast<std::size_t>(i)].card; }
void PdSpecSession::row_card() { if (n_rows_) g_rows[n_rows_ - 1].card = saved_card(); }

std::uint16_t PdSpecSession::saved_card() const {
    return save_ == Save::Saved || save_ == Save::Summary || save_ == Save::Partial || save_ == Save::Same ? card_no_ : 0;
}

// The finished run's row for the list-of-runs page: its list's best offer, the score and the failed checks.
void PdSpecSession::note_run_row(const sc::Engine& e, sc::Stop why) {
    RunRow r;
    r.id = e.list_id_run();
    r.score = e.score();
    for (std::size_t k = 0; k < sc::kChecks; ++k) r.fails = static_cast<std::uint16_t>(r.fails + (sc::verdict(static_cast<sc::Check>(k), e.agg()[k]) == sc::Verdict::Fail));
    std::uint32_t best = 0;
    for (std::size_t i = 0; i < 7; ++i) {
        const pd::Pdo p = pd::decode_pdo(e.list_words()[i]);
        if (p.type == pd::PdoType::Fixed && p.max_mv >= best) { best = p.max_mv; r.v = static_cast<std::uint8_t>(p.max_mv / 1000u); r.a50 = static_cast<std::uint8_t>(std::min<unsigned>(p.max_ma / 50u, 255u)); }
        if (p.type == pd::PdoType::Pps) r.flags |= kRowPps;
        if (p.type == pd::PdoType::Avs) r.flags |= kRowAvs;
    }
    r.stop = static_cast<std::uint8_t>(why);
    r.pass = unl_on_ ? unl_pass_ : 0;
    if (e.same_as()) {
        r.flags |= kRowSame;
        for (int i = 0; i < n_rows_; ++i) if (g_rows[i].id == e.same_id() && !(g_rows[i].flags & kRowSame)) { r.ref = static_cast<std::uint8_t>(i + 1); break; }
    }
    if (n_rows_ < kRunRows) ++n_rows_;
    g_rows[n_rows_ - 1] = r;   // a full table keeps the newest last: it is the run in RAM
}

void PdSpecSession::on_finish(sc::Stop why) {
    const sc::Engine& e = *engine_;
    note_run_row(e, why);
    // The checks, the programmable passes and the caps note are in the blob only (`k2_remote pd-spec result`, report.txt): no log line
    // per check, for the flash budget of the K2_PDSPEC build.
    K2LOG("[PDSPEC] finish %s score=%u elapsed_ms=%u restore=%s\n", sc::stop_name(why), unsigned(e.score()),
          unsigned(e.elapsed_ms(0)), e.release_unconfirmed() ? K2_P("unconfirmed") : "5V");
    if (why == sc::Stop::Overvoltage) {   // which guard fired (a hardware stop before the Hard Reset family was never reproduced)
        const sc::OvWhere& o = e.ov_where();
        K2LOG("[PDSPEC] overV site=%u ph=%u vbus=%u limit=%u cable=%u\n", unsigned(o.site), unsigned(o.phase), unsigned(o.vbus_mv),
              unsigned(o.limit_mv), unsigned(cable_id_));
    }
    if (const sc::CapsChange* c = e.caps_change()) {   // the list the run stood on moved (the old and the new are in the result blob)
        K2LOG("[PDSPEC] caps changed: %s pdo=%u fault=%s at_ms=%u\n", sc::chg_name(c->why), unsigned(c->pos),
              pd::caps_fault_name(static_cast<pd::CapsFault>(c->fault)), unsigned(c->at_ms));
    }
    // A K2 whose main loop stalled (host traffic reading cards, a flash write) delays its own reads: the run says so, and how many
    // timings it left unjudged for it (the result's timers word 7).
    if (const sc::Timers& t = e.timers(); t.stall_ms * 1000u >= stage::kStallUs || t.suspect)
        K2LOG("[PDSPEC] K2 loop stalled %u ms (%s): %u timings suspect, not judged\n", unsigned(t.stall_ms),
              stage::name(static_cast<stage::Id>(t.stall_stage)), unsigned(t.suspect));
    if (id_.vid == 0) note_identity(false);
    const bool same = e.same_as();   // a presentation whose list an earlier one judged: nothing was measured, nothing is saved
    if (why == sc::Stop::Done && !same) judged_.mark_ran(e.list_id_run());
    save_ = why == sc::Stop::Done && !same ? Save::Pending : Save::None;
    if (same) K2LOG("[PDSPEC] presentation %u: same list as list %d, skipped\n", unsigned(unl_pass_ + 1), judged_.list_no(e.same_id()));
    else if (why != sc::Stop::Done) K2LOG("[PDSPEC] not saved: only a finished run is saved, this one stopped (%s)\n", sc::stop_name(why));
    card_in_ = false;
    run_full_ = false;
    save_t_ = 0;   // the give-up clock starts at the first save try, on the poll's clock
    if (save_ == Save::Pending) {   // the save's inputs that would move between its passes
        save_cx_ = report_card::hw::context();
        prov_now(save_prov_);
        save_passes_ = 0;
        v6_said_ = false;
        stage::meter.spec_reset();
    }
    capture_stop();
    rd_off(false);   // the engine already put the Rd back; this only closes a gap the session still thinks open
    if (e.continues()) {   // the list changed under the run: it is a finished segment, saved as its own run; the line stays for the next
        seg_next_ = true;
        K2LOG("[PDSPEC] list changed (%s, act=%u): this run is saved, the next goes on the new list\n", sc::chg_name(e.caps_change()->why), unsigned(e.seg().act));
        return;
    }
    // Every end of a run comes through here, after the 5 V release. The run gives the line back the way the charger test does: the
    // sleeping-port wake may act again, and the run's Rd goes off (sink_release keeps the 5 V contract for its linger first).
    fusb302::set_run_owner(false);
    fusb302::rd_for_run(false);
    drop_cable();
    if (unl_on_) {   // the next presentation follows the save; a stopped run ends the sequence, what the earlier passes saved stays
        if (why == sc::Stop::Done && unl_pass_ + 1 < kUnlPasses) unl_next_ = true;
        else if (why != sc::Stop::Done) K2LOG("[PDSPEC] presentations end at %u: the run stopped (%s)\n", unsigned(unl_pass_ + 1), sc::stop_name(why));
    }
}

// ---- start, cancel, tick ---------------------------------------------------------------------------------------------------------------

sc::StartResult PdSpecSession::start(std::uint16_t families, std::uint32_t now_ms, std::uint8_t opts) {
    if (!running()) { chained_ = false; chain_pick_ = 0; chain_card_ = 0; judged_.reset(); n_rows_ = 0; seg_next_ = false; unl_reset(); unl_on_ = (opts & sc::kOptUnlocks) != 0; }
    return run_now(families, now_ms, opts);
}
sc::StartResult PdSpecSession::run_now(std::uint16_t families, std::uint32_t now_ms, std::uint8_t opts) {
    const sc::StartResult r = start_run(families, now_ms, static_cast<std::uint8_t>(opts & (sc::kOptFull20 | sc::kOptPhone)));
    if (r != sc::StartResult::Ok) unl_reset();
    last_start_ = static_cast<std::uint8_t>(r);
    return r;
}

// The tool's START: a cold charger needs the K2's Rd before it turns VBUS on, so START presents it and waits (the charger test's
// Waiting, poll() carries it); a charger that is up, or anything that refuses, is start() at once. A charger already attached with a
// spoof picked is re-attached as a fresh plug through the same wait: the Ra mode detaches it, the Rd then stays really off for the shared
// gap (VBUS may drop: the K2 is host-powered), and the Rd back is what the source reads the presented cable after (hardware 2026-11-29: a
// zero-length Rd-off, the old blink, was never a detach to UGREEN, the Xiaomi bank and OnePlus). A K2 the charger powers cannot do that
// (it would go dark), and a Ra mode that refuses leaves the cable unknown: both are start() as before.
sc::StartResult PdSpecSession::start_waiting(std::uint16_t families, std::uint32_t now_ms, std::uint8_t opts) {
    if (!warn_hold_ && !waiting_ && !vid_hold_ && !running() && !unl_next_) {
        chained_ = false; chain_pick_ = 0; chain_card_ = 0; judged_.reset(); n_rows_ = 0; seg_next_ = false;
        unl_reset();
        unl_on_ = (opts & sc::kOptUnlocks) != 0;
    }
    const sc::StartResult r = wait_start(families, now_ms, static_cast<std::uint8_t>(opts & ~sc::kOptUnlocks));
    if (r != sc::StartResult::Ok) unl_reset();
    return r;
}
sc::StartResult PdSpecSession::wait_start(std::uint16_t families, std::uint32_t now_ms, std::uint8_t opts) {
    if (warn_hold_) {   // a START that finds the list warning up confirms past it, as the page's "Start anyway"
        list_continue(now_ms);
        return sc::StartResult::Ok;
    }
    if (waiting_ || vid_hold_) return sc::StartResult::Running;
    vid_read_ = 0;
    reattach_ = false;
    cable_why_ = 0;
    {   // a source that never offered PD (a USB-A port, a plain Type-C Rp): a Hard Reset cannot make it ask the cable (hardware 2026-12-13)
        const pd::Link& l = ctx_.ui->link();
        wait_no_pd_ = !fusb302::caps().valid && l.pd_verdict() == pd::PdVerdict::None && l.pd_none_why() == pd::PdNoneWhy::SourceNeverOffered;
    }
    const bool free = !running() && ctx_.pm_online && !ctx_.inline_mode && !self_supplied() && !foreign_busy();
    const bool cold = free && !fusb302::caps().valid && !fusb302::rd_for_run_on() && pd::start_needs_rd(ctx_.inline_mode, ctx_.vbus_fast_mv, ctx_.vbus_pulse.active());
    // A chained START right after the charger test let go of the line (Rd off at Done): VBUS still decays from 5 V and a last legacy unit
    // left no caps (hardware 2026-12-09, Baseus 140W after QC3+: refused NoCaps at once). Not a live PD line: the line settles over the
    // Rd-off gap, then the wait below presents the Rd as for a cold charger (no cable shown: no Ra, no spoof, no re-attach).
    const bool plain = this->pick() == sc::kPickOff || this->pick() == sc::kPick3A;   // a spoof pick keeps the warm re-attach below
    const bool settle = chained_ && plain && free && !cold && !fusb302::caps().valid && !fusb302::rd_for_run_on();
    if (settle) {
        present_cable(true);   // Off / 3A: the real cable's id, nothing armed
    } else if (!cold) {
        const std::uint8_t pick = this->pick();
        if (!free || pick == sc::kPickOff || pick == sc::kPick3A) {
            const auto& p = fusb302::physical_cable();   // the class the run's card will carry (cable_real's)
            const bool five = (p.observed ? p.max_ma : 3000u) > report_card::kClampMa;
            const std::uint8_t cls = five ? report_card::kClsFiveA : report_card::kClsPlain;
            if (free && vid_poll(now_ms)) {   // the VID first (the list check and the card know the charger by it): vid_hold_poll goes on
                vid_hold_ = true; vid_cls_ = cls; wait_families_ = families; wait_opts_ = opts; last_start_ = 0;
                fusb302::set_run_owner(true);
                return sc::StartResult::Ok;
            }
            return list_hold(cls, families, opts, false) ? sc::StartResult::Ok : run_now(families, now_ms, opts);
        }
        present_cable(true);
        // A contract the K2 does not hold itself (`pd attach`, a lab hold) or a re-read keeps the Ra off: the K2 detaches the charger
        // (Rd off, it drops to 0 V), then arms the Ra and the spoof on the open line, and the wait below attaches it fresh.
        const auto why = static_cast<emkra::Refuse>(cable_why_);
        const bool detached = !spoofed() && (why == emkra::Refuse::Contract || why == emkra::Refuse::Busy) && fusb302::cc_detach();
        if (detached) {
            K2LOG("[PDSPEC] warm start: %s, K2 detaches to present the cable\n", emkra::refuse_name(why));
            present_cable(true);
        }
        if (!spoofed()) return refuse_cable(detached);   // never a silent run without the picked cable
        reattach_ = true;   // the Ra's own detach or the one above: either way the charger is attached fresh
        ctx_.toast.show(FooterTone::Info, kReattachToast, now_ms);
    } else {
        // Nothing supplies VBUS yet, so nobody has asked the cable: read its e-marker before the Rd goes on (not while an Rp is on the wire).
        if (pd::start_scan_wanted(ctx_.vbus_fast_mv, fusb302::rp_on_line(), ctx_.vbus_pulse.active())) fusb302::read_emarker(false, pd::EmarkerMode::Vconn);
        present_cable(true);   // the spoof and the Ra mode go on before the Rd: the source's first look at the cable is the presented one
    }
    const bool warm = !cold;   // the Ra mode just detached a live source
    if (warm) {
        fusb302::rd_for_run_pause();   // the Rd is off for real (the Ra mode and the run ownership stay), the gap below is its length
        if (settle) K2LOG("[PDSPEC] chained start: line settles, Rd off %u ms (VBUS %d mV)\n", unsigned(pd::kRdOffGapMs), int(ctx_.vbus_fast_mv));
        else K2LOG("[PDSPEC] warm start: Ra + spoof armed, Rd off %u ms (VBUS %d mV)\n", unsigned(pd::kRdOffGapMs), int(ctx_.vbus_fast_mv));
    } else if (!fusb302::rd_for_run(true)) {
        drop_cable(); last_start_ = static_cast<std::uint8_t>(sc::StartResult::Inline); return sc::StartResult::Inline;
    }
    gap_.cancel();   // a give-up's pending re-attach is over: this START owns the line
    forget_ = false;
    fresh_ = {};
    if (warm) wait_.begin_gapped(now_ms, gap_); else wait_.begin(now_ms);   // (the first attach scan is due at once)
    wait_t0_ = now_ms;
    wait_woken_ = wait_hr_ = false;
    wake_ = settle ? Wake::Settle : warm ? Wake::Warm : Wake::None;   // the settle presents no cable: no cable check after the gap
    wait_warm_ = warm;   // a source the K2 took off its Rd stays dark for some (power banks) until woken: the wake below
    wait_total_ = warm ? pd::kRdOffGapMs : pd::start_vbus_wait_ms(fusb302::caps().active_cc != 0);
    wait_families_ = families;
    wait_opts_ = opts;
    waiting_ = true;
    last_start_ = 0;
    fusb302::set_run_owner(true);
    return sc::StartResult::Ok;
}

void PdSpecSession::wait_abort() {
    if (vid_hold_) { vid_hold_ = false; fusb302::set_run_owner(false); return; }   // nothing was taken but the owner
    if (!waiting_) return;
    unl_reset();   // a presentation that never started ends the sequence
    waiting_ = false;
    wake_ = Wake::None;
    wait_.end();
    wait_release();   // BACK after the blink: the source the K2 took dark is not left dark either
}
void PdSpecSession::wait_release() {
    fusb302::set_run_owner(false);
    fusb302::rd_for_run(false);
    drop_cable();
    reattach_if_dark();
}

// The list the charger offers against its card's last (same stable id and cable class `cls`): a difference holds the START (no Rd, spoof or
// run owner is given up; an after-wait hold keeps the Rd and the owner the wait took) until list_continue() / list_abort() (the page's keys, or a
// remote START). The wording and the page are the charger test's.
std::uint32_t PdSpecSession::saved_run_fp(std::uint16_t no) {
    std::array<std::uint8_t, sc::kBlobHeader> h{};
    if (report_card::hw::run_read(no, 0, h) != h.size() || std::memcmp(h.data(), "PSC3", 4) != 0) return 0;
    std::array<std::uint8_t, sc::kFpBytes> f{};
    if (report_card::hw::run_read(no, sc::blob_len(h[6], h[7], h[23] == 1) - sc::kFpBytes, f) != f.size()) return 0;   // older blobs: no fp
    return std::uint32_t(f[0]) | std::uint32_t(f[1]) << 8 | std::uint32_t(f[2]) << 16 | std::uint32_t(f[3]) << 24;
}

bool PdSpecSession::list_hold(std::uint8_t cls, std::uint16_t families, std::uint8_t opts, bool after_wait) {
    bool apdos_only = false;
    if (!live_list_changed(cls, warn_, &apdos_only)) return false;
    // The chain starts on the list the charger test's run left asked on a held contract; a charger that lists more APDOs when asked than
    // at its attach (pattern extra-apdo-on-get-source-cap, OnePlus 120W 2026-12-16) is still the card's charger: the run goes on.
    if (chained_ && apdos_only) {
        K2LOG("[CT] then PD Spec: the list adds APDOs only (%uW now, %uW on the card), run goes on\n", unsigned(warn_.now_w), unsigned(warn_.last_w));
        return false;
    }
    {   // The charger's card keeps the charger test's list; its kept PD Spec run on this list is no change for this tool.
        const report_card::Identity id = live_card_identity();
        std::uint16_t no = 0;
        const std::uint32_t fp = report_card::hw::card_of(id, no) && no != 0 ? saved_run_fp(no) : 0;
        if (fp != 0 && (fp == id.fp || fp == id.fp_alt)) return false;
    }
    K2LOG("[PDSPEC] list changed since the card's last run: %uW now, %uW before\n", unsigned(warn_.now_w), unsigned(warn_.last_w));
    if (chained_) {   // nobody may be at the K2 to answer the warning: the chain ends here (the charger test's Results say so)
        K2LOG("[CT] then PD Spec cancelled: list changed\n");
        chained_ = false;
        chain_out_ = kChainCancelled;
        last_start_ = 0;
        if (after_wait) wait_release();
        else drop_cable();
        return true;
    }
    wait_families_ = families;
    wait_opts_ = opts;
    warn_hold_ = true;
    warn_wait_ = after_wait;
    last_start_ = 0;
    return true;
}
// Start anyway: the start the hold stopped (the caps are read again by it).
void PdSpecSession::list_continue(std::uint32_t now_ms) {
    if (!warn_hold_) return;
    warn_hold_ = false;
    const sc::StartResult r = run_now(wait_families_, now_ms, wait_opts_);
    if (r != sc::StartResult::Ok && warn_wait_) wait_refused();
}
// Cancel: nothing started; what the START took goes back (the cold wait's Rd, owner and spoof; a warm direct START took nothing).
void PdSpecSession::list_abort() {
    if (!warn_hold_) return;
    warn_hold_ = false;
    K2LOG("[PDSPEC] START cancelled at the list warning\n");
    if (warn_wait_) wait_release();
    else drop_cable();
}

// The warm re-attach took a live source dark and a wait that ended (gave up, BACK) never saw it come back: leave the K2 as `pd attach`
// leaves a dark port, one plain Rd and no Ra (the run's claims are already gone), so the source wakes. Rd off left both CCs at the
// source's Rp and the source dark (hardware 2026-11-28). The Rd is off already (the caller's rd_for_run(false)): the attach follows after
// the shared Rd-off gap (dark_gap_poll), as the plain wake and the retry do. A source that is back, a cold wait and a load (inline)
// change nothing.
void PdSpecSession::reattach_if_dark() {
    const bool dark = wait_warm_ && !ctx_.inline_mode && !fusb302::caps().valid && ctx_.vbus_fast_mv < pd::kStartVbusMv;
    wait_warm_ = false;
    if (forget_) return;   // drop_cable's detach owns the gap: its attach follows
    gap_.cancel();   // a retry's or a wake's gap ended with the wait
    if (dark) {
        fusb302::rd_for_run_pause();   // the Rd is off for real: the CC path opens for the gap, so the source sees the detach (not only a lost Rd)
        K2LOG("[PDSPEC] dark give-up: detach gap (VBUS %d mV)\n", int(ctx_.vbus_fast_mv));
        gap_.arm();
    }
}

// The gap of reattach_if_dark is over (poll, whatever page is open): the attach goes out unless the line has another owner by now (a
// START, the charger test, a twin wake, `pd attach`: any Rd on), a load latched, or the source came back by itself.
void PdSpecSession::dark_gap_poll(std::uint32_t now) {
    if (gap_.mid(now)) K2LOG("[PDSPEC] dark gap mid: VBUS %d mV\n", int(ctx_.vbus_fast_mv));
    if (!gap_.over(now)) return;
    gap_.cancel();
    const bool forget = forget_;
    forget_ = false;
    // The forget gap's attach goes out on a source still up too: it is what makes the charger read the cable again.
    const bool free = !ctx_.inline_mode && !fusb302::rd_for_run_on() && !fusb302::caps().valid && (forget || ctx_.vbus_fast_mv < pd::kStartVbusMv) &&
                      !ctx_.ui->charger_test_busy() && !ctx_.ui->pdstress_active();
    if (!free) return;
    if (forget) K2LOG("[PDSPEC] end gap over: plain Rd attach, no Ra (VBUS %d mV)\n", int(ctx_.vbus_fast_mv));
    else K2LOG("[PDSPEC] source left dark: plain Rd attach (VBUS %d mV)\n", int(ctx_.vbus_fast_mv));
    fusb302::unit_attach(false);
}

// The settle gap is over. The driver keeps the charger test's reading across the K2's own re-attaches (pd::EmarkKeep); when nothing carried
// over (past the bound, a detach the K2 did not make), the cable is read again on the dark line before the Rd, as a cold START does
// (hardware 2026-12-09: unread, the run judged a 5 A / 50 V cable as 3 A / 20 V). A line still up or with an Rp is not scanned.
void PdSpecSession::settle_read() {
    wake_ = Wake::None;
    if (fusb302::physical_cable().observed) { cable_real(cable_id_); return; }   // the driver kept the run's reading across its re-attach
    const bool rp = fusb302::rp_on_line();
    if (!pd::start_scan_wanted(ctx_.vbus_fast_mv, rp, ctx_.vbus_pulse.active())) {
        K2LOG("[PDSPEC] settle: no e-marker scan (VBUS %d mV, Rp %d)\n", int(ctx_.vbus_fast_mv), int(rp));
        return;
    }
    const bool found = fusb302::read_emarker(false, pd::EmarkerMode::Vconn);
    cable_real(cable_id_);   // Off / 3A keep their id; the limits are the cable's as read now
    K2LOG("[PDSPEC] settle: e-marker %s, cable %u mA %u V\n", found ? K2_P("found") : K2_P("no answer"), unsigned(cable_ma50_) * 50u, unsigned(cable_v_));
}
// The Ra detach left the source dark and the CC cycle did not wake it (a power bank, hardware 2026-11-29): wake it as `pd attach` does, no Ra,
// the Rd as a plain sink after a clean gap (the Ra stays off, the armed spoof stays armed). One plain wake per START.
void PdSpecSession::wake_plain(std::uint32_t now) {
    wait_woken_ = true;
    wait_.mark_retried();   // the wake is the wait's one retry
    K2LOG("[PDSPEC] wake plain (VBUS %d mV)\n", int(ctx_.vbus_fast_mv));
    fusb302::ra_set(false);
    fusb302::set_force_line(0);
    fusb302::rd_for_run_pause();
    wake_ = Wake::Gap;
    gap_.begin(now);
    wait_t0_ = now;
    wait_total_ = pd::kRdOffGapMs;
}

// The wait's clock again from `now`: a fresh VBUS wait, the attach scan due at once.
void PdSpecSession::wait_restart(std::uint32_t now) {
    wait_.restart(now);
    wait_t0_ = now;
    wait_total_ = pd::start_vbus_wait_ms(fusb302::caps().active_cc != 0);
}

// The cable could not be shown: the run goes on with the cable rules off and says why (id "refused"), as a refused Ra does at the START.
void PdSpecSession::cable_refused() {
    drop_cable();
    cable_real(sc::kCableRefused);
    cable_why_ = kCableWhyNotShown;
    wake_ = Wake::None;
    ctx_.toast.show(FooterTone::Caution, kNotAskedToast, systick::millis());
}

// A warm START whose cable cannot be presented is refused (the user rule: never a run that silently lost its cable). A charger the K2
// detached for it gets the plain attach back after the gap, as a dark give-up does.
sc::StartResult PdSpecSession::refuse_cable(bool detached) {
    const auto why = static_cast<emkra::Refuse>(cable_why_ <= std::uint8_t(emkra::Refuse::Line) ? cable_why_ : 0);
    K2LOG("[PDSPEC] start refused: cable not presented (%s)\n", why == emkra::Refuse::None ? K2_P("identity") : emkra::refuse_name(why));
    drop_cable();
    if (detached) {
        fusb302::rd_for_run_pause();
        gap_.arm();
    }
    ctx_.toast.show(FooterTone::Caution, emkra::spoof_not_shown(why), systick::millis());
    reattach_ = detached;   // status bit3: the charger was taken off its Rd for this START
    last_start_ = static_cast<std::uint8_t>(sc::StartResult::NoCable);
    return sc::StartResult::NoCable;
}

// The source is back at 5 V after the plain wake and has not seen the presented cable: arm the Ra on the attached source (a detach would
// darken it again) and send a Hard Reset, after which a source asks the cable again (SOP' Discover Identity).
bool PdSpecSession::cable_rearm(std::uint32_t now) {
    // A source that never offered PD before this START and sent no caps since has no PD stack to restart: the Hard Reset would bring no
    // cable read, and it is a PD message into a non-PD port. A PD source that kept its contract over the gap (a bank, its caps seen
    // before START) still gets it.
    if (wait_no_pd_ && !fusb302::caps().valid) {
        K2LOG("[PDSPEC] hr for cable skipped: source never offered PD\n");
        return false;
    }
    // The Ra already on (the warm START armed it; the source never saw the detach and the K2 has no caps) needs no contract; arming it on an
    // attached source does.
    if (!fusb302::ra_active() && (!fusb302::caps().valid || !fusb302::ra_set_attached())) {
        K2LOG("[PDSPEC] ra rearm refused: %s\n", fusb302::caps().valid ? emkra::refuse_name(fusb302::ra_refusal()) : K2_P("no caps"));
        return false;
    }
    K2LOG("[PDSPEC] ra rearm\n");
    fusb302::ra_run_own();   // the Ra mode survives the Hard Reset and the re-attach
    wake_req0_ = emk_spoof::requests();
    if (!fusb302::sink_hard_reset(false)) {
        K2LOG("[PDSPEC] hr for cable refused\n");
        return false;
    }
    K2LOG("[PDSPEC] hr for cable\n");
    wait_hr_ = true;
    wake_ = Wake::Cable;
    wait_pause_until_ = now + pd::kStartCableReadMs;
    wait_t0_ = now;
    wait_total_ = pd::kStartCableReadMs;
    return true;
}

// The Hard Reset's window: the spoof answered a SOP' request = the source read the cable; none in the window = it did not (the run goes
// on with the cable refused). Either ends the window and the VBUS wait starts over (the source cycles its output around the Hard Reset).
bool PdSpecSession::cable_read_poll(std::uint32_t now) {
    if (emk_spoof::requests() > wake_req0_) {
        K2LOG("[PDSPEC] cable read ok\n");
    } else if (static_cast<std::int32_t>(now - wait_pause_until_) >= 0) {
        K2LOG("[PDSPEC] cable not read\n");
        cable_refused();
    } else {
        return false;
    }
    wake_ = Wake::None;
    wait_restart(now);
    return true;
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
        if (wake_ == Wake::Gap) {     // the plain wake's gap: the source sees a clean detach, then the Rd as `pd attach` presents it
            if (gap_.mid(now)) K2LOG("[PDSPEC] wake gap mid: VBUS %d mV\n", int(ctx_.vbus_fast_mv));
            if (!gap_.over(now)) return;
            gap_.cancel();
            K2LOG("[PDSPEC] wake gap over: Rd on (VBUS %d mV)\n", int(ctx_.vbus_fast_mv));
            fusb302::unit_attach(false);
            wake_ = spoofed() ? Wake::Plain : Wake::None;   // Plain re-arms the presented cable at 5 V; a chained Off settle presents none
            wait_restart(now);
            return;
        }
        if (wake_ == Wake::Cable && !cable_read_poll(now)) return;
        if (wait_.paused()) {         // the retry's Rd-off gap: the source sees a clean detach
            if (gap_.mid(now)) K2LOG("[PDSPEC] gap mid: VBUS %d mV\n", int(ctx_.vbus_fast_mv));
            if (!wait_.gap_over(now, gap_)) return;
            const std::uint32_t asked0 = emk_spoof::requests();   // before the Rd: what the source asks from now on counts
            if (wake_ == Wake::Settle) settle_read();
            if (fusb302::rd_for_run(true)) {
                wait_restart(now);
                if (wake_ == Wake::Warm) {   // the emulated plug is done: the source sees the Rd and has kStartCableReadMs to ask the cable
                    wake_ = Wake::Check;
                    wake_req0_ = asked0;
                    wait_pause_until_ = now + pd::kStartCableReadMs;
                    K2LOG("[PDSPEC] warm gap over: Rd on (VBUS %d mV)\n", int(ctx_.vbus_fast_mv));
                }
            }
        }
        if (wait_.state() == State::Waiting) {
            if (wait_.scan_due(now)) fusb302::attach_scan();
            const auto& caps = fusb302::caps();
            st = wait_.update(now, ctx_.vbus_fast_mv, caps.active_cc != 0, caps.valid, request_pending());
            // The warm re-attach switched the source off and it does not come back by itself (a power bank, hardware 2026-11-29: not for the
            // CC cycle with the Ra armed, not for an immediate plain Rd): one plain wake, then the Ra and a Hard Reset show it the cable.
            if (st == State::Waiting && wait_warm_ && !wait_woken_ && ctx_.vbus_fast_mv < pd::kStartVbusMv && !caps.valid &&
                now - wait_t0_ >= pd::kStartWakeAfterMs) {
                wake_plain(now);
                return;
            }
            if (wait_.retry_due()) {   // a charger that reset right after the Rd gets one more attach
                fusb302::rd_for_run_pause();
                wait_.pause(now, gap_);
                return;
            }
        } else {
            st = wait_.state();
        }
        // Ready is latched: the tick that saw it and the ones after it both come here.
        if (st == State::Ready && wake_ == Wake::Plain) {   // back at 5 V: the cable has still not been asked
            if (cable_rearm(now)) return;
            cable_refused();
        } else if (st == State::Ready && wake_ == Wake::Check) {
            // The source is back at 5 V after the real gap: the run starts once its SOP' request reached the spoof. None in the window =
            // it did not read the cable: the Ra stays armed and one Hard Reset makes it start over and ask (the fallback; one per START).
            if (emk_spoof::requests() > wake_req0_) {
                K2LOG("[PDSPEC] cable asked\n");
                wake_ = Wake::None;
            } else if (static_cast<std::int32_t>(now - wait_pause_until_) < 0) {
                return;
            } else {
                K2LOG("[PDSPEC] cable not asked: VBUS %d mV%s\n", int(ctx_.vbus_fast_mv), fusb302::caps().valid ? "" : K2_P(", no caps"));
                wake_ = Wake::None;
                if (!wait_hr_ && cable_rearm(now)) return;
                cable_refused();
            }
        }
        if (st == State::Waiting) return;
        // The source read the presented cable: a cable-gated list answers only a later Get_Source_Cap (OnePlus 120W, 2026-12-12), asked
        // before the list check and the plan.
        if (st == State::Ready && fresh_poll(now)) return;
        if (st == State::Ready && vid_poll(now)) return;   // after the re-attach (it forgets the identity) and the list ask
    }
    waiting_ = false;
    wake_ = Wake::None;
    power::restart_average();   // the averaged reading lags a VBUS step by ~2.5 s: the run's checks would read the old one
    const bool up = st == State::Ready;
    K2LOG("[PDSPEC] wait over: VBUS %d mV (%s)\n", int(ctx_.vbus_fast_mv), up ? "up" : st == State::Idle ? K2_P("inline") : K2_P("timeout"));
    if (up && list_hold(cable_cls_, wait_families_, wait_opts_, true)) return;   // the caps are in: say what changed before the run takes its slot
    const sc::StartResult r = up ? run_now(wait_families_, now, wait_opts_) : st == State::Idle ? sc::StartResult::Inline : sc::StartResult::NoCaps;
    last_start_ = static_cast<std::uint8_t>(r);
    if (r != sc::StartResult::Ok) {
        if (chained_) { chained_ = false; chain_out_ = kChainRefused; }   // no run: status bit0 off, the chain says refused
        wait_refused();
    }
}
bool PdSpecSession::vid_poll(std::uint32_t now) {
    if (vid_read_ == 2) return false;
    if (vid_read_ == 1) {
        if (vid_read_busy(now - vid_t0_)) return true;
        vid_read_ = 2;
        K2LOG("[PDSPEC] VID read: 0x%04X (%u ms)\n", unsigned(live_card_identity().vid), unsigned(now - vid_t0_));
        return false;
    }
    vid_read_ = 2;
    const VidRead g = vid_read_start();
    if (g == VidRead::Refused) K2LOG("[PDSPEC] VID read refused\n");
    if (g != VidRead::Started) return false;
    vid_read_ = 1;
    vid_t0_ = now;
    return true;
}
void PdSpecSession::vid_hold_poll(std::uint32_t now) {
    fusb302::set_run_owner(true);   // after ChargerTestSession::poll, which clears it when no test runs
    if (!ctx_.inline_mode && vid_poll(now)) return;
    vid_hold_ = false;
    fusb302::set_run_owner(false);
    const sc::StartResult r = ctx_.inline_mode ? sc::StartResult::Inline
                            : list_hold(vid_cls_, wait_families_, wait_opts_, false) ? sc::StartResult::Ok : run_now(wait_families_, now, wait_opts_);
    if (r == sc::StartResult::Inline) last_start_ = static_cast<std::uint8_t>(r);
    if (r != sc::StartResult::Ok && chained_) { chained_ = false; chain_out_ = kChainRefused; }
}
void PdSpecSession::wait_refused() {
    if (wait_warm_ && !ctx_.inline_mode && ctx_.vbus_fast_mv >= pd::kStartVbusMv) {
        wait_give_up_up();   // the source is up: Rd off would detach it and a bank goes to sleep (hardware 2026-11-28)
        return;
    }
    wait_release();   // any ending with the source still dark: reattach_if_dark checks
}

// A warm wait the K2 disturbed (the Rd-off gap, the Hard Reset for the cable) ended refused and the source is up: leave it attached as `pd attach`
// does. The run's claims go (the Ra mode, the spoof, the forced line) but the Rd stays, and the contract the gap cost is asked back
// (the source's Source_Capabilities, answered with PDO 1 under the Rd). Never an Rd-off ending.
void PdSpecSession::wait_give_up_up() {
    wait_warm_ = false;
    fusb302::set_run_owner(false);
    fusb302::ra_set(false);
    drop_cable();
    if (forget_) return;   // the charger read the cable: drop_cable's detach and plain re-attach stand in for the kept Rd
    if (!fusb302::rd_for_run_on()) fusb302::rd_for_run(true);
    if (wait_no_pd_ && !fusb302::caps().valid) {   // nothing to ask back from a source that never offered PD
        K2LOG("[PDSPEC] give up: source up, Rd kept, no PD: Get_Source_Cap skipped\n");
        return;
    }
    const bool asked = !fusb302::caps().valid && fusb302::get_source_caps();
    K2LOG("[PDSPEC] give up: source up, Rd kept%s\n", asked ? K2_P(", Get_Source_Cap") : "");
}

sc::StartResult PdSpecSession::start_run(std::uint16_t families, std::uint32_t now_ms, std::uint8_t opts) {
    if (running()) return sc::StartResult::Running;
    seg_fam_ = families;
    seg_opts_ = opts;
    if (!ctx_.pm_online) return sc::StartResult::NoMonitor;
    // Refuse before the previous result is replaced: the engine's own checks come after the emplace.
    if (const char* b = foreign_busy()) {
        K2LOG("[PDSPEC] start refused: %s\n", b);
        return sc::StartResult::Busy;
    }
    const sc::Snapshot s = snapshot();
    if (s.inline_link) return sc::StartResult::Inline;
    if (!s.attached || !fusb302::caps().valid) return sc::StartResult::NoCaps;
    std::span<std::uint8_t> pool, probes;
    // The charger test's deep-sweep store (its point record and rows), lent between runs: the record pool, then the probe state
    // (the toggle map, the up/down levels, the probe stage's variables and the result matrix). Empty while a test runs.
    const std::span<std::uint8_t> rec = ctx_.ui->charger_test_record();
    if (!rec.empty()) pool = rec.first(std::min(rec.size(), sc::kPoolBytes));
    static_assert(sc::kPoolBytes % alignof(sc::ProbeState) == 0 && sc::kPoolBytes + sc::kProbeBytes <= sizeof(ctsweep::Store),
                  "the deep-sweep store holds the record pool and the probe state");
    if (rec.size() >= sc::kPoolBytes + sc::kProbeBytes) probes = rec.subspan(sc::kPoolBytes, sc::kProbeBytes);
    pool_ = pool;
    probes_ = probes;
    gap_.cancel();
    forget_ = false;
    present_cable(false);
    engine_.emplace(static_cast<sc::Env&>(*this));
    report_card::hw::abandon(report_card::hw::Owner::Spec);   // the last run's save, if a write of it is under way
    save_ = Save::None;
    cancel_asked_ = false;
    captured_ = false;
    rd_away_ = false;
    run_id_ = now_ms ? now_ms : 1;
    keyed_ = false;
    note_identity(true);   // until the start window settles (on_settle takes it again)
    const sc::StartResult r = engine_->start(now_ms, families, opts);
    if (r != sc::StartResult::Ok) {
        K2LOG("[PDSPEC] start refused: %s\n", sc::start_name(r));
        engine_.reset();
        pool_ = {};
        probes_ = {};
        drop_cable();
    } else {
        run_no_++;
        // Every run that lost its picked cable says so (a self-powered K2, a cold START's refused Ra); a toast already up keeps its words.
        if (cable_id_ == sc::kCableRefused && !ctx_.toast.active(now_ms)) {
            const auto why = static_cast<emkra::Refuse>(cable_why_ <= std::uint8_t(emkra::Refuse::Line) ? cable_why_ : 0);
            ctx_.toast.show(FooterTone::Caution, emkra::spoof_not_shown(why), now_ms);
        }
        const sc::Levels& L = engine_->levels();
        // (The move count is the host's to work out from the caps: sc::family_moves; not computed here, for the flash budget.)
        K2LOG("[PDSPEC] start families=0x%x fixed=%u pps=%u prog=%u full20=%u phone=%u cap_mv=%u\n", unsigned(engine_->families()),
              unsigned(L.n_fixed), unsigned(L.n_pps), unsigned(L.n_prog), unsigned(opts & sc::kOptFull20), unsigned((opts & sc::kOptPhone) != 0),
              unsigned(ctx_.cap_mv));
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
    if (unl_next_) { unl_reset(); return; }   // between two presentations: the sequence stops here, what is saved stays
    if (seg_next_) { seg_next_ = false; seg_release(); return; }   // between two segments: the run stops here, what is saved stays
    if (waiting_ || vid_hold_) { wait_abort(); return; }
    if (warn_hold_) { list_abort(); return; }
    if (!running()) return;
    cancel_asked_ = true;
    engine_->cancel();
    update_footer();
}

void PdSpecSession::yield_record() {
    if (engine_ && !engine_->running()) {
        engine_.reset();
        pool_ = {};
        probes_ = {};
        if (save_ == Save::Pending) save_ = Save::Failed;   // the result went before the store could take it
        else if (save_ == Save::RunPending) { K2LOG("[PDSPEC] run file lost: result gone\n"); save_ = Save::Partial; }
        report_card::hw::abandon(report_card::hw::Owner::Spec);
    }
}

// The run's provenance record (the section's and the result blob's): this build and the cable the charger saw, from the presented choice
// (present_cable(): the built-in id + 1, else 0 and the saved clone) and the spoof's counters, which stay until the next arm.
void PdSpecSession::prov_now(std::span<std::uint8_t, provenance::kBytes> out) const {
    static_assert(sc::kProvBytes == provenance::kBytes, "the blob's tail is one provenance record");
    const std::uint8_t pick = this->pick();
    const std::uint8_t spoof_id = pick == sc::kPick5A ? 1 : pick == sc::kPickEpr ? 2 : pick >= sc::kPickBuiltin && pick < sc::kPickSaved ? std::uint8_t(pick - sc::kPickBuiltin + 1) : 0;
    const std::uint16_t clone = pick >= sc::kPickSaved ? std::uint16_t(pick - sc::kPickSaved) : 0;
    provenance::capture(spoofed(), spoof_id, clone, out);
}

// The record (up to kMaxSpecStore, 1.2 KB), written by the store straight into its staging buffer: no record-sized frame here.
// Version 7 (cells by id, the probe lists, the matrix, the provenance: this build and the cable the charger saw; spoof_id: the built-in
// id + 1, else 0 and the clone; without the lists, then the matrix, when they overflow); a run too dense for that keeps the frozen
// version 6 (no matrix, 51 cells).
struct WireCtx {
    const pdspec::Engine& eng;
    const specsec::ToolMeta& meta;
    std::span<const std::uint8_t, provenance::kBytes> prov;
    bool& said;   // the fallback's line, once a save (a stepped write fills again each pass)
};
static std::size_t fill_wire(void* ctx, std::span<std::uint8_t> out) {
    const WireCtx& c = *static_cast<const WireCtx*>(ctx);
    if (const std::size_t n = specsec::rec_from_engine(c.eng, specsec::End::Done, 0, c.eng.release_unconfirmed(), c.meta, c.prov, out)) return n;
    static_assert(report_card::kMaxSpecStore >= specsec::kToolWireBytes, "the staging buffer holds a version 6 record");
    // the matrix and the checks past the version 6 cells are not kept: said, not silent
    if (!c.said) K2LOG("[PDSPEC] record past the store's %u B: saved as version 6, no matrix or newer checks\n", unsigned(report_card::kMaxSpecStore));
    c.said = true;
    auto& w = *reinterpret_cast<specsec::ToolWire*>(out.data());
    return specsec::put_prov(w, specsec::wire_from_aggs(w, c.eng.agg(), specsec::End::Done, 0, c.eng.release_unconfirmed(), c.meta), c.prov);
}
[[gnu::noinline]] static report_card::Err put_section(std::uint16_t no, const pdspec::Engine& eng, const specsec::ToolMeta& meta,
                                                      std::span<const std::uint8_t, provenance::kBytes> prov, bool& said) {
    WireCtx c{eng, meta, prov, said};
    return report_card::hw::spec_section(no, fill_wire, &c);
}

void PdSpecSession::note_identity(bool first) {
    char mfr[sizeof mfr_];
    const report_card::Identity live = live_card_identity(mfr);
    if (first) {
        id_ = live;
        list_ = live_list(cable_cls_);
        id_.list = list_.n != 0 ? &list_ : nullptr;
        std::memcpy(mfr_, mfr, sizeof mfr_);
        num_pdos_ = fusb302::caps().num_pdos;
    } else if (id_.fp != 0 && live.vid != 0) {   // the start's fingerprint stays (the flags have moved since); only the vendor it lacked comes in
        id_.vid = live.vid; id_.pid = live.pid; id_.pdp_w = live.pdp_w; id_.sid = live.sid;
        std::memcpy(mfr_, mfr, sizeof mfr_);
    }
}

// The finished run's section into the charger's card. The wire is built from the engine's aggregates into this frame (495 B) beside
// the seed card, so nothing is kept between tries; a store that cannot write yet (link busy, arena held) is asked again next pass.
// The save's give-up clock: started by the first try with the poll's time, so every comparison is on one clock.
static bool save_expired(std::uint32_t& t0, std::uint32_t now_ms) {
    if (t0 == 0) t0 = now_ms != 0 ? now_ms : 1;
    return now_ms - t0 > kSaveGiveUpMs;
}

bool PdSpecSession::same_as_saved(std::uint16_t no) const {
    constexpr std::size_t kPer = 8;   // checks per read: two 160 B pieces on the stack, six file reads
    std::array<std::uint8_t, kPer * sc::kAggBytes> a, b;
    if (report_card::hw::run_read(no, 0, std::span(a).first(sc::kBlobHeader)) != sc::kBlobHeader) return false;
    result_read(0, std::span(b).first(sc::kBlobHeader));
    if (std::memcmp(a.data(), b.data(), 4) != 0 || a[13] != b[13] || b[13] != sc::kChecks) return false;   // magic, check count
    for (std::size_t k = 0; k < sc::kChecks; k += kPer) {
        const std::size_t n = std::min(kPer, sc::kChecks - k), off = sc::kBlobHeader + k * sc::kAggBytes, len = n * sc::kAggBytes;
        if (report_card::hw::run_read(no, off, std::span(a).first(len)) != len) return false;
        result_read(off, std::span(b).first(len));
        for (std::size_t j = 0; j < n; ++j) {
            const auto at = j * sc::kAggBytes;
            if (!sc::same_agg(sc::Check(k + j), std::span(a).subspan(at, sc::kAggBytes), std::span(b).subspan(at, sc::kAggBytes))) return false;
        }
    }
    return true;
}

bool PdSpecSession::try_save(std::uint32_t now_ms) {
    if (!engine_) { save_ = Save::None; return false; }
    if (save_expired(save_t_, now_ms)) { K2LOG("[PDSPEC] card save gave up\n"); save_ = Save::Failed; return false; }
    if (!report_card::hw::writable()) return false;
    if (id_.fp == 0) { save_ = Save::Failed; return false; }
    if (!card_in_) {
        // A chained run goes to the charger test's card (its section and run file), whatever list the wire carries now; a card that is
        // gone falls back to the run's own key. A re-run with the stored run's outcome writes nothing but its count.
        report_card::Card seed;   // out of line: the zeroed arrays
        std::uint16_t prev = 0;
        const bool target = chain_card_ != 0 && report_card::hw::get(chain_card_, seed) && seed.id.fp != 0;
        if (target) prev = chain_card_;
        // A START of several runs (a list change or the unlock passes) saves each run on the card of its own list, run file included: the
        // charger's tested card takes one list, never all of them (the second run replaced the first's).
        id_.own_list = !target && group_run();
        if (!target && !report_card::hw::card_of(id_, prev)) return false;   // the arena: next pass
        if (prev != 0 && same_as_saved(prev)) {
            report_card::RunSeen seen;
            const report_card::Err e = report_card::hw::bump_run(prev, seen);
            if (e == report_card::Err::Busy) return false;   // not now: retried
            if (e == report_card::Err::Flash) return true;
            if (e == report_card::Err::Ok) {
                card_no_ = prev;
                seen_ = seen.times;
                save_ = Save::Same;
                K2LOG("[PDSPEC] same as saved run no=%u seen=%u\n", unsigned(prev), unsigned(seen.times));
                return true;
            }
        }
        list_.cls = cable_cls_;
        if (target) {   // the card's own identity finds it; the run's list and stable id still tag it
            seed.id.fp_alt = 0; seed.id.sid = id_.sid; seed.id.list = id_.list;
            // A run that read another VID:PID than the card's: the card is the target all the same, the run's id does not tag it (the
            // store would take it for another charger's card).
            if (seed.id.vid != 0 && (seed.id.vid != id_.vid || seed.id.pid != id_.pid)) { seed.id.sid = 0; seed.id.list = nullptr; }
        } else {
            if (chain_card_ != 0) std::construct_at(&seed);   // a failed get() may have left part of a card in it
            seed.id = id_;
            seed.num_pdos = num_pdos_;
            seed.fw = save_cx_.fw; seed.boots = save_cx_.boots; seed.uptime_s = save_cx_.uptime_s;   // latched: the same card each pass
            report_card::set_auto_name(seed, mfr_);
        }
        bool wrote = false;
        const report_card::Err e = report_card::hw::spec_card(seed, wrote);
        if (e == report_card::Err::Again) return true;   // a flash step: the same call next pass
        if (e == report_card::Err::Busy || e == report_card::Err::Flash) return wrote;   // not now: retried
        if (e != report_card::Err::Ok) { save_ = Save::Failed; return wrote; }
        card_no_ = seed.card_no;
        card_in_ = true;
        trim_owed_ = trim_owed_ || wrote;   // a new card may owe the card cap even when its section never follows
        if (wrote) return true;   // a new card: the section in the next pass, one flash write a pass
    }
    const report_card::Err e = put_section(card_no_, *engine_, meta(), save_prov_, v6_said_);
    if (e == report_card::Err::Again) return true;   // a flash step: the same call next pass
    if (e == report_card::Err::Busy) return false;   // not now: retried
    if (e == report_card::Err::Flash) return true;
    save_ = e == report_card::Err::Ok ? Save::RunPending : Save::Failed;   // the run file goes in a later pass: one flash stall per pass
    trim_owed_ = trim_owed_ || e == report_card::Err::Ok;
    return true;
}

static_assert(sc::kMaxBlob + sc::kChangeBytes + sc::kFpBytes + sc::kProvBytes + sc::kMaxPlBytes + sc::kSegBytes <= report_card::kMaxRunBytes,
              "the longest blob fits a run file");

// The blob as the remote's read serves it, in write_chunks pieces: nothing but the piece on the stack.
bool PdSpecSession::try_save_run(std::uint32_t now_ms) {
    if (!engine_) { save_ = Save::Partial; return false; }
    if (save_expired(save_t_, now_ms)) { K2LOG("[PDSPEC] run file save gave up\n"); save_ = Save::Partial; return false; }
    if (!report_card::hw::writable()) return false;
    const auto fill = [](void* c, std::size_t off, std::span<std::uint8_t> out) { static_cast<const PdSpecSession*>(c)->result_read(off, out); };
    const report_card::Err e = report_card::hw::put_run(card_no_, blob_len(), fill, this, false);
    if (e == report_card::Err::Again) return true;   // a flash step: the same call next pass
    if (e == report_card::Err::Busy) return false;   // not now: retried
    if (e == report_card::Err::Flash) return true;
    trim_owed_ = true;   // the run cap
    if (e == report_card::Err::NotFound) {   // a card with no charger test keeps the section only
        K2LOG("[PDSPEC] full run not kept: card %u has no charger test\n", unsigned(card_no_));
        save_ = Save::Summary;
        return true;
    }
    save_ = e == report_card::Err::Ok ? Save::Saved : Save::Partial;
    run_full_ = e == report_card::Err::Full;
    return true;
}

// Each write of the save goes over several passes, one flash step a pass (report_card::hw::Scope); the end logs the passes that
// wrote and the longest specsave stage meanwhile, and drops a write left under way (a give-up).
bool PdSpecSession::save_poll(std::uint32_t now_ms, bool may_write) {
    if (running()) return false;
    const auto on = [this] { return save_ == Save::Pending || save_ == Save::RunPending || trim_owed_; };
    if (!on()) return false;
    const bool wrote = save_step(now_ms, may_write);
    save_passes_ = std::uint16_t(save_passes_ + (wrote && save_passes_ != 0xFFFF));
    if (!on()) {
        report_card::hw::abandon(report_card::hw::Owner::Spec);
        K2LOG("[PDSPEC] save end %u: %u passes, worst %u us, %u ms from the first try\n", unsigned(save_), unsigned(save_passes_), unsigned(stage::meter.spec_worst()),
              unsigned(save_t_ != 0 ? now_ms - save_t_ : 0));
    }
    return wrote;
}

bool PdSpecSession::save_step(std::uint32_t now_ms, bool may_write) {
    if (!may_write) {   // no write this pass; the give-up clock and a result gone still end the save
        if (save_ != Save::Pending && save_ != Save::RunPending) return false;
        const bool run = save_ == Save::RunPending;
        if (!engine_) save_ = run ? Save::Partial : Save::None;
        else if (save_expired(save_t_, now_ms)) {
            if (run) K2LOG("[PDSPEC] run file save gave up\n");
            else K2LOG("[PDSPEC] card save gave up\n");
            save_ = run ? Save::Partial : Save::Failed;
        }
        return false;
    }
    const report_card::hw::Scope scope(report_card::hw::Owner::Spec);
    if (save_ == Save::Pending) return try_save(now_ms);
    if (trim_owed_) {   // the caps the save owes, before the run file (it may need their room)
        const report_card::Err e = report_card::hw::trim_step(card_no_);
        if (e == report_card::Err::Ok) return true;
        if (e != report_card::Err::NotFound) return false;   // not now
        trim_owed_ = false;
    }
    if (save_ == Save::RunPending) return try_save_run(now_ms);
    return false;
}

void PdSpecSession::seg_release() {
    fusb302::set_run_owner(false);
    fusb302::rd_for_run(false);
    drop_cable();
}

void PdSpecSession::seg_poll(std::uint32_t now_ms) {
    if (!engine_ || engine_->running() || ctx_.ui->charger_test_busy() || ctx_.ui->pdstress_active()) { seg_next_ = false; seg_release(); return; }
    fusb302::set_run_owner(true);   // the line stays the run's between two segments
    if (save_ == Save::Pending || save_ == Save::RunPending || trim_owed_) return;   // the finished one first: a flash write never lands inside a measurement
    seg_next_ = false;
    row_card();
    chain_card_ = 0;   // the first list went to the charger test's card; every later list is keyed by its own settled list (one run file per card)
    const sc::StartResult r = start_run(seg_fam_, now_ms, seg_opts_);
    if (r == sc::StartResult::Ok) ++judged_.seg;
    else {
        K2LOG("[PDSPEC] next segment refused: %s\n", sc::start_name(r));
        seg_release();
    }
}

// The next presentation of the START: after the last run's save (a flash write never lands inside a measurement), a warm START with the
// next cable through the same wait as the page's START: the Ra mode detaches the source for the shared gap and the Rd back is its next look,
// so the presentation is a real re-attach, never a Hard Reset alone (CHARGER_QUIRKS preauth-list-after-reset). A cable the K2 cannot show
// runs as plain and is skipped as the same list; a source that never answers ends the sequence (the wait's give-up).
void PdSpecSession::unl_poll(std::uint32_t now_ms) {
    if (running() || waiting_ || vid_hold_ || warn_hold_ || seg_next_) return;
    if (ctx_.ui->charger_test_busy() || ctx_.ui->pdstress_active()) { unl_reset(); return; }
    if (save_ == Save::Pending || save_ == Save::RunPending || trim_owed_) return;
    unl_next_ = false;
    row_card();
    ++unl_pass_;
    judged_.begin_pass();
    judged_.pass = unl_pass_;
    ++judged_.seg;
    chain_card_ = 0;
    K2LOG("[PDSPEC] presentation %u of %u\n", unsigned(unl_pass_ + 1), unsigned(kUnlPasses));
    const sc::StartResult r = wait_start(seg_fam_, now_ms, seg_opts_);
    if (r != sc::StartResult::Ok) {
        K2LOG("[PDSPEC] presentation refused: %s\n", sc::start_name(r));
        --unl_pass_; judged_.pass = unl_pass_; --judged_.seg;
    }
}

void PdSpecSession::poll(std::uint32_t now_ms) {
    if (warn_hold_ && unl_on_ && unl_pass_ > 0) list_continue(now_ms);   // a presentation brings its own list: the sequence is the user's asking for it
    if (engine_ && !engine_->running() && (ctx_.ui->charger_test_busy() || ctx_.ui->pdstress_active())) yield_record();
    if (!waiting_ && gap_.active()) dark_gap_poll(now_ms);
    if (waiting_) wait_poll(now_ms);
    if (vid_hold_) vid_hold_poll(now_ms);
    if (warn_hold_) {
        if (ctx_.inline_mode) list_abort();                          // a load latched during the warning: nothing starts
        else if (warn_wait_) fusb302::set_run_owner(true);           // after ChargerTestSession::poll, which clears it when no test runs
    }
    if (seg_next_) seg_poll(now_ms);
    if (unl_next_) unl_poll(now_ms);
    if (running()) {
        if (!ctx_.pm_online || loopguard::locked()) cancel();   // no VBUS to judge by / the HID-cable loop 5 V lock
        fusb302::set_run_owner(true);   // after ChargerTestSession::poll, which clears it when no test runs
        engine_->poll(now_ms);
    }
    update_footer();
}

// ---- result --------------------------------------------------------------------------------------------------------------------------

specsec::ToolMeta PdSpecSession::meta() const {
    return {engine_->fam_mask(), cable_id_, cable_ma50_, cable_v_, engine_->heard_rev(), 0, 2};
}

static specsec::Cell engine_cell(const void* ctx, std::size_t i) {
    const auto& e = *static_cast<const pdspec::Engine*>(ctx);
    const pdspec::Check c = specsec::kToolOrder[i];
    return specsec::cell_of(c, e.agg(c));
}

static std::uint16_t engine_fails(const void* ctx, std::size_t i) {   // the record carries the engine's count, not the cell's 255-capped one
    return static_cast<const pdspec::Engine*>(ctx)->agg(specsec::kToolOrder[i]).fails;
}

std::size_t PdSpecSession::share_record(std::span<std::uint8_t> out) const {
    if (!engine_ || engine_->running()) return 0;
    const auto stop = engine_->stop();
    const bool cut = stop != pdspec::Stop::Done && stop != pdspec::Stop::None;
    const specsec::End end = !cut ? specsec::End::Done : stop == pdspec::Stop::Cancelled ? specsec::End::Cancelled : specsec::End::Fault;
    specsec::ToolMeta m = meta();
    const std::uint8_t why = cut ? static_cast<std::uint8_t>(stop) : std::uint8_t{0};
    // version 7 (cells by id, the probe lists and the matrix, no provenance) up to the share buffer (a two-part link's 1200 B; the Share
    // view shows one code when it fits one); without the lists, then the matrix, when they overflow; else version 3
    if (const std::size_t n = specsec::rec_from_engine(*engine_, end, why, engine_->release_unconfirmed(), m, {}, out)) return n;
    m.ver = 3;   // the record form with the true fail counts (the card's wire has them too); the probes ride in version 7 only
    return qrshare::records::pdspec(m, end, why, engine_->release_unconfirmed(), specsec::kToolCellsV5, engine_cell, &*engine_, out, engine_fails);
}

std::uint16_t PdSpecSession::blob_len() const {
    return started() ? static_cast<std::uint16_t>(sc::blob_len(engine_->trans().size(), engine_->passes().size(), engine_->caps_change() != nullptr, true,
                                                               engine_->probe_lists().size(), group_run()))
                     : 0;
}

sc::StartResult PdSpecSession::start_chained(std::uint32_t now_ms, std::uint8_t pick, std::uint16_t card) {
    if (active()) return sc::StartResult::Running;
    judged_.reset(); n_rows_ = 0;
    unl_reset();
    chained_ = true;
    chain_pick_ = pick;
    chain_card_ = card;
    const sc::StartResult r = wait_start(0, now_ms, 0);
    if (r != sc::StartResult::Ok) { chained_ = false; chain_out_ = kChainRefused; }
    else if (chain_out_ != kChainCancelled) chain_out_ = kChainStarted;
    return r;
}

PdSpecSession::Status PdSpecSession::status(std::uint32_t now_ms) const {
    Status s;
    s.chained = static_cast<std::uint8_t>((chained_ ? 1u : 0u) | chain_out_ << 1);
    s.start = last_start_;
    constexpr std::uint8_t kSaveWire[] = {kSaveNone, kSavePending, kSaveSaved, kSaveFailed, kSavePending, kSavePartial, kSaveSame, kSaveSummary};   // by Save
    s.save = kSaveWire[static_cast<std::size_t>(save_)];
    s.seen = save_ == Save::Same ? static_cast<std::uint8_t>(std::min<std::uint16_t>(seen_, 255)) : std::uint8_t{0};
    const bool unsaved = save_ == Save::Failed || save_ == Save::Partial;   // bit7: the finished run was not saved whole
    const auto cf = static_cast<std::uint8_t>((reattach_ ? 8u : 0u) | (cable_why_ & 7u) << 4 | (unsaved ? 0x80u : 0u));   // bit3 re-attached, bits4-6 the cable's refusal
    if (warn_hold_) { s.flags = 6 | cf; return s; }   // a wait (bit1) held at the list warning (bit2)
    if (waiting_ || vid_hold_) { s.flags = 2 | cf; return s; }   // the wait is no run, and the result of an earlier one is not this START's
    s.flags = cf;
    if (!started()) return s;
    const sc::Engine& e = *engine_;
    s.state = e.running() || seg_next_ || unl_next_ ? State::Running : State::Finished;   // between two segments the START is still running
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
    s.flags = static_cast<std::uint8_t>(cf | (e.release_unconfirmed() ? 1 : 0));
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
    h.families = e.fam_mask();
    h.cable = e.cable();
    h.rev = e.heard_rev();
    h.notes = e.notes();
    h.fp = id_.fp;
    std::array<std::uint8_t, provenance::kBytes> prov;
    prov_now(prov);
    h.prov = prov.data();
    const sc::ProbeLists pl = e.probe_lists();
    h.lists = &pl;
    sc::SegTag tag;
    if (group_run()) {   // a segment of a group (a list change or a presentation split the START)
        const sc::SegInfo& g = e.seg();
        tag.flags = static_cast<std::uint8_t>((e.continues() ? 1 : 0) | (unl_next_ ? 2 : 0) | (e.same_as() ? 4 : 0));
        tag.seg = judged_.seg;
        tag.pass = judged_.pass;
        tag.events = e.continues() ? g.events : judged_.events;
        tag.fresh = e.continues() ? g.fresh : judged_.fresh;
        tag.act = g.act; tag.act_pos = g.act_pos; tag.act_mv = g.act_mv;
        tag.list_id = e.list_id_run();
        tag.next_id = e.same_as() ? e.same_id() : g.new_id;
        h.seg = &tag;
    }
    const sc::BlobReader r(h, e.agg(), e.timers(), e.trans(), e.passes(), e.caps_change());
    return r.read(off, out);
}

// ---- footer --------------------------------------------------------------------------------------------------------------------------

void PdSpecSession::update_footer() {
    std::uint8_t kind = 0, fam = 0, item = 0, items = 0;
    if (running()) {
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
