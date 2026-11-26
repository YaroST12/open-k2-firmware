# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/fs_carry.py on host-made old-layout images, the flasher's carry step, and `k2_remote fs put / restore`."""
import io
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests"))

import fs_carry  # noqa: E402
import k2_flasher  # noqa: E402
import k2_remote as kr  # noqa: E402

FILES = {"/prefs.cfg": b"P" * 11, "/usb.cfg": bytes(range(8)), "/emk/0001.emk": bytes(range(98)),
         "/bt/4.rec": b"\x01" * 246, "/jr/fin.rec": b"done1234", "/twin/00.twn": bytes(range(256)) * 5}


def make_image(tmp, blocks, files=FILES):
    srcs = []
    for i, (path, data) in enumerate(files.items()):
        p = Path(tmp) / f"src{i}"
        p.write_bytes(data)
        srcs += [str(p), path]
    img = Path(tmp) / "flash.bin"
    helper = fs_carry.build_helper()
    subprocess.run([str(helper), "mkimg", str(img), str(blocks)] + srcs, check=True)
    return img


class Extract(unittest.TestCase):
    def round_trip(self, blocks, files=FILES):
        with tempfile.TemporaryDirectory() as tmp:
            man = fs_carry.extract(make_image(tmp, blocks, files), Path(tmp) / "fs")
            self.assertEqual(man["blocks"], blocks)
            got = {f["path"]: (Path(tmp) / "fs" / "files" / f["path"].lstrip("/")).read_bytes() for f in man["files"]}
            self.assertEqual(got, files)
            return {f["path"]: f["restorable"] for f in man["files"]}

    def test_base_volume_round_trips(self):
        r = self.round_trip(90)
        self.assertTrue(r["/prefs.cfg"] and r["/emk/0001.emk"] and r["/twin/00.twn"])
        self.assertFalse(r["/jr/fin.rec"])   # a run's journal stays behind

    def test_grown_volume_reads_its_run_blocks(self):
        big = {f"/bt/{i}.rec": bytes([i]) * 1500 for i in range(1, 111)}   # a block per file: past block 90
        self.round_trip(145, big)

    def test_blank_or_new_layout_is_no_volume(self):
        with tempfile.TemporaryDirectory() as tmp:
            img = Path(tmp) / "flash.bin"
            img.write_bytes(b"\xff" * 0x100000)
            with self.assertRaises(fs_carry.NoVolume):
                fs_carry.extract(img, Path(tmp) / "fs")
            self.assertEqual(fs_carry.main([str(img), "-o", str(Path(tmp) / "o")]), 2)


class FlasherCarry(unittest.TestCase):
    class Fw:
        def __init__(self, end):
            self.erase_addresses = list(range(0x08003800, end, 0x800))

    def test_needs_carry_only_past_the_old_base(self):
        self.assertFalse(fs_carry.needs_carry(self.Fw(0x080B3000).erase_addresses))
        self.assertTrue(fs_carry.needs_carry(self.Fw(0x080B3800).erase_addresses))

    def test_a_long_image_extracts_into_the_backup(self):
        with tempfile.TemporaryDirectory() as tmp:
            make_image(tmp, 90)
            out = io.StringIO()
            dest = k2_flasher.carry_old_volume(self.Fw(0x080BB000), Path(tmp), out)
            self.assertEqual(dest, Path(tmp) / "fs")
            self.assertTrue((dest / "manifest.json").exists())
            self.assertIn("fs restore", out.getvalue())

    def test_a_short_image_or_no_volume_carries_nothing(self):
        with tempfile.TemporaryDirectory() as tmp:
            make_image(tmp, 90)
            self.assertIsNone(k2_flasher.carry_old_volume(self.Fw(0x080A0000), Path(tmp), io.StringIO()))
            (Path(tmp) / "flash.bin").write_bytes(b"\xff" * 0x100000)
            self.assertIsNone(k2_flasher.carry_old_volume(self.Fw(0x080BB000), Path(tmp), io.StringIO()))


class FakeK2:
    """Answers Store op 7 like k2/core/fs_put.hpp (staging, offsets, allowlist, no replace in a store dir)."""
    def __init__(self):
        self.files, self.stage, self.sent, self.q = {}, None, [], []

    def write(self, d):
        d = bytes(d)
        self.sent.append(d)
        p = d[5:5 + d[4]]
        assert d[2] == kr.CMD_STORE and p[0] == kr.STORE_OP_PUT
        if p[1] == kr.PUT_BEGIN:
            self.stage, err = b"", 0
        elif p[1] == kr.PUT_CHUNK:
            off = int.from_bytes(p[2:6], "little")
            err = 2 if off != len(self.stage) else 0
            if not err:
                self.stage += p[6:]
        else:
            total, path = int.from_bytes(p[2:6], "little"), p[6:].decode()
            err = 1 if not kr.put_allowed(path) else 3 if total != len(self.stage) else \
                4 if path.count("/") > 1 and path in self.files else 0
            if not err:
                self.files[path] = self.stage
        self.q.append((bytes([0xA6, 0x4B, d[2], d[3], 0, 1, err])).ljust(64, b"\x00"))

    def read(self, ms):
        return self.q.pop(0) if self.q else b""


class Restore(unittest.TestCase):
    def test_restore_writes_allowlisted_files_and_reports_the_rest(self):
        with tempfile.TemporaryDirectory() as tmp:
            fs_carry.extract(make_image(tmp, 90), Path(tmp) / "fs")
            k2 = FakeK2()
            link = kr.RemoteLink(k2)
            a = kr.build_parser().parse_args(["fs", "restore", str(Path(tmp) / "fs"), "--no-reboot"])
            r = kr.COMMANDS[a.command](link, a)
            want = {p: d for p, d in FILES.items() if kr.put_allowed(p)}
            self.assertEqual(k2.files, want)
            rows = {x["path"]: x["result"] for x in r["rows"]}
            self.assertEqual(rows["/jr/fin.rec"], "skipped (not restorable)")
            self.assertEqual(rows["/twin/00.twn"], "ok")
            self.assertIn(f"{len(want)} of {len(FILES)} files written", kr.render("fs", r))
            r2 = kr.COMMANDS[a.command](link, a)   # again: store files are never replaced
            self.assertEqual({x["path"]: x["result"] for x in r2["rows"]}["/emk/0001.emk"], "exists")

    def test_put_refuses_a_path_off_the_allowlist(self):
        k2 = FakeK2()
        self.assertEqual(kr.fs_put(kr.RemoteLink(k2), b"1", "/.legacy"), "refused")
        self.assertEqual(k2.files, {})

    def test_chunks_fit_one_request(self):
        k2 = FakeK2()
        kr.fs_put(kr.RemoteLink(k2), bytes(200), "/prefs.cfg")
        self.assertTrue(all(f[4] <= 59 for f in k2.sent))
        self.assertEqual(k2.files["/prefs.cfg"], bytes(200))


if __name__ == "__main__":
    unittest.main()
