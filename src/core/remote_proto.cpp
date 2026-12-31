// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Remote-control framing and payload encoders. Pure, see remote_proto.hpp for the layouts.
#include "k2/core/math_opt.hpp"
#include "k2/core/remote_proto.hpp"
#include "k2/chargertest/step_label.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <type_traits>
#include <utility>

#include "k2/core/strpack.hpp"

namespace k2::remote {

void fld_out_of_range();   // never defined: a bad K2_F entry stops the constant evaluation

namespace {

// Bounded little-endian writer: bytes past the end are dropped, size() reports what fit.
// Methods are out-of-line noinline so every call site is one 4-byte Thumb bl instead of inline bounds+shift loops.
class Writer {
public:
    explicit Writer(std::span<uint8_t> out) : p_(out.data()), cur_(p_), end_(p_ + out.size()) {}
    [[gnu::noinline]] void put(uint32_t v, unsigned ws) {
        for (unsigned i = 0; i < ws; i++) {
            if (cur_ < end_) *cur_++ = static_cast<uint8_t>(v >> (8 * i));
        }
    }
    [[gnu::noinline]] void u8(uint8_t v) { if (cur_ < end_) *cur_++ = v; }
    [[gnu::noinline]] void u16(uint16_t v) { put(v, 2); }
    [[gnu::noinline]] void u32(uint32_t v) { put(v, 4); }
    void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }
    [[gnu::noinline]] void text(std::string_view s) { strpack::for_chars(s, [this](char c) { u8(static_cast<uint8_t>(c)); }); }
    [[gnu::noinline]] void pad_text(std::string_view s, size_t width) {
        char dec[64];
        s = strpack::unpack(s, dec);
        for (size_t i = 0; i < width; i++) u8(i < s.size() ? static_cast<uint8_t>(s[i]) : 0);
    }
    // Plain & saturating snapshot fields from a length-prefixed kPack table: 3 register args (this, base, t).
    [[gnu::noinline]] void fields(const void *base, const uint8_t *t) {
        const uint8_t *b = static_cast<const uint8_t *>(base), *p = b;
        const uint8_t *const end = t + 1 + t[0];
        for (const uint8_t *e = t + 1; e < end; e++) {
            if ((*e & 0x0F) == 0x0C) {   // escape: 12-bit absolute offset, then the field byte
                p = b + ((*e >> 4) << 8 | e[1]);
                e += 2;
            }
            p += *e >> 4;
            const unsigned mc = (*e >> 2) & 3, wc = *e & 3;
            unsigned ms, ws;
            uint32_t v = 0;
            if (wc == 3) {   // saturating encodings: mc=0 u16->u8, mc=1 i32->u16[0..65535], mc=2 u32->u16[0..65535]
                ms = mc == 0 ? 2u : 4u;
                ws = mc == 0 ? 1u : 2u;
                __builtin_memcpy(&v, p, ms);
                if (mc == 0) {
                    if (v > 255u) v = 255u;
                } else if (mc == 1) {
                    const int32_t sv = static_cast<int32_t>(v);
                    v = sv < 0 ? 0u : (sv > 0xFFFF ? 0xFFFFu : static_cast<uint32_t>(sv));
                } else {
                    if (v > 0xFFFFu) v = 0xFFFFu;
                }
            } else {
                ms = 1u << mc;
                ws = 1u << wc;
                __builtin_memcpy(&v, p, ms);
            }
            p += ms;
            put(v, ws);
        }
    }
    template <size_t N> void fields(const void *base, const std::array<uint8_t, N> &t) { fields(base, t.data()); }
    // n records of an array, each packed by the same table.
    [[gnu::noinline]] void rows(const void *base, size_t stride, size_t n, const uint8_t *t) {
        for (const uint8_t *b = static_cast<const uint8_t *>(base); n; n--, b += stride) fields(b, t);
    }
    template <class R, size_t N> void rows(const R *base, size_t n, const std::array<uint8_t, N> &t) { rows(base, sizeof(R), n, t.data()); }
    size_t size() const { return static_cast<size_t>(cur_ - p_); }

private:
    uint8_t *p_;
    uint8_t *cur_;
    uint8_t *end_;
};

// 4-register AAPCS tail-call helper for pure kPack encoders (out.ptr, out.size, base, t).
[[gnu::noinline]] size_t pack_out(std::span<uint8_t> out, const void *base, const uint8_t *t) {
    Writer w(out);
    w.fields(base, t);
    return w.size();
}

// kPack<K2_F(...)...>: byte 0 = body length; then one byte a field: gap from the previous field's end (4 bits),
// member width / mode (2), wire width / sat marker (2); a narrower wire keeps the low bytes, a wider one zero-extends.
// A backward or long jump is an escape (low nibble 0xC) with a 12-bit absolute offset.
static_assert(std::endian::native == std::endian::little);
struct Fd { uint16_t off; uint8_t ms, sz, n = 1; };   // n: elements of an array member, one field byte each
consteval uint8_t fd_lg(unsigned x) { return x == 1 ? 0 : x == 2 ? 1 : 2; }
template <class M> consteval Fd fd(size_t off, size_t wire) {
    constexpr size_t ms = sizeof(M);
    static_assert(ms == 1 || ms == 2 || ms == 4);
    static_assert(std::is_integral_v<M> || std::is_enum_v<M>);
    bool sgn = false;
    if constexpr (std::is_enum_v<M>) sgn = std::is_signed_v<std::underlying_type_t<M>>;
    else sgn = std::is_signed_v<M>;
    if (off >= 4096 || (wire != 1 && wire != 2 && wire != 4) || (wire > ms && sgn)) fld_out_of_range();
    return {static_cast<uint16_t>(off), static_cast<uint8_t>(ms), static_cast<uint8_t>(fd_lg(wire) | fd_lg(ms) << 2)};
}
template <class M, uint8_t MC> consteval Fd fd_sat(size_t off) {
    constexpr size_t ms = sizeof(M);
    if (off >= 4096) fld_out_of_range();
    if constexpr (MC == 0) { static_assert(ms == 2 && !std::is_signed_v<M>); }
    else if constexpr (MC == 1) { static_assert(ms == 4 && std::is_signed_v<M>); }
    else { static_assert(ms == 4 && !std::is_signed_v<M>); }
    return {static_cast<uint16_t>(off), static_cast<uint8_t>(ms), static_cast<uint8_t>(3u | (MC << 2))};
}
consteval bool fd_near(Fd f, size_t end) { return f.off >= end && f.off - end < 16; }
template <Fd... F> consteval size_t packed_len() {
    size_t n = 0, end = 0;
    for (const Fd f : {F...}) { n += (fd_near(f, end) ? 1 : 3) + (f.n - 1); end = f.off + f.ms * f.n; }
    return n;
}
template <Fd... F> constexpr auto kPack = [] {
    constexpr size_t body = packed_len<F...>();
    static_assert(body <= 255);
    std::array<uint8_t, 1 + body> a{};
    a[0] = static_cast<uint8_t>(body);
    size_t i = 1, end = 0;
    for (const Fd f : {F...}) {
        if (fd_near(f, end)) {
            a[i++] = static_cast<uint8_t>((f.off - end) << 4 | f.sz);
        } else {
            a[i++] = static_cast<uint8_t>(0x0C | (f.off >> 8) << 4);
            a[i++] = static_cast<uint8_t>(f.off);
            a[i++] = f.sz;
        }
        for (unsigned k = 1; k < f.n; k++) a[i++] = f.sz;
        end = f.off + f.ms * f.n;
    }
    return a;
}();
#define K2_F(T, m, wire) fd<std::remove_cvref_t<decltype(std::declval<const T &>().m)>>(offsetof(T, m), wire)
template <class A> consteval Fd fd_all(size_t off) {
    Fd f = fd<typename A::value_type>(off, sizeof(typename A::value_type));
    f.n = static_cast<uint8_t>(std::tuple_size_v<A>);
    return f;
}
#define K2_F_ALL(T, m)    fd_all<std::remove_cvref_t<decltype(std::declval<const T &>().m)>>(offsetof(T, m))
#define K2_F_SATU8(T, m)  fd_sat<std::remove_cvref_t<decltype(std::declval<const T &>().m)>, 0>(offsetof(T, m))
#define K2_F_SATI16(T, m) fd_sat<std::remove_cvref_t<decltype(std::declval<const T &>().m)>, 1>(offsetof(T, m))
#define K2_F_SATU16(T, m) fd_sat<std::remove_cvref_t<decltype(std::declval<const T &>().m)>, 2>(offsetof(T, m))

constexpr auto kU8 = kPack<Fd{0, 1, 0}>;        // rows() tables of plain numbers
constexpr auto kU16 = kPack<Fd{0, 2, 1 | 1 << 2}>;
constexpr auto kU32 = kPack<Fd{0, 4, 2 | 2 << 2}>;

[[gnu::noinline]] void init_frame(std::span<uint8_t, kFrameSize> out, uint8_t cmd, uint8_t seq, Status st, size_t len) {
    __builtin_memset(out.data(), 0, kFrameSize);
    out[0] = kRspMagic0;
    out[1] = kRspMagic1;
    out[2] = cmd;
    out[3] = seq;
    out[4] = static_cast<uint8_t>(st);
    out[5] = static_cast<uint8_t>(len);
}

}  // namespace

ParseResult parse_request(std::span<const uint8_t> raw) {
    ParseResult r;
    if (raw.size() < kReqHeader) {
        r.error = ParseError::TooShort;
        return r;
    }
    if (raw[0] != kReqMagic0 || raw[1] != kReqMagic1) {
        r.error = ParseError::BadMagic;
        return r;
    }
    r.header_valid = true;
    r.cmd = raw[2];
    r.seq = raw[3];
    const size_t len = raw[4];
    if (len > kMaxReqPayload) {
        r.error = ParseError::Oversize;
        return r;
    }
    if (raw.size() < kReqHeader + len) {
        r.error = ParseError::Truncated;
        return r;
    }
    r.payload = raw.subspan(kReqHeader, len);
    return r;
}

size_t build_response(std::span<uint8_t, kFrameSize> out, uint8_t cmd, uint8_t seq, Status status,
                      std::span<const uint8_t> payload) {
    const size_t len = std::min(payload.size(), kMaxRspPayload);
    init_frame(out, cmd, seq, status, len);
    if (len) __builtin_memcpy(out.data() + kRspHeader, payload.data(), len);
    return kRspHeader + len;
}

