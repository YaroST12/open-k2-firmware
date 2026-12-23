// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The WebHID flasher page (webhid-flasher/index.html): its inline script runs here against a stub DOM and a fake
// bootloader behind a fake HID device, so the backup-first flow is tested as the page wires it, without a browser.
// Run: node --test tests/test_flasher_page.mjs   (make test does it when node is installed)
import test from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { readFileSync } from "node:fs";
import vm from "node:vm";

const require = createRequire(import.meta.url);
const B = require("../webhid-flasher/k2boot.js");
const P = require("../tools/web/k2proto.js");
const html = readFileSync(new URL("../webhid-flasher/index.html", import.meta.url), "utf8");
const script = [...html.matchAll(/<script>([\s\S]*?)<\/script>/g)].pop()[1];

const u8 = (...a) => Uint8Array.from(a);
const tick = () => new Promise((r) => setTimeout(r, 0));
async function until(pred, what) {
  const end = Date.now() + 30000;   // only a failing test waits this long
  while (Date.now() < end) { if (pred()) return; await tick(); }
  assert.fail("timed out waiting for " + what);
}

// ---- a fake K2 in its bootloader ---------------------------------------------------------------

function makeFlash() {
  const flash = new Uint8Array(B.FLASH_END - B.FLASH_START).fill(0xFF);
  flash.fill(0xB0, 0, 0x1000);
  const names = "K2\0WITRN\0K2(C)WITRN\0x\0";
  for (let i = 0; i < names.length; i++) flash[B.NAME_START - B.FLASH_START + i] = names.charCodeAt(i);
  const app = new Uint8Array(B.NVRAM_START - B.APP_START).fill(0xFF);
  for (let i = 8; i < 0x6000; i++) app[i] = (i * 7) & 0xFF;
  app.set([0x00, 0x00, 0x02, 0x20, 0x01, 0x38, 0x00, 0x08], 0);
  app[2048] = 0x27;
  app.set([0x4B, 0x32, 0x30, 0x30], 2064);
  app.set([0xFE, 0xFF, 0xFF, 0xFF], B.MARKER_OFFSET);
  app.fill(0x6C, B.FS_START - B.APP_START);
  flash.set(app, B.APP_START - B.FLASH_START);
  return flash;
}

// refuseFrom: reads reaching past it get no answer (a timeout), like a refusing bootloader. refuseWrite(addr): erases
// and writes of that sector change nothing (a silent refusal). dev.frames: [cmd, addr] of every frame.
function fakeDevice(flash, refuseFrom = Infinity, refuseWrite = () => false) {
  const le = (p) => (p[0] | p[1] << 8 | p[2] << 16 | p[3] << 24) >>> 0;
  const dev = {
    frames: [],
    vendorId: 0x0716, productId: 0x5060, productName: "WITRN.K2", serialNumber: "20230727", opened: true,
    oninputreport: null,
    close: async () => {},
    sendReport: async (_id, f) => {
      const reply = (frame) => dev.oninputreport({ data: frame });
      const p = B.parseFrame(f);
      dev.frames.push([p.command, p.payload.length >= 4 ? le(p.payload) : null]);
      if ([3, 4, 5, 22, 23].includes(p.command)) reply(B.buildFrame(B.CMD.ACK, u8(), { reply: true, tick: 1 }));
      else if (p.command === B.CMD.ERASE) {
        const a = le(p.payload);
        if (!refuseWrite(a)) flash.fill(0xFF, a - B.FLASH_START, a - B.FLASH_START + B.SECTOR_SIZE);
      } else if (p.command === B.CMD.WRITE) {
        const a = le(p.payload), n = p.payload[4];
        if (!refuseWrite(a - a % B.SECTOR_SIZE)) for (let i = 0; i < n; i++) flash[a - B.FLASH_START + i] &= p.payload[5 + i];
      } else if (p.command === B.CMD.READ) {
        const addr = le(p.payload), size = p.payload[4] | p.payload[5] << 8;
        if (addr + size > refuseFrom) return;
        for (let off = 0; off < size; off += B.WRITE_SIZE) {
          const n = Math.min(B.WRITE_SIZE, size - off), a = addr - B.FLASH_START + off;
          reply(B.buildFrame(B.CMD.READ, flash.slice(a, a + n), { reply: true, tick: 1 }));
        }
      } else if (p.command === B.CMD.READ_MARKER) {
        const a = le(p.payload) - B.FLASH_START;
        reply(B.buildFrame(B.CMD.READ_MARKER, flash.slice(a, a + 4), { reply: true, tick: 1 }));
      }
    },
  };
  return dev;
}

