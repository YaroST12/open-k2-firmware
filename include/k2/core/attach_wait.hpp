// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The level somebody asked for (`pd attach <mv>`, `pd request`, the Trigger page), followed until the source has given or refused it.
// It waits (queue()) while a Request, EPR entry or re-announce of the K2's own is under way. It is kept when there is no list yet, when the list in hand is from before the K2 took its Rd off, and when the source attached
// anew instead of answering; it is asked once more when a new list has been answered with the K2's own 5 V contract.
// It belongs to the charger it was asked of: only the list it was asked from, with offers added at its end at most, is asked again
// (so at the same position), and an Rp gone for longer than the K2's own detach explains ends it. A list may grow in a second step
// (`two-step-list`), so any other list is refused only after pd::kListGrowMs. When in doubt it ends: another charger is another question.
// A `pd attach` level is asked of whatever list comes, from an offer that has it (pd::pick_exact_pdo), else it ends NotOffered.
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
inline constexpr std::uint32_t kRpGoneMs = pd::kRdOffGapMs + 1000;   // the Rd-off gap after a detach of the K2's own, two scans

struct Facts {
    std::uint32_t now = 0;
    std::int32_t vbus_mv = -1;     // -1 = the meter did not answer
    std::uint32_t caps_seq = 0;    // moves with every Source_Capabilities
    std::int32_t cap_mv = 0;       // the K2's request ceiling
    bool rp = true;                // a source's Rp is on the line
    bool blocked = false;          // inline, a run, a fast-charge trigger, the bench supply or a tripped fuse
    bool preparing = false;        // the driver opens CC for a list it can answer: the Request is still to go out
};

enum class Act : std::uint8_t { None, Wait, Listen, Ask, Ended };

class Wait {
public:
    // Keeps the level until a list is in; false when there is nothing to keep (the attach's own 5 V at any current). Replaces an older one.
    bool arm(std::uint16_t mv, std::uint16_t ma, std::uint32_t now, std::uint32_t caps_seq = 0) {
        drop();
        if (!ma && (!mv || mv == pd::kAttachDefaultMv)) return false;
        begin(Phase::List, mv, ma, now, caps_seq);
        return true;
    }
    // A Request for the offer c.pos of `caps` went out (`old_list`: it did not, the list is from before the Rd went off). PDO 1 at
    // 5 V is what every attach ends with: nothing to follow.
    void follow(const pd::SourceCaps& caps, const pd::Choice& c, std::uint32_t now, std::uint32_t caps_seq, bool old_list) {
        drop();
        const pd::Pdo& d = caps.pdos[c.pos - 1u];
        if (d.type == pd::PdoType::Unknown || (d.type == pd::PdoType::Fixed && d.max_mv <= pd::kAttachDefaultMv)) return;
        keep(old_list ? Phase::ListOld : Phase::Sent, caps, c, now, caps_seq);
    }
    // The driver is busy with our own message: `c` is asked when that ends, 5 V too (the level on its way may be a higher one).
    void queue(const pd::SourceCaps& caps, const pd::Choice& c, std::uint32_t now, std::uint32_t caps_seq) {
        drop();
        keep(Phase::Queued, caps, c, now, caps_seq);
        listed_ = true;
    }
    // `pd attach`'s queued level is not tied to the list in hand.
    void any_offer(std::uint16_t mv, std::uint16_t ma) {
        if (phase_ == Phase::Queued) { pos_ = 0; mv_ = mv; ma_ = ma; }
    }
    void drop() { phase_ = Phase::Off; why_ = pd::SinkResult::None; }
    // `pd attach` on a list in hand that does not have the level: nothing waits, the end is kept like any other.
    void not_offered(std::uint16_t mv, std::uint16_t ma, std::uint16_t top_ma) {
        drop();
        mv_ = mv; ma_ = ma; top_ = top_ma;
        why_ = pd::SinkResult::NotOffered;
    }
    // Another control command or a link reset: a level that waits is over, one that is out is only watched (not asked again), an old
    // end is forgotten.
    [[gnu::noinline]] void other_command() {
        if (phase_ >= Phase::Queued) refuse(pd::SinkResult::Aborted);   // not sent yet
        else if (phase_ == Phase::Sent) phase_ = Phase::Again;
        else if (phase_ == Phase::Off) why_ = pd::SinkResult::None;
    }
    bool pending() const { return phase_ != Phase::Off; }
    pd::SinkResult why() const { return why_; }   // None: nothing ended without its level since the last command
    std::uint16_t mv() const { return mv_; }
    std::uint16_t ma() const { return ma_; }
    std::uint16_t top_ma() const { return top_; }   // NotOffered: the most the offers had at mv(), 0 = not that voltage
    bool unlisted() const { return phase_ >= Phase::List; }   // no list in hand has the offer yet

