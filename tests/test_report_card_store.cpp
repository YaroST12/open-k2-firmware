// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Report card store (k2/chargertest/report_card_store.hpp) on a littlefs RAM disk that can lose power at any program or
// erase, and the boot's move of the cards of the old card ring (k2/chargertest/report_card_move.hpp) on a RAM flash.
#include <algorithm>
#include <fstream>
#include <string>
#include <cstring>
#include <memory>
#include <vector>

#include "card_steps_fixture.h"
#include "k2/chargertest/report_card_delta.hpp"
#include "k2/chargertest/report_card_store.hpp"
#include "ramdisk.hpp"
#include "tier.hpp"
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
    Vol() { reboot(); }
    void reboot() {
        s.reset();
        f = std::make_unique<fs::Fs>(disk, kBlocks);
        bool fm = false;
        f->mount_or_format(fm);
        s = std::make_unique<Store>(*f, work);
        s->settle();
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

// The remote reads a card in 48 B chunks, one get per chunk: a repeat get of the same card reads only the pack file it is in
// (packstore's memo; the card store keeps its packstore across calls), the first walks the files before it.
static void test_repeat_card_get_reads_one_file() {
    Vol vol;
    for (unsigned i = 1; i <= 40; ++i) { rc::Card c = card(0x1000 + i); CHECK_EQ(int(vol.put(c)), int(rc::Err::Ok)); vol.idle(); }
    vol.reboot();
    Store& s = *vol.s;
    CHECK_EQ(s.count(), 40u);   // the index is built
    rc::Card first, again;
    const uint64_t r0 = k2test::volume_read_bytes(vol.disk, *vol.f);
    CHECK_EQ(s.get(40, first), 1);
    const uint64_t r1 = k2test::volume_read_bytes(vol.disk, *vol.f);
    CHECK_EQ(s.get(40, again), 1);
    const uint64_t r2 = k2test::volume_read_bytes(vol.disk, *vol.f);
    CHECK_EQ(first == again, 1);
    std::printf("card 40 of 40: first get %llu B read, repeat %llu B\n", (unsigned long long)(r1 - r0), (unsigned long long)(r2 - r1));
    CHECK_COND((r2 - r1) * 4 < r1 - r0);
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

// An EPR charger first saved under its SPR power (100 W) is the same card when the probe reads 140 W: the card is found by its
// list, not its power, and the higher PDP replaces the stored one on a repeat as on a new run. An auto name follows the watts; a
// user name stays.
static void test_higher_pdp_updates_the_same_card() {
    Vol vol; Store& s = *vol.s;
    rc::Card a = card(0x1111);
    a.id.vid = 0x2717; a.id.pid = 0x0102; a.id.pdp_w = 100; rc::set_auto_name(a, {});
    s.put(a);
    CHECK_STR(a.name, "XIAOMI 100W");
    rc::Card b = card(0x1111);                                          // the same results: a repeat
    b.id.vid = 0x2717; b.id.pid = 0x0102; b.id.pdp_w = 140; rc::set_auto_name(b, {});
    s.put(b);
    CHECK_EQ(b.card_no, 1); CHECK_EQ(b.times, 2u); CHECK_EQ(b.id.pdp_w, 140); CHECK_STR(b.name, "XIAOMI 140W");
    rc::Card g;
    CHECK_EQ(s.find(0x1111, g), 1);
    CHECK_EQ(g.id.pdp_w, 140); CHECK_STR(g.name, "XIAOMI 140W");
    CHECK_EQ(all(s).size(), 1u);
    rc::Card c = card(0x2222);
    c.id.vid = 0x2717; c.id.pid = 0x0103; c.id.pdp_w = 100; rc::set_auto_name(c, {});
    s.put(c);
    CHECK_EQ(int(s.rename(c.card_no, "Bench")), int(rc::Err::Ok));
    rc::Card d = card(0x2222, 2);                                       // other results: a new run of the same card
    d.id.vid = 0x2717; d.id.pid = 0x0103; d.id.pdp_w = 140; rc::set_auto_name(d, {});
    s.put(d);
    CHECK_EQ(d.card_no, c.card_no); CHECK_EQ(d.times, 1u); CHECK_EQ(d.id.pdp_w, 140); CHECK_STR(d.name, "Bench");
    CHECK_EQ(all(s).size(), 2u);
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

// Saves on top of a full store: every new charger removes the card with the lowest stamp, the store stays at kMaxCards.
static void test_save_over_cap_ends_at_the_cap() {
    Vol v;
    for (unsigned i = rc::kMaxCards; i-- > 0;) {
        rc::Card c = card(0x10000000u + i, 1 + i % 3);
        CHECK_EQ(int(v.put(c)), int(rc::Err::Ok));
    }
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
    for (int step = 0; step < (full_gate() ? 3000 : 800); ++step) {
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

// The stepped merge (one flash write a pass, so the main loop's reportcard stage holds ~one pack write): the card, its steps, then
// the run file; staged() holds until the last pass, the card and its steps read the same in between, and a cut anywhere in any
// pass leaves the card staged or merged, never lost; a merge cut part way starts over from the card after the reboot.
// A full store (kMaxCards cards, the step records at their cap): the stepped merge of a new charger's card makes one database
// write a pass (the card, the evicted card's steps, the evicted card, the new steps), where the card's commit used to take the
// card cap and the steps cap into the same pass (mixsoak 2026-12-10: reportcard 297 ms). Same end state as the whole merge.
static int g_db_writes = 0;
static void test_stepped_merge_full_store() {
    const auto fx = stepsfx::example_100w();
    std::array<rc::ct::Step, rc::ct::kMaxSteps> out{};
    packstore::set_hooks(nullptr, [](const char*, const packstore::Cost&) { ++g_db_writes; });
    for (int whole = 0; whole < 2; ++whole) {
        Vol v;
        for (unsigned i = 0; i < rc::kMaxCards; ++i) {
            rc::Card c = card(0x5000 + i), prev;
            bool had = false;
            CHECK_EQ(int(v.s->put(c, prev, had, {}, fx)), int(rc::Err::Ok));
        }
        // Every card saved again but 0x5030: the lowest stamp is a card that still has its steps record.
        const unsigned keep = rc::kMaxCards - rc::kMaxStepCards;
        for (unsigned i = 0; i < rc::kMaxCards; ++i) {
            if (i == keep) continue;
            rc::Card c = card(0x5000 + i);
            CHECK_EQ(int(v.put(c)), int(rc::Err::Ok));
        }
        rc::Card low;
        CHECK_EQ(v.s->find(0x5000 + keep, low), 1);
        CHECK_EQ(v.s->steps(low.card_no, out), fx.size());
        rc::Card a = card(0x6000, 2), prev;
        bool had = false;
        CHECK_EQ(int(v.s->stage(a, prev, had, {}, fx)), int(rc::Err::Ok));
        if (!whole) {   // a power cut at every program and erase of each pass: the merge ends the same after the reboot
            const std::vector<std::uint8_t> staged_img = v.disk.image();
            for (int pass = 0; pass < 5; ++pass)
                for (int cut = 0;; ++cut) {
                    v.disk.image() = staged_img;
                    v.reboot();
                    for (int k = 0; k < pass; ++k) v.s->merge_step();
                    v.disk.cut_after(cut);
                    v.s->merge_step();
                    const bool lost = v.disk.dead();
                    v.disk.revive();
                    v.reboot();
                    CHECK_EQ(int(v.s->merge()), int(rc::Err::Ok));
                    v.reboot();
                    rc::Card g;
                    CHECK_EQ(all(*v.s).size(), size_t(rc::kMaxCards));
                    CHECK_EQ(v.s->find(0x5000 + keep, g), 0);
                    CHECK_EQ(v.s->find(0x6000, g), 1);
                    CHECK_EQ(v.s->steps(g.card_no, out), fx.size());
                    unsigned n = 0;
                    for (const rc::Card& c : all(*v.s)) n += v.s->steps(c.card_no, out) != 0;
                    CHECK_EQ(n, rc::kMaxStepCards);
                    if (!lost) break;
                }
            v.disk.image() = staged_img;
            v.reboot();
        }
        if (whole) {
            v.disk.reset_counters();
            CHECK_EQ(int(v.s->merge()), int(rc::Err::Ok));
            std::printf("whole merge, full store: %.0f ms (RAM disk cost model)\n", v.disk.cost_ms());
        } else {
            int passes = 0, most = 0;
            double worst = 0;
            do {
                g_db_writes = 0;
                v.disk.reset_counters();
                CHECK_EQ(int(v.s->merge_step()), int(rc::Err::Ok));
                worst = std::max(worst, v.disk.cost_ms());
                most = std::max(most, g_db_writes);
                ++passes;
            } while (v.s->merging() && passes < 20);
            std::printf("stepped merge, full store: %d passes, at most %d database write(s) a pass, worst pass %.0f ms\n", passes, most,
                        worst);
            CHECK_EQ(most, 1);
            CHECK_EQ(passes, 5);
        }
        CHECK_EQ(v.s->staged(), 0);
        v.reboot();
        CHECK_EQ(all(*v.s).size(), size_t(rc::kMaxCards));
        rc::Card g;
        CHECK_EQ(v.s->find(0x5000 + keep, g), 0);   // the lowest stamp went, with its steps
        CHECK_EQ(v.s->find(0x6000, g), 1);
        CHECK_EQ(v.s->steps(g.card_no, out), fx.size());
        unsigned with_steps = 0;
        for (const rc::Card& c : all(*v.s)) with_steps += v.s->steps(c.card_no, out) != 0;
        CHECK_EQ(with_steps, rc::kMaxStepCards);
    }
    packstore::set_hooks(nullptr, nullptr);
}

static void test_stepped_merge() {
    const auto fx = stepsfx::example_100w();
    std::array<rc::ct::Step, rc::ct::kMaxSteps> out{};
    {
        Vol v;
        rc::Card a = card(0x3131, 2), prev;
        bool had = false;
        CHECK_EQ(int(v.s->stage(a, prev, had, {}, fx)), int(rc::Err::Ok));
        int passes = 0;
        double worst = 0, sum = 0;
        do {
            v.disk.reset_counters();
            CHECK_EQ(int(v.s->merge_step()), int(rc::Err::Ok));
            worst = std::max(worst, v.disk.cost_ms());
            sum += v.disk.cost_ms();
            ++passes;
            rc::Card g;
            CHECK_EQ(v.s->find(0x3131, g), 1);
            CHECK_EQ(v.s->steps(a.card_no, out), fx.size());
            CHECK_EQ(all(*v.s).size(), 1u);
            CHECK_EQ(v.s->staged(), v.s->merging());
        } while (v.s->merging() && passes < 10);
        CHECK_EQ(passes, 3);
        std::printf("stepped merge: %d passes, worst %.0f ms of %.0f ms (RAM disk cost model)\n", passes, worst, sum);
        CHECK_COND(worst < sum * 0.8);
        CHECK_EQ(v.s->staged(), 0);
        CHECK_EQ(v.f->exists(rc::kRunPath), 0);
        CHECK_EQ(v.f->exists(rc::kStepsRunPath), 0);
        v.reboot();
        CHECK_EQ(v.s->steps(a.card_no, out), fx.size());
        CHECK_EQ(int(v.s->merge_step()), int(rc::Err::Ok));   // nothing staged: nothing to do
        CHECK_EQ(v.s->merging(), 0);
    }
    for (int stop = 1; stop <= 2; ++stop) {   // a reboot after one or two passes: staged again, the merge starts over
        Vol v;
        rc::Card a = card(0x3232, 2), prev;
        bool had = false;
        v.s->stage(a, prev, had, {}, fx);
        for (int k = 0; k < stop; ++k) v.s->merge_step();
        CHECK_EQ(v.s->merging(), 1);
        v.reboot();
        CHECK_EQ(v.s->staged(), 1);
        CHECK_EQ(v.s->merging(), 0);
        CHECK_EQ(int(v.s->merge()), int(rc::Err::Ok));
        CHECK_EQ(v.s->staged(), 0);
        v.reboot();
        rc::Card g;
        CHECK_EQ(v.s->find(0x3232, g), 1);
        CHECK_EQ(all(*v.s).size(), 1u);
        CHECK_EQ(v.s->steps(a.card_no, out), fx.size());
    }
    for (int pass = 0; pass < 3; ++pass)   // a power cut at every program and erase of each pass
        for (int cut = 0;; ++cut) {
            Vol v;
            for (unsigned i = 0; i < 8; ++i) { rc::Card c = card(0x400 + i); v.put(c); }
            rc::Card r = card(0x403, 4), prev;
            bool had = false;
            v.s->stage(r, prev, had, {}, fx);
            for (int k = 0; k < pass; ++k) v.s->merge_step();
            v.disk.cut_after(cut);
            v.s->merge_step();
            const bool lost = v.disk.dead();
            v.disk.revive();
            v.reboot();
            CHECK_EQ(all(*v.s).size(), 8u);
            rc::Card g;
            CHECK_EQ(v.s->find(0x403, g), 1);
            CHECK_EQ(g.runs, 2);
            CHECK_EQ(int(v.s->merge()), int(rc::Err::Ok));
            CHECK_EQ(v.s->staged(), 0);
            CHECK_EQ(v.s->steps(g.card_no, out), fx.size());
            if (!lost) break;
        }
    {   // a new run's stage finishes a merge part way
        Vol v;
        rc::Card a = card(0x3333, 2), b = card(0x3434, 2), prev;
        bool had = false;
        v.s->stage(a, prev, had, {}, fx);
        v.s->merge_step();
        CHECK_EQ(v.s->merging(), 1);
        CHECK_EQ(int(v.s->stage(b, prev, had)), int(rc::Err::Ok));
        CHECK_EQ(v.s->steps(a.card_no, out), fx.size());
        CHECK_EQ(int(v.s->merge()), int(rc::Err::Ok));
        v.reboot();
        CHECK_EQ(all(*v.s).size(), 2u);
        CHECK_EQ(v.s->steps(a.card_no, out), fx.size());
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

// The PD Spec tool's section: a blob whose first cell tells it apart (End::Done, one cell filled).
static std::vector<std::uint8_t> spec_blob_of(unsigned tag, specsec::End end = specsec::End::Done) {
    std::array<pdspec::Agg, pdspec::kChecks> agg{};
    agg[static_cast<std::size_t>(pdspec::Check::AcceptTime)].add(pdspec::Kind::Max, {std::int32_t(10000 + tag), 0, 0, 25000, 1, 2});
    specsec::ToolResult r;
    specsec::fill_from_aggs(r, agg, end, 0, false);
    specsec::ToolWire w{};
    const std::size_t n = specsec::to_wire(r, w);
    return {w.begin(), w.begin() + std::ptrdiff_t(n)};
}
static bool spec_is(Store& s, std::uint16_t no, unsigned tag) {
    std::array<std::uint8_t, rc::kMaxSpecStore> buf{};
    const auto b = s.spec_blob(no, buf);
    const auto want = spec_blob_of(tag);
    if (b.size() != want.size()) return false;
    specsec::put_seq(buf.data(), b.size(), 0);   // the store numbers the sections it keeps; the rest must be the bytes put in
    return std::memcmp(b.data(), want.data(), b.size()) == 0;
}

// A dense version 7 section (every check measured at two-byte widths, an 11-PDO matrix: past the frozen 688 B, under kMaxSpecStore)
// is kept whole on the card, written by a fill into the staging buffer as the PD Spec session does; a fill that writes nothing valid
// is refused.
static void test_dense_v7_section_kept() {
    Vol v;
    Store& s = *v.s;
    rc::Card c = card(0x7101);
    CHECK_EQ(int(s.put(c)), int(rc::Err::Ok));
    pdspec::Matrix mx;
    for (std::size_t k = 0; k < pdspec::kCols; ++k) mx.kinds |= std::uint32_t(k < 4 ? pdspec::kColKindFix : k < 7 ? pdspec::kColKindPps : pdspec::kColKindAvs) << (2 * k);
    for (std::size_t id = 0; id < pdspec::kChecks; ++id)
        for (std::uint8_t pos = 1; pos <= pdspec::kCols; ++pos) mx.add(pdspec::Check(id), pos, pos % 3 == 0);
    specsec::rec::Head h;
    h.end = specsec::End::Done; h.families = pdspec::kFamAll;
    const auto cell = [](const void*, std::size_t id) {
        specsec::Cell c = specsec::make_cell(pdspec::Verdict::Fail, pdspec::Skip::None, 200, std::int16_t(8000 + id));
        c.lo = -8000; c.hi = 8000; c.n = 8000; c.a = 0x15; c.b = 0x33;
        return c;
    };
    const auto fails = [](const void*, std::size_t) { return std::uint16_t(300); };
    std::vector<std::uint8_t> w(rc::kMaxSpecStore);
    const std::size_t n = specsec::rec::write(h, cell, fails, nullptr, &mx, {}, w);
    std::printf("  dense v7 section: %zu B (store bound %zu)\n", n, rc::kMaxSpecStore);
    CHECK_COND(n > specsec::kToolWireBytes && n <= rc::kMaxSpecStore);
    rc::Card seed = card(0x7101);
    struct Src { const std::vector<std::uint8_t>& w; std::size_t n; } src{w, n};
    CHECK_EQ(int(s.put_spec(seed, [](void* ctx, std::span<std::uint8_t> out) {
        const Src& x = *static_cast<const Src*>(ctx);
        std::memcpy(out.data(), x.w.data(), x.n);
        return x.n;
    }, &src)), int(rc::Err::Ok));
    std::array<std::uint8_t, rc::kMaxSpecStore> buf{};
    const auto b = s.spec_blob(c.card_no, buf);
    CHECK_EQ(b.size(), n);
    CHECK_EQ(specsec::wire_version(b.data(), b.size()), 7u);
    CHECK_COND(specsec::rec::matrix_at(b.data(), b.size(), 0, 2) == pdspec::Mx::Fail);
    CHECK_EQ(int(s.put_spec(seed, [](void*, std::span<std::uint8_t>) { return std::size_t{0}; }, nullptr)), int(rc::Err::Invalid));
    CHECK_EQ(s.spec_blob(c.card_no, buf).size(), n);   // the refused one left the stored section as it was
}

static void test_spec_section_lifecycle() {
    Vol v;
    Store& s = *v.s;
    rc::Card c = card(0x7001), other = card(0x7002);
    CHECK_EQ(int(s.put(c)), int(rc::Err::Ok));
    CHECK_EQ(int(s.put(other)), int(rc::Err::Ok));
    CHECK_EQ(s.has_spec(c.card_no), false);
    // A tool run of a charger with a card puts the section beside it.
    rc::Card seed = card(0x7001);
    const auto a = spec_blob_of(1);
    CHECK_EQ(int(s.put_spec(seed, a)), int(rc::Err::Ok));
    CHECK_EQ(s.has_spec(c.card_no), true);
    CHECK_EQ(s.has_spec(other.card_no), false);
    CHECK_EQ(spec_is(s, c.card_no, 1), true);
    CHECK_EQ(all(s).size(), 2u);   // no second card
    // A new run replaces it.
    CHECK_EQ(int(s.put_spec(seed, spec_blob_of(2))), int(rc::Err::Ok));
    CHECK_EQ(spec_is(s, c.card_no, 2), true);
    // It survives a charger-test re-save, a rename and a reboot.
    rc::Card again = card(0x7001, 2, 1);
    CHECK_EQ(int(s.put(again)), int(rc::Err::Ok));
    CHECK_EQ(spec_is(s, c.card_no, 2), true);
    CHECK_EQ(int(s.rename(c.card_no, "Desk")), int(rc::Err::Ok));
    CHECK_EQ(spec_is(s, c.card_no, 2), true);
    v.reboot();
    CHECK_EQ(v.s->has_spec(c.card_no), true);
    CHECK_EQ(spec_is(*v.s, c.card_no, 2), true);
    // Removing the card takes the section (also after a reboot).
    CHECK_EQ(int(v.s->remove(c.card_no)), int(rc::Err::Ok));
    v.reboot();
    CHECK_EQ(v.s->has_spec(c.card_no), false);
    std::array<std::uint8_t, rc::kMaxSpecStore> buf{};
    std::size_t n = 0;
    CHECK_EQ(int(v.s->db().get(uint16_t(c.card_no | rc::kSpecKeyBit), buf, n, work())), int(packstore::Err::NotFound));
}

// The full PD Spec run (a run file beside the section): bytes served by a fill callback, read back in pieces.
struct RunBytes { std::vector<std::uint8_t> b; };
static void run_fill(void* ctx, std::size_t off, std::span<std::uint8_t> out) {
    const auto& r = *static_cast<const RunBytes*>(ctx);
    std::memcpy(out.data(), r.b.data() + off, out.size());
}
static RunBytes run_of(unsigned tag, std::size_t n) {
    RunBytes r;
    r.b.resize(n);
    for (std::size_t i = 0; i < n; ++i) r.b[i] = std::uint8_t(tag * 31 + i * 7);
    return r;
}
static bool run_is(const Store& s, std::uint16_t no, const RunBytes& want) {
    if (s.run_size(no) != want.b.size()) return false;
    std::vector<std::uint8_t> got;
    std::array<std::uint8_t, 48> chunk{};   // the remote's piece
    for (std::size_t off = 0;;) {
        const std::size_t n = s.run_read(no, off, chunk);
        if (n == 0) break;
        got.insert(got.end(), chunk.begin(), chunk.begin() + std::ptrdiff_t(n));
        off += n;
    }
    return got == want.b;
}
static rc::Err put_run(Store& s, std::uint16_t no, RunBytes& r) { return s.put_run(no, r.b.size(), run_fill, &r); }

static void test_run_file_lifecycle() {
    Vol v;
    Store& s = *v.s;
    rc::Card c = card(0x7301);
    CHECK_EQ(int(s.put(c)), int(rc::Err::Ok));
    RunBytes a = run_of(1, 1626), b = run_of(2, 2664), none;
    // A card without a section takes no run; nor a card that is not there, nor an empty or oversized one.
    CHECK_EQ(int(put_run(s, c.card_no, a)), int(rc::Err::Invalid));
    CHECK_EQ(int(put_run(s, 99, a)), int(rc::Err::Invalid));
    rc::Card seed = card(0x7301);
    CHECK_EQ(int(s.put_spec(seed, spec_blob_of(1))), int(rc::Err::Ok));
    CHECK_EQ(int(put_run(s, c.card_no, none)), int(rc::Err::Invalid));
    RunBytes big = run_of(3, rc::kMaxRunBytes + 1);
    CHECK_EQ(int(put_run(s, c.card_no, big)), int(rc::Err::Invalid));
    CHECK_EQ(s.run_size(c.card_no), 0u);
    // Stored, read back in remote pieces; past the end reads nothing.
    CHECK_EQ(int(put_run(s, c.card_no, a)), int(rc::Err::Ok));
    CHECK_EQ(run_is(s, c.card_no, a), true);
    std::array<std::uint8_t, 8> x{};
    CHECK_EQ(s.run_read(c.card_no, a.b.size(), x), 0u);
    CHECK_EQ(s.run_read(c.card_no, a.b.size() - 3, x), 3u);
    // A new section takes the older run along (it is not that section's); the new run, a two-block one, survives a charger-test
    // re-save, a rename and a reboot.
    CHECK_EQ(int(s.put_spec(seed, spec_blob_of(2))), int(rc::Err::Ok));
    CHECK_EQ(s.run_size(c.card_no), 0u);
    CHECK_EQ(int(put_run(s, c.card_no, b)), int(rc::Err::Ok));
    rc::Card again = card(0x7301, 2, 1);
    CHECK_EQ(int(s.put(again)), int(rc::Err::Ok));
    CHECK_EQ(int(s.rename(c.card_no, "Desk")), int(rc::Err::Ok));
    v.reboot();
    CHECK_EQ(run_is(*v.s, c.card_no, b), true);
    // Removing the card takes the run.
    CHECK_EQ(int(v.s->remove(c.card_no)), int(rc::Err::Ok));
    v.reboot();
    CHECK_EQ(v.s->run_size(c.card_no), 0u);
    CHECK_EQ(v.f->exists("/rc/0001.psc"), false);
}

// The device cost of a PD Spec save on a full store: the section and the run file are separate loop passes, each its own stall.
static void test_run_costs() {
    Vol v;
    for (unsigned i = 1; i <= rc::kMaxCards; ++i) {
        rc::Card c = card(0x8000 + i, 1 + i % 4);
        v.put(c);
    }
    // A PD Spec save at the run cap: the section (packed), then in a later pass the worst run file (2766 B) with the eviction.
    double sec = 0, run = 0;
    for (unsigned k = 0; k < rc::kMaxRuns + 3; ++k) {
        rc::Card seed = card(0x8000 + 1 + k);
        v.disk.reset_counters();
        CHECK_EQ(int(v.s->put_spec(seed, spec_blob_of(k))), int(rc::Err::Ok));
        sec = std::max(sec, v.disk.cost_ms());
        RunBytes r = run_of(k, 2766);
        v.disk.reset_counters();
        CHECK_EQ(int(put_run(*v.s, seed.card_no, r)), int(rc::Err::Ok));
        run = std::max(run, v.disk.cost_ms());
    }
    std::printf("  cost: PD Spec section save worst %.0f ms, run file (2766 B, at the run cap) worst %.0f ms\n", sec, run);
    // The repeat check before a save: the header, then 8 checks per read (PdSpecSession::same_as_saved), and the count record.
    const std::uint16_t no = v.s->last_run();
    std::array<std::uint8_t, 8 * pdspec::kAggBytes> piece{};
    v.disk.reset_counters();
    CHECK_EQ(v.s->run_read(no, 0, std::span(piece).first(pdspec::kBlobHeader)), pdspec::kBlobHeader);
    for (std::size_t k = 0; k < pdspec::kChecks; k += 8)
        CHECK_EQ(v.s->run_read(no, pdspec::kBlobHeader + k * pdspec::kAggBytes, piece), piece.size());
    const double cmp = v.disk.cost_ms();
    rc::RunSeen seen;
    v.disk.reset_counters();
    CHECK_EQ(int(v.s->bump_run(no, 1, 2, seen)), int(rc::Err::Ok));
    std::printf("  cost: repeat check (7 reads) %.0f ms, count record write %.0f ms\n", cmp, v.disk.cost_ms());
}

// The stepped PD Spec save (PdSpecSession::save_poll): the card, the section, the run file and every cap the save owes come one flash
// write a call, so one loop pass holds one write. A full store owes them all: a new charger's card evicts the oldest card, the section
// cap and the run cap each take one more. The end state is the one put_spec + put_run leave.
static std::size_t blob_fill(void* ctx, std::span<std::uint8_t> out) {
    const auto& b = *static_cast<const std::vector<std::uint8_t>*>(ctx);
    std::memcpy(out.data(), b.data(), b.size());
    return b.size();
}
static void test_spec_save_steps() {
    Vol v, ref;   // ref: the same saves through put_spec + put_run
    for (unsigned i = 1; i <= rc::kMaxCards; ++i) {
        rc::Card c = card(0x8000 + i, 1 + i % 4);
        v.put(c);
        rc::Card d = card(0x8000 + i, 1 + i % 4);
        ref.put(d);
    }
    double worst_db = 0, worst_run = 0, worst_whole = 0, ref_run = 0;
    unsigned most_calls = 0;
    for (unsigned k = 0; k < 2 * (rc::kMaxRuns + 3); ++k) {
        const bool fresh = k % 2 != 0;   // a charger with no card (its card is made) or one with its charger test: both keep the run file
        rc::Card seed = fresh ? card(0x9000 + k, 0) : card(0x8000 + 1 + k);
        std::vector<std::uint8_t> blob = spec_blob_of(k);
        double whole = 0;
        unsigned calls = 0;
        const auto step = [&](double& worst, auto&& f) {
            v.disk.reset_counters();
            f();
            worst = std::max(worst, v.disk.cost_ms());
            whole += v.disk.cost_ms();
            ++calls;
        };
        bool wrote = false;
        step(worst_db, [&] { CHECK_EQ(int(v.s->spec_card(seed, wrote)), int(rc::Err::Ok)); });
        CHECK_EQ(wrote, fresh);
        step(worst_db, [&] { CHECK_EQ(int(v.s->spec_section(seed.card_no, blob_fill, &blob)), int(rc::Err::Ok)); });
        for (bool more = true; more;) step(worst_db, [&] { more = v.s->trim_step(seed.card_no); });
        RunBytes r = run_of(k, 2766);
        step(worst_run, [&] { CHECK_EQ(int(v.s->put_run(seed.card_no, r.b.size(), run_fill, &r, false)), int(rc::Err::Ok)); });
        for (bool more = true; more;) step(worst_db, [&] { more = v.s->trim_step(seed.card_no); });
        worst_whole = std::max(worst_whole, whole);
        most_calls = std::max(most_calls, calls);
        CHECK_EQ(spec_is(*v.s, seed.card_no, k), true);
        CHECK_EQ(v.s->run_size(seed.card_no) != 0, true);
        rc::Card rseed = fresh ? card(0x9000 + k, 0) : card(0x8000 + 1 + k);
        CHECK_EQ(int(ref.s->put_spec(rseed, blob_fill, &blob)), int(rc::Err::Ok));
        CHECK_EQ(rseed.card_no, seed.card_no);
        ref.disk.reset_counters();
        CHECK_EQ(int(put_run(*ref.s, rseed.card_no, r)), int(rc::Err::Ok));
        ref_run = std::max(ref_run, ref.disk.cost_ms());
    }
    v.reboot();
    ref.reboot();
    const auto cards = all(*v.s), want = all(*ref.s);
    CHECK_EQ(cards.size(), want.size());
    unsigned specs = 0, runs = 0;
    for (std::size_t i = 0; i < cards.size() && i < want.size(); ++i) {
        CHECK_EQ(cards[i] == want[i], true);
        CHECK_EQ(v.s->has_spec(cards[i].card_no), ref.s->has_spec(want[i].card_no));
        CHECK_EQ(v.s->run_size(cards[i].card_no), ref.s->run_size(want[i].card_no));
        specs += v.s->has_spec(cards[i].card_no);
        runs += v.s->run_size(cards[i].card_no) != 0;
    }
    CHECK_EQ(specs, rc::kMaxSpecCards);
    std::printf("  stepped PD Spec save: %u cards, %u sections, %u run files (as put_spec + put_run)\n", unsigned(cards.size()), specs, runs);
    std::printf("  cost: stepped PD Spec save: worst database write %.0f ms, run file (2766 B) %.0f ms, whole save %.0f ms in %u calls (put_run with its trim: %.0f ms)\n",
                worst_db, worst_run, worst_whole, most_calls, ref_run);
    CHECK_EQ(worst_db <= 250.0, true);   // one pack file (packstore.hpp: under ~250 ms at the 1280 B cap)
}

// One START that ends in several lists saves one run per list back to back, the first on the charger test's card (a section and its run
// file), each later list on a card of its own (a section and its run file: every card with a section keeps its run since 2026-12-19),
// with no idle time between them to refill the pre-erased pool. On a volume at steady state (every card, section and run kept): with the
// idle pre-erase done (the free pool and the stale half of every metadata pair) no call of the burst erases, so none holds the
// loop past a few ms of programs; without it the calls erase 45 ms a block. Peak blocks stay within the caps' room.
static void test_spec_burst_after_idle_pre_erase() {
    constexpr unsigned kSegs = 3;
    double worst[2] = {0, 0}, total[2] = {0, 0};
    unsigned erases[2] = {0, 0}, peak[2] = {0, 0};
    for (int pool = 0; pool < 2; ++pool) {
        Vol v;
        for (unsigned i = 1; i <= rc::kMaxCards; ++i) { rc::Card c = card(0x8000 + i, 1 + i % 4); v.put(c); v.idle(); }
        for (unsigned k = 0; k < 2 * (rc::kMaxRuns + 3); ++k) {   // sections and runs at their caps, aged
            rc::Card seed = card(0x9000 + k, 0);
            const auto blob = spec_blob_of(k);
            CHECK_EQ(int(v.s->put_spec(seed, blob_fill, const_cast<std::vector<std::uint8_t>*>(&blob))), int(rc::Err::Ok));
            RunBytes r = run_of(k, 2766);
            put_run(*v.s, seed.card_no, r);
        }
        if (pool) while (v.f->pre_erase_step(32) == fs::Err::Again) {}   // 32 blocks ahead (the device's kPreEraseAhead), then every stale half
        peak[pool] = v.f->used_blocks();
        for (unsigned k = 0; k < kSegs; ++k) {
            const bool first = k == 0;
            rc::Card seed = first ? card(0x8000 + rc::kMaxCards) : card(0xA000 + k, 0);
            auto blob = spec_blob_of(100 + k);
            RunBytes r = run_of(100 + k, 2766);
            const auto step = [&](auto&& f) {
                v.disk.reset_counters();
                f();
                worst[pool] = std::max(worst[pool], v.disk.cost_ms());
                total[pool] += v.disk.cost_ms();
                erases[pool] += unsigned(v.disk.erases);
                peak[pool] = std::max(peak[pool], v.f->used_blocks());
            };
            bool wrote = false;
            step([&] { CHECK_EQ(int(v.s->spec_card(seed, wrote)), int(rc::Err::Ok)); });
            CHECK_EQ(wrote, !first);
            step([&] { CHECK_EQ(int(v.s->spec_section(seed.card_no, blob_fill, &blob)), int(rc::Err::Ok)); });
            for (bool more = true; more;) step([&] { more = v.s->trim_step(seed.card_no); });
            step([&] { CHECK_EQ(int(v.s->put_run(seed.card_no, r.b.size(), run_fill, &r, false)), int(rc::Err::Ok)); });
            for (bool more = true; more;) step([&] { more = v.s->trim_step(seed.card_no); });
        }
    }
    std::printf("  PD Spec START of %u lists: without pre-erase %u erases, worst call %.0f ms, total %.0f ms; after the idle pre-erase %u erases, worst call %.0f ms, total %.0f ms; peak blocks %u (%u) of 64\n",
                kSegs, erases[0], worst[0], total[0], erases[1], worst[1], total[1], peak[0], peak[1]);
    CHECK_EQ(erases[0] >= 4, true);
    CHECK_EQ(erases[1], 0u);                // the stale half of the pair that compacts is erased too
    CHECK_EQ(worst[1] < 20.0, true);        // programs only: no erase (45 ms) in any call
    CHECK_EQ(worst[0] >= 45.0, true);
}

// Only the kMaxRuns newest cards keep their run; the section cap (kMaxSpecCards) takes a run with its section.
static void test_run_files_capped() {
    Vol v;
    Store& s = *v.s;
    std::vector<std::uint16_t> nos;
    std::vector<RunBytes> runs;
    for (unsigned i = 0; i < rc::kMaxRuns + 2; ++i) {
        rc::Card seed = card(0x7400 + i);
        CHECK_EQ(int(s.put_spec(seed, spec_blob_of(i))), int(rc::Err::Ok));
        nos.push_back(seed.card_no);
        runs.push_back(run_of(i, 1200 + 100 * i));
        CHECK_EQ(int(put_run(s, seed.card_no, runs.back())), int(rc::Err::Ok));
    }
    v.reboot();
    for (unsigned i = 0; i < nos.size(); ++i) {
        const bool kept = i >= 2;   // the two oldest cards' runs went; their sections stay
        CHECK_EQ(v.s->run_size(nos[i]) != 0, kept);
        if (kept) CHECK_EQ(run_is(*v.s, nos[i], runs[i]), true);
        CHECK_EQ(v.s->has_spec(nos[i]), true);
    }
    // A replaced run stays one file; a re-saved older card is newer than the others, so a new charger's run drops the next oldest.
    rc::Card re = card(0x7400 + 2, 3, 0);
    CHECK_EQ(int(v.s->put(re)), int(rc::Err::Ok));   // its card is now the newest
    RunBytes r2 = run_of(42, 900);
    CHECK_EQ(int(put_run(*v.s, nos[2], r2)), int(rc::Err::Ok));
    CHECK_EQ(run_is(*v.s, nos[2], r2), true);
    CHECK_EQ(v.s->run_size(nos[3]) != 0, true);
    rc::Card fresh = card(0x74F0);
    CHECK_EQ(int(v.s->put_spec(fresh, spec_blob_of(60))), int(rc::Err::Ok));
    RunBytes r3 = run_of(43, 800);
    CHECK_EQ(int(put_run(*v.s, fresh.card_no, r3)), int(rc::Err::Ok));
    CHECK_EQ(v.s->run_size(nos[3]), 0u);
    CHECK_EQ(run_is(*v.s, nos[2], r2), true);
    // Sections beyond their cap take their runs along: fill the store with newer sections.
    for (unsigned i = 0; i < rc::kMaxSpecCards; ++i) {
        rc::Card seed = card(0x7500 + i);
        CHECK_EQ(int(v.s->put_spec(seed, spec_blob_of(50 + i))), int(rc::Err::Ok));
    }
    for (unsigned i = 0; i < nos.size(); ++i) CHECK_EQ(v.s->run_size(nos[i]), 0u);
}

// A run file of no card (a power cut between a card's removal and its run's) is dropped by the next run save.
static void test_orphan_run_file_is_dropped() {
    Vol v;
    Store& s = *v.s;
    RunBytes o = run_of(7, 600);
    rc::Card seed = card(0x7601);
    CHECK_EQ(int(s.put_spec(seed, spec_blob_of(1))), int(rc::Err::Ok));
    CHECK_EQ(int(v.f->write_file("/rc/0033.psc", o.b)), int(fs::Err::Ok));
    RunBytes a = run_of(1, 700);
    CHECK_EQ(int(put_run(s, seed.card_no, a)), int(rc::Err::Ok));
    CHECK_EQ(v.f->exists("/rc/0033.psc"), false);
    CHECK_EQ(run_is(s, seed.card_no, a), true);
    // The packed store never takes it for one of its files.
    v.reboot();
    CHECK_EQ(v.s->has_spec(seed.card_no), true);
    CHECK_EQ(run_is(*v.s, seed.card_no, a), true);
}

// A card PD Spec made from the identity keeps its full run with no scan on it (user 2026-12-19; until then put_run said NotFound), and
// the scan of the same charger that lands on that card later keeps it.
static void test_a_pd_spec_card_keeps_its_run() {
    Vol v;
    Store& s = *v.s;
    rc::Card seed;
    seed.id.fp = 0x7801;
    CHECK_EQ(int(s.put_spec(seed, spec_blob_of(1))), int(rc::Err::Ok));
    RunBytes a = run_of(1, 1500);
    CHECK_EQ(int(put_run(s, seed.card_no, a)), int(rc::Err::Ok));
    CHECK_EQ(run_is(s, seed.card_no, a), true);
    rc::Identity id; id.fp = 0x7801;
    CHECK_EQ(s.card_of(id), seed.card_no);
    rc::Card tested = card(0x7801);   // the charger test of the same charger lands on that card
    CHECK_EQ(int(s.put(tested)), int(rc::Err::Ok));
    CHECK_EQ(tested.card_no, seed.card_no);
    v.reboot();
    CHECK_EQ(int(put_run(*v.s, seed.card_no, a)), int(rc::Err::Ok));
    CHECK_EQ(run_is(*v.s, seed.card_no, a), true);
}

// A re-run with the same outcome is counted beside the run (inline, no data block); a new run or a new section starts it again.
static void test_run_seen_again() {
    Vol v;
    Store& s = *v.s;
    rc::Card c1 = card(0x7901), c2 = card(0x7902);
    CHECK_EQ(int(s.put_spec(c1, spec_blob_of(1))), int(rc::Err::Ok));
    CHECK_EQ(int(s.put_spec(c2, spec_blob_of(2))), int(rc::Err::Ok));
    rc::RunSeen seen;
    CHECK_EQ(s.run_seen(c1.card_no, seen), false);
    CHECK_EQ(int(s.bump_run(c1.card_no, 3, 40, seen)), int(rc::Err::NotFound));
    CHECK_EQ(s.last_run(), 0u);
    RunBytes a = run_of(1, 1500), b = run_of(2, 1600);
    CHECK_EQ(int(put_run(s, c1.card_no, a)), int(rc::Err::Ok));
    CHECK_EQ(s.last_run(), c1.card_no);
    CHECK_EQ(int(put_run(s, c2.card_no, b)), int(rc::Err::Ok));
    CHECK_EQ(s.last_run(), c2.card_no);
    CHECK_EQ(s.run_seen(c1.card_no, seen), true);
    CHECK_EQ(int(seen.times), 1);
    const std::uint32_t used = v.f->used_blocks();
    CHECK_EQ(int(s.bump_run(c1.card_no, 3, 40, seen)), int(rc::Err::Ok));
    CHECK_EQ(int(s.bump_run(c1.card_no, 4, 50, seen)), int(rc::Err::Ok));
    CHECK_EQ(v.f->used_blocks(), used);
    v.reboot();
    CHECK_EQ(v.s->run_seen(c1.card_no, seen), true);
    CHECK_EQ(int(seen.times), 3); CHECK_EQ(int(seen.boots), 4); CHECK_EQ(seen.uptime_s, 50u);
    CHECK_EQ(run_is(*v.s, c1.card_no, a), true);
    // A different outcome replaces the run and its count.
    CHECK_EQ(int(put_run(*v.s, c1.card_no, b)), int(rc::Err::Ok));
    CHECK_EQ(v.s->run_seen(c1.card_no, seen), true);
    CHECK_EQ(int(seen.times), 1);
    CHECK_EQ(int(v.s->bump_run(c1.card_no, 5, 60, seen)), int(rc::Err::Ok));
    CHECK_EQ(int(v.s->put_spec(c1, spec_blob_of(3))), int(rc::Err::Ok));   // a new section: run and count go
    CHECK_EQ(v.f->exists("/rc/0001.pss"), false);
    CHECK_EQ(v.f->exists("/rc/0001.psc"), false);
    // A count of no run (a power cut between the two removals) goes at the next run save.
    CHECK_EQ(int(v.f->write_file("/rc/0001.pss", std::vector<std::uint8_t>(rc::kRunSeenBytes, 1))), int(fs::Err::Ok));
    CHECK_EQ(int(put_run(*v.s, c2.card_no, a)), int(rc::Err::Ok));
    CHECK_EQ(v.f->exists("/rc/0001.pss"), false);
}

// A volume short of the journal floor refuses the run (Full); the card's older run goes with it.
static void test_run_refused_at_the_floor() {
    Vol v;
    Store& s = *v.s;
    rc::Card seed = card(0x7701);
    CHECK_EQ(int(s.put_spec(seed, spec_blob_of(1))), int(rc::Err::Ok));
    RunBytes a = run_of(1, 700), b = run_of(2, 2600);
    CHECK_EQ(int(put_run(s, seed.card_no, a)), int(rc::Err::Ok));
    std::vector<std::uint8_t> fill(fs::kBlockSize, 0x5A);
    char p[16];
    for (unsigned k = 0; v.f->keeps_floor(fs::kJournalFloor + 1); ++k) {
        std::snprintf(p, sizeof p, "/pad%u", k);
        CHECK_EQ(int(v.f->write_file(p, fill)), int(fs::Err::Ok));
    }
    CHECK_EQ(int(put_run(s, seed.card_no, b)), int(rc::Err::Full));
    CHECK_EQ(s.run_size(seed.card_no), 0u);   // the older run is not the section's any more: it goes
    CHECK_EQ(s.has_spec(seed.card_no), true);
}

static void test_spec_section_makes_a_card() {
    Vol v;
    Store& s = *v.s;
    rc::Card seed = card(0x7101, 0, 0);   // a charger never run through the test: every group none
    CHECK_EQ(int(s.put_spec(seed, spec_blob_of(3))), int(rc::Err::Ok));
    rc::Card g;
    CHECK_EQ(s.find(0x7101, g), true);
    CHECK_EQ(g.counts().pass + g.counts().fail, 0u);
    CHECK_EQ(s.has_spec(g.card_no), true);
    CHECK_EQ(spec_is(s, g.card_no, 3), true);
    v.reboot();
    CHECK_EQ(v.s->find(0x7101, g), true);
    CHECK_EQ(spec_is(*v.s, g.card_no, 3), true);
    // The charger test later fills the same card.
    rc::Card t = card(0x7101, 3, 0);
    CHECK_EQ(int(v.s->put(t)), int(rc::Err::Ok));
    CHECK_EQ(t.card_no, g.card_no);
    CHECK_EQ(spec_is(*v.s, g.card_no, 3), true);
}

// The charger's PDO0 flags move between listings (the DRD bit), so one charger has two fingerprints: a run whose own fp misses the card but
// whose alternate hits it goes on that card (no second card); with no hit at all it makes one.
static void test_spec_section_joins_the_alternate_fp() {
    Vol v;
    Store& s = *v.s;
    rc::Card c = card(0x7401, 2, 0);
    CHECK_EQ(int(s.put(c)), int(rc::Err::Ok));
    rc::Card seed = card(0x7402, 0, 0);
    seed.id.fp_alt = 0x7401;
    seed.id.vid = 0x2B01;
    CHECK_EQ(int(s.put_spec(seed, spec_blob_of(5))), int(rc::Err::Ok));
    CHECK_EQ(seed.card_no, c.card_no);
    CHECK_EQ(all(s).size(), 1u);
    CHECK_EQ(spec_is(s, c.card_no, 5), true);
    rc::Card back;
    CHECK_EQ(s.find(0x7401, back), true);   // the card keeps its own fingerprint, and its groups
    CHECK_EQ(back.counts().pass, 2u);
    // The primary wins over the alternate when both are cards.
    rc::Card other = card(0x7403, 1, 0);
    CHECK_EQ(int(s.put(other)), int(rc::Err::Ok));
    rc::Card both = card(0x7403, 0, 0);
    both.id.fp_alt = 0x7401;
    CHECK_EQ(int(s.put_spec(both, spec_blob_of(6))), int(rc::Err::Ok));
    CHECK_EQ(both.card_no, other.card_no);
    CHECK_EQ(spec_is(s, c.card_no, 5), true);
    CHECK_EQ(spec_is(s, other.card_no, 6), true);
    // Neither known: a new card.
    rc::Card fresh = card(0x7404, 0, 0);
    fresh.id.fp_alt = 0x7405;
    CHECK_EQ(int(s.put_spec(fresh, spec_blob_of(7))), int(rc::Err::Ok));
    CHECK_EQ(all(s).size(), 3u);
    v.reboot();
    CHECK_EQ(spec_is(*v.s, c.card_no, 5), true);
}

// One card per charger, in the charger test as in the tool: a save whose fingerprint misses but whose alternate hits goes on that card (its
// stored fingerprint stays); when both are cards, an empty shell (no name, no results) yields to a card with a name or results.
static void test_one_card_per_charger_by_either_fp() {
    Vol v;
    Store& s = *v.s;
    rc::Card x = card(0x7521, 2, 0);
    CHECK_EQ(int(s.put(x)), int(rc::Err::Ok));
    rc::Card run = card(0x7522, 3, 0);
    run.id.fp_alt = 0x7521;
    CHECK_EQ(int(s.put(run)), int(rc::Err::Ok));
    CHECK_EQ(run.card_no, x.card_no);
    CHECK_EQ(run.runs, 2u);
    CHECK_EQ(run.id.fp, 0x7521u);
    CHECK_EQ(all(s).size(), 1u);
    rc::Card back;
    CHECK_EQ(s.find(0x7522, back), false);
    CHECK_EQ(s.find(0x7521, back), true);
    CHECK_EQ(back.counts().pass, 3u);
    // Both are cards: the shell yields to the tested one, in a save and in a PD Spec section.
    rc::Card shell = card(0x7531, 0, 0);
    CHECK_EQ(int(s.put(shell)), int(rc::Err::Ok));
    rc::Card tested = card(0x7532, 1, 0);
    CHECK_EQ(int(s.put(tested)), int(rc::Err::Ok));
    rc::Card save = card(0x7531, 2, 0);
    save.id.fp_alt = 0x7532;
    CHECK_EQ(int(s.put(save)), int(rc::Err::Ok));
    CHECK_EQ(save.card_no, tested.card_no);
    CHECK_EQ(all(s).size(), 3u);
    rc::Card seed = card(0x7531, 0, 0);
    seed.id.fp_alt = 0x7532;
    CHECK_EQ(int(s.put_spec(seed, spec_blob_of(8))), int(rc::Err::Ok));
    CHECK_EQ(seed.card_no, tested.card_no);
    CHECK_EQ(spec_is(s, shell.card_no, 8), false);
    // A named shell is worth joining as much as a tested card: the primary wins.
    rc::Card sh2 = card(0x7541, 0, 0);
    CHECK_EQ(int(s.put(sh2)), int(rc::Err::Ok));
    CHECK_EQ(int(s.rename(sh2.card_no, "Bank")), int(rc::Err::Ok));
    rc::Card t2 = card(0x7542, 1, 0);
    CHECK_EQ(int(s.put(t2)), int(rc::Err::Ok));
    rc::Card seed2 = card(0x7541, 0, 0);
    seed2.id.fp_alt = 0x7542;
    CHECK_EQ(int(s.put_spec(seed2, spec_blob_of(9))), int(rc::Err::Ok));
    CHECK_EQ(seed2.card_no, sh2.card_no);
    // Two shells: the primary.
    rc::Card a = card(0x7551, 0, 0), b = card(0x7552, 0, 0);
    CHECK_EQ(int(s.put(a)), int(rc::Err::Ok));
    CHECK_EQ(int(s.put(b)), int(rc::Err::Ok));
    rc::Card seed3 = card(0x7551, 0, 0);
    seed3.id.fp_alt = 0x7552;
    CHECK_EQ(int(s.put_spec(seed3, spec_blob_of(10))), int(rc::Err::Ok));
    CHECK_EQ(seed3.card_no, a.card_no);
}

static void test_spec_section_refuses_damage() {
    Vol v;
    Store& s = *v.s;
    rc::Card c = card(0x7201), none;
    CHECK_EQ(int(s.put(c)), int(rc::Err::Ok));
    auto w = spec_blob_of(4);
    CHECK_EQ(int(s.put_spec(none, w)), int(rc::Err::Invalid));                       // no identity
    CHECK_EQ(int(s.put_spec(c, std::span<const std::uint8_t>(w).first(w.size() - 1))), int(rc::Err::Invalid));
    w[0] = 99;                                                                       // an unknown end
    CHECK_EQ(int(s.put_spec(c, w)), int(rc::Err::Invalid));
    CHECK_EQ(s.has_spec(c.card_no), false);
}

// Only the kMaxSpecCards newest cards keep the section; the card itself stays.
static void test_spec_section_capped() {
    Vol v;
    Store& s = *v.s;
    const unsigned n = rc::kMaxSpecCards + 3;
    for (unsigned i = 1; i <= n; ++i) {
        rc::Card c = card(0x7300 + i);
        CHECK_EQ(int(s.put_spec(c, spec_blob_of(i))), int(rc::Err::Ok));
    }
    v.reboot();
    unsigned have = 0;
    for (unsigned i = 1; i <= n; ++i) {
        rc::Card g;
        CHECK_EQ(v.s->get(uint16_t(i), g), true);
        const bool h = v.s->has_spec(uint16_t(i));
        have += h;
        CHECK_EQ(h, i > 3);   // the three oldest lost it
    }
    CHECK_EQ(have, rc::kMaxSpecCards);
}

// A card pushed out by the card cap takes its section along.
static void test_spec_section_goes_with_an_evicted_card() {
    Vol v;
    Store& s = *v.s;
    rc::Card first = card(0x7400);
    CHECK_EQ(int(s.put_spec(first, spec_blob_of(5))), int(rc::Err::Ok));
    for (unsigned i = 1; i <= rc::kMaxCards; ++i) {
        rc::Card c = card(0x7400 + i);
        CHECK_EQ(int(s.put(c)), int(rc::Err::Ok));
    }
    v.reboot();
    rc::Card g;
    CHECK_EQ(v.s->find(0x7400, g), false);
    std::array<std::uint8_t, rc::kMaxSpecStore> buf{};
    std::size_t n = 0;
    CHECK_EQ(int(v.s->db().get(uint16_t(1 | rc::kSpecKeyBit), buf, n, work())), int(packstore::Err::NotFound));
}

// A power cut at any program or erase of a section write leaves the old section or the new one, never a mix or a lost card.
static void test_spec_section_power_cut() {
    int total = 1;
    for (int cut = 0; cut < total + 1; ++cut) {
        Vol v;
        rc::Card c = card(0x7501), seed = card(0x7501);
        v.s->put(c);
        v.s->put_spec(seed, spec_blob_of(6));
        v.disk.cut_after(cut);
        v.s->put_spec(seed, spec_blob_of(7));
        if (!v.disk.dead()) total = cut;   // the sweep passed the end of the write
        v.disk.revive();
        v.reboot();
        rc::Card g;
        CHECK_EQ(v.s->find(0x7501, g), true);
        CHECK_EQ(v.s->has_spec(g.card_no), true);
        CHECK_EQ(spec_is(*v.s, g.card_no, 6) || spec_is(*v.s, g.card_no, 7), true);
    }
}

// The newest section is the one stored last: it survives a reboot, the cap and the removal of a newer card's section.
static void test_last_spec_follows_the_newest_section() {
    Vol v;
    Store& s = *v.s;
    CHECK_EQ(unsigned(s.last_spec()), 0u);   // no section yet
    rc::Card a = card(0x7601), b = card(0x7602), c = card(0x7603);
    CHECK_EQ(int(s.put_spec(a, spec_blob_of(1))), int(rc::Err::Ok));
    CHECK_EQ(unsigned(s.last_spec()), unsigned(a.card_no));
    CHECK_EQ(int(s.put_spec(b, spec_blob_of(2))), int(rc::Err::Ok));
    CHECK_EQ(unsigned(s.last_spec()), unsigned(b.card_no));
    CHECK_EQ(int(s.put_spec(a, spec_blob_of(3))), int(rc::Err::Ok));   // a re-run of the older card is the newest again
    CHECK_EQ(unsigned(s.last_spec()), unsigned(a.card_no));
    v.reboot();
    CHECK_EQ(unsigned(v.s->last_spec()), unsigned(a.card_no));   // the number is in the section: no RAM state needed
    CHECK_EQ(int(v.s->put_spec(c, spec_blob_of(4))), int(rc::Err::Ok));
    v.reboot();
    CHECK_EQ(unsigned(v.s->last_spec()), unsigned(c.card_no));
    CHECK_EQ(int(v.s->remove(c.card_no)), int(rc::Err::Ok));   // its section goes: the next newest answers
    CHECK_EQ(unsigned(v.s->last_spec()), unsigned(a.card_no));
    v.reboot();
    CHECK_EQ(unsigned(v.s->last_spec()), unsigned(a.card_no));
}

// The cap on sections never takes the one just stored, even for the oldest card.
static void test_spec_cap_keeps_the_newest() {
    Vol v;
    Store& s = *v.s;
    std::array<rc::Card, rc::kMaxSpecCards + 2> cs;
    for (unsigned i = 0; i < cs.size(); ++i) {
        cs[i] = card(0x7700 + i);
        CHECK_EQ(int(s.put_spec(cs[i], spec_blob_of(i + 1))), int(rc::Err::Ok));
    }
    // Re-run the oldest card with a section: eight others are newer, so one of them goes, not this one.
    CHECK_EQ(int(s.put_spec(cs[0], spec_blob_of(50))), int(rc::Err::Ok));
    CHECK_EQ(unsigned(s.last_spec()), unsigned(cs[0].card_no));
    v.reboot();
    CHECK_EQ(v.s->has_spec(cs[0].card_no), true);
    CHECK_EQ(spec_is(*v.s, cs[0].card_no, 50), true);
    CHECK_EQ(unsigned(v.s->last_spec()), unsigned(cs[0].card_no));
}

// A true fail count (over 255) rides in the section and reads back; an older v2 section reads with the byte only.
static void test_spec_true_fail_counts() {
    Vol v;
    std::array<pdspec::Agg, pdspec::kChecks> agg{};
    auto& g = agg[static_cast<std::size_t>(pdspec::Check::AcceptTime)];
    g.add(pdspec::Kind::Max, {900000, 0, 0, 25000, 1, 2});
    g.fails = 1234; g.n = 1300;
    specsec::ToolWire w{};
    specsec::ToolMeta m{};
    const std::size_t n = specsec::wire_from_aggs(w, agg, specsec::End::Done, 0, false, m);
    CHECK_COND(n > specsec::kToolWireV5);   // one long count: one pair more
    rc::Card c = card(0x7801);
    CHECK_EQ(int(v.s->put_spec(c, std::span<const std::uint8_t>(w).first(n))), int(rc::Err::Ok));
    v.reboot();
    std::array<std::uint8_t, rc::kMaxSpecStore> buf{};
    const auto b = v.s->spec_blob(c.card_no, buf);
    CHECK_EQ(b.size(), n);
    CHECK_EQ(specsec::get_fails(b.data(), b.size(), specsec::tool_index(pdspec::Check::AcceptTime)), 1234u);
    specsec::ToolResult back{};
    CHECK_COND(specsec::from_wire(b.data(), b.size(), back));
    CHECK_EQ(int(back.cells[specsec::tool_index(pdspec::Check::AcceptTime)].fails), 255);   // the cell saturates; the tail has the rest
    // An older v2 section (no tail) still stores, reads and shows the byte.
    std::array<std::uint8_t, specsec::kToolWireV2> v2{};
    std::memcpy(v2.data(), w.data(), v2.size());
    v2[specsec::kToolWireV2 - specsec::kToolTrailer] = 2;
    CHECK_EQ(int(v.s->put_spec(c, v2)), int(rc::Err::Ok));
    const auto b2 = v.s->spec_blob(c.card_no, buf);
    CHECK_EQ(b2.size(), v2.size());
    CHECK_EQ(specsec::get_fails(b2.data(), b2.size(), specsec::tool_index(pdspec::Check::AcceptTime)), 1234u & 255u);   // the byte only (a v2 writer saturated it)
    CHECK_EQ(unsigned(v.s->last_spec()), unsigned(c.card_no));   // an unnumbered section still counts as the newest after a re-read
    v.reboot();
    CHECK_EQ(unsigned(v.s->last_spec()), unsigned(c.card_no));
}

// ---- lists of one charger (k2/chargertest/list_tag.hpp) ----
static rc::ListTag lt(unsigned w, std::uint8_t cls = 0, unsigned ma = 3000) {
    pd::Pdo p[2];
    p[0].raw = 100u << 10 | 300u;
    p[1].raw = ((5000u + w * 100) / 50) << 10 | ma / 10;   // the voltage follows the power: each W is its own list
    p[1].max_mw = w * 1000u;
    return rc::make_list({p, 2}, 2, cls);
}
// A run of charger `sid` that saw list `t`: the fingerprint follows the raw list (`raw_ma` stands for the cable's current), the identity brings the list.
static rc::Card tcard(uint32_t sid, const rc::ListTag& t, uint32_t fp, int pass = 1) {
    rc::Card c = card(fp, pass);
    c.id.sid = sid; c.id.list = &t;
    return c;
}
static std::vector<std::uint16_t> nums(Store& s) {
    std::array<std::uint16_t, rc::kMaxCards + 2> b;
    return {b.begin(), b.begin() + s.numbers(b)};
}
static std::vector<std::uint16_t> alln(Store& s) {
    std::array<std::uint16_t, rc::kMaxCards + 2> b;
    return {b.begin(), b.begin() + s.all_numbers(b)};
}
static unsigned side_keys(Store& s) {
    unsigned n = 0;
    s.db().each(work().first(packstore::kWork), [&n](std::uint16_t key, std::span<const std::uint8_t>) { n += (key & 0xC000u) == 0xC000u; return true; });
    return n;
}

// PD Spec on a charger with a tested card: a START of several runs (Identity::own_list) puts each list on the card of its own list and keeps
// the run file there, though only the first card has a charger test; without own_list every list joins the tested card.
static void test_own_list_runs_keep_their_own_cards() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card ct = tcard(7, a, 0x100);
    CHECK_EQ(int(s.put(ct)), 0);
    s.flush_tag();
    for (int own = 0; own < 2; own++) {
        rc::Card r1 = tcard(7, a, 0x100), r2 = tcard(7, b, 0x200);
        r1.id.own_list = r2.id.own_list = own != 0;
        bool wrote = false;
        CHECK_EQ(int(s.spec_card(r1, wrote)), 0);
        auto sb1 = spec_blob_of(1);
        CHECK_EQ(int(s.spec_section(r1.card_no, blob_fill, &sb1)), 0);
        RunBytes ra = run_of(1, 900);
        CHECK_EQ(int(put_run(s, r1.card_no, ra)), 0);
        CHECK_EQ(r1.card_no, ct.card_no);                      // list A is the charger test's own card either way
        CHECK_EQ(int(s.spec_card(r2, wrote)), 0);
        if (own == 0) { CHECK_EQ(r2.card_no, ct.card_no); break; }   // the old rule: list B joins it (and would replace list A's run)
        CHECK_EQ(r2.card_no != ct.card_no, true);              // list B: a card of its own
        auto sb2 = spec_blob_of(2);
        CHECK_EQ(int(s.spec_section(r2.card_no, blob_fill, &sb2)), 0);
        RunBytes rb = run_of(2, 1100);
        CHECK_EQ(int(put_run(s, r2.card_no, rb)), 0);          // no charger test on it, the run file stays
        CHECK_EQ(run_is(s, r1.card_no, ra), true);
        CHECK_EQ(run_is(s, r2.card_no, rb), true);
        v.reboot();
        CHECK_EQ(run_is(*v.s, r1.card_no, ra), true);
        CHECK_EQ(run_is(*v.s, r2.card_no, rb), true);
    }
}

// PD Spec's START of several runs on an empty store (no charger test card, a wiped K2): the first run makes a card, the second (another
// list, or the same list behind another cable class) must get a card of its own, not replace the first. It used to join the first as a
// "scan of a charger only PD Spec has saved" (find_entry's lead rule), which put() applies to the section's seed card.
static void test_own_list_runs_without_a_tested_card() {
    for (int shape = 0; shape < 2; shape++) {   // 0: the same list behind the EPR cable class; 1: another list
        Vol v; Store& s = *v.s;
        const auto a = lt(65), b = shape ? lt(45) : lt(65, rc::kClsFiveA);
        const auto seed = [](const rc::ListTag& t, std::uint32_t fp) {   // PD Spec's seed card: an identity and a list, no charger test results
            rc::Card c{};
            c.id.fp = fp; c.id.vid = 0x2717; c.id.pid = 1; c.id.sid = 7; c.id.list = &t; c.id.own_list = true; c.num_pdos = 3;
            return c;
        };
        rc::Card r1 = seed(a, 0x100), r2 = seed(b, shape ? 0x200 : 0x100);
        bool wrote = false;
        CHECK_EQ(int(s.spec_card(r1, wrote)), 0);
        auto sb1 = spec_blob_of(1);
        CHECK_EQ(int(s.spec_section(r1.card_no, blob_fill, &sb1)), 0);
        RunBytes ra = run_of(1, 900);
        CHECK_EQ(int(put_run(s, r1.card_no, ra)), 0);
        s.flush_tag();
        CHECK_EQ(int(s.spec_card(r2, wrote)), 0);
        CHECK_EQ(r2.card_no != r1.card_no, true);              // its own card
        auto sb2 = spec_blob_of(2);
        CHECK_EQ(int(s.spec_section(r2.card_no, blob_fill, &sb2)), 0);
        RunBytes rb = run_of(2, 1100);
        CHECK_EQ(int(put_run(s, r2.card_no, rb)), 0);
        CHECK_EQ(run_is(s, r1.card_no, ra), true);             // the first run is still there
        CHECK_EQ(run_is(s, r2.card_no, rb), true);
        CHECK_EQ(alln(s).size(), 2u); CHECK_EQ(nums(s).size(), 1u);
    }
}

// The Library's rows: each charger's lead, then its other lists newest first, chargers in numbers() order; multi marks the multi-list rows.
static void test_numbers_with_lists_rows() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45), c3 = lt(30), d = lt(20);
    rc::Card ca = tcard(7, a, 0x100), cb = tcard(7, b, 0x200), cc = tcard(7, c3, 0x300), cx = tcard(9, d, 0x400), cy = card(0x500);
    CHECK_EQ(int(s.put(ca)), 0); CHECK_EQ(int(s.put(cb)), 0); CHECK_EQ(int(s.put(cx)), 0); CHECK_EQ(int(s.put(cc)), 0); CHECK_EQ(int(s.put(cy)), 0);
    std::array<std::uint16_t, rc::kMaxCards> rows;
    std::uint64_t multi = 7;
    const std::size_t n = s.numbers_with_lists(rows, &multi);
    CHECK_EQ(n, 5u); CHECK_EQ(n, s.count());                       // every entry is a row
    std::vector<std::uint16_t> got(rows.begin(), rows.begin() + n);
    const auto leads = nums(s);
    CHECK_EQ(leads.size(), 3u);
    CHECK_EQ(got[0], 5);                                            // the card with no id: the newest group
    CHECK_EQ(got[1], 1); CHECK_EQ(got[2], 4); CHECK_EQ(got[3], 2);  // charger 7: its lead (65 W), then the other lists newest first
    CHECK_EQ(got[4], 3);                                            // charger 9
    CHECK_EQ(multi, std::uint64_t(0x0E));                           // rows 1..3 are the three-list charger's
    CHECK_EQ(s.numbers_with_lists(std::span<std::uint16_t>(rows).first(2), nullptr), 2u);   // a short buffer stops mid-group, no overrun
    CHECK_EQ(s.numbers_with_lists(rows, nullptr), 5u);              // multi is optional
}

static void test_lists_of_one_charger_are_one_card() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45), c3 = lt(30);
    rc::Card ca = tcard(7, a, 0x100), cb = tcard(7, b, 0x200), cc = tcard(7, c3, 0x300);
    CHECK_EQ(int(s.put(ca)), 0); CHECK_EQ(ca.card_no, 1);
    CHECK_EQ(int(s.put(cb)), 0); CHECK_EQ(cb.card_no, 2);       // another list: its own entry
    CHECK_EQ(nums(s).size(), 1u); CHECK_EQ(nums(s)[0], 1);      // one row, the list with the most power leads
    CHECK_EQ(alln(s).size(), 2u); CHECK_EQ(s.count(), 2u);
    rc::Card g;
    CHECK_EQ(s.get(2, g), 1); CHECK_EQ(s.find(0x200, g), 1);    // per entry
    CHECK_EQ(all(s).size(), 1u);
    // a repeat of list b stays one entry and counts a run
    rc::Card cb2 = tcard(7, b, 0x200, 2);
    CHECK_EQ(int(s.put(cb2)), 0); CHECK_EQ(cb2.card_no, 2); CHECK_EQ(cb2.runs, 2);
    CHECK_EQ(alln(s).size(), 2u);
    // the lead is the list with the most power, whatever was saved last
    CHECK_EQ(nums(s)[0], 1);
    CHECK_EQ(int(s.put(cc)), 0);
    CHECK_EQ(nums(s).size(), 1u); CHECK_EQ(alln(s).size(), 3u);
    std::array<std::uint16_t, 4> gn;
    CHECK_EQ(s.group(3, gn), 3u);
    CHECK_EQ(gn[0], 3); CHECK_EQ(gn[1], 2); CHECK_EQ(gn[2], 1);   // newest first
    // it all survives a reboot (the idle poll's flush of the last tag)
    CHECK_EQ(s.tag_pending(), 1);
    CHECK_EQ(int(s.flush_tag()), 0); CHECK_EQ(s.tag_pending(), 0);
    v.reboot();
    CHECK_EQ(nums(v.s.operator*()).size(), 1u); CHECK_EQ(alln(*v.s).size(), 3u);
    std::uint32_t sid = 0; rc::ListTag t;
    CHECK_EQ(v.s->list_of(2, sid, t), 1); CHECK_EQ(sid, 7u); CHECK_EQ(t.w, 45); CHECK_EQ(t.same_list(b), 1);
}

static void test_a_cable_alone_is_the_same_entry_a_class_is_not() {
    Vol v; Store& s = *v.s;
    const auto plain = lt(65, 0, 3000), plain_hi = lt(65, 0, 3250), five = lt(100, rc::kClsFiveA, 5000), xi = lt(100, rc::kClsXiaomi, 3000);
    rc::Card a = tcard(9, plain, 0x100); CHECK_EQ(int(s.put(a)), 0);
    rc::Card b = tcard(9, plain_hi, 0x101); CHECK_EQ(int(s.put(b)), 0);   // the raw list moved with the cable (3.25 A): the same entry
    CHECK_EQ(b.card_no, a.card_no); CHECK_EQ(alln(s).size(), 1u);
    rc::Card c = tcard(9, five, 0x102); CHECK_EQ(int(s.put(c)), 0);       // a 5 A cable: its own entry
    CHECK_EQ(c.card_no, 2u); CHECK_EQ(alln(s).size(), 2u);
    rc::Card d = tcard(9, xi, 0x102); CHECK_EQ(int(s.put(d)), 0);          // the same raw list behind another class: a third entry, its fingerprint salted
    CHECK_EQ(d.card_no, 3u); CHECK_EQ(alln(s).size(), 3u); CHECK_COND(d.id.fp != 0x102u);
    rc::Card g;
    CHECK_EQ(s.get(3, g), 1); CHECK_EQ(g.id.fp == d.id.fp, 1);
    rc::Card d2 = tcard(9, xi, 0x102); CHECK_EQ(int(s.put(d2)), 0);        // and runs again into it
    CHECK_EQ(d2.card_no, 3u); CHECK_EQ(alln(s).size(), 3u);
    CHECK_EQ(nums(s).size(), 1u); CHECK_EQ(nums(s)[0], 2);                // the lead: the most power, then the 5 A / EPR entry (the judged state) over the newer Xiaomi one
    rc::ListTag last;
    CHECK_EQ(s.last_list(9, rc::kClsFiveA, last), 1); CHECK_EQ(last.cls, rc::kClsFiveA);
    CHECK_EQ(s.last_list(9, rc::kClsPlain, last), 1); CHECK_EQ(last.cls, rc::kClsFiveA);   // plain and 5 A are one lane: the newest of the two
    CHECK_EQ(s.last_list(9, rc::kClsXiaomi, last), 1); CHECK_EQ(last.cls, rc::kClsXiaomi);
    CHECK_EQ(s.last_list(9, rc::kClsOnePlus, last), 1); CHECK_EQ(last.cls, rc::kClsFiveA);   // an OEM lane with no list of its own falls back to the plain one
    CHECK_EQ(s.last_list(8, rc::kClsFiveA, last), 0);
    // The Lenovo lane: compared against the plain one until it has a list of its own, then only against its own.
    CHECK_EQ(s.last_list(9, rc::kClsLenovo, last), 1); CHECK_EQ(last.cls, rc::kClsFiveA);
    const auto lenovo = lt(135, rc::kClsLenovo, 5000);   // the card points at its list
    rc::Card le = tcard(9, lenovo, 0x103); CHECK_EQ(int(s.put(le)), 0);
    CHECK_EQ(s.last_list(9, rc::kClsLenovo, last), 1); CHECK_EQ(last.cls, rc::kClsLenovo);
    CHECK_EQ(s.last_list(9, rc::kClsFiveA, last), 1); CHECK_EQ(last.cls, rc::kClsFiveA);
}

// A card saved with a real 5 A Xiaomi cable before such a cable had its own lane (class 5 A): the next run warns of nothing (the
// lane falls back to the plain one), saves one more entry beside it, and the old card still leads.
static void test_a_five_a_card_meets_the_maker_lane() {
    Vol v; Store& s = *v.s;
    const auto five = lt(65, rc::kClsFiveA, 3000), xi = lt(65, rc::kClsXiaomi, 3000);
    rc::Card old = tcard(9, five, 0x100); CHECK_EQ(int(s.put(old)), 0);
    rc::ListTag last; rc::ListWarn w;
    CHECK_EQ(s.last_list(9, rc::kClsXiaomi, last), 1);
    CHECK_EQ(rc::make_warn(last, xi, w), false);
    rc::Card now = tcard(9, xi, 0x100); CHECK_EQ(int(s.put(now)), 0);
    CHECK_EQ(now.card_no, 2u); CHECK_EQ(alln(s).size(), 2u);
    CHECK_EQ(nums(s).size(), 1u); CHECK_EQ(nums(s)[0], 1u);
}

static void test_fourth_list_drops_the_oldest_but_not_the_lead() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45), c3 = lt(30), d = lt(20);
    rc::Card ca = tcard(5, a, 0x100), cb = tcard(5, b, 0x200), cc = tcard(5, c3, 0x300), cd = tcard(5, d, 0x400);
    s.put(ca); s.put(cb); s.put(cc); s.flush_tag();
    CHECK_EQ(side_keys(s), 3u);
    CHECK_EQ(int(s.put(cd)), 0);
    CHECK_EQ(alln(s).size(), 4u);                // the cap waits for the flush
    CHECK_EQ(int(s.flush_tag()), 0);
    CHECK_EQ(alln(s).size(), 3u); CHECK_EQ(side_keys(s), 3u);
    rc::Card g;
    CHECK_EQ(s.get(ca.card_no, g), 1);         // the lead is the oldest and stays
    CHECK_EQ(s.get(cb.card_no, g), 0);         // the oldest of the rest goes
    CHECK_EQ(s.get(cc.card_no, g), 1); CHECK_EQ(s.get(cd.card_no, g), 1);
    CHECK_EQ(nums(s)[0], ca.card_no);
    v.reboot();
    CHECK_EQ(alln(*v.s).size(), 3u); CHECK_EQ(side_keys(*v.s), 3u);
}

