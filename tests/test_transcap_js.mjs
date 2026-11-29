// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// tools/web/transcap.js against the Python decoder: the frozen streams in tests/fixtures/transcap_golden.json
// (made by runs/web-report/gen_transcap_golden.py from a mirror of the C++ encoder, decoded by tools/transcap.py).
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import path from "node:path";

const require = createRequire(import.meta.url);
const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const K2Transcap = require(path.join(root, "tools/web/transcap.js"));
const golden = JSON.parse(readFileSync(path.join(root, "tests/fixtures/transcap_golden.json"), "utf8"));
const hexBytes = (h) => Uint8Array.from(Buffer.from(h, "hex"));

for (const s of golden.streams) {
  test("decode matches Python: " + s.name, () => {
    const got = K2Transcap.decode(hexBytes(s.hex));
    assert.deepEqual(got, s.decode);
  });
}

for (const b of golden.bad) {
  test("bad stream " + b.name + " is rejected as Python does", () => {
    if (b.error) {
      assert.throws(() => K2Transcap.decode(hexBytes(b.hex)), { name: "StreamError" });
    } else {
      assert.doesNotThrow(() => K2Transcap.decode(hexBytes(b.hex)));
    }
  });
}

test("status payload matches tools/k2_remote.py transcap_status", () => {
  assert.deepEqual(K2Transcap.decodeStatus(hexBytes(golden.status.hex)), golden.status.decode);
});

test("status payload shorter than 26 bytes throws", () => {
  assert.throws(() => K2Transcap.decodeStatus(new Uint8Array(25)));
});

test("mark names match tools/transcap.py MARKS", () => {
  assert.equal(K2Transcap.markName(2), "request");
  assert.equal(K2Transcap.markName(11), "trigger");
  assert.equal(K2Transcap.markName(99), "99");
});
