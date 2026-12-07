#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Merge a charger file the dashboard's Publish button saved into docs/charger-tests/<slug>/charger.json (the site's /chargers/
// page), with the rules of the charger-submission workflow (tools/web/chargerfile.js): an entry replaces its own list (same
// fingerprint), adds a sibling list of the same charger; another charger of the same title gets <slug>-2, -3...; with --slug the
// folder is fixed and another charger's file is refused unless --force starts it over.
//   node tools/charger_export.mjs <saved.json> [--slug baseus-140w] [--force] [--out-dir docs/charger-tests]
import { createRequire } from "node:module";
import { readFileSync, writeFileSync, mkdirSync, existsSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const require = createRequire(import.meta.url);
const F = require("./web/chargerfile.js");
const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");

export function main(argv, out = console) {
  const a = { force: false, outDir: path.join(ROOT, "docs/charger-tests"), slug: null, file: null };
  for (let i = 0; i < argv.length; i++) {
    const s = argv[i];
    if (s === "--force") a.force = true;
    else if (s === "--slug") a.slug = argv[++i];
    else if (s === "--out-dir") a.outDir = argv[++i];
    else if (s.startsWith("-") || a.file) { out.error("usage: charger_export.mjs <saved.json> [--slug s] [--force] [--out-dir d]"); return 2; }
    else a.file = s;
  }
  if (!a.file) { out.error("usage: charger_export.mjs <saved.json> [--slug s] [--force] [--out-dir d]"); return 2; }
  if (a.slug !== null && !F.SLUG.test(a.slug)) { out.error("a slug is lower-case letters, digits and single dashes: baseus-140w"); return 2; }
  let sub;
  try { sub = JSON.parse(readFileSync(a.file, "utf8")); } catch (e) { out.error(a.file + ": " + e.message); return 1; }
  const errs = F.validate(sub);
  if (errs.length) { out.error(a.file + ": not a charger file:\n  " + errs.join("\n  ")); return 1; }
  const read = (s) => { const p = path.join(a.outDir, s, F.FILE); return existsSync(p) ? JSON.parse(readFileSync(p, "utf8")) : null; };
  // no --slug: this charger's <slug> or <slug>-N folder, else the first free one (the workflow's rule); --slug: that folder only
  const at = a.slug ? { slug: a.slug, old: read(a.slug) } : F.place(sub.lists[0], F.slugOf(sub.lists[0].card), read);
  const slug = at.slug, dest = path.join(a.outDir, slug, F.FILE);
  let file = at.old;
  const notes = [];
  try {
    sub.lists.forEach((e, i) => { const r = F.merge(e, file, a.force && i === 0); file = r.file; if (r.note) notes.push(r.note); });
  } catch (e) {
    if (!e.refused) throw e;
    out.error("not written: " + path.relative(ROOT, dest) + ": " + e.message + ": give --slug, or --force to start it over");
    return 1;
  }
  mkdirSync(path.dirname(dest), { recursive: true });
  writeFileSync(dest, JSON.stringify(file, null, 1) + "\n");
  notes.forEach((n) => out.error(n));
  out.log("wrote " + path.relative(ROOT, dest) + ": " + file.lists.length + " list(s)");
  return 0;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) process.exitCode = main(process.argv.slice(2));
