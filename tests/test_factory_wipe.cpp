// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for factory wipe over the unified writable range (0x080CB000..0x080FF800).
#include <cstring>
#include <vector>

#include "k2/core/factory_wipe.hpp"
#include "test_util.h"

using namespace k2;

namespace {

struct FakeFlash {
    static constexpr std::uint32_t kBase = flash::kFsBase;
    std::vector<std::uint8_t> mem = std::vector<std::uint8_t>(flash::kFlashEnd - kBase, 0xA5);
    std::vector<std::uint32_t> erased;
    std::vector<std::uint32_t> stuck;
    std::uint32_t fail_at = 0;
    flash::Status fail_status = flash::Status::ProgramError;

    flash::Status erase(std::uint32_t addr) {
        erased.push_back(addr);
        if (addr == fail_at) return fail_status;
        for (std::uint32_t s : stuck)
            if (s == addr) return flash::Status::Ok;
        std::memset(&mem[addr - kBase], 0xFF, flash::kSectorSize);
        return flash::Status::Ok;
    }
    flash::Status program(std::uint32_t, std::uint16_t) { return flash::Status::Refused; }
    std::uint16_t read(std::uint32_t addr) const {
        return static_cast<std::uint16_t>(mem[addr - kBase] | (mem[addr - kBase + 1] << 8));
    }
    bool blank_sector(std::uint32_t addr) const {
        for (std::uint32_t a = addr; a < addr + flash::kSectorSize; a++)
            if (mem[a - kBase] != 0xFF) return false;
        return true;
    }
    std::vector<std::uint8_t> range(std::uint32_t a, std::uint32_t b) const {
        return {mem.begin() + (a - kBase), mem.begin() + (b - kBase)};
    }
};

struct FakeEnv {
    FakeFlash flash;
    std::vector<int> events;   // 0 unmount, 1 erase, 2 blank, 3 clear_backup
    int unmounts = 0, backups = 0;
    std::uint32_t verify_fail_at = 0;

    void unmount() { unmounts++; events.push_back(0); }
    std::uint16_t read16(std::uint32_t addr) const { return flash.read(addr); }
    k2::flash::Status erase(std::uint32_t addr) {
        events.push_back(1);
        return k2::flash::store_erase_guarded(flash, addr);
    }
    bool blank(std::uint32_t addr) {
        events.push_back(2);
        return addr != verify_fail_at && flash.blank_sector(addr);
    }
    void clear_backup() { backups++; events.push_back(3); }
};

static_assert(factory_wipe::Env<FakeEnv>);

}  // namespace

static void test_sector_list() {
    CHECK_EQ(factory_wipe::kFsSectors, 105u);
    CHECK_EQ(factory_wipe::fs_sector_addr(0), 0x080CB000u);
    CHECK_EQ(factory_wipe::fs_sector_addr(104), 0x080FF000u);
    CHECK_EQ(factory_wipe::fs_sector_addr(105), 0u);
    for (unsigned i = 0; i < factory_wipe::kFsSectors; i++) {
        const std::uint32_t a = factory_wipe::fs_sector_addr(i);
        CHECK_EQ(a % 0x800, 0u);
        CHECK_EQ(flash::store_sector_allowed(a), 1);
    }
    CHECK_EQ(flash::store_sector_allowed(0x080FF800u), 0);
}

static void test_clean_run_keeps_top_page() {
    FakeEnv env;
    const std::vector<std::uint8_t> kept_before = env.flash.range(0x080FF800, 0x08100000);
    const factory_wipe::Result r = factory_wipe::run(env);
    CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::Ok));
    CHECK_EQ(r.sectors, 105u);
    CHECK_EQ(r.erased, 105u);
    CHECK_EQ(r.verified, 105u);
    CHECK_EQ(r.failed, 0u);
    CHECK_EQ(env.unmounts, 1);
    CHECK_EQ(env.backups, 1);
    CHECK_EQ(env.flash.erased.front(), 0x080CB000u);
    CHECK_EQ(env.flash.erased.back(), 0x080FF000u);
    CHECK_EQ(env.flash.range(0x080FF800, 0x08100000) == kept_before, 1);
    CHECK_EQ(env.events.size(), 1u + 105 + 105 + 1);
    CHECK_EQ(env.events.front(), 0);
    CHECK_EQ(env.events.back(), 3);
}

static void test_stops_on_erase_and_verify_error() {
    {
        FakeEnv env;
        env.flash.fail_at = flash::fs_block_addr(2);
        const factory_wipe::Result r = factory_wipe::run(env);
        CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::EraseFailed));
        CHECK_EQ(r.first_fail, flash::fs_block_addr(2));
        CHECK_EQ(r.erased, 2u);
        CHECK_EQ(env.backups, 0);
    }
    {
        FakeEnv env;
        env.verify_fail_at = flash::fs_block_addr(1);
        const factory_wipe::Result r = factory_wipe::run(env);
        CHECK_EQ(static_cast<int>(r.err), static_cast<int>(factory_wipe::Err::VerifyFailed));
        CHECK_EQ(r.first_fail, flash::fs_block_addr(1));
        CHECK_EQ(r.failed, 1u);
        CHECK_EQ(env.backups, 0);
    }
}

int main() {
    test_sector_list();
    test_clean_run_keeps_top_page();
    test_stops_on_erase_and_verify_error();
    return test_report("test_factory_wipe");
}
