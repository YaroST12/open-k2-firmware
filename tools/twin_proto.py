# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Device twin on the host: the pure decoders for Cmd::Twin (0x63) and the twin record, and the one-line texts.

Layouts: include/k2/twin/wire.hpp (the responses), include/k2/twin/library.hpp (the record), include/k2/twin/present.hpp (the
texts; `summary`, `note` and `proof` here print exactly what the screen and the shell print, tests/test_twin_present.cpp and
tests/test_twin_proto.py hold the same cases). Nothing here talks to the device; tools/k2_remote.py `twin` does.
"""

ERR_NAMES = {0: "ok", 1: "library full", 2: "invalid twin", 3: "no such twin", 4: "flash error", 5: "name in use",
             6: "storage full (the charger-test journal's room)",
             7: "busy (a twin run, a protocol scan or an FC release owns the link)",
             8: "no charger list (attach to a charger first)", 9: "learn failed"}
LEARN_NAMES = ["ok", "no identify", "not inline", "nothing sniffed", "not stored"]   # twin_hw::Learn
LEARN_HINTS = {"no identify": "run Identify with the device alone on the K2 first",
               "not inline": "sniffing needs the real device behind the K2",
               "nothing sniffed": "no Request with PS_RDY inside the charger's list seen yet"}
KINDS = ["none", "fixed", "pps", "five_v", "avs", "epr_fixed", "epr_avs"]   # twin::Kind (append-only)
PRED_FLAGS = {"mismatch": 1, "observed": 2, "avs_late": 4}      # byte 4 of the PREDICT answer (wire.hpp kPred*)
AVS_LATE_TEXT = "AVS listed after PPS: the device may not use it"   # present::avs_late_text(false); the K2 shows "AVS after PPS"
LIMITERS = ["none", "device", "charger", "cable"]                # twin::Limiter
VERDICTS = ["not run", "granted", "refused", "no PS_RDY", "out of band", "no list", "link reset", "overvoltage", "skipped",
            "cancelled"]                                          # twin::live::Verdict, name()
SKIPS = ["", "nothing usable", "above the monitor ceiling", "request not buildable", "twin unreadable"]   # twin::live::Skip
REASONS = ["done", "cancelled", "ports taken", "no offer"]      # twin::live::Reason
REFUSALS = ["ok", "confirm needed", "busy", "link inline", "no power monitor", "no charger", "no twins"]   # live::Refusal
USB_WHICH = ["declared", "observed"]
# The inline interrogation (k2/pd/pd_interrogate.hpp, the *_name() texts of src/pd/pd_interrogate.cpp).
IQ_PHASES = ["idle", "reset", "sniff", "settle", "ask", "reset back", "sniff back", "done", "aborted"]   # pd::IqPhase
IQ_STEPS = ["Discover Identity", "Get_Sink_Cap", "Get_Sink_Cap_Extended", "Get_Revision", "Discover SVIDs",
            "Discover Modes", "done", "EPR_Get_Sink_Cap"]   # pd::IqStep (wire value = bit n of a mask; 6 is the "done" sentinel)
IQ_WHY = ["none", "stopped", "detached", "inline link lost", "no renegotiation", "too many resets", "time limit",
          "charger resets when asked", "charger restarts when asked"]                                  # pd::IqWhy
IQ_MATCH = ["unknown", "same contract", "contract changed", "no contract after the reset"]                     # pd::IqMatch
IQ_REFUSALS = ["started", "another PD tool is running", "no CC line attached", "no device inline",
               "a test or trigger owns the ports", "the K2 holds its own contract", "the K2 runs on this VBUS",
               "needs the confirm", "the spoof target is unknown"]                                     # pd::IqRefusal
IQ_STATUS, IQ_START, IQ_ABORT, IQ_ANSWERS = 0, 1, 2, 3     # twin::wire::kInline*
IQ_DRY, IQ_CONFIRM, IQ_SPOOF, IQ_PARTS = 1, 2, 4, 5
IQ_SPOOF_BUILTIN, IQ_SPOOF_SAVED = 0, 1                    # the spoof target kinds of the START op
ERR_IQ_REFUSED = 10
IQ_STATUS_BYTES = 55

KAPACITY = 12
NAME_MAX = 24
MAX_SINK_PDOS = 7
MAX_EPR_PDOS = 4
MAX_PT, MAX_SVIDS, MAX_MODES = 2, 6, 2
HEADER_BYTES = 38
OBS_BYTES = 18
FLAG_REQUEST, FLAG_DECLARED, FLAG_OBSERVED, FLAG_REVISION, FLAG_SINK_EXT = 1, 2, 4, 8, 16
SINK_EXT_BYTES = 24
FLAG_PREF_PPS, FLAG_PREF_FIXED = 32, 64
FLAG_EPR = 128                                              # version 5: the EPR sink PDOs follow, last of all
KNOWN_FLAGS = {1: FLAG_REQUEST, 2: FLAG_REQUEST | FLAG_DECLARED | FLAG_OBSERVED,
               3: FLAG_REQUEST | FLAG_DECLARED | FLAG_OBSERVED | FLAG_REVISION | FLAG_SINK_EXT | FLAG_PREF_PPS | FLAG_PREF_FIXED}
KNOWN_FLAGS[4] = KNOWN_FLAGS[3]
KNOWN_FLAGS[5] = KNOWN_FLAGS[4] | FLAG_EPR
PREF_NAMES = ["none", "pps", "fixed", "avs"]               # flags b5, b6; both = avs (version 5)
# Version 4: how it was learned, bits 5:4 of the pd_rev byte (twin.hpp Method); 0 = an older record that did not store it.
METHOD_NAMES = ["not recorded", "device alone", "inline sniff", "inline asked"]


class TwinError(Exception):
    """A response with a non-zero err byte, or one that cannot be read."""


class BadRecord(TwinError):
    """A twin record that fails the library's own checks (magic, version, length, CRC)."""


