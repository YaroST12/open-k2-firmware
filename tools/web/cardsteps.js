// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// The web's reader of a card's per-step block: K2CardSteps.decodeSteps(blob) takes a u16 LE bit count and an LSB-first bit stream
// (src/chargertest/report_card_steps.cpp) and returns the step list, or null for a bad blob. It twins decode_steps() in
// tools/report_card.py: the same bit reads, the same key reuse, the same fallbacks and the same snake_case keys.
// The golden cases come from the C++ encoder and tests/fixtures/card_steps_golden.json (tests/test_cardsteps.mjs).
var K2CardSteps = (function () {

  function copyStep(s) {
    var c = {};
    for (var k in s) {
      if (Object.prototype.hasOwnProperty.call(s, k)) c[k] = s[k];
    }
    return c;
  }

  function groupOf(a) {
    if (a === 5 || a === 20) return 1;   // Qc2, Qc2ClassB -> Qc2
    if (a === 6 || a === 21) return 2;   // Qc3, Qc3ClassB -> Qc3
    if (a === 7) return 3;               // Qc3Plus
    if (a === 8) return 4;               // Afc
    if (a === 9) return 5;               // Fcp
    if (a === 10) return 6;              // Scp
    if (a === 11) return 7;              // Vooc
    if (a === 12) return 8;              // SuperVooc
    if (a === 13) return 9;              // SuperVooc65
    if (a === 14) return 10;             // Ufcs
    if (a === 15) return 11;             // Vivo
    return 0;                            // Pd
  }

  function decodeSteps(blob) {
    if (!blob || blob.length < 2) return null;
    var nbits = blob[0] | (blob[1] << 8);
    if (nbits === 0 || blob.length !== 2 + ((nbits + 7) >> 3)) return null;
    var pos = 0;
    var bad = false;

    function get(n) {
      if (pos + n > nbits) {
        bad = true;
        pos = nbits;
        return 0;
      }
      var v = 0;
      for (var i = 0; i < n; i++) {
        v |= ((blob[2 + (pos >> 3)] >> (pos & 7)) & 1) << i;
        pos++;
      }
      return v;
    }

    function getSigned(n) {
      var v = get(n);
      return (v & (1 << (n - 1))) ? v - (1 << n) : v;
    }

    var ver = get(3);
    if (ver < 1 || ver > 5) return null;   // 2: the SCP group carries a word (the SCP sweep's range, hi << 16 | lo mV); 3: the QC3 group too
    var n = get(7);
    var nw = get(4);
    var dropped = ver >= 4 ? get(7) : 0;   // 4: rows the plan wanted past kMaxSteps (the array's .dropped)
    var deep = null;                       // 5: the Deep-only checks (the array's .deep): divider, switching, its legacy unit, 3 cable reads
    if (ver >= 5) {
      deep = { divider: get(3), switching: get(4), sw_unit: get(4), cable: [] };
      for (var ci = 0; ci < 3; ci++) {
        var cst = get(4), cepr = get(1), ctop = get(8);
        deep.cable.push({ st: cst, epr: !!cepr, top_ma: ctop * 50, fp: get(16) });
      }
    }
    if (nw > 15) return null;
    var words = [];
    for (var w = 0; w < nw; w++) {
      var lo = get(16);
      var hi = get(16);
      words.push((lo | (hi << 16)) >>> 0);
    }
    var wb = nw === 0 ? 0 : nw === 1 ? 1 : nw <= 3 ? 2 : nw <= 7 ? 3 : 4;
    var out = [];
    var key = null;
    for (var i = 0; i < n; i++) {
      var s;
      if (get(1) && i && key !== null) {
        s = copyStep(key);
      } else {
        var alg = get(5);
        var grp = get(1) ? get(4) : groupOf(alg);
        var posV = 0;
        var pdo = 0;
        if (grp === 0) posV = get(4);
        var cont = get(1);
        var avs = get(1);
        var hunt = get(1);
        if ((grp === 0 || grp === 10 || (ver >= 2 && grp === 6) || (ver >= 3 && grp === 2)) && wb) {
          var wi = get(wb);
          pdo = (wi > 0 && wi <= nw) ? words[wi - 1] : 0;
        }
        s = {alg: alg, group: grp, pos: posV, flags: cont | (avs << 1) | (hunt << 2), pdo: pdo};
        key = copyStep(s);
      }
      var vc = get(2);
      s.verdict = vc <= 2 ? vc + 2 : get(3);
      var wmv = (s.pdo >>> 30) === 0 ? ((s.pdo >>> 10) & 0x3FF) * 50 : 0;
      var prevMv = i ? out[out.length - 1].mv : 5000;
      var mc = get(2);
      if (mc === 0) s.mv = wmv ? wmv : prevMv;
      else if (mc === 1) s.mv = prevMv + getSigned(6) * 20;
      else if (mc === 2) s.mv = get(9) * 100;
      else s.mv = get(16);
      var qc = get(2);
      if (qc === 0) s.measured_mv = 0;
      else if (qc === 1) s.measured_mv = s.mv + getSigned(7);
      else if (qc === 2) s.measured_mv = s.mv + getSigned(11);
      else s.measured_mv = get(16);
      var ac = get(2);
      if (ac === 0) s.ma = 0;
      else if (ac === 1) {
        var p = s.pdo;
        s.ma = (p >>> 30) === 0 ? (p & 0x3FF) * 10 : (p >>> 30) === 3 ? (p & 0x7F) * 50 : 0;
      }
      else if (ac === 2) s.ma = i ? out[out.length - 1].ma : 0;
      else s.ma = get(10) * 10;
      if (get(1)) {
        s.reason = get(6);
        s.detail = get(8);
        s.tries = get(3);
      } else {
        s.reason = 0;
        s.detail = 0;
        s.tries = 0;
      }
      out.push(s);
    }
    if (!bad && dropped) out.dropped = dropped;
    if (!bad && deep) out.deep = deep;
    return bad ? null : out;
  }

  return { decodeSteps: decodeSteps };
})();

if (typeof module !== "undefined" && module.exports) module.exports = K2CardSteps;
