// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the twin library (k2::twin::Library): one file per twin on littlefs, the record codec with its version
// byte and CRC, and learning a twin from Identify or from a sniffed Request. Over a RAM disk that models NOR flash and
// can lose power at any program or erase.
#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <vector>

#include "k2/twin/learn.hpp"
#include "k2/twin/library.hpp"
#include "ramdisk.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::twin;

namespace {

constexpr std::uint32_t kBlocks = 96;

struct Vol {
    k2test::RamDisk d{kBlocks};
    fs::Fs f{d, kBlocks};
    Vol() { bool fm; f.mount_or_format(fm); }
};

Twin pixel(const char* name = "") {
    Twin t;
    std::strncpy(t.name.data(), name, kNameMax);
    t.vid = 0x18D1;
    t.pid = 0x4EE1;
    t.id_hi = (2u << 4);   // UFP type 2: peripheral
    t.pd_rev = 2;
    t.num_pdos = 3;
    t.pdos = {0x3601912C, 0x0002D12C, 0xC0DC323C};
    return t;
}

std::vector<std::uint8_t> seqs(const Library& l) {
    std::array<std::uint8_t, kCapacity + 1> s{};
    const unsigned n = l.list(s);
    return {s.begin(), s.begin() + n};
}

std::string name_of(const Library& l, std::uint8_t seq) {
    Twin t;
    return l.get(seq, t) ? std::string(t.name.data()) : std::string("<missing>");
}

}  // namespace

static void test_codec_roundtrip() {
    Twin t = pixel("My Pixel");
    t.rdo = 0x4002D12C | (6u << 28);
    t.rdo_pdo = 0xC0DC323C;
    std::array<std::uint8_t, kMaxFileBytes> b{};
    const std::size_t n = encode(t, 7, b);
    CHECK_EQ(n, kHeaderBytes + 3 * 4 + 8 + 2);   // header, three sink PDOs, the Request pair, CRC
    CHECK_EQ(b[0], 'K');
    CHECK_EQ(b[1], '2');
    CHECK_EQ(b[2], 'T');
    CHECK_EQ(b[3], kVersion1);
    std::uint8_t seq = 0;
    Twin u;
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(seq, 7);
    CHECK_STR(u.name.data(), "My Pixel");
    CHECK_EQ(u.vid, 0x18D1);
    CHECK_EQ(u.pid, 0x4EE1);
    CHECK_EQ(u.id_hi, 0x20);
    CHECK_EQ(u.ufp_type(), 2);
    CHECK_EQ(u.pd_rev, 2);
    CHECK_EQ(u.num_pdos, 3);
    CHECK_EQ(u.pdos[2], 0xC0DC323Cu);
    CHECK_EQ(u.rdo, t.rdo);
    CHECK_EQ(u.rdo_pdo, t.rdo_pdo);
    // without a Request the pair is not stored; with seven PDOs and a Request the file is as big as it gets
    t.rdo = t.rdo_pdo = 0;
    CHECK_EQ(encode(t, 1, b), kHeaderBytes + 3 * 4 + 2);
    t.num_pdos = 7;
    t.rdo = 1;
    t.rdo_pdo = 2;
    CHECK_EQ(encode(t, 1, b), kMaxV1Bytes);   // no USB blocks: still a version 1 record
    std::array<std::uint8_t, 10> small{};
    CHECK_EQ(encode(t, 1, small), std::size_t(0));   // no room: nothing written
    // a full 24-character name has no terminator in the file and still reads back whole
    Twin w = pixel("abcdefghijklmnopqrstuvwx");
    const std::size_t m = encode(w, 1, b);
    CHECK_EQ(int(decode({b.data(), m}, seq, u)), int(Dec::Ok));
    CHECK_STR(u.name.data(), "abcdefghijklmnopqrstuvwx");
}

static void test_codec_guards() {
    Twin t = pixel("x");
    std::array<std::uint8_t, kMaxFileBytes> b{};
    const std::size_t n = encode(t, 3, b);
    std::uint8_t seq;
    Twin u;
    // every single flipped bit is caught: by the CRC, or by the magic / version byte it hits first
    for (std::size_t i = 0; i < n; i++) {
        auto c = b;
        c[i] ^= 0x10;
        CHECK_COND(decode({c.data(), n}, seq, u) != Dec::Ok);
    }
    // a record from a newer build (version 9) is refused, not guessed at, even with a valid CRC
    auto c = b;
    c[3] = 9;
    const std::uint16_t crc = bbstore::crc16(0xFFFF, {c.data(), n - 2});
    c[n - 2] = std::uint8_t(crc);
    c[n - 1] = std::uint8_t(crc >> 8);
    CHECK_EQ(int(decode({c.data(), n}, seq, u)), int(Dec::Version));
    // a PDO count over seven with a valid CRC is invalid, a truncated file is short
    c = b;
    c[kOffNumPdos] = 8;
    const std::uint16_t crc2 = bbstore::crc16(0xFFFF, {c.data(), n - 2});
    c[n - 2] = std::uint8_t(crc2);
    c[n - 1] = std::uint8_t(crc2 >> 8);
    CHECK_EQ(int(decode({c.data(), n}, seq, u)), int(Dec::Invalid));
    CHECK_EQ(int(decode({b.data(), n - 5}, seq, u)), int(Dec::Short));
    CHECK_EQ(int(decode({b.data(), std::size_t(3)}, seq, u)), int(Dec::Short));
    c = b;
    c[0] = 'X';
    CHECK_EQ(int(decode({c.data(), n}, seq, u)), int(Dec::Magic));
}

// The version 1 byte layout is a promise to every build that wrote one: this record must keep reading, bit for bit.
static void test_codec_v1_golden() {
    static const std::array<std::uint8_t, 56> kGolden = {
        'K', '2', 'T', 1,                // magic, version
        5,                               // seq
        1,                               // flags: b0 a Request follows the PDOs
        0xD1, 0x18,                      // VID 0x18D1
        0xE1, 0x4E,                      // PID 0x4EE1
        0x20, 0x00,                      // ID Header bits 31:23: UFP type 2
        2,                               // wire revision: PD 3.x
        2,                               // two sink PDOs
        'P', 'i', 'x', 'e', 'l', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,   // name, 24 bytes
        0x2C, 0x91, 0x01, 0x36,          // sink PDO 1 0x3601912C
        0x2C, 0xD1, 0x02, 0x00,          // sink PDO 2 0x0002D12C
        0x2C, 0xD1, 0x02, 0x60,          // the Request, 0x6002D12C
        0x3C, 0x32, 0xDC, 0xC0,          // the source PDO it pointed at, 0xC0DC323C
        0x1A, 0x40,                      // CRC16 CCITT (init 0xFFFF) over everything above, little endian
    };
    std::uint8_t seq = 0;
    Twin t;
    CHECK_EQ(int(decode(kGolden, seq, t)), int(Dec::Ok));
    CHECK_EQ(seq, 5);
    CHECK_STR(t.name.data(), "Pixel");
    CHECK_EQ(t.vid, 0x18D1);
    CHECK_EQ(t.pid, 0x4EE1);
    CHECK_EQ(t.id_hi, 0x20);
    CHECK_EQ(t.pd_rev, 2);
    CHECK_EQ(t.num_pdos, 2);
    CHECK_EQ(t.pdos[0], 0x3601912Cu);
    CHECK_EQ(t.pdos[1], 0x0002D12Cu);
    CHECK_EQ(t.rdo, 0x6002D12Cu);
    CHECK_EQ(t.rdo_pdo, 0xC0DC323Cu);
    // and the writer still produces exactly those bytes
    std::array<std::uint8_t, kMaxFileBytes> b{};
    const std::size_t n = encode(t, 5, b);
    CHECK_EQ(n, kGolden.size());
    CHECK_EQ(std::memcmp(b.data(), kGolden.data(), kGolden.size()), 0);
}

static void test_library_basic() {
    Vol v;
    Library l(v.f);
    CHECK_EQ(l.count(), 0u);
    const Result r = l.save(pixel("My Pixel"));
    CHECK_EQ(int(r.err), int(Err::Ok));
    CHECK_EQ(r.seq, 1);
    CHECK_EQ(r.existed ? 1 : 0, 0);
    Twin t;
    CHECK_EQ(l.get(1, t) ? 1 : 0, 1);
    CHECK_STR(t.name.data(), "My Pixel");
    CHECK_EQ(t.pdos[1], 0x0002D12Cu);
    CHECK_EQ(l.get(2, t) ? 1 : 0, 0);
    // a second device gets the next number; a name is unique, ignoring case
    Twin o = pixel("my pixel");
    o.vid = 0x05AC;
    CHECK_EQ(l.save(o).seq, 2);
    CHECK_STR(name_of(l, 2).c_str(), "my pixel 2");
    // the state lives in the volume only
    Library l2(v.f);
    CHECK_EQ(l2.count(), 2u);
    CHECK_EQ(seqs(l2).size(), 2u);
    CHECK_EQ(l2.find(0x05AC, 0x4EE1), 2);
    CHECK_EQ(l2.find(0x18D1, 0x4EE1), 1);
    CHECK_EQ(l2.find(0x1234, 0x5678), 0);
    CHECK_EQ(l2.find(0, 0), 0);
    // both twins pack into /twin/00.pk (inline, 0 data blocks)
    CHECK_EQ(v.f.exists("/twin/00.pk") ? 1 : 0, 1);
    std::array<std::uint8_t, packstore::kWork> work{};
    const packstore::Stats st = l.db().stats(work);
    CHECK_EQ(st.files, 1u);
    CHECK_EQ(st.records, 2u);
    CHECK_EQ(st.blocks, 0u);
    CHECK_EQ(st.bytes, 2u * (kHeaderBytes + 3 * 4 + 2 + packstore::kOverhead));
    // an invalid twin (a name that breaks the rule, too many PDOs) is not saved
    Twin bad = pixel("bad/name");
    CHECK_EQ(int(l.save(bad).err), int(Err::Invalid));
    bad = pixel("ok");
    bad.num_pdos = 8;
    CHECK_EQ(int(l.save(bad).err), int(Err::Invalid));
    CHECK_EQ(l.count(), 2u);
}

// A volume down to the journal floor refuses a new twin with Floor ("storage full"); an update in place still saves.
static void test_library_floor() {
    Vol v;
    Library l(v.f);
    CHECK_EQ(int(l.save(pixel("My Pixel")).err), int(Err::Ok));
    std::array<std::uint8_t, 4096> blk{};
    for (int i = 0; v.f.keeps_floor() && i < 64; i++) {
        char p[16];
        std::snprintf(p, sizeof p, "/fill%d", i);
        CHECK_EQ(int(v.f.write_file(p, blk)), int(k2::fs::Err::Ok));
    }
    CHECK_EQ(v.f.keeps_floor() ? 1 : 0, 0);
    Twin o = pixel("Other");
    o.vid = 0x05AC;
    CHECK_EQ(int(l.save(o).err), int(Err::Floor));
    CHECK_STR(err_name(Err::Floor), "storage full");
    CHECK_EQ(l.count(), 1u);
    Twin same = pixel("My Pixel");
    same.pdos[1] = 0x0002D0C8u;
    CHECK_EQ(int(l.save(same).err), int(Err::Ok));
}

