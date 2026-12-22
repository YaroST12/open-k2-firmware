/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright (C) 2026 Yaraslau Furman */
/* The rig view's charger diagram and summary: "model" and "summary" of balance.json (tools/k2_rig_model.py) in, the
   simulator's state, markup and playback frames out. It only looks recordings up: a situation without one has no answer.
   No DOM here: tools/web/rig.html does the events. Needs rig.js. */
(function (root) {
  "use strict";
  var R = typeof require === "function" ? require("./rig.js") : root.RigView;
  var esc = R.esc;
  var DID = { attach: "attaches", ask: "asks for its best offer", mid: "asks for 9 V", epr: "asks for its best EPR offer", release: "goes back to 5 V", detach: "leaves" };
  var MOST_ROWS = 9;
  var NTH = ["first", "second", "third"];

  function watts(w) { return w === null || w === undefined ? "no offer" : Math.round(w) + " W"; }
  function volts(mv) { return Number((mv / 1000).toFixed(2)) + " V"; }
  function secs(ms) { return (ms / 1000).toFixed(2) + " s"; }
  function contract(c) { return !c || !c.mv ? "no contract" : volts(c.mv) + (c.ma ? " " + Number((c.ma / 1000).toFixed(2)) + " A" : ""); }
  function med(s) { return s ? s.median : 0; }
  function times(n) { return n === 1 ? "once" : n === 2 ? "twice" : n + " times"; }
  function nameOf(m, u) { return m.ports.filter(function (p) { return p.unit === u; })[0].name; }

  // ---- the simulator ----------------------------------------------------------------------------------------------------
  // s.order: the ports in use, first attached first. s.gone: the ports that let their best offer go, newest last.
  // s.been: the ports that have been at their best EPR offer since they attached.
  function start(m) {
    var s = { split: m.start, levels: {}, view: {}, order: [], gone: [], been: [] };
    m.ports.forEach(function (p) { s.levels[p.unit] = "off"; s.view[p.unit] = { w: null, epr: null, contract: null }; });
    return s;
  }
  function best(level) { return level === "max" || level === "epr"; }
  // the actions that take a port from one stop to another
  function path(from, to) {
    if (from === to) return [];
    if (to === "off") return ["detach"];
    if (from === "off") return to === "idle" ? ["attach"] : ["attach"].concat(path("idle", to));
    if (to === "epr") return from === "idle" ? ["epr"] : ["release", "epr"];   // EPR mode starts at 5 V, as the walk does
    if (from === "epr") return ["release"].concat(path("idle", to));
    return [{ idle: "release", mid: "mid", max: "ask" }[to]];
  }
  function history(s) {
    return s.order.map(function (u) {
      var k = s.gone.indexOf(u);
      return u + ":" + (best(s.levels[u]) ? "h" : k < 0 ? "n" : k === s.gone.length - 1 ? "R" : "r") + (s.levels[u] !== "epr" && s.been.indexOf(u) >= 0 ? "+" : "");
    }).join(" ");
  }
  // -> {cases, exact} or {why}
  function look(m, s, unit, action) {
    var key = m.ports.map(function (p) { return s.levels[p.unit]; }).join() + "|" + unit + " " + action + "|" + s.split;
    var x = Object.prototype.hasOwnProperty.call(m.moves, key) ? m.moves[key] : null, h = history(s);
    if (!x) return { why: "none" };
    var known = x.hists.indexOf(h) >= 0;
    if (x.same) return known || !x.strict ? { cases: x.cases, exact: known } : { why: "history", n: x.n };
    return known ? { cases: x.by[h], exact: true } : { why: "history", n: x.n };
  }
  // pick: which case (how long ago) and which outcome; -> {ok, state, cases, k, o, ...} or {ok: false, why}
  function move(m, s, unit, action, pick) {
    var f = look(m, s, unit, action), out = { unit: unit, action: action, before: s, exact: f.exact };
    if (!f.cases) { out.ok = false; out.why = f.why; out.n = f.n; out.state = s; return out; }
    out.ok = true;
    out.cases = f.cases;
    out.k = Math.min((pick && pick.k) || 0, f.cases.length - 1);
    out.o = Math.min((pick && pick.o) || 0, f.cases[out.k].outcomes.length - 1);
    var a = out.answer = f.cases[out.k].outcomes[out.o], n = { split: a.split, levels: {}, view: {}, order: [], gone: s.gone.slice(), been: s.been.slice() };
    var without = function (list, u) { return list.filter(function (x) { return x !== u; }); };
    if (action === "attach") n.been = without(n.been, unit);
    out.since = s.gone.length ? s.gone[s.gone.length - 1] : null;
    if (action === "attach" || action === "detach" || action === "ask" || action === "epr") n.gone = n.gone.filter(function (u) { return u !== unit; });
    else if (best(s.levels[unit])) n.gone = n.gone.filter(function (u) { return u !== unit; }).concat(unit);
    m.ports.forEach(function (p) {
      var u = p.unit, q = a.ports[u];
      n.levels[u] = q.level;
      n.view[u] = q.level === "off" ? { w: null, epr: null, contract: null } : { w: q.w, epr: q.epr, mode: q.mode, contract: q.contract, dead: q.dead };
      if (u !== unit && best(s.levels[u]) && !best(q.level)) n.gone = without(n.gone, u).concat(u);   // the charger took it away
      if (q.level === "off" || q.again === "attach") { n.gone = without(n.gone, u); n.been = without(n.been, u); }
      if (q.level === "epr") n.been = without(n.been, u).concat(u);
    });
    n.order = s.order.concat(s.order.indexOf(unit) < 0 ? [unit] : []).filter(function (u) { return n.levels[u] !== "off"; });
    out.state = n;
    return out;
  }
  // a log of moves from the start: [{unit, action, k, o}] -> every move's result, up to the first without an answer
  function replay(m, log) {
    var s = start(m), out = [];
    for (var i = 0; i < log.length; i++) {
      var x = move(m, s, log[i].unit, log[i].action, log[i]);
      if (!x.ok) break;
      out.push(x);
      s = x.state;
    }
    return { state: s, moves: out };
  }
  // the first action towards a stop has a recording
  function reach(m, s, unit, level) {
    var p = path(s.levels[unit], level);
    return !p.length || !!look(m, s, unit, p[0]).cases;
  }

  // ---- playback ---------------------------------------------------------------------------------------------------------
  function ends(q) { return q.dead ? med(q.react_ms) : Math.max(med(q.react_ms) + med(q.renegotiate_ms), med(q.react_ms) + med(q.dark_ms)); }
  function duration(x) {
    return Math.max.apply(null, Object.keys(x.answer.ports).map(function (u) {
      return x.action === "detach" && u === x.unit ? 0 : ends(x.answer.ports[u]);
    }));
  }
  // what every port shows t ms after the move, by the measured medians
  function frame(x, t) {
    var out = {};
    Object.keys(x.answer.ports).forEach(function (u) {
      var q = x.answer.ports[u], was = x.before.view[u], now = x.state.view[u], at = med(q.react_ms);
      if (t >= ends(q) || (u === x.unit && x.action === "detach") || (x.before.levels[u] === "off" && u !== x.unit)) out[u] = now;
      else if (u === x.unit) out[u] = x.action === "attach" ? { w: null, epr: null, contract: null, note: "attaching" }
        : { w: was.w, epr: was.epr, mode: was.mode, contract: was.contract, note: "asking" };
      else if (t < at) out[u] = was;
      else if (q.dark_ms && t < at + q.dark_ms.median) out[u] = { w: null, epr: null, contract: null, dark: true, note: "no power" };
      else out[u] = { w: now.w, epr: now.epr, mode: now.mode, contract: q.hit ? null : was.contract, note: "new list, new contract next" };
    });
    return out;
  }

  // ---- the diagram ------------------------------------------------------------------------------------------------------
  function stopText(st) {
    if (st.level === "off") return ["off", ""];
    var v = st.mv.map(volts), top = v[v.length - 1];
    if (v.length > 1 && best(st.level)) return ["up to " + top, watts(st.w)];   // its best offer: which one depends on the others
    return [(v.length > 1 ? v[0].replace(" V", "") + " to " + top : v[0]), watts(st.w)];
  }
  function stopSay(st) { var t = stopText(st); return st.level === "off" ? "off" : /^up/.test(t[0]) ? "best offer " + t[0] + ", " + t[1] : t[0] + ", up to " + t[1]; }
  function noteHtml(m) {
    var each = m.ports.map(function (p) {
      return p.name + " " + (p.cable === "none" ? "no e-marked cable" : p.cable + (p.read === false ? " (the charger did not read it)" : ""));
    });
    var one = m.ports.every(function (p) { return p.cable === m.ports[0].cable && p.read === m.ports[0].read; });
    var said = one ? each[0].slice(m.ports[0].name.length + 1) + (m.ports.length > 1 ? " on every port" : "") : each.join(", ");
    return '<p class="k-note">The K2s draw no current, so this shows what the charger offers, which may differ under load. Cable presented: ' +
      esc(said) + "." + (m.epr ? " EPR is the charger's sign that it can go above 20 V." : "") + "</p>";
  }
  function skeleton(m) {
    var rows = m.ports.map(function (p) {
      var stops = m.stops[p.unit], last = stops.length - 1, id = "s-" + p.unit;
      return '<div class="port u-' + p.unit + '" data-port="' + p.unit + '"><svg class="sock" width="26" height="40" viewBox="0 0 26 40" aria-hidden="true">' +
        '<path class="wire" d="M12 20H26"/><rect class="shell" x="1" y="3" width="13" height="34" rx="6.5"/><rect class="pin" x="5.5" y="10" width="4" height="20" rx="2"/></svg>' +
        '<div class="dev"><div class="phead"><b class="pname" id="' + id + '">' + esc(p.name) + '</b><span class="pnow"></span></div>' +
        (last < 1 ? '<p class="k-note">This port was never attached in the run.</p>' :
          '<div class="slide"><input type="range" min="0" max="' + last + '" step="1" value="0" data-slide="' + p.unit + '" aria-labelledby="' + id + '">' +
          '<div class="stops">' + stops.map(function (st, i) {
            var t = stopText(st);
            return '<button type="button" tabindex="-1" class="stop" data-stop="' + p.unit + ":" + i + '" style="--at:' + (i / last).toFixed(4) + '"' +
              ' aria-label="' + esc(p.name + " " + stopSay(st)) + '"><b>' + esc(t[0]) + "</b><small>" + esc(t[1]) + "</small></button>";
          }).join("") + "</div></div>") + "</div></div>";
    }).join("");
    return noteHtml(m) + '<div class="charger"><div class="budget"><div class="btext"></div><div class="bbar" role="img"></div></div>' +
      '<div class="ports"><div class="body" aria-hidden="true"><span>Charger</span></div><div class="plist">' + rows + "</div></div></div>";
  }
  // the changing part of a port: what it is offered, holds, and what hit it in the last move
  function nowHtml(m, v, on, rank, q, playing) {
    if (!on && !v.note) return '<span class="big">off</span>';
    var chips = [];
    if (rank >= 0) chips.push('<span class="k-chip">' + NTH[rank] + " in</span>");
    if (m.epr && v.epr !== null && v.epr !== undefined) chips.push('<span class="k-chip' + (v.epr ? " c-epr" : "") + '">' + (v.mode ? "in EPR mode" : v.epr ? "EPR" : "no EPR") + "</span>");
    if (q && !playing) {
      if (q.hit === "reset") chips.push('<span class="k-chip c-hit">Hard Reset' + (q.dark_ms ? ", no power " + secs(q.dark_ms.median) : "") + "</span>");
      if (q.hit === "cut") chips.push('<span class="k-chip c-hit">power cut' + (q.dead ? "" : q.dark_ms ? " " + secs(q.dark_ms.median) : "") + "</span>");
      if (q.dropped && !q.dead) chips.push('<span class="k-chip c-hit">' + (q.gone ? "level no longer offered" : "contract lowered") + "</span>");
      if (q.again === "attach") chips.push('<span class="k-chip c-hit">attached again</span>');
    }
    var state = v.dead ? "no power" : v.note ? v.note : "holds " + contract(v.contract);
    return '<span class="big">' + (v.dark || v.dead ? "0 W" : v.w === null || v.w === undefined ? "..." : watts(v.w)) + "</span><span class=\"holds" + (v.dark || v.dead ? " bad" : "") + '">' + esc(state) +
      "</span>" + chips.join("");
  }
  function budgetHtml(m, view) {
    var used = 0, segs = "", top;
    m.ports.forEach(function (p) { used += view[p.unit].w || 0; });
    if (used) used = Math.max(m.budget_w, used) - used <= Math.max(0.5, 0.01 * m.budget_w) ? Math.max(m.budget_w, used) : used;   // one budget, in 10 mA steps
    top = Math.max(m.budget_w, used) || 1;
    m.ports.forEach(function (p) {
      var w = view[p.unit].w;
      if (w) segs += '<div class="seg u-' + p.unit + '" style="flex:' + w + ' 1 0" title="' + esc(p.name + " " + watts(w)) + '"><span><i>' + esc(p.name) + "</i> <b>" + watts(w) + "</b></span></div>";
    });
    if (top - used > 0.5) segs += '<div class="seg rest" style="flex:' + (top - used).toFixed(2) + ' 1 0"><span>' + watts(top - used) + " <i>not offered</i></span></div>";
    return { bar: segs, label: m.ports.map(function (p) { return p.name + " " + (view[p.unit].w ? watts(view[p.unit].w) : "0 W"); }).join(", "),
             text: "<b>" + watts(used) + "</b> offered in total. The highest total seen is " + watts(m.budget_w) + "." };
  }

  // ---- the answer -------------------------------------------------------------------------------------------------------
  function stepsHtml(steps) {
    var most = 8;
    return steps.slice(0, most).map(function (n) { return '<button type="button" class="zn" data-n="' + n + '">' + n + "</button>"; }).join(" ") +
      (steps.length > most ? " and " + (steps.length - most) + " more" : "");
  }
  function radios(name, legend, texts, at) {
    return '<fieldset class="pick"><legend>' + esc(legend) + "</legend>" + texts.map(function (t, i) {
      return '<label><input type="radio" name="' + name + '" value="' + i + '"' + (i === at ? " checked" : "") + "> " + esc(t) + "</label>";
    }).join("") + "</fieldset>";
  }
  function span(c) { return c.from === c.to ? c.from.toFixed(1) + " s" : c.from.toFixed(1) + " to " + c.to.toFixed(1) + " s"; }
  function answerHtml(m, x) {
    if (!x) return "<p>Every port is free. Move a slider to attach a device.</p>";
    var c = x.cases[x.k], a = x.answer, s = '<p class="say">' + esc(a.say) + "</p>";
    var ago = x.since && c.from !== null ? nameOf(m, x.since) : null;
    if (ago && x.cases.length > 1) s += radios("pk", ago + " left its best offer", x.cases.map(function (k) { return span(k) + " before"; }), x.k);
    if (c.outcomes.length > 1) {
      s += radios("po", "The recordings disagree. Show", c.outcomes.map(function (o) { return o.label + " in " + o.n + " of " + c.n; }), x.o);
    }
    s += '<p class="k-note">Recorded ' + (c.outcomes.length > 1 ? a.n + " of " + c.n + " times" : times(a.n)) + ", step" + (a.n > 1 ? "s " : " ") + stepsHtml(a.steps) + "." +
      (ago && x.cases.length < 2 ? " " + esc(ago) + " had left its best offer " + span(c) + " before." : "") +
      (x.exact ? "" : a.n > 1 ? " These steps came after another sequence of moves, and all of them ended alike." : " This step came after another sequence of moves.") +
      (a.settled ? "" : " The charger was still changing when the step ended.") + "</p>";
    return s;
  }
  function missingHtml(m, x) {
    return '<p class="say">Not measured: ' + esc(nameOf(m, x.unit) + " " + ((m.asks || {})[x.action] || DID[x.action])) + ' in this situation.</p><p class="k-note">' +
      (x.why === "history" ? "The run holds " + x.n + " recording" + (x.n > 1 ? "s" : "") + " of this move, none after this sequence of moves, and this charger looks at the sequence."
        : "The run holds no recording of it.") + " The ports stay as they were.</p>";
  }
  function logHtml(moves) {
    if (moves.length < 2) return "";
    return "<details><summary>Earlier moves (" + (moves.length - 1) + ")</summary><ol>" + moves.slice(0, -1).map(function (x) {
      return "<li>" + esc(x.answer.say) + "</li>";
    }).join("") + "</ol></details>";
  }

  // ---- the summary ------------------------------------------------------------------------------------------------------
  function segment(cls, w, name, top) {
    return '<div class="seg ' + cls + '" style="width:calc(' + (w / top * 100).toFixed(2) + '% - 2px)" title="' + esc((name ? name + " " : "") + watts(w)) + '"><span>' + (name ? "<i>" + esc(name) + "</i> " : "") + "<b>" + watts(w) + "</b></span></div>";
  }
  function splitsHtml(m, sum) {
    var units = {}, top = 1, most = 5;
    m.ports.forEach(function (p) { units[p.name] = p.unit; });
    sum.rows.forEach(function (r) { r.splits.forEach(function (x) { top = Math.max(top, x.total); }); });
    sum.alone.forEach(function (a) { top = Math.max(top, a.w); });
    function cls(name, i) { return sum.by === "port" ? "u-" + units[name] : sum.by === "rank" ? "r-" + i : "r-any"; }
    // the ports alone in use, and the same at their EPR offer: one row when they are alike
    var alone = [];
    [sum.alone.filter(function (a) { return !a.at; }), sum.alone.filter(function (a) { return a.at; })].forEach(function (g) {
      var at = g.length && g[0].at ? " at " + g[0].at : "";
      if (g.length > 1 && g.every(function (a) { return a.w === g[0].w; })) alone.push({ cond: "One port in use" + at, w: g[0].w, cls: sum.by === "rank" ? "r-0" : "r-any" });
      else g.forEach(function (a) { alone.push({ cond: "Only " + a.name + " in use" + at, w: a.w, cls: "u-" + a.unit }); });
    });
    var s = alone.map(function (a) {
      return '<div class="srow"><div class="cond"><b>' + esc(a.cond) + '</b></div><div class="splits"><div class="split"><div class="sbar">' + segment(a.cls, a.w, "", top) +
        "</div><b class=\"stot\">" + watts(a.w) + "</b></div></div></div>";
    }).join("");
    var parts = sum.rows.map(function (r) {
      var rows = r.splits.slice(0, most).map(function (x) {
        return '<div class="split">' + (r.splits.length > 1 ? '<small class="cnt">' + x.n + " of " + r.n + "</small>" : "") + '<div class="sbar">' + x.w.map(function (w, i) {
          return segment(cls(x.names[i], i), w, sum.by === "port" ? x.names[i] : "", top);
        }).join("") + "</div><b class=\"stot\">" + watts(x.total) + "</b></div>";
      }).join("");
      if (r.splits.length > most) rows += '<p class="k-note">' + (r.splits.length - most) + " more splits were seen.</p>";
      return '<div class="srow"><div class="cond"><b>' + esc(r.cond) + "</b><small>" + (r.splits.length > 1 ? "recorded " + times(r.n) : "recorded " + times(r.n) + (r.n > 1 ? ", always alike" : "")) +
        '</small></div><div class="splits">' + rows + "</div></div>";
    });
    s += parts.slice(0, MOST_ROWS).join("");
    if (parts.length > MOST_ROWS) s += "<details><summary>" + (parts.length - MOST_ROWS) + " more</summary>" + parts.slice(MOST_ROWS).join("") + "</details>";
    var ranks = Math.max.apply(null, [0].concat(sum.rows.map(function (r) { return r.splits[0].w.length; })));
    var key = sum.by === "rank" && sum.rows.length ? '<ul class="legend">' + ["First port in use", "Second port", "Third port"].slice(0, ranks).map(function (t, i) {
      return '<li><i class="key r-' + i + '"></i>' + t + "</li>"; }).join("") + "</ul>" : "";
    return "<h3>" + esc(sum.title) + "</h3>" + key + s;
  }
  function nice(max) {
    var mag = Math.pow(10, Math.floor(Math.log(max) / Math.LN10));
    return [1, 2, 2.5, 5, 10].filter(function (k) { return k * mag >= max - 1e-9; })[0] * mag;
  }
  function forgetHtml(f, width) {
    var top = nice(Math.max.apply(null, f.dots.map(function (d) { return d.s; }))), X = function (v) { return 12 + v / top * (width - 36); }, h = 0;
    // dots of one time stack upwards from their line; a row is as tall as its highest stack
    var rows = f.rows.map(function (text, r) {
      var put = [], high = 0;
      f.dots.filter(function (d) { return d.row === r; }).forEach(function (d) {
        var k = 0;
        while (put.some(function (p) { return p.k === k && Math.abs(p.x - X(d.s)) < 13; })) k++;
        high = Math.max(high, k);
        put.push({ x: X(d.s), k: k, d: d });
      });
      h += 42 + high * 13;
      return { text: text, dots: put, y: h - 10, top: h - 42 - high * 13 };
    });
    h += 40;
    var s = '<svg class="forget" width="' + width + '" height="' + h + '" viewBox="0 0 ' + width + " " + h + '" role="group" aria-label="' + esc(f.title) + '">';
    for (var i = 0; i <= 4; i++) {
      var v = top * i / 4, x = X(v).toFixed(1);
      s += '<line class="grid" x1="' + x + '" y1="18" x2="' + x + '" y2="' + (h - 30) + '"/><text x="' + x + '" y="' + (h - 18) + '" text-anchor="middle">' + Number(v.toFixed(2)) + " s</text>";
    }
    s += '<text x="12" y="' + (h - 4) + '">' + esc(f.axis) + "</text>";
    rows.forEach(function (r) {
      s += '<text class="lab" x="12" y="' + (r.top + 13) + '">' + esc(r.text) + '</text><line class="tick" x1="12" y1="' + r.y + '" x2="' + (width - 24) + '" y2="' + r.y + '"/>';
      r.dots.forEach(function (p) {
        var cx = p.x, cy = r.y - p.k * 13, d = p.d;
        s += '<g class="zn" tabindex="0" role="button" data-n="' + d.step + '" aria-label="' + esc(r.text + " " + d.s + " s after, step " + d.step) + '"><title>' + d.s + " s, step " + d.step +
          '</title><circle class="hit" cx="' + cx.toFixed(1) + '" cy="' + cy + '" r="12"/><circle class="fdot" cx="' + cx.toFixed(1) + '" cy="' + cy + '" r="5.5"/></g>';
      });
    });
    return "<h3>" + esc(f.title) + "</h3><p>" + esc(f.text) + "</p>" + s + "</svg>";
  }
  function lanesHtml(lanes) {
    if (!lanes.length) return "";
    var end = function (l) { return l.dead ? med(l.react_ms) : Math.max(l.total_ms, med(l.react_ms) + med(l.dark_ms)); };
    var top = nice(Math.max.apply(null, lanes.map(end).concat([100])) * 1.15), dark = lanes.some(function (l) { return l.dark_ms; });
    var bar = function (cls, a, b) { return b > a ? '<div class="lseg ' + cls + '" style="left:' + (a / top * 100).toFixed(2) + "%;width:" + ((b - a) / top * 100).toFixed(2) + '%"></div>' : ""; };
    return '<h3>How fast it changes over</h3><ul class="legend"><li><i class="lk l-old"></i>before the change arrives</li><li><i class="lk l-sw"></i>until the new contract</li>' +
      (dark ? '<li><i class="lk l-dark"></i>no power</li>' : "") + '<li><i class="lk l-new"></i>settled</li></ul>' + lanes.map(function (l) {
        var a = med(l.react_ms), d = a + med(l.dark_ms), z = end(l);
        return '<div class="lane"><p><b>' + esc(l.title) + (l.dead ? ": the power stays off" : ": done in " + secs(z)) + '</b></p><div class="ltrack" role="img" aria-label="' + esc(l.text) + '">' +
          bar("l-old", 0, a) + bar("l-dark", a, l.dead ? top : d) + (l.dead ? "" : bar("l-sw", d, z) + bar("l-new", z, top)) + "</div><p>" + esc(l.text) + ' <span class="k-note">Median of ' + l.n +
          (l.n < l.of ? ". " + (l.of - l.n) + " of " + l.of + " times it was different or nothing changed" : "") + ".</span></p></div>";
      }).join("") + '<p class="k-note">All bars start at the cause and end at ' + secs(top) + ".</p>";
  }
  function summaryHtml(b, width) {
    var sum = b.summary, s = '<p class="lead">' + esc(sum.lead) + "</p>" +
      ((sum.rules || []).length ? '<ul class="rules">' + sum.rules.map(function (r) { return "<li>" + esc(r) + "</li>"; }).join("") + "</ul>" : "");
    if (sum.rows.length || sum.alone.length) s += '<div class="card">' + splitsHtml(b.model, sum) + "</div>";
    if (sum.forget) s += '<div class="card">' + forgetHtml(sum.forget, width - 26) + "</div>";
    if (sum.lanes.length) s += '<div class="card">' + lanesHtml(sum.lanes) + "</div>";
    return s;
  }

  var api = { start: start, path: path, history: history, look: look, move: move, replay: replay, reach: reach, duration: duration, frame: frame, watts: watts, stopSay: stopSay, stopText: stopText,
    skeleton: skeleton, nowHtml: nowHtml, budgetHtml: budgetHtml, answerHtml: answerHtml, missingHtml: missingHtml, logHtml: logHtml, summaryHtml: summaryHtml,
    splitsHtml: splitsHtml, forgetHtml: forgetHtml, lanesHtml: lanesHtml };
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  else root.RigSim = api;
})(this);
