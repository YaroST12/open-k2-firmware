// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The hardware sections of tools/web_qa_real.mjs (--sections): each step does its work through the real page, then holds what the
// page shows against the K2's own readout over the same link (k2_remote through the relay). Nothing here asks for more than 5 V.
// "guard" switches the K2's output on: a source that offers 5 V, no sink behind the K2, and fuse, limit and supply all idle first;
// it leaves them off with the rules it found. Rules live in the K2's RAM and an empty set cannot be armed, so when the rules found
// were empty the run reboots the K2 at its end. The other sections only detach and attach the K2.

export const SECTIONS = ["dashboard", "datalink", "guard", "ripple"];

const num = (s) => parseFloat(String(s).trim());   // the leading number of "5.15 V 0.000 A" or "44mVpp (54 counts)"
const hertz = (s) => /kHz/.test(s) ? num(s) * 1000 : /Hz/.test(s) ? num(s) : 0;
const near = (a, b, tol) => Math.abs(a - b) <= tol;

// q: {check, k (k2_remote argv -> result), page(), openPage(hash), closePage(), must, sleep}
function tools(q) {
  const ev = (js) => q.page().eval(js);
  const t = {
    ev,
    async hash(h) { await ev("location.hash = " + JSON.stringify(h)); },
    // the key / value rows under a selector, as an object
    rows: (sel) => ev(`Object.fromEntries(Array.from(document.querySelectorAll(${JSON.stringify(sel + " .k-kv-row")})).map(function (r) {
      return [r.querySelector(".k-kv-k").textContent.trim(), r.querySelector(".k-kv-v").textContent.trim()]; }))`),
    type: (id, v) => ev(`(function (e) { e.value = ${JSON.stringify(v)}; e.dispatchEvent(new Event("input", { bubbles: true })); })(document.getElementById(${JSON.stringify(id)}))`),
    button: (act) => ev(`(function (b) { return b ? { text: b.innerText.trim(), off: b.disabled } : null; })(document.querySelector(".k-act[data-act=${act}]"))`),
    async press(act) {
      await q.page().until(`(function (b) { return !!b && !b.disabled; })(document.querySelector(".k-act[data-act=${act}]"))`, 15000, "the " + act + " button");
      await ev(`document.querySelector(".k-act[data-act=${act}]").click()`);
    },
    // fn() returns a value when the wanted state is there, else null / false; the last thing seen goes in the failure
    async wait(what, fn, ms = 20000) {
      const t0 = Date.now();
      let seen = null;
      while (Date.now() - t0 < ms) {
        const r = await fn((x) => { seen = x; });
        if (r) return { value: r, ms: Date.now() - t0 };
        await q.sleep(200);
      }
      throw new Error("no " + what + " in " + ms / 1000 + " s; last seen " + JSON.stringify(seen));
    },
  };
  return t;
}

// The K2 attached to its source at 5 V (a cold charger waits until the K2 puts its Rd on).
async function wake(q, d) {
  let st = await q.k(["state"]);
  q.must(!st.inline, "a device is behind the K2: no hardware section runs inline");
  if (st.vbus_mv < 4500 || !st.pd_valid) {
    d.woke = (await q.k(["pd", "attach"])).pd_cmd;
    for (const t0 = Date.now(); Date.now() - t0 < 15000 && !(st.vbus_mv >= 4500 && st.pd_valid); await q.sleep(500)) st = await q.k(["state"]);
  }
  q.must(st.vbus_mv >= 4500 && st.vbus_mv <= 5500, "VBUS " + st.vbus_mv + " mV is not a 5 V source");
  return st;
}

// ---- a. dashboard -------------------------------------------------------------------------------------------------------------

