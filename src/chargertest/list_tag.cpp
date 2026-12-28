// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/chargertest/list_tag.hpp"

#include <algorithm>

#include "k2/core/round.hpp"
#include "k2/core/strpack.hpp"
#include "k2/chargertest/text_out.hpp"

namespace k2::report_card {

namespace {
constexpr std::uint32_t fnv(std::uint32_t h, std::uint8_t b) { return (h ^ b) * 16777619u; }
constexpr std::uint32_t fnv32(std::uint32_t h, std::uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) h = fnv(h, std::uint8_t(v >> (8 * i)));
    return h;
}
void put16(std::uint8_t* p, std::uint16_t v) { __builtin_memcpy(p, &v, 2); }
void put32le(std::uint8_t* p, std::uint32_t v) { __builtin_memcpy(p, &v, 4); }
std::uint32_t get32le(const std::uint8_t* p) { std::uint32_t v; __builtin_memcpy(&v, p, 4); return v; }

using detail::Out;
}  // namespace

std::uint32_t normalise(std::uint32_t raw) {
    switch (raw >> 30) {
    case 0: {   // Fixed: the flags and the peak-current bits (29..20) go, the current stays within 3 A
        std::uint32_t ma10 = std::min<std::uint32_t>(raw & 0x3FFu, kClampMa / 10);
        return (raw & ~(0x3FFu << 20) & ~0x3FFu) | ma10;
    }
    case 3:
        switch ((raw >> 28) & 3) {
        case 0: {   // SPR PPS: power-limited bit and the reserved bits out, current within 3 A
            std::uint32_t ma50 = std::min<std::uint32_t>(raw & 0x7Fu, kClampMa / 50);
            return (raw & ~(0x7u << 25) & ~0x7Fu) | ma50;
        }
        case 2: {   // SPR AVS: both current fields within 3 A, the peak-current bits out
            std::uint32_t lo = std::min<std::uint32_t>(raw & 0x3FFu, kClampMa / 10), hi = std::min<std::uint32_t>((raw >> 10) & 0x3FFu, kClampMa / 10);
            return (raw & ~(0xFFu << 20) & ~0xFFFFFu) | (hi << 10) | lo;
        }
        default: return raw;   // EPR AVS: as listed
        }
    default: return raw;
    }
}

unsigned spr_count(const ListTag& t) {
    unsigned m = std::min<unsigned>(t.n, kSprSlots);
    while (m > 0 && t.pdo[m - 1] == 0) --m;
    return m;
}

bool ListTag::same_list(const ListTag& o) const {
    const unsigned m = spr_count(*this);
    if (m != spr_count(o)) return false;
    for (unsigned i = 0; i < m; ++i)
        if (normalise(pdo[i]) != normalise(o.pdo[i])) return false;
    return true;
}

ListTag make_list(std::span<const pd::Pdo> pdos, unsigned n, std::uint8_t cls) {
    ListTag t;
    t.n = std::uint8_t(std::min<std::size_t>({n, pdos.size(), t.pdo.size()}));
    t.cls = cls;
    std::uint32_t mw = 0;
    for (unsigned i = 0; i < t.n; ++i) {
        t.pdo[i] = pdos[i].raw;
        mw = std::max(mw, pdos[i].max_mw);
    }
    t.w = std::uint16_t(std::min<std::uint32_t>(round::mw_to_w(mw), 0xFFFFu));
    return t;
}

EprTake take_epr(ListTag& list, const pd::SourceCaps& caps, bool listed) {
    if (!caps.valid || !caps.epr || caps.epr_partial || caps.num_pdos <= kSprSlots) return EprTake::None;
    if (list.n > kSprSlots && (listed || !list.listed)) return EprTake::None;
    ListTag t = make_list(std::span<const pd::Pdo>(caps.pdos.data(), caps.num_pdos), caps.num_pdos, list.cls);
    t.listed = listed;
    if (list.n == 0 || !t.same_list(list)) return EprTake::Differs;
    list = t;
    return EprTake::Kept;
}

bool keep_epr(ListTag& now, const ListTag& stored) {
    if ((now.n > kSprSlots && (!now.listed || stored.listed)) || stored.n <= kSprSlots || now.cls != stored.cls || !now.same_list(stored)) return false;
    now = stored;
    return true;
}

