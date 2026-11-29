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
//                                    sid says which entries are one charger.
//   DEEP    req [7, no u16, chunk]   rsp [err, chunk, bytes...]               the card's Deep block (report_card_deep.hpp: bits u16 then
//                                    the bit stream; sweep error bands, spec cells, Xiaomi section), kChunk bytes per chunk as STEPS;
//                                    NotFound for a card without one, Invalid past its end.
// err: report_card::Err (0 Ok, 1 Invalid, 2 NotFound, 3 Flash, 4 Full) or kCardsErrBusy (a charger test runs).
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "k2/chargertest/report_card.hpp"
#include "k2/chargertest/list_tag.hpp"
#include "k2/chargertest/report_card_store.hpp"

namespace k2::report_card::remote {

inline constexpr std::uint8_t kList = 0, kGet = 1, kRename = 2, kDelete = 3, kSetId = 4, kSteps = 5, kTag = 6, kDeep = 7;
inline constexpr std::uint8_t kErrBusy = 5;
inline constexpr std::size_t kChunk = 48;
inline constexpr std::size_t kListPage = 27;   // card numbers per LIST response: 3 + 2 * 27 = 57 <= 58
inline constexpr unsigned kChunks = (kPayload + kChunk - 1) / kChunk;
static_assert(kChunk + 2 <= 58, "a chunk fits one response payload (kMaxRspPayload)");
static_assert(kSideMax <= 58, "a sidecar (without its version byte, behind the status byte) fits one response payload");

// Api: size_t numbers(span<uint16_t>, bool every) (every entry: Store::all_numbers; else the leads: Store::numbers), bool list_of(uint16_t, uint32_t& sid, ListTag&) (optional: TAG), bool get(uint16_t, Card&), Err rename(uint16_t, string_view), Err remove(uint16_t),
// Err set_id(uint16_t, uint16_t vid, uint16_t pid).
// `p` was length-checked by the dispatcher; `out` holds at least 58 bytes. Returns the response size.
template <class Api>
std::size_t handle(Api& api, std::span<const std::uint8_t> p, std::span<std::uint8_t> out) {
    auto le16 = [](const std::uint8_t* q) { return std::uint16_t(q[0] | (q[1] << 8)); };
    auto err = [&out](unsigned e) { out[0] = std::uint8_t(e); return std::size_t{1}; };
    switch (p[0]) {
    case kList: {
        std::array<std::uint16_t, kMaxCards> all{};
        const std::size_t total = api.numbers(all, p.size() > 2 && (p[2] & 1));   // flags bit0: every list of a charger, else its lead only
        const std::size_t off = p.size() > 1 ? p[1] : 0;
        const std::size_t n = off >= total ? 0 : (total - off < kListPage ? total - off : kListPage);
        out[0] = 0; out[1] = std::uint8_t(total); out[2] = std::uint8_t(n);
        for (std::size_t i = 0; i < n; ++i) { out[3 + 2 * i] = std::uint8_t(all[off + i]); out[4 + 2 * i] = std::uint8_t(all[off + i] >> 8); }
        return 3 + 2 * n;
    }
    case kGet: {
        Card c;
        if (p[3] >= kChunks) return err(unsigned(Err::Invalid));
        if (!api.get(le16(&p[1]), c)) return err(unsigned(Err::NotFound));
        std::array<std::uint8_t, kMaxRecord> rec{};
        encode_card(rec, c);
        const std::size_t at = std::size_t(p[3]) * kChunk, n = kPayload - at < kChunk ? kPayload - at : kChunk;
        out[0] = 0; out[1] = p[3];
        for (std::size_t i = 0; i < n; ++i) out[2 + i] = rec[4 + at + i];
        return 2 + n;
    }
    case kRename: {
        const Err e = api.rename(le16(&p[1]), std::string_view(reinterpret_cast<const char*>(&p[3]), p.size() - 3));
        out[0] = std::uint8_t(e); out[1] = p[1]; out[2] = p[2];
        return 3;
    }
    case kSetId:
        out[0] = std::uint8_t(api.set_id(le16(&p[1]), le16(&p[3]), le16(&p[5]))); out[1] = p[1]; out[2] = p[2];
        return 3;
    case kSteps: {
        if constexpr (requires {
                          api.steps_chunk(std::uint16_t{}, std::uint8_t{}, std::size_t{}, std::span<std::uint8_t>{},
                                          std::declval<std::size_t&>());
                      }) {
            std::size_t n = 0;
            const Err e = api.steps_chunk(le16(&p[1]), p[3], kChunk, out.subspan(2, kChunk), n);
            if (e != Err::Ok) return err(unsigned(e));
            out[0] = 0; out[1] = p[3];
            return 2 + n;
        }
        return err(unsigned(Err::NotFound));
    }
    case kDeep: {
        if constexpr (requires {
                          api.deep_chunk(std::uint16_t{}, std::uint8_t{}, std::size_t{}, std::span<std::uint8_t>{},
                                         std::declval<std::size_t&>());
                      }) {
            std::size_t n = 0;
            const Err e = api.deep_chunk(le16(&p[1]), p[3], kChunk, out.subspan(2, kChunk), n);
            if (e != Err::Ok) return err(unsigned(e));
            out[0] = 0; out[1] = p[3];
            return 2 + n;
        }
        return err(unsigned(Err::NotFound));
    }
    case kTag: {
        if constexpr (requires { api.list_of(std::uint16_t{}, std::declval<std::uint32_t&>(), std::declval<ListTag&>()); }) {
            Card c;
            std::uint32_t sid = 0;
            ListTag t;
            const std::uint16_t no = le16(&p[1]);
            if (!api.get(no, c) || !api.list_of(no, sid, t)) return err(unsigned(Err::NotFound));
            std::array<std::uint8_t, kSideMax> b{};
            const std::size_t n = side_encode(c.id.fp, sid, t, b);
            out[0] = 0;
            for (std::size_t i = 1; i < n; ++i) out[i] = b[i];
            return n;
        }
        return err(unsigned(Err::NotFound));
    }
    default:   // kDelete
        return err(unsigned(api.remove(le16(&p[1]))));
    }
}

}  // namespace k2::report_card::remote
