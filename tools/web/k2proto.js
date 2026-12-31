// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// Open-K2 remote protocol for the WebHID dashboard: plain JS, no dependencies, no DOM.
// Mirrors tools/k2_remote.py (the reference); layouts are in include/k2/core/remote_proto.hpp and
// docs/architecture/REMOTE.md. tools/web/k2.html embeds this file verbatim in <script id="k2proto">
// (`make web-sync` refreshes it); tests/test_k2proto.mjs loads it under Node.
var K2Proto = (function () {
  var FRAME_SIZE = 64, REQ_HEADER = 5, RSP_HEADER = 6;
  var MAX_REQ_PAYLOAD = FRAME_SIZE - REQ_HEADER;
  var DFU_MAGIC = [0x44, 0x46, 0x55, 0x21];   // "DFU!", u32 0x21554644 little endian (kDfuMagic)
  var FACTORY_WIPE_MAGIC = [0x57, 0x49, 0x50, 0x45];   // "WIPE", u32 0x45504957 little endian (kFactoryWipeMagic)
  var CMD = { PING: 1, BUTTON: 2, GET_STATE: 3, GET_PDOS: 4, GET_EMARKER: 5, ACTION: 6, SET_PAGE: 7,
              REBOOT: 8, LOG: 9, SCREENSHOT: 10, CHARGER_TEST: 0x0B, CHARGER_UNITS: 0x0C, CHARGER_CABLE: 0x0D, CHARGER_SWEEP: 0x0F, DEBUG_PDOS: 0x20, ADC_RAW: 0x21, RIPPLE: 0x22, DEBUG_PD_MSG: 0x23,
              GET_IDENTITY: 0x24, DEBUG_LINK: 0x25, DEBUG_EPR_INFO: 0x28, DEBUG_CC_PROBE: 0x2A, DFU_ENTER: 0x30, DEBUG_FAULT: 0x31, FC: 0x32, FACTORY_WIPE: 0x33, BOOT_INFO: 0x35, MEMORY: 0x36, POWER: 0x37, CABLE_R: 0x50, LAB: 0x51, UFCS: 0x52, QRTEST: 0x53, CHARGER_AVS_SWEEP: 0x54, CHARGER_SCP_SWEEP: 0x5E, PD_STRESS: 0x55, LOOP_PROBE: 0x57, PD_SPEC: 0x5A, CHARGER_LEVEL: 0x5B, CHARGER_SWEEP_DEPTH: 0x5D, SETTINGS: 0x38, GUARD: 0x5F, BATTERY: 0x58, CHARGER_SVOOC_CAP: 0x59, EM_LIB: 0x61, CARDS: 0x62, TWIN: 0x63, BLACK_BOX: 0x70, TRANS_CAP: 0x71, DIAGNOSE: 0x72,
              IDENTIFY_DEVICE: 0x40, PD_REQUEST: 0x41, PD_RESET: 0x42, PD_TRIGGER_STATUS: 0x43, PD_RELEASE: 0x44, PD_MATCH: 0x45, USB_LINK: 0x46, PD_REREAD: 0x47, PD_ATTACH: 0x48, PD_HANDBACK: 0x49, APPLE_READ: 0x4A, STOP: 0x4B, LEASE: 0x4C, OPPO_PROBE: 0x4D, PD_LIMIT: 0x4E, PD_DETACH: 0x4F,
              STORE: 0x60, CDC_STREAM: 0x2C, EVENTS: 0x10,
              SCREEN_DATA: 0x8A, RIPPLE_DATA: 0x8B };
  var STATUS = { OK: 0, UNKNOWN_CMD: 1, BAD_LENGTH: 2, BAD_ARG: 3, BUSY: 4, NEED_CONFIRM: 5 };
  // The main-loop stages (k2/core/stage_meter.hpp stage::name, k2_remote.STAGE_NAMES): PD Spec's timers word 7 names one.
  var STAGE_NAMES = ["none", "idle", "usb", "shell", "msc", "remote", "capture", "fctrig", "transcap", "service", "buttons", "fusb302",
    "power", "psource", "dpsniff", "pdtrace", "diaglive", "adc", "loopguard", "accel", "fastcharge", "boottrace", "session", "rdcomeback",
    "handback", "rescan", "survey", "bbpersist", "reportcard", "bootscreen", "ui", "stack", "heartbeat", "battery", "memstat", "eekeep", "specsave", "fsprep", "jstage", "guard"];
  var STATUS_NAMES = ["ok", "unknown command", "bad length", "bad argument", "busy", "needs confirmation"];
  var SHOT_FLAG_LAST = 0x01, SHOT_FLAG_ABORT = 0x80, SHOT_FORMAT_RLE565 = 1;
  var SHOT_REFUSED_TIMING = 1;   // the one byte of a refused SCREENSHOT (Busy): a PD timing run is on the wire (firmware kShotRefusedTiming)
  var BUTTONS = { back: 0, minus: 1, ok: 2, plus: 3 };
  // fc-scan raises the output above 5 V: the firmware refuses it (NEED_CONFIRM) unless action() is given confirm = true.
  var ACTIONS = { "pd-rescan": 1, "emarker": 2, "energy-reset": 3, "fc-scan": 4, "fc-reset": 5, "identify": 6,
                  "twin-save": 7, "link-reset": 8, "epr-read": 9 };   // Link > Sink "Save as twin"; asking inline resets the link: confirm byte
  // include/k2/pd/pd_sink.hpp and include/k2/pd/pd_identify.hpp enums, in order
  var PD_ERRS = ["ok", "no source caps", "bad PDO position", "over the voltage cap", "voltage outside the PDO range",
                 "inline: a live sink is attached", "busy", "PDO advertises no current",
                 "a spoof is armed on the K2", "through a cable: the charger has to be straight in the top port",   // 8..11: a port cable
                 "the K2 is powered from this port", "pinned Rd"];
  var BUSY_WHYS = ["", "a protocol scan or tool owns the port", "legacy unit running (PD-silent)", "identify running", "probe running",
                   "re-announcing the source caps first", "negotiation in flight (previous request not settled)",
                   "bench supply on or fuse tripped"];
  var SINK_STATES = ["idle", "epr-entering", "epr-wait-caps", "requesting", "transition", "ready", "aborting", "failed"];
  var SINK_RESULTS = ["none", "ok", "rejected", "wait-exhausted", "timeout", "tx-failed", "hard-reset", "soft-reset",
                      "aborted", "over-cap", "epr-failed", "bad-choice", "not-offered"];
  // Step.detail of an EPR skip (charger_test.hpp kDetailEprFail / kDetailMonitor*), above 128 + pd::Err
  var EPR_DETAILS = { 136: "cause unknown", 137: "cable not EPR capable", 138: "no VCONN from source",
                      139: "no EPR bit in RDO", 140: "source busy, retry", 141: "no EPR bit in PDO", 142: "invalid reason", 143: "invalid reason",
                      144: "EPR: above K2's 36V monitor", 145: "EPR: above K2's 48V monitor",
                      146: "EPR: above the K2's monitor", 147: "EPR offered: needs EPR cable",
                      148: "EPR list withheld: cable-gated",
                      149: "cause unknown", 150: "cable not EPR capable",
                      151: "no VCONN from source", 152: "no EPR bit in RDO",
                      153: "source busy, retry", 154: "no EPR bit in PDO",
                      155: "not unlocked (no OEM chain)", 156: "not unlocked (chain unfinished)", 157: "not unlocked (3 A cable)",
                      158: "not unlocked (vendor not accepted)", 159: "not unlocked (source reset)" };
  var ID_STATES = ["idle", "running", "done", "aborted"];
  // pd_identify.hpp IdStep: mask bit = index (sink-cap-ext is asked right after sink-cap).
  var ID_STEPS = ["identity", "svids", "modes", "sink-cap", "status", "revision", "battery-cap", "battery-status", "mfr-info",
                  "batt-mfr-info", "sink-cap-ext", "done"];
  var ID_OP_EXT = 3, ID_DRP_WHY = [[1, "cc-toggle"], [2, "sink-pdo"], [4, "drp-bit"]];
  // Rotation pages 0..6; while a submenu is open GET_STATE.page is 7 + index into MENUS (include/k2/ui/ui_types.hpp).
  var PAGES = ["home", "detail", "chargertest", "lines", "settings", "graphs", "ripple"];
  var MENUS = ["trigger", "emarker", "pdtrigger", "cabler", "blackbox", "spoof", "usblink", "autorotate", "cards", "share", "connection", "diag", "qrtest", "twin", "loopprobe", "pdstress", "diagnosis", "battery", "memory", "display", "tools", "homeboxes", "pdspec", "compat", "ctsettings", "supply", "fuse", "chargelimit"];
  var SETTINGS_MENUS = ["usblink", "autorotate", "memory", "display", "ctsettings"];
  function pageName(i) {
    if (i < PAGES.length) return PAGES[i];
    var k = i - PAGES.length;
    return k < MENUS.length ? (SETTINGS_MENUS.indexOf(MENUS[k]) >= 0 ? "settings/" : "tools/") + MENUS[k] : String(i);
  }
  // fastcharge::Protocol in enum order (include/k2/fastcharge/fastcharge_classify.hpp)
  var FC_NAMES = ["...", "NO INPUT", "NO QUICK", "DCP 5V", "QC3.0", "QC2.0 5V", "QC2.0 9V", "QC2.0 12V",
                  "QC2.0 20V", "AFC FCP", "SCP", "APPLE 2.4A", "APPLE 2.1A", "APPLE 1.0A", "USB2.0 HI",
                  "USB1.1 LOW", "SAM 2.0A", "VOOC WARP", "SVOOC", "PD PE", "PD MTK", "PD", "USB DATA", "PD?"];
  var ADC_CHANNELS = [0, 1, 2, 3, 4, 5, 6, 7, 16, 17];
  var ADC_SCAN = ["aux", "cc1", "cc2", "dp", "dm", "ntc", "vref"];
  var RIPPLE_SAMPLES = 512, RIPPLE_FULL_SCALE = 4095, RIPPLE_CHUNK = 28;
  var FC_ALLOW_INLINE = 2;
  // Mirrors the on-device trigger page (include/k2/ui/ui_trigger.hpp): selectable levels in mV and the default index.
  var FC_LEVELS = {
    qc2: { mv: [5000, 9000, 12000, 20000], def: 1 }, qc3: { mv: [5000, 6000, 9000, 12000], def: 2 },
    "qc3+": { mv: [5000, 6000, 9000, 12000], def: 2 }, afc: { mv: [9000, 12000], def: 0 },
    fcp: { mv: [5000, 9000, 12000], def: 1 }, scp: { mv: [5000, 9000, 11000], def: 0 },
    vooc: { mv: [5000], def: 0 }, svooc: { mv: [5000], def: 0 }, svooc65: { mv: [5000], def: 0 },
    ufcs: { mv: [5000, 9000, 12000], def: 0 }, vivo: { mv: [5000, 7000, 9000, 11000], def: 0 }
  };
  var FC_PROTOS = ["qc2", "qc3", "qc3+", "afc", "fcp", "scp", "vooc", "svooc", "svooc65", "ufcs", "vivo"];
  var FC_STATES = ["idle", "negotiating", "active", "failed"];
  var FC_FAILS = ["none", "need confirm", "over limit", "no power monitor", "busy", "unsupported", "no handshake",
                  "no response", "voltage not reached", "overvoltage", "source lost", "aborted", "PD or load active",
            "no answer", "handshake ok", "detected", "acked, no change", "set not taken", "no VBUS", "no ready answer"];
  var FC_OUTCOMES = ["-", "accepted", "rejected", "skipped"];
  var FC_OP = { status: 0, reset: 1, scan: 2, trigger: 3 };
  var FC_OP_VOOC = 4;   // vooc-monitor: inline VOOC monitor pages (k2_remote.py fc vooc), read by K2Remote.voocMonitor
  var FC_CONFIRM = 1, FC_SAFE_MV = 5000;
  var TEST_GROUPS = ["pd", "qc2", "qc3", "qc3+", "afc", "fcp", "scp", "vooc", "svooc", "svooc65", "ufcs", "vivo"];
  var TEST_ALGORITHMS = ["pd2-fixed", "pd3x-fixed", "epr", "spr-avs", "pps", "qc2", "qc3", "qc3+", "afc",
                         "fcp", "scp", "vooc", "svooc", "svooc65", "ufcs", "vivo",
                         "pd3.0-revision", "pd3.1-revision", "pd3.2-revision", "epr-avs", "qc2b", "qc3b"];
  var TEST_ALGORITHM_GROUPS = [0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0, 0, 0, 0, 1, 2];
  var TEST_STAGES = ["algorithms", "group", "cable", "identity", "review", "running", "results", "steps", "detail",
                     "resume", "changes", "ask", "refuse", "waiting", "custom", "listwarn"];
  var TEST_STATES = ["idle", "baseline", "requesting", "holding", "releasing", "done", "stopped", "unsafe", "detach charger", "initializing...",
                     "svooc ceiling", "pd spec"];
  // charger_test::Unit in enum order (the wire value is the index), the device's labels, and kDefaultUnits: the order a run takes
  // when no unit list is set (include/k2/chargertest/charger_test.hpp, src/chargertest/charger_test.cpp).
  var TEST_UNITS = ["pd", "qc2", "qc3", "qc3+", "afc", "fcp", "scp", "vooc", "svooc", "svooc65", "ufcs", "vivo", "pd-low"];
  var TEST_UNIT_LABELS = ["PD", "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO", "PD low"];
  var TEST_DEFAULT_UNITS = ["fcp", "scp", "afc", "vooc", "svooc", "svooc65", "vivo", "pd", "ufcs", "qc2", "qc3", "qc3+", "pd-low"];
  // 0x0B req [4, flags] START / [5] CANCEL (remote_proto.hpp kChargerTestStartReq ...): START is the device's own START after its
  // confirmation; the confirm bit is required (NEED_CONFIRM otherwise), ALL_TESTS picks the "All tests" preset (clear = keep the
  // draft selection). CANCEL is the device's BACK; CT_STOPPED names what it stopped (ChargerTestSession::Stopped).
  var CT_START_REQ = 4, CT_CANCEL_REQ = 5, CT_START_CONFIRM = 1, CT_START_ALL_TESTS = 2;   // bit 2 is retired (was any-list), never reused
  var CT_STOPPED = ["nothing", "run", "wait", "confirmation", "refusal", "resume"];
  var CT_CABLE_KINDS = ["off", "builtin", "saved"];   // ctcable::Kind
  // The built-in cables the START dialog lists (k2_remote.py DIALOG_BUILTINS / BUILTIN_LABELS).
  var CT_BUILTINS = [{ id: 1, label: "EPR 50V 5A" }, { id: 2, label: "Xiaomi 6A" }, { id: 4, label: "OnePlus 100W" },
                     { id: 8, label: "Lenovo 135W" }, { id: 9, label: "Lenovo 140W" },
                     { id: 10, label: "Lenovo 150W" }, { id: 11, label: "Lenovo 170W" }];
  // raguard::kRefusalText (include/k2/pd/ra_guard.hpp): the Refuse stage after START with a spoofed cable through a cable.
  var CT_GUARD_REFUSAL = "spoof needs the charger plugged into the K2 directly (top port); through a cable the cable itself answers";
  // raguard::kPulseRefusalText / kPulseFooter: the Refuse stage's USB-A variant (a port that pulses VBUS with no sink), told apart by
  // the footer words the view carries on that stage.
  var CT_PULSE_REFUSAL = "the charger is a USB-A port (VBUS pulses with no sink); its A-to-C cable has no e-marker, so the spoof won't apply";
  var CT_PULSE_FOOTER = "Skip spoof on USB-A";
  function ctGuardRefusal(view) { return view && view.message === CT_PULSE_FOOTER ? CT_PULSE_REFUSAL : CT_GUARD_REFUSAL; }
  var CT_LIST_WARNING = "the charger lists other PDOs than its card's last run (another device on the other port may take power); the K2's screen names the change";
  var CT_START_FOLLOW_MS = 45000, CT_START_POLL_MS = 500;
  var TEST_RESULTS = ["pending", "running", "pass", "fail", "skip"];
  var TEST_REASONS = ["none", "disabled", "not advertised", "over voltage cap", "not implemented", "confirm no load",
                      "no power monitor", "no source", "load attached", "tool busy", "fake offers", "request failed",
                      "timeout", "voltage outside band", "hard reset", "source lost", "cancelled", "5V release failed",
                      "offers changed", "PD active: use QC port", "revision cannot be forced", "select at least one test",
                      "physical cable limit", "unsupported PDO layout",
                      "charger stayed in PD", "rebooted during request", "rebooted during handover", "EPR entry refused", "no contract", "source shut off (needs replug)", "no PD after re-attach", "VBUS cut, source recovered", "blocked by PD", "no QC3+ response", "rebooted 3x", "needs external power", "PD gave up before START", "Class A only (no 20 V)", "not unlocked", "20 V via QC3 only", "PD only (output off)", "capped below target", "withdrawn by source", "wrong voltage on 5V contract", "needs load", "floored above target", "step resolution", "HID-cable loop: 5V lock", "advertised", "light run: not asked", "port cuts without load", "output folds back", "Xiaomi chain", "transition check", "D+/D- open: flip or data cable", "VID not OPPO/OnePlus/vivo", "no VBUS with OPPO cable", "output dips", "VBUS lost, no handshake", "no QC2 level", "floor above QC3 min", "floor above SCP min", "max current failed"];
  var TEST_ALL = (1 << TEST_ALGORITHMS.length) - 1;
  // How the Xiaomi 0x2717 auth chain ended, from its row's detail (mi_unlock::chain_text; tools/step_label.py mi_chain_text).
  function miChainText(code) {
    if (code === 0) return "no PD";   // the chain never ran (a legacy-only port)
    if (code === 1) return "no 0x2717 SVID";
    if (code === 2) return "no answer";
    if (code >= 4 && code <= 13) return "failed at step " + (code - 3);
    return code === 20 ? "done, verified" : code === 21 ? "done via 020A" : "unknown (" + code + ")";
  }
  // The flags of a transition-check row (Reason::ProgCheck, Step.detail holds the bits; tools/step_label.py prog_check_text).
  var PROG_FLAGS = ["overshoot", "slow rise", "transient", "level off"];
  function progCheckText(flags) {
    var o = [];
    for (var i = 0; i < PROG_FLAGS.length; i++) if ((flags >> i) & 1) o.push(PROG_FLAGS[i]);
    return o.join(", ");
  }
  var TEST_LEVELS = ["medium", "light", "deep"];   // charger_test::Level order: Medium 0 (the default), Light 1, Deep 2
  var LATENCY = ["n/a", "<10 ns (~1 m)", "10-20 ns (~2 m)", "20-30 ns (~3 m)", "30-40 ns (~4 m)",
                 "40-50 ns (~5 m)", "50-60 ns (~6 m)", "60-70 ns (~7 m)", ">70 ns"];
  var TERMINATION = ["Passive (VCONN not required)", "Passive (VCONN required)",
                     "Active (1 end powered)", "Active (both ends powered)"];
  var CHIPS = ["none", "INA228", "INA226", "INA237"];
  var SPEC_REVS = ["unknown", "PD2.0", "PD3.x", "reserved"];
  var PDO_TYPES = ["unknown", "fixed", "battery", "variable", "pps", "avs"];
  var SHORT_PRESS_MS = 100, LONG_PRESS_MS = 700;   // the firmware long-press threshold is 500 ms
  var BUSY_MARGIN_MS = 500, ACTION_TIMEOUT_MS = 15000;

  function FrameError(msg) { this.name = "FrameError"; this.message = msg; this.stack = new Error(msg).stack; }
  FrameError.prototype = Object.create(Error.prototype);
  function RemoteError(status, cmd, payload) {
    this.name = "RemoteError"; this.status = status; this.cmd = cmd; this.payload = payload || new Uint8Array(0);
    this.message = "command " + cmd + " failed: " + (STATUS_NAMES[status] || status);
    if (cmd === CMD.CHARGER_TEST && status === STATUS.BUSY) this.message += " (RAM results changed; retry results)";
    if (cmd === CMD.SCREENSHOT && status === STATUS.BUSY && this.payload.length && this.payload[0] === SHOT_REFUSED_TIMING)
      this.message = "Screenshot refused: a PD timing run is on the wire. Take it after the run.";
    if ((cmd === 0x41 || cmd === 0x42 || cmd === 0x44 || cmd === 0x48) && this.payload.length && this.payload[0] > 0 && this.payload[0] < PD_ERRS.length) {
      if (this.payload[0] !== 6) this.message += " (" + PD_ERRS[this.payload[0]] + ")";   // 6 = busy: the status name says it, the reason follows
      else if (cmd === 0x41 && this.payload.length > 1 && this.payload[1] > 0 && this.payload[1] < BUSY_WHYS.length) this.message += " (" + BUSY_WHYS[this.payload[1]] + ")";
    }
    this.stack = new Error(this.message).stack;
  }
  RemoteError.prototype = Object.create(Error.prototype);
  function RemoteTimeout(msg) { this.name = "RemoteTimeout"; this.message = msg || "no response"; this.stack = new Error(this.message).stack; }
  RemoteTimeout.prototype = Object.create(Error.prototype);
  function BootloaderDetected() {
    this.name = "BootloaderDetected"; this.message = "reply is a bootloader frame";
    this.stack = new Error(this.message).stack;
  }
  BootloaderDetected.prototype = Object.create(Error.prototype);

  // ---- framing ---------------------------------------------------------------------------------

  function packRequest(cmd, seq, payload) {
    payload = payload || [];
    if (payload.length > MAX_REQ_PAYLOAD) throw new RangeError("payload " + payload.length + " > " + MAX_REQ_PAYLOAD);
    var f = new Uint8Array(FRAME_SIZE);
    f[0] = 0xA5; f[1] = 0x4B; f[2] = cmd & 0xFF; f[3] = seq & 0xFF; f[4] = payload.length;
    f.set(payload, REQ_HEADER);
    return f;
  }

  function isResponse(raw) { return raw.length === FRAME_SIZE && raw[0] === 0xA6 && raw[1] === 0x4B; }
  // A change event (k2/core/change_events.hpp): A8 4B kind seq 00 len payload, pushed by the K2 while events are armed.
  function isEvent(raw) { return raw.length === FRAME_SIZE && raw[0] === 0xA8 && raw[1] === 0x4B; }
  function isBootloaderFrame(raw) { return raw.length >= 2 && raw[0] === 0xFF && raw[1] === 0x55; }

  // What an IN report is: a remote response, a bootloader frame, log text (first byte is
  // ASCII, never 0x80+) or an all-zero/empty idle report. Same split as k2_flasher.is_log_report.
  function classify(raw) {
    if (isResponse(raw)) return "response";
    if (isEvent(raw)) return "event";
    if (isBootloaderFrame(raw)) return "bootloader";
    if (raw.length && raw[0] < 0x80) { for (var i = 0; i < raw.length; i++) if (raw[i]) return "log"; }
    return "idle";
  }

  // EVENTS change bits, bit 0 first (remote_proto.hpp 0x10).
  var CHANGE_BITS = ["cards", "run", "pdspec", "contract", "settings", "cables", "twins", "resync"];
  var EVENT_KIND_CHANGE = 1, EVENTS_KEEPALIVE_MS = 10000;
  function changeBits(mask) {
    var b = {};
    CHANGE_BITS.forEach(function (n, i) { b[n] = !!(mask & (1 << i)); });
    return b;
  }
  // {kind, seq, mask, bits} of an event report; FrameError when it is not one.
  function parseEvent(raw) {
    if (!isEvent(raw)) throw new FrameError("not a change event");
    var n = raw[5];
    if (n > FRAME_SIZE - RSP_HEADER) throw new FrameError("event length " + n + " exceeds frame");
    var mask = n ? raw[RSP_HEADER] : 0;
    return { kind: raw[2], seq: raw[3], mask: mask, bits: changeBits(mask) };
  }
  // EVENTS reply: on, seq (the last report sent), was_on, bits (what this build reports).
  function decodeEvents(p) {
    need(p, 4, "events");
    return { on: !!p[0], seq: p[1], was_on: !!p[2], supported: changeBits(p[3]) };
  }

  function logText(raw) {
    var n = raw.indexOf(0);
    return new TextDecoder("utf-8").decode(n < 0 ? raw : raw.subarray(0, n));
  }

  function parseResponse(raw) {
    if (raw.length !== FRAME_SIZE) throw new FrameError("frame length " + raw.length + " != " + FRAME_SIZE);
    if (raw[0] !== 0xA6 || raw[1] !== 0x4B) throw new FrameError("not a remote response (bad magic)");
    var n = raw[5];
    if (n > FRAME_SIZE - RSP_HEADER) throw new FrameError("payload length " + n + " exceeds frame");
    return { cmd: raw[2], seq: raw[3], status: raw[4], payload: raw.slice(RSP_HEADER, RSP_HEADER + n) };
  }

  // ---- decoders --------------------------------------------------------------------------------

  function need(p, n, what) {
    if (p.length < n) throw new FrameError(what + " payload too short (" + p.length + " < " + n + ")");
  }
  function cstr(b) { var n = b.indexOf(0); return new TextDecoder("utf-8").decode(n < 0 ? b : b.subarray(0, n)); }
  function name(table, key) { return key < table.length ? table[key] : String(key); }
  function dv(p) { return new DataView(p.buffer, p.byteOffset, p.byteLength); }

  function directionOf(ma) { return ma > 0 ? "up" : ma < 0 ? "down" : "idle"; }

  function decodePing(p) {
    need(p, 29, "ping");
    return { proto: p[0], uptime_ms: dv(p).getUint32(1, true), git: cstr(p.subarray(5, 29)), version: cstr(p.subarray(29)) };
  }
  function decodePingHw(p) {
    need(p, 4, "hardware info");
    var accelNames = { 0: "none", 17: "SC7A20", 51: "LIS2DH12" };
    var chipNames = { 0: "none", 1: "INA228", 2: "INA226", 3: "INA237" };
    var digit = { 1: "8", 2: "6", 3: "7" }[p[1]] || "?";
    var minor = (p[3] & 1) ? String(p[2]).padStart(2, "0") : "--";
    var out = { hw: (p[0] === 0x11 ? "Q" : "N") + digit + "." + minor,
      accel: accelNames[p[0]] || "0x" + p[0].toString(16).padStart(2, "0").toUpperCase(),
      monitor: chipNames[p[1]] || "0x" + p[1].toString(16).padStart(2, "0").toUpperCase(), minor: minor };
    // the K2's serial number, the same as its USB one; older firmware stops after 4 bytes
    if (p.length >= 8) out.serial = dv(p).getUint32(4, true).toString(16).padStart(8, "0").toUpperCase();
    return out;
  }

  function decodeChargerTest(p) {
    need(p, 15, "charger-test");
    var v = dv(p), modern = p[0] === 2;
    if (p[0] !== 1 && !modern) throw new FrameError("unsupported charger-test schema " + p[0]);
    var header = modern ? 42 : 15, page = modern ? 1 : 2, reasons = modern ? TEST_REASONS.length : 20;
    var total = p[11], current = p[12], start = p[13], n = p[14];
    if (modern && p.length === 40 + 16 * n) header = 40;   // firmware up to v1.0-400: no ps_rdy timing bytes
    if (p[9] >= TEST_STATES.length || p[10] >= reasons || total > (modern ? 106 : 95) || current > total ||
        start > total || n > page || start + n > total || p.length !== header + 16 * n)
      throw new FrameError("invalid charger-test page shape");
    var out = { schema: p[0], run_id: v.getUint32(1, true), revision: v.getUint32(5, true),
                state: TEST_STATES[p[9]], reason: TEST_REASONS[p[10]], total: total, current: current,
                start: start, count: n, selection: null, stage: null, evidence: null };
    var runMask = 0, wire = 0;
    if (modern) {
      runMask = v.getUint32(15, true);
      var draft = v.getUint32(19, true), stage = p[23] >> 2, f = p[25];
      var ppsSweep = draft >= 0x80000000;   // draft bit 31: the PPS deep sweep is on (older firmware; 0 since 2026-12-19, PD Spec sweeps)
      var avsSweep = !!(draft & 0x40000000);   // draft bit 30: the AVS deep sweep is on (older firmware; 0 since 2026-12-19)
      var level = (draft >>> 28) & 3;           // draft bits 28..29: the level of the next run (charger_test::Level)
      var scpSweep = !!(draft & 0x08000000);   // draft bit 27: the SCP deep sweep is on
      draft = draft & 0x07FFFFFF;
      var runLevel = (runMask >>> 28) & 3;      // run bits 28..29: the level the run in hand ran at
      var dpdm = ["unknown", "open", "short"][runMask >>> 30];   // run bits 30..31: the D+/D- check of this attach (0 on older firmware; 3 is no word)
      var dark = !!(runMask & 0x08000000);       // run bit 27: the charger went dark (no contract after a Hard Reset)
      runMask = (runMask & 0x07FFFFFF) >>> 0;
      wire = p[23] & 3;
      if (dpdm === undefined || (runMask | draft) & ~TEST_ALL || level >= TEST_LEVELS.length || runLevel >= TEST_LEVELS.length || stage >= TEST_STAGES.length || (p[39] & 15) > 11)
        throw new FrameError("invalid charger-test selection or evidence");
      out.selection = { run_mask: runMask, configured_mask: draft, pps_sweep: ppsSweep, avs_sweep: avsSweep, scp_sweep: scpSweep, dark: dark, level: TEST_LEVELS[level], run_level: TEST_LEVELS[runLevel],
                        run: TEST_ALGORITHMS.filter(function (_, i) { return runMask & (1 << i); }),
                        configured: TEST_ALGORITHMS.filter(function (_, i) { return draft & (1 << i); }) };
      out.stage = TEST_STAGES[stage];
      out.evidence = {
        origin: out.run_id ? "run-start" : "no-run", source_session: v.getUint32(33, true), raw_header: v.getUint16(37, true), pdo_count: p[39] & 15,
        wire_revision_code: wire, wire_revision: SPEC_REVS[wire],
        source_rmdo: f & 1 ? { revision: (p[24] >> 4) + "." + (p[24] & 15), version: (p[32] >> 4) + "." + (p[32] & 15),
                              provenance: "source self-report" } : null,
        advertised: { pps: !!(f & 2), epr_table: !!(f & 4), spr_avs: !!(f & 8), epr_capable: !!(f & 16), partial_epr: !!(f & 64) },
        monitor_mv: v.getUint16(26, true),
        physical_cable: { observed: !!(f & 32), max_mv: v.getUint16(28, true), max_ma: v.getUint16(30, true) },
        spoof_on: !!(f & 128), independent_revision_tested: false,
        ps_rdy: header === 42 ? { out_of_band: !!(p[40] & 1), inferred: !!(p[40] & 2), late: !!(p[40] & 4), worst_ms: p[41] * 20 } : null,
        cut_retries: header === 42 ? p[40] >> 3 : 0,   // steps asked again after a legacy port dropped VBUS at 5 V (timing byte bits 3..7)
        dpdm: dpdm,   // the D+/D- check of this attach (run-selected bits 30..31)
        pass_scope: "negotiation and measured voltage only; not rated-current/power or PD revision checks"
      };
    }
    out.steps = [];
    for (var i = 0; i < n; i++) {
      var at = header + i * 16, code = p[at], pos = p[at + 1], flags = p[at + 2],
          verdict = p[at + 9], why = p[at + 10], detail = p[at + 11], raw = v.getUint32(at + 12, true);
      if (code >= (modern ? TEST_ALGORITHMS.length : 10) || pos > 11 || verdict >= TEST_RESULTS.length ||
          why >= reasons || flags & ~127 || (verdict === 4 && why === 0))   // bits 0-4, bit 5 a deep-sweep row, bit 6 Xiaomi
        throw new FrameError("invalid charger-test row");
      if (modern) {
        if (!(runMask & (1 << code))) throw new FrameError("charger-test row was not selected");
        if (code >= 16 && code <= 18 && (verdict !== 4 || why !== 20))
          throw new FrameError("unavailable charger-test algorithm must SKIP");
        if (code < 2 && (verdict === 2 || verdict === 3) && wire !== code + 1)   // warn, as k2_remote.py: one odd row must not lose the read
          console.warn("charger-test row contradicts negotiated wire revision");
      }
      out.steps.push(testRow(modern, start + i, code, pos, flags, v.getUint16(at + 3, true), v.getUint16(at + 5, true),
                             v.getUint16(at + 7, true), verdict, why, detail, raw, wire));
    }
    return out;
  }

  // One charger-test row from its wire fields (decodeChargerTest); a card's stored steps (k2report cardWireRows) are read the same way.
  function testRow(modern, index, code, pos, flags, target, request, measured, verdict, why, detail, raw, wire) {
      var group = modern ? TEST_ALGORITHM_GROUPS[code] : code, protocol = TEST_GROUPS[group];
      if (modern) {
        protocol = code === 0 ? "pd2-fixed" : code === 1 ? "pd3x-fixed" :
                   code === 2 ? (flags & 2 ? "epr-avs" : "epr-fixed") : TEST_ALGORITHMS[code];
        if (code >= 11 && code <= 13) protocol += "-5v-handshake";
      } else if (group === 0 && pos) {
        var kind = raw >>> 30;
        protocol = kind === 0 ? "pd-fixed" : kind === 3 ? (flags & 2 ? "pd-avs" : "pd-pps") : "pd-other";
      }
      var names = group === 0 ? (detail >= 128 ? PD_ERRS : SINK_RESULTS) : FC_FAILS;
      var detailCode = group === 0 && detail >= 128 ? detail - 128 : detail;
      var row = { index: index, group: TEST_GROUPS[group], protocol: protocol, pos: pos,
                  target_mv: target, request_ma: request,
                  measured_mv: measured, result: TEST_RESULTS[verdict], reason: TEST_REASONS[why],
                  detail: detail, detail_reason: flags & 32 ? (group !== 0 && !detail ? "deep sweep" : "deep sweep (" + detail + " points)") :   // a PD or SCP sweep row; QC3 / UFCS keep no point count
                    group === 0 && why === TEST_REASONS.indexOf("transition check") ? (progCheckText(detail) || "none") :
                    group === 0 && EPR_DETAILS[detail] ? EPR_DETAILS[detail] :
                    group === 0 && detail === 161 ? "deep sweep" :   // older firmware: kDetailSweep marker, no flag bit
                    detail ? (names[detailCode] || "unknown (" + detail + ")") : "none",
                  raw_pdo: raw, continuous: !!(flags & 1), avs: !!(flags & 2), sweep: !!(flags & 32),
                  attempts: (flags >> 2) & 7 };
      if (flags & 64) row.mi = true;   // the Xiaomi unit: its chain row (detail = how the 0x2717 chain ended) and the modes it unlocked
      if (row.mi && why === TEST_REASONS.indexOf("Xiaomi chain")) row.detail_reason = miChainText(detail);
      if (modern) {
        row.algorithm = TEST_ALGORITHMS[code];
        row.explanation = code >= 16 && code <= 18 ? "No independent PD3." + (code - 16) + " test" :
          why === 20 ? "Observed " + SPEC_REVS[wire] + "; revision cannot be forced" :
          // mirrors ct::explanation(): every EPR skip names its cause
          why === 3 && (code === 2 || code === 19) ? (EPR_DETAILS[detail] || "EPR: above the K2's monitor") :
          why === 2 && pos ? "No allowed current at target" :
          why === 22 && (code === 2 || code === 19) ? (detail >= 147 && detail <= 154 ? EPR_DETAILS[detail] : "EPR: cable not 50V 5A") :
          why === 2 && (code === 2 || code === 19) ? "EPR: not offered" :
          why === 27 ? (EPR_DETAILS[detail] || "EPR: entry refused") :
          why === 28 ? "EPR: no PD contract" :
          why === 38 ? (EPR_DETAILS[detail] || TEST_REASONS[why]) :
          why === 46 ? (detail ? "step resolution " + detail + "mV" : "steps ignored") :
          why === 54 ? "lines open" :   // charger_test.hpp kLinesOpenCell
          why === 53 ? (progCheckText(detail).split(",")[0] || TEST_REASONS[why]) :
          why === 22 && code === 10 ? "SCP 5A modes need an observed 5A cable" : TEST_REASONS[why];
      }
      return row;
  }

  // 0x0B req [3]: the charger-test screens as data (remote_proto.cpp encode_charger_test_view): 30 fixed bytes, then the
  // footer's words (at most 27 characters).
  var CT_TOPOLOGIES = ["unknown", "none", "cable", "direct"];
  function decodeChargerTestView(p) {
    if (p.length < 30 || p.length > 57) throw new FrameError("invalid charger-test view length");
    var v = dv(p), flags = v.getUint16(3, true), refusal = p[20], topology = p[27];
    if (p[0] >= TEST_STAGES.length || refusal >= TEST_REASONS.length || topology >= CT_TOPOLOGIES.length)
      throw new FrameError("invalid charger-test view");
    var message = "";
    for (var i = 30; i < p.length; i++) {
      if (p[i] < 0x20 || p[i] > 0x7E) throw new FrameError("charger-test view message is not text");
      message += String.fromCharCode(p[i]);
    }
    function f(bit) { return !!((flags >> bit) & 1); }
    return { stage: TEST_STAGES[p[0]], cursor: p[1], rows: p[2], on_screen: f(0),
             confirming: f(1), confirm_left_ms: v.getUint16(5, true), confirm_reattach: f(2),
             wait: { elapsed_ms: v.getUint16(7, true), total_ms: v.getUint16(9, true), retry: f(11), paused: f(10) },
             run_elapsed_s: v.getUint16(11, true), card_no: v.getUint16(13, true), delta_n: p[15], delta_runs: v.getUint16(16, true),
             preview: { runnable: p[18], skipped: p[19], refusal: TEST_REASONS[refusal], refusal_mv: v.getUint16(21, true) },
             sweep_points: { pps: v.getUint16(23, true), avs: v.getUint16(25, true) },
             guard: { topology: CT_TOPOLOGIES[topology], run_guard: p[28] },
             resume: { pending: f(4), auto: f(5), gate_ready: f(6), held: f(7), behind_cable: f(8), rd: f(9) },
             self_supplied: f(3), armed_is_pick: f(12), cable_armed: f(14), legacy_units: f(15),
             rmdo: f(13) ? (p[29] >> 4) + "." + (p[29] & 15) : null, message: message };
  }

  // 0x0B req [10]: what the Running header names right now (remote_proto.cpp encode_charger_test_now): interlude, what, pos, mv(2),
  // then the name (at most 13 characters). Inside an interlude `current` is the next unit's row; this is the screen's own point.
  // A sweep row in flight (interlude row, mv > 0): pos = the Running view's "Sweep n%", mv = the setpoint out; older firmware sends 0.
  var CT_NOW_REQ = 10, CT_NOW_FIXED = 5, CT_NOW_NAME = 13;
  var CT_INTERLUDES = ["row", "probe", "ceiling", "spec"];
  var CT_SPEC_WHATS = ["none", "fixed", "pps", "avs", "hard-reset"];
  function decodeChargerTestNow(p) {
    if (p.length < CT_NOW_FIXED || p.length > CT_NOW_FIXED + CT_NOW_NAME) throw new FrameError("invalid charger-test now length");
    if (p[0] >= CT_INTERLUDES.length || p[1] >= CT_SPEC_WHATS.length) throw new FrameError("invalid charger-test now");
    var name = "";
    for (var i = CT_NOW_FIXED; i < p.length; i++) {
      if (p[i] < 0x20 || p[i] > 0x7E) throw new FrameError("charger-test now name is not text");
      name += String.fromCharCode(p[i]);
    }
    var mv = dv(p).getUint16(3, true);
    return { interlude: CT_INTERLUDES[p[0]], name: name || null,
             spec_point: p[0] === 3 ? { what: CT_SPEC_WHATS[p[1]], pos: p[2], mv: mv } : null,
             sweep: p[0] === 0 && mv ? { pct: p[2], set_mv: mv } : null };
  }

  // 24 bytes: the power block. 38: + analog front end. 40: + MCU temperature. 49: + link flags and
  // ages (k2/pd-read). Older firmware sends the shorter forms, so every extension is optional.
  function decodeState(p) {
    need(p, 24, "state");
    var v = dv(p);
    var st = { page: p[0], page_name: pageName(p[0]), active_cc: p[1], spec_rev: name(SPEC_REVS, p[2]),
               num_pdos: p[3], pd_valid: !!p[4], chip: name(CHIPS, p[5]), pm_online: !!p[6], log_on: !!p[7],
               vbus_mv: v.getInt32(8, true), current_ma: v.getInt32(12, true), power_mw: v.getInt32(16, true),
               energy_mwh: v.getInt32(20, true), direction: directionOf(v.getInt32(12, true)),
               adc_valid: false, temp_valid: false, temp_calibrated: false, mcu_valid: false, link: null };
    if (p.length >= 38) {
      var f = p[37];
      st.dp_mv = v.getUint16(24, true); st.dm_mv = v.getUint16(26, true);
      st.cc1_mv = v.getUint16(28, true); st.cc2_mv = v.getUint16(30, true); st.aux_mv = v.getUint16(32, true);
      st.temp_c = v.getInt16(34, true) / 10;
      st.fc_code = p[36]; st.fc = name(FC_NAMES, p[36]);
      st.adc_valid = !!(f & 1); st.temp_valid = !!(f & 2); st.temp_calibrated = !!(f & 4); st.mcu_valid = p.length >= 40 && !!(f & 8);
      st.mcu_hot = !!(f & 16); st.mcu_temp_injected = !!(f & 32);   // the "K2 is hot" warning, on a lab reading
      st.over_6a = !!(f & 64); st.over_10a = !!(f & 128);   // the current warnings: above 6 A for 2 minutes, above 10 A for 5 s
    }
    if (p.length >= 40) st.mcu_temp_c = v.getInt16(38, true) / 10;
    if (p.length >= 49) {
      var lf = p[40];
      st.link = { stale: !!(lf & 1), waiting: !!(lf & 2), inline: !!(lf & 4), cable_stale: !!(lf & 8),
                  cable_scanned: !!(lf & 16), age_s: v.getUint32(41, true), cable_age_s: v.getUint32(45, true) };
    }
    // 57 bytes: the charger survey after the reset flags and inline cause ("Reading charger n/m"); null on older firmware
    st.survey = p.length >= 57 ? { running: !!(p[54] & 1), due: !!(p[54] & 2), resolved: p[55], planned: p[56] } : null;
    st.cable_kept_3a = p.length >= 57 && !!(p[54] & 4);   // asked as a 5 A cable, the charger kept 3 A on this attach
    return st;
  }

  // GET_STATE [1], 33 bytes (src/core/remote_proto.cpp encode_session): energy, protocol, busy, topology, navigation.
  // The enums follow include/k2/ui/ui_types.hpp, home_model.hpp, ra_guard.hpp, pd_verdict.hpp; same names as tools/k2_remote.py.
  var SESSION_LEN = 31, SESSION_PC_LEN = 32, SESSION_RING_LEN = 33;   // 31: a build before the PC-link byte, 32: before the ring overlay
  var RING_PAGES = ["home", "numbers", "graph", "link", "tools", "log", "k2"];   // ring::Pos: the wire numbers, not the walk order
  var PC_LINKS = ["none", "power", "host", "shell"];
  var SESSION_PROTO_KINDS = ["none", "pd-fixed", "pd-epr", "pps", "avs", "qc2", "qc3", "fcp", "scp", "ufcs", "svooc",
                             "typec", "dcp", "unknown", "detecting"];
  var SESSION_BUSY = ["none", "test-running", "fc-release", "qc-trigger", "pd-hold", "epr", "pd-request", "em-scan", "identify", "twin-run", "pd-stress", "loop-probe", "pd-spec"];
  var SESSION_TOPOLOGY = ["unknown", "no-source", "cable-single-cc", "direct-receptacle"];
  var SESSION_WAIT_KIND = ["unknown", "no-source", "charger-waiting", "dual-role-port"];
  var SESSION_PD_NONE_WHY = ["none", "sink-silent-source-offered", "source-never-offered"];
  var SESSION_TABS = ["source", "cable", "sink"];
  var SESSION_HOME_WINDOWS = ["10s", "60s", "10m"];
  var SESSION_FLAGS = ["hold_card", "rotation_notice", "em_scanning", "em_listening", "em_quiet", "id_no_device", "ring_view"];
  function decodeSession(p) {
    need(p, SESSION_LEN, "state session");
    var v = dv(p), stack = [], i, flags = {};
    for (i = 0; i < Math.min(p[22], 3); i++) stack.push(name(MENUS, p[23 + i]));
    var sub = p[26], onConn = stack.length > 0 && stack[stack.length - 1] === "connection";
    for (i = 0; i < SESSION_FLAGS.length; i++) flags[SESSION_FLAGS[i]] = !!(p[30] >> i & 1);
    var cc = v.getUint16(20, true);
    return { mah: v.getInt32(0, true), elapsed_s: v.getUint32(4, true),
             proto: { kind: name(SESSION_PROTO_KINDS, p[8]), limit_ma: v.getUint16(9, true), max_mv: v.getUint16(11, true) },
             typec_ma: v.getUint16(13, true), busy: name(SESSION_BUSY, p[15]), fc_release: !!p[16],
             topology: name(SESSION_TOPOLOGY, p[17]), wait_kind: name(SESSION_WAIT_KIND, p[18]),
             pd_none_why: name(SESSION_PD_NONE_WHY, p[19]), open_cc_mv: cc === 0xFFFF ? null : cc,
             ui: { stack: stack, tab: onConn && (sub & 3) < 3 ? SESSION_TABS[sub & 3] : null, popup: !!(sub & 4), details: !!(sub & 8),
                   sel: p[27] === 0xFF ? null : p[27], count: p[28] },
             home_window: name(SESSION_HOME_WINDOWS, p[29]), flags: flags,
             pc_link: p.length >= SESSION_PC_LEN ? name(PC_LINKS, p[31]) : "none",
             // the page the ring overlay names (plus / minus in the ring view), null without one
             ring_target: p.length >= SESSION_RING_LEN && p[32] ? name(RING_PAGES, p[32] - 1) : null };
  }

  // GET_STATE [2], 26 bytes (encode_diag): the Diag page counters. poll_gap_max_ms is the longest main-loop gap since the last
  // [USB] heartbeat line, as the page shows it.
  // From 47 bytes: the FUSB302 error counts, the VCONN trips (pd::VconnFault) and the FUSB bus errors after the loop block;
  // from 48 the FUSB bus timing (0 unchecked, 1 fast, 2 slow).
  var VCONN_FAULTS = ["none", "overcurrent", "overtemp"];
  var I2C_SPEEDS = ["unchecked", "fast", "slow"];
  function decodeDiag(p) {
    need(p, 26, "state diag");
    var v = dv(p);
    var out = { fusb_id: p[0], pd_rx: v.getUint32(1, true), usb_resets: v.getUint32(5, true), usb_isrs: v.getUint32(9, true),
                log_sent: v.getUint32(13, true), log_dropped: v.getUint32(17, true), poll_gap_max_ms: v.getUint32(21, true),
                usb_configured: !!p[25] };
    if (p.length > 29) {
      need(p, 47, "state diag FUSB302 block");
      out.pd_errors = { collisions: v.getUint16(29, true), alerts: v.getUint16(31, true), rx_full: v.getUint16(33, true),
                        retry_fail: v.getUint16(35, true), tx_timeout: v.getUint16(37, true), vconn_ocp: p[39], vconn_ovrtemp: p[40] };
      out.vconn_fault = name(VCONN_FAULTS, p[41]);
      out.cable_read_fault = name(VCONN_FAULTS, p[42]);
      out.i2c = { nacks: v.getUint16(43, true), stretch_timeouts: v.getUint16(45, true) };
      if (p.length >= 48) out.i2c.speed = name(I2C_SPEEDS, p[47]);
      if (p.length >= 50) out.i2c.nack_fail = v.getUint16(48, true);
      if (p.length >= 52) out.i2c_ina = { nacks: v.getUint16(50, true) };
    }
    return out;
  }

  // GET_STATE [3], 57 bytes (encode_keys): what the four buttons do on the page on screen. Per button the short- and long-press
  // word (ASCII, NUL padded, '' = nothing) and dim; hidden = the page covers the strip. The page's labels, not the drawn text.
  var KEYS_BUTTONS = ["back", "minus", "ok", "plus"];
  function decodeKeys(p) {
    need(p, 57, "state keys");
    function word(o) {
      var s = "", i;
      for (i = o; i < o + 7 && p[i] !== 0; i++) s += String.fromCharCode(p[i]);
      return s;
    }
    var out = {}, i;
    for (i = 0; i < 4; i++) out[KEYS_BUTTONS[i]] = { short: word(1 + 14 * i), long: word(8 + 14 * i), dim: !!((p[0] >> i) & 1) };
    out.hidden = !!((p[0] >> 4) & 1);
    return out;
  }

  // The cable in a WITRN CT003 four-wire load, from decodeState() readings: the rules of include/k2/pd/cable_kelvin.hpp and
  // tools/cable_r.py. The state's current is a 2.5 s mean, so a value needs steady samples over 0.6 s. `m` starts as {}; after a
  // sample m.value is { total, vbus, gnd } in mOhm (legs null without a clear tap) or null, and m.live says whether it is current.
  function cableKelvin(m, st, now) {
    var i = st ? Math.abs(st.current_ma) : 0, top = st ? (st.vbus_mv - st.dp_mv) * 10 : 0, f = m.win && m.win[0];
    var kit = !!st && st.pm_online && st.adc_valid && !st.pd_valid && st.vbus_mv >= 4500 && st.vbus_mv <= 5500 && i >= 450 && i <= 1300 &&
      st.dm_mv >= 0 && st.dm_mv <= 100 && st.dp_mv - st.dm_mv >= 10 && st.dp_mv < 3000 && !(st.dp_mv >= 450 && st.dp_mv <= 750) &&
      top >= 46 * i && top <= 53 * i;
    if (!kit || (f && (Math.abs(i - f.i) * 50 > f.i || Math.abs(st.dp_mv - f.dp) * 50 > f.dp + 400))) { m.win = null; m.live = false; }
    if (m.value && !m.live && now - m.seen >= 8000) m.value = null;
    if (!kit) return m;
    if (m.live) m.seen = now;
    m.win = m.win || [];
    m.win.push({ t: now, i: i, dp: st.dp_mv, drop: st.dp_mv - st.dm_mv, cc: [st.cc1_mv - st.dm_mv, st.cc2_mv - st.dm_mv] });
    if (m.win.length < 3 || now - m.win[0].t < 600) return m;
    var sum = function (get) { return m.win.reduce(function (a, s) { return a + get(s); }, 0); };
    var ma = sum(function (s) { return s.i; }), drop = sum(function (s) { return s.drop; }), mohm = function (mv) { return Math.round(mv * 1000 / ma); };
    var taps = [0, 1].map(function (c) { return sum(function (s) { return s.cc[c]; }); }).filter(function (cc) { return cc * 5 >= drop && cc * 5 <= drop * 4; });
    var gnd = taps.length === 1 ? mohm(taps[0]) : null, total = mohm(drop);
    m.value = { total: total, vbus: gnd === null ? null : total - gnd, gnd: gnd };
    m.live = true; m.seen = now; m.win = null;
    return m;
  }

  function decodeAdcRaw(p) {
    need(p, 35, "adc raw");
    var v = dv(p), channels = {}, scan = {}, i;
    for (i = 0; i < ADC_CHANNELS.length; i++) channels[ADC_CHANNELS[i]] = v.getUint16(1 + 2 * i, true);
    for (i = 0; i < ADC_SCAN.length; i++) scan[ADC_SCAN[i]] = v.getUint16(21 + 2 * i, true);
    return { ok: !!p[0], channels: channels, scan: scan };
  }

  function decodeRippleInfo(p) {
    need(p, 13, "ripple");
    var v = dv(p);
    return { code: p[0], period_ns: v.getUint32(1, true), count: v.getUint16(5, true), min: v.getUint16(7, true),
             max: v.getUint16(9, true), mean: v.getUint16(11, true) };
  }

  // GET_IDENTITY (k2/pd-read): flags(1) valid(1) vid(2) pid(2) bcd(2) num_svids(1) svids(2 each) "vendor\0model"
  var VENDOR_LOGINS = ["", "running", "ok", "rating only, no key in this build", "no answer", "refused", "wrong answer", "link reset", "stopped", "not asked, the K2 runs on this charger", "not asked, it dropped the link on this before"];   // pd::vauth::End, flags bits 4..7
  function decodeIdentity(p) {
    need(p, 10, "identity");
    var v = dv(p), n = p[8];
    need(p, 9 + 2 * n, "identity svids");
    var svids = [], i;
    for (i = 0; i < n; i++) svids.push(v.getUint16(9 + 2 * i, true));
    var rest = p.subarray(9 + 2 * n), nul = rest.indexOf(0);
    return { login: VENDOR_LOGINS[p[0] >> 4] || "", valid: !!p[1], epr: !!(p[0] & 1), epr_partial: !!(p[0] & 2), cuktech: !!(p[0] & 4), xiaomi: !!(p[0] & 8),
             vid: v.getUint16(2, true), pid: v.getUint16(4, true), bcd: v.getUint16(6, true), svids: svids,
             vendor: cstr(nul < 0 ? rest : rest.subarray(0, nul)), model: nul < 0 ? "" : cstr(rest.subarray(nul + 1)) };
  }

  // ---- What the charger answered: PD (pd::SourceReadout, PD_REREAD op 9) and UFCS (ufcs::Answers, UFCS op 7) ----------------------
  // The rules and keys of tools/source_info.py and k2_remote.py decode_ufcs_info; tests/fixtures/charger_answers.txt holds the vectors
  // all pass. null = the charger did not say (a zero temperature byte, a short block), never a value.
  var REREAD_ANSWERS = 9, REREAD_EVERY = 10, REREAD_MASK = 15, REREAD_FOLLOW_MS = 14000, UFCS_INFO = 7;
  var ASKED = ["not asked", "no answer", "not supported", "rejected"];   // pd::Asked
  var ALERTS = [[2, "battery status"], [4, "over current"], [8, "over temperature"], [16, "operating condition"], [32, "input change"], [64, "over voltage"], [128, "extended"]];
  var SRC_LIMITS = [[2, "cable current"], [4, "other ports"], [8, "external power"], [16, "event flags"], [32, "temperature"]];
  var SRC_EVENTS = [[2, "over current"], [4, "over temperature"], [8, "over voltage"], [16, "current limit mode"]];
  function le16(d, at) { return d[at] | d[at + 1] << 8; }
  function be16(d, at) { return d[at] << 8 | d[at + 1]; }
  function hexText(d) { return Array.prototype.map.call(d, function (x) { return (x + 256).toString(16).slice(1); }).join(""); }
  function bitWords(v, table) { return table.filter(function (r) { return v & r[0]; }).map(function (r) { return r[1]; }); }
  function whOf(v) { return v === 0xFFFF ? null : v / 10; }   // 0.1 Wh steps
  function codeText(d) { return Array.prototype.map.call(d, function (c) { return c >= 0x20 && c < 0x7F ? String.fromCharCode(c) : "?"; }).join(""); }
  // pd::AskQ / pd::kAskSlots: name, offset, room, decoder
  var ASK_SLOTS = [
    ["source_info", 0, 8, function (d) {   // without the second data object the DPS flag and the guaranteed power are unknown, not "no"
      if (d.length < 4) return {};
      var o = { max_w: d[2], present_w: d[1], reported_w: d[0], port: d[3] & 128 ? "guaranteed" : "managed", dps: null, max_pdp_w: null, guaranteed_w: null };
      if (d.length >= 8) { var w = dv(d).getUint32(4, true); o.dps = !!(w >>> 30 & 1); o.max_pdp_w = (w >>> 9 & 0x1FF) / 2; o.guaranteed_w = (w & 0x1FF) / 2; }
      return o;
    }],
    ["status", 8, 7, function (d) {
      if (d.length < 5) return {};
      return { temp_c: d[0] || null, supply: ["internal", "external DC", null, "external AC"][d[1] >> 1 & 3], on_battery: !!(d[1] & 8), internal_non_battery: !!(d[1] & 16),
               batteries_in_use: d[1] & 8 ? d[2] : 0, events: bitWords(d[3], SRC_EVENTS), temperature: [null, "normal", "warning", "over temperature"][d[4] >> 1 & 3],
               limited_by: d.length > 5 ? bitWords(d[5], SRC_LIMITS) : null,
               power_state: d.length > 6 ? [null, "S0", "modern standby", "S3", "S4", "S5", "G3", null][d[6] & 7] : null };
    }],
    ["battery_cap", 15, 9, function (d) {
      return d.length < 9 ? {} : { vid: le16(d, 0), pid: le16(d, 2), design_wh: whOf(le16(d, 4)), last_full_wh: whOf(le16(d, 6)), invalid_ref: !!(d[8] & 1) };
    }],
    ["battery_status", 24, 4, function (d) {
      if (d.length < 4) return {};
      var here = !!(d[1] & 2);
      return { invalid_ref: !!(d[1] & 1), present: here, state: here ? ["charging", "discharging", "idle", null][d[1] >> 2 & 3] : null, charge_wh: whOf(le16(d, 2)) };
    }],
    ["country_codes", 28, 26, function (d) {
      var n = d.length >= 2 ? Math.min(d[0], 12, d.length - 2 >> 1) : 0, codes = [];
      for (var i = 0; i < n; i++) codes.push(codeText(d.subarray(2 + 2 * i, 4 + 2 * i)));
      return { codes: codes };
    }],
    ["country_info", 54, 16, function (d) {   // the first 12 bytes of up to 22: cut = the kept room is full, so there may be more
      return d.length < 4 ? {} : { code: codeText(d.subarray(0, 2)), data: hexText(d.subarray(4)), cut: d.length === 16 };
    }]
  ];
  var READOUT_LEN = 2 * ASK_SLOTS.length + 2 + 70;
  function decodeSourceInfo(p) {
    need(p, READOUT_LEN, "source info");
    var n = ASK_SLOTS.length, out = { alerts: p[2 * n + 1], last_alert: bitWords(p[2 * n], ALERTS), questions: {} };
    ASK_SLOTS.forEach(function (s, i) {
      var at = 2 * n + 2 + s[1], d = p.slice(at, at + Math.min(p[n + i], s[2]));
      out.questions[s[0]] = d.length ? Object.assign({ result: "answered", raw: hexText(d) }, s[3](d)) : { result: ASKED[p[i]] || "?" + p[i] };
    });
    return out;
  }
  var UFCS_ASKS = ["source_info", "device_info", "cable_info", "error_info", "config_watchdog", "verify_request"];
  var UFCS_ANSWERS = ["not-asked", "pending", "answered", "refused", "no-answer", "accepted", "cut"];
  var UFCS_REFUSE = ["reserved", "not recognised", "not supported", "busy", "out of range", "other"];
  var UFCS_SLOTS = [[0, 8], [8, 8], [16, 10], [26, 4], [30, 0], [30, 0]];   // offset and size of each payload; 0: none kept
  var UFCS_FAULTS = ["OVP (2022)", "UVP (2022)", "OCP (2022)", "SCP (2022)", "port OTP (2022)", "internal or battery OTP (2022)", "CC OVP", "D- OVP", "D+ OVP",
    "input OVP (2022)", "input UVP (2022)", "leakage over 300 mA (2022)", "input power lost (2022)", "CRC output shutoff (2022)", "watchdog overflow (2022)"];
  function ufcsFields(what, b) {   // {} when the length has no layout
    var temp = function (v) { return v ? v - 50 : null; };
    if (what === "source_info" && b.length === 8)
      return { output_mv: be16(b, 4) * 10, output_ma: be16(b, 6) * 10, internal_temp_c: temp(b[2]), port_temp_c: temp(b[3]), sink_info_period_ms: (b[1] & 15) * 100 };
    if (what === "device_info" && b.length === 8) return { vendor_id: be16(b, 0), vendor_defined_id: be16(b, 2), hw_version: be16(b, 4), sw_version: be16(b, 6) };
    if (what === "cable_info" && b.length === 10)
      return { vendor_id: be16(b, 0), vendor_defined_id: be16(b, 2), impedance_mohm: be16(b, 4), max_mv: be16(b, 6) * 10, max_ma: be16(b, 8) * 10 };
    if (what === "cable_info" && b.length === 8) return { impedance_mohm: be16(b, 4), max_mv: b[6] * 1000, max_ma: b[7] * 1000 };   // the 2022 layout
    if (what === "error_info" && b.length === 4) {
      var bits = dv(b).getUint32(0, false), f = [];
      for (var i = 0; i < 32; i++) if (bits >>> i & 1) f.push(UFCS_FAULTS[i] || "reserved bit " + i);
      return { bits: bits, faults: f };
    }
    return {};
  }
  function decodeUfcsInfo(p) {
    var n = UFCS_ASKS.length;
    need(p, 1 + 3 * n + 30, "ufcs info");
    var live = p[0] === 1, out = { live: live };
    if (p[0] === 2) out.other_charger = true;   // the last session was with another charger: the K2 sends nothing of it
    UFCS_ASKS.forEach(function (what, i) {
      var st = name(UFCS_ANSWERS, p[1 + i]), q = { status: st === "pending" && !live ? "cut" : st }, code = p[1 + n + i], at = 1 + 3 * n + UFCS_SLOTS[i][0], size = UFCS_SLOTS[i][1];
      if (st === "refused") { q.reason_code = code; q.reason = UFCS_REFUSE[code] || "reserved"; }
      if (st === "answered" && size) {
        var raw = p.slice(at, at + Math.min(p[1 + 2 * n + i], size));
        q.raw = hexText(raw);
        Object.assign(q, ufcsFields(what, raw));
      }
      out[what] = q;
    });
    return out;
  }
  // The K2's log lines that come with a new answer (41: a fast-charge session begins or ends; tools/logdb.json, append-only ids;
  // test_charger_answers.mjs checks their texts): the page reads the answers when one goes by instead of polling them. "pd", "ufcs" or "".
  var ANSWER_LOGS = { pd: [66, 1182, 1183, 1184, 1185, 1186, 1187, 1188, 1189], ufcs: [41, 1190, 1191, 1192, 1193, 1194, 1195, 1196, 1198, 1199, 1202] };
  function answerLog(line) {
    var m = /^msg#(\d+)\b/.exec(line), id = m ? Number(m[1]) : 0;
    return ANSWER_LOGS.pd.indexOf(id) >= 0 ? "pd" : ANSWER_LOGS.ufcs.indexOf(id) >= 0 ? "ufcs" : "";
  }

  // ---- USB_LINK (0x46): the classified link and, on request byte 1, the mode and product VDOs. Mirrors k2_remote.py. ----
  var USB_FAMILIES = ["unknown", "low-speed", "full-speed", "usb2", "usb3.2", "usb4", "usb4v2"];
  var USB_SEEN = ["none", "listed", "nak", "busy", "no reply", "read", "entered"];   // usblink::AltSeen
  var DP_ROLES = ["no DP role", "sink", "source", "source and sink"];
  function hex32(v) { return "0x" + (v >>> 0).toString(16).toUpperCase().padStart(8, "0"); }
  function bitNames(v, names) { return names.filter(function (n, i) { return (v >>> i) & 1; }); }
  function decodeUsbLink(p) {
    need(p, 9, "usb link");
    return { family: USB_FAMILIES[p[0]] || String(p[0]), tbt: [null, "TBT3", "TBT4", "TBT5"][p[1]] || null,
             confidence: ["none", "hint", "advertised", "negotiated"][p[2]] || String(p[2]),
             cable_limited: !!(p[4] & 1), mbps: dv(p).getUint32(5, true), text: new TextDecoder("utf-8").decode(p.subarray(9)) };
  }
  function decodeTbtDeviceMode(v) {
    return { raw: hex32(v), adapter: (v >>> 16) & 1 ? "TBT3" : "legacy", intel_specific: !!((v >>> 26) & 1),
             vendor_b0: !!((v >>> 30) & 1), vendor_b1: !!((v >>> 31) & 1) };
  }
  function decodeDpCaps(v) {   // a plug's two pin fields swap meaning
    var role = v & 3, receptacle = !!((v >>> 6) & 1), rate = (v >>> 2) & 15, s = "";
    var pins = (role === 1 || role === 2 ? v >>> ((role === 2) === receptacle ? 8 : 16) : (v >>> 8) | (v >>> 16)) & 63;
    for (var i = 0; i < 6; i++) if ((pins >> i) & 1) s += String.fromCharCode(65 + i);
    return { raw: hex32(v), role: DP_ROLES[role], pins: s, receptacle: receptacle,
             signalling: rate === 2 && ((v >>> 26) & 1) ? "UHBR13.5" : ({ 1: "HBR3", 2: "UHBR10", 3: "UHBR20" }[rate] || "") };
  }
  function decodeUsbDetail(p) {
    need(p, 24, "usb link detail");
    var v = dv(p), w = [0, 1, 2, 3, 4].map(function (i) { return v.getUint32(4 + 4 * i, true); }), cable = p[2], code = cable >> 2;
    var cableTbt = w[2], gbps = cableTbt ? ({ 2: 20, 3: 40 }[(cableTbt >>> 16) & 7] || 0) : !(cable & 1) || code < 2 ? 0 : code === 2 ? 20 : 40;
    return {
      tbt_seen: USB_SEEN[p[0]] || String(p[0]), dp_seen: USB_SEEN[p[1]] || String(p[1]), tbt_listed: !!(p[3] & 1), dp_listed: !!(p[3] & 2),
      cable: cable & 1 ? { active: !!(cable & 2), speed_code: code } : null, cable_tbt_gbps: gbps,
      tbt_mode: w[0] ? decodeTbtDeviceMode(w[0]) : null, dp_mode: w[1] ? decodeDpCaps(w[1]) : null,
      cable_tbt_mode: cableTbt ? Object.assign({ raw: hex32(cableTbt) }, decodeTbtMode(cableTbt)) : null,
      ufp_vdo: w[3] ? { raw: hex32(w[3]), device: bitNames((w[3] >>> 24) & 15, ["USB2", "billboard", "USB3", "USB4"]),
                        alt_modes: bitNames((w[3] >>> 3) & 7, ["TBT3", "reconfigure", "non-reconfigure"]), speed_code: w[3] & 7 } : null,
      dfp_vdo: w[4] ? { raw: hex32(w[4]), host: bitNames((w[4] >>> 24) & 7, ["USB2", "USB3", "USB4"]) } : null
    };
  }
  // One verdict per link: what the partner declares and how sure, then what the cable allows.
  function usbVerdict(summary, d) {
    var out = {}, seen = d.tbt_seen, m = d.dp_mode;
    var unread = { listed: " listed", nak: " listed, Discover Modes NAK", busy: " listed, Discover Modes BUSY",
                   "no reply": " listed, no reply to Discover Modes" };
    if (seen !== "none") {
      var cls = { TBT4: "TB4 class (inferred)", TBT5: "TB5 class (inferred)" }[summary.tbt];
      out.partner_tbt = seen in unread ? "Thunderbolt" + unread[seen] :
        seen === "read" ? "Thunderbolt 3, mode read" : (cls || "Thunderbolt 3") + ", entered on the wire";
    }
    seen = d.dp_seen;
    if (seen !== "none") {
      var what = "DisplayPort" + (m && m.role !== "no DP role" ? " " + m.role + ", pins " + (m.pins || "none") : "");
      out.partner_dp = seen in unread ? "DisplayPort" + unread[seen] : seen === "read" ? what + ", mode read" : "DisplayPort, entered on the wire";
    }
    if (d.tbt_seen !== "none")
      out.cable_allows = !d.cable ? "not read" : d.cable_tbt_gbps ? "Thunderbolt 3 at " + d.cable_tbt_gbps + "G" : "Thunderbolt speed not stated";
    return out;
  }

  // The answered tail (4 bytes at `at`, absent on older firmware): which scan orientation and query combination the
  // cable answered. Every field null when absent or when nothing answered. Mirrors decode_answered in k2_remote.py.
  function decodeAnswered(p, at) {
    var none = { orientation: null, header_rev: null, svdm: null, attempt: null };
    if (p.length < at + 4 || (p[at] !== 1 && p[at] !== 2)) return none;
    return { orientation: p[at] === 1 ? "A" : "B", header_rev: { 1: "PD 2.0", 2: "PD 3.x" }[p[at + 1]] || null,
             svdm: { 1: "1.0", 2: "2.0" }[p[at + 2]] || null, attempt: p[at + 3] || null };
  }

  // The read tail (2 bytes at `at`, absent on older firmware): [read mode (0 none, 1 cable alone, 2 source attached with
  // the K2's Rd kept), query variants the chip acknowledged]. Mirrors decode_read in k2_remote.py: every field null when
  // absent, `attached` null too when no read ran.
  function decodeRead(p, at) {
    if (p.length < at + 2) return { read_mode: null, attached: null, acks: null };
    var m = p[at];
    return { read_mode: ["none", "alone", "attached"][m] || String(m), attached: m === 1 || m === 2 ? m === 2 : null, acks: p[at + 1] };
  }

  // The pull-down verdict (1 byte at `at`, absent on older firmware): what the Ra probe made of a chip's pull-down after a
  // cable-alone read that found nothing. Mirrors decode_pull_down in k2_remote.py: null when absent, an unknown code kept
  // as its number.
  var PULL_DOWNS = ["not-probed", "none", "cc1", "cc2", "unclear"];
  function decodePullDown(p, at) {
    return p.length < at + 1 ? null : (PULL_DOWNS[p[at]] || String(p[at]));
  }

  // GET_EMARKER part 2 (k2/pd-read): cable VDO detail. The firmware sends numbers, they are named here.
  function decodeEmarkerDetail(p) {
    need(p, 10, "emarker detail");
    var f = p[5];
    var ans = decodeAnswered(p, 10), rd = decodeRead(p, 14);
    return { pull_down: decodePullDown(p, 16), read_mode: rd.read_mode, attached: rd.attached, acks: rd.acks, orientation: ans.orientation, header_rev: ans.header_rev, svdm: ans.svdm, attempt: ans.attempt, sop: ["none", "SOP'", "SOP''"][p[0]] || "none", pd_rev: { 1: "2.0", 2: "3.x" }[p[1]] || null,
             vdo_version: p[2], latency_code: p[3], latency: LATENCY[p[3]] || "code " + p[3],
             termination: TERMINATION[p[4] & 3],
             type_c_plug: !!(f & 1), vconn_required: !!(f & 2), epr_cable: !!(f & 4), vdo2_valid: !!(f & 8),
             usb4: !!(f & 16), usb_gen2: !!(f & 32), optical: !!(f & 64), thunderbolt: !!(f & 128),
             max_temp_c: p[6], shutdown_temp_c: p[7], u3_power: p[8], usb_lanes: p[9] };
  }

  // GET_EMARKER parts 3 and 4 (the full cable read). Mirrors decode_cable_full in k2_remote.py: the firmware sends numbers, the
  // TBT3 / DP mode words are decoded here and every other SVID keeps its raw mode word.
  var TBT_SPEED = { 1: "USB3", 2: "10G", 3: "10/20G" }, DP_CABLE = ["passive", "retimer", "redriver", "optical"];
  var U3_POWER = [">10mW", "5-10mW", "1-5mW", "0.5-1mW", "0.2-0.5mW", "50-200uW", "<50uW"];
  function decodeActiveExtra(vdo2, v13) {
    var u3 = (vdo2 >>> 12) & 7;
    return { u3_power_text: u3 < 7 ? U3_POWER[u3] : "?", u3_via_u3s: !!((vdo2 >>> 11) & 1), optical: v13 && !!((vdo2 >>> 10) & 1),
             retimer: v13 && !!((vdo2 >>> 9) & 1), usb2: !((vdo2 >>> 5) & 1), usb32: !((vdo2 >>> 4) & 1),
             hub_hops: (vdo2 >>> 6) & 3, asym: !!((vdo2 >>> 1) & 1) };
  }
  function decodeTbtMode(v) {
    return { tbt_mode: !!(v & 1), speed: TBT_SPEED[(v >>> 16) & 7] || "?", rounded: !!((v >>> 19) & 1), optical: !!((v >>> 21) & 1),
             retimer: !!((v >>> 22) & 1), uni_training: !!((v >>> 23) & 1), active: !!((v >>> 25) & 1) };
  }
  function decodeDpMode(v) {
    var rate = (v >>> 2) & 15, pins = ((v >>> 8) | (v >>> 16)) & 63, s = "";
    for (var i = 0; i < 6; i++) if ((pins >> i) & 1) s += String.fromCharCode(65 + i);
    return { rate: { 1: "HBR3", 2: ((v >>> 26) & 1) ? "UHBR13.5" : "UHBR10", 3: "UHBR20" }[rate] || "", cable: DP_CABLE[(v >>> 28) & 3], pins: s };
  }
  function decodePlug(p, o) {
    need(p, o + 3, "cable plug");
    var n = p[o + 1], v = dv(p);
    need(p, o + 3 + 6 * n, "cable plug svids");
    var svids = [];
    for (var i = 0; i < n; i++) {
      var b = o + 3 + 6 * i, svid = v.getUint16(b, true), mode = v.getUint32(b + 2, true);
      var e = { svid: svid, name: svid === 0x8087 ? "tbt3" : svid === 0xFF01 ? "dp" : null, mode_answered: !!((p[o + 2] >> i) & 1), mode_vdo: mode };
      if (e.mode_answered && svid === 0x8087) e.tbt = decodeTbtMode(mode);
      else if (e.mode_answered && svid === 0xFF01) e.dp = decodeDpMode(mode);
      svids.push(e);
    }
    return { svids_ack: !!p[o], svids: svids, end: o + 3 + 6 * n };
  }
  function decodeCableFull(p3, p4) {
    need(p3, 4, "cable full");
    if (!p3[0]) return null;
    var s1 = decodePlug(p3, 1), out = { sop1: { svids_ack: s1.svids_ack, svids: s1.svids } };
    if (p4) {
      need(p4, 2, "cable full SOP''");
      var n = p4[1], v = dv(p4);
      need(p4, 2 + 4 * n, "cable full SOP'' identity");
      var s2 = decodePlug(p4, 2 + 4 * n), ids = [];
      for (var i = 0; i < n; i++) ids.push(v.getUint32(2 + 4 * i, true));
      out.sop2 = { id_ack: !!p4[0], id_vdos: ids, svids_ack: s2.svids_ack, svids: s2.svids };
    }
    return out;
  }

  // FC (k2/fc-trigger): state proto fail scan_flags scan_step target_mv(2) vbus_mv(2) n { proto outcome mv(2) } x n
  function decodeFc(p) {
    need(p, 10, "fc");
    var v = dv(p), n = p[9];
    need(p, 10 + 4 * n, "fc results");
    var results = [];
    for (var i = 0; i < n; i++)
      results.push({ proto: name(FC_PROTOS, p[10 + 4 * i]).toUpperCase(), outcome: name(FC_OUTCOMES, p[11 + 4 * i]),
                     mv: v.getUint16(12 + 4 * i, true) });
    // The K2 only detects the VOOC family (no voltage is asked of it): its "accepted" mv is the VBUS reading.
    results.forEach(function (x) { if (x.proto === "VOOC" && x.outcome === "accepted") x.outcome = "detected"; });
    return { state: name(FC_STATES, p[0]), proto: name(FC_PROTOS, p[1]).toUpperCase(), fail: name(FC_FAILS, p[2]),
             target_mv: v.getUint16(5, true), vbus_mv: v.getUint16(7, true),
             scan: { running: !!(p[3] & 1), done: !!(p[3] & 2), step: p[4], results: results } };
  }

  // FC op 4, the passive inline VOOC monitor (never drives D+/D-). Page 0 is the 57-byte summary, pages 1 and 2 the command rows
  // (8 each). Reply words are raw 10-bit values (0xFFFF = none), shown in hex; no word is turned into volts or amps.
  var VOOC_SUMMARY_BYTES = 57, VOOC_NO_REPLY = 0xFFFF;
  function voocWord(v) { return v === VOOC_NO_REPLY ? null : "0x" + v.toString(16).toUpperCase(); }
  function decodeVoocSummary(p) {
    need(p, VOOC_SUMMARY_BYTES, "vooc");
    var v = dv(p), f = p[0], u16 = function (o) { return v.getUint16(o, true); }, u32 = function (o) { return v.getUint32(o, true); };
    return { enabled: !!(f & 1), running: !!(f & 2), session_active: !!(f & 4), handshake: !!(f & 8), paused: !!(f & 16), stalled: !!(f & 32),
             sessions: u16(1), wakes: u16(3), partials: u16(5), edges: u32(7), frames: u32(11), pairs: u32(15),
             hs_pairs: p[19], ident: "0x" + p[20].toString(16).toUpperCase(), ident_reply: voocWord(u16(21)),
             r82: { last: voocWord(u16(23)), min: voocWord(u16(25)), max: voocWord(u16(27)), n: u16(29) },
             p82_us: { last: u32(31), mean: u32(35), n: u16(39) },
             ncmds: p[41], other: u16(42), storms: u16(44), retry_ms: u32(50),
             stall: { cmd: u16(55) ? "0x" + p[54].toString(16).toUpperCase() : null, silent: u16(55) } };
  }
  function decodeVoocRows(p) {
    need(p, 1, "vooc rows");
    var n = p[0], v;
    need(p, 1 + 5 * n, "vooc rows");
    v = dv(p);
    var rows = [];
    for (var i = 0; i < n; i++) rows.push({ cmd: "0x" + p[1 + 5 * i].toString(16).toUpperCase(), count: v.getUint16(2 + 5 * i, true), last: voocWord(v.getUint16(4 + 5 * i, true)) });
    return rows;
  }


  // Device statistics have no command: the firmware only prints them as log lines. Returns null for
  // any other line.
  function parseLogStats(line) {
    var m = /^\[USB\] gap=(\d+)ms isr=(\d+) rst=(\d+) sent=(\d+) drop=(\d+)/.exec(line);
    if (m) return { kind: "usb", gap_ms: +m[1], isr: +m[2], resets: +m[3], sent: +m[4], dropped: +m[5] };
    m = /^\[RST\] CTRLSTS=([0-9A-Fa-f]+)\s*(.*?)\s*$/.exec(line);
    if (m) return { kind: "rst", ctrlsts: parseInt(m[1], 16), flags: m[2] };
    m = /^\[SYS\] Heartbeat: up=(\d+)s presses=(\d+) page=(\d+)/.exec(line);
    if (m) return { kind: "heartbeat", up_s: +m[1], presses: +m[2], page: +m[3] };
    if (/^\[FAULT\]/.test(line)) return { kind: "fault", text: line.replace(/\s+$/, "") };
    return null;
  }

  function formatAgo(s) {
    if (s < 5) return "just now";
    if (s < 60) return s + " s ago";
    if (s < 3600) return Math.floor(s / 60) + " min ago";
    return Math.floor(s / 3600) + " h ago";
  }

  function formatUptime(ms) {
    var t = Math.floor(ms / 1000), d = Math.floor(t / 86400), h = Math.floor(t % 86400 / 3600),
        m = Math.floor(t % 3600 / 60), s = t % 60, z = function (n) { return (n < 10 ? "0" : "") + n; };
    if (d) return d + " d " + z(h) + " h " + z(m) + " min";
    if (h) return h + " h " + z(m) + " min " + z(s) + " s";
    if (m) return m + " min " + z(s) + " s";
    return s + " s";
  }

  // GET_PDOS: head, the PDO record when index < num_pdos, then (1.4 on) the tail: the Max PDP the PD Spec caps rules use (W), its source
  // (sce = Source_Capabilities_Extended, derived = the largest SPR fixed PDO), the SCEDB EPR PDP and the raw Source_Capabilities header.
  // Lengths 4 / 19 without the tail (older firmware: the tail keys are null), 9 / 24 with it.
  var PDP_SOURCES = ["none", "sce", "derived"];
  function decodePdo(p) {
    need(p, 4, "pdo");
    var head = { valid: !!p[0], spec_rev: name(SPEC_REVS, p[1]), num_pdos: p[2], index: p[3], pdp_w: null, pdp_src: null, epr_pdp_w: null, raw_header: null };
    var hasPdo = p[3] < p[2] && p.length >= 19, t = hasPdo ? 19 : 4;
    if (p.length >= t + 5) {
      head.pdp_w = p[t]; head.pdp_src = PDP_SOURCES[p[t + 1]] || String(p[t + 1]); head.epr_pdp_w = p[t + 2]; head.raw_header = p[t + 3] | (p[t + 4] << 8);
    }
    if (!hasPdo) return { head: head, pdo: null };
    var v = dv(p);
    return { head: head, pdo: { type: name(PDO_TYPES, p[4]), raw: v.getUint32(5, true), min_mv: v.getUint16(9, true),
             max_mv: v.getUint16(11, true), max_ma: v.getUint16(13, true), max_mw: v.getUint32(15, true) } };
  }
  function decodeRawPdo(raw) {
    var w = raw >>> 0, t = w >>> 30;
    if (!w) return null;
    if (t === 0) {
      var mv = ((w >>> 10) & 0x3FF) * 50, ma = (w & 0x3FF) * 10;
      return { type: "fixed", raw: w, min_mv: mv, max_mv: mv, max_ma: ma, max_mw: Math.round(mv * ma / 1000) };
    }
    if (t === 1) {
      var minv = ((w >>> 10) & 0x3FF) * 50, maxv = ((w >>> 20) & 0x3FF) * 50, mw = (w & 0x3FF) * 250;
      return { type: "battery", raw: w, min_mv: minv, max_mv: maxv, max_ma: 0, max_mw: mw };
    }
    if (t === 2) {
      var vmin = ((w >>> 10) & 0x3FF) * 50, vmax = ((w >>> 20) & 0x3FF) * 50, vma = (w & 0x3FF) * 10;
      return { type: "variable", raw: w, min_mv: vmin, max_mv: vmax, max_ma: vma, max_mw: Math.round(vmax * vma / 1000) };
    }
    var sub = (w >>> 28) & 3;
    if (sub === 0) {
      var pmin = ((w >>> 8) & 0xFF) * 100, pmax = ((w >>> 17) & 0xFF) * 100, pma = (w & 0x7F) * 50;
      return { type: "pps", raw: w, min_mv: pmin, max_mv: pmax, max_ma: pma, max_mw: Math.round(pmax * pma / 1000) };
    }
    if (sub === 1) {
      var emin = ((w >>> 8) & 0xFF) * 100, emax = ((w >>> 17) & 0x1FF) * 100, pdp = w & 0xFF;
      return { type: "avs", raw: w, min_mv: emin, max_mv: emax, max_ma: emax ? Math.round(pdp * 1e6 / emax) : 0, max_mw: pdp * 1000 };
    }
    if (sub === 2) {
      var a15 = ((w >>> 10) & 0x3FF) * 10, a20 = (w & 0x3FF) * 10;
      return { type: "avs", raw: w, min_mv: 9000, max_mv: 20000, max_ma: Math.max(a15, a20), max_mw: 20 * a20 };
    }
    return { type: "unknown", raw: w, min_mv: 0, max_mv: 0, max_ma: 0, max_mw: 0 };
  }
  function decodeEprInfo(p) {
    need(p, 4, "epr info");
    var n = p[3], v = dv(p), raw_pdos = [], pdos = [];
    need(p, 4 + n * 4, "epr info");
    for (var i = 0; i < n; i++) {
      var w = v.getUint32(4 + i * 4, true);
      raw_pdos.push(w);
      if (i >= 7 && w) {
        var d = decodeRawPdo(w);
        if (d) { d.pos = i + 1; pdos.push(d); }
      }
    }
    // held (newer firmware, after the words): no live list, these are the words the K2's Offers page still shows
    return { ok: !!p[0], err: p[1], state: p[2], raw_pdos: raw_pdos, pdos: pdos, held: p.length > 4 + n * 4 ? !!p[4 + n * 4] : false };
  }

  // PD_TRIGGER_STATUS: [state, result, held, epr, pos, mv u16, ma u16, hard_resets u32] (13 bytes read here; a source_hard_resets u32 and a pin u8 follow, not shown).
  function decodePdTrigger(p) {
    need(p, 13, "pd trigger status");
    var v = dv(p);
    return { state: name(SINK_STATES, p[0]), result: name(SINK_RESULTS, p[1]), held: !!p[2], epr: !!p[3], pos: p[4],
             mv: v.getUint16(5, true), ma: v.getUint16(7, true), hard_resets: v.getUint32(9, true),
             pin: p.length > 17 ? p[17] : 0,               // byte 17: the Rd pinned at boot, 0 = the K2 has its own power
             auto_hold: p.length > 20 ? !!p[20] : false,   // byte 20: the hold is the K2's own PDO 1 answer
             // bytes 21..26: the contract the K2 observed inline (flags bit0 valid, pos, mv u16, ma u16)
             observed: p.length > 26 ? !!(p[21] & 1) : false, obs_pos: p.length > 26 ? p[22] : 0,
             obs_mv: p.length > 26 ? v.getUint16(23, true) : 0, obs_ma: p.length > 26 ? v.getUint16(25, true) : 0,
             // bytes 27..31: the negotiated contract (valid, mv u16, ma u16); null when invalid or from older firmware
             contract: p.length >= 32 && p[27] ? { mv: v.getUint16(28, true), ma: v.getUint16(30, true) } : null,
             // result not-offered: the level `pd attach` was asked (mA 0 = any) and the most any offer has at that voltage
             asked_mv: p.length >= 42 ? v.getUint16(36, true) : 0, asked_ma: p.length >= 42 ? v.getUint16(38, true) : 0,
             offered_ma: p.length >= 42 ? v.getUint16(40, true) : 0 };
  }

  // MEMORY: 11 u32 (MEMORY_FIELDS), u16 fs block bytes, u8 flags (bit0 fs measured, bit1 the firmware has polled).
  // Same thresholds as k2::memstat (kFsCautionPct / kFsErrorPct): only the file storage warns, caution when the free share of the
  // littlefs volume is under 20 %, error under 10 %; the stack figures are plain numbers (user decision 2026-11-14).
  var MEMORY_FIELDS = ["ram_total", "ram_static", "psp_size", "psp_now", "psp_low", "msp_size", "msp_low",
                       "fs_blocks", "fs_used", "image_bytes", "flash_bytes"];
  var MEM_FS_CAUTION_PCT = 20, MEM_FS_ERROR_PCT = 10;
  function memoryLevel(m) {
    if (!m.ok) return "unknown";
    if (m.fs_free === null || !m.fs_blocks) return "ok";
    var f = m.fs_free * 100;
    return f < m.fs_blocks * MEM_FS_ERROR_PCT ? "error" : f < m.fs_blocks * MEM_FS_CAUTION_PCT ? "caution" : "ok";
  }
  // Store ops 5 scrub / 6 check (remote_proto.hpp kStoreScrub / kStoreCheck, k2_remote.py `fs scrub` / `fs check`).
  var STORE_OP_SCRUB = 5, STORE_OP_CHECK = 6;
  var STORE_OP_PUT = 7, PUT_ERRS = ["ok", "refused", "offset", "size", "exists", "fs"];   // k2/core/fs_put.hpp
  function fsStore(p, v, i) { return { files: p[i], records: v.getUint16(i + 1, true), bad: p[i + 3], blocks: p[i + 4] }; }
  function decodeFsCheck(p) {
    need(p, 16, "fs check");
    var v = dv(p);
    return { ok: !!p[0], floor_ok: !!p[1], used: v.getUint16(2, true), total: v.getUint16(4, true),
      card_store: fsStore(p, v, 6), cable_store: fsStore(p, v, 11) };
  }
  function decodeFsScrub(p) {
    need(p, 10, "fs scrub");
    var v = dv(p);
    return { ok: !!p[0], erased: v.getUint16(1, true), merged: p[3], dups: p[4], tmps: p[5], used: v.getUint16(6, true),
      total: v.getUint16(8, true) };
  }
  function decodeMemory(p) {
    need(p, 47, "memory");
    var v = dv(p), m = {};
    MEMORY_FIELDS.forEach(function (k, i) { m[k] = v.getUint32(4 * i, true); });
    m.fs_block_bytes = v.getUint16(44, true);
    m.fs_valid = !!(p[46] & 1);
    m.ok = !!(p[46] & 2);
    m.heap = "none";
    m.fs_free = m.fs_valid ? Math.max(m.fs_blocks - m.fs_used, 0) : null;
    m.image_free = Math.max(m.flash_bytes - m.image_bytes, 0);
    m.level = memoryLevel(m);
    // card / Black Box storage (k2::fs::Rings), absent on older firmware
    m.rings = p.length >= 52 ? name(["on", "run-not-free", "legacy-pending", "off", "cards-pending"], p[47]) : null;
    m.rings_addr = p.length >= 52 ? v.getUint32(48, true) : 0;
    // the slowest store save since boot (memstat save_*), absent on older firmware and before the first save
    m.slowest_save = p.length >= 58 && p[55] ? { ms: v.getUint16(52, true), erases: p[54],
      store: name(["none", "cards", "saved cables", "other"], p[55]), bytes: v.getUint16(56, true) } : null;
    return m;
  }
  // POWER (0x37): state, force, bright_now, bright, dim_bright (u8), dim_after_s, off_after_s (u16), hclk_div, force_div, blocked, panel,
  // wake_remote (u8), idle_s (u32), then on newer firmware clock_src (u8: unknown, hext, hick) and hext_wait (u16), little endian. A set request is a mask byte plus the present fields in mask order (see powerSetBytes).
  var POWER_STATES = ["active", "dim", "off"], POWER_FORCES = ["auto", "active", "dim", "off"], POWER_PANELS = ["awake", "asleep", "waking"];
  var POWER_BLOCKS = [["load", 1], ["uart2", 2], ["sniff", 4], ["monitor", 8], ["fc", 16], ["hold", 32]];   // k2::idle_hw::Block bits
  function decodePower(p) {
    need(p, 18, "power");
    var v = dv(p);
    var r = { state: name(POWER_STATES, p[0]), force: name(POWER_FORCES, p[1]), brightness_now: p[2], brightness: p[3], dim_brightness: p[4],
             dim_after_s: v.getUint16(5, true), off_after_s: v.getUint16(7, true),
             hclk_div: p[9], hclk_mhz: p[9] ? Math.floor(240 / p[9]) : 0, force_div: p[10], blocked: p[11],
             blocked_by: POWER_BLOCKS.filter(function (b) { return p[11] & b[1]; }).map(function (b) { return b[0]; }),
             panel: name(POWER_PANELS, p[12]), wake_on_remote: !!p[13], idle_s: v.getUint32(14, true) };
    if (p.length >= 21) { r.clock_src = name(["unknown", "hext", "hick"], p[18]); r.hext_wait = v.getUint16(19, true); }   // older firmware: 18 bytes
    return r;
  }
  // o: { brightness, dim_brightness, dim_after, off_after, force ("auto|active|dim|off"), hclk ("auto" or 1/2/4/8), wake (bool) }; empty = a read.
  function powerSetBytes(o) {
    var mask = 0, body = [];
    if (o.brightness !== undefined) { mask |= 1; body.push(o.brightness); }
    if (o.dim_brightness !== undefined) { mask |= 2; body.push(o.dim_brightness); }
    if (o.dim_after !== undefined) { mask |= 4; body.push(o.dim_after & 255, o.dim_after >> 8); }
    if (o.off_after !== undefined) { mask |= 8; body.push(o.off_after & 255, o.off_after >> 8); }
    if (o.force !== undefined) { mask |= 16; body.push(POWER_FORCES.indexOf(o.force)); }
    if (o.hclk !== undefined) { mask |= 32; body.push(o.hclk === "auto" ? 0 : Number(o.hclk)); }
    if (o.wake !== undefined) { mask |= 64; body.push(o.wake ? 1 : 0); }
    return mask ? [mask].concat(body) : [];
  }
  // SETTINGS (0x38): every K2 Settings row by id (k2/ui/settings_wire.hpp; the same table as tools/k2_remote.py SETTINGS).
  // Read: [] -> n, build, usb_now, then n values u16 LE in id order. Write: [1, id, value u16 LE, flags]; flags bit 0 =
  // confirm (a USB mode that drops the function this session talks over answers NEED_CONFIRM without it).
  var SETTINGS_USB_MODES = [[0, "off"], [1, "HID"], [5, "HID+Net"], [8, "WebUSB"], [9, "HID+WebUSB"]];   // 2 (the drive) retired in 1.4
  var SET_ONOFF = ["Off", "On"], SET_HOME_BOXES = ["Rotating", "PD Req", "Energy", "Drop", "E-Marker", "CC1/2", "D+/D-", "Battery", "Load R", "Off"];
  var SETTINGS = [
    { key: "usb_link", label: "USB Link", kind: "usb", min: 0, max: 15, choices: SETTINGS_USB_MODES },
    { key: "autorotate", label: "Autorotate", kind: "pick", min: 0, max: 4,
      choices: ["Auto", "Manual 0 deg", "Manual 90 deg", "Manual 180 deg", "Manual 270 deg"] },
    { key: "rotate_buttons", label: "Rotate buttons", kind: "toggle", min: 0, max: 1, choices: SET_ONOFF },
    { key: "screenshot", label: "Screenshot", kind: "toggle", min: 0, max: 1, choices: SET_ONOFF },   // retired 2026-12-05: present only on older firmware (build bit 0)
    { key: "smoothing", label: "Smoothing", kind: "pick", min: 0, max: 3, choices: ["Off", "Low", "Medium", "High"] },
    { key: "wake_port", label: "Wake port", kind: "toggle", min: 0, max: 1, choices: SET_ONOFF },
    { key: "test_level", label: "Test level", kind: "pick", min: 0, max: 2, choices: ["Medium", "Light", "Deep"] },
    { key: "legacy_units", label: "Huawei/Samsung", kind: "toggle", min: 0, max: 1, choices: SET_ONOFF },
    { key: "sweep_resolution", label: "Sweep step", kind: "pick", min: 0, max: 3, choices: ["100mV", "200mV", "Phone", "20mV"], retired: [2] },   // Phone retired 2026-12-19
    { key: "long_back", label: "Long Back", kind: "pick", min: 0, max: 6,
      choices: ["Home", "Numbers", "Graphs", "Link", "Tools", "Log", "K2"] },
    { key: "home_box_1", label: "Home box 1", kind: "pick", min: 0, max: 9, choices: SET_HOME_BOXES },
    { key: "home_box_2", label: "Home box 2", kind: "pick", min: 0, max: 9, choices: SET_HOME_BOXES },
    { key: "home_box_3", label: "Home box 3", kind: "pick", min: 0, max: 9, choices: SET_HOME_BOXES },
    { key: "brightness", label: "Brightness", kind: "range", min: 10, max: 100, choices: null },
    { key: "dim_after", label: "Dim after", kind: "list", min: 0, max: 300,
      choices: [[0, "Never"], [30, "30 s"], [60, "60 s"], [120, "2 min"], [300, "5 min"]] },
    { key: "screen_off", label: "Screen off", kind: "list", min: 0, max: 1800,
      choices: [[0, "Never"], [120, "2 min"], [300, "5 min"], [600, "10 min"], [1800, "30 min"]] },
    { key: "spec_after", label: "Then PD Spec", kind: "toggle", min: 0, max: 1, choices: SET_ONOFF }   // retired 2026-12-19: present only on older firmware (build bit 3)
  ];
  var SETTINGS_BUILD = { screenshot: 1, net: 2, webusb: 4, pdspec: 8 };
  // ACTION 8 (link-reset) answers Ui::LinkResetResult; 2 (needs the second press) comes back as NEED_CONFIRM instead.
  var LINK_RESET_RESULTS = ["rescanning", "resetting link (Hard Reset)", "needs confirm", "power the K2 via its USB port",
                            "busy, retry", "no active link"];
  // ACTION 9 (epr-read) answers Ui::PresentResult: Link > Charger "Ask for 5A/EPR offers".
  var EPR_READ_RESULTS = ["started", "comeback", "inline", "busy", "refused"];
  function settingText(s, v) {
    if (s.kind === "toggle" || s.kind === "pick") return v < s.choices.length ? s.choices[v] : String(v);
    if (s.kind === "list" || s.kind === "usb") {
      for (var i = 0; i < s.choices.length; i++) if (s.choices[i][0] === v) return s.choices[i][1];
      return s.kind === "list" ? v + " s" : "0x" + v.toString(16).toUpperCase();
    }
    return v + "%";
  }
  // The values a row accepts, as [value, words] pairs (a range row lists none).
  function settingChoices(s) {
    if (s.kind === "toggle" || s.kind === "pick")
      return s.choices.map(function (w, i) { return [i, w]; }).filter(function (c) { return !(s.retired || []).includes(c[0]); });
    return s.choices ? s.choices.slice() : [];
  }
  function decodeSettings(p) {
    need(p, 3, "settings");
    var n = p[0], build = p[1];
    need(p, 3 + 2 * n, "settings");
    var rows = [];
    for (var i = 0; i < n && i < SETTINGS.length; i++) {
      var s = SETTINGS[i], v = p[3 + 2 * i] | (p[4 + 2 * i] << 8);
      // the retired rows keep their wire ids; only older firmware lists them
      if (s.key === "screenshot" && !(build & SETTINGS_BUILD.screenshot) || s.key === "spec_after" && !(build & SETTINGS_BUILD.pdspec)) continue;
      rows.push({ key: s.key, label: s.label, value: v, text: settingText(s, v), present: true });
    }
    return { settings: rows, usb_now: settingText(SETTINGS[0], p[2]), usb_now_flags: p[2],
             build: { screenshot: !!(build & SETTINGS_BUILD.screenshot), net: !!(build & SETTINGS_BUILD.net),
                      webusb: !!(build & SETTINGS_BUILD.webusb), pdspec: !!(build & SETTINGS_BUILD.pdspec) } };
  }
  function settingsSetBytes(key, value, confirm) {
    var i = -1;
    for (var k = 0; k < SETTINGS.length; k++) if (SETTINGS[k].key === key) i = k;
    if (i < 0) throw new RangeError("unknown setting " + key);
    var s = SETTINGS[i], v = Number(value);
    if (!(v >= s.min && v <= s.max) || Math.floor(v) !== v) throw new RangeError(key + " takes " + s.min + ".." + s.max);
    return [1, i, v & 255, v >> 8, confirm ? 1 : 0];
  }
  // The K2B1 boot-info line (k2/core/bootinfo.hpp) as key=value fields, plus the raw text.
  function parseBootInfo(text) {
    var toks = String(text).trim().split(/\s+/), f = {};
    if (toks[0] !== "K2B1") throw new FrameError("not a K2B1 boot-info line");
    toks.slice(1).forEach(function (t) { var e = t.indexOf("="); if (e > 0) f[t.slice(0, e)] = t.slice(e + 1); });
    return { text: text, fields: f, fw: f.fw, git: f.g, t_ms: Number(f.t), vbus_mv: Number(f.vb), mode: f.m,
             reset_flags: f.rf !== undefined ? parseInt(f.rf, 16) : null, warm: f.w === "1" };
  }
  // The rows the K2's Memory page shows, with the same labels, units and levels (k2/core/memstat.hpp row_text / row_level).
  function kb1(b) { var t = Math.floor((b * 10 + 512) / 1024); return Math.floor(t / 10) + "." + (t % 10); }
  function memoryView(m) {
    var blk = function (n) { return Math.floor(n * m.fs_block_bytes / 1024) + " KB (" + n + " blk)"; };
    var rows = [
      { label: "Stack now", value: m.ok ? m.psp_now + " B" : "--" },
      { label: "Stack low", value: m.ok ? m.psp_low + " B" : "--" },
      { label: "IRQ low", value: m.ok ? m.msp_low + " B" : "--" },
      { label: "RAM static", value: m.ok ? kb1(m.ram_static) + " of " + kb1(m.ram_total) + " KB" : "--" },
      { label: "FS used", value: m.ok && m.fs_valid ? blk(m.fs_used) : "--" },
      { label: "FS free", value: m.ok && m.fs_valid ? blk(m.fs_free) : "--", level: m.ok ? m.level : "ok",
        word: m.level === "error" ? "FULL" : "LOW" },
      { label: "Image", value: m.ok ? kb1(m.image_bytes) + " KB" : "--" },
      { label: "Image free", value: m.ok ? kb1(m.image_free) + " KB" : "--" },
      { label: "Heap", value: "none" }
    ];
    var foot = !m.ok ? "Reading memory" : m.level === "error" ? "Storage full. Delete cards" :
      m.level === "caution" ? "Storage low. Delete cards" : "Stack never below " + m.psp_low + " B";
    return { rows: rows, footer: foot, tone: m.ok && m.level !== "unknown" && m.level !== "ok" ? m.level : "info" };
  }

  // PD_MATCH: [caps_seen, request_seen, sink_ok, flags, verdict, rows, want_pos, want_mv u16, want_ma u16,
  // need_ma u16, have_ma u16, src_max_mv u16, src_max_w u16, row state per PDO].
  var MATCH_VERDICTS = ["no-caps", "no-request", "outside-caps", "wants-higher-v", "current-limited", "mismatch-bit", "sink-unknown", "matches"];
  var MATCH_ROWS = ["unknown", "selected", "selected-low", "ok", "low", "no", "gone"];
  var MATCH_FLAGS = [[1, "mismatch-bit"], [2, "wants-higher-v"], [4, "current-limited"], [8, "outside-caps"]];
  function decodeMatch(p) {
    need(p, 19, "match");
    var v = dv(p), n = p[5], rows = [];
    need(p, 19 + n, "match rows");
    for (var i = 0; i < n; i++) rows.push(name(MATCH_ROWS, p[19 + i]));
    return { caps_seen: !!p[0], request_seen: !!p[1], sink_ok: !!p[2],
             flags: MATCH_FLAGS.filter(function (f) { return p[3] & f[0]; }).map(function (f) { return f[1]; }),
             verdict: name(MATCH_VERDICTS, p[4]), want_pos: p[6], want_mv: v.getUint16(7, true), want_ma: v.getUint16(9, true),
             need_ma: v.getUint16(11, true), have_ma: v.getUint16(13, true), src_max_mv: v.getUint16(15, true),
             src_max_w: v.getUint16(17, true), rows: rows };
  }

  // IDENTIFY_DEVICE: [state, step, ok_mask, skipped_mask, retries, n_sink, revision u32, sink PDOs u32 each].
  function decodeIdentifyProgress(p) {
    need(p, 10, "identify status");
    var v = dv(p), n = p[5];
    need(p, 10 + 4 * n, "identify sink pdos");
    var answered = [], noAnswer = [], pdos = [];
    for (var i = 0; i < 6; i++) { if (p[2] & (1 << i)) answered.push(ID_STEPS[i]); if (p[3] & (1 << i)) noAnswer.push(ID_STEPS[i]); }
    for (var k = 0; k < n; k++) pdos.push(v.getUint32(10 + 4 * k, true));
    return { state: name(ID_STATES, p[0]), step: name(ID_STEPS, p[1]), answered: answered, no_answer: noAnswer,
             retries: p[4], revision: v.getUint32(6, true), sink_pdos: pdos };
  }
  // IDENTIFY_DEVICE op 3: [ok_mask u16, skipped_mask u16, dual_role, sink_ext_len, sink_ext bytes] (k2_remote decode_identify_ext).
  function decodeIdentifyExt(p) {
    need(p, 6, "identify ext");
    var v = dv(p), n = p[5];
    need(p, 6 + n, "identify sink ext");
    var ok = v.getUint16(0, true), sk = v.getUint16(2, true), drp = p[4], answered = [], noAnswer = [];
    for (var i = 0; i < ID_STEPS.length - 1; i++) { if (ok & (1 << i)) answered.push(ID_STEPS[i]); if (sk & (1 << i)) noAnswer.push(ID_STEPS[i]); }
    var hex = Array.prototype.map.call(p.subarray(6, 6 + n), function (x) { return (x + 0x100).toString(16).slice(1); }).join("");
    return { answered: answered, no_answer: noAnswer, dual_role: drp !== 0,
             dual_role_why: ID_DRP_WHY.filter(function (w) { return drp & w[0]; }).map(function (w) { return w[1]; }),
             sink_ext: n ? hex : null };
  }

  function decodeEmarker(p0, p1, p2, p3, p4) {
    need(p0, 17, "emarker");
    p1 = p1 || new Uint8Array(0);
    var v = dv(p0), rest = p0.subarray(17), nul = rest.indexOf(0);
    var vendor = nul < 0 ? rest : rest.subarray(0, nul), speed = nul < 0 ? new Uint8Array(0) : rest.subarray(nul + 1);
    var vdos = [], v1 = dv(p1);
    for (var o = 0; o + 4 <= p1.length; o += 4) vdos.push(v1.getUint32(o, true));
    return { valid: !!p0[0], active: !!p0[1], vid: v.getUint16(2, true), pid: v.getUint16(4, true),
             xid: v.getUint32(6, true), hw_rev: p0[10], fw_rev: p0[11], max_current_a: p0[12],
             max_voltage_v: p0[13], max_power_w: v.getUint16(14, true), num_vdos: p0[16],
             vendor: cstr(vendor), speed: cstr(speed), vdos: vdos,
             detail: p2 ? decodeEmarkerDetail(p2) : null,
             full: p3 ? decodeCableFull(p3, p4) : null };
  }

  // ---- screenshots -----------------------------------------------------------------------------

  // RLE565 (include/k2/ui/rle565.hpp): token 0x00..0x7F = run of 1..128 equal pixels, 0x80..0xFF = 1..128 literals.
  function rle565Decode(data, expected) {
    var out = new Uint16Array(expected), n = data.length, i = 0, k = 0;
    while (i < n) {
      var t = data[i++], cnt, j;
      if (t < 0x80) {
        if (i + 2 > n) throw new FrameError("truncated run token");
        cnt = t + 1;
        if (k + cnt > expected) throw new FrameError("strip decodes to more than " + expected + " pixels");
        var px = data[i] | (data[i + 1] << 8);
        for (j = 0; j < cnt; j++) out[k++] = px;
        i += 2;
      } else {
        cnt = t - 0x7F;
        if (i + 2 * cnt > n) throw new FrameError("truncated literal token");
        if (k + cnt > expected) throw new FrameError("strip decodes to more than " + expected + " pixels");
        for (j = 0; j < cnt; j++) { out[k++] = data[i] | (data[i + 1] << 8); i += 2; }
      }
    }
    if (k !== expected) throw new FrameError("strip decodes to " + k + " pixels, expected " + expected);
    return out;
  }

  function decodeScreenInfo(p) {
    need(p, 7, "screen info");
    var v = dv(p), w = v.getUint16(0, true), h = v.getUint16(2, true), rows = p[4], strips = p[5], fmt = p[6];
    if (fmt !== SHOT_FORMAT_RLE565) throw new FrameError("unsupported screenshot format " + fmt);
    if (rows * strips !== h) throw new FrameError("strips " + strips + " x " + rows + " rows do not cover height " + h);
    return { width: w, height: h, strip_rows: rows, num_strips: strips };
  }

  function rgb565ToRgba(px) {
    var out = new Uint8ClampedArray(px.length * 4);
    for (var i = 0; i < px.length; i++) {
      var v = px[i], r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
      out[4 * i] = (r << 3) | (r >> 2);
      out[4 * i + 1] = (g << 2) | (g >> 4);
      out[4 * i + 2] = (b << 3) | (b >> 2);
      out[4 * i + 3] = 255;
    }
    return out;
  }

  // Frame handler for a SCREENSHOT request: ack with the geometry, then strip frames (cmd 0x8A),
  // each strip split over chunks, the last chunk flagged. Strips may arrive in any order.
  function screenshotHandler(cmd) {
    var info = null, per = 0, strips = [], buf = {}, got = 0;
    return function (rsp) {
      if (rsp.cmd === cmd) {
        if (rsp.status !== STATUS.OK) throw new RemoteError(rsp.status, cmd, rsp.payload);   // the payload: a refusal reason
        info = decodeScreenInfo(rsp.payload);
        per = info.width * info.strip_rows;
        return { more: true };
      }
      if (rsp.cmd !== CMD.SCREEN_DATA || !info) return undefined;
      var p = rsp.payload;
      if (p.length < 2) throw new FrameError("short stream frame");
      var idx = p[0], flags = p[1], data = p.subarray(2);
      if (flags & SHOT_FLAG_ABORT) throw new RemoteError(STATUS.BUSY, cmd);
      if (idx >= info.num_strips) throw new FrameError("strip index " + idx + " out of range");
      (buf[idx] = buf[idx] || []).push(data);
      if (flags & SHOT_FLAG_LAST) {
        var parts = buf[idx], len = 0, o = 0, j;
        for (j = 0; j < parts.length; j++) len += parts[j].length;
        var enc = new Uint8Array(len);
        for (j = 0; j < parts.length; j++) { enc.set(parts[j], o); o += parts[j].length; }
        delete buf[idx];
        if (!strips[idx]) got++;
        strips[idx] = rle565Decode(enc, per);
      }
      if (got < info.num_strips) return { more: true };
      var px = new Uint16Array(info.width * info.height);
      for (var s = 0; s < info.num_strips; s++) px.set(strips[s], s * per);
      return { value: { width: info.width, height: info.height, rgba: rgb565ToRgba(px) } };
    };
  }

  // Frame handler for a RIPPLE request: the answer carries the statistics, then the samples follow as
  // stream frames (cmd 0x8B: offset(2) + <= 28 u16). Frames may repeat or arrive in any order.
  function rippleHandler(cmd) {
    var info = null, samples = null, have = null, got = 0;
    return function (rsp) {
      if (rsp.cmd === cmd) {
        if (rsp.status !== STATUS.OK) throw new RemoteError(rsp.status, cmd);
        info = decodeRippleInfo(rsp.payload);
        samples = new Array(info.count); have = new Array(info.count);
        if (info.count === 0) return { value: Object.assign({}, info, { samples: [] }) };
        return { more: true };
      }
      if (rsp.cmd !== CMD.RIPPLE_DATA || !info) return undefined;
      var p = rsp.payload;
      if (p.length < 2) throw new FrameError("short ripple frame");
      var off = p[0] | (p[1] << 8), n = (p.length - 2) >> 1, v = dv(p);
      for (var i = 0; i < n; i++) {
        if (off + i >= info.count) throw new FrameError("ripple sample index " + (off + i) + " out of range");
        if (!have[off + i]) { have[off + i] = true; got++; }
        samples[off + i] = v.getUint16(2 + 2 * i, true);
      }
      if (got < info.count) return { more: true };
      return { value: Object.assign({}, info, { samples: samples }) };
    };
  }

  function isUnknownCmd(e) { return e instanceof RemoteError && e.status === STATUS.UNKNOWN_CMD; }

  // ---- link ------------------------------------------------------------------------------------

  function sleep(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }

  // Request/response over a transport {send(Uint8Array) -> Promise|void}; the owner calls feed(report)
  // for every IN report. One request is in flight at a time (the firmware answers one at a time, and
  // a screenshot owns the IN endpoint while it streams). Log text goes to onLog, a bootloader
  // frame to onBootloader. timeoutMs/streamTimeoutMs are wall-clock watchdogs; pass 0 to disable
  // one (functional host tests count work, not time, so a loaded host cannot flake them).
  function Link(transport, opts) {
    opts = opts || {};
    this.transport = transport;
    this.timeoutMs = opts.timeoutMs === undefined ? 1000 : opts.timeoutMs;
    this.streamTimeoutMs = opts.streamTimeoutMs === undefined ? 2000 : opts.streamTimeoutMs;
    this.busyPollMs = opts.busyPollMs || 100;
    this.screenshotBusyMs = opts.screenshotBusyMs === undefined ? 1500 : opts.screenshotBusyMs;   // retry Busy/abort this long
    this.seq = 0;
    this.onLog = null;
    this.onEvent = null;      // change events (A8 frames): onEvent(parseEvent(raw)), between and during responses alike
    this.onBootloader = null;
    this.pending = null;
    this.queue = Promise.resolve();
    this.active = 0;          // requests queued or in flight (track); onActivity(active) hears every change (the page's busy bar)
    this.onActivity = null;
    if (transport.attach) transport.attach(this);        // a transport that answers out of band feeds the link itself
  }

  Link.prototype.feed = function (raw) {
    var kind = classify(raw);
    if (kind === "log") { if (this.onLog) this.onLog(logText(raw)); return; }
    if (kind === "event") {
      var ev; try { ev = parseEvent(raw); } catch (e) { return; }
      if (this.onEvent) this.onEvent(ev);
      return;
    }
    if (kind === "bootloader") {
      if (this.onBootloader) this.onBootloader();
      this._finish(null, new BootloaderDetected());
      return;
    }
    if (kind !== "response" || !this.pending) return;
    var e = this.pending, rsp = parseResponse(raw);
    if (rsp.seq !== e.seq) return;                       // stale answer to an earlier request
    var r;
    try { r = e.handler(rsp); } catch (err) { this._finish(e, err); return; }
    if (!r) return;
    if (r.more) { this._arm(e, this.streamTimeoutMs, "stream stalled"); return; }
    this._finish(e, null, r.value);
  };

  Link.prototype.abort = function (err) { this._finish(null, err); };

  Link.prototype._arm = function (e, ms, msg) {
    clearTimeout(e.timer);
    if (!(ms > 0)) return;            // watchdog disabled (0): the caller counts work, not time
    var self = this;
    e.timer = setTimeout(function () { self._finish(e, new RemoteTimeout(msg)); }, ms);
  };

  Link.prototype._finish = function (e, err, value) {
    e = e || this.pending;
    if (!e || this.pending !== e) return;
    clearTimeout(e.timer);
    this.pending = null;
    if (err) e.reject(err); else e.resolve(value);
  };

  Link.prototype._once = function (cmd, payload, o) {
    var self = this;
    this.seq = (this.seq % 255) + 1;                     // 1..255, never 0, so a stale zero report cannot match
    var seq = this.seq;
    var handler = o.handler || function (rsp) {
      if (rsp.cmd !== cmd) return undefined;
      if (rsp.status !== STATUS.OK) throw new RemoteError(rsp.status, cmd, rsp.payload);
      return { value: rsp };
    };
    return new Promise(function (resolve, reject) {
      var e = { seq: seq, handler: handler, resolve: resolve, reject: reject, timer: 0 };
      self.pending = e;
      self._arm(e, o.timeoutMs !== undefined ? o.timeoutMs : self.timeoutMs, "no response");
      Promise.resolve().then(function () { return self.transport.send(packRequest(cmd, seq, payload)); })
        .catch(function (err) { self._finish(e, err); });
    });
  };

  // opts: timeoutMs, busyMs (retry Busy answers for this long), handler (multi-frame replies).
  Link.prototype.call = function (cmd, payload, opts) {
    var self = this, o = opts || {};
    var run = async function () {
      var t0 = Date.now();
      for (;;) {
        try { return await self._once(cmd, payload, o); }
        catch (e) {
          // a screenshot refused for a timing run is a refusal, not a moment's wait: not retried
          var again = e instanceof RemoteError && e.status === STATUS.BUSY && o.busyMs && Date.now() - t0 < o.busyMs &&
                      !(cmd === CMD.SCREENSHOT && e.payload.length && e.payload[0] === SHOT_REFUSED_TIMING);
          if (!again) throw e;
          await sleep(self.busyPollMs);
        }
      }
    };
    var p = this.queue.then(run);
    this.queue = p.catch(function () {});
    return this.track(p);
  };

  // Counts p as K2 work from now until it settles (Link.call does it for every request; a transport's own screenshot path too).
  Link.prototype.track = function (p) {
    var self = this;
    function step(d) { self.active = Math.max(0, self.active + d); if (self.onActivity) self.onActivity(self.active); }
    step(1);
    p.then(function () { step(-1); }, function () { step(-1); });
    return p;
  };

  // ---- the K2 commands (mirrors cmd_* in k2_remote.py) ----------------------------------------------

  function K2Remote(link) { this.link = link; }

  K2Remote.prototype.ping = async function () {
    var info = decodePing((await this.link.call(CMD.PING)).payload);
    try { Object.assign(info, decodePingHw((await this.link.call(CMD.PING, new Uint8Array([1]))).payload)); }
    catch (e) { if (!(e instanceof RemoteError || e instanceof FrameError)) throw e; /* older firmware: no hardware part */ }
    return info;
  };
  // The request ceiling of a monitor chip (power::max_request_mv): 36 V INA226, 48 V INA228 / INA237; unknown = 36 V.
  var DEFAULT_CEILING_MV = 36000;
  function requestCeilingMv(monitor) { return monitor === "INA228" || monitor === "INA237" ? 48000 : DEFAULT_CEILING_MV; }
  K2Remote.prototype.state = async function () { return decodeState((await this.link.call(CMD.GET_STATE)).payload); };
  // GET_STATE parts: firmware older than the shell-parity build answers BadLength / BadArg to a part byte, which reads as null.
  K2Remote.prototype.statePart = async function (part, decode) {
    try { return decode((await this.link.call(CMD.GET_STATE, [part])).payload); }
    catch (e) {
      if (e instanceof RemoteError && (e.status === STATUS.BAD_LENGTH || e.status === STATUS.BAD_ARG)) return null;
      throw e;
    }
  };
  K2Remote.prototype.stateSession = function () { return this.statePart(1, decodeSession); };
  K2Remote.prototype.stateDiag = function () { return this.statePart(2, decodeDiag); };
  K2Remote.prototype.stateKeys = function () { return this.statePart(3, decodeKeys); };

  K2Remote.prototype.pdos = async function () {
    var r = decodePdo((await this.link.call(CMD.GET_PDOS, [0])).payload);
    var pdos = r.pdo ? [r.pdo] : [];
    for (var i = 1; i < r.head.num_pdos; i++) pdos.push(decodePdo((await this.link.call(CMD.GET_PDOS, [i])).payload).pdo);
    return Object.assign({}, r.head, { pdos: pdos });
  };
  K2Remote.prototype.eprInfo = async function () {
    return decodeEprInfo((await this.link.call(CMD.DEBUG_EPR_INFO, [0])).payload);
  };

  // Part 2 (cable VDO detail) exists only on newer firmware: BadArg or a short answer means "absent".
  K2Remote.prototype.emarker = async function () {
    var p0 = (await this.link.call(CMD.GET_EMARKER, [0])).payload;
    var p1 = (await this.link.call(CMD.GET_EMARKER, [1])).payload;
    var p2 = null;
    try { p2 = (await this.link.call(CMD.GET_EMARKER, [2])).payload; decodeEmarkerDetail(p2); }
    catch (e) { if (!(e instanceof RemoteError || e instanceof FrameError)) throw e; p2 = null; }
    // Parts 3 and 4 (the full read) exist only on firmware that has part 2.
    var p3 = null, p4 = null;
    if (p2) {
      try { p3 = (await this.link.call(CMD.GET_EMARKER, [3])).payload; p4 = (await this.link.call(CMD.GET_EMARKER, [4])).payload; decodeCableFull(p3, p4); }
      catch (e) { if (!(e instanceof RemoteError || e instanceof FrameError)) throw e; p3 = p4 = null; }
    }
    return decodeEmarker(p0, p1, p2, p3, p4);
  };

  // Saved-cable library (command 0x61); ids are stable sequence numbers. Mirrors cmd_emlib in k2_remote.py.
  var EM_ERRS = ["ok", "library full", "invalid", "not found", "flash error", "exists", "a live sink is attached", "tool / 5V handover busy"];
  function emOk(p, what) {
    need(p, 1, what);
    if (p[0]) {
      var e = new RemoteError(STATUS.BAD_ARG, CMD.EM_LIB, p);
      e.message = what + ": " + (EM_ERRS[p[0]] || p[0]);
      throw e;
    }
    return p;
  }
  function u16(p, i) { return p[i] | (p[i + 1] << 8); }
  function decodeEmGet(p) {
    emOk(p, "emarker get"); need(p, 31, "emarker get");
    var n = 3; while (n < 27 && p[n]) n++;
    return { seq: u16(p, 1), name: String.fromCharCode.apply(null, Array.prototype.slice.call(p, 3, n)),
             vid: u16(p, 27), pid: u16(p, 29) };
  }
  function decodeEmSpoof(p) {
    emOk(p, "emarker spoof"); need(p, 8, "emarker spoof");
    return { active: !!p[1], requests: u16(p, 2), replies: u16(p, 4), seq: u16(p, 6) };
  }
  K2Remote.prototype.emGet = async function (seq) {
    return decodeEmGet((await this.link.call(CMD.EM_LIB, [1, seq & 255, seq >> 8])).payload);
  };
  K2Remote.prototype.emList = async function () {
    var seqs = [], start = 0;
    for (;;) {
      var p = emOk((await this.link.call(CMD.EM_LIB, [0, start])).payload, "emarker list");
      need(p, 3, "emarker list"); need(p, 3 + 2 * p[2], "emarker list");
      for (var i = 0; i < p[2]; i++) seqs.push(u16(p, 3 + 2 * i));
      start += p[2];
      if (!p[2] || start >= p[1]) break;
    }
    var out = [];
    for (var k = 0; k < seqs.length; k++) out.push(await this.emGet(seqs[k]));
    return out;
  };
  K2Remote.prototype.emSave = async function () {
    var p = emOk((await this.link.call(CMD.EM_LIB, [2])).payload, "emarker save"); need(p, 4, "emarker save");
    // updated, cut: the saved entry took a full read; answers past a clone's eight (absent before: false, 0)
    return { seq: u16(p, 1), existed: !!p[3], updated: !!p[4], cut: p[5] || 0, cable: await this.emGet(u16(p, 1)) };
  };
  K2Remote.prototype.emDelete = async function (seq) {
    emOk((await this.link.call(CMD.EM_LIB, [3, seq & 255, seq >> 8, 1])).payload, "emarker delete");
  };
  // name: 1..24 characters of A-Z a-z 0-9 space - _ .
  K2Remote.prototype.emRename = async function (seq, name) {
    if (!/^[A-Za-z0-9 _.\-]{1,24}$/.test(name)) throw new RangeError("A name is 1 to 24 characters of A-Z a-z 0-9 space - _ .");
    var b = [4, seq & 255, seq >> 8];
    for (var i = 0; i < name.length; i++) b.push(name.charCodeAt(i));
    emOk((await this.link.call(CMD.EM_LIB, b)).payload, "emarker rename");
    return this.emGet(seq);
  };
  // ---- device twins (command 0x63, tools/twin_proto.py; op codes remote_proto.hpp kTw*) ------------------------------------
  var TWIN_ERRS = ["ok", "library full", "invalid twin", "no such twin", "flash error", "name in use", "storage full",
                   "busy (a twin run, a protocol scan or an FC release owns the link)", "no charger list", "learn failed"];
  var TWIN_LEARN_NAMES = ["ok", "no identify", "not inline", "nothing sniffed", "not stored"];
  var TWIN_IQ_PHASES = ["idle", "reset", "sniff", "settle", "ask", "reset back", "sniff back", "done", "aborted"];
  var TWIN_IQ_STEPS = ["Discover Identity", "Get_Sink_Cap", "Get_Sink_Cap_Extended", "Get_Revision", "Discover SVIDs",
                       "Discover Modes", "done", "EPR_Get_Sink_Cap"];
  var TWIN_IQ_WHY = ["none", "stopped", "detached", "inline link lost", "no renegotiation", "too many resets", "time limit",
                     "charger resets when asked", "charger restarts when asked"];
  var TWIN_IQ_MATCH = ["unknown", "same contract", "contract changed", "no contract after the reset"];
  var TWIN_IQ_REFUSALS = ["started", "another PD tool is running", "no CC line attached", "no device inline",
                          "a test or trigger owns the ports", "the K2 holds its own contract", "the K2 runs on this VBUS",
                          "needs the confirm", "the spoof target is unknown"];
  var TWIN_KINDS = ["none", "fixed", "pps", "five_v", "avs", "epr_fixed", "epr_avs"], TWIN_LIMITERS = ["none", "device", "charger", "cable"];
  var TWIN_METHODS = ["not recorded", "device alone", "inline sniff", "inline asked"];
  var TWIN_FLAGS = { 1: 1, 2: 7, 3: 127, 4: 127, 5: 255 };   // known flag bits per record version (twin_proto KNOWN_FLAGS)
  function crc16ccitt(b, n) {
    var c = 0xFFFF;
    for (var i = 0; i < n; i++) { c ^= b[i] << 8; for (var k = 0; k < 8; k++) c = c & 0x8000 ? ((c << 1) ^ 0x1021) & 0xFFFF : (c << 1) & 0xFFFF; }
    return c;
  }
  function twinOk(p, n, what) {
    need(p, 1, "twin " + what);
    if (p[0]) { var e = new RemoteError(STATUS.BAD_ARG, CMD.TWIN, p); e.message = "twin " + what + ": " + name(TWIN_ERRS, p[0]); e.twinErr = p[0]; throw e; }
    need(p, n, "twin " + what);
    return p;
  }
  // One /twin/NN.twn record (twin_proto.decode_record); throws FrameError on a record the library would refuse.
  function decodeTwinRecord(raw) {
    var b = raw instanceof Uint8Array ? raw : new Uint8Array(raw), bad = function (w) { throw new FrameError("twin record " + w); };
    if (b.length < 4) bad("short");
    if (b[0] !== 0x4B || b[1] !== 0x32 || b[2] !== 0x54) bad("magic");
    var ver = b[3], v = dv(b), flags, np;
    if (!TWIN_FLAGS[ver]) bad("version " + ver);
    if (b.length < 40) bad("short");
    flags = b[5]; np = b[13];
    if (flags & ~TWIN_FLAGS[ver] || np > 7 || (ver < 5 && (flags & 96) === 96) || b[12] & ~(ver >= 4 ? 0x33 : 0x03)) bad("invalid");
    var at = 38 + 4 * np + (flags & 1 ? 8 : 0), dlen = 0;
    if (flags & 2) {
      if (b.length < at + 3) bad("short");
      if (b[at] > 2 || b[at + 1] > 6 || b[at + 2] > 2 || !(b[at] | b[at + 1] | b[at + 2])) bad("invalid");
      dlen = 3 + 4 * b[at] + 2 * b[at + 1] + 6 * b[at + 2];
    }
    var ext = at + dlen + (flags & 4 ? 18 : 0) + (flags & 8 ? 4 : 0), elen = 0;
    if (flags & 16) {
      if (b.length < ext + 1) bad("short");
      if (!b[ext] || b[ext] > 24) bad("invalid");
      elen = 1 + b[ext];
    }
    var epr = ext + elen, nepr = 0;
    if (flags & 128) {
      if (b.length < epr + 1) bad("short");
      nepr = b[epr];
      if (!nepr || nepr > 4) bad("invalid");
    }
    var total = epr + (flags & 128 ? 1 + 4 * nepr : 0) + 2;
    if (b.length < total) bad("short");
    if (b.length > total) bad("length");
    if (crc16ccitt(b, total - 2) !== v.getUint16(total - 2, true)) bad("crc");
    var o = { version: ver, seq: b[4], name: cstr(b.subarray(14, 38)), vid: v.getUint16(6, true), pid: v.getUint16(8, true),
              id_hi: v.getUint16(10, true), pd_rev: b[12] & 3, learned: TWIN_METHODS[b[12] >> 4], pdos: [], request: null, declared: null,
              observed: null, revision: null, sink_ext: null, epr: [], pref: ["none", "pps", "fixed", "avs"][flags >> 5 & 3], bytes: b.length };
    for (var i = 0; i < np; i++) o.pdos.push(v.getUint32(38 + 4 * i, true));
    at = 38 + 4 * np;
    if (flags & 1) { o.request = { rdo: v.getUint32(at, true), pdo: v.getUint32(at + 4, true) }; at += 8; }
    if (flags & 2) {
      var npt = b[at], nsv = b[at + 1], nmo = b[at + 2], d = { pt: [], svids: [], modes: [] };
      at += 3;
      for (i = 0; i < npt; i++, at += 4) d.pt.push(v.getUint32(at, true));
      for (i = 0; i < nsv; i++, at += 2) d.svids.push(v.getUint16(at, true));
      for (i = 0; i < nmo; i++, at += 6) d.modes.push({ svid: v.getUint16(at, true), vdo: v.getUint32(at + 2, true) });
      o.declared = d;
    }
    if (flags & 4) {
      o.observed = { partner_vid: v.getUint16(at, true), family: b[at + 2], tbt: b[at + 3], flags: b[at + 4], dp_pin: b[at + 5],
                     mbps: v.getUint32(at + 6, true), enter_usb: v.getUint32(at + 10, true), tbt_enter: v.getUint32(at + 14, true) };
      at += 18;
    }
    if (flags & 8) { o.revision = v.getUint32(at, true); if (!o.revision) bad("invalid"); at += 4; }
    if (flags & 16) { o.sink_ext = Array.prototype.map.call(b.subarray(at + 1, at + 1 + b[at]), function (x) { return (x + 0x100).toString(16).slice(1); }).join(""); at += 1 + b[at]; }
    if (flags & 128) {
      for (i = 0; i < nepr; i++) {
        var w = v.getUint32(at + 1 + 4 * i, true);
        if (!(w >>> 30 === 0 && (w >>> 10 & 1023) * 50 > 20000) && w >>> 28 !== 0xD) bad("invalid");   // twin.hpp epr_pdo_word
        o.epr.push(w);
      }
    }
    return o;
  }
  // PREDICT: what the charger now on CC would give the twin (twin_proto.decode_predict); null when there is no charger list.
  function decodeTwinPredict(p) {
    if (p.length && p[0] === 8) return null;
    twinOk(p, 24, "predict");
    var v = dv(p);
    return { seq: p[1], kind: name(TWIN_KINDS, p[2]), limiter: name(TWIN_LIMITERS, p[3]), mismatch: !!(p[4] & 1), observed: !!(p[4] & 2), avs_late: !!(p[4] & 4),
             pos: p[5], mv: v.getUint16(6, true), ma: v.getUint16(8, true), mw: v.getUint32(10, true), want_mw: v.getUint32(14, true),
             claim_w: v.getUint16(18, true), cable_ma: v.getUint16(20, true), cable_mv: v.getUint16(22, true) };
  }
  K2Remote.prototype.twinList = async function () {
    var p = twinOk((await this.link.call(CMD.TWIN, [0])).payload, 2, "list");
    need(p, 2 + p[1], "twin list");
    return Array.prototype.slice.call(p, 2, 2 + p[1]);
  };
  K2Remote.prototype.twinGet = async function (seq) {
    var parts = [], part = 0, n = 1, len = 0;
    while (part < Math.min(n, 8)) {
      var p = twinOk((await this.link.call(CMD.TWIN, [1, seq, part])).payload, 5, "get");
      need(p, 5 + p[4], "twin get");
      n = p[3]; parts.push(p.slice(5, 5 + p[4])); len += p[4]; part++;
    }
    var raw = new Uint8Array(len), at = 0;
    parts.forEach(function (x) { raw.set(x, at); at += x.length; });
    return decodeTwinRecord(raw);
  };
  K2Remote.prototype.twinPredict = async function (seq) { return decodeTwinPredict((await this.link.call(CMD.TWIN, [2, seq])).payload); };
  // which: 0 declared (learned alone), 1 observed (sniffed inline); "" when nothing is held.
  K2Remote.prototype.twinUsb = async function (seq, which) {
    var p = twinOk((await this.link.call(CMD.TWIN, [9, seq, which])).payload, 4, "usb");
    need(p, 4 + p[3], "twin usb");
    return new TextDecoder("ascii").decode(p.subarray(4, 4 + p[3]));
  };
  function iqSteps(mask) {
    var out = [];
    for (var i = 0; i < TWIN_IQ_STEPS.length; i++) if ((mask & (1 << i)) && TWIN_IQ_STEPS[i] !== "done") out.push(TWIN_IQ_STEPS[i]);
    return out;
  }
  function decodeTwinLearn(p) {
    if (p && p[0] === 9 && p.length >= 2) {
      var e = new RemoteError(STATUS.BAD_ARG, CMD.TWIN, p);
      e.message = "twin learn: " + name(TWIN_LEARN_NAMES, p[1]);
      e.twinErr = 9;
      throw e;
    }
    twinOk(p, 11, "learn");
    var v = dv(p);
    return { seq: p[2], existed: !!p[3], unchanged: !!p[4], vid: v.getUint16(5, true), pid: v.getUint16(7, true),
             num_pdos: p[9], flags: p[10], name: new TextDecoder().decode(p.subarray(11)) };   // the name: appended, "" from older firmware
  }
  function decodeTwinInlineStart(p) {
    if (!p || p.length < 3 || p[1] !== 1 || (p[0] !== 0 && p[0] !== 10)) {
      twinOk(p, 3, "inline start");
      throw new FrameError("twin inline start: unexpected response");
    }
    return { started: p[0] === 0, refusal: name(TWIN_IQ_REFUSALS, p[2]) };
  }
  function decodeTwinInlineStatus(p) {
    twinOk(p, 55, "inline status");
    var v = dv(p);
    var contract = function (o) { return { ready: !!p[o], pos: p[o + 1], rdo: v.getUint32(o + 2, true) }; };
    return {
      running: !!p[2], pending: !!p[3], done: !!p[4],
      phase: name(TWIN_IQ_PHASES, p[5]), step: name(TWIN_IQ_STEPS, p[6]), why: name(TWIN_IQ_WHY, p[7]),
      match: name(TWIN_IQ_MATCH, p[8]), rev: p[9],
      asked: iqSteps(p[10]), answered: iqSteps(p[11]), refused: iqSteps(p[12]), silent: iqSteps(p[13]),
      sent: p[14], dev_acks: p[15], resets_sent: p[16], resets_seen: p[17], skipped_first_reset: !!p[18],
      vid: v.getUint16(19, true), pid: v.getUint16(21, true), num_svids: p[23], num_modes: p[24], num_sink_pdos: p[25],
      sink_ext_len: p[26], revision: v.getUint32(27, true), first: contract(31), second: contract(37),
      learn: { how: name(TWIN_LEARN_NAMES, p[43]), store_err: TWIN_ERRS[p[44]] || ("error " + p[44]), seq: p[45],
               existed: !!p[46], unchanged: !!p[47] },
      ms: v.getUint16(48, true),
      late: iqSteps(p[50]), spoof: !!(p[51] & 1), epr_partial: !!(p[51] & 2), sopp_real: !!(p[51] & 4), dry: !!(p[51] & 8),
      sopp_queries: p[52], sopp_replies: p[53], num_epr_pdos: p[54],
    };
  }
  function twinNameBytes(nm) {
    if (!nm) return [];
    if (!/^[A-Za-z0-9 _.\-]{1,24}$/.test(nm)) throw new RangeError("A name is 1 to 24 characters of A-Z a-z 0-9 space - _ .");
    var b = [];
    for (var i = 0; i < nm.length; i++) b.push(nm.charCodeAt(i));
    return b;
  }
  K2Remote.prototype.twinRename = async function (seq, nm) {
    if (!nm) throw new RangeError("A name is 1 to 24 characters of A-Z a-z 0-9 space - _ .");
    twinOk((await this.link.call(CMD.TWIN, [4, seq].concat(twinNameBytes(nm)))).payload, 1, "rename");
  };
  K2Remote.prototype.twinDelete = async function (seq) { twinOk((await this.link.call(CMD.TWIN, [5, seq, 1])).payload, 1, "delete"); };
  K2Remote.prototype.twinLearn = async function (source, o) {
    o = o || {};
    var how = source === "sniff" ? 1 : 0;
    var b = [3, how, o.dry ? 1 : 0].concat(twinNameBytes(o.name));
    return decodeTwinLearn((await this.link.call(CMD.TWIN, b)).payload);
  };
  // Imports a made-up twin (tools/twin_make.py record bytes; firmware built with K2_TWIN_IMPORT=1): parts of 48 bytes, the last one
  // decodes and saves it. slot 0 = a new number, 1..12 replaces that twin. Returns {seq, replaced}.
  var TWIN_IMPORT_DEC = ["ok", "short", "magic", "version", "invalid", "crc", "first sink PDO is not 5 V fixed"];
  K2Remote.prototype.twinImport = async function (raw, slot) {
    var b = raw instanceof Uint8Array ? raw : new Uint8Array(raw), n = Math.ceil(b.length / 48), p;
    for (var i = 0; i < n; i++) {
      var req = [12, slot || 0, i | (i === n - 1 ? 0x80 : 0)].concat(Array.prototype.slice.call(b.subarray(i * 48, i * 48 + 48)));
      p = (await this.link.call(CMD.TWIN, req)).payload;
      if (p[0] === 2 && p.length >= 3) throw new FrameError("twin import: the K2 refused the record: " + name(TWIN_IMPORT_DEC, p[2]));
      twinOk(p, 3, "import");
    }
    return { seq: p[1], replaced: !!p[2] };
  };
  K2Remote.prototype.twinInlineStatus = async function () {
    return decodeTwinInlineStatus((await this.link.call(CMD.TWIN, [11, 0])).payload);
  };
  K2Remote.prototype.twinInlineStart = async function (o) {
    o = o || {};
    var flags = (o.confirm === false ? 0 : 2) | (o.dry ? 1 : 0);   // confirm: false never starts: it answers the refusal (the confirm is the last check)
    return decodeTwinInlineStart((await this.link.call(CMD.TWIN, [11, 1, flags].concat(twinNameBytes(o.name)))).payload);
  };
  K2Remote.prototype.twinInlineAbort = async function () {
    var p = twinOk((await this.link.call(CMD.TWIN, [11, 2])).payload, 2, "inline abort");
    return !!p[1];
  };

  // ---- PD limit (command 0x4E, k2_remote.py pd-limit; pd::LimState / LimWhy order) --------------------------------------------
  var LIM_STATES = ["off", "armed", "negotiating", "pending", "injected", "limited"];
  var LIM_WHYS = ["none", "turned off", "detached", "EPR is not covered", "too many lists", "the charger resets", "the sink resets",
                  "the sink ignores it", "not on this charger", "the charger refuses re-offers"];
  function decodePdLimit(p) {
    need(p, 48, "pd limit");
    var v = dv(p), out = { armed: !!p[0], state: name(LIM_STATES, p[1]), why: name(LIM_WHYS, p[2]), injections: p[3], rejects: p[4], ignores: p[5],
                           req_pos: p[7], limit_mw: v.getUint32(8, true), req_mw: v.getUint32(12, true), req_rdo: v.getUint32(16, true), forged: [] };
    for (var i = 0; i < Math.min(p[6], 7); i++) out.forged.push(v.getUint32(20 + 4 * i, true));
    return out;
  }
  // op 4 (pd::lim_pack): flags (1 Fixed, 2 PPS, 4 AVS, 8 keep the cut), per kind max mV / mA (0 = Max), the watt limit.
  function decodePdLimitConfig(p) {
    need(p, 17, "pd limit config");
    var v = dv(p), t = function (bit, o) { return { enabled: !!(p[0] & bit), max_mv: v.getUint16(o, true), max_ma: v.getUint16(o + 2, true) }; };
    return { fixed: t(1, 1), pps: t(2, 5), avs: t(4, 9), limit_mw: v.getUint32(13, true), keep_cut: !!(p[0] & 8) };
  }
  function pdLimitConfigBytes(c) {
    var b = [3, (c.fixed.enabled ? 1 : 0) | (c.pps.enabled ? 2 : 0) | (c.avs.enabled ? 4 : 0) | (c.keep_cut ? 8 : 0)];
    [c.fixed, c.pps, c.avs].forEach(function (t) { b.push(t.max_mv & 255, t.max_mv >> 8, t.max_ma & 255, t.max_ma >> 8); });
    var w = c.limit_mw >>> 0;
    b.push(w & 255, w >> 8 & 255, w >> 16 & 255, w >>> 24);
    return b;
  }
  K2Remote.prototype.pdLimit = async function () { return decodePdLimit((await this.link.call(CMD.PD_LIMIT, [0])).payload); };
  K2Remote.prototype.pdLimitConfig = async function () { return decodePdLimitConfig((await this.link.call(CMD.PD_LIMIT, [4])).payload); };
  // Arming resets a live link the sniffer cannot seed from (the remote's arm is the confirmation); Off undoes a held list the same way.
  K2Remote.prototype.pdLimitArm = async function (cfg) {
    return decodePdLimit((await this.link.call(CMD.PD_LIMIT, pdLimitConfigBytes(cfg), { timeoutMs: ACTION_TIMEOUT_MS })).payload);
  };
  K2Remote.prototype.pdLimitOff = async function () { return decodePdLimit((await this.link.call(CMD.PD_LIMIT, [2], { timeoutMs: ACTION_TIMEOUT_MS })).payload); };

  // ---- power guard (command 0x5F: bench supply, fuse, charge limit) --------------------------------------------------------
  // The status blocks' layout is in include/k2/core/remote_proto.hpp; tools/k2_guard.py is the reference decoder, and every
  // key and word here is its own (tests/test_k2guard.mjs holds the two together).
  var GUARD_OPS = { status: 0, "fuse-arm": 1, "fuse-off": 2, "fuse-reset": 3, "limit-arm": 4, "limit-off": 5, "supply-set": 6, "supply-off": 7, trace: 8 };
  var GUARD_WHICH = { fuse: 0, limit: 1, supply: 2 };
  var GUARD_RESULTS = ["ok", "busy (a test or a cut runs)", "bad value", "needs --confirm", "a fuse is tripped: fuse reset first", "no power monitor",
                       "a device is inline", "not on"];
  var GUARD_OWNERS = ["none", "k2-pd", "k2-fast-charge", "inline-pd", "inline-other"];
  var GUARD_CUTS = ["idle", "release", "detach", "fc-release", "clamp", "pause", "off", "at-5v", "alarm", "gave-up", "failed"];
  var GUARD_TRIPS = ["none", "over-voltage", "under-voltage", "over-current-fast", "over-current", "over-power"];
  var GUARD_FUSE_STATES = ["off", "armed", "tripped"];
  var GUARD_STOPS = ["none", "energy", "charge", "time", "tail", "user", "reboot", "fuse"];
  var GUARD_SUPPLY_STATES = ["off", "attach", "list", "set", "on"];
  var GUARD_MODES = ["none", "cv", "cc"];
  var GUARD_ENDS = ["none", "user", "no-source", "no-level", "refused", "list-changed", "source-reset", "contract-lost", "test-running", "host-gone",
                    "fuse", "no-monitor", "reboot", "charge-limit", "another-sink"];
  var GUARD_PDO_TYPES = ["unknown", "fixed", "battery", "variable", "pps", "avs"];
  var GUARD_SAMPLE_MS = 20;
  function guardName(table, i) { return i < table.length ? table[i] : "unknown-" + i; }
  function guardHead(p, v) {
    var flags = p[2];
    return { result: guardName(GUARD_RESULTS, p[1]), meter: !!(flags & 1), busy: !!(flags & 2), detached: !!(flags & 4), latched: !!(flags & 8),
             contract: !!(flags & 16), owner: guardName(GUARD_OWNERS, p[3]), cut: guardName(GUARD_CUTS, p[4]), resets: p[5],
             cut_ms: v.getUint16(6, true), mv: v.getUint16(8, true), ma: v.getUint16(10, true) };
  }
  function decodeGuardFuse(p) {
    need(p, 40, "fuse block");
    var v = dv(p), d = guardHead(p, v), w = function (i) { return v.getUint16(20 + 2 * i, true); };
    d.state = guardName(GUARD_FUSE_STATES, p[12]); d.why = guardName(GUARD_TRIPS, p[13]); d.retries_done = p[14];
    d.retry_waiting = !!(p[15] & 1); d.ended_by_reboot = !!(p[15] & 2); d.supply_fuse_tripped = !!(p[15] & 4);
    d.cfg = { ov_mv: w(0), uv_mv: w(1), oc_ma: w(2), op_mw: w(3) * 100, delay_ms: w(4), blank_ms: w(5), fast_pct: p[17],
              inverse: !!(p[16] & 1), inline_reset: !!(p[16] & 2), retries: p[18], retry_s: p[19] };
    d.trip_mv = w(6); d.trip_ma = w(7); d.over_ms = w(8); d.gap_ms = w(9);
    d.reaction_ms = Math.max(GUARD_SAMPLE_MS, d.gap_ms);
    return d;
  }
  function decodeGuardLimit(p) {
    need(p, 52, "limiter block");
    var v = dv(p), d = guardHead(p, v), u = function (at) { return v.getUint32(at, true); }, w = function (at) { return v.getUint16(at, true); };
    d.on = !!p[12]; d.why = guardName(GUARD_STOPS, p[13]); d.peak_seen = !!p[14];
    d.cfg = { mwh: u(16), mah: u(20), secs: u(24), tail_ma: w(28), start_ma: w(30), tail_s: w(32), inline_reset: !!(p[34] & 2) };
    d.uwh = u(36); d.uah = u(40); d.secs = u(44); d.tail_ms = u(48);
    return d;
  }
  function decodeGuardSupply(p) {
    need(p, 56, "supply block");
    var v = dv(p), d = guardHead(p, v), w = function (at) { return v.getUint16(at, true); };
    d.state = guardName(GUARD_SUPPLY_STATES, p[12]); d.mode = guardName(GUARD_MODES, p[13]); d.end = guardName(GUARD_ENDS, p[14]);
    d.pos = p[15]; d.type = guardName(GUARD_PDO_TYPES, p[16]); d.trip = guardName(GUARD_TRIPS, p[17]); d.epr = !!p[18];
    d.set_mv = w(20); d.set_ma = w(22); d.goal_mv = w(24); d.req_mv = w(26); d.trim_mv = v.getInt16(28, true); d.walk_mv = w(30);
    ["requests", "settle_ms", "step_mv", "min_mv", "max_mv", "level_ma", "ovp_mv", "ocp_ma", "trip_mv", "trip_ma", "over_ms", "gap_ms"]
      .forEach(function (k, i) { d[k] = w(32 + 2 * i); });
    return d;
  }
  var GUARD_DECODE = { fuse: decodeGuardFuse, limit: decodeGuardLimit, supply: decodeGuardSupply };
  // Little-endian u16 / u32 fields; a value out of range is refused here, never wrapped.
  function guardPack(fields) {
    var out = [];
    fields.forEach(function (f) {
      var size = f[0], v = Math.round(f[1]);
      if (!(v >= 0 && v < Math.pow(256, size))) throw new RangeError("value out of range");
      for (var i = 0; i < size; i++, v = Math.floor(v / 256)) out.push(v % 256);
    });
    return out;
  }
  // o: {ov_mv, uv_mv, oc_ma, op_mw, delay_ms}; a rule left out (0) is off. Alarm only behind a device, no retries (no confirm).
  function guardFuseBytes(o) {
    return guardPack([[1, 0], [1, 150], [1, 0], [1, 10], [2, o.ov_mv || 0], [2, o.uv_mv || 0], [2, o.oc_ma || 0], [2, (o.op_mw || 0) / 100],
                      [2, o.delay_ms || 100], [2, 500]]);
  }
  // o: {mwh, mah, secs, tail_ma}: the first to be reached stops the output; the tail counts once 1 A stood for 2 s.
  function guardLimitBytes(o) {
    return guardPack([[4, o.mwh || 0], [4, o.mah || 0], [4, o.secs || 0], [2, o.tail_ma || 0], [2, 1000], [2, 60], [1, 0], [1, 0]]);
  }
  K2Remote.prototype.guard = async function (which) {
    return GUARD_DECODE[which]((await this.link.call(CMD.GUARD, [GUARD_OPS.status, GUARD_WHICH[which]])).payload);
  };
  // One op and its answered status block. A refusal is an error: "needs --confirm" as NEED_CONFIRM, the rest with their words.
  K2Remote.prototype.guardOp = async function (which, op, args, what) {
    var p = (await this.link.call(CMD.GUARD, [GUARD_OPS[op]].concat(args || []))).payload, d = GUARD_DECODE[which](p);
    if (d.result === "ok") return d;
    var needs = d.result === "needs --confirm", e = new RemoteError(needs ? STATUS.NEED_CONFIRM : STATUS.BAD_ARG, CMD.GUARD);
    if (!needs) e.message = what + " refused: " + d.result;
    throw e;
  };
  // Above 5 V and above the setpoint in force the K2 wants confirm (the caller asked the user).
  K2Remote.prototype.guardSupplySet = async function (mv, ma, confirm) {
    return this.guardOp("supply", "supply-set", [confirm ? 1 : 0].concat(guardPack([[2, mv], [2, ma]])), "Supply on");
  };
  K2Remote.prototype.guardSupplyOff = async function () { return this.guardOp("supply", "supply-off", [], "Supply off"); };
  K2Remote.prototype.guardFuseArm = async function (o) { return this.guardOp("fuse", "fuse-arm", [0].concat(guardFuseBytes(o)), "Fuse arm"); };
  K2Remote.prototype.guardFuseOff = async function () { return this.guardOp("fuse", "fuse-off", [], "Fuse off"); };
  K2Remote.prototype.guardFuseReset = async function () { return this.guardOp("fuse", "fuse-reset", [], "Fuse reset"); };
  K2Remote.prototype.guardLimitArm = async function (o) { return this.guardOp("limit", "limit-arm", [0].concat(guardLimitBytes(o)), "Charge limit"); };
  K2Remote.prototype.guardLimitOff = async function () { return this.guardOp("limit", "limit-off", [], "Charge limit off"); };
  // The samples around the last trip, read in chunks: {trip_point (1-based, 0 = none), points: [{mv, ma, dt_ms}]}.
  K2Remote.prototype.guardTrace = async function () {
    var pts = [], n = 1, trip = 0;
    while (pts.length < n) {
      var p = (await this.link.call(CMD.GUARD, [GUARD_OPS.trace, pts.length])).payload, v = dv(p), k = p[2];
      need(p, 3 + 6 * k, "trace");
      n = p[0]; trip = p[1];
      if (!k) break;
      for (var i = 0; i < k; i++) pts.push({ mv: v.getUint16(3 + 6 * i, true), ma: v.getUint16(5 + 6 * i, true), dt_ms: v.getUint16(7 + 6 * i, true) });
    }
    return { trip_point: trip, points: pts };
  };

  // ---- battery recorder (command 0x58, tools/battery_rec.py) -----------------------------------------------------------------
  var BAT_STATES = ["idle", "measuring", "between", "done"], BAT_MODES = ["charge", "discharge", "round-trip"], BAT_WIRINGS = ["same-port", "moved"];
  var BAT_RESULTS = ["ok", "busy", "no-monitor", "bad-arg", "not-now", "no-run", "not-newest"], BAT_KINDS = ["charge", "discharge"];
  var BAT_ENDS = ["running", "auto", "manual", "lost"], BAT_RUN_STATES = ["measuring", "between", "done"];
  function decodeBatteryStatus(p) {
    need(p, 40, "battery status");
    var v = dv(p), eff = v.getUint16(36, true);
    return { state: name(BAT_STATES, p[0]), mode: name(BAT_MODES, p[1]), wiring: name(BAT_WIRINGS, p[2]), phases: p[3], result: name(BAT_RESULTS, p[4]),
             write_failed: !!(p[5] & 1), unwritten: !!(p[5] & 2), monitor: !!(p[5] & 4), efficiency_final: !!(p[5] & 8), empty: !!(p[5] & 16),
             id: v.getUint16(6, true), end_ma: v.getUint16(8, true), end_s: v.getUint16(10, true), run_s: v.getUint32(12, true), phase_s: v.getUint32(16, true),
             in_uwh: v.getUint32(20, true), out_uwh: v.getUint32(24, true), in_uah: v.getUint32(28, true), out_uah: v.getUint32(32, true),
             efficiency_permille: eff === 0xFFFF ? null : eff, runs_stored: p[38], next_wiring: name(BAT_WIRINGS, p[39]) };
  }
  // A run record (battery_rec.decode_record, versions 1 and 2) without the curve's per-point phase split checks the reader skips.
  function decodeBatteryRecord(raw) {
    var b = raw instanceof Uint8Array ? raw : new Uint8Array(raw), bad = function (w) { throw new FrameError("battery record " + w); };
    if (b.length < 3 || b[0] !== 0x42 || b[1] !== 0x52) bad("magic");
    var ver = b[2], size = ver === 1 ? 246 : ver === 2 ? 250 : 0;
    if (!size) bad("version " + ver);
    if (b.length !== size) bad("length");
    var v = dv(b);
    if (crc16ccitt(b, size - 2) !== v.getUint16(size - 2, true)) bad("crc");
    var flag = ver === 1 ? 0 : 0x80, np = b[5] & 3, pts = b[14], split = b[15], iv = v.getUint16(12, true);
    if (np > 2 || pts > 60) bad("counts");
    var o = { version: ver, id: v.getUint16(6, true), mode: name(BAT_MODES, b[3] & 15), wiring: name(BAT_WIRINGS, b[3] >> 4), state: name(BAT_RUN_STATES, b[4] & ~flag),
              resumes: b[5] >> 2, gap_s: ver >= 2 ? v.getUint32(size - 6, true) : 0, end_ma: v.getUint16(8, true), end_s: v.getUint16(10, true),
              phases: [], curve_interval_s: iv, curve: [] };
    for (var i = 0; i < np; i++) {
      var at = 16 + 24 * i, kind = name(BAT_KINDS, b[at] & ~flag), ph = { kind: kind, end: name(BAT_ENDS, b[at + 1]), gaps: v.getUint16(at + 2, true), time_s: v.getUint32(at + 4, true),
               in_uwh: v.getUint32(at + 8, true), out_uwh: v.getUint32(at + 12, true), in_uah: v.getUint32(at + 16, true), out_uah: v.getUint32(at + 20, true) };
      if (ver === 1 && (kind === "charge" ? ph.out_uwh > ph.in_uwh : ph.in_uwh > ph.out_uwh)) {
        var t = ph.in_uwh; ph.in_uwh = ph.out_uwh; ph.out_uwh = t; t = ph.in_uah; ph.in_uah = ph.out_uah; ph.out_uah = t;
      }
      o.phases.push(ph);
    }
    for (i = 0; i < pts; i++) {
      var q = 64 + 3 * i, cur = b[q + 1] >> 4 | b[q + 2] << 4;
      if (cur & 0x800) cur -= 0x1000;
      o.curve.push({ t_s: i * iv, phase: split !== 0xFF && i >= split ? 1 : 0, mv: (b[q] | (b[q + 1] & 15) << 8) * 10, ma: cur * 4 });
    }
    var tot = { in_uwh: 0, out_uwh: 0, in_uah: 0, out_uah: 0, time_s: 0 };
    o.phases.forEach(function (p) { Object.keys(tot).forEach(function (k) { tot[k] += p[k]; }); });
    o.totals = tot;
    var fin = o.mode === "round-trip" && np === 2 && o.phases[1].end !== "running" && o.phases[1].end !== "lost" && tot.in_uwh > 0;
    var ratio = function (a, c) { return Math.min(Math.floor((a * 1000 + Math.floor(c / 2)) / c), 0xFFFE); };
    o.efficiency_permille = fin ? ratio(tot.out_uwh, tot.in_uwh) : null;
    o.charge_ratio_permille = fin && tot.in_uah ? ratio(tot.out_uah, tot.in_uah) : null;
    return o;
  }
  K2Remote.prototype.battery = async function () { return decodeBatteryStatus((await this.link.call(CMD.BATTERY, [0])).payload); };
  K2Remote.prototype.batteryStart = async function (mode, wiring) {
    var m = BAT_MODES.indexOf(mode || "charge"), w = BAT_WIRINGS.indexOf(wiring || "same-port");
    if (m < 0) throw new RangeError("unknown battery mode: " + mode);
    if (w < 0) throw new RangeError("unknown battery wiring: " + wiring);
    return decodeBatteryStatus((await this.link.call(CMD.BATTERY, [1, m, w])).payload);
  };
  K2Remote.prototype.batteryEnd = async function () { return decodeBatteryStatus((await this.link.call(CMD.BATTERY, [2])).payload); };
  K2Remote.prototype.batteryNext = async function () { return decodeBatteryStatus((await this.link.call(CMD.BATTERY, [3])).payload); };
  K2Remote.prototype.batteryFinish = async function () { return decodeBatteryStatus((await this.link.call(CMD.BATTERY, [4])).payload); };
  K2Remote.prototype.batteryList = async function () {
    var p = (await this.link.call(CMD.BATTERY, [6])).payload;
    need(p, 1, "battery list"); need(p, 1 + 2 * p[0], "battery list");
    var v = dv(p), out = [];
    for (var i = 0; i < p[0]; i++) out.push(v.getUint16(1 + 2 * i, true));
    return out;
  };
  // One run record (id 0 = the run in RAM), read in pieces; null when the K2 holds no such run.
  K2Remote.prototype.batteryRecord = async function (id) {
    var out = [], total = -1;
    while (total < 0 || out.length < total) {
      var p = (await this.link.call(CMD.BATTERY, [7, id & 255, id >> 8, out.length & 255, out.length >> 8])).payload;
      need(p, 5, "battery read");
      total = p[2] | p[3] << 8;
      need(p, 5 + p[4], "battery read");
      if (!p[4]) break;
      for (var i = 0; i < p[4]; i++) out.push(p[5 + i]);
    }
    return out.length ? decodeBatteryRecord(new Uint8Array(out)) : null;
  };

  // Charger report cards (command 0x62), read-only here; rename and delete live in k2_remote.py cards. A card's
  // payload grew with the formats (162 bytes in v4, 214 in v9, 250 in v10) and is read as 48 byte chunks
  // (include/k2/chargertest/report_card.hpp; tools/report_card.py and docs/site/r/card.js decode all of it).
  var CARD_LEVELS = [undefined, "light", "deep", "old"];   // charger_test::Level 1..3 (0 = Medium has no key, as k2_remote)
  var CARD_STATES = ["Setup", "Verify 5V", "Negotiating", "Hold", "Return to 5V", "Complete", "Stopped", "UNSAFE: unplug source", "Detach charger", "Initializing...", "SVOOC ceiling", "PD spec"];
  var CARD_ERRS = ["ok", "invalid", "not found", "flash error", "full", "a protocol scan is running"];
  var CARD_CHUNKS = 6;   // v10: 250 bytes / 48 = 5.2 -> 6 chunks (the summary below only reads the header, older firmwares send fewer)
  function cardsOk(p, what) {
    need(p, 1, what);
    if (p[0]) {
      var e = new RemoteError(STATUS.BAD_ARG, CMD.CARDS, p);
      e.message = what + ": " + (CARD_ERRS[p[0]] || p[0]);
      throw e;
    }
    return p;
  }
  function u32(p, i) { return (p[i] | (p[i + 1] << 8) | (p[i + 2] << 16) | (p[i + 3] << 24)) >>> 0; }
  // The header and the verdict counts of one card payload (what the dashboard lists).
  // The card's protocol groups in payload order (verdict byte at 56 + 4 * g; docs/site/r/card.js GROUPS).
  var CARD_GROUPS = ["PD", "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO"];
  function decodeCardSummary(b) {
    if (b.length < 144 || b.length > 250 || b[29] >= CARD_STATES.length) throw new FrameError("card payload is not a valid report card: length=" + b.length);
    var n = 34; while (n < 54 && b[n]) n++;   // the name is 20 bytes; 54 and 55 are pdp_w and the name_auto flag (format 2 on)
    var cnt = { pass: 0, fail: 0, skip: 0 }, groups = [];   // groups: the ones that ran (pass or fail)
    for (var g = 0; g < 12; g++) {
      var v = b[56 + 4 * g] >> 6;
      if (v === 1) cnt.pass++; else if (v === 2) cnt.fail++; else if (v === 3) cnt.skip++;
      if (v === 1 || v === 2) groups.push(CARD_GROUPS[g]);
    }
    var s = { no: u16(b, 8), name: String.fromCharCode.apply(null, Array.prototype.slice.call(b, 34, n)), fp: u32(b, 0),
             vid: u16(b, 4), pid: u16(b, 6), runs: u16(b, 10), pdos: b[27], state: CARD_STATES[b[29]],
             pass: cnt.pass, fail: cnt.fail, skip: cnt.skip, groups: groups, pdp_w: b[33] >= 2 ? b[54] : 0, name_auto: b[33] >= 2 && !!(b[55] & 1) && n > 34 };
    var lvl = b[33] >= 8 && b.length >= 198 ? CARD_LEVELS[b[197]] : undefined;   // the run level (report_card.py LEVELS; 0 Medium: no key)
    if (lvl) s.level = lvl;
    return s;
  }
  K2Remote.prototype.cardsList = async function () {
    var p = cardsOk((await this.link.call(CMD.CARDS, [0])).payload, "cards list");
    need(p, 3, "cards list"); need(p, 3 + 2 * p[2], "cards list");
    var out = [];
    for (var i = 0; i < p[2]; i++) {
      var no = u16(p, 3 + 2 * i), raw = [];
      for (var k = 0; k < CARD_CHUNKS; k++) {
        var c = cardsOk((await this.link.call(CMD.CARDS, [1, no & 255, no >> 8, k])).payload, "cards get");
        need(c, 2, "cards get");
        raw = raw.concat(Array.prototype.slice.call(c, 2));
      }
      out.push(decodeCardSummary(raw));
    }
    return out;
  };
  // CARDS op 7 (1.4 on): the card's Deep block (report_card_deep.hpp: bits u16 then the stream; docs/site/r/deep.js decodes it),
  // 48-byte chunks as op 5. null when the card has none or the firmware predates the op.
  K2Remote.prototype.cardsDeep = async function (no) {
    var raw = [], k = 0;
    for (;;) {
      var p;
      try { p = (await this.link.call(CMD.CARDS, [7, no & 255, (no >> 8) & 255, k])).payload; }
      catch (e) { if (e instanceof RemoteError && e.status !== STATUS.BUSY) return k === 0 ? null : new Uint8Array(raw); throw e; }
      need(p, 1, "cards deep");
      if (p[0]) return k === 0 ? null : new Uint8Array(raw);
      need(p, 2, "cards deep");
      raw = raw.concat(Array.prototype.slice.call(p, 2));
      if (raw.length >= 2) {
        var nbits = raw[0] | (raw[1] << 8);
        if (raw.length >= 2 + ((nbits + 7) >> 3)) return new Uint8Array(raw.slice(0, 2 + ((nbits + 7) >> 3)));
      }
      if (p.length - 2 < 48) return new Uint8Array(raw);
      k++;
    }
  };
  K2Remote.prototype.cardsSteps = async function (no) {
    var raw = [], k = 0;
    for (;;) {
      var p = (await this.link.call(CMD.CARDS, [5, no & 255, (no >> 8) & 255, k])).payload;
      need(p, 1, "cards steps");
      if (p[0]) return k === 0 ? null : new Uint8Array(raw);
      need(p, 2, "cards steps");
      raw = raw.concat(Array.prototype.slice.call(p, 2));
      if (raw.length >= 2) {
        var nbits = raw[0] | (raw[1] << 8);
        if (raw.length >= 2 + ((nbits + 7) >> 3)) return new Uint8Array(raw.slice(0, 2 + ((nbits + 7) >> 3)));
      }
      if (p.length - 2 < 48) return new Uint8Array(raw);
      k++;
    }
  };
  // CARDS op 8: what a card part was made with (include/k2/chargertest/provenance.hpp; tools/report_card.py decode_prov): the 30-byte
  // record, then a spoof's name. -> {fw: "1.4.2-3-abcd1234" | null, cable_seen: {kind, vid, pid, vdos, max_current_a, max_voltage_v,
  // max_power_w, epr, active, speed, name, spoof_id, clone}}; null for a record of another layout.
  var CABLE_SEEN = ["not-read", "emarker", "no-emarker", "spoof"];
  var CABLE_SPEEDS = ["USB 2.0 (480M)", "USB 3.2 Gen1 (5G)", "USB 3.2 Gen2 (10G)", "USB4 Gen3 (40G)", "USB4 Gen4 (80G)", "Thunderbolt (40G)"];
  // emrec builtin_info labels by id (report_card.py PROV_BUILTINS): the PD Spec blob's tail sends no name beside the record
  var PROV_BUILTINS = { 0: "generic 20V 5A", 1: "EPR 50V 5A", 2: "Xiaomi 6A", 3: "OnePlus 100W", 4: "OnePlus 100W",
                        8: "Lenovo 135W", 9: "Lenovo 140W", 10: "Lenovo 150W", 11: "Lenovo 170W" };
  function decodeProv(b) {
    if (b.length < 30 || b[0] !== 1 || (b[1] & 0xC0) || b[26] >= CABLE_SPEEDS.length) return null;
    var f = b[1], hex = ("0000000" + u32(b, 8).toString(16)).slice(-8), it = b[5] | (b[6] << 8) | (b[7] << 16);
    var fw = f & 32 ? b[2] + "." + b[3] + "." + b[4] + "-" + it + "-" + hex + (f & 16 ? "-dirty" : "") : null;
    var kind = CABLE_SEEN[f & 3], known = kind === "emarker" || kind === "spoof", a = b[24], v = b[25], vdo2 = u32(b, 20);
    var name = String.fromCharCode.apply(null, Array.prototype.slice.call(b, 30));
    return { fw: fw, cable_seen: {
      kind: kind, vid: known ? u16(b, 12) : null, pid: known ? u16(b, 14) : null,
      vdos: known ? [u32(b, 16)].concat(vdo2 ? [vdo2] : []) : [],
      max_current_a: known ? a : null, max_voltage_v: known ? v : null,
      max_power_w: known ? (a >= 5 ? (v >= 48 ? 240 : 100) : 60) : null,   // the e-marker's power class (pd.cpp parse_emarker)
      epr: !!(f & 8), active: !!(f & 4), speed: known ? CABLE_SPEEDS[b[26]] : null,
      name: kind === "spoof" ? (name || (b[27] ? PROV_BUILTINS[b[27] - 1] || null : null)) : null,
      spoof_id: kind === "spoof" && b[27] ? b[27] - 1 : null, clone: kind === "spoof" && !b[27] ? u16(b, 28) : null } };
  }
  // CARDS op 9: the charger's Discover Identity of the card's test (include/k2/chargertest/list_tag.hpp kSideIdent; tools/report_card.py
  // decode_ident, the same object): {outcome, vdos, vid, pid, xid, bcd, ufp, dfp, certified}; null for a record of another layout.
  var IDENT_OUTCOMES = ["none", "ack", "nak", "busy", "not-supported", "reject", "wait", "no-reply", "tx-fail", "reset", "stopped", "not-asked", "resumed"];
  var IDENT_UFP = { 1: "PDUSB hub", 2: "PDUSB peripheral", 3: "PSD", 5: "alternate mode adapter" };
  var IDENT_DFP = { 1: "PDUSB hub", 2: "PDUSB host", 3: "power brick" };
  function identType(t, v) { return v ? (t[v] || "reserved (" + v + ")") : null; }
  function identFields(v) {
    var n = v.length, h = n ? v[0] >>> 0 : null;
    return { vid: h === null ? null : h & 0xFFFF, pid: n >= 3 ? v[2] >>> 16 : null, xid: n >= 2 ? v[1] >>> 0 : null,
             bcd: n >= 3 ? v[2] & 0xFFFF : null, ufp: h === null ? null : identType(IDENT_UFP, (h >>> 27) & 7),
             dfp: h === null ? null : identType(IDENT_DFP, (h >>> 23) & 7), certified: n >= 2 ? v[1] !== 0 : null };
  }
  function decodeIdent(b) {
    if (b.length < 28 || b[0] !== 1 || b[1] < 1 || b[1] >= IDENT_OUTCOMES.length || b[2] > 6 || (b[2] && b[1] !== 1)) return null;
    var vdos = [];
    for (var i = 0; i < b[2]; i++) vdos.push(u32(b, 4 + 4 * i));
    return Object.assign({ outcome: IDENT_OUTCOMES[b[1]], vdos: vdos }, identFields(vdos));
  }
  K2Remote.prototype.cardsIdent = async function (no) {
    var p;
    try { p = (await this.link.call(CMD.CARDS, [9, no & 255, (no >> 8) & 255])).payload; }
    catch (e) { if (e instanceof RemoteError && e.status !== STATUS.BUSY) return null; throw e; }
    if (!p.length || p[0]) return null;
    return decodeIdent(p.subarray ? p.subarray(1) : p.slice(1));
  };
  // part 0: the charger test's, 1: the PD Spec section's. null when the part has none or the firmware predates the op.
  K2Remote.prototype.cardsProv = async function (no, part) {
    var p;
    try { p = (await this.link.call(CMD.CARDS, [8, no & 255, (no >> 8) & 255, part ? 1 : 0])).payload; }
    catch (e) { if (e instanceof RemoteError && e.status !== STATUS.BUSY) return null; throw e; }
    if (!p.length || p[0]) return null;
    return decodeProv(p.subarray ? p.subarray(1) : p.slice(1));
  };
  // target: "status" | "off" | saved-cable id | "builtin:N" (a built-in cable, N 0..4 or 8..11: generic, EPR 50V, Xiaomi 6A, 3 = retired alias of 4, OnePlus, 8..11 = Lenovo 135W/140W/150W/170W)
  K2Remote.prototype.emSpoof = async function (target) {
    var bi = typeof target === "string" ? /^builtin:(\d+)$/.exec(target) : null;
    if (typeof target === "string" && target.indexOf("builtin:") === 0 && !(bi && (+bi[1] <= 4 || (+bi[1] >= 8 && +bi[1] <= 11))))
      throw new RangeError("built-in cable id must be 0..4 or 8..11");
    var b = target === "status" ? [5, 0] : target === "off" ? [5, 2] : bi ? [5, 3, +bi[1]] : [5, 1, target & 255, target >> 8];
    return decodeEmSpoof((await this.link.call(CMD.EM_LIB, b)).payload);
  };

  // e-marker learn and the unmatched-request log (EM_LIB ops 6 and 7). Mirrors cmd_emlearn / cmd_emunmatched in k2_remote.py.
  var LEARN_OUTCOMES = ["none", "learned", "no-identity", "aborted", "acked-no-answer"];
  var LEARN_STEPS = ["identity", "svids", "modes", "seed", "sweep"];
  var LEARN_POLICIES = ["ignore", "nak", "not-supported"];
  function words(p, at, n) { var o = []; for (var i = 0; i < n; i++) o.push(u32(p, at + 4 * i)); return o; }
  function decodeLearnSummary(p) {
    emOk(p, "emarker learn"); need(p, 13, "emarker learn");   // 17 bytes with the answered tail, 19 with the read tail, 20 with the pull-down verdict
    var ans = decodeAnswered(p, 13), rd = decodeRead(p, 17);
    return { pull_down: decodePullDown(p, 19), read_mode: rd.read_mode, attached: rd.attached, acks: rd.acks, orientation: ans.orientation, header_rev: ans.header_rev, svdm: ans.svdm, attempt: ans.attempt, outcome: LEARN_OUTCOMES[p[1]] || String(p[1]), svids: p[2], probes: p[3], silent: p[4], truncated: !!(p[5] & 1),
             logFull: !!(p[5] & 2), entries: p[6], rows: p[7], unmatchedPolicy: LEARN_POLICIES[p[8]] || String(p[8]),
             vid: u16(p, 9), pid: u16(p, 11) };
  }
  function decodeLearnEntry(p) {
    emOk(p, "emarker learn entry"); need(p, 9, "emarker learn entry"); need(p, 9 + 4 * (p[4] + p[6]), "emarker learn entry");
    return { i: p[1], step: LEARN_STEPS[p[2]] || String(p[2]), specRev: p[3], got: !!p[5], replyHeader: u16(p, 7),
             request: words(p, 9, p[4]), reply: words(p, 9 + 4 * p[4], p[6]) };
  }
  function decodeUnmatched(p) {
    emOk(p, "emarker unmatched"); need(p, 4, "emarker unmatched");
    var o = { total: u16(p, 1), held: p[3] };
    if (p.length > 4) { need(p, 8 + 4 * p[5], "emarker unmatched"); o.sop = p[4] === 1 ? "SOP'" : p[4] === 2 ? "SOP''" : String(p[4]); o.header = u16(p, 6); o.words = words(p, 8, p[5]); }
    return o;
  }
  // seeds: [{svid, cmd, vdos: [..]}] or, for an exact VDM header word, [{hdr: 0x22D9A11F, vdos: [..]}]; at most 4, up to 6
  // VDOs each, and the options of all of them must fit one request frame (57 bytes). The K2 blocks for seconds while it runs.
  K2Remote.prototype.emLearn = async function (seeds, sweep, confirm) {
    seeds = seeds || [];
    if (seeds.length > 4) throw new RangeError("at most 4 seeds");
    var b = [6, 1, (sweep ? 1 : 0) | (confirm ? 2 : 0), seeds.length];
    seeds.forEach(function (s) {
      var v = s.vdos || [], raw = s.hdr !== undefined;
      if (raw ? !(s.hdr >= 0 && s.hdr <= 0xFFFFFFFF && v.length <= 6) : !(s.svid >= 0 && s.svid <= 0xFFFF && s.cmd >= 0 && s.cmd <= 31 && v.length <= 6)) throw new RangeError("seed: SVID 16 bit, cmd 0..31 (or a 32-bit header), at most six VDOs");
      if (raw) b.push((s.hdr >>> 16) & 255, (s.hdr >>> 24) & 255, 255, v.length, s.hdr & 255, (s.hdr >>> 8) & 255);
      else b.push(s.svid & 255, s.svid >> 8, s.cmd, v.length);
      v.forEach(function (w) { b.push(w & 255, (w >>> 8) & 255, (w >>> 16) & 255, (w >>> 24) & 255); });
    });
    if (b.length - 4 > 57) throw new RangeError("the seeds take " + (b.length - 4) + " bytes, one request frame carries 57");
    var summary = decodeLearnSummary((await this.link.call(CMD.EM_LIB, b, { timeoutMs: 10000 })).payload);
    return this.emLearned(summary);
  };
  K2Remote.prototype.emLearned = async function (summary) {
    summary = summary || decodeLearnSummary((await this.link.call(CMD.EM_LIB, [6, 0])).payload);
    var entries = [];
    for (var i = 0; i < summary.entries; i++) entries.push(await this.emLearnEntry(i));
    return { summary: summary, entries: entries };
  };
  // A 7-word request plus a 7-word reply does not fit one response frame: the K2 sends the header with the words that fit,
  // and the rest from the word index in [6, 2, i, first].
  K2Remote.prototype.emLearnEntry = async function (i) {
    var p = (await this.link.call(CMD.EM_LIB, [6, 2, i])).payload;
    emOk(p, "emarker learn entry"); need(p, 9, "emarker learn entry");
    var total = p[4] + p[6], head = Array.prototype.slice.call(p, 0, 9), body = Array.prototype.slice.call(p, 9);
    while (body.length < 4 * total) {
      var more = (await this.link.call(CMD.EM_LIB, [6, 2, i, body.length >> 2])).payload;
      emOk(more, "emarker learn entry");
      if (more.length < 13) throw new Error("emarker learn entry " + i + ": the K2 sent " + (body.length >> 2) + " of " + total + " words");
      body = body.concat(Array.prototype.slice.call(more, 9));
    }
    return decodeLearnEntry(head.concat(body.slice(0, 4 * total)));
  };
  K2Remote.prototype.emLearnSave = async function () {
    var p = emOk((await this.link.call(CMD.EM_LIB, [6, 3])).payload, "emarker learn save"); need(p, 4, "emarker learn save");
    return { seq: u16(p, 1), existed: !!p[3] };
  };
  K2Remote.prototype.emUnmatched = async function () {
    var t = decodeUnmatched((await this.link.call(CMD.EM_LIB, [7, 255])).payload), entries = [];
    for (var i = 0; i < t.held; i++) entries.push(decodeUnmatched((await this.link.call(CMD.EM_LIB, [7, i])).payload));
    t.entries = entries;
    return t;
  };

  K2Remote.prototype.adcRaw = async function () { return decodeAdcRaw((await this.link.call(CMD.ADC_RAW)).payload); };

  // code 0..7 = ADC sample time 1.5 .. 239.5 cycles. Resolves with the statistics and all samples.
  K2Remote.prototype.ripple = function (code) {
    if (!(code >= 0 && code <= 7)) return Promise.reject(new RangeError("ripple sample-time code must be 0..7"));
    return this.link.call(CMD.RIPPLE, [code], { handler: rippleHandler(CMD.RIPPLE), timeoutMs: 3000 });
  };

  // CABLE_R (0x50) is retired in 1.4 (the cable resistance meter): the id stays reserved; nothing is sent.
  K2Remote.prototype.cableR = async function () { throw new Error("cable-r: removed in 1.4"); };
  K2Remote.prototype.identity = async function () { return decodeIdentity((await this.link.call(CMD.GET_IDENTITY)).payload); };
  // The classified USB link; `detail` and the verdict strings only on firmware that answers the detail request.
  K2Remote.prototype.usbLink = async function () {
    var r = decodeUsbLink((await this.link.call(CMD.USB_LINK)).payload);
    try {
      var d = decodeUsbDetail((await this.link.call(CMD.USB_LINK, [1])).payload);
      Object.assign(r, usbVerdict(r, d), { detail: d });
    } catch (e) { if (!(e instanceof RemoteError || e instanceof FrameError)) throw e; }
    return r;
  };

  // Active PD. Every call below can change what the source supplies: above 5 V the caller must have
  // asked the user to confirm (confirm = true); the K2 answers NEED_CONFIRM (5) otherwise.
  K2Remote.prototype.pdRequest = async function (pos, o) {
    o = o || {};
    var mv = o.mv || 0, ma = o.ma || 0;
    await this.link.call(CMD.PD_REQUEST, [pos, o.confirm ? 1 : 0, mv & 255, mv >> 8, ma & 255, ma >> 8]);
    return this.pdStatus();
  };
  K2Remote.prototype.pdReset = async function () { await this.link.call(CMD.PD_RESET); return this.pdStatus(); };
  K2Remote.prototype.pdRelease = async function () { await this.link.call(CMD.PD_RELEASE); return this.pdStatus(); };
  // STOP: [active mask (1 test, 2 fc, 4 pd, 8 spoof), vbus_mv i32 LE (-1 = monitor not ready), fc_release_busy].
  var STOP_ACTIVE = [[1, "test"], [2, "fc"], [4, "pd"], [8, "spoof"]];
  function decodeStop(p) {
    need(p, 6, "stop");
    return { active: STOP_ACTIVE.filter(function (a) { return p[0] & a[0]; }).map(function (a) { return a[1]; }),
             active_mask: p[0], vbus_mv: dv(p).getInt32(1, true), fc_release_busy: !!p[5] };
  }
  // One call back to 5 V and idle: cancels a charger test, stops FC, releases PD, disarms a spoof. No confirm.
  K2Remote.prototype.stop = async function () { return decodeStop((await this.link.call(CMD.STOP)).payload); };
  // LEASE (the host dead-man lease): [armed, left_s u16 LE, length_s u16 LE, ended]. Any request refreshes a running lease,
  // so the page's own poll loop keeps it alive; this call is the readout and the length setter. No confirm (it can only
  // shorten or lengthen the wait before a stop).
  var LEASE_MAX_S = 600;
  var LEASE_ENDED = ["none", "expired", "host gone", "released", "settled", "test running"];
  function decodeLease(p) {
    need(p, 6, "lease");
    return { armed: !!p[0], left_s: p[1] | (p[2] << 8), length_s: p[3] | (p[4] << 8),
             ended: p[5] < LEASE_ENDED.length ? LEASE_ENDED[p[5]] : String(p[5]) };
  }
  // seconds undefined = status; 0 = the default length (30 s); above 600 is refused here (the K2 answers BAD_ARG too).
  K2Remote.prototype.lease = async function (seconds) {
    var payload = [0];
    if (seconds !== undefined) {
      if (!(seconds >= 0 && seconds <= LEASE_MAX_S)) throw new RangeError("lease seconds must be 0.." + LEASE_MAX_S);
      payload = [1, seconds & 255, (seconds >> 8) & 255];
    }
    return decodeLease((await this.link.call(CMD.LEASE, payload)).payload);
  };
  // Default target 5 V. Above 5 V the K2 answers NEED_CONFIRM unless o.confirm is set (the caller asked the user,
  // like pdRequest); it refuses outright (BAD_ARG + inline, BUSY) while a sink is attached inline or a run owns the ports.
  K2Remote.prototype.pdAttach = async function (target_mv, target_ma, o) {
    target_mv = target_mv || 5000;
    target_ma = target_ma || 0;
    var confirm = !!(o && o.confirm);
    // A level the charger does not offer, or above the K2's ceiling, is refused by the K2 (result not-offered): nothing is lowered.
    if (!(target_mv >= 0 && target_mv <= 0xFFFF)) throw new RangeError("pdAttach: " + target_mv + " mV is not offered");
    var payload = [target_mv & 255, target_mv >> 8];
    if (target_ma > 0 || confirm) payload = payload.concat([target_ma & 255, target_ma >> 8]);
    if (confirm) payload.push(1);
    return decodePdTrigger((await this.link.call(CMD.PD_ATTACH, payload)).payload);
  };
  K2Remote.prototype.memory = async function () { return decodeMemory((await this.link.call(CMD.MEMORY)).payload); };
  K2Remote.prototype.fsCheck = async function () { return decodeFsCheck((await this.link.call(CMD.STORE, [STORE_OP_CHECK])).payload); };
  // the repack runs inside the request: seconds on a full volume
  K2Remote.prototype.fsScrub = async function () {
    return decodeFsScrub((await this.link.call(CMD.STORE, [STORE_OP_SCRUB], { timeoutMs: 15000 })).payload);
  };
  // Store op 8 (1.4 on): the saved log in 48-byte chunks: [8, off u16] -> off u16, total u16, n, data. Resolves to the bytes.
  var STORE_OP_READ_LOG = 8;
  K2Remote.prototype.savedLog = async function () {
    var out = [], total = 1;
    while (out.length < total) {
      var p = (await this.link.call(CMD.STORE, [STORE_OP_READ_LOG, out.length & 255, out.length >> 8])).payload;
      need(p, 5, "saved log");
      var v = dv(p);
      total = v.getUint16(2, true);
      if (v.getUint16(0, true) !== out.length || p[4] === 0) break;
      need(p, 5 + p[4], "saved log");
      out = out.concat(Array.prototype.slice.call(p, 5, 5 + p[4]));
    }
    return new Uint8Array(out);
  };
  // Store op 7: begin, 53-byte chunks at their offset, commit [total u32, path]; resolves to the fsput::Err name.
  K2Remote.prototype.fsPut = async function (path, bytes) {
    var self = this;
    async function op(p) { var r = (await self.link.call(CMD.STORE, [STORE_OP_PUT].concat(p))).payload; return PUT_ERRS[r[0]] || ("err " + r[0]); }
    var le32 = function (v) { return [v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255]; };
    var r = await op([0]);
    for (var off = 0; r === "ok" && off < bytes.length; off += 53) r = await op([1].concat(le32(off), Array.from(bytes.slice(off, off + 53))));
    if (r !== "ok") return r;
    return op([2].concat(le32(bytes.length), Array.from(new TextEncoder().encode(path))));
  };
  K2Remote.prototype.power = async function (o) { return decodePower((await this.link.call(CMD.POWER, powerSetBytes(o || {}))).payload); };
  K2Remote.prototype.match = async function () { return decodeMatch((await this.link.call(CMD.PD_MATCH)).payload); };
  K2Remote.prototype.pdStatus = async function () { return decodePdTrigger((await this.link.call(CMD.PD_TRIGGER_STATUS)).payload); };
  // op 0 = status, 1 = start, 2 = start with confirmation (a live sink is attached).
  K2Remote.prototype.identifyDevice = async function (op) {
    return decodeIdentifyProgress((await this.link.call(CMD.IDENTIFY_DEVICE, [op || 0])).payload);
  };
  // The status with its second part (full masks, dual-role reasons, SKEDB); an older firmware refuses op 3 and the first part stands alone.
  K2Remote.prototype.identifyStatus = async function () {
    var prog = await this.identifyDevice(0);
    try {
      var x = decodeIdentifyExt((await this.link.call(CMD.IDENTIFY_DEVICE, [ID_OP_EXT])).payload);
      for (var key in x) prog[key] = x[key];
    } catch (e) { if (!(e instanceof RemoteError || e instanceof FrameError)) throw e; /* refused: keep the first part */ }
    return prog;
  };
  // Starts the sequence, polls until it ends or timeoutMs passes, then reads the source identity.
  K2Remote.prototype.identifyRun = async function (o) {
    o = o || {};
    var prog = await this.identifyDevice(o.confirm ? 2 : 1), end = Date.now() + (o.timeoutMs || 8000);
    while ((prog.state === "running" || prog.state === "idle") && Date.now() < end) {
      await sleep(100);
      prog = await this.identifyDevice(0);
    }
    prog = await this.identifyStatus();
    return { identify: prog, identity: decodeIdentity((await this.link.call(CMD.GET_IDENTITY)).payload) };
  };

  // Feeds one PD message to the receive path; sop 0 = SOP, 1 = SOP', 2 = SOP''; `objects` = data object bytes.
  K2Remote.prototype.debugPdMsg = async function (sop, header, objects) {
    var body = Array.from(objects || []);
    await this.link.call(CMD.DEBUG_PD_MSG, [sop, header & 0xFF, header >> 8].concat(body));
  };
  K2Remote.prototype.debugLink = async function (on) { await this.link.call(CMD.DEBUG_LINK, [on ? 1 : 0]); };

  // op: "status" | "reset" | "scan" {confirm} | "trigger" {proto, mv, confirm}. Mirrors cmd_fc; allowInline overrides the load guard.
  K2Remote.prototype.fc = async function (op, o) {
    o = o || {};
    var payload = [FC_OP[op]];
    if (FC_OP[op] === undefined) throw new RangeError("unknown fc op " + op);
    if (op === "scan") {
      if (!o.confirm) throw new RangeError("The scan raises the output to 9 V. Confirm it.");
      payload.push(FC_CONFIRM | (o.allowInline ? FC_ALLOW_INLINE : 0));
    } else if (op === "trigger") {
      var pi = FC_PROTOS.indexOf(o.proto);
      if (pi < 0) throw new RangeError("unknown fast-charge protocol " + o.proto);
      if (!(o.mv > 0 && o.mv <= 0xFFFF)) throw new RangeError("bad voltage " + o.mv);
      if (o.mv > FC_SAFE_MV && !o.confirm) throw new RangeError(o.mv + " mV is above 5 V: confirm it");
      payload.push(pi, o.mv & 0xFF, o.mv >> 8, (o.confirm ? FC_CONFIRM : 0) | (o.allowInline ? FC_ALLOW_INLINE : 0));
    }
    return decodeFc((await this.link.call(CMD.FC, payload, { timeoutMs: 3000 })).payload);
  };

  // The VOOC monitor: on = undefined reads only, true / false switches the passive listener first (RAM only, the K2 never drives
  // D+/D-). Returns the summary with the command rows of pages 1 and 2 as v.cmds.
  K2Remote.prototype.voocMonitor = async function (on) {
    var head = [FC_OP_VOOC, 0];
    if (on !== undefined) head.push(on ? 1 : 0);
    var s = decodeVoocSummary((await this.link.call(CMD.FC, head, { timeoutMs: 3000 })).payload), cmds = [];
    for (var page = 1; page <= 2 && cmds.length < s.ncmds; page++)
      cmds = cmds.concat(decodeVoocRows((await this.link.call(CMD.FC, [FC_OP_VOOC, page], { timeoutMs: 3000 })).payload));
    s.cmds = cmds;
    return s;
  };

  // Section probe: true when the firmware answers fn(), false on "unknown command", else rethrows.
  K2Remote.prototype.probe = async function (fn) {
    try { await fn(); return true; } catch (e) { if (isUnknownCmd(e)) return false; throw e; }
  };

  // A remote press is a logical key (plus = next/down, minus = previous/up), never remapped by the device's
  // rotation or Rotate buttons setting.
  K2Remote.prototype.button = async function (nameOrIndex, ms) {
    ms = ms || SHORT_PRESS_MS;
    var b = typeof nameOrIndex === "number" ? nameOrIndex : BUTTONS[nameOrIndex];
    if (b === undefined) throw new RangeError("unknown button " + nameOrIndex);
    if (!(ms >= 30 && ms <= 10000)) throw new RangeError("press duration must be 30..10000 ms");
    // A previous press answers Busy until it ends: wait up to one press time plus a margin.
    await this.link.call(CMD.BUTTON, [b, ms & 0xFF, ms >> 8], { busyMs: ms + BUSY_MARGIN_MS });
    return { button: nameOrIndex, ms: ms };
  };

  // confirm=true sends [id, 1]: fc-scan (it raises VBUS above 5 V) refuses with NEED_CONFIRM until then.
  K2Remote.prototype.action = async function (nameOrIndex, confirm) {
    var a = typeof nameOrIndex === "number" ? nameOrIndex : ACTIONS[nameOrIndex];
    if (a === undefined) throw new RangeError("unknown action " + nameOrIndex);
    await this.link.call(CMD.ACTION, confirm ? [a, 1] : [a], { timeoutMs: ACTION_TIMEOUT_MS });
    if (a === ACTIONS.emarker) await this.emScanWait();
  };
  // Read cable runs stepped on the K2 (the action answers at once): wait until the session's em_scanning flag drops, so the
  // action still ends with the read and its CC cycle over. An older firmware (no session part) blocked already.
  K2Remote.prototype.emScanWait = async function (timeoutMs, pollMs) {
    var deadline = Date.now() + (timeoutMs || ACTION_TIMEOUT_MS);
    for (;;) {
      var s = await this.stateSession();
      if (!s || !s.flags.em_scanning) return;
      if (Date.now() >= deadline) throw new Error("action emarker: the read still runs");
      await new Promise(function (r) { setTimeout(r, pollMs || 50); });
    }
  };

  // Every K2 Settings row (decodeSettings). settingsSet writes one row the way the K2's Settings page does and resolves
  // the rows read back; NEED_CONFIRM (a USB mode that drops this session's transport) throws unless o.confirm.
  K2Remote.prototype.settings = async function () { return decodeSettings((await this.link.call(CMD.SETTINGS)).payload); };
  K2Remote.prototype.settingsSet = async function (key, value, o) {
    return decodeSettings((await this.link.call(CMD.SETTINGS, settingsSetBytes(key, value, o && o.confirm))).payload);
  };
  // Reset & re-read (ACTION 8): a live charger link gets a Hard Reset, so the firmware wants confirm; resolves the result word.
  K2Remote.prototype.linkReset = async function (confirm) {
    var p = (await this.link.call(CMD.ACTION, confirm ? [8, 1] : [8], { timeoutMs: ACTION_TIMEOUT_MS })).payload;
    return p.length ? name(LINK_RESET_RESULTS, p[0]) : "rescanning";
  };
  // The answers the K2 holds; both reads send nothing to the charger. null on a firmware without them.
  function olderNull(e) { if (e instanceof RemoteError && [STATUS.UNKNOWN_CMD, STATUS.BAD_LENGTH, STATUS.BAD_ARG].indexOf(e.status) >= 0) return null; throw e; }
  K2Remote.prototype.sourceInfo = async function () {
    try {
      var a = (await this.link.call(CMD.PD_REREAD, [REREAD_ANSWERS, 0])).payload, b = (await this.link.call(CMD.PD_REREAD, [REREAD_ANSWERS, 1])).payload;
      var p = new Uint8Array(a.length + b.length);
      p.set(a); p.set(b, a.length);
      return decodeSourceInfo(p);
    } catch (e) { return olderNull(e); }
  };
  K2Remote.prototype.ufcsInfo = async function () {
    try { return decodeUfcsInfo((await this.link.call(CMD.UFCS, [UFCS_INFO])).payload); } catch (e) { return olderNull(e); }
  };
  // Has the K2 ask the charger every question again (it attaches at 5 V first when there is no contract) and follows the run.
  // Resolves {state: "done" | "aborted" | "running" (still on after the wait), attach_failed}; a refusal rejects with Busy.
  K2Remote.prototype.askAgain = async function (sleepMs) {
    var self = this, read = async function (req) { var p = (await self.link.call(CMD.PD_REREAD, req)).payload; need(p, 9, "pd reread"); return p; };
    var p = await read([REREAD_EVERY, REREAD_MASK]), end = Date.now() + REREAD_FOLLOW_MS;
    while (p[0] === 1 && Date.now() < end) { await sleep(sleepMs === undefined ? 250 : sleepMs); p = await read([0]); }
    return { state: name(["idle", "running", "done", "aborted"], p[0]), attach_failed: !!(p[8] & 4) };
  };
  // Ask for 5A/EPR offers (ACTION 9): the K2 presents its EPR 50V 5A identity by a re-attach; resolves the start word (the outcome is
  // the offers read after it).
  K2Remote.prototype.eprRead = async function () {
    var p = (await this.link.call(CMD.ACTION, [9], { timeoutMs: ACTION_TIMEOUT_MS })).payload;
    return p.length ? name(EPR_READ_RESULTS, p[0]) : "started";
  };
  // BOOT_INFO (0x35) part 0: the K2B1 text, 48 bytes a request.
  K2Remote.prototype.bootInfo = async function () {
    var off = 0, total = null, text = "";
    while (total === null || off < total) {
      var p = (await this.link.call(CMD.BOOT_INFO, [0, off & 255, off >> 8])).payload;
      need(p, 6, "boot info");
      var n = p[5];
      need(p, 6 + n, "boot info");
      if (p[0] !== 0 || u16(p, 1) !== off) throw new FrameError("boot info: reply for a different window");
      total = u16(p, 3);
      for (var i = 0; i < n; i++) text += String.fromCharCode(p[6 + i]);
      off += n;
      if (!n) break;
    }
    return parseBootInfo(text);
  };
  K2Remote.prototype.setPage = async function (n) { await this.link.call(CMD.SET_PAGE, [n]); };
  K2Remote.prototype.debugPdos = async function (n) { await this.link.call(CMD.DEBUG_PDOS, [n]); };
  K2Remote.prototype.reboot = async function () { await this.link.call(CMD.REBOOT); };
  // Clears the app marker and resets into the bootloader. The caller must have asked the
  // user to confirm; the firmware additionally checks the magic payload.
  K2Remote.prototype.dfuEnter = async function () { await this.link.call(CMD.DFU_ENTER, DFU_MAGIC); };
  // Wipes the file system and the legacy stores, then the K2 enters DFU. The erase
  // blocks the firmware for seconds, so the answer is waited for up to 30 s. Resolves with the counts on
  // success; a failed erase or verify throws (the K2 then stays in the app, not in DFU).
  var WIPE_STATUS = ["Ok", "Refused", "Busy", "KeyFail", "ProgramError", "WriteProtect", "VerifyFailed"];
  function hex8(v) { return "0x" + ("00000000" + v.toString(16).toUpperCase()).slice(-8); }
  K2Remote.prototype.factoryWipe = async function () {
    var p = (await this.link.call(CMD.FACTORY_WIPE, FACTORY_WIPE_MAGIC, { timeoutMs: 30000 })).payload;
    need(p, 14, "factory wipe");
    var r = { err: p[0], sectors: u16(p, 1), erased: u16(p, 3), verified: u16(p, 5), failed: u16(p, 7),
              first_fail: u32(p, 9), status: name(WIPE_STATUS, p[13]) };
    if (r.err === 1) throw new Error("factory wipe: erase failed at " + hex8(r.first_fail) + " (" + r.status + ") after " +
      r.erased + " of " + r.sectors + " sectors; the K2 is NOT in DFU");
    if (r.err) throw new Error("factory wipe: " + r.failed + " sectors do not read blank (first " + hex8(r.first_fail) +
      "); the K2 is NOT in DFU");
    return r;
  };

  // ---- change events (EVENTS 0x10): the K2 says what changed instead of the page polling for it -------------------
  // events(op): 0 status, 1 arm / keepalive, 2 off -> {on, seq, was_on, supported}. Older firmware: RemoteError UNKNOWN_CMD.
  K2Remote.prototype.events = async function (op) {
    return decodeEvents((await this.link.call(CMD.EVENTS, [op === undefined ? 0 : op])).payload);
  };
  // onChange(fn): fn({bits: {cards, run, pdspec, contract, settings, cables, twins, resync}, mask, seq, lost}) for every
  // change the K2 reports. lost = a report was missed (seq gap) or the events had ended (timeout, K2 reboot): the caller
  // re-reads everything, as if every bit were set. Arms the events on the first listener and keeps them armed every 10 s;
  // resolves true when they are on, false when this link cannot have them (older firmware, the HTTP bridge): keep polling.
  K2Remote.prototype.onChange = async function (fn) {
    var ch = this._chg || (this._chg = { fns: [], seq: null, timer: 0, on: false });
    if (ch.fns.indexOf(fn) < 0) ch.fns.push(fn);
    if (!this.link.transport.kind) return false;   // HTTP: one answer per request, no push path
    if (ch.on) return true;
    var self = this;
    this.link.onEvent = function (ev) { if (ev.kind === EVENT_KIND_CHANGE) self._changed(ev.mask, ev.seq, false); };
    try { await this._arm(); }
    catch (e) { if (e instanceof RemoteError) { this.link.onEvent = null; return false; } throw e; }
    if (!ch.timer && ch.fns.length) {
      ch.timer = setInterval(function () { self._arm().catch(function () { /* the poll loop reports a dead link */ }); }, this.eventsKeepaliveMs || EVENTS_KEEPALIVE_MS);
      if (ch.timer && ch.timer.unref) ch.timer.unref();
    }
    return true;
  };
  // Removes fn; the last one gone stops the keepalive and turns the events off.
  K2Remote.prototype.offChange = function (fn) {
    var ch = this._chg;
    if (!ch) return Promise.resolve();
    ch.fns = ch.fns.filter(function (f) { return f !== fn; });
    if (ch.fns.length) return Promise.resolve();
    return this.stopEvents(true);
  };
  // Stops the keepalive (a closed link: a page's disconnect); off = also tell the K2 (a live link).
  K2Remote.prototype.stopEvents = function (off) {
    var ch = this._chg;
    if (!ch) return Promise.resolve();
    clearInterval(ch.timer); ch.timer = 0;
    var was = ch.on; ch.on = false; this.link.onEvent = null;
    return off && was ? this.events(2).then(function () {}, function () {}) : Promise.resolve();
  };
  K2Remote.prototype._arm = async function () {
    var ch = this._chg, r = await this.events(1);
    if (!r.on) return r;
    var first = !ch.on;
    ch.on = true;
    if (first) ch.seq = r.seq;
    else if (!r.was_on) { ch.seq = r.seq; this._changed(0xFF, r.seq, true); }   // the K2 had dropped them (timeout, reboot: a new count)
    else if (((r.seq - ch.seq) & 255) > 0 && ((r.seq - ch.seq) & 255) < 128) this._changed(0xFF, r.seq, true);   // a report sent, never seen
    return r;
  };
  K2Remote.prototype._changed = function (mask, seq, lost) {
    var ch = this._chg;
    if (!ch) return;
    if (!lost && ch.seq !== null && seq !== ((ch.seq + 1) & 255)) lost = true;
    if (!lost || ((seq - ch.seq) & 255) < 128) ch.seq = seq;
    var e = { bits: changeBits(lost ? 0xFF : mask), mask: lost ? 0xFF : mask, seq: seq, lost: lost };
    ch.fns.slice().forEach(function (f) { try { f(e); } catch (err) { if (typeof console !== "undefined") console.error(err); } });
  };

  // log(true|false) switches the text log, log() queries it; returns the log_on state.
  K2Remote.prototype.log = async function (on) {
    var r = await this.link.call(CMD.LOG, on === undefined ? [] : [on ? 1 : 0]);
    return !!r.payload[0];
  };

  K2Remote.prototype.screenshot = function () {
    if (this.link.transport.screenshot) return this.link.track(Promise.resolve(this.link.transport.screenshot()));
    return this.link.call(CMD.SCREENSHOT, [], { handler: screenshotHandler(CMD.SCREENSHOT), busyMs: this.link.screenshotBusyMs });
  };

  // ---- PD Black Box (command 0x70): the trigger-frozen captures of the FUSB302/PD trace ------------------
  // Records: len(1) type(1) ts_us(4 LE) payload; see include/k2/pd/pdtrace.hpp. ts_us is the K2's micros()
  // (wraps after about 71 minutes), only differences inside one capture mean anything.
  var BB = { LIST: 4, READ: 5, CLEAR: 6, FLAG_FILLING: 8, SLOTS: 3 };
  var BB_TRIGGERS = ["", "contract", "hard reset", "vbus dip", "detach", "edges", "6 A refused", "reboot"];
  var BB_NOINIT = ["none", "power-on reset", "unsealed reset", "bad header", "bad crc", "kept"];
  var BB_TYPES = ["", "rx", "rx_bad", "tx", "tx_result", "reset", "cc", "reg", "status0", "irq", "link", "sink", "vbus", "poll", "mark"];
  var PD_CTRL = ["", "GoodCRC", "GotoMin", "Accept", "Reject", "Ping", "PS_RDY", "Get_Source_Cap", "Get_Sink_Cap", "DR_Swap", "PR_Swap",
    "VCONN_Swap", "Wait", "Soft_Reset", "Data_Reset", "Data_Reset_Complete", "Not_Supported", "Get_Source_Cap_Ext", "Get_Status", "FR_Swap",
    "Get_PPS_Status", "Get_Country_Codes", "Get_Sink_Cap_Ext"];
  var PD_DATA = ["", "Source_Capabilities", "Request", "BIST", "Sink_Capabilities", "Battery_Status", "Alert", "Get_Country_Info", "Enter_USB",
    "EPR_Request", "EPR_Mode", "Source_Info", "Revision"];
  var BB_RESETS = ["hard reset rx", "hard reset tx", "soft reset rx", "soft reset tx"];
  var BB_TX_RESULTS = ["sent", "no GoodCRC (retries)", "timeout", "sent (GoodCRC in RX FIFO)", "sent inline (acks collide)", "not sent (collision, CC busy)"];
  function pdMessageName(hdr) {
    var type = hdr & 0x1F, n = (hdr >> 12) & 7;
    if (hdr & 0x8000) return "Ext" + type;
    if (n === 0) return PD_CTRL[type] || "Ctrl" + type;
    if (type === 15) return "Vendor_Defined";
    return PD_DATA[type] || "Data" + type;
  }
  function rd32(b, i) { return (b[i] | b[i + 1] << 8 | b[i + 2] << 16 | b[i + 3] << 24) >>> 0; }
  function hex(b) { return Array.prototype.map.call(b, function (x) { return (x < 16 ? "0" : "") + x.toString(16); }).join(""); }

  // List response: now_ms(4), then 3 x [trigger(1) len(2) age_ms(4)]. Empty slots are omitted. Since the captures went RAM only
  // (1.4.3): 3 x flags(1) (bit0 = kept from the previous boot over a warm reset, age 0), then result(1) kept(1) tail_bytes(2) of
  // that boot's look at the retained slots; noinit is null on older firmware.
  function decodeBbCaps(p) {
    if (p.length < 4 + BB.SLOTS * 7) throw new FrameError("black box capture list too short");
    var caps = [];
    for (var k = 0; k < BB.SLOTS; k++) {
      var o = 4 + k * 7, t = p[o];
      if (t) caps.push({ slot: k, trigger: BB_TRIGGERS[t] || String(t), bytes: p[o + 1] | p[o + 2] << 8, age_ms: rd32(p, o + 3),
        previous_boot: p.length >= 4 + BB.SLOTS * 8 && !!(p[4 + BB.SLOTS * 7 + k] & 1) });
    }
    var q = 4 + BB.SLOTS * 8, noinit = p.length >= q + 4 ? { result: BB_NOINIT[p[q]] || String(p[q]), kept: p[q + 1], tail_bytes: p[q + 2] | p[q + 3] << 8 } : null;
    return { now_ms: rd32(p, 0), captures: caps, noinit: noinit };
  }
  // Capture read response: flags(1) next(4) slot_len(4) records.
  function decodeBbCapRead(p) {
    if (p.length < 9) throw new FrameError("black box capture read too short");
    return { filling: !!(p[0] & BB.FLAG_FILLING), next: rd32(p, 1), len: rd32(p, 5), data: p.slice(9) };
  }
  // Whole records -> events with t_us relative to the first one. A truncated tail is dropped.
  function parseBbRecords(b) {
    var out = [], i = 0, t0 = null;
    while (i + 6 <= b.length && b[i] >= 6 && i + b[i] <= b.length) {
      var len = b[i], type = b[i + 1], ts = rd32(b, i + 2), pl = b.slice(i + 6, i + len);
      if (t0 === null) t0 = ts;
      var e = { t_us: (ts - t0) >>> 0, type: BB_TYPES[type] || String(type), hex: hex(pl) };
      if (type === 1 || type === 3) {           // Rx: token hdr(2) objs crc(4); Tx: hdr(2) objs
        var h = type === 1 ? 1 : 0, hdr = pl.length >= h + 2 ? pl[h] | pl[h + 1] << 8 : 0;
        var end = type === 1 ? pl.length - 4 : pl.length, objs = [];
        for (var o = h + 2; o + 4 <= end; o += 4) objs.push(rd32(pl, o));
        e.kind = "msg"; e.dir = type === 1 ? "rx" : "tx"; e.token = type === 1 ? pl[0] : 0xE0; e.sop = type === 3 || (pl[0] & 0xE0) === 0xE0; e.header = hdr; e.name = pdMessageName(hdr); e.objects = objs; e.msg_id = (hdr >> 9) & 7;
      } else if (type === 12 && pl.length >= 4) {
        e.kind = "vbus"; e.mv = pl[0] | pl[1] << 8; e.ma = (pl[2] | pl[3] << 8) << 16 >> 16;
      } else if (type === 5 && pl.length >= 1) {
        e.kind = "reset"; e.name = BB_RESETS[pl[0]] || "reset " + pl[0];
      } else if (type === 6 && pl.length >= 2) {
        e.kind = "cc"; e.attach = pl[0] === 1; e.cc = pl[1]; e.name = pl[0] === 1 ? "attach CC" + pl[1] : "detach";
      } else if (type === 4 && pl.length >= 1) {
        e.kind = "tx_result"; e.name = "TX " + (BB_TX_RESULTS[pl[0]] || pl[0]);
      } else e.kind = "other";
      out.push(e);
      i += len;
    }
    return out;
  }
  function formatBbDelta(us) {
    if (us < 10000) return (us / 1000).toFixed(1) + " ms";
    if (us < 1000000) return Math.round(us / 1000) + " ms";
    return (us / 1e6).toFixed(2) + " s";
  }
  // Best power and PDO mix of a Source_Capabilities, as the firmware prints it: "67W 5PDO+2PPS".
  function bbFingerprint(objs) {
    var best = 0, fixed = 0, pps = 0, avs = 0;
    objs.forEach(function (o) {
      var t = o >>> 30, mw = 0;
      if (o === 0) return;
      if (t === 0) { mw = ((o >>> 10) & 0x3FF) * 50 * (o & 0x3FF) * 10 / 1000; fixed++; }
      else if (t === 1) { mw = (o & 0x3FF) * 250; fixed++; }
      else if (t === 2) { mw = ((o >>> 20) & 0x3FF) * 50 * (o & 0x3FF) * 10 / 1000; fixed++; }
      else {
        var k = (o >>> 28) & 3;
        if (k === 0) { mw = ((o >>> 17) & 0xFF) * 100 * (o & 0x7F) * 50 / 1000; pps++; }
        else if (k === 1) { mw = (o & 0xFF) * 1000; avs++; }
        else if (k === 2) { var v20 = (o & 0x3FF) !== 0; mw = (v20 ? 20000 : 15000) * (v20 ? o & 0x3FF : (o >>> 10) & 0x3FF) * 10 / 1000; avs++; }
      }
      mw = Math.floor(mw);
      if (mw > best) best = mw;
    });
    return Math.floor((best + 500) / 1000) + "W " + fixed + "PDO" + (pps ? "+" + pps + "PPS" : "") + (avs ? "+" + avs + "AVS" : "");
  }
  // Who was attached: VID:PID from a Discover Identity ACK on SOP, split by the sender's power role
  // (sink-role sender = the device, source-role sender = the charger); else the caps fingerprint.
  function bbIdentity(events) {
    var id = { key: "?" }, hx = function (v, n) { return ("0000" + v.toString(16).toUpperCase()).slice(-n); };
    events.forEach(function (e) {
      if (e.kind !== "msg" || !e.sop) return;
      var type = e.header & 0x1F, source = !!((e.header >> 8) & 1), o = e.objects;
      if (type === 1 && source && !id.fp) { id.fp = bbFingerprint(o); return; }
      if (type !== 15 || e.dir !== "rx" || o.length < 4) return;
      var v = o[0];
      if ((v >>> 16) !== 0xFF00 || !((v >>> 15) & 1) || ((v >>> 6) & 3) !== 1 || (v & 0x1F) !== 1) return;
      var s = hx(o[1] & 0xFFFF, 4) + ":" + hx(o[3] >>> 16, 4), f = source ? "src" : "dev";
      if (!id[f]) id[f] = s;
    });
    id.key = id.dev || id.src || id.fp || "?";
    return id;
  }
  // The link that was negotiated, from sniffed messages only (mirror of src/pd/pdtrace_link.cpp): Enter_USB,
  // Enter Mode ACKs for TBT3 (0x8087) and DisplayPort (0xFF01), the DP Configure pin assignment, the
  // e-marker cable (SOP') and the partner's USB capability. The K2 sees CC, not the data pairs.
  function bbLink(events) {
    var L = {}, tbtReq = null, dpPin = null, eudo = null, cable = null, peer = null, dpEnter = false;
    var speed = function (c) { return { 0: "USB2", 1: "5G", 2: "10G", 3: "40G", 4: "80G" }[c] || "?"; };
    events.forEach(function (e) {
      if (e.kind !== "msg" || !e.objects.length || (e.header >> 15) & 1) return;
      var type = e.header & 0x1F, o = e.objects, sop = (e.token & 0xE0) === 0xE0, sop1 = (e.token & 0xE0) === 0xC0;
      if (type === 8 && sop && !eudo) { eudo = o[0]; return; }
      if (type !== 15 || !((o[0] >>> 15) & 1)) return;
      var svid = o[0] >>> 16, ct = (o[0] >>> 6) & 3, cmd = o[0] & 0x1F;
      if (svid === 0xFF00 && cmd === 1 && ct === 1 && e.dir === "rx") {
        if (sop1 && o.length >= 5) {
          var amps = (o[4] >>> 5) & 3;
          cable = { emarker: true, active: ((o[1] >>> 27) & 7) === 4, speed: o[4] & 7, amps: amps === 2 ? 5 : amps === 1 ? 3 : 0 };
        } else if (sop && o.length >= 2) {
          var sink = !((e.header >> 8) & 1);
          if (!peer || (sink && !peer.sink)) peer = { sink: sink, host: !!((o[1] >>> 31) & 1), dev: !!((o[1] >>> 30) & 1) };
        }
        return;
      }
      if (!sop) return;
      if (cmd === 4 && svid === 0x8087) {
        if (ct === 0) tbtReq = { speed: o.length >= 2 ? (o[1] >>> 16) & 7 : 0, active: o.length >= 2 && !!((o[1] >>> 24) & 1) };
        else if (ct === 1 && tbtReq) L.tbtInfo = tbtReq;
      } else if (cmd === 4 && svid === 0xFF01) {
        if (ct === 1) dpEnter = true;
      } else if (cmd === 17 && svid === 0xFF01) {
        if (ct === 0 && o.length >= 2) {
          var pins = (o[1] >>> 8) & 0xFF; dpPin = null;
          for (var b = 0; b < 6; b++) if ((pins >>> b) & 1) { dpPin = String.fromCharCode(65 + b); break; }
        } else if (ct === 1 && dpPin) { dpEnter = true; L.dp = dpPin; }
      }
    });
    var out = {};
    if (eudo !== null) {
      var mode = (eudo >>> 28) & 7, sp = (eudo >>> 21) & 7, ctype = (eudo >>> 19) & 3, cur = (eudo >>> 17) & 3;
      out.usb = mode === 0 ? "USB2" : mode === 1 ? "USB3.2" + (sp === 1 ? " Gen1 5G" : sp === 2 ? " Gen2 10G" : "")
        : mode === 2 ? "USB4" + ({ 2: " Gen2 20G", 3: " Gen3 40G", 4: " Gen4 80G" }[sp] || "") : "USB?";
      if (!cable) cable = { emarker: false, active: ctype !== 0, speed: sp, amps: cur === 3 ? 5 : cur === 2 ? 3 : 0, ctype: ctype };
    }
    if (L.tbtInfo) out.tbt = "TBT3" + (L.tbtInfo.speed === 3 ? " 40G" : "") + (L.tbtInfo.active ? " act" : "");
    if (L.dp) out.dp = L.dp;
    if (cable) {
      out.cable = speed(cable.speed) + (cable.amps ? " " + cable.amps + "A" : "") +
        (cable.emarker ? (cable.active ? " act" : "") : ({ 1: " retimer", 2: " redriver", 3: " optical" }[cable.ctype] || ""));
    }
    if (peer) out.peer = peer.host && peer.dev ? "host+dev" : peer.host ? "host" : peer.dev ? "dev" : "none";
    var parts = [];
    if (out.usb) parts.push(out.usb);
    if (out.tbt) parts.push(out.tbt);
    if (out.dp) parts.push("DP alt " + out.dp); else if (dpEnter) parts.push("DP");
    if (out.cable) parts.push("cable " + out.cable);
    if (peer) parts.push(peer.host || peer.dev ? "partner USB " + out.peer : "partner no USB");
    out.text = parts.length ? parts.join(" | ") : "not seen";
    return out;
  }
  // The Black Box download (k2-blackbox v1; tools/k2_remote.py BB_FILE): the raw ring records base64 in records_b64, read by
  // pd_trace.py decode / diagnose and k2_remote blackbox decode, plus decoded extras (identity, link, events) for a plain reader.
  // kind "capture" (slot, trigger, previous_boot, age_ms_at_read, filling) or "live" (the ring snapshot: head, overwritten).
  function bbB64(u8) {
    var s = "";
    for (var i = 0; i < u8.length; i += 0x8000) s += String.fromCharCode.apply(null, u8.subarray(i, i + 0x8000));
    return btoa(s);
  }
  function bbFile(meta, data, events) {
    var d = { format: "k2-blackbox", version: 1, kind: meta.kind || "capture" };
    if (d.kind === "capture") { d.slot = meta.slot; d.trigger = meta.trigger; d.previous_boot = !!meta.previous_boot; d.age_ms_at_read = meta.age_ms; d.filling = !!meta.filling; }
    else { d.head = meta.head; d.overwritten = !!meta.overwritten; }
    d.bytes = data ? data.length : meta.bytes;
    if (data) d.records_b64 = bbB64(data);
    d.source = "open-k2 PD black box"; d.identity = bbIdentity(events); d.link = bbLink(events); d.events = events;
    return JSON.stringify(d, null, 1);
  }
  function bbJson(meta, events, data) { return bbFile(meta, data, events); }

  K2Remote.prototype.blackboxCaptures = async function () { return decodeBbCaps((await this.link.call(CMD.BLACK_BOX, [BB.LIST])).payload); };
  // All records of one slot. -> { events, filling }
  K2Remote.prototype.blackboxCapture = async function (slot) {
    var chunks = [], off = 0, filling = false;
    for (var guard = 0; guard < 64; guard++) {
      var r = decodeBbCapRead((await this.link.call(CMD.BLACK_BOX, [BB.READ, slot, off & 255, off >> 8])).payload);
      chunks.push(r.data); filling = r.filling;
      if (r.next === off || r.next >= r.len) break;
      off = r.next;
    }
    var all = new Uint8Array(chunks.reduce(function (n, c) { return n + c.length; }, 0)), at = 0;
    chunks.forEach(function (c) { all.set(c, at); at += c.length; });
    return { events: parseBbRecords(all), filling: filling, data: all };
  };
  K2Remote.prototype.blackboxClearCaptures = async function () { await this.link.call(CMD.BLACK_BOX, [BB.CLEAR]); };

  // The live ring, op 0 (what pd_trace.py live reads): [0] from the oldest kept record, or [0, cursor u32 LE] after it. The reply is
  // flags(1: bit0 the cursor was overwritten, bit1 frozen, bit2 the cursor lay beyond head, the K2 rebooted) next(4) head(4) records.
  // -> { overwritten, frozen, rebooted, next, head, events }; pass `next` back as the cursor for the next read.
  K2Remote.prototype.blackboxRead = async function (cursor) {
    var b = [0];
    if (cursor !== undefined && cursor !== null) { var c = cursor >>> 0; b.push(c & 255, (c >>> 8) & 255, (c >>> 16) & 255, c >>> 24); }
    var p = (await this.link.call(CMD.BLACK_BOX, b)).payload;
    if (p.length < 9) throw new FrameError("black box read too short");
    return { overwritten: !!(p[0] & 1), frozen: !!(p[0] & 2), rebooted: !!(p[0] & 4), next: rd32(p, 1), head: rd32(p, 5),
             events: parseBbRecords(p.slice(9)), data: p.slice(9) };
  };
  // The whole live ring once, oldest record first (k2_remote blackbox_live). -> { data, events, head, overwritten }; overwritten:
  // the ring dropped records between two reads, so the snapshot has a gap.
  K2Remote.prototype.blackboxSnapshot = async function () {
    var chunks = [], cur = null, over = false, r = null;
    for (var guard = 0; guard < 512; guard++) {
      r = await this.blackboxRead(cur);
      if (cur !== null && r.overwritten) over = true;
      chunks.push(r.data);
      if (r.next >= r.head || !r.data.length) break;
      cur = r.next;
    }
    var all = new Uint8Array(chunks.reduce(function (n, c) { return n + c.length; }, 0)), at = 0;
    chunks.forEach(function (c) { all.set(c, at); at += c.length; });
    return { data: all, events: parseBbRecords(all), head: r ? r.head : 0, overwritten: over };
  };
  // The PD messages of a record list as rows for a table: the last `max`, GoodCRC left out unless o.goodCrc.
  function bbMessageRows(events, o) {
    o = o || {};
    var rows = events.filter(function (e) { return e.kind === "msg" && (o.goodCrc || e.name !== "GoodCRC"); })
      .map(function (e) { return { t_us: e.t_us, dir: e.dir, name: e.name, objects: e.objects, sop: e.sop, msg_id: e.msg_id, header: e.header }; });
    return o.max ? rows.slice(-o.max) : rows;
  }

  // ---- report cards: rename and delete (command 0x62 ops 2 and 3; the read side is above) ------------------
  var CARD_NAME_RE = /^[A-Za-z0-9 _.\-]{1,20}$/;
  K2Remote.prototype.cardsRename = async function (no, name) {
    if (!CARD_NAME_RE.test(name)) throw new RangeError("A name is 1 to 20 characters of A-Z a-z 0-9 space - _ .");
    var b = [2, no & 255, (no >> 8) & 255];
    for (var i = 0; i < name.length; i++) b.push(name.charCodeAt(i));
    cardsOk((await this.link.call(CMD.CARDS, b)).payload, "cards rename");
    return true;
  };
  K2Remote.prototype.cardsDelete = async function (no) {
    cardsOk((await this.link.call(CMD.CARDS, [3, no & 255, (no >> 8) & 255, 1])).payload, "cards delete");
    return true;
  };

  // ---- lab hand-back (command 0x49): the whole Fix sequence, one Hard Reset; the verdict is the reply payload ----
  var HANDBACK_VERDICTS = ["allowed", "protocol scan running", "confirm needed", "not inline", "no contract owned",
                           "far sink Request seen this attach", "already handed back this attach"];
  function handbackText(v) { return v < HANDBACK_VERDICTS.length ? HANDBACK_VERDICTS[v] : "verdict " + v; }
  K2Remote.prototype.pdHandback = async function (confirm) {
    var p = (await this.link.call(CMD.PD_HANDBACK, confirm ? [1] : [])).payload;
    need(p, 1, "hand-back");
    return { verdict: p[0], text: handbackText(p[0]), allowed: p[0] === 0 };
  };

  // ---- lab Apple charger readout (command 0x4A, off by default in the firmware): op 1 arms and re-requests the CURRENT contract,
  // op 0 + part reads the header (part 0) or one NUL-terminated field (1..6) ------------------------------------
  var APPLE_WHYS = ["running", "done", "nak", "timeout", "range", "cap", "nomode"];
  var APPLE_REFUSALS = ["none", "inline", "no contract", "not partner", "busy"];
  var APPLE_FIELDS = ["maker", "product", "fw", "hw", "field90", "serial"];
  function decodeAppleHead(p) {
    need(p, 5, "apple read");
    return { armed: !!p[0], why: p[1] < APPLE_WHYS.length ? APPLE_WHYS[p[1]] : String(p[1]), reads: p[2], ok: p[3], nfields: p[4] };
  }
  K2Remote.prototype.appleRead = async function (arm, o) {
    o = o || {};
    var self = this, head, t0 = Date.now();
    async function call(b) {
      try { return (await self.link.call(CMD.APPLE_READ, b)).payload; }
      catch (e) {
        if (e instanceof RemoteError && e.payload.length) {
          var r = e.payload[0];
          e.message = "apple read refused: " + (r < APPLE_REFUSALS.length ? APPLE_REFUSALS[r] : r);
        }
        throw e;
      }
    }
    if (arm) {
      head = decodeAppleHead(await call([1]));
      while (head.armed && head.why === "running" && Date.now() - t0 < (o.waitMs || 8000)) {
        await new Promise(function (res) { setTimeout(res, o.pollMs === undefined ? 200 : o.pollMs); });
        head = decodeAppleHead(await call([0, 0]));
      }
    } else head = decodeAppleHead(await call([0, 0]));
    var out = { armed: head.armed, why: head.why, reads: head.reads, ok: head.ok };
    if (!head.armed && !head.reads) return out;
    for (var part = 1; part <= Math.min(head.nfields, 6); part++) {
      var f = await call([0, part]);
      need(f, 2, "apple read");
      if (f[0] !== part) throw new FrameError("apple read field part " + f[0] + " is not the asked " + part);
      out[APPLE_FIELDS[part - 1]] = cstr(f.subarray(1));
    }
    return out;
  };

  // ---- PD Spec Check (command 0x5A, docs/features/PD_SPEC_CHECK.md): status / start / stop / the result blob ----------------------
  // Names in the order of include/k2/pdspec/engine.hpp and result.hpp (tests/test_k2tools.mjs reads both headers and compares).
  var PDSPEC_STATES = ["idle", "running", "finished"];
  var PDSPEC_SAVES = ["none", "pending", "saved", "same", "summary", "failed", "partial", "kept"];   // status byte 17 (PdSpecSession::kSave*)
  var PDSPEC_CHAIN = ["none", "pending", "started", "skipped", "refused", "cancelled"];   // status byte 19 bits1-3 (PdSpecSession::kChain*)
  var PDSPEC_STARTS = ["ok", "ports busy", "no PD source", "link inline", "K2 powered by the charger", "no power monitor", "already running", "bad source list", "cable not presented"];
  var PDSPEC_CABLE_WHY = ["", "inline", "contract", "busy", "pinned-rd", "vconn", "line", "not presented"];   // status flags bits4-6
  var PDSPEC_STOPS = ["running", "done", "cancelled", "VBUS over the limit", "load on the output", "source did not come back", "step stuck",
                      "no PD contract", "link inline", "run time cap", "source list changed"];
  var PDSPEC_FAMILIES = ["Transitions", "PPS/AVS", "PPS timeout", "EPR timeout", "Hard Reset", "Detach"];
  // The list-change trailer of a "source list changed" stop (result.hpp chg_name, caps_sane.hpp caps_fault_name; the tests compare both)
  var PDSPEC_ACTS = ["none", "Request", "Hard Reset", "detach"];   // pdspec::Act (the K2's last move before a list change)
  var PDSPEC_CHG = ["none", "corrupt", "voltage", "less current", "PDO added", "PDO removed", "never settled", "list keeps changing"];
  var PDSPEC_FAULTS = ["ok", "empty", "pdo1", "fixed-v", "zero-a", "over-a", "range"];
  var PDSPEC_SKIPS = ["-", "not offered", "one fixed level", "no PPS", "no EPR", "no EPR proof", "capture busy", "level refused",
                      "run stopped", "not reached", "self-powered", "no data", "not selected", "no AVS", "no SCE",
                      "max 60W, 3A", "cable not asked", "cable not shown"];
  var PDSPEC_VERDICTS = ["pending", "pass", "fail", "skip", "unverified"];
  var PDSPEC_CAPS_NOTES = ["no PPS, no AVS", "PPS without AVS: allowed before PD R3.3", "PPS + AVS present", "AVS without PPS"];
  // The step of programmable classes 0..2 per kind (plan.hpp pps[3] / avs[3]); class 3 is the slams.
  var PDSPEC_STEPS = { pps: [20, 100, 500], avs: [100, 500, 1000] };
  var PDSPEC_PS_BITS = [[1, "Not_Supported"], [2, "no answer"], [4, "voltage"], [8, "current"], [16, "OMF"], [32, "flags"]];   // pdspec::kPs*
  var PDSPEC_FAMILY_MASK = 0x9FFF, PDSPEC_FLAG_FULL20 = 1 << 1, PDSPEC_FLAG_PHONE = 1 << 3, PDSPEC_FLAG_UNLOCKS = 1 << 4;   // remote_proto.hpp kPdSpecFamilyMask, kPdSpecFlagFull20, kPdSpecFlagPhone (bit 2 is retired, never reused)
  // @generated pdspec-checks begin
  // From include/k2/pdspec/result.hpp kDefs (make web-sync): name, label, kind, unit, weight, key, matrix columns, inferred; the
  // index is the wire id (PSC1 blobs carry the first 21). fam = the key's family letter; cols = kCol* bits (0 = a run check).
  var PDSPEC_CHECKS = [
    ["accept_time", "Accept", "max", "us", 1, "T10", 15],
    ["ps_rdy_time", "PS_RDY time", "max", "us", 2, "T20", 1],
    ["src_start", "VBUS start", "min", "us", 1, "T30", 1],
    ["ps_rdy_early", "PS_RDY early", "max", "mv", 3, "F40", 1],
    ["ps_rdy_low", "PS_RDY low", "min", "mv", 3, "F30", 1],
    ["rise_time", "Rise time", "max", "us", 2, "T40", 1],
    ["fall_time", "Fall time", "max", "us", 2, "T50", 1],
    ["overshoot", "Overshoot", "range", "mv", 3, "F20", 1],
    ["accuracy", "Accuracy", "range", "mv", 3, "F10", 1],
    ["pps_monotonic", "PPS monotonic", "min", "mv", 3, "P30", 2],
    ["pps_accuracy", "PPS accuracy", "range", "mv", 2, "P10", 2],
    ["pps_settle", "PPS settle", "max", "us", 1, "P70", 2, true],
    ["pps_keepalive", "PPS timeout", "range", "ms", 5, "K10", 2],
    ["epr_keepalive", "EPR timeout", "range", "ms", 5, "K20", 1],
    ["hr_safe0v", "HR to 0 V", "max", "ms", 5, "R20", 0],
    ["hr_recover", "HR off time", "range", "ms", 3, "R30", 0],
    ["hr_turn_on", "HR turn-on", "max", "ms", 3, "R40", 0],
    ["hr_caps", "HR caps", "max", "ms", 2, "R50", 0],
    ["detach_safe0v", "Detach to 0 V", "max", "ms", 5, "R60", 0],
    ["reattach", "Re-attach", "max", "ms", 10, "R70", 0],
    ["source_reset", "Source reset", "max", "count", 20, "R10", 0],
    ["pps_band", "PPS in band", "max", "us", 2, "P50", 2],
    ["pps_ps_rdy", "PPS PS_RDY", "max", "us", 2, "P60", 2],
    ["pps_overshoot", "PPS overshoot", "range", "mv", 3, "P80", 2],
    ["pps_transient", "PPS transient", "max", "us", 2, "P90", 2],
    ["pps_status", "PPS_Status", "max", "count", 3, "X10", 2],
    ["pps_status_time", "PPS_Status t", "max", "us", 1, "X20", 2],
    ["avs_monotonic", "AVS monotonic", "min", "mv", 3, "A30", 4],
    ["avs_accuracy", "AVS accuracy", "range", "mv", 2, "A10", 4],
    ["avs_band", "AVS in band", "max", "us", 2, "A50", 4],
    ["avs_ps_rdy", "AVS PS_RDY", "max", "us", 2, "A60", 4],
    ["avs_overshoot", "AVS overshoot", "range", "mv", 3, "A80", 4],
    ["avs_transient", "AVS transient", "max", "us", 2, "A90", 4],
    ["reattach_caps", "Reattach caps", "max", "ms", 2, "R80", 0],
    ["pps_track", "PPS tracking", "max", "mv", 2, "P40", 2],
    ["avs_track", "AVS tracking", "max", "mv", 2, "A40", 4],
    ["pdo_order", "PDO order", "max", "count", 3, "C10", 0],
    ["pdp_fixed", "Fixed per PDP", "max", "count", 3, "C20", 0],
    ["pdp_avs", "AVS per PDP", "max", "count", 3, "C30", 0],
    ["pdp_pps", "PPS per PDP", "max", "count", 3, "C40", 0],
    ["pdp_epr", "EPR per PDP", "max", "count", 3, "C50", 0],
    ["eavs_monotonic", "EAVS monotone", "min", "mv", 3, "E30", 8],
    ["eavs_accuracy", "EAVS accuracy", "range", "mv", 2, "E10", 8],
    ["eavs_band", "EAVS in band", "max", "us", 2, "E50", 8],
    ["eavs_ps_rdy", "EAVS PS_RDY", "max", "us", 2, "E60", 8],
    ["eavs_overshoot", "EAVS overshot", "range", "mv", 3, "E80", 8],
    ["eavs_transient", "EAVS transit", "max", "us", 2, "E90", 8],
    ["eavs_track", "EAVS tracking", "max", "mv", 2, "E40", 8],
    ["pps_stable", "PPS stable", "max", "mv", 3, "P20", 2],
    ["avs_stable", "AVS stable", "max", "mv", 3, "A20", 4],
    ["eavs_stable", "EAVS stable", "max", "mv", 3, "E20", 8],
    ["pps_gain", "PPS gain", "range", "pct", 2, "P15", 2],
    ["avs_gain", "AVS gain", "range", "pct", 2, "A15", 4],
    ["eavs_gain", "EAVS gain", "range", "pct", 2, "E15", 8],
    ["pps_step", "PPS step", "range", "mv1", 1, "P35", 2],
    ["avs_step", "AVS step", "range", "mv1", 1, "A35", 4],
    ["eavs_step", "EAVS step", "range", "mv1", 1, "E35", 8],
    ["pps_range", "PPS range", "min", "mv", 3, "P45", 2],
    ["avs_range", "AVS range", "min", "mv", 3, "A45", 4],
    ["eavs_range", "EAVS range", "min", "mv", 3, "E45", 8],
    ["pps_rdy_early", "PPS rdy early", "max", "mv", 3, "P65", 2],
    ["avs_rdy_early", "AVS rdy early", "max", "mv", 3, "A65", 4],
    ["eavs_rdy_early", "EAVS early", "max", "mv", 3, "E65", 8],
    ["pps_toggle", "PPS toggle", "max", "mv", 3, "P25", 2],
    ["avs_toggle", "AVS toggle", "max", "mv", 3, "A25", 4],
    ["eavs_toggle", "EAVS toggle", "max", "mv", 3, "E25", 8],
    ["pps_backlash", "PPS backlash", "max", "mv", 3, "P55", 2],
    ["avs_backlash", "AVS backlash", "max", "mv", 3, "A55", 4],
    ["eavs_backlash", "EAVS backlash", "max", "mv", 3, "E55", 8],
    ["apdo_entry", "APDO entry", "max", "count", 3, "T60", 6],
    ["apdo_handoff", "APDO handoff", "max", "count", 3, "T70", 6],
    ["pps_rdy_spec", "PPS rdy 25ms", "max", "us", 0, "P61", 0],
    ["cable_limit", "3A cable kept", "max", "count", 20, "C60", 0]
  ].map(function (r, i) { return { key: r[0], label: r[1], kind: r[2], unit: r[3], weight: r[4], ref: r[5], fam: r[5][0], cols: r[6], id: i, inferred: !!r[7] }; });
  var PDSPEC_KEY_FAMILIES = "CTFPAERKX";   // result.hpp kKeyFamilies: the display order of the families
  var PDSPEC_KEY_FAMILY_NAMES = {"C": "Offers and power", "T": "Fixed timing", "F": "Fixed levels", "P": "PPS", "A": "AVS", "E": "EPR AVS", "R": "Resets and detach", "K": "Timeouts", "X": "Protocol answers"};
  var PDSPEC_BY_KEY = ["pdo_order", "pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr", "cable_limit", "accept_time", "ps_rdy_time", "src_start", "rise_time", "fall_time", "apdo_entry", "apdo_handoff", "accuracy", "overshoot", "ps_rdy_low", "ps_rdy_early", "pps_accuracy", "pps_gain", "pps_stable", "pps_toggle", "pps_monotonic", "pps_step", "pps_track", "pps_range", "pps_band", "pps_backlash", "pps_ps_rdy", "pps_rdy_spec", "pps_rdy_early", "pps_settle", "pps_overshoot", "pps_transient", "avs_accuracy", "avs_gain", "avs_stable", "avs_toggle", "avs_monotonic", "avs_step", "avs_track", "avs_range", "avs_band", "avs_backlash", "avs_ps_rdy", "avs_rdy_early", "avs_overshoot", "avs_transient", "eavs_accuracy", "eavs_gain", "eavs_stable", "eavs_toggle", "eavs_monotonic", "eavs_step", "eavs_track", "eavs_range", "eavs_band", "eavs_backlash", "eavs_ps_rdy", "eavs_rdy_early", "eavs_overshoot", "eavs_transient", "source_reset", "hr_safe0v", "hr_recover", "hr_turn_on", "hr_caps", "detach_safe0v", "reattach", "reattach_caps", "pps_keepalive", "epr_keepalive", "pps_status", "pps_status_time"];   // the display order
  // result.hpp wire_allowance_us / kMarginalWeight: an unverified cell of these checks is marginal (over by at most the wire
  // allowance): a note of weight PDSPEC_MARGINAL_WEIGHT.
  var PDSPEC_MARGINAL = {"accept_time": 1, "pps_ps_rdy": 1, "pps_status_time": 1, "avs_ps_rdy": 1, "eavs_ps_rdy": 1}, PDSPEC_MARGINAL_WEIGHT = 1;
  // result.hpp share_factor: [fewest measurements, the two shares in %, their factors].
  var PDSPEC_SHARE = [20, 4, 33, 5, 10];
  // From tools/pdspec_limits.tsv (spec_record.hpp kCommonLimits): the limits a version 7 record names by index (k = 1..3),
  // [lo, hi] in the cell's units.
  var PDSPEC_LIMITS = {"accept_time": [[0, 170]], "avs_backlash": [[0, 20]], "avs_band": [[0, 500], [0, 3250]], "avs_gain": [[-200, 200]], "avs_monotonic": [[-1, 0]], "avs_ps_rdy": [[0, 520], [0, 3270]], "avs_stable": [[0, 25]], "avs_step": [[50, 150], [400, 600], [900, 1100]], "avs_toggle": [[0, 3], [0, 6]], "avs_track": [[0, 15]], "avs_transient": [[0, 50]], "detach_safe0v": [[0, 670]], "eavs_backlash": [[0, 20]], "eavs_band": [[0, 500], [0, 7600]], "eavs_gain": [[-200, 200]], "eavs_monotonic": [[-1, 0]], "eavs_ps_rdy": [[0, 520], [0, 7620]], "eavs_stable": [[0, 25]], "eavs_step": [[50, 150], [400, 600], [900, 1100]], "eavs_toggle": [[0, 3], [0, 6]], "eavs_track": [[0, 15]], "eavs_transient": [[0, 50]], "epr_keepalive": [[750, 1000]], "fall_time": [[0, 3100], [0, 7350]], "hr_caps": [[0, 250]], "hr_recover": [[660, 1000], [1085, 1425]], "hr_safe0v": [[0, 685]], "hr_turn_on": [[0, 275]], "pps_backlash": [[0, 4]], "pps_band": [[0, 250], [0, 2750]], "pps_gain": [[-200, 200]], "pps_keepalive": [[12000, 15000]], "pps_monotonic": [[-1, 0]], "pps_ps_rdy": [[0, 270], [0, 2770], [0, 3270]], "pps_rdy_spec": [[0, 270]], "pps_settle": [[0, 250]], "pps_stable": [[0, 5]], "pps_status_time": [[0, 170]], "pps_step": [[-8, 40], [50, 150], [450, 550]], "pps_toggle": [[0, 3], [0, 6]], "pps_track": [[0, 7], [0, 15]], "pps_transient": [[0, 1500]], "ps_rdy_time": [[0, 3250], [0, 7600]], "reattach": [[0, 750], [0, 1175]], "reattach_caps": [[0, 250]], "rise_time": [[0, 3100], [0, 7350]], "src_start": [[250, 0]]};
  // @generated pdspec-checks end
  var PDSPEC_PSC1_CHECKS = 21, PDSPEC_PASS_AVS = 0x80, PDSPEC_HEADER = 16, PDSPEC_HEADER3 = 24;
  // pdspec kFam*: the family mask bits in order [bit, short name, label]; a mask without bit 15 is an old u8 unit mask (kFamPps carried AVS).
  var PDSPEC_FAM_BITS = [[0x1, "fixed", "Fixed steps"], [0x2, "pps", "PPS walk"], [0x4, "pps-timeout", "PPS timeout"], [0x8, "epr-timeout", "EPR timeout"],
    [0x10, "reset", "Hard Reset"], [0x20, "detach", "Detach"], [0x40, "avs", "AVS walk"], [0x80, "epr-avs", "EPR AVS walk"],
    [0x100, "r20", "Caps R2.0"], [0x200, "r30", "Caps R3.0"], [0x400, "r31", "Caps R3.1"], [0x800, "r32", "Caps R3.2"], [0x1000, "r33", "Caps R3.3"]];
  var PDSPEC_FAM_NEW = 0x8000, PDSPEC_FAM_ALL = 0x9FFF;
  var PDSPEC_CABLES = ["unset", "off", "3 A", "5 A", "EPR 50V 5A", "vendor", "refused"];   // pdspec kCable*
  // @generated pdspec-tool begin
  // From include/k2/chargertest/spec_tool.hpp (make web-sync): the PD Spec tool's cells (kToolOrder / kToolGroupSize), the order of
  // the v1-v6 tool record and the QR records 1-3; the group names are tools/pdspec_blob.py HOST_GROUPS.
  var PDSPEC_TOOL_GROUPS = ["Caps", "Fixed steps", "PPS walk", "AVS walk", "Timeouts", "Hard Reset", "EPR AVS walk", "Stable levels", "Pass analysis", "Probes"], PDSPEC_TOOL_SIZES = [5, 9, 10, 7, 2, 8, 7, 3, 12, 10];
  var PDSPEC_TOOL_ORDER = ["pdo_order", "pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr", "accept_time", "ps_rdy_time", "src_start", "ps_rdy_early", "ps_rdy_low", "rise_time", "fall_time", "overshoot", "accuracy", "pps_monotonic", "pps_accuracy", "pps_settle", "pps_band", "pps_ps_rdy", "pps_overshoot", "pps_transient", "pps_status", "pps_status_time", "pps_track", "avs_monotonic", "avs_accuracy", "avs_band", "avs_ps_rdy", "avs_overshoot", "avs_transient", "avs_track", "pps_keepalive", "epr_keepalive", "source_reset", "hr_safe0v", "hr_recover", "hr_turn_on", "hr_caps", "detach_safe0v", "reattach", "reattach_caps", "eavs_monotonic", "eavs_accuracy", "eavs_band", "eavs_ps_rdy", "eavs_overshoot", "eavs_transient", "eavs_track", "pps_stable", "avs_stable", "eavs_stable", "pps_gain", "avs_gain", "eavs_gain", "pps_step", "avs_step", "eavs_step", "pps_range", "avs_range", "eavs_range", "pps_rdy_early", "avs_rdy_early", "eavs_rdy_early", "pps_toggle", "avs_toggle", "eavs_toggle", "pps_backlash", "avs_backlash", "eavs_backlash", "apdo_entry", "apdo_handoff", "pps_rdy_spec", "cable_limit"];
  // @generated pdspec-tool end
  function pdSpecFamText(mask) {
    if (!(mask & PDSPEC_FAM_NEW)) mask |= 0x1F00 | PDSPEC_FAM_NEW | (mask & 2 ? 0xC0 : 0);
    if ((mask & PDSPEC_FAM_ALL) === PDSPEC_FAM_ALL) return "all";
    return PDSPEC_FAM_BITS.filter(function (f) { return mask & f[0]; }).map(function (f) { return f[2]; }).join(", ") || "none";
  }
  function pdSpecRevText(rev) { return rev ? (rev >> 4) + "." + (rev & 15) : "not heard"; }
  // Off and refused with 0 / 0 read no cable on this attach (result.hpp Cable::unread): the cable rules are notes.
  function pdSpecCableText(id, ma50, mv1000) {
    var name = id < PDSPEC_CABLES.length ? PDSPEC_CABLES[id] : "cable#" + id;
    if ((id === 1 || id === 6) && !ma50) return name + " (no cable read: cable rules are notes)";
    return id ? name + " (" + +(ma50 * 50 / 1000).toFixed(3) + " A, " + mv1000 + " V)" : name;
  }
  // One line per tool group of decoded checks: the counts, the penalty, the worst finding (the failing check with the largest penalty).
  // A caps check that passed with a finding is a note, counted apart.
  // One entry per key family (PDSPEC_KEY_FAMILIES) with checks, in key order: counts, penalty, the worst finding (tools/pdspec_blob.py
  // group_summary is the twin). A caps rule (family C) that passed with a finding is a note.
  function pdSpecGroups(checks) {
    var by = {}, fam = {}, out = [];
    checks.forEach(function (c) { by[c.key] = c; });
    PDSPEC_CHECKS.forEach(function (d) { fam[d.key] = d.fam; });
    PDSPEC_KEY_FAMILIES.split("").forEach(function (f) {
      var cells = PDSPEC_BY_KEY.filter(function (k) { return fam[k] === f && by[k]; }).map(function (k) { return by[k]; });
      if (!cells.length) return;
      var caps = f === "C" ? cells : [];
      var fails = cells.filter(function (c) { return c.verdict === "fail"; }), worst = pdSpecWorstFail(cells);
      var cnt = function (v) { return cells.filter(function (c) { return c.verdict === v; }).length; };
      out.push({ group: PDSPEC_KEY_FAMILY_NAMES[f], fam: f, pass: cnt("pass"), fail: fails.length, skip: cnt("skip"), unverified: cnt("unverified"),
                 notes: caps.filter(function (c) { return c.verdict === "pass" && c.worst; }).length + cells.filter(function (c) { return c.marginal; }).length,
                 penalty: pdSpecTotal(cells), fails_total: fails.reduce(function (s, c) { return s + c.fails; }, 0),
                 worst: worst && pdSpecWorstEntry(worst) });
    });
    return out;
  }
  // The score rule (result.hpp share_factor / penalty; tools/pdspec_blob.py is the twin): a failing check adds its weight x1, x5 or x10
  // by the share of its own measurements that failed; a marginal one weighs PDSPEC_MARGINAL_WEIGHT; an inferred limit nothing.
  function pdSpecShare(n, fails) {
    var s = PDSPEC_SHARE;
    if (n < s[0] || fails * 100 < n * s[1]) return 1;
    return fails * 100 < n * s[2] ? s[3] : s[4];
  }
  // d: {weight, inferred}. saturated: fails is a u8 count that stopped at 255 (records before version 3); null when the points then
  // depend on the true count.
  function pdSpecPenalty(d, n, fails, marginal, saturated) {
    if (d.inferred || !fails) return 0;
    var f = pdSpecShare(n, fails);
    if (saturated && f !== pdSpecShare(n, Math.max(n, fails))) return null;
    return (marginal ? PDSPEC_MARGINAL_WEIGHT : d.weight) * f;
  }
  // The checks' points summed (saturates at 0xFFFF); null when one is not known.
  function pdSpecTotal(checks) {
    var s = 0;
    for (var i = 0; i < checks.length; i++) {
      if (checks[i].penalty === null) return null;
      s += checks[i].penalty || 0;
    }
    return Math.min(0xFFFF, s);
  }
  // A stored run's scores under today's rule, in place, from its checks' own counts (a charger file written by the old rule, weight x
  // fails). Where the counts are not kept (a failed check without them, a merged run's per-list scores) the score reads null: an old
  // figure is never shown as a new one.
  function pdSpecRescore(d) {
    if (!d || !d.checks || !d.checks.length) return d;
    var merged = !!(d.lists && d.lists.length);
    d.checks.forEach(function (c) {
      var whole = !merged && c.weight !== undefined && c.n !== undefined && c.fails !== undefined;
      var def = PDSPEC_CHECKS.filter(function (x) { return x.key === c.key; })[0];
      if (whole) c.penalty = pdSpecPenalty({ weight: c.weight, inferred: !!(def && def.inferred) }, c.n, c.fails, !!c.marginal);
      else if (c.fails || c.penalty) c.penalty = null;
    });
    if (d.score !== undefined) d.score = pdSpecTotal(d.checks);
    if (merged) d.lists = d.lists.map(function (l) { return Object.assign({}, l, { score: null }); });
    if (d.groups) d.groups = d.groups.map(function (g) {   // the group's points and worst finding; its counts stay
      var keys = pdSpecGroupKeys(g), cells = d.checks.filter(function (c) { return keys.indexOf(c.key) >= 0; });
      var out = Object.assign({}, g, { penalty: pdSpecTotal(cells) }), w = pdSpecWorstFail(cells);
      if (w && !(g.worst && g.worst.key === w.key)) out.worst = pdSpecWorstEntry(w);
      return out;
    });
    return d;
  }
  // The checks of a stored group: a key family's (pdSpecGroups), or a tool group's of an older export (by name).
  function pdSpecGroupKeys(g) {
    if (g.fam) return PDSPEC_CHECKS.filter(function (x) { return x.fam === g.fam; }).map(function (x) { return x.key; });
    var i = PDSPEC_TOOL_GROUPS.indexOf(g.group), at = 0;
    for (var k = 0; k < i; k++) at += PDSPEC_TOOL_SIZES[k];
    return i < 0 ? [] : PDSPEC_TOOL_ORDER.slice(at, at + PDSPEC_TOOL_SIZES[i]);
  }
  // A group's worst finding: the failing check with the largest penalty, then the most fails.
  function pdSpecWorstFail(cells) {
    var worst = null;
    cells.forEach(function (c) { if (c.verdict === "fail" && (!worst || c.penalty > worst.penalty || (c.penalty === worst.penalty && c.fails > worst.fails))) worst = c; });
    return worst;
  }
  function pdSpecWorstEntry(c) { return { key: c.key, label: c.label, text: pdSpecCellText(c.key, c.unit, c.worst, c.b, pdSpecCellLo(c)) }; }
  // A cell over its limit by no more than the wire allowance (result.hpp marginal): stored as unverified on a PDSPEC_MARGINAL check.
  function pdSpecMarginal(key, verdict) { return verdict === "unverified" && !!PDSPEC_MARGINAL[key]; }
  // The check's key as people read it ("T10") from its JSON name ("" for a name the table has not).
  function pdSpecRef(key) {
    for (var i = 0; i < PDSPEC_CHECKS.length; i++) if (PDSPEC_CHECKS[i].key === key) return PDSPEC_CHECKS[i].ref;
    return "";
  }
  var PDSPEC_NEVER = 99999999, PDSPEC_OPEN = 1000000;
  var PDSPEC_TR_FLAGS = [[1, "epr"], [2, "live band"], [4, "refused"], [8, "no capture"], [16, "suspect stamp"]];
  function pdSpecName(t, i) { return i < t.length ? t[i] : "#" + i; }
  // A PDO list as "1: PD 5V 3A; 2: PPS 3.3-11V 3A" (tools/report_card.py pdo_text, step_label.pdo_range: the tests lock both to the same words);
  // an EPR list's words are its positions 8-11.
  function pdSpecPdoText(w) {
    w = w >>> 0;
    var milli = function (v) {
      var f = Math.floor(v % 1000 / 10);
      return String(Math.floor(v / 1000)) + (f ? "." + (f < 10 ? "0" + f : String(f)).replace(/0+$/, "") : "");
    }, range = function (lo, hi, ma) { return milli(lo) + "-" + milli(hi) + "V" + (ma ? " " + milli(ma) + "A" : ""); };
    var kind = w >>> 30, sub = w >>> 28 & 3;
    if (kind === 0) { var mv = (w >>> 10 & 0x3FF) * 50; return (mv > 20000 ? "EPR " : "PD ") + milli(mv) + "V " + milli((w & 0x3FF) * 10) + "A"; }
    if (kind !== 3) return "PDO 0x" + ("0000000" + w.toString(16).toUpperCase()).slice(-8);
    if (sub === 0) return "PPS " + range((w >>> 8 & 0xFF) * 100, (w >>> 17 & 0xFF) * 100, (w & 0x7F) * 50);
    if (sub === 1) { var hi = (w >>> 17 & 0x1FF) * 100; return "AVS " + range((w >>> 8 & 0xFF) * 100, hi, hi ? Math.floor((w & 0xFF) * 1000000 / hi) : 0); }
    if (sub === 2) { var v20 = w & 0x3FF; return "AVS " + range(9000, v20 ? 20000 : 15000, (v20 || (w >>> 10 & 0x3FF)) * 10); }
    return "AVS ";
  }
  function pdSpecListText(words, epr) {
    return words.map(function (w, i) { return w ? (i + (epr ? 8 : 1)) + ": " + pdSpecPdoText(w) : ""; }).filter(Boolean).join("; ") || "empty";
  }
  function decodePdSpecStatus(p) {
    need(p, 17, "pd spec status");
    var fams = PDSPEC_FAMILIES.filter(function (f, i) { return p[6] >> i & 1; });
    return { state: p[10] & 4 && p[0] === 0 ? "listwarn" : p[10] & 2 && p[0] === 0 ? "waiting" : pdSpecName(PDSPEC_STATES, p[0]), stop: pdSpecName(PDSPEC_STOPS, p[1]), start: pdSpecName(PDSPEC_STARTS, p[2]),
             family: pdSpecName(PDSPEC_FAMILIES, p[3]), item: p[4], items: p[5], families: p[6], families_text: fams.join(", ") || "none",
             fails: p[7], passes: p[8], skips: p[9], release_unconfirmed: !!(p[10] & 1),
             reattach: !!(p[10] & 8), cable_refusal: p[10] & 0x70 ? pdSpecName(PDSPEC_CABLE_WHY, p[10] >> 4 & 7) : null,
             save_failed: !!(p[10] & 0x80),   // bit7: the finished run was not saved whole to its card
             // bytes 17.. (newer firmware): what became of the run on its card, and for "same" how often that outcome was seen
             save: p.length >= 19 ? pdSpecName(PDSPEC_SAVES, p[17]) : null, seen: p.length >= 19 ? p[18] : null,
             chained: p.length >= 20 ? !!(p[19] & 1) : null,   // byte 19: the charger test's Then PD Spec started this run
             chain: p.length >= 20 ? pdSpecName(PDSPEC_CHAIN, p[19] >> 1 & 7) : null,   // bits1-3: what the last charger test's Then PD Spec did
             score: u16(p, 11), elapsed_s: u16(p, 13), blob_len: u16(p, 15) };
  }
  function i32(b, i) { return rd32(b, i) | 0; }
  function s16(b, i) { return (b[i] | b[i + 1] << 8) << 16 >> 16; }
  // The PPS_Status fault bits as words ("clean" for none).
  function pdSpecPsText(bits) {
    return PDSPEC_PS_BITS.filter(function (f) { return bits & f[0]; }).map(function (f) { return f[1]; }).join(", ") || "clean";
  }
  // The PDO order finding (result.hpp kOrd* bits, order_name): the first word whose bit is set, else "in order".
  var PDSPEC_ORDER_WORDS = [[2, "5V not first"], [4, "type order"], [8, "voltage order"], [16, "duplicate PDO"], [32, "EPR layout"], [1, "AVS after PPS"]];
  var PDSPEC_ORDER_OK = "in order";
  function pdSpecOrderText(bits) {
    for (var i = 0; i < PDSPEC_ORDER_WORDS.length; i++) if (bits & PDSPEC_ORDER_WORDS[i][0]) return PDSPEC_ORDER_WORDS[i][1];
    return PDSPEC_ORDER_OK;
  }
  // The caps power rules' findings (result.hpp kCapsWords): [key, bit, unit of '#' (b: V whole volts, A 50 mA steps, W whole watts;
  // "" = no '#'), text, the first PD revision it fails on (major << 4 | minor; 0 = never, a note), note (a note at every revision), hard
  // (a fail at every revision: the cable), until (the last revision it fails on, a rule a later one replaced; 0 = none)]; the lowest
  // set bit names the value, none reads PDSPEC_CAPS_PASS. docs/features/PD_SPEC_RULES.md lists the spec sections.
  var PDSPEC_CAPS_WORDS = [
    ["pdp_fixed", 1, "V", "no # fixed", 0x20], ["pdp_fixed", 2, "A", "needs #", 0x20], ["pdp_fixed", 4, "V", "# not allowed", 0x32],
    ["pdp_fixed", 8, "V", "# out of spec", 0x32, true], ["pdp_fixed", 16, "", "no SCE", 0], ["pdp_fixed", 32, "A", "# over cable", 0x20, false, true],
    ["pdp_fixed", 64, "A", "# over PDP", 0x20], ["pdp_fixed", 128, "V", "# W > next V", 0x32], ["pdp_fixed", 256, "", "cable not read", 0x20, true],
    ["pdp_fixed", 512, "", "cable never asked", 0],
    ["pdp_avs", 1, "", "no 15V fixed", 0x32], ["pdp_avs", 2, "V", "max V want #", 0x32], ["pdp_avs", 4, "A", "9-15V want #", 0x32],
    ["pdp_avs", 8, "A", "15-20V want #", 0x32], ["pdp_avs", 16, "", "no SCE", 0], ["pdp_avs", 32, "A", "# over cable", 0x20, false, true], ["pdp_avs", 64, "", "cable not read", 0x20, true],
    ["pdp_pps", 1, "V", "# Prog barred", 0x32], ["pdp_pps", 2, "A", "needs #", 0x30], ["pdp_pps", 4, "", "no SPR AVS", 0x33],
    ["pdp_pps", 8, "", "no AVS yet", 0], ["pdp_pps", 16, "", "no SCE", 0], ["pdp_pps", 32, "", "9V out of spec", 0x32, true],
    ["pdp_pps", 64, "A", "# over cable", 0x20, false, true], ["pdp_pps", 128, "A", "Prog want #", 0x30, false, false, 0x31],
    ["pdp_pps", 256, "V", "no # Prog", 0x30], ["pdp_pps", 512, "", "cable not read", 0x20, true],
    ["pdp_epr", 1, "", "no 20V fixed", 0x31], ["pdp_epr", 2, "", "20V fixed want 5A", 0x31], ["pdp_epr", 4, "", "no 20V Prog", 0x32],
    ["pdp_epr", 8, "W", "AVS PDP want #", 0x31], ["pdp_epr", 16, "", "no SCE", 0],
    ["pdp_epr", 32, "", "EPR, 3A cable", 0x32, true], ["pdp_epr", 64, "A", "# over cable", 0x20, false, true], ["pdp_epr", 128, "V", "# EPR barred", 0x31],
    ["pdp_epr", 256, "", "cable not read", 0x20, true], ["pdp_epr", 512, "", "cable never asked", 0]];
  // The first PD revision each PDO order finding fails on (result.hpp kOrdWords): [bit, rev].
  var PDSPEC_ORDER_REVS = [[2, 0x20], [4, 0x20], [8, 0x20], [16, 0x20], [32, 0x31], [1, 0x32]];
  var PDSPEC_CAPS_PASS = "fits PDP";
  var PDSPEC_CAPS_KEYS = { pdp_fixed: 1, pdp_avs: 1, pdp_pps: 1, pdp_epr: 1 };
  // result.hpp caps_named_bit: the bit a caps cell names and its a / b belong to, kept in lo bits 10..13 (index + 1) by the tool's runs;
  // 0 (an older run, the charger test's Deep stage) or a bit not in the value: the lowest bit.
  function pdSpecCapsNamedBit(key, bits, lo) {
    var i = ((lo || 0) >> 10) & 15, named = i ? 1 << (i - 1) : 0;
    return named & bits ? named : bits & -bits;
  }
  // A decoded cell's lo: the record's lo, or the section form's limit; 0 when not kept.
  function pdSpecCellLo(c) { return c.lo !== undefined && c.lo !== null ? c.lo : c.limit ? c.limit[0] : 0; }
  // A caps rule's finding in the K2's words (spectext::put_word): the named bit's; b undefined: the want is not known ("?").
  function pdSpecCapsText(key, bits, b, lo) {
    var named = pdSpecCapsNamedBit(key, bits, lo);
    var w = PDSPEC_CAPS_WORDS.filter(function (x) { return x[0] === key && (named & x[1]); })[0];
    if (!w) return PDSPEC_CAPS_PASS;
    var want = b === undefined || b === null ? "?" : w[2] === "A" ? String(Math.floor(b / 20)) + (b % 20 ? "." + String((b % 20) * 5).padStart(2, "0").replace(/0$/, "") : "") : String(b);
    return w[3].replace("#", want + w[2]);
  }
  // Why a word check's finding is a note (spectext::put_note): the PD revision the named finding fails from (a caps word's 5th entry;
  // the PDO order's AVS after PPS is R3.2), or a soft finding that is a note at every revision (5th entry 0, or a 6th entry true: out of spec, never a fail).
  function pdSpecNoteText(key, bits, lo) {
    var named = PDSPEC_CAPS_KEYS[key] ? pdSpecCapsNamedBit(key, bits || 0, lo) : bits;
    var w = PDSPEC_CAPS_WORDS.filter(function (x) { return x[0] === key && (named & x[1]); })[0];
    if (PDSPEC_CAPS_KEYS[key] && (bits & 16)) return "no SCE answer: the PDP of the PDOs is a bound";
    if (w && w[3] === "cable never asked") return "the charger did not read the cable, no penalty";
    if (w && (w[4] === 0 || w[5])) return "a note at every revision";
    var rv = function (r) { return (r >> 4) + "." + (r & 15); };
    if (w && w[7]) return "a fail on PD R" + rv(w[4]) + "-" + rv(w[7]);   // a rule a later revision replaced
    var o = PDSPEC_ORDER_REVS.filter(function (x) { return bits & x[0]; })[0];
    return "a fail from PD R" + rv(w ? w[4] : o ? o[1] : 0x32) + " on";
  }
  // The checks that read in words: the PDO order and the caps power rules (pdspec::word_check).
  function pdSpecWordCheck(key) { return key === "pdo_order" || !!PDSPEC_CAPS_KEYS[key]; }
  // The cable limit's finding (tools/pdspec_blob.py limit_word): value 1 an offer over the cable, 2 EPR entered; b = that offer's current in
  // 50 mA, on a pass the EPR refusal's reason (0 = no EPR offered, 0xFF = no reply).
  var PDSPEC_EPR_REFUSED = { 1: "cable not EPR capable", 2: "source failed to become VCONN source", 3: "sink RDO flag clear", 4: "source cannot enter now",
                             5: "PDO flag clear", 255: "no reply" };
  function pdSpecLimitWord(v, b) {
    var out = [], no = b === undefined || b === null;
    if (v & 1) out.push((no ? "an offer" : b / 20 + " A") + " over the cable's limit");
    if (v & 2) out.push("EPR entered");
    if (out.length || no) return out.join(", ") || "limit kept";
    return "limit kept" + (b ? ", EPR refused: " + (PDSPEC_EPR_REFUSED[b] || "reason " + b) : "");
  }
  // A cell's worst value as the K2 words it: PPS_Status bits, the PDO order and caps rule findings as words, the rest by unit. b: a caps
  // rule's want (the detail's b).
  function pdSpecCellText(key, unit, v, b, lo) {
    if (v !== null && v !== undefined && v < PDSPEC_NEVER) {
      if (key === "pps_status") return pdSpecPsText(v);
      if (key === "pdo_order") return pdSpecOrderText(v);
      if (key === "cable_limit") return pdSpecLimitWord(v, b);
      if (PDSPEC_CAPS_KEYS[key]) return pdSpecCapsText(key, v, b, lo);
      if (PDSPEC_GAIN_KEYS[key]) {
        var off = pdSpecOffsetMv(b);
        return pdSpecValue("pct", v) + ", offset " + (off > 0 ? "+" : "") + (off / 1000).toFixed(2) + " V" + (key !== "pps_gain" && pdSpecUnitsBug(v) ? ", units bug" : "");
      }
    }
    return pdSpecValue(unit, v);
  }
  // The caps findings by the PD revision their rule comes from (tools/pdspec_blob.py caps_split / caps_families, result.hpp caps_split are
  // the reference; tests/fixtures/pdspec/caps_families.tsv locks all three): fail / note masks, bit i = PDSPEC_CAPS_FAMS[i].
  var PDSPEC_CAPS_FAMS = [["r20", "Caps R2.0"], ["r30", "Caps R3.0"], ["r31", "Caps R3.1"], ["r32", "Caps R3.2"], ["r33", "Caps R3.3"]];
  var PDSPEC_CAPS_NO_SCE = 16;
  function pdSpecCapsRevIndex(rev) { return rev >= 0x33 ? 4 : rev === 0x32 || rev === 0 ? 3 : rev === 0x31 ? 2 : rev === 0x30 ? 1 : 0; }
  // result.hpp caps_fails: whether a caps word's finding fails at the revision heard (0 = no Revision answer: only a hard word fails).
  function pdSpecCapsFails(w, heard) {
    if (w[5] || !w[4]) return false;
    if (w[6]) return true;
    return !!heard && heard >= w[4] && (!w[7] || heard <= w[7]);
  }
  function pdSpecCapsJudge(key, heard) {
    var hard = 0, notes = 0;
    PDSPEC_CAPS_WORDS.forEach(function (w) {
      if (w[0] !== key) return;
      if (w[6]) hard |= w[1];
      else if (w[1] !== PDSPEC_CAPS_NO_SCE && !pdSpecCapsFails(w, heard)) notes |= w[1];
    });
    return { hard: hard, notes: notes };
  }
  // result.hpp claim_loose: the caps words a run stored before the claim computed by the strictest rules; a note at a header claim there.
  var PDSPEC_CLAIM_LOOSE = { pdp_fixed: 1, pdp_pps: 2 | 128 | 256 };
  // result.hpp word_fail_bits: the finding bits of a word check that fail at the revision claimed (tests/fixtures/pdspec/word_verdicts.tsv
  // locks it to the engine); claim 0 (not known): the order rules up to R3.1 still fail; legacy: a header claim on a run from before it.
  function pdSpecWordFailBits(key, bits, heard, legacy) {
    if (key === "pdo_order") return bits & PDSPEC_ORDER_REVS.reduce(function (m, x) { return x[1] <= (heard || 0x31) ? m | x[0] : m; }, 0);
    if (!PDSPEC_CAPS_KEYS[key]) return 0;
    var j = pdSpecCapsJudge(key, heard);
    return bits & (j.hard | ((bits & PDSPEC_CAPS_NO_SCE) ? 0 : ~(j.notes | PDSPEC_CAPS_NO_SCE | (legacy ? PDSPEC_CLAIM_LOOSE[key] || 0 : 0))));
  }
  function pdSpecOrderCell(checks) {
    var c = (checks || []).filter(function (x) { return x.key === "pdo_order"; })[0];
    return c && c.verdict !== "pending" && c.verdict !== "skip" && (c.n || c.count) ? c : null;
  }
  // The revision the source answered (its Revision message): the PdoOrder cell's b; 0 = none; null = no order cell measured (the run's
  // revision is not known: its word cells stay as kept).
  function pdSpecHeard(checks) {
    var c = pdSpecOrderCell(checks);
    return c ? c.b || 0 : null;
  }
  // result.hpp claim_of: the revision the source claims, its Revision answer (order cell b), else its header (order cell lo since the
  // claim, else the record's revision byte: a run from before it, legacy). {code, from: "revision" | "header" | "none", header, legacy}.
  // epr: an EPR check measured (pdSpecEprSeen); it raises the claim to R3.1 (result.hpp kClaimEpr in lo says the same on new runs).
  function pdSpecClaimOf(b, lo, meta, epr) {
    var h0 = lo & ~0x100, ok = lo >= 0 && lo < 0x200 && (h0 === 0x20 || h0 === 0x30 || (h0 === 0 && lo !== 0));   // a claim's lo only
    var hl = ok ? h0 : 0, c;
    epr = !!epr || (ok && (lo & 0x100) !== 0);
    if (b) c = { code: b, from: "revision", header: hl, legacy: false, answer: b };
    else if (hl) c = { code: hl, from: "header", header: hl, legacy: false, answer: 0 };
    else {
      var h = ok ? 0 : meta >= 0x30 ? 0x30 : meta >= 0x20 ? 0x20 : 0;   // no answer kept: the byte is the header's claim
      c = h ? { code: h, from: "header", header: h, legacy: true, answer: 0 } : { code: 0, from: "none", header: 0, legacy: false, answer: 0 };
    }
    if (epr && c.code < 0x31) { c.code = 0x31; c.from = "epr"; }
    return c;
  }
  // An EPR check measured (result.hpp epr_check): the EPR caps rule, EPR keep-alive, the EPR AVS walk.
  function pdSpecEprSeen(checks) {
    return (checks || []).some(function (c) {
      return (c.key === "pdp_epr" || c.key === "epr_keepalive" || /^eavs_/.test(c.key)) && c.verdict !== "skip" && c.verdict !== "pending";
    });
  }
  // A run's claim from its order cell, its revision byte (meta.revision) and its EPR checks; null = no order cell measured.
  function pdSpecClaim(checks, revision) {
    var c = pdSpecOrderCell(checks);
    return c ? pdSpecClaimOf(c.b || 0, c.lo || 0, revision || 0, pdSpecEprSeen(checks)) : null;
  }
  // The word checks judged again from their bits and the revision claimed (result.hpp word_verdict), as the K2 does when it reads a
  // stored run: a re-tag of the rule tables needs no re-run. claim: a pdSpecClaim, or the record's revision byte (a number, 0 = none
  // kept). value / count: the cell's fields (a decoded blob: worst / n). Returns the claim (null: not known, nothing judged again).
  function pdSpecRejudge(checks, claim, value, count) {
    value = value || "worst"; count = count || "n";
    if (claim === undefined || typeof claim === "number") claim = pdSpecClaim(checks, claim || 0);
    if (!claim) return null;
    checks.forEach(function (c) {
      if (!pdSpecWordCheck(c.key) || (c.verdict !== "pass" && c.verdict !== "fail" && c.verdict !== "unverified")) return;
      var v = c[value];
      if (!c[count] || v === null || v === undefined || v >= PDSPEC_NEVER) return;
      c.verdict = pdSpecWordFailBits(c.key, v, claim.code, claim.legacy) ? "fail" : v ? "unverified" : "pass";
      c.fails = c.verdict === "fail" ? 1 : 0;
      if (c.penalty !== undefined) c.penalty = pdSpecPenalty({ weight: c.weight || 0 }, c[count], c.fails);
    });
    return claim;
  }
  // The fixed set and PPS caps rules (src/pdspec/caps_rules.cpp fixed_set / pps, locked by tests/fixtures/pdspec/caps_lists.tsv) over a
  // stored list's raw words: o = {pdp_w: the SCEDB's PDP W (0 = none), cable5, heard}. -> {fixed: {bits, a, b}, pps: {bits, a, b, skip}}.
  // A stored run's list is judged again with it, so the rules added since the run show on its page.
  function pdSpecCapsRules(raws, o) {
    var pdos = [], n = Math.min(raws.length, 7);
    for (var i = 0; i < n; i++) {
      var r = raws[i] >>> 0, t = r >>> 30, d = { raw: r, type: "other", max_mv: 0, max_ma: 0, max_mw: 0 };
      if (t === 0) { d.type = "fixed"; d.max_mv = ((r >>> 10) & 0x3FF) * 50; d.max_ma = (r & 0x3FF) * 10; d.max_mw = Math.floor(d.max_mv * d.max_ma / 1000); }
      else if (t === 3 && ((r >>> 28) & 3) === 0) { d.type = "pps"; d.max_mv = ((r >>> 17) & 0xFF) * 100; d.max_ma = (r & 0x7F) * 50; }
      else if (t === 3) d.type = "avs";
      if (!r || (d.type === "fixed" && d.max_mv > 20000) || (d.type === "avs" && (r >>> 28) === 0xD)) break;   // spr_count
      pdos.push(d);
    }
    var k = pdos.length, heard = o.heard || 0, cable5 = !!o.cable5, pdpW = o.pdp_w || 0;
    var maxFixed = pdos.reduce(function (m, d) { return d.type === "fixed" && d.max_mv <= 20000 && d.max_mw > m ? d.max_mw : m; }, 0);
    var pmax = Math.min(pdpW ? pdpW * 1000 : maxFixed, 100000), present = Math.min(Math.min(maxFixed, 100000), pmax);
    var r33 = heard >= 0x33, r30 = heard === 0x30, pre32 = !!heard && heard < 0x32, eprSrc = k > 0 && pdos[0].type === "fixed" && !!((pdos[0].raw >>> 23) & 1);
    var pdpExt = pdpW ? Math.min(pdpW, 100) : 0;
    var amps50 = function (ma) { return Math.min(Math.floor((ma + 25) / 50), 255); };
    var hit = function (f, bit, pos, b) {
      if (!f.bits || bit < (f.bits & -f.bits)) { f.a = pos; f.b = Math.min(b, 255); }
      f.bits |= bit;
    };
    var findFixed = function (mv) { for (var i = 0; i < k; i++) if (pdos[i].type === "fixed" && pdos[i].max_mv === mv) return i; return -1; };
    var REQ_MV = [5000, 9000, 15000, 20000], REQ_ABOVE = [0, 15000, 27000, 45000];
    var fx = { bits: 0, a: 0, b: 0 }, top = 5000, j, i2, d2;
    for (j = 0; j < 4; j++) {
      var req = (pre32 ? present : pmax) > REQ_ABOVE[j];
      if (req) top = REQ_MV[j];
      var at = findFixed(REQ_MV[j]);
      if (at < 0) {
        if (req && (j === 0 || present > 15000) && !(r33 && j >= 2 && present <= 27000)) hit(fx, 1, 0, REQ_MV[j] / 1000);
        continue;
      }
      if (!req) continue;
      var cap = j === 3 && cable5 && !eprSrc ? 5000 : 3000;
      var want = Math.min(Math.floor(Math.floor(present / (REQ_MV[j] / 1000)) / 10) * 10, cap);
      if (pdos[at].max_ma < want) hit(fx, 2, at + 1, amps50(want));
    }
    for (i2 = 1; i2 < k; i2++) {
      d2 = pdos[i2];
      if (d2.type !== "fixed" || d2.max_mv > 20000) continue;
      var bit = !eprSrc && d2.max_mv <= 9000 && d2.max_mv <= top ? 0 : 8;
      for (j = 0; j < 4; j++) if (d2.max_mv === REQ_MV[j]) bit = pmax > REQ_ABOVE[j] ? 0 : 4;
      if (bit) hit(fx, bit, i2 + 1, Math.floor((d2.max_mv + 500) / 1000));
    }
    for (i2 = 0; i2 < k; i2++) {
      d2 = pdos[i2];
      if (d2.type !== "fixed" || d2.max_mv > 20000 || !d2.max_mv) continue;
      var step = d2.max_mv * 10, capMa = Math.floor((pdpExt * 1000000 + step - 1) / step) * 10;
      if (pdpExt && d2.max_ma > capMa) hit(fx, 64, i2 + 1, amps50(capMa));
      for (j = i2 + 1; j < k; j++) {
        var h = pdos[j];
        if (h.type === "fixed" && h.max_mv > d2.max_mv && h.max_mv <= 20000 && d2.max_mw > h.max_mw + Math.floor((d2.max_mv + h.max_mv) / 100)) {
          hit(fx, 128, i2 + 1, Math.floor((d2.max_mv + 500) / 1000));
          break;
        }
      }
    }
    var pp = { bits: 0, a: 0, b: 0, skip: false }, any = false;
    var avs = pdos.some(function (d) { return d.type === "avs" && (d.raw >>> 28) === 0xE; });
    var bounds = function (v, div, pdp) {
      var rd = Math.floor(Math.floor(pdp / v) / 50) * 50;
      if (div) return { lo: rd > 3000 && !cable5 ? 3000 : rd, hi: rd };
      return { lo: 3000, hi: cable5 ? Math.max(rd, 3000) : 3000 };
    };
    for (i2 = 0; i2 < k; i2++) {
      d2 = pdos[i2];
      if (d2.type !== "pps") continue;
      any = true;
      var v = d2.max_mv <= 11000 ? 9 : d2.max_mv <= 16000 ? 15 : 20;
      if (r33 && ((v === 9 && pmax > 45000) || (v === 15 && pmax >= 60000))) continue;
      var allowed = v === 9 ? pmax > 15000 && (r33 ? pmax <= 45000 : pmax < 45000) : v === 15 ? pmax > 27000 && pmax < 60000 : pmax > 45000;
      if (!allowed) {
        hit(pp, v === 9 ? 32 : 1, i2 + 1, v);
        var rd = Math.floor(Math.floor(pmax / v) / 50) * 50, lo = Math.min(rd, cable5 ? 5000 : 3000), hi = cable5 ? lo : rd;
        if (d2.max_ma < lo || d2.max_ma > hi) hit(pp, 128, i2 + 1, amps50(d2.max_ma < lo ? lo : hi));
        continue;
      }
      var b = bounds(v, v === 9 ? pmax < 27000 : v === 15 ? pmax < 45000 : true, pmax);
      if (r33) { var rb = bounds(v, true, Math.floor(present / 1000) * 1000); b = { lo: Math.min(b.lo, rb.lo), hi: Math.max(b.hi, rb.hi) }; }
      if (r30) b = { lo: Math.min(b.lo, Math.min(3000, Math.floor(Math.floor(pmax / v) / 50) * 50)), hi: Math.max(b.hi, 3000) };   // V1.1: 3 A or PDP / V
      if (d2.max_ma < b.lo) hit(pp, 2, i2 + 1, amps50(b.lo));
      else if (d2.max_ma > b.hi) hit(pp, 2, i2 + 1, amps50(b.hi));
    }
    if (!any) pp.skip = true;
    else {
      var have = [false, false, false];
      pdos.forEach(function (d) { if (d.type === "pps" && d.max_mv > 6000) have[d.max_mv <= 11000 ? 0 : d.max_mv <= 16000 ? 1 : 2] = true; });
      var need = [pmax > 15000 && (r33 ? pmax <= 45000 : pmax < 45000), pmax > 27000 && pmax < 60000, pmax > 45000], PV = [9, 15, 20];
      for (j = 0; j < 3; j++) if (need[j] && !have[j] && !(r33 && present < PV[j] * 1000)) hit(pp, 256, 0, PV[j]);
      if (!avs && r33) hit(pp, o.skedb ? 4 : 8, 0, 0);
    }
    return { fixed: fx, pps: pp };
  }
  // The fixed set and PPS cells of a stored run with the rules added since (pdSpecCapsRules over the run's list), in place. Only when the
  // list, the PDP basis and a cable reading give back the bits the run kept under the rules it knew (else the cells stay as kept); the
  // cable limit and the SPR AVS bits are the run's own.
  function pdSpecListBits(checks, raws, meta) {
    var by = {};
    checks.forEach(function (c) { by[c.key] = c; });
    var fx = by.pdp_fixed, pp = by.pdp_pps, claim = pdSpecClaim(checks, meta && meta.revision), heard = claim ? claim.code : null;
    if (heard === null) return false;
    var live = function (c) { return c && c.n && (c.verdict === "pass" || c.verdict === "fail" || c.verdict === "unverified") && c.worst !== null && c.worst < PDSPEC_NEVER && !(c.worst & PDSPEC_CAPS_NO_SCE); };
    if (!live(fx)) return false;
    if ((fx.lo >> 10) & 15) return false;   // a run that keeps its named bit (caps_named_lo) was judged by today's rules
    var pdpW = (fx.lo & 0x100) ? fx.lo & 0xFF : 0;
    var KEEP = { pdp_fixed: 32, pdp_pps: 4 | 8 | 64 }, NEW = { pdp_fixed: 64 | 128, pdp_pps: 128 | 256 };
    var same = function (c, f, key) { return !c || ((f.bits & ~NEW[key]) & ~KEEP[key]) === (c.worst & ~NEW[key] & ~KEEP[key]); };
    var c5s = meta && meta.cable && meta.cable_ma >= 5000 ? [true, false] : [false, true];
    for (var t = 0; t < 2; t++) {
      // the rules the run knew: R3.2's fixed set at every revision, no new bit
      var old = pdSpecCapsRules(raws, { pdp_w: pdpW, cable5: c5s[t], heard: heard >= 0x32 || !heard ? heard : 0x32 });
      if (!same(fx, old.fixed, "pdp_fixed") || (live(pp) && !same(pp, old.pps, "pdp_pps"))) continue;
      var now = pdSpecCapsRules(raws, { pdp_w: pdpW, cable5: c5s[t], heard: heard });
      [[fx, now.fixed, "pdp_fixed"], [pp, now.pps, "pdp_pps"]].forEach(function (x) {
        var c = x[0], f = x[1];
        if (!live(c)) return;
        var bits = f.bits | (c.worst & KEEP[x[2]]);
        if (bits === c.worst) return;
        if ((bits & -bits) !== (c.worst & -c.worst) || !c.worst) { c.a = f.a; c.b = f.b; }
        c.worst = bits;
        delete c.text; delete c.limit_text; delete c.at_text;   // the page words them again
      });
      return true;   // the bits are the claim's own now
    }
    return false;
  }
  // A decoded run as kept (a published charger.json's pdspec, decoded by an older page): its word checks at today's rule tables, the
  // tally, score, groups and caps families with them. A copy; a run from before the word checks (PSC1) comes back as it was.
  // list: the list's raw words (a charger.json card.list.pdos): the fixed set and PPS cells are judged again over it (pdSpecListBits).
  function pdSpecRejudgeRun(d, list) {
    if (!d || !d.checks) return d;
    var checks = d.checks.map(function (c) { return Object.assign({}, c); }), claim = null;
    if (d.version !== 1) {
      claim = pdSpecClaim(checks, d.meta && d.meta.revision);
      if (list && list.length && pdSpecListBits(checks, list, d.meta) && claim) claim.legacy = false;
      pdSpecRejudge(checks, claim);
    }
    var out = pdSpecRescore(Object.assign({}, d, { checks: checks }));
    if (d.tally) {
      out.tally = {};
      Object.keys(d.tally).forEach(function (k) { out.tally[k] = 0; });
      checks.forEach(function (c) { if (c.verdict in out.tally) out.tally[c.verdict]++; });
    }
    if (d.groups) out.groups = pdSpecGroups(checks);
    if (d.caps_families) out.caps_families = pdSpecCapsFamilies(checks, d.meta, claim);
    if (claim) out.claim = pdSpecClaimSum(checks, claim);
    return out;
  }
  // The revision-claim line (result.hpp claim_sum): the rules of the claimed revision and the ones before it the run missed (the fail
  // bits of its word checks), the first named; a run with the PDP rules skipped says they were not judged. claim: pdSpecClaim.
  var PDSPEC_WORD_KEYS = ["pdo_order", "pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr"];   // the K2's Caps cells (kToolOrder)
  function pdSpecRevName(code) { return "R" + (code >> 4) + "." + (code & 15); }
  function pdSpecClaimSum(checks, claim, value, count) {
    value = value || "worst"; count = count || "n";
    if (!claim || !claim.code) return null;
    var out = { code: claim.code, from: claim.from, header: claim.header, legacy: !!claim.legacy,
                disagree: claim.from === "revision" && !!claim.header && (claim.header >> 4) !== (claim.code >> 4),
                missed: 0, first: null, first_key: null, first_bit: 0, caps_judged: 0, caps_skip: null };
    PDSPEC_WORD_KEYS.forEach(function (key) {
      var c = (checks || []).filter(function (x) { return x.key === key; })[0];
      if (!c) return;
      if (c.verdict === "skip") { if (key === "pdp_fixed") out.caps_skip = c.skip || "skipped"; return; }
      var v = c[value];
      if ((c.verdict !== "pass" && c.verdict !== "fail" && c.verdict !== "unverified") || !c[count] || v === null || v === undefined || v >= PDSPEC_NEVER) return;
      if (key !== "pdo_order") out.caps_judged++;
      var f = pdSpecWordFailBits(key, v, claim.code, claim.legacy);
      for (var b = 1; b <= f; b <<= 1) {
        if (!(f & b)) continue;
        out.missed++;
        if (out.first) continue;
        out.first_key = key; out.first_bit = b;
        var d = PDSPEC_CHECKS.filter(function (x) { return x.key === key; })[0], t;
        if (key === "pdo_order") t = pdSpecOrderText(b);
        else if (b === pdSpecCapsNamedBit(key, v, pdSpecCellLo(c))) t = pdSpecCapsText(key, b, c.b);
        else { var w = PDSPEC_CAPS_WORDS.filter(function (x) { return x[0] === key && x[1] === b; })[0]; t = w ? w[3].replace("#", "?" + (w[2] || "")) : "?"; }   // its value is the named bit's: the unit only
        out.first = (d ? d.label : key) + ": " + t;
      }
    });
    var rv = pdSpecRevName(claim.code);
    out.verdict = out.missed ? "fail" : "pass";
    var said = claim.answer ? "Revision says " + pdSpecRevName(claim.answer) : claim.header ? "header says " + pdSpecRevName(claim.header) : "";
    out.head = "Claims " + rv + (claim.from === "revision" ? out.disagree ? " (Revision; header says " + pdSpecRevName(claim.header) + ")" : " (Revision)"
                                 : claim.from === "epr" ? " (EPR" + (said ? "; " + said : "") + ")" : " (header)");
    out.body = out.missed ? out.missed + " of " + rv + "'s rules missed, first: " + out.first
             : out.caps_judged || !out.caps_skip ? "meets " + rv : "meets " + rv + " on PDO order; PDP rules not judged (" + out.caps_skip + ")";
    out.text = out.head + ": " + out.body;
    return out;
  }
  function pdSpecCapsSplit(key, bits, heard, legacy) {
    if (bits & PDSPEC_CAPS_NO_SCE) return { fail: 0, note: 0 };
    var j = pdSpecCapsJudge(key, heard), fail = 0, note = 0;
    if (legacy) j.notes |= PDSPEC_CLAIM_LOOSE[key] || 0;
    PDSPEC_CAPS_WORDS.forEach(function (w) {
      if (w[0] !== key || !(bits & w[1])) return;
      var f = 1 << pdSpecCapsRevIndex(w[4]);
      if ((j.hard & w[1]) || !(j.notes & w[1])) fail |= f; else note |= f;
    });
    return { fail: fail, note: note & ~fail };
  }
  // The PDO order apart, then one entry per revision: key, name, fail / notes (checks with a failing / a note finding in it), selected
  // (the run asked for it), worst (the first failing check's finding in it).
  function pdSpecCapsFamilies(checks, meta, claim) {
    if (claim === undefined) claim = pdSpecClaim(checks, meta && meta.revision);
    var heard = claim ? claim.code : 0, legacy = !!(claim && claim.legacy), mask = (meta && meta.families) || 0, by = {};   // the Revision answer, as the K2 judges
    checks.forEach(function (c) { by[c.key] = c; });
    var out = [{ key: "order", name: "Caps order", fail: 0, notes: 0, selected: true, worst: null }];
    PDSPEC_CAPS_FAMS.forEach(function (f, i) {
      out.push({ key: f[0], name: f[1], fail: 0, notes: 0, selected: !(mask & PDSPEC_FAM_NEW) || !!((mask >> (8 + i)) & 1), worst: null });
    });
    ["pdo_order", "pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr"].forEach(function (key) {
      var c = by[key];
      if (!c || (c.verdict !== "fail" && c.verdict !== "pass" && c.verdict !== "unverified") || (c.verdict !== "fail" && !c.worst)) return;
      var bits = c.worst && c.worst < PDSPEC_NEVER ? c.worst : 0, f, nt;
      if (key === "pdo_order") { f = c.verdict === "fail" ? 1 : 0; nt = 1 - f; }
      else {
        var s = pdSpecCapsSplit(key, bits, heard, legacy);
        f = s.fail; nt = s.note;
        if (c.verdict === "fail" && !f) {   // the cell is the authority: a fail the rule words do not explain sits with its first word
          var w0 = PDSPEC_CAPS_WORDS.filter(function (w) { return w[0] === key && (bits & w[1]); })[0];
          f = 1 << pdSpecCapsRevIndex(w0 ? w0[4] : 0x32); nt = 0;
        } else if (c.verdict !== "fail") { nt = f | nt; f = 0; }
      }
      for (var i = 0; i < (key === "pdo_order" ? 1 : PDSPEC_CAPS_FAMS.length); i++) {
        var e = out[key === "pdo_order" ? 0 : 1 + i], fl = key === "pdo_order" ? f : (f >> i) & 1, nl = key === "pdo_order" ? nt : (nt >> i) & 1;
        if (fl) {
          e.fail++;
          if (!e.worst) {
            var own = key === "pdo_order" ? bits : PDSPEC_CAPS_WORDS.filter(function (w) { return w[0] === key && (bits & w[1]) && pdSpecCapsRevIndex(w[4]) === i; })
              .reduce(function (m, w) { return m | w[1]; }, 0) || bits;
            var lo = pdSpecCellLo(c), same = own === bits || pdSpecCapsNamedBit(key, own, lo) === pdSpecCapsNamedBit(key, bits, lo);
            e.worst = { key: key, label: c.label, text: pdSpecCellText(key, c.unit, own, same ? c.b : undefined, lo) };
          }
        } else if (nl) e.notes++;
      }
    });
    return out;
  }
  function pdSpecStepText(kind, cls) { return cls >= 3 ? "slams" : PDSPEC_STEPS[kind][cls] + " mV"; }
  // The blob (tools/pdspec_blob.py is the reference): magic "PSC1" .. "PSC3", a 16 byte header (PSC3: 24, with the families, cable, revision and notes), one 20 byte aggregate per check, 32 bytes
  // of timers, 20 bytes per transition, then 14 per PPS point (PSC1: 21 checks) or 28 per programmable pass (PSC2: header byte 13 is the
  // check count, 14 the caps note, 15 the options, bit 0 = the 20 mV class swept the whole window).
  // The probe lists (toggle.hpp ProbeLists: the record's lists section, the blob's tail after the provenance) at b[o]: [the lists, the
  // offset past them]. toggles: the toggle map's windows; updown: P55's up/down spans; *_more: past the caps (4 an APDO, 8 a run).
  var PDSPEC_TOGGLE_PHASES = ["not revisited", "toggling", "stuck high", "stuck low", "quiet"];
  function decodePdSpecLists(b, o) {
    if (o >= b.length || o + 1 + b[o] > b.length || b[o] < 3) throw new FrameError("PD Spec probe lists are cut short");
    var end = o + 1 + b[o], nt = b[o + 1] & 15, ns = b[o + 1] >> 4;
    if (3 + 11 * nt + 7 * ns > b[o]) throw new FrameError("PD Spec probe lists are cut short");
    var i8 = function (x) { return x > 127 ? x - 256 : x; };
    var out = { toggles: [], toggles_more: b[o + 2], updown: [], updown_more: b[o + 3] }, p = o + 4;
    for (var i = 0; i < nt; i++, p += 11) {
      var lo = b[p + 2] | b[p + 3] << 8, ph = b[p] >> 4 & 7;
      out.toggles.push({ apdo: b[p] & 15, avs: !!(b[p + 1] & 8), lo_mv: lo, hi_mv: b[p + 4] | b[p + 5] << 8, at_mv: b[p + 6] | b[p + 7] << 8,
                         size_mv: 10 * b[p + 8], trend_mv: 10 * i8(b[p + 9]), phase: ph < PDSPEC_TOGGLE_PHASES.length ? PDSPEC_TOGGLE_PHASES[ph] : ph,
                         fine: !!(b[p + 1] & 1), zoomed: !!(b[p + 1] & 2), revisited: !!(b[p + 1] & 4), looks: b[p + 10] & 15, seen: b[p + 10] >> 4 });
    }
    for (var j = 0; j < ns; j++, p += 7)
      out.updown.push({ apdo: b[p] & 15, avs: !!(b[p] & 16), lo_mv: b[p + 1] | b[p + 2] << 8, hi_mv: b[p + 3] | b[p + 4] << 8,
                        worst_mv: 10 * i8(b[p + 5]), n: b[p + 6] });
    return [out, end];
  }
  function decodePdSpecBlob(b) {
    if (b.length < 16 || b[0] !== 0x50 || b[1] !== 0x53 || b[2] !== 0x43 || b[3] < 0x31 || b[3] > 0x33) {
      throw new FrameError("not a PD Spec Check blob (magic PSC1 / PSC2 / PSC3)");
    }
    var version = b[3] - 0x30, nTr = b[6], nRec = b[7], hdr = version >= 3 ? PDSPEC_HEADER3 : PDSPEC_HEADER;
    if (b.length < hdr) throw new FrameError("PD Spec Check blob is " + b.length + " bytes, its header needs " + hdr);
    var n = version === 1 ? PDSPEC_PSC1_CHECKS : b[13];
    if (n > PDSPEC_CHECKS.length) throw new FrameError("PD Spec Check blob has " + n + " checks, this page knows " + PDSPEC_CHECKS.length);
    var rec = version === 1 ? 14 : 28, total = hdr + n * 20 + 32 + nTr * 20 + nRec * rec;
    if (b.length < total) throw new FrameError("PD Spec Check blob is " + b.length + " bytes, its header needs " + total);
    var meta = null;
    if (version >= 3) {
      var fams = u16(b, 16);
      meta = { families: fams, families_text: pdSpecFamText(fams), cable: b[18], cable_ma: b[19] * 50, cable_mv: b[20] * 1000,
               cable_text: pdSpecCableText(b[18], b[19], b[20]), revision: b[21], revision_text: pdSpecRevText(b[21]), notes: b[22] };
    }
    var checks = PDSPEC_CHECKS.slice(0, n).map(function (d, k) {
      var o = hdr + k * 20, fails = u16(b, o + 6), cnt = u16(b, o + 4);
      return { key: d.key, label: d.label, kind: d.kind, unit: d.unit, weight: d.weight,
               verdict: pdSpecName(PDSPEC_VERDICTS, b[o]), skip: b[o + 1] ? pdSpecName(PDSPEC_SKIPS, b[o + 1]) : null,
               n: cnt, fails: fails, penalty: pdSpecPenalty(d, cnt, fails, pdSpecMarginal(d.key, pdSpecName(PDSPEC_VERDICTS, b[o]))),
               worst: cnt ? i32(b, o + 8) : null,
               lo: i32(b, o + 12), hi: i32(b, o + 16), a: b[o + 2], b: b[o + 3] };
    });
    checks.forEach(function (c) {   // each key only when set (goldens)
      if (pdSpecMarginal(c.key, c.verdict)) c.marginal = true;
      if (c.key === "source_reset" && c.a) c.at_text = pdSpecAt(c);
    });
    var o = hdr + n * 20, w = [];
    for (var i = 0; i < 8; i++) w.push(rd32(b, o + 4 * i));
    var t16 = function (v) { return v === 0xFFFF ? null : v; }, t32 = function (v) { return v === 0xFFFFFFFF ? null : v; };
    var t01 = function (v) { return v === 0xFFFF ? null : v / 10; };
    var timers = { pps_ka_ms: t32(w[0]), epr_ka_ms: t32(w[1]), hr_from_mv: w[2] & 0xFFFF, hr_off_ms: t16(w[2] >>> 16), hr_dark_ms: t16(w[3] & 0xFFFF),
                   hr_on_ms: t16(w[3] >>> 16), hr_caps_ms: t16(w[4] & 0xFFFF), det_from_mv: w[4] >>> 16, det_off_ms: t16(w[5] & 0xFFFF),
                   det_back_ms: t16(w[5] >>> 16), poll_gap_ms: w[6],
                   // word 7 (0 before): the K2's own longest main-loop stage of the run (ms), and the timings read late, left unjudged
                   k2_stall_ms: w[7] & 0xFFFF, k2_stall_stage: (w[7] >>> 16) & 0xFF, suspect: w[7] >>> 24 };
    o += 32;
    var transitions = [];
    for (i = 0; i < nTr; i++, o += 20) {
      var acc = u16(b, o + 4), fl = b[o + 2];
      transitions.push({ from: b[o], to: b[o + 1], flags: PDSPEC_TR_FLAGS.filter(function (f) { return fl & f[0]; }).map(function (f) { return f[1]; }),
                         accept_ms: acc === 0xFFFF ? null : acc / 10, psrdy_ms: t16(u16(b, o + 6)), start_ms: t16(u16(b, o + 8)), band_ms: t16(u16(b, o + 10)),
                         psrdy_mv: u16(b, o + 12) || null, peak_mv: u16(b, o + 14) || null, final_mv: u16(b, o + 16) || null, gap_ms: u16(b, o + 18) });
    }
    var pps = [], passes = [];
    for (i = 0; i < nRec; i++, o += rec) {
      if (version === 1) {
        pps.push({ pos: b[o], steps: b[o + 1], mono_fails: b[o + 2], acc_fails: b[o + 3], set_mv: u16(b, o + 4), worst_err_mv: s16(b, o + 6),
                   min_delta_mv: s16(b, o + 8), max_delta_mv: s16(b, o + 10), max_settle_ms: u16(b, o + 12) / 10 });
        continue;
      }
      var kind = b[o + 1] & PDSPEC_PASS_AVS ? "avs" : "pps", cls = b[o + 1] & 0x7F, dmin = s16(b, o + 14), over = s16(b, o + 16), st = b[o + 26];
      passes.push({ pos: b[o], kind: kind, "class": cls, step: pdSpecStepText(kind, cls), lo_mv: u16(b, o + 4), hi_mv: u16(b, o + 6),
                    steps: u16(b, o + 2), band_ms: t01(u16(b, o + 8)), psrdy_ms: t01(u16(b, o + 10)), worst_err_mv: s16(b, o + 12),
                    min_delta_mv: dmin === 0x7FFF ? null : dmin, over_mv: over === -0x7FFF ? null : over, out_ms: t01(u16(b, o + 18)),
                    fails: { band: b[o + 20], ps_rdy: b[o + 21], monotonic: b[o + 22], accuracy: b[o + 23], overshoot: b[o + 24], transient: b[o + 25] },
                    status: st, status_text: kind === "pps" ? pdSpecPsText(st) : null, track: !!b[o + 27] });
    }
    var caps_change = null;   // PSC3 header byte 23 = 1: a 68 byte trailer (pdspec::CapsChange) ends the blob
    if (version >= 3 && b[23] === 1) {
      if (b.length < o + 68) throw new FrameError("PD Spec Check blob is " + b.length + " bytes, its list-change trailer needs " + (o + 68));
      var words = function (at) { var l = []; for (var k = 0; k < 7; k++) l.push(rd32(b, at + 4 * k)); return l; };
      caps_change = { why: pdSpecName(PDSPEC_CHG, b[o]), fault: b[o + 1] ? pdSpecName(PDSPEC_FAULTS, b[o + 1]) : null, pos: b[o + 2], epr: !!(b[o + 3] & 1),
                      cont: !!b[o + 7], family: pdSpecName(PDSPEC_FAMILIES, b[o + 4]), item: b[o + 5], items: b[o + 6], at_ms: rd32(b, o + 8),
                      old: words(o + 12), "new": words(o + 40) };
    }
    // The fingerprint tail (pdspec::kFpBytes, 1.4 on): the charger's report_card fingerprint, the blob's last 4 bytes, after the
    // trailer; an older blob ends without it (fp null).
    var end = o + (caps_change ? 68 : 0), fp = version >= 3 && b.length >= end + 4 ? rd32(b, end) : null;
    // The provenance tail (pdspec::kProvBytes, 1.4.2 on): the build and the cable the charger saw, after the fingerprint.
    var prov = version >= 3 && b.length >= end + 34 ? decodeProv(b.slice(end + 4, end + 34)) : null;
    // The probe lists tail (pdspec::ProbeLists, 1.4.3 on): the toggle map and the up/down spans, after the provenance. Found by the
    // length like the tails before it: bytes there that are not a whole list read as none, as an older reader takes them.
    var lists = null, segment = null;
    if (version >= 3 && b.length > end + 34) try {
      var dl = decodePdSpecLists(b, end + 34);
      lists = dl[0];
      if (b.length >= dl[1] + 17) {   // the segment tag (pdspec::SegTag, 1.4.4 on): this run is one list's part of a START a list change split
        var o2 = dl[1];
        segment = { continues: !!(b[o2] & 1), next_pass: !!(b[o2] & 2), same: !!(b[o2] & 4), "pass": b[o2 + 2], index: b[o2 + 1], events: b[o2 + 3], fresh: b[o2 + 4], act: PDSPEC_ACTS[b[o2 + 5]] || b[o2 + 5], act_pos: b[o2 + 6],
                    act_mv: u16(b, o2 + 7), list_id: rd32(b, o2 + 9), next_id: rd32(b, o2 + 13) };
        if (!lists.toggles.length && !lists.updown.length && !lists.toggles_more && !lists.updown_more) lists = null;   // the header-only list that carries the tag
      }
    } catch (e) { if (!(e instanceof FrameError)) throw e; }
    var claim = null;
    if (version >= 2) claim = pdSpecRejudge(checks, meta ? meta.revision : 0);   // the word checks at today's rule tables
    // From the checks' counts, not the header's score: a blob saved by older firmware carries weight x fails there.
    var score = pdSpecTotal(checks);
    var tally = { pass: 0, fail: 0, skip: 0, unverified: 0 };
    checks.forEach(function (c) { if (c.verdict in tally) tally[c.verdict]++; });
    var res = { version: version, caps_change: caps_change, fp: fp, fw: prov ? prov.fw : null, cable_seen: prov ? prov.cable_seen : null, state: pdSpecName(PDSPEC_STATES, b[4]), stop_code: b[5], stop: pdSpecName(PDSPEC_STOPS, b[5]), score: score,
             elapsed_s: u16(b, 10), release_unconfirmed: !!(b[12] & 1), caps_note: version === 1 ? null : pdSpecName(PDSPEC_CAPS_NOTES, b[14]),
             full20: version !== 1 && !!(b[15] & 1), tally: tally, claim: pdSpecClaimSum(checks, claim), checks: checks, timers: timers, transitions: transitions, pps: pps, passes: passes,
             meta: meta, groups: version >= 3 ? pdSpecGroups(checks) : null, caps_families: version >= 3 ? pdSpecCapsFamilies(checks, meta) : null };
    if (version !== 1 && (b[15] & 4)) res.phone = true;   // the phone preset (pdspec::kOptPhone): only when set, as the lists
    if (lists) res.probe_lists = lists;
    if (segment) res.segment = segment;
    return res;
  }
  // One result from the runs of one START a list change split (decoded blobs, each with its segment tag): every check is its worst cell across the
  // lists (fail, else pass, else a note, else the last list's skip), counts added, with the lists it was measured and failed on; the score is the
  // merged cells'. lists = one entry per list: its words (from the change trailers), score, fails, stop and the change that ended it.
  // tools/pdspec_blob.py merge_segments is the reference.
  function pdSpecMerge(results) {
    var rs = results.slice().sort(function (a, b) { return (a.segment ? a.segment.index : 0) - (b.segment ? b.segment.index : 0); });
    if (rs.length < 2) return rs[0] || null;
    var words = [], prev = null, pas = 0;
    rs.forEach(function (r) {
      var p = r.segment ? r.segment.pass : 0;
      if (p !== pas) { prev = null; pas = p; }   // a presentation's first list is not what the one before ended on
      var c = r.caps_change; words.push(c && c.old ? c.old : prev); if (c && !c.epr) prev = c["new"];
    });
    var rank = { fail: 3, pass: 2, unverified: 1, skip: 0 }, last = rs[rs.length - 1], base = {};
    Object.keys(last).forEach(function (k) { base[k] = last[k]; });
    base.checks = last.checks.map(function (c0, i) {
      var cands = [];
      rs.forEach(function (r, k) { if (r.checks[i]) cands.push({ k: k, c: r.checks[i] }); });
      var better = function (x, y) {   // y beats x
        var kx = [rank[x.c.verdict] || 0, x.c.penalty || 0, x.c.n || 0, x.k], ky = [rank[y.c.verdict] || 0, y.c.penalty || 0, y.c.n || 0, y.k];
        for (var j = 0; j < 4; j++) if (kx[j] !== ky[j]) return ky[j] > kx[j];
        return false;
      };
      var best = cands.reduce(function (a, b) { return better(a, b) ? b : a; });
      var c = Object.assign({}, best.c);
      c.n = cands.reduce(function (s, x) { return s + (x.c.n || 0); }, 0);
      c.fails = cands.reduce(function (s, x) { return s + (x.c.fails || 0); }, 0);
      c.on_lists = cands.filter(function (x) { return x.c.n > 0; }).map(function (x) { return x.k + 1; });
      c.fail_lists = cands.filter(function (x) { return x.c.verdict === "fail"; }).map(function (x) { return x.k + 1; });
      return c;
    });
    var tally = { pass: 0, fail: 0, skip: 0, unverified: 0 };
    base.checks.forEach(function (c) { if (c.verdict in tally) tally[c.verdict]++; });
    base.tally = tally;
    base.score = pdSpecTotal(base.checks);
    base.elapsed_s = rs.reduce(function (s, r) { return s + r.elapsed_s; }, 0);
    base.groups = pdSpecGroups(base.checks);
    base.lists = rs.map(function (r, k) {
      var c = r.caps_change || {}, s = r.segment || {};
      return { n: k + 1, "pass": s.pass || 0, cable: r.meta ? r.meta.cable_text : null, same: !!s.same, words: words[k], score: r.score, fail: r.tally.fail, stop: r.stop, id: s.list_id, why: c.cont ? c.why : null, pos: c.pos,
               at_s: Math.round((c.at_ms || 0) / 100) / 10, act: s.act || "none" };
    });
    base.merged = true;
    return base;
  }
  // The PD Spec QR record (type PDS, the compact ToolResult of qrshare_records.hpp pdspec(); tools/pdspec_blob.py decode_tool_record is the
  // reference): header ver, end | unconfirmed << 7, why, families u16, cable id, ma/50, mv/1000, revision, notes, cells; per cell code
  // (verdict | skip << 3), and for a measured one fails (u8; ver 3: LEB128 of the engine's count), a presence byte (value, lo, hi zigzag LEB128; count LEB128; a, b) and the fields.
  // The result has the checks / meta / tally / groups of a PSC3 decode, in the order of the tool's grid; cells the record lacks read pending.
  var PDSPEC_REC_STEPS = { us: 100, mv: 10, ms: 1 }, PDSPEC_REC_UNSEEN = 32767;
  var PDSPEC_MATRIX_COLS = 11, PDSPEC_MATRIX_KINDS = ["none", "fixed", "pps", "avs"], PDSPEC_MATRIX_CELLS = ["na", "pass", "fail", "skip"];
  // A matrix cell's word: a measured cell of an inferred-limit check (pps_settle) reads unverified, never fail (its verdict is
  // Unverified; firmware before 2026-12-11 stored its out-of-limit cells as fail). tools/pdspec_blob.py matrix_cell.
  function pdSpecMatrixCell(d, code) {
    var w = PDSPEC_MATRIX_CELLS[code];
    return d.inferred && (w === "pass" || w === "fail") ? "unverified" : w;
  }
  // True when check d takes a matrix cell in a column of that kind (result.hpp col_bit: an AVS APDO from PDO 8 on is EPR AVS).
  function pdSpecMatrixTakes(d, kind, col) {
    var bit = kind === 1 ? 1 : kind === 2 ? 2 : kind === 3 ? (col >= 7 ? 8 : 4) : 0;
    return !!(d.cols & bit);
  }
  // The PD Spec QR record (type PDS): version 1-3 (qrshare_records.hpp pdspec(), cells in PDSPEC_TOOL_ORDER) or version 7
  // (spec_record.hpp: cells by id behind a presence bitmap, common limits by index, the result matrix). tools/pdspec_blob.py
  // decode_tool_record is the twin.
  function decodePdSpecRecord(b) {
    if (b.length < 11) throw new FrameError("PD Spec record is " + b.length + " bytes");
    var ver = b[0], endb = b[1], end = endb & 0x7F, n = b[10], at = 11;
    if ((ver !== 1 && ver !== 2 && ver !== 3 && ver !== 7) || end >= CT_SPEC_ENDS.length || (ver !== 7 && n > PDSPEC_TOOL_ORDER.length))
      throw new FrameError("not a PD Spec record");
    var fams = u16(b, 3), why = b[2], endName = CT_SPEC_ENDS[end];
    var cut = function () { throw new FrameError("PD Spec record is cut short"); };
    var leb = function () {
      var v = 0, s = 0;
      for (;;) {
        if (at >= b.length || s > 28) cut();
        var x = b[at++];
        v += (x & 0x7F) * Math.pow(2, s);
        if (!(x & 0x80)) return v;
        s += 7;
      }
    };
    var zig = function () { var v = leb(); return v % 2 ? -(v + 1) / 2 : v / 2; };
    var byKey = {};
    PDSPEC_CHECKS.forEach(function (d) { byKey[d.key] = d; });
    // one cell's numbers after its code (ver 1 / 2: a u8 fail count; later: LEB128, the true count; 7: a common limit by index)
    var cellAt = function (code, d) {
      var c = [code, 0, 0, 0, 0, 0, 0, 0];
      if ((code & 7) === 0 || (code & 7) === 3) return c;
      if (at + 2 > b.length) cut();
      if (ver >= 3) { c[1] = leb(); if (at >= b.length) cut(); } else { c[1] = b[at++]; }
      var f = b[at++];
      if (f & 1) c[2] = zig();
      if (f & 2) c[3] = zig();
      if (f & 4) c[4] = zig();
      if (f & 8) c[5] = leb();
      if (f & 16) c[6] = b[at++];
      if (f & 32) c[7] = b[at++];
      if (at > b.length) cut();
      if (f >> 6 && d) {
        var lh = (PDSPEC_LIMITS[d.key] || [])[(f >> 6) - 1];
        if (!lh) throw new FrameError("PD Spec record names a limit this reader does not have");
        c[3] = lh[0]; c[4] = lh[1];
      }
      return c;
    };
    var raw = {}, matrix = null, seq = 0, lists = null;
    if (ver === 7) {
      if (b.length < 14) cut();
      var flags = b[10], nid = b[13];
      seq = u16(b, 11);
      if (flags & ~7) throw new FrameError("PD Spec record has unknown flags");
      at = 14;
      if (at + nid + 3 > b.length) cut();
      var present = [];
      for (var i = 0; i < 8 * nid; i++) if (b[at + (i >> 3)] >> (i & 7) & 1) present.push(i);
      at += nid;
      var kinds = [];
      for (var col = 0; col < PDSPEC_MATRIX_COLS; col++) kinds.push(b[at + (col >> 2)] >> (2 * (col & 3)) & 3);
      at += 3;
      if (flags & 1) at += 30;   // the run's provenance (the card's section; a link record has none)
      var rows = [], unknown = false;
      present.forEach(function (id) {
        if (at >= b.length) cut();
        var d = PDSPEC_CHECKS[id], c = cellAt(b[at++], d);
        if (!d) { unknown = true; return; }
        raw[d.key] = c;
        var v = c[0] & 7;
        if ((v === 1 || v === 2 || v === 4) && d.cols) rows.push(d);
      });
      if (flags & 4) {   // the probe lists, after the cells
        var pl = decodePdSpecLists(b, at);
        lists = pl[0]; at = pl[1];
      }
      if (flags & 2) {
        var bit = 0, mrows = {};
        rows.forEach(function (d) {
          var row = [];
          for (var col2 = 0; col2 < PDSPEC_MATRIX_COLS; col2++) {
            if (!pdSpecMatrixTakes(d, kinds[col2], col2)) { row.push(null); continue; }
            var p = at + (bit >> 3);
            if (p >= b.length) throw new FrameError("PD Spec record matrix is cut short");
            row.push(pdSpecMatrixCell(d, b[p] >> (bit & 7) & 3));
            bit += 2;
          }
          mrows[d.key] = row;
        });
        at += (bit + 7) >> 3;
        matrix = { kinds: kinds.map(function (k) { return PDSPEC_MATRIX_KINDS[k]; }), rows: mrows };
        if (unknown) at = b.length;   // a newer writer's rows follow: not read
      }
    } else {
      PDSPEC_TOOL_ORDER.slice(0, n).forEach(function (key) {
        if (at >= b.length) cut();
        raw[key] = cellAt(b[at++], null);
      });
    }
    var checks = PDSPEC_TOOL_ORDER.map(function (key) {
      var d = byKey[key], r = raw[key] || [0, 0, 0, 0, 0, 0, 0, 0];
      var code = r[0], fails = r[1], v = r[2], lo = r[3], hi = r[4], cn = r[5], ca = r[6], cb = r[7];
      var verdict = pdSpecName(PDSPEC_VERDICTS, code & 7), measured = verdict !== "pending" && verdict !== "skip", step = PDSPEC_REC_STEPS[d.unit] || 1;
      var side = function (x, high) { return x === PDSPEC_REC_UNSEEN ? (high ? PDSPEC_OPEN : -PDSPEC_OPEN) : x * step; };
      return { key: key, label: d.label, kind: d.kind, unit: d.unit, weight: d.weight, verdict: verdict,
               skip: verdict === "skip" ? pdSpecName(PDSPEC_SKIPS, (code >> 3) & 15) : null, n: cn, fails: fails,
               penalty: measured ? pdSpecPenalty(d, cn, fails, pdSpecMarginal(key, verdict), ver < 3 && fails >= 255) : 0,
               worst: measured && cn ? (v === PDSPEC_REC_UNSEEN ? PDSPEC_NEVER : v * step) : null, lo: side(lo, false), hi: side(hi, true), a: ca, b: cb };
    });
    if (at !== b.length) throw new FrameError("PD Spec record has " + (b.length - at) + " bytes past its cells");
    checks.forEach(function (c) { if (pdSpecMarginal(c.key, c.verdict)) c.marginal = true; });   // the key only when set (goldens)
    var claim = pdSpecRejudge(checks, b[8]);
    var tally = { pass: 0, fail: 0, skip: 0, unverified: 0, pending: 0 };
    checks.forEach(function (c) { tally[c.verdict]++; });
    var meta = { families: fams, families_text: pdSpecFamText(fams), cable: b[5], cable_ma: b[6] * 50, cable_mv: b[7] * 1000,
                 cable_text: pdSpecCableText(b[5], b[6], b[7]), revision: b[8], revision_text: pdSpecRevText(b[8]), notes: b[9] };
    var out = { version: ver, end: endName, why: endName === "cancelled" || endName === "fault" ? pdSpecName(PDSPEC_STOPS, why) :
                endName === "refused" ? pdSpecName(PDSPEC_STARTS, why) : null, unconfirmed: !!(endb & 0x80), tally: tally, checks: checks,
                meta: meta, groups: pdSpecGroups(checks), caps_families: pdSpecCapsFamilies(checks, meta, claim), claim: pdSpecClaimSum(checks, claim) };
    if (matrix) out.matrix = matrix;
    if (lists) out.probe_lists = lists;
    if (ver === 7) out.seq = seq;
    return out;
  }
  // A check's value in the K2's own words: us as ms with one decimal, ms, mV as V, a count.
  function pdSpecValue(unit, v) {
    if (v === null || v === undefined) return "-";
    if (v >= PDSPEC_NEVER) return "not seen";
    if (unit === "us") return (v / 1000).toFixed(1) + " ms";
    if (unit === "ms") return v + " ms";
    if (unit === "mv") return (v / 1000).toFixed(3) + " V";
    if (unit === "mv1") return (v / 1000).toFixed(3) + " V";   // a step's move, whole mV in a cell
    if (unit === "pct") return (v > 0 ? "+" : "") + (v / 100).toFixed(2) + " %";   // hundredths of a percent (a gain error)
    return String(v);
  }
  // The pass-shape checks (prog_shape.hpp; tools/pdspec_blob.py the reference): the gain cell's b is the line's offset at 0 V (10 mV,
  // signed), an AVS line near 0.80 / 1.25 a units bug; the range cell keeps the advertised top less one step (lo), the advertised bottom
  // (hi), the effective bottom (b, 100 mV) and a fold (a bit 7).
  var PDSPEC_GAIN_KEYS = { pps_gain: 1, avs_gain: 1, eavs_gain: 1 }, PDSPEC_RANGE_KEYS = { pps_range: 1, avs_range: 1, eavs_range: 1 };
  function pdSpecOffsetMv(b) { b = b || 0; return (b > 127 ? b - 256 : b) * 10; }
  function pdSpecUnitsBug(e4) { return Math.abs(e4 + 2000) <= 300 || Math.abs(e4 - 2500) <= 300; }
  function pdSpecRangeText(c) {
    var kind = c.key === "pps_range" ? "pps" : "avs", top = c.lo + PDSPEC_STEPS[kind][(c.a >> 4) & 3];
    var t = "adv " + (c.hi / 1000).toFixed(1) + "-" + (top / 1000).toFixed(1) + " V, eff " + (c.b / 10).toFixed(1) + "-" + (c.worst / 1000).toFixed(1) + " V";
    if (c.worst < c.lo) t += c.a & 0x80 ? " (fold)" : " (plateau)";
    if (c.a & 0x40) t += ", K2 max";   // the window cut at the K2's monitor ceiling: the APDO goes higher
    return t;
  }
  function pdSpecLimit(c) {
    if (c.key === "cable_limit") return "the cable's rating, no EPR";
    if (c.key === "pdo_order") return c.hi ? "later rules: note" : "spec order";   // hi: findings above the claim, notes
    if (PDSPEC_CAPS_KEYS[c.key]) return "PDP " + (c.lo & 0xFF) + "W, " + (c.lo & 0x200 ? "no SCE" : c.lo & 0x100 ? "ext" : "PDOs");   // the PDP the rules used, its source
    if (c.kind === "max" || (c.kind === "range" && c.lo <= -PDSPEC_OPEN)) return "<= " + pdSpecValue(c.unit, c.hi);
    if (c.kind === "min" || (c.kind === "range" && c.hi >= PDSPEC_OPEN)) return ">= " + pdSpecValue(c.unit, c.lo);
    return pdSpecValue(c.unit, c.lo) + " .. " + pdSpecValue(c.unit, c.hi);
  }
  // Where the worst value came from (tools/pdspec_blob.py fmt_at): a PDO pair (transition checks), an APDO move (PSC2: position, step
  // class, direction and the level asked for; PSC1: an APDO point), a PDO or the source (timers). accept_time is shared by both kinds of
  // move: a programmable one carries the level in 100 mV in b (33 and up), a fixed one a PDO index (under 16); passes name the APDO's kind.
  function pdSpecAt(c, k, version, passes) {
    version = version || 2;
    var d = PDSPEC_CHECKS.filter(function (x) { return x.key === c.key; })[0], fam = d ? d.fam : "";   // the key's family (k: unused)
    if (c.key === "source_reset" && c.a)   // pdspec::kLossPos: the PDO and level the source dropped the link at, how, how often, the rest
      return "PDO " + (c.a & 15) + " " + ((c.b + (c.a & 0x10 ? 256 : 0)) / 10).toFixed(1) + " V, " + (c.a & 0x20 ? "VBUS cut" : "Hard Reset") +
        (c.worst > 1 ? ", " + c.worst + " times" : "") + (c.a & 0x80 ? ", rest not run" : "");
    if (c.key === "pdo_order") return (c.a ? "PDO " + c.a : "the source") + (c.b ? ", rev " + (c.b >> 4) + "." + (c.b & 15) : "");   // the PD revision, heard or asked
    if (PDSPEC_CAPS_KEYS[c.key] || c.key === "cable_limit") return c.a ? "PDO " + c.a : "the source";   // b is the want, shown in the finding
    if (PDSPEC_GAIN_KEYS[c.key] || PDSPEC_RANGE_KEYS[c.key]) {   // a whole pass: its APDO and step (b is the offset / the effective bottom)
      var at = "APDO " + (c.a & 15) + " " + pdSpecStepText(/^pps_/.test(c.key) ? "pps" : "avs", (c.a >> 4) & 3) + " pass";
      return at + (PDSPEC_RANGE_KEYS[c.key] && c.worst !== null && c.worst !== undefined ? ": " + pdSpecRangeText(c) : "");
    }
    if (c.key === "pps_keepalive" && (c.b & 1))   // pdspec::kKaPpsWithdrawn: the list came back without its PPS until a re-attach
      return (c.a ? "PDO " + c.a : "the source") + ", PPS withdrawn after timeout until re-attach";
    var walk = fam === "T" || fam === "F", sharedProg = version >= 2 && walk && c.b >= 16;   // the fixed transitions' checks
    if (walk && !sharedProg) return "PDO " + c.a + " to " + c.b;
    var prog = sharedProg || "PAEX".indexOf(fam || "-") >= 0;   // the programmable walk's checks
    if (prog && version === 1) return "APDO " + c.a + ", point " + c.b;
    if (prog) {
      var kind = /^e?avs_/.test(c.key) ? "avs" : "pps";
      if (sharedProg) {
        kind = "pps";
        (passes || []).forEach(function (p) { if (p.pos === (c.a & 15)) kind = p.kind; });
      }
      return "APDO " + (c.a & 15) + " " + pdSpecStepText(kind, (c.a >> 4) & 7) + " " + (c.a & 0x80 ? "down" : "up") + " to " + (c.b / 10).toFixed(1) + " V";
    }
    return c.a ? "PDO " + c.a : "the source";
  }
  // TRANS_CAP (0x71). Status: 26 bytes, 38 with the tag (1.4 on): which capture it is (seq counts arms), whose (owner: remote, charger
  // test with step = row index, PD Spec with step = TransRec index or 0x8000 | PassRec index), the PDO and set mV, frozen at the hold
  // start, and early = kept for a failure that came after it froze (the curve ends before the failure). The stream is
  // k2/pd/transcap_calc.hpp encode() (tools/transcap.py decodes it).
  var TC_STATES = ["off", "armed", "post", "frozen"], TC_REASONS = ["none", "manual", "shutoff", "no-psrdy", "hardreset", "detach", "timeout", "voltage", "other"];
  var TC_TOOLS = ["remote", "charger-test", "pd-spec", "3"];
  function decodeTransCapStatus(p) {
    need(p, 26, "transcap status");
    var r = { state: TC_STATES[p[0]] || String(p[0]), reason: TC_REASONS[p[1]] || String(p[1]), fast: !!(p[2] & 1), keep: !!(p[2] & 2),
              samples: u16(p, 3), markers: p[5], lost: rd32(p, 6), span_us: rd32(p, 10), max_gap_us: rd32(p, 14), trigger_age_ms: rd32(p, 18),
              saved_seq: rd32(p, 22), run_id: null, step: null, seq: null, pos: null, mv: null, tool: null, hold: null, early: null, pass_row: null };
    if (p.length >= 38) {
      var fl = p[37], step = u16(p, 30);
      r.run_id = rd32(p, 26); r.step = step; r.seq = u16(p, 32); r.pos = p[34]; r.mv = u16(p, 35);
      r.tool = TC_TOOLS[fl & 3]; r.hold = !!(fl & 4); r.early = !!(fl & 8); r.pass_row = r.tool === "pd-spec" ? !!(step & 0x8000) : null;
    }
    return r;
  }
  K2Remote.prototype.transCapStatus = async function () { return decodeTransCapStatus((await this.link.call(CMD.TRANS_CAP, [0])).payload); };
  // The stored captures, newest first: [{seq, run_id, step, reason}] (failed charger-test steps, at most 4).
  K2Remote.prototype.transCapList = async function () {
    var p = (await this.link.call(CMD.TRANS_CAP, [6])).payload;
    need(p, 1, "transcap list"); need(p, 1 + 11 * p[0], "transcap list");
    var out = [];
    for (var i = 0; i < p[0]; i++) {
      var o = 1 + 11 * i;
      out.push({ seq: rd32(p, o), run_id: rd32(p, o + 4), step: u16(p, o + 8), reason: TC_REASONS[p[o + 10]] || String(p[o + 10]) });
    }
    return out;
  };
  // The encoded stream: the live frozen capture (seq undefined) or a stored one. 0 bytes ends it (the end, or a re-arm): a live read
  // compares the status seq before and after and comes back with changed = true when the capture moved under it (discard the bytes).
  K2Remote.prototype.transCapRead = async function (seq) {
    var live = seq === undefined || seq === null, before = live ? await this.transCapStatus() : null, data = [];
    for (;;) {
      var off = data.length, req = live ? [5, off & 255, (off >> 8) & 255, (off >> 16) & 255, off >>> 24]
        : [7, seq & 255, (seq >> 8) & 255, (seq >> 16) & 255, seq >>> 24, off & 255, (off >> 8) & 255, (off >> 16) & 255, off >>> 24];
      var p = (await this.link.call(CMD.TRANS_CAP, req)).payload;
      if (!p.length) break;
      data = data.concat(Array.prototype.slice.call(p));
    }
    var after = live ? await this.transCapStatus() : null;
    return { status: after || before, bytes: new Uint8Array(data), changed: live && before.seq !== after.seq };
  };
  K2Remote.prototype.pdSpecStatus = async function () { return decodePdSpecStatus((await this.link.call(CMD.PD_SPEC, [0])).payload); };
  // Steps the charger through its levels, Hard Resets it and detaches it (no load, inside the PD rules): it needs `confirm`. full20 sweeps
  // the PPS 20 mV class over the whole APDO window (else the fine zones), phone adds 6.6-11 V and 13.6-21 V. A charger whose list differs from its
  // card's last run holds the START (the status state reads "listwarn" until it is stopped); a second START goes past it.
  // families: a unit mask (0x3F at most, bit 15 clear: every caps family runs) or the family mask with bit 15 (0x9FFF = all); cable: the pick
  // byte (0 = EPR, 1 off, 2 3 A, 3 5 A, 4 EPR, 16 + n vendor n, 64 + n saved n), which with a wide mask uses the five byte form.
  K2Remote.prototype.pdSpecStart = async function (families, confirm, full20, cable, phone, unlocks) {
    if (!confirm) throw new RangeError("a PD Spec Check steps the charger through its levels, Hard Resets it and detaches it: confirm needed");
    families = families || 0;
    cable = cable || 0;
    if (families & ~PDSPEC_FAMILY_MASK) throw new RangeError("families: a bit per family, 0x9FFF at most");
    if (cable < 0 || cable > 255) throw new RangeError("cable: a pick byte");
    var fl = 1 | (full20 ? PDSPEC_FLAG_FULL20 : 0) | (phone ? PDSPEC_FLAG_PHONE : 0) | (unlocks ? PDSPEC_FLAG_UNLOCKS : 0);
    var req = families < 0x100 && !cable ? [1, families, fl] : [1, families & 255, fl, families >> 8, cable];
    return decodePdSpecStatus((await this.link.call(CMD.PD_SPEC, req)).payload);
  };
  K2Remote.prototype.pdSpecStop = async function () { return decodePdSpecStatus((await this.link.call(CMD.PD_SPEC, [3])).payload); };
  K2Remote.prototype.pdSpecRead = async function () {
    var out = [], total = null;
    for (var guard = 0; guard < 64 && (total === null || out.length < total); guard++) {
      var off = out.length, p = (await this.link.call(CMD.PD_SPEC, [2, off & 255, off >> 8])).payload;
      need(p, 5, "pd spec read");
      total = u16(p, 2);
      need(p, 5 + p[4], "pd spec read");
      if (p[4] === 0) break;
      for (var i = 0; i < p[4]; i++) out.push(p[5 + i]);
    }
    return decodePdSpecBlob(Uint8Array.from(out));
  };

  // op 5 (newer firmware): how often card no's saved run (0 = the newest) was seen and when last, with the K2's boot counter and uptime
  // now (16 bytes, remote_proto.hpp). times 0: the card keeps no run; 1: never repeated. A repeat this boot is aged from the uptimes
  // (ago_s), an older one in boots (boots_ago).
  function decodePdSpecSeen(p) {
    need(p, 16, "pd spec seen");
    var s = { card: u16(p, 0), times: u16(p, 2), boots: u16(p, 4), uptime_s: rd32(p, 6), now_boots: u16(p, 10), now_uptime_s: rd32(p, 12),
              ago_s: null, boots_ago: null };
    if (s.times >= 2) {
      var d = (s.now_boots - s.boots) & 0xFFFF;
      if (d === 0) s.ago_s = Math.max(0, s.now_uptime_s - s.uptime_s); else s.boots_ago = d;
    }
    return s;
  }
  // null on firmware before op 5 (BadArg / BadLength).
  K2Remote.prototype.pdSpecSeen = async function (no) {
    no = no || 0;
    try { return decodePdSpecSeen((await this.link.call(CMD.PD_SPEC, [5, no & 255, no >> 8])).payload); }
    catch (e) { if (e instanceof RemoteError && (e.status === STATUS.BAD_LENGTH || e.status === STATUS.BAD_ARG)) return null; throw e; }
  };

  // ---- the PD spec section of a Deep charger test (specsec::to_wire; tools/pdspec_blob.py decode_section) ---------------------------
  // 111 bytes: end, why, flags, then per check of the grid's order a code (bits 0..2 verdict, 3..6 skip), the fails and an int16 worst
  // value (us in 0.1 ms steps, mV in 10 mV, ms and counts whole, 32767 = never seen). The Deep stage that wrote it left the charger test
  // (firmware 2026-11-28; 0x0B forms 6..11 answer "no section") and no export reads it since 2026-12-19: the decoders read older exports.
  var CT_SPEC_ENDS = ["not run", "done", "cancelled", "fault", "refused"];
  var CT_SPEC_STEP = { us: 100, mv: 10, ms: 1, count: 1 }, CT_SPEC_UNSEEN = 32767;
  // specsec::kOrder (keys) and the grid's short labels (spectext::kCheckShort, at most 8 characters), the section rules above
  // pps_monotonic, avs_monotonic and source_reset.
  var CT_SPEC_ORDER = ["accept_time", "ps_rdy_time", "src_start", "ps_rdy_early", "ps_rdy_low", "rise_time", "fall_time", "overshoot", "accuracy",
                       "pps_monotonic", "pps_accuracy", "pps_settle", "pps_band", "pps_ps_rdy", "pps_overshoot", "pps_transient", "pps_status",
                       "pps_status_time", "pps_track", "avs_monotonic", "avs_accuracy", "avs_band", "avs_ps_rdy", "avs_overshoot", "avs_transient",
                       "avs_track", "source_reset", "pdo_order", "pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr"];
  var CT_SPEC_SHORT = { accept_time: "Accept", ps_rdy_time: "PS_RDY", src_start: "VBUS go", ps_rdy_early: "Rdy hi", ps_rdy_low: "Rdy low",
                        rise_time: "Rise", fall_time: "Fall", overshoot: "Oversh", accuracy: "Level", pps_monotonic: "PPS mon",
                        pps_accuracy: "PPS lvl", pps_settle: "PPS set", pps_band: "PPS bnd", pps_ps_rdy: "PPS rdy", pps_overshoot: "PPS ovs",
                        pps_transient: "PPS tr", pps_status: "PPS st", pps_status_time: "Stat t", pps_track: "PPS trk",
                        avs_monotonic: "AVS mon", avs_accuracy: "AVS lvl", avs_band: "AVS bnd", avs_ps_rdy: "AVS rdy", avs_overshoot: "AVS ovs",
                        avs_transient: "AVS tr", avs_track: "AVS trk", source_reset: "Src rst", pdo_order: "PDO ord",
                        pdp_fixed: "Fix PDP", pdp_avs: "AVS PDP", pdp_pps: "PPS PDP", pdp_epr: "EPR PDP" };
  var CT_SPEC_SECTION_AT = { pps_monotonic: 1, avs_monotonic: 1, source_reset: 1 };
  var CT_SPEC_WIRE = 3 + 4 * CT_SPEC_ORDER.length;
  // specsec::kCellsV1 / kCellsV2: a record from before the PDO order (27 cells) or the caps power rules (28) loads, the cells past it
  // read as skipped, no data
  var CT_SPEC_CELLS_V1 = 27, CT_SPEC_CELLS_V2 = 28;
  // The detail form (specsec::to_detail_wire): per check limit lo and hi (int16, the value's quantisation, 32767 = the open side), the
  // count (u16), a and b (the place of the worst value), 8 bytes a cell. 0x0B [7, off] serves the head (kCellsV2 cells), [11, off] the
  // tail (the cells past it); CT_SPEC_DETAIL_WIRE is both joined. A journal from before it reads count 0.
  var CT_SPEC_DETAIL_WIRE = 8 * CT_SPEC_ORDER.length, CT_SPEC_DETAIL_HEAD = 8 * CT_SPEC_CELLS_V2;
  function ctSpecDetail(d, measured, detail, i) {
    var o = 8 * i, n = u16(detail, o + 4);
    var none = { count: n, limit: null, limit_text: null, at_text: null, b: null };
    if (!measured || !n) return none;
    var step = CT_SPEC_STEP[d.unit];
    var side = function (raw, high) { return raw === CT_SPEC_UNSEEN ? (high ? PDSPEC_OPEN : -PDSPEC_OPEN) : raw * step; };
    var lo = side(s16(detail, o), false), hi = side(s16(detail, o + 2), true);
    var k = PDSPEC_CHECKS.indexOf(d);
    return { count: n, limit: [lo, hi], limit_text: pdSpecLimit({ key: d.key, kind: d.kind, unit: d.unit, lo: lo, hi: hi }),
             at_text: pdSpecAt({ key: d.key, a: detail[o + 6], b: detail[o + 7] }, k), b: detail[o + 7] };
  }
  // Each range's own cells (0x0B [9, off16], specsec::to_apdo_wire; tools/pdspec_blob.py decode_ranges): a count byte (n in bits 0..3, the
  // grid's split in bits 4 PPS and 5 AVS), then per range its position, a kind/tone/group byte (avs bit 0, tone bits 1-2, group bits 3-4)
  // and one 12-byte slot per check of its kind (code, fails, value, lo, hi, n u16, a, b). null in a slot table = a slot that kind lacks.
  var CT_SPEC_APDO_CELL = 12;
  var CT_SPEC_APDO = {
    pps: ["pps_accuracy", "pps_monotonic", "pps_track", "pps_status", "pps_band", "pps_settle", "pps_ps_rdy", "accept_time", "pps_status_time",
          "pps_overshoot", "pps_transient"],
    avs: ["avs_accuracy", "avs_monotonic", "avs_track", null, "avs_band", null, "avs_ps_rdy", "accept_time", null, "avs_overshoot", "avs_transient"] };
  var CT_SPEC_APDO_BYTES = 2 + CT_SPEC_APDO_CELL * CT_SPEC_APDO.pps.length;
  var CT_SPEC_RANGE_TONES = ["none", "pass", "caution", "fail"], CT_SPEC_GROUPS = ["level", "timing", "shape"];   // specsec::RangeTone, Group
  function decodeChargerSpecRange(r) {
    if (r.length !== CT_SPEC_APDO_BYTES || !r[0] || r[0] > 15 || r[1] > 0x1F) throw new RangeError("not a PD spec range record");
    var avs = r[1] & 1, tone = name(CT_SPEC_RANGE_TONES, (r[1] >> 1) & 3), kind = avs ? "avs" : "pps", cells = [];
    CT_SPEC_APDO[kind].forEach(function (key, i) {
      if (!key) return;
      var d = PDSPEC_CHECKS.filter(function (c) { return c.key === key; })[0], o = 2 + CT_SPEC_APDO_CELL * i, code = r[o] & 7;
      if (code >= PDSPEC_VERDICTS.length) throw new RangeError("PD spec range slot " + i + " has an unknown verdict");
      var verdict = PDSPEC_VERDICTS[code], measured = verdict !== "pending" && verdict !== "skip", raw = s16(r, o + 2);
      var value = !measured ? null : raw === CT_SPEC_UNSEEN ? PDSPEC_NEVER : raw * CT_SPEC_STEP[d.unit];
      var cell = { key: key, label: d.label, unit: d.unit, verdict: verdict, fails: r[o + 1], value: value,
                   value_text: value === null ? "-" : (pdSpecMarginal(key, verdict) ? "marginal " : "") + pdSpecCellText(key, d.unit, value) };
      var detail = Uint8Array.from(r.subarray(o + 4, o + 12)), x = ctSpecDetail(d, measured, detail, 0);
      cell.count = x.count; cell.limit = x.limit; cell.limit_text = x.limit_text; cell.at_text = x.at_text;
      cells.push(cell);
    });
    return { pos: r[0], kind: kind, tone: tone, word: tone === "pass" ? "spec" : tone === "none" ? "-" : name(CT_SPEC_GROUPS, (r[1] >> 3) & 3), cells: cells };
  }
  function decodeChargerSpecRanges(b) {
    if (!b.length) return { split: { pps: false, avs: false }, ranges: [] };
    var n = b[0] & 15;
    if ((b[0] & 0xC0) || b.length !== 1 + n * CT_SPEC_APDO_BYTES) throw new RangeError("PD spec ranges are " + b.length + " bytes for " + n + " ranges");
    var ranges = [];
    for (var k = 0; k < n; k++) ranges.push(decodeChargerSpecRange(b.subarray(1 + k * CT_SPEC_APDO_BYTES, 1 + (k + 1) * CT_SPEC_APDO_BYTES)));
    return { split: { pps: !!((b[0] >> 4) & 1), avs: !!((b[0] >> 5) & 1) }, ranges: ranges };
  }
  function decodeChargerSpecSection(b, detail) {
    var oldWire = [3 + 4 * CT_SPEC_CELLS_V1, 3 + 4 * CT_SPEC_CELLS_V2], oldDetail = [8 * CT_SPEC_CELLS_V1, CT_SPEC_DETAIL_HEAD];
    if (b.length !== CT_SPEC_WIRE && oldWire.indexOf(b.length) < 0) throw new FrameError("PD spec section is " + b.length + " bytes, expected " + CT_SPEC_WIRE);
    if (detail && detail.length !== CT_SPEC_DETAIL_WIRE && oldDetail.indexOf(detail.length) < 0) {
      throw new FrameError("PD spec detail is " + detail.length + " bytes, expected " + CT_SPEC_DETAIL_WIRE);
    }
    if (b.length < CT_SPEC_WIRE) {   // the cells past an older record: skipped, no data (as the firmware loads it)
      var wb = new Uint8Array(CT_SPEC_WIRE), from = (b.length - 3) / 4;
      wb.set(b);
      for (var j = from; j < CT_SPEC_ORDER.length; j++) wb[3 + 4 * j] = PDSPEC_VERDICTS.indexOf("skip") | PDSPEC_SKIPS.indexOf("no data") << 3;
      b = wb;
    }
    if (detail && detail.length < CT_SPEC_DETAIL_WIRE) { var wd = new Uint8Array(CT_SPEC_DETAIL_WIRE); wd.set(detail); detail = wd; }
    if (b[0] >= CT_SPEC_ENDS.length || (b[2] & ~1)) throw new FrameError("not a PD spec section (end or flags out of range)");
    var end = CT_SPEC_ENDS[b[0]], why = null;
    if (end === "cancelled" || end === "fault") why = name(PDSPEC_STOPS, b[1]);
    else if (end === "refused") why = name(PDSPEC_STARTS, b[1]);
    var orderB = null, orderLo = 0;
    var cells = CT_SPEC_ORDER.map(function (key, i) {
      var d = PDSPEC_CHECKS.filter(function (c) { return c.key === key; })[0], o = 3 + 4 * i, code = b[o];
      var verdict = PDSPEC_VERDICTS[code & 7], skip = (code >> 3) & 15, raw = s16(b, o + 2);
      if (verdict === undefined || skip >= PDSPEC_SKIPS.length) throw new FrameError("PD spec section cell " + i + " has an unknown verdict or skip reason");
      var measured = verdict !== "pending" && verdict !== "skip";
      var value = !measured ? null : raw === CT_SPEC_UNSEEN ? PDSPEC_NEVER : raw * CT_SPEC_STEP[d.unit];
      var text = value === null ? "-" : (pdSpecMarginal(key, verdict) ? "marginal " : "") + pdSpecCellText(key, d.unit, value);
      var cell = { key: key, label: d.label, short: CT_SPEC_SHORT[key], unit: d.unit, verdict: verdict, skip: verdict === "skip" ? PDSPEC_SKIPS[skip] : null,
                   fails: b[o + 1], value: value, value_text: text, section: i === 0 || !!CT_SPEC_SECTION_AT[key] };
      if (detail) {
        var x = ctSpecDetail(d, measured, detail, i);
        cell.count = x.count; cell.limit = x.limit; cell.limit_text = x.limit_text; cell.at_text = x.at_text;
        if ((PDSPEC_CAPS_KEYS[key] || key === "cable_limit") && x.count) cell.value_text = pdSpecCellText(key, d.unit, value, x.b, x.limit ? x.limit[0] : 0);   // the want rides in b
        if (key === "pdo_order" && measured && x.count) { orderB = x.b || 0; orderLo = x.limit[0]; }
      }
      return cell;
    });
    if (detail && orderB !== null) pdSpecRejudge(cells, pdSpecClaimOf(orderB, orderLo, 0, pdSpecEprSeen(cells)), "value", "count");   // the header's claim in lo since the claim   // the word cells at today's rule tables, as the K2 reads them
    var tally = { pass: 0, fail: 0, skip: 0, unverified: 0, pending: 0 };
    cells.forEach(function (c) { tally[c.verdict]++; });
    return { end: end, why: why, unconfirmed: !!(b[2] & 1), tally: tally, cells: cells,
             detailed: !!detail && cells.some(function (c) { return c.count > 0; }) };
  }
  // The run summary's PD spec lines (tools/charger_summary.py _spec_lines): the tally and how the stage ended, each failed or
  // unverified check with its worst value, the skips grouped by reason. Nothing for a run without a section.
  function specLines(sp) {
    if (!sp) return [];
    var tl = sp.tally, head = "PD spec: " + tl.pass + " pass, " + tl.fail + " fail, " + tl.skip + " skip" +
      (tl.unverified ? ", " + tl.unverified + " unverified" : "") + (tl.pending ? ", " + tl.pending + " not judged" : "") +
      (sp.end !== "done" ? " · " + sp.end + (sp.why ? " (" + sp.why + ")" : "") : "");
    var out = [head], skips = {}, order = [], hidden = {};
    function cellLine(c, indent) {
      if (pdSpecWordCheck(c.key)) {   // a finding in words (tools/charger_summary.py _spec_cell_lines)
        var at = c.at_text ? " at " + c.at_text : "";
        if (c.verdict === "fail") out.push(indent + c.label + ": FAIL, " + c.value_text + at);
        else if (c.verdict === "unverified") out.push(indent + c.label + ": note, " + c.value_text + at + " (" + pdSpecNoteText(c.key, c.value, pdSpecCellLo(c)) + ")");
        return;
      }
      var kept = c.limit_text ? " (limit " + c.limit_text + ", " + c.count + " measured)" : "";   // the detail form, when the device kept it
      if (c.verdict === "fail") out.push(indent + c.label + ": FAIL, worst " + c.value_text + ", " + c.fails + " over" + kept);
      else if (pdSpecMarginal(c.key, c.verdict)) out.push(indent + c.label + ": note, " + c.value_text + ", over by at most the 2 ms wire allowance" + kept);
      else if (c.verdict === "unverified") out.push(indent + c.label + ": unverified (a K2 figure, no spec limit), worst " + c.value_text + kept);
    }
    // the merged blocks the K2 grid gave to the range lines (layout B, pdspec_blob.split_keys)
    var pps = CT_SPEC_ORDER.indexOf("pps_monotonic"), avs = CT_SPEC_ORDER.indexOf("avs_monotonic"), obs = CT_SPEC_ORDER.indexOf("source_reset");
    if (sp.split && sp.split.pps) CT_SPEC_ORDER.slice(pps, avs).forEach(function (k) { hidden[k] = true; });
    if (sp.split && sp.split.avs) CT_SPEC_ORDER.slice(avs, obs).forEach(function (k) { hidden[k] = true; });
    sp.cells.forEach(function (c) {
      if (!hidden[c.key]) cellLine(c, "  ");
      if (c.verdict === "skip") { if (!skips[c.skip]) { skips[c.skip] = []; order.push(c.skip); } skips[c.skip].push(c.label); }
    });
    (sp.ranges || []).forEach(function (g) {   // each PPS / AVS range's own word, then its failed or unverified checks
      out.push("  " + g.kind.toUpperCase() + " range, PDO #" + g.pos + ": " + g.word);
      g.cells.forEach(function (c) { cellLine(c, "    "); });
    });
    order.forEach(function (why) { out.push("  skipped, " + why + ": " + skips[why].join(", ")); });
    if (sp.unconfirmed) out.push("  WARNING: the end-of-run return to 5 V was not confirmed: unplug the charger");
    return out;
  }
  // The now of the run in hand, or null on a firmware without it (BadArg / BadLength): the index is then all there is.
  K2Remote.prototype.chargerTestNow = async function () {
    try { return decodeChargerTestNow((await this.link.call(CMD.CHARGER_TEST, [CT_NOW_REQ])).payload); }
    catch (e) {
      if (!(e instanceof RemoteError) || (e.status !== STATUS.BAD_LENGTH && e.status !== STATUS.BAD_ARG)) throw e;
      return null;
    }
  };

  K2Remote.prototype.chargerTest = async function (mode, opts) {
    var wantNow = !(opts && opts.now === false);   // the start follow polls without it: only the run id and stage matter there
    if (mode === undefined) mode = "status";
    if (mode !== "status" && mode !== "results" && mode !== "view") throw new RangeError("charger-test supports status / results / view only");
    if (mode === "view") {   // the screens as data; firmware without the form answers BadArg / BadLength
      try {
        var view = decodeChargerTestView((await this.link.call(CMD.CHARGER_TEST, [3])).payload), vnow = wantNow ? await this.chargerTestNow() : null;
        if (vnow) view.now = vnow;
        return view;
      } catch (e) {
        if (!(e instanceof RemoteError) || (e.status !== STATUS.BAD_LENGTH && e.status !== STATUS.BAD_ARG)) throw e;
        throw new FrameError("this firmware has no charger-test view (older than the shell-parity build)");
      }
    }
    var r;
    try { r = await this.link.call(CMD.CHARGER_TEST, [2]); }
    catch (e) {
      if (!(e instanceof RemoteError) || (e.status !== STATUS.BAD_LENGTH && e.status !== STATUS.BAD_ARG)) throw e;
      r = await this.link.call(CMD.CHARGER_TEST);
    }
    var meta = decodeChargerTest(r.payload), query = meta.schema === 2 ? [2] : [];
    if (meta.start || meta.count) throw new FrameError("charger-test metadata contains rows");
    var out = Object.assign({}, meta);
    delete out.start; delete out.count;
    if (mode === "status") {
      var snow = wantNow ? await this.chargerTestNow() : null;   // `current` is the next row inside an interlude: the screen's own words
      if (snow) out.now = snow;
      return out;
    }
    function key(p) {
      return JSON.stringify(Object.keys(p).filter(function (k) { return k !== "start" && k !== "count" && k !== "steps"; })
        .map(function (k) { return p[k]; }));
    }
    var expected = key(meta), steps = [];
    while (steps.length < meta.total) {
      var req = new Uint8Array(query.length + 9), v = dv(req);
      req.set(query); req[query.length] = steps.length;
      v.setUint32(query.length + 1, meta.run_id, true); v.setUint32(query.length + 5, meta.revision, true);
      var page = decodeChargerTest((await this.link.call(CMD.CHARGER_TEST, req)).payload);
      if (key(page) !== expected || page.start !== steps.length || page.count !== Math.min(query.length ? 1 : 2, meta.total - steps.length))
        throw new FrameError("charger-test results changed or page did not advance; retry results");
      steps.push.apply(steps, page.steps);
    }
    var end = decodeChargerTest((await this.link.call(CMD.CHARGER_TEST, query)).payload);
    if (key(end) !== expected || end.start || end.count) throw new FrameError("charger-test results changed during export; retry results");
    out.steps = steps;   // (the Deep run's PD spec section, 0x0B forms 6..11, left the charger test: nothing more is asked)
    return out;
  };


  // One schema-2 row of the table that meta (a status read) describes: [2, index, run_id, revision]. A table that moved since
  // meta answers Busy (RemoteError); read the status again. For live views that follow a run row by row; "results" reads them all.
  K2Remote.prototype.chargerTestRow = async function (meta, index) {
    if (meta.schema !== 2) throw new RangeError("row reads need the schema-2 table");
    var req = new Uint8Array(10), v = dv(req);
    req[0] = 2; req[1] = index; v.setUint32(2, meta.run_id, true); v.setUint32(6, meta.revision, true);
    var page = decodeChargerTest((await this.link.call(CMD.CHARGER_TEST, req)).payload);
    if (page.run_id !== meta.run_id || page.revision !== meta.revision || page.start !== index || page.count !== 1)
      throw new FrameError("charger-test row " + index + " moved; read the status again");
    return page.steps[0];
  };

  // ---- charger test: units, cable identity, START / CANCEL (k2_remote.py charger-units / charger-cable / charger-test start) ----
  // The unit list of the NEXT run (CMD 0x0C [n, unit...]; reset by every START; [] = the default order). Busy while a run is active.
  K2Remote.prototype.chargerUnits = async function (names) {
    names = names || [];
    var ids = [];
    names.forEach(function (n) {
      var i = TEST_UNITS.indexOf(n);
      if (i < 0) throw new RangeError("unknown test unit '" + n + "' (one of " + TEST_UNITS.join(", ") + ")");
      if (ids.indexOf(i) >= 0) throw new RangeError("test unit '" + n + "' listed twice");
      ids.push(i);
    });
    var p = (await this.link.call(CMD.CHARGER_UNITS, [ids.length].concat(ids))).payload;
    return { units: ids.length ? names.slice() : ["default"], count: p.length ? p[0] : ids.length };
  };

  // CMD 0x0D reply: choice kind, seq(2), the current / last run's kind, seq(2), its name (24 bytes, NUL padded).
  function decodeChargerCable(p) {
    if (p.length !== 30 || p[0] >= CT_CABLE_KINDS.length || p[3] >= CT_CABLE_KINDS.length) throw new FrameError("invalid charger-cable reply");
    var v = dv(p);
    return { choice: CT_CABLE_KINDS[p[0]], choice_seq: v.getUint16(1, true),
             run: CT_CABLE_KINDS[p[3]], run_seq: v.getUint16(4, true), run_name: cstr(p.subarray(6, 30)) };
  }
  // choice: undefined / null = read; { kind: "off" | "builtin" | "saved", seq } = set (builtin seq 1, 2, 4, 8, 9, 10, 11; saved = a library id).
  K2Remote.prototype.chargerCable = async function (choice) {
    var payload = [];
    if (choice) {
      var k = CT_CABLE_KINDS.indexOf(choice.kind), s = choice.seq || 0;
      if (k < 0) throw new RangeError("cable kind is off, builtin or saved");
      if (s < 0 || s > 0xFFFF) throw new RangeError("cable id is 0..65535");
      payload = [k, s & 255, s >> 8];
    }
    return decodeChargerCable((await this.link.call(CMD.CHARGER_CABLE, payload)).payload);
  };

  // CMD 0x59 (k2_remote.charger_svooc_cap): the SuperVOOC ceiling stage of the next run (Medium and Deep) and the latest run's
  // VOOC-family readout. Reply [mode, end, why, asks, word(2), vmax_mv(2), stop_ms(2), ident, oppo_cable, oppo_auth(2)]; an older reply stops after the
  // word (6 bytes) or stop_ms (10): the missing fields read null. word = the highest 0x86 ask the adapter went on under, 100 mA
  // per count: what the K2 claimed, never a drawn current. text = svooc_ceiling::format_cap's full words (the K2's "SV cap" row is format_row: no stop time or "claimed"; an abort's cause replaces the watts).
  var SVOOC_CAP_MODES = ["off", "on", "usb-a"];
  var SVOOC_CAP_ENDS = ["not run", "refused", "no adapter", "aborted", "cap", "judged", "cancelled", "stopped"];
  var SVOOC_ABORT_WORDS = ["", "over 12V", "current", "off-script", "host gone", "no monitor", "sink", "PD", "edge storm",
                           "no adapter", "time cap", "stopped", "PD lost", "PD changed"];
  function svoocCapText(end, word, vmaxMv, stopMs, abortWord) {
    if (end === "refused" || end === "no adapter") return end;
    if (end === "not run") return "-";
    var tenths = function (v) { var t = Math.floor((v + 50) / 100); return Math.floor(t / 10) + "." + (t % 10); };
    var parts = [];
    if (end === "stopped" && stopMs !== null) parts.push("stopped at " + tenths(stopMs) + "s");
    if (end === "aborted") parts.push(abortWord ? "aborted: " + abortWord : "aborted");
    if (vmaxMv) parts.push("<=" + tenths(vmaxMv) + "V");
    // The claimed power: top VBUS x the ask in whole watts (svooc_ceiling::claim_w), a claim read from the protocol, never drawn.
    var watts = vmaxMv ? " " + Math.floor((vmaxMv * word * 100 + 500000) / 1000000) + "W" : "";
    parts.push(word ? (word * 100 / 1000).toFixed(1) + "A" + watts + " claimed" : "none claimed");
    return parts.join(", ");
  }
  function decodeChargerSvoocCap(p) {
    if (p.length < 6) throw new FrameError("invalid charger svooc cap reply");
    var v = dv(p), at = function (t, i) { return i < t.length ? t[i] : String(i); };
    var end = at(SVOOC_CAP_ENDS, p[1]), word = v.getUint16(4, true);
    var vmax = p.length >= 10 ? v.getUint16(6, true) : null, stop = p.length >= 10 ? v.getUint16(8, true) : null;
    var abortWord = end === "aborted" ? at(SVOOC_ABORT_WORDS, p[2]) : "";
    // The OPPO test (appended 2026-11-29): the cable the units wore and the unanswered SOP' challenges; null on an older reply.
    var oppo = null;
    if (p.length >= 14) {
      oppo = { cable: p[11] !== 0, auth: v.getUint16(12, true), no_pd: p[11] === 2 };   // 2: no PD link, no challenge could come (2026-12-17)
      oppo.text = !oppo.cable ? "no cable presented" :   // always since 1.4.3-604: the VOOC units wear no identity
                  (oppo.no_pd ? "cable presented, no PD link, auth not asked" : "cable presented, auth unanswered (" + oppo.auth + ")") +
                  (end !== "not run" ? ", " + svoocCapText(end, word, vmax, stop, abortWord) : "");
    }
    return { mode: at(SVOOC_CAP_MODES, p[0]), end: end, why: p[2], abort_word: abortWord, asks: p[3], word: word, ma: word * 100,
             vmax_mv: vmax, stop_ms: stop, ident: p.length >= 11 ? p[10] : null, oppo: oppo, text: svoocCapText(end, word, vmax, stop, abortWord) };
  }
  // The run summary's VOOC-family lines (tools/charger_summary.py _svooc_lines): the ident the detection heard (every level),
  // then the ceiling stage's words when it ran (Medium, Deep; the OPPO test's line instead when the cable was presented). [] for a run without either, or a null readout (older firmware).
  function svoocLines(sv) {
    if (!sv) return [];
    var out = sv.ident ? ["VOOC family ident 0x" + sv.ident.toString(16).toUpperCase().padStart(2, "0")] : [];
    if (sv.oppo && sv.oppo.cable && (sv.ident || sv.oppo.auth || sv.end !== "not run")) out.push("OPPO test: " + sv.oppo.text + " (protocol read, no load)");
    else if (sv.end !== "not run") out.push("SVOOC ceiling: " + sv.text + " (protocol read, no load)");
    return out;
  }
  // mode: undefined = read; "off" | "on" | "usb-a" = set (Busy while a run is active). "usb-a" stays on the wire and runs as "on":
  // the charger test waives nothing now (latch policy 2026-11-15; the K2's Review step warns about the other port).
  K2Remote.prototype.chargerSvoocCap = async function (mode) {
    var payload = [];
    if (mode !== undefined) {
      var m = SVOOC_CAP_MODES.indexOf(mode);
      if (m < 0) throw new RangeError("svooc cap mode is off, on or usb-a");
      payload = [m];
    }
    return decodeChargerSvoocCap((await this.link.call(CMD.CHARGER_SVOOC_CAP, payload)).payload);
  };

  // 0x5D: read (no argument) or set the deep-sweep step of the next charger-test run (k2_remote.charger_sweep_depth); the depth name back.
  var SWEEP_DEPTHS = ["100", "200", "phone", "20"];   // ctsweep::Depth order (mV); phone retired 2026-12-19 (the K2 answers BadArg)
  K2Remote.prototype.chargerSweepDepth = async function (depth) {
    var payload = [];
    if (depth !== undefined) {
      var i = SWEEP_DEPTHS.indexOf(String(depth));
      if (i < 0 || i === 2) throw new RangeError("sweep depth is 200, 100 or 20");
      payload = [i];
    }
    var p = (await this.link.call(CMD.CHARGER_SWEEP_DEPTH, payload)).payload;
    need(p, 1, "charger sweep depth");
    return p[0] < SWEEP_DEPTHS.length ? SWEEP_DEPTHS[p[0]] : String(p[0]);
  };

  // 0x0B [4, flags] reply: result (0 accepted, 1 refused), reason (TEST_REASONS), the VBUS behind the refusal (LE16 mV).
  function decodeChargerTestStart(p) {
    if (p.length !== 4 || p[0] > 1 || p[1] >= TEST_REASONS.length) throw new FrameError("invalid charger-test start reply");
    var refused = p[0] === 1;
    return { accepted: !refused, busy: false, refusal: refused ? TEST_REASONS[p[1]] : null, refusal_mv: dv(p).getUint16(2, true) };
  }
  // o.confirm: the user confirmed (the firmware answers NEED_CONFIRM without it). o.allTests (default true): the "All tests" preset,
  // false keeps the device's draft selection. Accepted = the K2's confirm window is open and confirms itself once its Ra guard window
  // is full; the run then starts, waits for the charger, or is refused by the K2's own later checks (follow it with chargerTestRun).
  K2Remote.prototype.chargerTestStart = async function (o) {
    o = o || {};
    var flags = (o.confirm ? CT_START_CONFIRM : 0) | (o.allTests === false ? 0 : CT_START_ALL_TESTS);
    try { return decodeChargerTestStart((await this.link.call(CMD.CHARGER_TEST, [CT_START_REQ, flags])).payload); }
    catch (e) {
      if (!(e instanceof RemoteError)) throw e;
      if (e.status === STATUS.BUSY)
        return { accepted: false, busy: true, refusal: "a run, a wait, a resume prompt or a confirmation already holds the test", refusal_mv: 0 };
      if (e.status === STATUS.BAD_LENGTH || e.status === STATUS.BAD_ARG)
        throw new FrameError("this firmware has no remote charger-test START (older than the web-ct build)");
      throw e;
    }
  };
  // 0x0B [5]: the device's own stop (BACK). Returns what it stopped (CT_STOPPED).
  K2Remote.prototype.chargerTestCancel = async function () {
    var p = (await this.link.call(CMD.CHARGER_TEST, [CT_CANCEL_REQ])).payload;
    if (p.length !== 1 || p[0] >= CT_STOPPED.length) throw new FrameError("invalid charger-test cancel reply");
    return { stopped: CT_STOPPED[p[0]] };
  };

  // One look at the K2 while an accepted START settles (status and view may be null: a read the K2 did not answer).
  // outcome null = keep looking; "started" = the run id went up; "guard" = the Ra guard's Refuse stage (send CANCEL, as BACK
  // would); "listwarn" = the caps differ from the card's last list (the run goes on after a second START); "refused" = back on Review after the confirmation or the wait, run id unchanged (status.reason and the footer say why).
  function ctStartStep(beforeRunId, status, view, moved) {
    if (status && status.run_id !== beforeRunId) return { moved: moved, outcome: "started" };
    if (!view) return { moved: moved, outcome: null };
    if (view.stage === "refuse") return { moved: moved, outcome: "guard" };
    if (view.stage === "listwarn") return { moved: moved, outcome: "listwarn" };
    if (view.stage === "waiting" || (view.stage === "review" && view.confirming)) return { moved: true, outcome: null };
    if (view.stage === "review" && moved) return { moved: moved, outcome: "refused" };
    return { moved: moved, outcome: null };
  }

  // Units and cable first (when given), then START, then follow the K2's own stages until a run starts or the K2 refuses.
  // Never throws for a refusal: { started: true, run_id, previous_run_id } or { started: false, stage, refusal, ... }.
  // o: { units: [names] | [] (default order) | undefined (leave), cable: { kind, seq } | undefined, allTests, confirm,
  //      sleep(ms), onStep({ view, status, waited_ms }), onListWarning(text) }: a "list changed" warning is reported once, then START is sent again.
  K2Remote.prototype.chargerTestRun = async function (o) {
    o = o || {};
    var self = this, sleep = o.sleep || function (ms) { return new Promise(function (r) { setTimeout(r, ms); }); };
    async function soft(fn) {
      try { return await fn(); }
      catch (e) { if (e instanceof RemoteTimeout) return null; throw e; }
    }
    if (o.units !== undefined) await this.chargerUnits(o.units);
    if (o.cable) await this.chargerCable(o.cable);
    var before = (await this.chargerTest("status", { now: false })).run_id;
    var r = await this.chargerTestStart({ confirm: o.confirm, allTests: o.allTests });
    if (!r.accepted)
      return { started: false, stage: r.busy ? "busy" : "preflight", refusal: r.refusal, refusal_mv: r.refusal_mv, run_id: before };
    var waited = 0, moved = false, warned = false;
    while (waited < CT_START_FOLLOW_MS) {
      await sleep(CT_START_POLL_MS);
      waited += CT_START_POLL_MS;
      var st = await soft(function () { return self.chargerTest("status", { now: false }); });
      var view = st && st.run_id !== before ? null : await soft(function () { return self.chargerTest("view", { now: false }); });
      if (o.onStep) o.onStep({ view: view, status: st, waited_ms: waited });
      var s = ctStartStep(before, st, view, moved);
      moved = s.moved;
      if (s.outcome === "started") return { started: true, run_id: st.run_id, previous_run_id: before, list_warning: warned ? CT_LIST_WARNING : null };
      if (s.outcome === "guard") {
        await this.chargerTestCancel();
        return { started: false, stage: "guard", refusal: ctGuardRefusal(view), run_id: before };
      }
      if (s.outcome === "listwarn" && !warned) {   // say so, then START again: the confirmed START goes past the warning
        warned = true;
        if (o.onListWarning) o.onListWarning(CT_LIST_WARNING);
        await this.chargerTestStart({ confirm: o.confirm, allTests: o.allTests });
        continue;
      }
      if (s.outcome === "refused") {
        var last = await soft(function () { return self.chargerTest("status", { now: false }); });
        return { started: false, stage: "final", refusal: (last && last.reason) || "unknown", message: view.message, run_id: before };
      }
    }
    return { started: false, stage: "timeout", refusal: "no run started in " + CT_START_FOLLOW_MS / 1000 + " s", run_id: before };
  };

  // ---- HTTP transport: the K2's own web server over USB networking ---------------------------------
  // Same Link, different wire: each request frame is POSTed as hex to /api/frame and the 64-byte answer
  // (JSON {"rsp": hex}) is fed back to the link. The server wants an X-K2 header on every POST (a form on
  // another site cannot set it) and confirm=1 on the calls that change VBUS; the page's own dialogs and
  // K2Remote's checks already gate those, the flag only says the call was deliberate.
  var FC_VBUS_OPS = [1, 2, 3];                           // reset, scan, trigger (0 = status is a read)
  var ACTION_VBUS_IDS = [ACTIONS["fc-scan"]];            // actions that raise the output (remote_proto.hpp action_needs_confirm)

  function frameNeedsConfirm(f) {
    var cmd = f[2];
    if (cmd === CMD.PD_REQUEST || cmd === CMD.PD_RESET || cmd === CMD.PD_RELEASE || cmd === CMD.PD_ATTACH) return true;
    if (cmd === CMD.PD_SPEC) return f[4] > 0 && f[5] === 1;                    // start (op 1)
    if (cmd === CMD.PD_HANDBACK) return f[4] > 0 && (f[5] & 1) === 1;          // flags bit0 = confirm
    if (cmd === CMD.GUARD) return f[4] > 0 && f[5] === GUARD_OPS["supply-set"];   // the bench supply switches on
    if (cmd === CMD.ACTION) return f[4] > 0 && ACTION_VBUS_IDS.indexOf(f[5]) >= 0;
    if (cmd === CMD.CHARGER_TEST) return f[4] > 0 && f[5] === CT_START_REQ;   // START (http_api.hpp: 403 without confirm=1)
    return cmd === CMD.FC && f[4] > 0 && FC_VBUS_OPS.indexOf(f[5]) >= 0;
  }

  function hex(bytes) {
    var s = "";
    for (var i = 0; i < bytes.length; i++) s += (bytes[i] < 16 ? "0" : "") + bytes[i].toString(16);
    return s;
  }

  function unhex(s) {
    if (typeof s !== "string" || s.length % 2 || /[^0-9a-fA-F]/.test(s)) throw new FrameError("bad hex in response");
    var out = new Uint8Array(s.length / 2);
    for (var i = 0; i < out.length; i++) out[i] = parseInt(s.substr(2 * i, 2), 16);
    return out;
  }

  // /api/screenshot.bmp: 66-byte header (pixel offset at 10, width at 18, height at 22, negative = top-down),
  // then RGB565 little-endian pixels.
  function decodeBmp565(buf) {
    var v = new DataView(buf);
    if (buf.byteLength < 66 || v.getUint16(0, false) !== 0x424D) throw new FrameError("not a BMP");
    if (v.getUint16(28, true) !== 16) throw new FrameError("BMP is not 16 bit");
    var off = v.getUint32(10, true), w = v.getUint32(18, true), h = v.getInt32(22, true), top = h < 0;
    if (top) h = -h;
    if (buf.byteLength < off + w * h * 2) throw new FrameError("BMP pixel data truncated");
    var px = new Uint16Array(w * h), y, x;
    for (y = 0; y < h; y++) {
      var row = top ? y : h - 1 - y;
      for (x = 0; x < w; x++) px[row * w + x] = v.getUint16(off + (y * w + x) * 2, true);
    }
    return { width: w, height: h, rgba: rgb565ToRgba(px) };
  }

  function httpTransport(base, opts) {
    opts = opts || {};
    base = base || "";
    var f = opts.fetch || (typeof fetch !== "undefined" ? fetch.bind(globalThis) : null);
    var t = { link: null };
    function check(res) {
      if (!res.ok) throw new Error("HTTP " + res.status);
      return res;
    }
    t.attach = function (link) { t.link = link; };
    t.send = async function (frame) {
      if (!f) throw new Error("fetch is not available");
      var url = base + "/api/frame?hex=" + hex(frame) + (frameNeedsConfirm(frame) ? "&confirm=1" : "");
      var res = check(await f(url, { method: "POST", headers: { "X-K2": "1" } }));
      var body = await res.json();
      if (t.link) t.link.feed(unhex(body.rsp));
    };
    t.screenshot = async function () {
      if (!f) throw new Error("fetch is not available");
      var res = await f(base + "/api/screenshot.bmp");
      if (!res.ok) {   // the device's reason (a timing run, not built in), not only the status
        var why = ""; try { why = (await res.json()).error || ""; } catch (e) { /* no JSON body */ }
        throw new Error("HTTP " + res.status + (why ? ": " + why : ""));
      }
      return decodeBmp565(await res.arrayBuffer());
    };
    return t;
  }

  // ---- relay transport: tools/k2_web_relay.py holds the K2 and passes frames over HTTP (headless QA) ----------------
  // POST /relay/send?hex= writes one frame; GET /relay/recv?after=N long-polls every frame the K2 sent since index N
  // (answers, log text, change events), so it is a push link like HID (kind set: onChange arms the events).
  // open() reads /relay/hello for the first index; onClose(err) fires once when the poll fails (relay gone).
  function relayTransport(base, opts) {
    opts = opts || {};
    base = base || "";
    var f = opts.fetch || (typeof fetch !== "undefined" ? fetch.bind(globalThis) : null);
    var t = { kind: "relay", link: null, closed: false, next: 0, info: null, onClose: null, pumping: false };
    var ac = typeof AbortController !== "undefined" ? new AbortController() : null;
    function check(res) { if (!res.ok) throw new Error("relay HTTP " + res.status); return res; }
    t.open = async function () {
      if (!f) throw new Error("fetch is not available");
      t.info = await check(await f(base + "/relay/hello")).json();
      t.next = t.info.next;
      return t;
    };
    t.send = async function (frame) {
      if (t.closed) throw new Error("relay link is closed");
      check(await f(base + "/relay/send?hex=" + hex(frame), { method: "POST", headers: { "X-K2": "1" } }));
    };
    async function pump() {
      while (!t.closed) {
        var j;
        try { j = await check(await f(base + "/relay/recv?after=" + t.next, ac ? { signal: ac.signal } : undefined)).json(); }
        catch (e) {
          if (!t.closed) {
            t.closed = true;
            if (t.link) t.link.abort(e);
            if (t.onClose) t.onClose(e);
          }
          return;
        }
        if (t.closed) return;
        t.next = j.next;
        for (var i = 0; i < j.frames.length; i++) if (t.link) t.link.feed(unhex(j.frames[i]));
      }
    }
    t.attach = function (link) {
      t.link = link;
      if (!t.pumping) { t.pumping = true; pump(); }
    };
    t.close = function () { t.closed = true; if (ac) ac.abort(); return Promise.resolve(); };
    return t;
  }

  // ---- which K2 USB function a WebHID device is ----------------------------------------------------------
  // The bootloader enumerates with the app's VID:PID but its own product string. It re-arms its OUT endpoint
  // only after answering a frame it understands, so one app frame (a PING) leaves it refusing every later write
  // until a USB bus reset, and the flasher then times out. Never send app frames to a "bootloader".
  var BOOT_PRODUCT = "WITRN.K2", APP_PRODUCT = "Open-K2";
  function hidRole(dev) {
    var p = (dev && dev.productName) || "";
    if (p.indexOf(BOOT_PRODUCT) >= 0) return "bootloader";
    if (p.indexOf(APP_PRODUCT) === 0) return "app";
    return "unknown";
  }

  // ---- WebHID transport: one report per frame, report ID 0 ------------------------------------------
  // dev is a WebHID HIDDevice (already opened). attach() hooks the input reports to the link.
  function hidTransport(dev) {
    return {
      device: dev, kind: "hid",
      send: function (f) { return dev.sendReport(0, f); },
      attach: function (link) {
        dev.oninputreport = function (ev) { link.feed(new Uint8Array(ev.data.buffer, ev.data.byteOffset, ev.data.byteLength)); };
      },
      close: function () { dev.oninputreport = null; return dev.close(); }
    };
  }

  // ---- WebUSB transport: the vendor interface (class 0xFF) with one bulk IN and one bulk OUT endpoint -----
  // Firmware K2_WEBUSB builds carry the same 64-byte frames as the HID reports, minus the report ID, on that
  // pair: one frame per bulk OUT transfer, answers and streams on bulk IN (a zero-length packet follows a
  // transfer that is a multiple of 64 bytes, so empty reads are skipped and the byte stream is cut into
  // frames here, like the firmware does on its side). Works in Chrome on Android and the desktop; the
  // page must be served from https or localhost, and Windows binds WinUSB from the device's own descriptors.

  // {configuration, iface, alt, epIn, epOut, packetSize} of the vendor interface, or null.
  function usbVendorInterface(device) {
    var cfg = device.configuration || (device.configurations && device.configurations[0]);
    if (!cfg) return null;
    for (var i = 0; i < cfg.interfaces.length; i++) {
      var itf = cfg.interfaces[i];
      for (var a = 0; a < itf.alternates.length; a++) {
        var alt = itf.alternates[a];
        if (alt.alternateSetting !== 0 || alt.interfaceClass !== 0xFF) continue;
        var epIn = null, epOut = null, size = 0;
        for (var e = 0; e < alt.endpoints.length; e++) {
          var ep = alt.endpoints[e];
          if (ep.type !== "bulk") continue;
          if (ep.direction === "in" && epIn === null) { epIn = ep.endpointNumber; size = ep.packetSize; }
          else if (ep.direction === "out" && epOut === null) epOut = ep.endpointNumber;
        }
        if (epIn !== null && epOut !== null) {
          return { configuration: cfg.configurationValue, iface: itf.interfaceNumber, alt: 0, epIn: epIn, epOut: epOut, packetSize: size || FRAME_SIZE };
        }
      }
    }
    return null;
  }

  // device is a WebUSB USBDevice. open() claims the interface; attach() (called by Link) starts the read
  // loop. onClose(err) fires once when the loop ends on its own (unplug), not after close().
  function webusbTransport(device) {
    var t = { device: device, kind: "usb", info: null, link: null, closed: false, onClose: null };
    var rx = new Uint8Array(0);

    t.open = async function () {
      var info = usbVendorInterface(device);
      if (!info) throw new Error("this device has no vendor interface (the firmware is built without WebUSB, or runs HID only)");
      if (!device.opened) await device.open();
      if (!device.configuration || device.configuration.configurationValue !== info.configuration) await device.selectConfiguration(info.configuration);
      await device.claimInterface(info.iface);
      t.info = info;
      return t;
    };

    t.send = async function (frame) {
      if (!t.info || t.closed) throw new Error("USB link is closed");
      var r = await device.transferOut(t.info.epOut, frame);
      if (r.status !== "ok" || r.bytesWritten !== frame.length) {
        if (r.status === "stall") { try { await device.clearHalt("out", t.info.epOut); } catch (e) { /* the next write reports it */ } }
        throw new Error("USB write failed (" + r.status + ")");
      }
    };

    function frames(chunk) {
      var cat = new Uint8Array(rx.length + chunk.length);
      cat.set(rx); cat.set(chunk, rx.length);
      var off = 0;
      while (cat.length - off >= FRAME_SIZE) {
        if (t.link) t.link.feed(cat.slice(off, off + FRAME_SIZE));
        off += FRAME_SIZE;
      }
      rx = cat.slice(off);
    }

    async function pump() {
      while (!t.closed) {
        var r;
        try { r = await device.transferIn(t.info.epIn, FRAME_SIZE); }
        catch (e) {
          if (!t.closed) {
            t.closed = true;
            if (t.link && t.link.abort) t.link.abort(e);
            if (t.onClose) t.onClose(e);
          }
          return;
        }
        if (t.closed) return;
        if (r.status === "stall") {
          try { await device.clearHalt("in", t.info.epIn); } catch (e) { /* the next read reports it */ }
          continue;
        }
        if (r.status !== "ok" || !r.data || r.data.byteLength === 0) continue;      // babble or a ZLP
        frames(new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength));
      }
    }

    t.attach = function (link) {
      t.link = link;
      if (t.info && !t.pumping) { t.pumping = true; pump(); }
    };

    t.close = async function () {
      t.closed = true;
      if (t.info) { try { await device.releaseInterface(t.info.iface); } catch (e) { /* unplugged */ } }
      try { await device.close(); } catch (e) { /* unplugged */ }
    };
    return t;
  }

  return {
    hidTransport: hidTransport, hidRole: hidRole, webusbTransport: webusbTransport, usbVendorInterface: usbVendorInterface,
    FRAME_SIZE: FRAME_SIZE, CMD: CMD, DFU_MAGIC: DFU_MAGIC, FACTORY_WIPE_MAGIC: FACTORY_WIPE_MAGIC, STATUS: STATUS, STAGE_NAMES: STAGE_NAMES, BUTTONS: BUTTONS, ACTIONS: ACTIONS, PAGES: PAGES, MENUS: MENUS, pageName: pageName,
    SHORT_PRESS_MS: SHORT_PRESS_MS, LONG_PRESS_MS: LONG_PRESS_MS,
    decodeProv: decodeProv, CABLE_SEEN: CABLE_SEEN, CABLE_SPEEDS: CABLE_SPEEDS,
    decodeIdent: decodeIdent, identFields: identFields, IDENT_OUTCOMES: IDENT_OUTCOMES,
    decodeTwinRecord: decodeTwinRecord, decodeTwinPredict: decodeTwinPredict, decodeTwinLearn: decodeTwinLearn,
    decodeTwinInlineStart: decodeTwinInlineStart, decodeTwinInlineStatus: decodeTwinInlineStatus,
    TWIN_ERRS: TWIN_ERRS, decodePdLimit: decodePdLimit, decodePdLimitConfig: decodePdLimitConfig,
    pdLimitConfigBytes: pdLimitConfigBytes, LIM_STATES: LIM_STATES, LIM_WHYS: LIM_WHYS, decodeBatteryStatus: decodeBatteryStatus, decodeBatteryRecord: decodeBatteryRecord,
    FrameError: FrameError, RemoteError: RemoteError, RemoteTimeout: RemoteTimeout, BootloaderDetected: BootloaderDetected,
    CARD_GROUPS: CARD_GROUPS, packRequest: packRequest, parseResponse: parseResponse, isResponse: isResponse, isEvent: isEvent, parseEvent: parseEvent,
    decodeEvents: decodeEvents, changeBits: changeBits, CHANGE_BITS: CHANGE_BITS,
    isBootloaderFrame: isBootloaderFrame, classify: classify, logText: logText,
    directionOf: directionOf, decodePing: decodePing, decodePingHw: decodePingHw, requestCeilingMv: requestCeilingMv, decodeState: decodeState, cableKelvin: cableKelvin, decodeSession: decodeSession, decodeDiag: decodeDiag, decodeKeys: decodeKeys, decodePdo: decodePdo, decodeEprInfo: decodeEprInfo, decodeTransCapStatus: decodeTransCapStatus, PDP_SOURCES: PDP_SOURCES,
    decodeChargerTest: decodeChargerTest, testRow: testRow, decodeChargerTestView: decodeChargerTestView, decodeChargerTestNow: decodeChargerTestNow, TEST_ALGORITHMS: TEST_ALGORITHMS, TEST_REASONS: TEST_REASONS, TEST_STAGES: TEST_STAGES, TEST_LEVELS: TEST_LEVELS, SWEEP_DEPTHS: SWEEP_DEPTHS,
    TEST_STATES: TEST_STATES, CARD_STATES: CARD_STATES, TEST_UNITS: TEST_UNITS, TEST_UNIT_LABELS: TEST_UNIT_LABELS, TEST_DEFAULT_UNITS: TEST_DEFAULT_UNITS,
    CT_START_REQ: CT_START_REQ, CT_CANCEL_REQ: CT_CANCEL_REQ, CT_START_CONFIRM: CT_START_CONFIRM, CT_START_ALL_TESTS: CT_START_ALL_TESTS,
    CT_STOPPED: CT_STOPPED, CT_CABLE_KINDS: CT_CABLE_KINDS, CT_BUILTINS: CT_BUILTINS, CT_GUARD_REFUSAL: CT_GUARD_REFUSAL, CT_PULSE_REFUSAL: CT_PULSE_REFUSAL, CT_PULSE_FOOTER: CT_PULSE_FOOTER, ctGuardRefusal: ctGuardRefusal, CT_LIST_WARNING: CT_LIST_WARNING,
    CT_START_FOLLOW_MS: CT_START_FOLLOW_MS, CT_START_POLL_MS: CT_START_POLL_MS,
    decodeChargerCable: decodeChargerCable, decodeChargerSvoocCap: decodeChargerSvoocCap, svoocLines: svoocLines, decodeChargerTestStart: decodeChargerTestStart, ctStartStep: ctStartStep,
    decodeEmarker: decodeEmarker, decodeEmarkerDetail: decodeEmarkerDetail, decodeCableFull: decodeCableFull, decodeActiveExtra: decodeActiveExtra, decodeAdcRaw: decodeAdcRaw,
    decodeRippleInfo: decodeRippleInfo, decodeIdentity: decodeIdentity, decodeSourceInfo: decodeSourceInfo, decodeUfcsInfo: decodeUfcsInfo, answerLog: answerLog, ANSWER_LOGS: ANSWER_LOGS, UFCS_ASKS: UFCS_ASKS, decodePdTrigger: decodePdTrigger, decodeMatch: decodeMatch, decodeMemory: decodeMemory, memoryView: memoryView, decodeFsCheck: decodeFsCheck, decodeFsScrub: decodeFsScrub, STORE_OP_SCRUB: STORE_OP_SCRUB, STORE_OP_CHECK: STORE_OP_CHECK, decodePower: decodePower, powerSetBytes: powerSetBytes, SETTINGS: SETTINGS, SETTINGS_USB_MODES: SETTINGS_USB_MODES, LINK_RESET_RESULTS: LINK_RESET_RESULTS, EPR_READ_RESULTS: EPR_READ_RESULTS, decodeSettings: decodeSettings, settingsSetBytes: settingsSetBytes, settingText: settingText, settingChoices: settingChoices, parseBootInfo: parseBootInfo, MEM_FS_CAUTION_PCT: MEM_FS_CAUTION_PCT, MEM_FS_ERROR_PCT: MEM_FS_ERROR_PCT, decodeStop: decodeStop, decodeLease: decodeLease, decodeGuardFuse: decodeGuardFuse, decodeGuardLimit: decodeGuardLimit, decodeGuardSupply: decodeGuardSupply, decodeIdentifyProgress: decodeIdentifyProgress, decodeIdentifyExt: decodeIdentifyExt, PD_ERRS: PD_ERRS,
    decodeFc: decodeFc, decodeVoocSummary: decodeVoocSummary, decodeVoocRows: decodeVoocRows, parseLogStats: parseLogStats,
    formatAgo: formatAgo, formatUptime: formatUptime, isUnknownCmd: isUnknownCmd, FC_PROTOS: FC_PROTOS, FC_LEVELS: FC_LEVELS, FC_NAMES: FC_NAMES,
    ADC_CHANNELS: ADC_CHANNELS, ADC_SCAN: ADC_SCAN, RIPPLE_SAMPLES: RIPPLE_SAMPLES, RIPPLE_FULL_SCALE: RIPPLE_FULL_SCALE,
    FC_SAFE_MV: FC_SAFE_MV, rle565Decode: rle565Decode, decodeScreenInfo: decodeScreenInfo, SHOT_REFUSED_TIMING: SHOT_REFUSED_TIMING,
    rgb565ToRgba: rgb565ToRgba, httpTransport: httpTransport, decodeBmp565: decodeBmp565, Link: Link, K2Remote: K2Remote,
    decodeBbCaps: decodeBbCaps, decodeBbCapRead: decodeBbCapRead, parseBbRecords: parseBbRecords, pdMessageName: pdMessageName,
    formatBbDelta: formatBbDelta, bbJson: bbJson, bbFile: bbFile, bbIdentity: bbIdentity, bbLink: bbLink, bbMessageRows: bbMessageRows,
    HANDBACK_VERDICTS: HANDBACK_VERDICTS, handbackText: handbackText, APPLE_REFUSALS: APPLE_REFUSALS, CARD_NAME_RE: CARD_NAME_RE,
    decodePdSpecStatus: decodePdSpecStatus, decodePdSpecSeen: decodePdSpecSeen, decodePdSpecBlob: decodePdSpecBlob, decodePdSpecLists: decodePdSpecLists, pdSpecListText: pdSpecListText, pdSpecPdoText: pdSpecPdoText, decodePdSpecRecord: decodePdSpecRecord, pdSpecValue: pdSpecValue, pdSpecLimit: pdSpecLimit, pdSpecAt: pdSpecAt, pdSpecRangeText: pdSpecRangeText,
    PDSPEC_CHECKS: PDSPEC_CHECKS, PDSPEC_BY_KEY: PDSPEC_BY_KEY, PDSPEC_KEY_FAMILIES: PDSPEC_KEY_FAMILIES, PDSPEC_KEY_FAMILY_NAMES: PDSPEC_KEY_FAMILY_NAMES, PDSPEC_LIMITS: PDSPEC_LIMITS, PDSPEC_MATRIX_CELLS: PDSPEC_MATRIX_CELLS, pdSpecMatrixCell: pdSpecMatrixCell, pdSpecMatrixTakes: pdSpecMatrixTakes, pdSpecRef: pdSpecRef, PDSPEC_FAM_BITS: PDSPEC_FAM_BITS, PDSPEC_CABLES: PDSPEC_CABLES, PDSPEC_TOOL_ORDER: PDSPEC_TOOL_ORDER, PDSPEC_TOOL_SIZES: PDSPEC_TOOL_SIZES, PDSPEC_TOOL_GROUPS: PDSPEC_TOOL_GROUPS, pdSpecFamText: pdSpecFamText, pdSpecGroups: pdSpecGroups, pdSpecCapsSplit: pdSpecCapsSplit, pdSpecCapsFamilies: pdSpecCapsFamilies, PDSPEC_CAPS_FAMS: PDSPEC_CAPS_FAMS, PDSPEC_SKIPS: PDSPEC_SKIPS, PDSPEC_CAPS_NOTES: PDSPEC_CAPS_NOTES, PDSPEC_STEPS: PDSPEC_STEPS, pdSpecPsText: pdSpecPsText, pdSpecOrderText: pdSpecOrderText, pdSpecCellText: pdSpecCellText, pdSpecCapsText: pdSpecCapsText, pdSpecCapsNamedBit: pdSpecCapsNamedBit, pdSpecCellLo: pdSpecCellLo, pdSpecCableText: pdSpecCableText, pdSpecWordCheck: pdSpecWordCheck, pdSpecNoteText: pdSpecNoteText, pdSpecWordFailBits: pdSpecWordFailBits, pdSpecHeard: pdSpecHeard, pdSpecRejudge: pdSpecRejudge, pdSpecClaim: pdSpecClaim, pdSpecClaimOf: pdSpecClaimOf, pdSpecEprSeen: pdSpecEprSeen, pdSpecClaimSum: pdSpecClaimSum, pdSpecRejudgeRun: pdSpecRejudgeRun, pdSpecPenalty: pdSpecPenalty, pdSpecRescore: pdSpecRescore, pdSpecCapsRules: pdSpecCapsRules, PDSPEC_ORDER_REVS: PDSPEC_ORDER_REVS, PDSPEC_CAPS_WORDS: PDSPEC_CAPS_WORDS, PDSPEC_CAPS_PASS: PDSPEC_CAPS_PASS, PDSPEC_ORDER_WORDS: PDSPEC_ORDER_WORDS, PDSPEC_ORDER_OK: PDSPEC_ORDER_OK, PDSPEC_STOPS: PDSPEC_STOPS, PDSPEC_CHG: PDSPEC_CHG, pdSpecMerge: pdSpecMerge, PDSPEC_ACTS: PDSPEC_ACTS, PDSPEC_FAULTS: PDSPEC_FAULTS, PDSPEC_STARTS: PDSPEC_STARTS, PDSPEC_FAMILIES: PDSPEC_FAMILIES, PDSPEC_STATES: PDSPEC_STATES, PDSPEC_MARGINAL: PDSPEC_MARGINAL, pdSpecMarginal: pdSpecMarginal,
    decodeChargerSpecSection: decodeChargerSpecSection, decodeChargerSpecRanges: decodeChargerSpecRanges, CT_SPEC_APDO: CT_SPEC_APDO,
    CT_SPEC_APDO_BYTES: CT_SPEC_APDO_BYTES, CT_SPEC_ORDER: CT_SPEC_ORDER, CT_SPEC_SHORT: CT_SPEC_SHORT, CT_SPEC_WIRE: CT_SPEC_WIRE, CT_SPEC_DETAIL_WIRE: CT_SPEC_DETAIL_WIRE, CT_SPEC_DETAIL_HEAD: CT_SPEC_DETAIL_HEAD, specLines: specLines,
    relayTransport: relayTransport
  };
})();
if (typeof module !== "undefined" && module.exports) module.exports = K2Proto;