static void test_older_cards_are_adopted_not_doubled() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card la = card(0x100), lb = card(0x200);       // two cards of one charger from before lists existed
    la.id.vid = lb.id.vid = 0x2B01;
    s.put(la); s.put(lb);
    CHECK_EQ(nums(s).size(), 2u);
    rc::Card ra = tcard(3, a, 0x100, 2); CHECK_EQ(int(s.put(ra)), 0);
    CHECK_EQ(ra.card_no, la.card_no); CHECK_EQ(alln(s).size(), 2u);   // found by its fingerprint, now tagged
    CHECK_EQ(nums(s).size(), 2u);                                       // the other still stands alone
    rc::Card rb = tcard(3, b, 0x200, 2); CHECK_EQ(int(s.put(rb)), 0);
    CHECK_EQ(rb.card_no, lb.card_no);
    CHECK_EQ(nums(s).size(), 1u); CHECK_EQ(alln(s).size(), 2u);         // one card, two lists
    std::uint32_t sid; rc::ListTag t;
    CHECK_EQ(s.list_of(lb.card_no, sid, t), 1); CHECK_EQ(sid, 3u);
    // a run without an identity still finds its card by the fingerprint, and the tag stays
    rc::Card plain = card(0x200, 3); CHECK_EQ(int(s.put(plain)), 0);
    CHECK_EQ(plain.card_no, lb.card_no); CHECK_EQ(s.list_of(lb.card_no, sid, t), 1);
}

