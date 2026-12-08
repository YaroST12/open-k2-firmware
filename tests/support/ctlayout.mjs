// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Charger-test layout fixtures and the in-page check of the ResultGrid rows and the step table (tests/test_ctlayout.mjs,
// tests/support/shoot_ctlayout.mjs).
import { S, PD, REQ, NOOFFER, baseus, withIndex } from "./ctfixture.mjs";

export const m = (mv) => Math.round(mv * 0.9995);   // a measured value a little under the target: "10.994 V"

const fixed = (mv, ma) => (((mv / 50) << 10) | (ma / 10)) >>> 0;
const ufcsMode = (lo, hi, ilo, ihi) => ((ihi / 50 << 25) | (ilo / 50 << 18) | (hi / 100 << 9) | lo / 100) >>> 0;
const said = (row, detail_reason) => ({ ...row, detail_reason });

// A Deep run of a 140 W brick: PD with seven levels (wraps) in two current runs, PPS, SCP "detected" plus four levels and a
// sweep under the S mark (wraps), AFC, UFCS six levels in two modes (wraps; "mode ..." details), the QC Class B "Class A
// only" skips, the Xiaomi chain and a mode it unlocked ("now ..."), VOOC skipped. detail_reason as the decoder sends it.
export function deep() {
  const s = [];
  [[5000, 3000], [9000, 3000], [12000, 3000], [15000, 3000], [20000, 5000]].forEach(([mv, ma], i) =>
    s.push(S("pd3x-fixed", mv, "pass", { pos: i + 1, pdo: fixed(mv, ma), measured: m(mv) })));
  for (const [mv, i] of [[28000, 8], [36000, 9]]) s.push(S("epr", mv, "pass", { pos: i, pdo: fixed(mv, 5000), measured: m(mv) }));
  for (const t of [5000, 8000, 11000]) s.push(S("pps", t, "pass", { pos: 6, pdo: 3235656292, measured: m(t) }));
  s.push(said(S("pps", 5000, "pass", { pos: 6, pdo: 3235656292, sweep: true, detail: 121, measured: m(11000) }), "deep sweep (121 points)"));
  s.push(said(S("pd3x-fixed", 0, "pass", { pos: 0, detail: 20, reason: "Xiaomi chain", mi: true }), "done, verified"));
  s.push(S("pps", 11000, "pass", { pos: 6, pdo: 0xC0DC3264, ma: 5000, mi: true, measured: m(11000) }));
  s.push(S("scp", 5000, "pass", { detail: 15, measured: m(5000) }));   // "detected": the wide word that wraps the SCP line
  for (const [mv, ma] of [[10000, 2250], [12000, 2250], [4500, 3000]]) s.push(S("scp", mv, mv === 4500 ? "skip" : "pass", { ma, measured: m(mv), reason: mv === 4500 ? REQ : undefined }));
  s.push(said(S("scp", 11000, "pass", { sweep: true, detail: 71, pdo: 11000 * 65536 + 4500, ma: 3000, measured: m(11000) }), "deep sweep (71 points)"));
  for (const mv of [5000, 9000, 12000]) s.push(S("fcp", mv, "pass", { measured: m(mv) }));
  for (const mv of [9000, 12000]) s.push(S("afc", mv, "pass", { measured: m(mv) }));
  for (const mv of [5000, 3400, 4400, 5500]) s.push(S("ufcs", mv, "pass", { pdo: ufcsMode(3400, 5500, 1000, 3000), ma: 3000, measured: m(mv) }));
  for (const mv of [8200, 11000]) s.push(S("ufcs", mv, "pass", { pdo: ufcsMode(5500, 11000, 1000, 4000), ma: 4000, measured: m(mv) }));
  for (const a of ["qc2", "qc3"]) for (const mv of [5000, 9000, 12000]) s.push(S(a, mv, "pass", { measured: m(mv) }));
  s.push(S("qc2", 20000, "skip", { reason: "Class A only (12 V max)", measured: 11989 }));
  s.push(S("qc3", 20000, "skip", { reason: "Class A only (12 V max)", measured: 11989 }));
  s.push(S("qc3", 12000, "skip", { reason: "Class A only (12 V max)" }));
  s.push(S("vooc", 5000, "skip", { reason: NOOFFER }));
  return withIndex(s);
}
// The step table's detail lines a Deep run must show, word for word (none of them with "none").
export const DEEP_NOTES = ["Xiaomi chain / done, verified", "now PPS 5-11V 5A", "mode 3.4-5.5V 1-3A", "mode 5.5-11V 1-4A", "deep sweep (71 points)", "deep sweep (121 points)", "Class A only (12 V max)", "request failed", "not advertised"];
// Failures and skips with the longest reasons the K2 sends.
export function failing() {
  const s = baseus().map((r) => ({ ...r, measured_mv: r.result === "fail" ? 7412 : r.target_mv ? m(r.target_mv) : 0 }));
  s.push(S("ufcs", 11000, "skip", { reason: "D+/D- open: flip or data cable" }));
  s.push(S("qc3", 9000, "fail", { measured: 5012 }));
  s.push(S("qc2", 12000, "skip", { reason: "HID-cable loop: 5V lock" }));
  s.push(S("svooc", 5000, "skip", { reason: "VID not OPPO/OnePlus/vivo" }));
  s.push(S("afc", 12000, "fail", { measured: 9003, reason: "source shut off (needs replug)" }));
  return withIndex(s);
}