size_t encode_ping(std::span<uint8_t> out, const PingInfo &p) {
    Writer w(out);
    w.u8(kProtoVersion);
    w.u32(p.uptime_ms);
    w.pad_text(p.git, kPingGitLen);
    w.text(p.version);
    return w.size();
}

size_t encode_ping_hw(std::span<uint8_t> out, const PingInfo &p) {
    using T = PingInfo;
    return pack_out(out, &p, kPack<
        K2_F(T, accelerometer_id, 1), K2_F(T, monitor_chip, 1), K2_F(T, minor, 1), K2_F(T, minor_valid, 1),
        K2_F(T, serial, 4)>.data());
}

namespace {
bool legacy_step(const charger_test::Step& s) {
    return s.group <= charger_test::Group::SuperVooc65 && s.algorithm < charger_test::Algorithm::Pd30Revision;
}
uint8_t legacy_reason(charger_test::Reason r, const charger_test::Step* step = nullptr,
                      const charger_test::Evidence* e = nullptr) {
    using R = charger_test::Reason;
    switch (r) {
    case R::RevisionUntestable: case R::UnsupportedOffer: return static_cast<uint8_t>(R::NotImplemented);
    case R::EmptySelection: case R::NoQc3Plus: return static_cast<uint8_t>(R::NoOffer);   // schema 1 has no "no QC3+ response": "not advertised"
    case R::ClassAOnly: return static_cast<uint8_t>(R::NoOffer);   // schema 1 has no "Class A only": the 20 V level is "not advertised"
    case R::NeedsExternalPower: return static_cast<uint8_t>(R::Disabled);   // schema 1 has no "needs external power": not run
    case R::PdGaveUp: return static_cast<uint8_t>(R::NoOffer);              // schema 1 has no "PD gave up": "not advertised"
    case R::NotUnlocked: return static_cast<uint8_t>(R::NoOffer);           // schema 1 has no "not unlocked": the 6 A level is "not advertised"
    case R::Qc3Only20V: return static_cast<uint8_t>(R::Voltage);           // schema 1 has no "20 V via QC3 only": the level was not reached
    case R::PdOnly: return static_cast<uint8_t>(R::PdActive);              // schema 1 has no "PD only": the same family as "PD active"
    case R::Capped: return static_cast<uint8_t>(R::Timeout);                // schema 1 has no "capped": the level never came (what it was before)
    case R::Folded: return static_cast<uint8_t>(R::None);                     // schema 1 has no "output folds back": a plain pass (the step passed)
    case R::ProgCheck: return static_cast<uint8_t>(R::None);                  // schema 1 has no "transition check": a plain pass (the step passed)
    case R::Dips: return static_cast<uint8_t>(R::None);                       // schema 1 has no "output dips": a plain pass (the step passed)
    case R::MiChain: return static_cast<uint8_t>(R::NoOffer);                 // schema 1 has no "Xiaomi chain": the chain row is "not advertised"
    case R::NotBbk: return static_cast<uint8_t>(R::NoOffer);                  // schema 1 has no "VID not OPPO/OnePlus/vivo": the row is "not advertised"
    case R::NoVbusOppo: return static_cast<uint8_t>(R::NoSource);             // schema 1 has no "no VBUS with OPPO cable": "no source"
    case R::LinesOpen: return static_cast<uint8_t>(R::Request);               // schema 1 has no "lines open": the "no reply" skip it replaces (detail kept)
    case R::CutNoReply: return static_cast<uint8_t>(R::Request);              // schema 1 has no "VBUS lost, no handshake": the "no reply" skip (detail kept)
    case R::NoQc2Level: return static_cast<uint8_t>(R::NoOffer);              // schema 1 has no "no QC2 level": the sweep is "not advertised"
    case R::QcFloor: return static_cast<uint8_t>(R::None);                    // schema 1 has no "floor above QC3 min": the sweep's plain pass
    case R::ScpFloor: return static_cast<uint8_t>(R::None);                   // nor "floor above SCP min"
    case R::MaxRefused: return static_cast<uint8_t>(R::None);                 // nor "max current failed": the row passed (at 1 A)
    case R::NoContract: return static_cast<uint8_t>(R::NoSource);
    case R::EprRefused: return static_cast<uint8_t>(R::Request);
    case R::StayedPd: case R::BlockedByPd: return static_cast<uint8_t>(R::PdActive);
    case R::RebootRequest: case R::RebootHandover: case R::RebootLimit: case R::ShutOff: case R::NoReattach: case R::CutRecovered: return static_cast<uint8_t>(R::Lost);
    case R::NeedsLoad: return static_cast<uint8_t>(R::Lost);               // schema 1 has no "needs load": the source dropped out (what it was before)
    case R::CableLimit:
        return static_cast<uint8_t>(step && e && step->mv > e->cable_mv ? R::OverCap : R::NoOffer);
    default: return static_cast<uint8_t>(r);
    }
}
}
size_t charger_test_count(const ChargerTestSnapshot& s, uint8_t schema) {
    if (schema != kChargerTestSchema && schema != kChargerTestSchema2) return 0;
    return schema == kChargerTestSchema2 ? s.steps.size() : std::count_if(s.steps.begin(), s.steps.end(), legacy_step);
}
size_t encode_charger_test(std::span<uint8_t> out, const ChargerTestSnapshot& s, uint8_t start, bool rows, uint8_t schema) {
    using T = ChargerTestSnapshot;
    using S = charger_test::Step;
    if (schema != kChargerTestSchema && schema != kChargerTestSchema2) return 0;
    const bool modern = schema == kChargerTestSchema2;
    const auto total = charger_test_count(s, schema);
    const size_t header = modern ? kChargerTestHeader2 : kChargerTestHeader;
    const size_t page = modern ? kChargerTestPage2 : kChargerTestPage;
    const size_t available = start <= total ? total - start : 0;
    const size_t fit = out.size() >= header ? (out.size() - header) / kChargerTestRow : 0;
    const size_t n = rows ? math::min3(available, fit, page) : 0;
    size_t current = std::min<size_t>(s.current, s.steps.size());
    if (!modern) {
        current = std::count_if(s.steps.begin(), s.steps.begin() + current, legacy_step);
    }
    Writer w(out);
    w.u8(schema);
    w.fields(&s, kPack<
        K2_F(T, run_id, 4), K2_F(T, revision, 4), K2_F(T, state, 1)>);
    w.u8(modern ? s.reason : legacy_reason(static_cast<charger_test::Reason>(s.reason)));
    w.u8(static_cast<uint8_t>(total)); w.u8(static_cast<uint8_t>(current)); w.u8(start); w.u8(static_cast<uint8_t>(n));
    if (modern) {
        using E = charger_test::Evidence;
        const E& e = s.evidence;
        static_assert(unsigned(charger_test::Algorithm::Count) <= 27, "the dark bit and the run's level sit above the algorithm bits");
        w.u32((e.selected & 0x07FFFFFFu) | uint32_t(s.dark) << 27 | (uint32_t(s.level) & 3u) << 28 | (uint32_t(e.dpdm) & 3u) << 30); w.u32(s.configured);   // bits 30..31: the D+/D- check
        w.u8((e.wire_rev & 3) | ((s.stage & 15) << 2) | (std::min<unsigned>(s.resumed, 3) << 6));
        w.u8((e.reported.rev_major << 4) | e.reported.rev_minor); w.u8(e.flags);
        w.fields(&e, kPack<K2_F(E, monitor_mv, 2), K2_F(E, cable_mv, 2), K2_F(E, cable_ma, 2)>);
        w.u8((e.reported.ver_major << 4) | e.reported.ver_minor);
        w.u32(e.session); w.u16(e.raw_header); w.u8((e.num_pdos & 15) | (std::min<unsigned>(s.cursor, 15) << 4));
        w.u8((e.timing & 7) | (std::min<unsigned>(e.cut_retries, 31) << 3)); w.u8(e.ps_rdy_max);   // bits 3..7: port-cut retries
    }
    size_t row = 0, written = 0;
    for (const auto& step : s.steps) {
        if (!modern && !legacy_step(step)) continue;
        if (row++ < start) continue;
        if (written++ == n) break;
        w.u8(modern ? static_cast<uint8_t>(step.algorithm) : static_cast<uint8_t>(step.group));
        w.u8(step.pos);
        // A deep-sweep row sets flags bit 5 and carries the recorded point count in the detail byte: the in-RAM
        // kDetailSweep marker (161) says "this is a sweep" but not how many points the sweep logged. A row that
        // never ran (skipped/withdrawn, no RowView) ships 0 points - leaking 161 would read as 161 points.
        const bool sweep_row = charger_test::is_sweep(step);
        uint8_t detail = step.detail;
        if (sweep_row) {
            if (const auto* rw = s.sweep.find(static_cast<uint8_t>(step.algorithm), step.pos, charger_test::sweep_low(step)))
                detail = static_cast<uint8_t>(std::min<unsigned>(rw->n, 255));
            else
                detail = 0;
        }
        w.u8((step.continuous ? 1 : 0) | (step.avs ? 2 : 0) | (std::min<unsigned>(step.tries, 7) << 2) | (sweep_row ? 0x20 : 0) |
             (step.hunt ? 0x40 : 0));
        w.fields(&step, kPack<K2_F(S, mv, 2), K2_F(S, ma, 2), K2_F(S, measured_mv, 2), K2_F(S, verdict, 1)>);
        w.u8(modern ? static_cast<uint8_t>(step.reason) : legacy_reason(step.reason, &step, &s.evidence));
        w.u8(detail); w.u32(step.pdo);
    }
    return w.size();
}

// The PD spec section left the charger test (Tools > PD Spec, Cmd 0x5A): the three section forms answer "no section" (total 0).
size_t encode_charger_test_spec(std::span<uint8_t> out, const ChargerTestSnapshot& s, uint8_t, uint8_t off) {
    if (out.size() < kCtSpecHeader) return 0;
    Writer w(out);
    w.u32(s.run_id); w.u8(0); w.u8(off); w.u8(0);
    return w.size();
}

size_t encode_charger_test_now(std::span<uint8_t> out, const ChargerTestSnapshot& s) {
    const auto il = static_cast<charger_test::Interlude>(s.interlude);
    const auto name = il == charger_test::Interlude::None ? step_label::Text{} : step_label::interlude_label(il);
    if (out.size() < kChargerTestNowFixed + name.len) return 0;
    // A sweep row in flight: pos = the Running view's "Sweep n%", mv = the setpoint out (0 = none yet); what stays 0 for old decoders.
    const ctsweep::Live& l = s.sweep_live;
    const int pct = il == charger_test::Interlude::None && l.active ? ctsweep::range_pct(l.lo_mv, l.hi_mv, l.set_mv) : -1;
    Writer w(out);
    w.u8(s.interlude); w.u8(0); w.u8(pct < 0 ? 0 : static_cast<uint8_t>(pct)); w.u16(pct < 0 ? 0 : l.set_mv);
    w.text(name.view());
    return w.size();
}

