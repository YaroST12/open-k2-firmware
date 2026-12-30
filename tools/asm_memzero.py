#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The assembler of the firmware link (tools/ltoas/as, found by -B): one size rewrite on the LTO output, then the real one.

Every struct clear is a memset(p, 0, n) call that loads r1 first. `movs r1, #0` ... `bl memset` becomes `bl k2_memzero`,
a helper appended here that loads r1 itself: 2 B back per call site. The helper's own jump costs about 3 cycles, so a
deadline function (kind P in tools/zw_hot.txt, and its lambdas) keeps the pair as GCC wrote it. r1 is dead after a call (AAPCS; memset is libc's, so
no interprocedural assumption about it exists), so the pair may be joined when nothing between them reads or writes r1 and
nothing can jump into the middle. An input in which not one call matches fails the build: the compiler's output changed.
"""
import os
import re
import shutil
import sys
from pathlib import Path

from zw_place import base, lambdas_of, read_list

HOT_LIST = Path(__file__).resolve().parent / "zw_hot.txt"

REAL_AS = "arm-none-eabi-as"
MAX_BETWEEN = 4   # instructions allowed between the load and the call (GCC sets r0 and r2 there)

# Appended to the input. It sits in the hot block (link.ld): memset callers run on deadline paths.
HELPER = """\t.section\t.text.k2_memzero,"ax",%progbits
\t.align\t1
\t.global\tk2_memzero
\t.syntax unified
\t.thumb
\t.thumb_func
\t.type\tk2_memzero, %function
k2_memzero:
\tmovs\tr1, #0
\tb.w\tmemset
\t.size\tk2_memzero, .-k2_memzero
"""

CALL = "\tbl\tmemset"
LOAD = "\tmovs\tr1, #0"
# Data processing and loads only: no branch, no IT block, no carry user, no multiple-register form.
PLAIN = re.compile(r"\t(?:mov|movs|movw|movt|mov\.w|add|adds|add\.w|addw|sub|subs|sub\.w|subw|ldr|ldr\.w|ldrh|ldrh\.w|ldrb|ldrb\.w|ldrd|"
                   r"lsls|lsrs|uxtb|uxth)\t(.*)$")
TOUCHES = re.compile(r"\b(?:r1|pc)\b")   # as an operand: read, written or a jump
QUIET = re.compile(r"\t\.(?:loc|cfi_\w+)\b|\s*$|\t?@(?!\s*APP|\s*NO_APP)")   # emits no code
LABEL = re.compile(r"(\.L\w+):\s*$")
REF = re.compile(r"\.L\w+")


def code_refs(lines):
    """The local labels something outside the debug sections points at (a branch, a jump table, a literal)."""
    refs, debug = set(), False
    for line in lines:
        if line.startswith("\t.section\t"):
            debug = line.split("\t")[2].startswith(".debug")
        elif line in ("\t.text", "\t.data", "\t.bss"):
            debug = False
        if debug or LABEL.match(line) or line.startswith("\t.loc"):   # .loc ... view .LVU3 names a view, not a place
            continue
        refs.update(REF.findall(line))
    return refs


FUNCTION = re.compile(r"\t\.type\t([^,]+), %function$")


def deadline(text, hot_list):
    """The functions of the assembly that hot_list (tools/zw_hot.txt) pins as deadline code, their lambdas included."""
    pins = {e[3] for e in read_list(hot_list) if e[0] == "P"}
    names = [m.group(1) for m in map(FUNCTION.match, text.split("\n")) if m]
    keep = {base(n) for n in pins} | lambdas_of([(0, 0, n) for n in names], pins)
    return {n for n in names if base(n) in keep}


def rewrite(text, keep=()):
    """The rewritten assembly and the number of call sites joined; a call in a function named in keep stays as it is."""
    lines = text.split("\n")
    refs = code_refs(lines)
    drop, joined, inside = set(), 0, None
    for i, line in enumerate(lines):
        if line.startswith("\t.type\t"):
            function = FUNCTION.match(line)
            inside = function.group(1) if function else inside
        if line != CALL or inside in keep:
            continue
        between = 0
        for j in range(i - 1, -1, -1):
            cur = lines[j]
            if cur == LOAD:
                drop.add(j)
                lines[i] = "\tbl\tk2_memzero"
                joined += 1
                break
            label = LABEL.match(cur)
            if label:
                if label.group(1) in refs:
                    break
                continue
            if QUIET.match(cur):
                continue
            plain = PLAIN.match(cur)
            if not plain or TOUCHES.search(plain.group(1)) or between == MAX_BETWEEN:
                break
            between += 1
    out = "\n".join(line for i, line in enumerate(lines) if i not in drop)
    return (out + "\n" + HELPER if joined else out), joined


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


def main(argv):
    real = shutil.which(REAL_AS)
    if not real:
        sys.exit(f"asm_memzero: {REAL_AS} is not on PATH")
    found = inputs(argv)
    if "-o" in argv:
        if len(found) != 1:
            sys.exit(f"asm_memzero: expected one assembly input, got {len(found)}: {' '.join(argv)}")
        src = argv[found[0]]
        with open(src, encoding="utf-8", errors="surrogateescape") as f:
            text = f.read()
        out, joined = rewrite(text, deadline(text, HOT_LIST.read_text()))
        if not joined:
            sys.exit("asm_memzero: no `movs r1, #0 ... bl memset` in the link's assembly: the rewrite no longer matches")
        with open(src, "w", encoding="utf-8", errors="surrogateescape") as f:   # gcc's own temporary file
            f.write(out)
    os.execv(real, [real, *argv])


if __name__ == "__main__":
    main(sys.argv[1:])
