// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// The Ripple scope's rules: the web port of src/core/ripple.cpp (what each rule is for: include/k2/core/ripple.hpp and
// docs/research/ripple-scope.md). Pure code, no DOM. tests/fixtures/ripple_vectors.txt holds the firmware, this file and
// tools/ripple_scope.py to the same answers. Embedded into k2.html by tools/web/sync_proto.py (make web-sync); keep it free
// of a literal script-close tag. Suffixes: Q4 = 1/16 of a count or of a sample.
var K2Scope = (function () {
  var SKIP = 4, FLOOR = 10, VREF_MV = 1200, FULL = 4095, NOMINAL_VREF = 1489, GAIN_NUM = 1, GAIN_DEN = 1, CALIBRATED = false;
  var WINDOW_MS = 500, WINDOW_SHOTS = 24, SLOW_FREQ_MAX = 4200, DIVS = 4;
  var TIMEBASES = [{ us: 25, code: 0 }, { us: 50, code: 0 }, { us: 100, code: 1 }, { us: 200, code: 3 }, { us: 500, code: 6 },
                   { us: 1000, code: 7 }, { us: 2000, code: 7 }];
  var STEPS = [10, 20, 50, 100, 200, 500, 1000];
  var t = Math.trunc, clamp = function (v, lo, hi) { return Math.min(Math.max(v, lo), hi); };
  var isqrt = function (v) { return Math.floor(Math.sqrt(v)); };

  function toMv(dQ4, vref) {
    var mv = t((t(Math.abs(dQ4) * VREF_MV * 2 * GAIN_NUM / ((vref || NOMINAL_VREF) * 16 * GAIN_DEN)) + 1) / 2);
    return dQ4 < 0 ? -mv : mv;
  }
  function stepFor(peak, pct) {
    for (var i = 0; i < STEPS.length; i++) if (peak * 100 <= STEPS[i] * 2 * pct) return STEPS[i];
    return 1000;
  }
  // The smallest mV/div that holds the peak within 85 % of +-2 divisions; cur 0 = none yet, shrink = a window closed.
  function autoDiv(cur, peakMv, shrink) {
    var peak = Math.abs(peakMv), need = stepFor(peak, 85);
    if (!cur || need > cur) return need;
    return shrink ? Math.min(cur, stepFor(peak, 68)) : cur;
  }
  function autoTimebase(cur, hz) {
    var cyc = function (i) { var us = TIMEBASES[i].us * DIVS; return hz >= 100000 ? t(us * t(hz / 1000) / 100) : t(us * hz / 100000); };
    var now = cyc(cur), i = 0;
    if (cur + 1 < TIMEBASES.length && now >= 15 && now <= 80) return cur;
    while (i + 1 < TIMEBASES.length && cyc(i) < 25) i++;
    return i;
  }
  // A capture slower than code 0 folds a fast ripple down: above 4.2 kHz only the code 0 look (fast) counts.
  function trustedFreq(code, own, fast) { return code === 0 ? own : fast ? fast : own <= SLOW_FREQ_MAX ? own : 0; }

  // Extremes, mean square, frequency and trigger of one capture.
  function analyze(samples, periodNs, tb, free) {
    var st = { lo: 0, hi: 0, mean: 0, win: 0, start: 0, valid: false, trig: 0, ms: 0, freq: 0, floor: true };
    if (samples.length <= SKIP + 2 || !periodNs) return st;
    var s = samples.slice(SKIP), n = s.length, i, sum = 0;
    st.valid = true;
    st.win = clamp(t(TIMEBASES[tb].us * DIVS * 16000 / periodNs), 16, (n - 1) * 16);
    st.lo = st.hi = s[0];
    for (i = 0; i < n; i++) { st.lo = Math.min(st.lo, s[i]); st.hi = Math.max(st.hi, s[i]); sum += s[i]; }
    var mean = st.mean = t(sum * 16 / n), raw = t((mean + 8) / 16), sq = 0, e = raw * 16 - mean;
    for (i = 0; i < n; i++) sq += (s[i] - raw) * (s[i] - raw);
    st.ms = Math.max(0, t(sq / n) * 16 + t(sq % n * 16 / n) - t(e * e / 16));
    st.floor = st.hi - st.lo <= FLOOR;
    if (st.floor) return st;

    var hyst = Math.max(48, t(isqrt(st.ms) * 5 / 2)), arm = Math.min(hyst, t((mean - st.lo * 16) / 2)), fire = Math.min(hyst, t((st.hi * 16 - mean) / 2));
    var x = [], at = 0, armed = false, prev = s[0] * 16 - mean;
    for (i = 1; i < n && x.length < 256; i++) {
      var d = s[i] * 16 - mean;
      if (prev < 0 && d >= 0) at = (i - 1) * 16 + t(-prev * 16 / (d - prev));
      if (d <= -arm) armed = true;
      else if (armed && d >= fire && at) { armed = false; x.push(at); }
      prev = d;
    }
    if (!x.length) return st;
    var per = [], period = 0;
    for (i = 1; i < x.length; i++) per.push(x[i] - x[i - 1]);
    if (per.length) {
      period = per.slice().sort(function (a, b) { return a - b; })[Math.ceil(per.length / 2) - 1];
      var good = per.filter(function (p) { return p * 4 >= period * 3 && p * 4 <= period * 5; });
      var total = good.reduce(function (a, b) { return a + b; }, 0);
      if (good.length * 2 >= per.length) st.freq = t(t(1e9 / periodNs) * 16 * good.length / total);
    }
    if (free) return st;
    var pre = t(st.win / 4);
    for (i = 0; i < x.length; i++) {
      if (x[i] < pre || x[i] - pre + st.win > (n - 1) * 16) continue;
      var burst = period !== 0 && (i ? x[i] - x[i - 1] : x[i]) * 2 > period * 5;
      if (!st.trig || burst) st.start = x[i] - pre;
      st.trig = burst ? 2 : 1;
      if (burst) break;
    }
    return st;
  }

  // The captures of up to 500 ms put together; add() returns true when out, lo, hi and center are new (the first one at once).
  function meter() {
    var m = { out: { vpp: 0, vrms: 0, freq: 0, valid: false, floor: false, clipped: false }, lo: 0, hi: 0, center: 0 };
    var lo, hi, ref, shots = 0, sum, sq, freq, since;
    var settle = function (was, now, div) { return Math.abs(now - was) * div <= was ? was : now; };
    m.add = function (s, hz, vref, nowMs) {
      if (!s.valid) return false;
      if (!shots) { lo = s.lo; hi = s.hi; ref = s.mean; sum = sq = freq = 0; since = nowMs; }
      lo = Math.min(lo, s.lo); hi = Math.max(hi, s.hi);
      var q2 = t((s.mean - ref) / 4);
      sum += q2; sq += s.ms + q2 * q2;
      if (hz) freq = hz;
      shots++;
      if (m.out.valid && nowMs - since < WINDOW_MS && shots < WINDOW_SHOTS) return false;
      var mq2 = t(sum / shots), center = ref + mq2 * 4, pp = (hi - lo) * 16, o = m.out;
      if (!o.valid || Math.abs(center - m.center) * 64 > pp) m.center = center;
      m.lo = lo; m.hi = hi;
      o.floor = hi - lo <= FLOOR; o.clipped = lo === 0 || hi >= FULL;
      o.vpp = settle(o.vpp, toMv(pp, vref), 32);
      o.vrms = settle(o.vrms, toMv(isqrt(Math.max(0, t(sq / shots) - mq2 * mq2)) * 4, vref), 32);
      o.freq = o.floor ? 0 : settle(o.freq, freq, 64);
      o.valid = true; shots = 0;
      return true;
    };
    return m;
  }

  // Plot row of a level: 0 = top; center lies on the middle row, +-2 divisions fill the plot.
  function scale(center, mvPerDiv, vref, h) {
    var k = t(t((h - 1) / 2) * VREF_MV * GAIN_NUM * 4096 / (mvPerDiv * (DIVS / 2) * (vref || NOMINAL_VREF) * GAIN_DEN));
    return { h: h, row: function (q4) { return clamp(t((h - 1) / 2) - Math.floor(((q4 - center) * k + 32768) / 65536), 0, h - 1); } };
  }
  // The shown window as one vertical span [top, bottom] per column: the straight line through the samples, drawn exactly, so
  // neighbours always touch and no sample is dropped.
  function project(samples, st, sc, w) {
    var cols = [], x, i, mid = t((sc.h - 1) / 2);
    if (!st.valid) { for (x = 0; x < w; x++) cols.push([mid, mid]); return cols; }
    var s = samples.slice(SKIP), last = s.length - 1;
    var level = function (q8) { i = q8 >> 8; return i >= last ? s[last] * 16 : s[i] * 16 + ((s[i + 1] - s[i]) * (q8 & 255) >> 4); };
    var pos = st.start * 16, v = level(pos);
    for (x = 0; x < w; x++) {
      var next = st.start * 16 + t((x + 1) * st.win * 16 / w), v1 = level(next), lo = Math.min(v, v1), hi = Math.max(v, v1);
      for (i = (pos >> 8) + 1; i * 256 < next && i <= last; i++) { lo = Math.min(lo, s[i] * 16); hi = Math.max(hi, s[i] * 16); }
      cols.push([sc.row(hi), sc.row(lo)]);
      pos = next; v = v1;
    }
    return cols;
  }

  var fixed = function (v, n) { var p = Math.pow(10, 3 - n), r = t((v + p / 2) / p), q = Math.pow(10, n); return t(r / q) + "." + String(r % q).padStart(n, "0"); };
  function fmtVpp(o) {
    if (!o.valid) return "n/a";
    return (CALIBRATED ? "" : "PA1 ") + (o.clipped ? "clipped" : o.floor ? "< floor" : o.vpp >= 1000 ? fixed(o.vpp, 2) + "Vpp" : o.vpp + "mVpp");
  }
  function fmtVrms(o) { return !o.valid || o.floor ? "n/a" : o.vrms + "mVrms"; }
  function fmtFreq(o) { var f = o.freq; return !f ? "n/a" : f >= 100000 ? t((f + 500) / 1000) + "kHz" : f >= 1000 ? fixed(f, 1) + "kHz" : f + "Hz"; }

  return { TIMEBASES: TIMEBASES, STEPS: STEPS, DIVS: DIVS, CALIBRATED: CALIBRATED, WINDOW_MS: WINDOW_MS, toMv: toMv, autoDiv: autoDiv, autoTimebase: autoTimebase,
           trustedFreq: trustedFreq, analyze: analyze, meter: meter, scale: scale, project: project, fmtVpp: fmtVpp, fmtVrms: fmtVrms, fmtFreq: fmtFreq };
})();
if (typeof module !== "undefined" && module.exports) module.exports = K2Scope;
