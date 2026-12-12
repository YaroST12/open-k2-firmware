// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The flash map in one place: every region above the application, checked at compile time for overlap.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "k2/drivers/flash.hpp"

namespace k2::flashmap {

enum class Access : std::uint8_t { Fs, Ring, Kept };

struct Region {
    const char *name;
    std::uint32_t begin;
    std::uint32_t end;       // one past the last byte
    Access access;
};

// Ascending address order.
// k2-plain-begin: names only for compile-time checks, never read at run time
inline constexpr std::array<Region, 4> kRegions{{
    {"littlefs", flash::kFsBase, flash::kFsEnd, Access::Fs},
    {"debug ring", flash::kBbRingBase, flash::kStageBase, Access::Ring},
    {"stage ring", flash::kStageBase, flash::kRingEnd, Access::Ring},
    {"kept top page", flash::kKeptPages[0], flash::kKeptPages[0] + flash::kSectorSize, Access::Kept},
}};
// k2-plain-end

constexpr bool regions_ok() {
    for (std::size_t i = 0; i < kRegions.size(); i++) {
        const Region &r = kRegions[i];
        if (r.begin % flash::kSectorSize != 0 || r.end % flash::kSectorSize != 0 || r.begin >= r.end) return false;
        if (i > 0 && kRegions[i - 1].end != r.begin) return false;
    }
    return kRegions.front().begin == flash::kFsBase && kRegions.back().end == flash::kFlashEnd;
}
static_assert(regions_ok(), "flash regions overlap, are misaligned, or have gaps");

}  // namespace k2::flashmap
