// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// k2::fs: a thin C++ wrapper over littlefs (third_party/littlefs, v2.11.0) with static buffers only.
// One Fs owns one lfs_t and its caches over a BlockDevice (the real flash in src/drivers/fs_flash.cpp, a RAM
// disk in the host tests). The helpers are whole-file operations, so no caller keeps a file open:
//   read_file    whole file into a caller buffer
//   write_file   atomic replace: written to "<path>.tmp", then renamed over the target
//   append_file  one append, committed (synced) before it returns
//   list         directory walk (".tmp" leftovers skipped), callback(info) returns false to stop
// littlefs commits metadata with a checksum and a file is replaced only by its rename, so a power cut
// leaves the old content or the new one, never a mix. Main loop only, never from an ISR.
#pragma once
#include "k2/core/bss_zero.hpp"
#include "k2/core/lfs_cfg.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

extern "C" {
#include "lfs.h"
}

namespace k2::fs {

inline constexpr std::uint32_t kBlockSize = 2048;   // one flash page
inline constexpr std::uint32_t kCache = 256;        // read, program and file cache
// littlefs read_size: a read of at least this many aligned bytes skips the read cache. 2 measured best on the host
// (tests/test_run_writes, journal arm, 2026-12-12): 16 / 32 / 256 cut the read callbacks 2106 -> 1443 / 1068 / 584 but raise the
// bytes copied out of the volume 45 -> 63 / 71 / 150 KB, and on the K2 the copy out of bank 2 costs more than a callback.
inline constexpr std::uint32_t kReadSize = 2;
inline constexpr std::uint32_t kLookahead = 16;     // allocator bitmap: 128 blocks
// Inline file limit: a file of at most kInlineMax bytes lives inside its directory's metadata pair and takes no data block;
// one byte more costs a whole kBlockSize block. littlefs caps it at the cache size and at an eighth of a block; the Fs
// config sets it to this value. Small records stay at or below it (docs/architecture/STORAGE.md "Volume budget"). Inline is not
// free: a metadata pair is two blocks and splits once its live data passes about half a block, so N inline files of S
// bytes cost about 4*N*S bytes of blocks.
inline constexpr std::uint32_t kInlineMax = kCache < kBlockSize / 8 ? kCache : kBlockSize / 8;
inline constexpr std::size_t kPathMax = 48;

enum class Err : std::uint8_t { Ok, NotFound, NoSpace, Corrupt, Io, Invalid, TooBig, Exists, NotReady, Again };   // Again: flight() wants another call

// The free blocks every other store leaves: the largest charger-test journal (/jr), so a run can always start (pinned by
// tests/test_volume_budget.cpp). A save that would cut into it refuses with a "Storage full" error.
inline constexpr std::uint32_t kJournalFloor = 7;
const char* err_name(Err e);

// Block device seam. Return 0 on success, kIoFail or kIoCorrupt (a bad block: littlefs relocates it).
// The firmware has one BlockDevice (fs_flash FlashDevice) and calls it directly on ARM (no vtable); host tests keep virtual dispatch.
inline constexpr int kIoFail = -5, kIoCorrupt = -84;
class BlockDevice {
public:
#ifdef __arm__
    int read(std::uint32_t block, std::uint32_t off, void* buf, std::uint32_t n);
    int prog(std::uint32_t block, std::uint32_t off, const void* buf, std::uint32_t n);
    int erase(std::uint32_t block);
    const std::uint8_t* mapped();
#else
    virtual int read(std::uint32_t block, std::uint32_t off, void* buf, std::uint32_t n) = 0;
    virtual int prog(std::uint32_t block, std::uint32_t off, const void* buf, std::uint32_t n) = 0;
    virtual int erase(std::uint32_t block) = 0;
    // The volume mapped into memory (block b at mapped() + b * kBlockSize, every block below the grown size), or nullptr.
    // With a map littlefs copies and CRCs straight from it and read() goes unused (third_party/littlefs/K2_PATCHES.md).
    virtual const std::uint8_t* mapped() { return nullptr; }
#endif
protected:
    ~BlockDevice() = default;
};

struct Info {
    char name[LFS_NAME_MAX + 1];
    std::size_t size;
    bool dir;
};

class Fs {
public:
    // `block_count`: the size a plain format() gives. `grown_blocks` (0 = none): the one larger size the volume may grow
    // to (grow()). The device must answer every block below the larger.
    Fs(BlockDevice& dev, std::uint32_t block_count, std::uint32_t grown_blocks = 0);
    Fs(const Fs&) = delete;
    Fs& operator=(const Fs&) = delete;

