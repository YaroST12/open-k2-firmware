// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Device twin on the wire: the payload layouts of Cmd::Twin (the op codes and the dispatcher checks are in
// k2/core/remote_proto.hpp, the hardware side in src/core/remote.cpp, the host side in tools/k2_remote.py `twin`). Pure code
// over values and buffers, host-tested by tests/test_twin_wire.cpp. A response never exceeds kMaxRsp bytes (the remote frame's
// payload room), checked by a static_assert in remote.cpp.
//
// Every response starts with err: twin::Err (0 Ok, 1 Full, 2 Invalid, 3 NotFound, 4 Flash, 5 Exists) or one of the kErr* below.
//   LIST     [err, n, seq * n]
//   GET      [err, seq, part, parts, n, bytes * n]     the record of k2/twin/library.hpp, kChunk bytes per part
//   PREDICT  [err, seq, kind, limiter, flags, pos, mv u16, ma u16, mw u32, want_mw u32, claim_w u16, cable_ma u16, cable_mv u16]
//   USB      [err, seq, which, n, text * n]            which 0 declared, 1 observed; text without a terminator
//   LEARN    [err, how, seq, existed, unchanged, vid u16, pid u16, num_pdos, flags]
//   RUN      [refusal, n]                              refusal = twin::live::Refusal (0 = started)
//   STATUS   [err, running, reason, count, done, current, restoring, verdict mask u16]
//   RESULT   [err, seq, verdict, skip, measured_mv u16]
//   INLINE   [err, sub, ...]                         the inline interrogation, see encode_iq_status below
//   IMPORT   [err, seq, info]                        K2_TWIN_IMPORT=1 builds only; seq = the number the twin took; info = the record's
//                                                    twin::Dec (or kDecNotImportable) when err is Invalid, else 1 when it replaced a twin
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

#include "k2/core/build_config.h"
#include "k2/twin/library.hpp"
#include "k2/twin/live.hpp"
#include "k2/twin/predict.hpp"
#include "k2/twin/twin.hpp"
#include "k2/twin/twin_hw.hpp"
#include "k2/twin/usbdata.hpp"

