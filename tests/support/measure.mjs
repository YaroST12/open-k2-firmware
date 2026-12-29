// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The layout check that runs inside a page (serialised with toString): no horizontal scroll, nothing outside the screen, no
// ellipsis, no wrapped one-line cell, no two text boxes on top of each other, no "undefined"/"NaN" text. dash: the dashboard's rules
// (tests/test_weblayout.mjs), else those of the results page and the report views (tests/test_reportpage.mjs).
export function measure(atEnd, dash) {
  var W = innerWidth, out = [], memo = new Map();
  // What an element inherits from its ancestors, each looked at once: hidden, inside a closed <details>, the nearest one that clips.
  function chain(p) {
    if (!p || p === document.body) return { hid: false, shut: false, clip: null };
    var m = memo.get(p);
    if (!m) {
      var cs = getComputedStyle(p), up = chain(p.parentElement);
      m = { hid: up.hid || cs.display === "none" || cs.visibility === "hidden" || p.hidden, shut: up.shut || (p.tagName === "DETAILS" && !p.open),
            clip: cs.overflowX !== "visible" || cs.overflowY !== "visible" ? p : up.clip };
      memo.set(p, m);
    }
    return m;
  }
  function vis(e) { var r = e.getBoundingClientRect(); if (!r.width || !r.height) return false;
    var m = chain(e); return !m.hid && (!m.shut || !!e.closest("summary")); }
  function clipRoot(e) { return chain(e.parentElement).clip; }
  function inClip(e, r) { var c = clipRoot(e); while (c) { var b = c.getBoundingClientRect();
      if (r.right < b.left + 1 || r.left > b.right - 1 || r.bottom < b.top + 1 || r.top > b.bottom - 1) return false; c = clipRoot(c); } return true; }
  function label(e) { return (e.id ? "#" + e.id : e.tagName.toLowerCase() + (typeof e.className === "string" && e.className ? "." + e.className.split(" ")[0] : "")); }
  var root = document.querySelector(".k-app") || document.querySelector(".r-app") || document.body, all = Array.prototype.slice.call(root.querySelectorAll("*")), boxes = [];
  if (document.documentElement.scrollWidth > W + 1) out.push({ k: "page-hscroll", d: document.documentElement.scrollWidth - W });
  all.forEach(function (e) {
    if (!vis(e)) return;
    var own = Array.prototype.filter.call(e.childNodes, function (n) { return n.nodeType === 3 && n.nodeValue.trim(); });
    var r = e.getBoundingClientRect(), t = e.textContent.trim().slice(0, 28);
    if (inClip(e, r) && (r.right > W + 1 || r.left < -1)) out.push({ k: "outside-screen", t: label(e) + " " + t, d: Math.round(Math.max(r.right - W, -r.left)) });
    if (!own.length) return;
    var cs = getComputedStyle(e);
    if (cs.textOverflow === "ellipsis") out.push({ k: "ellipsis", t: label(e) + " " + t });
    if (cs.display !== "inline" && cs.overflowX === "visible" && e.scrollWidth > e.clientWidth + 1 && !e.closest("pre,canvas,.k-scroll" + (dash ? "" : ",svg"))) out.push({ k: "overflow-x", t: label(e) + " " + t, d: e.scrollWidth - e.clientWidth });
    var rg = document.createRange(); rg.selectNodeContents(e);
    var rects = Array.prototype.filter.call(rg.getClientRects(), function (q) { return q.width > 0 && q.height > 0; });
    if (!rects.length) return;
    // two rects on separate lines: one starts below the other's bottom (mixed type sizes on one line still overlap vertically); on the
    // dashboard their centres differ by more than 0.6 of the taller box
    var lines2 = rects.some(function (q) { return rects.some(function (p) {
      return dash ? Math.abs((q.top + q.bottom) - (p.top + p.bottom)) / 2 > 0.6 * Math.max(q.height, p.height) : q.top >= p.bottom - 1; }); });
    // one-line cells: strip, rail, masthead, buttons, pills, tails, units never wrap (the dashboard's notes inside rows may)
    if (lines2 && !e.closest(dash ? ".k-rl-note,.k-it-note" : ".r-kv") && e.closest(".k-strip,.k-rail,.k-mast,button,.k-act,.k-pill,.k-btn,.k-rl-row,.k-vc,.k-kv-v,.k-kv-l,.k-kv-k,.k-cell,.k-idb,.k-slice,.k-it,.k-cnt-c,.k-hint,.k-lvl,.k-shd,.k-trow-l,.k-vals,.k-hero,.k-pbr-h,.k-chip")) out.push({ k: "wrapped", t: label(e) + " " + t });
    var b = rg.getBoundingClientRect();
    if (inClip(e, b)) boxes.push({ e: e, b: b });
  });
  for (var i = 0; i < boxes.length; i++) for (var j = i + 1; j < boxes.length; j++) {
    var a = boxes[i], c = boxes[j];
    if (a.b.right <= c.b.left || c.b.right <= a.b.left || a.b.bottom <= c.b.top || c.b.bottom <= a.b.top) continue;   // apart: most pairs
    if (a.e.contains(c.e) || c.e.contains(a.e)) continue;
    if (!atEnd && (a.e.closest(".k-pagefoot") || c.e.closest(".k-pagefoot"))) continue;   // rows scroll under the sticky footer; the end pass checks they come out
    var ia = a.b.height * .2, ic = c.b.height * .2;   // a text box is the em box: the ink sits inside it, so lines may share the padding
    var w = Math.min(a.b.right, c.b.right) - Math.max(a.b.left, c.b.left), h = Math.min(a.b.bottom - ia, c.b.bottom - ic) - Math.max(a.b.top + ia, c.b.top + ic);
    if (w > 1 && h > 1) out.push({ k: "overlap", t: label(a.e) + " " + a.e.textContent.trim().slice(0, 16) + " | " + label(c.e) + " " + c.e.textContent.trim().slice(0, 16) });
  }
  var txt = root.innerText || ""; var bad = txt.match(/undefined|NaN|\[object|\bnull\b/g);
  if (bad) out.push({ k: "bad-text", t: bad.slice(0, 4).join(",") });
  return out;
}
export const MEASURE = "(" + measure.toString() + ")(false, false)";
export const DASH_MEASURE = "(" + measure.toString() + ")(false, true)";
// The same at the end of the scroll, footer included: nothing may stay under the sticky footer.
export const DASH_MEASURE_END = "(function(){var c=document.querySelector('.k-content');if(c)c.scrollTop=c.scrollHeight;return (" + measure.toString() + ")(true, true).filter(function(x){return x.k===\"overlap\"&&/k-foot/.test(x.t);});})()";
