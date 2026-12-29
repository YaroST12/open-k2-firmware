// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/pd/emk_full.hpp"

#include <cstring>

namespace k2::emk_full {
namespace {

using emk_quirk::Kind;
using emk_quirk::Row;

constexpr std::uint16_t kSidPd = 0xFF00;
constexpr std::uint8_t kCmdIdentity = 1, kCmdSvids = 2, kCmdModes = 3;

Row ack(std::uint16_t svid, std::uint8_t cmd, std::span<const std::uint32_t> words, std::uint8_t sop) {
    return emk_quirk::svdm_row(svid, cmd, Kind::Ack, words, sop);
}

// Discover SVIDs ACK: two SVIDs a word, the first in the upper half, a zero half ends the list (cable_full's take_svids).
Row svids_row(const cable_full::Plug& p, std::uint8_t sop) {
    std::array<std::uint32_t, cable_full::kMaxSvids / 2 + 1> w{};
    const unsigned n = p.nsvid > cable_full::kMaxSvids ? cable_full::kMaxSvids : p.nsvid;
    for (unsigned i = 0; i < n; i++) w[i / 2] |= std::uint32_t(p.svid[i]) << (i % 2 == 0 ? 16 : 0);
    return ack(kSidPd, kCmdSvids, {w.data(), n / 2 + 1}, sop);
}

// Every answer of the read in storage order: put(row).
template <class Put>
void each_answer(const cable_full::Full& f, Put&& put) {
    const auto plug = [&](const cable_full::Plug& p, std::uint8_t sop) {
        if (!p.svids_ack) return;
        put(svids_row(p, sop));
        for (unsigned i = 0; i < p.nsvid && i < cable_full::kMaxSvids; i++)
            if ((p.mode_ack >> i) & 1u) put(ack(p.svid[i], kCmdModes, {&p.mode[i], 1}, sop));
    };
    plug(f.p1, emk_quirk::kSopP);
    if (f.id2_ack)
        put(ack(kSidPd, kCmdIdentity, {f.id2.data(), f.id2_n > f.id2.size() ? f.id2.size() : f.id2_n}, emk_quirk::kSopPP));
    plug(f.p2, emk_quirk::kSopPP);
}

bool is_ack_of(const Row& r, std::uint16_t svid, std::uint8_t cmd) {
    return r.kind == Kind::Ack && r.nreq == 0 && r.hdr_mask == emk_quirk::kSvdmMask && r.hdr_val == emk_quirk::svdm_req(svid, cmd);
}
// An ACK of Discover Modes for any SVID.
bool is_modes_ack(const Row& r) { return is_ack_of(r, static_cast<std::uint16_t>(r.hdr_val >> 16), kCmdModes); }

[[gnu::noinline]] Row row_at(std::span<const std::uint8_t> block, unsigned i) {
    Row r;
    std::memcpy(&r, block.data() + emk_quirk::kBlockHeader + i * emk_quirk::kRowBytes, emk_quirk::kRowBytes);
    return r;
}
unsigned rows_in(std::span<const std::uint8_t> block) {
    if (block.size() < emk_quirk::kBlockHeader) return 0;
    const std::size_t held = (block.size() - emk_quirk::kBlockHeader) / emk_quirk::kRowBytes;
    return block[2] < held ? block[2] : static_cast<unsigned>(held);
}

}  // namespace

std::size_t encode(const cable_full::Full& f, std::span<std::uint8_t> out, unsigned* dropped) {
    unsigned total = 0;
    each_answer(f, [&](const Row&) { total++; });
    const unsigned keep = total > emk_quirk::kMaxRows ? emk_quirk::kMaxRows : total;
    if (dropped != nullptr) *dropped = total - keep;
    const std::size_t len = emk_quirk::block_size(keep);
    if (keep == 0 || out.size() < len) return 0;
    out[0] = 0;
    out[1] = static_cast<std::uint8_t>(emk_quirk::Unmatched::Ignore);
    out[2] = static_cast<std::uint8_t>(keep);
    unsigned i = 0;
    each_answer(f, [&](const Row& r) {
        if (i < keep) std::memcpy(&out[emk_quirk::kBlockHeader + i++ * emk_quirk::kRowBytes], &r, emk_quirk::kRowBytes);
    });
    return len;
}

unsigned to_quirks(const cable_full::Full& f, emk_quirk::Quirks& out) {
    out = emk_quirk::Quirks{};
    unsigned dropped = 0;
    each_answer(f, [&](const Row& r) {
        if (!emk_quirk::add_row(out, r)) dropped++;
    });
    return dropped;
}

cable_full::Full from_quirks(const emk_quirk::Quirks& q) {
    cable_full::Full f;
    const unsigned n = q.count > emk_quirk::kMaxRows ? emk_quirk::kMaxRows : q.count;
    for (unsigned i = 0; i < n; i++) {   // identity and SVID lists first: the modes name an SVID in them
        const Row& r = q.rows[i];
        cable_full::Plug& p = (r.sop & emk_quirk::kSopP) != 0 ? f.p1 : f.p2;
        if (is_ack_of(r, kSidPd, kCmdSvids)) {
            p.svids_ack = f.valid = true;
            for (unsigned k = 0; k < 2u * r.nrep && p.nsvid < cable_full::kMaxSvids; k++) {
                const auto s = static_cast<std::uint16_t>(r.rep[k / 2] >> (k % 2 == 0 ? 16 : 0));
                if (s == 0) break;
                p.svid[p.nsvid++] = s;
            }
        } else if (r.sop == emk_quirk::kSopPP && is_ack_of(r, kSidPd, kCmdIdentity)) {
            f.id2_ack = f.valid = true;
            f.id2_n = r.nrep > f.id2.size() ? static_cast<std::uint8_t>(f.id2.size()) : r.nrep;
            for (unsigned k = 0; k < f.id2_n; k++) f.id2[k] = r.rep[k];
        }
    }
    for (unsigned i = 0; i < n; i++) {
        const Row& r = q.rows[i];
        if (!is_modes_ack(r)) continue;
        cable_full::Plug& p = (r.sop & emk_quirk::kSopP) != 0 ? f.p1 : f.p2;
        for (unsigned k = 0; k < p.nsvid; k++)
            if (p.svid[k] == static_cast<std::uint16_t>(r.hdr_val >> 16)) {
                p.mode_ack = static_cast<std::uint8_t>(p.mode_ack | (1u << k));
                p.mode[k] = r.nrep > 0 ? r.rep[0] : 0;
                break;
            }
    }
    return f;
}

bool discovery_only(std::span<const std::uint8_t> block) {
    if (block.empty()) return true;
    if (block.size() < emk_quirk::kBlockHeader || block[0] != 0 || block[1] != 0) return false;
    for (unsigned i = 0; i < rows_in(block); i++) {
        const Row r = row_at(block, i);
        if (!(is_ack_of(r, kSidPd, kCmdSvids) || is_modes_ack(r) || (r.sop == emk_quirk::kSopPP && is_ack_of(r, kSidPd, kCmdIdentity))))
            return false;
    }
    return true;
}

bool covers(std::span<const std::uint8_t> big, std::span<const std::uint8_t> small) {
    for (unsigned i = 0; i < rows_in(small); i++) {
        const Row r = row_at(small, i);
        unsigned k = 0;
        while (k < rows_in(big) && !(row_at(big, k) == r)) k++;
        if (k == rows_in(big)) return false;
    }
    return true;
}

}  // namespace k2::emk_full