// ---- the page, with a stub DOM -------------------------------------------------------------------

// opts.realFlash: BootLink.flash runs against the fake device; opts.confirm: the answer of window.confirm.
function startPage(dev, opts = {}) {
  const events = [], confirms = [];
  const els = {};
  const make = (tag) => ({
    tagName: tag.toUpperCase(), children: [], style: {}, className: "", textContent: "", hidden: false, disabled: false,
    checked: false, files: [], clicks: 0, onclick: null, onchange: null,
    firstElementChild: { style: {} },
    appendChild(c) { this.children.push(c); return c; },
    click() { this.clicks++; },
  });
  for (const m of html.matchAll(/<(\w+)([^>]*)\bid="([^"]+)"([^>]*)>/g)) {
    const e = make(m[1]);
    e.hidden = /\shidden[\s>]|\shidden$/.test(m[2] + m[4]);   // the attribute as written; `checked` is left false on purpose
    els[m[3]] = e;
  }

  class Boot extends B.BootLink {
    // The fake device answers inside sendReport, so only a refused read ever waits out the timer. The page's 3 s are for
    // real hardware: three refused reads at 3 s each left under 1 s of until()'s 10 s, and a loaded machine overran it.
    constructor(io, o) { super(io, Object.assign({}, o, { timeoutMs: 100 })); }
    async backup(o) { events.push("backup"); return super.backup(o); }
    async restoreNative(nb, o) { events.push("restoreNative"); return super.restoreNative(nb, o); }
    async flash(fw, o) {
      events.push("flash");
      if (opts.realFlash) return super.flash(fw, o);
      return { currentVersion: "2.7", currentMarker: "feffffff" };
    }
  }
  const K2BootStub = Object.assign({}, B, { BootLink: Boot });
  const ctx = {
    document: { getElementById: (id) => els[id] || null, createElement: make },
    navigator: { hid: { addEventListener() {}, getDevices: async () => [dev], requestDevice: async () => [dev] } },
    K2Boot: K2BootStub, K2Proto: P,
    URL: { createObjectURL: () => "blob:x", revokeObjectURL() {} },
    FileReader: class { readAsArrayBuffer(f) { setTimeout(() => { this.result = f.bytes.buffer.slice(f.bytes.byteOffset, f.bytes.byteOffset + f.bytes.byteLength); this.onload(); }, 0); } },
    fetch: async () => ({ ok: false }),
    crypto: globalThis.crypto, TextDecoder, TextEncoder, Blob, Response, Promise, Uint8Array, Date, JSON,
    setTimeout, console,
    confirm: (msg) => { confirms.push(msg); return opts.confirm !== false; },
  };
  vm.createContext(ctx);
  vm.runInContext(script, ctx);
  const logText = () => els.log.children.map((c) => c.textContent).join("\n");
  return { els, events, logText, confirms };
}

