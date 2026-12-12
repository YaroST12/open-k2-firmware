// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Packed record store: the records of one store (saved cables, twins, report cards) packed into a few files of at most
// kFileMax bytes in its own directory, instead of one file per record (a 98 B file costs ~4x its size in metadata pairs, a
// file over fs::kInlineMax a whole 2 KB block). Pure logic over k2::fs::Fs, host-tested with a power cut at every program
// and erase (tests/test_packstore.cpp).
//
// Files "<dir>/NN.pk" (NN = 00..kMaxFiles-1), records back to back, each:
//   +0 u16 key   +2 u16 len   +4 u8 gen   +5 u8 src   +6 data (len bytes)   then u16 CRC-16/CCITT of bytes 0..5+len
// key: the store's record id (one record per key). gen: counts up per save of the key. src: kNoSrc, or the file the record
// was moved out of (a save that outgrew its file, a scrub merge). Every change rewrites one whole file atomically
// (fs::Fs::write_file: tmp + rename), so a power cut leaves the old file or the new one. A move writes the destination
// first, then the source without the record: a cut between leaves two copies, which settle() (boot, scrub) resolves by
// gen (the src copy goes when its gen is not newer). A record whose CRC does not match is skipped (check() counts it).
// A damaged file (a block erased under it, e.g. a native-area restore over the volume) reads on past a run of 0xFF; the records
// after it are recovered ones: any copy of the key read without a skip wins, then the later one in its file, then the lowest file.
// A rewrite keeps a file's good records only and marks the recovered ones (src kRecovered); scrub() drops the losing copies and
// clears the marks.
//
// Saves refuse (Err::Floor) when the volume would keep fewer than floor free blocks after them: the room the charger-test
// journal needs (k2::fs::kJournalFloor on the device). The caller passes the work buffer (>= kWork bytes, from its own
// scratch lease: a store already holds one, and a nested lease traps). Main loop only.
//
// Stepped mode (stepped(true), the PD Spec save and the charger test's merge): a file write goes over several calls through
// fs::Fs::flight(), one flash step a call. put() and remove() then answer Again until it is done; the caller makes the same call
// again with the same data each main-loop pass (its work buffer is a fresh scratch lease each time, so nothing of the file is kept
// in RAM: the write's plan is, and its image is made again from the files on flash and the data). Nothing else may write the
// store's files while a write is planned (busy()): the caller's lock. A plan whose flight was dropped (fs::Fs::flight_abort()) is
// planned again from the files. A move (a record that outgrew its file) settles the old copy in the same put before it answers Ok.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/core/fs.hpp"

namespace k2::packstore {

// One littlefs block holds a whole file of up to kBlockSize bytes (the first CTZ block carries no skip pointer; one byte
// more takes a second block, tests/test_packstore.cpp). Capped lower so a save stays under ~250 ms on the device (0.2 ms
// per programmed half-word + 35 ms per erase; cost model sweep: worst save 241 ms at 1280, 313 at 1536, 347 at 2048,
// for 2-3 more blocks per store than 2048 would take).
inline constexpr std::size_t kFileMax = 1280;
inline constexpr std::size_t kHeader = 6, kCrc = 2, kOverhead = kHeader + kCrc;
inline constexpr std::size_t kMaxData = kFileMax - kOverhead;
inline constexpr std::size_t kWork = kFileMax;
inline constexpr unsigned kMaxFiles = 32;   // one bit each in a u32 mask; 48 KB per store at most
inline constexpr std::uint8_t kNoSrc = 0xFF;
inline constexpr std::uint8_t kRecovered = 0xFE;   // src of a record a rewrite kept from a damaged file
inline constexpr std::uint32_t kJournalFloor = fs::kJournalFloor;

enum class Err : std::uint8_t { Ok, NotFound, Full, Floor, TooBig, Flash, Again };   // Again: stepped mode, call again
const char* err_name(Err e);

// What one save did on the volume (the [FS] write log line, the slowest-save readout).
struct Cost {
    std::uint32_t ms = 0, erases = 0, bytes = 0;
};
struct Slowest {
    Cost cost;
    const char* tag = nullptr;
};
// The slowest save since boot over every store (ms; nullptr tag when none).
const Slowest& slowest();
// The ms clock the saves are timed with and the hook told about every save (the device: systick and the [FS] write log
// line; host tests leave both null or set their own).
using Clock = std::uint32_t (*)();
using Saved = void (*)(const char* tag, const Cost& c);
// Told at each timed call's edges (the device's cycle split of a save): Begin, then Step (a stepped call answered Again) or
// Done (the write is over, before Saved, which only an Ok write with bytes gets).
enum class Edge : std::uint8_t { Begin, Step, Done };
using Call = void (*)(Edge e);
void set_hooks(Clock c, Saved s, Call call = nullptr);

struct Stats {
    unsigned records = 0, files = 0, bad = 0;   // bad: bad CRCs, skipped runs, breaks, records marked kRecovered
    std::uint32_t bytes = 0, blocks = 0;        // bytes of all files, data blocks they take (inline files: none)
};
struct Scrub {
    unsigned merged = 0, dups = 0, tmps = 0;    // files merged away, duplicate copies dropped, .tmp leftovers removed
    unsigned repaired = 0;                       // damaged files rewritten with their good records
    Err err = Err::Ok;
};

class Store {
public:
    // dir: "/emk" style, no trailing slash. tag: the log name. floor: free blocks a save must leave. The boot runs settle()
    // once per store before any save (a Store is cheap and made per call); a save that fails between the two writes of a
    // move settles again before the next write through the same object.
    [[gnu::noinline]] Store(fs::Fs& f, const char* dir, const char* tag, std::uint32_t floor = 0) : fs_(f), dir_(dir), tag_(tag), floor_(floor) {}

