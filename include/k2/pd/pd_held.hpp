// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// What the Charger and Cable tabs keep after the driver forgets it: the list the charger offers now, once it has held still, more
// power or less. The EPR PDOs stand beside the SPR offers (PDO positions 1..7) they were read with, and only beside those or what
// the same charger lists for another cable identity of the K2's own.
// Same cable = the same Discover Identity words. New data replaces the held only when its content differs, so a sleeping
// charger, a dropped Rd or a detach changes nothing.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/pd/cable_full.hpp"
#include "k2/pd/emk_variant.hpp"
#include "k2/pd/pd.hpp"

namespace k2::pd {

constexpr std::size_t kSprPdos = 7;   // positions 1..7 are the SPR offers; 8 on are EPR

enum class OfferSource : std::uint8_t { None, Sniffed, Probed };
enum class CableSource : std::uint8_t { None, Sniffed, Probed };
inline constexpr std::uint32_t kOfferSettleMs = 800;
inline constexpr std::uint32_t kRebalanceGraceMs = 2500;
inline constexpr std::uint32_t kEprCoalesceMs = 600;
inline constexpr std::uint32_t kPdo1VolatileMask = 1u << 25;   // Dual-Role Data bit toggled between pre/post-auth lists

// The PDOs of a and b are the same offers. Not the message header (its id changes every message) or the receive counter.
inline bool offers_same(const SourceCaps &a, const SourceCaps &b) {
    if (a.valid != b.valid || a.num_pdos != b.num_pdos || a.epr != b.epr) return false;
    for (std::size_t i = 0; i < a.num_pdos && i < kMaxPdos; i++)
        if (a.pdos[i].raw != b.pdos[i].raw) return false;
    return true;
}

// The SPR offers of a list. An EPR one fills the positions it leaves empty before 8 with zero words: they are no offers.
inline std::size_t spr_offers(const SourceCaps &c) {
    std::size_t n = std::min<std::size_t>(c.num_pdos, kSprPdos);
    if (c.num_pdos > kSprPdos)
        while (n > 0 && c.pdos[n - 1].raw == 0) n--;
    return n;
}

// Same SPR part: an EPR-built list starts with the same offers as the charger's SPR one.
inline bool spr_same(const SourceCaps &a, const SourceCaps &b) {
    const std::size_t na = spr_offers(a), nb = spr_offers(b);
    if (na != nb) return false;
    for (std::size_t i = 0; i < na; i++) {
        const std::uint32_t mask = (i == 0) ? ~kPdo1VolatileMask : ~0u;
        if ((a.pdos[i].raw & mask) != (b.pdos[i].raw & mask)) return false;
    }
    return true;
}

// The same offers with the currents aside: a charger test re-attaches one charger through another cable identity, or none.
inline bool same_charger(const SourceCaps &a, const SourceCaps &b) {
    const std::size_t na = spr_offers(a), nb = spr_offers(b);
    if (na != nb) return false;
    for (std::size_t i = 0; i < na; i++)
        if (a.pdos[i].type != b.pdos[i].type || a.pdos[i].min_mv != b.pdos[i].min_mv || a.pdos[i].max_mv != b.pdos[i].max_mv) return false;
    return true;
}

class HeldOffers {
public:
    // `live`: the source's current caps, `epr_live`: its EPR list (valid only when it was read). Call on every pass.
    void capture(const SourceCaps &live, const SourceCaps &epr_live) {
        if (live.valid && live.num_pdos > 0) commit(live);
        capture_epr(live, epr_live);
    }

    // Time-aware: another list is held once it has stood for kOfferSettleMs (at once from a probe, or as the first one with no
    // device inline). A gap without caps or a list replaced sooner changes nothing.
    void capture_settled(const SourceCaps &live, const SourceCaps &epr_live,
                         std::uint32_t now_ms, bool inline_mode, bool probed = false, bool epr_pending = false) {
        settle(live, now_ms, inline_mode, probed, epr_pending && !(epr_live.valid && epr_live.num_pdos > 0));
        capture_epr(live, epr_live);
    }

    bool in_rebalance_grace(std::uint32_t now_ms) const {
        return caps_.valid && had_live_ && static_cast<std::uint32_t>(now_ms - last_live_ms_) < kRebalanceGraceMs;
    }

    const SourceCaps &caps() const { return caps_; }
    // The EPR list read beside the offers held now; empty while the charger offers others (a power cut), back when they are.
    [[gnu::noinline]] std::span<const std::uint32_t> epr() const {
        for (std::size_t i = 0; i < kSprPdos; i++)
            if (epr_of_[i] != spr_word(caps_, i)) return {};
        return {epr_, epr_n_};
    }
    OfferSource source() const { return source_; }
    void mark_probed() { if (caps_.valid) source_ = OfferSource::Probed; }
    // The K2 changed the cable identity it shows (its spoof, its Ra): what the next settled list has less is no power cut. The
    // EPR offers now shown stay beside it. (Baseus 140W: the same EPR words beside its 3 A and its 5 A list.)
    void own_cable_changed() { own_cable_ = true; }
    void clear() { *this = {}; }

private:
    static std::uint32_t spr_word(const SourceCaps &c, std::size_t i) {
        return i >= c.num_pdos ? 0u : i ? c.pdos[i].raw : c.pdos[0].raw & ~kPdo1VolatileMask;
    }

