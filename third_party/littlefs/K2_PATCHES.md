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

## Why it is safe

- A pcache holds programmed bytes not yet on the flash; every path that passed a pcache still checks it first (`lfs_bd_read`), or
  takes the upstream loop (`lfs_bd_crc` / `lfs_bd_cmp` with a pcache).
- The rcache only ever mirrors the disk; the map is the disk, so a mapped read is never older than an rcache hit would be. The
  rcache buffer stays (scratch in `lfs_file_truncate`, inline file reads in `lfs_dir_getread` use the file cache).
- Bounds: the same `LFS_ERR_CORRUPT` answers as upstream (`lfs_dir_fetchmatch` stops on them).
