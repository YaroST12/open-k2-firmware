// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the append-only ring log on raw flash (k2/core/ringlog.hpp): records survive a rescan in order, a full
// ring refuses an append without erasing, the reserve is kept, the oldest sector goes on wrap, a torn record or sector
// header is skipped and never fatal, and a power cut at any program or erase leaves a readable ring.
#include <cstdio>
#include <string>
#include <vector>

#include "k2/core/lfs_cfg.h"
#include "k2/core/ringlog.hpp"
#include "ramflash.hpp"
#include "test_util.h"

using namespace k2;
using k2test::RamFlash;

namespace {

constexpr std::uint32_t kBase = flash::kRingBase;   // debug ring sectors
constexpr std::uint8_t kKind = 'T';

std::vector<std::uint8_t> payload(unsigned n, unsigned salt) {
    std::vector<std::uint8_t> v(n);
    for (unsigned i = 0; i < n; ++i) v[i] = std::uint8_t(i * 13 + salt * 7 + 1);
    return v;
}

struct Seen {
    std::vector<std::uint32_t> salts;   // the type byte carries the salt the payload was made with
    std::vector<std::uint16_t> lens;
    std::vector<std::uint32_t> seqs;
    bool bad = false;
};

Seen read_all(ringlog::Ring& r) {
    Seen s;
    r.each([&](const ringlog::Record& rec) {
        s.salts.push_back(rec.type);
        s.lens.push_back(rec.len);
        s.seqs.push_back(rec.seq);
        const auto want = payload(rec.len, rec.type);
        // an empty record has no bytes to compare (and an empty vector's data() is null, which memcmp must not get)
        if (rec.len && std::memcmp(rec.data, want.data(), rec.len) != 0) s.bad = true;
        return true;
    });
    return s;
}

bool add(ringlog::Ring& r, unsigned salt, unsigned len, bool reserve = false) {
    const auto p = payload(len, salt);
    // split in an even head and the rest, as the stores do (a header span, then the body)
    const std::size_t a = len >= 4 ? 4 : 0;
    return r.append(std::uint8_t(salt), {p.data(), a}, {p.data() + a, len - a}, reserve);
}

void test_append_and_rescan() {
    RamFlash f;
    {
        ringlog::RingN<4> r(f, kBase, kKind);
        r.scan();
        CHECK_EQ(r.blank(), 4u);
        CHECK_EQ(add(r, 1, 100), 1);
        CHECK_EQ(add(r, 2, 7), 1);     // odd length: padded
        CHECK_EQ(add(r, 3, 0), 1);     // empty record
        CHECK_EQ(r.blank(), 3u);
        CHECK_EQ(r.live(), 1u);
    }
    ringlog::RingN<4> r(f, kBase, kKind);
    r.scan();
    const Seen s = read_all(r);
    CHECK_EQ(s.salts.size(), 3u);
    CHECK_EQ(s.bad, 0);
    CHECK_EQ(s.salts[0], 1u); CHECK_EQ(s.salts[1], 2u); CHECK_EQ(s.salts[2], 3u);
    CHECK_EQ(s.lens[1], 7u);
    CHECK_COND(s.seqs[0] < s.seqs[1] && s.seqs[1] < s.seqs[2]);
    CHECK_EQ(add(r, 4, 10), 1);    // appends continue behind the old ones
    CHECK_EQ(read_all(r).salts.back(), 4u);
}

void test_records_fill_sectors_in_order() {
    RamFlash f;
    ringlog::RingN<4> r(f, kBase, kKind);
    r.scan();
    const unsigned per = ringlog::per_sector(480);
    CHECK_EQ(per, 4u);
    unsigned n = 0;
    while (add(r, n + 1, 480)) ++n;
    CHECK_EQ(n, 4 * per);          // no reserve: every sector is used
    CHECK_EQ(r.blank(), 0u);
    const auto e0 = f.erases;
    CHECK_EQ(add(r, 99, 480), 0);  // full: refused, nothing erased
    CHECK_EQ(f.erases, e0);
    ringlog::RingN<4> q(f, kBase, kKind);
    q.scan();
    const Seen s = read_all(q);
    CHECK_EQ(s.salts.size(), n);
    for (unsigned i = 0; i < n; ++i) CHECK_EQ(s.salts[i], i + 1);
    CHECK_EQ(s.bad, 0);
}

void test_reserve_is_kept_for_the_caller() {
    RamFlash f;
    ringlog::RingN<3> r(f, kBase, kKind, 1);
    r.scan();
    unsigned n = 0;
    while (add(r, n + 1, 1000)) ++n;
    CHECK_EQ(n, 2u * ringlog::per_sector(1000));   // the last blank sector is not taken
    CHECK_EQ(r.blank(), 1u);
    CHECK_EQ(add(r, 50, 1000, true), 1);           // the caller's own use of the reserve (carrying records forward)
    CHECK_EQ(r.blank(), 0u);
}

void test_wrap_erases_the_oldest_sector() {
    RamFlash f;
    ringlog::RingN<3> r(f, kBase, kKind);
    r.scan();
    unsigned salt = 1;
    for (int round = 0; round < 7; ++round) {
        while (add(r, salt, 900)) ++salt;
        const std::uint32_t t = r.tail();
        CHECK_COND(t != 0);
        CHECK_EQ(r.erase(t), 1);
        CHECK_EQ(r.blank(), 1u);
    }
    ringlog::RingN<3> q(f, kBase, kKind);
    q.scan();
    const Seen s = read_all(q);
    CHECK_EQ(s.salts.size(), 2u * ringlog::per_sector(900));   // two full sectors survive, the newest
    for (std::size_t i = 1; i < s.salts.size(); ++i) CHECK_EQ(s.salts[i], s.salts[i - 1] + 1);
    CHECK_EQ(s.salts.back(), salt - 1);
    CHECK_EQ(s.bad, 0);
}

// A record torn by a power cut is skipped by its length; the records around it are intact and the ring goes on.
void test_torn_record_is_skipped() {
    RamFlash f;
    ringlog::RingN<2> r(f, kBase, kKind);
    r.scan();
    CHECK_EQ(add(r, 1, 300), 1);
    f.cut_after(1);                  // header written, the payload torn half way
    CHECK_EQ(add(r, 2, 300), 0);
    f.revive();
    ringlog::RingN<2> q(f, kBase, kKind);
    q.scan();
    CHECK_EQ(read_all(q).salts.size(), 1u);
    CHECK_EQ(add(q, 3, 300), 1);
    ringlog::RingN<2> z(f, kBase, kKind);
    z.scan();
    const Seen s = read_all(z);
    CHECK_EQ(s.salts.size(), 2u);
    CHECK_EQ(s.salts[0], 1u); CHECK_EQ(s.salts[1], 3u);
    CHECK_EQ(s.bad, 0);
}

// A sector whose header was torn (or that holds anything not ours) is Dirty: never appended to, erased by maintenance.
void test_dirty_sectors() {
    RamFlash f;
    ringlog::RingN<3> r(f, kBase, kKind);
    r.scan();
    f.cut_after(0);                  // the very first program (the sector header) is torn
    CHECK_EQ(add(r, 1, 100), 0);
    f.revive();
    std::uint8_t junk[4] = {1, 2, 3, 4};
    f.program(kBase + 2 * flash::kSectorSize + 100, junk);   // a stray write in another sector
    ringlog::RingN<3> q(f, kBase, kKind);
    q.scan();
    CHECK_EQ(q.dirty(), 2u);
    CHECK_EQ(q.blank(), 1u);
    CHECK_EQ(add(q, 2, 100), 1);
    const std::uint32_t d = q.first_dirty();
    CHECK_COND(d != 0);
    CHECK_EQ(q.erase(d), 1);
    CHECK_EQ(q.dirty(), 1u);
    // another kind's sector is not ours either
    ringlog::RingN<3> other(f, kBase, 'X');
    other.scan();
    CHECK_EQ(other.live(), 0u);
    CHECK_EQ(other.dirty(), 2u);
}

// Sectors on the skip mask are neither read nor written (the migration's view of blocks the old volume still uses).
void test_skip_mask() {
    RamFlash f;
    std::uint8_t junk[4] = {1, 2, 3, 4};
    f.program(kBase + 100, junk);
    ringlog::RingN<3> r(f, kBase, kKind);
    r.scan(0b001);
    CHECK_EQ(r.dirty(), 0u);
    CHECK_EQ(r.blank(), 2u);
    while (add(r, 1, 1500)) {}
    CHECK_COND(f.view(kBase)[100] == 1);   // untouched
}

// Bytes in the free part of a sector that are not blank (an erase cut short can leave them): the sector is closed and the
// record goes to the next one.
void test_non_blank_tail_closes_the_sector() {
    RamFlash f;
    ringlog::RingN<2> r(f, kBase, kKind);
    r.scan();
    CHECK_EQ(add(r, 1, 100), 1);
    std::uint8_t junk[2] = {0, 0};
    f.program(kBase + 1500, junk);
    ringlog::RingN<2> q(f, kBase, kKind);
    q.scan();
    CHECK_EQ(add(q, 2, 1600), 1);
    CHECK_EQ(q.blank(), 0u);
    const Seen s = read_all(q);
    CHECK_EQ(s.salts.size(), 2u);
    CHECK_EQ(s.bad, 0);
}

// Power cut at every program and erase of a long sequence of appends with wraps: after any cut the ring rescans, shows a
// gap-free run of the records written (the newest maybe lost, never a torn one), and takes appends again.
void test_power_cut_sweep() {
    auto run = [](RamFlash& f, int& done) {
        ringlog::RingN<3> r(f, kBase, kKind);
        r.scan();
        for (unsigned salt = 1; salt <= 30; ++salt) {
            if (r.blank() == 0) {
                if (!r.erase(r.tail())) return false;
            }
            if (!add(r, salt, 400 + salt * 10)) return false;
            ++done;
        }
        return true;
    };
    RamFlash ref;
    int n = 0;
    CHECK_EQ(run(ref, n), 1);
    const int total = ref.ops();
    int failures = 0;
    for (int cut = 0; cut < total; ++cut) {
        RamFlash f;
        f.cut_after(cut);
        int done = 0;
        run(f, done);
        f.revive();
        ringlog::RingN<3> r(f, kBase, kKind);
        r.scan();
        const Seen s = read_all(r);
        bool ok = !s.bad;
        for (std::size_t i = 1; i < s.salts.size(); ++i) ok = ok && s.salts[i] == s.salts[i - 1] + 1;
        if (!s.salts.empty()) ok = ok && s.salts.back() <= unsigned(done + 1) && s.salts.back() >= unsigned(done);
        if (done > 0 && s.salts.empty()) ok = false;
        // the ring goes on: maintenance, then an append
        if (r.first_dirty()) r.erase(r.first_dirty());
        if (r.blank() == 0) r.erase(r.tail());
        ok = ok && add(r, 77, 300);
        if (!ok) {
            ++failures;
            if (failures < 5) std::printf("cut %d: done=%d seen=%zu last=%u\n", cut, done, s.salts.size(), s.salts.empty() ? 0 : s.salts.back());
        }
    }
    CHECK_EQ(failures, 0);
}

// The run-time CRCs (zero-wait tables: CRC-16 nibbles, littlefs CRC-32 bytes) against the check values and the compile-time bitwise CRC-16.
void test_fast_crcs() {
    static constexpr std::uint8_t kCheck[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    static_assert(ringlog::crc16(0xFFFF, kCheck) == 0x29B1);   // CRC-16/CCITT-FALSE check value, the bitwise path
    volatile std::uint8_t sink = 0;                             // keeps the run-time path
    std::vector<std::uint8_t> v(kCheck, kCheck + sizeof kCheck);
    v[0] = std::uint8_t(v[0] + sink);
    CHECK_EQ(ringlog::crc16(0xFFFF, v), 0x29B1);
    CHECK_EQ(k2_lfs_crc(0xFFFFFFFFu, v.data(), v.size()) ^ 0xFFFFFFFFu, 0xCBF43926u);   // CRC-32 check value
    std::vector<std::uint8_t> big = payload(2048, 7);
    std::uint16_t bits = 0xFFFF;
    for (std::uint8_t b : big) bits = ringlog::crc16_bits(bits, b, 8);
    CHECK_EQ(ringlog::crc16(0xFFFF, big), bits);
    CHECK_EQ(ringlog::crc16(0x1234, {big.data(), 0}), 0x1234);
    std::uint32_t bit32 = 0xFFFFFFFFu;   // littlefs's CRC-32 against a bitwise one, whole and in two calls (as littlefs chains it)
    for (std::uint8_t b : big) {
        bit32 ^= b;
        for (int k = 0; k < 8; ++k) bit32 = (bit32 & 1u) ? (bit32 >> 1) ^ 0xEDB88320u : bit32 >> 1;
    }
    CHECK_EQ(k2_lfs_crc(0xFFFFFFFFu, big.data(), big.size()), bit32);
    CHECK_EQ(k2_lfs_crc(k2_lfs_crc(0xFFFFFFFFu, big.data(), 777), big.data() + 777, big.size() - 777), bit32);
    CHECK_EQ(k2_lfs_crc(0x1234u, nullptr, 0), 0x1234u);
}

// append_fill: the body asked in chunks gives the same record as append(); odd lengths, chunk edges, the largest payload.
void test_append_fill() {
    RamFlash f;
    ringlog::RingN<4> r(f, kBase, kKind);
    r.scan();
    struct Src { std::vector<std::uint8_t> p; unsigned calls = 0; std::size_t biggest = 0; };
    const auto fill = [](void* c, std::size_t off, std::span<std::uint8_t> out) {
        Src& s = *static_cast<Src*>(c);
        ++s.calls;
        if (out.size() > s.biggest) s.biggest = out.size();
        std::memcpy(out.data(), s.p.data() + 4 + off, out.size());
    };
    const unsigned lens[] = {4, 5, 67, 68, 69, 133, ringlog::kMaxPayload};
    unsigned salt = 10;
    for (unsigned len : lens) {
        Src s{payload(len, salt)};
        CHECK_EQ(r.append_fill(std::uint8_t(salt), {s.p.data(), 4}, len - 4, fill, &s), 1);
        CHECK_EQ(s.biggest <= ringlog::Ring::kFillChunk, true);
        CHECK_EQ(s.calls, unsigned((len - 4 + ringlog::Ring::kFillChunk - 1) / ringlog::Ring::kFillChunk));
        ++salt;
    }
    Src big{payload(ringlog::kMaxPayload + 1, 1)};
    CHECK_EQ(r.append_fill(1, {big.p.data(), 4}, ringlog::kMaxPayload - 3, fill, &big), 0);   // one byte too long
    CHECK_EQ(r.append_fill(1, {big.p.data(), 3}, 4, fill, &big), 0);                         // odd head
    ringlog::RingN<4> q(f, kBase, kKind);
    q.scan();
    const Seen s = read_all(q);
    CHECK_EQ(s.salts.size(), std::size(lens));
    CHECK_EQ(s.bad, false);
    for (std::size_t k = 0; k < s.lens.size() && k < std::size(lens); ++k) CHECK_EQ(s.lens[k], lens[k]);
}

// fits() answers what append() then does; intact() tells a torn record from a whole one.
void test_fits_and_intact() {
    RamFlash f;
    ringlog::RingN<2> r(f, kBase, kKind);
    r.scan();
    CHECK_EQ(r.fits({ringlog::kMaxPayload}), true);
    CHECK_EQ(r.fits({ringlog::kMaxPayload, ringlog::kMaxPayload}), true);
    CHECK_EQ(r.fits({ringlog::kMaxPayload, ringlog::kMaxPayload, 0}), false);
    CHECK_EQ(r.fits({ringlog::kMaxPayload + 1}), false);
    unsigned salt = 1, mismatches = 0;
    for (unsigned k = 0; k < 60; ++k) {
        const unsigned len = (k * 97 + 13) % 600;
        const bool want = r.fits({len});
        const bool want2 = r.fits({len, 0});
        const bool got = add(r, salt++ & 0xFF, len);
        if (want != got) ++mismatches;
        if (want2 && !r.fits({0})) ++mismatches;   // the second record still fits behind the first
    }
    CHECK_EQ(mismatches, 0u);
    // a torn last record: each(check = false) still visits it, intact() says no
    RamFlash g;
    ringlog::RingN<2> t(g, kBase, kKind);
    t.scan();
    CHECK_EQ(add(t, 1, 100), 1);
    g.cut_after(1);                 // the header goes in, the payload is torn
    CHECK_EQ(add(t, 2, 100), 0);
    g.revive();
    ringlog::RingN<2> u(g, kBase, kKind);
    u.scan();
    unsigned seen = 0, whole = 0;
    u.each([&](const ringlog::Record& rec) { ++seen; whole += u.intact(rec); return true; }, false);
    CHECK_EQ(seen, 2u);
    CHECK_EQ(whole, 1u);
}

}  // namespace

int main() {
    test_append_fill();
    test_fits_and_intact();
    test_fast_crcs();
    test_append_and_rescan();
    test_records_fill_sectors_in_order();
    test_reserve_is_kept_for_the_caller();
    test_wrap_erases_the_oldest_sector();
    test_torn_record_is_skipped();
    test_dirty_sectors();
    test_skip_mask();
    test_non_blank_tail_closes_the_sector();
    test_power_cut_sweep();
    return test_report("test_ringlog");
}