static void test_library_capacity_delete_rename() {
    Vol v;
    Library l(v.f);
    for (unsigned i = 0; i < kCapacity; i++) {
        Twin t = pixel();
        t.vid = std::uint16_t(0x1000 + i);
        CHECK_EQ(int(l.save(t).err), int(Err::Ok));
    }
    CHECK_EQ(l.count(), kCapacity);
    Twin extra = pixel();
    extra.vid = 0x2000;
    CHECK_EQ(int(l.save(extra).err), int(Err::Full));
    CHECK_EQ(l.count(), kCapacity);
    // the same device again is an update, not a new twin: it still works on a full library
    Twin again = pixel();
    again.vid = 0x1003;
    again.pdos[2] = 0xC0DC3264;
    const Result u = l.save(again);
    CHECK_EQ(int(u.err), int(Err::Ok));
    CHECK_EQ(u.existed ? 1 : 0, 1);
    CHECK_EQ(u.seq, 4);
    // delete frees the number, the next save takes the lowest free one
    CHECK_EQ(int(l.remove(4)), int(Err::Ok));
    CHECK_EQ(int(l.remove(4)), int(Err::NotFound));
    CHECK_EQ(l.count(), kCapacity - 1);
    CHECK_EQ(l.save(extra).seq, 4);
    // rename: valid, unchanged, taken (case-insensitive), invalid, missing
    CHECK_EQ(int(l.rename(1, "Desk phone")), int(Err::Ok));
    CHECK_STR(name_of(l, 1).c_str(), "Desk phone");
    CHECK_EQ(int(l.rename(1, "Desk phone")), int(Err::Ok));
    CHECK_EQ(int(l.rename(2, "desk PHONE")), int(Err::Exists));
    CHECK_EQ(int(l.rename(2, "a/b")), int(Err::Invalid));
    CHECK_EQ(int(l.rename(2, "")), int(Err::Invalid));
    CHECK_EQ(int(l.rename(99, "x")), int(Err::NotFound));
    // rename keeps everything else, including the Request
    Twin t;
    CHECK_EQ(l.get(1, t) ? 1 : 0, 1);
    CHECK_EQ(t.vid, 0x1000);
    CHECK_EQ(t.num_pdos, 3);
}

static void test_library_damaged_and_foreign() {
    Vol v;
    Library l(v.f);
    l.save(pixel("a"));
    Twin t2 = pixel("b");
    t2.vid = 0x05AC;
    l.save(t2);
    // a damaged record does not load (get fails) and does not stop the others
    std::array<std::uint8_t, kMaxFileBytes> raw{};
    std::array<std::uint8_t, packstore::kWork> work{};
    std::size_t n = 0;
    CHECK_EQ(int(l.db().get(1, raw, n, work)), int(packstore::Err::Ok));
    raw[20] ^= 0xFF;
    CHECK_EQ(int(l.db().put(1, {raw.data(), n}, work)), int(packstore::Err::Ok));
    Twin t;
    CHECK_EQ(l.get(1, t) ? 1 : 0, 0);
    CHECK_EQ(l.get(2, t) ? 1 : 0, 1);
    // a record from a future build is left alone: not loaded, not overwritten by a list or a count
    CHECK_EQ(int(l.db().get(2, raw, n, work)), int(packstore::Err::Ok));
    raw[3] = 9;
    const std::uint16_t crc = bbstore::crc16(0xFFFF, {raw.data(), n - 2});
    raw[n - 2] = std::uint8_t(crc);
    raw[n - 1] = std::uint8_t(crc >> 8);
    CHECK_EQ(int(l.db().put(2, {raw.data(), n}, work)), int(packstore::Err::Ok));
    CHECK_EQ(l.get(2, t) ? 1 : 0, 0);
    CHECK_EQ(l.count(), 2u);
    // foreign files and out-of-range keys in the directory are ignored
    const std::array<std::uint8_t, 4> junk{1, 2, 3, 4};
    v.f.write_file("/twin/notes.txt", junk);
    v.f.write_file("/twin/00.twn", junk);
    v.f.write_file("/twin/13.twn", junk);
    l.db().put(0, junk, work);
    l.db().put(13, junk, work);
    CHECK_EQ(l.count(), 2u);
}

static void test_library_power_loss() {
    // a save and an update of an existing twin, cut at every program / erase: the twin is the old one or the new one
    for (int pass = 0; pass < 2; pass++) {
        int total = 0;
        for (int cut = 0; cut < 400; cut++) {
            Vol v;
            Library l(v.f);
            l.save(pixel("first"));
            Twin upd = pixel();
            upd.pdos[2] = 0xC0DC3264;
            if (pass == 1) upd.vid = 0x05AC;      // a new twin instead of an update
            v.d.reset_counters();
            v.d.cut_after(cut);
            l.save(upd);
            const bool finished = !v.d.dead();
            v.d.revive();
            v.f.unmount();
            bool fm;
            v.f.mount_or_format(fm);
            Library after(v.f);
            Twin t;
            CHECK_EQ(after.get(1, t) ? 1 : 0, 1);
            CHECK_STR(t.name.data(), "first");
            CHECK_EQ(t.pdos[2] == 0xC0DC323Cu || (pass == 0 && t.pdos[2] == 0xC0DC3264u), 1);
            CHECK_EQ(after.count() <= (pass == 0 ? 1u : 2u), 1);
            CHECK_EQ(int(after.save(pixel("later")).err), int(Err::Ok));   // the library still takes a save after the torn write
            total = cut;
            if (finished) break;
        }
        CHECK_EQ(total >= 1, 1);
    }
}

// Small twins reuse /twin/00.pk (0 blocks while inline, 1 block up to kFileMax) until overflow, then allocate /twin/01.pk.
static void test_packs_into_one_block_and_overflow() {
    std::array<std::uint8_t, packstore::kWork> work{};
    {
        Vol v;
        Library l(v.f);
        // 12 typical 52 B twins (60 B framed each = 720 B total) pack into 1 file (/twin/00.pk) and 1 data block
        for (unsigned i = 0; i < kCapacity; i++) {
            Twin t = pixel();
            t.vid = std::uint16_t(0x1000 + i);
            CHECK_EQ(int(l.save(t).err), int(Err::Ok));
        }
        const packstore::Stats st = l.db().stats(work);
        CHECK_EQ(st.records, kCapacity);
        CHECK_EQ(st.files, 1u);
        CHECK_EQ(st.blocks, 1u);
    }
    {
        Vol v;
        Library l(v.f);
        // 12 max-size (129 B -> 137 B framed) twins: 9 fit in /twin/00.pk (1233 B <= 1280 B), 10th overflows to /twin/01.pk
        for (unsigned i = 0; i < kCapacity; i++) {
            Twin t = pixel();
            t.vid = std::uint16_t(0x2000 + i);
            t.num_pdos = kMaxSinkPdos;
            t.rdo = 0x1104B12Cu;
            t.rdo_pdo = 0x00019096u;
            t.decl.n_pt = 2; t.decl.pt[0] = 1; t.decl.pt[1] = 2;
            t.decl.n_svids = kMaxDeclSvids;
            for (std::size_t k = 0; k < kMaxDeclSvids; k++) t.decl.svids[k] = std::uint16_t(0xFF00 + k);
            t.decl.n_modes = kMaxDeclModes;
            for (std::size_t k = 0; k < kMaxDeclModes; k++) { t.decl.mode_svid[k] = 0xFF01; t.decl.mode_vdo[k] = 0x12345678u; }
            t.obs.valid = true;
            t.obs.partner_vid = 0x1234;
            CHECK_EQ(int(l.save(t).err), int(Err::Ok));
            const packstore::Stats st = l.db().stats(work);
            CHECK_EQ(st.files, i < 9 ? 1u : 2u);
        }
        const packstore::Stats st = l.db().stats(work);
        CHECK_EQ(st.records, kCapacity);
        CHECK_EQ(st.files, 2u);
        CHECK_EQ(st.blocks, 2u);
    }
}

// Legacy /twin/NN.twn files migrate into packstore on boot and survive power cuts at any operation.
static void test_migrate_old_files() {
    Vol src;
    Library ls(src.f);
    std::vector<std::vector<std::uint8_t>> imgs;
    for (unsigned i = 0; i < kCapacity; i++) {
        Twin t = pixel();
        t.vid = std::uint16_t(0x3000 + i);
        const Result r = ls.save(t);
        CHECK_EQ(int(r.err), int(Err::Ok));
        std::array<std::uint8_t, kMaxFileBytes> raw{};
        std::array<std::uint8_t, packstore::kWork> work{};
        std::size_t n = 0;
        CHECK_EQ(int(ls.db().get(r.seq, raw, n, work)), int(packstore::Err::Ok));
        imgs.emplace_back(raw.data(), raw.data() + n);
    }
    Vol base;
    base.f.mkdir("/twin");
    for (unsigned i = 1; i <= kCapacity; i++) {
        char p[16];
        std::snprintf(p, sizeof p, "/twin/%02u.twn", i);
        CHECK_EQ(int(base.f.write_file(p, imgs[i - 1])), int(k2::fs::Err::Ok));
    }
    int ops = 0;
    {
        k2test::RamDisk d = base.d;
        k2::fs::Fs f(d, kBlocks);
        f.mount();
        Library l(f);
        d.reset_counters();
        const Library::Moved m = l.migrate();
        ops = d.ops_done();
        CHECK_EQ(m.files, kCapacity);
        CHECK_EQ(int(m.err), int(packstore::Err::Ok));
        CHECK_EQ(l.count(), kCapacity);
        CHECK_EQ(f.exists("/twin/01.twn") ? 1 : 0, 0);
        CHECK_EQ(l.migrate().files, 0u);
    }
    unsigned bad = 0;
    for (int cut = 0; cut <= ops; cut += 2) {
        k2test::RamDisk d = base.d;
        {
            k2::fs::Fs f(d, kBlocks);
            f.mount();
            d.cut_after(cut);
            Library(f).migrate();
        }
        d.revive();
        k2::fs::Fs g(d, kBlocks);
        g.mount();
        Library l(g);
        l.migrate();
        if (l.count() != kCapacity) ++bad;
        for (unsigned i = 1; i <= kCapacity; i++) {
            Twin t;
            if (!l.get(std::uint8_t(i), t) || t.vid != std::uint16_t(0x3000 + i - 1)) ++bad;
        }
    }
    CHECK_EQ(bad, 0u);
}

// ---- learning ----

