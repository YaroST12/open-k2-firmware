#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Boots the linked image in the Unicorn CPU emulator: gate step "boot" (make boot-emu runs it alone).

The host tests compile the sources for the host, so a mistake that exists only in the ARM image (an elided initialiser,
an #ifdef __arm__ path, a bad placement) passes them and leaves a K2 that dies before USB comes up, which only the
MINUS key at plug-in recovers. This runs the real ELF from its reset vector: garbage in SRAM, a blank flash volume,
no chip answering on I2C, SysTick once per emulated millisecond, then a fixed random walk over the four keys.

It passes when the image reaches usb::init() and the main loop and is still running at the end. It fails on a CPU
exception, an access outside the memory map, a reset request, or a loop that never gets there. It is no model of the K2:
timing, interrupts other than SysTick, the LCD, USB traffic, the FUSB302 and the power monitor are not checked.

    python3 tools/boot_emu.py build/open_k2.elf [--ms 5000] [--seed 12] [--flash dump.bin] [-v]

--flash starts from a 1 MB dump (a flasher backup's flash.bin) instead of a blank chip. Needs the unicorn module, which the
builder image has."""
import argparse
import bisect
import collections
import random
import struct
import sys

FLASH, FLASH_SIZE, APP = 0x08000000, 0x100000, 0x08003800
RAM, RAM_SIZE = 0x20000000, 0x40000
INSN_PER_MS = 60000              # below the real 240000 cycles: a slower CPU than the K2's, which only delays things
UID = 0x1FFFF7E8                   # the chip's 96-bit unique ID (the K2's serial number is a hash of it); ...F7E8..F7F3
UID_BYTES = bytes.fromhex("785634120df0bc9a03020107")   # any ID but all 0 or all F; the last byte is the series (07: F403A)
CYC_PER_READ = 60                # a cycle-counter read moves time on, so busy waits on it end
WALK_FROM_MS = 1500              # the walk starts once boot is over
WALK_STEP_MS = 160
MUST_REACH = {"usb::init": "_ZN2k23usb4initEv", "mainloop::pass": "_ZN2k28mainloop4passEv"}


class Elf:
    def __init__(self, data):
        if data[:4] != b"\x7fELF" or data[4] != 1:
            raise ValueError("not a 32-bit ELF")
        phoff, shoff = struct.unpack_from("<II", data, 28)
        phsize, phnum, shsize, shnum = struct.unpack_from("<HHHH", data, 42)
        self.load = []                                         # (load address, bytes)
        for i in range(phnum):
            p_type, off, _, paddr, filesz = struct.unpack_from("<IIIII", data, phoff + i * phsize)
            if p_type == 1 and filesz:
                self.load.append((paddr, data[off:off + filesz]))
        self.funcs = {}
        secs = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shsize) for i in range(shnum)]
        for s in secs:
            if s[1] != 2:                                      # SHT_SYMTAB
                continue
            stroff = secs[s[6]][4]
            for o in range(s[4], s[4] + s[5], 16):
                name, value, size, info = struct.unpack_from("<IIIB", data, o)
                if info & 15 == 2:                             # STT_FUNC
                    end = data.index(b"\0", stroff + name)
                    self.funcs[data[stroff + name:end].decode()] = (value & ~1, size)
        self.sorted = sorted((a, z, n) for n, (a, z) in self.funcs.items())
        self.starts = [f[0] for f in self.sorted]

    def where(self, a):
        i = bisect.bisect_right(self.starts, a) - 1
        if i >= 0 and a < self.sorted[i][0] + max(self.sorted[i][1], 2):
            return f"{self.sorted[i][2]}+0x{a - self.sorted[i][0]:x}"
        return f"0x{a:08x}"


class Board:
    """Registers read back what was written, except the status bits a driver waits for."""
    GPIO = range(0x40010800, 0x40012000)

    def __init__(self, seed):
        self.regs, self.reads, self.cyc = {}, collections.Counter(), 0
        self.pressed, self.reset = set(), False
        self.noise = random.Random(seed)

    def read(self, a, size):
        if a == 0xE0001004:                                    # DWT CYCCNT
            self.cyc += CYC_PER_READ
            return self.cyc & 0xFFFFFFFF
        if a == 0xE000E018:                                    # SysTick VAL
            self.cyc += 20
            return 239999 - self.cyc % 240000
        v = self.regs.get(a, 0)
        if a == 0x40021000:                                    # CRM CTRL: each clock is stable once on
            v |= (v & 0x01010001) << 1 | 0x02020002
        elif a == 0x40021004:                                  # CRM CFG: the clock switch took effect
            v = (v & ~0xC) | (v & 3) << 2
        elif a in (0x4002200C, 0x4002204C):                    # flash STS, both banks: operation done
            v = 0x20
        elif a in self.GPIO and a & 0x3FF == 8:                # IDT: pull-ups, all high but a pressed key
            v = 0xFFFF
            if a == 0x40010808:
                v &= ~sum(1 << b for k, b in (("ok", 9), ("plus", 13), ("minus", 14)) if k in self.pressed)
            if a == 0x40010C08 and "back" in self.pressed:
                v &= ~(1 << 14)
        elif a & 0xFFF == 8 and a >> 12 in (0x40013, 0x40003):   # SPI STS: ready both ways
            v = 3
        elif a in (0x40012400, 0x40012800):                    # ADC STS: converted
            v |= 0x12
        elif a in (0x40012408, 0x40012808):                    # ADC CTRL2: calibration over
            v &= ~0xC
        elif a != 0xE000ED04:                                  # ICSR stays 0: thread mode
            self.reads[a] += 1
            if self.reads[a] > 4000:                           # a wait on a bit not modelled above
                v = self.noise.getrandbits(32)
        return v & ((1 << 8 * size) - 1)

    def write(self, a, val):
        self.reads.pop(a, None)
        if a in self.GPIO and a & 0x3FF in (0x10, 0x14):       # SCR sets and clears, CLR clears
            odt = (a & ~0x3FF) | 0x0C
            clear = val >> 16 if a & 0x3FF == 0x10 else val
            sets = val & 0xFFFF if a & 0x3FF == 0x10 else 0
            self.regs[odt] = (self.regs.get(odt, 0) & ~clear | sets) & 0xFFFF
            return
        if a == 0xE000ED0C and val >> 16 == 0x05FA and val & 4:   # AIRCR SYSRESETREQ
            self.reset = True
        self.regs[a] = val


def run(elf, ms_total, seed, flash=None, verbose=False):
    """(error or None, functions reached, keys pressed)"""
    import unicorn as uc
    from unicorn import arm_const as arm
    mem = bytearray(flash or b"") + b"\xff" * (FLASH_SIZE - len(flash or b""))
    for addr, data in elf.load:
        mem[addr - FLASH:addr - FLASH + len(data)] = data
    m = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_THUMB | uc.UC_MODE_MCLASS)
    m.ctl_set_cpu_model(arm.UC_CPU_ARM_CORTEX_M4)
    m.mem_map(FLASH, FLASH_SIZE)
    m.mem_write(FLASH, bytes(mem))
    rng = random.Random(seed)
    m.mem_map(RAM, RAM_SIZE)
    m.mem_write(RAM, rng.randbytes(RAM_SIZE))                  # nothing may rely on SRAM the startup code did not write
    m.mem_map(0x1FFFE000, 0x2000)
    m.mem_write(0x1FFFE000, b"\xff" * 0x2000)
    m.mem_write(UID, UID_BYTES)
    board = Board(seed)
    err, now, seen = [], [0], set()

    def fail(text):
        if not err:
            err.append(f"{text} at {elf.where(m.reg_read(arm.UC_ARM_REG_PC))}, "
                       f"called from {elf.where(m.reg_read(arm.UC_ARM_REG_LR))}, {now[0]} ms after reset")
        m.emu_stop()

    def on_write(_, off, _size, val, base):
        board.write(base + off, val)
        if board.reset:
            fail("reset requested")

    for base, size in ((0x40000000, 0x30000), (0x50000000, 0x40000), (0xE0000000, 0x100000)):
        m.mmio_map(base, size, lambda _, off, n, b: board.read(b + off, n), base, on_write, base)

    def on_bad(_, _acc, addr, _size, _val, _ud):
        fail(f"access outside the memory map (0x{addr:08x})")
        return False

    entries = {a: n for n, (a, _) in elf.funcs.items()}

    def on_block(_, a, _size, _ud):
        if a in entries and a not in seen:
            seen.add(a)
            if verbose:
                print(f"  {now[0]:5d} ms  {entries[a]}")

    # Address 0 stays unmapped: the K2 aliases the bootloader there, so a call through a null pointer runs garbage.
    m.hook_add(uc.UC_HOOK_MEM_INVALID, on_bad)
    m.hook_add(uc.UC_HOOK_INTR, lambda _, n, __: fail(f"CPU exception {n}"))
    m.hook_add(uc.UC_HOOK_BLOCK, on_block)
    vectors = struct.unpack("<16I", bytes(mem[APP - FLASH:APP - FLASH + 64]))
    ret = RAM + RAM_SIZE - 16                                  # a "b ." an interrupt handler returns to
    m.mem_write(ret, b"\xfe\xe7")
    m.reg_write(arm.UC_ARM_REG_SP, vectors[0])

    def systick():
        ctx = m.context_save()
        m.reg_write(arm.UC_ARM_REG_SP, (m.reg_read(arm.UC_ARM_REG_SP) - 256) & ~7)
        m.reg_write(arm.UC_ARM_REG_LR, ret | 1)
        m.emu_start(vectors[15] | 1, ret, count=200000)
        if m.reg_read(arm.UC_ARM_REG_PC) != ret:
            fail("SysTick handler does not return")
        m.context_restore(ctx)

    pc, keys, held_ms = vectors[1], 0, 0
    for now[0] in range(ms_total):
        t = now[0] - WALK_FROM_MS
        if t >= 0:
            if t % WALK_STEP_MS == 0:
                board.pressed = {rng.choice(("ok", "ok", "plus", "plus", "plus", "minus", "back"))}
                held_ms = rng.choice((50, 50, 50, 140))
                keys += 1
            if t % WALK_STEP_MS == held_ms:
                board.pressed = set()
        try:
            m.emu_start(pc | 1, 0xFFFFFFFE, count=INSN_PER_MS)
        except uc.UcError as e:
            fail(str(e))
        pc = m.reg_read(arm.UC_ARM_REG_PC)
        board.cyc += INSN_PER_MS
        if not err and board.regs.get(0xE000E010, 0) & 2 and not m.reg_read(arm.UC_ARM_REG_PRIMASK):
            try:
                systick()
            except uc.UcError as e:
                fail(f"SysTick handler: {e}")
        if err:
            return err[0], seen, keys
    for label, sym in MUST_REACH.items():
        if sym not in elf.funcs:
            return f"{sym} is not in the image: update MUST_REACH in tools/boot_emu.py", seen, keys
        if elf.funcs[sym][0] not in seen:
            return f"{label} not reached in {ms_total} ms, still in {elf.where(pc)}", seen, keys
    return None, seen, keys


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("elf")
    ap.add_argument("--ms", type=int, default=5000)
    ap.add_argument("--seed", type=int, default=12)
    ap.add_argument("--flash")
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    with open(a.elf, "rb") as f:
        elf = Elf(f.read())
    flash = None
    if a.flash:
        with open(a.flash, "rb") as f:
            flash = f.read(FLASH_SIZE)
    err, seen, keys = run(elf, a.ms, a.seed, flash, a.v)
    if err:
        print(f"boot: {err}", file=sys.stderr)
        return 1
    print(f"boot: main loop and USB reached, {a.ms} ms run, {keys} key presses, {len(seen)} functions entered")
    return 0


if __name__ == "__main__":
    sys.exit(main())
