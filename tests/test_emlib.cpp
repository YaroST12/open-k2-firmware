// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the e-marker library (k2::emlib): one file per cable on littlefs, over a RAM disk that
// models NOR flash and can lose power at any program or erase.
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "k2/pd/emlib.hpp"
#include "k2/pd/emname.hpp"
#include "ramdisk.hpp"
#include "test_util.h"

using namespace k2;

namespace {

constexpr std::uint32_t kBlocks = 96;

struct Vol {
    k2test::RamDisk d{kBlocks};
    fs::Fs f{d, kBlocks};
    Vol() { bool fm; f.mount_or_format(fm); }
};

emrec::Record cable(unsigned n, std::uint32_t cab = 0x00000C43) {
    const std::array<std::uint32_t, 5> v = {0xFF00A041, 0x18007FF0u + 0, 0, 0x40510000u + n, cab};
    return emrec::make(v, 2, "x");
}

std::vector<std::uint16_t> seqs(const emlib::Library& l) {
    std::array<std::uint16_t, emlib::kCapacity + 1> s{};
    const unsigned n = l.list(s);
    return {s.begin(), s.begin() + n};
}

// The stored record of cable seq (empty when none).
std::vector<std::uint8_t> raw(emlib::Library& l, std::uint16_t seq) {
    std::array<std::uint8_t, 1024> b{};
    std::array<std::uint8_t, packstore::kWork> w{};
    std::size_t n = 0;
    return l.db().get(seq, b, n, w) == packstore::Err::Ok ? std::vector<std::uint8_t>(b.begin(), b.begin() + n) : std::vector<std::uint8_t>{};
}
void put_raw(emlib::Library& l, std::uint16_t seq, std::span<const std::uint8_t> d) {
    std::array<std::uint8_t, packstore::kWork> w{};
    l.db().put(seq, d, w);
}

cable_full::Full tbt_read() {   // two SVIDs, each with a mode: three answers
    cable_full::Full f;
    f.valid = true;
    f.p1.svids_ack = true;
    f.p1.nsvid = 2;
    f.p1.svid = {0x8087, 0xFF01};
    f.p1.mode_ack = 3;
    f.p1.mode = {0x000B0001, 0x00000C0C};
    return f;
}
// The identity of the golden vectors (tests/fixtures/gen_cable_full.py).
emrec::Record golden_cable() {
    const std::array<std::uint32_t, 5> v = {0xFF00A041, 0x180005AC, 0x00001234, 0x12340101, 0x00024643};
    return emrec::make(v, 2, "x");
}
std::vector<std::uint8_t> hex_file(const char* path) {
    std::vector<std::uint8_t> out;
    std::FILE* f = std::fopen(path, "r");
    if (f == nullptr) return out;
    unsigned b = 0;
    while (std::fscanf(f, " %2x", &b) == 1) out.push_back(static_cast<std::uint8_t>(b));
    std::fclose(f);
    return out;
}
unsigned rows_of(emlib::Library& l, std::uint16_t seq) {
    emk_quirk::Quirks q;
    return l.get_quirks(seq, q) ? q.count : 99u;
}

}  // namespace

