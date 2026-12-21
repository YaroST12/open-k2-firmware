// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
/* littlefs build configuration, force-included into lfs.c and by include/k2/core/fs.hpp before lfs.h.
 * No malloc, no asserts, no printing: static buffers only. */
#ifndef K2_LFS_CFG_H
#define K2_LFS_CFG_H
#define LFS_NO_MALLOC
#define LFS_NO_ASSERT
#define LFS_NO_DEBUG
#define LFS_NO_WARN
#define LFS_NO_ERROR
#define LFS_NAME_MAX 40     /* lfs_info lives on the stack: 41 bytes instead of 256 */
/* K2 patch (third_party/littlefs/K2_PATCHES.md): reads copy and CRC straight from a memory-mapped volume (lfs_config.mapped). */
#define LFS_K2_MAPPED
/* K2 patch: compile out unused littlefs paths (custom userattrs, O_EXCL, mid-file overwrite, SEEK_CUR/END, read-write mixed handles). */
#define LFS_K2_SLIM
/* K2 patch: the fetch cache, metadata blocks (this many, 4 bytes each in lfs_t) whose commits passed their CRC: a later fetch
 * skips it. Journal on the host (tests/test_run_writes): 1 slot saves 4 % of the CRC bytes, 2 14 %, 3 81 %, 4 82 %, 8 the same. A walk
 * (mount, used_blocks, pre-erase, scrub) fetches every metadata pair in turn: with fewer slots than pairs (7 on a volume with every
 * store full, tests/test_volume_budget) the least-recent-first order evicts each pair before the next walk reaches it, so 4 slots
 * saved nothing there (5964 B of CRC a walk); 12 hold every pair and a repeat walk CRCs 70 B. */
#ifndef LFS_K2_FETCH_CACHE
#define LFS_K2_FETCH_CACHE 12
#endif
#ifndef __arm__
#define LFS_K2_COUNT        /* host tests: per-volume read counters in lfs_t */
#endif

#include <stddef.h>
#include <stdint.h>
/* littlefs's CRC-32 (src/core/fs.cpp: a 1 KB byte table, table and loop in the zero-wait block): the fs check and every metadata
 * fetch pass each byte through it. Only lfs.c calls it. What it costs since boot (fs::io_count on the K2): bytes, and on the K2
 * core cycles (two cycle-counter reads a call). */
#ifdef __cplusplus
extern "C" {
#endif
extern uint32_t k2_lfs_crc_cyc, k2_lfs_crc_bytes;
/* The tree walks behind fs::Fs::used_blocks (src/core/fs.cpp): how many, and on the K2 their core cycles (reads and CRC included). */
extern uint32_t k2_lfs_walk_cyc, k2_lfs_walks;
/* Bytes littlefs read out of the volume: copies from the map (lfs.c) plus read callbacks (src/drivers/fs_flash.cpp). */
extern uint32_t k2_lfs_read_bytes;
uint32_t k2_lfs_crc(uint32_t crc, const void *buffer, size_t size);
#ifdef __cplusplus
}
#endif
#define LFS_CRC k2_lfs_crc
#endif