size_t encode_charger_test_view(std::span<uint8_t> out, const ChargerTestView& v) {
    using T = ChargerTestView;
    const size_t len = std::min<size_t>(v.message_len, kChargerTestViewMessage);
    if (out.size() < kChargerTestViewFixed + len) return 0;
    Writer w(out);
    w.fields(&v, kPack<
        K2_F(T, stage, 1), K2_F(T, cursor, 1), K2_F(T, rows, 1), K2_F(T, flags, 2), K2_F(T, confirm_left_ms, 2),
        K2_F(T, wait_elapsed_ms, 2), K2_F(T, wait_total_ms, 2), K2_F(T, run_elapsed_s, 2), K2_F(T, card_no, 2),
        K2_F(T, delta_n, 1), K2_F(T, delta_runs, 2), K2_F(T, runnable, 1), K2_F(T, skipped, 1),
        K2_F(T, refusal, 1), K2_F(T, refusal_mv, 2), K2_F(T, pps_points, 2), K2_F(T, avs_points, 2),
        K2_F(T, topology, 1), K2_F(T, run_guard, 1), K2_F(T, rmdo, 1)>);
    w.text(std::string_view(v.message.data(), len));
    return w.size();
}

size_t encode_charger_svooc_cap(std::span<uint8_t> out, const ChargerSvoocCap &c) {
    using T = ChargerSvoocCap;
    if (out.size() < kChargerSvoocCapLen) return 0;
    return pack_out(out, &c, kPack<
        K2_F(T, mode, 1), K2_F(T, end, 1), K2_F(T, why, 1), K2_F(T, asks, 1), K2_F(T, word, 2),
        K2_F(T, vmax_mv, 2), K2_F(T, stop_ms, 2), K2_F(T, ident, 1), K2_F(T, oppo_cable, 1),
        K2_F(T, oppo_auth, 2)>.data());
}

size_t encode_state(std::span<uint8_t> out, const StateInfo &s) {
    using T = StateInfo;
    return pack_out(out, &s, kPack<
        K2_F(T, page, 1), K2_F(T, active_cc, 1), K2_F(T, spec_rev, 1), K2_F(T, num_pdos, 1), K2_F(T, pd_valid, 1),
        K2_F(T, chip, 1), K2_F(T, pm_online, 1), K2_F(T, log_on, 1), K2_F(T, vbus_mv, 4), K2_F(T, current_ma, 4),
        K2_F(T, power_mw, 4), K2_F(T, energy_mwh, 4), K2_F(T, dp_mv, 2), K2_F(T, dm_mv, 2), K2_F(T, cc1_mv, 2),
        K2_F(T, cc2_mv, 2), K2_F(T, aux_mv, 2), K2_F(T, temp_deci_c, 2), K2_F(T, fc, 1), K2_F(T, adc_flags, 1),
        K2_F(T, mcu_temp_deci_c, 2), K2_F(T, link_flags, 1), K2_F(T, age_s, 4), K2_F(T, cable_age_s, 4),
        K2_F(T, reset_flags, 4), K2_F(T, inline_cause, 1), K2_F(T, survey_flags, 1), K2_F(T, survey_resolved, 1),
        K2_F(T, survey_planned, 1)>.data());
}

size_t encode_session(std::span<uint8_t> out, const SessionInfo &s) {
    using T = SessionInfo;
    return pack_out(out, &s, kPack<
        K2_F(T, mah, 4), K2_F(T, elapsed_s, 4), K2_F(T, proto_kind, 1), K2_F(T, limit_ma, 2),
        K2_F(T, max_mv, 2), K2_F(T, typec_ma, 2), K2_F(T, busy, 1), K2_F(T, fc_release, 1),
        K2_F(T, topology, 1), K2_F(T, wait_kind, 1), K2_F(T, pd_none_why, 1), K2_F(T, open_cc_mv, 2),
        K2_F(T, depth, 1), K2_F_ALL(T, stack), K2_F(T, sub, 1), K2_F(T, sel, 1), K2_F(T, count, 1),
        K2_F(T, home_window, 1), K2_F(T, flags, 1), K2_F(T, pc_link, 1), K2_F(T, ring_target, 1)>.data());
}

size_t encode_diag(std::span<uint8_t> out, const DiagInfo &s) {
    using T = DiagInfo;
    return pack_out(out, &s, kPack<
        K2_F(T, fusb_id, 1), K2_F(T, pd_rx, 4), K2_F(T, usb_resets, 4), K2_F(T, usb_isrs, 4), K2_F(T, log_sent, 4),
        K2_F(T, log_dropped, 4), K2_F(T, poll_gap_max_ms, 4), K2_F(T, usb_configured, 1), K2_F(T, loop, 1),
        K2_F(T, loop_events, 2), K2_F(T, collisions, 2), K2_F(T, alerts, 2), K2_F(T, rx_full, 2),
        K2_F(T, retry_fail, 2), K2_F(T, tx_timeout, 2), K2_F(T, vconn_ocp, 1), K2_F(T, vconn_ovrtemp, 1),
        K2_F(T, vconn_fault, 1), K2_F(T, cable_fault, 1), K2_F(T, i2c_nacks, 2), K2_F(T, i2c_stretch, 2),
        K2_F(T, i2c_speed, 1), K2_F(T, i2c_nack_fail, 2), K2_F(T, i2c_ina_nacks, 2)>.data());
}

size_t encode_calibration(std::span<uint8_t> out, const CalibrationInfo &s) {
    using T = CalibrationInfo;
    return pack_out(out, &s, kPack<
        K2_F(T, status, 1), K2_F(T, voltage_gain, 4), K2_F(T, current_zero, 4), K2_F(T, current_gain, 4)>.data());
}

size_t encode_keys(std::span<uint8_t> out, const KeysInfo &s) {
    Writer w(out);
    w.u8(s.flags);
    for (const KeyInfo &k : s.k) {
        w.pad_text(std::string_view(k.shrt), kKeyChars);
        w.pad_text(std::string_view(k.lng), kKeyChars);
    }
    return w.size();
}

size_t encode_pdo(std::span<uint8_t> out, const PdoSnapshot &s, uint8_t index) {
    using T = PdoSnapshot;
    using R = PdoRec;
    Writer w(out);
    w.fields(&s, kPack<
        K2_F(T, valid, 1), K2_F(T, spec_rev, 1), K2_F(T, num_pdos, 1)>);
    w.u8(index);
    if (index < s.num_pdos && index < s.pdo.size()) {
        w.fields(&s.pdo[index], kPack<
            K2_F(R, type, 1), K2_F(R, raw, 4), K2_F(R, min_mv, 2), K2_F(R, max_mv, 2), K2_F(R, max_ma, 2), K2_F(R, max_mw, 4)>);
    }
    w.fields(&s, kPack<
        K2_F(T, pdp_w, 1), K2_F(T, pdp_src, 1), K2_F(T, epr_pdp_w, 1), K2_F(T, raw_header, 2)>);
    return w.size();
}

size_t build_stream_frame(std::span<uint8_t, kFrameSize> out, uint8_t seq, uint8_t strip, uint8_t flags,
                          std::span<const uint8_t> rle) {
    const size_t len = std::min(rle.size(), kShotChunk);
    init_frame(out, kCmdScreenData, seq, Status::Ok, 2 + len);
    out[6] = strip;
    out[7] = flags;
    if (len) __builtin_memcpy(out.data() + kRspHeader + 2, rle.data(), len);
    return kRspHeader + 2 + len;
}

size_t build_ripple_frame(std::span<uint8_t, kFrameSize> out, uint8_t seq, uint16_t offset,
                          std::span<const uint16_t> samples) {
    const size_t n = std::min(samples.size(), kRippleChunk);
    init_frame(out, kCmdRippleData, seq, Status::Ok, 2 + 2 * n);
    out[6] = static_cast<uint8_t>(offset);
    out[7] = static_cast<uint8_t>(offset >> 8);
    if (n) __builtin_memcpy(out.data() + kRspHeader + 2, samples.data(), 2 * n);
    return kRspHeader + 2 + 2 * n;
}

size_t encode_stop(std::span<uint8_t> out, const StopInfo &s) {
    using T = StopInfo;
    return pack_out(out, &s, kPack<
        K2_F(T, active, 1), K2_F(T, vbus_mv, 4), K2_F(T, fc_release_busy, 1)>.data());
}

#if K2_PDLIMIT
size_t encode_pd_limit(std::span<uint8_t> out, const LimitView &v) {
    Writer w(out);
    if (v.s == nullptr) return w.size();
    using L = pd::LimStatus;
    const L &s = *v.s;
    w.u8(s.state != pd::LimState::Off ? 1 : 0); w.u8(static_cast<uint8_t>(s.state)); w.u8(static_cast<uint8_t>(s.why));
    w.fields(&s, kPack<
        K2_F(L, injections, 1), K2_F(L, rejects, 1), K2_F(L, ignores, 1), K2_F(L, forged_n, 1), K2_F(L, req_pos, 1),
        K2_F(L, limit_mw, 4), K2_F(L, req_mw, 4), K2_F(L, req_rdo, 4)>);
    w.rows(s.forged.data(), s.forged.size(), kU32);
    return w.size();
}
#endif

size_t encode_lease(std::span<uint8_t> out, const LeaseInfo &l) {
    using T = LeaseInfo;
    return pack_out(out, &l, kPack<
        K2_F(T, armed, 1), K2_F(T, left_s, 2), K2_F(T, length_s, 2), K2_F(T, ended, 1)>.data());
}

size_t encode_adc_raw(std::span<uint8_t> out, const AdcRawSnapshot &a) {
    using T = AdcRawSnapshot;
    return pack_out(out, &a, kPack<
        K2_F(T, ok, 1), K2_F_ALL(T, all), K2_F_ALL(T, scan)>.data());
}

