/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright (C) 2026 Yaraslau Furman */
/* "Find the power split": drives the K2s of k2multi.js through the cases k2split.js asks for, one device action at a time,
   waits until the charger is quiet, and records what every port has. Only what a device does: attach, ask a listed offer,
   go back to 5 V, detach. However it ends, every port it can still reach is left attached at 5 V. No DOM here. */
(function (root, factory) {
  if (typeof module !== "undefined" && module.exports) module.exports = factory(require("./k2proto.js"), require("./k2multi.js"), require("./k2split.js"));
  else root.K2Measure = factory(root.K2Proto, root.K2Multi, root.K2Split);
})(this, function (P, M, S) {
  "use strict";
  var EPR_BIT = 1 << 23, EPR_CABLE = 1;       // the built-in EPR 50 V 5 A
  var TICK_MS = 50;
  var QUIET_MS = 600;                         // no event on any port for this long
  var GRANT_MS = 6000;                        // a request (or a plug-in) has its contract by then
  var EPR_LIST_MS = 3000;                     // the K2 reads the EPR offers by itself after an attach
  var CAP_MS = 15000;                         // a step ends by then, quiet or not
  // How long another port may take to be told, until this charger has shown it: then twice the slowest seen, inside [min, max].
  var WAIT = { attach: { first: 2000, min: 1000, max: 6000, none: 1500 }, ask: { first: 1200, min: 700, max: 4000, none: 700 }, detach: { first: 3500, min: 1500, max: 8000, none: 2500 } };
  var LEARNT = 2;

  var SHARED = "another program is using this K2. Close it first.";
  function nameOf(s) { return s.name || "Port " + s.id; }
  function Halt(why, text) { this.why = why; this.message = text; }   // why: "stopped" | "lost" | "error"

  // Why these K2s cannot be used, or null. slots = the slots with a K2.
  function refusal(slots) {
    if (slots.length < 2) return "Connect two or three K2s, one on each port of the charger.";
    for (var i = 0; i < slots.length; i++) {
      var u = slots[i].unit, who = nameOf(slots[i]);
      if (u.inline()) return who + ": a device is attached through this K2. Take it off first.";
      if (u.shared()) return who + ": " + SHARED;
      if (!u.has.detach || !u.has.trace) return who + ": this firmware is too old. Update the K2.";
    }
    return null;
  }

  // o: {repeats, cable (default true), onChange()}
  function Run(rig, slots, o) {
    this.rig = rig;
    this.ids = slots.map(function (s) { return s.id; });
    this.o = o || {};
    this.steps = [];
    this.done = {}; this.tries = {};
    this.now = null;                 // the case being tried
    this.notes = [];
    this.identity = null;
    this.state = "ready";            // "running" | "ending" | "done" | "stopped" | "failed"
    this.error = "";
    this.halt = null;
    this.on = {};
    this.seen = { attach: [], ask: [], detach: [] };       // reactions, ms
    this.quietSteps = { attach: 0, ask: 0, detach: 0 };    // steps with another port in use that told it nothing
    this.took = {};
    this.startedAt = 0;
    this.date = new Date().toISOString();
    this.fine = false;               // the result is ready to show, what runs now refines it
  }
  Run.prototype.clock = function () { return this.rig.env.now(); };
  Run.prototype.slot = function (id) { return this.rig.slot(id); };
  Run.prototype.stop = function () { if (!this.halt) this.halt = new Halt("stopped", "Stopped."); };
  Run.prototype.check = function () {
    if (this.halt) throw this.halt;
    for (var i = 0; i < this.ids.length; i++) {
      var s = this.slot(this.ids[i]);
      if (!s.unit) throw new Halt("lost", nameOf(s) + " is gone. Connect it again to measure more.");
      if (s.unit.inline()) throw new Halt("error", nameOf(s) + ": a device was attached through this K2.");
      if (s.unit.shared()) throw new Halt("error", nameOf(s) + ": " + SHARED);
      var v = s.track.vbus[s.track.vbus.length - 1], limit = s.unit.ceilingMv() > 36000 ? 55000 : 37800;    // the PC tool's limits
      if (v && v.mv > limit) throw new Halt("error", nameOf(s) + ": " + S.volts(v.mv) + " is over the " + S.volts(limit) + " limit.");
      if (s.track.clocks.length !== this.boots[s.id]) throw new Halt("lost", nameOf(s) + " restarted.");
    }
  };
  Run.prototype.info = function () {
    return { ids: this.ids, done: this.done, tries: this.tries, repeats: this.o.repeats || 1, spent_s: (this.clock() - this.startedAt) / 1000 };
  };
  // to the result, or, once that shows, to the end
  Run.prototype.left_s = function () {
    if (this.state !== "running") return 0;
    if (!this.first) return S.guess(this.ids.length, [5000, 9000, 20000, 28000], this.o.repeats).first;
    var t = {}, self = this;
    Object.keys(this.took).forEach(function (k) { var l = self.took[k]; t[k] = l.reduce(function (a, b) { return a + b; }, 0) / l.length / 1000; });
    var fine = this.fine, s = S.seconds(S.todo(this.steps, this.info()).filter(function (c) { return fine || !c.fine; }), t);
    return this.ids.length > 2 ? Math.min(s, Math.max(30, S.CAP_S + 30 - this.info().spent_s)) : s;
  };
  Run.prototype.changed = function () { if (this.o.onChange) this.o.onChange(this); };

  // ---- what a port has ------------------------------------------------------------------------------------------------------
  function look(slot) {
    var u = slot.unit, tr = slot.track, words = tr.words, last = tr.vbus[tr.vbus.length - 1];
    if (!words.length) return { w: 0, epr: false, offers: [], got: null, dead: true };
    var list = function (w) { return M.fixedOffers(w, u.ceilingMv()).map(function (f) { return [f.mv, f.ma]; }); };
    var spr = words.slice(0, 7), mode = tr.eprMode, c = tr.contract;
    var out = { w: M.offeredW(mode ? words : spr), epr: mode || !!(words[0] & EPR_BIT), offers: list(mode ? words : spr), got: c ? { mv: c.mv, ma: c.ma } : null };
    if (words.length > 7) out.eprOffers = list(words);
    if (last && last.mv < M.DARK_MV) { out.dead = true; out.w = 0; out.got = null; }
    return out;
  }
  Run.prototype.looks = function () {
    var self = this, out = {};
    this.ids.forEach(function (id) { if (self.on[id]) out[id] = look(self.slot(id)); });
    return out;
  };

  // ---- one step ---------------------------------------------------------------------------------------------------------------
  Run.prototype.wait = async function (ms, ok) {
    var until = this.clock() + ms;
    while (this.clock() < until) {
      if (ok && ok()) return true;
      await this.rig.env.sleep(TICK_MS);
      this.check();
    }
    return !!(ok && ok());
  };
  Run.prototype.act = async function (id, what, arg) {
    var r = await this.rig.act(id, what, arg);
    if (r.error) { this.check(); throw new Halt("error", nameOf(this.slot(id)) + ": " + r.error); }
    return r;
  };
  // the offer for a level: the best one up to it. Above 20 V the EPR list has to be known first.
  Run.prototype.offer = async function (id, mv) {
    var u = this.slot(id).unit, tr = this.slot(id).track;
    var best = function () {
      return M.fixedOffers(tr.words, Math.min(mv, u.ceilingMv())).filter(function (f) { return mv > S.SPR_MV || f.pos < 8; })
        .reduce(function (b, f) { return !b || f.mv > b.mv ? f : b; }, null);
    };
    if (mv > S.SPR_MV && tr.words.length && (tr.words[0] & EPR_BIT) && tr.words.length < 8) {
      if (!await this.wait(EPR_LIST_MS, function () { return tr.words.length > 7; })) {
        try { await u.k2.pdRequest(0, { confirm: true }); } catch (e) { if (!(e instanceof P.RemoteError)) throw e; }
        await this.wait(EPR_LIST_MS, function () { return tr.words.length > 7; });
      }
    }
    return best();
  };
  Run.prototype.step = async function (id, what, mv) {
    this.check();
    var self = this, slot = this.slot(id), tr = slot.track, target = null, from = this.clock();
    var others = this.ids.filter(function (x) { return x !== id && self.on[x]; });
    this.doing = { id: id, what: what, mv: mv };
    this.changed();
    if (what === "ask" && tr.eprMode && mv <= S.SPR_MV) {    // EPR mode ends with a release, and the 20 V list comes back
      await this.act(id, "release");
      if (!await this.wait(GRANT_MS, function () { return !tr.eprMode && tr.contract && tr.contract.mv === 5000; })) throw new Halt("error", nameOf(slot) + " did not get back to 5 V.");
      await this.wait(300);
    }
    var last = {}, t0 = this.clock(), count = this.rig.actions.length;
    this.ids.forEach(function (x) { var e = self.slot(x).track.events; last[x] = e[e.length - 1]; });
    var mark = Object.assign({}, last);
    if (what === "attach") { this.on[id] = true; await this.act(id, "attach"); }
    else if (what === "detach") { await this.act(id, "detach"); this.on[id] = false; }
    else {
      target = await this.offer(id, mv);
      var c = tr.contract;
      if (!target) throw new Halt("error", nameOf(slot) + " has no offers to choose from.");
      if (mv === 5000) await this.act(id, "release");
      else if (!(c && c.mv === target.mv && c.pos === target.pos)) await this.act(id, "request", target);
    }
    // until every port is quiet: the port itself has its contract, and the others had their time to be told
    var active = this.clock(), told = {}, w = WAIT[what], seen = this.seen[what], refused = false, settled = false;
    var hold = seen.length >= LEARNT ? Math.min(w.max, Math.max(w.min, 2 * Math.max.apply(null, seen) + 200)) : this.quietSteps[what] >= 3 && !seen.length ? w.none : w.first;
    for (;;) {
      await this.rig.env.sleep(TICK_MS);
      this.check();
      var now = this.clock(), dark = false;
      this.ids.forEach(function (x) {
        var t = self.slot(x).track, e = t.events[t.events.length - 1], v = t.vbus[t.vbus.length - 1];
        if (e !== last[x]) {
          active = now;
          for (var i = t.events.length - 1; i >= 0 && t.events[i] !== last[x]; i--) {
            var ev = t.events[i].ev;
            if (x !== id && self.on[x] && told[x] === undefined && (ev === "offers" || ev === "hard_reset" || ev === "vbus_cut")) told[x] = now - t0;
            if (x === id && ev === "request_refused") refused = true;
          }
          last[x] = e;
        }
        if (self.on[x] && x !== id && v && v.mv < M.DARK_MV) dark = true;
      });
      var own = what === "detach" ? true
        : what === "attach" ? !!tr.contract && (!tr.words.length || slot.cable !== EPR_CABLE || !(tr.words[0] & EPR_BIT) || tr.words.length > 7 || now - t0 > EPR_LIST_MS + 1000)
        : refused || (!!tr.contract && tr.contract.mv === (mv === 5000 ? 5000 : target.mv));
      if (!own && now - t0 > GRANT_MS + (what === "attach" ? 4000 : 0)) own = true;
      var all = others.length > 0 && others.every(function (x) { return told[x] !== undefined; });
      if (own && !dark && now - active >= QUIET_MS && (all || now - t0 >= hold)) { settled = true; break; }
      if (now - t0 >= CAP_MS) break;
    }
    if (what === "attach" && !tr.words.length) await this.untouched();     // detached by another hand is not "no offers"
    if (what === "attach" && !tr.words.length) throw new Halt("error", nameOf(slot) + " got no offers. Is it plugged straight into the charger?");
    var heard = Object.keys(told).map(function (x) { return told[x]; });
    if (heard.length) seen.push(Math.max.apply(null, heard)); else if (others.length) this.quietSteps[what]++;
    var kind = what === "ask" && mv > S.SPR_MV ? "epr" : what === "attach" && others.length ? "join" : what === "detach" && others.length ? "leave" : what;
    (this.took[kind] = this.took[kind] || []).push(this.clock() - from);
    var step = { act: { id: id, what: what, mv: what === "ask" ? mv : null }, settled: settled, ports: this.looks(), other: this.effects(others, mark, count) };
    if (refused) step.refused = true;
    this.steps.push(step);
    this.changed();
    // a port whose supply was taken away and that did not come back: that is the answer, and the case ends here
    if (others.some(function (x) { return step.ports[x].dead; })) throw new Dead();
    return step;
  };
  function Dead() {}
  // the reaction times come from the K2s' own stamps, as the page's table of changes has them
  Run.prototype.effects = function (others, mark, count) {
    var self = this, out = {}, a = this.rig.actions[this.rig.actions.length - 1];
    if (!others.length) return out;
    var change = null;
    if (this.rig.actions.length > count && a) change = this.rig.changes().filter(function (c) { return c.source === "page" && c.id === a.id && c.what === a.what; }).pop();
    others.forEach(function (x) {
      var u = change ? change.units.filter(function (y) { return y.id === x; })[0] : null, ev = self.slot(x).track.events, from = ev.lastIndexOf(mark[x]);
      var fresh = ev.slice(from + 1).map(function (e) { return e.ev; });
      var hit = fresh.indexOf("hard_reset") >= 0 ? "reset" : fresh.indexOf("vbus_cut") >= 0 ? "cut" : fresh.indexOf("contract_dropped") >= 0 ? "lost" : null;
      out[x] = { react_ms: u ? u.react_ms : null, total_ms: u ? u.total_ms : null, dark_ms: u ? u.dark_ms : null, hit: hit };
    });
    return out;
  };

  // The K2s are as this run left them: off the charger until a case attaches them.
  Run.prototype.untouched = async function () {
    for (var i = 0; i < this.ids.length; i++) {
      var s = this.slot(this.ids[i]), off = !this.on[s.id];
      this.check();
      if ((await s.unit.pd()).detached !== off) throw new Halt("error", nameOf(s) + ": another program or a key press " + (off ? "attached" : "detached") + " this K2. Close other programs that use it.");
    }
  };

  // ---- one case -----------------------------------------------------------------------------------------------------------------
  Run.prototype.clear = async function () {
    var ids = this.ids.filter(function (id) { return this.on[id]; }, this);
    for (var i = 0; i < ids.length; i++) {
      // the last one's step waits for the charger to forget
      if (i < ids.length - 1) { await this.act(ids[i], "detach"); this.on[ids[i]] = false; this.steps.push({ act: { id: ids[i], what: "detach", mv: null }, settled: false, ports: {}, other: {} }); }
      else await this.step(ids[i], "detach");
    }
  };
  Run.prototype.tryCase = async function (c) {
    var order = c.order;
    await this.untouched();
    try {
      for (var i = 0; i < order.length; i++) {
        await this.step(order[i], "attach");
        if (i < order.length - 1) {
          if (c.high[i] > 5000) await this.step(order[i], "ask", c.high[i]);
          if (c.want[i] !== c.high[i]) await this.step(order[i], "ask", c.want[i]);
        }
      }
      var last = order[order.length - 1];
      for (i = 0; i < c.asks.length; i++) await this.step(last, "ask", c.asks[i]);
      if (c.change) await this.step(order[0], "ask", c.to);
      if (c.leave) await this.step(last, "detach");
    } catch (e) {
      if (!(e instanceof Dead)) throw e;
    }
    await this.clear();
  };

  // ---- the whole run -------------------------------------------------------------------------------------------------------------
  Run.prototype.start = async function () {
    var self = this;
    this.boots = {};
    this.ids.forEach(function (id) { self.boots[id] = self.slot(id).track.clocks.length; });
    this.state = "running";
    this.startedAt = this.clock();
    this.changed();
    try {
      await this.prepare();
      for (;;) {
        this.check();
        var c = S.todo(this.steps, this.info())[0];
        if (!c) break;
        this.now = c;
        if (c.fine && !this.fine) { this.fine = true; this.first_s = Math.round((this.clock() - this.startedAt) / 1000); this.changed(); }
        this.tries[c.key] = (this.tries[c.key] || 0) + 1;
        await this.tryCase(c);
        this.done[c.key] = (this.done[c.key] || 0) + 1;
        if (!this.identity) await this.who();
        this.first = true;
        this.changed();
      }
      this.state = "ending";
    } catch (e) {
      this.reason = e instanceof Halt ? e.why : "error";
      this.error = e.message || String(e);
      this.state = "ending";
    }
    this.now = this.doing = null;
    this.changed();
    await this.finish();
    this.took_s = Math.round((this.clock() - this.startedAt) / 1000);
    this.state = !this.reason ? "done" : this.reason === "stopped" ? "stopped" : "failed";
    this.changed();
    return this;
  };
  // Every K2 off the charger, with the cable it will present: a K2 that cannot do it says so before any level is raised.
  Run.prototype.prepare = async function () {
    for (var i = 0; i < this.ids.length; i++) {
      var id = this.ids[i], s = this.slot(id), u = s.unit;
      if (this.o.cable !== false && u.has.cable && u.cable !== EPR_CABLE) {
        this.doing = { id: id, what: "cable" };
        this.changed();
        var r = await this.rig.act(id, "cable", { cable: EPR_CABLE });
        this.check();
        if (r.error) this.notes.push(nameOf(s) + ": measured without the 5 A cable. " + r.error);
      } else if (!u.has.cable) this.notes.push(nameOf(s) + ": this firmware presents no 5 A cable, so 3 A is the limit.");
      await this.act(id, "detach");
      this.on[id] = false;
    }
    await this.wait(WAIT.detach.first);
  };
  // which charger this is: what it says of itself, else what a port offers alone
  Run.prototype.who = async function () {
    var u = this.slot(this.ids[0]).unit, d = null;
    try { d = await u.k2.identity(); } catch (e) { if (!(e instanceof P.RemoteError || e instanceof P.FrameError)) throw e; }
    this.identity = d && d.valid ? { vid: d.vid, pid: d.pid, vendor: d.vendor, model: d.model } : { vid: null, pid: null, vendor: "", model: "" };
  };
  // 5 V first where the output is up, then every detached port back on the charger. Works with whatever K2s are left.
  Run.prototype.finish = async function () {
    var self = this, live = function (id) { return !!self.slot(id).unit && !self.slot(id).unit.inline(); };
    await Promise.all(this.ids.filter(live).map(async function (id) {
      var u = self.slot(id).unit, tr = self.slot(id).track;
      try {
        // an attach on its way counts as raised: the K2 is asked, not the page's memory
        if (!(u.status && u.status.detached) || tr.contract) {
          var r = await self.rig.act(id, "release");
          if (!r.error) return;
        }
      } catch (e) { /* gone meanwhile: its lease ends the hold */ }
    }));
    for (var i = 0; i < this.ids.length; i++) {
      var id = this.ids[i];
      if (!live(id)) continue;
      try {
        await this.slot(id).unit.pd();
        if (this.slot(id).unit.status.detached) await this.rig.act(id, "attach");
        this.on[id] = true;
      } catch (e) { /* gone meanwhile */ }
    }
    var up = function (id) { var c = self.slot(id).track.contract; return !live(id) || (c && c.mv <= 5000); };
    for (var until = this.clock() + 4000; this.clock() < until && !this.ids.every(up);) await this.rig.env.sleep(TICK_MS);
    this.atRest = this.ids.every(up);
  };
  // {ids, date, model, steps, ...}: what the page keeps and exports
  Run.prototype.result = function () {
    var self = this, m = S.build(this.steps, this.ids);
    delete m.joins;
    return { version: 1, tool: "k2multi split", date: this.date, complete: this.fine || this.state === "done", refined: this.state === "done", stopped: this.error || null, first_s: this.first_s === undefined ? this.took_s : this.first_s, took_s: this.took_s, repeats: this.o.repeats || 1,
             identity: this.identity, notes: this.notes.slice(), ids: this.ids.slice(), names: this.ids.map(function (id) { return self.slot(id).name; }), model: m, steps: this.steps };
  };

  return { Run: Run, refusal: refusal, nameOf: nameOf, look: look, EPR_CABLE: EPR_CABLE };
});
