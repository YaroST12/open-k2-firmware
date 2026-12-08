#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""List and dump the report cards held in a K2 backup (a tools/k2_flasher.py backup zip, or its flash.bin).

Reads the ring-store era of the card store (firmware up to 1.0.3, 2026-11: report_card_store.cpp over k2/core/ringlog.hpp, sector
kind 'C'). Newer firmware keeps its cards in littlefs packed files: such a backup has no 'C' ring and the tool says so (exit 2).
Ring format (ringlog.hpp of that era): 2 KB sectors, a 12-byte header (u16 0x4C52 "RL", u8 kind, u8 version, u32 seq, u16 CRC of
bytes 0..7); records back to back: u16 0x4352 "RC", u8 type, 0xFF, u16 len, u16 ~len, u32 seq, the payload padded to even, then a
CRC-16/CCITT of bytes 2..end of the padded payload. A card record (type 1) is u32 stamp + the framed card (4-byte header, the
payload of report_card.decode, CRC) and, from card format 11, the Deep blob behind it; a Gone record (type 2) is the u32
fingerprint of a deleted card. The newest card record per fingerprint (highest stamp, then sequence) is the card, unless a later
Gone record removed it.

    python3 tools/backup_cards.py runs/K2_BACKUP_<version>_<time>.zip              # one line per card
    python3 tools/backup_cards.py <backup> --fp 16F36DAF [--history]               # that card as JSON (report_card.decode)
"""
import argparse
import json
import os
import struct
import sys
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import report_card  # noqa: E402

FLASH_BASE = 0x08000000
SECTOR = 0x800
SECTOR_MAGIC, RECORD_MAGIC = 0x4C52, 0x4352
SECTOR_HEADER = RECORD_HEADER = 12
CARD_KIND = ord("C")
REC_CARD, REC_GONE = 1, 2
STAMP = 4
FRAME_HEAD, FRAME_CRC = 4, 2           # report_card::encode_card: 0xA6, type, length, 0, payload, CRC-16
NO_RING = ("this backup has no ring card store (sector kind 'C'): newer firmware keeps its cards in littlefs, "
           "which this tool does not read")


class BackupError(Exception):
    pass


def crc16(data, crc=0xFFFF):
    """CRC-16/CCITT-FALSE, ringlog::crc16."""
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021 if crc & 0x8000 else crc << 1) & 0xFFFF
    return crc


def read_flash(path):
    """The flash image of a backup zip (its flash.bin) or of a bare .bin; the image starts at FLASH_BASE."""
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as z:
            if "flash.bin" not in z.namelist():
                raise BackupError(f"{path}: no flash.bin in the zip (a partial backup?)")
            return z.read("flash.bin")
    with open(path, "rb") as f:
        return f.read()


def sector_records(img, at):
    """(kind, seq, [record dicts]) of the ring sector at offset `at`, None when it is no valid ring sector header. A record whose
    len does not match ~len closes the sector (ringlog rule); a CRC mismatch is a torn record, kept with crc_ok False."""
    if at + SECTOR_HEADER > len(img):
        return None
    magic, kind, _ver, seq, hcrc = struct.unpack_from("<HBBIH", img, at)
    if magic != SECTOR_MAGIC or crc16(img[at:at + 8]) != hcrc:
        return None
    recs, o, end = [], at + SECTOR_HEADER, at + SECTOR
    while o + RECORD_HEADER <= end:
        m, typ, _ff, ln, nln, rseq = struct.unpack_from("<HBBHHI", img, o)
        if m != RECORD_MAGIC or (ln ^ 0xFFFF) != nln:
            break
        padded = (ln + 1) & ~1
        if o + RECORD_HEADER + padded + 2 > end:
            break
        body = img[o + 2:o + RECORD_HEADER + padded]
        (rcrc,) = struct.unpack_from("<H", img, o + RECORD_HEADER + padded)
        recs.append({"addr": FLASH_BASE + o, "type": typ, "seq": rseq, "crc_ok": crc16(body) == rcrc,
                     "payload": bytes(img[o + RECORD_HEADER:o + RECORD_HEADER + ln])})
        o += RECORD_HEADER + padded + 2
    return kind, seq, recs


def ring_records(img, kind=CARD_KIND):
    """Every CRC-checked record of the ring `kind`, oldest first (by record sequence)."""
    found, out = False, []
    for at in range(0, len(img) - SECTOR + 1, SECTOR):
        s = sector_records(img, at)
        if s is None or s[0] != kind:
            continue
        found = True
        out += [r for r in s[2] if r["crc_ok"]]
    if not found:
        raise BackupError(NO_RING)
    return sorted(out, key=lambda r: r["seq"])


def split_card(payload):
    """A card record's payload -> (stamp, card payload bytes, Deep blob bytes or b"")."""
    if len(payload) < STAMP + FRAME_HEAD + 144 + FRAME_CRC:
        raise BackupError(f"card record of {len(payload)} bytes is too short")
    stamp = struct.unpack_from("<I", payload)[0]
    frame = payload[STAMP:]
    n = frame[2]
    if frame[0] != 0xA6 or n < 144:
        raise BackupError("card record has no card frame")
    body = frame[FRAME_HEAD:FRAME_HEAD + n]
    if crc16(frame[:FRAME_HEAD + n]) != struct.unpack_from("<H", frame, FRAME_HEAD + n)[0]:
        raise BackupError("card frame CRC mismatch")
    rest = frame[FRAME_HEAD + n + FRAME_CRC:]
    return stamp, body, bytes(rest)


