// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// The charger file of the site's /chargers/ page (docs/charger-tests/<slug>/charger.json), one implementation for the dashboard's
// Publish button, tools/charger_export.mjs and the charger-submission workflow (tools/charger_submission.mjs).
// A file is {format: 2, lists: [entry]}: one entry per exported PDO list (the K2 keeps one card per list), each
//   {exported: "YYYY-MM-DD", card (payload + list sidecar + provenance), steps, deep, lists (the sibling list sidecars), pdspec}.
//   pdspec is K2Proto.decodePdSpecBlob's decode; its keys only grow, the new ones written only when set (phone, probe_lists):
//   readers and validate() pass keys they do not know.
//   read(k2, no, opts)         one entry from a connected K2 (K2Proto.K2Remote), and a note about the PD Spec part
//   merge(entry, old, force)   the file with the entry in: replaces its own list (fingerprint), adds a sibling list, refuses another
//                              charger's file (Refused) unless force (which starts the file over)
//   validate(file)             the errors of an untrusted file ([] = ok): known keys, types, ranges, sizes
//   slugOf(card)               the folder name from the card's title; baseOf(file): from meta brand + model when there is one
//   metaErrors(file) / applyMeta(file, meta, listMeta, whole)   what the user tells about the charger (the K2 cannot know it):
//     file.meta {brand, model, model_no, version, link, photo, ports}, each list's meta {port, other_ports, other_ports_what, cable_used, notes}
//   photoType(bytes)           "png" | "jpg" | "webp" by the magic bytes, else null
// Loaded by k2.html as a script (window.K2ChargerFile) and by Node as a module.
var K2ChargerFile = (function () {
  function C() { return typeof K2Card !== "undefined" ? K2Card : require("../../docs/site/r/card.js"); }
  function CS() { return typeof K2CardSteps !== "undefined" ? K2CardSteps : require("./cardsteps.js"); }
  function D() { return typeof K2Deep !== "undefined" ? K2Deep : require("../../docs/site/r/deep.js"); }
  function P() { return typeof K2Proto !== "undefined" ? K2Proto : require("./k2proto.js"); }

  var FORMAT = 2, FILE = "charger.json", SLUG = /^[a-z0-9]+(-[a-z0-9]+)*$/, REPO = "YaroST12/open-k2-firmware";
  var LEVELS = ["medium", "light", "deep", "old"];   // charger_test::Level wire values (report_card.py LEVELS)
  var CHUNK = 48, CARD_CHUNKS = 6, CARD_CLS = ["plain", "5A", "Xiaomi", "OnePlus", "Lenovo"];
  var LIST_MAX = 11;   // pd::kMaxPdos: a list sidecar holds a whole EPR list (1-7 SPR, empty slots included, 8-11 EPR); k2_remote CARD_LIST_MAX

  function Refused(msg) { var e = new Error(msg); e.name = "Refused"; e.refused = true; return e; }

  // The K2's card title without its " N<no>" tail, lower case, dashes: "ANKER 100W N3" -> "anker-100w".
  function slugOf(card) {
    var t = C().title(card).replace(/\s+N\d+$/, "");
    return t.toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-+|-+$/g, "") || "card-" + ((card && card.no) || 0);
  }
  // ---- the user's facts (the issue form, the host export's flags) ----------------------------------------------------------------
  var PORT_MAX = 40;   // the port tested: free text, one line (user 2026-12-08: "C1", "USB-A 2", "Single port")
  var META = { brand: 40, model: 80, model_no: 40, version: 60, link: 300 }, LIST_META = { other_ports_what: 160, cable_used: 160, notes: 400 };
  var PHOTO = /^label\.(png|jpg|webp)$/, PHOTO_MAX = 2 * 1024 * 1024, VARIANT = ["version", "model_no", "link"];
  // The ports the charger has (user 2026-12-08): a count ("3") or USB-C then USB-A ports ("2C1A", "4C", "1A"). One rule with Python.
  var PORTS_ON = /^(?:[1-9]|1[0-6]|[1-9]C(?:[1-9]A)?|[1-9]A)$/;
  function portsNorm(s) { return s === undefined || s === null ? s : String(s).toUpperCase().replace(/\s+/g, ""); }
  // What a new submission must carry beyond validate(): an old published file without the ports stays valid.
  // Deep runs only (user 2026-12-08): the charger database takes a list only when its card's run level is Deep. No level key is a
  // Medium run (or a card saved before levels); the dashboard spells levels "Deep", k2_remote "deep". charger_export.py level_error.
  var DEEP_ONLY = "the charger database takes Deep runs only (run a Deep test); a card keeps its latest run only, an earlier Deep run is gone";
  function levelError(card) {
    var l = String((card && card.level) || "medium").toLowerCase();
    return l === "deep" ? null : "card " + (card ? card.no : undefined) + " is " + (/^[aeiou]/.test(l) ? "an " : "a ") + l + " run: " + DEEP_ONLY;
  }
  // PD chargers only for now (user 2026-12-08): a card with no Source_Capabilities (pdos 0: QC-only, legacy, Apple 2.4 A...).
  var PD_ONLY = "the charger database takes PD chargers only for now";
  function pdError(card) { return card && card.pdos > 0 ? null : "card " + (card ? card.no : undefined) + " has no USB PD: " + PD_ONLY; }
  // Why a card's list cannot go into the database (null: it can): no USB PD first, then a run that is not Deep. charger_export.py.
  function publishError(card) { return pdError(card) || levelError(card); }
  function publishErrors(f) {
    var out = [];
    ((f && f.lists) || []).forEach(function (e, i) {
      var c = (e && e.card) || {}, p = pdError(c), l = p ? null : levelError(c);
      if (p) out.push("lists[" + i + "].card.pdos: " + p); else if (l) out.push("lists[" + i + "].card.level: " + l);
    });
    return out;
  }
  // Imported lists (user 2026-12-08, the Baseus FH22 100W): a list rebuilt by hand (tools/charger_import.py) from an old K2 backup and
  // the run logs of a charger that cannot be tested again. validate() takes its provenance (entry.imported) in a committed file and the
  // page shows it; a submission or Publish never carries one (importedErrors). One rule with charger_rules.py (golden-pinned).
  var IMPORTED = { from: 200, fw: 40, date: 10, note: 400 };
  var HAND_ONLY = "an imported list (older firmware logs) is committed by hand only: a submission or Publish takes the K2's own exports";
  function importedShape(v, at) {
    if (!isObj(v)) return [at + ": not an object"];
    var out = [];
    Object.keys(v).forEach(function (k) { if (!Object.prototype.hasOwnProperty.call(IMPORTED, k)) out.push(at + ": unknown key " + JSON.stringify(k.slice(0, 40))); });
    Object.keys(IMPORTED).forEach(function (k) {
      var s = v[k];
      if (typeof s !== "string" || !s.trim() || s.length > IMPORTED[k] || /[\x00-\x1f\x7f]/.test(s)) out.push(at + "." + k + ": not a text of 1 to " + IMPORTED[k] + " characters");
      else if (k === "date" && !DATE.test(s)) out.push(at + ".date: not a YYYY-MM-DD date");
    });
    return out;
  }
  function importedErrors(f) {
    var out = [];
    ((f && f.lists) || []).forEach(function (e, i) { if (e && e.imported !== undefined) out.push("lists[" + i + "].imported: " + HAND_ONLY); });
    return out;
  }
  function submitErrors(f) {
    var m = (f && f.meta) || {};
    if (!m.brand || !m.model) return ["file.meta: brand and model are needed (the form's Brand and Model name; --brand / --model)"];
    return m.ports ? [] : ["file.meta.ports: needed (the ports on the charger: 2C1A, or a count)"];
  }
  function slugify(t) { return String(t).toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-+|-+$/g, ""); }
  // The folder base: brand + model when the user named the charger ("baseus-enerfill-fh22-2c1a-140w"), else the K2's title.
  function baseOf(file) {
    var m = file && file.meta;
    var s = m && m.brand && m.model ? slugify(m.brand + " " + m.model).slice(0, 60).replace(/-+$/, "") : "";
    return s || slugOf(file.lists[0].card);
  }
  // A link the page may show: https, a dotted host name (no user name or password), no spaces or quotes. One rule with the
  // Python tool (tools/charger_export.py LINK_RE).
  var LINK = /^https:\/\/([A-Za-z0-9-]+\.)+[A-Za-z0-9-]+(:\d{1,5})?([/?#][^\s"'<>`\\]*)?$/;
  function linkError(s) { return LINK.test(s) ? null : "not an https link"; }
  function photoType(b) {
    if (!b || b.length < 12) return null;
    if (b[0] === 0x89 && b[1] === 0x50 && b[2] === 0x4E && b[3] === 0x47 && b[4] === 0x0D && b[5] === 0x0A && b[6] === 0x1A && b[7] === 0x0A) return "png";
    if (b[0] === 0xFF && b[1] === 0xD8 && b[2] === 0xFF) return "jpg";
    if (b[0] === 0x52 && b[1] === 0x49 && b[2] === 0x46 && b[3] === 0x46 && b[8] === 0x57 && b[9] === 0x45 && b[10] === 0x42 && b[11] === 0x50) return "webp";
    return null;
  }
  // The errors of the user's facts in a file ([] = ok). Text: one line (notes may hold line breaks), no control characters.
  function metaErrors(f) {
    var errs = [];
    function text(o, k, n, at, multi) {
      var v = o[k];
      if (v === undefined || v === null) return;
      if (typeof v !== "string" || !v.trim() || v.length > n) return errs.push(at + "." + k + ": not a text of 1 to " + n + " characters");
      if ((multi ? /[\x00-\x09\x0b-\x1f\x7f]/ : /[\x00-\x1f\x7f]/).test(v)) errs.push(at + "." + k + ": holds control characters");
    }
    function keys(o, at, list) { Object.keys(o).forEach(function (k) { if (list.indexOf(k) < 0) errs.push(at + ": unknown key " + JSON.stringify(k.slice(0, 40))); }); }
    var m = f.meta;
    if (m !== undefined) {
      if (!isObj(m)) errs.push("file.meta: not an object");
      else {
        keys(m, "file.meta", Object.keys(META).concat(["photo", "ports"]));
        Object.keys(META).forEach(function (k) { text(m, k, META[k], "file.meta"); });
        if (!m.brand || !m.model) errs.push("file.meta: brand and model are needed");
        if (typeof m.link === "string" && linkError(m.link)) errs.push("file.meta.link: " + linkError(m.link));
        if (m.photo !== undefined && m.photo !== null && (typeof m.photo !== "string" || !PHOTO.test(m.photo))) errs.push("file.meta.photo: not label.png, label.jpg or label.webp");
        if (m.ports !== undefined && m.ports !== null && (typeof m.ports !== "string" || !PORTS_ON.test(m.ports))) errs.push("file.meta.ports: not a count (3) or ports like 2C1A");
      }
    }
    (f.lists || []).forEach(function (e, i) {
      var lm = e && e.meta, at = "lists[" + i + "].meta";
      if (lm === undefined) return;
      if (!isObj(lm)) return errs.push(at + ": not an object");
      keys(lm, at, ["port", "other_ports", "variant"].concat(Object.keys(LIST_META)));
      if (lm.variant !== undefined) {   // a re-submission's differing version / model number / link, on this list (Q2 a)
        if (!isObj(lm.variant) || !Object.keys(lm.variant).length) errs.push(at + ".variant: not an object of version, model_no, link");
        else {
          keys(lm.variant, at + ".variant", VARIANT);
          VARIANT.forEach(function (k) { text(lm.variant, k, META[k], at + ".variant"); });
          if (typeof lm.variant.link === "string" && linkError(lm.variant.link)) errs.push(at + ".variant.link: " + linkError(lm.variant.link));
        }
      }
      text(lm, "port", PORT_MAX, at);
      if (lm.other_ports !== undefined && lm.other_ports !== null && typeof lm.other_ports !== "boolean") errs.push(at + ".other_ports: not true or false");
      Object.keys(LIST_META).forEach(function (k) { text(lm, k, LIST_META[k], at, k === "notes"); });
      if (lm.other_ports === true && !lm.other_ports_what) errs.push(at + ".other_ports_what: say which other ports were loaded");
      if (lm.other_ports !== true && lm.other_ports_what) errs.push(at + ".other_ports_what: given, but other ports are not marked loaded");
    });
    return errs;
  }
  // The file with the user's facts in. whole (the issue form): meta replaces the file's, but a photo stays when none comes;
  // else (the host flags) each given field replaces its own. listMeta goes to every list the submission brings (lists: their
  // fingerprints; all lists when null). Empty fields are left out.
  function compact(o) { var r = {}; Object.keys(o || {}).forEach(function (k) { if (o[k] !== undefined && o[k] !== null && o[k] !== "") r[k] = o[k]; }); return r; }
  function applyMeta(file, meta, listMeta, whole, fps) {
    var out = JSON.parse(JSON.stringify(file)), m = compact(meta);
    if (Object.keys(m).length) {
      var old = out.meta || {};
      out.meta = whole ? m : Object.assign({}, old, m);
      if (whole && !m.photo && old.photo) out.meta.photo = old.photo;
    }
    var lm = compact(listMeta);
    if (Object.keys(lm).length) out.lists.forEach(function (e) {
      if (fps && fps.indexOf(fpHex(e.card.fp)) < 0) return;
      e.meta = whole ? lm : Object.assign({}, e.meta || {}, lm);
      if (!whole && lm.other_ports === false) delete e.meta.other_ports_what;   // --other-ports no clears the old "which"
    });
    return out;
  }
  // ---- each list of a charger told apart (user 2026-12-08) ---------------------------------------------------------------------
  var SETUP = ["port", "other_ports", "other_ports_what", "cable_used", "notes"];
  var SETUP_WORDS = "Port tested, Other ports loaded, Which other ports, Cable used or Notes";
  // A list's setup, the variant (a re-submission's differing version / model number / link) with it: two lists with the same PDOs
  // but another setup are two lists (user 2026-12-08, Q1 b).
  function setupKey(e) {
    var m = (e && e.meta) || {}, v = m.variant || null;
    return JSON.stringify(SETUP.map(function (k) { return m[k] === undefined || m[k] === "" ? null : m[k]; })
      .concat([v ? Object.keys(v).sort().map(function (k) { return k + "=" + v[k]; }).join(";") : null]));
  }
  function hasSetup(e) { return setupKey(e) !== setupKey(null); }
  // A list given without any setup (an older export, a host export without list flags) takes the setup of its list in the folder.
  // A list with part of a setup fills its blank fields from the one published list of the same card whose given fields agree
  // (user 2026-12-09: a re-publish that adds PD Spec needs no setup typed again); none or several such lists: left as given.
  function inheritSetup(entry, old) {
    if (!old) return entry;
    if (entry.meta === undefined) {
      var m0 = (old.lists || []).filter(function (e) { return e.meta && sameEntry(e, entry); })[0];
      if (m0) entry.meta = JSON.parse(JSON.stringify(m0.meta));
      return entry;
    }
    var m = entry.meta, blank = function (v) { return v === undefined || v === ""; };
    var given = SETUP.filter(function (k) { return !blank(m[k]); });
    if (given.length === SETUP.length) return entry;
    var hits = (old.lists || []).filter(function (e) {
      if (!e.meta || fpHex(e.card.fp) !== fpHex(entry.card.fp)) return false;
      var x = identKey(e.card), y = identKey(entry.card);
      if (x && y && x !== y) return false;
      return given.every(function (k) { return blank(e.meta[k]) || e.meta[k] === m[k]; });
    });
    if (hits.length !== 1) return entry;
    var h = hits[0].meta;
    SETUP.forEach(function (k) {
      if (!blank(m[k]) || blank(h[k])) return;
      if (k === "other_ports_what" && m.other_ports === false) return;   // "no other ports" has no "which"
      m[k] = h[k];
    });
    return entry;
  }
  // The form's list facts fill only what a list lacks (other_ports and its "which" as one); a field the list already holds keeps its
  // value and is named in unused. -> {file, unused: [{list, field, kept, form}]}
  function fillListMeta(file, listMeta) {
    var out = JSON.parse(JSON.stringify(file)), lm = compact(listMeta), unused = [];
    out.lists.forEach(function (e, i) {
      var m = Object.assign({}, e.meta || {});
      var groups = [["port"], ["other_ports", "other_ports_what"], ["cable_used"], ["notes"]];
      groups.forEach(function (g) {
        if (!g.some(function (k) { return lm[k] !== undefined; })) return;
        if (g.some(function (k) { return m[k] !== undefined; })) {
          g.forEach(function (k) { if (lm[k] !== undefined && lm[k] !== m[k]) unused.push({ list: i, field: k, kept: m[k] === undefined ? null : m[k], form: lm[k] }); });
          return;
        }
        g.forEach(function (k) { if (lm[k] !== undefined) m[k] = lm[k]; });
      });
      if (Object.keys(m).length) e.meta = m;
    });
    return { file: out, unused: unused };
  }
  // Two lists of one folder with the same setup cannot be told apart: refused when either is a submitted one (fps: their
  // fingerprints; an older published pair alone never blocks a folder). One rule with Python (setup_clashes).
  function setupClashes(file, fps) {
    var ls = file.lists || [], errs = [], name = function (i) { return "list " + (i + 1) + " (card " + ls[i].card.no + ", " + fpHex(ls[i].card.fp) + ")"; };
    for (var i = 0; i < ls.length; i++) for (var j = i + 1; j < ls.length; j++) {
      if (fps.indexOf(fpHex(ls[i].card.fp)) < 0 && fps.indexOf(fpHex(ls[j].card.fp)) < 0) continue;
      if (setupKey(ls[i]) === setupKey(ls[j])) errs.push(name(i) + " and " + name(j) + " have the same test setup: give one a different " + SETUP_WORDS);
    }
    return errs;
  }
  function fpHex(v) {
    if (typeof v === "number") return ("0000000" + (v >>> 0).toString(16).toUpperCase()).slice(-8);
    return String(v || "").toUpperCase();
  }
  // The list key within a charger's folder: the PDO fingerprint and, when both lists' chargers ACKed Discover Identity, its VID:PID.
  // A list without an ACKed identity (an older export) is the same list as one with it: a re-export with the identity replaces it.
  function hex4(v) { return ("000" + (v >>> 0).toString(16).toUpperCase()).slice(-4); }
  function identKey(card) {
    var i = card && card.identity;
    return i && i.outcome === "ack" && typeof i.vid === "number" && typeof i.pid === "number" ? hex4(i.vid) + ":" + hex4(i.pid) : null;
  }
  // ... and the test setup (setupKey): a list with no setup on either side matches by PDOs + identity alone.
  function sameEntry(a, b) {
    if (fpHex(a.card.fp) !== fpHex(b.card.fp)) return false;
    var x = identKey(a.card), y = identKey(b.card);
    if (x && y && x !== y) return false;
    return !hasSetup(a) || !hasSetup(b) || setupKey(a) === setupKey(b);
  }
  // The errors of a card's identity ([] = ok; null / absent: an older card). One rule with tools/report_card.py ident_errors.
  function identErrors(ident, at) {
    if (ident === null || ident === undefined) return [];
    if (!isObj(ident)) return [at + ": not an object"];
    var F0 = P().identFields([]), errs = [];
    Object.keys(ident).forEach(function (k) { if (k !== "outcome" && k !== "vdos" && !(k in F0)) errs.push(at + ": unknown key " + JSON.stringify(k.slice(0, 40))); });
    if (P().IDENT_OUTCOMES.indexOf(ident.outcome) < 1) errs.push(at + ".outcome: not one of " + P().IDENT_OUTCOMES.slice(1).join(", "));
    var v = ident.vdos;
    if (!Array.isArray(v) || v.length > 6 || !v.every(function (w) { return isInt(w, 0, 0xFFFFFFFF); })) return errs.concat([at + ".vdos: 0..6 u32 words"]);
    if (v.length && ident.outcome !== "ack") errs.push(at + ".vdos: only an ack carries VDOs");
    var want = P().identFields(v);
    Object.keys(want).forEach(function (k) { if (ident[k] !== want[k]) errs.push(at + "." + k + ": does not match the VDOs"); });
    return errs;
  }
  // A PD Spec run is this list's when its fingerprint (the cards' key: one per PDO list) is the card's.
  function sameList(card, spec) { return !!(spec && spec.fp) && fpHex(spec.fp) === fpHex(card.fp); }
  // What names the charger of an entry: its charger id (the list sidecar's sid) and the fingerprints of its sibling lists.
  function chargerKeys(e) {
    var sid = ((e.card || {}).list || {}).sid, fps = {};
    fps[fpHex(e.card.fp)] = 1;
    (e.lists || []).forEach(function (t) { if (t.fp) fps[fpHex(t.fp)] = 1; });
    delete fps[""];
    return { sid: sid ? sid : null, fps: fps };   // sid 0: a list with no charger id
  }

  // ---- wire (tools/k2_remote.py _card_* and pdspec_read_blob) -------------------------------------------------------------
  function u16(p, i) { return p[i] | (p[i + 1] << 8); }
  function u32(p, i) { return (p[i] | (p[i + 1] << 8) | (p[i + 2] << 16) | (p[i + 3] << 24)) >>> 0; }
  function cardsErr(what, code) { var e = new Error("cards " + what + ": the K2 answered " + code); e.cards = code; return e; }
  async function cards(k2, req, what) {
    var p = (await k2.link.call(P().CMD.CARDS, req)).payload;
    if (!p.length) throw cardsErr(what, "nothing");
    if (p[0]) throw cardsErr(what, p[0]);
    return p;
  }
  function soft(e) {   // an older firmware or a card without the part: null, not an error
    var S = P().STATUS;
    if (e && e.cards !== undefined) return true;
    return e instanceof P().RemoteError && (e.status === S.BAD_ARG || e.status === S.BAD_LENGTH);
  }
  async function cardNumbers(k2) {
    var out = [], every = true;   // flags bit0: every list of a charger; an older K2 refuses the byte (BadLength)
    for (var g = 0; g < 64; g++) {
      var p;
      try { p = await cards(k2, [0, out.length & 255].concat(every ? [1] : []), "list"); }
      catch (e) {
        if (every && e instanceof P().RemoteError && e.status === P().STATUS.BAD_LENGTH) { every = false; continue; }
        throw e;
      }
      if (p.length < 3 || p.length < 3 + 2 * p[2]) throw new Error("cards list: short answer");
      for (var i = 0; i < p[2]; i++) out.push(u16(p, 3 + 2 * i));
      if (!p[2] || out.length >= p[1]) break;
    }
    return out;
  }
  async function cardPayload(k2, no) {
    var raw = [];
    for (var k = 0; k < CARD_CHUNKS; k++) {
      var p = await cards(k2, [1, no & 255, (no >> 8) & 255, k], "get");
      raw = raw.concat(Array.prototype.slice.call(p, 2));
      if (p.length - 2 < CHUNK) break;   // a short chunk is the last one
    }
    var b = new Uint8Array(raw), card = C().decodePayload(b);
    // the run level as k2_remote reads it (report_card.py LEVELS: lower case, "old" kept): the file format is k2_remote's JSON
    delete card.level;
    if (b[33] >= 8 && b.length >= 198 && b[197] >= 1 && b[197] <= 3) card.level = LEVELS[b[197]];
    return card;
  }
  async function cardTag(k2, no) {
    var p;
    try { p = await cards(k2, [6, no & 255, (no >> 8) & 255], "tag"); } catch (e) { if (soft(e)) return null; throw e; }
    if (p.length < 14 || p[2] > LIST_MAX || p.length < 14 + 4 * p[2]) return null;
    var pdos = [];
    for (var i = 0; i < p[2]; i++) pdos.push(u32(p, 14 + 4 * i));
    var t = { cls: CARD_CLS[p[1]] || String(p[1]), n: p[2], fp: u32(p, 4), sid: u32(p, 8), w: u16(p, 12), pdos: pdos };
    if (p[2] > 7 && (p[3] & 1)) t.listed = true;   // heard in SPR mode only (list_tag.hpp header byte 3); absent = entered; k2_remote _card_tag
    return t;
  }
  // The K2's PD Spec run: RAM's, else the newest saved one; with `no`, the run saved with card no (op 4; empty when it keeps none).
  async function pdSpecBlob(k2, no) {
    var out = [], total = null, head = no === undefined ? [2] : [4, no & 255, no >> 8];
    for (var g = 0; g < 256 && (total === null || out.length < total); g++) {
      var off = out.length, p = (await k2.link.call(P().CMD.PD_SPEC, head.concat([off & 255, off >> 8]))).payload;
      if (p.length < 5 || p.length < 5 + p[4]) throw new Error("pd-spec read: short answer");
      total = u16(p, 2);
      if (!p[4]) break;
      for (var i = 0; i < p[4]; i++) out.push(p[5 + i]);
    }
    return new Uint8Array(out);
  }
  function today() {
    var d = new Date(), z = function (n) { return (n < 10 ? "0" : "") + n; };
    return d.getFullYear() + "-" + z(d.getMonth() + 1) + "-" + z(d.getDate());
  }

  // One list entry from the K2 and a note about the PD Spec part (null: nothing to say). opts: {pdspec: "auto"|"yes"|"no", today}.
  // The K2's last PD Spec run (RAM, else the newest saved) or the one saved with this card: auto takes one whose fingerprint is this
  // list's, yes takes it anyway.
  async function read(k2, no, opts) {
    opts = opts || {};
    var mode = opts.pdspec || "auto";
    var card = await cardPayload(k2, no), tag = await cardTag(k2, no);
    if (tag) card.list = tag;
    var pv = await k2.cardsProv(no, 0);   // what the results were made with: the test's build and cable, the PD Spec section's own
    card.fw_hash = card.fw === undefined ? null : card.fw;
    card.fw = pv ? pv.fw : null;
    card.cable_seen = pv ? pv.cable_seen : null;
    card.pd_spec = await k2.cardsProv(no, 1);
    card.identity = await k2.cardsIdent(no);   // the charger's Discover Identity (null: an older save)
    var steps = await k2.cardsSteps(no), deep = await k2.cardsDeep(no), lists = [];
    if (tag) {
      var nos = await cardNumbers(k2);
      for (var i = 0; i < nos.length; i++) {
        var t = nos[i] === card.no ? tag : await cardTag(k2, nos[i]);
        if (t && (nos[i] === card.no || (tag.sid && t.sid === tag.sid))) lists.push(Object.assign({}, t, { no: nos[i] }));
      }
    }
    var e = { exported: opts.today || today(), card: card, steps: steps ? CS().decodeSteps(steps) : null,
              deep: deep ? D().decode(deep, card.ranges || [], C().REASONS) : null, lists: lists, pdspec: null };
    var note = null;
    if (mode !== "no") {
      var blob = await pdSpecBlob(k2), spec = blob.length ? P().decodePdSpecBlob(blob) : null;
      if (!spec || !sameList(card, spec)) {   // the run saved with this card, when RAM's (or the newest saved) is another's
        var sb = null;
        try { sb = await pdSpecBlob(k2, no); } catch (x) { if (!(x instanceof P().RemoteError) || x.status === P().STATUS.BUSY) throw x; }   // an older build: no op 4; Busy: a run holds the store
        var saved = sb && sb.length ? P().decodePdSpecBlob(sb) : null;
        if (saved && (!spec || sameList(card, saved))) spec = saved;
      }
      if (!spec) note = "no PD Spec run on the K2";
      else if (mode === "yes" || sameList(card, spec)) {
        e.pdspec = spec;
        if (!sameList(card, spec)) note = "PD Spec run kept although its fingerprint is not this list's (--pdspec yes)";
      } else if (!spec.fp) note = "the K2's last PD Spec run names no charger (an older build): left out; --pdspec yes keeps it";
      else note = "the K2's last PD Spec run is another list's or charger's (fingerprint differs): left out; --pdspec yes keeps it";
    }
    return { entry: e, note: note };
  }

  // Whether a charger file holds the entry's charger: the same charger id, or a fingerprint among the sibling lists.
  function holds(file, entry) {
    var k = chargerKeys(entry);
    return ((file && file.lists) || []).some(function (e) {
      var o = chargerKeys(e);
      return (k.sid !== null && o.sid === k.sid) || Object.keys(k.fps).some(function (f) { return o.fps[f]; });
    });
  }
  // The folder for an entry (user 2026-12-08: the name decides, never the PDO list). named (the file's meta has brand + model): <base>
  // itself, the same name always the same folder, whatever lists are in it. Not named (an export without --brand / --model): the
  // card title's <base> or <base>-N that holds this charger, else the first free one. read(slug) -> the file there or null;
  // all: every folder name there is, for the model-number rule. -> {slug, old, why, warn, published}
  var MAX_SUFFIX = 99;
  function norm(s) { return String(s || "").trim().toLowerCase().replace(/\s+/g, " "); }
  // The same brand + model number is the same charger (user 2026-12-09, issue #5): the folder that has it, its published name wins.
  // The model number under another brand, or in two folders (with the name's own): refused, every folder named. -> {slug, file, meta} | null
  function modelNoFolder(meta, base, read, all) {
    if (!meta || !meta.brand || !meta.model_no) return null;
    var same = [], other = [];
    (all || []).forEach(function (s) {
      if (!SLUG.test(s)) return;
      var f = read(s), m = (f || {}).meta;
      if (m && norm(m.model_no) === norm(meta.model_no)) (norm(m.brand) === norm(meta.brand) ? same : other).push({ slug: s, file: f, meta: m });
    });
    var named = read(base) ? [base] : [], dirs = named.concat(same.map(function (x) { return x.slug; }).filter(function (s) { return s !== base; }));
    if (dirs.length > 1) throw Refused("model number " + meta.model_no + " is in two folders (" + dirs.join(", ") + "): edit by hand");
    if (same.length) return same[0];
    if (other.length) throw Refused("model number " + meta.model_no + " is published under another brand (" + other.map(function (x) { return x.slug + ": " + x.meta.brand; }).join(", ") +
                                    "): check it, or edit by hand");
    return null;
  }
  function nameOf(m) { return String(m.brand).trim() + " " + String(m.model).trim(); }
  function place(entry, base, read, all, meta) {
    if (meta && meta.brand && meta.model) {
      var hit = modelNoFolder(meta, base, read, all);
      if (hit && hit.slug !== base)
        return { slug: hit.slug, old: hit.file, why: "this brand + model number's folder: published as " + nameOf(hit.meta) + "; given as " + nameOf(meta), warn: null,
                 published: { brand: hit.meta.brand, model: hit.meta.model, model_no: hit.meta.model_no } };
      var old = read(base);
      return { slug: base, old: old, why: old ? "this brand + model's folder" : "a new folder for this brand + model", warn: null };
    }
    var free = null;
    for (var n = 1; n <= MAX_SUFFIX; n++) {
      var s = n === 1 ? base : base + "-" + n, f = read(s);
      if (!f) { if (free === null) free = s; continue; }
      if (holds(f, entry)) return { slug: s, old: f, why: "no brand + model: the card title's folder that holds this charger", warn: null };
    }
    if (free === null) throw Refused("no free folder for " + base);
    return { slug: free, old: null, why: "no brand + model: a new folder from the card title" + (free !== base ? " (" + base + " holds another charger)" : ""), warn: null };
  }

  // The charger file with entry in it: {file, note, action: {kind: "new"|"add"|"replace", fp}}. old: the file there now or null.
  // named: the folder is the charger's name, so any lists there are this charger's; else another charger's file is refused.
  function merge(entry, old, force, named) {
    var fp = fpHex(entry.card.fp);
    if (entry.pdspec) P().pdSpecRescore(entry.pdspec);   // a file saved by an older page: its scores under today's rule
    if (force || !old) return { file: { format: FORMAT, lists: [entry] }, note: null, action: { kind: "new", fp: fp } };
    var keep = old.meta ? { meta: old.meta } : {};   // the user's facts stay with the charger
    var olds = (old.lists || []).slice();
    if (!named && !holds(old, entry)) throw Refused("the file holds another charger (fingerprint " + olds.map(function (e) { return fpHex(e.card.fp); }).join(", ") + ")");
    var note = null, kind = "add";
    for (var i = 0; i < olds.length; i++) {
      var e = olds[i];
      if (!sameEntry(e, entry)) continue;
      if (entry.pdspec === null && e.pdspec && sameList(entry.card, e.pdspec)) {
        entry.pdspec = e.pdspec;
        note = "kept the PD Spec run already in the file";
      }
      if (entry.meta === undefined && e.meta !== undefined) entry.meta = e.meta;   // a re-export keeps the list's test setup
      olds[i] = entry;
      kind = "replace";
      break;
    }
    if (kind === "add") olds.push(entry);
    return { file: Object.assign({ format: FORMAT }, keep, { lists: olds }), note: note, action: { kind: kind, fp: fp } };
  }

  // ---- validation of an untrusted file ----------------------------------------------------------------------------------------
  // Measured on real exports (2026-12-07): strings <= 86 chars, arrays <= 48 items, depth 9, about 2600 nodes a list.
  var LIM = { lists: 16, siblings: 16, pdos: LIST_MAX, str: 400, arr: 1024, depth: 16, nodes: 200000, key: 48 };
  var KEY = /^[A-Za-z0-9_][A-Za-z0-9_+]*$/, BAD_KEYS = { __proto__: 1, constructor: 1, prototype: 1 };   // real cards: "QC3+" groups, "28V" EPR levels
  var DATE = /^\d{4}-(0[1-9]|1[0-2])-(0[1-9]|[12]\d|3[01])$/;
  function isObj(v) { return v !== null && typeof v === "object" && !Array.isArray(v); }
  function isInt(v, lo, hi) { return typeof v === "number" && Math.floor(v) === v && v >= lo && v <= hi; }
  function validate(f) {
    var errs = [], nodes = 0;
    function err(at, m) { if (errs.length < 20) errs.push(at + ": " + m); }
    function walk(v, at, d) {   // every value: JSON types only, bounded size, plain keys
      if (++nodes > LIM.nodes) { if (nodes === LIM.nodes + 1) err("file", "too many values"); return; }
      if (d > LIM.depth) return err(at, "nested too deep");
      if (v === null || typeof v === "boolean") return;
      if (typeof v === "number") { if (!isFinite(v)) err(at, "not a finite number"); return; }
      if (typeof v === "string") { if (v.length > LIM.str) err(at, "string longer than " + LIM.str); return; }
      if (Array.isArray(v)) {
        if (v.length > LIM.arr) return err(at, "more than " + LIM.arr + " items");
        for (var i = 0; i < v.length; i++) walk(v[i], at + "[" + i + "]", d + 1);
        return;
      }
      if (!isObj(v)) return err(at, "not JSON");
      Object.keys(v).forEach(function (k) {
        if (k.length > LIM.key || !KEY.test(k) || BAD_KEYS[k]) err(at, "bad key");
        else walk(v[k], at + "." + k, d + 1);
      });
    }
    function only(o, at, keys) { Object.keys(o).forEach(function (k) { if (keys.indexOf(k) < 0) err(at, "unknown key " + JSON.stringify(k.slice(0, 40))); }); }
    function strOrNull(v, at, n) { if (v !== null && v !== undefined && (typeof v !== "string" || v.length > n)) err(at, "not a string of at most " + n); }
    function tag(t, at, sibling) {
      if (!isObj(t)) return err(at, "not an object");
      only(t, at, ["cls", "n", "fp", "sid", "w", "pdos", "listed"].concat(sibling ? ["no"] : []));
      if (typeof t.cls !== "string" || t.cls.length > 12) err(at + ".cls", "not a cable class");
      if (!isInt(t.n, 0, LIM.pdos)) err(at + ".n", "out of range");
      if (!isInt(t.fp, 0, 0xFFFFFFFF) || !isInt(t.sid, 0, 0xFFFFFFFF)) err(at, "fp / sid not a u32");
      if (!isInt(t.w, 0, 0xFFFF)) err(at + ".w", "out of range");
      if (!Array.isArray(t.pdos) || t.pdos.length > LIM.pdos || !t.pdos.every(function (w) { return isInt(w, 0, 0xFFFFFFFF); })) err(at + ".pdos", "not PDO words");
      else if (t.pdos.length !== t.n) err(at + ".pdos", "not n words");
      if (t.listed !== undefined && (t.listed !== true || !(t.n > 7))) err(at + ".listed", "only true, on an EPR list");
      if (sibling && !isInt(t.no, 0, 0xFFFF)) err(at + ".no", "not a card number");
    }
    function prov(p, at) {
      if (p === null || p === undefined) return;
      if (!isObj(p)) return err(at, "not an object");
      only(p, at, ["fw", "cable_seen"]);
      strOrNull(p.fw, at + ".fw", 40);
      if (p.cable_seen !== null && p.cable_seen !== undefined && !isObj(p.cable_seen)) err(at + ".cable_seen", "not an object");
    }
    if (!isObj(f)) return ["file: not a JSON object"];
    walk(f, "file", 0);
    if (errs.length) return errs;
    only(f, "file", ["format", "lists", "meta"]);
    if (f.format !== FORMAT) err("file.format", "not " + FORMAT);
    if (!Array.isArray(f.lists) || !f.lists.length || f.lists.length > LIM.lists) return errs.concat(["file.lists: 1.." + LIM.lists + " lists"]);
    f.lists.forEach(function (e, i) {
      var at = "lists[" + i + "]";
      if (!isObj(e)) return err(at, "not an object");
      only(e, at, ["exported", "card", "steps", "deep", "lists", "pdspec", "meta", "imported"]);
      if (e.imported !== undefined) importedShape(e.imported, at + ".imported").forEach(function (m) { var k = m.indexOf(": "); err(m.slice(0, k), m.slice(k + 2)); });
      if (typeof e.exported !== "string" || !DATE.test(e.exported)) err(at + ".exported", "not a YYYY-MM-DD date");
      var c = e.card;
      if (!isObj(c)) return err(at + ".card", "not an object");
      if (typeof c.fp !== "string" || !/^[0-9A-F]{8}$/.test(c.fp)) err(at + ".card.fp", "not 8 hex digits");
      if (!isInt(c.no, 0, 0xFFFF)) err(at + ".card.no", "not a card number");
      ["vid", "pid", "pdp_w"].forEach(function (k) { if (c[k] !== undefined && c[k] !== null && !isInt(c[k], 0, 0xFFFF)) err(at + ".card." + k, "out of range"); });
      strOrNull(c.name, at + ".card.name", 20);
      strOrNull(c.brand, at + ".card.brand", 40);
      strOrNull(c.fw, at + ".card.fw", 40);
      strOrNull(c.fw_hash, at + ".card.fw_hash", 40);
      if (c.list !== undefined) tag(c.list, at + ".card.list", false);
      prov({ fw: c.fw, cable_seen: c.cable_seen }, at + ".card");
      prov(c.pd_spec, at + ".card.pd_spec");
      identErrors(c.identity, at + ".card.identity").forEach(function (m) { err(m.split(": ")[0], m.slice(m.indexOf(": ") + 2)); });
      if (e.steps !== null && !isObj(e.steps) && !Array.isArray(e.steps)) err(at + ".steps", "not steps");
      if (e.deep !== null && !isObj(e.deep)) err(at + ".deep", "not a Deep block");
      if (!Array.isArray(e.lists) || e.lists.length > LIM.siblings) err(at + ".lists", "0.." + LIM.siblings + " list sidecars");
      else e.lists.forEach(function (t, j) { tag(t, at + ".lists[" + j + "]", true); });
      if (e.pdspec !== null) {
        if (!isObj(e.pdspec)) err(at + ".pdspec", "not a PD Spec run");
        else {
          if (e.pdspec.fp !== null && e.pdspec.fp !== undefined && !isInt(e.pdspec.fp, 0, 0xFFFFFFFF)) err(at + ".pdspec.fp", "not a u32");
          var t = e.pdspec.tally;
          if (t !== undefined && (!isObj(t) || ["pass", "fail", "skip"].some(function (k) { return t[k] !== undefined && !isInt(t[k], 0, 0xFFFF); }))) err(at + ".pdspec.tally", "not counts");
        }
      }
    });
    if (!errs.length) publishErrors(f).forEach(function (m) { err(m.split(": ")[0], m.slice(m.indexOf(": ") + 2)); });
    if (!errs.length) metaErrors(f).forEach(function (m) { err(m.split(": ")[0], m.slice(m.indexOf(": ") + 2)); });
    if (!errs.length)   // a folder is one name (user 2026-12-08), its lists may come from several testers; each list once (sameEntry)
      f.lists.forEach(function (e, i) { for (var j = 0; j < i; j++) if (sameEntry(f.lists[j], e)) return err("lists[" + i + "]", "the same list twice"); });
    return errs;
  }

  // The dashboard's download name and the prefilled "Add charger" issue.
  function fileName(entry) { return slugOf(entry.card) + "-card" + entry.card.no + ".json"; }
  // The form's fields by id take query values (GitHub issue forms): the title, this list's setup as the user typed it on the dashboard
  // (fields: {port, other_ports_what, cable_used, notes}; never an example value; other_ports is ignored) and fields.file (packRaw).
  var FORM_IDS = ["port", "other_ports_what", "cable_used", "notes"];
  function issueUrl(repo, entry, fields) {
    var f = fields || {}, q = "template=add-charger.yml&title=" + encodeURIComponent("Add charger: " + C().title(entry.card).replace(/\s+N\d+$/, ""));
    FORM_IDS.forEach(function (k) { if (f[k]) q += "&" + k + "=" + encodeURIComponent(f[k]); });
    // other_ports is a dropdown: GitHub prefills text fields only (docs: "fill custom text fields"); the form preselects "No"
    if (f.file) q += "&file=" + encodeURIComponent(f.file);
    return "https://github.com/" + repo + "/issues/new?" + q;
  }
  // The longest prefill link GitHub takes, cookies counted. Measured 2026-12-09 (GET, logged out): the URL and the request headers
  // share one budget (curl: URL + Cookie ~6945 B; with Chrome's headers and no cookie: 6412 B; longer: 500, from 8 KB: 414).
  // 4500 leaves ~1.9 KB for a logged-in Cookie header (not measured logged in). The raw records fit it: a real Deep 140W card
  // (69 steps, Deep block) 2.2 KB of link, the same with a PD Spec run, a sibling list and 400 B of notes 2.8 KB.
  var URL_MAX = 4500;
  // {url, packed, cut}: the link with the packed records (packRaw) in it when it fits URL_MAX, else without it (the user pastes). Long notes stay
  // out of the link (cut: true): a cut note would differ from the file's, and a blank field takes the file's.
  function issueLink(repo, entry, fields, pack) {
    var f = Object.assign({}, fields || {}), cut = false;
    if (pack) { var u = issueUrl(repo, entry, Object.assign({}, f, { file: pack })); if (u.length <= URL_MAX) return { url: u, packed: true, cut: false }; }
    if (f.notes && issueUrl(repo, entry, f).length > URL_MAX) { delete f.notes; cut = true; }
    return { url: issueUrl(repo, entry, f), packed: false, cut: cut };
  }
  // ---- the K2's raw answers instead of the file (user 2026-12-09): read() recorded, replayed by the bot through the same read() --------
  // capture(k2, no, opts) -> {entry, note, records}: read() with every CARDS / PD_SPEC answer kept ({cmd, req, ans} or {cmd, req, err}).
  async function capture(k2, no, opts) {
    var records = [], link = k2.link, R = P().K2Remote;
    var wrap = { call: async function (cmd, payload, o) {
      var req = Array.prototype.slice.call(payload || []), keep = cmd === P().CMD.CARDS || cmd === P().CMD.PD_SPEC;
      try { var r = await link.call(cmd, payload, o); if (keep) records.push({ cmd: cmd, req: req, ans: Array.prototype.slice.call(r.payload) }); return r; }
      catch (e) { if (keep && e instanceof P().RemoteError) records.push({ cmd: cmd, req: req, err: e.status }); throw e; }
    } };
    var r = await read(new R(wrap), no, opts);
    r.records = records;
    return r;
  }
  // The records the entry needs, as bytes: v1, the records (a tag of a card not in the entry's lists and an unused PD Spec run left out:
  // the replay answers those "none", which read() skips the same way), then {exported, no, meta} as JSON.
  //   u8 1 | varint n | n x (u8 cmd, u8 reqLen, req, u8 err (0 = answer), varint ansLen | u8 status, ans) | varint jsonLen, json
  function rawBytes(records, entry, no) {
    var C0 = P().CMD, inList = {}, out = [1], keep = [];
    (entry.lists || []).forEach(function (t) { inList[t.no] = true; });
    inList[no] = true;
    records.forEach(function (x) {
      if (x.cmd === C0.PD_SPEC && !entry.pdspec) return;
      if (x.cmd === C0.CARDS && x.req[0] === 6 && !inList[x.req[1] | (x.req[2] << 8)]) return;
      keep.push(x);
    });
    var vi = function (n) { while (n >= 128) { out.push((n & 127) | 128); n = Math.floor(n / 128); } out.push(n); };
    vi(keep.length);
    keep.forEach(function (x) {
      out.push(x.cmd, x.req.length); Array.prototype.push.apply(out, x.req);
      if (x.err !== undefined) out.push(1, x.err); else { out.push(0); vi(x.ans.length); Array.prototype.push.apply(out, x.ans); }
    });
    var j = new TextEncoder().encode(JSON.stringify({ exported: entry.exported, no: no, meta: entry.meta }));
    vi(j.length); Array.prototype.push.apply(out, Array.prototype.slice.call(j));
    return new Uint8Array(out);
  }
  // The charger file Publish made, from rawBytes(): the same read() over a link that answers from the records. Throws on a bad record.
  async function rebuild(b) {
    var at = 0, bad = function () { throw new Error("raw records: cut or damaged"); };
    var u8 = function () { if (at >= b.length) bad(); return b[at++]; };
    var vi = function () { var n = 0, m = 1, c; do { c = u8(); n += (c & 127) * m; m *= 128; } while (c & 128 && m < 1 << 28); return n; };
    var take = function (n) { if (at + n > b.length) bad(); var s = Array.prototype.slice.call(b, at, at + n); at += n; return s; };
    if (u8() !== 1) bad();
    var n = vi(), map = {}, key = function (cmd, req) { return cmd + ":" + req.join(","); };
    for (var i = 0; i < n; i++) {
      var cmd = u8(), req = take(u8()), k = key(cmd, req);
      if (u8()) map[k] = { err: u8() }; else map[k] = { ans: take(vi()) };
    }
    var head;
    try { head = JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(new Uint8Array(take(vi())))); } catch (e) { bad(); }
    if (at !== b.length || !head || typeof head.no !== "number" || typeof head.exported !== "string") bad();
    var C0 = P().CMD, link = { call: async function (cmd, payload) {
      var req = Array.prototype.slice.call(payload || []), x = map[key(cmd, req)];
      if (!x) {
        if (cmd === C0.CARDS && req[0] === 6) return { cmd: cmd, status: 0, payload: new Uint8Array([2]) };   // a card not in the lists: no tag
        if (cmd === C0.PD_SPEC) return { cmd: cmd, status: 0, payload: new Uint8Array([0, 0, 0, 0, 0]) };   // no PD Spec run kept
        bad();
      }
      if (x.err !== undefined) throw new (P().RemoteError)(x.err, cmd);
      return { cmd: cmd, status: 0, payload: new Uint8Array(x.ans) };
    } };
    var r = await read(new (P().K2Remote)(link), head.no, { pdspec: "auto", today: head.exported });
    if (head.meta !== undefined) r.entry.meta = head.meta;
    return { format: FORMAT, lists: [r.entry] };
  }
  async function deflateB64(bytes) {
    var cs = new CompressionStream("deflate-raw"), w = cs.writable.getWriter();
    w.write(bytes); w.close();
    var b = new Uint8Array(await new Response(cs.readable).arrayBuffer()), s = "";
    for (var i = 0; i < b.length; i += 8192) s += String.fromCharCode.apply(null, b.subarray(i, i + 8192));
    return btoa(s).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
  }
  // For the form's link: a "k2-charger-raw v1 deflate" line, then rawBytes() raw-deflated in base64url (tools/charger_submission.mjs
  // pastedFile() inflates it and rebuild()s the file). CompressionStream: Chrome 103+, Node 18+.
  var RAW_HEAD = "k2-charger-raw v1 deflate";
  async function packRaw(records, entry, no) { return RAW_HEAD + "\n" + await deflateB64(rawBytes(records, entry, no)); }


  return { FORMAT: FORMAT, FILE: FILE, SLUG: SLUG, REPO: REPO, LIM: LIM, Refused: Refused, slugOf: slugOf, fpHex: fpHex, sameList: sameList,
           chargerKeys: chargerKeys, read: read, merge: merge, holds: holds, place: place, identKey: identKey, sameEntry: sameEntry, identErrors: identErrors, validate: validate, fileName: fileName, issueUrl: issueUrl, issueLink: issueLink, URL_MAX: URL_MAX, capture: capture, rawBytes: rawBytes, rebuild: rebuild, RAW_HEAD: RAW_HEAD, packRaw: packRaw,
           cardNumbers: cardNumbers, cardTag: cardTag, pdSpecBlob: pdSpecBlob,
           PORT_MAX: PORT_MAX, META: META, LIST_META: LIST_META, PHOTO: PHOTO, PHOTO_MAX: PHOTO_MAX, baseOf: baseOf, linkError: linkError, photoType: photoType,
           metaErrors: metaErrors, levelError: levelError, publishError: publishError, publishErrors: publishErrors, DEEP_ONLY: DEEP_ONLY, PD_ONLY: PD_ONLY, applyMeta: applyMeta, PORTS_ON: PORTS_ON, portsNorm: portsNorm, submitErrors: submitErrors, VARIANT: VARIANT,
           importedShape: importedShape, importedErrors: importedErrors, HAND_ONLY: HAND_ONLY, IMPORTED: IMPORTED,
           SETUP: SETUP, fillListMeta: fillListMeta, setupClashes: setupClashes, setupKey: setupKey, inheritSetup: inheritSetup };
})();

if (typeof module !== "undefined" && module.exports) module.exports = K2ChargerFile;
