#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The outliner of the firmware link (second pass of tools/link_as.py): repeated instruction sequences of cold functions move
into one shared copy each, a piece (k2_outlined_<hash of its text>).

Three shapes, all straight-line code:
  sequence            -> bl piece      the piece ends in bx lr
  sequence, bl f      -> bl piece      the piece ends in b.w f (blx rN: bx rN); f returns to the site
  sequence, return    -> b.w piece     the piece ends in the return, or in the tail call the sequence ended in

Why that is the same program (tools/outline_check.py proves it on every linked image, with none of this code):
  LR     bl overwrites it, so a site has pushed LR on every path to it, and nothing after it reads LR before it is written
         again. No piece names LR.
  SP     a piece reads it (its callers' frames look the same from inside: bl and b push nothing) and never writes it, but for
         the pop of the return a piece ends in.
  flags  bl, b and bx leave them alone, so they may be live into and out of a piece. An IT block moves whole or not at all.
  PC     nothing PC-relative moves: no local label, literal load, adr or table. What stays only gets closer together, and the
         assembler still checks every range and pads every .align itself.
  labels a sequence never spans a label that something refers to.

Left out whole: see Rules.reason. The choice of pieces is greedy by bytes and depends on the input text only.
"""
import collections
import hashlib
import heapq
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import stack_depth
from zw_place import base, lambdas_of, read_list

PREFIX = "k2_outlined_"
MIN_GAIN = 2         # bytes a piece must save
MAX_UNITS = 64       # longest sequence looked at
MIN_SITES = 2500     # fewer than this in a link: the compiler's output no longer matches the patterns here

TOOLS = Path(__file__).resolve().parent

# Data processing, loads and stores. Everything else (calls, branches, push/pop, floating point, barriers, exclusives, system
# registers) ends a sequence.
PLAIN = frozenset(
    "mov movs movw movt mvn mvns add adds addw adc adcs sub subs subw sbc sbcs rsb rsbs mul muls mla mls umull smull umlal "
    "smlal smulbb smlabb udiv sdiv and ands orr orrs eor eors bic bics orn lsl lsls lsr lsrs asr asrs ror rors cmp cmn tst "
    "teq uxtb uxth sxtb sxth uxtah uxtab sxtah sxtab ubfx sbfx bfi bfc clz rbit rev rev16 revsh usat ssat ldr ldrb ldrh "
    "ldrsb ldrsh ldrd str strb strh strd ldm stm ldmia stmia ldmdb stmdb".split())
NO_RESULT = frozenset("cmp cmn tst teq str strb strh strd stm stmia stmdb".split())   # the first operand is read, not written
KEEPS_OLD = frozenset("bfi bfc movt".split())                                       # reads what it writes

CC = "eq|ne|cs|cc|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|hs|lo"
INS = re.compile(r"\t([a-z][\w.]*)(?:\t(.*))?$")
COMMENT = re.compile(r"\s*@.*$")
ASM_MARK = re.compile(r'@ (\d+) "')          # GCC brackets an asm statement: @ <line> "<file>" 1 ... @ 0 "" 2
IT = re.compile(r"it[te]{0,3}$")
COND = re.compile(r"(?:%s)$" % CC)
BRANCH = re.compile(r"b(?:%s)?(?:\.w|\.n)?$" % CC)
LR = re.compile(r"\b(?:lr|r14)\b")
PC = re.compile(r"\b(?:pc|r15)\b")
SP_FIRST = re.compile(r"(?:sp|r13)(?:!|,(?! \{))")                              # sp as the result (ldm sp, {..} only reads it)
SP_BACK = re.compile(r"\[(?:sp|r13)[^\]]*\]!|\[(?:sp|r13)\], ")                # a write-back to sp
TARGET = re.compile(r"(\.L\w+)$")
RETURN_LDR = re.compile(r"pc, \[sp\], #")
TABLE = re.compile(r"\t\.(?:byte|2byte|short|hword)\t\((\.L\w+)-(\.L\w+)\)/2$")
DATA = re.compile(r"\t\.(?:word|4byte|byte|2byte|short|hword|space|ascii|asciz)\b")
CODELESS = re.compile(r"\t\.(?:syntax|thumb|thumb_func|file|cpu|arch|fpu|global|hidden|weak)\b")
WORD = re.compile(r"[A-Za-z_][\w.$]*")
PACKED = re.compile(r"\tmovw (\w+), (#:lower16:\S+)$")   # strpack.hpp's one-instruction asm: a packed string's offset

# Code whose timing or place matters although no list names it: the protocol engines and their wires, the drivers that own a
# peripheral, flash, clocks, reset and fault. By namespace (k2::<name>).
TIMED = frozenset(
    "pd fusb302 i2c dpdm dpsniff ufcs fc fctrig fastcharge svooc svooc_trig vooc qc afc accp emk_spoof transcap pdtrace flash "
    "systick oneshot crm mpu fault sysreset usb uart2 lcd load setwire adc power bootpd rdcomeback raguard selftest pcprof "
    "zwtest dfu".split())
NAMESPACE = re.compile(r"_Z[A-Z]*?2k2L?(\d+)")
BOOT = ("Reset_Handler", "k2_reset_main")
MEASURED = "measured by the selftest"


def read_keep(text):
    """The function names of tools/outline_keep.txt; '#' starts a comment."""
    return {name for line in text.splitlines() if (name := line.split("#", 1)[0].strip())}


class Func:
    __slots__ = ("name", "sec", "units", "asm", "naked", "bad", "live", "saved")

    def __init__(self, name, sec):
        self.name, self.sec, self.units = name, sec, []
        self.asm, self.naked, self.bad, self.live, self.saved = False, False, None, (), ()


def debug_start(text):
    """Where the debug sections begin: the code is all before it (the whole length when a function follows after all)."""
    cut = text.find("\t.section\t.debug_")
    return len(text) if cut < 0 or "%function" in text[cut:] else cut


def parse(lines, refs):
    """(functions, the symbols of the vector table). A unit is (kind, value, first line, last line); kinds: ins and fixed (an
    instruction, fixed: never moved), it (a whole IT block), label (one that something refers to), data, align, asm, other."""
    funcs, vectors, cur, sec, asm = [], [], None, None, None
    for i, line in enumerate(lines):
        if not line or line.startswith("\t.loc"):
            continue
        if line.startswith("\t.section\t"):
            sec = line.split("\t")[2].split(",")[0]
            continue
        if line.startswith("\t.type\t"):
            if line.endswith("%function"):
                cur, asm = Func(line.split("\t")[2].split(",")[0], sec), None
                funcs.append(cur)
            continue
        if cur is None:
            if sec == ".isr_vector" and line.startswith("\t.word\t"):
                vectors.append(line.split("\t")[2])
            continue
        if line.startswith("\t.size\t"):
            cur = None
            continue
        units = cur.units
        if line[0] == "@":
            mark = ASM_MARK.match(line)
            if mark and mark.group(1) != "0":
                asm = []
            elif mark and asm is not None:
                packed = PACKED.match(asm[0][1]) if len(asm) == 1 else None
                if packed:
                    units.append(("fixed", (("movw", ", ".join(packed.groups())),), asm[0][0], asm[0][0]))
                elif asm:
                    cur.asm = True
                    units.extend(("asm", text, k, k) for k, text in asm)
                asm = None
            continue
        if asm is not None:
            if not CODELESS.match(line):
                asm.append((i, COMMENT.sub("", line)))
            continue
        if line.startswith("\t.cfi"):
            continue
        if line.startswith("\t@"):
            cur.naked |= "aked" in line     # GCC: "@ Naked Function: ..."
            continue
        if line[0] == ".":
            if line.endswith(":") and line[:-1] in refs:
                units.append(("label", line[:-1], i, i))
            continue
        ins = INS.match(COMMENT.sub("", line))
        if ins:
            units.append(("ins", ((ins.group(1), ins.group(2) or ""),), i, i))
        elif DATA.match(line):
            units.append(("data", line, i, i))
        elif "align" in line:
            units.append(("align", line, i, i))
        elif not CODELESS.match(line) and line != cur.name + ":":
            units.append(("other", line, i, i))
    for f in funcs:
        join_it(f)
    return funcs, vectors


def join_it(f):
    """Make each IT block one unit."""
    out, k = [], 0
    while k < len(f.units):
        u = f.units[k]
        if u[0] == "ins" and IT.match(u[1][0][0]):
            block = f.units[k:k + len(u[1][0][0])]
            if len(block) < len(u[1][0][0]) or any(b[0] != "ins" for b in block):
                f.bad = "IT block"
                return
            u = ("it", tuple(b[1][0] for b in block), u[2], block[-1][3])
            k += len(block)
        else:
            k += 1
        out.append(u)
    f.units = out


def bare(mn, in_it):
    """A mnemonic without the condition it carries inside an IT block (movs, bics and teq are no conditions)."""
    return COND.sub("", mn) if in_it and COND.sub("", mn) in PLAIN | {"b", "bl", "blx", "bx", "pop", "push", "ldmfd"} else mn


def is_return(mn, op):
    return (mn == "pop" or (mn in ("ldm", "ldmia", "ldmfd") and op.startswith("sp!"))) and bool(PC.search(op)) or \
        mn == "ldr" and bool(RETURN_LDR.match(op))


def writes_lr(mn, op):
    """An instruction that names LR only to give it a new value."""
    if mn == "pop" or (mn in ("ldm", "ldmia", "ldmfd") and "{" in op and not LR.search(op.split("{")[0])):
        return True
    return mn in PLAIN - NO_RESULT - KEEPS_OLD and op.startswith("lr, ") and not LR.search(op[3:])


def analyse(f):
    """The control flow of a function: f.live[k], LR is read later on some path from unit k on; f.saved[k], LR has been pushed
    on every path to unit k. f.bad names what is not understood (the function then stays as it is)."""
    U, n = f.units, len(f.units)
    pos = {u[1]: k for k, u in enumerate(U) if u[0] == "label"}
    succ, use, kill, push = [[] for _ in U], [False] * n, [False] * n, [False] * n
    for k, u in enumerate(U):
        if u[0] == "data" or (u[0] == "align" and k and U[k - 1][0] == "data"):   # nothing runs through a table or a pool
            continue
        succ[k] = [k + 1] if k + 1 < n else []
        if u[0] in ("asm", "other"):
            f.bad = u[0]
            return
        if u[0] in ("label", "align"):
            continue
        cond = u[0] == "it"
        for mn, op in u[1][1:] if cond else u[1]:
            b = bare(mn, cond)
            if b in ("bl", "blx"):
                use[k] |= bool(LR.search(op))
                kill[k] |= not cond
            elif b == "bx" or (BRANCH.match(mn) and ".L" not in op):     # a return or a tail call: LR is the caller's
                use[k] = True
                if not cond and mn in ("b", "b.w", "bx"):
                    succ[k] = []
            elif BRANCH.match(mn) or mn in ("cbz", "cbnz"):
                target = TARGET.search(op)
                if not target or target.group(1) not in pos:
                    f.bad = "branch"
                    return
                to = pos[target.group(1)]
                succ[k] = [to] if mn in ("b", "b.w", "b.n") and not cond else succ[k] + [to]
            elif mn in ("tbb", "tbh"):
                to = []
                for d in U[k + 1:]:
                    entry = TABLE.match(d[1]) if d[0] == "data" else None
                    if entry:
                        to.append(pos.get(entry.group(1)))
                    elif to or d[0] not in ("align", "label"):
                        break
                if not to or None in to:
                    f.bad = "table"
                    return
                succ[k] = to
            elif PC.search(op):
                if not is_return(b, op):
                    f.bad = "pc"
                    return
                if not cond:
                    succ[k] = []
            elif LR.search(op):
                if b == "push" or (b in ("stmdb", "stmfd") and op.startswith("sp!")) or (b == "str" and op.startswith("lr, [sp, #-")):
                    use[k], push[k] = True, not cond
                elif not cond and writes_lr(b, op):
                    kill[k] = True
                else:
                    use[k] = True
    live, saved, moved = [False] * n, [True] * n, True
    while moved:
        moved = False
        for k in range(n - 1, -1, -1):
            v = use[k] or (not kill[k] and any(live[s] for s in succ[k]))
            if v != live[k]:
                live[k] = moved = True
    pred = [[] for _ in U]
    for k in range(n):
        for s in succ[k]:
            pred[s].append(k)
    moved = True
    while moved:
        moved = False
        for k in range(n):
            v = k > 0 and bool(pred[k]) and all(saved[p] or push[p] for p in pred[k])
            if v != saved[k]:
                saved[k], moved = v, True
    f.live, f.saved = live, saved


def movable(u):
    """A unit that may sit in a piece."""
    if u[0] not in ("ins", "it"):
        return False
    for mn, op in u[1][1:] if u[0] == "it" else u[1]:
        if bare(mn, u[0] == "it") not in PLAIN or ".L" in op or "=" in op or LR.search(op) or PC.search(op):
            return False
        if SP_BACK.search(op) or (SP_FIRST.match(op) and bare(mn, u[0] == "it") not in ("cmp", "cmn", "tst")):
            return False
    return True


def call_target(u):
    """What an unconditional call goes to, None for anything else."""
    if u[0] != "ins" or u[1][0][0] not in ("bl", "blx") or LR.search(u[1][0][1]) or ".L" in u[1][0][1]:
        return None
    return u[1][0]


def terminal(u):
    """The jump that ends a piece whose sequence ends in unit u, a return or a tail call; None for anything else."""
    if u[0] != "ins":
        return None
    mn, op = u[1][0]
    if is_return(mn, op):
        return f"\t{mn}\t{op}"
    if mn == "bx":
        return f"\tbx\t{op}"
    return f"\tb.w\t{op}" if mn in ("b", "b.w") and ".L" not in op else None


def text_of(u):
    return "\n".join(f"\t{mn}\t{op}" if op else f"\t{mn}" for mn, op in u[1])


class Rules:
    """Which functions stay out of the pass."""

    def __init__(self, funcs, vectors, hot_list, keep_list):
        names = [f.name for f in funcs]
        self.by_name = {f.name: f for f in funcs}
        listed = {base(e[3]) for e in read_list(hot_list)}
        self.hot = listed | lambdas_of([(0, 0, n) for n in names], listed)
        self.keep = set(keep_list)
        roots = [v for v in vectors if v in self.by_name and v not in BOOT]
        if not roots:
            raise SystemExit("asm_outline: no handler in the vector table: the interrupt code cannot be told from the rest")
        self.exceptions = {base(n) for n in self.closure(roots, True)}
        checks = [n for n in names if "selftest" in n and "check_" in n]
        self.measured = {base(n) for n in self.closure(checks, False)}

    def names_in(self, f):
        """The functions f calls, jumps to or takes the address of, and whether it calls through a pointer."""
        found, indirect = set(), False
        for kind, value, *_ in f.units:
            if kind in ("data", "asm", "other"):
                found.update(WORD.findall(value))
            elif kind != "label" and kind != "align":
                for mn, op in value:
                    if mn[0] == "b" or ":lower16:" in op:
                        found.update(WORD.findall(op))
                        indirect |= mn.startswith(("blx", "bx")) and not LR.search(op)
        return found & self.by_name.keys(), indirect

    def closure(self, roots, pointers):
        """The functions the roots reach; pointers: a call through one lands where tools/stack_depth.py says it can."""
        seen, todo, rules, plain = set(roots), list(roots), None, {}
        while todo:
            name = todo.pop()
            found, indirect = self.names_in(self.by_name[name])
            if indirect and pointers:
                if rules is None:
                    rules = stack_depth.RESOLVE + stack_depth.interface_rules(stack_depth.file_interfaces())
                    plain = stack_depth.demangle(self.by_name)
                for caller, callee, _ in rules:
                    if re.search(caller, plain[name]):
                        found = found | {n for n, d in plain.items() if re.search(callee, d)}
            todo += found - seen
            seen |= found
        return seen

    def reason(self, f):
        """Why a function stays as the compiler wrote it, or None."""
        name = base(f.name)
        if not f.sec.startswith(".text.") or f.sec.startswith(".text.hot"):
            return "its section"                     # RAM code, probes, anything placed by name
        if name in self.hot:
            return "in tools/zw_hot.txt"
        if name in self.exceptions:
            return "interrupt or fault path"
        if name in BOOT:
            return "boot"
        if not name.startswith(("_Z", "lfs_")):
            return "third party"                     # the USB stack; littlefs is cold
        space = NAMESPACE.match(name)
        if space and name[space.end():space.end() + int(space.group(1))] in TIMED:
            return "timed code"
        if name in self.keep or name in self.measured:
            return MEASURED
        if f.naked or f.asm:
            return "inline asm"
        if f.bad is None:
            analyse(f)
        return f"not understood: {f.bad}" if f.bad else None


def assembled_sizes(texts, assembler):
    """Bytes of each instruction text, as the assembler encodes it. assembler: the command with its options."""
    source = ["\t.syntax unified\n\t.thumb\n\t.text\n"]
    source += [f".Lk{i}:\n{t}\n" for i, t in enumerate(texts)]
    source.append(f".Lk{len(texts)}:\n\t.section\t.k2_sizes,\"a\",%progbits\n")
    source += [f"\t.2byte\t.Lk{i + 1}-.Lk{i}\n" for i in range(len(texts))]
    with tempfile.TemporaryDirectory() as d:
        Path(d, "sizes.s").write_text("".join(source))
        subprocess.run([*assembler, "-o", f"{d}/sizes.o", f"{d}/sizes.s"], check=True)
        elf = Path(d, "sizes.o").read_bytes()
    table, (entry, count, names) = struct.unpack_from("<I", elf, 32)[0], struct.unpack_from("<HHH", elf, 46)
    heads = [struct.unpack_from("<10I", elf, table + entry * k) for k in range(count)]
    for h in heads:
        at = heads[names][4] + h[0]
        if elf[at:elf.index(b"\0", at)] == b".k2_sizes":
            return struct.unpack_from(f"<{len(texts)}H", elf, h[4])
    raise SystemExit("asm_outline: the assembler gave no sizes")


RET = "\tbx\tlr"


class Outliner:
    """Sequences are keys: a tuple of text ids, last instruction first, key[0] the jump that ends the piece. Two sequences with
    the same end share one body: the shorter one enters it further down."""

    def __init__(self, funcs, sizes):
        self.funcs, self.texts, self.ids = funcs, [], {}
        self.runs = []       # [(id, function, unit)] in program order: sequences that may become bl piece
        self.chains = []     # (jump at the site, [(id, function, unit)] backwards from the call or the return)
        jumps = set()
        for fi, f in enumerate(funcs):
            ok, run = [movable(u) for u in f.units], []
            for k, u in enumerate(f.units):
                clear = f.saved[k] and not f.live[k]
                if ok[k] and clear:
                    run.append((self.id(text_of(u)), fi, k))
                    continue
                self.runs.append(run)
                run = []
                call = call_target(u) if f.saved[k] else None
                end = f"\t{'b.w' if call[0] == 'bl' else 'bx'}\t{call[1]}" if call else terminal(u)
                if end:
                    chain, q = [(self.id(end), fi, k)], k - 1
                    jumps.add(chain[0][0])
                    while q >= 0 and ok[q] and len(chain) < MAX_UNITS:
                        chain.append((self.id(text_of(f.units[q])), fi, q))
                        q -= 1
                    self.chains.append(("bl" if call else "b.w", chain))
            self.runs.append(run)
        self.ret = self.id(RET)
        jumps.add(self.ret)
        # A jump out of a piece leaves its section, so b.w stays wide; its target need not exist for the size.
        wide = {i for i in jumps if self.texts[i].startswith("\tb.w")}
        rest = [i for i in range(len(self.texts)) if i not in wide]
        self.size = [4] * len(self.texts)
        for i, s in zip(rest, sizes([self.texts[i] for i in rest])):
            self.size[i] = s
        self.used, self.bodies, self.inside, self.sites = set(), set(), set(), {}
        self.where = collections.defaultdict(lambda: ([], []))   # key -> (chains, (run, start) pairs)
        self.find()

    def id(self, text):
        if text not in self.ids:
            self.ids[text] = len(self.texts)
            self.texts.append(text)
        return self.ids[text]

    def find(self):
        """Every sequence that occurs twice, one instruction longer each round."""
        level = collections.defaultdict(list)
        for c, (_, chain) in enumerate(self.chains):
            if len(chain) > 1:
                level[(chain[0][0], chain[1][0])].append(c)
        n = 2
        while level:
            longer = collections.defaultdict(list)
            for key, at in level.items():
                if len(at) > 1:
                    self.where[key][0].extend(at)
                    for c in at:
                        chain = self.chains[c][1]
                        if len(chain) > n:
                            longer[key + (chain[n][0],)].append(c)
            level, n = longer, n + 1
        level = collections.defaultdict(list)
        for r, run in enumerate(self.runs):
            for p in range(len(run) - 1):
                level[(run[p][0], run[p + 1][0])].append((r, p))
        n = 2
        while level and n < MAX_UNITS:
            longer = collections.defaultdict(list)
            for ids, at in level.items():
                if len(at) > 1:
                    self.where[(self.ret,) + ids[::-1]][1].extend(at)
                    for r, p in at:
                        if p + n < len(self.runs[r]):
                            longer[ids + (self.runs[r][p + n][0],)].append((r, p))
            level, n = longer, n + 1

    def free_sites(self, key):
        """[(jump, bytes replaced, units in program order)] of the occurrences no chosen piece has taken, no two overlapping."""
        out, chains, runs = [], *self.where[key]
        own = sum(self.size[i] for i in key[1:])
        for c in chains:
            jump, chain = self.chains[c]
            part = chain[:len(key)]
            if not any(x[1:] in self.used for x in part):
                old = 4 if self.texts[key[0]].startswith("\tb.w") else self.size[key[0]]
                out.append((jump, own + old, part[::-1]))
        last = (-1, -1)
        for r, p in runs:
            part = self.runs[r][p:p + len(key) - 1]
            if (last[0] != r or p >= last[1]) and not any(x[1:] in self.used for x in part):
                out.append(("bl", own, part))
                last = (r, p + len(part))
        return out

    def body_cost(self, key):
        """Bytes the piece adds: nothing when a body already ends like this, the difference when it extends one."""
        if key in self.inside:
            return 0
        return sum(self.size[i] for i in key) - sum(self.size[i] for i in self.extends(key))

    def extends(self, key):
        return next((key[:d] for d in range(len(key) - 1, 1, -1) if key[:d] in self.bodies), ())

    def gain(self, key):
        return sum(old - 4 for _, old, _ in self.free_sites(key)) - self.body_cost(key)

    def choose(self):
        """Greedy: the piece that saves most first; a stale gain is counted again when its turn comes."""
        heap = [(-g, len(k), k) for k in self.where if (g := self.gain(k)) >= MIN_GAIN]
        heapq.heapify(heap)
        while heap:
            g, _, key = heapq.heappop(heap)
            now = self.gain(key)
            if now < MIN_GAIN:
                continue
            if now != -g:
                heapq.heappush(heap, (-now, len(key), key))
                continue
            sites = [s for s in self.free_sites(key) if s[1] > 4]
            self.sites.setdefault(key, []).extend(sites)
            for _, _, units in sites:
                self.used.update(x[1:] for x in units)
            if key not in self.inside:
                self.bodies.discard(self.extends(key))
                self.bodies.add(key)
            for d in range(2, len(key) + 1):       # the ends of this body are free to enter from now on
                end = key[:d]
                if end not in self.inside:
                    self.inside.add(end)
                    if end in self.where and (g := self.gain(end)) >= MIN_GAIN:
                        heapq.heappush(heap, (-g, d, end))

    def name(self, key):
        return PREFIX + hashlib.sha1("\n".join(self.texts[i] for i in key).encode()).hexdigest()[:8]

    def emit(self, lines):
        """(the lines with every site replaced, the pieces' own lines)."""
        drop, put, names = set(), {}, {}
        for key, sites in self.sites.items():
            name = self.name(key)
            if names.setdefault(name, key) != key:
                raise SystemExit(f"asm_outline: two pieces are called {name}")
            for jump, _, units in sites:
                for _, fi, k in units:
                    _, value, first, last = self.funcs[fi].units[k]
                    at = [i for i in range(first, last + 1) if INS.match(COMMENT.sub("", lines[i]))]
                    if len(at) != len(value):
                        raise SystemExit(f"asm_outline: {self.funcs[fi].name}: a sequence is not where it was read")
                    drop.update(at)
                put[self.funcs[units[0][1]].units[units[0][2]][2]] = f"\t{jump}\t{name}"
        code = [put.get(i, line) for i, line in enumerate(lines) if i in put or i not in drop]
        pieces, placed = [], set()
        for body in sorted(self.bodies, key=self.name):
            entries = {d: self.name(body[:d]) for d in range(2, len(body) + 1) if body[:d] in self.sites and body[:d] not in placed}
            placed.update(body[:d] for d in entries)
            pieces.append(f'\t.section\t.text.{self.name(body)},"ax",%progbits\n\t.align\t1\n\t.syntax unified\n\t.thumb')
            open_name = None
            for d in range(len(body), 0, -1):
                if d in entries:
                    if open_name:
                        pieces.append(f"\t.size\t{open_name}, .-{open_name}")
                    open_name = entries[d]
                    pieces.append(f"\t.thumb_func\n\t.type\t{open_name}, %function\n{open_name}:")
                pieces.append(self.texts[body[d - 1]])
            pieces.append(f"\t.size\t{open_name}, .-{open_name}")
        return code, pieces


def rewrite(code, refs, hot_list, keep_list, sizes):
    """(the rewritten code, a report). code: the assembly without its debug sections; refs: asm_memzero.code_refs of it; sizes:
    instruction texts -> bytes (assembled_sizes)."""
    lines = code.split("\n")
    funcs, vectors = parse(lines, refs)
    rules = Rules(funcs, vectors, hot_list, keep_list)
    why = {f.name: rules.reason(f) for f in funcs}
    out = Outliner([f for f in funcs if why[f.name] is None], sizes)
    out.choose()
    code, pieces = out.emit(lines)
    sites = [s for at in out.sites.values() for s in at]
    bodies = sum(out.size[i] for b in out.bodies for i in b)
    left = collections.Counter()
    for f in funcs:
        left[why[f.name] or "outlined from"] += sum(len(u[1]) for u in f.units if u[0] in ("ins", "it", "fixed"))
    report = {"sites": len(sites), "bodies": len(out.bodies), "body_bytes": bodies,
              "saved": sum(old - 4 for _, old, _ in sites) - bodies, "instructions": dict(left.most_common()),
              "unlisted": sorted({base(f.name) for f in funcs if why[f.name] == MEASURED} - set(keep_list))}
    return "\n".join(code + pieces) + "\n", report


def main(argv):
    """asm_outline.py build-selftest/outline/input.s: the text of tools/outline_keep.txt."""
    from asm_memzero import code_refs
    lines = Path(argv[0]).read_text(encoding="utf-8", errors="surrogateescape").split("\n")
    funcs, vectors = parse(lines, code_refs(lines))
    rules = Rules(funcs, vectors, (TOOLS / "zw_hot.txt").read_text(), ())
    head = [x for x in (TOOLS / "outline_keep.txt").read_text().splitlines() if x.startswith("#")]
    print("\n".join(head + sorted({base(f.name) for f in funcs if rules.reason(f) == MEASURED})))


if __name__ == "__main__":
    main(sys.argv[1:])
