// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Transition capture store (k2/pd/transcap_store.hpp) in the debug ring, on a RAM flash that can lose power at any program
// or erase, beside the Black Box captures older firmware left there.
#include <memory>
#include <vector>

#include "k2/core/bbstore.hpp"
#include "k2/pd/transcap_store.hpp"
#include "ramflash.hpp"
#include "tier.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::transcap;
using Rec = Recorder<1920, 64>;

struct Vol {
    k2test::RamFlash flash;
    std::unique_ptr<ringlog::RingN<flash::kBbRingSectors>> ring;
    std::unique_ptr<Store> s;
    Vol() { reboot(); }
    void reboot() {
        s.reset();
        ring = std::make_unique<ringlog::RingN<flash::kBbRingSectors>>(flash, flash::kBbRingBase, flash::kBbRingKind);
        ring->scan();
        s = std::make_unique<Store>(*ring);
    }
};

static Rec trace(unsigned salt, std::size_t n = 1200) {
    Rec r;
    r.arm();
    std::uint32_t t = 5'000'000 + salt;
    unsigned seed = salt + 1;
    for (std::size_t i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        t += 1000 + ((seed >> 16) % 9 == 0 ? 130 : 0);
        r.push({t, std::uint16_t(i < n / 2 ? 3300 + (seed >> 20) % 3 : 3300 - (i - n / 2) * 4), std::uint8_t(90 + (seed >> 24) % 2), 7});
    }
    r.mark(5'000'000 + 2000, Mark::TxRequest, 2, 3300);
    r.mark(5'000'000 + 2600, Mark::Accept, 2);
    r.trigger(t, Reason::ShutOff);
    return r;
}

static std::vector<std::uint8_t> read_all(Store& s, std::uint32_t seq) {
    std::vector<std::uint8_t> out;
    std::array<std::uint8_t, 100> b;
    for (std::uint32_t off = 0;; off += 100) {
        std::size_t n = 0;
        if (s.read(seq, off, b, n) != Err::Ok || n == 0) break;
        out.insert(out.end(), b.begin(), b.begin() + n);
    }
    return out;
}

static bool decodes(const std::vector<std::uint8_t>& bytes, std::size_t samples) {
    std::vector<Sample> sm(1920);
    std::vector<Marker> mk(64);
    Decoded d;
    return decode(bytes, sm, mk, d) && d.n_samples == samples;
}

static void test_meta_pack_roundtrip() {
    Meta m;
    m.seq = 0xA1B2C3D4; m.run_id = 77; m.step = 513; m.reason = Reason::NoPsRdy;
    m.thumb.vmax_mv = 20000; m.thumb.accept_col = 33; m.thumb.trig_col = 90;
    for (std::size_t c = 0; c < kThumbCols; c++) { m.thumb.lo[c] = std::uint8_t(c); m.thumb.hi[c] = std::uint8_t(255 - c); }
    std::array<std::uint8_t, kMetaBytes> b;
    pack_meta(m, b);
    Meta g;
    CHECK_EQ(unpack_meta(b, g), true);
    CHECK_EQ(g.seq, 0xA1B2C3D4u); CHECK_EQ(g.run_id, 77); CHECK_EQ(g.step, 513);
    CHECK_EQ(int(g.reason), int(Reason::NoPsRdy));
    CHECK_EQ(g.thumb.vmax_mv, 20000); CHECK_EQ(g.thumb.accept_col, 33); CHECK_EQ(g.thumb.trig_col, 90);
    CHECK_EQ(g.thumb.lo[5], 5); CHECK_EQ(g.thumb.hi[5], 250);
    b[0] = 'X';
    CHECK_EQ(unpack_meta(b, g), false);
    CHECK_EQ(unpack_meta({b.data(), 10}, g), false);
}

static void test_save_list_find_and_read_back() {
    Vol v;
    const Rec r = trace(1);
    std::uint32_t seq = 0;
    CHECK_EQ(int(v.s->save(r, 42, 7, seq)), int(Err::Ok));
    CHECK_EQ(seq, 1);
    std::array<Meta, 8> l;
    CHECK_EQ(v.s->list(l), 1);
    CHECK_EQ(l[0].run_id, 42); CHECK_EQ(l[0].step, 7); CHECK_EQ(int(l[0].reason), int(Reason::ShutOff));
    Meta f;
    CHECK_EQ(v.s->find(42, 7, f), true);
    CHECK_EQ(v.s->find(42, 8, f), false);
    CHECK_EQ(v.s->find(43, 7, f), false);
    // The stored stream decodes to the same capture, also after a reboot.
    v.reboot();
    const auto bytes = read_all(*v.s, seq);
    std::uint32_t sz = 0;
    CHECK_EQ(v.s->size(seq, sz), true);
    CHECK_EQ(sz, bytes.size());
    CHECK_COND(bytes.size() > ringlog::kMaxPayload);   // more than one chunk
    std::vector<Sample> sm(1920);
    std::vector<Marker> mk(64);
    Decoded d;
    CHECK_EQ(decode(bytes, sm, mk, d), true);
    CHECK_EQ(d.n_samples, 1200);
    CHECK_EQ(sm[600].vbus_mv, r.sample(600).vbus_mv);
    CHECK_EQ(sm[1199].t_us, r.sample(1199).t_us);
    CHECK_EQ(int(d.reason), int(Reason::ShutOff));
}

