// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Report card store (k2/chargertest/report_card_store.hpp) on a littlefs RAM disk that can lose power at any program or
// erase, and the boot's move of the cards of the old card ring (k2/chargertest/report_card_move.hpp) on a RAM flash.
#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

#include "card_steps_fixture.h"
#include "k2/chargertest/report_card_delta.hpp"
#include "k2/chargertest/report_card_move.hpp"
#include "k2/chargertest/report_card_store.hpp"
#include "ramdisk.hpp"
#include "ramflash.hpp"
#include "test_util.h"

using namespace k2;
namespace rc = k2::report_card;

static std::array<std::uint8_t, rc::kWork> g_work;
static std::span<std::uint8_t> work() { return g_work; }

// The store as the tests call it: ext() into a buffer of its own.
struct Store : rc::Store {
    using rc::Store::Store;
    std::array<std::uint8_t, rc::deep::kMaxBlob> buf;
    std::span<const std::uint8_t> ext(std::uint16_t no) { return rc::Store::ext(no, buf); }
};

// The volume on a RAM disk; reboot() mounts it again with a fresh store (no RAM state survives) and, like the boot, moves
// the cards of the old ring (`ring`, on its own RAM flash) when old records were written since the last move.
struct Vol {
    static constexpr std::uint32_t kBlocks = 64;
    k2test::RamDisk disk{kBlocks};
    std::unique_ptr<fs::Fs> f;
    std::unique_ptr<Store> s;
    k2test::RamFlash old;
    std::unique_ptr<ringlog::Ring> ring;
    bool moved = true;
    rc::RingMove last_move;
    Vol() {
        ring = std::make_unique<ringlog::Ring>(old, flash::kOldCardRingBase, flash::kOldCardRingSectors, flash::kCardRingKind);
        ring->scan();
        reboot();
    }
    void reboot() {
        s.reset();
        f = std::make_unique<fs::Fs>(disk, kBlocks);
        bool fm = false;
        f->mount_or_format(fm);
        s = std::make_unique<Store>(*f, work);
        s->settle();
        if (!moved) {
            std::vector<std::uint8_t> idx(rc::kMoveIndex + 4);   // at an odd offset, as the device's arena past kWork
            last_move = rc::move_ring(*ring, *s, std::span(idx).subspan(1));
            moved = last_move.err == rc::Err::Ok;
        }
    }
    void idle() { s->merge(); }
    rc::Err put(rc::Card& c) { return s->put(c); }
};

static rc::Card card(uint32_t fp, int pass = 1, int fail = 0, unsigned max_mv = 9000) {
    rc::Card c;
    c.id.fp = fp; c.fw = 0xABCD; c.uptime_s = fp;
    for (int i = 0; i < pass; ++i) c.group[i] = {rc::GV::Pass, uint16_t(max_mv), 0, 0};
    for (int i = 0; i < fail; ++i) c.group[6 + i] = {rc::GV::Fail, 0, 3, 13};
    return c;
}
static std::vector<rc::Card> all(Store& s) {
    std::array<rc::Card, rc::kMaxCards + 2> buf;
    const size_t n = s.list(buf);
    return {buf.begin(), buf.begin() + n};
}

static void test_empty_and_first_put() {
    Vol v; Store& s = *v.s;
    CHECK_EQ(all(s).size(), 0u);
    rc::Card c = card(0x1111);
    CHECK_EQ(int(s.put(c)), int(rc::Err::Ok));
    CHECK_EQ(c.card_no, 1); CHECK_EQ(c.runs, 1);
    rc::Card g;
    CHECK_EQ(s.find(0x1111, g), 1);
    CHECK_EQ(g == c, 1);
    CHECK_EQ(s.get(1, g), 1);
    CHECK_EQ(s.get(2, g), 0);
    rc::Card none;
    CHECK_EQ(int(s.put(none)), int(rc::Err::Invalid));   // fp 0 = no identity
    v.reboot();                                          // the card is on flash, not in RAM
    CHECK_EQ(v.s->find(0x1111, g), 1);
    CHECK_EQ(g == c, 1);
}

static void test_retest_replaces_and_keeps_name() {
    Vol vol; Store& s = *vol.s;
    rc::Card a = card(0x1111), b = card(0x2222);
    s.put(a); s.put(b);
    CHECK_EQ(int(s.rename(1, "Desk Anker")), int(rc::Err::Ok));
    rc::Card a2 = card(0x1111, 2, 1);
    s.put(a2);
    CHECK_EQ(a2.card_no, 1); CHECK_EQ(a2.runs, 2);
    CHECK_STR(a2.name, "Desk Anker");
    const auto v = all(s);
    CHECK_EQ(v.size(), 2u);
    CHECK_EQ(v[0].id.fp, 0x1111u);      // newest first
    CHECK_EQ(v[1].id.fp, 0x2222u);
    CHECK_EQ(v[0].counts().fail, 1u);
    CHECK_EQ(int(s.rename(1, "bad/name")), int(rc::Err::Invalid));
    CHECK_EQ(int(s.rename(9, "Nope")), int(rc::Err::NotFound));
}

// set_id fills a missing charger identity only: a card that has one, a placeholder vid or a missing card is refused.
static void test_set_id_fills_only_a_missing_identity() {
    Vol vol; Store& s = *vol.s;
    rc::Card a = card(0x1111), b = card(0x2222);
    b.id.vid = 0x05AC; b.id.pid = 0x0001;
    s.put(a); s.put(b);
    CHECK_EQ(int(s.set_id(1, 0x2B01, 0x0042)), int(rc::Err::Ok));
    rc::Card g;
    CHECK_EQ(s.get(1, g), 1);
    CHECK_EQ(g.id.vid, 0x2B01); CHECK_EQ(g.id.pid, 0x0042); CHECK_EQ(g.id.fp, 0x1111u);
    CHECK_EQ(g.group[0].max_mv, 9000);
    CHECK_EQ(g.name[0] != 0 && g.name_auto, true);                   // an unnamed card gets the save's auto name
    CHECK_EQ(int(s.set_id(1, 0x2717, 0)), int(rc::Err::Invalid));    // now set: never overwritten
    CHECK_EQ(int(s.set_id(2, 0x2717, 0)), int(rc::Err::Invalid));
    CHECK_EQ(int(s.set_id(9, 0x2717, 0)), int(rc::Err::NotFound));
    rc::Card c = card(0x3333);
    s.put(c);
    CHECK_EQ(int(s.set_id(3, 0, 5)), int(rc::Err::Invalid));
    CHECK_EQ(int(s.set_id(3, 0xFFFF, 5)), int(rc::Err::Invalid));
    CHECK_EQ(int(s.rename(3, "Mine")), int(rc::Err::Ok));
    CHECK_EQ(int(s.set_id(3, 0x2717, 5)), int(rc::Err::Ok));
    CHECK_EQ(s.get(3, g), 1);
    CHECK_STR(g.name, "Mine");                                       // a user name stays
    vol.reboot();
    CHECK_EQ(vol.s->get(1, g), 1);
    CHECK_EQ(g.id.vid, 0x2B01);
}

static void test_rename_keeps_order() {
    Vol vol; Store& s = *vol.s;
    rc::Card a = card(0x1111), b = card(0x2222);
    s.put(a); s.put(b);
    CHECK_EQ(int(s.rename(1, "Old one")), int(rc::Err::Ok));
    std::array<uint16_t, 4> n{};
    CHECK_EQ(s.numbers(n), 2u);
    CHECK_EQ(n[0], 2); CHECK_EQ(n[1], 1);
}

