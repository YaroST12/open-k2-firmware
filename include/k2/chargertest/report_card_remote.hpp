// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Remote command Cmd::Cards (0x62): list, read, rename and delete charger report cards. Pure logic over a
// store-like Api, host-tested by tests/test_report_card_remote.cpp; src/core/remote.cpp binds it to
// report_card::hw. Request validation (lengths, the delete confirmation byte) is in remote_proto.hpp.
//
//   LIST    req [0] or [0, offset]   rsp [err, total, n, card_no u16 * n]     newest first, from `offset`, at most 27
//   GET     req [1, no u16, chunk]   rsp [err, chunk, bytes...]               the kPayload byte card payload
//                                    (k2/chargertest/report_card.hpp "Payload"), kChunk bytes per chunk (5 chunks for v7: 196 bytes; v6 was 4)
//   RENAME  req [2, no u16, name]    rsp [err, no u16]                        name 1..20 of [A-Za-z0-9 -_.]
//   DELETE  req [3, no u16, 1]       rsp [err]                                the trailing 1 confirms
//   SET_ID  req [4, no u16, vid u16, pid u16]  rsp [err, no u16]              only a card with vid = pid = 0 (Store::set_id)
//   TAG     req [6, no u16]          rsp [err, cls, n, 0, fp u32, sid u32, w u16, n * pdo u32]   the card's list sidecar (list_tag.hpp, less its
//                                    version byte); NotFound for a card without one. LIST names every entry (each list of a charger), the
//                                    sid says which entries are one charger (0: no charger id, the entry stands alone).
//   DEEP    req [7, no u16, chunk]   rsp [err, chunk, bytes...]               the card's Deep block (report_card_deep.hpp: bits u16 then
//                                    the bit stream; sweep error bands, spec cells, Xiaomi section), kChunk bytes per chunk as STEPS;
//                                    NotFound for a card without one, Invalid past its end.
//   PROV    req [8, no u16, part]    rsp [err, prov[30], name...]             part 0 the charger test's, 1 the PD Spec section's provenance record
//                                    (provenance.hpp: the build, the cable the charger saw), then a spoof's name (a built-in's label or the
//                                    saved clone's name, none when unknown); NotFound for a card or part without one (an older save).
//   IDENT   req [9, no u16]          rsp [err, ident[28]]                     the charger test's Discover Identity record (list_tag.hpp
//                                    kSideIdent: outcome, the ACK's VDOs); NotFound for a card without one (saved before it).
//   MERGE   req [10, src u16, dst u16, 1]  rsp [err, dst u16]             card src into card dst (Store::merge_into); the trailing 1 confirms
// err: report_card::Err (0 Ok, 1 Invalid, 2 NotFound, 3 Flash, 4 Full) or kCardsErrBusy (a charger test runs).
#pragma once
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "k2/chargertest/report_card.hpp"
#include "k2/chargertest/list_tag.hpp"
#include "k2/chargertest/report_card_store.hpp"
#include "k2/core/scratch.hpp"

