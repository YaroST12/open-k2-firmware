#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Proves on the linked image that the link's assembly rewrites (tools/link_as.py) changed no function's instruction stream.

usage: outline_check.py --input ASM --elf ELF --map MAP [--as-flags FLAGS] [--report JSON]

ASM is what the compiler wrote, saved before any rewrite. It is assembled as it is, and each of its functions is walked
together with the image, one instruction of each at a time, over every path from the entry (branches, jump tables, IT blocks).
A bl or b into a piece (k2_outlined_*) is followed on the image's side only, so the pieces are inlined back. The walk fails on
the first pair that is not the same instruction: the same bytes, or for a PC-relative or relocated one the same mnemonic and
registers with a target, literal or address that corresponds. It shares no code with the outliner.

It also fails when
  - LR is read (used, saved, returned through) while a call into a piece has overwritten it
  - a called piece writes SP or LR, or calls; a piece reached by a jump writes SP other than in its return
  - a piece is entered from code in the hot block, in RAM, on an interrupt or fault path, or in the boot code
  - a byte of a piece is not reached from any function
k2_memzero (tools/asm_memzero.py) is checked the same way: a missing movs r1, #0 must meet a call of the helper before
anything touches r1 or reads the flags.

Not covered: code no path reaches (counted), the objects outside the LTO unit, and the data sections: the passes write neither.
"""
import argparse
import collections
import json
import re
import shlex
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

PIECE = "k2_outlined_"
HELPER, CLEAR = "k2_memzero", "memset"
BOOT = ("Reset_Handler", "k2_reset_main")
CC = "eq|ne|cs|cc|mi|pl|vs|vc|hi|ls|ge|lt|gt|le"

LINE = re.compile(r"\s*([0-9a-f]+):\t(\S+)(?:\t([^@]*))?")
HEAD = re.compile(r"Disassembly of section (.*):$")
BRANCH = re.compile(r"(?:b(?:%s)?|bl(?:%s)?|cbn?z)$" % (CC, CC))
LR = re.compile(r"\b(?:lr|r14)\b")
PC = re.compile(r"\b(?:pc|r15)\b")
R1 = re.compile(r"\br1\b")
NEW_LR = re.compile(r"(?:mov|movs|mvn|movw|add|adds|addw|sub|subs|subw|rsb|and|orr|eor|bic|lsl|lsr|asr|ror|mul|mla|udiv|sdiv|ubfx|sbfx|"
                    r"uxtb|uxth|sxtb|sxth|clz|ldr|ldrb|ldrh|ldrsb|ldrsh)$")
QUIET = re.compile(r"(?:mov|movs|movw|movt|add|adds|addw|sub|subs|subw|ldr|ldrh|ldrb|ldrd|lsls|lsrs|uxtb|uxth)$")   # no flag is read
SP_WRITE = re.compile(r"^(?:sp|r13)(?:!|,(?! \{))|\[(?:sp|r13)[^\]]*\]!|\[(?:sp|r13)\], ")
R_ABS32, R_CALL, R_JUMP24, R_MOVW, R_MOVT = 2, 10, 30, 47, 48
MERGE, STRINGS = 0x10, 0x20


class Mismatch(Exception):
    pass


class Elf:
    def __init__(self, data):
        self.data = data
        table, (entry, count, names) = struct.unpack_from("<I", data, 32)[0], struct.unpack_from("<HHH", data, 46)
        heads = [struct.unpack_from("<10I", data, table + entry * k) for k in range(count)]
        self.names = [self.text(heads[names][4] + h[0]) for h in heads]
        self.heads = heads       # name, type, flags, addr, offset, size, link, info, align, entsize
        self.symbols, self.relocs = [], {}
        for h in heads:
            if h[1] == 2:        # SHT_SYMTAB
                strings = heads[h[6]][4]
                for at in range(h[4], h[4] + h[5], 16):
                    name, value, size, info, _, where = struct.unpack_from("<IIIBBH", data, at)
                    self.symbols.append((self.text(strings + name), value, size, info & 15, info >> 4, where))
            elif h[1] == 9:      # SHT_REL
                self.relocs[h[7]] = {at: (info & 255, info >> 8)
                                     for at, info in struct.iter_unpack("<II", data[h[4]:h[4] + h[5]])}

    def text(self, at):
        return self.data[at:self.data.index(b"\0", at)].decode(errors="surrogateescape")

    def bytes_of(self, k):
        h = self.heads[k]
        return self.data[h[4]:h[4] + h[5]] if h[1] != 8 else b""


def listing(text):
    """{section name: {address: (mnemonic without .n/.w, operands)}} of an objdump -d; data words are left out."""
    out, cur = {}, None
    for line in text.split("\n"):
        m = LINE.match(line)
        if m:
            mn = m.group(2)
            if mn[0] != ".":
                cur[int(m.group(1), 16)] = (mn[:-2] if mn.endswith((".n", ".w")) else mn, (m.group(3) or "").strip())
        elif line.startswith("Disassembly"):
            cur = out.setdefault(HEAD.match(line).group(1), {})
    return out


def lto_sections(map_text):
    """{input section name: [(address, size)]} of the LTO unit's sections the linker kept."""
    out = {}
    body = map_text[max(map_text.find("Linker script and memory map"), 0):]
    for m in re.finditer(r"^ (\.?[^\s*]\S*)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+) \S*\.ltrans\.o$", body, re.M):
        out.setdefault(m.group(1), []).append((int(m.group(2), 16), int(m.group(3), 16)))
    return out


