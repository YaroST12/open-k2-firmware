// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// The charger-test grid as data: the web port of the device's Results grid (src/chargertest/result_layout.cpp: which
// rows, which cells, which verdicts; include/k2/chargertest/step_label.hpp and tools/step_label.py: the words of a
// cell), over the rows the remote returns (k2proto decodeChargerTest). Pure code, no DOM: layout() returns the rows the
// K2Kit renderer draws. The golden vectors in tests/fixtures/step_labels.txt are shared with the firmware and the
// Python tool, so the device, the host tools and this page word a step the same. Embedded into k2.html by
// tools/web/sync_proto.py; keep it free of a literal script-close tag.
var CtGrid = (function () {
  var FALLBACK_MA = 1000;     // a row whose maximum was refused is asked once more at this (kFallbackRowMa)
  var HUNT_MA = 5000;         // above it a PD-family row is the OEM 6 A probe ("Mi")
  var SWEEP_DETAIL = 161;     // an older firmware's deep-sweep marker (newer: the row's sweep flag)
  var PD_FAMILY = ["pd2-fixed", "pd3x-fixed", "pps"];
  var PROGRAMMABLE = ["pps", "spr-avs", "epr-avs"];
  var REVISIONS = { "pd3.0-revision": "PD3.0 rev", "pd3.1-revision": "PD3.1 rev", "pd3.2-revision": "PD3.2 rev" };
  var LEGACY = { qc2: "QC2", qc3: "QC3", "qc3+": "QC3+", afc: "AFC", fcp: "FCP", scp: "SCP", vooc: "VOOC", svooc: "SVOOC",
                 svooc65: "SVOOC65", ufcs: "UFCS", vivo: "VIVO", qc2b: "QC2B", qc3b: "QC3B" };
  // The device's display_name per algorithm (the row label).
  var NAMES = { "pd2-fixed": "PD2.0", "pd3x-fixed": "PD3.x", epr: "EPR", "spr-avs": "SPR AVS", pps: "PPS", "epr-avs": "EPR AVS",
                qc2: "QC2", qc3: "QC3", "qc3+": "QC3+", qc2b: "QC2B", qc3b: "QC3B", afc: "AFC", fcp: "FCP", scp: "SCP",
                vooc: "VOOC", svooc: "SVOOC", svooc65: "SVOOC65", ufcs: "UFCS", vivo: "VIVO" };
  var PD_GROUP = ["pd2-fixed", "pd3x-fixed", "epr", "spr-avs", "pps", "epr-avs"];
  var RANGE_ALGS = ["pps", "spr-avs", "epr-avs"];
  var PD_FIXED = ["pd2-fixed", "pd3x-fixed", "epr"];                   // the fixed levels that share the PD block's first run
  var KIND_WORD = { pps: "PPS", "spr-avs": "AVS", "epr-avs": "AVS" };   // a range chip's word (result_layout kind_word), drawn before its volts
  // The offer-kind badge (K2Kit.kindBadgeHtml) of a row label or a chip's kind word; versions (PD3.x) and FC protocols stay text,
  // except the Xiaomi vendor row's label: the blue FC badge MI (line.fc; user 2026-12-04).
  var BADGE = { PD: "pd", EPR: "epr", PPS: "pps", AVS: "avs", "SPR AVS": "avs", "EPR AVS": "avs" };
  var RANGE_VERDICT = { pass: "pass", caution: "partial", fail: "fail" };   // specsec::RangeTone as a cell verdict (none: no fill)
  // specsec::kOrder: the merged spec cells in grid order (k2proto CT_SPEC_ORDER).
  var SPEC_KEYS = ["accept_time", "ps_rdy_time", "src_start", "ps_rdy_early", "ps_rdy_low", "rise_time", "fall_time", "overshoot", "accuracy",
                   "pps_monotonic", "pps_accuracy", "pps_settle", "pps_band", "pps_ps_rdy", "pps_overshoot", "pps_transient", "pps_status",
                   "pps_status_time", "pps_track", "avs_monotonic", "avs_accuracy", "avs_band", "avs_ps_rdy", "avs_overshoot", "avs_transient",
                   "avs_track", "source_reset", "pdo_order", "pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr"];
  // The checks that read in words, a finding judged once (the PDO order, the caps power rules): no fail count, a note below PD R3.2.
  var WORD_KEYS = /^(pdo_order|pdp_(fixed|avs|pps|epr))$/;
  // Sections (the device's order of families); a rule separates two runs of different sections.
  var SEC_HUAWEI = 0, SEC_SAMSUNG = 1, SEC_OPPO = 2, SEC_XIAOMI = 3, SEC_PD = 5, SEC_QC = 6;
  // The grid's metrics, from the device's Results grid (result_layout kGridMetrics): 8 px glyphs, 2 px padding, 1 px gap, 153 px of
  // cells, 5 cells at most.
  var ADV = 8, PAD = 2, GAP = 1, AVAIL = 153, MAX_CELLS = 5;

  // ---- the words of a step (tools/step_label.py) -----------------------------------------------------------------
  function milli(v) {
    var frac = Math.floor((v % 1000) / 10), s = String(Math.floor(v / 1000));
    if (!frac) return s;
    return s + "." + (frac < 10 ? "0" + frac : String(frac)).replace(/0+$/, "");
  }
  function has(list, x) { return list.indexOf(x) >= 0; }
  // The wire's Xiaomi flag ("mi": the chain row and the modes it unlocked) decides; an older firmware's row (no key) that asks more
  // than the cable ceiling was its 6 A probe.
  function isHunt(s) { return s.mi !== undefined ? !!s.mi : has(PD_FAMILY, s.protocol) && (s.request_ma || 0) > HUNT_MA; }
  // A Xiaomi mode is named by its power level: volts asked times current asked, whole watts ("Mi 55W"; step_label.hpp mi_watts).
  function miWatts(s) { return isHunt(s) ? Math.floor(((s.target_mv || 0) * (s.request_ma || 0) + 500000) / 1000000) : 0; }
  function isSweep(s) { return has(PROGRAMMABLE, s.protocol) && (s.detail === SWEEP_DETAIL || s.sweep === true); }
  // A PPS row whose request the offer does not say (the cable clamped it below the advertised current).
  function isFullCurrent(s) { return s.protocol === "pps" && (s.request_ma || 0) > FALLBACK_MA && s.request_ma <= HUNT_MA && s.request_ma !== pdoMa(s.raw_pdo || 0) && !isHunt(s); }
  function isAvs(s) { return s.protocol === "spr-avs" || s.protocol === "epr-avs" || (s.protocol === "epr-fixed" && !!s.avs); }

  function protocolWord(s) {
    var p = s.protocol, hasV = !!s.target_mv;
    if (isHunt(s)) return hasV ? "Mi" : "Xiaomi";
    if (p === "pd2-fixed") return hasV ? "PD" : "PD2.0";
    if (p === "pd3x-fixed") return hasV ? "PD" : "PD3.x";
    if (p === "epr-avs" || (p === "epr-fixed" && s.avs)) return s.result === "skip" ? "EPR AVS" : "AVS";   // the SPR AVS beside it may have passed
    if (p === "epr-fixed") return "EPR";
    if (p === "spr-avs") return "AVS";
    if (p === "pps") return "PPS";
    if (REVISIONS[p]) return REVISIONS[p];
    var base = p.split("-5v-handshake")[0];
    return LEGACY[base] || p;
  }
  // The advertised current of a fixed or PPS PDO in mA (0 for anything else). The kind bits are the top two: unsigned shifts.
  function pdoMa(raw) {
    raw = raw >>> 0;
    if (!raw) return 0;
    var kind = raw >>> 30;
    if (kind === 0) return (raw & 0x3FF) * 10;
    if (kind === 3 && ((raw >>> 28) & 3) === 0) return (raw & 0x7F) * 50;
    return 0;
  }
  function ampsMa(s) {
    if (isHunt(s)) return 0;   // a Xiaomi mode: its watts (miWatts)
    if (isFullCurrent(s)) return s.request_ma || 0;
    if (s.protocol === "pd2-fixed" || s.protocol === "pd3x-fixed" || s.protocol === "pps" || s.protocol === "epr-fixed")
      return isAvs(s) ? 0 : pdoMa(s.raw_pdo || 0);
    return s.protocol === "scp" ? (s.request_ma || 0) : 0;
  }
  // ---- OEM levels by their watts (include/k2/chargertest/oem_watts.hpp, tools/oem_watts.py; golden: tests/fixtures/oem_watts.txt) ----
  // The K2 draws no current in a charger test: a level's watts are its volts x the current the protocol names (the SCP limit the K2
  // writes, the UFCS mode's advertised current, the SuperVOOC ask the adapter went on under), so they are only ever claimed.
  var OEM_LEVELS = [
    { word: "VOOC", mv: 5000, ma: 4000, w: 20, ceiling: false },
    { word: "SVOOC", mv: 10000, ma: 5000, w: 50, ceiling: true },
    { word: "SVOOC", mv: 10000, ma: 6500, w: 65, ceiling: true },
    { word: "SVOOC", mv: 10000, ma: 10000, w: 100, ceiling: true },
    { word: "SVOOC", mv: 11000, ma: 11000, w: 120, ceiling: true }
  ];
  var SILENT_SKIP = { vivo: ["no response"], ufcs: ["no response", "no handshake"], afc: ["unsupported"], fcp: ["unsupported"], scp: ["unsupported"],
                      qc2: ["no handshake"], qc3: ["no handshake"], "qc3+": ["no handshake"], qc2b: ["no handshake"], qc3b: ["no handshake"] };   // charger_test.hpp never_answered
  var LINES_OPEN = "D+/D- open: flip or data cable";   // the runner's one reason for every unit it skipped on open D+/D- (charger_test.hpp Reason::LinesOpen)
  var VOOC_ALGS = ["vooc", "svooc", "svooc65"];   // one shared detection: the finished grid reads them as the levels above
  var RAN_ITS_COURSE = { judged: 1, stopped: 1, cap: 1, "time cap": 1 };   // svooc_ceiling::End names (readout, card)
  // "120W", "22.5W" (0.1 W, the tenth only when not 0; whole watts from 100 W, so at most 5 characters); "" for 0 mW.
  function oemWatts(mw) {
    if (!mw) return "";
    var dw = Math.floor((mw + 50) / 100);
    if (dw >= 1000) return Math.floor((mw + 500) / 1000) + "W";
    return Math.floor(dw / 10) + (dw % 10 ? "." + (dw % 10) : "") + "W";
  }
  function oemLabel(word, mw) { var w = oemWatts(mw); return w ? word + " " + w : word; }
  function claimW(vmaxMv, word) { return Math.floor((vmaxMv * Math.min(word, 0x1FF) * 100 + 500000) / 1000000); }
  // The ceiling readout's ask word: k2proto decodeChargerSvoocCap (word), k2_remote ({ceiling: {word}}), a card's Deep block (ceiling_ma).
  function svoocWord(sv) {
    if (!sv) return 0;
    if (sv.word !== undefined && sv.word !== null) return sv.word;
    if (sv.ceiling && sv.ceiling.word !== undefined) return sv.ceiling.word;
    return Math.floor((sv.ceiling_ma || 0) / 100);
  }
  // "claimed" / "not reached" / "not tested": what the Deep ceiling stage proves of one level (oem_watts::claim).
  function oemClaim(level, sv) {
    if (!level.ceiling) return "not tested";
    var word = svoocWord(sv), vmax = (sv && sv.vmax_mv) || 0;
    if (word && vmax && claimW(vmax, word) >= level.w) return "claimed";
    return sv && RAN_ITS_COURSE[sv.end] ? "not reached" : "not tested";
  }
  function voocLevels(sv) {
    return OEM_LEVELS.map(function (l) { return { word: l.word, w: l.w, label: oemLabel(l.word, l.w * 1000), state: oemClaim(l, sv) }; });
  }
  // A step's own watts: SCP the limit the K2 writes, UFCS its mode's advertised current; 0 for any other step.
  function stepMw(s) {
    var mv = s.target_mv || 0, pdo = (s.raw_pdo || 0) >>> 0;
    var ma = s.protocol === "scp" ? (s.request_ma || 0) : s.protocol === "ufcs" && pdo ? ((pdo >>> 25) & 127) * 50 : 0;
    return ma && mv ? Math.floor(mv * ma / 1000) : 0;
  }
  // "10V 22.5W", "9V 27W": the step's volts and its claimed watts; "" when stepMw() is 0.
  function oemChip(s) { var mw = stepMw(s); return mw ? milli(s.target_mv) + "V " + oemWatts(mw) : ""; }

  // "20V 5A", "12V", "11→8V" ("" with no voltage). prev = the row before: a continuous row of the same protocol and slot reads from→to.
  function params(s, prev, amps) {
    var mv = s.target_mv || 0;
    if (!mv || /vooc/.test(s.protocol)) return "";   // the VOOC family names no level: no voltage asked (detection only)
    if (s.continuous && prev && has(PROGRAMMABLE, s.protocol) && prev.protocol === s.protocol && prev.pos === s.pos &&
        !isHunt(prev) && !isHunt(s) && prev.target_mv && prev.target_mv !== mv)
      return milli(prev.target_mv) + "→" + milli(mv) + "V";
    if (isHunt(s)) return miWatts(s) + "W";
    var out = milli(mv) + "V", ma = (amps !== false || isFullCurrent(s)) ? ampsMa(s) : 0;
    return out + (ma ? " " + milli(ma) + "A" : "");
  }
  // An APDO: its voltage window and current. SPR PPS (100 mV / 50 mA), EPR AVS (PDP in watts), PD 3.2 SPR AVS (9 V up).
  function decodeApdo(raw) {
    raw = raw >>> 0;
    if (!raw || raw >>> 30 !== 3) return null;
    var sub = (raw >>> 28) & 3, lo, hi, ma;
    if (sub === 0) { lo = ((raw >>> 8) & 0xFF) * 100; hi = ((raw >>> 17) & 0xFF) * 100; ma = (raw & 0x7F) * 50; }
    else if (sub === 1) {
      hi = ((raw >>> 17) & 0x1FF) * 100; lo = ((raw >>> 8) & 0xFF) * 100;
      ma = hi ? Math.floor((raw & 0xFF) * 1000 * 1000 / hi) : 0;
    } else if (sub === 2) {
      var v20 = raw & 0x3FF;
      lo = 9000; hi = v20 ? 20000 : 15000; ma = (v20 ? v20 : (raw >>> 10) & 0x3FF) * 10;
    } else return null;
    return { lo: lo, hi: hi, ma: ma };
  }
  function rangeText(lo, hi, ma, mw) {
    var out = milli(lo) + "-" + milli(hi) + "V";
    return out + (ma ? " " + milli(ma) + "A" : mw ? " " + Math.floor(mw / 1000) + "W" : "");
  }
  function pdoRange(raw) {
    var a = decodeApdo(raw);
    return a ? rangeText(a.lo, a.hi, a.ma) : "";
  }
  function isFcSweep(s) { return (s.protocol === "scp" || s.protocol === "qc3" || s.protocol === "ufcs") && (s.detail === SWEEP_DETAIL || s.sweep === true); }
  function label(s, prev) {
    if (isFcSweep(s)) {   // the SCP / QC3 / UFCS sweep: raw_pdo = hi << 16 | lo, 0 before the limits ("SCP 4.5-12V", "QC3 3.6-12V")
      var w = (s.raw_pdo || 0) >>> 0, word = s.protocol === "scp" ? "SCP" : protocolWord(s);
      return w >>> 16 ? word + " " + milli(w & 0xFFFF) + "-" + milli(w >>> 16) + "V" : word + " sweep";
    }
    if (isSweep(s)) {   // its part of the APDO (step_label::label, ctsweep::part_range): a PPS sweep is split at 5 V ("PPS 3.3-4.9V", "PPS 5-21V")
      var a = decodeApdo(s.raw_pdo || 0);
      if (!a) return protocolWord(s);
      var low = !!s.target_mv && s.target_mv < 5000, lo = low ? a.lo : Math.max(a.lo, 5000), hi = low ? Math.min(a.hi, 4900) : a.hi;
      return protocolWord(s) + " " + (lo <= hi ? rangeText(lo, hi) : rangeText(a.lo, a.hi));
    }
    var p = params(s, prev);
    return protocolWord(s) + (p ? " " + p : "");
  }
  // UFCS: the mode's top current in the PDO's high field ("9V 3A"), "9V" before the list was read.
  function ufcsLevel(s) {
    var p = params(s), pdo = (s.raw_pdo || 0) >>> 0;
    var ma = s.protocol === "ufcs" && pdo ? ((pdo >>> 25) & 127) * 50 : 0;
    return p && ma ? p + " " + milli(ma) + "A" : p;
  }

  // ---- steps and tallies ---------------------------------------------------------------------------------------------
  function algOf(r) {
    if (r.algorithm) return r.algorithm;
    var p = r.protocol || "";   // older firmware: no algorithm on the wire
    return p === "pd-fixed" ? "pd3x-fixed" : p === "pd-pps" ? "pps" : p === "pd-avs" ? "spr-avs" : p.replace("-5v-handshake", "");
  }
  function norm(r, i) {
    return { i: r.index !== undefined ? r.index : i, alg: algOf(r), mv: r.target_mv || 0, pdo: (r.raw_pdo || 0) >>> 0, pos: r.pos || 0,
             result: r.result, reason: r.reason || "none", detail: r.detail || 0, hunt: isHunt(r), sweep: isSweep(r), raw: r,
             scpSweep: algOf(r) === "scp" && (r.detail === SWEEP_DETAIL || r.sweep === true),
             // the QC3 / UFCS deep sweeps (Deep, part C): no chip; the label's "S" mark (result_layout fc_sweep_mark)
             fcSweep: (algOf(r) === "qc3" || algOf(r) === "ufcs") && (r.detail === SWEEP_DETAIL || r.sweep === true) };
  }
  // A pass the run marked a caution (result_layout caution): a voltage fold, a step walk the source did not follow at its quantum
  // (the detail is the measured move in mV, 0 = ignored) or a transition that broke a spec limit (the detail is progcheck's flag bits).
  var CAUTIONS = { "output folds back": 1, "output dips": 1, "step resolution": 1, "transition check": 1, "floor above QC3 min": 1, "floor above SCP min": 1, "max current failed": 1,
    "capped below target": 1 };   // on a pass only: a QC3 sweep that stopped below its top
  var PROG_FLAGS = ["overshoot", "slow rise", "transient", "level off"];
  function isCaution(s) { return s.result === "pass" && CAUTIONS[s.reason] === 1; }
  // The caution's words, as charger_test::caution_text says them on the device.
  function cautionText(s) {
    if (s.reason === "step resolution") {
      if (!s.detail) return "steps ignored";
      return "steps " + (s.detail >= 50 ? Math.round(s.detail / 10) * 10 : s.detail) + "mV, not " + (s.alg === "pps" || s.alg === "qc3+" ? 20 : 100) + "mV";
    }
    if (s.reason === "transition check") {
      var f = PROG_FLAGS.filter(function (_, i) { return (s.detail >> i) & 1; });   // progcheck::Flag bits, lowest first
      return (f[0] || s.reason) + (f.length > 1 ? " +" + (f.length - 1) : "");
    }
    if (s.reason === "output dips") return "dips";   // charger_test detail_name: the sweep's one-point dip
    if (s.reason === "max current failed") return milli(s.detail * 50) + "A failed, 1A ok";   // detail = the current first asked, 50 mA units
    if (s.reason === "floor above QC3 min") return "floor " + ((s.pdo & 0xFFFF) / 1000).toFixed(1) + "V (QC3 allows 3.6V)";   // the QC3 sweep starts at the floor
    if (s.reason === "capped below target")   // the level reached; QC3 allows 20 V (Class B) or 12 V, by the sweep's top
      return "top " + (((s.raw && s.raw.measured_mv) || s.measured_mv || 0) / 1000).toFixed(1) + "V (QC3 allows " + ((s.pdo >>> 16) > 12000 ? 20 : 12) + "V)";
    if (s.reason === "floor above SCP min") return "floor " + ((s.pdo & 0xFFFF) / 1000).toFixed(1) + "V, min " + (s.mv / 1000).toFixed(1) + "V";   // range lo = the floor, mv = the listed min
    return s.reason;
  }
  // Light-run listing: a Skip whose reason is "advertised" on a PD offer (result_layout.cpp advertised: group == Pd) rolls up as
  // pass. Every other level nobody ran is a skip, an SCP or UFCS level the adapter listed included (user 2026-12-23). `noted`
  // counts the Light run's rows for the tone alone.
  function isPdStep(s) { return s.raw && s.raw.group !== undefined ? s.raw.group === "pd" : has(PD_GROUP, s.alg) || /^epr/.test(s.alg || ""); }
  function isAdvertised(s) { return s.result === "skip" && s.reason === "advertised" && isPdStep(s); }
  function isNoted(s) { return s.result === "skip" && (s.reason === "advertised" || s.reason === "light run: not asked"); }
  function count(t, s) {
    if (s.result === "pass") { if (isCaution(s)) t.capped++; else t.pass++; }   // a caution is counted with the capped rows, never a pass
    else if (s.result === "fail") { if (s.reason === "capped below target") t.capped++; else t.fail++; }
    else if (s.result === "skip") {
      if (isAdvertised(s)) { t.adv++; t.noted++; }
      else if (isNoted(s)) t.noted++;
      else t.skip++;
    } else t.pending++;
  }
  function tally() { return { pass: 0, fail: 0, capped: 0, skip: 0, noted: 0, adv: 0, pending: 0 }; }
  function rollUp(t) {
    if (t.pending) return "pending";
    var ok = t.pass + t.adv;
    if (!ok && !t.fail && !t.capped) return t.skip || t.noted ? "skip" : "pending";   // nobody ran it: skipped, whatever the reason
    if (!t.fail && !t.capped && !t.skip) return "pass";
    return (ok || t.capped) ? "partial" : "fail";
  }
  function toneOf(s) { var t = tally(); count(t, s); return rollUp(t); }
  // A run's counts over the remote's rows, and their words in the device's order (pass, fail, caution, listed, skip): pass and fail
  // always, the others when not zero. adv is the tone's alone, never a word.
  // A PD kind the source never offered (result_layout::never_offered, the "None" row) is no skip: the device's header leaves it out.
  // A Class A charger offers no 20 V: its QC Class B "Class A only" skips are never offered too (never a skip, never a caution).
  var CLASS_A = "Class A only (no 20 V)";
  function neverOffered(s) { return s.result === "skip" && (s.reason === CLASS_A || (s.reason === "not advertised" && !s.pos && !s.hunt && isPdStep(s))); }
  // A finished QC Class B row of a Class A charger (result_layout.cpp is_class_a_ramp): 20 V (and QC3B's down leg) "Class A only", no
  // level failed or pending. Its 5 / 12 V passes are plain QC2 / QC3: the row is one "Class A" word and the best line never names it.
  var CLASS_B = { qc2b: true, qc3b: true };
  function classARamp(xs) {
    return xs.length > 0 && xs.some(function (s) { return s.result === "skip" && s.reason === CLASS_A; }) &&
           xs.every(function (s) { return s.result === "pass" || s.result === "skip"; });
  }
  // A run's counts, in steps. `skip` = the steps not run, as the K2's Results head counts them (result_layout::skipped_count): a PD
  // offer a Light run listed (adv) and a kind never offered are no skips.
  function tallyOf(rows) {
    var t = tally(), got = (rows || []).filter(Boolean);
    got.forEach(function (r, i) { var s = norm(r, i); if (!neverOffered(s)) count(t, s); });
    t.skip += t.noted - t.adv;   // a level a Light run did not ask is a skip; `noted` is the tones'
    return t;
  }
  function tallyText(t) {
    var p = [t.pass + " pass", t.fail + " fail"];
    if (t.capped) p.push(t.capped + " caution");
    if (t.adv) p.push(t.adv + " listed");
    if (t.skip) p.push(t.skip + " skip");
    return p.join(" · ");
  }
  // A skipped VOOC sibling carries its first row's failure as the engine's words ("no answer") under the bare reason
  // "request failed": a cell's title says the words (the device's detail line and the summary say them too; its chip tag stays).
  function engineWhy(s) {
    var dr = s.raw && s.raw.detail_reason;
    return s.result === "skip" && s.reason === "request failed" && dr && dr !== "none" ? dr : "";
  }
  // Why a skipped step did not run, in a word that sits next to its cell (only a skip has one).
  function skipTag(s) {
    if (s.result !== "skip") return "";
    switch (s.reason) {
      case "over voltage cap": return s.detail === 144 ? ">36V" : s.detail === 145 ? ">48V" : ">cap";
      case "physical cable limit": return "cable";
      case "EPR entry refused": return "refused";
      case "no contract": return "no PD";
      case "Class A only (no 20 V)": return "Class A";
      case "not unlocked": return s.detail === 157 ? "cable" : "locked";
      case "needs load": return "needs load";
      default: return "";
    }
  }
  var DISPLAY_RANK = { qc2: 1, qc2b: 2, qc3: 3, qc3b: 4, "qc3+": 5, ufcs: 6, fcp: 7, scp: 8, afc: 9, xiaomi: 10, vooc: 11, svooc: 11, svooc65: 11, vivo: 12 };
  function sectionOf(key) {
    if (key.probe) return SEC_XIAOMI;
    switch (key.alg) {
      case "fcp": case "scp": return SEC_HUAWEI;
      case "afc": return SEC_SAMSUNG;
      case "vooc": case "svooc": case "svooc65": case "vivo": return SEC_OPPO;
      default: return has(PD_GROUP, key.alg) || REVISIONS[key.alg] ? SEC_PD : SEC_QC;
    }
  }

  // ---- layout --------------------------------------------------------------------------------------------------------
  // rows: the wire rows (k2proto decodeChargerTest steps), in plan order. opts:
  //   fold        the device's finished-grid folding: silent legacy units into one "No reply" row, skipped ones into "Skipped"
  //   absentCell  a legacy unit that never answered (and is not folded) is one "no reply" cell instead of its failed chips
  //   live, current   the running dot goes on the cell of step `current` (a step index) while live
  //   stopped     a step that never ran reads stopped (no fill, dim), not pending
  //   spec        the Deep run's PD spec section (k2proto decodeChargerSpecSection): its checks follow the unit lines
  //   oemWatts    the finished grid's VOOC family: two level rows ("VOOC" detection + 20W, "SVOOC" 50W..120W), each level claimed
  //               (pass), not reached ("none") or not tested (struck); svooc = the ceiling readout (decodeChargerSvoocCap)
  //   split       a finished grid (default: fold) moves every level nobody ran off its unit's line to a "Skipped" line of that
  //               family, struck; a family none of whose levels ran is one word of the "Skipped" row. A running grid
  //               keeps the level in its unit's line.
  // Returns lines: [{label, section, cells: [{verdict, label, current, title}]}], the K2Kit row spec.
  // The Deep-only checks (the steps blob's .deep, cardsteps.js) as rows of words: result_layout.cpp emit_deep.
  var DIVIDER = ["", "none", "Apple 1A", "Apple 2.1A", "Apple 2.4A", "Samsung 2A", "DCP short"];
  var SW_WHY = ["", "", "", "", "no legacy", "no PD src", "self pwr", "PD held", "rebooted"];
  var SW_UNIT = ["", "PD", "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO"];
  var CABLE_ID = ["no e-marker", "3A cable", "5A EPR cable"], CABLE_TAG = ["none", "3A", "EPR"];
  var CABLE_SKIP = ["not run", "", "e-marker answered", "Ra refused", "inline", "self-powered", "no spoof", "no list", "rebooted", "one-wire cable"];
  function cableFlagged(c, i, pdpW) {   // charger_test cable_cell_flagged
    if (c.st !== 1) return false;
    if (i === 2) return pdpW > 60 && c.top_ma <= 3000;
    return c.top_ma > 3000 || c.epr;
  }
  // A flagged cell is "partial" on the web (amber, the K2's Caution word); a "caution" word reads plain there.
  function deepRows(d, pdpW) {
    var out = [];
    if (!d) return out;
    var cable = d.cable || [];
    if (cable.some(function (c) { return c.st !== 0; })) {
      var flag = false, cells = cable.map(function (c, i) {
        if (c.st !== 1) return ["skip " + CABLE_TAG[i], "skip", CABLE_ID[i] + ": " + (CABLE_SKIP[c.st] || "skipped")];
        var f = cableFlagged(c, i, pdpW);
        flag = flag || f;
        return [(c.top_ma / 1000) + "A " + CABLE_TAG[i], f ? "partial" : "dim", CABLE_ID[i] + ": " + (c.top_ma / 1000) + "A max" + (c.epr ? ", EPR" : "")];
      });
      out.push({ label: "Cable", tone: flag ? "caution" : "dim", cells: cells, chips: true });
    }
    if (d.divider) out.push({ label: "D+/D-", tone: "dim", cells: [[DIVIDER[d.divider] || "?", "dim"]] });
    if (d.switching) {
      var bad = d.switching === 2 || d.switching === 3;
      if (d.switching === 1 || bad) {
        out.push({ label: "Switch", tone: bad ? "caution" : "dim", cells: [["PD", "pass"], [SW_UNIT[d.sw_unit] || "legacy", "pass"],
          [d.switching === 1 ? "PD" : d.switching === 2 ? "no PD" : "PD ?V", bad ? "partial" : "pass"]] });
      } else out.push({ label: "Switch", tone: "dim", cells: [[SW_WHY[d.switching] || "?", "skip"]] });
    }
    return out;
  }

  // QC3's measured maximum (result_layout.cpp qc3_top_mv): where the run's 20 V climb (QC3 Class B's 20 V row) ended. 0 = a QC3 level
  // did not pass, nothing climbed (the 12 V row's stop is the K2's, not the charger's), or the reading was lost below 12 V.
  function qc3Top(steps) {
    var top = 0, held = 0, failed = false;
    steps.forEach(function (s) {
      var mv = (s.raw && s.raw.measured_mv) || 0;
      if (s.alg === "qc3b" && s.mv === 20000) { if (s.result === "pass" || (s.result === "skip" && s.reason === CLASS_A)) top = mv; }
      else if (s.alg === "qc3") { if (s.result === "pass") held = Math.max(held, mv); else if (!s.fcSweep) failed = true; }
    });
    return !failed && top >= 11400 ? Math.max(top, held) : 0;
  }

  function layout(wire, opts) {
    opts = opts || {};
    var split = !opts.live && (opts.split !== undefined ? !!opts.split : !!opts.fold);
    var steps = (wire || []).map(norm);
    var of = function (a) { return steps.filter(function (s) { return s.alg === a; }); };
    var isPd = function (a) { return has(PD_GROUP, a) || !!REVISIONS[a]; };
    var isRange = function (a) { return has(RANGE_ALGS, a); };
    // Every row of unit a is skipped and one says the lines are open (result_layout.cpp is_lines_open_unit).
    function linesOpenUnit(a) {
      var xs = of(a);
      return xs.length > 0 && xs.every(function (s) { return s.result === "skip"; }) && xs.some(function (s) { return s.reason === LINES_OPEN; });
    }
    function silentSkip(s) { return s.result === "skip" && !!s.raw && !!SILENT_SKIP[s.alg] && SILENT_SKIP[s.alg].indexOf(s.raw.detail_reason) >= 0; }
    function isAbsent(a) {
      var xs = of(a);
      if (!xs.length || xs.some(function (s) { return s.result === "pass"; })) return false;
      if (xs.every(function (s) { return s.result === "skip" && s.reason === "not advertised"; })) return true;
      // a VOOC family row skipped because no wake clocked an opener, or a unit that never answered, reads "no reply" (result_layout.cpp is_no_answer)
      if (has(VOOC_ALGS, a) && xs.every(function (s) { return s.result === "skip" && s.raw && /^no answer/.test(s.raw.detail_reason || ""); })) return true;
      if (xs.every(silentSkip)) return true;
      return xs[0].result === "fail" && a !== "qc3b";   // QC3B leads with 20 V: a fail there is a real failure
    }
    // The source offered no PD at all: every PD step is "not advertised" (a block with no chip that is not this was skipped).
    function pdAbsent() {
      return steps.every(function (s) { return s.hunt || s.sweep || !isPd(s.alg) || REVISIONS[s.alg] || (s.result === "skip" && s.reason === "not advertised"); });
    }
    var skippedOnly = function (a) { var xs = of(a); return xs.length > 0 && xs.every(function (s) { return s.result === "skip"; }); };
    var classAOnly = function (a) { return of(a).some(function (s) { return s.result === "skip" && s.reason === "Class A only (no 20 V)"; }); };
    var noQc3Plus = function (a) { return of(a).some(function (s) { return s.result === "skip" && s.reason === "no QC3+ response"; }); };

    // keys: one per row of the plan, in plan order. Every PD step (fixed, PPS, AVS and their deep sweeps) shares the one PD block key.
    var keys = [];
    steps.forEach(function (s) {
      if (REVISIONS[s.alg]) return;
      var pd = !s.hunt && isPd(s.alg);
      var k = s.hunt ? { alg: "", probe: true, mv: 0, pd: false }   // the Xiaomi unit: one row
            : pd ? { alg: s.alg, probe: false, mv: 0, pd: true }
            : { alg: s.alg, probe: false, mv: 0, pd: false };
      if (!keys.some(function (o) { return pd ? o.pd : (!o.pd && o.alg === k.alg && o.probe === k.probe); })) keys.push(k);
    });
    // A finished grid (not live) in display order (result_layout display_rank, user 2026-12-10): USB PD, QC2, QC2B, QC3, QC3B, QC3+, UFCS,
    // then the vendor modes FCP, SCP, AFC, Xiaomi, the VOOC family, vivo. The live grid keeps the plan's order: its running row never jumps.
    if (!opts.live) {
      var rank = function (k) { return k.probe ? DISPLAY_RANK.xiaomi : k.pd ? 0 : DISPLAY_RANK[k.alg] || 0; };
      keys = keys.map(function (k, i) { return [k, i]; }).sort(function (p, q) { return rank(p[0]) - rank(q[0]) || p[1] - q[1]; })
                 .map(function (x) { return x[0]; });
    }

    var rows = [];
    function begin(text, key) {
      var r = { label: text, sec: key ? sectionOf(key) : null, chips: [], alg: key ? key.alg : "", probe: !!(key && key.probe),
                pd: !!(key && key.pd), mv: key ? key.mv : 0, pos: 0 };
      rows.push(r);
      return r;
    }
    function chip(row, text, tone, st, mv, extra) {
      var c = { text: text, tone: tone, word: false, mv: mv || 0, tag: st && st.length === 1 ? skipTag(st[0]) : "", steps: st || [], note: "" };
      if (extra) for (var k in extra) c[k] = extra[k];
      row.chips.push(c);
      return c;
    }
    function word(row, text, tone) { row.chips.push({ text: text, tone: tone, word: true, mv: 0, tag: "", steps: [], note: "" }); }

    // The fixed levels of every PD algorithm, ascending (volts, then plan order). A skipped EPR level that is no listing (cable, refused,
    // over the cap) has no chip under the finished grid's fold: its reason lives on the block's steps.
    function fixedRun(row) {
      var done = -1;
      for (;;) {
        var next = null, best = Infinity;
        steps.forEach(function (s, i) {
          if (!has(PD_FIXED, s.alg) || !s.mv || s.hunt) return;
          var key = s.mv * 1024 + i;
          if (key > done && key < best) { best = key; next = s; }
        });
        if (!next) return;
        done = best;
        chip(row, params(next.raw), toneOf(next), [next], next.mv, next.mv > 20000 ? { epr: true } : null);   // EPR (above 20 V, as the Offers grid): a family of its own
      }
    }
    // The worse of two tones (result_layout tone_rank): pending, then fail, then partial, then pass; a listing and a skip last.
    var RANK = { pending: 5, fail: 4, partial: 3, pass: 2, none: 1 };
    function worse(a, b) { return (RANK[b] || 0) > (RANK[a] || 0) ? b : a; }
    // One chip for one APDO (result_layout range_row): its advertised window, the kind word drawn as the line's badge (kind), mv = its
    // PDO slot. Its steps are the range steps and the APDO's deep sweep parts: the chip is the worse of the two (a skipped part not
    // counting, a pass with a caution amber), and once a part ran, sweep = the sweep parts' tone (the line label's "S").
    function rangeChip(row, a, pos) {
      var xs = steps.filter(function (s) { return s.alg === a && s.pos === pos && !s.hunt && !s.sweep; });
      var sw = steps.filter(function (s) { return s.alg === a && s.pos === pos && !s.hunt && s.sweep; });
      var first = xs.filter(function (s) { return s.pdo; })[0] || sw.filter(function (s) { return s.pdo; })[0];
      if (!first) return;
      var t = tally(), w = tally();
      xs.forEach(function (s) { count(t, s); });
      sw.forEach(function (s) { if (s.result !== "skip") count(w, s); });
      var tone = xs.length ? rollUp(t) : "skip";
      var swept = w.pass + w.fail + w.capped + w.pending > 0, swTone = w.fail ? "fail" : rollUp(w);
      if (swept) tone = worse(tone, swTone);
      var c = chip(row, pdoRange(first.pdo) || params(first.raw), tone, xs.concat(sw), pos, { kind: KIND_WORD[a], alg: a });
      if (swept) {
        c.sweep = swTone;
        c.sweepStep = (sw.filter(function (s) { return toneOf(s) === swTone || (swTone === "partial" && isCaution(s)); })[0] || sw[0]).i;
      }
      if (tone === "skip") c.tag = skipTag(first);
      else {
        var nl = xs.filter(function (s) { return s.result === "skip" && s.reason === "needs load"; })[0];
        c.tag = nl ? "needs load" : "";
      }
    }
    // The PD block: the fixed levels, then the PPS ranges, the SPR AVS ranges and the EPR AVS ranges, one chip per APDO in plan order.
    // A kind the source never offered has no chip (its steps carry no PDO).
    function pdRow(row) {
      fixedRun(row);
      RANGE_ALGS.forEach(function (a) {
        var seen = {};
        steps.forEach(function (s) {
          if (s.alg !== a || !s.pdo || s.hunt || seen[s.pos]) return;
          seen[s.pos] = true;
          rangeChip(row, a, s.pos);
        });
      });
    }
    function levelKey(x) { return x.alg === "scp" && x.mv > 5000 ? x.mv + ":" + ((x.raw && x.raw.request_ma) || 0) : String(x.mv); }
    function legacyRow(row, a) {
      if (linesOpenUnit(a)) { word(row, "No D+/D-", "caution"); return; }   // as legacy_row: one cell, the cause
      var seen = {};
      var top = a === "qc3" ? qc3Top(steps) : 0;
      if (top) chip(row, "max " + Math.floor((top + 50) / 100) / 10 + "V", "pass",
                    steps.filter(function (s) { return s.alg === a && !s.fcSweep; }), 0, { word: true });
      // QC3B climbs to 20 V first; its chips read low to high like every row (result_layout.cpp legacy_row)
      var order = top ? [] : a !== "qc3b" ? steps : steps.slice().sort(function (p, q) { return (p.alg === a ? p.mv : 0) - (q.alg === a ? q.mv : 0); });
      order.forEach(function (x) {
        var key = levelKey(x);   // an SCP level above 5 V is its volts and its current (result_layout same_level)
        if (x.alg !== a || !x.mv || x.scpSweep || x.fcSweep || seen[key]) return;   // the SCP sweep is the label's mark, never a level chip
        seen[key] = true;
        var hsOk = false, detected = false, classA = false, t = tally(), at = [];
        steps.forEach(function (y) {
          if (y.alg !== a || levelKey(y) !== key || y.scpSweep || y.fcSweep) return;
          at.push(y);
          classA = classA || (y.result === "skip" && y.reason === "Class A only (no 20 V)");
          hsOk = hsOk || (y.result === "pass" && y.detail === 14);
          detected = detected || (y.result === "pass" && y.detail === 15);
          count(t, y);
        });
        var tone = rollUp(t), failed = t.fail !== 0, c;
        if (hsOk && !failed) { c = chip(row, "handshake ok", tone, at, x.mv); c.word = true; }
        else if (detected && !failed) { c = chip(row, "detected", tone, at, x.mv); c.word = true; }
        else if (VOOC_ALGS.indexOf(a) >= 0) c = chip(row, NAMES[a], tone, at, x.mv);   // no voltage asked (detection only): the unit, never "5V"
        else c = chip(row, oemChip(x.raw) || (a === "ufcs" ? ufcsLevel(x.raw) : params(x.raw)), tone, at, x.mv);   // SCP / UFCS: watts
        if (classA && !t.pass && !failed) { c.note = "Class A"; c.tone = "dim"; }   // never offered: neutral, never a skip
      });
      // The SCP / QC3 / UFCS deep sweep (result_layout fc_sweep_mark): once it ran, the label wears the "S" in its tone (a pass with a
      // caution amber).
      var sw = steps.filter(function (s) { return s.alg === a && (s.scpSweep || s.fcSweep) && s.result !== "skip"; })[0] || null;
      if (sw) {
        row.mark = sw.result === "fail" ? "fail" : sw.result === "pass" ? (isCaution(sw) ? "partial" : "pass") : "pending";
        row.markStep = sw.i;
      }
    }
    // The VOOC family as level rows (opts.oemWatts): a family that never answered folds as one word, never three versions.
    var voocDone = false, LEVEL_TONE = { claimed: "pass", "not reached": "dim", "not tested": "skip" };
    function voocRows(key, a) {
      var fam = steps.filter(function (s) { return has(VOOC_ALGS, s.alg); });
      var pass = fam.some(function (s) { return s.result === "pass"; });
      if (!pass && opts.fold && VOOC_ALGS.every(function (x) { return !of(x).length || linesOpenUnit(x); })) { open[a] = true; return; }
      var gone = VOOC_ALGS.some(function (x) { return of(x).length && isAbsent(x); });
      var skipOnly = VOOC_ALGS.every(function (x) { return !of(x).length || skippedOnly(x); });
      if (!pass && opts.fold && (gone || skipOnly)) { (gone ? absent : skipped)[a] = true; return; }
      var levels = voocLevels(opts.svooc), row = null;
      levels.forEach(function (l, i) {
        if (!row || levels[i - 1].word !== l.word) {
          row = begin(l.word, key); row.levels = true;
          if (i === 0) legacyRow(row, a);   // the shared detection leads the family's first row
        }
        chip(row, oemWatts(l.w * 1000), LEVEL_TONE[l.state], [], 0, { levelTitle: l.label + ": " + l.state + (l.state === "claimed" ? " (no load)" : "") });
      });
    }

    var absent = {}, skipped = {}, open = {}, pdChips = false;
    keys.forEach(function (key) {
      var row, a = key.alg;
      if (opts.oemWatts && has(VOOC_ALGS, a)) {   // the family's rows stand where the plan first runs one of its units
        if (!voocDone) voocRows(key, a);
        voocDone = true;
        return;
      }
      if (key.probe) {
        // The Xiaomi row (result_layout probe_row): one chip per mode the chain unlocked, by its watts (an older firmware's 6 A probes
        // are chips of their own). With none, one "auth" chip: pass (nothing raised), skip (did not run or failed), else as it stands.
        row = begin("Xiaomi", key);
        var modes = steps.filter(function (s) { return s.hunt && s.mv; });
        modes.forEach(function (s) { chip(row, params(s.raw), toneOf(s), [s], s.mv); });
        // the chain ran and no mode did: its "auth" chip stays on the Xiaomi line, the modes go to "Skipped"
        var idle = split && modes.length && modes.every(function (s) { return s.result === "skip"; });
        if (!modes.length || idle) steps.forEach(function (s) {
          if (s.hunt && !s.mv && !(idle && s.result === "skip")) chip(row, "auth", s.result === "skip" ? "skip" : toneOf(s), [s], 0);
        });
        return;
      }
      if (key.pd) {
        // The PD block (result_layout pd_row): one row labelled "PD", every PD kind in it. Without a chip the whole block folds.
        row = begin("PD", key);
        pdRow(row);
        if (!row.chips.length) { rows.pop(); (pdAbsent() ? absent : skipped)[a] = true; }
        else pdChips = true;
        return;
      }
      var legacy = true;
      if (opts.fold && linesOpenUnit(a)) { open[a] = true; return; }
      if (isAbsent(a)) {
        if (opts.fold || !legacy) { absent[a] = true; return; }
        if (opts.absentCell) { row = begin(NAMES[a] || a, key); word(row, "no reply", "dim"); row.chips[0].steps = of(a); return; }
      }
      if (noQc3Plus(a)) { word(begin(NAMES[a] || a, key), "no QC3+", "dim"); return; }
      if (CLASS_B[a] && classARamp(of(a))) { word(begin(NAMES[a] || a, key), "Class A", "dim"); return; }
      if (opts.fold && legacy && skippedOnly(a) && !classAOnly(a)) { skipped[a] = true; return; }
      row = begin(NAMES[a] || a, key);
      legacyRow(row, a);
      if (!row.chips.length && skippedOnly(a)) { rows.pop(); skipped[a] = true; }
    });
    // The PD steps no chip of the folded block stands for (result_layout.cpp chipless): a skipped EPR level, a kind never offered.
    var rangePos = {};   // range_positions: the APDO slots with a range chip (a folded EPR AVS needs a step that was not skipped)
    steps.forEach(function (x) {
      if (!has(RANGE_ALGS, x.alg) || !x.pdo || x.hunt || !x.pos || x.pos > 15) return;
      rangePos[x.pos] = true;
    });
    function chipless(x) {
      if (x.hunt || !isPd(x.alg)) return false;
      if (has(RANGE_ALGS, x.alg) && x.pdo && rangePos[x.pos]) return false;
      return !(has(PD_FIXED, x.alg) && x.mv);
    }
    // rest: with a PD block of chips, the chipless PD kinds join "Skipped" (skipped ones) or "None" (never offered), each kind's
    // short word once ("EPR": the fixed levels, "AVS": SPR AVS, "EPR AVS"; a revision row reads "PD"), at most 8 (result_layout.cpp
    // collapsed_words).
    function restWords(none) {
      var out = [];
      if (!opts.fold || !pdChips) return out;
      steps.forEach(function (x) {
        if (!chipless(x) || neverOffered(x) !== none) return;
        var w = x.alg === "epr-avs" ? NAMES[x.alg] : KIND_WORD[x.alg] || (REVISIONS[x.alg] ? "PD" : NAMES[x.alg] || x.alg);
        if (out.indexOf(w) < 0 && out.length < 8) out.push(w);
      });
      return out;
    }
    function collapsed(set, text, tone, rest) {
      var at = function (k) { return k.probe ? set.xiaomi : set[k.alg]; };
      rest = rest || [];
      if (!keys.some(at) && !rest.length) return;
      var row = begin(text, null), said = {};
      keys.forEach(function (k) {
        if (!at(k)) return;
        var name = k.probe ? "Xiaomi" : k.pd ? "PD" : has(VOOC_ALGS, k.alg) ? "VOOC" : NAMES[k.alg] || k.alg;   // the VOOC family folds as one word, PD as one
        if (!said[name]) { said[name] = true; word(row, name, tone); }
      });
      rest.forEach(function (w) { word(row, w, tone); });
    }
    // A finished grid (user 2026-12-23, result_layout.cpp): a level nobody ran leaves its family's line for a "Skipped" line of the
    // family; a family none of whose levels ran is one word of the "Skipped" row.
    var unrun = [];
    if (split) rows = rows.filter(function (r) {
      var gone = r.chips.filter(function (c) { return !c.word && c.tone === "skip"; });
      if (!gone.length) return true;
      r.chips = r.chips.filter(function (c) { return gone.indexOf(c) < 0; });
      var none = !r.chips.length && !r.levels && (r.pd || (r.probe ? steps.every(function (s) { return !s.hunt || s.result === "skip"; }) : skippedOnly(r.alg)));
      gone.forEach(function (c) { if (c.alg === "epr-avs") { c.eavs = true; } });   // "EAVS 15-28V", no badge: SPR AVS may have passed
      if (none) skipped[r.probe ? "xiaomi" : r.alg] = true;
      else unrun.push({ label: r.label, chips: gone });
      return r.chips.length > 0;
    });
    deepRows(opts.deep, opts.pdp_w || 0).forEach(function (d) {   // result_layout.cpp emit_deep: Cable, D+/D-, Switch (no steps)
      var row = begin(d.label, null);
      row.deep = true; row.tone = d.tone;
      d.cells.forEach(function (c) {
        if (d.chips) chip(row, c[0], c[1], []); else word(row, c[0], c[1]);   // Cable: the identity rides as the cell's bracket
        if (c[2]) row.chips[row.chips.length - 1].levelTitle = c[2];
      });
    });
    collapsed(absent, "No reply", "dim");
    unrun.forEach(function (u) {
      var row = begin("Skipped", null);
      row.unrun = true;
      word(row, u.label, "dim");   // the family, then its levels
      row.chips = row.chips.concat(u.chips);
    });
    collapsed(skipped, "Skipped", "caution", restWords(false));
    collapsed({}, "None", "dim", restWords(true));
    collapsed(open, "No D+/D-", "caution");

    // A lone cell that never ran says why in words (never a bare strike through "5V"); a unit that never answered is dim, not red.
    rows.forEach(function (r) {
      if (r.chips.length !== 1 || r.chips[0].word || r.chips[0].tone !== "skip" || (r.probe && r.chips[0].text === "auth")) return;   // the Xiaomi auth chip stays struck
      var c = r.chips[0], why = c.tag, st = c.steps[0] || {};
      if (!why) why = st.reason === "not advertised" || silentSkip(st) ? "no reply" : st.reason === "PD active: use QC port" ? "PD active" :
                      st.reason === "not implemented" ? "n/a" : "skipped";
      c.text = (c.kind ? c.kind + " " : "") + why; c.word = true; c.tone = "dim";   // a range chip keeps its kind word: the row is labelled "PD"
    });

    // The step under test lights one pending cell: the one of its level in the row that owns the step.
    var dot = null;
    if (opts.live && opts.current !== undefined && opts.current !== null) {
      var cur = steps.filter(function (s) { return s.i === opts.current; })[0];
      if (cur && (cur.result === "running" || cur.result === "pending")) {
        for (var ri = 0; ri < rows.length && !dot; ri++) {
          var r = rows[ri], owns = r.probe ? cur.hunt :
                                   r.pd ? !cur.hunt && isPd(cur.alg) && !REVISIONS[cur.alg] :
                                   !!r.alg && !cur.hunt && !cur.sweep && r.alg === cur.alg;
          if (!owns) continue;
          var pend = r.chips.filter(function (c) { return !c.word && c.tone === "pending"; });
          var fcs = cur.scpSweep || cur.fcSweep;
          var want = fcs ? 5000 : cur.mv;   // an SCP / QC3 / UFCS sweep has no cell: the dot rests on the closing 5V cell (as the K2)
          var pick = pend.filter(function (c) { return r.pd && isRange(cur.alg) ? c.alg === cur.alg && c.mv === cur.pos : !c.alg && c.mv === want; })[0] || (fcs ? null : pend[0]);
          if (pick) dot = pick;
        }
      }
    }

    function verdictOf(c) {
      if (c === dot) return "running";
      if (c.tone === "dim" || c.tone === "caution") return "none";
      if (c.tone === "pending" && opts.stopped) return "stopped";
      return c.tone;
    }
    var WORD = { pass: "pass", fail: "fail", skip: "skipped", pending: "pending", running: "running", stopped: "stopped", partial: "partial", none: "" };
    function whyOf(c) {
      var f = c.steps.filter(function (s) { return s.result === "fail"; })[0] || c.steps.filter(function (s) { return s.result === "skip"; })[0]
              || c.steps.filter(isCaution)[0];   // a caution says why too
      if (!f) return "";
      var dr = f.raw.detail_reason;
      var w = isCaution(f) ? cautionText(f) : f.result === "fail" && dr && dr !== "none" ? dr : engineWhy(f) || (f.reason !== "none" ? f.reason : "");
      return c.note ? (w ? w + ", " : "") + c.note : w;
    }
    function cellOf(c, bare) {
      var v = verdictOf(c), lab = c.text, cur = "", kind = c.kind && !c.word && !bare ? c.kind + " " : "";   // a range chip's kind word leads its volts (a badge)
      if (!c.word) { var sp = lab.indexOf(" "); if (sp >= 0) { cur = lab.slice(sp + 1); lab = lab.slice(0, sp); } }
      var w = whyOf(c), vw = WORD[v];
      // the strip's badge names the kind (every line of the PD block): the chip reads the range only
      if (c.eavs) return { verdict: v, kind: undefined, label: "EAVS " + lab, current: cur, steps: c.steps.map(function (s) { return s.i; }), title: "EPR AVS " + c.text + (vw ? ": " + vw : "") + (w ? " (" + w + ")" : "") };
      return { verdict: v, kind: kind ? BADGE[c.kind] : undefined, label: kind && BADGE[c.kind] ? lab : kind + lab, current: cur, steps: c.steps.map(function (s) { return s.i; }), title: c.levelTitle || kind + c.text + (vw ? ": " + vw : "") + (w ? " (" + w + ")" : "") };
    }
    // The cell width rule: a chip counts its volt text, a word its whole text (a range chip's kind is the line's badge, not in the cell);
    // a line breaks at 5 cells, where they stop fitting, or where the kind word changes (result_layout wrap_row_tokens).
    // M: the K2's grid (result_layout kGridMetrics: 153 px, 5 cells, the parity of the golden tests) unless the page gives its own
    // (webMetrics: the width it really has, no cell cap).
    var M = opts.metrics || { adv: ADV, pad: PAD, gap: GAP, avail: opts.avail || AVAIL, cells: MAX_CELLS };
    function cellWidth(c) {
      var sp = c.word ? -1 : c.text.indexOf(" ");
      var n = sp >= 0 ? sp : c.text.length;
      if (!M.web) return n * M.adv + 2 * M.pad;
      if (c.eavs) n += 5;
      if (c.tone === "partial") n++;   // the web's "~" before a partial's volts
      var cur = sp >= 0 ? c.text.length - sp - 1 : 0;   // the bracket text under a lone cell (12 px)
      return Math.max(n * M.adv, cur * M.curAdv) + 2 * M.pad;
    }

    // Layout B (a finished Deep run with its spec stage): a range line takes the kind as its label and the range's spec word as a cell of
    // its own (specsec::range_word), with a rule above the block's first range line.
    var specB = !!(opts.spec && opts.spec.cells && opts.spec.end !== "not run" && !opts.live);
    function rangeWordCell(pos) {
      var g = (opts.spec.ranges || []).filter(function (x) { return x.pos === pos; })[0];
      var w = g ? g.word : "-", v = (g && RANGE_VERDICT[g.tone]) || "none";
      return { verdict: v, label: w, current: "", title: "PD spec: " + (g ? w + (v === "none" ? "" : " (" + g.tone + ")") : "not judged") };
    }

    var lines = [], prevSec = null, first = true, lastSec = null;
    rows.forEach(function (r) {
      var sec = r.sec !== null ? r.sec : lastSec;    // a collapsed row sits in the section of the row before it
      var brk = !first && sec !== prevSec;
      var cur = [], widest = 0;
      var head = true, pendingLines = [], word = "";
      r.chips.forEach(function (c) {
        // One family, one line (user 2026-12-08): the range chips of one kind word (PPS, AVS) and the EPR levels share lines of their
        // own; a line wraps only when its equal cells do not fit (M.cells: the K2's row capacity, 0 on the web).
        var gw = cellWidth(c), kw = r.unrun ? "" : c.kind || (c.epr ? "EPR" : "");
        var full = (cur.length + 1) * (Math.max(widest, gw) + M.gap) - M.gap > M.avail;
        if (cur.length && (full || (M.cells && cur.length >= M.cells) || kw !== word)) {
          pendingLines.push({ head: head, cells: cur });
          head = false; cur = []; widest = 0;
          if (r.unrun) { cur.push(r.chips[0]); widest = cellWidth(r.chips[0]); }   // a "Skipped" line names its family again
        }
        cur.push(c); widest = Math.max(widest, gw); word = kw;
      });
      pendingLines.push({ head: head, cells: cur });
      var prevKind = false;
      pendingLines.forEach(function (pl, k) {
        var isRangeChip = function (c) { return c.kind && !c.word; };
        var rc = r.unrun ? null : pl.cells.filter(isRangeChip)[0], kc = specB ? rc : null;   // a "Skipped" line wears no kind badge
        // Layout B: each range chip reads bare, its spec word cell right after it
        var cells = [];
        pl.cells.forEach(function (c) {
          cells.push(cellOf(c, specB && isRangeChip(c)));
          if (specB && isRangeChip(c)) cells.push(rangeWordCell(c.mv));
        });
        // every line of a wrapped family wears its label (user 2026-12-23); `cont` draws it as the same block
        var line = { label: r.label, kind: rc && BADGE[rc.kind] ? BADGE[rc.kind] : BADGE[r.label], section: pl.head && brk, cells: cells };
        if (!pl.head) line.cont = true;
        if (r.label === "Xiaomi") line.fc = "MI";
        if (!r.unrun && pl.cells.length && pl.cells.every(function (c) { return c.epr; })) { line.label = "EPR"; line.kind = "epr"; }   // the Offers grid's EPR badge
        if (pl.head && r.mark) { line.mark = r.mark; line.markStep = r.markStep; }
        // a range line whose APDOs swept: the badge wears the "S" in their worst sweep tone (result_layout line_sweep)
        pl.cells.forEach(function (c) {
          if (!c.sweep || (line.mark && worse(line.mark, c.sweep) === line.mark)) return;
          line.mark = c.sweep; line.markStep = c.sweepStep;
        });
        if (kc) {
          line.label = kc.kind;
          line.kind = BADGE[kc.kind];
          line.section = line.section || (k > 0 && !prevKind);
        }
        prevKind = pl.cells.some(function (c) { return c.kind && !c.word; });
        lines.push(line);
      });
      if (r.sec !== null) lastSec = r.sec;
      prevSec = sec; first = false;
    });
    return lines.concat(specLines(opts.spec));
  }

  // The merged checks a split kind leaves to its range lines (specsec::split, pdspec_blob.split_keys): the PPS block, the AVS block.
  function splitKeys(split) {
    var out = {}, on = false, kind = "";
    if (!split) return out;
    SPEC_KEYS.forEach(function (k) {
      if (k === "pps_monotonic") kind = "pps"; else if (k === "avs_monotonic") kind = "avs"; else if (k === "source_reset") kind = "";
      on = !!(kind && split[kind]);
      if (on) out[k] = true;
    });
    return out;
  }
  // The Deep run's PD spec section (k2proto decodeChargerSpecSection) as grid lines: one wide cell per check under its short label,
  // a rule above the first row and above each family block (the device's spec rows, src/ui/ui_charger_test.cpp). The cell reads like
  // spectext::cell_view: a skip says why, struck; a pending one is empty; an unverified one (a K2 figure, no spec limit) shows the
  // number with no pass or fail look; a judged one shows the worst value, then ", N fail" when it failed.
  function specLines(sp) {
    if (!sp || !sp.cells || sp.end === "not run") return [];
    var hidden = splitKeys(sp.split);
    return sp.cells.filter(function (c) { return !hidden[c.key]; }).map(function (c) {
      var verdict = "pending", label = "";
      if (c.verdict === "skip") { verdict = "skip"; label = c.skip || "skipped"; }
      else if (c.verdict === "unverified") { verdict = "none"; label = c.value_text; }
      else if (c.verdict === "pass" || c.verdict === "fail") {   // the PDO order's finding is its words alone (spectext::cell_view)
        label = c.value_text + (c.fails && !WORD_KEYS.test(c.key) ? ", " + c.fails + " fail" : "");
        verdict = c.fails ? "fail" : "pass";
      }
      var word = c.verdict === "unverified" ? (WORD_KEYS.test(c.key) ? "only a note at this PD revision" : "unverified") : verdict === "none" ? "" : verdict === "skip" ? "skipped" : verdict;
      // The detail the device kept (limit, count, place; the second wire form): the same three the detail page shows, in the title.
      var kept = c.limit_text ? " · limit " + c.limit_text + " · " + c.count + " measured" + (c.at_text ? " · " + c.at_text : "") : "";
      return { label: c.short || c.label, section: !!c.section,
               cells: [{ verdict: verdict, label: label, current: "", title: c.label + (word ? ": " + word : "") + (label && verdict !== "skip" ? " (" + label + ")" : "") + kept }] };
    });
  }

  // ---- the PD version of a run (tools/pd_version.py, include/k2/chargertest/pd_version.hpp; golden: tests/fixtures/pd_versions.txt) ----
  // The offer proves a version (SPR AVS 3.2, EPR 3.1, PPS 3.0, a 3.x header 3.0, a 2.0 header 2.0); a Revision answer wins when it is as
  // high, and Revision is a 3.1 message itself. An answer under the proof shows the proof marked "*" and the conflict says both.
  function pdVersion(ev) {
    var adv = (ev && ev.advertised) || {}, wire = (ev && ev.wire_revision_code) || 0;
    var code = function (m, n) { return m * 16 + (n & 15); };
    var proof = 0, basis = "";
    if (adv.spr_avs) { proof = code(3, 2); basis = "offers SPR AVS"; }
    else if (adv.epr_table) { proof = code(3, 1); basis = "offers EPR"; }
    else if (adv.pps) proof = code(3, 0);
    else if (wire === 2) proof = code(3, 0);
    else if (wire === 1) proof = code(2, 0);
    var ans = ev && ev.source_rmdo ? ev.source_rmdo.revision.split(".").map(Number) : null;
    if (ans && proof < code(3, 1)) { proof = code(3, 1); basis = ""; }
    if (ans && code(ans[0], ans[1]) >= proof) return { major: ans[0], minor: ans[1], mark: false, label: "PD" + ans[0] + "." + ans[1], conflict: "" };
    if (!proof) return { major: 0, minor: 0, mark: false, label: "", conflict: "" };
    var v = { major: proof >> 4, minor: proof & 15, mark: !!ans };
    v.label = "PD" + v.major + "." + v.minor + (v.mark ? "*" : "");
    v.conflict = ans ? "reports Revision " + ans[0] + "." + ans[1] + ", " + (basis ? basis + " (" + v.major + "." + v.minor + ")" : "Revision is a PD 3.1 message") : "";
    return v;
  }
  // The run's version line: "PD3.0", or "PD3.2* (reports Revision 3.1, offers SPR AVS (3.2))"; empty without PD.
  // ---- the Results best line (result_layout summarize): the best passing mode per protocol family, by watts then volts ----
  var FAM = { qc2: "qc", qc3: "qc", "qc3+": "qc", qc2b: "qc", qc3b: "qc", afc: "afc", fcp: "huawei", scp: "huawei", vooc: "oppo", svooc: "oppo",
              svooc65: "oppo", ufcs: "ufcs", vivo: "ufcs" };
  var FAIL_NO_VOLTAGE = 14, FAIL_DETECTED = 15;   // fc::Fail NoVoltage, Detected
  function famOf(s, alg) { return isHunt(s) ? "mi" : FAM[alg] || (has(PD_GROUP, alg) ? "pd" : ""); }
  function rankMa(s) {
    if (isHunt(s)) return s.request_ma || 0;
    var ma = ampsMa(s), a = !ma && isAvs(s) ? decodeApdo(s.raw_pdo || 0) : null;
    return ma || (a ? a.ma : 0);
  }
  // Up to n items ("PD 20V 3.35A", "PPS 11V 5A", "Mi 55W", "SCP 22.5W"), best first; [] with no passing mode.
  function summary(rows, n) {
    var best = {}, order = [];
    rows.forEach(function (s) {
      var alg = algOf(s), f = famOf(s, alg);
      if (!f || s.result !== "pass" || REVISIONS[alg] || isSweep(s)) return;
      if (alg === "qc3+" && rows.some(function (x) { return algOf(x) === "qc3+" && x.result === "skip" && x.reason === "no QC3+ response"; })) return;
      if (CLASS_B[alg] && classARamp(rows.filter(function (x) { return algOf(x) === alg; }))) return;   // plain QC2 / QC3 levels
      var pd = f === "pd", ma = pd || isHunt(s) ? rankMa(s) : 0;
      var unproven = !pd && !isHunt(s) && (s.detail === FAIL_NO_VOLTAGE || s.detail === FAIL_DETECTED), mv = unproven ? 0 : s.target_mv || 0;
      if (!unproven && !mv) return;
      var mw = Math.floor(mv * ma / 1000), cw = stepMw(s), b = best[f];
      if (!b || mw > b.mw || (mw === b.mw && cw > b.cw) || (mw === b.mw && cw === b.cw && mv > b.mv) || (mw === b.mw && cw === b.cw && mv === b.mv))
        best[f] = { s: s, mw: mw, mv: mv, cw: cw, hs: unproven && s.detail === FAIL_NO_VOLTAGE };
    });
    Object.keys(best).forEach(function (f) { order.push(f); });
    order.sort(function (a, b) { var x = best[a], y = best[b]; return x.mw !== y.mw ? y.mw - x.mw : y.mv - x.mv; });
    return order.slice(0, n || 3).map(function (f) {
      var b = best[f], w = f === "oppo" ? "VOOC" : protocolWord(b.s);
      var t = b.cw ? oemWatts(b.cw) : b.mv ? params(b.s) : b.hs ? "ok" : "seen";   // a VOOC level has no params: the word alone
      return t ? w + " " + t : w;
    });
  }
  // The device's Results line: the PD version, then the best items, two spaces apart ("PD3.0  PD 20V 3A  QC3 12V").
  function bestLine(rows, ev) {
    var items = summary(rows, 3), v = pdVersion(ev).label;
    return [v].concat(items.length ? items : ["No passing mode"]).filter(Boolean).join("  ");
  }
  function pdVersionText(ev) { var v = pdVersion(ev); return v.label + (v.conflict ? " (" + v.conflict + ")" : ""); }
  // The web grid's metrics at the width it really has (user 2026-12-08: a family stays on one line wherever it fits): `px` is the
  // whole grid's width; the label column (k2kit.css --k-rg-label 104 px + its 1 px rule) is not cells. Cell text is 13 px mono (8 px
  // advance), the bracket text under it 12 px; 3 px padding a side plus a pixel of slack. No cell cap.
  var WEB_LABEL_W = 105;
  function webMetrics(px) { return { adv: 8, curAdv: 7.5, pad: 4, gap: 1, avail: Math.max(px - WEB_LABEL_W, 60), cells: 0, web: true }; }

  return { webMetrics: webMetrics, milli: milli, pdVersion: pdVersion, pdVersionText: pdVersionText, isHunt: isHunt, isSweep: isSweep, isFullCurrent: isFullCurrent, protocolWord: protocolWord, pdoMa: pdoMa,
           ampsMa: ampsMa, params: params, summary: summary, bestLine: bestLine, label: label, stepLabel: label, pdoRange: pdoRange, rangeText: rangeText,
           ufcsLevel: ufcsLevel, skipTag: skipTag, cautionText: cautionText, layout: layout, specLines: specLines, NAMES: NAMES,
           OEM_LEVELS: OEM_LEVELS, oemWatts: oemWatts, oemLabel: oemLabel, oemClaim: oemClaim, voocLevels: voocLevels, stepMw: stepMw,
           oemChip: oemChip, tallyOf: tallyOf, tallyText: tallyText };
})();
if (typeof module !== "undefined" && module.exports) module.exports = CtGrid;
