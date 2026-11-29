// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// JavaScript twin of tools/transcap.py decode_stream (the K2TD transition-capture delta stream of
// include/k2/pd/transcap_calc.hpp) and of tools/k2_remote.py transcap_status (the TRANS_CAP op 0 payload).
// Seams: K2Transcap.decode(bytes), K2Transcap.decodeStatus(payload), K2Transcap.markName(code).
// The golden streams come from tests/fixtures/transcap_golden.json (tests/test_transcap_js.mjs).
"use strict";
var K2Transcap = (function () {
  var MAGIC = [0x4B, 0x32, 0x54, 0x44];
  var HEADER_BYTES = 12;
  var TWO32 = 4294967296;
  var MARKS = { 0: "none", 1: "arm", 2: "request", 3: "accept", 4: "ps_rdy", 5: "reject", 6: "wait", 7: "soft_reset",
    8: "hard_reset", 9: "attach", 10: "detach", 11: "trigger", 12: "rx", 13: "tx", 14: "cc" };
  var REASONS = { 0: "none", 1: "manual", 2: "shutoff", 3: "no-psrdy", 4: "hardreset", 5: "detach", 6: "timeout",
    7: "voltage", 8: "other" };
  var TC_STATES = ["off", "armed", "post", "frozen"];
  var TC_REASONS = ["none", "manual", "shutoff", "no-psrdy", "hardreset", "detach", "timeout", "voltage", "other"];

  function streamError(msg) {
    var e = new Error(msg);
    e.name = "StreamError";
    return e;
  }

  function nameOf(table, i) {
    return Object.prototype.hasOwnProperty.call(table, i) ? table[i] : String(i);
  }

  function u32(d, o) {
    return (d[o] | (d[o + 1] << 8) | (d[o + 2] << 16) | (d[o + 3] << 24)) >>> 0;
  }

  function u16(d, o) {
    return d[o] | (d[o + 1] << 8);
  }

  function wrap32(v) {
    return ((v % TWO32) + TWO32) % TWO32;
  }

  function unzz(v) {
    return v % 2 === 0 ? v / 2 : -(v + 1) / 2;
  }

  function decode(bytes) {
    var data = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    var i, o, b, sh, mul, v;
    if (data.length < HEADER_BYTES || data[0] !== MAGIC[0] || data[1] !== MAGIC[1] ||
        data[2] !== MAGIC[2] || data[3] !== MAGIC[3]) {
      throw streamError("not a transition capture stream (bad magic)");
    }
    var nSamples = u16(data, 4);
    var nMarkers = data[6];
    var reason = data[7];
    var triggerUs = u32(data, 8);
    o = HEADER_BYTES;
    if (data.length < o + 8 * nMarkers) {
      throw streamError("truncated marker table");
    }
    var markers = [];
    for (i = 0; i < nMarkers; i++) {
      markers.push([u32(data, o), data[o + 4], data[o + 5], u16(data, o + 6)]);
      o += 8;
    }
    var samples = [];
    if (nSamples) {
      if (data.length < o + 8) {
        throw streamError("truncated first sample");
      }
      samples.push([u32(data, o), u16(data, o + 4), data[o + 6], data[o + 7]]);
      o += 8;

      var readVar = function () {
        var acc = 0;
        var m = 1;
        for (sh = 0; sh < 5; sh++) {
          if (o >= data.length) {
            throw streamError("truncated varint");
          }
          b = data[o];
          o += 1;
          acc += (b & 0x7F) * m;
          m *= 128;
          if (!(b & 0x80)) {
            return acc;
          }
        }
        throw streamError("varint too long");
      };

      var pdt = 0;
      var ddt, dv, d1, d2, cnt, dt, flags, last, k, t, nv, c1, c2;
      while (samples.length < nSamples) {
        if (o >= data.length) {
          throw streamError("truncated sample stream");
        }
        flags = data[o];
        o += 1;
        cnt = 1;
        ddt = 0;
        dv = 0;
        d1 = 0;
        d2 = 0;
        if (flags === 0) {
          cnt = readVar() + 1;
        } else {
          if (flags & 1) { ddt = unzz(readVar()); }
          if (flags & 2) { dv = unzz(readVar()); }
          if (flags & 4) { d1 = unzz(readVar()); }
          if (flags & 8) { d2 = unzz(readVar()); }
        }
        for (k = 0; k < cnt; k++) {
          if (samples.length >= nSamples) {
            throw streamError("run past the sample count");
          }
          dt = pdt + ddt;
          last = samples[samples.length - 1];
          t = wrap32(last[0] + dt);
          nv = (((last[1] + dv) % 65536) + 65536) % 65536;
          c1 = (((last[2] + d1) % 256) + 256) % 256;
          c2 = (((last[3] + d2) % 256) + 256) % 256;
          samples.push([t, nv, c1, c2]);
          pdt = dt;
          ddt = 0;
          dv = 0;
          d1 = 0;
          d2 = 0;
        }
      }
    }
    return {
      samples: samples,
      markers: markers,
      reason: reason,
      reasonName: nameOf(REASONS, reason),
      trigger_us: triggerUs
    };
  }

  function decodeStatus(payload) {
    var p = bytes_(payload);
    if (p.length < 26) {
      throw streamError("truncated transcap status");
    }
    var flags = p[2];
    return {
      state: nameOf(TC_STATES, p[0]),
      reason: nameOf(TC_REASONS, p[1]),
      fast: !!(flags & 1),
      keep: !!(flags & 2),
      samples: u16(p, 3),
      markers: p[5],
      lost: u32(p, 6),
      span_us: u32(p, 10),
      max_gap_us: u32(p, 14),
      trigger_age_ms: u32(p, 18),
      saved_seq: u32(p, 22)
    };
  }

  function bytes_(x) {
    return x instanceof Uint8Array ? x : new Uint8Array(x);
  }

  function markName(code) {
    return nameOf(MARKS, code);
  }

  return {
    decode: decode,
    decodeStatus: decodeStatus,
    markName: markName,
    MARKS: MARKS,
    REASONS: REASONS,
    TC_STATES: TC_STATES,
    TC_REASONS: TC_REASONS
  };
})();

if (typeof module !== "undefined" && module.exports) module.exports = K2Transcap;