static void test_name() {
    // ID header VID; cable VDO 1: bits 2:0 speed, 6:5 current (2 = 5 A), 10:9 voltage (0 = 20 V, 3 = 50 V)
    auto name = [](std::uint32_t vid, std::uint32_t cab, unsigned ord = 1) {
        const std::array<std::uint32_t, 5> v = {0xFF00A041, 0x18000000u | vid, 0, 0, cab};
        return std::string(emname::make(emrec::make(v, 2), ord).data());
    };
    // a placeholder VID names no maker: never "0x0000"
    CHECK_STR(name(0, 2u << 5).c_str(), "Cable-USB2-100W");
    CHECK_STR(name(0xFFFF, 2u << 5).c_str(), "Cable-USB2-100W");
    // a listed brand: "<Brand> <W>W", the way a charger card is named; the speed is on the e-marker page
    CHECK_STR(name(0x05AC, 4 | (2u << 5) | (3u << 9)).c_str(), "APPLE 240W");
    CHECK_STR(name(0x05AC, 3 | (2u << 5) | (3u << 9)).c_str(), "APPLE 240W");
    CHECK_STR(name(0x291A, 0).c_str(), "ANKER 60W");
    CHECK_STR(name(0x291A, 1 | (2u << 5)).c_str(), "ANKER 100W");
    CHECK_STR(name(0x291A, 2 | (2u << 5) | (2u << 9)).c_str(), "ANKER 100W");   // 10:9 = 10b is deprecated: 20 V
    CHECK_STR(name(0x8087, 3 | (2u << 5)).c_str(), "INTEL 100W");
    CHECK_STR(name(0x2B89, 1 | (2u << 5)).c_str(), "UGREEN 100W");
    CHECK_STR(name(0x1C7B, 0).c_str(), "LUXSHARE 60W");
    CHECK_STR(name(0x2B01, 0).c_str(), "ZIMI 60W");
    CHECK_STR(name(0x05AC, 0, 2).c_str(), "APPLE 60W-2");
    CHECK_STR(name(0x05AC, 0, 13).c_str(), "APPLE 60W-13");
    // an unlisted VID (0x7FF0: not on the USB-IF list) keeps the hex form with the speed, so two unknown makers still differ
    CHECK_STR(name(0x7FF0, 1 | (1u << 5)).c_str(), "0x7FF0-USB3.2G1-60W");
    CHECK_STR(name(0x7FF0, 4 | (2u << 5) | (3u << 9)).c_str(), "0x7FF0-USB4G4-240W");
    CHECK_STR(name(0x7FF0, 0, 2).c_str(), "0x7FF0-USB2-60W-2");
    // every produced name is a name the user could have typed (so the rename and duplicate rules apply to it)
    for (std::uint32_t vid : {0x05ACu, 0x291Au, 0x2BD5u, 0x7FF0u})
        for (unsigned ord : {1u, 2u, 9999u})
            CHECK_EQ(emlib::name_valid(name(vid, 2 | (2u << 5) | (3u << 9), ord)) ? 1 : 0, 1);
    const std::string longest = name(0x0456, 2 | (2u << 5) | (3u << 9), 9999);   // ANALOG DEVICES, the longest brand (14)
    CHECK_EQ(longest.size() <= 24, 1);
    CHECK_STR(longest.c_str(), "ANALOG DEVICES 240W-9999");
    // Past the room the watts and the ordinal need, the brand gives way (and never ends on a space), the tail stays whole.
    const std::string cut = name(0x0456, 2 | (2u << 5) | (3u << 9), 99999);
    CHECK_EQ(cut.size() <= 24, 1);
    CHECK_EQ(cut.find("240W-99999") != std::string::npos, 1);
    CHECK_EQ(emlib::name_valid(cut) ? 1 : 0, 1);
    // Every listed brand with the largest watts and a four-digit ordinal still fits and keeps its tail.
    for (unsigned v = 0; v < 0x10000; v++) {
        const std::string n = name(v, 4 | (2u << 5) | (3u << 9), 9999);
        CHECK_EQ(n.size() <= 24 && n.find("240W-9999") != std::string::npos && emlib::name_valid(n) ? 1 : 0, 1);
    }
}

static void test_short_name_predicate() {
    // The predicate form sees the names already handed out through a callback, no array needed.
    std::vector<emname::Short83> taken;
    auto is_taken = [](const void* c, const emname::Short83& n) {
        for (const auto& u : *static_cast<const std::vector<emname::Short83>*>(c)) if (u == n) return true;
        return false;
    };
    for (const char* n : {"Anker-USB3.2G1-100W", "Anker-USB3.2G1-100W-2", "Anker-USB3.2G1-100W-3"})
        taken.push_back(emname::short_name(n, is_taken, &taken));
    CHECK_STR(std::string(taken[0].data(), 11).c_str(), "ANKER-~1JSN");
    CHECK_STR(std::string(taken[1].data(), 11).c_str(), "ANKER-~2JSN");
    CHECK_STR(std::string(taken[2].data(), 11).c_str(), "ANKER-~3JSN");
}

static void test_short_name() {
    std::vector<emname::Short83> taken;
    auto sn = [&](const char* n) {
        const emname::Short83 s = emname::short_name(n, taken);
        taken.push_back(s);
        return std::string(s.data(), s.size());
    };
    CHECK_STR(sn("Desk USB4").c_str(), "DESKUSB4JSN");
    CHECK_STR(sn("a b").c_str(), "AB      JSN");
    CHECK_STR(sn("Anker-USB3.2G1-100W").c_str(), "ANKER-~1JSN");
    CHECK_STR(sn("Anker-USB3.2G1-100W-2").c_str(), "ANKER-~2JSN");     // same cut base: next number
    CHECK_STR(sn("desk usb4").c_str(), "DESKUS~1JSN");                 // same short name as the first: numbered
    CHECK_STR(sn("!!!").c_str(), "CABLE   JSN");
    CHECK_STR(sn("!!!").c_str(), "CABLE~1 JSN");
    for (int i = 0; i < 150; i++) sn("Apple-USB4G3-240W");             // many collisions stay unique
    for (std::size_t i = 0; i < taken.size(); i++)
        for (std::size_t j = i + 1; j < taken.size(); j++) CHECK_EQ(taken[i] == taken[j] ? 1 : 0, 0);
}