    // A Request that is out is judged by what the source does with it alone: the asked level on the output is never a refusal.
    // Listen: the caller keeps the K2's Rd on for the next list. Ask: the caller sends `ask` now, then asked() or refuse() (neither
    // while the driver is busy: it is offered again). Ended: without the level, why() says how.
    Act poll(const Facts& f, const pd::SinkStatus& s, const pd::SourceCaps& caps, pd::Choice& ask) {
        if (!pending()) return Act::None;
        const bool dark = f.vbus_mv >= 0 && f.vbus_mv < kGoneMv;
        const bool own_5v = s.held && s.auto_hold;   // the driver answered a new list by itself
        Act a = Act::Wait;
        if (phase_ < Phase::Queued) {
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
        if (f.blocked) return refuse(pd::SinkResult::Aborted);
        if (phase_ != Phase::Queued && s.state == pd::SinkState::Ready && pd::user_hold(s))   // somebody else asked for a level: maybe the same
            return refuse(s.mv == mv_ ? pd::SinkResult::None : pd::SinkResult::Aborted);
        const std::uint16_t now = static_cast<std::uint16_t>(f.now);
        if (static_cast<std::uint8_t>(f.caps_seq) != seq_) {
            seq_ = static_cast<std::uint8_t>(f.caps_seq);
            mark_ = now;
            listed_ = true;
            if (phase_ != Phase::Queued) phase_ = Phase::ListUp;
        }
        if (dark) {
            if (phase_ == Phase::ListUp || phase_ == Phase::Queued) return refuse(pd::SinkResult::Aborted);
            phase_ = Phase::List;
        } else if (phase_ == Phase::List && f.vbus_mv >= kUpMv) phase_ = Phase::ListUp;
        if (static_cast<std::uint16_t>(now - at_) >= kWaitMs) return refuse(pd::SinkResult::Timeout);
        const std::uint16_t age = static_cast<std::uint16_t>(now - mark_);
        if (!listed_) {
            if (f.rp || !pos_) mark_ = now;
            else if (age >= kRpGoneMs) return refuse(pd::SinkResult::Aborted);   // the asked charger left
            return a;
        }
        if (s.state != pd::SinkState::Ready || !caps.valid) return a;
        const bool grown = age >= pd::kListGrowMs;
        bool exact, offered;
        if (pos_) {   // else: another charger's list, a short one so far, or no longer the offer that was asked
            ask = {pos_, mv_, ma_};
            exact = offered = caps.num_pdos >= pos_ && list_id(caps, n_) == id_;
        } else {   // `pd attach`: an offer with the level and the current, the list given its time to be whole
            ask = pd::pick_exact_pdo(caps, mv_, ma_, f.cap_mv, &top_);
            exact = offered = ask.pos != 0;
        }
        if (!exact && !grown) return a;
        return offered ? Act::Ask : refuse(pos_ ? pd::SinkResult::BadChoice : pd::SinkResult::NotOffered);
    }
    void asked() { phase_ = phase_ == Phase::Queued ? Phase::Sent : Phase::Again; }   // queued: this was its first time
    Act refuse(pd::SinkResult why) {
        phase_ = Phase::Off;
        why_ = why;
        return Act::Ended;
    }

private:
    // Again: asked on the new list, not a third time. Queued: not sent yet, its list is in hand. List*: waiting for a list; VBUS has not been up since, is up (its fall is the
    // source leaving), or is still the last attach's (it may fall).
    enum class Phase : std::uint8_t { Off, Sent, Again, Queued, List, ListUp, ListOld };
    static constexpr std::int32_t kUpMv = 4000, kGoneMv = 3000;
    // The first n slots, an empty one is 0: a shorter list never matches.
    [[gnu::noinline]] static std::uint16_t list_id(const pd::SourceCaps& caps, unsigned n) {
        std::uint32_t h = 0;
        for (unsigned i = 0; i < n; i++) h = ((h << 5 | h >> 27) ^ caps.pdos[i].raw) * 2654435761u;
        return static_cast<std::uint16_t>(h >> 16);
    }
    void keep(Phase p, const pd::SourceCaps& caps, const pd::Choice& c, std::uint32_t now, std::uint32_t seq) {
        const pd::Pdo& d = caps.pdos[c.pos - 1u];
        begin(p, d.type == pd::PdoType::Fixed || !c.mv ? d.max_mv : c.mv, c.ma, now, seq);
        pos_ = c.pos;
        n_ = caps.num_pdos < 7 ? caps.num_pdos : std::uint8_t(7);   // the SPR part: every attach starts with it, EPR offers follow an entry
        id_ = list_id(caps, n_);
    }
    void begin(Phase p, std::uint16_t mv, std::uint16_t ma, std::uint32_t now, std::uint32_t seq) {
        phase_ = p; pos_ = 0; listed_ = false; top_ = 0;
        mv_ = mv; ma_ = ma; at_ = static_cast<std::uint16_t>(now); seq_ = static_cast<std::uint8_t>(seq); mark_ = at_;
    }
    Phase phase_ K2_BSS_INIT(Phase::Off);
    pd::SinkResult why_ K2_BSS_INIT(pd::SinkResult::None);
    std::uint8_t pos_ K2_BSS_INIT(0);        // the asked offer, 0 = `pd attach`: any charger, any offer with the level
    std::uint8_t n_ K2_BSS_INIT(0);          // the slots list_id() covers
    bool listed_ K2_BSS_INIT(false);         // a new list is in
    std::uint8_t seq_ K2_BSS_INIT(0);
    std::uint16_t mv_ K2_BSS_INIT(0);
    std::uint16_t ma_ K2_BSS_INIT(0);
    std::uint16_t top_ K2_BSS_INIT(0);       // top_ma()
    std::uint16_t at_ K2_BSS_INIT(0);        // low 16 bits of the clock: every span here is far below 65 s
    std::uint16_t mark_ K2_BSS_INIT(0);      // listed_: the last new list; before it: when the Rp was last there
    std::uint16_t id_ K2_BSS_INIT(0);        // list_id() of the list it was asked from
};

}  // namespace k2::attach_wait
