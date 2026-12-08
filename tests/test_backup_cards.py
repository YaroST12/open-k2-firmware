# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/backup_cards.py on a synthetic flash image: ring sectors built here from the sample card payload (no real backup bytes)."""
import io
import json
import struct
import sys
import tempfile
import unittest
import zipfile
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import backup_cards as bc  # noqa: E402

SAMPLE = bytes.fromhex((ROOT / "tests/fixtures/report_card_sample.hex").read_text().strip())   # a v4 payload, fp 1A2B3C4D


def payload(fp, runs=1):
    p = bytearray(SAMPLE)
    p[0:4] = struct.pack("<I", fp)
    return bytes(p)


def frame(body):
    head = bytes([0xA6, 4, len(body), 0]) + body
    return head + struct.pack("<H", bc.crc16(head))


def card_rec(stamp, fp, blob=b""):
    return bc.REC_CARD, struct.pack("<I", stamp) + frame(payload(fp)) + blob


def sector(kind, seq, recs, rseq0):
    s = bytearray(b"\xff" * bc.SECTOR)
    h = struct.pack("<HBBI", bc.SECTOR_MAGIC, kind, 1, seq)
    s[0:12] = h + struct.pack("<H", bc.crc16(h)) + b"\xff\xff"
    o = 12
    for i, (typ, pl) in enumerate(recs):
        ln = len(pl)
        padded = pl + (b"\xff" if ln & 1 else b"")
        head = struct.pack("<HBBHHI", bc.RECORD_MAGIC, typ, 0xFF, ln, ln ^ 0xFFFF, rseq0 + i)
        crc = bc.crc16(head[2:] + padded)
        rec = head + padded + struct.pack("<H", crc)
        s[o:o + len(rec)] = rec
        o += len(rec)
    return bytes(s)


A, B, C = 0x16F36DAF, 0x0BADF00D, 0x11223344
BLOB = bytes([20, 0]) + bytes(range(3))   # u16 nbits = 20, then 3 bytes: a well-formed Deep blob length


def image(with_ring=True, torn=False):
    img = bytearray(b"\xff" * 0x10000)
    if with_ring:
        img[0x2000:0x2800] = sector(ord("C"), 1, [card_rec(1, A), card_rec(2, B, BLOB), card_rec(3, A)], 1)
        s2 = bytearray(sector(ord("C"), 2, [(bc.REC_GONE, struct.pack("<I", B)), card_rec(4, C)], 4))
        if torn:
            s2[12 + 12] ^= 0xFF   # the Gone record's payload: its CRC no longer matches (a torn record, skipped)
        img[0x2800:0x3000] = s2
    img[0x3000:0x3800] = sector(ord("B"), 9, [(1, b"black box")], 1)   # another ring: never a card
    return bytes(img)


class BackupCards(unittest.TestCase):
    def test_newest_version_per_card_and_gone(self):
        live = bc.cards(image())
        self.assertEqual(sorted(live), sorted([A, C]), "B was removed by its Gone record")
        self.assertEqual(live[A][0]["stamp"], 3, "the newest stamp of A")
        self.assertEqual(live[A][0]["card"]["fp"], "16F36DAF")
        self.assertEqual(live[A][0]["card"], bc.report_card.decode(payload(A)))
        self.assertIsNone(live[A][0]["deep"])

    def test_history_keeps_every_version(self):
        self.assertEqual([v["stamp"] for v in bc.cards(image(), history=True)[A]], [1, 3])

    def test_deep_blob_and_torn_record(self):
        live = bc.cards(image(torn=True))
        self.assertIn(B, live, "a torn Gone record does not delete")
        self.assertEqual(live[B][0]["deep"], BLOB.hex(), "the Deep blob behind the card frame")

    def test_no_ring_is_an_error(self):
        with self.assertRaises(bc.BackupError) as e:
            bc.cards(image(with_ring=False))
        self.assertIn("littlefs", str(e.exception))

    def test_bad_frame_crc_is_refused(self):
        pl = bytearray(card_rec(1, A)[1])
        pl[10] ^= 1
        with self.assertRaises(bc.BackupError):
            bc.split_card(bytes(pl))

    def test_cli_on_a_zip(self):
        with tempfile.TemporaryDirectory() as td:
            z = Path(td) / "K2_BACKUP_test.zip"
            with zipfile.ZipFile(z, "w") as f:
                f.writestr("flash.bin", image())
            out = io.StringIO()
            with redirect_stdout(out):
                self.assertEqual(bc.main([str(z)]), 0)
            self.assertIn("16F36DAF", out.getvalue())
            self.assertIn("2 card(s)", out.getvalue())
            out = io.StringIO()
            with redirect_stdout(out):
                self.assertEqual(bc.main([str(z), "--fp", "16f36daf"]), 0)
            self.assertEqual(json.loads(out.getvalue())["stamp"], 3)
            err = io.StringIO()
            with redirect_stderr(err):
                self.assertEqual(bc.main([str(z), "--fp", "DEADBEEF"]), 1)
            (Path(td) / "empty.bin").write_bytes(image(with_ring=False))
            with redirect_stderr(err):
                self.assertEqual(bc.main([str(Path(td) / "empty.bin")]), 2)
            self.assertIn("no ring card store", err.getvalue())


if __name__ == "__main__":
    unittest.main()