static pd::Identity identity_of(std::uint16_t vid, std::uint16_t pid, std::uint32_t id_header) {
    pd::Identity id;
    id.valid = true;
    id.vid = vid;
    id.pid = pid;
    id.id_header = id_header;
    return id;
}

static pd::IdStatus done_with_caps(std::initializer_list<std::uint32_t> pdos) {
    pd::IdStatus st;
    st.state = pd::IdState::Done;
    st.num_sink_pdos = std::uint8_t(pdos.size());
    std::copy(pdos.begin(), pdos.end(), st.sink_pdos.begin());
    st.ok_mask = std::uint8_t((1u << unsigned(pd::IdStep::Identity)) | (1u << unsigned(pd::IdStep::SinkCap)));
    return st;
}

static void test_auto_name() {
    CHECK_STR(auto_name(0x18D1, 33u).data(), "GOOGLE 33W");
    CHECK_STR(auto_name(0x17EF, 65u).data(), "LENOVO 65W");
    CHECK_STR(auto_name(0x17EF, 0u).data(), "LENOVO");                   // no sink level read
    CHECK_STR(auto_name(0x1234, 33u).data(), "VID 1234 33W");           // an unlisted VID names itself
    CHECK_STR(auto_name(0x0ABC, 0u).data(), "VID 0ABC");
    CHECK_STR(auto_name(0, 27u).data(), "Device 27W");
    CHECK_STR(auto_name(0, 0u).data(), "Device");
    CHECK_STR(auto_name(0xFFFF, 27u).data(), "Device 27W");              // FFFF is no identity either
    CHECK_EQ(emlib::name_valid(auto_name(0x05AC, 140u).data()) ? 1 : 0, 1);   // always a name the rename rule accepts
    CHECK_EQ(std::strlen(auto_name(0x05AC, 240u).data()) + 3 <= kNameMax ? 1 : 0, 1);   // room for the " 12" suffix
    Twin t;   // Pixel: 5 V 3 A, 9 V 3 A, PPS 5-11 V 3 A -> 33 W
    t.vid = 0x18D1;
    t.num_pdos = 3;
    t.pdos = {0x3601912Cu, 0x0002D12Cu, 0xC0DC323Cu};
    CHECK_EQ(want_w(t), 33u);
    CHECK_STR(auto_name(t).data(), "GOOGLE 33W");
}

static void test_from_identify() {
    const pd::Identity id = identity_of(0x18D1, 0x4EE1, (1u << 30) | (2u << 27));   // USB device capable, UFP type peripheral
    const pd::IdStatus st = done_with_caps({0x3601912C, 0x0002D12C, 0xC0DC323C});
    Twin t;
    CHECK_EQ(from_identify(id, st, 2, t) ? 1 : 0, 1);
    CHECK_EQ(t.vid, 0x18D1);
    CHECK_EQ(t.pid, 0x4EE1);
    CHECK_EQ(t.id_hi, 0xA0);
    CHECK_EQ(t.ufp_type(), 2);
    CHECK_EQ(t.pd_rev, 2);
    CHECK_EQ(t.num_pdos, 3);
    CHECK_EQ(t.pdos[2], 0xC0DC323Cu);
    CHECK_EQ(t.has_request() ? 1 : 0, 0);
    CHECK_EQ(t.name[0], 0);   // the library names it
    CHECK_EQ(int(t.sink_ext_len), 0);   // no Get_Sink_Cap_Extended answer: no block
    {   // Get_Revision's answer is kept (record flag b3); none stays 0
        pd::IdStatus r = st;
        r.revision = 0x31200000u;
        Twin tr;
        CHECK_EQ(from_identify(id, r, 2, tr) ? 1 : 0, 1);
        CHECK_EQ(tr.revision, 0x31200000u);
        CHECK_EQ(t.revision, 0u);
    }
    {   // the Baseus bank alone (HW 2026-11-30): one 5V 3A PDO, SKEDB op PDP 100 W. The name and wants follow the sink PDOs only:
        // the SKEDB PDP may be the bank's output, not its input (inline it asks 20V 5A).
        pd::IdStatus b = done_with_caps({0x1A01912C});
        b.sink_ext_len = 24;
        b.sink_ext[18] = 5; b.sink_ext[19] = 100; b.sink_ext[20] = 100;
        Twin bank;
        CHECK_EQ(from_identify(pd::Identity{}, b, 2, bank) ? 1 : 0, 1);
        CHECK_EQ(want_mw(bank), 15000u);
        CHECK_EQ(want_w(bank), 15u);
        CHECK_STR(auto_name(bank).data(), "Device 15W");
    }
    {   // the bank's Sink_Capabilities_Extended (Identify alone) is kept raw and survives a save and load
        pd::IdStatus sx = st;
        sx.sink_ext_len = 24;
        sx.sink_ext = pd::make_skedb();
        Twin tx;
        CHECK_EQ(from_identify(id, sx, 2, tx) ? 1 : 0, 1);
        CHECK_EQ(int(tx.sink_ext_len), 24);
        CHECK_EQ(int(tx.sink_ext[20]), 33);
        tx.name = {'B', 'A', 'N', 'K'};   // the library names a learned twin before it saves it
        std::array<std::uint8_t, kMaxFileBytes> b{};
        const std::size_t n = encode(tx, 3, b);
        CHECK_EQ(n != 0 ? 1 : 0, 1);
        std::uint8_t seq = 0;
        Twin u;
        CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
        CHECK_EQ(int(u.sink_ext_len), 24);
        CHECK_EQ(int(u.sink_ext[20]), 33);
        CHECK_EQ(int(u.method), int(Method::Alone));
    }
    // a run that did not finish or learned no sink PDOs is not a twin
    pd::IdStatus part = st;
    part.state = pd::IdState::Aborted;
    CHECK_EQ(from_identify(id, part, 2, t) ? 1 : 0, 0);
    part = st;
    part.state = pd::IdState::Running;
    CHECK_EQ(from_identify(id, part, 2, t) ? 1 : 0, 0);
    part = done_with_caps({});
    CHECK_EQ(from_identify(id, part, 2, t) ? 1 : 0, 0);
    // identity missing but sink PDOs read: still a twin, with no VID
    CHECK_EQ(from_identify(pd::Identity{}, st, 2, t) ? 1 : 0, 1);
    CHECK_EQ(t.vid, 0);
    CHECK_EQ(t.num_pdos, 3);
}

// A Variable sink PDO counts toward the auto name's watts (Lenovo: 5 V 3 A fixed, Variable 5-20 V 3.25 A = 65 W, not 15 W); a saved
// name still in the old auto form is corrected when the device is saved again, a typed name or a still-right auto name stays.
static Twin lenovo(const char* name = "") {
    Twin t;
    std::strncpy(t.name.data(), name, kNameMax);
    t.vid = 0x17EF;
    t.pid = 0xA5B2;
    t.pd_rev = 2;
    t.num_pdos = 2;
    t.pdos = {0x3601912C, 0x99019145};
    t.rdo = 0x5384B12C;
    t.rdo_pdo = 0x0006412C;
    return t;
}

// A brand of up to 16 characters, the widest watts and the library's " 12" suffix always fit kNameMax; the brand gives way.
static void test_auto_name_fits_every_brand() {
    for (unsigned v = 1; v < 0x10000; v++)
        for (std::uint32_t w : {0u, 5u, 65u, 999u}) {
            const auto n = auto_name(std::uint16_t(v), w);
            const std::size_t len = std::strlen(n.data());
            CHECK_EQ(len + 3 <= kNameMax, 1);
            CHECK_EQ(len > 0 && n[len - 1] != ' ', 1);
            if (w != 0) CHECK_EQ(std::string(n.data()).find(" " + std::to_string(w) + "W") != std::string::npos, 1);
        }
}

static void test_auto_name_counts_variable_pdos() {
    CHECK_EQ(want_w(lenovo()), 65u);
    CHECK_EQ(legacy_want_w(lenovo()), 15u);
    CHECK_STR(auto_name(lenovo()).data(), "LENOVO 65W");
    CHECK_EQ(name_is_legacy_auto(lenovo("Lenovo 15W")) ? 1 : 0, 1);
    CHECK_EQ(name_is_legacy_auto(lenovo("Lenovo 15W 2")) ? 1 : 0, 1);
    CHECK_EQ(name_is_legacy_auto(lenovo("Lenovo 65W")) ? 1 : 0, 0);
    CHECK_EQ(name_is_legacy_auto(lenovo("Lenovo 15W X")) ? 1 : 0, 0);
    CHECK_EQ(name_is_legacy_auto(lenovo("My laptop")) ? 1 : 0, 0);
    // a new twin takes the corrected name
    Vol v;
    Library l(v.f);
    Result r = l.save(lenovo());
    CHECK_EQ(int(r.err), int(Err::Ok));
    CHECK_STR(name_of(l, r.seq).c_str(), "LENOVO 65W");
    // a stored twin with the old auto name: saved again (any learn of that device), it gets the right watts
    Vol v2;
    Library l2(v2.f);
    r = l2.save(lenovo("Lenovo 15W"));
    CHECK_STR(name_of(l2, r.seq).c_str(), "Lenovo 15W");               // a new twin keeps the name it comes with
    r = l2.save(lenovo());
    CHECK_EQ(r.existed ? 1 : 0, 1);
    CHECK_EQ(r.unchanged ? 1 : 0, 0);
    CHECK_STR(name_of(l2, 1).c_str(), "LENOVO 65W");
    r = l2.save(lenovo());                                             // now nothing left to change
    CHECK_EQ(r.unchanged ? 1 : 0, 1);
    // a name the user typed stays
    Vol v3;
    Library l3(v3.f);
    l3.save(lenovo("My laptop"));
    l3.save(lenovo());
    CHECK_STR(name_of(l3, 1).c_str(), "My laptop");
    // a twin with fixed levels only keeps its auto name (the formulas agree)
    Vol v4;
    Library l4(v4.f);
    l4.save(pixel("Google 33W"));
    r = l4.save(pixel());
    CHECK_EQ(r.unchanged ? 1 : 0, 1);
    CHECK_STR(name_of(l4, 1).c_str(), "Google 33W");
}

