// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// K2History: the browser's own history of K2 results, shared by the dashboard (tools/web/k2.html) and the results page (/r/): both
// live on one origin, so one IndexedDB database ("k2-history") holds every charger card, PD Spec result and QR reading. Nothing
// leaves the browser. An entry keeps the raw text it came from (the QR share text, or the K2's bytes as hex), never markup, so a
// page always decodes it again and draws it through the escaping renderer (k2report.js).
//
//   entry: {id, kind, fp, charger, source: qr|k2|paste|browser, saved (ISO), name (the user's), title, summary, payload, form, extra}
//   id = kind + ":" + FNV-1a of the payload, so saving the same reading twice keeps the first time and the user's name.
//
// The store sits on a small async backend ({all, get, put, del, clear}); idbBackend() is IndexedDB, memoryBackend() is for Node and
// for a browser that refuses storage (a private window, a file:// page): a failing database never stops a page from drawing.
// Embedded into k2.html by tools/web/sync_proto.py; served beside /r/ by make site.
var K2History = (function () {
  var DB = "k2-history", STORE = "entries", VERSION = 1;

  function fnv(text) {
    var h = 2166136261, s = String(text);
    for (var i = 0; i < s.length; i++) {
      var c = s.charCodeAt(i);
      h = Math.imul((h ^ (c & 255)) >>> 0, 16777619) >>> 0;
      if (c > 255) h = Math.imul((h ^ (c >>> 8)) >>> 0, 16777619) >>> 0;
    }
    var x = h.toString(16).toUpperCase();
    return "00000000".slice(x.length) + x;
  }
  function idOf(kind, payload) { return kind + ":" + fnv(payload); }
  function cleanName(s) {
    var out = "";
    String(s || "").split("").forEach(function (ch) { if (ch.charCodeAt(0) >= 32) out += ch; });
    return out.trim().slice(0, 60);
  }

  function memoryBackend() {
    var m = {};
    var copy = function (e) { return e ? JSON.parse(JSON.stringify(e)) : null; };
    return {
      kind: "memory",
      all: function () { return Promise.resolve(Object.keys(m).map(function (k) { return copy(m[k]); })); },
      get: function (id) { return Promise.resolve(copy(m[id])); },
      put: function (e) { m[e.id] = copy(e); return Promise.resolve(); },
      del: function (id) { delete m[id]; return Promise.resolve(); },
      clear: function () { m = {}; return Promise.resolve(); }
    };
  }

  function idbBackend(idb) {
    var opening = null;
    function open() {
      if (opening) return opening;
      opening = new Promise(function (ok, bad) {
        var rq = idb.open(DB, VERSION);
        rq.onupgradeneeded = function () {
          var db = rq.result;
          if (!db.objectStoreNames.contains(STORE)) db.createObjectStore(STORE, { keyPath: "id" }).createIndex("fp", "fp");
        };
        rq.onsuccess = function () { ok(rq.result); };
        rq.onerror = function () { bad(rq.error); };
        rq.onblocked = function () { bad(new Error("the history database is open in an older page")); };
      });
      return opening;
    }
    function run(mode, fn) {
      return open().then(function (db) {
        return new Promise(function (ok, bad) {
          var tx = db.transaction(STORE, mode), st = tx.objectStore(STORE), out;
          var rq = fn(st);
          if (rq) rq.onsuccess = function () { out = rq.result; };
          tx.oncomplete = function () { ok(out); };
          tx.onerror = tx.onabort = function () { bad(tx.error); };
        });
      });
    }
    return {
      kind: "indexeddb",
      all: function () { return run("readonly", function (s) { return s.getAll(); }).then(function (a) { return a || []; }); },
      get: function (id) { return run("readonly", function (s) { return s.get(id); }).then(function (e) { return e || null; }); },
      put: function (e) { return run("readwrite", function (s) { s.put(e); }); },
      del: function (id) { return run("readwrite", function (s) { s["delete"](id); }); },
      clear: function () { return run("readwrite", function (s) { s.clear(); }); }
    };
  }

  // The page's backend: IndexedDB when the browser has it, else memory (the page says so: history.kind === "memory").
  function defaultBackend() {
    try { if (typeof indexedDB !== "undefined" && indexedDB) return idbBackend(indexedDB); } catch (e) { /* storage refused */ }
    return memoryBackend();
  }

  function Store(backend) { this.b = backend || defaultBackend(); this.kind = this.b.kind; }
  // A failing backend (quota, a private window that refuses IndexedDB mid-way) falls back to memory for the rest of the visit.
  Store.prototype._do = function (fn) {
    var self = this;
    return fn(self.b)["catch"](function (e) {
      if (self.b.kind === "memory") throw e;
      self.b = memoryBackend(); self.kind = "memory"; self.error = e;
      return fn(self.b);
    });
  };
  // Saves e (kind and payload required); the same reading again only updates what is new (fp, charger, summary), never the time or name.
  Store.prototype.save = function (e, now) {
    if (!e || !e.kind || typeof e.payload !== "string" || !e.payload) return Promise.reject(new Error("history entry needs kind and payload"));
    var id = idOf(e.kind, e.payload);
    return this._do(function (b) {
      return b.get(id).then(function (old) {
        var rec = old || { id: id, kind: e.kind, payload: e.payload, saved: (now || new Date()).toISOString(), name: "" };
        ["fp", "charger", "source", "title", "summary", "form", "extra"].forEach(function (k) {
          if (e[k] !== undefined && e[k] !== null && e[k] !== "" && (!old || !old[k] || k === "summary" || k === "extra" || k === "charger")) rec[k] = e[k];
        });
        if (!rec.fp) rec.fp = "";
        return b.put(rec).then(function () { rec.fresh = !old; return rec; });
      });
    });
  };
  Store.prototype.list = function () {
    return this._do(function (b) { return b.all(); }).then(function (a) {
      return a.sort(function (x, y) { return x.saved < y.saved ? 1 : x.saved > y.saved ? -1 : 0; });
    });
  };
  Store.prototype.get = function (id) { return this._do(function (b) { return b.get(id); }); };
  Store.prototype.rename = function (id, name) {
    return this._do(function (b) {
      return b.get(id).then(function (e) {
        if (!e) return null;
        e.name = cleanName(name);
        return b.put(e).then(function () { return e; });
      });
    });
  };
  Store.prototype.remove = function (id) { return this._do(function (b) { return b.del(id); }); };
  Store.prototype.clear = function () { return this._do(function (b) { return b.clear(); }); };
  // Every entry of one charger: its fingerprint or the firmware's alternate one (PDO 1's Dual-role data bit flipped).
  Store.prototype.ofCharger = function (fps) {
    var want = [].concat(fps).filter(Boolean);
    return this.list().then(function (a) { return a.filter(function (e) { return want.indexOf(e.fp) >= 0; }); });
  };

  return { Store: Store, memoryBackend: memoryBackend, idbBackend: idbBackend, defaultBackend: defaultBackend, idOf: idOf, fnv: fnv, cleanName: cleanName, DB: DB };
})();
if (typeof module !== "undefined" && module.exports) module.exports = K2History;
