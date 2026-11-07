#ifndef AURORA_PFS_H
#define AURORA_PFS_H
#include "types.h"

/* Aurora persistent filesystem (PFS v1): shadow-paged ("copy-on-write")
 * on-disk format for the /home tree. Portable and host-tested.
 *
 * Disk layout (4 KiB blocks):
 *   block 0, block 1   superblock slots A and B (CRC-protected)
 *   blocks 2..N-1      data area: file extents and catalog extents
 *
 * The catalog lists every directory and file (relative path, type, size,
 * extent, CRC-32 of the content). A commit:
 *   1. writes changed files to blocks unused by the committed state,
 *   2. writes a new catalog the same way,
 *   3. flushes, then writes the superblock with generation+1 into the slot
 *      that does NOT hold the current superblock, and flushes again.
 * A crash before step 3 completes leaves the previous superblock, catalog and
 * extents untouched; a torn superblock fails its CRC and the other slot wins.
 * Mount picks the valid superblock with the highest generation. */

/* On-disk format version (superblock offset 8, 1.0e, D-1.0-52).
 *   1  0.3-0.8. Catalog entries carry metadata only when flagged (0.6+).
 *   2  1.0. Same layout; every catalog entry carries metadata, and the
 *      version is checked: a disk newer than PFS_VERSION is refused and
 *      left untouched, never "repaired" or formatted.
 * A version-1 disk mounts and is migrated forward by its next commit (the
 * VFS commits right after mounting one). */
/*   3  1.7. Superblock offsets 52/56 name an "aux" table (quotas per uid
 *      and snapshots, D-1.7-3/4); version 2 wrote zeros there. A version-2
 *      disk mounts and is migrated forward by the same attach-time commit. */
#define PFS_VERSION 3u
#define PFS_VERSION_MIN 1u
#define PFS_BLOCK 4096u
#define PFS_MAX_ENTRIES 512
#define PFS_MAX_PATH 255
#define PFS_MAX_FILE (64u * 1024u)
#define PFS_MIN_BLOCKS 64

enum pfs_err {
    PFS_OK = 0,
    PFS_E_IO = -1,
    PFS_E_NOSPC = -2,
    PFS_E_CORRUPT = -3,
    PFS_E_TOOMANY = -4,
    PFS_E_SMALL = -5,
    PFS_E_NOMEM = -6,
    PFS_E_VERSION = -7, /* written by a newer Aurora: not mounted, not touched */
};

struct pfs_blockdev {
    void *ctx;
    uint64_t nblocks;
    int (*read)(void *ctx, uint64_t block, void *buf);        /* 0 or PFS_E_IO */
    int (*write)(void *ctx, uint64_t block, const void *buf); /* 0 or PFS_E_IO */
    int (*flush)(void *ctx);
};

struct pfs_entry {
    char path[PFS_MAX_PATH + 1]; /* relative to the mount point, no leading '/' */
    uint8_t type;                /* 1 = file, 2 = directory (VFS_FILE / VFS_DIR) */
    uint32_t size;
    const uint8_t *data;         /* content for dirty files (size bytes) */
    bool dirty;                  /* content changed since the last commit */
    uint32_t start, nblocks;     /* extent; updated by pfs_commit */
    uint32_t crc;
    /* Metadata (format v2; v1 catalogs load with mode 0644/0755, owner 0). */
    uint16_t mode;
    uint32_t uid, gid;
    int64_t mtime;
};

struct pfs_stats {
    uint64_t commits, blocks_written, mounts, corrupt_files;
    uint64_t generation;
    uint32_t used_blocks, total_blocks;
};

/* 1.7: snapshots. A snapshot keeps a committed catalog (and with it every
 * extent that catalog names) out of the allocator's reach; the live tree
 * shares unchanged extents with it, and copy-on-write does the rest. */
#define PFS_MAX_SNAPSHOTS 32
#define PFS_SNAP_NAME 32 /* including the terminating NUL */
struct pfs_snapshot {
    uint32_t id;
    char name[PFS_SNAP_NAME];
    uint64_t generation;  /* generation of the state it froze */
    int64_t time;         /* seconds since 1970 */
    uint32_t cat_start, cat_blocks, cat_bytes, cat_crc, count;
    bool damaged;         /* its catalog failed its CRC at mount */
};
/* 1.7: quotas per uid (bytes of file data, counted in whole blocks). PFS
 * stores the limits; the VFS enforces them (D-1.7-3). */
#define PFS_MAX_QUOTAS 64
struct pfs_quota {
    uint32_t uid;
    uint64_t limit;
};

