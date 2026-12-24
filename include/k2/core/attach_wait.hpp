// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The level somebody asked for (`pd attach <mv>`, `pd request`, the Trigger page), followed until the source has given or refused it.
// It is kept when there is no list yet, when the list in hand is from before the K2 took its Rd off, and when the source attached
// anew instead of answering; it is asked once more, matched by offer and never by position, when a new list has been answered with
// the K2's own 5 V contract. A list may grow in a second step (`two-step-list`), so "not offered" is said only after pd::kListGrowMs.
// The caller drops it on `stop`, a release, `pd detach` and any other control command; every end but a grant leaves why().
// Pure: the facts come from the caller.
#pragma once
#include <cstdint>

#include "k2/core/bss_zero.hpp"
#include "k2/pd/attach_pick.hpp"
#include "k2/pd/pd_passive.hpp"
#include "k2/pd/pd_sink.hpp"

namespace k2::attach_wait {

inline constexpr std::uint32_t kWaitMs = 10000;   // the cable change's detach gap, a slow-waking source, a line fallback

struct Facts {
    std::uint32_t now = 0;
    std::int32_t vbus_mv = -1;     // -1 = the meter did not answer
    std::uint32_t caps_seq = 0;    // moves with every Source_Capabilities
    std::int32_t cap_mv = 0;       // the K2's request ceiling
    bool blocked = false;          // inline, a run, a fast-charge trigger, the bench supply or a tripped fuse
    bool preparing = false;        // the driver opens CC for a list it can answer: the Request is still to go out
};

enum class Act : std::uint8_t { None, Wait, Listen, Ask, Ended };

class Wait {
public:
    // Keeps the level until a list is in; false when there is nothing above the attach's own 5 V to keep. Replaces an older one.
    bool arm(std::uint16_t mv, std::uint16_t ma, std::uint32_t now, std::uint32_t caps_seq = 0) {
        drop();
        if (mv <= pd::kAttachDefaultMv) return false;
        begin(Phase::List, pd::PdoType::Unknown, mv, ma, now, caps_seq);
        return true;
    }
    // A Request for the offer `d` went out (`old_list`: it did not, the list is from before the Rd went off). PDO 1 at 5 V is what
    // every attach ends with: nothing to follow.
    void follow(const pd::Pdo& d, const pd::Choice& c, std::uint32_t now, std::uint32_t caps_seq, bool old_list) {
        drop();
        if (d.type == pd::PdoType::Unknown || (d.type == pd::PdoType::Fixed && d.max_mv <= pd::kAttachDefaultMv)) return;
        begin(old_list ? Phase::ListOld : Phase::Sent, d.type, d.type == pd::PdoType::Fixed || !c.mv ? d.max_mv : c.mv, c.ma, now, caps_seq);
    }
    void drop() { phase_ = Phase::Off; why_ = pd::SinkResult::None; }
    // Another control command: a level that waits is over, one that is out is only watched (not asked again), an old end is forgotten.
    void other_command() {
        if (unlisted()) refuse(pd::SinkResult::Aborted);
        else if (phase_ == Phase::Sent) phase_ = Phase::Again;
        else if (phase_ == Phase::Off) why_ = pd::SinkResult::None;
    }
    bool pending() const { return phase_ != Phase::Off; }
    pd::SinkResult why() const { return why_; }   // None: nothing ended without its level since the last command
    std::uint16_t mv() const { return mv_; }
    bool unlisted() const { return phase_ >= Phase::List; }   // no list in hand has the offer yet

