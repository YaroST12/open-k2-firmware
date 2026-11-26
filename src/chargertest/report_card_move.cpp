// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/chargertest/report_card_move.hpp"

#include <memory>

namespace k2::report_card {

namespace {
struct Ent {
    std::uint32_t fp, stamp, at;
    std::uint16_t card_no, len;
};
static_assert(sizeof(Ent) * (kMaxCards + 1) <= kMoveIndex);

bool is_card(const ringlog::Record& r) {
    return r.type == kRecCard && (r.len == kRecBytes || (r.len > kRecBytes && deep::blob_valid({r.data + kRecBytes, r.len - kRecBytes})));
}

struct Index {
    Ent* e;
    unsigned n = 0;
    int by_fp(std::uint32_t fp) const {
        for (unsigned i = 0; i < n; ++i)
            if (e[i].fp == fp) return int(i);
        return -1;
    }
    unsigned lowest() const {
        unsigned lo = 0;
        for (unsigned i = 1; i < n; ++i)
            if (e[i].stamp < e[lo].stamp) lo = i;
        return lo;
    }
    [[gnu::noinline]] void card(const ringlog::Record& r) {
        Card c;
        if (!decode_card({r.data + 8, kPayload}, c) || c.id.fp == 0) return;
        const Ent x{c.id.fp, detail::get32(r.data), r.at, std::uint16_t(c.format >= kFormat ? 0x8000u | c.card_no : c.card_no), r.len};
        if (const int i = by_fp(x.fp); i >= 0) e[i] = x;
        else if (n < kMaxCards) e[n++] = x;
        else if (const unsigned lo = lowest(); x.stamp > e[lo].stamp) e[lo] = x;
    }
    void gone(std::uint32_t fp) {
        if (const int i = by_fp(fp); i >= 0) e[i] = e[--n];
    }
    // Newest first.
    void sort() {
        for (unsigned i = 1; i < n; ++i)
            for (unsigned j = i; j > 0 && e[j - 1].stamp < e[j].stamp; --j) {
                const Ent t = e[j];
                e[j] = e[j - 1];
                e[j - 1] = t;
            }
    }
    // The old reader's rule: a duplicate number stays with the current-format card, then the higher stamp (bit 15: current).
    void renumber() {
        std::uint16_t top = 0;
        for (unsigned i = 0; i < n; ++i)
            if ((e[i].card_no & 0x7FFF) > top) top = e[i].card_no & 0x7FFF;
        for (const std::uint16_t cur : {std::uint16_t(0x8000), std::uint16_t(0)})
            for (unsigned i = 0; i < n; ++i) {
                if ((e[i].card_no & 0x8000) != cur) continue;
                const std::uint16_t no = e[i].card_no & 0x7FFF;
                bool dup = false;
                for (unsigned j = 0; j < n && !dup; ++j)
                    dup = j != i && (e[j].card_no & 0x4000) && (e[j].card_no & 0x3FFF) == no;
                if (dup) {
                    top = std::uint16_t(top + 1) ? std::uint16_t(top + 1) : top;
                    e[i].card_no = std::uint16_t(0x4000 | top);
                } else {
                    e[i].card_no = std::uint16_t(0x4000 | no);   // 0x4000: number settled
                }
            }
        for (unsigned i = 0; i < n; ++i) e[i].card_no &= 0x3FFF;
    }
};
}  // namespace

RingMove move_ring(const ringlog::Ring& ring, Store& to, std::span<std::uint8_t> index) {
    RingMove m;
    void* p = index.data();
    std::size_t room = index.size();
    if (!std::align(alignof(Ent), kMoveIndex, p, room)) {   // the caller's span may start anywhere (the arena past an odd work size)
        m.err = Err::Invalid;
        return m;
    }
    Index ix{static_cast<Ent*>(p)};
    ring.each([&ix](const ringlog::Record& r) {
        if (r.type == kRecGone && r.len == 4) ix.gone(detail::get32(r.data));
        else if (is_card(r)) ix.card(r);
        return true;
    });
    ix.sort();
    ix.renumber();
    unsigned deep = 0;
    for (unsigned i = 0; i < ix.n; ++i) {
        const Ent& e = ix.e[i];
        std::span<const std::uint8_t> rec;
        ring.each([&](const ringlog::Record& r) {   // the record at e.at (its bytes are memory-mapped)
            if (r.at != e.at) return true;
            rec = {r.data, r.len};
            return false;
        }, false);
        if (rec.size() < kRecBytes) continue;
        if (rec.size() > kRecBytes && ++deep > kMaxDeep) rec = rec.first(kRecBytes);
        if (const Err err = to.adopt(e.card_no, rec); err != Err::Ok) {
            m.err = err;
            return m;
        }
        ++m.cards;
    }
    m.err = to.adopt_end();
    return m;
}

}  // namespace k2::report_card