    void settle(const SourceCaps &live, std::uint32_t now_ms, bool inline_mode, bool probed, bool epr_pending) {
        if (!live.valid || live.num_pdos == 0) {
            pending_valid_ = false;
            return;
        }
        last_live_ms_ = now_ms;
        had_live_ = true;
        const bool first = !inline_mode && !caps_.valid;
        if (probed || (first && !epr_pending)) {
            commit(live);
            if (probed) source_ = OfferSource::Probed;
            pending_valid_ = false;
            return;
        }
        if (!pending_valid_ || !offers_same(pending_, live)) {
            pending_ = live;
            pending_since_ = now_ms;
            pending_valid_ = true;
        } else if (static_cast<std::uint32_t>(now_ms - pending_since_) >= (first ? kEprCoalesceMs : kOfferSettleMs)) {
            commit(pending_);
        }
    }

    void commit(const SourceCaps &c) {
        if (source_ == OfferSource::None) source_ = OfferSource::Sniffed;
        const bool own_cable = own_cable_;
        own_cable_ = false;
        if (offers_same(caps_, c)) return;
        if (caps_.num_pdos > kSprPdos && epr().empty()) keep_epr(caps_, caps_);   // EPR mode is over: its list stays beside the SPR one
        if (own_cable && !epr().empty()) stand_beside(c);
        caps_ = c;
    }

    // The driver keeps its list for the whole attach, so only a new message (or its next chunk) is looked at: it was read beside
    // the offers of this moment.
    void capture_epr(const SourceCaps &live, const SourceCaps &epr_live) {
        const std::uint32_t seen = epr_live.valid ? epr_live.rx_count << 8 | epr_live.num_pdos : 0u;
        if (seen == epr_seen_) return;
        epr_seen_ = seen;
        if (epr_live.valid && epr_live.num_pdos > 0) keep_epr(epr_live, live.valid ? live : caps_);
    }

    [[gnu::noinline]] void keep_epr(const SourceCaps &list, const SourceCaps &beside) {
        epr_n_ = static_cast<std::uint8_t>(std::min<std::size_t>(list.num_pdos, kMaxPdos));
        for (std::size_t i = 0; i < epr_n_; i++) epr_[i] = list.pdos[i].raw;
        stand_beside(beside);
    }
    void stand_beside(const SourceCaps &c) {
        for (std::size_t i = 0; i < kSprPdos; i++) epr_of_[i] = spr_word(c, i);
    }

    OfferSource source_ = OfferSource::None;
    std::uint8_t epr_n_ = 0;
    bool pending_valid_ = false;
    bool had_live_ = false;
    bool own_cable_ = false;               // own_cable_changed() since the last settled list
    std::uint32_t pending_since_ = 0;
    std::uint32_t last_live_ms_ = 0;
    std::uint32_t epr_seen_ = 0;           // the driver's EPR list last looked at
    std::uint32_t epr_[kMaxPdos]{};
    std::uint32_t epr_of_[kSprPdos]{};     // the SPR offers it was read beside
    SourceCaps caps_{};
    SourceCaps pending_{};
};

// The same cable: the same ID header, certification, product and cable VDO words (not the answer's bookkeeping).
inline bool cable_same(const Emarker &a, const Emarker &b) {
    return a.valid == b.valid && a.vid == b.vid && a.pid == b.pid && a.num_vdos == b.num_vdos && a.raw_vdos == b.raw_vdos;
}

inline bool plug_same(const cable_full::Plug &a, const cable_full::Plug &b) {
    return a.svids_ack == b.svids_ack && a.nsvid == b.nsvid && a.mode_ack == b.mode_ack && a.svid == b.svid && a.mode == b.mode;
}
inline bool full_same(const cable_full::Full &a, const cable_full::Full &b) {
    return a.valid == b.valid && plug_same(a.p1, b.p1) && a.id2_ack == b.id2_ack && a.id2_n == b.id2_n && a.id2 == b.id2 &&
           plug_same(a.p2, b.p2);
}

// The cable's e-marker and its full read (SVIDs, modes, SOP''). A different cable replaces both; a re-read of the same cable
// replaces the full read only when it fetched the SVIDs, so an identity-only or refused re-read keeps what was learned.
class HeldCable {
public:
    void capture(const Emarker &live, const cable_full::Full &full, emk_variant::Answered answered, bool probed = false) {
        if (!live.valid) return;   // the driver's copies are cleared on detach and when a read starts
        if (!em_.valid || !cable_same(em_, live)) {
            em_ = live;
            full_ = {};
            answered_ = answered;
            source_ = (probed || (full.valid && full.p1.svids_ack)) ? CableSource::Probed : CableSource::Sniffed;
        } else {
            if (answered != answered_ && answered != emk_variant::Answered{}) answered_ = answered;
            if (probed || (full.valid && full.p1.svids_ack)) source_ = CableSource::Probed;
            else if (source_ == CableSource::None) source_ = CableSource::Sniffed;
        }
        if (full.valid && (full.p1.svids_ack || !full_.valid) && !full_same(full_, full)) full_ = full;
    }
    const Emarker &em() const { return em_; }
    const cable_full::Full &full() const { return full_; }
    // The full read, when it belongs to the cable now read (the same identity words); else null.
    const cable_full::Full *full_for(const Emarker &now) const {
        return full_.valid && now.valid && cable_same(em_, now) ? &full_ : nullptr;
    }
    emk_variant::Answered answered() const { return answered_; }
    CableSource source() const { return source_; }
    void mark_probed() { if (em_.valid) source_ = CableSource::Probed; }
    void clear() { *this = {}; }
    bool thunderbolt() const {
        for (std::size_t i = 0; i < full_.p1.nsvid && i < cable_full::kMaxSvids; i++)
            if (full_.p1.svid[i] == cable_full::kSvidTbt) return true;
        return false;
    }

private:
    Emarker em_{};
    cable_full::Full full_{};
    emk_variant::Answered answered_{};
    CableSource source_ = CableSource::None;
};

}  // namespace k2::pd
