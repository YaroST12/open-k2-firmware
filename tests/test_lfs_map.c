// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// White-box tests of the K2 littlefs patch (third_party/littlefs/K2_PATCHES.md): lfs.c is compiled into this file so its static
// block-device layer (lfs_bd_read, lfs_bd_crc, lfs_bd_cmp, lfs_bd_read4) runs directly, on a mapped volume and on one read
// through the callback. Data programmed but not flushed (a pcache) must win over the map; the map must show an erase at once.
#include "k2/core/lfs_cfg.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include "../third_party/littlefs/lfs.c"
#pragma GCC diagnostic pop

#include <stdio.h>

uint32_t k2_lfs_crc_cyc, k2_lfs_crc_bytes, k2_lfs_walk_cyc, k2_lfs_walks, k2_lfs_read_bytes;
uint32_t k2_lfs_crc(uint32_t crc, const void *buffer, size_t size) {
    const uint8_t *p = buffer;
    k2_lfs_crc_bytes += (uint32_t)size;
    for (size_t i = 0; i < size; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

enum { kBlock = 256, kBlocks = 4, kCache = 16 };
static uint8_t g_disk[kBlocks * kBlock];
static unsigned g_reads;   // read callbacks
static int g_failed, g_checks;

#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #c, g_mode); } } while (0)
static const char *g_mode = "";

static int bd_read(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, void *buf, lfs_size_t n) {
    (void)c;
    g_reads++;
    memcpy(buf, &g_disk[b * kBlock + off], n);
    return 0;
}
static int bd_erase(const struct lfs_config *c, lfs_block_t b) {
    (void)c;
    memset(&g_disk[b * kBlock], 0xFF, kBlock);
    return 0;
}

static struct lfs_config g_cfg;
static lfs_t g_lfs;
static uint8_t g_rbuf[kCache], g_pbuf[kCache];

static void setup(int mapped) {
    g_mode = mapped ? "mapped" : "unmapped";
    for (unsigned i = 0; i < sizeof g_disk; i++) g_disk[i] = (uint8_t)(i * 7 + 3);
    memset(&g_cfg, 0, sizeof g_cfg);
    g_cfg.read = bd_read;
    g_cfg.erase = bd_erase;
    g_cfg.read_size = 1;
    g_cfg.prog_size = 1;
    g_cfg.block_size = kBlock;
    g_cfg.block_count = kBlocks;
    g_cfg.cache_size = kCache;
    g_cfg.mapped = mapped ? g_disk : NULL;
    memset(&g_lfs, 0, sizeof g_lfs);
    g_lfs.cfg = &g_cfg;
    g_lfs.block_count = kBlocks;
    g_lfs.rcache.buffer = g_rbuf;
    lfs_cache_drop(&g_lfs, &g_lfs.rcache);
    g_reads = 0;
}

// A pcache holding bytes 64..79 of block 1 that differ from the disk (programmed, not flushed yet).
static lfs_cache_t pending(void) {
    lfs_cache_t p = {.block = 1, .off = 64, .size = kCache, .buffer = g_pbuf};
    memset(g_pbuf, 0xA5, sizeof g_pbuf);
    return p;
}
static void expected(uint8_t *out, lfs_off_t off, lfs_size_t n) {   // block 1 as littlefs must see it with pending()
    for (lfs_size_t i = 0; i < n; i++) {
        const lfs_off_t o = off + i;
        out[i] = o >= 64 && o < 80 ? 0xA5 : g_disk[1 * kBlock + o];
    }
}

static void test_pcache_wins(int mapped) {
    setup(mapped);
    lfs_cache_t p = pending();
    uint8_t got[48], want[48];
    expected(want, 56, sizeof want);
    CHECK(lfs_bd_read(&g_lfs, &p, &g_lfs.rcache, sizeof got, 1, 56, got, sizeof got) == 0);
    CHECK(memcmp(got, want, sizeof got) == 0);
    // the same pcache on another block changes nothing
    lfs_cache_t q = p;
    q.block = 2;
    CHECK(lfs_bd_read(&g_lfs, &q, &g_lfs.rcache, sizeof got, 1, 56, got, sizeof got) == 0);
    CHECK(memcmp(got, &g_disk[kBlock + 56], sizeof got) == 0);
    // CRC and compare see the pending bytes too
    uint32_t crc = 0xffffffff;
    CHECK(lfs_bd_crc(&g_lfs, &p, &g_lfs.rcache, sizeof want, 1, 56, sizeof want, &crc) == 0);
    CHECK(crc == k2_lfs_crc(0xffffffff, want, sizeof want));
    CHECK(lfs_bd_cmp(&g_lfs, &p, &g_lfs.rcache, sizeof want, 1, 56, want, sizeof want) == LFS_CMP_EQ);
    if (mapped) CHECK(g_reads == 0);   // a mapped volume never calls back
}

static void test_reads_match_the_disk(int mapped) {
    setup(mapped);
    uint8_t got[100];
    CHECK(lfs_bd_read(&g_lfs, NULL, &g_lfs.rcache, kBlock, 3, 150, got, sizeof got) == 0);
    CHECK(memcmp(got, &g_disk[3 * kBlock + 150], sizeof got) == 0);
    uint32_t crc = 0xffffffff;
    CHECK(lfs_bd_crc(&g_lfs, NULL, &g_lfs.rcache, kBlock, 3, 1, 255, &crc) == 0);
    CHECK(crc == k2_lfs_crc(0xffffffff, &g_disk[3 * kBlock + 1], 255));
    uint8_t other[100];
    memcpy(other, got, sizeof other);
    other[99] ^= 1;
    CHECK(lfs_bd_cmp(&g_lfs, NULL, &g_lfs.rcache, kBlock, 3, 150, got, sizeof got) == LFS_CMP_EQ);
    CHECK(lfs_bd_cmp(&g_lfs, NULL, &g_lfs.rcache, kBlock, 3, 150, other, sizeof other) != LFS_CMP_EQ);
    uint32_t tag;
    CHECK(lfs_bd_read4(&g_lfs, kBlock, 2, 13, &tag) == 0);    // unaligned
    CHECK(memcmp(&tag, &g_disk[2 * kBlock + 13], 4) == 0);
    CHECK(lfs_bd_read4(&g_lfs, kBlock, 2, 252, &tag) == 0);   // up to the last byte of the block
    CHECK(memcmp(&tag, &g_disk[2 * kBlock + 252], 4) == 0);
    if (mapped) CHECK(g_reads == 0);
}

static void test_bounds_stay_corrupt(int mapped) {
    setup(mapped);
    uint32_t tag, crc = 0xffffffff;
    uint8_t buf[8];
    CHECK(lfs_bd_read4(&g_lfs, kBlock, 2, kBlock - 3, &tag) == LFS_ERR_CORRUPT);   // past the end of the block
    CHECK(lfs_bd_read4(&g_lfs, kBlock, kBlocks, 0, &tag) == LFS_ERR_CORRUPT);       // past the last block
    CHECK(lfs_bd_read(&g_lfs, NULL, &g_lfs.rcache, kBlock, kBlocks, 0, buf, 1) == LFS_ERR_CORRUPT);
    CHECK(lfs_bd_crc(&g_lfs, NULL, &g_lfs.rcache, kBlock, 1, kBlock - 4, 8, &crc) == LFS_ERR_CORRUPT);
    CHECK(lfs_bd_crc(&g_lfs, NULL, &g_lfs.rcache, kBlock, kBlocks, 0, 8, &crc) == LFS_ERR_CORRUPT);
    CHECK(lfs_bd_cmp(&g_lfs, NULL, &g_lfs.rcache, kBlock, 1, kBlock - 4, buf, 8) == LFS_ERR_CORRUPT
          || lfs_bd_cmp(&g_lfs, NULL, &g_lfs.rcache, kBlock, 1, kBlock - 4, &g_disk[2 * kBlock - 4], 8) == LFS_ERR_CORRUPT);
    crc = 0x1234;
    CHECK(lfs_bd_crc(&g_lfs, NULL, &g_lfs.rcache, kBlock, 1, kBlock, 0, &crc) == 0 && crc == 0x1234);   // empty: no read
}

// The map is the flash itself: an erase shows at once, with no cache to drop (unmapped, littlefs drops its rcache first).
static void test_reread_after_erase_is_blank(int mapped) {
    setup(mapped);
    uint8_t got[64], ff[64];
    memset(ff, 0xFF, sizeof ff);
    CHECK(lfs_bd_read(&g_lfs, NULL, &g_lfs.rcache, kBlock, 2, 0, got, sizeof got) == 0);
    CHECK(memcmp(got, ff, sizeof got) != 0);
    CHECK(lfs_bd_erase(&g_lfs, 2) == 0);
    if (!mapped) lfs_cache_drop(&g_lfs, &g_lfs.rcache);
    CHECK(lfs_bd_read(&g_lfs, NULL, &g_lfs.rcache, kBlock, 2, 0, got, sizeof got) == 0);
    CHECK(memcmp(got, ff, sizeof got) == 0);
    uint32_t tag = 0;
    CHECK(lfs_bd_read4(&g_lfs, kBlock, 2, 17, &tag) == 0 && tag == 0xFFFFFFFFu);
}

// Before the superblock gives the size (block_count 0) the map is not used: the callback checks the block.
static void test_unknown_size_reads_through_the_callback(void) {
    setup(1);
    g_lfs.block_count = 0;
    uint8_t got[8];
    CHECK(lfs_bd_read(&g_lfs, NULL, &g_lfs.rcache, 8, 1, 0, got, sizeof got) == 0);
    CHECK(g_reads == 1);
    CHECK(memcmp(got, &g_disk[kBlock], sizeof got) == 0);
}

int main(void) {
    for (int m = 0; m < 2; m++) {
        test_pcache_wins(m);
        test_reads_match_the_disk(m);
        test_bounds_stay_corrupt(m);
        test_reread_after_erase_is_blank(m);
    }
    test_unknown_size_reads_through_the_callback();
    printf("test_lfs_map: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
