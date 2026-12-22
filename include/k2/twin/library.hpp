// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Twin library: up to kCapacity saved device twins, packed into /twin/NN.pk via k2::packstore::Store (keyed by the twin
// number 01..kCapacity, which stays the same through renames), the same pattern as the saved cables (k2/pd/emlib.hpp).
// Pure logic over k2::fs::Fs, host-tested by tests/test_twin_lib.cpp on a RAM disk that can lose power at any operation.
//
// Record format (key = seq 1..kCapacity). All words little endian.
// Version 1:
//     +0  "K2T"      magic
//     +3  version    1
//     +4  seq        equals the number in the file name
//     +5  flags      b0: a Request pair follows the sink PDOs; every other bit must be 0
//     +6  vid, +8 pid, +10 id_hi (ID Header bits 31:23), +12 pd_rev (1 PD 2.0, 2 PD 3.x, 0 not read)
//     +13 num_pdos   0..7
//     +14 name       kNameMax (24) characters, NUL padded (no terminator needed at full length)
//     +38 sink PDOs  num_pdos x u32
//         the Request pair (flag b0): the RDO, then the source PDO it pointed at, 2 x u32
//     end CRC16 CCITT (init 0xFFFF, k2::bbstore::crc16) over every byte before it
// That is 40 bytes at the least, 76 at the most, 52 for a typical phone (three sink PDOs, no Request).
// Version 2 adds the USB data blocks (k2/twin/usbdata.hpp) after the Request pair. It is written only when a block is present,
// so a twin without USB data stays a byte-identical version 1 record, and a version 1 record reads on as it always did.
//     flags b1: a declared block follows: [n_pt, n_svids, n_modes] (counts 0..2, 0..6, 0..2, not all zero), then n_pt x u32
//         product-type VDOs, n_svids x u16 SVIDs, n_modes x (u16 SVID + u32 mode VDO)       3 .. 35 bytes
//     flags b2: an observed block follows (after the declared one): vid u16 (the partner), family u8, tbt u8, flags u8, dp_pin u8,
//         mbps u32, enter_usb u32, tbt_enter u32                                             18 bytes
//     A flag bit above b2 is damage, and so is b1 or b2 in a version 1 record. The largest version 2 record is 76 + 35 + 18 = 129
//     bytes.
// Version 3 adds the PD 3 answers of an inline interrogation, after the observed block, written only when one is present (a twin
// without them stays a byte-identical version 1 or 2 record):
//     flags b3: the Revision data object, u32                                                 4 bytes
//     flags b4: the Sink_Capabilities_Extended block: len u8 (1..24), then len bytes          2 .. 25 bytes
//     flags b5 / b6: the kind preference (k2/twin/twin.hpp KindPref): b5 = it took PPS, b6 = it took a fixed level, when both were
//         offered. No bytes follow: the preference lives in the flag byte alone, so it never changes a record's size. Both bits
//         at once is damage. A record without either bit loads as "no preference".
//     A flag bit above b6 is damage, and so is b3 to b6 in a version 1 or 2 record. A record still never exceeds 129 bytes
//     (kMaxFileBytes, the volume budget): the writer leaves the extended block out, then the Revision, when they would not fit.
//     Only a twin that also carries a full declared and observed block loses them; a phone with three sink PDOs and a Request keeps both (89 bytes).
// Version 4 is version 3 plus how the twin was learned (twin.hpp Method) in bits 5:4 of the pd_rev byte (+12): 1 Identify alone,
//     2 inline sniff, 3 inline interrogation. Written only when a method is set, so an old twin re-saves byte-identical. Any
//     pd_rev bit above b1 in a version 1-3 record, or above b5 in a version 4 one, is damage. No size change.
// Version 5 adds the EPR side of the device, written only when it is present (a twin without it stays a byte-identical version 1-4
//     record, so every record on a K2 loads unchanged and re-saves unchanged):
//     flags b7: the EPR sink PDOs follow, last of all (after the extended block): n u8 (1..kMaxEprPdos), then n x u32, each an
//         EPR fixed level above 20 V or an EPR AVS APDO (twin.hpp epr_pdo_word): positions 8..11 of its EPR_Sink_Capabilities  5 .. 17 bytes
//     flags b5 and b6 together: the kind preference is AVS (in versions 1-4 both bits at once is damage, as before). No bytes.
//     The EPR block outranks the observed USB block, the Revision and the extended block when the record would pass kMaxFileBytes:
//     the writer drops the observed block first (it is re-read by the next sniff), then, as before, the extended block, then the
//     Revision. The EPR block itself always fits: 38 + 28 + 8 + 35 + 17 + 2 = 128.
//     A flag bit above b7 does not exist; b7 in a version 1-4 record is damage. Largest record: 129 bytes, as before.
// A record whose version byte is newer than this build knows is refused, never guessed at (and never overwritten by a
// list or a count). A save or rename replaces the record atomically via packstore: a power cut leaves the old twin or the
// new one. The library uses the shared main-loop scratch arena (k2/core/scratch.hpp) for the packstore work buffer.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

