// Headless Chrome over the DevTools protocol (a minimal client on Node's own WebSocket, no dependencies) and a tiny
// server that plays the K2's web server for tools/web/k2.html: it serves the page with tests/support/fakek2.js injected
// after the embedded k2proto block, answers /api/ping, and answers every /api/frame with UNKNOWN_CMD (the fake replaces
// the calls a test cares about). Used by tests/test_ctpage.mjs and tools/web/shoot_ctgrid.mjs.
import { spawn, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import http from "node:http";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
export const root = path.join(here, "..", "..");

export function findChrome() {
  const home = globalThis.process.env.HOME || "";
  for (const c of [globalThis.process.env.K2_CHROME, path.join(home, ".local/bin/google-chrome"), "/usr/bin/google-chrome",
                   "/usr/bin/chromium", "/usr/bin/chromium-browser"]) {
    if (c && existsSync(c)) return c;
  }
  const w = spawnSync("sh", ["-c", "command -v google-chrome chromium chromium-browser | head -1"], { encoding: "utf8" });
  return w.stdout.trim() || null;
}

export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// The page as the K2 would serve it, plus the fake. The injection point is the end of the k2proto block.
export function fakePage() {
  const html = readFileSync(path.join(root, "tools/web/k2.html"), "utf8");
  const at = html.indexOf('<script id="k2proto">');
  const end = at < 0 ? -1 : html.indexOf("</script>", at);
  if (end < 0) throw new Error("k2.html has no k2proto block");
  const fake = ["fakek2.js", "fakepages.js"].map((f) => readFileSync(path.join(here, f), "utf8")).join("\n");
  return html.slice(0, end + 9) + "\n<script>" + fake + "</script>\n" + html.slice(end + 9);
}

function unknownCmd(hex) {
  const f = Buffer.from(hex, "hex");
  const out = Buffer.alloc(64);
  out[0] = 0xA6; out[1] = 0x4B; out[2] = f[2]; out[3] = f[3]; out[4] = 1;   // status 1 = UNKNOWN_CMD, length 0
  return out.toString("hex");
}

export function startServer(html = fakePage()) {
  const server = http.createServer((req, res) => {
    const u = new URL(req.url, "http://x");
    if (u.pathname === "/") { res.writeHead(200, { "content-type": "text/html" }); res.end(html); }
    else if (u.pathname === "/api/ping") { res.writeHead(200, { "content-type": "application/json" }); res.end("{}"); }
    else if (u.pathname === "/api/frame") {
      res.writeHead(200, { "content-type": "application/json" });
      res.end(JSON.stringify({ rsp: unknownCmd(u.searchParams.get("hex") || "") }));
    } else { res.writeHead(404); res.end(); }
  });
  return new Promise((resolve) => server.listen(0, "127.0.0.1", () => resolve({
    url: "http://127.0.0.1:" + server.address().port + "/", close: () => new Promise((r) => server.close(r)) })));
}

// One CDP session on a fresh page. opts: width, height, dark (default light), mobile. Each launch is a browser context of its own
// (storage, cache) in one chrome per process: starting chrome costs more work than most tests do with it. The chrome stops when
// no page has been open for IDLE_MS, so a finished file still exits.
const IDLE_MS = 500;
let shared = null, open = 0, idle = null;
export async function launch(opts = {}) {
  clearTimeout(idle);
  open++;
  const done = async () => {
    if (--open) return;
    idle = setTimeout(() => { const b = shared; shared = null; b?.then((x) => x.stop(), () => {}); }, IDLE_MS);
  };
  try {
    if (shared && (await shared.catch(() => null))?.gone() !== null) shared = null;   // it died under an earlier test
    const browser = await (shared ||= start());
    return await newPage(browser, opts, done);
  } catch (e) { shared = null; await done(); throw e; }
}

async function start() {
  const chrome = findChrome();
  if (!chrome) throw new Error("no chrome");
  const runs = path.join(root, "runs");
  mkdirSync(runs, { recursive: true });
  const prof = mkdtempSync(path.join(runs, "chrome-profile-"));
  const proc = spawn(chrome, ["--headless=new", "--no-sandbox", "--disable-gpu", "--hide-scrollbars", "--no-first-run",
    "--disable-extensions", "--disable-background-networking", "--disable-component-update", "--disable-sync", "--disable-default-apps", "--metrics-recording-only", "--no-default-browser-check", "--mute-audio", "--disable-features=Translate,OptimizationHints,MediaRouter,DialMediaRouteProvider,AutofillServerCommunication,CertificateTransparencyComponentUpdater,InterestFeedContentSuggestions", "--remote-debugging-port=0", "--user-data-dir=" + prof, "about:blank"], { stdio: "ignore" });
  let alive = true;
  const exited = new Promise((r) => proc.on("exit", (code, sig) => { alive = false; r("chrome exited (" + (sig || "code " + code) + ")"); }));
  // A chrome left running keeps this test file's process alive for ever: SIGTERM, then SIGKILL, and wait for the exit
  const stop = async () => {
    if (alive) { let t; proc.kill(); await Promise.race([exited, new Promise((r) => { t = setTimeout(r, 5000); })]); clearTimeout(t); }
    if (alive) { proc.kill("SIGKILL"); await exited; }
    rmSync(prof, { recursive: true, force: true, maxRetries: 20, retryDelay: 100 });   // chrome's helpers can still be writing it
  };
  try {
    return await attach(prof, exited, () => alive, stop);
  } catch (e) { await stop(); throw e; }   // a half-started chrome is reaped too, or the file never exits
}

async function attach(prof, exited, alive, stop) {
  // DevToolsActivePort: "<port>\n<ws path>", read until both lines are there (it can be seen half written). 60 s is a hang
  // guard: a loaded machine can take over 10 s to bring chrome up.
  const portFile = path.join(prof, "DevToolsActivePort");
  let lines = [];
  for (const t0 = Date.now(); alive() && Date.now() - t0 < 60000; await sleep(100)) {
    lines = existsSync(portFile) ? readFileSync(portFile, "utf8").split("\n").map((s) => s.trim()) : [];
    if (/^\d+$/.test(lines[0]) && /^\/devtools\/browser\//.test(lines[1] || "")) break;
  }
  if (!/^\/devtools\/browser\//.test(lines[1] || "")) throw new Error(alive() ? "chrome did not start in 60 s" : "chrome exited at start");
  const ws = new WebSocket("ws://127.0.0.1:" + lines[0] + lines[1]);
  await new Promise((res, rej) => { ws.onopen = res; ws.onerror = (e) => rej(new Error("devtools socket: " + (e.message || e.error?.message || e.type))); });
  let id = 0;
  const waiting = new Map();
  const listeners = [];
  // Once chrome or its socket is gone, every call fails at once: a send on a closed socket is dropped without an error
  let gone = null;
  const drop = (why) => { gone = gone || why; for (const w of waiting.values()) w.rej(new Error(gone)); waiting.clear(); };
  ws.onclose = () => drop("devtools socket closed");
  exited.then(drop);
  ws.onmessage = (m) => {
    const d = JSON.parse(m.data);
    if (d.id && waiting.has(d.id)) {
      const w = waiting.get(d.id); waiting.delete(d.id);
      if (d.error) w.rej(new Error(d.error.message)); else w.res(d.result);
    } else if (d.method) for (const l of listeners) l(d);
  };
  const raw = (method, params = {}, sessionId) => new Promise((res, rej) => {
    if (gone) return rej(new Error(gone + ": " + method));
    waiting.set(++id, { res, rej });
    ws.send(JSON.stringify({ id, method, params, sessionId }));
  });
  const close = async () => { try { ws.close(); } catch (e) { /* closing anyway */ } await stop(); };
  return { raw, listeners, gone: () => gone, stop: close };
}

async function newPage({ raw, listeners }, opts, done) {
  const { browserContextId } = await raw("Target.createBrowserContext", { disposeOnDetach: true });
  // One tab (a CDP target with its own session); every tab of one launch shares the browser context, so its storage too.
  // The first is the page launch() returns; page.tab() opens another, as a phone camera opens each link in a new tab.
  let closed = false;
  const openTab = async (first) => {
    const { targetId } = await raw("Target.createTarget", { url: "about:blank", browserContextId });
    const { sessionId } = await raw("Target.attachToTarget", { targetId, flatten: true });
    const send = (method, params) => raw(method, params, sessionId);
    const page = {
      send, console: [], errors: [],
      // a DevTools event of this tab
      on(method, fn) { listeners.push((d) => { if (d.sessionId === sessionId && d.method === method) fn(d.params); }); },
      async size(width, height) {
        await send("Emulation.setDeviceMetricsOverride", { width, height, deviceScaleFactor: 1, mobile: !!opts.mobile });
      },
      async eval(expr) {
        const r = await send("Runtime.evaluate", { expression: expr, awaitPromise: true, returnByValue: true });
        if (r.exceptionDetails) throw new Error("page eval: " + (r.exceptionDetails.exception?.description || r.exceptionDetails.text));
        return r.result.value;
      },
      // Waits for the new document's load event (its scripts have run); a same-document (hash) navigation has no load to wait for.
      async goto(url) {
        let hear, timer;
        const loaded = new Promise((res, rej) => {
          hear = (d) => { if (d.method === "Page.loadEventFired" && d.sessionId === sessionId) res(); };
          listeners.push(hear);
          timer = setTimeout(() => rej(new Error("no load event for " + url)), 30000);
        });
        loaded.catch(() => {});
        try {
          const r = await send("Page.navigate", { url });
          if (r.errorText) throw new Error("navigate " + url + ": " + r.errorText);
          if (r.loaderId) await loaded;
        } finally { clearTimeout(timer); listeners.splice(listeners.indexOf(hear), 1); }
      },
      // A condition that throws (a node not there yet, a page mid-navigation) is not met yet; the last error goes in the timeout.
      // The time limit is a hang guard, never the check: at least 30 s, since a loaded gate (load 40-90 on 16 cores measured
      // 2026-12-08) took over 8 s to show an IndexedDB history a quiet run shows at once.
      async until(expr, ms = 8000, what = expr) {
        ms = Math.max(ms, 30000);
        const t0 = Date.now();
        let err = null;
        while (Date.now() - t0 < ms) {
          try { if (await page.eval(expr)) return; err = null; } catch (e) { if (/^(devtools socket closed|chrome exited)/.test(e.message)) throw e; err = e; }
          await sleep(50);
        }
        throw new Error("timed out waiting for " + what + (err ? " (" + err.message + ")" : ""));
      },
      // the whole page, not just the viewport
      async shot(file, o = {}) {
        const w = o.width || opts.width || 1200;
        if (o.width) { await page.size(w, opts.height || 900); await sleep(80); }   // the height below is this width's
        const h = o.full === false ? opts.height || 900 : Math.max(opts.height || 900, o.minHeight || 0, await page.eval("document.documentElement.scrollHeight"));   // minHeight: a page that scrolls inside a box
        await page.size(w, h);
        await sleep(80);
        const clip = o.selector ? await page.eval(`(function(){var r=document.querySelector(${JSON.stringify(o.selector)}).getBoundingClientRect();return {x:r.left+scrollX,y:r.top+scrollY,width:r.width,height:r.height,scale:1};})()`) : undefined;
        const { data } = await send("Page.captureScreenshot", { format: "png", clip });
        mkdirSync(path.dirname(file), { recursive: true });
        writeFileSync(file, Buffer.from(data, "base64"));
        await page.size(w, opts.height || 900);
      },
      async close() {
        const mine = first && !closed;
        if (first) closed = true;
        if (!first) await raw("Target.closeTarget", { targetId }).catch(() => {});   // another tab: the context stays
        else if (mine) { await raw("Target.disposeBrowserContext", { browserContextId }).catch(() => {}); await done(); }
      },
      tab: () => openTab(false),
    };
    listeners.push((d) => {
      if (d.sessionId !== sessionId) return;
      if (d.method === "Runtime.consoleAPICalled") page.console.push(d.params.args.map((a) => a.value ?? a.description).join(" "));
      if (d.method === "Runtime.exceptionThrown") page.errors.push(d.params.exceptionDetails.exception?.description || d.params.exceptionDetails.text);
    });
    await send("Runtime.enable");
    await send("Page.enable");
    await page.size(opts.width || 1200, opts.height || 900);
    await send("Emulation.setEmulatedMedia", { features: [{ name: "prefers-color-scheme", value: opts.dark ? "dark" : "light" }] });
    return page;
  };
  return await openTab(true);
}