export async function dashboard(q) {
  const t = tools(q);
  // the page against the K2: strip volts and amps, the contract row (the K2's own request, held or standing)
  async function agrees(d, want) {
    const r = await t.wait("page that agrees with the K2", async (note) => {
      const st = await q.k(["state"]), pd = await q.k(["pd", "status"]);
      const rows = await t.rows("#hm-right");
      const page = { v: await t.ev("document.getElementById('s-v').textContent"), a: await t.ev("document.getElementById('s-a').textContent"), contract: rows.Contract || "" };
      const own = pd.mv && (pd.held || pd.state === "ready") ? [pd.mv, pd.ma] : null;
      const got = /([\d.]+)V\s*([\d.]+)A/.exec(page.contract);
      const k2 = { vbus_mv: st.vbus_mv, current_ma: st.current_ma, state: pd.state, held: pd.held, contract: own };
      note({ page, k2 });
      const ok = near(num(page.v) * 1000, st.vbus_mv, 30) && near(num(page.a) * 1000, Math.abs(st.current_ma), 10) &&
        (own ? !!got && near(got[1] * 1000, own[0], 10) && near(got[2] * 1000, own[1], 10) : page.contract === "none") && (!want || want(k2));
      return ok ? { page, k2 } : null;
    });
    Object.assign(d, r.value, { agreed_after_ms: r.ms });
  }
  await q.check("dashboard: volts, amps and contract as the K2 reads them", async (d) => {
    await wake(q, d);
    await t.hash("#home");
    await q.page().until("/\\d/.test(document.getElementById('s-v').textContent)", 15000, "a volts reading");
    await agrees(d, (k) => !!k.contract);
  });
  await q.check("dashboard: follows a new contract (5 V 1 A)", async (d) => {
    await q.k(["pd", "request", "1", "--ma", "1000"]);
    await agrees(d, (k) => k.contract && k.contract[1] === 1000);
  });
  await q.check("dashboard: a released 5 V contract stays shown", async (d) => {
    await q.k(["pd", "release"]);
    await agrees(d, (k) => !k.held && !!k.contract);
  });
  await q.check("dashboard: follows a detach", async (d) => {
    try {
      await q.k(["pd", "detach"]);
      await agrees(d, (k) => k.vbus_mv < 800 && !k.contract);
    } catch (e) { await q.k(["pd", "attach"]); throw e; }
  });
  await q.check("dashboard: follows the attach that comes after", async (d) => {
    await q.k(["pd", "attach"]);
    await agrees(d, (k) => k.vbus_mv >= 4500 && !!k.contract);
  });
}

// ---- b. Link page, Data link --------------------------------------------------------------------------------------------------

const DL = "#lk-low section";
export async function datalink(q) {
  const t = tools(q);
  const section = () => t.ev(`(function (s) { if (!s) return null;
    return { head: s.querySelector(".k-shd-r").textContent.trim(), rows: Object.fromEntries(Array.from(s.querySelectorAll(".k-kv-row")).map(function (r) {
      return [r.querySelector(".k-kv-k").textContent.trim(), r.querySelector(".k-kv-v").textContent.trim()]; })) }; })(
    Array.from(document.querySelectorAll(${JSON.stringify(DL)})).find(function (s) { return s.querySelector(".k-shd span").textContent === "Data link"; }))`);
  // what the section has to read for a usblink readout: null = no section
  const want = (u) => {
    if (u.confidence === "none" && !u.partner_tbt && !u.partner_dp) return null;
    const rows = { "USB data": u.text };
    if (u.partner_tbt) rows.Thunderbolt = u.partner_tbt;
    if (u.partner_dp) rows.DisplayPort = u.partner_dp.replace(/^DisplayPort,? /, "");
    if (u.cable_allows) rows["Cable allows"] = u.cable_allows;
    return { head: u.confidence, rows };
  };
  async function agrees(d, when) {
    const r = await t.wait("Data link section that reads as usblink does", async (note) => {
      const u = await q.k(["usblink"]), page = await section(), w = want(u);
      note({ page, usblink: w });
      return JSON.stringify(page) === JSON.stringify(w) && (!when || when(u)) ? { page, usblink: w } : null;
    }, 30000);
    Object.assign(d, r.value, { agreed_after_ms: r.ms });
  }
  await q.check("link page: Data link reads as usblink and identity do", async (d) => {
    await wake(q, d);
    await t.hash("#link");
    await agrees(d, (u) => u.confidence !== "none" || !!u.partner_tbt || !!u.partner_dp);
    const id = await q.k(["identity"]), u = await q.k(["usblink"]);
    d.identity = { partner_tbt: id.partner_tbt, partner_dp: id.partner_dp, cable_allows: id.cable_allows };
    for (const key of Object.keys(d.identity)) q.must(id[key] === u[key], "identity and usblink differ on " + key + ": " + id[key] + " / " + u[key]);
  });
  await q.check("link page: Data link leaves with the partner", async (d) => {
    try {
      await q.k(["pd", "detach"]);
      await agrees(d, (u) => u.confidence === "none");
    } catch (e) { await q.k(["pd", "attach"]); throw e; }
  });
  await q.check("link page: Data link comes back with the partner", async (d) => {
    await q.k(["pd", "attach"]);
    await agrees(d, (u) => u.confidence !== "none");   // the partner's modes are read again, not only listed
  });
}

