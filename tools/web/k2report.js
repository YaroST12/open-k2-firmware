// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// K2Report: the one report renderer of the dashboard (tools/web/k2.html) and the results page (docs/site/r/), so a PD Spec run,
// a charger card, the offers, a compare and the browser history read the same in both. Strings in, HTML strings out, no DOM:
// every value from a record, a reply, a paste or a rename goes through esc(). The look is tools/web/k2report.css over the kit's
// tokens (k2kit.css). Information tiers: tier "qr" draws what a QR record carries, tier "full" everything the K2 sends.
// Embedded into k2.html by tools/web/sync_proto.py, served beside /r/ by make site; keep it free of a literal script-close tag
// and of template literals (tools/embed_web.py minify tracks backticks per line).
//
//   specReportHtml(d, o)   PD Spec: tally, verdict band, facts, 7 groups of checks with the one-line why, transitions, passes, timers
//   cardReportHtml(card, o)  a charger card: tally, facts, groups, ranges, sweep error graphs, Deep spec, steps, lists
//   offersHtml(o)          every PDO decoded with its flags and raw word, the caps rules per revision, the PDP basis
//   compareHtml(a, b, o) / compareChecks(a, b)   two PD Spec runs check by check (changed: > 5 % of the pass window)
//   historyHtml(model, o) / chargersOf(entries)  the saved runs by charger fingerprint, two picks for compare
//   viewHtml(view)         any other QR record (cable, offers, identity, boot, text) from records.js's view model
//   chartSvg(o) / errBandSvg(graph, w, h)        a VBUS curve with band and markers; a sweep error band
//   pdoDecode(word, i) / fingerprint(words, rev) / rdoDerived(step) / shareText(text) / linkFor(text, base)
var K2Report = (function () {
  var K = typeof K2Kit !== "undefined" ? K2Kit : require("./k2kit.js");
  function P() { return typeof K2Proto !== "undefined" ? K2Proto : require("./k2proto.js"); }

  function esc(s) {
    return String(s === undefined || s === null ? "" : s).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;").replace(/'/g, "&#39;");
  }
  function trim2(x) { return x.toFixed(2).replace(/\.?0+$/, ""); }
  function fv(mv) { return trim2(mv / 1000) + "V"; }
  function fa(ma) { return trim2(ma / 1000) + "A"; }
  function hex8(w) { var s = (w >>> 0).toString(16).toUpperCase(); return "00000000".slice(s.length) + s; }
  function dim(t) { return '<span class="k-dim">' + esc(t) + "</span>"; }
  function unit(k, v, u) { return K.unitHtml(k, v, u); }

  // ---- primitives (kit classes where the kit has the part, r- classes for the report's own) --------------------------------------
  function bx(cls, html) { return '<div class="r-bx ' + cls + '">' + html + "</div>"; }
  var VWORD = { pass: "PASS", fail: "FAIL", skip: "SKIP", unverified: "NOTE", pending: "...", none: "n/a", partial: "PART", running: "RUN", stopped: "STOP" };
  function vcell(v, text) {
    v = VWORD[v] ? v : "none";
    return '<div class="k-vc k-' + v + ' r-vs"><span class="k-vl">' + esc(text || VWORD[v]) + "</span></div>";
  }
  function sec(left, right, inner, cls) { return K.secHtml(left, right, inner, cls); }
  function kv(rows, cls) { return '<div class="r-kv' + (cls ? " " + cls : "") + '">' + K.kvHtml(rows.map(function (r) { return { label: r[0], html: r[1] }; })) + "</div>"; }
  function hint(t) { return '<div class="k-hint">' + esc(t) + "</div>"; }
  function hintWrap(t) { return '<div class="r-hw">' + esc(t) + "</div>"; }   // a hint that may be long: it wraps
  function idb(a, b) { return '<div class="r-idw">' + K.idBlockHtml(a, b) + "</div>"; }
  // unit ("step", "check", "group"): named in the pass count, "47 steps pass".
  function units(n, u) { return n + " " + u + (n === 1 ? "" : "s"); }
  function tally(t, note, unit) {
    var c = [{ tone: "pass", n: t.pass || 0, word: "pass" }, { tone: "fail", n: t.fail || 0, word: "fail" }, { tone: "skip", n: t.skip || 0, word: "skip" }];
    if (note) c.push({ tone: t.unverified ? "note" : "plain", n: t.unverified || 0, word: "note" });
    return K.tallyHtml(c) + (unit ? hintWrap(countsText(t, unit, note)) : "");
  }
  // The counts in words with their unit (the cells are too narrow for it): "47 steps pass, 1 caution, 0 fail, 12 skipped".
  function countsText(t, unit, note) {
    return [units(t.pass || 0, unit) + " pass"].concat(t.caution ? [t.caution + " caution"] : [], [(t.fail || 0) + " fail", (t.skip || 0) + " skipped"],
      note && t.unverified ? [units(t.unverified, "note")] : []).join(", ");
  }
  function vband(tone, word, text) {
    return '<div class="r-vb r-' + tone + '"><i class="r-tri"></i><b>' + esc(word) + "</b><span>" + esc(text) + "</span></div>";
  }
  function alertb(tone, word, lines) {
    return '<div class="r-al r-' + tone + '"><div class="r-al-h"><i class="r-tri"></i>' + esc(word) + "</div>" +
      (lines || []).map(function (l) { return '<div class="r-al-l">' + esc(l) + "</div>"; }).join("") + "</div>";
  }
  // A table: heads are plain text, cells are HTML the caller built (escaped values, kit markup). same[i] greys row i (compare).
  function tbl(cls, heads, rows, same) {
    return '<div class="r-tb ' + cls + '" role="table">' + heads.map(function (h) { return '<div class="r-th" role="columnheader">' + esc(h) + "</div>"; }).join("") +
      rows.map(function (r, j) {
        return r.map(function (c, i) { return '<div class="r-td' + (i ? "" : " r-t0") + (same && same[j] ? " r-same" : "") + '" role="cell">' + c + "</div>"; }).join("");
      }).join("") + "</div>";
  }
  function acts(list) {
    return '<div class="k-acts" style="--k-n:' + list.length + '">' + list.map(function (a) { return K.actionCellHtml(a); }).join("") + "</div>";
  }
  function g2(n, a, b, cls) { return '<div class="' + (n ? "k-stk" : cls || "r-g2") + '"><div class="k-stk">' + a + '</div><div class="k-stk">' + b + "</div></div>"; }

  // ---- PD Spec ---------------------------------------------------------------------------------------------------------------------
  // The one-line why of each check by its key (docs/features/PD_SPEC_CHECK.md "Keys and ids"), from the limits table there; at most 52
  // characters so a 420 px row holds it.
  var WHY = {
    C10: "PDOs in the order R3.2 6.4.1.1 sets",
    C20: "Every fixed V the PDP needs, at its current",
    C30: "AVS beside 15 V fixed, currents match",
    C40: "PPS range and current the PDP allows",
    C50: "EPR keeps 20 V 5 A and AVS PDP matches",
    C60: "No offer over a 3 A cable, EPR refused on it",
    T10: "Accept within 15 ms + 2 ms on the wire",
    T20: "PS_RDY within 325 ms (SPR), 760 ms (EPR)",
    T30: "VBUS still for 25 ms after the Accept",
    T40: "Up-step inside +-5 % within 310 ms (SPR)",
    T50: "Down-step inside +-5 % within 310 / 735 ms",
    T60: "5 V straight to an APDO: Accept, PS_RDY, level",
    T70: "APDO to APDO, no 5 V between: Accept, PS_RDY",
    F10: "Settled fixed level inside nominal +-5 %",
    F20: "Peak or dip inside +-5 % plus 0.5 V",
    F30: "Going up: PS_RDY over the new level - 5 %",
    F40: "Going down: PS_RDY under the new level + 5 %",
    P10: "Each PPS level within the request +-5 %",
    P15: "Line fit of a pass: gain 2 %, offset 150 mV max",
    P35: "Each 20 mV step moves 0 to 40 mV",
    P45: "Up pass reaches the top less one step",
    P65: "PS_RDY with VBUS within 5 % of its level",
    P20: "Each PPS level holds still: spread 50 mV at most",
    P25: "No level 30 mV off its neighbours (inferred)",
    P30: "Each PPS move goes the way asked (8 mV slack)",
    P40: "Level keeps up: no fold, no track break",
    P50: "In band 25 ms (small step), 275 ms (large)",
    P55: "Same request from above and below: 40 mV apart",
    P60: "PS_RDY in 325 ms (small step), 275 ms (large) + 2 ms",
    P61: "Small-step PS_RDY within 25 ms + 2 ms (note only)",
    P70: "20 mV steps settle in 25 ms (below meter LSB)",
    P80: "Peak or dip inside +-5 % plus 100 mV",
    P90: "Once in band, out for 150 ms at most",
    A10: "Each AVS level within the request +-5 %",
    A15: "Line fit of a pass: gain 2 %, offset 150 mV max",
    A35: "Each 100 mV step moves 50 to 150 mV",
    A45: "Up pass reaches the top less one step",
    A65: "PS_RDY with VBUS within 5 % of its level",
    A20: "Each AVS level holds still: spread 250 mV at most",
    A25: "No level 30 mV off its neighbours (inferred)",
    A30: "Each AVS move goes the way asked (8 mV slack)",
    A40: "Level keeps up: no fold, no track break",
    A50: "In band 50 ms (small step), 325 ms (large)",
    A55: "Same request from above and below: 200 mV apart",
    A60: "PS_RDY within the band limit + 2 ms",
    A80: "Peak or dip inside +-5 % plus 500 mV",
    A90: "Once in band, out for 5 ms at most",
    E10: "Each EPR AVS level within +-5 %",
    E15: "Line fit of a pass: gain 2 %, offset 150 mV max",
    E35: "Each 100 mV step moves 50 to 150 mV",
    E45: "Up pass reaches the top less one step",
    E65: "PS_RDY with VBUS within 5 % of its level",
    E20: "Each EPR AVS level holds still: 250 mV spread max",
    E25: "No level 30 mV off its neighbours (inferred)",
    E30: "Each EPR AVS move goes the way asked",
    E40: "Level keeps up: no fold, no track break",
    E50: "EPR AVS in band within its limit",
    E55: "Same request from above and below: 200 mV apart",
    E60: "PS_RDY within the band limit + 2 ms",
    E80: "Peak or dip inside +-5 % plus 500 mV",
    E90: "Once in band, out for 5 ms at most",
    R10: "No Hard Reset from the source unless due",
    R20: "After Hard Reset VBUS under 0.8 V in 685 ms",
    R30: "VBUS stays off 660-1000 ms",
    R40: "VBUS back at 5 V within 275 ms",
    R50: "First caps within 250 ms of 5 V",
    R60: "Rd gone: VBUS under 0.8 V within 670 ms",
    R70: "Rd back: VBUS at 5 V in debounce + discharge",
    R80: "First caps within 250 ms of the re-attach",
    K10: "No PPS Request: Hard Reset after 12-15 s",
    K20: "No EPR_KeepAlive: Hard Reset after 0.75-1 s",
    X10: "PPS_Status: no fault bits, V within +-3 %",
    X20: "PPS_Status within 15 ms + 2 ms on the wire"
  };
  function shown(c) { return c.verdict !== "skip" && c.verdict !== "pending" && c.n > 0; }
  // P60 judges a small PPS step as the USB-IF source test does (325 ms); P61 keeps the spec figure (25 ms) as a note. A record without the
  // P61 cell judged P60 at 25 ms + 2 ms on a small step: a fail there says so.
  var RDY_NOTE = "The USB PD spec figure is 25 ms (4.5.2.1). The USB-IF source test allows 325 ms.";
  var RDY_NOTE_OLD = "This run judged small steps at the USB PD spec figure, 25 ms + 2 ms. The USB-IF source test allows 325 ms.";
  function rdyNote(d) {
    var by = {};
    (d.checks || []).forEach(function (c) { by[c.key] = c; });
    var c = by.pps_ps_rdy, s = by.pps_rdy_spec;
    if (!c) return;
    if (s && s.verdict !== "pending") c.why_note = s.verdict === "unverified" ? RDY_NOTE : null;   // an older record reads P61 pending
    else {
      c.why = "PS_RDY within the band limit + 2 ms";
      c.why_note = shown(c) && c.fails ? RDY_NOTE_OLD : null;
    }
  }
  function whyOf(c) { return c.why || WHY[P().pdSpecRef(c.key)] || ""; }
  // Web names where the K2's short label was cut to fit its row.
  var WLABEL = { pps_status_time: "PPS_Status time", pps_rdy_spec: "PPS PS_RDY 25 ms" };
  // The checks' words for a blob decode (the QR decode, pdspec.js, already carries them): text, limit_text, at_text.
  function withWords(d) {
    var p = P(), keys = p.PDSPEC_CHECKS.map(function (c) { return c.key; });
    (d.checks || []).forEach(function (c) {
      if (c.text !== undefined) return;
      var s = shown(c);
      c.text = s ? (c.marginal ? "marginal " : "") + p.pdSpecCellText(c.key, c.unit, c.worst, c.b, p.pdSpecCellLo(c)) : "-";
      c.limit_text = s ? p.pdSpecLimit(c) : null;
      c.at_text = s ? p.pdSpecAt(c, keys.indexOf(c.key), d.version, d.passes) : null;
    });
    rdyNote(d);
    return d;
  }
  // The checks by key family (k2proto PDSPEC_KEY_FAMILIES), each family in key order: the display order.
  function groupsOf(d) {
    var p = P(), by = {}, fam = {};
    (d.checks || []).forEach(function (c) { by[c.key] = c; });
    p.PDSPEC_CHECKS.forEach(function (x) { fam[x.key] = x.fam; });
    return p.PDSPEC_KEY_FAMILIES.split("").map(function (f) {
      return { g: p.PDSPEC_KEY_FAMILY_NAMES[f], fam: f, cs: p.PDSPEC_BY_KEY.filter(function (k) { return fam[k] === f && by[k]; }).map(function (k) { return by[k]; }) };
    }).filter(function (x) { return x.cs.length; });
  }
  // A check's name with its key in front ("T10 Accept").
  function ckName(c) { return '<span class="r-key">' + esc(P().pdSpecRef(c.key)) + "</span> " + esc(WLABEL[c.key] || c.label); }

  // ---- the result matrix (a version 7 record: d.matrix {kinds, rows}) -------------------------------------------------------------
  var MX_KIND = { fixed: "Fixed", pps: "PPS", avs: "AVS" }, MX_MARK = { pass: "\u2713", fail: "\u2715", skip: "\u2013", na: "", unverified: "i" };
  // The columns a matrix shows: the PDOs with a kind, then the run column (the checks not tied to a PDO).
  function mxCols(mx) {
    var cols = [];
    mx.kinds.forEach(function (k, i) { if (k !== "none") cols.push(i); });
    return cols;
  }
  function mxKindHead(mx, col) { return mx.kinds[col] === "avs" && col >= 7 ? "EPR AVS" : MX_KIND[mx.kinds[col]]; }
  // The cell of check c at column col (-1 = the run column): from the record's row; a check measured nowhere (skip, pending) reads
  // its own verdict in the columns it takes; null = the check takes no cell there.
  function mxCell(d, c, col) {
    var p = P(), def = p.PDSPEC_CHECKS.filter(function (x) { return x.key === c.key; })[0], mx = d.matrix;
    if (!def) return null;
    if (col < 0) return def.cols ? null : c.verdict === "pending" ? "na" : c.verdict;
    if (!def.cols || !p.pdSpecMatrixTakes(def, ["none", "fixed", "pps", "avs"].indexOf(mx.kinds[col]), col)) return null;
    var row = mx.rows[c.key];
    if (row) return row[col] || "na";
    return c.verdict === "skip" ? "skip" : "na";
  }
  // The column the run's worst value came from (the transition's target PDO, the programmable move's APDO), -1 when not known.
  function worstCol(c) {
    var def = P().PDSPEC_CHECKS.filter(function (x) { return x.key === c.key; })[0];
    if (!def || !def.cols || !shown(c)) return -1;
    if ((def.fam === "T" || def.fam === "F") && c.b > 0 && c.b < 16) return c.b - 1;   // "PDO a to b"
    return (c.a & 15) ? (c.a & 15) - 1 : -1;
  }
  function mxTd(cell, key, col, foc, extra) {
    if (cell === null) return '<div class="r-mxc r-mx-none"></div>';
    var cls = "r-mxc r-mx-" + cell + (foc ? " r-mx-foc" : "") + (extra ? " " + extra.cls : "");
    return '<div class="' + cls + '" data-mx="' + esc(key + ":" + col) + '" tabindex="0" title="' + esc(P().pdSpecRef(key) + " " + (col < 0 ? "run" : "PDO " + (col + 1)) + ": " + (cell === "na" ? "n/a" : cell) + (extra ? extra.title : "")) +
      '">' + esc(MX_MARK[cell] || "") + "</div>";
  }
  // ---- the probe lists (d.probe_lists: the toggle map's windows and P55's up/down spans, each capped with a count past the caps) ----
  function probeListsHtml(pl) {
    var v = function (mv) { return (mv / 1000).toFixed(2); }, rows = [];
    pl.toggles.forEach(function (x) {
      rows.push(["APDO " + x.apdo + " " + v(x.lo_mv) + "-" + v(x.hi_mv) + " V",
                 esc(x.phase + ", " + x.size_mv + " mV at " + v(x.at_mv) + " V, off in " + x.seen + " of " + x.looks + " looks")]);
    });
    if (pl.toggles_more) rows.push(["Toggles", esc("+" + pl.toggles_more + " more")]);
    pl.updown.forEach(function (x) {
      rows.push(["APDO " + x.apdo + " " + v(x.lo_mv) + "-" + v(x.hi_mv) + " V",
                 esc((x.worst_mv < 0 ? "up" : "down") + " leg " + Math.abs(x.worst_mv) + " mV high, " + units(x.n, "level"))]);
    });
    if (pl.updown_more) rows.push(["Up/down", esc("+" + pl.updown_more + " more")]);
    return sec("Toggles and up/down", units(pl.toggles.length + pl.toggles_more, "toggle") + ", " + units(pl.updown.length + pl.updown_more, "span"), kv(rows));
  }
  // The matrix at the top of a run: rows by key, a column per PDO the list offered plus the run column; a cell opens its check.
  // cmp: the other run's decode (compare): a cell that differs is marked, its title says what it was.
  function matrixHtml(d, n, focus, focusCol, cmp) {
    var mx = d.matrix, cols = mxCols(mx), all = cols.concat([-1]);
    var head = '<div class="r-mxh"></div>' + all.map(function (col) {
      return '<div class="r-mxh">' + (col < 0 ? "Run" : esc(String(col + 1)) + '<span class="r-mxk">' + esc(mxKindHead(mx, col)) + "</span>") + "</div>";
    }).join("");
    var byB = {};
    if (cmp) (cmp.checks || []).forEach(function (c) { byB[c.key] = c; });
    var changed = 0, rows = groupsOf(d).map(function (gr) {
      return gr.cs.filter(function (c) {   // a check no column of this list takes (AVS on a list without an SPR AVS APDO): no row
        return all.some(function (col) { return mxCell(d, c, col) !== null; });
      }).map(function (c) {
        return '<div class="r-mxl"><span class="r-key">' + esc(P().pdSpecRef(c.key)) + '</span><span class="r-mxt">' + esc(WLABEL[c.key] || c.label) + "</span></div>" + all.map(function (col) {
          var cell = mxCell(d, c, col), extra = null;
          if (cmp && cell !== null) {
            var b = byB[c.key], other = !b ? "na" : col < 0 ? mxCell(cmp, b, -1) : cmp.matrix ? mxCell(cmp, b, col) : null;   // B without a matrix: its run column only
            if (other !== null && other !== cell) { extra = { cls: "r-mx-chg", title: "; B: " + (other === "na" ? "n/a" : other) }; changed++; }
          }
          return mxTd(cell, c.key, col, c.key === focus && col === focusCol, extra);
        }).join("");
      }).join("");
    }).join("");
    var sub = cols.length + " PDOs" + (cmp ? ", " + changed + (changed === 1 ? " cell" : " cells") + " changed" : "");
    return { html: sec("Result matrix", sub, '<div class="r-mx' + (n ? " r-mxn" : "") + '" style="--r-mx-n:' + all.length + '">' + head + rows + "</div>" +
      hintWrap(cmp ? "A against B: a marked cell differs in run B" : "Click a cell for the check's worst value, limit and fails")), changed: changed };
  }
  // The focused cell's words: its column's verdict, then the run's worst (here or at another PDO), limit and fails.
  function mxOpen(d, c, col) {
    var cell = mxCell(d, c, col), rows = [];
    if (cell === null) return "";
    rows.push([col < 0 ? "Run" : "PDO " + (col + 1) + " " + mxKindHead(d.matrix, col), esc(cell === "na" ? "not applicable" : VWORD[cell] || cell)]);
    if (shown(c)) {
      var wc = worstCol(c);
      rows.push(["Worst" + (col >= 0 ? (wc === col ? " (here)" : wc >= 0 ? " (PDO " + (wc + 1) + ")" : " (the run)") : ""), esc(c.text)],
                ["Limit", esc(c.limit_text || "")], ["Fails", ckN(c) + (col >= 0 ? dim("  all levels") : "")]);
    }
    return kv(rows);
  }
  function gSum(cs) {
    var n = function (v) { return cs.filter(function (c) { return c.verdict === v; }).length; };
    var t = [];
    if (n("fail")) t.push(n("fail") + " fail");
    t.push(n("pass") + " pass");
    if (n("skip")) t.push(n("skip") + " skip");
    if (n("unverified")) t.push(n("unverified") + " note");
    return t.join(", ");
  }

  function ckMeas(c) { return shown(c) ? esc(c.text) : dim(c.verdict === "skip" ? c.skip || "skipped" : "not run"); }
  function ckN(c) { return shown(c) ? (c.fails ? esc(c.n) + ' / <span class="k-u-err">' + esc(c.fails) + "</span>" : esc(c.n)) : ""; }
  function ckRow(c, n, open) {
    var foc = open !== undefined;
    return '<div class="r-ck' + (foc ? " r-foc" : "") + '" data-ck="' + esc(c.key) + '" tabindex="0">' + '<div class="r-lead">' + vcell(c.verdict) + "</div>" +
      bx("r-nm", ckName(c)) + bx("r-ms", ckMeas(c)) + (n ? "" : bx("r-wn", shown(c) ? esc(c.limit_text) : "") + bx("r-at", shown(c) ? esc(c.at_text) : "") +
      bx("r-nn", ckN(c)) + bx("r-why", esc(whyOf(c)) + (c.why_note ? '<span class="r-whyn">' + esc(c.why_note) + "</span>" : ""))) + (foc ? '<div class="r-open">' + open + "</div>" : "") + "</div>";
  }
  function ckHead(n) {
    return n ? "" : '<div class="r-ck r-hd">' + bx("r-lead", "") + bx("r-nm", "check") + bx("r-ms", "measured, worst") + bx("r-wn", "pass window") +
      bx("r-at", "where") + bx("r-nn", "n / fails") + "</div>";
  }
  // The focused check opened: its window, place and count (narrow), the why, and its curve or the reason there is none.
  function ckOpen(c, n, curve) {
    var rows = [];
    if (n && shown(c)) rows.push(["Window", esc(c.limit_text)], ["Where", esc(c.at_text)], ["n / fails", ckN(c)]);
    var out = (rows.length ? kv(rows) : "") + (n ? hint(whyOf(c)) : "") + (n && c.why_note ? hintWrap(c.why_note) : "");
    if (curve === undefined) return out;
    return out + (curve ? '<div class="r-gfx">' + curve + "</div>" : hint("No curve. The web was not attached to this step"));
  }
  function elapsed(s) { return Math.floor(s / 60) + " min " + (s % 60) + " s"; }
  // A merged view (k2proto pdSpecMerge): one row per source list the START judged, and the change that ended it.
  function listsHtml(d, n) {
    var text = function (w) {
      if (!w) return dim("not recorded");
      var out = [];
      for (var i = 0; i < w.length; i++) { var x = w[i] >>> 0; if (x) { var p = pdoDecode(x, i); out.push(p.v + " " + p.a); } }
      return esc(out.join(", ") || "empty");
    };
    var rows = d.lists.map(function (l) {
      var pts = l.score === null ? "-" : l.score;
      if (l.same) return n ? [esc(l.n), dim("same list as an earlier presentation's"), esc(l.fail + " fail")] : [esc(l.n), dim("same list as an earlier presentation's"), esc(pts), esc(l.fail), esc(l.stop), esc(l.cable || "")];
      var ch = l.why ? esc(l.why + (l.pos ? " at PDO " + l.pos : "") + " after " + l.at_s + " s, " + (l.act !== "none" ? "after the K2's " + l.act : "by itself")) : dim("end");
      var pres = d.lists.some(function (x) { return x.pass; }) ? " (" + (l.cable || "presentation " + (l.pass + 1)) + ")" : "";
      return n ? [esc(l.n), text(l.words), esc(l.fail + " fail")] : [esc(l.n), text(l.words) + esc(pres), esc(pts), esc(l.fail), esc(l.stop), ch];
    });
    return sec("Source lists", d.lists.length + " judged, checks merged", tbl(n ? "r-ccn" : "r-ccw", n ? ["list", "offers", "result"] : ["list", "offers", "score", "fails", "run", "change"], rows));
  }
  function capsChange(cc, n) {
    var rows = [];
    for (var i = 0; i < 7; i++) {
      var a = cc.old[i] >>> 0, b = cc["new"][i] >>> 0;
      if (!a && !b) continue;
      if (n && a === b) continue;
      var pa = a ? pdoDecode(a, i) : null, pb = b ? pdoDecode(b, i) : null;
      var r = [esc(i + 1), pa ? esc(pa.v + " " + pa.a) : dim("none"), pb ? esc(pb.v + " " + pb.a) : '<span class="k-u-cau">removed</span>'];
      if (!n) r.push(a !== b ? '<span class="r-pill">CHANGED</span>' : dim("same"), esc(hex8(a)), esc(hex8(b)));
      rows.push(r);
    }
    return sec("List change", "PDO " + cc.pos + ", " + cc.why, tbl(n ? "r-ccn" : "r-ccw", ["PDO", "before", "after"].concat(n ? [] : ["change", "raw before", "raw after"]), rows));
  }
  function trTable(ts, n, thumbs) {
    var hd = n ? ["step", "accept", "PS_RDY", "final"] : ["step", "accept", "start", "in band", "PS_RDY", "PS_RDY at", "peak", "final", "curve"];
    var ms = function (v) { return v === null || v === undefined ? dim("n/a") : esc(v + " ms"); };
    var vv = function (v) { return v === null || v === undefined ? dim("n/a") : esc(fv(v)); };
    return tbl(n ? "r-trn" : "r-trw", hd, ts.map(function (t, i) {
      var st = esc("PDO " + t.from + " to " + t.to);
      if (n) return [st, ms(t.accept_ms), ms(t.psrdy_ms), vv(t.final_mv)];
      var th = thumbs && thumbs[i];
      return [st, ms(t.accept_ms), ms(t.start_ms), ms(t.band_ms), ms(t.psrdy_ms), vv(t.psrdy_mv), vv(t.peak_mv), vv(t.final_mv), th ? th : dim("none")];
    }));
  }
  function passTable(ps, n, thumbs) {
    var hd = n ? ["APDO pass", "steps", "worst err"] : ["APDO pass", "range", "steps", "in band", "PS_RDY", "worst err", "min move", "status", "fails"].concat(thumbs ? ["curve"] : []);
    var na = function (v, u) { return v === null || v === undefined ? dim("n/a") : esc(v + u); };
    return tbl(n ? "r-psn" : "r-psw" + (thumbs ? " r-pst" : ""), hd, ps.map(function (p, i) {
      var nm = esc("APDO " + p.pos + " " + String(p.kind).toUpperCase() + " " + p.step);
      var f = 0;
      Object.keys(p.fails || {}).forEach(function (k) { f += p.fails[k]; });
      if (n) return [nm, esc(p.steps), esc(p.worst_err_mv + " mV")];
      var row = [nm, esc(fv(p.lo_mv) + "-" + fv(p.hi_mv)), esc(p.steps), na(p.band_ms, " ms"), na(p.psrdy_ms, " ms"), esc(p.worst_err_mv + " mV"),
        na(p.min_delta_mv, " mV"), p.status_text ? esc(p.status_text) : dim("n/a"), f ? '<span class="k-u-err">' + f + "</span>" : "0"];
      return thumbs ? row.concat([thumbs[i] || dim("none")]) : row;
    }));
  }
  function timersKv(t) {
    var ms = function (v) { return v === null || v === undefined ? dim("n/a") : esc(v + " ms"); };
    return kv([["HR from", t.hr_from_mv ? esc(fv(t.hr_from_mv)) : dim("n/a")], ["HR to 0 V", ms(t.hr_off_ms)], ["HR off time", ms(t.hr_dark_ms)],
      ["HR back on", ms(t.hr_on_ms)], ["HR caps", ms(t.hr_caps_ms)], ["Detach from", t.det_from_mv ? esc(fv(t.det_from_mv)) : dim("n/a")],
      ["Detach to 0 V", ms(t.det_off_ms)], ["Back after", ms(t.det_back_ms)],
      ["PPS timeout", t.pps_ka_ms === null || t.pps_ka_ms === undefined ? dim("n/a") : esc((t.pps_ka_ms / 1000).toFixed(1) + " s")],
      ["EPR timeout", ms(t.epr_ka_ms)], ["Poll gap max", ms(t.poll_gap_ms)]].concat(stallRows(t)));
  }
  // The K2's own stall (a main loop held 10 ms or more, host traffic reading the store) and the timings it left unjudged: a caution.
  function stallRows(t) {
    if (!(t.k2_stall_ms >= 10) && !t.suspect) return [];
    var warn = function (v) { return '<span class="k-u-err">' + esc(v) + "</span>"; };
    var names = P().STAGE_NAMES || [], stage = names[t.k2_stall_stage] || "stage " + t.k2_stall_stage;
    return [["K2 loop stalled", warn(t.k2_stall_ms + " ms in " + stage + (stage === "remote" ? ": host traffic during the run?" : ""))],
      ["Read late, not judged", t.suspect ? warn(t.suspect + " timings") : esc("none")]];
  }
  // d: a decodePdSpecBlob (tier full) or a pdspec.js record decode (tier qr). o: {tier, narrow, focus, curve (html | null), thumbs
  // (per transition), passThumbs (per pass), curves ([{title, html}]: the step curves the web read), charger (name), when, actions}.
  // A run the web watched passes curve; null says the web was not attached.
  function specReportHtml(d, o) {
    o = o || {};
    withWords(d);
    var n = !!o.narrow, qr = o.tier === "qr", t = d.tally || {}, m = d.meta || {};
    var stopped = (d.caps_change && !d.caps_change.cont) || (d.end && d.end !== "done") || (d.stop && d.stop !== "done" && d.stop !== "running" && d.state === "stopped");
    var groups = groupsOf(d), focus = o.focus;
    if (!focus) groups.forEach(function (gr) { gr.cs.forEach(function (c) { if (!focus && c.verdict === "fail") focus = c.key; }); });
    var out = qr ? idb("PD Spec run", "from a K2 QR, record v" + d.version + ", " + (d.checks || []).length + " cells") : "";
    var facts = kv((o.inList ? [] : [["Charger", o.charger ? esc(o.charger) : dim(qr ? "not in the QR" : "not known")]]).concat([["Revision", m.revision_text ? esc("PD " + m.revision_text) : dim("n/a")],
      ["Cable", m.cable_text ? esc(m.cable_text) : dim("n/a")], ["Families", m.families_text ? esc(m.families_text) : dim("n/a")]]).concat(o.provenance ? provenanceRows(d, o.provenanceFallback) : []));   // in a charger's list the heading names it
    var band = d.caps_change && d.caps_change.cont ? alertb("caution", "LIST CHANGED", ["The source's list changed at " + (d.caps_change.at_ms / 1000).toFixed(1) + " s" + (d.segment && d.segment.act !== "none" ? ", after the K2's " + d.segment.act + (d.segment.act_pos ? " of PDO " + d.segment.act_pos : "") : ", by itself") + "; the run went on in the next record"])
      : d.caps_change ? alertb("caution", "STOPPED", [d.caps_change.why === "list keeps changing" ? "The source's list keeps changing (at " + (d.caps_change.at_ms / 1000).toFixed(1) + " s)" : "Source list changed at " + (d.caps_change.at_ms / 1000).toFixed(1) + " s"])
      : stopped && d.end ? alertb("caution", "STOPPED", [d.end + (d.why ? ": " + d.why : "")])
      : t.fail ? vband("fail", "FAIL", t.fail + (t.fail === 1 ? " check failed" : " checks failed") + (t.unverified ? ", " + t.unverified + " note" : ""))
      : vband("pass", "PASS", (t.unverified ? t.unverified + " note, " : "") + "no check failed");
    var left = tally(t, true, "check") + band;
    // the revision claim (k2proto pdSpecClaimSum): the rules of the revision the source claims, and the ones before it, it missed
    if (d.claim) left += vband(d.claim.verdict, d.claim.verdict === "fail" ? "FAIL" : "PASS", "claims R" + (d.claim.code >> 4) + "." + (d.claim.code & 15)) + hintWrap(d.claim.text);
    if (!qr) left += kv([["Run", esc((d.stop || "done") + (d.elapsed_s !== undefined ? ", " + elapsed(d.elapsed_s) : ""))], ["Score", esc(d.score === null ? "not known" : d.score + " (0 is ideal)")]].concat(
      o.when ? [["Saved", esc(o.when)]] : []));
    out += g2(n, left, facts);
    if (d.lists) out += listsHtml(d, n);
    else if (d.caps_change) out += capsChange(d.caps_change, n);
    if (d.matrix) out += matrixHtml(d, n, focus, o.focusCol).html;
    if (d.probe_lists) out += probeListsHtml(d.probe_lists);
    groups.forEach(function (gr) {
      out += sec(gr.g, gSum(gr.cs), ckHead(n) + gr.cs.map(function (c) {
        var open = c.key === focus ? (d.matrix && o.focusCol !== undefined ? mxOpen(d, c, o.focusCol) : "") + ckOpen(c, n, qr ? undefined : o.curve) : undefined;
        return ckRow(c, n, open);
      }).join(""));
    });
    if (qr) return out + hint("The dashboard has curves and step tables");
    if (d.transitions && d.transitions.length) out += sec("Transitions", d.transitions.length + " fixed steps", trTable(d.transitions, n, o.thumbs));
    if (d.passes && d.passes.length) out += sec("Programmable passes", d.passes.length + " passes", passTable(d.passes, n, n ? null : o.passThumbs));
    if (o.curves && o.curves.length) out += curvesHtml(o.curves, n);
    if (d.timers) out += sec("Hard Reset and detach", "timers", timersKv(d.timers));
    if (o.actions) out += acts(o.actions);
    return out;
  }

  // Step curves read live from the K2 ([{title, sub, html}]): one chart each, two to a row on a wide page.
  function curvesHtml(cs, n) {
    return sec("Step curves", cs.length + " captured", '<div class="' + (n ? "k-stk" : "r-g2") + '">' + cs.map(function (c) {
      return '<div class="k-stk">' + hint(c.title + (c.sub ? "  " + c.sub : "")) + '<div class="r-gfx">' + c.html + "</div></div>";
    }).join("") + "</div>");
  }

  // ---- charts (SVG strings; every label sits in its own lane so labels never meet) -------------------------------------------------
  var MK = { req: ["Request", "var(--k-dim)"], acc: ["Accept", "var(--k-focus)"], rdy: ["PS_RDY", "var(--k-ok)"], trg: ["Trigger", "var(--k-caution)"] };
  // o: {w, h, t0, t1, y0, y1, s: [[t_ms, mv]...], cmp?: same (dashed, run B), band?: [lo_mv, hi_mv], set?: mv, marks?: [[t_ms, req|acc|rdy|trg]],
  //     thumb?: true (no lanes, no text), yl?: [mv], xt?: [ms], label}
  function chartSvg(o) {
    var W = o.w, H = o.h || 210, th = !!o.thumb, Lm = th ? 2 : 60, Rm = th ? 2 : 10, T = th ? 4 : 68, B = th ? 4 : 22, pw = W - Lm - Rm, ph = H - T - B;
    var X = function (t) { return Lm + (t - o.t0) / Math.max(1e-9, o.t1 - o.t0) * pw; };
    var Y = function (v) { return T + ph - (v - o.y0) / Math.max(1e-9, o.y1 - o.y0) * ph; };
    var cl = function (v, a, b) { return Math.max(a, Math.min(b, v)); }, f = function (x) { return x.toFixed(1); }, p = [];
    if (o.band) {
      var y1 = cl(Y(o.band[1]), T, T + ph), y2 = cl(Y(o.band[0]), T, T + ph);
      p.push('<rect x="' + Lm + '" y="' + f(y1) + '" width="' + pw + '" height="' + f(Math.max(0, y2 - y1)) + '" fill="var(--k-volt-t)"/>');
      o.band.forEach(function (v) {
        if (v >= o.y0 && v <= o.y1) p.push('<line x1="' + Lm + '" x2="' + (Lm + pw) + '" y1="' + f(Y(v)) + '" y2="' + f(Y(v)) + '" stroke="var(--k-volt-l)" stroke-dasharray="5 4"/>');
      });
    }
    if (o.set !== undefined && o.set !== null) p.push('<line x1="' + Lm + '" x2="' + (Lm + pw) + '" y1="' + f(Y(o.set)) + '" y2="' + f(Y(o.set)) + '" stroke="var(--k-faint)" stroke-dasharray="2 3"/>');
    p.push('<line x1="' + Lm + '" x2="' + Lm + '" y1="' + T + '" y2="' + (T + ph) + '" stroke="var(--k-rule)"/><line x1="' + Lm + '" x2="' + (Lm + pw) + '" y1="' + (T + ph) + '" y2="' + (T + ph) + '" stroke="var(--k-rule)"/>');
    if (!th) {
      var yUsed = [];
      (o.yl || []).forEach(function (v) {
        var y = Y(v);
        if (y < T - 2 || y > T + ph + 2 || yUsed.some(function (u) { return Math.abs(u - y) < 14; })) return;
        yUsed.push(y);
        p.push('<text class="r-st" x="' + (Lm - 6) + '" y="' + f(y + 4) + '" text-anchor="end">' + esc((v / 1000).toFixed(2)) + "V</text>");
      });
      (o.xt || []).forEach(function (t, i, a) {
        p.push('<text class="r-st" x="' + f(X(t)) + '" y="' + (H - 6) + '" text-anchor="' + (i === 0 ? "start" : i === a.length - 1 ? "end" : "middle") + '">' + esc(t) + (i === a.length - 1 ? " ms" : "") + "</text>");
      });
    }
    var lane = { req: 14, acc: 29, rdy: 44, trg: 59 }, taken = {};   // a label that would run into the last one in its lane is left out (the line stays)
    (o.marks || []).forEach(function (m) {
      var x = X(m[0]), k = MK[m[1]];
      if (!k || x < Lm || x > Lm + pw) return;
      p.push('<line x1="' + f(x) + '" x2="' + f(x) + '" y1="' + (th ? T : lane[m[1]] + 3) + '" y2="' + (T + ph) + '" stroke="' + k[1] + '"/>');
      var txt = MK[m[1]] ? MK[m[1]][0] + " " + (+m[0]).toFixed(1) + " ms" : "", wd = txt.length * 7 + 8, right = x > Lm + pw - 150;
      var a0 = right ? x - wd : x, a1 = right ? x : x + wd, busy = (taken[m[1]] || []).some(function (r) { return a0 < r[1] && a1 > r[0]; });
      if (!th && !busy) {
        (taken[m[1]] = taken[m[1]] || []).push([a0, a1]);
        p.push('<text class="r-st" x="' + f(right ? x - 4 : x + 4) + '" y="' + lane[m[1]] + '" text-anchor="' + (right ? "end" : "start") + '" fill="' + k[1] + '">' + k[0] + " " + esc((+m[0]).toFixed(1)) + " ms</text>");
      }
    });
    var poly = function (s, st, dash) {
      return '<polyline points="' + s.filter(function (q) { return q[0] >= o.t0 && q[0] <= o.t1; }).map(function (q) { return f(X(q[0])) + "," + f(cl(Y(q[1]), T - 2, T + ph + 2)); }).join(" ") +
        '" fill="none" stroke="' + st + '" stroke-width="1.6"' + (dash ? ' stroke-dasharray="4 3"' : "") + "/>";
    };
    if (o.cmp) p.push(poly(o.cmp, "var(--k-dim)", true));
    if (o.s) p.push(poly(o.s, "var(--k-volt)"));
    var sz = W >= 300 ? "" : ' width="' + W + '" height="' + H + '"';
    return '<svg class="r-ch' + (th ? " r-th" : "") + '"' + sz + ' viewBox="0 0 ' + W + " " + H + '" preserveAspectRatio="xMinYMin meet" role="img" aria-label="' +
      esc(o.label || "VBUS curve") + '">' + p.join("") + "</svg>";
  }
  // A capture as {samples: [[t_ms, mv]], marks: [[t_ms, kind]]} around a step to set_mv; band = +-5 % (fixed) or the caller's.
  function curveSvg(cap, o) {
    o = o || {};
    var s = cap.samples || [], lo = Infinity, hi = -Infinity;
    s.forEach(function (q) { lo = Math.min(lo, q[1]); hi = Math.max(hi, q[1]); });
    if (!s.length) { lo = 0; hi = 5000; }
    var vMin = lo, vMax = hi, set = o.set_mv, band = o.band || (set ? [set * 0.95, set * 1.05] : null);
    if (band) { lo = Math.min(lo, band[0]); hi = Math.max(hi, band[1]); }
    var pad = (hi - lo) * 0.12 + 200, t0 = s.length ? s[0][0] : 0, t1 = s.length ? s[s.length - 1][0] : 400;
    if (t1 <= t0) t1 = t0 + 1;
    var span = t1 - t0, steps = [10, 20, 50, 100, 200, 500, 1000, 2000, 5000], step = 5000;
    for (var si = 0; si < steps.length; si++) { if (span / steps[si] <= 6) { step = steps[si]; break; } }
    var xt = [];
    for (var t = Math.ceil(Math.max(0, t0) / step) * step; t <= t1; t += step) xt.push(t);
    var yl = [];
    if (set) yl.push(set);
    if (s.length) { yl.push(Math.round(vMin / 500) * 500); yl.push(Math.round(vMax / 500) * 500); }
    return chartSvg({ w: o.w || 516, h: o.h || 236, t0: t0, t1: t1, y0: lo - pad, y1: hi + pad * 0.4, s: s, cmp: o.cmp, band: band, set: set,
      marks: cap.marks || [], thumb: o.thumb, yl: yl, xt: xt, label: o.label });
  }
  // A sweep's error band (card Deep block, K2Deep.plot geometry): mean, min..max band, dashed limit lines, labelled ends.
  function errBandSvg(gr, w, h) {
    var D = typeof K2Deep !== "undefined" ? K2Deep : require("../../docs/site/r/deep.js");
    var m = { l: 60, t: 8, r: 10, b: 22 }, pl = D.plot(gr.data, w, h, m, gr.limits), out = [];
    pl.lines.forEach(function (l) {
      out.push('<line x1="' + pl.x0 + '" x2="' + pl.x1 + '" y1="' + l.y + '" y2="' + l.y + '" stroke="var(--k-' + (l.cls === "ok" ? "ok" : "caution") + ')" stroke-dasharray="5 4" stroke-opacity=".7"/>');
      out.push('<text class="r-st" x="' + (m.l - 6) + '" y="' + (l.y + 4) + '" text-anchor="end">' + (l.mv > 0 ? "+" : "") + esc(l.mv) + "</text>");
    });
    out.push('<line x1="' + pl.x0 + '" x2="' + pl.x1 + '" y1="' + pl.y0 + '" y2="' + pl.y0 + '" stroke="var(--k-rule)"/>');
    out.push('<text class="r-st" x="' + (m.l - 6) + '" y="' + (pl.y0 + 4) + '" text-anchor="end">0</text>');
    pl.runs.forEach(function (r) {
      out.push('<path d="' + r.band + '" fill="var(--k-volt-t)"/>', '<path d="' + r.mean + '" fill="none" stroke="var(--k-volt)" stroke-width="1.6"/>');
    });
    out.push('<text class="r-st" x="' + pl.x0 + '" y="' + (h - 6) + '">' + esc(fv(pl.lo_mv)) + '</text><text class="r-st" x="' + pl.x1 + '" y="' + (h - 6) + '" text-anchor="end">' + esc(fv(pl.hi_mv)) + "</text>");
    return '<svg class="r-ch" viewBox="0 0 ' + w + " " + h + '" preserveAspectRatio="xMinYMin meet" role="img" aria-label="sweep error, mV">' + out.join("") + "</svg>";
  }

  // ---- offers: PDO decode, flags, caps rules ------------------------------------------------------------------------------------
  var FIXED_FLAGS = [[29, "Dual-role power"], [28, "USB suspend"], [27, "Unconstrained"], [26, "USB comms"], [25, "Dual-role data"], [24, "Unchunked ext"], [23, "EPR capable"]];
  function pdoDecode(w, i) {
    w = w >>> 0;
    var t = w >>> 30, f = [], o = { pos: i + 1, raw: w, flags: f };
    if (!w) { o.type = "Empty"; o.v = "-"; o.a = "-"; o.w = 0; return o; }   // an unused SPR slot before the EPR objects
    if (t === 0) {
      var mv = ((w >>> 10) & 0x3FF) * 50, ma = (w & 0x3FF) * 10, pk = (w >>> 20) & 3;
      if (i === 0) FIXED_FLAGS.forEach(function (b) { if (w & (1 << b[0])) f.push(b[1]); });
      if (pk) f.push("Peak " + pk);
      o.type = K.isEprPdo({ type: "fixed", max_mv: mv }) ? "EPR fixed" : "Fixed"; o.v = fv(mv); o.a = fa(ma); o.w = mv * ma / 1e6; o.max_mv = mv; o.min_mv = mv; o.max_ma = ma;
      return o;
    }
    if (t === 1) { o.type = "Battery"; o.min_mv = ((w >>> 10) & 0x3FF) * 50; o.max_mv = ((w >>> 20) & 0x3FF) * 50; o.v = fv(o.min_mv) + "-" + fv(o.max_mv); o.a = "-"; o.w = (w & 0x3FF) / 4; return o; }   // a power limit, no current: A column "-"
    if (t === 2) { o.type = "Variable"; o.min_mv = ((w >>> 10) & 0x3FF) * 50; o.max_mv = ((w >>> 20) & 0x3FF) * 50; o.max_ma = (w & 0x3FF) * 10; o.v = fv(o.min_mv) + "-" + fv(o.max_mv); o.a = fa(o.max_ma); o.w = o.max_mv * o.max_ma / 1e6; return o; }
    var sub = (w >>> 28) & 3;
    if (sub === 0) {
      o.type = "PPS"; o.max_mv = ((w >>> 17) & 0xFF) * 100; o.min_mv = ((w >>> 8) & 0xFF) * 100; o.max_ma = (w & 0x7F) * 50;
      if (w & (1 << 27)) f.push("Power limited");
      o.v = fv(o.min_mv) + "-" + fv(o.max_mv); o.a = fa(o.max_ma); o.w = o.max_mv * o.max_ma / 1e6; return o;
    }
    if (sub === 2) {
      var a15 = ((w >>> 10) & 0x3FF) * 10, a20 = (w & 0x3FF) * 10, pk2 = (w >>> 26) & 3;
      if (pk2) f.push("Peak " + pk2);
      o.type = "SPR AVS"; o.min_mv = 9000; o.max_mv = 20000; o.ma_15 = a15; o.ma_20 = a20; o.max_ma = a15; o.v = "9-20V"; o.a = fa(a15) + " / " + fa(a20); o.w = 20 * a20 / 1000; return o;
    }
    if (sub === 1) {
      var pk3 = (w >>> 26) & 3;
      if (pk3) f.push("Peak " + pk3);
      o.type = "EPR AVS"; o.max_mv = ((w >>> 17) & 0x1FF) * 100; o.min_mv = ((w >>> 8) & 0xFF) * 100; o.pdp = w & 0xFF; o.v = fv(o.min_mv) + "-" + fv(o.max_mv);
      o.a = o.max_mv ? fa(Math.floor(o.pdp * 1e5 / o.max_mv) * 10) : "-"; o.w = o.pdp; return o;   // the current the APDO allows: PDP / max V
    }
    o.type = "Reserved"; o.v = "-"; o.a = "-"; o.w = 0; return o;
  }
  // The charger's identity (report_card::fingerprint): FNV-1a over the raw PDO words, little endian, then the header spec revision
  // field. alt flips PDO 1's Dual-role data bit, which comes and goes between listings of one charger (the firmware's fp_alt).
  function fingerprint(words, rev, alt) {
    var h = 2166136261;
    var step = function (b) { h = Math.imul((h ^ b) >>> 0, 16777619) >>> 0; };
    (words || []).forEach(function (w, i) {
      w = w >>> 0;
      if (alt && i === 0) w = (w ^ (1 << 25)) >>> 0;
      for (var k = 0; k < 4; k++) step((w >>> (8 * k)) & 255);
    });
    step(rev & 255);
    return hex8(h || 1);
  }
  // The RDO the K2 sent for a PD step, as src/pd/pd_sink.cpp rdo_fixed / rdo_pps / rdo_avs build it; derived, so it is labelled so.
  function rdoDerived(s) {
    var b = (((s.pos & 15) << 28) | (3 << 24) | (s.epr ? 1 << 22 : 0)) >>> 0, ma = s.ma || 0;
    if (s.kind === "pps") return (b | ((Math.floor(s.mv / 20) & 0xFFF) << 9) | Math.min(127, Math.floor(ma / 50))) >>> 0;
    if (s.kind === "avs") return (b | (((Math.floor(s.mv / 100) * 4) & 0xFFF) << 9) | Math.min(127, Math.floor(ma / 50))) >>> 0;
    return (b | (Math.min(1023, Math.floor(ma / 10)) << 10) | Math.min(1023, Math.floor(ma / 10))) >>> 0;
  }
  // The SPR part of a list, which report_card::fingerprint hashes: positions 1-7 less the trailing empty slots (an EPR list's padding).
  function sprWords(words) { var w = (words || []).slice(0, 7); while (w.length && !w[w.length - 1]) w.pop(); return w; }
  // A list without the EPR part of an EPR charger: the run had more than 7 PDOs, or PDO 1 says EPR capable. Its PDP is the card's.
  // A list heard in SPR mode only (EPR_Get_Source_Cap, the run never entered EPR): sidecar flag "listed", the site's dim note.
  var LISTED = "EPR listed only";
  function listedNote(l) { return l && l.listed ? " " + dim(LISTED) : ""; }
  function lacksEpr(c, words) { return words.length > 0 && words.length <= 7 && ((c.pdos || 0) > 7 || !!(words[0] & (1 << 23))); }
  // The list's SPR part is the card's (either DRD listing, as the firmware's fp_alt).
  function fpMatches(words, card) {
    var fp = String(card.fp || "").toUpperCase(), spr = sprWords(words);
    return !!fp && spr.length > 0 && [false, true].some(function (alt) { return fingerprint(spr, card.spec_rev || 0, alt) === fp; });
  }
  // The PDP from the PDOs alone (no SCE): the largest fixed or AVS power, rounded down to a whole watt.
  function pdpOf(pdos) {
    var w = 0;
    pdos.forEach(function (p) { if (p.type === "Fixed" || p.type === "SPR AVS" || p.type === "EPR fixed") w = Math.max(w, Math.floor(p.w + 1e-6)); if (p.type === "EPR AVS") w = Math.max(w, p.pdp); });
    return w;
  }
  // The caps rules per revision: from a PD Spec run's caps cells when there is one (spec), else what this page can tell from the list.
  var CAPS_RULES = [["pdp_fixed", "Fixed per PDP"], ["pdp_pps", "PPS per PDP"], ["pdp_avs", "AVS per PDP"], ["pdo_order", "PDO order"], ["pdp_epr", "EPR per PDP"]];
  function capsRules(pdos, spec) {
    var p = P(), by = {}, rows = [];
    ((spec && spec.checks) || []).forEach(function (c) { by[c.key] = c; });
    var hasPps = pdos.some(function (x) { return x.type === "PPS"; }), hasAvs = pdos.some(function (x) { return x.type === "SPR AVS"; });
    var hasEpr = pdos.some(K.isEprPdo);
    CAPS_RULES.forEach(function (r) {
      var c = by[r[0]];
      if (c && shown(c)) {
        var sp = p.pdSpecCapsSplit ? p.pdSpecCapsSplit(c.key, c.worst, p.pdSpecHeard ? p.pdSpecHeard(spec.checks) || 0 : 0) : null;
        var v32 = c.verdict, v33 = c.verdict;
        if (sp && sp.fail !== undefined) { v32 = sp.fail & 8 ? "fail" : sp.note & 8 ? "unverified" : "pass"; v33 = sp.fail & 16 ? "fail" : sp.note & 16 ? "unverified" : "pass"; }
        rows.push({ rule: r[1], needs: c.text + (c.limit_text ? ", " + c.limit_text : ""), r32: v32, r33: v33, from: "PD Spec run" });
      } else if (r[0] === "pdp_epr" && !hasEpr) rows.push({ rule: r[1], needs: "no EPR offered", r32: "none", r33: "none", from: "this page" });
      else rows.push({ rule: r[1], needs: c && c.verdict === "skip" ? c.skip || "skipped" : "needs a PD Spec run", r32: "none", r33: "none", from: c ? "PD Spec run" : "not judged" });
    });
    rows.push(hasAvs ? { rule: "SPR AVS with PPS", needs: "R3.3: AVS beside PPS", r32: "none", r33: hasPps ? "pass" : "fail", from: "this page" }
      : { rule: "SPR AVS with PPS", needs: "no SPR AVS offered", r32: "none", r33: "none", from: "this page" });
    return rows;
  }
  // o: {words: [u32], rev (header spec revision field), header (raw u16 | null), pdp: {w, src} | null, lists: [{n, cls, w, pdos, card, diff}],
  //     spec (a PD Spec decode of this charger, for the caps cells), narrow, listed (EPR words from an SPR-mode EPR_Get_Source_Cap),
  //     held (EPR words the K2 still shows after the live list went), msg / eprMsg / seen (the dashboard's Message rows and Lists seen: the messages heard, K2Dash.offerList)}
  // A PDO's type as its offer-kind badge; battery, variable and empty stay words.
  function typeHtml(p) { var k = K.pdoKind(p); return k ? K.kindBadgeHtml(k) : esc(p.type); }
  // o.words may hold null for a position nobody recorded (offers from the steps); o.fp: the card's fingerprint instead of one computed.
  function offersHtml(o) {
    var n = !!o.narrow, words = o.words || [], all = words.map(function (w, i) { return w === null ? { pos: i + 1, missing: true } : pdoDecode(w, i); });
    // the empty slot 7 of an EPR list stays as a grey row but is no offer (the count matches the OFFERS grid)
    var pdos = all.filter(function (p) { return !p.missing; }), gaps = all.length - pdos.length, offered = pdos.filter(function (p) { return p.raw; }).length, pdp = o.pdp ? o.pdp.w : pdpOf(pdos);
    var fp = o.fp ? String(o.fp) : words.length && !gaps ? fingerprint(sprWords(words), o.rev || 0) : null;
    // the SPR PDP (SCE or the PDOs); an EPR charger's EPR PDP is the EPR row's, so the basis says which one this is
    var pdpTxt = unit("w", String(pdp), "W") + esc(", " + (o.epr_pdp_w ? "SPR, " : "") + (o.pdp ? o.pdp.src : "from the PDOs"));
    var left = kv([["PDP", pdpTxt], ["Revision", esc(o.rev === 2 ? "PD 3.x" : o.rev === 1 ? "PD 2.0" : "rev field " + (o.rev || 0))],
      ["Message", esc(o.msg || "Source_Caps, " + words.length + " objects")]].concat(o.eprMsg ? [["EPR message", esc(o.eprMsg)]] : [],
      [["Header", o.header === null || o.header === undefined ? dim("not sent by this firmware") : esc("0x" + hex8(o.header).slice(4) + " raw")]]));
    var eprOffered = pdos.some(K.isEprPdo);
    var eprCap = words.length && (words[0] & (1 << 23));
    var eprTxt = eprOffered ? (o.listed ? "listed only" : o.held ? "held" : "offered") + (o.epr_pdp_w ? ", " + o.epr_pdp_w + "W" : "")
      : o.epr_pdp_w ? "capable, " + o.epr_pdp_w + "W EPR"
      : eprCap ? "capable, not in this list" : "not offered";
    var right = kv([["Fingerprint", fp ? esc(fp) : dim("no PDOs")], ["EPR", esc(eprTxt)],
      ["Lists seen", o.lists ? esc(o.lists.length + " for this charger") : o.seen ? esc(o.seen) : dim("not read")]]);
    var rows = all.map(function (p) {
      if (p.missing) return n ? [esc(p.pos), dim("unknown"), dim("no step asked")] : [esc(p.pos), dim("unknown"), dim("no step asked for it"), "", "", "", ""];
      var ty = typeHtml(p);
      if (!p.raw) return (n ? [p.pos, "Empty", p.v + " " + p.a] : [p.pos, "Empty", p.v, p.a, trim2(p.w) + "W", "none", hex8(0)]).map(function (x) { return dim(String(x)); });   // the empty slot before EPR: grey
      return n ? [esc(p.pos), ty, esc(p.v + " " + (p.a === "-" ? trim2(p.w) + "W" : p.a))] : [esc(p.pos), ty, esc(p.v), esc(p.a), esc(trim2(p.w) + "W"), p.flags.length ? esc(p.flags.join(", ")) : dim("none"), esc(hex8(p.raw))];
    });
    var out = g2(n, left, right) + sec("Offers", (gaps ? pdos.length + " of " + all.length + " PDOs" : offered + " PDOs") + (o.listed ? ", " + LISTED : o.held ? ", EPR held" : ""), tbl(n ? "r-ofn" : "r-ofw", n ? ["#", "type", "offer"] : ["#", "type", "voltage", "current", "power", "flags", "raw"], rows));
    if (n && pdos.length) out += sec("Raw words", "PDO 1 to " + pdos.length, rowsHtml(pdos.map(function (p) { return { label: "PDO " + p.pos, value: hex8(p.raw) + (p.flags.length ? ", " + p.flags.join(", ") : "") }; })));
    if (gaps) return out + sec("Caps rules", "not judged", hint("Not judged. The list is incomplete"));
    var rules = capsRules(pdos, o.spec);
    out += sec("Caps rules", "R3.2 and R3.3, at " + pdp + "W", tbl(n ? "r-run" : "r-ruw", n ? ["rule", "R3.2", "R3.3"] : ["rule", "what it needs", "R3.2", "R3.3", "from"], rules.map(function (r) {
      return n ? [esc(r.rule), vcell(r.r32), vcell(r.r33)] : [esc(r.rule), esc(r.needs), vcell(r.r32), vcell(r.r33), esc(r.from)];
    })));
    if (o.lists && o.lists.length) {
      out += sec("Source lists", "one card per list", tbl(n ? "r-lsn" : "r-lsw", n ? ["list", "cable", "power"] : ["list", "cable class", "power", "PDOs", "card", "differs from list 1"],
        o.lists.map(function (l, i) {
          return n ? [esc(l.n + (l.self ? " this card" : "")), esc(l.cls), esc(l.w + "W") + listedNote(l)] : [esc(l.n + (l.self ? " this card" : "")), esc(l.cls), esc(l.w + "W"), esc(l.pdos) + listedNote(l), esc(l.card || "-"), i ? esc(l.diff || "same") : dim("base")];
        })));
    }
    return out;
  }

  // ---- a charger card -------------------------------------------------------------------------------------------------------------
  var TONE_V = { pass: "pass", fail: "fail", partial: "partial", skip: "skip", noted: "none", info: "none", "": "none" };
  function C() { return typeof K2Card !== "undefined" ? K2Card : require("../../docs/site/r/card.js"); }
  function D() { return typeof K2Deep !== "undefined" ? K2Deep : require("../../docs/site/r/deep.js"); }
  function dur(s) { return s >= 3600 ? Math.floor(s / 3600) + " h " + Math.floor(s % 3600 / 60) + " min" : s >= 60 ? Math.floor(s / 60) + " min " + s % 60 + " s" : s + " s"; }
  function hex4(v) { return hex8(v).slice(4); }
  function realVid(v) { return !!v && v !== 0xFFFF; }   // pd::real_vid: a placeholder is no identity, never printed

  // ---- where a result came from: the firmware build and the cable the charger saw (exported beside a card's test and a PD Spec run) -
  // fw: the version text ("1.4.2-3-abcd1234"); an older export has only the card's 8-hex build hash in fw, or nothing.
  function fwOf(p) { return p && typeof p.fw === "string" && /^\d+\.\d+/.test(p.fw) ? p.fw : null; }
  // A card's firmware line: the version, else its build hash (fw_hash; a card read before the version was saved has it in fw).
  function cardFw(c) { return fwOf(c) || c.fw_hash || (typeof c.fw === "string" ? c.fw : "") || ""; }
  var CABLE_KIND = { spoof: "spoof", emarker: "e-marker", "no-emarker": "no e-marker", "not-read": "not read" };
  // cable_seen: {kind, vid, pid, vdos, max_current_a, max_voltage_v, max_power_w, epr, active, speed, name}: the rating line ("" for
  // none) and the identity line (VID:PID, speed), kept apart so each fits one facts row.
  function cableSeenText(c) {
    if (!c || !c.kind) return "";
    var va = [c.max_voltage_v ? c.max_voltage_v + "V" : "", c.max_current_a ? c.max_current_a + "A" : ""].filter(Boolean).join(" ");
    var nm = c.name ? String(c.name) : "", has = function (t) { return t && (" " + nm + " ").indexOf(" " + t + " ") >= 0; };
    if (has(c.max_voltage_v + "V") && has(c.max_current_a + "A")) va = "";   // the name already states the rating ("EPR 50V 5A")
    return [CABLE_KIND[c.kind] || String(c.kind), nm, va, c.epr && !has("EPR") ? "EPR" : "", c.active ? "active" : ""].filter(Boolean).join(", ");
  }
  function cableIdText(c) {
    if (!c) return "";
    return [c.vid && c.vid !== 0xFFFF ? hex4(c.vid) + ":" + hex4(c.pid || 0) : "", c.speed ? String(c.speed) : ""].filter(Boolean).join(", ");
  }
  // The two facts rows of a part (a card's test or a PD Spec run): "unknown" when the export has none.
  // fb: where the facts come from when p lacks them (the card's copy of its PD Spec section, card.pd_spec), per fact.
  function provenanceRows(p, fb) {
    var fw = fwOf(p) || fwOf(fb), c = p && p.cable_seen ? p.cable_seen : fb && fb.cable_seen, cab = cableSeenText(c), id = cableIdText(c);
    return [["Firmware", fw ? esc(fw) : dim("unknown")], ["Cable seen", cab ? esc(cab) : dim("unknown")]].concat(id ? [["Cable id", esc(id)]] : []);
  }

  function groupTally(card) {
    var t = { pass: 0, fail: 0, skip: 0 };
    Object.keys(card.groups || {}).forEach(function (k) { var v = card.groups[k].verdict; if (v === "partial") v = "pass"; if (t[v] !== undefined) t[v]++; });
    return t;
  }
  // The step counts of the K2's Results header (ui_charger_test.cpp counts): pass, caution (a fold, a step-walk miss, a transition
  // flag, a passing sweep whose worst error passes 100 mV), fail (a capped step too), skip (steps not run);
  // a Light run's listed PD offers and a PD kind never offered (the "No offer" row) are counted apart. null without steps.
  // The VOOC ceiling readout a card carries: the levels it claimed read as reached, not as skipped.
  function cardSvooc(card) { return (card && card.deep && card.deep.svooc) || null; }
  var SWEEP_PASS_MV = 100;   // result_layout::kSweepPassMv
  function stepTally(steps, card) {
    if (!steps || !steps.length) return null;
    var rows = cardWireRows(steps), t = G().tallyOf(rows), capped = 0, none = 0, dev = 0, worst = {};
    // The APDO's worst sweep error (result_layout::sweep_worst_mv): each sweep step's range ends at its target, so ranges join by
    // hi_mv and kind; the parts of one APDO share the worst.
    rows.forEach(function (r, i) {
      if (!G().isSweep(r)) return;
      var avs = /avs/.test(r.protocol);
      ((card && card.ranges) || []).forEach(function (g) {
        if (g.hi_mv !== r.target_mv || /AVS/.test(g.alg) !== avs || !g.sweep || g.sweep.worst_mv === undefined) return;
        worst[steps[i].pos] = Math.max(worst[steps[i].pos] || 0, Math.abs(g.sweep.worst_mv));
      });
    });
    rows.forEach(function (r, i) {
      if (r.result === "fail" && r.reason === "capped below target") capped++;
      if (neverOffered(r)) none++;
      if (r.result === "pass" && G().isSweep(r) && r.reason === "none" && (worst[steps[i].pos] || 0) > SWEEP_PASS_MV) dev++;
    });
    return { pass: t.pass - dev, caution: t.capped - capped + dev, fail: t.fail + capped, skip: t.skip, listed: t.adv, none: none, steps: steps.length };
  }
  // result_layout::never_offered on a remote row (CtGrid's own test, which tallyOf leaves out).
  function neverOffered(r) { return r.result === "skip" && (r.reason === "Class A only (no 20 V)" || (r.reason === "not advertised" && !r.pos && r.group === "pd" && !G().isHunt(r))); }
  function bestLine(card, max) {
    var b = [];
    var g = card.groups || {};
    if (g.PD && g.PD.verdict === "pass" && g.PD.max_mv) b.push("PD " + fv(g.PD.max_mv));
    (card.ranges || []).forEach(function (r) { if (r.max_mv && !r.fail_mv) b.push(String(r.alg).replace(/ \(.*\)$/, "").replace(/^PD\d[.\dx]*\+? /, "") + " " + fv(r.max_mv) + (r.max_ma ? " " + fa(r.max_ma) : "")); });
    Object.keys(g).forEach(function (k) { if (k !== "PD" && g[k].verdict === "pass" && g[k].max_mv) b.push(k + " " + fv(g[k].max_mv)); });
    var rev = C().pdRevision ? C().pdRevision(card.spec_rev).replace(" ", "") : "";   // the revision leads as text, as the K2's Results line
    return (b.length ? "Best: " + (rev ? rev + "  " : "") + b.slice(0, max || 4).join(", ") : "Nothing above 5V passed");
  }
  function badgeTable(card, n) {
    var bs = C().badges(card);
    return tbl(n ? "r-gpn" : "r-gpw", n ? ["what", "result"] : ["what", "result", "status"], bs.map(function (b) {
      var v = TONE_V[b.tone] || "none";
      var lab = K.kindTextHtml(b.label, b.tone === "skip");   // a skipped kind (none offered, not run) wears the grey badge
      return n ? [lab + '<div class="r-sub">' + esc(b.status) + "</div>", vcell(v)] : [lab, vcell(v), esc(b.status)];
    }));
  }
  function rangesTable(card, n) {
    var rs = card.ranges || [];
    var sw = function (r) { return r.sweep && r.sweep.worst_mv !== undefined ? (r.sweep.worst_mv > 0 ? "+" : "") + r.sweep.worst_mv + " mV" : null; };
    return tbl(n ? "r-rgn" : "r-rgw", n ? ["range", "max", "worst err"] : ["range", "window", "max reached", "fail at", "max A", "sweep min", "sweep max", "worst err"], rs.map(function (r) {
      var w = sw(r);
      if (n) return [K.kindTextHtml(r.alg), esc(fv(r.max_mv)), w ? esc(w) : dim("n/a")];
      var s = r.sweep || {};
      return [K.kindTextHtml(r.alg), esc(fv(r.lo_mv) + "-" + fv(r.hi_mv)), esc(fv(r.max_mv)), r.fail_mv ? esc(fv(r.fail_mv)) : dim("none"), r.max_ma ? esc(fa(r.max_ma)) : dim("n/a"),
        s.min_mv !== undefined ? esc(s.min_mv + " mV") : dim("n/a"), s.max_mv !== undefined ? esc(s.max_mv + " mV") : dim("n/a"),
        w ? esc(w + (s.worst_at_mv ? " at " + fv(s.worst_at_mv) : "")) : dim("n/a")];
    }));
  }
  // A records.js / card.js section ({title, groups: [{title, tone, rows: [{label, value, tone}], graph?}]}) in report form: one
  // sub-head per group with its verdict, a KvTable of its rows (a row's tone colours its value), the error band when it has one.
  function sectionHtml(s, n) {
    var inner = (s.groups || []).map(function (g) {
      return '<div class="r-gh"><span>' + esc(g.title) + "</span>" + (g.tone && TONE_V[g.tone] !== "none" ? vcell(TONE_V[g.tone]) : "") + "</div>" +
        (g.graph ? '<div class="r-gfx">' + errBandSvg(g.graph, n ? 414 : 640, 150) + "</div>" : "") +
        rowsHtml(g.rows || []);
    }).join("");
    var k = (s.groups || []).length;
    return sec(s.title, k ? k + (k === 1 ? " part" : " parts") : "", inner || hint(s.empty || "nothing recorded"));
  }
  // Record rows (label, value, tone): sentences, so a value may wrap; on a phone the label sits above its value.
  function rowsHtml(rows) {
    return '<div class="r-rows">' + rows.map(function (r) {
      var t = TONE_V[r.tone];
      return '<div class="r-row"><span class="r-rk">' + esc(r.label) + '</span><span class="r-rv' + (t && t !== "none" ? " r-t-" + t : "") + '">' + esc(r.value) + "</span></div>";
    }).join("") + "</div>";
  }
  function sweepsHtml(card, n) {
    var gs = (card.deep && card.deep.graphs) || [];
    if (!gs.length) return "";
    var cls = n || gs.length === 1 ? "k-stk" : gs.length === 2 ? "r-g2" : "r-g3";
    var w = n ? 414 : gs.length === 1 ? 760 : gs.length === 2 ? 480 : 340;
    return sec("Sweep error", "mV, limits 100 / 300", '<div class="' + cls + '">' + gs.map(function (g) {
      var hi = g.lo_mv + (g.n - 1) * g.step_mv;
      return '<div class="k-stk">' + hint((g.alg === "Scp" ? "SCP" : g.alg || "range " + (g.range + 1)) + "  " + fv(g.lo_mv) + "-" + fv(hi)) + '<div class="r-gfx">' +
        errBandSvg({ data: g, limits: [100, 300] }, w, 150) + "</div></div>";
    }).join("") + "</div>");
  }
  // The head's counters: the steps as the K2's Results header counts them, else (a record without steps) the groups, each named.
  function headTally(card, steps) {
    var t = stepTally(steps, card), c;
    if (!t) { var gt = groupTally(card); return tally(gt) + hintWrap(countsText(gt, "group") + ". No steps recorded, so groups are counted"); }
    c = [{ tone: "pass", n: t.pass, word: "pass" }].concat(t.caution ? [{ tone: "partial", n: t.caution, word: "caution" }] : [],
      [{ tone: "fail", n: t.fail, word: "fail" }, { tone: "skip", n: t.skip, word: "skip" }]);
    // the steps outside the four counts, each said in words (ctgrid.js advertised, neverOffered)
    var more = [countsText(t, "step"), t.none ? units(t.none, "step") + " not run because the charger does not offer that mode" : "",
                t.listed ? units(t.listed, "step") + " listed but not tested. A Light run only reads the offer" : ""].filter(Boolean);
    return K.tallyHtml(c) + hintWrap(more.join(". "));
  }
  // card: card.js decodeRecord().  o: {tier: "qr" | "full", narrow, cardSteps (K2CardSteps.decodeSteps: the ResultGrid and the steps
  // table), steps (stepsTable rows, else from cardSteps), step (focused step box html), lists (offersHtml lists), listW (the watts of
  // every list of the charger: the Lists note), actions}
  function cardReportHtml(card, o) {
    o = o || {};
    var n = !!o.narrow, qr = o.tier === "qr", h = C().header(card);
    var sub = (qr ? "from a K2 QR, " : "") + [card.level ? card.level + " run" : "", h.facts.join(" "), card.pdos ? card.pdos + " PDOs" : ""].filter(Boolean).join(", ");
    var out = o.inList ? hint(sub) : idb(h.title, sub);   // in a charger's list the list header names the charger already
    var cab = card.cable || {};
    // A handover fault or reboot takes the best line's place, in the error colour (user, 2026-12-10; the K2's Results and card head).
    var warn = handoverWarning(card);
    var best = warn ? '<span class="k-u-err">' + esc(warn) + "</span>" : K.kindTextHtml(bestLine(card, n ? 2 : 4), false, true);
    var left = headTally(card, o.cardSteps) + '<div class="k-hint">' + best + "</div>" + kv([["Card", esc("#" + card.no + (card.state ? ", " + card.state : ""))],
      ["Cable", card.cable_seen ? esc(cableSeenText(card.cable_seen)) || dim("unknown")
        : cab.max_mv ? esc((cab.spoofed ? "spoof, " : cab.observed ? "e-marker, " : "") + fv(cab.max_mv) + " " + fa(cab.max_ma)) : dim("no e-marker")]].concat(
      cableIdText(card.cable_seen) ? [["Cable id", esc(cableIdText(card.cable_seen))]] : []));
    var right = kv([["Fingerprint", esc(card.fp)], ["VID:PID", esc(realVid(card.vid) ? hex4(card.vid) + ":" + hex4(card.pid) : "none")], ["Runs, boots", esc(card.runs + " run" + (card.runs === 1 ? "" : "s") + ", " + card.boots + " boots")],
      ["K2 uptime", esc(dur(card.uptime_s))], ["Firmware", cardFw(card) ? esc(cardFw(card)) : dim("unknown")]]);
    out += g2(n, left, right);
    // The K2's ResultGrid from the stored steps (any tier that carries them). No notes panel (user, 2026-12-10): the identity facts stay
    // in the record ("Every recorded field" below) and the K2 shell.
    var steps = o.cardSteps || null;
    if (steps && steps.length) {
      var grid = sec("Results", "as the K2 draws them", cardGridHtml(steps, card.pdp_w, cardSvooc(card)));
      out += o.step ? '<div class="' + (n ? "k-stk" : "k-body k-gw") + '"><div class="k-stk">' + grid + '</div><div class="k-stk">' + o.step + "</div></div>" : grid;   // the picked step beside the grid
    }
    var secs = C().sections(card), note = secs.reduce(function (a, s) { return s.note || a; }, "");
    out += sec("Groups", "what this charger did", badgeTable(card, n) + (note ? hint(note) : ""));
    if ((card.ranges || []).length) out += sec("Ranges and sweeps", card.ranges.length + " ranges", rangesTable(card, n));
    out += sweepsHtml(card, n);
    // The Deep run's spec, SVOOC and Xiaomi parts open; every other recorded field (the card sheet's rows, group by group) folded.
    var all = "";
    secs.forEach(function (s) {
      if (s.title === "Deep run details") {
        var rest = (s.groups || []).filter(function (g) { return !g.graph; });
        if (rest.length) out += sectionHtml({ title: s.title, groups: rest }, n);
      } else if (s.title === "Xiaomi") out += sectionHtml(s, n);
      else all += sectionHtml(s, n);
    });
    if (all) out += '<details class="k-det r-all"><summary>Every recorded field</summary>' + all + "</details>";
    var rows = o.steps || (steps ? stepRows(steps, null, card.deep && card.deep.xiaomi) : []);
    if (qr) return out + (rows.length ? sec("Steps", rows.length + " steps", stepsTable(rows, n)) : "") + hint(rows.length ? "The dashboard has step curves" : "The dashboard has step volts and curves");
    if (o.lists && o.lists.length) out += sec("Source lists", "one card per list", tbl(n ? "r-lsn" : "r-lsw", n ? ["list", "cable", "power"] : ["list", "cable class", "power", "PDOs", "sid", "words"],
      o.lists.map(function (l) { return n ? [esc(l.n), esc(l.cls), esc(l.w + "W") + listedNote(l)] : [esc(l.n), esc(l.cls), esc(l.w + "W"), esc(l.pdos) + listedNote(l), esc(l.sid === undefined ? "-" : l.sid), esc(l.words || "")]; })));
    if (rows.length) out += sec("Steps", rows.length + " steps", stepsTable(rows, n));
    if (o.actions) out += acts(o.actions);
    return out;
  }
  // steps: [{verdict, label (family + PDO), pos, mv, meas_mv, ma, pdo (raw), reason, rdo?, lo_mv/hi_mv (the judged window), mode (UFCS),
  // before/after (a Xiaomi mode)}]. A reading shows whenever the K2 shows one (measured_shown: not on a skip or a pending row).
  function stepsTable(steps, n) {
    return tbl(n ? "r-stn" : "r-stw", n ? ["", "step", "set", "measured"] : ["", "family", "PDO", "set", "measured", "window", "offset", "limit", "PDO raw", "reason, detail"], steps.map(function (s) {
      var m = shownMv(s) ? (s.meas_mv / 1000).toFixed(3) + "V" : null, d = m ? s.meas_mv - s.mv : null;
      if (n) return [vcell(s.verdict), esc(s.label + (s.pos ? " " + s.pos : "")), esc(s.mv ? fv(s.mv) : "-"), m ? esc(m) : dim("n/a")];
      var why = [s.verdict === "pass" ? "" : s.reason || "", s.mode ? "mode " + s.mode : "", s.before ? s.before + " -> " + (s.after || "?") : ""].filter(Boolean).join("; ");
      return [vcell(s.verdict), esc(s.label), esc(s.pos || ""), esc(s.mv ? fv(s.mv) : "-"), m ? unit("v", m.slice(0, -1), "V") : dim("n/a"),
        s.lo_mv ? esc(fv(s.lo_mv) + "-" + fv(s.hi_mv)) : "", d === null ? "" : esc((d >= 0 ? "+" : "") + d + " mV"),
        s.ma ? esc(fa(s.ma)) : "", s.pdo ? esc(hex8(s.pdo)) : "", esc(why)];
    }));
  }
  function shownMv(s) { return !!s.meas_mv && s.verdict !== "skip" && s.verdict !== "pending"; }

  // ---- a step's judged window (charger_test.cpp pass_band / step_band; golden: web_card_golden.json bands) -------------------------
  function ceilMv(t) { return t + Math.max(Math.trunc(t / 10), 600); }   // pd::programmable_ceiling_mv (kUnloadedFloorMv 600)
  // r: a remote row (k2proto testRow: group, algorithm, target_mv); from: the rail it moved from (0 = unknown); prev: the row's rail start.
  function passBand(r, from, prev) {
    var t = r.target_mv, g = r.group, a = r.algorithm, safe = [4750, 5500], m;
    if (g === "qc2") return t === 5000 ? safe : [t - Math.trunc(2 * t / 100), t + Math.trunc(3 * t / 100)];
    if (g === "qc3" || g === "qc3+") return t === 5000 ? safe : [t - 300, t + 150];   // qc::kBandBelowMv / kBandAboveMv
    if (g === "vooc" || g === "svooc" || g === "svooc65") return [4250, 12100];
    if (t === 5000 && (a === "pd2-fixed" || a === "pd3x-fixed")) return safe;
    if (a === "pps" || a === "spr-avs" || a === "epr-avs") { m = Math.max(100, Math.trunc(t / 20)); return [t - m, from > t || from <= 0 ? ceilMv(t) : t + m]; }
    if (g === "pd") { m = Math.max(100, Math.trunc(t / 20)); return [t - m, t + m]; }
    if (t === 5000) return safe;
    m = Math.max(150, Math.trunc(t / 20));
    return [t - m, t < prev ? ceilMv(t) : t + m];
  }
  // A finished row's window, as the K2's step toast names it: [lo, hi] mV, or null for a row with no voltage.
  function stepBand(rows, i) {
    var r = rows[i], start = 5000;
    if (!r || !r.target_mv) return null;
    if (r.continuous)
      for (var n = i - 1; n >= 0 && rows[n].group === r.group; n--) if (rows[n].result === "pass") { start = rows[n].target_mv; break; }
    return passBand(r, 0, start);
  }
  // The toast's reading: "7.14V in 6.78-7.50V" ("out of" on a fail); "" when the K2 shows none.
  function readingText(s) {
    if (!shownMv(s) || !s.lo_mv) return "";
    var v = function (mv) { return (mv / 1000).toFixed(2) + "V"; };
    return v(s.meas_mv) + (s.verdict === "fail" ? " out of " : " in ") + v(s.lo_mv).slice(0, -1) + "-" + v(s.hi_mv);
  }
  // A UFCS row's mode from its PDO word (charger_test pack_ufcs_mode; step_label ufcs_range, the long form): "5-20V 1-3A".
  function ufcsModeText(w) {
    var lo = (w & 511) * 100, hi = (w >>> 9 & 511) * 100, ilo = (w >>> 18 & 127) * 50, ihi = (w >>> 25 & 127) * 50;
    if (!hi) return "";
    return milli(lo, 2) + "-" + milli(hi, 2) + "V" + (ihi ? " " + (ilo && ilo !== ihi ? milli(ilo, 2) + "-" : "") + milli(ihi, 2) + "A" : "");
  }
  // The remote rows' details for the step views: the window, the reading, a UFCS mode, a Xiaomi mode's before and after (deep: the
  // card's Xiaomi section; live rows have only the after, the row's own offer).
  function stepExtras(rows, i, deepMi) {
    var r = rows[i], out = {}, b = stepBand(rows, i);
    if (b && b[1] >= b[0]) { out.lo_mv = b[0]; out.hi_mv = b[1]; }
    if (r.group === "ufcs" && r.raw_pdo) out.mode = ufcsModeText(r.raw_pdo);
    if (r.mi && r.reason !== "Xiaomi chain") {
      var md = deepMi && deepMi.modes ? deepMi.modes.filter(function (x) { return x.mv === r.target_mv && x.ma === r.request_ma; })[0] : null;
      if (md) { out.before = md.before; out.after = md.after; }
      else if (r.raw_pdo) out.after = D().pdoText(r.raw_pdo);
    }
    return out;
  }
  // The focused step: verdict band, the reason, compact measured (window) / req limit / wire (PDO + RDO), and its curve or why there is none.
  function stepBoxHtml(s, o) {
    o = o || {};
    var meas = s.meas_mv ? unit("v", (s.meas_mv / 1000).toFixed(3), "V") + (s.lo_mv ? ' <span class="k-dim">(' + esc(fv(s.lo_mv) + "–" + fv(s.hi_mv)) + ")</span>" : "") : dim("n/a");
    var rows = [["Measured", meas]];
    if (s.mode) rows.push(["Mode", esc(s.mode)]);
    if (s.before) rows.push(["Before", K.kindTextHtml(s.before)]);
    if (s.after) rows.push(["After", K.kindTextHtml(s.after)]);
    if (s.ma) rows.push(["Req limit", unit("a", (s.ma / 1000).toFixed(2), "A")]);
    var wire = [];
    if (s.pdo) wire.push("PDO " + hex8(s.pdo));
    if (s.rdo !== undefined) wire.push("RDO " + hex8(s.rdo));
    if (wire.length) rows.push(["Wire", esc(wire.join(" / "))]);
    var tone = s.verdict === "fail" ? "fail" : s.verdict === "pass" ? "pass" : "none";
    return sec("Step", s.title || s.label, vband(tone, (VWORD[s.verdict] || "n/a"), s.label) + (s.verdict !== "pass" && s.reason ? '<div class="r-rsn">' + esc(s.reason) + "</div>" : "") +
      kv(rows) + (o.curve ? '<div class="r-gfx">' + o.curve + "</div>" + (o.curveNote ? hint(o.curveNote) : "") : hint(o.noCurve || "No curve. A run without the web keeps numbers only")));
  }



  // ---- the card's notes (the K2's Notes: the facts that are not a protocol's result) ----------------------------------------
  // report_card.cpp Out::milli: whole units, then up to dec decimals with trailing zeros dropped.
  function milli(v, dec) {
    var w = Math.floor(v / 1000), f = String(v % 1000 + 1000).slice(1, 1 + dec).replace(/0+$/, "");
    return w + (f ? "." + f : "");
  }
  function ampsText(ma) {   // Out::amps: two decimals cut, never rounded; a whole amp keeps none
    var f = ma % 1000;
    return Math.floor(ma / 1000) + (f ? "." + String(f + 1000).slice(1, 3) : "") + "A";
  }
  function dvText(mv) { return milli(Math.floor(mv / 100) * 100, 1); }
  // The header's warning for a handover that explains a bad run (charger_test::handover_warning); "" for every other outcome.
  var HANDOVER_WARNING = { fault: "Handover fault", reboot: "Rebooted in the handover", dark: "Charger dark: unplug 3min" };
  function handoverWarning(card) { return HANDOVER_WARNING[card && card.handover] || ""; }
  // The OPPO fact: the SVID, and that nothing was sent.
  var OPPO_NOTE = "OPPO SVID listed, no auth (0x22D9, discovery only)";
  var MARK = { pass: "✓", fail: "✗" };
  // report_card qc_label_justification: why the passive label applies ("via PPS 3.3-11V 3A", "via PD 20V 5A").
  function qcWhy(card) {
    var pps = (card.ranges || []).filter(function (r) { return r.alg === "PPS (PD3.x)"; });
    var span = "", va = "";
    if (pps.length) {
      var lo = Math.min.apply(null, pps.map(function (r) { return r.lo_mv; })), hi = Math.max.apply(null, pps.map(function (r) { return r.hi_mv; }));
      var ma = Math.max.apply(null, pps.map(function (r) { return r.max_ma || 0; }));
      span = dvText(lo) + "-" + dvText(hi) + "V";
      va = span + (ma ? " " + ampsText(ma) : "");
    }
    var pd = (card.groups || {}).PD, pdVa = pd && pd.max_ma && pd.max_mv ? Math.floor(pd.max_mv / 1000) + "V " + ampsText(pd.max_ma) : "";
    if (card.qc === "QC5") return pdVa ? "via PD " + pdVa : span ? "Qualcomm VID, PPS " + span : "";
    if (va) return "via PPS " + va;
    return span ? (card.qc === "QC4+" ? "Qualcomm VID, PPS " : "PPS ") + span : "";
  }
  // The Xiaomi chain in words: each unlocked mode by its watts with a check or a cross, "done, no new modes", or where it stopped.
  function miNote(x) {
    if (!x || !x.chain) return "";
    if (!x.done) return x.chain_text;
    if (!x.modes.length) return "done, no new modes";
    return x.modes.map(function (m) { return m.watts + "W" + (MARK[m.verdict] || " skip"); }).join(" ");
  }
  // The charger lists an SPR AVS APDO after a PPS one (pdspec avs_follows_pps; the card keeps APDO positions, 0 = an older card).
  function avsAfterPps(ranges) {
    var pps = 0, avs = 0;
    (ranges || []).forEach(function (r) {
      if (r.alg === "PPS (PD3.x)" && r.pos && (!pps || r.pos < pps)) pps = r.pos;
      if (r.alg === "PD3.2+ SPR AVS" && r.pos > avs) avs = r.pos;
    });
    return !!pps && avs > pps;
  }
  // The record's identity facts, for debugging (no page shows them since 2026-12-10). card: card.js decodeRecord(). o.lists: the rated
  // watts of every list the charger's cards hold (CARDS op 6 of each card with the same source id). Returns [{key, text, tone}]: QC,
  // OPPO, SCP, Lists, Xiaomi.
  function cardNotes(card, o) {
    o = o || {};
    var out = [];
    if (card.qc) { var why = qcWhy(card); out.push({ key: "QC", text: card.qc + (why ? " (" + why + ")" : ""), tone: "" }); }
    if (card.oppo_svid) out.push({ key: "OPPO", text: OPPO_NOTE, tone: "" });
    if (card.scp_ma) {
      var g = (card.groups || {}).SCP;
      out.push({ key: "SCP", text: "SCP cap " + (g && g.verdict === "pass" && g.max_mv >= 1000 ? milli(g.max_mv, 1) + "V " : "") + milli(card.scp_ma, 2) + "A", tone: "" });
    }
    var w = (o.lists || []).slice().sort(function (a, b) { return b - a; });
    if (w.length >= 2) out.push({ key: "Lists", text: w.map(function (x) { return x + "W"; }).join(" "), tone: "" });
    var mi = miNote(card.deep && card.deep.xiaomi);
    if (mi) out.push({ key: "Xiaomi", text: mi, tone: "" });
    if (avsAfterPps(card.ranges)) out.push({ key: "Order", text: "AVS after PPS", tone: "" });
    return out;
  }


  // The card's steps block (K2CardSteps) as stepsTable rows; the RDO is derived from the step, as pd_sink builds it.
  var ALG = ["PD2 fixed", "PD fixed", "EPR", "SPR AVS", "PPS", "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO",
             "PD3.0 rev", "PD3.1 rev", "PD3.2 rev", "EPR AVS", "QC2 B", "QC3 B"];
  var VERD = ["pending", "running", "pass", "fail", "skip"];
  // deepMi: the card's Xiaomi section (card.deep.xiaomi), for a mode row's before and after.
  function stepRows(steps, reasons, deepMi) {
    if (!reasons) reasons = P().TEST_REASONS;
    var wire = cardWireRows(steps);
    return (steps || []).map(function (s, i) {
      var pd = s.group === 0 && s.pos > 0, kind = s.alg === 4 ? "pps" : s.alg === 3 || s.alg === 19 ? "avs" : "fixed";
      var r = { verdict: VERD[s.verdict] || "none", label: ALG[s.alg] || "unit " + s.alg, pos: s.pos || "", mv: s.mv, meas_mv: s.measured_mv, ma: s.ma, pdo: s.pdo,
                reason: (reasons && reasons[s.reason]) || "" };
      if (wire[i] && wire[i].sweep && s.group === 6) r.label = G().stepLabel(wire[i]);   // "SCP 4.5-12V"
      if (pd) r.rdo = rdoDerived({ kind: kind, pos: s.pos, mv: s.mv, ma: s.ma, epr: s.alg === 2 || s.alg === 19 });
      Object.assign(r, stepExtras(wire, i, deepMi));
      if (neverOffered(wire[i])) { r.verdict = "none"; r.reason = "not offered"; }   // dim "not offered" as on the K2, never a skip
      r.reading = readingText(r);
      return r;
    });
  }
  // A read entry's per-step block (a v2 card link carries it when it fits one code), decoded; null when it has none.
  function CS() { return typeof K2CardSteps !== "undefined" ? K2CardSteps : require("./cardsteps.js"); }
  function stepsOf(rd) { return rd && rd.steps ? CS().decodeSteps(rd.steps) : null; }

  // ---- a card's stored steps as the K2's ResultGrid ----------------------------------------------------------------------
  function G() { return typeof CtGrid !== "undefined" ? CtGrid : require("./ctgrid.js"); }
  var SWEEP_MARK = 161, PPS_ALGS = [3, 4, 19];   // charger_test kDetailSweep; the PPS / AVS algorithms (kPpsAlgorithms)
  // The steps block (K2CardSteps.decodeSteps) as the remote's rows (k2proto testRow), so CtGrid lays a card out as the live run.
  function cardWireRows(steps) {
    var p = P();
    return (steps || []).map(function (s, i) {
      var sweep = (s.group === 0 && PPS_ALGS.indexOf(s.alg) >= 0 || s.group === 6 && s.alg === 10) && s.detail === SWEEP_MARK;   // PPS / AVS or SCP sweep
      var flags = (s.flags & 3) | (Math.min(s.tries || 0, 7) << 2) | (sweep ? 32 : 0) | (s.flags & 4 ? 64 : 0);
      return p.testRow(true, i, s.alg, s.pos, flags, s.mv, s.ma, s.measured_mv, s.verdict, s.reason, s.detail, s.pdo >>> 0, 0);
    });
  }
  // The card page's grid metrics (result_layout kGridMetrics: 153 px of cells, 5 at most), the finished-run fold.
  var CARD_AVAIL = 153;
  // The finished-run fold; no fact line (the K2's card page builds its grid with no facts) but the Deep checks the steps carry (.deep,
  // format 5): Cable, D+/D-, Switch. pdpW: the card's PDP for the 5 A cable note (0 = unknown).
  function cardGridLines(steps, pdpW, svooc) {
    return G().layout(cardWireRows(steps), { fold: true, avail: CARD_AVAIL, deep: steps && steps.deep, pdp_w: pdpW || 0,
                                             oemWatts: true, svooc: svooc });
  }
  function cardGridHtml(steps, pdpW, svooc) { return K.resultGridHtml(cardGridLines(steps, pdpW, svooc)); }

  // ---- any other QR record (records.js view model: header, badges, sections) ------------------------------------------------------
  function viewHtml(v, n) {
    var h = v.header || {};
    var out = idb(h.title || "Record", (h.facts || []).join(", "));
    if (h.ident) out += hint(h.ident);
    if ((v.badges || []).length) {
      out += sec(v.badges_title || "Summary", v.badges.length + "", tbl(n ? "r-gpn" : "r-gpw", n ? ["what", "result"] : ["what", "result", "status"], v.badges.map(function (b) {
        var cell = TONE_V[b.tone] && TONE_V[b.tone] !== "none" ? vcell(TONE_V[b.tone], b.word ? b.word.toUpperCase().slice(0, 8) : "") : dim(b.word || "");
        var lab = (b.kind ? K.kindBadgeHtml(b.kind) + " " : "") + esc(b.label);
        return n ? [lab + '<div class="r-sub">' + esc(b.status) + "</div>", cell] : [lab, cell, esc(b.status)];
      })));
    }
    (v.sections || []).forEach(function (s) { out += sectionHtml(s, n); });
    return out;
  }

  // ---- compare two PD Spec runs ----------------------------------------------------------------------------------------------------
  // A value counts as changed when it moves more than 5 % of its pass window: hi - lo for a two-sided window, the bound for a one-sided
  // one (from 0). Word checks (the caps findings, PDO order, PPS_Status) change when their words differ. A verdict flip or a different
  // fail count always counts.
  function windowOf(c) {
    var open = 1000000, lo = c.lo, hi = c.hi;
    if (lo === undefined || hi === undefined || lo === null || hi === null) return 0;
    if (c.kind === "max" || lo <= -open) return Math.abs(hi);
    if (c.kind === "min" || hi >= open) return Math.abs(lo);
    return Math.abs(hi - lo);
  }
  var WORDY = /^(pdo_order|pdp_(fixed|avs|pps|epr)|pps_status)$/;
  function compareChecks(A, B) {
    withWords(A); withWords(B);
    var by = {}, rows = [], rank = {};
    (B.checks || []).forEach(function (c) { by[c.key] = c; });
    P().PDSPEC_BY_KEY.forEach(function (k, i) { rank[k] = i; });
    (A.checks || []).slice().sort(function (x, y) { return (rank[x.key] === undefined ? 999 : rank[x.key]) - (rank[y.key] === undefined ? 999 : rank[y.key]); }).forEach(function (a) {
      var b = by[a.key];
      if (!b || (!shown(a) && !shown(b))) return;
      var both = shown(a) && shown(b), wordy = WORDY.test(a.key), dv = null, moved = false;
      if (both && !wordy && typeof a.worst === "number" && typeof b.worst === "number" && a.worst < 99999999 && b.worst < 99999999) {
        dv = a.worst - b.worst;
        var w = windowOf(a);
        moved = w ? Math.abs(dv) > 0.05 * w : dv !== 0;
      } else if (both && wordy) moved = a.text !== b.text;
      var flip = a.verdict !== b.verdict, fails = (a.fails || 0) !== (b.fails || 0);
      rows.push({ key: a.key, label: a.label, a: a, b: b, delta: dv, moved: moved, flip: flip, changed: moved || flip || fails || shown(a) !== shown(b) });
    });
    return rows;
  }
  function deltaText(r) {
    if (r.delta === null) return r.moved ? "words differ" : "";
    if (!r.delta) return "0";
    var p = P(), t = p.pdSpecCellText("_", r.a.unit, Math.abs(r.delta), 0);
    return (r.delta > 0 ? "+" : "-") + t;
  }
  // A, B: PD Spec decodes; o: {narrow, whenA, whenB, curve (overlay html), card: [[level, A, B, delta]]}
  function compareHtml(A, B, o) {
    o = o || {};
    var n = !!o.narrow, rows = compareChecks(A, B);
    var hd = n ? [] : ["", "check", "A", "B", "A - B", "fails A / B", "verdict"];
    var body = rows.map(function (r) {
      if (n) return ['<b class="r-sp2"></b>' + ckName(r.a), "A  " + ckMeas(r.a), "B  " + ckMeas(r.b)];
      return [vcell(r.a.verdict), ckName(r.a), ckMeas(r.a), ckMeas(r.b), esc(deltaText(r)), esc(r.a.fails === r.b.fails ? (r.a.fails || 0) : (r.a.fails || 0) + " / " + (r.b.fails || 0)),
        r.flip ? '<span class="r-pill">' + esc(VWORD[r.b.verdict] + " > " + VWORD[r.a.verdict]) + "</span>" : r.changed ? '<span class="r-pill">CHANGED</span>' : ""];
    });
    var nChanged = rows.filter(function (r) { return r.changed; }).length;
    var out = '<div class="' + (n ? "k-stk" : "r-g2") + '">' + sec("Run A", o.whenA || "", tally(A.tally || {}, true)) + sec("Run B", o.whenB || "", tally(B.tally || {}, true)) + "</div>";
    out += hintWrap(nChanged + " of " + rows.length + " checks changed. A value counts as changed when it moves more than 5 % of its pass window");
    if (A.matrix) out += matrixHtml(A, n, null, undefined, B).html + (B.matrix ? "" : hintWrap("Run B has no matrix (an older record): only its run column compares"));
    else if (B.matrix) out += hintWrap("Run A has no matrix (an older record): the matrix compare needs it");
    out += sec("Checks", "changes in white, same in grey", tbl(n ? "r-cmn" : "r-cmw", hd, body, rows.map(function (r) { return !r.changed; })));
    if (o.curve !== undefined) out += sec("Curve", "A yellow, B dashed", o.curve ? '<div class="r-gfx">' + o.curve + "</div>" : hint("No curve. The web was not attached to both runs"));
    return out;
  }
  // Two charger cards of one charger: group and range maxima side by side; changed when the level moves more than 5 % of its window.
  function compareCardsHtml(A, B, o) {
    o = o || {};
    var n = !!o.narrow, rows = [], same = [];
    var add = function (name, a, b, win) {
      if (!a && !b) return;
      var d = a && b ? a - b : null;
      rows.push(n ? [esc(name), a ? esc(fv(a)) : dim("n/a"), b ? esc(fv(b)) : dim("n/a")] : [esc(name), a ? esc(fv(a)) : dim("n/a"), b ? esc(fv(b)) : dim("n/a"), d === null ? "" : esc((d >= 0 ? "+" : "") + d + " mV")]);
      same.push(d !== null && Math.abs(d) <= 0.05 * win);
    };
    var ga = A.groups || {}, gb = B.groups || {};
    Object.keys(ga).concat(Object.keys(gb).filter(function (k) { return !ga[k]; })).forEach(function (k) {
      add(k + " max", ga[k] && ga[k].max_mv, gb[k] && gb[k].max_mv, Math.max((ga[k] && ga[k].max_mv) || 0, (gb[k] && gb[k].max_mv) || 0) || 1);
    });
    (A.ranges || []).forEach(function (r, i) { var q = (B.ranges || [])[i]; add(r.alg + " max", r.max_mv, q && q.max_mv, (r.hi_mv - r.lo_mv) || 1); });
    var ta = groupTally(A), tb = groupTally(B);
    return '<div class="' + (n ? "k-stk" : "r-g2") + '">' + sec("Run A", o.whenA || "", tally(ta) + hint("Counted in groups")) + sec("Run B", o.whenB || "", tally(tb) + hint("Counted in groups")) + "</div>" +
      sec(K.TEST_NAMES.chg, "A against B", tbl(n ? "r-c2n" : "r-c2w", n ? ["level", "A", "B"] : ["level", "A", "B", "A - B"], rows, same));
  }

  // ---- history (entries from K2History) --------------------------------------------------------------------------------------------
  // Chargers by fingerprint, newest first; the unfiled bucket ("") holds what has no fingerprint (a PD Spec QR record, a cable).
  function chargersOf(entries) {
    var by = {}, order = [];
    entries.forEach(function (e) {
      var k = e.fp || "";
      if (!by[k]) { by[k] = { fp: k, name: "", entries: [] }; order.push(k); }
      by[k].entries.push(e);
      if (!by[k].name && e.charger) by[k].name = e.charger;
    });
    order.forEach(function (k) {
      by[k].entries.sort(function (a, b) { return a.saved < b.saved ? 1 : a.saved > b.saved ? -1 : 0; });
      if (!by[k].name) by[k].name = k ? "Charger " + k : "Unfiled";
    });
    return order.map(function (k) { return by[k]; }).sort(function (a, b) { return a.entries[0].saved < b.entries[0].saved ? 1 : -1; });
  }
  var KIND_WORD = { card: K.TEST_NAMES.chg, pdspec: K.TEST_NAMES.spec, emarker: "Cable", pdcaps: "Offers", identity: "Firmware", boot: "Boot", text: "Text" };
  var SRC_WORD = { qr: "QR", k2: "K2", paste: "pasted", browser: "browser" };
  function when(iso) { return String(iso || "").replace("T", " ").slice(0, 16); }
  // model: {entries, sel (fp), open (entry id), picks: [idA, idB]}; o: {narrow, editing (entry id under rename)}
  function historyHtml(model, o) {
    o = o || {};
    var n = !!o.narrow, ch = chargersOf(model.entries || []), sel = model.sel;
    if (!ch.length) return sec("History", "this browser", hint("Nothing saved yet"));
    if (sel === undefined || !ch.some(function (c) { return c.fp === sel; })) sel = ch[0].fp;
    var cur = ch.filter(function (c) { return c.fp === sel; })[0], picks = model.picks || [];
    var left = sec("Chargers", "by fingerprint", K.itemRowsHtml(ch.map(function (c) {
      return { id: "fp:" + c.fp, label: c.name, tail: c.fp || "no id", chev: true, focus: c.fp === sel, mark: c.fp === sel ? "solid" : "", note: c.entries.length + " saved" };
    }), { name: "Chargers" }));
    var rows = cur.entries.map(function (e) {
      var pk = picks.indexOf(e.id), pick = pk >= 0 ? '<span class="r-pkd">' + (pk ? "B" : "A") + "</span>" : "Pick";
      var name = o.editing === e.id ? '<input class="r-in" data-rename="' + esc(e.id) + '" value="' + esc(e.name || e.title || "") + '" aria-label="Name">'
        : '<button type="button" class="r-lnk" data-open="' + esc(e.id) + '">' + esc(e.name || e.title || KIND_WORD[e.kind] || e.kind) + "</button>";
      var tools = '<button type="button" class="r-ib" data-pick="' + esc(e.id) + '" aria-label="Pick for compare">' + pick + '</button>' +
        '<button type="button" class="r-ib" data-edit="' + esc(e.id) + '">Rename</button><button type="button" class="r-ib" data-del="' + esc(e.id) + '">Delete</button>';
      return n ? [name + '<div class="r-sub">' + esc(when(e.saved) + ", " + (KIND_WORD[e.kind] || e.kind)) + "</div>", tools]
        : [esc(when(e.saved)), esc((KIND_WORD[e.kind] || e.kind) + (e.source ? ", " + (SRC_WORD[e.source] || e.source) : "")), name, esc(e.summary || ""), tools];
    });
    var canCmp = picks.length === 2;
    var right = sec("Runs", cur.name, tbl(n ? "r-hrn" : "r-hrw", n ? ["run", ""] : ["when", "kind", "name", "result", ""], rows)) +
      acts([{ id: "h-compare", label: "COMPARE A-B", state: canCmp ? "idle" : "disabled", reason: canCmp ? "" : "Pick two runs of this charger" },
        { id: "h-clear", label: "CLEAR ALL", state: "idle" }]) + hint("History stays in this browser. Nothing is uploaded");
    return '<div class="' + (n ? "k-stk" : "r-g38 r-hg") + '"><div class="k-stk">' + left + '</div><div class="k-stk">' + right + "</div></div>";
  }

  // ---- a QR reading as a history entry ------------------------------------------------------------------------------------------
  // rd: K2Records.read(text) ({kind, data, view}); text: the share text (shareText()). The fingerprint files it under its charger:
  // a card carries it, an offers record has the PDO words to compute it, a PD Spec record and a cable have none (the unfiled bucket).
  function entryOf(rd, text, source) {
    var d = rd.data || {}, e = { kind: rd.kind, payload: text, source: source || "qr", fp: "", title: "", summary: "" };
    if (rd.kind === "card") {
      var st = stepTally(stepsOf(rd), d), t = st || groupTally(d);   // the unit is said: steps when the link carries them, else groups
      e.fp = d.fp || ""; e.charger = C().header(d).title; e.title = "Card #" + d.no + (d.level ? ", " + d.level : "");
      e.summary = t.pass + (st ? " steps" : " groups") + " pass " + t.fail + " fail";
    } else if (rd.kind === "pdspec") {
      var s = d.tally || {};
      e.title = "PD Spec" + (d.meta && d.meta.revision_text ? ", PD " + d.meta.revision_text : "");
      e.summary = (s.pass || 0) + " checks pass " + (s.fail || 0) + " fail";
    } else if (rd.kind === "pdcaps") {
      var words = (d.pdos || []).map(function (p) { return p.raw >>> 0; });
      if (words.length) e.fp = fingerprint(words, d.spec_rev || 0);
      e.title = "Offers"; e.summary = words.length + " PDOs";
    } else e.title = (rd.view && rd.view.header && rd.view.header.title) || KIND_WORD[rd.kind] || rd.kind;
    return e;
  }

  // ---- sharing --------------------------------------------------------------------------------------------------------------------
  // The text a K2 QR carries, from a pasted link, a #fragment or the bare text: "2c.AbC..." or the K2: frame lines. null when none.
  // A part of a two-part link ("1s12.<...>", docs/features/QR_SHARE.md) is its fragment. Several part links (one per line, pasted) that make
  // one record are that record's one-code text; else their fragments one per line, which /r/ gathers (docs/site/r/view.js).
  var PART_TEXT = /^\d[a-zA-Z][1-9][2-9]\.[A-Za-z0-9_\-]*$/;
  function partText(line) {
    var l = String(line).trim(), at = l.indexOf("#");
    if (at >= 0) l = l.slice(at + 1).trim();
    return PART_TEXT.test(l) ? l : null;
  }
  function shareText(text) {
    var s = String(text === undefined || text === null ? "" : text).trim();
    if (!s) return null;
    var lines = s.split(/\r?\n/).map(function (l) { return l.trim(); }).filter(Boolean), parts = lines.map(partText);
    if (parts.every(Boolean)) {
      try { return C().joinParts(parts.map(C().splitPart)); } catch (e) { return parts.join("\n"); }   // a part missing, or two runs
    }
    if (/^K2:/m.test(s) && !/#/.test(s.split("\n")[0])) return s.split(/\r?\n/).map(function (l) { return l.trim(); }).filter(Boolean).join("\n");
    var at = s.indexOf("#");
    if (at >= 0) s = s.slice(at + 1).trim();
    else if (/^https?:\/\//i.test(s)) return null;
    if (/^K2:/.test(s)) return s;
    if (/^K2B\.s\.[A-Za-z0-9_\-]+$/.test(s)) return s;
    return /^\d[a-zA-Z]\.[A-Za-z0-9_\-=]*$/.test(s) ? s : null;
  }
  // The /r/ address of a share text (a K2: frame text goes in the fragment too: card.js splitLink reads both).
  function linkFor(text, base) {
    var b = String(base || "https://yarost12.github.io/open-k2-firmware/r/").replace(/#.*$/, "");
    return b + "#" + (/\n/.test(text) ? text.split("\n")[0] : text);
  }

  // An offers QR record (records.js "pdcaps": words as "0x..." text, the message header) as the offers table.
  function capsRecordHtml(d, n) {
    return offersHtml({ words: (d.pdos || []).map(function (p) { return Number(p.raw) >>> 0; }), rev: d.spec_rev || 0,
      header: d.header === undefined || d.header === null ? null : Number(d.header), narrow: n });
  }


  // ---- the site's /chargers/ pages: one file per charger (tools/web/chargerfile.js), {lists: [one entry per exported PDO list:
  // card, steps, deep, lists (the sibling list sidecars), pdspec, exported]} ----------------------------------------------------
  function chargerName(card) { return C().title(card).replace(/ N\d+$/, ""); }
  // A tally cell: pass, [caution], fail, skip, [note]; one element so the cell's flex keeps the spaces, each count unbroken (narrow: one a line).
  function tallyText(t, n, none, unit) {
    if (!t) return dim(none || "not run");
    var c = [(unit ? units(t.pass || 0, unit) : t.pass || 0) + " pass"].concat(t.caution ? ['<span class="k-u-cau">' + t.caution + " caution</span>"] : [],
      [t.fail ? '<span class="k-u-err">' + t.fail + " fail</span>" : "0 fail", (t.skip || 0) + " skip"], t.unverified ? [units(t.unverified, "note")] : []);
    return n ? c.map(function (x) { return "<div>" + x + "</div>"; }).join("") : '<span class="r-tly">' + c.map(function (x) { return "<span>" + x + "</span>"; }).join(" ") + "</span>";
  }
  function addTally(a, b) {
    if (!b) return a;
    a = a || { pass: 0, caution: 0, fail: 0, skip: 0, unverified: 0 };
    ["pass", "caution", "fail", "skip", "unverified"].forEach(function (k) { a[k] += b[k] || 0; });
    return a;
  }
  function listWatts(e) {
    var c = e.card || {}, words = (c.list && c.list.pdos) || [];
    if (!words.length) return c.pdp_w || 0;
    var w = pdpOf(words.map(pdoDecode));
    return lacksEpr(c, words) ? Math.max(w, c.pdp_w || 0) : w;
  }
  function listRev(e) {
    var sp = e.pdspec;
    return sp && sp.meta && sp.meta.revision_text ? "PD " + sp.meta.revision_text : C().pdRevision((e.card || {}).spec_rev);
  }
  // One index row, all read from the file: the first list's K2 title and VID:PID (or brand), its PD revision (the PD Spec run's,
  // else the card's header field), the best offer over the lists, each part's tally summed over the lists, the newest export.
  // A list's PD Spec run as kept in the file, read at today's rule tables (k2proto pdSpecRejudgeRun, as the K2 judges a stored run); the
  // file itself is left as it is.
  function specOf(e) {
    var l = (e.card || {}).list;
    return e.pdspec && P().pdSpecRejudgeRun ? P().pdSpecRejudgeRun(e.pdspec, l && l.pdos) : e.pdspec || null;
  }
  function chargerRow(f) {
    var all = f.lists || [], ls = equalGroups(all).map(function (g) { return all[g[0]]; });   // equal-result lists count once
    var c = (ls[0] || {}).card || {}, newest = ls[0] || {}, r = { test: null, spec: null, w: 0, noSteps: 0 };
    ls.forEach(function (e) {
      var st = stepTally(e.steps, e.card);
      r.test = addTally(r.test, st);
      if (!st) r.noSteps++;
      r.spec = addTally(r.spec, e.pdspec ? specOf(e).tally : null);
      r.w = Math.max(r.w, listWatts(e));
    });
    all.forEach(function (e) { if ((e.exported || "") > (newest.exported || "")) newest = e; });
    var nc = newest.card || {}, m = f.meta || {}, ports = m.ports || null;   // the ports the charger has (the form), never guessed from the lists
    // the user's brand + model when the file has them (the form, the host flags), else the K2's title, said so on the page
    // VID:PID: the charger's ACKed Discover Identity first (any list's), else the card's own header fields
    var ack = ls.map(function (e) { return (e.card || {}).identity; }).filter(function (i) { return i && i.outcome === "ack" && realVid(i.vid); })[0];
    var id = ack ? hex4(ack.vid) + ":" + hex4(ack.pid || 0) : realVid(c.vid) ? hex4(c.vid) + ":" + hex4(c.pid || 0) : c.brand || "";
    return { name: m.brand && m.model ? m.brand + " " + m.model : chargerName(c), fromK2: !(m.brand && m.model), meta: m, ports: ports, id: id, rev: ls.length ? listRev(ls[0]) : "",
             lists: ls.length, w: r.w, test: r.test, noSteps: r.test ? r.noSteps : 0, spec: r.spec, exported: newest.exported || "", fw: fwOf(nc) || fwOf(newest.pdspec) || fwOf(nc.pd_spec) || cardFw(nc) };
  }
  // The ports the charger has (file.meta.ports, chargerfile.js PORTS_ON): "2C1A" -> 3, "4" -> 4; null when not one.
  function portsCount(s) {
    if (typeof s !== "string" || !/^(?:[1-9]|1[0-6]|[1-9]C(?:[1-9]A)?|[1-9]A)$/.test(s)) return null;
    return /[CA]/.test(s) ? s.match(/\d+/g).reduce(function (a, d) { return a + Number(d); }, 0) : Number(s);
  }
  // "3 ports", the page adds the kinds: "3 ports (2C1A)"; null when the file does not say.
  function portsText(p, kinds) {
    var n = portsCount(p);
    return n === null ? null : n + (n === 1 ? " port" : " ports") + (kinds && /[CA]/.test(p) ? " (" + p + ")" : "");
  }
  // The steps summed over the lists that hold them; a list without steps is said, never summed as zero.
  function testCell(r, n) {
    var gap = r.noSteps ? r.noSteps + (r.noSteps === 1 ? " list" : " lists") + " without steps" : "";
    if (!gap) return tallyText(r.test, n, "no steps", "step");
    return n ? tallyText(r.test, n, null, "step") + '<div class="k-dim">' + esc(gap) + "</div>" : "<div>" + tallyText(r.test, n, null, "step") + '<div class="k-dim">' + esc(gap) + "</div></div>";
  }
  // list: [{slug, file}] (file null when it did not load); o: {narrow, href(slug)}.
  function chargersHtml(list, o) {
    o = o || {};
    var n = !!o.narrow, href = o.href || function (s) { return "?c=" + encodeURIComponent(s); };
    if (!list.length) return sec("Chargers", "none yet", '<p class="r-welcome">No charger has been exported yet: publish one from the dashboard (Charger library, Publish).</p>');
    var rows = list.map(function (x) {
      var a = '<a class="r-lnk" href="' + esc(href(x.slug)) + '">';
      if (!x.file) return n ? [a + esc(x.slug) + "</a>", dim("did not load"), ""] : [a + esc(x.slug) + "</a>", dim("did not load"), "", "", "", "", "", ""];
      var r = chargerRow(x.file), name = a + esc(r.name) + "</a>", pt = portsText(r.ports);
      // the ports: plain when the file says, its absence dim
      var lw = r.lists > 1 ? r.lists + " lists, " : "", lp = pt ? (lw ? dim(lw) : "") + esc(pt) : dim(lw + "ports not given");
      if (n) return [name + '<div class="k-dim">' + esc([r.id, r.rev, r.w ? r.w + "W" : ""].filter(Boolean).join(", ")) + "</div><div>" + lp + "</div>", testCell(r, true), tallyText(r.spec, true, null, "check")];
      return ["<div>" + name + "<div>" + lp + "</div></div>", r.id ? esc(r.id) : dim("none"), r.rev ? esc(r.rev) : dim("n/a"), r.w ? esc(r.w + "W") : dim("n/a"), testCell(r, false), tallyText(r.spec, false, null, "check"),
              r.exported ? esc(r.exported) : dim("n/a"), r.fw ? esc(r.fw) : dim("unknown")];
    });
    return sec("Chargers", list.length + (list.length === 1 ? " charger" : " chargers"), tbl(n ? "r-chn" : "r-chw",
      n ? ["charger", "test steps", "spec checks"] : ["charger", "VID:PID", "PD", "best offer", "charger test steps", "PD Spec checks", "exported", "firmware"], rows));
  }
  // The list from the steps' raw words when the card's list sidecar is gone: a step names its PDO by position, so only the positions
  // some step asked are known. The card's fingerprint (report_card::fingerprint, over the SPR Source_Caps) proves the SPR part whole;
  // in an EPR list (over 7 objects) the SPR slots after it, up to 7, are then the empty padding. null when no step carries a word.
  function capsFromSteps(card, steps) {
    var at = [], clash = [];
    (steps || []).forEach(function (s) {
      if (!(s.group === 0 && s.pos > 0 && s.pdo)) return;
      var w = s.pdo >>> 0, i = s.pos - 1;
      if (at[i] !== undefined && at[i] !== w && clash.indexOf(s.pos) < 0) clash.push(s.pos);   // two lists in one run: never merged
      at[i] = w;
    });
    clash.forEach(function (p) { delete at[p - 1]; });
    if (!at.length) return null;
    var n = Math.max(card.pdos || 0, at.length), spr = 0, fp = String(card.fp || "").toUpperCase();
    while (spr < Math.min(n, 7) && at[spr] !== undefined) spr++;
    var whole = !!fp && spr > 0 && [false, true].some(function (alt) { return fingerprint(at.slice(0, spr), card.spec_rev || 0, alt) === fp; });
    var words = [], missing = [];
    for (var i = 0; i < n; i++) {
      if (at[i] !== undefined) words.push(at[i]);
      else if (whole && n > 7 && i >= spr && i < 7) words.push(0);
      else { words.push(null); missing.push(i + 1); }
    }
    return { words: words, missing: missing, whole: whole, spr: spr, clash: clash };
  }
  // A list kept without the EPR part (a K2 before 1.4.3 kept only the SPR Source_Caps) of a run whose card counts more than 7 PDOs: the
  // SPR words from the list (fingerprint-checked), the empty padding up to 7, the EPR positions from the steps' raw words. null: not that case.
  function eprFromSteps(c, words, steps) {
    if (words.length > 7 || (c.pdos || 0) <= 7 || !fpMatches(words, c)) return null;
    var spr = sprWords(words), d = capsFromSteps(c, steps), out = spr.slice(), missing = [];
    while (out.length < 7) out.push(0);
    for (var i = 7; i < c.pdos; i++) {
      var w = d && d.words[i] !== undefined ? d.words[i] : null;
      out.push(w);
      if (w === null) missing.push(i + 1);
    }
    return { words: out, spr: spr.length, missing: missing };
  }
  function listOffersHtml(c, steps, sp, sib, n) {
    var words = (c.list && c.list.pdos) || [];
    var lists = sib.length > 1 ? sib.map(function (t) { return { n: t.n, cls: t.cls, w: t.w, pdos: t.n, card: "#" + t.no, self: t.no === c.no, listed: !!t.listed }; }) : null;
    var cardPdp = c.pdp_w ? { w: c.pdp_w, src: "from the card" } : null;
    var m = words.length ? eprFromSteps(c, words, steps) : null;
    if (m) {
      var epr = "PDO 8" + (c.pdos > 8 ? "-" + c.pdos : "");
      var how = "PDOs 1-" + m.spr + " are the card's PDO list and match its fingerprint." + (m.spr < 7 ? " " + (m.spr + 1 === 7 ? "PDO 7 is" : "PDOs " + (m.spr + 1) + "-7 are") + " the empty slot before EPR." : "") +
        " The list was kept without its EPR part" + (m.missing.length === c.pdos - 7 ? ", and no step asked for " + epr + "." : ", so " + epr + " comes from the steps' raw words." + (m.missing.length ? " No step asked for PDO " + m.missing.join(", ") + "." : ""));
      return sec("Offers source", "the list and the steps", '<div class="r-welcome">' + esc(how) + "</div>") +
        offersHtml({ words: m.words, rev: c.spec_rev || 0, header: null, narrow: n, spec: sp, fp: c.fp, pdp: cardPdp, lists: lists });
    }
    // a whole list: the fingerprint row is the card's when the list's SPR part is (a DRD-flipped listing included)
    if (words.length) return offersHtml({ words: words, rev: c.spec_rev || 0, header: null, narrow: n, spec: sp, fp: fpMatches(words, c) ? c.fp : null,
      pdp: lacksEpr(c, words) ? cardPdp : null, lists: lists, listed: !!c.list.listed });
    var d = capsFromSteps(c, steps), spec = sp ? " The PD Spec run stores no PDO words." : "";
    if (!d) return sec("Offers", "not recorded", hint("The card holds no PDO list and no step carries a PDO word." + spec));
    var lost = d.missing.filter(function (p) { return d.clash.indexOf(p) < 0; });
    var why = d.clash.length ? "The steps carry two words for PDO " + d.clash.join(", ") + ", so it is unknown." + (lost.length ? " No step asked for PDO " + lost.join(", ") + "." : "")
      : d.missing.length ? "No step asked for PDO " + d.missing.join(", ") + "."
      : d.whole ? "PDOs 1-" + d.spr + " match the card's fingerprint." + (d.words.length > 7 && d.spr < 7 ? " " + (d.spr + 1 === 7 ? "PDO 7 is" : "PDOs " + (d.spr + 1) + "-7 are") + " the empty slot before EPR." : "")
      : "These words are unchecked because the card's fingerprint does not match.";
    return sec("Offers source", "the steps", '<div class="r-welcome">' + esc("The card's PDO list was not recorded. These are the raw words its steps carry. " + why + spec) + "</div>") +
      offersHtml({ words: d.words, rev: c.spec_rev || 0, header: null, narrow: n, spec: sp, fp: c.fp, pdp: c.pdp_w ? { w: c.pdp_w, src: "from the card" } : null });
  }
  // The charger's own Discover Identity (the charger test asks it, card.identity): VID:PID with the USB-IF registrant's name (vendors.js),
  // XID and certification, bcdDevice, product type; else the outcome in words. A file from before the field: not recorded.
  var ID_WORDS = { nak: "NAK: the charger refuses the question", busy: "BUSY: the charger did not answer then", "not-supported": "Not_Supported",
                   reject: "Reject", wait: "Wait", "no-reply": "no reply", "tx-fail": "not delivered (no GoodCRC)",
                   reset: "the charger reset during the query", stopped: "cut short by the run", "not-asked": "not asked in this run",
                   resumed: "not asked (a resumed run)" };
  function identityHtml(i) {
    if (!i) return sec("Charger identity", "not recorded", hint("An older export without Discover Identity"));
    if (i.outcome !== "ack") return sec("Charger identity", ID_WORDS[i.outcome] ? "not answered" : "", rowsHtml([{ label: "Discover Identity", value: ID_WORDS[i.outcome] || i.outcome }]));
    if (i.vid === null) return sec("Charger identity", "answered", rowsHtml([{ label: "Discover Identity", value: "ACK with no VDOs" }]));
    var brand = C().BRANDS[i.vid], rows = [{ label: "VID:PID", value: realVid(i.vid) ? hex4(i.vid) + (i.pid !== null ? ":" + hex4(i.pid) : "") + (brand ? " (" + brand + ")" : "") : "none" }];
    if (i.xid !== null) rows.push({ label: "XID", value: i.xid ? i.xid + " (USB-IF certified)" : "none (not certified)" });
    if (i.bcd !== null) rows.push({ label: "bcdDevice", value: hex4(i.bcd) });
    rows.push({ label: "Product type", value: [i.dfp, i.ufp].filter(Boolean).join(" / ") || "not given" });
    return sec("Charger identity", "Discover Identity", rowsHtml(rows));
  }
  // A list's test setup as the user told it (the issue form): the port and the other ports, the cable, notes.
  function setupHtml(lm, same) {
    if (!lm || !Object.keys(lm).length) return sec("Test setup", "not given", hint("No port, cable or notes were given for this list"));
    if (same) return sec("Test setup", "ports tested separately", '<div class="r-hw">' + esc(same) + "</div>" + setupRows(lm));
    return sec("Test setup", "as the tester told it", setupRows(lm));
  }
  function setupRows(lm) {
    var port = lm.port ? "Port " + lm.port : "Port not given";
    port += lm.other_ports === true ? ", other ports loaded: " + lm.other_ports_what : lm.other_ports === false ? ", other ports idle" : "";
    var v = lm.variant || {}, vt = [v.version ? "version " + v.version : "", v.model_no ? "model number " + v.model_no : "", v.link ? "link " + v.link : ""].filter(Boolean);
    return rowsHtml([{ label: "Port", value: port }, { label: "Cable used", value: lm.cable_used || "not given" }]
      .concat(lm.notes ? [{ label: "Notes", value: lm.notes }] : [], vt.length ? [{ label: "Variant", value: vt.join(", ") + " (this list only, the charger's own facts are above)" }] : []));
  }
  // The charger header: the user's model number, version, link and label photo, or that the name is the K2's own.
  function chargerHead(r, o) {
    var m = r.meta, rows = [];
    if (r.fromK2) return hint("Name from the K2. The tester gave no brand or model");
    if (m.version) rows.push({ label: "Version", value: m.version });
    var out = rows.length ? rowsHtml(rows) : "";
    var link = m.link && /^https:\/\//.test(m.link) ? '<a class="r-lnk" href="' + esc(m.link) + '" rel="noopener noreferrer nofollow" target="_blank">' +
      esc(m.link.replace(/^https:\/\/(www\.)?/, "").replace(/\/.*$/, "")) + "</a>" : "";
    var ph = m.photo && /^label\.(png|jpg|webp)$/.test(m.photo) ? esc((o.base || "") + m.photo) : "";
    if (link || ph) out += '<div class="r-chead">' + (ph ? '<a class="r-photo" href="' + ph + '" target="_blank"><img src="' + ph + '" alt="Label of the charger" loading="lazy"></a>' : "") +
      (link ? '<div class="r-clink">Link: ' + link + "</div>" : "") + "</div>";
    return out;
  }
  // An imported list (chargerfile.js importedShape, tools/charger_import.py): rebuilt by hand from an old K2 backup and run logs, older test plan.
  // spec: the list's PD Spec run when it has one: its firmware (card.pd_spec.fw) is named too, each part with the build that ran it.
  function importedHtml(m, spec) {
    return alertb("caution", "IMPORTED", ["Imported from older firmware logs with an older test plan",
      "From " + m.from, "Charger test: firmware " + m.fw + ", tested " + m.date].concat(spec ? ["PD Spec: firmware " + (spec.fw || "unknown")] : [],
      m.note ? [m.note] : []));
  }
  // One list of a charger: its offers, the charger-test report (the card, its steps and Deep block) and its PD Spec report.
  function chargerListHtml(e, i, name, n, same) {
    var c = Object.assign({}, e.card || {}), sp = specOf(e), words = (c.list && c.list.pdos) || [], sib = e.lists || [];
    if (e.deep) c.deep = e.deep;
    if (sp) withWords(sp);   // the caps rules read the checks' words
    var w = listWatts(e);
    // the list's heading may wrap on a phone ("List 1: plain cable, 100W"), as the charger's own does
    var out = '<div class="r-idw r-chid"><div class="r-chn1">' + esc("List " + (i + 1) + (c.list ? ": " + c.list.cls + " cable" : "") + (w ? ", " + w + "W" : "")) +
      '</div><div class="r-chn2">' + esc(["card #" + c.no, c.level ? c.level + " run" : "", c.list && c.list.listed ? c.list.n + " PDOs, " + LISTED : "", e.exported ? "exported " + e.exported : ""].filter(Boolean).join(", ")) + "</div></div>";
    if (e.imported) out += importedHtml(e.imported, e.pdspec ? c.pd_spec || {} : null);
    out += setupHtml(e.meta, same);
    out += identityHtml(c.identity);
    out += listOffersHtml(c, e.steps, sp, sib, n);
    out += sec(K.TEST_NAMES.chg, "card #" + c.no, "") + cardReportHtml(c, { tier: "full", narrow: n, inList: true, cardSteps: e.steps || null });
    out += sp ? sec(K.TEST_NAMES.spec, "this list's run", "") + specReportHtml(sp, { tier: "full", narrow: n, charger: name, inList: true, provenance: true, provenanceFallback: c.pd_spec || null })
      : sec(K.TEST_NAMES.spec, "no run recorded", hint("No PD Spec run was exported with this list."));
    return out;
  }
  // Lists of one charger with truly equal results, tested on different ports (user 2026-12-08, the Anker IQ4 case): the same PDOs
  // (fingerprint) and identity, the same setup but the port, the same steps in order with the same verdict (alg, PDO position, target
  // and verdict; never the measured mV) and the same PD Spec verdict per check (or neither ran PD Spec). A list without steps is never
  // equal to one. -> [[list index, ...], ...] in file order; a group of one is a plain list.
  function equalKey(e) {
    var c = e.card || {}, m = e.meta || {}, sp = specOf(e), id = c.identity && c.identity.outcome === "ack" && realVid(c.identity.vid) ? hex4(c.identity.vid) + ":" + hex4(c.identity.pid || 0) : "";
    if (!e.steps || !e.steps.length || !m.port) return null;
    var setup = ["other_ports", "other_ports_what", "cable_used", "notes"].map(function (k) { return m[k] === undefined ? null : m[k]; });
    var v = m.variant || null;
    return JSON.stringify([String(c.fp || "").toUpperCase(), id, setup, v ? Object.keys(v).sort().map(function (k) { return [k, v[k]]; }) : null,
      e.steps.map(function (s) { return [s.alg, s.pos, s.mv, s.verdict]; }), sp ? (sp.checks || []).map(function (k) { return [k.key, k.verdict]; }) : null]);
  }
  function equalGroups(lists) {
    var out = [], at = {};
    (lists || []).forEach(function (e, i) {
      var k = equalKey(e), g = k !== null && at[k] !== undefined ? out[at[k]] : null;
      if (g && g.every(function (j) { return lists[j].meta.port !== e.meta.port; })) return g.push(i);
      if (k !== null && at[k] === undefined) at[k] = out.length;
      out.push([i]);
    });
    return out;
  }
  // A charger's page: a heading, then every exported list stacked. o: {narrow, raw (the JSON's address)}.
  function chargerHtml(f, o) {
    o = o || {};
    var n = !!o.narrow, r = chargerRow(f);
    // the charger's own heading may wrap: a real model name is longer than a K2 title
    var out = '<div class="r-idw r-chid"><div class="r-chn1">' + esc(r.name) + '</div><div class="r-chn2">' + esc([r.meta.model_no || "", r.id, r.rev, r.w ? "best " + r.w + "W" : "", r.lists + (r.lists === 1 ? " list" : " lists"), portsText(r.ports, true) || "ports not given"].filter(Boolean).join(", ")) + "</div></div>" + chargerHead(r, o);
    equalGroups(f.lists).forEach(function (g, i) {
      var e = f.lists[g[0]];
      if (g.length === 1) return (out += chargerListHtml(e, i, r.name, n));
      var ls = g.map(function (j) { return f.lists[j]; }), ports = ls.map(function (x) { return x.meta.port; });
      out += chargerListHtml(Object.assign({}, e, { meta: Object.assign({}, e.meta, { port: ports.join("/") }) }), i, r.name, n,
        "Ports " + ports.slice(0, -1).join(", ") + " and " + ports[ports.length - 1] + " were tested separately with equal results (cards " +
        ls.map(function (x) { return "#" + x.card.no; }).join(", ") + "). The offers, identity, step verdicts and PD Spec verdicts are the same, so the page shows them once.");
    });
    if (o.raw) out += '<p class="r-foot"><a href="' + esc(o.raw) + '">The raw JSON</a> of this page.</p>';
    return out;
  }

  // ---- results read from the K2 as share texts ------------------------------------------------------------------------------------
  var B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  function b64url(b) {
    var s = "";
    for (var i = 0; i < b.length; i += 3) {
      var n = (b[i] << 16) | ((b[i + 1] || 0) << 8) | (b[i + 2] || 0);
      s += B64[(n >> 18) & 63] + B64[(n >> 12) & 63] + (i + 1 < b.length ? B64[(n >> 6) & 63] : "") + (i + 2 < b.length ? B64[n & 63] : "");
    }
    return s;
  }
  function unb64url(s) {
    var out = [], acc = 0, bits = 0;
    for (var i = 0; i < s.length; i++) {
      var v = B64.indexOf(s[i]);
      if (v < 0) continue;
      acc = (acc << 6) | v; bits += 6;
      if (bits >= 8) { bits -= 8; out.push((acc >> bits) & 255); }
    }
    return new Uint8Array(out);
  }
  // A card the K2 sent over the link (its payload) as the version-1 link text "1c.<record>", the text its QR would carry:
  // 0xA6, type 4, length, 0, payload, CRC-16 (docs/features/QR_SHARE.md). /r/ and every K2 link reader take it.
  function cardText(payload) {
    var n = payload.length, rec = new Uint8Array(n + 6);
    rec[0] = 0xA6; rec[1] = 4; rec[2] = n; rec[3] = 0; rec.set(payload, 4);
    var c = C().crc16(rec, n + 4);
    rec[n + 4] = c & 255; rec[n + 5] = c >> 8;
    return "1c." + b64url(rec);
  }
  // A PD Spec result blob read from the K2 (it holds more than the QR record): "K2B.s.<blob>". The dashboard and /r/ read it.
  function blobText(blob) { return "K2B.s." + b64url(blob); }
  // The {kind, data, view} of a saved text: a K2 link text (K2Records.read) or a blob text.
  function readEntry(text) {
    if (/^K2B\.s\./.test(text)) return { version: "b", letter: "s", kind: "pdspec", data: P().decodePdSpecBlob(unb64url(text.slice(6))), view: null };
    return (typeof K2Records !== "undefined" ? K2Records : require("../../docs/site/r/records.js")).read(text);
  }

  return {
    esc: esc, WHY: WHY, VWORD: VWORD, vcell: vcell, tbl: tbl, kv: kv, sec: sec, hint: hint, tally: tally, vband: vband, alertb: alertb,
    withWords: withWords, groupsOf: groupsOf, specReportHtml: specReportHtml, curvesHtml: curvesHtml,
    chartSvg: chartSvg, curveSvg: curveSvg, errBandSvg: errBandSvg,
    pdoDecode: pdoDecode, fingerprint: fingerprint, rdoDerived: rdoDerived, pdpOf: pdpOf, capsRules: capsRules, offersHtml: offersHtml, capsRecordHtml: capsRecordHtml,
    cardReportHtml: cardReportHtml, cardWireRows: cardWireRows, cardNotes: cardNotes, handoverWarning: handoverWarning, stepRows: stepRows, stepTally: stepTally, stepsOf: stepsOf, stepBand: stepBand, stepExtras: stepExtras, readingText: readingText, ufcsModeText: ufcsModeText, ALG: ALG, miNote: miNote, cardGridLines: cardGridLines, cardGridHtml: cardGridHtml, stepsTable: stepsTable, stepBoxHtml: stepBoxHtml, sectionHtml: sectionHtml, viewHtml: viewHtml,
    windowOf: windowOf, compareChecks: compareChecks, compareHtml: compareHtml, compareCardsHtml: compareCardsHtml,
    chargersOf: chargersOf, historyHtml: historyHtml, KIND_WORD: KIND_WORD, shareText: shareText, partText: partText, entryOf: entryOf, groupTally: groupTally, linkFor: linkFor, cardText: cardText, blobText: blobText, readEntry: readEntry, b64url: b64url, unb64url: unb64url, hex8: hex8, fv: fv, fa: fa,
    fwOf: fwOf, cableSeenText: cableSeenText, cableIdText: cableIdText, provenanceRows: provenanceRows, chargerRow: chargerRow, equalGroups: equalGroups, portsCount: portsCount, chargersHtml: chargersHtml, chargerHtml: chargerHtml, identityHtml: identityHtml
  };
})();
if (typeof module !== "undefined" && module.exports) module.exports = K2Report;
