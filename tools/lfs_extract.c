// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tool: list and extract the littlefs volume of an old K2 backup's flash.bin (firmware up to 1.0.3: volume at
// 0x080B3000, 90 blocks of 2 KB, grown blocks 90+ at 0x080E4000; block count from the superblock). Read-only.
//   host-build/lfs_extract <flash.bin> [out dir]   prints "F <path> <size>" / "D <path>"; writes files as dir_name
// tools/charger_import.py --journal reads the charger-test journal (/jr) it extracts.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lfs.h"
static unsigned char *img; static long img_n;   // the whole flash image from 0x08000000
#define BASE 0x08000000u
static unsigned addr_of(lfs_block_t b) {
  if (b < 90) return 0x080B3000u + b * 2048u;
  if (b < 145) return 0x080E4000u + (b - 90) * 2048u;
  return 0;
}
static int rd(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, void *buf, lfs_size_t n) {
  unsigned a = addr_of(b); if (!a || (long)(a - BASE + off + n) > img_n) return LFS_ERR_IO;
  memcpy(buf, img + (a - BASE) + off, n); return 0;
}
static int pr(const struct lfs_config *c, lfs_block_t b, lfs_off_t o, const void *buf, lfs_size_t n) { return LFS_ERR_IO; }
static int er(const struct lfs_config *c, lfs_block_t b) { return LFS_ERR_IO; }
static int sy(const struct lfs_config *c) { return 0; }
static void dump(lfs_t *l, const char *dir, const char *out) {
  lfs_dir_t d; struct lfs_info in;
  if (lfs_dir_open(l, &d, dir)) { printf("no dir %s\n", dir); return; }
  while (lfs_dir_read(l, &d, &in) > 0) {
    if (!strcmp(in.name, ".") || !strcmp(in.name, "..")) continue;
    char p[512]; snprintf(p, sizeof p, "%s%s%s", dir, strcmp(dir, "/") ? "/" : "", in.name);
    if (in.type == LFS_TYPE_DIR) { printf("D %s\n", p); dump(l, p, out); continue; }
    printf("F %s %u\n", p, (unsigned)in.size);
    if (out) {
      lfs_file_t f; static unsigned char buf[65536];
      if (lfs_file_open(l, &f, p, LFS_O_RDONLY)) continue;
      int n = lfs_file_read(l, &f, buf, sizeof buf); lfs_file_close(l, &f);
      if (n < 0) { fprintf(stderr, "%s: read error %d\n", p, n); continue; }
      char q[1024]; snprintf(q, sizeof q, "%s/%s", out, p + 1);
      for (char *s = q + strlen(out) + 1; *s; s++) if (*s == '/') *s = '_';
      FILE *o = fopen(q, "wb"); if (!o) { perror(q); continue; } fwrite(buf, 1, n, o); fclose(o);
    }
  }
  lfs_dir_close(l, &d);
}
int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: lfs_extract <flash.bin> [out dir]\n"); return 2; }
  FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 2; }
  fseek(f, 0, SEEK_END); img_n = ftell(f); fseek(f, 0, SEEK_SET);
  img = malloc(img_n); if (!img || fread(img, 1, img_n, f) != (size_t)img_n) return 2; fclose(f);
  static unsigned char rc[256], pc[256], la[16];
  struct lfs_config c = {0};
  c.read = rd; c.prog = pr; c.erase = er; c.sync = sy;
  c.read_size = 2; c.prog_size = 2; c.block_size = 2048; c.block_cycles = 500;
  c.block_count = 0;   // from the superblock
  c.cache_size = 256; c.lookahead_size = 16; c.read_buffer = rc; c.prog_buffer = pc; c.lookahead_buffer = la;
  lfs_t l; int e = lfs_mount(&l, &c);
  if (e) { fprintf(stderr, "no littlefs volume (%d)\n", e); return 1; }
  dump(&l, "/", argc > 2 ? argv[2] : NULL);
  return 0;
}
