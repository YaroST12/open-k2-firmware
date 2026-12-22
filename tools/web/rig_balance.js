/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright (C) 2026 Yaraslau Furman */
/* The rig view's Balance section: rig.json's "balance" (tools/k2_rig_balance.py) and the rows in, markup and SVG out.
   No DOM here: tools/web/rig.html does the events. Needs rig.js. */
(function (root) {
  "use strict";
  var R = typeof require === "function" ? require("./rig.js") : root.RigView;
  var esc = R.esc;

  var LEVEL = { off: "off", idle: "5 V", mid: "9 V", max: "best offer" };
  var ORDER = ["off", "idle", "mid", "max", "epr"];
  var NARROW = 640, MAX_NODES = 8;

  function span(ms) {
    if (ms === null || ms === undefined) return "not seen";
    if (ms < 1000) return Math.round(ms) + " ms";
    return (ms / 1000).toFixed(ms < 10000 ? 2 : 1) + " s";
  }
  function stat(s) {
    if (!s) return "not seen";
    return span(s.median) + (s.min === s.max ? "" : " (" + span(s.min) + " to " + span(s.max) + ")") + ", n=" + s.n;
  }
  // a method in one or two words, and the line that draws it
  function style(method) {
    if (/Hard Reset/.test(method)) return { cls: "m-reset", word: "Hard Reset" };
    if (/supply cut/.test(method)) return { cls: "m-cut", word: "supply cut" };
    if (/^own/.test(method) || method === "nothing") return { cls: "m-own", word: "own port only" };
    if (/VBUS dip/.test(method)) return { cls: "m-soft", word: "VBUS dip" };
    if (/VBUS moved/.test(method)) return { cls: "m-soft", word: "VBUS moved" };
    return { cls: "m-soft", word: "soft" };
  }
  function watts(u, w) { return w === null || w === undefined ? u + " off" : u + " " + Math.round(w) + " W"; }
  function key(u) { return '<i class="key"></i>'; }

  // ---- findings and limit ----------------------------------------------------------------------------------------------
  function headHtml(b) {
    var run = b.run, s = b.model ? "" : '<p class="k-note">' + esc(b.limit) + "</p>";   // the diagram says it
    if (run) {
      s += '<p class="k-note">Walk: seed ' + esc(run.seed) + ", " +
        esc(run.repeats ? run.repeats + " repeats of each transition" : run.minutes + " minutes") + ", " + esc(run.races) +
        " races" + (run.total ? ", " + esc(run.covered) + " of " + esc(run.total) + " transitions done" : "") + ".</p>";
    }
    s += b.findings.length ? '<ul class="findings">' + b.findings.map(function (f) { return "<li>" + esc(f) + "</li>"; }).join("") + "</ul>"
      : '<p class="k-note">No finding yet.</p>';
    return s;
  }

  // ---- power map ---------------------------------------------------------------------------------------------------------
  function levelsOf(b) {
    var seen = { off: 1, idle: 1, max: 1 };
    b.states.forEach(function (s) { Object.keys(s.ports).forEach(function (u) { seen[s.ports[u]] = 1; }); });
    if (b.run && b.run.mid) seen.mid = 1;
    return ORDER.filter(function (l) { return seen[l]; });
  }
  function stateAt(b, ports) {
    for (var i = 0; i < b.states.length; i++) {
      var s = b.states[i];
      if (b.units.every(function (u) { return s.ports[u] === ports[u]; })) return i;
    }
    return -1;
  }
  // what the ports in use are offered together, when there are two or more
  function totalWatts(b, v) {
    var w = b.units.map(function (u) { return v.w[u]; }).filter(function (x) { return x !== null && x !== undefined; });
    return w.length < 2 ? "" : Math.round(w.reduce(function (a, c) { return a + c; }, 0)) + " W total";
  }
  function cell(b, ports) {
    var i = stateAt(b, ports);
    if (i < 0) {
      var free = b.units.every(function (u) { return ports[u] === "off"; });
      return '<td class="none">' + (free ? "all free" : "not visited") + "</td>";
    }
    var s = b.states[i], lines = s.variants.map(function (v) {
      var total = totalWatts(b, v);
      return '<span class="var">' + (total ? '<b class="total">' + total + "</b>" : "") + b.units.map(function (u) {
        return '<span class="u-' + u + '">' + key(u) + esc(watts(b.names[u], v.w[u])) + "</span>";
      }).join("") + (v.when ? '<small class="when">' + esc(v.when) + "</small>" : "") +
        (s.consistent ? "" : "<small>n=" + esc(v.n) + "</small>") + "</span>";
    }).join("");
    return '<td class="' + (s.consistent ? "" : "differs") + '"><button class="cellbtn" data-state="' + i + '" aria-label="' +
      esc(s.text + ": show the offers") + '">' + (s.consistent ? "" : "<b>! offers differed</b>") + lines + "</button></td>";
  }
  function table(b, levels, rowUnit, colUnit, fixed) {
    var name = function (u) { return esc(b.names[u]); };
    var head = colUnit ? levels.map(function (l) { return '<th scope="col" class="u-' + colUnit + '">' + name(colUnit) + " " + LEVEL[l] + "</th>"; }).join("")
      : '<th scope="col">offered</th>';
    var body = levels.map(function (r) {
      var cells = (colUnit ? levels : [null]).map(function (c) {
        var ports = {};
        Object.keys(fixed).forEach(function (u) { ports[u] = fixed[u]; });
        ports[rowUnit] = r;
        if (colUnit) ports[colUnit] = c;
        return cell(b, ports);
      }).join("");
      return '<tr><th scope="row" class="u-' + rowUnit + '">' + name(rowUnit) + " " + LEVEL[r] + "</th>" + cells + "</tr>";
    }).join("");
    var cap = Object.keys(fixed).map(function (u) { return "With " + b.names[u] + " " + LEVEL[fixed[u]]; }).join(", ");
    return '<table class="map">' + (cap ? "<caption>" + esc(cap) + "</caption>" : "") + "<thead><tr><th></th>" + head + "</tr></thead><tbody>" +
      body + "</tbody></table>";
  }
  function mapHtml(b) {
    if (!b.states.length) return "";
    var levels = levelsOf(b), u = b.units, s = "";
    if (u.length === 1) s = table(b, levels, u[0], null, {});
    else if (u.length === 2) s = table(b, levels, u[0], u[1], {});
    else levels.forEach(function (l) { var fixed = {}; fixed[u[2]] = l; s += table(b, levels, u[0], u[1], fixed); });
    var cables = b.cables || {}, with_ = u.some(function (x) { return cables[x] && cables[x] !== "none"; });
    var note = with_ && !b.model ? '<p class="k-note cables">Cable presented: ' +
      esc(u.map(function (x) { return b.names[x] + " " + (cables[x] || "none"); }).join(", ")) + ".</p>" : "";
    return note + '<div class="maps">' + s + "</div>";
  }
  // the offers behind one state, per port and variant
  function stateHtml(b, i) {
    var s = b.states[i];
    return '<h3>' + esc(s.text) + " (" + esc(s.visits) + " visit" + (s.visits > 1 ? "s" : "") + ")</h3>" + s.variants.map(function (v) {
      return '<div class="outcomes">' + b.units.map(function (u) {
        var offers = v.offers[u];
        return '<div class="u-' + u + '"><h4>' + key(u) + esc(watts(b.names[u], v.w[u])) + "</h4>" +
          (offers ? "<ul>" + offers.map(function (o) { return "<li>" + esc(o) + "</li>"; }).join("") + "</ul>" : "<p>no list</p>") + "</div>";
      }).join("") + "</div>" + '<p class="k-note">' + (totalWatts(b, v) ? esc(totalWatts(b, v)) + ". " : "") +
        (v.when ? "When: " + esc(v.when) + ". " : "") + "Seen " + esc(v.n) + " time" + (v.n > 1 ? "s" : "") + ", such as after " +
        esc(v.paths[0].join(", then ")) + (v.settled ? "." : ". The charger was still changing.") + "</p>";
    }).join("");
  }

  // ---- diagram of the splits ----------------------------------------------------------------------------------------------
  function nodeLines(b, sp) {
    var lines = b.units.filter(function (u) { return sp.w[u] !== null && sp.w[u] !== undefined; })
      .map(function (u) { return { unit: u, text: watts(b.names[u], sp.w[u]) }; });
    var m = /\(list (\d+)\)$/.exec(sp.label);
    if (m) lines.push({ unit: "", text: "list " + m[1] });
    return lines.length ? lines : [{ unit: "", text: "all ports free" }];
  }
  function layout(b, width) {
    var vertical = width < NARROW, groups = {};
    b.splits.forEach(function (sp) { (groups[sp.in_use] = groups[sp.in_use] || []).push(sp); });
    var keys = Object.keys(groups).map(Number).sort(function (a, c) { return a - c; });
    var most = Math.max.apply(null, keys.map(function (k) { return groups[k].length; }));
    var nodes = {}, W = width, H;
    var nw = vertical ? Math.min(150, (W - 12 * (most - 1) - 8) / most) : Math.min(150, W / keys.length - 40);
    var heights = {};
    b.splits.forEach(function (sp) { heights[sp.id] = 14 * nodeLines(b, sp).length + 12; });
    var hmax = Math.max.apply(null, b.splits.map(function (sp) { return heights[sp.id]; }));
    var gap = vertical ? 90 : 76;
    H = vertical ? keys.length * hmax + (keys.length - 1) * gap + 40 : Math.max(most * hmax + (most - 1) * gap + 40, 130);   // room for bowed lines
    keys.forEach(function (k, i) {
      var list = groups[k];
      list.forEach(function (sp, j) {
        var x, y;
        if (vertical) {
          x = (W / list.length) * (j + 0.5) - nw / 2;
          y = 20 + i * (hmax + gap);
        } else {
          x = keys.length === 1 ? (W - nw) / 2 : 6 + i * (W - nw - 12) / (keys.length - 1);
          y = (H / list.length) * (j + 0.5) - heights[sp.id] / 2;
        }
        nodes[sp.id] = { x: x, y: y, w: nw, h: heights[sp.id] };
      });
    });
    return { nodes: nodes, width: W, height: H, vertical: vertical };
  }
  // where the ray from a box's centre towards a point leaves the box
  function border(n, px, py) {
    var cx = n.x + n.w / 2, cy = n.y + n.h / 2, dx = px - cx, dy = py - cy;
    var k = Math.min(dx ? (n.w / 2 + 3) / Math.abs(dx) : 1e9, dy ? (n.h / 2 + 3) / Math.abs(dy) : 1e9);
    return [cx + dx * k, cy + dy * k];
  }
  function overlaps(a, c) { return a.x < c.x + c.w && c.x < a.x + a.w && a.y < c.y + c.h && c.y < a.y + a.h; }
  function diagram(b, width) {
    if (b.splits.length > MAX_NODES || !b.arrows.length) return { svg: "", labelled: false };
    var g = layout(b, width), pairs = {}, boxes = b.splits.map(function (sp) { return g.nodes[sp.id]; }), placed = [];
    b.arrows.forEach(function (a, i) {
      var k = a.from + ">" + a.to;
      (pairs[k] = pairs[k] || []).push(i);
    });
    var edges = [], labels = [], full = true;
    Object.keys(pairs).sort().forEach(function (k) {
      var list = pairs[k], a = b.arrows[list[0]], from = g.nodes[a.from], to = g.nodes[a.to];
      if (!from || !to) return;
      var x1 = from.x + from.w / 2, y1 = from.y + from.h / 2, x2 = to.x + to.w / 2, y2 = to.y + to.h / 2;
      var len = Math.hypot(x2 - x1, y2 - y1) || 1, bow = pairs[a.to + ">" + a.from] ? 30 : 0;
      var cx = (x1 + x2) / 2 - (y2 - y1) / len * bow * 2, cy = (y1 + y2) / 2 + (x2 - x1) / len * bow * 2;
      var p = border(from, cx, cy), q = border(to, cx, cy);
      var at = function (t) {
        return [(1 - t) * (1 - t) * p[0] + 2 * (1 - t) * t * cx + t * t * q[0], (1 - t) * (1 - t) * p[1] + 2 * (1 - t) * t * cy + t * t * q[1]];
      };
      // one line per direction, drawn in the style of the hardest of its causes
      var hard = list.slice().sort(function (m, n) { return rank(b.arrows[n]) - rank(b.arrows[m]); })[0];
      edges.push({ d: "M" + p[0].toFixed(1) + " " + p[1].toFixed(1) + " Q" + cx.toFixed(1) + " " + cy.toFixed(1) + " " + q[0].toFixed(1) + " " + q[1].toFixed(1),
                   cls: style(b.arrows[hard].method).cls, arrow: hard });
      var rows = [];
      list.forEach(function (i) {
        var x = b.arrows[i];
        rows.push({ text: x.cause, arrow: i });
        rows.push({ text: (x.total_ms ? span(x.total_ms.median) + ", " : "") + style(x.method).word, arrow: i });
      });
      var w = Math.max.apply(null, rows.map(function (r) { return r.text.length; })) * 6 + 8, h = rows.length * 12 + 4;
      var spot = null;
      [0.5, 0.38, 0.62, 0.28, 0.72, 0.2, 0.8].some(function (t) {
        var c = at(t), box = { x: c[0] - w / 2, y: c[1] - h / 2, w: w, h: h };
        if (box.x < 0 || box.x + w > g.width || box.y < 0 || box.y + h > g.height) return false;
        if (boxes.concat(placed).some(function (o) { return overlaps(box, o); })) return false;
        spot = box;
        return true;
      });
      if (spot) placed.push(spot); else full = false;
      labels.push({ rows: rows, box: spot, mid: at(0.42), list: list });
    });
    var s = '<svg class="flow" width="' + g.width + '" height="' + g.height.toFixed(0) + '" viewBox="0 0 ' + g.width + " " + g.height.toFixed(0) +
      '" role="group" aria-label="The splits of the power and what moves between them">' +
      '<defs><marker id="ah" viewBox="0 0 8 8" refX="7" refY="4" markerWidth="8" markerHeight="8" orient="auto" markerUnits="userSpaceOnUse">' +
      '<path d="M0 0L8 4L0 8z" class="ahead"/></marker></defs>';
    edges.forEach(function (e) {
      s += '<path class="edge ' + e.cls + '" d="' + e.d + '" marker-end="url(#ah)"/><path class="edgehit" data-arrow="' + e.arrow + '" d="' + e.d + '"/>';
    });
    b.splits.forEach(function (sp) {
      var n = g.nodes[sp.id], lines = nodeLines(b, sp);
      s += '<g class="node"><title>' + esc(sp.states.join("; ")) + '</title><rect x="' + n.x.toFixed(1) + '" y="' + n.y.toFixed(1) + '" width="' + n.w.toFixed(1) +
        '" height="' + n.h + '" rx="6"/>';
      lines.forEach(function (l, i) {
        var y = n.y + 17 + i * 14;
        if (l.unit) s += '<rect class="key u-' + l.unit + '" x="' + (n.x + 8).toFixed(1) + '" y="' + (y - 8) + '" width="8" height="8" rx="2"/>';
        s += '<text x="' + (n.x + (l.unit ? 22 : 8)).toFixed(1) + '" y="' + y + '">' + esc(l.text) + "</text>";
      });
      s += "</g>";
    });
    // words on the arrows when they all fit, numbers into the list below when they do not
    labels.forEach(function (l) {
      if (full) {
        s += '<g class="elabel"><rect x="' + l.box.x.toFixed(1) + '" y="' + l.box.y.toFixed(1) + '" width="' + l.box.w + '" height="' + l.box.h + '" rx="4"/>';
        l.rows.forEach(function (r, i) {
          s += '<text class="' + (i % 2 ? "sub" : "") + '" data-arrow="' + r.arrow + '" x="' + (l.box.x + l.box.w / 2).toFixed(1) + '" y="' + (l.box.y + 12 + i * 12).toFixed(1) +
            '" text-anchor="middle">' + esc(r.text) + "</text>";
        });
        s += "</g>";
      } else {
        l.list.forEach(function (i, k) {
          s += '<g class="num" data-arrow="' + i + '"><circle cx="' + (l.mid[0] + k * 17 - (l.list.length - 1) * 8.5).toFixed(1) + '" cy="' + l.mid[1].toFixed(1) + '" r="8"/>' +
            '<text x="' + (l.mid[0] + k * 17 - (l.list.length - 1) * 8.5).toFixed(1) + '" y="' + (l.mid[1] + 3.5).toFixed(1) + '" text-anchor="middle">' + (i + 1) + "</text></g>";
        });
      }
    });
    return { svg: s + "</svg>", labelled: full };
  }
  function rank(a) { return { "m-own": 0, "m-soft": 1, "m-reset": 2, "m-cut": 3 }[style(a.method).cls]; }
  // the same moves as a list, each a button: the reading order of the diagram, and all of it when the diagram is left out
  function arrowsHtml(b) {
    if (!b.arrows.length) return '<p class="k-note">No move between splits was seen.</p>';
    return '<ol class="moves">' + b.arrows.map(function (a, i) {
      var st = style(a.method);
      return '<li><button class="k-btn" data-arrow="' + i + '">' + esc(a.cause) + ": " + esc(b.splits[a.from].label) + " to " + esc(b.splits[a.to].label) + "</button> " +
        '<span class="how"><svg width="26" height="8" aria-hidden="true"><path class="edge ' + st.cls + '" d="M1 4H25"/></svg> ' + esc(st.word) +
        (a.total_ms ? ", median " + esc(stat(a.total_ms)) : ", n=" + esc(a.n)) + "</span></li>";
    }).join("") + "</ol>";
  }

  // ---- timing ----------------------------------------------------------------------------------------------------------
  var PARTS = [["react_ms", "react"], ["renegotiate_ms", "renegotiate"], ["dark_ms", "dark"]];
  function seen(g) { return !!g.dips || PARTS.some(function (p) { return g[p[0]]; }); }
  // a dip is not a reaction: it has its own words beside the row, never a mark on the react line
  function dipText(g) {
    var d = g.dips;
    if (!d) return "";
    function over(s) { return span(s.median) + (s.min === s.max ? "" : " (" + span(s.min) + " to " + span(s.max) + ")"); }
    return "VBUS dip in " + d.n + " of " + g.n + ": down to " + (d.low_mv / 1000).toFixed(2) + " V for " +
      (d.ms ? over(d.ms) + " ±" + Math.round(d.res_ms) + " ms" : "under " + span(d.max_ms)) + ", starting " + over(d.at_ms) +
      " after the trigger.";
  }
  // one axis for a group of rows: 0 to a round number at or over the longest, with its ticks
  function scale(groups, width) {
    var max = 100;
    groups.forEach(function (g) { PARTS.forEach(function (p) { if (g[p[0]] && g[p[0]].max > max) max = g[p[0]].max; }); });
    var n = Math.max(2, Math.floor((width - 86) / 110)), raw = max / n, mag = Math.pow(10, Math.floor(Math.log(raw) / Math.LN10));
    var step = [1, 2, 5, 10].filter(function (k) { return k * mag >= raw - 1e-9; })[0] * mag, top = Math.ceil(max / step - 1e-9) * step;
    var ticks = [];
    for (var i = 0; i * step <= top + 1e-9; i++) ticks.push(i * step);
    return { top: top, ticks: ticks };
  }
  function methodsText(g) {
    return Object.keys(g.methods).map(function (m) { return m + " " + g.methods[m] + " of " + g.n; }).join("; ");
  }
  function strip(g, sc, width) {
    var top = sc.top;
    var left = 78, right = 8, parts = PARTS.filter(function (p) { return g[p[0]]; }), h = parts.length * 16 + 4;
    var X = function (v) { return left + v / top * (width - left - right); };
    var s = '<svg class="strip u-' + g.unit + '" width="' + width + '" height="' + h + '" viewBox="0 0 ' + width + " " + h + '" role="img" aria-label="' +
      esc(parts.map(function (p) { return p[1] + " " + stat(g[p[0]]); }).join("; ")) + '">';
    sc.ticks.forEach(function (t) {
      s += '<line class="grid" x1="' + X(t).toFixed(1) + '" y1="0" x2="' + X(t).toFixed(1) + '" y2="' + h + '"/>';
    });
    parts.forEach(function (p, i) {
      var y = 10 + i * 16;
      s += '<text x="0" y="' + (y + 3.5) + '">' + p[1] + "</text>";
      g.repeats.forEach(function (r) {
        var v = r[p[0]];
        if (v !== null && v !== undefined) s += '<circle class="dot" cx="' + X(v).toFixed(1) + '" cy="' + y + '" r="4"><title>step ' + esc(r.n) + ": " + esc(span(v)) + "</title></circle>";
      });
      var x = X(g[p[0]].median).toFixed(1);
      s += '<line class="median" x1="' + x + '" y1="' + (y - 7) + '" x2="' + x + '" y2="' + (y + 7) + '"/>';
    });
    return s + "</svg>";
  }
  function axis(sc, width) {
    var top = sc.top, left = 78, right = 8, X = function (v) { return left + v / top * (width - left - right); };
    var s = '<svg class="strip axis" width="' + width + '" height="14" viewBox="0 0 ' + width + ' 14" aria-hidden="true">';
    sc.ticks.forEach(function (t) {
      var x = X(t);
      s += '<text x="' + x.toFixed(1) + '" y="11" text-anchor="' + (x > width - 30 ? "end" : t ? "middle" : "start") + '">' + esc(t ? span(t) : "0") + "</text>";
    });
    return s + "</svg>";
  }
  function timingRow(b, g, i, sc, width) {
    return '<div class="trow u-' + g.unit + '"><p><button class="k-btn" data-trow="' + i + '">' + key(g.unit) + esc(g.cause) +
      (g.role === "other" ? ", on " + esc(b.names[g.unit]) : "") + "</button> <span class=\"how\">" + esc(methodsText(g)) +
      (g.gone || []).map(function (x) { return "; " + esc(x[0]) + " no longer offered, moved to " + esc(x[1]) + " " + esc(x[2]) + " times"; }).join("") +
      (g.taken_away ? "; got less than it held " + esc(g.taken_away) + " times" : "") + "</span></p>" +
      (PARTS.some(function (p) { return g[p[0]]; }) ? strip(g, sc, width) : "") + (g.dips ? '<p class="dips">' + esc(dipText(g)) + "</p>" : "") +
      '<p class="vals">' + PARTS.filter(function (p) { return g[p[0]]; }).map(function (p) {
        return "<span>" + p[1] + " median " + esc(stat(g[p[0]])) + "</span>";
      }).join("") + (g.dark_ms && g.dark_res_ms ? "<span>dark resolution " + esc(span(g.dark_res_ms)) + "</span>" : "") +
      (g.res_ms ? "<span>times across units ±" + esc(Math.round(g.res_ms)) + " ms</span>" : "") + "</p></div>";
  }
  function timingHtml(b, width) {
    var quiet = [], others = [], own = [];
    b.timing.forEach(function (g, i) {
      if (seen(g)) (g.role === "other" ? others : own).push([g, i]);
      else if (g.role === "other") quiet.push(g.cause + " on " + b.names[g.unit] + " (n=" + g.n + ")");
    });
    function rows(list) {
      var sc = scale(list.map(function (x) { return x[0]; }), width);
      return (list.some(function (x) { return PARTS.some(function (p) { return x[0][p[0]]; }); }) ? axis(sc, width) : "") + list.map(function (x) { return timingRow(b, x[0], x[1], sc, width); }).join("");
    }
    var s = others.length ? rows(others) : '<p class="k-note">No change on another port was seen.</p>';
    if (others.concat(own).some(function (x) { return x[0].dips; }))
      s = '<p class="k-note">A VBUS dip is not a reaction, so it is written under its row. Samples are 20 ms apart: a dip may be deeper than read.</p>' + s;
    if (quiet.length) s += '<p class="k-note">No change seen: ' + esc(quiet.join("; ")) + ".</p>";
    if (own.length) s += '<details><summary>On the port that acts (' + own.length + ")</summary>" + rows(own) + "</details>";
    return s;
  }

  // ---- the VBUS of every repeat, laid over each other ----------------------------------------------------------------------
  // rows -> one trace per step number: points {t, v} with t in s from the step's trigger.
  function overlay(b, rows, unit, steps, totalMs) {
    var byN = {};
    b.transitions.forEach(function (t) { byN[t.n] = t; });
    var after = Math.min(Math.max((totalMs || 0) / 1000 + 1, 2), 20), mine = [];
    rows.forEach(function (r) {
      if (r.unit !== unit) return;
      if (r.kind === "power" && r.valid !== false && r.vbus_mv !== undefined) {
        if (r.span_ms && r.vbus_min !== undefined && r.vbus_mv - r.vbus_min > 300) mine.push({ t: r.t - r.span_ms / 2000, v: r.vbus_min / 1000 });
        mine.push({ t: r.t, v: r.vbus_mv / 1000 });
      } else if (r.kind === "trace" && r.mv !== undefined) mine.push({ t: r.t, v: r.mv / 1000 });
    });
    mine.sort(function (a, c) { return a.t - c.t; });
    var traces = steps.filter(function (n) { return byN[n]; }).map(function (n) {
      var at = byN[n].t_trigger, pts = [], before = null;
      for (var i = 0; i < mine.length; i++) {
        var t = mine[i].t - at;
        if (t < -0.5) before = mine[i].v;
        else if (t <= after) pts.push({ t: t, v: mine[i].v });
        else break;
      }
      if (before !== null) pts.unshift({ t: -0.5, v: before });
      if (pts.length) pts.push({ t: after, v: pts[pts.length - 1].v });
      return { n: n, at: at, cause: byN[n].cause, pts: pts };
    });
    return { unit: unit, t0: -0.5, t1: after, traces: traces };
  }
  // the reading of every trace at time t: the latest point at or before it
  function overlayAt(o, t) {
    var lo = null, hi = null;
    o.traces.forEach(function (tr) {
      var v = null;
      for (var i = 0; i < tr.pts.length && tr.pts[i].t <= t; i++) v = tr.pts[i].v;
      if (v === null) return;
      lo = lo === null ? v : Math.min(lo, v);
      hi = hi === null ? v : Math.max(hi, v);
    });
    return lo === null ? null : { lo: lo, hi: hi };
  }
  function overlayX(o, t, width) { return 40 + (t - o.t0) / (o.t1 - o.t0) * (width - 48); }
  function overlayT(o, x, width) { return Math.min(Math.max(o.t0 + (x - 40) / (width - 48) * (o.t1 - o.t0), o.t0), o.t1); }
  function overlaySvg(o, width) {
    var h = 180, top = 8, base = 156, vmax = 5;
    o.traces.forEach(function (tr) { tr.pts.forEach(function (p) { if (p.v > vmax) vmax = p.v; }); });
    var step = vmax > 30 ? 10 : vmax > 12 ? 5 : vmax > 6 ? 2 : 1;
    vmax = Math.ceil(vmax * 1.05 / step) * step;
    var Y = function (v) { return base - v / vmax * (base - top); }, X = function (t) { return overlayX(o, t, width); };
    var s = '<svg class="over u-' + o.unit + '" width="' + width + '" height="' + h + '" viewBox="0 0 ' + width + " " + h + '" role="img" aria-label="VBUS of ' +
      o.traces.length + ' repeats, time from the trigger">';
    for (var v = 0; v <= vmax + 1e-9; v += step) {
      s += '<line class="grid" x1="40" y1="' + Y(v).toFixed(1) + '" x2="' + (width - 8) + '" y2="' + Y(v).toFixed(1) + '"/><text x="36" y="' + (Y(v) + 3.5).toFixed(1) +
        '" text-anchor="end">' + v + " V</text>";
    }
    R.ticks(o.t0, o.t1, Math.max(5, Math.floor(width / 100))).forEach(function (t) {
      s += '<text x="' + X(t).toFixed(1) + '" y="' + (h - 8) + '" text-anchor="' + (X(t) > width - 24 ? "end" : "middle") + '">' + esc(Number(t.toFixed(2))) + " s</text>";
    });
    s += '<line class="trig" x1="' + X(0).toFixed(1) + '" y1="' + top + '" x2="' + X(0).toFixed(1) + '" y2="' + base + '"/>';
    o.traces.forEach(function (tr) {
      if (!tr.pts.length) return;
      var d = "M" + X(tr.pts[0].t).toFixed(1) + " " + Y(tr.pts[0].v).toFixed(1);
      for (var i = 1; i < tr.pts.length; i++) d += "H" + X(tr.pts[i].t).toFixed(1) + "V" + Y(tr.pts[i].v).toFixed(1);
      s += '<path class="vline" d="' + d + '"/>';
    });
    s += '<line class="cross" x1="0" y1="' + top + '" x2="0" y2="' + base + '" visibility="hidden"/>';
    return s + "</svg>";
  }
  function overlayHtml(b, o, title, width) {
    return "<h3>" + key(o.unit) + esc(title) + "</h3>" + '<p class="k-note">' + esc(b.names[o.unit]) + "'s VBUS, " + o.traces.length + " repeat" +
      (o.traces.length === 1 ? "" : "s") + " laid over each other. Time 0 is the trigger.</p>" + overlaySvg(o, width) +
      '<p class="k-note overread" role="status">Move over the plot to read the voltages.</p><p class="jumps">' + o.traces.map(function (tr) {
        return '<button class="k-btn zt" data-t="' + tr.at + '" data-to="' + (tr.at + o.t1) + '">Step ' + esc(tr.n) + " at " + esc(tr.at.toFixed(2)) + " s</button>";
      }).join("") + "</p>";
  }

  var api = { span: span, stat: stat, style: style, headHtml: headHtml, mapHtml: mapHtml, stateHtml: stateHtml, diagram: diagram,
    arrowsHtml: arrowsHtml, timingHtml: timingHtml, overlay: overlay, overlayAt: overlayAt, overlayT: overlayT, overlayX: overlayX,
    overlayHtml: overlayHtml, MAX_NODES: MAX_NODES };
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  else root.RigBalance = api;
})(this);
