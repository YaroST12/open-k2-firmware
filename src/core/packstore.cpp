// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Packed record store (see include/k2/core/packstore.hpp).
#include "k2/core/packstore.hpp"

#include <array>
#include <cstring>

#include "k2/core/ringlog.hpp"
#include "k2/core/strpack.hpp"

namespace k2::packstore {

namespace {

Clock g_clock = nullptr;
Saved g_saved = nullptr;
Slowest g_slowest;

std::uint32_t now() { return g_clock ? g_clock() : 0; }
std::uint16_t le16(const std::uint8_t* p) { return std::uint16_t(p[0] | p[1] << 8); }
void put16(std::uint8_t* p, std::uint16_t v) { p[0] = std::uint8_t(v); p[1] = std::uint8_t(v >> 8); }
bool newer(std::uint8_t a, std::uint8_t b) { return std::int8_t(std::uint8_t(a - b)) > 0; }

// One parsed record of a file image.
struct Rec {
    std::size_t off, size;   // the whole framed record
    std::uint16_t key;
    std::uint8_t gen, src;
    bool ok;                 // CRC matches
    bool recovered;          // read only past a skipped run of 0xFF, or marked kRecovered by a rewrite
    std::span<const std::uint8_t> data;
};

std::uint16_t crc_of(const std::uint8_t* p, std::size_t len) { return ringlog::crc16(0xFFFF, {p, kHeader + len}); }

// Erased flash where a header should be (a block erased under a live file): where to read on past the run of 0xFF at off. The
// byte before the run's end when a frame starts there (a key whose low byte is 0xFF), else the run's end (the image end for a
// trailing run).
std::size_t past_run(std::span<const std::uint8_t> img, std::size_t off) {
    std::size_t q = off;
    while (q < img.size() && img[q] == 0xFF) ++q;
    if (q > off + 1 && q - 1 + kOverhead <= img.size()) {
        const std::uint8_t* p = &img[q - 1];
        const std::size_t len = le16(p + 2);
        if (len <= kMaxData && q - 1 + kOverhead + len <= img.size() && crc_of(p, len) == le16(p + kHeader + len)) return q - 1;
    }
    return q;
}

// Walks the records of a file image; v(rec) returns false to stop. A header that runs past the image skips the run of 0xFF it
// starts (erased flash; one `bad` per run, the records after it are recovered ones), or else ends the walk (counted in `bad`).
template <class V>
void walk(std::span<const std::uint8_t> img, V&& v, unsigned* bad = nullptr) {
    std::size_t off = 0;
    bool skipped = false;
    while (off + kOverhead <= img.size()) {
        const std::uint8_t* p = &img[off];
        const std::size_t len = le16(p + 2);
        if (len > kMaxData || off + kOverhead + len > img.size()) {
            if (p[0] != 0xFF) break;
            if (bad) ++*bad;
            off = past_run(img, off);
            skipped = true;
            continue;
        }
        Rec r{off, kOverhead + len, le16(p), p[4], p[5], crc_of(p, len) == le16(p + kHeader + len), skipped || p[5] == kRecovered,
              {p + kHeader, len}};
        if (!r.ok && bad) ++*bad;
        if (!v(r)) return;
        off += r.size;
    }
    if (off < img.size() && bad) ++*bad;
}

// The k-th good recovered record of an image (false when it has fewer).
bool nth_recovered(std::span<const std::uint8_t> img, unsigned k, Rec& out) {
    bool hit = false;
    walk(img, [&](const Rec& r) {
        if (!r.ok || !r.recovered) return true;
        if (k-- != 0) return true;
        out = r;
        hit = true;
        return false;
    });
    return hit;
}

// Sets the src byte of the record at p (framed, size bytes) and its CRC.
void restamp(std::uint8_t* p, std::size_t size, std::uint8_t src) {
    p[5] = src;
    put16(p + size - kCrc, ringlog::crc16(0xFFFF, {p, size - kCrc}));
}

// Removes the record [off, off + size) from an image of n bytes; returns the new size.
std::size_t cut(std::span<std::uint8_t> img, std::size_t n, std::size_t off, std::size_t size) {
    std::memmove(img.data() + off, img.data() + off + size, n - off - size);   // off + size may be the image end
    return n - size;
}

// The good records of an image packed to its front: a skipped run, a bad record and anything past a break go. Recovered records
// keep (or get) the kRecovered mark, every other move mark is cleared (all moves before this boot's settle() are resolved).
// Returns the new size.
std::size_t tidy(std::span<std::uint8_t> img, std::size_t n) {
    std::size_t w = 0;
    walk(img.first(n), [&](const Rec& r) {
        if (!r.ok) return true;
        std::memmove(&img[w], &img[r.off], r.size);
        const std::uint8_t src = r.recovered ? kRecovered : kNoSrc;
        if (img[w + 5] != src) restamp(&img[w], r.size, src);
        w += r.size;
        return true;
    });
    return w;
}

}  // namespace

const char* err_name(Err e) {
    switch (e) {
    case Err::Ok: return "ok";
    case Err::NotFound: return K2_P("not found");
    case Err::Full: return K2_P("full");
    case Err::Floor: return K2_P("journal floor");
    case Err::TooBig: return K2_P("too big");
    case Err::Flash: return K2_P("flash error");
    case Err::Again: return K2_P("again");
    }
    return "?";
}

const Slowest& slowest() { return g_slowest; }
void set_hooks(Clock c, Saved s) {
    g_clock = c;
    g_saved = s;
}

std::size_t frame(std::span<std::uint8_t> out, std::uint16_t key, std::uint8_t gen, std::uint8_t src, std::span<const std::uint8_t> data) {
    const std::size_t n = kOverhead + data.size();
    if (out.size() < n || data.size() > kMaxData) return 0;
    put16(&out[0], key);
    put16(&out[2], std::uint16_t(data.size()));
    out[4] = gen;
    out[5] = src;
    if (!data.empty()) std::memmove(&out[kHeader], data.data(), data.size());
    put16(&out[kHeader + data.size()], ringlog::crc16(0xFFFF, out.first(kHeader + data.size())));
    return n;
}

void Store::path(unsigned i, char (&p)[fs::kPathMax]) const {
    const std::size_t d = std::strlen(dir_);
    std::memcpy(p, dir_, d);
    p[d] = '/';
    p[d + 1] = char('0' + i / 10);
    p[d + 2] = char('0' + i % 10);
    std::memcpy(p + d + 3, ".pk", 4);
}

Store::Dir Store::scan() const {
    Dir d;
    fs_.list(dir_, [&](const fs::Info& i) {
        if (i.dir || std::strlen(i.name) != 5 || std::memcmp(i.name + 2, ".pk", 3) != 0) return true;
        if (i.name[0] < '0' || i.name[0] > '9' || i.name[1] < '0' || i.name[1] > '9') return true;
        const unsigned k = unsigned(i.name[0] - '0') * 10 + unsigned(i.name[1] - '0');
        if (k < kMaxFiles) {
            d.mask |= 1u << k;
            d.size[k] = std::uint16_t(i.size > 0xFFFF ? 0xFFFF : i.size);
        }
        return true;
    });
    return d;
}

bool Store::load(unsigned i, std::span<std::uint8_t> work, std::size_t& n) const {
    char p[fs::kPathMax];
    path(i, p);
    n = 0;
    if (fs_.read_file(p, work, n) == fs::Err::Ok) return true;
    n = 0;
    return false;
}

unsigned Store::each_raw(std::span<std::uint8_t> work, Visit v, void* ctx) const {
    const Dir d = scan();
    unsigned seen = 0;
    bool go = true, any = false;
    for (unsigned i = 0; i < kMaxFiles && go; ++i) {
        std::size_t n;
        if (!(d.mask >> i & 1) || !load(i, work, n)) continue;
        walk(work.first(n), [&](const Rec& r) {
            if (!r.ok) return true;
            if (r.recovered) { any = true; return true; }
            ++seen;
            return go = v(ctx, r.key, r.data);
        });
    }
    // The recovered records last (a damaged file only), each unless another copy of its key wins (shadowed() reads the files).
    for (unsigned i = 0; i < kMaxFiles && go && any; ++i) {
        if (!(d.mask >> i & 1)) continue;
        for (unsigned k = 0; go; ++k) {
            std::size_t n;
            Rec r{};
            if (!load(i, work, n) || !nth_recovered(work.first(n), k, r)) break;
            if (shadowed(r.key, i, r.off, work)) continue;
            if (!load(i, work, n) || !nth_recovered(work.first(n), k, r)) break;
            ++seen;
            go = v(ctx, r.key, r.data);
        }
    }
    return seen;
}

bool Store::shadowed(std::uint16_t key, unsigned file, std::size_t off, std::span<std::uint8_t> work) const {
    const Dir d = scan();
    bool lost = false;
    for (unsigned i = 0; i < kMaxFiles && !lost; ++i) {
        std::size_t n;
        if (!(d.mask >> i & 1) || !load(i, work, n)) continue;
        walk(work.first(n), [&](const Rec& r) {
            if (r.ok && r.key == key && (!r.recovered || i < file || (i == file && r.off > off))) lost = true;
            return !lost;
        });
    }
    return lost;
}

// The first plain (not recovered) copy of key in file i: copied into out (NotFound when the file has none).
Err Store::get_in(unsigned i, std::uint16_t key, std::span<std::uint8_t> out, std::size_t& n, std::span<std::uint8_t> work,
                  bool& recovered) const {
    Err e = Err::NotFound;
    std::size_t len;
    if (!load(i, work, len)) return e;
    walk(work.first(len), [&](const Rec& r) {
        if (!r.ok) return true;
        if (r.recovered) { recovered = true; return true; }
        if (r.key != key) return true;
        n = r.data.size();
        if (n > out.size()) {
            e = Err::TooBig;
        } else {
            std::memcpy(out.data(), r.data.data(), n);
            e = Err::Ok;
        }
        return false;
    });
    return e;
}

// each()'s order: the lowest file with a plain copy wins, so while the volume is unchanged (fs::Fs::version()) the file a
// get found the key in stays the answer and a repeat reads that one file (a chunked card read, 2026-12-10).
Err Store::get(std::uint16_t key, std::span<std::uint8_t> out, std::size_t& n, std::span<std::uint8_t> work) const {
    n = 0;
    if (const std::uint32_t ver = fs_.version(); ver != memo_ver_) {
        memo_.fill(Memo{});
        memo_ver_ = ver;
    }
    bool recovered = false;
    for (Memo& m : memo_) {
        if (m.file == kNoSrc || m.key != key) continue;
        if (const Err e = get_in(m.file, key, out, n, work, recovered); e != Err::NotFound) return e;
        m = Memo{};   // the file did not read: the walk below decides
        break;
    }
    const Dir d = scan();
    for (unsigned i = 0; i < kMaxFiles; ++i) {
        if (!(d.mask >> i & 1)) continue;
        const Err e = get_in(i, key, out, n, work, recovered);
        if (e == Err::NotFound) continue;
        memo_[memo_next_] = Memo{key, std::uint8_t(i)};
        memo_next_ = std::uint8_t((memo_next_ + 1) % memo_.size());
        return e;
    }
    if (!recovered) return Err::NotFound;
    Err e = Err::NotFound;   // a damaged file: the recovered copies, each()'s rules
    each(work, [&](std::uint16_t k, std::span<const std::uint8_t> d) {
        if (k != key) return true;
        n = d.size();
        if (d.size() > out.size()) {
            e = Err::TooBig;
        } else {
            std::memcpy(out.data(), d.data(), d.size());
            e = Err::Ok;
        }
        return false;
    });
    return e;
}

Store::Hit Store::find(std::uint16_t key, const Dir& d, std::span<std::uint8_t> work) const {
    Hit h;
    int first = -1;   // the first file with a recovered copy
    for (unsigned i = 0; i < kMaxFiles && h.file < 0; ++i) {
        std::size_t n;
        if (!(d.mask >> i & 1) || !load(i, work, n)) continue;
        walk(work.first(n), [&](const Rec& r) {
            if (!r.ok || r.key != key) return true;
            if (r.recovered) { if (first < 0) first = int(i); return true; }
            h = {int(i), r.off, r.size, r.gen, n};
            return false;
        });
    }
    // Recovered copies only: the one that wins, its file read again last.
    for (unsigned i = first < 0 ? kMaxFiles : unsigned(first); i < kMaxFiles && h.file < 0; ++i) {
        if (!(d.mask >> i & 1)) continue;
        for (unsigned k = 0;; ++k) {
            std::size_t n;
            Rec r{};
            if (!load(i, work, n) || !nth_recovered(work.first(n), k, r)) break;
            if (r.key != key || shadowed(key, i, r.off, work)) continue;
            if (!load(i, work, n) || !nth_recovered(work.first(n), k, r)) break;
            h = {int(i), r.off, r.size, r.gen, n};
            break;
        }
    }
    return h;
}

void Store::begin() {
    t0_ = now();
    e0_ = fs_.erase_count();
    b0_ = fs_.prog_bytes();
}

void Store::end() {
    last_ = {now() - t0_, fs_.erase_count() - e0_, fs_.prog_bytes() - b0_};
    if (g_slowest.tag == nullptr || last_.ms > g_slowest.cost.ms) g_slowest = {last_, tag_};
    if (g_saved) g_saved(tag_, last_);
}

Err Store::commit(unsigned i, std::span<const std::uint8_t> bytes) {
    if (bytes.empty()) return unlink(i);
    char p[fs::kPathMax];
    path(i, p);
    fs::Err e = fs_.mkdir(dir_);
    if (e == fs::Err::Ok) e = fs_.write_file(p, bytes);
    return e == fs::Err::Ok ? Err::Ok : e == fs::Err::NoSpace ? Err::Full : Err::Flash;
}

// Not through commit(): the stepped paths stay off write_file's stack (the static depth counts every edge).
Err Store::unlink(unsigned i) {
    char p[fs::kPathMax];
    path(i, p);
    const fs::Err e = fs_.remove(p);
    return e == fs::Err::Ok || e == fs::Err::NotFound ? Err::Ok : Err::Flash;
}

bool Store::floor_ok() { return fs_.keeps_floor(floor_); }

Err Store::drop(unsigned i, std::uint16_t key, std::uint8_t gen, std::span<std::uint8_t> work) {
    std::size_t n;
    if (!load(i, work, n)) return Err::Ok;
    Rec hit{};
    bool found = false;
    walk(work.first(n), [&](const Rec& r) {
        if (!r.ok || r.key != key || newer(r.gen, gen)) return true;
        hit = r;
        found = true;
        return false;
    });
    if (!found) return Err::NotFound;
    n = tidy(work, cut(work, n, hit.off, hit.size));
    return commit(i, work.first(n));
}

Err Store::put(std::uint16_t key, std::span<const std::uint8_t> data, std::span<std::uint8_t> work) {
    if (data.size() > kMaxData) return Err::TooBig;
    if (work.size() < kWork) return Err::TooBig;
    if (!settled_) settle(work);
    begin();
    Dir d;
    Hit h;
    const std::size_t rec = kOverhead + data.size();
    int dst = -1;
    for (;;) {
        d = scan();
        h = find(key, d, work);           // work holds file h.file when found
        const bool grows = h.file < 0 || rec > h.len;
        if (grows && !floor_ok()) return Err::Floor;
        // In place: the file that has it, when the new record fits there.
        if (h.file >= 0 && h.n - h.len + rec <= kFileMax) {
            std::size_t n = tidy(work, cut(work, h.n, h.off, h.len));
            n += frame(work.subspan(n), key, std::uint8_t(h.gen + 1), kNoSrc, data);
            const Err e = commit(unsigned(h.file), work.first(n));
            if (e == Err::Ok) end();
            return e;
        }
        // Elsewhere: the fullest other file it fits, else the first free name.
        for (unsigned i = 0; i < kMaxFiles; ++i) {
            if (!(d.mask >> i & 1) || int(i) == h.file || d.size[i] + rec > kFileMax) continue;
            if (dst < 0 || d.size[i] > d.size[dst]) dst = int(i);
        }
        for (unsigned i = 0; i < kMaxFiles && dst < 0; ++i)
            if (!(d.mask >> i & 1)) dst = int(i);
        if (dst >= 0) break;
        // Every name taken: merge the two smallest files that fit one (it frees a name), then look again.
        if (const Err e = merge_one(work); e != Err::Ok) return e == Err::NotFound ? Err::Full : e;
    }
    std::size_t n = 0;
    if (d.mask >> dst & 1 && load(unsigned(dst), work, n)) n = tidy(work, n);
    n += frame(work.subspan(n), key, std::uint8_t(h.file >= 0 ? h.gen + 1 : 0), h.file >= 0 ? std::uint8_t(h.file) : kNoSrc, data);
    Err e = commit(unsigned(dst), work.first(n));
    if (e == Err::Ok && h.file >= 0 && (e = drop(unsigned(h.file), key, h.gen, work)) != Err::Ok) settled_ = false;   // two copies now
    if (e == Err::Ok) end();
    return e;
}

// The stepped entries apart from put() and remove(): the whole writes' callers (the twin and cable libraries, deep UI chains) keep
// the stepped code off their static stack depth.
Err Store::put_step(std::uint16_t key, std::span<const std::uint8_t> data, std::span<std::uint8_t> work) {
    if (!stepped_) return put(key, data, work);
    if (data.size() > kMaxData || work.size() < kWork) return Err::TooBig;
    call_begin();
    const Err e = put_stepped(key, data, work);
    call_end(e);
    return e;
}
Err Store::remove_step(std::uint16_t key, std::span<std::uint8_t> work) {
    if (!stepped_) return remove(key, work);
    call_begin();
    const Err e = remove_stepped(key, work);
    call_end(e);
    return e;
}

Err Store::remove(std::uint16_t key, std::span<std::uint8_t> work) {
    if (!settled_) settle(work);
    begin();
    // Every copy: a recovered one that lost to the removed record would come back.
    for (bool any = false;; any = true) {
        const Dir d = scan();
        const Hit h = find(key, d, work);
        if (h.file < 0) {
            if (any) end();
            return any ? Err::Ok : Err::NotFound;
        }
        const std::size_t n = tidy(work, cut(work, h.n, h.off, h.len));
        if (const Err e = commit(unsigned(h.file), work.first(n)); e != Err::Ok) return e;
    }
}

Err Store::add_file(std::span<const std::uint8_t> image) {
    if (image.empty() || image.size() > kFileMax) return Err::TooBig;
    const Dir d = scan();
    for (unsigned i = 0; i < kMaxFiles; ++i) {
        if (d.mask >> i & 1) continue;
        begin();
        const Err e = commit(i, image);
        if (e == Err::Ok) end();
        return e;
    }
    return Err::Full;
}

Err Store::clear() {
    const Dir d = scan();
    for (unsigned i = 0; i < kMaxFiles; ++i)
        if (d.mask >> i & 1)
            if (const Err e = commit(i, {}); e != Err::Ok) return e;
    return Err::Ok;
}

Stats Store::stats(std::span<std::uint8_t> work) const {
    Stats s;
    const Dir d = scan();
    for (unsigned i = 0; i < kMaxFiles; ++i) {
        std::size_t n;
        if (!(d.mask >> i & 1)) continue;
        ++s.files;
        s.bytes += d.size[i];
        s.blocks += d.size[i] > fs::kInlineMax;
        if (!load(i, work, n)) {
            ++s.bad;
            continue;
        }
        walk(work.first(n), [&](const Rec& r) {
            s.records += r.ok;
            s.bad += r.ok && r.src == kRecovered;   // recovered by a rewrite, until a scrub
            return true;
        }, &s.bad);
    }
    return s;
}

Scrub Store::settle(std::span<std::uint8_t> work) {
    Scrub s;
    settled_ = true;
    fs_.list(dir_, [&](const fs::Info& i) {
        const std::size_t l = std::strlen(i.name);
        s.tmps += !i.dir && l > 4 && std::memcmp(i.name + l - 4, ".tmp", 4) == 0;
        return true;
    });
    if (s.tmps) fs_.clean_tmp(dir_);
    // The copies a move left: a record marked with its source file, whose source still holds the key at a gen not newer.
    struct Mark { std::uint16_t key; std::uint8_t gen, src; };
    const Dir d = scan();
    for (unsigned i = 0; i < kMaxFiles; ++i) {
        if (!(d.mask >> i & 1)) continue;
        // In batches: drop() reuses the work buffer, so file i is read again for the next batch.
        for (unsigned skip = 0, k = 1; k != 0; skip += k) {
            std::array<Mark, 8> m;
            unsigned seen = 0;
            std::size_t n;
            k = 0;
            if (!load(i, work, n)) break;
            walk(work.first(n), [&](const Rec& r) {
                if (!r.ok || r.src >= kMaxFiles || r.src == i || seen++ < skip) return true;
                m[k++] = {r.key, r.gen, r.src};
                return k < m.size();
            });
            for (unsigned j = 0; j < k; ++j) {
                if (!(d.mask >> m[j].src & 1)) continue;
                const Err e = drop(m[j].src, m[j].key, m[j].gen, work);
                if (e == Err::Ok) ++s.dups;
                else if (e != Err::NotFound) s.err = e;
            }
        }
    }
    if (s.err != Err::Ok) settled_ = false;
    return s;
}

namespace {
// The two smallest files that fit one (a < 0: no such pair).
void merge_pair(const std::uint32_t mask, const std::array<std::uint16_t, kMaxFiles>& size, int& a, int& b) {
    a = b = -1;
    for (unsigned i = 0; i < kMaxFiles; ++i) {
        if (!(mask >> i & 1)) continue;
        for (unsigned j = i + 1; j < kMaxFiles; ++j) {
            if (!(mask >> j & 1) || size[i] + size[j] > kFileMax) continue;
            if (a < 0 || size[i] + size[j] < size[a] + size[b]) {
                a = int(i);
                b = int(j);
            }
        }
    }
}
}  // namespace

Err Store::merge_one(std::span<std::uint8_t> work) {
    const Dir d = scan();
    int a, b;
    merge_pair(d.mask, d.size, a, b);
    if (a < 0) return Err::NotFound;
    std::size_t na, nb;
    if (!load(unsigned(a), work, na)) return Err::Flash;
    na = tidy(work, na);
    if (!load(unsigned(b), work.subspan(na), nb)) return Err::Flash;
    nb = tidy(work.subspan(na), nb);
    walk(work.subspan(na, nb), [&](const Rec& r) {
        if (!r.recovered) restamp(&work[na + r.off], r.size, std::uint8_t(b));
        return true;
    });
    if (const Err e = commit(unsigned(a), work.first(na + nb)); e != Err::Ok) return e;
    if (const Err e = commit(unsigned(b), {}); e != Err::Ok) {
        settled_ = false;   // two copies now
        return e;
    }
    return Err::Ok;
}

Err Store::repair(unsigned i, std::span<std::uint8_t> work) {
    std::size_t n;
    if (!load(i, work, n)) return Err::NotFound;
    unsigned bad = 0, rec = 0;
    walk(work.first(n), [&](const Rec& r) { rec += r.ok && r.recovered; return true; }, &bad);
    if (bad == 0 && rec == 0) return Err::NotFound;
    std::array<std::uint8_t, (kFileMax / kOverhead + 7) / 8> lost{};   // per recovered record: another copy wins
    for (unsigned k = 0; k < rec; ++k) {
        Rec r{};
        if (!load(i, work, n) || !nth_recovered(work.first(n), k, r)) return Err::Flash;
        if (shadowed(r.key, i, r.off, work)) lost[k >> 3] = std::uint8_t(lost[k >> 3] | 1u << (k & 7));
    }
    if (!load(i, work, n)) return Err::Flash;
    std::size_t w = 0;
    unsigned k = 0;
    walk(work.first(n), [&](const Rec& r) {
        if (!r.ok) return true;
        if (r.recovered && (lost[k >> 3] >> (k++ & 7) & 1)) return true;
        std::memmove(&work[w], &work[r.off], r.size);
        if (work[w + 5] != kNoSrc) restamp(&work[w], r.size, kNoSrc);
        w += r.size;
        return true;
    });
    return commit(i, work.first(w));
}

Scrub Store::scrub(std::span<std::uint8_t> work) {
    Scrub s = settle(work);
    if (s.err != Err::Ok) return s;
    const Dir d = scan();
    for (unsigned i = 0; i < kMaxFiles; ++i) {
        if (!(d.mask >> i & 1)) continue;
        begin();
        const Err e = repair(i, work);
        if (e == Err::NotFound) continue;
        if ((s.err = e) != Err::Ok) return s;
        end();
        ++s.repaired;
    }
    for (;;) {
        begin();
        const Err e = merge_one(work);
        if (e == Err::NotFound) return s;
        if ((s.err = e) != Err::Ok) return s;
        end();
        ++s.merged;
    }
}

// ---- stepped mode ----------------------------------------------------------------------------------------------------------------

void Store::abandon() {
    if (plan_.op != kNone) fs_.flight_abort();
    plan_ = {};
    owed_put_ = false;
    acc_ = {};
}

void Store::call_begin() { begin(); }

void Store::call_end(Err e) {
    const std::uint32_t ms = now() - t0_;
    acc_.erases += fs_.erase_count() - e0_;
    acc_.bytes += fs_.prog_bytes() - b0_;
    if (ms > acc_.ms) acc_.ms = ms;
    if (e == Err::Again) return;
    if (e == Err::Ok && acc_.bytes != 0) {   // the write is done: its totals, and its slowest call as its time
        last_ = acc_;
        if (g_slowest.tag == nullptr || last_.ms > g_slowest.cost.ms) g_slowest = {last_, tag_};
        if (g_saved) g_saved(tag_, last_);
    }
    acc_ = {};
}

std::size_t Store::image(std::span<const std::uint8_t> data, std::span<std::uint8_t> work) const {
    const Plan& p = plan_;
    std::size_t n = 0;
    if (p.op != kPut || p.base) {
        if (!load(p.file, work, n)) return kNoImage;
        if (p.len != 0) {
            if (std::size_t(p.off) + p.len > n) return kNoImage;
            n = cut(work, n, p.off, p.len);
        }
        n = tidy(work, n);
    }
    if (p.op == kPut) {
        const std::size_t f = frame(work.subspan(n), p.key, p.gen, p.src, data);
        if (f == 0) return kNoImage;
        n += f;
    } else if (p.op == kMerge) {   // merge_one's image: a's records, then b's marked with b as their source
        std::size_t nb;
        if (!load(p.other, work.subspan(n), nb)) return kNoImage;
        nb = tidy(work.subspan(n), nb);
        walk(work.subspan(n, nb), [&](const Rec& r) {
            if (!r.recovered) restamp(&work[n + r.off], r.size, p.other);
            return true;
        });
        n += nb;
    }
    return n;
}

Err Store::fly(std::span<const std::uint8_t> data, std::span<std::uint8_t> work) {
    const std::size_t n = image(data, work);
    if (n == kNoImage) {
        abandon();
        return Err::Flash;
    }
    if (n == 0) {   // the file goes: one commit, nothing in flight
        const Err e = unlink(plan_.file);
        if (e != Err::Ok) plan_ = {};
        return e;
    }
    char p[fs::kPathMax];
    path(plan_.file, p);
    fs::Err e = fs::Err::Ok;
    if (!fs_.in_flight()) e = fs_.mkdir(dir_);
    if (e == fs::Err::Ok) e = fs_.flight(p, work.first(n));
    if (e == fs::Err::Again) return Err::Again;
    if (e != fs::Err::Ok) {
        fs_.flight_abort();
        plan_ = {};
    }
    return e == fs::Err::Ok ? Err::Ok : e == fs::Err::NoSpace ? Err::Full : Err::Flash;
}

Err Store::put_stepped(std::uint16_t key, std::span<const std::uint8_t> data, std::span<std::uint8_t> work) {
    if (plan_.op != kNone && !fs_.in_flight()) plan_ = {};   // its flight was dropped: planned again from the files
    if (plan_.op == kPut && plan_.key == key) {
        if (const Err e = fly(data, work); e != Err::Ok) return e;
        const bool move = plan_.move;
        plan_ = {};
        if (!move) return Err::Ok;
        settled_ = false;   // the old copy goes before this put answers Ok
        owed_put_ = true;
        owed_key_ = key;
    } else if (plan_.op == kMerge) {
        if (const Err e = fly({}, work); e != Err::Ok) return e;
        const std::uint8_t b = plan_.other;
        plan_ = {};
        if (const Err e = unlink(b); e != Err::Ok) {
            settled_ = false;   // two copies now
            return e;
        }
    } else if (plan_.op != kNone && !(plan_.op == kDrop && plan_.settle)) {
        abandon();   // another write's plan, given up by its caller: the files stay as they were
    }
    if (!settled_) {
        const Err e = settle_stepped(work);
        if (e == Err::Again) return e;
        if (owed_put_ && owed_key_ == key) {   // this put's move: done (a settle that failed leaves the copy to the next one)
            owed_put_ = false;
            return Err::Ok;
        }
        owed_put_ = false;
    }
    // Planned afresh, put()'s rules; the flight's first call (its open) never finishes it, so Again or a failure comes back.
    const std::size_t rec = kOverhead + data.size();
    const Dir d = scan();
    const Hit h = find(key, d, work);
    const bool grows = h.file < 0 || rec > h.len;
    if (grows && !floor_ok()) return Err::Floor;
    if (h.file >= 0 && h.n - h.len + rec <= kFileMax) {
        plan_ = {kPut, std::uint8_t(h.file), 0, std::uint8_t(h.gen + 1), kNoSrc, true, false, false, false, key, std::uint16_t(h.off),
                 std::uint16_t(h.len)};
        return fly(data, work);
    }
    int dst = -1;
    for (unsigned i = 0; i < kMaxFiles; ++i) {
        if (!(d.mask >> i & 1) || int(i) == h.file || d.size[i] + rec > kFileMax) continue;
        if (dst < 0 || d.size[i] > d.size[dst]) dst = int(i);
    }
    for (unsigned i = 0; i < kMaxFiles && dst < 0; ++i)
        if (!(d.mask >> i & 1)) dst = int(i);
    if (dst >= 0) {
        plan_ = {kPut, std::uint8_t(dst), 0, std::uint8_t(h.file >= 0 ? h.gen + 1 : 0), h.file >= 0 ? std::uint8_t(h.file) : kNoSrc,
                 (d.mask >> dst & 1) != 0, h.file >= 0, false, false, key, 0, 0};
        return fly(data, work);
    }
    int a, b;   // every name taken: two files merged first (it frees a name), then planned again
    merge_pair(d.mask, d.size, a, b);
    if (a < 0) return Err::Full;
    plan_ = {kMerge, std::uint8_t(a), std::uint8_t(b), 0, 0, false, false, false, false, 0, 0, 0};
    return fly({}, work);
}

Err Store::remove_stepped(std::uint16_t key, std::span<std::uint8_t> work) {
    bool any = plan_.op == kDrop && !plan_.settle && plan_.key == key && plan_.any;
    if (plan_.op != kNone && !fs_.in_flight()) plan_ = {};
    if (plan_.op == kDrop && !plan_.settle && plan_.key == key) {
        if (const Err e = fly({}, work); e != Err::Ok) return e;
        plan_ = {};
        any = true;
    } else if (plan_.op != kNone) {
        // Another write is planned: a key that is not here is answered without touching it (a caller probing keys before the one
        // it writes); one that is means the caller went another way: its plan goes.
        if (find(key, scan(), work).file < 0) return Err::NotFound;
        abandon();
    }
    for (;;) {   // every copy, as remove()
        const Dir d = scan();
        const Hit h = find(key, d, work);
        if (h.file < 0) return any ? Err::Ok : Err::NotFound;
        plan_ = {kDrop, std::uint8_t(h.file), 0, 0, 0, false, false, false, any, key, std::uint16_t(h.off), std::uint16_t(h.len)};
        if (const Err e = fly({}, work); e != Err::Ok) return e;
        plan_ = {};   // the file emptied: gone in one commit
        any = true;
    }
}

Err Store::settle_stepped(std::span<std::uint8_t> work) {
    if (plan_.op == kDrop && plan_.settle) {
        if (const Err e = fly({}, work); e != Err::Ok) return e;
        plan_ = {};
    }
    // settle()'s rule, one copy at a time: a record marked with its source file, whose source still holds the key at a gen not newer.
    // No .tmp cleaning here: the boot's settle() does it.
    const Dir d = scan();
    for (unsigned i = 0; i < kMaxFiles; ++i) {
        if (!(d.mask >> i & 1)) continue;
        for (unsigned skip = 0;; ++skip) {
            std::uint16_t key = 0;
            std::uint8_t gen = 0, src = kNoSrc;
            unsigned seen = 0;
            std::size_t n;
            if (!load(i, work, n)) break;
            walk(work.first(n), [&](const Rec& r) {
                if (!r.ok || r.src >= kMaxFiles || r.src == i || seen++ < skip) return true;
                key = r.key; gen = r.gen; src = r.src;
                return false;
            });
            if (src == kNoSrc) break;
            if (!(d.mask >> src & 1) || !load(src, work, n)) continue;
            Rec hit{};
            bool found = false;
            walk(work.first(n), [&](const Rec& r) {
                if (!r.ok || r.key != key || newer(r.gen, gen)) return true;
                hit = r;
                found = true;
                return false;
            });
            if (!found) continue;
            plan_ = {kDrop, src, 0, 0, 0, false, false, true, false, key, std::uint16_t(hit.off), std::uint16_t(hit.size)};
            if (const Err e = fly({}, work); e != Err::Ok) {
                if (e != Err::Again) settled_ = false;
                return e;
            }
            plan_ = {};
        }
    }
    settled_ = true;
    return Err::Ok;
}

std::uint32_t Store::blocks() const {
    const Dir d = scan();
    std::uint32_t n = 0;
    for (unsigned i = 0; i < kMaxFiles; ++i) n += (d.mask >> i & 1) && d.size[i] > fs::kInlineMax;
    return n;
}

}  // namespace k2::packstore
