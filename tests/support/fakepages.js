// The device pages' fake, injected after fakek2.js (tests/support/chrome.mjs). It scripts only what the PD, Fast charge, Spec check and
// Cables pages ask for and records every VBUS-affecting call in __fake.sent, so a test can see exactly what reached the "firmware".
(function () {
  var P = K2Proto, R = P.K2Remote.prototype, F = window.__fake;
  function clone(o) { return JSON.parse(JSON.stringify(o)); }
  F.sent = [];
  F.pd = { pdos: [
    { type: "fixed", min_mv: 5000, max_mv: 5000, max_ma: 3000, max_mw: 15000, raw: 0x0001912C },
    { type: "fixed", min_mv: 9000, max_mv: 9000, max_ma: 3000, max_mw: 27000, raw: 0x0002D12C },
    { type: "pps", min_mv: 3300, max_mv: 11000, max_ma: 3000, max_mw: 33000, raw: 0xC0DC213C }
  ], status: { state: "idle", result: "none", held: false, epr: false, pos: 0, mv: 0, ma: 0, hard_resets: 0, auto_hold: false } };
  F.fc = { state: "idle", proto: "NONE", fail: "none", target_mv: 0, vbus_mv: 5000, scan: { running: false, done: false, step: 0, results: [] } };
  F.spec = { state: "idle", stop: "done", start: "ok", family: "Transitions", item: 0, items: 0, families: 63, families_text: "all", fails: 0, passes: 0,
             skips: 0, release_unconfirmed: false, score: 0, elapsed_s: 0, blob_len: 0 };
  F.saved = [{ seq: 1, name: "Cable A", vid: 0x1111, pid: 0x2222 }];
  F.cards = [{ no: 1, name: "Baseus", pass: 3, fail: 0, skip: 1, vid: 0x2B1D, pid: 0x1234, pdos: 7, runs: 2, state: "done", level: "deep" }];
  F.spoof = { active: false, seq: 0, requests: 0, replies: 0 };
  // The ripple input: a 2 ms cycle holding a 200 us burst of 100 kHz, 60 counts each way, sampled at the asked rate from a moving start.
  F.ripple = { looks: [], fn: function (t) { var p = t % 2e-3; return p < 2e-4 ? 60 * Math.sin(2 * Math.PI * 1e5 * p) : 0; } };
  R.ripple = async function (code) {
    var ns = [933, 1400, 1800, 2800, 3667, 4600, 5600, 16800][code], t = F.ripple.looks.length * 0.37e-3, s = [];
    F.ripple.looks.push(code);
    for (var i = 0; i < 512; i++) s.push(Math.round(2056 + F.ripple.fn(t + i * ns * 1e-9)));
    await new Promise(function (r) { setTimeout(r, 20); });
    return { code: code, period_ns: ns, count: 512, samples: s };
  };

  // F.seed(): opt-in worst-case data for the page bodies (layout sweep, screenshots): the longest values each field can show.
  // Off by default, so the page tests keep their three-PDO idle K2.
  F.seed = function () {
    F.answers = { pd: "0101010101010807090406108aff2d1e64005a9001402808211602200017273412d002ffff00000658020200434e44450000000000000000000000000000000000000000434e0000000102030405060708090a0b",
                  ufcs: "0102020202050200000000000008080a04000000034b00038400fa2c990007010203041234000100c807d001f400008140" };
    F.pd.pdos = [
      { type: "fixed", min_mv: 5000, max_mv: 5000, max_ma: 3000, max_mw: 15000, raw: 0x2A01912C },
      { type: "fixed", min_mv: 9000, max_mv: 9000, max_ma: 3000, max_mw: 27000, raw: 0x0002D12C },
      { type: "fixed", min_mv: 15000, max_mv: 15000, max_ma: 3000, max_mw: 45000, raw: 0x0004B12C },
      { type: "fixed", min_mv: 20000, max_mv: 20000, max_ma: 5000, max_mw: 100000, raw: 0x000641F4 },
      { type: "pps", min_mv: 3300, max_mv: 21000, max_ma: 5000, max_mw: 105000, raw: 0xC1A42164 },
      { type: "fixed", min_mv: 28000, max_mv: 28000, max_ma: 5000, max_mw: 140000, raw: 0x0008C1F4 },
      { type: "fixed", min_mv: 36000, max_mv: 36000, max_ma: 5000, max_mw: 180000, raw: 0x000B41F4 },
      { type: "avs", min_mv: 15000, max_mv: 36000, max_ma: 6000, max_mw: 216000, raw: 0xD2D096D8 }   // EPR AVS 15-36V 216W
    ];
    F.pd.status = { state: "ready", result: "ok", held: true, epr: true, pos: 8, mv: 36000, ma: 6000, hard_resets: 0, auto_hold: false };
    F.mem = { ram_total: 98304, ram_static: 69632, psp_size: 8192, psp_now: 5100, psp_low: 2100, msp_size: 2048, msp_low: 900,
              fs_blocks: 146, fs_used: 131, image_bytes: 495000, flash_bytes: 508928, fs_block_bytes: 4096, fs_valid: true, ok: true };
    R.state = async function () {   // the bytes the firmware sends (GET_STATE, 49 bytes), through the page's own decoder
      var b = new Uint8Array(49), v = new DataView(b.buffer);
      b[1] = 2; b[2] = 2; b[3] = 8; b[4] = 1; b[5] = 1; b[6] = 1; b[7] = 1;
      v.setInt32(8, 36000, true); v.setInt32(12, -6000, true); v.setInt32(16, 216000, true); v.setInt32(20, 99999, true);
      v.setUint16(24, 3300, true); v.setUint16(26, 3300, true); v.setUint16(28, 2600, true); v.setUint16(30, 2600, true); v.setUint16(32, 3300, true);
      // fc 9 = "AFC FCP": the widest FC readout, two blue badges in the Lines heads
      v.setInt16(34, 999, true); b[36] = 9; b[37] = 1 | 2 | 4 | 8; v.setInt16(38, 999, true);
      b[40] = 4 | 16; v.setUint32(41, 99999, true); v.setUint32(45, 99999, true);
      return P.decodeState(b);
    };
    R.ping = async function () { return { version: "1.4.0-9999-489244e0", git: "489244e0-dirty", proto: 1, uptime_ms: 4294967295, hw: "Q6.03", accel: "LIS2DH12", monitor: "INA228", serial: "4ED13138" }; };
    R.identity = async function () {
      return { valid: true, epr: true, epr_partial: false, cuktech: false, xiaomi: false, vid: 0x291A, pid: 0x2000, bcd: 0x100, svids: [0xFF01],
               vendor: "Anker Innovations Limited", model: "Anker 737 Prime 300W" };
    };
    R.emarker = async function () {
      return { valid: true, vendor: "Shenzhen Cable Works Co", vid: 0x2E99, pid: 0x0001, speed: "USB4 Gen 4", max_voltage_v: 50, max_current_a: 5, max_power_w: 240,
               active: true, xid: 0, hw_rev: 1, fw_rev: 1, num_vdos: 0, vdos: [], detail: null };
    };
    R.match = async function () {
      return { caps_seen: true, request_seen: true, sink_ok: false, flags: ["current-limited"], verdict: "current-limited", want_pos: 8, want_mv: 36000, want_ma: 6000,
               need_ma: 6000, have_ma: 5000, src_max_mv: 36000, src_max_w: 216, rows: [] };
    };
    R.stateSession = async function () { return { mah: 99999, elapsed_s: 99999, proto: { kind: "avs", limit_ma: 6000, max_mv: 36000 } }; };
    R.power = async function (o) {
      F.power = Object.assign(F.power || { brightness: 100, dim_after_s: 300, off_after_s: 1800 }, o && o.brightness !== undefined ? { brightness: o.brightness } : {},
        o && o.dim_after !== undefined ? { dim_after_s: o.dim_after } : {}, o && o.off_after !== undefined ? { off_after_s: o.off_after } : {});
      return clone(F.power);
    };
    R.chargerSweepDepth = async function () { return "phone"; };
    // SETTINGS (0x38) through the page's own decoder: worst-case tails (the longest USB mode, saved but not yet replugged), and a
    // USB mode without HID answers NEED_CONFIRM until the confirm flag, as the firmware does for a WebHID session.
    F.settings = [1, 3, 1, 1, 2, 1, 0, 1, 2, 9, 8, 7, 6, 100, 300, 1800, 1];
    var setReply = function () {
      var b = [F.settings.length, F.setBuild === undefined ? 15 : F.setBuild, 9];
      F.settings.forEach(function (v) { b.push(v & 255, v >> 8); });
      return P.decodeSettings(Uint8Array.from(b));
    };
    R.settings = async function () { return setReply(); };
    R.settingsSet = async function (key, v, o) {
      var bytes = P.settingsSetBytes(key, v, o && o.confirm);
      F.sent.push({ call: "settingsSet", key: key, value: v, confirm: !!(o && o.confirm) });
      if (F.setBusyOnce) { F.setBusyOnce = false; throw new P.RemoteError(P.STATUS.BUSY, P.CMD.SETTINGS); }
      if (key === "usb_link" && !(v & 1) && !(o && o.confirm)) throw new P.RemoteError(P.STATUS.NEED_CONFIRM, P.CMD.SETTINGS);
      F.settings[bytes[1]] = v;
      if (key === "brightness") F.power = Object.assign(F.power || {}, { brightness: v });
      return setReply();
    };
    R.linkReset = async function (confirm) { F.sent.push({ call: "linkReset", confirm: !!confirm }); return "resetting link (Hard Reset)"; };
    R.bootInfo = async function () {
      return P.parseBootInfo("K2B1 fw=1.4.0-9999-489244e0 g=489244e0-dirty p=1 t=99999 vb=36000 c1=3300 c2=3300 pl=0 m=app k=0 pa=ff rf=ff w=1 pin=0,0,0,0 mk=-");
    };
    R.stateDiag = async function () {
      return { fusb_id: 0x91, pd_rx: 4294967295, usb_resets: 99999, usb_isrs: 4294967295, log_sent: 4294967295, log_dropped: 4294967295,
               poll_gap_max_ms: 99999, usb_configured: true, i2c: { nacks: 65535, stretch_timeouts: 65535 }, vconn_fault: "over-current" };
    };
    R.lease = async function () { return { armed: true, left_s: 600, length_s: 600, ended: "none" }; };
    F.spec = Object.assign(F.spec, { state: "finished", blob_len: 64 });
    R.pdSpecRead = async function () {
      var chk = function (label, verdict) { return { key: "fixed_v", label: label, verdict: verdict, kind: "max", unit: "mv", lo: 0, hi: 20500, worst: null, b: 0 }; };
      return { state: "finished", stop: "done", score: 999, elapsed_s: 1200, tally: { pass: 99, fail: 99, skip: 99, unverified: 0 },
               checks: [chk("Fixed 20V", "fail"), chk("PPS 9V", "fail"), chk("Fixed 5V", "pass")],
               caps_change: { why: "source sent new caps", fault: "", pos: 8, at_ms: 1000, family: "Transitions", items: 0, item: 0, old: [], "new": [], epr: false } };
    };
    F.spoof = { active: true, seq: 1, requests: 65535, replies: 65535 };
    F.saved = [{ seq: 1, name: "Cable name of 24 chars X", vid: 0x1111, pid: 0x2222 }];
    F.cards = [{ no: 999, name: "Anker 737 Prime 300W", pass: 99, fail: 99, skip: 99, vid: 0x291A, pid: 0x2000, pdos: 8, runs: 99, state: "done", level: "deep" }];
    return 1;
  };

  // What the charger answered (F.answers: {pd, ufcs} reply bytes in hex, tests/fixtures/charger_answers.txt), through the page's own
  // decoders; null = a firmware without them. F.reads counts the reads, F.link is the page's link (a test pushes log lines through it).
  F.answers = { pd: null, ufcs: null }; F.ansReads = { pd: 0, ufcs: 0 };
  function hexBytes(h) { return Uint8Array.from(h.match(/../g), function (x) { return parseInt(x, 16); }); }
  R.sourceInfo = async function () { F.ansReads.pd++; F.link = this.link; return F.answers.pd ? P.decodeSourceInfo(hexBytes(F.answers.pd)) : null; };
  R.ufcsInfo = async function () { F.ansReads.ufcs++; return F.answers.ufcs ? P.decodeUfcsInfo(hexBytes(F.answers.ufcs)) : null; };
  R.askAgain = async function () { F.sent.push({ call: "askAgain" }); maybeFail("askAgain"); return F.asked || { state: "done", attach_failed: false }; };
  R.pdos = async function () { return { valid: true, num_pdos: F.pd.pdos.length, pdos: clone(F.pd.pdos) }; };
  R.pdStatus = async function () { return clone(F.pd.status); };
  R.pdRequest = async function (pos, o) {
    o = o || {};
    F.sent.push({ call: "pdRequest", pos: pos, mv: o.mv || 0, ma: o.ma || 0, confirm: !!o.confirm });
    maybeFail("pdRequest");
    var p = F.pd.pdos[pos - 1];
    F.pd.status = { state: "ready", result: "ok", held: true, epr: false, pos: pos, mv: o.mv || p.max_mv, ma: o.ma || p.max_ma, hard_resets: 0, auto_hold: false };
    return clone(F.pd.status);
  };
  R.pdAttach = async function (mv, ma, o) { F.sent.push({ call: "pdAttach", mv: mv, confirm: !!(o && o.confirm) }); return clone(F.pd.status); };
  R.pdRelease = async function () { F.sent.push({ call: "pdRelease" }); F.pd.status.held = false; return clone(F.pd.status); };
  R.pdReset = async function () { F.sent.push({ call: "pdReset" }); return clone(F.pd.status); };
  R.stop = async function () { F.sent.push({ call: "stop" }); return { active: [], active_mask: 0, vbus_mv: 5000, fc_release_busy: false }; };
  R.identity = async function () {
    return { valid: true, epr: false, epr_partial: false, cuktech: false, xiaomi: false, vid: 0x2B1D, pid: 0x1234, bcd: 0x100, svids: [0xFF01],
             vendor: "Fake Maker", model: "F-1" };
  };
  // F.fail = { call: "pdRequest", status: 4 } makes the next such call answer with that firmware status once; F.needConfirmOnce does it for identify.
  F.fail = null; F.needConfirmOnce = false;
  function maybeFail(call) {
    if (F.fail && F.fail.call === call) {
      var f = F.fail; F.fail = null;
      if (f.timeout) throw new P.RemoteTimeout("no answer");
      throw new P.RemoteError(f.status, 0x41);
    }
  }
  R.identifyRun = async function (o) {
    F.sent.push({ call: "identifyRun", confirm: !!(o && o.confirm) });
    if (F.needConfirmOnce && !(o && o.confirm)) { F.needConfirmOnce = false; throw new P.RemoteError(P.STATUS.NEED_CONFIRM, 0x40); }
    return { identify: { state: "done", answered: ["identity"], no_answer: [], retries: 0, sink_pdos: F.idSinkPdos || 3, dual_role: F.idDualRole, revision: 3 }, identity: await R.identity() };
  };
  R.blackboxRead = async function () { return { overwritten: false, frozen: false, rebooted: false, next: 0, head: 0, events: [] }; };
  R.pdHandback = async function (c) { F.sent.push({ call: "pdHandback", confirm: !!c }); return { verdict: "ok", text: "handed back", allowed: true }; };
  R.appleRead = async function (arm) { F.sent.push({ call: "appleRead", arm: !!arm }); return { armed: !!arm, why: "ok", reads: 1, ok: true }; };
  R.fc = async function (op, o) {
    o = o || {};
    if (op === "trigger") {
      F.sent.push({ call: "fc", op: op, proto: o.proto, mv: o.mv, confirm: !!o.confirm, allowInline: !!o.allowInline });
      F.fc.state = "holding"; F.fc.proto = o.proto.toUpperCase(); F.fc.target_mv = o.mv;
    } else if (op === "scan") F.sent.push({ call: "fc", op: op, confirm: !!o.confirm });
    else if (op === "reset") { F.sent.push({ call: "fc", op: op }); F.fc.state = "idle"; F.fc.proto = "NONE"; }
    return clone(F.fc);
  };
  F.vooc = { on: false };
  R.voocMonitor = async function (on) {
    if (on !== undefined) { F.sent.push({ call: "voocMonitor", on: !!on }); F.vooc.on = !!on; }
    return { enabled: F.vooc.on, running: F.vooc.on, session_active: false, handshake: F.vooc.on, paused: false, stalled: false,
             sessions: F.vooc.on ? 2 : 0, wakes: 3, partials: 0, edges: 400, frames: 12, pairs: 6, hs_pairs: 3, ident: "0x86", ident_reply: "0x12A",
             r82: { last: "0x12A", min: "0x120", max: "0x130", n: 5 }, p82_us: { last: 0, mean: 0, n: 0 }, ncmds: 0, other: 0, storms: 0,
             retry_ms: 0, stall: { cmd: null, silent: 0 }, cmds: [] };
  };
  R.pdSpecStatus = async function () { return clone(F.spec); };
  // F.specHold: the charger's list differs from its card's last run: the first START is held (state "listwarn"), a second one goes past it
  R.pdSpecStart = async function (mask, confirm, full20, cable) {
    if (!confirm) throw new RangeError("confirm the spec check");
    F.sent.push({ call: "pdSpecStart", mask: mask, confirm: !!confirm, full20: !!full20 });
    F.spec.state = F.specHold && F.spec.state !== "listwarn" ? "listwarn" : "running"; F.spec.families = mask;
    return clone(F.spec);
  };
  R.pdSpecStop = async function () {
    F.sent.push({ call: "pdSpecStop" });
    if (F.spec.state === "listwarn") { F.spec.state = "idle"; return clone(F.spec); }
    F.spec.state = "finished"; F.spec.stop = "user"; return clone(F.spec);
  };
  R.emarker = async function () {
    return { valid: true, vendor: "FakeCo", vid: 0x1111, pid: 0x2222, speed: "USB 3.2 Gen 2", max_voltage_v: 20, max_current_a: 5, max_power_w: 100,
             active: false, xid: 0, hw_rev: 1, fw_rev: 2, detail: null, num_vdos: 2, vdos: [1, 2] };
  };
  R.emList = async function () { return clone(F.saved); };
  R.emSpoof = async function (t) {
    if (t !== "status") F.sent.push({ call: "emSpoof", target: t });
    if (t === "off") F.spoof = { active: false, seq: 0, requests: 0, replies: 0 };
    else if (typeof t === "number") F.spoof = { active: true, seq: t, requests: 0, replies: 0 };
    return clone(F.spoof);
  };
  R.emDelete = async function (seq) { F.sent.push({ call: "emDelete", seq: seq }); F.saved = F.saved.filter(function (c) { return c.seq !== seq; }); };
  R.emRename = async function (seq, name) { F.sent.push({ call: "emRename", seq: seq, name: name }); F.saved.forEach(function (c) { if (c.seq === seq) c.name = name; }); };
  R.cardsList = async function () { return clone(F.cards); };
  R.cardsDelete = async function (no) { F.sent.push({ call: "cardsDelete", no: no }); F.cards = F.cards.filter(function (c) { return c.no !== no; }); };
  R.cardsRename = async function (no, name) { F.sent.push({ call: "cardsRename", no: no, name: name }); F.cards.forEach(function (c) { if (c.no === no) c.name = name; }); };
  R.emLearned = async function () {
    return { summary: { outcome: "none", vid: 0, pid: 0, entries: 0, rows: 0, attached: null, logFull: false, unmatchedPolicy: "hold" }, entries: [] };
  };
  R.emUnmatched = async function () { return { total: 0, held: 0, entries: [] }; };
  // Twins, PD Limit, Battery: decoded records as the k2proto decoders return them.
  function twin(seq, name, o) {
    return Object.assign({ version: 4, seq: seq, name: name, vid: 0x18D1, pid: 0x4EE1, id_hi: 0x1A0, pd_rev: 2, learned: "device alone",
      pdos: [0x0001912C, 0x0002D12C, 0xC8DC212C], request: null, declared: null, observed: null, revision: null, sink_ext: null, bytes: 50 }, o || {});
  }
  F.twins = [twin(1, "Pixel 9"), twin(2, "Laptop", { learned: "inline sniff", request: { rdo: 0x3004B12C, pdo: 0x0004B12C } })];
  F.twPred = { kind: "fixed", limiter: "charger", mismatch: false, observed: false, pos: 2, mv: 9000, ma: 3000, mw: 27000, want_mw: 45000, claim_w: 0, cable_ma: 3000, cable_mv: 20000 };
  F.lim = { armed: false, state: "off", why: "none", injections: 0, rejects: 0, ignores: 0, req_pos: 0, limit_mw: 0, req_mw: 0, req_rdo: 0, forged: [] };
  F.limCfg = { fixed: { enabled: true, max_mv: 0, max_ma: 0 }, pps: { enabled: true, max_mv: 0, max_ma: 0 }, avs: { enabled: true, max_mv: 0, max_ma: 0 }, limit_mw: 0, keep_cut: false };
  F.bat = { state: "idle", mode: "charge", wiring: "same-port", phases: 0, result: "ok", write_failed: false, unwritten: false, monitor: true, efficiency_final: false, empty: false,
            id: 0, end_ma: 50, end_s: 60, run_s: 0, phase_s: 0, in_uwh: 0, out_uwh: 0, in_uah: 0, out_uah: 0, efficiency_permille: null, runs_stored: 0, next_wiring: "same-port" };
  F.batRec = null;
  var seedPages = F.seed;
  F.seed = function () {
    seedPages();
    var long = function (i) { return ("Device twin name no " + i + " XXXX").slice(0, 24); };
    F.twins = [];
    for (var i = 1; i <= 12; i++) F.twins.push(twin(i, long(i), { vid: 0x05AC, pid: 0x7319, revision: 0x32100000, learned: "inline asked",
      pdos: [0x0001912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000641F4, 0xC8DC212C, 0xC1A42164], request: { rdo: 0x5003C12C, pdo: 0x000641F4 },
      declared: { pt: [1, 2], svids: [0xFF00, 0xFF01, 0x8087, 0x05AC, 0x1234, 0x5FC9], modes: [{ svid: 0xFF01, vdo: 0x00000C45 }, { svid: 0x8087, vdo: 0x00000001 }] } }));
    F.twPred = { kind: "fixed", limiter: "cable", mismatch: true, observed: true, pos: 5, mv: 20000, ma: 5000, mw: 100000, want_mw: 240000, claim_w: 240, cable_ma: 5000, cable_mv: 50000 };
    F.lim = { armed: true, state: "limited", why: "the charger refuses re-offers", injections: 255, rejects: 255, ignores: 255, req_pos: 7, limit_mw: 100000, req_mw: 100000, req_rdo: 0x7004B12C,
              forged: [0x2A01912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000641F4, 0xC1A42164, 0xC8DC212C] };
    F.limCfg = { fixed: { enabled: true, max_mv: 15000, max_ma: 3250 }, pps: { enabled: false, max_mv: 0, max_ma: 0 }, avs: { enabled: false, max_mv: 0, max_ma: 0 }, limit_mw: 100000, keep_cut: true };
    F.bat = Object.assign(F.bat, { state: "between", mode: "round-trip", wiring: "moved", phases: 2, monitor: false, write_failed: true, id: 65535, end_ma: 65535, end_s: 65535,
      run_s: 4294967295, phase_s: 4294967295, in_uwh: 4294967295, out_uwh: 4294967295, in_uah: 4294967295, out_uah: 4294967295, efficiency_permille: 1000, runs_stored: 255, next_wiring: "moved" });
    var ph = function (kind, end) { return { kind: kind, end: end, gaps: 65535, time_s: 4294967295, in_uwh: 4294967295, out_uwh: 4294967295, in_uah: 4294967295, out_uah: 4294967295 }; };
    F.batRec = { version: 2, id: 65535, mode: "round-trip", wiring: "moved", state: "between", resumes: 63, gap_s: 4294967295, end_ma: 65535, end_s: 65535,
      phases: [ph("charge", "manual"), ph("discharge", "running")], curve_interval_s: 60, curve: [], totals: {}, efficiency_permille: 1000, charge_ratio_permille: 1000 };
    return 1;
  };
  R.twinList = async function () { return F.twins.map(function (t) { return t.seq; }); };
  R.twinGet = async function (seq) { return clone(F.twins.filter(function (t) { return t.seq === seq; })[0]); };
  R.twinPredict = async function () { return F.twPred ? clone(F.twPred) : null; };
  R.twinUsb = async function (seq, which) { return which ? "" : "USB 3.2 Gen2 10G +DP 2-lane"; };
  R.twinRename = async function (seq, name) { F.sent.push({ call: "twinRename", seq: seq, name: name }); F.twins.forEach(function (t) { if (t.seq === seq) t.name = name; }); };
  R.twinDelete = async function (seq) { F.sent.push({ call: "twinDelete", seq: seq }); F.twins = F.twins.filter(function (t) { return t.seq !== seq; }); };
  F.twinSaveNeedsConfirm = false;
  // F.twinSaveBusy: `action twin-save` answers Busy (nothing held, a refusal, a failed save); F.twinRefusal is what an inline start
  // without the confirm bit answers then (pd::IqRefusal words). Neither starts anything.
  F.twinSaveBusy = false; F.twinRefusal = "needs the confirm";
  F.twinInline = null;
  R.twinInlineStart = async function (o) {
    F.sent.push({ call: "twinInlineStart", confirm: !(o && o.confirm === false) });
    return { started: false, refusal: F.twinRefusal };
  };
  R.twinInlineAbort = async function () { F.sent.push({ call: "twinInlineAbort" }); if (F.twinInline) F.twinInline.aborted = true; return true; };
  // Store ops 6 check / 5 scrub and ACTION 8 link-reset, through the page's own decoders where there is one.
  R.savedLog = async function () {
    F.sent.push({ call: "savedLog" });
    return new TextEncoder().encode(F.savedLog || "");
  };
  R.fsCheck = async function () {
    F.sent.push({ call: "fsCheck" });
    return P.decodeFsCheck(Uint8Array.from([F.fsBad ? 0 : 1, 1, 131, 0, 146, 0, 3, 24, 0, F.fsBad ? 2 : 0, 9, 1, 2, 0, 0, 1]));
  };
  R.fsScrub = async function () { F.sent.push({ call: "fsScrub" }); return P.decodeFsScrub(Uint8Array.from([1, 4, 0, 2, 1, 3, 127, 0, 146, 0])); };
  if (!R.linkResetFaked) {
    R.linkReset = async function (confirm) { F.sent.push({ call: "linkReset", confirm: !!confirm }); return "resetting link (Hard Reset)"; };
    R.linkResetFaked = true;
  }
  R.twinInlineStatus = async function () {
    F.sent.push({ call: "twinInlineStatus" });
    if (F.twinInline && F.twinInline.polls && F.twinInline.polls.length > 1) return clone(F.twinInline.polls.shift());
    if (F.twinInline && F.twinInline.polls && F.twinInline.polls.length === 1) return clone(F.twinInline.polls[0]);
    return { running: false, pending: false, done: true, phase: "done", step: "done", why: "none", match: "same contract",
             learn: { how: "ok", store_err: "ok", seq: F.twins.length, existed: false, unchanged: false }, ms: 1200 };
  };
  R.action = async function (name, confirm) {
    F.sent.push({ call: "action", name: name, confirm: !!confirm });
    if (name === "twin-save" && F.twinSaveNeedsConfirm && !confirm) throw new P.RemoteError(P.STATUS.NEED_CONFIRM, P.CMD.ACTION);
    if (name === "twin-save" && F.twinSaveBusy) throw new P.RemoteError(P.STATUS.BUSY, P.CMD.ACTION);
    if (name === "twin-save") {
      if (confirm && (!F.twinInline || !F.twinInline.fail)) F.twins.push(twin(F.twins.length + 1, "New device"));
      else if (!confirm) F.twins.push(twin(F.twins.length + 1, "Alone device"));
    }
    return {};
  };
  R.pdLimit = async function () { return clone(F.lim); };
  R.pdLimitConfig = async function () { return clone(F.limCfg); };
  R.pdLimitArm = async function (cfg) { F.sent.push({ call: "pdLimitArm", cfg: clone(cfg) }); F.limCfg = clone(cfg); F.lim.armed = true; F.lim.state = "armed"; F.lim.limit_mw = cfg.limit_mw; return clone(F.lim); };
  R.pdLimitOff = async function () { F.sent.push({ call: "pdLimitOff" }); F.lim.armed = false; F.lim.state = "off"; F.lim.forged = []; return clone(F.lim); };
  R.battery = async function () { return clone(F.bat); };
  R.batteryList = async function () { return F.batRec ? [F.batRec.id] : []; };
  R.batteryRecord = async function (id) { return F.batRec && id === 0 ? clone(F.batRec) : null; };

  // Power guard (CMD_GUARD): the fake answers bytes, so the page's own encoder and decoder run. F.guard.ops records every
  // write (status and trace reads are only counted); refuse[op] = result code, slow[op] = ms, gone = a firmware without it.
  var G = F.guard = { ops: [], reads: 0, traces: 0, refuse: {}, slow: {}, gone: false,
    sup: { state: 0, mode: 0, end: 0, pos: 0, type: 0, trip: 0, set_mv: 0, set_ma: 0, mv: 5000, ma: 0, trip_mv: 0, trip_ma: 0 },
    fuse: { state: 0, why: 0, ov: 0, uv: 0, oc: 0, op: 0, delay: 100, trip_mv: 0, trip_ma: 0, over: 0 },
    lim: { on: 0, why: 0, mwh: 0, mah: 0, secs: 0, tail: 0, uwh: 0, uah: 0, run: 0 },
    trace: [], head: { owner: 0, cut: 0, resets: 0 } };
  function block(which, res) {
    var p = new Uint8Array([40, 52, 56][which]), v = new DataView(p.buffer), s = G.sup, f = G.fuse, l = G.lim;
    var w = function (at, x) { v.setUint16(at, x, true); }, u = function (at, x) { v.setUint32(at, x, true); };
    p[0] = which; p[1] = res; p[2] = 1; p[3] = s.state ? 1 : 0;
    if (G.head.cut) { p[3] = G.head.owner; p[4] = G.head.cut; p[5] = G.head.resets; }
    w(8, s.mv); w(10, s.ma);
    if (which === 0) {
      p[12] = f.state; p[13] = f.why; p[17] = 150;
      [f.ov, f.uv, f.oc, f.op, f.delay, 500, f.trip_mv, f.trip_ma, f.over, 24].forEach(function (x, i) { w(20 + 2 * i, x); });
    } else if (which === 1) {
      p[12] = l.on; p[13] = l.why; u(16, l.mwh); u(20, l.mah); u(24, l.secs); w(28, l.tail); w(30, 1000); w(32, 60);
      u(36, l.uwh); u(40, l.uah); u(44, l.run);
    } else {
      p[12] = s.state; p[13] = s.mode; p[14] = s.end; p[15] = s.pos; p[16] = s.type; p[17] = s.trip;
      [s.set_mv, s.set_ma, s.set_mv, s.set_mv, 0, 0, 1, 40, s.pos ? 20 : 0, 3300, 11000, 3000,
       s.pos ? s.set_mv + 900 : 0, s.pos ? s.set_ma + 150 : 0, s.trip_mv, s.trip_ma, 0, 22].forEach(function (x, i) { w(20 + 2 * i, x); });
    }
    return p;
  }
  var guardLink = { call: async function (cmd, payload) {
    var q = Uint8Array.from(payload), v = new DataView(q.buffer), op = q[0];
    if (G.gone) throw new P.RemoteError(P.STATUS.UNKNOWN_CMD, cmd);
    if (op === 0) { G.reads++; return { payload: block(q[1], 0) }; }
    if (op === 8) {
      G.traces++;
      var part = G.trace.slice(q[1], q[1] + 8), t = new Uint8Array(3 + 6 * part.length), tv = new DataView(t.buffer);
      t[0] = G.trace.length; t[1] = G.trace.length ? 3 : 0; t[2] = part.length;
      part.forEach(function (x, i) { tv.setUint16(3 + 6 * i, x[0], true); tv.setUint16(5 + 6 * i, x[1], true); tv.setUint16(7 + 6 * i, 20 * (q[1] + i), true); });
      return { payload: t };
    }
    G.ops.push(Array.from(q));
    if (G.slow[op]) await new Promise(function (r) { setTimeout(r, G.slow[op]); });
    var which = op < 4 ? 0 : op < 6 ? 1 : 2, res = G.refuse[op] || 0, s = G.sup, f = G.fuse, l = G.lim;
    if (op === 6 && !res && v.getUint16(2, true) > 5000 && !(s.state && v.getUint16(2, true) <= s.set_mv) && !q[1]) res = 3;
    if (!res) {
      if (op === 1) { f.state = 1; f.ov = v.getUint16(6, true); f.uv = v.getUint16(8, true); f.oc = v.getUint16(10, true); f.op = v.getUint16(12, true); f.delay = v.getUint16(14, true); }
      else if (op === 2) { f.state = 0; G.trace = []; }
      else if (op === 3) { f.state = 1; G.trace = []; }
      else if (op === 4) { l.on = 1; l.why = 0; l.mwh = v.getUint32(2, true); l.mah = v.getUint32(6, true); l.secs = v.getUint32(10, true); l.tail = v.getUint16(14, true); }
      else if (op === 5) { l.on = 0; l.why = 5; }
      else if (op === 6) { s.state = 4; s.mode = 1; s.end = 0; s.pos = 5; s.type = 4; s.set_mv = v.getUint16(2, true); s.set_ma = v.getUint16(4, true); s.mv = s.set_mv; s.ma = 120; }
      else if (op === 7) { s.state = 0; s.mode = 0; s.end = 1; s.pos = 0; s.mv = 5000; s.ma = 0; }
    }
    return { payload: block(which, res) };
  } };
  ["guard", "guardOp", "guardTrace"].forEach(function (name) {
    var real = R[name];
    R[name] = function () { var self = Object.create(this); self.link = guardLink; return real.apply(self, arguments); };
  });
})();