    // Mounts a volume whose superblock says block_count or grown_blocks; any other size is Err::Invalid (not mounted).
    Err mount();
    // Formats at `blocks` (0 = block_count; otherwise block_count or grown_blocks).
    Err format(std::uint32_t blocks = 0);
    // Mounts; when that fails formats and mounts again. `formatted` tells which happened.
    Err mount_or_format(bool& formatted);
    void unmount();
    bool ready() const { return mounted_; }

    // Ok only when the whole file was read (n = its size); a short read is Err::Corrupt (n = bytes got).
    Err read_file(const char* path, std::span<std::uint8_t> out, std::size_t& n);
    // Reads up to out.size() bytes starting at `off`; n = bytes got (0 at or past the end of the file).
    Err read_at(const char* path, std::uint32_t off, std::span<std::uint8_t> out, std::size_t& n);
    Err write_file(const char* path, std::span<const std::uint8_t> data);
    // write_file for content built on the way: `total` bytes, asked from `fill(off, out)` in contiguous ranges of at most
    // kChunk bytes, in order, then committed and renamed over the target like write_file. For a file too big to keep in RAM
    // beside everything else (a journal section of ~1.8 KB): nothing but the chunk lives on the stack.
    static constexpr std::size_t kChunk = 64;
    using Fill = void (*)(void* ctx, std::size_t off, std::span<std::uint8_t> out);
    Err write_chunks(const char* path, std::size_t total, Fill fill, void* ctx);
    // write_file for a file of at most kInlineMax bytes that exists: replaced in place in one metadata commit (no .tmp, no
    // rename: about half the log bytes, and no second entry in the directory meanwhile); a power cut leaves the old content
    // or the new. A new or larger file goes through write_file.
    Err rewrite_file(const char* path, std::span<const std::uint8_t> data);
    // write_file over several calls (main-loop passes), each touching the flash at most once: the first call opens the file (an
    // existing one truncated in place, nothing committed until its close; a new one as "<path>.tmp"), each later one writes until one
    // block erase or one kCache window program happened, then one closes it (its last window and the metadata commit: the old content
    // stands until then) and a new file's rename takes one more. Every call passes the whole content again (the caller rebuilds it;
    // only its hash is kept): Again = call again, Ok = replaced. Another path, size or content drops the flight (Invalid). A power
    // cut leaves the old file or the new one (a new file: none, or an empty .tmp). One file at a time; it has
    // its own cache, so other calls go on between two of its calls. A file over kInlineMax starts in a data block at once: its first
    // erase and its first window come in two calls. A metadata commit that compacts its pair (an erase and the pair's live data) is
    // the one cost no call bounds.
    enum class Flight : std::uint8_t { Idle, Data, Close, Rename };
    Err flight(const char* path, std::span<const std::uint8_t> data);
    Err flight(const char* path, std::size_t total, Fill fill, void* ctx);
    // Drops the file in flight without touching the flash: the old file stands; a new one's .tmp keeps what its open committed
    // (nothing), or, closed and waiting for its rename, the whole new file until the path's next flight or the boot's clean_tmp. Unmount, format, grow, compact, the free-block scrub and clean_tmp drop it first.
    void flight_abort();
    bool in_flight() const { return fl_phase_ != Flight::Idle; }
    Flight flight_phase() const { return fl_phase_; }
    Err append_file(const char* path, std::span<const std::uint8_t> data);
    Err remove(const char* path);
    Err rename(const char* from, const char* to);
    Err mkdir(const char* path);                 // an existing directory is fine
    Err size_of(const char* path, std::size_t& n);
    bool exists(const char* path);