    // Visits every valid record (file order); f(key, data) returns false to stop. Returns the records visited.
    template <class F>
    unsigned each(std::span<std::uint8_t> work, F&& f) const {
        return each_raw(work, [](void* c, std::uint16_t k, std::span<const std::uint8_t> d) { return (*static_cast<F*>(c))(k, d); }, &f);
    }
    // Copies record `key` into out (n = its length); NotFound, or TooBig when out is short (n = the length then).
    Err get(std::uint16_t key, std::span<std::uint8_t> out, std::size_t& n, std::span<std::uint8_t> work) const;
    // Saves (adds or replaces) record `key`. With every file name taken and no file with room it first merges two files
    // (scrub's step, ~2 file writes more). Full: no two files fit one. TooBig: over kMaxData.
    // In stepped mode (see the header) both answer Again until the write is done.
    Err put(std::uint16_t key, std::span<const std::uint8_t> data, std::span<std::uint8_t> work);
    Err remove(std::uint16_t key, std::span<std::uint8_t> work);
    // Bulk import (a migration): `image` is records framed by frame() (at most kFileMax bytes) whose keys the store does not
    // hold yet; written as one new file. No floor.
    Err add_file(std::span<const std::uint8_t> image);
    // Removes every file of the store.
    Err clear();
    // Read-only: counts records, files and bad records.
    Stats stats(std::span<std::uint8_t> work) const;
    // Boot: drops the stale copy of a move cut short, and the .tmp leftovers. Cheap when there is nothing to do.
    Scrub settle(std::span<std::uint8_t> work);
    // settle(), the damaged files repaired, then repacking: merges files while two fit in one.
    Scrub scrub(std::span<std::uint8_t> work);

    void floor(std::uint32_t blocks) { floor_ = blocks; }
    // Stepped mode (see the header). busy(): a write is planned or under way. (Two copies of a moved record left by a dropped or
    // failed write are not: reads take the newer, the next put or remove settles them.)
    void stepped(bool on) { stepped_ = on; }
    bool busy() const { return plan_.op != 0 || owed_put_; }
    // Drops the planned write (and its file in flight): the files stay as they were.
    void abandon();
    const char* tag() const { return tag_; }
    const char* dir() const { return dir_; }
    // Volume blocks the store's files take (one per file over fs::kInlineMax, inline files count 0).
    std::uint32_t blocks() const;
    // What the last successful save cost.
    const Cost& last() const { return last_; }

private:
    using Visit = bool (*)(void*, std::uint16_t, std::span<const std::uint8_t>);
    unsigned each_raw(std::span<std::uint8_t> work, Visit v, void* ctx) const;