namespace {
std::uint32_t list_hash32(const ListTag& t) {
    const unsigned m = spr_count(t);   // an old 1-7 word list hashes as before (no trailing empty slot was ever stored)
    std::uint32_t h = fnv(2166136261u, std::uint8_t(m));
    for (unsigned i = 0; i < m; ++i) h = fnv32(h, normalise(t.pdo[i]));
    return h;
}
}  // namespace

std::uint16_t list_hash(const ListTag& t) {
    const std::uint32_t h = list_hash32(t);
    return std::uint16_t(h ^ (h >> 16));
}

std::uint8_t cable_class(const Cable& c) {
    // The slim-tip cable alone: the 140 W one has the same VID / PID at 50 V, and like the other EPR ones files as a 5 A cable.
    if (c.vid == emrec::kLenovoVid && c.pid == emrec::kSlimTipPid && c.max_mv < 50000) return kClsLenovo;
    // A maker's lane by VID only for its 5 A cable: a 3 A one unlocks nothing.
    const bool five = c.max_ma > kClampMa;
    if ((five && c.vid == emrec::kXiaomiVid) || ((c.flags & kCableSpoofed) && c.kind == emrec::kXiaomi6aId)) return kClsXiaomi;
    if ((five && c.vid == emrec::kOnePlusVid) || ((c.flags & kCableSpoofed) && c.kind == emrec::kOnePlusId)) return kClsOnePlus;
    return five ? kClsFiveA : kClsPlain;
}

std::uint32_t stable_id(std::uint16_t vid, std::uint16_t pid, std::uint32_t xid, bool weak, const ListTag* list) {
    if (vid == 0 || vid == 0xFFFF) return 0;
    std::uint32_t h = fnv32(fnv(2166136261u, 'S'), vid);
    if (!weak) {
        if (pid != 0) h = fnv32(h, pid);
        else if (xid != 0) h = fnv32(fnv(h, 'X'), xid);
        else if (list != nullptr && spr_count(*list) != 0) h = fnv32(fnv(h, 'L'), list_hash32(*list));   // PID 0: the list names the model
        else return 0;
    } else if (pid != 0 && xid != 0) {
        h = fnv32(fnv32(h, pid), xid);
    } else if (pid == 0 && xid == 0 && list != nullptr && spr_count(*list) != 0) {
        h = fnv32(fnv(h, 'L'), list_hash32(*list));   // a shared VID with PID 0 (ISMARTWARE 0x2FE6): the same, VID and list
    } else {
        return 0;   // a chip maker's VID alone names no charger
    }
    return h ? h : 1;
}

namespace {
// The tail a version carries after its list; ~0 for a version this build does not know.
constexpr std::size_t tail_of(std::uint8_t v) { return v == 1 || v == 2 ? 0u : v == 3 ? kSideProv : v == 4 || v == 5 ? kSideTail : ~std::size_t(0); }
constexpr std::uint8_t version_of(std::size_t tail) { return tail == kSideTail ? 5 : tail == kSideProv ? 3 : 2; }
}  // namespace

std::size_t side_encode(std::uint32_t fp, std::uint32_t sid, const ListTag& t, std::span<std::uint8_t> out, std::span<const std::uint8_t> prov) {
    const std::uint8_t v = version_of(prov.size());
    const std::size_t tail = tail_of(v);
    const std::size_t len = kSideHead + 4u * t.n + tail;
    if (out.size() < len) return 0;
    out[0] = v; out[1] = t.cls; out[2] = t.n; out[3] = std::uint8_t((t.listed && t.n > kSprSlots ? 1 : 0) | (t.merged ? 2 : 0));
    put32le(&out[4], fp);
    put32le(&out[8], sid);
    put16(&out[12], t.w);
    for (unsigned i = 0; i < t.n; ++i) put32le(&out[kSideHead + 4u * i], t.pdo[i]);
    if (tail) std::copy(prov.begin(), prov.end(), out.begin() + std::ptrdiff_t(kSideHead + 4u * t.n));
    return len;
}