#include "k2/core/bbstore.hpp"
#include "k2/core/fs.hpp"
#include "k2/core/packstore.hpp"
#include "k2/core/scratch.hpp"
#include "k2/pd/emlib.hpp"
#include "k2/pd/usb_link.hpp"
#include "k2/twin/learn.hpp"
#include "k2/twin/twin.hpp"
#include "k2/core/strpack.hpp"

namespace k2::twin {

inline constexpr unsigned kCapacity = 12;
inline constexpr std::uint8_t kVersion1 = 1;
inline constexpr std::uint8_t kVersion2 = 2;
inline constexpr std::uint8_t kVersion3 = 3;
inline constexpr std::uint8_t kVersion4 = 4;
inline constexpr std::uint8_t kVersion5 = 5;
inline constexpr std::uint8_t kVersionMax = kVersion5;   // the newest layout this build reads
inline constexpr std::size_t kOffSeq = 4, kOffFlags = 5, kOffPdRev = 12, kOffNumPdos = 13, kOffName = 14;
inline constexpr std::uint8_t kPdRevMask = 3, kMethodShift = 4;   // the pd_rev byte: revision b1:0, version 4 method b5:4
inline constexpr std::size_t kHeaderBytes = kOffName + kNameMax;                        // 38
inline constexpr std::size_t kMaxV1Bytes = kHeaderBytes + kMaxSinkPdos * 4 + 8 + 2;     // 76
inline constexpr std::size_t kMinFileBytes = kHeaderBytes + 2;
inline constexpr std::uint8_t kFlagRequest = 1, kFlagDeclared = 2, kFlagObserved = 4, kFlagRevision = 8, kFlagSinkExt = 16;
inline constexpr std::uint8_t kFlagPrefPps = 32, kFlagPrefFixed = 64;   // version 3: the kind preference, flag byte only
inline constexpr std::uint8_t kFlagEpr = 128;   // version 5: the EPR sink PDOs follow
inline constexpr std::size_t kDeclHeader = 3;   // [n_pt, n_svids, n_modes]
inline constexpr std::size_t kObsBytes = 18;
inline constexpr std::size_t kRevBytes = 4;
inline constexpr std::size_t kMaxDeclBytes = kDeclHeader + kMaxProductVdos * 4 + kMaxDeclSvids * 2 + kMaxDeclModes * 6;   // 35
inline constexpr std::size_t kMaxV2Bytes = kMaxV1Bytes + kMaxDeclBytes + kObsBytes;                                         // 129
// A record never grows past the largest version 2 one: twelve records of this size are what the volume budget holds for /twin
// (tests/test_volume_budget.cpp; one more byte each spills the directory into a third metadata pair). The version 3 blocks go in
// only while they fit under it.
inline constexpr std::size_t kMaxFileBytes = kMaxV2Bytes;                                                                   // 129
inline constexpr const char* kDir = "/twin"; // k2-plain: fs path

enum class Dec : std::uint8_t { Ok, Short, Magic, Version, Invalid, Crc };

namespace detail {
inline void put16(std::uint8_t* p, std::uint16_t v) { std::memcpy(p, &v, 2); }
struct Wr {
    std::uint8_t* p;
    void u8(std::uint8_t v) { *p++ = v; }
    void u16(std::uint16_t v) { std::memcpy(p, &v, 2); p += 2; }
    void u32(std::uint32_t v) { std::memcpy(p, &v, 4); p += 4; }
};
struct Rd {
    const std::uint8_t* p;
    std::uint8_t u8() { return *p++; }
    std::uint16_t u16() { std::uint16_t v; std::memcpy(&v, p, 2); p += 2; return v; }
    std::uint32_t u32() { std::uint32_t v; std::memcpy(&v, p, 4); p += 4; return v; }
};
}  // namespace detail

constexpr std::size_t decl_bytes(std::size_t n_pt, std::size_t n_svids, std::size_t n_modes) {
    return kDeclHeader + n_pt * 4 + n_svids * 2 + n_modes * 6;
}

// Writes the record of `t` as twin number `seq`: version 1 when it has no USB block, version 2 with one, version 3 when the
// Revision or the extended block went in (each only while the record stays within kMaxFileBytes), version 5 with EPR sink PDOs or an
// AVS preference (the EPR block outranks the observed block, see the format). Returns its length, 0 when
// `out` is too small or the twin holds more than the format has room for (nothing is written then).
inline std::size_t encode(const Twin& t, std::uint8_t seq, std::span<std::uint8_t> out) {
    if (t.num_pdos > kMaxSinkPdos || t.num_epr > kMaxEprPdos || t.decl.n_pt > kMaxProductVdos || t.decl.n_svids > kMaxDeclSvids ||
        t.decl.n_modes > kMaxDeclModes || t.sink_ext_len > kSinkExtBytes) return 0;
    const bool req = t.has_request(), decl = t.decl.any(), pref = t.pref != KindPref::None;
    const bool epr = t.has_epr();
    const std::size_t epr_len = epr ? 1 + std::size_t(t.num_epr) * 4 : 0;
    const std::size_t mand = kHeaderBytes + std::size_t(t.num_pdos) * 4 + (req ? 8 : 0) +
                             (decl ? decl_bytes(t.decl.n_pt, t.decl.n_svids, t.decl.n_modes) : 0) + epr_len + 2;
    const bool obs = t.obs.valid && mand + kObsBytes <= kMaxFileBytes;   // the EPR block never loses to it
    const std::size_t base = mand + (obs ? kObsBytes : 0);
    const bool rev = t.revision != 0 && base + kRevBytes <= kMaxFileBytes;
    const std::size_t with_rev = base + (rev ? kRevBytes : 0);
    const bool ext = t.sink_ext_len != 0 && with_rev + 1 + t.sink_ext_len <= kMaxFileBytes;
    const std::size_t len = with_rev + (ext ? 1 + std::size_t(t.sink_ext_len) : 0);
    if (out.size() < len) return 0;
    detail::Wr w{out.data()};
    w.u8('K'); w.u8('2'); w.u8('T');
    const bool how = t.method != Method::None;
    w.u8((epr || t.pref == KindPref::Avs) ? kVersion5
         : how ? kVersion4 : (rev || ext || pref) ? kVersion3 : (decl || obs) ? kVersion2 : kVersion1);
    w.u8(seq);
    w.u8(std::uint8_t((req ? kFlagRequest : 0) | (decl ? kFlagDeclared : 0) | (obs ? kFlagObserved : 0) |
                      (rev ? kFlagRevision : 0) | (ext ? kFlagSinkExt : 0) | (epr ? kFlagEpr : 0) |
                      (t.pref == KindPref::Pps ? kFlagPrefPps : t.pref == KindPref::Fixed ? kFlagPrefFixed
                       : t.pref == KindPref::Avs ? (kFlagPrefPps | kFlagPrefFixed) : 0)));
    w.u16(t.vid); w.u16(t.pid); w.u16(t.id_hi);
    w.u8(std::uint8_t((t.pd_rev & kPdRevMask) | (std::uint8_t(t.method) << kMethodShift))); w.u8(t.num_pdos);
    std::memset(w.p, 0, kNameMax);
    for (std::size_t i = 0; i < kNameMax && t.name[i] != 0; ++i) w.p[i] = std::uint8_t(t.name[i]);
    w.p += kNameMax;
    for (std::size_t i = 0; i < t.num_pdos; ++i) w.u32(t.pdos[i]);
    if (req) { w.u32(t.rdo); w.u32(t.rdo_pdo); }
    if (decl) {
        w.u8(t.decl.n_pt); w.u8(t.decl.n_svids); w.u8(t.decl.n_modes);
        for (std::size_t i = 0; i < t.decl.n_pt; ++i) w.u32(t.decl.pt[i]);
        for (std::size_t i = 0; i < t.decl.n_svids; ++i) w.u16(t.decl.svids[i]);
        for (std::size_t i = 0; i < t.decl.n_modes; ++i) { w.u16(t.decl.mode_svid[i]); w.u32(t.decl.mode_vdo[i]); }
    }
    if (obs) {
        w.u16(t.obs.partner_vid);
        w.u8(t.obs.family); w.u8(t.obs.tbt); w.u8(t.obs.flags); w.u8(t.obs.dp_pin);
        w.u32(t.obs.mbps); w.u32(t.obs.enter_usb); w.u32(t.obs.tbt_enter);
    }
    if (rev) w.u32(t.revision);
    if (ext) {
        w.u8(t.sink_ext_len);
        std::memcpy(w.p, t.sink_ext.data(), t.sink_ext_len);
        w.p += t.sink_ext_len;
    }
    if (epr) {
        w.u8(t.num_epr);
        for (std::size_t i = 0; i < t.num_epr; ++i) w.u32(t.epr[i]);
    }
    w.u16(bbstore::crc16(0xFFFF, {out.data(), std::size_t(w.p - out.data())}));
    return len;
}

// Reads a record. Ok fills `seq` and `out`; every other answer leaves them alone.
inline Dec decode(std::span<const std::uint8_t> in, std::uint8_t& seq, Twin& out) {
    if (in.size() < 4) return Dec::Short;
    const std::uint8_t* b = in.data();
    if (b[0] != 'K' || b[1] != '2' || b[2] != 'T') return Dec::Magic;
    if (b[3] == 0 || b[3] > kVersionMax) return Dec::Version;
    if (in.size() < kMinFileBytes) return Dec::Short;
    static constexpr std::uint8_t kKnown[5] = {
        kFlagRequest,
        kFlagRequest | kFlagDeclared | kFlagObserved,
        kFlagRequest | kFlagDeclared | kFlagObserved | kFlagRevision | kFlagSinkExt | kFlagPrefPps | kFlagPrefFixed,
        kFlagRequest | kFlagDeclared | kFlagObserved | kFlagRevision | kFlagSinkExt | kFlagPrefPps | kFlagPrefFixed,
        kFlagRequest | kFlagDeclared | kFlagObserved | kFlagRevision | kFlagSinkExt | kFlagPrefPps | kFlagPrefFixed | kFlagEpr,
    };
    const std::uint8_t fl = b[kOffFlags];
    const std::uint8_t rev_known = b[3] >= kVersion4 ? std::uint8_t(kPdRevMask | (3u << kMethodShift)) : kPdRevMask;
    if ((fl & ~kKnown[b[3] - 1]) != 0 || b[kOffNumPdos] > kMaxSinkPdos || (b[kOffPdRev] & ~rev_known) != 0 ||
        (b[3] < kVersion5 && (fl & (kFlagPrefPps | kFlagPrefFixed)) == (kFlagPrefPps | kFlagPrefFixed))) return Dec::Invalid;
    const bool req = fl & kFlagRequest, decl = fl & kFlagDeclared, obs = fl & kFlagObserved,
               rev = fl & kFlagRevision, ext = fl & kFlagSinkExt, epr = fl & kFlagEpr;
    std::size_t at = kHeaderBytes + std::size_t(b[kOffNumPdos]) * 4 + (req ? 8 : 0);
    if (decl) {
        if (in.size() < at + kDeclHeader) return Dec::Short;
        const std::uint8_t np = b[at], ns = b[at + 1], nm = b[at + 2];
        if (np > kMaxProductVdos || ns > kMaxDeclSvids || nm > kMaxDeclModes || (np | ns | nm) == 0) return Dec::Invalid;
        at += decl_bytes(np, ns, nm);
    }
    at += (obs ? kObsBytes : 0) + (rev ? kRevBytes : 0);
    if (ext) {
        if (in.size() < at + 1) return Dec::Short;
        if (b[at] == 0 || b[at] > kSinkExtBytes) return Dec::Invalid;
        at += 1 + std::size_t(b[at]);
    }
    if (epr) {
        if (in.size() < at + 1) return Dec::Short;
        if (b[at] == 0 || b[at] > kMaxEprPdos) return Dec::Invalid;
        at += 1 + std::size_t(b[at]) * 4;
    }
    const std::size_t len = at + 2;
    if (in.size() != len) return in.size() < len ? Dec::Short : Dec::Invalid;
    detail::Rd r{b + len - 2};
    if (bbstore::crc16(0xFFFF, {b, len - 2}) != r.u16()) return Dec::Crc;
    Twin t;
    std::memcpy(t.name.data(), &b[kOffName], kNameMax);
    t.name[kNameMax] = 0;
    if (!emlib::name_valid(t.name.data())) return Dec::Invalid;
    r.p = b + 6;
    t.vid = r.u16(); t.pid = r.u16(); t.id_hi = r.u16();
    const std::uint8_t pr = r.u8();
    t.pd_rev = pr & kPdRevMask;
    t.method = Method(pr >> kMethodShift);
    t.num_pdos = r.u8();
    t.pref = (fl & (kFlagPrefPps | kFlagPrefFixed)) == (kFlagPrefPps | kFlagPrefFixed) ? KindPref::Avs
           : (fl & kFlagPrefPps) ? KindPref::Pps : (fl & kFlagPrefFixed) ? KindPref::Fixed : KindPref::None;
    r.p = b + kHeaderBytes;
    for (std::size_t i = 0; i < t.num_pdos; ++i) t.pdos[i] = r.u32();
    if (req) { t.rdo = r.u32(); t.rdo_pdo = r.u32(); }
    if (decl) {
        t.decl.n_pt = r.u8(); t.decl.n_svids = r.u8(); t.decl.n_modes = r.u8();
        for (std::size_t i = 0; i < t.decl.n_pt; ++i) t.decl.pt[i] = r.u32();
        for (std::size_t i = 0; i < t.decl.n_svids; ++i) t.decl.svids[i] = r.u16();
        for (std::size_t i = 0; i < t.decl.n_modes; ++i) { t.decl.mode_svid[i] = r.u16(); t.decl.mode_vdo[i] = r.u32(); }
    }
    if (obs) {
        t.obs.partner_vid = r.u16();
        t.obs.family = r.u8(); t.obs.tbt = r.u8(); t.obs.flags = r.u8(); t.obs.dp_pin = r.u8();
        if (t.obs.family > std::uint8_t(usblink::Family::Usb4v2) || t.obs.tbt > std::uint8_t(usblink::Tbt::Tbt5)) return Dec::Invalid;
        t.obs.valid = true;
        t.obs.mbps = r.u32(); t.obs.enter_usb = r.u32(); t.obs.tbt_enter = r.u32();
    }
    if (rev) {
        t.revision = r.u32();
        if (t.revision == 0) return Dec::Invalid;
    }
    if (ext) {
        t.sink_ext_len = r.u8();
        std::memcpy(t.sink_ext.data(), r.p, t.sink_ext_len);
        r.p += t.sink_ext_len;
    }
    if (epr) {
        t.num_epr = r.u8();
        for (std::size_t i = 0; i < t.num_epr; ++i) {
            t.epr[i] = r.u32();
            if (!epr_pdo_word(t.epr[i])) return Dec::Invalid;
        }
    }
    seq = b[kOffSeq];
    out = t;
    return Dec::Ok;
}

enum class Err : std::uint8_t { Ok, Full, Invalid, NotFound, Flash, Exists, Floor };

constexpr const char* err_name(Err e) {
    switch (e) {
    case Err::Ok: return "ok";
    case Err::Full: return K2_P("library full");
    case Err::Invalid: return K2_P("invalid twin");
    case Err::NotFound: return K2_P("no such twin");
    case Err::Flash: return K2_P("flash error");
    case Err::Exists: return K2_P("name in use");
    case Err::Floor: return K2_P("storage full");
    }
    return "?";
}

struct Result {
    Err err = Err::Ok;
    std::uint8_t seq = 0;     // the twin's number (save)
    bool existed = false;     // save: the device was already saved, its twin was updated
    bool unchanged = false;   // save: ... and the update changed nothing, so nothing was written
};

class Library {
public:
    explicit Library(fs::Fs& f) : fs_(f), db_(f, kDir, "twin", packstore::kJournalFloor) {}

