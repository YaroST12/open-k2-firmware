// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// fs put (k2/core/fs_put.hpp): the allowlist, the staged chunk upload and its atomic commit.
#include <array>
#include <cstring>

#include "k2/core/fs.hpp"
#include "k2/core/fs_put.hpp"
#include "ramdisk.hpp"
#include "test_util.h"

namespace fp = k2::fsput;

namespace {
constexpr std::uint32_t kBlocks = 40;

struct Vol {
    k2test::RamDisk disk{kBlocks};
    k2::fs::Fs fs{disk, kBlocks};
    Vol() {
        bool formatted = false;
        fs.mount_or_format(formatted);
    }
};

std::span<const std::uint8_t> bytes(const char* s) { return {reinterpret_cast<const std::uint8_t*>(s), std::strlen(s)}; }

fp::Err put(k2::fs::Fs& fs, const char* path, std::span<const std::uint8_t> data) {
    fp::Err e = fp::begin(fs);
    for (std::size_t off = 0; e == fp::Err::Ok && off < data.size(); off += 50)
        e = fp::chunk(fs, std::uint32_t(off), data.subspan(off, data.size() - off < 50 ? data.size() - off : 50));
    return e == fp::Err::Ok ? fp::commit(fs, std::uint32_t(data.size()), path) : e;
}

void test_allowlist() {
    CHECK_COND(fp::allowed("/usb.cfg"));
    CHECK_COND(fp::allowed("/prefs.cfg"));
    CHECK_COND(fp::allowed("/rd.rec"));
    CHECK_COND(fp::allowed("/emk/0001.emk"));
    CHECK_COND(fp::allowed("/rc/3"));
    CHECK_COND(fp::allowed("/twin/00.twn"));
    CHECK_COND(fp::allowed("/bt/4.rec"));
    CHECK_COND(fp::allowed("/lp/last.rec"));
    CHECK_COND(!fp::allowed("/bt/live.rec"));     // an open run's journal
    CHECK_COND(!fp::allowed("/ps/run.rec"));
    CHECK_COND(!fp::allowed("/jr/fin.rec"));
    CHECK_COND(!fp::allowed("/.legacy"));
    CHECK_COND(!fp::allowed("/emk/a/b"));
    CHECK_COND(!fp::allowed("/emk/"));
    CHECK_COND(!fp::allowed("/emk/x.tmp"));
    CHECK_COND(!fp::allowed("/emk/.."));
    CHECK_COND(!fp::allowed("emk/0001.emk"));
    CHECK_COND(!fp::allowed("/usb.cfgx"));
}

void test_roundtrip() {
    Vol v;
    std::array<std::uint8_t, 300> data{};
    for (std::size_t i = 0; i < data.size(); i++) data[i] = std::uint8_t(i * 7);
    CHECK_EQ(int(put(v.fs, "/emk/0001.emk", data)), int(fp::Err::Ok));
    std::array<std::uint8_t, 400> got{};
    std::size_t n = 0;
    CHECK_EQ(int(v.fs.read_file("/emk/0001.emk", got, n)), int(k2::fs::Err::Ok));
    CHECK_EQ(n, data.size());
    CHECK_COND(std::memcmp(got.data(), data.data(), n) == 0);
    CHECK_COND(!v.fs.exists(fp::kStage));
}

void test_refusals() {
    Vol v;
    CHECK_EQ(int(put(v.fs, "/.legacy", bytes("1"))), int(fp::Err::Refused));
    CHECK_COND(!v.fs.exists("/.legacy"));
    // a chunk out of order is refused and the commit sees a short stage
    CHECK_EQ(int(fp::begin(v.fs)), int(fp::Err::Ok));
    CHECK_EQ(int(fp::chunk(v.fs, 0, bytes("abcd"))), int(fp::Err::Ok));
    CHECK_EQ(int(fp::chunk(v.fs, 8, bytes("efgh"))), int(fp::Err::Offset));
    CHECK_EQ(int(fp::commit(v.fs, 8, "/usb.cfg")), int(fp::Err::Size));
    CHECK_COND(!v.fs.exists("/usb.cfg"));
    // over the cap
    CHECK_EQ(int(fp::chunk(v.fs, fp::kMax, bytes("x"))), int(fp::Err::Size));
    // a store file is never replaced; a root settings file is
    CHECK_EQ(int(put(v.fs, "/bt/4.rec", bytes("old"))), int(fp::Err::Ok));
    CHECK_EQ(int(put(v.fs, "/bt/4.rec", bytes("new"))), int(fp::Err::Exists));
    CHECK_EQ(int(put(v.fs, "/usb.cfg", bytes("one"))), int(fp::Err::Ok));
    CHECK_EQ(int(put(v.fs, "/usb.cfg", bytes("two"))), int(fp::Err::Ok));
    std::array<std::uint8_t, 8> got{};
    std::size_t n = 0;
    v.fs.read_file("/usb.cfg", got, n);
    CHECK_COND(n == 3 && std::memcmp(got.data(), "two", 3) == 0);
    v.fs.read_file("/bt/4.rec", got, n);
    CHECK_COND(n == 3 && std::memcmp(got.data(), "old", 3) == 0);
}

// A power cut anywhere in the commit leaves the old file or the new one, never a mix.
void test_commit_atomic() {
    for (int cut = 0; cut < 64; cut++) {
        Vol v;
        CHECK_EQ(int(put(v.fs, "/prefs.cfg", bytes("old-prefs"))), int(fp::Err::Ok));
        fp::begin(v.fs);
        fp::chunk(v.fs, 0, bytes("new-prefs!"));
        v.disk.cut_after(cut);
        fp::commit(v.fs, 10, "/prefs.cfg");
        v.disk.revive();
        v.fs.unmount();
        CHECK_EQ(int(v.fs.mount()), int(k2::fs::Err::Ok));
        std::array<std::uint8_t, 16> got{};
        std::size_t n = 0;
        CHECK_EQ(int(v.fs.read_file("/prefs.cfg", got, n)), int(k2::fs::Err::Ok));
        CHECK_COND((n == 9 && std::memcmp(got.data(), "old-prefs", 9) == 0) || (n == 10 && std::memcmp(got.data(), "new-prefs!", 10) == 0));
    }
}
}  // namespace

int main() {
    test_allowlist();
    test_roundtrip();
    test_refusals();
    test_commit_atomic();
    return test_report("test_fs_put");
}
