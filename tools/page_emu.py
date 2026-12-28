#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Times page switches of the linked image in the Unicorn emulator, and says which functions take the time.

    docker run --rm -v $PWD:/workspace:ro -w /workspace open-k2-builder:latest \\
        python3 tools/page_emu.py build/open_k2.elf [--pages home,link,graphs] [--top 25] [--tree 300]

The image boots as in tools/boot_emu.py, with a power monitor (5.15 V, 0 A) and a FUSB302 without a partner on the two I2C buses.
Once it idles, Ui::goto_page() is called between two loop passes, as the remote does, and the paint runs through the real main loop:
passes, slow tasks, SysTick, the DMA and the black map included. Time is modelled, not executed:
  - an instruction costs one cycle, plus its extra for loads, stores, multi-register moves, divides and taken branches;
  - code past the zero-wait window costs COLD times that (data reads from that flash are not told apart: a hook on them breaks Unicorn's IT blocks);
  - SPI3 moves 16 bits in 128 cycles of 240 MHz, whatever the core clock; the core clock follows CRM CFG.
--calibrate holds the CPU cost against the selftest cycles of a K2 (within 18 % on the text and fill checks). No USB traffic, no PD
contract, no core load of an attached host: a K2 needed 0 to 16 ms more per page (Link 27), so compare two images, not a page with a K2."""
import argparse
import bisect
import collections
import json
import struct
import sys

sys.path.insert(0, __file__.rsplit("/", 1)[0])
from boot_emu import APP, FLASH, FLASH_SIZE, RAM, RAM_SIZE, UID, UID_BYTES, Board, Elf   # noqa: E402

WINDOW_END = 0x08040000
COLD = 3.3
MS = 240000                      # one millisecond in ticks of the full clock
PX = 128                         # one pixel on the wire at SPI3 /4
PAGES = {"home": 0, "detail": 1, "chargertest": 2, "lines": 3, "settings": 4, "graphs": 5, "ripple": 6, "trigger": 7,
         "usblink": 13, "link": 17, "diag": 18, "battery": 24, "tools": 27, "pdspec": 29}
IN_FLIGHT, FULL_US = 0x10, 0x44  # Ui::timing_in_flight_, Ui::full_us_ (llvm-dwarfdump --name=full_us_ build/open_k2.elf)
CTRL, DTCNT = 0x4002041C, 0x40020420
IDR, BSRR, BRR, CRH = 0x40010C08, 0x40010C10, 0x40010C14, 0x40010C04


class I2cSlave:
    """One bus of bit-banged I2C with one register chip on it."""

    def __init__(self, addr, regs, wide):
        self.addr, self.regs, self.wide = addr, regs, wide    # wide: bytes per register, no pointer increment
        self.scl = self.sda = 1
        self.out = 1
        self.state, self.bits, self.byte, self.reg, self.n = "idle", 0, 0, 0, 0

    def value(self):
        v = self.regs.get(self.reg if self.wide else self.reg + self.n, 0)
        if self.wide:
            w = self.wide(self.reg)
            return v >> 8 * (w - 1 - self.n % w) & 0xFF
        return v & 0xFF

    def lines(self, scl, sda):
        if self.scl and scl and sda != self.sda:
            self.out = 1
            if not sda:
                self.state, self.bits, self.byte = "addr", 0, 0
            else:
                self.state = "idle"
        elif scl and not self.scl and self.state != "idle":    # rising: sample
            if self.bits < 8 and self.state != "read":
                self.byte = (self.byte << 1 | sda) & 0xFF
            elif self.bits == 8 and self.state == "read":
                self.ack = not sda
            self.bits += 1
        elif self.scl and not scl and self.state != "idle":    # falling: drive
            self.out = 1
            if self.bits == 8:
                if self.state == "addr":
                    if self.byte >> 1 == self.addr:
                        self.out = 0
                        self.next = "read" if self.byte & 1 else "reg"
                        self.n = 0
                    else:
                        self.next = "idle"
                elif self.state == "reg":
                    self.reg, self.n, self.next, self.out = self.byte, 0, "write", 0
                elif self.state == "write":
                    if not self.wide:
                        self.wr(self.reg + self.n, self.byte)
                    self.n += 1
                    self.next, self.out = "write", 0
                elif self.state == "read":
                    self.next = "read"
            elif self.bits == 9:
                if self.state == "read":
                    self.n += 1
                    self.next = "read" if self.ack else "idle"
                self.state, self.bits, self.byte = self.next, 0, 0
            if self.state == "read" and self.bits < 8:
                self.out = self.value() >> (7 - self.bits) & 1
        self.scl, self.sda = scl, sda

    def wr(self, reg, val):
        if reg not in (0x01, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43):
            self.regs[reg] = val


class TimedBoard(Board):
    def __init__(self, seed):
        super().__init__(seed)
        self.t = 0.0                                           # time, in ticks of 240 MHz
        self.cyc = 0.0                                         # core cycles
        self.div = 1
        self.next_ms = float(MS)
        self.tick_load = MS
        self.wire_free = 0.0                                   # when SPI3 has shifted out what it holds
        self.dma_t0 = self.dma_n = 0
        self.wire_px = self.windows = 0
        self.ina = I2cSlave(0x40, {0x3E: 0x5449, 0x3F: 0x2371, 0x05: 1648, 0x06: 3360}, lambda r: 3 if r in (8,) else 5 if r in (9, 10) else 2)
        self.fusb = I2cSlave(0x22, {0x01: 0x91, 0x02: 0x03, 0x40: 0x00, 0x41: 0x20}, None)
        self.odr = 0xFFFF
        self.frame, self.sent = {}, set()
        self.waste, self.who = collections.defaultdict(lambda: [0, 0, 0]), lambda: ""
        self.cmd, self.args = 0, []
        self.win = [0, 239, 0, 319]
        self.cur = [0, 0]
        self.mem_read = None

    def swapped(self, src, n):
        d = bytearray(self.mem_read(src, 2 * n))
        d[0::2], d[1::2] = d[1::2], d[0::2]
        return bytes(d)

    def px(self, data):
        """Big-endian RGB565 pixels at the write pointer."""
        x0, x1, y0, y1 = self.win
        n = len(data) // 2
        same = again = 0
        for i in range(0, len(data), 2):
            x, y = self.cur
            if x < 320 and y < 320:
                v = data[i] << 8 | data[i + 1]
                same += self.frame.get((x, y)) == v
                again += (x, y) in self.sent
                self.sent.add((x, y))
                self.frame[(x, y)] = v
            self.cur[0] += 1
            if self.cur[0] > x1:
                self.cur = [x0, y + 1 if y < y1 else y0]
        w = self.waste[self.who()]
        for k, v in enumerate((n, same, again)):
            w[k] += v

    def byte(self, v):
        if not self.odr & 16:
            self.cmd, self.args = v, []
            if v == 0x2C:
                self.cur = [self.win[0], self.win[2]]
            return
        self.args.append(v)
        if len(self.args) == 4 and self.cmd in (0x2A, 0x2B):
            lo, hi = self.args[0] << 8 | self.args[1], self.args[2] << 8 | self.args[3]
            self.win[0 if self.cmd == 0x2A else 2:2 if self.cmd == 0x2A else 4] = [lo, hi]

    def spend(self, cycles):
        self.cyc += cycles
        self.t += cycles * self.div

    def dma_left(self):
        return max(0, self.dma_n - int((self.t - self.dma_t0) / PX))

    def bus(self):
        o = self.odr
        ina_in = (self.regs.get(CRH, 0) >> 4 & 3) == 0         # PB9 mode bits 0: an input
        self.ina.lines(o >> 8 & 1, 1 if ina_in else o >> 9 & 1)
        self.fusb.lines(o >> 10 & 1, o >> 11 & 1)

    def read(self, a, size):
        self.spend(2)
        if a == 0xE0001004:
            self.spend(2)
            return int(self.cyc) & 0xFFFFFFFF
        if a == 0xE000E018:
            left = (self.next_ms - self.t) / self.div - 1      # a wrap waits for the next block: SysTick is pending until then
            return int(max(0, min(left, MS / self.div - 1)))
        if a == 0xE000ED04:
            return 0
        if a == DTCNT:
            left = self.dma_left()
            if left:
                self.spend(4)
            return left
        if a & 0xFFF == 8 and a >> 12 == 0x40003:              # SPI3 STS: TDBE bit 1, BF bit 7
            left = self.wire_free - self.t
            return (2 if left <= 64 * 2 else 0) | (0x80 if left > 0 else 0)
        if a == IDR:
            v = self.odr & 0xFFFF | 0x5000                     # BACK (PB14) and INT_N (PB12) are up
            if not self.fusb.out:
                v &= ~(1 << 11)
            if not self.ina.out:
                v &= ~(1 << 9)
            return v & ((1 << 8 * size) - 1)
        return super().read(a, size)

    def write(self, a, val):
        self.spend(1)
        if a in (BSRR, BRR):
            clear, sets = (val >> 16, val & 0xFFFF) if a == BSRR else (val, 0)
            self.odr = (self.odr & ~clear | sets) & 0xFFFF
            return self.bus()
        if a == 0x40010C0C:
            self.odr = val & 0xFFFF
            return self.bus()
        if a == CTRL:
            if val & 1 and not self.regs.get(CTRL, 0) & 1:
                self.dma_t0, self.dma_n = max(self.t, self.wire_free), self.regs.get(DTCNT, 0)
                self.wire_free = self.dma_t0 + self.dma_n * PX
                self.wire_px += self.dma_n
                src = self.regs.get(0x40020428, 0)
                self.px(self.swapped(src, self.dma_n) if val & 0x80 else self.swapped(src, 1) * self.dma_n)
        elif a == 0x40003C0C:                                  # SPI3 DT
            bits = 16 if self.regs.get(0x40003C00, 0) & 0x800 else 8
            self.wire_free = max(self.t, self.wire_free) + bits * 8
            if bits == 16:
                self.wire_px += 1
                self.px(struct.pack(">H", val & 0xFFFF))
            else:
                self.windows += val == 0x2C
                self.byte(val & 0xFF)
        elif a == 0x40021004:                                  # CRM CFG: AHBDIV bits 7:4
            h = val >> 4 & 15
            self.div = {8: 2, 9: 4, 10: 8}.get(h, 1)
        elif a == 0xE000E018:
            self.next_ms = self.t + MS
        super().write(a, val)
        if a == CRH:
            self.bus()


def block_cost(mem, a, size):
    """(cycles of a straight pass through the block, bytes)"""
    cyc, i, end = 0, a - FLASH, a - FLASH + size
    while i < end:
        h = mem[i] | mem[i + 1] << 8
        cyc += 1
        top = h >> 11
        if top in (0x1D, 0x1E, 0x1F):
            h2 = mem[i + 2] | mem[i + 3] << 8
            if h & 0xFE40 == 0xE800:                           # LDM / STM
                cyc += bin(h2).count("1")
            elif h & 0xFE40 == 0xE840:                         # LDRD / STRD / TBB
                cyc += 2
            elif h & 0xFE00 == 0xF800:                         # LDR / STR
                cyc += 0.6
            elif h & 0xFF90 == 0xFB90:                         # SDIV / UDIV
                cyc += 5
            i += 4
        else:
            if top in range(9, 20) and not 0x4400 <= h < 0x4800:
                cyc += 0.6
            elif h & 0xF600 == 0xB400:                         # PUSH / POP
                cyc += bin(h & 0x1FF).count("1")
            i += 2
    return cyc + 1.5                                           # most blocks end in a taken branch


class Emu:
    def __init__(self, elf, seed=12, flash=None):
        import random

        import unicorn as uc
        from unicorn import arm_const as arm
        self.uc, self.arm, self.elf = uc, arm, elf
        mem = bytearray(flash or b"") + b"\xff" * (FLASH_SIZE - len(flash or b""))
        for addr, data in elf.load:
            mem[addr - FLASH:addr - FLASH + len(data)] = data
        self.mem = mem
        m = self.m = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_THUMB | uc.UC_MODE_MCLASS)
        m.ctl_set_cpu_model(arm.UC_CPU_ARM_CORTEX_M4)
        m.mem_map(FLASH, FLASH_SIZE)
        m.mem_write(FLASH, bytes(mem))
        m.mem_map(RAM, RAM_SIZE)
        m.mem_write(RAM, random.Random(seed).randbytes(RAM_SIZE))
        m.mem_map(0x1FFFE000, 0x2000)
        m.mem_write(0x1FFFE000, b"\xff" * 0x2000)
        m.mem_write(UID, UID_BYTES)
        b = self.b = TimedBoard(seed)
        for base, size in ((0x40000000, 0x30000), (0x50000000, 0x40000), (0xE0000000, 0x100000)):
            m.mmio_map(base, size, lambda _, off, n, bb: b.read(bb + off, n), base, lambda _, off, _s, v, bb: b.write(bb + off, v), base)
        b.mem_read = m.mem_read
        b.who = lambda: " < ".join([n for n, _ in reversed(self.stack) if "3lcd" not in n and "systick" not in n][:4])
        self.err = None
        self.costs, self.names = {}, {}
        self.prof = None
        self.stack = []
        self.stop_at = None
        self.entry = {a: n for n, (a, _) in elf.funcs.items()}
        m.hook_add(uc.UC_HOOK_MEM_INVALID, self.bad)
        m.hook_add(uc.UC_HOOK_INTR, lambda _, n, __: self.fail(f"CPU exception {n}"))
        m.hook_add(uc.UC_HOOK_BLOCK, self.block)
        self.vec = struct.unpack("<16I", bytes(mem[APP - FLASH:APP - FLASH + 64]))
        self.ret = RAM + RAM_SIZE - 16
        m.mem_write(self.ret, b"\xfe\xe7")
        m.reg_write(arm.UC_ARM_REG_SP, self.vec[0])
        self.pc = self.vec[1]
        self.in_isr = False
        pass_a, pass_n = elf.funcs["_ZN2k28mainloop4passEv"]
        self.pass_entry = pass_a

    def fail(self, text):
        self.err = self.err or f"{text} at {self.elf.where(self.m.reg_read(self.arm.UC_ARM_REG_PC))}"
        self.m.emu_stop()

    def bad(self, _, _acc, addr, _size, _val, _ud):
        self.fail(f"access outside the memory map (0x{addr:08x})")
        return False

    def add(self, dt):
        self.prof[self.cur] += dt
        self.folded[tuple(s[0] for s in self.stack)] += dt

    def func(self, a):
        n = self.names.get(a)
        if n is None:
            i = bisect.bisect_right(self.elf.starts, a) - 1
            n = self.names[a] = self.elf.sorted[i][2]
        return n

    def block(self, m, a, size, _ud):
        b = self.b
        c = self.costs.get(a)
        if c is None:
            if not FLASH <= a < FLASH + FLASH_SIZE:
                return
            c = self.costs[a] = block_cost(self.mem, a, size) * (COLD if a >= WINDOW_END else 1)
        if self.prof is not None:
            t = b.t                                            # register accesses since the last block belong to that block's function
            if self.stack:
                self.add(t - self.last_t)
            while self.stack and self.stack[-1][1] == a:
                self.stack.pop()
            if a in self.entry:
                self.stack.append((self.entry[a], m.reg_read(self.arm.UC_ARM_REG_LR) & ~1))
            self.cur = self.func(a)
            if not self.stack:
                self.stack.append((self.cur, 0))
            self.add(c * b.div)
            b.spend(c)
            self.last_t = b.t
        else:
            b.spend(c)
        if a == self.pass_entry:
            self.passes.append(b.t)
            if self.prof is not None and not m.mem_read(self.ui + IN_FLIGHT, 1)[0]:
                self.end, self.done_prof, self.prof, self.px_end, self.w_end = b.t, self.prof, None, b.wire_px, b.windows
        if b.t >= b.next_ms and not self.in_isr:
            self.want_tick = True
            m.emu_stop()

    def systick(self):
        m, arm = self.m, self.arm
        self.b.next_ms += MS
        if self.b.regs.get(0xE000E010, 0) & 3 != 3:            # SysTick is off: early boot
            return
        self.in_isr = True
        ctx = m.context_save()
        m.reg_write(arm.UC_ARM_REG_SP, (m.reg_read(arm.UC_ARM_REG_SP) - 256) & ~7)
        m.reg_write(arm.UC_ARM_REG_LR, self.ret | 1)
        prof, self.prof = self.prof, None
        m.emu_start(self.vec[15] | 1, self.ret)
        self.prof = prof
        if prof is not None:
            self.last_t = self.b.t
        m.context_restore(ctx)
        self.in_isr = False
        self.b.spend(24)

    passes = []

    def run_until(self, done, until=0):
        """Runs until done() is true at a wfi, or the emulation reaches the address until."""
        m, arm = self.m, self.arm
        while not self.err:
            self.want_tick = False
            try:
                m.emu_start(self.pc | 1, until or self.ret)
            except self.uc.UcError as x:
                self.fail(f"{x}, {self.b.t / MS:.1f} ms")
                break
            self.pc = m.reg_read(arm.UC_ARM_REG_PC)
            if self.err:
                break
            if until and self.pc == until:
                return True
            if self.want_tick:
                self.systick()
                continue
            if self.mem[self.pc - FLASH - 2:self.pc - FLASH] == b"\x30\xbf" or self.mem[self.pc - FLASH:self.pc - FLASH + 2] == b"\x30\xbf":
                if self.mem[self.pc - FLASH:self.pc - FLASH + 2] == b"\x30\xbf":
                    self.pc += 2
                if self.b.t < self.b.next_ms:
                    self.idle += self.b.next_ms - self.b.t
                    self.b.cyc += (self.b.next_ms - self.b.t) / self.b.div
                    self.b.t = self.b.next_ms
                    if self.prof is not None:
                        self.last_t = self.b.t
                self.systick()
                if done and done():
                    return True
                continue
            self.fail("stopped")
        return False

    idle = 0.0

    def call(self, name, *args):
        """Calls a function from the idle point, SysTick running."""
        m, arm = self.m, self.arm
        ctx = m.context_save()
        pc = self.pc
        for r, v in zip((arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2), args):
            m.reg_write(r, v)
        stub = self.ret - 16
        m.mem_write(stub, b"\xfe\xe7")
        m.reg_write(arm.UC_ARM_REG_LR, stub | 1)
        self.pc = self.elf.funcs[name][0]
        ok = self.run_until(None, stub)
        m.context_restore(ctx)
        self.pc = pc
        return ok


def ppm(board, path):
    with open(path, "wb") as f:
        f.write(b"P6 240 240 255\n")
        x_off = 80 if any(x >= 240 for x, _ in board.frame) else 0
        for y in range(240):
            for x in range(240):
                v = board.frame.get((x + x_off, y), 0)
                f.write(bytes((v >> 8 & 0xF8, v >> 3 & 0xFC, v << 3 & 0xF8)))


def symbol(data, elf, name):
    phoff, shoff = struct.unpack_from("<II", data, 28)
    shsize, shnum = struct.unpack_from("<HH", data, 46)
    secs = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shsize) for i in range(shnum)]
    for s in secs:
        if s[1] == 2:
            stroff = secs[s[6]][4]
            for o in range(s[4], s[4] + s[5], 16):
                n, value, _, _ = struct.unpack_from("<IIIB", data, o)
                if data[stroff + n:data.index(b"\0", stroff + n)] == name:
                    return value
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("elf")
    ap.add_argument("--pages", default="home,link,graphs,chargertest,detail,settings,lines")
    ap.add_argument("--from", dest="before", help="open this page before each one (default: the one before in --pages)")
    ap.add_argument("--ms", type=int, default=7000, help="boot and settle for this long")
    ap.add_argument("--flash")
    ap.add_argument("--calibrate", action="store_true", help="time the checks of a K2_SELFTEST=1 image against tools/perf_baseline.json")
    ap.add_argument("--shots", help="write the panel after each page here, as .ppm")
    ap.add_argument("--waste", type=int, default=0, help="who sent the pixels of each switch (the N largest): already on the panel, sent again")
    ap.add_argument("--top", type=int, default=0)
    ap.add_argument("--tree", type=float, default=0, help="call tree down to this many us")
    a = ap.parse_args()
    data = open(a.elf, "rb").read()
    elf = Elf(data)
    e = Emu(elf, flash=open(a.flash, "rb").read(FLASH_SIZE) if a.flash else None)
    ui = symbol(data, elf, b"_ZN2k212_GLOBAL__N_14g_uiE") or symbol(data, elf, b"_ZN12_GLOBAL__N_14g_uiE")
    goto = next(n for n in elf.funcs if n.startswith("_ZN2k22Ui9goto_pageEhm"))
    if not ui:
        print("no g_ui symbol", file=sys.stderr)
        return 1
    if not e.run_until(lambda: e.b.t >= a.ms * MS):
        print(e.err, file=sys.stderr)
        return 1
    e.ui = ui
    print(f"booted: {e.b.t / MS:.0f} ms, clock /{e.b.div}")
    if a.calibrate:
        return calibrate(e)
    order = a.pages.split(",")
    prev = None
    quiet = [0]

    def settled():
        """20 ms without a pixel on the wire."""
        if e.b.wire_px != quiet[1]:
            quiet[0], quiet[1] = e.b.t, e.b.wire_px
        return e.b.t - quiet[0] > 45 * MS

    opens = "_ZN2k27idle_hw12_GLOBAL__N_111paint_boostEm"

    def ms_now():
        return int(e.b.t / MS)
    for name in order:
        if a.before and prev != a.before:
            e.call(goto, ui, PAGES[a.before], ms_now())
            t = e.b.t
            e.run_until(lambda: e.b.t - t > 1200 * MS)
        t0 = e.b.t
        e.run_until(lambda: e.b.t - t0 > 600 * MS)             # the boost of the page before is over
        t0, e.idle = e.b.t, 0.0
        e.run_until(lambda: e.b.t - t0 > 1000 * MS)
        busy = 100 * (1 - e.idle / (e.b.t - t0))
        px0, w0, t0, e.passes = e.b.wire_px, e.b.windows, e.b.t, []
        e.prof, e.folded, e.stack, e.last_t, e.idle = collections.Counter(), collections.Counter(), [], e.b.t, 0.0
        e.end = None
        e.b.sent, e.b.waste = set(), collections.defaultdict(lambda: [0, 0, 0])
        if opens in elf.funcs:                                 # Remote::set_page: the clock first
            e.call(opens, ms_now())
        e.call(goto, ui, PAGES[name], ms_now())
        e.run_until(lambda: e.end)
        prof, folded, done, waste = e.done_prof, e.folded, e.end, e.b.waste
        e.b.waste = collections.defaultdict(lambda: [0, 0, 0])
        total = struct.unpack("<I", e.m.mem_read(ui + FULL_US, 4))[0] / 1000
        marks = [t0] + [t for t in e.passes if t < done] + [done]
        slices = [(y - x) / MS for x, y in zip(marks, marks[1:])]
        print(f"{(prev or '-') + ' > ' + name:26s} {total:6.1f} ms  wire {(e.px_end - px0) * PX / MS:5.1f} ms ({(e.px_end - px0) / 57600:.2f} screens, "
              f"{e.w_end - w0} windows)  idle {e.idle / MS:.1f}  passes {' '.join(f'{s:.1f}' for s in slices)}  (before: busy {busy:.1f} %)")
        if a.shots:
            t0 = e.b.t
            e.run_until(lambda: e.b.t - t0 > 60 * MS)
            ppm(e.b, f"{a.shots}/{name}.ppm")
        if a.waste:
            for who, w in sorted(waste.items(), key=lambda kv: -kv[1][0])[:a.waste]:
                print(f"      {w[0]:6d} px, {w[1]:6d} already so, {w[2]:6d} again  {who}")
        if a.top:
            for n, c in prof.most_common(a.top):
                print(f"    {c / MS:6.2f} ms {'cold' if elf.funcs[n][0] >= WINDOW_END else '    '} {n}")
        if a.tree:
            tree(folded, a.tree / 1000)
        prev = name
        if e.err:
            print(e.err, file=sys.stderr)
            return 1
    return 0


def calibrate(e):
    """The selftest checks (a K2_SELFTEST=1 image) in the model against the cycles a K2 took (tools/perf_baseline.json)."""
    checks = json.load(open(__file__.rsplit("/", 1)[0] + "/perf_baseline.json"))["checks"]
    out = RAM + RAM_SIZE - 512
    for name, k in checks.items():
        f = next((n for n in e.elf.funcs if f"check_{name}E" in n), None)
        if f is None:
            continue
        e.b.div = 1
        c0 = e.b.cyc
        if not e.call(f, out):
            print(name, e.err)
            break
        c = e.b.cyc - c0
        print(f"{name:12s} K2 {k['cyc']:8d}  model {c:9.0f}  {k['cyc'] / c:5.2f}")
    return 0


def tree(folded, floor_ms, prefix=(), depth=0):
    kids = collections.Counter()
    for k, v in folded.items():
        if len(k) > len(prefix) and k[:len(prefix)] == prefix:
            kids[k[len(prefix)]] += v
    for n, v in kids.most_common():
        if v / MS < floor_ms or depth > 14:
            break
        print(f"    {v / MS:6.2f} {'  ' * depth}{n[:110]}")
        tree(folded, floor_ms, prefix + (n,), depth + 1)


if __name__ == "__main__":
    sys.exit(main())