static void test_a_card_without_a_sidecar_is_a_card_of_its_own() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card ca = tcard(4, a, 0x100), cb = tcard(4, b, 0x200);
    s.put(ca); s.put(cb); s.flush_tag();
    CHECK_EQ(nums(s).size(), 1u);
    CHECK_EQ(int(s.db().remove(std::uint16_t(cb.card_no | rc::kSideKeyBit), work().first(packstore::kWork))), 0);
    v.reboot();
    CHECK_EQ(nums(*v.s).size(), 2u); CHECK_EQ(alln(*v.s).size(), 2u);
    std::uint32_t sid; rc::ListTag t;
    CHECK_EQ(v.s->list_of(cb.card_no, sid, t), 0);
    // the next run of its list adopts it again
    rc::Card again = tcard(4, b, 0x200); CHECK_EQ(int(v.s->put(again)), 0);
    CHECK_EQ(again.card_no, cb.card_no); CHECK_EQ(nums(*v.s).size(), 1u);
}

static void test_a_sidecar_left_by_a_cut_never_tags_another_card() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card ca = tcard(4, a, 0x100), cb = tcard(4, b, 0x200);
    s.put(ca); s.put(cb);
    // power fails after the card of entry 2 went and before its sidecar: the number is free again
    CHECK_EQ(int(s.db().remove(cb.card_no, work().first(packstore::kWork))), 0);
    v.reboot();
    CHECK_EQ(alln(*v.s).size(), 1u);
    rc::Card other = card(0x900); CHECK_EQ(int(v.s->put(other)), 0);
    CHECK_EQ(other.card_no, cb.card_no);          // the number comes back
    v.reboot();
    std::uint32_t sid; rc::ListTag t;
    CHECK_EQ(v.s->list_of(other.card_no, sid, t), 0);
    CHECK_EQ(nums(*v.s).size(), 2u);
}

