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


// ---- the fetch cache, on a real volume ----
enum { kVolBlock = 512, kVolBlocks = 16 };
static uint8_t g_vol[kVolBlocks * kVolBlock];
static int vol_read(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, void *buf, lfs_size_t n) {
    (void)c; memcpy(buf, &g_vol[b * kVolBlock + off], n); return 0;
}
static int vol_prog(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, const void *buf, lfs_size_t n) {
    (void)c;
    for (lfs_size_t i = 0; i < n; i++) g_vol[b * kVolBlock + off + i] &= ((const uint8_t *)buf)[i];
    return 0;
}
static int vol_erase(const struct lfs_config *c, lfs_block_t b) { (void)c; memset(&g_vol[b * kVolBlock], 0xFF, kVolBlock); return 0; }
static int vol_sync(const struct lfs_config *c) { (void)c; return 0; }

static struct lfs_config g_vcfg;
static lfs_t g_v;
static uint8_t g_vr[64], g_vp[64], g_vl[8], g_fbuf[64];

static int vol_setup(int mapped) {
    g_mode = mapped ? "mapped" : "unmapped";
    memset(&g_vcfg, 0, sizeof g_vcfg);
    g_vcfg.read = vol_read; g_vcfg.prog = vol_prog; g_vcfg.erase = vol_erase; g_vcfg.sync = vol_sync;
    g_vcfg.read_size = 1; g_vcfg.prog_size = 2; g_vcfg.block_size = kVolBlock; g_vcfg.block_count = kVolBlocks;
    g_vcfg.block_cycles = 500; g_vcfg.cache_size = 64; g_vcfg.lookahead_size = 8;
    g_vcfg.read_buffer = g_vr; g_vcfg.prog_buffer = g_vp; g_vcfg.lookahead_buffer = g_vl;
    g_vcfg.mapped = mapped ? g_vol : NULL;
    return lfs_mount(&g_v, &g_vcfg);
}
static void vol_mount(int mapped) { CHECK(vol_setup(mapped) == 0); }

static void vol_fresh(int mapped) {
    memset(g_vol, 0xFF, sizeof g_vol);
    vol_setup(mapped);   // fails on a blank volume: it only sets up the config
    lfs_unmount(&g_v);
    CHECK(lfs_format(&g_v, &g_vcfg) == 0);
    CHECK(lfs_mount(&g_v, &g_vcfg) == 0);
}

static void put_file(const char *path, int n) {
    lfs_file_t f;
    const struct lfs_file_config fc = {.buffer = g_fbuf};
    char data[40];
    memset(data, 'a' + n % 26, sizeof data);
    CHECK(lfs_file_opencfg(&g_v, &f, path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fc) == 0);
    CHECK(lfs_file_write(&g_v, &f, data, (lfs_size_t)(n % 40)) == n % 40);
    CHECK(lfs_file_close(&g_v, &f) == 0);
}

// An even offset inside /b's inline data (9 x 'j') in block b: bytes covered by a commit's CRC but by no tag.
static lfs_off_t b_data(lfs_block_t b) {
    for (lfs_off_t o = 0; o + 9 <= kVolBlock; o++)
        if (memcmp(&g_vol[b * kVolBlock + o], "jjjjjjjjj", 9) == 0) return (o + 2) & ~1u;
    CHECK(!"no /b data");
    return 0;
}

static void forget_all(void) { memset(g_v.k2_fc, 0, sizeof g_v.k2_fc); }

static int same_dir(const lfs_mdir_t *a, const lfs_mdir_t *b) {
    return a->pair[0] == b->pair[0] && a->pair[1] == b->pair[1] && a->rev == b->rev && a->off == b->off && a->etag == b->etag
           && a->count == b->count && a->erased == b->erased && a->split == b->split && a->tail[0] == b->tail[0] && a->tail[1] == b->tail[1];
}

// fetch the root with whatever the cache holds, then again with an empty cache: both must agree
static lfs_mdir_t fetch_both(int *rc) {
    lfs_mdir_t cached, ref;
    const int r1 = lfs_dir_fetch(&g_v, &cached, g_v.root);
    forget_all();
    const int r2 = lfs_dir_fetch(&g_v, &ref, g_v.root);
    CHECK(r1 == r2);
    CHECK(r1 != 0 || same_dir(&cached, &ref));
    *rc = r1;
    return cached;
}

// A second fetch of an unchanged block is a hit: the same directory, no CRC over its commits.
static void test_fc_hit_matches(int mapped) {
    vol_fresh(mapped);
    for (int i = 0; i < 6; i++) { char p[8]; snprintf(p, sizeof p, "/f%d", i); put_file(p, i + 3); }
    lfs_mdir_t a, b;
    forget_all();
    CHECK(lfs_dir_fetch(&g_v, &a, g_v.root) == 0);
    const uint32_t h0 = g_v.k2_fc_hits, c0 = k2_lfs_crc_bytes;
    CHECK(lfs_dir_fetch(&g_v, &b, g_v.root) == 0);
    CHECK(g_v.k2_fc_hits == h0 + 1);
    CHECK(same_dir(&a, &b));
    CHECK(k2_lfs_crc_bytes - c0 < 16);   // only the erased-state check after the last commit
    // an append (a new commit) keeps the verified part: the next fetch is a hit and sees the new file
    put_file("/g", 5);
    const uint32_t h1 = g_v.k2_fc_hits;
    int rc;
    lfs_mdir_t c = fetch_both(&rc);
    CHECK(rc == 0 && g_v.k2_fc_hits == h1 + 1 && c.count == b.count + 1);
    lfs_unmount(&g_v);
}