    // Twin numbers in ascending order into `out`; returns how many (at most out.size()). A record counts by its key and
    // size alone: a damaged or newer-version record still takes its number (get() says it cannot be read).
    unsigned list(std::span<std::uint8_t> out) const {
        const scratch::Lease lease(K2_P("twin.list"));
        return list_in(out);
    }

    struct Moved {
        unsigned files = 0;
        packstore::Err err = packstore::Err::Ok;
    };
    // Boot: packs the one-file-per-twin files of older builds (/twin/NN.twn) into the store, a whole packed file per
    // commit, then removes the files it holds. A cut between leaves both: the next boot finds the twin in the store and
    // only removes its file. A file that reads but is not a valid twin record is removed; one that does not read is kept.
    Moved migrate() {
        Moved m;
        const scratch::Lease lease(K2_P("twin.migrate"));
        auto& s = scratch();
        db_.settle(s.work);
        All old;
        unsigned n = 0;
        fs_.list(kDir, [&](const fs::Info& i) {
            std::uint8_t q;
            if (!i.dir && parse_name(i.name, q) && n < old.size()) old[n++] = q;
            return true;
        });
        if (n == 0) return m;
        n = sort_unique(old, n);
        All have;
        const unsigned h = list_in(have);
        const auto drop_old = [&](unsigned from, unsigned to) {
            for (unsigned k = from; k < to; k++) {
                if (old[k] == 0) continue;
                char path[kPathLen];
                make_path(old[k], path);
                if (fs_.remove(path) == fs::Err::Ok) m.files++;
            }
        };
        unsigned first = 0, len = 0;   // old[first..i) are framed into work[0..len) or already in the store
        for (unsigned i = 0; i <= n && m.err == packstore::Err::Ok; i++) {
            std::size_t sz = 0;
            bool in = false;
            if (i < n) {
                char path[kPathLen];
                make_path(old[i], path);
                const fs::Err e = fs_.read_file(path, s.file, sz);
                if (e != fs::Err::Ok && e != fs::Err::TooBig) { old[i] = 0; continue; }   // unreadable: kept
                Twin t;
                std::uint8_t got = 0;
                in = e == fs::Err::Ok && decode({s.file.data(), sz}, got, t) == Dec::Ok && got == old[i];
                for (unsigned k = 0; k < h && in; k++) in = have[k] != old[i];   // already packed: only the file goes
            }
            if (i == n || (in && len + packstore::kOverhead + sz > packstore::kFileMax)) {
                if (len != 0) m.err = db_.add_file({s.work.data(), len});
                if (m.err == packstore::Err::Ok) drop_old(first, i);
                first = i;
                len = 0;
            }
            if (in) len += unsigned(packstore::frame(std::span<std::uint8_t>(s.work).subspan(len), old[i], 0, packstore::kNoSrc, {s.file.data(), sz}));
        }
        return m;
    }