def crc16(data, init=0xFFFF):
    """CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, MSB first), as k2::bbstore::crc16."""
    crc = init
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def _u16(b, o):
    return int.from_bytes(b[o:o + 2], "little")


def _u32(b, o):
    return int.from_bytes(b[o:o + 4], "little")


# ---- the record --------------------------------------------------------------------------------------------------------------

def decode_record(raw):
    """One twin record (a whole /twin/NN.twn file) as a dict. Raises BadRecord with the library's reason."""
    raw = bytes(raw)
    if len(raw) < 4:
        raise BadRecord("record short")
    if raw[:3] != b"K2T":
        raise BadRecord("record magic")
    version = raw[3]
    if version not in KNOWN_FLAGS:
        raise BadRecord(f"record version {version}")
    if len(raw) < HEADER_BYTES + 2:
        raise BadRecord("record short")
    flags = raw[5]
    n_pdos = raw[13]
    if (flags & ~KNOWN_FLAGS[version] or n_pdos > MAX_SINK_PDOS or (version < 5 and (flags & 96) == 96) or
            raw[12] & ~(0x33 if version >= 4 else 0x03)):
        raise BadRecord("record invalid")
    req, decl, obs = bool(flags & FLAG_REQUEST), bool(flags & FLAG_DECLARED), bool(flags & FLAG_OBSERVED)
    rev, ext, epr = bool(flags & FLAG_REVISION), bool(flags & FLAG_SINK_EXT), bool(flags & FLAG_EPR)
    decl_at = HEADER_BYTES + 4 * n_pdos + (8 if req else 0)
    dlen = 0
    if decl:
        if len(raw) < decl_at + 3:
            raise BadRecord("record short")
        npt, nsv, nmo = raw[decl_at], raw[decl_at + 1], raw[decl_at + 2]
        if npt > MAX_PT or nsv > MAX_SVIDS or nmo > MAX_MODES or (npt | nsv | nmo) == 0:
            raise BadRecord("record invalid")
        dlen = 3 + 4 * npt + 2 * nsv + 6 * nmo
    ext_at = decl_at + dlen + (OBS_BYTES if obs else 0) + (4 if rev else 0)
    elen = 0
    if ext:
        if len(raw) < ext_at + 1:
            raise BadRecord("record short")
        if raw[ext_at] == 0 or raw[ext_at] > SINK_EXT_BYTES:
            raise BadRecord("record invalid")
        elen = 1 + raw[ext_at]
    epr_at = ext_at + elen
    n_epr = 0
    if epr:
        if len(raw) < epr_at + 1:
            raise BadRecord("record short")
        n_epr = raw[epr_at]
        if n_epr == 0 or n_epr > MAX_EPR_PDOS:
            raise BadRecord("record invalid")
    total = epr_at + (1 + 4 * n_epr if epr else 0) + 2
    if len(raw) < total:
        raise BadRecord("record short")
    if len(raw) > total:
        raise BadRecord("record length")
    if crc16(raw[:-2]) != _u16(raw, total - 2):
        raise BadRecord("record crc")
    if not name_valid(raw[14:14 + NAME_MAX].split(b"\0", 1)[0]):
        raise BadRecord("record invalid")   # emlib::name_valid, checked after the CRC as twin::decode does
    out = {"version": version, "seq": raw[4], "name": raw[14:14 + NAME_MAX].split(b"\0", 1)[0].decode("ascii", errors="replace"),
           "vid": _u16(raw, 6), "pid": _u16(raw, 8), "id_hi": _u16(raw, 10), "pd_rev": raw[12] & 3,
           "pdos": [_u32(raw, HEADER_BYTES + 4 * i) for i in range(n_pdos)], "request": None, "declared": None, "observed": None,
           "revision": None, "sink_ext": None, "epr": [], "bytes": len(raw), "raw": raw.hex()}
    out["pref"] = PREF_NAMES[(flags >> 5) & 3]
    at = HEADER_BYTES + 4 * n_pdos
    if req:
        out["request"] = {"rdo": _u32(raw, at), "pdo": _u32(raw, at + 4)}
        at += 8
    if decl:
        npt, nsv, nmo = raw[at], raw[at + 1], raw[at + 2]
        at += 3
        pt = [_u32(raw, at + 4 * i) for i in range(npt)]
        at += 4 * npt
        svids = [_u16(raw, at + 2 * i) for i in range(nsv)]
        at += 2 * nsv
        modes = [{"svid": _u16(raw, at + 6 * i), "vdo": _u32(raw, at + 6 * i + 2)} for i in range(nmo)]
        at += 6 * nmo
        out["declared"] = {"pt": pt, "svids": svids, "modes": modes}
    if obs:
        out["observed"] = {"partner_vid": _u16(raw, at), "family": raw[at + 2], "tbt": raw[at + 3], "flags": raw[at + 4],
                           "dp_pin": raw[at + 5], "mbps": _u32(raw, at + 6), "enter_usb": _u32(raw, at + 10),
                           "tbt_enter": _u32(raw, at + 14)}
        at += OBS_BYTES
    if rev:
        out["revision"] = _u32(raw, at)
        if out["revision"] == 0:
            raise BadRecord("record invalid")
        at += 4
    if ext:
        out["sink_ext"] = raw[at + 1:at + 1 + raw[at]].hex()
        at += 1 + raw[at]
    if epr:
        out["epr"] = [_u32(raw, at + 1 + 4 * i) for i in range(n_epr)]
        if not all(epr_pdo_word(w) for w in out["epr"]):
            raise BadRecord("record invalid")
    out["learned"] = METHOD_NAMES[raw[12] >> 4]   # as the learner stored it (the K2's Details page says the same)
    return out