// The ring is full after a few captures: each new one erases the oldest sectors. The newest kMaxStored are listed, each
// whole; the dropped ones read as absent.
static void test_newest_replaces_oldest() {
    Vol v;
    std::uint32_t seq = 0;
    for (unsigned i = 0; i < 12; i++) CHECK_EQ(int(v.s->save(trace(i), 100 + i, std::uint16_t(i), seq)), int(Err::Ok));
    CHECK_COND(v.s->erased() > 0);
    std::array<Meta, 16> l;
    const std::size_t n = v.s->list(l);
    CHECK_EQ(n, kMaxStored);
    CHECK_EQ(l[0].seq, 12u);   // newest first
    for (std::size_t i = 0; i < n; i++) CHECK_EQ(decodes(read_all(*v.s, l[i].seq), 1200), true);
    CHECK_EQ(read_all(*v.s, 1).size(), 0u);
    Meta m;
    CHECK_EQ(v.s->get(1, m), false);
    CHECK_EQ(v.ring->dirty(), 0u);
}

static void test_clear() {
    Vol v;
    std::uint32_t seq = 0;
    v.s->save(trace(1), 1, 1, seq);
    v.s->save(trace(2), 1, 2, seq);
    CHECK_EQ(int(v.s->clear()), int(Err::Ok));
    std::array<Meta, 8> l;
    CHECK_EQ(v.s->list(l), 0);
    v.reboot();
    CHECK_EQ(v.s->list(l), 0);
    v.s->save(trace(3), 1, 3, seq);
    CHECK_EQ(seq, 3);
    CHECK_EQ(v.s->list(l), 1);
}

static void test_sequence_continues_after_reboot() {
    Vol v;
    std::uint32_t seq = 0;
    v.s->save(trace(1), 1, 1, seq);
    v.reboot();
    v.s->save(trace(2), 1, 2, seq);
    CHECK_EQ(seq, 2);
}

// Older firmware kept Black Box captures (record type 1) in the same ring. The boot purge erases the sectors that hold only
// such records; transition captures, in their own sectors or beside a leftover capture, stay found and whole.
static void test_boot_purge_keeps_transition_captures() {
    Vol v;
    const std::vector<std::uint8_t> big(1800, 0x11), small(600, 0x22);
    CHECK_EQ(v.ring->append(bbstore::kRecCapture, big), true);     // a sector of its own
    CHECK_EQ(v.ring->append(bbstore::kRecCapture, big), true);     // and another
    std::uint32_t seq = 0;
    CHECK_EQ(int(v.s->save(trace(1), 9, 2, seq)), int(Err::Ok));
    CHECK_EQ(v.ring->append(bbstore::kRecCapture, small), true);   // behind the transition capture: a shared sector
    v.reboot();
    const bbstore::Purge p = bbstore::purge_captures(*v.ring);
    CHECK_EQ(p.records, 3u);
    CHECK_EQ(p.erased, 2u);
    CHECK_EQ(p.left, 1u);
    unsigned caps = 0;
    v.ring->each([&](const ringlog::Record& r) { caps += r.type == bbstore::kRecCapture; return true; });
    CHECK_EQ(caps, p.left);
    v.reboot();
    CHECK_EQ(bbstore::purge_captures(*v.ring).erased, 0u);   // the next boot erases nothing more
    Meta m;
    CHECK_EQ(v.s->find(9, 2, m), true);
    CHECK_EQ(decodes(read_all(*v.s, m.seq), 1200), true);
    CHECK_EQ(int(v.s->save(trace(2), 9, 3, seq)), int(Err::Ok));   // and the ring takes new ones
}

