// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the flash write allow-list, the guarded programmer and the DFU entry sequence.
// The hardware sits behind two small fakes, so what is checked is policy: which addresses ever
// reach the flash controller, in which order, and when the reset is (not) taken.
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "k2/drivers/dfu.hpp"
#include "k2/drivers/flash.hpp"
#include "test_util.h"

using namespace k2;

namespace {

// A flash array that records every program request and models "program can only clear bits".
struct FakeFlash {
    std::vector<std::pair<uint32_t, uint16_t>> programmed;
    uint32_t word_at_marker = 0x30303032 + 0;  // overwritten in main()
    uint16_t mem[4] = {0x324B, 0x3030, 0xFFFE, 0xFFFF};  // 0x08004010, 12, 0x08004400, 02
    flash::Status result = flash::Status::Ok;
    bool stuck = false;  // a controller that reports Ok but changes nothing

    static int slot(uint32_t a) {
        switch (a) {
        case 0x08004010: return 0;
        case 0x08004012: return 1;
        case 0x08004400: return 2;
        case 0x08004402: return 3;
        default: return -1;
        }
    }
    flash::Status program(uint32_t addr, uint16_t v) {
        programmed.emplace_back(addr, v);
        if (result != flash::Status::Ok) return result;
        const int s = slot(addr);
        if (s >= 0 && !stuck) mem[s] &= v;
        return flash::Status::Ok;
    }
    uint16_t read(uint32_t addr) const {
        const int s = slot(addr);
        return s >= 0 ? mem[s] : 0xFFFF;
    }
};

// A store window for program_units: 16 bytes at 0x080CB000 that only clear bits, every op recorded.
struct FakeStore {
    static constexpr uint32_t kBase = 0x080CB000;
    std::array<uint8_t, 16> mem{};
    std::vector<std::pair<uint32_t, uint32_t>> halves, words;
    FakeStore() { mem.fill(0xFF); }
    flash::Status program(uint32_t a, uint16_t v) {
        halves.emplace_back(a, v);
        mem[a - kBase] &= uint8_t(v); mem[a - kBase + 1] &= uint8_t(v >> 8);
        return flash::Status::Ok;
    }
    flash::Status program_word(uint32_t a, uint32_t w) {
        words.emplace_back(a, w);
        for (int k = 0; k < 4; k++) mem[a - kBase + k] &= uint8_t(w >> (8 * k));
        return flash::Status::Ok;
    }
    uint32_t read32(uint32_t a) const {
        uint32_t w = 0;
        for (int k = 0; k < 4; k++) w |= uint32_t(mem[a - kBase + k]) << (8 * k);
        return w;
    }
};

struct FakeEnv {
    std::string log;
    int flushes = 0, resets = 0, clears = 0, detaches = 0;
    bool clear_ok = true, marker_gone = true;
    std::vector<std::string> order;
    void say(std::string_view m) { log += m; order.push_back("log"); }
    void flush() { flushes++; order.push_back("flush"); }
    bool clear_marker() { clears++; order.push_back("clear"); return clear_ok; }
    bool marker_cleared() { order.push_back("verify"); return marker_gone; }
    void detach() { detaches++; order.push_back("detach"); }
    void dump_ram() { dumps++; order.push_back("dump"); }
    void park() { parks++; order.push_back("park"); }
    void reset(dfu::ResetMode m) { resets++; mode = m; order.push_back("reset"); }
    int dumps = 0, parks = 0;
    dfu::ResetMode mode = dfu::ResetMode::Sys;
};

}  // namespace

