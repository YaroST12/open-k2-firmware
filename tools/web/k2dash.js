// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// The dashboard's report views (tools/web/k2.html): the K2 side of the shared renderer (K2Report, k2report.js) and the browser
// history (K2History, shared with /r/). The page calls in at a few seams and this file owns the rest:
//   K2Dash.install(K2Proto)          adds the wire reads the views need to K2Remote (a method already there, a test fake's, wins)
//   K2Dash.bind(env)                 env: {k2() -> the connected K2Remote or null, pdos() -> live PDO list, specRev() -> 1 | 2}
//   K2Dash.card(no)                  the Charger library page selected card #no: reads payload, PDO list, steps, Deep block, saves it
//   K2Dash.spec(blob)                the PD Spec page's result (K2Proto.decodePdSpecBlob) as the full report; saved once per blob
//   K2Dash.offers()                  the Charger page's offers table (flags, caps rules, PDP, fingerprint) from the live PDO words
//   K2Dash.history()                 the Saved results page: history by charger, open, rename, delete, compare, Paste box
//   K2Dash.ctTick(k2, meta, rows)    the Charger test page, once per poll: reads a step's capture after the step (version-gated)
//   K2Dash.specTick(k2)              the PD Spec page, once per poll: reads a transition's (or a pass's hold) capture; specLive() mid-run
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
  function tagOf(p) {   // CARDS op 6: the card's PDO-list sidecar (tools/k2_remote.py _card_tag; up to 11 words, a whole EPR list)
    if (p.length < 14 || p[2] > 11 || p.length < 14 + 4 * p[2]) return null;
    var pdos = [];
    for (var i = 0; i < p[2]; i++) pdos.push(u32(p, 14 + 4 * i));
    var t = { cls: CARD_CLS[p[1]] || String(p[1]), n: p[2], fp: R.hex8(u32(p, 4)), sid: u32(p, 8), w: u16(p, 12), pdos: pdos };
    if (p[2] > 7 && (p[3] & 1)) t.listed = true;   // the EPR list was heard in SPR mode only (list_tag.hpp header byte 3)
    return t;
  }
  // the K2 refused a card read (older firmware, no such card): absent. A timeout or the bootloader is not: it throws on.
  // Busy is not a refusal: a PD timing run holds the store and the read is retried after it.
  function refused(e) { return !!e && (e.cards !== undefined || (e.name === "RemoteError" && e.status !== 4 /* STATUS.BUSY */)); }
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
    // op 0 with the every-list flag: every card number (one per list of a charger); null on firmware without the flag.
    add("cardNosAll", async function () {
      var out = [];
      for (var g = 0; g < 64; g++) {
        var p;
        try { p = await cards(this, [0, out.length & 255, 1]); } catch (e) { if (!refused(e)) throw e; return out.length ? out : null; }
        for (var i = 0; i < p[2]; i++) out.push(u16(p, 3 + 2 * i));
        if (!p[2] || out.length >= p[1]) break;
      }
      return out;
    });
    add("cardTag", async function (no) {
      try { return tagOf(await cards(this, [6, no & 255, (no >> 8) & 255])); } catch (e) { if (refused(e)) return null; throw e; }
    });
    // op 7: the card's Deep block, chunked as the steps (firmware with fw-data's F5; older firmware refuses: null).
    add("cardDeep", async function (no) {
      var raw = [];
      for (var k = 0; k < 16; k++) {
        var p;
        try { p = await cards(this, [7, no & 255, (no >> 8) & 255, k]); } catch (e) { if (!refused(e)) throw e; return k ? new Uint8Array(raw) : null; }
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
    var dt = function (t) { return ((t - t0) >>> 0) / 1000; };
    for (var i = 0; i < s.length; i += per) {
      var lo = s[i], hi = s[i];
      for (var j = i; j < Math.min(s.length, i + per); j++) { if (s[j][1] < lo[1]) lo = s[j]; if (s[j][1] > hi[1]) hi = s[j]; }
      var a = ((lo[0] - t0) >>> 0) <= ((hi[0] - t0) >>> 0) ? [lo, hi] : [hi, lo];
      out.push([dt(a[0][0]), a[0][1]]);
      if (a[1] !== a[0]) out.push([dt(a[1][0]), a[1][1]]);
    }
    var marks = (d.markers || []).filter(function (m) { return MARK[m[1]]; }).map(function (m) { return [dt(m[0]), MARK[m[1]]]; });
    return { samples: out, marks: marks, reason: d.reasonName };
  }

  // ---- state -------------------------------------------------------------------------------------------------------------------
  var env = { k2: function () { return null; }, pdos: function () { return []; }, specRev: function () { return 2; }, paint: function () {} };
  var store = null;
  var S = { tags: {}, sp: { run: null, seq: -1, tr: {}, pass: {} }, spBusy: false, card: null, specKey: null, hist: { entries: [], sel: undefined, picks: [], editing: null, armed: null, open: null, cmp: null, msg: "" },
            curves: [], ctSeq: -1, ctBusy: false, ctRun: 0, stored: null, pick: null };
  function hs() { if (!store) store = new H.Store(); return store; }
  function $(id) { return typeof document !== "undefined" ? document.getElementById(id) : null; }
  function widthOf(el) { return el ? el.clientWidth || (el.parentNode && el.parentNode.clientWidth) || 0 : 0; }   // a hidden box: its parent's
  function narrowOf(el) { var w = widthOf(el); return w > 0 && w < 700; }
  function put(id, html) {
    var e = $(id);
    if (!e || e._k2Html === html) return;
    var open = {};
    Array.prototype.forEach.call(e.querySelectorAll("details[open] > summary"), function (s) { open[s.textContent] = 1; });
    e._k2Html = html;
    e.innerHTML = html;
    if (Object.keys(open).length) {
      Array.prototype.forEach.call(e.querySelectorAll("details > summary"), function (s) {
        if (open[s.textContent]) s.parentNode.open = true;
      });
    }
  }
  function save(e) { return hs().save(e).then(function (r) { return refresh().then(function () { return r; }); }, function (x) { histFail("save")(x); return null; }); }
  function refresh() { return hs().list().then(function (a) { S.hist.entries = a; paintHistory(); }, function (x) { S.hist.entries = []; histFail("read")(x); }); }
  // a history store call failed: History shows it (the browser's storage, not the K2)
  function histFail(what) { return function (x) { S.hist.msg = "History " + what + " failed: " + (x && x.message || x); paintHistory(); }; }

  // ---- labels -------------------------------------------------------------------------------------------------------------------
  var ALG = R.ALG;
  var stepRows = R.stepRows;   // the card's steps block as stepsTable rows (k2report.js)

  // ---- Charger library: the selected card -------------------------------------------------------------------------------------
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
      try { deep = await k2.cardDeep(no); } catch (e) { if (!refused(e)) throw e; }
      if (deep) rec.deep = deep;
      c.card = C().decodeRecord(rec);
      c.text = text;
      try { tag = await k2.cardTag(no); } catch (e) { if (!refused(e)) throw e; }
      try { blob = await k2.cardsSteps(no); } catch (e) { if (!refused(e)) throw e; }
      c.tag = tag; c.steps = blob ? CS().decodeSteps(blob) : null;
      c.listW = tag && tag.sid ? await groupWatts(k2, tag.sid) : [];
      c.loading = false;
      if (S.card !== c) return;
      var e = R.entryOf({ kind: "card", data: c.card }, text, "k2");
      if (tag && tag.fp) e.fp = tag.fp;
      e.extra = { steps: c.steps, tag: tag, deep: !!deep, listW: c.listW };
      save(e);
    } catch (err) {
      c.loading = false; c.error = err && err.message ? err.message : String(err);
    }
    if (S.card === c) paintCard();
  }
  // The rated watts of every list the charger's cards hold (the K2's Lists note): the tags (op 6) that share the card's source id.
  async function groupWatts(k2, sid) {
    var nos = null, out = [];
    try { nos = k2.cardNosAll ? await k2.cardNosAll() : null; } catch (e) { if (!refused(e)) throw e; }
    for (var i = 0; nos && i < nos.length; i++) {
      var t = S.tags[nos[i]];
      if (t === undefined) { try { t = await k2.cardTag(nos[i]); } catch (e) { if (!refused(e)) throw e; t = null; } S.tags[nos[i]] = t; }
      if (t && t.sid === sid) out.push(t.w);
    }
    return out;
  }
  function cardHtml(c, n) {
    if (c.loading) return R.hint("Reading card #" + c.no + " from the K2.");
    if (c.error) return R.hint("Card #" + c.no + " could not be read: " + c.error);
    var lists = c.tag ? [{ n: c.tag.n, cls: c.tag.cls, w: c.tag.w, pdos: c.tag.n, sid: c.tag.sid, words: c.tag.pdos.map(R.hex8).join(" "), listed: !!c.tag.listed }] : [];
    return R.cardReportHtml(c.card, { tier: "full", narrow: n, cardSteps: c.steps, listW: c.listW, lists: lists }) +
      (c.card.deep ? "" : R.hint("Sweep graphs: in the card's QR"));
  }
  function paintCard() {
    var el = $("rd-card");
    if (!el) return;
    el.hidden = !S.card;
    put("rd-card", S.card ? cardHtml(S.card, narrowOf(el)) : "");
  }

  // ---- PD Spec ------------------------------------------------------------------------------------------------------------------
  // Live step curves: a capture tagged PD Spec (0x71 status flags bits 0-1 = 2) names a transition (step = TransRec index) or a
  // programmable pass (0x8000 | PassRec index). Fixed transitions are read every time; a pass only when its capture froze at the
  // hold start (a frozen hold capture: the walk's own steps move too fast for one). A capture lives until the next arm, so one the
  // poll missed is "none" in its row. A new run id clears the run's curves.
  var PASS_TAG = 0x8000;
  async function specTick(k2) {
    if (!k2 || !k2.tcStatus || S.spBusy) return;
    S.spBusy = true;
    var got = false;
    try {
      var st = await k2.tcStatus(), t = st.tag;
      S.spTag = !!t;
      if (t && t.owner === "pdspec" && t.run_id !== S.sp.run) { S.sp = { run: t.run_id, seq: -1, tr: {}, pass: {} }; got = true; }
      if (t && st.state === "frozen" && t.owner === "pdspec" && t.seq !== S.sp.seq) {
        S.sp.seq = t.seq;
        var pass = !!(t.step & PASS_TAG), idx = t.step & 0x7FFF;
        if (!pass || t.hold) {
          var bytes = await k2.tcRead(null), after = await k2.tcStatus();
          if (after.state === "frozen" && after.tag && after.tag.seq === t.seq) {
            (pass ? S.sp.pass : S.sp.tr)[idx] = { pos: t.pos, mv: t.mv, cap: curveOf(T().decode(bytes)) };
            got = true;
          }
        }
      }
    } catch (e) { /* the result carries every number; curves are extra */ }
    finally { S.spBusy = false; }
    if (got) env.paint();
  }
  function specThumb(c) { return c ? R.curveSvg(c.cap, { set_mv: c.mv || undefined, w: 112, h: 34, thumb: true, label: "step curve" }) : null; }
  // The curves of the run in hand: [{title, sub, html}], labelled from the result when there is one, else from the capture's tag.
  function specCurves(d, n) {
    var out = [], w = n ? 414 : 640, h = n ? 180 : 200, sp = S.sp;
    Object.keys(sp.tr).map(Number).sort(function (a, b) { return a - b; }).forEach(function (i) {
      var c = sp.tr[i], t = d && d.transitions && d.transitions[i];
      out.push({ title: t ? "PDO " + t.from + " to " + t.to : "Transition " + (i + 1), sub: (c.pos ? "PDO " + c.pos + ", " : "") + (c.mv ? R.fv(c.mv) : ""),
                 html: R.curveSvg(c.cap, { set_mv: c.mv || undefined, w: w, h: h }) });
    });
    Object.keys(sp.pass).map(Number).sort(function (a, b) { return a - b; }).forEach(function (i) {
      var c = sp.pass[i], p = d && d.passes && d.passes[i];
      out.push({ title: p ? "APDO " + p.pos + " " + String(p.kind).toUpperCase() + " " + p.step : "Pass " + (i + 1), sub: "hold" + (c.mv ? " at " + R.fv(c.mv) : ""),
                 html: R.curveSvg(c.cap, { set_mv: c.mv || undefined, w: w, h: h }) });
    });
    return out;
  }
  // The PD Spec page while a run is in flight: the curves read so far (the result follows when the run ends).
  function specLive() {
    var el = $("rd-spec") || $("sp-result"), cs = specCurves(null, narrowOf(el));
    return cs.length ? '<div id="rd-spec">' + R.curvesHtml(cs, narrowOf(el)) + "</div>" : "";
  }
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
    var el = $("rd-spec"), n = narrowOf(el || $("sp-result")), sp = S.sp;
    var thumbs = (d.transitions || []).map(function (_, i) { return specThumb(sp.tr[i]); });
    var passThumbs = (d.passes || []).map(function (_, i) { return specThumb(sp.pass[i]); });
    return '<div id="rd-spec">' + R.specReportHtml(d, { tier: "full", narrow: n, focus: S.specFocus, thumbs: thumbs, passThumbs: passThumbs, curves: specCurves(d, n) }) + "</div>";
  }

  // ---- offers ------------------------------------------------------------------------------------------------------------------
  // The details' list by position, as the OFFERS grid shows it: the live list (in EPR mode its empty slot 7 stays, so the EPR
  // offers keep positions 8+), plus the EPR list the K2 asked for in SPR mode (Light) while the live list has none.
  // live: [{raw}] (GET_PDOS); epr: {state: pd::EprInfo 0..4, raw: [u32] by position, held} (DEBUG_EPR_INFO), null on older firmware.
  // held: the live list is gone (a run's re-attach), the words are the ones the K2's Offers page still shows.
  var EPR_STATE = ["not read", "asking", "read", "refused", "no answer"];
  function offerList(live, epr) {
    var w = (live || []).map(function (p) { return (p && p.raw) >>> 0; });
    while (w.length && !w[w.length - 1]) w.pop();
    if (w.length > 7) return { words: w, listed: false, msg: "EPR_Source_Caps, " + w.length + " PDOs", seen: "SPR and EPR, in EPR mode" };
    var msg = "Source_Caps, " + w.length + " objects", er = epr && (epr.state === 2 || epr.held) && epr.raw && epr.raw.length > 7 ? epr.raw : null;
    if (w.length && er) {
      var words = w.slice();
      while (words.length < 7) words.push(0);
      return { words: words.concat(er.slice(7).map(function (x) { return x >>> 0; })), listed: !epr.held, held: !!epr.held,
               msg: msg, eprMsg: epr.held ? "held, " + er.length + " PDOs" : "EPR_Source_Caps, " + er.length + " PDOs",
               seen: epr.held ? "SPR, EPR held" : "SPR, EPR listed only" };
    }
    var bit = w.length && (w[0] >>> 23) & 1;
    return { words: w, listed: false, msg: msg, seen: bit ? "SPR; EPR " + (epr && EPR_STATE[epr.state] || "not read") : "SPR" };
  }
  function offers() {
    var el = $("rd-offers");
    if (!el) return;
    var meta = env.pdoMeta ? env.pdoMeta() : null, l = offerList(env.pdos(), env.eprList ? env.eprList() : null), words = l.words;
    put("rd-offers", words.length ? R.offersHtml({
      words: words, rev: env.specRev(), listed: l.listed, held: l.held, msg: l.msg, eprMsg: l.eprMsg, seen: l.seen,
      header: meta && meta.raw_header ? meta.raw_header : null,
      pdp: meta && meta.pdp_w ? { w: meta.pdp_w, src: meta.pdp_src || "ext" } : null,
      epr_pdp_w: meta && meta.epr_pdp_w ? meta.epr_pdp_w : 0,
      narrow: narrowOf(el)
    }) : "");
  }

  // ---- history ------------------------------------------------------------------------------------------------------------------
  function entryById(id) { return S.hist.entries.filter(function (e) { return e.id === id; })[0]; }
  function reportOf(e, n) {
    var rd = R.readEntry(e.payload), x = e.extra || {};
    if (rd.kind === "card") {
      var lists = x.tag ? [{ n: x.tag.n, cls: x.tag.cls, w: x.tag.w, pdos: x.tag.n, sid: x.tag.sid, words: (x.tag.pdos || []).map(R.hex8).join(" "), listed: !!x.tag.listed }] : [];
      return R.cardReportHtml(rd.data, { tier: "full", narrow: n, cardSteps: x.steps || R.stepsOf(rd), listW: x.listW, lists: lists });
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
    else if (d.del) arm("del", d.del, function () { if (h.open === d.del) h.open = null; h.picks = h.picks.filter(function (x) { return x !== d.del; }); hs().remove(d.del).then(refresh, histFail("delete")); });
    else if (d.item && d.item.indexOf("fp:") === 0) { h.sel = d.item.slice(3); h.picks = []; paintHistory(); }
    else if (d.act === "h-compare") compare();
    else if (d.act === "h-clear") arm("act", "h-clear", function () { h.picks = []; h.open = null; h.cmp = null; hs().clear().then(refresh, histFail("clear")); });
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
    hs().rename(id, inp.value).then(refresh, histFail("rename"));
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
      if (meta && meta.run_id && meta.run_id !== S.ctRun) { S.ctRun = meta.run_id; S.curves = []; S.ctSeq = -1; S.stored = null; S.pick = null; }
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
    if (r) { Object.assign(s, R.stepExtras(S.ctRows, c.step)); s.reading = R.readingText(s); }
    if (r && r.pos && set && ai >= 0 && ai <= 4) s.rdo = R.rdoDerived({ kind: ai === 4 ? "pps" : ai === 3 ? "avs" : "fixed", pos: r.pos, mv: set, ma: r.request_ma, epr: ai === 2 });
    return R.stepBoxHtml(s, { curve: R.curveSvg(c.cap, { set_mv: set || undefined, w: n ? 414 : 760, h: n ? 180 : 220 }) });
  }
  function ctPick(steps, title) {
    var list = Array.isArray(steps) ? steps.filter(function (x) { return typeof x === "number" && !isNaN(x); }) : [];
    S.pick = list.length ? { steps: list, title: title || "" } : null;   // sets, never toggles: the page owns the second-click rule
    paintCurves();
  }
  function paintCurves() {
    var el = $("rd-curves");
    if (!el) return;
    if (!S.pick) { el.hidden = true; put("rd-curves", ""); return; }
    el.hidden = false;
    var n = narrowOf(el), steps = S.pick.steps;
    var match = null, kept = false;
    (S.stored || []).forEach(function (c) { if (!match && steps.indexOf(c.step) >= 0) { match = c; kept = true; } });
    (S.curves || []).forEach(function (c) { if (!match && steps.indexOf(c.step) >= 0) { match = c; kept = false; } });
    var body = match ? curveBox(match, n, kept)
      : S.tcTag === false ? R.hint("Step curves need newer K2 firmware; the grid above has every number")
      : R.hint("No waveform capture recorded for this step.");
    var head = '<div class="k-shd"><span>Step curve</span><span class="k-shd-r">' +
      '<button type="button" class="k-btn" data-curve-close style="min-height:22px;padding:0 8px;font-size:11px">Close</button></span></div>';
    put("rd-curves", '<section class="k-sec">' + head + '<div class="k-pad">' + body + "</div></section>");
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
    var cv = $("rd-curves");
    if (cv) cv.addEventListener("click", function (ev) { if (ev.target.closest("[data-curve-close]")) ctPick(null); });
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

  return { install: install, bind: bind, card: card, spec: spec, offers: offers, offerList: offerList, history: history, ctTick: ctTick, ctPick: ctPick, specTick: specTick, specLive: specLive, specCurves: specCurves,
           curveOf: curveOf, tcStatusOf: tcStatusOf, walkStep: walkStep, tagOf: tagOf, stepRows: stepRows, state: S };
})();
if (typeof module !== "undefined" && module.exports) module.exports = K2Dash;