size_t encode_vconn(std::span<uint8_t> out, const VconnSnapshot &v) {
    using T = VconnSnapshot;
    return pack_out(out, &v, kPack<
        K2_F(T, ok, 1), K2_F(T, state, 1), K2_F(T, why, 1), K2_F(T, applied, 1), K2_F(T, swaps_rx, 1),
        K2_F(T, active_cc, 1), K2_F(T, cc1_mv, 2), K2_F(T, cc2_mv, 2)>.data());
}

size_t encode_epr_info(std::span<uint8_t> out, const EprInfoSnapshot &s) {
    Writer w(out);
    const size_t n = std::min<size_t>(s.num_pdos, s.pdos.size());
    w.fields(&s, kPack<K2_F(EprInfoSnapshot, ok, 1), K2_F(EprInfoSnapshot, err, 1), K2_F(EprInfoSnapshot, state, 1)>);
    w.u8(static_cast<uint8_t>(n));
    w.rows(s.pdos.data(), n, kU32);
    w.u8(s.held);
    return w.size();
}

size_t encode_lcd(std::span<uint8_t> out, const LcdSnapshot &s) {
    using T = LcdSnapshot;
    return pack_out(out, &s, kPack<
        K2_F(T, flags, 1), K2_F(T, transfers, 4), K2_F(T, stalls, 4), K2_F(T, paint_px, 4), K2_F(T, paint_ms, 4),
        K2_F(T, fs_ms, 4), K2_F(T, spi_div, 1), K2_F(T, blocked_ms, 2), K2_F(T, erases, 4), K2_F(T, erase_ms, 4),
        K2_F(T, erase_max_us, 4), K2_F(T, prog_hw, 4), K2_F(T, prog_ms, 4), K2_F(T, prog_max_us, 4), K2_F(T, irq_wait, 1),
        K2_F(T, bank, 1), K2_F(T, lost_ms, 4), K2_F(T, prog_words, 4)>.data());
}

size_t encode_flash(std::span<uint8_t> out, const FlashSnapshot &s) {
    using T = FlashSnapshot;
    return pack_out(out, &s, kPack<
        K2_F(T, op, 1), K2_F(T, err, 1), K2_F(T, status, 1), K2_F(T, sector, 1), K2_F(T, irq_wait, 1),
        K2_F(T, prog_us, 4), K2_F(T, erase_us, 4), K2_F(T, lost_ms, 4), K2_F(T, units, 2), K2_F(T, bad, 2),
        K2_F(T, wait_spins, 4)>.data());
}

size_t encode_loop(std::span<uint8_t> out, const LoopSnapshot &s) {
    using T = LoopSnapshot;
    return pack_out(out, &s, kPack<
        K2_F(T, elapsed_ms, 4), K2_F(T, loop_max_ms, 2), K2_F_ALL(T, loop_hist), K2_F(T, svc_max_ms, 2),
        K2_F_ALL(T, svc_hist), K2_F(T, page, 1), K2_F(T, page_us, 4), K2_F(T, page_px, 4),
        K2_F(T, worst_page, 1), K2_F(T, worst_us, 4), K2_F(T, worst_px, 4)>.data());
}

size_t encode_stages(std::span<uint8_t> out, const StageSnapshot &s) {
    Writer w(out);
    const size_t n = std::min<size_t>(s.n, s.over20.size());
    w.fields(&s, kPack<K2_F(StageSnapshot, peak_id, 1), K2_F(StageSnapshot, peak_us, 4), K2_F(StageSnapshot, stalls, 4)>);
    w.u8(static_cast<uint8_t>(n));
    w.rows(s.over20.data(), n, kU8);
    w.fields(&s, kPack<K2_F(StageSnapshot, idle_ms, 4)>);
    return w.size();
}

size_t encode_cc_probe(std::span<uint8_t> out, const ccprobe::Result &r) {
    using T = ccprobe::Result;
    using S = ccprobe::Sample;
    Writer w(out);
    const size_t n = std::min<size_t>(r.n, r.s.size());
    w.u8(r.flags); w.u8(static_cast<uint8_t>(n));
    w.fields(&r, kPack<K2_F(T, sw0, 1), K2_F(T, sw1, 1), K2_F(T, pc, 1), K2_F(T, modes, 2)>);
    w.rows(r.s.data(), n, kPack<
            K2_F(S, t_us, 4), K2_F(S, cc1_raw, 2), K2_F(S, cc2_raw, 2), K2_F(S, vbus_mv, 2),
            K2_F(S, st0_cc1, 1), K2_F(S, st0_cc2, 1)>);
    return w.size();
}

size_t encode_ra_probe(std::span<uint8_t> out, const raprobe::Result &r) {
    using T = raprobe::Result;
    Writer w(out);
    const size_t n = std::min<size_t>(r.n, r.s.size());
    w.u8(r.refusal); w.u8(r.flags); w.u8(static_cast<uint8_t>(n));
    w.fields(&r, kPack<
        K2_F(T, sw0, 1), K2_F(T, sw1, 1), K2_F(T, pc, 1), K2_F(T, vconn_pc, 1), K2_F(T, vbus_max_mv, 2)>);
    w.rows(r.s.data(), n, kPack<K2_F(raprobe::Sample, cc1_raw, 2), K2_F(raprobe::Sample, cc2_raw, 2)>);
    return w.size();
}

size_t encode_fc(std::span<uint8_t> out, const FcInfo &i) {
    using T = FcInfo;
    Writer w(out);
    w.fields(&i, kPack<
        K2_F(T, state, 1), K2_F(T, proto, 1), K2_F(T, fail, 1), K2_F(T, scan_flags, 1), K2_F(T, scan_step, 1),
        K2_F(T, target_mv, 2), K2_F(T, vbus_mv, 2)>);
    const size_t n = std::min<size_t>(i.num_results, i.results.size());
    w.u8(static_cast<uint8_t>(n));
    w.rows(i.results.data(), n, kPack<K2_F(FcResult, proto, 1), K2_F(FcResult, outcome, 1), K2_F(FcResult, mv, 2)>);
    return w.size();
}

size_t encode_store(std::span<uint8_t> out, const StoreInfo &i) {
    using T = StoreInfo;
    return pack_out(out, &i, kPack<
        K2_F(T, err, 1), K2_F(T, count, 1), K2_F(T, flags, 1), K2_F(T, slot, 1), K2_F(T, log_len, 2),
        K2_F(T, bank, 1), K2_F(T, native, 1)>.data());
}

size_t encode_factory_wipe(std::span<uint8_t> out, const FactoryWipeInfo &i) {
    using T = FactoryWipeInfo;
    return pack_out(out, &i, kPack<
        K2_F(T, err, 1), K2_F(T, sectors, 2), K2_F(T, erased, 2), K2_F(T, verified, 2), K2_F(T, failed, 2),
        K2_F(T, first_fail, 4), K2_F(T, status, 1)>.data());
}

size_t encode_ufcs(std::span<uint8_t> out, const UfcsInfo &i) {
    using T = UfcsInfo;
    Writer w(out);
    w.fields(&i, kPack<
        K2_F(T, state, 1), K2_F(T, verdict, 1), K2_F(T, hs_class, 1), K2_F(T, start, 1), K2_F(T, blob_len, 2)>);
    w.u8(static_cast<uint8_t>(ufcs::kFieldCount));
    return w.size();
}

// ---- PD Stress ----
size_t encode_pdstress(std::span<uint8_t> out, const PdStressInfo &i) {
    using T = PdStressInfo;
    return pack_out(out, &i, kPack<
        K2_F(T, state, 1), K2_F(T, stop, 1), K2_F(T, start, 1), K2_F(T, seq_idx, 1), K2_F(T, seq_total, 1),
        K2_F(T, seq_cur, 1), K2_F(T, reboots, 1), K2_F(T, transitions, 2), K2_F(T, elapsed_ms, 4),
        K2_F(T, score_cp, 4), K2_F(T, blob_len, 2)>.data());
}
// ---- end PD Stress ----

// ---- PD Spec Check ----
size_t encode_pdspec(std::span<uint8_t> out, const PdSpecInfo &i) {
    using T = PdSpecInfo;
    return pack_out(out, &i, kPack<
        K2_F(T, state, 1), K2_F(T, stop, 1), K2_F(T, start, 1), K2_F(T, family, 1), K2_F(T, item, 1),
        K2_F(T, items, 1), K2_F(T, families, 1), K2_F(T, fails, 1), K2_F(T, passes, 1), K2_F(T, skips, 1),
        K2_F(T, flags, 1), K2_F(T, score, 2), K2_F(T, elapsed_s, 2), K2_F(T, blob_len, 2),
        K2_F(T, save, 1), K2_F(T, seen, 1), K2_F(T, chained, 1)>.data());
}
// ---- end PD Spec Check ----

size_t encode_ufcs_field(std::span<uint8_t> out, uint8_t field, uint32_t value) {
    if (field >= ufcs::kFieldCount) return 0;
    const ufcs::FieldDef &d = ufcs::kFields[field];
    Writer w(out);
    w.u8(field); w.u32(value);
    w.fields(&d, kPack<K2_F(ufcs::FieldDef, lo, 4), K2_F(ufcs::FieldDef, hi, 4), K2_F(ufcs::FieldDef, def, 4)>);
    return w.size();
}

size_t encode_lab(std::span<uint8_t> out, const LabResult &r) {
    using T = LabResult;
    return pack_out(out, &r, kPack<
        K2_F(T, reason, 1), K2_F(T, duty, 1), K2_F(T, ms, 2), K2_F(T, idle_ma, 2), K2_F(T, peak_ma, 2),
        K2_F(T, min_vbus_mv, 2), K2_F(T, vbus_before_mv, 2), K2_F(T, temp_before_dc, 2),
        K2_F(T, temp_after_dc, 2), K2_F(T, pin_high_pct, 1)>.data());
}

size_t encode_sniff(std::span<uint8_t> out, const SniffInfo &r) {
    using T = SniffInfo;
    return pack_out(out, &r, kPack<
        K2_F(T, state, 1), K2_F(T, reason, 1), K2_F(T, flags, 1), K2_F(T, edges, 2)>.data());
}

size_t encode_lab_tune(std::span<uint8_t> out, uint8_t knob, uint32_t value) {
    Writer w(out);
    w.u8(knob); w.u32(value);
    return w.size();
}

size_t encode_listen(std::span<uint8_t> out, const ListenInfo &r) {
    using T = ListenInfo;
    return pack_out(out, &r, kPack<
        K2_F(T, state, 1), K2_F(T, end, 1), K2_F(T, secs, 1), K2_F(T, left_s, 1), K2_F(T, frames, 2),
        K2_F(T, port, 1)>.data());
}

