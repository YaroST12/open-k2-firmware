// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power guard over the remote protocol: see k2/guard/guard_wire.hpp.
#include "k2/guard/guard_wire.hpp"

#include <algorithm>

#include "k2/guard/guard.hpp"

namespace k2::guard::wire {

namespace {
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;

struct Head { u8 which, res, flags, own, cut, resets; u16 cut_ms, mv, ma; };
struct FuseBlk { Head h; u8 state, why, retries, bits; FuseCfg cfg; u16 trip_mv, trip_ma, over_ms, gap_ms; };
struct LimitBlk { Head h; u8 on, why, peak, zero; LimitCfg cfg; u32 uwh, uah, secs, tail_ms; };
struct SupplyBlk {
    Head h;
    u8 state, mode, why, pos, type, trip, epr, zero;
    u16 set_mv, set_ma, goal_mv, req_mv;
    std::int16_t trim_mv;
    u16 walk_mv, requests, settle_ms, step, lo, hi, level_ma, ov_mv, oc_ma, trip_mv, trip_ma, over_ms, gap_ms;
};
static_assert(sizeof(Head) == 12 && sizeof(FuseCfg) == kFuseCfgBytes && sizeof(LimitCfg) == kLimitCfgBytes);
static_assert(sizeof(FuseBlk) == kFuseBytes && sizeof(LimitBlk) == kLimitBytes && sizeof(SupplyBlk) == kSupplyBytes);

u16 cap(std::int64_t v) { return u16(std::clamp<std::int64_t>(v, 0, 0xFFFF)); }

template <class T>
std::size_t put(std::span<u8> out, const T& b) {
    __builtin_memcpy(out.data(), &b, sizeof b);
    return sizeof b;
}

std::size_t status(const Service& s, u8 which, Res res, std::span<u8> out) {
    const Facts& f = s.facts();
    // How long the cut took, said only for one that ended with the output down and only when it fits: a give-up after
    // the inline pauses is minutes, not a reaction time.
    const CutState cs = s.cut().state();
    const u32 took = s.cut().took_ms();
    const u16 cut_ms = (cs == CutState::Off || cs == CutState::At5V) && took <= 0xFFFF ? u16(took) : u16(0);
    const Head h{which, u8(res),
                 u8((f.meter ? 1 : 0) | (f.busy ? 2 : 0) | (f.detached ? 4 : 0) | (s.latched() ? 8 : 0) | (f.ready ? 16 : 0)),
                 u8(f.own), u8(cs), s.cut().resets(), cut_ms, cap(f.mv), cap(f.ma)};
    if (which == kFuse) {
        const Fuse& u = s.fuse();
        return put(out, FuseBlk{h, u8(u.state()), u8(u.why()), s.retries_done(),
                                u8((s.retry_waiting() ? 1 : 0) | (s.rebooted_fuse() ? 2 : 0) | (s.supply_latched() ? 4 : 0)), u.cfg(),
                                cap(u.trip_mv()), cap(u.trip_ma()), cap(u.over_ms()), cap(u.gap_ms())});
    }
    if (which == kLimit) {
        const Limiter& l = s.limiter();
        return put(out, LimitBlk{h, l.on(), u8(l.why()), l.peak(), 0, l.cfg(), l.uwh(), l.uah(), l.secs(), l.tail_ms()});
    }
    const Supply& p = s.supply();
    const Level& v = p.level();
    const Fuse& u = s.supply_fuse();
    return put(out, SupplyBlk{h, u8(p.state()), u8(p.mode()), u8(p.why()), v.pos, u8(v.type), u8(u.why()), f.epr, 0, p.set_mv(), p.set_ma(),
                              p.goal_mv(), p.req_mv(), std::int16_t(p.trim_mv()), cap(p.walk_mv()), p.requests(), cap(p.settle_ms()), v.step,
                              v.lo, v.hi, v.ma, u.cfg().ov_mv, u.cfg().oc_ma, cap(u.trip_mv()), cap(u.trip_ma()), cap(u.over_ms()),
                              cap(u.gap_ms())});
}
}  // namespace

std::size_t handle(Service& s, std::span<const u8> p, std::span<u8> out) {
    Res res = Res::Ok;
    u8 which = kFuse;
    const bool confirm = p.size() > 1 && p[1] != 0;
    switch (p[0]) {
    case kStatus: which = p[1] > kSupply ? u8(kSupply) : p[1]; break;
    case kFuseArm: {
        FuseCfg c;
        __builtin_memcpy(&c, &p[2], sizeof c);
        res = s.fuse_arm(c, confirm);
        break;
    }
    case kFuseOff: s.fuse_off(); break;
    case kFuseReset: s.fuse_reset(); break;
    case kLimitArm: {
        LimitCfg c;
        __builtin_memcpy(&c, &p[2], kLimitCfgBytes);
        res = s.limit_arm(c, confirm);
        which = kLimit;
        break;
    }
    case kLimitOff: s.limit_off(); which = kLimit; break;
    case kSupplySet: {
        u16 v[2];
        __builtin_memcpy(v, &p[2], sizeof v);
        res = s.supply_set(v[0], v[1], confirm);
        which = kSupply;
        break;
    }
    case kSupplyOff: s.supply_off(); which = kSupply; break;
    case kTrace: {
        TracePoint t[kTracePre + kTracePost];
        const int n = s.trace(t), at = std::min<int>(p[1], n), k = std::min<int>(n - at, kTracePoints);
        out[0] = u8(n);
        out[1] = u8(s.trace_trip());
        out[2] = u8(k);
        static_assert(sizeof(TracePoint) == 6);
        __builtin_memcpy(&out[3], t + at, std::size_t(k) * sizeof t[0]);
        return 3 + std::size_t(k) * sizeof t[0];
    }
    default: break;
    }
    return status(s, which, res, out);
}

}  // namespace k2::guard::wire
