#ifndef AURORA_EXT2_H
#define AURORA_EXT2_H
#include "types.h"
#include "fs/fat32.h" /* struct fat_dev (512-byte sectors), FAT_E_*, struct fat32_dirent */

/* 1.7: ext2, read-only (D-1.7-2). Portable; host-tested and fuzzed.
 * Revisions 0 and 1, block sizes 1-64 KiB, direct/indirect/double/triple
 * block maps, the "filetype" directory format, large files (only the
 * first 4 GiB - 1 are reachable through this interface). Regular files
 * and directories are listed; symbolic links, devices, FIFOs and sockets
 * are not. Volumes with an incompatible feature Aurora does not know
 * (compression, journal recovery needed, extents, 64-bit, meta_bg,
 * inline data, encryption) are refused with FAT_E_NOFS: reading them
 * as ext2 would be wrong. Read-only compatible features need nothing for
 * reading and are accepted. Everything read from the volume is
 * untrusted. Errors are the FAT_E_* codes of fat32.h. */

struct ext2 {
    struct fat_dev dev;
    uint32_t block_size, inodes_count, blocks_count, first_data_block;
    uint32_t blocks_per_group, inodes_per_group, inode_size, groups;
    uint32_t feature_incompat, feature_ro_compat;
    uint8_t *gdt;          /* group descriptor table (32 bytes each) */
    uint8_t *blk;          /* one block of scratch */
    char label[17];
};

int ext2_mount(struct ext2 *fs, const struct fat_dev *d);
void ext2_unmount(struct ext2 *fs);
int ext2_list(struct ext2 *fs, const char *dir, fat32_list_ex_fn cb, void *arg);
int ext2_stat(struct ext2 *fs, const char *path, struct fat32_dirent *out);
int ext2_read_file(struct ext2 *fs, const char *path, void *buf, uint32_t cap, uint32_t *len);

#endif
