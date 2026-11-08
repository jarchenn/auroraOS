#ifndef AURORA_FAT32_H
#define AURORA_FAT32_H
#include "types.h"

/* FAT32 with write support (0.8f): format a volume, create directories,
 * write and read files with long (VFAT) names. Used by the installer to
 * build the EFI system partition. Portable (no hardware access):
 * compiled into the host tests and into user programs. Sectors are 512
 * bytes; one cluster = `spc` sectors. Not a general filesystem driver:
 * no rename, no timestamps beyond a fixed date (D-0.8-6). 1.0e adds what
 * the upgrade path needs: delete, directory listing, an atomic replace
 * (new data under a temporary name, then one directory-sector write
 * switches the entry) and reclaiming clusters that no entry references
 * (D-1.0-51). */

enum {
    FAT_OK = 0,
    FAT_E_IO = -1,
    FAT_E_NOFS = -2,     /* not a FAT32 volume */
    FAT_E_FULL = -3,
    FAT_E_NOENT = -4,
    FAT_E_EXIST = -5,    /* a file where a directory is wanted, or vice versa */
    FAT_E_NAME = -6,
    FAT_E_SMALL = -7,    /* volume too small for FAT32 */
    FAT_E_TOOBIG = -8,   /* read buffer too small */
};

struct fat_dev {
    void *ctx;
    uint64_t sectors;
    int (*read)(void *ctx, uint64_t lba, uint32_t count, void *buf);
    int (*write)(void *ctx, uint64_t lba, uint32_t count, const void *buf);
    int (*flush)(void *ctx); /* optional write barrier (1.0e); NULL = none */
};

struct fat32 {
    struct fat_dev dev;
    uint32_t spc;          /* sectors per cluster */
    uint32_t reserved, nfats, fat_sectors;
    uint32_t root_cluster;
    uint32_t data_start;   /* first sector of cluster 2 */
    uint32_t clusters;     /* number of data clusters */
    uint32_t next_free, free_count;
    uint32_t fsinfo_sec, fsinfo_backup; /* from the BPB, checked; 0 = none */
    /* one-sector FAT cache */
    uint32_t cache_sec;
    bool cache_valid, cache_dirty;
    uint8_t cache[512];
};

/* hidden_sectors: the partition's first LBA on the disk (BPB field). */
int fat32_format(struct fat_dev *d, const char *label, uint32_t volume_id, uint32_t hidden_sectors);
int fat32_mount(struct fat32 *fs, const struct fat_dev *d);
/* Creates every missing component of `path` ("/EFI/BOOT"). */
int fat32_mkdir_p(struct fat32 *fs, const char *path);
/* Creates or replaces a file. Parent directories must exist. */
int fat32_write_file(struct fat32 *fs, const char *path, const void *data, uint32_t len);
int fat32_read_file(struct fat32 *fs, const char *path, void *buf, uint32_t cap, uint32_t *len);
/* Writes back the FAT cache and FSInfo. */
int fat32_sync(struct fat32 *fs);

/* ---- 1.0e: upgrade support ---- */
/* fat32_sync, then the device's flush (a write barrier). */
int fat32_barrier(struct fat32 *fs);
/* Size and first cluster of an entry; FAT_E_NOENT if missing. */
int fat32_stat(struct fat32 *fs, const char *path, uint32_t *size, uint32_t *cluster, bool *is_dir);
/* Deletes a file (not a directory). The short entry is marked deleted
 * first (one sector write), then its long-name slots; with free_data the
 * cluster chain is released afterwards. */
int fat32_remove(struct fat32 *fs, const char *path, bool free_data);
/* Calls cb for every file and directory in `dir` (not "." / ".."). A
 * non-zero return from cb stops the walk and is returned. */
typedef int (*fat32_list_fn)(void *arg, const char *name, bool is_dir, uint32_t size);
int fat32_list(struct fat32 *fs, const char *dir, fat32_list_fn cb, void *arg);
/* Crash-safe create-or-replace. When `path` exists: the data goes to
 * "<path>.new", barrier, the old entry is switched to the new chain in one
 * sector write, barrier, then "<path>.new" is dropped and the old chain
 * freed. A power cut leaves `path` holding either the complete old or the
 * complete new content. A stale "<path>.new" from an interrupted call is
 * removed first, without freeing clusters it shares with `path`. */
int fat32_replace_file(struct fat32 *fs, const char *path, const void *data, uint32_t len);
/* Frees every allocated cluster that no directory entry reaches (left by
 * an interrupted write). `map` is scratch of at least fat32_map_bytes()
 * bytes. *freed (optional) receives the count. */
uint32_t fat32_map_bytes(const struct fat32 *fs);
int fat32_reclaim(struct fat32 *fs, uint8_t *map, uint32_t mapbytes, uint32_t *freed);

#endif
