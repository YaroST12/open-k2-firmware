# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Runs k2_flasher.py restore_native (and optionally flash) over a frame-level fake bootloader and prints every
frame it sent as JSON. tests/test_k2boot.mjs runs the same scenario through webhid-flasher/k2boot.js and compares.

Usage: python3 -I tests/native_restore_frames.py '<json scenario>'
"""
import json
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import k2_flasher as kf  # noqa: E402

SIZE = kf.FLASH_END - kf.FLASH_START
NV = kf.NVRAM_START - kf.FLASH_START
NAMES = b"K2\x00WITRN\x00K2(C)WITRN\x00x\x00"


def original_flash():
    img = bytearray(b"\xff" * SIZE)
    o = kf.NAME_START - kf.FLASH_START
    img[o:o + len(NAMES)] = NAMES
    for i in range(0x4000):
        img[NV + i] = (i * 13 + 5) & 0xFF
    img[SIZE - 0x800:SIZE - 0x800 + 4] = b"\x5a\x00\x00\xa5"
    return img


def ours_over(img):
    img = bytearray(img)
    fs = kf.FS_START - kf.FLASH_START
    img[fs:fs + 16] = b"\x01\x00\x00\x00\x00\x00\x00\x00littlefs"
    for a in range(NV, NV + 0x8000):
        img[a] = 0x6C
    return img


def original_app(fwid=None):
    app = bytearray(b"\xab" * 0x1000)
    app[0:8] = bytes([0x00, 0x00, 0x02, 0x20, 0x01, 0x38, 0x00, 0x08])
    app[kf.MARKER_OFFSET:kf.MARKER_OFFSET + 4] = b"\xff" * 4
    app[2048] = 0x30
    if fwid:
        app[kf.FWID_OFFSET:kf.FWID_OFFSET + len(fwid)] = fwid.encode()
    return bytes(app)


class FrameBoot:
    def __init__(self, image, refuse, style):
        self.image, self.refuse, self.style = bytearray(image), refuse, style
        self.q, self.frames = [], []

    def _refused(self, addr):
        if self.refuse(addr - addr % kf.SECTOR_SIZE):
            if self.style == "error":
                self.q.append(kf.build_frame(1, b"\x01", tick=1))
            return True
        return False

    def write(self, frame):
        p = kf.parse_frame(bytes(frame))
        c, pl = p.command, p.payload
        if c in (3, 4, 5, 22, 23):
            self.frames.append([c])
            self.q.append(kf.build_frame(2, tick=1))
        elif c == 8:
            a = struct.unpack("<I", pl[:4])[0]
            self.frames.append([8, a])
            if not self._refused(a):
                o = a - kf.FLASH_START
                self.image[o:o + kf.SECTOR_SIZE] = b"\xff" * kf.SECTOR_SIZE
        elif c == 9:
            a, n = struct.unpack("<IB", pl[:5])
            data = pl[5:5 + n]
            self.frames.append([9, a, n, zlib.crc32(data)])
            if not self._refused(a):
                o = a - kf.FLASH_START
                self.image[o:o + n] = bytes(x & y for x, y in zip(self.image[o:o + n], data))
        elif c == 11:
            a, n = struct.unpack("<IH", pl[:6])
            self.frames.append([11, a, n])
            o = a - kf.FLASH_START
            for off in range(0, n, kf.WRITE_SIZE):
                self.q.append(kf.build_frame(11, bytes(self.image[o + off:o + min(n, off + kf.WRITE_SIZE)]), tick=1))
        elif c == 10:
            a = struct.unpack("<I", pl[:4])[0]
            self.frames.append([10, a])
            o = a - kf.FLASH_START
            self.q.append(kf.build_frame(10, bytes(self.image[o:o + 4]), tick=1))
        return len(frame)

    def read(self, timeout_ms):
        return self.q.pop(0) if self.q else b""


def refuse_of(s):
    if "refuse_from" in s:
        return lambda a: a >= s["refuse_from"]
    if "refuse_at" in s:
        return lambda a: a == s["refuse_at"]
    return lambda a: False


def main():
    s = json.loads(sys.argv[1])
    orig = original_flash()
    image = ours_over(orig) if s.get("device", "ours") == "ours" else orig
    if s.get("fwid"):
        o = kf.APP_START + kf.FWID_OFFSET - kf.FLASH_START
        image[o:o + len(s["fwid"])] = s["fwid"].encode()
    if s.get("committed"):
        o = kf.APP_START + kf.MARKER_OFFSET - kf.FLASH_START
        image[o:o + 4] = kf.COMMIT_MARKER
    backup = orig[:s["backup_len"]] if "backup_len" in s else orig
    nb = kf.NativeBackup(bytes(backup[NV:]), "fixture")
    boot = FrameBoot(image, refuse_of(s), s.get("style", "silent"))
    up = kf.K2Updater(kf.Protocol(boot))
    out = {}
    try:
        if s.get("flash_only"):
            up.flash(kf.Firmware.from_app(original_app(s.get("app_fwid"))))
            out.update(wiped=up.wiped, kept=up.kept is not None, kept_unknown=up.kept_unknown, frames=boot.frames,
                       image_crc=zlib.crc32(bytes(boot.image)))
            print(json.dumps(out))
            return
        rows = up.restore_native(nb, check_installed=s.get("check_installed", True))
        out["rows"] = [[r["addr"], r["result"]] for r in rows]
        out["wiped"] = up.restore_wiped
        if s.get("flash_after") and not any(r["result"] == "refused" for r in rows):
            up.flash(kf.Firmware.from_app(original_app()))
    except (ValueError, kf.UpgradeError) as exc:
        out["error"] = str(exc)
    out["frames"] = boot.frames
    out["image_crc"] = zlib.crc32(bytes(boot.image))
    print(json.dumps(out))


if __name__ == "__main__":
    main()
