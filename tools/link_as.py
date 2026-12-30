#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The assembler of the firmware link (tools/ltoas/as, found by -B): rewrites the LTO output for size, then runs the real one.

  1  tools/asm_memzero.py   the zero load of memset calls moves into a helper
  2  tools/asm_outline.py   repeated sequences of cold code move into shared pieces; only with K2_OUTLINE_DIR in the
                            environment (Makefile: not with K2_OUTLINE=0), where it leaves input.s (the compiler's own code, for
                            tools/outline_check.py) and report.json

A pass that finds less than it expects fails the link: the compiler's output changed.
"""
import json
import os
import shutil
import sys
from pathlib import Path

import asm_memzero
import asm_outline

REAL_AS = "arm-none-eabi-as"
TOOLS = Path(__file__).resolve().parent
TEXT = {"encoding": "utf-8", "errors": "surrogateescape"}


def inputs(argv):
    """The positions of the assembly inputs: every argument that is no option and no option's value."""
    found, skip = [], False
    for i, arg in enumerate(argv):
        if skip:
            skip = False
        elif arg in ("-o", "-I", "--defsym"):
            skip = True
        elif not arg.startswith("-"):
            found.append(i)
    return found


def options(argv):
    """The command line without its input and its output."""
    drop = set(inputs(argv)) | {i for i, a in enumerate(argv) if a == "-o" or (i and argv[i - 1] == "-o")}
    return [a for i, a in enumerate(argv) if i not in drop]


def rewrite(text, out_dir, assembler):
    """The rewritten assembly; out_dir None leaves the outliner out."""
    hot = (TOOLS / "zw_hot.txt").read_text()
    keep = asm_outline.read_keep((TOOLS / "outline_keep.txt").read_text())
    cut = asm_outline.debug_start(text)
    code, joined = asm_memzero.rewrite(text[:cut], asm_memzero.deadline(text[:cut], hot))
    if not joined:
        sys.exit("asm_memzero: no movs r1, #0 ... bl memset in the link's assembly: the rewrite no longer matches")
    if out_dir:
        out_dir.mkdir(parents=True, exist_ok=True)
        (out_dir / "input.s").write_text(text[:cut], **TEXT)
        code, report = asm_outline.rewrite(code, asm_memzero.code_refs(code.split("\n")), hot, keep,
                                           lambda texts: asm_outline.assembled_sizes(texts, assembler))
        (out_dir / "report.json").write_text(json.dumps(report, indent=1) + "\n")
        print(f"  OL    {report['sites']} sites, {report['bodies']} pieces of {report['body_bytes']} B, {report['saved']} B saved",
              file=sys.stderr)
        if report["sites"] < asm_outline.MIN_SITES:
            sys.exit(f"asm_outline: {report['sites']} sites, expected {asm_outline.MIN_SITES}: the pass no longer matches the "
                     "compiler's output (K2_OUTLINE=0 links without it)")
        if report["unlisted"]:
            print(f"  OL    {len(report['unlisted'])} functions the selftest measures are not in tools/outline_keep.txt "
                  f"({out_dir}/report.json, unlisted)", file=sys.stderr)
    return code + text[cut:]


def main(argv):
    real = shutil.which(REAL_AS)
    if not real:
        sys.exit(f"link_as: {REAL_AS} is not on PATH")
    if "-o" in argv:
        found = inputs(argv)
        if len(found) != 1:
            sys.exit(f"link_as: expected one assembly input, got {len(found)}: {' '.join(argv)}")
        src = Path(argv[found[0]])
        out_dir = os.environ.get("K2_OUTLINE_DIR")
        src.write_text(rewrite(src.read_text(**TEXT), Path(out_dir) if out_dir else None, [real, *options(argv)]), **TEXT)
    os.execv(real, [real, *argv])     # src is gcc's own temporary file


if __name__ == "__main__":
    main(sys.argv[1:])
