// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
"use strict";
// The Open-K2 results viewer, logic only: no DOM, no network, no dependencies. view.js draws what this file works out.
//
// Reads the link a K2 shows as a QR code (docs/features/QR_SHARE.md, "Link form"):
//
//   <this page>#<version><kind>.<base64url record>
//     version "1": the record as the K2 data frame carries it; kind "c" the plain record, "z" its LZ4 block, the other
//                  letters the same (upper case = packed); kind "t" a plain ASCII text record, never packed
//     version "2": the bit-packed schema v2 record of the card ("c") and the cable ("e"), uncompressed; expandCardV2() /
//                  expandEmkV2() below turn it back into the exact version "1" record, so every decoder and view here reads
//                  a version "2" link exactly as the version "1" link of the same record
//
// splitLink() reads the K2 data frame as well ("K2:<tag><schema>:<base45>", what the boot screen and the Share view's
// "K2 data" code carry; pasted, or after a "#"; several pasted lines for a record of several parts), the twin of
// tools/k2_qr.py parse_part / assemble / decode_texts: base45, frame and record check values, packed (LZ4) frames, and
// schema 2 expanded to the schema 1 record. It gives the same {version, letter, kind, record} as a link of the same record.
//
// (the other kinds, a cable, the source's PDOs, the firmware identity and the boot report, are read by records.js on top of
// splitLink() here) and turns the charger report card inside into (1) the card as plain data, the same keys tools/report_card.py and the
// firmware's card JSON, and (2) a view model: the badges (one per capability, what was achieved) and the full
// results. Tables and rules mirror tools/report_card.py, tools/k2_qr.py and include/k2/chargertest/report_card.hpp;
// tests/test_cardpage.mjs checks the three against each other on golden cards (tests/fixtures/qrlink.tsv).
// A Deep run's format 11 card carries the Deep block after the record (deep.js decodes it): splitLink() gives it as `deep`, parseLink() puts
// its decoded form on the card (card.deep, or card.deep_error when the block cannot be read) and sections() lists it. Format 12 lets a card
// of any level carry a block whose tail is the Xiaomi section (card.deep.xiaomi, its own "Xiaomi" section).
// Loaded by the page as a script (window.K2Card, after deep.js) and by Node as a module (module.exports).
var K2Card = (function () {
  var D = typeof K2Deep !== "undefined" ? K2Deep : require("./deep.js");
  var LINK_VERSION = "1";
  var PAYLOAD = 250;      // card formats 10 and 11 (11 = the same payload, the Deep block travels beside it); formats 3..9 are 144, 162, 178, 190, 196, 198, 214 bytes
  var V8_PAYLOAD = 198;   // format 8 payload; format 9 adds the 16-byte spread block after it
  var V7_PAYLOAD = 196;   // format 7 ends with the repeat block; format 8 adds the re-balance count after it
  var V6_PAYLOAD = 190;   // format 6 ends with the UFCS modes; format 7 adds the repeat block after them
  var V5_PAYLOAD = 178;   // format 5 ends with the cable block; format 6 adds the UFCS modes after it
  var REPEAT_AT = 190;    // format 7: times u8, last_boots u16, last_uptime_s u24 (a format 6 payload has its CRC here)
  var V8_AT = 196;        // format 8: rebalanced u8 + spare (a format 7 payload ends here: its CRC is not read)
  var V9_AT = 198;        // format 9: 4 ranges x 4 levels of int8 mV setpoint error, 0x80 = none (a format 8 payload ends here)
  var V9_PAYLOAD = 214;   // format 9 payload; format 8 is 198
  var V10_AT = 214;       // format 10: 4 ranges x 9 bytes deep-sweep summary (int8 min/max/worst mV, then 5 x 9-bit 100 mV fields in 6 bytes)
  var V10_PAYLOAD = 250;  // format 10 payload
  var UFCS_AT = 178;      // format 6: 4 modes of u24 (lo 100 mV 8 bits, hi 100 mV 9 bits, current in 50 mA 7 bits); hi 0 = unused
  var MAX_UFCS = 4;
  var FORMAT = 17;        // the newest card format this file reads (17 = the Deep block may carry the SCP sweep section; 16 = the Deep block's spec part may carry the caps power rule cells; 15 = the Deep block's spec part may carry the PDO order cell; 14 = v2 link may carry per-step results; 13 = the block's spec part may carry each range's word; 12 = the block may carry the Xiaomi section; payload as 11)
  var MAX_RANGES = 4;
  var RECORD_MAGIC = 0xA6;
  var MAX_UNPACKED = 4096;

  var ALGORITHMS = ["PD2.0 fixed", "PD3.x fixed", "PD3.1+ EPR", "PD3.2+ SPR AVS", "PPS (PD3.x)",
    "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC 5V handshake", "SVOOC 5V handshake",
    "SVOOC65 5V handshake", "UFCS", "VIVO", "PD3.0 revision", "PD3.1 revision", "PD3.2 revision", "EPR AVS",
    "QC2 Class B", "QC3 Class B"];
  var GROUPS = ["PD", "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO"];
  var REASONS = ["", "disabled", "not advertised", "over voltage cap", "not implemented", "confirm no load",
    "no power monitor", "no source", "load attached", "tool busy", "fake offers",
    "request failed", "timeout", "voltage outside band", "hard reset", "source lost",
    "cancelled", "5V release failed", "offers changed", "PD active: use QC port",
    "revision cannot be forced", "select at least one test", "physical cable limit", "unsupported PDO layout",
    "charger stayed in PD", "rebooted during request", "rebooted during handover", "EPR entry refused", "no contract",
    "source shut off (needs replug)", "no PD after re-attach", "VBUS cut, source recovered", "blocked by PD",
    "no QC3+ response", "rebooted 3x", "needs external power", "PD gave up before START", "Class A only (no 20 V)",
    "not unlocked", "20 V via QC3 only", "PD only (output off)", "capped below target", "withdrawn by source", "wrong voltage on 5V contract", "needs load", "floored above target", "step resolution", "HID-cable loop: 5V lock", "advertised", "light run: not asked", "port cuts without load", "output folds back", "Xiaomi chain", "transition check", "D+/D- open: flip or data cable", "VID not OPPO/OnePlus/vivo", "no VBUS with OPPO cable", "output dips", "VBUS lost, no handshake", "no QC2 level", "floor above QC3 min", "floor above SCP min"];
  var CAPPED = "capped below target";
  var STATES = ["Setup", "Verify 5V", "Negotiating", "Hold", "Return to 5V", "Complete", "Stopped",
    "UNSAFE: unplug source", "Detach charger", "Initializing...", "SVOOC ceiling", "PD spec"];
  var HANDOVER = ["not tried", "fell back", "stayed PD", "fault", "reboot", "in PD contract", "dark"];
  var VERDICT = ["none", "pass", "fail", "skip"];
  var FC_FAILS = ["none", "need confirm", "over limit", "no power monitor", "busy", "unsupported", "no handshake",
    "no response", "voltage not reached", "overvoltage", "source lost", "aborted", "PD or load active",
    "no answer", "handshake ok", "detected", "acked, no change", "set not taken", "no VBUS", "no ready answer"];
  var PD_ERRS = ["ok", "no source capabilities", "bad PDO position", "above the voltage cap", "bad voltage",
    "live sink attached", "busy", "PDO advertises no current"];
  var SINK_RESULTS = ["none", "ok", "rejected", "source busy", "timeout", "no GoodCRC", "hard reset", "soft reset",
    "dropped to 5V", "over the cap", "EPR refused", "bad choice", "not offered"];
  var EPR_DETAILS = {136: "cause unknown", 137: "cable not EPR capable", 138: "no VCONN from source",
    139: "no EPR bit in RDO", 140: "source busy, retry", 141: "no EPR bit in PDO", 142: "invalid reason", 143: "invalid reason",
    144: "EPR: above K2's 36V monitor", 145: "EPR: above K2's 48V monitor", 146: "EPR: above the K2's monitor",
    147: "EPR offered: needs EPR cable", 148: "EPR list withheld: cable-gated",
    149: "cause unknown", 150: "cable not EPR capable",
    151: "no VCONN from source", 152: "no EPR bit in RDO",
    153: "source busy, retry", 154: "no EPR bit in PDO",
    155: "not unlocked (no OEM chain)", 156: "not unlocked (chain unfinished)", 157: "not unlocked (3 A cable)",
    158: "not unlocked (vendor not accepted)", 159: "not unlocked (source reset)"};
  // VID -> vendor name: vendors.js, generated from tools/vendors.csv (the firmware's table too); a script tag in the page.
  var BRANDS = typeof K2Vendors !== "undefined" ? K2Vendors : require("./vendors.js");
  var EPR_LEVELS = ["28V", "36V", "48V"];
  var QUALCOMM_VID = 0x05C6;
  var QC5_MIN_WATTS = 100;
  var MOTOROLA_VID = 0x22B8;
  var SAMSUNG_VID = 0x04E8;
  var LENOVO_VID = 0x17EF;
  var GUARDS = ["unknown", "none", "cable", "direct", "one-wire"];
  var CABLE_KINDS = {0: "saved clone", 1: "EPR 50V 5A (built-in)", 2: "Xiaomi 6A (built-in)", 4: "OnePlus 100W (built-in)",
    8: "Lenovo 135W (built-in)", 9: "Lenovo 140W (built-in)", 10: "Lenovo 150W (built-in)",
    11: "Lenovo 170W (built-in)", 255: "real cable"};

  // A reader's error: `code` is stable (tests and the page switch on it), `message` is for the person.
  function CardError(code, message) {
    var e = new Error(message);
    e.name = "CardError";
    e.code = code;
    return e;
  }

  // ---- bytes -----------------------------------------------------------------------------------------------------------

  var B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

  // base64url, no padding -> bytes. "=" padding and "+" "/" are not part of the format and are refused.
  function base64urlDecode(s) {
    var out = [], acc = 0, bits = 0;
    if (s.length % 4 === 1) throw CardError("bad-base64", "The link is cut short. Its last character is missing.");
    for (var i = 0; i < s.length; i++) {
      var v = B64.indexOf(s.charAt(i));
      if (v < 0) throw CardError("bad-base64", "The link has a character that is not part of a K2 code.");
      acc = (acc << 6) | v;
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        out.push((acc >> bits) & 0xFF);
        acc &= (1 << bits) - 1;
      }
    }
    return Uint8Array.from(out);
  }

  // The standard LZ4 block format (what k2/core/lz.hpp writes; tools/k2_qr.py lz4_decompress is the Python twin).
  function lz4Inflate(data, maxOut) {
    maxOut = maxOut || MAX_UNPACKED;
    var out = [], i = 0, n = data.length;
    if (n === 0) throw CardError("bad-lz4", "The packed record is empty.");
    function ext(v) {
      for (;;) {
        if (i >= n) throw CardError("bad-lz4", "The packed record is cut short.");
        var b = data[i++];
        v += b;
        if (b !== 255) return v;
      }
    }
    while (i < n) {
      var tok = data[i++];
      var lit = (tok >> 4) === 15 ? ext(15) : tok >> 4;
      if (i + lit > n) throw CardError("bad-lz4", "The packed record is damaged (literals run past the end).");
      if (out.length + lit > maxOut) throw CardError("bad-lz4", "The packed record unpacks to more than a card holds.");
      for (var k = 0; k < lit; k++) out.push(data[i + k]);
      i += lit;
      if (i === n) break;
      if (i + 2 > n) throw CardError("bad-lz4", "The packed record is cut short.");
      var off = data[i] | (data[i + 1] << 8);
      i += 2;
      var m = ((tok & 15) === 15 ? ext(15) : tok & 15) + 4;
      if (off === 0 || off > out.length) throw CardError("bad-lz4", "The packed record is damaged (bad back-reference).");
      if (out.length + m > maxOut) throw CardError("bad-lz4", "The packed record unpacks to more than a card holds.");
      for (var j = 0; j < m; j++) out.push(out[out.length - off]);   // may overlap: byte by byte
    }
    return Uint8Array.from(out);
  }

  // CRC-16/CCITT-FALSE, the store's record check.
  function crc16(b, len) {
    var c = 0xFFFF;
    for (var i = 0; i < len; i++) {
      c ^= b[i] << 8;
      for (var k = 0; k < 8; k++) c = (c & 0x8000) ? ((c << 1) ^ 0x1021) & 0xFFFF : (c << 1) & 0xFFFF;
    }
    return c;
  }

  function u(b, at, n) {   // little endian
    var v = 0;
    for (var i = n - 1; i >= 0; i--) v = v * 256 + b[at + i];
    return v;
  }

  // ---- schema v2 link records (version "2") ----------------------------------------------------------------------------
  // The JavaScript twins of tools/k2_qr.py expand_card_v2 / expand_emk_v2, key for key: a version "2" link carries the
  // bit-packed v2 record (LSB-first bit stream; varint = 7 value bits + 1 continuation bit) and expands back to the exact
  // version "1" record, so the v1 decoders above read it unchanged. The card's v2 record carries the v1 CRC-16 at its end,
  // which decodeRecord() then checks as before.

  function BitReader(b) { this.b = b; this.pos = 0; }
  BitReader.prototype.get = function (width) {   // LSB-first; past the end reads zero, as the Python twin
    var v = 0, p = 1;
    for (var i = 0; i < width; i++) {
      var at = this.pos + i;
      var byte = (at >> 3) < this.b.length ? this.b[at >> 3] : 0;
      if ((byte >> (at & 7)) & 1) v += p;
      p *= 2;
    }
    this.pos += width;
    return v;
  };
  BitReader.prototype.varint = function () {
    var v = 0, shift = 0;
    for (;;) {
      v += this.get(7) * Math.pow(2, shift);
      if (!this.get(1)) return v;
      shift += 7;
    }
  };

  var EPR_DV = [0, 280, 360, 480];                        // the v1 EPR level word (100 mV units) per 2-bit code
  var CABLE_KIND_V2 = {0: 0, 1: 1, 2: 2, 3: 4, 4: 255};    // the 3-bit cable kind code -> the v1 kind byte
  var SVDM_MASK = 0xFFFF8000 | (3 << 6) | 0x1F;            // the standard SVDM header mask, when a v2 row omits it

  // A schema v2 card record -> the 256-byte version "1" record (the current format), so decodeRecord() reads it as before. A Deep run's
  // block (a presence bit after the level byte, then u12 bit count and the bits) comes out as the array's `deep` property: the
  // blob in deep.js form (u16 LE bit count, then the bytes), absent when the record has none.
  function expandCardV2(b) {
    var r = new BitReader(b);
    if (r.get(8) !== 2) throw CardError("bad-record", "This is not a version 2 card record.");
    var rec = new Uint8Array(4 + PAYLOAD + 2);
    rec[0] = RECORD_MAGIC; rec[1] = 1; rec[2] = PAYLOAD; rec[3] = 0;
    for (var si = 0; si < 16; si++) rec[4 + 198 + si] = 0x80;   // v9 spread slots default to "no level there"
    var p = 4;   // the payload starts at record offset 4; put16/put32 take absolute record offsets
    function put16(o, v) { rec[o] = v & 0xFF; rec[o + 1] = (v >> 8) & 0xFF; }
    function put32(o, v) { put16(o, v & 0xFFFF); put16(o + 2, (v >> 16) & 0xFFFF); }
    function group() {   // verdict u2, reason u6, detail u6, then the optional max / fail, each behind its own flag bit
      var verdict = r.get(2), reason = r.get(6), detail = r.get(6);
      var maxDv = r.get(1) ? r.get(9) : 0;
      var failDv = r.get(1) ? r.get(9) : 0;
      return [verdict, reason, detail, maxDv, failDv];
    }
    function putGroup(q, g) {
      rec[q] = (g[0] << 6) | (g[1] & 0x3F);
      var v = g[3] | (g[4] << 9) | (g[2] << 18);
      rec[q + 1] = v & 0xFF; rec[q + 2] = (v >> 8) & 0xFF; rec[q + 3] = (v >> 16) & 0xFF;
    }
    put32(p + 0, r.get(32));                              // fingerprint
    put16(p + 4, r.get(16));                              // vid
    put16(p + 6, r.get(16));                              // pid
    put16(p + 8, r.varint());                             // card number
    put16(p + 10, r.varint());                            // runs
    put32(p + 12, r.varint());                            // boots
    put32(p + 16, r.varint());                            // uptime_s
    put32(p + 20, r.get(32));                             // fw
    put16(p + 24, r.varint());                            // handover_ds
    rec[p + 26] = r.get(2);                               // spec_rev
    rec[p + 27] = r.get(4);                               // num_pdos
    rec[p + 28] = r.get(3);                               // handover
    rec[p + 29] = r.get(4);                               // state
    rec[p + 30] = r.get(6);                               // reason
    var nRanges = r.get(3);
    rec[p + 31] = nRanges;
    rec[p + 32] = r.get(8);                               // ev_flags
    rec[p + 33] = FORMAT;                                 // v2 always expands to the current format
    var nl = r.get(5);
    if (nl > 20) throw CardError("bad-record", "The version 2 card record has a name that does not fit.");
    for (var i = 0; i < nl; i++) rec[p + 34 + i] = r.get(7);
    rec[p + 54] = r.get(8);                               // pdp_w
    rec[p + 55] = r.get(1) | (r.get(7) << 1);             // name_auto | pd_ma50 << 1
    var g, q, v;
    for (g = 0; g < GROUPS.length; g++) putGroup(p + 56 + 4 * g, group());
    for (i = 0; i < nRanges; i++) {
      q = p + 104 + 10 * i;
      rec[q] = r.get(5);                                  // alg
      rec[q + 1] = r.get(8);                              // pos
      var lo = r.get(9);
      var hi = r.get(9), mx = r.get(9), fail = r.get(9), ma50 = r.get(7);
      put16(q + 2, lo | (ma50 << 9));                     // lo_dv | ma50 << 9
      put16(q + 4, hi); put16(q + 6, mx); put16(q + 8, fail);
    }
    for (i = 0; i < EPR_LEVELS.length; i++) {
      q = p + 144 + 6 * i;
      var code = r.get(2);
      put16(q, code < EPR_DV.length ? EPR_DV[code] : 0);
      putGroup(q + 2, group());
    }
    if (r.get(1)) {                                       // a cable block follows
      q = p + 162;
      put32(q, r.varint());                               // seq
      put16(q + 4, r.get(16));                            // vid
      put16(q + 6, r.get(16));                            // pid
      put16(q + 8, r.get(16));                            // max_mv
      put16(q + 10, r.get(16));                           // max_ma
      var kindCode = r.get(3);
      rec[q + 12] = Object.prototype.hasOwnProperty.call(CABLE_KIND_V2, kindCode) ? CABLE_KIND_V2[kindCode] : 0;
      rec[q + 13] = r.get(8);                             // flags
      rec[q + 14] = r.get(8);                             // resumed
      rec[q + 15] = r.get(8);                             // src_flags
    }
    var nUfcs = r.get(3);
    for (i = 0; i < nUfcs; i++) {
      q = p + 178 + 3 * i;
      v = r.get(8) | (r.get(9) << 8) | (r.get(7) << 17);
      rec[q] = v & 0xFF; rec[q + 1] = (v >> 8) & 0xFF; rec[q + 2] = (v >> 16) & 0xFF;
    }
    var times = r.varint();
    rec[p + 190] = times;
    if (times > 1) {
      put16(p + 191, r.get(16));                          // last_boots
      var up = r.get(24);
      rec[p + 193] = up & 0xFF; rec[p + 194] = (up >> 8) & 0xFF; rec[p + 195] = (up >> 16) & 0xFF;
    }
    var rebalanced = (b.length * 8 - r.pos > 16) ? r.varint() : 0;   // v8 (absent in records packed before it)
    rec[p + 196] = rebalanced & 0xFF;
    if (b.length * 8 - r.pos > 16 && r.get(1)) {          // v9: the spread presence bit + 16 int8 bytes (absent before it)
      for (var si = 0; si < 16; si++) rec[p + 198 + si] = r.get(8);
    }
    if (b.length * 8 - r.pos > 16 && r.get(1)) {          // v10: the sweep presence bit + 4 x 9 bytes (absent before it)
      for (var si = 0; si < 36; si++) rec[p + 214 + si] = r.get(8);
    }
    if (b.length * 8 - r.pos >= 24) {
      rec[p + 197] = r.get(8);                            // the run's level (Light/Deep only), a whole byte before the CRC
      if (b.length * 8 - r.pos >= 24) {
        if (r.get(1)) {       // the Deep block: u12 bit count, then the bits (a Deep card only)
          var nbits = r.get(12), nbytes = (nbits + 7) >> 3;
          var blob = new Uint8Array(2 + nbytes);
          blob[0] = nbits & 0xFF; blob[1] = nbits >> 8;
          for (var bi = 0; bi < nbits; bi++) blob[2 + (bi >> 3)] |= r.get(1) << (bi & 7);
          rec.deep = blob;
        }
        if (b.length * 8 - r.pos >= 24 && r.get(1)) {     // v14: the per-step block (u13 bit count + bits)
          var snbits = r.get(13), sblob = new Uint8Array(2 + ((snbits + 7) >> 3));
          sblob[0] = snbits & 0xFF; sblob[1] = snbits >> 8;
          for (var si2 = 0; si2 < snbits; si2++) sblob[2 + (si2 >> 3)] |= r.get(1) << (si2 & 7);
          rec.steps = sblob;   // the blob CARDS op 5 returns (cardsteps.js decodes it)
        }
      }
    }
    rec[4 + PAYLOAD] = r.get(8);                          // the v1 record's CRC-16, carried so the integrity check is unchanged
    rec[4 + PAYLOAD + 1] = r.get(8);
    return rec;
  }

  // A schema v2 e-marker record -> the version "1" record (flags, name[24], the 66-byte e-marker record with its reserved
  // zeros, the quirk block), so records.js decodeEmarker() reads it as before.
  function expandEmkV2(b) {
    var r = new BitReader(b);
    if (r.get(8) !== 2) throw CardError("bad-record", "This is not a version 2 cable record.");
    var i, k, v;
    var nl = r.get(5);
    if (nl > 24) throw CardError("bad-record", "The version 2 cable record has a name that does not fit.");
    var name = [];
    for (i = 0; i < nl; i++) name.push(r.get(7));
    var flags = r.get(8);
    var rl = r.get(5);
    if (rl > 20) throw CardError("bad-record", "The version 2 cable record has an e-marker name that does not fit.");
    var rname = [];
    for (i = 0; i < rl; i++) rname.push(r.get(7));
    var specRev = r.get(2);
    var vdos = [];
    for (i = 0; i < 5; i++) vdos.push(r.get(32));
    var checksum = r.get(8);
    var rec = [flags];
    for (i = 0; i < 24; i++) rec.push(i < nl ? name[i] : 0);
    for (i = 0; i < 66; i++) rec.push(0);                  // the e-marker record, its reserved bytes zero
    for (i = 0; i < rl; i++) rec[25 + i] = rname[i];
    rec[25 + 20] = specRev;
    for (i = 0; i < 5; i++) {
      v = vdos[i] >>> 0;
      rec[25 + 21 + 4 * i] = v & 0xFF; rec[25 + 22 + 4 * i] = (v >> 8) & 0xFF;
      rec[25 + 23 + 4 * i] = (v >> 16) & 0xFF; rec[25 + 24 + 4 * i] = (v >>> 24) & 0xFF;
    }
    rec[25 + 65] = checksum;
    function put32le(a, o, val) {
      a[o] = val & 0xFF; a[o + 1] = (val >> 8) & 0xFF; a[o + 2] = (val >> 16) & 0xFF; a[o + 3] = (val >>> 24) & 0xFF;
    }
    if (r.get(1)) {                                       // a quirk block follows
      var qflags = r.get(2), unmatched = r.get(2), count = r.get(4);
      rec.push(qflags, unmatched, count);
      for (var row = 0; row < count; row++) {
        var sop = r.get(2), kind = r.get(2), nreq = r.get(2), nrep = r.get(3);
        var full = r.get(1);
        var hdrVal = r.get(32);
        var hdrMask = full ? SVDM_MASK : r.get(32);
        var w = new Array(52).fill(0);
        w[0] = sop; w[1] = kind; w[2] = nreq; w[3] = nrep;
        put32le(w, 4, hdrVal); put32le(w, 8, hdrMask);
        for (k = 0; k < nreq; k++) { var rv = r.get(32); var rm = r.get(32); put32le(w, 12 + 4 * k, rv); put32le(w, 20 + 4 * k, rm); }
        for (k = 0; k < nrep; k++) put32le(w, 28 + 4 * k, r.get(32));
        for (i = 0; i < 52; i++) rec.push(w[i]);
      }
    }
    return Uint8Array.from(rec);
  }

  // The kinds a version "2" link can carry: the card and the cable, uncompressed (the same kind letters as version "1").
  var V2_EXPANDERS = {card: expandCardV2, emarker: expandEmkV2};

  // ---- the K2 data frame ("K2:<tag><schema>:<base45 frame>") ------------------------------------------------------------
  // What the QR on the K2's boot screen (and the Share view's "K2 data" code) carries instead of a link. The JavaScript twin of
  // tools/k2_qr.py (b45decode, parse_part, assemble, decode_texts) and of include/k2/ui/qrshare.hpp: docs/features/QR_SHARE.md has the
  // frame. One part or several, one text per line; the record comes out at the version "1" shape, like a link's.
  var B45 = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
  var FRAME_TAGS = {BI: 1, EMK: 2, PDC: 3, CARD: 4, ID: 5, LOG: 6};
  var FRAME_KINDS = {1: "boot", 2: "emarker", 3: "pdcaps", 4: "card", 5: "identity"};
  var FRAME_PACKED = 0x80;      // bit 7 of the type byte: the record is an LZ4 block
  var FRAME_HEADER = 12, FRAME_CRC = 4, FRAME_PART_PAYLOAD = 330, FRAME_MAX_PARTS = 4, FRAME_MAX_RECORD = 1320;
  var FRAME_MAX_UNPACKED = 1 << 16;

  var CRC32_TABLE = (function () {
    var t = [];
    for (var n = 0; n < 256; n++) {
      var c = n;
      for (var k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320 ^ (c >>> 1)) : (c >>> 1);
      t.push(c >>> 0);
    }
    return t;
  })();

  function crc32(b) {   // zlib's CRC-32
    var c = 0xFFFFFFFF;
    for (var i = 0; i < b.length; i++) c = CRC32_TABLE[(c ^ b[i]) & 0xFF] ^ (c >>> 8);
    return (c ^ 0xFFFFFFFF) >>> 0;
  }

  function frameError(message) { return CardError("bad-frame", message); }

  // RFC 9285 base45: 3 characters = 2 bytes, a last pair = 1 byte.
  function base45Decode(text) {
    var d = [], i;
    for (i = 0; i < text.length; i++) {
      var v = B45.indexOf(text.charAt(i));
      if (v < 0) throw frameError("This K2 data code has a character that is not part of one (letters must be capitals).");
      d.push(v);
    }
    var out = [];
    for (i = 0; i < d.length; i += 3) {
      var left = d.length - i;
      if (left >= 3) {
        var w = d[i] + 45 * d[i + 1] + 2025 * d[i + 2];
        if (w > 0xFFFF) throw frameError("This K2 data code is damaged (a character group is out of range).");
        out.push(w >> 8, w & 0xFF);
      } else if (left === 2) {
        var b = d[i] + 45 * d[i + 1];
        if (b > 0xFF) throw frameError("This K2 data code is damaged (a character group is out of range).");
        out.push(b);
      } else throw frameError("This K2 data code is cut short.");
    }
    return Uint8Array.from(out);
  }

  // One part's text -> {type, schema, packed, index, count, recLen, recCrc, payload}; tools/k2_qr.py parse_part.
  function parseFramePart(text) {
    if (text.slice(0, 3) !== "K2:") throw frameError("This is not a K2 data code (it does not start with K2:).");
    var colon = text.indexOf(":", 3);
    if (colon < 0) throw frameError("This K2 data code is cut short (no second colon).");
    var head = /^(.*?)(\d*)$/.exec(text.slice(3, colon)), tag = head[1], digits = head[2];
    if (!Object.prototype.hasOwnProperty.call(FRAME_TAGS, tag) || !digits || digits.length > 3) {
      throw frameError("This K2 data code has a record type this page does not know (" + text.slice(3, colon) + ").");
    }
    var f = base45Decode(text.slice(colon + 1));
    if (f.length < FRAME_HEADER + FRAME_CRC + 1) throw frameError("This K2 data code is too short.");
    if (f[0] !== 0x4B || f[1] !== 0x32) throw frameError("This is not a K2 data code (bad frame mark).");
    var n = f.length;
    if (((f[n - 4] | (f[n - 3] << 8) | (f[n - 2] << 16) | (f[n - 1] << 24)) >>> 0) !== crc32(f.subarray(0, n - 4))) {
      throw frameError("This K2 data code is damaged. Its check value does not match, from a bad scan or a changed character.");
    }
    var type = f[2], packed = (type & FRAME_PACKED) !== 0, count = f[5], index = f[4];
    var recLen = f[6] | (f[7] << 8), recCrc = (f[8] | (f[9] << 8) | (f[10] << 16) | (f[11] << 24)) >>> 0;
    type &= ~FRAME_PACKED;
    if (type !== FRAME_TAGS[tag] || f[3] !== parseInt(digits, 10)) throw frameError("The start of this K2 data code does not match what is inside it.");
    if (count < 1 || count > FRAME_MAX_PARTS || index >= count || recLen < 1 || recLen > FRAME_MAX_RECORD) {
      throw frameError("This K2 data code is damaged (its header is out of range).");
    }
    if (Math.ceil(recLen / FRAME_PART_PAYLOAD) !== count) throw frameError("This K2 data code is damaged (its part count does not fit its length).");
    var size = Math.ceil(recLen / count), want = index + 1 < count ? size : recLen - size * (count - 1);
    if (n - FRAME_HEADER - FRAME_CRC !== want) throw frameError("This K2 data code is damaged (its length does not fit its part number).");
    return {type: type, schema: f[3], packed: packed, index: index, count: count, recLen: recLen, recCrc: recCrc,
      payload: f.subarray(FRAME_HEADER, n - FRAME_CRC)};
  }

  // A part's text may have gained what a paste or a browser adds: blanks at its end (base45 never ends a text with a space,
  // its last character is at most 32, so they are padding), and an address bar turns each inner space into %20. The inner
  // spaces are digits and stay. When the line has %20, the plain reading goes first and the frame check value arbitrates.
  function parseFrameLine(line) {
    var bases = [line], first = null, out = null;
    if (line.indexOf("%20") >= 0) bases.push(line.replace(/%20/g, " "));
    bases.forEach(function (b) {
      if (out) return;
      try { out = parseFramePart(b.replace(/\s+$/, "")); } catch (e) { if (!first) first = e; }
    });
    if (out) return out;
    throw first;
  }

  function plural(n, one, many) { return n + " " + (n === 1 ? one : many); }

  // The text lines of one record (parts in any order, repeats allowed) -> {type, schema, packed, record}; assemble() in Python.
  function assembleFrames(lines) {
    var parts = [], first = null, have = {}, p, i;
    for (i = 0; i < lines.length; i++) {
      p = parseFrameLine(lines[i]);
      var key = [p.type, p.schema, p.packed, p.count, p.recLen, p.recCrc].join("/");
      if (first === null) first = {key: key, p: p};
      else if (key !== first.key) throw frameError("These lines are parts of different records. Paste the parts of one record only.");
      if (have[p.index]) {
        for (var k = 0; k < p.payload.length; k++) {
          if (p.payload[k] !== have[p.index][k]) throw frameError("Part " + (p.index + 1) + " appears twice with different data.");
        }
      }
      have[p.index] = p.payload;
    }
    p = first.p;
    var missing = [], got = [];
    for (i = 0; i < p.count; i++) (have[i] ? got : missing).push(i + 1);
    if (missing.length) {
      var e = CardError("incomplete", "This record has " + p.count + " parts and you gave " + plural(got.length, "part", "parts") + " (part " + got.join(", ") +
        "). Paste " + (missing.length === 1 ? "part " : "parts ") + missing.join(", ") + " too, one per line, or read it with tools/k2_qr.py.");
      e.parts = p.count;
      e.missing = missing;
      throw e;
    }
    var rec = new Uint8Array(p.recLen), at = 0;
    for (i = 0; i < p.count; i++) { rec.set(have[i], at); at += have[i].length; }
    if (crc32(rec) !== p.recCrc) throw frameError("The parts do not add up to one record (the record check value does not match).");
    return {type: p.type, schema: p.schema, packed: p.packed, record: rec};
  }

  // Text of one or more frames -> {version (the schema), letter (the tag), kind, record, frame: true}, the same shape as a
  // link's. The record is inflated when the frame says packed, and a schema 2 card or cable is expanded, as decode_texts() does.
  function splitFrames(text) {
    var lines = String(text).split(/\r\n|\r|\n/).map(function (l) { return l.replace(/^\s+/, ""); })
      .filter(function (l) { return l.replace(/\s+$/, "") !== ""; });
    var a = assembleFrames(lines), tag = "";
    Object.keys(FRAME_TAGS).forEach(function (t) { if (FRAME_TAGS[t] === a.type) tag = t; });
    if (!Object.prototype.hasOwnProperty.call(FRAME_KINDS, a.type)) {
      throw CardError("unsupported-kind", "This page does not show " + tag + " records (they are for the import tool). Read it with tools/k2_qr.py decode.");
    }
    var kind = FRAME_KINDS[a.type], expand = V2_EXPANDERS[kind], rec = a.record;
    if (a.schema !== 1 && !(a.schema === 2 && expand)) {
      throw CardError("bad-version", "This K2 data code is schema " + a.schema + " of the " + tag + " record; this page reads schema 1" +
        (expand ? " and 2" : "") + ". Update the K2 firmware or reload the page, or use tools/k2_qr.py.");
    }
    if (a.packed) rec = lz4Inflate(rec, FRAME_MAX_UNPACKED);
    if (a.schema === 2) rec = expand(rec);
    return {version: String(a.schema), letter: tag, kind: kind, record: rec, frame: true};
  }

  // ---- the card --------------------------------------------------------------------------------------------------------

  // A skipped unit whose protocol never answered is "not offered", not a failure (report_card.hpp silent_skip).
  var SILENT_SKIPS = { AFC: ["unsupported"], FCP: ["unsupported"], SCP: ["unsupported"], UFCS: ["no response", "no handshake"], VIVO: ["no response"],
                       QC2: ["no handshake"], QC3: ["no handshake"], "QC3+": ["no handshake"] };

  function groupWhy(group, detail, reason, skipped) {
    if (reason === "no QC3+ response") return "no QC3+";
    if (reason === "D+/D- open: flip or data cable") return "lines open";
    if (reason === "VID not OPPO/OnePlus/vivo") return "other vendor";
    if (reason === "no VBUS with OPPO cable") return "no VBUS";
    if (reason === "VBUS lost, no handshake") return "VBUS lost";
    if (detail) {
      if (group === "PD") {
        if (EPR_DETAILS[detail]) return EPR_DETAILS[detail];
        if (detail >= 128 && detail - 128 < PD_ERRS.length) return PD_ERRS[detail - 128];
        if (detail < SINK_RESULTS.length) return SINK_RESULTS[detail];
      } else if (detail < FC_FAILS.length) {
        if (FC_FAILS[detail] === "no answer" && (group === "VOOC" || group === "SVOOC" || group === "SVOOC65"))
          return "no answer to either wake, unloaded";   // report_card.cpp group_why
        if (skipped && (SILENT_SKIPS[group] || []).indexOf(FC_FAILS[detail]) >= 0) return "no reply";
        return FC_FAILS[detail];
      }
    }
    return reason;
  }

  // Passive OEM label, mirrors report_card::qc_label() (never a behaviour key): QC4+/QC5 (Qualcomm VID and a PPS range),
  // "Moto TurboPower" (Motorola/Lenovo VID and a PPS APDO above 5 A), "Samsung SFC 3.0" (PPS to 20 V at 3 A), "Samsung SFC 2.0"
  // (PPS to 15 V at 3 A, or 3.3-11 V at 4.05 A behind a 5 A cable).
  function qcLabel(vid, pdpW, ranges, cableMa) {
    var pps = ranges.filter(function (r) { return r.alg === "PPS (PD3.x)"; });
    if (!pps.length) return "";
    if (vid === QUALCOMM_VID) {
      return pdpW >= QC5_MIN_WATTS || ranges.some(function (r) { return r.alg === "EPR AVS"; }) ? "QC5" : "QC4+";
    }
    var ma = function (r) { return r.max_ma || 0; };
    if ((vid === MOTOROLA_VID || vid === LENOVO_VID) && pps.some(function (r) { return ma(r) > 5000; })) return "Moto TurboPower";
    if (vid !== SAMSUNG_VID) return "";   // a brand claim needs the brand's own VID
    if (pps.some(function (r) { return r.hi_mv >= 20000 && ma(r) >= 3000; })) return "Samsung SFC 3.0";
    if (pps.some(function (r) { return r.hi_mv >= 15000 && ma(r) >= 3000; }) ||
        (cableMa >= 5000 && pps.some(function (r) { return r.lo_mv > 0 && r.lo_mv <= 3300 && r.hi_mv >= 11000 && ma(r) >= 4050; }))) {
      return "Samsung SFC 2.0";
    }
    return "";
  }

  function putVerdictFields(e, maxMv, failMv, reason, detail, group) {   // e.verdict is set: a skip of a silent unit reads "no reply"
    if (maxMv) e.max_mv = maxMv;
    if (failMv) e.fail_mv = failMv;
    if (reason) e.reason = REASONS[reason];
    if (detail) {
      e.detail = detail;
      e.why = groupWhy(group, detail, REASONS[reason], e.verdict === "skip");
    }
  }

  // The card payload (144, 162, 178, 190, 196 or 198 bytes) -> the card object tools/report_card.py decode() returns (and the
  // firmware's JSON renderer writes: key "seq" of the cable only when it is not 0).
  function decodePayload(b) {
    if (b.length !== 144 && b.length !== 162 && b.length !== V5_PAYLOAD && b.length !== V6_PAYLOAD && b.length !== V7_PAYLOAD && b.length !== PAYLOAD) {
      throw CardError("bad-card", "The card is " + b.length + " bytes; a card is 144, 162, " + V5_PAYLOAD + ", " + V6_PAYLOAD + ", " + V7_PAYLOAD + " or " + PAYLOAD + ".");
    }
    var fmt = b[33];
    if (fmt > FORMAT) throw CardError("newer-card", "This card was made by a newer K2 than this page understands (format " + fmt + ").");
    if (b[28] >= HANDOVER.length || b[29] >= STATES.length || b[30] >= REASONS.length || b[31] > MAX_RANGES) {
      throw CardError("bad-card", "The card is damaged (a header field is out of range).");
    }
    var name = "";
    for (var i = 34; i < 54 && b[i] !== 0; i++) name += b[i] < 128 ? String.fromCharCode(b[i]) : "�";
    var groups = {};
    var g, q, e, v, detail, maxMv, failMv, reason, verdict;
    for (g = 0; g < GROUPS.length; g++) {
      q = 56 + 4 * g;
      verdict = b[q] >> 6;
      reason = b[q] & 0x3F;
      if (reason >= REASONS.length) throw CardError("bad-card", "The card is damaged (a reason is out of range).");
      if (verdict === 0) continue;
      if (fmt === 0) {
        detail = b[q + 1];
        maxMv = Math.floor((u(b, q + 2, 2) + 50) / 100) * 100;
        failMv = 0;
      } else {
        v = u(b, q + 1, 3);
        detail = (v >> 23 & 1) ? 128 + (v >> 18 & 0x1F) : v >> 18 & 0x1F;
        maxMv = (v & 0x1FF) * 100;
        failMv = (v >> 9 & 0x1FF) * 100;
      }
      e = {verdict: VERDICT[verdict]};
      if (g === 0 && fmt >= 3 && (b[55] >> 1)) e.max_ma = (b[55] >> 1) * 50;
      putVerdictFields(e, maxMv, failMv, reason, detail, GROUPS[g]);
      groups[GROUPS[g]] = e;
    }
    var ranges = [];
    for (i = 0; i < b[31]; i++) {
      q = 104 + 10 * i;
      if (b[q] >= ALGORITHMS.length) throw CardError("bad-card", "The card is damaged (a range type is out of range).");
      var lo = u(b, q + 2, 2);
      var r = {alg: ALGORITHMS[b[q]], lo_mv: (lo & 0x1FF) * 100, hi_mv: u(b, q + 4, 2) * 100,
        max_mv: u(b, q + 6, 2) * 100, fail_mv: u(b, q + 8, 2) * 100};
      // The APDO's list position (the AVS-after-PPS note, k2report.js): not enumerable, so the decoded card stays the Python tool's shape.
      Object.defineProperty(r, "pos", {value: b[q + 1]});
      if (fmt >= 3 && (lo >> 9)) r.max_ma = (lo >> 9) * 50;
      if (fmt >= 9 && b.length >= V9_PAYLOAD) {   // v9: the setpoint error per passed level, low to high
        var errs = [];
        for (var k = 0; k < 4; k++) {
          var e = b[V9_AT + 4 * i + k];
          if (e === 0x80) continue;
          errs.push(e > 127 ? e - 256 : e);
        }
        if (errs.length) r.err_mv = errs;
      }
      if (fmt >= 10 && b.length >= V10_PAYLOAD) {   // v10: the deep sweep of this APDO (all-zero block = none)
        var q10 = V10_AT + 9 * i;
        var v10 = 0;
        for (var k = 0; k < 6; k++) v10 |= b[q10 + 3 + k] << (8 * k);
        if ((v10 >> 9 & 0x1FF) !== 0) {   // peak_dv: the block is present
          var sw = {min_mv: b[q10] > 127 ? b[q10] - 256 : b[q10], max_mv: b[q10 + 1] > 127 ? b[q10 + 1] - 256 : b[q10 + 1],
            worst_mv: b[q10 + 2] > 127 ? b[q10 + 2] - 256 : b[q10 + 2],
            worst_at_mv: (v10 & 0x1FF) * 100, peak_mv: (v10 >> 9 & 0x1FF) * 100, peak_at_mv: (v10 >> 18 & 0x1FF) * 100};
          if (v10 >> 27 & 0x1FF) { sw.fold_mv = (v10 >> 27 & 0x1FF) * 100; sw.fold_from_mv = (v10 >> 36 & 0x1FF) * 100; }
          r.sweep = sw;
        }
      }
      ranges.push(r);
    }
    var eprLevels = {};
    if (fmt >= 4) {
      for (i = 0; i < EPR_LEVELS.length; i++) {
        q = 144 + 6 * i;
        if (u(b, q, 2) === 0) continue;   // no EPR at this level
        verdict = b[q + 2] >> 6;
        reason = b[q + 2] & 0x3F;
        if (reason >= REASONS.length) throw CardError("bad-card", "The card is damaged (an EPR reason is out of range).");
        v = u(b, q + 3, 3);
        detail = (v >> 23 & 1) ? 128 + (v >> 18 & 0x1F) : v >> 18 & 0x1F;
        e = {verdict: VERDICT[verdict]};
        putVerdictFields(e, (v & 0x1FF) * 100, (v >> 9 & 0x1FF) * 100, reason, detail, "PD");
        eprLevels[EPR_LEVELS[i]] = e;
      }
    }
    var card = {no: u(b, 8, 2), name: name, fp: hex8(u(b, 0, 4)), vid: u(b, 4, 2), pid: u(b, 6, 2)};
    if (BRANDS[card.vid]) card.brand = BRANDS[card.vid];
    if (fmt >= 2) {
      if (b[54]) card.pdp_w = b[54];
      if ((b[55] & 1) && name) card.name_auto = true;
    }
    var label = qcLabel(card.vid, card.pdp_w || 0, ranges, fmt >= 5 && b.length >= V5_PAYLOAD ? u(b, 172, 2) : 0);   // the cable's max_ma
    if (label) card.qc = label;
    card.runs = u(b, 10, 2);
    card.boots = u(b, 12, 4);
    card.uptime_s = u(b, 16, 4);
    if (fmt >= 7 && b.length >= V7_PAYLOAD && b[REPEAT_AT] > 1) {   // identical repeats of the stored run (keys only when there were any)
      card.times = b[REPEAT_AT];
      card.last_boots = u(b, REPEAT_AT + 1, 2);
      card.last_uptime_s = u(b, REPEAT_AT + 3, 3);
    }
    if (fmt >= 8 && b.length >= V8_PAYLOAD && b[V8_AT]) card.rebalanced = b[V8_AT];   // v8: the source re-balanced mid-run this often
    if (fmt >= 8 && b.length >= V8_PAYLOAD && (b[V8_AT + 1] === 1 || b[V8_AT + 1] === 2))   // the run's level (v8 spare byte, 0 = Medium)
      card.level = b[V8_AT + 1] === 1 ? "Light" : "Deep";
    card.fw = hex8(u(b, 20, 4));
    card.state = STATES[b[29]];
    card.reason = REASONS[b[30]];
    card.pdos = b[27];
    card.spec_rev = b[26];
    card.handover = HANDOVER[b[28]];
    card.handover_ms = u(b, 24, 2) * 100;
    card.groups = groups;
    card.ranges = ranges;
    if (fmt >= 4) card.epr_levels = eprLevels;
    if (fmt >= 5 && b.length >= V5_PAYLOAD) {
      q = 162;
      var cable = {};
      var seq = u(b, q, 4);
      if (seq) cable.seq = seq;
      cable.vid = u(b, q + 4, 2);
      cable.pid = u(b, q + 6, 2);
      cable.max_mv = u(b, q + 8, 2);
      cable.max_ma = u(b, q + 10, 2);
      cable.kind = b[q + 12];
      cable.observed = b[q + 13] & 1;
      cable.spoofed = (b[q + 13] >> 1) & 1;
      if (b[q + 13] & 4) cable.self_powered = 1;
      var gd = (b[q + 13] >> 3) & 7;
      if (gd >= 1 && gd <= 5) cable.guard = GUARDS[gd - 1];
      if (b[q + 13] & 0x40) cable.guard_bypassed = 1;
      card.cable = cable;
      if (b[q + 15] & 1) card.oppo_svid = 1;   // src_flags: the source listed OPPO's SVID (key only then, as in the firmware's JSON)
      if (b[q + 15] >> 1) card.scp_ma = (b[q + 15] >> 1) * 50;   // bits 1..7: the adapter's SCP current limit, 50 mA units (key only when read)
    }
    if (fmt >= 6 && b.length >= V6_PAYLOAD) {   // the UFCS modes; older cards have none (their UFCS amps are unknown: volts only)
      var modes = [];
      for (i = 0; i < MAX_UFCS; i++) {
        v = u(b, UFCS_AT + 3 * i, 3);
        if ((v >> 8 & 0x1FF) === 0) break;   // an unused slot ends the list
        var m = {lo_mv: (v & 0xFF) * 100, hi_mv: (v >> 8 & 0x1FF) * 100};
        if (v >> 17) m.max_ma = (v >> 17) * 50;
        modes.push(m);
      }
      if (modes.length) card.ufcs = modes;
    }
    return card;
  }

  function hex8(n) {
    var s = (n >>> 0).toString(16).toUpperCase();
    return "00000000".slice(s.length) + s;
  }

  // The record the K2 stores (and the link carries): 0xA6, type, payload length, 0, payload, CRC-16 -> the card. A record that
  // has a `deep` property (a v2 link's Deep block, see expandCardV2) gives card.deep.
  function decodeRecord(rec) {
    if (rec.length < 6 || rec[0] !== RECORD_MAGIC) throw CardError("bad-record", "This is not a K2 report card.");
    var ln = rec[2];
    if (rec.length !== 4 + ln + 2) throw CardError("bad-record", "The card is the wrong length; the link may be cut short.");
    var crc = rec[rec.length - 2] | (rec[rec.length - 1] << 8);
    var ok = crc16(rec, rec.length - 2) === crc;
    if (!ok && ln >= 34 && rec[4 + 33] === FORMAT) {   // a link an older K2 (format 10 or 11) packed carries the CRC of its own record
      var old = Uint8Array.from(rec.subarray(0, rec.length - 2));
      for (var fmt = 10; fmt < FORMAT && !ok; fmt++) {
        old[4 + 33] = fmt;
        ok = crc16(old, old.length) === crc;
      }
    }
    if (!ok) throw CardError("bad-crc", "The card's check value does not match. The link was changed or cut.");
    var card = decodePayload(rec.subarray(4, 4 + ln));
    if (rec.deep) {   // a Deep run's block rode beside the record (expandCardV2); one this page cannot read leaves the card as the record says
      try { card.deep = D.decode(rec.deep, card.ranges, REASONS); } catch (e) { card.deep_error = e.message; }
    }
    return card;
  }

  // The kind letters of a link: lowercase = the record as built, uppercase (and the card's "z") = the LZ4 block of it.
  // "t" is a plain ASCII text record (version "1" only, never packed), the QR scan test's code.
  var KIND_LETTERS = {c: "card", z: "card", e: "emarker", E: "emarker", p: "pdcaps", P: "pdcaps",
    i: "identity", I: "identity", b: "boot", B: "boot", s: "pdspec", S: "pdspec", t: "text"};
  var PACKED_LETTERS = "zEPIBS";
  var LINK_VERSION_V2 = "2";

  // What the page is given: the address with "#...", the fragment, or just "1z.xxx". Returns {version, letter, kind, record}:
  // the record bytes of whatever the link carries, at the version "1" shape (a version "2" record expanded, a packed letter
  // inflated); records.js decodes the kinds that are not a card.
  function splitLink(text) {
    var raw = String(text == null ? "" : text);
    if (/^\s*K2:/.test(raw)) return splitFrames(raw);   // a K2 data frame as scanned (or several parts, one per line)
    var s = raw.trim();
    var at = s.indexOf("#");
    if (at >= 0) {
      s = s.slice(at + 1);
      var rest = raw.slice(raw.indexOf("#") + 1);
      if (/^K2:/.test(rest)) return splitFrames(rest);   // a data frame in the fragment: the page address with #K2:... or the fragment alone
    } else if (/^https?:\/\//i.test(s)) s = "";   // an address with no "#": the code part never arrived
    if (s === "") throw CardError("missing", "There is nothing to show in this address.");
    var m = /^(\d)([a-zA-Z])\.([^\s]*)$/.exec(s);
    if (!m && PART_RE.test(s)) {
      var p = splitPart(s);
      throw CardError("part-missing", "This is part " + p.index + " of " + p.count + " of a K2 result. Scan the other code on the K2 too.");
    }
    if (!m) throw CardError("bad-link", "This is not a K2 results link.");
    if (m[1] !== LINK_VERSION && m[1] !== LINK_VERSION_V2) {
      throw CardError("bad-version", "This link is version " + m[1] + "; this page reads versions " + LINK_VERSION + " and " +
        LINK_VERSION_V2 + ". Update the K2 firmware or reload the page.");
    }
    if (!Object.prototype.hasOwnProperty.call(KIND_LETTERS, m[2])) {
      throw CardError("bad-link", "This link has a form (" + m[2] + ") this page does not know. Reload the page, or update it.");
    }
    var bytes = base64urlDecode(m[3]);
    if (m[1] === LINK_VERSION_V2) {
      var expand = V2_EXPANDERS[KIND_LETTERS[m[2]]];
      if (!expand) {
        throw CardError("bad-version", "A version " + LINK_VERSION_V2 + " link exists only for the card and the cable. This link has another form (" +
          m[2] + ").");
      }
      bytes = expand(bytes);
    } else if (PACKED_LETTERS.indexOf(m[2]) >= 0) bytes = lz4Inflate(bytes);
    return {version: m[1], letter: m[2], kind: KIND_LETTERS[m[2]], record: bytes};
  }

  // ---- the two-part link ---------------------------------------------------------------------------------------------

  // A record past one code goes out as parts (docs/features/QR_SHARE.md "Two-part link"): "<version><kind><i><n>.<base64url>", the bytes
  // being the record's CRC-32 (u32, little endian: the run's id) and the part's slice; i = 1..n. The twin of tools/k2_qr.py
  // split_part() / join_parts().
  var PART_RE = /^(\d)([a-zA-Z])([1-9])([2-9])\.([A-Za-z0-9_\-]*)$/;

  function base64urlEncode(b) {
    var s = "";
    for (var i = 0; i < b.length; i += 3) {
      var left = b.length - i, v = b[i] << 16 | (left > 1 ? b[i + 1] << 8 : 0) | (left > 2 ? b[i + 2] : 0);
      s += B64.charAt(v >> 18 & 63) + B64.charAt(v >> 12 & 63) + (left > 1 ? B64.charAt(v >> 6 & 63) : "") + (left > 2 ? B64.charAt(v & 63) : "");
    }
    return s;
  }

  // A part link (the address, the fragment or the bare text) -> {version, letter, kind, index (1 based), count, id (hex), key, slice};
  // null when it is not a part link (a one-code link, a K2 data frame, anything else).
  function splitPart(text) {
    var s = String(text == null ? "" : text).trim(), at = s.indexOf("#");
    if (at >= 0) s = s.slice(at + 1);
    var m = PART_RE.exec(s);
    if (!m) return null;
    var index = Number(m[3]), count = Number(m[4]);
    if (index > count) throw CardError("bad-link", "This code says it is part " + index + " of " + count + ".");
    if (!Object.prototype.hasOwnProperty.call(KIND_LETTERS, m[2])) {
      throw CardError("bad-link", "This link has a form (" + m[2] + ") this page does not know. Reload the page, or update it.");
    }
    var b = base64urlDecode(m[5]);
    if (b.length <= 4) throw CardError("bad-record", "This part carries no record.");
    var id = ((b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24) >>> 0).toString(16);
    while (id.length < 8) id = "0" + id;
    return {version: m[1], letter: m[2], kind: KIND_LETTERS[m[2]], index: index, count: count, id: id,
            key: m[1] + m[2] + count + "-" + id, slice: b.subarray(4)};
  }

  // The parts of one record (splitPart() results, any order) -> the one-code text of the whole record ("1s.<base64url>"), which
  // splitLink() and K2Records.read() take like any link. Refuses parts of two runs, a part twice, a missing part, and a join
  // whose CRC-32 is not the id (a damaged set).
  function joinParts(parts) {
    if (!parts || !parts.length) throw CardError("part-missing", "There are no parts.");
    var p0 = parts[0], seen = {}, n = 0, i;
    for (i = 0; i < parts.length; i++) {
      if (parts[i].key !== p0.key) throw CardError("part-mixed", "These codes are parts of two different runs. Scan both codes of one run.");
      if (seen[parts[i].index]) throw CardError("part-twice", "Part " + parts[i].index + " is here twice.");
      seen[parts[i].index] = parts[i];
      n += parts[i].slice.length;
    }
    var missing = [];
    for (i = 1; i <= p0.count; i++) if (!seen[i]) missing.push(i);
    if (missing.length) {
      var e = CardError("part-missing", "Part " + missing.join(" and ") + " of " + p0.count + " is missing. Scan the other code on the K2.");
      e.missing = missing;
      throw e;
    }
    var rec = new Uint8Array(n), at = 0;
    for (i = 1; i <= p0.count; i++) { rec.set(seen[i].slice, at); at += seen[i].slice.length; }
    var crc = (crc32(rec) >>> 0).toString(16);
    while (crc.length < 8) crc = "0" + crc;
    if (crc !== p0.id) throw CardError("part-mixed", "The parts do not add up to one record (its check value does not match). Scan both codes of one run again.");
    return p0.version + p0.letter + "." + base64urlEncode(rec);
  }

  // A report card's link: {version, kind, card}. Another kind's link is refused here (the page reads it through records.js).
  function parseLink(text) {
    var l = splitLink(text);
    if (l.kind !== "card") throw CardError("not-a-card", "This link is not a charger test card.");
    return {version: l.version, kind: l.letter, card: decodeRecord(l.record)};
  }

  // ---- the view model --------------------------------------------------------------------------------------------------

  var GLYPH = {pass: "✓", partial: "~", fail: "✕", skip: "–"};
  var TONE_WORD = {pass: "achieved", partial: "partly", fail: "failed", skip: "not offered"};

  // A Light run (card.level) measured 5 V only and requested nothing else (include/k2/chargertest/card_tone.hpp). What the PD family
  // advertises reads green ("we have it": the PD group, a range it only listed, an EPR level it listed) and says "advertised"; a
  // legacy group that answered at 5 V is green too and says "detected" (user 2026-12-23). Medium and Deep cards keep their words.
  // kind: "range" (r = the range), "pd", "epr", "group" (a legacy protocol).
  function lightTone(card, tone, kind, r) {
    return card.level === "Light" && kind === "range" && !r.fail_mv && !r.max_mv ? "pass" : tone;
  }
  function lightDetected(card, tone, kind) { return !!card && card.level === "Light" && kind === "group" && tone === "pass"; }
  // An EPR level a Light run only listed: a skip whose reason is "advertised".
  function lightListed(card, e) { return card.level === "Light" && e.verdict === "skip" && e.reason === "advertised"; }
  // A Light card's advertised item says so in its status; Medium and Deep keep their words.
  function lighten(card, b) {
    var t = lightTone(card, b.tone, b.kind, b.range);
    if (card.level === "Light" && t === "pass" && b.kind !== "group") {
      b.advertised = true;
      b.tone = "pass";
      if (b.kind === "range") b.status = "advertised";
      else if (b.kind === "pd") b.status = b.status.replace(/^levels /, "advertised ");
    } else if (lightDetected(card, t, b.kind) && !b.claimed) {
      b.detected = true;
    }
    delete b.range;
    return b;
  }

  function volts(mv) {   // 19400 -> "19.4V", 5000 -> "5V", 3300 -> "3.3V"
    var dv = Math.round(mv / 100);
    return (dv % 10 ? (dv / 10).toFixed(1) : String(dv / 10)) + "V";
  }
  function volts2(mv) { return volts(mv).slice(0, -1); }   // without the unit, for ranges: "5-19.4V"
  function amps(ma) { return ma % 1000 ? (ma / 1000).toFixed(2).replace(/0$/, "") + "A" : ma / 1000 + "A"; }
  function span(lo, hi) { return volts2(lo) + "-" + volts(hi); }

  var GROUP_NAMES = {PD: "PD", QC2: "QC 2.0", QC3: "QC 3.0", "QC3+": "QC 3+", AFC: "AFC", FCP: "FCP", SCP: "SCP",
    VOOC: "VOOC", SVOOC: "VOOC", SVOOC65: "VOOC", UFCS: "UFCS", VIVO: "VIVO"};   // the VOOC family: one word, never a version

  // ---- OEM levels by their watts (include/k2/chargertest/oem_watts.hpp, tools/oem_watts.py, tools/web/ctgrid.js; golden:
  // tests/fixtures/oem_watts.txt). The K2 draws no current in a charger test: a level's watts are only ever claimed. The VOOC family's
  // three groups (VOOC, SVOOC, SVOOC65) share one detection, so the page shows them as one "VOOC" group plus its levels; the Deep
  // block's SVOOC ceiling claims each level or leaves it not reached / not tested.
  var OEM_LEVELS = [{word: "VOOC", mv: 5000, ma: 4000, w: 20, ceiling: false}, {word: "SVOOC", mv: 10000, ma: 5000, w: 50, ceiling: true},
    {word: "SVOOC", mv: 10000, ma: 6500, w: 65, ceiling: true}, {word: "SVOOC", mv: 10000, ma: 10000, w: 100, ceiling: true},
    {word: "SVOOC", mv: 11000, ma: 11000, w: 120, ceiling: true}];
  var VOOC_GROUPS = ["VOOC", "SVOOC", "SVOOC65"];
  var RAN_ITS_COURSE = {judged: 1, stopped: 1, cap: 1, "time cap": 1};
  function oemWatts(mw) {
    if (!mw) return "";
    var dw = Math.floor((mw + 50) / 100);
    if (dw >= 1000) return Math.floor((mw + 500) / 1000) + "W";
    return Math.floor(dw / 10) + (dw % 10 ? "." + (dw % 10) : "") + "W";
  }
  function oemLabel(word, mw) { var w = oemWatts(mw); return w ? word + " " + w : word; }
  function oemClaim(level, sv) {
    if (!level.ceiling) return "not tested";
    var word = sv ? (sv.word !== undefined ? sv.word : Math.floor((sv.ceiling_ma || 0) / 100)) : 0, vmax = (sv && sv.vmax_mv) || 0;
    if (word && vmax && Math.floor((vmax * Math.min(word, 0x1FF) * 100 + 500000) / 1000000) >= level.w) return "claimed";
    return sv && RAN_ITS_COURSE[sv.end] ? "not reached" : "not tested";
  }
  function voocLevels(sv) { return OEM_LEVELS.map(function (l) { return {label: oemLabel(l.word, l.w * 1000), state: oemClaim(l, sv)}; }); }
  // The family's one group: the first that passed, else the first that failed, else the first the card holds (null: none).
  function voocGroup(card) {
    var have = VOOC_GROUPS.filter(function (n) { return card.groups[n]; }).map(function (n) { return card.groups[n]; });
    return have.filter(function (g) { return g.verdict === "pass"; })[0] || have.filter(function (g) { return g.verdict === "fail"; })[0] || have[0] || null;
  }
  var CLAIM_TONE = {claimed: "pass", "not reached": "", "not tested": "skip"};
  var RANGE_NAMES = {"PPS (PD3.x)": "PPS", "PD3.2+ SPR AVS": "AVS", "EPR AVS": "EPR AVS", "Scp": "SCP"};

  function rangeName(alg) { return RANGE_NAMES[alg] || alg; }

  // One range's tone, the Results grid's table (result_layout::roll_up; include/k2/chargertest/card_tone.hpp range()). The card
  // keeps no per-step verdicts, so the tally is rebuilt from the row: a failure with something reached is amber (capped or
  // stopped), a failure with nothing reached is red, no failure with the top reached (within the 5 % VBUS tolerance: a 20 V step
  // that measured 19.4 V passed) is green, no failure but the top never exercised is amber, nothing measured is grey.
  // A voltage fold on a range that failed nothing is a caution: amber, neither pass nor fail (card_tone.hpp folded()). So is a sweep
  // that tracked worse than 100 mV without a fold (deviates(): the device's chip is amber on a passing sweep, never red).
  function rangeVerdict(r, capped) {
    if (r.fail_mv) return r.max_mv ? "partial" : "fail";
    if (!r.max_mv) return "skip";
    if (foldText(r.sweep) || deviates(r.sweep)) return "partial";
    var maxDv = Math.round(r.max_mv / 100), hiDv = Math.round(r.hi_mv / 100);
    return maxDv + Math.floor(hiDv / 20) < hiDv ? "partial" : "pass";
  }

  // A legacy protocol that never answered (nothing passed) is "not offered": grey, never red.
  function groupTone(name, g) {
    if (g.verdict === "pass") return "pass";
    if (g.verdict !== "fail") return "skip";
    if (g.max_mv) return "partial";
    return name === "PD" ? "fail" : "skip";
  }

  // The sweep's worst error (stored clamped to +/-127 mV) passes the 100 mV pass window and nothing folded (card_tone.hpp deviates()).
  function deviates(sw) { return !!sw && !sw.fold_mv && Math.abs(sw.worst_mv) > 100; }

  // The caution note, the same words as ctsweep::format_fold, tools/report_card.py fold_text and the device's card sheet:
  // "folds to 19.4V above 19.9V" (the level it fell to, and the last setpoint that still tracked, one 100 mV step under the
  // first folded one). Empty when the sweep found no fold.
  function foldText(sw) {
    if (!sw || !sw.fold_mv) return "";
    return "folds to " + volts(sw.fold_mv) + " above " + volts(Math.max(sw.fold_from_mv - 100, 0));
  }

  function sweepText(sw, noFold) {   // mirrors tools/report_card.py sweep_text / ctsweep::format_summary
    if (!sw || !sw.peak_mv) return "no points";
    var t = "sweep peak " + volts(sw.peak_mv) + " at " + volts(sw.peak_at_mv);
    if (sw.fold_mv && !noFold) t += ", folds back to " + volts(sw.fold_mv) + " from " + volts(sw.fold_from_mv);
    return t;
  }

  function rangeBadge(r, capped) {
    var tone = rangeVerdict(r, capped), name = rangeName(r.alg), label, status;
    var amp = r.max_ma ? " " + amps(r.max_ma) : "";
    var caution = !r.fail_mv && !!foldText(r.sweep);   // a fold on a range that failed nothing: a caution
    var off = !r.fail_mv && deviates(r.sweep);   // a tracking deviation on a range that failed nothing: the other caution
    if (r.sweep) status = caution ? foldText(r.sweep) + ", " + sweepText(r.sweep, true) : off ? "off >100mV, " + sweepText(r.sweep) : sweepText(r.sweep);   // the deep sweep's summary overrides the range status
    if (r.sweep) {
      label = name + " sweep " + span(r.lo_mv, r.hi_mv);
    } else if (tone === "pass") {
      label = name + " " + span(r.lo_mv, r.hi_mv);
      status = (r.max_mv < r.hi_mv ? "up to " + volts(r.max_mv) : "whole range") + (amp ? ", up to" + amp : "");
    } else if (tone === "partial" && r.fail_mv) {
      label = name + " " + span(r.lo_mv, r.max_mv);
      status = capped ? "capped (" + volts(r.hi_mv) + " offered)" : "fails at " + volts(r.fail_mv) + " (" + volts(r.hi_mv) + " offered)";
    } else if (tone === "partial") {
      label = name + " " + span(r.lo_mv, r.max_mv);
      status = "stopped (" + volts(r.hi_mv) + " offered)";
    } else if (tone === "fail") {
      label = name + " " + span(r.lo_mv, r.hi_mv);
      status = "fails at " + volts(r.fail_mv) + ", none reached";
    } else {
      label = name + " " + span(r.lo_mv, r.hi_mv);
      status = "not run";
    }
    return {id: "range:" + r.alg + ":" + r.lo_mv + "-" + r.hi_mv, kind: "range", tone: tone, label: label, status: status, range: r};
  }

  // The fixed PDOs are fine when the group failed only through a range (the failing target is recorded as 0 and something
  // was reached): the PD group covers fixed levels and ranges together.
  function fixedPdOk(g, ranges) {
    if (g.verdict === "pass") return true;
    return g.verdict === "fail" && !g.fail_mv && !!g.max_mv && ranges.some(function (r) { return !!r.fail_mv; });
  }

  function pdBadge(card) {
    var g = card.groups.PD;
    if (!g) return {id: "pd", kind: "pd", tone: "skip", label: "PD", status: "not run"};
    var name = card.pdp_w ? "PD " + card.pdp_w + "W" : g.max_mv ? "PD " + volts(g.max_mv) : "PD";
    var cur = g.max_ma ? " " + amps(g.max_ma) : "";
    if (g.verdict === "pass") {
      return {id: "pd", kind: "pd", tone: "pass", label: name, status: g.max_mv ? "levels up to " + volts(g.max_mv) + cur : "all levels"};
    }
    // failed only through a range: the group's max is the range's, so it says nothing about the fixed levels
    if (fixedPdOk(g, card.ranges)) return {id: "pd", kind: "pd", tone: "pass", label: name, status: "fixed levels passed"};
    if (g.verdict === "fail") {
      var why = g.why || g.reason;
      if (g.max_mv) return {id: "pd", kind: "pd", tone: "partial", label: name, status: "fails at " + volts(g.fail_mv) + (why ? ": " + why : "")};
      return {id: "pd", kind: "pd", tone: "fail", label: "PD", status: why || "failed"};
    }
    if (g.verdict === "skip") return {id: "pd", kind: "pd", tone: "skip", label: "PD", status: g.why || g.reason || "skipped"};
    return {id: "pd", kind: "pd", tone: "skip", label: "PD", status: "not run"};
  }

  function eprBadge(card) {
    var lv = card.epr_levels;
    if (!lv) return null;   // formats before 4 did not store EPR
    var names = EPR_LEVELS.filter(function (n) { return lv[n]; });
    if (!names.length) return {id: "epr", kind: "epr", tone: "skip", label: "EPR", status: "none offered"};
    var passed = names.filter(function (n) { return lv[n].verdict === "pass"; });
    var failed = names.filter(function (n) { return lv[n].verdict === "fail"; });
    if (passed.length) {
      var top = passed[passed.length - 1];
      var bad = failed.length ? failed[0] : "";
      return {id: "epr", kind: "epr", tone: bad ? "partial" : "pass", label: "EPR " + top,
        status: bad ? bad + " fails" : "up to " + top};
    }
    if (failed.length) return {id: "epr", kind: "epr", tone: "fail", label: "EPR", status: failed[0] + " fails: " + (lv[failed[0]].why || lv[failed[0]].reason || "failed")};
    var listed = names.filter(function (n) { return lightListed(card, lv[n]); });
    if (listed.length) {   // a Light run: the source advertises EPR, nothing was requested
      var high = listed[listed.length - 1];
      return {id: "epr", kind: "epr", tone: "pass", label: "EPR " + high, status: "advertised up to " + high};
    }
    var first = lv[names[0]];
    return {id: "epr", kind: "epr", tone: "skip", label: "EPR", status: first.why || first.reason || "skipped"};
  }

  // One UFCS mode as the K2 shows it: the voltage span and the current the source advertises for it, "5-20V 3A". Cards before
  // format 6 carry no modes (their current is unknown: volts only), and a mode with no current read is the span alone.
  function ufcsModeText(m) { return span(m.lo_mv, m.hi_mv) + (m.max_ma ? " " + amps(m.max_ma) : ""); }

  function groupBadge(name, g, card) {
    var label = GROUP_NAMES[name] || name;
    var okDetail = g.detail === 14 || g.detail === 15;   // "handshake ok" / "detected": a pass with no voltage
    var vooc = VOOC_GROUPS.indexOf(name) >= 0;   // no voltage asked (detection only): never a "5V" level
    var why = g.why || g.reason;
    var modes = name === "UFCS" && card && card.ufcs ? card.ufcs.map(ufcsModeText).join(", ") : "";
    if (g.verdict === "pass") {
      return {id: "grp:" + name, kind: "group", tone: "pass", label: label + (g.max_mv && !okDetail && !vooc ? " " + volts(g.max_mv) : ""),
        status: okDetail ? why || "handshake ok" : g.max_mv && !vooc ? "up to " + volts(g.max_mv) + (modes ? " (" + modes + ")" : "") : "passed"};
    }
    if (g.verdict === "fail") {
      if (g.max_mv) return {id: "grp:" + name, kind: "group", tone: "partial", label: vooc ? label : label + " " + volts(g.max_mv),
        status: (g.fail_mv && !vooc ? "fails at " + volts(g.fail_mv) : why || "stopped") + (modes ? " (" + modes + ")" : "")};
      // never answered: not offered (grey, with the reason), the Results grid's "No reply" row
      return {id: "grp:" + name, kind: "group", tone: "skip", label: label, status: why || "not offered"};
    }
    return {id: "grp:" + name, kind: "group", tone: "skip", label: label,
      status: g.reason === "not advertised" || !why ? "not offered" : why};
  }

  // The badges: PD, EPR, each PPS / AVS range, each other protocol the run tried; achieved first, grey last.
  function badges(card) {
    var out = [];
    var capped = !!card.groups.PD && card.groups.PD.reason === CAPPED;
    out.push(pdBadge(card));
    var epr = eprBadge(card);
    if (epr) out.push(epr);
    card.ranges.forEach(function (r) { out.push(rangeBadge(r, capped)); });
    GROUPS.slice(1).forEach(function (n) {
      if (!card.groups[n]) return;
      if (VOOC_GROUPS.indexOf(n) < 0) { out.push(groupBadge(n, card.groups[n], card)); return; }
      if (n !== VOOC_GROUPS.filter(function (x) { return card.groups[x]; })[0]) return;   // the family once
      var vg = voocGroup(card);
      out.push(groupBadge("VOOC", vg, card));
      if (vg.verdict === "pass")   // each level the Deep ceiling claimed, as the K2's Results; the word says no current was drawn
        voocLevels(card.deep && card.deep.svooc).forEach(function (l) {
          if (l.state === "claimed") out.push({id: "lvl:" + l.label, kind: "group", tone: "pass", label: l.label, status: "claimed, no load", claimed: true});
        });
    });
    out.forEach(function (b) { lighten(card, b); });
    var rank = {pass: 0, partial: 1, fail: 2, skip: 3};
    out.forEach(function (b, i) {
      b.order = i; b.glyph = GLYPH[b.tone];
      b.word = b.advertised ? "advertised" : b.claimed ? "claimed" : b.detected ? "detected" : TONE_WORD[b.tone];
      delete b.advertised; delete b.claimed; delete b.detected;
    });
    out.sort(function (a, b) { return rank[a.tone] - rank[b.tone] || a.order - b.order; });
    return out;
  }

  function pdRevision(n) { return n === 2 ? "PD 3.x" : n === 1 ? "PD 2.0" : ""; }

  // The card's name as the K2 shows it (ui_cards.cpp cards_title_text, tools/report_card.py title): a typed name as typed; else the
  // auto name (an old "VID xxxx" one is rebuilt), or the VID's vendor (the table's capitals) or "VVVV:PPPP", then the PDP; "Charger"
  // with neither; then " N" and the card number ("ANKER 100W N3").
  function title(card) {
    var name = card.name || "";
    if (name && !card.name_auto) return name;
    var base = "";
    if (name && name.indexOf("VID ") !== 0) base = name;
    else {
      var vid = card.vid || 0, brand = "brand" in card ? card.brand : BRANDS[vid];
      if (vid !== 0 && vid !== 0xFFFF) base = brand || hex4(vid) + ":" + hex4(card.pid || 0);
      if (card.pdp_w) base = base ? base + " " + card.pdp_w + "W" : card.pdp_w + "W";
    }
    return (base || "Charger") + " N" + (card.no || 0);
  }
  function hex4(n) { var s = n.toString(16).toUpperCase(); return "0000".slice(s.length) + s; }

  function duration(s) {
    if (s >= 3600) return Math.floor(s / 3600) + "h " + Math.floor(s % 3600 / 60) + "m";
    if (s >= 60) return Math.floor(s / 60) + "m " + s % 60 + "s";
    return s + "s";
  }

  function header(card) {
    var facts = [];
    var rev = pdRevision(card.spec_rev);
    if (rev) facts.push(rev);
    if (card.pdp_w) facts.push(card.pdp_w + "W");
    if (card.brand) facts.push(card.brand);
    if (card.qc) facts.push(card.qc);
    return {title: title(card), auto_name: !!card.name_auto, facts: facts, fingerprint: card.fp, no: card.no,
      boot: card.boots, run: card.runs, uptime: duration(card.uptime_s),
      ident: "Card #" + card.no + " · run " + card.runs + " · boot " + card.boots + " · up " + duration(card.uptime_s) +
        (card.times > 1 ? " · same result x" + card.times : "") +
        (card.rebalanced ? " · source rebalanced x" + card.rebalanced : "") + (card.level ? " · " + card.level + " run" : "") +
        " · fingerprint " + card.fp};
  }

  function row(label, value, tone) { return {label: label, value: value, tone: tone || ""}; }

  function groupRows(name, g, detailRow, extra, card) {
    var kind = name === "PD" ? "pd" : "group";
    var tone = card ? lightTone(card, groupTone(name, g), kind) : groupTone(name, g);
    var rows = [row("Result", card && card.level === "Light" && kind === "pd" && tone === "pass" ? "advertised" :
                               lightDetected(card, tone, kind) ? "detected" : TONE_WORD[tone], tone)];
    var okDetail = g.detail === 14 || g.detail === 15;
    if (okDetail) rows.push(row("Max reached", g.why || "handshake ok"));
    else rows.push(row("Max reached", g.max_mv ? volts(g.max_mv) : "none"));
    if (g.fail_mv && tone !== "skip") rows.push(row("Failed at", volts(g.fail_mv), "fail"));
    if (g.max_ma) rows.push(row("Max current", amps(g.max_ma)));
    if (g.why && !okDetail && g.verdict !== "pass") rows.push(row("Why", g.why, tone === "skip" ? "" : "partial"));
    if (g.reason && g.reason !== g.why && g.reason !== "no QC3+ response") rows.push(row("Reason", g.reason));
    if (extra) extra.forEach(function (x) { rows.push(x); });   // e.g. the UFCS modes
    if (detailRow && g.detail) rows.push(row("Detail code", String(g.detail)));
    return rows;
  }

  // ---- the Deep block: the PD spec summary, the SVOOC ceiling and the sweep error graphs (deep.js) --------------------------------

  var ERR_OK_MV = 100, ERR_CAUTION_MV = 300;   // sweep.hpp kErrOkMv / kErrCautionMv: the Running view's green and amber limits
  var SVOOC_TONE = {judged: "pass", refused: "skip", "no adapter": "skip", none: "skip", aborted: "partial"};

  function signed(mv) { return (mv > 0 ? "+" : "") + mv + " mV"; }

  var RANGE_TONE = {pass: "pass", caution: "partial", fail: "fail"};   // specsec::RangeTone as a row tone (none: no fill)

  // The merged cells the K2's Results grid gives to the range lines (layout B, pdspec_blob.split_keys): a split kind's block.
  function splitKeys(split) {
    var keys = D.tables.CELLS.map(function (c) { return c[0]; }), out = {};
    var pps = keys.indexOf("pps_monotonic"), avs = keys.indexOf("avs_monotonic"), obs = keys.indexOf("source_reset");
    if (split && split.pps) keys.slice(pps, avs).forEach(function (k) { out[k] = true; });
    if (split && split.avs) keys.slice(avs, obs).forEach(function (k) { out[k] = true; });
    return out;
  }

  function deepSpec(sp) {
    var t = sp.tally, rows = [], hidden = splitKeys(sp.split);
    var tone = t.fail ? "fail" : t.pass || t.unverified ? "pass" : "skip";
    rows.push(row("Result", sp.end === "done" ? (t.fail ? "failed" : "passed") : sp.end + (sp.why ? " (" + sp.why + ")" : ""), sp.end === "done" ? tone : "partial"));
    var counts = [t.pass + " passed", t.fail + " failed", t.skip + " skipped"];
    if (t.unverified) counts.push(t.unverified + " unverified");
    if (t.pending) counts.push(t.pending + " not run");
    rows.push(row("Checks", counts.join(", ")));
    sp.cells.forEach(function (c) {
      if (c.verdict !== "fail" || hidden[c.key]) return;
      if (/^(pdo_order|pdp_(fixed|avs|pps|epr))$/.test(c.key)) rows.push(row(c.label, c.value_text + " at " + c.at_text, "fail"));   // a finding in words, judged once
      else rows.push(row(c.label, c.value_text + " worst, " + c.fails + (c.fails === 1 ? " fail" : " fails") + " at " + c.at_text, "fail"));
    });
    (sp.ranges || []).forEach(function (g) {   // each PPS / AVS range's word (format 13), then the checks it failed
      var failed = g.cells.filter(function (c) { return c.verdict === "fail"; }).map(function (c) { return c.label; });
      rows.push(row(g.kind.toUpperCase() + " PDO #" + g.pos, g.word + (failed.length ? ": " + failed.join(", ") + " failed" : ""), RANGE_TONE[g.tone] || ""));
    });
    var unv = sp.cells.filter(function (c) { return c.verdict === "unverified"; });
    if (unv.length) rows.push(row("Unverified", unv.map(function (c) { return c.label + " " + c.value_text; }).join(", ")));
    var skips = {}, order = [];
    sp.cells.forEach(function (c) {
      if (c.verdict !== "skip") return;
      if (!skips[c.skip]) { skips[c.skip] = 0; order.push(c.skip); }
      skips[c.skip]++;
    });
    if (order.length) rows.push(row("Skipped", order.map(function (k) { return k + " (" + skips[k] + ")"; }).join(", ")));
    if (sp.unconfirmed) rows.push(row("Return to 5V", "not confirmed", "partial"));
    return {title: "PD spec check", tone: tone, rows: rows};
  }

  function deepSvooc(sv) {
    var tone = SVOOC_TONE[sv.end] || "noted";
    var rows = [row("Result", sv.end + (sv.why ? " (" + sv.why + ")" : ""), tone === "noted" ? "" : tone)];
    rows.push(row("Ceiling reached", sv.ceiling_ma ? amps(sv.ceiling_ma) : "none"));
    if (sv.vmax_mv) rows.push(row("Highest voltage", volts(sv.vmax_mv)));
    rows.push(row("Asks", String(sv.asks)), row("Stopped after", (sv.stop_ms / 1000).toFixed(1) + " s"));
    return {title: "SVOOC ceiling", tone: tone, rows: rows};
  }

  function deepGraph(g) {
    var s = D.summary(g), hi = g.lo_mv + (g.n - 1) * g.step_mv;
    var rows = [row("Setpoints", span(g.lo_mv, hi) + ", " + g.n + " points")];
    var tone = "skip";
    if (s) {
      var worst = Math.max(Math.abs(s.min_mv), Math.abs(s.max_mv));
      tone = worst <= ERR_OK_MV ? "pass" : worst <= ERR_CAUTION_MV ? "partial" : "fail";
      rows.push(row("Error band", signed(s.min_mv) + " to " + signed(s.max_mv), tone),
        row("Largest mean", signed(s.worst_mv) + " near " + volts(s.worst_at_mv)));
    } else rows.push(row("Error band", "no data"));
    if (g.untaken) rows.push(row("Set not taken", g.untaken + " setpoints", "skip"));   // the SCP sweep: held at the adapter's floor, never a fail
    rows.push(row("Resolution", g.buckets.length + " buckets, error to " + g.unit_mv + " mV"));
    return {title: rangeName(g.alg || "range " + (g.range + 1)) + " sweep error", tone: tone, rows: rows,
      graph: {data: g, limits: [ERR_OK_MV, ERR_CAUTION_MV]}};
  }

  function deepSection(card) {
    var d = card.deep;
    if (!d) return card.deep_error ? {title: "Deep run details", groups: [{title: "Not shown", tone: "partial", rows: [row("Why", card.deep_error)]}]} : null;
    var groups = [];
    if (d.spec) groups.push(deepSpec(d.spec));
    if (d.svooc) groups.push(deepSvooc(d.svooc));
    (d.graphs || []).forEach(function (g) { groups.push(deepGraph(g)); });
    return groups.length ? {title: "Deep run details", groups: groups} : null;
  }

  // The Xiaomi section (format 12, from the extension block): how the 0x2717 chain ended, then each mode it unlocked by its watts with
  // the PDO before and after the chain and the row's verdict. Absent when the run's chain row never ran.
  var MI_TONE = {pass: "pass", fail: "fail", skip: "skip"};
  function xiaomiSection(card) {
    var x = card.deep && card.deep.xiaomi;
    if (!x) return null;
    var auth = x.done ? (x.modes.length ? "done, " + x.modes.length + " new mode" + (x.modes.length > 1 ? "s" : "") : "done, no new modes") : x.chain_text;
    var groups = [{title: "Xiaomi auth", tone: x.done ? "pass" : x.chain === 1 ? "skip" : "partial", rows: [row("Result", auth), row("Chain", x.chain_text)]}];
    x.modes.forEach(function (m) {
      var tone = MI_TONE[m.verdict] || "";
      var rows = [row("Result", m.verdict === "skip" && m.reason ? m.reason : TONE_WORD[tone] || m.verdict, tone),
        row("Before", m.before), row("After", m.after), row("Tested at", volts(m.mv) + " " + amps(m.ma))];
      if (m.reason && m.verdict !== "skip") rows.push(row("Why", m.reason, tone === "pass" ? "" : "partial"));
      groups.push({title: m.label, tone: tone, rows: rows});
    });
    return {title: "Xiaomi", groups: groups};
  }

  function sections(card) {
    var out = [];
    var capped = !!card.groups.PD && card.groups.PD.reason === CAPPED;
    var pd = [];
    var g = card.groups.PD;
    if (g) {
      var fixed = groupRows("PD", g, true, null, card);
      if (g.verdict === "fail" && fixedPdOk(g, card.ranges)) {
        // the group's max, reason and detail describe the range that stopped early (shown under its own heading)
        fixed = [row("Result", "fixed levels passed; a range stopped early", lightTone(card, "pass", "pd"))];
        if (g.max_ma) fixed.push(row("Max current", amps(g.max_ma)));
      }
      pd.push({title: "PD fixed levels", tone: lighten(card, pdBadge(card)).tone, rows: fixed});
    }
    card.ranges.forEach(function (r) {
      var b = lighten(card, rangeBadge(r, capped));
      var rows = [row("Result", b.status, b.tone), row("Offered", span(r.lo_mv, r.hi_mv)),
        row("Max reached", r.max_mv ? volts(r.max_mv) : "none")];
      if (r.fail_mv) rows.push(row("Failed at", volts(r.fail_mv), "fail"));
      if (!r.fail_mv && foldText(r.sweep)) rows.push(row("Caution", foldText(r.sweep), "partial"));
      else if (!r.fail_mv && deviates(r.sweep)) rows.push(row("Caution", "sweep off >100mV", "partial"));
      if (capped && b.tone === "partial" && r.fail_mv) rows.push(row("Reason", "output capped below the advertised range", "partial"));
      if (r.max_ma) rows.push(row("Max current", amps(r.max_ma)));
      pd.push({title: rangeName(r.alg) + " " + span(r.lo_mv, r.hi_mv), tone: b.tone, rows: rows});
    });
    if (card.epr_levels) {
      EPR_LEVELS.forEach(function (n) {
        var e = card.epr_levels[n];
        if (!e) return;
        var listed = lightListed(card, e);
        var tone = listed ? "pass" : lightTone(card, e.verdict === "pass" ? "pass" : e.verdict === "fail" ? (e.max_mv ? "partial" : "fail") : "skip", "epr");
        var rows = [row("Result", listed ? "advertised" : TONE_WORD[tone], tone)];
        if (!listed) rows.push(row("Max reached", e.max_mv ? volts(e.max_mv) : "none"));
        if (e.fail_mv) rows.push(row("Failed at", volts(e.fail_mv), "fail"));
        if (e.why) rows.push(row("Why", e.why, tone === "pass" ? "" : "partial"));
        pd.push({title: "EPR " + n, tone: tone, rows: rows});
      });
    }
    if (pd.length) out.push({title: "Power Delivery", groups: pd});
    var mi = xiaomiSection(card);
    if (mi) out.push(mi);

    var legacy = [];
    GROUPS.slice(1).forEach(function (n) {
      var lg = card.groups[n];
      if (!lg) return;
      var vooc = VOOC_GROUPS.indexOf(n) >= 0;
      if (vooc) {   // the family once, its levels by their watts below the group's rows
        if (n !== VOOC_GROUPS.filter(function (x) { return card.groups[x]; })[0]) return;
        lg = voocGroup(card);
        var vb = lighten(card, groupBadge("VOOC", lg, card));
        var lv = lg.verdict === "pass" ? voocLevels(card.deep && card.deep.svooc).map(function (l) { return row(l.label, l.state, CLAIM_TONE[l.state]); }) : null;
        legacy.push({title: "VOOC", tone: vb.tone, rows: groupRows("VOOC", lg, true, lv, card)});
        return;
      }
      var b = lighten(card, groupBadge(n, lg, card));
      var modeRows = n === "UFCS" && card.ufcs ? card.ufcs.map(function (m, i) { return row("Mode " + (i + 1), ufcsModeText(m)); }) : null;
      legacy.push({title: GROUP_NAMES[n] || n, tone: b.tone, rows: groupRows(n, lg, true, modeRows, card)});
    });
    var others = {title: "Other fast-charge protocols", groups: legacy, empty: "None were tested."};
    // legacy-off-on-direct-plug (docs/features/CHARGER_QUIRKS.md): some sources never answer on D+/D- with the plug directly in them.
    if (card.cable && card.cable.guard === "direct" && legacy.length &&
        !GROUPS.slice(1).some(function (n) { return card.groups[n] && card.groups[n].verdict === "pass"; }))
      others.note = "Direct plug run. Some sources hide legacy protocols there, so test them through a cable.";
    out.push(others);

    var dp = deepSection(card);
    if (dp) out.push(dp);

    var c = card.cable;
    if (c && (c.vid || c.pid || c.max_mv || c.max_ma || c.kind || c.observed || c.spoofed || c.seq)) {
      var rows = [row("Cable", (CABLE_KINDS[c.kind] || "kind " + c.kind) + (c.kind === 0 && c.seq ? " #" + c.seq : ""))];
      if (c.max_mv || c.max_ma) rows.push(row("Limits used", (c.max_mv ? volts(c.max_mv) : "-") + " " + (c.max_ma ? amps(c.max_ma) : "-")));
      if (c.vid && c.vid !== 0xFFFF) rows.push(row("Cable ID", hex4(c.vid) + ":" + hex4(c.pid)));
      rows.push(row("Cable seen on CC", c.observed ? "yes" : "no"));
      rows.push(row("K2 spoofed a cable", c.spoofed ? "yes" : "no"));
      if (c.self_powered) rows.push(row("Power", "the charger under test powered the K2"));
      if (c.guard) rows.push(row("Cable check", (c.guard === "one-wire" ? "one-wire, not readable" : c.guard) + (c.guard_bypassed ? " (started anyway)" : "")));
      out.push({title: "Cable", groups: [{title: "Cable of this run", tone: "", rows: rows}]});
    }

    var run = [row("State", card.state), row("Handover", card.handover + (card.handover_ms ? " (" + card.handover_ms + " ms)" : ""))];
    if (card.reason) run.push(row("Reason", card.reason));
    if (card.handover === "dark") run.push(row("Charger", "went dark. Unplug it from the wall for 3 min"));
    // The source's identity facts (no Notes panel since 2026-12-10): kept in the record view.
    if (card.oppo_svid) run.push(row("OPPO SVID", "listed (0x22D9, discovery only)"));
    if (card.scp_ma) run.push(row("SCP cap", (card.scp_ma / 1000) + " A"));
    run.push(row("Source PDOs", String(card.pdos)), row("Card number", "#" + card.no), row("Run", "#" + card.runs + ", boot " + card.boots),
      row("K2 uptime", duration(card.uptime_s)), row("Firmware", card.fw || card.fw_hash || "unknown"), row("Fingerprint", card.fp));
    // Identical re-runs are counted on this card, not stored again: say how many and when the newest one was.
    if (card.times > 1) run.splice(run.length - 3, 0, row("Same result", card.times + " runs, last at boot " + card.last_boots + ", up " + duration(card.last_uptime_s)));
    if (card.vid && card.vid !== 0xFFFF) run.splice(2, 0, row("USB ID", hex4(card.vid) + ":" + hex4(card.pid) + (card.brand ? " (" + card.brand + ")" : "")));
    out.push({title: "Run", groups: [{title: "The test run", tone: "", rows: run}]});
    return out;
  }

  function view(card) {
    return {header: header(card), badges: badges(card), sections: sections(card)};
  }

  return {pdRevision: pdRevision, 
    LINK_VERSION: LINK_VERSION, LINK_VERSION_V2: LINK_VERSION_V2, CardError: CardError,
    base64urlDecode: base64urlDecode, lz4Inflate: lz4Inflate, crc16: crc16,
    expandCardV2: expandCardV2, expandEmkV2: expandEmkV2, BitReader: BitReader,
    decodePayload: decodePayload, decodeRecord: decodeRecord, parseLink: parseLink, splitLink: splitLink,
    splitPart: splitPart, joinParts: joinParts, base64urlEncode: base64urlEncode,
    badges: badges, sections: sections, header: header, title: title, view: view, OEM_LEVELS: OEM_LEVELS, oemLabel: oemLabel, oemClaim: oemClaim, voocLevels: voocLevels,
    rangeVerdict: rangeVerdict, volts: volts, BRANDS: BRANDS, REASONS: REASONS
  };
})();

if (typeof module !== "undefined" && module.exports) module.exports = K2Card;
