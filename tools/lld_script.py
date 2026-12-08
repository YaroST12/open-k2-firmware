#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Rewrite link.ld for lld 19 (the CLANG=1 build); GNU ld links link.ld as it is.

lld 19 differs from GNU ld on the RAM OVERLAY (the mode tenants, k2/drivers/mode_ram.hpp):
  - it parses neither NOCROSSREFS nor an assignment (. = ALIGN(8)) inside an overlay member, nor "> RAM" after it;
  - an address-less OVERLAY places its members one after another, so the copy names the start (_sbss);
  - every member advances the RAM region's cursor by its size, so the members go to an alias region (RAM_OVL)
    and .bss is placed explicitly at the overlay start + the largest member, 8-aligned (GNU's dot after the overlay);
  - the members' load addresses run on one after another (as in GNU ld), so .bss loads after the last one,
    or lld reports a load-address overlap.
It also lets a Clang-only flash or hot-window overflow link (see the end of main): the gate warns on it.
Every rewrite must match exactly once: a changed link.ld fails here instead of linking a wrong layout.
Usage: lld_script.py <in.ld> <out.ld>
"""
import re
import sys


def sub1(pattern, repl, text, what, flags=re.M):
    out, n = re.subn(pattern, repl, text, flags=flags)
    if n != 1:
        sys.exit(f"lld_script.py: {what}: {n} matches, expected 1 (link.ld changed?)")
    return out


def main(src, dst):
    text = open(src, encoding="utf-8").read()
    text = sub1(r"^(\s*)(RAM\s+\(rwx\)\s*:\s*ORIGIN\s*=\s*(\S+),\s*LENGTH\s*=\s*(\S+))",
                lambda m: f"{m[1]}RAM_OVL (w) : ORIGIN = {m[3]}, LENGTH = {m[4]}\n{m[1]}{m[2]}", text, "MEMORY RAM")
    m = re.search(r"^\s*OVERLAY\s*:\s*NOCROSSREFS\s*\n\s*\{\n(.*?)^\s*\}\s*>\s*RAM\s*$", text, re.M | re.S)
    if not m or len(re.findall(r"^\s*OVERLAY\b", text, re.M)) != 1:
        sys.exit("lld_script.py: OVERLAY : NOCROSSREFS { ... } > RAM not found once (link.ld changed?)")
    body = m[1]
    members = re.findall(r"^\s*(\.[\w.]+)\s*$", body, re.M)
    if len(members) < 2:
        sys.exit(f"lld_script.py: overlay members {members}: expected at least 2")
    body = re.sub(r"^\s*\.\s*=\s*ALIGN\(8\);\s*\n", "", body, flags=re.M)
    if re.search(r"^\s*\.\s*=", body, re.M):
        sys.exit("lld_script.py: an assignment other than ALIGN(8) inside the overlay")
    text = text[:m.start()] + "  OVERLAY _sbss :\n  {\n" + body + "  }" + text[m.end():]
    size = f"SIZEOF({members[-1]})"
    for sec in reversed(members[:-1]):
        size = f"MAX(SIZEOF({sec}), {size})"
    last = members[-1]
    text = sub1(r"^(\s*)\.bss\s*:\s*$",
                lambda mm: f"{mm[1]}.bss ALIGN(_sbss + {size}, 8) : AT(LOADADDR({last}) + SIZEOF({last}))", text, ".bss")
    # A check build, never flashed: a Clang-only overflow must still link so the gate can WARN with the bytes over (gate.py
    # clang_verdict). FLASH runs to the 1 MB end of the part, _flash_end (memstat) keeps the real app end, and the hot-block
    # ASSERT goes (the gate measures __hot_end). The RAM / stack ASSERTs stay.
    flash = re.search(r"^\s*FLASH\s+\(rx\)\s*:\s*ORIGIN\s*=\s*(0x[0-9A-Fa-f]+),\s*LENGTH\s*=\s*(\w+)", text, re.M)
    if not flash:
        sys.exit("lld_script.py: MEMORY FLASH not found (link.ld changed?)")
    wide = 0x08100000 - int(flash[1], 16)
    text = sub1(r"^(\s*FLASH\s+\(rx\)\s*:\s*ORIGIN\s*=\s*0x[0-9A-Fa-f]+,\s*LENGTH\s*=\s*)\w+",
                lambda mm: f"{mm[1]}{wide}", text, "MEMORY FLASH")
    text = sub1(r"^(_flash_end\s*=\s*ORIGIN\(FLASH\)\s*\+\s*)LENGTH\(FLASH\);", lambda mm: f"{mm[1]}{flash[2]};", text, "_flash_end")
    text = sub1(r"^[ \t]*ASSERT\(__hot_end\s*<=.*\n", "", text, "hot-block ASSERT")
    open(dst, "w", encoding="utf-8").write(text)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
