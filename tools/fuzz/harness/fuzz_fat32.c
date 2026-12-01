/* Fuzz the FAT32 code (kernel/fs/fat32.c, 0.8f): mount, path lookup with
 * long names, read, mkdir, write/replace and sync on a damaged volume. The
 * installer runs it on the target's ESP, and it reads FAT volumes it did
 * not create (an existing ESP, a USB stick).
 *
 * FAT32 needs at least 65525 clusters, far more than a fuzz input, so the
 * disk is a 64 MiB sparse device: a valid volume made once by fat32_format
 * (with a few files and a long name) is the template, and the input is a
 * list of patches over it:
 *   repeated { u16 sector, u16 offset, u8 len, len bytes }
 * Sectors 0..65535 cover the boot sector, FSInfo, both FATs and the start
 * of the data area (root directory and the files). Writes go to a per-input
 * layer so every input starts from the same template.
 * Contract checked: the code never asks for a sector outside the volume
 * (a damaged cluster number must be refused, not followed off the disk). */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "fs/fat32.h"

#define SECTORS (64u * 2048u)
#define LAYER_MAX 16384

struct sec { uint32_t lba; uint8_t d[512]; };

/* template: sectors written while building it (sorted array after init) */
static struct sec *tmpl;
static size_t ntmpl, captmpl;
/* per-input layer: open addressing on lba */
static struct sec *layer;
static uint8_t *used;
static uint32_t *used_list;
static size_t nlayer;
static int building;

static struct sec *tmpl_find(uint32_t lba)
{
    if (building) {
        for (size_t i = 0; i < ntmpl; i++)
            if (tmpl[i].lba == lba)
                return &tmpl[i];
        return NULL;
    }
    size_t lo = 0, hi = ntmpl;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (tmpl[m].lba == lba)
            return &tmpl[m];
        if (tmpl[m].lba < lba)
            lo = m + 1;
        else
            hi = m;
    }
    return NULL;
}

static struct sec *layer_find(uint32_t lba, int create)
{
    size_t h = (lba * 2654435761u) % LAYER_MAX;
    for (size_t i = 0; i < LAYER_MAX; i++) {
        size_t k = (h + i) % LAYER_MAX;
        if (!used[k]) {
            if (!create)
                return NULL;
            if (nlayer >= LAYER_MAX / 2)
                return NULL; /* full: the write fails like a device error */
            used[k] = 1;
            used_list[nlayer++] = (uint32_t)k;
            layer[k].lba = lba;
            struct sec *t = tmpl_find(lba);
            if (t)
                memcpy(layer[k].d, t->d, 512);
            else
                memset(layer[k].d, 0, 512);
            return &layer[k];
        }
        if (layer[k].lba == lba)
            return &layer[k];
    }
    return NULL;
}

static int rd(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    if (n == 0 || lba >= SECTORS || n > SECTORS - lba)
        abort(); /* outside the volume */
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *out = (uint8_t *)buf + (size_t)i * 512;
        struct sec *s = building ? NULL : layer_find((uint32_t)(lba + i), 0);
        if (!s)
            s = tmpl_find((uint32_t)(lba + i));
        if (s)
            memcpy(out, s->d, 512);
        else
            memset(out, 0, 512);
    }
    return 0;
}

static int wr(void *ctx, uint64_t lba, uint32_t n, const void *buf)
{
    (void)ctx;
    if (n == 0 || lba >= SECTORS || n > SECTORS - lba)
        abort(); /* outside the volume */
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *in = (const uint8_t *)buf + (size_t)i * 512;
        if (building) {
            struct sec *s = tmpl_find((uint32_t)(lba + i));
            if (!s) {
                static const uint8_t zero[512];
                if (!memcmp(in, zero, 512))
                    continue; /* sparse: zero is the default */
                if (ntmpl == captmpl) {
                    captmpl = captmpl ? captmpl * 2 : 256;
                    tmpl = realloc(tmpl, captmpl * sizeof *tmpl);
                }
                s = &tmpl[ntmpl++];
                s->lba = (uint32_t)(lba + i);
            }
            memcpy(s->d, in, 512);
        } else {
            struct sec *s = layer_find((uint32_t)(lba + i), 1);
            if (!s)
                return -1;
            memcpy(s->d, in, 512);
        }
    }
    return 0;
}

