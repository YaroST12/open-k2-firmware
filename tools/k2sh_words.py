#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The CDC shell words on the host: k2sh types them (`!state`, `sh twin status`) and this module turns them into HID remote
requests and prints what the firmware's shell printed. The parser mirrors src/core/shell.cpp; the printers mirror the base
src/core/shell_hw.cpp. tests/fixtures/shell_words.json (tests/test_shell_words.cpp: the real parser, the real encoders and the
base printers) pins both; tools/web/k2term.js carries the same words for the web Terminal.

Words with no remote request (the protocol lab families, dp / dm, cc open, pd silent, pd rescan, sniff, selftest) stay in the
CDC shell of K2_LAB=1 builds (a K2_SELFTEST=1 image answers `selftest` alone there): parse() answers LAB for them and the
caller sends the line to the CDC port.

  out, action = parse(line)            the parser's own text (usage, refusals) and the action ("" = none, "LAB;" = CDC)
  text = run(action, call)             call(cmd, payload) -> (status, payload): one remote request
"""
import struct

HELP = (
    "state                       V/A, D+/D-, CC, fast-charge, PD\r\n"
    "diag                        Black Box diagnosis of the PD session (read-only)\r\n"
    "mem                         stacks (now, low-water), static RAM, littlefs and image sizes (read-only)\r\n"
    "selftest                    math/FPU/CPU selftest and cycle benchmark (read-only)\r\n"
    "log on|off                  stream the chip log here\r\n"
    "dp|dm hiz|0|0.6|3.3         raw D+/D- drive (0.6 and 3.3 need confirm)\r\n"
    "cc open <ms>                open the CC lines (1..1000 ms)\r\n"
    "pd silent <s>               legacy only, no PD answers (1..600 s)\r\n"
    "pd reset | pd rescan        PD hard reset / CC rescan\r\n"
    "fc trigger <proto> <mV> [confirm]   qc2 qc3 qc3+ afc fcp scp vooc svooc svooc65 ufcs vivo\r\n"
    "fc reset                    back to 5 V, passive idle\r\n"
    "fc vooc [on|off]            inline VOOC monitor summary (passive, raw words; on/off RAM only)\r\n"
    "stop                        cancel test, stop FC, release PD to 5 V, disarm spoof (no confirm)\r\n"
    "sniff stream | sniff stop  passive D+/D- edge stream (binary frames, tools/sniff_stream.py)\r\n"
    "trace stream [all] | trace stop   PD black box records as binary frames (tools/pd_trace.py stream)\r\n"
    "stream on [log|trace|power[=Hz]|run|all] [old] | stream off   everything, one binary stream (tools/k2_stream.py)\r\n"
    "lab: accp|qc2|qc3|qc3+|afc|fcp|scp|vooc|ufcs|vivo|dpdm|vbus|cc rp|rd|pd caps|request|... see docs/dev/PROTOCOL_LAB.md\r\n"
    "ufcs show|set <field> <v>|reset|probe|result   UFCS frame/timing tuner (RAM) and the 5 V probe, no confirm\r\n"
    "lcd show | lcd spi <2|4|8>    LCD SPI clock divider (RAM only, /4 = 30 MHz at boot, /2 = 60 MHz visual check) and paint "
    "totals, no confirm\r\n"
    "twin list|predict [n]|status|cancel|learn identify|sniff [dry] [name]|rename n name   device twins (docs/features/DEVICE_TWIN.md)\r\n"
    "twin run [n|all] confirm | twin delete n confirm   the live proof negotiates with the charger as the twin\r\n"
    "above 5 V needs a trailing confirm; closing the port returns to 5 V\r\n")
LAB = "LAB;"
LAB_HINT = "needs a K2_LAB=1 build (the CDC shell): no reply on the CDC port"
LINE_MAX = 128
MAX_TOKENS = 12
MAX_MV = 48000   # kMaxMv of k2/core/shell.hpp: the highest request ceiling (INA228/237); the engine clamps to the unit's
CONFIRM_ABOVE_MV = 5000
PROTOS = ("qc2", "qc3", "qc3+", "afc", "fcp", "scp", "vooc", "svooc", "svooc65", "ufcs", "vivo")
LAB_FAMILIES = frozenset(("accp", "afc", "cc", "dpdm", "fcp", "lcd", "pd", "pdstress", "qc2", "qc3", "qc3+", "scp", "ufcs", "vbus",
                          "vivo", "vooc"))
LAB_WORDS = frozenset(("dp", "dm", "sniff", "selftest"))   # parsed by the K2_LAB shell itself
TWIN_MAX = 12
TWIN_NAME_MAX = 24
# TwinOp of k2/core/shell.hpp
T_LIST, T_PREDICT, T_RUN, T_STATUS, T_LEARN, T_SNIFF, T_DELETE, T_RENAME, T_CANCEL, T_INLINE = range(10)

# remote ids and ops (include/k2/core/remote_proto.hpp)
GET_STATE, FC, PD_RESET, PD_TRIGGER_STATUS, STOP, MEMORY, CDC_STREAM, TWIN, DIAGNOSE = 0x03, 0x32, 0x42, 0x43, 0x4B, 0x36, 0x2C, 0x63, 0x72
ST_OK, ST_BUSY = 0, 4
FC_STATUS, FC_RESET, FC_TRIGGER, FC_VOOC, FC_SVOOC = 0, 1, 3, 4, 5
FC_CONFIRM = 1
VOOC_ROWS_PER_PAGE = 8
SVOOC_RUNNING = (1, 2, 3, 4, 5)   # svooc::Stage Wake..Exit: svooc_trig::running()
CDC_START, CDC_STOP, CDC_LOG = 1, 2, 3
TW_LIST, TW_GET, TW_PREDICT, TW_LEARN, TW_RENAME, TW_DELETE, TW_RUN, TW_STATUS, TW_RESULT, TW_CANCEL, TW_INLINE = (
    0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 11)
IQ_STATUS, IQ_START, IQ_ABORT, IQ_ANSWERS = 0, 1, 2, 3
IQ_DRY, IQ_CONFIRM, IQ_SPOOF = 1, 2, 4
TW_ERR_NOCAPS, TW_ERR_LEARN, TW_ERR_IQ_REFUSED = 8, 9, 10
LEARN_STORE = 4
DIAG_LINE_HEADER = 5
MAX_RSP = 58

# Names the firmware prints (pinned by tests/fixtures/shell_words.json "names").
FC_STATE = ["idle", "negotiating", "active", "failed"]
FC_LABEL = ["...", "NO INPUT", "NO QUICK", "DCP 5V", "QC3.0", "QC2.0 5V", "QC2.0 9V", "QC2.0 12V", "QC2.0 20V", "AFC FCP", "SCP",
            "APPLE 2.4A", "APPLE 2.1A", "APPLE 1.0A", "USB2.0 HI", "USB1.1 LOW", "SAM 2.0A", "VOOC WARP", "SVOOC", "PD PE", "PD MTK",
            "PD", "USB DATA", "PD?"]
NAMES = {}   # filled from the fixture by the tests only when a table here is missing an entry; see _names()


class RemoteFailed(Exception):
    pass


# ---- the parser (src/core/shell.cpp) -------------------------------------------------------------------------------------------

def feed(line):
    """Shell::feed over a typed line: control bytes and terminal key sequences dropped, backspace edits. -> (text, overflow)."""
    buf, overflow, esc = [], False, 0
    for c in line:
        u = ord(c)
        if esc:
            if esc == 1:
                esc = 2 if c == "[" else 3 if c == "O" else 0
            elif esc == 3 or u < 0x20 or u > 0x3F:
                esc = 0
            continue
        if u == 0x1B:
            esc = 1
            continue
        if c in "\b\x7f":
            if buf and not overflow:
                buf.pop()
            continue
        if u < 0x20:
            continue
        if len(buf) == LINE_MAX:
            overflow = True
        elif not overflow:
            buf.append(c)
    return "".join(buf), overflow


def _lower(s):
    return "".join(chr(ord(c) + 32) if "A" <= c <= "Z" else c for c in s)


def _same(a, b):
    return _lower(a) == b


def _number(s, lo=None, hi=None):
    if not s or len(s) > 6 or any(c < "0" or c > "9" for c in s):
        return None
    v = int(s)
    if lo is not None and not lo <= v <= hi:
        return None
    return v


def _err(why):
    return f"err: {why}\r\n"


def _trailing_confirm(t, first):
    """-> confirm flag, or None when something else follows."""
    if len(t) == first:
        return False
    if len(t) == first + 1 and _same(t[first], "confirm"):
        return True
    return None


def _cmd_fc(t):
    n = len(t)
    if n >= 2 and _same(t[1], "reset") and (n == 2 or (n == 3 and _same(t[2], "--json"))):
        return "", "fcreset;"
    if n >= 2 and _same(t[1], "vooc"):
        if n == 2:
            return "", "vooc2;"
        if n == 3 and _same(t[2], "on"):
            return "", "vooc1;"
        if n == 3 and _same(t[2], "off"):
            return "", "vooc0;"
        return _err("usage: fc vooc [on|off]"), ""
    if n < 4 or not _same(t[1], "trigger"):
        return _err("usage: fc trigger <proto> <mV> [confirm] | fc reset"), ""
    proto = next((i for i, p in enumerate(PROTOS) if _same(t[2], p)), None)
    if proto is None:
        return _err("unknown protocol"), ""
    mv = _number(t[3], 1, MAX_MV)
    if mv is None:
        return _err("mV must be 1..48000"), ""
    confirm = _trailing_confirm(t, 4)
    if confirm is None:
        return _err("unexpected argument"), ""
    if mv > CONFIRM_ABOVE_MV and not confirm:
        return _err("above 5000 mV needs a trailing confirm"), ""
    return "", f"fc{proto},{mv}{'c' if confirm else ''};"


def _cmd_trace(t):
    n = len(t)
    if n == 2 and _same(t[1], "stream"):
        return "", "trace1;"
    if n == 3 and _same(t[1], "stream") and _same(t[2], "all"):
        return "", "trace2;"
    if n == 2 and _same(t[1], "stop"):
        return "", "trace0;"
    return _err("usage: trace stream [all] | trace stop"), ""


STREAM_USAGE = "usage: stream on [log|trace|power[=1..100 Hz]|run|all] [old] | stream off"
STREAM_KINDS = (("log", 1), ("trace", 2), ("run", 8), ("all", 15), ("power", 4))


def _cmd_stream(t):
    n = len(t)
    if n == 2 and _same(t[1], "off"):
        return "", "stream0,0;"
    if n < 2 or not _same(t[1], "on"):
        return _err(STREAM_USAGE), ""
    mask = named = hz = 0
    history = False
    for w in t[2:]:
        if _same(w, "old"):
            if history:
                return _err(STREAM_USAGE), ""
            history = True
            continue
        bit = next((b for name, b in STREAM_KINDS if _same(w, name)), 0)
        if not bit:
            v = _number(w[6:], 1, 100) if len(w) > 6 and _same(w[:6], "power=") else None
            if v is None:
                return _err(STREAM_USAGE), ""
            if hz:
                return _err(STREAM_USAGE), ""
            hz, mask = v, mask | 4
            continue
        if named & bit:
            return _err(STREAM_USAGE), ""
        named |= bit
        mask |= bit
    return "", f"stream{mask or 15},{hz}{',old' if history else ''};"


def _twin(op, seq=0, all_=False, confirm=False, dry=False, spoof=None, name=""):
    s = f"twin{op},{seq}" + (",all" if all_ else "") + (",c" if confirm else "") + (",dry" if dry else "")
    if spoof:
        s += f",spoof{spoof[0]}:{spoof[1]}"
    return s + f",'{name}';"


TWIN_USAGE = ("usage: twin list | predict [n|all] | run [n|all] confirm | status | cancel | learn identify|sniff [dry] [name] | "
              "learn inline confirm [spoof lib|builtin n] [dry] [name] | rename n name | delete n confirm")
TWIN_INLINE_USAGE = "usage: twin learn inline confirm [spoof lib|builtin <n>] [dry] [name]"


def _cmd_twin(t, rest):
    """`rest(i)` = the typed line from token i to the end of the last token, or None."""
    n = len(t)
    if n < 2:
        return _err(TWIN_USAGE), ""
    s = t[1]
    for word, op in (("list", T_LIST), ("status", T_STATUS), ("cancel", T_CANCEL)):
        if _same(s, word) and n == 2:
            return "", _twin(op)
    seq = lambda w: _number(w, 1, TWIN_MAX)  # noqa: E731
    if _same(s, "predict"):
        if n == 2 or (n == 3 and _same(t[2], "all")):
            return "", _twin(T_PREDICT, all_=True)
        if n != 3 or seq(t[2]) is None:
            return _err("usage: twin predict [1..12|all]"), ""
        return "", _twin(T_PREDICT, seq(t[2]))
    if _same(s, "run"):
        i, k, all_ = 2, 0, False
        if n > i and _same(t[i], "all"):
            all_, i = True, i + 1
        elif n > i and not _same(t[i], "confirm"):
            if seq(t[i]) is None:
                return _err("usage: twin run [1..12|all] confirm"), ""
            k, i = seq(t[i]), i + 1
        else:
            all_ = True
        if n == i:
            return _err("a live run negotiates with the charger and needs a trailing confirm"), ""
        if n != i + 1 or not _same(t[i], "confirm"):
            return _err("usage: twin run [1..12|all] confirm"), ""
        return "", _twin(T_RUN, k, all_, True)
    if _same(s, "learn"):
        if n < 3:
            return _err(TWIN_USAGE), ""
        i, confirm, spoof, dry, name = 3, False, None, False, ""
        if _same(t[2], "identify"):
            op = T_LEARN
        elif _same(t[2], "sniff"):
            op = T_SNIFF
        elif _same(t[2], "inline"):
            op = T_INLINE
            if n == i or not _same(t[i], "confirm"):
                return _err("an inline interrogation hard-resets the link twice: twin learn inline confirm [dry] [name]"), ""
            confirm, i = True, i + 1
            if n > i and _same(t[i], "spoof"):
                ident = _number(t[i + 2]) if n >= i + 3 else None
                if n < i + 3 or ident is None or ident > 0xFFFF or (_same(t[i + 1], "lib") and ident == 0):
                    return _err(TWIN_INLINE_USAGE), ""
                if _same(t[i + 1], "lib"):
                    kind = 1
                elif not _same(t[i + 1], "builtin"):
                    return _err(TWIN_INLINE_USAGE), ""
                else:
                    kind = 0
                spoof, i = (kind, ident), i + 3
        else:
            return _err("usage: twin learn identify|sniff|inline [confirm] [dry] [name]"), ""
        if n > i and _same(t[i], "dry"):
            dry, i = True, i + 1
        if n > i:
            name = rest(i)
            if name is None or len(name) > TWIN_NAME_MAX:
                return _err("name is at most 24 characters"), ""
        return "", _twin(op, confirm=confirm, dry=dry, spoof=spoof, name=name)
    if _same(s, "rename"):
        if n < 4 or seq(t[2]) is None:
            return _err("usage: twin rename 1..12 <name>"), ""
        name = rest(3)
        if name is None or len(name) > TWIN_NAME_MAX:
            return _err("name is at most 24 characters"), ""
        return "", _twin(T_RENAME, seq(t[2]), name=name)
    if _same(s, "delete"):
        if n < 3 or seq(t[2]) is None or n > 4:
            return _err("usage: twin delete 1..12 confirm"), ""
        if n == 3:
            return _err("a delete needs a trailing confirm"), ""
        if not _same(t[3], "confirm"):
            return _err("usage: twin delete 1..12 confirm"), ""
        return "", _twin(T_DELETE, seq(t[2]), confirm=True)
    return _err(TWIN_USAGE), ""


def _split(line):
    """Shell's split(): tokens and their start offsets; overflow past 12 tokens."""
    toks, starts, i = [], [], 0
    while i < len(line):
        while i < len(line) and line[i] in " \t":
            i += 1
        if i >= len(line):
            break
        start = i
        while i < len(line) and line[i] not in " \t":
            i += 1
        if len(toks) == MAX_TOKENS:
            return toks, starts, True
        toks.append(line[start:i])
        starts.append(start)
    return toks, starts, False


