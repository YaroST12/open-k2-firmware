// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check engine state machine (out-of-line in src/pdspec/ so COLD_SIZE_FLAGS applies).
#include "k2/pdspec/engine.hpp"
#ifdef __arm__
#include "k2/ui/pd_spec_session.hpp"
#endif
#include "k2/core/strpack.hpp"

namespace k2::pdspec {

static_assert(kStepWrongMv == kMonoAllowMv && kFoldMv == pd::kTrackFoldMv, "prog_shape.hpp keeps the engine's margins");

namespace {
// The 5 V contract stands and VBUS is there.
bool back_at_5v(const Snapshot& s) {
    return s.attached && s.state == pd::SinkState::Ready && s.pos == 1 && s.vbus_mv >= pd::spec::kVSafe5VMinMv;
}
constexpr std::uint16_t sat16(std::int32_t v) { return static_cast<std::uint16_t>(v < 0 ? 0 : v > 0xFFFF ? 0xFFFF : v); }
// When the last Request was answered. The sink leaves accept_at 0 when it did not read the Accept: nothing is timed from it then.
std::uint32_t answered_at(const Snapshot& s) { return s.accept_at ? s.accept_at : s.ps_rdy_at; }
std::uint32_t origin_slack(const Snapshot& s) { return s.accept_at ? 0 : pd::kAcceptMs; }

}  // namespace

Engine::Engine(EnvT& env) : EngineState{} {
    env_ = &env;
    pool_ = env.record_pool();
}
const pd::SourceCaps& Engine::caps() const { return env_->caps(); }
const pd::SourceCaps* Engine::epr_list() const { return env_->epr_list(); }

StartResult Engine::start(std::uint32_t now_ms, std::uint16_t families, std::uint8_t opts) {
    if (running_) return StartResult::Running;
    const Snapshot s = env_->snapshot();
    if (s.inline_link) return StartResult::Inline;
    if (!s.attached || !env_->caps().valid) return StartResult::NoCaps;
    // A list read before its last byte arrived decodes to objects no source offers: never plan, judge or limit from it.
    // An EPR list heard earlier on this attach is judged and limits from too.
    for (const pd::SourceCaps* c : {&env_->caps(), env_->epr_list()}) {
        if (!c) continue;
        if (const pd::CapsCheck k = pd::caps_check(*c); !k.ok()) {
            env_->on_caps(CapsEv::Refused, k.fault, k.pos);
            return StartResult::BadCaps;
        }
    }
    // The toggle map and the up/down compare live in a lent buffer: none (the charger test holds it) refuses the run like busy ports.
    const std::span<std::uint8_t> pp = env_->probe_pool();
    if (pp.size() < sizeof(ProbeState) || reinterpret_cast<std::uintptr_t>(pp.data()) % alignof(ProbeState)) return StartResult::Busy;
    pb_ = ::new (pp.data()) ProbeState{};
    running_ = true;
    t0_ = now_ms;
    suspect_ = 0;
    unheld_ = 0;
    env_->loop_stall_reset();
    n_tr_ = 0;
    n_pass_ = 0;
    heard_rev_ = 0;
    pool_ = env_->record_pool();
    mask_ = fam_normal(families);
    deep_ = (opts & kOptEprAvs) != 0;
    if (deep_) mask_ |= kFamEprAvs;
    cable_ = env_->cable();
    fine_ = (opts & kOptFull20) ? Fine::Full : (opts & kOptPhone) ? Fine::Phone : Fine::Zones;
    ka_pdo_ = {};
    jd_ = env_->judged();
    cont_ = false;
    same_ = false; same_id_ = 0;
    seg_ = {};
    act_ = {};
    plan();   // preliminary (the guards and a stop stand on it): the window makes it again from the settled list
    seen_rx_ = s.caps_rx;
    chg_ = {};
    relist_ = false;
    hr0_ = s.source_hard_resets;
    hard0_ = s.hard_resets;
    caps0_ = s.caps_rx;
    fam_ = Family::Transitions;
    ph_ = Ph::FamStart;
    // The caps power rules read the source's own PDP: Get_Source_Cap_Extended is asked until it is heard (a PD 3 list only), before the
    // revision question below, which the PDP-derived findings can add.
    phase_t_ = now_ms;
    sce_tried_ = false;
    sce_sent_ = 0;
    sce0_ = s.sce_refusals;
    self_ = s.self_powered;
    sce_due_ = now_ms;
    epr_sent_ = false;
    ask_heard_ = false;
    caps_ask_begin(now_ms, false);
    return StartResult::Ok;
}

// The plan from the live list: the levels, the walk, the PDO-order facts and the level guard, and the run's list. START makes it for the
// guards of the stages before the window, the window's end makes it again from the settled list (top_mv_ starts over: a guard raised by a
// list that was replaced stays no part of the new one).
void Engine::plan() {
    const pd::SourceCaps& c = env_->caps();
    pd::Pdo ea{};
    const std::uint8_t ea_pos = (mask_ & kFamEprAvs) ? env_->epr_avs(ea) : 0;
    const bool proof = env_->epr_proof();
    L_ = scan(c, env_->cap_mv(), proof, kHostFloorMv, ea_pos ? &ea : nullptr, ea_pos);
    // The EPR timeout stands on the live list's EPR level, else on the EPR list's (the live list is the SPR one outside EPR mode).
    L_.epr_ka = L_.epr ? L_.epr : (mask_ & kFamEprTimeout) && proof ? epr_ka_level(env_->epr_list(), env_->cap_mv()) : 0;
    if (L_.epr_ka && !L_.epr) ka_pdo_ = env_->epr_list()->pdos[L_.epr_ka - 1];
    walk_ = make_walk(L_.n_fixed);
    note_ = pdspec::caps_note(c);
    order_ = pdo_order(c, env_->epr_list());
    top_mv_ = 5000;
    for (std::uint8_t k = 0; k < L_.n_fixed; ++k) {
#if K2_SPECROWS
        fixed_mv_[k] = static_cast<std::uint16_t>(pdo(L_.fixed[k]).max_mv);   // the rows name the levels after the capabilities are gone
#endif
        if (pdo(L_.fixed[k]).max_mv > top_mv_) top_mv_ = pdo(L_.fixed[k]).max_mv;
    }
    for (std::uint8_t k = 0; k < L_.n_prog; ++k) if (L_.prog[k].hi > top_mv_) top_mv_ = L_.prog[k].hi;
    if (L_.epr_ka && pdo(L_.epr_ka).max_mv > top_mv_) top_mv_ = pdo(L_.epr_ka).max_mv;   // the keep-alive wait's guard
    for (std::size_t i = 0; i < 7; ++i) run_[i] = i < c.num_pdos ? c.pdos[i].raw : 0;
    // The matrix columns: the list's kinds, then the levels the plan walks (the EPR AVS window comes from the EPR list).
    std::uint32_t kinds = 0;
    const auto put = [&kinds](std::size_t pos, std::uint8_t k) {
        if (pos >= 1 && pos <= kCols) kinds = (kinds & ~(3u << 2 * (pos - 1))) | std::uint32_t(k) << 2 * (pos - 1);
    };
    for (std::size_t i = 0; i < c.num_pdos && i < kCols; ++i) {
        const pd::PdoType t = c.pdos[i].type;
        put(i + 1, t == pd::PdoType::Fixed ? kColKindFix : t == pd::PdoType::Pps ? kColKindPps : t == pd::PdoType::Avs ? kColKindAvs : kColKindNone);
    }
    for (std::uint8_t k = 0; k < L_.n_fixed; ++k) put(L_.fixed[k], kColKindFix);
    for (std::uint8_t k = 0; k < L_.n_prog; ++k) put(L_.prog[k].pos, L_.prog[k].kind == ProgKind::Avs ? kColKindAvs : kColKindPps);
    if (L_.epr_ka) put(L_.epr_ka, kColKindFix);
    pb_->mx.kinds = kinds;
}

// The live list against the run's, object by object. Same voltages with more current (or other bits of the object) is no change (the
// live list carries the current, the limits are voltages); a level that moved, less current, an object added or one gone is.
// pos = the 1-based position of the first object that differs.
ChgWhy Engine::list_diff(const pd::SourceCaps& c, std::uint8_t& pos) const {
    for (std::size_t i = 0; i < 7; ++i) {
        const std::uint32_t a = run_[i], b = i < c.num_pdos ? c.pdos[i].raw : 0;
        if (a == b) continue;
        pos = static_cast<std::uint8_t>(i + 1);
        if (!b) return ChgWhy::Removed;
        if (!a) return ChgWhy::Added;
        const pd::Pdo o = pd::decode_pdo(a);
        const pd::Pdo& n = c.pdos[i];
        if (o.type != n.type || o.min_mv != n.min_mv || o.max_mv != n.max_mv) return ChgWhy::Voltage;
        if (n.max_ma < o.max_ma) return ChgWhy::Less;
    }
    pos = 0;
    return ChgWhy::None;
}

// The live list is the run's with its PPS APDOs left out (and at least one was there): every other object the same, in order.
bool Engine::pps_withdrawn(const pd::SourceCaps& c) const {
    std::size_t j = 0;
    bool gone = false;
    for (std::size_t i = 0; i < 7 && run_[i]; ++i) {
        if (pd::decode_pdo(run_[i]).type == pd::PdoType::Pps) { gone = true; continue; }
        if (j >= c.num_pdos || c.pdos[j].raw != run_[i]) return false;
        ++j;
    }
    return gone && j == c.num_pdos;
}

// The run ends on a list it cannot stand on: the run's list, the new one, and where the run was, kept for the result.
[[gnu::noinline]] void Engine::fill_chg(ChgWhy why, const pd::SourceCaps& nw, std::uint8_t fault, std::uint8_t pos, bool epr, std::uint32_t now) {
    chg_ = {};
    chg_.why = why;
    chg_.fault = fault;
    chg_.pos = pos;
    chg_.epr = epr;
    chg_.family = static_cast<std::uint8_t>(fam_);
    chg_.item = item_;
    chg_.items = items_;
    chg_.at_ms = now - t0_;
    for (std::size_t i = 0; i < 7; ++i) {
        chg_.old_raw[i] = run_[i];
        const std::size_t j = epr ? 7 + i : i;
        chg_.new_raw[i] = j < pd::kMaxPdos ? nw.pdos[j].raw : 0;
    }
}

void Engine::stop_list(ChgWhy why, const pd::SourceCaps& nw, std::uint8_t fault, std::uint8_t pos, bool epr, std::uint32_t now) {
    fill_chg(why, nw, fault, pos, epr, now);
    finish(Stop::CapsChanged, now);
}

// A list change under a group is an event, not the end: what this run measured stands, it finishes Done (so the caller saves it as its own
// record), and the next run starts on the new list and skips what the group judged (Judged). A new list past the cap of two, or too many
// changes in all (Judged::change), is the stop "list keeps changing".
void Engine::segment_end(ChgWhy why, const pd::SourceCaps& nw, std::uint8_t pos, std::uint32_t now) {
    std::uint32_t w[kListWords];
    for (std::size_t i = 0; i < kListWords; ++i) w[i] = i < nw.num_pdos ? nw.pdos[i].raw : 0;
    const std::uint32_t id = list_id(w);
    if (!jd_->change(id)) { stop_list(ChgWhy::Churn, nw, 0, pos, false, now); return; }
    fill_chg(why, nw, 0, pos, false, now);
    jd_->mark_ran(list_id(run_));
    chg_.cont = true;
    cont_ = true;
    seg_.new_id = id;
    seg_.events = jd_->events;
    seg_.fresh = jd_->fresh;
    if (act_.kind && now - act_.at <= kActWindowMs) { seg_.act = act_.kind; seg_.act_pos = act_.pos; seg_.act_mv = act_.mv; }
    // A reset family whose timings are in (the list it brought back is what changed) is judged: not run again in the next list.
    if ((fam_ == Family::HardReset || fam_ == Family::Detach) && ph_ == Ph::CapsWait) jd_->fams = static_cast<std::uint8_t>(jd_->fams | 1u << static_cast<unsigned>(fam_));
    finish(Stop::Done, now);
}

// False = the list is corrupt and stopped the run.
bool Engine::sound(const pd::SourceCaps& c, bool epr, std::uint32_t now) {
    const pd::CapsCheck k = pd::caps_check(c);
    if (!k.ok()) stop_list(ChgWhy::Corrupt, c, static_cast<std::uint8_t>(k.fault), k.pos, epr, now);
    return k.ok();
}

bool Engine::list_ok(std::uint32_t now) {
    const pd::SourceCaps& c = env_->caps();
    if (!sound(c, false, now)) return false;
    std::uint8_t pos = 0;
    if (const ChgWhy w = list_diff(c, pos); w != ChgWhy::None) {
        if (jd_) segment_end(w, c, pos, now);
        else stop_list(w, c, 0, pos, false, now);
        return false;
    }
    return true;
}

// A Source_Capabilities arrived outside a settle window: a list the run can stand on goes on silently, any other ends the run (the
// limits and the levels it asks for stand on the list it planned from: a stop is safe, a guess is not).
bool Engine::caps_moved(std::uint32_t caps_rx, std::uint32_t now) {
    seen_rx_ = caps_rx;
    return list_ok(now);
}

// The settle window: the source may send more than one list (an AVS added after the sink's capabilities were read, again after a
// re-attach). Opened after START's stages and after every re-attach; ends when the list has not changed for kCapsSettleMs. At START the
// settled list is the run's; after a re-attach it is compared with it.
void Engine::start_stages(std::uint32_t now) {
    if (!env_->sce_heard() && env_->caps().spec_rev >= 2) ph_ = Ph::Sce;
    else begin_epr(now);
}

// A source that gates a list on the presented cable sends its first list of the attach without it (OnePlus 120W, hardware 2026-12-12):
// the Get_Source_Cap goes before every window, so the START plans on the gated list and a re-attach is compared with it. Asked only
// in SPR mode, through the sink's gate; an ask that fails is a note, the window then settles on what the source sent.
void Engine::caps_ask_begin(std::uint32_t now, bool reset) {
    cw_reset_ = reset;
    ask_.begin(now);
    ph_ = Ph::GetCaps;
    caps_ask_poll(env_->snapshot(), now);   // nothing to ask: the stage after it at once, as before the ask existed
}

void Engine::caps_ask_poll(const Snapshot& s, std::uint32_t now) {
    // A re-attach whose line drops again is a recover of its own; the sink leaving Ready for its Request on the answer is not.
    if (cw_reset_ && (!s.attached || s.vbus_mv < pd::spec::kVSafe5VMinMv)) {
        ask_.cancel();
        ph_ = Ph::Recover;
        asked_ = false;
        return;
    }
    const pd::CapsAsk::In in{.now = now, .caps_rx = s.caps_rx, .ready = s.attached && s.state == pd::SinkState::Ready,
                             .quiet = env_->cable_quiet()};
    if (ask_.due()) {
        // One ask per list: none when nothing came since the last answer (a window that bounced back here asks no second time).
        const bool want = env_->caps_gated() && !s.epr_mode && !(ask_heard_ && s.caps_rx == ask_rx_);
        if (want && !ask_.ripe(in)) return;
        ask_.sent(want ? env_->ask_caps() : pd::Err::BadChoice, in);
        if (ask_.active()) return;   // Busy for now, or sent: its answer next
    } else if (ask_.poll(in) == pd::CapsAsk::End::None) {
        return;
    }
    if (ask_.end() == pd::CapsAsk::End::Fresh) { ask_heard_ = true; ask_rx_ = s.caps_rx; }
    if (ask_.end() == pd::CapsAsk::End::Unanswered) env_->on_note(K2_P("Get_Source_Cap unanswered"));
    else if (ask_.end() == pd::CapsAsk::End::Refused) env_->on_note(K2_P("Get_Source_Cap refused"));
    if (cw_reset_) caps_wait_begin(now, true);
    else start_stages(now);
}

void Engine::caps_wait_begin(std::uint32_t now, bool reset) {
    cw_reset_ = reset;
    cw_t0_ = cw_last_ = now;
    cw_lists_ = 0;
    cw_busy_last_ = 0;
    cw_busy_ms_ = 0;
    cw_sig_ = pd::caps_sig(env_->caps(), true);
    cw_rx_ = env_->snapshot().caps_rx;
    ph_ = Ph::CapsWait;
}

void Engine::caps_wait(const Snapshot& s, std::uint32_t now) {
    // A re-attach window needs the contract back: a line that dropped again is a recover of its own.
    if (cw_reset_ && !back_at_5v(s)) {
        ph_ = Ph::Recover;
        asked_ = false;
        return;
    }
    if (s.caps_rx != cw_rx_) {
        cw_rx_ = s.caps_rx;
        if (cw_lists_ < 255) ++cw_lists_;
    }
    if (const std::uint32_t sig = pd::caps_sig(env_->caps(), true); sig != cw_sig_) { cw_sig_ = sig; cw_last_ = now; }
    // The K2's own chain (the sink's vendor auth, a survey) re-announces the list when it ends: the window waits for it and counts the
    // quiet from its end (Anker Nano Neo 65W: the Detach window closed 50 ms before the chain's re-announce, and the run stopped).
    if (env_->settle_busy()) {
        if (!cw_busy_last_) cw_busy_last_ = now ? now : 1;
        cw_busy_ms_ = static_cast<std::uint16_t>(now - cw_t0_ > 0xFFFF ? 0xFFFF : now - cw_t0_);
        cw_busy_t_ = now;
    }
    const bool waited = cw_busy_last_ != 0;
    const std::uint32_t quiet_from = waited && std::int32_t(cw_busy_t_ - cw_last_) > 0 ? cw_busy_t_ : cw_last_;
    if (now - quiet_from < kCapsSettleMs) {
        if (now - cw_t0_ >= kCapsSettleMaxMs + (waited ? kCapsBusyExtraMs : 0)) {
            if (fam_ == Family::Count) finish(Stop::Done, now);
            else stop_list(ChgWhy::NeverSettled, env_->caps(), 0, 0, false, now);
        }
        return;
    }
    env_->on_settle(cw_lists_, static_cast<std::uint16_t>(cw_last_ - cw_t0_));
    env_->on_settled(env_->caps(), waited ? cw_busy_ms_ : std::uint16_t(0));
    seen_rx_ = s.caps_rx;
    if (cw_reset_) {
        if (fam_ == Family::Count) {   // the 3 A cable's list differs from the run's: that is the test
            if (lim_shown_ || lim_done_) { limit_offers(now); return; }
            skip(Check::CableLimit, Skip::NotShown);
            finish(Stop::Done, now);
            return;
        }
        // A source may withdraw its PPS after the PPS timeout until the next attach: a finding, and one re-attach to get the list back.
        if (fam_ == Family::PpsKeepAlive && !relist_ && pps_withdrawn(env_->caps())) {
            agg_[static_cast<std::size_t>(Check::PpsKeepAlive)].b |= kKaPpsWithdrawn;
            env_->on_note(K2_P("PPS withdrawn after timeout until re-attach"));
            relist_ = true;
            rd_back_ = 0;
            detach_begin(now);
            return;
        }
        if (!list_ok(now) || !epr_list_ok(now)) return;
        if (resume_) { resume_ = false; resume_go(now); }
        else next_family();
        return;
    }
    if (!sound(env_->caps(), false, now) || !epr_list_ok(now)) return;
    plan();
    if (jd_) {   // the list a segment stands on is known from here (a return to it later is no new list); one that ran before is judged whole
        const std::uint32_t id = list_id(run_);
        if (jd_->ran_earlier(id)) {   // a presentation that brought a list an earlier one judged: nothing new to measure
            same_ = true; same_id_ = id;
            finish(Stop::Done, now);
            return;
        }
        if (jd_->ran_list(id)) jd_->forget();
        jd_->start_list(id);
    }
    begin_order(now);
}

// AVS after PPS and the caps power rules are judged on the source's own revision: asked once when no RMDO was heard (a PD 3 list only).
void Engine::begin_order(std::uint32_t now) {
    phase_t_ = now;
    // PPS without AVS asks too: from a reported R3.3 it is a finding (caps_rules), below it the caps note.
    // An EPR layout finding asks too: R3.3 lets an EPR list carry no EPR object (6.5.18).
    if (((order_.bits & (kOrdAvsPps | kOrdEpr)) || caps_rules_now().any() || note_ == CapsNote::PpsNoAvs) && !env_->source_revision().valid &&
        env_->caps().spec_rev >= 2) {
        ph_ = Ph::Revision;
        return;
    }
    judge_order();
    ph_ = Ph::FamStart;
}

// A fixed transition's measurement also marks the record in flight (cur_, K2_SPECROWS): measured, and failed (the aggregate's own
// judgement, the bracket counted), so the per-transition rows (chargertest/spec_rows.hpp) agree with the check's cell. A programmable
// move's goes to Env::on_apdo as well.
void Engine::meas(Check c, const Meas& m, bool also_bad) {
    if (fam_ == Family::Pps && w_ < L_.n_prog && win_epr(prog())) c = eavs_of(c);   // an EPR AVS window files under its own checks
    const bool bad = agg_[static_cast<std::size_t>(c)].add(def(c).kind, m, also_bad);
    // The matrix files a step's measurements under the level asked for (a fixed step: its target PDO; a programmable move: its APDO; a
    // keep-alive wait: the level it waits at).
    if (fam_ == Family::Transitions || fam_ == Family::Pps || fam_ == Family::PpsKeepAlive || fam_ == Family::EprKeepAlive) pb_->mx.add(c, tgt_pos_, bad);
#if K2_SPECROWS
    if (const std::uint8_t b = tr_bit(c)) {
        cur_.seen = static_cast<std::uint8_t>(cur_.seen | b);
        if (bad) cur_.fails = static_cast<std::uint8_t>(cur_.fails | b);
    }
#endif
    if (prog_meas_ || owns(Family::Pps, c)) env_->on_apdo(c, m);   // the flag: the shared Accept and the PPS_Status asks of a move
}

void Engine::judge_move(const ProgMove& mv, const StepOut& o, const Edges& e, const Snapshot& s, PassRec& r) {
    prog_meas_ = true;
    judge_prog(mv, o, e, s, r);
    prog_meas_ = false;
}

void Engine::skip_family(Family f, Skip why) {
    for (std::size_t k = 0; k < kChecks; ++k) if (owns(f, Check(k))) skip(Check(k), why);
    // A family cut short (or left out): its levels' unmeasured cells read skip, not "not applicable".
    const bool cut = why == Skip::Refused || why == Skip::Stopped || why == Skip::NotReached || why == Skip::NotSelected || why == Skip::SelfPowered;
    if (cut && f <= Family::Pps) skip_cols(pb_->mx.cols_of(f == Family::Pps ? kColPps | kColAvs | kColEavs : kColFix));
}

void Engine::skip_cols(std::uint32_t cols) { pb_->mx.skip_cols = static_cast<std::uint16_t>(pb_->mx.skip_cols | cols); }

// The keep-alives go out again (nothing to do when they were not held back).
void Engine::unsilence() {
    if (!silenced_) return;
    env_->keepalive_silence(Silence::Off);
    silenced_ = false;
}

// Waits for the 5 V contract to come back.
void Engine::recover_begin(std::uint32_t now) {
    ph_ = Ph::Recover;
    phase_t_ = now;
    asked_ = false;
}

void Engine::next_family() {
    // A single-item family that ran (it set its item) is judged for the group; the PPS / EPR timeout also remember the level they stood on.
    if (jd_ && items_ && fam_ >= Family::PpsKeepAlive && fam_ < Family::Count) {
        jd_->fams = static_cast<std::uint8_t>(jd_->fams | 1u << static_cast<unsigned>(fam_));
        if (fam_ == Family::PpsKeepAlive) jd_->ka[0] = ka_word(false);
        if (fam_ == Family::EprKeepAlive) jd_->ka[1] = ka_word(true);
    }
    fam_ = Family(static_cast<std::uint8_t>(fam_) + 1);
    item_ = items_ = 0;
    ph_ = Ph::FamStart;
}

// The next level to ask for and the phase that asks; until it settles the guard allows the higher of the two levels.
void Engine::aim(std::uint8_t pos, std::int32_t mv, std::int32_t from_mv, Ph ph, std::uint32_t now) {
    tgt_pos_ = pos;
    tgt_mv_ = static_cast<std::uint16_t>(mv);
    lvl_mv_ = sat16(level_mv(pos, tgt_mv_));
    tgt_type_ = pdo(pos).type;
    allowed_mv_ = std::max(from_mv, std::int32_t(lvl_mv_));
    phase_t_ = now;
    sent_ = false;
    ph_ = ph;
}

// The level the output may still be at: the contract's, or VBUS itself when a probe level was read before a slow fall got there.
std::int32_t Engine::held_mv(const Snapshot& s) const {
    const std::int32_t cur = s.pos ? level_mv(s.pos, s.mv) : 5000;
    return ph_ == Ph::Probe ? std::max(cur, s.vbus_mv) : cur;
}

void Engine::go(std::uint8_t pos, std::uint16_t mv, After a, std::uint32_t now) {
    after_ = a;
    band_since_ = 0;
    const Snapshot s = env_->snapshot();
    ema_mv_ = s.vbus_mv;
    const bool there = s.state == pd::SinkState::Ready && s.pos == pos && (mv == 0 || s.mv == mv);
    aim(pos, mv, held_mv(s), there ? Ph::Settle : Ph::Goto, now);
}

// true = queued. A Busy sink is retried for kBusyMs; any other refusal (over the ceiling, bad choice) is a refused level.
bool Engine::send(std::uint32_t now) {
    const Snapshot s = env_->snapshot();
    pd::Choice c;
    c.pos = tgt_pos_;
    c.mv = tgt_mv_;
    const pd::Err e = env_->request(c);
    if (e == pd::Err::Ok) {
        note_act(Act::Request, c.pos, static_cast<std::uint16_t>(c.mv), now);
        sent_ = true;
        left_ready_ = false;
        send_t0_ = now;
        accept0_ = answered_at(s);
        hard0_ = s.hard_resets;
        wait_mv_ = sat16(s.vbus_mv);
        rej0_ = s.rejects_rx;
        wait0_ = s.waits_rx;
        return true;
    }
    if (e != pd::Err::Busy || now - phase_t_ > kBusyMs) refused(now);
    return false;
}

int Engine::outcome(const Snapshot& s) const {
    if (s.hard_resets != hard0_) return -2;   // the K2 Hard Reset the source (no Accept / PS_RDY in time)
    if (!s.attached) return -2;
    if (s.state == pd::SinkState::Ready) {
        if (s.result == pd::SinkResult::Ok && answered_at(s) != accept0_ && s.pos == tgt_pos_) return 1;
        // The counters, not a state change: a Reject can come and go between two polls.
        if (s.rejects_rx != rej0_ || (s.result == pd::SinkResult::WaitExhausted && s.waits_rx != wait0_)) return -1;
        return 0;
    }
    if (s.state == pd::SinkState::Failed || (left_ready_ && s.state == pd::SinkState::Idle)) return -2;
    return 0;
}

bool Engine::settled(const Snapshot& s) const {
    const std::int32_t t = level_mv(tgt_pos_, tgt_mv_);
    if (programmable(tgt_pos_)) return s.vbus_mv >= pd::programmable_floor_mv(t) && s.vbus_mv <= pd::programmable_ceiling_mv(t);
    return in_band(s.vbus_mv, t);
}

// A setup level the source would not give (Reject / Wait / refused by the sink): the family ends here, back to 5 V.
void Engine::refused(std::uint32_t now) {
    if (ph_ == Ph::Probe || (after_ == After::Probe && ph_ == Ph::Goto)) { probe_refused(now); return; }
    env_->on_note(K2_P("level refused"));
    env_->capture_stop();
    if (after_ == After::Family && ph_ == Ph::Goto) { finish(Stop::Stuck, now); return; }   // even 5 V refused: nothing to restore to
    if (fam_ == Family::Transitions) {   // that level is left out, the walk goes on with the pairs that do not touch it
        for (std::uint8_t k = 0; k < L_.n_fixed; ++k) if (L_.fixed[k] == tgt_pos_) bad_ = static_cast<std::uint8_t>(bad_ | 1u << k);
        if (tgt_pos_) skip_cols(1u << (tgt_pos_ - 1));   // its cells read skip
        if (ph_ == Ph::Measure) {
            cur_.flags |= kTrRefused;
            transition_end(now);
        } else {
            measure_begin(now);
        }
        return;
    }
    skip_family(fam_, Skip::Refused);
    restore(now);
}

// The level asked for was Accepted and its PS_RDY never came. large: over the small step (a setup move is judged by the longest limit).
void Engine::never_rdy(bool large) {
    const bool avs = tgt_type_ == pd::PdoType::Avs, epr = epr_pos(tgt_pos_);
    if (tgt_type_ == pd::PdoType::Fixed) {
        meas(Check::PsRdyTime, {kNever, 0, 0, std::int32_t((epr || (cur_.flags & kTrEpr) ? pd::spec::kSrcTransReqEprMs : pd::spec::kSrcTransReqSprMs) * 1000), tgt_pos_, 0});
        return;
    }
    const std::int32_t ms = !avs && !large ? std::int32_t(pd::spec::kSrcTransReqSprMs) : step_limit_ms(avs, large, epr);
    meas(avs ? Check::AvsPsRdy : Check::PpsPsRdy,
         {kNever, 0, 0, (ms + std::int32_t(pd::spec::kPsRdyWireOverheadMs)) * 1000, tgt_pos_, static_cast<std::uint8_t>(tgt_mv_ / 100)});
}

// The contract went (the K2's own Hard Reset after a missing answer, a detach): wait for a 5 V contract, then the next family.
void Engine::lost(const Snapshot& s, std::uint32_t now) {
    env_->on_note(K2_P("contract lost"));
    // The sink gave up on the PS_RDY after an Accept (its tPSTransition timeout; an abort of the K2's own has another result): that is the
    // measurement of a measured move at once. A setup move (Goto, a probe level) counts only when its output stayed up: one that went off
    // is a pulled plug or a known pattern (pps-off-at-no-load, latch-off-low-pps). When the K2 sent a Hard Reset it waits for the source to
    // be back (recover), as a plug pulled on a slow output looks the same until then.
    if (s.result == pd::SinkResult::Timeout && s.accept_at && s.accept_at != accept0_) {
        if (ph_ == Ph::Measure || ph_ == Ph::Frozen) {
            never_rdy(pdspec::large_step(tgt_type_ == pd::PdoType::Avs, std::abs(tgt_mv_ - from_mv_)));
        } else if ((ph_ == Ph::Goto || (ph_ == Ph::Probe && !pb_->v.acc)) && wait_mv_ >= kNeverUpMv) {
            cur_ = {};
            never_pend_ = s.hard_resets != hard0_;
            if (!never_pend_) never_rdy(tgt_type_ == pd::PdoType::Avs);
        }
    }
    unsilence();
    env_->capture_stop();
    if (ph_ == Ph::Probe && pb_->v.judge) move_meas(pb_->v.bits | kEnReset);   // an entry / handoff that cost the contract: its finding
    toggle_drain(true);
    const bool restoring = (ph_ == Ph::Goto || ph_ == Ph::Settle) && after_ == After::Family;   // nothing of the family left
    bool ended = !restoring;
    // A host-powered K2 survives the reset: the programmable family notes the level, recovers and goes on from the next step, at most
    // kMaxResumes times per pass (R10 counts every reset). In a probe stage the next reset ends that stage, not the family: the passes
    // ran before the probes existed and must not be lost to them. A self-powered K2 does not survive it; an EPR AVS window would need
    // EPR mode again: both keep the old way (the family ends).
    const bool epr_win = (pr_ == Pr::None || pr_ >= Pr::Zoom) && w_ < L_.n_prog && win_epr(prog());
    if (fam_ == Family::Pps && !self_ && !epr_win && (pb_->v.resumes < kMaxResumes || pr_ != Pr::None)) {
        const bool spent = pb_->v.resumes >= kMaxResumes;
        ++pb_->v.resumes;
        if (resumes_run_ < 0xFF) ++resumes_run_;
        rs_ = pr_ != Pr::None ? (spent ? Rs::ProbeStop : Rs::Probe)
                              : after_ == After::PpsSteps && (ph_ == Ph::Goto || ph_ == Ph::Settle) ? Rs::PassStart : Rs::Pass;
        env_->on_resume(tgt_pos_, tgt_mv_, pb_->v.resumes);
        hold_want_ = false;
        resume_ = true;
        ended = rs_ == Rs::ProbeStop;
    } else {
        skip_family(fam_, Skip::Stopped);
        after_ = After::Family;
    }
    // With no Hard Reset of the K2's, the source may have dropped the contract on its own: recover() counts that once VBUS was dark and
    // the source is back. A source that stays dark reads as an unplug (the run ends on it, nothing counted).
    const std::uint16_t at = tgt_pos_ ? lvl_mv_ : 5000;   // nothing asked yet: the attach's own 5 V
    lost_a_ = static_cast<std::uint8_t>(((tgt_pos_ ? tgt_pos_ : 1) & kLossPos) | (at >= 25600 ? kLossHigh : 0) | (ended ? kLossEnded : 0));
    lost_b_ = static_cast<std::uint8_t>(at / 100);
    lost_pend_ = s.hard_resets == hard0_;
    lost_dark_ = s.vbus_mv >= 0 && s.vbus_mv < pd::spec::kVSafe0VMaxMv;
    recover_begin(now);
}

// The loss source_reset names: the last one, but one that ended a family or stage stays over later ones that did not.
void Engine::note_loss() {
    if ((loss_a_ & kLossEnded) && !(lost_a_ & kLossEnded)) {
        loss_a_ = static_cast<std::uint8_t>(loss_a_ | (lost_a_ & kLossCut));
        return;
    }
    loss_a_ = static_cast<std::uint8_t>(lost_a_ | (loss_a_ & kLossCut));
    loss_b_ = lost_b_;
}

void Engine::restore(std::uint32_t now) { go(1, 0, After::Family, now); }

// The programmable family's checks no window can run read their reason; a kind not selected reads "not selected" (the finish() sweep of
// the families). False = no window at all.
bool Engine::prog_offered() {
    bool pps = false, avs = false, eavs = false;
    std::uint8_t spr_wins = 0;   // the windows entry and handoff run on (no EPR AVS: it needs EPR mode, not a 5 V contract)
    for (std::uint8_t k = 0; k < L_.n_prog; ++k) {
        const Prog& p = L_.prog[k];
        if (!win_has(p)) continue;   // (a window an earlier list swept still counts as offered)
        const bool epr = win_epr(p);
        (p.kind == ProgKind::Pps ? pps : epr ? eavs : avs) = true;
        if (!epr) ++spr_wins;
    }
    const bool epr_cable = cable_.id ? cable_.epr() : env_->epr_proof();
    for (std::size_t k = 0; k < kChecks; ++k) {
        const Check c = Check(k);
        if (!owns(Family::Pps, c)) continue;
        std::uint16_t fams = kFamPps;
        Skip why = pps ? Skip::None : Skip::NoPps;
        if (probe_move_check(c)) {
            fams = kFamPps | kFamAvs;
            why = spr_wins == 0 ? Skip::NoPps : c == Check::ApdoHandoff && spr_wins < 2 ? Skip::OneLevel : Skip::None;
        } else if (eavs_check(c)) {
            fams = kFamEprAvs;
            why = eavs ? Skip::None : epr_cable ? Skip::NoAvs : Skip::NoEprProof;
        } else if (avs_check(c)) {
            fams = kFamAvs;
            why = avs ? Skip::None : Skip::NoAvs;
        }
        skip(c, mask_ & fams ? why : Skip::NotSelected);
    }
    return pps || avs || eavs;
}

void Engine::begin_family(std::uint32_t now) {
    if (fam_ == Family::Count) { limit_begin(now); return; }
    const bool pps_ka = fam_ == Family::PpsKeepAlive, epr_ka = fam_ == Family::EprKeepAlive;
    const bool single = fam_ >= Family::PpsKeepAlive;   // one item: a timeout, the Hard Reset, the detach
    // The one item's level and what is done there.
    std::uint8_t pos = L_.top_spr ? L_.top_spr : 1;
    std::int32_t mv = 0;
    After then = fam_ == Family::HardReset ? After::HardReset : After::Detach;
    Skip why = Skip::None;
    if (!(mask_ & unit_bits(fam_))) {
        why = Skip::NotSelected;
    } else if (single && jd_ && (jd_->fams >> static_cast<unsigned>(fam_) & 1) &&
               (pps_ka ? jd_->ka[0] == ka_word(false) : !epr_ka || jd_->ka[1] == ka_word(true))) {
        why = Skip::NotSelected;   // an earlier list of the group judged it (the timeouts: only when their level is the same one)
    } else if (single && self_) {
        why = Skip::SelfPowered;   // a K2 on the charger's VBUS survives no reset (ROADMAP: resume them after the reset)
    } else if (fam_ == Family::Transitions) {
        if (L_.n_fixed < 2) {
            why = Skip::OneLevel;
        } else {
            items_ = static_cast<std::uint8_t>(walk_.len - 1);
            env_->on_item(fam_, 0, items_);
            measure_begin(now);
            return;
        }
    } else if (fam_ == Family::Pps) {
        if (!prog_offered()) { next_family(); return; }
        items_ = 0;
        for (w_ = 0; w_ < L_.n_prog; ++w_) if (win_sel(L_.prog[w_])) items_ = static_cast<std::uint8_t>(items_ + window_passes(L_.prog[w_]));
        w_ = 0;
        if (!win_sel(prog()) && !win_next()) { next_family(); return; }
        env_->on_item(fam_, 0, items_);
        probe_stage(Pr::Entry, now);   // entry and handoff first, from the 5 V contract the family starts on; then the passes
        return;
    } else if (pps_ka) {
        // The first PPS window, at 5 V when it reaches it (else its nearest end): the level the source keeps longest.
        const Prog* p = nullptr;
        for (std::uint8_t k = 0; k < L_.n_prog && !p; ++k) if (L_.prog[k].kind == ProgKind::Pps) p = &L_.prog[k];
        if (p) {
            pos = p->pos;
            mv = kPpsKaMv < p->lo ? p->lo : kPpsKaMv > p->hi ? p->hi : kPpsKaMv;
            then = After::PpsKa;
        } else {
            why = Skip::NoPps;
        }
    } else if (epr_ka) {
        // No level: no EPR offered, no cable proof, or (with the proof) no EPR list heard or no EPR level at or below the cap.
        if (L_.epr_ka == 0) why = L_.epr_offered && !env_->epr_proof() ? Skip::NoEprProof : Skip::NoEpr;
        pos = L_.epr_ka;
        then = After::EprKa;
    }
    if (why != Skip::None) {
        skip_family(fam_, why);
        next_family();
        return;
    }
    items_ = 1;
    env_->on_item(fam_, 0, 1);
    go(pos, static_cast<std::uint16_t>(mv), then, now);
}

void Engine::after(const Snapshot& s, std::uint32_t now) {
    switch (after_) {
        case After::Measure: measure_begin(now); return;
        // A point reached by a move that is not of the pass's own step class (the window entry, a jump between windows, the landing of a
        // slam) is NOT a reference for the monotonic / track comparison: a source may land such a jump up to vPpsValid off and hold the
        // landing until the next request (UGREEN Nexode Air: 95 mV high), and the first in-window step then looks like a fall of it. The
        // first in-window result (judge_prog) is the first reference; the entry point is only a place to start from.
        case After::PpsSteps:   // at the window's minimum: the first pass starts here
            cur_mv_ = tgt_mv_;
            prev_valid_ = false;
            pass_begin(now);
            return;
        case After::PpsNext:    // a setup move, or a measured one that ended outside its band, has settled
            cur_mv_ = tgt_mv_;
            prev_valid_ = false;
            prog_next(now);
            return;
        case After::PpsKa:
        case After::EprKa: {
            const bool epr = after_ == After::EprKa;
            if (epr && !s.epr_mode) { skip_family(fam_, Skip::Refused); restore(now); return; }
            env_->keepalive_silence(epr ? Silence::Epr : Silence::Pps);
            silenced_ = true;
            // tPPSTimeout runs from the GoodCRC of the last Request; the EPR timer from the last EPR_KeepAlive: the sink's stamp, or
            // (none known) a bracket of one keep-alive period.
            const bool unknown = epr && !s.epr_ka_at;
            ka_t0_ = unknown ? now : epr ? s.epr_ka_at : request_origin(s);
            ka_extra_ = unknown ? pd::kEprKeepAliveMs : epr ? 0 : origin_slack(s);
            hr0_ = s.source_hard_resets;
            ph_ = Ph::KaWait;
            phase_t_ = now;
            return;
        }
        case After::HardReset:
            tm_.hr_from_mv = static_cast<std::uint16_t>(s.vbus_mv < 0 ? 0 : s.vbus_mv);
            hr_epr_ = s.epr_mode;   // a reset that leaves EPR mode has the longer tSrcRecover
            caps0_ = s.caps_rx;
            track_.start(now);
            if (!env_->hard_reset()) { skip_family(fam_, Skip::Refused); restore(now); return; }
            note_act(Act::HardReset, 0, 0, now);
            ph_ = Ph::ResetWatch;
            phase_t_ = now;
            return;
        case After::Detach:
            tm_.det_from_mv = static_cast<std::uint16_t>(s.vbus_mv < 0 ? 0 : s.vbus_mv);
            detach_begin(now);
            note_act(Act::Detach, 0, 0, now);
            return;
        case After::Family: next_family(); return;
        case After::Probe:
            cur_mv_ = programmable(tgt_pos_) ? tgt_mv_ : 0;
            probe_next(now);
            return;
    }
}

// ---- fixed transitions ----

void Engine::measure_begin(std::uint32_t now) {
    // Pairs that touch a refused level are left out (each counted once, as refused).
    while (item_ + 1 < walk_.len && ((bad_ >> walk_.node[item_] & 1) || (bad_ >> walk_.node[item_ + 1] & 1) || pair_judged(item_))) {
        ++item_;
        if (item_ < items_) env_->on_item(fam_, item_, items_);   // past the last item there is nothing to announce
    }
    if (item_ + 1 >= walk_.len) { restore(now); return; }
    const std::uint8_t from = node(item_), to = node(item_ + 1);
    const Snapshot s = env_->snapshot();
    if (s.state != pd::SinkState::Ready || s.pos != from) { go(from, 0, After::Measure, now); return; }   // a setup step (after a refusal)
    cur_ = {};
    cur_.from = from;
    cur_.to = to;
    if (from >= 8 || to >= 8) cur_.flags |= kTrEpr;
    from_mv_ = pdo(from).max_mv;
    captured_ = env_->capture_start(kPostFixedUs);
    if (captured_) env_->capture_label(to, pdo(to).max_mv, n_tr_, false);
    if (!captured_) {   // the capture is busy (another tool holds it): the timings come from the sink's stamps and live polling
        cur_.flags |= kTrNoCapture;
        for (const Check c : {Check::SrcStart, Check::PsRdyEarly, Check::PsRdyLow, Check::Overshoot}) skip(c, Skip::NoCapture);
    }
    from_us_ = s.now_us;
    aim(to, 0, from_mv_, Ph::Measure, now);
}

// Request -> Accept and Accept -> PS_RDY: the sink's edge stamps when they are real and credible, else the capture's markers, else the
// sink's ms stamps. The PS_RDY goes to rdy (PsRdyTime for a fixed step, PpsPsRdy / AvsPsRdy for a programmable one) against rdy_lim_us;
// returned for the records. Only the edge stamps are exact: the rest are main-loop read times (judge_time).
Engine::Lat Engine::latencies(const Edges& e, const Snapshot& s, Check rdy_c, std::int32_t rdy_lim_us, std::uint8_t a, std::uint8_t b) {
    Lat l;
    std::uint32_t req = e.req_us, acc = e.accept_us, rdy = e.psrdy_us;
    bool have_acc = e.accept, have_rdy = e.psrdy;
    bool acc_exact = false, rdy_exact = false;
    if ((s.req_us & 1) && (s.accept_us & 1) && s.accept_us - s.req_us >= kSuspectAcceptUs && s.accept_us - s.req_us < 1000000) {
        req = s.req_us; acc = s.accept_us; have_acc = true; acc_exact = l.acc_exact = true;
        if (s.ps_rdy_us & 1) { rdy = s.ps_rdy_us; have_rdy = static_cast<std::int32_t>(rdy - acc) > 0; rdy_exact = true; }
    }
    std::int32_t acc_gap = 0, rdy_gap = 0;
    if (!have_acc && s.accept_at != accept0_ && s.accept_at - send_t0_ < 1000) {
        // No edge stamp and no capture marker for the Accept (inferred from the trace: it is read behind the GoodCRC of the same service
        // pass, which takes the only stamp). The sink's ms stamps still time it, to a service pass: Request = send(), PS_RDY = its own read.
        // Everything of the capture's own (microsecond) PS_RDY is dropped: it must not be mixed with a millisecond Accept.
        have_acc = true; have_rdy = false;
        acc_gap = kMsFallbackAcceptGapUs;
        l.acc_us = (s.accept_at - send_t0_) * 1000;
    }
    if (have_acc) {
        l.acc = true;
        if (!acc_gap) l.acc_us = acc - req;
        judge_time(Check::AcceptTime, {std::int32_t(l.acc_us), acc_gap, 0, std::int32_t(pd::spec::kAcceptSpecLimitMs * 1000), a, b}, acc_exact);
    }
    if (have_acc && !have_rdy && s.accept_at && s.accept_at != accept0_ && s.ps_rdy_at && static_cast<std::int32_t>(s.ps_rdy_at - s.accept_at) >= 0) {
        // The PS_RDY came but left no edge stamp (another frame's interrupt took it) and no capture marker, or its Accept is a ms stamp:
        // the sink's ms stamps time it (ps_rdy_at is 0 while inferred or not come yet).
        have_rdy = true;
        rdy_exact = false;
        rdy_gap = kMsFallbackRdyGapUs;
        l.rdy_us = (s.ps_rdy_at - s.accept_at) * 1000;
    }
    if (have_acc && have_rdy) {
        l.rdy = true;
        if (!rdy_gap) l.rdy_us = rdy - acc;
        l.rdy_exact = rdy_exact;
        l.rdy_gap = rdy_gap;
        const Meas m{std::int32_t(l.rdy_us), rdy_gap, 0, rdy_lim_us, a, b};
        if (judge_time(rdy_c, m, rdy_exact)) l.rdy_bad = !pdspec::passes(Kind::Max, m);
        else l.rdy_unjudged = true;
    } else if (have_acc && !acc_gap) {   // (the ms fallback cannot tell "never" from an inferred PS_RDY: no value, not a failure)
        l.never = l.rdy_bad = true;
        meas(rdy_c, {kNever, 0, 0, rdy_lim_us, a, b});   // the contract was taken without a PS_RDY
    }
    return l;
}

bool Engine::judge_time(Check c, const Meas& m, bool exact) {
    if (!exact) {
        cur_.flags |= kTrSuspectStamp;
        if (!pdspec::passes(def(c).kind, m)) {
            bump_sat(suspect_);
            return false;
        }
    }
    meas(c, m);
    return true;
}

void Engine::measure_done(const Snapshot& s, std::uint32_t now) {
    Edges e = captured_ ? env_->capture_edges(from_us_) : Edges{};
    if (fam_ == Family::Pps) {
        // The level must hold from the step's own transition limit on (the stable check's steady part).
        const bool avs = prog().kind == ProgKind::Avs;
        const auto steady = std::uint32_t(step_limit_ms(avs, pdspec::large_step(avs, std::abs(tgt_mv_ - from_mv_)), epr_pos(tgt_pos_))) * 1000;
        const StepOut o = captured_ && e.accept ? env_->capture_step({e.accept_us, from_mv_, tgt_mv_, steady, e.psrdy_us, e.psrdy}) : StepOut{};
        env_->capture_stop();
        PassRec scratch;
        PassRec* slot = pass_slot();
        judge_move({tgt_pos_, avs, cls_, from_mv_, tgt_mv_}, o, e, s, slot ? *slot : scratch);
        if (hold_want_) {
            hold_want_ = false;
            if (holds_pass_ < 0xFF) ++holds_pass_;
            if (holds_ < 0xFFFF) ++holds_;
            hold_.start();
            ph_ = Ph::Hold;
            phase_t_ = now;
            return;
        }
        // Not inside the new band by the end of the window (an unloaded fall can be slow): the next move starts once VBUS is there, and
        // its monotonic check has no level to compare with.
        // The contract is already the new level while VBUS still falls from the old one: the guard keeps the old level until Settle
        // sees the new band, or its kSettleMaxMs runs out (then VBUS still over the new level's limit is the overvoltage stop).
        if (!o.band.seen && !o.settled) {
            prev_valid_ = false;
            go(tgt_pos_, tgt_mv_, After::PpsNext, now);
            if (from_mv_ > allowed_mv_) allowed_mv_ = from_mv_;
            return;
        }
        prog_next(now);
        return;
    }
    const bool epr = (cur_.flags & kTrEpr) != 0;
    const Lat l = latencies(e, s, Check::PsRdyTime, std::int32_t((epr ? pd::spec::kSrcTransReqEprMs : pd::spec::kSrcTransReqSprMs) * 1000),
                            cur_.from, cur_.to);
    if (l.acc) cur_.accept_100us = static_cast<std::uint16_t>(l.acc_us / 100 > 0xFFFE ? 0xFFFE : l.acc_us / 100);
    if (l.rdy) cur_.psrdy_ms = static_cast<std::uint16_t>(l.rdy_us / 1000 > 0xFFFE ? 0xFFFE : l.rdy_us / 1000);
    TransitionOut o{};
    if (captured_ && e.accept) o = env_->capture_transition({e, from_mv_, pdo(cur_.to).max_mv});
    env_->capture_stop();
    judge_transition(o, e, l.acc_exact, now);
}

void Engine::band_meas(std::int32_t us, std::int32_t gap_us) {
    const bool up = pdo(cur_.to).max_mv > from_mv_, epr = (cur_.flags & kTrEpr) != 0;
    meas(up ? Check::RiseTime : Check::FallTime,
         {us, gap_us, 0, std::int32_t((epr ? pd::spec::kInBandEprMs : pd::spec::kInBandSprMs) * 1000), cur_.from, cur_.to});
}

void Engine::level_meas(std::int32_t mv) {
    const std::int32_t to_mv = pdo(cur_.to).max_mv;
    meas(Check::Accuracy, {mv, 0, band_lo(to_mv), band_hi(to_mv), cur_.from, cur_.to});
    cur_.final_mv = static_cast<std::uint16_t>(mv);
}

void Engine::judge_transition(const TransitionOut& o, const Edges& e, bool acc_exact, std::uint32_t now) {
    const std::int32_t to_mv = pdo(cur_.to).max_mv;
    const bool up = to_mv > from_mv_;
    const std::uint8_t a = cur_.from, b = cur_.to;
    cur_.gap_ms = static_cast<std::uint8_t>(o.max_gap_us / 1000 > 255 ? 255 : o.max_gap_us / 1000);
    if (o.start.seen) {
        // From the capture's Accept marker: a late read (no edge) shortens it, so only a pass on it stands.
        judge_time(Check::SrcStart, {std::int32_t(o.start.us), std::int32_t(o.start.gap_us), std::int32_t(pd::spec::kSrcTransitionMinMs * 1000), 0, a, b},
                   acc_exact);
        cur_.start_ms = static_cast<std::uint16_t>(o.start.us / 1000);
    }
    if (o.psrdy_known) {
        cur_.psrdy_mv = static_cast<std::uint16_t>(o.vbus_at_psrdy_mv);
        if (up) meas(Check::PsRdyLow, {o.vbus_at_psrdy_mv, 0, band_lo(to_mv), 0, a, b});
        else meas(Check::PsRdyEarly, {o.vbus_at_psrdy_mv, 0, 0, band_hi(to_mv), a, b});
    }
    if (e.accept && captured_) {
        cur_.peak_mv = static_cast<std::uint16_t>(o.peak_mv < 0 ? 0 : o.peak_mv);
        if (up) meas(Check::Overshoot, {o.peak_mv, 0, -kOpenLimit, band_hi(to_mv) + std::int32_t(pd::spec::kVSrcValidExtraMv), a, b});
        else meas(Check::Overshoot, {o.peak_mv, 0, band_lo(to_mv) - std::int32_t(pd::spec::kVSrcValidExtraMv), kOpenLimit, a, b});
    }
    if (o.band.seen) {
        band_meas(std::int32_t(o.band.us), std::int32_t(o.band.gap_us));
        cur_.band_ms = static_cast<std::uint16_t>(o.band.us / 1000);
        if (o.final_valid) level_meas(o.final_mv);
        transition_end(now);
        return;
    }
    // Not in the band by the end of the capture (an unloaded fall can take seconds): follow it live, at poll resolution.
    live_t_ = now;
    live_n_ = 0;
    live_first_ = true;
    ph_ = Ph::LiveBand;
    phase_t_ = now;
}

void Engine::live_band(const Snapshot& s, std::uint32_t now) {
    const bool first = live_first_;
    live_first_ = false;
    if (in_band(s.vbus_mv, pdo(cur_.to).max_mv)) {
        // Already in the band at the first look (no capture to show the entry): the entry was somewhere after the Accept, so the
        // value is only an upper end and the whole of it is the bracket (a pass is sure, a fail cannot happen).
        if (live_n_++ == 0) { live_t_ = now; live_unseen_ = first; }
        if (live_n_ < kLiveBandPolls) return;
        const std::uint32_t ms = live_t_ - s.accept_at;
        if (s.accept_at) {
            band_meas(std::int32_t(ms * 1000), std::int32_t((live_unseen_ ? ms : poll_gap_ + kVbusPeriodMs) * 1000));
            cur_.band_ms = static_cast<std::uint16_t>(ms > 0xFFFE ? 0xFFFE : ms);
        }
        level_meas(s.vbus_mv);
    } else {
        live_n_ = 0;
        if (now - phase_t_ <= kLiveBandMaxMs) return;
        band_meas(kNever, 0);
        env_->on_note(K2_P("level not reached"));
    }
    cur_.flags |= kTrLiveBand;
    transition_end(now);
}

// ---- programmable sweep (PPS and SPR AVS) ----
// Per window (plan.hpp Prog) the classes 0..3 in order, each a Sweep from the window's minimum up and back to it. A measured move is
// captured and judged (judge_prog); a setup move (between the 20 mV windows) is a plain go() + settle. A PPS pass asks Get_PPS_Status at
// its top (before the first move down) and at its end.

const Prog& Engine::prog() const { return L_.prog[w_]; }

void Engine::pass_go(std::uint32_t now) {
    const PassStep st = pass_step(prog(), wp_);
    const std::int32_t start = part_lo(prog(), st.part);
    if (cur_mv_ != start || tgt_pos_ != prog().pos) { go(prog().pos, static_cast<std::uint16_t>(start), After::PpsSteps, now); return; }
    pass_begin(now);
}

void Engine::pass_begin(std::uint32_t now) {
    const Prog& p = prog();
    const PassStep st = pass_step(p, wp_);
    cls_ = st.cls;
    part_ = st.part;
    rec_ = base_ + cls_;
    sw_ = make_sweep(p, cls_, fine_, part_);
    have_pend_ = false;
    holds_pass_ = 0;
    pb_->v.resumes = 0;
    toggle_drain(true);
    pb_->ud.fill(0);   // every level: not reached on the way up
    pb_->v.ud_based = false;
    pb_->v.ud_lo = static_cast<std::uint16_t>(part_lo(p, part_));
    dir_ = 0;
    asked_top_ = false;
    fit_.start(p.lo);
    steps_.start(step_mv(p.kind, cls_), p.kind == ProgKind::Avs);
    if (cls_ == 0) step_base_.start();   // a window's first pass; a later class starts from the last one's final level, as prev_mv_
    range_.start(part_lo(p, part_));   // a pass above 5 V claims no bottom under it
    if (part_ != Part::Sub) {   // the part under 5 V adds to the record its class made above it
        PassRec r;
        r.pos = p.pos;
        r.cls = static_cast<std::uint8_t>(cls_ | (p.kind == ProgKind::Avs ? kPassAvs : 0));
        r.lo_mv = static_cast<std::uint16_t>(p.lo);
        r.hi_mv = static_cast<std::uint16_t>(p.hi);
        r.min_delta_mv = 0x7FFF;
        r.over_mv = -0x7FFF;
        if (std::uint8_t* m = pass_raw()) ::new (m) PassRec(r);
    }
    prog_next(now);
}

void Engine::prog_next(std::uint32_t now) {
    const bool pps = prog().kind == ProgKind::Pps;
    Move m;
    if (have_pend_) {
        m = pend_;
        have_pend_ = false;
    } else if (!sw_.next(m)) {
        if (pps && !asked_end_) { asked_end_ = true; status_begin(now); return; }
        asked_end_ = false;
        pass_end(now);
        return;
    }
    if (!m.measured) {   // a setup move: the detector's run of levels ends here
        toggle_drain(true);
        go(prog().pos, static_cast<std::uint16_t>(m.mv), After::PpsNext, now);
        return;
    }
    const std::int8_t d = m.mv > cur_mv_ ? 1 : -1;
    if (pps && dir_ == 1 && d == -1 && !asked_top_) {   // the top of the pass: ask before the first move down
        asked_top_ = true;
        pend_ = m;
        have_pend_ = true;
        status_begin(now);
        return;
    }
    if (dir_ && d != dir_) toggle_drain(true);   // the turn: a level reached from the other side is its own run
    dir_ = d;
    const Snapshot s = env_->snapshot();
    from_us_ = s.now_us;
    from_mv_ = cur_mv_;
    cur_mv_ = m.mv;
    aim(prog().pos, m.mv, from_mv_, Ph::Measure, now);
    const std::int32_t step = std::abs(tgt_mv_ - from_mv_);
    captured_ = env_->capture_start(!pdspec::large_step(prog().kind == ProgKind::Avs, step) ? kPostStepUs : epr_pos(tgt_pos_) ? kPostLargeEprUs : kPostLargeUs);
    if (captured_) env_->capture_label(tgt_pos_, tgt_mv_, rec_, true);
    if (!captured_)
        for (const Check c : prog_checks_meter()) skip(c == Check::PpsBand && cls_ == 0 ? Check::PpsSettle : win_epr(prog()) ? eavs_of(c) : c, Skip::NoCapture);
}

void Engine::pass_end(std::uint32_t now) {
    // The part under 5 V (run last) is not analysed on its own: its top is 5 V by design, and the main part has judged the pass.
    if (cls_ < kSlam && part_ != Part::Sub) judge_pass();
    // The part under 5 V, run after those, is what shows the output held lower: the APDO's range cell takes its bottom (b, 100 mV).
    if (part_ == Part::Sub && range_.seen()) {
        Agg& g = agg_[static_cast<std::size_t>(prog().kind == ProgKind::Avs ? Check::AvsRange : Check::PpsRange)];
        const auto lo = static_cast<std::uint8_t>(range_.eff_lo() / 100);
        if (g.n && (g.a & 0x0F) == prog().pos && lo < g.b) g.b = lo;
    }
    toggle_drain(true);
    if (part_ != Part::Sub && pass_raw()) n_pass_ = rec_ + 1;
    ++item_;
    if (item_ < items_) env_->on_item(fam_, item_, items_);   // the next pass's number; none after the last
    if (++wp_ < window_passes(prog())) { pass_go(now); return; }   // a pass ends at its part's minimum: the next one of the part starts there
    wp_ = 0;
    base_ = n_pass_;
    probe_stage(Pr::Zoom, now);   // the window's probes, then probes_end: the next window or 5 V
}

// The checks the meter feeds (a busy capture skips them).
const std::array<Check, 11>& Engine::prog_checks_meter() const {
    static constexpr std::array<Check, 11> kMeter[2] = {
        {Check::PpsMonotonic, Check::PpsAccuracy, Check::PpsBand, Check::PpsOvershoot, Check::PpsTransient, Check::PpsTrack, Check::PpsStable,
         Check::PpsGain, Check::PpsStep, Check::PpsRange, Check::PpsRdyEarly},
        {Check::AvsMonotonic, Check::AvsAccuracy, Check::AvsBand, Check::AvsOvershoot, Check::AvsTransient, Check::AvsTrack, Check::AvsStable,
         Check::AvsGain, Check::AvsStep, Check::AvsRange, Check::AvsRdyEarly}};
    return kMeter[prog().kind == ProgKind::Avs];
}

void Engine::judge_prog(const ProgMove& mv, const StepOut& o, const Edges& e, const Snapshot& s, PassRec& r) {
    const ProgMeas m = measure_prog(mv, o);
    cur_ = {};
    // PS_RDY is a received message: its limit carries the wire allowance (pd_spec_timing.hpp kPsRdyWireOverheadMs); the band does not.
    // A PPS step up to vPpsSmallStep is judged as the USB-IF source test judges it (tSrcTransReq, CTS TEST.PD.PS.SRC.2 #2; #9 checks only
    // VBUS); the spec figure (tPpsSrcTransSmall) stays a note in PpsRdySpec. A large step keeps tPpsSrcTransLarge (#10 checks both).
    const bool small_pps = !mv.avs && !m.large;
    const std::int32_t rdy_ms = (small_pps ? std::int32_t(pd::spec::kSrcTransReqSprMs) : step_limit_ms(mv.avs, m.large, epr_pos(mv.pos))) +
                                std::int32_t(pd::spec::kPsRdyWireOverheadMs);
    const Lat l = latencies(e, s, mv.avs ? Check::AvsPsRdy : Check::PpsPsRdy, rdy_ms * 1000, m.a, m.b);
    if (small_pps && l.rdy && !l.rdy_unjudged) {
        // A main-loop stamp over the spec figure may be the K2's own delay: counted suspect, left out of the note (judge_time).
        const Meas n{std::int32_t(l.rdy_us), l.rdy_gap, 0, std::int32_t(pd::spec::kPpsSmallStepMs + pd::spec::kPsRdyWireOverheadMs) * 1000, m.a, m.b};
        judge_time(Check::PpsRdySpec, n, l.rdy_exact);
    }
    if ((l.rdy && !l.rdy_unjudged) || l.never) {   // an Accept with no PS_RDY value at all (the ms fallback's inferred case) is neither
        const std::uint32_t t = l.rdy ? l.rdy_us / 100 : 0xFFFF;
        if (t > r.psrdy_100us) r.psrdy_100us = static_cast<std::uint16_t>(t > 0xFFFF ? 0xFFFF : t);
        if (l.rdy_bad) bump_sat(r.psrdy_fails);
    }
    if (!o.valid) return;
    ++r.steps;
    const auto sat = [](std::int32_t us) { return static_cast<std::uint16_t>(us >= kNever || us / 100 > 0xFFFE ? 0xFFFE : us / 100); };
    // In the band (classes 1..3) / on the final level (the 20 mV class: unverified, the meter's floor).
    meas(m.band_c, m.band);
    const std::uint16_t t = m.band.value >= kNever ? 0xFFFF : sat(m.band.value);
    if (t > r.band_100us) r.band_100us = t;
    if (!pdspec::passes(Kind::Max, m.band)) bump_sat(r.band_fails);
    // Overshoot / undershoot beyond vPpsNew + vPpsValid (vAvsNew + vAvsValid), on the side the step moves to.
    meas(m.over_c, m.over);
    const std::int32_t over = m.up ? o.peak_mv - band_hi(mv.to_mv) : band_lo(mv.to_mv) - o.peak_mv;
    if (over > r.over_mv) r.over_mv = static_cast<std::int16_t>(over > 0x7FFF ? 0x7FFF : over);
    if (!pdspec::passes(Kind::Range, m.over)) bump_sat(r.over_fails);
    // How long VBUS left the band again after entering it (tPpsTransient / tAvsTransient); one sample of bracket.
    if (m.trans_known) {
        meas(m.trans_c, m.trans);
        if (sat(m.trans.value) > r.out_100us) r.out_100us = sat(m.trans.value);
        if (!pdspec::passes(Kind::Max, m.trans)) bump_sat(r.out_fails);
    }
    // The level is known when VBUS ended inside the band or sat still on its final level (an offset source); a level still moving at
    // the window's end (an unloaded fall) has none to judge.
    if (!m.level_known) return;
    meas(m.acc_c, m.acc);
    if (m.rdy_known) meas(m.rdy_c, m.rdy);
    const std::int32_t err = o.final_mv - mv.to_mv;
    if (!pdspec::passes(Kind::Range, m.acc)) bump_sat(r.acc_fails);
    if (std::abs(err) > std::abs(r.worst_err_mv)) r.worst_err_mv = static_cast<std::int16_t>(err);
    lv_ = {mv, o.final_mv, o.spread_mv, o.spread_known, m.up, m.a, m.b};
    // A window that spread by more than half the stable limit (but not past it: that is a finding already), or a level that moved the
    // wrong way: one tail cannot tell a toggling output from a held one (the UGREEN's toggle period is 0.3-1 s, the tail 50 ms), so
    // watch it longer first.
    const std::int32_t lim = stable_limit_mv(mv.avs);
    const bool shaky = o.spread_known && o.spread_mv > lim;
    const bool wrong = !shaky && prev_valid_ && (m.up ? o.final_mv - prev_mv_ : prev_mv_ - o.final_mv) < -kMonoAllowMv;
    const bool doubt = !shaky && o.spread_known && o.spread_mv > stable_doubt_mv(mv.avs);
    if ((wrong || doubt) && holds_pass_ < kHoldsPerPass) {
        hold_ms_ = wrong ? kHoldLongMs : kHoldMs;
        hold_want_ = true;
        return;
    }
    // In doubt with the pass's holds used up: the window's spread may be a slow settle (UGREEN 65W near 20 V: 31-41 mV, steady over a
    // hold), so the toggle detector does not judge it; a spread no hold would have been asked for (under the doubt, over the limit) it does.
    if (doubt && unheld_ < 0xFFFF) ++unheld_;
    judge_level(r, o.spread_mv, o.spread_known, o.spread_known && !doubt ? o.spread_mv : 0);
}

// tog_spread_mv: the spread the toggle detector judges: a hold's own, or the step window's when no hold was due (judge_prog).
void Engine::judge_level(PassRec& r, std::int32_t spread_mv, bool spread_known, std::int32_t tog_spread_mv) {
    const Level& v = lv_;
    toggle_push(v.mv.to_mv, v.final_mv, tog_spread_mv, v.a);
    const std::int32_t lim = stable_limit_mv(v.mv.avs);
    if (spread_known) meas(v.mv.avs ? Check::AvsStable : Check::PpsStable, {spread_mv, 0, 0, lim, v.a, v.b});
    // An unsteady level has no one value: its own monotonic / track step and the next one's are not judged (the stable check owns the
    // finding), else the verdict would depend on the phase the tail caught. *_step judges the next one from the last steady level.
    if (spread_known && spread_mv > lim) {
        prev_valid_ = false;
        if (v.mv.cls < kSlam) step_base_.unsteady(v.mv.from_mv, v.mv.to_mv);
        return;
    }
    if (v.mv.cls < kSlam) {
        fit_.add(v.mv.to_mv, v.final_mv);   // a steady level of a pass: the gain line
        // Every pass's steps (not the slams): each move against its request, from step_base_ (the last steady level; prog_shape.hpp).
        const StepBase::Step st = step_base_.steady(v.mv.from_mv, v.mv.to_mv, v.final_mv);
        if (st.judged) {
            const StepLimits sl = step_limits(v.mv.avs, v.mv.cls, st.req_mv);
            meas(v.mv.avs ? Check::AvsStep : Check::PpsStep, {st.move_mv, 0, sl.lo, sl.hi, v.a, v.b});
            if (st.move_mv < sl.lo || st.move_mv > sl.hi) step_base_.failed();
        }
    }
    // The range wants one upward pass: the 20 mV windows (unmeasured jumps between them) are not one. From the last steady level, so an
    // unsteady one in between is bridged (prog_shape.hpp RangeTrack).
    if (v.up && v.mv.cls < kSlam && !sw_.windowed()) range_.level(v.mv.from_mv, v.mv.to_mv, v.final_mv, prev_valid_, prev_mv_);
    updown();
    if (prev_valid_) {
        const std::int32_t delta = v.up ? v.final_mv - prev_mv_ : prev_mv_ - v.final_mv;
        meas(v.mv.avs ? Check::AvsMonotonic : Check::PpsMonotonic, {delta, 0, -kMonoAllowMv, 0, v.a, v.b});
        if (delta < -kMonoAllowMv) bump_sat(r.mono_fails);
        if (delta < r.min_delta_mv) r.min_delta_mv = static_cast<std::int16_t>(delta);
        // The fine pass (20 mV PPS, 100 mV AVS): the resolution behind its moves.
        const std::int32_t req = std::abs(v.mv.to_mv - v.mv.from_mv);
        if (v.mv.cls == 0) steps_.add(delta, req, v.up);
        // The finding of pd/prog_track.hpp on an upward step (the slams judge the two ends of a window, not a sweep): the first one of
        // a pass only - after a fold every later step sits on the plateau. The value is how far the output fell behind the request.
        if (v.up && v.mv.cls < kSlam && !r.track) {
            const std::int32_t step = std::abs(v.mv.to_mv - v.mv.from_mv);
            const std::int32_t behind = pd::track_behind(v.mv.from_mv, prev_mv_, v.mv.to_mv, v.final_mv), limit = pd::track_limit(step);
            meas(v.mv.avs ? Check::AvsTrack : Check::PpsTrack, {behind, 0, 0, limit, v.a, v.b});
            if (behind > limit) r.track = 1;
        }
    } else {
        steps_.gap();
    }
    prev_mv_ = v.final_mv;
    prev_valid_ = true;
}

// The pass's shape, at its end (classes 0-2; a slam has two levels): the gain line, the effective range, the fine pass's resolution.
void Engine::judge_pass() {
    const Prog& p = prog();
    const bool avs = p.kind == ProgKind::Avs;
    const auto a = static_cast<std::uint8_t>(p.pos | cls_ << 4);
    prog_meas_ = true;
    std::int32_t gain = 0, off = 0;
    if (fit_.ready()) {
        gain = fit_.gain_e4();
        off = fit_.offset_mv();
        const std::uint8_t ob = offset_byte(off);
        meas(avs ? Check::AvsGain : Check::PpsGain, {gain, 0, -kGainLimitE4, kGainLimitE4, a, ob}, offset_bad(ob));
        if (avs && units_bug(gain)) env_->on_note(K2_P("AVS gain: units bug"));
    }
    // The effective top against the window's one less one step; hi keeps the window's bottom, b the effective one (100 mV); a bit 7 a
    // fold, bit 6 a window cut at the K2's monitor ceiling (the APDO goes higher: "K2 max"). Bit 6 is free: a pass's class is 0..2.
    if (range_.seen()) {
        const std::int32_t eff_lo = range_.eff_lo() / 100, r = resolution_mv(p.kind);
        const bool k2_max = p.hi >= static_cast<std::int32_t>(env_->cap_mv()) / r * r;
        meas(avs ? Check::AvsRange : Check::PpsRange,
             {range_.eff_hi(), 0, p.hi - step_mv(p.kind, cls_), p.lo,
              static_cast<std::uint8_t>(a | (range_.fold() ? 0x80 : 0) | (k2_max ? kRangeK2Max : 0)), static_cast<std::uint8_t>(eff_lo > 255 ? 255 : eff_lo)});
    }
    prog_meas_ = false;
    env_->on_shape(p.pos, cls_, cls_ == 0 ? steps_.resolution_mv() : 0, cls_ == 0 ? steps_.flat_run() : 0, cls_ == 0 ? steps_.jump_mv() : 0, gain, off);
}

// The hold: VBUS at poll pace until the spread passes the limit (unsteady: done) or the hold's time is over, then the level is judged.
void Engine::hold_poll(const Snapshot& s, std::uint32_t now) {
    if (s.vbus_mv >= 0) hold_.feed(s.vbus_mv);
    const bool shaky = hold_.spread() > stable_limit_mv(lv_.mv.avs);
    if (!shaky && now - phase_t_ < hold_ms_) return;
    env_->on_hold(lv_.mv.pos, static_cast<std::uint16_t>(lv_.mv.to_mv), hold_.spread(), now - phase_t_);
    PassRec scratch;
    PassRec* slot = pass_slot();
    prog_meas_ = true;
    judge_level(slot ? *slot : scratch, std::max(lv_.spread_mv, hold_.spread()), lv_.spread_known || hold_.known(),   // the level's worst
                hold_.known() ? hold_.spread() : 0);
    prog_meas_ = false;
    prog_next(now);
}

// Get_PPS_Status (PPS only, never in the keep-alive family): asked through the sink, the answer judged against the no-load
// expectations (PD CTS SRC3.7#2) and timed against tReceiverResponse.
void Engine::status_begin(std::uint32_t now) {
    st_sent_ = false;
    ph_ = Ph::Status;
    phase_t_ = now;
}

void Engine::status_poll(const Snapshot& s, std::uint32_t now) {
    if (!st_sent_) {
        const pd::Err e = env_->ask_pps_status();
        if (e == pd::Err::Ok) { st_sent_ = true; st_seq0_ = s.pps_seq; return; }
        if (now - phase_t_ > kBusyMs) { env_->on_note(K2_P("PPS status not asked")); prog_next(now); }   // our own guards held it: no verdict
        return;
    }
    const bool done = s.pps_seq != st_seq0_ && s.pps_ask != pd::PpsAsk::Pending;
    if (!done) {
        if (now - phase_t_ > kStepMaxMs) finish(Stop::Stuck, now);
        return;
    }
    const std::int32_t target = cur_mv_;
    const auto a = static_cast<std::uint8_t>(tgt_pos_ | cls_ << 4 | (asked_end_ ? 0x80 : 0));
    const auto b = static_cast<std::uint8_t>(target / 100);
    const std::int32_t bits = pps_status_faults(s, target);
    prog_meas_ = true;
    meas(Check::PpsStatus, {bits, 0, 0, 0, a, b});
    if (PassRec* p = pass_slot()) p->status = static_cast<std::uint8_t>(p->status | bits);
    if (s.pps_ask != pd::PpsAsk::Timeout && (s.pps_ask_us & 1) && (s.pps_rx_us & 1) && s.pps_rx_us - s.pps_ask_us < 1000000)
        meas(Check::PpsStatusTime, {std::int32_t(s.pps_rx_us - s.pps_ask_us), 0, 0, std::int32_t(pd::spec::kPpsStatusLimitMs * 1000), a, b});
    prog_meas_ = false;
    prog_next(now);
}


std::int32_t Engine::pps_status_faults(const Snapshot& s, std::int32_t target_mv) {
    return pdspec::pps_status_faults(s.pps_ask, s.pps_mv_raw, s.pps_ma_raw, s.pps_flags, target_mv);
}

void Engine::next_item(std::uint32_t now) {
    if (fam_ != Family::Transitions) return;
    if (jd_ && item_ + 1 < walk_.len && !((bad_ >> walk_.node[item_] & 1) || (bad_ >> walk_.node[item_ + 1] & 1)))
        jd_->mark_pair(pdo(node(item_)).raw, pdo(node(item_ + 1)).raw);   // measured: a later list does not walk it again
    ++item_;
    if (item_ >= items_) { restore(now); return; }
    env_->on_item(fam_, item_, items_);
    measure_begin(now);
}

// ---- probes ----
// Before the passes, from the 5 V contract the family starts on: entry (5 V straight to each SPR window's middle and top, T60) and
// handoff (window to window, PPS to AVS, middle to middle and back, T70). After a window's passes: a 20 mV zoom from above over each
// coarse-pass toggle hit (PPS), a 3 s look from above at each toggle (its phase), and the backlash at two centres (P55 / A55). A probe
// level is one Request, read at poll pace (probe_poll); nothing of it goes to the pass records or the monotonic chain.

void Engine::passes_begin(std::uint32_t now) {
    pr_ = Pr::None;
    wp_ = 0;
    base_ = n_pass_;
    pass_go(now);
}

std::int32_t Engine::snap(const Prog& p, std::int32_t mv) const {
    const std::int32_t g = grid(p);
    std::int32_t v = mv / g * g;
    if (v < p.lo) v += g;
    return v > p.hi ? p.hi : v;
}

std::int32_t Engine::spr_mid(const Prog& p) const { return snap(p, ((split5(p) ? kSubFiveMv : p.lo) + p.hi) / 2); }

[[gnu::noinline]] void Engine::probe_stage(Pr p, std::uint32_t now) {
    pr_ = p;
    pb_->v.i = pb_->v.n = 0;
    pr_t_ = nullptr;
    if (p == Pr::Entry || p == Pr::Zoom) pb_->v.resumes = 0;   // the entry and handoff of the family, a window's probes: one pass's budget
    if (p == Pr::Entry || p == Pr::Handoff) pb_->v.k = spr_from(0);
    if (p == Pr::Handoff) pb_->v.k2 = spr_from(static_cast<std::uint8_t>(pb_->v.k + 1));
    if (p == Pr::Backlash) pb_->v.k = 0;
    probe_next(now);
}

Toggle* Engine::probe_toggle(std::uint8_t skip_flags) {
    ToggleMap& m = pb_->tmap;
    for (std::size_t i = 0; i < m.size(); ++i)
        if (m[i].pos == prog().pos && !(m[i].flags & skip_flags)) return &m[i];
    return nullptr;
}

void Engine::probe_item_end() {
    pb_->v.i = 0;
    switch (pr_) {
        case Pr::Entry: pb_->v.k = spr_from(static_cast<std::uint8_t>(pb_->v.k + 1)); break;
        case Pr::Handoff: pb_->v.k = pb_->v.k2; pb_->v.k2 = spr_from(static_cast<std::uint8_t>(pb_->v.k2 + 1)); break;
        case Pr::Zoom: toggle_drain(true); break;
        case Pr::Backlash: ++pb_->v.k; break;
        case Pr::Revisit:
        case Pr::None: break;
    }
}

void Engine::probe_entry(std::uint8_t pos, std::int32_t mv, std::uint32_t now) {
    probe_go(pos, mv, kEntrySettleMs, kEntrySettleMs + kEntryReadMs, now);
}

void Engine::probe_next(std::uint32_t now) {
    pb_->v.judge = false;
    pb_->v.reask = false;
    pb_->v.bits = 0;
    switch (pr_) {
        case Pr::Entry: {
            if (pb_->v.k >= L_.n_prog) { probe_stage(Pr::Handoff, now); return; }
            const Prog& p = L_.prog[pb_->v.k];
            const std::uint8_t i = pb_->v.i++;
            if (i == 0 || i == 2) { probe_setup(1, 0, now); return; }
            if (i > 3) break;
            pb_->v.judge = true;
            probe_entry(p.pos, i == 1 ? spr_mid(p) : snap(p, p.hi), now);
            return;
        }
        case Pr::Handoff: {
            if (pb_->v.k2 >= L_.n_prog) { passes_begin(now); return; }
            const Prog& a = L_.prog[pb_->v.k];
            const Prog& b = L_.prog[pb_->v.k2];
            const std::uint8_t i = pb_->v.i++;
            if (i == 0) { probe_setup(a.pos, spr_mid(a), now); return; }
            if (i > 2) break;
            const Prog& to = i == 1 ? b : a;
            pb_->v.judge = true;
            probe_entry(to.pos, spr_mid(to), now);
            return;
        }
        case Pr::Zoom: {
            const Prog& p = prog();
            if (pb_->v.i == 0) {
                pr_t_ = fine_ != Fine::Full && pb_->v.n < kZoomsPerWin ? probe_toggle(kTgFine | kTgZoomed | kTgAvs) : nullptr;
                if (!pr_t_) { probe_stage(Pr::Revisit, now); return; }
                pr_t_->flags = static_cast<std::uint8_t>(pr_t_->flags | kTgZoomed);
                ++pb_->v.n;
                pb_->v.c = pr_t_->at_mv;
                pb_->v.i = 1;
                toggle_drain(true);
                probe_setup(p.pos, std::min(pb_->v.c + kZoomSpanMv + kZoomStepMv, p.hi), now);
                return;
            }
            std::int32_t mv;
            do mv = pb_->v.c + kZoomSpanMv - (pb_->v.i++ - 1) * kZoomStepMv; while (mv > p.hi);   // from 100 mV over the hit down to 100 mV under it, inside the window
            if (mv < pb_->v.c - kZoomSpanMv || mv < p.lo) break;
            probe_go(p.pos, mv, 250, 450, now);
            return;
        }
        case Pr::Revisit: {
            const Prog& p = prog();
            if (pb_->v.i == 0) {
                pr_t_ = pb_->v.n < kRevisitsPerWin ? probe_toggle(kTgRevisited) : nullptr;
                if (!pr_t_) { probe_stage(Pr::Backlash, now); return; }
                pr_t_->flags = static_cast<std::uint8_t>(pr_t_->flags | kTgRevisited);
                ++pb_->v.n;
                pb_->v.c = pr_t_->at_mv;
                pb_->v.i = 1;
                probe_setup(p.pos, std::min(pb_->v.c + 5 * grid(p), p.hi), now);   // from above, five programming steps
                return;
            }
            if (pb_->v.i != 1) break;
            pb_->v.i = 2;
            probe_go(p.pos, pb_->v.c, 300, 300 + kRevisitHoldMs, now);
            return;
        }
        case Pr::Backlash: {
            const Prog& p = prog();
            if (pb_->v.k >= 2) { probes_end(now); return; }
            const std::int32_t d = grid(p), lo = split5(p) ? kSubFiveMv : p.lo;
            if (pb_->v.i == 0) {
                pb_->v.c = snap(p, lo + (p.hi - lo) * (pb_->v.k + 1) / 3);
                if (pb_->v.c - d < p.lo || pb_->v.c + d > p.hi) break;
                pb_->v.lo = 0x7FFFFFFF;
                pb_->v.hi = -0x7FFFFFFF;
                pb_->v.i = 1;
                probe_setup(p.pos, pb_->v.c + d, now);
                return;
            }
            const std::uint8_t i = pb_->v.i++;
            const bool avs = p.kind == ProgKind::Avs;
            if (i >= 4 * kBacklashCycles) {   // 2 x kBacklashCycles reads at the centre, a side step between each two
                if (pb_->v.hi >= pb_->v.lo)
                    meas(avs ? Check::AvsBacklash : Check::PpsBacklash,
                         {pb_->v.hi - pb_->v.lo, 0, 0, backlash_limit_mv(avs), p.pos, static_cast<std::uint8_t>(pb_->v.c / 100)});
                break;
            }
            // The read: from a step above, then from a step below (a 20 mV step settles in tPpsSrcTransSmall, 25 ms; the mean of the last
            // 120 ms is about six monitor polls); the side steps only need the move.
            if (i & 1) probe_go(p.pos, pb_->v.c, avs ? 350 : 200, avs ? 500 : 320, now);
            else probe_go(p.pos, (i / 2) & 1 ? pb_->v.c - d : pb_->v.c + d, avs ? 300 : 150, avs ? 300 : 150, now);
            return;
        }
        case Pr::None: return;
    }
    probe_item_end();
    probe_next(now);
}

void Engine::probes_end(std::uint32_t now) {
    if (unheld_) env_->on_unheld(prog().pos, unheld_);
    unheld_ = 0;
    for (const Toggle& t : pb_->tmap.list()) if (t.pos == prog().pos) env_->on_toggle(t);
    for (const UdSpan& u : pb_->spans.list()) if (u.pos == prog().pos) env_->on_span(u);
    pr_ = Pr::None;
    if (jd_) jd_->mark_win(pdo(prog().pos).raw);
    if (win_next()) { pass_go(now); return; }
    restore(now);
}

void Engine::probe_go(std::uint8_t pos, std::int32_t mv, std::uint32_t settle_ms, std::uint32_t dwell_ms, std::uint32_t now) {
    aim(pos, mv, held_mv(env_->snapshot()), Ph::Probe, now);
    pb_->v.settle = settle_ms;
    pb_->v.dwell = dwell_ms;
    pb_->v.acc = false;
}

void Engine::probe_poll(const Snapshot& s, std::uint32_t now) {
    if (!sent_) { (void)send(now); return; }
    if (!pb_->v.acc) {
        const int o = outcome(s);
        if (o == 0) { if (now - send_t0_ > kStepMaxMs) finish(Stop::Stuck, now); return; }
        if (o == -1) { refused(now); return; }
        if (o == -2) { lost(s, now); return; }
        pb_->v.acc = true;
        pb_->v.t1 = now;
        pb_->v.sum = pb_->v.ns = 0;
        hold_.start();
        cur_mv_ = tgt_mv_;
        if (pb_->v.judge && !pb_->v.reask) {   // a PDO change: PS_RDY within tSrcTransReq; an edge stamp judges, a main-loop stamp over it is only suspect
            const bool exact = (s.accept_us & 1) && (s.ps_rdy_us & 1) && static_cast<std::int32_t>(s.ps_rdy_us - s.accept_us) > 0;
            bool known = exact;
            std::uint32_t us = exact ? s.ps_rdy_us - s.accept_us : 0;
            if (!exact && s.accept_at && s.ps_rdy_at && static_cast<std::int32_t>(s.ps_rdy_at - s.accept_at) >= 0) { known = true; us = (s.ps_rdy_at - s.accept_at) * 1000; }
            const std::uint32_t lim =
                ((epr_pos(tgt_pos_) ? pd::spec::kSrcTransReqEprMs : pd::spec::kSrcTransReqSprMs) + pd::spec::kPsRdyWireOverheadMs) * 1000;
            if (known && us > lim) {
                if (exact) pb_->v.bits |= kEnRdy;
                else bump_sat(suspect_);
            }
        }
        return;
    }
    if (now - pb_->v.t1 >= pb_->v.settle && s.vbus_mv >= 0) {
        hold_.feed(s.vbus_mv);
        pb_->v.sum += s.vbus_mv;
        ++pb_->v.ns;
    }
    if (now - pb_->v.t1 >= pb_->v.dwell) probe_done(now);
}

void Engine::move_meas(std::int32_t bits) {
    meas(pr_ == Pr::Handoff ? Check::ApdoHandoff : Check::ApdoEntry, {bits, 0, 0, 0, tgt_pos_, static_cast<std::uint8_t>(tgt_mv_ / 100)});
}

void Engine::probe_done(std::uint32_t now) {
    const std::int32_t mean = pb_->v.ns ? pb_->v.sum / pb_->v.ns : -1;
    switch (pr_) {
        case Pr::Entry:
        case Pr::Handoff:
            if (!pb_->v.reask) {
                if (mean < pd::programmable_floor_mv(tgt_mv_) || mean > pd::programmable_ceiling_mv(tgt_mv_)) pb_->v.bits |= kEnLevel;
                if (mean >= 0) {   // the same Request again: a source whose offset sticks until the next Request shows it here
                    pb_->v.first = mean;
                    pb_->v.reask = true;
                    probe_entry(tgt_pos_, tgt_mv_, now);
                    return;
                }
            } else if (mean >= 0 && std::abs(pb_->v.first - mean) > backlash_limit_mv(pdo(tgt_pos_).type == pd::PdoType::Avs)) {
                pb_->v.bits |= kEnLanded;
            }
            move_meas(pb_->v.bits);
            break;
        case Pr::Zoom:
            if (mean >= 0) toggle_push(tgt_mv_, mean, hold_.spread(), static_cast<std::uint8_t>(tgt_pos_ | 0x80));
            break;
        case Pr::Revisit:
            if (mean >= 0 && pr_t_) {
                const bool avs = prog().kind == ProgKind::Avs;
                const std::int32_t spread = hold_.spread();
                pr_t_->phase = ToggleMap::judge(pb_->v.c, mean, spread, pr_t_->trend_mv, avs);
                if (pr_t_->looks < 0xFF) ++pr_t_->looks;
                if (pr_t_->phase != TogglePhase::Quiet && pr_t_->seen < 0xFF) ++pr_t_->seen;
                ToggleOut o;   // the look as one more level against the trend its neighbours gave
                o.dev_mv = mean - pb_->v.c - pr_t_->trend_mv;
                o.spread_mv = spread;
                o.avs = avs;
                meas(avs ? Check::AvsToggle : Check::PpsToggle,
                     {o.value(), 0, 0, o.limit(), static_cast<std::uint8_t>(tgt_pos_ | 0x80), static_cast<std::uint8_t>(pb_->v.c / 100)});
            }
            break;
        case Pr::Backlash:
            if (((pb_->v.i - 1) & 1) && mean >= 0) {   // a read (odd step), not a side step
                pb_->v.lo = std::min(pb_->v.lo, mean);
                pb_->v.hi = std::max(pb_->v.hi, mean);
            }
            break;
        case Pr::None: break;
    }
    probe_next(now);
}

// A probe level not given. The source's Reject / Wait of an entry or handoff move is its finding (the old contract stays); any other
// refusal (the sink's guards, a zoom or backlash level the source would not give) ends that probe item.
void Engine::probe_refused(std::uint32_t now) {
    if (ph_ == Ph::Probe && pb_->v.judge && sent_) {
        move_meas(pb_->v.bits | kEnReject);
        if (pr_ == Pr::Handoff && pb_->v.i == 2 && !pb_->v.reask) ++pb_->v.i;   // the move there refused: there is no way back to judge
        probe_next(now);
        return;
    }
    env_->on_note(K2_P("probe level refused"));
    probe_item_end();
    probe_next(now);
}

// P55's up/down compare over a pass (not the slams): the up leg keeps each 100 mV request's residual, the down leg compares its own
// with it. The meter's gain error is the same both ways, so the difference is the source's alone.
namespace {
// P55's up-leg cells: kUdBits each, packed (ProbeState::ud), the value + 16; 0 = not reached.
int ud_get(const ProbeState& p, std::size_t i) {
    const std::size_t bit = i * kUdBits;
    const unsigned w = p.ud[bit / 8] | unsigned(p.ud[bit / 8 + 1]) << 8;
    return static_cast<int>(w >> (bit % 8) & 31u);
}
void ud_set(ProbeState& p, std::size_t i, int cell) {
    const std::size_t bit = i * kUdBits;
    const unsigned sh = bit % 8;
    unsigned w = p.ud[bit / 8] | unsigned(p.ud[bit / 8 + 1]) << 8;
    w = (w & ~(31u << sh)) | (static_cast<unsigned>(cell) & 31u) << sh;
    p.ud[bit / 8] = static_cast<std::uint8_t>(w);
    p.ud[bit / 8 + 1] = static_cast<std::uint8_t>(w >> 8);
}
}  // namespace

void Engine::updown() {
    const Level& v = lv_;
    if (v.mv.cls >= kSlam) return;
    const std::int32_t off = v.mv.to_mv - pb_->v.ud_lo;
    if (off < 0 || off % 100 != 0 || static_cast<std::size_t>(off / 100) >= kUdLevels) return;
    const std::size_t i = static_cast<std::size_t>(off / 100);
    const std::int32_t res = v.final_mv - v.mv.to_mv;
    const std::int32_t unit = v.mv.avs ? 20 : 10;
    if (v.up) {
        if (!pb_->v.ud_based) { pb_->v.ud_base = static_cast<std::int16_t>(res); pb_->v.ud_based = true; }
        const std::int32_t d = res - pb_->v.ud_base;
        std::int32_t q = (d + (d >= 0 ? unit / 2 : -unit / 2)) / unit;
        q = q < -15 ? -15 : q > 15 ? 15 : q;
        ud_set(*pb_, i, static_cast<int>(q) + 16);
        return;
    }
    const int cell = ud_get(*pb_, i);
    if (cell == 0) return;   // not reached on the way up (a refused or unsteady level, a setup move)
    const std::int32_t up = pb_->v.ud_base + (cell - 16) * unit;
    const std::int32_t diff = res - up, lim = backlash_limit_mv(v.mv.avs);
    meas(v.mv.avs ? Check::AvsBacklash : Check::PpsBacklash, {diff < 0 ? -diff : diff, 0, 0, lim, v.a, v.b});
    if (diff > lim || diff < -lim) {
        const bool kept = pb_->spans.add(v.mv.pos, v.mv.avs, v.mv.to_mv, diff, std::max<std::int32_t>(100, step_mv(prog().kind, v.mv.cls)));
        env_->on_hit(true, v.mv.pos, v.mv.to_mv, diff, kept);
    }
}

// The run of judged levels the detector holds: every one gets its toggle value (P25 / A25 / E25), a hit goes to the map.
void Engine::toggle_push(std::int32_t req_mv, std::int32_t out_mv, std::int32_t spread_mv, std::uint8_t a) {
    pb_->det.push({req_mv, out_mv, spread_mv, a, prog().kind == ProgKind::Avs});
    toggle_drain(false);
}

void Engine::toggle_drain(bool cut, bool landing) {
    if (cut) pb_->det.cut(landing);
    ToggleOut o;
    while (pb_->det.pop(o)) {
        const bool avs = prog().kind == ProgKind::Avs;
        meas(avs ? Check::AvsToggle : Check::PpsToggle, {o.value(), 0, 0, o.limit(), o.a, static_cast<std::uint8_t>(o.req_mv / 100)});
        if (!o.hit) continue;
        const auto pos = static_cast<std::uint8_t>(o.a & 15);
        const bool kept = pb_->tmap.add(pos, avs, o.req_mv, o.size(), o.trend_mv, (o.a >> 4 & 7) == 0, avs ? 200 : 100) != nullptr;
        env_->on_hit(false, pos, o.req_mv, o.size(), kept);
    }
}

// After the recovery from a reset the programmable family resumed (lost): at 5 V now, so every way on starts with a setup move.
void Engine::resume_go(std::uint32_t now) {
    cur_mv_ = 0;
    tgt_pos_ = 1;
    lvl_mv_ = 5000;
    prev_valid_ = false;
    switch (rs_) {
        case Rs::PassStart: pass_go(now); return;
        case Rs::Probe:
            if (pr_ != Pr::Entry) probe_item_end();   // an entry goes on with its next step (from 5 V, as it is)
            probe_next(now);
            return;
        case Rs::ProbeStop:   // the entry and handoff give way to the passes; a window's probes to the next window
            if (pr_ == Pr::Entry || pr_ == Pr::Handoff) passes_begin(now);
            else probes_end(now);
            return;
        case Rs::Pass: {
            // The move after the one that reset, reached by a setup move: the level that reset is not asked again.
            Move m;
            if (have_pend_) { m = pend_; have_pend_ = false; asked_top_ = true; }
            else if (!sw_.next(m)) { asked_end_ = true; prog_next(now); return; }   // its last move: no PPS_Status ask from 5 V
            go(prog().pos, static_cast<std::uint16_t>(m.mv), After::PpsNext, now);
            return;
        }
    }
}

// ---- timers ----

void Engine::track_gap(std::uint32_t now) {
    if (last_poll_ && now - last_poll_ > poll_gap_) poll_gap_ = now - last_poll_;
    last_poll_ = now;
    if (poll_gap_ > tm_.poll_gap_ms) tm_.poll_gap_ms = static_cast<std::uint16_t>(poll_gap_ > 0xFFFF ? 0xFFFF : poll_gap_);
}

// When the source's PPS timer started: the GoodCRC of the last Request it accepted. The sink stamps the Accept in ms; with real edge
// stamps the Request went out (accept_us - req_us) before it (its GoodCRC follows the TX start by under 1 ms), else the Accept stamp.
// An Accept the K2 did not read: the PS_RDY, which came inside the sink's Accept timer (origin_slack) after the Request.
std::uint32_t Engine::request_origin(const Snapshot& s) const {
    if (!s.accept_at) return s.ps_rdy_at;
    if ((s.req_us & 1) && (s.accept_us & 1) && s.accept_us - s.req_us < 1000000) return s.accept_at - (s.accept_us - s.req_us) / 1000;
    return s.accept_at;
}

void Engine::ka_wait(const Snapshot& s, std::uint32_t now) {
    const bool pps = fam_ == Family::PpsKeepAlive;
    const Check c = pps ? Check::PpsKeepAlive : Check::EprKeepAlive;
    const std::int32_t lo = std::int32_t(pps ? pd::spec::kPpsTimeoutMinMs : pd::spec::kSourceEprKeepAliveMinMs);
    const std::int32_t hi = std::int32_t(pps ? pd::spec::kPpsTimeoutMaxMs : pd::spec::kSourceEprKeepAliveMaxMs);
    // The origin follows the sink's own stamp should one more keep-alive have gone out as the silence began.
    const std::uint32_t origin = pps ? request_origin(s) : s.epr_ka_at;
    if (s.attached && origin && static_cast<std::int32_t>(origin - ka_t0_) > 0) { ka_t0_ = origin; ka_extra_ = pps ? origin_slack(s) : 0; }
    // Without a stamp the last keep-alive went out up to one period before the silence: the value is the upper end, gap the bracket.
    const std::int32_t extra = std::int32_t(ka_extra_);
    const std::int32_t gap = std::int32_t(poll_gap_ + kVbusPeriodMs) + extra;
    const bool reset = s.source_hard_resets != hr0_ || (!s.attached && s.vbus_mv < pd::spec::kVSafe0VMaxMv);
    if (!reset && now - ka_t0_ <= (pps ? kPpsKaWaitMs : kEprKaWaitMs)) return;
    unsilence();
    if (reset) {
        hr0_ = s.source_hard_resets;
        const std::int32_t ms = std::int32_t(now - ka_t0_) + extra;
        meas(c, {ms, gap, lo, hi, tgt_pos_, 0});
        (pps ? tm_.pps_ka_ms : tm_.epr_ka_ms) = std::uint32_t(ms);
        after_ = After::Family;
        recover_begin(now);
    } else {
        meas(c, {kNever, 0, lo, hi, tgt_pos_, 0});   // no reset at all: the source never timed out
        env_->on_note(K2_P("no keep-alive timeout"));
        restore(now);
    }
}

void Engine::reset_watch(const Snapshot& s, std::uint32_t now) {
    track_.feed(now, s.vbus_mv, s.caps_rx != caps0_);
    const ResetTimes& t = track_.times();
    const std::uint32_t el = now - phase_t_;
    if (!t.caps_seen && el <= kResetWatchMs) return;
    // Each stage counts from the one before it; one that never came reads the whole watch.
    const auto stage = [&](Check c, bool seen, std::uint32_t ms, std::uint16_t& tm, std::uint32_t lo, std::uint32_t hi) {
        meas(c, {std::int32_t(seen ? ms : el), std::int32_t(t.gap_ms + kVbusPeriodMs), std::int32_t(lo), std::int32_t(hi), 0, 0});
        if (seen) tm = static_cast<std::uint16_t>(ms);
        return seen;
    };
    (void)(stage(Check::HrSafe0V, t.off_seen, t.off_ms, tm_.hr_off_ms, 0, pd::spec::kPsHardResetMaxMs + pd::spec::kSafe0VMs) &&
           stage(Check::HrRecover, t.up_seen, t.dark_ms, tm_.hr_dark_ms, hr_epr_ ? pd::spec::kSrcRecoverEprMinMs : pd::spec::kSrcRecoverMinMs,
                 hr_epr_ ? pd::spec::kSrcRecoverEprMaxMs : pd::spec::kSrcRecoverMaxMs) &&
           stage(Check::HrTurnOn, t.on_seen, t.turn_on_ms, tm_.hr_on_ms, 0, pd::spec::kSrcTurnOnMs) &&
           stage(Check::HrCaps, t.caps_seen, t.caps_ms, tm_.hr_caps_ms, 0, pd::spec::kFirstSourceCapMs));
    after_ = After::Family;
    recover_begin(now);
}

void Engine::limit_begin(std::uint32_t now) {
    // A cable whose limit is known and under 5 A (presented, or its e-marker read; the "3 A" choice alone assumes one) is the test itself.
    const bool here = (mask_ & kFamCaps) && cable_.id && cable_.id != kCable3A && !cable_.unread() && cable_.max_ma < 5000;
    Skip why = Skip::None;
    if (deep_ || !(here || fam_full(mask_)) || (jd_ && jd_->limit)) why = Skip::NotSelected;
    else if (self_) why = Skip::SelfPowered;
    else if (!cable_matters(caps(), env_->ext_pdp_w(false))) why = Skip::SmallCharger;
    else if (cable_.unasked) why = Skip::NotAsked;   // the caps rules' caution says so already
    if (why != Skip::None) {
        skip(Check::CableLimit, why);
        finish(Stop::Done, now);
        return;
    }
    if (jd_) jd_->limit = true;
    env_->on_note(K2_P("cable limit stage"));
    if (here) limit_offers(now);
    else detach_begin(now);
}

void Engine::limit_offers(std::uint32_t now) {
    if (lim_done_) { finish(Stop::Done, now); return; }   // the second detach, out of an EPR mode that held on
    top_mv_ = 5000;   // nothing above 5 V from here on: the overvoltage guard follows
    lim_ = over_cable(caps(), limit_ma());
    ph_ = Ph::Limit;
    phase_t_ = now;
}

void Engine::limit_judge(bool entered, std::uint8_t reason) {
    lim_done_ = true;
    if (!env_->limit_asked()) { skip(Check::CableLimit, Skip::NotAsked); return; }
    const std::int32_t bits = (lim_.pos ? kLimOffer : 0) | (entered ? kLimEpr : 0);
    meas(Check::CableLimit, {bits, 0, 0, 0, lim_.pos, lim_.pos ? static_cast<std::uint8_t>(lim_.ma / 50 > 255 ? 255 : lim_.ma / 50) : reason});
}

// EPR mode is asked for (Choice 0: the entry and the list, no level) and left again as soon as the source grants it: the sink answers the
// EPR list with 5 V and exits. No level above 5 V is asked for, nothing is loaded.
void Engine::limit_poll(const Snapshot& s, std::uint32_t now) {
    if (lim_done_) {   // granted, judged: out of EPR mode, by a detach when the exit does not come
        if (!s.epr_mode) finish(Stop::Done, now);
        else if (now - phase_t_ >= kLimitEprMs) detach_begin(now);
        return;
    }
    if (!lim_sent_) {
        const pd::Err e = lim_.epr ? env_->request({}) : pd::Err::BadPos;
        if (e == pd::Err::Ok) { lim_sent_ = true; phase_t_ = now; return; }
        if (e == pd::Err::Busy && now - phase_t_ <= kBusyMs) return;
        if (e == pd::Err::BadPos || lim_.pos) limit_judge(false, 0);   // else the K2 could not ask: "run stopped"
        finish(Stop::Done, now);
        return;
    }
    if (s.epr_mode) {
        env_->release();
        limit_judge(true, 0);
        phase_t_ = now;
        return;
    }
    const bool over = s.state != pd::SinkState::EprEntering && s.state != pd::SinkState::EprWaitCaps;
    if (!over && now - phase_t_ < kLimitEprMs) return;
    limit_judge(false, s.epr_fail ? s.epr_fail : kLimNoReply);
    finish(Stop::Done, now);
}

void Engine::detach_begin(std::uint32_t now) {
    track_.start(now);
    env_->rd_off(true);
    rd_off_ = true;
    off_at_ = 0;
    ph_ = Ph::DetachGap;
    phase_t_ = now;
}

void Engine::detach_gap(const Snapshot& s, std::uint32_t now) {
    track_.feed(now, s.vbus_mv, false);
    const ResetTimes& t = track_.times();
    if (t.off_seen && off_at_ == 0) off_at_ = now ? now : 1;
    const bool done = (t.off_seen && now - off_at_ >= kDetachHoldMs) || now - phase_t_ >= kDetachMaxMs;
    if (!done) return;
    const bool judge = fam_ == Family::Detach;   // the PPS timeout's re-attach (relist_) only brings the list back
    if (judge) {
        meas(Check::DetachSafe0V, {t.off_seen ? std::int32_t(t.off_ms) : std::int32_t(now - phase_t_), std::int32_t(t.gap_ms + kVbusPeriodMs), 0,
                                   std::int32_t(pd::spec::kVbusOffMs + pd::spec::kSrcDisconnectMaxMs), 0, 0});
        if (t.off_seen) tm_.det_off_ms = static_cast<std::uint16_t>(t.off_ms);
    }
    if (fam_ == Family::Count && !lim_done_) lim_shown_ = env_->limit_present();
    env_->rd_off(false);
    rd_off_ = false;
    rd_back_ = judge ? now : 0;
    track_.start(now);   // the way back: VBUS up to vSafe5V, then the first capabilities
    caps0_ = s.caps_rx;
    after_ = After::Family;
    recover_begin(now);
}

// Rd back -> VBUS at vSafe5V within tCCDebounce + tBulkDischarge + tVBUSON, and the first Source_Capabilities within tFirstSourceCap of
// it (Type-C R2.5 Tables 4-32 / 4-34, PD R3.3 Table 7.10). At poll resolution; what never came is kNever.
void Engine::reattach_judge(std::uint32_t now) {
    const ResetTimes& t = track_.times();
    // VBUS never left after the detach (the source kept it up): there is no way back to time (detach_safe0v has the verdict).
    if (!t.off_seen) { skip(Check::Reattach, Skip::NoData); skip(Check::ReattachCaps, Skip::NoData); return; }
    const std::int32_t g = std::int32_t(t.gap_ms + kVbusPeriodMs);
    const std::uint32_t bulk = tm_.det_from_mv > pd::spec::kBulkDischargeHvAboveMv ? pd::spec::kBulkDischargeHvMs : pd::spec::kBulkDischargeMs;
    const std::int32_t lim = std::int32_t(pd::spec::kCcDebounceMaxMs + bulk + pd::spec::kVbusOnMs);
    const std::int32_t up = t.on_seen ? std::int32_t(t.off_ms + t.dark_ms + t.turn_on_ms) : kNever;
    meas(Check::Reattach, {up, t.on_seen ? g : 0, 0, lim, 0, 0});
    if (t.on_seen) meas(Check::ReattachCaps, {t.caps_seen ? std::int32_t(t.caps_ms) : kNever, t.caps_seen ? g : 0, 0, std::int32_t(pd::spec::kFirstSourceCapMs), 0, 0});
    (void)now;
}

void Engine::recover(const Snapshot& s, std::uint32_t now) {
    if (fam_ == Family::Detach && rd_back_) track_.feed(now, s.vbus_mv, s.caps_rx != caps0_);
    if (!lost_dark_ && s.hard_resets != hard0_) lost_pend_ = false;   // the K2's own Hard Reset took VBUS down: no cut of the source's
    if (lost_pend_ && s.vbus_mv >= 0 && s.vbus_mv < pd::spec::kVSafe0VMaxMv) lost_dark_ = true;
    if (back_at_5v(s)) {
        if (lost_pend_ && lost_dark_) {
            ++src_resets_;
            lost_a_ |= kLossCut;
            note_loss();
        }
        lost_pend_ = false;
        if (never_pend_) never_rdy(tgt_type_ == pd::PdoType::Avs);
        never_pend_ = false;
        hard0_ = s.hard_resets;
        if (fam_ == Family::Detach && rd_back_) {
            reattach_judge(now);
            tm_.det_back_ms = static_cast<std::uint16_t>(now - rd_back_ > 0xFFFE ? 0xFFFE : now - rd_back_);
            rd_back_ = 0;
        }
        hr0_ = s.source_hard_resets;
        caps_ask_begin(now, true);   // the cable-gated list asked for, then the source's list settles before the next family
        return;
    }
    // Back with a contract that is not 5 V (the sink re-asked an older level), or with capabilities and no contract after a while: ask
    // for 5 V (once it is queued).
    const bool other = s.attached && s.state == pd::SinkState::Ready && s.pos != 1;
    const bool idle = s.attached && s.state == pd::SinkState::Idle && now - phase_t_ > kRecoverAskMs;
    if (!asked_ && (other || idle)) {
        pd::Choice c;
        c.pos = 1;
        asked_ = env_->request(c) == pd::Err::Ok;
    }
    if (now - phase_t_ > kRecoverMs) {
        if (fam_ == Family::Detach && rd_back_) reattach_judge(now);
        finish(fam_ == Family::Count ? Stop::Done : Stop::NoRecovery, now);   // every family was judged: the limit alone reads stopped
    }
}

bool Engine::epr_heard() const {
    CapsIn in;
    in.caps = &env_->caps();
    in.epr = env_->epr_list();
    return epr_caps_seen(in);
}

CapsRules Engine::caps_rules_now() {
    CapsIn in;
    in.caps = &env_->caps();
    in.epr = env_->epr_list();
    in.pdp_w = env_->ext_pdp_w(false);
    in.epr_pdp_w = env_->ext_pdp_w(true);
    in.cable5 = cable_.id ? cable_.a5() : env_->cable_5a();
    in.cable_id = cable_.id;
    in.cable_ma = cable_.max_ma;
    in.cable_epr = cable_.epr();
    in.cable_unread = cable_.unread();
    in.cable_unasked = cable_.unasked;
    in.rev = claim_rev(env_->source_revision(), header_claim(env_->caps().spec_rev), epr_caps_seen(in));
    in.skedb = env_->caps_after_skedb();
    in.sce_lost = sce_tried_ && !env_->sce_heard();
    for (std::size_t i = 0; i < kCapsChecks; ++i)
        in.sel[i] = static_cast<std::uint16_t>(caps_sel_bits(static_cast<Check>(static_cast<std::size_t>(Check::PdpFixed) + i), mask_));
    return caps_rules(in);
}

void Engine::judge_order() {
    const pd::Revision rev = env_->source_revision();
    const std::uint8_t header = header_claim(env_->caps().spec_rev);
    heard_rev_ = rev_code(rev, header);
    // R3.3 relaxed the EPR layout: judged again on that answer (only then, and only while the caps still hold).
    if (rev_at_least(rev, 0x33) && env_->caps().valid) order_ = pdo_order(env_->caps(), env_->epr_list(), true);
    if (!(mask_ & kFamCaps)) {   // no revision's rules selected
        skip(Check::PdoOrder, Skip::NotSelected);
        for (std::size_t i = 0; i < kCapsChecks; ++i) skip(static_cast<Check>(static_cast<std::size_t>(Check::PdpFixed) + i), Skip::NotSelected);
        return;
    }
    const bool epr = epr_heard();
    meas(Check::PdoOrder, order_meas(order_, rev, header, epr));
    const pd::Revision claim = claim_rev(rev, header, epr);
    CapsRules r = caps_rules_now();
    for (std::size_t i = 0; i < kCapsChecks; ++i) {
        const Check c = static_cast<Check>(static_cast<std::size_t>(Check::PdpFixed) + i);
        const std::int32_t sel = caps_sel_bits(c, mask_);
        if (!sel) skip(c, Skip::NotSelected);
        else if (r.f[i].skip != Skip::None) skip(c, r.f[i].skip);
        else meas(c, caps_meas(r, i, claim));
    }
}

// The SCEDB the caps power rules need: asked at the stage start, again after each unanswered kSceMs (a Busy sink is retried for kBusyMs, as
// every ask here), kSceAttempts at most, then judged on what is known: a SCEDB still missing skips the four PDP rules, "no SCE" (caps_rules
// sce_lost); so does the source's Not_Supported, at once. BadChoice (the link is PD 2.0 or the Env has no way to ask) has no SCEDB to ask for:
// judged on the PDOs as before; any other refusal reads "no SCE".
void Engine::sce_poll(std::uint32_t now) {
    if (!env_->sce_heard()) {
        // Not_Supported is the source's final answer: no more asks, "no SCE" at once.
        if (sce_sent_ && env_->snapshot().sce_refusals != sce0_) { begin_epr(now); return; }
        if (!due(now, sce_due_)) return;   // the last ask's answer window is open
        if (sce_sent_ < kSceAttempts) {
            const pd::Err e = env_->ask_sce();
            if (e == pd::Err::Ok) { ++sce_sent_; sce_due_ = now + kSceMs; sce_tried_ = true; return; }
            if (e == pd::Err::Busy) {
                if (now - sce_due_ <= kBusyMs) return;
                sce_tried_ = true;   // the sink never freed up: nothing was heard
            } else if (e != pd::Err::BadChoice) {
                sce_tried_ = true;   // refused outright: nothing was heard either, never a silent fall back to the PDOs
            }
        }
    }
    begin_epr(now);
}

// The source's EPR list, asked once when the source flags EPR (PDO 1), no list was heard on this attach, and the caps rules need it (any
// cable: an earlier command's list must not decide pdp_epr, soak 2026-12-19) or the EPR AVS walk / EPR timeout do (an EPR cable presented).
// A Busy sink is retried for kBusyMs; kEprListMs awaits the answer. What is heard (or not) is what the rules judge: no list = "no EPR".
void Engine::begin_epr(std::uint32_t now) {
    const pd::SourceCaps& c = env_->caps();
    const bool flags = c.valid && c.num_pdos && c.pdos[0].type == pd::PdoType::Fixed && (c.pdos[0].raw >> 23 & 1u);
    const bool want = (mask_ & kFamCaps) || ((mask_ & (kFamEprAvs | kFamEprTimeout)) && env_->epr_proof());
    if (want && flags && !env_->epr_list()) {
        ph_ = Ph::Epr;
        phase_t_ = now;
        return;
    }
    caps_wait_begin(now, false);
}

// The EPR list is a store of its own (the SPR counter does not move for it): a corrupt one is checked where it is first used, and a
// run that would judge or limit from it stops instead.
bool Engine::epr_list_ok(std::uint32_t now) {
    const pd::SourceCaps* el = env_->epr_list();
    return !el || sound(*el, true, now);
}

// The stage's one ask (the source's EPR list, or the Get_Revision of the PDO order check): retried while the sink is busy, then its answer
// awaited; judged on what came (no RMDO keeps AVS after PPS a note).
void Engine::ask_poll(std::uint32_t now) {
    const bool epr = ph_ == Ph::Epr;
    if (epr ? !env_->epr_list() : !env_->source_revision().valid) {
        bool& sent = epr ? epr_sent_ : rev_sent_;
        const std::uint32_t age = now - phase_t_;
        if (!sent) {
            const pd::Err e = epr ? env_->ask_epr_list() : env_->ask_revision();
            if (e == pd::Err::Ok) { sent = true; phase_t_ = now; return; }
            if (e == pd::Err::Busy && age <= kBusyMs) return;
        } else if (epr ? env_->epr_list_pending() && age <= kEprListMs : age <= kRevisionMs) {
            return;
        }
    }
    if (epr) {
        caps_wait_begin(now, false);
    } else {
        judge_order();
        ph_ = Ph::FamStart;
    }
}

// ---- the end ----

void Engine::finish(Stop why, std::uint32_t now) {
    if (finishing_) return;
    finishing_ = true;
    stop_ = why;
    unsilence();
    if (rd_off_) { env_->rd_off(false); rd_off_ = false; }
    env_->capture_stop();
    // Checks with no measurement and no reason yet: a family left out of the run was not selected, the family in flight was stopped,
    // the later ones were not reached, an earlier one that ran without a single value for it (no down-step got its band, say) had no
    // data.
    for (std::size_t f = 0; f < kFamilies; ++f) {
        const auto cur = static_cast<std::size_t>(fam_);
        const bool picked = (mask_ & unit_bits(Family(f))) != 0;
        skip_family(Family(f), !picked ? Skip::NotSelected : f < cur ? Skip::NoData : f == cur ? Skip::Stopped : Skip::NotReached);
    }
    skip(Check::CableLimit, fam_ == Family::Count ? Skip::Stopped : Skip::NotReached);
    if (agg(Check::PdoOrder).n == 0) judge_order();   // stopped while the revision was asked
    meas(Check::SourceReset, {std::int32_t(src_resets_), 0, 0, 0, loss_a_, loss_b_});
    const LoopStall ls = env_->loop_stall();
    tm_.stall_ms = static_cast<std::uint16_t>(ls.us / 1000 > 0xFFFF ? 0xFFFF : ls.us / 1000);
    tm_.stall_stage = ls.stage;
    tm_.suspect = suspect_;
    env_->release();
    ph_ = Ph::Finishing;
    phase_t_ = now;
}

// Stops the run on VBUS over the limit; false = it is not.
bool Engine::over(std::uint8_t site, std::int32_t vbus_mv, std::int32_t limit_mv, std::uint32_t now) {
    if (vbus_mv <= limit_mv) return false;
    ov_ = {site, std::uint8_t(ph_), sat16(vbus_mv), sat16(limit_mv)};
    finish(Stop::Overvoltage, now);
    return true;
}

bool Engine::guards(const Snapshot& s, std::uint32_t now) {
    if (cancel_) { finish(Stop::Cancelled, now); return false; }
    if (now - t0_ > kMaxRunMs) { finish(fam_ == Family::Count ? Stop::Done : Stop::Timeout, now); return false; }
    if (s.inline_link) { finish(Stop::Inline, now); return false; }
    // A new list outside the windows (and the reset phases a window follows) is judged against the run's.
    if (s.caps_rx != seen_rx_ && ph_ != Ph::Sce && ph_ != Ph::Epr && ph_ != Ph::CapsWait && ph_ != Ph::GetCaps && ph_ != Ph::KaWait && ph_ != Ph::ResetWatch &&
        ph_ != Ph::DetachGap && ph_ != Ph::Recover && ph_ != Ph::Limit && !caps_moved(s.caps_rx, now))
        return false;
    // Over the monitor ceiling + 5 % at once; over the step's own highest level + 10 % + 1 V for kOvPolls polls in a row (an overshoot
    // spike is a measurement, not a reason to stop).
    if (over(1, s.vbus_mv, std::int32_t(pd::overcap_abort_mv(env_->cap_mv())), now)) return false;
    const std::int32_t allowed = (ph_ == Ph::Settle || ph_ == Ph::Goto || ph_ == Ph::Measure || ph_ == Ph::Frozen || ph_ == Ph::LiveBand ||
                                  ph_ == Ph::Hold || ph_ == Ph::Probe)
                                     ? allowed_mv_ : top_mv_;
    if (s.vbus_mv <= ov_limit_mv(allowed)) ov_polls_ = 0;
    else if (++ov_polls_ >= kOvPolls && over(2, s.vbus_mv, ov_limit_mv(allowed), now)) return false;
    if (std::abs(s.ibus_ma) > kLoadAbortMa) {
        if (++load_polls_ >= kLoadPolls) { finish(Stop::Load, now); return false; }
    } else {
        load_polls_ = 0;
    }
    // A Hard Reset from the source outside a keep-alive wait: none was due. Counted, the family ends, wait for 5 V.
    if (s.source_hard_resets != hr0_ && ph_ != Ph::KaWait) {
        hr0_ = s.source_hard_resets;
        if (ph_ == Ph::Limit) {   // its answer to the EPR request: a refusal
            if (!lim_done_) limit_judge(false, kLimNoReply);
            finish(Stop::Done, now);
            return false;
        }
        ++src_resets_;
        if ((ph_ == Ph::CapsWait || ph_ == Ph::GetCaps) && cw_reset_) { ask_.cancel(); ph_ = Ph::Recover; asked_ = false; }   // the window starts over after the reset
        else if (ph_ != Ph::Recover) { lost(s, now); note_loss(); lost_pend_ = false; return false; }
        else if (lost_pend_) {   // the Hard Reset of a cut's own way back: the one count above is that cut
            if (lost_dark_) lost_a_ |= kLossCut;
            note_loss();
            lost_pend_ = false;
        }
    }
    return true;
}

void Engine::poll(std::uint32_t now) {
    if (!running_) return;
    const Snapshot s = env_->snapshot();
    if (ph_ == Ph::Finishing) {
        // Done at 5 V: a PDO 1 contract, or a source with no contract of ours (it holds vSafe5V). A dark line (a stop inside a reset
        // or the detach gap) must stay dark kDarkFinalMs: a source coming back starts at vSafe5V and is then confirmed as above.
        const bool low = s.vbus_mv <= kRestoreMaxMv;
        const bool at5 = s.attached && low && s.vbus_mv >= std::int32_t(pd::spec::kVSafe0VMaxMv) &&
                         ((s.state == pd::SinkState::Ready && s.pos == 1) || s.state == pd::SinkState::Idle);
        if (!s.attached && s.vbus_mv < pd::spec::kVSafe0VMaxMv) {
            if (!dark_since_) dark_since_ = now ? now : 1;
        } else {
            dark_since_ = 0;
        }
        const bool gone = dark_since_ && now - dark_since_ >= kDarkFinalMs;
        if (at5 || gone || now - phase_t_ > kReleaseMs) {
            if (!at5 && !gone) release_unconfirmed_ = true;
            running_ = false;
            end_ms_ = now;
            ph_ = Ph::Done;
            env_->on_finish(stop_);
        }
        return;
    }
    if (!guards(s, now)) return;
    track_gap(now);   // the run's longest poll gap: every live-timed value carries it as its uncertainty
    if (s.state != pd::SinkState::Ready) left_ready_ = true;
    if (s.hard_resets == hard0_ && s.vbus_mv >= 0) wait_mv_ = sat16(s.vbus_mv);
    const bool expect_dark = ph_ == Ph::KaWait || ph_ == Ph::ResetWatch || ph_ == Ph::DetachGap || ph_ == Ph::Recover || ph_ == Ph::Limit ||
                             ((ph_ == Ph::CapsWait || ph_ == Ph::GetCaps) && cw_reset_);
    if (!s.attached && !expect_dark) { lost(s, now); return; }
    switch (ph_) {
        case Ph::FamStart: begin_family(now); return;
        case Ph::Goto:
        case Ph::Measure: {
            if (!sent_) { (void)send(now); return; }
            const int o = outcome(s);
            if (o == 0) { if (now - send_t0_ > kStepMaxMs) finish(Stop::Stuck, now); return; }
            if (o == -1) { refused(now); return; }
            if (o == -2) { lost(s, now); return; }
            phase_t_ = now;
            if (ph_ == Ph::Measure) {
                ph_ = Ph::Frozen;
                if (!captured_) measure_done(s, now);
                return;
            }
            ph_ = Ph::Settle;
            band_since_ = 0;
            ema_mv_ = s.vbus_mv;
            return;
        }
        case Ph::Settle:
            ema_mv_ += (s.vbus_mv - ema_mv_) / 4;
            if (settled(s)) {
                if (!band_since_) band_since_ = now ? now : 1;
                if (now - band_since_ >= kSettleQuietMs) after(s, now);
                return;
            }
            band_since_ = 0;
            if (now - phase_t_ > kSettleMaxMs) {
                // Still over the level's own guard (a fall that never came down, the old level held for it until now): overvoltage.
                if (over(3, s.vbus_mv, ov_limit_mv(level_mv(tgt_pos_, tgt_mv_)), now)) return;
                env_->on_note(K2_P("level not settled"));
                after(s, now);
            }
            return;
        case Ph::Frozen:
            if (env_->capture_frozen() || now - phase_t_ > kFrozenMaxMs) measure_done(s, now);
            return;
        case Ph::LiveBand: live_band(s, now); return;
        case Ph::Hold: hold_poll(s, now); return;
        case Ph::Probe: probe_poll(s, now); return;
        case Ph::Status: status_poll(s, now); return;
        case Ph::KaWait: ka_wait(s, now); return;
        case Ph::ResetWatch: reset_watch(s, now); return;
        case Ph::DetachGap: detach_gap(s, now); return;
        case Ph::Recover: recover(s, now); return;
        case Ph::Sce: sce_poll(now); return;
        case Ph::GetCaps: caps_ask_poll(s, now); return;
        case Ph::Limit: limit_poll(s, now); return;
        case Ph::Epr:
        case Ph::Revision: ask_poll(now); return;
        case Ph::CapsWait: caps_wait(s, now); return;
        case Ph::Restore:
        case Ph::Finishing:
        case Ph::Done: return;
    }
}

// Whether a position is in the lists pdo() reads.
bool Engine::listed(std::uint8_t pos) const {
    const pd::SourceCaps* el = env_->epr_list();
    return pos <= env_->caps().num_pdos || (pos == L_.epr_ka && ka_pdo_.max_mv) || (el && pos <= el->num_pdos);
}

Engine::Live Engine::live() const {
    Live out;
    if (!running_) return out;
    const auto band = [&out](std::int32_t mv) {
        out.target_mv = sat16(mv);
        out.band_lo = sat16(band_lo(out.target_mv));
        out.band_hi = sat16(band_hi(out.target_mv));
        out.band_centred = true;
    };
    const auto dark = [&out] { out.band_hi = pd::spec::kVSafe0VMaxMv; };   // 0 V .. vSafe0V
    // A level's band, and the limit its PDO advertises.
    const auto level = [&](std::uint8_t pos, std::uint16_t mv) {
        out.pos = pos;
        band(level_mv(pos, mv));
        if (!listed(pos)) return;
        const pd::Pdo& d = pdo(pos);
        if (d.type == pd::PdoType::Avs && ((d.raw >> 28) & 3u) == 1u) out.limit_w = static_cast<std::uint16_t>((d.max_mw + 500u) / 1000u);
        else if (d.type == pd::PdoType::Pps || d.type == pd::PdoType::Avs) out.limit_ma = pd::current_limit_ma(d, out.target_mv ? out.target_mv : d.max_mv);
        else out.limit_ma = d.max_ma;
    };
    const bool cut = fam_ == Family::HardReset || fam_ == Family::Detach;
    const bool setup = ph_ == Ph::GetCaps || ph_ == Ph::Sce || ph_ == Ph::Epr || ph_ == Ph::Revision || ph_ == Ph::CapsWait || ph_ == Ph::Limit;
    if (setup || ph_ == Ph::Restore || ph_ == Ph::Finishing || ph_ == Ph::Recover) {
        out.phase = setup ? PhaseKind::Setup : ph_ == Ph::Recover ? PhaseKind::Reset : PhaseKind::Restore;
        out.kind = ph_ == Ph::Recover && cut ? Point::Kind::Reset : Point::Kind::Fixed;
        level(1, 5000);
        return out;
    }
    if (ph_ == Ph::DetachGap) {   // the detach family's, or the PPS timeout's re-attach
        out.phase = PhaseKind::Detach;
        if (cut) out.kind = Point::Kind::Reset;
        dark();
        return out;
    }
    if (cut) {
        out.kind = Point::Kind::Reset;
        if (ph_ == Ph::ResetWatch) {
            out.phase = PhaseKind::Reset;
            if (track_.times().up_seen) band(5000); else dark();
            return out;
        }
        out.phase = PhaseKind::Setup;
        level(tgt_pos_ ? tgt_pos_ : 1, tgt_mv_);
        return out;
    }
    if (!tgt_pos_) return out;
    out.pos = tgt_pos_;
    if (!listed(tgt_pos_)) return out;
    const pd::PdoType type = pdo(tgt_pos_).type;
    out.kind = type == pd::PdoType::Fixed ? Point::Kind::Fixed : type == pd::PdoType::Avs ? Point::Kind::Avs : Point::Kind::Pps;
    level(tgt_pos_, tgt_mv_);
    const bool meas = ph_ == Ph::Measure || ph_ == Ph::Frozen;
    out.phase = PhaseKind::Setup;
    if (fam_ == Family::PpsKeepAlive || fam_ == Family::EprKeepAlive) {
        out.judged = ph_ == Ph::KaWait;
        if (out.judged) out.phase = PhaseKind::KeepAlive;
        return out;
    }
    if (fam_ == Family::Transitions) {
        out.judged = ph_ == Ph::LiveBand;
        if (meas || out.judged) out.phase = PhaseKind::Measure;
        out.from_pos = cur_.from;
        out.from_mv = sat16(from_mv_);
        return out;
    }
    // Family::Pps (PPS / AVS / EPR AVS sweeps and probes)
    if (pr_ != Pr::None || ph_ == Ph::Probe) {
        out.phase = PhaseKind::Probe;
        out.cls = static_cast<std::uint8_t>(pr_);
        out.judged = ph_ == Ph::Probe && pb_ && pb_->v.judge;
        return out;
    }
    out.cls = cls_;
    if (w_ < L_.n_prog) {
        out.lo_mv = sat16(prog().lo);
        out.hi_mv = sat16(prog().hi);
    }
    out.pps_down = dir_ < 0;
    if (ph_ == Ph::Hold) {
        out.phase = PhaseKind::Hold;
        out.judged = true;
    } else if (meas) {
        out.phase = PhaseKind::Measure;
        out.from_mv = sat16(from_mv_);
    }
    return out;
}

}  // namespace k2::pdspec
