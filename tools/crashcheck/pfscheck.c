/* 0.9e: host-side PFS checker. Mounts a disk image (a file) read-only,
 * runs pfs_fsck, and prints one line per file:
 *   FILE path=<p> crc=<hex> size=<n>
 * then
 *   FSCK ok=<0/1> errors=<n> badcrc=<n> overlaps=<n> gen=<g> files=<n>
 * Exit status: 0 if fsck is clean, 1 if corrupt, 2 on I/O/usage errors.
 * Used by tools/crashcheck.py to verify replayed write-log prefixes. */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fs/pfs.h"
#include "lib.h"

struct img {
    uint8_t *data;
    size_t len;
};

static int d_read(void *ctx, uint64_t block, void *buf)
{
    struct img *m = ctx;
    uint64_t off = block * PFS_BLOCK;
    memset(buf, 0, PFS_BLOCK);
    if (off < m->len) {
        size_t n = m->len - off < PFS_BLOCK ? m->len - off : PFS_BLOCK;
        memcpy(buf, m->data + off, n);
    }
    return 0;
}
static int d_write(void *ctx, uint64_t block, const void *buf)
{
    (void)ctx;
    (void)block;
    (void)buf;
    return PFS_E_IO; /* never modify the image */
}
static int d_flush(void *ctx)
{
    (void)ctx;
    return 0;
}

static int emit(void *ctx, const struct pfs_entry *e, const uint8_t *data)
{
    (void)ctx;
    if (e->type == 1)
        printf("FILE path=%s crc=%08x size=%u\n", e->path, data ? crc32(data, e->size) : 0u, e->size);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: pfscheck <image>\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) {
        fclose(f);
        return 2;
    }
    struct img m = { malloc((size_t)n), (size_t)n };
    if (!m.data || fread(m.data, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return 2;
    }
    fclose(f);
    struct pfs_blockdev dev = { &m, (uint64_t)n / PFS_BLOCK, d_read, d_write, d_flush };
    struct pfs_fsck_report rep;
    int fr = pfs_fsck(&dev, &rep);
    /* List the files the committed state exposes (same path as mount). */
    struct pfs fs;
    bool formatted = false;
    if (pfs_mount(&fs, &dev, emit, NULL, &formatted) == PFS_OK)
        pfs_unmount(&fs);
    printf("FSCK ok=%d errors=%u badcrc=%u overlaps=%u gen=%llu files=%u\n", fr == PFS_OK, rep.errors, rep.bad_crc,
           rep.overlaps, (unsigned long long)rep.generation, rep.files);
    return fr == PFS_OK ? 0 : 1;
}
