/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright (C) 2026 Yaraslau Furman */
/* The two-K2 web view's data-to-view code: rig.json and rig.jsonl (tools/k2_rig.py) in, lanes, readouts and markup out.
   No DOM here: tools/web/rig.html does the events. k2_rig.py view inlines this file into the page. */
(function (root) {
  "use strict";

  var LEFT = 40, RIGHT = 8;              // px: the y labels, the right margin
  var MIN_SPAN = 0.1;                    // s: the closest zoom
  var BREAK_S = 2.5;                     // a silence this long breaks the VBUS line (a steady VBUS still gives a row a second)
  var WIDE_V = 0.5;                      // V: a folded row with min and max further apart than this held no one level
  var LATE_S = 0.35;                     // s: the event of an edge may come this long after the window that saw it first
  var EDGES = ["vbus_level", "vbus_cut", "vbus_back"];
  var MARKS = {                          // kind -> letter, words
    offers: ["O", "offers changed"], epr_off: ["E", "EPR-capable bit cleared"], epr_on: ["E", "EPR-capable bit set again"],
    vbus_cut: ["C", "VBUS cut"], hard_reset: ["H", "Hard Reset"], reboot: ["R", "K2 rebooted"],
    reboot_asked: ["R", "K2 rebooted on request"], link_lost: ["L", "link lost"], refused: ["X", "request not granted"] };

  function esc(s) {
    return String(s === undefined || s === null ? "" : s).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;").replace(/'/g, "&#39;");
  }
  function num(v, dec) { return Number(v.toFixed(dec === undefined ? 2 : dec)).toString(); }
  function secs(t) { return num(t, 3) + " s"; }
  // the run's units, in letter order, and each one's letter with the charger port's name when the run has one
  function unitsOf(data) { return Object.keys((data && data.units) || {}).sort(); }
  function unitName(data, u) {
    var port = (((data && data.units) || {})[u] || {}).port_name;
    return port ? u + " (" + port + ")" : u;
  }

  // ---- model ------------------------------------------------------------------------------------------------------------
  // A power row stands for the span_ms before t: vbus_mv is the newest sample, read at t; min and max are of all of them.
  // A wide window held no one level. The line keeps the level before it up to the edge's event; with no event it stops,
  // and the window shows only its min to max band.
  function vbusTrace(rows, events) {
    var segs = [], folds = [], seg = null, last = -1e9;
    var edges = events.filter(function (e) { return EDGES.indexOf(e.event) >= 0; });
    function at(t, v) { return { t: t, v: v, lo: v, hi: v }; }
    rows.forEach(function (r) {
      var span = (r.span_ms || 0) / 1000;
      if (r.valid === false || r.vbus_mv === undefined) { seg = null; return; }
      var p = { t: r.t, v: r.vbus_mv / 1000, lo: (r.vbus_min === undefined ? r.vbus_mv : r.vbus_min) / 1000,
                hi: (r.vbus_max === undefined ? r.vbus_mv : r.vbus_max) / 1000 };
      var from = Math.max(r.t - span, seg ? last : 0);
      if (!seg || from - last > BREAK_S) { seg = []; segs.push(seg); from = Math.max(r.t - span, 0); }
      if (span > 0 && p.hi - p.lo > WIDE_V) {
        var prev = seg[seg.length - 1], f = { t0: from, t1: r.t, lo: p.lo, hi: p.hi, band: true };
        var edge = prev && edges.filter(function (e) { return e.t > prev.t && e.t <= r.t + LATE_S; })[0];
        folds.push(f);
        p = at(r.t, p.v);
        if (edge) {
          var e = Math.max(Math.min(edge.t, r.t), from);
          seg.push(at(e, prev.v));
          if (e < r.t) seg.push(at(e, p.v));
          // a dip or a spike that the two levels do not explain stays in sight
          f.band = f.lo < Math.min(prev.v, p.v) - WIDE_V || f.hi > Math.max(prev.v, p.v) + WIDE_V;
        } else if (prev) { seg = []; segs.push(seg); }
      } else if (span > 0.3 && r.t - from > 0.05) seg.push({ t: from, v: p.v, lo: p.lo, hi: p.hi });
      seg.push(p);
      last = r.t;
    });
    return { segs: segs, folds: folds };
  }
  // Events in time order -> the offered W and the contract as [t0, t1) pieces; a gap = nothing known.
  function pieces(initial, events, t1, unknownAfter) {
    var offer = [], contract = [], o = null, c = null;
    function close(list, cur, t) { if (cur && t > cur.t0) { cur.t1 = t; list.push(cur); } return null; }
    if (initial && initial.offer && initial.offer.length) o = { t0: 0, t1: t1, w: initial.offer_w };
    if (initial && initial.contract) c = contractAt(0, initial.contract);
    events.forEach(function (e) {
      if (e.event === "offers") { o = close(offer, o, e.t); o = { t0: e.t, t1: t1, w: e.new_w }; }
      else if (e.event === "vbus_cut") o = close(offer, o, e.t);
      else if (e.event === "reboot") { o = close(offer, o, e.t); c = close(contract, c, e.t); }
      else if (e.event === "contract_made" || e.event === "contract_changed") { c = close(contract, c, e.t); c = contractAt(e.t, e); }
      else if (e.event === "contract_dropped") c = close(contract, c, e.t);
      else if (unknownAfter && unknownAfter.indexOf(e.event) >= 0) { o = close(offer, o, e.t); c = close(contract, c, e.t); }
    });
    close(offer, o, t1);
    close(contract, c, t1);
    return { offer: offer, contract: contract };
  }
  function contractAt(t, c) {
    var label = [c.mv ? num(c.mv / 1000) + " V" : "", c.ma ? num(c.ma / 1000) + " A" : ""].join(" ").trim();
    return { t0: t, t1: t, pos: c.pos, mv: c.mv, ma: c.ma, label: label || "PDO " + c.pos };
  }
  function markKind(e) {
    if (e.event === "offers") {
      if (!e.old || !e.old.length) return null;
      if (/EPR-capable bit cleared/.test(e.text)) return "epr_off";
      return /EPR-capable bit set again/.test(e.text) ? "epr_on" : "offers";
    }
    if (e.event === "reboot") return /asked/.test(e.text) ? "reboot_asked" : "reboot";
    if (e.event === "request_refused") return "refused";
    if (e.event === "link_lost" || e.event === "link_gave_up") return "link_lost";
    return e.event === "vbus_cut" || e.event === "hard_reset" ? e.event : null;
  }
  function markOf(e, more) {
    var k = markKind(e);
    if (k) return { kind: k, words: MARKS[k] };
    return more && Object.prototype.hasOwnProperty.call(more, e.event) ? { kind: e.event, words: more[e.event] } : null;
  }
  function niceMax(v, floor) {
    v = Math.max(v, floor);
    var mag = Math.pow(10, Math.floor(Math.log(v) / Math.LN10));
    var steps = [1, 1.2, 1.5, 2, 2.5, 3, 4, 5, 6, 8, 10];
    for (var i = 0; i < steps.length; i++) if (steps[i] * mag >= v - 1e-9) return steps[i] * mag;
    return 10 * mag;
  }
  // opts (the browser's multi-K2 page): marks = more event -> [letter, words]; unknownAfter = events after which the offer and
  // the contract are unknown; word = what the page calls a unit.
  function model(data, rows, opts) {
    opts = opts || {};
    var end = data.duration_s || 0;
    rows.forEach(function (r) { if (r.t > end) end = r.t; });
    end = Math.max(end, 1);
    var m = { t0: 0, t1: end, vMax: 5, wMax: 20, steps: (data.outline && data.outline.steps) || [], units: {},
              list: unitsOf(data), names: {}, word: opts.word || "Unit" };
    var vTop = 0, wTop = 0;
    m.list.forEach(function (name) {
      m.names[name] = unitName(data, name);
      var events = (data.events || []).filter(function (e) { return e.unit === name; });
      var u = pieces((data.units[name] || {}).initial, events, end, opts.unknownAfter);
      var trace = vbusTrace(rows.filter(function (r) { return r.kind === "power" && r.unit === name; }), events);
      u.vbus = trace.segs;
      u.folds = trace.folds;
      u.markers = [];
      events.forEach(function (e) {
        var k = markOf(e, opts.marks);
        if (k) u.markers.push({ t: e.t, kind: k.kind, short: k.words[0], label: k.words[1], event: e });
      });
      u.vbus.forEach(function (s) { s.forEach(function (p) { if (p.hi > vTop) vTop = p.hi; }); });
      u.folds.forEach(function (f) { if (f.hi > vTop) vTop = f.hi; });
      u.offer.forEach(function (o) { if (o.w > wTop) wTop = o.w; });
      m.units[name] = u;
    });
    m.vMax = niceMax(vTop * 1.05, 5);
    m.wMax = niceMax(wTop * 1.05, 20);
    return m;
  }

  // ---- reading and moving ------------------------------------------------------------------------------------------------
  // The VBUS reading at t: the range of a wide window that covers t, else the nearest point (of two at one time, the later).
  function vbusAt(u, t) {
    var f = u.folds.filter(function (x) { return t >= x.t0 && t <= x.t1; })[0];
    return f ? { range: true, lo: f.lo, hi: f.hi } : sampleAt(u.vbus, t);
  }
  function sampleAt(segs, t) {
    var best = null;
    segs.forEach(function (s) {
      if (t < s[0].t - 0.5 || t > s[s.length - 1].t + 1) return;
      s.forEach(function (p) { if (!best || Math.abs(p.t - t) <= Math.abs(best.t - t)) best = p; });
    });
    return best;
  }
  function pieceAt(list, t) {
    for (var i = list.length - 1; i >= 0; i--) if (t >= list[i].t0 && t <= list[i].t1) return list[i];
    return null;
  }
  function readAt(m, t, near) {
    var out = {};
    m.list.forEach(function (name) {
      var u = m.units[name], o = pieceAt(u.offer, t);
      out[name] = { v: vbusAt(u, t), w: o ? o.w : null, contract: pieceAt(u.contract, t),
                    markers: u.markers.filter(function (x) { return Math.abs(x.t - t) <= (near === undefined ? 0.25 : near); }) };
    });
    return out;
  }
  function clamp(view, full) {
    var span = Math.min(Math.max(view[1] - view[0], MIN_SPAN), full[1] - full[0]);
    var t0 = Math.min(Math.max(view[0], full[0]), full[1] - span);
    return [t0, t0 + span];
  }
  function zoom(view, factor, at, full) {
    var span = view[1] - view[0], r = span > 0 ? (at - view[0]) / span : 0.5;
    var next = Math.min(Math.max(span * factor, MIN_SPAN), full[1] - full[0]);
    return clamp([at - r * next, at - r * next + next], full);
  }
  function pan(view, frac, full) {
    var d = frac * (view[1] - view[0]);
    return clamp([view[0] + d, view[1] + d], full);
  }
  function stepView(steps, i, full) {
    var from = steps[i].t - 0.5, to = i + 1 < steps.length ? steps[i + 1].t : full[1];
    return clamp([from, to], full);
  }
  function ticks(t0, t1, n) {
    var raw = (t1 - t0) / n, mag = Math.pow(10, Math.floor(Math.log(raw) / Math.LN10));
    var step = [1, 2, 5, 10].filter(function (k) { return k * mag >= raw - 1e-12; })[0] * mag, out = [];
    for (var i = Math.ceil(t0 / step - 1e-9); i * step <= t1 + 1e-9; i++) out.push(Number((i * step).toFixed(6)));
    return out;
  }

  // ---- rows --------------------------------------------------------------------------------------------------------------
  function rowText(r) {
    if (r.kind === "step") return "step " + r.n + " " + r.action + " " + r.phase + (r.cmd && r.cmd.length ? ": " + r.cmd.join("; ") : "");
    if (r.kind === "power") return "VBUS " + r.vbus_mv + " mV (" + r.vbus_min + " to " + r.vbus_max + "), IBUS " + r.ibus_ma + " mA";
    return r.text || "";
  }
  function filterRows(rows, o) {
    var q = (o.q || "").toLowerCase(), out = [], total = 0;
    rows.forEach(function (r) {
      if (r.t < o.t0 || r.t > o.t1 || !o.kinds[r.kind]) return;
      if (r.unit ? !o.units[r.unit] : !Object.keys(o.units).some(function (u) { return o.units[u]; })) return;
      if (q && (rowText(r) + " " + (r.detail || []).join(" ")).toLowerCase().indexOf(q) < 0) return;
      total++;
      if (out.length < o.limit) out.push(r);
    });
    return { rows: out, total: total };
  }
  function offerDiff(a, b) {
    function side(x, y) { return (x || []).map(function (t) { return { text: t, mark: (y || []).indexOf(t) < 0 }; }); }
    return { old: side(a, b), new: side(b, a) };
  }

  // ---- drawing -----------------------------------------------------------------------------------------------------------
  function xOf(t, view, width) { return LEFT + (t - view[0]) / (view[1] - view[0]) * (width - LEFT - RIGHT); }
  function tOf(x, view, width) { return view[0] + (x - LEFT) / (width - LEFT - RIGHT) * (view[1] - view[0]); }
  function f1(v) { return v.toFixed(1); }
  function line(cls, x1, y1, x2, y2) {
    return '<line class="' + cls + '" x1="' + f1(x1) + '" y1="' + f1(y1) + '" x2="' + f1(x2) + '" y2="' + f1(y2) + '"/>';
  }
  function text(cls, x, y, s, anchor) {
    return '<text class="' + cls + '" x="' + f1(x) + '" y="' + f1(y) + '"' + (anchor ? ' text-anchor="' + anchor + '"' : "") + ">" + esc(s) + "</text>";
  }
  var VTOP = 16, VH = 92, WTOP = 132, WH = 52, CTOP = 192, CH = 18, MTOP = 218, MH = 18;
  // which marker keeps its place when there is no room for all: a reset, reboot, lost link or refusal, then a cut
  function rank(mk) { return mk.kind === "vbus_cut" ? 1 : /^(hard_reset|reboot|reboot_asked|link_lost|refused)$/.test(mk.kind) ? 0 : 2; }
  // The steps to draw: all of them while they have room, else one every STEP_GAP until the view is zoomed in.
  var STEP_ROOM = 32, STEP_GAP = 48;
  function stepMarks(m, view, width) {
    var seen = [], last = -1e9;
    m.steps.forEach(function (st, i) { if (st.t >= view[0] && st.t <= view[1]) seen.push({ st: st, i: i, x: xOf(st.t, view, width) }); });
    if (seen.length * STEP_ROOM <= width - LEFT - RIGHT) return { thinned: false, list: seen };
    return { thinned: true, list: seen.filter(function (o) {
      if (o.x - last < STEP_GAP) return false;
      last = o.x;
      return true;
    }) };
  }
  function laneSvg(m, name, view, width) {
    var u = m.units[name], right = width - RIGHT;
    var X = function (t) { return xOf(t, view, width); };
    var shown = function (a, b) { return b >= view[0] && a <= view[1]; };
    var YV = function (v) { return VTOP + VH - Math.min(Math.max(v / m.vMax, 0), 1) * VH; };
    var YW = function (w) { return WTOP + WH - Math.min(Math.max(w / m.wMax, 0), 1) * WH; };
    var marks = u.markers.filter(function (x) { return x.t >= view[0] && x.t <= view[1]; });
    var placed = [[], [], []], rowOf = [];   // close markers stack in up to three rows; the rest wait for a zoom
    marks.map(function (mk, i) { return i; }).sort(function (a, b) { return rank(marks[a]) - rank(marks[b]) || a - b; }).forEach(function (i) {
      var x = X(marks[i].t), r = 0;
      while (r < 3 && placed[r].some(function (o) { return Math.abs(x - o) < 15; })) r++;
      if (r < 3) placed[r].push(x);
      rowOf[i] = r < 3 ? r : -1;
    });
    var steps = stepMarks(m, view, width);
    var crowded = steps.thinned || rowOf.indexOf(-1) >= 0;   // then a line from every marker would be a fence
    var height = MTOP + MH * (1 + Math.max.apply(null, rowOf.concat([0]))) + 2;
    var id = "clip-" + name;
    var s = '<svg class="lane u-' + name + '" width="' + width + '" height="' + height + '" viewBox="0 0 ' + width + " " + height +
      '" role="img" aria-label="' + esc(m.word) + " " + esc(m.names[name]) + ': VBUS, offered power, contract and events over time">';
    s += '<defs><clipPath id="' + id + '"><rect x="' + LEFT + '" y="0" width="' + (right - LEFT) + '" height="' + height + '"/></clipPath></defs>';
    [[YV, [0, m.vMax / 2, m.vMax], " V"], [YW, [0, m.wMax], " W"]].forEach(function (a) {
      a[1].forEach(function (v) {
        s += line("grid", LEFT, a[0](v), right, a[0](v)) + text("ylab", LEFT - 4, a[0](v) + 3.5, num(v, 1) + a[2], "end");
      });
    });
    s += text("plab", LEFT, VTOP - 5, "VBUS") + text("plab", LEFT, WTOP - 5, "Offered") + text("ylab", LEFT - 4, CTOP + 12, "PD", "end");
    s += '<g clip-path="url(#' + id + ')">';
    steps.list.forEach(function (o) { s += line("stepline", o.x, 2, o.x, height - 2); });
    u.folds.forEach(function (f) {
      if (!f.band || !shown(f.t0, f.t1)) return;
      s += '<rect class="band" x="' + f1(X(f.t0)) + '" y="' + f1(YV(f.hi)) + '" width="' + f1(Math.max(X(f.t1) - X(f.t0), 1)) +
        '" height="' + f1(Math.max(YV(f.lo) - YV(f.hi), 1)) + '"/>';
    });
    u.vbus.forEach(function (seg) {
      if (!shown(seg[0].t, seg[seg.length - 1].t)) return;
      var hi = seg.map(function (p) { return f1(X(p.t)) + "," + f1(YV(p.hi)); });
      var lo = seg.map(function (p) { return f1(X(p.t)) + "," + f1(YV(p.lo)); }).reverse();
      s += '<polygon class="band" points="' + hi.concat(lo).join(" ") + '"/>';
      s += '<polyline class="vline" points="' + seg.map(function (p) { return f1(X(p.t)) + "," + f1(YV(p.v)); }).join(" ") + '"/>';
    });
    var d = "", prev = null;
    u.offer.forEach(function (o) {
      if (!shown(o.t0, o.t1)) return;
      var x0 = X(o.t0), y = YW(o.w);
      d += prev && prev.t1 === o.t0 ? " V" + f1(y) : " M" + f1(x0) + " " + f1(y);
      d += " H" + f1(Math.max(X(o.t1), x0 + 1));
      prev = o;
    });
    s += '<path class="wline" d="' + d.trim() + '"/>';
    u.contract.forEach(function (c) {
      if (!shown(c.t0, c.t1)) return;
      var a = Math.max(X(c.t0), LEFT), b = Math.min(X(c.t1), right), w = Math.max(b - a - 2, 1);
      s += '<g><title>' + esc("contract " + c.label + ", " + secs(c.t0) + " to " + secs(c.t1)) + "</title>";
      s += '<rect class="contract" x="' + f1(a + 1) + '" y="' + CTOP + '" width="' + f1(w) + '" height="' + CH + '" rx="3"/>';
      if (w > c.label.length * 6.6 + 6) s += text("clab", a + 5, CTOP + 12.5, c.label);
      s += "</g>";
    });
    s += "</g>";
    marks.forEach(function (mk, i) {
      if (rowOf[i] < 0) return;
      var x = Math.min(Math.max(X(mk.t), LEFT), right), y = MTOP + MH * rowOf[i] + 7;
      s += '<g class="mk mk-' + mk.kind + '" data-unit="' + name + '" data-i="' + u.markers.indexOf(mk) + '" tabindex="0"><title>' +
        esc(mk.label + " at " + secs(mk.t) + ": " + mk.event.text) + "</title>";
      if (!crowded) s += line("mkline", x, VTOP, x, y - 7);
      s += '<circle class="hit" cx="' + f1(x) + '" cy="' + y + '" r="12"/>';
      s += '<circle class="marker" cx="' + f1(x) + '" cy="' + y + '" r="7"/>';
      s += text("mklet", x, y + 3.5, mk.short, "middle") + "</g>";
    });
    s += '<line class="cross" x1="0" y1="4" x2="0" y2="' + (height - 4) + '" visibility="hidden"/>';
    return s + "</svg>";
  }
  function axisSvg(m, view, width) {
    var right = width - RIGHT, marks = stepMarks(m, view, width);
    var s = '<svg class="axis" width="' + width + '" height="46" viewBox="0 0 ' + width + ' 46" role="img" aria-label="Time and steps' +
      (marks.thinned ? ", zoom in for every step" : "") + '">';
    var rowEnd = [-1e9, -1e9];
    marks.list.forEach(function (o) {
      var st = o.st, i = o.i, x = o.x;
      var next = i + 1 < m.steps.length ? xOf(m.steps[i + 1].t, view, width) : right;
      var full = st.n + " " + st.title, label = !marks.thinned && full.length * 6.2 <= Math.max(next - x, 0) * 2 ? full : String(st.n);
      var w = label.length * 6.2 + 6, r = x >= rowEnd[0] ? 0 : 1;
      if (x < rowEnd[r]) { label = String(st.n); w = label.length * 6.2 + 6; r = x >= rowEnd[0] ? 0 : x >= rowEnd[1] ? 1 : -1; }
      if (r < 0) return;   // steps this close share the two rows of labels: zoom in
      var tx = Math.min(x, right - label.length * 6.2);
      s += '<g class="steplab" data-step="' + i + '" tabindex="0" role="button"><title>' + esc("zoom to step " + full) + "</title>";
      s += line("stepline", x, 3 + r * 12, x, 46);
      s += text("slab", Math.max(tx, LEFT) + 3, 11 + r * 12, label) + "</g>";
      rowEnd[r] = x + w;
    });
    ticks(view[0], view[1], Math.max(3, Math.floor((width - LEFT) / 80))).forEach(function (t) {
      var x = xOf(t, view, width);
      s += line("tick", x, 40, x, 46);
      s += text("tlab", x, 37, secs(t), x > right - 24 ? "end" : x < LEFT + 24 ? "start" : "middle");
    });
    return s + "</svg>";
  }

  // ---- markup ------------------------------------------------------------------------------------------------------------
  function pill(status) {
    var k = status === "ok" ? "k-ok" : status === "failed" ? "k-bad" : "";
    var icon = status === "ok" ? "✓ " : status === "failed" ? "✕ " : "● ";
    return '<span class="k-pill ' + k + '">' + icon + esc(status) + "</span>";
  }
  function chargerText(c) {
    if (!c) return "not identified";
    var hex = function (v) { return ("000" + (v || 0).toString(16)).slice(-4); };
    return [c.vendor, c.model, hex(c.vid) + ":" + hex(c.pid)].filter(Boolean).join(" ");
  }
  // part: "title" = the name and the result, "units" = the K2s and the notes; none = both
  function headerHtml(d, part) {
    var t = '<div class="hrow"><h1>K2 rig: ' + esc(d.scenario) + "</h1>" + pill(d.status) + "</div>";
    if (d.reason) t += '<p class="reason">' + esc(d.reason) + "</p>";
    if (part === "title") return t;
    var s = (part ? "" : t) + '<div class="units">';
    unitsOf(d).forEach(function (name) {
      var u = d.units[name];
      var sync = u.sync || { spread_ms: 0, boots: [] };
      var shift = (sync.boots || []).reduce(function (a, b) { return a + b.shift_ms; }, 0);
      var items = [["K2 port", u.id], ["Chip", u.chip + (u.hw ? " (" + u.hw + ")" : "")], ["Firmware", u.firmware],
                   ["Charger", chargerText(u.charger)], ["Sync spread", num(sync.spread_ms, 1) + " ms"]];
      if (u.cable && u.cable !== "none") items.push(["Cable presented", u.cable + (u.cable_read ? ", read by the charger" : ", not read by the charger")]);
      else if (u.cable) items.push(["Cable presented", "none"]);
      if (u.detach_with) items.push(["Detaches with", u.detach_with]);
      if (shift && Math.abs(shift) >= sync.spread_ms) items.push(["K2 clock moved", num(shift, 0) + " ms against the PC (mapped)"]);
      s += '<section class="ucard u-' + name + '"><h2><i class="key"></i>Unit ' + esc(unitName(d, name)) + "</h2><dl>" +
        items.map(function (i) { return "<dt>" + i[0] + "</dt><dd>" + esc(i[1]) + "</dd>"; }).join("") + "</dl></section>";
    });
    s += "</div>";
    s += '<p class="k-note">Events of different units closer than ' + esc(num(d.sync_pair_ms || 0, 1)) + " ms have no known order.</p>";
    (d.notes || []).forEach(function (n) { s += '<p class="k-note">Note: ' + esc(n) + "</p>"; });
    return s;
  }
  function stepsHtml(d) {
    var o = d.outline || { before: [], steps: [] }, events = d.events || [], s = "";
    var bounds = o.steps.map(function (x) { return x.t; }).concat([Infinity]);
    function compare(from, to) {
      return events.map(function (e, i) {
        if (e.event !== "offers" || e.t < from || e.t >= to || !e.old || !e.old.length) return "";
        return '<button class="k-btn cmp" data-ev="' + i + '">Compare offers of ' + esc(e.unit) + " at " + esc(secs(e.t)) + "</button>";
      }).join("");
    }
    if (o.before.length) {
      s += '<section class="step"><h3>Before the first step</h3><ul>' +
        o.before.map(function (b) { return '<li class="u-' + esc(b.unit) + '"><b>' + esc(b.unit) + "</b> " + esc(b.text) + "</li>"; }).join("") +
        "</ul>" + compare(-Infinity, bounds[0]) + "</section>";
    }
    o.steps.forEach(function (st, i) {
      s += '<section class="step"><h3><button class="k-btn zstep" data-step="' + i + '">Step ' + esc(st.n) + ": " + esc(st.title) + "</button></h3>";
      s += '<p class="k-note">at ' + esc(secs(st.t)) + ": " + esc(st.cmd) + (st.rc ? " (exit " + esc(st.rc) + ")" : "") +
        (st.args ? " " + esc(st.args) : "") + '</p><div class="outcomes">';
      unitsOf(d).forEach(function (name) {
        if (!st.units[name]) return;
        s += '<div class="u-' + name + '"><h4><i class="key"></i>Unit ' + esc(unitName(d, name)) + "</h4><ul>" +
          st.units[name].map(function (l) { return "<li>" + esc(l) + "</li>"; }).join("") + "</ul></div>";
      });
      s += "</div>" + st.notes.map(function (n) { return '<p class="k-note">' + esc(n) + "</p>"; }).join("") + compare(bounds[i], bounds[i + 1]) + "</section>";
    });
    return s;
  }
  function readoutHtml(m, t) {
    if (t === null) return '<p class="k-note">Hover, tap or use the arrow keys on the chart to read every ' + esc(m.word.toLowerCase()) + " at one time.</p>";
    // one small table, so that the readout covers little of the chart it sits on
    var r = readAt(m, t), s = '<table><thead><tr><th scope="col">At ' + esc(secs(t)) + "</th>" + m.list.map(function (name) {
      return '<th scope="col" class="u-' + name + '"><i class="key"></i>' + esc(m.word) + " " + esc(m.names[name]) + "</th>";
    }).join("") + "</tr></thead><tbody>";
    var lines = [
      ["VBUS", function (u) {
        if (!u.v) return "no sample";
        if (u.v.range) return num(u.v.lo) + " to " + num(u.v.hi) + "\xa0V";   // "V" does not wrap alone
        return num(u.v.v) + " V" + (u.v.hi - u.v.lo > 0.05 ? " (" + num(u.v.lo) + " to " + num(u.v.hi) + ")" : "");
      }],
      ["Offered", function (u) { return u.w === null ? "none" : num(u.w, 0) + " W"; }],
      ["Contract", function (u) { return u.contract ? u.contract.label : "none"; }]];
    lines.forEach(function (l) {
      s += '<tr><th scope="row">' + l[0] + "</th>" + m.list.map(function (name) { return "<td>" + esc(l[1](r[name])) + "</td>"; }).join("") + "</tr>";
    });
    s += "</tbody></table>";
    m.list.forEach(function (name) {
      s += r[name].markers.map(function (x) { return "<p>" + esc(m.word + " " + m.names[name] + ": " + x.label + " at " + secs(x.t)) + "</p>"; }).join("");
    });
    return s;
  }
  function offersHtml(e) {
    var d = offerDiff(e.old, e.new);
    function list(items, gone) {
      return "<ul>" + items.map(function (i) {
        return "<li" + (i.mark ? ' class="mark"' : "") + ">" + (i.mark ? (gone ? "gone: " : "new: ") : "") + esc(i.text) + "</li>";
      }).join("") + "</ul>";
    }
    var watts = function (w) { return w === undefined ? "" : ", " + esc(num(w, 0)) + " W"; };
    return '<h2 class="k-h">Unit ' + esc(e.unit) + ": offers at " + esc(secs(e.t)) + '</h2><div class="outcomes">' +
      "<div><h4>Before" + watts(e.old_w) + "</h4>" + list(d.old, true) + "</div>" +
      "<div><h4>After" + watts(e.new_w) + "</h4>" + list(d.new, false) + "</div></div>" +
      '<p class="k-note">' + esc(e.text) + "</p>";
  }
  function rowsHtml(list) {
    return list.map(function (r) {
      return '<li class="u-' + esc(r.unit || "") + '"><span class="rt">' + esc((+r.t).toFixed(3)) + '</span><span class="ru">' + esc(r.unit || "") +
        '</span><span class="rk">' + esc(r.kind) + '</span><span class="rx">' + esc(rowText(r)) +
        (r.detail && r.detail.length ? "<small>" + r.detail.map(esc).join("<br>") + "</small>" : "") + "</span></li>";
    }).join("");
  }

  var api = { esc: esc, unitsOf: unitsOf, unitName: unitName, model: model, readAt: readAt, zoom: zoom, pan: pan, clamp: clamp, stepView: stepView, ticks: ticks,
    filterRows: filterRows, rowText: rowText, offerDiff: offerDiff, xOf: xOf, tOf: tOf, laneSvg: laneSvg, axisSvg: axisSvg,
    headerHtml: headerHtml, stepsHtml: stepsHtml, readoutHtml: readoutHtml, offersHtml: offersHtml, rowsHtml: rowsHtml };
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  else root.RigView = api;
})(this);
