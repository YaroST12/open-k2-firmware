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

/* littlefs's CRC-32 (its own nibble table), placed in the zero-wait block: the fs check and every metadata fetch pass each
 * byte through it, and from wait-state flash the loop costs about 3x. Only lfs.c calls it. */
#include <stddef.h>
#include <stdint.h>
#include "k2/core/hot.h"
/* What the CRC costs since boot (src/core/fs.cpp; fs::io_count on the K2): bytes, and on the K2 core cycles (two cycle-counter
 * reads a call). */
#ifdef __cplusplus
extern "C" {
#endif
extern uint32_t k2_lfs_crc_cyc, k2_lfs_crc_bytes;
/* The tree walks behind fs::Fs::used_blocks (src/core/fs.cpp): how many, and on the K2 their core cycles (reads and CRC included). */
extern uint32_t k2_lfs_walk_cyc, k2_lfs_walks;
#ifdef __cplusplus
}
#endif
__attribute__((noinline, unused)) K2_HOT static uint32_t k2_lfs_crc(uint32_t crc, const void *buffer, size_t size) {
    k2_lfs_crc_bytes += (uint32_t)size;
#if defined(__arm__)
    const uint32_t c0 = *(volatile const uint32_t *)0xE0001004u;   /* DWT CYCCNT */
#endif
    K2_HOT_DATA static const uint32_t kNib[16] = {
        0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
        0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c,
    };
    const uint8_t *p = (const uint8_t *)buffer;   /* no p + size: littlefs passes (NULL, 0) */
    for (; size; --size, ++p) {
        crc = (crc >> 4) ^ kNib[(crc ^ *p) & 0xf];
        crc = (crc >> 4) ^ kNib[(crc ^ (*p >> 4)) & 0xf];
    }
#if defined(__arm__)
    k2_lfs_crc_cyc += *(volatile const uint32_t *)0xE0001004u - c0;
#endif
    return crc;
}
#define LFS_CRC k2_lfs_crc
#endif
