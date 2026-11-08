#ifndef AURORA_BLKDEV_H
#define AURORA_BLKDEV_H
#include "types.h"

/* 0.8d block-device layer: every disk driver (AHCI, NVMe, USB mass
 * storage) registers a blkdev; GPT partitions become blkdevs of their own.
 * Each appears as /dev/disk/<name> (root only) and is listed in
 * /dev/disks. Requests are synchronous and run under the BKL; drivers
 * poll for completion (spinning, never sleeping: callers such as PFS
 * expect the BKL to stay held, D-0.8-4). Sectors are 512 bytes. */

struct blkdev;
struct blk_ops {
    int (*read)(struct blkdev *d, uint64_t lba, uint32_t count, void *buf);
    int (*write)(struct blkdev *d, uint64_t lba, uint32_t count, const void *buf);
    int (*flush)(struct blkdev *d);
    /* 1.8 crash dumps: polled write usable with interrupts off and the
     * other CPUs halted; count 0 = flush. NULL = not supported. */
    int (*panic_write)(struct blkdev *d, uint64_t lba, uint32_t count, const void *buf);
    int (*eject)(struct blkdev *d); /* 1.7, optional: removable media */
};

#define BLK_RO 1u
#define BLK_REMOVABLE 2u
#define BLK_PARTITION 4u
#define BLK_GONE 8u      /* 1.7: unplugged; every request fails at once */
#define BLK_EJECTED 16u  /* 1.7: safely ejected; not mounted again until replugged */

struct blkdev {
    char name[16];
    char model[48];
    uint64_t sectors;
    uint32_t max_sectors; /* per request */
    uint32_t flags;
    const struct blk_ops *ops;
    void *priv;
    /* partitions */
    struct blkdev *parent;
    uint64_t start;
    uint8_t type_guid[16], part_guid[16];
    int part_index;
    /* statistics */
    uint64_t reads, writes, errors;
};

#define BLK_MAX 24

/* Registers a disk and its GPT partitions (if any). */
bool blkdev_register(struct blkdev *d);
int blkdev_count(void);
struct blkdev *blkdev_at(int i);
struct blkdev *blkdev_find(const char *name);
/* Any length; split into driver-sized requests. 0 or -1. */
int blk_read(struct blkdev *d, uint64_t lba, uint64_t count, void *buf);
int blk_write(struct blkdev *d, uint64_t lba, uint64_t count, const void *buf);
int blk_flush(struct blkdev *d);
/* Re-reads a disk's partition table (after the installer wrote one). */
int blkdev_rescan(struct blkdev *disk);
/* 1.7: the device was unplugged (its partitions go with it). */
void blkdev_gone(struct blkdev *disk);
/* 1.7: removable media glue (drivers/media_blk.c) */
void media_blk_attach(struct blkdev *disk);
void media_blk_gone(struct blkdev *disk);
int media_blk_eject(const char *mount_name);
int media_blk_mount(const char *devname);
struct pfs_blockdev;
/* 4 KiB-block view for PFS (one per device, static). */
struct pfs_blockdev *blkdev_pfs(struct blkdev *d);

#endif