def name_valid(nm):
    """emlib::name_valid: 1..24 characters of A-Z a-z 0-9 space - _ . with no space at either end."""
    if isinstance(nm, str):
        nm = nm.encode("utf-8")
    return (1 <= len(nm) <= NAME_MAX and nm[:1] != b" " and nm[-1:] != b" " and
            all(chr(c).isascii() and (chr(c).isalnum() or chr(c) in " -_.") for c in nm))


def epr_pdo_word(w):
    """A word an EPR block may hold: a fixed level above 20 V or an EPR AVS APDO (twin.hpp epr_pdo_word)."""
    return (w >> 30 == 0 and ((w >> 10) & 0x3FF) * 50 > 20000) or (w >> 28) == 0xD


def pdo_text(pdo):
    """A sink PDO as the Sink_Capabilities message carries it: "9.0 V 3.0 A", "PPS 3.3-11.0 V 2.2 A"."""
    kind = pdo >> 30
    if kind == 0:
        return f"{((pdo >> 10) & 0x3FF) * 50 / 1000:.1f} V {(pdo & 0x3FF) * 10 / 1000:.1f} A"
    if kind == 1:
        return f"battery {((pdo >> 10) & 0x3FF) * 50 / 1000:.1f}-{((pdo >> 20) & 0x3FF) * 50 / 1000:.1f} V {(pdo & 0x3FF) * 0.25:g} W"
    if kind == 2:
        return f"variable {((pdo >> 10) & 0x3FF) * 50 / 1000:.1f}-{((pdo >> 20) & 0x3FF) * 50 / 1000:.1f} V {(pdo & 0x3FF) * 10 / 1000:.1f} A"
    if (pdo >> 28) & 3 == 0:
        return (f"PPS {((pdo >> 8) & 0xFF) * 100 / 1000:.1f}-{((pdo >> 17) & 0xFF) * 100 / 1000:.1f} V "
                f"{(pdo & 0x7F) * 50 / 1000:.1f} A")
    if (pdo >> 28) == 0xD:   # EPR AVS: max V 25:17 and min V 15:8 in 100 mV, the PDP in W
        return f"EPR AVS {((pdo >> 8) & 0xFF) * 100 / 1000:.1f}-{((pdo >> 17) & 0x1FF) * 100 / 1000:.1f} V {pdo & 0xFF} W"
    if (pdo >> 28) == 0xE:   # SPR AVS (PD 3.2): 9 V up, 15 V with the current in 19:10 or 20 V with the current in 9:0, 10 mA
        v20 = (pdo & 0x3FF) != 0
        return f"AVS 9.0-{20 if v20 else 15}.0 V {((pdo & 0x3FF) if v20 else (pdo >> 10) & 0x3FF) * 10 / 1000:.1f} A"
    return f"APDO 0x{pdo:08X}"