static void test_learn_names_and_rename_wins() {
    Vol v;
    Library l(v.f);
    const pd::Identity id = identity_of(0x18D1, 0x4EE1, 2u << 27);
    const pd::IdStatus st = done_with_caps({0x3601912C, 0x0002D12C, 0xC0DC323C});
    Twin t;
    CHECK_EQ(from_identify(id, st, 2, t) ? 1 : 0, 1);
    Result r = l.save(t);
    CHECK_EQ(int(r.err), int(Err::Ok));
    CHECK_STR(name_of(l, r.seq).c_str(), "GOOGLE 33W");
    // the same device learned again: no new twin, nothing written when nothing changed
    r = l.save(t);
    CHECK_EQ(r.seq, 1);
    CHECK_EQ(r.existed ? 1 : 0, 1);
    CHECK_EQ(r.unchanged ? 1 : 0, 1);
    CHECK_EQ(l.count(), 1u);
    // rename wins over the auto name, also after a later learn that changes the PDOs
    CHECK_EQ(int(l.rename(1, "Pixel 9")), int(Err::Ok));
    Twin t2;
    const pd::IdStatus st2 = done_with_caps({0x3601912C, 0x0002D12C, 0x0003C12C, 0xC0DC3264});
    CHECK_EQ(from_identify(id, st2, 2, t2) ? 1 : 0, 1);
    r = l.save(t2);
    CHECK_EQ(r.seq, 1);
    CHECK_STR(name_of(l, 1).c_str(), "Pixel 9");
    Twin got;
    l.get(1, got);
    CHECK_EQ(got.num_pdos, 4);
    // a different device with the same auto name gets a numbered one
    const pd::Identity id2 = identity_of(0x18D1, 0x4EE2, 2u << 27);
    Twin t3;
    from_identify(id2, st, 2, t3);
    r = l.save(t3);
    CHECK_EQ(r.seq, 2);
    CHECK_STR(name_of(l, 2).c_str(), "GOOGLE 33W");
    Twin t4;
    from_identify(identity_of(0x18D1, 0x4EE3, 2u << 27), st, 2, t4);
    r = l.save(t4);
    CHECK_STR(name_of(l, r.seq).c_str(), "GOOGLE 33W 2");
    // a device with no VID is never matched to an identified one, even with their PDO list; learned again it is matched by its
    // sink PDO list (same_device), not added a second time
    Twin anon;
    from_identify(pd::Identity{}, st, 2, anon);
    CHECK_EQ(l.save(anon).seq, 4);
    r = l.save(anon);
    CHECK_EQ(r.seq, 4);
    CHECK_EQ(r.unchanged ? 1 : 0, 1);
    CHECK_STR(name_of(l, 4).c_str(), "Device 33W");
    CHECK_EQ(l.count(), 4u);
    // another anonymous device (another PDO list) is a twin of its own
    Twin anon2;
    from_identify(pd::Identity{}, done_with_caps({0x3601912C, 0x0002D12C}), 2, anon2);
    CHECK_EQ(l.save(anon2).seq, 5);
    CHECK_STR(name_of(l, 5).c_str(), "Device 27W");
}

static pd::SourceCaps source_with(std::initializer_list<std::uint32_t> words) {
    pd::SourceCaps c;
    c.valid = true;
    c.spec_rev = 2;
    for (std::uint32_t w : words) c.pdos[c.num_pdos++] = pd::decode_pdo(w);
    return c;
}

static pd::Contract contract_at(std::uint8_t pos, std::uint32_t rdo) {
    pd::Contract c;
    c.valid = true;
    c.ready = true;
    c.pos = pos;
    c.rdo = rdo;
    return c;
}