static void test_rename_takes_the_whole_group_remove_one_list() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card ca = tcard(6, a, 0x100), cb = tcard(6, b, 0x200), other = card(0x700);
    s.put(ca); s.put(cb); s.put(other);
    CHECK_EQ(int(s.rename(ca.card_no, "Bench brick")), 0);
    rc::Card g;
    CHECK_EQ(s.get(cb.card_no, g), 1); CHECK_STR(g.name, "Bench brick");
    // a new list of the charger takes the name too
    const auto c3 = lt(30);
    rc::Card cc = tcard(6, c3, 0x300); s.put(cc);
    CHECK_EQ(s.get(cc.card_no, g), 1); CHECK_STR(g.name, "Bench brick");
    s.flush_tag();
    CHECK_EQ(side_keys(s), 3u);
    CHECK_EQ(int(s.remove(cb.card_no)), 0);        // one list: its card and sidecar, the charger stays
    CHECK_EQ(alln(s).size(), 3u); CHECK_EQ(side_keys(s), 2u); CHECK_EQ(nums(s).size(), 2u);
    CHECK_EQ(s.get(cb.card_no, g), 0); CHECK_EQ(s.get(ca.card_no, g), 1); CHECK_EQ(s.get(cc.card_no, g), 1);
    CHECK_EQ(int(s.remove(ca.card_no)), 0);        // the lead goes: the next list leads
    CHECK_EQ(nums(s).size(), 2u); CHECK_COND(nums(s)[0] == cc.card_no || nums(s)[1] == cc.card_no);
    v.reboot();
    CHECK_EQ(alln(*v.s).size(), 2u); CHECK_EQ(side_keys(*v.s), 1u);
    CHECK_EQ(int(v.s->remove(cc.card_no)), 0);     // the last list: the charger is gone
    CHECK_EQ(alln(*v.s).size(), 1u); CHECK_EQ(side_keys(*v.s), 0u);
    CHECK_EQ(v.s->get(other.card_no, g), 1);
    CHECK_EQ(int(v.s->remove(999)), int(rc::Err::NotFound));
}

