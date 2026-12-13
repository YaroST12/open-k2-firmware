// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, the toggle detector: finds the PPS / AVS levels that do not hold where their neighbours do (pure, host-tested in
// tests/test_pdspec_toggle.cpp over a real 20 mV map).
//
// Each level of a pass is its residual (output minus request) and its spread. A level is a hit when its residual is more than kToggleOffMv
// off the median residual of up to kToggleNb neighbours on each side within kToggleSpanMv, or its own spread is over toggle_spread_mv()
// (the engine hands it a hold's spread, none for a level in doubt no hold reached: a slow settle is not a toggle). The span keeps
// a coarse pass's level from being judged against levels volts away (an offset band 2 V wide would read as off). The neighbours' median
// follows the meter's slow gain drift (-40 mV at 5 V to -20 mV at 21 V on the K2), which a global line fit does not. Streaming: a level
// is judged once kToggleNb levels after it are in, or when its run of levels is cut. A run is cut at a jump (the first level after
// one is a landing and is left out: a source may land a jump 95 mV high and hold it until the next request), at the turn of a pass and
// at a resume. Prototype and data: docs/features/CHARGER_QUIRKS.md `pps-100mv-toggle-near-8v`.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include "k2/core/strpack.hpp"

namespace k2::pdspec {

// Inferred limits (the UGREEN 65W's faults are about 100 mV): a level held steadily off its neighbours (stuck, quiet) by more than
// kToggleOffMv, PPS and AVS alike (a steady 30-40 mV offset is inside accuracy, not a regulation fault); a level that moves while read
// by more than toggle_spread_mv: 1.5 PPS steps, 60 mV AVS.
inline constexpr std::int32_t kToggleOffMv = 60;
constexpr std::int32_t toggle_spread_mv(bool avs) { return avs ? 60 : 30; }
inline constexpr std::size_t kToggleNb = 7;          // neighbours each side ...
inline constexpr std::int32_t kToggleSpanMv = 700;   // ... no further than this from the level's request (a 100 mV pass: all 7)
inline constexpr std::size_t kToggleMinNb = 4;       // fewer: the level is not judged (a slam, a short zone, a 500 mV / 1 V pass)

struct ToggleIn {
    std::int32_t req_mv = 0, out_mv = 0, spread_mv = 0;
    std::uint8_t a = 0;   // the level's place (prog_judge.hpp ProgMeas::a), handed back with the judgement
    bool avs = false;     // the spread limit: toggle_spread_mv(avs)
};
struct ToggleOut {
    std::int32_t req_mv = 0;
    std::int32_t dev_mv = 0;     // residual minus the neighbours' median
    std::int32_t trend_mv = 0;   // the neighbours' median residual (what the level should read, less its request)
    std::int32_t spread_mv = 0;
    std::uint8_t a = 0;
    bool avs = false;
    bool hit = false;
    // The detector's value for the level: the larger of |dev| and the spread.
    constexpr std::int32_t size() const {
        const std::int32_t d = dev_mv < 0 ? -dev_mv : dev_mv;
        return d > spread_mv ? d : spread_mv;
    }
    // The P25 / A25 cell's value and limit: the spread against toggle_spread_mv or |dev| against kToggleOffMv, whichever is nearer its
    // limit (the result keeps the measurement nearest its limit in mV); over it exactly when hit.
    constexpr bool by_spread() const {
        const std::int32_t d = dev_mv < 0 ? -dev_mv : dev_mv;
        return spread_mv - toggle_spread_mv(avs) >= d - kToggleOffMv;
    }
    constexpr std::int32_t value() const { return by_spread() ? spread_mv : dev_mv < 0 ? -dev_mv : dev_mv; }
    constexpr std::int32_t limit() const { return by_spread() ? toggle_spread_mv(avs) : kToggleOffMv; }
};

class ToggleDetector {
public:
    // The run of levels ends: pop() judges the rest with the neighbours they have; the next push() starts a new run and, with landing,
    // is left out.
    void cut(bool landing) {
        closed_ = true;
        skip_ = landing;
    }
    void push(const ToggleIn& in) {
        if (closed_) { next_ = n_; base_ = n_; closed_ = false; }   // a run not popped to its end is dropped
        if (skip_) { skip_ = false; return; }
        if (n_ - next_ > kToggleNb) next_ = n_ - kToggleNb;          // never when the caller pops after every push
        Lvl& l = ring_[n_ % kRing];
        const std::int32_t res = in.out_mv - in.req_mv;
        l.req = static_cast<std::uint16_t>(in.req_mv < 0 ? 0 : in.req_mv > 0xFFFF ? 0xFFFF : in.req_mv);
        l.res = static_cast<std::int16_t>(res < -0x7FFF ? -0x7FFF : res > 0x7FFF ? 0x7FFF : res);
        l.spread = static_cast<std::uint16_t>(in.spread_mv < 0 ? 0 : in.spread_mv > 0xFFFF ? 0xFFFF : in.spread_mv);
        l.a = in.a;
        l.avs = in.avs ? 1 : 0;
        ++n_;
    }
    // The next level ready to judge (kToggleNb levels after it in, or its run cut), false when none is.
    bool pop(ToggleOut& out) {
        while (next_ < n_) {
            if (!closed_ && n_ - next_ - 1 < kToggleNb) return false;
            const std::uint32_t i = next_++;
            const Lvl& l = ring_[i % kRing];
            std::int32_t nb[2 * kToggleNb];
            std::size_t k = 0;
            for (std::uint32_t j = i >= base_ + kToggleNb ? i - kToggleNb : base_; j < n_ && j <= i + kToggleNb; ++j) {
                const Lvl& o = ring_[j % kRing];
                if (j != i && std::abs(int(o.req) - int(l.req)) <= kToggleSpanMv) nb[k++] = o.res;
            }
            if (k < kToggleMinNb) continue;
            for (std::size_t x = 1; x < k; ++x)
                for (std::size_t y = x; y > 0 && nb[y] < nb[y - 1]; --y) { const std::int32_t t = nb[y]; nb[y] = nb[y - 1]; nb[y - 1] = t; }
            const std::int32_t trend = k & 1 ? nb[k / 2] : (nb[k / 2 - 1] + nb[k / 2]) / 2;
            out.req_mv = l.req;
            out.trend_mv = trend;
            out.dev_mv = l.res - trend;
            out.spread_mv = l.spread;
            out.a = l.a;
            out.avs = l.avs != 0;
            out.hit = out.dev_mv > kToggleOffMv || out.dev_mv < -kToggleOffMv || l.spread > toggle_spread_mv(out.avs);
            return true;
        }
        return false;
    }

private:
    static constexpr std::size_t kRing = 2 * kToggleNb + 1;
    struct Lvl { std::uint16_t req; std::int16_t res; std::uint16_t spread; std::uint8_t a, avs; };   // 8 B: in a lent buffer
    static_assert(sizeof(Lvl) == 8);
    std::array<Lvl, kRing> ring_{};
    std::uint32_t n_ = 0, next_ = 0, base_ = 0;
    bool closed_ = false, skip_ = false;
};

// The toggle map: the hit levels of a run joined into windows per APDO, each looked at again from above (Engine probes) for its phase.
enum class TogglePhase : std::uint8_t {
    Unknown,     // not looked at again
    Toggling,    // the 3 s hold spread past toggle_spread_mv
    StuckHigh,   // held still, more than kToggleOffMv over its neighbours' trend
    StuckLow,
    Quiet        // held still on the trend: not seen again
};
constexpr const char* toggle_phase_name(TogglePhase p) {
    switch (p) {
        case TogglePhase::Toggling: return K2_P("toggling");
        case TogglePhase::StuckHigh: return K2_P("stuck high");
        case TogglePhase::StuckLow: return K2_P("stuck low");
        case TogglePhase::Quiet: return K2_P("quiet");
        case TogglePhase::Unknown: break;
    }
    return K2_P("not revisited");
}
inline constexpr std::uint8_t kTgFine = 1;        // a 20 mV level is in it (a pass or a zoom): no zoom needed
inline constexpr std::uint8_t kTgZoomed = 2;
inline constexpr std::uint8_t kTgRevisited = 4;
inline constexpr std::uint8_t kTgAvs = 8;
inline constexpr std::size_t kMaxToggles = 8;     // a run's map (the record carries it whole) ...
inline constexpr std::size_t kMaxPerApdo = 4;     // ... and an APDO's share of it
struct Toggle {
    std::uint8_t pos = 0, flags = 0;
    std::uint8_t looks = 0, seen = 0;            // times looked at (hits and the revisit), and how many of those read off
    TogglePhase phase = TogglePhase::Unknown;
    std::uint16_t lo_mv = 0, hi_mv = 0, at_mv = 0;   // the hit levels' window and its largest one
    std::int16_t size_mv = 0, trend_mv = 0;          // the largest size (ToggleOut::size) and that level's neighbours' trend
};

class ToggleMap {
public:
    // A hit: joins its APDO's entry whose window it lies within join_mv of (the window grows), else a new entry; past kMaxToggles, or
    // kMaxPerApdo for its APDO, it is counted in dropped(). Returns the entry, or nullptr.
    Toggle* add(std::uint8_t pos, bool avs, std::int32_t req_mv, std::int32_t size_mv, std::int32_t trend_mv, bool fine, std::int32_t join_mv) {
        Toggle* t = nullptr;
        std::size_t mine = 0;
        for (std::size_t i = 0; i < n_ && !t; ++i) {
            if (e_[i].pos != pos) continue;
            ++mine;
            if (req_mv >= e_[i].lo_mv - join_mv && req_mv <= e_[i].hi_mv + join_mv) t = &e_[i];
        }
        if (!t) {
            if (n_ == kMaxToggles || mine == kMaxPerApdo) {
                if (dropped_ < 0xFF) ++dropped_;
                return nullptr;
            }
            t = &e_[n_++];
            *t = Toggle{};
            t->pos = pos;
            t->flags = avs ? kTgAvs : 0;
            t->lo_mv = t->hi_mv = t->at_mv = u16(req_mv);
        }
        if (req_mv < t->lo_mv) t->lo_mv = u16(req_mv);
        if (req_mv > t->hi_mv) t->hi_mv = u16(req_mv);
        if (size_mv > t->size_mv) { t->size_mv = i16(size_mv); t->trend_mv = i16(trend_mv); t->at_mv = u16(req_mv); }
        if (fine) t->flags = static_cast<std::uint8_t>(t->flags | kTgFine);
        if (t->looks < 0xFF) ++t->looks;
        if (t->seen < 0xFF) ++t->seen;
        return t;
    }
    std::span<const Toggle> list() const { return {e_.data(), n_}; }
    Toggle& operator[](std::size_t i) { return e_[i]; }
    std::size_t size() const { return n_; }
    std::uint8_t dropped() const { return dropped_; }

