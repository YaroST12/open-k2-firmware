// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/pd/pd_survey.hpp"

namespace k2::pd {

namespace {

constexpr SvAct action_of(SvField f) {
    switch (f) {
        case SvField::Caps: return SvAct::Caps;
        case SvField::EprList: return SvAct::Epr;
        case SvField::Cable: return SvAct::Cable;
        default: return SvAct::Wire;
    }
}

// The kReread* step behind a Wire field (0 for the others).
constexpr std::uint8_t wire_bit(SvField f) {
    switch (f) {
        case SvField::Identity: return kRereadIdentity;
        case SvField::Svids: return kRereadSvids;
        case SvField::Modes: return kRereadModes;
        case SvField::CapsExt: return kRereadCapsExt;
        case SvField::MfrInfo: return kRereadMfrInfo;
        default: return 0;
    }
}

constexpr SvAct kPlan[] = {SvAct::Caps, SvAct::Wire, SvAct::Epr, SvAct::Cable};

}  // namespace

SvOutcome wire_outcome(const RereadStatus& rs, SvField f) {
    const std::uint8_t bit = wire_bit(f);
    if (rs.ok_mask & bit) return SvOutcome::Answered;
    if (rs.notsup_mask & bit) return SvOutcome::Refused;
    if (rs.sent_mask & bit) return SvOutcome::Silent;
    return f == SvField::Modes && rs.no_svids ? SvOutcome::NoSvids : SvOutcome::NotAsked;
}

void Survey::clear() {
    for (SvEntry& e : e_) e = {};
    started_ = running_ = false;
    act_ = SvAct::None;
}

void Survey::abandon() {
    close_open(SvAct::None, SvState::NotAsked);
    act_ = SvAct::None;
    running_ = false;
}

void Survey::start(const SvCtx& ctx, std::uint32_t now) {
    clear();
    if (!ctx.contract) return;   // nobody to ask: the hint stays
    started_ = true;
    started_at_ = not_before_ = now;
    // One reason for the whole run when it may not send at all; the strongest first.
    SvWhy all = SvWhy::None;
    if (ctx.inline_sink) all = SvWhy::Inline;
    else if (ctx.charger_test) all = SvWhy::ChargerTest;
    else if (ctx.xiaomi_chain) all = SvWhy::XiaomiChain;
    for (unsigned i = 0; i < kSvFields; i++) {
        const SvField f = SvField(i);
        SvWhy why = all;
        if (why == SvWhy::None && ctx.pd20 && (f == SvField::CapsExt || f == SvField::MfrInfo || f == SvField::EprList)) why = SvWhy::Pd20;
        if (why == SvWhy::None && f == SvField::EprList && !ctx.epr_capable) why = SvWhy::NoEpr;
        e_[i] = why == SvWhy::None ? SvEntry{SvState::Pending, SvWhy::None} : SvEntry{SvState::Blocked, why};
    }
    settle_running();
}

void Survey::start_auto(const SvCtx& ctx, std::uint32_t now) {
    start(ctx, now);
    if (!started_) return;
    if (e_[unsigned(SvField::Caps)].state == SvState::Pending) e_[unsigned(SvField::Caps)].state = SvState::Got;   // held, not asked
    if (e_[unsigned(SvField::Cable)].state == SvState::Pending) e_[unsigned(SvField::Cable)] = {};
    settle_running();
}

void Survey::block_open(SvWhy why) {
    for (SvEntry& e : e_)
        if (e.state == SvState::Pending) e = {SvState::Blocked, why};
    act_ = SvAct::None;
    settle_running();
}

unsigned Survey::count(SvState s) const {
    unsigned n = 0;
    for (const SvEntry& e : e_) n += e.state == s;
    return n;
}

unsigned Survey::planned() const {
    unsigned n = 0;
    for (const SvEntry& e : e_) n += e.state != SvState::NotAsked && e.state != SvState::Blocked;
    return n;
}

unsigned Survey::resolved() const { return planned() - count(SvState::Pending); }

std::uint8_t Survey::wire_mask() const {
    std::uint8_t m = 0;
    for (unsigned i = 0; i < kSvFields; i++)
        if (e_[i].state != SvState::Blocked && e_[i].state != SvState::NotAsked) m |= wire_bit(SvField(i));
    return m;
}

bool Survey::open(SvAct a) const {
    for (unsigned i = 0; i < kSvFields; i++)
        if (e_[i].state == SvState::Pending && action_of(SvField(i)) == a) return true;
    return false;
}

SvAct Survey::next_action() const {
    for (SvAct a : kPlan)
        if (open(a)) return a;
    return SvAct::None;
}

void Survey::settle_running() { running_ = started_ && count(SvState::Pending) > 0; }

// The Pending fields of action a (None: of every action) end as `to`.
void Survey::close_open(SvAct a, SvState to) {
    for (unsigned i = 0; i < kSvFields; i++)
        if (e_[i].state == SvState::Pending && (a == SvAct::None || action_of(SvField(i)) == a)) e_[i].state = to;
}

void Survey::set(SvField f, SvOutcome o) {
    SvEntry& e = e_[unsigned(f)];
    if (e.state != SvState::Pending) return;
    switch (o) {
        case SvOutcome::Answered: e.state = SvState::Got; break;
        case SvOutcome::Refused: e.state = SvState::NotSupported; break;
        case SvOutcome::Silent: e.state = SvState::NoAnswer; break;
        case SvOutcome::NotAsked: e.state = SvState::NotAsked; break;
        case SvOutcome::NoSvids: e = {SvState::Blocked, SvWhy::NoSvids}; break;
    }
    settle_running();
}

void Survey::finish(std::uint32_t now) {
    if (act_ == SvAct::None) return;
    close_open(act_, SvState::NoAnswer);
    act_ = SvAct::None;
    not_before_ = now + kSurveyPaceMs;
    settle_running();
}

SvAct Survey::poll(std::uint32_t now, bool sink_quiet, bool line_idle) {
    if (!running_) return SvAct::None;
    if (overdue(now)) {   // the whole run is bounded
        const bool was_in_flight = act_ != SvAct::None;
        if (was_in_flight) close_open(act_, SvState::NoAnswer);
        close_open(SvAct::None, SvState::NotAsked);
        act_ = SvAct::None;
        running_ = false;
        return was_in_flight ? SvAct::Abort : SvAct::None;
    }
    if (act_ != SvAct::None) return SvAct::None;                              // one action at a time
    if (!sink_quiet || !line_idle) return SvAct::None;                        // never over a negotiation or a busy line
    if (std::int32_t(now - not_before_) < 0) return SvAct::None;              // paced
    act_ = next_action();
    return act_;
}

void AutoRead::new_session(std::uint32_t session, bool lost, std::uint32_t now) {
    session_ = session;
    seen_ = true;
    ready_ = spent_ = active_ = drop_ = asked_ = owed_ = false;
    if (lost) { lost_ = true; lost_at_ = now; }
}

void AutoRead::spend(std::uint32_t session) {
    if (!seen_ || session != session_) new_session(session, false, 0);
    spent_ = true;
}

void AutoRead::rearm(std::uint32_t session) {
    new_session(session, false, 0);
    drop_ = asked_ = true;
}

AutoAct AutoRead::step(const AutoIn& in, std::uint32_t now) {
    if (!seen_ || in.session != session_) new_session(in.session, active_ && in.survey_running, now);
    if (active_) {
        if (in.block != SvWhy::None && !in.negotiating) { active_ = false; return AutoAct::Abort; }
        if (!in.survey_running) active_ = false;
        return AutoAct::None;
    }
    if (spent_) return AutoAct::None;
    if (drop_) {   // after rearm: the contract the Hard Reset ended is not the one to read
        if (in.contract) return AutoAct::None;
        drop_ = false;
    }
    if (!in.contract || in.reread_running) { ready_ = false; return AutoAct::None; }   // not ours (yet): a later Ready may still be
    if (!ready_) { ready_ = true; ready_at_ = now; owed_ = true; }
    if (in.block != SvWhy::None || in.survey_running) { spent_ = true; return AutoAct::None; }
    if (std::int32_t(now - ready_at_) < std::int32_t(kAutoSettleMs)) return AutoAct::None;
    spent_ = true;
    if (lost_) {
        lost_ = false;
        if (std::int32_t(now - lost_at_) < std::int32_t(kAutoLostMs)) return AutoAct::None;
    }
    active_ = true;
    return AutoAct::Start;
}

}  // namespace k2::pd
