#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The zero-wait link loop of the Makefile's ELF rule: link, place, relink until the placement is stable.

usage: zw_link.py --target ELF --pins PINS_LD --fill FILL_LD --link CMD --place CMD

--link CMD    the shell command that links the image (link.ld INCLUDEs PINS_LD and FILL_LD)
--place CMD   the shell command that writes PINS_LD.new and FILL_LD.new from the last link (nm + tools/zw_place.py)

The placement read from a link that did not have it yet (a fresh build, or --match sizing its slack from an estimate) settles
on the next link or the one after it. GCC numbers some sections per link (.rodata.CSWTCH.9, .rodata.C.2.0), so a placement
read from other code can name one that has moved on: every link is checked, the last one too, and up to three relinks follow the
last link without a placement. One that still moves after them is reported and kept. A placement can stop
linking: one left in an incremental build dir by other code, or one read from a link that still had such a placement (the
K2_SELFTEST=1 window assert then fails). Either way the image is linked once without any placement and the loop starts
again from that link, as a fresh build does. A link that fails without a placement is a real error.
"""
import argparse
import filecmp
import os
import subprocess
import sys

RELINKS = 3   # relinks after the last link without a placement (a fresh build takes two; one more when names moved meanwhile)


def converge(link, place, pins, fill, log=print, relinks=RELINKS):
    """Run the loop with `link()` and `place()` (each True on success). True when the last link succeeded."""
    def clear():
        for p in (pins, fill):
            with open(p, "w"):
                pass

    def fresh(why):
        log(why)
        clear()
        return link()

    for p in (pins, fill):   # a fresh build dir: empty fragments, so link.ld's INCLUDEs resolve
        if not os.path.exists(p):
            clear()
    clean = all(os.path.getsize(p) == 0 for p in (pins, fill))   # the last good link had no placement
    if not link():
        if clean or not fresh("the last zero-wait placement no longer links: relink without it"):
            return False
        clean = recovered = True
    else:
        recovered = False
    left = relinks
    names = iter(("second", "third", "fourth", "fifth", "sixth", "seventh"))
    while True:
        if not place():
            return False
        new_pins, new_fill = pins + ".new", fill + ".new"
        if filecmp.cmp(new_pins, pins, shallow=False) and filecmp.cmp(new_fill, fill, shallow=False):
            os.remove(new_pins)
            os.remove(new_fill)
            return True
        if left == 0:
            os.remove(new_pins)
            os.remove(new_fill)
            log("zero-wait placement not stable after the last relink: kept as linked")
            return True
        os.replace(new_pins, pins)
        os.replace(new_fill, fill)
        log(f"zero-wait placement changed: {next(names, 'another')} link")
        left -= 1
        if link():
            clean = False
            continue
        if clean or recovered:   # dropping it again would lead to the same one
            return False
        recovered = True
        if not fresh("the new zero-wait placement does not link (read from a link with a stale one): relink without it"):
            return False
        clean = True
        left = relinks


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", required=True)
    ap.add_argument("--pins", required=True)
    ap.add_argument("--fill", required=True)
    ap.add_argument("--link", required=True)
    ap.add_argument("--place", required=True)
    a = ap.parse_args(argv)

    def run(cmd):
        return subprocess.run(cmd, shell=True).returncode == 0

    def log(msg):
        print(f"  LD    {a.target} ({msg})", flush=True)

    return 0 if converge(lambda: run(a.link), lambda: run(a.place), a.pins, a.fill, log) else 1


if __name__ == "__main__":
    sys.exit(main())