// --- vooc-monitor (k2/vooc-detect): FC op 4 pages, layout in remote_proto.hpp ---
size_t encode_vooc(std::span<uint8_t> out, const VoocSnapshot &v, uint8_t page) {
    using T = VoocSnapshot;
    Writer w(out);
    const vooc::Summary &s = v.s;
    if (page == 0) {
        w.u8(static_cast<uint8_t>((v.enabled ? 1 : 0) | (v.running ? 2 : 0) | (s.active ? 4 : 0) | (s.handshake ? 8 : 0) |
                                  (v.guard.paused ? 16 : 0) | (s.stalled() ? 32 : 0)));
        w.fields(&v, kPack<
            K2_F(T, s.sessions, 2), K2_F(T, s.wakes, 2), K2_F(T, s.partials, 2), K2_F(T, s.edges, 4),
            K2_F(T, s.frames, 4), K2_F(T, s.pairs, 4), K2_F(T, s.hs_pairs, 1), K2_F(T, s.ident, 1),
            K2_F(T, s.ident_reply, 2), K2_F(T, s.r82_last, 2), K2_F(T, s.r82_min, 2), K2_F(T, s.r82_max, 2),
            K2_F(T, s.r82_n, 2), K2_F(T, s.p82_last_us, 4)>);
        w.u32(s.p82_mean_us());
        w.fields(&v, kPack<
            K2_F(T, s.p82_n, 2), K2_F(T, s.ncmds, 1), K2_F(T, s.other, 2), K2_F(T, guard.storms, 2),
            K2_F(T, guard.edges, 2), K2_F(T, guard.ms, 2), K2_F(T, guard.retry_ms, 4), K2_F(T, s.stall_cmd, 1),
            K2_F(T, s.stall_n, 2)>);
        return w.size();
    }
    const size_t from = (page - 1u) * kVoocRowsPerPage;
    const size_t have = std::min<size_t>(s.ncmds, s.cmds.size());
    const size_t n = have > from ? std::min(kVoocRowsPerPage, have - from) : 0;
    w.u8(static_cast<uint8_t>(n));
    w.rows(s.cmds.data() + from, n, kPack<K2_F(vooc::CmdStat, cmd, 1), K2_F(vooc::CmdStat, count, 2), K2_F(vooc::CmdStat, last, 2)>);
    return w.size();
}
// --- end vooc-monitor ---

// --- svooc-trigger: FC op 5 pages, layout in remote_proto.hpp ---
size_t encode_svooc(std::span<uint8_t> out, const SvoocSnapshot &v) {
    using T = SvoocSnapshot;
    Writer w(out);
    const svooc::Report &r = v.report;
    w.fields(&v, kPack<
        K2_F(T, stage, 1), K2_F(T, report.refusal, 1), K2_F(T, report.abort, 1), K2_F(T, report.tries, 1)>);
    w.u8(static_cast<uint8_t>((r.accepted ? 1 : 0) | (r.exit_checked ? 2 : 0) | (r.exit_ok ? 4 : 0) | (v.driving ? 8 : 0) |
                              (r.usb_a ? 16 : 0)));
    w.fields(&v, kPack<
        K2_F(T, phase, 1), K2_F(T, off_run, 1), K2_F(T, log.last_cmd, 1),
        K2_F_SATU16(T, log.commands), K2_F_SATU16(T, log.replies), K2_F_SATU16(T, log.missed),
        K2_F_SATU16(T, log.cut), K2_F_SATU16(T, log.partials), K2_F_SATU16(T, log.pairs_total),
        K2_F_SATU8(T, log.n),
        K2_F_SATU16(T, report.cap_ms), K2_F_SATU16(T, report.elapsed_ms),
        K2_F_SATI16(T, report.vbus_start_mv), K2_F_SATI16(T, report.vbus_max_mv),
        K2_F_SATI16(T, report.vbus_exit_mv), K2_F_SATI16(T, report.ibus_max_ma),
        K2_F(T, report.contract_start, 1), K2_F(T, report.contract_end, 1), K2_F(T, report.inline_cause, 1),
        K2_F(T, params.i86_first, 1), K2_F(T, params.i86_esc, 1), K2_F(T, params.r82, 1),
        K2_F(T, params.vtarget_mv, 2), K2_F(T, params.esc_at_s, 1), K2_F(T, escape, 1),
        K2_F_SATU16(T, escape_t_ms), K2_F_SATU16(T, log.edges), K2_F(T, log.last_edge_ms, 2),
        K2_F_SATU16(T, report.poll_gap_max_ms), K2_F(T, rec_edges, 2), K2_F(T, rec_end, 1)>);
    return w.size();
}

size_t encode_svooc_timing(std::span<uint8_t> out, const SvoocSnapshot &v) {
    using T = SvoocSnapshot;
    return pack_out(out, &v, kPack<
        K2_F(T, stall.us, 4), K2_F_SATU16(T, stall.at_ms), K2_F(T, stall.id, 1), K2_F_SATU16(T, stall.ticked_ms),
        K2_F_SATU16(T, rel_timer), K2_F_SATU16(T, rel_loop), K2_F_SATU16(T, rel_edge)>.data());
}

size_t encode_svooc_asks(std::span<uint8_t> out, const SvoocSnapshot &v) {
    Writer w(out);
    const size_t n = std::min<size_t>(v.n_asks, svooc::kAsksMax);
    w.u8(static_cast<uint8_t>(v.params.profile)); w.u16(v.ceiling_word); w.u8(static_cast<uint8_t>(n));
    using A = std::remove_cvref_t<decltype(v.asks[0])>;
    w.rows(&v.asks[0], n, kPack<K2_F(A, t_ms, 2), K2_F(A, word, 2), K2_F(A, after, 1)>);
    return w.size();
}

size_t encode_svooc_log(std::span<uint8_t> out, uint16_t kept, uint16_t from, std::span<const svooc::PairRow> rows) {
    Writer w(out);
    const size_t n = std::min(rows.size(), kSvoocRowsPerPage);
    w.u16(kept); w.u16(from); w.u8(static_cast<uint8_t>(n));
    w.rows(rows.data(), n, kPack<K2_F(svooc::PairRow, cmd, 1), K2_F(svooc::PairRow, word, 2), K2_F(svooc::PairRow, t_ms, 2), K2_F(svooc::PairRow, vbus_mv, 2)>);
    return w.size();
}
// --- end svooc-trigger ---

size_t encode_ripple(std::span<uint8_t> out, uint8_t code, const RippleInfo &r) {
    Writer w(out);
    w.u8(code);
    w.fields(&r, kPack<K2_F(RippleInfo, period_ns, 4), K2_F(RippleInfo, count, 2), K2_F(RippleInfo, min, 2),
                       K2_F(RippleInfo, max, 2), K2_F(RippleInfo, mean, 2)>);
    return w.size();
}

size_t encode_charger_cable(std::span<uint8_t> out, const ctcable::Info &i) {
    using T = ctcable::Info;
    Writer w(out);
    w.fields(&i, kPack<
        K2_F(T, choice.kind, 1), K2_F(T, choice.seq, 2), K2_F(T, run.kind, 1), K2_F(T, run.seq, 2)>);
    w.pad_text(std::string_view(i.run_name.data(), ctcable::kNameLen), ctcable::kNameLen);   // the name stops at its first NUL on the wire reader
    return w.size();
}

size_t encode_charger_hunt(std::span<uint8_t> out, const ChargerHuntReply &r, bool with_slot) {
    using E = charger_test::HuntEvidence;
    Writer w(out);
    w.fields(&r, kPack<K2_F(ChargerHuntReply, run_id, 4), K2_F(ChargerHuntReply, count, 1)>);
    if (with_slot) {
        w.fields(&r.slot, kPack<
            K2_F(E, step, 1), K2_F(E, cause, 1), K2_F(E, answer, 1), K2_F(E, last_step, 1), K2_F(E, caps, 1),
            K2_F(E, pos, 1), K2_F(E, type, 1), K2_F(E, flags, 2), K2_F(E, apdo_ma, 2), K2_F(E, req_mv, 2),
            K2_F(E, req_ma, 2), K2_F(E, cable_ma, 2), K2_F(E, authed_ms, 2), K2_F(E, answer_ms, 2),
            K2_F(E, apdo, 4), K2_F(E, rdo, 4)>);
    }
    return w.size();
}

size_t encode_screen_info(std::span<uint8_t> out, const ScreenInfo &i) {
    Writer w(out);
    w.u16(i.width); w.u16(i.height); w.u8(i.strip_rows); w.u8(i.num_strips); w.u8(kShotFormatRle565); w.u8(i.transport);
    return w.size();
}

// One plug of the full read: svids_ack nsvid mode_ack, then nsvid x [svid(2) mode(4)] (nsvid is clamped to the array).
[[gnu::noinline]] static void put_plug(Writer &w, const cable_full::Plug &p) {
    const size_t n = std::min<size_t>(p.nsvid, p.svid.size());
    w.u8(p.svids_ack); w.u8(static_cast<uint8_t>(n)); w.u8(p.mode_ack);
    for (size_t i = 0; i < n; i++) { w.u16(p.svid[i]); w.u32(p.mode[i]); }
}

size_t encode_emarker(std::span<uint8_t> out, const EmarkerSnapshot &e, uint8_t part) {
    using T = EmarkerSnapshot;
    Writer w(out);
    if (part == 3) {
        w.u8(e.full.valid);
        if (!e.full.valid) { w.u8(0); w.u8(0); w.u8(0); return w.size(); }
        put_plug(w, e.full.p1);
        return w.size();
    }
    if (part == 4) {
        const size_t n = e.full.valid ? std::min<size_t>(e.full.id2_n, e.full.id2.size()) : 0;
        w.u8(e.full.valid && e.full.id2_ack); w.u8(static_cast<uint8_t>(n));
        w.rows(e.full.id2.data(), n, kU32);
        put_plug(w, e.full.valid ? e.full.p2 : cable_full::Plug{});
        return w.size();
    }
    if (part == 1) {
        const size_t n = std::min<size_t>(e.num_vdos, e.vdo.size());
        w.rows(e.vdo.data(), n, kU32);
        return w.size();
    }
    if (part == 2) {
        w.fields(&e, kPack<
            K2_F(T, sop, 1), K2_F(T, spec_rev, 1), K2_F(T, vdo_version, 1), K2_F(T, latency_code, 1),
            K2_F(T, termination, 1), K2_F(T, flags, 1), K2_F(T, max_temp_c, 1), K2_F(T, shutdown_temp_c, 1),
            K2_F(T, u3_power, 1), K2_F(T, usb_lanes, 1), K2_F(T, answered_orientation, 1),
            K2_F(T, answered_hdr_rev, 1), K2_F(T, answered_svdm, 1), K2_F(T, answered_attempt, 1),
            K2_F(T, read_mode, 1), K2_F(T, read_acks, 1), K2_F(T, pull_down, 1)>);
        return w.size();
    }
    w.fields(&e, kPack<
        K2_F(T, valid, 1), K2_F(T, is_active, 1), K2_F(T, vid, 2), K2_F(T, pid, 2), K2_F(T, xid, 4),
        K2_F(T, hw_rev, 1), K2_F(T, fw_rev, 1), K2_F(T, max_a, 1), K2_F(T, max_v, 1), K2_F(T, max_w, 2),
        K2_F(T, num_vdos, 1)>);
    w.text(e.vendor); w.u8(0); w.text(e.speed);
    return w.size();
}

