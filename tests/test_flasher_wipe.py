# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Tests for the volume wipe of `k2_flasher.py flash`; no device.

The original firmware writes its native area over our volume (0x080E0000.. lies inside FS_START..FS_END), and a
restore-native round trip leaves our littlefs superblock (below 0x080E0000) in place: our firmware flashed back mounted a
volume whose files pointed at overwritten blocks (K2 2026-12-07, a card store file read as 571 bytes of 0xFF). Flashing our
firmware over the original (a committed app without the "K2FW" record) erases the volume first; the app formats it.
"""
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests"))

import k2_flasher as kf
from test_flasher_native import FakeBoot, original_flash, ours_over
from test_flasher_version import app_with_record

FULL = "1.4.2-21-ba00bacd"
RING = kf.FS_END - kf.FLASH_START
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