static void test_the_group_moves_up_with_its_newest_save() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card ca = tcard(2, a, 0x100), cb = tcard(2, b, 0x200), lone = card(0x500);
    s.put(ca); s.put(cb); s.put(lone);
    CHECK_EQ(nums(s)[0], lone.card_no);
    rc::Card cb2 = tcard(2, b, 0x200, 2); s.put(cb2);       // the group's second list runs again: the group is the newest
    CHECK_EQ(nums(s)[0], ca.card_no); CHECK_EQ(nums(s)[1], lone.card_no); CHECK_EQ(nums(s).size(), 2u);
}

// The row of a charger shows its lead: the list with the most power, with its own auto name ("Brick 65W"), whichever list ran last.
static void test_the_row_wears_the_leads_name() {
    Vol v; Store& s = *v.s;
    const auto a = lt(45), b = lt(65);
    rc::Card ca = tcard(4, a, 0x100), cb = tcard(4, b, 0x200);
    ca.id.pdp_w = 45; rc::set_auto_name(ca, "Brick");
    cb.id.pdp_w = 65; rc::set_auto_name(cb, "Brick");
    s.put(ca);
    rc::Card g;
    CHECK_EQ(all(s).size(), 1u); CHECK_STR(all(s)[0].name, "Brick 45W");
    s.put(cb);
    CHECK_EQ(all(s).size(), 1u); CHECK_STR(all(s)[0].name, "Brick 65W");   // the 65 W list now leads the row
    rc::Card ca2 = tcard(4, a, 0x100, 2);                                    // the 45 W list runs again: the row keeps the 65 W name
    ca2.id.pdp_w = 45; rc::set_auto_name(ca2, "Brick");
    s.put(ca2);
    CHECK_EQ(all(s).size(), 1u); CHECK_STR(all(s)[0].name, "Brick 65W");
    CHECK_EQ(all(s)[0].card_no, cb.card_no);
}

static void test_spec_sections_follow_their_list() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45), c3 = lt(30);
    rc::Card ca = tcard(8, a, 0x100); s.put(ca);
    const auto w = spec_blob_of(1);
    rc::Card sb = tcard(8, b, 0x200); sb.group = {};
    CHECK_EQ(int(s.put_spec(sb, w)), 0);        // another list of the charger: its card (the charger test's), not a new entry (user 2026-12-13)
    CHECK_EQ(sb.card_no, ca.card_no);
    CHECK_EQ(s.has_spec(ca.card_no), 1);
    CHECK_EQ(alln(s).size(), 1u);
    s.flush_tag();
    std::uint32_t sid; rc::ListTag t;
    CHECK_EQ(s.list_of(ca.card_no, sid, t), 1); CHECK_EQ(t.same_list(a), 1);   // the card keeps the charger test's list
    // an older card (no sidecar) of a charger with no card yet is tagged by its section run
    rc::Card old = card(0x300); s.put(old);
    rc::Card so = tcard(9, c3, 0x300); so.group = {};
    CHECK_EQ(int(s.put_spec(so, w)), 0);
    CHECK_EQ(so.card_no, old.card_no);
    s.flush_tag();
    CHECK_EQ(s.list_of(old.card_no, sid, t), 1); CHECK_EQ(sid, 9u);
    CHECK_EQ(nums(s).size(), 2u);
}

static void test_staged_list_is_tagged_when_it_merges() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card ca = tcard(1, a, 0x100); s.put(ca);
    rc::Card cb = tcard(1, b, 0x200), prev; bool had = false;
    CHECK_EQ(int(s.stage(cb, prev, had)), 0);
    CHECK_EQ(s.staged(), 1); CHECK_EQ(side_keys(s), 1u);   // the run file only: no database write yet
    CHECK_EQ(int(s.merge()), 0);
    CHECK_EQ(side_keys(s), 1u); CHECK_EQ(nums(s).size(), 1u); CHECK_EQ(int(s.flush_tag()), 0); CHECK_EQ(side_keys(s), 2u); CHECK_EQ(alln(s).size(), 2u);
    v.reboot();
    CHECK_EQ(nums(*v.s).size(), 1u);
    // a cut between the staged card and its merge leaves an untagged card; its list adopts it on the next run
    const auto l30 = lt(30);   // named: the card keeps a pointer to its list
    rc::Card cc = tcard(1, l30, 0x300);
    CHECK_EQ(int(v.s->stage(cc, prev, had)), 0);
    v.reboot();
    CHECK_EQ(int(v.s->merge()), 0);
    CHECK_EQ(alln(*v.s).size(), 3u); CHECK_EQ(nums(*v.s).size(), 2u);
    rc::Card cc2 = tcard(1, l30, 0x300); CHECK_EQ(int(v.s->put(cc2)), 0);
    CHECK_EQ(cc2.card_no, cc.card_no); CHECK_EQ(nums(*v.s).size(), 1u);
}

// A save writes its card file only; the sidecar follows from the idle poll. Meanwhile the index and the lists already see the tag, and a
// cut between the two leaves an untagged lead that the next run of its list adopts.
static void test_the_tag_is_written_later() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card ca = tcard(4, a, 0x100), cb = tcard(4, b, 0x200);
    CHECK_EQ(int(s.put(ca)), 0); CHECK_EQ(s.tag_pending(), 1);
    CHECK_EQ(side_keys(s), 0u);                        // card only
    std::uint32_t sid = 0; rc::ListTag t;
    CHECK_EQ(s.list_of(ca.card_no, sid, t), 1); CHECK_EQ(sid, 4u); CHECK_EQ(t.same_list(a), 1);   // served from the staged tag
    CHECK_EQ(s.last_list(4, rc::kClsPlain, t), 1); CHECK_EQ(t.w, 65);
    CHECK_EQ(int(s.flush_tag()), 0); CHECK_EQ(s.tag_pending(), 0); CHECK_EQ(side_keys(s), 1u);
    CHECK_EQ(int(s.flush_tag()), 0); CHECK_EQ(side_keys(s), 1u);   // nothing staged: no write
    // the next save flushes the earlier tag first
    CHECK_EQ(int(s.put(cb)), 0); CHECK_EQ(side_keys(s), 1u);
    const auto l30 = lt(30);   // named: the card keeps a pointer to its list
    rc::Card cc = tcard(4, l30, 0x300);
    CHECK_EQ(int(s.put(cc)), 0); CHECK_EQ(side_keys(s), 2u);       // cb's tag went with cc's save
    // power fails before cc's tag: an untagged card, not a lost charger
    v.reboot();
    CHECK_EQ(alln(*v.s).size(), 3u); CHECK_EQ(nums(*v.s).size(), 2u);
    CHECK_EQ(v.s->list_of(cc.card_no, sid, t), 0);
    rc::Card cc2 = tcard(4, l30, 0x300); CHECK_EQ(int(v.s->put(cc2)), 0);
    CHECK_EQ(cc2.card_no, cc.card_no); CHECK_EQ(int(v.s->flush_tag()), 0);
    CHECK_EQ(nums(*v.s).size(), 1u); CHECK_EQ(side_keys(*v.s), 3u);
    // a pending tag is dropped with its card
    const auto l20 = lt(20);   // named: the card keeps a pointer to its list
    rc::Card cd = tcard(5, l20, 0x400); CHECK_EQ(int(v.s->put(cd)), 0);
    CHECK_EQ(int(v.s->remove(cd.card_no)), 0); CHECK_EQ(v.s->tag_pending(), 0); CHECK_EQ(side_keys(*v.s), 3u);
}

// The charger test's provenance (provenance.hpp) rides on the list sidecar: written with it, rewritten by every run (a repeat of the same
// list too), kept by a save that brings none, and on a sidecar of its own for a charger with no stable id (which stays untagged).
using Prov = std::array<std::uint8_t, rc::kSideProv>;
static Prov pbytes(std::uint8_t tag) { Prov p{}; p[0] = 1; p[1] = 3; p[2] = 1; p[5] = tag; return p; }
static Prov prov_of(Store& s, std::uint16_t no) { Prov p{}; if (!s.prov_of(no, p)) p.fill(0xEE); return p; }
static void test_provenance_rides_the_sidecar() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65);
    const Prov p1 = pbytes(1), p2 = pbytes(2), none = [] { Prov p; p.fill(0xEE); return p; }();
    rc::Card prev; bool had = false;
    rc::Card c = tcard(4, a, 0x100);
    CHECK_EQ(int(s.put(c, prev, had, {}, {}, p1)), 0);
    CHECK_EQ(prov_of(s, c.card_no) == p1, 1);                  // pending: served from RAM
    CHECK_EQ(int(s.flush_tag()), 0); v.reboot();
    CHECK_EQ(prov_of(*v.s, c.card_no) == p1, 1);
    // a repeat of the same list (folded into the card) still writes its own
    rc::Card c2 = tcard(4, a, 0x100);
    CHECK_EQ(int(v.s->put(c2, prev, had, {}, {}, p2)), 0); CHECK_EQ(c2.card_no, c.card_no); CHECK_EQ(c2.times, 2);
    CHECK_EQ(v.s->tag_pending(), 1); CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(prov_of(*v.s, c.card_no) == p2, 1);
    std::uint32_t sid = 0; rc::ListTag t;
    CHECK_EQ(v.s->list_of(c.card_no, sid, t), 1); CHECK_EQ(sid, 4u); CHECK_EQ(t.same_list(a), 1);
    // a run whose id was not read: the stored list stays, the provenance is the new one
    rc::Card c3 = card(0x100);
    CHECK_EQ(int(v.s->put(c3, prev, had, {}, {}, p1)), 0); CHECK_EQ(c3.card_no, c.card_no);
    CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(prov_of(*v.s, c.card_no) == p1, 1);
    CHECK_EQ(v.s->list_of(c.card_no, sid, t), 1); CHECK_EQ(sid, 4u);
    // no stable id at all: a provenance-only sidecar; the card stays untagged and is its own lead
    rc::Card d = card(0x900);
    CHECK_EQ(int(v.s->put(d, prev, had, {}, {}, p2)), 0);
    CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(prov_of(*v.s, d.card_no) == p2, 1);
    CHECK_EQ(v.s->list_of(d.card_no, sid, t), 0);
    CHECK_EQ(nums(*v.s).size(), 2u);
    // a later save that brings an id but no provenance (a PD Spec section) tags the card and keeps its provenance
    rc::Card seed = tcard(9, a, 0x900);
    std::array<std::uint8_t, specsec::kToolWireBytes> w{};
    std::array<pdspec::Agg, pdspec::kChecks> agg{};
    const std::size_t wn = specsec::wire_from_aggs(w, agg, specsec::End::Done, 0, false);
    CHECK_EQ(int(v.s->put_spec(seed, std::span<const std::uint8_t>(w.data(), wn))), 0); CHECK_EQ(seed.card_no, d.card_no);
    CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(v.s->list_of(d.card_no, sid, t), 1); CHECK_EQ(sid, 9u);
    CHECK_EQ(prov_of(*v.s, d.card_no) == p2, 1);
    // a card saved without provenance (an older firmware's) has none
    rc::Card e = card(0xA00);
    CHECK_EQ(int(v.s->put(e)), 0); CHECK_EQ(int(v.s->flush_tag()), 0);
    CHECK_EQ(prov_of(*v.s, e.card_no) == none, 1);
}

// The charger's Discover Identity record (version 4 sidecar) rides behind the provenance: served pending from RAM, kept on flash, replaced by
// a re-run (any outcome, a NAK too), kept by a PD Spec save that brings none; a v3 card (provenance only) reads on without one.
using Tail = std::array<std::uint8_t, rc::kSideTail>;
using Ident = std::array<std::uint8_t, rc::kSideIdent>;
static Tail tail_of(std::uint8_t tag, k2::pd::IdOut out, std::uint32_t id_header) {
    Tail t{};
    const Prov p = pbytes(tag);
    std::copy(p.begin(), p.end(), t.begin());
    const std::uint32_t vdos[3] = {id_header, 0x1234u, 0x00020100u};
    rc::ident_encode(out, vdos, std::span<std::uint8_t, rc::kSideIdent>(t.data() + rc::kSideProv, rc::kSideIdent));
    return t;
}
static Ident ident_of(Store& s, std::uint16_t no) { Ident d{}; if (!s.ident_of(no, d)) d.fill(0xEE); return d; }
static Ident ident_part(const Tail& t) { Ident d{}; std::copy(t.begin() + rc::kSideProv, t.end(), d.begin()); return d; }
static void test_identity_rides_the_sidecar() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65);
    const Tail t1 = tail_of(1, k2::pd::IdOut::Ack, 0x40002717u), t2 = tail_of(2, k2::pd::IdOut::Nak, 0);
    const Ident none = [] { Ident d; d.fill(0xEE); return d; }();
    rc::Card prev; bool had = false;
    rc::Card c = tcard(4, a, 0x100);
    CHECK_EQ(int(s.put(c, prev, had, {}, {}, t1)), 0);
    CHECK_EQ(ident_of(s, c.card_no) == ident_part(t1), 1);       // pending: served from RAM
    CHECK_EQ(prov_of(s, c.card_no) == pbytes(1), 1);
    CHECK_EQ(int(s.flush_tag()), 0); v.reboot();
    CHECK_EQ(ident_of(*v.s, c.card_no) == ident_part(t1), 1);
    CHECK_EQ(prov_of(*v.s, c.card_no) == pbytes(1), 1);
    CHECK_EQ(ident_of(*v.s, c.card_no)[1], std::uint8_t(k2::pd::IdOut::Ack));
    CHECK_EQ(ident_of(*v.s, c.card_no)[2], 3);
    // a re-run replaces it, a NAK too
    rc::Card c2 = tcard(4, a, 0x100);
    CHECK_EQ(int(v.s->put(c2, prev, had, {}, {}, t2)), 0); CHECK_EQ(c2.card_no, c.card_no);
    CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(ident_of(*v.s, c.card_no) == ident_part(t2), 1);
    CHECK_EQ(ident_of(*v.s, c.card_no)[2], 0);                    // a NAK keeps no VDOs
    // a PD Spec save after it keeps the test's identity
    std::array<std::uint8_t, specsec::kToolWireBytes> w{};
    std::array<pdspec::Agg, pdspec::kChecks> agg{};
    const std::size_t wn = specsec::wire_from_aggs(w, agg, specsec::End::Done, 0, false);
    rc::Card seed = tcard(4, a, 0x100);
    CHECK_EQ(int(v.s->put_spec(seed, std::span<const std::uint8_t>(w.data(), wn))), 0); CHECK_EQ(seed.card_no, c.card_no);
    CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(ident_of(*v.s, c.card_no) == ident_part(t2), 1);
    CHECK_EQ(prov_of(*v.s, c.card_no) == pbytes(2), 1);
    // no stable id: the tail rides a sidecar of its own (sid 0), identity included
    rc::Card d = card(0x900);
    CHECK_EQ(int(v.s->put(d, prev, had, {}, {}, t1)), 0);
    CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(ident_of(*v.s, d.card_no) == ident_part(t1), 1);
    // a v3 card (provenance, no identity) reads its provenance and has no identity; a later v4 run adds one in place
    rc::Card e = card(0xA00);
    CHECK_EQ(int(v.s->put(e, prev, had, {}, {}, pbytes(3))), 0); CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(prov_of(*v.s, e.card_no) == pbytes(3), 1);
    CHECK_EQ(ident_of(*v.s, e.card_no) == none, 1);
    rc::Card e2 = card(0xA00);
    CHECK_EQ(int(v.s->put(e2, prev, had, {}, {}, t1)), 0); CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(ident_of(*v.s, e.card_no) == ident_part(t1), 1);
    // an older card with no sidecar at all has none
    rc::Card f = card(0xB00);
    CHECK_EQ(int(v.s->put(f)), 0); CHECK_EQ(int(v.s->flush_tag()), 0);
    CHECK_EQ(ident_of(*v.s, f.card_no) == none, 1);
}

static void test_cap_eviction_takes_the_sidecar() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card ca = tcard(1, a, 0x100), cb = tcard(1, b, 0x200);
    s.put(ca); s.put(cb);
    for (unsigned i = 0; i < rc::kMaxCards - 2; ++i) { rc::Card c = card(0x1000 + i); CHECK_EQ(int(s.put(c)), 0); }
    CHECK_EQ(s.count(), rc::kMaxCards);
    CHECK_EQ(side_keys(s), 2u);
    rc::Card more = card(0x9000); s.put(more);       // the oldest entry (the group's first list) goes with its sidecar
    CHECK_EQ(s.count(), rc::kMaxCards); CHECK_EQ(side_keys(s), 1u);
    v.reboot();
    CHECK_EQ(side_keys(*v.s), 1u); CHECK_EQ(v.s->count(), rc::kMaxCards);
}

static void test_runs_without_identity_stay_as_before() {
    Vol v; Store& s = *v.s;
    rc::Card a = card(0x100), b = card(0x200);       // no sid: one card per fingerprint, as ever
    s.put(a); s.put(b);
    CHECK_EQ(nums(s).size(), 2u); CHECK_EQ(side_keys(s), 0u);
    const auto t = lt(65);
    rc::Card c = card(0x300); c.id.list = &t;         // a list without an id is not a tag: an untagged sidecar keeps it
    s.put(c); CHECK_EQ(int(s.flush_tag()), 0);
    CHECK_EQ(nums(s).size(), 3u); CHECK_EQ(side_keys(s), 1u);
    CHECK_EQ(s.entry_for(a.id), a.card_no);
}

// A charger with no stable id (Baseus 140W: VID 0x2717, PID 0, no XID; K2 2026-12-08) still keeps its PDO list: the sidecar
// carries it with sid 0 (untagged, its own lead) and the run's provenance; a re-run replaces both.
static rc::ListTag nine(unsigned step_mv = 2000) {
    pd::Pdo p[9];
    for (unsigned i = 0; i < 9; ++i) { p[i].raw = ((5000u + i * step_mv) / 50u) << 10 | 500u; p[i].max_mw = (5000u + i * step_mv) * 5u; }
    return rc::make_list({p, 9}, 9, rc::kClsFiveA);
}
static void test_a_list_without_a_stable_id_is_kept() {
    Vol v; Store& s = *v.s;
    const auto l = nine(), l2 = nine(1000);
    const Prov p1 = pbytes(1), p2 = pbytes(2);
    rc::Card prev; bool had = false;
    rc::Card c = card(0x100); c.id.list = &l;   // no sid
    CHECK_EQ(int(s.put(c, prev, had, {}, {}, p1)), 0);
    std::uint32_t sid = 7; rc::ListTag t;
    CHECK_EQ(s.list_of(c.card_no, sid, t), 1); CHECK_EQ(sid, 0u); CHECK_EQ(unsigned(t.n), 9u);   // pending: from RAM
    CHECK_EQ(int(s.flush_tag()), 0); v.reboot();
    sid = 7; t = {};
    CHECK_EQ(v.s->list_of(c.card_no, sid, t), 1); CHECK_EQ(sid, 0u); CHECK_EQ(unsigned(t.n), 9u); CHECK_EQ(t.same_list(l), 1);
    CHECK_EQ(unsigned(t.cls), unsigned(rc::kClsFiveA));
    CHECK_EQ(prov_of(*v.s, c.card_no) == p1, 1);
    CHECK_EQ(nums(*v.s).size(), 1u);
    // a re-run with another list replaces the sidecar
    rc::Card c2 = card(0x100, 2); c2.id.list = &l2;
    CHECK_EQ(int(v.s->put(c2, prev, had, {}, {}, p2)), 0); CHECK_EQ(c2.card_no, c.card_no);
    CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(v.s->list_of(c.card_no, sid, t), 1); CHECK_EQ(t.same_list(l2), 1); CHECK_EQ(t.same_list(l), 0);
    CHECK_EQ(prov_of(*v.s, c.card_no) == p2, 1);
    CHECK_EQ(side_keys(*v.s), 1u);
    // a run that read no list keeps the stored one and takes its provenance
    rc::Card c3 = card(0x100, 3);
    CHECK_EQ(int(v.s->put(c3, prev, had, {}, {}, p1)), 0);
    CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(v.s->list_of(c.card_no, sid, t), 1); CHECK_EQ(t.same_list(l2), 1);
    CHECK_EQ(prov_of(*v.s, c.card_no) == p1, 1);
    // a stable id read later tags the card as before
    rc::Card c4 = card(0x100, 4); c4.id.sid = 5; c4.id.list = &l2;
    CHECK_EQ(int(v.s->put(c4, prev, had, {}, {}, p2)), 0);
    CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(v.s->list_of(c.card_no, sid, t), 1); CHECK_EQ(sid, 5u); CHECK_EQ(t.same_list(l2), 1);
    // ...and a later run whose id was not read (sid 0, the same list) leaves the tag and the list alone, before and after the write
    rc::Card c5 = card(0x100, 5); c5.id.list = &l2;
    CHECK_EQ(int(v.s->put(c5, prev, had, {}, {}, p1)), 0);
    CHECK_EQ(v.s->list_of(c.card_no, sid, t), 1); CHECK_EQ(sid, 5u);
    CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(v.s->list_of(c.card_no, sid, t), 1); CHECK_EQ(sid, 5u); CHECK_EQ(t.same_list(l2), 1);
    CHECK_EQ(prov_of(*v.s, c.card_no) == p1, 1);
    // an untagged card's sidecar goes with the card
    rc::Card d = card(0x900); d.id.list = &l;
    CHECK_EQ(int(v.s->put(d, prev, had, {}, {}, p1)), 0); CHECK_EQ(int(v.s->flush_tag()), 0);
    CHECK_EQ(side_keys(*v.s), 2u);
    CHECK_EQ(int(v.s->remove(d.card_no)), 0); CHECK_EQ(side_keys(*v.s), 1u);
    v.reboot(); CHECK_EQ(side_keys(*v.s), 1u);
    // a staged run (the Light path) keeps its list through the merge
    rc::Card f = card(0xB00); f.id.list = &l;
    CHECK_EQ(int(v.s->stage(f, prev, had, {}, {}, p2)), 0);
    CHECK_EQ(int(v.s->merge()), 0); CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(v.s->list_of(f.card_no, sid, t), 1); CHECK_EQ(sid, 0u); CHECK_EQ(t.same_list(l), 1);
    CHECK_EQ(prov_of(*v.s, f.card_no) == p2, 1);
}