bool side_decode(std::span<const std::uint8_t> in, std::uint32_t& fp, std::uint32_t& sid, ListTag& t, std::span<const std::uint8_t>* prov) {
    if (in.size() < kSideHead || in[2] > pd::kMaxPdos) return false;
    const std::size_t list_end = kSideHead + 4u * in[2], tail = tail_of(in[0]);
    if (tail == ~std::size_t(0) || in.size() != list_end + tail) return false;
    if (prov) *prov = tail ? in.subspan(list_end, kSideProv) : std::span<const std::uint8_t>{};
    t = {};
    t.cls = in[1]; t.n = in[2];
    t.clamped = in[0] == 1;
    t.listed = t.n > kSprSlots && (in[3] & 1);
    t.merged = (in[3] & 2) != 0;
    fp = get32le(&in[4]);
    sid = get32le(&in[8]);
    t.w = std::uint16_t(in[12] | in[13] << 8);
    for (unsigned i = 0; i < t.n; ++i) t.pdo[i] = get32le(&in[kSideHead + 4u * i]);
    return true;
}

namespace {
// A sidecar's list length when its framing is sound (version, count, size), else 0.
std::size_t side_list_end(std::span<const std::uint8_t> in) {
    if (in.size() < kSideHead || in[2] > pd::kMaxPdos) return 0;
    const std::size_t end = kSideHead + 4u * in[2], tail = tail_of(in[0]);
    return tail != ~std::size_t(0) && in.size() == end + tail ? end : 0;
}
}  // namespace

std::span<const std::uint8_t> side_tail(std::span<const std::uint8_t> in, std::uint32_t fp) {
    const std::size_t end = side_list_end(in);
    if (end == 0 || in[0] < 3 || get32le(&in[4]) != fp) return {};
    return in.subspan(end);
}

std::span<const std::uint8_t> side_prov(std::span<const std::uint8_t> in, std::uint32_t fp) {
    const auto t = side_tail(in, fp);
    return t.empty() ? t : t.first(kSideProv);
}

std::span<const std::uint8_t> side_ident(std::span<const std::uint8_t> in, std::uint32_t fp) {
    const auto t = side_tail(in, fp);
    return t.size() == kSideTail ? t.subspan(kSideProv) : std::span<const std::uint8_t>{};
}

void ident_encode(pd::IdOut out, std::span<const std::uint32_t> vdos, std::span<std::uint8_t, kSideIdent> rec) {
    std::fill(rec.begin(), rec.end(), std::uint8_t(0));
    const std::size_t n = out == pd::IdOut::Ack ? std::min(vdos.size(), pd::kIdVdos) : 0u;
    rec[0] = kIdentVersion; rec[1] = std::uint8_t(out); rec[2] = std::uint8_t(n);
    for (std::size_t i = 0; i < n; ++i) put32le(&rec[4 + 4 * i], vdos[i]);
}

int side_with_prov(std::span<std::uint8_t> buf, std::size_t n, std::uint32_t fp, std::span<const std::uint8_t> prov) {
    const std::size_t end = n <= buf.size() ? side_list_end(buf.first(n)) : 0;
    const std::uint8_t v = version_of(prov.size());
    if (end == 0 || get32le(&buf[4]) != fp || v < 3 || buf.size() < end + prov.size()) return 0;
    if (buf[0] == 1) return -1;
    buf[0] = v;
    std::copy(prov.begin(), prov.end(), buf.begin() + std::ptrdiff_t(end));
    return int(end + prov.size());
}

namespace {
// The current a 3 A-clamped fixed level at `mv` really had: the card's own highest fixed current when it has one (never above
// what the tag's power allows at this voltage), else the tag's power alone. A card that says 3 A keeps 3 A: the tag's watts
// may be a 5 A PPS range's.
std::uint32_t unclamped_ma(const ListTag& t, const Card& c, std::uint32_t mv) {
    const std::uint32_t w_ma = t.w ? std::min<std::uint32_t>(5000u, (std::uint32_t(t.w) * 1000000u + mv / 2) / mv) : 0u;
    if (c.pd_ma == 0) return w_ma;
    return c.pd_ma > kClampMa && w_ma > kClampMa ? std::min<std::uint32_t>(c.pd_ma, w_ma) : c.pd_ma;
}
void set_fixed_ma(std::uint32_t& w, std::uint32_t ma) {
    if (ma > kClampMa) w = (w & ~0x3FFu) | std::min<std::uint32_t>(ma / 10u, 0x3FFu);
}
}  // namespace

