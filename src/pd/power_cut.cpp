// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/pd/power_cut.hpp"

#include <algorithm>

namespace k2::pd {

namespace {
// Status, Power Status byte (USB PD 3.2 6.5.2): what limits the source's power.
constexpr unsigned kLimCable = 0x02, kLimPorts = 0x04, kLimInput = 0x08, kLimTemp = 0x20;
constexpr unsigned kLimSource = kLimPorts | kLimInput | kLimTemp;
constexpr std::uint8_t kAlertOtp = 0x08;

// The best fixed level in watts, 0 without a whole list (an EPR one whose later chunk was missed ends in its SPR half).
std::uint8_t fixed_w(const SourceCaps& c) {
    std::uint32_t best = 0;
    if (c.valid && !c.epr_partial)
        for (std::size_t i = 0; i < c.num_pdos && i < kMaxPdos; i++)
            if (c.pdos[i].type == PdoType::Fixed) best = std::max(best, std::uint32_t(c.pdos[i].max_mv) * c.pdos[i].max_ma);
    return std::uint8_t(std::min<std::uint32_t>((best + 500000u) / 1000000u, 255u));
}
}  // namespace

unsigned PowerCut::step(const PowerCutIn& in) {
    if (in.gen != gen_ || in.busy) {
        *this = {};
        gen_ = in.gen;
        key_ = in.key;
        if (in.busy) return kNone;
    }
    if (in.key != key_ || in.ours) {
        key_ = in.key;
        held_ = true;
        hold_at_ = in.now;
    } else if (held_ && in.now - hold_at_ >= kHoldMs) {
        held_ = false;
    }
    const SourceInfo si = parse_source_info(in.asked.answer(kAskSourceInfo));

    if (in.asked.alerts != alerts_) {
        alerts_ = in.asked.alerts;
        if (in.asked.alert & kAlertOtp) { hot_ = true; hot_at_ = in.now; }
    }
    if (hot_ && !fell_ && in.now - hot_at_ >= kAlertMs) hot_ = false;
    Status st;   // the charger's own: inline the device may be asked for its Status too
    parse_status(in.asked.answer(kAskStatus), st);
    if (in.status_rx != status_rx_) {   // the same bytes again are news too
        status_rx_ = in.status_rx;
        old_status_ = false;
        if (st.temp_status == 1) hot_ = false;
    }
    if (old_status_) st = {};
    unsigned bits = st.power_status;

    std::uint8_t v[3] = {si.present_w, fixed_w(in.caps), std::uint8_t(!in.status_rx ? 0 : bits & kLimSource ? 1 : 2)};
    unsigned low = 0;   // the sources that tell of a cut
    for (unsigned i = 0; i < 3; i++) {
        const unsigned x = v[i];
        if (x && x != raw_[i]) {
            // The first list of the attach starts the hold. The first Status or Source_Info does not: a K2 that only listens hears
            // it when the device asks because of the cut.
            if (i == kList && !base_[i]) { held_ = true; hold_at_ = in.now; }
            else if (x > raw_[i] && base_[i] && i != kBits) {
                if (i == kList && x > raw_[kInfo]) old_info_ = true;   // offers more than Source_Info told
                if (x >= base_[i] && (!held_ || raw_[i] < base_[i])) {   // all of the power is back: what was read before is history
                    old_status_ = true;
                    hot_ = false;
                    st = {};
                    bits = 0;
                    if (v[kBits]) v[kBits] = 2;
                }
            }
            if (i == kInfo) old_info_ = false;
            raw_[i] = std::uint8_t(x);
            at_[i] = in.now;
            if (held_ || x > base_[i]) base_[i] = std::uint8_t(x);
        }
        // A rise counts at once, a fall when it stays: until then the level before it stands.
        if (raw_[i] > now_[i] || in.now - at_[i] >= (i == kBits ? kNoWattsMs : kSettleMs)) now_[i] = raw_[i];
        if (now_[i] < base_[i]) low |= 1u << i;
    }
    if (old_info_) low &= ~(1u << kInfo);

    const unsigned info_max = std::max(si.max_w, base_[kInfo]);
    unsigned w = low & 1u << kList ? now_[kList] : 255u;
    if (!old_info_ && now_[kInfo] < info_max) w = std::min<unsigned>(w, now_[kInfo]);
    if (w == 255u) w = 0;
    const bool fell = low != 0;
    max_ = std::uint8_t(std::max<unsigned>(info_max, base_[kList]));

    why_ = LimitWhy::None;
    if (w || (bits & kLimSource)) {
        if (hot_ || (bits & kLimTemp) || st.temp_status >= 2) why_ = LimitWhy::Hot;
        else if (bits & kLimPorts) why_ = LimitWhy::Shared;
        else if (bits & kLimInput) why_ = LimitWhy::Input;
    }
    // The cable does not change within an attach: it explains no cut.
    if (why_ == LimitWhy::None && !fell && (bits & kLimCable)) why_ = LimitWhy::Cable;

    const bool moved = fell != fell_ || (fell && w != w_);
    fell_ = fell;
    w_ = std::uint8_t(w);
    if (!moved) return kNone;
    const std::uint8_t level = w ? std::uint8_t(w) : std::uint8_t(255);
    if (!fell || (said_ && level >= said_)) return kLog;
    said_ = level;
    return kLog | kTell;
}

}  // namespace k2::pd