static void test_remove() {
    Vol vol; Store& s = *vol.s;
    rc::Card a = card(0x1111), b = card(0x2222);
    s.put(a); s.put(b);
    CHECK_EQ(int(s.remove(1)), int(rc::Err::Ok));
    CHECK_EQ(all(s).size(), 1u);
    CHECK_EQ(int(s.remove(1)), int(rc::Err::NotFound));
    vol.reboot();                                // the tombstone is on flash
    CHECK_EQ(all(*vol.s).size(), 1u);
    rc::Card a2 = card(0x1111);                  // the same charger again starts a new card
    vol.s->put(a2);
    CHECK_EQ(a2.runs, 1);
    CHECK_EQ(a2.card_no, 3);
    CHECK_EQ(all(*vol.s).size(), 2u);
}

static void test_numbers_are_newest_first() {
    Vol vol; Store& s = *vol.s;
    std::array<uint16_t, rc::kMaxCards> n{};
    CHECK_EQ(s.numbers(n), 0u);
    rc::Card a = card(0x1111), b = card(0x2222), c = card(0x3333);
    s.put(a); s.put(b); s.put(c);
    s.remove(2);
    CHECK_EQ(s.numbers(n), 2u);
    CHECK_EQ(n[0], 3);
    CHECK_EQ(n[1], 1);
    std::array<uint16_t, 1> one{};
    CHECK_EQ(s.numbers(one), 1u);                 // clipped to the buffer
    CHECK_EQ(one[0], 3);
}

static void test_retests_keep_run_counts() {
    Vol vol;
    for (int round = 1; round <= 200; ++round) {     // many re-tests of three chargers: the ring goes round several times
        rc::Card c = card(0x100 + round % 3, 1 + round % 4);
        CHECK_EQ(int(vol.put(c)), int(rc::Err::Ok));
    }
    vol.reboot();
    const auto v = all(*vol.s);
    CHECK_EQ(v.size(), 3u);
    unsigned runs = 0;
    for (const auto& c : v) runs += c.runs;
    CHECK_EQ(runs, 200u);
}

// 40 cards (the target), then up to the capacity and beyond: the oldest makes room.
static void test_forty_cards_and_capacity() {
    Vol vol;
    for (unsigned i = 1; i <= 40; ++i) { rc::Card c = card(0x1000 + i); CHECK_EQ(int(vol.put(c)), int(rc::Err::Ok)); }
    vol.reboot();
    auto v = all(*vol.s);
    CHECK_EQ(v.size(), 40u);
    CHECK_EQ(v[0].id.fp, 0x1000u + 40);              // newest first
    CHECK_EQ(v[39].id.fp, 0x1001u);
    for (unsigned i = 41; i <= rc::kMaxCards + 3; ++i) { rc::Card c = card(0x1000 + i); CHECK_EQ(int(vol.put(c)), int(rc::Err::Ok)); }
    v = all(*vol.s);
    CHECK_EQ(v.size(), size_t(rc::kMaxCards));
    rc::Card g;
    CHECK_EQ(vol.s->find(0x1001, g), 0);             // the first three made room
    CHECK_EQ(vol.s->find(0x1003, g), 0);
    CHECK_EQ(vol.s->find(0x1004, g), 1);
    CHECK_EQ(vol.s->find(0x1000 + rc::kMaxCards + 3, g), 1);
    vol.reboot();
    CHECK_EQ(all(*vol.s).size(), size_t(rc::kMaxCards));
    CHECK_EQ(vol.s->find(0x1003, g), 0);             // the tombstones hold across a reboot
}

// A card record as an older firmware framed it: the stamp, then the record with a `payload` byte payload and format byte
// `format` (its CRC right after the payload), zero-padded to the record size, in the old card ring: the next reboot moves it
// into the store, which keeps it as it is until its next save rewrites it in the current format.
static void write_old_card(Vol& v, const rc::Card& c, unsigned payload, unsigned format, std::uint32_t stamp) {
    v.moved = false;
    std::array<std::uint8_t, rc::kMaxRecord> rec{};
    rc::encode_card(rec, c);
    std::array<std::uint8_t, rc::kRecBytes> b{};
    rc::detail::put32(&b[0], stamp);
    std::uint8_t* f = &b[4];
    f[0] = rec[0]; f[1] = rec[1]; f[2] = std::uint8_t(payload); f[3] = 0;
    std::memcpy(&f[4], &rec[4], payload);
    f[4 + 33] = std::uint8_t(format);
    rc::detail::put16(&f[4 + payload], ringlog::crc16(0xFFFF, {f, 4 + payload}));
    CHECK_EQ(v.ring->append(rc::kRecCard, b), 1);
}
// The format byte of the stored record of fp.
static unsigned stored_format(Vol& v, std::uint32_t fp) {
    unsigned fmt = 0;
    std::array<std::uint8_t, packstore::kWork> w;
    v.s->db().each(w, [&](std::uint16_t, std::span<const std::uint8_t> r) {
        if (rc::detail::get32(r.data() + 8) == fp) fmt = r[8 + 33];
        return true;
    });
    return fmt;
}

// A v5 card (the 178 byte payload of the firmware before the UFCS modes): it lists and loads (no modes, format raised to
// the current one), and the next run of that charger stores it in the current format.
static void test_v5_file_loads_and_resaves_as_v6() {
    Vol v;
    rc::Card c = card(0x5151, 2, 1, 20000);
    c.card_no = 7; c.runs = 3;
    rc::set_name(c, "Old five");
    write_old_card(v, c, 178, 5, 9);
    v.reboot();
    CHECK_EQ(all(*v.s).size(), 1u);
    rc::Card g;
    CHECK_EQ(v.s->find(0x5151, g), 1);
    CHECK_EQ(g.card_no, 7); CHECK_EQ(g.runs, 3); CHECK_STR(g.name, "Old five");
    CHECK_EQ(g.group[0].max_mv, 20000u);
    CHECK_EQ(g.format, unsigned(rc::kFormat));                    // migrated in memory
    CHECK_EQ(rc::ufcs_modes(g), 0u);
    CHECK_EQ(g.times, 1u);
    // A fresh run of the same charger carries modes and is stored as a current file.
    rc::Card n = card(0x5151, 2, 0, 20000);
    n.ufcs[0] = {50, 200, 3000};
    CHECK_EQ(int(v.s->put(n)), int(rc::Err::Ok));
    CHECK_EQ(n.card_no, 7); CHECK_EQ(n.runs, 4);
    CHECK_EQ(stored_format(v, 0x5151), unsigned(rc::kFormat));
    v.reboot();
    CHECK_EQ(v.s->find(0x5151, g), 1);
    CHECK_EQ(rc::ufcs_modes(g), 1u);
    CHECK_EQ(g.ufcs[0].hi_dv, 200u); CHECK_EQ(g.ufcs[0].ma, 3000u);
}