struct pfs {
    struct pfs_blockdev *dev;
    uint64_t generation;
    int slot;              /* slot holding the committed superblock */
    uint64_t nblocks;
    uint8_t *committed;    /* 1 bit per block: referenced by the committed state */
    uint8_t *pending;      /* scratch bitmap for the state being built */
    uint8_t *buf;          /* one block */
    uint32_t disk_version; /* format version found at mount (commits write PFS_VERSION) */
    struct pfs_stats stats;
    /* 1.7: the committed catalog and aux table, snapshots and quotas */
    uint32_t cat_start, cat_blocks, cat_bytes, cat_crc, cat_count;
    uint32_t aux_start, aux_bytes;
    bool aux_dirty;        /* snapshot or quota table changed: rewrite the aux table */
    uint8_t *snapmap;      /* 1 bit per block: held by a snapshot */
    struct pfs_snapshot snaps[PFS_MAX_SNAPSHOTS];
    uint32_t nsnaps, next_snap_id;
    struct pfs_quota quotas[PFS_MAX_QUOTAS];
    uint32_t nquotas;
};

typedef int (*pfs_emit_fn)(void *ctx, const struct pfs_entry *e, const uint8_t *data);

/* Mounts dev, formatting it first if it carries no valid superblock.
 * Calls emit() for every directory (parents first) and every file whose
 * content passed its CRC. Corrupt files are skipped and counted. */
int pfs_mount(struct pfs *fs, struct pfs_blockdev *dev, pfs_emit_fn emit, void *ctx, bool *formatted);
/* Commits the complete state described by entries[0..n). Clean files keep
 * their extents; dirty files are rewritten. On success the entries' extents
 * describe the new state; on failure the on-disk state is unchanged. */
int pfs_commit(struct pfs *fs, struct pfs_entry *entries, size_t n);
void pfs_unmount(struct pfs *fs);
const char *pfs_strerror(int err);

/* ---- 1.7: snapshots ---- */
/* Commits entries, then freezes that state as snapshot `name` (1..31
 * characters from [A-Za-z0-9._-]) in a second commit. PFS_E_TOOMANY when
 * the table is full, PFS_E_EXIST when the name is taken. */
#define PFS_E_EXIST (-8)
#define PFS_E_NOENT (-9)
#define PFS_E_NAME (-10)
int pfs_snapshot_create(struct pfs *fs, struct pfs_entry *entries, size_t n, const char *name, int64_t time);
/* Drops a snapshot; its blocks not used by the live state or another
 * snapshot become free with the commit of entries. */
int pfs_snapshot_delete(struct pfs *fs, struct pfs_entry *entries, size_t n, const char *name);
int pfs_snapshot_find(const struct pfs *fs, const char *name); /* index or -1 */
/* Emits every entry of snapshot `idx` (directories first) with data NULL;
 * entries carry their extent and CRC for pfs_read_extent. */
int pfs_snapshot_walk(struct pfs *fs, int idx, pfs_emit_fn emit, void *ctx);
/* Reads a file's committed content (e->size bytes into buf) and checks its
 * CRC: PFS_OK, PFS_E_CORRUPT or PFS_E_IO. */
int pfs_read_extent(struct pfs *fs, const struct pfs_entry *e, uint8_t *buf);
bool pfs_snapshot_name_ok(const char *name);

/* ---- 1.7: quota table (limits only; committed with the next commit) ---- */
int pfs_quota_set(struct pfs *fs, uint32_t uid, uint64_t limit_bytes); /* 0 removes */
bool pfs_quota_get(const struct pfs *fs, uint32_t uid, uint64_t *limit_bytes);

/* 0.9e: offline consistency check (fsck). Reads the committed state and
 * reports structural problems without changing the disk. Returns PFS_OK
 * when clean, PFS_E_CORRUPT when any error was found (details in rep), or
 * PFS_E_IO / PFS_E_NOMEM. 1.7 (format 3) also checks the aux table and
 * every snapshot's catalog and extents; a block may be shared between the
 * live tree and snapshots only as the same extent of the same file
 * content. The interface is the one of branch roadmap-0.9 (D-1.7-5). */
struct pfs_fsck_report {
    bool sb_valid[2];
    int slot;
    uint64_t generation;
    uint32_t files, dirs;
    uint32_t errors;   /* total problems found */
    uint32_t bad_crc;  /* files whose content failed its CRC */
    uint32_t overlaps; /* extents that overlapped another's blocks */
    uint32_t snapshots; /* 1.7: snapshots checked */
};
int pfs_fsck(struct pfs_blockdev *dev, struct pfs_fsck_report *rep);

#endif
