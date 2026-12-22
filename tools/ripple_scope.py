# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The Ripple scope's rules for the host tools, and the PA1 to VBUS calibration.

The first half ports src/core/ripple.cpp (what each rule is for: include/k2/core/ripple.hpp and docs/research/ripple-scope.md);
tests/fixtures/ripple_vectors.txt holds the firmware, tools/web/k2scope.js and this file to the same answers. Suffix _q4 = 1/16
of a count or of a sample. The second half, calibrate(), is what "k2_remote.py ripple-cal" computes.
"""
from fractions import Fraction
from math import isqrt, sqrt
from statistics import median, stdev

SKIP, FLOOR, VREF_MV, FULL, NOMINAL_VREF = 4, 10, 1200, 4095, 1489
GAIN_NUM, GAIN_DEN, CALIBRATED = 1, 1, False
DIVS = 4
TIMEBASES = [(25, 0), (50, 0), (100, 1), (200, 3), (500, 6), (1000, 7), (2000, 7)]   # us per division, ADC sample-time code
STEPS = [10, 20, 50, 100, 200, 500, 1000]


def _tdiv(a, b):
    return a // b if a >= 0 else -(-a // b)


def to_mv(d_q4, vref=0):
    mv = (abs(d_q4) * VREF_MV * 2 * GAIN_NUM // ((vref or NOMINAL_VREF) * 16 * GAIN_DEN) + 1) // 2
    return -mv if d_q4 < 0 else mv


def auto_div(peak_mv):
    """The smallest mV/div that holds the peak within 85 % of +-2 divisions."""
    return next((s for s in STEPS if abs(peak_mv) * 100 <= s * 170), 1000)


def auto_timebase(cur, hz):
    def cyc(i):
        us = TIMEBASES[i][0] * DIVS
        return us * (hz // 1000) // 100 if hz >= 100000 else us * hz // 100000
    if cur + 1 < len(TIMEBASES) and 15 <= cyc(cur) <= 80:
        return cur
    return next((i for i in range(len(TIMEBASES)) if cyc(i) >= 25), len(TIMEBASES) - 1)


def analyze(samples, period_ns, tb):
    """Extremes, mean square, frequency and trigger of one capture."""
    st = {"lo": 0, "hi": 0, "mean": 0, "win": 0, "start": 0, "valid": False, "trig": 0, "ms": 0, "freq": 0, "floor": True}
    s = samples[SKIP:]
    n = len(s)
    if n <= 2 or not period_ns:
        return st
    lo, hi, mean = min(s), max(s), sum(s) * 16 // n
    win = min(max(TIMEBASES[tb][0] * DIVS * 16000 // period_ns, 16), (n - 1) * 16)
    raw = (mean + 8) // 16
    sq, e = sum((v - raw) ** 2 for v in s), raw * 16 - mean
    ms = max(0, sq // n * 16 + sq % n * 16 // n - e * e // 16)
    st.update(valid=True, lo=lo, hi=hi, mean=mean, win=win, ms=ms, floor=hi - lo <= FLOOR)
    if st["floor"]:
        return st
    hyst = max(48, isqrt(ms) * 5 // 2)
    arm, fire = min(hyst, (mean - lo * 16) // 2), min(hyst, (hi * 16 - mean) // 2)
    x, at, armed, prev = [], 0, False, s[0] * 16 - mean
    for i in range(1, n):
        d = s[i] * 16 - mean
        if prev < 0 <= d:
            at = (i - 1) * 16 + -prev * 16 // (d - prev)
        if d <= -arm:
            armed = True
        elif armed and d >= fire and at:
            armed = False
            x.append(at)
        prev = d
        if len(x) == 256:
            break
    per, period = [b - a for a, b in zip(x, x[1:])], 0
    if per:
        period = sorted(per)[(len(per) + 1) // 2 - 1]
        good = [p for p in per if period * 3 <= p * 4 <= period * 5]
        if len(good) * 2 >= len(per):
            st["freq"] = 10 ** 9 // period_ns * 16 * len(good) // sum(good)
    pre = win // 4
    for i, p in enumerate(x):
        if p < pre or p - pre + win > (n - 1) * 16:
            continue
        burst = period != 0 and (p - x[i - 1] if i else p) * 2 > period * 5
        if not st["trig"] or burst:
            st["start"] = p - pre
        st["trig"] = 2 if burst else 1
        if burst:
            break
    return st


def readout(st, vref=0):
    """What the page would print for this capture alone."""
    return {"valid": st["valid"], "floor": st["floor"], "clipped": st["valid"] and (st["lo"] == 0 or st["hi"] >= FULL),
            "vpp": to_mv((st["hi"] - st["lo"]) * 16, vref), "vrms": to_mv(isqrt(st["ms"]) * 4, vref), "freq": st["freq"]}


def make_row(center_q4, mv_per_div, vref, h):
    k = (h - 1) // 2 * VREF_MV * GAIN_NUM * 4096 // (mv_per_div * (DIVS // 2) * (vref or NOMINAL_VREF) * GAIN_DEN)
    return lambda q4: min(max((h - 1) // 2 - ((q4 - center_q4) * k + 32768 >> 16), 0), h - 1)


def project(samples, st, row, w):
    """The shown window as one vertical span (top, bottom) per column: the straight line through the samples, drawn exactly."""
    s = samples[SKIP:]
    last = len(s) - 1

    def level(q8):
        i = q8 >> 8
        return s[last] * 16 if i >= last else s[i] * 16 + ((s[i + 1] - s[i]) * (q8 & 255) >> 4)
    cols, pos = [], st["start"] * 16
    v = level(pos)
    for x in range(w):
        nxt = st["start"] * 16 + (x + 1) * st["win"] * 16 // w
        v1 = level(nxt)
        inside = [q * 16 for q in s[(pos >> 8) + 1:min(-(-nxt // 256), last + 1)]]
        cols.append((row(max(v, v1, *inside)), row(min(v, v1, *inside))))
        pos, v = nxt, v1
    return cols


def _fixed(v, n):
    p, q = 10 ** (3 - n), 10 ** n
    r = (v + p // 2) // p
    return f"{r // q}.{r % q:0{n}d}"


def fmt(o):
    """(p-p, RMS, frequency) as the page prints them."""
    if not o["valid"]:
        return "n/a", "n/a", "n/a"
    f = o["freq"]
    vpp = "clipped" if o["clipped"] else "< floor" if o["floor"] else f"{_fixed(o['vpp'], 2)}Vpp" if o["vpp"] >= 1000 else f"{o['vpp']}mVpp"
    return (("" if CALIBRATED else "PA1 ") + vpp, "n/a" if o["floor"] else f"{o['vrms']}mVrms",
            "n/a" if not f else f"{(f + 500) // 1000}kHz" if f >= 100000 else f"{_fixed(f, 1)}kHz" if f >= 1000 else f"{f}Hz")


# ---- PA1 to VBUS calibration ----------------------------------------------------------------------------------------------
# PA1 sees VBUS through a coupling capacitor and an unknown divider; the INA sees VBUS itself, but only as averages over a few
# milliseconds. So both are brought to the same averages and their swings compared. The two reads cannot be taken at the same
# instant over USB, so the comparison is of the spread (standard deviation) over a stretch of the run, not sample by sample.
SEGMENTS = 6                 # stretches of the run, each gives its own ratio
MIN_SWING_MV = 200           # INA swing (5 to 95 %) below which nothing is computed: its steps, noise and drift are too near
MIN_PA1_COUNTS = 10          # the same swing of the PA1 averages, in counts
MIN_PER_SEGMENT = 25
MAX_SPREAD = 0.10            # standard deviation of the segments' ratios / their median; chance alone gives about 0.05 in a minute


def _swing(v):
    v = sorted(v)
    return v[int(len(v) * 0.95)] - v[int(len(v) * 0.05)]


def _sigma(points):
    """Standard deviation of (t, v) around its straight line: a slow drift passes the INA but not the coupling capacitor."""
    n = len(points)
    mt, mv = sum(t for t, _ in points) / n, sum(v for _, v in points) / n
    stt = sum((t - mt) ** 2 for t, _ in points)
    slope = sum((t - mt) * (v - mv) for t, v in points) / stt if stt else 0
    return sqrt(sum((v - mv - slope * (t - mt)) ** 2 for t, v in points) / n)


def block_means(samples, period_ns, block_us):
    """Means of as many whole INA averaging times as one capture holds, spread over it."""
    s = samples[SKIP:]
    size = min(max(1, round(block_us * 1000 / period_ns)), len(s))
    n = len(s) // size
    gap = (len(s) - n * size) // max(1, n - 1) if n > 1 else 0
    return [sum(s[i * (size + gap):][:size]) / size for i in range(n)]


def calibrate(pa1, ina, vref, clipped=False):
    """pa1: (t_s, counts) block means, ina: (t_s, mV). Returns the measured factor, or "refused" with every reason why not."""
    out = {"calibrated": False, "refused": [], "pa1_points": len(pa1), "ina_points": len(ina)}
    no = out["refused"].append
    if clipped:
        no("PA1 reached the end of its range: use a smaller ripple")
    if len(pa1) < SEGMENTS * MIN_PER_SEGMENT or len(ina) < SEGMENTS * MIN_PER_SEGMENT:
        no(f"too few readings (PA1 {len(pa1)}, INA {len(ina)}, need {SEGMENTS * MIN_PER_SEGMENT} of each): run longer")
        return out
    out["ina_swing_mv"], out["pa1_swing_counts"] = round(_swing([v for _, v in ina])), round(_swing([v for _, v in pa1]), 1)
    if out["ina_swing_mv"] < MIN_SWING_MV:
        no(f"VBUS moved only {out['ina_swing_mv']} mV at the INA, need {MIN_SWING_MV} mV")
    if out["pa1_swing_counts"] < MIN_PA1_COUNTS:
        no(f"PA1 moved only {out['pa1_swing_counts']} counts, need {MIN_PA1_COUNTS}")
    t0, t1 = max(pa1[0][0], ina[0][0]), min(pa1[-1][0], ina[-1][0])
    ratios = []
    for i in range(SEGMENTS):
        a, b = t0 + (t1 - t0) * i / SEGMENTS, t0 + (t1 - t0) * (i + 1) / SEGMENTS
        p, q = [x for x in pa1 if a <= x[0] <= b], [x for x in ina if a <= x[0] <= b]
        if len(p) < MIN_PER_SEGMENT // 2 or len(q) < MIN_PER_SEGMENT // 2:
            continue
        sq = _sigma(q)
        if sq > 0:
            ratios.append(_sigma(p) / sq * 1000)
    if len(ratios) < SEGMENTS:
        no("the readings have gaps: some stretches of the run hold too few")
        return out
    mid = median(ratios)
    out["counts_per_volt"], out["segments"] = round(mid, 1), [round(r, 1) for r in ratios]
    out["spread_pct"] = round(stdev(ratios) / mid * 100, 1) if mid else None
    if not mid or out["spread_pct"] > MAX_SPREAD * 100:
        no(f"the stretches disagree by {out['spread_pct']} %, at most {MAX_SPREAD * 100:.0f} % is accepted")
    if out["refused"]:
        return out
    pin_mv_per_v = mid * VREF_MV / vref
    gain = Fraction(1000 / pin_mv_per_v).limit_denominator(64)
    out["error_pct"] = round(2 * out["spread_pct"] / sqrt(SEGMENTS), 1)   # two standard errors
    out.update(calibrated=True, pin_mv_per_volt=round(pin_mv_per_v, 1), gain_num=gain.numerator, gain_den=gain.denominator)
    return out