void unclamp_v1(ListTag& t, const Card& c) {
    if (!t.clamped) return;
    const unsigned nr = std::min<unsigned>(c.n_ranges, kMaxRanges);
    int top_spr = -1;
    std::uint32_t top_spr_mv = 0;
    for (unsigned i = 0; i < t.n && i < t.pdo.size(); ++i) {
        std::uint32_t w = t.pdo[i];
        if ((w >> 30) == 0) {
            const std::uint32_t mv = ((w >> 10) & 0x3FFu) * 50u;
            const std::uint32_t ma = (w & 0x3FFu) * 10u;
            if (mv > 20000u) {
                if (ma == kClampMa) set_fixed_ma(t.pdo[i], unclamped_ma(t, c, mv));
            } else if (mv > top_spr_mv) {
                top_spr = int(i);
                top_spr_mv = mv;
            }
        } else if ((w >> 30) == 3) {
            const unsigned sub = (w >> 28) & 3u;
            for (unsigned r = 0; r < nr; ++r) {
                if (c.range[r].pos != i + 1 || c.range[r].ma == 0) continue;
                if (sub == 0 && c.range[r].ma > (w & 0x7Fu) * 50u) {
                    t.pdo[i] = (w & ~0x7Fu) | std::min<std::uint32_t>(c.range[r].ma / 50u, 0x7Fu);
                } else if (sub == 2 && c.range[r].ma > ((w >> 10) & 0x3FFu) * 10u) {
                    t.pdo[i] = (w & ~(0x3FFu << 10)) | (std::min<std::uint32_t>(c.range[r].ma / 10u, 0x3FFu) << 10);
                }
                break;
            }
        }
    }
    if (top_spr >= 0 && top_spr_mv > 0) {
        std::uint32_t& w = t.pdo[unsigned(top_spr)];
        if ((w & 0x3FFu) * 10u == kClampMa) set_fixed_ma(w, unclamped_ma(t, c, top_spr_mv));
    }
    t.clamped = false;
}

void to_source_caps(const ListTag& t, pd::SourceCaps& out, std::uint8_t spec_rev) {
    out = pd::SourceCaps{};
    if (t.n == 0) return;
    out.valid = true;
    out.num_pdos = std::uint8_t(std::min<std::size_t>(t.n, out.pdos.size()));
    out.spec_rev = spec_rev ? spec_rev : 2;
    out.epr = out.num_pdos > 7;
    for (unsigned i = 0; i < out.num_pdos; ++i) out.pdos[i] = pd::decode_pdo(t.pdo[i]);
}

ListDiff diff_lists(const ListTag& last, const ListTag& now) {
    ListDiff d;
    const unsigned ln = spr_count(last), nn = spr_count(now);
    for (unsigned i = 0; i < std::max(ln, nn); ++i) {
        const std::uint32_t a = i < ln ? normalise(last.pdo[i]) : 0, b = i < nn ? normalise(now.pdo[i]) : 0;
        if (a == b) continue;
        if (d.at < 0) d.at = int(i); else ++d.more;
    }
    return d;
}

std::size_t describe_pdo(std::uint32_t w, char* out, std::size_t cap) {
    Out o{out, cap};
    if (w == 0) { if (cap) out[0] = 0; return 0; }
    switch (w >> 30) {
    case 0: o.frac(((w >> 10) & 0x3FFu) * 50, 1000); o.str("V "); o.frac((w & 0x3FFu) * 10, 1000); o.ch('A'); break;
    case 1: o.str("BAT"); break;
    case 2: o.str("VAR"); break;
    default:
        switch ((w >> 28) & 3) {
        case 0: o.str("PPS "); o.frac(((w >> 8) & 0xFFu) * 100, 1000); o.ch('-'); o.frac(((w >> 17) & 0xFFu) * 100, 1000); o.str("V "); o.frac((w & 0x7Fu) * 50, 1000); o.ch('A'); break;
        case 2: o.str(K2_P("AVS 15-20V ")); o.frac(((w >> 10) & 0x3FFu) * 10, 1000); o.ch('A'); break;
        case 1: o.str("EPR "); o.frac(((w >> 8) & 0xFFu) * 100, 1000); o.ch('-'); o.frac(((w >> 17) & 0x1FFu) * 100, 1000); o.str("V "); o.u(w & 0xFFu); o.ch('W'); break;
        default: o.str("PDO"); break;
        }
    }
    if (cap) o.end();
    return o.n;
}