def moves_sp(mn, ops):
    if mn in ("push", "pop", "vpush", "vpop"):
        return True
    m = SP_WRITE.search(ops)
    return bool(m) and not (m.start() == 0 and mn in ("cmp", "cmn", "tst"))


class Image:
    """The linked ELF: bytes and instructions by address, symbols by name, the pieces."""

    def __init__(self, elf, listed):
        self.elf = elf
        self.code = {a: i for section in listed.values() for a, i in section.items()}
        self.loads = [(h[3], h[3] + h[5], h[4]) for h in elf.heads if h[2] & 2 and h[1] == 1]
        self.symbols = {}
        for name, value, size, kind, bind, where in elf.symbols:
            if where and kind != 3 and name[:1] != "$":
                self.symbols.setdefault(name, []).append((value, size, bind))
        self.pieces = sorted((v[0][0] & ~1, (v[0][0] & ~1) + v[0][1], n) for n, v in self.symbols.items() if n.startswith(PIECE))
        self.piece_at = {a: n for lo, hi, n in self.pieces for a in range(lo, hi, 2)}

    def read(self, addr, n):
        for lo, hi, at in self.loads:
            if lo <= addr and addr + n <= hi:
                return self.elf.data[at + addr - lo:at + addr - lo + n]
        raise Mismatch(f"no image bytes at {addr:08x}")

    def one(self, name):
        found = {s[0] for s in self.symbols.get(name, ())}
        return found.pop() if len(found) == 1 else None


def size_at(data, off):
    return 4 if data[off + 1] >> 3 in (0x1D, 0x1E, 0x1F) else 2


State = collections.namedtuple("State", "o i back dirty pending block")
# o, i: the next instruction in the object's section and in the image. back: where the called piece returns to. dirty: LR holds
# the image's own return address. pending: a dropped movs r1, #0 waits for its call. block: instructions left in the IT block.