// ---- c. power guard -----------------------------------------------------------------------------------------------------------

const V = (mv) => (mv / 1000).toFixed(2) + " V";
const A = (ma) => (ma / 1000).toFixed(3) + " A";
const CARD = { selector: "#c-guard", height: 2400 };

// The argv that puts a stored rule set back (arming is the only way in; "off" follows).
export function fuseArgv(c) {
  return ["fuse", "arm", "--ov", String(c.ov_mv / 1000), "--uv", String(c.uv_mv / 1000), "--oc", String(c.oc_ma / 1000), "--op", String(c.op_mw / 1000),
    "--delay", String(c.delay_ms), "--blank", String(c.blank_ms), "--fast", String(c.fast_pct), "--retries", String(c.retries), "--retry-s", String(c.retry_s)]
    .concat(c.inverse ? ["--inverse"] : []);
}
export function limitArgv(c) {
  return ["charge-limit", "arm", "--wh", String(c.mwh / 1000), "--mah", String(c.mah), "--time", String(c.secs), "--tail", String(c.tail_ma / 1000),
    "--start", String(c.start_ma / 1000), "--tail-s", String(c.tail_s)];
}

// What puts the found rules back over the ones the K2 has now: the argv to send, and the sets that were empty before. Arming is
// the only way to store a rule and an empty set cannot be armed: only a reboot gives that one back.
export function restorePlan(found, now) {
  const kinds = [["fuse", "fuse", fuseArgv, (c) => c.ov_mv || c.uv_mv || c.oc_ma || c.op_mw],
    ["limit", "charge-limit", limitArgv, (c) => c.mwh || c.mah || c.secs || c.tail_ma]];
  const send = [], empty = [];
  for (const [kind, cmd, argv, has] of kinds) {
    if (JSON.stringify(found[kind]) === JSON.stringify(now[kind])) continue;
    if (has(found[kind])) send.push(argv(found[kind]), [cmd, "off"]);
    else empty.push(kind);
  }
  return { send, empty };
}