# ---- the writer (the inverse of decode_record; mirrors twin::encode in include/k2/twin/library.hpp) -------------------------

MAX_FILE_BYTES = 129   # twin::kMaxFileBytes: the K2 refuses a record past it


def _le(v, n):
    return int(v).to_bytes(n, "little")


def encode_record(rec, seq=1):
    """The record bytes of `rec`, a dict shaped like decode_record's answer (name, vid, pid, id_hi, pd_rev, pdos, epr, request,
    declared, observed, revision, sink_ext, pref, learned); missing keys are "not present". The version and the block order follow
    the firmware encoder, so decode_record(encode_record(x)) gives x back and a record read from a K2 re-encodes byte for byte.
    Raises BadRecord for a twin the format has no room for."""
    pdos, epr = list(rec.get("pdos") or []), list(rec.get("epr") or [])
    req, decl, obs = rec.get("request"), rec.get("declared"), rec.get("observed")
    req = req if req and req["rdo"] and req["pdo"] else None
    if decl and not (decl["pt"] or decl["svids"] or decl["modes"]):
        decl = None
    revision = rec.get("revision") or 0
    ext = bytes.fromhex(rec["sink_ext"]) if rec.get("sink_ext") else b""
    pref = PREF_NAMES.index(rec.get("pref", "none"))
    method = METHOD_NAMES.index(rec.get("learned", METHOD_NAMES[0]))
    name = rec.get("name", "").encode("ascii")
    if (len(pdos) > MAX_SINK_PDOS or len(epr) > MAX_EPR_PDOS or len(ext) > SINK_EXT_BYTES or not 1 <= len(name) <= NAME_MAX or
            (decl and (len(decl["pt"]) > MAX_PT or len(decl["svids"]) > MAX_SVIDS or len(decl["modes"]) > MAX_MODES))):
        raise BadRecord("twin does not fit the record format")
    dbytes = b""
    if decl:
        dbytes = (bytes([len(decl["pt"]), len(decl["svids"]), len(decl["modes"])]) + b"".join(_le(w, 4) for w in decl["pt"]) +
                  b"".join(_le(s, 2) for s in decl["svids"]) + b"".join(_le(m["svid"], 2) + _le(m["vdo"], 4) for m in decl["modes"]))
    eprb = bytes([len(epr)]) + b"".join(_le(w, 4) for w in epr) if epr else b""
    mand = HEADER_BYTES + 4 * len(pdos) + (8 if req else 0) + len(dbytes) + len(eprb) + 2
    use_obs = bool(obs) and mand + OBS_BYTES <= MAX_FILE_BYTES   # the EPR block never loses to it
    base = mand + (OBS_BYTES if use_obs else 0)
    use_rev = revision != 0 and base + 4 <= MAX_FILE_BYTES
    with_rev = base + (4 if use_rev else 0)
    use_ext = bool(ext) and with_rev + 1 + len(ext) <= MAX_FILE_BYTES
    version = (5 if epr or pref == 3 else 4 if method else 3 if (use_rev or use_ext or pref) else 2 if (decl or use_obs) else 1)
    flags = ((FLAG_REQUEST if req else 0) | (FLAG_DECLARED if decl else 0) | (FLAG_OBSERVED if use_obs else 0) |
             (FLAG_REVISION if use_rev else 0) | (FLAG_SINK_EXT if use_ext else 0) | (FLAG_EPR if epr else 0) |
             (FLAG_PREF_PPS if pref in (1, 3) else 0) | (FLAG_PREF_FIXED if pref in (2, 3) else 0))
    out = b"K2T" + bytes([version, seq, flags]) + _le(rec.get("vid", 0), 2) + _le(rec.get("pid", 0), 2) + _le(rec.get("id_hi", 0), 2)
    out += bytes([(rec.get("pd_rev", 0) & 3) | (method << 4), len(pdos)]) + name.ljust(NAME_MAX, b"\0")
    out += b"".join(_le(w, 4) for w in pdos)
    if req:
        out += _le(req["rdo"], 4) + _le(req["pdo"], 4)
    out += dbytes
    if use_obs:
        out += (_le(obs["partner_vid"], 2) + bytes([obs["family"], obs["tbt"], obs["flags"], obs["dp_pin"]]) + _le(obs["mbps"], 4) +
                _le(obs["enter_usb"], 4) + _le(obs["tbt_enter"], 4))
    if use_rev:
        out += _le(revision, 4)
    if use_ext:
        out += bytes([len(ext)]) + ext
    out += eprb
    return out + _le(crc16(out), 2)


