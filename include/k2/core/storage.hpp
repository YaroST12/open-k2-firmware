// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// On-device storage actions: save the decoded e-marker into the library, save the RAM log, and
// list what is stored. The native e-marker pages (0x080E3000, 0x080E3800) are only read here (the volume covers them).
// Wraps k2::store over the real flash; every call that writes is an explicit
// request (remote `store ...`), nothing here runs on its own.
#pragma once
#include <cstdint>
#include <span>
#include <string_view>

#include "k2/core/build_config.h"
#include "k2/pd/emlib.hpp"
#include "k2/pd/emrec.hpp"
#include "k2/pd/store.hpp"
#include "k2/twin/library.hpp"

namespace k2::storage {

struct Result {
    store::Err err = store::Err::Ok;
    unsigned slot = 0;       // library number written by save_emarker (low 8 bits)
    bool cut = false;        // save_emarker: some of the cable's answers did not fit
};

// Why a save_emarker() found nothing to save.
inline constexpr store::Err kNoEmarker = store::Err::Empty;

store::Info info();
store::Brief brief();   // the flags only, no decoded tables: prefer it to info() when only flags are read (a full Info is ~1.5 KB of stack)
std::size_t saved_log_len();         // the snapshot length (0 when none); cheap, no buffer touched
std::size_t read_log(std::uint32_t off, std::span<std::uint8_t> out);   // snapshot bytes from off (remote store read-log)
Result save_emarker();            // the cable held by fusb302 into the library (lib_save_current); Err::Empty when none
Result save_log();                // RAM log ring -> flash snapshot
// The e-marker library (k2/pd/emlib.hpp): saved cables, one entry each, numbered 1..9999.
// idempotent: the same cable (and quirks) answers existed = true; quirks are the clone's extra e-marker replies
emlib::Result lib_save(const emrec::Record& rec, const emk_quirk::Quirks& quirks = {});
emlib::Result lib_save_current();                   // the cable identity held by fusb302; Err::Invalid when none
std::uint16_t lib_find_current();                   // saved library seq matching fusb302::emarker(), or 0
// The volume is down to fs::kJournalFloor: a save that answered Full was refused for storage, not for the library's cap.
bool volume_full();
unsigned lib_list(std::span<std::uint16_t> out);    // numbers in ascending order
bool lib_get(std::uint16_t seq, emlib::Entry& out);
bool lib_get(std::uint16_t seq, emlib::Entry& out, emk_quirk::Quirks& quirks);   // + the quirk table (empty when none)
// The stored record's bytes from `off` (emlib::Library::record); total 0 when there is no such cable.
std::size_t lib_record(std::uint16_t seq, std::size_t off, std::span<std::uint8_t> out, std::size_t& total);
emlib::Err lib_remove(std::uint16_t seq);
emlib::Err lib_rename(std::uint16_t seq, std::string_view name);   // appends a new version of the entry
// The device twin library (k2/twin/library.hpp): up to twin::kCapacity devices, numbered 1..kCapacity.
unsigned twin_list(std::span<std::uint8_t> out);    // numbers in ascending order
bool twin_get(std::uint8_t seq, twin::Twin& out);
std::uint8_t twin_find(std::uint16_t vid, std::uint16_t pid);   // saved twin seq for VID:PID, or 0
twin::Result twin_save(const twin::Twin& in);
#if K2_TWIN_IMPORT
twin::Result twin_import(const twin::Twin& in, std::uint8_t slot);   // a made-up twin (Cmd::Twin IMPORT): slot 0 = a new number
#endif
twin::Err twin_remove(std::uint8_t seq);
twin::Err twin_rename(std::uint8_t seq, std::string_view name);

std::uint8_t bank();              // flash register set used by the last store write (2, 1, 0 = none yet)

// Bumped after every successful write or erase.
std::uint32_t generation();

}  // namespace k2::storage