// Re-running a charger with exactly the results the stored card already holds stores no second copy: the stored card (its rows,
// its boot and uptime) stays, its run count and its repeat counter grow, and the newest repeat's time is recorded. put() hands
// back that merged card, so the delta against the previous card is empty.
static void test_identical_run_is_counted_not_stored() {
    Vol vol; Store& s = *vol.s;
    rc::Card a = card(0x1111, 2, 1);
    a.boots = 4; a.uptime_s = 100;
    rc::set_name(a, "Desk Anker");
    CHECK_EQ(int(s.put(a)), int(rc::Err::Ok));
    CHECK_EQ(a.runs, 1); CHECK_EQ(a.times, 1u);
    rc::Card b = card(0x1111, 2, 1);                // the same results, a later boot and uptime
    b.boots = 5; b.uptime_s = 700;
    CHECK_EQ(int(s.put(b)), int(rc::Err::Ok));
    CHECK_EQ(b.card_no, 1); CHECK_EQ(b.runs, 2); CHECK_EQ(b.times, 2u);
    CHECK_EQ(b.boots, 4u); CHECK_EQ(b.uptime_s, 100u);                  // the run that was stored keeps its own time ...
    CHECK_EQ(b.last_boots, 5u); CHECK_EQ(b.last_uptime_s, 700u);        // ... and the repeat is the newest
    CHECK_STR(b.name, "Desk Anker");
    rc::Card g;
    CHECK_EQ(s.find(0x1111, g), 1);
    CHECK_EQ(g == b, 1);
    CHECK_EQ(all(s).size(), 1u);
    rc::DeltaLine dl[4];
    CHECK_EQ(rc::delta(a, b, dl), 0u);                                  // no change since the previous run
    rc::Card c = card(0x1111, 2, 1);
    c.boots = 5; c.uptime_s = 900;
    CHECK_EQ(int(s.put(c)), int(rc::Err::Ok));
    CHECK_EQ(c.runs, 3); CHECK_EQ(c.times, 3u); CHECK_EQ(c.last_uptime_s, 900u);
    vol.reboot();                                                       // the counters are on flash
    CHECK_EQ(vol.s->find(0x1111, g), 1);
    CHECK_EQ(g.runs, 3); CHECK_EQ(g.times, 3u); CHECK_EQ(g.last_boots, 5u); CHECK_EQ(g.last_uptime_s, 900u);
    CHECK_EQ(g.boots, 4u); CHECK_EQ(g.uptime_s, 100u);
}

// A repeat is a save: the charger moves to the front of the newest-first order like any re-test.
static void test_repeat_moves_the_card_to_the_front() {
    Vol vol; Store& s = *vol.s;
    rc::Card a = card(0x1111), b = card(0x2222);
    s.put(a); s.put(b);
    rc::Card a2 = card(0x1111);
    s.put(a2);
    CHECK_EQ(a2.times, 2u);
    const auto v = all(s);
    CHECK_EQ(v.size(), 2u);
    CHECK_EQ(v[0].id.fp, 0x1111u);
    CHECK_EQ(v[1].id.fp, 0x2222u);
}

// A run that differs in any stored row is a new run: its card replaces the stored one and the repeat counter starts over.
static void test_different_run_is_stored_and_resets_the_counter() {
    Vol vol; Store& s = *vol.s;
    rc::Card a = card(0x1111, 2, 1);
    s.put(a);
    rc::Card r = card(0x1111, 2, 1); s.put(r);
    CHECK_EQ(r.times, 2u);
    rc::Card d = card(0x1111, 2, 1);
    d.group[6].reason = 12;                                             // one reason differs
    d.boots = 8; d.uptime_s = 40;
    CHECK_EQ(int(s.put(d)), int(rc::Err::Ok));
    CHECK_EQ(d.runs, 3); CHECK_EQ(d.times, 1u);
    CHECK_EQ(d.boots, 8u); CHECK_EQ(d.uptime_s, 40u);                   // the new run is the stored card
    rc::Card g;
    CHECK_EQ(s.find(0x1111, g), 1);
    CHECK_EQ(g.group[6].reason, 12);
    CHECK_EQ(g.times, 1u);
    rc::DeltaLine dl[4];
    rc::Card e = card(0x1111, 2, 1);
    e.group[6].verdict = rc::GV::Pass;                                  // a verdict flips: stored, and the delta says so
    CHECK_EQ(int(s.put(e)), int(rc::Err::Ok));
    CHECK_EQ(e.times, 1u); CHECK_EQ(e.runs, 4);
    CHECK_EQ(rc::delta(g, e, dl), 1u);
}

// Noise below the card's resolution (100 mV): one stored step of difference in a measured maximum is the same run, two steps are not.
static void test_noise_within_the_stored_resolution_is_a_repeat() {
    Vol vol; Store& s = *vol.s;
    rc::Card a = card(0x1111, 2, 0, 9000);
    s.put(a);
    rc::Card n1 = card(0x1111, 2, 0, 9100);                             // one step up
    s.put(n1);
    CHECK_EQ(n1.times, 2u); CHECK_EQ(n1.group[0].max_mv, 9000u);        // the stored card keeps its own reading
    rc::Card n2 = card(0x1111, 2, 0, 8900);                             // one step down from the STORED value, not from the last run
    s.put(n2);
    CHECK_EQ(n2.times, 3u);
    rc::Card far = card(0x1111, 2, 0, 9200);                            // two steps from the stored 9.0 V: a real change
    s.put(far);
    CHECK_EQ(far.times, 1u); CHECK_EQ(far.group[0].max_mv, 9200u);
    // The repeat chain cannot drift: 9.2 stored, then 9.3 (one step) and 9.4 (two steps from 9.2) is new again.
    rc::Card up = card(0x1111, 2, 0, 9300); s.put(up);
    CHECK_EQ(up.times, 2u);
    rc::Card up2 = card(0x1111, 2, 0, 9400); s.put(up2);
    CHECK_EQ(up2.times, 1u);
}

// What the first run learned and the repeat did not (name, identity) stays; what only the repeat learned is added.
static void test_repeat_keeps_the_name_and_learns_the_identity() {
    Vol vol; Store& s = *vol.s;
    rc::Card a = card(0x1111);
    s.put(a);
    CHECK_EQ(int(s.rename(1, "Mine")), int(rc::Err::Ok));
    rc::Card b = card(0x1111);
    b.id.vid = 0x2717; b.id.pid = 0x0102; b.id.pdp_w = 65;              // the repeat's probe answered
    s.put(b);
    CHECK_EQ(b.times, 2u); CHECK_STR(b.name, "Mine"); CHECK_EQ(b.name_auto, 0);
    CHECK_EQ(b.id.vid, 0x2717); CHECK_EQ(b.id.pid, 0x0102); CHECK_EQ(b.id.pdp_w, 65);
    rc::Card g;
    CHECK_EQ(s.find(0x1111, g), 1);
    CHECK_EQ(g == b, 1);
}

// The counters saturate instead of wrapping.
static void test_repeat_counters_saturate() {
    Vol vol;
    rc::Card a = card(0x1111);
    vol.put(a);
    for (int i = 0; i < 300; ++i) { rc::Card r = card(0x1111); CHECK_EQ(int(vol.put(r)), int(rc::Err::Ok)); }
    rc::Card g;
    CHECK_EQ(vol.s->find(0x1111, g), 1);
    CHECK_EQ(g.times, 255u);
    CHECK_EQ(g.runs, 301u);
}

// A v6 card file (204 bytes: its CRC where the repeat block now starts) loads unchanged, as a card run once, and an identical
// run on top of it is a repeat that rewrites the file as v7 (210 bytes).
static void test_v6_file_loads_unchanged_and_takes_a_repeat() {
    Vol v;
    rc::Card c = card(0x6161, 2, 1, 20000);
    c.card_no = 5; c.runs = 4; c.boots = 3; c.uptime_s = 1234;
    c.ufcs[0] = {50, 200, 3000};
    rc::set_name(c, "Old six");
    write_old_card(v, c, 190, 6, 11);
    v.reboot();
    rc::Card g;
    CHECK_EQ(v.s->find(0x6161, g), 1);
    CHECK_EQ(g.card_no, 5); CHECK_EQ(g.runs, 4); CHECK_STR(g.name, "Old six");
    CHECK_EQ(g.boots, 3u); CHECK_EQ(g.uptime_s, 1234u);
    CHECK_EQ(g.group[0].max_mv, 20000u); CHECK_EQ(int(g.group[6].verdict), int(rc::GV::Fail));
    CHECK_EQ(rc::ufcs_modes(g), 1u); CHECK_EQ(g.ufcs[0].ma, 3000u);
    CHECK_EQ(g.times, 1u); CHECK_EQ(g.last_boots, 0u); CHECK_EQ(g.last_uptime_s, 0u);   // the old CRC is not a repeat block
    CHECK_EQ(g.format, unsigned(rc::kFormat));
    // An identical run (same rows, same UFCS modes) on top of it is the second time.
    rc::Card n = card(0x6161, 2, 1, 20000);
    n.ufcs[0] = {50, 200, 3000}; n.boots = 6; n.uptime_s = 50;
    CHECK_EQ(int(v.s->put(n)), int(rc::Err::Ok));
    CHECK_EQ(n.times, 2u); CHECK_EQ(n.runs, 5); CHECK_EQ(n.last_boots, 6u); CHECK_EQ(n.boots, 3u);
    CHECK_EQ(stored_format(v, 0x6161), unsigned(rc::kFormat));
}

