// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Fake K2s on the ports of one fake multi-port charger, for k2multi: each FakeK2 has the HIDDevice interface, answers the
// remote commands the page sends and streams 0xA7 Black Box reports with its own clock. Time is the world's: a test moves it
// with advance(), the browser test drives it from a real timer. Plain script: node require()s it, the page test injects it.
(function (root) {
  "use strict";
  function fixed(v, a) { return ((v * 20) << 10 | a * 100) >>> 0; }
  var FIVE = [fixed(5, 3)];
  // what a port offers without a 5 A cable: every fixed level at 3 A at most (o.needCable)
  function thin(list) { return list.map(function (w) { return (w & 0x3FF) > 300 ? (w - (w & 0x3FF) + 300) >>> 0 : w; }); }
  // the EPR list behind an EPR cable: the SPR list zero padded to seven, then 28 V 5 A and 36 V 3.9 A
  function eprOf(list) {
    var w = list.slice();
    while (w.length < 7) w.push(0);
    return w.concat([fixed(28, 5), fixed(36, 3.9)]);
  }
  // what a port offers by the ports in use: alone 100 W; with two in use port 1 keeps 65 W and port 2 drops to 30 W
  var LISTS = {
    full: FIVE.concat([fixed(9, 3), fixed(12, 3), fixed(15, 3), fixed(20, 5)]),
    high: FIVE.concat([fixed(9, 3), fixed(12, 3), fixed(15, 3), fixed(20, 3.25)]),
    low: FIVE.concat([fixed(9, 3), fixed(12, 2.5), fixed(15, 2)]),
    small: FIVE.concat([fixed(9, 2)])
  };
  function defaultRule(port, ports) {
    if (ports.length < 2) return LISTS.full;
    if (ports.length > 2 && port !== ports[0]) return LISTS.small;
    return port === ports[0] ? LISTS.high : LISTS.low;
  }

  // ---- the world: one clock, one charger --------------------------------------------------------------------------------
  function World(o) {
    o = o || {};
    this.t = 1000;
    this.tasks = [];
    this.ports = {};                  // port number -> the FakeK2 whose Rd the charger sees
    this.rule = o.rule || defaultRule;
    this.reactMs = o.reactMs === undefined ? 400 : o.reactMs;
    this.needCable = !!o.needCable;   // more than 3 A, and EPR, only behind a presented cable
    this.cut = o.cut || {};           // port -> ms of VBUS cut when its list changes
    this.reset = o.reset || {};       // port -> true: a Hard Reset when its list changes
    this.sag = o.sag || {};           // port -> mV: VBUS sags to this for 200 ms, 50 ms after a change on another port
    // a charger with a memory: charger(world, cause) -> {port: {spr, epr}} at every join, leave and request ("ask")
    this.charger = typeof o.charger === "string" ? CHARGERS[o.charger] : o.charger || null;
    this.joinMs = o.joinMs || 150;
    this.leaveMs = o.leaveMs || 1500;
    this.order = [];                  // ports in use, the first one first
    this.want = {};                   // port -> mV it asks for now, and the highest since it attached
    this.high = {};
    this.given = {};
    this.memo = {};                   // the charger's own notes
  }
  World.prototype.share = function (cause, ms, but) {
    var self = this, old = this.given;
    this.given = this.charger(this, cause);
    this.order.forEach(function (port) {
      if (port === but) return;
      var k2 = self.ports[port], g = self.given[port], text = function (x) { return JSON.stringify(x); };
      if (old[port] && text(old[port]) === text(g)) return;
      self.later(ms, function () {
        if (self.ports[port] !== k2 || self.given[port] !== g) return;
        if (self.cut[port]) k2.cut(self.cut[port], g.spr);
        else if (self.reset[port]) k2.hardReset(g.spr);
        else if (k2.eprMode && g.epr) k2.eprCaps(g.spr, g.epr, true);
        else k2.caps(g.spr);
      });
    });
  };
  World.prototype.asked = function (port, mv) {
    if (!this.charger || this.order.indexOf(port) < 0) return;
    this.want[port] = mv;
    this.high[port] = Math.max(this.high[port] || 0, mv);
    this.share("ask", this.joinMs);
  };
  World.prototype.now = function () { return this.t; };
  World.prototype.listFor = function (port) {
    var list = this.rule(port, this.inUse());
    return this.needCable && this.ports[port].cable === null ? thin(list) : list;
  };
  World.prototype.later = function (ms, fn) { this.tasks.push({ at: this.t + ms, fn: fn }); };
  World.prototype.advance = function (ms) {
    var end = this.t + ms;
    for (;;) {
      var next = null;
      for (var i = 0; i < this.tasks.length; i++) if (this.tasks[i].at <= end && (next === null || this.tasks[i].at < this.tasks[next].at)) next = i;
      if (next === null) break;
      var task = this.tasks.splice(next, 1)[0];
      this.t = Math.max(this.t, task.at);
      task.fn();
    }
    this.t = end;
  };
  World.prototype.inUse = function () { return Object.keys(this.ports).sort().map(Number); };
  World.prototype.rebalance = function (but) {
    var self = this, used = this.inUse();
    used.forEach(function (port) {
      var k2 = self.ports[port];
      if (port === but) return;
      var list = self.listFor(port);
      if (self.sag[port]) {
        self.later(50, function () { k2.vbus(self.sag[port]); });
        self.later(250, function () { k2.vbus(5000); });
      }
      if (list.join() === k2.list.join()) return;
      self.later(self.reactMs, function () {
        if (self.ports[port] !== k2) return;
        if (self.cut[port]) k2.cut(self.cut[port], list);
        else if (self.reset[port]) k2.hardReset(list);
        else k2.caps(list);
      });
    });
  };
  World.prototype.join = function (port, k2) {
    var self = this;
    this.ports[port] = k2;
    if (this.charger) {
      this.order = this.order.filter(function (p) { return p !== port; }).concat(port);
      this.want[port] = this.high[port] = 5000;
      this.share("join", this.joinMs, port);
    }
    var list = this.charger ? this.given[port].spr : this.listFor(port);
    this.later(60, function () { if (self.ports[port] === k2) k2.vbus(5000); });
    this.later(160, function () { if (self.ports[port] === k2) { k2.cc(true); k2.caps(self.charger ? self.given[port].spr : list); } });
    if (!this.charger) this.rebalance(port);
  };
  World.prototype.leave = function (port) {
    var k2 = this.ports[port];
    if (!k2) return;
    delete this.ports[port];
    this.later(30, function () { k2.vbus(0); k2.cc(false); });
    if (this.charger) {
      this.order = this.order.filter(function (p) { return p !== port; });
      delete this.want[port]; delete this.high[port]; delete this.given[port];
      if (!this.order.length) this.memo = {};
      this.share("leave", this.leaveMs);
    } else this.rebalance(port);
  };

  // ---- chargers with a rule --------------------------------------------------------------------------------------------------
  var EPR_BIT = 1 << 23;
  function offers(w, epr) {           // a list for w watts: 5, 9, 15 and 20 V at 3 A where it reaches, 5 A at 100 W
    var out = [5, 9, 15, 20].filter(function (v) { return v < 15 || w >= v * 1.5; }).map(function (v) {
      return fixed(v, Math.min(v === 20 ? 5 : 3, Math.floor(w * 100 / v) / 100));
    });
    if (epr) out[0] = (out[0] | EPR_BIT) >>> 0;
    var words = out.slice();
    while (words.length < 7) words.push(0);
    return { spr: out, epr: epr ? words.concat([fixed(28, Math.floor(epr * 100 / 28) / 100)]) : null };
  }
  // two ports share what is set when the second one plugs in, by the highest level the first one asked for until then
  function baseus(world, cause) {
    var o = world.order, out = {}, m = world.memo;
    if (cause !== "ask" || !m.split) {
      var top = world.high[o[0]];
      m.split = o.length < 2 ? null : o.length > 2 ? [offers(65), offers(35), offers(35)]
        : top > 20000 ? [offers(100, 120), offers(20)] : top > 9000 ? [offers(100), offers(40)] : [offers(70), offers(70)];
    }
    o.forEach(function (p, i) { out[p] = o.length < 2 ? offers(100, 140) : m.split[i]; });
    return out;
  }
  var CHARGERS = {
    baseus: baseus,
    even: function (world) { var out = {}; world.order.forEach(function (p) { out[p] = offers(Math.floor(60 / world.order.length)); }); return out; },
    first: function (world) { var out = {}; world.order.forEach(function (p, i) { out[p] = offers(world.order.length < 2 ? 100 : i ? 30 : 65); }); return out; },
    // what each asks for now decides, whoever came first
    live: function (world) {
      var out = {}, o = world.order, big = o.filter(function (p) { return world.want[p] > 9000; });
      o.forEach(function (p) { out[p] = offers(o.length < 2 ? 100 : big.length === 1 ? (big[0] === p ? 80 : 20) : 50); });
      return out;
    },
    apart: function (world) { var out = {}; world.order.forEach(function (p) { out[p] = offers(65); }); return out; }
  };

  // ---- one K2 ---------------------------------------------------------------------------------------------------------
  function bytes(n, v) { var o = []; for (var i = 0; i < n; i++) o.push(Math.floor(v / Math.pow(256, i)) & 255); return o; }
  function str(s) { var o = []; for (var i = 0; i < s.length; i++) o.push(s.charCodeAt(i)); return o; }
  function FakeK2(world, o) {
    o = o || {};
    this.world = world;
    this.port = o.port || 1;
    this.bootAt = world.t - (o.uptime === undefined ? 100000 : o.uptime);
    this.git = o.git || "abc1234";
    this.version = o.version || "1.5.0-9-abc1234";
    this.monitor = o.monitor || 2;
    this.hwMinor = o.minor === undefined ? 3 : o.minor;
    this.serial = o.serial || "";     // "": firmware from before the serial
    this.features = Object.assign({ detach: true, cable: true, trace: true, lease: true, power: true }, o.features);
    this.cable = null;                 // the cable the port presents: null, a built-in id, "saved:N", "other"
    this.epr = [];                     // the EPR list the K2 read on this attach
    this.takes = true;                 // false: the K2 answers Ok to a cable and keeps the old one
    this.drops = false;                // true: the K2 finds a real cable after the attach and drops the identity
    this.inline = false;
    this.refuse = {};                  // cmd -> [status, payload]
    this.vendorId = 0x0716; this.productId = 0x5060; this.productName = "Open-K2";
    this.opened = false;
    this.unplugged = false;
    this.oninputreport = null;
    this.sent = [];                    // [cmd, payload] of every request
    this.forces = [];
    this.fresh();
  }
  FakeK2.prototype.fresh = function () {
    this.list = [];
    this.mv = 0;
    this.pos = 0;
    this.held = 0;
    this.tracing = false;
    this.queue = [];
    this.seq = 0;
    this.leaseS = 30;
    this.force = 0;
    this.detached = false;
    this.cable = null;
    this.epr = [];
    this.eprMode = false;
  };
  FakeK2.prototype.millis = function () { return this.world.t - this.bootAt; };
  FakeK2.prototype.open = function () { this.opened = true; return Promise.resolve(); };
  FakeK2.prototype.close = function () { this.opened = false; this.tracing = false; return Promise.resolve(); };
  // plugged into charger port `port` (Rd on)
  FakeK2.prototype.plug = function () { this.detached = false; this.record(7, [2, 3]); this.world.join(this.port, this); };
  FakeK2.prototype.unplug = function () { this.world.leave(this.port); };
  FakeK2.prototype.reboot = function () { this.world.leave(this.port); this.bootAt = this.world.t; this.fresh(); this.unplugged = true; };
  // `to` = the handle that asked; a pushed report goes where the last request came from, as the firmware routes it
  FakeK2.prototype.deliver = function (arr, to) {
    to = to || this.route || this;
    if (this.unplugged || !to.oninputreport) return;
    var f = new Uint8Array(64);
    f.set(arr);
    to.oninputreport({ data: new DataView(f.buffer), timeStamp: this.world.t });
  };
  // a second device object on the same K2 (a browser lists its HID and WebUSB sides apart)
  FakeK2.prototype.handle = function () {
    var k2 = this, h = { vendorId: this.vendorId, productId: this.productId, productName: this.productName, opened: false, oninputreport: null };
    h.open = function () { h.opened = true; return Promise.resolve(); };
    h.close = function () { h.opened = false; return Promise.resolve(); };
    h.sendReport = function (id, frame) { return k2.sendReport(id, frame, h); };
    return h;
  };
  // a Black Box record at the K2's time now
  FakeK2.prototype.record = function (type, payload) {
    var us = (Math.floor(this.millis() * 1000)) % 4294967296;
    if (this.tracing) this.queue.push([6 + payload.length, type].concat(bytes(4, us), payload));
    if (this.tracing && this.queue.length === 1) this.world.later(2, this.flush.bind(this));
  };
  FakeK2.prototype.flush = function () {
    while (this.queue.length) {
      var body = [];
      while (this.queue.length && body.length + this.queue[0].length <= 56) body = body.concat(this.queue.shift());
      this.deliver([0xA7, 2, this.seq++ & 255, 4 + body.length, 0, 0, 0, 0].concat(body));
    }
  };
  FakeK2.prototype.msg = function (rx, header, objects) {
    var p = rx ? [0xE0] : [];
    p = p.concat(bytes(2, header));
    (objects || []).forEach(function (w) { p = p.concat(bytes(4, w)); });
    if (rx) p = p.concat([0, 0, 0, 0]);
    this.record(rx ? 1 : 3, p);
  };
  FakeK2.prototype.vbus = function (mv) { this.mv = mv; this.record(12, bytes(2, mv).concat([0, 0])); };
  FakeK2.prototype.cc = function (on) {
    if (!on) { this.list = []; this.epr = []; this.pos = 0; this.held = 0; this.eprMode = false; }
    this.record(6, [on ? 1 : 2, on ? 1 : 0, 0]);
  };
  FakeK2.prototype.word = function (pos) { return pos > 7 ? this.epr[pos - 1] : this.list[pos - 1]; };
  FakeK2.prototype.levelOf = function (pos) { return ((this.word(pos) >>> 10) & 0x3FF) * 50; };
  // EPR_Source_Capabilities in chunks, as the K2's own read in SPR mode sees it
  FakeK2.prototype.eprCaps = function (words, epr, ask) {
    var self = this, data = [];
    if (epr) { this.list = words.slice(); words = epr; }
    words.forEach(function (w) { data = data.concat(bytes(4, w)); });
    this.epr = words.slice();
    for (var at = 0, n = 0; at < data.length; at += 26, n++) {
      var head = 0x8000 | n << 11 | data.length, p = [0xE0].concat(bytes(2, 0x8000 | 17 | 7 << 12), bytes(2, head), data.slice(at, at + 26));
      while ((p.length - 3) % 4) p.push(0);
      self.record(1, p.concat([0, 0, 0, 0]));
    }
    if (ask) this.world.later(10, function () { self.request(self.best(self.held)); });
  };
  // the highest offer up to a level
  FakeK2.prototype.best = function (mv) {
    var pos = 1, n = this.eprMode ? this.epr.length : this.list.length;
    for (var i = 1; i <= n; i++) if (this.word(i) && this.levelOf(i) <= mv && this.levelOf(i) > this.levelOf(pos)) pos = i;
    return pos;
  };
  // EPR mode: the charger says yes, sends its EPR list, the K2 asks from it
  FakeK2.prototype.enterEpr = function () {
    var self = this, g = this.world.given[this.port];
    this.world.later(200, function () {
      self.eprMode = true;
      self.msg(true, 10 | 1 << 12, [3 << 24]);
      self.eprCaps(g.spr, g.epr, true);
    });
  };
  // the charger sends a list; the K2 answers it on its own with its held level, or 5 V
  FakeK2.prototype.caps = function (list) {
    var self = this;
    this.list = list.slice();
    this.msg(true, 1 | list.length << 12, list);
    var pos = 1;
    for (var i = 0; i < list.length; i++) if (this.held && this.levelOf(i + 1) === this.held) pos = i + 1;
    if (this.world.charger) { this.eprMode = false; pos = this.best(Math.min(this.held, 20000)); }
    this.world.later(10, function () { self.request(pos); });
    if (this.world.charger && this.cable === 1) this.world.later(500, function () {
      var g = self.world.given[self.port];
      if (g && g.epr && self.list.length && !self.eprMode) self.eprCaps(g.spr, g.epr);
    });
    // behind an EPR cable the K2 reads the EPR offers on its own, after the contract
    if (this.world.needCable && this.cable === 1) this.world.later(400, function () { if (self.list.length) self.eprCaps(eprOf(self.list)); });
  };
  FakeK2.prototype.request = function (pos) {
    var self = this;
    if (!this.word(pos)) return;
    var ma = this.word(pos) & 0x3FF, rdo = (pos << 28 | ma << 10 | ma) >>> 0;
    if (pos > 7) this.msg(false, 9 | 2 << 12, [rdo, this.word(pos)]);
    else this.msg(false, 2 | 1 << 12, [rdo]);
    this.world.later(30, function () { self.msg(true, 3); });
    this.world.later(80, function () {
      self.pos = pos;
      self.vbus(self.levelOf(pos));
      self.msg(true, 6);
    });
  };
  FakeK2.prototype.cut = function (ms, list) {
    var self = this;
    this.vbus(0);
    this.world.later(ms, function () { self.vbus(5000); self.world.later(100, function () { self.caps(list); }); });
  };
  FakeK2.prototype.hardReset = function (list) {
    var self = this;
    this.record(5, [0]);
    this.world.later(30, function () { self.vbus(0); });
    this.world.later(800, function () { self.vbus(5000); self.world.later(150, function () { self.caps(list); }); });
  };

  // ---- the remote commands ------------------------------------------------------------------------------------------------
  FakeK2.prototype.sendReport = function (id, frame, from) {
    var self = this, f = new Uint8Array(frame.buffer || frame, frame.byteOffset || 0, frame.byteLength);
    if (this.unplugged) return Promise.reject(new Error("device disconnected"));
    var cmd = f[2], seq = f[3], p = Array.from(f.slice(5, 5 + f[4]));
    this.sent.push([cmd, p]);
    this.route = from || this;
    var r = this.refuse[cmd] || this.answer(cmd, p), status = r[0], data = r[1] || [], to = this.route;
    Promise.resolve().then(function () { self.deliver([0xA6, 0x4B, cmd, seq, status, data.length].concat(data), to); });
    return Promise.resolve();
  };
  FakeK2.prototype.pdStatus = function () {
    var mv = this.pos ? this.levelOf(this.pos) : 0, ma = this.pos ? (this.word(this.pos) & 0x3FF) * 10 : 0;
    var p = [this.pos ? 5 : 0, 1, this.held ? 1 : 0, 0, this.pos].concat(bytes(2, mv), bytes(2, ma), bytes(4, 0));
    while (p.length < 27) p.push(0);
    p = p.concat([this.pos ? 1 : 0], bytes(2, mv), bytes(2, ma), [0]);
    if (this.features.detach) p.push(this.detached ? 1 : 0);
    if (this.features.detach && this.features.cable) {
      var clone = typeof this.cable === "string";   // "saved:N" or "other"
      p.push(this.cable === null ? 0 : clone ? 0xFF : this.cable + 1, this.cable === 1 && this.list.length ? 1 : 0);
      if (clone) p = p.concat(bytes(6, 0), bytes(2, Number(this.cable.split(":")[1] || 0)));   // no level asked, the library id
    }
    return p;
  };
  FakeK2.prototype.answer = function (cmd, p) {
    var ok = function (data) { return [0, data || []]; }, unknown = [1], self = this;
    switch (cmd) {
      case 1:
        if (p[0] === 1) return ok([0x11, this.monitor, this.hwMinor, 1].concat(this.serial ? bytes(4, parseInt(this.serial, 16)) : []));
        var git = str(this.git);
        while (git.length < 24) git.push(0);
        return ok([1].concat(bytes(4, Math.floor(this.millis())), git, str(this.version)));
      case 3: {
        var s = [0, this.mv && !this.detached ? 1 : 0, 2, this.list.length, this.list.length ? 1 : 0, this.monitor, 1, 0]
          .concat(bytes(4, this.mv), bytes(4, this.mv ? 20 : 0), bytes(4, this.mv ? this.mv * 20 / 1000 : 0), bytes(4, 0));
        while (s.length < 40) s.push(0);
        s.push(this.inline ? 4 : 0);
        while (s.length < 54) s.push(0);
        s.push(this.detached ? 0x80 : 0, 0, 0);
        return ok(s);
      }
      case 4: {
        var i = p[0] || 0, head = [this.list.length ? 1 : 0, 2, this.list.length, i];
        if (i >= this.list.length) return ok(head);
        var w = this.list[i], mv = ((w >>> 10) & 0x3FF) * 50, ma = (w & 0x3FF) * 10;
        return ok(head.concat([1], bytes(4, w), bytes(2, mv), bytes(2, mv), bytes(2, ma), bytes(4, mv * ma / 1000)));
      }
      case 0x43: return ok(this.pdStatus());
      case 0x41: {
        var pos = p[0];
        if (this.inline) return [3, [5]];
        if (this.levelOf(pos) > 5000 && !p[1]) return [5];
        if (!this.word(pos)) return [3, [2]];
        this.held = this.levelOf(pos);
        this.world.asked(this.port, this.held);
        if (this.world.charger && pos > 7 && !this.eprMode) this.enterEpr();
        else this.world.later(3, function () { self.request(pos); });
        return ok();
      }
      case 0x44:
        this.held = 0;
        this.world.asked(this.port, 5000);
        if (this.eprMode) this.world.later(50, function () { self.eprMode = false; self.msg(true, 10 | 1 << 12, [5 << 24]); self.caps(self.list); });
        else if (this.pos) this.world.later(3, function () { self.request(1); });
        return ok();
      case 0x48:
        if (this.inline) return [3, [5]];
        var want = p.length > 5 && this.features.cable ? (p[5] ? p[5] - 1 : null) : this.cable;
        if (want !== this.cable && this.takes) {   // open the CC, wait the gap, attach with the new cable
          this.detached = true;
          this.cable = want;
          this.unplug();
          this.world.later(300, function () {
            self.plug();
            if (self.drops) self.world.later(500, function () { self.cable = null; });
          });
          return ok(this.pdStatus());
        }
        if (!this.world.ports[this.port]) this.world.later(1, function () { self.plug(); });
        this.detached = false;
        return ok(this.pdStatus());
      case 0x4F: {
        if (!this.features.detach) return unknown;
        if (p.length) return [2];
        if (this.inline) return [4, [2]];
        var t = Math.floor(this.millis()), was = this.mv;
        if (this.detached) return ok([1].concat(bytes(4, t), [0, 0]));
        this.detached = true; this.held = 0;
        this.unplug();
        return ok([0].concat(bytes(4, t), bytes(2, was)));
      }
      case 0x4C:
        if (!this.features.lease) return unknown;
        if (p[0] === 1) this.leaseS = (p[1] | p[2] << 8) || 30;
        return ok([0].concat([0, 0], bytes(2, this.leaseS), [0]));
      case 0x73:
        if (!this.features.trace) return unknown;
        if (p[0] === 1) { this.tracing = true; this.seq = 0; this.queue = []; this.deliver([0xA7, 1, this.seq++, 13]); }
        else if (p[0] === 0) this.tracing = false;
        return ok([this.tracing ? 1 : 0].concat(bytes(4, this.seq), bytes(4, 0), bytes(4, 0)));
      case 0x37: {
        if (!this.features.power) return unknown;
        if (p.length && p[0] & 16) { this.force = p[1]; this.forces.push(p[1]); }
        return ok([0, this.force, 100, 100, 30].concat(bytes(2, 60), bytes(2, 300), [1, 0, 0, 0, 1], bytes(4, 0)));
      }
      default: return unknown;
    }
  };

  // navigator.hid with these devices "already allowed"; plugged and unplugged devices fire the events.
  function fakeHid(devices) {
    var listeners = { connect: [], disconnect: [] };
    return {
      devices: devices,
      next: [],                       // what requestDevice() hands out
      getDevices: function () { return Promise.resolve(this.devices.filter(function (d) { return !d.unplugged; })); },
      requestDevice: function () { var d = this.next.shift(); if (d && this.devices.indexOf(d) < 0) this.devices.push(d); return Promise.resolve(d ? [d] : []); },
      addEventListener: function (type, fn) { listeners[type].push(fn); },
      fire: function (type, device) { listeners[type].forEach(function (fn) { fn({ device: device }); }); }
    };
  }

  var api = { World: World, FakeK2: FakeK2, fakeHid: fakeHid, LISTS: LISTS, fixed: fixed, defaultRule: defaultRule, eprOf: eprOf, CHARGERS: CHARGERS, offers: offers };
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  else root.FakeMulti = api;
})(this);
