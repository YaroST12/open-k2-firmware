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
Call g_call = nullptr;
Slowest g_slowest;

std::uint32_t now() { return g_clock ? g_clock() : 0; }
std::uint16_t le16(const std::uint8_t* p) { std::uint16_t v; __builtin_memcpy(&v, p, 2); return v; }
void put16(std::uint8_t* p, std::uint16_t v) { __builtin_memcpy(p, &v, 2); }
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

// Walks the records of a file image. A header that runs past the image skips the run of 0xFF it starts (erased flash; one `bad`
// per run, the records after it are recovered ones), or else ends the walk (counted in `bad`).
struct Cursor {
    std::span<const std::uint8_t> img;
    unsigned* bad;
    std::size_t off = 0;
    bool skipped = false;

    // The next record into r; false at the end. One copy: every walk() instantiation loops on it.
    [[gnu::noinline]] bool next(Rec& r) {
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
            r = Rec{off, kOverhead + len, le16(p), p[4], p[5], crc_of(p, len) == le16(p + kHeader + len), skipped || p[5] == kRecovered,
                    {p + kHeader, len}};
            if (!r.ok && bad) ++*bad;
            off += r.size;   // the caller may rewrite this record (tidy), never past it
            return true;
        }
        if (off < img.size() && bad) ++*bad;
        return false;
    }
};

