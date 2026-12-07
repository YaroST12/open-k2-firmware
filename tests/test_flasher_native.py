# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Tests for the native data area restore of `k2_flasher.py` (`restore-native`, `flash --restore-native`); no device.

Our volume and debug ring run over 0x080E0000..0x080FF800. Going back to the original firmware, the native area
is written back from a backup taken before this layout ran, per 2 KB sector, only where the flash differs. A fake
bootloader holds a 1 MB flash that erase / write change; it can refuse writes above an address either silently
(the read-back differs) or with an error frame (a ProtocolError on the call).
"""
import contextlib
import hashlib
import io
import json
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

import k2_flasher as kf

SIZE = kf.FLASH_END - kf.FLASH_START
NV = kf.NVRAM_START - kf.FLASH_START


def original_flash():
    """A unit before this layout: names, a native area with settings, e-marker pages and the kept top page."""
    img = bytearray(b"\xff" * SIZE)
    off = kf.NAME_START - kf.FLASH_START
    img[off:off + 16] = b"K2\x00K2\x00K2\x00" + b"x" * 7
    for i in range(0x4000):                                   # 0x080E0000..0x080E4000
        img[NV + i] = (i * 13 + 5) & 0xFF
    img[SIZE - 0x800:SIZE - 0x800 + 4] = b"\x5a\x00\x00\xa5"   # the kept top page
    return img


def ours_over(img):
    """The same unit after this firmware ran: its volume superblock at FS_START, its blocks over the native area."""
    img = bytearray(img)
    fs = kf.FS_START - kf.FLASH_START
    img[fs:fs + 16] = b"\x01\x00\x00\x00\x00\x00\x00\x00littlefs"
    for a in range(NV, NV + 0x8000):                          # some volume blocks inside the native area
        img[a] = 0x6C
    return img


class FakeBoot:
    """refuse: a predicate on the sector address (or refuse_from: every address from there up). An "error" refusal
    is a cmd 1 frame: like the real Protocol it surfaces in the drain of the NEXT call, before that call sends."""

    def __init__(self, image, refuse_from=None, refuse_style="silent", fwid=None, refuse=None):
        self.image = bytearray(image)
        self.refuse = refuse or (lambda a: refuse_from is not None and a >= refuse_from)
        self.refuse_style = refuse_style
        self.pending = False
        self.ops = []
        if fwid:
            o = kf.APP_START + kf.FWID_OFFSET - kf.FLASH_START
            self.image[o:o + len(fwid)] = fwid

    def _drain(self):
        if self.pending:
            self.pending = False
            raise kf.ProtocolError("Device reported error before next request")

    def _refused(self, addr):
        if self.refuse(addr - addr % kf.SECTOR_SIZE):
            self.pending = self.refuse_style == "error"
            return True
        return False

    def command(self, command, payload=b""):
        self._drain()
        self.ops.append(("cmd", command))

    def read_memory(self, address, size):
        self._drain()
        o = address - kf.FLASH_START
        return bytes(self.image[o:o + size])

    def read_marker(self, address):
        return self.read_memory(address, 4)

    def erase_sector(self, address):
        self._drain()
        self.ops.append(("erase", address))
        if self._refused(address):
            return
        o = address - kf.FLASH_START
        self.image[o:o + kf.SECTOR_SIZE] = b"\xff" * kf.SECTOR_SIZE

    def write_memory(self, address, data):
        self._drain()
        self.ops.append(("write", address, len(data)))
        if self._refused(address):
            return
        o = address - kf.FLASH_START
        self.image[o:o + len(data)] = bytes(a & b for a, b in zip(self.image[o:o + len(data)], data))


def backup_dir(d, flash, manifest_extra=None, files=("flash.bin", "native_nvram.bin", "manifest.json")):
    d = Path(d)
    d.mkdir(parents=True, exist_ok=True)
    flash = bytes(flash)
    man = {"flash_sha256": hashlib.sha256(flash).hexdigest(),
           "native_nvram_sha256": hashlib.sha256(flash[NV:]).hexdigest(), **(manifest_extra or {})}
    if "flash.bin" in files:
        (d / "flash.bin").write_bytes(flash)
    if "native_nvram.bin" in files and len(flash) > NV:
        (d / "native_nvram.bin").write_bytes(flash[NV:])
    if "manifest.json" in files:
        (d / "manifest.json").write_text(json.dumps(man))
    return d


class LoadBackup(unittest.TestCase):
    def test_a_backup_from_before_the_layout_gives_the_whole_native_area(self):
        with tempfile.TemporaryDirectory() as t:
            nb = kf.load_native_backup(backup_dir(Path(t) / "b", original_flash()))
        self.assertEqual(len(nb.data), kf.FLASH_END - kf.NVRAM_START)
        self.assertEqual(len(nb.plan()), 64)
        self.assertEqual(min(nb.plan()), kf.NVRAM_START)
        self.assertEqual(max(nb.plan()), kf.FLASH_END - kf.SECTOR_SIZE)
        self.assertEqual(nb.uncovered(), [])

    def test_a_zip_works_like_the_directory(self):
        with tempfile.TemporaryDirectory() as t:
            d = backup_dir(Path(t) / "b", original_flash())
            z = Path(t) / "K2_BACKUP_5.8_x.zip"
            with zipfile.ZipFile(z, "w") as zf:
                for p in d.iterdir():
                    zf.write(p, p.name)
            self.assertEqual(kf.load_native_backup(z).data, kf.load_native_backup(d).data)

    def test_a_backup_holding_our_volume_is_refused(self):
        with tempfile.TemporaryDirectory() as t:
            d = backup_dir(Path(t) / "b", ours_over(original_flash()))
            with self.assertRaisesRegex(ValueError, "holds our volume"):
                kf.load_native_backup(d)
            self.assertEqual(len(kf.load_native_backup(d, any_backup=True).plan()), 64)

    def test_a_flash_bin_that_does_not_match_its_manifest_is_refused(self):
        with tempfile.TemporaryDirectory() as t:
            d = backup_dir(Path(t) / "b", original_flash())
            (d / "flash.bin").write_bytes(b"\x00" + (d / "flash.bin").read_bytes()[1:])
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                kf.load_native_backup(d)

    def test_native_nvram_alone_needs_any_backup(self):
        with tempfile.TemporaryDirectory() as t:
            d = backup_dir(Path(t) / "b", original_flash(), files=("native_nvram.bin", "manifest.json"))
            with self.assertRaisesRegex(ValueError, "cannot be checked"):
                kf.load_native_backup(d)
            self.assertEqual(len(kf.load_native_backup(d, any_backup=True).plan()), 64)

    def test_a_short_backup_restores_what_it_covers_and_names_the_rest(self):
        # older backups end at 0x080E3000 (the application area the bootloader was known to serve)
        with tempfile.TemporaryDirectory() as t:
            nb = kf.load_native_backup(backup_dir(Path(t) / "b", original_flash()[:kf.APP_LIMIT - kf.FLASH_START]))
        self.assertEqual(sorted(nb.plan()), list(range(kf.NVRAM_START, kf.APP_LIMIT, kf.SECTOR_SIZE)))
        self.assertEqual(nb.uncovered()[0], kf.APP_LIMIT)
        self.assertEqual(nb.uncovered()[-1], kf.FLASH_END - kf.SECTOR_SIZE)

    def test_a_backup_that_ends_below_the_native_area_is_refused(self):
        with tempfile.TemporaryDirectory() as t:
            d = backup_dir(Path(t) / "b", original_flash()[:NV], files=("flash.bin", "manifest.json"))
            with self.assertRaisesRegex(ValueError, "no native sector"):
                kf.load_native_backup(d)


def restore(boot, nb, **kw):
    return kf.K2Updater(boot).restore_native(nb, **kw)


class Restore(unittest.TestCase):
    def setUp(self):
        self.orig = original_flash()
        with tempfile.TemporaryDirectory() as t:
            self.nb = kf.load_native_backup(backup_dir(Path(t) / "b", self.orig))

    def test_the_native_area_comes_back_and_only_changed_sectors_are_touched(self):
        boot = FakeBoot(ours_over(self.orig))
        rows = restore(boot, self.nb)
        self.assertEqual(bytes(boot.image[NV:]), bytes(self.orig[NV:]))
        restored = [r["addr"] for r in rows if r["result"] == "restored"]
        self.assertEqual(restored, list(range(kf.NVRAM_START, kf.NVRAM_START + 0x8000, kf.SECTOR_SIZE)))
        self.assertEqual(sum(r["result"] == "same" for r in rows), 64 - 16)
        erased = [op[1] for op in boot.ops if op[0] == "erase"]
        head = list(range(kf.FS_START, kf.NVRAM_START, kf.SECTOR_SIZE))   # our volume's superblock part goes first
        self.assertEqual(erased, head + restored)              # the kept top page is never erased
        self.assertNotIn(kf.FLASH_END - kf.SECTOR_SIZE, erased)
        self.assertIn("16 sectors restored, 48 already right, 0 refused", kf.native_summary(rows, self.nb))

    def test_it_mirrors_the_flash_session_shape(self):
        boot = FakeBoot(ours_over(self.orig))
        restore(boot, self.nb)
        kinds = [op[0] if op[0] != "cmd" else op[1] for op in boot.ops]
        first_erase, last_erase = kinds.index("erase"), len(kinds) - 1 - kinds[::-1].index("erase")
        first_write = kinds.index("write")
        self.assertEqual(kinds[first_erase - 1], 5)
        self.assertEqual(kinds[last_erase + 1], 4)
        self.assertEqual(kinds[first_write - 1], 5)
        self.assertLess(last_erase, first_write)
        self.assertEqual(kinds[-1], 4)

    def test_every_erase_and_write_stays_inside_the_native_area(self):
        boot = FakeBoot(ours_over(self.orig))
        restore(boot, self.nb)
        for op in boot.ops:
            if op[0] == "erase":                               # the native area, or our volume below it
                self.assertTrue(kf.FS_START <= op[1] < kf.FLASH_END and op[1] % kf.SECTOR_SIZE == 0)
            if op[0] == "write":
                self.assertTrue(kf.NVRAM_START <= op[1] and op[1] + op[2] <= kf.FLASH_END)

    def test_a_plan_outside_the_native_area_is_refused_before_any_traffic(self):
        bad = kf.NativeBackup(b"\x00" * 0x800, "x")
        bad_plan = SimpleNamespace(plan=lambda: {kf.FS_START: b"\x00" * 0x800}, source="x")
        boot = FakeBoot(self.orig)
        with self.assertRaisesRegex(ValueError, "outside"):
            restore(boot, bad_plan)
        self.assertEqual(boot.ops, [])
        self.assertEqual(len(bad.plan()), 1)

    def test_a_unit_already_right_is_left_alone(self):
        boot = FakeBoot(self.orig)
        rows = restore(boot, self.nb)
        self.assertTrue(all(r["result"] == "same" for r in rows))
        self.assertFalse([op for op in boot.ops if op[0] in ("erase", "write")])

    def test_silent_refusal_above_the_app_limit_is_reported_per_page(self):
        boot = FakeBoot(ours_over(self.orig), refuse_from=kf.APP_LIMIT)
        rows = restore(boot, self.nb)
        by = {r["addr"]: r["result"] for r in rows}
        self.assertEqual(by[0x080E0000], "restored")           # settings
        self.assertEqual(by[0x080E3000], "refused")            # the e-marker slot
        self.assertEqual(by[0x080E3800], "refused")            # the e-marker library
        text = kf.native_summary(rows, self.nb)
        self.assertIn("0x080E3800 e-marker library", text)
        self.assertIn("6 sectors restored", text)

    def test_an_error_frame_refusal_is_reported_and_the_rest_goes_on(self):
        boot = FakeBoot(ours_over(self.orig), refuse_from=kf.APP_LIMIT, refuse_style="error")
        rows = restore(boot, self.nb)
        by = {r["addr"]: r for r in rows}
        self.assertEqual(by[0x080E0000]["result"], "restored")
        self.assertEqual(by[0x080E2800]["result"], "restored")   # the last sector below the limit
        self.assertEqual(by[0x080E3000]["result"], "refused")
        self.assertEqual(by[0x080E3800]["result"], "refused")

    def test_an_error_frame_does_not_cost_the_next_sector(self):
        # the frame for 0x080E3000 surfaces on the call for 0x080E3800: that sector is tried again and restored
        boot = FakeBoot(ours_over(self.orig), refuse=lambda a: a == 0x080E3000, refuse_style="error")
        rows = restore(boot, self.nb)
        by = {r["addr"]: r["result"] for r in rows}
        self.assertEqual(by[0x080E3000], "refused")
        self.assertEqual(by[0x080E3800], "restored")
        self.assertEqual(by[0x080E4000], "restored")
        self.assertEqual(bytes(boot.image[NV + 0x3800:NV + 0x4000]), bytes(self.orig[NV + 0x3800:NV + 0x4000]))

    def test_an_error_frame_on_the_last_sector_does_not_spoil_the_read_back(self):
        last = kf.NVRAM_START + 0x8000 - kf.SECTOR_SIZE          # the last sector that differs
        boot = FakeBoot(ours_over(self.orig), refuse=lambda a: a == last, refuse_style="error")
        rows = restore(boot, self.nb)
        by = {r["addr"]: r["result"] for r in rows}
        self.assertEqual(by[last], "refused")
        self.assertEqual(sum(r == "restored" for r in by.values()), 15)

    def test_the_installed_firmware_must_not_be_ours(self):
        boot = FakeBoot(ours_over(self.orig), fwid=b"K2FW1.3.0-228\x00")
        with self.assertRaisesRegex(ValueError, "installed firmware is this one"):
            restore(boot, self.nb)
        self.assertFalse([op for op in boot.ops if op[0] in ("erase", "write")])
        restore(boot, self.nb, check_installed=False)        # flash --restore-native: an original image follows
        self.assertEqual(bytes(boot.image[NV:]), bytes(self.orig[NV:]))


class StubUpdater:
    wiped, kept, kept_unknown, restore_wiped = 0, None, False, 0

    def __init__(self, rows):
        self.calls, self.rows = [], rows

    def backup(self, dest_dir, full=True):
        self.calls.append("backup")
        return {"timestamp_utc": "2026-11-27T10:00:00+00:00", "identity": {"current_version": "1.3.0"},
                "complete": True, "backup_kind": "full"}

    def restore_native(self, native, check_installed=True):
        self.calls.append(("restore_native", check_installed))
        return self.rows

    def flash(self, fw, auto_reboot=True):
        self.calls.append("flash")
        return "ident"


class FlashWithNative(unittest.TestCase):
    NB = kf.NativeBackup(b"\xff" * 0x20000, "bk")

    def go(self, u, out=None):
        with tempfile.TemporaryDirectory() as d:
            return kf.flash_with_backup(u, SimpleNamespace(app=b"\xff" * 4096), Path(d) / "bk",
                                        out=out or io.StringIO(), native=self.NB)

    def test_the_round_trip_warns_that_our_next_flash_wipes_the_volume(self):
        out = io.StringIO()
        self.go(StubUpdater([{"addr": kf.NVRAM_START, "result": "restored"}]), out)
        self.assertTrue(out.getvalue().startswith(kf.ROUND_TRIP_WARNING))
        self.assertIn("wipes that file system", kf.ROUND_TRIP_WARNING)

    def test_backup_then_native_restore_then_flash(self):
        u = StubUpdater([{"addr": kf.NVRAM_START, "result": "restored"}])
        self.assertEqual(self.go(u), "ident")
        self.assertEqual(u.calls, ["backup", ("restore_native", False), "flash"])

    def test_a_refused_sector_stops_before_the_flash(self):
        u = StubUpdater([{"addr": kf.APP_LIMIT, "result": "refused", "detail": "x"}])
        with self.assertRaises(kf.UpgradeError) as ctx:
            self.go(u)
        self.assertEqual(u.calls, ["backup", ("restore_native", False)])
        self.assertIn("not flashed", str(ctx.exception))


class Options(unittest.TestCase):
    def parse(self, *argv):
        return kf.build_parser().parse_args(argv)

    def test_restore_native_command_and_flash_option(self):
        a = self.parse("restore-native", "bk")
        self.assertEqual((a.backup, a.any_backup, a.no_reboot), ("bk", False, False))
        a = self.parse("flash", "orig.k2", "--restore-native", "bk", "--any-backup")
        self.assertEqual((a.restore_native, a.any_backup), ("bk", True))

    def test_the_old_restore_flag_is_gone(self):
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            self.parse("flash", "x.k2", "--restore")


if __name__ == "__main__":
    unittest.main()
