// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for what the Charger and Cable tabs keep (k2/pd/pd_held.hpp): what counts as the same offers or the same cable,
// that quiet periods change nothing, and that only a different charger or cable replaces what is held.
#include "k2/pd/pd_held.hpp"
#include "test_util.h"

using namespace k2::pd;
namespace cable_full = k2::cable_full;
namespace emk_variant = k2::emk_variant;

namespace {

Emarker em_of(std::uint16_t vid, std::uint32_t cable_vdo, bool valid = true) {
    Emarker e;
    e.valid = valid;
    e.vid = vid;
    e.num_vdos = 5;
    e.raw_vdos[3] = cable_vdo;
    return e;
}

cable_full::Full full_of(std::initializer_list<std::uint16_t> svids, bool acked = true) {
    cable_full::Full f;
    f.valid = true;
    f.p1.svids_ack = acked;
    for (std::uint16_t s : svids) f.p1.svid[f.p1.nsvid++] = s;
    return f;
}

const Emarker kNoEm{};
const cable_full::Full kNoFull{};

SourceCaps caps(std::initializer_list<std::uint32_t> raws, bool epr = false) {
    SourceCaps c;
    c.valid = true;
    c.epr = epr;
    c.num_pdos = static_cast<std::uint8_t>(raws.size());
    std::size_t i = 0;
    for (std::uint32_t r : raws) c.pdos[i++].raw = r;
    return c;
}

const SourceCaps kNone{};

void test_same_offers_ignore_the_message_bookkeeping() {
    SourceCaps a = caps({1, 2, 3}), b = a;
    b.raw_header = 0x1234; b.rx_count = 99; b.active_cc = 2;
    CHECK_EQ(offers_same(a, b), true);
    b.pdos[2].raw = 4;
    CHECK_EQ(offers_same(a, b), false);
    CHECK_EQ(offers_same(caps({1, 2}), caps({1, 2, 3})), false);
    CHECK_EQ(offers_same(caps({1, 2}, false), caps({1, 2}, true)), false);
}

void test_spr_part_is_the_first_seven_positions() {
    const SourceCaps spr = caps({1, 2, 3, 4, 5, 6, 7});
    const SourceCaps eprb = caps({1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, true);
    CHECK_EQ(spr_same(spr, eprb), true);
    CHECK_EQ(spr_same(spr, caps({1, 2, 3, 4, 5, 6, 77})), false);
    CHECK_EQ(spr_same(caps({1, 2}), spr), false);
}

void test_quiet_periods_change_nothing() {
    HeldOffers h;
    const SourceCaps live = caps({10, 20, 30});
    h.capture(live, kNone);
    CHECK_EQ(h.caps().num_pdos, 3);
    h.capture(kNone, kNone);   // the charger sleeps, Rd drops, the port detaches: the driver's lists are empty
    CHECK_EQ(h.caps().valid, true);
    CHECK_EQ(h.caps().pdos[1].raw, 20u);
    SourceCaps empty = caps({});
    h.capture(empty, kNone);   // a valid list with no PDOs is no offer
    CHECK_EQ(h.caps().num_pdos, 3);
}

void test_identical_caps_only_refresh() {
    HeldOffers h;
    SourceCaps a = caps({10, 20, 30});
    a.rx_count = 1;
    h.capture(a, kNone);
    SourceCaps b = a;
    b.rx_count = 2;
    h.capture(b, kNone);
    CHECK_EQ(h.caps().rx_count, 1u);   // not replaced
}

void test_different_caps_replace_and_drop_the_old_epr_list() {
    HeldOffers h;
    h.capture(caps({1, 2, 3, 4, 5, 6, 7}), caps({1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, true));
    CHECK_EQ(h.epr().size(), 10u);
    h.capture(kNone, kNone);
    CHECK_EQ(h.epr().size(), 10u);   // kept while the charger is quiet
    h.capture(caps({1, 2, 3, 4, 5, 6, 77}), kNone);   // a renegotiation with other SPR offers: the EPR list was the old one's
    CHECK_EQ(h.caps().pdos[6].raw, 77u);
    CHECK_EQ(h.epr().size(), 0u);
}

void test_an_epr_built_list_with_the_same_spr_part_keeps_the_epr_list() {
    HeldOffers h;
    h.capture(caps({1, 2, 3, 4, 5, 6, 7}), caps({1, 2, 3, 4, 5, 6, 7, 8, 9}, true));
    h.capture(caps({1, 2, 3, 4, 5, 6, 7, 8, 9}, true), kNone);
    CHECK_EQ(h.caps().num_pdos, 9);
    CHECK_EQ(h.epr().size(), 9u);
}

void test_a_different_epr_list_replaces_the_held_one() {
    HeldOffers h;
    h.capture(caps({1, 2, 3}), caps({1, 2, 3, 8, 9}, true));
    h.capture(caps({1, 2, 3}), caps({1, 2, 3, 8, 90, 91}, true));
    CHECK_EQ(h.epr().size(), 6u);
    CHECK_EQ(h.epr()[4], 90u);
}

void test_cable_stays_after_the_driver_forgets_it() {
    HeldCable h;
    h.capture(em_of(0x2717, 7), full_of({0xFF01, 0x8087}), {});
    CHECK_EQ(h.em().valid, true);
    h.capture(kNoEm, kNoFull, {});   // detach, or a read starting: the driver's copies are cleared
    CHECK_EQ(h.em().vid, 0x2717);
    CHECK_EQ(h.full().p1.nsvid, 2);
    CHECK_EQ(h.thunderbolt(), true);
}

void test_same_identity_without_svids_keeps_them() {
    HeldCable h;
    h.capture(em_of(0x2717, 7), full_of({0xFF01}), {});
    h.capture(em_of(0x2717, 7), full_of({}, false), {});   // a re-read whose SVID step was refused
    CHECK_EQ(h.full().p1.svids_ack, true);
    CHECK_EQ(h.full().p1.svid[0], 0xFF01);
    h.capture(em_of(0x2717, 7), kNoFull, {});   // identity only so far
    CHECK_EQ(h.full().p1.nsvid, 1);
}

void test_a_different_identity_replaces_everything() {
    HeldCable h;
    h.capture(em_of(0x2717, 7), full_of({0xFF01}), {});
    h.capture(em_of(0x2717, 8), kNoFull, {});   // same maker, other cable VDO: another cable
    CHECK_EQ(h.em().raw_vdos[3], 8u);
    CHECK_EQ(h.full().valid, false);   // the old cable's SVIDs are not this one's
    h.capture(em_of(0x05AC, 8), full_of({0x05AC}), {});
    CHECK_EQ(h.em().vid, 0x05AC);
    CHECK_EQ(h.full().p1.svid[0], 0x05AC);
}

void test_a_different_svid_set_replaces_the_held_one() {
    HeldCable h;
    h.capture(em_of(0x2717, 7), full_of({0xFF01}), {});
    h.capture(em_of(0x2717, 7), full_of({0xFF01, 0x8087}), {});
    CHECK_EQ(h.full().p1.nsvid, 2);
    CHECK_EQ(h.thunderbolt(), true);
}

void test_the_answer_variant_follows_the_read() {
    HeldCable h;
    emk_variant::Answered a;
    a.orientation = 2;
    h.capture(em_of(0x2717, 7), kNoFull, a);
    h.capture(kNoEm, kNoFull, {});
    CHECK_EQ(h.answered().orientation, 2);
}

// What a save may take: the held full read, only for the identity it was read from.
void test_the_full_read_is_handed_out_for_its_own_cable_only() {
    HeldCable h;
    CHECK_EQ(h.full_for(em_of(0x2717, 7)) == nullptr, true);
    h.capture(em_of(0x2717, 7), full_of({0xFF01}), {});
    const cable_full::Full* f = h.full_for(em_of(0x2717, 7));
    CHECK_EQ(f != nullptr, true);
    if (f != nullptr) CHECK_EQ(f->p1.svid[0], 0xFF01);
    CHECK_EQ(h.full_for(em_of(0x2717, 8)) == nullptr, true);   // another cable VDO
    CHECK_EQ(h.full_for(em_of(0x05AC, 7)) == nullptr, true);
    CHECK_EQ(h.full_for(kNoEm) == nullptr, true);
    h.capture(em_of(0x2717, 8), kNoFull, {});                  // the next cable, identity only
    CHECK_EQ(h.full_for(em_of(0x2717, 8)) == nullptr, true);
    CHECK_EQ(h.full_for(em_of(0x2717, 7)) == nullptr, true);
}

void test_a_full_read_needs_a_valid_identity() {
    HeldCable h;
    h.capture(kNoEm, full_of({0xFF01}), {});   // a leftover full with no identity is not kept
    CHECK_EQ(h.full().valid, false);
}

Pdo fixed_pdo(std::uint16_t mv, std::uint16_t ma) {
    const std::uint32_t raw = (std::uint32_t(mv / 50u) << 10) | std::uint32_t(ma / 10u);
    return decode_pdo(raw);
}

Pdo epr_avs_pdo(std::uint16_t min_mv, std::uint16_t max_mv, std::uint8_t pdp_w) {
    const std::uint32_t raw = (3u << 30) | (1u << 28) | (std::uint32_t(max_mv / 100u) << 17) |
                              (std::uint32_t(min_mv / 100u) << 8) | std::uint32_t(pdp_w);
    return decode_pdo(raw);
}

SourceCaps offer_15w() {
    SourceCaps c;
    c.valid = true;
    c.num_pdos = 1;
    c.pdos[0] = fixed_pdo(5000, 3000);
    return c;
}

SourceCaps offer_60w() {
    SourceCaps c;
    c.valid = true;
    c.num_pdos = 2;
    c.pdos[0] = fixed_pdo(5000, 3000);
    c.pdos[1] = fixed_pdo(20000, 3000);
    return c;
}

SourceCaps offer_100w() {
    SourceCaps c;
    c.valid = true;
    c.num_pdos = 2;
    c.pdos[0] = fixed_pdo(5000, 3000);
    c.pdos[1] = fixed_pdo(20000, 5000);
    return c;
}

SourceCaps offer_140w() {
    SourceCaps c;
    c.valid = true;
    c.epr = true;
    c.num_pdos = 3;
    c.pdos[0] = fixed_pdo(5000, 3000);
    c.pdos[1] = fixed_pdo(20000, 5000);
    c.pdos[2] = epr_avs_pdo(15000, 28000, 140);
    return c;
}

std::uint32_t max_caps_mw(const SourceCaps &c) {
    std::uint32_t best = 0;
    for (std::size_t i = 0; i < c.num_pdos; i++) best = std::max(best, power_mw(c.pdos[i]));
    return best;
}

void test_settle_gate_rejects_rapid_10hz_offer_storm() {
    HeldOffers h;
    const SourceCaps a = offer_60w();
    const SourceCaps b = offer_100w();

    // 10 Hz alternating offer storm for 2 seconds in inline mode: zero premature commits
    std::uint32_t t = 1000;
    for (int i = 0; i < 20; i++, t += 100) {
        h.capture_settled((i & 1) ? b : a, kNone, t, /*inline_mode=*/true);
        CHECK_EQ(h.caps().valid, false);
        CHECK_EQ(int(h.source()), int(OfferSource::None));
    }

    // Hold steady on a (different from the last storm packet b): must not commit at 799 ms, must commit at 800 ms
    h.capture_settled(a, kNone, t, true);
    h.capture_settled(a, kNone, t + kOfferSettleMs - 1, true);
    CHECK_EQ(h.caps().valid, false);
    h.capture_settled(a, kNone, t + kOfferSettleMs, true);
    CHECK_EQ(h.caps().valid, true);
    CHECK_EQ(max_caps_mw(h.caps()), 60000u);
    CHECK_EQ(int(h.source()), int(OfferSource::Sniffed));
}

void test_initial_boot_glitch_settles_directly_to_140w() {
    HeldOffers h;
    const SourceCaps w15 = offer_15w();
    const SourceCaps w140 = offer_140w();

    // t=1000: 15W boot glitch inline — must never flash on screen
    h.capture_settled(w15, kNone, 1000, /*inline_mode=*/true);
    CHECK_EQ(h.caps().valid, false);

    // t=1200 (200 ms later): 140W arrives, resetting settle window
    h.capture_settled(w140, kNone, 1200, true);
    CHECK_EQ(h.caps().valid, false);

    // t=1999: 799 ms since 140W — still staging
    h.capture_settled(w140, kNone, 1999, true);
    CHECK_EQ(h.caps().valid, false);

    // t=2000: 800 ms since 140W — settles directly to 140W
    h.capture_settled(w140, kNone, 2000, true);
    CHECK_EQ(h.caps().valid, true);
    CHECK_EQ(max_caps_mw(h.caps()), 140000u);
    CHECK_EQ(int(h.source()), int(OfferSource::Sniffed));
}

// Raw PDOs of a UGREEN 65W before and after a real power cut (2026-12-30).
const SourceCaps kUgreen65 = caps({0x0801912C, 0x0002D12C, 0x0004B12C, 0x00164145, 0xC8DC325A, 0xC9A4323C});
const SourceCaps kUgreen50 = caps({0x0801912C, 0x0002D12C, 0x0004B12C, 0x001640FA, 0xC8DC325A, 0xC9A4322F});

// The list offered now is the one held, more power or less: a smaller one after the settle time, the full one the same way.
void test_a_power_cut_shows_the_list_offered_now() {
    HeldOffers h;
    h.capture_settled(kUgreen65, kNone, 0, true);
    h.capture_settled(kUgreen65, kNone, kOfferSettleMs, true);
    CHECK_EQ(h.caps().pdos[3].raw, 0x00164145u);

    h.capture_settled(kUgreen50, kNone, 2000, true);
    h.capture_settled(kUgreen50, kNone, 2000 + kOfferSettleMs - 1, true);
    CHECK_EQ(h.caps().pdos[3].raw, 0x00164145u);
    h.capture_settled(kUgreen50, kNone, 2000 + kOfferSettleMs, true);
    CHECK_EQ(h.caps().pdos[3].raw, 0x001640FAu);
    CHECK_EQ(h.caps().pdos[5].raw, 0xC9A4322Fu);
    CHECK_EQ(int(h.source()), int(OfferSource::Sniffed));

    h.capture_settled(offer_15w(), kNone, 4000, true);   // fewer offers: the others are gone
    h.capture_settled(offer_15w(), kNone, 4000 + kOfferSettleMs, true);
    CHECK_EQ(h.caps().num_pdos, 1);

    h.capture_settled(kUgreen65, kNone, 6000, true);
    h.capture_settled(kUgreen65, kNone, 6000 + kOfferSettleMs - 1, true);
    CHECK_EQ(h.caps().num_pdos, 1);
    h.capture_settled(kUgreen65, kNone, 6000 + kOfferSettleMs, true);
    CHECK_EQ(offers_same(h.caps(), kUgreen65), true);
}

// A Hard Reset, a gap without caps and a list replaced within the settle time change nothing, on a cut list as on the full one.
void test_short_lists_and_gaps_change_nothing() {
    for (const SourceCaps *held : {&kUgreen65, &kUgreen50}) {
        HeldOffers h;
        h.capture_settled(*held, kNone, 0, true);
        h.capture_settled(*held, kNone, kOfferSettleMs, true);
        h.capture_settled(kNone, kNone, 1000, true);                         // the Hard Reset
        h.capture_settled(offer_15w(), kNone, 2000, true);                   // its first list
        h.capture_settled(offer_15w(), kNone, 2000 + kOfferSettleMs - 1, true);
        CHECK_EQ(offers_same(h.caps(), *held), true);
        h.capture_settled(*held, kNone, 2000 + kOfferSettleMs, true);        // replaced in time
        CHECK_EQ(offers_same(h.caps(), *held), true);
        h.capture_settled(offer_15w(), kNone, 3000, true);
        h.capture_settled(kNone, kNone, 3500, true);                         // the gap starts the settle time over
        h.capture_settled(offer_15w(), kNone, 3900, true);
        h.capture_settled(offer_15w(), kNone, 3900 + kOfferSettleMs - 1, true);
        CHECK_EQ(offers_same(h.caps(), *held), true);
    }
}

// The EPR list stands beside the SPR offers it was read with: away while the charger offers others, back with them. The driver
// keeps its copy all along, and a new answer belongs to the offers of its own time.
void test_the_epr_list_follows_its_spr_offers() {
    const SourceCaps full = caps({0x0A81912C, 0x0002D12C, 0x000641F4}), cut = caps({0x0A81912C, 0x0002D12C, 0x0006412C});
    SourceCaps epr = caps({0x0A81912C, 0x0002D12C, 0x000641F4, 0, 0, 0, 0, 0x0008C1F4}, true);
    epr.rx_count = 1;
    HeldOffers h;
    std::uint32_t t = 0;
    const auto hold = [&](const SourceCaps &live, const SourceCaps &e) {
        for (int i = 0; i < 10; i++) h.capture_settled(live, e, t += 100, true);
    };
    hold(full, epr);
    CHECK_EQ(h.epr().size(), 8u);
    h.capture_settled(cut, epr, t += 100, true);
    CHECK_EQ(h.epr().size(), 8u);   // not settled yet
    hold(cut, epr);
    CHECK_EQ(h.caps().pdos[2].raw, 0x0006412Cu);
    CHECK_EQ(h.epr().size(), 0u);
    hold(full, epr);
    CHECK_EQ(h.epr().size(), 8u);
    CHECK_EQ(h.epr()[7], 0x0008C1F4u);

    h.own_cable_changed();            // the K2 took its 5 A identity off: the lower list is no cut
    hold(cut, epr);
    CHECK_EQ(h.epr().size(), 8u);
    hold(full, epr);                  // more under the same identity: other offers again
    CHECK_EQ(h.epr().size(), 0u);
    hold(cut, epr);
    h.own_cable_changed();
    hold(cut, epr);                   // an identity that changed nothing is used up: what comes next is the charger's doing
    hold(full, epr);
    CHECK_EQ(h.epr().size(), 0u);
    hold(cut, epr);
    h.own_cable_changed();
    hold(full, epr);
    CHECK_EQ(h.epr().size(), 8u);

    SourceCaps again = caps({0x0A81912C, 0x0002D12C, 0x0006412C, 0, 0, 0, 0, 0x0008C12C}, true);   // asked again during a cut
    again.rx_count = 2;
    hold(cut, epr);
    hold(cut, again);
    CHECK_EQ(h.epr().size(), 8u);
    CHECK_EQ(h.epr()[7], 0x0008C12Cu);
    hold(full, again);
    CHECK_EQ(h.epr().size(), 0u);
}

// A run that leaves EPR mode: the live list loses its EPR part, the SPR offers are the same, so the EPR ones are kept beside them.
void test_leaving_epr_mode_keeps_its_offers() {
    const SourceCaps spr = caps({0x0A81912C, 0x0002D12C, 0x000641F4});
    HeldOffers h;
    std::uint32_t t = 0;
    const auto hold = [&](const SourceCaps &live) { for (int i = 0; i < 10; i++) h.capture_settled(live, kNone, t += 100, true); };
    hold(spr);
    CHECK_EQ(h.epr().size(), 0u);
    hold(caps({0x0A81912C, 0x0002D12C, 0x000641F4, 0, 0, 0, 0, 0x0008C1F4}, true));
    CHECK_EQ(h.caps().num_pdos, 8);
    hold(spr);
    CHECK_EQ(h.caps().num_pdos, 3);
    CHECK_EQ(h.epr().size(), 8u);
    hold(caps({0x0A81912C, 0x0002D12C, 0x0006412C}));
    CHECK_EQ(h.epr().size(), 0u);
}

void test_probed_commits_immediately_and_overrides_prior() {
    HeldOffers h;
    const SourceCaps w140 = offer_140w();
    const SourceCaps w60 = offer_60w();

    // Non-inline initial commit is immediate with OfferSource::Sniffed
    h.capture_settled(w140, kNone, 100, /*inline_mode=*/false);
    CHECK_EQ(h.caps().valid, true);
    CHECK_EQ(max_caps_mw(h.caps()), 140000u);
    CHECK_EQ(int(h.source()), int(OfferSource::Sniffed));

    // A probed offer needs no settle time
    h.capture_settled(w60, kNone, 150, /*inline_mode=*/true, /*probed=*/true);
    CHECK_EQ(max_caps_mw(h.caps()), 60000u);
    CHECK_EQ(int(h.source()), int(OfferSource::Probed));

    // mark_probed() only marks when caps are valid
    HeldOffers empty;
    empty.mark_probed();
    CHECK_EQ(int(empty.source()), int(OfferSource::None));
    empty.capture_settled(w60, kNone, 200, false);
    empty.mark_probed();
    CHECK_EQ(int(empty.source()), int(OfferSource::Probed));
}

void test_clear_wipes_offers_epr_provenance_and_staging() {
    HeldOffers h;
    const SourceCaps w140 = offer_140w();
    const SourceCaps w60 = offer_60w();

    h.capture_settled(w140, caps({1, 2, 3, 4, 5, 6, 7, 8, 9}, true), 100, false, /*probed=*/true);
    h.capture_settled(w60, kNone, 200, true);   // start staging a pending offer
    CHECK_EQ(h.caps().valid, true);
    CHECK_EQ(h.epr().size(), 9u);
    CHECK_EQ(int(h.source()), int(OfferSource::Probed));

    h.clear();
    CHECK_EQ(h.caps().valid, false);
    CHECK_EQ(h.epr().size(), 0u);
    CHECK_EQ(int(h.source()), int(OfferSource::None));

    // Quiet wire after clear must not revive any old pending staging
    h.capture_settled(kNone, kNone, 2000, true);
    CHECK_EQ(h.caps().valid, false);
}

void test_cable_provenance_and_clear() {
    HeldCable h;
    CHECK_EQ(int(h.source()), int(CableSource::None));
    h.mark_probed();   // no-op when empty
    CHECK_EQ(int(h.source()), int(CableSource::None));

    // Sniffed identity without SVIDs
    h.capture(em_of(0x2717, 7), kNoFull, {});
    CHECK_EQ(int(h.source()), int(CableSource::Sniffed));

    // Same cable with full SVID ACK upgrades to Probed
    h.capture(em_of(0x2717, 7), full_of({0xFF01}), {});
    CHECK_EQ(int(h.source()), int(CableSource::Probed));

    // Subsequent identity-only capture of same cable keeps Probed
    h.capture(em_of(0x2717, 7), kNoFull, {});
    CHECK_EQ(int(h.source()), int(CableSource::Probed));

    // Different cable without probe resets provenance to Sniffed
    h.capture(em_of(0x05AC, 9), kNoFull, {});
    CHECK_EQ(int(h.source()), int(CableSource::Sniffed));
    h.mark_probed();
    CHECK_EQ(int(h.source()), int(CableSource::Probed));

    // Different cable with probed=true sets Probed immediately even without full SVIDs
    h.capture(em_of(0x1037, 11), kNoFull, {}, /*probed=*/true);
    CHECK_EQ(int(h.source()), int(CableSource::Probed));

    h.clear();
    CHECK_EQ(h.em().valid, false);
    CHECK_EQ(h.full().valid, false);
    CHECK_EQ(int(h.source()), int(CableSource::None));
}

// In EPR mode the live list is the whole EPR one: positions the charger leaves empty before 8 are zero words (Baseus 140W,
// hardware 2026-12-23: 6 SPR offers, a zero word at 7, EPR at 8 and 9). Its SPR part is still the charger's plain 6-offer list.
void test_an_epr_list_with_an_empty_position_is_the_same_charger() {
    const SourceCaps spr = caps({0x0A81912C, 0x0002D12C, 0x0004B12C, 0x0006412C, 0xC8DC323C, 0xC9A4323C});
    const SourceCaps epr = caps({0x0A81912C, 0x0002D12C, 0x0004B12C, 0x0006412C, 0xC8DC323C, 0xC9A4323C, 0, 0x0008C1F4, 0xD230968C});
    CHECK_EQ(spr_same(epr, spr), true);
    CHECK_EQ(same_charger(epr, spr), true);
    CHECK_EQ(same_charger(spr, epr), true);
    CHECK_EQ(same_charger(epr, caps({0x0A81912C, 0x0002D12C, 0x0004B12C, 0x0006412C, 0xC8DC323C})), false);
}

void test_spr_same_ignores_pdo1_drd_bit() {
    const SourceCaps pre = caps({0x0A81912Cu, 0x0002D12Cu, 0x0003C12Cu});
    const SourceCaps post = caps({0x0881912Cu, 0x0002D12Cu, 0x0003C12Cu});   // bit 25 (DRD) flipped
    CHECK_EQ(spr_same(pre, post), true);

    HeldOffers h;
    h.capture_settled(pre, caps({0x0A81912Cu, 0x0002D12Cu, 0x0003C12Cu, 0, 0, 0, 0, 0x0088C1F4u}, true), 100, false);
    CHECK_EQ(h.epr().size(), 8u);
    h.capture_settled(post, kNone, 1000, false);
    h.capture_settled(post, kNone, 1000 + kOfferSettleMs, false);
    CHECK_EQ(h.epr().size(), 8u);   // EPR list preserved across DRD toggle
}

void test_rebalance_grace_window() {
    HeldOffers h;
    const SourceCaps w140 = offer_140w();
    h.capture_settled(w140, kNone, 1000, false);
    CHECK_EQ(h.in_rebalance_grace(1000), true);

    // Live caps disappear during a brief rebalance / hard reset
    h.capture_settled(kNone, kNone, 1500, false);
    CHECK_EQ(h.in_rebalance_grace(1500), true);
    CHECK_EQ(h.in_rebalance_grace(1000 + kRebalanceGraceMs - 1), true);
    CHECK_EQ(h.in_rebalance_grace(1000 + kRebalanceGraceMs), false);

    h.clear();
    CHECK_EQ(h.in_rebalance_grace(1100), false);
}

void test_epr_pending_coalesces_until_epr_arrives_or_timeout() {
    HeldOffers h;
    const SourceCaps spr = offer_60w();
    const SourceCaps epr = caps({1, 2, 3, 4, 5, 6, 7, 8, 9}, true);

    // Non-inline initial attach with epr_pending=true: stages SPR list for up to kEprCoalesceMs
    h.capture_settled(spr, kNone, 100, /*inline_mode=*/false, /*probed=*/false, /*epr_pending=*/true);
    CHECK_EQ(h.caps().valid, false);
    h.capture_settled(spr, kNone, 100 + kEprCoalesceMs - 1, false, false, true);
    CHECK_EQ(h.caps().valid, false);

    // EPR list arrives before timeout -> commits immediately with both SPR and EPR
    h.capture_settled(spr, epr, 400, false, false, false);
    CHECK_EQ(h.caps().valid, true);
    CHECK_EQ(h.epr().size(), 9u);

    // If EPR never arrives by kEprCoalesceMs, SPR list commits on timeout
    HeldOffers h2;
    h2.capture_settled(spr, kNone, 100, false, false, true);
    CHECK_EQ(h2.caps().valid, false);
    h2.capture_settled(spr, kNone, 100 + kEprCoalesceMs, false, false, true);
    CHECK_EQ(h2.caps().valid, true);
    CHECK_EQ(h2.epr().size(), 0u);
}

}  // namespace

int main() {
    test_same_offers_ignore_the_message_bookkeeping();
    test_spr_part_is_the_first_seven_positions();
    test_quiet_periods_change_nothing();
    test_identical_caps_only_refresh();
    test_different_caps_replace_and_drop_the_old_epr_list();
    test_an_epr_built_list_with_the_same_spr_part_keeps_the_epr_list();
    test_a_different_epr_list_replaces_the_held_one();
    test_cable_stays_after_the_driver_forgets_it();
    test_same_identity_without_svids_keeps_them();
    test_a_different_identity_replaces_everything();
    test_a_different_svid_set_replaces_the_held_one();
    test_the_answer_variant_follows_the_read();
    test_the_full_read_is_handed_out_for_its_own_cable_only();
    test_a_full_read_needs_a_valid_identity();
    test_settle_gate_rejects_rapid_10hz_offer_storm();
    test_initial_boot_glitch_settles_directly_to_140w();
    test_a_power_cut_shows_the_list_offered_now();
    test_short_lists_and_gaps_change_nothing();
    test_the_epr_list_follows_its_spr_offers();
    test_leaving_epr_mode_keeps_its_offers();
    test_probed_commits_immediately_and_overrides_prior();
    test_clear_wipes_offers_epr_provenance_and_staging();
    test_cable_provenance_and_clear();
    test_an_epr_list_with_an_empty_position_is_the_same_charger();
    test_spr_same_ignores_pdo1_drd_bit();
    test_rebalance_grace_window();
    test_epr_pending_coalesces_until_epr_arrives_or_timeout();
    return test_report("test_pd_held");
}