// Bits cleared below the verified end through littlefs's own program: the commit's CRC is checked again and it is refused.
static void test_fc_program_below_forgets(int mapped) {
    vol_fresh(mapped);
    put_file("/a", 7);
    put_file("/b", 9);
    lfs_mdir_t before;
    CHECK(lfs_dir_fetch(&g_v, &before, g_v.root) == 0);
    const lfs_off_t at = b_data(before.pair[0]);   // inside the last commit's data
    const uint8_t zero[2] = {0, 0};
    lfs_cache_drop(&g_v, &g_v.pcache);
    CHECK(lfs_bd_prog(&g_v, &g_v.pcache, &g_v.rcache, false, before.pair[0], at, zero, 2) == 0);
    CHECK(lfs_bd_flush(&g_v, &g_v.pcache, &g_v.rcache, false) == 0);
    int rc;
    lfs_mdir_t after = fetch_both(&rc);
    CHECK(rc != 0 || after.off < before.off);   // the damaged commit no longer counts
}

// An erase forgets the block even when what is programmed after it comes from elsewhere (here: the old bytes, one bit off).
static void test_fc_erase_forgets(int mapped) {
    vol_fresh(mapped);
    put_file("/a", 7);
    put_file("/b", 9);
    lfs_mdir_t before;
    CHECK(lfs_dir_fetch(&g_v, &before, g_v.root) == 0);
    uint8_t copy[kVolBlock];
    memcpy(copy, &g_vol[before.pair[0] * kVolBlock], kVolBlock);
    copy[b_data(before.pair[0])] ^= 0x10;
    CHECK(lfs_bd_erase(&g_v, before.pair[0]) == 0);
    CHECK(vol_prog(&g_vcfg, before.pair[0], 0, copy, kVolBlock) == 0);   // behind littlefs's caches
    int rc;
    lfs_mdir_t after = fetch_both(&rc);
    CHECK(rc != 0 || after.off < before.off);
    // the same through the Fs hook for erases outside littlefs
    vol_fresh(mapped);
    put_file("/a", 7);
    put_file("/b", 9);
    CHECK(lfs_dir_fetch(&g_v, &before, g_v.root) == 0);
    memcpy(copy, &g_vol[before.pair[0] * kVolBlock], kVolBlock);
    copy[b_data(before.pair[0])] ^= 0x10;
    vol_erase(&g_vcfg, before.pair[0]);
    lfs_k2_fc_erased(&g_v, before.pair[0]);
    vol_prog(&g_vcfg, before.pair[0], 0, copy, kVolBlock);
    after = fetch_both(&rc);
    CHECK(rc != 0 || after.off < before.off);
}

// A remount forgets everything: a commit damaged while unmounted is refused.
static void test_fc_mount_forgets(int mapped) {
    vol_fresh(mapped);
    put_file("/a", 7);
    put_file("/b", 9);
    lfs_mdir_t before;
    CHECK(lfs_dir_fetch(&g_v, &before, g_v.root) == 0);
    struct lfs_info info;
    CHECK(lfs_stat(&g_v, "/b", &info) == 0 && info.size == 9);
    lfs_unmount(&g_v);
    g_vol[before.pair[0] * kVolBlock + b_data(before.pair[0])] ^= 0x10;   // the last commit's CRC fails
    vol_mount(mapped);
    CHECK(lfs_stat(&g_v, "/b", &info) == 0 && info.size == 0);   // the last commit (the data of /b) is gone
    int rc;
    lfs_mdir_t after = fetch_both(&rc);
    CHECK(rc == 0 && after.off < before.off);
    lfs_unmount(&g_v);
}

// A cached end that falls inside a commit (the block changed behind the cache): the block is scanned again from scratch.
static void test_fc_misplaced_end_rescans(int mapped) {
    vol_fresh(mapped);
    for (int i = 0; i < 4; i++) { char p[8]; snprintf(p, sizeof p, "/f%d", i); put_file(p, i + 2); }
    lfs_mdir_t ref, got;
    forget_all();
    CHECK(lfs_dir_fetch(&g_v, &ref, g_v.root) == 0);
    for (lfs_off_t end = 5; end < ref.off; end += 7) {
        forget_all();
        g_v.k2_fc[0].block = (uint16_t)ref.pair[0];
        g_v.k2_fc[0].off = (uint16_t)end;
        CHECK(lfs_dir_fetch(&g_v, &got, g_v.root) == 0);
        CHECK(same_dir(&got, &ref));
        if (!same_dir(&got, &ref)) printf("  end %u: off %u/%u etag %x/%x count %u/%u rev %u/%u pair %u/%u erased %d/%d\n", (unsigned)end, (unsigned)got.off, (unsigned)ref.off, (unsigned)got.etag, (unsigned)ref.etag, got.count, ref.count, (unsigned)got.rev, (unsigned)ref.rev, (unsigned)got.pair[0], (unsigned)ref.pair[0], got.erased, ref.erased);
    }
    CHECK(g_v.k2_fc_rescans > 0);
    lfs_unmount(&g_v);
}

int main(void) {
    for (int m = 0; m < 2; m++) {
        test_pcache_wins(m);
        test_reads_match_the_disk(m);
        test_bounds_stay_corrupt(m);
        test_reread_after_erase_is_blank(m);
    }
    test_unknown_size_reads_through_the_callback();
    for (int m = 0; m < 2; m++) {
        test_fc_hit_matches(m);
        test_fc_program_below_forgets(m);
        test_fc_erase_forgets(m);
        test_fc_mount_forgets(m);
        test_fc_misplaced_end_rescans(m);
    }
    printf("test_lfs_map: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