    // The store's files: which names exist and their sizes (one directory walk).
    struct Dir { std::uint32_t mask = 0; std::array<std::uint16_t, kMaxFiles> size{}; };
    // Where a key lives: file, its record's offset and framed size and gen, the file's size (-1: nowhere).
    struct Hit { int file = -1; std::size_t off = 0, len = 0; std::uint8_t gen = 0; std::size_t n = 0; };
    void path(unsigned i, char (&p)[fs::kPathMax]) const;
    Dir scan() const;
    // Reads file i into work; n = its size (false, n = 0 when it cannot).
    bool load(unsigned i, std::span<std::uint8_t> work, std::size_t& n) const;
    // Leaves file h.file in work when found.
    Hit find(std::uint16_t key, const Dir& d, std::span<std::uint8_t> work) const;
    Err get_in(unsigned i, std::uint16_t key, std::span<std::uint8_t> out, std::size_t& n, std::span<std::uint8_t> work,
               bool& recovered) const;
    // Writes bytes as file i (empty: removes it).
    Err commit(unsigned i, std::span<const std::uint8_t> bytes);
    Err unlink(unsigned i);   // file i removed (gone already: Ok)
    bool floor_ok();
    // A recovered copy of key at off in file `file` loses to another copy (reads the files into work).
    bool shadowed(std::uint16_t key, unsigned file, std::size_t off, std::span<std::uint8_t> work) const;
    // Rewrites damaged file i with its good records, the losing recovered copies left out (NotFound: clean).
    Err repair(unsigned i, std::span<std::uint8_t> work);
    // Merges the two smallest files that fit one (NotFound: no such pair).
    Err merge_one(std::span<std::uint8_t> work);

    // The write under way (whole: within one call; stepped: over several) and how its image is made from the files and the data.
    enum Op : std::uint8_t { kNone, kPut, kDrop, kMerge };
    struct Plan {
        Op op = kNone;
        std::uint8_t file = 0, other = 0;   // the file written; kMerge: the file merged into it (removed after)
        std::uint8_t gen = 0, src = 0;      // kPut: the new record's frame
        bool base = false;                  // kPut: the file exists (its records stay, the cut one out)
        bool move = false;                  // kPut: the old copy is in file `src`: a settle follows
        bool settle = false;                // kDrop: a settle's (else remove()'s)
        bool any = false;                   // kDrop of remove(): an earlier copy is gone already
        std::uint16_t key = 0, off = 0, len = 0;   // the record cut from `file` (len 0: none)
    };
    static constexpr std::size_t kNoImage = ~std::size_t{0};
    std::size_t image(std::span<const std::uint8_t> data, std::span<std::uint8_t> work) const;   // kNoImage: a file did not read
    Err fly(std::span<const std::uint8_t> data, std::span<std::uint8_t> work);
    Err step(std::span<const std::uint8_t> img);
    bool settle_plan(std::span<std::uint8_t> work);
    Err settle_run(std::span<std::uint8_t> work, unsigned& dups);
    bool merge_plan(const Dir& d);
    Err merged();
    Err plan_put(std::uint16_t key, std::size_t rec, std::span<std::uint8_t> work);
    Err put_once(std::uint16_t key, std::span<const std::uint8_t> data, std::span<std::uint8_t> work);
    Err remove_once(std::uint16_t key, std::span<std::uint8_t> work);
    void call_begin();
    void call_end(Err e);

    fs::Fs& fs_;
    const char* dir_;
    const char* tag_;
    std::uint32_t floor_;
    bool settled_ = true;
    bool stepped_ = false;
    bool owed_put_ = false;          // a put's move settles the old copy before the put answers Ok
    std::uint16_t owed_key_ = 0;
    Plan plan_{};
    Cost acc_{};                     // the write so far (ms: its slowest call)
    Cost last_{};
    std::uint32_t t0_ = 0, e0_ = 0, b0_ = 0;
    // The files the last gets found their keys in, valid while the volume stands still (fs::Fs::version()).
    struct Memo { std::uint16_t key = 0; std::uint8_t file = kNoSrc; };
    mutable std::array<Memo, 4> memo_{};
    mutable std::uint32_t memo_ver_ = 0;
    mutable std::uint8_t memo_next_ = 0;
};

// One record framed into out (>= kOverhead + data.size()); returns its size.
std::size_t frame(std::span<std::uint8_t> out, std::uint16_t key, std::uint8_t gen, std::uint8_t src, std::span<const std::uint8_t> data);

}  // namespace k2::packstore