// Every card format a firmware ever framed loads from a ring record: v3 (144 byte payload) up to v11 (250).
static void test_every_older_file_size_loads() {
    struct Old { unsigned payload, format, file; };
    constexpr Old olds[] = {{144, 3, 158}, {162, 4, 176}, {178, 5, 192}, {190, 6, 204}, {196, 7, 210}, {198, 8, 212}, {214, 9, 228}, {250, 10, 264}, {250, 11, 264}};
    Vol v;
    std::uint32_t stamp = 1;
    for (const Old& o : olds) {
        rc::Card c = card(0xA000 + o.format, 2, 1, 15000);
        c.card_no = std::uint16_t(o.format); c.runs = 2;
        rc::set_name(c, "Old card");
        write_old_card(v, c, o.payload, o.format, stamp++);
    }
    v.reboot();
    const auto got = all(*v.s);
    CHECK_EQ(got.size(), std::size(olds));
    for (const Old& o : olds) {
        rc::Card g;
        const bool found = v.s->find(0xA000 + o.format, g);
        if (!found) std::printf("  format %u (%u B file) not listed\n", o.format, o.file);
        CHECK_EQ(found, 1);
        CHECK_EQ(g.card_no, o.format); CHECK_EQ(g.runs, 2); CHECK_STR(g.name, "Old card");
        CHECK_EQ(g.group[0].max_mv, 15000u);
    }
    CHECK_EQ(got.front().id.fp, 0xA000u + 11);   // stamp order: the newest file first
    CHECK_EQ(got.back().id.fp, 0xA000u + 3);
}

// Power cut at every program/erase of a save (new card, re-test, rename, delete): after a reboot the store
// lists a consistent set, the old state or the new one, and keeps accepting saves.
static void test_power_cut_everywhere() {
    for (int fill : {0, 1, 5, 20, 64}) {
        for (int op = 0; op < 4; ++op) {
            int total = 1;
            for (int cut = 0; cut < total + 1; ++cut) {
                Vol vol;
                for (int i = 0; i < fill; ++i) { rc::Card c = card(0x10 + i, 1 + i % 3); vol.put(c); }
                const auto before = all(*vol.s);
                vol.disk.cut_after(cut);
                rc::Card n = card(op == 0 ? 0x9000 : 0x10, 5);
                if (op <= 1) vol.s->put(n);
                else if (op == 2) vol.s->rename(1, "Renamed");
                else vol.s->remove(1);
                const bool lost = vol.disk.dead();
                if (!lost) total = cut;           // the sweep passed the end of the operation
                vol.disk.revive();
                vol.reboot();
                const auto after = all(*vol.s);
                CHECK_EQ(int(after.size()) >= int(before.size()) - (op == 3 ? 1 : 0), 1);
                CHECK_EQ(after.size() <= before.size() + 1, 1);
                for (const auto& c : after) {      // every listed card decodes, with its own number
                    rc::Card g;
                    CHECK_EQ(vol.s->get(c.card_no, g), 1);
                    CHECK_EQ(g.id.fp == c.id.fp, 1);
                }
                rc::Card m = card(0x7777);
                CHECK_EQ(int(vol.s->put(m)), int(rc::Err::Ok));
                if (!lost) break;
            }
        }
    }
}

// Card records in the store, counted from the raw records.
static unsigned live_records(Vol& v) {
    std::array<std::uint8_t, packstore::kWork> w;
    return v.s->db().each(w, [](std::uint16_t, std::span<const std::uint8_t>) { return true; });
}

// More live cards than kMaxCards in the old ring (a power cut between a save of a new charger and the tombstone of the
// oldest, or records written raw). The move takes the newest 64 by stamp whatever the record order: here the stamps fall
// with the order, so an index that kept the first 64 records would keep the oldest cards. Reading never writes anything.
static constexpr unsigned kOver = rc::kMaxCards + 5;
static void write_over_cap(Vol& v) {
    for (unsigned i = 0; i < kOver; ++i) {
        rc::Card c = card(0x10000000u + i, 1 + i % 3);
        c.card_no = std::uint16_t(i + 1); c.runs = 1;
        write_old_card(v, c, 250, 10, 1000 - i);       // the first record is the newest card
    }
}
static void test_over_cap_lists_the_newest_by_stamp() {
    Vol v;
    write_over_cap(v);
    v.reboot();
    const int ops0 = v.disk.ops_done();
    const auto got = all(*v.s);
    CHECK_EQ(got.size(), std::size_t(rc::kMaxCards));
    if (!got.empty()) {
        CHECK_EQ(got.front().id.fp, 0x10000000u);                          // the newest card is listed first
        CHECK_EQ(got.back().id.fp, 0x10000000u + rc::kMaxCards - 1);       // the 5 oldest are not listed
    }
    rc::Card g;
    CHECK_EQ(v.s->find(0x10000000u, g), 1);
    CHECK_EQ(v.s->find(0x10000000u + kOver - 1, g), 0);
    CHECK_EQ(v.disk.ops_done(), ops0);                                     // listing writes nothing
    CHECK_EQ(live_records(v), rc::kMaxCards);                              // the move left the 5 oldest behind
    CHECK_EQ(v.last_move.cards, rc::kMaxCards);
}

// Saves on top of a full store: every new charger removes the card with the lowest stamp, the store stays at kMaxCards.
static void test_save_over_cap_ends_at_the_cap() {
    Vol v;
    write_over_cap(v);
    v.reboot();
    rc::Card n = card(0x7E57, 2);
    CHECK_EQ(int(v.put(n)), int(rc::Err::Ok));
    for (int k = 0; k < 120; ++k) { rc::Card r = card(0x10000000u + k % 8, 1 + k % 5); CHECK_EQ(int(v.put(r)), int(rc::Err::Ok)); }
    v.idle();
    CHECK_EQ(live_records(v), rc::kMaxCards);
    v.reboot();
    const auto got = all(*v.s);
    CHECK_EQ(got.size(), std::size_t(rc::kMaxCards));
    rc::Card g;
    CHECK_EQ(v.s->find(0x7E57u, g), 1);
    CHECK_EQ(v.s->find(0x10000000u, g), 1);                             // the newest old card stays
    CHECK_EQ(v.s->find(0x10000000u + rc::kMaxCards - 1, g), 0);         // the lowest listed stamp made room
    // every listed number is unique and leads back to its own card
    for (const auto& c : got) {
        unsigned same = 0;
        for (const auto& d : got) same += d.card_no == c.card_no;
        CHECK_EQ(same, 1u);
    }
}

