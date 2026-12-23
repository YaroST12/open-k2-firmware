// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The bench supply: see k2/guard/supply.hpp.
#include "k2/guard/supply.hpp"

#include <algorithm>
#include <cstdlib>

#include "k2/core/math_opt.hpp"
#include "k2/pd/pd_sink.hpp"

namespace k2::guard {

namespace {
constexpr int kSprSlots = 7;
constexpr std::uint32_t kEprCapable = 1u << 23;   // PDO 1

// The offer as one number: the SPR objects only (an EPR entry adds the others to the same list).
std::uint32_t list_id(const pd::SourceCaps* c) {
    if (!c || !c->valid || c->epr_partial) return 0;
    std::uint32_t h = 1;
    for (int i = 0; i < kSprSlots && i < c->num_pdos; i++) if (c->pdos[i].raw) h = (h << 5 | h >> 27) ^ c->pdos[i].raw;
    return h | 1;
}

int step_of(pd::PdoType t) { return t == pd::PdoType::Pps ? 20 : t == pd::PdoType::Avs ? 100 : 0; }
}  // namespace

Level pick(const Facts& f, std::uint16_t mv, std::uint16_t ma) {
    Level best;
    std::uint32_t best_rank = 0;
    const pd::SourceCaps* const lists[2] = {f.caps, f.epr ? nullptr : f.info};
    for (int l = 0; l < 2; l++) {
        const pd::SourceCaps* c = lists[l];
        if (!c || !c->valid) continue;
        for (int i = l ? kSprSlots : 0; i < c->num_pdos && i < int(pd::kMaxPdos); i++) {
            const pd::Pdo& d = c->pdos[i];
            const int step = step_of(d.type);
            if (step ? (mv < d.min_mv || mv > d.max_mv) : (d.type != pd::PdoType::Fixed || d.max_mv > mv)) continue;
            // A PPS source need not limit below 1 A: ask it for 1 A and let the walk hold less.
            const std::uint16_t ask = d.type == pd::PdoType::Pps ? std::max(ma, kPpsMinMa) : ma;
            const std::uint16_t at = step ? std::uint16_t(mv / step * step) : mv;   // on the object's own grid, never above the setpoint
            const pd::Plan p = pd::plan_request(*c, {std::uint8_t(i + 1), at, ask}, f.cap_mv, true);
            if (p.err != pd::Err::Ok || p.mv > mv) continue;
            // ranges before fixed levels; then enough current; then the finer step; then the most current (fixed: the highest level)
            const std::uint32_t rank = (step ? 1u << 20 : 0u) + (step && p.ma >= ma ? 1u << 19 : 0u) +
                                       (step == 20 ? 1u << 18 : 0u) + (step ? p.ma : p.mv);
            if (rank <= best_rank) continue;
            best_rank = rank;
            best = {std::uint8_t(i + 1), d.type, p.mv, p.ma, d.min_mv, std::uint16_t(std::min<std::uint32_t>(d.max_mv, f.cap_mv)),
                    std::uint16_t(step)};
        }
    }
    return best;
}

void Supply::set(std::uint16_t mv, std::uint16_t ma, const Facts& f) {
    set_mv_ = goal_ = mv;
    set_ma_ = ma;
    at_ = set_at_ = f.now;
    sent_ = no_ = false;
    n_ = refusals_ = 0;
    trim_ = walk_ = sum_mv_ = sum_ma_ = 0;
    settle_ms_ = 0;
    mode_ = Mode::None;
    if (!on()) { requests_ = 0; end_ = End::None; req_ = 0; mean_mv_ = 0; resets_ = f.resets; list_ = 0; lost_at_ = 0; ready_at_ = f.now - kLostMs; }
    state_ = on() && list_ ? SupplyState::Set : SupplyState::Attach;
    lv_ = {};
}

void Supply::refused(bool busy) {
    if (!on()) return;
    if (state_ != SupplyState::Attach) requests_--;
    sent_ = false;
    in_flight_ = false;
    if (!busy) no_ = true;   // the next poll ends the run, or keeps the level it has
}

// The level on a new list, taken only when it gives the same voltage (or more, up to the setpoint) and no less of the current
// asked for. Its Request goes out once the sink engine has answered the list.
bool Supply::repick(const Facts& f) {
    const Level l = pick(f, set_mv_, set_ma_);
    if (!l.pos || (l.step ? set_mv_ : l.mv) < goal_ || l.ma < std::min(set_ma_, lv_.ma)) return false;
    lv_ = l;
    goal_ = l.step ? set_mv_ : l.mv;
    if (!l.step) walk_ = 0;
    state_ = SupplyState::Set;
    sent_ = in_flight_ = no_ = false;
    refusals_ = n_ = 0;
    trim_ = sum_mv_ = sum_ma_ = 0;
    hold_until_ = 0;
    at_ = ready_at_ = f.now;
    return true;
}

std::int32_t Supply::bound(std::int32_t mv, bool no_load) const {
    if (no_load) mv = std::min<std::int32_t>(mv, goal_ + 2 * lv_.step);
    mv = std::clamp<std::int32_t>(mv, lv_.lo, lv_.hi);
    mv = mv / lv_.step * lv_.step;
    return mv < lv_.lo ? mv + lv_.step : mv;
}

[[gnu::noinline]] Act Supply::request(std::int32_t mv, const Facts& f) {
    req_ = std::uint16_t(mv);
    requests_++;
    sent_ = in_flight_ = true;
    ready_at_ = f.now;
    n_ = 0;
    sum_mv_ = sum_ma_ = 0;
    return {Act::K::Request, lv_.pos, req_, lv_.ma};
}

Act Supply::poll(const Facts& f) {
    if (!on()) return {};
    if (state_ != SupplyState::Attach) {
        if (f.resets != resets_) { end(End::SourceReset); return {}; }
        const std::uint32_t id = list_id(f.caps);
        if (id && list_ && id != list_) {   // another list: after the K2's own vendor chain, or a source sharing its power
            list_ = id;
            if (lv_.pos && !repick(f)) { end(End::ListChanged); return {}; }
        }
        if (f.detached || (!f.ready && !f.negotiating)) {
            if (!lost_at_) lost_at_ = f.now | 1;
            if (f.now - lost_at_ > kLostMs) { end(End::Lost); return {}; }
        } else {
            lost_at_ = 0;
        }
    }
    switch (state_) {
    case SupplyState::Attach:
        if (f.ready && !f.detached && f.caps && f.caps->valid) {
            resets_ = f.resets;
            list_ = list_id(f.caps);
            state_ = SupplyState::List;
            at_ = f.now;
            sent_ = false;
            return {};
        }
        if (no_ || f.now - at_ >= kAttachMs) { end(End::NoSource); return {}; }
        if (!sent_ && !f.ready && !f.negotiating && f.now - ready_at_ >= kLostMs) { sent_ = true; ready_at_ = f.now; return {Act::K::Attach, 0, 5000, 0}; }
        return {};
    case SupplyState::List: {
        // An EPR source's upper ranges come with the attach's own read, a moment after the contract.
        const Level l = pick(f, set_mv_, set_ma_);
        const bool more = !f.epr && f.caps && (f.caps->pdos[0].raw & kEprCapable) && !(f.info && f.info->valid);
        if (more && (!l.step || l.ma < set_ma_) && f.now - at_ < kListMs) return {};
        state_ = SupplyState::Set;
        at_ = f.now;
        [[fallthrough]];
    }
    case SupplyState::Set:
        if (!lv_.pos) {
            lv_ = pick(f, set_mv_, set_ma_);
            if (!lv_.pos) { end(End::NoLevel); return {}; }
            goal_ = lv_.step ? set_mv_ : lv_.mv;
        }
        if (no_ || f.now - at_ >= kSetMs) { end(End::Refused); return {}; }
        if (!sent_) {                        // walk_ is 0 but after a new list: the current stays limited
            if (f.negotiating || (requests_ && f.now - ready_at_ < 100)) return {};
            return request(walk_ ? bound(goal_ - walk_, false) : lv_.mv, f);
        }
        if (f.now == ready_at_ || !f.ready || f.negotiating) return {};
        if (f.pos == lv_.pos && f.c_mv == req_) {
            state_ = SupplyState::On;
            mode_ = walk_ ? Mode::Cc : Mode::Cv;
            in_flight_ = false;
            ready_at_ = f.now;
        } else if (f.now - ready_at_ >= kLostMs) {
            end(End::Refused);   // settled on something else: the source said no
        }
        return {};
    case SupplyState::On: return regulate(f);
    case SupplyState::Off: break;
    }
    return {};
}

Act Supply::regulate(const Facts& f) {
    if (f.negotiating || !f.ready) { ready_at_ = f.now; n_ = 0; sum_mv_ = sum_ma_ = 0; return {}; }
    if (in_flight_ || no_) {
        const bool took = !no_ && f.c_mv == req_ && f.pos == lv_.pos;
        if (!took && !no_ && f.now - ready_at_ < kSettleMs) return {};
        in_flight_ = false;
        if (took) {
            refusals_ = 0;
        } else {               // a refused move: keep the contract there is, try again later, give up the third time
            no_ = false;
            if (++refusals_ >= 3) { end(End::Refused); return {}; }
            req_ = f.c_mv;
            trim_ = req_ - goal_ + walk_;
            hold_until_ = (f.now + 2000) | 1;
        }
        ready_at_ = f.now;
        return {};
    }
    if (f.c_mv != req_) { end(End::Lost); return {}; }   // somebody else moved the contract
    if (!lv_.step) {           // a fixed level: nothing to move, the readout and the fuse stay
        mean_mv_ = f.mv;
        return {};
    }
    if (hold_until_ && std::int32_t(f.now - hold_until_) < 0) return {};
    hold_until_ = 0;
    if (trim_ > 2 * lv_.step && f.ma < kNoLoadMa) {   // the load left: the trim for its cable drop goes now
        trim_ = 0;
        const std::int32_t to = bound(goal_ - walk_, true);
        if (to != req_) return request(to, f);
    }
    if (f.now - ready_at_ < kSettleMs) return {};
    if (n_ == 0) { first_mv_ = f.mv; moving_ = false; }
    if (std::abs(f.mv - first_mv_) > kSteadyMv) moving_ = true;
    sum_mv_ += f.mv;
    sum_ma_ += f.ma;
    if (++n_ < kWindow) return {};
    const std::int32_t v = sum_mv_ / kWindow, i = sum_ma_ / kWindow, lim = set_ma_;
    n_ = 0;
    sum_mv_ = sum_ma_ = 0;
    mean_mv_ = v;
    const std::int32_t step = lv_.step, band = std::max<std::int32_t>(lim / 50, 30);
    const bool no_load = i < kNoLoadMa;
    if (i > lim + band) {
        mode_ = Mode::Cc;
        walk_ += std::clamp<std::int32_t>(math::mul_div_i32(v, i - lim, i), step, 500);
        walk_ = std::min<std::int32_t>(walk_, std::max<std::int32_t>(goal_ - lv_.lo, 0));
    } else if (walk_ > 0) {
        if (i < lim - band) walk_ = std::max<std::int32_t>(0, walk_ - std::clamp<std::int32_t>(math::mul_div_i32(v, lim - i, 2 * lim), step, 1000));
        if (walk_ == 0) mode_ = Mode::Cv;
    } else if (i >= lim - std::max<std::int32_t>(lim / 20, 50) && v < goal_ - std::max<std::int32_t>(goal_ / 50, 2 * step)) {
        mode_ = Mode::Cc;      // the source limits: the voltage error is its answer, not ours to integrate
    } else {
        mode_ = Mode::Cv;
        const std::int32_t err = moving_ ? 0 : goal_ - v;
        if (err > step || err < -step) {
            const std::int32_t cap = std::max<std::int32_t>(goal_ * kTrimPct / 100, step);
            trim_ = std::clamp<std::int32_t>(trim_ + (err + (err > 0 ? step / 2 : -step / 2)) / step * step, -cap, no_load ? 2 * step : cap);
        } else if (!settle_ms_ && !moving_) {
            settle_ms_ = std::max<std::uint32_t>(f.now - set_at_, 1);
        }
    }
    const std::int32_t to = bound(goal_ - walk_ + trim_, no_load);
    if (to != req_) return request(to, f);
    return {};
}

}  // namespace k2::guard