static void test_sanitize() {
    std::array<char, emlib::kNameMax + 1> o;
    CHECK_EQ(emlib::sanitize("  My cable_1.5-m!?  ", o) ? 1 : 0, 1);
    CHECK_STR(o.data(), "My cable_1.5-m");
    CHECK_EQ(emlib::sanitize("\xC3\xA9\t#", o) ? 1 : 0, 0);                  // nothing valid left
    CHECK_EQ(emlib::sanitize("0123456789012345678901234567890", o) ? 1 : 0, 1);
    CHECK_EQ(std::strlen(o.data()), emlib::kNameMax);
    CHECK_EQ(emlib::sanitize("abcdefghijklmnopqrstuvw  x", o) ? 1 : 0, 1);      // cut at 24, trailing space trimmed
    CHECK_STR(o.data(), "abcdefghijklmnopqrstuvw");
    CHECK_EQ(emlib::name_valid("ok-name_1.0") ? 1 : 0, 1);
    CHECK_EQ(emlib::name_valid("") ? 1 : 0, 0);
    CHECK_EQ(emlib::name_valid(" lead") ? 1 : 0, 0);
    CHECK_EQ(emlib::name_valid("a/b") ? 1 : 0, 0);
    CHECK_EQ(emlib::name_valid("0123456789012345678901234") ? 1 : 0, 0);        // 25
}

static void test_layout() {
    CHECK_EQ(emlib::kFileSize, std::size_t(98));
    CHECK_EQ(emlib::kOffRec + emrec::kRecordSize, emlib::kFileSize);
    // the whole library at capacity fits the volume many times over (inline files, ~one 2 KB block per 20)
    CHECK_EQ(emlib::kCapacity * emlib::kFileSize < 96u * fs::kBlockSize / 2, 1);
}

static void test_save_list_get() {
    Vol v;
    emlib::Library l(v.f);
    CHECK_EQ(l.count(), 0u);
    const emlib::Result r = l.save(cable(1));
    CHECK_EQ(int(r.err), int(emlib::Err::Ok));
    CHECK_EQ(r.seq, 1);
    CHECK_EQ(r.existed ? 1 : 0, 0);
    emlib::Entry e;
    CHECK_EQ(l.get(1, e) ? 1 : 0, 1);
    CHECK_STR(e.name.data(), "0x7FF0-USB4G3-100W");
    CHECK_STR(reinterpret_cast<const char*>(e.rec.data()), "0x7FF0-USB4G3-100W");
    CHECK_EQ(emrec::valid(e.rec) ? 1 : 0, 1);
    CHECK_EQ(emrec::vdo(e.rec, 3), 0x40510001u);
    CHECK_EQ(l.save(cable(2)).seq, 2);
    CHECK_EQ(l.save(cable(3)).seq, 3);
    CHECK_EQ(seqs(l).size(), 3u);
    CHECK_EQ(seqs(l)[2], 3);
    CHECK_EQ(l.get(9, e) ? 1 : 0, 0);
    emlib::Library l2(v.f);                                // state lives in the volume only
    CHECK_EQ(l2.count(), 3u);
    CHECK_EQ(l2.save(cable(4)).seq, 4);
    CHECK_EQ(raw(l2, 4).size(), emlib::kFileSize);
    CHECK_EQ(v.f.exists("/emk/00.pk") ? 1 : 0, 1);                       // one packed file holds them all
}

static void test_duplicate_and_invalid() {
    Vol v;
    emlib::Library l(v.f);
    CHECK_EQ(l.save(cable(1)).seq, 1);
    v.d.reset_counters();
    const emlib::Result again = l.save(cable(1));
    CHECK_EQ(int(again.err), int(emlib::Err::Ok));
    CHECK_EQ(again.existed ? 1 : 0, 1);
    CHECK_EQ(again.seq, 1);
    CHECK_EQ(v.d.ops_done(), 0);                            // nothing written
    CHECK_EQ(l.count(), 1u);
    emrec::Record bad = cable(2);
    bad[10] ^= 0xFF;
    CHECK_EQ(int(l.save(bad).err), int(emlib::Err::Invalid));
    CHECK_EQ(l.count(), 1u);
}

static void test_delete() {
    Vol v;
    emlib::Library l(v.f);
    for (unsigned i = 1; i <= 4; i++) l.save(cable(i));
    CHECK_EQ(int(l.remove(2)), int(emlib::Err::Ok));
    CHECK_EQ(l.count(), 3u);
    emlib::Entry e;
    CHECK_EQ(l.get(2, e) ? 1 : 0, 0);
    CHECK_EQ(int(l.remove(2)), int(emlib::Err::NotFound));
    CHECK_EQ(int(l.remove(77)), int(emlib::Err::NotFound));
    CHECK_EQ(seqs(l)[1], 3);
    const emlib::Result r = l.save(cable(2));
    CHECK_EQ(r.existed ? 1 : 0, 0);
    CHECK_EQ(r.seq, 2);                                     // the lowest free number is reused
}