def lab_routed(t):
    """The line belongs to the CDC shell of a K2_LAB build: sent there whole, unparsed (that shell answers its own errors)."""
    c = t[0]
    if any(_same(c, w) for w in LAB_WORDS) or c in LAB_FAMILIES and not (c == "pd" and len(t) > 1 and _same(t[1], "reset")):
        return True
    if len(t) > 1 and (_same(c, "cc") and _same(t[1], "open") or _same(c, "pd") and (_same(t[1], "silent") or _same(t[1], "rescan"))):
        return True
    return False


def parse(typed):
    """One typed line -> (text the parser itself writes, action). action "" = nothing to do, LAB = send the line to CDC."""
    line, overflow = feed(typed)
    if overflow:
        return _err("line too long"), ""
    t, starts, over = _split(line)
    if not t:
        return "", ""
    if over:
        return _err("too many arguments"), ""
    n, c = len(t), t[0]

    def rest(i):
        if n <= i:
            return None
        return line[starts[i]:starts[-1] + len(t[-1])]

    if _same(c, "help"):
        return HELP, ""
    if _same(c, "state"):
        return "", "state;"
    if _same(c, "stop"):
        return (_err("usage: stop"), "") if n != 1 else ("", "stop;")
    if _same(c, "log"):
        if n == 2 and (_same(t[1], "on") or _same(t[1], "off")):
            return "", "log1;" if _same(t[1], "on") else "log0;"
        return _err("usage: log on|off"), ""
    if lab_routed(t):
        return "", LAB
    if _same(c, "pd") and n > 1 and _same(t[1], "reset"):
        return ("", "pdreset;") if n == 2 else (_err("usage: pd silent <s> | reset | rescan"), "")
    if _same(c, "fc"):
        return _cmd_fc(t)
    if _same(c, "trace"):
        return _cmd_trace(t)
    if _same(c, "stream"):
        return _cmd_stream(t)
    if _same(c, "twin"):
        return _cmd_twin(t, rest)
    for word in ("diag", "mem"):
        if _same(c, word):
            return (_err(f"usage: {word}"), "") if n != 1 else ("", f"{word};")
    return _err("unknown command (help)"), ""