class Check:
    def __init__(self, obj, listed, image, where, tables):
        self.obj, self.listed, self.image, self.where, self.tables = obj, listed, image, where, tables
        self.reached, self.entered, self.edges = set(), collections.defaultdict(set), collections.defaultdict(set)
        self.walked = self.copied = self.dead = self.steps = 0

    # -- what a relocated or PC-relative field stands for ------------------------------------------------------------------

    def place(self, section):
        found = self.where.get(self.obj.names[section], ())
        if len(found) != 1:
            raise Mismatch(f"section {self.obj.names[section]} is in the map {len(found)} times")
        return found[0][0]

    def same_address(self, symbol, addend, value, low16=False):
        """Does the image's value name the thing the object's symbol + addend names?"""
        name, at, _, kind, _, section = self.obj.symbols[symbol]
        mask = 0xFFFF if low16 else 0xFFFFFFFF
        if section == 0:
            want = self.image.one(name) if name in self.image.symbols else 0
            return want is not None and (want + addend) & mask == value
        if section == 0xFFF1:
            return (at + addend) & mask == value
        head = self.obj.heads[section]
        if head[2] & MERGE:       # the linker moved the constant: compare what is there
            data, off = self.obj.bytes_of(section), at + addend
            end = data.index(b"\0", off) + 1 if head[2] & STRINGS else off - off % head[9] + head[9]
            if low16:
                value += self.strings_base(value)
            return self.image.read(value, end - off) == data[off:end]
        return (self.place(section) + at + addend) & mask == value

    def strings_base(self, low):
        """The upper half of an address in the packed strings' section, whose offsets the code loads with one movw."""
        for name, h in zip(self.image.elf.names, self.image.elf.heads):
            if name == ".k2_strpack":
                for high in range(h[3] >> 16, (h[3] + h[5] >> 16) + 1):
                    if h[3] <= (high << 16) + low < h[3] + h[5]:
                        return high << 16
        return 0

    def same_word(self, section, off, value, data):
        """A literal: the object's word (with its relocation) against the image's."""
        word, reloc = struct.unpack_from("<I", data, off)[0], self.obj.relocs.get(section, {}).get(off)
        if reloc is None:
            return word == value
        if reloc[0] != R_ABS32:
            raise Mismatch(f"relocation type {reloc[0]} in a literal")
        self.refer(section, reloc[1])
        return self.same_address(reloc[1], word, value)

    def refer(self, section, symbol):
        name, _, _, kind, _, where = self.obj.symbols[symbol]
        self.edges[section].add(where if where not in (0, 0xFFF1) else name)

    @staticmethod
    def imm16(raw):
        a, b = struct.unpack("<HH", raw)
        return (a & 15) << 12 | (a >> 10 & 1) << 11 | (b >> 12 & 7) << 8 | b & 255

    # -- the walk ----------------------------------------------------------------------------------------------------------

    def function(self, section, entry):
        """Walk one function from its entry; the set of object offsets reached."""
        code = self.listed.get(self.obj.names[section], {})
        self.data, self.code_o, self.section = self.obj.bytes_of(section), code, section
        self.rel = self.obj.relocs.get(section, {})
        start = State(entry, self.place(section) + entry, None, False, False, 0)
        if entry and self.has_pieces(section):
            raise Mismatch("a rewritten section with more than one function")
        seen, todo = {start}, [start]
        while todo:
            s = todo.pop()
            for t in self.step(s):
                if t not in seen:
                    seen.add(t)
                    todo.append(t)
        self.steps += len(seen)
        return {s.o for s in seen}

    def has_pieces(self, section):
        at, size = self.where[self.obj.names[section]][0]
        return size != len(self.obj.bytes_of(section))

    def step(self, s):
        """The states that follow s; raises Mismatch."""
        o, i, back, dirty, pending, block = s
        image = self.image
        for _ in range(3):        # into a piece, or back out of one, on the image's side alone
            here = image.code.get(i)
            if here is None and image.read(i, 2) == self.data[o:o + 2] == b"\x00\xde" and i not in image.piece_at:
                return []         # .short 0xDE00, the undefined instruction of fault::trigger: it traps
            if here is None:
                raise Mismatch(f"+{o:x}: no instruction in the image at {i:08x}")
            piece = image.piece_at.get(i)
            if piece:
                self.reached.add(i)
            if here[0] in ("b", "bl") and int(here[1].split()[0], 16) in image.piece_at:
                if block or back is not None or piece:
                    raise Mismatch(f"+{o:x}: a jump into a piece at {i:08x} from inside an IT block or a piece")
                self.entered[self.section].add(i)
                if here[0] == "bl":
                    back, dirty = i + 4, True
                i = int(here[1].split()[0], 16)
            elif back is not None and here == ("bx", "lr") and not block:
                i, back = back, None
            else:
                break
        else:
            raise Mismatch(f"+{o:x}: the image jumps on and on at {i:08x}")

        mine = self.code_o.get(o)
        if mine is None:
            raise Mismatch(f"+{o:x}: the function runs into data")
        size, size_i = size_at(self.data, o), size_at(image.read(i, 2), 0)
        raw, raw_i = self.data[o:o + size], image.read(i, size_i)
        mn, ops = mine
        mn_i, ops_i = here

        if mine == ("movs", "r1, #0") and raw != raw_i and not (block or pending):
            return [State(o + 2, i, back, dirty, True, 0)]
        if pending and (mn, mn_i) not in (("bl", "bl"), ("bl", "b")):
            if not QUIET.match(mn) or R1.search(ops) or (PC.search(ops) and "[pc, #" not in ops):
                raise Mismatch(f"+{o:x}: {mn} {ops} between a dropped movs r1, #0 and its call")

        if back is not None and (LR.search(ops_i) or moves_sp(mn_i, ops_i) or mn_i.startswith("bl")):
            raise Mismatch(f"+{o:x}: a called piece touches SP or LR at {i:08x}: {mn_i} {ops_i}")
        leaves = bool(PC.search(ops)) and (mn.startswith(("pop", "ldm")) or (mn.startswith("ldr") and ops.startswith("pc, [sp], #")))
        if image.piece_at.get(i) and moves_sp(mn_i, ops_i) and not leaves:
            raise Mismatch(f"+{o:x}: a piece moves SP at {i:08x}: {mn_i} {ops_i}")

        block_next = len(mn) - 1 if mn.startswith("it") else max(block - 1, 0)
        on = State(o + size, i + size_i, back, dirty, pending, block_next)

        # calls
        if mn in ("bl", "blx") and not block:
            jump = {"bl": "b", "blx": "bx"}[mn]
            if mn_i != (jump if back is not None else mn):
                raise Mismatch(f"+{o:x}: {mn} {ops} is {mn_i} {ops_i} at {i:08x}")
            if mn == "bl":
                self.same_target(o, ops, ops_i, pending)
            elif ops != ops_i or (LR.search(ops) and dirty):
                raise Mismatch(f"+{o:x}: blx {ops} is {ops_i} at {i:08x}")
            if o + size not in self.code_o:      # a call that does not return
                return []
            return [State(o + size, back if back is not None else i + size_i, None, False, False, 0)]

        if LR.search(ops) or mn.startswith("push") and LR.search(ops):
            fresh = not block and (mn == "pop" or (mn.startswith("ldm") and not LR.search(ops.split("{")[0])) or (NEW_LR.match(mn) and ops.startswith("lr, ") and not LR.search(ops[3:])))
            if dirty and not fresh:
                raise Mismatch(f"+{o:x}: {mn} {ops} reads LR after a call into a piece")
            if fresh:
                on = on._replace(dirty=False)

        if BRANCH.match(mn):
            if mn != mn_i:
                raise Mismatch(f"+{o:x}: {mn} {ops} is {mn_i} {ops_i} at {i:08x}")
            if o in self.rel:                    # a tail call: LR must be the caller's
                self.same_target(o, ops, ops_i, False)
                if dirty or back is not None:
                    raise Mismatch(f"+{o:x}: a tail call after a call into a piece")
                return [on] if block or mn != "b" else []
            if back is not None or image.piece_at.get(i):
                raise Mismatch(f"+{o:x}: a local branch in a piece at {i:08x}")
            to, to_i = ops.split(", ")[-1].split()[0], ops_i.split(", ")[-1].split()[0]
            if ops.split(", ")[:-1] != ops_i.split(", ")[:-1]:
                raise Mismatch(f"+{o:x}: {mn} {ops} is {ops_i} at {i:08x}")
            out = [on._replace(o=int(to, 16), i=int(to_i, 16), block=0)]
            return out if mn == "b" and not block else [on, *out]

        if mn in ("tbb", "tbh"):
            if raw != raw_i or not ops.startswith("[pc"):
                raise Mismatch(f"+{o:x}: {mn} {ops} is {mn_i} {ops_i} at {i:08x}")
            return self.table(s._replace(i=i, back=back, dirty=dirty), 1 if mn == "tbb" else 2)
        if ops.startswith("pc, [r") and ops.endswith(", lsl #2]"):
            return self.far_table(s._replace(i=i, back=back, dirty=dirty), ops, ops_i)
        if self.table_base(self.code_o, o + size, ops.split(",")[0]) == o:       # adr rN, table; ldr pc, [rN, rM, lsl #2]
            if (mn, ops.split(",")[0]) != (mn_i, ops_i.split(",")[0]) or back is not None or piece:
                raise Mismatch(f"+{o:x}: {mn} {ops} is {mn_i} {ops_i} at {i:08x}")
            return [on]

        if "[pc, #" in ops:                      # a literal
            if mn != mn_i or ops.split("[")[0] != ops_i.split("[")[0]:
                raise Mismatch(f"+{o:x}: {mn} {ops} is {mn_i} {ops_i} at {i:08x}")
            at, at_i = (int(re.search(r"\[pc, #(-?\d+)", t).group(1)) for t in (ops, ops_i))
            at, at_i = (o + 4 & ~3) + at, (i + 4 & ~3) + at_i
            width = 8 if mn in ("ldrd", "vldr") and not ops.startswith("s") else 4
            for w in range(0, width, 4):
                if at % 4 or not self.same_word(self.section, at + w, struct.unpack("<I", image.read(at_i + w, 4))[0], self.data):
                    raise Mismatch(f"+{o:x}: the literal of {mn} {ops} differs at {at_i:08x}")
            return [on]

        if PC.search(ops) and not leaves:
            raise NotImplementedError(f"{mn} {ops}")
        if o in self.rel:                        # movw / movt of an address
            kind, symbol = self.rel[o]
            self.refer(self.section, symbol)
            if kind not in (R_MOVW, R_MOVT) or mn != mn_i or ops.split(",")[0] != ops_i.split(",")[0]:
                raise Mismatch(f"+{o:x}: relocation type {kind} on {mn} {ops}")
            if kind == R_MOVT:
                raise NotImplementedError("movt of an address")
            if not self.same_address(symbol, self.imm16(raw), self.imm16(raw_i), low16=True):
                raise Mismatch(f"+{o:x}: {mn} {ops} loads another address at {i:08x}")
            return [on]
        if raw != raw_i:
            raise Mismatch(f"+{o:x}: {mn} {ops} is {mn_i} {ops_i} at {i:08x}")
        if (leaves or mn in ("bx", "udf")) and not block:
            return []
        return [on]

    def same_target(self, o, ops, ops_i, pending):
        """A call or a tail call: the same function, through a linker stub at most."""
        to = int(ops_i.split()[0], 16)
        if o in self.rel:
            kind, symbol = self.rel[o]
            if kind not in (R_CALL, R_JUMP24):
                raise Mismatch(f"+{o:x}: relocation type {kind} on a call")
            self.refer(self.section, symbol)
            name = self.obj.symbols[symbol][0]
            if pending:
                if name != CLEAR or to != (self.image.one(HELPER) or 0) & ~1:
                    raise Mismatch(f"+{o:x}: a dropped movs r1, #0 meets a call of {name}")
                return
            same = self.same_address(symbol, 0, to) or self.same_address(symbol, 0, to | 1) or self.stub(symbol, to)
        else:
            same = not pending and to == self.place(self.section) + int(ops.split()[0], 16)
        if not same:
            raise Mismatch(f"+{o:x}: the call goes to {ops_i}")

    def stub(self, symbol, to):
        """ldr.w pc, [pc, #0]; .word target: the linker's way to a function out of a bl's range (RAM code)."""
        try:
            raw = self.image.read(to, 8)
        except Mismatch:
            return False
        return raw[:4] == b"\x5f\xf8\x00\xf0" and self.same_address(symbol, 0, struct.unpack("<I", raw[4:])[0])

    def table(self, s, width):
        """The jumps of tbb / tbh: as many as the assembly lists behind it."""
        fmt, out = {1: "<B", 2: "<H"}[width], []
        for k in range(self.entries(s)):
            a = struct.unpack_from(fmt, self.data, s.o + 4 + k * width)[0]
            b = struct.unpack(fmt, self.image.read(s.i + 4 + k * width, width))[0]
            out.append(s._replace(o=s.o + 4 + 2 * a, i=s.i + 4 + 2 * b))
        return out

    def entries(self, s):
        """How many entries the jump table of the instruction at s has: the n-th table of the function in the assembly."""
        jumps = sorted(o for o, (mn, ops) in self.code_o.items() if mn in ("tbb", "tbh") or ops.startswith("pc, [r"))
        counts = self.tables.get(self.name, ())
        if len(jumps) != len(counts) or s.back is not None or s.block or s.i in self.image.piece_at:
            raise Mismatch(f"+{s.o:x}: {len(jumps)} table jumps, {len(counts)} tables in the assembly")
        return counts[jumps.index(s.o)]

    @staticmethod
    def table_base(code, at, reg):
        """The address of the adr reg, table right before the table jump at 'at', None when there is no such pair."""
        if not code.get(at, ("", ""))[1].startswith(f"pc, [{reg}, "):
            return None
        return next((at - d for d in (2, 4) if code.get(at - d, ("", ""))[1].startswith(f"{reg}, pc, #")), None)

    def far_table(self, s, ops, ops_i):
        """adr rN, table; ldr pc, [rN, rM, lsl #2]: words with the addresses."""
        reg, out = ops[5:].split(",")[0], []
        adr, adr_i = self.table_base(self.code_o, s.o, reg), self.table_base(self.image.code, s.i, reg)
        if ops != ops_i or adr is None or adr_i is None:
            raise Mismatch(f"+{s.o:x}: ldr {ops} is {ops_i} at {s.i:08x}")
        at = (adr + 4 & ~3) + int(self.code_o[adr][1].split("#")[1])
        at_i = (adr_i + 4 & ~3) + int(self.image.code[adr_i][1].split("#")[1])
        for k in range(0, 4 * self.entries(s), 4):
            reloc = self.rel.get(at + k)
            if reloc is None or reloc[0] != R_ABS32 or self.obj.symbols[reloc[1]][5] != self.section:
                raise Mismatch(f"+{s.o:x}: entry {k // 4} of the jump table")
            a = struct.unpack_from("<I", self.data, at + k)[0] + self.obj.symbols[reloc[1]][1]
            out.append(s._replace(o=a & ~1, i=struct.unpack("<I", self.image.read(at_i + k, 4))[0] & ~1))
        return out

    def untouched(self, section):
        """A section the walk cannot follow: it must be in the image byte for byte, relocated fields aside."""
        data, (at, size) = self.obj.bytes_of(section), self.where[self.obj.names[section]][0]
        got, k = self.image.read(at, size), 0
        if size != len(data):
            raise Mismatch("not followed, and its size changed")
        relocs = self.obj.relocs.get(section, {})
        while k < size:
            if k in relocs:
                kind, symbol = relocs[k]
                self.refer(section, symbol)
                if kind == R_ABS32 and not self.same_word(section, k, struct.unpack_from("<I", got, k)[0], data):
                    raise Mismatch(f"+{k:x}: another address")
                k += 4
            elif data[k] != got[k]:
                raise Mismatch(f"+{k:x}: not followed, and its bytes changed")
            else:
                k += 1

    def run(self):
        """Check every function; [(name, message)] of those that fail."""
        errors, sections = [], collections.defaultdict(list)
        for name, value, _, kind, _, section in self.obj.symbols:
            if kind == 2 and 0 < section < 0xFF00:
                sections[section].append((value & ~1, name))
        for section, entries in sections.items():
            if self.obj.names[section] not in self.where:
                continue                         # discarded by the linker
            self.name = min(entries)[1]
            try:
                reached = set()
                try:
                    for entry in sorted({e for e, _ in entries}):
                        reached |= self.function(section, entry)
                    self.walked += 1
                    self.dead += sum(self.code_o[o][0] != "nop" for o in self.code_o.keys() - reached)
                except NotImplementedError:
                    self.untouched(section)
                    self.copied += 1
            except (Mismatch, KeyError, ValueError, IndexError) as e:
                errors.append((entries[0][1], f"{e}" if isinstance(e, Mismatch) else repr(e)))
        return errors + self.rules(sections)

    def rules(self, sections):
        """Pieces fully used, and none used where the pass must stay away."""
        errors, image = [], self.image
        missing = sorted({image.piece_at[a] for a in image.piece_at if a in image.code and a not in self.reached})
        errors += [(n, "a piece with code no function reaches") for n in missing]
        name_of = {s: e[0][1] for s, e in sections.items()}
        by_name = {n: s for s, e in sections.items() for _, n in e}
        table = self.obj.names.index(".isr_vector") if ".isr_vector" in self.obj.names else None
        roots = [self.obj.symbols[sym] for _, sym in self.obj.relocs.get(table, {}).values()] if table else []
        roots = [r[5] for r in roots if r[3] == 2 and r[0] not in BOOT]
        if not roots:
            errors.append(("vector table", "no handler found"))
        seen, todo = set(roots), list(roots)
        while todo:
            for t in self.edges.get(todo.pop(), ()):
                t = by_name.get(t, t)
                if t in name_of and t not in seen:
                    seen.add(t)
                    todo.append(t)
        lo, hi = ((image.one(n) or 0) for n in ("__hot_start", "__hot_end"))
        for s in self.entered:
            at = self.place(s)
            why = "an interrupt or fault path" if s in seen else "boot code" if name_of[s] in BOOT else \
                "RAM code" if at >= 0x20000000 else "the hot block" if lo <= at < hi else None
            if why:
                errors.append((name_of[s], f"uses a piece, but it is {why}"))
        return errors


