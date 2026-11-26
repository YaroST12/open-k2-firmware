// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Transition capture store: the failed-step captures of the charger test, kept in the debug ring (k2/core/ringlog.hpp,
// beside the Black Box captures) instead of on the littlefs volume: newest replaces oldest, and the volume's room never
// goes to them. Pure logic over a ringlog::Ring, host-tested by tests/test_transcap_store.cpp on a RAM flash that can lose
// power at any program or erase.
//
// Records (ring types beside bbstore::kRecCapture = 1):
//   kRecChunk  u32 seq, u32 off, then a piece of the delta stream (k2/pd/transcap_calc.hpp), as long as the head sector
//              or a fresh one takes
//   kRecMeta   u32 total bytes of the stream, then the kMetaBytes info record (run and step, why it froze, the 96-column
//              VBUS thumbnail). Written last: a capture without it does not exist.
//   kRecClear  u32 seq: every capture up to it is deleted (the ring is shared, so a clear is a record, not an erase)
// A capture is listed only when its meta is there and its chunks add up to the total: the ring drops the oldest sector
// first, so once the first chunk is gone the capture is gone too. A save that finds no room erases the ring's oldest
// sectors (never one holding this capture's own chunks); the Black Box recounts after it (erased()).
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/core/ringlog.hpp"
#include "k2/core/scratch.hpp"
#include "k2/pd/transcap_calc.hpp"

namespace k2::transcap {

inline constexpr unsigned kMaxStored = 4;   // the captures list() and the remote show, newest first
inline constexpr std::size_t kMetaBytes = 20 + 2 * kThumbCols;
inline constexpr std::array<std::uint8_t, 4> kMetaMagic{'K', '2', 'T', 'I'};
inline constexpr std::uint8_t kRecChunk = 2, kRecMeta = 3, kRecClear = 4;
inline constexpr std::size_t kChunkHeader = 8;
inline constexpr std::size_t kChunkMax = ringlog::kMaxPayload - kChunkHeader;   // a whole sector
inline constexpr std::size_t kMinChunk = 128;   // less room than this in the head: the chunk opens a fresh sector

enum class Err : std::uint8_t { Ok, NotReady, Full, Flash };

struct Meta {
    std::uint32_t seq = 0, run_id = 0;
    std::uint16_t step = 0;
    Reason reason = Reason::None;
    Thumb thumb;
};

inline void pack_meta(const Meta& m, std::span<std::uint8_t, kMetaBytes> out) {
    using detail::put32;
    for (std::size_t i = 0; i < 4; i++) out[i] = kMetaMagic[i];
    put32(&out[4], m.seq);
    put32(&out[8], m.run_id);
    out[12] = std::uint8_t(m.step); out[13] = std::uint8_t(m.step >> 8);
    out[14] = std::uint8_t(m.reason);
    out[15] = m.thumb.accept_col; out[16] = m.thumb.trig_col; out[17] = 0;
    out[18] = std::uint8_t(m.thumb.vmax_mv); out[19] = std::uint8_t(m.thumb.vmax_mv >> 8);
    for (std::size_t c = 0; c < kThumbCols; c++) { out[20 + c] = m.thumb.lo[c]; out[20 + kThumbCols + c] = m.thumb.hi[c]; }
}
inline bool unpack_meta(std::span<const std::uint8_t> in, Meta& m) {
    if (in.size() != kMetaBytes) return false;
    for (std::size_t i = 0; i < 4; i++) if (in[i] != kMetaMagic[i]) return false;
    m.seq = detail::get32(&in[4]);
    m.run_id = detail::get32(&in[8]);
    m.step = std::uint16_t(in[12] | in[13] << 8);
    m.reason = Reason(in[14]);
    m.thumb.accept_col = in[15]; m.thumb.trig_col = in[16];
    m.thumb.vmax_mv = std::uint16_t(in[18] | in[19] << 8);
    for (std::size_t c = 0; c < kThumbCols; c++) { m.thumb.lo[c] = in[20 + c]; m.thumb.hi[c] = in[20 + kThumbCols + c]; }
    return true;
}

class Store {
public:
    explicit Store(ringlog::Ring& r) : ring_(r) {}

