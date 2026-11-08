#ifndef AURORA_MEDIAFS_H
#define AURORA_MEDIAFS_H
#include "types.h"
#include "fs/fat32.h"
#include "fs/exfat.h"
#include "fs/ext2.h"

/* 1.7: one interface over the removable-media filesystems (FAT32 and
 * exFAT read-write, ext2 read-only), used by the VFS's /media mounts
 * (fs/media.c). Portable. Paths are '/'-separated from the volume root,
 * UTF-8. Errors are FAT_E_*. */

enum media_type { MEDIA_NONE = 0, MEDIA_FAT32 = 1, MEDIA_EXFAT = 2, MEDIA_EXT2 = 3 };

struct media_fs {
    int type;
    bool readonly;
    union {
        struct fat32 fat;
        struct exfat ex;
        struct ext2 e2;
    } u;
};

/* Tries FAT32, exFAT and ext2 in turn; FAT_E_NOFS when none matches. */
int media_mount(struct media_fs *m, const struct fat_dev *d);
void media_unmount(struct media_fs *m);
const char *media_type_name(int type);
/* Volume label (UTF-8, may be empty). */
void media_label(struct media_fs *m, char *out, size_t cap);
int media_list(struct media_fs *m, const char *dir, fat32_list_ex_fn cb, void *arg);
int media_stat(struct media_fs *m, const char *path, struct fat32_dirent *out);
int media_read(struct media_fs *m, const char *path, void *buf, uint32_t cap, uint32_t *len);
/* Mutations stamp `now` (seconds since 1970) and are durable on return
 * (data, allocation, entry, then the device flush). */
int media_write(struct media_fs *m, const char *path, const void *data, uint32_t len, int64_t now);
int media_mkdir(struct media_fs *m, const char *path, int64_t now);
int media_remove(struct media_fs *m, const char *path, bool is_dir);
int media_rename(struct media_fs *m, const char *from, const char *to, int64_t now);
int media_sync(struct media_fs *m);

#endif
