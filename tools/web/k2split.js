/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright (C) 2026 Yaraslau Furman */
/* How a multi-port charger shares its power, from what was seen on its ports: the plan of the measurement, the lookup
   "devices plugged in in this order, each asking for this level -> what each gets", the rule behind it and its words.
   No DOM, no K2: k2measure.js feeds it, k2multi.html draws it. Nothing here knows a charger.

   A step is one action and what every port had once the charger was quiet again:
     { act: {id, what: "attach" | "ask" | "detach", mv}, settled, ports: {id: look or null},
       other: {id: {react_ms, total_ms, dark_ms, hit: null | "reset" | "cut" | "lost"}} }
   look = { w, epr, offers: [[mv, ma]], got: {mv, ma} | null, eprOffers?: [[mv, ma]] }: w the most the port is offered in its
   present mode, epr = the charger says it can do more in EPR mode. mv of an ask is the level the device wants: it takes the
   best offer up to it. */
(function (root, factory) {
  if (typeof module !== "undefined" && module.exports) module.exports = factory();
  else root.K2Split = factory();
})(this, function () {
  "use strict";
  var SPR_MV = 20000, MID_MV = 9000, FIVE = 5000;
  var SAME_W = 1;                  // offers come in 10 mA steps: 40.05 W is 40 W
  var FIT = 0.1;                   // a rule may miss this share of the plug-ins and still be the rule
  var ENOUGH = 3;                  // a case that disagrees is measured this often
  var CAP_S = 600;                 // three ports: no new case is started after this

  function num(v) { return Number(v.toFixed(2)).toString(); }
  function watts(w) { return (Math.abs(w - Math.round(w)) < 0.3 ? Math.round(w) : w.toFixed(1)) + " W"; }
  function volts(mv) { return num(mv / 1000) + " V"; }
  function median(list) {
    var s = list.slice().sort(function (a, b) { return a - b; });
    return s.length ? s[Math.floor((s.length - 1) / 2)] : null;
  }
  // the offer a device takes that wants up to mv
  function pick(offers, mv) {
    return offers.reduce(function (best, o) { return o[0] <= mv && (!best || o[0] > best[0] || (o[0] === best[0] && o[1] > best[1])) ? o : best; }, null);
  }
  function power(o) { return o ? o[0] * o[1] / 1e6 : 0; }

  // The levels worth trying on a port, from what it is offered alone: 5 V, one in the middle, the best up to 20 V, the best above.
  function levelsOf(look) {
    var out = [FIVE], spr = look.offers.filter(function (o) { return o[0] <= SPR_MV; }), best = pick(spr, SPR_MV);
    if (!best || best[0] <= FIVE) return out;
    var mid = spr.filter(function (o) { return o[0] > FIVE && o[0] < best[0]; })
      .sort(function (a, b) { return Math.abs(a[0] - MID_MV) - Math.abs(b[0] - MID_MV); })[0];
    if (mid) out.push(mid[0]);
    out.push(best[0]);
    var high = (look.eprOffers || []).filter(function (o) { return o[0] > SPR_MV; })
      .sort(function (a, b) { return Math.round(power(b) - power(a)) || a[0] - b[0]; })[0];
    if (high && power(high) > power(best)) out.push(high[0]);
    return out;
  }

  // ---- the steps, replayed ----------------------------------------------------------------------------------------------
  function keyOf(order, want) { return order.map(function (id) { return id + ":" + want[id]; }).join(">"); }
  function sameLook(a, b) { return !!a === !!b && (!a || (Math.abs(a.w - b.w) <= SAME_W && a.epr === b.epr)); }
  function sameOffers(a, b, ids) { return ids.every(function (id) { return sameLook(a[id], b[id]); }); }
  // every state with its history: order, the level each wants, the highest it asked for since its own attach
  function replay(steps) {
    var order = [], want = {}, high = {}, clean = true, join = null, prev = {}, out = [];
    steps.forEach(function (s, n) {
      var id = s.act.id, what = s.act.what, x = { n: n, act: s.act, before: prev, ports: s.ports, other: s.other || {}, settled: s.settled !== false, was: order.slice() };
      if (what === "attach") {
        if (order.indexOf(id) < 0) order = order.concat(id);
        join = { joiner: id, want: Object.assign({}, want), high: Object.assign({}, high) };
        if (order.length === 1) clean = true;
        // devices that came back from a higher level are a history of their own, not the plain case
        else clean = clean && order.every(function (o) { return o === id || want[o] === high[o]; });
        want[id] = high[id] = FIVE;
        x.join = join;
      } else if (what === "ask") {
        want[id] = s.act.mv;
        high[id] = Math.max(high[id] || 0, s.act.mv);
        // the plain case is each device settling its level before the next one plugs in
        if (order.length > 1 && id !== order[order.length - 1]) clean = false;
      } else {
        order = order.filter(function (o) { return o !== id; });
        delete want[id]; delete high[id];
        clean = order.length < 2;
      }
      x.order = order.slice();
      x.want = Object.assign({}, want);
      x.plain = clean && (order.length < 2 ? order.every(function (o) { return want[o] === high[o]; }) : want[order[order.length - 1]] === high[order[order.length - 1]]);
      x.whole = order.length > 0 && order.every(function (o) { return s.ports[o]; });
      out.push(x);
      prev = s.ports;
    });
    return out;
  }
  // the answers of one case, the most frequent first
  function vote(list, same) {
    var groups = [];
    list.forEach(function (x) {
      var g = groups.filter(function (y) { return same(y[0], x); })[0];
      if (g) g.push(x); else groups.push([x]);
    });
    return groups.sort(function (a, b) { return b.length - a.length; });
  }

  // ---- the model ----------------------------------------------------------------------------------------------------------
  // ids: the ports measured. -> {ids, levels, alone, cases, total, rule, sticky, back, times, hits}
  function build(steps, ids) {
    var all = replay(steps), states = all.filter(function (x) { return x.settled; }), open = null;
    var m = { ids: ids.slice(), levels: {}, alone: {}, cases: {}, total: {}, joins: [] };
    states.forEach(function (x) {
      if (!x.whole) return;
      if (x.order.length === 1) {
        var id = x.order[0], a = x.ports[id], old = m.alone[id];
        if (x.plain && (!old || !old.eprOffers)) m.alone[id] = a.eprOffers || !old ? a : old;
      } else {
        var sum = x.order.reduce(function (t, o) { return t + x.ports[o].w; }, 0), k = x.order.length;
        m.total[k] = Math.max(m.total[k] || 0, sum);
      }
      if (x.plain) {
        var key = keyOf(x.order, x.want);
        (m.cases[key] = m.cases[key] || { order: x.order, want: x.want, seen: [] }).seen.push(x.ports);
      }
    });
    // a plug-in counts with the first quiet look after it, which can be a later step
    all.forEach(function (x) {
      if (x.join) open = x.order.length > 1 ? { join: x.join, order: x.order } : null;
      else if (open && x.order.join() !== open.order.join()) open = null;
      if (open && x.settled && x.whole) { m.joins.push(Object.assign({}, x, open)); open = null; }
    });
    ids.forEach(function (id) {
      var asked = {};
      states.forEach(function (x) { if (x.act.id === id && x.act.what === "ask") asked[x.act.mv] = true; });
      m.levels[id] = m.alone[id] ? levelsOf(m.alone[id]) : [FIVE];
      // a level that was measured is a level, whatever the list of the port alone says
      Object.keys(asked).map(Number).forEach(function (mv) { if (m.levels[id].indexOf(mv) < 0) m.levels[id].push(mv); });
      m.levels[id].sort(function (a, b) { return a - b; });
    });
    Object.keys(m.cases).forEach(function (key) {
      var c = m.cases[key], groups = vote(c.seen, function (a, b) { return sameOffers(a, b, c.order); });
      c.ports = groups[0][0]; c.n = c.seen.length; c.agree = groups[0].length;
      delete c.seen;
    });
    asks(m, states);
    m.rule = rule(m);
    m.back = back(m);
    m.times = times(states);
    m.hits = hits(states);
    return m;
  }
  // Does a request move the others? Every ask with two or more ports in use, before and after it.
  function asks(m, states) {
    var tried = 0, moved = 0;
    states.forEach(function (x) {
      if (x.act.what !== "ask" || x.order.length < 2 || !x.whole) return;
      var others = x.order.filter(function (o) { return o !== x.act.id; });
      if (!others.every(function (o) { return x.before[o]; })) return;
      tried++;
      if (!sameOffers(x.before, x.ports, others)) moved++;
    });
    m.asks = { tried: tried, moved: moved };
    m.live = moved > 0 && moved >= 0.2 * tried;
    m.sticky = tried > 0 && moved === 0;
  }
  // the share of plug-ins that a rule of this key does not explain
  function misfit(joins, key, value) {
    var by = {}, wrong = 0;
    joins.forEach(function (j) { var k = key(j); (by[k] = by[k] || []).push(value(j)); });
    var same = function (a, b) { return a.length === b.length && a.every(function (v, i) { return Math.abs(v - b[i]) <= SAME_W; }); };
    Object.keys(by).forEach(function (k) { wrong += by[k].length - vote(by[k], same)[0].length; });
    return joins.length ? wrong / joins.length : 0;
  }
  function rule(m) {
    var two = m.joins.filter(function (x) { return x.order.length === 2; });
    if (!two.length) return { kind: "none" };
    var first = function (x) { return x.order[0]; }, second = function (x) { return x.order[1]; };
    var pair = function (x) { return x.order.slice().sort().join(); };
    var byPort = function (x) { return x.order.slice().sort().map(function (id) { return x.ports[id].w; }); };
    var byRank = function (x) { return x.order.map(function (id) { return x.ports[id].w; }); };
    var joined = function (x) { return [x.ports[second(x)].w]; };       // the first one's own cap says nothing about the split
    var held = function (x) { return x.join.want[first(x)]; }, high = function (x) { return x.join.high[first(x)]; };
    var none = function () { return ""; };
    if (m.live) return { kind: "live" };
    // the later one gets what it gets alone, and so does the first: the ports do not share at all
    if (two.every(function (x) { return x.order.every(function (id) { return m.alone[id] && x.ports[id].w >= m.alone[id].w - SAME_W && x.ports[id].epr === m.alone[id].epr; }); }))
      return { kind: "free" };
    if (misfit(two, pair, byPort) <= FIT) {
      var even = two.every(function (x) { return Math.abs(x.ports[first(x)].w - x.ports[second(x)].w) <= SAME_W; });
      return { kind: even && misfit(two, none, byPort) <= FIT ? "even" : "fixed" };
    }
    if (misfit(two, none, byRank) <= FIT) return { kind: "order" };
    var h = misfit(two, held, joined), t = misfit(two, high, joined);
    var kept = two.some(function (x) { return held(x) !== high(x); });
    if (Math.min(h, t) > FIT) {
      var ph = misfit(two, function (x) { return first(x) + held(x); }, joined), pt = misfit(two, function (x) { return first(x) + high(x); }, joined);
      if (Math.min(ph, pt) < Math.min(h, t) - FIT) return { kind: pt < ph ? "high" : "held", ports: true, known: kept, miss: Math.min(ph, pt) };
    }
    if (Math.min(h, t) > 0.35) return { kind: "mixed" };
    return { kind: t < h ? "high" : "held", known: kept, miss: Math.min(h, t) };
  }
  // The first device had asked for more and came back before the second plugged in: does the charger remember?
  function back(m) {
    var out = {};
    m.joins.forEach(function (x) {
      if (x.order.length !== 2) return;
      var f = x.order[0], s = x.order[1], was = x.join.high[f], now = x.join.want[f];
      if (was === now) return;
      var at = function (mv) { var w = {}; w[f] = mv; w[s] = FIVE; var c = m.cases[keyOf(x.order, w)]; return c ? c.ports[s] : null; };
      var a = at(was), b = at(now);
      if (!a || !b || sameLook(a, b)) return;
      var got = x.ports[s], k = sameLook(got, a) ? "kept" : sameLook(got, b) ? "forgot" : "other";
      (out[was] = out[was] || { kept: 0, forgot: 0, other: 0 })[k]++;
    });
    return out;
  }
  // the plug-ins of a second device by the highest level the first had asked for, and whether it still held it:
  // [{high, held, n, splits: [{w: [first, second], n}]}], as tools/k2_rig_model.py counts them
  function joinRows(m) {
    var by = {};
    m.joins.forEach(function (x) {
      if (x.order.length !== 2) return;
      var f = x.order[0], high = x.join.high[f], held = x.join.want[f] === high || high <= MID_MV, key = high + (held ? "h" : "l");
      (by[key] = by[key] || { high: high, held: held, all: [] }).all.push(x.order.map(function (id) { return x.ports[id].w; }));
    });
    return Object.keys(by).map(function (k) {
      var r = by[k];
      return { high: r.high, held: r.held, n: r.all.length, splits: vote(r.all, function (a, b) { return Math.abs(a[0] - b[0]) <= SAME_W && Math.abs(a[1] - b[1]) <= SAME_W; })
        .map(function (g) { return { w: g[0], n: g.length }; }) };
    }).sort(function (a, b) { return a.high - b.high || a.held - b.held; });
  }
  function times(states) {
    var t = { attach: [], detach: [] }, dark = [];
    states.forEach(function (x) {
      if (x.act.what === "ask") return;
      x.was.forEach(function (id) {
        var o = x.other[id];
        if (id === x.act.id || !o) return;
        if (o.total_ms !== null && o.total_ms !== undefined) t[x.act.what].push(o.total_ms);
        if (o.dark_ms) dark.push(o.dark_ms);
      });
    });
    return { join_ms: median(t.attach), leave_ms: median(t.detach), dark_ms: median(dark) };
  }
  function hits(states) {
    var out = [];
    states.forEach(function (x) {
      Object.keys(x.other).forEach(function (id) {
        var o = x.other[id];
        if (id === x.act.id || !o.hit) return;
        var h = out.filter(function (y) { return y.id === id && y.hit === o.hit && y.what === x.act.what; })[0];
        if (!h) out.push(h = { id: id, hit: o.hit, what: x.act.what, n: 0, dark: [] });
        h.n++;
        if (o.dark_ms) h.dark.push(o.dark_ms);
      });
    });
    out.forEach(function (h) { h.dark_ms = median(h.dark); delete h.dark; });
    return out.sort(function (a, b) { return b.n - a.n; });
  }

  // ---- the lookup ---------------------------------------------------------------------------------------------------------
  function given(ports, order, want, last, via) {
    var out = { ports: {}, total: 0, via: via };
    order.forEach(function (id) {
      var look = ports[id], got = look.got && look.got.mv ? [look.got.mv, look.got.ma || 0] : null;
      var o = pick(look.offers, want[id]);
      // the level was not asked for, or the K2 went lower when its list changed: the device asks for the best it is offered
      if (id === last || (got && o && o[0] > got[0])) got = o;
      out.ports[id] = { w: look.w, mv: got ? got[0] : null, ma: got ? got[1] : null, gets: power(got) };
      out.total += look.w;
    });
    return out;
  }
  // Devices plugged in in this order, each at its level before the next: {ports: {id: {w, mv, ma, gets}}, total, via}, or null
  // when nobody measured it. via: "seen", "offers" (the lists around it were read and did not move), "rule" (three ports).
  function lookup(m, order, want) {
    if (!order.length) return { ports: {}, total: 0, via: "seen" };
    var c = m.cases[keyOf(order, want)], last = order[order.length - 1];
    if (c) return given(c.ports, order, want, null, "seen");
    if (order.length === 1 && m.alone[last]) {
      var a = m.alone[last], more = want[last] > SPR_MV && a.eprOffers;
      var look = more ? { w: Math.max(a.w, power(pick(a.eprOffers, want[last]))), offers: a.eprOffers } : a;
      return pick(look.offers, want[last]) ? given(Object.assign({}, { [last]: look }), order, want, last, "offers") : null;
    }
    // the last one's level between two that were tried and moved nothing
    var near = Object.keys(m.cases).map(function (k) { return m.cases[k]; }).filter(function (x) {
      return x.order.join() === order.join() && order.every(function (id) { return id === last || x.want[id] === want[id]; });
    }).sort(function (x, y) { return x.want[last] - y.want[last]; });
    var low = near.filter(function (x) { return x.want[last] < want[last]; }).pop(), up = near.filter(function (x) { return x.want[last] > want[last]; })[0];
    // over the last one tried: the same request, when the list has nothing above it
    if (low && !up && near.length > 1 && !low.ports[last].epr) {
      var top = pick(low.ports[last].offers, want[last]), was = pick(low.ports[last].offers, low.want[last]);
      if (top && was && top[0] === was[0]) up = low;
    }
    if (low && up && sameOffers(low.ports, up.ports, order)) return given(low.ports, order, want, last, "offers");
    if (order.length < 3) return null;
    // three ports, too many cases to try: when different orders and levels all gave the same split, it is the split
    var all = Object.keys(m.cases).map(function (k) { return m.cases[k]; }).filter(function (x) { return x.order.length === order.length; });
    var orders = {}, wants = {};
    all.forEach(function (x) { orders[x.order.join()] = 1; wants[x.order.map(function (id) { return x.want[id]; }).join()] = 1; });
    if (Object.keys(orders).length < 2 || Object.keys(wants).length < 3 || !all.every(function (x) { return sameOffers(x.ports, all[0].ports, order); })) return null;
    var out = given(all[0].ports, order, want, null, "rule");
    order.forEach(function (id) {
      var o = pick(all[0].ports[id].offers, want[id]);
      Object.assign(out.ports[id], { mv: o ? o[0] : null, ma: o ? o[1] : null, gets: power(o) });
    });
    return out;
  }
  // does it matter who came first, for these levels or for any?
  function orderMatters(m) {
    if (m.rule.kind === "even" || m.rule.kind === "fixed" || m.rule.kind === "free") return false;
    return Object.keys(m.cases).some(function (k) {
      var c = m.cases[k];
      if (c.order.length < 2) return false;
      return Object.keys(m.cases).some(function (j) {
        var d = m.cases[j];
        return d.order.length === c.order.length && d.order.join() !== c.order.join() && c.order.every(function (id) { return d.want[id] === c.want[id]; }) &&
          !sameOffers(c.ports, d.ports, c.order);
      });
    });
  }

  // ---- the plan -----------------------------------------------------------------------------------------------------------
  // What is left to try, the most useful first. info: {ids, done: {key: times}, tries: {key: times}, repeats, spent_s}.
  // A case = {key, order, high: [per earlier port], want: [per earlier port], asks: [the last one's levels], change, leave}.
  function todo(steps, info) {
    var ids = info.ids, m = build(steps, ids), out = [], reps = info.repeats || 1;
    // fine = a refinement: the page shows its answer without it
    function add(order, high, want, asks_, need, fine) {
      var c = { order: order, high: high, want: want, asks: asks_, fine: !!fine };
      c.key = order.join(">") + "|" + high.join() + "|" + want.join() + "|" + asks_.join();
      var done = info.done[c.key] || 0, tries = info.tries[c.key] || 0;
      for (var i = done; i < need && tries + i - done < need + 1; i++) out.push(c);
    }
    var pairs = [];
    ids.forEach(function (id) { if (!m.alone[id]) add([id], [], [], [], 1); });
    ids.forEach(function (a, i) { ids.slice(i + 1).forEach(function (b) { pairs.push([a, b], [b, a]); }); });
    var levels = function (id) { return m.alone[id] || out.length === 0 ? m.levels[id] : [FIVE, MID_MV, SPR_MV]; };
    var lastAsks = function (id) { var l = levels(id); return m.live ? l.slice(1) : l.slice(-1).filter(function (mv) { return mv > FIVE; }); };
    // the first at its best, at 5 V, then between
    var rank = function (l) { return [l[l.length - 1], l[0]].concat(l.slice(1, -1).reverse()).filter(function (v, i, a) { return a.indexOf(v) === i; }); };
    var most = Math.max.apply(null, ids.map(function (id) { return levels(id).length; }));
    var level = function (from, to) {
      for (var i = from; i < to; i++) pairs.forEach(function (p) {
        var mv = rank(levels(p[0]))[i];
        if (mv) add(p, [mv], [mv], lastAsks(p[1]), Math.max(reps, again(m, p, mv)));
      });
    };
    // three ports: the third one plugs in before the finer cases of two, and the time cap may cut what comes late
    var time = ids.length < 3 || (info.spent_s || 0) < CAP_S;
    level(0, 2);
    if (ids.length > 2) three(m, ids, levels, lastAsks, add, reps, false);
    if (time) level(2, most);
    if (time && ids.length > 2) three(m, ids, levels, lastAsks, add, reps, true);
    // went high, came back: only between levels that split differently. A level that was kept once and forgotten once is
    // settled ("sometimes"), and more tries would not change what is said.
    var split = function (p, mv) { var w = {}; w[p[0]] = mv; w[p[1]] = FIVE; var c = m.cases[keyOf(p, w)]; return c ? c.ports : null; };
    if (time && !m.live) pairs.forEach(function (p) {
      var l = levels(p[0]);
      for (var h = l.length - 1; h > 0; h--) for (var k = h - 1; k >= 0; k--) {
        if (k !== h - 1 && k !== 0) continue;
        var a = split(p, l[h]), b = split(p, l[k]), tally = m.back[l[h]];
        if (!a || !b) { if (info.guess) add(p, [l[h]], [l[k]], [], reps, true); continue; }   // for the time left: it may be needed
        if (sameLook(a[p[1]], b[p[1]]) || (tally && tally.kept && tally.forgot)) continue;
        add(p, [l[h]], [l[k]], [], reps, true);
      }
    });
    // the first tries of a kind also say whether the split moves later, and what a leave gives back
    out.forEach(function (c) {
      if (c.order.length < 2) return;
      var f = c.order[0], plain = c.high.join() === c.want.join();
      c.change = plain && c.want[0] === (c.order.length === 2 ? rank(levels(f))[c.order[0] < c.order[1] ? 0 : 1] : -1);
      c.leave = plain && c.order.length === 2 && c.want[0] === rank(levels(f))[0];
      if (c.change) { var l = levels(f); c.to = c.want[0] > FIVE ? FIVE : l[l.length - 1]; c.change = c.to !== c.want[0]; }
    });
    return out;
  }
  // how often a plain case is needed: more when it disagreed with itself or stands against the rule
  function again(m, p, mv) {
    var w = {}; w[p[0]] = mv; w[p[1]] = FIVE;
    var c = m.cases[keyOf(p, w)], k = m.rule.kind;
    if (!c) return 1;
    if (c.agree < c.n) return ENOUGH;
    if (k === "high" || k === "held") {
      var mirror = {}; mirror[p[1]] = mv; mirror[p[0]] = FIVE;
      var d = m.cases[keyOf([p[1], p[0]], mirror)];
      if (d && !m.rule.ports && !sameLook(c.ports[p[1]], d.ports[p[0]])) return ENOUGH;
    }
    if (k === "mixed") return ENOUGH;
    return 1;
  }
  function three(m, ids, levels, lastAsks, add, reps, late) {
    var orders = [], simple = m.rule.kind === "even" || m.rule.kind === "fixed" || m.rule.kind === "free";
    ids.forEach(function (a) { ids.forEach(function (b) { ids.forEach(function (c) { if (a !== b && b !== c && a !== c) orders.push([a, b, c]); }); }); });
    var best = function (id) { return levels(id)[levels(id).length - 1]; };
    if (simple && !late) {
      add(orders[0], [best(orders[0][0]), best(orders[0][1])], [best(orders[0][0]), best(orders[0][1])], lastAsks(orders[0][2]), reps);
      add(orders[5], [FIVE, FIVE], [FIVE, FIVE], lastAsks(orders[5][2]), reps);
      add(orders[3], [FIVE, best(orders[3][1])], [FIVE, best(orders[3][1])], lastAsks(orders[3][2]), reps);
    }
    if (simple && levelsAgree(m)) return;
    (late ? [[1, 0], [0, 1]] : [[1, 1], [0, 0]]).forEach(function (hi) {
      orders.forEach(function (o) { var w = [hi[0] ? best(o[0]) : FIVE, hi[1] ? best(o[1]) : FIVE]; add(o, w, w, lastAsks(o[2]), reps, late); });
    });
  }
  function levelsAgree(m) {
    var all = Object.keys(m.cases).map(function (k) { return m.cases[k]; }).filter(function (c) { return c.order.length === 3; });
    return all.every(function (c) { return sameOffers(c.ports, all[0].ports, m.ids); });
  }
  // seconds for a list of cases; t = what an action has taken so far on this charger. The usual ones are the medians of a
  // measurement on a 140 W charger: alone, a plug-in waits for the EPR offers, and a leave waits for a list that may still come.
  var USUAL = { attach: 3.7, join: 1.8, ask: 1, epr: 1.1, leave: 3.6, detach: 3.6 };
  function seconds(cases, t) {
    t = Object.assign({}, USUAL, t);
    return cases.reduce(function (sum, c) {
      var ask = function (mv) { return mv <= FIVE ? 0 : mv > SPR_MV ? t.epr : t.ask; };
      c.high.forEach(function (mv, i) { sum += ask(mv) + (c.want[i] !== mv ? t.ask + (mv > SPR_MV ? 0.9 : 0) : 0); });   // out of EPR mode first
      c.asks.forEach(function (mv) { sum += ask(mv); });
      return sum + t.attach + (c.order.length - 1) * t.join + (c.change ? t.ask : 0) + (c.leave ? t.leave : 0) + t.detach;
    }, 0);
  }
  // before anything is known, for a charger with these levels: {first: until the result shows, fine: the refinement after it}
  function guess(n, levels, repeats) {
    var ids = ["1", "2", "3"].slice(0, n), offers = levels.filter(function (mv) { return mv <= SPR_MV; }).map(function (mv) { return [mv, 3000]; });
    var steps = [];
    ids.forEach(function (id) {
      var ports = {}; ports[id] = { w: 60, epr: false, offers: offers, eprOffers: levels.map(function (mv) { return [mv, 5000]; }), got: null };
      steps.push({ act: { id: id, what: "attach" }, ports: ports }, { act: { id: id, what: "detach" }, ports: {} });
    });
    var all = todo(steps, { ids: ids, done: {}, tries: {}, repeats: repeats, guess: true }), alone = n * (USUAL.attach + USUAL.detach) + 6;
    var first = seconds(all.filter(function (c) { return !c.fine; })) + alone, fine = seconds(all.filter(function (c) { return c.fine; }));
    return { first: first, fine: n > 2 ? Math.max(0, Math.min(fine, CAP_S + 30 - first)) : fine };
  }
  function minutes(s) { return s < 50 ? "less than a minute" : s < 90 ? "about a minute" : "about " + Math.round(s / 60) + " min"; }

  // ---- the words ----------------------------------------------------------------------------------------------------------
  function listed(a) { return a.length < 2 ? a.join("") : a.slice(0, -1).join(", ") + " and " + a[a.length - 1]; }
  // the splits by the level of the first: [{levels, w: [first, second]}], highest first
  function splits(m) {
    var by = {};
    Object.keys(m.cases).forEach(function (k) {
      var c = m.cases[k];
      if (c.order.length !== 2 || c.want[c.order[1]] !== FIVE) return;
      var mv = c.want[c.order[0]];
      (by[mv] = by[mv] || []).push([c.ports[c.order[0]].w, c.ports[c.order[1]].w]);
    });
    var out = [];
    Object.keys(by).map(Number).sort(function (a, b) { return b - a; }).forEach(function (mv) {
      var w = vote(by[mv], function (a, b) { return Math.abs(a[0] - b[0]) <= SAME_W && Math.abs(a[1] - b[1]) <= SAME_W; })[0][0], l = out[out.length - 1];
      if (l && Math.abs(l.w[0] - w[0]) <= SAME_W && Math.abs(l.w[1] - w[1]) <= SAME_W) l.levels.push(mv);
      else out.push({ levels: [mv], w: w });
    });
    return out;
  }
  // {headline, facts: [at most 3], timing}
  function words(m, name) {
    var k = m.rule.kind, facts = [], head, total = m.total[2] ? watts(m.total[2]) + " for two ports. " : "";
    if (k === "none") head = "Not enough was measured to say how the ports share.";
    else if (k === "free") head = "The ports do not take power from each other.";
    else if (k === "live") head = total + "The split follows what each device asks for.";
    else if (k === "even") head = total + "Each port gets half. The order does not matter.";
    else if (k === "fixed") head = total + "Each port has its own share. The order does not matter.";
    else if (k === "order") head = total + "The device that was plugged in first gets " + shareOf(m, 0) + ", the second " + shareOf(m, 1) + ".";
    else if (k === "mixed") head = total + "The split changed between tries, with no clear rule.";
    // whether it is the highest level or the one held now: only a device that went back tells
    else if (!Object.keys(m.back).length) head = total + "The level of the first device decides the split.";
    else head = total + (k === "high" ? "The highest level the first device asked for decides the split." : "The level the first device holds when the second plugs in decides the split.");
    m.hits.slice(0, 1).forEach(function (h) {
      var when = h.what === "attach" ? " when another device plugged in" : h.what === "detach" ? " when another device left" : " when another device changed its level";
      facts.push(name(h.id) + (h.hit === "reset" ? " got a Hard Reset" : h.hit === "lost" ? " lost its contract" : " lost power") + (h.dark_ms ? (h.hit === "cut" ? " for " : ": no power for ") + num(h.dark_ms / 1000) + " s" : "") + when + ".");
    });
    if (k === "even" || k === "fixed") {
      var most = Math.max.apply(null, m.ids.map(function (id) { return m.alone[id] ? m.alone[id].w : 0; }));
      if (most) facts.push("A device alone on the charger gets up to " + watts(most) + ".");
    }
    if (k === "free") facts.push("If this is a surprise, check that the K2s are on the same charger.");
    if (k === "high" || k === "held") {
      facts.push(splits(m).map(function (s, i, all) {
        var top = volts(s.levels[0]);
        return (i ? "at " : "First device at ") + (i === all.length - 1 && s.levels.length > 1 ? top + " or less" : listed(s.levels.map(volts))) + ": " + watts(s.w[0]) + " and " + watts(s.w[1]);
      }).join("; ") + ".");
    }
    if (m.sticky && k !== "even" && k !== "fixed" && k !== "free") facts.push("The split then stays until a device leaves, whatever either asks for.");
    if (m.total[3]) facts.push("With three ports in use: up to " + watts(m.total[3]) + " together.");
    var torn = Object.keys(m.back).map(Number).filter(function (mv) { return m.back[mv].kept && m.back[mv].forgot; });
    var kept = Object.keys(m.back).some(function (mv) { return m.back[mv].kept; }), other = Object.keys(m.back).some(function (mv) { return m.back[mv].other; });
    var tries = Object.keys(m.back).reduce(function (n, mv) { return n + m.back[mv].kept; }, 0), drop = "If the first device drops to a lower level before the second plugs in, ";
    if (torn.length) facts.push(drop + "the charger sometimes treats it as if it never asked for more.");
    else if (kept && k === "high" && !other) facts.push(drop + "the second gets the same as without the drop (" + tries + " of " + tries + " tries).");
    return { headline: head, facts: facts.slice(0, 3), timing: timing(m) };
  }
  function shareOf(m, i) { var s = splits(m)[0]; return s ? watts(s.w[i]) : "its share"; }
  function timing(m) {
    var t = m.times, s = function (ms) { return num(ms / 1000) + " s"; };
    if (t.join_ms === null && t.leave_ms === null) return "";
    var text = "The other port gets its new offer " + [t.join_ms === null ? "" : s(t.join_ms) + " after a device plugs in", t.leave_ms === null ? "" : s(t.leave_ms) + " after one leaves"].filter(Boolean).join(" and ");
    return text + (m.hits.length ? "." : "; power stays on.");
  }

  return { SPR_MV: SPR_MV, FIVE: FIVE, CAP_S: CAP_S, build: build, lookup: lookup, orderMatters: orderMatters, todo: todo, seconds: seconds, guess: guess, minutes: minutes,
           words: words, splits: splits, joinRows: joinRows, levelsOf: levelsOf, pick: pick, watts: watts, volts: volts, keyOf: keyOf, listed: listed };
});
