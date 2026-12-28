// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/pd/emk_quirk.hpp"

#include <bit>
#include <cstddef>
#include <type_traits>

#include "k2/core/lease.hpp"
#include "k2/pd/emrec.hpp"

namespace k2::emk_quirk {
namespace {

// The stored row is the struct as it lies in memory (little endian, no padding), so one copy moves it either way.
static_assert(sizeof(Row) == kRowBytes && std::has_unique_object_representations_v<Row> && std::endian::native == std::endian::little);
static_assert(offsetof(Row, kind) == 1 && offsetof(Row, nreq) == 2 && offsetof(Row, nrep) == 3 && offsetof(Row, hdr_val) == 4 &&
              offsetof(Row, hdr_mask) == 8 && offsetof(Row, req_val) == 12 && offsetof(Row, req_mask) == 20 && offsetof(Row, rep) == 28);

bool row_valid(const Row& r) {
    if ((r.sop & ~(kSopP | kSopPP)) != 0 || r.sop == 0) return false;
    if (static_cast<std::uint8_t>(r.kind) > static_cast<std::uint8_t>(Kind::Raw)) return false;
    if (r.nreq > kMaxReqVdos || r.nrep > kMaxWords) return false;
    return r.kind != Kind::Raw || r.nrep >= 1;
}

}  // namespace

std::size_t encode(const Quirks& q, std::span<std::uint8_t> out) {
    const unsigned count = q.count > kMaxRows ? kMaxRows : q.count;
    const std::size_t need = block_size(count);
    if (out.size() < need) return 0;
    out[0] = q.flags;
    out[1] = static_cast<std::uint8_t>(q.unmatched);
    out[2] = static_cast<std::uint8_t>(count);
    __builtin_memcpy(out.data() + kBlockHeader, q.rows.data(), count * kRowBytes);
    return need;
}

bool decode(std::span<const std::uint8_t> raw, Quirks& out) {
    if (raw.size() < kBlockHeader || raw[2] > kMaxRows || raw.size() != block_size(raw[2])) return false;
    if ((raw[0] & ~kQFlagsKnown) != 0 || raw[1] > static_cast<std::uint8_t>(Unmatched::NotSupported)) return false;
    Quirks q;
    q.flags = raw[0];
    q.unmatched = static_cast<Unmatched>(raw[1]);
    q.count = raw[2];
    __builtin_memcpy(q.rows.data(), raw.data() + kBlockHeader, q.count * kRowBytes);
    for (unsigned i = 0; i < q.count; i++)
        if (!row_valid(q.rows[i])) return false;
    out = q;
    return true;
}

// Built-in identities with extra behaviour; every other id answers Discover Identity only.
void builtin_quirks(unsigned id, Quirks& out) {
    out = Quirks{};
    if (id == emrec::kLenovoId || id == emrec::kLenovo140Id || id == emrec::kLenovo150Id || id == emrec::kLenovo170Id)
        add_row(out, svdm_row(0xFF00, 2, Kind::Nak));   // Discover SVIDs: the slim-tip cable NAKs it; assumed for ids 9..11
}

std::size_t encode_seen(const SeenLog& log, unsigned index, std::span<std::uint8_t> out) {
    if (out.size() < 4) return 0;
    const std::uint32_t total = log.total() > 0xFFFFu ? 0xFFFFu : log.total();
    out[0] = 0;
    out[1] = static_cast<std::uint8_t>(total);
    out[2] = static_cast<std::uint8_t>(total >> 8);
    out[3] = static_cast<std::uint8_t>(log.size());
    if (index == kSeenTotals) return 4;
    Seen s;
    if (!log.get(index, s)) {
        out[0] = 3;
        return 1;
    }
    const std::size_t len = 8 + 4u * s.n;
    if (out.size() < len) return 0;
    out[4] = s.sop;
    out[5] = s.n;
    out[6] = static_cast<std::uint8_t>(s.header);
    out[7] = static_cast<std::uint8_t>(s.header >> 8);
    for (unsigned i = 0; i < s.n; i++) k2::le::put32(&out[8 + 4 * i], s.w[i]);
    return len;
}

}  // namespace k2::emk_quirk