    // The phase of a level held still for a while from above: its spread and mean against the trend its neighbours gave.
    static constexpr TogglePhase judge(std::int32_t req_mv, std::int32_t mean_mv, std::int32_t spread_mv, std::int32_t trend_mv, bool avs) {
        if (spread_mv > toggle_spread_mv(avs)) return TogglePhase::Toggling;
        const std::int32_t dev = mean_mv - req_mv - trend_mv;
        return dev > kToggleOffMv ? TogglePhase::StuckHigh : dev < -kToggleOffMv ? TogglePhase::StuckLow : TogglePhase::Quiet;
    }

private:
    static constexpr std::uint16_t u16(std::int32_t v) { return static_cast<std::uint16_t>(v < 0 ? 0 : v > 0xFFFF ? 0xFFFF : v); }
    static constexpr std::int16_t i16(std::int32_t v) { return static_cast<std::int16_t>(v < -0x7FFF ? -0x7FFF : v > 0x7FFF ? 0x7FFF : v); }
    std::array<Toggle, kMaxToggles> e_{};
    std::uint8_t n_ = 0, dropped_ = 0;
};

// P55's up/down compare: a run of requests of one APDO whose level on a pass's way down differs from the level the same request gave
// on its way up by more than the limit (the UGREEN 65W: the first level under 8.0 / 14.0 V on the way down lands +100 mV). Capped as
// the toggle map: kMaxToggles a run, kMaxPerApdo an APDO, the rest counted.
struct UdSpan {
    std::uint8_t pos = 0, flags = 0;          // kTgAvs
    std::uint8_t n = 0;                        // the requests in it
    std::uint16_t lo_mv = 0, hi_mv = 0;        // the requests
    std::int16_t worst_mv = 0;                 // down minus up, the largest by size
};
class SpanList {
public:
    // A request over the limit: joins its APDO's span of the same sign within join_mv, else a new one (or dropped()).
    // False: past the caps, counted in dropped().
    bool add(std::uint8_t pos, bool avs, std::int32_t req_mv, std::int32_t diff_mv, std::int32_t join_mv) {
        UdSpan* t = nullptr;
        std::size_t mine = 0;
        for (std::size_t i = 0; i < n_ && !t; ++i) {
            if (e_[i].pos != pos) continue;
            ++mine;
            if ((e_[i].worst_mv > 0) == (diff_mv > 0) && req_mv >= e_[i].lo_mv - join_mv && req_mv <= e_[i].hi_mv + join_mv) t = &e_[i];
        }
        if (!t) {
            if (n_ == kMaxToggles || mine == kMaxPerApdo) {
                if (dropped_ < 0xFF) ++dropped_;
                return false;
            }
            t = &e_[n_++];
            *t = UdSpan{};
            t->pos = pos;
            t->flags = avs ? kTgAvs : 0;
            t->lo_mv = t->hi_mv = static_cast<std::uint16_t>(req_mv);
        }
        if (req_mv < t->lo_mv) t->lo_mv = static_cast<std::uint16_t>(req_mv);
        if (req_mv > t->hi_mv) t->hi_mv = static_cast<std::uint16_t>(req_mv);
        if (std::abs(diff_mv) > std::abs(int(t->worst_mv)))
            t->worst_mv = static_cast<std::int16_t>(diff_mv < -0x7FFF ? -0x7FFF : diff_mv > 0x7FFF ? 0x7FFF : diff_mv);
        if (t->n < 0xFF) ++t->n;
        return true;
    }
    std::span<const UdSpan> list() const { return {e_.data(), n_}; }
    std::size_t size() const { return n_; }
    std::uint8_t dropped() const { return dropped_; }

private:
    std::array<UdSpan, kMaxToggles> e_{};
    std::uint8_t n_ = 0, dropped_ = 0;
};

// The probe lists on the wire (the version 7 record's lists section, rec::kFlagLists, and the result blob's tail after the provenance):
// the toggle map and P55's up/down spans, each capped (kMaxToggles a run, kMaxPerApdo an APDO) with the count past the caps.
// len u8 (the bytes after it) | nt u4 | ns u4 << 4 | toggles dropped u8 | spans dropped u8 |
// nt x toggle (11 B): pos u4 | phase u3 << 4 | flags u8 (kTg*) | lo_mv, hi_mv, at_mv u16 | size u8 in 10 mV | trend i8 in 10 mV |
//                     looks u4 | seen u4 << 4  (size, trend and the counts saturate)
// ns x span (7 B):   pos u4 | avs u1 << 4 | lo_mv u16 | hi_mv u16 | worst i8 in 10 mV (down minus up) | n u8
// A reader takes the entries the counts give and skips the rest of len (a newer writer's fields).
inline constexpr std::size_t kPlHead = 4, kPlToggle = 11, kPlSpan = 7;
inline constexpr std::size_t kMaxPlBytes = kPlHead + kMaxToggles * (kPlToggle + kPlSpan);
static_assert(kMaxPlBytes - 1 <= 0xFF && kMaxToggles <= 15, "len is a u8, the counts nibbles");
struct ProbeLists {
    std::span<const Toggle> t{};
    std::uint8_t t_drop = 0;
    std::span<const UdSpan> s{};
    std::uint8_t s_drop = 0;
    constexpr bool empty() const { return t.empty() && s.empty() && t_drop == 0 && s_drop == 0; }
    // 0 when there is nothing to list: no section, no tail.
    constexpr std::size_t size() const { return empty() ? 0 : kPlHead + t.size() * kPlToggle + s.size() * kPlSpan; }
    constexpr std::uint8_t at(std::size_t o) const {
        const auto sat_u8 = [](std::int32_t v) { return static_cast<std::uint8_t>(v < 0 ? 0 : v > 0xFF ? 0xFF : v); };
        const auto sat_i8 = [](std::int32_t v) { return static_cast<std::uint8_t>(static_cast<std::int8_t>(v < -0x7F ? -0x7F : v > 0x7F ? 0x7F : v)); };
        const auto nib = [](unsigned v) { return v > 15 ? 15u : v; };
        if (o < kPlHead) {
            switch (o) {
                case 0: return static_cast<std::uint8_t>(size() - 1);
                case 1: return static_cast<std::uint8_t>(t.size() | s.size() << 4);
                case 2: return t_drop;
                default: return s_drop;
            }
        }
        o -= kPlHead;
        if (o < t.size() * kPlToggle) {
            const Toggle& x = t[o / kPlToggle];
            switch (o % kPlToggle) {
                case 0: return static_cast<std::uint8_t>((x.pos & 15) | (static_cast<unsigned>(x.phase) & 7) << 4);
                case 1: return x.flags;
                case 2: return static_cast<std::uint8_t>(x.lo_mv & 0xFF);
                case 3: return static_cast<std::uint8_t>(x.lo_mv >> 8);
                case 4: return static_cast<std::uint8_t>(x.hi_mv & 0xFF);
                case 5: return static_cast<std::uint8_t>(x.hi_mv >> 8);
                case 6: return static_cast<std::uint8_t>(x.at_mv & 0xFF);
                case 7: return static_cast<std::uint8_t>(x.at_mv >> 8);
                case 8: return sat_u8((x.size_mv + 5) / 10);
                case 9: return sat_i8(x.trend_mv / 10);
                default: return static_cast<std::uint8_t>(nib(x.looks) | nib(x.seen) << 4);
            }
        }
        o -= t.size() * kPlToggle;
        const UdSpan& u = s[o / kPlSpan];
        switch (o % kPlSpan) {
            case 0: return static_cast<std::uint8_t>((u.pos & 15) | ((u.flags & kTgAvs) ? 0x10 : 0));
            case 1: return static_cast<std::uint8_t>(u.lo_mv & 0xFF);
            case 2: return static_cast<std::uint8_t>(u.lo_mv >> 8);
            case 3: return static_cast<std::uint8_t>(u.hi_mv & 0xFF);
            case 4: return static_cast<std::uint8_t>(u.hi_mv >> 8);
            case 5: return sat_i8(u.worst_mv / 10);
            default: return u.n;
        }
    }
};

}  // namespace k2::pdspec
