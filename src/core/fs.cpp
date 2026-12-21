// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// k2::fs over littlefs: see include/k2/core/fs.hpp. Pure code over a BlockDevice, host-tested (tests/test_fs.cpp).
#include "k2/core/fs.hpp"
#include "k2/core/hot.h"
#include "k2/core/strpack.hpp"

#include <array>
#include <bit>
#include <cstring>
#include <utility>

namespace {
// CRC-32, reflected polynomial 0x04C11DB7, 16-entry nibble table (64 B in ZW hot block vs 1024 B byte table;
// LFS_K2_FETCH_CACHE=12 eliminates repeat walk CRCs so flash/ZW savings outweigh the extra shift per byte).
constexpr std::array<std::uint32_t, 16> crc_table() {
    std::array<std::uint32_t, 16> t{};
    for (std::uint32_t i = 0; i < 16; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 4; ++k) c = (c & 1u) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
        t[i] = c;
    }
    return t;
}
K2_HOT_DATA constexpr std::array<std::uint32_t, 16> kCrcNib = crc_table();
}  // namespace

extern "C" {
std::uint32_t k2_lfs_crc_cyc = 0, k2_lfs_crc_bytes = 0;   // k2_lfs_crc below (cycles on the K2 only)
std::uint32_t k2_lfs_walk_cyc = 0, k2_lfs_walks = 0;       // Fs::used_blocks' walks (cycles on the K2 only)
std::uint32_t k2_lfs_read_bytes = 0;                       // bytes littlefs read: map copies (lfs.c) and read callbacks

// littlefs's CRC (k2/core/lfs_cfg.h LFS_CRC): no final XOR, littlefs seeds it.
[[gnu::noinline]] std::uint32_t k2_lfs_crc(std::uint32_t crc, const void* buffer, std::size_t size) {
    k2_lfs_crc_bytes += std::uint32_t(size);
#if defined(__arm__)
    const std::uint32_t c0 = *reinterpret_cast<volatile const std::uint32_t*>(0xE0001004u);   // DWT CYCCNT
#endif
    const auto* p = static_cast<const std::uint8_t*>(buffer);   // no p + size: littlefs passes (NULL, 0)
    for (; size; --size, ++p) {
        crc ^= *p;
        crc = (crc >> 4) ^ kCrcNib[crc & 0xFu];
        crc = (crc >> 4) ^ kCrcNib[crc & 0xFu];
    }
#if defined(__arm__)
    k2_lfs_crc_cyc += *reinterpret_cast<volatile const std::uint32_t*>(0xE0001004u) - c0;
#endif
    return crc;
}
}