static void test_rename() {
    Vol v;
    {
        emlib::Library l(v.f);
        for (unsigned i = 1; i <= 3; i++) l.save(cable(i));
        CHECK_EQ(int(l.rename(2, "Desk USB4")), int(emlib::Err::Ok));
        CHECK_EQ(int(l.rename(2, "Desk USB4")), int(emlib::Err::Ok));
        CHECK_EQ(int(l.rename(1, "DESK usb4")), int(emlib::Err::Exists));
        CHECK_EQ(int(l.rename(1, "bad/name")), int(emlib::Err::Invalid));
        CHECK_EQ(int(l.rename(77, "x")), int(emlib::Err::NotFound));
        CHECK_EQ(int(l.rename(3, "this name is exactly 24c")), int(emlib::Err::Ok));
    }
    emlib::Library l(v.f);
    emlib::Entry e;
    CHECK_EQ(l.get(2, e) ? 1 : 0, 1);
    CHECK_STR(e.name.data(), "Desk USB4");
    CHECK_EQ(int(e.version), 2);
    CHECK_EQ(emrec::vdo(e.rec, 3), 0x40510002u);
    CHECK_EQ(emrec::valid(e.rec) ? 1 : 0, 1);
    CHECK_EQ(l.get(3, e) ? 1 : 0, 1);
    CHECK_STR(e.name.data(), "this name is exactly 24c");
    CHECK_EQ(l.count(), 3u);
    CHECK_EQ(int(l.rename(2, "other")), int(emlib::Err::Ok));
    CHECK_EQ(int(l.rename(1, "Desk USB4")), int(emlib::Err::Ok));
    for (int round = 0; round < 100; round++) {            // churn leaves renamed cables alone
        const auto s = seqs(l);
        l.remove(s.back());
        CHECK_EQ(int(l.save(cable(7000 + round)).err), int(emlib::Err::Ok));
    }
    CHECK_EQ(l.get(1, e) ? 1 : 0, 1);
    CHECK_STR(e.name.data(), "Desk USB4");
}

static void test_fill_to_capacity() {
    Vol v;
    emlib::Library l(v.f);
    for (unsigned i = 1; i <= emlib::kCapacity; i++) CHECK_EQ(int(l.save(cable(i)).err), int(emlib::Err::Ok));
    CHECK_EQ(l.count(), unsigned(emlib::kCapacity));
    CHECK_EQ(int(l.save(cable(5000)).err), int(emlib::Err::Full));
    CHECK_EQ(int(l.remove(40)), int(emlib::Err::Ok));
    const emlib::Result r = l.save(cable(5000));
    CHECK_EQ(int(r.err), int(emlib::Err::Ok));
    CHECK_EQ(l.count(), unsigned(emlib::kCapacity));
    emlib::Entry e;
    CHECK_EQ(l.get(41, e) ? 1 : 0, 1);
    CHECK_EQ(emrec::vdo(e.rec, 3), 0x40510000u + 41);
    CHECK_EQ(l.get(r.seq, e) ? 1 : 0, 1);
    CHECK_EQ(emrec::vdo(e.rec, 3), 0x40510000u + 5000);
    // 20 rounds, not 200: every round lists and reads all 140 files through littlefs, and (round * 37) % size already walks 20 spread-out slots.
    for (int round = 0; round < 20; round++) {             // churn at capacity stays consistent
        const auto s = seqs(l);
        CHECK_EQ(int(l.remove(s[(round * 37) % s.size()])), int(emlib::Err::Ok));
        CHECK_EQ(int(l.save(cable(6000 + round)).err), int(emlib::Err::Ok));
    }
    CHECK_EQ(seqs(l).size(), std::size_t(emlib::kCapacity));
}

static void test_foreign_files_ignored() {
    Vol v;
    emlib::Library l(v.f);
    l.save(cable(1));
    v.f.write_file("/emk/readme.txt", std::span<const std::uint8_t>());
    const std::array<std::uint8_t, 5> junk{1, 2, 3, 4, 5};
    v.f.write_file("/emk/0007.emk", junk);                 // wrong size: not listed
    CHECK_EQ(l.count(), 1u);
    emlib::Entry e;
    CHECK_EQ(l.get(7, e) ? 1 : 0, 0);
}

