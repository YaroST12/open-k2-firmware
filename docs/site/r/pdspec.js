// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// The Open-K2 results viewer's PD Spec run (link kind "s" / "S", the K2 data frame K2:PDS1): the record's cells, a group summary and
// the run's meta, in the shape every other view has (header, tiles, sections) so view.js draws it. Logic only: no DOM, no network.
//
// The record decode and the K2's own words for a value, a limit and a place are K2Proto's (tools/web/k2proto.js: decodePdSpecRecord,
// pdSpecLimit, pdSpecAt, pdSpecCellText), the one table of the checks the dashboard and the shell also read; the page loads it
// from the site root only for a PD Spec link (view.js), so the card and cable links stay light. This file adds the per-check
// words the Python twin (tools/pdspec_blob.py decode_tool_record) also writes: text, limit_text, at_text.
// Loaded by the page as a script (window.K2PdSpec, before records.js) and by Node as a module (module.exports).
var K2PdSpec = (function () {
  var C = typeof K2Card !== "undefined" ? K2Card : require("./card.js");

  // K2Proto: the page's global once view.js has loaded it, or (Node, the tests) the module in the repository.
  function proto() {
    if (typeof K2Proto !== "undefined") return K2Proto;
    if (typeof module !== "undefined" && module.exports && typeof require === "function") return require("../../../tools/web/k2proto.js");
    throw C.CardError("needs-proto", "This link needs the protocol tables; loading them.");
  }

  // The record as the Python twin gives it (tests/fixtures/qrlink_decoded.json), the run's text apart: the checks carry their words.
  function decode(rec) {
    var P = proto(), d;
    try { d = P.decodePdSpecRecord(rec); } catch (e) { throw C.CardError("bad-record", "This PD Spec record is not whole: " + e.message); }
    var order = P.PDSPEC_CHECKS.map(function (c) { return c.key; });
    d.checks.forEach(function (c) {
      var shown = c.verdict !== "pending" && c.verdict !== "skip" && c.n > 0;
      c.text = shown ? (c.marginal ? "marginal " : "") + P.pdSpecCellText(c.key, c.unit, c.worst, c.b, P.pdSpecCellLo(c)) : "-";
      c.limit_text = shown ? P.pdSpecLimit(c) : null;
      c.at_text = shown ? P.pdSpecAt(c, order.indexOf(c.key)) : null;
    });
    return JSON.parse(JSON.stringify(d));
  }

  function tile(label, status, tone, glyph, word) { return {label: label, status: status, tone: tone, glyph: glyph, word: word}; }
  function row(label, value, tone) { return {label: label, value: String(value), tone: tone || ""}; }

  var GLYPH = {pass: "✓", partial: "~", fail: "✕", skip: "–", noted: "i"};
  var WORD = {pass: "passed", partial: "passed with a note", fail: "failed", skip: "not offered", noted: "not verified"};
  var END_WORD = {done: "Finished", cancelled: "Stopped", fault: "Fault", refused: "Refused", "not run": "Not run"};

  function checkTone(c, P) {
    if (c.verdict === "fail") return "fail";
    if (c.verdict === "pass") return P.pdSpecWordCheck(c.key) && c.worst ? "partial" : "pass";   // a caps finding that passed is a note
    if (c.verdict === "unverified") return P.pdSpecWordCheck(c.key) && c.worst ? "partial" : "noted";   // a word check's note (pdSpecRejudge)
    return "skip";
  }

  function groupTone(g) {
    if (g.fail) return "fail";
    if (g.notes) return "partial";
    if (g.pass) return "pass";
    return g.unverified ? "noted" : "skip";
  }

  // The counts of a group, then (apart) its worst finding.
  function counts(g) {
    var s = [];
    if (g.pass) s.push(g.pass + " pass" + (g.notes ? " (" + g.notes + " with a note)" : ""));
    if (g.fail) s.push(g.fail + " fail");
    if (g.unverified) s.push(g.unverified + " not verified");
    if (g.skip) s.push(g.skip + " skipped");
    return s.length ? s.join(", ") : "not run";
  }

  // A caps family (caps_families: the PDO order, then one per PD revision): the tone and the words of its counts.
  function famTone(f) { return !f.selected ? "skip" : f.fail ? "fail" : f.notes ? "partial" : "pass"; }
  function famCounts(f) {
    if (!f.selected) return "not run";
    return f.fail || f.notes ? [f.fail ? f.fail + " fail" : "", f.notes ? f.notes + " note" + (f.notes > 1 ? "s" : "") : ""].filter(Boolean).join(", ") : "no finding";
  }

  function checkRows(c, P) {
    if (c.verdict === "skip") return [row("Verdict", "skipped: " + (c.skip || "no reason"), "skip")];
    if (c.verdict === "pending") return [row("Verdict", "not run", "skip")];
    var tone = checkTone(c, P), rows = [row("Verdict", c.marginal ? "marginal, over by at most 2 ms on the wire" : WORD[tone], tone)];
    if (c.n > 0) {
      rows.push(row("Worst", c.text, c.verdict === "fail" ? "fail" : ""));
      if (c.limit_text) rows.push(row("Limit", c.limit_text));
      if (c.at_text) rows.push(row("Seen at", c.at_text));
    }
    rows.push(row("Count", c.n), row("Fails", c.fails, c.fails ? "fail" : ""));
    if (c.penalty !== 0) rows.push(row("Penalty", c.penalty === null ? "not known" : c.penalty + " (weight " + c.weight + ")", "fail"));
    if (tone === "partial") rows.push(row("Note", P.pdSpecNoteText(c.key, c.worst, P.pdSpecCellLo(c))));
    return rows;
  }

  function view(d) {
    var P = proto(), t = d.tally, m = d.meta;
    var penalty = d.checks.some(function (c) { return c.penalty === null; }) ? null : d.checks.reduce(function (s, c) { return s + c.penalty; }, 0);
    var score = penalty === null ? "not known" : penalty + " (0 = ideal)";
    var end = (END_WORD[d.end] || d.end) + (d.why ? ": " + d.why : "");
    var facts = [end, "Score " + score, t.pass + " pass, " + t.fail + " fail, " + t.skip + " skipped" +
      (t.unverified ? ", " + t.unverified + " not verified" : "")];
    if (d.claim) facts.push(d.claim.text);   // the revision claim (k2proto pdSpecClaimSum)
    var cable = m.cable ? m.cable_text : "none presented";
    var run = [row("Run", end, d.end === "done" ? "" : "partial"), row("Families", m.families_text), row("Cable", cable),
      row("Source revision", m.revision_text)];
    if (d.claim) run.push(row("Revision claim", d.claim.text, d.claim.verdict));
    run.push(row("Score", score, penalty === 0 ? "pass" : "partial"));
    if (d.unconfirmed) run.push(row("Return to 5 V", "not confirmed: unplug the charger", "fail"));
    if (m.notes) run.push(row("Caps notes", m.notes));
    run.push(row("Record", "version " + d.version));
    var sections = [{title: "The run", groups: [{title: "What was checked", tone: "", rows: run}], empty: ""}];
    var by = {}, fam = {};
    d.checks.forEach(function (c) { by[c.key] = c; });
    P.PDSPEC_CHECKS.forEach(function (x) { fam[x.key] = x.fam; });
    if (d.caps_families) {
      sections.push({title: "Caps by PD revision", empty: "", groups: d.caps_families.map(function (f) {
        var rows = [row("Result", famCounts(f), famTone(f))];
        if (f.worst) rows.push(row("Worst", f.worst.label + ": " + f.worst.text, "fail"));
        return {title: f.name, tone: famTone(f), rows: rows};
      })});
    }
    d.groups.forEach(function (g) {   // by key family, each in key order
      var cells = P.PDSPEC_BY_KEY.filter(function (k) { return fam[k] === g.fam && by[k]; }).map(function (k) { return by[k]; });
      sections.push({title: g.group + " (" + counts(g) + ")", empty: "",
        groups: cells.map(function (c) { return {title: P.pdSpecRef(c.key) + " " + c.label, tone: checkTone(c, P), rows: checkRows(c, P)}; })});
    });
    var tiles = [];
    if (d.claim) tiles.push(tile(d.claim.head, d.claim.body, d.claim.verdict, GLYPH[d.claim.verdict], WORD[d.claim.verdict]));
    d.groups.forEach(function (g, gi) {
      var tone = groupTone(g);
      if (g.fam === "C" && d.caps_families) {   // the caps cells by the revision their rule comes from, not one tile: which revision fits the charger
        d.caps_families.forEach(function (f) {
          var ft = famTone(f);
          tiles.push(tile(f.name, famCounts(f) + (f.worst ? ". Worst: " + f.worst.label + ", " + f.worst.text : ""), ft, GLYPH[ft], WORD[ft]));
        });
        return;
      }
      tiles.push(tile(g.group, counts(g) + (g.worst ? ". Worst: " + g.worst.label + ", " + g.worst.text : ""), tone, GLYPH[tone], WORD[tone]));
    });
    return {kind: "pdspec", kicker: "Open-K2 PD Spec check", badges_title: "Result by family", full_title: "Every check",
      header: {title: "PD Spec check", facts: facts, ident: "PD Spec · families: " + m.families_text + " · cable: " + cable +
        " · source revision: " + m.revision_text},
      badges: tiles, sections: sections};
  }

  return {decode: decode, view: view};
})();

if (typeof module !== "undefined" && module.exports) module.exports = K2PdSpec;