    packstore::Store& db() { return db_; }

    unsigned count() const {
        All all;
        return list(all);
    }

    // False when the twin is missing, damaged, or written by a newer build.
    bool get(std::uint8_t seq, Twin& out) const {
        const scratch::Lease lease(K2_P("twin.get"));
        return get_in(seq, out);
    }

    // The number of the twin of this device (same VID and PID); 0 when none, and always 0 for a twin with no VID.
    std::uint8_t find(std::uint16_t vid, std::uint16_t pid) const {
        if (vid == 0) return 0;
        const scratch::Lease lease(K2_P("twin.find"));
        All all;
        const unsigned n = list_in(all);
        for (unsigned i = 0; i < n; i++) {
            Twin t;
            if (get_in(all[i], t) && t.vid == vid && t.pid == pid) return all[i];
        }
        return 0;
    }

    // Saves a twin. A device already in the library (same_device: the identity, else a fingerprint) is updated in place: the
    // saved name stays and merge() folds in what `in` learned; nothing is written when that changes nothing. A new device takes
    // the lowest free number, its name from `in` or else the auto name, made unique with " 2", " 3" ...
    Result save(const Twin& in) {
        Result r;
        if (in.num_pdos > kMaxSinkPdos || (in.name[0] != 0 && !emlib::name_valid(in.name.data()))) { r.err = Err::Invalid; return r; }
        const scratch::Lease lease(K2_P("twin.save"));
        All all;
        const unsigned n = list_in(all);
        for (unsigned i = 0; i < n; i++) {
            Twin cur;
            if (!get_in(all[i], cur) || !same_device(cur, in)) continue;
            r.seq = all[i];
            r.existed = true;
            Twin merged = cur;
            merge(merged, in);
            // A name still in the auto form of the days Variable / Battery sink PDOs did not count ("Lenovo 15W" for a
            // 65 W laptop) takes the corrected watts; a name the user typed, or an auto name that is still right, stays.
            if (want_w(cur) != legacy_want_w(cur) && name_is_legacy_auto(cur)) merged.name = unique_name_in(auto_name(merged), all, n);
            if (same_file(cur, merged, r.seq)) { r.unchanged = true; return r; }
            r.err = store_in(r.seq, merged);
            return r;
        }
        if (n >= kCapacity) { r.err = Err::Full; return r; }
        r.seq = next_seq(all, n);
        Twin fresh = in;
        fresh.name = unique_name_in(in.name[0] != 0 ? in.name : auto_name(in), all, n);
        r.err = store_in(r.seq, fresh);
        return r;
    }