# ---- the printers (src/core/shell_hw.cpp of the base) over remote replies --------------------------------------------------------
FC_FAIL = ["none", "need confirm", "over limit", "no power monitor", "busy", "unsupported", "no handshake", "no response",
           "voltage not reached", "overvoltage", "source lost", "aborted", "PD or load active", "no answer", "handshake ok", "detected",
           "acked, no change", "set not taken", "no VBUS", "no ready answer"]
IQ_PHASE = ["idle", "reset", "sniff", "settle", "ask", "reset back", "sniff back", "done", "aborted"]
IQ_WHY = ["none", "stopped", "detached", "inline link lost", "no renegotiation", "too many resets", "time limit",
          "charger resets when asked", "charger restarts when asked"]
IQ_MATCH = ["unknown", "same contract", "contract changed", "no contract after the reset"]
IQ_REFUSAL = ["started", "another PD tool is running", "no CC line attached", "no device inline", "a test or trigger owns the ports",
              "the K2 holds its own contract", "the K2 runs on this VBUS", "needs the confirm", "the spoof target is unknown"]
TWIN_ERR = ["ok", "library full", "invalid twin", "no such twin", "flash error", "name in use", "storage full"]
LEARN = ["ok", "no identify", "not inline", "nothing sniffed", "not stored"]
LIVE_REFUSAL = ["ok", "confirm needed", "busy", "link inline", "no power monitor", "no charger", "no twins"]
LIVE_REASON = ["done", "cancelled", "ports taken", "no offer"]
LIVE_SKIP = ["", "nothing usable", "above the monitor ceiling", "request not buildable", "twin unreadable"]
SVOOC_LOCK = "busy (SuperVOOC trigger running)"