namespace {
emk_quirk::Quirks oppo_quirks() {
    emk_quirk::Quirks q;
    const std::array<std::uint32_t, 2> w = {0xAABBCCDDu, 0x11223344u};
    emk_quirk::add_row(q, emk_quirk::svdm_row(0x22D9, 31, emk_quirk::Kind::Ack, w));
    q.unmatched = emk_quirk::Unmatched::Nak;
    return q;
}
}  // namespace

// K2E2: the 98-byte K2E1 head, then the quirk block. A cable without quirks stays a K2E1 file.
static void test_quirks_roundtrip() {
    Vol v;
    emlib::Library l(v.f);
    const emk_quirk::Quirks q = oppo_quirks();
    const emlib::Result r = l.save(cable(1), q);
    CHECK_EQ(int(r.err), int(emlib::Err::Ok));
    CHECK_EQ(r.seq, 1);
    CHECK_EQ(raw(l, 1).size(), emlib::kFileSize + emk_quirk::block_size(1));
    emlib::Entry e;
    CHECK_EQ(l.get(1, e) ? 1 : 0, 1);
    CHECK_STR(e.name.data(), "0x7FF0-USB4G3-100W");
    CHECK_EQ(emrec::vdo(e.rec, 3), 0x40510001u);
    emk_quirk::Quirks back;
    CHECK_EQ(l.get_quirks(1, back) ? 1 : 0, 1);
    CHECK_EQ(back == q ? 1 : 0, 1);
    CHECK_EQ(l.count(), 1u);

    // no quirks: the old file form, and get_quirks answers an empty table
    CHECK_EQ(l.save(cable(2)).seq, 2);
    CHECK_EQ(raw(l, 2).size(), emlib::kFileSize);
    CHECK_EQ(l.get_quirks(2, back) ? 1 : 0, 1);
    CHECK_EQ(back.empty() ? 1 : 0, 1);
    CHECK_EQ(l.get_quirks(9, back) ? 1 : 0, 0);
}

static void test_quirks_dedup_rename_migration() {
    Vol v;
    emlib::Library l(v.f);
    const emk_quirk::Quirks q = oppo_quirks();
    // a plain cable and the same cable with quirks are different clones
    CHECK_EQ(l.save(cable(1)).seq, 1);
    const emlib::Result with = l.save(cable(1), q);
    CHECK_EQ(with.seq, 2);
    CHECK_EQ(with.existed ? 1 : 0, 0);
    emlib::Entry e;
    CHECK_EQ(l.get(2, e) ? 1 : 0, 1);
    CHECK_STR(e.name.data(), "0x7FF0-USB4G3-100W-2");
    // the same pair again: nothing written
    v.d.reset_counters();
    const emlib::Result again = l.save(cable(1), q);
    CHECK_EQ(again.existed ? 1 : 0, 1);
    CHECK_EQ(again.seq, 2);
    CHECK_EQ(v.d.ops_done(), 0);
    // different quirks: a third clone
    emk_quirk::Quirks q2 = q;
    q2.flags = emk_quirk::kQMsgIdEcho;
    CHECK_EQ(l.save(cable(1), q2).seq, 3);

    // a rename keeps the quirks
    CHECK_EQ(int(l.rename(2, "oppo clone")), int(emlib::Err::Ok));
    emk_quirk::Quirks back;
    CHECK_EQ(l.get_quirks(2, back) ? 1 : 0, 1);
    CHECK_EQ(back == q ? 1 : 0, 1);
    CHECK_EQ(l.get(2, e) ? 1 : 0, 1);
    CHECK_STR(e.name.data(), "oppo clone");
    CHECK_EQ(e.version, 2);

    // a K2E1 file written by an older build loads as an entry with empty quirks
    CHECK_EQ(l.remove(1) == emlib::Err::Ok ? 1 : 0, 1);
    CHECK_EQ(l.save(cable(5)).seq, 1);
    CHECK_EQ(l.get_quirks(1, back) ? 1 : 0, 1);
    CHECK_EQ(back.empty() ? 1 : 0, 1);
}

static void test_quirks_corrupt_block() {
    Vol v;
    emlib::Library l(v.f);
    l.save(cable(1), oppo_quirks());
    std::vector<std::uint8_t> b = raw(l, 1);
    CHECK_EQ(b.size() > emlib::kFileSize, 1);
    // a bad row (SOP mask 0) in a well-sized record: the cable still loads, the quirks do not
    b[emlib::kFileSize + emk_quirk::kBlockHeader] = 0;
    put_raw(l, 1, b);
    emlib::Entry e;
    emk_quirk::Quirks q;
    CHECK_EQ(l.get(1, e) ? 1 : 0, 1);
    CHECK_EQ(l.get_quirks(1, q) ? 1 : 0, 0);
    // a K2E2 record whose size matches no block is not listed
    const std::array<std::uint8_t, emlib::kFileSize + 5> odd{};
    put_raw(l, 7, odd);
    CHECK_EQ(l.count(), 1u);
}