namespace k2::report_card::remote {

inline constexpr std::uint8_t kList = 0, kGet = 1, kRename = 2, kDelete = 3, kSetId = 4, kSteps = 5, kTag = 6, kDeep = 7, kProv = 8, kIdent = 9, kMerge = 10;
inline constexpr std::size_t kProvName = 24;   // a spoof name's bytes at most (a built-in label is 24, a clone's 20)
static_assert(1 + kSideProv + kProvName <= 58, "a provenance reply fits one response payload");
static_assert(1 + kSideIdent <= 58, "an identity reply fits one response payload");
inline constexpr std::uint8_t kErrBusy = 5;
inline constexpr std::size_t kChunk = 48;
inline constexpr std::size_t kListPage = 27;   // card numbers per LIST response: 3 + 2 * 27 = 57 <= 58
inline constexpr unsigned kChunks = (kPayload + kChunk - 1) / kChunk;
static_assert(kChunk + 2 <= 58, "a chunk fits one response payload (kMaxRspPayload)");
static_assert(kSideMax <= 58, "a sidecar (without its version byte, behind the status byte) fits one response payload");

namespace detail {
inline std::uint16_t le16(const std::uint8_t* q) { std::uint16_t v; __builtin_memcpy(&v, q, 2); return v; }
inline std::size_t err_rsp(std::uint8_t* out, unsigned e) { out[0] = std::uint8_t(e); return 1; }

template <class Api>
[[gnu::noinline]] std::size_t handle_list(Api& api, std::span<const std::uint8_t> p, std::uint8_t* out) {
    static_assert(std::endian::native == std::endian::little);
    std::array<std::uint16_t, kMaxCards> all{};
    const std::size_t total = api.numbers(all, p.size() > 2 && (p[2] & 1));
    const std::size_t off = p.size() > 1 ? p[1] : 0;
    const std::size_t n = off >= total ? 0 : (total - off < kListPage ? total - off : kListPage);
    out[0] = 0; out[1] = std::uint8_t(total); out[2] = std::uint8_t(n);
    if (n) __builtin_memcpy(out + 3, &all[off], 2 * n);
    return 3 + 2 * n;
}

// kGet and kTag share one Card frame (and one api.get call) so Card never duplicates on the stack.
// kGet encodes the record into k2::scratch after api.get() releases its own scratch lease.
template <class Api>
[[gnu::noinline]] std::size_t handle_card_read(Api& api, std::span<const std::uint8_t> p, std::span<std::uint8_t> out) {
    if (p[0] == kGet && p[3] >= kChunks) return err_rsp(out.data(), unsigned(Err::Invalid));
    if (p[0] == kTag) {
        if constexpr (!requires { api.list_of(std::uint16_t{}, std::declval<std::uint32_t&>(), std::declval<ListTag&>()); })
            return err_rsp(out.data(), unsigned(Err::NotFound));
    }
    Card c;
    const std::uint16_t no = le16(&p[1]);
    if (!api.get(no, c)) return err_rsp(out.data(), unsigned(Err::NotFound));
    if (p[0] == kGet) {
        const scratch::Lease lease("rc");
        auto& rec = scratch::as<std::array<std::uint8_t, kMaxRecord>>();
        encode_card(rec, c);
        const std::size_t at = std::size_t(p[3]) * kChunk;
        const std::size_t n = kPayload - at < kChunk ? kPayload - at : kChunk;
        out[0] = 0; out[1] = p[3];
        __builtin_memcpy(out.data() + 2, rec.data() + 4 + at, n);
        return 2 + n;
    }
    if constexpr (requires { api.list_of(std::uint16_t{}, std::declval<std::uint32_t&>(), std::declval<ListTag&>()); }) {
        std::uint32_t sid = 0;
        ListTag t;
        if (!api.list_of(no, sid, t)) return err_rsp(out.data(), unsigned(Err::NotFound));
        const std::size_t n = side_encode(c.id.fp, sid, t, out.first<kSideMax>());
        out[0] = 0;
        return n;
    }
    return err_rsp(out.data(), unsigned(Err::NotFound));
}
}  // namespace detail

// Api: size_t numbers(span<uint16_t>, bool every) (every entry: Store::all_numbers; else the leads: Store::numbers), bool list_of(uint16_t, uint32_t& sid, ListTag&) (optional: TAG), bool get(uint16_t, Card&), Err rename(uint16_t, string_view), Err remove(uint16_t),
// Err set_id(uint16_t, uint16_t vid, uint16_t pid), Err merge_into(uint16_t src, uint16_t dst) (optional: MERGE).
// `p` was length-checked by the dispatcher; `out` holds at least 58 bytes. Returns the response size.
template <class Api>
std::size_t handle(Api& api, std::span<const std::uint8_t> p, std::span<std::uint8_t> out) {
    using detail::le16;
    using detail::err_rsp;
    const std::uint16_t no = p.size() >= 3 ? le16(&p[1]) : std::uint16_t{0};
    switch (p[0]) {
    case kList:
        return detail::handle_list(api, p, out.data());
    case kGet:
    case kTag:
        return detail::handle_card_read(api, p, out);
    case kRename: {
        out[0] = std::uint8_t(api.rename(no, std::string_view(reinterpret_cast<const char*>(&p[3]), p.size() - 3)));
        out[1] = p[1]; out[2] = p[2];
        return 3;
    }
    case kSetId:
        out[0] = std::uint8_t(api.set_id(no, le16(&p[3]), le16(&p[5]))); out[1] = p[1]; out[2] = p[2];
        return 3;
    case kSteps:
    case kDeep: {   // one chunk of the card's Steps or Deep blob
        std::size_t n = 0;
        Err e = Err::NotFound;
        const auto dst = out.subspan(2, kChunk);
        if (p[0] == kSteps) {
            if constexpr (requires { api.steps_chunk(no, p[3], kChunk, dst, n); }) e = api.steps_chunk(no, p[3], kChunk, dst, n);
        } else {
            if constexpr (requires { api.deep_chunk(no, p[3], kChunk, dst, n); }) e = api.deep_chunk(no, p[3], kChunk, dst, n);
        }
        if (e != Err::Ok) return err_rsp(out.data(), unsigned(e));
        out[0] = 0; out[1] = p[3];
        return 2 + n;
    }
    case kProv: {
        if constexpr (requires { api.prov_of(std::uint16_t{}, std::declval<std::span<std::uint8_t, kSideProv>>(), bool{}); }) {
            const auto dst = out.subspan(1).first<kSideProv>();
            if (!api.prov_of(no, dst, p[3] != 0)) return err_rsp(out.data(), unsigned(Err::NotFound));
            out[0] = 0;
            std::size_t n = 1 + kSideProv;
            if constexpr (requires { api.spoof_name(dst, out.subspan(n, kProvName)); }) n += api.spoof_name(dst, out.subspan(n, kProvName));
            return n;
        }
        return err_rsp(out.data(), unsigned(Err::NotFound));
    }
    case kIdent: {
        if constexpr (requires { api.ident_of(std::uint16_t{}, std::declval<std::span<std::uint8_t, kSideIdent>>()); }) {
            if (!api.ident_of(no, out.subspan(1).first<kSideIdent>())) return err_rsp(out.data(), unsigned(Err::NotFound));
            out[0] = 0;
            return 1 + kSideIdent;
        }
        return err_rsp(out.data(), unsigned(Err::NotFound));
    }
    case kMerge:
        if constexpr (requires { api.merge_into(std::uint16_t{}, std::uint16_t{}); }) {
            out[0] = std::uint8_t(api.merge_into(no, le16(&p[3]))); out[1] = p[3]; out[2] = p[4];
            return 3;
        }
        return err_rsp(out.data(), unsigned(Err::Invalid));
    default:   // kDelete
        return err_rsp(out.data(), unsigned(api.remove(no)));
    }
}

}  // namespace k2::report_card::remote