namespace k2::fs {

namespace {

Err map(int e) {
    if (e >= 0) return Err::Ok;
    switch (e) {
        case LFS_ERR_NOENT: return Err::NotFound;
        case LFS_ERR_NOSPC: return Err::NoSpace;
        case LFS_ERR_CORRUPT: return Err::Corrupt;
        case LFS_ERR_EXIST: return Err::Exists;
        case LFS_ERR_INVAL:
        case LFS_ERR_NAMETOOLONG:
        case LFS_ERR_NOTDIR:
        case LFS_ERR_ISDIR: return Err::Invalid;
        case LFS_ERR_FBIG: return Err::TooBig;
        default: return Err::Io;
    }
}

int cb_sync(const lfs_config*) { return 0; }

// "<path>.tmp" into out; false when it does not fit.
bool tmp_name(const char* path, char (&out)[kPathMax]) {
    const std::size_t n = std::strlen(path);
    if (n + 5 > kPathMax) return false;
    std::memcpy(out, path, n);
    std::memcpy(out + n, ".tmp", 5);
    return true;
}

// FNV-1a: tells the content of one call from another's (not a check against damage). Zero-wait and out of line: inlined into
// Fs::flight (wait-state flash) it took 7 % of a stepped save's samples.
constexpr std::uint32_t kFnv = 2166136261u;
[[gnu::noinline]] std::uint32_t fnv(std::uint32_t h, const void* p, std::size_t n) {
    const auto* b = static_cast<const std::uint8_t*>(p);
    for (std::size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 16777619u;
    return h;
}

bool is_tmp(const char* name) {
    const std::size_t n = std::strlen(name);
    return n >= 4 && std::memcmp(name + n - 4, ".tmp", 4) == 0;
}

}  // namespace

const char* err_name(Err e) {
    switch (e) {
        case Err::Ok: return "ok";
        case Err::NotFound: return K2_P("not found");
        case Err::NoSpace: return K2_P("no space");
        case Err::Corrupt: return K2_P("corrupt");
        case Err::Io: return "io";
        case Err::Invalid: return K2_P("invalid");
        case Err::TooBig: return K2_P("too big");
        case Err::Exists: return K2_P("exists");
        case Err::NotReady: return K2_P("not ready");
        case Err::Again: return K2_P("again");
    }
    return "?";
}

// The block device behind littlefs, counting the cost of every save.
int Fs::io_read(const lfs_config* c, lfs_block_t b, lfs_off_t o, void* buf, lfs_size_t n) {
    return static_cast<Fs*>(c->context)->dev_.read(b, o, buf, n);
}
int Fs::io_prog(const lfs_config* c, lfs_block_t b, lfs_off_t o, const void* buf, lfs_size_t n) {
    Fs& f = *static_cast<Fs*>(c->context);
    f.prog_bytes_ += n;
    f.unmark(b);
    return f.dev_.prog(b, o, buf, n);
}
int Fs::io_erase(const lfs_config* c, lfs_block_t b) {
    Fs& f = *static_cast<Fs*>(c->context);
    if (f.blank(b)) {   // pre-erased, nothing programmed since: already what an erase leaves
        f.unmark(b);
        ++f.skipped_;
        return 0;
    }
    ++f.erases_;
    return f.dev_.erase(b);
}

Fs::Fs(BlockDevice& dev, std::uint32_t block_count, std::uint32_t grown_blocks)
    : dev_(dev), blocks_(block_count), grown_(grown_blocks > block_count ? grown_blocks : 0) {
    cfg_.context = this;
    cfg_.read = io_read;
    cfg_.prog = io_prog;
    cfg_.erase = io_erase;
    cfg_.sync = cb_sync;
    cfg_.read_size = kReadSize;
    cfg_.prog_size = 2;            // half-word programming
    cfg_.block_size = kBlockSize;
    cfg_.block_count = blocks_;
    cfg_.block_cycles = 500;       // wear levelling: relocate a metadata pair after 500 erases
    cfg_.cache_size = kCache;
    cfg_.lookahead_size = kLookahead;
    cfg_.inline_max = kInlineMax;
    cfg_.read_buffer = rcache_;
    cfg_.prog_buffer = pcache_;
    cfg_.lookahead_buffer = look_;
    fcfg_.buffer = fcache_;
}

Err Fs::mount() {
    if (mounted_) return Err::Ok;
    changed();
    unmark_all();
    // littlefs takes the size from the superblock only when the config says 0, and then trusts any count it finds; an
    // explicit count refuses a mismatch (LFS_ERR_INVAL) after reading just the superblock pair. So: the base size, then
    // then the grown one.
    cfg_.block_count = blocks_;
    cfg_.mapped = dev_.mapped();
    int r = lfs_mount(&lfs_, &cfg_);
    if (r == LFS_ERR_INVAL && grown_ != 0) {
        cfg_.block_count = grown_;
        r = lfs_mount(&lfs_, &cfg_);
    }
    const Err e = map(r);
    mounted_ = e == Err::Ok;
    // A power cut inside a rename across directories leaves a pending move in littlefs's global state, which it resolves
    // only at the next write; until then a lookup in the source directory can hide the wrong entry. Settle it now (no write
    // when nothing is pending).
    if (mounted_) lfs_fs_mkconsistent(&lfs_);
    return e;
}

Err Fs::format(std::uint32_t blocks) {
    unmount();
    changed();
    if (blocks == 0) blocks = blocks_;
    if (blocks != blocks_ && blocks != grown_) return Err::Invalid;
    cfg_.block_count = blocks;
    cfg_.mapped = dev_.mapped();
    return map(lfs_format(&lfs_, &cfg_));
}

Err Fs::grow() {
    if (!mounted_) return Err::NotReady;
    if (grown_ == 0) return Err::Invalid;
    if (lfs_.block_count == grown_) return Err::Ok;
    flight_abort();
    changed();
    unmark_all();
    const Err e = map(lfs_fs_grow(&lfs_, grown_));
    if (e != Err::Ok) {   // lfs_fs_grow sets the new size before its commit: let the superblock decide it again
        unmount();
        mount();
    }
    return e;
}

Err Fs::compact() {
    if (!mounted_) return Err::NotReady;
    flight_abort();
    changed();
    // lfs_fs_gc compacts every metadata pair whose commit offset is past compact_thresh: 1 takes them all (every fetched
    // pair has at least its revision word). The value is below the documented minimum (half a block); that check is an
    // assert, compiled out here (LFS_NO_ASSERT), and lfs_fs_gc itself only needs it below block_size - prog_size.
    cfg_.compact_thresh = 1;
    const int r = lfs_fs_gc(&lfs_);
    cfg_.compact_thresh = 0;
    return map(r);
}

Err Fs::scrub_free_blocks(std::uint32_t& erased) {
    erased = 0;
    if (!mounted_) return Err::NotReady;
    const std::uint32_t n = block_count();
    if (n > kPreEraseMax) return Err::Invalid;
    flight_abort();
    const int cons = lfs_fs_mkconsistent(&lfs_);
    if (cons < 0) return map(cons);
    changed();
    std::array<std::uint8_t, kPreEraseMax / 8> used;
    if (const int tr = used_map(used); tr < 0) return map(tr);
    std::array<std::uint8_t, 64> buf{};
    for (std::uint32_t b = 0; b < n; ++b) {
        if (used[b >> 3] & (1u << (b & 7))) continue;
        bool dirty = false;
        for (std::uint32_t off = 0; off < kBlockSize && !dirty; off += buf.size()) {
            const std::uint32_t chunk = std::min<std::uint32_t>(buf.size(), kBlockSize - off);
            if (dev_.read(b, off, buf.data(), chunk) != 0) return Err::Io;
            for (std::uint32_t i = 0; i < chunk; ++i) {
                if (buf[i] != 0xFF) { dirty = true; break; }
            }
        }
        if (dirty) {
            if (!erase_marked(b)) return Err::Io;
            ++erased;
        }
    }
    return Err::Ok;
}

Err Fs::mount_or_format(bool& formatted) {
    formatted = false;
    if (mount() == Err::Ok) return Err::Ok;
    formatted = true;
    if (Err e = format(); e != Err::Ok) return e;
    return mount();
}

void Fs::unmount() {
    flight_abort();
    if (mounted_) lfs_unmount(&lfs_);
    mounted_ = false;
    changed();
    unmark_all();
}

std::uint32_t Fs::blank_marked() const {
    std::uint32_t n = 0;
    for (std::uint8_t v : blank_) n += static_cast<std::uint32_t>(std::popcount(v));
    return n;
}

Err Fs::pre_erase_step(std::uint32_t ahead) {
    if (!mounted_ || in_flight()) return Err::NotReady;
    const std::uint32_t n = block_count();
    if (n > kPreEraseMax) return Err::Invalid;
    std::array<std::uint8_t, kPreEraseMax / 8> used;
    if (const int tr = used_map(used); tr < 0) return map(tr);
    // littlefs v2.11.0 allocates upward from lookahead.start + lookahead.next (lfs_alloc), wrapping at the volume's end.
    const std::uint32_t start = (lfs_.lookahead.start + lfs_.lookahead.next) % n;
    std::uint32_t seen = 0;
    for (std::uint32_t k = 0; k < n && seen < ahead; ++k) {
        const std::uint32_t b = (start + k) % n;
        if (used[b >> 3] & (1u << (b & 7))) continue;
        ++seen;
        if (blank(b)) continue;
        return pre_erase(b);
    }
    // The pool is ready: the stale half of every metadata pair, the block its next compaction erases inside a save. Nothing reads
    // it (a fetch takes the pair's newer half; an erased one is what a new pair's second block is anyway), and its erase is only
    // moved from that compaction to now: the compaction finds it marked and skips it.
    std::array<std::uint8_t, kPreEraseMax / 8> spare{};
    const int sp = lfs_k2_spares(&lfs_, [](void* c, lfs_block_t b) -> int {
        auto* u = static_cast<std::uint8_t*>(c);
        if (b < kPreEraseMax) u[b >> 3] = static_cast<std::uint8_t>(u[b >> 3] | 1u << (b & 7));
        return 0;
    }, spare.data());
    if (sp < 0) return map(sp);
    for (std::uint32_t b = 0; b < n; ++b)
        if ((spare[b >> 3] & (1u << (b & 7))) && !blank(b)) return pre_erase(b);
    return Err::Ok;
}

Err Fs::pre_erase(std::uint32_t b) {
    if (!erase_marked(b)) return Err::Io;
    ++pre_erases_;
    return Err::Again;
}

// An erase of a block nothing reads (free, or a pair's stale half) outside littlefs: the fetch cache and the read cache forget it,
// and the block is marked blank until a program touches it.
bool Fs::erase_marked(std::uint32_t b) {
#ifdef LFS_K2_FETCH_CACHE
    lfs_k2_fc_erased(&lfs_, b);
#endif
    if (dev_.erase(b) != 0) return false;
    if (b < kPreEraseMax) blank_[b >> 3] = static_cast<std::uint8_t>(blank_[b >> 3] | 1u << (b & 7));
    if (lfs_.rcache.block == b) lfs_.rcache.block = static_cast<lfs_block_t>(-1);   // its cached bytes are gone (LFS_BLOCK_NULL)
    return true;
}

// The blocks of the tree (metadata pairs, file data), one bit each, those past kPreEraseMax left out.
int Fs::used_map(std::array<std::uint8_t, kPreEraseMax / 8>& bits) {
    bits.fill(0);
    return lfs_fs_traverse(&lfs_, [](void* c, lfs_block_t b) -> int {
        auto* u = static_cast<std::uint8_t*>(c);
        if (b < kPreEraseMax) u[b >> 3] = static_cast<std::uint8_t>(u[b >> 3] | 1u << (b & 7));
        return 0;
    }, bits.data());
}

Err Fs::open(lfs_file_t& f, const char* path, int flags) {
    if (!mounted_) return Err::NotReady;
    if (flags & LFS_O_WRONLY) changed();          // every write path opens for writing first
    K2_EXPECT_PLAIN(path);    return map(lfs_file_opencfg(&lfs_, &f, path, flags, &fcfg_));
}

// read_file (whole: the file must fit out, a short read is Corrupt) and read_at in one: open, size, seek, read, close.
Err Fs::read(const char* path, std::uint32_t off, std::span<std::uint8_t> out, std::size_t& n, bool whole) {
    n = 0;
    lfs_file_t f{};
    if (Err e = open(f, path, LFS_O_RDONLY); e != Err::Ok) return e;
    Err r = Err::Ok;
    const lfs_soff_t sz = lfs_file_size(&lfs_, &f);
    if (sz < 0) r = map(sz);
    else if (whole && std::size_t(sz) > out.size()) { n = std::size_t(sz); r = Err::TooBig; }
    else if (off < std::uint32_t(sz) && !out.empty()) {
        const lfs_soff_t at = off ? lfs_file_seek(&lfs_, &f, lfs_soff_t(off), LFS_SEEK_SET) : 0;
        if (at < 0) r = map(at);
        else {
            const lfs_ssize_t got = lfs_file_read(&lfs_, &f, out.data(), lfs_size_t(whole ? std::size_t(sz) : out.size()));
            if (got < 0) r = map(got);
            else {
                n = std::size_t(got);
                if (whole && got != sz) r = Err::Corrupt;   // short read: the file is not what its size says
            }
        }
    }
    lfs_file_close(&lfs_, &f);
    return r;
}

Err Fs::read_file(const char* path, std::span<std::uint8_t> out, std::size_t& n) { return read(path, 0, out, n, true); }
Err Fs::read_at(const char* path, std::uint32_t off, std::span<std::uint8_t> out, std::size_t& n) { return read(path, off, out, n, false); }

// The one whole-file write: `total` bytes from fill (chunks of kChunk) or, fill null, straight from ctx, through a handle opened
// with `flags`; via_tmp writes "<path>.tmp" and renames it over path (removed again on a failure).
Err Fs::pour(const char* path, int flags, bool via_tmp, std::size_t total, Fill fill, const void* ctx) {
    char tmp[kPathMax];
    const char* at = path;
    if (via_tmp) {
        if (!tmp_name(path, tmp)) return Err::Invalid;
        at = tmp;
    }
    lfs_file_t f{};
    if (Err e = open(f, at, flags); e != Err::Ok) return e;
    Err r = Err::Ok;
    std::uint8_t buf[kChunk];
    for (std::size_t off = 0, n; off < total && r == Err::Ok; off += n) {
        n = total - off;
        const void* p = buf;
        if (fill) {   // ctx is the fill's (it may be null): no pointer is formed from it
            if (n > kChunk) n = kChunk;
            fill(const_cast<void*>(ctx), off, {buf, n});
        } else {
            p = static_cast<const std::uint8_t*>(ctx) + off;
        }
        const lfs_ssize_t w = lfs_file_write(&lfs_, &f, p, lfs_size_t(n));
        if (w < 0) r = map(w);
        else if (std::size_t(w) != n) r = Err::NoSpace;
    }
    const int c = lfs_file_close(&lfs_, &f);          // commits the file
    changed();                                        // a used_blocks() asked while the file was open (the fill's) is stale now
    if (r == Err::Ok) r = map(c);
    if (via_tmp) {
        if (r == Err::Ok) r = map(lfs_rename(&lfs_, tmp, path));
        if (r != Err::Ok) lfs_remove(&lfs_, tmp);
    }
    return r;
}

Err Fs::write_file(const char* path, std::span<const std::uint8_t> data) {
    return pour(path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, true, data.size(), nullptr, data.data());
}

Err Fs::write_chunks(const char* path, std::size_t total, Fill fill, void* ctx) {
    return pour(path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, true, total, fill, ctx);
}

Err Fs::rewrite_file(const char* path, std::span<const std::uint8_t> data) {
    // an existing file opened without O_CREAT commits nothing until the close, which writes the new inline data in one commit
    const bool tmp = data.size() > kInlineMax || !exists(path);
    return pour(path, tmp ? LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC : LFS_O_WRONLY | LFS_O_TRUNC, tmp, data.size(), nullptr, data.data());
}

Err Fs::append_file(const char* path, std::span<const std::uint8_t> data) {
    return pour(path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_APPEND, false, data.size(), nullptr, data.data());
}

Err Fs::remove(const char* path) {
    if (!mounted_) return Err::NotReady;
    changed();
    return map(lfs_remove(&lfs_, path));
}
Err Fs::rename(const char* from, const char* to) {
    if (!mounted_) return Err::NotReady;
    changed();
    return map(lfs_rename(&lfs_, from, to));
}

Err Fs::mkdir(const char* path) {
    if (!mounted_) return Err::NotReady;
    changed();
    const Err e = map(lfs_mkdir(&lfs_, path));
    return e == Err::Exists ? Err::Ok : e;
}

Err Fs::size_of(const char* path, std::size_t& n) {
    n = 0;
    if (!mounted_) return Err::NotReady;
    lfs_info i;
    const int r = lfs_stat(&lfs_, path, &i);
    if (r < 0) return map(r);
    n = i.size;
    return Err::Ok;
}

bool Fs::exists(const char* path) {
    lfs_info i;
    return mounted_ && lfs_stat(&lfs_, path, &i) >= 0;
}

Err Fs::list_raw(const char* dir, Visit v, void* ctx) {
    if (!mounted_) return Err::NotReady;
    lfs_dir_t d{};
    if (Err e = map(lfs_dir_open(&lfs_, &d, dir)); e != Err::Ok) return e;
    Err r = Err::Ok;
    for (;;) {
        lfs_info li;
        const int g = lfs_dir_read(&lfs_, &d, &li);
        if (g < 0) { r = map(g); break; }
        if (g == 0) break;
        if (!std::strcmp(li.name, ".") || !std::strcmp(li.name, "..") || is_tmp(li.name)) continue;
        Info i{};
        std::memcpy(i.name, li.name, sizeof i.name);
        i.size = li.size;
        i.dir = li.type == LFS_TYPE_DIR;
        if (!v(ctx, i)) break;
    }
    lfs_dir_close(&lfs_, &d);
    return r;
}

Err Fs::clean_tmp(const char* dir) {
    if (!mounted_) return Err::NotReady;
    flight_abort();   // its .tmp would go under its open handle
    const std::size_t dl = std::strlen(dir);
    for (;;) {
        char victim[kPathMax];
        bool found = false;
        lfs_dir_t d{};
        if (Err e = map(lfs_dir_open(&lfs_, &d, dir)); e != Err::Ok) return e;
        lfs_info li;
        while (lfs_dir_read(&lfs_, &d, &li) > 0) {
            if (!is_tmp(li.name)) continue;
            const std::size_t nl = std::strlen(li.name);
            const bool root = dl == 1 && dir[0] == '/';
            if (dl + 1 + nl + 1 > kPathMax) continue;
            std::memcpy(victim, dir, dl);
            std::size_t p = dl;
            if (!root) victim[p++] = '/';
            std::memcpy(victim + p, li.name, nl + 1);
            found = true;
            break;
        }
        lfs_dir_close(&lfs_, &d);
        if (!found) return Err::Ok;
        changed();
        if (Err e = map(lfs_remove(&lfs_, victim)); e != Err::Ok) return e;
    }
}

Err Fs::flight(const char* path, std::span<const std::uint8_t> data) {
    const auto copy = [](void* c, std::size_t off, std::span<std::uint8_t> out) { std::memcpy(out.data(), static_cast<const std::uint8_t*>(c) + off, out.size()); };
    return flight(path, data.size(), copy, const_cast<std::uint8_t*>(data.data()));
}

Err Fs::flight(const char* path, std::size_t total, Fill fill, void* ctx) {
    if (!mounted_) return Err::NotReady;
    char tmp[kPathMax];
    if (!tmp_name(path, tmp)) return Err::Invalid;
    std::uint8_t buf[kChunk];
    std::uint32_t sum = kFnv;
    for (std::size_t off = 0; off < total; off += kChunk) {
        const std::size_t n = total - off < kChunk ? total - off : kChunk;
        fill(ctx, off, {buf, n});
        sum = fnv(sum, buf, n);
    }
    const std::size_t tl = std::strlen(tmp);
    const std::uint32_t ph = fnv(kFnv, path, tl - 4);
    used_known_ = false;   // its blocks; what the files read changes only at its close (or rename)
    if (fl_phase_ == Flight::Idle) {
        fl_cfg_.buffer = fl_cache_;
        // An existing file is replaced in place: opened truncated, nothing is committed before its close, so the old content stands
        // until then (one commit). A new one goes through "<path>.tmp" and a rename, so a cut never leaves it empty.
        fl_rename_ = false;
        int r = lfs_file_opencfg(&lfs_, &fl_file_, path, LFS_O_WRONLY | LFS_O_TRUNC, &fl_cfg_);
        if (r == LFS_ERR_NOENT) {
            fl_rename_ = true;
            r = lfs_file_opencfg(&lfs_, &fl_file_, tmp, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fl_cfg_);
        }
        if (r < 0) return map(r);
        if (total > kInlineMax) {
            // Out of the directory now, as an empty data file: else the write that outgrows kInlineMax erases its first block and
            // programs its first window in one call (lfs_file_outline). The next write extends it from nothing (lfs_ctz_extend).
            fl_file_.flags &= ~std::uint32_t(LFS_F_INLINE);
            fl_file_.cache.block = static_cast<lfs_block_t>(-1);   // LFS_BLOCK_NULL: no cached block
            fl_file_.cache.size = 0;
        }
        fl_path_ = ph;
        fl_sum_ = sum;
        fl_total_ = std::uint32_t(total);
        fl_off_ = 0;
        fl_phase_ = Flight::Data;
        return Err::Again;
    }
    if (ph != fl_path_ || std::uint32_t(total) != fl_total_ || sum != fl_sum_) {
        flight_abort();
        return Err::Invalid;
    }
    if (fl_phase_ == Flight::Data) {
        // Small writes until the flash was touched: a window programmed or a block erased. None crosses a block end, where one write
        // would program the last window and erase the next block.
        constexpr std::size_t kSlice = 32;
        const std::uint32_t e0 = erases_, p0 = prog_bytes_;
        while (fl_off_ < fl_total_ && erases_ == e0 && prog_bytes_ == p0) {
            std::size_t n = fl_total_ - fl_off_ < kSlice ? fl_total_ - fl_off_ : kSlice;
            if ((fl_file_.flags & LFS_F_WRITING) && !(fl_file_.flags & LFS_F_INLINE) && fl_file_.off < kBlockSize && kBlockSize - fl_file_.off < n)
                n = kBlockSize - fl_file_.off;
            fill(ctx, fl_off_, {buf, n});
            const lfs_ssize_t w = lfs_file_write(&lfs_, &fl_file_, buf, lfs_size_t(n));
            if (w < 0 || std::size_t(w) != n) {
                flight_abort();
                return w < 0 ? map(w) : Err::NoSpace;
            }
            fl_off_ += std::uint32_t(n);
        }
        if (fl_off_ == fl_total_) fl_phase_ = Flight::Close;
        return Err::Again;
    }
    if (fl_phase_ == Flight::Close) {   // the last window and the file's commit (a small file's data rides in it)
        fl_phase_ = fl_rename_ ? Flight::Rename : Flight::Idle;
        changed();
        const int r = lfs_file_close(&lfs_, &fl_file_);
        if (r >= 0) return fl_rename_ ? Err::Again : Err::Ok;
        fl_phase_ = Flight::Idle;
        if (fl_rename_) lfs_remove(&lfs_, tmp);
        return map(r);
    }
    fl_phase_ = Flight::Idle;   // the rename's commit (it copies a small file's data once more)
    changed();
    const int r = lfs_rename(&lfs_, tmp, path);
    if (r < 0) lfs_remove(&lfs_, tmp);
    return map(r);
}

void Fs::flight_abort() {
    const Flight ph = fl_phase_;
    if (ph == Flight::Idle) return;
    fl_phase_ = Flight::Idle;
    changed();
    // Never a flash write (a stale write is dropped on a busy link): a new file closed and waiting for its rename keeps its .tmp,
    // which the next flight of the path opens again (truncated) and the boot's clean_tmp removes.
    if (ph == Flight::Rename) return;
    // An erred file closes without a write (lfs_file_sync_): its .tmp keeps what the open committed (empty), its blocks are free.
    fl_file_.flags |= LFS_F_ERRED;
    lfs_file_close(&lfs_, &fl_file_);
}

bool Fs::keeps_floor(std::uint32_t floor) {
    if (floor == 0) return true;
    const std::uint32_t used = used_blocks();
    return used != ~0u && used + 1 + floor <= block_count();
}

std::uint32_t Fs::used_blocks() {
    if (!mounted_) return 0;
    if (used_known_) return used_;
#if defined(__arm__)
    const std::uint32_t c0 = *reinterpret_cast<volatile const std::uint32_t*>(0xE0001004u);   // DWT CYCCNT
#endif
    const lfs_ssize_t n = lfs_fs_size(&lfs_);
    ++k2_lfs_walks;
#if defined(__arm__)
    k2_lfs_walk_cyc += *reinterpret_cast<volatile const std::uint32_t*>(0xE0001004u) - c0;
#endif
    if (n < 0) return 0;                          // a failed walk is not cached
    used_ = std::uint32_t(n);
    used_known_ = true;
    return used_;
}

}  // namespace k2::fs
