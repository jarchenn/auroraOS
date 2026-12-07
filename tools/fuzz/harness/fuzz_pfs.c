/* 0.9d: fuzz the PFS filesystem-image mount. The fuzz input is the whole
 * disk image (read-only); pfs_mount parses the superblocks, catalog and
 * every extent and must never read out of bounds or crash on a corrupt
 * image. Writes are refused so the image is never modified. */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "fs/pfs.h"

struct img {
    const uint8_t *data;
    size_t len;
};

static int d_read(void *ctx, uint64_t block, void *buf)
{
    struct img *m = ctx;
    uint64_t off = block * PFS_BLOCK;
    memset(buf, 0, PFS_BLOCK);
    if (off < m->len)
        memcpy(buf, m->data + off, (m->len - off < PFS_BLOCK) ? (m->len - off) : PFS_BLOCK);
    return 0;
}

static int d_write(void *ctx, uint64_t block, const void *buf)
{
    (void)ctx;
    (void)block;
    (void)buf;
    return PFS_E_IO; /* never modify the fuzz input: reject every write */
}

static int d_flush(void *ctx)
{
    (void)ctx;
    return 0;
}

static int emit(void *ctx, const struct pfs_entry *e, const uint8_t *data)
{
    (void)ctx;
    (void)e;
    (void)data;
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < PFS_BLOCK)
        return 0;
    struct img m = { data, size };
    uint64_t nblocks = size / PFS_BLOCK;
    if (nblocks < PFS_MIN_BLOCKS || nblocks > (16u << 20) / PFS_BLOCK)
        return 0;
    struct pfs_blockdev dev = { &m, nblocks, d_read, d_write, d_flush };
    struct pfs fs;
    bool formatted = false;
    /* Mount must not reformat a non-blank image in this harness; but a blank
     * image legitimately formats, which only writes (all rejected). */
    if (pfs_mount(&fs, &dev, emit, NULL, &formatted) == PFS_OK)
        pfs_unmount(&fs);
    return 0;
}