def object_listing(path):
    """(Elf, {section: {offset: instruction}}) of an object. objdump looks a symbol up among all that share an address, and in an
    object every section starts at 0 (24 s for this one), so a copy with the sections side by side is what it reads."""
    data = bytearray(path.read_bytes())
    obj, at, base = Elf(bytes(data)), 0x08000000, {}
    table, entry = struct.unpack_from("<I", data, 32)[0], struct.unpack_from("<H", data, 46)[0]
    for k, h in enumerate(obj.heads):
        if h[2] & 4:             # SHF_EXECINSTR
            struct.pack_into("<I", data, table + entry * k + 12, at)
            base[obj.names[k]] = at
            at += h[5] + 63 & ~63
    path.write_bytes(data)
    listed = listing(tool("arm-none-eabi-objdump", "-d", "-z", "--no-show-raw-insn", str(path)))

    def local(ops, start):       # a local target back to its offset
        return re.sub(r"\b(8[0-9a-f]{6})( <|$)", lambda m: f"{int(m.group(1), 16) - start:x}{m.group(2)}", ops)
    return obj, {n: {a - base[n]: (mn, local(ops, base[n]) if BRANCH.match(mn) else ops) for a, (mn, ops) in code.items()}
                 for n, code in listed.items()}


def helper_ok(image):
    """k2_memzero is movs r1, #0 and the jump to memset."""
    at = image.one(HELPER)
    if at is None:
        return True          # not one call was joined
    at &= ~1
    jump = image.code.get(at + 2, ("", "0"))
    return image.code.get(at) == ("movs", "r1, #0") and jump[0] == "b" and int(jump[1].split()[0], 16) == (image.one(CLEAR) or 0) & ~1