    // Writes one frozen capture as the newest; `seq` is its number. Full: no room even after erasing every older sector.
    template <class Rec>
    Err save(const Rec& r, std::uint32_t run_id, std::uint16_t step, std::uint32_t& seq) {
        if (!ring_.scanned()) return Err::NotReady;
        seq = next_seq();
        struct Work {
            std::array<std::uint8_t, kChunkMax> buf;
            std::array<std::uint8_t, 4 + kMetaBytes> mb;
            Meta m;
        };
        const scratch::Lease lease("transcap.save");   // k2-plain: scratch owner tag
        Work& w = scratch::make<Work>();
        Encoder<Rec> enc(r);
        std::uint32_t off = 0, first = 0;
        while (!enc.done()) {
            const std::uint32_t room = ring_.head_free();
            const std::size_t want = room >= ringlog::record_bytes(kChunkHeader + kMinChunk)
                                         ? std::min<std::size_t>(room - ringlog::kRecordOverhead - kChunkHeader, kChunkMax) & ~std::size_t(1)
                                         : kChunkMax;
            std::size_t n = 0;
            while (n < want && !enc.done()) {
                const std::size_t k = enc.read({w.buf.data() + n, want - n});
                if (k == 0) break;
                n += k;
            }
            if (n == 0) break;
            std::array<std::uint8_t, kChunkHeader> h;
            detail::put32(&h[0], seq);
            detail::put32(&h[4], off);
            if (const Err e = append(kRecChunk, h, {w.buf.data(), n}, first); e != Err::Ok) return e;
            if (first == 0) first = sector_of(ring_.last());
            off += std::uint32_t(n);
        }
        w.m.seq = seq; w.m.run_id = run_id; w.m.step = step; w.m.reason = r.reason();
        fill_thumb(r, w.m.thumb);
        detail::put32(&w.mb[0], off);
        pack_meta(w.m, std::span<std::uint8_t, kMetaBytes>(w.mb.data() + 4, kMetaBytes));
        return append(kRecMeta, w.mb, {}, first);
    }

    // Stored captures, newest first (at most kMaxStored).
    [[gnu::noinline]] std::size_t list(std::span<Meta> out) const {
        Index x;
        index(x);
        std::size_t k = 0;
        for (std::size_t i = x.n; i-- > 0 && k < out.size() && k < kMaxStored;)
            if (x.e[i].ok() && unpack_meta({x.e[i].meta, kMetaBytes}, out[k])) k++;
        return k;
    }
    // The newest capture of this run and step.
    [[gnu::noinline]] bool find(std::uint32_t run_id, std::uint16_t step, Meta& m) const {
        Index x;
        index(x);
        for (std::size_t i = x.n; i-- > 0;)
            if (x.e[i].ok() && unpack_meta({x.e[i].meta, kMetaBytes}, m) && m.run_id == run_id && m.step == step) return true;
        return false;
    }
    bool get(std::uint32_t seq, Meta& m) const {
        Entry e;
        return entry(seq, e) && unpack_meta({e.meta, kMetaBytes}, m);
    }
    // A piece of the stream: n bytes at off (0 past the end or for a capture that is not stored).
    [[gnu::noinline]] Err read(std::uint32_t seq, std::uint32_t off, std::span<std::uint8_t> out, std::size_t& n) const {
        n = 0;
        std::uint32_t total = 0;
        if (!ring_.scanned()) return Err::NotReady;
        if (!size(seq, total) || off >= total) return Err::Ok;
        const std::uint32_t end = std::min<std::uint32_t>(total, off + std::uint32_t(out.size()));
        ring_.each([&](const ringlog::Record& r) {
            if (r.type != kRecChunk || r.len <= kChunkHeader || detail::get32(r.data) != seq) return true;
            const std::uint32_t c0 = detail::get32(r.data + 4), c1 = c0 + (r.len - kChunkHeader);
            const std::uint32_t a = std::max(c0, off), b = std::min(c1, end);
            for (std::uint32_t i = a; i < b; i++) out[i - off] = r.data[kChunkHeader + (i - c0)];
            return c1 < end;
        });
        n = end - off;
        return Err::Ok;
    }
    bool size(std::uint32_t seq, std::uint32_t& n) const {
        Entry e;
        const bool ok = entry(seq, e);
        n = ok ? e.total : 0;
        return ok;
    }
    // Deletes every stored capture (one small record).
    Err clear() {
        if (!ring_.scanned()) return Err::NotReady;
        std::array<std::uint8_t, 4> p;
        detail::put32(&p[0], next_seq() - 1);
        return append(kRecClear, p, {}, 0);
    }
    // Ring sectors this store erased since boot (the other ring users recount after a change).
    unsigned erased() const { return erased_; }

private:
    static constexpr std::size_t kScan = 8;   // captures one index pass keeps track of (the ring holds about 5)
    struct Entry {
        std::uint32_t seq = 0, total = 0, got = 0;
        const std::uint8_t* meta = nullptr;   // the packed info record, memory-mapped
        bool has_first = false;
        bool ok() const { return meta && has_first && got == total; }
    };
    struct Index {
        std::array<Entry, kScan> e;
        std::size_t n = 0;
        std::uint32_t top = 0;
    };
    ringlog::Ring& ring_;
    std::uint32_t top_ = 0;     // highest seq seen this boot (seqs keep counting up even when the ring drops all)
    unsigned erased_ = 0;

