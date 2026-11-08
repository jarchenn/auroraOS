#ifndef AURORA_FAT32_H
#define AURORA_FAT32_H
#include "types.h"

/* FAT32 with write support (0.8f): format a volume, create directories,
 * write and read files with long (VFAT) names. Used by the installer to
 * build the EFI system partition. Portable (no hardware access):
 * compiled into the host tests and into user programs. Sectors are 512
 * bytes; one cluster = `spc` sectors. Not a general filesystem driver:
 * no delete, no rename, no timestamps beyond a fixed date (D-0.8-6). */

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

#endif