    // Stores a made-up twin (Cmd::Twin IMPORT): as number `slot` (replacing what is there), or as the lowest free number with slot 0. No
    // merge by device (a made-up twin may repeat an identity); the name must be free (Exists, the twin being replaced does not count).
    Result import_twin(const Twin& in, std::uint8_t slot) {
        Result r;
        if (slot > kCapacity || !in.importable()) { r.err = Err::Invalid; return r; }
        const scratch::Lease lease(K2_P("twin.import"));
        All all;
        const unsigned n = list_in(all);
        if (slot == 0) {
            if (n >= kCapacity) { r.err = Err::Full; return r; }
            slot = next_seq(all, n);
        }
        r.seq = slot;
        for (unsigned i = 0; i < n; i++) r.existed |= all[i] == slot;
        if (name_taken_in(in.name.data(), slot, all, n)) { r.err = Err::Exists; return r; }
        r.err = store_in(slot, in);
        return r;
    }

    Err remove(std::uint8_t seq) {
        if (seq == 0 || seq > kCapacity) return Err::NotFound;
        const scratch::Lease lease(K2_P("twin.remove"));
        const packstore::Err e = db_.remove(seq, scratch().work);
        return e == packstore::Err::Ok ? Err::Ok : e == packstore::Err::NotFound ? Err::NotFound : Err::Flash;
    }