int main() {
    // ---- allow-list: exactly the two half-words of the chosen marker word, value 0 only ------
    CHECK_EQ(flash::allowed(0x08004010, 0), 1);
    CHECK_EQ(flash::allowed(0x08004012, 0), 1);
    CHECK_EQ(flash::kDfuMarkerAddr, 0x08004010u);
    CHECK_EQ(flash::allowed(0x08004010, 0x0001), 0);      // not a pure clear
    CHECK_EQ(flash::allowed(0x08004010, 0xFFFF), 0);
    CHECK_EQ(flash::allowed(0x08004011, 0), 0);           // misaligned
    CHECK_EQ(flash::allowed(0x08004014, 0), 0);           // next word of the signature slot
    CHECK_EQ(flash::allowed(0x08004000, 0), 0);           // version word
    CHECK_EQ(flash::allowed(0x08004400, 0), 0);           // commit marker (not the chosen one)
    CHECK_EQ(flash::allowed(0x08004404, 0), 0);           // first code word
    CHECK_EQ(flash::allowed(0x08003800, 0), 0);           // vector table
    CHECK_EQ(flash::allowed(0x08003000, 0), 0);           // bootloader region
    CHECK_EQ(flash::allowed(0x08000000, 0), 0);           // bootloader
    CHECK_EQ(flash::allowed(0x080E3000, 0), 0);           // settings page
    CHECK_EQ(flash::allowed(0x20000000, 0), 0);           // RAM
    CHECK_EQ(flash::allowed(0x00000000, 0), 0);
    CHECK_EQ(flash::allowed(0xFFFFFFFF, 0), 0);

    // Every address below the app start is refused whatever the value.
    for (uint32_t a = 0x08000000; a < 0x08003800; a += 0x40)
        for (uint16_t v : {uint16_t{0}, uint16_t{0xFFFF}}) CHECK_EQ(flash::allowed(a, v), 0);

    // ---- guarded programmer ------------------------------------------------------------------
    {
        FakeFlash f;
        CHECK_EQ(static_cast<int>(flash::program_guarded(f, 0x08004400, 0)), static_cast<int>(flash::Status::Refused));
        CHECK_EQ(static_cast<int>(flash::program_guarded(f, 0x08004010, 7)), static_cast<int>(flash::Status::Refused));
        CHECK_EQ(static_cast<int>(flash::program_guarded(f, 0x08003800, 0)), static_cast<int>(flash::Status::Refused));
        CHECK_EQ(f.programmed.size(), 0u);  // the controller never saw a refused request
        CHECK_EQ(f.mem[2], 0xFFFE);
    }
    {
        FakeFlash f;
        CHECK_EQ(static_cast<int>(flash::clear_marker(f)), static_cast<int>(flash::Status::Ok));
        CHECK_EQ(f.programmed.size(), 2u);
        CHECK_EQ(f.programmed[0].first, 0x08004010u);
        CHECK_EQ(f.programmed[1].first, 0x08004012u);
        CHECK_EQ(f.programmed[0].second, 0);
        CHECK_EQ(f.programmed[1].second, 0);
        CHECK_EQ(f.mem[0], 0);
        CHECK_EQ(f.mem[1], 0);
        CHECK_EQ(f.mem[2], 0xFFFE);  // the commit marker is untouched
        CHECK_EQ(f.mem[3], 0xFFFF);
        // Clearing again is idempotent.
        CHECK_EQ(static_cast<int>(flash::clear_marker(f)), static_cast<int>(flash::Status::Ok));
    }
    {   // controller error: reported, second half-word not attempted
        FakeFlash f;
        f.result = flash::Status::ProgramError;
        CHECK_EQ(static_cast<int>(flash::clear_marker(f)), static_cast<int>(flash::Status::ProgramError));
        CHECK_EQ(f.programmed.size(), 1u);
    }
    {   // controller says Ok but the readback differs: VerifyFailed
        FakeFlash f;
        f.stuck = true;
        CHECK_EQ(static_cast<int>(flash::clear_marker(f)), static_cast<int>(flash::Status::VerifyFailed));
    }

    // ---- DFU entry sequence ------------------------------------------------------------------
    {
        FakeEnv e;
        CHECK_EQ(dfu::enter_sequence(e, dfu::ResetMode::Sys), 1);
        CHECK_EQ(e.resets, 1);
        CHECK_EQ(static_cast<int>(e.mode), static_cast<int>(dfu::ResetMode::Sys));
        CHECK_EQ(e.clears, 1);
        CHECK_EQ(e.flushes >= 1, 1);
        CHECK_EQ(e.log.find("[DFU] entering bootloader") != std::string::npos, 1);
        // order: announce, flush, clear, verify, reset (reset is last)
        CHECK_EQ(e.order.front() == "log", 1);
        CHECK_EQ(e.order.back() == "reset", 1);
        size_t fl = 0, cl = 0, vf = 0, rs = 0, dt = 0;
        for (size_t i = 0; i < e.order.size(); i++) {
            if (e.order[i] == "flush" && fl == 0) fl = i;
            if (e.order[i] == "clear") cl = i;
            if (e.order[i] == "verify") vf = i;
            if (e.order[i] == "reset") rs = i;
            if (e.order[i] == "detach") dt = i;
        }
        CHECK_EQ(fl < cl && cl < vf && vf < rs, 1);
        // the host must see a USB detach before the reset, after the last log line left
        CHECK_EQ(e.detaches, 1);
        CHECK_EQ(vf < dt && dt < rs, 1);
        CHECK_EQ(e.order[dt - 1] == "flush", 1);
        // RAM windows are logged, then the peripherals are parked, both before the detach
        size_t dm = 0, pk = 0;
        for (size_t i = 0; i < e.order.size(); i++) {
            if (e.order[i] == "dump") dm = i;
            if (e.order[i] == "park") pk = i;
        }
        CHECK_EQ(e.dumps, 1);
        CHECK_EQ(e.parks, 1);
        CHECK_EQ(vf < dm && dm < pk && pk < dt, 1);
    }
    {   // the watchdog mode reaches the reset step and is announced
        FakeEnv e;
        CHECK_EQ(dfu::enter_sequence(e, dfu::ResetMode::Iwdg), 1);
        CHECK_EQ(static_cast<int>(e.mode), static_cast<int>(dfu::ResetMode::Iwdg));
        CHECK_EQ(e.log.find("iwdg") != std::string::npos, 1);
    }
    {   // no dump, no park, no detach when the marker was not cleared
        FakeEnv e;
        e.clear_ok = false;
        dfu::enter_sequence(e, dfu::ResetMode::Sys);
        CHECK_EQ(e.dumps + e.parks, 0);
    }
    {   // the clear itself fails: no reset
        FakeEnv e;
        e.clear_ok = false;
        CHECK_EQ(dfu::enter_sequence(e, dfu::ResetMode::Sys), 0);
        CHECK_EQ(e.resets, 0);
        CHECK_EQ(e.detaches, 0);                          // USB stays up so the failure is visible
        CHECK_EQ(e.log.find("[DFU]") != std::string::npos, 1);
    }
    {   // the clear says fine but the readback still shows a valid signature: no reset
        FakeEnv e;
        e.marker_gone = false;
        CHECK_EQ(dfu::enter_sequence(e, dfu::ResetMode::Sys), 0);
        CHECK_EQ(e.resets, 0);
        CHECK_EQ(e.detaches, 0);
        CHECK_EQ(e.log.find("readback") != std::string::npos, 1);
    }
    {   // interrupts during the wait: only the bank-2 register set, only a bank-2 address, only with the op's bit on
        constexpr std::uint32_t b2 = flash::kCtrlBase + 0x40, b1 = flash::kCtrlBase;
        CHECK_EQ(flash::wait_unmasked(b2, flash::kFsBase, true, flash::kIrqErase), true);
        CHECK_EQ(flash::wait_unmasked(b2, flash::kFsBase, false, flash::kIrqErase), false);   // a program with only the erase bit
        CHECK_EQ(flash::wait_unmasked(b2, flash::kFsBase, false, flash::kIrqProgram), true);
        CHECK_EQ(flash::wait_unmasked(b2, flash::kFsBase, true, 0), false);                   // off at boot
        CHECK_EQ(flash::wait_unmasked(b1, flash::kFsBase, true, 3), false);                   // a bank-2 address through bank 1's registers
        CHECK_EQ(flash::wait_unmasked(b2, flash::kBank2Base - 2, false, 3), false);           // bank 1: the code runs there
        CHECK_EQ(flash::wait_unmasked(b2, flash::kBank2Base, false, 3), true);
        CHECK_EQ(flash::wait_unmasked(b2, flash::kDfuMarkerAddr, false, 3), false);
    }
    {   // program units: words where aligned, four bytes left, both halves to program and the word erased; half-words around them
        FakeStore s;
        const std::array<uint8_t, 11> d{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
        flash::Units n;
        CHECK_EQ(static_cast<int>(flash::program_units(s, FakeStore::kBase + 2, d, n)), static_cast<int>(flash::Status::Ok));
        CHECK_EQ(n.words, 2u);                                     // 0x...04 and 0x...08
        CHECK_EQ(n.halves, 2u);                                    // the unaligned head, then the odd tail padded with 0xFF
        CHECK_EQ(s.halves.size(), 2u);
        CHECK_EQ(s.halves[0].first, FakeStore::kBase + 2);
        CHECK_EQ(s.halves[0].second, 0x0201u);
        CHECK_EQ(s.words[0].first, FakeStore::kBase + 4);
        CHECK_EQ(s.words[0].second, 0x06050403u);
        CHECK_EQ(s.halves[1].first, FakeStore::kBase + 12);
        CHECK_EQ(s.halves[1].second, 0xFF0Bu);
        for (std::size_t i = 0; i < d.size(); i++) CHECK_EQ(s.mem[2 + i], d[i]);
        CHECK_EQ(s.mem[13], 0xFF);
    }
    {   // a word with an 0xFFFF half goes by its other half alone; a word over programmed bits goes by half-words
        FakeStore s;
        s.mem[8] = 0x7F;                                           // a bit already cleared in the second word
        const std::array<uint8_t, 12> d{0xFF, 0xFF, 0x12, 0x34, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
        flash::Units n;
        CHECK_EQ(static_cast<int>(flash::program_units(s, FakeStore::kBase, d, n)), static_cast<int>(flash::Status::Ok));
        CHECK_EQ(n.words, 1u);                                     // only the middle word
        CHECK_EQ(n.halves, 3u);                                    // 0x3412, then the two halves of the last word
        CHECK_EQ(s.halves[0].first, FakeStore::kBase + 2);
        CHECK_EQ(s.words[0].first, FakeStore::kBase + 4);
        CHECK_EQ(s.halves[1].first, FakeStore::kBase + 8);
        CHECK_EQ(s.halves[2].first, FakeStore::kBase + 10);
    }
    {   // a controller error stops at that unit
        struct Failing : FakeStore {
            flash::Status program_word(uint32_t, uint32_t) { return flash::Status::ProgramError; }
        } s;
        const std::array<uint8_t, 8> d{1, 2, 3, 4, 5, 6, 7, 8};
        flash::Units n;
        CHECK_EQ(static_cast<int>(flash::program_units(s, FakeStore::kBase, d, n)), static_cast<int>(flash::Status::ProgramError));
        CHECK_EQ(n.words + n.halves, 0u);
        CHECK_EQ(s.halves.size(), 0u);
    }
    {   // the flash bench works on the debug ring's sectors only: never the littlefs volume, never the kept page
        CHECK_EQ(flash::bench_sector(flash::kFsEnd - flash::kSectorSize), false);   // the last littlefs block
        CHECK_EQ(flash::bench_sector(0x080F7800), true);                             // the debug ring's first sector
        CHECK_EQ(flash::bench_sector(0x080FF000), true);                             // its last
        CHECK_EQ(flash::bench_sector(0x080FF800), false);                            // the kept page
        CHECK_EQ(flash::bench_sector(0x080F7802), false);                            // not a sector start
        CHECK_EQ(flash::bench_sector(flash::kFsBase), false);
        CHECK_EQ(flash::bench_sector(0x08004000), false);
    }
    return test_report("test_flash");
}