// each_row (the cards list's one pass) visits every entry once with what get() reads, the staged run file's card
// included (the database copy of a staged entry is skipped), and every section with spec_blob()'s bytes.
static void test_each_row_matches_get() {
    Vol v;
    rc::Card a = card(0x1111, 2), b = card(0x2222);
    CHECK_EQ(int(v.put(a)), int(rc::Err::Ok));
    CHECK_EQ(int(v.put(b)), int(rc::Err::Ok));
    rc::Card seed = card(0x2222);
    CHECK_EQ(int(v.s->put_spec(seed, spec_blob_of(7))), int(rc::Err::Ok));
    rc::Card r = card(0x1111, 3), prev;   // a's next run, staged: the run file's copy wins
    bool had = false;
    CHECK_EQ(int(v.s->stage(r, prev, had)), int(rc::Err::Ok));
    struct Seen { std::uint16_t no; unsigned cards, specs; rc::Card c; std::vector<std::uint8_t> spec; };
    std::vector<Seen> seen;
    std::array<std::uint16_t, rc::kMaxCards> nn{};
    const std::size_t n = v.s->all_numbers(nn);
    CHECK_EQ(n, 2u);
    for (std::size_t i = 0; i < n; ++i) seen.push_back({nn[i], 0, 0, {}, {}});
    v.s->each_row([](void* ctx, std::uint16_t no, const rc::Card* c, std::span<const std::uint8_t> spec) {
        auto& s = *static_cast<std::vector<Seen>*>(ctx);
        for (Seen& e : s) {
            if (e.no != no) continue;
            if (c) { ++e.cards; e.c = *c; }
            else { ++e.specs; e.spec.assign(spec.begin(), spec.end()); }
        }
    }, &seen);
    for (const Seen& e : seen) {
        CHECK_EQ(e.cards, 1u);
        rc::Card g;
        CHECK_EQ(v.s->get(e.no, g), 1);
        CHECK_EQ(e.c.id.fp, g.id.fp); CHECK_EQ(e.c.runs, g.runs); CHECK_EQ(e.c.card_no, g.card_no);
        CHECK_EQ(e.c.times, g.times); CHECK_EQ(e.c.num_pdos, g.num_pdos);
        std::array<std::uint8_t, specsec::kToolWireBytes> buf{};
        const auto want = v.s->spec_blob(e.no, buf);
        CHECK_EQ(e.specs, want.empty() ? 0u : 1u);
        CHECK_EQ(e.spec.size(), want.size());
        CHECK_EQ(std::equal(e.spec.begin(), e.spec.end(), want.begin()), 1);
    }
    rc::Card g;
    CHECK_EQ(v.s->get(a.card_no, g), 1);
    CHECK_EQ(g.runs, r.runs);   // the staged run is what get() and each_row read
}

// A native-area restore erased the block under the live /rc/00.pk (K2 2026-12-07): its first 571 bytes read 0xFF, the card and
// its sidecar behind them were lost to the reader (0 cards, fs check "1 bad"). The device's two files: the card comes back with
// its provenance, steps and PD Spec section, a scrub leaves clean files, a reboot keeps them.
static std::vector<std::uint8_t> hex_file(const char* p) {
    std::ifstream f(p);
    std::vector<std::uint8_t> o;
    std::string line;
    while (std::getline(f, line))
        for (std::size_t i = 0; i + 1 < line.size(); i += 2) o.push_back(std::uint8_t(std::stoi(line.substr(i, 2), nullptr, 16)));
    return o;
}
static void test_card_behind_an_erased_run_comes_back() {
    Vol v;
    const auto f0 = hex_file("tests/fixtures/card_store_ff/00.pk.hex"), f1 = hex_file("tests/fixtures/card_store_ff/01.pk.hex");
    CHECK_EQ(f0.size(), 1096u); CHECK_EQ(f1.size(), 956u);
    v.f->mkdir(rc::kDir);
    CHECK_EQ(int(v.f->write_file("/rc/00.pk", f0)), 0);
    CHECK_EQ(int(v.f->write_file("/rc/01.pk", f1)), 0);
    v.reboot();
    auto wk = std::span<std::uint8_t>(g_work).first(packstore::kWork);
    CHECK_EQ(v.s->db().stats(wk).bad, 1u);   // the run, until a scrub
    auto check = [&](Store& s) {
        CHECK_EQ(s.count(), 1u);
        rc::Card c;
        CHECK_EQ(s.get(1, c), 1);
        CHECK_EQ(c.id.fp != 0, 1);
        Prov p{};   // the sidecar is a provenance-only one (no stable id was read)
        CHECK_EQ(s.prov_of(1, p), 1);
        CHECK_EQ(s.has_spec(1), 1);
        std::array<k2::charger_test::Step, k2::charger_test::kMaxSteps> st;
        CHECK_EQ(s.steps(1, st) > 0, 1);
    };
    check(*v.s);
    const auto sc = v.s->db().scrub(wk);
    CHECK_EQ(int(sc.err), 0); CHECK_EQ(sc.repaired, 1u);
    const auto st = v.s->db().stats(wk);
    CHECK_EQ(st.bad, 0u); CHECK_EQ(st.records, 4u);
    v.reboot();
    check(*v.s);
    std::uint32_t sid = 0; rc::ListTag t;
    CHECK_EQ(v.s->list_of(1, sid, t), 0);   // the 1.4.2-21 save: n = 0
    // a deep re-run over it (same charger, still no stable id) stores the full list
    rc::Card old;
    CHECK_EQ(v.s->get(1, old), 1);
    const auto l = nine();
    rc::Card c = old; c.runs = 0; c.card_no = 0; c.id.list = &l; c.id.sid = 0;
    rc::Card prev; bool had = false;
    CHECK_EQ(int(v.s->put(c, prev, had, {}, {}, pbytes(3))), 0); CHECK_EQ(unsigned(c.card_no), 1u);
    CHECK_EQ(int(v.s->flush_tag()), 0); v.reboot();
    CHECK_EQ(v.s->list_of(1, sid, t), 1); CHECK_EQ(unsigned(t.n), 9u);
    CHECK_EQ(sid, old.id.pid == 0 ? rc::stable_id(old.id.vid, 0, 0, false, &l) : 0u);   // a PID 0 charger: the id from its list (none stored)
    CHECK_EQ(prov_of(*v.s, 1) == pbytes(3), 1);
    const auto sc2 = v.s->db().scrub(wk);
    CHECK_EQ(int(sc2.err), 0); v.reboot();
    CHECK_EQ(v.s->list_of(1, sid, t), 1); CHECK_EQ(unsigned(t.n), 9u);
}

// ---- an EPR run's whole list (list_tag.hpp take_epr / keep_epr) ----
static constexpr std::uint32_t kBaseusSpr[] = {176263468u, 184620u, 307500u, 410100u, 3369874020u, 3382981220u};
static constexpr std::uint32_t kBaseusEpr[] = {176263468u, 184620u, 307500u, 410100u, 3369874020u, 3382981220u, 0u, 0x0008C1F4u, 0xD230968Cu};
static rc::ListTag words(std::span<const std::uint32_t> w, std::uint8_t cls = rc::kClsFiveA) {
    pd::Pdo p[pd::kMaxPdos];
    for (std::size_t i = 0; i < w.size(); ++i) p[i] = pd::decode_pdo(w[i]);
    return rc::make_list({p, w.size()}, unsigned(w.size()), cls);
}
static void test_epr_list_saved_whole(std::uint32_t sid) {
    Vol v; Store& s = *v.s;
    const auto spr = words(kBaseusSpr), whole = words(kBaseusEpr);
    CHECK_EQ(whole.n, 9); CHECK_EQ(whole.w, 140);
    // a 1.4.2 card: the 6-word list
    rc::Card a = tcard(sid, spr, 0xF9B73CB9u);
    CHECK_EQ(int(s.put(a)), 0); CHECK_EQ(int(s.flush_tag()), 0);
    std::uint32_t got = 0; rc::ListTag t;
    CHECK_EQ(s.list_of(a.card_no, got, t), 1); CHECK_EQ(t.n, 6);
    // the deep run that entered EPR lands on the same card and stores all 9 words
    rc::Card b = tcard(sid, whole, 0xF9B73CB9u, 2);
    CHECK_EQ(int(s.put(b)), 0); CHECK_EQ(b.card_no, a.card_no); CHECK_EQ(int(s.flush_tag()), 0);
    v.reboot();
    CHECK_EQ(v.s->list_of(a.card_no, got, t), 1); CHECK_EQ(got, sid); CHECK_EQ(t.n, 9); CHECK_EQ(t.w, 140);
    CHECK_EQ(t.pdo[6], 0u); CHECK_EQ(t.pdo[8], 0xD230968Cu);
    CHECK_EQ(alln(*v.s).size(), 1u);
    // a Light run of the same list (no EPR entry) keeps the whole list
    rc::Card c = tcard(sid, spr, 0xF9B73CB9u, 3);
    CHECK_EQ(int(v.s->put(c)), 0); CHECK_EQ(c.card_no, a.card_no); CHECK_EQ(int(v.s->flush_tag()), 0);
    v.reboot();
    CHECK_EQ(v.s->list_of(a.card_no, got, t), 1); CHECK_EQ(t.n, 9); CHECK_EQ(t.w, 140);
    CHECK_EQ(alln(*v.s).size(), 1u);
    if (sid) { rc::ListTag last; CHECK_EQ(v.s->last_list(sid, rc::kClsFiveA, last), 1); CHECK_EQ(last.same_list(spr), 1); }
    // a PD Spec save of the same list (its own staged list, SPR only) keeps the whole list too
    rc::Card seed = tcard(sid, spr, 0xF9B73CB9u);
    CHECK_EQ(int(v.s->put_spec(seed, spec_blob_of(1))), 0); CHECK_EQ(int(v.s->flush_tag()), 0);
    v.reboot();
    CHECK_EQ(v.s->has_spec(a.card_no), true);
    CHECK_EQ(v.s->list_of(a.card_no, got, t), 1); CHECK_EQ(t.n, 9); CHECK_EQ(t.w, 140);
}

// A Light run's listed-only EPR list (list_tag.hpp take_epr listed): stored, marked; never over an entered one
static void test_listed_epr_list_saved(std::uint32_t sid) {
    Vol v; Store& s = *v.s;
    const auto spr = words(kBaseusSpr, rc::kClsPlain);
    rc::ListTag listed = words(kBaseusEpr, rc::kClsPlain); listed.listed = true;
    rc::ListTag entered = words(kBaseusEpr, rc::kClsPlain);
    std::uint32_t got = 0; rc::ListTag t;
    rc::Card a = tcard(sid, listed, 0xF9B73CB9u);          // listed over nothing: stored, marked
    CHECK_EQ(int(s.put(a)), 0); CHECK_EQ(int(s.flush_tag()), 0);
    v.reboot();
    CHECK_EQ(v.s->list_of(a.card_no, got, t), 1); CHECK_EQ(t.n, 9); CHECK_EQ(t.w, 140); CHECK_EQ(t.listed, true);
    rc::Card b = tcard(sid, spr, 0xF9B73CB9u, 2);          // an SPR-only save: the listed words stay, flag included
    CHECK_EQ(int(v.s->put(b)), 0); CHECK_EQ(b.card_no, a.card_no); CHECK_EQ(int(v.s->flush_tag()), 0);
    v.reboot();
    CHECK_EQ(v.s->list_of(a.card_no, got, t), 1); CHECK_EQ(t.n, 9); CHECK_EQ(t.listed, true);
    rc::Card c = tcard(sid, entered, 0xF9B73CB9u, 3);      // entered over listed: replaces
    CHECK_EQ(int(v.s->put(c)), 0); CHECK_EQ(c.card_no, a.card_no); CHECK_EQ(int(v.s->flush_tag()), 0);
    v.reboot();
    CHECK_EQ(v.s->list_of(a.card_no, got, t), 1); CHECK_EQ(t.n, 9); CHECK_EQ(t.listed, false);
    rc::Card d = tcard(sid, listed, 0xF9B73CB9u, 4);       // listed over entered: the entered words stay
    CHECK_EQ(int(v.s->put(d)), 0); CHECK_EQ(d.card_no, a.card_no); CHECK_EQ(int(v.s->flush_tag()), 0);
    v.reboot();
    CHECK_EQ(v.s->list_of(a.card_no, got, t), 1); CHECK_EQ(t.n, 9); CHECK_EQ(t.listed, false);
    CHECK_EQ(alln(*v.s).size(), 1u);
}

// A stepped tag flush (the sidecar, then the group cap) dropped after any call: the sidecar is the old one or the new one with its
// provenance, never one written again without it; a cap left over waits for the next tag.
static void test_stepped_tag_flush_abandoned() {
    const auto a = lt(65), b = lt(45), c3 = lt(30), d = lt(20);
    const Prov p1 = pbytes(7);
    for (int k = 1;; ++k) {
        Vol v; Store& s = *v.s;
        rc::Card ca = tcard(5, a, 0x100), cb = tcard(5, b, 0x200), cc = tcard(5, c3, 0x300), cd = tcard(5, d, 0x400), prev;
        bool had = false;
        s.put(ca); s.put(cb); s.put(cc); s.flush_tag();
        CHECK_EQ(int(s.put(cd, prev, had, {}, {}, p1)), 0);
        s.stepped(true);
        rc::Err e = rc::Err::Again;
        int calls = 0;
        for (; calls < k && e == rc::Err::Again; ++calls) e = s.flush_tag();
        const bool cut = e == rc::Err::Again;
        s.abandon();
        for (int i = 0; i < 400 && s.flush_tag() == rc::Err::Again; ++i) {}
        s.stepped(false);
        CHECK_EQ(s.busy(), false);
        CHECK_EQ(s.tag_pending(), false);
        v.reboot();
        const Prov got = prov_of(*v.s, cd.card_no);
        CHECK_EQ(got == p1, true);
        CHECK_EQ(alln(*v.s).size() == 3u || alln(*v.s).size() == 4u, true);
        if (!cut) {
            CHECK_EQ(alln(*v.s).size(), 3u);
            std::printf("  stepped tag flush: dropped after each of %d calls\n", k - 1);
            break;
        }
    }
}

// ---- stepped mode: every write of the PD Spec save and of the charger test's merge over several calls, one flash step each ----

struct Calls {
    int calls = 0, compactions = 0;
    double worst_data = 0, worst = 0;   // RAM disk cost model: the slowest call that wrote file data, the slowest call
    void note(Vol& v, bool data) {
        ++calls;
        const double c = v.disk.cost_ms();
        worst = std::max(worst, c);
        if (data) worst_data = std::max(worst_data, c);
        else if (v.disk.erases > 0) {   // a metadata commit that compacted its pair (one erase + the pair's live data)
            ++compactions;
            CHECK_EQ(unsigned(v.disk.erases), 1u);
        }
    }
};

// f() until it stops answering Again (each call a main-loop pass: the work area scribbled over between two calls).
template <class F>
static rc::Err stepped(Vol& v, Calls& k, F f) {
    v.s->stepped(true);
    rc::Err e = rc::Err::Again;
    for (int guard = 0; guard < 400 && e == rc::Err::Again; ++guard) {
        g_work.fill(std::uint8_t(0x5A + guard));
        v.disk.reset_counters();
        const bool data = v.f->flight_phase() == fs::Fs::Flight::Data;
        e = f();
        k.note(v, data);
    }
    v.s->stepped(false);
    return e;
}
template <class F>
static void stepped_trim(Vol& v, Calls& k, F f) {
    v.s->stepped(true);
    for (int guard = 0; guard < 400; ++guard) {
        g_work.fill(std::uint8_t(0xC3 + guard));
        v.disk.reset_counters();
        const bool data = v.f->flight_phase() == fs::Fs::Flight::Data;
        const bool more = f();
        k.note(v, data);
        if (!more) break;
    }
    v.s->stepped(false);
    CHECK_EQ(v.s->busy(), false);
}

