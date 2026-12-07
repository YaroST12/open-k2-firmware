# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Tests for the volume wipe of `k2_flasher.py flash`; no device.

The original firmware writes its native area over our volume (0x080E0000.. lies inside FS_START..FS_END), and a
restore-native round trip leaves our littlefs superblock (below 0x080E0000) in place: our firmware flashed back mounted a
volume whose files pointed at overwritten blocks (K2 2026-12-07, a card store file read as 571 bytes of 0xFF). Flashing our
firmware over the original (a committed app without the "K2FW" record) erases the volume first; the app formats it.
"""
import io
import re
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests"))

import k2_flasher as kf
from test_flasher_native import FakeBoot, original_flash, ours_over
from test_flasher_version import app_with_record

FULL = "1.4.2-21-ba00bacd"
RING = kf.FS_END - kf.FLASH_START
NV = kf.NVRAM_START - kf.FLASH_START
TOP = kf.FLASH_END - kf.SECTOR_SIZE - kf.FLASH_START


def installed(img, record=None, committed=True):
    """img with an app at APP_START: ours (record) or the original (none), committed or not."""
    img = bytearray(img)
    app = app_with_record(record, ver_byte=0x58)
    o = kf.APP_START - kf.FLASH_START
    img[o:o + len(app)] = app
    m = o + kf.MARKER_OFFSET
    img[m:m + 4] = kf.COMMIT_MARKER if committed else b"\xff" * 4
    img[RING:RING + 4] = b"RING"                                       # the debug ring's first sector
    return img


def after_round_trip():
    """The original firmware installed over a unit our firmware ran on: our superblock and blocks are still there."""
    return installed(ours_over(original_flash()))


def flash(img, fw_record=FULL, boot=None):
    boot = boot or FakeBoot(img)
    up = kf.K2Updater(boot)
    up.flash(kf.Firmware.from_app(app_with_record(fw_record)), auto_reboot=False)
    return boot, up


def volume(boot):
    return bytes(boot.image[kf.FS_START - kf.FLASH_START:RING])


class Wipe(unittest.TestCase):
    def test_ours_over_the_original_erases_the_volume_first(self):
        img = after_round_trip()
        boot, up = flash(img)
        self.assertEqual(up.wiped, (kf.FS_END - kf.FS_START) // kf.SECTOR_SIZE)
        self.assertEqual(volume(boot), b"\xff" * (kf.FS_END - kf.FS_START))
        self.assertEqual(bytes(boot.image[RING:]), bytes(img[RING:]))              # ring and kept page untouched
        self.assertEqual(bytes(boot.image[TOP:TOP + 4]), b"\x5a\x00\x00\xa5")
        self.assertEqual(bytes(boot.image[:kf.APP_START - kf.FLASH_START]), bytes(img[:kf.APP_START - kf.FLASH_START]))
        erases = [op[1] for op in boot.ops if op[0] == "erase"]
        wipe = [a for a in erases if kf.FS_START <= a < kf.FS_END]
        self.assertEqual(wipe, list(range(kf.FS_START, kf.FS_END, kf.SECTOR_SIZE)))
        self.assertEqual(erases[:len(wipe)], wipe)                                  # before any app sector
        self.assertTrue(all(a < kf.FS_START or a >= kf.FS_END for a in erases[len(wipe):]))

    def test_ours_over_ours_keeps_the_volume(self):
        img = installed(ours_over(original_flash()), record="1.4.1-3-abcdef12")
        boot, up = flash(img)
        self.assertEqual(up.wiped, 0)
        self.assertEqual(volume(boot), bytes(img[kf.FS_START - kf.FLASH_START:RING]))

    def test_the_original_over_the_original_keeps_its_area(self):
        img = after_round_trip()
        boot, up = flash(img, fw_record=None)
        self.assertEqual(up.wiped, 0)
        self.assertEqual(volume(boot), bytes(img[kf.FS_START - kf.FLASH_START:RING]))

    def test_an_uncommitted_app_is_not_read_as_the_original(self):
        img = installed(ours_over(original_flash()), committed=False)
        boot, up = flash(img)
        self.assertEqual(up.wiped, 0)

    def test_a_refused_wipe_leaves_the_app_alone(self):
        img = after_round_trip()
        boot = FakeBoot(img, refuse=lambda a: a == kf.FS_START, refuse_style="silent")
        with self.assertRaises(kf.UpgradeError):
            flash(img, boot=boot)
        self.assertFalse(any(op[0] in ("erase", "write") and op[1] < kf.FS_START for op in boot.ops))
        self.assertEqual(bytes(boot.image[:kf.FS_START - kf.FLASH_START]), bytes(img[:kf.FS_START - kf.FLASH_START]))

    def test_the_identity_names_the_original(self):
        self.assertTrue(kf.K2Updater(FakeBoot(after_round_trip()))._identify().original_installed)
        self.assertFalse(kf.K2Updater(FakeBoot(installed(original_flash(), record=FULL)))._identify().original_installed)



class Loud(unittest.TestCase):
    """Every wipe, keep, skip and refusal says so."""

    def say(self, img, fw_record=FULL, auto_reboot=False):
        out = io.StringIO()
        up = kf.K2Updater(FakeBoot(img))
        kf.flash_with_backup(up, kf.Firmware.from_app(app_with_record(fw_record)), None, no_backup=True,
                             auto_reboot=auto_reboot, out=out)
        return out.getvalue()

    def test_the_wipe_is_a_warning(self):
        text = self.say(after_round_trip())
        self.assertRegex(text, r"(?m)^WARNING: file system wiped: .* 89 sectors from 0x080CB000")
        self.assertIn("Not rebooted (--no-reboot)", text)
        self.assertNotIn(kf.ROUND_TRIP_WARNING, text)

    def test_a_kept_volume_says_why(self):
        self.assertIn("File system kept: the installed app is this firmware.",
                      self.say(installed(ours_over(original_flash()), record="1.4.1-3-abcdef12"), auto_reboot=True))
        self.assertRegex(self.say(installed(ours_over(original_flash()), committed=False)),
                         r"(?m)^WARNING: file system kept: the installed app is not committed, so it is not known to be the original")

    def test_flashing_the_original_warns_about_the_overlap(self):
        text = self.say(installed(ours_over(original_flash()), record=FULL), fw_record=None)
        self.assertIn(kf.ROUND_TRIP_WARNING, text)
        self.assertNotIn("File system", text)

    after = 0

    def restore(self, rows, no_reboot=False):
        sent = []
        up = SimpleNamespace(restore_native=lambda nb: rows, protocol=SimpleNamespace(command=sent.append))
        out, err = io.StringIO(), io.StringIO()
        code = kf.restore_native_cli(up, kf.NativeBackup(b"\xff" * 0x20000, "bk"), no_reboot, out, err,
                                     check=lambda: self.after)
        return code, out.getvalue(), err.getvalue(), sent

    def test_restore_native_warns_then_reboots(self):
        code, out, err, sent = self.restore([{"addr": kf.NVRAM_START, "result": "restored"}])
        self.assertEqual((code, sent, err), (0, [23], ""))
        self.assertTrue(out.startswith(kf.ROUND_TRIP_WARNING))
        self.assertIn("Reboot sent.", out)

    def test_restore_native_unconfirmed_reboot_fails(self):
        self.after = 7
        code, out, _, sent = self.restore([{"addr": kf.NVRAM_START, "result": "restored"}])
        self.assertEqual((code, sent), (7, [23]))

    def check(self, modes, limit=1.0):
        t = [0.0]
        seq = iter(modes)
        last = [None]

        def enum():
            last[0] = next(seq, last[0])
            return last[0]
        out, err = io.StringIO(), io.StringIO()
        code = kf.check_reboot(out, err, enum, limit, sleep=lambda s: t.__setitem__(0, t[0] + s), clock=lambda: t[0])
        return code, out.getvalue(), err.getvalue()

    BOOT = [{"product_string": kf.BOOT_PRODUCT, "serial_number": kf.BOOT_SERIAL}]
    APP = [{"product_string": kf.APP_PRODUCT, "serial_number": "x"}]

    def test_a_reboot_is_confirmed_by_the_enumeration(self):
        code, out, _ = self.check([self.BOOT, [], self.APP])
        self.assertEqual(code, 0)
        self.assertIn("Confirmed: the K2 left the bootloader", out)
        self.assertIn("original firmware?", self.check([self.BOOT, [{"product_string": "X", "serial_number": "y"}]])[1])

    def test_a_reboot_that_stays_in_the_bootloader_is_an_error(self):
        code, out, err = self.check([self.BOOT])
        self.assertEqual((code, out), (7, ""))
        self.assertIn("reboot NOT confirmed: the K2 is still the bootloader", err)
        self.assertIn("still gone", self.check([[]])[2])

    def test_restore_native_refusal_says_why_and_stays(self):
        code, out, err, sent = self.restore([{"addr": kf.NVRAM_START, "result": "refused", "detail": "x"}])
        self.assertEqual((code, sent), (1, []))
        self.assertIn("refused native sectors", err)

    def test_restore_native_no_reboot_says_so(self):
        code, out, _, sent = self.restore([{"addr": kf.NVRAM_START, "result": "same"}], no_reboot=True)
        self.assertEqual((code, sent), (0, []))
        self.assertIn("Not rebooted (--no-reboot)", out)



class RestoreWipe(unittest.TestCase):
    """restore-native never depends on a prior factory-wipe: our volume still there is erased first."""

    def setUp(self):
        import tempfile
        from test_flasher_native import backup_dir
        self.orig = original_flash()
        with tempfile.TemporaryDirectory() as t:
            self.nb = kf.load_native_backup(backup_dir(Path(t) / "b", self.orig))

    def run_cli(self, boot):
        up = kf.K2Updater(boot)
        out, err = io.StringIO(), io.StringIO()
        code = kf.restore_native_cli(up, self.nb, True, out, err)
        return code, out.getvalue(), up

    HEAD = list(range(kf.FS_START, kf.NVRAM_START, kf.SECTOR_SIZE))

    def test_a_volume_still_there_is_erased_with_a_warning(self):
        boot = FakeBoot(ours_over(self.orig))
        code, out, up = self.run_cli(boot)
        self.assertEqual((code, up.restore_wiped, up.wiped), (0, len(self.HEAD), 0))
        self.assertRegex(out, r"(?m)^WARNING: this firmware's file system was still at 0x080CB000\.\.0x080F7800 "
                              r"\(no factory-wipe ran\): 42 sectors from 0x080CB000 erased")
        self.assertEqual(bytes(boot.image[kf.FS_START - kf.FLASH_START:NV]), b"\xff" * (kf.NVRAM_START - kf.FS_START))
        self.assertEqual(bytes(boot.image[NV:]), bytes(self.orig[NV:]))
        erases = [op[1] for op in boot.ops if op[0] == "erase"]
        self.assertEqual(erases[:len(self.HEAD)], self.HEAD)              # before any native sector

    def test_a_blank_volume_is_not_erased(self):
        img = ours_over(self.orig)
        fs = kf.FS_START - kf.FLASH_START
        img[fs:fs + 16] = b"\xff" * 16                                   # factory-wipe ran: no superblock
        boot = FakeBoot(img)
        code, out, up = self.run_cli(boot)
        self.assertEqual((code, up.restore_wiped), (0, 0))
        self.assertNotIn("WARNING: this firmware's file system", out)
        self.assertFalse([op for op in boot.ops if op[0] == "erase" and op[1] < kf.NVRAM_START])

    def test_a_refused_erase_is_an_error_and_nothing_is_restored(self):
        boot = FakeBoot(ours_over(self.orig), refuse=lambda a: a == kf.FS_START, refuse_style="silent")
        with self.assertRaisesRegex(kf.UpgradeError, "erasing it failed, so nothing was restored"):
            self.run_cli(boot)
        self.assertFalse([op for op in boot.ops if op[0] in ("erase", "write") and op[1] >= kf.NVRAM_START])

    def test_flash_restore_native_prints_it_too(self):
        out = io.StringIO()
        up = kf.K2Updater(FakeBoot(installed(ours_over(self.orig))))
        kf.flash_with_backup(up, kf.Firmware.from_app(app_with_record(None)), None, no_backup=True,
                             auto_reboot=False, out=out, native=self.nb)
        self.assertIn("WARNING: this firmware's file system was still at", out.getvalue())
        self.assertNotIn("WARNING: file system wiped", out.getvalue())


class Layout(unittest.TestCase):
    def test_the_volume_bounds_match_the_firmware(self):
        ld = (ROOT / "link.ld").read_text()
        m = re.search(r"FLASH \(rx\)\s*:\s*ORIGIN = (0x[0-9A-Fa-f]+), LENGTH = (\d+)K", ld)
        self.assertEqual(int(m.group(1), 16) + int(m.group(2)) * 1024, kf.FS_START)
        hpp = (ROOT / "include/k2/drivers/flash.hpp").read_text()
        m = re.search(r"kFsBase = (0x[0-9A-Fa-f]+), kFsEnd = (0x[0-9A-Fa-f]+)", hpp)
        self.assertEqual((int(m.group(1), 16), int(m.group(2), 16)), (kf.FS_START, kf.FS_END))


if __name__ == "__main__":
    unittest.main()