size_t encode_identity(std::span<uint8_t> out, const IdentitySnapshot &s) {
    using T = IdentitySnapshot;
    Writer w(out);
    const size_t n = std::min<size_t>(s.num_svids, s.svids.size());
    w.fields(&s, kPack<K2_F(T, flags, 1), K2_F(T, valid, 1), K2_F(T, vid, 2), K2_F(T, pid, 2), K2_F(T, bcd, 2)>);
    w.u8(static_cast<uint8_t>(n));
    w.rows(s.svids.data(), n, kU16);
    w.text(s.vendor); w.u8(0); w.text(s.model);
    return w.size();
}

size_t encode_pd_trigger(std::span<uint8_t> out, const PdTriggerSnapshot &s) {
    using T = PdTriggerSnapshot;
    return pack_out(out, &s, kPack<
        K2_F(T, state, 1), K2_F(T, result, 1), K2_F(T, held, 1), K2_F(T, epr, 1), K2_F(T, pos, 1), K2_F(T, mv, 2),
        K2_F(T, ma, 2), K2_F(T, hard_resets, 4), K2_F(T, source_hard_resets, 4), K2_F(T, pin, 1),
        K2_F(T, trial_line, 1), K2_F(T, trial_moves, 1), K2_F(T, auto_hold, 1), K2_F(T, obs_flags, 1),
        K2_F(T, obs_pos, 1), K2_F(T, obs_mv, 2), K2_F(T, obs_ma, 2), K2_F(T, con_valid, 1),
        K2_F(T, con_mv, 2), K2_F(T, con_ma, 2), K2_F(T, cut_line, 1), K2_F(T, detached, 1),
        K2_F(T, cable, 1), K2_F(T, cable_asked, 1), K2_F(T, asked_mv, 2), K2_F(T, asked_ma, 2), K2_F(T, offered_ma, 2),
        K2_F(T, cable_seq, 2)>.data());
}

size_t encode_pd_detach(std::span<uint8_t> out, const PdDetachResult &r) {
    using T = PdDetachResult;
    return pack_out(out, &r, kPack<K2_F(T, result, 1), K2_F(T, t_ms, 4), K2_F(T, vbus_mv, 2)>.data());
}

size_t encode_match(std::span<uint8_t> out, const MatchSnapshot &s) {
    using T = MatchSnapshot;
    Writer w(out);
    const size_t n = std::min<size_t>(s.rows, s.row.size());
    w.fields(&s, kPack<
        K2_F(T, caps_seen, 1), K2_F(T, request_seen, 1), K2_F(T, sink_ok, 1), K2_F(T, flags, 1),
        K2_F(T, verdict, 1)>);
    w.u8(static_cast<uint8_t>(n));
    w.fields(&s, kPack<
        K2_F(T, want_pos, 1), K2_F(T, want_mv, 2), K2_F(T, want_ma, 2), K2_F(T, need_ma, 2), K2_F(T, have_ma, 2),
        K2_F(T, src_max_mv, 2), K2_F(T, src_max_w, 2)>);
    w.rows(s.row.data(), n, kU8);
    return w.size();
}

size_t encode_usb_link(std::span<uint8_t> out, const UsbLinkSnapshot &s, bool detail) {
    using T = UsbLinkSnapshot;
    Writer w(out);
    if (detail) {
        w.fields(&s, kPack<
            K2_F(T, tbt_seen, 1), K2_F(T, dp_seen, 1), K2_F(T, cable, 1), K2_F(T, adv, 1), K2_F(T, tbt_mode, 4),
            K2_F(T, dp_mode, 4), K2_F(T, cable_tbt, 4), K2_F(T, ufp_vdo, 4), K2_F(T, dfp_vdo, 4)>);
        return w.size();
    }
    w.fields(&s, kPack<
        K2_F(T, family, 1), K2_F(T, tbt, 1), K2_F(T, conf, 1), K2_F(T, source, 1), K2_F(T, flags, 1),
        K2_F(T, mbps, 4)>);
    w.text(std::string_view(s.text.data(), std::min<size_t>(s.text_len, s.text.size())));
    return w.size();
}

size_t encode_memory(std::span<uint8_t> out, const MemorySnapshot &s) {
    using T = MemorySnapshot;
    Writer w(out);
    w.fields(&s, kPack<
        K2_F(T, ram_total, 4), K2_F(T, ram_static, 4), K2_F(T, psp_size, 4), K2_F(T, psp_now, 4),
        K2_F(T, psp_low, 4), K2_F(T, msp_size, 4), K2_F(T, msp_low, 4), K2_F(T, fs_blocks, 4), K2_F(T, fs_used, 4),
        K2_F(T, image_bytes, 4), K2_F(T, flash_bytes, 4), K2_F(T, fs_block_bytes, 2)>);
    w.u8(static_cast<uint8_t>((s.fs_valid ? 1 : 0) | (s.ok ? 2 : 0)));
    w.fields(&s, kPack<
        K2_F(T, rings, 1), K2_F(T, rings_addr, 4), K2_F(T, save_ms, 2), K2_F(T, save_erases, 1),
        K2_F(T, save_store, 1), K2_F(T, save_bytes, 2)>);
    return w.size();
}

size_t encode_fs_check(std::span<uint8_t> out, const FsCheckInfo &c) {
    using T = FsCheckInfo;
    return pack_out(out, &c, kPack<
        K2_F(T, ok, 1), K2_F(T, floor_ok, 1), K2_F(T, used, 2), K2_F(T, total, 2), K2_F(T, card.files, 1),
        K2_F(T, card.records, 2), K2_F(T, card.bad, 1), K2_F(T, card.blocks, 1), K2_F(T, emk.files, 1),
        K2_F(T, emk.records, 2), K2_F(T, emk.bad, 1), K2_F(T, emk.blocks, 1)>.data());
}

size_t encode_fs_scrub(std::span<uint8_t> out, const FsScrubInfo &s) {
    using T = FsScrubInfo;
    return pack_out(out, &s, kPack<
        K2_F(T, ok, 1), K2_F(T, erased, 2), K2_F(T, merged, 1), K2_F(T, dups, 1), K2_F(T, tmps, 1),
        K2_F(T, used, 2), K2_F(T, total, 2)>.data());
}

size_t encode_power(std::span<uint8_t> out, const PowerSnapshot &s) {
    using T = PowerSnapshot;
    return pack_out(out, &s, kPack<
        K2_F(T, state, 1), K2_F(T, force, 1), K2_F(T, bright_now, 1), K2_F(T, bright, 1),
        K2_F(T, dim_bright, 1), K2_F(T, dim_after_s, 2), K2_F(T, off_after_s, 2), K2_F(T, hclk_div, 1),
        K2_F(T, force_div, 1), K2_F(T, blocked, 1), K2_F(T, panel, 1), K2_F(T, wake_remote, 1),
        K2_F(T, idle_s, 4), K2_F(T, clock_src, 1), K2_F(T, hext_wait, 2)>.data());
}

size_t encode_identify_progress(std::span<uint8_t> out, const IdentifyProgress &p) {
    using T = IdentifyProgress;
    Writer w(out);
    const size_t n = std::min<size_t>(p.num_sink_pdos, p.sink_pdos.size());
    w.fields(&p, kPack<
        K2_F(T, state, 1), K2_F(T, step, 1), K2_F(T, ok_mask, 1), K2_F(T, skipped_mask, 1), K2_F(T, retries, 1)>);
    w.u8(static_cast<uint8_t>(n));
    w.u32(p.revision);
    w.rows(p.sink_pdos.data(), n, kU32);
    return w.size();
}

size_t encode_identify_ext(std::span<uint8_t> out, const IdentifyProgress &p) {
    using T = IdentifyProgress;
    Writer w(out);
    const size_t n = std::min<size_t>(p.sink_ext_len, p.sink_ext.size());
    w.fields(&p, kPack<
        K2_F(T, ok_full, 2), K2_F(T, skipped_full, 2), K2_F(T, dual_role, 1)>);
    w.u8(static_cast<uint8_t>(n));
    w.rows(p.sink_ext.data(), n, kU8);
    return w.size();
}

size_t encode_reread(std::span<uint8_t> out, const RereadInfo &i) {
    using T = RereadInfo;
    return pack_out(out, &i, kPack<
        K2_F(T, state, 1), K2_F(T, step, 1), K2_F(T, mask, 1), K2_F(T, ok_mask, 1), K2_F(T, skipped_mask, 1),
        K2_F(T, pdos_before, 1), K2_F(T, pdos_last, 1), K2_F(T, caps_rx, 1), K2_F(T, flags, 1)>.data());
}

// Chunked (one frame holds kMaxRspPayload = 58 B, the six fields do not fit together): part 0 is the
// header [armed, why, reads, ok, nfields=6]; part k in 1..6 is [part] + one NUL-terminated field, in
// the order maker, product, fw, hw, 0x90-field, serial.
size_t encode_apple_read(std::span<uint8_t> out, const AppleReadInfo &i, uint8_t part) {
    Writer w(out);
    if (part == 0) {
        w.fields(&i, kPack<K2_F(AppleReadInfo, armed, 1), K2_F(AppleReadInfo, why, 1), K2_F(AppleReadInfo, reads, 1), K2_F(AppleReadInfo, ok, 1)>);
        w.u8(6);
        return w.size();
    }
    static constexpr std::string_view AppleReadInfo::*kFields[6] = {
        &AppleReadInfo::maker, &AppleReadInfo::product, &AppleReadInfo::fw,
        &AppleReadInfo::hw, &AppleReadInfo::field90, &AppleReadInfo::serial,
    };
    w.u8(part);
    w.text(i.*kFields[part - 1]);
    w.u8(0);
    return w.size();
}