// Power cut at every program and erase of a save onto a full ring: afterwards the store lists only whole captures, the
// new one complete or not at all, and the next save works.
static void test_power_cut_sweep() {
    const auto fill = [](Vol& v) {
        std::uint32_t seq = 0;
        for (unsigned i = 0; i < 7; i++) v.s->save(trace(i), 1, std::uint16_t(i), seq);
    };
    int total = 0;
    {
        Vol v;
        fill(v);
        const int o0 = v.flash.ops();
        std::uint32_t seq = 0;
        CHECK_EQ(int(v.s->save(trace(20), 1, 20, seq)), int(Err::Ok));
        total = v.flash.ops() - o0;
    }
    CHECK_EQ(total > 4, true);
    int complete = 0, absent = 0;
    for (int cut = 0; cut <= total; cut += full_gate() || cut + 6 > total ? 1 : 3) {
        Vol v;
        fill(v);
        std::uint32_t seq = 0;
        v.flash.cut_after(cut);
        v.s->save(trace(20), 1, 20, seq);
        v.flash.revive();
        v.reboot();
        std::array<Meta, 16> l;
        const std::size_t n = v.s->list(l);
        CHECK_COND(n >= 1);
        bool have = false;
        for (std::size_t i = 0; i < n; i++) {
            CHECK_EQ(decodes(read_all(*v.s, l[i].seq), 1200), true);   // a listed capture is always whole
            have |= l[i].step == 20;
        }
        (have ? complete : absent)++;
        std::uint32_t s2 = 0;
        CHECK_EQ(int(v.s->save(trace(21), 1, 21, s2)), int(Err::Ok));   // the ring is still usable
        Meta m;
        CHECK_EQ(v.s->find(1, 21, m), true);
    }
    CHECK_EQ(complete > 0 && absent > 0, true);
}

// The older layout's debug ring had 16 sectors; its top four are the journal's stage now. Captures written there under the old
// layout (a chunk, a meta or a head sector in the top four) are not read through the 12-sector ring: every capture it still
// lists reads back whole, the rest are gone, and new captures go on.
static void test_old_16_sector_ring_read_as_12() {
    k2test::RamFlash flash;
    std::vector<std::uint32_t> old_seqs;
    {
        ringlog::RingN<16> old(flash, flash::kBbRingBase, flash::kBbRingKind);
        old.scan();
        Store s(old);
        for (unsigned k = 0; k < 9; k++) {
            std::uint32_t seq = 0;
            CHECK_EQ(int(s.save(trace(100 + k), 50 + k, k, seq)), int(Err::Ok));
        }
        std::array<Meta, 8> l;
        const std::size_t n = s.list(l);
        for (std::size_t i = 0; i < n; i++) old_seqs.push_back(l[i].seq);
        unsigned top = 0;
        for (unsigned i = flash::kBbRingSectors; i < 16; i++) top += old.state(i) != ringlog::Sec::Blank;
        CHECK_EQ(top, 16u - flash::kBbRingSectors);   // the old ring did write the top four
    }
    const std::uint32_t top0 = flash::kBbRingBase + flash::kBbRingSectors * ringlog::kSector;
    const std::vector<std::uint8_t> top(flash.view(top0), flash.view(top0) + (16 - flash::kBbRingSectors) * ringlog::kSector);
    ringlog::RingN<flash::kBbRingSectors> ring(flash, flash::kBbRingBase, flash::kBbRingKind);
    ring.scan();
    Store s(ring);
    std::array<Meta, 8> l;
    const std::size_t n = s.list(l);
    bool newest = false;
    for (std::size_t i = 0; i < n; i++) newest |= l[i].seq == old_seqs.front();
    CHECK_EQ(newest, false);                           // the newest capture lay in the top four: gone (older ones may stay)
    for (std::size_t i = 0; i < n; i++) CHECK_COND(decodes(read_all(s, l[i].seq), 1200));   // listed = whole
    std::uint32_t seq = 0;
    CHECK_EQ(int(s.save(trace(7), 99, 1, seq)), int(Err::Ok));
    CHECK_COND(seq > old_seqs.front());
    CHECK_COND(decodes(read_all(s, seq), 1200));
    for (std::size_t i = 0; i < top.size(); i++)   // nothing of the new ring lands in the stage's sectors
        if (flash.view(top0)[i] != top[i]) { CHECK_COND(false); break; }
}

int main() {
    test_meta_pack_roundtrip();
    test_save_list_find_and_read_back();
    test_newest_replaces_oldest();
    test_clear();
    test_sequence_continues_after_reboot();
    test_boot_purge_keeps_transition_captures();
    test_power_cut_sweep();
    test_old_16_sector_ring_read_as_12();
    return test_report("test_transcap_store");
}
