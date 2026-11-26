#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Carries the settings and stores of an older layout across the app-region grow.

Since the app region grew to 0x080BF000, flashing over an older release overwrites the first blocks of the old littlefs
volume (base 0x080B3000) and the first boot formats. This reads that old volume out of a flasher backup (flash.bin, 1 MB
from 0x08000000) into <out>/files/ plus <out>/manifest.json; `k2_remote.py fs restore <out>` writes it back after boot.

    python3 tools/fs_carry.py runs/k2-backup-<stamp>            # -> runs/k2-backup-<stamp>/fs
    python3 tools/fs_carry.py flash.bin -o out_dir
Exit 0 extracted, 2 no old volume in the image, 1 error.
"""
import argparse
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HELPER = ROOT / "host-build" / "lfs_dump"
OLD_FS_BASE = 0x080B3000   # the old volume's block 0; the new image reaching it overwrites the old superblock
FLASH_BASE = 0x08000000


class NoVolume(Exception):
    """The image holds no littlefs volume of an older layout."""


def build_helper():
    r = subprocess.run(["make", "-s", "-C", str(ROOT), "host-build/lfs_dump"], capture_output=True, text=True)
    if r.returncode != 0 or not HELPER.exists():
        raise RuntimeError(f"building {HELPER} failed: {r.stderr.strip() or r.stdout.strip()}")
    return HELPER


def needs_carry(erase_addresses):
    """True when flashing erases a sector at or above the old volume's base (an image past 0x080B3000)."""
    return any(a >= OLD_FS_BASE for a in erase_addresses)


def restorable(path):
    sys.path.insert(0, str(ROOT / "tools"))
    import k2_remote   # the allowlist mirror of k2/core/fs_put.hpp
    return k2_remote.put_allowed(path)


def extract(flash_bin, out_dir):
    """Dumps the old volume of flash_bin into out_dir; returns the manifest. NoVolume when nothing mounts."""
    out_dir = Path(out_dir)
    files = out_dir / "files"
    files.mkdir(parents=True, exist_ok=True)
    r = subprocess.run([str(build_helper()), "dump", str(flash_bin), str(files)], capture_output=True, text=True)
    if r.returncode == 2:
        raise NoVolume(r.stderr.strip())
    if r.returncode != 0:
        raise RuntimeError(f"lfs_dump failed: {r.stderr.strip()}")
    man = {"source": str(flash_bin), "base": f"0x{OLD_FS_BASE:08X}", "blocks": 0, "files": []}
    for line in r.stdout.splitlines():
        kind, _, rest = line.partition(" ")
        if kind == "B":
            man["blocks"] = int(rest)
        elif kind == "F":
            size, _, path = rest.partition(" ")
            data = (files / path.lstrip("/")).read_bytes()
            man["files"].append({"path": path, "size": int(size), "sha256": hashlib.sha256(data).hexdigest(),
                                 "restorable": restorable(path)})
    (out_dir / "manifest.json").write_text(json.dumps(man, indent=2) + "\n")
    return man


def summary(man, out_dir):
    keep = [f["path"] for f in man["files"] if f["restorable"]]
    skip = [f["path"] for f in man["files"] if not f["restorable"]]
    lines = [f"old volume: {man['blocks']} blocks, {len(man['files'])} files -> {out_dir}",
             f"  restorable ({len(keep)}): {' '.join(keep) or '-'}"]
    if skip:
        lines.append(f"  not restored ({len(skip)}): {' '.join(skip)}")
    return "\n".join(lines)


def restore_command(out_dir):
    return f"python3 tools/k2_remote.py fs restore {out_dir}"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("source", help="a backup directory (with flash.bin) or a flash.bin")
    ap.add_argument("-o", "--out", help="output directory (default: <backup dir>/fs)")
    a = ap.parse_args(argv)
    src = Path(a.source)
    flash_bin = src / "flash.bin" if src.is_dir() else src
    out = Path(a.out) if a.out else flash_bin.parent / "fs"
    try:
        man = extract(flash_bin, out)
    except NoVolume as e:
        print(f"no old volume to carry: {e}", file=sys.stderr)
        return 2
    except (OSError, RuntimeError) as e:
        print(f"fs_carry: {e}", file=sys.stderr)
        return 1
    print(summary(man, out))
    print(f"after the new firmware boots: {restore_command(out)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
