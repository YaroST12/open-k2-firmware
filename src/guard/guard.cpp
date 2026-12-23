// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power guard's rules, the cut and the service that joins them: see k2/guard/guard.hpp.
#include "k2/guard/guard.hpp"

#include <algorithm>

#include "k2/core/math_opt.hpp"

namespace k2::guard {

// ---- Fuse ------------------------------------------------------------------------------------------------------------------
bool valid(const FuseCfg& c) {
    if (!(c.ov_mv | c.uv_mv | c.oc_ma | c.op_dw)) return false;
    if (c.ov_mv && (c.ov_mv < 3000 || c.ov_mv > 55000)) return false;
    if (c.uv_mv && (c.uv_mv < 2500 || (c.ov_mv && c.uv_mv >= c.ov_mv))) return false;
    if (c.oc_ma && (c.oc_ma < 50 || c.oc_ma > 12000)) return false;
    if (c.op_dw && (c.op_dw < 5 || c.op_dw > 2400)) return false;
    return c.delay_ms >= 1 && c.delay_ms <= 10000 && c.blank_ms <= 5000 && c.fast_pct >= 150 && c.fast_pct <= 200 && c.retries <= 5 &&
           c.retry_s >= 1 && c.flags < 4;
}

void Fuse::arm(const FuseCfg& c, std::uint32_t now) {
    *this = {};
    cfg_ = c;
    state_ = State::Armed;
    last_ = now;
    blank(now);
}

void Fuse::rearm_lower(const FuseCfg& c, std::uint32_t now) {
    const std::uint16_t old = ov_hold_ ? ov_hold_ : cfg_.ov_mv;
    const std::uint32_t gap = gap_ms_;
    const bool was = armed();
    arm(c, now);
    if (!was) return;
    gap_ms_ = gap;
    hold_ov(old, now);
}

void Fuse::hold_ov(std::uint16_t mv, std::uint32_t now) {
    if (mv <= cfg_.ov_mv) return;
    ov_hold_ = std::max(ov_hold_, mv);
    ov_hold_at_ = now;
}

Trip Fuse::trip(Trip t, std::uint32_t now, std::uint32_t since, std::int32_t mv, std::int32_t ma) {
    state_ = State::Tripped;
    why_ = t;
    over_ms_ = now - since;
    trip_mv_ = mv;
    trip_ma_ = ma;
    return t;
}

Trip Fuse::sample(std::uint32_t now, std::int32_t mv, std::int32_t ma) {
    if (state_ != State::Armed) return Trip::None;
    const std::uint32_t gap = now - last_, dt = std::min<std::uint32_t>(gap, 200);
    gap_ms_ = std::max(gap_ms_, gap);
    last_ = now;
    std::int32_t ov = cfg_.ov_mv;
    if (ov_hold_) {
        if (mv <= ov || now - ov_hold_at_ >= kOvHoldMs) ov_hold_ = 0;
        else ov = ov_hold_;
    }
    if (ov && mv > ov) return trip(Trip::Ov, now, now, mv, ma);
    if (blank_ && now - blank_at_ >= cfg_.blank_ms) blank_ = false;
    if (blank_) {
        uv_n_ = 0;
        oc_over_ = op_over_ = false;
        oc_acc_ = 0;
        return Trip::None;
    }
    if (const std::int32_t uv = cfg_.uv_mv) {   // live once VBUS stood above it; two samples, one reading may be a bus glitch
        if (mv >= uv) { uv_seen_ = true; uv_n_ = 0; }
        else if (uv_seen_) {
            if (uv_n_++ == 0) uv_at_ = now;
            else return trip(Trip::Uv, now, uv_at_, mv, ma);
        }
    }
    const bool at_once = cfg_.delay_ms <= kSampleMs;
    if (const std::int32_t lim = cfg_.oc_ma) {
        if (ma * 100 > lim * cfg_.fast_pct) return trip(Trip::OcFast, now, oc_over_ ? oc_at_ : now, mv, ma);
        const bool over = ma > lim, was = oc_over_;
        oc_over_ = over;
        if (over && !was) oc_at_ = now;
        if (cfg_.flags & kFuseInverse) {
            // heat = time x ((I / limit)^2 - 1), in 1/256; the trip heat is what 2x the limit makes in delay_ms (a factor of 3)
            const std::uint32_t r = std::uint32_t(ma) * 256u / std::uint32_t(lim), r2 = r * r >> 8;
            if (over) oc_acc_ += was ? dt * (r2 - 256u) : 0;
            else oc_acc_ -= std::min(oc_acc_, dt * (256u - r2));
            if (over && (at_once || oc_acc_ >= cfg_.delay_ms * 768u)) return trip(Trip::Oc, now, oc_at_, mv, ma);
        } else if (over && (at_once || now - oc_at_ >= cfg_.delay_ms)) {
            return trip(Trip::Oc, now, oc_at_, mv, ma);
        }
    }
    if (cfg_.op_dw) {
        const bool over = math::mw_of(std::uint32_t(std::max<std::int32_t>(mv, 0)), std::uint32_t(ma)) > cfg_.op_dw * 100u, was = op_over_;
        op_over_ = over;
        if (over && !was) op_at_ = now;
        if (over && (at_once || now - op_at_ >= cfg_.delay_ms)) return trip(Trip::Op, now, op_at_, mv, ma);
    }
    return Trip::None;
}

// ---- Charge limiter --------------------------------------------------------------------------------------------------------
bool valid(const LimitCfg& c) {
    if (!(c.mwh | c.mah | c.secs | c.tail_ma)) return false;
    if (c.mwh > 1000000 || c.mah > 1000000 || c.secs > 604800 || c.flags & ~kFuseResetInline) return false;
    return !c.tail_ma || (c.tail_ma >= 10 && c.start_ma > c.tail_ma && c.start_ma <= 10000 && c.tail_s >= 1 && c.tail_s <= 3600);
}

void Limiter::arm(const LimitCfg& c, std::uint32_t now) {
    *this = {};
    cfg_ = c;
    on_ = true;
    last_ = now;
}

std::uint32_t Limiter::uwh() const { return math::div_u64_to_u32(uj_, 3600u); }
std::uint32_t Limiter::uah() const { return math::div_u64_to_u32(mams_, 3600u); }

Stop Limiter::sample(std::uint32_t now, std::int32_t mv, std::int32_t ma, bool meter) {
    if (!on_) return Stop::None;
    const std::uint32_t gap = now - last_, dt = std::min(gap, kGapMs);
    last_ = now;
    ms_ += gap;
    if (meter) {
        uj_ += std::uint64_t(math::mw_of(std::uint32_t(std::max<std::int32_t>(mv, 0)), std::uint32_t(ma))) * dt;
        mams_ += std::uint64_t(std::uint32_t(ma)) * dt;
        if (cfg_.tail_ma) {
            if (!peak_) {
                hi_ms_ = ma >= cfg_.start_ma ? hi_ms_ + dt : 0;
                peak_ = hi_ms_ >= kPeakMs;
            } else if (ma < cfg_.tail_ma) {
                tail_ms_ += dt;
                calm_ms_ += dt;
                if (calm_ms_ >= kCalmMs) spike_ms_ = 0;
            } else {
                calm_ms_ = 0;
                spike_ms_ += dt;
                if (spike_ms_ > kSpikeMs) tail_ms_ = 0;
            }
        }
    }
    if (cfg_.mwh && uj_ >= std::uint64_t(cfg_.mwh) * 3600000u) return Stop::Energy;
    if (cfg_.mah && mams_ >= std::uint64_t(cfg_.mah) * 3600000u) return Stop::Charge;
    if (cfg_.secs && ms_ / 1000u >= cfg_.secs) return Stop::Time;
    if (cfg_.tail_ma && tail_ms_ >= cfg_.tail_s * 1000u) return Stop::Tail;
    return Stop::None;
}

// ---- Cut -------------------------------------------------------------------------------------------------------------------
void Cut::start(Own own, bool reset_inline, bool dead, std::uint32_t now) {
    own_ = own;
    tries_ = 0;
    start_ = now;
    took_ = 0;
    const bool in = own == Own::InlinePd || own == Own::InlineDpdm;
    if (own == Own::Pd) go(CutState::Release, now);
    else if (dead) done(CutState::Off, now);
    else if (own == Own::Fc) go(CutState::FcRelease, now);
    else if (in && reset_inline) go(CutState::Clamp, now);
    else done(CutState::Alarm, now);
}

// A condition held for kProofMs without a break.
bool Cut::proven(bool ok, std::uint32_t now) {
    if (!ok) { proof_ = false; return false; }
    if (!proof_) { proof_ = true; proof_at_ = now; }
    return now - proof_at_ >= kProofMs;
}

Act Cut::poll(const Facts& f) {
    const std::uint32_t in = f.now - at_;
    const bool at5 = f.meter && f.mv <= 5500;
    switch (state_) {
    case CutState::Release:
        if (!sent_) { sent_ = true; return {Act::K::Release}; }
        if (proven(at5, f.now) || in >= kReleaseMs) go(CutState::Detach, f.now);
        return {};
    case CutState::Detach:
        if (!f.detached && (!sent_ || f.now - sent_at_ >= kRetryMs) && in < kDetachMs) {
            sent_ = true;
            sent_at_ = f.now;
            return {Act::K::Detach};
        }
        if (proven(dead(f), f.now)) done(CutState::Off, f.now);
        else if (in >= kDetachMs) done(at5 ? CutState::At5V : CutState::Failed, f.now);
        return {};
    case CutState::FcRelease:
        if (!sent_) { sent_ = true; return {Act::K::FcStop}; }
        if (proven(at5, f.now)) done(CutState::At5V, f.now);
        else if (in >= kFcMs) go(CutState::Clamp, f.now);
        return {};
    case CutState::Clamp:   // the last means of a fast-charge source, the only one of an inline link
        if (!sent_) {
            sent_ = true;
            dipped_ = false;
            if (own_ != Own::Fc) tries_++;
            return {own_ == Own::InlinePd ? Act::K::HardReset : Act::K::Clamp};
        }
        if (own_ != Own::Fc) { go(CutState::Pause, f.now); return {}; }
        if (proven(at5, f.now)) done(CutState::At5V, f.now);
        else if (in >= kClampMs) done(CutState::Failed, f.now);
        return {};
    case CutState::Pause:
        dipped_ = dipped_ || (f.meter && f.mv < kOffMv);
        if (in < kPauseS[tries_ - 1] * 1000u) return {};
        if (f.ma < kFlowMa) done(CutState::Off, f.now);
        else if (tries_ >= kResets) done(CutState::GaveUp, f.now);
        else {
            if (!dipped_ && own_ == Own::InlinePd) own_ = Own::InlineDpdm;   // the Hard Reset changed nothing
            go(CutState::Clamp, f.now);
        }
        return {};
    default: return {};
    }
}

// ---- The service -----------------------------------------------------------------------------------------------------------
Rule ended_rule(const Service& s) {
    if (s.latched()) return Rule::Fuse;
    const Stop l = s.limiter().why();
    const End e = s.supply().why();
    if (e == End::Limit || (l >= Stop::Energy && l <= Stop::Tail && e <= End::User)) return Rule::Limit;
    return e > End::User ? Rule::Supply : Rule::None;
}

void Service::push(std::uint32_t now, std::int32_t mv, std::int32_t ma) {
    if (trip_n_ && post_ == 0) return;   // frozen around the last trip
    if (trip_n_) post_--;
    ring_[head_] = {std::uint16_t(std::clamp<std::int32_t>(mv, 0, 0xFFFF)), std::uint16_t(std::min<std::int32_t>(ma, 0xFFFF)),
                    std::uint16_t(std::min<std::uint32_t>(now - seen_at_, 0xFFFF))};
    head_ = std::uint8_t((head_ + 1) % ring_.size());
    if (n_ < ring_.size()) n_++;
    seen_at_ = now;
}

int Service::trace(TracePoint* out) const {
    for (int i = 0; i < n_; i++) out[i] = ring_[(head_ + ring_.size() - n_ + i) % ring_.size()];
    return n_;
}

Trip Service::judge(std::uint32_t now, std::int32_t mv, std::int32_t ma) {
    if (!wants_fast() && !post_) return Trip::None;
    push(now, mv, ma);
    own_trip_ = true;
    Trip t = fuse_.sample(now, mv, ma);
    if (t == Trip::None) { own_trip_ = false; t = sfuse_.sample(now, mv, ma); }
    if (t != Trip::None) {
        trip_n_ = n_ > kTracePre ? kTracePre : n_;   // the trip's 1-based place once the points after it are in
        post_ = kTracePost;
        n_ = trip_n_;
        pending_ = true;
    }
    return t;
}

bool Service::fast(std::uint32_t now, std::int32_t mv, std::int32_t ma) {
    if (f_.busy || pending_ || cut_.busy()) return false;
    return judge(now, mv, ma) != Trip::None;
}

void Service::begin_cut(Own own, bool reset_inline) {
    cut_.start(own, reset_inline, Cut::dead(f_), f_.now);
}

void Service::end_supply(End why) {
    supply_.end(why);
    if (sfuse_.armed()) sfuse_.off();
}

bool Service::own_output() {
    const bool pd = f_.own == Own::Pd && !f_.busy && (fuse_.armed() || lim_.on());   // a charger test keeps its own load guard
    const bool retry = retry_wait_ || raise_ || (retries_ && f_.now - retry_at_ < fuse_.cfg().retry_s * 1000u + 5000u);
    out_ = f_.own != Own::InlinePd && f_.own != Own::InlineDpdm && (supply_.on() || (pd && f_.ready) || (out_ && (pd || cut_.busy() || retry)));
    return out_;
}

Act Service::poll(const Facts& f) {
    const bool host_gone = host_ && !f.host;
    host_ = f.host;
    f_ = f;
    // An attach or a level change opens the inrush window (a trim or a keep-alive does not).
    const bool live = f.mv >= 4000;
    const std::int32_t moved = std::int32_t(f.r_mv) - r_mv_;
    if ((live && !live_) || moved >= 200 || moved <= -200) { fuse_.blank(f.now); sfuse_.blank(f.now); }
    live_ = live;
    r_mv_ = f.r_mv;
    if (f.meter) meter_at_ = f.now;
    // The level a retry goes back to: the last contract that stood (a trip can land inside a transition).
    if (f.ready && f.c_mv && !cut_.busy() && !pending_ && !raise_) { held_mv_ = f.c_mv; held_ma_ = f.c_ma; }
    if (f.detached || cut_.busy()) fuse_.forget_uv();
    if (supply_.on() && supply_.state() != SupplyState::On) sfuse_.hold_ov(6000, f.now);

    const Stop stop = lim_.sample(f.now, f.mv, f.ma, f.meter);
    if (f.busy) {                          // a run owns the ports and has its own limits
        end_supply(End::Busy);
        fuse_.blank(f.now);
        retry_wait_ = false;
        return {};
    }
    if (host_gone) supply_off(End::HostGone);
    if (f.meter && !pending_) judge(f.now, f.mv, f.ma);
    if (supply_.on() && f.now - meter_at_ >= Supply::kLostMs) supply_off(End::NoMeter);
    // A far sink's own Request: the contract is that sink's, so the K2 stops driving it and sends nothing more (the cut is an alarm).
    const bool far = f.own == Own::InlinePd || f.own == Own::InlineDpdm;
    if (supply_.on() && far && !pending_) {
        end_supply(End::Inline);
        begin_cut(f.own, false);
    }
    const bool sup = supply_.on();
    const Own own = sup && !far ? Own::Pd : f.own;
    if (pending_) {
        pending_ = false;
        end_supply(End::Fuse);
        lim_.end(Stop::Fuse);
        const Fuse& t = own_trip_ ? fuse_ : sfuse_;
        begin_cut(own, t.cfg().flags & kFuseResetInline);
        retry_wait_ = own_trip_ && !sup && t.why() != Trip::Ov && retries_ < t.cfg().retries && f.own == Own::Pd && held_mv_;
    } else if (stop != Stop::None) {
        lim_.end(stop);
        end_supply(End::Limit);
        begin_cut(own, lim_.cfg().flags & kFuseResetInline);
    }
    if (cut_.busy()) {
        const Act a = cut_.poll(f);
        if (!cut_.busy()) retry_at_ = f.now;
        return a;
    }
    if (retry_wait_) {
        if (cut_.state() != CutState::Off) retry_wait_ = false;
        else if (f.now - retry_at_ >= fuse_.cfg().retry_s * 1000u) {
            retry_wait_ = false;
            retries_++;
            const FuseCfg c = fuse_.cfg();
            fuse_.arm(c, f.now);
            trip_n_ = n_ = 0;              // the trace follows the next trip
            raise_ = held_mv_ > 5200;
            return {Act::K::Attach, 0, held_mv_, held_ma_};
        }
    }
    // From an open Rd an attach ends at 5 V whatever its target: ask once more for the held level when the contract stands.
    if (raise_ && (f.ready || f.now - retry_at_ >= fuse_.cfg().retry_s * 1000u + 5000u)) {
        raise_ = false;
        if (f.ready && f.c_mv < held_mv_ && fuse_.armed()) return {Act::K::Attach, 0, held_mv_, held_ma_};
    }
    if (cut_.state() == CutState::Off && live && f.ready && own == Own::Pd && !latched()) cut_.clear();   // a new contract: the last cut is history
    if (sup) {
        const Act a = supply_.poll(f);
        if (!supply_.on()) {               // it ended by itself: the output goes off
            sfuse_.off();
            begin_cut(Own::Pd, false);
            return cut_.poll(f);
        }
        if (supply_.goal_mv() != goal_) arm_supply_fuse(f.now, false);   // the level taken is not the setpoint
        return a;
    }
    return {};
}

Res Service::fuse_arm(const FuseCfg& c, bool confirm) {
    if (!valid(c)) return Res::BadArg;
    if (f_.busy || cut_.busy()) return Res::Busy;
    if (!f_.meter) return Res::NoMeter;
    if (((c.flags & kFuseResetInline) || c.retries) && !confirm) return Res::NeedConfirm;
    fuse_.arm(c, f_.now);
    retries_ = trip_n_ = n_ = 0;
    reboot_fuse_ = retry_wait_ = raise_ = false;
    seen_at_ = f_.now;
    cut_.clear();
    return Res::Ok;
}

void Service::fuse_off() {
    cut_.stop();
    fuse_.off();
    if (sfuse_.state() == Fuse::State::Tripped) sfuse_.off();
    retry_wait_ = reboot_fuse_ = raise_ = false;
}

void Service::fuse_reset() {
    if (cut_.busy()) return;
    if (sfuse_.state() == Fuse::State::Tripped) sfuse_.off();
    if (fuse_.state() == Fuse::State::Tripped) {
        const FuseCfg c = fuse_.cfg();
        fuse_.arm(c, f_.now);
    }
    retries_ = trip_n_ = n_ = 0;
    retry_wait_ = false;
}

Res Service::limit_arm(const LimitCfg& c, bool confirm) {
    if (!valid(c)) return Res::BadArg;
    if (f_.busy || cut_.busy()) return Res::Busy;
    if (!f_.meter) return Res::NoMeter;
    if (c.flags && !confirm) return Res::NeedConfirm;
    lim_.arm(c, f_.now);
    if (!latched()) cut_.clear();
    return Res::Ok;
}

void Service::limit_off() {
    cut_.stop();
    if (lim_.on()) lim_.end(Stop::User);
}

void Service::arm_supply_fuse(std::uint32_t now, bool fresh) {
    goal_ = supply_.goal_mv();
    FuseCfg c;
    c.ov_mv = std::uint16_t(std::min<std::uint32_t>(goal_ + goal_ / 20u + 300u, 55000u));
    c.oc_ma = std::uint16_t(supply_.set_ma() + supply_.set_ma() / 20u + 50u);
    c.delay_ms = 3000;                     // the walk-down's time: past it the limit is not held
    if (fresh) sfuse_.arm(c, now);
    else sfuse_.rearm_lower(c, now);
}

Res Service::supply_set(std::uint16_t mv, std::uint16_t ma, bool confirm) {
    if (mv < kSetMinMv || mv > f_.cap_mv || ma < kSetMinMa || ma > kSetMaxMa) return Res::BadArg;
    if (latched()) return Res::Tripped;
    if (f_.busy || cut_.busy()) return Res::Busy;
    if (!f_.meter) return Res::NoMeter;
    if (f_.own == Own::InlinePd || f_.own == Own::InlineDpdm) return Res::Inline;
    if (f_.own == Own::Fc) return Res::Busy;
    const bool on = supply_.on();
    if (mv > 5000 && !(on && mv <= supply_.set_mv()) && !confirm) return Res::NeedConfirm;
    cut_.clear();
    supply_.set(mv, ma, f_);
    arm_supply_fuse(f_.now, !on);
    if (!on) {
        trip_n_ = n_ = 0;
        seen_at_ = f_.now;
        // A higher contract may stand: VBUS on its way down from it is no over-voltage of the new level (as at a level change).
        sfuse_.hold_ov(std::uint16_t(std::min<std::int32_t>(f_.mv + f_.mv / 20 + 300, 55000)), f_.now);
    }
    return Res::Ok;
}

void Service::supply_off(End why) {
    if (!supply_.on()) return;
    end_supply(why);
    begin_cut(Own::Pd, false);
}

std::uint8_t Service::marks() const {
    return std::uint8_t((fuse_.state() != Fuse::State::Off ? kMarkFuse : 0) | (lim_.on() ? kMarkLimit : 0) |
                        (supply_.on() || cut_.busy() ? kMarkSupply : 0));
}

void Service::rebooted(std::uint8_t what) {
    if (what & kMarkFuse) reboot_fuse_ = true;
    if (what & kMarkLimit) lim_.mark(Stop::Reboot);
    if (what & kMarkSupply) {
        supply_.mark(End::Reboot);
        cut_.start(Own::Pd, false, false, f_.now);
    }
}

}  // namespace k2::guard