static struct fat_dev dev = { NULL, SECTORS, rd, wr };
static uint8_t payload[70000];

static int cmp_sec(const void *a, const void *b)
{
    uint32_t x = ((const struct sec *)a)->lba, y = ((const struct sec *)b)->lba;
    return x < y ? -1 : x > y;
}

static void init(void)
{
    layer = calloc(LAYER_MAX, sizeof *layer);
    used = calloc(LAYER_MAX, 1);
    used_list = calloc(LAYER_MAX, sizeof *used_list);
    for (size_t i = 0; i < sizeof payload; i++)
        payload[i] = (uint8_t)(i * 31 + (i >> 9));
    building = 1;
    struct fat32 fs;
    if (fat32_format(&dev, "FUZZ", 0x0F0F0F0F, 2048) || fat32_mount(&fs, &dev) ||
        fat32_mkdir_p(&fs, "/EFI/BOOT") || fat32_write_file(&fs, "/EFI/BOOT/BOOTX64.EFI", payload, 9000) ||
        fat32_write_file(&fs, "/a long file name that needs several entries.txt", payload + 7, 300) ||
        fat32_mkdir_p(&fs, "/EFI/aurora/limine") || fat32_write_file(&fs, "/EFI/aurora/limine/limine.conf", payload, 40) ||
        fat32_sync(&fs))
        abort(); /* the template must build */
    building = 0;
    qsort(tmpl, ntmpl, sizeof *tmpl, cmp_sec);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static int ready;
    if (!ready) {
        init();
        ready = 1;
    }
    for (size_t i = 0; i < nlayer; i++)
        used[used_list[i]] = 0;
    nlayer = 0;
    /* Apply the patches. */
    size_t i = 0;
    while (i + 5 <= size) {
        uint32_t lba = (uint32_t)data[i] | (uint32_t)data[i + 1] << 8;
        uint32_t off = ((uint32_t)data[i + 2] | (uint32_t)data[i + 3] << 8) % 512;
        size_t len = data[i + 4];
        i += 5;
        if (len > size - i)
            len = size - i;
        struct sec *s = layer_find(lba, 1);
        if (!s)
            break;
        for (size_t k = 0; k < len; k++)
            s->d[(off + k) % 512] = data[i + k];
        i += len;
    }
    struct fat32 fs;
    if (fat32_mount(&fs, &dev) != FAT_OK)
        return 0;
    static uint8_t buf[65536];
    uint32_t got;
    static const char *paths[] = { "/EFI/BOOT/BOOTX64.EFI", "/a long file name that needs several entries.txt",
                                   "/EFI/aurora/limine/limine.conf", "/efi/boot/bootx64.efi", "/EFI", "/nope/x" };
    for (size_t p = 0; p < sizeof paths / sizeof paths[0]; p++)
        (void)fat32_read_file(&fs, paths[p], buf, sizeof buf, &got);
    /* The installer's sequence on a damaged volume. */
    if (fat32_mkdir_p(&fs, "/EFI/BOOT/new dir/deeper") == FAT_OK)
        (void)fat32_write_file(&fs, "/EFI/BOOT/new dir/deeper/file with a long name.bin", payload, 5000);
    (void)fat32_write_file(&fs, "/EFI/BOOT/BOOTX64.EFI", payload + 1, 1500);
    (void)fat32_read_file(&fs, "/EFI/BOOT/BOOTX64.EFI", buf, sizeof buf, &got);
    (void)fat32_sync(&fs);
    return 0;
}
