# K2 patches to littlefs v2.11.0

All behind `LFS_K2_MAPPED` (set in `include/k2/core/lfs_cfg.h`) or `LFS_K2_COUNT` (host builds only). To update upstream:
take the new lfs.c / lfs.h and re-apply each item below. Tests: `tests/test_lfs_map.c` (white box, includes lfs.c) and the
littlefs suites, which `make test` runs mapped and again with `K2_LFS_UNMAPPED=1`.

## Why

The K2's store is memory-mapped flash. Upstream reads every byte through `cfg->read` into the read cache and copies it out again,
and `lfs_bd_crc` / `lfs_bd_cmp` do that 8 bytes at a time: a metadata fetch of one 2 KB block cost ~256 read calls.

## lfs.h

1. `struct lfs_config`: new field `const uint8_t *mapped` (under `LFS_K2_MAPPED`): block b at `mapped + b*block_size`, or NULL to
   read through `read` as upstream.
2. `lfs_t`: host-only counters `k2_bd_reads, k2_map_bytes, k2_fetches` (under `LFS_K2_COUNT`).

## lfs.c

1. `lfs_k2_map` (new, static inline): the mapped address of a block, NULL with no map, a block past `lfs->block_count`, or the
   count still 0. `lfs_k2_count`: adds read bytes to `k2_lfs_read_bytes` (and `k2_map_bytes` on the host).
2. `lfs_bd_read`: after the bounds check and the pcache check (unchanged, pcache still wins), a mapped block copies straight from
   the map; the rcache is neither read nor filled. Counts `k2_bd_reads`.
3. `lfs_bd_cmp`, `lfs_bd_crc`: with a map, no pcache, size > 0 and the range inside the block, one `memcmp` / `lfs_crc` over the
   map. Anything else takes the upstream loop (same results and errors).
4. `lfs_bd_read4` (new, static inline): a 4-byte read with no pcache: one load from the map when in range, else `lfs_bd_read` with
   the caller's hint. Used for the tag read in `lfs_dir_getslice` and `lfs_dir_traverse`, and for the revision, tag and commit
   CRC reads in `lfs_dir_fetchmatch` (these sites passed pcache NULL and rcache `&lfs->rcache` upstream).
5. `lfs_dir_fetchmatch`: counts `k2_fetches` (host only).
6. Fetch cache (`LFS_K2_FETCH_CACHE` = slot count, 4): `lfs_t.k2_fc`, (block, off) pairs, 16-bit each, most recent first.
   - `lfs_dir_fetchmatch`: a commit that starts below the cached `off` of the block it scans was verified before: its tags are
     walked as upstream (so every answer comes from the flash) but its tag and data CRCs and the commit CRC compare are skipped,
     and its CRC is not folded into `lfs->seed`. A skipped commit that ends past `off` (the block changed behind the cache)
     rescans the block with no cache. After a block with valid commits, `(block, dir->off)` goes to the front of the cache.
   - Invalidation: `lfs_bd_flush` (every program) forgets a block's entry when it programs below its `off` (an append at
     `off` keeps it); `lfs_bd_erase` forgets the block; `lfs_init` (mount, format) forgets all; `lfs_k2_fc_erased` (new,
     public) for erases outside littlefs (`Fs::pre_erase_step`, `Fs::scrub_free_blocks`).
   - `lfs->seed` only seeds the allocator at mount, after mount's own fetches, which run with an empty cache: allocation
     matches upstream.
   - What it gives up: a bit flip in a verified commit between two fetches goes unseen until the next remount or write to
     that block.
   - Slots: 12 (`lfs_cfg.h`). A walk fetches every metadata pair in turn, so fewer slots than pairs evict each pair before
     the next walk (4 slots, 7 pairs: no hit, 5964 B of CRC a walk; 12: all hits, 70 B). Each slot is 4 B of `lfs_t`.
7. `lfs_k2_spares` (new, public, lfs.h/lfs.c after `lfs_fs_traverse`): the `lfs_fs_traverse` loop over the metadata pairs,
   calling `cb` with `dir.pair[1]` after each fetch: the half the fetch ranked second, which nothing reads and the pair's next
   compaction (`lfs_dir_relocatingcommit` erases `dir->pair[1]`) erases first. `Fs::pre_erase_step` erases these at idle and the
   compaction's own erase is skipped by the Fs's blank marks. Only the block device sees a difference; the format is unchanged.

8. `LFS_K2_SLIM` (lfs_cfg.h): compiles out paths no K2 caller reaches: user attributes, `LFS_O_EXCL`, `LFS_SEEK_CUR` / `LFS_SEEK_END`,
   the in-cache seek shortcut, the zero fill of a write past the end, the copy of the old tail after an overwrite in the middle of
   a file, and the flushes between reads and writes on one handle.
   **Rule for callers**: a write handle is `LFS_O_WRONLY` with `LFS_O_TRUNC` or `LFS_O_APPEND` and never seeks; a read handle is
   `LFS_O_RDONLY` and seeks with `LFS_SEEK_SET`. An overwrite inside a file would lose the rest of it. All of `src/core/fs.cpp` keeps to this.

## Why it is safe

- A stale half erased at idle: a fetch ranks a pair's blocks by revision (`lfs_dir_fetchmatch`), reads the newer one and falls
  to the other only when the newer has no valid commit. An erased half reads revision 0xFFFFFFFF with no tags and no CRC: a
  fetch that ranks it first finds no commit and moves on (a new pair's second block is that state anyway). A cut inside its erase leaves a torn block of the same
  kind. The newer half holds every live entry, since a compaction copies them all and commits before the old half matters.
  `tests/test_fs.cpp` `test_pre_erase_spares_power_cut` cuts at every program and erase of the idle pass and of the writes
  after it (compactions on a skipped erase), mapped and unmapped.

- A pcache holds programmed bytes not yet on the flash; every path that passed a pcache still checks it first (`lfs_bd_read`), or
  takes the upstream loop (`lfs_bd_crc` / `lfs_bd_cmp` with a pcache).
- The rcache only ever mirrors the disk; the map is the disk, so a mapped read is never older than an rcache hit would be. The
  rcache buffer stays (scratch in `lfs_file_truncate`, inline file reads in `lfs_dir_getread` use the file cache).
- Bounds: the same `LFS_ERR_CORRUPT` answers as upstream (`lfs_dir_fetchmatch` stops on them).
- Fetch cache: NOR flash only clears bits on a program, and every program and erase of the volume goes through
  `lfs_bd_flush` / `lfs_bd_erase` or calls `lfs_k2_fc_erased`, so the bytes of a verified commit are the ones that passed
  its CRC. tests/test_lfs_map.c fails if any of the four invalidations or the rescan is taken out.