def rename_record(raw, name):
    """`raw` with another name (and its CRC redone): what `twin import --name` sends."""
    raw = bytearray(raw)
    nm = name.encode("ascii")
    if not 1 <= len(nm) <= NAME_MAX:
        raise BadRecord(f"name is 1..{NAME_MAX} characters")
    raw[14:14 + NAME_MAX] = nm.ljust(NAME_MAX, b"\0")
    raw[-2:] = _le(crc16(bytes(raw[:-2])), 2)
    decode_record(raw)   # the name rule (A-Z a-z 0-9 space - _ .) is the library's; fail here, not on the K2
    return bytes(raw)


# ---- responses ---------------------------------------------------------------------------------------------------------------

def _ok(p, n, what):
    """The err byte, then at least n bytes in all."""
    if not p:
        raise TwinError(f"twin {what}: empty response")
    if p[0]:
        raise TwinError(f"twin {what}: {ERR_NAMES.get(p[0], f'error {p[0]}')}")
    if len(p) < n:
        raise TwinError(f"twin {what}: response too short ({len(p)} < {n})")


IMPORT_CHUNK, IMPORT_LAST = 48, 0x80                  # twin::wire::kChunk / kImportLast
IMPORT_DEC = ["ok", "short", "magic", "version", "invalid", "crc", "first sink PDO is not 5 V fixed (or none)"]   # twin::Dec, kDecNotImportable