def _name(table, i):
    return table[i] if i < len(table) else "?"


def _ok_line(why=None):
    return _err(why) if why else "ok\r\n"


def _u16(b, o):
    return int.from_bytes(b[o:o + 2], "little")


def _u32(b, o):
    return int.from_bytes(b[o:o + 4], "little")


def _i32(b, o):
    return int.from_bytes(b[o:o + 4], "little", signed=True)


class _Remote:
    def __init__(self, call):
        self.call = call

    def req(self, cmd, payload=b"", ok=(ST_OK,)):
        status, rsp = self.call(cmd, bytes(payload))
        if status not in ok:
            raise RemoteFailed(f"remote 0x{cmd:02X} answered status {status}")
        return status, bytes(rsp)

    def ok(self, cmd, payload=b""):
        return self.req(cmd, payload)[1]


def _state(r):
    s = r.ok(GET_STATE)
    f = r.ok(FC, [FC_STATUS])
    t = r.ok(PD_TRIGGER_STATUS)
    out = f"V={_i32(s, 8)}mV I={_i32(s, 12)}mA" if s[6] else "V=n/a I=n/a"
    if s[37] & 1:
        out += f" dp={_u16(s, 24)} dm={_u16(s, 26)} cc1={_u16(s, 28)} cc2={_u16(s, 30)}"
    else:
        out += " dp=n/a dm=n/a cc1=n/a cc2=n/a"
    out += f" fc={_name(FC_LABEL, s[36])} trig={_name(FC_STATE, f[0])} pd={s[3] if s[4] else 0}pdo"
    if len(t) >= 32 and t[27]:
        out += f" {_u16(t, 28)}mV/{_u16(t, 30)}mA"
    return out + "\r\n"


