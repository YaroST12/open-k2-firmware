// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// tests/fixtures/charger_answers.txt: {pd: {name: {hex, want}}, ufcs: {...}}
import { readFileSync } from "node:fs";

export const vectors = { pd: {}, ufcs: {} };
for (const line of readFileSync(new URL("../fixtures/charger_answers.txt", import.meta.url), "utf8").split("\n")) {
  if (!line || line[0] === "#") continue;
  const [name, kind, hex] = line.split(" ", 3);
  vectors[kind][name] = { hex, want: JSON.parse(line.slice(name.length + kind.length + hex.length + 3)) };
}