// An Open-K2 image (it carries the K2FW version record) unless original is set.
function k2File(name = "fw.k2", original = false) {
  const app = new Uint8Array(0x1000).fill(0xAB);
  app.set([0x00, 0x00, 0x02, 0x20, 0x01, 0x38, 0x00, 0x08], 0);
  app.fill(0xFF, B.MARKER_OFFSET, B.MARKER_OFFSET + 4);
  app[2048] = 0x30;
  if (!original) app.set([...Buffer.from("K2FW1.4.2-1\0")], B.FWID_OFFSET);
  return { name, bytes: B.Firmware.fromApp(app, "2026-11-08").source };
}
async function pick(page, file) {
  const before = page.els.log.children.length;
  page.els.file.files = [file];
  page.els.file.onchange.call(page.els.file);
  // the page disables Flash until the file is checked, then enables it or logs why not
  const settled = () => !page.els.flash.disabled ||
    page.els.log.children.slice(before).some((c) => /^(Cannot use|Invalid firmware)/.test(c.textContent));
  await until(() => page.els.log.children.length > before && settled(), "the file to load");
}
async function connected(dev, opts) {
  const page = startPage(dev, opts);
  await until(() => page.els.mode.textContent.startsWith("bootloader"), "the bootloader link");
  return page;
}

// ---- tests ---------------------------------------------------------------------------------------

test("every flash makes a full backup first: no opt-out box, no app-area-only option", async () => {
  const page = await connected(fakeDevice(makeFlash()));
  assert.equal(page.els.backupFirst, undefined);               // the opt-out box is gone
  assert.equal(page.els.backupAppOnly, undefined);             // the app-area-only toggle is gone
});

test("Flash makes the full backup first, offers the ZIP, then flashes", async () => {
  const page = await connected(fakeDevice(makeFlash()));
  await pick(page, k2File());
  page.els.flash.onclick();
  await until(() => page.events.includes("flash"), "the flash");
  assert.deepEqual(page.events, ["backup", "flash"]);
  assert.equal(page.els.dlZip.clicks, 1);                                  // the ZIP download was started
  assert.match(page.els.dlZip.download, /^K2_BACKUP_2\.7_\d{8}T\d{6}Z\.zip$/);
  assert.equal(page.els.backupOut.hidden, false);
  assert.match(page.els.backupInfo.textContent, /^Full backup/);
});

test("a failed backup stops the flash before anything is erased", async () => {
  const page = await connected(fakeDevice(makeFlash(), 0x08010000));    // refuses inside the application area
  await pick(page, k2File());
  page.els.flash.onclick();
  await until(() => /nothing was erased/.test(page.logText()), "the abort message");
  assert.deepEqual(page.events, ["backup"]);
});

test("a backup just made on this page is reused by the next flash, a second flash backs up again", async () => {
  const page = await connected(fakeDevice(makeFlash()));
  page.els.backup.onclick();
  await until(() => page.events.length === 1 && /Backup done/.test(page.logText()), "the standalone backup");
  assert.equal(page.els.dlZip.clicks, 0);                                  // backup only: a link, no automatic download
  await pick(page, k2File());
  page.els.flash.onclick();
  await until(() => page.events.includes("flash"), "the first flash");
  assert.deepEqual(page.events, ["backup", "flash"]);                      // no second backup
  await until(() => !page.els.flash.disabled, "the page to settle");
  page.els.flash.onclick();
  await until(() => page.events.filter((e) => e === "flash").length === 2, "the second flash");
  assert.deepEqual(page.events, ["backup", "flash", "backup", "flash"]);   // the K2 changed: a new backup
});

test("Restore this backup flashes the backup's recovery container without backing up again", async () => {
  const page = await connected(fakeDevice(makeFlash()));
  page.els.backup.onclick();
  await until(() => /Backup done/.test(page.logText()), "the backup");
  await until(() => !page.els.restoreBackup.disabled, "the restore button");
  page.els.restoreBackup.onclick();
  await until(() => page.events.includes("flash"), "the restore");
  assert.deepEqual(page.events, ["backup", "flash"]);
});

test("a K2_BACKUP ZIP picked as the firmware flashes the recovery container inside it", async () => {
  const flash = makeFlash();
  const dev = fakeDevice(flash);
  const page = await connected(dev);
  const link = new B.BootLink({ send: (f) => dev.sendReport(0, f) }, { timeoutMs: 50 });
  dev.oninputreport = (ev) => link.feed(ev.data);
  const r = await link.backup({ now: new Date("2026-11-08T10:00:00Z") });
  dev.oninputreport = null;
  const page2 = await connected(fakeDevice(flash));
  await pick(page2, { name: r.zipName, bytes: r.zip });
  assert.match(page2.logText(), /K2_RECOVERY_2\.7\.k2/);
  assert.equal(page2.els.flash.disabled, false);
  await pick(page2, { name: "junk.zip", bytes: B.makeZip([{ name: "flash.bin", data: u8(1) }]) });
  assert.match(page2.logText(), /Cannot use junk\.zip: no K2_RECOVERY/);
});