def _stop(r):
    s = r.ok(STOP)
    return f"stop active={s[0]} vbus={_i32(s, 1)} fc_release_busy={1 if s[5] else 0} raw=0\r\n" + _ok_line()


def _pd_reset(r):
    status, _ = r.req(PD_RESET, b"", ok=range(256))
    return _ok_line(None if status == ST_OK else "refused (sink attached or busy)")


def _svooc_running(r):
    v = r.ok(FC, [FC_SVOOC, 0, 0])
    return bool(v) and v[0] in SVOOC_RUNNING


def _fc_trigger(r, proto, mv, confirm):
    status, _ = r.req(FC, [FC_TRIGGER, proto, mv & 255, mv >> 8, FC_CONFIRM if confirm else 0], ok=range(256))
    if status == ST_OK:
        return _ok_line()
    if status == ST_BUSY:
        return _ok_line(SVOOC_LOCK if _svooc_running(r) else "busy")
    fail = r.ok(FC, [FC_STATUS])[2]
    return _ok_line(_name(FC_FAIL, fail) if fail else "refused")


def _vooc(r, mode):
    status, p = r.req(FC, [FC_VOOC, 0] + ([] if mode == 2 else [mode]), ok=(ST_OK, ST_BUSY))
    if status == ST_BUSY:
        return _ok_line(SVOOC_LOCK)
    flags = p[0]
    sessions, wakes, partials = _u16(p, 1), _u16(p, 3), _u16(p, 5)
    edges, frames, pairs = _u32(p, 7), _u32(p, 11), _u32(p, 15)
    hs_pairs, ident, ident_reply = p[19], p[20], _u16(p, 21)
    r82_last, r82_min, r82_max, r82_n = _u16(p, 23), _u16(p, 25), _u16(p, 27), _u16(p, 29)
    p82_last, p82_mean, p82_n = _u32(p, 31), _u32(p, 35), _u16(p, 39)
    ncmds, other = p[41], _u16(p, 42)
    storms, s_edges, s_ms, retry = _u16(p, 44), _u16(p, 46), _u16(p, 48), _u32(p, 50)
    stall_cmd, stall_n = p[54], _u16(p, 55)
    out = (f"vooc {'on' if flags & 1 else 'off'} {'running' if flags & 2 else 'idle'} sessions={sessions} active={(flags >> 2) & 1} "
           f"wakes={wakes} partials={partials} edges={edges} frames={frames}\r\n")
    out += (f"vooc hs={(flags >> 3) & 1}/{hs_pairs} ident=0x{ident:02X}/0x{ident_reply:03X} pairs={pairs} r82=0x{r82_last:03X} "
            f"min=0x{r82_min:03X} max=0x{r82_max:03X} n={r82_n} p82_us={p82_last}/{p82_mean} n={p82_n}\r\n")
    out += f"vooc guard {'paused' if flags & 16 else 'ok'} storms={storms} last={s_edges}/{s_ms}ms retry_ms={retry}\r\n"
    page = 1
    shown = 0
    while shown < ncmds:
        rows = r.ok(FC, [FC_VOOC, page])
        if not rows or rows[0] == 0:
            break
        for i in range(rows[0]):
            o = 1 + 5 * i
            out += f"vooc cmd 0x{rows[o]:02X} n={_u16(rows, o + 1)} last=0x{_u16(rows, o + 3):03X}\r\n"
        shown += rows[0]
        page += 1
    if other:
        out += f"vooc other={other} (table full)\r\n"
    if flags & 32:
        out += f"vooc stalled on 0x{stall_cmd:02X}, {stall_n} silent replies\r\n"
    return out + _ok_line()