namespace k2::twin::wire {

inline constexpr std::size_t kMaxRsp = 58;       // the remote frame's payload room (remote::kMaxRspPayload)
inline constexpr std::size_t kChunk = 48;        // record bytes per GET part: 5 + 48 <= kMaxRsp
inline constexpr std::size_t kMaxParts = (kMaxFileBytes + kChunk - 1) / kChunk;   // 3
inline constexpr std::size_t kUsbText = 40;
inline constexpr std::uint8_t kErrBusy = 7;      // same value as the saved-cable library's busy
inline constexpr std::uint8_t kErrNoCaps = 8;    // predict: the charger offered no list
inline constexpr std::uint8_t kErrLearn = 9;     // learn: nothing to learn from, `how` says why
inline constexpr std::uint8_t kImportLast = 0x80;    // IMPORT part byte: bit 7 = the last part (the record is whole, decode and save it)
inline constexpr std::uint8_t kDecNotImportable = 6; // IMPORT info after a record that decoded but fails Twin::importable()
inline constexpr std::uint8_t kUsbDeclared = 0, kUsbObserved = 1;
inline constexpr std::uint8_t kPredMismatch = 1, kPredObserved = 2, kPredAvsLate = 4;

static_assert(5 + kChunk <= kMaxRsp);
static_assert(4 + kUsbText <= kMaxRsp);
static_assert(3 + kCapacity <= kMaxRsp);
static_assert(kMaxParts * kChunk >= kMaxFileBytes);

namespace detail {
inline void le16(std::uint8_t* p, std::uint16_t v) { p[0] = std::uint8_t(v); p[1] = std::uint8_t(v >> 8); }
inline void le32(std::uint8_t* p, std::uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = std::uint8_t(v >> (8 * i)); }
struct Wr {
    std::uint8_t* b;
    std::size_t n = 0;
    void u8(std::uint8_t v) { b[n++] = v; }
    void u16(std::uint16_t v) { le16(&b[n], v); n += 2; }
    void u32(std::uint32_t v) { le32(&b[n], v); n += 4; }
    void copy(const void* p, std::size_t k) { std::memcpy(&b[n], p, k); n += k; }
};
}  // namespace detail

// LIST: the twin numbers (at most kCapacity).
inline std::size_t encode_list(std::span<const std::uint8_t> seqs, std::span<std::uint8_t> out) {
    const std::size_t n = std::min<std::size_t>(seqs.size(), kCapacity);
    if (out.size() < 2 + n) return 0;
    out[0] = 0;
    out[1] = std::uint8_t(n);
    for (std::size_t i = 0; i < n; ++i) out[2 + i] = seqs[i];
    return 2 + n;
}

// GET: part `part` of the record. An out-of-range part answers err Invalid with just the err byte.
inline std::size_t encode_chunk(std::uint8_t seq, std::uint8_t part, std::span<const std::uint8_t> record, std::span<std::uint8_t> out) {
    const std::size_t parts = (record.size() + kChunk - 1) / kChunk;
    if (out.empty()) return 0;
    if (part >= parts || out.size() < 5 + kChunk) {
        out[0] = std::uint8_t(Err::Invalid);
        return 1;
    }
    const std::size_t off = std::size_t(part) * kChunk, n = std::min(kChunk, record.size() - off);
    out[0] = 0;
    out[1] = seq;
    out[2] = part;
    out[3] = std::uint8_t(parts);
    out[4] = std::uint8_t(n);
    std::memcpy(&out[5], record.data() + off, n);
    return 5 + n;
}

inline constexpr std::size_t kPredictBytes = 24;
inline std::size_t encode_predict(std::uint8_t seq, const Outcome& o, const Facts& f, std::span<std::uint8_t> out) {
    if (out.size() < kPredictBytes) return 0;
    std::uint8_t* b = out.data();
    b[0] = 0;
    b[1] = seq;
    b[2] = std::uint8_t(o.kind);
    b[3] = std::uint8_t(o.limiter);
    b[4] = std::uint8_t((o.mismatch ? kPredMismatch : 0) | (o.observed ? kPredObserved : 0) | (o.avs_late ? kPredAvsLate : 0));
    b[5] = o.pos;
    detail::le16(&b[6], o.mv);
    detail::le16(&b[8], o.ma);
    detail::le32(&b[10], o.mw);
    detail::le32(&b[14], o.want_mw);
    detail::le16(&b[18], std::uint16_t(std::min<std::uint32_t>(f.claim_w, 0xFFFFu)));
    detail::le16(&b[20], f.cable_ma);
    detail::le16(&b[22], f.cable_mv);
    return kPredictBytes;
}

// USB: one line of the twin's USB data. Declared: the best declared link and the alternate modes, with the Thunderbolt class
// as an inference ("TB4 class"); observed: what the PD messages configured. Never a measured rate. Empty = nothing held.
// The SuperSpeed lanes cannot be measured by this device: a speed here is declared or negotiated, never a throughput.
inline void usb_text(const Twin& t, std::uint8_t which, std::span<char> out) {
    if (out.empty()) return;
    out[0] = 0;
    char b[kUsbText + 1]{};
    if (which == kUsbDeclared) {
        if (!t.decl.any()) return;
        declared_text(t.id_hi, t.decl, b);
        const char* tb = tb_class(declared_link(t.id_hi, t.decl));
        const std::size_t n = std::strlen(b);
        if (*tb != 0 && n + 1 + std::strlen(tb) + 1 <= sizeof b) {
            b[n] = ' ';
            std::memcpy(b + n + 1, tb, std::strlen(tb) + 1);
        }
    } else {
        if (!t.obs.valid) return;
        observed_text(t.obs, b);   // names TBT3/TBT4 itself when the Enter_Mode exchange saw it: nothing to infer here
    }
    const std::size_t n = std::min(std::strlen(b), out.size() - 1);
    std::memcpy(out.data(), b, n);
    out[n] = 0;
}

inline std::size_t encode_usb(std::uint8_t seq, std::uint8_t which, const Twin& t, std::span<std::uint8_t> out) {
    if (out.size() < 4 + kUsbText) return 0;
    char b[kUsbText + 1];
    usb_text(t, which, b);
    const std::size_t n = std::strlen(b);
    out[0] = 0;
    out[1] = seq;
    out[2] = which;
    out[3] = std::uint8_t(n);
    std::memcpy(&out[4], b, n);
    return 4 + n;
}

inline constexpr std::size_t kLearnBytes = 11;
// `how`: twin_hw::Learn as a number; store_err: twin::Err of the save.
inline std::size_t encode_learn(std::uint8_t how, std::uint8_t store_err, const Result& r, const Twin& t, std::span<std::uint8_t> out) {
    if (out.size() < kLearnBytes) return 0;
    std::uint8_t* b = out.data();
    b[0] = how == 0 ? 0 : how == 4 ? store_err : kErrLearn;   // Learn::Ok, Learn::Store
    b[1] = how;
    b[2] = r.seq;
    b[3] = r.existed ? 1 : 0;
    b[4] = r.unchanged ? 1 : 0;
    detail::le16(&b[5], t.vid);
    detail::le16(&b[7], t.pid);
    b[9] = t.num_pdos;
    b[10] = std::uint8_t((t.has_request() ? kFlagRequest : 0) | (t.decl.any() ? kFlagDeclared : 0) | (t.obs.valid ? kFlagObserved : 0));
    std::size_t n = kLearnBytes;   // then the learned name (appended: older clients read the first kLearnBytes)
    for (std::size_t i = 0; i < t.name.size() && t.name[i] && n < out.size(); i++) b[n++] = std::uint8_t(t.name[i]);
    return n;
}

inline constexpr std::size_t kRunBytes = 2;
inline std::size_t encode_run(live::Refusal r, std::uint8_t n, std::span<std::uint8_t> out) {
    if (out.size() < kRunBytes) return 0;
    out[0] = std::uint8_t(r);
    out[1] = n;
    return kRunBytes;
}

// The run's request: [flags (bit0 confirm), n, seq * n]; n = 0 = every twin in the library.
inline constexpr std::uint8_t kRunConfirm = 1;
struct RunReq {
    bool confirm = false;
    std::uint8_t n = 0;
    std::array<std::uint8_t, kCapacity> seqs{};
};
inline bool parse_run(std::span<const std::uint8_t> p, RunReq& out) {
    if (p.size() < 2 || (p[0] & ~kRunConfirm) != 0 || p[1] > kCapacity || p.size() != 2u + p[1]) return false;
    RunReq r;
    r.confirm = (p[0] & kRunConfirm) != 0;
    r.n = p[1];
    for (std::size_t i = 0; i < r.n; ++i) {
        if (p[2 + i] == 0 || p[2 + i] > kCapacity) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (r.seqs[j] == p[2 + i]) return false;   // a twin twice in one run proves nothing new
        r.seqs[i] = p[2 + i];
    }
    out = r;
    return true;
}

inline constexpr std::size_t kStatusBytes = 10;   // byte 9 waking appended after the verdict mask
// One bit per twin number 1..kCapacity (bit seq-1) whose slot holds a verdict from the last run.
inline std::uint16_t verdict_mask(const live::Runner& r) {
    std::uint16_t m = 0;
    for (unsigned s = 1; s <= kCapacity; ++s)
        if (r.slot(std::uint8_t(s)).verdict != live::Verdict::None) m = std::uint16_t(m | (1u << (s - 1)));
    return m;
}
inline std::size_t encode_status(const live::Runner& r, std::span<std::uint8_t> out) {
    if (out.size() < kStatusBytes) return 0;
    std::uint8_t* b = out.data();
    b[0] = 0;
    b[1] = r.running() ? 1 : 0;
    b[2] = std::uint8_t(r.reason());
    b[3] = r.count();
    b[4] = r.done_count();
    b[5] = r.current();
    b[6] = r.restoring() ? 1 : 0;
    detail::le16(&b[7], verdict_mask(r));
    b[9] = r.waking() ? 1 : 0;
    return kStatusBytes;
}

inline constexpr std::size_t kSlotBytes = 6;
inline std::size_t encode_slot(std::uint8_t seq, const live::Slot& s, std::span<std::uint8_t> out) {
    if (out.size() < kSlotBytes) return 0;
    out[0] = 0;
    out[1] = seq;
    out[2] = std::uint8_t(s.verdict);
    out[3] = std::uint8_t(s.skip);
    detail::le16(&out[4], s.measured_mv);
    return kSlotBytes;
}

// ---- INLINE: the interrogation of a device inline (twin_hw::inline_*, k2/pd/pd_interrogate.hpp) ------------------------------
// [11, sub, ...]:
//   STATUS  [11, 0]                       -> kIqStatusBytes, below
//   START   [11, 1, flags, name...]       flags bit0 dry (learn, do not save), bit1 confirm, bit2 spoof -> [err, 1, refusal]
//                                         err 0 = started, kErrIqRefused = refused: refusal = pd::IqRefusal
//           with the spoof bit: [11, 1, flags, kind, id u16, name...]: the cable identity the K2 shows the charger during the run,
//           kind 0 = a built-in record (id = its index), 1 = a saved one (id = its library seq); a record that is not there or not
//           valid refuses with BadSpoof (the dispatcher checks the lengths, remote.cpp resolves the record)
//   ABORT   [11, 2]                       -> [0, 2, was_running]
//   ANSWERS [11, 3, part]                 -> [0, 3, part, ...] what the device answered:
//                                         part 0 sink PDOs [n, u32 * 7], 1 Sink_Capabilities_Extended [n, bytes * 24],
//                                         2 Discover Identity [valid, n, u32 * 6], 3 [n_svids, u16 * 12, n_modes, (u16 svid, u32 vdo) * 2],
//                                         4 EPR sink PDOs [n, partial, u32 * 13] (n = 0: none; partial: only the first of the two
//                                         26-byte chunks was read, so the PDOs past it are missing)
// STATUS: [err 0, sub 0, running, pending, done, phase, step, why, match, rev, asked, ok, refused, silent, sent, dev_acks,
//          resets_sent, resets_seen, skipped_first_reset, vid u16, pid u16, n_svids, n_modes, n_sink_pdos, sink_ext_len,
//          revision u32, first ready, first pos, first rdo u32, second ready, second pos, second rdo u32,
//          learn how, store err, store seq, existed, unchanged, ms u16, late mask, flags (bit0 spoof, bit1 EPR partial, bit2 real
//          e-marker, bit3 dry run),
//          SOP' queries, spoof replies, n_epr_pdos]
//   pending: started, not learned from yet; done: the last run was learned from (learn how / store say what it stored);
//   masks are pd::iq_bit per IqStep (late: answered after the step had been given up as silent, also set in ok);
//   ms: the run's length once it ended (ended_at - started_at, capped), else 0.
inline constexpr std::uint8_t kInlineStatus = 0, kInlineStart = 1, kInlineAbort = 2, kInlineAnswers = 3;
inline constexpr std::uint8_t kInlineDry = 1, kInlineConfirm = 2, kInlineSpoof = 4;
inline constexpr std::uint8_t kInlineSpoofBuiltin = 0, kInlineSpoofSaved = 1;
inline constexpr std::uint8_t kInlineParts = 5;
inline constexpr std::uint8_t kErrIqRefused = 10;
inline constexpr std::size_t kIqStatusBytes = 55;
inline constexpr std::size_t kInlineSpoofHead = 6;   // [11, 1, flags, kind, id u16]
static_assert(kIqStatusBytes <= kMaxRsp && 4 + 1 + 2 * pd::kMaxSvids + 1 + 6 * pd::kIdModeSvids <= kMaxRsp);
static_assert(3 + 2 + 4 * pd::kIqEprMaxPdos <= kMaxRsp);

// The cable identity of a spoofed run, as the START op carries it (pure: remote.cpp resolves it to a record).
struct InlineSpoof {
    bool on = false;
    std::uint8_t kind = kInlineSpoofBuiltin;
    std::uint16_t id = 0;
};

inline std::size_t encode_iq_status(bool running, const twin_hw::InlineLearn& l, const pd::IqStatus& s, std::span<std::uint8_t> out) {
    if (out.size() < kIqStatusBytes) return 0;
    detail::Wr w{out.data()};
    w.u8(0);
    w.u8(kInlineStatus);
    w.u8(running);
    w.u8(l.pending);
    w.u8(l.done);
    w.u8(std::uint8_t(s.phase));
    w.u8(std::uint8_t(s.step));
    w.u8(std::uint8_t(s.why));
    w.u8(std::uint8_t(s.match));
    w.u8(s.rev);
    w.u8(std::uint8_t(s.asked_mask));
    w.u8(std::uint8_t(s.ok_mask));
    w.u8(std::uint8_t(s.refused_mask));
    w.u8(std::uint8_t(s.silent_mask));
    w.u8(s.sent);
    w.u8(s.dev_acks);
    w.u8(s.resets_sent);
    w.u8(s.resets_seen);
    w.u8(s.skipped_first_reset);
    w.u16(s.id.valid ? s.id.vid : 0);
    w.u16(s.id.valid ? s.id.pid : 0);
    w.u8(s.num_svids);
    w.u8(s.num_modes);
    w.u8(s.num_sink_pdos);
    w.u8(s.sink_ext_len);
    w.u32(s.revision);
    for (const auto& c : {s.first, s.second}) {
        w.u8(c.ready);
        w.u8(c.pos);
        w.u32(c.rdo);
    }
    w.u8(std::uint8_t(l.result.how));
    w.u8(std::uint8_t(l.result.store.err));
    w.u8(l.result.store.seq);
    w.u8(l.result.store.existed);
    w.u8(l.result.store.unchanged);
    const std::uint32_t ms = pd::iq_finished(s.phase) && s.ended_at >= s.started_at ? s.ended_at - s.started_at : 0;
    w.u16(std::uint16_t(std::min<std::uint32_t>(ms, 0xFFFFu)));
    w.u8(std::uint8_t(s.late_mask));
    w.u8(std::uint8_t((s.spoof ? 1 : 0) | (s.epr_partial ? 2 : 0) | (s.sopp_real ? 4 : 0) | (l.save ? 0 : 8)));   // bit3: a dry run (saves nothing)
    w.u8(s.sopp_queries);
    w.u8(s.sopp_replies);
    w.u8(s.num_epr_pdos);
    return kIqStatusBytes;
}

// ANSWERS part `part` (0..kInlineParts-1); an unknown part answers err Invalid.
inline std::size_t encode_iq_answers(const pd::IqStatus& s, std::uint8_t part, std::span<std::uint8_t> out) {
    if (out.size() < kMaxRsp) return 0;
    detail::Wr w{out.data()};
    w.u8(0);
    w.u8(kInlineAnswers);
    w.u8(part);
    auto u32s = [&](const std::uint32_t* p, std::size_t k) {
        w.u8(std::uint8_t(k));
        for (std::size_t i = 0; i < k; ++i) w.u32(p[i]);
    };
    switch (part) {
        case 0:
            u32s(s.sink_pdos.data(), std::min<std::size_t>(s.num_sink_pdos, s.sink_pdos.size()));
            return w.n;
        case 1: {
            const std::size_t k = std::min<std::size_t>(s.sink_ext_len, s.sink_ext.size());
            w.u8(std::uint8_t(k));
            w.copy(s.sink_ext.data(), k);
            return w.n;
        }
        case 2:
            w.u8(s.id.valid);
            u32s(s.id.vdos.data(), s.id.valid ? std::min<std::size_t>(s.id.num_vdos, s.id.vdos.size()) : 0);
            return w.n;
        case 3: {
            const std::size_t k = std::min<std::size_t>(s.num_svids, s.svids.size());
            w.u8(std::uint8_t(k));
            for (std::size_t i = 0; i < k; ++i) w.u16(s.svids[i]);
            const std::size_t m = std::min<std::size_t>(s.num_modes, s.mode_svid.size());
            w.u8(std::uint8_t(m));
            for (std::size_t i = 0; i < m; ++i) { w.u16(s.mode_svid[i]); w.u32(s.mode_vdo[i]); }
            return w.n;
        }
        case 4: {
            const std::size_t k = std::min<std::size_t>(s.num_epr_pdos, s.epr_pdos.size());
            w.u8(std::uint8_t(k));
            w.u8(s.epr_partial);
            for (std::size_t i = 0; i < k; ++i) w.u32(s.epr_pdos[i]);
            return w.n;
        }
        default:
            out[0] = std::uint8_t(Err::Invalid);
            return 1;
    }
}

// ---- the command handler -----------------------------------------------------------------------------------------------------
// Op codes: the same numbers as remote::kTw* (static_asserted in src/core/remote.cpp).
inline constexpr std::uint8_t kOpList = 0, kOpGet = 1, kOpPredict = 2, kOpLearn = 3, kOpRename = 4, kOpDelete = 5, kOpRun = 6,
                              kOpStatus = 7, kOpResult = 8, kOpUsb = 9, kOpCancel = 10, kOpInline = 11, kOpImport = 12;

// One Cmd::Twin request over an Api (the hardware one in src/core/remote.cpp, a fake in the host tests). The dispatcher has
// already checked the lengths and the argument ranges, the confirm bit and the busy guard (k2/core/remote_proto.hpp); this
// still refuses what it cannot parse, so it stands on its own. Returns the response size (0 = nothing to say).
//   unsigned list(std::span<std::uint8_t>)                          twin numbers, ascending
//   bool get(std::uint8_t, Twin&)                                   false: missing or unreadable
//   bool predict(const Twin&, Outcome&, Facts&)                     false: the charger offered no list
//   void log_predict(std::uint8_t seq, const Twin&, const Outcome&) the [TWIN] line, one per prediction
//   twin_hw::Learned learn(std::uint8_t how, std::string_view name, bool save)
//   Err rename(std::uint8_t, std::string_view)    Err remove(std::uint8_t)
//   live::Refusal run(std::span<const std::uint8_t> seqs, bool confirmed)
//   const live::Runner& runner() const    bool running() const    void cancel()
//   pd::IqRefusal inline_start(std::string_view name, bool save, bool confirmed, const InlineSpoof&)    void inline_cancel()
//   bool inline_running() const    const twin_hw::InlineLearn& inline_learn() const    const pd::IqStatus& inline_status() const
//   std::span<std::uint8_t> import_buf()                       kMaxFileBytes of staging for IMPORT (smaller: not available now)
//   Result import_save(const Twin&, std::uint8_t slot)
// The per-op bodies keep their buffers (a Twin, a file record, the run list) out of handle()'s frame: one op is live at a
// time, so only that helper's frame is ever on the stack (the combined frame was the sum of every op's locals).
namespace detail {
inline std::size_t err1(std::span<std::uint8_t> out, Err e) { out[0] = std::uint8_t(e); return 1; }
inline std::string_view text_from(std::span<const std::uint8_t> p, std::size_t from) {
    return std::string_view(reinterpret_cast<const char*>(p.data()) + from, p.size() - from);
}

template <class Api>
[[gnu::noinline]] std::size_t op_list(Api& api, std::span<std::uint8_t> out) {
    std::array<std::uint8_t, kCapacity> s{};
    const unsigned n = api.list(s);
    return encode_list(std::span<const std::uint8_t>(s.data(), n), out);
}

template <class Api>
[[gnu::noinline]] std::size_t op_get(Api& api, std::span<const std::uint8_t> p, std::span<std::uint8_t> out) {
    if (p.size() < 3) return err1(out, Err::Invalid);
    Twin t;
    if (!api.get(p[1], t)) return err1(out, Err::NotFound);
    std::array<std::uint8_t, kMaxFileBytes> rec{};
    const std::size_t n = encode(t, p[1], rec);
    return n == 0 ? err1(out, Err::Invalid) : encode_chunk(p[1], p[2], std::span<const std::uint8_t>(rec.data(), n), out);
}

template <class Api>
[[gnu::noinline]] std::size_t op_usb(Api& api, std::span<const std::uint8_t> p, std::span<std::uint8_t> out) {
    if (p.size() < 3) return err1(out, Err::Invalid);
    Twin t;
    if (!api.get(p[1], t)) return err1(out, Err::NotFound);
    return encode_usb(p[1], p[2], t, out);
}

template <class Api>
[[gnu::noinline]] std::size_t op_predict(Api& api, std::span<const std::uint8_t> p, std::span<std::uint8_t> out) {
    if (p.size() < 2) return err1(out, Err::Invalid);
    Twin t;
    if (!api.get(p[1], t)) return err1(out, Err::NotFound);
    Outcome o;
    Facts f;
    if (!api.predict(t, o, f)) { out[0] = kErrNoCaps; return 1; }
    api.log_predict(p[1], t, o);
    return encode_predict(p[1], o, f, out);
}

template <class Api>
[[gnu::noinline]] std::size_t op_learn(Api& api, std::span<const std::uint8_t> p, std::span<std::uint8_t> out) {
    if (p.size() < 3) return err1(out, Err::Invalid);
    const twin_hw::Learned l = api.learn(p[1], text_from(p, 3), (p[2] & 1) == 0);
    return encode_learn(std::uint8_t(l.how), std::uint8_t(l.store.err), l.store, l.twin, out);
}

template <class Api>
[[gnu::noinline]] std::size_t op_run(Api& api, std::span<const std::uint8_t> p, std::span<std::uint8_t> out) {
    RunReq q;
    if (!parse_run(p.subspan(1), q)) return err1(out, Err::Invalid);
    std::array<std::uint8_t, kCapacity> all{};
    unsigned n = q.n;
    if (n == 0) n = api.list(all);   // every twin in the library, in number order
    const std::uint8_t* seqs = q.n == 0 ? all.data() : q.seqs.data();
    const live::Refusal r = api.run(std::span<const std::uint8_t>(seqs, n), q.confirm);
    return encode_run(r, std::uint8_t(n), out);
}

#if K2_TWIN_IMPORT
// IMPORT [12, slot, part | kImportLast, bytes...]: the record in parts of kChunk bytes (the last may be shorter), part i at offset
// i * kChunk of the staging buffer. Only the last part decodes and saves, so a lost or reordered part shows as a failed CRC.
template <class Api>
[[gnu::noinline]] std::size_t op_import(Api& api, std::span<const std::uint8_t> p, std::span<std::uint8_t> out) {
    const std::span<std::uint8_t> buf = api.import_buf();
    if (p.size() < 4) return err1(out, Err::Invalid);
    if (buf.size() < kMaxFileBytes || api.running()) { out[0] = kErrBusy; return 1; }
    const std::size_t off = std::size_t(p[2] & ~kImportLast) * kChunk, n = p.size() - 3;
    if (off + n > kMaxFileBytes) return err1(out, Err::Invalid);
    std::memcpy(buf.data() + off, p.data() + 3, n);
    out[0] = out[1] = out[2] = 0;
    if ((p[2] & kImportLast) == 0) return 3;
    Twin t;
    std::uint8_t seq = 0;
    std::uint8_t d = std::uint8_t(decode(buf.first(off + n), seq, t));
    if (d == std::uint8_t(Dec::Ok) && !t.importable()) d = kDecNotImportable;
    if (d != std::uint8_t(Dec::Ok)) { out[0] = std::uint8_t(Err::Invalid); out[2] = d; return 3; }
    const Result r = api.import_save(t, p[1]);
    out[0] = std::uint8_t(r.err);
    out[1] = r.seq;
    out[2] = r.existed ? 1 : 0;
    return 3;
}
#endif

template <class Api>
[[gnu::noinline]] std::size_t op_inline(Api& api, std::span<const std::uint8_t> p, std::span<std::uint8_t> out) {
    const auto need = [&](std::size_t n) { return p.size() >= n; };
    if (!need(2)) return err1(out, Err::Invalid);
    switch (p[1]) {
        case kInlineStatus:
            return encode_iq_status(api.inline_running(), api.inline_learn(), api.inline_status(), out);
        case kInlineStart: {
            if (!need(3) || (p[2] & ~(kInlineDry | kInlineConfirm | kInlineSpoof)) != 0) return err1(out, Err::Invalid);
            const bool spoof = (p[2] & kInlineSpoof) != 0;
            if (spoof && (!need(kInlineSpoofHead) || p[3] > kInlineSpoofSaved)) return err1(out, Err::Invalid);
            const InlineSpoof sp = spoof ? InlineSpoof{true, p[3], std::uint16_t(p[4] | (p[5] << 8))} : InlineSpoof{};
            const pd::IqRefusal r =
                api.inline_start(text_from(p, spoof ? kInlineSpoofHead : 3), (p[2] & kInlineDry) == 0, (p[2] & kInlineConfirm) != 0, sp);
            out[0] = r == pd::IqRefusal::None ? 0 : kErrIqRefused;
            out[1] = kInlineStart;
            out[2] = std::uint8_t(r);
            return 3;
        }
        case kInlineAbort: {
            const bool was = api.inline_running();
            api.inline_cancel();
            out[0] = 0;
            out[1] = kInlineAbort;
            out[2] = was ? 1 : 0;
            return 3;
        }
        case kInlineAnswers:
            if (!need(3)) return err1(out, Err::Invalid);
            return encode_iq_answers(api.inline_status(), p[2], out);
        default:
            return err1(out, Err::Invalid);
    }
}
}  // namespace detail

template <class Api>
std::size_t handle(Api& api, std::span<const std::uint8_t> p, std::span<std::uint8_t> out) {
    if (p.empty() || out.size() < kMaxRsp) return 0;
    const auto need = [&](std::size_t n) { return p.size() >= n; };
    switch (p[0]) {
        case kOpList: return detail::op_list(api, out);
        case kOpGet: return detail::op_get(api, p, out);
        case kOpPredict: return detail::op_predict(api, p, out);
        case kOpUsb: return detail::op_usb(api, p, out);
        case kOpLearn: return detail::op_learn(api, p, out);
        case kOpRename: {
            if (!need(3)) return detail::err1(out, Err::Invalid);
            out[0] = std::uint8_t(api.rename(p[1], detail::text_from(p, 2)));
            out[1] = p[1];
            return 2;
        }
        case kOpDelete: {
            if (!need(3) || p[2] != 1) return detail::err1(out, Err::Invalid);
            out[0] = std::uint8_t(api.remove(p[1]));
            out[1] = p[1];
            return 2;
        }
        case kOpRun: return detail::op_run(api, p, out);
        case kOpStatus:
            return encode_status(api.runner(), out);
        case kOpResult:
            if (!need(2)) return detail::err1(out, Err::Invalid);
            return encode_slot(p[1], api.runner().slot(p[1]), out);
        case kOpCancel: {
            const bool was = api.running();
            api.cancel();
            out[0] = 0;
            out[1] = was ? 1 : 0;
            return 2;
        }
        case kOpInline: return detail::op_inline(api, p, out);
#if K2_TWIN_IMPORT
        case kOpImport: return detail::op_import(api, p, out);
#endif
        default:
            return detail::err1(out, Err::Invalid);
    }
}

}  // namespace k2::twin::wire