def decode_import(p):
    """[err, seq, info] of the last IMPORT part: the number the twin took, and whether it replaced one. A refused record says why."""
    if len(p) >= 3 and p[0] == 2:   # twin::Err::Invalid: info is the record's twin::Dec
        raise TwinError("twin import: the K2 refused the record: " + (IMPORT_DEC[p[2]] if p[2] < len(IMPORT_DEC) else f"reason {p[2]}"))
    _ok(p, 3, "import")
    return {"seq": p[1], "replaced": bool(p[2])}


check = _ok   # for callers that only need the err byte read (rename, delete)

# Printed with every USB line: what the K2 can and cannot know about the data lanes.
USB_HONESTY = ("The SuperSpeed and USB4 lanes are not wired to the K2, so a speed here is declared by the device or configured "
               "by PD messages, never a measured throughput. \"TB4 class\" and \"TB5 class\" are inferences from USB4 at 40G or "
               "more with the Thunderbolt mode listed, or from USB4 80G; the certification itself cannot be proven.")


def decode_list(p):
    _ok(p, 2, "list")
    if len(p) < 2 + p[1]:
        raise TwinError(f"twin list: response too short ({len(p)} < {2 + p[1]})")
    return list(p[2:2 + p[1]])


def chunk_info(p):
    """One GET part: (seq, part, parts, bytes)."""
    _ok(p, 5, "get")
    if len(p) < 5 + p[4]:
        raise TwinError("twin get: chunk shorter than it says")
    return p[1], p[2], p[3], bytes(p[5:5 + p[4]])


def decode_predict(p):
    _ok(p, 24, "predict")
    o = {"seq": p[1], "kind": KINDS[p[2]] if p[2] < len(KINDS) else f"?{p[2]}",
         "limiter": LIMITERS[p[3]] if p[3] < len(LIMITERS) else f"?{p[3]}", "mismatch": bool(p[4] & 1), "observed": bool(p[4] & 2),
         "avs_late": bool(p[4] & 4), "pos": p[5], "mv": _u16(p, 6), "ma": _u16(p, 8), "mw": _u32(p, 10), "want_mw": _u32(p, 14),
         "claim_w": _u16(p, 18), "cable_ma": _u16(p, 20), "cable_mv": _u16(p, 22)}
    o["summary"] = summary(o)
    o["note"] = note(o["limiter"])
    o["caution"] = AVS_LATE_TEXT if o["avs_late"] else ""   # rule 12 (predict.hpp): reported by users for newer phones, not verified
    return o


def decode_status(p):
    _ok(p, 9, "status")
    mask = _u16(p, 7)
    return {"running": bool(p[1]), "reason": REASONS[p[2]] if p[2] < len(REASONS) else f"?{p[2]}", "count": p[3], "done": p[4],
            "current": p[5], "restoring": bool(p[6]), "with_verdict": [s for s in range(1, KAPACITY + 1) if mask & (1 << (s - 1))],
            "waking": bool(p[9]) if len(p) >= 10 else False}   # appended: Rd presented, waiting for a silent charger's list


def decode_slot(p):
    _ok(p, 6, "result")
    return {"seq": p[1], "verdict": VERDICTS[p[2]] if p[2] < len(VERDICTS) else f"?{p[2]}",
            "skip": SKIPS[p[3]] if p[3] < len(SKIPS) else f"?{p[3]}", "measured_mv": _u16(p, 4)}


def decode_run(p):
    """[refusal, n]: refusal 0 = started. Not an error here: the caller words the refusal."""
    if len(p) < 2:
        raise TwinError("twin run: response too short")
    return {"started": p[0] == 0, "refusal": REFUSALS[p[0]] if p[0] < len(REFUSALS) else f"?{p[0]}", "n": p[1]}


