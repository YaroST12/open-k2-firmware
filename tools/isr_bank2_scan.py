#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Bank-2 reads from interrupt handlers: prints every function an interrupt handler can reach (the call graph of
tools/stack_depth.py over build/cg) that lies in bank 2 (0x08080000..) or holds a bank-2 address in its literal pool, with
the symbol that address belongs to. With k2::flash::set_irq_wait on, handlers run during a bank-2 erase / program, so the
list must be empty (docs/agents/research/io-speedups.md section 9). Exit 1 when it is not.

  python3 tools/isr_bank2_scan.py [build/open_k2.elf]     (runs nm / objdump in the builder image)"""
import pathlib, re, subprocess, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import stack_depth as sd  # noqa: E402

BANK2, END = 0x08080000, 0x08100000
SUF = re.compile(r"\.(lto_priv|constprop|isra|part|cold)(\.\d+)*")


def tool(elf, *args):
    d = elf.resolve().parent
    return subprocess.run(["docker", "run", "--rm", "-v", f"{d}:/b:ro", "open-k2-builder:latest", *args, f"/b/{elf.name}"],
                          check=True, capture_output=True, text=True).stdout


def main():
    elf = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "build" / "open_k2.elf")
    build = elf.resolve().parent
    g = sd.Graph(*sd.load_text(p.read_text(errors="replace") for p in sd.ci_files([str(build / "cg")], str(build))),
                 resolve=True, page=None, events=True, via=None)
    tiers, _vectored, _errs = sd.source_tiers(ROOT)
    syms = []
    for line in tool(elf, "arm-none-eabi-nm", "-S", "-n", "--defined-only").splitlines():
        p = line.split()
        if len(p) == 4:
            syms.append((int(p[0], 16), int(p[1], 16), p[3]))
    addr = {}
    for a, _s, n in syms:
        addr.setdefault(n, a)
        addr.setdefault(SUF.sub("", n), a)

    def owner(v):
        for a, s, n in syms:
            if a <= v < a + max(s, 1):
                return n
        return "?"

    reach = set()
    for _prio, handlers in tiers:
        for h in handlers:
            todo = [h]
            while todo:
                n = todo.pop()
                if n in reach:
                    continue
                reach.add(n)
                todo += [t for t in g.direct.get(n, ()) if t != "__indirect_call"] + [c[0] for c in g.indirect.get(n, ())]
    names = reach | {SUF.sub("", n) for n in reach}
    hits = [f"code in bank 2: {n} at {addr[n]:08x}" for n in sorted(reach) if BANK2 <= addr.get(n, 0) < END]
    for block in tool(elf, "arm-none-eabi-objdump", "-d", "--no-show-raw-insn").split("\n\n"):
        m = re.search(r"^[0-9a-f]+ <([^>]+)>:", block, re.M)
        if not m or (m.group(1) not in names and SUF.sub("", m.group(1)) not in names):
            continue
        for w in re.finditer(r"\.word\s+0x([0-9a-f]{8})", block):
            v = int(w.group(1), 16)
            if BANK2 <= v < END:
                hits.append(f"{m.group(1)} reads {v:08x} ({owner(v)})")
    print(f"{len(reach)} functions reachable from interrupt handlers; {len(hits)} bank-2 hits")
    for h in hits:
        print("  " + h)
    return 1 if hits else 0


if __name__ == "__main__":
    sys.exit(main())