export async function guard(q) {
  const t = tools(q);
  const supply = async () => (await q.k(["supply", "status"])).supply;
  const fuse = async () => (await q.k(["fuse", "status"])).fuse;
  const limit = async () => (await q.k(["charge-limit", "status"])).limit;
  let found = null;
  async function card() {
    await t.hash("#k2");
    await q.page().until("!!document.querySelector('#gd-sup .k-kv')", 15000, "the power guard card");
  }
  const pageState = async (sel, re) => (await t.wait(sel + " " + re, async (note) => { const r = await t.rows(sel); note(r); return re.test(r.State || "") ? r : null; })).value;
  async function supplyOn(d) {
    await card();
    await wake(q, d);
    if ((await supply()).state === "on") {   // a check that failed midway left it on
      await t.press("supoff");
      await t.wait("the output off", async (note) => { const s = await supply(); note(s.cut); return s.state === "off" && s.mv < 500; });
      await wake(q, d);
    }
    await t.type("gd-v", "5");
    await t.type("gd-a", "1");
    await t.wait("ON 5 V button", async () => (await t.button("supon")).text === "ON 5 V");
    await t.press("supon");
    d.page_on = await pageState("#gd-sup", /^on/);
  }

  const ready = await q.check("guard: nothing armed, the rules noted", async (d) => {
    await wake(q, d);
    const s = await supply(), f = await fuse(), l = await limit();
    q.must(s.state === "off" && f.state === "off" && !l.on, "supply " + s.state + ", fuse " + f.state + ", limit " + (l.on ? "on" : "off") + ": not this run's to switch");
    found = { fuse: f.cfg, limit: l.cfg };
    d.found = found;
    await card();
  }, CARD);
  if (!ready) return;

  try {
    await q.check("guard: supply on at 5 V 1 A", async (d) => {
      await supplyOn(d);
      const s = await supply(), pd = await q.k(["pd", "status"]);
      d.k2 = { state: s.state, set_mv: s.set_mv, set_ma: s.set_ma, mv: s.mv, ma: s.ma, pos: s.pos, type: s.type, contract: [pd.mv, pd.ma] };
      q.must(s.state === "on" && s.set_mv === 5000 && s.set_ma === 1000, "the K2's supply reads " + JSON.stringify(d.k2));
      q.must(pd.mv === 5000 && s.mv >= 4750 && s.mv <= 5500, "not a 5 V output: " + JSON.stringify(d.k2));
      const r = await t.rows("#gd-sup");
      d.page = r;
      q.must(r.Set === V(5000) + " " + A(1000), "page Set " + r.Set);
      q.must(near(num(r.Output.split(" ")[0]) * 1000, s.mv, 30), "page Output " + r.Output + ", K2 " + s.mv + " mV");
    }, CARD);
    await q.check("guard: supply off", async (d) => {
      await t.press("supoff");
      await pageState("#gd-sup", /^off$/);
      const s = (await t.wait("finished cut", async (note) => { const x = await supply(); note(x.cut); return x.state === "off" && x.mv < 500 ? x : null; })).value;
      const r = (await t.wait("output off on the page", async (note) => { const x = await t.rows("#gd-sup"); note(x); return num(x.Output) < 0.5 && x.Ended && !/in progress/.test(x.Cut || "") ? x : null; })).value;
      d.k2 = { state: s.state, end: s.end, mv: s.mv, cut: s.cut, cut_ms: s.cut_ms };
      d.page = r;
      q.must(s.end === "user" && r.Ended === "switched off", "ended " + s.end + " / " + r.Ended);
    }, CARD);

    await q.check("guard: over-voltage fuse just under the output trips, its samples are drawn", async (d) => {
      await supplyOn(d);
      d.vbus_before_mv = (await q.k(["state"])).vbus_mv;
      const ov = Math.floor((d.vbus_before_mv - 50) / 100) * 100;   // chargers differ: 5.10 V on one, 5.15 V on another
      d.fuse_mv = ov;
      await t.type("gd-ov", String(ov / 1000));
      await t.press("fusearm");
      await pageState("#gd-fuse", /^tripped/);
      await q.sleep(2500);   // two more polls: the samples after the trip are in, whenever the page asked
      const f = await fuse(), tr = (await q.k(["fuse", "trace"])).fuse_trace, s = await supply(), r = await t.rows("#gd-fuse");
      const drawn = await t.ev("Array.from(document.querySelectorAll('#gd-trace .k-kv-row')).map(function (e) { return [e.querySelector('.k-kv-k').textContent, e.querySelector('.k-kv-v').textContent, e.classList.contains('k-error')]; })");
      d.k2 = { state: f.state, why: f.why, trip_mv: f.trip_mv, trip_ma: f.trip_ma, over_ms: f.over_ms, mv: f.mv, cut: f.cut, cut_ms: f.cut_ms, trip_point: tr.trip_point,
               points: tr.points.map((p) => [p.dt_ms, p.mv, p.ma]), supply_end: s.end };
      d.page = { fuse: r, samples: drawn };
      q.must(f.state === "tripped" && f.why === "over-voltage" && f.trip_mv > ov, "the K2's fuse reads " + f.state + " " + f.why + " " + f.trip_mv);
      q.must(s.state === "off" && s.end === "fuse" && f.mv < 500, "the output: supply " + s.state + " " + s.end + ", " + f.mv + " mV");
      q.must((r.Why || "").startsWith(f.why + " at " + V(f.trip_mv) + " " + A(f.trip_ma)), "page Why " + r.Why);
      q.must(drawn.length === tr.points.length, drawn.length + " samples drawn, the K2 holds " + tr.points.length);
      tr.points.forEach((p, i) => {
        q.must(drawn[i][0] === "+" + p.dt_ms + " ms" && drawn[i][1].startsWith(V(p.mv) + " " + A(p.ma)) && drawn[i][2] === (i + 1 === tr.trip_point),
          "sample " + i + " drawn as " + JSON.stringify(drawn[i]) + ", the K2 holds " + JSON.stringify(p));
      });
    }, CARD);
    await q.check("guard: DISARM clears the trip", async (d) => {
      await t.press("fuseoff");
      d.page = await pageState("#gd-fuse", /^off$/);
      const f = await fuse();
      d.k2 = { state: f.state, latched: f.latched };
      q.must(f.state === "off", "the K2's fuse reads " + f.state);
      await t.type("gd-ov", "");
    }, CARD);

    await q.check("guard: a 10 s charge limit ends the supply", async (d) => {
      await supplyOn(d);
      await t.type("gd-min", "0.1667");   // the field is minutes
      const t0 = Date.now();
      await t.press("chgarm");
      await pageState("#gd-chg", /^on$/);   // armed: a "stopped by time" of an earlier run is gone
      await pageState("#gd-chg", /stopped by time/);
      d.ended_after_ms = Date.now() - t0;
      const r = (await t.wait("supply off on the page", async (note) => { const x = await t.rows("#gd-sup"); note(x); return x.State === "off" && x.Ended ? x : null; })).value;
      const l = await limit(), s = await supply();
      d.k2 = { on: l.on, why: l.why, secs: l.secs, cfg_secs: l.cfg.secs, supply: s.state, end: s.end, mv: s.mv };
      d.page = { supply: r, limit: await t.rows("#gd-chg") };
      q.must(!l.on && l.why === "time" && l.cfg.secs === 10 && near(l.secs, 10, 1), "the K2's limit reads " + JSON.stringify(d.k2));
      q.must(s.state === "off" && s.end === "charge-limit" && r.Ended === "the charge limit", "supply ended " + s.end + " / page " + r.Ended);
      q.must(near(d.ended_after_ms, 10000, 3000), "ended after " + d.ended_after_ms + " ms");
      await t.type("gd-min", "");
    }, CARD);

    await q.check("guard: closing the page switches the output off within the lease", async (d) => {
      await supplyOn(d);
      const lease = await q.k(["lease"]);
      d.lease = lease;
      q.must(lease.armed && lease.length_s === 30, "the lease reads " + JSON.stringify(lease));
      d.k2_uptime_at_close_ms = (await q.k(["ping"])).uptime_ms;
      await q.closePage();
      await q.sleep(36000);   // no request reaches the K2 meanwhile: every one would refresh the lease
      const s = await supply(), l = await q.k(["lease"]);
      d.k2 = { state: s.state, end: s.end, mv: s.mv, lease_ended: l.ended, lease_armed: l.armed };
      q.must(s.state === "off" && s.end === "host-gone" && l.ended === "expired" && s.mv < 500, "36 s after the page closed: " + JSON.stringify(d.k2));
      await q.openPage("#k2");
      const r = (await t.wait("the card on a new page", async (note) => { const x = await t.rows("#gd-sup"); note(x); return x.Ended ? x : null; })).value;
      d.page = r;
      q.must(r.State === "off" && /lease/.test(r.Ended), "a new page reads " + JSON.stringify(r));
    }, CARD);
  } finally {
    await q.check("guard: left off, the rules as found", async (d) => {
      if ((await supply()).state !== "off") await q.k(["supply", "off"]);
      if ((await fuse()).state !== "off") await q.k(["fuse", "off"]);
      if ((await limit()).on) await q.k(["charge-limit", "off"]);
      let f = await fuse(), l = await limit();
      const plan = restorePlan(found, { fuse: f.cfg, limit: l.cfg });
      for (const argv of plan.send) await q.k(argv);
      if (plan.send.length) { f = await fuse(); l = await limit(); }
      if (plan.empty.length) {
        d.reboot = "the " + plan.empty.join(" and ") + " rules were empty before: the run reboots the K2 at its end";
        q.rebootAtEnd(plan.empty);
      }
      const same = (kind, cfg) => plan.empty.includes(kind) || JSON.stringify(cfg) === JSON.stringify(found[kind]);
      const s = (await t.wait("output off", async (note) => { const x = await supply(); note(x); return x.state === "off" && x.mv < 500 ? x : null; })).value;
      d.k2 = { supply: s.state, mv: s.mv, fuse: f.state, fuse_cfg: f.cfg, limit_on: l.on, limit_cfg: l.cfg };
      q.must(f.state === "off" && !l.on, "fuse " + f.state + ", limit " + l.on);
      q.must(same("fuse", f.cfg) && same("limit", l.cfg), "the rules differ from those found: " + JSON.stringify(d.k2));
    }, CARD);
  }
}

