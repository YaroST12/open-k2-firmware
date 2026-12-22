// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Pure 32-bit VBUS ripple analysis and oscilloscope column projection (k2/core/ripple.hpp).
#include "k2/core/ripple.hpp"

#include <algorithm>
#include "k2/core/math_opt.hpp"
#include "k2/drivers/adc_calc.hpp"
#include "k2/core/strpack.hpp"

namespace k2::ripple {

namespace {

std::uint32_t isqrt32(std::uint32_t n) {
    std::uint32_t x = 0, bit = 1u << 30;
    while (bit > n) bit >>= 2;
    while (bit != 0) {
        if (n >= x + bit) {
            n -= x + bit;
            x = (x >> 1) + bit;
        } else {
            x >>= 1;
        }
        bit >>= 2;
    }
    return x;
}

// The shown window of a timebase in 1/16 samples (at most 8000 us * 1000 * 16 = 1.3e8).
std::uint32_t window_q4(std::uint8_t tb, std::uint32_t period_ns, std::uint32_t last) {
    const std::uint32_t us = std::uint32_t{kTimebases[tb < kTimebaseCount ? tb : kDefaultTimebase].us_per_div} * kHorizDivs;
    return std::clamp<std::uint32_t>(us * 16000u / period_ns, 16u, last * 16u);
}

constexpr std::uint16_t kAutoSteps[] = {10, 20, 50, 100, 200, 500, 1000};

// Smallest step whose +-2 divisions hold peak_mv at `pct` percent of full scale.
std::uint16_t step_for(std::uint32_t peak_mv, std::uint32_t pct) {
    for (const std::uint16_t step : kAutoSteps)
        if (peak_mv * 100u <= std::uint32_t{step} * 2u * pct) return step;
    return 1000;
}

// A printed value stays while the new one is within 1/div of it.
template <class T>
T settle(T shown, T now, T div) {
    const T d = now > shown ? now - shown : shown - now;
    return d * div <= shown ? shown : now;
}

}  // namespace

std::int32_t counts_to_mv(std::int32_t delta_q4, std::uint16_t vref_raw) {
    const std::uint32_t mag = static_cast<std::uint32_t>(delta_q4 < 0 ? -delta_q4 : delta_q4);
    const std::uint32_t half_mv = math::mul_div_u32(mag, adc::kVrefMv * 2u * static_cast<std::uint32_t>(kGainNum),
                                                    std::uint32_t{vref_raw ? vref_raw : kNominalVref} * 16u * static_cast<std::uint32_t>(kGainDen));
    const std::int32_t mv = static_cast<std::int32_t>((half_mv + 1u) / 2u);
    return delta_q4 < 0 ? -mv : mv;
}

std::uint16_t auto_mv_per_div(std::uint16_t cur, std::int32_t peak_mv, bool may_shrink) {
    const std::uint32_t peak = static_cast<std::uint32_t>(peak_mv < 0 ? -peak_mv : peak_mv);
    const std::uint16_t need = step_for(peak, 85);
    if (cur == 0 || need > cur) return need;
    return may_shrink ? std::min(cur, step_for(peak, 68)) : cur;
}

const char *timebase_menu_label(std::uint8_t setting) {
    if (setting == 0) return "Auto";
    const std::uint8_t idx = setting - 1 < kTimebaseCount ? static_cast<std::uint8_t>(setting - 1) : kDefaultTimebase;
    return kTimebases[idx].menu_label;
}

std::uint8_t resolve_auto_timebase(std::uint8_t cur_tb, std::uint32_t freq_hz) {
    const auto cycles_x10 = [freq_hz](std::uint8_t tb) {
        const std::uint32_t us = std::uint32_t{kTimebases[tb].us_per_div} * kHorizDivs;
        return freq_hz >= 100000u ? us * (freq_hz / 1000u) / 100u : us * freq_hz / 100000u;
    };
    if (cur_tb >= kTimebaseCount) cur_tb = kDefaultTimebase;
    const std::uint32_t now = cycles_x10(cur_tb);
    if (cur_tb + 1 < kTimebaseCount && now >= 15u && now <= 80u) return cur_tb;   // the slowest rarely triggers: left when it can be
    std::uint8_t tb = 0;
    while (tb + 1 < kTimebaseCount && cycles_x10(tb) < 25u) tb++;
    return tb;
}

bool AutoTime::step(std::uint32_t freq_hz, bool below_floor, bool window_closed) {
    if (below_floor || (locked && !window_closed)) return false;
    const std::uint8_t was = tb;
    if (freq_hz != 0) tb = resolve_auto_timebase(tb, freq_hz);
    else if (tb + 1 < kTimebaseCount) tb++;
    if (freq_hz != 0 || tb == kTimebaseCount - 1) locked = true;
    return tb != was;
}

bool Meter::add(const Shot &s, std::uint32_t freq_hz, std::uint16_t vref_raw, std::uint32_t now_ms) {
    if (!s.valid) return false;
    if (shots_ == 0) {
        run_lo_ = s.lo;
        run_hi_ = s.hi;
        ref_q4_ = s.mean_q4;
        sum_q2_ = 0;
        sum_sq_q4_ = freq_ = 0;
        since_ms_ = now_ms;
    }
    run_lo_ = std::min(run_lo_, s.lo);
    run_hi_ = std::max(run_hi_, s.hi);
    const std::int32_t m_q2 = (std::int32_t{s.mean_q4} - ref_q4_) / 4;
    sum_q2_ += m_q2;
    sum_sq_q4_ += s.ms_q4 + static_cast<std::uint32_t>(m_q2 * m_q2);
    if (freq_hz != 0) freq_ = freq_hz;
    shots_++;
    if (out.valid && now_ms - since_ms_ < kWindowMs && shots_ < kWindowMaxShots) return false;

    const std::int32_t n = shots_;
    const std::int32_t mean_q2 = sum_q2_ / n;
    const std::uint32_t mean_sq = static_cast<std::uint32_t>(mean_q2 * mean_q2);
    const std::uint32_t sq = sum_sq_q4_ / static_cast<std::uint32_t>(n);
    const std::int32_t rms_mv = counts_to_mv(static_cast<std::int32_t>(isqrt32(sq > mean_sq ? sq - mean_sq : 0) * 4u), vref_raw);
    const std::int32_t pp_q4 = (run_hi_ - run_lo_) * 16;
    const std::int32_t center = ref_q4_ + mean_q2 * 4;
    const std::int32_t moved = center - center_q4;
    if (!out.valid || (moved < 0 ? -moved : moved) * 64 > pp_q4) center_q4 = static_cast<std::uint16_t>(center);
    lo = run_lo_;
    hi = run_hi_;
    const std::int32_t pp_mv = counts_to_mv(pp_q4, vref_raw);
    out.below_floor = hi - lo <= kNoiseFloorCounts;
    out.clipped = lo == 0 || hi >= adc::kFullScale;
    out.vpp_mv = settle(out.vpp_mv, pp_mv, std::int32_t{32});
    out.vrms_mv = settle(out.vrms_mv, rms_mv, std::int32_t{32});
    out.freq_hz = out.below_floor ? 0 : settle(out.freq_hz, freq_, std::uint32_t{64});
    out.valid = true;
    shots_ = 0;
    return true;
}

Shot analyze(std::span<const std::uint16_t> samples, std::uint32_t period_ns, std::uint8_t timebase_idx, Trigger trig,
             std::span<std::uint16_t> work) {
    Shot st;
    if (samples.size() <= kSkipSamples + 2 || period_ns == 0) return st;
    const auto s = samples.subspan(kSkipSamples);
    const std::uint32_t n = static_cast<std::uint32_t>(s.size());
    st.valid = true;
    st.win_q4 = static_cast<std::uint16_t>(window_q4(timebase_idx, period_ns, n - 1u));

    std::uint32_t sum = 0;
    st.lo = st.hi = s[0];
    for (const std::uint16_t v : s) {
        st.lo = std::min(st.lo, v);
        st.hi = std::max(st.hi, v);
        sum += v;
    }
    const std::int32_t mean = static_cast<std::int32_t>(sum * 16u / n);
    st.mean_q4 = static_cast<std::uint16_t>(mean);
    // Squares around the rounded mean (512 * 2048^2 fits), then the rounding taken out again.
    const std::int32_t mean_raw = (mean + 8) / 16;
    std::uint32_t sq = 0;
    for (const std::uint16_t v : s) sq += static_cast<std::uint32_t>((v - mean_raw) * (v - mean_raw));
    const std::int32_t e = mean_raw * 16 - mean;
    const std::uint32_t ms = (sq / n) * 16u + (sq % n) * 16u / n, off = static_cast<std::uint32_t>(e * e) / 16u;
    st.ms_q4 = ms > off ? ms - off : 0;
    if (st.below_floor()) return st;

    // Rising crossings of the mean, each confirmed by a swing from `arm` below it to `fire` above it, placed on the line between
    // the two samples around it. The swing follows the RMS, not the p-p, so one spike does not desensitise it; the halved
    // extremes keep narrow pulses of either sign in reach.
    const std::int32_t hyst = std::max<std::int32_t>(48, static_cast<std::int32_t>(isqrt32(st.ms_q4)) * 5 / 2);
    const std::int32_t arm = std::min(hyst, (mean - st.lo * 16) / 2), fire = std::min(hyst, (st.hi * 16 - mean) / 2);
    std::uint32_t count = 0;
    std::uint16_t at = 0;
    bool armed = false;
    std::int32_t prev = s[0] * 16 - mean;
    for (std::uint32_t i = 1; i < n && count < work.size(); i++) {
        const std::int32_t d = s[i] * 16 - mean;
        if (prev < 0 && d >= 0) at = static_cast<std::uint16_t>((i - 1u) * 16u + static_cast<std::uint32_t>(-prev * 16 / (d - prev)));
        if (d <= -arm) armed = true;
        else if (armed && d >= fire && at != 0) {
            armed = false;
            work[count++] = at;
        }
        prev = d;
    }
    if (count == 0) return st;

    // The median period, by halving the range it can lie in: the quiet time between two bursts must not count as a cycle.
    std::uint32_t period = 0;
    if (count >= 2) {
        std::uint32_t lo = 1, hi = n * 16u;
        while (lo < hi) {
            const std::uint32_t mid = (lo + hi) / 2u;
            std::uint32_t le = 0;
            for (std::uint32_t i = 1; i < count; i++) le += static_cast<std::uint32_t>(work[i] - work[i - 1]) <= mid;
            if (le * 2u >= count - 1u) hi = mid;
            else lo = mid + 1u;
        }
        period = lo;
        // Its mean over the cycles within a quarter of the median; fewer than half of them there = nothing regular.
        std::uint32_t good = 0, total = 0;
        for (std::uint32_t i = 1; i < count; i++) {
            const std::uint32_t p = static_cast<std::uint32_t>(work[i] - work[i - 1]);
            if (p * 4u >= period * 3u && p * 4u <= period * 5u) { good++; total += p; }
        }
        if (good * 2u >= count - 1u) st.freq_hz = math::mul_div_u32(1'000'000'000u / period_ns * 16u, good, total);
    }

    if (trig != Trigger::Auto) return st;
    // Trigger: the first crossing the window fits around; one that ends a quiet time (a burst start) wins over it, the hold-off of
    // a scope without a knob.
    const std::uint32_t pre = st.win_q4 / 4u, last = (n - 1u) * 16u;
    for (std::uint32_t i = 0; i < count; i++) {
        const std::uint32_t p = work[i];
        if (p < pre || p - pre + st.win_q4 > last) continue;
        const std::uint32_t quiet = i ? p - work[i - 1] : p;
        const bool burst = period != 0 && quiet * 2u > period * 5u;
        if (st.trig == 0 || burst) st.start_q4 = static_cast<std::uint16_t>(p - pre);
        st.trig = burst ? 2 : 1;
        if (burst) break;
    }
    return st;
}

Scale::Scale(std::uint16_t center, std::uint16_t mv_per_div, std::uint16_t vref_raw, std::uint8_t h)
    : k_q12(math::mul_div_u32((h - 1u) / 2u * adc::kVrefMv * static_cast<std::uint32_t>(kGainNum), 4096u,
                              std::uint32_t{mv_per_div} * (kVertDivs / 2) * (vref_raw ? vref_raw : kNominalVref) *
                                  static_cast<std::uint32_t>(kGainDen))),
      center_q4(center), plot_h(h) {}

std::uint8_t Scale::row(std::uint32_t level_q4) const {
    // 65520 * k_q12 stays under 2^31 down to 5 mV/div; the shift rounds to the nearest row.
    const std::int32_t up = ((static_cast<std::int32_t>(level_q4) - center_q4) * static_cast<std::int32_t>(k_q12) + 32768) >> 16;
    return static_cast<std::uint8_t>(std::clamp<std::int32_t>((plot_h - 1) / 2 - up, 0, plot_h - 1));
}

void project(std::span<const std::uint16_t> samples, const Shot &shot, const Scale &scale, std::span<ColSpan> cols) {
    const std::uint32_t w = static_cast<std::uint32_t>(cols.size());
    if (!shot.valid) {
        const std::uint8_t mid = static_cast<std::uint8_t>((scale.plot_h - 1) / 2);
        for (ColSpan &c : cols) c = {mid, mid};
        return;
    }
    const auto s = samples.subspan(kSkipSamples);
    const std::uint32_t last = static_cast<std::uint32_t>(s.size()) - 1u;
    const auto level = [&](std::uint32_t pos_q8) -> std::uint32_t {   // the line between two samples, 1/16 counts
        const std::uint32_t i = pos_q8 >> 8;
        if (i >= last) return s[last] * 16u;
        return static_cast<std::uint32_t>(s[i] * 16 + (((s[i + 1u] - s[i]) * static_cast<std::int32_t>(pos_q8 & 255u)) >> 4));
    };
    std::uint32_t pos = shot.start_q4 * 16u, v = level(pos);
    for (std::uint32_t x = 0; x < w; x++) {
        const std::uint32_t next = shot.start_q4 * 16u + (x + 1u) * shot.win_q4 * 16u / w, v1 = level(next);
        std::uint32_t lo = std::min(v, v1), hi = std::max(v, v1);
        for (std::uint32_t i = (pos >> 8) + 1u; i * 256u < next && i <= last; i++) {
            const std::uint32_t q = s[i] * 16u;
            lo = std::min(lo, q);
            hi = std::max(hi, q);
        }
        cols[x] = {scale.row(hi), scale.row(lo)};
        pos = next;
        v = v1;
    }
}

bool widen(ColSpan &env, ColSpan c) {
    const ColSpan was = env;
    if (env.lo == kNoCol) env = c;
    else env = {std::min(env.lo, c.lo), std::max(env.hi, c.hi)};
    return !(env == was);
}

void refit(std::span<ColSpan> cols, std::uint16_t w0, std::uint16_t w1, std::uint8_t h0, std::uint8_t h1) {
    const auto row = [&](std::uint32_t y) { return static_cast<std::uint8_t>((y * (h1 - 1u) + (h0 - 1u) / 2u) / (h0 - 1u)); };
    const auto fit = [&](std::uint32_t x) {
        ColSpan c = cols[x * w0 / w1];
        if (c.lo != kNoCol) c = {row(c.lo), row(c.hi)};
        cols[x] = c;
    };
    if (w1 > w0) for (std::uint32_t x = w1; x-- > 0;) fit(x);   // reads at or left of x: from the right
    else for (std::uint32_t x = 0; x < w1; x++) fit(x);
}

void fmt_vpp(const Readout &r, StrBuf<16> &out) {
    out.clear();
    if (!r.valid) { out.put("n/a"); return; }
    if constexpr (!kCalibrated) out.put("PA1 ");
    if (r.clipped) out.put(K2_P("clipped"));
    else if (r.below_floor) out.put(K2_P("< floor"));
    else if (r.vpp_mv >= 1000) out.put_fixed(r.vpp_mv, 2).put("Vpp");
    else out.put_u32(static_cast<std::uint32_t>(r.vpp_mv)).put("mVpp");
}

void fmt_vrms(const Readout &r, StrBuf<16> &out) {
    out.clear();
    if (!r.valid || r.below_floor) { out.put("n/a"); return; }
    out.put_u32(static_cast<std::uint32_t>(r.vrms_mv)).put(K2_P("mVrms"));
}

void fmt_freq(const Readout &r, StrBuf<16> &out) {
    out.clear();
    if (r.freq_hz == 0) out.put("n/a");
    else if (r.freq_hz >= 100000u) out.put_u32((r.freq_hz + 500u) / 1000u).put("kHz");
    else if (r.freq_hz >= 1000u) out.put_fixed(static_cast<std::int32_t>(r.freq_hz), 1).put("kHz");
    else out.put_u32(r.freq_hz).put("Hz");
}

}  // namespace k2::ripple
