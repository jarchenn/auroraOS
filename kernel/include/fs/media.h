#ifndef AURORA_MEDIA_H
#define AURORA_MEDIA_H
#include "types.h"
#include "fs/fat32.h"

/* 1.7: lazily loaded mounts in the VFS (fs/media.c, portable):
 *   /media/<name>      removable media (FAT32, exFAT read-write; ext2
 *                      read-only), see D-1.7-1/2
 *   /snapshots/<name>  read-only views of PFS snapshots (D-1.7-4)
 * The tree (names, sizes, times) is read at mount time; file contents are
 * read on open and released on the last close. Writes to media go to the
 * stick when the file is closed (or written whole), each one durable
 * before the call returns. When the device disappears, its mount leaves
 * the namespace at once; handles still open get EIO, and the nodes are
 * freed with the last close. All of this runs under the BKL. */

#define VMOUNT_MAX 8
#define MEDIA_MAX_FILE (16u * 1024u * 1024u) /* largest file the VFS handles on media */
#define MEDIA_MAX_NODES 4096u                /* per mount; more entries are skipped */

struct vmount_info {
    char name[64];       /* /media/<name> or /snapshots/<name> */
    char dev[16];        /* block device ("usb0p1"), empty for snapshots */
    char type[8];        /* fat32, exfat, ext2, pfs-snap */
    char label[64];
    bool readonly, snapshot;
    uint32_t files, dirs, skipped;
};

void vmount_reset(void); /* vfs_init */
/* Probes `dev` and mounts it at /media/<label or devname>. owner is an
 * opaque cookie (the blkdev) for vmount_media_gone. */
int vmount_media(const struct fat_dev *dev, void *owner, const char *devname, char *name_out, size_t cap);
/* Safe eject: refuses (VFS_EBUSY) while a file on it is open; otherwise
 * writes everything back, syncs and unmounts. *owner_out names the device. */
int vmount_media_eject(const char *name, void **owner_out);
/* The device vanished (hot-unplug): every mount of `owner` goes away. */
void vmount_media_gone(void *owner);
bool vmount_owner_mounted(const void *owner);
int vmount_info(uint32_t index, struct vmount_info *out); /* VFS_ENOENT past the end */
/* Name of the mount `owner` has (the first), or NULL. */
const char *vmount_name_of(const void *owner);

struct pfs;
int vmount_snapshot(struct pfs *fs, const char *name);
int vmount_snapshot_unmount(const char *name);
bool vmount_snapshot_mounted(const char *name);

#endif