// The PD Spec save in stepped mode on a full store: the same end state as put_spec + put_run, no call over one erase or one
// window of file data; the stored sections read whole between two calls.
static void test_spec_save_stepped() {
    Vol v, ref;
    for (unsigned i = 1; i <= rc::kMaxCards; ++i) {
        rc::Card c = card(0x8000 + i, 1 + i % 4);
        v.put(c);
        rc::Card d = card(0x8000 + i, 1 + i % 4);
        ref.put(d);
    }
    Calls k;
    for (unsigned n = 0; n < 2 * (rc::kMaxRuns + 3); ++n) {
        const bool fresh = n % 2 != 0;
        std::vector<std::uint8_t> blob = spec_blob_of(n);
        bool wrote = false;
        rc::Card seed;
        CHECK_EQ(int(stepped(v, k, [&] { seed = fresh ? card(0x9000 + n, 0) : card(0x8000 + 1 + n); return v.s->spec_card(seed, wrote); })),
                 int(rc::Err::Ok));
        CHECK_EQ(wrote, fresh);
        CHECK_EQ(v.s->busy(), false);
        const std::uint16_t no = seed.card_no;
        const bool had = v.s->has_spec(no);
        std::vector<std::uint8_t> old(rc::kMaxSpecStore);
        const std::size_t on = had ? v.s->spec_blob(no, old).size() : 0;
        CHECK_EQ(int(stepped(v, k, [&] {
                     if (had) {   // what the remote reads between two calls: the stored section, whole
                         std::vector<std::uint8_t> got(rc::kMaxSpecStore);
                         const auto s = v.s->spec_blob(no, got);
                         CHECK_EQ(s.size() == on && std::equal(s.begin(), s.end(), old.begin()), true);
                     }
                     return v.s->spec_section(no, blob_fill, &blob);
                 })),
                 int(rc::Err::Ok));
        stepped_trim(v, k, [&] { return v.s->trim_step(no); });
        RunBytes r = run_of(n, 2766);
        CHECK_EQ(int(stepped(v, k, [&] { return v.s->put_run(no, r.b.size(), run_fill, &r, false); })), int(rc::Err::Ok));
        stepped_trim(v, k, [&] { return v.s->trim_step(no); });
        CHECK_EQ(v.s->busy(), false);
        CHECK_EQ(spec_is(*v.s, no, n), true);
        CHECK_EQ(run_is(*v.s, no, r), true);
        rc::Card rseed = fresh ? card(0x9000 + n, 0) : card(0x8000 + 1 + n);
        CHECK_EQ(int(ref.s->put_spec(rseed, blob_fill, &blob)), int(rc::Err::Ok));
        CHECK_EQ(rseed.card_no, no);
        CHECK_EQ(int(put_run(*ref.s, rseed.card_no, r)), int(rc::Err::Ok));
    }
    v.reboot();
    ref.reboot();
    const auto cards = all(*v.s), want = all(*ref.s);
    CHECK_EQ(cards.size(), want.size());
    for (std::size_t i = 0; i < cards.size() && i < want.size(); ++i) {
        CHECK_EQ(cards[i] == want[i], true);
        CHECK_EQ(v.s->has_spec(cards[i].card_no), ref.s->has_spec(want[i].card_no));
        CHECK_EQ(v.s->run_size(cards[i].card_no), ref.s->run_size(want[i].card_no));
    }
    std::printf("  stepped PD Spec save: %d calls, worst data call %.1f ms, worst call %.1f ms (%d metadata compactions)\n", k.calls,
                k.worst_data, k.worst, k.compactions);
    CHECK_EQ(k.worst_data <= k2test::RamDisk::kEraseMs + 0.5, true);   // one erase or one 256 B window, never both
}

// The charger test's merge in stepped mode on a full store: the same end state as the whole merge.
static void test_stepped_merge_calls() {
    const auto fx = stepsfx::example_100w();
    std::array<rc::ct::Step, rc::ct::kMaxSteps> out{};
    Vol v;
    for (unsigned i = 0; i < rc::kMaxCards; ++i) {
        rc::Card c = card(0x5000 + i), prev;
        bool had = false;
        CHECK_EQ(int(v.s->put(c, prev, had, {}, fx)), int(rc::Err::Ok));
    }
    rc::Card a = card(0x6000, 2), prev;
    bool had = false;
    CHECK_EQ(int(v.s->stage(a, prev, had, {}, fx)), int(rc::Err::Ok));
    // A power cut at every program and erase of the stepped merge (any call of any step): after the reboot the whole merge ends it
    // the same way.
    const std::vector<std::uint8_t> staged_img = v.disk.image();
    int cuts = 0;
    for (int cut = 0;; ++cut) {
        v.disk.image() = staged_img;
        v.reboot();
        v.disk.cut_after(cut);
        Calls kc;
        for (int st = 0; st < 40 && v.s->staged() && !v.disk.dead(); ++st) stepped(v, kc, [&] { return v.s->merge_step(); });
        const bool lost = v.disk.dead();
        v.disk.revive();
        v.reboot();
        CHECK_EQ(int(v.s->merge()), int(rc::Err::Ok));
        v.reboot();
        rc::Card g;
        CHECK_EQ(all(*v.s).size(), size_t(rc::kMaxCards));
        CHECK_EQ(v.s->find(0x6000, g), 1);
        CHECK_EQ(v.s->steps(g.card_no, out), fx.size());
        cuts = cut;
        if (!lost) break;
    }
    std::printf("  stepped merge, full store: %d cut points\n", cuts + 1);
    v.disk.image() = staged_img;
    v.reboot();
    Calls k;
    int steps = 0;
    do {
        CHECK_EQ(int(stepped(v, k, [&] { return v.s->merge_step(); })), int(rc::Err::Ok));
        rc::Card g;
        CHECK_EQ(v.s->find(0x6000, g), 1);   // staged or merged, it reads between two steps
    } while (v.s->merging() && ++steps < 200);   // a step answers Ok part way through a cap's write: the next one goes on
    CHECK_EQ(v.s->staged(), 0);
    CHECK_EQ(v.s->busy(), false);
    v.reboot();
    rc::Card g;
    CHECK_EQ(all(*v.s).size(), size_t(rc::kMaxCards));
    CHECK_EQ(v.s->find(0x6000, g), 1);
    CHECK_EQ(v.s->steps(g.card_no, out), fx.size());
    std::printf("  stepped merge, full store: %d calls, worst data call %.1f ms, worst call %.1f ms\n", k.calls, k.worst_data, k.worst);
    CHECK_EQ(k.worst_data <= k2test::RamDisk::kEraseMs + 0.5, true);   // one erase or one 256 B window, never both
}

// A power cut at every program and erase of a stepped section save and run file: the section is the old one or the new one, the
// run file the old or the new or none, and the store saves again.
static void test_spec_stepped_power_cut() {
    int total = 0;
    for (int cut = 0;; ++cut) {
        Vol v;
        rc::Card c = card(0x7501), seed = card(0x7501);
        v.s->put(c);
        CHECK_EQ(int(v.s->put_spec(seed, spec_blob_of(6))), int(rc::Err::Ok));
        RunBytes r6 = run_of(6, 2766), r7 = run_of(7, 2900);
        CHECK_EQ(int(put_run(*v.s, seed.card_no, r6)), int(rc::Err::Ok));
        std::vector<std::uint8_t> blob = spec_blob_of(7);
        v.disk.cut_after(cut);
        Calls k;
        stepped(v, k, [&] { return v.s->spec_section(seed.card_no, blob_fill, &blob); });
        stepped(v, k, [&] { return v.s->put_run(seed.card_no, r7.b.size(), run_fill, &r7, false); });
        const bool lost = v.disk.dead();
        total = cut;
        v.disk.revive();
        v.reboot();
        rc::Card g;
        CHECK_EQ(v.s->find(0x7501, g), true);
        CHECK_EQ(v.s->has_spec(g.card_no), true);
        CHECK_EQ(spec_is(*v.s, g.card_no, 6) || spec_is(*v.s, g.card_no, 7), true);
        CHECK_EQ(run_is(*v.s, g.card_no, r6) || run_is(*v.s, g.card_no, r7) || v.s->run_size(g.card_no) == 0, true);
        CHECK_EQ(int(v.s->put_spec(seed, spec_blob_of(8))), int(rc::Err::Ok));
        CHECK_EQ(int(put_run(*v.s, seed.card_no, r6)), int(rc::Err::Ok));
        if (!lost) break;
    }
    std::printf("  stepped section + run file: %d cut points\n", total + 1);
    CHECK_EQ(total > 20, true);
}

// A stepped write dropped part way (the save gave up, a new run took the result): the files stay as they were, the next save
// goes through.
static void test_spec_stepped_abandon() {
    Vol v;
    rc::Card c = card(0x7601), seed = card(0x7601);
    v.s->put(c);
    CHECK_EQ(int(v.s->put_spec(seed, spec_blob_of(1))), int(rc::Err::Ok));
    RunBytes r1 = run_of(1, 2766), r2 = run_of(2, 2766);
    CHECK_EQ(int(put_run(*v.s, seed.card_no, r1)), int(rc::Err::Ok));
    std::vector<std::uint8_t> blob = spec_blob_of(2);
    v.s->stepped(true);
    for (int i = 0; i < 3; ++i) CHECK_EQ(int(v.s->spec_section(seed.card_no, blob_fill, &blob)), int(rc::Err::Again));
    CHECK_EQ(v.s->busy(), true);
    v.s->abandon();
    CHECK_EQ(v.s->busy(), false);
    CHECK_EQ(spec_is(*v.s, seed.card_no, 1), true);
    for (int i = 0; i < 5; ++i) CHECK_EQ(int(v.s->put_run(seed.card_no, r2.b.size(), run_fill, &r2, false)), int(rc::Err::Again));
    v.s->abandon();
    v.s->stepped(false);
    CHECK_EQ(run_is(*v.s, seed.card_no, r1), true);
    v.reboot();
    CHECK_EQ(spec_is(*v.s, seed.card_no, 1), true);
    CHECK_EQ(run_is(*v.s, seed.card_no, r1), true);
    Calls k;
    CHECK_EQ(int(stepped(v, k, [&] { return v.s->spec_section(seed.card_no, blob_fill, &blob); })), int(rc::Err::Ok));
    CHECK_EQ(int(stepped(v, k, [&] { return v.s->put_run(seed.card_no, r2.b.size(), run_fill, &r2, false); })), int(rc::Err::Ok));
    CHECK_EQ(spec_is(*v.s, seed.card_no, 2), true);
    CHECK_EQ(run_is(*v.s, seed.card_no, r2), true);
}

// ---- cards keyed by the charger's VID:PID (Identity::sid from stable_id): both tools, one card ----
static constexpr std::uint16_t kOpVid = 0x22D9, kOpPid = 0x0015;
static rc::Card vcard(const rc::ListTag& t, uint32_t fp, int pass = 1, uint16_t vid = kOpVid, uint16_t pid = kOpPid) {
    rc::Card c = card(fp, pass);
    c.id.vid = vid; c.id.pid = pid; c.id.sid = rc::stable_id(vid, pid, 0, false); c.id.list = &t;
    return c;
}
static rc::Card vseed(const rc::ListTag& t, uint32_t fp, uint16_t vid = kOpVid, uint16_t pid = kOpPid) {
    rc::Card c;   // a PD Spec seed: no charger-test results
    c.id.fp = fp; c.id.vid = vid; c.id.pid = pid; c.id.sid = vid ? rc::stable_id(vid, pid, 0, false) : 0; c.id.list = &t;
    return c;
}

// 2026-12-12 OnePlus 120W: the charger test saw 6 PDOs, PD Spec (EPR identity) 7: one card, the section and the run file on it.
static void test_two_tools_two_lists_one_card() {
    Vol v; Store& s = *v.s;
    const auto six = lt(65, rc::kClsOnePlus), seven = lt(80, rc::kClsFiveA);
    rc::Card ct = vcard(six, 0x600);
    CHECK_EQ(int(s.put(ct)), 0);
    rc::Card sp = vseed(seven, 0x700);
    CHECK_EQ(int(s.card_of(sp.id)), int(ct.card_no));     // the save's lookup agrees with the save
    CHECK_EQ(int(s.put_spec(sp, spec_blob_of(1))), 0);
    CHECK_EQ(sp.card_no, ct.card_no);
    CHECK_EQ(s.has_spec(ct.card_no), 1);
    CHECK_EQ(nums(s).size(), 1u); CHECK_EQ(alln(s).size(), 1u);
    RunBytes r = run_of(1, 1500);
    CHECK_EQ(int(put_run(s, ct.card_no, r)), int(rc::Err::Ok));   // a tested card keeps the full run
    s.flush_tag();
    std::uint32_t sid = 0; rc::ListTag t;
    CHECK_EQ(s.list_of(ct.card_no, sid, t), 1);
    CHECK_EQ(t.same_list(six), 1); CHECK_EQ(int(t.cls), int(rc::kClsOnePlus));   // the charger test's list stays on the card
    // the charger test again on its own list: the same entry, no split
    v.reboot();
    rc::Card ct2 = vcard(six, 0x600, 2);
    CHECK_EQ(int(v.s->put(ct2)), 0);
    CHECK_EQ(ct2.card_no, ct.card_no);
    CHECK_EQ(alln(*v.s).size(), 1u);
    CHECK_EQ(v.s->has_spec(ct.card_no), 1);
}

// The two tests run alone (user decision 2026-12-19): in any order each writes its own part of the charger's one card and keeps the
// other's. Both lists alike and the 2026-12-12 OnePlus pair (scan 6 PDOs, PD Spec 7): one card either way. PD Spec keeps its full run
// whether or not a scan made the card, and a scan that joins a card PD Spec made gives it the scan's list.
static void test_each_test_writes_its_own_part_in_any_order() {
    enum Tool { Ct, Spec };
    constexpr Tool kOrders[4][2] = {{Ct, Spec}, {Spec, Ct}, {Spec, Spec}, {Ct, Ct}};
    for (int two = 0; two < 2; two++) {
        const auto six = lt(65, rc::kClsOnePlus), seven = lt(80, rc::kClsFiveA);
        const rc::ListTag& spec_list = two ? seven : six;
        for (const auto& order : kOrders) {
            Vol v; Store& s = *v.s;
            unsigned cts = 0, specs = 0;
            std::uint16_t no = 0;
            RunBytes run;
            for (Tool t : order) {
                if (t == Ct) {
                    rc::Card c = vcard(six, 0x600, 2);
                    CHECK_EQ(int(s.put(c)), 0);
                    cts++;
                    if (no) CHECK_EQ(c.card_no, no);
                    no = c.card_no;
                } else {
                    rc::Card sp = vseed(spec_list, two ? 0x700 : 0x600);
                    CHECK_EQ(int(s.put_spec(sp, spec_blob_of(++specs))), 0);
                    if (no) CHECK_EQ(sp.card_no, no);
                    no = sp.card_no;
                    run = run_of(specs, 900);
                    CHECK_EQ(int(put_run(s, no, run)), int(rc::Err::Ok));   // the full run, with or without a scan on the card
                }
                s.flush_tag();
            }
            CHECK_EQ(alln(s).size(), 1u);   // one card for the charger, whatever ran first
            CHECK_EQ(nums(s)[0], no);
            rc::Card got;
            CHECK_EQ(s.get(no, got), true);
            CHECK_EQ(got.tested(), cts > 0);
            if (cts) {
                CHECK_EQ(s.card_of(vcard(six, 0x600).id), no);
                CHECK_EQ(int(got.group[0].verdict), int(rc::GV::Pass));   // the scan's part stays as it wrote it
                CHECK_EQ(int(got.group[1].verdict), int(rc::GV::Pass));
                CHECK_EQ(got.runs, int(cts));   // a card PD Spec made counts no scan run
                std::uint32_t sid = 0; rc::ListTag t;
                CHECK_EQ(s.list_of(no, sid, t), true);
                CHECK_EQ(t.same_list(six), true);   // the card carries the scan's list
            }
            CHECK_EQ(s.has_spec(no), specs > 0);
            if (specs) {
                CHECK_EQ(spec_is(s, no, specs), true);   // the newest section, whatever saved after it
                CHECK_EQ(run_is(s, no, run), true);      // and its run file
            }
            v.reboot();
            CHECK_EQ(alln(*v.s).size(), 1u);
            if (specs) CHECK_EQ(run_is(*v.s, no, run), true);
        }
    }
}

// A scan on another list of a charger with a scanned card still makes its own entry (one row): the join is only for a card PD Spec made.
static void test_a_scan_joins_only_a_pd_spec_card() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card c1 = vcard(a, 0x600);
    CHECK_EQ(int(s.put(c1)), 0);
    s.flush_tag();
    rc::Card c2 = vcard(b, 0x500);
    CHECK_EQ(int(s.put(c2)), 0);
    s.flush_tag();
    CHECK_COND(c2.card_no != c1.card_no);
    CHECK_EQ(alln(s).size(), 2u);
    CHECK_EQ(nums(s).size(), 1u);
}

// PID 0 (no XID): the list names the model, so the stable id carries it. PD Spec on list A, then a scan with the same VID on list B:
// another charger as far as the store knows, so the scan keeps its own card (the join needs the same stable id).
static void test_a_pid0_scan_on_another_list_keeps_its_own_card() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card sp = vseed(a, 0x650, 0x2717, 0);
    sp.id.sid = rc::stable_id(0x2717, 0, 0, false, &a);
    CHECK_EQ(sp.id.sid != 0, true);
    CHECK_EQ(int(s.put_spec(sp, spec_blob_of(1))), 0);
    rc::Card ct = vcard(b, 0x450, 1, 0x2717, 0);
    ct.id.sid = rc::stable_id(0x2717, 0, 0, false, &b);
    CHECK_EQ(ct.id.sid != sp.id.sid, true);
    CHECK_EQ(int(s.put(ct)), 0);
    s.flush_tag();
    CHECK_COND(ct.card_no != sp.card_no);
    CHECK_EQ(alln(s).size(), 2u);
    std::uint32_t sid = 0; rc::ListTag t;
    CHECK_EQ(s.list_of(sp.card_no, sid, t), true);
    CHECK_EQ(t.same_list(a), true);   // PD Spec's card keeps its list
    CHECK_EQ(s.has_spec(sp.card_no), true);
    CHECK_EQ(s.has_spec(ct.card_no), false);
}

// PD Spec first: its card; the scan on another list joins that card and gives it its list (user 2026-12-19; before, the scan made the
// group's second entry and the row led with PD Spec's card); the next PD Spec run goes to the same card.
static void test_pdspec_first_then_the_charger_test() {
    Vol v; Store& s = *v.s;
    const auto six = lt(65, rc::kClsOnePlus), seven = lt(80, rc::kClsFiveA);
    rc::Card sp = vseed(seven, 0x700);
    CHECK_EQ(int(s.put_spec(sp, spec_blob_of(1))), 0);
    rc::Card ct = vcard(six, 0x600);
    CHECK_EQ(int(s.put(ct)), 0);
    CHECK_EQ(ct.card_no, sp.card_no);
    CHECK_EQ(alln(s).size(), 1u);
    CHECK_EQ(s.has_spec(ct.card_no), true);
    s.flush_tag();
    std::uint32_t sid = 0; rc::ListTag t;
    CHECK_EQ(s.list_of(ct.card_no, sid, t), true);
    CHECK_EQ(t.same_list(six), true);
    CHECK_EQ(int(t.cls), int(rc::kClsOnePlus));
    rc::Card sp2 = vseed(seven, 0x700);
    CHECK_EQ(int(s.put_spec(sp2, spec_blob_of(2))), 0);
    CHECK_EQ(sp2.card_no, ct.card_no);
    RunBytes r = run_of(2, 1500);
    CHECK_EQ(int(put_run(s, sp2.card_no, r)), int(rc::Err::Ok));
}

// No VID (a charger that never answers Discover Identity, or no PD): the fingerprint keys the card as before.
static void test_unknown_vid_keeps_the_fingerprint_key() {
    Vol v; Store& s = *v.s;
    const auto six = lt(65), seven = lt(80);
    rc::Card ct = vcard(six, 0x600, 1, 0, 0); ct.id.sid = 0;
    CHECK_EQ(int(s.put(ct)), 0);
    rc::Card other = vseed(seven, 0x700, 0, 0);
    CHECK_EQ(int(s.put_spec(other, spec_blob_of(1))), 0);
    CHECK_COND(other.card_no != ct.card_no);   // another list, no id: another card
    rc::Card same = vseed(six, 0x600, 0, 0);
    CHECK_EQ(int(s.put_spec(same, spec_blob_of(2))), 0);
    CHECK_EQ(same.card_no, ct.card_no);        // the same list: its card
    CHECK_EQ(all(s).size(), 2u);
}

