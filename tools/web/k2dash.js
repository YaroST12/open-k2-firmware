// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// The dashboard's report views (tools/web/k2.html): the K2 side of the shared renderer (K2Report, k2report.js) and the browser
// history (K2History, shared with /r/). The page calls in at a few seams and this file owns the rest:
//   K2Dash.install(K2Proto)          adds the wire reads the views need to K2Remote (a method already there, a test fake's, wins)
//   K2Dash.bind(env)                 env: {k2() -> the connected K2Remote or null, pdos() -> live PDO list, specRev() -> 1 | 2}
//   K2Dash.card(no)                  the Charger results page selected card #no: reads payload, PDO list, steps, Deep block, saves it
//   K2Dash.spec(blob)                the PD Spec page's result (K2Proto.decodePdSpecBlob) as the full report; saved once per blob
//   K2Dash.offers()                  the Charger page's offers table (flags, caps rules, PDP, fingerprint) from the live PDO words
//   K2Dash.history()                 the Saved results page: history by charger, open, rename, delete, compare, Paste box
//   K2Dash.ctTick(k2, meta, rows)    the Charger test page, once per poll: reads a step's capture after the step (version-gated)
// Each view paints into its own element (#rd-card, #rd-spec, #rd-offers, #rd-hist, #rd-curves) and handles its own clicks there.
var K2Dash = (function () {
  var R = typeof K2Report !== "undefined" ? K2Report : require("./k2report.js");
  var H = typeof K2History !== "undefined" ? K2History : require("./k2history.js");
  function T() { return typeof K2Transcap !== "undefined" ? K2Transcap : require("./transcap.js"); }
  function CS() { return typeof K2CardSteps !== "undefined" ? K2CardSteps : require("./cardsteps.js"); }
  function C() { return typeof K2Card !== "undefined" ? K2Card : require("../../docs/site/r/card.js"); }
  var esc = R.esc;

  // ---- wire ------------------------------------------------------------------------------------------------------------------------
  var CHUNK = 48, CARD_CHUNKS = 6, TC_CHUNK_GUARD = 600;
  var CARD_CLS = ["plain", "5A", "Xiaomi", "OnePlus"];
  var TC_OWNERS = ["remote", "charger", "pdspec", "other"];
  function u16(p, i) { return p[i] | (p[i + 1] << 8); }
  function u32(p, i) { return (p[i] | (p[i + 1] << 8) | (p[i + 2] << 16) | (p[i + 3] << 24)) >>> 0; }
  // The TRANS_CAP status with its step tag: 26 bytes from older firmware (no tag), 37+ with run_id step seq pos mv, 38 with the flags.
  function tcStatusOf(p) {
    var s = T().decodeStatus(p);
    if (p.length >= 37) {
      s.tag = { run_id: u32(p, 26), step: u16(p, 30), seq: u16(p, 32), pos: p[34], mv: u16(p, 35) };
      if (p.length >= 38) { var f = p[37]; s.tag.owner = TC_OWNERS[f & 3]; s.tag.hold = !!(f & 4); s.tag.kept = !!(f & 8); }
    }
    return s;
  }
  function tagOf(p) {   // CARDS op 6: the card's PDO-list sidecar (tools/k2_remote.py _card_tag)
    if (p.length < 14 || p.length < 14 + 4 * p[2]) return null;
    var pdos = [];
    for (var i = 0; i < p[2]; i++) pdos.push(u32(p, 14 + 4 * i));
    return { cls: CARD_CLS[p[1]] || String(p[1]), n: p[2], fp: R.hex8(u32(p, 4)), sid: u32(p, 8), w: u16(p, 12), pdos: pdos };
  }
  function install(P) {
    var RP = P.K2Remote.prototype, CMD = P.CMD;
    function cards(k2, req) {
      return k2.link.call(CMD.CARDS, req).then(function (r) {
        var p = r.payload;
        if (!p.length || p[0]) { var e = new Error("cards: the K2 answered " + (p.length ? p[0] : "nothing")); e.cards = p.length ? p[0] : -1; throw e; }
        return p;
      });
    }
    function add(name, fn) { if (!RP[name]) RP[name] = fn; }
    // The card's whole payload (op 1, 48-byte chunks; a short chunk is the last).
    add("cardPayload", async function (no) {
      var raw = [];
      for (var k = 0; k < CARD_CHUNKS; k++) {
        var p;
        try { p = await cards(this, [1, no & 255, (no >> 8) & 255, k]); } catch (e) { if (k && e.cards !== undefined) break; throw e; }
        raw = raw.concat(Array.prototype.slice.call(p, 2));
        if (p.length - 2 < CHUNK) break;
      }
      return new Uint8Array(raw);
    });
    add("cardTag", async function (no) {
      try { return tagOf(await cards(this, [6, no & 255, (no >> 8) & 255])); } catch (e) { return null; }
    });
    // op 7: the card's Deep block, chunked as the steps (firmware with fw-data's F5; older firmware refuses: null).
    add("cardDeep", async function (no) {
      var raw = [];
      for (var k = 0; k < 16; k++) {
        var p;
        try { p = await cards(this, [7, no & 255, (no >> 8) & 255, k]); } catch (e) { return k ? new Uint8Array(raw) : null; }
        raw = raw.concat(Array.prototype.slice.call(p, 2));
        if (p.length - 2 < CHUNK) break;
      }
      return raw.length ? new Uint8Array(raw) : null;
    });
    add("tcStatus", async function () { return tcStatusOf((await this.link.call(CMD.TRANS_CAP, [0])).payload); });
    add("tcList", async function () {
      var p = (await this.link.call(CMD.TRANS_CAP, [6])).payload, out = [];
      if (!p.length || p.length < 1 + 11 * p[0]) return out;
      for (var i = 0; i < p[0]; i++) {
        var a = 1 + 11 * i;
        out.push({ seq: u32(p, a), run_id: u32(p, a + 4), step: u16(p, a + 8), reason: T().TC_REASONS[p[a + 10]] || String(p[a + 10]) });
      }
      return out;
    });
    // The whole K2TD stream: the frozen live capture (seq null, op 5) or a stored one (op 7), 58-byte chunks until an empty one.
    add("tcRead", async function (seq) {
      var out = [];
      for (var g = 0; g < TC_CHUNK_GUARD; g++) {
        var off = out.length, req = seq === null || seq === undefined ? [5, off & 255, (off >> 8) & 255, (off >> 16) & 255, 0]
          : [7, seq & 255, (seq >> 8) & 255, (seq >> 16) & 255, (seq >>> 24) & 255, off & 255, (off >> 8) & 255, (off >> 16) & 255, 0];
        var p = (await this.link.call(CMD.TRANS_CAP, req)).payload;
        if (!p.length) break;
        for (var i = 0; i < p.length; i++) out.push(p[i]);
      }
      return new Uint8Array(out);
    });
    add("pdSpecBlob", async function () {   // the raw PD Spec blob (pdSpecRead decodes it; the history keeps the bytes)
      var out = [], total = null;
      for (var g = 0; g < 64 && (total === null || out.length < total); g++) {
        var off = out.length, p = (await this.link.call(CMD.PD_SPEC, [2, off & 255, off >> 8])).payload;
        if (p.length < 5) break;
        total = u16(p, 2);
        if (!p[4]) break;
        for (var i = 0; i < p[4]; i++) out.push(p[5 + i]);
      }
      return new Uint8Array(out);
    });
  }

  // ---- captures as curves ---------------------------------------------------------------------------------------------------------
  var MARK = { 2: "req", 3: "acc", 4: "rdy", 11: "trg" };
  // A decoded K2TD stream as K2Report.curveSvg's {samples [[ms, mV]], marks [[ms, kind]]}: time from the first sample, at most
  // 480 points (each bucket keeps its lowest and highest reading, so a dip stays visible).
  function curveOf(d) {
    var s = d.samples || [], t0 = s.length ? s[0][0] : 0, out = [], per = Math.max(1, Math.ceil(s.length / 240));
    for (var i = 0; i < s.length; i += per) {
      var lo = s[i], hi = s[i];
      for (var j = i; j < Math.min(s.length, i + per); j++) { if (s[j][1] < lo[1]) lo = s[j]; if (s[j][1] > hi[1]) hi = s[j]; }
      var a = lo[0] <= hi[0] ? [lo, hi] : [hi, lo];
      out.push([(a[0][0] - t0) / 1000, a[0][1]]);
      if (a[1] !== a[0]) out.push([(a[1][0] - t0) / 1000, a[1][1]]);
    }
    var marks = (d.markers || []).filter(function (m) { return MARK[m[1]]; }).map(function (m) { return [(m[0] - t0) / 1000, MARK[m[1]]]; });
    return { samples: out, marks: marks, reason: d.reasonName };
  }

  // ---- state -------------------------------------------------------------------------------------------------------------------
  var env = { k2: function () { return null; }, pdos: function () { return []; }, specRev: function () { return 2; }, paint: function () {} };
  var store = null;
  var S = { card: null, specKey: null, hist: { entries: [], sel: undefined, picks: [], editing: null, armed: null, open: null, cmp: null, msg: "" },
            curves: [], ctSeq: -1, ctBusy: false, ctRun: 0, stored: null };
  function hs() { if (!store) store = new H.Store(); return store; }
  function $(id) { return typeof document !== "undefined" ? document.getElementById(id) : null; }
  function widthOf(el) { return el ? el.clientWidth || (el.parentNode && el.parentNode.clientWidth) || 0 : 0; }   // a hidden box: its parent's
  function narrowOf(el) { var w = widthOf(el); return w > 0 && w < 700; }
  function put(id, html) { var e = $(id); if (e && e.innerHTML !== html) e.innerHTML = html; }
  function save(e) { return hs().save(e).then(function (r) { return refresh().then(function () { return r; }); }, function () { return null; }); }
  function refresh() { return hs().list().then(function (a) { S.hist.entries = a; paintHistory(); }, function () { S.hist.entries = []; paintHistory(); }); }

  // ---- labels -------------------------------------------------------------------------------------------------------------------
  var ALG = ["PD2 fixed", "PD fixed", "EPR", "SPR AVS", "PPS", "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO",
             "PD3.0 rev", "PD3.1 rev", "PD3.2 rev", "EPR AVS", "QC2 B", "QC3 B"];
  var VERD = ["pending", "running", "pass", "fail", "skip"];
  // The card's steps block (K2CardSteps) as K2Report.stepsTable rows; the RDO is derived from the step, as pd_sink builds it.
  function stepRows(steps, reasons) {
    return (steps || []).map(function (s) {
      var pd = s.group === 0 && s.pos > 0, kind = s.alg === 4 ? "pps" : s.alg === 3 || s.alg === 19 ? "avs" : "fixed";
      var r = { verdict: VERD[s.verdict] || "none", label: ALG[s.alg] || "unit " + s.alg, pos: s.pos || "", mv: s.mv, meas_mv: s.measured_mv, ma: s.ma, pdo: s.pdo,
                reason: (reasons && reasons[s.reason]) || "" };
      if (pd) r.rdo = R.rdoDerived({ kind: kind, pos: s.pos, mv: s.mv, ma: s.ma, epr: s.alg === 2 || s.alg === 19 });
      return r;
    });
  }

  // ---- Charger results: the selected card -------------------------------------------------------------------------------------
  // stamp: what changes when the card is rewritten (its run count); a failed read (Busy during a run) is retried after 5 s.
  async function card(no, stamp) {
    var k2 = env.k2();
    if (!k2 || no === null || no === undefined) { S.card = null; paintCard(); return; }
    var old = S.card;
    if (old && old.no === no && old.stamp === stamp && (old.loading || !old.error || Date.now() - old.at < 5000)) { paintCard(); return; }
    var c = S.card = { no: no, stamp: stamp, at: Date.now(), loading: true };
    paintCard();
    try {
      var payload = await k2.cardPayload(no), text = R.cardText(payload), rec = C().splitLink(text).record;
      var deep = null, tag = null, blob = null;
      try { deep = await k2.cardDeep(no); } catch (e) { deep = null; }
      if (deep) rec.deep = deep;
      c.card = C().decodeRecord(rec);
      c.text = text;
      try { tag = await k2.cardTag(no); } catch (e) { tag = null; }
      try { blob = await k2.cardsSteps(no); } catch (e) { blob = null; }
      c.tag = tag; c.steps = blob ? CS().decodeSteps(blob) : null;
      c.loading = false;
      if (S.card !== c) return;
      var e = R.entryOf({ kind: "card", data: c.card }, text, "k2");
      if (tag && tag.fp) e.fp = tag.fp;
      e.extra = { steps: c.steps, tag: tag, deep: !!deep };
      save(e);
    } catch (err) {
      c.loading = false; c.error = err && err.message ? err.message : String(err);
    }
    if (S.card === c) paintCard();
  }
  function cardHtml(c, n) {
    var P = typeof K2Proto !== "undefined" ? K2Proto : null, reasons = P ? P.TEST_REASONS : null;
    if (c.loading) return R.hint("Reading card #" + c.no + " from the K2.");
    if (c.error) return R.hint("Card #" + c.no + " could not be read: " + c.error);
    var lists = c.tag ? [{ n: c.tag.n, cls: c.tag.cls, w: c.tag.w, pdos: c.tag.n, sid: c.tag.sid, words: c.tag.pdos.map(R.hex8).join(" ") }] : [];
    var steps = stepRows(c.steps, reasons);
    return R.cardReportHtml(c.card, { tier: "full", narrow: n, steps: steps, lists: lists }) +
      (c.card.deep ? "" : R.hint("Sweep graphs: in the card's QR"));
  }
  function paintCard() {
    var el = $("rd-card");
    if (!el) return;
    el.hidden = !S.card;
    put("rd-card", S.card ? cardHtml(S.card, narrowOf(el)) : "");
  }

  // ---- PD Spec ------------------------------------------------------------------------------------------------------------------
  function liveWords() { return (env.pdos() || []).map(function (p) { return p.raw >>> 0; }).filter(function (w) { return w; }); }
  // The full report of a PD Spec result; the first time a result shows, its blob is read raw and saved under the live charger.
  function spec(d) {
    if (!d) return "";
    var key = (d.elapsed_s || 0) + ":" + (d.score || 0) + ":" + JSON.stringify(d.tally || {}) + ":" + (d.checks || []).length;
    if (key !== S.specKey) {
      S.specKey = key;
      var k2 = env.k2(), words = liveWords(), rev = env.specRev();
      if (k2 && k2.pdSpecBlob) {
        k2.pdSpecBlob().then(function (b) {
          if (!b || !b.length) return;
          var text = R.blobText(b), rd = R.readEntry(text), e = R.entryOf(rd, text, "k2");
          if (words.length) { e.fp = R.fingerprint(words, rev); e.extra = { pdos: words, rev: rev }; }
          return save(e);
        })["catch"](function () { /* the result still shows */ });
      }
    }
    var el = $("rd-spec");
    return '<div id="rd-spec">' + R.specReportHtml(d, { tier: "full", narrow: narrowOf(el || $("sp-result")), focus: S.specFocus }) + "</div>";
  }

  // ---- offers ------------------------------------------------------------------------------------------------------------------
  function offers() {
    var el = $("rd-offers");
    if (!el) return;
    var words = liveWords();
    put("rd-offers", words.length ? R.offersHtml({ words: words, rev: env.specRev(), header: null, narrow: narrowOf(el) }) : "");
  }

  // ---- history ------------------------------------------------------------------------------------------------------------------
  function entryById(id) { return S.hist.entries.filter(function (e) { return e.id === id; })[0]; }
  function reportOf(e, n) {
    var rd = R.readEntry(e.payload), x = e.extra || {};
    if (rd.kind === "card") {
      var P = typeof K2Proto !== "undefined" ? K2Proto : null;
      var lists = x.tag ? [{ n: x.tag.n, cls: x.tag.cls, w: x.tag.w, pdos: x.tag.n, sid: x.tag.sid, words: (x.tag.pdos || []).map(R.hex8).join(" ") }] : [];
      return R.cardReportHtml(rd.data, { tier: "full", narrow: n, steps: stepRows(x.steps, P ? P.TEST_REASONS : null), lists: lists });
    }
    if (rd.kind === "pdspec") return R.specReportHtml(rd.data, { tier: rd.version === "b" ? "full" : "qr", narrow: n, focus: S.hist.focus }) +
      (x.pdos ? R.offersHtml({ words: x.pdos, rev: x.rev, header: null, narrow: n }) : "");
    if (rd.kind === "pdcaps") return R.capsRecordHtml(rd.data, n);
    return R.viewHtml(rd.view, n);
  }
  function openHtml(n) {
    var h = S.hist, out = "";
    if (h.cmp) {
      out = h.cmp.kind === "pdspec" ? R.compareHtml(h.cmp.a, h.cmp.b, { narrow: n, whenA: h.cmp.wa, whenB: h.cmp.wb })
        : R.compareCardsHtml(h.cmp.a, h.cmp.b, { narrow: n, whenA: h.cmp.wa, whenB: h.cmp.wb });
      return out + acts([{ id: "rd-close", label: "CLOSE" }]);
    }
    var e = h.open && entryById(h.open);
    if (!e) return "";
    try { out = reportOf(e, n); } catch (err) { out = R.hint("This saved result could not be read: " + err.message); }
    var KK = typeof K2Kit !== "undefined" ? K2Kit : require("./k2kit.js");
    out = '<div class="r-idw">' + KK.idBlockHtml(e.name || e.title || R.KIND_WORD[e.kind] || e.kind, (e.saved || "").replace("T", " ").slice(0, 16) + ", saved from " +
      ({ k2: "the K2", qr: "a QR scan", paste: "a paste" }[e.source] || e.source || "here")) + "</div>" + out;
    var t = R.shareText(e.payload) || e.payload;
    return out + R.sec("Share", "the result as text", '<textarea class="r-txt" id="rd-text" readonly rows="3" aria-label="Result text">' + esc(t) + "</textarea>") +
      acts([{ id: "rd-copy", label: "COPY TEXT" }, { id: "rd-link", label: "COPY LINK" }, { id: "rd-close", label: "CLOSE" }]);
  }
  function acts(list) { return '<div class="k-acts" style="--k-n:' + list.length + '">' + list.map(function (a) { return (typeof K2Kit !== "undefined" ? K2Kit : require("./k2kit.js")).actionCellHtml(a); }).join("") + "</div>"; }
  function pasteHtml() {
    return R.sec("Paste a result", "from /r/ or a K2 QR", '<textarea class="r-txt" id="rd-paste" rows="3" aria-label="Result text or link" placeholder="Paste the text from COPY TEXT, or the whole /r/ link"></textarea>' +
      (S.hist.msg ? R.hint(S.hist.msg) : "") + acts([{ id: "rd-show", label: "SHOW AND SAVE" }]));
  }
  function paintHistory() {
    var el = $("rd-hist");
    if (!el) return;
    var w = widthOf(el), n = w > 0 && w < 1100, h = S.hist, keep = $("rd-paste") ? $("rd-paste").value : "";
    el.innerHTML = '<div id="rd-open" class="k-stk">' + openHtml(narrowOf(el)) + "</div>" + R.historyHtml({ entries: h.entries, sel: h.sel, picks: h.picks }, { narrow: n, editing: h.editing }) + pasteHtml();
    if ($("rd-paste")) $("rd-paste").value = keep;
    if (h.editing) { var i = el.querySelector("[data-rename]"); if (i) { i.focus(); i.select(); } }
    if (h.armed) {
      var b = el.querySelector('[data-' + h.armed.what + '="' + h.armed.id + '"]') || (h.armed.what === "act" ? el.querySelector('[data-act="h-clear"] .k-act-t') : null);
      if (b) { b.textContent = "CONFIRM"; b.classList.add("r-armed"); }
    }
  }
  function history() { return refresh(); }
  function arm(what, id, fire) {
    var now = Date.now(), h = S.hist;
    if (h.armed && h.armed.what === what && h.armed.id === id && now - h.armed.at < 5000) { h.armed = null; fire(); return; }
    h.armed = { what: what, id: id, at: now };
    paintHistory();
    setTimeout(function () { if (h.armed && h.armed.at === now) { h.armed = null; paintHistory(); } }, 5000);
  }
  function paste() {
    var h = S.hist, v = $("rd-paste") ? $("rd-paste").value : "", t = R.shareText(v), rd;
    if (!t) { h.msg = "That text is not a K2 result: paste the text from COPY TEXT, or the whole link."; paintHistory(); return; }
    try { rd = R.readEntry(t); } catch (e) { h.msg = e.message; paintHistory(); return; }
    h.msg = ""; h.cmp = null;
    if ($("rd-paste")) $("rd-paste").value = "";
    save(R.entryOf(rd, t, "paste")).then(function (r) { if (r) { h.open = r.id; h.sel = r.fp; } paintHistory(); });
  }
  function compare() {
    var h = S.hist, es = h.picks.map(entryById);
    if (es.length !== 2 || !es[0] || !es[1]) return;
    if (es[0].kind !== es[1].kind || (es[0].kind !== "pdspec" && es[0].kind !== "card")) { h.msg = "Compare takes two PD Spec runs or two charger cards."; paintHistory(); return; }
    try {
      h.cmp = { kind: es[0].kind, a: R.readEntry(es[0].payload).data, b: R.readEntry(es[1].payload).data,
                wa: es[0].saved.replace("T", " ").slice(0, 16), wb: es[1].saved.replace("T", " ").slice(0, 16) };
      h.open = null; h.msg = "";
    } catch (e) { h.msg = e.message; }
    paintHistory();
  }
  function copy(text, what) {
    var h = S.hist, done = function () { h.msg = what + " copied."; paintHistory(); };
    if (typeof navigator !== "undefined" && navigator.clipboard && window.isSecureContext) navigator.clipboard.writeText(text).then(done, fallback);
    else fallback();
    function fallback() {
      var f = $("rd-text");
      if (f) { f.value = text; f.focus(); f.select(); }
      var ok = false;
      try { ok = document.execCommand("copy"); } catch (e) { ok = false; }
      h.msg = ok ? what + " copied." : "Selected: use Copy."; paintHistory();
    }
  }
  function onHist(ev) {
    var t = ev.target.closest("[data-open],[data-pick],[data-edit],[data-del],[data-item],[data-act],[data-ck]");
    if (!t) return;
    ev.stopPropagation();
    var d = t.dataset, h = S.hist, e;
    if (d.open) { h.open = d.open; h.cmp = null; h.msg = ""; paintHistory(); var o = $("rd-open"); if (o && o.scrollIntoView) o.scrollIntoView(); }
    else if (d.pick) { var i = h.picks.indexOf(d.pick); if (i >= 0) h.picks.splice(i, 1); else { h.picks.push(d.pick); if (h.picks.length > 2) h.picks.shift(); } paintHistory(); }
    else if (d.edit) { h.editing = d.edit; paintHistory(); }
    else if (d.del) arm("del", d.del, function () { if (h.open === d.del) h.open = null; h.picks = h.picks.filter(function (x) { return x !== d.del; }); hs().remove(d.del).then(refresh); });
    else if (d.item && d.item.indexOf("fp:") === 0) { h.sel = d.item.slice(3); h.picks = []; paintHistory(); }
    else if (d.act === "h-compare") compare();
    else if (d.act === "h-clear") arm("act", "h-clear", function () { h.picks = []; h.open = null; h.cmp = null; hs().clear().then(refresh); });
    else if (d.act === "rd-show") paste();
    else if (d.act === "rd-close") { h.open = null; h.cmp = null; h.msg = ""; paintHistory(); }
    else if (d.act === "rd-copy" && (e = entryById(h.open))) copy(R.shareText(e.payload) || e.payload, "Text");
    else if (d.act === "rd-link" && (e = entryById(h.open))) copy(R.linkFor(R.shareText(e.payload) || e.payload), "Link");
    else if (d.ck) { h.focus = d.ck; paintHistory(); }
  }
  function commitRename(inp) {
    var h = S.hist;
    if (!h.editing) return;
    var id = h.editing; h.editing = null;
    hs().rename(id, inp.value).then(refresh);
  }

  // ---- Charger test: the step's capture after the step -------------------------------------------------------------------------
  // Live curves need firmware whose 0x71 status carries the step tag (38 bytes): the tag names the run and row, a new seq a new
  // capture, which stays readable until the next arm. The stream is kept only when the status still shows the same frozen capture
  // after the read. PPS / AVS walks and sweeps get no curve (their steps move every few hundred ms): the row says so, or the live
  // PDO at the tag's position is PPS / AVS. Once the run is over, the failed steps' captures the K2 kept (op 6 list, op 7 read) are
  // read on any firmware. Rows are looked up when painting, so a row read after its capture still labels it.
  function walkStep(row, pos) {
    if (row && (row.continuous || row.avs || row.sweep)) return true;
    var p = (env.pdos() || [])[pos - 1];
    return !!p && (p.type === "pps" || p.type === "avs");
  }
  async function ctTick(k2, meta, rows) {
    if (!k2 || S.ctBusy || !k2.tcStatus) return;
    S.ctBusy = true;
    try {
      if (meta && meta.run_id && meta.run_id !== S.ctRun) { S.ctRun = meta.run_id; S.curves = []; S.ctSeq = -1; S.stored = null; }
      S.ctRows = rows || [];
      var st = await k2.tcStatus();
      S.tcTag = !!st.tag;
      if (st.tag && st.state === "frozen" && st.tag.owner === "charger" && st.tag.seq !== S.ctSeq && (!meta || st.tag.run_id === meta.run_id)) {
        S.ctSeq = st.tag.seq;
        if (!walkStep(S.ctRows[st.tag.step], st.tag.pos)) {
          var bytes = await k2.tcRead(null), after = await k2.tcStatus();
          if (after.state === "frozen" && after.tag && after.tag.seq === st.tag.seq) {
            S.curves.unshift({ step: st.tag.step, pos: st.tag.pos, mv: st.tag.mv, cap: curveOf(T().decode(bytes)) });
            if (S.curves.length > 12) S.curves.pop();
          }
        }
      }
      var done = meta && ["done", "stopped", "unsafe"].indexOf(meta.state) >= 0;
      if (done && S.stored === null && k2.tcList) {
        S.stored = [];
        var list = (await k2.tcList()).filter(function (c) { return !meta.run_id || c.run_id === meta.run_id; });
        for (var i = 0; i < list.length; i++) {
          try { S.stored.push({ step: list[i].step, reason: list[i].reason, cap: curveOf(T().decode(await k2.tcRead(list[i].seq))) }); }
          catch (e) { /* a capture that does not decode is left out */ }
        }
      }
    } catch (e) { /* the grid above carries the run; curves are extra */ }
    finally { S.ctBusy = false; }
    paintCurves();
  }
  function curveBox(c, n, kept) {
    var P = typeof K2Proto !== "undefined" ? K2Proto : null, r = (S.ctRows || [])[c.step] || null, ai = r && r.algorithm && P ? P.TEST_ALGORITHMS.indexOf(r.algorithm) : -1;
    var label = r ? (ai >= 0 ? ALG[ai] : r.algorithm || r.protocol || "step") + (r.pos ? " PDO " + r.pos : "") : "step " + (c.step + 1);
    var set = c.mv || (r && r.target_mv) || 0;
    var s = { verdict: r ? r.result : "none", label: label, title: (set ? R.fv(set) + ", " : "") + (kept ? "kept by the K2: " + c.reason : "after the step"),
              meas_mv: r ? r.measured_mv : 0, ma: r ? r.request_ma : 0, pdo: r ? r.raw_pdo : 0, reason: r ? r.reason : "" };
    if (r && r.pos && set && ai >= 0 && ai <= 4) s.rdo = R.rdoDerived({ kind: ai === 4 ? "pps" : ai === 3 ? "avs" : "fixed", pos: r.pos, mv: set, ma: r.request_ma, epr: ai === 2 });
    return R.stepBoxHtml(s, { curve: R.curveSvg(c.cap, { set_mv: set || undefined, w: n ? 414 : 760, h: n ? 180 : 220 }) });
  }
  function paintCurves() {
    var el = $("rd-curves");
    if (!el) return;
    el.hidden = false;
    var n = narrowOf(el), h = "";
    h += S.curves.map(function (c) { return curveBox(c, n, false); }).join("");
    if (S.stored && S.stored.length) h += S.stored.map(function (c) { return curveBox(c, n, true); }).join("");
    if (S.tcTag === false && !h) h = R.hint("Step curves need newer K2 firmware; the grid above has every number");
    el.hidden = !h;
    put("rd-curves", h);
  }

  // ---- binding ----------------------------------------------------------------------------------------------------------------
  function bind(e) {
    Object.keys(e || {}).forEach(function (k) { env[k] = e[k]; });
    var h = $("rd-hist");
    if (h) {
      h.addEventListener("click", onHist);
      h.addEventListener("keydown", function (ev) {
        if (ev.target.dataset && ev.target.dataset.rename !== undefined) {
          ev.stopPropagation();
          if (ev.key === "Enter") commitRename(ev.target);
          if (ev.key === "Escape") { S.hist.editing = null; paintHistory(); }
        } else if (ev.key === "Enter" && ev.target.dataset && (ev.target.dataset.ck || ev.target.dataset.item)) { ev.preventDefault(); onHist(ev); }
      });
      h.addEventListener("focusout", function (ev) { if (ev.target.dataset && ev.target.dataset.rename !== undefined) commitRename(ev.target); });
    }
    ["rd-card", "sp-result"].forEach(function (id) {
      var el = $(id);
      if (el) el.addEventListener("click", function (ev) {
        var t = ev.target.closest("[data-ck]");
        if (!t || !t.closest(".r-ck")) return;
        ev.stopPropagation();
        S.specFocus = t.getAttribute("data-ck"); env.paint();
      });
    });
    if (typeof ResizeObserver !== "undefined") {
      var last = {};
      new ResizeObserver(function () {
        ["rd-card", "rd-hist", "rd-offers", "rd-curves"].forEach(function (id) {
          var el = $(id), n = narrowOf(el);
          if (!el || last[id] === n) return;
          last[id] = n;
          if (id === "rd-card") paintCard(); else if (id === "rd-hist") paintHistory(); else if (id === "rd-offers") offers(); else paintCurves();
        });
      }).observe(document.body);
    }
  }

  return { install: install, bind: bind, card: card, spec: spec, offers: offers, history: history, ctTick: ctTick,
           curveOf: curveOf, tcStatusOf: tcStatusOf, walkStep: walkStep, tagOf: tagOf, stepRows: stepRows, state: S };
})();
if (typeof module !== "undefined" && module.exports) module.exports = K2Dash;
