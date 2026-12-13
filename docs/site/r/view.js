// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// The results page (/r/): reads the record in the address (K2Records.read: records.js, card.js, pdspec.js), draws it with the
// dashboard's own renderer (K2Report, tools/web/k2report.js, tier "qr": what the QR carries), saves every reading to the browser's
// history (K2History, shared with the dashboard on the same origin), and offers the text for sharing: Copy puts the QR's text on
// the clipboard, Share link hands the address to the phone's share sheet. The Paste box takes that text, or a whole link, on another
// device. Every value is escaped by the renderer; nothing here talks to a network.
(function () {
  var $ = function (id) { return document.getElementById(id); };
  // The shared modules come from the site root (make site): one that did not load is said, never drawn as an empty page.
  var NEED = { K2Proto: "k2proto.js", K2Kit: "k2kit.js", K2Report: "k2report.js", K2History: "k2history.js", CtGrid: "ctgrid.js",
               K2CardSteps: "cardsteps.js", K2Card: "card.js", K2Records: "records.js" };
  var missing = Object.keys(NEED).filter(function (k) { return typeof window[k] === "undefined"; }).map(function (k) { return NEED[k]; });
  var late = $("r-load");
  if (late) late.hidden = !missing.length;
  if (missing.length) {
    if (late) late.textContent = "The page's tables did not load (" + missing.join(", ") + "). Reload the page.";
    return;
  }
  var R = K2Report, H = new K2History.Store();
  var S = { text: null, rd: null, sel: undefined, picks: [], editing: null, armed: null, entries: [], cmp: null, narrow: null, open: null, wait: null };

  function narrow() { return $("r-page").clientWidth < 700; }
  function title(t) { $("r-name").textContent = t; document.title = t + " - Open-K2 results"; }

  function specTier(rd) { return rd.version === "b" ? "full" : "qr"; }   // a K2B text holds the whole blob
  function reportHtml(rd, n) {
    if (rd.kind === "card") return R.cardReportHtml(rd.data, { tier: "qr", narrow: n, cardSteps: R.stepsOf(rd) });
    if (rd.kind === "pdspec") return R.specReportHtml(rd.data, { tier: specTier(rd), narrow: n });
    if (rd.kind === "pdcaps") return R.capsRecordHtml(rd.data, n);
    return R.viewHtml(rd.view, n);
  }
  var TITLES = { card: "Charger results", pdspec: "PD Spec", emarker: "Cable", pdcaps: "Offers", identity: "Firmware", boot: "Boot report", text: "Text" };

  function drawReport() {
    var n = narrow(), rep = $("r-report");
    if (S.cmp) {
      rep.innerHTML = S.cmp.kind === "pdspec" ? R.compareHtml(S.cmp.a, S.cmp.b, { narrow: n, whenA: S.cmp.wa, whenB: S.cmp.wb })
        : R.compareCardsHtml(S.cmp.a, S.cmp.b, { narrow: n, whenA: S.cmp.wa, whenB: S.cmp.wb });
      rep.hidden = false; $("r-share").hidden = true; $("r-welcome").hidden = true;
      title("Compare runs");
      return;
    }
    if (!S.rd) { rep.hidden = true; $("r-share").hidden = true; return; }
    rep.innerHTML = reportHtml(S.rd, n);
    rep.hidden = false; $("r-welcome").hidden = true;
    $("r-share").hidden = false;
    $("r-text").value = S.text;
    title(TITLES[S.rd.kind] || "Results");
  }
  function drawHistory() {
    $("r-history").innerHTML = R.historyHtml({ entries: S.entries, sel: S.sel, picks: S.picks }, { narrow: narrow(), editing: S.editing });
    if (S.editing) { var i = document.querySelector("[data-rename]"); if (i) { i.focus(); i.select(); } }
    if (S.armed) {
      var b = document.querySelector('[data-' + S.armed.what + '="' + CSS.escape(S.armed.id) + '"]') || (S.armed.what === "act" ? document.querySelector('[data-act="h-clear"] .k-act-t') : null);
      if (b) { b.textContent = "CONFIRM"; b.classList.add("r-armed"); }
    }
  }
  function refresh() { return H.list().then(function (a) { S.entries = a; drawHistory(); }, function () { S.entries = []; drawHistory(); }); }
  function problem(msg) { var p = $("r-problem"); p.hidden = !msg; p.textContent = msg || ""; }

  // ---- a two-part link: the parts meet here ---------------------------------------------------------------------------------
  // A record past one code comes as two links (docs/features/QR_SHARE.md "Two-part link"). A phone camera opens each in a new tab, so the
  // parts meet in localStorage (one per site, shared by its tabs; sessionStorage is per tab), keyed by the run's id and kept
  // PART_TTL. The set complete, the joined record is an ordinary one-code text ("1s.<...>"): history, Copy, Share link, the
  // address and Compare take it like any reading. Parts of two runs have two ids and never join.
  var PART_KEY = "k2-parts:", PART_TTL = 30 * 60 * 1000;
  var PART_WHAT = { pdspec: "PD Spec run", card: "charger test result", emarker: "cable", pdcaps: "charger offers list", identity: "firmware record", boot: "boot report" };
  function partStore() { try { var st = window.localStorage; st.getItem(PART_KEY); return st; } catch (e) { return null; } }
  function partSet(st, key) { try { var v = JSON.parse(st.getItem(PART_KEY + key)); return v && v.parts ? v : null; } catch (e) { return null; } }
  function partPurge(st, now) {
    for (var i = st.length - 1; i >= 0; i--) {
      var k = st.key(i);
      if (k && k.indexOf(PART_KEY) === 0) { var v = partSet(st, k.slice(PART_KEY.length)); if (!v || !(now - v.at < PART_TTL)) st.removeItem(k); }
    }
  }
  // Part texts (one per line) -> {joined: the whole record's text} once this tab's and the stored parts make the set, else
  // {wait: what is in}. Throws (K2Card errors) on a part that does not read, parts of two runs, or a set that does not add up.
  function gather(t) {
    var lines = t.split("\n"), ps = lines.map(K2Card.splitPart), p0 = ps[0], st = partStore(), now = Date.now(), held = { at: now, parts: {} };
    ps.forEach(function (p) { if (p.key !== p0.key) throw K2Card.CardError("part-mixed", "These codes are parts of two different runs. Scan both codes of one run."); });
    if (st) { partPurge(st, now); var h = partSet(st, p0.key); if (h) held.parts = h.parts; }
    ps.forEach(function (p, i) { held.parts[p.index] = lines[i]; });
    if (st) { try { st.setItem(PART_KEY + p0.key, JSON.stringify(held)); } catch (e) { st = null; } }
    var have = Object.keys(held.parts).map(Number).sort();
    if (have.length < p0.count) return { wait: { key: p0.key, kind: p0.kind, count: p0.count, have: have, text: t, kept: !!st } };
    try { return { joined: K2Card.joinParts(have.map(function (i) { return K2Card.splitPart(held.parts[i]); })) }; }
    catch (e) { if (st) st.removeItem(PART_KEY + p0.key); throw e; }   // a damaged set is not kept
  }
  // "Scan the other code", with what is in so far.
  function drawWait(w) {
    var what = PART_WHAT[w.kind] || "K2 result", miss = [];
    for (var i = 1; i <= w.count; i++) if (w.have.indexOf(i) < 0) miss.push(i);
    $("r-wait-t").textContent = "Part " + w.have.join(" and ") + " of " + w.count;
    $("r-wait-n").textContent = w.have.length + " of " + w.count + " codes in";
    $("r-wait-text").textContent = "This " + what + " takes " + w.count + " codes. Part " + w.have.join(" and ") + " is in. " +
      "Press + on the K2 to show part " + miss.join(" and ") + ", then scan it. " +
      (w.kept ? "This browser keeps part " + w.have.join(" and ") + " for 30 minutes, so part " + miss.join(" and ") + " can open in a new tab."
              : "This browser keeps no data, so the parts cannot meet across tabs. Paste both links into the box below, one per line.");
    $("r-wait").hidden = false; $("r-report").hidden = true; $("r-share").hidden = true; $("r-welcome").hidden = true;
    title(TITLES[w.kind] ? TITLES[w.kind] + ", part " + w.have.join(" and ") + " of " + w.count : "Results");
  }

  // Draws a share text; source: "qr" (the address), "paste", "history". Returns true when it could be read.
  function show(text, source) {
    S.cmp = null;
    var t = R.shareText(text);
    if (!t) { if (source !== "qr" || text) problem(source === "qr" ? "This link has no K2 result in it." : "That text is not a K2 result. Paste the text from COPY TEXT, or the whole link."); return false; }
    if (R.partText(t.split("\n")[0])) {   // a part of a two-part link: gather first
      var g;
      try { g = gather(t); } catch (e) { problem(e && e.message ? e.message : "This code could not be read."); return false; }
      problem("");
      if (g.wait) { S.wait = g.wait; S.rd = null; drawWait(g.wait); return false; }   // no older report redrawn under it
      t = g.joined;
      if (source === "qr") setHash(t);   // the address holds the whole record now: a reload shows it
    }
    S.wait = null; $("r-wait").hidden = true;
    var rd;
    try { rd = R.readEntry(t); } catch (e) { problem(e && e.message ? e.message : "This result could not be read."); return false; }
    problem("");
    S.text = t; S.rd = rd;
    drawReport();
    var e = R.entryOf(rd, t, source === "history" ? undefined : source);
    if (source !== "history") H.save(e).then(function (r) { if (r.fp !== undefined) S.sel = r.fp; return refresh(); })["catch"](function () { /* no storage: the page still shows it */ });
    return true;
  }
  function msg(text, good) { var m = $("r-share-msg"); m.hidden = !text; m.textContent = text || ""; m.className = "r-msg" + (good ? " r-good" : text ? " r-bad" : ""); }
  function copyText(t, what) {
    var done = function () { msg(what + " copied.", true); };
    if (navigator.clipboard && window.isSecureContext) return navigator.clipboard.writeText(t).then(done, function () { selectFallback(t, what); });
    selectFallback(t, what);
  }
  // No clipboard (an http page, an old browser): the text is selected in the field, so the phone's own Copy works.
  function selectFallback(t, what) {
    var f = $("r-text");
    f.value = t; f.focus(); f.select();
    var ok = false;
    try { ok = document.execCommand("copy"); } catch (e) { ok = false; }
    msg(ok ? what + " copied." : "The text is selected. Use your device's Copy.", ok);
  }
  function link() {
    var url = R.linkFor(S.text, location.href);
    if (navigator.share) return navigator.share({ title: "K2 result", url: url })["catch"](function () { /* the user closed the sheet */ });
    copyText(url, "Link");
  }

  function arm(what, id, fire) {
    var now = Date.now();
    if (S.armed && S.armed.what === what && S.armed.id === id && now - S.armed.at < 5000) { S.armed = null; fire(); return; }
    S.armed = { what: what, id: id, at: now };
    drawHistory();
    setTimeout(function () { if (S.armed && S.armed.at === now) { S.armed = null; drawHistory(); } }, 5000);
  }
  function compare() {
    var es = S.picks.map(function (id) { return S.entries.filter(function (e) { return e.id === id; })[0]; });
    if (es.length !== 2 || !es[0] || !es[1]) return;
    if (es[0].kind !== es[1].kind || (es[0].kind !== "pdspec" && es[0].kind !== "card")) { problem("Compare takes two PD Spec runs or two charger cards."); return; }
    try {
      var a = R.readEntry(es[0].payload).data, b = R.readEntry(es[1].payload).data;
      S.cmp = { kind: es[0].kind, a: a, b: b, wa: es[0].saved.replace("T", " ").slice(0, 16), wb: es[1].saved.replace("T", " ").slice(0, 16) };
      problem(""); drawReport(); window.scrollTo(0, 0);
    } catch (e) { problem(e.message); }
  }
  function onClick(ev) {
    var t = ev.target.closest("[data-open],[data-pick],[data-edit],[data-del],[data-item],[data-act],[data-mx],[data-ck]");
    if (!t) return;
    var d = t.dataset;
    if (d.open) { var e = S.entries.filter(function (x) { return x.id === d.open; })[0]; if (e) { show(e.payload, "history"); setHash(e.payload); window.scrollTo(0, 0); } }
    else if (d.pick) { var i = S.picks.indexOf(d.pick); if (i >= 0) S.picks.splice(i, 1); else { S.picks.push(d.pick); if (S.picks.length > 2) S.picks.shift(); } drawHistory(); }
    else if (d.edit) { S.editing = d.edit; drawHistory(); }
    else if (d.del) arm("del", d.del, function () { H.remove(d.del).then(refresh); S.picks = S.picks.filter(function (x) { return x !== d.del; }); });
    else if (d.item && d.item.indexOf("fp:") === 0) { S.sel = d.item.slice(3); S.picks = []; drawHistory(); }
    else if (d.act === "h-compare") compare();
    else if (d.act === "h-clear") arm("act", "h-clear", function () { H.clear().then(refresh); S.picks = []; });
    else if (d.mx && S.rd && S.rd.kind === "pdspec") {   // a matrix cell: its check opened at that column (key:col, -1 = the run column)
      var at = d.mx.lastIndexOf(":");
      $("r-report").innerHTML = R.specReportHtml(S.rd.data, { tier: specTier(S.rd), narrow: narrow(), focus: d.mx.slice(0, at), focusCol: Number(d.mx.slice(at + 1)) });
    }
    else if (d.ck && S.rd && S.rd.kind === "pdspec") { $("r-report").innerHTML = R.specReportHtml(S.rd.data, { tier: specTier(S.rd), narrow: narrow(), focus: d.ck }); }
  }
  function commitRename(inp) {
    if (!S.editing) return;
    var id = S.editing; S.editing = null;
    H.rename(id, inp.value).then(refresh);
  }
  function setHash(t) {
    if (/\n/.test(t)) return;   // a record of several K2: lines has no single address
    try { history.replaceState(null, "", "#" + t); } catch (x) { /* a file:// page may refuse */ }
  }

  function boot() {
    document.addEventListener("click", onClick);
    document.addEventListener("keydown", function (ev) {
      if (ev.target.dataset && ev.target.dataset.rename !== undefined) {
        if (ev.key === "Enter") commitRename(ev.target);
        if (ev.key === "Escape") { S.editing = null; drawHistory(); }
      } else if (ev.key === "Enter" && ev.target.dataset && (ev.target.dataset.ck || ev.target.dataset.mx || ev.target.dataset.item)) onClick(ev);
    });
    document.addEventListener("focusout", function (ev) { if (ev.target.dataset && ev.target.dataset.rename !== undefined) commitRename(ev.target); });
    $("r-copy").addEventListener("click", function () { copyText(S.text, "Text"); });
    $("r-link").addEventListener("click", link);
    $("r-show").addEventListener("click", function () {
      var v = $("r-paste").value;
      if (show(v, "paste")) { setHash(S.text); $("r-paste").value = ""; window.scrollTo(0, 0); }
    });
    window.addEventListener("hashchange", function () { show(location.hash, "qr"); });
    // the other part came in, in another tab: this tab's part and the stored one now make the set
    window.addEventListener("storage", function (ev) { if (S.wait && ev.key === PART_KEY + S.wait.key && ev.newValue) show(S.wait.text, "qr"); });
    if (typeof ResizeObserver !== "undefined") {
      new ResizeObserver(function () { var n = narrow(); if (n !== S.narrow) { S.narrow = n; drawReport(); drawHistory(); } }).observe($("r-page"));
    }
    S.narrow = narrow();
    if (location.hash.length > 1) show(location.hash, "qr");
    refresh();
  }
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", boot);
  else boot();
})();