// The one-file-per-cable layout of older builds packs at boot, cut anywhere: every cable stays, each old file goes once
// its record is in.
static void test_migrate_old_files() {
    Vol src;
    emlib::Library ls(src.f);
    std::vector<std::vector<std::uint8_t>> img;
    for (unsigned i = 1; i <= 20; i++) {
        ls.save(cable(i), i % 3 == 0 ? oppo_quirks() : emk_quirk::Quirks{});
        img.push_back(raw(ls, std::uint16_t(i)));
    }
    Vol base;
    base.f.mkdir("/emk");
    for (unsigned i = 1; i <= 20; i++) {
        char p[16];
        std::snprintf(p, sizeof p, "/emk/%04u.emk", i);
        base.f.write_file(p, img[i - 1]);
    }
    int ops = 0;
    {
        k2test::RamDisk d = base.d;
        fs::Fs f(d, kBlocks);
        f.mount();
        emlib::Library l(f);
        d.reset_counters();
        const emlib::Library::Moved m = l.migrate();
        ops = d.ops_done();
        CHECK_EQ(m.files, 20u);
        CHECK_EQ(int(m.err), int(packstore::Err::Ok));
        CHECK_EQ(l.count(), 20u);
        for (unsigned i = 1; i <= 20; i++) CHECK_COND(raw(l, std::uint16_t(i)) == img[i - 1]);
        CHECK_EQ(f.exists("/emk/0001.emk") ? 1 : 0, 0);
        CHECK_EQ(l.migrate().files, 0u);                       // once
    }
    unsigned bad = 0;
    for (int cut = 0; cut < ops; cut += 3) {
        k2test::RamDisk d = base.d;
        {
            fs::Fs f(d, kBlocks);
            f.mount();
            d.cut_after(cut);
            emlib::Library(f).migrate();
        }
        d.revive();
        fs::Fs g(d, kBlocks);
        g.mount();
        emlib::Library l(g);
        l.migrate();
        bool ok = l.count() == 20;
        for (unsigned i = 1; i <= 20 && ok; i++) ok = raw(l, std::uint16_t(i)) == img[i - 1];
        if (!ok && bad++ < 3) std::printf("  migrate: cut at %d of %d loses a cable\n", cut, ops);
    }
    CHECK_EQ(bad, 0u);
}

// A full library of old files packs in a dozen file writes: the boot cost (cost model of tests/ramdisk.hpp).
static void test_migrate_cost_at_capacity() {
    Vol src;
    emlib::Library ls(src.f);
    Vol base;
    base.f.mkdir("/emk");
    for (unsigned i = 1; i <= emlib::kCapacity; i++) {
        ls.save(cable(i));
        char p[16];
        std::snprintf(p, sizeof p, "/emk/%04u.emk", i);
        base.f.write_file(p, raw(ls, std::uint16_t(i)));
    }
    const std::uint32_t before = base.f.used_blocks();
    emlib::Library l(base.f);
    base.d.reset_counters();
    const emlib::Library::Moved m = l.migrate();
    std::printf("[emlib] migrate %u cables: %.0f ms (erases=%llu hw=%llu), blocks %u -> %u\n", m.files, base.d.cost_ms(),
                (unsigned long long)base.d.erases, (unsigned long long)base.d.halfwords, before, base.f.used_blocks());
    CHECK_EQ(m.files, unsigned(emlib::kCapacity));
    CHECK_EQ(l.count(), unsigned(emlib::kCapacity));
    CHECK_COND(base.d.cost_ms() < 10000);
}