// v(rec) returns false to stop.
template <class V>
void walk(std::span<const std::uint8_t> img, V&& v, unsigned* bad = nullptr) {
    Cursor c{img, bad};
    for (Rec r{}; c.next(r);)
        if (!v(r)) return;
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
void set_hooks(Clock c, Saved s, Call call) {
    g_clock = c;
    g_saved = s;
    g_call = call;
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

Err Store::commit(unsigned i, std::span<const std::uint8_t> bytes) {
    if (bytes.empty()) return unlink(i);
    char p[fs::kPathMax];
    path(i, p);
    fs::Err e = fs_.mkdir(dir_);
    if (e == fs::Err::Ok) e = fs_.write_file(p, bytes);
    return e == fs::Err::Ok ? Err::Ok : e == fs::Err::NoSpace ? Err::Full : Err::Flash;
}

Err Store::unlink(unsigned i) {
    char p[fs::kPathMax];
    path(i, p);
    const fs::Err e = fs_.remove(p);
    return e == fs::Err::Ok || e == fs::Err::NotFound ? Err::Ok : Err::Flash;
}

bool Store::floor_ok() { return fs_.keeps_floor(floor_); }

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

// ---- writes ------------------------------------------------------------------------------------------------------------------------
// One engine for whole and stepped writes: a write is a Plan (the file written, the record cut from it or framed into it, the file
// merged into it) whose image is made from the files and the caller's data (image()) and written by fly(): in one commit while
// stepped mode is off, else one flash step a call (fs::Fs::flight). put(), remove(), settle() and scrub()'s merges are plans in a row;
// stepped, each call goes on with the plan under way.

void Store::abandon() {
    if (plan_.op != kNone) fs_.flight_abort();
    plan_ = {};
    owed_put_ = false;
    acc_ = {};
}

void Store::call_begin() {
    if (g_call) g_call(Edge::Begin);
    t0_ = now();
    e0_ = fs_.erase_count();
    b0_ = fs_.prog_bytes();
}

// A write's cost: its calls summed (ms: its slowest call), told once it is done.
void Store::call_end(Err e) {
    const std::uint32_t ms = now() - t0_;
    acc_.erases += fs_.erase_count() - e0_;
    acc_.bytes += fs_.prog_bytes() - b0_;
    if (ms > acc_.ms) acc_.ms = ms;
    if (g_call) g_call(e == Err::Again ? Edge::Step : Edge::Done);
    if (e == Err::Again) return;
    if (e == Err::Ok && acc_.bytes != 0) {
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

// plan_ written: Ok (the plan kept for its caller), Again (stepped: the next call goes on), or an error (the plan dropped).
Err Store::fly(std::span<const std::uint8_t> data, std::span<std::uint8_t> work) {
    const std::size_t n = image(data, work);
    Err e;
    if (n == kNoImage) {
        e = Err::Flash;
    } else if (n == 0) {   // the file goes: one commit, nothing in flight
        e = unlink(plan_.file);
    } else if (!stepped_) {
        e = commit(plan_.file, work.first(n));
    } else {
        e = step(work.first(n));
        if (e == Err::Again) return e;
    }
    if (e != Err::Ok) {
        if (stepped_) fs_.flight_abort();
        plan_ = {};
    }
    return e;
}

// One flash step of plan_'s file (its image in img). Apart from fly(): the whole writes' stack holds no flight frame.
[[gnu::noinline]] Err Store::step(std::span<const std::uint8_t> img) {
    char p[fs::kPathMax];
    path(plan_.file, p);
    fs::Err e = fs::Err::Ok;
    if (!fs_.in_flight()) e = fs_.mkdir(dir_);
    if (e == fs::Err::Ok) e = fs_.flight(p, img);
    return e == fs::Err::Ok ? Err::Ok : e == fs::Err::Again ? Err::Again : e == fs::Err::NoSpace ? Err::Full : Err::Flash;
}

// The next copy a move left (settle()'s rule): a record marked with its source file, whose source still holds the key at a gen not
// newer. Planned as its drop; false when there is none.
[[gnu::noinline]] bool Store::settle_plan(std::span<std::uint8_t> work) {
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
            return true;
        }
    }
    return false;
}

// Drops every copy a move left, the one under way first (plan_ is none or a settle drop). An error leaves settled_ false: the next
// write settles again.
Err Store::settle_run(std::span<std::uint8_t> work, unsigned& dups) {
    for (;;) {
        if (plan_.op == kNone && !settle_plan(work)) {
            settled_ = true;
            return Err::Ok;
        }
        const Err e = fly({}, work);
        if (e != Err::Ok) return e;
        plan_ = {};
        ++dups;
    }
}

bool Store::merge_plan(const Dir& d) {
    int a, b;
    merge_pair(d.mask, d.size, a, b);
    if (a < 0) return false;
    plan_ = {kMerge, std::uint8_t(a), std::uint8_t(b), 0, 0, false, false, false, false, 0, 0, 0};
    return true;
}

Err Store::merged() {   // a merge written: the file merged in goes
    const std::uint8_t b = plan_.other;
    plan_ = {};
    const Err e = unlink(b);
    if (e != Err::Ok) settled_ = false;   // two copies now
    return e;
}

// put()'s plan: in place, the file that has the key when the new record fits there; else the fullest other file it fits, else the
// first free name; every name taken: the two smallest files that fit one merged first (it frees a name).
[[gnu::noinline]] Err Store::plan_put(std::uint16_t key, std::size_t rec, std::span<std::uint8_t> work) {
    const Dir d = scan();
    const Hit h = find(key, d, work);
    if ((h.file < 0 || rec > h.len) && !floor_ok()) return Err::Floor;
    if (h.file >= 0 && h.n - h.len + rec <= kFileMax) {
        plan_ = {kPut, std::uint8_t(h.file), 0, std::uint8_t(h.gen + 1), kNoSrc, true, false, false, false, key, std::uint16_t(h.off),
                 std::uint16_t(h.len)};
        return Err::Ok;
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
        return Err::Ok;
    }
    return merge_plan(d) ? Err::Ok : Err::Full;
}

Err Store::put(std::uint16_t key, std::span<const std::uint8_t> data, std::span<std::uint8_t> work) {
    if (data.size() > kMaxData || work.size() < kWork) return Err::TooBig;
    if (!stepped_ && plan_.op != kNone) abandon();   // a stepped write left under way: a whole write starts from the files
    call_begin();
    const Err e = put_once(key, data, work);
    call_end(e);
    return e;
}

Err Store::put_once(std::uint16_t key, std::span<const std::uint8_t> data, std::span<std::uint8_t> work) {
    if (plan_.op != kNone && !fs_.in_flight()) plan_ = {};   // its flight was dropped: planned again from the files
    if ((plan_.op == kPut && plan_.key != key) || (plan_.op == kDrop && !plan_.settle))
        abandon();   // another write's plan, given up by its caller: the files stay as they were
    for (;;) {
        if (!settled_ && (plan_.op == kNone || plan_.op == kDrop)) {
            unsigned dups = 0;
            const Err s = settle_run(work, dups);
            if (s == Err::Again) return s;
            // This put's move is done with its old copy. A failed drop leaves two copies (reads may take the old one) until the
            // next write settles them: a whole put says so; a stepped one answers Ok (its caller would only write it again).
            if (owed_put_) {
                owed_put_ = false;
                if (owed_key_ == key) return stepped_ ? Err::Ok : s;
            }
        }
        if (plan_.op == kNone)
            if (const Err e = plan_put(key, kOverhead + data.size(), work); e != Err::Ok) return e;
        if (const Err e = fly(plan_.op == kPut ? data : std::span<const std::uint8_t>{}, work); e != Err::Ok) return e;
        if (plan_.op == kMerge) {
            if (const Err e = merged(); e != Err::Ok) return e;
            continue;
        }
        const bool move = plan_.move;
        plan_ = {};
        if (!move) return Err::Ok;
        settled_ = false;   // the old copy goes before this put answers Ok
        owed_put_ = true;
        owed_key_ = key;
    }
}

Err Store::remove(std::uint16_t key, std::span<std::uint8_t> work) {
    if (!stepped_ && plan_.op != kNone) abandon();
    call_begin();
    if (!stepped_ && !settled_) {   // a whole remove settles first (a failed drop: the next write tries again)
        unsigned dups = 0;
        settle_run(work, dups);
    }
    const Err e = remove_once(key, work);
    call_end(e);
    return e;
}

Err Store::remove_once(std::uint16_t key, std::span<std::uint8_t> work) {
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
    for (;;) {   // every copy: a recovered one that lost to the removed record would come back
        const Dir d = scan();
        const Hit h = find(key, d, work);
        if (h.file < 0) return any ? Err::Ok : Err::NotFound;
        plan_ = {kDrop, std::uint8_t(h.file), 0, 0, 0, false, false, false, any, key, std::uint16_t(h.off), std::uint16_t(h.len)};
        if (const Err e = fly({}, work); e != Err::Ok) return e;
        plan_ = {};
        any = true;
    }
}

Err Store::add_file(std::span<const std::uint8_t> image) {
    if (image.empty() || image.size() > kFileMax) return Err::TooBig;
    const Dir d = scan();
    for (unsigned i = 0; i < kMaxFiles; ++i) {
        if (d.mask >> i & 1) continue;
        call_begin();
        const Err e = commit(i, image);
        call_end(e);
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
    fs_.list(dir_, [&](const fs::Info& i) {
        const std::size_t l = std::strlen(i.name);
        s.tmps += !i.dir && l > 4 && std::memcmp(i.name + l - 4, ".tmp", 4) == 0;
        return true;
    });
    if (s.tmps) fs_.clean_tmp(dir_);
    if (plan_.op != kNone) abandon();   // a whole settle: a stepped write left under way starts again from the files
    settled_ = false;                   // until every copy is dropped: a failed drop leaves it to the next write
    s.err = settle_run(work, s.dups);
    return s;
}

Err Store::merge_one(std::span<std::uint8_t> work) {
    if (!merge_plan(scan())) return Err::NotFound;
    if (const Err e = fly({}, work); e != Err::Ok) return e;
    return merged();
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
        call_begin();
        const Err e = repair(i, work);
        call_end(e);
        if (e == Err::NotFound) continue;
        if ((s.err = e) != Err::Ok) return s;
        ++s.repaired;
    }
    for (;;) {
        call_begin();
        const Err e = merge_one(work);
        call_end(e);
        if (e == Err::NotFound) return s;
        if ((s.err = e) != Err::Ok) return s;
        ++s.merged;
    }
}

std::uint32_t Store::blocks() const {
    const Dir d = scan();
    std::uint32_t n = 0;
    for (unsigned i = 0; i < kMaxFiles; ++i) n += (d.mask >> i & 1) && d.size[i] > fs::kInlineMax;
    return n;
}

}  // namespace k2::packstore
