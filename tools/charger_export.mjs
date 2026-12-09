#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Merge a charger file the dashboard's Publish button saved into docs/charger-tests/<slug>/charger.json (the site's /chargers/
// page), with the rules of the charger-submission workflow (tools/web/chargerfile.js): an entry replaces its own list (same
// fingerprint, same identity VID:PID when both have one) or adds one. The folder is the name: --brand + --model (or the file's own)
// pick it, the same name always the same folder; no name is refused, as on the form; with --slug the folder is fixed and another charger's file is refused unless --force starts it over. The flags of tools/charger_export.py add what the K2
// cannot know: a given flag replaces its field (the charger's meta; the list meta goes to every list of the saved file).
//   node tools/charger_export.mjs <saved.json> [--slug baseus-140w] [--force] [--out-dir docs/charger-tests]
//     [--brand B --model M --ports 2C1A --model-no N --version V --link URL --photo label.png]   (--ports needed with a name)
//     [--port C1 --other-ports no|"A1 phone" --cable-used C --notes T]
import { createRequire } from "node:module";
import { readFileSync, writeFileSync, mkdirSync, existsSync, readdirSync, rmSync, statSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const require = createRequire(import.meta.url);
const F = require("./web/chargerfile.js");
const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const USAGE = "usage: charger_export.mjs <saved.json> [--slug s] [--force] [--out-dir d] [--brand B] [--model M] [--ports 2C1A] [--model-no N] [--version V] " +
  "[--link URL] [--photo file] [--port P] [--other-ports no|what] [--cable-used C] [--notes T]";
const META_FLAGS = { "--brand": "brand", "--model": "model", "--model-no": "model_no", "--version": "version", "--link": "link", "--ports": "ports" };
const LIST_FLAGS = { "--port": "port", "--cable-used": "cable_used", "--notes": "notes" };

export function main(argv, out = console) {
  const a = { force: false, outDir: path.join(ROOT, "docs/charger-tests"), slug: null, file: null, meta: {}, lm: {}, photo: null };
  for (let i = 0; i < argv.length; i++) {
    const s = argv[i];
    if (s === "--force") a.force = true;
    else if (s === "--slug") a.slug = argv[++i];
    else if (s === "--out-dir") a.outDir = argv[++i];
    else if (s === "--photo") a.photo = argv[++i];
    else if (META_FLAGS[s]) a.meta[META_FLAGS[s]] = s === "--ports" ? F.portsNorm(argv[++i]) : argv[++i];
    else if (LIST_FLAGS[s]) a.lm[LIST_FLAGS[s]] = argv[++i];
    else if (s === "--other-ports") {
      const v = String(argv[++i] || "").trim();
      if (v.toLowerCase() === "yes") { out.error('--other-ports: say which ports were loaded and with what ("A1 phone"), or no'); return 2; }
      a.lm.other_ports = v.toLowerCase() !== "no";
      a.lm.other_ports_what = a.lm.other_ports ? v : null;
    } else if (s.startsWith("-") || a.file) { out.error(USAGE); return 2; }
    else a.file = s;
  }
  if (!a.file) { out.error(USAGE); return 2; }
  if (a.slug !== null && !F.SLUG.test(a.slug)) { out.error("a slug is lower-case letters, digits and single dashes: baseus-140w"); return 2; }
  let photo = null;
  if (a.photo) {
    try {
      if (statSync(a.photo).size > F.PHOTO_MAX) throw new Error("larger than " + (F.PHOTO_MAX >> 20) + " MB");
      const b = readFileSync(a.photo), t = F.photoType(b);
      if (!t) throw new Error("not a PNG, JPEG or WebP image");
      photo = { b, name: "label." + t };
    } catch (e) { out.error("not written: " + a.photo + ": " + e.message); return 2; }
  }
  let sub;
  try { sub = JSON.parse(readFileSync(a.file, "utf8")); } catch (e) { out.error(a.file + ": " + e.message); return 1; }
  const errs = F.validate(sub).concat(F.importedErrors(sub)), lv = F.publishErrors(sub);   // an imported list: committed by hand only
  if (errs.length && lv.length && errs.every((m) => lv.includes(m))) { out.error("not written: " + errs.join("; ")); return 1; }   // PD chargers, Deep runs only
  if (errs.length) { out.error(a.file + ": not a charger file:\n  " + errs.join("\n  ")); return 1; }
  sub = F.applyMeta(sub, a.meta, null, false);
  const read = (s) => { const p = path.join(a.outDir, s, F.FILE); return existsSync(p) ? JSON.parse(readFileSync(p, "utf8")) : null; };
  const all = existsSync(a.outDir) ? readdirSync(a.outDir).filter((s) => F.SLUG.test(s)).sort() : [];
  // no --slug: the brand + model's folder, else the title's <base> or <base>-N (the workflow's rule); --slug: that folder only
  let at;
  try { at = a.slug ? { slug: a.slug, old: read(a.slug), why: "--slug", warn: null } : F.place(sub.lists[0], F.baseOf(sub), read, all, sub.meta); }
  catch (e) { if (!e.refused) throw e; out.error("not written: " + e.message); return 1; }
  if (at.published) { sub.meta = Object.assign({}, sub.meta, at.published); a.meta = Object.assign({}, a.meta, at.published); }   // another name for a published charger: its name
  const named = !a.slug && !!(sub.meta && sub.meta.brand && sub.meta.model);
  const slug = at.slug, dest = path.join(a.outDir, slug, F.FILE);
  let file = at.old;
  const notes = [];
  if (at.warn) notes.push("warning: " + at.warn);
  try {
    sub.lists.forEach((e, i) => {
      // the list's setup: its list's in the folder (when the file brings none), the flags over it; another setup is another list
      if (!a.force) F.inheritSetup(e, file);
      if (Object.keys(a.lm).length) e = F.applyMeta({ format: 2, lists: [e] }, null, a.lm, false).lists[0];
      sub.lists[i] = e;
      const r = F.merge(e, file, a.force && i === 0, named); file = r.file; if (r.note) notes.push(r.note);
    });
  } catch (e) {
    if (!e.refused) throw e;
    out.error("not written: " + path.relative(ROOT, dest) + ": " + e.message + ": give --slug, or --force to start it over");
    return 1;
  }
  file = F.applyMeta(file, Object.assign({}, a.meta, photo ? { photo: photo.name } : {}), null, false);
  const bad = F.validate(file).concat(F.submitErrors(file), F.setupClashes(file, sub.lists.map((e) => F.fpHex(e.card.fp))));
  if (bad.length) { out.error("not written: " + bad.join("; ")); return 1; }
  mkdirSync(path.dirname(dest), { recursive: true });
  if (photo) {
    const old = at.old && at.old.meta && at.old.meta.photo;
    if (old && old !== photo.name && F.PHOTO.test(old) && existsSync(path.join(a.outDir, slug, old))) rmSync(path.join(a.outDir, slug, old));
    writeFileSync(path.join(a.outDir, slug, photo.name), photo.b);
  }
  writeFileSync(dest, JSON.stringify(file, null, 1) + "\n");
  notes.forEach((n) => out.error(n));
  out.log("wrote " + path.relative(ROOT, dest) + ": " + file.lists.length + " list(s) (" + at.why + ")");
  return 0;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) process.exitCode = main(process.argv.slice(2));