#if K2_OPPO_PROBE
// Chunked like the Apple readout: part 0 = [0, running, end, steps, skip_swap, dfp, swap_waits, diff, outcome x 6]; part k in
// 1..5 = [k, n, n x u32 LE]: the Auth, Power and Exapdo answers as received, then the SPR caps before and after.
size_t encode_oppo(std::span<uint8_t> out, const OppoView &v, uint8_t part) {
    Writer w(out);
    w.u8(part);
    if (v.r == nullptr) return w.size();
    using O = pd::oppo::Result;
    const O &r = *v.r;
    if (part == 0) {
        w.u8(v.running ? 1 : 0); w.fields(&r, kPack<K2_F(O, end, 1), K2_F(O, steps, 1), K2_F(O, skip_swap, 1), K2_F(O, dfp, 1), K2_F(O, swap_waits, 1), K2_F(O, diff, 1), K2_F_ALL(O, out)>);
        return w.size();
    }
    const pd::oppo::Words &l = part <= 3 ? r.vdm[part - 1u] : part == 4 ? r.before : r.after;
    w.u8(l.n);
    w.rows(l.w.data(), l.n, kU32);
    return w.size();
}
#endif   // K2_OPPO_PROBE

namespace detail {

int32_t rsp_buf(Status st, size_t len) { return st == Status::Ok ? static_cast<int32_t>(len) : rsp_err(st, len); }
int32_t rsp_byte(uint8_t *buf, Status st, uint8_t v) { buf[0] = v; return rsp_buf(st, 1); }
int32_t rsp_ok_byte(uint8_t *buf, uint8_t v) { buf[0] = v; return 1; }
int32_t rsp_status_or_byte(uint8_t *buf, Status st, uint8_t v) {
    if (st != Status::Ok) return rsp_err(st);
    buf[0] = v;
    return 1;
}
int32_t rsp_copy_ok(uint8_t *buf, const uint8_t *src, size_t n) {
    __builtin_memcpy(buf, src, n);
    return static_cast<int32_t>(n);
}
int32_t rsp_opt_refusal(uint8_t *buf, uint8_t st, uint8_t refusal) {
    if (refusal == 0) return rsp_err(static_cast<Status>(st));
    buf[0] = refusal;
    return rsp_err(static_cast<Status>(st), 1);
}

bool finish_reply(uint8_t *out, uint8_t cmd, uint8_t seq, int32_t res) {
    Status st = Status::Ok;
    size_t n = static_cast<size_t>(res);
    if (res < 0) {
        const uint32_t u = static_cast<uint32_t>(-res);
        st = static_cast<Status>(u & 0xFFu);
        n = u >> 8;
    }
    const size_t len = std::min(n, kMaxRspPayload);
    out[0] = kRspMagic0;
    out[1] = kRspMagic1;
    out[2] = cmd;
    out[3] = seq;
    out[4] = static_cast<uint8_t>(st);
    out[5] = static_cast<uint8_t>(len);
    if (len < kMaxRspPayload) __builtin_memset(out + kRspHeader + len, 0, kMaxRspPayload - len);
    return true;
}

int32_t chunk_hdr(uint8_t *buf, size_t hdr_off, uint16_t off, uint16_t total, size_t n, size_t stride) {
    uint8_t *h = buf + hdr_off;
    wr16(h, off);
    wr16(h + 2, total);
    h[4] = static_cast<uint8_t>(n);
    return static_cast<int32_t>(hdr_off + 5 + n * stride);
}

int32_t chunk_read(const ChunkSpec &c, ChunkReader reader, void *ctx) {
    if (c.off > c.total) return kErrBadArg;
    const size_t want = std::min<size_t>(c.max_chunk, c.total - c.off);
    const size_t n = want ? std::min(want, reader(ctx, c.off, std::span<uint8_t>(c.buf + c.hdr_off + 5, want))) : 0;
    return chunk_hdr(c.buf, c.hdr_off, c.off, c.total, n);
}

int32_t spec_read_empty(uint8_t *buf, uint32_t run, uint16_t off) {
    if (off > 0) return kErrBadArg;
    wr32(buf, run);
    wr16(buf + 4, 0);
    wr16(buf + 6, 0);
    buf[8] = 0;
    return static_cast<int32_t>(kCtSpecRowsHeader);
}

#if K2_EEPROM_WRITE || K2_EEPROM_CAL_CLEAR
int32_t eeprom_cas_rsp(uint8_t *buf, const CasRsp &r) {
    buf[0] = r.err;
    buf[1] = r.flags;
    __builtin_memcpy(buf + 2, r.before, r.len);
    __builtin_memcpy(buf + 2 + r.len, r.after, r.len);
    return static_cast<int32_t>(2 + 2 * size_t(r.len));
}
#endif

int parse_magic_reset(std::span<const uint8_t> p, uint32_t magic) {
    if (p.size() != 4 && p.size() != 5) return -1;
    if (rd32(p.data()) != magic || (p.size() == 5 && p[4] > 1)) return -2;
    return p.size() == 5 ? p[4] : 0;
}

Status check_sub_len(std::span<const uint8_t> p, size_t want) {
    if (want == 0) return Status::BadArg;
    return p.size() == want ? Status::Ok : Status::BadLength;
}

Status parse_power_set(std::span<const uint8_t> p, PowerSet &s) {
    const uint8_t mask = p[0];
    if ((mask & ~kPowerMaskAll) != 0 || p.size() != power_set_len(mask)) return Status::BadLength;
    s = {};
    s.mask = mask;
    size_t i = 1;
    if (mask & kPowerBright) s.bright = p[i++];
    if (mask & kPowerDimBright) s.dim_bright = p[i++];
    if (mask & kPowerDimAfter) { s.dim_after_s = rd16(&p[i]); i += 2; }
    if (mask & kPowerOffAfter) { s.off_after_s = rd16(&p[i]); i += 2; }
    if (mask & kPowerForce) s.force = p[i++];
    if (mask & kPowerForceDiv) s.force_div = p[i++];
    if (mask & kPowerWake) s.wake_remote = p[i++];
    const bool div_ok = s.force_div <= 8 && (s.force_div & (s.force_div - 1)) == 0;
    if (s.bright > 100 || s.dim_bright > 100 || s.force > 3 || !div_ok || s.wake_remote > 1) return Status::BadArg;
    return Status::Ok;
}

Status validate_charger_units(std::span<const uint8_t> p) {
    if (p.empty() || p.size() != size_t(p[0]) + 1) return Status::BadLength;
    if (p[0] > charger_test::kMaxUnits) return Status::BadArg;
    uint32_t seen = 0;
    for (const uint8_t u : p.subspan(1)) {
        if (u >= static_cast<uint8_t>(charger_test::Unit::Count) || (seen & (1u << u))) return Status::BadArg;
        seen |= 1u << u;
    }
    return Status::Ok;
}

namespace {
// Table-driven sub-op validator: byte 0 = op count, then 3 bytes per op: {min_len, max_len, flags}.
// flags: bit0 = needs_write, bit1 = last byte must be 1 (confirm byte).
// 4 register args (p.data, p.size, tbl, needs_write).
constexpr uint8_t kOpWr = 1, kOpConfirm1 = 2;
[[gnu::noinline]] Status validate_ops(std::span<const uint8_t> p, const uint8_t *t, bool *needs_write = nullptr) {
    if (needs_write) *needs_write = false;
    if (p.empty()) return Status::BadLength;
    const uint8_t op = p[0];
    if (op >= t[0]) return Status::BadArg;
    const uint8_t *r = t + 1 + 3 * size_t(op);
    if (r[0] == 0) return Status::BadArg;
    if (needs_write && (r[2] & kOpWr)) *needs_write = true;
    if (p.size() < r[0] || p.size() > r[1]) return Status::BadLength;
    if ((r[2] & kOpConfirm1) && p.back() != 1) return Status::BadArg;
    return Status::Ok;
}
}  // namespace

Status validate_reread(std::span<const uint8_t> p) {
    static constexpr uint8_t kT[] = {11, 1,1,0, 2,2,0, 1,1,0, 2,2,0, 2,2,0, 2,2,0, 2,2,0, 1,1,0, 2,2,0, 2,2,0, 2,2,0};
    const Status st = validate_ops(p, kT);
    if (st != Status::Ok || p.size() < 2) return st;
    static constexpr uint8_t kMin[] = {0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 1};
    static constexpr uint8_t kMax[] = {0, kRereadMaxMask, 0, kSinkCapExtMaxMode, 2, 1, 2, 0, 255, 1, kRereadMaxMask};
    return (p[1] < kMin[p[0]] || p[1] > kMax[p[0]]) ? Status::BadArg : Status::Ok;
}

Status validate_fc_basic(std::span<const uint8_t> p) {
    switch (p[0]) {
    case kFcStatus:
    case kFcReset:
        return p.size() == 1 ? Status::Ok : Status::BadLength;
    case kFcScan:
        if (p.size() > 2) return Status::BadLength;
        if (p.size() < 2 || !(p[1] & kFcConfirm) || (p[1] & ~kFcFlagMask)) return Status::BadArg;
        return Status::Ok;
    case kFcTrigger: {
        if (p.size() != 5) return Status::BadLength;
        const uint16_t mv = rd16(&p[2]);
        if (p[1] >= kFcProtoCount || (p[4] & ~kFcFlagMask) ||
            ((mv > kFcSafeMv || (p[4] & kFcAllowInline)) && !(p[4] & kFcConfirm)))
            return Status::BadArg;
        return Status::Ok;
    }
    default:
        return Status::BadArg;
    }
}

Status validate_svooc_start(std::span<const uint8_t> p, svooc::Params &sp) {
    if (p.size() != 4 && p.size() != kSvoocStartExtBytes) return Status::BadLength;
    if ((p[2] & ~kSvoocStartMask) || p[3] > kSvoocCapMaxS) return Status::BadArg;
    if (!(p[2] & kFcConfirm)) return Status::NeedConfirm;
    if ((p[2] & kSvoocPhone) && (p[2] & kSvoocProbe)) return Status::BadArg;
    sp.profile = (p[2] & kSvoocPhone) ? svooc::Profile::Phone : (p[2] & kSvoocProbe) ? svooc::Profile::Probe : svooc::Profile::Fixed;
    if (p.size() == kSvoocStartExtBytes) {
        sp.i86_first = p[4]; sp.i86_esc = p[5]; sp.r82 = p[6];
        sp.vtarget_mv = rd16(&p[7]); sp.esc_at_s = p[9];
    }
    return Status::Ok;
}

Status validate_emlib(std::span<const uint8_t> p, bool &needs_write) {
    static_assert(kEmList == 0 && kEmGet == 1 && kEmSave == 2 && kEmDelete == 3 && kEmRename == 4 &&
                  kEmSpoof == 5 && kEmLearn == 6 && kEmUnmatched == 7 && kEmRecord == 8);
    static constexpr uint8_t kT[] = {
        9,
        1, 2, 0,                           // kEmList
        3, 3, 0,                           // kEmGet
        1, 1, kOpWr,                       // kEmSave
        4, 4, kOpWr | kOpConfirm1,         // kEmDelete
        4, 3 + kEmNameMax, kOpWr,          // kEmRename
        2, 255, 0,                         // kEmSpoof
        2, 255, 0,                         // kEmLearn
        2, 2, 0,                           // kEmUnmatched
        5, 5, 0,                           // kEmRecord
    };
    const Status st = validate_ops(p, kT, &needs_write);
    if (st != Status::Ok) return st;
    if (p[0] == kEmSpoof) {
        if (p[1] > kEmSpoofBuiltin) return Status::BadArg;
        if (p[1] == kEmSpoofBuiltin && p.size() == 3 && !emrec::builtin_id_known(p[2])) return Status::BadArg;
        return p.size() == (p[1] == kEmSpoofArm ? 4u : p[1] == kEmSpoofBuiltin ? 3u : 2u) ? Status::Ok : Status::BadLength;
    }
    if (p[0] == kEmLearn) {
        if (p[1] > kEmLearnSave) return Status::BadArg;
        if (p[1] == kEmLearnRun) {
            emk_learn::Options o;
            bool confirm = false;
            return emk_learn::parse_options(p.subspan(2), o, confirm) ? Status::Ok : Status::BadArg;
        }
        if (p[1] == kEmLearnSave) needs_write = true;
        if (p[1] == kEmLearnEntry) return p.size() == 3 || p.size() == 4 ? Status::Ok : Status::BadLength;
        return p.size() == 2 ? Status::Ok : Status::BadLength;
    }
    if (p[0] == kEmUnmatched)
        return (p[1] == emk_quirk::kSeenTotals || p[1] < emk_quirk::SeenLog::kDepth) ? Status::Ok : Status::BadArg;
    return Status::Ok;
}

Status validate_cards(std::span<const uint8_t> p, bool &needs_write) {
    static_assert(kCardsList == 0 && kCardsGet == 1 && kCardsRename == 2 && kCardsDelete == 3 &&
                  kCardsSetId == 4 && kCardsSteps == 5 && kCardsTag == 6 && kCardsDeep == 7 &&
                  kCardsProv == 8 && kCardsIdent == 9 && kCardsMerge == 10);
    static constexpr uint8_t kT[] = {
        11,
        1, 3, 0,                           // kCardsList
        4, 4, 0,                           // kCardsGet
        4, 3 + kCardsNameMax, kOpWr,       // kCardsRename
        4, 4, kOpWr | kOpConfirm1,         // kCardsDelete
        7, 7, kOpWr,                       // kCardsSetId
        4, 4, 0,                           // kCardsSteps
        3, 3, 0,                           // kCardsTag
        4, 4, 0,                           // kCardsDeep
        4, 4, 0,                           // kCardsProv
        3, 3, 0,                           // kCardsIdent
        6, 6, kOpWr | kOpConfirm1,         // kCardsMerge
    };
    const Status st = validate_ops(p, kT, &needs_write);
    if (st != Status::Ok) return st;
    if (p[0] == kCardsGet) return p[3] < kCardsChunks ? Status::Ok : Status::BadArg;
    if (p[0] == kCardsProv) return p[3] <= 1 ? Status::Ok : Status::BadArg;
    return Status::Ok;
}

Status validate_twin(std::span<const uint8_t> p, bool &needs_write) {
    static_assert(kTwList == 0 && kTwGet == 1 && kTwPredict == 2 && kTwLearn == 3 && kTwRename == 4 &&
                  kTwDelete == 5 && kTwRun == 6 && kTwStatus == 7 && kTwResult == 8 && kTwUsb == 9 &&
                  kTwCancel == 10 && kTwInline == 11 && kTwImport == 12);
    static constexpr uint8_t kT[] = {
#if K2_TWIN_IMPORT
        13,
#else
        12,
#endif
        1, 1, 0,                           // kTwList
        3, 3, 0,                           // kTwGet
        2, 2, 0,                           // kTwPredict
        3, 3 + kTwNameMax, 0,              // kTwLearn
        3, 2 + kTwNameMax, kOpWr,          // kTwRename
        3, 3, kOpWr | kOpConfirm1,         // kTwDelete
        3, 255, kOpWr,                     // kTwRun
        1, 1, 0,                           // kTwStatus
        2, 2, 0,                           // kTwResult
        3, 3, 0,                           // kTwUsb
        1, 1, 0,                           // kTwCancel
        2, 255, 0,                         // kTwInline
#if K2_TWIN_IMPORT
        4, 255, kOpWr,                     // kTwImport
#endif
    };
    const Status st = validate_ops(p, kT, &needs_write);
    if (st != Status::Ok) return st;
    auto seq_ok = [&](size_t i) { return p[i] >= 1 && p[i] <= kTwMax; };
    switch (p[0]) {
    case kTwGet:     return (seq_ok(1) && p[2] < kTwParts) ? Status::Ok : Status::BadArg;
    case kTwPredict:
    case kTwResult:
    case kTwRename:
    case kTwDelete:  return seq_ok(1) ? Status::Ok : Status::BadArg;
    case kTwUsb:     return (seq_ok(1) && p[2] <= 1) ? Status::Ok : Status::BadArg;
    case kTwLearn:
        if (p[1] > 1 || (p[2] & ~kTwLearnDry) != 0) return Status::BadArg;
        needs_write = (p[2] & kTwLearnDry) == 0;
        return Status::Ok;
    case kTwRun:
        if (p.size() != 3u + p[2]) return Status::BadLength;
        if ((p[1] & ~kTwRunConfirm) != 0 || p[2] > kTwMax) return Status::BadArg;
        for (size_t i = 0; i < p[2]; ++i) {
            if (!seq_ok(3 + i)) return Status::BadArg;
            for (size_t j = 0; j < i; ++j)
                if (p[3 + j] == p[3 + i]) return Status::BadArg;
        }
        return (p[1] & kTwRunConfirm) == 0 ? Status::NeedConfirm : Status::Ok;
#if K2_TWIN_IMPORT
    case kTwImport: {
        const size_t idx = p[2] & ~kTwImportLast, n = p.size() - 3;
        if (p[1] > kTwMax || idx >= kTwParts) return Status::BadArg;
        const bool last = (p[2] & kTwImportLast) != 0;
        if (n > kTwImportChunk || (!last && n != kTwImportChunk)) return Status::BadLength;
        return idx * kTwImportChunk + n <= kTwFileMax ? Status::Ok : Status::BadLength;
    }
#endif
    case kTwInline:
        switch (p[1]) {
        case kTwIqStatus:
        case kTwIqAbort:
            return p.size() == 2 ? Status::Ok : Status::BadLength;
        case kTwIqStart:
            needs_write = true;
            if (p.size() < 3) return Status::BadLength;
            if ((p[2] & ~(kTwIqDry | kTwIqConfirm | kTwIqSpoof)) != 0) return Status::BadArg;
            if (p.size() > ((p[2] & kTwIqSpoof) != 0 ? kTwIqSpoofHead : 3) + kTwNameMax ||
                ((p[2] & kTwIqSpoof) != 0 && p.size() < kTwIqSpoofHead))
                return Status::BadLength;
            if ((p[2] & kTwIqSpoof) != 0 && p[3] > 1) return Status::BadArg;
            return (p[2] & kTwIqConfirm) == 0 ? Status::NeedConfirm : Status::Ok;
        case kTwIqAnswers:
            if (p.size() != 3) return Status::BadLength;
            return p[2] < kTwIqParts ? Status::Ok : Status::BadArg;
        default:
            return Status::BadArg;
        }
    default:
        return Status::Ok;
    }
}

Status validate_blackbox(std::span<const uint8_t> p, uint32_t &arg) {
    static_assert(kBbRead == 0 && kBbClear == 1 && kBbFreeze == 2 && kBbStatus == 3 &&
                  kBbCapList == 4 && kBbCapRead == 5 && kBbCapClear == 6);
    static constexpr uint8_t kT[] = {7, 1,5,0, 1,1,0, 2,2,0, 1,1,0, 1,1,0, 4,4,0, 1,1,0};
    arg = 0;
    const Status st = validate_ops(p, kT);
    if (st != Status::Ok) return st;
    if (p[0] == kBbRead) {
        if (p.size() != 1 && p.size() != 5) return Status::BadLength;
        if (p.size() == 5) arg = rd32(&p[1]);
    } else if (p[0] == kBbFreeze) {
        arg = p[1];
    } else if (p[0] == kBbCapRead) {
        arg = static_cast<uint32_t>(p[1]) << 16 | rd16(&p[2]);
    }
    return Status::Ok;
}

Status validate_transcap(std::span<const uint8_t> p) {
    static_assert(kTcStatus == 0 && kTcArm == 1 && kTcTrigger == 2 && kTcDisarm == 3 && kTcSave == 4 &&
                  kTcLive == 5 && kTcList == 6 && kTcStored == 7 && kTcClear == 8);
    static constexpr uint8_t kT[] = {9, 1,1,0, 1,1,0, 1,1,0, 1,1,0, 1,1,0, 5,5,0, 1,1,0, 9,9,0, 1,1,0};
    return validate_ops(p, kT);
}

Status validate_trace_hid(std::span<const uint8_t> p) {
    static_assert(kThStop == 0 && kThStart == 1 && kThKeepalive == 2 && kThStatus == 3);
    static constexpr uint8_t kT[] = {4, 1,1,0, 4,4,0, 1,1,0, 1,1,0};
    const Status st = validate_ops(p, kT);
    if (st != Status::Ok) return st;
    return (p[0] == kThStart && (p[1] & ~kThFlagAll) != 0) ? Status::BadArg : Status::Ok;
}

}  // namespace detail

}  // namespace k2::remote
