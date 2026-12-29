// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
/* Zero-wait flash placement markers (C and C++).
 *
 * The AT32F403A runs the first 256 KB of flash (0x08000000..0x0803FFFF) with zero wait states; everything above
 * it pays wait states on every fetch. Code is placed by the profile only (tools/zw_hot.txt, tools/zw_place.py): its P
 * lines (pins) and the hot tables (`.rodata.hot.*` among them) form the asserted hot block, then its H lines (sampled
 * code) fill the window, hottest per byte first. Code the list does not name runs past the window; there is no code
 * marker. Deadline code belongs in the list as a P line. Which files are compiled for speed (not -Oz) is
 * tools/speed_files.txt, a separate list.
 *
 *   K2_HOT_DATA  before a small const table: `K2_HOT_DATA static const uint16_t kLut[16] = {...};`
 *   K2_COLD      before an error, recovery or setup path inside hot code: `K2_COLD void fail(...);`. GCC then keeps the
 *                path out of line, optimises it for size and moves it to .text.unlikely (never placed in the window), and
 *                treats the branches that reach it as unlikely, so the hot caller shrinks. Not for code the profile
 *                has samples in: the gate fails a listed function that lies past the window.
 *
 * Why a per-use section name for K2_HOT_DATA: GCC rejects one shared section name across a COMDAT and an ordinary
 * definition. `<file>:<line>` is unique per use and, being a `.rodata.hot.` prefix, still matches the linker pattern.
 *
 * Off the target (host tests) K2_HOT_DATA expands to nothing; K2_COLD stays (it is only a hint). */
#ifndef K2_CORE_HOT_H_
#define K2_CORE_HOT_H_

#define K2_HOT_STR2_(x) #x
#define K2_HOT_STR_(x) K2_HOT_STR2_(x)

/* K2_HOT_BLOCK (Makefile, default 1): 0 builds without the placement, K2_HOT_DATA expands to nothing and the linker
 * script has no hot block, for A/B performance comparison. Code may read it (the selftest's placement check does). */
#ifndef K2_HOT_BLOCK
#define K2_HOT_BLOCK 1
#endif

#if defined(__arm__) && defined(__GNUC__) && K2_HOT_BLOCK
#define K2_HOT_DATA __attribute__((section(".rodata.hot." __FILE_NAME__ ":" K2_HOT_STR_(__LINE__))))
#else
#define K2_HOT_DATA
#endif

#if defined(__GNUC__)
#define K2_COLD [[gnu::cold]]
/* A cold function of a speed file (one that runs past the zero-wait window): built for size, like the cold files. */
#if defined(__arm__)
#define K2_SIZE [[gnu::optimize("Oz")]]
#else
#define K2_SIZE
#endif
#else
#define K2_COLD
#define K2_SIZE
#endif

#endif /* K2_CORE_HOT_H_ */
