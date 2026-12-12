// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The flash regions of every storage module must be disjoint; k2/drivers/flash_map.hpp asserts it at compile
// time, this test adds the addresses the docs promise.
#include <cstdio>

#include "k2/drivers/flash_map.hpp"
#include "test_util.h"

using namespace k2;

namespace {

void test_unified_block_map() {
    CHECK_EQ(flash::kFsBase, 0x080CB000u);
    CHECK_EQ(flash::kFsEnd, 0x080F7800u);
    CHECK_EQ(flash::kFsBlocks, 89u);
    CHECK_EQ(flash::kFsVolumeBlocks, 89u);
    CHECK_EQ(flash::fs_block_addr(0), 0x080CB000u);
    CHECK_EQ(flash::fs_block_addr(88), 0x080F7000u);
    CHECK_EQ(flash::fs_block_addr(89), 0u);
    for (std::uint32_t i = 0; i < flash::kFsBlocks; i++) {
        const std::uint32_t a = flash::fs_block_addr(i);
        CHECK_EQ(a % flash::kSectorSize, 0u);
        CHECK_EQ(flash::kept_page(a), 0);
        CHECK_EQ(flash::fs_sector(a), 1);
        CHECK_EQ(flash::erase_allowed(a), 1);
        CHECK_EQ(flash::store_allowed(a, 2), 1);
    }
    CHECK_EQ(flash::kBbRingBase, 0x080F7800u);
    CHECK_EQ(flash::kBbRingSectors, 12u);
    CHECK_EQ(flash::kStageBase, 0x080FD800u);
    CHECK_EQ(flash::kStageSectors, 4u);
    CHECK_EQ(flash::kStageBase + flash::kStageSectors * flash::kSectorSize, flash::kRingEnd);
    CHECK_EQ(flash::kRingSectors, 16u);
    CHECK_EQ(flash::kRingEnd, 0x080FF800u);
    CHECK_EQ(flash::kept_page(0x080FF800), 1);
    CHECK_EQ(flash::kept_page(0x080FFFFE), 1);
    CHECK_EQ(flash::kept_page(0x080FF000), 0);
    CHECK_EQ(flash::store_allowed(0x080FF000, 0x800), 1);
    CHECK_EQ(flash::store_allowed(0x080FF000, 0x802), 0);
    CHECK_EQ(flash::erase_allowed(0x080FF800), 0);
    CHECK_EQ(flash::store_allowed(0x080FF800, 2), 0);
    CHECK_EQ(flash::erase_allowed(flash::kFsBase - flash::kSectorSize), 0);
}

}  // namespace

int main() {
    test_unified_block_map();
    CHECK_EQ(flashmap::regions_ok(), 1);
    return test_report("test_flash_map");
}