test("Connect is locked while a flash runs: a click cannot close the device mid-write", async () => {
  const dev = fakeDevice(makeFlash());
  let closed = 0;
  dev.close = async () => { closed++; };
  const page = await connected(dev);
  await pick(page, k2File());
  page.els.flash.onclick();
  assert.equal(page.els.connect.disabled, true);                           // locked from the first step (the backup)
  await page.els.connect.onclick();
  assert.equal(closed, 0);
  await until(() => page.events.includes("flash") && !page.els.connect.disabled, "the flash to finish");
  assert.deepEqual(page.events, ["backup", "flash"]);
});

test("the backup section says Restore backup installs the firmware only and how the stored data comes back", async () => {
  assert.match(html, /Restore backup installs the firmware of this backup only\. To go back to the original firmware with its stored data, pick the backup ZIP made before Open-K2 was installed with Choose file, then press Flash\./);
  assert.doesNotMatch(html, /--restore-native/);
});

// 2026-11-14: a page or program that wrote an app frame to the bootloader (an open K2 dashboard tab) leaves it refusing
// every write until the USB link resets. WebHID cannot reset the port the way tools/k2_flasher.py does, so the page
// says what to do.
test("a bootloader that refuses every write gets the close-the-other-page-and-replug hint", async () => {
  const dev = fakeDevice(makeFlash());
  const page = await connected(dev);
  dev.sendReport = async () => { throw new Error("Failed to write the report."); };
  await pick(page, k2File());
  page.els.flash.onclick();
  await until(() => /Flash failed/.test(page.logText()), "the failure");
  assert.match(page.logText(), /does not take frames/);
  assert.match(page.logText(), /unplug the K2 and plug it in again/);
});

// ---- going back to the original firmware with its stored data --------------------------------------------------

const NV = B.NVRAM_START - B.FLASH_START;
function originalUnit() {               // the original firmware with its native data, before Open-K2 ever ran
  const flash = makeFlash();
  for (let i = 0; i < 0x4000; i++) flash[NV + i] = (i * 13 + 5) & 0xFF;
  return flash;
}
function oursOver(flash) {              // the same unit after Open-K2 ran: its volume over the native area
  const f = flash.slice();
  f.set([1, 0, 0, 0, 0, 0, 0, 0, ...Buffer.from("littlefs")], B.FS_START - B.FLASH_START);
  f.fill(0x6C, NV, NV + 0x8000);
  return f;
}
async function backupZipOf(flash) {
  const dev = fakeDevice(flash.slice());
  const link = new B.BootLink({ send: (f) => dev.sendReport(0, f) }, { timeoutMs: 50 });
  dev.oninputreport = (ev) => link.feed(ev.data);
  return (await link.backup({ now: new Date("2026-11-08T10:00:00Z") })).zip;
}
const appWrites = (dev) => dev.frames.filter((f) => (f[0] === B.CMD.ERASE || f[0] === B.CMD.WRITE) &&
                                                     f[1] >= B.APP_START && f[1] < B.FS_START);