    // Gives the twin a new name (emlib::name_valid, not used by another twin, compared ignoring case).
    Err rename(std::uint8_t seq, std::string_view name) {
        if (!emlib::name_valid(name)) return Err::Invalid;
        const scratch::Lease lease(K2_P("twin.rename"));
        Twin cur;
        if (!get_in(seq, cur)) return Err::NotFound;
        if (std::string_view(cur.name.data()) == name) return Err::Ok;
        All all;
        const unsigned n = list_in(all);
        if (name_taken_in(name, seq, all, n)) return Err::Exists;
        cur.name = {};
        std::memcpy(cur.name.data(), name.data(), name.size());
        return store_in(seq, cur);
    }

private:
    using All = std::array<std::uint8_t, kCapacity + 1>;
    static constexpr std::size_t kPathLen = 16;   // "/twin/00.twn"

    fs::Fs& fs_;
    mutable packstore::Store db_;

    struct Scratch {
        std::array<std::uint8_t, kMaxFileBytes> file;
        std::array<std::uint8_t, packstore::kWork> work;
    };
    static Scratch& scratch() { return scratch::as<Scratch>(); }

    [[gnu::noinline]] static void make_path(std::uint8_t seq, char (&p)[kPathLen]) {
        std::memcpy(p, "/twin/00.twn", 13);
        p[6] = char('0' + seq / 10);
        p[7] = char('0' + seq % 10);
    }
    static bool parse_name(const char* n, std::uint8_t& seq) {
        if (std::strlen(n) != 6 || std::memcmp(n + 2, ".twn", 4) != 0) return false;
        if (n[0] < '0' || n[0] > '9' || n[1] < '0' || n[1] > '9') return false;
        const unsigned v = unsigned(n[0] - '0') * 10 + unsigned(n[1] - '0');
        seq = std::uint8_t(v);
        return v >= 1 && v <= kCapacity;
    }

