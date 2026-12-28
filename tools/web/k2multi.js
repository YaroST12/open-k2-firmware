/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright (C) 2026 Yaraslau Furman */
/* The data side of k2multi.html: up to three K2s on the ports of one charger. Each K2 streams its Black Box ring (0x73
   TRACE_HID), so messages, resets and VBUS steps carry the K2's own time; this file maps those times to one page clock,
   turns the records into per-port events, and measures what every other port did after a change. No DOM here: the page
   draws with rig.js. tests/test_k2multi.mjs drives it with fake K2s. */
(function (root, factory) {
  if (typeof module !== "undefined" && module.exports) module.exports = factory(require("./k2proto.js"));
  else root.K2Multi = factory(root.K2Proto);
})(this, function (P) {
  "use strict";

  var MAX_SLOTS = 3;
  var TRACE_SYNC = 0xA7, TRACE_DATA = 2, TRACE_LOST = 3, TRACE_END = 0x10;
  var REPEAT_TYPE = "16";          // RxRepeat, a list received again unchanged (P.parseBbRecords leaves it as its number)
  var TH_STOP = 0, TH_START = 1, TH_KEEP = 2, TRACE_TIMEOUT_MS = 10000;
  var OWN_MS = 10000, FOREIGN = 3, SHARED_MS = 10000;   // one stray answer can be left over from a page that was reloaded
  var CMD_TRACE_HID = P.CMD.TRACE_HID || 0x73;
  var CMD_PD_DETACH = P.CMD.PD_DETACH || 0x4F;
  var DETACH_LEN = 34;             // PD_TRIGGER_STATUS this long carries "detached by command": the firmware has pd detach
  var WINDOW_MS = 20000;           // the clock envelope looks this far ahead, as k2_rig.py's Clock
  var CHANGE_MS = 8000;            // how long after a trigger the other ports are watched
  var REACTION_MS = 3000;          // a plug, unplug or request this soon after another port's trigger is its consequence
  // The words and numbers of tools/k2_rig_balance.py: react = the first effect on a port after the K2's own moment of the
  // cause; renegotiate = from there to the contract; dark = VBUS under 4 V; method = what the port saw, worst last.
  var DARK_MV = 4000;              // VBUS under this is dark
  var LEVEL_MV = 500, LEVEL_PART = 0.05;   // a VBUS move beyond both is an effect
  var DIP_MV = 300, DIP_PART = 0.025;      // VBUS this far down that comes back is a dip
  var DIP = "a VBUS dip, no new list";
  var METHODS = ["nothing", DIP, "new list, contract kept", "new list, contract changed", "VBUS moved, no new list", "supply cut",
                 "supply cut, Rp gone", "Hard Reset"];
  var OWN = { attach: "own attach", cable: "own attach", detach: "own detach", request: "own ask", release: "own release" };
  var VBUS_RES_MS = 50;            // the ring records VBUS at most every 50 ms
  var BUSY_MS = 1500, BUSY_MAX_MS = 3000;   // no readout polls this long after wire traffic, and never longer than the second
  var POLL = { state: 1000, pd: 2000, keep: 2000, ping: 5000 };   // ms: 2.2 requests a second for each K2
  var EPR_BIT = 1 << 23;

  // ---- the cable a port presents ----------------------------------------------------------------------------------------
  // A charger offers more than 3 A only behind a 5 A cable, and the K2 can show one (the e-marker spoof). null = none, a
  // number = a built-in (the firmware's ids and labels, src/pd/emrec.cpp kBuiltins; the test pins this list to it),
  // "saved" = a saved clone armed on the K2, which this page does not offer.
  var CABLES = [{ id: null, label: "None" }, { id: 1, label: "EPR 50V 5A" }, { id: 0, label: "generic 20V 5A" },
                { id: 2, label: "Xiaomi 6A" }, { id: 4, label: "OnePlus 100W" },
                { id: 8, label: "Lenovo 135W" }, { id: 9, label: "Lenovo 140W" },
                { id: 10, label: "Lenovo 150W" }, { id: 11, label: "Lenovo 170W" }];
  var SAVED = 0xFF, STATUS_CABLE = DETACH_LEN, STATUS_ASKED = DETACH_LEN + 1;
  var CABLE_REFUSALS = {            // pd::Err after k2proto's last
    8: "An e-marker spoof is on at the K2. Stop it on the K2 first.",
    9: "The K2 sees a real cable. Plug the K2 straight into the charger.",
    10: "The K2 is powered from this port, so it cannot present a cable.",
    11: "The K2 holds a pinned Rd, so it cannot present a cable." };
  function cableLabel(id) {
    if (typeof id === "string") return id;   // a saved clone
    var c = CABLES.filter(function (x) { return x.id === id; })[0];
    return c ? c.label : "built-in " + id;
  }
  // PD_ATTACH [mv u16, ma u16, flags, cable?]: the cable byte absent = keep, 0 = none, n = built-in id n-1.
  function attachPayload(mv, cable) {
    var p = [mv & 255, mv >> 8, 0, 0, 0];
    return cable === undefined ? p : p.concat([cable === null ? 0 : cable + 1]);
  }
  // PD_TRIGGER_STATUS bytes 34 (the same encoding, 0xFF = a saved clone) and 35 (the charger asked the cable on this attach);
  // bytes 42..43 are the clone's library id where the firmware sends it: "saved:N", else "other".
  // A shorter reply = firmware without them: it could drop a cable byte and attach bare, so none is ever sent there.
  function cableOf(status) {
    if (status.length <= STATUS_CABLE) return undefined;
    var c = status[STATUS_CABLE];
    var seq = status.length >= 44 ? status[42] | status[43] << 8 : 0;
    return c === SAVED ? (seq ? "saved:" + seq : "other") : c ? c - 1 : null;
  }
  // the charger offers no fixed level above 3 A: it sees no 5 A cable
  function threeAmpOnly(words) {
    var fixed = fixedOffers(words, Infinity);
    return fixed.length > 0 && fixed.every(function (f) { return f.ma <= 3000; });
  }

  // ---- clock ----------------------------------------------------------------------------------------------------------
  // K2 ms to page ms for one boot. A sample's hi = receive time - K2 time: a report arrives late, never early, so the
  // smallest hi near a moment is the mapping. A ping also gives lo = send time - K2 time, which bounds the error.
  function Clock() { this.s = []; this.newest = -Infinity; this.final = { offset: new Map(), unc: new Map() }; }
  Clock.prototype.add = function (k, hi, lo) {
    this.s.push({ k: k, hi: hi, lo: lo === undefined ? null : lo });
    if (k > this.newest) this.newest = k;
    if (this.s.length > 4000) this.s.splice(0, 1000);
  };
  // an answer for a time the newest sample left behind by the window never changes: keep it, the page asks every second
  Clock.prototype.kept = function (what, k, work) {
    var m = this.final[what], v = m.get(k);
    if (v !== undefined) return v;
    v = work.call(this, k);
    if (k + WINDOW_MS < this.newest) m.set(k, v);
    return v;
  };
  Clock.prototype.offset = function (k) { return this.kept("offset", k, this.offsetNow); };
  Clock.prototype.offsetNow = function (k) {
    var best = null, last = null;
    for (var i = 0; i < this.s.length; i++) {
      var x = this.s[i];
      if (x.k >= k - 100 && x.k <= k + WINDOW_MS && (best === null || x.hi < best)) best = x.hi;
      if (x.k <= k && (!last || x.k > last.k)) last = x;
    }
    if (best !== null) return best;
    return last ? last.hi : this.s.length ? this.s[0].hi : 0;
  };
  // how much earlier than the mapping the true time can be, ms; 2 is the floor of USB and event dispatch
  Clock.prototype.unc = function (k) { return this.kept("unc", k, this.uncNow); };
  Clock.prototype.uncNow = function (k) {
    var lo = null, hi = this.offset(k);
    this.s.forEach(function (x) { if (x.lo !== null && Math.abs(x.k - k) <= WINDOW_MS && (lo === null || x.lo > lo)) lo = x.lo; });
    return lo === null ? 10 : Math.max(2, hi - lo);
  };

  // ---- PD words ---------------------------------------------------------------------------------------------------------
  function num(v) { return Number(v.toFixed(2)).toString(); }
  // one PDO word through k2proto's decoder, which it exports only inside decodeEprInfo (positions 8 and up)
  function decodeWord(w) {
    var p = new Uint8Array(36);
    p[3] = 8;
    new DataView(p.buffer).setUint32(32, w >>> 0, true);
    return P.decodeEprInfo(p).pdos[0] || null;
  }
  function pdoText(w) {
    var d = decodeWord(w);
    if (!d) return "?";
    if (d.type === "fixed") return "fixed " + num(d.min_mv / 1000) + " V " + num(d.max_ma / 1000) + " A";
    if (d.type === "battery") return "battery " + num(d.min_mv / 1000) + "-" + num(d.max_mv / 1000) + " V " + num(d.max_mw / 1000) + " W";
    if (d.type === "avs") return ((w >>> 28) & 3) === 1 ? "EPR AVS " + num(d.min_mv / 1000) + "-" + num(d.max_mv / 1000) + " V " + num(d.max_mw / 1000) + " W"
      : "SPR AVS 9-20 V " + num(d.max_ma / 1000) + " A";
    return d.type + " " + num(d.min_mv / 1000) + "-" + num(d.max_mv / 1000) + " V " + num(d.max_ma / 1000) + " A";
  }
  function offerTexts(words) { return words.filter(Boolean).map(pdoText); }
  // the largest fixed offer (or EPR AVS PDP): a PPS current times its top voltage over-states a port
  function offeredW(words) {
    var best = 0;
    words.forEach(function (w) {
      var d = w ? decodeWord(w) : null;
      if (d && (d.type === "fixed" || d.type === "battery" || (d.type === "avs" && ((w >>> 28) & 3) === 1))) best = Math.max(best, d.max_mw / 1000);
    });
    return Math.round(best * 100) / 100;
  }
  function fixedOffers(words, ceilingMv) {
    var out = [];
    words.forEach(function (w, i) {
      var d = w ? decodeWord(w) : null;
      if (d && d.type === "fixed" && d.min_mv <= ceilingMv) out.push({ pos: i + 1, mv: d.min_mv, ma: d.max_ma });
    });
    return out;
  }
  function requestOf(rdo, words) {
    var pos = rdo >>> 28, d = words[pos - 1] ? decodeWord(words[pos - 1]) : null;
    if (!d) return { pos: pos, mv: null, ma: null };
    if (d.type === "pps") return { pos: pos, mv: ((rdo >>> 9) & 0x7FF) * 20, ma: (rdo & 0x7F) * 50 };
    if (d.type === "avs") return { pos: pos, mv: ((rdo >>> 9) & 0xFFF) * 25, ma: (rdo & 0x7F) * 50 };
    return { pos: pos, mv: d.min_mv, ma: d.type === "battery" ? null : ((rdo >>> 10) & 0x3FF) * 10 };
  }
  function contractText(c) {
    if (!c) return "none";
    return c.mv ? num(c.mv / 1000) + " V" + (c.ma ? " " + num(c.ma / 1000) + " A" : "") : "PDO " + c.pos;
  }
  function sameContract(a, b) { return !a || !b ? a === b : a.pos === b.pos && a.mv === b.mv && a.ma === b.ma; }
  function u32le(hex, at) {
    var b = function (i) { return parseInt(hex.substr(at + 2 * i, 2), 16); };
    return (b(0) | b(1) << 8 | b(2) << 16 | b(3) << 24) >>> 0;
  }

  // ---- one port's events ------------------------------------------------------------------------------------------------
  // Events and VBUS samples in K2 ms, each with the boot it belongs to; clocks[boot] maps them.
  function Track() {
    this.clocks = [new Clock()];
    this.events = [];
    this.vbus = [];
    this.spans = [];               // [from, to] page ms the K2 was connected; to = null while it is
    this.words = [];               // the charger's list now (positions kept)
    this.epr = null;               // {spr, words}: the last EPR list and the SPR list it belongs to
    this.cable = undefined;        // the cable the port presents, as last read
    this.contract = null;
    this.pending = null;
    this.eprMode = false;
    this.ext = null;
    this.freshCaps = null;         // k of the last list that a Request answers by itself (changed, or the first one)
    this.gap = false;              // the port went dark: the next list is news even when it is the same
    this.off = null;               // K2 ms the plug went (the CC record or pd detach): its VBUS falling then is no cut
    this.revision = 0;
  }
  Track.prototype.boot = function () { return this.clocks.length - 1; };
  Track.prototype.clock = function () { return this.clocks[this.boot()]; };
  Track.prototype.emit = function (k, ev, more) {
    var e = { k: k, boot: this.boot(), ev: ev };
    for (var key in more) e[key] = more[key];
    this.events.push(e);
    if (this.events.length > 4000) this.events.splice(0, 500);
    this.revision++;
    return e;
  };
  Track.prototype.sample = function (k, mv) {
    var last = this.vbus[this.vbus.length - 1];
    if (last && last.boot === this.boot()) {
      if (last.mv >= DARK_MV && mv < DARK_MV) { this.gap = true; if (this.off === null) this.emit(k, "vbus_cut", { mv: mv }); }
      else if (last.mv < DARK_MV && mv >= DARK_MV) this.emit(k, "vbus_back", { mv: mv });
    }
    this.vbus.push({ k: k, boot: this.boot(), mv: mv });
    if (this.vbus.length > 20000) this.vbus.splice(0, 4000);
    this.revision++;
  };
  Track.prototype.offers = function (k, words) {
    var old = offerTexts(this.words), now = offerTexts(words);
    var bit = !!(words[0] & EPR_BIT), flipped = this.words.length > 0 && !!(this.words[0] & EPR_BIT) !== bit;
    var changed = old.join() !== now.join() || flipped, news = changed || this.gap || !this.words.length;
    this.gap = false;
    if (news) {
      this.freshCaps = k;
      this.emit(k, "offers", { old: changed ? old : [], new: now, old_w: offeredW(this.words), new_w: offeredW(words), epr_bit: flipped ? bit : null });
    } else this.emit(k, "caps", {});
    this.words = words.slice();
  };
  // a new boot of the same port: the K2 clock restarted and everything it held is gone
  Track.prototype.reboot = function (k) {
    this.clocks.push(new Clock());
    this.words = []; this.contract = null; this.pending = null; this.eprMode = false; this.ext = null; this.freshCaps = null; this.off = null;
    this.epr = null; this.cable = undefined;
    this.emit(k, "reboot", {});
  };
  // One Black Box record as P.parseBbRecords gives it, at K2 ms k.
  Track.prototype.record = function (k, r) {
    // an action's own moment: the K2's first register write, plug or VBUS record after the command (an attach writes its Rd)
    if (this.mark && k >= this.mark.sent - 5 && (r.type === "reg" || r.kind === "cc" || r.kind === "vbus")) { this.mark.k = k; this.mark = null; }
    if (r.kind === "vbus") { this.sample(k, r.mv); return; }
    if (r.kind === "cc") {
      if (r.attach) { this.off = null; this.emit(k, "attached", {}); } else this.unplug(k, {});
      this.freshCaps = r.attach ? k : null;
      return;
    }
    if (r.kind === "reset") {
      if (r.name.indexOf("hard") === 0) { this.emit(k, "hard_reset", { text: r.name }); this.eprMode = false; this.pending = null; this.freshCaps = k; this.drop(k); }
      else this.emit(k, "soft_reset", { text: r.name });
      return;
    }
    if (r.type === REPEAT_TYPE) { this.emit(k, "caps", {}); return; }
    if (r.type === "sink") {
      var state = parseInt(r.hex.substr(0, 2), 16);
      if (state === 7 && this.pending) { this.emit(k, "request_refused", { pos: this.pending.pos, mv: this.pending.mv }); this.pending = null; }
      return;
    }
    if (r.kind !== "msg" || !r.sop) return;
    if (r.dir === "rx") this.rx(k, r); else this.tx(k, r);
  };
  Track.prototype.rx = function (k, r) {
    var type = r.header & 0x1F;
    if (r.header & 0x8000) { if (type === 17) this.extended(k, r); return; }
    if (r.name === "Source_Capabilities") { this.eprMode = false; if (r.objects.length) this.spr(k, r.objects); }
    else if (r.name === "PS_RDY" && this.pending) {
      var next = this.pending, was = this.contract;
      this.pending = null;
      this.contract = next;
      this.emit(k, !was ? "contract_made" : sameContract(was, next) ? "contract_kept" : "contract_changed", { pos: next.pos, mv: next.mv, ma: next.ma });
    } else if ((r.name === "Reject" || r.name === "Wait") && this.pending) {
      this.emit(k, "request_refused", { pos: this.pending.pos, mv: this.pending.mv });
      this.pending = null;
    } else if (r.name === "EPR_Mode" && r.objects.length) {
      var action = r.objects[0] >>> 24;
      if (action === 3 || action === 5) this.eprMode = action === 3;
    }
  };
  // The SPR list; the EPR offers read for that very list stay listed beside it.
  Track.prototype.spr = function (k, objects) {
    var held = this.epr;
    if (held && held.spr.join() !== objects.join()) held = this.epr = null;
    this.offers(k, held ? held.words : objects);
  };
  // the whole EPR list: positions 1-7 repeat the SPR one (zero padded), the EPR offers start at 8
  Track.prototype.eprList = function (k, words) {
    this.epr = words.length > 7 ? { spr: words.slice(0, 7).filter(Boolean), words: words.slice() } : null;
    this.offers(k, words);
  };
  // EPR_Source_Capabilities arrives in chunks: [extended header u16][bytes], the Request Chunk bit marks our asks
  Track.prototype.extended = function (k, r) {
    var data = r.hex.slice(6, -8);
    if (data.length < 4) return;
    var head = parseInt(data.substr(0, 2), 16) | parseInt(data.substr(2, 2), 16) << 8;
    if (head & 0x0400) return;
    var chunk = (head >> 11) & 15, size = head & 0x1FF;
    if (chunk === 0) this.ext = "";
    if (this.ext === null) return;
    this.ext += data.slice(4);
    if (this.ext.length < 2 * size || !size) return;
    var words = [];
    for (var i = 0; i + 4 <= size; i += 4) words.push(u32le(this.ext, 2 * i));
    this.ext = null;
    this.eprList(k, words);   // in EPR mode, and the K2's informational read in SPR mode
  };
  Track.prototype.tx = function (k, r) {
    if ((r.name !== "Request" && r.name !== "EPR_Request") || !r.objects.length) return;
    var req = requestOf(r.objects[0], this.words), now = this.pending || this.contract;
    // own = the K2 or its user asked for another level; the answer to a new list, a plug or a reset is not
    var own = !!now && (now.pos !== req.pos || now.mv !== req.mv) && !(this.freshCaps !== null && k - this.freshCaps < 300);
    this.pending = req;
    this.emit(k, "request", { pos: req.pos, mv: req.mv, ma: req.ma, own: own });
  };
  // the CC record and the answer to pd detach both say it: one event
  Track.prototype.unplug = function (k, more) {
    if (this.off === null || Math.abs(k - this.off) > 2000) this.emit(k, "detached", more);
    this.off = k;
    this.forget();
  };
  Track.prototype.drop = function (k) {
    if (this.contract) { this.contract = null; this.emit(k, "contract_dropped", {}); }
  };
  Track.prototype.forget = function () {
    var k = this.events.length ? this.events[this.events.length - 1].k : 0;
    this.gap = true; this.pending = null; this.eprMode = false; this.words = []; this.epr = null; this.drop(k);
  };

  // ---- the changes ------------------------------------------------------------------------------------------------------
  // ports = [{id, name, events: [{t, unc, ev, ...}], vbus: [{t, mv}]}], actions = [{id, what, t, unc, mv}]; all t in page ms.
  function lastBefore(list, t, ok) {
    for (var i = list.length - 1; i >= 0; i--) if (list[i].t < t && (!ok || ok(list[i]))) return list[i];
    return null;
  }
  var CONTRACTS = ["contract_made", "contract_changed", "contract_kept"];
  function isContract(e) { return CONTRACTS.indexOf(e.ev) >= 0; }
  function contractAt(events, t) {
    var e = lastBefore(events, t, function (x) { return isContract(x) || x.ev === "contract_dropped" || x.ev === "reboot"; });
    return e && isContract(e) ? { pos: e.pos, mv: e.mv, ma: e.ma } : null;
  }
  function offeredAt(events, t) {
    var e = lastBefore(events, t, function (x) { return x.ev === "offers" || x.ev === "vbus_cut" || x.ev === "reboot" || x.ev === "detached"; });
    return e && e.ev === "offers" ? e.new_w : null;
  }
  function mvAt(vbus, t) { var s = lastBefore(vbus, t); return s ? s.mv : null; }
  // The time VBUS was dark inside (from, to]: {ms, open} with open = still dark at the end.
  function darkIn(vbus, from, to) {
    var mv = mvAt(vbus, from), since = mv !== null && mv < DARK_MV ? from : null, ms = 0;
    for (var i = 0; i < vbus.length; i++) {
      var s = vbus[i];
      if (s.t < from || s.t > to) continue;
      if (s.mv < DARK_MV) { if (since === null) since = s.t; }
      else if (since !== null) { ms += s.t - since; since = null; }
    }
    return { ms: ms + (since === null ? 0 : to - since), open: since !== null };
  }
  // VBUS that went down after from and came back before to, without going under 4 V: {low_mv, at_ms (after t0), ms, res_ms}.
  // A level that stays down is no dip, and what goes under 4 V before it came back belongs to the cut.
  function dipIn(vbus, level, from, to, t0) {
    var floor = level - Math.max(DIP_MV, level * DIP_PART), since = null, at = null, low = level, total = 0;
    for (var i = 0; i < vbus.length; i++) {
      var s = vbus[i];
      if (s.t < from || s.t > to) continue;
      if (s.mv < DARK_MV) break;
      if (s.mv < floor) {
        if (since === null) since = s.t;
        low = Math.min(low, s.mv);
      } else if (since !== null) {
        total += s.t - since;
        if (at === null) at = since;
        since = null;
      }
    }
    return total ? { low_mv: low, at_ms: Math.max(0, Math.round(at - t0)), ms: Math.round(total), res_ms: VBUS_RES_MS } : null;
  }
  // The first sample that left the level for good, or went up and out of it: a dip that came back is not one.
  function movedAt(vbus, level, from, to) {
    var th = Math.max(LEVEL_MV, level * LEVEL_PART), seen = vbus.filter(function (s) { return s.t >= from && s.t <= to; });
    var stays = seen.length > 0 && level - seen[seen.length - 1].mv > th;
    return seen.filter(function (s) { return s.mv - level > th || (stays && level - s.mv > th); })[0];
  }
  function triggerText(what, mv, cable) {
    if (what === "cable") return cable === null ? "takes its cable away" : "presents " + cableLabel(cable);
    var v = mv ? " " + num(mv / 1000) + " V" : "";
    return what === "attach" ? "attaches" : what === "detach" ? "detaches" : what === "release" ? "releases to 5 V" : "requests" + v;
  }
  function triggersOf(ports, actions) {
    var out = actions.map(function (a) { return { id: a.id, what: a.what, mv: a.mv, cable: a.cable, t: a.t, unc: a.unc, action: true }; });
    var cands = [];
    ports.forEach(function (p) {
      p.events.forEach(function (e) {
        var what = e.ev === "attached" ? "attach" : e.ev === "detached" ? "detach" : e.ev === "request" && e.own ? (e.mv === 5000 ? "release" : "request") : null;
        if (what) cands.push({ id: p.id, what: what, mv: e.mv, t: e.t, unc: e.unc, action: false });
      });
    });
    cands.sort(function (a, b) { return a.t - b.t; });
    cands.forEach(function (c) {
      var covered = out.some(function (o) {
        var d = c.t - o.t;
        if (o.id === c.id) return o.action && d > -500 && d < REACTION_MS;
        return d > -(o.unc + c.unc) && d < REACTION_MS;
      });
      if (!covered) out.push(c);
    });
    return out.sort(function (a, b) { return a.t - b.t; });
  }
  function measure(port, trig, end) {
    var from = trig.t - trig.unc, own = port.id === trig.id;
    var inside = port.events.filter(function (e) { return e.t > from && e.t <= end; });
    var before = contractAt(port.events, from), after = contractAt(port.events, end + 0.001);
    var level = mvAt(port.vbus, from), on = level !== null && level >= DARK_MV;
    var res = { id: port.id, role: own ? "self" : "other", method: "nothing", react_ms: null, renegotiate_ms: null, total_ms: null,
                dark_ms: null, dark_open: false, before_w: offeredAt(port.events, from), after_w: offeredAt(port.events, end + 0.001),
                dip: null, before: before, after: after, react_res_ms: null, renegotiate_res_ms: null,
                lost: inside.some(function (e) { return e.ev === "lost" || e.ev === "link_lost"; }) };
    // a port with no VBUS before the cause was not in use
    if (!own && !on) { res.method = "not in use"; return res; }
    var first = null, how = null;        // the earliest effect, and the resolution of its time
    // of two at one moment the message's time stamp bounds it closer than the VBUS record
    function effect(t, unc) {
      if (t === undefined) return;
      if (first === null || t < first - 1) { first = t; how = unc; }
      else if (t <= first + 1) { first = Math.min(first, t); how = Math.min(how, unc); }
    }
    var list = inside.filter(function (e) { return e.ev === "offers" || e.ev === "caps"; })[0];
    var reset = inside.filter(function (e) { return e.ev === "hard_reset"; })[0];
    var gone = inside.filter(function (e) { return e.ev === "detached"; })[0];
    if (list) effect(list.t, list.unc);
    if (reset) effect(reset.t, reset.unc);
    var leaving = own && trig.what === "detach";
    if (gone && !leaving) effect(gone.t, gone.unc);
    var cut = on && !leaving && port.vbus.filter(function (s) { return s.t >= trig.t && s.t <= end && s.mv < DARK_MV; })[0];
    if (cut) effect(cut.t, VBUS_RES_MS);
    // a new list, a Hard Reset or a cut is the reaction; VBUS moving before it is not
    if (level !== null && (own || first === null)) {
      var moved = movedAt(port.vbus, level, trig.t, end);
      if (moved) effect(moved.t, VBUS_RES_MS);
    }
    var contracts = inside.filter(function (e) { return isContract(e) || e.ev === "contract_dropped"; });
    if (own) {
      contracts.forEach(function (e) { effect(e.t, e.unc); });
      inside.forEach(function (e) { if (e.ev === "attached" || e.ev === "vbus_back") effect(e.t, e.unc); });
    } else if (first === null && contracts[0] && contracts[0].ev === "contract_dropped") effect(contracts[0].t, contracts[0].unc);
    // a port that detaches or re-attaches by its own command is dark on purpose
    var dark = on && !(own && (trig.what === "detach" || trig.what === "cable")) ? darkIn(port.vbus, trig.t, end) : null;
    var isDark = !!dark && (dark.ms > 0 || dark.open);
    if (isDark) { res.dark_ms = Math.round(dark.ms); res.dark_open = dark.open; }
    if (leaving) { res.method = "own detach"; return res; }
    if (on) res.dip = dipIn(port.vbus, level, trig.t, end, trig.t);
    if (first !== null) {
      res.react_ms = Math.max(0, Math.round(first - trig.t));
      res.react_res_ms = Math.round(how + trig.unc);
      var held = inside.filter(function (e) { return (e.ev === "contract_made" || e.ev === "contract_changed") && e.t >= first; });
      var done = held.length ? held[held.length - 1] : inside.filter(function (e) { return e.ev === "contract_kept" && e.t >= first; })[0];
      if (done) {
        res.renegotiate_ms = Math.max(0, Math.round(done.t - first));
        res.renegotiate_res_ms = how === VBUS_RES_MS ? VBUS_RES_MS : 1;
      }
      res.total_ms = res.react_ms + (res.renegotiate_ms || 0);
    }
    var changed = on && after !== null && !(before && before.mv === after.mv && before.ma === after.ma);
    if (reset) res.method = "Hard Reset";
    else if (isDark) res.method = gone ? "supply cut, Rp gone" : "supply cut";
    else if (own) res.method = OWN[trig.what];
    else if (first === null) res.method = res.dip ? DIP : "nothing";
    else if (!list) res.method = "VBUS moved, no new list";
    else res.method = changed || (before && !after) ? "new list, contract changed" : "new list, contract kept";
    res.refused = own && inside.some(function (e) { return e.ev === "request_refused"; });   // the method stays the PC tool's word
    return res;
  }
  function analyze(ports, actions, now) {
    var trig = triggersOf(ports, actions), names = {};
    ports.forEach(function (p) { names[p.id] = p.name; });
    return trig.map(function (t, i) {
      var limit = Math.min(t.t + CHANGE_MS, i + 1 < trig.length ? trig[i + 1].t - trig[i + 1].unc : Infinity);
      var end = Math.min(limit, now);
      var units = ports.map(function (p) { return measure(p, t, end); });
      return { n: i + 1, t: t.t, unc_ms: Math.round(t.unc), id: t.id, what: t.what, mv: t.mv || null, source: t.action ? "page" : "K2",
               title: names[t.id] + " " + triggerText(t.what, t.mv, t.cable), open: now < limit, units: units,
               attached: ports.filter(function (p) {
                 var mv = mvAt(p.vbus, end + 0.001), plug = lastBefore(p.events, end + 0.001, function (e) { return e.ev === "attached" || e.ev === "detached"; });
                 return mv !== null && mv >= DARK_MV && !(plug && plug.ev === "detached");
               }).map(function (p) { return p.id; }) };
    });
  }
  // What each port was offered for every set of attached ports seen: the newest settled change of a set wins.
  function sharing(changes) {
    var by = {}, order = [];
    changes.forEach(function (c) {
      if (c.open || !c.attached.length) return;
      var key = c.attached.join("+");
      if (!by[key]) order.push(key);
      var w = {};
      c.units.forEach(function (u) { if (c.attached.indexOf(u.id) >= 0) w[u.id] = u.after_w; });
      by[key] = { ids: c.attached.slice(), w: w, seen: by[key] ? by[key].seen + 1 : 1 };
    });
    return order.sort(function (a, b) { return by[a].ids.length - by[b].ids.length || (a < b ? -1 : 1); }).map(function (k) { return by[k]; });
  }

  // ---- one K2 ---------------------------------------------------------------------------------------------------------
  function Unit(transport, device, env) {
    var self = this;
    this.env = env;
    this.transport = transport;
    this.device = device;
    this.link = new P.Link(transport, { timeoutMs: env.timeoutMs });
    this.k2 = new P.K2Remote(this.link);
    this.track = null;
    this.info = null;
    this.state = null;
    this.status = null;
    this.has = { detach: false, cable: false, trace: false, lease: true, power: true };
    this.cable = undefined;          // null, a built-in id, "saved:N" or "other"; undefined = the firmware has no port cable
    this.asked = false;
    this.seq = null;
    this.wire = -1e9;                // page ms of the last PD or VBUS record
    this.due = {};
    this.polled = -1e9;
    this.running = null;
    this.closed = false;
    this.lastError = "";
    this.early = [];
    this.sent = {};                  // request number -> {cmd, at}: answers to anything else belong to another program
    this.foreign = [];               // page ms of those
    var once = this.link._once.bind(this.link);
    this.link._once = function (cmd, payload, o) {
      var p = once(cmd, payload, o);
      self.sent[self.link.seq] = { cmd: cmd, at: env.now() };
      return p;
    };
    var feed = this.link.feed.bind(this.link);
    this.link.feed = function (raw) {
      if (raw.length && raw[0] === TRACE_SYNC) { self.trace(raw, env.now()); return; }
      self.heard = env.now();
      if (P.classify(raw) === "response") {
        var own = self.sent[raw[3]];
        if (!own || own.cmd !== raw[2] || self.heard - own.at > OWN_MS) self.foreign = self.foreign.concat(self.heard).slice(-FOREIGN);
      }
      feed(raw);
    };
  }
  // every program that has the K2 open gets every answer: some that this page did not ask for = another program drives it too
  Unit.prototype.shared = function () { return this.foreign.length === FOREIGN && this.env.now() - this.foreign[0] < SHARED_MS; };
  // the K2's millis now, from the last ping
  Unit.prototype.k2Now = function () { return this.info.uptime_ms + (this.env.now() - this.pingedAt); };
  Unit.prototype.ping = async function () {
    var t0 = this.env.now();
    var p = await this.link.call(P.CMD.PING), t1 = this.heard;
    var up = new DataView(p.payload.buffer, p.payload.byteOffset).getUint32(1, true);
    return { up: up, sent: t0, got: t1 };
  };
  Unit.prototype.sync = async function () {
    var s = await this.ping();
    if (this.info && s.up + 2000 < this.k2Now()) {   // the K2 restarted under us
      this.track.reboot(s.up);
      this.info.uptime_ms = s.up; this.pingedAt = s.got;
      this.track.clock().add(s.up, s.got - s.up, s.sent - s.up - 1);
      await this.begin();
      return;
    }
    this.info.uptime_ms = s.up; this.pingedAt = s.got;
    this.track.clock().add(s.up, s.got - s.up, s.sent - s.up - 1);
  };
  // one 0xA7 report
  Unit.prototype.trace = function (raw, at) {
    var kind = raw[1], seq = raw[2], len = raw[3];
    if (!this.track || !this.info) { if (this.early.length < 200) this.early.push([raw.slice(), at]); return; }
    if (this.seq !== null && seq !== ((this.seq + 1) & 255) && kind !== 1) this.track.emit(this.k2Now(), "lost", {});
    this.seq = seq;
    if (kind === TRACE_END) { this.due.restart = true; return; }
    if (kind === TRACE_LOST) { this.track.emit(this.k2Now(), "lost", {}); return; }
    if (kind !== TRACE_DATA || len <= 4) return;
    var body = raw.slice(8, 4 + len);
    var recs = P.parseBbRecords(body);
    if (!recs.length) return;
    var t0 = (body[2] | body[3] << 8 | body[4] << 16 | body[5] << 24) >>> 0;
    var ref = this.k2Now() * 1000, last = 0;
    for (var i = 0; i < recs.length; i++) {
      var us = (t0 + recs[i].t_us) >>> 0;
      us += Math.round((ref - us) / 4294967296) * 4294967296;   // the u32 microseconds wrap every 71 minutes
      last = us / 1000;
      if (recs[i].kind === "msg" || recs[i].kind === "vbus" || recs[i].kind === "cc" || recs[i].kind === "reset") this.wire = at;
      this.track.record(last, recs[i]);
    }
    this.track.clock().add(last, at - last);
  };
  Unit.prototype.startTrace = async function () {
    this.seq = null;
    try {
      await this.link.call(CMD_TRACE_HID, [TH_START, 0, TRACE_TIMEOUT_MS & 255, TRACE_TIMEOUT_MS >> 8]);
      this.has.trace = true;
    } catch (e) {
      if (!(e instanceof P.RemoteError)) throw e;
      this.has.trace = false;
    }
  };
  // what a fresh connection reads once: the state, the offered list, the contract, then the trace stream
  Unit.prototype.begin = async function () {
    var tr = this.track, st = await this.k2.state(), status = await this.pd();
    var words = [], list = await this.k2.pdos();
    list.pdos.forEach(function (d) { words.push(d.raw); });
    var spr = words.slice();
    if (list.num_pdos) {
      try {
        var epr = await this.k2.eprInfo();
        if (epr.ok && epr.raw_pdos.length > 7) { words = epr.raw_pdos.slice(); tr.epr = { spr: spr, words: words }; }
      } catch (e) { if (!(e instanceof P.RemoteError || e instanceof P.FrameError)) throw e; }
    }
    this.state = st;
    var k = this.k2Now();
    tr.sample(k, st.vbus_mv);
    if (words.length && st.vbus_mv >= DARK_MV) tr.offers(k, words);
    var c = status.contract || (status.state === "ready" && status.pos ? { mv: status.mv, ma: status.ma } : null);
    if (c && words.length) {
      tr.contract = { pos: status.pos, mv: c.mv, ma: c.ma };
      tr.emit(k, "contract_made", { pos: status.pos, mv: c.mv, ma: c.ma, seen: true });
    }
    await this.startTrace();
  };
  Unit.prototype.pd = async function () {
    var p = (await this.link.call(P.CMD.PD_TRIGGER_STATUS)).payload;
    this.has.detach = p.length >= DETACH_LEN;
    this.status = P.decodePdTrigger(p);
    this.status.detached = this.has.detach && !!p[DETACH_LEN - 1];
    this.cable = cableOf(p);
    this.has.cable = this.cable !== undefined;
    this.asked = !!p[STATUS_ASKED];
    var tr = this.track;
    if (tr && tr.cable !== this.cable) {
      if (tr.cable !== undefined) tr.emit(this.k2Now(), "cable", { cable: this.cable });
      tr.cable = this.cable;
    }
    return this.status;
  };
  Unit.prototype.inline = function () { return !!(this.state && this.state.link && this.state.link.inline); };
  Unit.prototype.attached = function () { return !!(this.state && this.state.active_cc && !(this.status && this.status.detached)); };
  Unit.prototype.words = function () { return this.track.words; };
  Unit.prototype.ceilingMv = function () { return P.requestCeilingMv(this.info && this.info.monitor); };
  // One pass of the readout polls. quiet = a negotiation runs somewhere: only the keepalive and the clock go on.
  Unit.prototype.poll = async function (quiet) {
    var now = this.env.now(), self = this;
    function due(key) {
      if (now - (self.due[key] === undefined ? -1e9 : self.due[key]) < POLL[key]) return false;
      self.due[key] = now;
      return true;
    }
    if (this.due.restart) { this.due.restart = false; await this.startTrace(); }
    if (this.has.trace && due("keep")) await this.link.call(CMD_TRACE_HID, [TH_KEEP]);
    if (due("ping")) await this.sync();
    if (quiet && now - this.polled < BUSY_MAX_MS) return;
    if (due("state")) {
      this.polled = now;
      this.state = await this.k2.state();
      if (!this.has.trace) this.track.sample(this.k2Now(), this.state.vbus_mv);
    }
    if (due("pd")) await this.pd();
  };
  Unit.prototype.tick = function (quiet) {
    var self = this;
    if (this.closed || this.running) return this.running || Promise.resolve();
    this.running = this.poll(quiet).then(function () { self.lastError = ""; }, function (e) { self.lastError = e.message; })
      .then(function () { self.running = null; });
    return this.running;
  };
  Unit.prototype.close = async function (stop) {
    this.closed = true;
    if (stop && this.has.trace) { try { await this.link.call(CMD_TRACE_HID, [TH_STOP]); } catch (e) { /* gone already */ } }
    this.link.abort(new Error("closed"));
    try { await this.transport.close(); } catch (e) { /* unplugged */ }
  };

  // ---- the slots --------------------------------------------------------------------------------------------------------
  // env: now() in page ms, sleep(ms), random(), timeoutMs, names, cables and serials (what each slot had last time)
  function Rig(env) {
    env = env || {};
    this.env = { now: env.now || function () { return performance.now(); },
                 sleep: env.sleep || function (ms) { return new Promise(function (r) { setTimeout(r, ms); }); },
                 random: env.random || Math.random, timeoutMs: env.timeoutMs === undefined ? 1500 : env.timeoutMs };
    this.t0 = null;
    this.actions = [];
    this.slots = [];
    for (var i = 0; i < MAX_SLOTS; i++)
      this.slots.push({ id: String(i + 1), name: (env.names && env.names[i]) || "", cable: env.cables && typeof env.cables[i] === "number" ? env.cables[i] : null,
                        serial: (env.serials && env.serials[i]) || null, known: false,
                        unit: null, track: null, sig: null, info: null, confirmed: 0, doubt: false });
    this.queue = Promise.resolve();
  }
  Rig.prototype.nameOf = function (s) { return s.name || "K2 " + ((s.info && s.info.serial) || s.id); };
  Rig.prototype.slot = function (id) { return this.slots[Number(id) - 1]; };
  function sigOf(info) { return [info.hw, info.monitor, info.git].join(" "); }
  // Is the K2 behind `u` already in a slot? Its serial says. Firmware without one: a random lease length set on the new
  // link and read on the old ones, since those K2s all report serial 0001 and the browser hides the USB port.
  Rig.prototype.duplicate = async function (u) {
    var live = this.slots.filter(function (s) { return s.unit; });
    for (var i = 0; i < live.length; i++) if (live[i].unit.device === u.device) return live[i];
    if (u.info.serial) return live.filter(function (s) { return s.info.serial === u.info.serial; })[0] || null;
    live = live.filter(function (s) { return !s.info.serial; });
    if (!live.length) return null;
    var mark = 31 + Math.floor(this.env.random() * 29);
    try { await u.k2.lease(mark); }
    catch (e) {
      if (!(e instanceof P.RemoteError)) throw e;
      u.has.lease = false;   // no lease: a K2 booted within 0.3 s of one in a slot, same build, is taken for it
      return live.filter(function (s) { return sigOf(s.info) === sigOf(u.info) && Math.abs(s.unit.k2Now() - u.k2Now()) < 300; })[0] || null;
    }
    var hit = null;
    for (var j = 0; j < live.length && !hit; j++) {
      try { if ((await live[j].unit.k2.lease()).length_s === mark) hit = live[j]; }
      catch (e) { if (!(e instanceof P.RemoteError || e instanceof P.RemoteTimeout)) throw e; }
    }
    await u.k2.lease(0);
    return hit;
  };
  // Connects one device into slot `want` (or the slot it belonged to, or the first free one). Resolves {slot} or {error}.
  // One at a time: two half-made connections could not see each other in the duplicate check.
  Rig.prototype.connect = function (transport, device, want) {
    var self = this;
    var p = this.queue.then(function () { return self._connect(transport, device, want); });
    this.queue = p.catch(function () {});
    return p;
  };
  Rig.prototype._connect = async function (transport, device, want) {
    var held = this.slots.filter(function (s) { return s.unit && s.unit.device === device; })[0];
    if (held) return { error: "This K2 is in slot " + held.id + " already.", duplicate: held };
    var u = null;
    try {
      if (transport.open) await transport.open();
      else if (!device.opened) await device.open();
      u = new Unit(transport, device, this.env);
      var s = await u.ping();
      u.info = await u.k2.ping();
      u.info.uptime_ms = s.up; u.pingedAt = s.got;
      var dup = await this.duplicate(u);
      if (dup) { await u.close(false); return { error: "This K2 is in slot " + dup.id + " already.", duplicate: dup }; }
      var slot = this.pick(u, want);
      if (!slot) { await u.close(false); return { error: "All three slots are in use." }; }
      var serial = u.info.serial || null;
      var another = !!(serial && slot.serial && slot.serial !== serial);   // the slot remembers a different K2
      var known = !!serial && slot.serial === serial;
      var same = slot.track && !another && slot.sig === sigOf(u.info);
      var continued = same && Math.abs(slot.upAt + (this.env.now() - slot.seenAt) - u.k2Now()) < 2000;
      // two K2s of one hardware and build look the same unless the slot knows their serials: after both went away, or on a
      // fresh page with names, check them
      var twins = this.slots.filter(function (x) { return x !== slot && !x.known && x.sig === sigOf(u.info); }), doubt = false;
      var sure = continued || known;
      if (!sure && slot.track) doubt = twins.some(function (x) { return !x.unit || x.doubt; });
      else if (!sure && twins.length && twins.concat(slot).some(function (x) { return x.name; })) {
        doubt = true;
        twins.forEach(function (x) { x.doubt = true; });
      }
      if (!continued) slot.confirmed = 0;
      var track = slot.track || new Track();
      if (slot.track && !continued) track.reboot(s.up);
      slot.doubt = doubt;
      if (serial) this.slots.forEach(function (x) { if (x !== slot && x.serial === serial) { x.serial = null; x.known = false; } });
      slot.serial = serial; slot.known = known;
      slot.unit = u; slot.track = track; slot.info = u.info; slot.sig = sigOf(u.info);
      u.track = track;
      track.clock().add(s.up, s.got - s.up, s.sent - s.up - 1);
      if (this.t0 === null) this.t0 = this.env.now();
      track.spans.push([this.env.now(), null]);
      if (track.spans.length > 1) track.emit(u.k2Now(), "link_back", {});
      await u.begin();
      u.early.splice(0).forEach(function (x) { u.trace(x[0], x[1]); });
      // a cable set elsewhere: the slot shows what the port presents
      if (typeof u.cable === "string" || typeof u.cable === "number") slot.cable = u.cable;
      else if (typeof slot.cable === "string") slot.cable = null;
      return { slot: slot };
    } catch (e) {
      if (u) await this.lose(u.device);
      try { await transport.close(); } catch (x) { /* never opened */ }
      return { error: e && e.name === "BootloaderDetected" ? "This K2 is in its bootloader." : (e && e.message) || String(e) };
    }
  };
  Rig.prototype.pick = function (u, want) {
    if (want) { var w = this.slot(want); if (!w.unit) return w; }
    var sig = sigOf(u.info), now = this.env.now(), serial = u.info.serial;
    var free = this.slots.filter(function (s) { return !s.unit; });
    var known = serial && free.filter(function (s) { return s.serial === serial; })[0];
    if (known) return known;
    var mine = free.filter(function (s) { return s.sig === sig && !(serial && s.serial); });
    // a K2 that did not restart says which slot it was by its uptime
    mine.sort(function (a, b) { return Math.abs(a.upAt + now - a.seenAt - u.k2Now()) - Math.abs(b.upAt + now - b.seenAt - u.k2Now()); });
    return mine[0] || free.filter(function (s) { return !s.sig && !s.serial; })[0] || free.filter(function (s) { return !s.sig; })[0] || free[0] || null;
  };
  // The device went away (unplug, reboot, a dead link): its slot keeps the name, the lane and the hardware it expects.
  Rig.prototype.lose = async function (device) {
    var s = this.slots.filter(function (x) { return x.unit && x.unit.device === device; })[0];
    if (!s) return null;
    var u = s.unit;
    s.unit = null;
    s.upAt = u.k2Now(); s.seenAt = this.env.now();
    var span = s.track.spans[s.track.spans.length - 1];
    if (span && span[1] === null) span[1] = this.env.now();
    s.track.emit(u.k2Now(), "link_lost", {});
    await u.close(false);
    return s;
  };
  Rig.prototype.remove = async function (id) {
    var s = this.slot(id), u = s.unit;
    s.unit = null;
    if (u) await u.close(true);   // stops the stream, then closes
    s.track = null; s.sig = null; s.info = null; s.serial = null; s.known = false; s.confirmed = 0; s.doubt = false;
    this.actions = this.actions.filter(function (a) { return a.id !== id; });
    if (!this.slots.some(function (x) { return x.track; })) this.t0 = null;
  };
  // a negotiation is running on some port
  Rig.prototype.busy = function () {
    var now = this.env.now();
    return this.slots.some(function (s) { return s.unit && now - s.unit.wire < BUSY_MS; });
  };
  Rig.prototype.tick = function () {
    var quiet = this.busy();
    return Promise.all(this.slots.filter(function (s) { return s.unit; }).map(function (s) { return s.unit.tick(quiet); }));
  };

  // ---- actions ----------------------------------------------------------------------------------------------------------
  // The reply to a cable change may come before the K2 has attached again: watch until it has. A K2 behind a real cable
  // finds it out half a second after that attach and drops the identity, so a cable is read once more. -> null or why not
  Rig.prototype.presented = async function (u, cable) {
    var there = false;
    for (var i = 0; i < 12 && !there; i++) {
      await this.env.sleep(400);          // a few polls: the K2 negotiates meanwhile
      await u.pd();
      there = u.cable === cable && !u.status.detached;
    }
    if (!there) return u.status.detached ? "The port is still detached." : "The K2 did not take the cable.";
    if (cable === null) return null;
    await this.env.sleep(1000);
    await u.pd();
    return u.cable === cable ? null : "The K2 dropped the cable. Plug the K2 straight into the charger, without a cable.";
  };
  // what: "attach" | "cable" (arg = {cable}: present it, re-attaching) | "detach" | "request" (arg = offer {pos, mv}) |
  // "release". Resolves {ok} or {error}. An attach presents the slot's cable where the firmware can.
  Rig.prototype.act = async function (id, what, arg) {
    var s = this.slot(id), u = s.unit;
    if (!u) return { error: "No K2 in this slot." };
    if (u.inline()) return { error: "Refused: a device is attached through this K2 (inline)." };
    if (what === "request" && arg.mv > u.ceilingMv()) return { error: "Above this K2's limit of " + num(u.ceilingMv() / 1000) + " V." };
    var tr = u.track, sentAt = this.env.now();
    if (what === "cable" && !u.has.cable) return { error: "This firmware cannot present a cable. Update it." };
    var cable = what === "cable" ? arg.cable : s.cable;
    var mark = { id: id, what: what, mv: what === "request" ? arg.mv : null, cable: cable, boot: tr.boot(), sent: u.k2Now(), k: null };
    u.wire = sentAt;   // hold the readout polls from the start
    try {
      if (what === "attach" || what === "cable") {
        tr.mark = mark;
        if (!u.has.cable) await u.k2.pdAttach(5000);
        else {
          // a plain attach keeps the port's cable; the byte goes along only to change it
          var change = what === "cable" || (cable !== u.cable && typeof cable !== "string");
          await u.link.call(P.CMD.PD_ATTACH, attachPayload(5000, change ? cable : undefined));
          var why = change ? await this.presented(u, cable) : null;
          if (why) { tr.mark = null; return { error: why }; }
          if (change) s.cable = cable;
          else await u.pd();
        }
      }
      else if (what === "request") await u.k2.pdRequest(arg.pos, { confirm: true });
      else if (what === "release") await u.k2.pdRelease();
      else if (what === "detach") {
        if (!u.has.detach) return { error: "This firmware has no pd detach." };
        var p = (await u.link.call(CMD_PD_DETACH)).payload;
        if (p[0] === 1) return { ok: true, note: "Detached already." };
        mark.k = new DataView(p.buffer, p.byteOffset).getUint32(1, true);
        tr.unplug(mark.k, { by: "command" });
      } else return { error: "Unknown action." };
    } catch (e) {
      tr.mark = null;
      var why = ["", "", "a device is inline", "a run or scan owns the port", "this K2 is powered from that port", "the K2 holds its Rd fixed"];
      if (what === "detach" && e instanceof P.RemoteError && e.status === P.STATUS.BUSY && why[e.payload[0]]) return { error: "Detach refused: " + why[e.payload[0]] + "." };
      // the port cable's refusals have their own words; a reason this page does not know is shown as its number
      var reason = e instanceof P.RemoteError && e.payload && e.payload.length ? e.payload[0] : 0;
      return { error: CABLE_REFUSALS[reason] || e.message + (reason >= P.PD_ERRS.length ? " (reason " + reason + ")" : "") };
    }
    this.actions.push(mark);
    if (this.actions.length > 500) this.actions.shift();
    tr.revision++;
    return { ok: true };
  };
  // Blinks the K2's screen three times and puts its backlight mode back (RAM only, nothing is saved).
  Rig.prototype.identify = async function (id) {
    var u = this.slot(id).unit, sleep = this.env.sleep;
    if (!u) return { error: "No K2 in this slot." };
    var was;
    try { was = await u.k2.power(); }
    catch (e) { return { error: e instanceof P.RemoteError ? "This firmware cannot blink its screen." : e.message }; }
    var low = was.dim_brightness * 2 <= was.brightness ? "dim" : "off";
    try {
      for (var i = 0; i < 3; i++) {
        await u.k2.power({ force: low }); await sleep(350);
        await u.k2.power({ force: "active" }); await sleep(350);
      }
    } catch (e) { return { error: e.message }; }
    finally { try { await u.k2.power({ force: was.force }); } catch (e) { /* the K2 is gone */ } }
    this.slot(id).doubt = false;
    return { ok: true };
  };
  Rig.prototype.releaseAll = function () {
    var self = this;
    var held = function (s) { return s.unit && !s.unit.inline() && !(s.unit.status && s.unit.status.detached); };
    return Promise.all(this.slots.filter(held).map(function (s) {
      return self.act(s.id, "release").then(function (r) { return { id: s.id, result: r }; });
    }));
  };

  // ---- everything in page time --------------------------------------------------------------------------------------------
  Rig.prototype.ports = function () {
    var self = this;
    return this.slots.filter(function (s) { return s.track; }).map(function (s) {
      var tr = s.track, memo = {};
      function map(x) {
        var key = x.boot + ":" + x.k, m = memo[key];
        if (!m) m = memo[key] = { t: x.k + tr.clocks[x.boot].offset(x.k), unc: tr.clocks[x.boot].unc(x.k) };
        var o = {};
        for (var n in x) o[n] = x[n];
        o.t = m.t; o.unc = m.unc;
        return o;
      }
      var byT = function (a, b) { return a.t - b.t; };
      return { id: s.id, name: self.nameOf(s), events: tr.events.map(map).sort(byT), vbus: tr.vbus.map(map).sort(byT), spans: tr.spans };
    });
  };
  Rig.prototype.actionTimes = function (ports) {
    var self = this;
    return this.actions.map(function (a) {
      var tr = self.slot(a.id).track, port = ports.filter(function (p) { return p.id === a.id; })[0];
      if (!tr || !port || !tr.clocks[a.boot]) return null;
      var clock = tr.clocks[a.boot], k = a.k;
      if (k === null && (a.what === "request" || a.what === "release")) {   // the K2's own Request is the moment
        var hit = port.events.filter(function (e) { return e.boot === a.boot && e.ev === "request" && e.k >= a.sent - 50 && e.k < a.sent + 1500; })[0];
        if (hit) k = hit.k;
      }
      var known = k !== null;
      if (!known) k = a.sent;   // no record of it: the time the command was sent
      return { id: a.id, what: a.what, mv: a.mv, cable: a.cable, t: k + clock.offset(k), unc: clock.unc(k) + (known ? 0 : 50) };
    }).filter(Boolean);
  };
  Rig.prototype.changes = function () {
    var ports = this.ports();
    return analyze(ports, this.actionTimes(ports), this.env.now());
  };
  // rig.js's input: {data, rows} with t in seconds from the first connection.
  Rig.prototype.view = function () {
    var t0 = this.t0 === null ? this.env.now() : this.t0, now = this.env.now(), ports = this.ports();
    var sec = function (t) { return (t - t0) / 1000; };
    var data = { duration_s: Math.max(sec(now), 1), units: {}, events: [] }, rows = [];
    ports.forEach(function (p) {
      data.units[p.id] = { port_name: p.name };
      p.events.forEach(function (e) {
        if (e.ev === "caps" || e.ev === "lost" || e.ev === "vbus_back" || e.ev === "soft_reset") return;
        var d = { t: Math.max(sec(e.t), 0), unit: p.id, event: e.ev, text: eventText(e) };
        ["old", "new", "old_w", "new_w", "pos", "mv", "ma", "cable"].forEach(function (n) { if (e[n] !== undefined) d[n] = e[n]; });
        data.events.push(d);
      });
      p.spans.forEach(function (span) {
        var from = span[0], to = span[1] === null ? now : span[1];
        var inside = p.vbus.filter(function (s) { return s.t >= from - 1000 && s.t <= to + 1000; });
        inside.forEach(function (s, i) {
          // the ring records changes only: the level holds until the next one
          var next = i + 1 < inside.length ? inside[i + 1].t : to;
          for (var t = s.t; t < next; t += 2000) rows.push(row(p.id, sec(t), s.mv));
          rows.push(row(p.id, sec(Math.max(next - 0.5, s.t)), s.mv));
        });
      });
    });
    data.events.sort(function (a, b) { return a.t - b.t; });
    rows.sort(function (a, b) { return a.t - b.t; });
    return { data: data, rows: rows };
  };
  function row(unit, t, mv) { return { kind: "power", unit: unit, t: Math.max(t, 0), span_ms: 0, valid: true, vbus_mv: mv, vbus_min: mv, vbus_max: mv }; }
  function eventText(e) {
    switch (e.ev) {
      case "offers": return (e.old.length ? "offers changed, " + num(e.old_w) + " W to " + num(e.new_w) + " W" : "offers listed, " + num(e.new_w) + " W") +
        (e.epr_bit === false ? "; EPR-capable bit cleared" : e.epr_bit === true ? "; EPR-capable bit set again" : "");
      case "request": return "request sent: " + contractText(e);
      case "contract_made": case "contract_changed": case "contract_kept": return e.ev.replace("_", " ") + ": " + contractText(e);
      case "vbus_cut": return "VBUS under 4 V";
      case "hard_reset": case "soft_reset": return e.text;
      case "cable": return "cable: " + cableLabel(e.cable);
      default: return e.ev.replace(/_/g, " ");
    }
  }
  // The export: every change and event, seconds from the first connection, without anything that names the computer.
  Rig.prototype.report = function () {
    var t0 = this.t0 || 0, ports = this.ports(), sec = function (t) { return Math.round((t - t0)) / 1000; };
    var changes = analyze(ports, this.actionTimes(ports), this.env.now());
    return {
      tool: "k2multi", dark_under_mv: DARK_MV, vbus_resolution_ms: VBUS_RES_MS,
      ports: this.slots.filter(function (s) { return s.track; }).map(function (s) {
        return { id: s.id, name: s.name || "K2 " + s.id, hw: s.info.hw, chip: s.info.monitor, firmware: s.info.version, trace: !s.unit || s.unit.has.trace,
                 cable: s.track.cable === undefined ? null : cableLabel(s.track.cable) };
      }),
      changes: changes.map(function (c) { var o = {}; for (var k in c) o[k] = c[k]; o.t = sec(c.t); return o; }),
      sharing: sharing(changes),
      events: [].concat.apply([], ports.map(function (p) {
        return p.events.map(function (e) {
          var o = { t: sec(e.t), unc_ms: Math.round(e.unc), port: p.id, event: e.ev };
          ["new", "new_w", "pos", "mv", "ma", "own", "text", "cable"].forEach(function (n) { if (e[n] !== undefined) o[n] = e[n]; });
          return o;
        });
      })).sort(function (a, b) { return a.t - b.t; })
    };
  };

  return { MAX_SLOTS: MAX_SLOTS, DARK_MV: DARK_MV, METHODS: METHODS, CABLES: CABLES, cableLabel: cableLabel, threeAmpOnly: threeAmpOnly, POLL: POLL, Clock: Clock, Track: Track, Rig: Rig, analyze: analyze, sharing: sharing,
           pdoText: pdoText, offeredW: offeredW, fixedOffers: fixedOffers, contractText: contractText, num: num };
});
