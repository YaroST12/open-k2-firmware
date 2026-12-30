#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/outline_check.py: what the walk accepts as the same program and what it must report. No ARM toolchain on the host, so a
few instructions are encoded here."""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import outline_check as oc   # noqa: E402

BASE, PIECE, FOO, BAR, SET, ZERO = 0x08050000, 0x08060000, 0x08070000, 0x08070100, 0x08070200, 0x08070300
P = oc.PIECE + "1"
CODES = {"push {r4, lr}": 0xB510, "pop {r4, pc}": 0xBD10, "bx lr": 0x4770, "bx r3": 0x4718, "blx r3": 0x4798, "mov r3, lr": 0x4673,
         "mov lr, r3": 0x469E, "mov r0, lr": 0x4670, "add sp, #8": 0xB002, "sub sp, #8": 0xB082, "movs r1, #0": 0x2100, "movs r1, #1": 0x2101,
         "movs r2, #4": 0x2204, "movs r0, #1": 0x2001, "movs r0, #2": 0x2002, "adds r3, #1": 0x3301, "cmp r0, #0": 0x2800,
         "ldr r3, [sp, #4]": 0x9B01, "mov r1, r2": 0x4611, "adcs r3, r3": 0x415B, "it eq": 0xBF08, "moveq r0, #1": 0x2001, "nop": 0xBF00}


def wide(offset, link):
    offset >>= 1
    s, j1, j2 = offset >> 23 & 1, offset >> 22 & 1, offset >> 21 & 1
    return struct.pack("<HH", 0xF000 | s << 10 | offset >> 11 & 0x3FF,
                       (0xD000 if link else 0x9000) | (1 ^ j1 ^ s) << 13 | (1 ^ j2 ^ s) << 11 | offset & 0x7FF)


def assemble(source, base):
    """(bytes, {address: instruction}, {address: call target}) of lines of text; bl / b.w / beq take an address or a name."""
    data, listed, calls = b"", {}, {}
    for line in source:
        at = base + len(data)
        mn, _, ops = line.partition(" ")
        if line.startswith(".word"):
            data += struct.pack("<I", int(ops, 0))
            continue
        listed[at] = (mn.removesuffix(".w"), ops)
        if mn in ("bl", "b.w"):
            to = int(ops, 0) if ops[0] == "0" else at
            if ops[0] != "0":
                calls[at] = ops
            data += wide(to - at - 4, mn == "bl")
            listed[at] = (mn.removesuffix(".w"), f"{to:x} <x>")
        elif mn == "beq":
            data += struct.pack("<H", 0xD000 | (int(ops, 0) - at - 4 >> 1 & 0xFF))
            listed[at] = (mn, f"{int(ops, 0):x} <x>")
        elif mn == "ldr" and "[pc" in ops:
            data += struct.pack("<H", 0x4800 | int(ops[1]) << 8 | int(ops.split("#")[1][:-1]) >> 2)
        else:
            data += struct.pack("<H", CODES[line])
    return data, listed, calls


class FakeObject:
    """One function in .text.f, as an object file has it: calls are relocations against undefined symbols."""

    def __init__(self, source, more):
        self.data, self.listed, calls = assemble(source, 0)
        names = sorted(set(calls.values()) | set(more.values()))
        self.names, self.heads = ["", ".text.f"], [(0,) * 10, (0, 1, 6, 0, 0, len(self.data), 0, 0, 2, 0)]
        self.symbols = [("f", 1, len(self.data), 2, 1, 1)] + [(n, 0, 0, 0, 1, 0) for n in names]
        self.relocs = {1: {at: (oc.R_CALL, 1 + names.index(n)) for at, n in calls.items()} |
                       {at: (oc.R_ABS32, 1 + names.index(n)) for at, n in more.items()}}

    def bytes_of(self, _):
        return self.data


class FakeElf:
    def __init__(self, parts, symbols):
        self.data, self.heads, self.names, self.symbols = b"", [], [], symbols
        for base, data in parts:
            self.heads.append((0, 1, 6, base, len(self.data), len(data), 0, 0, 2, 0))
            self.names.append("x")
            self.data += data


def errors(source, image, piece=(), more=None, vectors=True):
    """What the check says about a function (source) whose image is 'image', with one piece."""
    obj = FakeObject(source, more or {})
    parts, listed = [], {}
    for base, text in ((BASE, image), (PIECE, piece), (FOO, ["bx lr"]), (BAR, ["bx lr"]), (SET, ["bx lr"]),
                       (ZERO, ["movs r1, #0", f"b.w {SET:#x}"])):
        data, code, _ = assemble(text, base)
        parts.append((base, data))
        listed[hex(base)] = code
    symbols = [(n, a | 1, s, 2, 1, 1) for n, a, s in (("f", BASE, len(parts[0][1])), ("foo", FOO, 2), ("bar", BAR, 2), ("memset", SET, 2),
                                                     ("k2_memzero", ZERO, 6))]
    if piece:
        symbols.append((P, PIECE | 1, len(parts[1][1]), 2, 0, 1))
    img = oc.Image(FakeElf(parts, symbols), listed)
    check = oc.Check(obj, {".text.f": obj.listed}, img, {".text.f": [(BASE, len(parts[0][1]))]}, {})
    return [m for n, m in check.run() if n != "vector table"]


CALL = f"bl {PIECE:#x}"
JUMP = f"b.w {PIECE:#x}"
BODY = ["movs r2, #4", "adds r3, #1", "mov r1, r2"]
WHOLE = ["push {r4, lr}", *BODY, "movs r0, #1", "pop {r4, pc}"]


class Same(unittest.TestCase):
    def ok(self, *a, **kw):
        self.assertEqual(errors(*a, **kw), [])

    def test_the_three_shapes(self):
        self.ok(WHOLE, WHOLE)
        self.ok(WHOLE, ["push {r4, lr}", CALL, "movs r0, #1", "pop {r4, pc}"], [*BODY, "bx lr"])
        self.ok(WHOLE, ["push {r4, lr}", JUMP], [*BODY, "movs r0, #1", "pop {r4, pc}"])
        self.ok(["push {r4, lr}", *BODY, "bl foo", "pop {r4, pc}"], ["push {r4, lr}", CALL, "pop {r4, pc}"], [*BODY, f"b.w {FOO:#x}"])
        self.ok(["push {r4, lr}", *BODY, "blx r3", "pop {r4, pc}"], ["push {r4, lr}", CALL, "pop {r4, pc}"], [*BODY, "bx r3"])

    def test_flags_and_sp_across_the_edge(self):
        self.ok(["push {r4, lr}", *BODY, "cmp r0, #0", "beq 0xe", "movs r0, #1", "pop {r4, pc}"],
                ["push {r4, lr}", CALL, f"beq {BASE + 10:#x}", "movs r0, #1", "pop {r4, pc}"], [*BODY, "cmp r0, #0", "bx lr"])
        self.ok(["push {r4, lr}", "ldr r3, [sp, #4]", *BODY, "pop {r4, pc}"], ["push {r4, lr}", CALL, "pop {r4, pc}"],
                ["ldr r3, [sp, #4]", *BODY, "bx lr"])

    def test_the_joined_zero_load(self):
        source = ["push {r4, lr}", "movs r1, #0", "movs r2, #4", "bl memset", "pop {r4, pc}"]
        self.ok(source, ["push {r4, lr}", "movs r2, #4", f"bl {ZERO:#x}", "pop {r4, pc}"])
        self.ok(source, ["push {r4, lr}", CALL, "pop {r4, pc}"], ["movs r2, #4", f"b.w {ZERO:#x}"])

    def test_a_literal_by_what_it_names(self):
        source = ["ldr r3, [pc, #4]", "adds r3, #1", "bx lr", "nop", ".word 4"]
        self.ok(source, [*source[:4], f".word {FOO + 5:#x}"], more={8: "foo"})
        self.assertIn("literal", errors(source, [*source[:4], f".word {BAR + 5:#x}"], more={8: "foo"})[0])


class Different(unittest.TestCase):
    def bad(self, word, *a, **kw):
        found = errors(*a, **kw)
        self.assertTrue(found and word in found[0], (word, found))

    def test_an_instruction_changed_lost_or_added(self):
        image = ["push {r4, lr}", CALL, "movs r0, #1", "pop {r4, pc}"]
        self.bad("movs r2, #4 is", WHOLE, image, ["adds r3, #1", "movs r2, #4", "mov r1, r2", "bx lr"])
        self.bad("mov r1, r2 is", WHOLE, image, [*BODY[:2], "bx lr"])
        self.bad("movs r0, #1 is", WHOLE, image, [*BODY, "adds r3, #1", "bx lr"])
        self.bad("movs r0, #1 is", WHOLE, ["push {r4, lr}", CALL, "movs r0, #2", "pop {r4, pc}"], [*BODY, "bx lr"])

    def test_a_call_of_another_function(self):
        source = ["push {r4, lr}", *BODY, "bl foo", "pop {r4, pc}"]
        image = ["push {r4, lr}", CALL, "pop {r4, pc}"]
        self.bad("the call goes to", source, image, [*BODY, f"b.w {BAR:#x}"])
        self.bad("the call goes to", source, ["push {r4, lr}", *BODY, f"bl {BAR:#x}", "pop {r4, pc}"])
        # bl where the piece must leave through b.w: its own return would come back into the piece
        self.bad("touches SP or LR", source, image, [*BODY, f"bl {FOO:#x}", "bx lr"])
        # a tail call for a call that must come back
        self.bad("bl", ["push {r4, lr}", *BODY, "bl foo", "pop {r4, pc}"], ["push {r4, lr}", JUMP, "pop {r4, pc}"], [*BODY, f"b.w {FOO:#x}"])

    def test_lr_read_after_a_piece_overwrote_it(self):
        self.bad("reads LR", [*BODY, "movs r0, #1", "bx lr"], [CALL, "movs r0, #1", "bx lr"], [*BODY, "bx lr"])
        self.bad("reads LR", [*BODY, "push {r4, lr}", "pop {r4, pc}"], [CALL, "push {r4, lr}", "pop {r4, pc}"], [*BODY, "bx lr"])
        self.bad("reads LR", ["push {r4, lr}", "mov lr, r3", *BODY, "mov r0, lr", "pop {r4, pc}"],
                 ["push {r4, lr}", "mov lr, r3", CALL, "mov r0, lr", "pop {r4, pc}"], [*BODY, "bx lr"])
        self.bad("tail call", [*BODY, "b.w foo"], [CALL, f"b.w {FOO:#x}"], [*BODY, "bx lr"])
        # a new value first
        self.assertEqual(errors(["push {r4, lr}", *BODY, "mov lr, r3", "mov r0, lr", "pop {r4, pc}"],
                                ["push {r4, lr}", CALL, "mov lr, r3", "mov r0, lr", "pop {r4, pc}"], [*BODY, "bx lr"]), [])

    def test_a_piece_that_moves_sp_or_reads_lr(self):
        for ins in ("add sp, #8", "mov r3, lr", "mov lr, r3"):
            self.bad("touches SP or LR", ["push {r4, lr}", *BODY, ins, "pop {r4, pc}"], ["push {r4, lr}", CALL, "pop {r4, pc}"],
                     [*BODY, ins, "bx lr"])
        self.bad("moves SP", ["push {r4, lr}", *BODY, "add sp, #8", "pop {r4, pc}"], ["push {r4, lr}", JUMP],
                 [*BODY, "add sp, #8", "pop {r4, pc}"])

    def test_a_piece_inside_an_it_block(self):
        self.bad("IT block", ["push {r4, lr}", "it eq", "moveq r0, #1", *BODY, "pop {r4, pc}"],
                 ["push {r4, lr}", "it eq", CALL, "pop {r4, pc}"], ["moveq r0, #1", *BODY, "bx lr"])

    def test_a_branch_to_another_place(self):
        source = ["push {r4, lr}", "cmp r0, #0", "beq 0xc", *BODY, "movs r0, #1", "pop {r4, pc}"]
        self.assertEqual(errors(source, ["push {r4, lr}", "cmp r0, #0", f"beq {BASE + 10:#x}", CALL, "movs r0, #1", "pop {r4, pc}"],
                                [*BODY, "bx lr"]), [])
        self.bad("movs r0, #1 is pop", source, ["push {r4, lr}", "cmp r0, #0", f"beq {BASE + 12:#x}", CALL, "movs r0, #1", "pop {r4, pc}"],
                 [*BODY, "bx lr"])

    def test_a_dropped_zero_load(self):
        def f(*between, call="bl memset"):
            return ["push {r4, lr}", "movs r1, #0", *between, call, "pop {r4, pc}"]

        def image(*between, to=ZERO):
            return ["push {r4, lr}", *between, f"bl {to:#x}", "pop {r4, pc}"]
        self.bad("meets a call of foo", f("movs r2, #4", call="bl foo"), image("movs r2, #4", to=FOO))
        self.bad("meets a call of memset", f("movs r2, #4"), image("movs r2, #4", to=SET))
        self.bad("between a dropped", f("mov r1, r2"), image("mov r1, r2"))
        self.bad("between a dropped", f("adcs r3, r3"), image("adcs r3, r3"))
        self.bad("the call goes to", ["push {r4, lr}", "movs r1, #1", "bl memset", "pop {r4, pc}"],
                 ["push {r4, lr}", "movs r1, #1", f"bl {ZERO:#x}", "pop {r4, pc}"])

    def test_a_piece_nobody_reaches_whole(self):
        self.bad("no function reaches", WHOLE, WHOLE, [*BODY, "bx lr"])


class Parts(unittest.TestCase):
    def test_the_map_names_the_lto_sections_kept(self):
        text = ("Discarded input sections\n .text.gone 0x00000000 0x10 /tmp/a.ltrans0.ltrans.o\nLinker script and memory map\n"
                " .text._ZN2k21aEv\n                0x08050000       0x2c /tmp/a.ltrans0.ltrans.o\n"
                " .text.b        0x08050030       0x10 /tmp/a.ltrans0.ltrans.o\n .text.c        0x08050040       0x10 libc.a(c.o)\n")
        self.assertEqual(oc.lto_sections(text), {".text._ZN2k21aEv": [(0x08050000, 0x2C)], ".text.b": [(0x08050030, 0x10)]})

    def test_the_listing(self):
        text = ("\nDisassembly of section .text.f:\n\n00000000 <f>:\n   0:\tb.n\t4 <f+0x4>\n   2:\tmovs\tr0, #16\t@ 0x10\n"
                "   4:\tldr.w\tr3, [pc, #8]\t@ (10 <f+0x10>)\n   8:\t.word\t0x00000010\n")
        self.assertEqual(oc.listing(text), {".text.f": {0: ("b", "4 <f+0x4>"), 2: ("movs", "r0, #16"), 4: ("ldr", "r3, [pc, #8]")}})

    def test_sp_as_a_result_and_as_a_base(self):
        for mn, ops in (("add", "sp, #8"), ("push", "{r3}"), ("str", "r3, [sp, #-8]!"), ("ldr", "r3, [sp], #4"), ("ldmia", "sp!, {r0}")):
            self.assertTrue(oc.moves_sp(mn, ops), (mn, ops))
        for mn, ops in (("add", "r3, sp, #8"), ("ldr", "r3, [sp, #8]"), ("ldmia", "sp, {r0, r1}"), ("cmp", "sp, r3"), ("mov", "r3, sp")):
            self.assertFalse(oc.moves_sp(mn, ops), (mn, ops))


if __name__ == "__main__":
    unittest.main()