// Power lost after every operation of a save, delete or rename: no earlier cable is ever lost.
static void test_power_loss() {
    Vol base;
    {
        emlib::Library l(base.f);
        for (unsigned i = 1; i <= 12; i++) l.save(cable(i));
    }
    for (int scenario = 0; scenario < 4; scenario++) {
        int total = 0;
        for (int cut = 0; cut < 400; cut++) {
            k2test::RamDisk d = base.d;
            d.revive();
            std::vector<std::uint16_t> before;
            {
                fs::Fs f(d, kBlocks);
                f.mount();
                emlib::Library l(f);
                before = seqs(l);
                d.reset_counters();
                d.cut_after(cut);
                if (scenario == 0) l.save(cable(9000));
                else if (scenario == 1) l.remove(before[5]);
                else if (scenario == 2) l.rename(before[5], "renamed");
                else {
                    const cable_full::Full full = tbt_read();
                    l.save_read(cable(6), &full);       // before[5]: the upgrade rewrites it
                }
            }
            const bool finished = !d.dead();
            d.revive();
            fs::Fs g(d, kBlocks);
            CHECK_EQ(g.mount() == fs::Err::Ok ? 1 : 0, 1);
            emlib::Library after(g);
            after.migrate();                                    // the boot: settles the store
            const auto now = seqs(after);
            for (std::uint16_t s : before) {
                if (scenario == 1 && s == before[5]) continue;
                emlib::Entry e;
                if (!after.get(s, e)) { CHECK_EQ(cut, -1); break; }
                if (emrec::vdo(e.rec, 3) != 0x40510000u + s) { CHECK_EQ(cut, -2); break; }
            }
            if (scenario == 2) {
                emlib::Entry e;
                CHECK_EQ(after.get(before[5], e) ? 1 : 0, 1);
                CHECK_EQ(std::strcmp(e.name.data(), "renamed") == 0 || std::strncmp(e.name.data(), "0x7FF0", 6) == 0, 1);
                CHECK_EQ(now.size(), before.size());
            }
            if (scenario == 3) {
                emlib::Entry e;
                CHECK_EQ(after.get(before[5], e), 1);
                const unsigned n = rows_of(after, before[5]);
                CHECK_EQ(n == 0 || n == 3, 1);
                CHECK_EQ(now.size(), before.size());
            }
            CHECK_EQ(now.size() <= before.size() + 1, 1);
            CHECK_EQ(int(after.save(cable(9500)).err), int(emlib::Err::Ok));
            total = cut;
            if (finished) break;
        }
        CHECK_EQ(total >= 1, 1);
    }
}

// A cable saved after a full read is a K2E2 record with its answers: the bytes of the golden vector. Without one it stays
// the 98-byte K2E1 record.
static void test_save_read_golden() {
    Vol v;
    emlib::Library l(v.f);
    const cable_full::Full full = tbt_read();
    const emlib::Result r = l.save_read(golden_cable(), &full);
    CHECK_EQ(int(r.err), int(emlib::Err::Ok));
    CHECK_EQ(r.existed, 0);
    CHECK_EQ(r.updated, 0);
    CHECK_EQ(r.dropped, 0);
    const std::vector<std::uint8_t> want = hex_file("tests/fixtures/cable_full_record.hex");
    const std::vector<std::uint8_t> got = raw(l, 1);
    CHECK_EQ(got.size(), want.size());
    CHECK_EQ(got == want, 1);
    // no full read, or one that answered nothing: as small as before
    Vol w;
    emlib::Library s(w.f);
    s.save_read(golden_cable(), nullptr);
    CHECK_EQ(raw(s, 1).size(), emlib::kFileSize);
    cable_full::Full silent;
    silent.valid = true;
    s.save_read(cable(2), &silent);
    CHECK_EQ(raw(s, 2).size(), emlib::kFileSize);
}

// Saved plain, then saved again after a full read: the same entry gets the answers and keeps its number and name.
static void test_save_read_upgrades_the_entry() {
    Vol v;
    emlib::Library l(v.f);
    CHECK_EQ(l.save_read(cable(1), nullptr).seq, 1);
    CHECK_EQ(int(l.rename(1, "bench cable")), int(emlib::Err::Ok));
    CHECK_EQ(l.save_read(cable(2), nullptr).seq, 2);
    cable_full::Full full = tbt_read();
    full.p1.mode_ack = 1;                               // the DisplayPort modes did not answer this time
    emlib::Result r = l.save_read(cable(1), &full);
    CHECK_EQ(int(r.err), int(emlib::Err::Ok));
    CHECK_EQ(r.seq, 1);
    CHECK_EQ(r.existed, 0);
    CHECK_EQ(r.updated, 1);
    CHECK_EQ(l.count(), 2);
    emlib::Entry e;
    CHECK_EQ(l.get(1, e), 1);
    CHECK_STR(e.name.data(), "bench cable");
    CHECK_EQ(e.version, 3);
    CHECK_EQ(rows_of(l, 1), 2);
    // a plain save of it now, or the same read again: already saved, nothing written
    v.d.reset_counters();
    for (const cable_full::Full* f : {static_cast<const cable_full::Full*>(nullptr), static_cast<const cable_full::Full*>(&full)}) {
        r = l.save_read(cable(1), f);
        CHECK_EQ(r.existed, 1);
        CHECK_EQ(r.updated, 0);
        CHECK_EQ(r.seq, 1);
    }
    CHECK_EQ(v.d.ops_done(), 0);
    // a fuller read adds to it; the earlier, smaller one then says already saved
    const cable_full::Full all = tbt_read();
    r = l.save_read(cable(1), &all);
    CHECK_EQ(r.updated, 1);
    CHECK_EQ(r.seq, 1);
    CHECK_EQ(rows_of(l, 1), 3);
    CHECK_EQ(l.save_read(cable(1), &full).existed, 1);
    CHECK_EQ(l.count(), 2);
    CHECK_EQ(rows_of(l, 2), 0);
}

