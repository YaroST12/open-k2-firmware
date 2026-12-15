// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD Spec result record, version 7 (spec_record.hpp has the layout).
#include "k2/chargertest/spec_record.hpp"

namespace k2::specsec::rec {

namespace {

// The common-limit index of a cell's (lo, hi), 0 = none.
unsigned limit_index(sc::Check c, const Cell& cell) {
    unsigned k = 0;
    for (const CommonLimit& l : kCommonLimits) {
        if (l.check != c) continue;
        ++k;
        if (l.lo == cell.lo && l.hi == cell.hi) return k;
    }
    return 0;
}

constexpr bool cell_ends(std::uint8_t code) {
    const auto v = static_cast<sc::Verdict>(code & 7u);
    return v == sc::Verdict::Pending || v == sc::Verdict::Skip;
}
constexpr bool row_measured(std::uint8_t code) {
    const auto v = static_cast<sc::Verdict>(code & 7u);
    return v == sc::Verdict::Pass || v == sc::Verdict::Fail || v == sc::Verdict::Unverified;
}

// A bounds-checked reader over [0, n).
struct Rd {
    const std::uint8_t* w;
    std::size_t n, o;
    bool ok = true;
    std::uint8_t u8() {
        if (o >= n) { ok = false; return 0; }
        return w[o++];
    }
    std::uint32_t leb() {
        std::uint32_t v = 0;
        for (unsigned s = 0; s < 35; s += 7) {
            const std::uint8_t b = u8();
            v |= std::uint32_t(b & 0x7F) << s;
            if (!(b & 0x80)) return v;
        }
        ok = false;
        return 0;
    }
    std::int16_t zig() {
        const std::uint32_t v = leb();
        return static_cast<std::int16_t>(static_cast<std::int32_t>(v >> 1) ^ -static_cast<std::int32_t>(v & 1));
    }
};

// One cell from the reader (the record's bytes), pending when id is absent.
Cell read_cell(Rd& r, std::size_t id, std::uint16_t* fails) {
    Cell c;
    c.code = r.u8();
    if (fails) *fails = 0;
    if (cell_ends(c.code)) return c;
    const std::uint32_t f = r.leb();
    if (fails) *fails = static_cast<std::uint16_t>(f > 0xFFFF ? 0xFFFF : f);
    c.fails = static_cast<std::uint8_t>(f > 255 ? 255 : f);
    const std::uint8_t m = r.u8();
    if (m & 1) c.value = r.zig();
    if (m & 2) c.lo = r.zig();
    if (m & 4) c.hi = r.zig();
    if (m & 8) c.n = static_cast<std::uint16_t>(r.leb());
    if (m & 16) c.a = r.u8();
    if (m & 32) c.b = r.u8();
    if (const unsigned k = m >> 6; k && id < sc::kChecks) {
        if (const CommonLimit* l = common_limit(sc::Check(id), k)) {
            c.lo = l->lo; c.hi = l->hi;
        } else {
            r.ok = false;   // an index this table does not have
        }
    }
    return c;
}

// The columns (as a mask) row id takes under the record's kinds.
std::uint16_t row_cols(std::size_t id, std::uint32_t kinds) {
    std::uint16_t m = 0;
    const std::uint8_t cols = sc::kDefs[id].cols;
    for (std::size_t c = 0; c < sc::kCols; ++c)
        if (cols & sc::col_bit(static_cast<std::uint8_t>(kinds >> (2 * c) & 3u), c)) m = static_cast<std::uint16_t>(m | 1u << c);
    return m;
}

}  // namespace

std::size_t write(const Head& h, CellOf cell, FailsOf fails, const void* ctx, const sc::Matrix* mx, std::span<const std::uint8_t> prov,
                  std::span<std::uint8_t> out, const sc::ProbeLists* pl) {
    std::size_t o = 0;
    bool ok = true;
    const auto put = [&](std::uint8_t v) { if (o < out.size()) out[o] = v; else ok = false; ++o; };
    const auto leb = [&](std::uint32_t v) { while (v >= 0x80) { put(static_cast<std::uint8_t>(v | 0x80)); v >>= 7; } put(static_cast<std::uint8_t>(v)); };
    const auto zig = [&](std::int16_t v) { leb(static_cast<std::uint32_t>((v << 1) ^ (v >> 15)) & 0xFFFFu); };
    const bool with_prov = prov.size() == kProv;
    const std::size_t pl_n = pl ? pl->size() : 0;
    put(kVer); put(static_cast<std::uint8_t>(static_cast<unsigned>(h.end) | (h.unconfirmed ? 0x80u : 0u))); put(h.why);
    put(static_cast<std::uint8_t>(h.families & 0xFF)); put(static_cast<std::uint8_t>(h.families >> 8));
    put(h.cable_id); put(h.cable_ma50); put(h.cable_mv1000); put(h.rev); put(h.notes);
    put(static_cast<std::uint8_t>((with_prov ? kFlagProv : 0) | (mx ? kFlagMatrix : 0) | (pl_n ? kFlagLists : 0)));
    put(static_cast<std::uint8_t>(h.seq & 0xFF)); put(static_cast<std::uint8_t>(h.seq >> 8));
    put(static_cast<std::uint8_t>(kIdBytes));
    // presence: every id with a judged or skipped cell (pending ones are left out)
    std::array<std::uint8_t, kIdBytes> present{}, rows{};   // rows: the measured ones (a matrix row when the check takes columns)
    const auto bit = [](const std::array<std::uint8_t, kIdBytes>& m, std::size_t id) { return (m[id / 8] >> (id % 8) & 1u) != 0; };
    for (std::size_t id = 0; id < sc::kChecks; ++id) {
        const std::uint8_t code = cell(ctx, id).code;
        const auto b = static_cast<std::uint8_t>(1u << (id % 8));
        if ((code & 7u) != static_cast<unsigned>(sc::Verdict::Pending)) present[id / 8] |= b;
        if (row_measured(code)) rows[id / 8] |= b;
    }
    for (const std::uint8_t b : present) put(b);
    const std::uint32_t kinds = mx ? mx->kinds : 0;
    for (std::size_t i = 0; i < kKindBytes; ++i) put(static_cast<std::uint8_t>(kinds >> (8 * i)));
    if (with_prov)
        for (const std::uint8_t b : prov) put(b);
    for (std::size_t id = 0; ok && id < sc::kChecks; ++id) {
        if (!bit(present, id)) continue;
        const Cell c = cell(ctx, id);
        put(c.code);
        if (cell_ends(c.code)) continue;
        leb(fails ? fails(ctx, id) : c.fails);
        const unsigned k = limit_index(sc::Check(id), c);
        const bool lo = !k && c.lo != 0, hi = !k && c.hi != 0;
        put(static_cast<std::uint8_t>((c.value != 0) | lo << 1 | hi << 2 | (c.n != 0) << 3 | (c.a != 0) << 4 | (c.b != 0) << 5 | k << 6));
        if (c.value != 0) zig(c.value);
        if (lo) zig(c.lo);
        if (hi) zig(c.hi);
        if (c.n != 0) leb(c.n);
        if (c.a != 0) put(c.a);
        if (c.b != 0) put(c.b);
    }
    for (std::size_t i = 0; ok && i < pl_n; ++i) put(pl->at(i));
    if (mx && ok) {
        std::uint32_t acc = 0;
        unsigned bits = 0;
        for (std::size_t id = 0; id < sc::kChecks; ++id) {
            if (!bit(rows, id)) continue;
            const std::uint16_t cols = row_cols(id, kinds);
            for (std::size_t c = 0; c < sc::kCols; ++c) {
                if (!(cols >> c & 1u)) continue;
                acc |= std::uint32_t(mx->at(sc::Check(id), c)) << bits;
                bits += 2;
                if (bits == 8) { put(static_cast<std::uint8_t>(acc)); acc = 0; bits = 0; }
            }
        }
        if (bits) put(static_cast<std::uint8_t>(acc));
    }
    return ok ? o : 0;
}

bool parse(const std::uint8_t* w, std::size_t n, Index& ix) {
    if (n < kHead + 1 || w[0] != kVer) return false;
    Rd r{w, n, 1};
    const std::uint8_t e = r.u8();
    ix.head.end = static_cast<End>(e & 0x7F);
    ix.head.unconfirmed = (e & 0x80) != 0;
    ix.head.why = r.u8();
    ix.head.families = static_cast<std::uint16_t>(r.u8() | r.u8() << 8);
    ix.head.cable_id = r.u8(); ix.head.cable_ma50 = r.u8(); ix.head.cable_mv1000 = r.u8(); ix.head.rev = r.u8(); ix.head.notes = r.u8();
    ix.flags = r.u8();
    ix.head.seq = static_cast<std::uint16_t>(r.u8() | r.u8() << 8);
    if ((e & 0x7F) > kEndMax || (ix.flags & ~(kFlagProv | kFlagMatrix | kFlagLists)) || (ix.head.families & ~sc::kFamAll) ||
        ix.head.cable_id > sc::kCableRefused)
        return false;
    const std::size_t nid = r.u8();
    if (nid > kMaxIdBytes || r.o + nid > n) return false;
    ix.nid = static_cast<std::uint8_t>(nid);
    ix.ids = w + r.o;
    r.o += nid;
    bool unknown = false;   // a newer writer's ids: their cells are skipped, the matrix is not checked to its end
    for (std::size_t id = sc::kChecks; id < 8 * nid; ++id) unknown = unknown || ix.has(id);
    ix.kinds = 0;
    for (std::size_t i = 0; i < kKindBytes; ++i) ix.kinds |= std::uint32_t(r.u8()) << (8 * i);
    ix.prov_at = 0;
    if (ix.flags & kFlagProv) { ix.prov_at = r.o; r.o += kProv; }
    if (!r.ok || r.o > n) return false;
    ix.cells_at = r.o;
    std::size_t rows_bits = 0;
    for (std::size_t id = 0; id < 8 * nid && r.ok; ++id) {
        if (!ix.has(id)) continue;
        const std::size_t at = r.o;
        const Cell c = read_cell(r, id, nullptr);
        if (static_cast<unsigned>(c.verdict()) > static_cast<unsigned>(sc::Verdict::Unverified) ||
            static_cast<unsigned>(c.skip()) > static_cast<unsigned>(sc::Skip::NoSce))
            return false;
        if (id < sc::kChecks && row_measured(w[at])) {
            const std::uint16_t cols = row_cols(id, ix.kinds);
            for (std::size_t k = 0; k < sc::kCols; ++k) rows_bits += 2 * (cols >> k & 1u);
        }
    }
    if (!r.ok) return false;
    ix.lists_at = 0;
    if (ix.flags & kFlagLists) {   // len, then at least the head; the counts' entries within len
        if (r.o + sc::kPlHead > n) return false;
        const std::size_t len = w[r.o], nt = w[r.o + 1] & 15u, ns = w[r.o + 1] >> 4;
        if (len + 1 < sc::kPlHead + nt * sc::kPlToggle + ns * sc::kPlSpan || r.o + 1 + len > n) return false;
        ix.lists_at = r.o;
        r.o += 1 + len;
    }
    ix.matrix_at = 0;
    if (ix.flags & kFlagMatrix) {
        ix.matrix_at = r.o;
        const std::size_t bytes = (rows_bits + 7) / 8;
        if (unknown) return n >= r.o + bytes;
        return n == r.o + bytes;
    }
    return r.o == n;
}

namespace {
// The head's offsets without the whole walk (the record parsed once already: cell() runs per painted row).
bool quick(const std::uint8_t* w, std::size_t n, Index& ix) {
    if (n < kHead + 1 || w[0] != kVer) return false;
    const std::size_t nid = w[kHead];
    std::size_t o = kHead + 1;
    if (nid > kMaxIdBytes || o + nid + kKindBytes > n) return false;
    ix.nid = static_cast<std::uint8_t>(nid);
    ix.ids = w + o;
    o += nid;
    ix.kinds = std::uint32_t(w[o]) | std::uint32_t(w[o + 1]) << 8 | std::uint32_t(w[o + 2]) << 16;
    o += kKindBytes;
    ix.flags = w[10];
    if (ix.flags & kFlagProv) o += kProv;
    ix.cells_at = o;
    return o <= n;
}
}  // namespace

Cell cell(const std::uint8_t* w, std::size_t n, std::size_t id, std::uint16_t* fails) {
    if (fails) *fails = 0;
    Index ix;
    if (!quick(w, n, ix) || !ix.has(id)) return Cell{};
    Rd r{w, n, ix.cells_at};
    for (std::size_t k = 0; k < id; ++k)
        if (ix.has(k)) read_cell(r, k, nullptr);
    return read_cell(r, id, fails);
}

void sweep_bits(const std::uint8_t* w, std::size_t n, std::uint16_t& pass, std::uint16_t& fail) {
    pass = fail = 0;
    for (std::size_t col = 0; col < sc::kCols; ++col) {
        const auto m = sweep_at(w, n, col);
        const auto bit = std::uint16_t(1u << (col + 1));
        if (m == sc::Mx::Fail) fail |= bit;
        else if (m == sc::Mx::Pass) pass |= bit;
    }
}

sc::Mx sweep_at(const std::uint8_t* w, std::size_t n, std::size_t col) {
    Index ix;
    if (col >= sc::kCols || !parse(w, n, ix) || !ix.matrix_at) return sc::Mx::Na;
    const unsigned kind = ix.kinds >> (2 * col) & 3u;
    if (kind != sc::kColKindPps && kind != sc::kColKindAvs) return sc::Mx::Na;
    const bool pps = kind == sc::kColKindPps, epr = !pps && col >= 7;
    static constexpr sc::Check kPps[] = {sc::Check::PpsRange, sc::Check::PpsGain, sc::Check::PpsStep, sc::Check::PpsTrack};
    static constexpr sc::Check kAvs[] = {sc::Check::AvsRange, sc::Check::AvsGain, sc::Check::AvsStep, sc::Check::AvsTrack};
    bool pass = false, skip = false;
    for (std::size_t i = 0; i < 4; ++i) {
        const sc::Check c = pps ? kPps[i] : epr ? sc::eavs_of(kAvs[i]) : kAvs[i];
        switch (matrix_at(w, n, static_cast<std::size_t>(c), col)) {
            case sc::Mx::Fail: return sc::Mx::Fail;
            case sc::Mx::Pass: pass = true; break;
            case sc::Mx::Skip: skip = true; break;
            case sc::Mx::Na: break;
        }
    }
    return pass ? sc::Mx::Pass : skip ? sc::Mx::Skip : sc::Mx::Na;
}

sc::Mx matrix_at(const std::uint8_t* w, std::size_t n, std::size_t id, std::size_t col) {
    Index ix;
    if (!parse(w, n, ix) || !ix.matrix_at || id >= sc::kChecks || col >= sc::kCols || !ix.has(id)) return sc::Mx::Na;
    std::size_t bit = 0;
    {
        Rd r{w, n, ix.cells_at};
        for (std::size_t k = 0; k < sc::kChecks; ++k) {
            if (!ix.has(k)) continue;
            const std::uint8_t code = w[r.o];
            read_cell(r, k, nullptr);
            if (!row_measured(code)) {
                if (k == id) return sc::Mx::Na;
                continue;
            }
            const std::uint16_t cols = row_cols(k, ix.kinds);
            for (std::size_t c = 0; c < sc::kCols; ++c) {
                if (!(cols >> c & 1u)) continue;
                if (k == id && c == col) {
                    const std::size_t at = ix.matrix_at + bit / 8;
                    const auto m = at < n ? static_cast<sc::Mx>(w[at] >> (bit % 8) & 3u) : sc::Mx::Na;
                    // An inferred-limit check never fails a cell (result.hpp Matrix::add); a record from before that rule reads measured.
                    return m == sc::Mx::Fail && sc::kDefs[id].inferred ? sc::Mx::Pass : m;
                }
                bit += 2;
            }
            if (k == id) return sc::Mx::Na;
        }
    }
    return sc::Mx::Na;
}


}  // namespace k2::specsec::rec
