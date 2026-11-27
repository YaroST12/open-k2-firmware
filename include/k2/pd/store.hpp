// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Native e-marker pages: read-only access to the single copied-e-marker slot and the 10-slot
// library of the original device storage. Nothing here writes; saved cables live in k2/pd/emlib.hpp on the littlefs
// volume. The volume (0x080CB000..) covers these pages, so after its first format they hold volume blocks, not native records; tools/k2_flasher.py restore-native puts the originals back from a backup.
// Templated over a view() seam so tests/test_store.cpp runs it over a fake flash; src/store.cpp binds the
// real one.
//
//   0x080E3000  1 sector   native single copied-e-marker slot: read here, inside the volume
//   0x080E3800  1 sector   native e-marker library: read here (listed on the drive as NATIVE/), inside the volume
#pragma once
#include <array>
#include <cstdint>
#include <concepts>
#include <cstring>
#include <span>
#include <string_view>

#include "k2/pd/emrec.hpp"
#include "k2/drivers/flash.hpp"
#include "k2/core/strpack.hpp"

namespace k2::store {

inline constexpr std::uint32_t kSingleAddr = 0x080E3000;
inline constexpr std::uint32_t kLibraryAddr = 0x080E3800;


static_assert(emrec::kLibraryMaxSize <= flash::kSectorSize, "the library fits its sector");

enum class Err : std::uint8_t {
    Ok,
    Full,              // library has 10 records
    BadSlot,           // slot id out of range
    Empty,             // nothing at that slot
    Invalid,           // record fails the record validator
    TooBig,            // text longer than the space
    Foreign,           // library page holds data this firmware did not write
    FlashRefused,
    FlashBusy,
    FlashKey,
    FlashProgram,
    FlashWriteProtect,
    FlashVerify,
};

constexpr Err err_from(flash::Status s) {
    switch (s) {
    case flash::Status::Ok: return Err::Ok;
    case flash::Status::Refused: return Err::FlashRefused;
    case flash::Status::Busy: return Err::FlashBusy;
    case flash::Status::KeyFail: return Err::FlashKey;
    case flash::Status::ProgramError: return Err::FlashProgram;
    case flash::Status::WriteProtect: return Err::FlashWriteProtect;
    case flash::Status::VerifyFailed: return Err::FlashVerify;
    }
    return Err::FlashRefused;
}

constexpr const char* err_name(Err e) {
    switch (e) {
    case Err::Ok: return "ok";
    case Err::Full: return K2_P("library full");
    case Err::BadSlot: return K2_P("bad slot");
    case Err::Empty: return K2_P("slot empty");
    case Err::Invalid: return K2_P("invalid record");
    case Err::TooBig: return K2_P("too big");
    case Err::Foreign: return K2_P("library page not written by this firmware");
    case Err::FlashRefused: return K2_P("flash refused");
    case Err::FlashBusy: return K2_P("flash busy");
    case Err::FlashKey: return K2_P("flash unlock failed");
    case Err::FlashProgram: return K2_P("flash program error");
    case Err::FlashWriteProtect: return K2_P("flash write protected");
    case Err::FlashVerify: return K2_P("flash verify failed");
    }
    return "?";
}

struct Info {
    emrec::Library lib;
    bool has_single = false;
    emrec::Record single{};
    bool library_foreign = false;
    bool has_native = false;                   // the foreign page parses as a native library
    emrec::NativeLibrary native{};
    std::span<const std::uint8_t> library_page{};   // the raw 2 KB page when it is not blank
    std::uint32_t log_len = 0;                      // size of the saved log (/log.txt), filled by storage.cpp
};

// The flags and sizes of Info without its ~1.5 KB of decoded tables (the remote and the drive only need these).
struct Brief {
    bool has_single = false;
    bool library_foreign = false;
    std::uint8_t native_count = 0;                  // records of the foreign page when it parses as a native library
    std::span<const std::uint8_t> library_page{};   // the raw 2 KB page when it is not blank
    std::uint32_t log_len = 0;                      // filled by storage.cpp
};

template <class Hw>
    requires requires(const Hw& hw, std::uint32_t a) { { hw.view(a) } -> std::same_as<const std::uint8_t*>; }
class Store {
public:
    explicit Store(Hw& hw) : hw_(hw) {}

    Brief brief() const { return {}; }
    Info load() const { return {}; }

private:
    Hw& hw_;
};

// ---- Real flash (src/store.cpp) -------------------------------------------------------------
// Memory-mapped flash as a store seam (read only).
struct RealHw {
    const std::uint8_t* view(std::uint32_t addr) const { return flash::store_view(addr); }
};

}  // namespace k2::store
