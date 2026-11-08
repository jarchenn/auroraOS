#ifndef AURORA_EXFAT_H
#define AURORA_EXFAT_H
#include "types.h"
#include "fs/fat32.h" /* struct fat_dev, FAT_E_*, struct fat32_dirent */

/* 1.7: exFAT read-write for removable media (D-1.7-1), after Microsoft's
 * exFAT file system specification. Portable; host-tested and fuzzed.
 * Supported: 512-byte sectors, clusters up to 32 MiB, FAT chains and
 * contiguous ("NoFatChain") files and directories, the allocation bitmap,
 * the up-case table (case-insensitive lookup), volume label, timestamps.
 * Files written by Aurora use FAT chains. Not supported: other sector
 * sizes, TexFAT (two FATs), vendor extensions (ignored), file names that
 * are not representable in UTF-8 (shown with '?'). Everything read from
 * the volume is untrusted; a damaged structure gives FAT_E_CORRUPT or
 * FAT_E_IO, never a crash. Errors are the FAT_E_* codes of fat32.h. */

struct exfat {
    struct fat_dev dev;
    uint32_t spc_shift;     /* sectors per cluster = 1 << spc_shift */
    uint32_t fat_off, fat_len, heap_off, clusters, root;
    uint32_t volume_serial;
    uint32_t bitmap_cluster;
    uint64_t bitmap_bytes;
    uint8_t *bitmap;        /* whole allocation bitmap, cached */
    uint8_t *bitmap_dirty;  /* one bit per bitmap sector */
    uint16_t *upcase;       /* 65536 entries */
    uint32_t next_free, used;
    /* one-sector FAT cache */
    uint32_t cache_sec;
    bool cache_valid, cache_dirty;
    uint8_t cache[512];
    char label[16 * 3 + 1]; /* UTF-8 */
    int64_t now;            /* seconds since 1970 for new timestamps */
};

int exfat_mount(struct exfat *fs, const struct fat_dev *d);
void exfat_unmount(struct exfat *fs); /* frees memory; call exfat_sync first */
int exfat_sync(struct exfat *fs);     /* bitmap, FAT cache, then the device flush */
/* Formats the whole device (for tests and tools): 4 KiB clusters up to
 * 256 MiB, 32 KiB above; label in ASCII. */
int exfat_format(struct fat_dev *d, const char *label, uint32_t serial);

int exfat_list(struct exfat *fs, const char *dir, fat32_list_ex_fn cb, void *arg);
int exfat_stat(struct exfat *fs, const char *path, struct fat32_dirent *out);
int exfat_read_file(struct exfat *fs, const char *path, void *buf, uint32_t cap, uint32_t *len);
int exfat_write_file(struct exfat *fs, const char *path, const void *data, uint32_t len);
int exfat_mkdir(struct exfat *fs, const char *path);
int exfat_remove(struct exfat *fs, const char *path); /* a file, or an empty directory */
int exfat_rename(struct exfat *fs, const char *from, const char *to);

/* Helpers shared with the tests. */
uint16_t exfat_name_hash(const struct exfat *fs, const uint16_t *name, int n);
uint32_t exfat_boot_checksum(const uint8_t *sectors, uint32_t bytes_per_sector);

#endif
