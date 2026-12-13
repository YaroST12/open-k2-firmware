// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
/* Zero-wait flash placement markers (C and C++).
 *
 * The AT32F403A runs the first 256 KB of flash (0x08000000..0x0803FFFF) with zero wait states; everything above
 * it pays wait states on every fetch. The window is filled from a profile (tools/zw_hot.txt, tools/zw_place.py):
 * its pins and the hot tables (`.rodata.hot.*` among them) form the asserted hot block, then its sampled code,
 * hottest first. `.text.hot.*` code the list does not name follows in the window while room is left, and its
 * file is compiled for speed (Makefile HOT_SRC_FILES). Deadline code belongs in the list as a pin.
 *
 *   K2_HOT       before a function: `K2_HOT void f();` or `K2_HOT static int g() {...}`, also on templates,
 *                member functions and extern "C" ISRs; on a lambda it follows the parameter list:
 *                `[](int x) K2_HOT { ... }`. A lambda never inherits its enclosing function's mark or link.ld pin;
 *                a lambda passed as a function pointer runs through an unmarked thunk, so use a named function.
 *   K2_HOT_DATA  before a small const table: `K2_HOT_DATA static const uint16_t kLut[16] = {...};`
 *
 * Why a per-use section name: GCC rejects one shared section name across a COMDAT (template, inline, in-class)
 * function and an ordinary one ("section type conflict"). `<file>:<line>` is unique per use and, being a
 * `.text.hot.` prefix, still matches the linker pattern. Do not mark whole files or init code.
 *
 * Off the target (host tests) both markers expand to nothing. */
#ifndef K2_CORE_HOT_H_
#define K2_CORE_HOT_H_

#define K2_HOT_STR2_(x) #x
#define K2_HOT_STR_(x) K2_HOT_STR2_(x)

/* K2_HOT_BLOCK (Makefile, default 1): 0 builds without the placement, both markers expand to nothing and the linker
 * script has no hot block, for A/B performance comparison. Code may read it (the selftest's placement check does). */
#ifndef K2_HOT_BLOCK
#define K2_HOT_BLOCK 1
#endif

#if defined(__arm__) && defined(__GNUC__) && K2_HOT_BLOCK
#define K2_HOT __attribute__((section(".text.hot." __FILE_NAME__ ":" K2_HOT_STR_(__LINE__))))
#define K2_HOT_DATA __attribute__((section(".rodata.hot." __FILE_NAME__ ":" K2_HOT_STR_(__LINE__))))
#else
#define K2_HOT
#define K2_HOT_DATA
#endif

#endif /* K2_CORE_HOT_H_ */