def cards(img, history=False):
    """{fp: [card versions, newest last]} of the card store; history=False keeps the newest only. Each version:
    {"addr", "seq", "stamp", "card" (report_card.decode), "payload" (hex), "deep" (hex of the Deep blob, or None)}."""
    live = {}
    for r in ring_records(img):
        if r["type"] == REC_GONE and len(r["payload"]) == 4:
            live.pop(struct.unpack_from("<I", r["payload"])[0], None)
            continue
        if r["type"] != REC_CARD:
            continue
        stamp, body, blob = split_card(r["payload"])
        card = report_card.decode(body)
        fp = int(card["fp"], 16)
        v = {"addr": f"0x{r['addr']:08X}", "seq": r["seq"], "stamp": stamp, "card": card, "payload": body.hex(),
             "deep": blob.hex() if blob else None}
        live.setdefault(fp, []).append(v)
    for fp, vs in live.items():
        vs.sort(key=lambda v: (v["stamp"], v["seq"]))
        if not history:
            live[fp] = vs[-1:]
    return live


def line(v):
    c = v["card"]
    return (f"#{c['no']:<3} {c['fp']}  {(c.get('name') or '-'):<20} runs {c.get('runs', 0):<3} {c.get('level', 'medium'):<6} "
            f"pdos {c.get('pdos', 0):<2} fw {c.get('fw', '?')}  {c.get('state', '')}{'  +Deep block' if v['deep'] else ''}  {v['addr']}")


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("backup", help="K2_BACKUP_*.zip or a flash.bin")
    p.add_argument("--fp", help="print that card (8 hex digits) as JSON")
    p.add_argument("--history", action="store_true", help="with --fp: every stored version, oldest first")
    a = p.parse_args(argv)
    try:
        live = cards(read_flash(a.backup), history=a.history)
    except (BackupError, report_card.BadCard, OSError, zipfile.BadZipFile) as e:
        print(f"{a.backup}: {e}", file=sys.stderr)
        return 2
    if a.fp:
        vs = live.get(int(a.fp, 16))
        if not vs:
            print(f"{a.backup}: no card {a.fp.upper()} in the store", file=sys.stderr)
            return 1
        print(json.dumps(vs if a.history else vs[-1], indent=1))
        return 0
    for _, vs in sorted(live.items(), key=lambda kv: kv[1][-1]["card"]["no"]):
        print(line(vs[-1]))
    print(f"{len(live)} card(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
