// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The firmware version string ("1.4.2-3-abcd1234[-dirty]", version.hpp) as packed numbers, parsed at compile time, so a saved result can
// name the build that made it. Pure; host-tested by tests/test_provenance.cpp.
#pragma once
#include <cstdint>
#include <string_view>

namespace k2 {

struct FwId {
    std::uint8_t major = 0, minor = 0, patch = 0;
    std::uint32_t iter = 0;   // commits since the release tag, 24 bits on the wire (saturates)
    std::uint32_t hash = 0;   // the commit's first 8 hex digits
    bool dirty = false;
    bool known = false;       // false: the build had no version (the "0.0.0-0-unknown" fallback) or the text did not parse
    constexpr bool operator==(const FwId&) const = default;
};

namespace fwid_detail {
constexpr int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
// Decimal digits from `at` up to `stop`: false on none, a non-digit or an overflow past `max`.
constexpr bool num(std::string_view s, std::size_t& at, char stop, std::uint32_t max, std::uint32_t& out) {
    out = 0;
    const std::size_t from = at;
    for (; at < s.size() && s[at] != stop; ++at) {
        if (s[at] < '0' || s[at] > '9') return false;
        out = out * 10u + std::uint32_t(s[at] - '0');
        if (out > max) return false;
    }
    if (at == from) return false;
    if (stop) { if (at >= s.size()) return false; ++at; }
    return true;
}
}  // namespace fwid_detail

constexpr FwId parse_fw(std::string_view s) {
    FwId f;
    std::size_t at = 0;
    std::uint32_t ma = 0, mi = 0, pa = 0, it = 0;
    if (!fwid_detail::num(s, at, '.', 255, ma) || !fwid_detail::num(s, at, '.', 255, mi) || !fwid_detail::num(s, at, '-', 255, pa) ||
        !fwid_detail::num(s, at, '-', 0xFFFFFFu, it))
        return {};
    std::uint32_t h = 0;
    unsigned n = 0;
    for (; at < s.size() && s[at] != '-'; ++at, ++n) {
        const int d = fwid_detail::hex(s[at]);
        if (d < 0) return {};
        if (n < 8) h = h << 4 | std::uint32_t(d);   // a longer abbreviation keeps its first 8 digits
    }
    if (n == 0) return {};
    const std::string_view tail = s.substr(at);
    if (!tail.empty() && tail != "-dirty") return {};
    f.major = std::uint8_t(ma); f.minor = std::uint8_t(mi); f.patch = std::uint8_t(pa);
    f.iter = it; f.hash = h; f.dirty = !tail.empty(); f.known = true;
    return f;
}

}  // namespace k2
