// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// fs put: restores one file of an older volume (tools/fs_carry.py, `k2_remote fs restore`) into the volume. The bytes go
// into a staging file in request-sized chunks; the commit renames it over the target, so a power cut leaves the old file
// or the new one. Only store paths that are safe to restore are accepted; files of a store directory are never replaced,
// root settings files are. The firmware reads what it restores at the next boot (the boot packs old per-cable files).
// Pure code over k2::fs::Fs, host-tested by tests/test_fs_put.cpp.
#pragma once
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

#include "k2/core/fs.hpp"

namespace k2::fsput {

inline constexpr const char* kStage = "/put.tmp";   // k2-plain: fs path
inline constexpr std::uint32_t kMax = 8192;          // above any store file (a packed file is 1280 B)

enum class Err : std::uint8_t { Ok, Refused, Offset, Size, Exists, Fs };

// Root settings files and the files directly inside a store directory, minus the journals of a run in progress.
inline bool allowed(std::string_view p) {
    constexpr std::string_view kFiles[] = {"/usb.cfg", "/prefs.cfg", "/cable.cfg", "/idle.cfg", "/rd.rec"};   // k2-plain: fs paths
    constexpr std::string_view kDirs[] = {"/emk/", "/rc/", "/twin/", "/bt/", "/lp/", "/ps/"};                // k2-plain: fs paths
    constexpr std::string_view kSkip[] = {"/bt/live.rec", "/ps/run.rec"};                                   // k2-plain: fs paths
    for (auto f : kFiles)
        if (p == f) return true;
    for (auto s : kSkip)
        if (p == s) return false;
    for (auto d : kDirs) {
        if (!p.starts_with(d)) continue;
        const std::string_view name = p.substr(d.size());
        return !name.empty() && name.size() <= LFS_NAME_MAX && p.size() < fs::kPathMax && name.find('/') == name.npos &&
               name[0] != '.' && !name.ends_with(".tmp");
    }
    return false;
}

// Drops any earlier staging.
inline Err begin(fs::Fs& fs) {
    const fs::Err e = fs.remove(kStage);
    return e == fs::Err::Ok || e == fs::Err::NotFound ? Err::Ok : Err::Fs;
}

// Appends `data` at `off`, which must be the staged size so far (a lost or repeated chunk shows).
inline Err chunk(fs::Fs& fs, std::uint32_t off, std::span<const std::uint8_t> data) {
    if (off + data.size() > kMax) return Err::Size;
    std::size_t have = 0;
    const fs::Err s = fs.size_of(kStage, have);
    if (s == fs::Err::NotFound) have = 0;
    else if (s != fs::Err::Ok) return Err::Fs;
    if (have != off) return Err::Offset;
    return fs.append_file(kStage, data) == fs::Err::Ok ? Err::Ok : Err::Fs;
}

// Renames the staging file of exactly `total` bytes over `path` (its directory made first).
inline Err commit(fs::Fs& fs, std::uint32_t total, std::string_view path) {
    if (!allowed(path)) return Err::Refused;
    if (total == 0 && fs.write_file(kStage, {}) != fs::Err::Ok) return Err::Fs;   // an empty file: nothing was appended
    std::size_t have = 0;
    if (fs.size_of(kStage, have) != fs::Err::Ok || have != total) return Err::Size;
    char p[fs::kPathMax] = {};
    std::memcpy(p, path.data(), path.size());
    const std::size_t slash = path.rfind('/');
    if (slash != 0) {   // a store file: its directory, and never over a file the store already holds
        p[slash] = 0;
        if (fs.mkdir(p) != fs::Err::Ok) return Err::Fs;
        p[slash] = '/';
        if (fs.exists(p)) return Err::Exists;
    }
    return fs.rename(kStage, p) == fs::Err::Ok ? Err::Ok : Err::Fs;
}

}  // namespace k2::fsput