// Two files with the same card number (ids were handed out again while older files were invisible). The newer card
// keeps the number; the older one shows the next free number (one above the highest in use), from the index alone:
// nothing is written until that card's own next save, which stores the new number.
static void test_duplicate_numbers_newer_keeps_it() {
    Vol v;
    rc::Card a = card(0xA1, 1); a.card_no = 5; a.runs = 1; rc::set_name(a, "Older five");
    rc::Card b = card(0xB2, 2); b.card_no = 5; b.runs = 1; rc::set_name(b, "Newer five");
    rc::Card c = card(0xC3, 3); c.card_no = 7; c.runs = 1;
    write_old_card(v, a, 250, 10, 10);
    write_old_card(v, b, 250, 10, 20);
    write_old_card(v, c, 250, 10, 15);
    v.reboot();
    const int ops0 = v.disk.ops_done();
    rc::Card g;
    CHECK_EQ(v.s->get(5, g), 1);
    CHECK_EQ(g.id.fp, 0xB2u);
    CHECK_EQ(v.s->get(8, g), 1);
    CHECK_EQ(g.id.fp, 0xA1u);
    CHECK_EQ(g.card_no, 8);                                 // the loaded card carries the number it is shown with
    CHECK_STR(g.name, "Older five");
    const auto got = all(*v.s);
    CHECK_EQ(got.size(), 3u);
    for (const auto& x : got) if (x.id.fp == 0xA1) CHECK_EQ(x.card_no, 8);
    std::array<std::uint16_t, 4> nums{};
    CHECK_EQ(v.s->numbers(nums), 3u);
    CHECK_EQ(nums[0], 5); CHECK_EQ(nums[1], 7); CHECK_EQ(nums[2], 8);
    CHECK_EQ(v.disk.ops_done(), ops0);                            // no write at indexing
    v.reboot();                                              // stable across reboots before any save
    CHECK_EQ(v.s->get(8, g), 1);
    CHECK_EQ(g.id.fp, 0xA1u);
    // A re-test of the older card stores its new number; it is now the newest, and keeps 8.
    rc::Card r = card(0xA1, 4);
    CHECK_EQ(int(v.s->put(r)), int(rc::Err::Ok));
    CHECK_EQ(r.card_no, 8);
    v.reboot();
    CHECK_EQ(v.s->get(8, g), 1);
    CHECK_EQ(g.id.fp, 0xA1u);
    CHECK_EQ(g.runs, 2);
    CHECK_EQ(v.s->get(5, g), 1);
    CHECK_EQ(g.id.fp, 0xB2u);
}

// The case that made the duplicates on hardware: a v8 card file an older build could not read kept its number 5 while
// the number went to a new v11 card. The invisible card's stamp can sit above the v11 card's (stamps were handed out
// from the cards the build could see), so the stamp alone would move the number the user has seen away from the v11
// card. A current-format file keeps its number over an older-format one; the stamp decides only between equals.
static void test_duplicate_number_stays_with_the_current_format() {
    Vol v;
    rc::Card old8 = card(0xA1, 1); old8.card_no = 5; old8.runs = 1; rc::set_name(old8, "Invisible v8");
    rc::Card cur = card(0xB2, 2); cur.card_no = 5; cur.runs = 1; rc::set_name(cur, "Current v11");
    rc::Card c = card(0xC3, 3); c.card_no = 7; c.runs = 1;
    write_old_card(v, old8, 198, 8, 30);                    // the higher stamp
    write_old_card(v, cur, 250, rc::kFormat, 20);
    write_old_card(v, c, 250, rc::kFormat, 15);
    v.reboot();
    const int ops0 = v.disk.ops_done();
    rc::Card g;
    CHECK_EQ(v.s->get(5, g), 1);
    CHECK_EQ(g.id.fp, 0xB2u);
    CHECK_EQ(v.s->get(8, g), 1);
    CHECK_EQ(g.id.fp, 0xA1u);
    CHECK_STR(g.name, "Invisible v8");
    std::array<std::uint16_t, 4> nums{};
    CHECK_EQ(v.s->numbers(nums), 3u);
    CHECK_EQ(nums[0], 8); CHECK_EQ(nums[1], 5); CHECK_EQ(nums[2], 7);   // the list order stays by stamp
    CHECK_EQ(v.disk.ops_done(), ops0);
}

// A long random mix of new chargers, re-tests, renames and deletes over a pool larger than the cap, with maintenance
// sometimes skipped (the ring runs full and the store must pick a sector other than the oldest to give back) and reboots
// between: the store lists exactly the cards of a plain model, newest first. A tombstone carried forward out of a middle
// sector keeps a deleted card deleted.
static void test_random_ops_match_a_model() {
    struct M { std::uint32_t fp, stamp; };
    std::vector<M> model;
    std::uint32_t top = 0, rng = 12345;
    const auto rnd = [&](std::uint32_t n) { rng = rng * 1103515245u + 12345u; return (rng >> 8) % n; };
    const auto at = [&](std::uint32_t fp) { for (std::size_t i = 0; i < model.size(); ++i) if (model[i].fp == fp) return int(i); return -1; };
    Vol v;
    for (int step = 0; step < 3000; ++step) {
        const std::uint32_t fp = 0x9000 + rnd(90);
        const unsigned op = rnd(10);
        if (rnd(4) != 0) v.idle();
        if (op < 7) {
            rc::Card c = card(fp, 1 + int(rnd(6)), int(rnd(2)), 5000 + rnd(9) * 1000);
            if (v.s->put(c) != rc::Err::Ok) continue;          // ring full until the next maintenance
            if (const int i = at(fp); i >= 0) model[std::size_t(i)].stamp = ++top;
            else {
                if (model.size() == rc::kMaxCards) {
                    std::size_t lo = 0;
                    for (std::size_t i = 1; i < model.size(); ++i) if (model[i].stamp < model[lo].stamp) lo = i;
                    model.erase(model.begin() + long(lo));
                }
                model.push_back({fp, ++top});
            }
        } else if (op < 9) {
            rc::Card g;
            if (!v.s->find(fp, g)) continue;
            const rc::Err e = op == 7 ? v.s->remove(g.card_no) : v.s->rename(g.card_no, "Bench");
            if (e != rc::Err::Ok) continue;
            if (op == 7) model.erase(model.begin() + at(fp));
        } else {
            v.reboot();
        }
        if (step % 50 == 0 || op == 9) {
            std::vector<M> want = model;
            std::sort(want.begin(), want.end(), [](const M& a, const M& b) { return a.stamp > b.stamp; });
            const auto got = all(*v.s);
            CHECK_EQ(got.size(), want.size());
            for (std::size_t i = 0; i < got.size() && i < want.size(); ++i) CHECK_EQ(got[i].id.fp, want[i].fp);
        }
    }
    v.idle();
    v.reboot();
    CHECK_EQ(v.s->count(), model.size());
    rc::Card g;
    for (const M& m : model) CHECK_EQ(v.s->find(m.fp, g), 1);
}

// ---- Deep blocks beside the card ----

// A structurally valid Deep block (blob_valid) of `bits` bits, every byte `seed`-derived so two blocks differ.
static std::vector<std::uint8_t> blk(unsigned seed, unsigned bits = 200) {
    std::vector<std::uint8_t> b(2 + (bits + 7) / 8);
    b[0] = std::uint8_t(bits & 0xFF); b[1] = std::uint8_t(bits >> 8);
    for (std::size_t i = 2; i < b.size(); ++i) b[i] = std::uint8_t(seed * 31 + i);
    return b;
}
static bool same(std::span<const std::uint8_t> a, const std::vector<std::uint8_t>& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}
static rc::Err put_deep(Vol& v, rc::Card& c, const std::vector<std::uint8_t>& b) {
    v.idle();
    rc::Card prev;
    bool had = false;
    return v.s->put(c, prev, had, b);
}