    static unsigned sort_unique(All& all, unsigned n) {
        for (unsigned i = 1; i < n; i++)
            for (unsigned j = i; j > 0 && all[j - 1] > all[j]; j--) std::swap(all[j - 1], all[j]);
        unsigned m = 0;
        for (unsigned i = 0; i < n; i++)
            if (m == 0 || all[m - 1] != all[i]) all[m++] = all[i];
        return m;
    }

    unsigned list_in(std::span<std::uint8_t> out) const {
        All all;
        unsigned n = 0;
        db_.each(scratch().work, [&](std::uint16_t key, std::span<const std::uint8_t> img) {
            if (key >= 1 && key <= kCapacity && img.size() >= kMinFileBytes && img.size() <= kMaxFileBytes && n < all.size())
                all[n++] = std::uint8_t(key);
            return true;
        });
        n = sort_unique(all, n);
        const unsigned k = n < unsigned(out.size()) ? n : unsigned(out.size());
        for (unsigned i = 0; i < k; i++) out[i] = all[i];
        return k;
    }

    bool get_in(std::uint8_t seq, Twin& out) const {
        if (seq == 0 || seq > kCapacity) return false;
        auto& s = scratch();
        std::size_t n = 0;
        if (db_.get(seq, s.file, n, s.work) != packstore::Err::Ok) return false;
        std::uint8_t got = 0;
        return decode({s.file.data(), n}, got, out) == Dec::Ok && got == seq;
    }