// ---- d. ripple ----------------------------------------------------------------------------------------------------------------

// The K2's sample-time code of each time/div (k2scope.js TIMEBASES).
const CODE = { "25us": 0, "50us": 0, "100us": 1, "200us": 3, "500us": 6, "1ms": 7, "2ms": 7 };

export async function ripple(q) {
  const t = tools(q);
  // columns of the plot that hold the trace colour (or the muted one of a below-floor capture), and a sum over the whole picture
  const plot = () => t.ev(`(function () {
    var c = document.getElementById("ripple-plot"), d = c.getContext("2d").getImageData(0, 0, c.width, c.height).data, p = document.createElement("i");
    document.body.appendChild(p);
    var rgb = function (n) { p.style.color = "var(" + n + ")"; return getComputedStyle(p).color.match(/\\d+/g).slice(0, 3).map(Number); }, inks = [rgb("--ok"), rgb("--muted")];
    var cols = [0, 0], h = 0, x, y, i, k, seen;
    for (x = 0; x < c.width; x++) for (seen = [0, 0], y = 0; y < c.height; y++) {
      i = 4 * (y * c.width + x); h = (Math.imul(h, 31) + d[i] + 3 * d[i + 1] + 7 * d[i + 2] + 11 * d[i + 3]) | 0;
      for (k = 0; k < 2; k++) if (!seen[k] && d[i + 3] > 200 && d[i] === inks[k][0] && d[i + 1] === inks[k][1] && d[i + 2] === inks[k][2]) { seen[k] = 1; cols[k]++; }
    }
    p.remove();
    return { width: c.width, ok_cols: cols[0], muted_cols: cols[1], sum: h };
  })()`);
  async function capture(tb) {
    await t.ev("document.getElementById('rp-tb').value = " + JSON.stringify(tb));
    await t.ev("document.getElementById('m-rp').textContent = ''");
    await q.page().until("!document.getElementById('rp-go').disabled", 15000, "Capture enabled");
    await t.ev("document.getElementById('rp-go').click()");
    await q.page().until("/^Captured|refused/.test(document.getElementById('m-rp').textContent)", 30000, "a capture");
    const note = await t.ev("document.getElementById('m-rp').textContent");
    q.must(/^Captured/.test(note), note);
    const meta = await t.ev("document.getElementById('rp-meta').textContent"), m = /^(\d+)mV\/div\s+(\S+)\/div$/.exec(meta);
    q.must(m, "the header reads " + meta);
    const stats = await t.ev(`Object.fromEntries(Array.from(document.getElementById("rp-stats").querySelectorAll("dt")).map(function (e) { return [e.textContent, e.nextElementSibling.textContent]; }))`);
    const pic = await plot();
    q.must(Math.max(pic.ok_cols, pic.muted_cols) >= pic.width * 0.95, "the trace covers " + pic.ok_cols + " / " + pic.muted_cols + " of " + pic.width + " columns");
    return { mv_div: Number(m[1]), t_div: m[2], stats, pic };
  }
  // eight captures of the K2 itself: a bursty input leaves some of them quiet
  const shell = async (tdiv) => {
    const all = [];
    for (let i = 0; i < 8; i++) all.push(await q.k(["ripple", "--code", String(CODE[tdiv])]));
    const hz = all.map((r) => r.freq_hz).filter(Boolean).sort((a, b) => a - b);
    return { code: CODE[tdiv], vpp_mv: Math.max(...all.map((r) => r.vpp_mv)), counts: Math.max(...all.map((r) => r.max - r.min)), below_floor: all.every((r) => r.below_floor),
             freq_hz: hz.length ? hz[hz.length >> 1] : 0, captures: all.map((r) => [r.freq_hz, r.vpp_mv]) };
  };
  const card = { selector: "#c-ripple", height: 1400 };
  await q.check("ripple: a trace is drawn, its numbers as the K2's capture", async (d) => {
    await wake(q, d);
    await t.hash("#ripple");
    d.page = await capture("-1");
    d.k2 = await shell(d.page.t_div);
    const floor = /floor/.test(d.page.stats["Peak to peak"]);
    q.must(floor === d.k2.below_floor, "page " + d.page.stats["Peak to peak"] + ", K2 below_floor " + d.k2.below_floor);
    // one capture against half a second of them: the same order, not the same number
    const pp = num(d.page.stats["Peak to peak"].replace(/^PA1 /, "")), hz = hertz(d.page.stats.Frequency);
    if (!floor) q.must(pp >= d.k2.vpp_mv / 2 && pp <= d.k2.vpp_mv * 2, "p-p " + pp + " mV on the page, " + d.k2.vpp_mv + " mV at most in eight K2 captures");
    if (d.k2.freq_hz) q.must(near(hz, d.k2.freq_hz, d.k2.freq_hz * 0.3), "frequency " + d.page.stats.Frequency + " on the page, " + d.k2.freq_hz + " Hz in the K2's captures");
  }, card);
  await q.check("ripple: time/div changes the picture", async (d) => {
    d.shots = [];
    for (const tb of ["0", "3", "5", "6"]) {
      const c = await capture(tb), want = ["25us", "50us", "100us", "200us", "500us", "1ms", "2ms"][Number(tb)];
      q.must(c.t_div === want, "asked " + want + "/div, the header reads " + c.t_div);
      d.shots.push({ t_div: c.t_div, mv_div: c.mv_div, pp: c.stats["Peak to peak"], freq: c.stats.Frequency, rate: c.stats["Sample rate"], sum: c.pic.sum });
    }
    q.must(new Set(d.shots.map((s) => s.sum)).size === d.shots.length, "two time/div drew the same picture");
  }, card);
  await q.check("ripple: a capture holds until the next one", async (d) => {
    const c = await capture("5");
    await q.sleep(5000);
    const now = await plot(), meta = await t.ev("document.getElementById('rp-meta').textContent");
    d.held = { meta, same_picture: now.sum === c.pic.sum, control: "the card has no hold button and no mV/div control" };
    q.must(now.sum === c.pic.sum && meta === c.mv_div + "mV/div  " + c.t_div + "/div", "the picture changed by itself: " + meta);
  }, card);
  await q.check("ripple: mV/div follows the signal (source off, then on)", async (d) => {
    const on = await capture("5");
    let off;
    try {
      await q.k(["pd", "detach"]);
      await t.wait("VBUS off", async () => (await q.k(["state"])).vbus_mv < 800);
      off = await capture("5");
    } finally { await q.k(["pd", "attach"]); }
    d.on = { mv_div: on.mv_div, pp: on.stats["Peak to peak"] };
    d.off = { mv_div: off.mv_div, pp: off.stats["Peak to peak"] };
    q.must(off.mv_div < on.mv_div, "mV/div " + on.mv_div + " with the source, " + off.mv_div + " without");
  }, card);
}