static void test_deep_block_round_trip() {
    Vol v;
    rc::Card c = card(0x7001, 3);
    const auto b = blk(1);
    CHECK_EQ(int(put_deep(v, c, b)), int(rc::Err::Ok));
    CHECK_EQ(same(v.s->ext(c.card_no), b), 1);
    rc::Card g;
    CHECK_EQ(v.s->find(0x7001, g), 1);                    // the card reads as it always did
    CHECK_EQ(g == c, 1);
    CHECK_EQ(all(*v.s).size(), 1u);
    v.reboot();                                           // the block is on flash, the index finds it again
    CHECK_EQ(same(v.s->ext(c.card_no), b), 1);
    CHECK_EQ(v.s->ext(99).size(), 0u);                    // no such card
    rc::Card plain = card(0x7002);
    CHECK_EQ(int(v.put(plain)), int(rc::Err::Ok));        // a card without a block has none
    CHECK_EQ(v.s->ext(plain.card_no).size(), 0u);
    // a block that is not whole is never stored
    rc::Card c3 = card(0x7003);
    auto bad = blk(3);
    bad.pop_back();
    CHECK_EQ(int(put_deep(v, c3, bad)), int(rc::Err::Ok));
    CHECK_EQ(v.s->ext(c3.card_no).size(), 0u);
    CHECK_EQ(all(*v.s).size(), 3u);
}

static void test_deep_block_follows_rename_and_repeat() {
    Vol v;
    rc::Card c = card(0x7001, 3);
    const auto b = blk(1);
    put_deep(v, c, b);
    CHECK_EQ(int(v.s->rename(c.card_no, "Desk")), int(rc::Err::Ok));
    CHECK_EQ(same(v.s->ext(c.card_no), b), 1);            // a rename carries the block
    // the same results again without a block: counted as a repeat, the block stays
    rc::Card r1 = card(0x7001, 3);
    CHECK_EQ(int(v.put(r1)), int(rc::Err::Ok));
    CHECK_EQ(r1.times, 2);
    CHECK_EQ(same(v.s->ext(r1.card_no), b), 1);
    // a repeat that brings a block replaces it
    const auto b2 = blk(2, 333);
    rc::Card r2 = card(0x7001, 3);
    CHECK_EQ(int(put_deep(v, r2, b2)), int(rc::Err::Ok));
    CHECK_EQ(r2.times, 3);
    CHECK_EQ(same(v.s->ext(r2.card_no), b2), 1);
    // a different run without a block drops it
    rc::Card r3 = card(0x7001, 5, 1);
    CHECK_EQ(int(v.put(r3)), int(rc::Err::Ok));
    CHECK_EQ(r3.times, 1);
    CHECK_EQ(v.s->ext(r3.card_no).size(), 0u);
    v.reboot();
    CHECK_EQ(v.s->ext(r3.card_no).size(), 0u);
    CHECK_EQ(all(*v.s).size(), 1u);
}

// A repeat needs the same Xiaomi section too: the chain outcome and the modes live in the block, not in the card's rows, so a run
// whose chain got no answer and one where it finished with nothing raised are two runs, never "tested 2 times".
static std::vector<std::uint8_t> mi_blk(std::uint8_t code, unsigned modes) {
    namespace mu = k2::mi_unlock;
    namespace ct = k2::charger_test;
    std::vector<ct::Step> steps;
    ct::Step ch; ch.group = ct::Group::Pd; ch.algorithm = ct::Algorithm::Pd3Fixed; ch.hunt = true; ch.detail = code;
    ch.verdict = mu::chain_done(code) ? ct::Verdict::Pass : ct::Verdict::Skip;
    steps.push_back(ch);
    for (unsigned k = 0; k < modes; ++k) {
        ct::Step m; m.group = ct::Group::Pd; m.algorithm = ct::Algorithm::Pps; m.hunt = true; m.pos = std::uint8_t(6 + k);
        m.pdo = 0xC0DC3264u; m.mv = 11000; m.ma = 5000; m.verdict = ct::Verdict::Pass;
        steps.push_back(m);
    }
    rc::Card c;   // a Medium card: the block holds the Xiaomi section alone
    std::vector<std::uint8_t> b(rc::deep::kMaxBlob);
    b.resize(rc::deep::build(c, steps, ct::Evidence{}, {}, b));
    return b;
}
static void test_xiaomi_section_joins_the_repeat_check() {
    namespace mu = k2::mi_unlock;
    Vol v;
    rc::Card a = card(0x7101, 3);
    const auto none_new = mi_blk(mu::kCodeVerified, 0);
    CHECK_COND(!none_new.empty());
    CHECK_EQ(int(put_deep(v, a, none_new)), int(rc::Err::Ok));
    rc::Card b = card(0x7101, 3);                        // the same rows, the same section: a repeat
    CHECK_EQ(int(put_deep(v, b, mi_blk(mu::kCodeVerified, 0))), int(rc::Err::Ok));
    CHECK_EQ(b.times, 2);
    rc::Card c = card(0x7101, 3);                        // the same rows, the chain got no answer this time: a new run
    const auto silent = mi_blk(mu::kCodeNoAnswer, 0);
    CHECK_EQ(int(put_deep(v, c, silent)), int(rc::Err::Ok));
    CHECK_EQ(c.times, 1);
    CHECK_EQ(same(v.s->ext(c.card_no), silent), 1);
    rc::Card d = card(0x7101, 3);                        // a mode unlocked: a new run again
    CHECK_EQ(int(put_deep(v, d, mi_blk(mu::kCodeVerified, 1))), int(rc::Err::Ok));
    CHECK_EQ(d.times, 1);
    rc::Card e = card(0x7101, 3);                        // a block without a section against one with it: a new run
    CHECK_EQ(int(put_deep(v, e, blk(4))), int(rc::Err::Ok));
    CHECK_EQ(e.times, 1);
}

// 64 Deep cards one after the other (maintenance between them, as the main loop runs it): every card stays listed, no save
// is refused, the newest kMaxDeep keep their block and older ones lose it when maintenance carries them forward.
static void test_deep_blocks_are_capped_by_maintenance() {
    Vol v;
    for (unsigned i = 1; i <= rc::kMaxCards; ++i) {
        rc::Card c = card(0x8000 + i, 1 + i % 4);
        CHECK_EQ(int(put_deep(v, c, blk(i, rc::deep::kMaxBits))), int(rc::Err::Ok));    }
    v.idle();
    v.reboot();
    CHECK_EQ(all(*v.s).size(), size_t(rc::kMaxCards));
    std::array<uint16_t, rc::kMaxCards> nums{};
    const size_t n = v.s->numbers(nums);                    // newest first
    CHECK_EQ(n, size_t(rc::kMaxCards));
    unsigned with = 0;
    for (size_t i = 0; i < n; ++i) {
        const bool has = v.s->ext(nums[i]).size() > 0;
        with += has;
        if (i < rc::kMaxDeep) CHECK_EQ(has, 1);             // the newest keep it, whole and byte for byte
        if (i < rc::kMaxDeep) CHECK_EQ(same(v.s->ext(nums[i]), blk(rc::kMaxCards - unsigned(i), rc::deep::kMaxBits)), 1);
    }
    CHECK_EQ(with, rc::kMaxDeep);                           // every save trims: only the newest 12 keep a block
    // more rounds of saves: the store keeps going
    for (unsigned k = 0; k < 150; ++k) {
        rc::Card c = card(0x8000 + 1 + (k * 7) % 80, 1 + k % 5, k % 2);
        CHECK_EQ(int(put_deep(v, c, blk(100 + k, rc::deep::kMaxBits))), int(rc::Err::Ok));
    }
    v.idle();
    v.reboot();
    CHECK_EQ(all(*v.s).size() <= size_t(rc::kMaxCards), 1);
    CHECK_EQ(all(*v.s).size() >= 60u, 1);
}

// ---- The run file and the merge ----