static void test_from_sniffed() {
    const pd::SourceCaps caps = source_with({0x0A01912C, 0x0002D12C, 0xC8DC323C});
    pd::VdmInfo vdm;
    vdm.identity = identity_of(0x18D1, 0x4EE1, 2u << 27);
    // Request for the PPS PDO (position 3): 11 V (550 x 20 mV) at 3 A (60 x 50 mA)
    const std::uint32_t rdo = (3u << 28) | (550u << 9) | 60u;
    Twin t;
    CHECK_EQ(from_sniffed(contract_at(3, rdo), caps, vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 1);
    CHECK_EQ(t.vid, 0x18D1);
    CHECK_EQ(t.pid, 0x4EE1);
    CHECK_EQ(t.rdo, rdo);
    CHECK_EQ(t.rdo_pdo, 0xC8DC323Cu);
    CHECK_EQ(t.num_pdos, 0);
    // the sink's own Sink_Capabilities, when the source asked for them while we watched, ride along
    pd::SinkCapsSeen seen;
    seen.valid = true;
    seen.n = 2;
    seen.raw = {0x3601912C, 0xC0DC323C};
    CHECK_EQ(from_sniffed(contract_at(3, rdo), caps, vdm, seen, t) ? 1 : 0, 1);
    CHECK_EQ(t.num_pdos, 2);
    CHECK_EQ(t.pdos[0], 0x3601912Cu);
    // no Request seen, a position outside the list, a Request not yet answered with PS_RDY: nothing to learn
    CHECK_EQ(from_sniffed(pd::Contract{}, caps, vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 0);
    CHECK_EQ(from_sniffed(contract_at(5, rdo), caps, vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 0);
    pd::Contract unready = contract_at(3, rdo);
    unready.ready = false;
    CHECK_EQ(from_sniffed(unready, caps, vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 0);
}

// The kind preference: which kind the device chose when both a fixed level above 5 V and a PPS range were on offer.
static void test_from_sniffed_kind_pref() {
    const pd::SourceCaps both = source_with({0x0A01912C, 0x0002D12C, 0xC8DC323C});   // 5 V, 9 V 3 A, PPS 3.3-11 V 3 A
    pd::VdmInfo vdm;
    const std::uint32_t pps_rdo = (3u << 28) | (430u << 9) | 60u;    // PPS at 8.6 V 3 A
    const std::uint32_t fix_rdo = (2u << 28) | (300u << 10) | 300u;   // 9 V 3 A
    Twin t;
    CHECK_EQ(from_sniffed(contract_at(3, pps_rdo), both, vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 1);
    CHECK_EQ(int(t.pref), int(KindPref::Pps));      // took PPS while 9 V was listed
    CHECK_EQ(from_sniffed(contract_at(2, fix_rdo), both, vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 1);
    CHECK_EQ(int(t.pref), int(KindPref::Fixed));    // took fixed 9 V while PPS was listed
    // one kind only on offer: the device had no choice, nothing is learned
    CHECK_EQ(from_sniffed(contract_at(2, fix_rdo), source_with({0x0A01912C, 0x0002D12C}), vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 1);
    CHECK_EQ(int(t.pref), int(KindPref::None));
    CHECK_EQ(from_sniffed(contract_at(2, pps_rdo), source_with({0x0A01912C, 0xC8DC323C}), vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 1);
    CHECK_EQ(int(t.pref), int(KindPref::None));     // a 5 V level beside a PPS is no choice either
    // taking the 5 V level while both were on offer says nothing about the kind
    CHECK_EQ(from_sniffed(contract_at(1, (1u << 28) | (300u << 10) | 300u), both, vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 1);
    CHECK_EQ(int(t.pref), int(KindPref::None));
}

static void test_learn_sniffed_attaches() {
    Vol v;
    Library l(v.f);
    const pd::Identity id = identity_of(0x18D1, 0x4EE1, 2u << 27);
    Twin base;
    from_identify(id, done_with_caps({0x3601912C, 0x0002D12C, 0xC0DC323C}), 2, base);
    l.save(base);
    l.rename(1, "Pixel 9");
    // a sniffed Request for the same VID / PID lands on that twin, keeping its name and its PDOs
    const pd::SourceCaps caps = source_with({0x0A01912C, 0xC8DC323C});
    pd::VdmInfo vdm;
    vdm.identity = id;
    const std::uint32_t rdo = (2u << 28) | (550u << 9) | 60u;
    Twin s;
    CHECK_EQ(from_sniffed(contract_at(2, rdo), caps, vdm, pd::SinkCapsSeen{}, s) ? 1 : 0, 1);
    Result r = l.save(s);
    CHECK_EQ(r.seq, 1);
    CHECK_EQ(l.count(), 1u);
    Twin t;
    l.get(1, t);
    CHECK_STR(t.name.data(), "Pixel 9");
    CHECK_EQ(t.num_pdos, 3);
    CHECK_EQ(t.rdo, rdo);
    CHECK_EQ(t.rdo_pdo, 0xC8DC323Cu);
    // an Identify after that keeps the Request
    Twin again;
    from_identify(id, done_with_caps({0x3601912C, 0x0002D12C, 0xC0DC323C}), 2, again);
    l.save(again);
    l.get(1, t);
    CHECK_EQ(t.rdo, rdo);
    // a sniffed Request from a device the library does not know creates a twin (named by VID, no sink PDOs)
    pd::VdmInfo other;
    other.identity = identity_of(0x05AC, 0x1234, 2u << 27);
    Twin s2;
    from_sniffed(contract_at(2, rdo), caps, other, pd::SinkCapsSeen{}, s2);
    r = l.save(s2);
    CHECK_EQ(r.seq, 2);
    CHECK_STR(name_of(l, 2).c_str(), "APPLE");
    l.get(2, t);
    CHECK_EQ(t.num_pdos, 0);
    CHECK_EQ(t.has_request() ? 1 : 0, 1);
    // a sniffed twin with no identity at all has nothing to match on: it is a new anonymous twin
    pd::VdmInfo blind;
    Twin s3;
    CHECK_EQ(from_sniffed(contract_at(2, rdo), caps, blind, pd::SinkCapsSeen{}, s3) ? 1 : 0, 1);
    CHECK_EQ(s3.vid, 0);
    CHECK_EQ(l.save(s3).seq, 3);
}

// The merge key (learn.hpp same_device): the identity when both twins have one; without it a fingerprint. Two devices that
// never said who they are are not the same device just because both read 0000:0000.
static Twin anon_req(std::uint32_t rdo, std::uint32_t src_pdo) {
    Twin t;
    t.rdo = rdo;
    t.rdo_pdo = src_pdo;
    return t;
}

static void test_same_device() {
    const std::uint32_t canon_rdo = 0x4344B12Cu, src15 = 0x0004B12Cu;
    // both with an identity: VID and PID decide, nothing else
    Twin a = pixel(), b = pixel();
    b.pdos[0] = 0x3601912D;
    CHECK_EQ(same_device(a, b) ? 1 : 0, 1);
    b.pid = 0x4EE2;
    CHECK_EQ(same_device(a, b) ? 1 : 0, 0);
    // neither with an identity: the sink PDO lists when both have one
    Twin x = pixel(), y = pixel();
    x.vid = x.pid = y.vid = y.pid = 0;
    CHECK_EQ(same_device(x, y) ? 1 : 0, 1);
    y.pdos[2] = 0xC0DC323D;
    CHECK_EQ(same_device(x, y) ? 1 : 0, 0);
    y.pdos[2] = x.pdos[2];
    y.num_pdos = 2;
    CHECK_EQ(same_device(x, y) ? 1 : 0, 0);
    // ... else the sniffed Request with the source PDO it pointed at
    CHECK_EQ(same_device(anon_req(canon_rdo, src15), anon_req(canon_rdo, src15)) ? 1 : 0, 1);
    CHECK_EQ(same_device(anon_req(canon_rdo, src15), anon_req(canon_rdo ^ 1, src15)) ? 1 : 0, 0);
    CHECK_EQ(same_device(anon_req(canon_rdo, src15), anon_req(canon_rdo, 0x0006412Cu)) ? 1 : 0, 0);
    Twin req_and_pdos = anon_req(canon_rdo, src15);
    req_and_pdos.num_pdos = 1;
    req_and_pdos.pdos[0] = 0x0001912C;
    CHECK_EQ(same_device(anon_req(canon_rdo, src15), req_and_pdos) ? 1 : 0, 1);   // a later interrogation of the sniffed device
    // nothing to compare: never the same
    CHECK_EQ(same_device(Twin{}, Twin{}) ? 1 : 0, 0);
    // one with an identity, one without: never (neither a Request nor an equal PDO list says WHICH identified device it was)
    Twin named = anon_req(canon_rdo, src15);
    named.vid = 0x05AC;
    named.pid = 0x1234;
    CHECK_EQ(same_device(named, anon_req(canon_rdo, src15)) ? 1 : 0, 0);
    Twin p_named = pixel(), p_anon = pixel();
    p_anon.vid = p_anon.pid = 0;
    CHECK_EQ(same_device(p_named, p_anon) ? 1 : 0, 0);
    CHECK_EQ(same_device(p_anon, p_named) ? 1 : 0, 0);
}

static void test_library_merges_anonymous_by_fingerprint() {
    Vol v;
    Library l(v.f);
    const std::uint32_t canon_rdo = 0x4344B12Cu, src15 = 0x0004B12Cu;
    // the Canon learned twice by sniffing: one twin, "unchanged" the second time
    CHECK_EQ(l.save(anon_req(canon_rdo, src15)).seq, 1);
    Result r = l.save(anon_req(canon_rdo, src15));
    CHECK_EQ(r.seq, 1);
    CHECK_EQ(r.existed ? 1 : 0, 1);
    CHECK_EQ(r.unchanged ? 1 : 0, 1);
    // another anonymous device with another Request is a second twin, not a merge into the first
    CHECK_EQ(l.save(anon_req(0x2304B12Cu, 0x0002D12Cu)).seq, 2);
    // an interrogation of the Canon that found sink PDOs but no identity lands on twin 1
    Twin q = anon_req(canon_rdo, src15);
    q.num_pdos = 2;
    q.pdos = {0x0001912C, 0x0004B12C};
    r = l.save(q);
    CHECK_EQ(r.seq, 1);
    CHECK_EQ(r.existed ? 1 : 0, 1);
    Twin t;
    l.get(1, t);
    CHECK_EQ(t.num_pdos, 2);
    CHECK_EQ(l.count(), 2u);
    // a learn that read an identity is another twin, even with the same sink PDOs: the anonymous one stays as it was
    Twin named = q;
    named.vid = 0x04A9;
    named.pid = 0x3001;
    r = l.save(named);
    CHECK_EQ(r.seq, 3);
    CHECK_EQ(r.existed ? 1 : 0, 0);
    l.get(1, t);
    CHECK_EQ(t.vid, 0);
}

// Version 3 adds what an inline interrogation reads from PD 3 devices: the Revision data object and the
// Sink_Capabilities_Extended block. Only a twin that holds one of them is written as version 3.
static void test_codec_v3() {
    std::array<std::uint8_t, kMaxFileBytes> b{};
    std::uint8_t seq = 0;
    Twin u;
    // without them: the old versions, byte for byte
    Twin p = pixel("Pixel");
    CHECK_EQ(int(encode(p, 1, b) != 0), 1);
    CHECK_EQ(b[3], kVersion1);
    p.decl.n_svids = 1;
    p.decl.svids[0] = 0xFF01;
    encode(p, 1, b);
    CHECK_EQ(b[3], kVersion2);

    // the Revision data object alone: flag b3, four bytes after the USB blocks
    Twin t = pixel("Rev");
    t.revision = 0x32100000u;   // PD 3.2, version 1.0
    std::size_t n = encode(t, 2, b);
    CHECK_EQ(b[3], kVersion3);
    CHECK_EQ(b[kOffFlags], kFlagRevision);
    CHECK_EQ(n, kHeaderBytes + 3 * 4 + 4 + 2);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(u.revision, 0x32100000u);
    CHECK_EQ(int(u.sink_ext_len), 0);

    // the Sink_Capabilities_Extended block alone: flag b4, a length byte and that many bytes
    Twin e = pixel("Ext");
    e.sink_ext_len = 21;
    for (std::size_t i = 0; i < 21; ++i) e.sink_ext[i] = std::uint8_t(0xA0 + i);
    n = encode(e, 3, b);
    CHECK_EQ(b[3], kVersion3);
    CHECK_EQ(b[kOffFlags], kFlagSinkExt);
    CHECK_EQ(n, kHeaderBytes + 3 * 4 + 1 + 21 + 2);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(int(u.sink_ext_len), 21);
    CHECK_EQ(u.sink_ext[0], 0xA0);
    CHECK_EQ(u.sink_ext[20], 0xB4);
    CHECK_EQ(u.sink_ext[21], 0);
    CHECK_EQ(u.revision, 0u);

    // a phone with a Request and both blocks: 89 bytes, everything kept
    Twin ph = pixel("Phone");
    ph.rdo = 0x4344B12Cu;
    ph.rdo_pdo = 0x0004B12Cu;
    ph.revision = 0x31000000u;
    ph.sink_ext_len = kSinkExtBytes;
    ph.sink_ext.fill(0x5A);
    n = encode(ph, 4, b);
    CHECK_EQ(n, std::size_t(89));
    CHECK_EQ(b[kOffFlags], kFlagRequest | kFlagRevision | kFlagSinkExt);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(int(u.sink_ext_len), int(kSinkExtBytes));
    CHECK_EQ(u.sink_ext[kSinkExtBytes - 1], 0x5A);

    // the record never grows past kMaxFileBytes (the volume budget): with every other block full, the extended block stays out,
    // then the Revision; what is written still reads back
    Twin big = ph;
    big.num_pdos = 7;
    big.decl.n_pt = kMaxProductVdos;
    big.decl.n_svids = kMaxDeclSvids;
    big.decl.n_modes = kMaxDeclModes;
    big.obs.valid = true;
    n = encode(big, 4, b);
    CHECK_EQ(n, kMaxFileBytes);
    CHECK_EQ(b[3], kVersion2);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(u.revision, 0u);
    CHECK_EQ(int(u.sink_ext_len), 0);
    big.num_pdos = 6;   // four bytes free: the Revision goes in, the extended block still does not
    n = encode(big, 4, b);
    CHECK_EQ(n, kMaxFileBytes);
    CHECK_EQ(b[kOffFlags], kFlagRequest | kFlagDeclared | kFlagObserved | kFlagRevision);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(u.revision, 0x31000000u);
    big.num_pdos = 0;   // 28 bytes free: an extended block of 23 bytes fits after the Revision, one of 24 does not
    big.sink_ext_len = 23;
    CHECK_EQ(encode(big, 4, b), kMaxFileBytes);
    big.sink_ext_len = 24;
    CHECK_EQ(encode(big, 4, b), kMaxFileBytes - 24);

    // more extended bytes than the block holds: nothing written
    Twin over = e;
    over.sink_ext_len = kSinkExtBytes + 1;
    CHECK_EQ(encode(over, 1, b), std::size_t(0));

    auto recrc = [](std::array<std::uint8_t, kMaxFileBytes>& r, std::size_t len) {
        detail::put16(&r[len - 2], bbstore::crc16(0xFFFF, {r.data(), len - 2}));
    };
    // a version 2 record with a version 3 flag is damage, not a new format
    std::array<std::uint8_t, kMaxFileBytes> c{};
    n = encode(t, 2, c);
    c[3] = kVersion2;
    recrc(c, n);
    CHECK_EQ(int(decode({c.data(), n}, seq, u)), int(Dec::Invalid));
    // an extended block of length 0 or over the maximum is damage
    n = encode(e, 3, c);
    const std::size_t ext_at = kHeaderBytes + 3 * 4;
    c[ext_at] = 0;
    recrc(c, n);
    CHECK_EQ(int(decode({c.data(), n}, seq, u)) != int(Dec::Ok), true);
    n = encode(e, 3, c);
    c[ext_at] = std::uint8_t(kSinkExtBytes + 1);
    recrc(c, n);
    CHECK_EQ(int(decode({c.data(), n}, seq, u)) != int(Dec::Ok), true);
    // a newer version record is refused, never guessed
    n = encode(big, 4, c);
    c[3] = kVersionMax + 1;
    recrc(c, n);
    CHECK_EQ(int(decode({c.data(), n}, seq, u)), int(Dec::Version));

    // merge keeps them the way it keeps everything else: what the new observation knows replaces, the rest stays
    Twin saved = pixel("Saved");
    merge(saved, t);
    CHECK_EQ(saved.revision, 0x32100000u);
    merge(saved, e);
    CHECK_EQ(saved.revision, 0x32100000u);
    CHECK_EQ(int(saved.sink_ext_len), 21);
    merge(saved, pixel(""));
    CHECK_EQ(int(saved.sink_ext_len), 21);
}

// The kind preference rides in two flag bits of a version 3 record (b5 PPS, b6 fixed): no byte added, and a record without them
// reads as "no preference".
static void test_kind_pref_record() {
    std::array<std::uint8_t, kMaxFileBytes> b{};
    std::uint8_t seq = 0;
    Twin p = pixel("Pixel");
    p.rdo = 0x4344B12Cu;
    p.rdo_pdo = 0x0004B12Cu;
    const std::size_t plain = encode(p, 1, b);
    CHECK_EQ(b[3], kVersion1);                      // no preference: byte-identical to the old record
    Twin u;
    CHECK_EQ(int(decode({b.data(), plain}, seq, u)), int(Dec::Ok));
    CHECK_EQ(int(u.pref), int(KindPref::None));
    p.pref = KindPref::Pps;
    std::size_t n = encode(p, 1, b);
    CHECK_EQ(n, plain);                             // same size
    CHECK_EQ(b[3], kVersion3);
    CHECK_EQ(b[kOffFlags], kFlagRequest | kFlagPrefPps);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(int(u.pref), int(KindPref::Pps));
    p.pref = KindPref::Fixed;
    n = encode(p, 1, b);
    CHECK_EQ(b[kOffFlags], kFlagRequest | kFlagPrefFixed);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(int(u.pref), int(KindPref::Fixed));
    // both bits, or a bit in a version 1 / 2 record, is damage
    auto recrc = [](std::array<std::uint8_t, kMaxFileBytes>& r, std::size_t len) {
        detail::put16(&r[len - 2], bbstore::crc16(0xFFFF, {r.data(), len - 2}));
    };
    b[kOffFlags] = kFlagRequest | kFlagPrefPps | kFlagPrefFixed;
    recrc(b, n);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Invalid));
    b[kOffFlags] = kFlagRequest | kFlagPrefFixed;
    b[3] = kVersion2;
    recrc(b, n);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Invalid));
    // the full record (every block) still fits kMaxFileBytes with a preference: the bits take no room
    Twin big = pixel("Big");
    big.rdo = 0x4344B12Cu;
    big.rdo_pdo = 0x0004B12Cu;
    big.pref = KindPref::Fixed;
    CHECK_EQ(encode(big, 2, b) <= kMaxFileBytes ? 1 : 0, 1);
    // merge: a sniff that saw a choice replaces the preference, one that did not leaves it
    Twin saved = pixel("Saved");
    saved.pref = KindPref::Pps;
    Twin in = pixel("");
    merge(saved, in);
    CHECK_EQ(int(saved.pref), int(KindPref::Pps));
    in.pref = KindPref::Fixed;
    merge(saved, in);
    CHECK_EQ(int(saved.pref), int(KindPref::Fixed));
}

// An inline interrogation's answers as a twin: identity, sink PDOs, the PD 3 answers, the USB words, and the contract it
// sniffed before asking (the Canon on its own charger).
static void test_from_interrogated() {
    pd::IqStatus st;
    st.phase = pd::IqPhase::Done;
    st.rev = 2;
    st.first = {true, 4, 2, 0x4344B12Cu, 0x0004B12Cu};
    st.second = st.first;
    st.num_sink_pdos = 2;
    st.sink_pdos = {0x0001912C, 0x0004B12C};
    st.revision = 0x32100000u;
    st.sink_ext_len = 21;
    st.sink_ext[0] = 0xA9;
    st.sink_ext[20] = 0x3C;
    Twin t;
    CHECK_EQ(from_interrogated(st, t) ? 1 : 0, 1);
    CHECK_EQ(t.vid, 0);
    CHECK_EQ(t.pd_rev, 2);
    CHECK_EQ(t.num_pdos, 2);
    CHECK_EQ(t.pdos[1], 0x0004B12Cu);
    CHECK_EQ(t.rdo, 0x4344B12Cu);
    CHECK_EQ(t.rdo_pdo, 0x0004B12Cu);
    CHECK_EQ(t.revision, 0x32100000u);
    CHECK_EQ(int(t.sink_ext_len), 21);
    CHECK_EQ(t.sink_ext[20], 0x3C);
    CHECK_EQ(t.decl.any() ? 1 : 0, 0);
    CHECK_EQ(t.name[0], 0);

    // with an identity and USB words: the same fields from_identify keeps
    st.id = identity_of(0x04A9, 0x3001, (1u << 30) | (1u << 26) | (2u << 27));
    st.id.vdos[4] = 0x11000000u;
    st.id.num_vdos = 5;
    st.num_svids = 2;
    st.svids[0] = 0xFF01;
    st.svids[1] = 0x04A9;
    st.num_modes = 1;
    st.mode_svid[0] = 0xFF01;
    st.mode_vdo[0] = 0x000C0045u;
    CHECK_EQ(from_interrogated(st, t) ? 1 : 0, 1);
    CHECK_EQ(t.vid, 0x04A9);
    CHECK_EQ(t.pid, 0x3001);
    CHECK_EQ(t.id_hi, id_hi_of(st.id.id_header));
    CHECK_EQ(int(t.decl.n_pt), 1);
    CHECK_EQ(t.decl.pt[0], 0x11000000u);
    CHECK_EQ(int(t.decl.n_svids), 2);
    CHECK_EQ(int(t.decl.svids[1]), 0x04A9);
    CHECK_EQ(int(t.decl.n_modes), 1);
    CHECK_EQ(t.decl.mode_vdo[0], 0x000C0045u);

    // no sniffed first contract (the run began with its own reset and the device asked after): the second one is the Request
    pd::IqStatus s2 = st;
    s2.first = {};
    CHECK_EQ(from_interrogated(s2, t) ? 1 : 0, 1);
    CHECK_EQ(t.rdo, 0x4344B12Cu);
    // the device's own revision is its Request's, not the one the questions went out in
    s2.first = st.first;
    s2.first.dev_rev = 1;
    s2.rev = 1;
    CHECK_EQ(from_interrogated(s2, t) ? 1 : 0, 1);
    CHECK_EQ(t.pd_rev, 1);

    // a run that is still going, or one that learned neither a contract nor sink PDOs, is not a twin
    pd::IqStatus run = st;
    run.phase = pd::IqPhase::Ask;
    CHECK_EQ(from_interrogated(run, t) ? 1 : 0, 0);
    pd::IqStatus none;
    none.phase = pd::IqPhase::Aborted;
    none.id = st.id;
    CHECK_EQ(from_interrogated(none, t) ? 1 : 0, 0);
    // an aborted run keeps what it did read
    pd::IqStatus cut = st;
    cut.phase = pd::IqPhase::Aborted;
    cut.why = pd::IqWhy::Timeout;
    CHECK_EQ(from_interrogated(cut, t) ? 1 : 0, 1);
    CHECK_EQ(t.num_pdos, 2);
}

// OK on "Learn from device": alone -> Identify, inline -> interrogate, a current Identify -> learn from it, dark -> no power.
static void test_learn_path() {
    using P = LearnPath;
    CHECK_EQ(int(learn_path(true, false, false, true)), int(P::Identify));
    CHECK_EQ(int(learn_path(true, true, true, false)), int(P::Identify));        // alone wins (the inline latch is stale then)
    CHECK_EQ(int(learn_path(false, true, false, false)), int(P::Interrogate));
    CHECK_EQ(int(learn_path(false, true, true, true)), int(P::Interrogate));     // inline: ask it, even with an older Identify
    CHECK_EQ(int(learn_path(false, false, true, true)), int(P::LastIdentify));   // identified a moment ago, released since
    CHECK_EQ(int(learn_path(false, false, false, false)), int(P::LastIdentify)); // VBUS up, not inline (the K2 is the sink)
    CHECK_EQ(int(learn_path(false, false, false, true)), int(P::NoPower));       // a device with no charger, not a phone alone
}

// OK on Link > Sink "Save as twin": what the K2 holds of this attach's device is saved as it is, else the device is asked inline.
static void test_save_from() {
    using S = SaveFrom;
    // identify_current, iq_current, sniffed (identity + Sink_Capabilities + contract), inline_link
    CHECK_EQ(int(save_from(true, true, true, true)), int(S::Identify));        // the fullest record wins
    CHECK_EQ(int(save_from(false, true, true, true)), int(S::Interrogated));
    CHECK_EQ(int(save_from(false, false, true, true)), int(S::Sniffed));
    CHECK_EQ(int(save_from(false, false, false, true)), int(S::Ask));           // inline, nothing in hand: reset and ask
    CHECK_EQ(int(save_from(false, false, false, false)), int(S::Nothing));      // not inline: nothing to ask on this link
    CHECK_EQ(int(save_from(true, false, false, false)), int(S::Identify));
}

// How a twin was learned is stamped by the learner and kept in the record (version 4), never inferred from what it holds.
static void test_learned_method() {
    std::array<std::uint8_t, kMaxFileBytes> b{};
    std::uint8_t seq = 0;
    Twin t, u;
    CHECK_EQ(from_identify(identity_of(0x18D1, 0x4EE1, 2u << 27), done_with_caps({0x3601912C}), 2, t) ? 1 : 0, 1);
    CHECK_EQ(int(t.method), int(Method::Alone));
    pd::VdmInfo vdm;
    const std::uint32_t rdo = (2u << 28) | (100u << 10) | 300u;
    CHECK_EQ(from_sniffed(contract_at(2, rdo), source_with({0x0A01912C, 0x0002D12C}), vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 1);
    CHECK_EQ(int(t.method), int(Method::Sniff));
    pd::IqStatus st;
    st.phase = pd::IqPhase::Done;
    st.rev = 2;
    st.num_sink_pdos = 1;
    st.sink_pdos = {0x0001912C};
    st.revision = 0x32100000u;
    CHECK_EQ(from_interrogated(st, t) ? 1 : 0, 1);
    CHECK_EQ(int(t.method), int(Method::Asked));

    // each method round-trips; a record with one is version 4 and keeps pd_rev
    for (Method m : {Method::Alone, Method::Sniff, Method::Asked}) {
        Twin p = pixel("M");
        p.method = m;
        const std::size_t n = encode(p, 1, b);
        CHECK_EQ(b[3], kVersion4);
        CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
        CHECK_EQ(int(u.method), int(m));
        CHECK_EQ(u.pd_rev, p.pd_rev);
    }
    // a sniff that also caught a Revision stays a sniff (the old inference called it "inline asked")
    Twin s = pixel("S");
    s.method = Method::Sniff;
    s.revision = 0x32100000u;
    std::size_t n = encode(s, 1, b);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(int(u.method), int(Method::Sniff));
    // the shared vector of tests/test_twin_proto.py: version 4, a sniff with a Revision, number 6
    constexpr std::uint8_t kV4[] = {0x4b,0x32,0x54,0x04,0x06,0x19,0,0,0,0,0,0,0x22,0x02,'C','a','n','o','n',0,0,0,0,0,0,0,0,0,0,0,0,0,
        0,0,0,0,0,0,0x2c,0x91,0x01,0x00,0x2c,0xb1,0x04,0x00,0x2c,0xb1,0x44,0x43,0x2c,0xb1,0x04,0x00,0x00,0x00,0x10,0x32,0x04,0x01,0x02,
        0x03,0x04,0x52,0x38};
    CHECK_EQ(int(decode({kV4, sizeof kV4}, seq, u)), int(Dec::Ok));
    CHECK_EQ(int(u.method), int(Method::Sniff));
    CHECK_EQ(u.pd_rev, 2);
    CHECK_EQ(int(encode(u, 6, b)), int(sizeof kV4));
    CHECK_EQ(std::memcmp(b.data(), kV4, sizeof kV4), 0);
    // an old record (no method): not recorded, and it stays byte-identical
    Twin o = pixel("Old");
    n = encode(o, 1, b);
    CHECK_EQ(b[3], kVersion1);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(int(u.method), int(Method::None));
    // method bits in an older version are damage
    Twin d = pixel("D");
    d.method = Method::Asked;
    n = encode(d, 1, b);
    b[3] = kVersion3;
    const std::uint16_t c = bbstore::crc16(0xFFFF, {b.data(), n - 2});
    b[n - 2] = std::uint8_t(c);
    b[n - 1] = std::uint8_t(c >> 8);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Invalid));
    // merge: the newest learner names it; an unstamped observation keeps the old method
    Twin sv = pixel("Sv");
    sv.method = Method::Asked;
    Twin in = pixel("In");
    merge(sv, in);
    CHECK_EQ(int(sv.method), int(Method::Asked));
    in.method = Method::Sniff;
    merge(sv, in);
    CHECK_EQ(int(sv.method), int(Method::Sniff));
}

// ---- version 5: EPR sink PDOs and the AVS preference ------------------------------------------------------------------------

namespace {
// Records written by the builds before version 5 (generated by that code: Pixel 9, Request pair, and the USB, v3 and v4 blocks).
// They must keep reading, and a twin with nothing new in it must keep writing exactly these bytes (a K2 re-saves them unchanged).
struct Golden { const char* name; const char* hex; unsigned seq; std::uint8_t version; };
constexpr Golden kGolden[] = {
    {"v1 request", "4b3254010101d118e14e20000203506978656c203900000000000000000000000000000000002c9101362cd102003c32dcc02cb144432cb10400f195", 1, 1},
    {"v2 usb", "4b3254020407d118e14e20000203506978656c203900000000000000000000000000000000002c9101362cd102003c32dcc02cb144432cb10400010201000000a001ff878001ff051c0000ac05020000001027000000000000000000008331", 4, 2},
    {"v3 pref rev ext", "4b3254030259d118e14e20000203506978656c203900000000000000000000000000000000002c9101362cd102003c32dcc02cb144432cb104000000103206a0a1a2a3a4a5f6e8", 2, 3},
    {"v4 asked", "4b3254040359d118e14e20003203506978656c203900000000000000000000000000000000002c9101362cd102003c32dcc02cb144432cb104000000103206a0a1a2a3a4a532d6", 3, 4},
};
std::vector<std::uint8_t> unhex(const char* s) {
    std::vector<std::uint8_t> v;
    for (; s[0] && s[1]; s += 2) v.push_back(std::uint8_t(std::stoi(std::string(s, 2), nullptr, 16)));
    return v;
}
void recrc5(std::vector<std::uint8_t>& r) {
    const std::uint16_t c = bbstore::crc16(0xFFFF, {r.data(), r.size() - 2});
    r[r.size() - 2] = std::uint8_t(c);
    r[r.size() - 1] = std::uint8_t(c >> 8);
}
constexpr std::uint32_t kEpr28 = (28000u / 50u) << 10 | 500u, kEpr36 = (36000u / 50u) << 10 | 500u;   // 28 V 5 A, 36 V 5 A
constexpr std::uint32_t kEprAvs = 0xD0000000u | (480u << 17) | (150u << 8) | 140u;                  // EPR AVS 15-48 V, 140 W
}  // namespace

// Migration: every record an older build wrote reads on (no EPR data, the preference as stored), and writes back byte for byte.
static void test_v5_migration_from_old_records() {
    for (const Golden& g : kGolden) {
        const std::vector<std::uint8_t> raw = unhex(g.hex);
        std::uint8_t seq = 0;
        Twin t;
        CHECK_EQ(int(decode(raw, seq, t)), int(Dec::Ok));
        CHECK_EQ(seq, g.seq);
        CHECK_EQ(raw[3], g.version);
        CHECK_EQ(t.num_epr, 0);
        std::array<std::uint8_t, kMaxFileBytes> b{};
        const std::size_t n = encode(t, seq, b);
        CHECK_EQ(n, raw.size());
        CHECK_COND(std::memcmp(b.data(), raw.data(), n) == 0);   // re-saved unchanged, same version byte
    }
    // a saved v4 twin learns an EPR level: it goes to version 5, everything it held stays, nothing else in the file moves
    const std::vector<std::uint8_t> v4 = unhex(kGolden[3].hex);
    std::uint8_t seq = 0;
    Twin t;
    CHECK_EQ(int(decode(v4, seq, t)), int(Dec::Ok));
    Twin in;
    in.num_epr = 2;
    in.epr = {kEpr28, kEprAvs};
    merge(t, in);
    std::array<std::uint8_t, kMaxFileBytes> b{};
    const std::size_t n = encode(t, 3, b);
    CHECK_EQ(b[3], kVersion5);
    CHECK_EQ(n, v4.size() + 1 + 2 * 4);
    CHECK_EQ(b[kOffFlags] & kFlagEpr, int(kFlagEpr));
    Twin u;
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(u.num_epr, 2);
    CHECK_EQ(u.epr[0], kEpr28);
    CHECK_EQ(u.epr[1], kEprAvs);
    CHECK_EQ(u.revision, t.revision);
    CHECK_EQ(u.sink_ext_len, t.sink_ext_len);
    CHECK_EQ(int(u.pref), int(KindPref::Fixed));
    CHECK_EQ(int(u.method), int(Method::Asked));
    CHECK_EQ(u.rdo, t.rdo);
    CHECK_EQ(u.pdos[2], t.pdos[2]);
    // and the library really keeps it: save, reopen, get
    Vol v;
    Library lib(v.f);
    CHECK_EQ(int(lib.save(t).err), int(Err::Ok));
    Library again(v.f);
    CHECK_EQ(seqs(again).size(), std::size_t(1));
    Twin g;
    CHECK_COND(again.get(1, g));
    CHECK_EQ(g.num_epr, 2);
    CHECK_EQ(g.epr[1], kEprAvs);
}

static void test_v5_codec() {
    std::array<std::uint8_t, kMaxFileBytes> b{};
    std::uint8_t seq = 0;
    Twin t = pixel("Laptop");
    t.num_epr = 3;
    t.epr = {kEpr28, kEpr36, kEprAvs, 0};
    std::size_t n = encode(t, 5, b);
    CHECK_EQ(n, encode(pixel("Laptop"), 5, b) + 1 + 3 * 4);
    n = encode(t, 5, b);
    CHECK_EQ(b[3], kVersion5);
    Twin u;
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(u.num_epr, 3);
    CHECK_EQ(u.epr[2], kEprAvs);
    CHECK_EQ(u.pdos[1], t.pdos[1]);
    // the AVS preference lives in both preference bits, no bytes, version 5
    Twin p = pixel("P");
    const std::size_t plain = encode(p, 1, b);
    p.pref = KindPref::Avs;
    n = encode(p, 1, b);
    CHECK_EQ(n, plain);
    CHECK_EQ(b[3], kVersion5);
    CHECK_EQ(b[kOffFlags], kFlagPrefPps | kFlagPrefFixed);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(int(u.pref), int(KindPref::Avs));
    // damage: both preference bits in a version 4 record, the EPR flag in a version 4 record, a zero or a fifth count, a word that is
    // no EPR level, a cut block, every flipped bit
    std::vector<std::uint8_t> r(b.begin(), b.begin() + n);
    r[3] = kVersion4;
    recrc5(r);
    CHECK_EQ(int(decode(r, seq, u)), int(Dec::Invalid));
    t.pref = KindPref::None;
    n = encode(t, 5, b);
    r.assign(b.begin(), b.begin() + n);
    CHECK_EQ(int(decode(r, seq, u)), int(Dec::Ok));
    auto bad = r;
    bad[3] = kVersion4;
    recrc5(bad);
    CHECK_EQ(int(decode(bad, seq, u)), int(Dec::Invalid));
    const std::size_t cnt = n - 2 - 3 * 4 - 1;   // the count byte
    bad = r;
    bad[cnt] = 0;
    recrc5(bad);
    CHECK_EQ(int(decode(bad, seq, u)), int(Dec::Invalid));
    bad = r;
    bad[cnt] = std::uint8_t(kMaxEprPdos + 1);
    recrc5(bad);
    CHECK_COND(decode(bad, seq, u) != Dec::Ok);
    bad = r;
    bad[cnt + 1] = 0x2C; bad[cnt + 2] = 0x91; bad[cnt + 3] = 0x01; bad[cnt + 4] = 0x00;   // a 5 V fixed word at position 8
    recrc5(bad);
    CHECK_EQ(int(decode(bad, seq, u)), int(Dec::Invalid));
    CHECK_COND(decode({r.data(), n - 6}, seq, u) != Dec::Ok);   // a cut block
    for (std::size_t i = 0; i < n; i++) {
        auto c = r;
        c[i] ^= 0x10;
        CHECK_COND(decode(c, seq, u) != Dec::Ok);
    }
    // a record of the next build (version 6) is refused, never guessed at
    bad = r;
    bad[3] = 6;
    recrc5(bad);
    CHECK_EQ(int(decode(bad, seq, u)), int(Dec::Version));
    // the EPR block never loses to the USB blocks: a twin with seven sink PDOs, the full declared and observed blocks and four EPR words
    // keeps the EPR words and drops the observed block, within kMaxFileBytes; without EPR data the observed block stays
    Twin big = pixel("Big");
    big.num_pdos = 7;
    big.pdos = {0x3601912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x0006412C, 0xC0DC323C, 0xC1A4323C};
    big.rdo = 0x4344B12Cu;
    big.rdo_pdo = 0x0004B12Cu;
    big.decl.n_pt = 2; big.decl.n_svids = 6; big.decl.n_modes = 2;
    big.decl.svids = {0xFF01, 0x8087, 1, 2, 3, 4};
    big.obs.valid = true;
    big.revision = 0x32100000u;
    n = encode(big, 9, b);
    CHECK_EQ(n, kMaxFileBytes);
    CHECK_EQ(b[kOffFlags] & kFlagObserved, int(kFlagObserved));
    big.num_epr = 4;
    big.epr = {kEpr28, kEpr36, kEpr36 + 0x400, kEprAvs};
    n = encode(big, 9, b);
    CHECK_COND(n != 0 && n <= kMaxFileBytes);
    CHECK_EQ(b[kOffFlags] & kFlagObserved, 0);
    CHECK_EQ(int(decode({b.data(), n}, seq, u)), int(Dec::Ok));
    CHECK_EQ(u.num_epr, 4);
    CHECK_EQ(u.epr[3], kEprAvs);
    CHECK_EQ(u.decl.n_svids, 6);
    // the volume budget: more than four words is refused, not cut
    big.num_epr = 5;
    CHECK_EQ(encode(big, 9, b), std::size_t(0));
}

// Learning the EPR side: Identify alone, an inline interrogation, a sniff (the choice between kinds), and the merge.
static void test_learn_epr_and_avs() {
    const pd::Identity id = identity_of(0x17EF, 0x6001, (1u << 30) | (1u << 27));
    pd::IdStatus st = done_with_caps({0x0A01912C, 0x0002D12C, 0x0006412C, 0xE0000000u | (300u << 10) | 500u});   // 5/9/20 V, SPR AVS 9-20 V
    st.epr_pdos = {kEpr28, kEpr36, kEprAvs, 0};
    st.num_epr_pdos = 3;
    Twin t;
    CHECK_EQ(from_identify(id, st, 2, t) ? 1 : 0, 1);
    CHECK_EQ(t.num_epr, 3);
    CHECK_EQ(t.epr[2], kEprAvs);
    CHECK_EQ(t.num_pdos, 4);
    // a word that is no EPR level (a 5 V fixed word in position 8) is not kept; none answered = none held
    st.epr_pdos = {0x0001912Cu, kEpr28, 0, 0};
    st.num_epr_pdos = 2;
    CHECK_EQ(from_identify(id, st, 2, t) ? 1 : 0, 1);
    CHECK_EQ(t.num_epr, 1);
    CHECK_EQ(t.epr[0], kEpr28);
    st.num_epr_pdos = 0;
    CHECK_EQ(from_identify(id, st, 2, t) ? 1 : 0, 1);
    CHECK_EQ(t.num_epr, 0);
    // the inline interrogation: IqStatus::epr_pdos holds positions 1.. (SPR slots first); only 8.. are kept
    pd::IqStatus iq;
    iq.phase = pd::IqPhase::Done;
    iq.rev = 2;
    iq.first = {true, 4, 2, 0x4344B12Cu, 0x0004B12Cu};
    iq.num_sink_pdos = 3;
    iq.sink_pdos = {0x0A01912C, 0x0002D12C, 0x0006412C};
    iq.num_epr_pdos = 10;
    iq.epr_pdos = {0x0A01912C, 0x0002D12C, 0x0006412C, 0, 0, 0, 0, kEpr28, kEpr36, kEprAvs, 0, 0, 0};
    CHECK_EQ(from_interrogated(iq, t) ? 1 : 0, 1);
    CHECK_EQ(t.num_epr, 3);
    CHECK_EQ(t.epr[0], kEpr28);
    CHECK_EQ(t.epr[2], kEprAvs);
    iq.num_epr_pdos = 4;   // a device that sent only the SPR part: no EPR levels
    CHECK_EQ(from_interrogated(iq, t) ? 1 : 0, 1);
    CHECK_EQ(t.num_epr, 0);
    // the sniffed kind choice reaches AVS: PPS and AVS on offer, the device took AVS; a 5 V level is no choice
    const pd::SourceCaps spr = source_with({0x0A01912C, 0x0002D12C, 0xE0000000u | (300u << 10) | 500u, 0xC8DC323C});   // 5, 9, AVS, PPS
    pd::VdmInfo vdm;
    const std::uint32_t avs_rdo = (3u << 28) | (160u << 9) | 60u;   // AVS at 4.0 V * 25 mV units: a 16 V request is 640 x 25 mV
    CHECK_EQ(from_sniffed(contract_at(3, avs_rdo), spr, vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 1);
    CHECK_EQ(int(t.pref), int(KindPref::Avs));
    CHECK_EQ(from_sniffed(contract_at(4, (4u << 28) | (430u << 9) | 60u), spr, vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 1);
    CHECK_EQ(int(t.pref), int(KindPref::Pps));
    CHECK_EQ(from_sniffed(contract_at(2, (2u << 28) | (300u << 10) | 300u), spr, vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 1);
    CHECK_EQ(int(t.pref), int(KindPref::Fixed));
    // an EPR Request: the EPR list's position 8.. is a position of the list the sniff holds; EPR fixed and EPR AVS are kinds too
    const pd::SourceCaps epr = source_with({0x0A01912C, 0x0006412C, 0, 0, 0, 0, 0, kEpr28, kEpr36, kEprAvs});
    CHECK_EQ(from_sniffed(contract_at(8, (8u << 28) | (500u << 10) | 500u), epr, vdm, pd::SinkCapsSeen{}, t) ? 1 : 0, 1);
    CHECK_EQ(t.rdo_pdo, kEpr28);
    CHECK_EQ(int(t.pref), int(KindPref::Fixed));
    // merge: a twin learned later without an EPR answer keeps the EPR levels; one that has them replaces them
    Twin saved = pixel("S");
    saved.num_epr = 1;
    saved.epr[0] = kEpr28;
    Twin in = pixel("");
    merge(saved, in);
    CHECK_EQ(saved.num_epr, 1);
    in.num_epr = 2;
    in.epr = {kEpr36, kEprAvs, 0, 0};
    merge(saved, in);
    CHECK_EQ(saved.num_epr, 2);
    CHECK_EQ(saved.epr[0], kEpr36);
    in.pref = KindPref::Avs;
    merge(saved, in);
    CHECK_EQ(int(saved.pref), int(KindPref::Avs));
}

// import_twin (Cmd::Twin IMPORT): made-up twins take the lowest free number, never merge by device, replace by slot, need a free name.
static void test_import_twin() {
    Vol v;
    Library l(v.f);
    Twin a = pixel("Lab A");
    const Result r1 = l.import_twin(a, 0);
    CHECK_EQ(int(r1.err), int(Err::Ok));
    CHECK_EQ(r1.seq, 1);
    CHECK_EQ(r1.existed ? 1 : 0, 0);
    // the same identity again is a second twin (no merge), under another name
    Twin b = pixel("Lab B");
    b.num_epr = 2;
    b.epr = {kEpr28, kEprAvs, 0, 0};
    b.pref = KindPref::Avs;
    const Result r2 = l.import_twin(b, 0);
    CHECK_EQ(int(r2.err), int(Err::Ok));
    CHECK_EQ(r2.seq, 2);
    CHECK_EQ(l.count(), 2u);
    Twin g;
    CHECK_COND(l.get(2, g));
    CHECK_EQ(g.num_epr, 2);
    CHECK_EQ(g.epr[1], kEprAvs);
    CHECK_EQ(int(g.pref), int(KindPref::Avs));
    // a name another twin has (any case) is refused; the twin being replaced does not count
    CHECK_EQ(int(l.import_twin(pixel("lab a"), 0).err), int(Err::Exists));
    CHECK_EQ(int(l.import_twin(pixel("lab a"), 2).err), int(Err::Exists));
    const Result rep = l.import_twin(pixel("LAB A"), 1);
    CHECK_EQ(int(rep.err), int(Err::Ok));
    CHECK_EQ(rep.seq, 1);
    CHECK_EQ(rep.existed ? 1 : 0, 1);
    CHECK_STR(name_of(l, 1).c_str(), "LAB A");
    // a slot that is free is taken as asked
    const Result far = l.import_twin(pixel("Lab Far"), 9);
    CHECK_EQ(int(far.err), int(Err::Ok));
    CHECK_EQ(far.seq, 9);
    CHECK_EQ(far.existed ? 1 : 0, 0);
    // no sink PDOs, a first PDO that is not 5 V fixed, a slot past the library
    Twin none = pixel("Lab None");
    none.num_pdos = 0;
    CHECK_EQ(int(l.import_twin(none, 0).err), int(Err::Invalid));
    Twin nine = pixel("Lab Nine");
    nine.pdos[0] = 0x0002D12C;
    CHECK_EQ(int(l.import_twin(nine, 0).err), int(Err::Invalid));
    CHECK_EQ(int(l.import_twin(pixel("Lab X"), kCapacity + 1).err), int(Err::Invalid));
    // full: only a replace still works
    for (unsigned i = l.count(); i < kCapacity; i++) {
        char nm[8];
        std::snprintf(nm, sizeof nm, "Fill %u", i);
        CHECK_EQ(int(l.import_twin(pixel(nm), 0).err), int(Err::Ok));
    }
    CHECK_EQ(l.count(), kCapacity);
    CHECK_EQ(int(l.import_twin(pixel("One more"), 0).err), int(Err::Full));
    CHECK_EQ(int(l.import_twin(pixel("Lab A2"), 1).err), int(Err::Ok));
    CHECK_EQ(l.count(), kCapacity);
}

// The made-up twins of docs/features/DEVICE_TWIN.md ("Made-up twins"), as tools/twin_make.py writes them (tests/test_twin_make.py holds
// the same hex): the firmware decoder reads each, they are importable, and the library keeps and re-encodes them byte for byte.
static void test_crafted_goldens() {
    struct Case { const char* name; const char* hex; const char* twin_name; std::uint8_t n_pdos, n_epr; KindPref pref; std::uint32_t last_epr; };
    const Case cases[] = {
        {"phone", "4b325405016100000000000002064c4142204156532050484f4e4500000000000000000000002c9101102cd102002cb104002c4106003c21dcc02cb104e028b004202cb104e0f6f4",
         "LAB AVS PHONE", 6, 0, KindPref::Avs, 0},
        {"laptop", "4b32540501c100000000000002044c41422045505220313430570000000000000000000000002c9101102cd102002cb10400f4410600f4d14720f4c1080001f4c10800bad5",
         "LAB EPR 140W", 4, 1, KindPref::Fixed, kEpr28},
        {"eprdev", "4b32540501e100000000000002034c41422045505220415653000000000000000000000000002c9101102cd10200f4410600644046208c96c0d3018c9630d2dfec",
         "LAB EPR AVS", 3, 1, KindPref::Avs, 0xD0000000u | (280u << 17) | (150u << 8) | 140u},
    };
    Vol v;
    Library lib(v.f);
    for (const Case& c : cases) {
        const std::vector<std::uint8_t> raw = unhex(c.hex);
        std::uint8_t seq = 0;
        Twin t;
        CHECK_EQ(int(decode(raw, seq, t)), int(Dec::Ok));
        CHECK_STR(t.name.data(), c.twin_name);
        CHECK_EQ(t.num_pdos, c.n_pdos);
        CHECK_EQ(t.num_epr, c.n_epr);
        CHECK_EQ(int(t.pref), int(c.pref));
        CHECK_EQ(t.pdos[0] & 0xC00FFC00u, 100u << 10);   // a fixed 5 V first
        CHECK_COND(t.importable());
        CHECK_COND(t.has_request());
        if (c.n_epr) CHECK_EQ(t.epr[c.n_epr - 1], c.last_epr);
        // the library keeps it and writes the same bytes (the seq byte is the number it took)
        const Result r = lib.import_twin(t, 0);
        CHECK_EQ(int(r.err), int(Err::Ok));
        Twin back;
        CHECK_COND(lib.get(r.seq, back));
        std::array<std::uint8_t, kMaxFileBytes> out{};
        const std::size_t n = encode(back, seq, out);
        CHECK_EQ(n, raw.size());
        CHECK_COND(std::equal(raw.begin(), raw.end(), out.begin()));
    }
    CHECK_EQ(lib.count(), 3u);
}

int main() {
    test_crafted_goldens();
    test_import_twin();
    test_learn_epr_and_avs();
    test_v5_migration_from_old_records();
    test_v5_codec();
    test_learned_method();
    test_learn_path();
    test_save_from();
    test_from_interrogated();
    test_codec_v3();
    test_same_device();
    test_library_merges_anonymous_by_fingerprint();
    test_codec_roundtrip();
    test_codec_guards();
    test_codec_v1_golden();
    test_library_basic();
    test_library_floor();
    test_library_capacity_delete_rename();
    test_library_damaged_and_foreign();
    test_library_power_loss();
    test_packs_into_one_block_and_overflow();
    test_migrate_old_files();
    test_auto_name();
    test_auto_name_fits_every_brand();
    test_auto_name_counts_variable_pdos();
    test_from_identify();
    test_learn_names_and_rename_wins();
    test_from_sniffed();
    test_from_sniffed_kind_pref();
    test_kind_pref_record();
    test_learn_sniffed_attaches();
    return test_report("test_twin_lib");
}
