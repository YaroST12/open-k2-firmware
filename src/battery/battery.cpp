// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Battery efficiency recorder, pure logic: see k2/battery/battery.hpp.
#include "k2/battery/battery.hpp"

#include <utility>

#include "k2/core/ringlog.hpp"

namespace k2::battery {

namespace {
[[gnu::noinline]]
std::uint64_t udiv64_by_u16(std::uint64_t x, std::uint16_t d) {
    const std::uint32_t hi = std::uint32_t(x >> 32);
    if (hi == 0) return std::uint32_t(x) / d;
    const std::uint32_t q_hi = hi / d;
    std::uint32_t rem = hi % d;
    const std::uint32_t lo = std::uint32_t(x);
    const std::uint32_t w2 = (rem << 16) | (lo >> 16);
    const std::uint32_t q2 = w2 / d;
    rem = w2 % d;
    const std::uint32_t w1 = (rem << 16) | (lo & 0xFFFFu);
    return (std::uint64_t(q_hi) << 32) | (std::uint64_t(q2) << 16) | (w1 / d);
}

std::uint64_t udiv64(std::uint64_t num, std::uint64_t den) {
    if (den == 0 || num < den) return 0;
    if ((num >> 32) == 0 && (den >> 32) == 0) {
        return std::uint32_t(num) / std::uint32_t(den);
    }
    int shift = __builtin_clzll(den) - __builtin_clzll(num);
    den <<= shift;
    std::uint64_t q = 0;
    for (; shift >= 0; --shift) {
        q <<= 1;
        if (num >= den) {
            num -= den;
            q |= 1;
        }
        den >>= 1;
    }
    return q;
}

std::int64_t sdiv64_by_u16(std::int64_t num, std::uint16_t den) {
    const bool neg = num < 0;
    const std::uint64_t mag = neg ? std::uint64_t(-(num + 1)) + 1u : std::uint64_t(num);
    const std::uint64_t q = udiv64_by_u16(mag, den);
    return neg ? -std::int64_t(q) : std::int64_t(q);
}

std::int64_t sdiv64_by_u32(std::int64_t num, std::uint32_t den) {
    const bool neg = num < 0;
    const std::uint64_t mag = neg ? std::uint64_t(-(num + 1)) + 1u : std::uint64_t(num);
    const std::uint64_t q = udiv64(mag, den);
    return neg ? -std::int64_t(q) : std::int64_t(q);
}

// The area of one trapezoid of a and b over dt (in their unit x ms), the part above zero to `pos` and the part below to
// `neg`; a step that changes sign is split where the line crosses zero, so the two parts are the two triangles.
void split(std::int64_t a, std::int64_t b, std::int64_t dt, std::uint64_t &pos, std::uint64_t &neg) {
    if (a >= 0 && b >= 0) { pos += std::uint64_t((a + b) * dt) >> 1; return; }
    if (a <= 0 && b <= 0) { neg += std::uint64_t(-(a + b) * dt) >> 1; return; }
    const std::int64_t span = a > b ? a - b : b - a;   // |a| + |b|
    const std::int64_t up = a > 0 ? a : b, down = a > 0 ? -b : -a;
    const std::uint64_t den = std::uint64_t(span) * 2u;
    pos += udiv64(std::uint64_t(up * up) * std::uint64_t(dt), den);
    neg += udiv64(std::uint64_t(down * down) * std::uint64_t(dt), den);
}
}  // namespace

void integrate(Flow &f, std::int32_t mv0, std::int32_t ma0, std::int32_t mv1, std::int32_t ma1, std::uint32_t dt_ms) {
    // mW = mV x mA / 1000; the power changes sign with the current (VBUS is never negative).
    const std::int64_t p0 = sdiv64_by_u16(std::int64_t(mv0) * ma0, 1000u);
    const std::int64_t p1 = sdiv64_by_u16(std::int64_t(mv1) * ma1, 1000u);
    split(p0, p1, dt_ms, f.uj_fwd, f.uj_rev);
    split(ma0, ma1, dt_ms, f.uc_fwd, f.uc_rev);
}

// ---- Curve -----------------------------------------------------------------------------------------------------------------

void Curve::pack(std::uint8_t *p, std::int32_t mv, std::int32_t ma) {
    std::int32_t v = (mv + 5) / 10, i = ma >= 0 ? (ma + 2) / 4 : -((-ma + 2) / 4);
    v = v < 0 ? 0 : v > 4095 ? 4095 : v;
    i = i < -2048 ? -2048 : i > 2047 ? 2047 : i;
    const std::uint32_t u = std::uint32_t(i) & 0xFFFu;
    p[0] = std::uint8_t(v);
    p[1] = std::uint8_t(v >> 8 | (u & 0xF) << 4);
    p[2] = std::uint8_t(u >> 4);
}

[[gnu::noinline]] void Curve::unpack(const std::uint8_t *p, std::int32_t &mv, std::int32_t &ma) {
    mv = (p[0] | (p[1] & 0xF) << 8) * 10;
    std::int32_t i = p[1] >> 4 | p[2] << 4;
    if (i & 0x800) i -= 0x1000;
    ma = i * 4;
}

void Curve::point(int i, std::int32_t &mv, std::int32_t &ma) const {
    if (i < 0 || i >= n) { mv = ma = 0; return; }
    unpack(&pts[std::size_t(i) * 3], mv, ma);
}

void Curve::add(std::uint32_t dt_ms, std::int32_t mv, std::int32_t ma) {
    acc_mv_ms += std::int64_t(mv) * dt_ms;
    acc_ma_ms += std::int64_t(ma) * dt_ms;
    acc_ms += dt_ms;
    if (acc_ms < std::uint32_t(interval_s) * 1000u) return;
    if (n == kPoints) {   // full: every pair becomes one point of twice the interval
        if (interval_s > 0x7FFF) { acc_mv_ms = acc_ma_ms = 0; acc_ms = 0; return; }   // ~22 days: the curve stops here
        for (int k = 0; k < kPoints / 2; k++) {
            std::int32_t v0, i0, v1, i1;
            unpack(&pts[std::size_t(2 * k) * 3], v0, i0);
            unpack(&pts[std::size_t(2 * k + 1) * 3], v1, i1);
            pack(&pts[std::size_t(k) * 3], (v0 + v1) / 2, (i0 + i1) / 2);
        }
        n = kPoints / 2;
        if (split != 0xFF) split = std::uint8_t(split / 2);
        interval_s = std::uint16_t(interval_s * 2);
        if (acc_ms < std::uint32_t(interval_s) * 1000u) return;   // the open point now runs to the new interval
    }
    pack(&pts[std::size_t(n) * 3], std::int32_t(sdiv64_by_u32(acc_mv_ms, acc_ms)),
         std::int32_t(sdiv64_by_u32(acc_ma_ms, acc_ms)));
    n++;
    acc_mv_ms = acc_ma_ms = 0;
    acc_ms = 0;
}

namespace {
// A version 1 record keeps no direction: the sign sum of a phase's curve points [from, to) is its current's direction.
bool curve_reverse(const Curve &c, int from, int to) {
    std::int32_t sum = 0, mv, ma;
    for (int i = from; i < to && i < c.n; i++) {
        c.point(i, mv, ma);
        sum += ma;
    }
    return sum < 0;
}
}  // namespace

// ---- Recorder --------------------------------------------------------------------------------------------------------------

Recorder::Start Recorder::start(Mode m, Wiring w, const Config &c, std::uint16_t id) {
    if (active()) return Start::Busy;
    if (!valid(c) || static_cast<std::uint8_t>(m) > 2 || static_cast<std::uint8_t>(w) > 1) return Start::BadArg;
    *this = Recorder{};
    mode_ = m;
    wiring_ = w;
    cfg_ = c;
    id_ = id;
    begin_phase(m == Mode::Discharge ? Kind::Discharge : Kind::Charge);
    return Start::Ok;
}

[[gnu::noinline]] void Recorder::begin_phase(Kind k) {
    Phase &p = ph_[phases_ < 2 ? phases_ : 1];
    if (phases_ < 2) phases_++;
    p.kind = k;
    p.end = End::Running;
    if (phases_ == 2) curve_.mark_split();
    state_ = State::Measuring;
    armed_ = quiet_ = false;
    dirty_ = phases_ == 2;   // a first phase is written when it ends: a run that never measured takes no kept slot
}

[[gnu::noinline]] void Recorder::close_phase(End e, std::uint32_t tail_ms) {
    Phase &p = ph_[current()];
    p.end = e;
    p.ms = p.ms > tail_ms ? p.ms - tail_ms : 0;
    const bool more = mode_ == Mode::RoundTrip && phases_ == 1;
    state_ = more ? State::Between : State::Done;
    armed_ = quiet_ = false;
    primed_ = false;
    if (more) ph_[1] = Phase{.kind = Kind::Discharge};
    dirty_ = true;
}

// The discharge's outflow: moved, the bank sits where the charger was and flows the charge's way; same port, the other way.
std::int32_t Recorder::out_ma(std::int32_t ma) const { return (wiring_ == Wiring::Moved) != ph_[0].in_rev ? ma : -ma; }

// One integration step into phase p: both directions, mapped to the bank's in and out, and the curve. The sign says bottom
// port to top port, not which port the bank is on: the direction that carried more energy in the phase is its own (in for a
// charge, out for a discharge).
void Recorder::step(std::uint32_t dt, std::int32_t mv, std::int32_t ma, Phase &p) {
    p.ms += dt;
    if (dt > kGapMs) { p.gaps++; return; }
    Flow f;
    integrate(f, last_mv_, last_ma_, mv, ma, dt);
    const bool rev = p.in_rev;
    p.uj_in += rev ? f.uj_rev : f.uj_fwd;
    p.uj_out += rev ? f.uj_fwd : f.uj_rev;
    p.uc_in += rev ? f.uc_rev : f.uc_fwd;
    p.uc_out += rev ? f.uc_fwd : f.uc_rev;
    if (p.kind == Kind::Charge ? p.uj_out > p.uj_in : p.uj_in > p.uj_out) {
        std::swap(p.uj_in, p.uj_out);
        std::swap(p.uc_in, p.uc_out);
        p.in_rev = !rev;
    }
    curve_.add(dt, (last_mv_ + mv) / 2, (last_ma_ + ma) / 2);
}

void Recorder::sample(std::uint32_t now_ms, std::int32_t mv, std::int32_t ma, bool online) {
    if (!active()) return;
    if (!online) { primed_ = false; return; }
    ma = deadband(ma);
    if (!primed_) {
        if (resync_) {   // since the boot (a resume), or since the run stopped (a continue in the same boot)
            gap_ms_ += now_ms - last_ms_;
            resync_ = false;
        }
        primed_ = true;
        last_ms_ = now_ms;
        last_mv_ = mv;
        last_ma_ = ma;
        return;
    }
    const std::uint32_t dt = now_ms - last_ms_;
    const std::uint32_t mag = ma < 0 ? std::uint32_t(-ma) : std::uint32_t(ma);
    if (state_ == State::Measuring) {
        step(dt, mv, ma, ph_[current()]);
        if (mag >= cfg_.end_ma) {
            armed_ = true;
            quiet_ = false;
        } else if (armed_ && !quiet_) {
            quiet_ = true;
            quiet_ms_ = now_ms;
        } else if (armed_ && now_ms - quiet_ms_ >= std::uint32_t(cfg_.end_s) * 1000u) {
            close_phase(End::Auto, now_ms - quiet_ms_);
        }
    } else {   // Between: wait for the swap, then for the outflow to hold
        if (!armed_) {
            armed_ = wiring_ == Wiring::Moved ? mv < kVbusGoneMv : mag < cfg_.end_ma;
        } else if (out_ma(ma) >= std::int32_t(cfg_.end_ma)) {
            if (!quiet_) { quiet_ = true; quiet_ms_ = last_ms_; }
            step(dt, mv, ma, ph_[1]);   // counted from the first outflow sample
            if (now_ms - quiet_ms_ >= kStartHoldMs) {
                begin_phase(Kind::Discharge);   // keeps what the hold counted
                armed_ = true;                  // it flows: the end rule is armed
            }
        } else if (quiet_) {   // the outflow stopped before it held: what it counted goes
            quiet_ = false;
            ph_[1] = Phase{.kind = Kind::Discharge};
            curve_.acc_mv_ms = curve_.acc_ma_ms = 0;
            curve_.acc_ms = 0;
        }
    }
    last_ms_ = now_ms;
    last_mv_ = mv;
    last_ma_ = ma;
}

bool Recorder::empty() const {
    Sums s;
    for (int i = 0; i < phases_; i++) {
        s.uwh_in += udiv64_by_u16(ph_[i].uj_in, 3600u);
        s.uwh_out += udiv64_by_u16(ph_[i].uj_out, 3600u);
    }
    return battery::empty(s);
}

bool Recorder::end_phase() {
    if (state_ != State::Measuring) return false;
    close_phase(End::Manual, 0);
    return true;
}

bool Recorder::next() {
    if (state_ != State::Between) return false;
    begin_phase(Kind::Discharge);   // an outflow that had not held yet still counts
    return true;
}

bool Recorder::finish() {
    if (state_ == State::Measuring) close_phase(End::Manual, 0);
    if (state_ == State::Between) {
        ph_[1] = Phase{};
        state_ = State::Done;
        dirty_ = true;
    }
    return state_ == State::Done;
}

void Recorder::to_record(Record &r) const {
    r = Record{};
    r.mode = mode_;
    r.wiring = wiring_;
    r.state = state_ == State::Measuring ? RunState::Measuring : state_ == State::Between ? RunState::Between : RunState::Done;
    r.armed = state_ == State::Measuring && armed_;
    r.gap_s = gap_s();
    r.phases = phases_;
    r.resumes = resumes_;
    r.id = id_;
    r.cfg = cfg_;
    r.interval_s = curve_.interval_s;
    r.points = curve_.n;
    r.split = curve_.split;
    for (int i = 0; i < phases_; i++) {
        const Phase &p = ph_[i];
        r.ph[i] = PhaseRec{p.kind, p.end, p.gaps, p.ms / 1000u,
                           std::uint32_t(udiv64_by_u16(p.uj_in, 3600u)), std::uint32_t(udiv64_by_u16(p.uj_out, 3600u)),
                           std::uint32_t(udiv64_by_u16(p.uc_in, 3600u)), std::uint32_t(udiv64_by_u16(p.uc_out, 3600u)),
                           p.in_rev};
    }
    r.pts = curve_.pts;
}

bool Recorder::restore(const Record &r) {
    if (r.phases == 0 || r.phases > 2 || r.id == 0) return false;
    *this = Recorder{};
    mode_ = r.mode;
    wiring_ = r.wiring;
    cfg_ = r.cfg;
    id_ = r.id;
    phases_ = r.phases;
    resumes_ = r.resumes;
    gap_ms_ = r.gap_s * 1000u;
    for (int i = 0; i < r.phases; i++) {
        const PhaseRec &q = r.ph[i];
        ph_[i] = Phase{q.kind, q.end, q.gaps, q.secs * 1000u, std::uint64_t(q.uwh_in) * 3600u, std::uint64_t(q.uwh_out) * 3600u,
                       std::uint64_t(q.uah_in) * 3600u, std::uint64_t(q.uah_out) * 3600u};
        ph_[i].in_rev = q.in_rev;
    }
    curve_.pts = r.pts;
    curve_.n = r.points;
    curve_.split = r.split;
    curve_.interval_s = r.interval_s;
    if (r.version == 1) {   // an older firmware's file: each phase's direction from its curve
        const int split = curve_.split == 0xFF ? curve_.n : curve_.split;
        for (int i = 0; i < phases_; i++)
            ph_[i].in_rev = curve_reverse(curve_, i ? split : 0, i ? curve_.n : split) != (ph_[i].kind == Kind::Discharge);
    }
    switch (r.state) {
    case RunState::Between:
        state_ = State::Between;
        ph_[1] = Phase{.kind = Kind::Discharge};
        armed_ = wiring_ == Wiring::Moved;   // a moved bank has been unplugged by the time the K2 boots again
        if (resumes_ < 63) resumes_++;
        break;
    case RunState::Measuring:
        if (r.ph[current()].end == End::Running && (r.version != 1 || !battery::empty(sums(r)))) {   // the phase goes on
            state_ = State::Measuring;
            armed_ = r.armed || r.version == 1;   // version 1 kept no end rule state: armed
            resumed();
            break;
        }
        ph_[current()].end = End::Lost;      // version 1 (or an inconsistent record): what it measured since its last write is gone
        state_ = State::Done;
        dirty_ = true;
        break;
    case RunState::Done:
        state_ = State::Done;
        break;
    }
    return true;
}

namespace {
void put16(std::uint8_t *p, std::uint32_t v) { __builtin_memcpy(p, &v, 2); }
void put32(std::uint8_t *p, std::uint32_t v) { __builtin_memcpy(p, &v, 4); }
std::uint16_t get16(const std::uint8_t *p) { std::uint16_t v; __builtin_memcpy(&v, p, 2); return v; }
std::uint32_t get32(const std::uint8_t *p) { std::uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
}  // namespace

// A phase in the file is its PhaseRec up to in_rev, which rides bit 7 of the kind.
static_assert(offsetof(PhaseRec, kind) == 0 && offsetof(PhaseRec, end) == 1 && offsetof(PhaseRec, gaps) == 2 &&
              offsetof(PhaseRec, secs) == 4 && offsetof(PhaseRec, uwh_in) == 8 && offsetof(PhaseRec, uwh_out) == 12 &&
              offsetof(PhaseRec, uah_in) == 16 && offsetof(PhaseRec, uah_out) == 20 && offsetof(PhaseRec, in_rev) == kPhaseBytes);

std::size_t encode(const Record &r, std::span<std::uint8_t> out) {
    if (out.size() < kRecordBytes) return 0;
    std::uint8_t *b = out.data();
    for (std::size_t i = 0; i < kRecordBytes; i++) b[i] = 0;
    b[0] = 'B';
    b[1] = 'R';
    b[2] = kRecordVersion;
    b[3] = std::uint8_t(std::uint8_t(r.mode) | std::uint8_t(r.wiring) << 4);
    b[4] = std::uint8_t(std::uint8_t(r.state) | r.armed << 7);
    b[5] = std::uint8_t((r.phases & 3) | (r.resumes < 63 ? r.resumes : 63) << 2);
    put16(b + 6, r.id);
    put16(b + 8, r.cfg.end_ma);
    put16(b + 10, r.cfg.end_s);
    put16(b + 12, r.interval_s);
    b[14] = r.points;
    b[15] = r.split;
    for (int i = 0; i < 2; i++) {
        std::uint8_t *q = b + 16 + i * kPhaseBytes;
        __builtin_memcpy(q, &r.ph[i], kPhaseBytes);
        q[0] = std::uint8_t(q[0] | r.ph[i].in_rev << 7);
    }
    for (std::size_t i = 0; i < r.pts.size(); i++) b[kHeadBytes + i] = r.pts[i];
    put32(b + kRecordBytesV1 - 2, r.gap_s);
    put16(b + kRecordBytes - 2, ringlog::crc16(0xFFFF, {b, kRecordBytes - 2}));
    return kRecordBytes;
}

bool decode(std::span<const std::uint8_t> in, Record &r) {
    const std::size_t n = in.size();
    const std::uint8_t *b = in.data();
    if (n < 3 || b[0] != 'B' || b[1] != 'R') return false;
    const std::uint8_t ver = b[2];
    if (!(ver == kRecordVersion && n == kRecordBytes) && !(ver == 1 && n == kRecordBytesV1)) return false;
    if (get16(b + n - 2) != ringlog::crc16(0xFFFF, {b, n - 2})) return false;
    const std::uint8_t flags = ver == 1 ? 0 : 0x80;   // the bits version 2 added; version 1 had them clear
    if ((b[3] & 0xF) > 2 || (b[3] >> 4) > 1 || (b[4] & ~flags) > 2 || (b[5] & 3) > 2 || b[14] > Curve::kPoints) return false;
    r = Record{};
    r.version = ver;
    r.mode = Mode(b[3] & 0xF);
    r.wiring = Wiring(b[3] >> 4);
    r.state = RunState(b[4] & 0x7F);
    r.armed = b[4] & flags;
    if (ver != 1) r.gap_s = get32(b + kRecordBytesV1 - 2);
    r.phases = b[5] & 3;
    r.resumes = b[5] >> 2;
    r.id = get16(b + 6);
    r.cfg = Config{get16(b + 8), get16(b + 10)};
    r.interval_s = get16(b + 12);
    r.points = b[14];
    r.split = b[15];
    for (int i = 0; i < 2; i++) {
        const std::uint8_t *q = b + 16 + i * kPhaseBytes;
        if ((q[0] & ~flags) > 1 || q[1] > 3) return false;
        __builtin_memcpy(static_cast<void *>(&r.ph[i]), q, kPhaseBytes);
        r.ph[i].kind = Kind(q[0] & 0x7F);
        r.ph[i].in_rev = q[0] & flags;
        // Version 1 before 05313146 kept the columns by sign: the phase's own column is the one that carried more.
        PhaseRec &p = r.ph[i];
        if (ver == 1 && (p.kind == Kind::Charge ? p.uwh_out > p.uwh_in : p.uwh_in > p.uwh_out)) {
            std::swap(p.uwh_in, p.uwh_out);
            std::swap(p.uah_in, p.uah_out);
        }
    }
    for (std::size_t i = 0; i < r.pts.size(); i++) r.pts[i] = b[kHeadBytes + i];
    return true;
}

Sums sums(const Record &r) {
    Sums s;
    for (int i = 0; i < r.phases && i < 2; i++) {
        s.uwh_in += r.ph[i].uwh_in;
        s.uwh_out += r.ph[i].uwh_out;
        s.uah_in += r.ph[i].uah_in;
        s.uah_out += r.ph[i].uah_out;
        s.secs += r.ph[i].secs;
    }
    return s;
}

std::uint16_t ratio_permille(std::uint64_t out, std::uint64_t in) {
    if (in == 0) return kNoRatio;
    const std::uint64_t p = udiv64(out * 1000u + (in >> 1), in);
    return p >= kNoRatio ? kNoRatio - 1 : std::uint16_t(p);
}

bool has_efficiency(const Record &r) {
    return r.mode == Mode::RoundTrip && r.phases == 2 && r.ph[1].end != End::Running && r.ph[1].end != End::Lost && sums(r).uwh_in > 0;
}

void Recorder::resumed() {
    last_ms_ = 0;      // the old boot's clock: the first sample adds its uptime to the gap (of a resume or a continue)
    if (!active()) return;
    primed_ = false;
    quiet_ = false;    // the quiet timer (and a round trip's outflow hold) ran on the old boot's clock: it starts again
    resync_ = true;
    if (resumes_ < 63) resumes_++;
    if (state_ == State::Measuring) ph_[current()].gaps++;
    // Not dirty: the record on flash already says "running" with this id, and a write now would land mid-measurement. The
    // resume count reaches flash with the next phase boundary.
}


bool Recorder::reopen() {
    if (state_ != State::Done || !phases_) return false;
    state_ = State::Measuring;
    ph_[current()].end = End::Running;
    ph_[current()].gaps++;
    if (resumes_ < 63) resumes_++;
    armed_ = quiet_ = primed_ = false;
    resync_ = dirty_ = true;   // the first sample adds the stop to the gap; the record says measuring again
    return true;
}

}  // namespace k2::battery