    template <class F>
    Err list(const char* dir, F&& f) {
        return list_raw(dir, [](void* c, const Info& i) { return (*static_cast<F*>(c))(i); }, &f);
    }
    // Removes every ".tmp" leftover of an interrupted write_file in dir.
    Err clean_tmp(const char* dir);

    // The mounted volume's size (block_count or grown_blocks); block_count while not mounted.
    std::uint32_t block_count() const { return mounted_ ? std::uint32_t(lfs_.block_count) : blocks_; }
    bool grown() const { return grown_ > blocks_ && block_count() == grown_; }
    // Grows the mounted volume to grown_blocks (one superblock commit, atomic: a power cut leaves the old size or the
    // new one). The caller proves first that the new blocks hold nothing that is not ours. A failed commit unmounts
    // and remounts, so the in-memory size never runs ahead of the superblock.
    Err grow();
    // Rewrites every metadata pair into its other block (lfs_fs_gc with the smallest compaction threshold).
    Err compact();
    // Non-destructive free-block scrub: makes metadata consistent, traverses all in-use blocks, and cleanly erases any
    // unallocated block that is not all 0xFF (such as a page left partially erased by a power cut).
    Err scrub_free_blocks(std::uint32_t& erased);
    // Blocks in use. The first call after a change walks the whole tree (every metadata block, tens of ms on a full volume);
    // later calls answer from memory until a write, append, remove, rename, mkdir, format or remount through this object.
    std::uint32_t used_blocks();
    // True when one more block still leaves `floor` free (always true for 0).
    bool keeps_floor(std::uint32_t floor = kJournalFloor);
    // True while used_blocks() answers from memory (no walk): a caller that must never walk asks this first.
    bool used_known() const { return mounted_ && used_known_; }

    // Pre-erase (idle work, before the saves that need the blocks): erases at most one block per call: first among the next
    // `ahead` free blocks (in the allocator's own order) the first one not marked, then, with those all blank, the stale half of
    // a metadata pair not marked (the block its next compaction erases); it marks the block. Only an erase this
    // boot marks a block (one that merely reads all 0xFF may be a cut-short erase from before a power loss), so a boot
    // erases its first `ahead` again. littlefs's next erase of a marked block is then skipped (no device erase), and any program to it drops
    // the mark, so a skipped erase always finds the block blank. The marks are RAM: a reboot or remount starts with none.
    // Again: it erased one, call again; Ok: the next `ahead` free blocks are all blank; NotReady: not mounted or a file in
    // flight (no flash touched); Invalid: a volume over kPreEraseMax blocks. Each call walks the tree (lfs_fs_traverse), so
    // the free set is never stale.
    static constexpr std::uint32_t kPreEraseMax = 128;
    Err pre_erase_step(std::uint32_t ahead);
    std::uint32_t pre_erases() const { return pre_erases_; }         // device erases pre_erase_step made (not in erase_count)
    std::uint32_t erases_skipped() const { return skipped_; }       // littlefs erases answered by a mark
    std::uint32_t blank_marked() const;                             // blocks marked blank now
    bool marked(std::uint32_t b) const { return blank(b); }

    // Erases and programmed bytes through this volume since boot (wrapping): a save's cost is the difference.
    std::uint32_t erase_count() const { return erases_; }
    std::uint32_t prog_bytes() const { return prog_bytes_; }
    // Counts the calls that may change what the files read (a file in flight only once it is done): equal = nothing changed.
    std::uint32_t version() const { return version_; }