std::uint32_t pdo_mw(std::uint32_t w) {
    switch (w >> 30) {
    case 0: return ((w >> 10) & 0x3FFu) * 50 * ((w & 0x3FFu) * 10) / 1000;   // at most 5.2e8: 32-bit
    case 1: return (w & 0x3FFu) * 250;
    case 2: return 0;   // variable: no wattage to rank
    default:
        switch ((w >> 28) & 3) {
        case 0: return ((w >> 17) & 0xFFu) * 100 * ((w & 0x7Fu) * 50) / 1000;
        case 1: return (w & 0xFFu) * 1000;
        case 2: return ((w >> 10) & 0x3FFu) * 10 * 20000 / 1000;   // SPR AVS: the 15-20 V current at 20 V
        default: return 0;
        }
    }
}

namespace {
// The SPR part's largest power (the live list at START is SPR only, so a stored EPR list compares by its SPR part).
std::uint16_t spr_w(const ListTag& t) {
    if (t.n <= kSprSlots) return t.w;
    std::uint32_t mw = 0;
    for (unsigned i = 0, m = spr_count(t); i < m; ++i) mw = std::max(mw, pd::decode_pdo(t.pdo[i]).max_mw);
    return std::uint16_t(std::min<std::uint32_t>(round::mw_to_w(mw), 0xFFFFu));
}
}  // namespace

bool adds_apdos_only(const ListTag& last, const ListTag& now) {
    const unsigned ln = spr_count(last), nn = spr_count(now);
    if (ln == 0 || nn <= ln) return false;
    unsigned i = 0;
    for (unsigned j = 0; j < nn; ++j) {
        const std::uint32_t b = normalise(now.pdo[j]);
        if (i < ln && normalise(last.pdo[i]) == b) { ++i; continue; }
        if (b >> 30 != 3) return false;   // an extra fixed, battery or variable PDO is a real change
    }
    return i == ln;
}

bool make_warn(const ListTag& last, const ListTag& now, ListWarn& w) {
    if (last.same_list(now)) return false;
    w = {};
    w.last_w = spr_w(last); w.now_w = spr_w(now);
    // The warning names the changed PDO with the most power (either side of the change), the first at a tie; the rest are counted.
    int at = -1;
    std::uint32_t best = 0;
    unsigned changed = 0;
    const unsigned ln = spr_count(last), nn = spr_count(now);
    for (unsigned i = 0; i < std::max(ln, nn); ++i) {
        const std::uint32_t a = i < ln ? normalise(last.pdo[i]) : 0, b = i < nn ? normalise(now.pdo[i]) : 0;
        if (a == b) continue;
        ++changed;
        const std::uint32_t mw = std::max(pdo_mw(a), pdo_mw(b));
        if (at < 0 || mw > best) { at = int(i); best = mw; }
    }
    if (at >= 0) {
        w.last_pdo = unsigned(at) < ln ? normalise(last.pdo[at]) : 0;
        w.now_pdo = unsigned(at) < nn ? normalise(now.pdo[at]) : 0;
        w.more = std::uint8_t(changed - 1);
    }
    return true;
}

std::size_t warn_head(const ListWarn& w, char* out, std::size_t cap) {
    Out o{out, cap};
    if (w.last_w != w.now_w) { o.u(w.now_w); o.str(K2_P("W now, ")); o.u(w.last_w); o.str(K2_P("W last time")); }
    else o.str(K2_P("List differs from last"));
    if (cap) o.end();
    return o.n;
}

std::size_t warn_pair(const ListWarn& w, char* out, std::size_t cap) {
    char a[28], b[28];
    const std::size_t la = describe_pdo(w.last_pdo, a, sizeof a), lb = describe_pdo(w.now_pdo, b, sizeof b);
    const char* const none = "none";
    const std::size_t pair = (la ? la : 4) + 3 + (lb ? lb : 4);
    Out o{out, cap};
    std::size_t extra = 0;   // the arrow is one glyph cell in three UTF-8 bytes
    if (pair <= kWarnChars) { o.str(la ? a : none); o.str(" \xE2\x86\x92 "); o.str(lb ? b : none); extra = 2; }
    else o.str(lb ? b : none);
    if (w.more && o.n - extra + 3 + (w.more > 9) <= kWarnChars) { o.str(" +"); o.u(w.more); }
    if (cap) o.end();
    return o.n;
}

}  // namespace k2::report_card
