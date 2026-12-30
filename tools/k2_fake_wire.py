#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""A frame-level fake K2 for tools/k2_web_relay.py --fake: the same write(frame) / read(timeout_ms) / close() as the HID
transport, answering 64-byte request frames with response frames, so the page's real Link and decoders run end to end.

Answers PING, GET_STATE (the 24-byte power block), EVENTS (arm, keepalive, off; a pushed A8 4B 01 report on every change)
and CARDS from the K2's own recorded answers for one card (tests/fixtures/k2raw_card1_140w.json: list, get, tag, steps,
deep, prov, ident). With answers=NAME also what a charger answered (PD_REREAD ops 0, 9, 10 and UFCS op 7), from the vectors of
tests/fixtures/charger_answers.txt. RENAME changes the card's name and pushes a cards event, as the firmware does. Every other command
gets UNKNOWN_CMD and is counted in `unanswered`, so a test sees what the page asked that the fake cannot answer.
No hid import, no device lock: it never touches a real K2.
"""
import collections
import json
import re
import threading
from pathlib import Path

FRAME = 64
CMD_PING, CMD_GET_STATE, CMD_EVENTS, CMD_PD_REREAD, CMD_UFCS, CMD_CARDS = 0x01, 0x03, 0x10, 0x47, 0x52, 0x62
ST_OK, ST_UNKNOWN, ST_BAD_LENGTH = 0, 1, 2
CARD_NAME_AT, CARD_NAME_LEN, CHUNK = 34, 20, 48
NAME_RE = re.compile(r"^[A-Za-z0-9 ._-]{1,20}$")
BIT_CARDS = 1
DEFAULT_FIXTURE = Path(__file__).resolve().parent.parent / "tests/fixtures/k2raw_card1_140w.json"
ANSWERS_FIXTURE = DEFAULT_FIXTURE.parent / "charger_answers.txt"


def answer_vectors(path=ANSWERS_FIXTURE):
    """{(name, "pd" | "ufcs"): (reply bytes, what a decoder must read from it)}"""
    rows = (ln.split(" ", 3) for ln in Path(path).read_text().splitlines() if ln and ln[0] != "#")
    return {(name, kind): (bytes.fromhex(raw), json.loads(want)) for name, kind, raw, want in rows}


def response(cmd, seq, status, payload=b""):
    return (bytes([0xA6, 0x4B, cmd, seq, status, len(payload)]) + bytes(payload)).ljust(FRAME, b"\0")


def event(seq, mask):
    return bytes([0xA8, 0x4B, 1, seq & 255, 0, 1, mask]).ljust(FRAME, b"\0")


class FakeK2:
    """vbus_mv / current_ma: the live values GET_STATE reports. answers: a vector name, PD and UFCS apart as "name" or "pd,ufcs"."""

    def __init__(self, fixture=DEFAULT_FIXTURE, vbus_mv=5012, current_ma=1234, answers=None):
        pd, _, ufcs = (answers or "").partition(",")
        v = answer_vectors() if answers else {}
        self.pd_answers, self.ufcs_answers = (v[pd, "pd"][0], v[ufcs or pd, "ufcs"][0]) if answers else (None, None)
        self.asking = 0   # status reads left until an op 10 run is done
        d = json.loads(Path(fixture).read_text())
        self.no = d["no"]
        self.answers = {k: bytes.fromhex(v["ans"]) for k, v in d["answers"].items()}
        payload = b""
        for k in range(6):   # the card payload, chunk by chunk (GET: [err, chunk, bytes...])
            a = self.answers.get(f"98:01{self.no:02x}00{k:02x}")
            if a is None:
                break
            payload += a[2:]
        self.payload = bytearray(payload)
        self.vbus_mv, self.current_ma = vbus_mv, current_ma
        self.events_on, self.event_seq = False, 0
        self.unanswered = collections.Counter()
        self.requests = collections.Counter()
        self._out = collections.deque()
        self._cv = threading.Condition()
        self.closed = False

    # ---- transport face -------------------------------------------------------------------------------------------
    def write(self, frame):
        f = bytes(frame)
        if len(f) < 5 or f[:2] != b"\xA5\x4B":
            return len(f)
        cmd, seq, n = f[2], f[3], f[4]
        out = self._answer(cmd, seq, f[5:5 + n])
        with self._cv:
            self._out.extend(out)
            self._cv.notify_all()
        return len(f)

    def read(self, timeout_ms):
        with self._cv:
            if not self._out:
                self._cv.wait(timeout_ms / 1000)
            return self._out.popleft() if self._out else b""

    def close(self):
        self.closed = True

    # ---- the K2 side ----------------------------------------------------------------------------------------------
    def name(self):
        raw = bytes(self.payload[CARD_NAME_AT:CARD_NAME_AT + CARD_NAME_LEN])
        return raw.split(b"\0", 1)[0].decode("ascii", "replace")

    def change(self, mask):
        """A change event, pushed only while the events are armed (as the firmware)."""
        if not self.events_on:
            return []
        self.event_seq = (self.event_seq + 1) & 255
        return [event(self.event_seq, mask)]

    def push(self, mask):
        with self._cv:
            self._out.extend(self.change(mask))
            self._cv.notify_all()

    def _answer(self, cmd, seq, p):
        key = f"{cmd:02x}:{p[:1].hex()}"
        self.requests[key] += 1
        if cmd == CMD_PING:
            git = b"fakewire".ljust(24, b"\0")
            return [response(cmd, seq, ST_OK, bytes([1]) + (123456).to_bytes(4, "little") + git + b"1.0.0-fake")]
        if cmd == CMD_GET_STATE:
            if p:   # the parts: an older firmware's BadLength, which the page reads as "not there"
                self.unanswered[f"{cmd:02x}:{p[0]:02x}"] += 1
                return [response(cmd, seq, ST_BAD_LENGTH)]
            s = bytearray(24)
            s[0], s[1], s[3], s[4], s[6] = 0, 1, 1, 1, 1
            s[8:12] = self.vbus_mv.to_bytes(4, "little", signed=True)
            s[12:16] = self.current_ma.to_bytes(4, "little", signed=True)
            s[16:20] = (self.vbus_mv * self.current_ma // 1000).to_bytes(4, "little", signed=True)
            return [response(cmd, seq, ST_OK, bytes(s))]
        if cmd == CMD_EVENTS:
            op = p[0] if p else 0
            was = self.events_on
            if op == 1:
                self.events_on = True
            elif op == 2:
                self.events_on = False
            return [response(cmd, seq, ST_OK, bytes([int(self.events_on), self.event_seq, int(was), 0xFF]))]
        if cmd == CMD_CARDS:
            return self._cards(seq, p)
        if cmd == CMD_PD_REREAD and self.pd_answers and p and p[0] in (0, 9, 10):
            if p[0] == 9:
                return [response(cmd, seq, ST_OK, self.pd_answers[58 * p[1]:58 * p[1] + 58])]
            self.asking = 3 if p[0] == 10 else max(0, self.asking - 1)
            return [response(cmd, seq, ST_OK, bytes([1 if self.asking else 2, 0, 15, 15, 0, 1, 1, 1, 0]))]
        if cmd == CMD_UFCS and self.ufcs_answers and p[:1] == b"\x07":
            return [response(cmd, seq, ST_OK, self.ufcs_answers)]
        self.unanswered[key] += 1
        return [response(cmd, seq, ST_UNKNOWN)]

    def _cards(self, seq, p):
        op = p[0] if p else 0
        no = p[1] | p[2] << 8 if len(p) >= 3 else None
        if op == 0:   # LIST: [err, total, n, no u16 * n]
            off = p[1] if len(p) > 1 else 0
            n = 1 if off == 0 else 0
            return [response(CMD_CARDS, seq, ST_OK, bytes([0, 1, n]) + (self.no.to_bytes(2, "little") if n else b""))]
        if no is not None and no != self.no:
            return [response(CMD_CARDS, seq, ST_OK, bytes([2]))]   # NotFound
        if op == 1:   # GET chunk from the (renamable) payload
            k = p[3]
            at = k * CHUNK
            if at >= len(self.payload):
                return [response(CMD_CARDS, seq, ST_OK, bytes([1]))]   # Invalid past the end
            return [response(CMD_CARDS, seq, ST_OK, bytes([0, k]) + bytes(self.payload[at:at + CHUNK]))]
        if op == 2:   # RENAME: [err, no u16]
            name = bytes(p[3:]).decode("ascii", "replace")
            if not NAME_RE.match(name):
                return [response(CMD_CARDS, seq, ST_OK, bytes([1, p[1], p[2]]))]
            self.payload[CARD_NAME_AT:CARD_NAME_AT + CARD_NAME_LEN] = name.encode().ljust(CARD_NAME_LEN, b"\0")
            return [response(CMD_CARDS, seq, ST_OK, bytes([0, p[1], p[2]]))] + self.change(BIT_CARDS)
        a = self.answers.get(f"98:{bytes(p).hex()}")
        if a is not None:
            return [response(CMD_CARDS, seq, ST_OK, a)]
        self.unanswered[f"62:{op:02x}"] += 1
        return [response(CMD_CARDS, seq, ST_OK, bytes([2]))]   # NotFound: the K2 has no such part
