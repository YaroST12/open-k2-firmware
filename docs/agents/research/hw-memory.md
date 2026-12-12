# K2 memory system: measured facts (AT32F403A)

Study k2/hw-zw-study. Every number below was measured on the K2 unless marked otherwise; core clock 240 MHz, so
1 us = 240 cycles (DWT cycle counter). Run directories are in the main checkout's `runs/`.

## Window write test (2026-12-13, `runs/2026-12-12-hwstudy/zwtest`)

Build: 1.4.2-687-6085052c, `K2_SELFTEST=1 K2_PDSPEC=0 K2_SCREENSHOT=0 EXTRA_CFLAGS="-DK2_SELFTEST_COLD=1 -DK2_ZWTEST=1"`
(`src/core/zw_test.cpp`, run first by the `selftest` shell command). The build reserves the 2 KB page
0x0803E800..0x0803EFFF (`.zw_page`, linked right after the hot block, link-time ASSERT inside the window). Erase and
program run from RAM (`.ramfunc`) with interrupts masked, through the bank-1 controller registers (0x40022000); every
readback goes through the page's own flash address.

| Step | Result |
| :--- | :--- |
| Entry, first boot after flashing | every word 0xFFFFFFFF |
| (b) Sector erase of the page | STS 0x20 (done, no error), 14 840 551 cycles = 61.8 ms (second run 15 567 721 = 64.9 ms); the word read back from RAM right after: 0xFFFFFFFF in 9 cycles; whole page 0xFF |
| (a) Program 64 half-words (32 words of a pattern) | STS 0x20 each, 1721 cycles = 7.2 us per half-word, every value; each word read back at once from RAM: all 32 match, 9 cycles per read |
| Instruction side | a two-instruction stub (0x4770202A: movs r0,#42; bx lr) programmed at page+0x400 reads back at once and, called, returns 42 |
| Read speed of the page (512 words from RAM code) | 7676 cycles before erase, after erase and after program: the same as other window flash (0x08010000: 7676); bank 1 past the window (0x08060000) 42 237; SRAM 7165 |
| (c) After a software reset (`k2_remote reboot`) | entry read: the 32 pattern words and the stub are there (pattern 32/32, 33 non-0xFF words), the stub returns 42 |

So a runtime program or erase of window flash is visible at once to data reads and to instruction fetches, and
the page still reads at window speed: the window never shows stale contents. It is ordinary flash for writing,
not fast storage: a bank-1 sector erase takes 62-65 ms with bank 1 (window included) unusable for fetches, and a
program 7.2 us per half-word (bank 2: 42-49 ms erase, 9.7 us per half-word).

## SRAM past 96 KB (same run)

Each word read twice: by the CPU with precise data bus faults ignored (FAULTMASK set, CCR.BFHFNMIGN) and by DMA1
channel 7 (memory to memory, 32-bit).

| Address | CPU read | BFSR after | DMA read | DMA transfer error |
| :--- | :--- | :--- | :--- | :--- |
| 0x20017FFC (last word of the 96 KB) | 0xFFFFFFED | 0x00 | 0xFFFFFFED | no |
| 0x20018000, 0x2001C000, 0x20020000, 0x20030000, 0x20037FFC, 0x20038000, 0x20040000 | 0 | 0x82 (PRECISERR, BFARVALID) | not written | yes |
| 0x08000000 (window, bootloader) | 0x20000660 | 0x00 | 0x20000660 | no |
| 0x0803FFFC (last window word) | 0x4912E000 | 0x00 | 0x4912E000 | no |

With the current option bytes nothing answers past 0x20017FFF: every probed address up to 0x20040000 is a bus
error for the CPU and for DMA, so there is no readable (let alone writable) alias of the window's SRAM.

## Option bytes (read only, 2026-12-13, `runs/2026-12-12-hwstudy/probe/selftest.txt`)

User system data at 0x1FFFF800, 8 words: `FFFFFF00 FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF`;
flash controller USD register (0x4002201C): 0x03FFFFFE. The first half-word is 0x00 with its complement 0xFF, and the
register's bit 1 is set: flash access protection is on. Every other byte of the block reads erased (0xFF), and the
part runs the 96 KB SRAM + 256 KB window split (the probe above), so the extended option byte is in its erased state.
Changing it means erasing and reprogramming this block, which also holds the protection byte.