// A card from before the lists (no sidecar) with the VID:PID on it is found by a later run with another list; a card that
// PD Spec keyed without a VID (VID 0) does not pull the run away from the charger's tested card.
static void test_an_old_card_is_found_by_its_vid_pid() {
    Vol v; Store& s = *v.s;
    rc::Card old = card(0x600); old.id.vid = kOpVid; old.id.pid = kOpPid;
    CHECK_EQ(int(s.put(old)), 0);
    v.reboot();
    const auto seven = lt(80, rc::kClsFiveA);
    rc::Card sp = vseed(seven, 0x700);
    CHECK_EQ(int(v.s->put_spec(sp, spec_blob_of(1))), 0);
    CHECK_EQ(sp.card_no, old.card_no);
    CHECK_EQ(all(*v.s).size(), 1u);
    // card 17 of 2026-12-12: PD Spec's earlier card of the 7-PDO list, no VID; card 16 is the charger test's
    Vol w; Store& t = *w.s;
    const auto six = lt(65, rc::kClsOnePlus);
    rc::Card c16 = vcard(six, 0x600);
    CHECK_EQ(int(t.put(c16)), 0);
    rc::Card c17 = vseed(seven, 0x700, 0, 0);
    CHECK_EQ(int(t.put_spec(c17, spec_blob_of(1))), 0);
    CHECK_COND(c17.card_no != c16.card_no);
    rc::Card again = vseed(seven, 0x700);
    CHECK_EQ(int(t.put_spec(again, spec_blob_of(2))), 0);
    CHECK_EQ(again.card_no, c16.card_no);
    CHECK_EQ(t.has_spec(c17.card_no), 1);    // the old card keeps its section: nothing is dropped
}

// The same list from another charger (another VID:PID) is not that charger's card.
static void test_same_list_other_charger_is_its_own_card() {
    Vol v; Store& s = *v.s;
    const auto six = lt(65);
    rc::Card a = vcard(six, 0x600);
    CHECK_EQ(int(s.put(a)), 0);
    rc::Card b = vseed(six, 0x600, 0x2B01, 0x0042);
    CHECK_EQ(int(s.put_spec(b, spec_blob_of(1))), 0);
    CHECK_COND(b.card_no != a.card_no);
    CHECK_EQ(s.has_spec(a.card_no), 0);
}

// ---- PID 0 chargers: the list names the model (stable_id with a list); cards merge_into ----
// The real pairs of 2026-12-13 (one charger each, the same list through a plain and a 5 A cable): the PDO words as the K2 saved them.
static rc::ListTag raw_list(std::initializer_list<std::uint32_t> w, std::uint8_t cls, std::uint16_t watts) {
    rc::ListTag t;
    for (std::uint32_t x : w) t.pdo[t.n++] = x;
    t.cls = cls; t.w = watts;
    return t;
}
static const rc::ListTag kMiFive = raw_list({176263468u, 184620u, 307500u, 410100u, 3369874020u, 3382981220u, 0u, 573940u, 3526399628u}, rc::kClsFiveA, 140);
static const rc::ListTag kMiPlain = raw_list({176263468u, 184620u, 307500u, 409900u, 3369873980u, 3382981180u, 0u, 573940u, 3526399628u}, rc::kClsPlain, 140);
static const rc::ListTag kIsFive = raw_list({134320428u, 184620u, 307500u, 1458501u, 3369874010u, 3382981180u, 3758403909u}, rc::kClsFiveA, 65);
static const rc::ListTag kIsPlain = raw_list({134320428u, 184620u, 307500u, 1458476u, 3369873980u, 3382981180u, 3758403884u}, rc::kClsPlain, 63);
static constexpr std::uint16_t kMiVid = 0x2717, kIsVid = 0x2FE6;
// A card as an older build saved it: VID with PID 0, no stable id, its list in an untagged sidecar.
static rc::Card old_pid0(const rc::ListTag& t, std::uint32_t fp, std::uint16_t vid, const char* name = nullptr) {
    rc::Card c = card(fp);
    c.id.vid = vid; c.id.sid = 0; c.id.list = &t;
    if (name) { rc::set_name(c, name); c.name_auto = false; }
    else { rc::set_name(c, "AUTO"); c.name_auto = true; }
    return c;
}
// The same charger's run on this build: the id from the list.
static rc::Card new_pid0(const rc::ListTag& t, std::uint32_t fp, std::uint16_t vid, int pass = 2) {
    rc::Card c = card(fp, pass);
    c.id.vid = vid; c.id.sid = rc::stable_id(vid, 0, 0, false, &t); c.id.list = &t;
    return c;
}

static void test_pid0_pairs_group_by_their_list() {
    CHECK_EQ(kMiFive.same_list(kMiPlain), 1); CHECK_EQ(kIsFive.same_list(kIsPlain), 1);
    CHECK_COND(rc::stable_id(kMiVid, 0, 0, false, &kMiFive) != 0);
    CHECK_EQ(rc::stable_id(kMiVid, 0, 0, false, &kMiFive), rc::stable_id(kMiVid, 0, 0, false, &kMiPlain));   // the cable does not count
    CHECK_EQ(rc::stable_id(kIsVid, 0, 0, false, &kIsFive), rc::stable_id(kIsVid, 0, 0, false, &kIsPlain));
    CHECK_COND(rc::stable_id(kMiVid, 0, 0, false, &kMiFive) != rc::stable_id(kIsVid, 0, 0, false, &kIsFive));
    CHECK_EQ(rc::stable_id(kIsVid, 0, 0, true, &kIsFive), rc::stable_id(kIsVid, 0, 0, false, &kIsFive));   // 0x2FE6 is a shared VID: the list counts the same
    CHECK_EQ(rc::stable_id(kIsVid, 0, 0, true), 0u);   // a shared VID alone names no charger
    // pinned: the id is stored with every new save, so a change to normalise() or the hash would split these chargers again
    CHECK_EQ(rc::stable_id(kMiVid, 0, 0, false, &kMiFive), 0x8D914E60u);
    CHECK_EQ(rc::stable_id(kIsVid, 0, 0, false, &kIsFive), 0xB84BD25Cu);
    CHECK_EQ(rc::stable_id(kMiVid, 0, 0, false), 0u);
    Vol v;
    rc::Card c1 = old_pid0(kMiFive, 0xF9B73CB9u, kMiVid, "Baseus 140W"), c19 = old_pid0(kMiPlain, 0x3E74A691u, kMiVid);
    rc::Card c13 = old_pid0(kIsFive, 0x0A26A804u, kIsVid), c14 = old_pid0(kIsPlain, 0x779A94F6u, kIsVid);
    for (rc::Card* c : {&c1, &c19, &c13, &c14}) { CHECK_EQ(int(v.s->put(*c)), 0); v.s->flush_tag(); }
    CHECK_EQ(nums(*v.s).size(), 4u);   // as the K2 holds them: no id, four rows
    v.reboot();                        // the new build mounts: the ids come from the lists, no write
    Store& s = *v.s;
    CHECK_EQ(nums(s).size(), 2u); CHECK_EQ(alln(s).size(), 4u);
    std::array<std::uint16_t, 4> g{};
    CHECK_EQ(s.group(c19.card_no, g), 2u);
    rc::Card lead;
    CHECK_EQ(s.get(nums(s)[0] == c1.card_no || nums(s)[1] == c1.card_no ? c1.card_no : 0, lead), 1);   // the 5 A list leads the row
    CHECK_STR(lead.name, "Baseus 140W");
    std::uint32_t sid = 0; rc::ListTag t;
    CHECK_EQ(s.list_of(c19.card_no, sid, t), 1);
    CHECK_EQ(sid, rc::stable_id(kMiVid, 0, 0, false, &kMiPlain));
    // this build's runs through either cable join their own list: no third entry
    rc::Card r19 = new_pid0(kMiPlain, 0x3E74A691u, kMiVid), r1 = new_pid0(kMiFive, 0xF9B73CB9u, kMiVid), r14 = new_pid0(kIsPlain, 0x779A94F6u, kIsVid);
    CHECK_EQ(int(s.put(r19)), 0); s.flush_tag();
    CHECK_EQ(r19.card_no, c19.card_no);
    CHECK_EQ(int(s.put(r1)), 0); s.flush_tag();
    CHECK_EQ(r1.card_no, c1.card_no);
    CHECK_STR(r1.name, "Baseus 140W");
    CHECK_EQ(int(s.put(r14)), 0); s.flush_tag();
    CHECK_EQ(r14.card_no, c14.card_no);
    v.reboot();
    CHECK_EQ(nums(*v.s).size(), 2u); CHECK_EQ(alln(*v.s).size(), 4u);
}

static void test_pid0_chargers_of_one_vid_stay_apart() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card x = new_pid0(a, 0x650, kIsVid), y = new_pid0(b, 0x450, kIsVid);
    CHECK_EQ(int(s.put(x)), 0); s.flush_tag();
    CHECK_EQ(int(s.put(y)), 0); s.flush_tag();
    CHECK_COND(x.card_no != y.card_no);
    CHECK_EQ(nums(s).size(), 2u);
    const auto c = lt(30);   // named: the card keeps a pointer to its list until put()
    rc::Card o = old_pid0(c, 0x300, kIsVid);   // an old card of a third model: its own row after the mount too
    CHECK_EQ(int(s.put(o)), 0); s.flush_tag();
    v.reboot();
    CHECK_EQ(nums(*v.s).size(), 3u);
}

// cards merge: different lists of one charger (the automatic rule cannot see them) become one row; every list stays.
static void test_merge_groups_different_lists() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45, rc::kClsFiveA);
    rc::Card x = new_pid0(a, 0x650, kIsVid), y = new_pid0(b, 0x450, kIsVid);
    CHECK_EQ(int(s.put(x)), 0); s.flush_tag();
    CHECK_EQ(int(s.put(y)), 0); s.flush_tag();
    CHECK_EQ(int(s.rename(y.card_no, "Desk brick")), 0);
    CHECK_EQ(int(s.merge_into(y.card_no, x.card_no)), 0);
    CHECK_EQ(nums(s).size(), 1u); CHECK_EQ(alln(s).size(), 2u);
    rc::Card g;
    CHECK_EQ(s.get(x.card_no, g), 1); CHECK_STR(g.name, "Desk brick");   // src's user name names the charger
    CHECK_EQ(g.runs, x.runs);                                           // card data stays per list
    CHECK_EQ(int(s.merge_into(y.card_no, x.card_no)), 0);               // made again (a cut, a retry): nothing to do
    v.reboot();
    Store& t = *v.s;
    CHECK_EQ(nums(t).size(), 1u);
    // the next run of either list joins its entry, and the merge holds (the run's own id differs from the group's)
    rc::Card ry = new_pid0(b, 0x450, kIsVid, 3), rx = new_pid0(a, 0x650, kIsVid, 3);
    CHECK_EQ(int(t.put(ry)), 0); t.flush_tag();
    CHECK_EQ(ry.card_no, y.card_no); CHECK_STR(ry.name, "Desk brick");
    CHECK_EQ(int(t.put(rx)), 0); t.flush_tag();
    CHECK_EQ(rx.card_no, x.card_no);
    v.reboot();
    CHECK_EQ(nums(*v.s).size(), 1u); CHECK_EQ(alln(*v.s).size(), 2u);
    // a charger with no id at all (VID 0): the group gets a made-up id
    Vol w; Store& u = *w.s;
    rc::Card p = card(0x111), q = card(0x222);
    CHECK_EQ(int(u.put(p)), 0); CHECK_EQ(int(u.put(q)), 0);
    CHECK_EQ(int(u.merge_into(q.card_no, p.card_no)), 0);
    w.reboot();
    CHECK_EQ(nums(*w.s).size(), 1u); CHECK_EQ(alln(*w.s).size(), 2u);
    rc::Card pq = card(0x222, 3);
    CHECK_EQ(int(w.s->put(pq)), 0); w.s->flush_tag();
    CHECK_EQ(pq.card_no, q.card_no);
    CHECK_EQ(nums(*w.s).size(), 1u);
    CHECK_EQ(int(w.s->merge_into(q.card_no, p.card_no)), 0);   // again: nothing to do (two empty lists are no duplicate)
    rc::Card r3 = card(0x333);
    CHECK_EQ(int(w.s->put(r3)), 0);
    CHECK_EQ(int(w.s->merge_into(r3.card_no, p.card_no)), 0);   // a third list-less card joins
    CHECK_EQ(nums(*w.s).size(), 1u); CHECK_EQ(alln(*w.s).size(), 3u);
}

// PD Spec after a merge: a run of the merged list goes to the charger's tested card (its run file is kept), not to the merged list.
static void test_merge_then_pdspec_finds_the_tested_card() {
    Vol v; Store& s = *v.s;
    const auto a = lt(65), b = lt(45);
    rc::Card x = new_pid0(a, 0x650, kIsVid);
    CHECK_EQ(int(s.put(x)), 0); s.flush_tag();
    rc::Card sp = vseed(b, 0x450, kIsVid, 0); sp.id.sid = rc::stable_id(kIsVid, 0, 0, false, &b);
    CHECK_EQ(int(s.put_spec(sp, spec_blob_of(1))), 0);
    CHECK_COND(sp.card_no != x.card_no);   // another list, another id: its own card until the merge
    CHECK_EQ(int(s.merge_into(sp.card_no, x.card_no)), int(rc::Err::Busy));   // its list tag is not written yet (the idle poll's)
    s.flush_tag();
    CHECK_EQ(int(s.merge_into(sp.card_no, x.card_no)), 0);
    v.reboot();
    rc::Card again = vseed(b, 0x450, kIsVid, 0); again.id.sid = sp.id.sid;
    CHECK_EQ(int(v.s->card_of(again.id)), int(x.card_no));
    CHECK_EQ(int(v.s->put_spec(again, spec_blob_of(2))), 0);
    CHECK_EQ(again.card_no, x.card_no);
    CHECK_EQ(nums(*v.s).size(), 1u);
}

static void test_merge_refusals() {
    Vol v; Store& s = *v.s;
    const std::uint32_t sid = 0x5A5A;
    const auto a = lt(65), b = lt(45), c = lt(30), d = lt(20);
    rc::Card x = tcard(sid, a, 0x650), y = tcard(sid, b, 0x450), z = tcard(sid, c, 0x300), o = card(0x200);
    for (rc::Card* k : {&x, &y, &z, &o}) { CHECK_EQ(int(s.put(*k)), 0); s.flush_tag(); }
    CHECK_EQ(alln(s).size(), 4u); CHECK_EQ(nums(s).size(), 2u);
    CHECK_EQ(int(s.merge_into(x.card_no, x.card_no)), int(rc::Err::Invalid));
    CHECK_EQ(int(s.merge_into(99, x.card_no)), int(rc::Err::NotFound));
    CHECK_EQ(int(s.merge_into(x.card_no, 99)), int(rc::Err::NotFound));
    CHECK_EQ(int(s.merge_into(o.card_no, x.card_no)), int(rc::Err::Full));   // 3 lists + 1: over kMaxLists, nothing written
    CHECK_EQ(nums(s).size(), 2u);
    // the same list through the same cable class twice: refused (delete one instead)
    Vol w; Store& t = *w.s;
    rc::Card p = tcard(0x1111, d, 0x201), q = tcard(0x2222, d, 0x202);
    CHECK_EQ(int(t.put(p)), 0); t.flush_tag();
    CHECK_EQ(int(t.put(q)), 0); t.flush_tag();
    CHECK_EQ(int(t.merge_into(q.card_no, p.card_no)), int(rc::Err::Invalid));
    CHECK_EQ(nums(t).size(), 2u);
    // a save pending (a staged charger-test card, its tag not written): Busy
    Vol u; Store& r = *u.s;
    rc::Card e = card(0x301), f2 = card(0x302), prev;
    CHECK_EQ(int(r.put(e)), 0);
    bool had = false;
    CHECK_EQ(int(r.stage(f2, prev, had)), 0);
    CHECK_EQ(int(r.merge_into(f2.card_no, e.card_no)), int(rc::Err::Busy));
    CHECK_EQ(int(r.merge()), 0);
    CHECK_EQ(int(r.merge_into(f2.card_no, e.card_no)), 0);
}

int main() {
    test_a_pid0_scan_on_another_list_keeps_its_own_card();
    test_a_scan_joins_only_a_pd_spec_card();
    test_each_test_writes_its_own_part_in_any_order();
    test_pid0_pairs_group_by_their_list();
    test_pid0_chargers_of_one_vid_stay_apart();
    test_merge_groups_different_lists();
    test_merge_refusals();
    test_merge_then_pdspec_finds_the_tested_card();
    test_repeat_card_get_reads_one_file();
    test_listed_epr_list_saved(7);
    test_listed_epr_list_saved(0);
    test_epr_list_saved_whole(7);
    test_epr_list_saved_whole(0);
    test_each_row_matches_get();
    test_last_spec_follows_the_newest_section();
    test_spec_cap_keeps_the_newest();
    test_spec_true_fail_counts();
    test_spec_section_lifecycle();
    test_dense_v7_section_kept();
    test_run_file_lifecycle();
    test_run_files_capped();
    test_orphan_run_file_is_dropped();
    test_run_refused_at_the_floor();
    test_a_pd_spec_card_keeps_its_run();
    test_run_seen_again();
    test_run_costs();
    test_spec_section_makes_a_card();
    test_spec_section_joins_the_alternate_fp();
    test_own_list_runs_keep_their_own_cards();
    test_numbers_with_lists_rows();
    test_own_list_runs_without_a_tested_card();
    test_one_card_per_charger_by_either_fp();
    test_spec_section_refuses_damage();
    test_spec_section_capped();
    test_spec_section_goes_with_an_evicted_card();
    test_spec_section_power_cut();
    test_spec_save_steps();
    test_spec_burst_after_idle_pre_erase();
    test_spec_save_stepped();
    test_stepped_merge_calls();
    test_spec_stepped_power_cut();
    test_spec_stepped_abandon();
    test_stepped_tag_flush_abandoned();
    test_steps_lifecycle();
    test_steps_capped_at_max();
    test_set_id_fills_only_a_missing_identity();
    test_costs();
    test_stage_then_merge();
    test_stepped_merge();
    test_stepped_merge_full_store();
    test_merge_power_cut_everywhere();
    test_second_stage_merges_the_first();
    test_grow_out_of_its_file_power_cut();
    test_empty_and_first_put();
    test_retest_replaces_and_keeps_name();
    test_rename_keeps_order();
    test_remove();
    test_numbers_are_newest_first();
    test_retests_keep_run_counts();
    test_forty_cards_and_capacity();
    test_identical_run_is_counted_not_stored();
    test_repeat_moves_the_card_to_the_front();
    test_different_run_is_stored_and_resets_the_counter();
    test_noise_within_the_stored_resolution_is_a_repeat();
    test_repeat_keeps_the_name_and_learns_the_identity();
    test_repeat_counters_saturate();
    test_higher_pdp_updates_the_same_card();
    test_power_cut_everywhere();
    test_save_over_cap_ends_at_the_cap();
    test_random_ops_match_a_model();
    test_deep_block_round_trip();
    test_deep_block_follows_rename_and_repeat();
    test_deep_blocks_are_capped_by_maintenance();
    test_xiaomi_section_joins_the_repeat_check();
    test_lists_of_one_charger_are_one_card();
    test_a_cable_alone_is_the_same_entry_a_class_is_not();
    test_a_five_a_card_meets_the_maker_lane();
    test_fourth_list_drops_the_oldest_but_not_the_lead();
    test_older_cards_are_adopted_not_doubled();
    test_a_card_without_a_sidecar_is_a_card_of_its_own();
    test_a_sidecar_left_by_a_cut_never_tags_another_card();
    test_rename_takes_the_whole_group_remove_one_list();
    test_the_tag_is_written_later();
    test_provenance_rides_the_sidecar();
    test_identity_rides_the_sidecar();
    test_card_behind_an_erased_run_comes_back();
    test_the_group_moves_up_with_its_newest_save();
    test_the_row_wears_the_leads_name();
    test_spec_sections_follow_their_list();
    test_staged_list_is_tagged_when_it_merges();
    test_cap_eviction_takes_the_sidecar();
    test_runs_without_identity_stay_as_before();
    test_a_list_without_a_stable_id_is_kept();
    test_two_tools_two_lists_one_card();
    test_pdspec_first_then_the_charger_test();
    test_unknown_vid_keeps_the_fingerprint_key();
    test_an_old_card_is_found_by_its_vid_pid();
    test_same_list_other_charger_is_its_own_card();
    return test_report("test_report_card_store");
}