// A staged card reads like a stored one (list, number, run count) before its merge; the merge moves it into the database
// and drops the run file; a reboot in between keeps it staged.
static void test_stage_then_merge() {
    Vol v;
    rc::Card a = card(0x1111, 2);
    CHECK_EQ(int(v.put(a)), int(rc::Err::Ok));
    rc::Card r = card(0x1111, 3), prev;
    bool had = false;
    CHECK_EQ(int(v.s->stage(r, prev, had)), int(rc::Err::Ok));
    CHECK_EQ(had, 1);
    CHECK_EQ(r.card_no, a.card_no); CHECK_EQ(r.runs, 2);
    CHECK_EQ(v.s->staged(), 1);
    CHECK_EQ(v.f->exists(rc::kRunPath), 1);
    CHECK_EQ(live_records(v), 1u);                       // the database still holds the first run only
    v.reboot();
    CHECK_EQ(v.s->staged(), 1);
    rc::Card g;
    CHECK_EQ(v.s->find(0x1111, g), 1);
    CHECK_EQ(g.runs, 2);
    CHECK_EQ(all(*v.s).size(), 1u);
    rc::Card n = card(0x2222), p2;                       // a new charger staged: one more card, number 2
    CHECK_EQ(int(v.s->merge()), int(rc::Err::Ok));
    CHECK_EQ(int(v.s->stage(n, p2, had)), int(rc::Err::Ok));
    CHECK_EQ(had, 0); CHECK_EQ(n.card_no, 2);
    CHECK_EQ(all(*v.s).size(), 2u);
    CHECK_EQ(int(v.s->merge()), int(rc::Err::Ok));
    CHECK_EQ(v.s->staged(), 0);
    CHECK_EQ(v.f->exists(rc::kRunPath), 0);
    v.reboot();
    CHECK_EQ(all(*v.s).size(), 2u);
    CHECK_EQ(v.s->find(0x1111, g), 1); CHECK_EQ(g.runs, 2);
    CHECK_EQ(int(v.s->merge()), int(rc::Err::Ok));       // nothing staged: nothing to do
}

// A power cut at every program and erase of a merge: after a reboot the card is either still staged or in the database,
// never lost and never listed twice; the next merge finishes.
static void test_merge_power_cut_everywhere() {
    for (int cut = 0;; ++cut) {
        Vol v;
        for (unsigned i = 0; i < 20; ++i) { rc::Card c = card(0x100 + i); v.put(c); }
        rc::Card r = card(0x105, 4), prev;
        bool had = false;
        v.s->stage(r, prev, had);
        v.disk.cut_after(cut);
        v.s->merge();
        const bool lost = v.disk.dead();
        v.disk.revive();
        v.reboot();
        CHECK_EQ(all(*v.s).size(), 20u);
        rc::Card g;
        CHECK_EQ(v.s->find(0x105, g), 1);
        CHECK_EQ(g.runs, 2);
        CHECK_EQ(int(v.s->merge()), int(rc::Err::Ok));
        CHECK_EQ(v.s->staged(), 0);
        v.reboot();
        CHECK_EQ(v.s->find(0x105, g), 1);
        CHECK_EQ(g.runs, 2);
        CHECK_EQ(all(*v.s).size(), 20u);
        if (!lost) break;
    }
}

// Two runs end without a quiet link between them: the second stage merges the first card before it takes the run file.
static void test_second_stage_merges_the_first() {
    Vol v;
    rc::Card a = card(0xA1, 2), b = card(0xB2, 3), prev;
    bool had = false;
    CHECK_EQ(int(v.s->stage(a, prev, had)), int(rc::Err::Ok));
    CHECK_EQ(int(v.s->stage(b, prev, had)), int(rc::Err::Ok));
    CHECK_EQ(b.card_no, 2);
    CHECK_EQ(live_records(v), 1u);
    v.reboot();
    CHECK_EQ(all(*v.s).size(), 2u);
    CHECK_EQ(int(v.s->merge()), int(rc::Err::Ok));
    v.reboot();
    rc::Card g;
    CHECK_EQ(v.s->get(1, g) && g.id.fp == 0xA1, 1);
    CHECK_EQ(v.s->get(2, g) && g.id.fp == 0xB2, 1);
}

// A plain card re-tested as a Deep one in a full file: the record moves to another file (two writes). A power cut at every
// program and erase leaves the old card or the new one, listed once, and the boot's settle() drops a second copy.
static void test_grow_out_of_its_file_power_cut() {
    const auto setup = [](Vol& v) { for (unsigned i = 0; i < 4; ++i) { rc::Card c = card(0x500 + i, 2); v.put(c); } };   // one full file
    for (int cut = 0;; ++cut) {
        Vol v;
        setup(v);
        v.disk.cut_after(cut);
        rc::Card r = card(0x501, 5), prev;
        bool had = false;
        v.s->put(r, prev, had, blk(9, rc::deep::kMaxBits));
        const bool lost = v.disk.dead();
        v.disk.revive();
        v.reboot();
        CHECK_EQ(all(*v.s).size(), 4u);
        CHECK_EQ(live_records(v), 4u);
        rc::Card g;
        CHECK_EQ(v.s->find(0x501, g), 1);
        CHECK_EQ(g.group[4].verdict == rc::GV::Pass ? same(v.s->ext(g.card_no), blk(9, rc::deep::kMaxBits)) : v.s->ext(g.card_no).empty(), 1);
        if (!lost) break;
    }
}

// ---- The move from the old card ring ----

// Tombstones and re-saves in the ring: the move takes the latest record of every live charger, renamed cards included.
static void test_move_replays_the_ring() {
    Vol v;
    rc::Card a = card(0xA1); a.card_no = 1; a.runs = 1;
    rc::Card b = card(0xB2); b.card_no = 2; b.runs = 1;
    write_old_card(v, a, 250, rc::kFormat, 1);
    write_old_card(v, b, 250, rc::kFormat, 2);
    a.runs = 2; rc::set_name(a, "Bench");
    write_old_card(v, a, 250, rc::kFormat, 3);
    std::array<std::uint8_t, 4> gone{};
    rc::detail::put32(gone.data(), 0xB2);
    CHECK_EQ(v.ring->append(rc::kRecGone, gone), 1);
    v.reboot();
    CHECK_EQ(v.last_move.cards, 1u);
    CHECK_EQ(all(*v.s).size(), 1u);
    rc::Card g;
    CHECK_EQ(v.s->get(1, g), 1);
    CHECK_EQ(g.runs, 2); CHECK_STR(g.name, "Bench");
    rc::Card n = card(0xC3);                             // new cards number on from the moved ones
    CHECK_EQ(int(v.put(n)), int(rc::Err::Ok));
    CHECK_EQ(n.card_no, 2);
}

// Deep blocks through the move: the newest kMaxDeep cards keep theirs byte for byte, older ones arrive without it.
static void test_move_caps_deep_blocks() {
    Vol v;
    v.moved = false;
    for (unsigned i = 1; i <= 20; ++i) {
        rc::Card c = card(0x8000 + i, 2);
        c.card_no = std::uint16_t(i); c.runs = 1;
        std::vector<std::uint8_t> rec(rc::kRecBytes);
        rc::detail::put32(rec.data(), i);
        rc::encode_card(std::span(rec).subspan(4), c);
        const auto b = blk(i, 300);
        rec.insert(rec.end(), b.begin(), b.end());
        CHECK_EQ(v.ring->append(rc::kRecCard, std::span<const std::uint8_t>(rec).first(rec.size() & ~std::size_t(1)),
                                std::span<const std::uint8_t>(rec).subspan(rec.size() & ~std::size_t(1))), 1);
    }
    v.reboot();
    CHECK_EQ(v.last_move.cards, 20u);
    unsigned with = 0;
    for (unsigned i = 1; i <= 20; ++i) {
        const auto e = v.s->ext(std::uint16_t(i));
        with += !e.empty();
        if (i > 20 - rc::kMaxDeep) CHECK_EQ(same(e, blk(i, 300)), 1);
    }
    CHECK_EQ(with, rc::kMaxDeep);
}