ENTRY = re.compile(r"\t\.(?:byte|2byte|short|hword|word)\t(?:\(\.L\w+-\.L\w+\)/2|\.L\w+\+1)$")
TABLE_JUMP = re.compile(r"\t(?:tb[bh]\t|ldr\tpc, \[r)")


def code_only(lines, out):
    """Copy the assembly without its debug lines to out; {function: [entries of each jump table, in order]}."""
    tables, name = {}, None
    for line in lines:
        if line.startswith(("\t.loc", "\t.cfi")):
            continue
        out.write(line)
        if line.startswith("\t.type\t"):
            name = line.split("\t")[2].split(",")[0]
        elif TABLE_JUMP.match(line):
            tables.setdefault(name, []).append(0)
        elif name in tables and ENTRY.match(line):
            tables[name][-1] += 1
    return tables


def tool(*cmd):
    r = subprocess.run(cmd, capture_output=True, text=True, errors="surrogateescape")
    if r.returncode:
        raise SystemExit(f"outline_check: {cmd[0]} failed: {r.stderr.strip()[:2000]}")
    return r.stdout


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--input", required=True)
    ap.add_argument("--elf", required=True)
    ap.add_argument("--map", required=True)
    ap.add_argument("--as-flags", default="-mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard")
    ap.add_argument("--report", help="the outliner's report: its count of sites must be the count found here")
    a = ap.parse_args(argv)
    with tempfile.TemporaryDirectory() as d:
        with open(a.input, encoding="utf-8", errors="surrogateescape") as f, \
                open(f"{d}/in.s", "w", encoding="utf-8", errors="surrogateescape") as g:
            tables = code_only(f, g)
        tool("arm-none-eabi-as", *shlex.split(a.as_flags), f"{d}/in.s", "-o", f"{d}/in.o")
        obj, listed = object_listing(Path(d, "in.o"))
    image = Image(Elf(Path(a.elf).read_bytes()), listing(tool("arm-none-eabi-objdump", "-d", "-z", "--no-show-raw-insn", a.elf)))
    check = Check(obj, listed, image, lto_sections(Path(a.map).read_text(errors="replace")), tables)
    errors = check.run()
    if not helper_ok(image):
        errors.append((HELPER, "is not movs r1, #0 and a jump to memset"))
    sites = sum(len(v) for v in check.entered.values())
    if a.report:
        want = json.loads(Path(a.report).read_text())["sites"]
        if want != sites:
            errors.append(("sites", f"the pass replaced {want}, the walk came through {sites}"))
    for name, message in errors[:20]:
        print(f"outline_check: {name}: {message}", file=sys.stderr)
    if errors:
        print(f"outline_check: {len(errors)} errors: the image is not the program the compiler wrote; do not flash it", file=sys.stderr)
        return 1
    print(f"  CHECK {check.walked} functions walked with their pieces inlined back ({check.steps} steps), {check.copied} compared byte "
          f"for byte; {sites} sites in {len(check.entered)} functions, {len(image.pieces)} pieces; {check.dead} unreachable instructions")
    return 0


if __name__ == "__main__":
    sys.exit(main())