test("an original-firmware backup ZIP writes the stored data back, then flashes the original firmware", async () => {
  const orig = originalUnit();
  const zip = await backupZipOf(orig);
  const flash = oursOver(orig);
  const dev = fakeDevice(flash);
  const page = await connected(dev, { realFlash: true });
  await pick(page, { name: "K2_BACKUP_2.7_x.zip", bytes: zip });
  assert.match(page.logText(), /holds the original firmware 2\.7\. Flash also writes back the K2's stored data from this ZIP\. It erases the Open-K2 file system on the K2, with its saved cards\./);
  page.els.flash.onclick();
  await until(() => /Flashed 2\.7/.test(page.logText()), "the flash");
  assert.deepEqual(page.events, ["backup", "restoreNative", "flash"]);
  assert.equal(page.confirms.length, 0);                                   // automatic for a backup ZIP
  assert.deepEqual([...flash.slice(NV)], [...orig.slice(NV)]);             // the native area is the backup's again
  assert.match(page.logText(), /16 sectors written back, 48 already right, 0 refused/);
  assert.match(page.logText(), /Open-K2 file system was still on the K2: 42 sectors/);
  assert.equal(dev.frames.at(-1)[0], B.CMD.REBOOT);
});

test("a refused stored-data sector stops before the app is erased: no reboot, the K2 stays in the bootloader", async () => {
  const orig = originalUnit();
  const zip = await backupZipOf(orig);
  const dev = fakeDevice(oursOver(orig), Infinity, (a) => a >= B.APP_LIMIT);
  const page = await connected(dev, { realFlash: true });
  await pick(page, { name: "K2_BACKUP_2.7_x.zip", bytes: zip });
  page.els.flash.onclick();
  await until(() => /Flash failed/.test(page.logText()), "the failure");
  assert.deepEqual(page.events, ["backup", "restoreNative"]);
  assert.deepEqual(appWrites(dev), []);
  assert.ok(!dev.frames.some((f) => f[0] === B.CMD.REBOOT));
  assert.match(page.logText(), /0x080E3000 e-marker slot: refused/);
  assert.match(page.logText(), /did not take every stored-data sector, so the firmware was not flashed\. The K2 stays in the bootloader\./);
  assert.doesNotMatch(page.logText(), /does not take frames/);
});

test("a backup ZIP made after Open-K2 ran, or a damaged one, is refused when picked", async () => {
  const page = await connected(fakeDevice(makeFlash()));
  await pick(page, { name: "late.zip", bytes: await backupZipOf(oursOver(originalUnit())) });
  assert.match(page.logText(), /Cannot use late\.zip: Open-K2 had already used the K2's storage area when this backup was made/);
  assert.equal(page.els.flash.disabled, true);
  const entries = await B.readZip(await backupZipOf(originalUnit()));
  const m = entries.find((e) => e.name === "manifest.json");
  m.data = new TextEncoder().encode(JSON.stringify({ ...JSON.parse(new TextDecoder().decode(m.data)), flash_sha256: "0".repeat(64) }));
  await pick(page, { name: "bad.zip", bytes: B.makeZip(entries) });
  assert.match(page.logText(), /Cannot use bad\.zip: flash\.bin does not match the checksum in manifest\.json\. The ZIP is damaged\./);
  assert.equal(page.els.flash.disabled, true);
});

test("an Open-K2 file never writes the stored-data area while Open-K2 is installed", async () => {
  const flash = makeFlash();
  flash.set([...Buffer.from("K2FW1.3.0-228\0")], B.APP_START + B.FWID_OFFSET - B.FLASH_START);
  const dev = fakeDevice(flash);
  const page = await connected(dev, { realFlash: true });
  await pick(page, k2File());
  page.els.flash.onclick();
  await until(() => /Flashed/.test(page.logText()), "the flash");
  assert.deepEqual(page.events, ["backup", "flash"]);
  assert.ok(!dev.frames.some((f) => (f[0] === B.CMD.ERASE || f[0] === B.CMD.WRITE) && f[1] >= B.NVRAM_START));
});

test("Open-K2 over the original firmware erases the file system first and says so", async () => {
  const dev = fakeDevice(originalUnit());
  const page = await connected(dev, { realFlash: true });
  await pick(page, k2File());
  page.els.flash.onclick();
  await until(() => /Flashed/.test(page.logText()), "the flash");
  const erased = dev.frames.filter((f) => f[0] === B.CMD.ERASE && f[1] >= B.FS_START).map((f) => f[1]);
  assert.equal(erased.length, (B.FS_END - B.FS_START) / B.SECTOR_SIZE);
  assert.match(page.logText(), /The original firmware was installed, so the flash erased the file system first \(89 sectors from 0x080CB000\)/);
});

test("a bare original .k2 flashes only after a confirm that names the missing stored data", async () => {
  const no = await connected(fakeDevice(makeFlash()), { confirm: false });
  await pick(no, k2File("orig.k2", true));
  assert.match(no.logText(), /original firmware without its stored data/);
  no.els.flash.onclick();
  await until(() => /Flash cancelled/.test(no.logText()), "the cancel");
  assert.deepEqual(no.events, []);
  assert.match(no.confirms[0], /original settings and e-marker records stay missing.*backup ZIP made before Open-K2 was installed/s);
  const yes = await connected(fakeDevice(makeFlash()));
  await pick(yes, k2File("orig.k2", true));
  yes.els.flash.onclick();
  await until(() => yes.events.includes("flash"), "the flash");
  assert.deepEqual(yes.events, ["backup", "flash"]);
  assert.equal(yes.confirms.length, 1);
});

test("an Open-K2 file, a release or Restore backup asks nothing and writes no stored data", async () => {
  const page = await connected(fakeDevice(makeFlash()));
  page.els.backup.onclick();
  await until(() => /Backup done/.test(page.logText()), "the backup");
  await until(() => !page.els.restoreBackup.disabled, "the restore button");
  page.els.restoreBackup.onclick();                                         // its firmware is the original (2.7)
  await until(() => page.events.includes("flash"), "the restore");
  await until(() => !page.els.flash.disabled, "the page to settle");
  await pick(page, k2File());
  page.els.flash.onclick();
  await until(() => page.events.filter((e) => e === "flash").length === 2, "the second flash");
  assert.deepEqual(page.confirms, []);
  assert.ok(!page.events.includes("restoreNative"));
});

test("an original backup ZIP picked, then an Open-K2 file: the stored data of the ZIP does not ride along", async () => {
  const orig = originalUnit();
  const page = await connected(fakeDevice(oursOver(orig)));
  await pick(page, { name: "K2_BACKUP_2.7_x.zip", bytes: await backupZipOf(orig) });
  await pick(page, k2File());
  page.els.flash.onclick();
  await until(() => page.events.includes("flash"), "the flash");
  assert.deepEqual(page.events, ["backup", "flash"]);
});

test("Flash stays off while a picked backup ZIP is being checked", async () => {
  const page = await connected(fakeDevice(makeFlash()));
  await pick(page, k2File());
  assert.equal(page.els.flash.disabled, false);
  page.els.file.files = [{ name: "K2_BACKUP_2.7_x.zip", bytes: await backupZipOf(originalUnit()) }];
  page.els.file.onchange.call(page.els.file);
  assert.equal(page.els.flash.disabled, true);                              // no window for the previous file
});

test("a partial backup stops an Open-K2 flash before anything is erased, as k2_flasher.py does", async () => {
  const dev = fakeDevice(makeFlash(), B.APP_LIMIT + B.READ_CHUNK);
  const page = await connected(dev, { realFlash: true });
  await pick(page, k2File());
  page.els.flash.onclick();
  await until(() => /Flash failed/.test(page.logText()), "the refusal");
  assert.match(page.logText(), /the backup is partial .*Nothing was erased or written\./);
  assert.ok(!dev.frames.some((f) => f[0] === B.CMD.ERASE || f[0] === B.CMD.WRITE));
});

test("Restore backup after an original backup ZIP was picked writes no stored data", async () => {
  const orig = originalUnit();
  const page = await connected(fakeDevice(oursOver(orig)));
  await pick(page, { name: "K2_BACKUP_2.7_x.zip", bytes: await backupZipOf(orig) });
  page.els.backup.onclick();
  await until(() => !page.els.restoreBackup.disabled && /Backup done/.test(page.logText()), "the backup");
  page.els.restoreBackup.onclick();
  await until(() => page.events.includes("flash"), "the restore");
  assert.ok(!page.events.includes("restoreNative"));
});