    lfs_t& raw() { return lfs_; }
#ifdef LFS_K2_COUNT
    // Host tests: littlefs's lfs_bd_read calls, bytes it copied from the map, metadata fetches (since construction).
    // Fetch cache: fetches that skipped CRCs, the bytes not CRC'd, rescans of a block whose commits moved.
    struct LfsCount { std::uint32_t bd_reads, map_bytes, fetches, fc_hits, fc_bytes, fc_rescans; };
    LfsCount lfs_count() const {
        return {lfs_.k2_bd_reads, lfs_.k2_map_bytes, lfs_.k2_fetches, lfs_.k2_fc_hits, lfs_.k2_fc_bytes, lfs_.k2_fc_rescans};
    }
#endif

private:
    using Visit = bool (*)(void*, const Info&);
    Err list_raw(const char* dir, Visit v, void* ctx);
    Err pre_erase(std::uint32_t b);   // one device erase of block b for pre_erase_step: marks it, Again
    bool erase_marked(std::uint32_t b);
    int used_map(std::array<std::uint8_t, kPreEraseMax / 8>& bits);
    Err read(const char* path, std::uint32_t off, std::span<std::uint8_t> out, std::size_t& n, bool whole);
    Err pour(const char* path, int flags, bool via_tmp, std::size_t total, Fill fill, const void* ctx);
    Err open(lfs_file_t& f, const char* path, int flags);
    void changed() { used_known_ = false; ++version_; }   // every mutating call: the cached used_blocks() figure is stale
    bool blank(std::uint32_t b) const { return b < kPreEraseMax && (blank_[b >> 3] & (1u << (b & 7))) != 0; }
    void unmark(std::uint32_t b) { if (b < kPreEraseMax) blank_[b >> 3] = std::uint8_t(blank_[b >> 3] & ~(1u << (b & 7))); }
    void unmark_all() { blank_.fill(0); }
    static int io_read(const lfs_config* c, lfs_block_t b, lfs_off_t o, void* buf, lfs_size_t n);
    static int io_prog(const lfs_config* c, lfs_block_t b, lfs_off_t o, const void* buf, lfs_size_t n);
    static int io_erase(const lfs_config* c, lfs_block_t b);

    // Thumb-1 low-offset layout: u8 flags in 0..3 (<32 B for 16-bit ldrb/strb), u32 scalars in 4..55 (<128 B for 16-bit ldr/str),
    // big littlefs structs and 256 B caches last.
    bool mounted_ K2_BSS_INIT(false);
    bool used_known_ K2_BSS_INIT(false);
    Flight fl_phase_ K2_BSS_INIT(Flight::Idle);
    bool fl_rename_ K2_BSS_ZERO;   // a new file: written as its .tmp, renamed after the close
    BlockDevice& dev_;
    std::uint32_t blocks_;
    std::uint32_t grown_;
    std::uint32_t used_ K2_BSS_INIT(0);
    std::uint32_t erases_ K2_BSS_INIT(0);
    std::uint32_t prog_bytes_ K2_BSS_INIT(0);
    std::uint32_t version_ K2_BSS_INIT(0);
    std::uint32_t pre_erases_ K2_BSS_INIT(0);
    std::uint32_t skipped_ K2_BSS_INIT(0);
    std::uint32_t fl_path_ K2_BSS_INIT(0), fl_sum_ K2_BSS_INIT(0), fl_total_ K2_BSS_INIT(0), fl_off_ K2_BSS_INIT(0);
    std::array<std::uint8_t, kPreEraseMax / 8> blank_ K2_BSS_ZERO;   // pre_erase_step's marks: blank since, nothing programmed
    lfs_t lfs_ K2_BSS_ZERO;
    lfs_config cfg_ K2_BSS_ZERO;
    lfs_file_config fcfg_ K2_BSS_ZERO;
    lfs_file_t fl_file_ K2_BSS_ZERO;
    lfs_file_config fl_cfg_ K2_BSS_ZERO;
    alignas(4) std::uint8_t rcache_[kCache] K2_BSS_ZERO;
    alignas(4) std::uint8_t pcache_[kCache] K2_BSS_ZERO;
    alignas(4) std::uint8_t fcache_[kCache] K2_BSS_ZERO;
    alignas(4) std::uint8_t fl_cache_[kCache] K2_BSS_ZERO;
    alignas(4) std::uint8_t look_[kLookahead] K2_BSS_ZERO;
};

}  // namespace k2::fs