def _diag(r):
    s = r.ok(DIAGNOSE, [0])
    if s[0] == 0:
        return "no PD session yet\r\n"
    dur = _u32(s, 12)
    out = f"session {'open' if s[0] == 1 else 'last'}, {dur // 1000}.{dur % 1000 // 100} s, {_u16(s, 6)} finished\r\n"
    for i in range(s[5]):
        text, off, kind, sev = b"", 0, 0, 3
        while True:
            p = r.ok(DIAGNOSE, [1, i, off])
            kind, sev, length = p[1], p[2], p[4]
            chunk = p[DIAG_LINE_HEADER:]
            text += chunk
            off += len(chunk)
            if not chunk or off >= length:
                break
        if length == 0 and not text:
            continue
        tag = "" if kind != 1 else "FAIL " if sev == 0 else "WARN " if sev == 1 else "     "
        out += ("      " if kind == 2 else "  ") + tag + text.decode("utf-8", "replace") + "\r\n"
    return out


MEM_LABELS = ["Stack now", "Stack low", "IRQ low", "RAM static", "FS used", "FS free", "Image", "Image free", "Heap"]


def _kb1(b):
    t = (b * 10 + 512) // 1024
    return f"{t // 10}.{t % 10}"


def _mem(r):
    p = r.ok(MEMORY)
    ram_total, ram_static, _psp_size, psp_now, psp_low, _msp_size, msp_low, fs_blocks, fs_used, image, flash = (
        struct.unpack_from("<11I", p, 0))
    block = _u16(p, 44)
    fs_valid, ok = bool(p[46] & 1), bool(p[46] & 2)
    fs_free = fs_blocks - fs_used if fs_blocks > fs_used else 0
    image_free = flash - image if flash > image else 0
    rows = [f"{psp_now} B", f"{psp_low} B", f"{msp_low} B", f"{_kb1(ram_static)} of {_kb1(ram_total)} KB",
            f"{fs_used * block // 1024} KB ({fs_used} blk)", f"{fs_free * block // 1024} KB ({fs_free} blk)", f"{_kb1(image)} KB",
            f"{_kb1(image_free)} KB"]
    out = ""
    for i, label in enumerate(MEM_LABELS):
        if i == 8:
            v = "none"
        elif not ok or (i in (4, 5) and not fs_valid):
            v = "--"
        else:
            v = rows[i]
        out += f"{label} {v}\r\n"
    return out


CDC_ERR_TEXT = {1: "the CDC port is not open (the stream and the log flow there)", 2: "already streaming (stream off first)",
                3: "no stream running"}


def _cdc(r, payload):
    p = r.ok(CDC_STREAM, payload)
    return _ok_line(CDC_ERR_TEXT.get(p[0], f"error {p[0]}") if p[0] else None)


# ---- twins ---------------------------------------------------------------------------------------------------------------------

def _twin_get(r, seq):
    """The record as twin_proto.decode_record reads it, or None (missing or unreadable): storage::twin_get."""
    import twin_proto
    raw, part = b"", 0
    while True:
        p = r.ok(TWIN, [TW_GET, seq, part])
        if not p or p[0]:
            return None
        _, _, parts, data = twin_proto.chunk_info(p)
        raw += data
        part += 1
        if part >= parts:
            break
    try:
        return twin_proto.decode_record(raw)
    except twin_proto.BadRecord:
        return None


def _twin_predict(r, seq):
    import twin_proto
    p = r.ok(TWIN, [TW_PREDICT, seq])
    if p and p[0] == TW_ERR_NOCAPS:
        return None
    return twin_proto.decode_predict(p)


def _vid_pid(vid, pid):
    """An identity that is none (pd::real_vid) prints as k2_remote prints it, never as zeros."""
    return f"vid={vid:04X} pid={pid:04X}" if vid not in (0, 0xFFFF) else "vid=none pid=none"


def _twin_line(seq, t, o, predict_it):
    name = t["name"]
    if not predict_it:
        return f"#{seq} {name}  {_vid_pid(t['vid'], t['pid'])} pdos={len(t['pdos'])}\r\n"
    if o is None:
        return f"#{seq} {name}  no charger list\r\n"
    if o["kind"] == "none":
        return f"#{seq} {name}  {o['summary']}\r\n"
    return (f"#{seq} {name}  {o['summary']}  {o['note']}  pos {o['pos']} {o['mv']}mV {o['ma']}mA"
            f"{' mismatch' if o['mismatch'] else ''}\r\n")