def decode_learn(p):
    if p and p[0] == 9 and len(p) >= 2:   # kErrLearn: `how` says why
        how = LEARN_NAMES[p[1]] if p[1] < len(LEARN_NAMES) else f"?{p[1]}"
        hint = LEARN_HINTS.get(how)
        raise TwinError(f"twin learn: {how}" + (f" ({hint})" if hint else ""))
    _ok(p, 11, "learn")
    flags = p[10]
    return {"seq": p[2], "existed": bool(p[3]), "unchanged": bool(p[4]), "vid": _u16(p, 5), "pid": _u16(p, 7), "num_pdos": p[9],
            "has": [n for bit, n in ((FLAG_REQUEST, "request"), (FLAG_DECLARED, "declared"), (FLAG_OBSERVED, "observed")) if flags & bit],
            "name": bytes(p[11:]).decode("utf-8", "replace")}   # appended: the learned name (empty from older firmware)


def _name(names, i):
    return names[i] if i < len(names) else f"?{i}"


def _steps(mask):
    return [s for i, s in enumerate(IQ_STEPS) if mask & (1 << i) and s != "done"]


def encode_iq_start(dry, name=b"", spoof=None):
    """The START request: [11, 1, flags, (kind, id u16 with a spoof,) name]. `spoof` is (kind, id) or None; the confirm is
    always set (the caller checked it)."""
    flags = IQ_CONFIRM | (IQ_DRY if dry else 0) | (IQ_SPOOF if spoof else 0)
    head = [flags] + ([spoof[0], spoof[1] & 255, spoof[1] >> 8] if spoof else [])
    return bytes([11, IQ_START] + head) + bytes(name)


def decode_iq_start(p):
    """[err, 1, refusal]: err 0 started, 10 refused (the refusal says why). Not an error here: the caller words it."""
    if len(p) < 3 or p[1] != IQ_START or p[0] not in (0, ERR_IQ_REFUSED):
        _ok(p, 3, "learn inline")
        raise TwinError("twin learn inline: not a start response")
    return {"started": p[0] == 0, "refusal": _name(IQ_REFUSALS, p[2])}


def decode_iq_status(p):
    """The interrogation's state, what was asked and answered, both contracts and what was learned (wire.hpp encode_iq_status)."""
    _ok(p, IQ_STATUS_BYTES, "inline status")
    contract = lambda o: {"ready": bool(p[o]), "pos": p[o + 1], "rdo": _u32(p, o + 2)}   # noqa: E731
    return {
        "running": bool(p[2]), "pending": bool(p[3]), "done": bool(p[4]),
        "phase": _name(IQ_PHASES, p[5]), "step": _name(IQ_STEPS, p[6]), "why": _name(IQ_WHY, p[7]),
        "match": _name(IQ_MATCH, p[8]), "rev": p[9],
        "asked": _steps(p[10]), "answered": _steps(p[11]), "refused": _steps(p[12]), "silent": _steps(p[13]),
        "sent": p[14], "dev_acks": p[15], "resets_sent": p[16], "resets_seen": p[17], "skipped_first_reset": bool(p[18]),
        "vid": _u16(p, 19), "pid": _u16(p, 21), "num_svids": p[23], "num_modes": p[24], "num_sink_pdos": p[25],
        "sink_ext_len": p[26], "revision": _u32(p, 27), "first": contract(31), "second": contract(37),
        "learn": {"how": _name(LEARN_NAMES, p[43]), "store_err": ERR_NAMES.get(p[44], f"error {p[44]}"), "seq": p[45],
                  "existed": bool(p[46]), "unchanged": bool(p[47])},
        "ms": _u16(p, 48),
        "late": _steps(p[50]), "spoof": bool(p[51] & 1), "epr_partial": bool(p[51] & 2),
        "sopp_real": bool(p[51] & 4), "dry": bool(p[51] & 8),
        "sopp_queries": p[52], "sopp_replies": p[53], "num_epr_pdos": p[54],
    }