    // a and b make the same file. Out of line: the two images stay off save()'s frame, under which store_in's write runs (the
    // main loop's deepest static stack path).
    [[gnu::noinline]] static bool same_file(const Twin& a, const Twin& b, std::uint8_t seq) {
        std::array<std::uint8_t, kMaxFileBytes> x{}, y{};
        const std::size_t lx = encode(a, seq, x), ly = encode(b, seq, y);
        return lx == ly && std::memcmp(x.data(), y.data(), lx) == 0;
    }

    Err store_in(std::uint8_t seq, const Twin& t) {
        auto& s = scratch();
        const std::size_t n = encode(t, seq, s.file);
        if (n == 0) return Err::Invalid;
        const packstore::Err e = db_.put(seq, std::span<const std::uint8_t>(s.file.data(), n), s.work);
        return e == packstore::Err::Ok ? Err::Ok : e == packstore::Err::Floor ? Err::Floor : e == packstore::Err::Full ? Err::Full : e == packstore::Err::TooBig ? Err::Invalid : Err::Flash;
    }

    // The lowest number not in use (list() is ascending): the numbers stay dense.
    static std::uint8_t next_seq(const All& all, unsigned n) {
        unsigned q = 1;
        for (unsigned i = 0; i < n && all[i] == q; i++) q++;
        return std::uint8_t(q);
    }

    static char lower(char c) { return (c >= 'A' && c <= 'Z') ? char(c + 32) : c; }

    // True when another twin carries `name` (ignoring case).
    bool name_taken_in(std::string_view name, std::uint8_t except, const All& all, unsigned n) const {
        for (unsigned i = 0; i < n; i++) {
            Twin e;
            if (all[i] == except || !get_in(all[i], e)) continue;
            const std::string_view other(e.name.data());
            if (other.size() != name.size()) continue;
            bool same = true;
            for (std::size_t k = 0; k < name.size() && same; k++) same = lower(name[k]) == lower(other[k]);
            if (same) return true;
        }
        return false;
    }

    // `base`, then "base 2", "base 3" ... (cut so the suffix fits) until no other twin carries it.
    std::array<char, kNameMax + 1> unique_name_in(const std::array<char, kNameMax + 1>& base, const All& all, unsigned n) const {
        const std::size_t blen = std::strlen(base.data());
        for (unsigned ord = 1;; ord++) {
            std::array<char, kNameMax + 1> name{};
            if (ord == 1) {
                name = base;
            } else {
                char suf[8];
                std::size_t sl = 0;
                suf[sl++] = ' ';
                char digits[4];
                int nd = 0;
                for (unsigned v = ord; v > 0; v /= 10) digits[nd++] = char('0' + v % 10);
                while (nd > 0) suf[sl++] = digits[--nd];
                std::size_t keep = std::min(blen, kNameMax - sl);
                while (keep > 0 && base[keep - 1] == ' ') keep--;
                std::memcpy(name.data(), base.data(), keep);
                std::memcpy(name.data() + keep, suf, sl);
            }
            if (!name_taken_in(name.data(), 0, all, n) || ord >= 99) return name;
        }
    }
};

}  // namespace k2::twin