    // Listen: the caller keeps the K2's Rd on for the next list. Ask: the caller sends `ask` now, then asked() or refuse() (neither
    // while the driver is busy: it is offered again). Ended: without the level, why() says how.
    Act poll(const Facts& f, const pd::SinkStatus& s, const pd::SourceCaps& caps, pd::Choice& ask) {
        if (!pending()) return Act::None;
        if (f.blocked) return refuse(pd::SinkResult::Aborted);
        const bool dark = f.vbus_mv >= 0 && f.vbus_mv < kGoneMv;
        const bool own_5v = s.held && s.auto_hold;   // the driver answered a new list by itself
        Act a = Act::Wait;
        if (!unlisted()) {
            if (f.preparing) return Act::Wait;
            const bool idle = s.state == pd::SinkState::Idle;
            if (!own_5v && !(idle && (s.result == pd::SinkResult::None || s.result == pd::SinkResult::TxFailed))) {
                if (!idle && s.state != pd::SinkState::Ready && s.state != pd::SinkState::Failed) return Act::Wait;
                // Kept here: a later attach's own 5 V would read "ok". A Hard Reset too: the level itself may have caused it.
                if (!s.held) return refuse(s.result);
                drop();
                return Act::None;
            }
            if (dark) return refuse(pd::SinkResult::Aborted);
            if (phase_ == Phase::Again) return refuse(pd::SinkResult::TxFailed);
            phase_ = Phase::ListOld;
            a = Act::Listen;
        }
        if (pd::user_hold(s)) return refuse(pd::SinkResult::Aborted);   // somebody else asked for a level
        const std::uint16_t now = static_cast<std::uint16_t>(f.now);
        if (static_cast<std::uint8_t>(f.caps_seq) != seq_) {
            seq_ = static_cast<std::uint8_t>(f.caps_seq);
            list_at_ = now ? now : 0xFFFF;
            phase_ = Phase::ListUp;
        }
        if (dark) {
            if (phase_ == Phase::ListUp) return refuse(pd::SinkResult::Aborted);
            phase_ = Phase::List;
        } else if (phase_ == Phase::List && f.vbus_mv >= kUpMv) phase_ = Phase::ListUp;
        if (static_cast<std::uint16_t>(now - at_) >= kWaitMs) return refuse(pd::SinkResult::Timeout);
        if (!list_at_ || s.state != pd::SinkState::Ready || !caps.valid) return a;
        const bool grown = static_cast<std::uint16_t>(now - list_at_) >= pd::kListGrowMs;
        const bool any = type_ == pd::PdoType::Unknown;   // `pd attach`: the nearest offer, once the list is whole
        ask = any ? pd::pick_attach_pdo(caps, mv_, ma_, f.cap_mv) : pd::lookup_held(caps, mv_, ma_, type_);
        const bool exact = ask.pos != 0 && (!any || ask.mv == mv_ || caps.pdos[ask.pos - 1u].max_mv == mv_);
        if (!exact && !grown) return a;
        if (ask.pos == 0 || (any && caps.pdos[ask.pos - 1u].max_mv <= pd::kAttachDefaultMv)) return refuse(pd::SinkResult::BadChoice);
        return Act::Ask;
    }
    void asked() { phase_ = Phase::Again; }
    Act refuse(pd::SinkResult why) {
        phase_ = Phase::Off;
        why_ = why;
        return Act::Ended;
    }

private:
    // Again: asked on the new list, not a third time. List*: waiting for a list; VBUS has not been up since, is up (its fall is the
    // source leaving), or is still the last attach's (it may fall).
    enum class Phase : std::uint8_t { Off, Sent, Again, List, ListUp, ListOld };
    static constexpr std::int32_t kUpMv = 4000, kGoneMv = 3000;
    void begin(Phase p, pd::PdoType t, std::uint16_t mv, std::uint16_t ma, std::uint32_t now, std::uint32_t seq) {
        phase_ = p; type_ = t;
        mv_ = mv; ma_ = ma; at_ = static_cast<std::uint16_t>(now); seq_ = static_cast<std::uint8_t>(seq); list_at_ = 0;
    }
    Phase phase_ K2_BSS_INIT(Phase::Off);
    pd::SinkResult why_ K2_BSS_INIT(pd::SinkResult::None);
    pd::PdoType type_ K2_BSS_ZERO;
    std::uint8_t seq_ K2_BSS_INIT(0);
    std::uint16_t mv_ K2_BSS_INIT(0);
    std::uint16_t ma_ K2_BSS_INIT(0);
    std::uint16_t at_ K2_BSS_INIT(0);        // low 16 bits of the clock: every span here is far below 65 s
    std::uint16_t list_at_ K2_BSS_INIT(0);   // the last new list, 0 = none yet
};

}  // namespace k2::attach_wait