// A learned clone with answers of its own is left as it is: the full read becomes a second entry.
static void test_save_read_leaves_a_learned_clone() {
    Vol v;
    emlib::Library l(v.f);
    CHECK_EQ(l.save(cable(1), oppo_quirks()).seq, 1);
    const std::vector<std::uint8_t> before = raw(l, 1);
    const cable_full::Full full = tbt_read();
    const emlib::Result r = l.save_read(cable(1), &full);
    CHECK_EQ(int(r.err), int(emlib::Err::Ok));
    CHECK_EQ(r.seq, 2);
    CHECK_EQ(r.updated, 0);
    CHECK_EQ(raw(l, 1) == before, 1);
    // two reads that disagree are two cables
    cable_full::Full other = tbt_read();
    other.p1.mode[1] = 0x00000C45;
    CHECK_EQ(l.save_read(cable(1), &other).seq, 3);
}

// More than eight answers: the first eight are stored and the result says how many were left out.
static void test_save_read_says_what_it_left_out() {
    Vol v;
    emlib::Library l(v.f);
    cable_full::Full f;
    f.valid = true;
    for (cable_full::Plug* p : {&f.p1, &f.p2}) {
        p->svids_ack = true;
        p->nsvid = 4;
        p->svid = {0x8087, 0xFF01, 0x2717, 0x22D9};
        p->mode_ack = 0xF;
    }
    f.id2_ack = true;
    f.id2_n = 4;
    l.save_read(cable(1), nullptr);
    const emlib::Result r = l.save_read(cable(1), &f);
    CHECK_EQ(r.updated, 1);
    CHECK_EQ(r.dropped, 3);
    CHECK_EQ(rows_of(l, 1), 8);
    const emlib::Result again = l.save_read(cable(1), &f);
    CHECK_EQ(again.existed, 1);
    CHECK_EQ(again.dropped, 0);
    CHECK_EQ(l.save_read(cable(2), &f).dropped, 3);
}

// A volume with no room: the upgrade is refused as Full and the stored record is as it was.
static void test_save_read_on_a_full_volume() {
    Vol v;
    emlib::Library l(v.f);
    l.save_read(cable(1), nullptr);
    const std::vector<std::uint8_t> before = raw(l, 1);
    std::array<std::uint8_t, 2000> junk{};
    for (unsigned i = 0; i < 200; i++) {
        char path[16];
        std::snprintf(path, sizeof path, "/junk%u", i);
        if (v.f.write_file(path, junk) != fs::Err::Ok) break;
    }
    const cable_full::Full full = tbt_read();
    const emlib::Result r = l.save_read(cable(1), &full);
    CHECK_EQ(int(r.err), int(emlib::Err::Full));
    CHECK_EQ(r.updated, 1);
    CHECK_EQ(raw(l, 1) == before, 1);
    CHECK_EQ(l.count(), 1);
}

// The stored record read back in chunks (the USB read): the golden bytes, then nothing past the end.
static void test_record_chunks() {
    Vol v;
    emlib::Library l(v.f);
    const cable_full::Full full = tbt_read();
    l.save_read(golden_cable(), &full);
    const std::vector<std::uint8_t> want = hex_file("tests/fixtures/cable_full_record.hex");
    std::vector<std::uint8_t> got;
    std::array<std::uint8_t, 55> chunk{};
    std::size_t total = 0;
    for (std::size_t off = 0, n = 1; n != 0; off += n) {
        n = l.record(1, off, chunk, total);
        got.insert(got.end(), chunk.begin(), chunk.begin() + n);
        CHECK_EQ(total, want.size());
    }
    CHECK_EQ(got == want, 1);
    CHECK_EQ(l.record(1, want.size() + 5, chunk, total), 0);
    CHECK_EQ(l.record(7, 0, chunk, total), 0);
    CHECK_EQ(total, 0);
}

int main() {
    test_record_chunks();
    test_name();
    test_short_name();
    test_short_name_predicate();
    test_sanitize();
    test_layout();
    test_save_list_get();
    test_duplicate_and_invalid();
    test_delete();
    test_fill_to_capacity();
    test_foreign_files_ignored();
    test_rename();
    test_quirks_roundtrip();
    test_quirks_dedup_rename_migration();
    test_quirks_corrupt_block();
    test_save_read_golden();
    test_save_read_upgrades_the_entry();
    test_save_read_leaves_a_learned_clone();
    test_save_read_says_what_it_left_out();
    test_save_read_on_a_full_volume();
    test_migrate_old_files();
    test_migrate_cost_at_capacity();
    test_power_loss();
    return test_report("test_emlib");
}