def decode_iq_answers(p):
    """One ANSWERS part: 0 sink PDOs, 1 Sink_Capabilities_Extended bytes, 2 Discover Identity VDOs, 3 SVIDs and modes,
    4 EPR sink PDOs (SPR objects first, the EPR ones after; `epr_partial`: only the first chunk was read)."""
    _ok(p, 4, "inline answers")
    part, b = p[2], p[3:]
    if part == 0:
        n = b[0]
        if len(b) < 1 + 4 * n:
            raise TwinError("twin inline answers: sink PDOs shorter than they say")
        return {"part": 0, "sink_pdos": [_u32(b, 1 + 4 * i) for i in range(n)]}
    if part == 1:
        n = b[0]
        if len(b) < 1 + n:
            raise TwinError("twin inline answers: extended caps shorter than they say")
        return {"part": 1, "sink_ext": bytes(b[1:1 + n]).hex()}
    if part == 2:
        if len(b) < 2 or len(b) < 2 + 4 * b[1]:
            raise TwinError("twin inline answers: identity shorter than it says")
        return {"part": 2, "identity_valid": bool(b[0]), "identity_vdos": [_u32(b, 2 + 4 * i) for i in range(b[1])]}
    if part == 3:
        n = b[0]
        if len(b) < 2 + 2 * n:
            raise TwinError("twin inline answers: SVIDs shorter than they say")
        svids = [_u16(b, 1 + 2 * i) for i in range(n)]
        o = 1 + 2 * n
        m = b[o]
        if len(b) < o + 1 + 6 * m:
            raise TwinError("twin inline answers: modes shorter than they say")
        modes = [{"svid": _u16(b, o + 1 + 6 * i), "vdo": _u32(b, o + 3 + 6 * i)} for i in range(m)]
        return {"part": 3, "svids": svids, "modes": modes}
    if part == 4:
        if len(b) < 2 or len(b) < 2 + 4 * b[0]:
            raise TwinError("twin inline answers: EPR sink PDOs shorter than they say")
        return {"part": 4, "epr_pdos": [_u32(b, 2 + 4 * i) for i in range(b[0])], "epr_partial": bool(b[1])}
    raise TwinError(f"twin inline answers: unknown part {part}")


def decode_usb(p):
    _ok(p, 4, "usb")
    if len(p) < 4 + p[3]:
        raise TwinError("twin usb: text shorter than it says")
    return {"seq": p[1], "which": USB_WHICH[p[2]] if p[2] < len(USB_WHICH) else f"?{p[2]}",
            "text": bytes(p[4:4 + p[3]]).decode("ascii", errors="replace")}


# ---- texts (mirror include/k2/twin/present.hpp) -----------------------------------------------------------------------------

def _whole_w(mw):
    return (mw + 500) // 1000


def volts(mv):
    d = (mv + 50) // 100
    return f"{d // 10}.{d % 10}V"


PROG_WORDS = {"pps": "PPS", "avs": "AVS", "epr_avs": "EPR AVS"}


def summary(o):
    """What the device would get: "PPS up to 27W" (a predicted range; "AVS up to 45W", "EPR AVS up to 140W"), "27W PPS" (a seen
    Request), "36W 12V", "140W EPR 28V", "60W of 96W", "5V only", "no contract"."""
    if o["kind"] == "none":
        return "no contract"
    if o["kind"] == "five_v":
        return "5V only"
    word = PROG_WORDS.get(o["kind"])
    if word and not o.get("observed"):
        return f"{word} up to {_whole_w(o['mw'])}W"   # a predicted range: the ceiling, never an operating point
    s = f"{_whole_w(o['mw'])}W"
    if _whole_w(o["want_mw"]) > _whole_w(o["mw"]):
        return f"{s} of {_whole_w(o['want_mw'])}W"
    if word:
        return f"{s} {word}"
    return s + (" EPR " if o["kind"] == "epr_fixed" else " ") + f"{(o['mv'] + 500) // 1000}V"


def note(limiter):
    return {"none": "full", "device": "the device takes no more", "charger": "limited by this charger",
            "cable": "limited by the cable"}.get(limiter, "?")


def proof(verdict, measured_mv, o):
    """The live verdict line: "PPS ok 9.0V", "36W 12V ok 12.0V", "refused", "out of band 7.4V"."""
    if verdict == "granted":
        if o["kind"] in PROG_WORDS and not o.get("observed"):
            return f"{PROG_WORDS[o['kind']]} ok {volts(measured_mv)}"
        return f"{summary(o)} ok {volts(measured_mv)}"
    if verdict == "out of band" and measured_mv:
        return f"{verdict} {volts(measured_mv)}"
    return verdict