def _twin_numbers(r):
    p = r.ok(TWIN, [TW_LIST])
    return list(p[2:2 + p[1]])


def _twin_list(r, predict, seq, all_):
    seqs = _twin_numbers(r)
    if not seqs:
        return "no twins saved\r\n" + _ok_line()
    out, shown = "", False
    for s in seqs:
        if predict and not all_ and s != seq:
            continue
        t = _twin_get(r, s)
        if t is None:
            continue
        out += _twin_line(s, t, _twin_predict(r, s) if predict else None, predict)
        shown = True
    return out + _ok_line(None if shown else TWIN_ERR[3])


def _twin_status(r):
    import twin_proto
    s = r.ok(TWIN, [TW_STATUS])
    running, reason, count, done, current, restoring, mask = bool(s[1]), s[2], s[3], s[4], s[5], bool(s[6]), _u16(s, 7)
    waking = len(s) >= 10 and bool(s[9])
    out = (f"twin {'running' if running else 'idle'} {done}/{count} current={current} reason={_name(LIVE_REASON, reason)}"
           f"{' restoring' if restoring else ''}{' waking' if waking else ''}\r\n")
    for seq in range(1, TWIN_MAX + 1):
        if not mask >> (seq - 1) & 1:
            continue
        sl = r.ok(TWIN, [TW_RESULT, seq])
        verdict, skip, mv = sl[2], sl[3], _u16(sl, 4)
        if verdict == 0:
            continue
        t = _twin_get(r, seq)
        if t is None:
            continue
        o = _twin_predict(r, seq) or {"kind": "none", "mw": 0, "want_mw": 0, "mv": 0, "observed": False}
        proof = twin_proto.proof(_name(twin_proto.VERDICTS, verdict), mv, o)
        out += f"#{seq} {t['name']}  {proof}{'  ' if skip else ''}{_name(LIVE_SKIP, skip)}\r\n"
    q = r.ok(TWIN, [TW_INLINE, IQ_STATUS])
    phase = q[5]
    if phase != 0:
        out += (f"inline {_name(IQ_PHASE, phase)} why={_name(IQ_WHY, q[7])} {_name(IQ_MATCH, q[8])} vid={_u16(q, 19):04X} "
                f"pdos={q[25]} asked={q[10]:02X} ok={q[11]:02X} ref={q[12]:02X} sil={q[13]:02X} late={q[50]:02X} sent={q[14]} "
                f"rst={q[16]}/{q[17]}\r\n")
        if q[54]:
            a = r.ok(TWIN, [TW_INLINE, IQ_ANSWERS, 4])
            for i in range(a[3]):
                out += f"inline epr pdo{i + 1} {_u32(a, 5 + 4 * i):08X}\r\n"
        flags = q[51]
        if flags & 1:
            out += f"inline spoof q={q[52]} r={q[53]}{' real-emk' if flags & 4 else ''}\r\n"
        first, second = (q[31], q[32], _u32(q, 33)), (q[37], q[38], _u32(q, 39))
        if first[0] or second[0]:
            same = first[0] == second[0] and first[1] == second[1] and first[2] == second[2]   # pd::same_contract
            out += f"inline contract {first[1]}:{first[2]:08X} -> {second[1]}:{second[2]:08X} {'same' if same else 'changed'}\r\n"
        if q[4]:
            out += (f"inline learn {_name(LEARN, q[43])} #{q[45]}{' updated' if q[46] else ''}"
                    f"{' (dry)' if flags & 8 else ''}\r\n")
    return out + _ok_line()


def _busy(status, p):
    return status == ST_BUSY and p[:1] == bytes([7])


def _twin_learn(r, op, dry, name):
    status, p = r.req(TWIN, bytes([TW_LEARN, 0 if op == T_LEARN else 1, 1 if dry else 0]) + name.encode(), ok=(ST_OK, ST_BUSY))
    if _busy(status, p):
        return _ok_line("busy")
    if p[0] == TW_ERR_LEARN:
        return _ok_line(_name(LEARN, p[1]))
    if p[0]:
        return _ok_line(_name(TWIN_ERR, p[0]))
    learned = p[11:].decode("utf-8", "replace")
    return (f"twin {'learned (dry, not saved)' if dry else 'saved'} #{p[2]} {learned} {_vid_pid(_u16(p, 5), _u16(p, 7))} "
            f"pdos={p[9]}{' updated' if p[3] else ''}{' unchanged' if p[4] else ''}\r\n") + _ok_line()


def _twin_inline(r, dry, spoof, name):
    flags = IQ_CONFIRM | (IQ_DRY if dry else 0) | (IQ_SPOOF if spoof else 0)
    head = bytes([TW_INLINE, IQ_START, flags]) + (bytes([spoof[0], spoof[1] & 255, spoof[1] >> 8]) if spoof else b"")
    status, p = r.req(TWIN, head + name.encode(), ok=(ST_OK, ST_BUSY))
    if _busy(status, p):
        return _ok_line("busy")
    if p[0] == TW_ERR_IQ_REFUSED:
        return _ok_line(_name(IQ_REFUSAL, p[2]))
    return (f"twin inline started{' dry' if dry else ''}{' with a cable spoof' if spoof else ''} "
            f"(twin status follows it, twin cancel stops it)\r\n") + _ok_line()


