// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// K2Kit: the dashboard's share of the K2's own UI language (docs/ui/UI_SYSTEM.md), as small self-contained renderers.
// Each returns an HTML string from plain data and knows no page: the look comes from tools/web/k2kit.css (custom
// properties named after the device tokens, light and dark in one place). Embedded into k2.html by
// tools/web/sync_proto.py; keep it free of a literal script-close tag.
//
//   verdictCellHtml({verdict, label, current?, title?})          one VerdictCell
//   resultGridHtml([{label, section?, cells: [cell...]}], opts?)  the ResultGrid: label column, cells, brackets
//   bracketRuns(cells)                                            the bracket spans under a row's cells
//   kvTableHtml([{label, value, level?}], {footer, tone})         the KvTable (hairline rows, dim key, mono value) and
//                                                                 its tone-filled footer band; level caution|error colours the value
//   rowListHtml(rows, {selected, focus, name})                    the RowList: square markers, one focused row shows its note line
//   actionCellHtml({id, label, state, leftMs, armedLabel, reason}) the ActionCell: idle, armed (amber, draining bar), busy, disabled
//   alertBandHtml({tone, text})                                   the AlertBand (the tone-filled band, role alert for error and caution)
//   stripHtml() / stripFields(st)                                 the live strip (V, A, W, flow arrow, mWh, timer, PD text, live/LAST) and its values
//   railHtml({cur, arg, full, tails})                             the page rail (the K2's ring, the places under Link, Settings, web-only Terminal)
//   navRowsHtml(rows) / sectionHeadHtml / nwPageHtml / offScreenHtml  link rows, a section header, the not-on-web page, the not-connected screen
//
// The interaction logic is pure and takes the clock as an argument (a test needs no timers):
//   armPress / armExpire / armLeftMs / armCancel   the device's arm-then-confirm: the first press arms (5 s window), the second fires
//   footerState({connected, error, armed, leftMs, info})  what the footer band says: not connected, error, armed, info, in that order
//   snapMv / stepMv / clampMa / pdoRows            the PD set point maths and the PDO list model, capped at the unit's request ceiling (36 V default)
//   pdStep / pdSelection / contractView            the stepper buttons, the selected row, the contract KvTable rows
//   errorText(e, what)                             a failure in plain words for the footer (never a status code)
//   messageTableHtml                               the recent PD messages
//   fcOffers / fcNeedsConfirm / fcDetected         what fast charge the page offers: QC at or below 12 V, never a VOOC family trigger
//   fcSelection / fcStepLevel                      the picked protocol and level, and one step through an offer's levels
//   ROUTES / routeFor / routeArg / pageTitle       the dashboard's pages; the old #live, #pd, #cables, #device, #term, #triggers addresses still open
//   parentOf / sectionOf                           the back crumb's page and the ring row a page belongs to
//   actCell / stepperHtml                          a page action as an ActionCell, and the stepper buttons (data-step)
//   SPEC_FAMILY_NOTES / specFamilyMask / specProgress   the PD Spec Check family boxes, the mask they send, the progress line
//   savedRows / cardRows / unmatchedView           the saved-cable and charger-card RowLists, the held-back e-marker replies
//   fmtV / fmtA / fmtW                             voltage, current and power text
//   busyNew / busyBegin / busyEnd / busyView ...   the one loading indicator: ref-counted, shown after 250 ms, held 300 ms, amber on a stall
//
// verdict is one of pending running pass fail none skip stopped partial (the device's Verdict enum), plus unverified (the PD
// Spec Check's inferred limits: a 1 px amber outline, no fill, and the word in its label). Colour never carries it alone: pass and
// fail differ in fill and ink, skip strikes the volts, running adds a dot, none and stopped have no fill.
var K2Kit = (function () {
  var VERDICTS = ["pending", "running", "pass", "fail", "none", "skip", "stopped", "partial", "unverified"];
  function esc(s) {
    return String(s === undefined || s === null ? "" : s).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");
  }
  function verdictOf(c) { return VERDICTS.indexOf(c.verdict) >= 0 ? c.verdict : "pending"; }
  // One cell. The label is the volts (struck when skipped); the current belongs to the bracket row, not the cell.
  function verdictCellHtml(c, style) {
    var v = verdictOf(c), speak = v === "none" ? "" : " " + v;
    return '<div class="k-vc k-' + v + (c.live ? " k-vc-live" : "") + (c.dim ? " k-vc-dim" : "") + '" role="img" aria-label="' + esc((c.kind && KINDS[c.kind] && c.label.indexOf(KINDS[c.kind]) !== 0 ? KINDS[c.kind] + " " : "") + c.label + speak + (c.live ? " live contract" : "")) + '"' +
      (c.steps && c.steps.length ? ' data-steps="' + esc(c.steps.join(",")) + '"' : "") +
      (c.title ? ' title="' + esc(c.title) + '"' : "") + (style ? ' style="' + style + '"' : "") + ">" +
      '<span class="k-vl">' + esc(c.label) + "</span>" + (v === "running" || c.live ? '<i class="k-dot"></i>' : "") + "</div>";
  }
  // One bracket per run of consecutive cells with the same non-empty current: [{from, to, text}] (cell indexes).
  function bracketRuns(cells) {
    var runs = [];
    for (var i = 0; i < cells.length; i++) {
      var cur = cells[i].current;
      if (!cur) continue;
      var last = runs[runs.length - 1];
      if (last && last.to === i - 1 && last.text === cur) last.to = i;
      else runs.push({ from: i, to: i, text: cur });
    }
    return runs;
  }
  // The ResultGrid. Lines: [{label, section, cells}]. A line with a section flag starts under a 2 px rule; a line
  // with no label continues the row above it (no rule between them: one unit reads as one block). opts.cls adds a class
  // to the grid (a page sizes it, the kit does not). The section class is k-rg-sec: .k-sec is the page's section box.
  function resultGridHtml(lines, opts) {
    var out = '<div class="k-rg' + (opts && opts.cls ? " " + esc(opts.cls) : "") + '">';
    lines.forEach(function (ln, i) {
      var cells = ln.cells || [], runs = bracketRuns(cells);
      // a wrapped line of the unit above (no label; a PD block's wrap repeats its badge); a range line (PPS/AVS cells) is its own
      var cont = i > 0 && (ln.cont || !ln.label && !ln.fc) && !ln.mark && (!ln.kind || ln.kind === lines[i - 1].kind) &&
        !cells.some(function (c) { return c.kind; });
      out += '<div class="k-rg-row' + (ln.section ? " k-rg-sec" : "") + (cont ? " k-rg-cont" : "") + (runs.length ? " k-two" : "") + '">' +
        '<div class="k-rg-label">' + (ln.fc ? fcBadgeHtml(ln.fc) : ln.kind ? kindBadgeHtml(ln.kind, ln.kindOff) : esc(ln.label || "")) +
          (ln.mark ? '<span class="k-rg-s k-mk-' + esc(ln.mark) + '">+Sweep</span>' : "") + "</div>" +   // a deep sweep ran: "PPS +Sweep", "SCP +Sweep" in the worst sweep's tone
        '<div class="k-rg-cells" style="--k-n:' + Math.max(cells.length, 1) + '">';
      cells.forEach(function (c, i) { out += verdictCellHtml(c, "grid-column:" + (i + 1)); });
      runs.forEach(function (r) {
        out += '<div class="k-br" style="grid-column:' + (r.from + 1) + " / " + (r.to + 2) + '">' + esc(r.text) + "</div>";
      });
      out += "</div></div>";
    });
    return out + "</div>";
  }
  // The KvTable: one hairline-ruled row per pair, the key dim, the value in the mono face. level is an exception colour only
  // (caution, error); the value also carries the level word (the row's word, else LOW / TIGHT) so colour is never the only cue.
  // The footer is the device's tone band (info, ok, caution, error).
  function kvTableHtml(rows, opts) {
    var out = '<div class="k-kv' + (opts && opts.cls ? " " + esc(opts.cls) : "") + '">';
    rows.forEach(function (r) {
      var lv = r.level === "caution" || r.level === "error" ? r.level : "";
      out += '<div class="k-kv-row' + (lv ? " k-" + lv : "") + '"><span class="k-kv-k">' + (r.kind ? kindBadgeHtml(r.kind, r.kindOff) : esc(r.label)) + '</span>' +
        '<span class="k-kv-v">' + (r.html !== undefined ? r.html : esc(r.value)) + (lv ? ' <b class="k-kv-w">' + esc(r.word || (lv === "error" ? "LOW" : "TIGHT")) + "</b>" : "") + "</span></div>";
    });
    out += "</div>";
    if (opts && opts.footer) {
      var tone = ["ok", "caution", "error"].indexOf(opts.tone) >= 0 ? opts.tone : "info";
      out += '<div class="k-foot k-foot-' + tone + '">' + esc(opts.footer) + "</div>";
    }
    return out;
  }

  // ---- numbers ------------------------------------------------------------------------------------------------------------
  function fmtV(mv) { return (mv / 1000).toFixed(2); }
  function fmtA(ma) { return (ma / 1000).toFixed(2); }
  function fmtW(mv, ma) { var w = mv * ma / 1e6; return w >= 100 ? String(Math.round(w)) : w.toFixed(1); }

  // ---- arm then confirm ---------------------------------------------------------------------------------------------------
  // One arm at a time, like the device's single confirm window. st is null or {id, at}; every function returns a new state.
  var ARM_MS = 5000;
  function armPress(st, id, now) {
    if (st && st.id === id && now - st.at <= ARM_MS) return { st: null, fire: true };
    return { st: { id: id, at: now }, fire: false };
  }
  function armLeftMs(st, now) { return st ? Math.max(0, ARM_MS - (now - st.at)) : 0; }
  function armExpire(st, now) { return st && now - st.at > ARM_MS ? null : (st || null); }
  function armCancel() { return null; }

  // What the footer band says. A lost link wins, then an error, then an armed action, then plain information.
  function footerState(s) {
    if (!s.connected) return { tone: "caution", text: "Not connected. Connect the K2 first." };
    if (s.error) return { tone: "error", text: s.error };
    if (s.armed) {
      var sec = Math.max(1, Math.ceil((s.leftMs === undefined ? ARM_MS : s.leftMs) / 1000));
      return { tone: "caution", text: "Armed. Press again within " + sec + " s to " + s.armed + "." };
    }
    return { tone: "info", text: s.info || "Ready." };
  }

  // ---- PD set point -------------------------------------------------------------------------------------------------------
  var CEILING_MV = 36000;   // the default request ceiling (INA226); the page sets the connected unit's (setCeilingMv: 48 V INA228/237)
  var ceilingMv = CEILING_MV;
  function setCeilingMv(mv) { ceilingMv = mv > 0 ? mv : CEILING_MV; }
  function ceilingVText() { return String(ceilingMv / 1000); }
  var SAFE_MV = 5000;
  var STEP_MV = { pps: 20, avs: 100 };   // the RDO resolution of a programmable request
  function snapMv(type, mv, min, max) {
    var hi = Math.min(max, ceilingMv), step = STEP_MV[type] || 20;
    var v = Math.round(Math.min(Math.max(mv, min), hi) / step) * step;
    if (v > hi) v -= step;
    return Math.max(v, min);
  }
  function stepMv(pdo, cur, dir, coarse) {
    return snapMv(pdo.type, cur + (dir < 0 ? -1 : 1) * (coarse ? 1000 : 100), pdo.min_mv, pdo.max_mv);
  }
  function clampMa(ma, max) {
    if (!(ma > 0)) return max;
    return Math.min(max, Math.max(50, Math.round(ma / 50) * 50));
  }
  function needsConfirm(mv) { return mv > SAFE_MV; }
  // One RowList row per PDO. A programmable PDO is adjustable; a fixed PDO above the monitor ceiling and the PDO kinds the
  // remote does not request are disabled with the reason as the note. request is the default RDO to send for the row.
  function pdoRows(pdos) {
    return pdos.map(function (p, i) {
      var prog = p.type === "pps" || p.type === "avs", fixed = p.type === "fixed";
      var top = Math.min(p.max_mv, ceilingMv), row = {
        id: String(i + 1), label: String(i + 1), kind: pdoKind(Object.assign({ pos: i + 1 }, p)), type: p.type, adjustable: prog, disabled: false, note: "", top_mv: top,
        min_mv: p.min_mv, max_mv: p.max_mv, max_ma: p.max_ma,
        value: (p.min_mv === p.max_mv ? fmtV(p.max_mv) : fmtV(p.min_mv) + "-" + fmtV(p.max_mv)) + " V " + fmtA(p.max_ma) + " A"
      };
      if (!fixed && !prog) { row.disabled = true; row.note = p.type + " PDOs are not requested from here"; return row; }
      if (fixed && p.max_mv > ceilingMv) { row.disabled = true; row.note = "Above the " + ceilingVText() + " V the K2 can monitor"; return row; }
      var mv = 0;
      if (prog) mv = snapMv(p.type, p.min_mv <= SAFE_MV && SAFE_MV <= top ? SAFE_MV : p.min_mv, p.min_mv, p.max_mv);
      row.request = { pos: i + 1, mv: mv, ma: p.max_ma, confirm: needsConfirm(fixed ? p.max_mv : mv) };
      row.note = fixed ? "fixed, " + fmtW(p.max_mv, p.max_ma) + " W"
        : (p.type === "pps" ? "programmable" : "adjustable") + ", up to " + fmtV(top) + " V" + (top < p.max_mv ? " (capped at " + ceilingVText() + " V)" : "") +
          ", " + fmtA(p.max_ma) + " A";
      return row;
    });
  }
  // The request for a row at a chosen set point: a fixed PDO is requested as advertised (mv 0).
  function pdRequestFor(row, mv, ma) {
    var m = row.adjustable ? snapMv(row.type, mv, row.min_mv, row.max_mv) : 0;
    return { pos: Number(row.id), mv: m, ma: clampMa(ma, row.max_ma), confirm: needsConfirm(row.adjustable ? m : row.max_mv) };
  }

  // One set point button of the stepper. dir: mv+ mv- (100 mV), mv++ mv-- (1 V), ma+ ma- (250 mA). Fixed PDOs only move mA;
  // nothing leaves the PDO's own range, 50 mA is the floor. cur is {mv, ma}; a new object comes back.
  var MA_STEP = 250, MA_FLOOR = 50;
  function pdStep(row, cur, dir) {
    var mv = cur.mv, ma = cur.ma;
    if (/^mv/.test(dir)) {
      if (!row.adjustable) return { mv: mv, ma: ma };
      var big = dir.length === 4, up = dir.charAt(2) === "+";
      mv = snapMv(row.type, mv + (up ? 1 : -1) * (big ? 1000 : 100), row.min_mv, row.max_mv);
    } else if (dir === "ma+" || dir === "ma-") {
      ma = Math.min(row.max_ma, Math.max(MA_FLOOR, Math.round((ma + (dir === "ma+" ? MA_STEP : -MA_STEP)) / MA_FLOOR) * MA_FLOOR));
    }
    return { mv: mv, ma: ma };
  }
  // Which PDO row is selected: the user's pick while it can still be requested, else the row the contract holds, else the
  // first row that can be requested, else none.
  function pdSelection(rows, contract, picked) {
    var ok = function (id) { return rows.some(function (r) { return r.id === id && !r.disabled; }); };
    if (picked !== null && picked !== undefined && ok(picked)) return picked;
    if (contract && contract.held && ok(String(contract.pos))) return String(contract.pos);
    for (var i = 0; i < rows.length; i++) if (!rows[i].disabled) return rows[i].id;
    return null;
  }

  // The KvTable rows and tone footer for the contract the K2 holds (PD_TRIGGER_STATUS decoded).
  function contractView(s) {
    if (!s) return { rows: [{ label: "State", value: "-" }], tone: "info", footer: "No PD status yet." };
    var held = !!s.held, req = held || s.mv > 0 ? fmtV(s.mv) + " V " + fmtA(s.ma) + " A" + (s.epr ? " EPR" : "") : "-";
    var rows = [
      { label: "State", value: s.state },
      { label: "PDO", value: s.pos ? String(s.pos) : "-" },
      { label: "Requested", value: held && s.mv ? req : "-" },
      { label: "Power", value: held && s.mv ? fmtW(s.mv, s.ma) + " W" : "-" },
      { label: "Hard resets", value: String(s.hard_resets) }
    ];
    if (s.hard_resets > 0) { rows[4].level = "caution"; rows[4].word = "SEEN"; }
    var tone = "info", footer = "No contract held.";
    if (held) { tone = "ok"; footer = "Holding " + req + "."; }
    else if (s.state === "failed" || ["rejected", "wait-exhausted", "timeout", "tx-failed", "hard-reset", "epr-failed", "over-cap", "bad-choice", "not-offered"].indexOf(s.result) >= 0) {
      tone = "error"; footer = "Last request " + s.result + ".";
    }
    return { rows: rows, tone: tone, footer: footer };
  }

  // A failure the page met, in plain words for the footer band. what names the thing that was being done.
  function errorText(e, what) {
    var n = e && e.name;
    if (n === "RemoteTimeout") return "The K2 did not answer the request to " + what + ". Check the cable and try again.";
    if (n === "BootloaderDetected") return "The K2 is in its bootloader (DFU). Flash the firmware or replug it.";
    if (n === "RangeError") return e.message;
    if (n === "RemoteError") {
      var reason = /\(([^)]+)\)\s*$/.exec(e.message || "");
      switch (e.status) {
        case 1: return "This firmware does not have the command to " + what + ". Update the K2.";
        case 2: return "The K2 does not understand the request to " + what + ". The firmware and the page are different versions.";
        case 3: return "The K2 refused to " + what + (reason ? " (" + reason[1] + ")" : "") + ".";
        case 4: return "The K2 is busy and cannot " + what + " now. Wait for the running job to finish.";
        case 5: return "The K2 asks for a confirm to " + what + ". Press again to confirm.";
      }
    }
    return "Could not " + what + ": " + (e && e.message ? e.message : String(e));
  }

  // ---- device twins: the K2's Twins page words (src/ui/ui_twin.cpp entry_note) and Details rows (src/ui/twin_rows.cpp) ---------
  // A sink PDO word as the K2 decodes it (pd::decode_pdo): {type, min_mv, max_mv, max_ma, max_mw}.
  function sinkPdo(w) {
    var k = w >>> 30, s = w >>> 28 & 3;
    if (k === 0) return { type: "fixed", min_mv: (w >>> 10 & 1023) * 50, max_mv: (w >>> 10 & 1023) * 50, max_ma: (w & 1023) * 10, max_mw: 0 };
    if (k === 1) return { type: "battery", min_mv: (w >>> 10 & 1023) * 50, max_mv: (w >>> 20 & 1023) * 50, max_ma: 0, max_mw: (w & 1023) * 250 };
    if (k === 2) return { type: "variable", min_mv: (w >>> 10 & 1023) * 50, max_mv: (w >>> 20 & 1023) * 50, max_ma: (w & 1023) * 10, max_mw: 0 };
    if (s === 0) return { type: "pps", min_mv: (w >>> 8 & 255) * 100, max_mv: (w >>> 17 & 255) * 100, max_ma: (w & 127) * 50, max_mw: 0 };
    if (s === 1) return { type: "avs", min_mv: (w >>> 8 & 255) * 100, max_mv: (w >>> 17 & 511) * 100, max_ma: 0, max_mw: (w & 255) * 1000 };
    var i15 = (w >>> 10 & 1023) * 10, i20 = (w & 1023) * 10;
    return { type: "avs", min_mv: 9000, max_mv: i20 ? 20000 : 15000, max_ma: 0, max_mw: Math.max(15 * i15, 20 * i20) };
  }
  var TWIN_TAGS = { fixed: "Fixed", variable: "Var", battery: "Battery", pps: "PPS", avs: "AVS" };
  var TWIN_SVIDS = { 0x8087: "INTEL/TB", 0xFF00: "PD SID", 0xFF01: "DISPLAYPORT", 0x5FC9: "UFCS" };   // pd_vdm.cpp kSvids, then the vendors
  function pdoRange(p) { return p.type === "fixed" ? lvl(p.max_mv) + "V" : lvl(p.min_mv) + "-" + lvl(p.max_mv) + "V"; }
  function pdoAmps(p) { return p.type === "battery" || p.type === "avs" ? Math.floor((p.max_mw + 500) / 1000) + "W" : lvl(p.max_ma) + "A"; }
  // A PDO word (source or sink), or a decoded PDO, as a ResultGrid cell: volts or a range, the amps or watts in the bracket.
  function pdoWordCell(w, verdict) { var p = typeof w === "object" ? w : sinkPdo(w); return { verdict: verdict || "none", label: pdoRange(p), current: pdoAmps(p) }; }
  function twinLimWord(l) { return l === "charger" ? "charger" : l === "cable" ? "cable" : "device"; }
  // The list row's note: the prediction against the charger now on CC. pred null: no charger list; undefined: not read yet.
  function twinNote(pred) {
    if (pred === undefined) return "not read yet";
    if (!pred) return "no charger to predict from";
    if (pred.kind === "none") return "no contract, charger";
    if (pred.kind === "five_v") return "5V only, " + twinLimWord(pred.limiter);
    var got = Math.floor((pred.mw + 500) / 1000), want = Math.floor((pred.want_mw + 500) / 1000);
    var pw = TWIN_PROG_WORDS[pred.kind], head = pred.observed ? "asked " : pw ? pw + " up to " : "gets ";
    var s = head + (want > got ? got + " of " + want + "W, " + twinLimWord(pred.limiter) : got + (pred.limiter === "device" ? "W, device max" : "W, full"));
    var cut = s.lastIndexOf(", ");
    return s.length > 29 && cut >= 0 ? s.slice(0, cut) : s;   // the K2's note box: the longest forms ("EPR AVS up to 140W, device max") lose the limiter
  }
  // The programmable kinds' words (present.hpp prog_word); the K2's caution for an AVS APDO listed after a PPS one (predict.hpp rule 12).
  var TWIN_PROG_WORDS = { pps: "PPS", avs: "AVS", epr_avs: "EPR AVS" };
  var TWIN_AVS_LATE = "AVS listed after PPS: the device may not use it";
  // The list: name, the watts it would get (the K2 shows a marker), the note.
  function twinListRows(list, preds) {
    return list.map(function (t) {
      var p = preds ? preds[t.seq] : undefined;
      return { id: String(t.seq), label: t.name || "(unnamed)", value: p === undefined ? "" : !p ? "n/a" : p.kind === "none" ? "none" : p.kind === "five_v" ? "5V" : Math.floor((p.mw + 500) / 1000) + "W",
               note: twinNote(p) };
    });
  }
  // The sink PDOs as the K2's Details grid (twin_rows grid_row): PD up to 5 a line, the ranges 2 a line, volts with amps or watts.
  // o.plain: the kind as a text label (the badges stay on the Sink panel; Twins and Identify read text).
  function twinGridLines(pdos, o) {
    var kinds = [["fixed", "PD", 5], ["pps", "PPS", 2], ["avs", "AVS", 2], ["variable", "Var", 2], ["battery", "Bat", 2]], out = [];
    var eprs = o && o.epr || [];
    kinds.forEach(function (k) {
      var n = 0;
      (pdos || []).map(sinkPdo).forEach(function (p) {
        if (p.type !== k[0]) return;
        if (n % k[2] === 0) out.push({ label: n ? "" : k[1], kind: n || (o && o.plain) ? "" : kindOfWord(k[1]), section: !n && out.length > 0, cells: [] });
        out[out.length - 1].cells.push({ verdict: "none", label: pdoRange(p), current: pdoAmps(p) });
        n++;
      });
    });
    // The EPR objects (positions 8..): one "EPR" line, "28V" over "5A", or "15-36V" over "140W".
    if (eprs.length) out.push({ label: "EPR", kind: "", section: out.length > 0, cells: eprs.map(sinkPdo).map(function (p) { return { verdict: "none", label: pdoRange(p), current: pdoAmps(p) }; }) });
    return out;
  }
  function revText(r) { return "rev " + (r >>> 28) + "." + (r >>> 24 & 15) + " v" + (r >>> 20 & 15) + "." + (r >>> 16 & 15); }
  // The Details rows (KvTable), the K2's plus what its screen dropped: Position, the SVID numbers and each Mode's VDO.
  function twinDetailRows(t, vendors) {
    var rows = [], ufp = ["", "hub", "peripheral", "power bank"][t.id_hi >> 4 & 7], dfp = ["", "hub", "host", "charger"][t.id_hi & 7];
    rows.push({ label: "Learned", value: t.learned });
    rows.push({ label: "PD", value: t.revision ? revText(t.revision) : t.pd_rev === 2 ? "rev 3.x" : t.pd_rev === 1 ? "rev 2.0" : "not read" });
    rows.push({ label: "VID:PID", value: realVid(t.vid) ? hexw(t.vid, 4) + ":" + hexw(t.pid, 4) : t.vid || t.pid ? "none" : "not asked" });
    if (t.vid && vendors && vendors[t.vid]) rows.push({ label: "Vendor", value: vendors[t.vid] });
    if (ufp) rows.push({ label: "UFP", value: ufp });
    if (dfp) rows.push({ label: "DFP", value: dfp });
    if (!t.pdos.length) rows.push({ label: "Sink caps", value: "not asked" });
    else if (sinkPdo(t.pdos[0]).type === "fixed" && t.pdos[0] & 1 << 28) rows.push({ label: "Needs", value: "more than 5V" });
    if (t.request) {
      var src = sinkPdo(t.request.pdo), r = t.request.rdo, bat = src.type === "battery", prog = src.type === "pps" || src.type === "avs";
      var op = prog ? (r & 127) * 50 : (r >>> 10 & 1023) * 10, mx = prog ? op : (r & 1023) * 10;
      rows.push({ label: "Position", value: (r >>> 28 & 15) + ", " + TWIN_TAGS[src.type] });
      rows.push({ label: "Asked", value: bat ? Math.floor((r >>> 10 & 1023) / 4) + "W" : lvl(src.type === "fixed" || src.type === "variable" ? src.max_mv : (r >>> 9 & 4095) * (src.type === "pps" ? 20 : 25)) + "V " + lvl(op) + "A" });
      if (bat ? (r >>> 10 & 1023) !== (r & 1023) : mx !== op) rows.push({ label: "Max", value: bat ? Math.floor((r & 1023) / 4) + "W" : lvl(mx) + "A" });
      rows.push({ label: "Against", value: pdoRange(src) + " " + pdoAmps(src) });
    }
    var d = t.declared;
    if (d && (d.svids.length || d.modes.length)) {
      if (d.svids.length) {
        var named = d.svids.map(function (s) { return TWIN_SVIDS[s] || (vendors && vendors[s]) || ""; }).filter(Boolean);
        var extra = d.svids.length - named.length;
        rows.push({ label: "SVIDs", value: named.length ? named.join(" ") + (extra ? " +" + extra : "") : d.svids.length + " unnamed" });
        rows.push({ label: "SVID ids", value: d.svids.map(function (s) { return hexw(s, 4); }).join(" ") });
      }
      d.modes.forEach(function (m) { rows.push({ label: "Mode", value: hexw(m.svid, 4) + " " + hexw(m.vdo, 8) }); });
    }
    return rows;
  }

  // ---- pages ----------------------------------------------------------------------------------------------------------------
  // The page ring mirrors the K2's own seven stops (Home, Numbers, Graph, Link, Tools, Log, K2), plus Settings and the
  // web-only Terminal. Numbers holds the Lines view and Graph the Ripple view (#lines / #ripple still open them); Link has the
  // places Charger, Cable and Sink; Tools holds the tool pages. "menu" is the phone's page list.
  // "nw" is a page that is not on the web yet: #nw:Name carries the name.
  var ROUTES = ["home", "lines", "numbers", "graph", "ripple", "link", "charger", "cable", "sink", "tools", "pdreq", "fc",
                "spec", "cards", "history", "pdlimit", "twins", "battery", "test", "log", "k2", "settings", "terminal", "menu", "nw"];
  var ROUTE_ALIAS = { live: "home", triggers: "pdreq", pd: "pdreq", cables: "cable", device: "k2", term: "terminal", ct: "test", resistance: "tools" };   // #resistance: the cable resistance page went in 1.4
  // The two charger tests' names (user 2026-12-19, final 2026-12-20), the firmware's text::kTestChg / kTestSpec (include/k2/ui/text/test_names.hpp):
  // one place, so a rename is one edit. Code, wire and command names keep theirs.
  var TEST_NAMES = { chg: "Scan protocols", spec: "Validate PD Spec" };
  var TITLES = { home: "Home", lines: "Lines", numbers: "Numbers", graph: "Graph", ripple: "Ripple", link: "Link", charger: "Charger", cable: "Cable",
                 sink: "Sink", tools: "Tools", pdreq: "PD Trigger", fc: "FC Trigger", spec: TEST_NAMES.spec, cards: "Charger library", history: "Saved results", pdlimit: "PD Limit", twins: "Sink library", battery: "Battery",
                 test: TEST_NAMES.chg, log: "Log", k2: "K2", settings: "Settings", terminal: "Terminal", menu: "Menu", nw: "Not on web yet" };
  var PARENT = { lines: "numbers", ripple: "graph", charger: "link", cable: "link", sink: "link", test: "charger", pdreq: "tools", fc: "tools", spec: "tools", cards: "tools", history: "tools", pdlimit: "tools", twins: "tools", battery: "tools" };
  var RING = ["home", "link", "numbers", "graph", "k2", "log", "tools"];   // the K2's own order (ring::kOrder)
  var KIDS = { numbers: ["lines"], graph: ["ripple"], link: ["charger", "cable", "sink"] };
  var NW_PAGES = ["Loop probe", "PD Stress"];   // built only with K2_LOOPPROBE / K2_PDSTRESS (off by default)
  function hashParts(hash) {
    var h = String(hash || "").replace(/^#\/?/, ""), i = h.indexOf(":"), arg = "";
    if (i >= 0) { arg = h.slice(i + 1); h = h.slice(0, i); }
    try { arg = decodeURIComponent(arg); } catch (e) { /* keep the raw text */ }
    return { name: h, arg: arg.slice(0, 40) };
  }
  function routeFor(hash) {
    var h = hashParts(hash).name;
    if (ROUTE_ALIAS[h]) h = ROUTE_ALIAS[h];
    return ROUTES.indexOf(h) >= 0 ? h : "home";
  }
  // The name a #nw:Name address carries ("" on any other route).
  function routeArg(hash) { return routeFor(hash) === "nw" ? hashParts(hash).arg : ""; }
  function pageTitle(route) { return TITLES[route] || route; }
  // The page one step up (the back crumb): a place or tool goes back to its list, the charger test to the Charger place.
  function parentOf(route, arg) {
    if (route === "nw") return "tools";
    return PARENT[route] || "";
  }
  // The ring row a page belongs to (the rail marks it).
  function sectionOf(route, arg) {
    if (route === "nw") return "tools";
    var r = route;
    while (PARENT[r]) r = PARENT[r];
    return r;
  }

  // ---- fast charge --------------------------------------------------------------------------------------------------------
  var FC_MAX_QC_MV = 12000;
  var FC_NO_TRIGGER = ["vooc", "svooc", "svooc65"];   // detect and status only, never a trigger button
  function fcNeedsConfirm(mv) { return mv > SAFE_MV; }
  // levels: k2proto FC_LEVELS ({proto: {mv: [..], def}}), protos: FC_PROTOS (the order to list in).
  function fcOffers(levels, protos) {
    var out = [];
    protos.forEach(function (proto) {
      var l = levels[proto];
      if (!l || FC_NO_TRIGGER.indexOf(proto) >= 0) return;
      var qc = proto.indexOf("qc") === 0;
      var mv = l.mv.filter(function (v) { return v <= ceilingMv && (!qc || v <= FC_MAX_QC_MV); });
      if (!mv.length) return;
      var d = mv.indexOf(l.mv[l.def]);
      out.push({ proto: proto, mv: mv, def: d < 0 ? 0 : d });
    });
    return out;
  }
  // The offer the page has selected: {proto, mv, offer}. picked = {proto, mv} from the page (or null); a protocol that is not
  // offered falls back to the first offer, a level the protocol does not list to its default.
  function fcSelection(offers, picked) {
    if (!offers || !offers.length) return null;
    var offer = offers[0];
    if (picked) offers.forEach(function (o) { if (o.proto === picked.proto) offer = o; });
    var mv = picked && offer.mv.indexOf(picked.mv) >= 0 ? picked.mv : offer.mv[offer.def];
    return { proto: offer.proto, mv: mv, offer: offer };
  }
  // One step through an offer's levels (dir +1 / -1); an unlisted level steps to the nearest listed one in that direction.
  function fcStepLevel(offer, mv, dir) {
    var l = offer.mv, i;
    if (dir > 0) { for (i = 0; i < l.length; i++) if (l[i] > mv) return l[i]; return l[l.length - 1]; }
    for (i = l.length - 1; i >= 0; i--) if (l[i] < mv) return l[i];
    return l[0];
  }
  // The D+/D- readout (the firmware's detected fast-charge name) as a label; the VOOC family is read, never triggered.
  function fcDetected(name) {
    if (!name || name === "...") return { label: "reading", note: "", detectOnly: false };
    var vooc = /VOOC/i.test(name);
    return { label: name, note: vooc ? "The K2 detects VOOC and SuperVOOC only. It does not trigger them." : "", detectOnly: vooc };
  }

  // ---- renderers ----------------------------------------------------------------------------------------------------------
  // RowList: rows [{id, label, value, note?, disabled?}]. A radio group of square markers; the focused row's note follows it.
  function rowListHtml(rows, opts) {
    opts = opts || {};
    var out = '<div class="k-rl' + (opts.cls ? " " + esc(opts.cls) : "") + '" role="radiogroup"' + (opts.name ? ' aria-label="' + esc(opts.name) + '"' : "") + ">";
    rows.forEach(function (r) {
      var sel = opts.selected !== undefined && opts.selected === r.id;
      out += '<div class="k-rl-row' + (sel ? " k-sel" : "") + (r.disabled ? " k-dis" : "") + (opts.focus === r.id ? " k-focus" : "") +
        '" role="radio" tabindex="' + (r.disabled ? "-1" : "0") + '" data-id="' + esc(r.id) + '" aria-checked="' + (sel ? "true" : "false") + '"' +
        (r.disabled ? ' aria-disabled="true"' : "") + '><i class="k-mk"></i><span class="k-rl-l">' + (r.kind ? kindBadgeHtml(r.kind) + " " : "") + esc(r.label) +
        '</span><span class="k-rl-v">' + esc(r.value) + "</span>" +
        (opts.focus === r.id && r.note ? '<span class="k-rl-note">' + esc(r.note) + "</span>" : "") + "</div>";
    });
    return out + "</div>";
  }
  // ActionCell: state idle | armed | busy | disabled. The armed bar is a width the page sets from leftMs on each tick (no CSS
  // animation); the page re-renders on expiry.
  // a.bar: a busyView; while busy (or stalled) the bar runs inside the bottom edge, the label stays.
  function actionCellHtml(a) {
    var st = a.state || "idle", armed = st === "armed", off = st === "busy" || st === "disabled";
    var tone = a.tone === "primary" ? " k-primary" : a.tone === "danger" ? " k-danger" : "";
    var bz = a.bar && (st === "busy" || a.bar.err) ? busyAttrs(a.bar, "bot") : null;
    return '<button type="button" class="k-act' + tone + (armed ? " k-armed" : "") + (st === "busy" ? " k-busy" : "") + (bz ? " " + bz.cls : "") + '" data-act="' + esc(a.id) + '"' +
      (bz && bz.style ? ' style="' + bz.style + '"' : "") + (st === "busy" ? ' aria-busy="true"' : "") +
      (off ? " disabled" : "") + (armed ? ' aria-pressed="true"' : "") + (a.reason ? ' title="' + esc(a.reason) + '"' : "") + ">" +
      '<span class="k-act-t">' + esc(armed ? (a.armedLabel || "CONFIRM") : a.label) + "</span>" +
      (armed ? '<i class="k-drain" style="width:' + Math.round(100 * Math.min(ARM_MS, Math.max(0, a.leftMs === undefined ? ARM_MS : a.leftMs)) / ARM_MS) + '%"></i>' : "") + "</button>";
  }
  function alertBandHtml(a) {
    if (!a || !a.text) return "";
    var tone = ["ok", "caution", "error"].indexOf(a.tone) >= 0 ? a.tone : "info", urgent = tone === "error" || tone === "caution";
    return '<div class="k-foot k-alert k-foot-' + tone + '" role="' + (urgent ? "alert" : "status") + '">' + esc(a.text) + "</div>";
  }
  // ---- shell: rail, strip, navigation rows, the not-connected screen -------------------------------------------------------------
  function flowGlyph(direction) { return direction === "up" ? "↑" : direction === "down" ? "↓" : "·"; }
  // The values of the live strip from one state reply: V and W to the device's decimals, A to three, magnitudes only; the flow arrow is
  // the firmware's own (deadbanded) direction. No state means the strip reads n/a.
  function stripFields(st) {
    if (!st) return { off: true, v: "n/a", a: "n/a", w: "n/a", flow: "", wh: "n/a", pd: "", state: "" };
    var link = st.link;
    return {
      off: false, v: (st.vbus_mv / 1000).toFixed(2), a: (Math.abs(st.current_ma) / 1000).toFixed(3), w: (Math.abs(st.power_mw) / 1000).toFixed(1),
      flow: flowGlyph(st.direction), wh: String(st.energy_mwh),
      pd: st.pd_valid ? "PD " + st.spec_rev + (st.active_cc ? " CC" + st.active_cc : "") : "no PD",
      state: link && (link.stale || link.waiting) ? "last" : "live"
    };
  }
  function stripHtml() {
    function cell(cls, inner) { return '<div class="k-sc' + (cls ? " " + cls : "") + '">' + inner + "</div>"; }
    function val(id, k, unit) { return '<span class="k-u-' + k + '" id="' + id + '">n/a</span><span class="k-un k-u-' + k + '">' + unit + "</span>"; }
    return cell("", val("s-v", "v", "V")) + cell("", val("s-a", "a", "A")) + cell("", val("s-w", "w", "W")) +
      cell("k-sflow", '<span id="s-flow" class="k-flow"></span>') + cell("k-xs", val("s-wh", "wh", "mWh")) +
      cell("k-xs k-dim", '<span id="s-timer">-</span>') + cell("k-xs k-dim", '<span id="s-pd"></span>') +
      cell("k-sstate", '<span id="s-dot" class="k-sdot" hidden></span><span id="s-state" class="k-dim"></span>');
  }
  // One ring row. tail is a plain string; a not-on-web ring row opens #nw:Name.
  function railRow(id, name, o) {
    var href = o.nw ? "#nw:" + encodeURIComponent(name) : "#" + id;
    return '<a class="k-rw' + (o.kid ? " k-ind" : "") + (o.cur ? " k-cur" : "") + '" href="' + href + '"' + (o.cur ? ' aria-current="page"' : "") + ">" +
      '<span class="k-lead"><i class="k-sq' + (o.on ? " k-solid" : "") + '"></i></span><span class="k-nm">' + esc(name) + '</span><span class="k-tl"' +
      (o.tailId ? ' id="' + o.tailId + '"' : "") + ">" + (o.nw ? '<span class="k-nwp">not on web</span>' : esc(o.tail || "")) + (o.chev ? '<i class="k-chev"></i>' : "") + "</span></a>";
  }
  // The page rail: the ring, the places under Link while it is the section (all of them in the full phone menu), Settings, then the web-only pages.
  // o: {cur, arg, full, tails: {home, link, k2}}
  function railHtml(o) {
    o = o || {};
    var cur = o.cur || "home", sec = sectionOf(cur, o.arg), tails = o.tails || {}, out = "";
    RING.forEach(function (id) {
      var open = sec === id || o.full;
      out += railRow(id, TITLES[id], { on: sec === id, cur: sec === id && cur === id, chev: !!KIDS[id] && !open,
                     tail: tails[id], tailId: "rt-" + id });
      if (KIDS[id] && open) KIDS[id].forEach(function (k) { out += railRow(k, TITLES[k], { kid: true, on: cur === k, cur: cur === k }); });
    });
    out += railRow("settings", "Settings", { on: cur === "settings", cur: cur === "settings" });
    out += '<div class="k-ovl">web only</div>' + railRow("terminal", "Terminal", { on: cur === "terminal", cur: cur === "terminal", tail: "k2sh" });
    return '<nav class="k-rail' + (o.full ? " k-full" : "") + '" id="rail" aria-label="Pages">' + out + "</nav>";
  }
  // A list of links to other pages (Tools, the place Actions). rows: {href, label, tail, nw}. A not-on-web row opens #nw:Label. These rows
  // carry no data-id: the kit's pick handler only owns the radio rows.
  function navRowsHtml(rows, opts) {
    var out = '<div class="k-nav"' + (opts && opts.name ? ' aria-label="' + esc(opts.name) + '"' : "") + ">";
    rows.forEach(function (r) {
      out += '<a class="k-nr' + (r.nw ? " k-nw" : "") + '" href="' + (r.nw ? "#nw:" + encodeURIComponent(r.label) : esc(r.href)) + '"' +
        (r.note ? ' title="' + esc(r.note) + '"' : "") + '><span class="k-lead"><i class="k-sq"></i></span><span class="k-nm">' + esc(r.label) +
        '</span><span class="k-tl">' + (r.nw ? '<span class="k-nwp">not on web yet</span>' : esc(r.tail || "")) + '<i class="k-chev"></i></span></a>';
    });
    return out + "</div>";
  }
  // left, right: text, or {html} for kit markup (a kind or FC badge).
  function sectionHeadHtml(left, right) {
    return '<div class="k-shd"><span>' + (left && left.html !== undefined ? left.html : esc(left)) + '</span><span class="k-shd-r">' + (right && right.html !== undefined ? right.html : esc(right || "")) + "</span></div>";
  }
  function bandHtml(tone, text) { return '<div class="k-band k-band-' + tone + '" role="status">' + esc(text) + "</div>"; }
  // A page that exists on the K2 but not here yet.
  function nwPageHtml(name) {
    var n = name || "This page";
    return bandHtml("info", "NOT ON WEB YET") + '<div class="k-nw-name">' + esc(n) + '</div><div class="k-note">' + esc(n) +
      " is on the K2's own screen. The web page has no command for it yet.</div>";
  }
  // The not-connected screen every page shows. caps: {hid, usb} as the browser reports them.
  function offScreenHtml(caps) {
    caps = caps || {};
    return bandHtml("info", "NOT CONNECTED") + '<div class="k-note">Plug the K2 in with a data cable, then connect.</div>' +
      '<div class="k-actions"><button type="button" class="k-act" data-off="connect"' + (caps.hid ? "" : " disabled") + '><span class="k-act-t">CONNECT</span></button>' +
      (caps.usb ? '<button type="button" class="k-act" data-off="usb"><span class="k-act-t">CONNECT VIA WEBUSB</span></button>' : "") + "</div>" +
      '<div class="k-note">The page never sends a voltage on its own.</div>' +
      kvTableHtml([{ label: "WebHID", value: caps.hid ? "available" : "not in this browser" }, { label: "WebUSB", value: caps.usb ? "available" : "not in this browser" },
                   { label: "Android", value: "WebUSB only" }]);
  }
  // The recent PD messages (k2proto bbMessageRows): time from the first row, direction, name, the data objects in hex. A message
  // that is not on the source's own SOP (cable plug traffic) says so.
  function hex8(o) { return (o >>> 0).toString(16).toUpperCase().padStart(8, "0"); }
  function messageTableHtml(rows) {
    if (!rows || !rows.length) return '<div class="k-msg-empty">No PD messages yet.</div>';
    var t0 = rows[0].t_us, out = '<div class="k-msg">';
    rows.forEach(function (r) {
      out += '<div class="k-msg-row"><span class="k-msg-t">+' + (Math.round((r.t_us - t0) / 1000) / 1000).toFixed(3) + ' s</span>' +
        '<span class="k-msg-d k-msg-' + (r.dir === "tx" ? "tx" : "rx") + '">' + (r.dir === "tx" ? "TX" : "RX") + "</span>" +
        '<span class="k-msg-n">' + esc(r.name) + (r.sop === false ? ' <i class="k-msg-c">cable plug</i>' : "") + "</span>" +
        '<span class="k-msg-o">' + (r.objects || []).map(hex8).join(" ") + "</span></div>";
    });
    return out + "</div>";
  }

  // ---- the shared arm state as ActionCells, steppers, the spec picker and the cable lists ------------------------------------------
  // a: {id, label, armedLabel?, reason?}; arm is the one shared {id, at} or null; off is "busy", any other truthy value (disabled) or falsy.
  // bar: the busyView of the press (optional), drawn while the cell is busy or its work stalled.
  function actCell(a, arm, now, off, bar) {
    var left = arm && arm.id === a.id ? armLeftMs(arm, now) : 0;
    var st = off ? (off === "busy" ? "busy" : "disabled") : left > 0 ? "armed" : "idle";
    return actionCellHtml({ id: a.id, label: a.label, armedLabel: a.armedLabel, reason: a.reason, tone: a.tone, state: st, leftMs: left, bar: bar });
  }
  // groups: [{name, value, dec: [{dir, text, off?}], inc: [...]}]; a button carries data-step with its direction.
  function stepperHtml(groups) {
    var btn = function (b) { return '<button type="button" class="k-btn" data-step="' + esc(b.dir) + '"' + (b.off ? " disabled" : "") + ">" + esc(b.text) + "</button>"; };
    return '<div class="k-steppers">' + groups.map(function (g) {
      return '<div class="k-step" role="group" aria-label="' + esc(g.name) + '"><span class="k-step-n">' + (g.kind ? kindBadgeHtml(g.kind, g.kindOff) + (g.sub ? " " + esc(g.sub) : "") : esc(g.name)) + "</span>" +
        g.dec.map(btn).join("") + '<span class="k-step-v">' + esc(g.value) + "</span>" + g.inc.map(btn).join("") + "</div>";
    }).join("") + "</div>";
  }
  // One note per family, in the engine's order (Transitions, PPS/AVS, PPS timeout, EPR timeout, Hard Reset, Detach).
  var SPEC_FAMILY_NOTES = ["Steps through the fixed levels", "Sweeps each PPS / AVS range in 3 step sizes, then slams it", "Waits out the PPS keep-alive", "Waits out the EPR keep-alive",
                           "Hard Resets the source", "Detaches the source"];
  // Every box = every family (0x9FFF, the EPR AVS window included): a run the K2 keeps as the card's full one.
  function specFamilyMask(checked) {
    var m = 0;
    checked.forEach(function (on, i) { if (on) m |= 1 << i; });
    return checked.every(Boolean) ? 0x9FFF : m;
  }
  function clock(s) { return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0"); }
  // The status block (k2proto decodePdSpecStatus) as one footer line and its tone.
  // What became of a finished run on its card (status save_failed, save, seen), after the verdict line; never silent.
  function specSaved(st, r) {
    var caution = function (t) { return { tone: r.tone === "error" ? "error" : "caution", text: r.text + " " + t }; };
    if (st.save_failed) return caution("Not saved whole to its card. Read the result now.");
    if (st.save === "summary") return caution("Only the summary was saved. This older firmware keeps the full run only on a scanned card.");
    if (st.save === "kept") return { tone: r.tone, text: r.text + " Full run kept. This partial run is not saved." };
    if (st.save === "same") return { tone: r.tone, text: r.text + " Same as the saved run (seen " + st.seen + " times)." };
    return r;
  }
  // A saved run's seen record (k2proto pdSpecSeen): "Saved run (card 7): seen 3 times, last 2 boots ago."; null for none (or old firmware).
  // A repeat this boot also gets the host's clock time then (nowMs: Date.now(), passed for tests).
  function specSeenText(s, nowMs) {
    if (!s || !s.times) return null;
    var head = "Saved run (card " + s.card + "): seen ";
    if (s.times === 1) return head + "once.";
    var last;
    if (s.ago_s !== null) {
      var a = s.ago_s, at = new Date((nowMs === undefined ? Date.now() : nowMs) - a * 1000);
      last = (a >= 3600 ? Math.floor(a / 3600) + " h " + Math.floor(a % 3600 / 60) + " min" : a >= 60 ? Math.floor(a / 60) + " min" : "under a minute") +
             " ago (" + String(at.getHours()).padStart(2, "0") + ":" + String(at.getMinutes()).padStart(2, "0") + ")";
    } else {
      last = s.boots_ago + " boot" + (s.boots_ago === 1 ? "" : "s") + " ago";
    }
    return head + s.times + " times, last " + last + ".";
  }
  // seen (optional): the newest saved run's record, shown while the K2 holds no run (after a reboot or a flash).
  function specProgress(st, seen) {
    if (st.start && st.start !== "ok") return { tone: "error", text: "The run did not start: " + st.start + "." };
    if (st.state === "listwarn") return { tone: "caution", text: "List changed. The charger lists other PDOs than its card's last run. The run goes on." };
    if (st.state === "waiting") return { tone: "info", text: "Waiting for the charger." };
    if (st.state === "running") {
      return { tone: "info", text: "Running: " + st.family + ", " + st.item + " of " + st.items + ", " + clock(st.elapsed_s) + ", " + st.fails + " failed." };
    }
    if (st.state === "finished") {
      if (st.stop !== "done") return { tone: "caution", text: "Stopped early: " + st.stop + "." };
      if (st.release_unconfirmed) return specSaved(st, { tone: "caution", text: "Finished, but the 5 V release was not confirmed." });
      var r = st.fails > 0 ? { tone: "error", text: "Finished. " + st.fails + " check" + (st.fails > 1 ? "s" : "") + " failed." } : { tone: "ok", text: "Finished. All checks passed." };
      return specSaved(st, r);
    }
    var saved = specSeenText(seen);
    if (saved && !st.blob_len) return { tone: "info", text: "No run in RAM. " + saved + " READ RESULT shows it." };
    return { tone: "info", text: "No run yet. Pick the families and start." };
  }
  function savedRows(list) {
    return list.map(function (c) {
      return { id: String(c.seq), label: c.name || "(unnamed)", value: realVid(c.vid) ? hexw(c.vid, 4) + ":" + hexw(c.pid, 4) : "none" };
    });
  }
  // title(card): the K2's card name (K2Card.title: "ANKER 100W N3", a typed name as typed); the number leads the note.
  function cardRows(list, title) {
    return list.map(function (c) {
      return { id: String(c.no), label: title ? title(c) : "#" + c.no + " " + (c.name || "(unnamed)"), value: c.pass + "P " + c.fail + "F " + c.skip + "S",
               note: "#" + c.no + ", " + (realVid(c.vid) ? hexw(c.vid, 4) + ":" + hexw(c.pid, 4) + ", " : "") + c.pdos + " PDOs, " + c.runs + " runs, " + c.state };
    });
  }
  // pd::real_vid: 0 and FFFF are "no vendor" placeholders, never shown as an id.
  function realVid(v) { return !!v && v !== 0xFFFF; }
  function hexw(n, w) { return (n >>> 0).toString(16).toUpperCase().padStart(w, "0"); }
  // What the firmware could not match during a learn: SOP' / SOP'' header and data words, newest the page can read.
  function unmatchedView(t) {
    if (!t.entries || !t.entries.length) return { rows: [{ label: "Held", value: "none" }], footer: "Nothing held back." };
    return {
      rows: t.entries.map(function (e) { return { label: e.sop + " " + hexw(e.header, 4), value: (e.words || []).map(hex8).join(" ") || "-" }; }),
      footer: "Showing " + t.entries.length + " of " + t.total + " unmatched message" + (t.total === 1 ? "" : "s") + "."
    };
  }

  // ---- page bodies (approved web mirror lab): edge-to-edge sections, the id block, tag-over-value cells, a picker, bars,
  // tallies, the Link slices, plain item rows and the SVG trends. Strings in, strings out; html fields are kit markup (unitHtml).
  function unitHtml(k, value, unit) {
    return '<span class="k-u-' + k + '">' + esc(value) + "</span>" + (unit ? '<span class="k-un k-u-' + k + '">' + esc(unit) + "</span>" : "");
  }
  function secHtml(left, right, inner, cls) {
    return '<section class="k-sec' + (cls ? " " + esc(cls) : "") + '">' + sectionHeadHtml(left, right) + inner + "</section>";
  }
  // sub: text; subHtml (optional) replaces it with kit markup (kind badges).
  function idBlockHtml(name, sub, subHtml) {
    return '<div class="k-idb"><div class="k-id1">' + esc(name) + '</div><div class="k-id2">' + (subHtml !== undefined ? subHtml : esc(sub || "")) + "</div></div>";
  }
  // cells: [{tag, value, html?, k?}]: a dim tag over a one-line value (Home info boxes, the Lines D+/D-/CC1/CC2 cells)
  function cellsHtml(cells) {
    return '<div class="k-cells" style="--k-n:' + cells.length + '">' + cells.map(function (c) {
      return '<div class="k-cell"><span class="k-cell-t">' + esc(c.tag) + '</span><span class="k-cell-v' + (c.k ? " k-u-" + esc(c.k) : "") + '">' +
        (c.html !== undefined ? c.html : esc(c.value)) + "</span></div>";
    }).join("") + "</div>";
  }
  // A one-of picker (trend window): buttons carry data-seg="name:id"; the page keeps the choice.
  function segHtml(name, items, on) {
    return '<div class="k-seg" role="group" aria-label="' + esc(name) + '" style="--k-n:' + items.length + '">' + items.map(function (it) {
      var sel = it.id === on;
      return '<button type="button" class="k-seg-b' + (sel ? " k-on" : "") + '" data-seg="' + esc(name + ":" + it.id) + '" aria-pressed="' + sel + '">' + esc(it.label) + "</button>";
    }).join("") + "</div>";
  }
  // A labelled bar (memory): pct 0..100, tone caution|error colours the fill (and the right text says why).
  function barRowHtml(b) {
    var pct = Math.max(0, Math.min(100, Math.round(b.pct || 0))), tone = b.tone === "caution" || b.tone === "error" ? " k-" + b.tone : "";
    return '<div class="k-pbr' + tone + '"><div class="k-pbr-h"><span>' + esc(b.label) + "</span><span>" + esc(b.right) + "</span></div>" +
      '<div class="k-pb"><i style="width:' + pct + '%"></i></div></div>';
  }
  // Counter cells: [{tone: pass|fail|skip|plain, n, word}]; a zero fail stays plain (exception colour only for a real fail).
  function tallyHtml(cells) {
    return '<div class="k-cnt" style="--k-n:' + cells.length + '">' + cells.map(function (c) {
      var t = c.tone === "fail" && !c.n ? "plain" : c.tone;
      return '<div class="k-cnt-c k-cnt-' + esc(t || "plain") + '"><b>' + esc(c.n) + "</b>" + esc(c.word) + "</div>";
    }).join("") + "</div>";
  }
  // One Link slice: place name, identity line, a hero value with its unit word, chips [{text, tone}] (tone caution = exception).
  function sliceHtml(s) {
    return '<a class="k-slice" href="' + esc(s.href) + '"><span class="k-slice-n">' + esc(s.name) + '</span><span class="k-slice-id">' + esc(s.id) + "</span>" +
      '<span class="k-slice-h">' + (s.value === null || s.value === undefined ? '<span class="k-dim">' + esc(s.none || "n/a") + "</span>" :
        unitHtml(s.k, s.value, s.unit)) + "</span>" +
      '<span class="k-chips">' + (s.chips || []).map(function (c) { return c.kind ? kindBadgeHtml(c.kind) : '<span class="k-chip' + (c.tone === "caution" ? " k-cau" : "") + '">' + esc(c.text) + "</span>"; }).join("") +
      "</span></a>";
  }
  // Plain item rows (the lab's rows): lead square (solid, hollow or none), name, dim tail, chevron; a focused row shows its note.
  // row: {label, tail, href, id, mark, chev, nw, note, focus, pill}. href makes a link; id makes a focusable row (data-item).
  function itemRowsHtml(rows, opts) {
    return '<div class="k-its"' + (opts && opts.name ? ' aria-label="' + esc(opts.name) + '"' : "") + ">" + rows.map(function (r) {
      var tag = r.href ? "a" : "div", foc = !!r.focus;
      var tail = (r.pill ? '<span class="k-chip k-cau">' + esc(r.pill) + "</span>" : "") +
        (r.nw ? '<span class="k-nwp">not on web yet</span>' : esc(r.tail === undefined || r.tail === null ? "" : r.tail)) + (r.chev ? '<i class="k-chev"></i>' : "");
      return "<" + tag + ' class="k-rw k-it' + (foc ? " k-cur" : "") + (r.nw ? " k-nw" : "") + '"' + (r.href ? ' href="' + esc(r.href) + '"' : "") +
        (r.id !== undefined ? ' data-item="' + esc(r.id) + '"' + (r.href ? "" : ' tabindex="0"') : "") + ">" +
        '<span class="k-lead"><i class="k-sq' + (r.mark === "solid" ? " k-solid" : r.mark === "hollow" ? "" : " k-none") + '"></i></span>' +
        '<span class="k-nm">' + (r.kind ? kindBadgeHtml(r.kind) + " " : "") + esc(r.label) + '</span><span class="k-tl">' + tail + "</span>" +
        (foc && r.note ? '<span class="k-it-note">' + esc(r.note) + "</span>" : "") + "</" + tag + ">";
    }).join("") + "</div>";
  }
  // A trend range: min..max of the values, at least minSpan wide, from zero for A and W; a small pad keeps the line off the edges.
  function trendRange(vals, minSpan, zero) {
    var lo = vals.length ? Math.min.apply(null, vals) : 0, hi = vals.length ? Math.max.apply(null, vals) : minSpan;
    if (zero) lo = Math.min(lo, 0);
    if (hi - lo < minSpan) { if (zero) hi = lo + minSpan; else { var mid = (hi + lo) / 2; lo = mid - minSpan / 2; hi = mid + minSpan / 2; } }
    var pad = (hi - lo) * 0.08;
    return [zero ? lo : lo - pad, hi + pad];
  }
  // A trend: samples [{t, y}] between t0 and t1, a tint fill, the line, a dashed level line (the contract) when o.level is a number.
  // kind is v, a or w (the unit colours). The SVG stretches to its box (preserveAspectRatio none); no text inside.
  function trendSvg(samples, o) {
    var W = 600, h = o.h || 96, lo = o.lo, hi = o.hi, span = Math.max(1, o.t1 - o.t0), k = { v: "volt", a: "amp", w: "watt" }[o.kind] || "watt";
    var Y = function (y) { return (h - 2 - (y - lo) / Math.max(1e-9, hi - lo) * (h - 4)).toFixed(1); };
    var pts = samples.filter(function (s) { return s.t >= o.t0; }).map(function (s) { return ((s.t - o.t0) / span * W).toFixed(1) + "," + Y(s.y); });
    var out = '<svg class="k-trend" viewBox="0 0 ' + W + " " + h + '" preserveAspectRatio="none" height="' + h + '" role="img" aria-label="' + esc(o.label || "trend") + '">';
    if (o.scale) {
      [2, h / 2, h - 2].forEach(function (gy) {
        out += '<line x1="0" x2="' + W + '" y1="' + gy.toFixed(1) + '" y2="' + gy.toFixed(1) + '" stroke="var(--k-rule)" vector-effect="non-scaling-stroke"/>';
      });
    }
    if (pts.length > 1) {
      var x0 = pts[0].split(",")[0], x1 = pts[pts.length - 1].split(",")[0];
      out += '<polygon points="' + x0 + "," + h + " " + pts.join(" ") + " " + x1 + "," + h + '" fill="var(--k-' + k + '-t)"/>';
    }
    if (typeof o.level === "number" && o.level >= lo && o.level <= hi) {
      var ly = Y(o.level);
      out += '<line x1="0" x2="' + W + '" y1="' + ly + '" y2="' + ly + '" stroke="var(--k-' + k + '-l)" stroke-dasharray="4 4" vector-effect="non-scaling-stroke"/>';
    }
    if (pts.length > 1) out += '<polyline points="' + pts.join(" ") + '" fill="none" stroke="var(--k-' + k + ')" stroke-width="1.5" vector-effect="non-scaling-stroke"/>';
    out += "</svg>";
    if (!o.scale) return out;
    var sc = o.scale, dec = sc.dec === undefined ? 1 : sc.dec, u = sc.unit || "";
    var fv = function (v) { return v.toFixed(dec) + u; }, mid = (lo + hi) / 2, m = sc.winMin || 1;
    var midT = m === 1 ? "-30s" : "-" + (m / 2) + "m";
    return '<div class="k-tplot"><div class="k-tplot-m"><div class="k-tscale-y"><span>' + esc(fv(hi)) + "</span><span>" + esc(fv(mid)) + "</span><span>" + esc(fv(lo)) +
      "</span></div>" + out + '</div><div class="k-tscale-x"><span>-' + m + "m</span><span>" + midT + "</span><span>now</span></div></div>";
  }

  // ---- page models: what the bodies show, from the replies only (no reply, no value: the word says so) ----------------------------
  function lvl(milli) { return (milli / 1000).toFixed(2).replace(/\.?0+$/, ""); }   // "20", "3.3", "9.25" (the device's fmt_level)
  // The one EPR test of the web (the report and the QR decoders call it too): above 20 V and not a PPS range; the type in any case.
  function isEprPdo(p) { return !!(p && String(p.type).toLowerCase() !== "pps" && p.max_mv > 20000); }
  function pdoLabel(p) {
    var epr = isEprPdo(p);
    if (p.type === "fixed") return (epr ? "EPR Fixed " : "Fixed ") + lvl(p.max_mv) + "V " + lvl(p.max_ma) + "A";
    if (p.type === "pps") return "PPS " + lvl(p.min_mv) + "-" + lvl(p.max_mv) + "V " + lvl(p.max_ma) + "A";
    if (p.type === "avs") return (epr ? "EPR AVS " : "AVS ") + lvl(p.min_mv) + "-" + lvl(p.max_mv) + "V";
    return p.type.charAt(0).toUpperCase() + p.type.slice(1) + " " + (p.min_mv === p.max_mv ? lvl(p.max_mv) : lvl(p.min_mv) + "-" + lvl(p.max_mv)) + "V";
  }
  function pdoWatts(p) { return Math.round((p.max_mw || p.max_mv * p.max_ma / 1000) / 1000) + "W"; }
  // ---- offer-kind badges (user 2026-12-03, the K2's kit::Stack badge): PD, PPS, AVS, EPR in fixed colours, black text; off = an
  // unused or unavailable row, dim grey. The K2's rule (offer_rows.hpp stack_kind): PPS, AVS (SPR or EPR), else above 20 V EPR,
  // else PD. Variable and battery PDOs have no kind (text). The FC protocols wear one blue badge (fcBadgeHtml), only where a page asks.
  var KINDS = { pd: "PD", pps: "PPS", avs: "AVS", epr: "EPR" };
  function pdoKind(p) {
    var t = String(p && p.type || "").toLowerCase();
    if (t === "pps") return "pps";
    if (/avs$/.test(t)) return "avs";
    if (/fixed$/.test(t) || t === "epr") return isEprPdo(p) || /^epr/.test(t) || p.pos >= 8 ? "epr" : "pd";   // EPR: above 20 V or position 8+
    return "";
  }
  // A kind word ("PD", "SPR AVS", "EPR AVS", "PPS", "EPR", "SPR", "Fixed") to its kind; "" for any other word.
  function kindOfWord(w) {
    var s = String(w || "").trim().toUpperCase();
    return s === "PD" || s === "SPR" || s === "FIXED" ? "pd" : s === "PPS" ? "pps" : /^(SPR |EPR )?AVS$/.test(s) ? "avs" : s === "EPR" ? "epr" : "";
  }
  function kindBadgeHtml(kind, off) {
    if (!KINDS[kind]) return esc(kind);
    return '<b class="k-kb k-kb-' + kind + (off ? " k-kb-off" : "") + '">' + KINDS[kind] + "</b>";
  }
  // The label without its kind word: "20V 5A", "3.3-21V 5A", "15-28V" (pdoLabel keeps the words for titles and text).
  function pdoBody(p) {
    if (!pdoKind(p)) return pdoLabel(p);
    return p.type === "fixed" ? lvl(p.max_mv) + "V " + lvl(p.max_ma) + "A" : p.type === "pps" ? lvl(p.min_mv) + "-" + lvl(p.max_mv) + "V " + lvl(p.max_ma) + "A"
      : pdoLabel(p).replace(/^(EPR )?AVS /, "");
  }
  // A label as markup: each kind word as its badge, the rest as text ("PPS 3.3-21V 5A" -> [PPS] 3.3-21V 5A, "PPS/AVS" -> [PPS]/[AVS],
  // "EPR AVS 15-28V" -> [AVS] 15-28V as the K2's Stack). Versions (PD3.x) and FC protocols (QC3, AFC) stay text. off: grey badges.
  // fc: the FC protocols as their blue badge too (the live protocol readout, the Results best line; user 2026-12-04).
  var KIND_RE = /\b(SPR AVS|EPR AVS|PPS|AVS|EPR|PD)\b(?![.\d])/g;
  var FC_WORDS = "QC[234](?:\\.0)?[+B]?|AFC|FCP|SCP|UFCS|SVOOC(?:65)?|VOOC|VIVO|Xiaomi|Mi|MI";
  var KIND_FC_RE = new RegExp("\\b(?:(SPR AVS|EPR AVS|PPS|AVS|EPR|PD)\\b(?![.\\d])|(" + FC_WORDS + ")(?![\\w.+]))", "g");
  var FC_RE = new RegExp("\\b()(" + FC_WORDS + ")(?![\\w.+])", "g");
  function taggedHtml(s, re, off) {
    var str = String(s === undefined || s === null ? "" : s), out = "", at = 0, m;
    re.lastIndex = 0;
    while ((m = re.exec(str))) { out += esc(str.slice(at, m.index)) + (m[1] ? kindBadgeHtml(kindOfWord(m[1]), off) : fcBadgeHtml(m[2], off)); at = m.index + m[0].length; }
    return at ? '<span class="k-kt">' + out + esc(str.slice(at)) + "</span>" : esc(str);   // one box: a flex cell keeps the spaces
  }
  function kindTextHtml(s, off, fc) { return taggedHtml(s, fc ? KIND_FC_RE : KIND_RE, off); }
  // A non-PD fast-charge protocol as the blue badge, its word inside ("QC3.0" -> QC3, "Xiaomi" / "Mi" -> MI); PD, BC and Apple stay text.
  function fcBadgeHtml(w, off) {
    var s = /^(Xiaomi|Mi|MI)$/.test(w) ? "MI" : String(w).replace(/\.0/, "");
    return '<b class="k-kb k-kb-fc' + (off ? " k-kb-off" : "") + '">' + esc(s) + "</b>";
  }
  function fcTextHtml(s) { return taggedHtml(s, FC_RE); }
  function offerLabelHtml(p) { var k = pdoKind(p); return k ? kindBadgeHtml(k) + " " + esc(pdoBody(p)) : esc(pdoLabel(p)); }
  // The K2's best-offer rule (pd::better_offer): the most power, on a tie the fixed offer, then the higher voltage.
  function bestOffer(pdos) {
    var best = null, rank = null;
    (pdos || []).forEach(function (p) {
      var mine = [p.max_mw || 0, /fixed/i.test(p.type) ? 1 : 0, p.max_mv || 0];
      if (!rank || (mine[0] - rank[0] || mine[1] - rank[1] || mine[2] - rank[2]) > 0) { best = p; rank = mine; }
    });
    return best;
  }
  function maxOfferHtml(pdos) {
    var best = bestOffer(pdos);
    return best ? offerLabelHtml(best) + " " + esc(pdoWatts(best)) : null;
  }
  // "8 PDO, PPS, AVS, EPR" with the kinds as badges.
  function capsHtml(pdos) { var t = capsText(pdos); return t ? t.split(", ").map(function (w, i) { return i ? kindBadgeHtml(kindOfWord(w)) : esc(w); }).join(" ") : null; }
  // The offers list; pos (1-based) is the contract's PDO, the solid square.
  function offerRows(pdos, pos) {
    return (pdos || []).map(function (p, i) { var k = pdoKind(p.pos ? p : Object.assign({ pos: i + 1 }, p)); return { label: k ? pdoBody(p) : pdoLabel(p), kind: k, tail: pdoWatts(p), mark: pos === (p.pos || i + 1) ? "solid" : "" }; });
  }
  // The Charger tab's offer groups as the K2 lays them (include/k2/ui/offer_rows.hpp): PD (SPR fixed), EPR, PPS, AVS, in that order, a fixed
  // PDO is EPR from position 8 (or above 20 V), an empty group reads a dim "none" (EPR: o.eprWord, why the EPR list was not
  // read). The contract's PDO is marked live (outline and dot), never a verdict. Variable and battery PDOs have no group.
  var EPR_POS = 8, GROUP_KIND = { PD: "pd", EPR: "epr", PPS: "pps", AVS: "avs" };
  function offerGridLines(pdos, pos, o) {
    var groups = [["PD", 5], ["EPR", 5], ["PPS", 3], ["AVS", 3]], by = { PD: [], EPR: [], PPS: [], AVS: [] }, out = [];
    (pdos || []).forEach(function (p, i) {
      var at = p.pos || i + 1;
      var k = p.type === "fixed" ? (at >= EPR_POS || isEprPdo(p) ? "EPR" : "PD") : p.type === "pps" ? "PPS" : p.type === "avs" ? "AVS" : "";
      if (k) by[k].push({ p: p, pos: at });
    });
    groups.forEach(function (g) {
      var list = by[g[0]];
      if (!list.length) {
        out.push({ label: g[0], kind: GROUP_KIND[g[0]], kindOff: true, section: out.length > 0, cells: [{ verdict: "none", dim: true, label: g[0] === "EPR" && o && o.eprWord ? o.eprWord : "none" }] });
        return;
      }
      list.forEach(function (item, n) {
        var p = item.p, live = pos === item.pos;
        if (n % g[1] === 0) out.push({ label: n ? "" : g[0], kind: n ? "" : GROUP_KIND[g[0]], section: !n && out.length > 0, cells: [] });
        out[out.length - 1].cells.push({
          verdict: "none", live: live,
          label: p.type === "fixed" ? lvl(p.max_mv) + "V" : lvl(p.min_mv) + "-" + lvl(p.max_mv) + "V",
          current: p.max_ma ? lvl(p.max_ma) + "A" : pdoWatts(p),
          title: "PDO " + item.pos + ": " + pdoLabel(p) + " (" + pdoWatts(p) + ")" + (live ? ", the contract" : "")
        });
      });
    });
    return out;
  }
  // The richest offer, by power: "PPS 3.3-21V 5A 105W".
  function maxOffer(pdos) {
    var best = bestOffer(pdos);
    return best ? pdoLabel(best) + " " + pdoWatts(best) : null;
  }
  function maxOfferW(pdos) {
    var w = 0;
    (pdos || []).forEach(function (p) { w = Math.max(w, p.max_mw || 0); });
    return w ? Math.round(w / 1000) : null;
  }
  // The Link Charger hero: the top mode of the list (the K2's offers::top_mode_mw), never the SCEDB PDP (user 2026-12-05: ZIMI 50W
  // reads 45W). meta stays in the signature for the callers.
  function heroOfferW(pdos, meta) { return maxOfferW(pdos); }
  // "8 PDO, PPS, AVS, EPR" from the list itself.
  function capsText(pdos) {
    if (!pdos || !pdos.length) return null;
    // the empty slot 7 of an EPR list (raw 0) is no offer
    var t = [pdos.filter(function (p) { return !(p.raw === 0 && !p.max_mv); }).length + " PDO"], has = function (f) { return pdos.some(f); };
    if (has(function (p) { return p.type === "pps"; })) t.push("PPS");
    if (has(function (p) { return p.type === "avs"; })) t.push("AVS");
    if (has(isEprPdo)) t.push("EPR");
    return t.join(", ");
  }
  // Fixed PDO 1 flag bits (USB PD source PDO): B27 unconstrained power, B23 EPR mode capable. null with no fixed PDO 1.
  function pdo1Bit(pdos, bit) {
    var p = pdos && pdos[0];
    return p && p.type === "fixed" && typeof p.raw === "number" ? !!((p.raw >>> bit) & 1) : null;
  }
  function eprText(pdos, meta) {
    var cap = pdo1Bit(pdos, 23), w = 0;
    (pdos || []).forEach(function (p) { if (isEprPdo(p)) w = Math.max(w, Math.round((p.max_mw || 0) / 1000)); });
    if (meta && meta.epr_pdp_w > 0) w = Math.max(w, meta.epr_pdp_w);
    if (w) return "yes " + w + "W";
    return cap === null ? null : cap ? "capable" : "no";
  }
  // The K2's Link rule (rdintent::link_cable) on the SPR list: "free", "ask" (offer "Ask for 5A/EPR offers") or "held" (offer it and
  // tag CABLE 3A: PDO1's EPR bit, or a SCEDB claim above the 60 W of a 20 V 3 A top). Offer shape only: the caller leaves out inline.
  function linkCable(pdos, meta) {
    var p = pdos || [], claim = meta ? Math.max(meta.epr_pdp_w || 0, meta.pdp_w || 0) : 0, top = null;
    if (!p.length || p.some(function (x) { return (x.max_ma || 0) > 3000; })) return "free";
    if (pdo1Bit(p, 23) === true) return "held";
    p.forEach(function (x) { if (x.type === "fixed" && (!top || x.max_mv > top.max_mv)) top = x; });
    if (top && top.max_mv === 20000 && top.max_ma === 3000) return claim > 60 ? "held" : "ask";
    return claim > (maxOfferW(p) || 0) ? "ask" : "free";
  }
  // The contract from PD_TRIGGER_STATUS: the K2's own (held, or standing after a release: the sink reads ready), or the one it saw
  // inline. null when there is none.
  function contractOf(s) {
    if (!s) return null;
    var own = !!s.mv && (s.held || s.state === "ready");
    var mv = own ? s.mv : s.observed && s.obs_mv ? s.obs_mv : 0, ma = own ? s.ma : s.obs_ma;
    if (!mv) return null;
    var pos = own ? s.pos : s.obs_pos;
    return { mv: mv, ma: ma, mw: Math.round(mv * ma / 1000), pos: pos || 0, inline: !own, text: lvl(mv) + "V " + lvl(ma) + "A" };
  }
  // The hero bar: power against the contract. The track is 125 % of the contract (the tick at 80 %); caution from 90 %, error over 100 %.
  function contractFill(mw, c) {
    if (!c || !c.mw || !c.ma) return null;
    var pct = Math.round(100 * Math.abs(mw) / c.mw);
    return { pct: pct, fill: Math.min(100, Math.abs(mw) / (c.mw * 1.25) * 100), tick: 80, tone: pct > 100 ? "error" : pct >= 90 ? "caution" : "",
             text: pct + "% of the " + c.text + " contract" + (pct > 100 ? ", over it" : "") + ". Tick = contract power" };
  }
  // Load resistance from the live V and A; under 20 mA there is no load to speak of.
  function loadText(mv, ma) {
    ma = Math.abs(ma);
    if (ma < 20 || mv <= 0) return "open";
    var r = mv / ma;
    return (r >= 100 ? r.toFixed(0) : r.toFixed(2)) + " ohm";
  }
  // This page's session (since connect or the last energy reset): peak and mean power, lowest VBUS while VBUS is up (1 V or more).
  function sessionNew() { return { n: 0, peak_mw: 0, min_mv: 0, sum_mw: 0 }; }
  function sessionAdd(s, st) {
    var mw = Math.abs(st.power_mw);
    s.n++; s.sum_mw += mw; s.peak_mw = Math.max(s.peak_mw, mw);
    if (st.vbus_mv >= 1000 && (!s.min_mv || st.vbus_mv < s.min_mv)) s.min_mv = st.vbus_mv;
    return s;
  }
  function sessionRows(s) {
    var none = !s || !s.n;
    return [{ label: "Peak", html: none ? '<span class="k-dim">none</span>' : unitHtml("w", (s.peak_mw / 1000).toFixed(1), "W") },
            { label: "Min V", html: none || !s.min_mv ? '<span class="k-dim">none</span>' : unitHtml("v", (s.min_mv / 1000).toFixed(2), "V") },
            { label: "Mean", html: none ? '<span class="k-dim">none</span>' : unitHtml("w", (s.sum_mw / s.n / 1000).toFixed(1), "W") }];
  }
  // A verdict band (heads a result): fill, a triangle on a fail, the word, then the item. v: pass | fail.
  function verdictBandHtml(v, word, text) {
    var fail = v === "fail";
    return '<div class="k-vband k-vb-' + (fail ? "fail" : "pass") + '" role="status">' + (fail ? '<i class="k-tri"></i>' : "") + "<b>" + esc(word) + "</b><span>" + esc(text) + "</span></div>";
  }
  // A KvTable whose values may be kit markup (unit colours): rows [{label, value | html}].
  function kvHtml(rows) {
    return '<div class="k-kv k-kv2">' + rows.map(function (r) {
      return '<div class="k-kv-row"><span class="k-kv-k">' + esc(r.label) + '</span><span class="k-kv-v">' + (r.html !== undefined ? r.html : esc(r.value)) + "</span></div>";
    }).join("") + "</div>";
  }

  // ---- what the charger answered (K2Proto.decodeSourceInfo, decodeUfcsInfo) in plain words ---------------------------------------
  // {summary: [{label, value, tone?}], pd, ufcs: {note, rows: [{name, msg, said, tone, fields: [[label, value]], raw}]} | null}. A field the
  // charger left out has no entry: nothing stands in for a value it did not send.
  var ANS_PD = [["source_info", "Power", "Get_Source_Info"], ["status", "Status", "Get_Status"], ["battery_cap", "Battery capacity", "Get_Battery_Cap"],
    ["battery_status", "Battery status", "Get_Battery_Status"], ["country_codes", "Country codes", "Get_Country_Codes"], ["country_info", "Country information", "Get_Country_Info"]];
  var ANS_UFCS = [["source_info", "Output", "Get_Source_Info"], ["device_info", "Device", "Get_Device_Info"], ["cable_info", "Cable", "Get_Cable_Info"],
    ["error_info", "Faults", "Get_Error_Info"], ["config_watchdog", "Watchdog time", "Config_Watchdog"], ["verify_request", "Authentication", "Verify_Request"]];
  var ANS_LIMITS = { "cable current": "the cable's current", "other ports": "the load on other ports", "external power": "its own power supply", "event flags": "a reported event", "temperature": "temperature" };
  var ANS_SAID = { "not-asked": "not asked", "pending": "waiting", "no-answer": "no answer", "cut": "cut, the session ended first" };
  function ansField(out, label, v) { if (v !== null && v !== undefined && v !== "") out.push([label, String(v)]); }
  function ansUnit(v, unit) { return v === null || v === undefined ? null : v + " " + unit; }
  function hex4(v) { return (v + 0x10000).toString(16).slice(1).toUpperCase(); }
  function limitText(l) { return l.map(function (x) { return ANS_LIMITS[x] || x; }).join(", "); }
  function pdFields(what, q) {
    var f = [];
    if (what === "source_info" && q.max_w !== undefined) {
      ansField(f, "Power now", ansUnit(q.present_w, "W")); ansField(f, "Maximum", ansUnit(q.max_pdp_w === null ? q.max_w : q.max_pdp_w, "W"));
      ansField(f, "Always available", ansUnit(q.guaranteed_w, "W")); ansField(f, "Reported", ansUnit(q.reported_w, "W"));
      ansField(f, "Port", q.port === "guaranteed" ? "keeps its power" : "may share its power"); ansField(f, "DPS", q.dps === null ? null : q.dps ? "yes" : "no");
    } else if (what === "status" && q.events) {
      ansField(f, "Temperature", ansUnit(q.temp_c, "C")); ansField(f, "Temperature state", q.temperature);
      // "internal" alone is a clear input byte: it names no source
      ansField(f, "Runs on", [q.supply === "internal" ? "" : q.supply, q.on_battery ? "battery" : "", q.internal_non_battery ? "internal supply" : ""].filter(Boolean).join(", "));
      ansField(f, "Batteries in use", q.batteries_in_use ? [0, 1, 2, 3, 4, 5, 6, 7].filter(function (i) { return q.batteries_in_use >> i & 1; }).map(function (i) { return i < 4 ? "fixed " + (i + 1) : "slot " + (i - 3); }).join(", ") : null);
      ansField(f, "Events", q.events.join(", ") || "none"); ansField(f, "Limited by", q.limited_by && (limitText(q.limited_by) || "nothing"));
      ansField(f, "Power state", q.power_state);
    } else if (what === "battery_cap" && q.vid !== undefined) {
      if (q.invalid_ref) ansField(f, "Battery", "no such battery");
      ansField(f, "VID:PID", realVid(q.vid) ? hex4(q.vid) + ":" + hex4(q.pid) : null);
      ansField(f, "Design", ansUnit(q.design_wh, "Wh")); ansField(f, "Last full charge", ansUnit(q.last_full_wh, "Wh"));
    } else if (what === "battery_status" && q.present !== undefined) {
      ansField(f, "Battery", q.invalid_ref ? "no such battery" : q.present ? "present" : "not present"); ansField(f, "State", q.state); ansField(f, "Charge", ansUnit(q.charge_wh, "Wh"));
    } else if (what === "country_codes" && q.codes) ansField(f, "Codes", q.codes.join(", ") || "none");
    else if (what === "country_info" && q.code) { ansField(f, "Country", q.code); ansField(f, "Data", q.data ? q.data.length / 2 + " bytes" + (q.cut ? ", the first ones" : "") : null); }
    return f;
  }
  function ufcsFieldsText(what, q) {
    var f = [];
    if (what === "source_info" && q.output_mv !== undefined) {
      ansField(f, "Voltage", (q.output_mv / 1000).toFixed(2) + " V"); ansField(f, "Current", (q.output_ma / 1000).toFixed(2) + " A");
      ansField(f, "Temperature inside", ansUnit(q.internal_temp_c, "C")); ansField(f, "Temperature at the port", ansUnit(q.port_temp_c, "C"));
      ansField(f, "Wants sink data every", q.sink_info_period_ms ? q.sink_info_period_ms + " ms" : null);
    } else if (what === "device_info" && q.vendor_id !== undefined) {
      ansField(f, "Vendor", q.vendor_id ? hex4(q.vendor_id) : null); ansField(f, "Device", q.vendor_defined_id ? hex4(q.vendor_defined_id) : null);
      ansField(f, "Hardware", q.hw_version ? hex4(q.hw_version) : null); ansField(f, "Software", q.sw_version ? hex4(q.sw_version) : null);
    } else if (what === "cable_info" && q.impedance_mohm !== undefined) {
      ansField(f, "Vendor", q.vendor_id ? hex4(q.vendor_id) : null); ansField(f, "Cable", q.vendor_defined_id ? hex4(q.vendor_defined_id) : null);
      ansField(f, "Resistance", q.impedance_mohm ? q.impedance_mohm + " mOhm" : null); ansField(f, "Maximum", [q.max_mv ? lvl(q.max_mv) + " V" : "", q.max_ma ? lvl(q.max_ma) + " A" : ""].filter(Boolean).join(" "));
    } else if (what === "error_info" && q.faults) ansField(f, "Faults", q.faults.join(", ") || "none");
    return f;
  }
  function chargerAnswers(pd, ufcs) {
    var sum = [], out = { summary: sum, pd: null, ufcs: null };
    if (pd) {
      var s = pd.questions.source_info, st = pd.questions.status;
      if (s.max_w) {
        var max = s.max_pdp_w === null ? s.max_w : s.max_pdp_w, cut = s.present_w > 0 && s.present_w < Math.floor(max);
        sum.push({ label: "Power", value: cut ? s.present_w + " W now, up to " + max + " W" : s.present_w ? max + " W" : "up to " + max + " W", tone: cut ? "caution" : "" });
      }
      if (s.result !== "not asked") sum.push({ label: "DPS", value: s.dps === true ? "yes" : s.dps === false ? "no" : "not reported" });
      if (st.limited_by && st.limited_by.length) sum.push({ label: "Limited by", value: limitText(st.limited_by), tone: "caution" });
      if (st.temperature === "warning" || st.temperature === "over temperature")
        sum.push({ label: "Temperature", value: (st.temp_c ? st.temp_c + " C, " : "") + (st.temperature === "warning" ? "warning" : "too hot"), tone: "caution" });
      out.pd = { note: pd.alerts ? (pd.alerts === 255 ? "255 or more" : pd.alerts) + (pd.alerts === 1 ? " alert" : " alerts") + (pd.last_alert.length ? ", the last: " + pd.last_alert.join(", ") : "") : "no alerts",
        rows: ANS_PD.map(function (a) { var q = pd.questions[a[0]]; return { id: a[0], name: a[1], msg: a[2], said: q.result, tone: q.result === "answered" ? "ok" : "", fields: pdFields(a[0], q), raw: q.raw || "" }; }) };
    }
    if (ufcs && ufcs.other_charger) out.ufcs = { note: "not asked yet, the last session was with another charger", rows: [] };
    else if (ufcs) out.ufcs = { note: ufcs.live ? "session running" : ANS_UFCS.some(function (a) { return ufcs[a[0]].status !== "not-asked"; }) ? "from the last session" : "not asked yet",
      rows: ANS_UFCS.map(function (a) {
        var q = ufcs[a[0]], yes = q.status === "answered" || q.status === "accepted";
        return { id: a[0], name: a[1], msg: a[2], said: q.status === "refused" ? "refused, " + q.reason : ANS_SAID[q.status] || q.status, tone: yes ? "ok" : "", fields: ufcsFieldsText(a[0], q), raw: q.raw || "" };
      }) };
    return out;
  }
  function answersHtml(m) {
    var group = function (title, g) {
      return g ? '<div class="k-ans-h"><span>' + esc(title) + "</span><span>" + esc(g.note) + "</span></div>" + g.rows.map(function (r) {
        return '<div class="k-ans" data-ans="' + esc(r.id) + '"><div class="k-ans-q"><b>' + esc(r.name) + "</b><small>" + esc(r.msg) + '</small></div><div class="k-ans-s' + (r.tone ? " k-ans-" + r.tone : "") + '">' + esc(r.said) + "</div>" +
          (r.fields.length || r.raw ? '<div class="k-ans-f">' + r.fields.map(function (f) { return "<span><i>" + esc(f[0]) + "</i> " + esc(f[1]) + "</span>"; }).join("") +
            (r.raw ? '<code title="The bytes as they came">' + esc(r.raw.replace(/(..)(?=.)/g, "$1 ")) + "</code>" : "") + "</div>" : "") + "</div>";
      }).join("") : "";
    };
    return (m.summary.length ? kvHtml(m.summary.map(function (r) { return { label: r.label, html: r.tone ? '<span class="k-ans-' + esc(r.tone) + '">' + esc(r.value) + "</span>" : esc(r.value) }; })) : "") +
      group("USB PD", m.pd) + group("UFCS", m.ufcs);
  }

  // ---- Busy: the one loading indicator (a sweeping bar, a filled n/m bar, amber on a stall) ------------------------------------
  // State {n, t0, on, done, total, text, err}: n is the ref count; the bar shows BUSY_DELAY_MS after the first begin (a fast reply never
  // flickers it) and, once shown, holds BUSY_MIN_MS. The clock is an argument; the page owns the timers (busyNextMs says when to look).
  var BUSY_DELAY_MS = 250, BUSY_MIN_MS = 300, BUSY_LONG_MS = 2000;
  function busyNew() { return { n: 0, t0: 0, on: 0, done: 0, total: 0, text: "", err: "" }; }
  function busyTick(b, now) {
    if (b.n && !b.on && now - b.t0 >= BUSY_DELAY_MS) b.on = b.t0 + BUSY_DELAY_MS;
    if (!b.n && b.on && now - b.on >= BUSY_MIN_MS) b.on = 0;
    return b;
  }
  function busyBegin(b, now, text) {
    busyTick(b, now);
    if (!b.n) { b.t0 = now; b.done = b.total = 0; b.text = text || ""; }
    else if (text) b.text = text;
    b.n++;
    return b;
  }
  // ok: the work answered, so an earlier stall (err) is over too.
  function busyEnd(b, now, ok) {
    if (b.n) b.n--;
    if (ok && !b.n) b.err = "";
    return busyTick(b, now);
  }
  // What the K2 reports, never a guess: done of total (total 0 = indeterminate) and the words before it.
  function busyProgress(b, done, total, text) {
    b.done = Math.max(0, done || 0); b.total = Math.max(0, total || 0);
    if (text !== undefined) b.text = text;
    return b;
  }
  // The op's own timeout or a lost answer: the bar turns amber with the reason until busyClear (the next user action).
  function busyFail(b, reason) { b.err = reason || "No answer from the K2"; b.n = 0; return b; }
  function busyClear(b, now) { b.err = ""; return busyTick(b, now); }
  function busyShown(b, now) { busyTick(b, now); return !!b.err || b.on > 0; }
  function busySecs(b, now) { return b.n && now - b.t0 > BUSY_LONG_MS ? Math.floor((now - b.t0) / 1000) : 0; }
  // Ms until the view next changes (show, hide, the next elapsed second), or -1 when nothing is pending.
  function busyNextMs(b, now) {
    busyTick(b, now);
    if (b.err) return -1;
    if (b.n && !b.on) return b.t0 + BUSY_DELAY_MS - now;
    if (!b.n && b.on) return b.on + BUSY_MIN_MS - now;
    if (b.n) { var el = now - b.t0; return el < BUSY_LONG_MS ? BUSY_LONG_MS + 1 - el : 1000 - el % 1000; }
    return -1;
  }
  // "Reading charger 3/7 . 4 s": the words, the K2's n/m, the elapsed seconds once the work is long.
  function busyText(b, now) {
    if (b.err) return b.err;
    var t = b.text + (b.total ? (b.text ? " " : "") + Math.min(b.done, b.total) + "/" + b.total : ""), s = busySecs(b, now);
    return s ? t + (t ? " \xb7 " : "") + s + " s" : t;
  }
  // The view a host paints: cls toggles the bar (k-bz-on), the fill (k-bz-det with p 0..1), the stall (k-bz-err) and the still
  // stripes for prefers-reduced-motion (k-bz-still; the CSS media query does the same in a browser).
  function busyView(b, now, opts) {
    var on = busyShown(b, now), det = on && !b.err && b.total > 0, cls = [];
    if (on) cls.push("k-bz-on");
    if (det) cls.push("k-bz-det");
    if (on && b.err) cls.push("k-bz-err");
    if (opts && opts.still) cls.push("k-bz-still");
    return { shown: on, busy: b.n > 0, cls: cls.join(" "), p: det ? Math.min(1, b.done / b.total) : 0, text: on ? busyText(b, now) : "", err: b.err };
  }
  // The classes and inline style a host element carries; place is "top" (a section header), "bot" (inside a button's bottom
  // edge) or "fill" (the bar is the element: the activity line under the masthead).
  function busyAttrs(v, place) {
    return { cls: "k-bz k-bz-" + (place || "top") + (v && v.cls ? " " + v.cls : ""), style: v && v.p ? "--k-bz-p:" + v.p.toFixed(3) : "" };
  }
  return {
    actCell: actCell, stepperHtml: stepperHtml, SPEC_FAMILY_NOTES: SPEC_FAMILY_NOTES, specFamilyMask: specFamilyMask, specProgress: specProgress, specSeenText: specSeenText,
    savedRows: savedRows, cardRows: cardRows, unmatchedView: unmatchedView, realVid: realVid,
    pdStep: pdStep, pdSelection: pdSelection, contractView: contractView, errorText: errorText, messageTableHtml: messageTableHtml,
    kvTableHtml: kvTableHtml, VERDICTS: VERDICTS, esc: esc, verdictCellHtml: verdictCellHtml, bracketRuns: bracketRuns, resultGridHtml: resultGridHtml,
    rowListHtml: rowListHtml, actionCellHtml: actionCellHtml, alertBandHtml: alertBandHtml,
    flowGlyph: flowGlyph, stripFields: stripFields, stripHtml: stripHtml, railHtml: railHtml, navRowsHtml: navRowsHtml, sectionHeadHtml: sectionHeadHtml,
    nwPageHtml: nwPageHtml, offScreenHtml: offScreenHtml, RING: RING, KIDS: KIDS, NW_PAGES: NW_PAGES, routeArg: routeArg, parentOf: parentOf, sectionOf: sectionOf,
    ARM_MS: ARM_MS, armPress: armPress, armExpire: armExpire, armLeftMs: armLeftMs, armCancel: armCancel, footerState: footerState,
    CEILING_MV: CEILING_MV, setCeilingMv: setCeilingMv, snapMv: snapMv, stepMv: stepMv, clampMa: clampMa, needsConfirm: needsConfirm, pdoRows: pdoRows, pdRequestFor: pdRequestFor,
    FC_MAX_QC_MV: FC_MAX_QC_MV, fcOffers: fcOffers, fcNeedsConfirm: fcNeedsConfirm, fcDetected: fcDetected,
    fcSelection: fcSelection, fcStepLevel: fcStepLevel, ROUTES: ROUTES, routeFor: routeFor, pageTitle: pageTitle, TEST_NAMES: TEST_NAMES,
    fmtV: fmtV, fmtA: fmtA, fmtW: fmtW,
    unitHtml: unitHtml, secHtml: secHtml, idBlockHtml: idBlockHtml, cellsHtml: cellsHtml, segHtml: segHtml, barRowHtml: barRowHtml, tallyHtml: tallyHtml,
    sliceHtml: sliceHtml, itemRowsHtml: itemRowsHtml, verdictBandHtml: verdictBandHtml, trendRange: trendRange, trendSvg: trendSvg, kvHtml: kvHtml, chargerAnswers: chargerAnswers, answersHtml: answersHtml,
    sinkPdo: sinkPdo, pdoWordCell: pdoWordCell, twinNote: twinNote, TWIN_PROG_WORDS: TWIN_PROG_WORDS, TWIN_AVS_LATE: TWIN_AVS_LATE, twinListRows: twinListRows, twinGridLines: twinGridLines, twinDetailRows: twinDetailRows,
    lvl: lvl, isEprPdo: isEprPdo, pdoLabel: pdoLabel, pdoKind: pdoKind, pdoBody: pdoBody, kindOfWord: kindOfWord, kindBadgeHtml: kindBadgeHtml, kindTextHtml: kindTextHtml, fcBadgeHtml: fcBadgeHtml, fcTextHtml: fcTextHtml,
    offerLabelHtml: offerLabelHtml, maxOfferHtml: maxOfferHtml, capsHtml: capsHtml, offerRows: offerRows, offerGridLines: offerGridLines, maxOffer: maxOffer, maxOfferW: maxOfferW, heroOfferW: heroOfferW, capsText: capsText, pdo1Bit: pdo1Bit, eprText: eprText, linkCable: linkCable,
    contractOf: contractOf, contractFill: contractFill, loadText: loadText, sessionNew: sessionNew, sessionAdd: sessionAdd, sessionRows: sessionRows,
    BUSY_DELAY_MS: BUSY_DELAY_MS, BUSY_MIN_MS: BUSY_MIN_MS, BUSY_LONG_MS: BUSY_LONG_MS, busyNew: busyNew, busyBegin: busyBegin, busyEnd: busyEnd,
    busyProgress: busyProgress, busyFail: busyFail, busyClear: busyClear, busyShown: busyShown, busyNextMs: busyNextMs, busyText: busyText, busyView: busyView, busyAttrs: busyAttrs
  };
})();
if (typeof module !== "undefined" && module.exports) module.exports = K2Kit;