// In-page: every ResultGrid row holds its cells and bracket labels with a clear gap to its bottom rule; every step cell is one
// line; the step note sits below its pill, not on it.
export function layoutCheck() {
  var bad = [];
  function lines(e) {   // the lines of e's own text (child elements are checked on their own)
    var ys = {};
    Array.prototype.forEach.call(e.childNodes, function (n) { if (n.nodeType !== 3 || !n.nodeValue.trim()) return;
      var rg = document.createRange(); rg.selectNodeContents(n);
      Array.prototype.forEach.call(rg.getClientRects(), function (q) { if (q.width > 0) ys[Math.round(q.top)] = 1; }); });
    return Object.keys(ys).length; }
  document.querySelectorAll(".k-rg-row").forEach(function (row, i) {
    var rb = row.getBoundingClientRect(), bw = parseFloat(getComputedStyle(row).borderBottomWidth) || 0;
    if (parseFloat(getComputedStyle(row).borderTopLeftRadius) > 0) bad.push({ k: "row-box", row: i, t: row.textContent.slice(0, 20) });   // a row never wears a section box
    var next = row.nextElementSibling, nb = next ? next.getBoundingClientRect() : null;
    row.querySelectorAll(".k-vc, .k-vc *, .k-br, .k-rg-label, .k-rg-label *").forEach(function (e) {
      var r = e.getBoundingClientRect(); if (!r.height) return;
      var t = e.textContent.trim();
      if (r.top < rb.top - 0.5 || r.bottom > rb.bottom - bw + 0.5) bad.push({ k: "outside-row", row: i, t: t, d: [r.top - rb.top, rb.bottom - r.bottom] });
      if (e.classList.contains("k-br") && nb) {   // the label's glyphs, not its padded box
        var tr = document.createRange(); tr.selectNodeContents(e); var tb = tr.getBoundingClientRect();
        if (nb.top - tb.bottom < 3) bad.push({ k: "bracket-touches-next", row: i, t: t, gap: nb.top - tb.bottom });
      }
      if (lines(e) > 1) bad.push({ k: "wrapped", row: i, t: t });
      if ((e.matches(".k-vc, .k-rg-label") && e.scrollWidth > e.clientWidth + 1)) bad.push({ k: "cut", row: i, t: t, d: e.scrollWidth - e.clientWidth });
      if (e.classList.contains("k-br")) {   // a bracket's text inside its span
        var br = document.createRange(); br.selectNodeContents(e); var bb = br.getBoundingClientRect(), eb = e.getBoundingClientRect();
        if (bb.width > eb.width + 1) bad.push({ k: "bracket-cut", row: i, t: t, d: bb.width - eb.width });
      }
    });
  });
  document.querySelectorAll("#ct-results td").forEach(function (td, i) {
    if (td.classList.contains("mono") && lines(td) > 1) bad.push({ k: "step-cell-wrapped", t: td.textContent });
    var p = td.querySelector(".pill"), n = td.classList.contains("note") ? td : td.querySelector(".note");
    if (p && n && n.textContent && n.getBoundingClientRect().top < p.getBoundingClientRect().bottom + 2) bad.push({ k: "note-on-pill", t: n.textContent });
    if (n && /(^| )none( |$)/.test(n.textContent)) bad.push({ k: "none-detail", t: n.textContent });
    if (n && td.classList.contains("note")) {   // the detail line: clear of the pill above it
      var pp = td.parentElement.previousElementSibling, pl = pp && pp.querySelector(".pill");
      var rg = document.createRange(); rg.selectNodeContents(n); var nr = rg.getBoundingClientRect(), pr = pl && pl.getBoundingClientRect();
      if (pl && nr.left < pr.right && nr.right > pr.left && nr.top < pr.bottom + 2) bad.push({ k: "note-on-pill", t: n.textContent });
    }
  });
  var sc = document.querySelector("#ct-results .test-scroll");
  if (sc && innerWidth >= 1000 && sc.scrollWidth > sc.clientWidth + 1) bad.push({ k: "steps-scroll-desktop", d: sc.scrollWidth - sc.clientWidth });
  return bad;
}