// A power cut at every program and erase of the move: run again at the next boot, it ends with every card moved once.
static void test_move_power_cut_everywhere() {
    for (int cut = 0;; ++cut) {
        Vol v;
        for (unsigned i = 1; i <= 30; ++i) {
            rc::Card c = card(0x3000 + i, 1 + i % 3);
            c.card_no = std::uint16_t(i); c.runs = 1;
            write_old_card(v, c, 250, rc::kFormat, i);
        }
        v.disk.cut_after(cut);
        v.reboot();
        const bool lost = v.disk.dead();
        v.disk.revive();
        CHECK_EQ(v.moved, lost ? v.moved : true);
        v.reboot();                                      // a cut move runs again
        CHECK_EQ(v.moved, 1);
        CHECK_EQ(all(*v.s).size(), 30u);
        CHECK_EQ(live_records(v), 30u);
        rc::Card g;
        for (unsigned i = 1; i <= 30; ++i) CHECK_EQ(v.s->get(std::uint16_t(i), g) && g.id.fp == 0x3000 + i, 1);
        if (!lost) break;
    }
}

// What the worst card writes hold the main loop for (cost model of tests/ramdisk.hpp), printed for the budget: a new Deep
// card at the cap (its save, the eviction of the oldest card, the trim of the 13th block: three rewrites in one call) and
// the boot's ring move of 27 and of 64 cards (one save each).
static void test_costs() {
    Vol v;
    for (unsigned i = 1; i <= rc::kMaxCards; ++i) {
        rc::Card c = card(0x8000 + i, 1 + i % 4);
        if (i > rc::kMaxCards - rc::kMaxDeep) put_deep(v, c, blk(i, rc::deep::kMaxBits));
        else v.put(c);
    }
    double worst = 0;
    for (unsigned k = 0; k < 8; ++k) {
        rc::Card c = card(0x9000 + k, 3);
        v.disk.reset_counters();
        CHECK_EQ(int(put_deep(v, c, blk(50 + k, rc::deep::kMaxBits))), int(rc::Err::Ok));
        worst = std::max(worst, v.disk.cost_ms());
    }
    std::printf("  cost: new Deep card at the cap (save + evict + trim): worst %.0f ms\n", worst);
    for (const unsigned n : {27u, 64u}) {
        Vol m;
        for (unsigned i = 1; i <= n; ++i) {
            rc::Card c = card(0x3000 + i, 1 + i % 3);
            c.card_no = std::uint16_t(i); c.runs = 1;
            write_old_card(m, c, 250, rc::kFormat, i);
        }
        m.disk.reset_counters();
        m.reboot();
        CHECK_EQ(m.last_move.cards, n);
        std::printf("  cost: ring move of %u cards at boot: %.0f ms, %u erases\n", n, m.disk.cost_ms(), unsigned(m.disk.erases));
    }
}

static void test_steps_lifecycle() {
    Vol v;
    Store& s = *v.s;
    const auto fx = stepsfx::example_100w();
    rc::Card c = card(0x7777), prev;
    bool had = false;
    // Stage + read while staged
    CHECK_EQ(int(s.stage(c, prev, had, {}, fx)), int(rc::Err::Ok));
    std::array<rc::ct::Step, rc::ct::kMaxSteps> out{};
    CHECK_EQ(s.steps(c.card_no, out), fx.size());
    for (size_t i = 0; i < fx.size(); ++i) CHECK_EQ(rc::steps::same(fx[i], out[i]), true);
    // Merge + reboot persistence
    CHECK_EQ(int(s.merge()), int(rc::Err::Ok));
    v.reboot();
    CHECK_EQ(v.s->steps(c.card_no, out), fx.size());
    // Rename keeps steps
    CHECK_EQ(int(v.s->rename(c.card_no, "My Brick")), int(rc::Err::Ok));
    CHECK_EQ(v.s->steps(c.card_no, out), fx.size());
    // Repeat without new steps keeps steps
    rc::Card c_rep = card(0x7777);
    CHECK_EQ(int(v.s->put(c_rep, prev, had)), int(rc::Err::Ok));
    CHECK_EQ(v.s->steps(c.card_no, out), fx.size());
    // Delete removes both card and steps record (even after reboot)
    CHECK_EQ(int(v.s->remove(c.card_no)), int(rc::Err::Ok));
    v.reboot();
    std::array<uint8_t, rc::kMaxStepsStore> sbuf{};
    CHECK_EQ(v.s->steps(c.card_no, out), 0u);
    std::size_t dummy = 0;
    CHECK_EQ(int(v.s->db().get(uint16_t(c.card_no | rc::kStepKeyBit), sbuf, dummy, work())), int(packstore::Err::NotFound));
}

static void test_steps_capped_at_max() {
    Vol v;
    Store& s = *v.s;
    const auto pd = stepsfx::pd_only_65w();
    std::array<rc::ct::Step, rc::ct::kMaxSteps> out{};
    for (unsigned i = 1; i <= rc::kMaxStepCards + 3; ++i) {
        rc::Card c = card(0x5000 + i), prev;
        bool had = false;
        CHECK_EQ(int(s.put(c, prev, had, {}, pd)), int(rc::Err::Ok));
    }
    v.reboot();
    // Oldest 3 cards dropped their steps, newest kMaxStepCards keep them; all cards still exist.
    for (unsigned i = 1; i <= 3; ++i) {
        rc::Card g;
        CHECK_EQ(v.s->get(uint16_t(i), g), true);
        CHECK_EQ(v.s->steps(uint16_t(i), out), 0u);
    }
    for (unsigned i = 4; i <= rc::kMaxStepCards + 3; ++i) {
        CHECK_EQ(v.s->steps(uint16_t(i), out), pd.size());
    }
}

int main() {
    test_steps_lifecycle();
    test_steps_capped_at_max();
    test_set_id_fills_only_a_missing_identity();
    test_costs();
    test_stage_then_merge();
    test_merge_power_cut_everywhere();
    test_second_stage_merges_the_first();
    test_grow_out_of_its_file_power_cut();
    test_move_replays_the_ring();
    test_move_caps_deep_blocks();
    test_move_power_cut_everywhere();
    test_empty_and_first_put();
    test_retest_replaces_and_keeps_name();
    test_rename_keeps_order();
    test_remove();
    test_numbers_are_newest_first();
    test_retests_keep_run_counts();
    test_forty_cards_and_capacity();
    test_v5_file_loads_and_resaves_as_v6();
    test_identical_run_is_counted_not_stored();
    test_repeat_moves_the_card_to_the_front();
    test_different_run_is_stored_and_resets_the_counter();
    test_noise_within_the_stored_resolution_is_a_repeat();
    test_repeat_keeps_the_name_and_learns_the_identity();
    test_repeat_counters_saturate();
    test_v6_file_loads_unchanged_and_takes_a_repeat();
    test_power_cut_everywhere();
    test_every_older_file_size_loads();
    test_over_cap_lists_the_newest_by_stamp();
    test_save_over_cap_ends_at_the_cap();
    test_duplicate_numbers_newer_keeps_it();
    test_duplicate_number_stays_with_the_current_format();
    test_random_ops_match_a_model();
    test_deep_block_round_trip();
    test_deep_block_follows_rename_and_repeat();
    test_deep_blocks_are_capped_by_maintenance();
    test_xiaomi_section_joins_the_repeat_check();
    return test_report("test_report_card_store");
}
