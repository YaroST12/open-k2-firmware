// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host helper of tools/fs_carry.py: reads (or, for tests, writes) the littlefs volume of an older layout inside a 1 MB
// flash image (offset 0 = 0x08000000). Old layout: block i < 90 at 0x080B3000 + 2 KB * i, block 90 + i at 0x080E4000 +
// 2 KB * i; the size comes from the superblock. The littlefs settings are the firmware's (src/core/fs.cpp).
//   lfs_dump dump  <image> <outdir>             prints "F <size> <path>" / "D <path>" per entry, files written into outdir
//   lfs_dump mkimg <image> <blocks> <src> <path> [<src> <path>...]   formats the old volume in a blank image, adds files
// Exit 0 ok, 2 no volume mounts, 1 other errors.
#include "lfs.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

enum { kImage = 0x100000, kBlock = 2048, kBase = 0xB3000, kBaseBlocks = 90, kRun = 0xE4000, kMaxBlocks = 145, kCache = 256 };

static unsigned char g_img[kImage];
static unsigned char g_rc[kCache], g_pc[kCache], g_fc[kCache], g_look[16];

static long addr_of(lfs_block_t b) {
    if (b < kBaseBlocks) return kBase + (long)b * kBlock;
    if (b < kMaxBlocks) return kRun + (long)(b - kBaseBlocks) * kBlock;
    return -1;
}
static int rd(const struct lfs_config* c, lfs_block_t b, lfs_off_t o, void* buf, lfs_size_t n) {
    (void)c;
    const long a = addr_of(b);
    if (a < 0) return LFS_ERR_IO;
    memcpy(buf, g_img + a + o, n);
    return 0;
}
static int pr(const struct lfs_config* c, lfs_block_t b, lfs_off_t o, const void* buf, lfs_size_t n) {
    (void)c;
    const long a = addr_of(b);
    if (a < 0) return LFS_ERR_IO;
    for (lfs_size_t i = 0; i < n; i++) g_img[a + o + i] &= ((const unsigned char*)buf)[i];   // NOR: bits only clear
    return 0;
}
static int er(const struct lfs_config* c, lfs_block_t b) {
    (void)c;
    const long a = addr_of(b);
    if (a < 0) return LFS_ERR_IO;
    memset(g_img + a, 0xFF, kBlock);
    return 0;
}
static int sy(const struct lfs_config* c) { (void)c; return 0; }

static struct lfs_config g_cfg = {
    .read = rd, .prog = pr, .erase = er, .sync = sy,
    .read_size = 2, .prog_size = 2, .block_size = kBlock, .block_count = 0, .block_cycles = 500,
    .cache_size = kCache, .lookahead_size = 16, .read_buffer = g_rc, .prog_buffer = g_pc, .lookahead_buffer = g_look,
    .inline_max = kCache,
};
static lfs_t g_lfs;

static int load(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) { perror(path); return 1; }
    const size_t n = fread(g_img, 1, kImage, f);
    fclose(f);
    if (n != kImage) { fprintf(stderr, "%s: %zu bytes, want %d\n", path, n, kImage); return 1; }
    return 0;
}

static int dump_dir(const char* dir, const char* out) {
    lfs_dir_t d;
    if (lfs_dir_open(&g_lfs, &d, dir) < 0) return 1;
    struct lfs_info i;
    int rc = 0;
    while (rc == 0 && lfs_dir_read(&g_lfs, &d, &i) > 0) {
        if (!strcmp(i.name, ".") || !strcmp(i.name, "..")) continue;
        char p[256], host[1024];
        snprintf(p, sizeof p, "%s/%s", strcmp(dir, "/") ? dir : "", i.name);
        snprintf(host, sizeof host, "%s%s", out, p);
        if (i.type == LFS_TYPE_DIR) {
            printf("D %s\n", p);
            if (mkdir(host, 0755) != 0 && errno != EEXIST) { perror(host); rc = 1; break; }
            rc = dump_dir(p, out);
            continue;
        }
        lfs_file_t f;
        struct lfs_file_config fc = {.buffer = g_fc};
        if (lfs_file_opencfg(&g_lfs, &f, p, LFS_O_RDONLY, &fc) < 0) { fprintf(stderr, "open %s failed\n", p); rc = 1; break; }
        unsigned char* buf = malloc(i.size ? i.size : 1);
        const lfs_ssize_t got = lfs_file_read(&g_lfs, &f, buf, i.size);
        lfs_file_close(&g_lfs, &f);
        FILE* o = got == (lfs_ssize_t)i.size ? fopen(host, "wb") : NULL;
        if (!o || fwrite(buf, 1, i.size, o) != i.size) { fprintf(stderr, "read/write %s failed\n", p); rc = 1; }
        if (o) fclose(o);
        free(buf);
        if (rc == 0) printf("F %u %s\n", (unsigned)i.size, p);
    }
    lfs_dir_close(&g_lfs, &d);
    return rc;
}

static int do_dump(const char* img, const char* out) {
    if (load(img)) return 1;
    if (lfs_mount(&g_lfs, &g_cfg) < 0) { fprintf(stderr, "no old volume at 0x080B3000\n"); return 2; }
    const unsigned n = (unsigned)g_lfs.block_count;
    if (n != 90 && n != 111 && n != 129 && n != 145) {
        fprintf(stderr, "old volume says %u blocks: not an older layout\n", n);
        return 2;
    }
    printf("B %u\n", n);
    const int rc = dump_dir("/", out);
    lfs_unmount(&g_lfs);
    return rc;
}

static int do_mkimg(int argc, char** argv) {
    memset(g_img, 0xFF, kImage);
    g_cfg.block_count = (lfs_size_t)atoi(argv[3]);
    if (g_cfg.block_count < 2 || g_cfg.block_count > kMaxBlocks) return 1;
    if (lfs_format(&g_lfs, &g_cfg) < 0 || lfs_mount(&g_lfs, &g_cfg) < 0) return 1;
    for (int k = 4; k + 1 < argc; k += 2) {
        char p[256];
        snprintf(p, sizeof p, "%s", argv[k + 1]);
        for (char* s = p + 1; (s = strchr(s, '/')) != NULL; s++) {   // parent directories
            *s = 0;
            lfs_mkdir(&g_lfs, p);
            *s = '/';
        }
        FILE* in = fopen(argv[k], "rb");
        if (!in) { perror(argv[k]); return 1; }
        static unsigned char buf[65536];
        const size_t n = fread(buf, 1, sizeof buf, in);
        fclose(in);
        lfs_file_t f;
        struct lfs_file_config fc = {.buffer = g_fc};
        if (lfs_file_opencfg(&g_lfs, &f, p, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fc) < 0) return 1;
        if (lfs_file_write(&g_lfs, &f, buf, n) != (lfs_ssize_t)n || lfs_file_close(&g_lfs, &f) < 0) return 1;
    }
    lfs_unmount(&g_lfs);
    FILE* o = fopen(argv[2], "wb");
    if (!o || fwrite(g_img, 1, kImage, o) != kImage) return 1;
    fclose(o);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 4 && !strcmp(argv[1], "dump")) return do_dump(argv[2], argv[3]);
    if (argc >= 4 && !strcmp(argv[1], "mkimg")) return do_mkimg(argc, argv);
    fprintf(stderr, "usage: lfs_dump dump <image> <outdir> | mkimg <image> <blocks> [<src> <path>]...\n");
    return 1;
}
