// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard's Terminal page logic: one command table over K2Remote (names follow tools/k2_remote.py), the line parser,
// Tab completion, the bounded history and the key map. Pure over values; tools/web/k2.html embeds it in <script id="k2term">
// (make web-sync) and wires the DOM. No new protocol: every handler calls a K2Remote method that already exists.
var K2Term = (function () {
  "use strict";
  var HISTORY_MAX = 200, SCROLLBACK_MAX = 2000, WATCH_MIN_S = 0.25, WATCH_MAX_S = 3600;

  // Splits on blanks; "double" or 'single' quotes keep blanks inside one argument.
  function tokenize(line) {
    var out = [], cur = "", q = null, have = false;
    for (var i = 0; i < line.length; i++) {
      var c = line[i];
      if (q) { if (c === q) q = null; else cur += c; continue; }
      if (c === '"' || c === "'") { q = c; have = true; continue; }
      if (/\s/.test(c)) { if (have) { out.push(cur); cur = ""; have = false; } continue; }
      cur += c; have = true;
    }
    if (q) throw new SyntaxError("unclosed quote");
    if (have) out.push(cur);
    return out;
  }

  // Plain objects as "key: value" lines (nested values as compact JSON); anything else pretty JSON.
  function format(v) {
    if (v === undefined || v === null) return "ok";
    if (typeof v === "string") return v;
    if (typeof v !== "object" || Array.isArray(v)) return JSON.stringify(v, null, 2);
    var keys = Object.keys(v), w = 0;
    keys.forEach(function (k) { w = Math.max(w, k.length); });
    return keys.map(function (k) {
      var x = v[k];
      var t = x !== null && typeof x === "object" ? JSON.stringify(x) : String(x);
      return k + ":" + " ".repeat(w - k.length + 1) + t;
    }).join("\n");
  }

  function int(s, what, lo, hi) {
    var n = Number(s);
    if (!/^\d+$/.test(String(s)) || n < lo || n > hi) throw new RangeError(what + " must be " + lo + ".." + hi);
    return n;
  }

  // name, args, help, drives (changes what the K2 shows or does), run(k2, argv, P) -> value or text.
  function commands(P) {
    var pageNames = P.PAGES.slice();
    return [
      { name: "ping", args: "", help: "firmware version, uptime and hardware", run: function (k) { return k.ping(); } },
      { name: "info", args: "", help: "same as ping", run: function (k) { return k.ping(); } },
      { name: "state", args: "", help: "live readings: V, A, W, page, PD contract", run: function (k) { return k.state(); } },
      { name: "session", args: "", help: "energy and timer of this session", run: function (k) { return k.stateSession(); } },
      { name: "diag", args: "", help: "diagnostic state words", run: function (k) { return k.stateDiag(); } },
      { name: "keys", args: "", help: "button press counters", run: function (k) { return k.stateKeys(); } },
      { name: "pdos", args: "", help: "the source's advertised PDOs", run: function (k) { return k.pdos(); } },
      { name: "emarker", args: "", help: "the cable e-marker readout", run: function (k) { return k.emarker(); } },
      { name: "identity", args: "", help: "who is attached (charger, cable, device)", run: function (k) { return k.identity(); } },
      { name: "memory", args: "", help: "stack, RAM, file system and image sizes",
        run: async function (k) {
          var v = P.memoryView(await k.memory());
          return v.rows.map(function (r) { return r.label + ": " + r.value; }).concat([v.footer]).join("\n");
        } },
      { name: "saved-log", args: "", help: "the log saved on the K2 (store save-log)",
        run: async function (k) { var b = await k.savedLog(); return b.length ? new TextDecoder("latin1").decode(b) : "no saved log"; } },
      { name: "fs-check", args: "", help: "file system: blocks used, the journal floor, records per store", run: function (k) { return k.fsCheck(); } },
      { name: "fs-scrub", args: "", help: "repack the card and cable stores, erase dirty free blocks", drives: true,
        run: function (k) { return k.fsScrub(); } },
      { name: "power", args: "", help: "display and idle power settings", run: function (k) { return k.power(); } },
      { name: "match", args: "", help: "does the sink's request match the caps", run: function (k) { return k.match(); } },
      { name: "pd-status", args: "", help: "the held PD contract", run: function (k) { return k.pdStatus(); } },
      { name: "cards", args: "", help: "saved charger report cards", run: function (k) { return k.cardsList(); } },
      { name: "adc-raw", args: "", help: "raw ADC channels", run: function (k) { return k.adcRaw(); } },
      { name: "press", args: "back|minus|ok|plus [ms]", help: "press a K2 button (default short press)", drives: true,
        complete: ["back", "minus", "ok", "plus"],
        run: async function (k, a) {
          if (!a.length || P.BUTTONS[a[0]] === undefined) throw new RangeError("press back|minus|ok|plus [ms]");
          await k.button(a[0], a.length > 1 ? int(a[1], "ms", 30, 10000) : undefined);
          return "pressed " + a[0];
        } },
      { name: "page", args: "<name|number>", help: "open a K2 page", drives: true, complete: pageNames,
        run: async function (k, a) {
          if (!a.length) throw new RangeError("page <name|number>: " + pageNames.join(" "));
          var n = pageNames.indexOf(a[0]);
          if (n < 0) n = int(a[0], "page", 0, 255);
          await k.setPage(n);
          return "page " + P.pageName(n);
        } },
      { name: "stop", args: "", help: "back to 5 V, release everything", drives: true, run: function (k) { return k.stop(); } },
      { name: "action", args: Object.keys(P.ACTIONS).join("|"), help: "run a K2 action (the K2 asks to confirm the risky ones)", drives: true,
        complete: Object.keys(P.ACTIONS),
        run: async function (k, a) {
          if (!a.length || P.ACTIONS[a[0]] === undefined) throw new RangeError("action " + Object.keys(P.ACTIONS).join("|"));
          await k.action(a[0]);   // never confirm: a NEED_CONFIRM answer stays an error here, as on the device
          return "action " + a[0] + " sent";
        } }
    ];
  }

  var BUILTINS = [
    { name: "help", args: "[cmd]", help: "list commands, or one command's usage" },
    { name: "clear", args: "", help: "clear the screen (Ctrl-L)" },
    { name: "history", args: "", help: "the command history" },
    { name: "watch", args: "<secs> <cmd ...>", help: "repeat a read until Ctrl-C or Stop" }
  ];

  function find(table, name) {
    var all = table.concat(BUILTINS);
    for (var i = 0; i < all.length; i++) if (all[i].name === name) return all[i];
    return null;
  }

  function usage(c) { return c.name + (c.args ? " " + c.args : "") + "  -- " + c.help + (c.drives ? " (drives the K2)" : ""); }

  function help(table, argv) {
    if (argv.length) {
      var c = find(table, argv[0]);
      if (!c) throw new RangeError("no command " + argv[0]);
      return usage(c);
    }
    var all = table.concat(BUILTINS), w = 0;
    all.forEach(function (c) { w = Math.max(w, c.name.length); });
    return all.map(function (c) { return c.name + " ".repeat(w - c.name.length + 2) + c.help; }).join("\n");
  }

  // watch <secs> <cmd ...>: refuses builtins and commands that drive the K2 (a repeated press is not a read).
  function parseWatch(table, argv) {
    var s = Number(argv[0]);
    if (!(s >= WATCH_MIN_S && s <= WATCH_MAX_S)) throw new RangeError("watch <secs " + WATCH_MIN_S + ".." + WATCH_MAX_S + "> <cmd>");
    var c = argv.length > 1 ? find(table, argv[1]) : null;
    if (!c || !c.run) throw new RangeError("watch needs a read command");
    if (c.drives) throw new RangeError("watch repeats read commands only, and " + c.name + " changes the K2");
    return { ms: Math.round(s * 1000), argv: argv.slice(1) };
  }

  // Parses one line: {kind: "empty" | "help" | "clear" | "history" | "watch" | "run", cmd, argv, watch}.
  function parse(table, line) {
    var argv = tokenize(line);
    if (!argv.length) return { kind: "empty" };
    var name = argv[0], rest = argv.slice(1);
    if (name === "help" || name === "?") return { kind: "help", text: help(table, rest) };
    if (name === "clear" || name === "history") return { kind: name };
    if (name === "watch") return { kind: "watch", watch: parseWatch(table, rest) };
    var c = find(table, name);
    if (!c) throw new RangeError("unknown command " + name + " (try help)");
    return { kind: "run", cmd: c, argv: rest };
  }

  async function exec(cmd, argv, k2, P) {
    if (!k2) throw new Error("not connected");
    return format(await cmd.run(k2, argv, P));
  }

  function commonPrefix(xs) {
    if (!xs.length) return "";
    var p = xs[0];
    xs.forEach(function (x) { while (x.indexOf(p) !== 0) p = p.slice(0, -1); });
    return p;
  }

  // Completes the last word: a command name first, then that command's argument words (watch: the command after the secs).
  // Returns {line, options}: line extended by the common prefix (plus a blank when one match is left), options when several.
  function complete(table, line) {
    var m = /^(.*?)(\S*)$/.exec(line), head = m[1], word = m[2];
    var words = head.trim() ? head.trim().split(/\s+/) : [];
    if (words[0] === "watch") words = words.slice(2);
    var pool;
    if (!words.length) pool = table.concat(BUILTINS).map(function (c) { return c.name; });
    else if (words[0] === "help" && words.length === 1) pool = table.concat(BUILTINS).map(function (c) { return c.name; });
    else { var c = find(table, words[0]); pool = c && c.complete && words.length === 1 ? c.complete : []; }
    var hits = pool.filter(function (n) { return n.indexOf(word) === 0; }).sort();
    if (!hits.length) return { line: line, options: [] };
    if (hits.length === 1) return { line: head + hits[0] + " ", options: [] };
    return { line: head + commonPrefix(hits), options: hits };
  }

  // Bounded history; storage is a localStorage-like object (or null). Up/Down walk it and keep the line being typed.
  function History(storage, key, max) {
    this.storage = storage; this.key = key || "k2term.history"; this.max = max || HISTORY_MAX;
    this.items = []; this.pos = 0; this.draft = "";
    try {
      var v = storage ? JSON.parse(storage.getItem(this.key) || "[]") : [];
      if (Array.isArray(v)) this.items = v.filter(function (s) { return typeof s === "string"; }).slice(-this.max);
    } catch (e) { this.items = []; }
    this.pos = this.items.length;
  }
  History.prototype.push = function (line) {
    line = String(line).trim();
    if (line && this.items[this.items.length - 1] !== line) this.items.push(line);
    if (this.items.length > this.max) this.items = this.items.slice(-this.max);
    this.pos = this.items.length; this.draft = "";
    try { if (this.storage) this.storage.setItem(this.key, JSON.stringify(this.items)); } catch (e) { /* storage full or blocked */ }
  };
  History.prototype.up = function (cur) {
    if (this.pos === this.items.length) this.draft = cur;
    if (this.pos > 0) this.pos--;
    return this.items.length ? this.items[this.pos] : cur;
  };
  History.prototype.down = function (cur) {
    if (this.pos >= this.items.length) return cur;
    this.pos++;
    return this.pos === this.items.length ? this.draft : this.items[this.pos];
  };

  // A keydown as a terminal action, or null to let the input handle it.
  function keyAction(e) {
    if (e.ctrlKey && !e.altKey && !e.metaKey) {
      var k = String(e.key).toLowerCase();
      if (k === "l") return "clear";
      if (k === "c") return "cancel";
      return null;
    }
    if (e.altKey || e.metaKey) return null;
    return { ArrowUp: "up", ArrowDown: "down", Tab: "tab", Enter: "enter" }[e.key] || null;
  }

  // Appends lines to a scrollback array, dropping the oldest past the cap.
  function scroll(buf, text, cap) {
    String(text).split("\n").forEach(function (l) { buf.push(l); });
    cap = cap || SCROLLBACK_MAX;
    if (buf.length > cap) buf.splice(0, buf.length - cap);
    return buf;
  }

  return {
    tokenize: tokenize, format: format, commands: commands, BUILTINS: BUILTINS, help: help, parse: parse, exec: exec,
    complete: complete, History: History, keyAction: keyAction, scroll: scroll,
    HISTORY_MAX: HISTORY_MAX, SCROLLBACK_MAX: SCROLLBACK_MAX
  };
})();
if (typeof module !== "undefined" && module.exports) module.exports = K2Term;