def _twin_run(r, seq, all_):
    if not all_:
        if _twin_get(r, seq) is None:
            return _ok_line(TWIN_ERR[3])
    status, p = r.req(TWIN, [TW_RUN, 1] + ([0] if all_ else [1, seq]), ok=(ST_OK, ST_BUSY))
    if _busy(status, p):
        return _ok_line("busy")
    if p[0]:
        return _ok_line(_name(LIVE_REFUSAL, p[0]))
    return f"twin run started n={p[1]} (twin status for the verdicts)\r\n" + _ok_line()


def _twin_write(r, payload):
    status, p = r.req(TWIN, payload, ok=(ST_OK, ST_BUSY))
    if _busy(status, p):
        return _ok_line("busy")
    return _ok_line(_name(TWIN_ERR, p[0]) if p[0] else None)


def _twin_run_action(r, a):
    op, seq, all_, dry, spoof, name = a["op"], a["seq"], a["all"], a["dry"], a["spoof"], a["name"]
    if op in (T_LIST, T_PREDICT):
        return _twin_list(r, op == T_PREDICT, seq, all_)
    if op == T_STATUS:
        return _twin_status(r)
    if op == T_CANCEL:
        was = r.ok(TWIN, [TW_CANCEL])[1]
        was_iq = r.ok(TWIN, [TW_INLINE, IQ_ABORT])[2]
        return f"twin cancelled was_running={1 if was or was_iq else 0}\r\n" + _ok_line()
    if op == T_RUN:
        return _twin_run(r, seq, all_)
    if op in (T_LEARN, T_SNIFF):
        return _twin_learn(r, op, dry, name)
    if op == T_INLINE:
        return _twin_inline(r, dry, spoof, name)
    if op == T_RENAME:
        return _twin_write(r, bytes([TW_RENAME, seq]) + name.encode())
    if op == T_DELETE:
        return _twin_write(r, [TW_DELETE, seq, 1])
    return _ok_line("?")


def decode_action(action):
    """An action string of parse() -> (word, args)."""
    import re
    a = action.rstrip(";")
    m = re.fullmatch(r"twin(\d+),(\d+)((?:,all)?)((?:,c)?)((?:,dry)?)(?:,spoof(\d+):(\d+))?,'(.*)'", a, re.S)
    if m:
        return "twin", {"op": int(m[1]), "seq": int(m[2]), "all": bool(m[3]), "confirm": bool(m[4]), "dry": bool(m[5]),
                        "spoof": (int(m[6]), int(m[7])) if m[6] else None, "name": m[8]}
    m = re.fullmatch(r"fc(\d+),(\d+)(c?)", a)
    if m:
        return "fc", (int(m[1]), int(m[2]), bool(m[3]))
    m = re.fullmatch(r"stream(\d+),(\d+)(,old)?", a)
    if m:
        return "stream", (int(m[1]), int(m[2]), bool(m[3]))
    m = re.fullmatch(r"(vooc|log|trace)(\d)", a)
    if m:
        return m[1], int(m[2])
    return a, None


def run(action, call):
    """The text the firmware's shell printed for this action, from remote requests through call(cmd, payload)."""
    r = _Remote(call)
    word, a = decode_action(action)
    if word == "state":
        return _state(r)
    if word == "stop":
        return _stop(r)
    if word == "pdreset":
        return _pd_reset(r)
    if word == "fcreset":
        r.req(FC, [FC_RESET], ok=range(256))
        return _ok_line()
    if word == "fc":
        return _fc_trigger(r, *a)
    if word == "vooc":
        return _vooc(r, a)
    if word == "diag":
        return _diag(r)
    if word == "mem":
        return _mem(r)
    if word == "log":
        return _cdc(r, [CDC_LOG, a])
    if word == "stream":
        mask, hz, old = a
        return _cdc(r, [CDC_STOP] if mask == 0 else [CDC_START, mask, hz & 255, hz >> 8, 1 if old else 0])
    if word == "trace":
        return _cdc(r, [CDC_STOP] if a == 0 else [CDC_START, 2, 0, 0, 1 if a == 2 else 0])
    if word == "twin":
        return _twin_run_action(r, a)
    raise ValueError(f"not a host shell action: {action!r}")


def word(line, call):
    """parse() then run(): the whole text for one typed line, or None when it belongs to the CDC shell (LAB)."""
    out, action = parse(line)
    if action == LAB:
        return None
    return out + (run(action, call) if action else "")


# The actions after which the dispatcher arms the dead-man lease (fc above 5 V, twin run): k2sh keeps the lease alive after these.
def arms_lease(action):
    w, a = decode_action(action)
    return w == "fc" and a[1] > CONFIRM_ABOVE_MV or (w == "twin" and a["op"] == T_RUN)   # the dispatcher arms on these only