    // Oldest first, one entry per capture seq; captures at or below a clear are dropped.
    [[gnu::noinline]] void index(Index& x) const {
        if (!ring_.scanned()) return;
        std::uint32_t cleared = 0;
        const auto slot = [&](std::uint32_t seq) -> Entry* {
            for (std::size_t i = 0; i < x.n; i++) if (x.e[i].seq == seq) return &x.e[i];
            if (x.n == kScan) {   // keep the newest: drop the oldest entry
                for (std::size_t i = 1; i < kScan; i++) x.e[i - 1] = x.e[i];
                x.n--;
            }
            Entry& e = x.e[x.n++];
            e = Entry{};
            e.seq = seq;
            return &e;
        };
        ring_.each([&](const ringlog::Record& r) {
            if (r.len < 4) return true;
            const std::uint32_t seq = detail::get32(r.data);
            if (r.type == kRecChunk && r.len > kChunkHeader) {
                x.top = std::max(x.top, seq);
                Entry* e = slot(seq);
                e->got += r.len - kChunkHeader;
                e->has_first |= detail::get32(r.data + 4) == 0;
            } else if (r.type == kRecMeta && r.len == 4 + kMetaBytes) {
                const std::uint8_t* m = r.data + 4;
                if (!std::equal(kMetaMagic.begin(), kMetaMagic.end(), m)) return true;
                const std::uint32_t mseq = detail::get32(m + 4);
                x.top = std::max(x.top, mseq);
                Entry* e = slot(mseq);
                e->meta = m;
                e->total = seq;   // the meta record's first word is the stream's total
            } else if (r.type == kRecClear) {
                cleared = std::max(cleared, seq);
                x.top = std::max(x.top, seq);
            }
            return true;
        });
        std::size_t k = 0;
        for (std::size_t i = 0; i < x.n; i++)
            if (x.e[i].seq > cleared) x.e[k++] = x.e[i];
        x.n = k;
    }
    [[gnu::noinline]] bool entry(std::uint32_t seq, Entry& out) const {
        Index x;
        index(x);
        for (std::size_t i = 0; i < x.n; i++)
            if (x.e[i].seq == seq && x.e[i].ok()) { out = x.e[i]; return true; }
        return false;
    }
    std::uint32_t next_seq() {
        Index x;
        index(x);
        top_ = std::max(top_, x.top);
        return ++top_;
    }
    std::uint32_t sector_of(std::uint32_t addr) const { return addr - (addr - ring_.base()) % ringlog::kSector; }
    // Appends, erasing the oldest sectors for room (never `keep`, this capture's first sector, nor the head).
    Err append(std::uint8_t type, std::span<const std::uint8_t> a, std::span<const std::uint8_t> b, std::uint32_t keep) {
        for (unsigned tries = 0; tries <= ring_.sectors(); tries++) {
            if (ring_.append(type, a, b, true)) return Err::Ok;
            const std::uint32_t t = ring_.first_dirty() ? ring_.first_dirty() : ring_.tail();
            if (t == 0 || t == keep || t == ring_.head()) return Err::Full;
            if (!ring_.erase(t)) return Err::Flash;
            erased_++;
        }
        return Err::Full;
    }
};

}  // namespace k2::transcap
