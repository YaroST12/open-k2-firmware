// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger-test journal's stage, see k2/chargertest/journal_stage.hpp.
#include "k2/chargertest/journal_stage.hpp"

#include <array>
#include <bit>
#include <cstring>

#include "k2/core/scratch.hpp"
#include "k2/core/strpack.hpp"

namespace k2::charger_journal {

static_assert(Staging::kMaxImage <= scratch::kSize, "a staged file image (drain, diff) is built in the scratch arena");

namespace {
// k2-plain-begin: fs paths
constexpr const char* const kPaths[kStageFiles] = {"/jr/h.rec",  "/jr/pd.sec", "/jr/pps.sec", "/jr/qc.sec", "/jr/oem.sec", "/jr/ext.sec",
                                                   "/jr/ph.rec", "/jr/rs.rec", "/jr/mt.rec",  "/jr/at.rec", "/jr/fin.rec"};
// k2-plain-end
constexpr const char* kStageDir = "/jr";   // k2-plain: fs path
constexpr std::size_t kGap = 4;            // equal bytes between two changes that cost less than a run's own header

std::uint16_t get16(const std::uint8_t* p) { return std::uint16_t(p[0] | p[1] << 8); }
std::uint32_t get32(const std::uint8_t* p) { return std::uint32_t(get16(p)) | std::uint32_t(get16(p + 2)) << 16; }
constexpr std::uint16_t bit(std::size_t f) { return std::uint16_t(1u << f); }

struct Run {
    std::uint16_t off, len;
};
struct Runs {
    const Run* runs;
    std::size_t n;
    const std::uint8_t* img;   // the new file: each run's bytes
};
// The patch body, streamed: per run its offset, its length, its bytes and a pad byte when odd.
void fill_runs(void* c, std::size_t off, std::span<std::uint8_t> out) {
    const Runs& x = *static_cast<const Runs*>(c);
    std::size_t at = 0;
    for (std::size_t r = 0; r < x.n; ++r) {
        const Run& run = x.runs[r];
        const std::size_t len = 4 + ringlog::pad2(run.len);
        for (std::size_t k = 0; k < out.size(); ++k) {
            const std::size_t s = off + k;
            if (s < at || s >= at + len) continue;
            const std::size_t i = s - at;
            out[k] = i == 0 ? std::uint8_t(run.off) : i == 1 ? std::uint8_t(run.off >> 8) : i == 2 ? std::uint8_t(run.len)
                   : i == 3 ? std::uint8_t(run.len >> 8) : i - 4 < run.len ? x.img[run.off + i - 4] : std::uint8_t(0xFF);
        }
        at += len;
    }
}
}  // namespace

const char* stage_path(std::size_t file) { return file < kStageFiles ? kPaths[file] : ""; }

int stage_file(const char* path) {
    for (std::size_t f = 0; f < kStageFiles; ++f)
        if (!std::strcmp(kPaths[f], path)) return int(f);
    return -1;
}

Staging::Open Staging::open() {
    Open o;
    from_seq_ = 0; undrained_ = 0; records_ = 0; bytes_ = 0; run_ = 0; drained_ = 0; overflowed_ = false; armed_ = false;
    last_err_ = fs::Err::Ok; peak_ = 0;
    if (!ring_.scanned()) { mode_ = Mode::Off; return o; }
    ring_.each([&](const ringlog::Record& r) {
        if (!ring_.intact(r)) return true;
        if (r.type == kRecDrained) {
            from_seq_ = r.seq + 1; undrained_ = 0; records_ = 0; bytes_ = 0; armed_ = false; peak_ = 0;
        } else if (r.type == kRecRun && r.len == 4) {
            run_ = get32(r.data); armed_ = true; ++records_; bytes_ += ringlog::record_bytes(r.len);
        } else if ((r.type == kRecFile || r.type == kRecPatch) && r.len >= 2 && r.data[0] < kStageFiles) {
            undrained_ |= bit(r.data[0]); ++records_; bytes_ += ringlog::record_bytes(r.len);
            const std::size_t size = r.type == kRecFile ? r.len - 2u : r.len >= 4 ? std::size_t(r.data[2] | r.data[3] << 8) : 0u;
            if (size > peak_) peak_ = std::uint16_t(size);
        }
        return true;
    }, false);
    for (unsigned i = 0; i < ring_.sectors(); ++i) o.foreign += ring_.state(i) == ringlog::Sec::Dirty;
    mode_ = undrained_ || armed_ ? Mode::Staging : clean() ? Mode::Ready : Mode::Spent;
    o.records = records_; o.bytes = bytes_; o.run = run_; o.files = unsigned(std::popcount(unsigned(undrained_)));
    return o;
}

bool Staging::clean() const { return ring_.scanned() && ring_.blank() == ring_.sectors(); }

bool Staging::start(std::uint32_t run_id) {
    const std::uint8_t p[4] = {std::uint8_t(run_id), std::uint8_t(run_id >> 8), std::uint8_t(run_id >> 16), std::uint8_t(run_id >> 24)};
    run_ = run_id; records_ = 0; bytes_ = 0; drained_ = 0; overflowed_ = false; last_err_ = fs::Err::Ok; peak_ = 0;
    if (!append(kRecRun, p, {})) { mode_ = clean() ? Mode::Ready : Mode::Spent; return false; }
    ++records_; bytes_ += ringlog::record_bytes(4);
    mode_ = Mode::Staging; armed_ = true;
    return true;
}

bool Staging::begin(std::uint32_t run_id) {
    if (mode_ == Mode::Off) return false;
    if (clean()) return start(run_id);
    if (mode_ == Mode::Staging) void_records();   // a run the drain did not get to: superseded by this one's arm
    overflowed_ = false;
    return false;
}

bool Staging::resume(std::uint32_t run_id) {
    if (mode_ == Mode::Staging) return true;
    return mode_ == Mode::Ready && clean() && start(run_id);
}

void Staging::void_records() {
    if (!mark())
        while (const std::uint32_t a = ring_.tail()) ring_.erase(a);   // no Drained: the live sectors go (a failed one is dirty, not read)
    undrained_ = 0; armed_ = false; mode_ = Mode::Spent;
}

bool Staging::mark() {
    if (!ring_.append(std::uint8_t(kRecDrained), {}, {})) return false;
    from_seq_ = ring_.next_seq();
    undrained_ = 0; armed_ = false; mode_ = Mode::Spent;
    return true;
}

bool Staging::append(std::uint8_t type, std::span<const std::uint8_t> head, std::span<const std::uint8_t> body) {
    return ring_.fits({std::uint32_t(head.size() + body.size()), 0}) && ring_.append(type, head, body);
}

void Staging::noted(int file, std::uint32_t len, std::size_t size) {
    undrained_ |= bit(std::size_t(file));
    if (size > peak_) peak_ = std::uint16_t(size);
    ++records_;
    bytes_ += ringlog::record_bytes(len);
}

bool Staging::stage_file_record(int file, bool removed, std::span<const std::uint8_t> data) {
    const std::uint8_t h[2] = {std::uint8_t(file), std::uint8_t(removed ? 1 : 0)};
    if (data.size() > kMaxImage || !append(std::uint8_t(kRecFile), h, data)) return false;
    noted(file, std::uint32_t(2 + data.size()), data.size());
    return true;
}

// No room (or a failed program): everything staged goes to the volume now, the ring is marked, the rest of the run writes to the
// volume. One long call; low() drains ahead of it (room for the largest file staged), so only a file that grew past that lands
// here; overflowed() tells the caller to say so. False: a file did not reach the volume (the arena is taken, a write failed):
// nothing is voided, the caller's write fails (the journal stops, logged) and the records drain at idle after the run.
bool Staging::overflow() {
    overflowed_ = true;
    for (unsigned k = 0; k < 2 * kStageFiles + 8; ++k) {
        const Step s = drain_one();
        if (s == Step::Drained) continue;
        if (s == Step::Busy) last_err_ = fs::Err::Again;
        if (s != Step::Idle) return false;   // a file is not on the volume yet: the records stay, this write fails
        void_records();
        return true;
    }
    last_err_ = fs::Err::Again;
    return false;
}

Staging::View Staging::view(int file, std::uint32_t off, std::span<std::uint8_t> out) {
    View v;
    const char* path = kPaths[file];
    const auto copy = [&](const std::uint8_t* src, std::size_t src_off, std::size_t n) {   // src[0..n) holds file bytes src_off..
        for (std::size_t k = 0; k < n; ++k) {
            const std::size_t at = src_off + k;
            if (at >= off && at - off < out.size()) out[at - off] = src[k];
        }
    };
    const auto volume = [&] {
        std::size_t n = 0;
        if (fs_.size_of(path, n) != fs::Err::Ok) { v = {}; return; }
        v.exists = true; v.size = n;
        if (off < n && !out.empty()) {
            const std::size_t want = std::min<std::size_t>(out.size(), n - off);
            std::size_t got = 0;
            if (fs_.read_at(path, off, out.first(want), got) != fs::Err::Ok || got != want) last_err_ = fs::Err::Corrupt;
        }
    };
    if (!(undrained_ & bit(std::size_t(file)))) { volume(); return v; }   // nothing staged the volume does not have
    bool have = false;
    ring_.each([&](const ringlog::Record& r) {
        if (r.seq < from_seq_ || r.len < 2 || r.data[0] != file || (r.type != kRecFile && r.type != kRecPatch) || !ring_.intact(r))
            return true;
        if (r.type == kRecFile) {
            have = true;
            if (r.data[1] & 1) { v = {}; return true; }
            v.exists = true; v.size = r.len - 2u;
            copy(r.data + 2, 0, v.size);
            return true;
        }
        if (r.len < 4) return true;
        if (!have) { volume(); have = true; }
        if (!v.exists || v.size != get16(r.data + 2)) return true;   // a patch of another file than the one here: not applied
        std::size_t pos = 4;
        for (unsigned k = 0; k < r.data[1] && pos + 4 <= r.len; ++k) {
            const std::uint16_t o = get16(r.data + pos), l = get16(r.data + pos + 2);
            if (pos + 4 + l > r.len || std::size_t(o) + l > v.size) break;
            copy(r.data + pos + 4, o, l);
            pos += 4 + ringlog::pad2(l);
        }
        return true;
    }, false);
    if (!have) volume();
    return v;
}

fs::Err Staging::read_at(const char* path, std::uint32_t off, std::span<std::uint8_t> out, std::size_t& n) {
    n = 0;
    const int f = stage_file(path);
    if (f < 0 || mode_ == Mode::Off) return fs_.read_at(path, off, out, n);
    const View v = view(f, off, out);
    if (!v.exists) return fs::Err::NotFound;
    n = off < v.size ? std::min<std::size_t>(out.size(), v.size - off) : 0;
    return fs::Err::Ok;
}

fs::Err Staging::read_file(const char* path, std::span<std::uint8_t> out, std::size_t& n) {
    n = 0;
    const int f = stage_file(path);
    if (f < 0 || mode_ == Mode::Off) return fs_.read_file(path, out, n);
    const View v = view(f, 0, out);
    if (!v.exists) return fs::Err::NotFound;
    if (v.size > out.size()) return fs::Err::TooBig;
    n = v.size;
    return fs::Err::Ok;
}

fs::Err Staging::size_of(const char* path, std::size_t& n) {
    n = 0;
    const int f = stage_file(path);
    if (f < 0 || mode_ == Mode::Off) return fs_.size_of(path, n);
    const View v = view(f, 0, {});
    if (!v.exists) return fs::Err::NotFound;
    n = v.size;
    return fs::Err::Ok;
}

bool Staging::exists(const char* path) {
    const int f = stage_file(path);
    if (f < 0 || mode_ == Mode::Off) return fs_.exists(path);
    return view(f, 0, {}).exists;
}

fs::Err Staging::mkdir(const char* dir) { return staging() ? fs::Err::Ok : fs_.mkdir(dir); }

fs::Err Staging::remove(const char* path) {
    const int f = stage_file(path);
    if (!staging() || f < 0) return fs_.remove(path);
    if (!view(f, 0, {}).exists) return fs::Err::NotFound;
    if (stage_file_record(f, true, {})) return fs::Err::Ok;
    if (!overflow()) return last_err_;
    return fs_.remove(path);
}

fs::Err Staging::write(const char* path, std::span<const std::uint8_t> data) {
    const int f = stage_file(path);
    if (!staging() || f < 0) return fs_.write_file(path, data);
    if (stage_file_record(f, false, data)) return fs::Err::Ok;
    if (!overflow()) return last_err_;
    if (const fs::Err m = fs_.mkdir(kStageDir); m != fs::Err::Ok) return m;
    return fs_.write_file(path, data);
}

// The new file in the scratch arena over the merged old one: the changed ranges become one Patch record (all of them: the section's
// CRC changes with its rows, so a cut must never leave one without the other), or a whole File when that is smaller.
Staging::Diff Staging::stage_diff(int f, std::size_t total, fs::Fs::Fill fill, void* ctx) {
    if (scratch::held()) return Diff::NoArena;
    const scratch::Lease lease(K2_P("cjrn.stage"));
    std::uint8_t* img = scratch::arena();
    const View old = view(f, 0, {img, total});
    std::array<Run, kMaxRuns> runs;
    std::size_t n = 0;
    bool whole = !old.exists || old.size != total;
    std::array<std::uint8_t, ringlog::Ring::kFillChunk> chunk;
    for (std::size_t off = 0; off < total; off += chunk.size()) {
        const std::size_t c = std::min<std::size_t>(chunk.size(), total - off);
        fill(ctx, off, {chunk.data(), c});
        for (std::size_t k = 0; k < c; ++k) {
            const std::size_t pos = off + k;
            if (chunk[k] == img[pos]) continue;
            img[pos] = chunk[k];
            if (whole) continue;
            if (n && pos <= std::size_t(runs[n - 1].off) + runs[n - 1].len + kGap) runs[n - 1].len = std::uint16_t(pos + 1 - runs[n - 1].off);
            else if (n < kMaxRuns) runs[n++] = {std::uint16_t(pos), 1};
            else whole = true;
        }
    }
    if (!whole && n == 0) return Diff::Done;   // the same bytes: nothing to stage
    std::size_t body = 0;
    for (std::size_t k = 0; k < n; ++k) body += 4 + ringlog::pad2(runs[k].len);
    if (!whole && 4 + body < 2 + total) {
        const std::uint8_t h[4] = {std::uint8_t(f), std::uint8_t(n), std::uint8_t(total), std::uint8_t(total >> 8)};
        Runs r{runs.data(), n, img};
        if (!ring_.fits({std::uint32_t(4 + body), 0}) || !ring_.append_fill(std::uint8_t(kRecPatch), h, body, fill_runs, &r))
            return Diff::NoRoom;
        noted(f, std::uint32_t(4 + body), total);
        return Diff::Done;
    }
    return stage_file_record(f, false, {img, total}) ? Diff::Done : Diff::NoRoom;
}

fs::Err Staging::write_chunks(const char* path, std::size_t total, fs::Fs::Fill fill, void* ctx) {
    const int f = stage_file(path);
    if (!staging() || f < 0) return fs_.write_chunks(path, total, fill, ctx);
    if (total <= kMaxImage) {
        const Diff d = stage_diff(f, total, fill, ctx);
        if (d == Diff::Done) return fs::Err::Ok;
        if (d == Diff::NoArena) {
            const std::uint8_t h[2] = {std::uint8_t(f), 0};
            if (ring_.fits({std::uint32_t(2 + total), 0}) && ring_.append_fill(std::uint8_t(kRecFile), h, total, fill, ctx)) {
                noted(f, std::uint32_t(2 + total), total);
                return fs::Err::Ok;
            }
        }
    }
    if (!overflow()) return last_err_;
    if (const fs::Err m = fs_.mkdir(kStageDir); m != fs::Err::Ok) return m;
    return fs_.write_chunks(path, total, fill, ctx);
}

bool Staging::same_on_volume(const char* path, const std::uint8_t* img, std::size_t size) {
    std::size_t n = 0;
    if (fs_.size_of(path, n) != fs::Err::Ok || n != size) return false;
    std::array<std::uint8_t, 64> b;
    for (std::size_t off = 0; off < size; off += b.size()) {
        const std::size_t want = std::min<std::size_t>(b.size(), size - off);
        std::size_t got = 0;
        if (fs_.read_at(path, std::uint32_t(off), {b.data(), want}, got) != fs::Err::Ok || got != want) return false;
        if (std::memcmp(b.data(), img + off, want) != 0) return false;
    }
    return true;
}

// The next staged file to the volume (the header last), then the files the journal no longer has (after an arm).
Staging::Step Staging::drain_one() {
    int f = -1;
    for (std::size_t k = 1; k <= kStageFiles; ++k)
        if (undrained_ & bit(k % kStageFiles)) { f = int(k % kStageFiles); break; }
    if (f < 0) return armed_ && sweep_one() ? Step::Drained : Step::Idle;
    if (scratch::held()) return Step::Busy;
    const char* path = kPaths[f];
    fs::Err e = fs::Err::Ok;
    {
        const scratch::Lease lease(K2_P("cjrn.drain"));
        std::uint8_t* img = scratch::arena();
        const View v = view(f, 0, {img, kMaxImage});
        if (!v.exists) {
            e = fs_.remove(path);
            if (e == fs::Err::NotFound) e = fs::Err::Ok;
        } else if (v.size > kMaxImage) {
            e = fs::Err::TooBig;
        } else if (!same_on_volume(path, img, v.size)) {
            e = fs_.mkdir(kStageDir);
            if (e == fs::Err::Ok) e = fs_.write_file(path, {img, v.size});
        }
    }
    if (e != fs::Err::Ok) { last_err_ = e; return Step::Failed; }
    undrained_ = std::uint16_t(undrained_ & ~bit(std::size_t(f)));
    ++drained_;
    return Step::Drained;
}

bool Staging::sweep_one() {
    char p[fs::kPathMax];
    bool found = false;
    fs_.list(kStageDir, [&](const fs::Info& i) {
        const std::size_t len = std::strlen(i.name);
        if (i.dir || len + 5 > fs::kPathMax) return true;
        std::memcpy(p, "/jr/", 4);   // k2-plain: fs path
        std::memcpy(p + 4, i.name, len + 1);
        if (stage_file(p) >= 0) return true;
        found = true;
        return false;
    });
    if (!found) { armed_ = false; return false; }
    const fs::Err e = fs_.remove(p);
    if (e != fs::Err::Ok && e != fs::Err::NotFound) { last_err_ = e; armed_ = false; return false; }   // not ours to fail a drain on
    return true;
}

Staging::Step Staging::step(bool erase) {
    if (mode_ == Mode::Off) return Step::Idle;
    if (mode_ == Mode::Staging) {
        const Step s = drain_one();
        if (s == Step::Drained || s == Step::Busy) return s;
        void_records();
        return s == Step::Failed ? Step::Failed : Step::Marked;
    }
    if (!erase) return Step::Idle;
    std::uint32_t a = ring_.tail();
    if (!a) a = ring_.first_dirty();
    if (!a) { mode_ = Mode::Ready; return Step::Idle; }
    ring_.erase(a);   // a failed erase leaves the sector dirty: tried again next time
    if (clean()) mode_ = Mode::Ready;
    return Step::Erased;
}

}  // namespace k2::charger_journal
