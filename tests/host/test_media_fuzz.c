/* 1.7: mutation fuzzing of the FAT32, exFAT and ext2 parsers (USB sticks
 * are untrusted input). Seed volumes are built with Aurora's own writers
 * (FAT32, exFAT) and the ext2 writer of tests/host/test_media.c (copied
 * here), then mutated: random bytes, bit flips and "interesting" values,
 * mostly in the metadata (boot sectors, FATs, bitmaps, directories,
 * inodes). Every mutant is mounted, its whole tree walked, every file
 * read, and writes attempted (FAT32, exFAT). Built with ASan + UBSan by
 * `make test`: any out-of-bounds access, overflow or wild pointer aborts
 * the suite; every loop over on-disk structures is bounded, so a mutant
 * cannot hang it. Deterministic (fixed seeds); FUZZ_ITERS overrides the
 * iteration count. The same entry point (media_fuzz_one) can serve as a
 * libFuzzer target: build with -DMEDIA_LIBFUZZER. */
#include "harness.h"
#include "fs/mediafs.h"
#include "lib.h"
#include <stdlib.h>

const char *t_suite = "media-fuzz";

/* ---- a copy-on-write device over a pristine image ---------------------------------- */

#define MAX_DIRTY 2048
static const uint8_t *pristine;
static uint64_t psectors;
static struct {
    uint64_t lba;
    uint8_t data[512];
} dirty[MAX_DIRTY];
static int ndirty;
struct mut {
    uint64_t off;
    uint8_t val;
};
static struct mut muts[64];
static int nmuts;

static uint8_t *find_dirty(uint64_t lba)
{
    for (int i = 0; i < ndirty; i++)
        if (dirty[i].lba == lba)
            return dirty[i].data;
    return NULL;
}

static void base_sector(uint64_t lba, uint8_t *out)
{
    memcpy(out, pristine + lba * 512, 512);
    for (int i = 0; i < nmuts; i++)
        if (muts[i].off / 512 == lba)
            out[muts[i].off % 512] = muts[i].val;
}

static int f_read(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    if (lba + n > psectors || lba + n < lba)
        return -1;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *d = find_dirty(lba + i);
        if (d)
            memcpy((uint8_t *)buf + (size_t)i * 512, d, 512);
        else
            base_sector(lba + i, (uint8_t *)buf + (size_t)i * 512);
    }
    return 0;
}

static int f_write(void *ctx, uint64_t lba, uint32_t n, const void *buf)
{
    (void)ctx;
    if (lba + n > psectors || lba + n < lba)
        return -1;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *d = find_dirty(lba + i);
        if (!d) {
            if (ndirty >= MAX_DIRTY)
                return -1; /* "the stick is full of writes": an I/O error path */
            dirty[ndirty].lba = lba + i;
            d = dirty[ndirty++].data;
        }
        memcpy(d, (const uint8_t *)buf + (size_t)i * 512, 512);
    }
    return 0;
}

static int f_flush(void *ctx) { (void)ctx; return 0; }

/* ---- exercising a mounted volume ---------------------------------------------------------- */

static uint8_t *filebuf;
#define FILEBUF (1u << 20)
static int walked;

struct walkctx {
    struct media_fs *m;
    char dir[600];
    int depth;
    char names[32][128];
    bool isdir[32];
    int n;
};

static int walk_cb(void *arg, const struct fat32_dirent *d)
{
    struct walkctx *w = arg;
    walked++;
    if (w->n < 32 && strlen(d->name) < 128) {
        str_copy(w->names[w->n], d->name, sizeof w->names[0]);
        w->isdir[w->n] = d->is_dir;
        w->n++;
    }
    return walked > 3000 ? 1 : 0;
}

static void walk(struct media_fs *m, const char *dir, int depth)
{
    if (depth > 6 || walked > 3000)
        return;
    struct walkctx *w = calloc(1, sizeof *w);
    w->m = m;
    str_copy(w->dir, dir, sizeof w->dir);
    media_list(m, dir, walk_cb, w);
    for (int i = 0; i < w->n; i++) {
        char path[800];
        snprintf(path, sizeof path, "%s/%s", strcmp(dir, "/") ? dir : "", w->names[i]);
        struct fat32_dirent st;
        media_stat(m, path, &st);
        if (w->isdir[i]) {
            walk(m, path, depth + 1);
        } else {
            uint32_t len;
            media_read(m, path, filebuf, FILEBUF, &len);
        }
    }
    free(w);
}

static void exercise(struct media_fs *m)
{
    walked = 0;
    walk(m, "/", 0);
    if (!m->readonly) {
        media_write(m, "/fuzz written.txt", "data", 4, 1794060000);
        media_mkdir(m, "/fz dir", 1794060000);
        media_write(m, "/fz dir/inner", filebuf, 5000, 1794060000);
        media_rename(m, "/fuzz written.txt", "/fz dir/moved", 1794060000);
        media_remove(m, "/fz dir/moved", false);
        media_remove(m, "/fz dir", true);
        walked = 0;
        walk(m, "/", 0);
        media_sync(m);
    }
}

/* One input: an image of `len` bytes (any content). */
int media_fuzz_one(const uint8_t *data, size_t len)
{
    pristine = data;
    psectors = len / 512;
    ndirty = 0;
    nmuts = 0;
    struct fat_dev d = { NULL, psectors, f_read, f_write, f_flush };
    struct media_fs *m = calloc(1, sizeof *m);
    if (media_mount(m, &d) == FAT_OK) {
        exercise(m);
        media_unmount(m);
    }
    free(m);
    return 0;
}

#ifdef MEDIA_LIBFUZZER
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t len)
{
    if (!filebuf)
        filebuf = malloc(FILEBUF);
    return media_fuzz_one(data, len);
}
#endif

/* ---- seeds --------------------------------------------------------------------------------- */

static uint8_t *seed_img;
static uint64_t seed_sectors;
static int s_read(void *c, uint64_t lba, uint32_t n, void *b)
{
    (void)c;
    if (lba + n > seed_sectors)
        return -1;
    memcpy(b, seed_img + lba * 512, (size_t)n * 512);
    return 0;
}
static int s_write(void *c, uint64_t lba, uint32_t n, const void *b)
{
    (void)c;
    if (lba + n > seed_sectors)
        return -1;
    memcpy(seed_img + lba * 512, b, (size_t)n * 512);
    return 0;
}

static void populate(struct media_fs *m)
{
    static uint8_t blob[70000];
    for (size_t i = 0; i < sizeof blob; i++)
        blob[i] = (uint8_t)(i * 31);
    media_mkdir(m, "/Documents", 0);
    media_mkdir(m, "/Documents/Deep folder", 0);
    media_write(m, "/Documents/Deep folder/a long file name with spaces.txt", "hello", 5, 0);
    media_write(m, "/Documents/blob.bin", blob, sizeof blob, 0);
    media_write(m, "/README.TXT", "readme", 6, 0);
    char nm[64];
    for (int i = 0; i < 40; i++) {
        snprintf(nm, sizeof nm, "/Documents/entry number %02d.dat", i);
        media_write(m, nm, nm, (uint32_t)strlen(nm), 0);
    }
    media_sync(m);
}

/* Regions (byte ranges) where mutations do the most damage. */
struct range {
    uint64_t off, len;
};
static struct range hot[16];
static int nhot;
static void add_hot(uint64_t off, uint64_t len)
{
    if (nhot < 16)
        hot[nhot++] = (struct range){ off, len };
}

static uint32_t rng = 1;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static void build_seed_fat32(void)
{
    seed_sectors = 70000; /* the smallest FAT32 Aurora formats: ~65.5k clusters of one sector */
    seed_img = calloc(seed_sectors, 512);
    struct fat_dev d = { NULL, seed_sectors, s_read, s_write, NULL };
    fat32_format(&d, "FUZZ", 1, 0);
    struct media_fs m;
    media_mount(&m, &d);
    populate(&m);
    nhot = 0;
    add_hot(0, 1024);                                            /* boot sector, FSInfo */
    add_hot((uint64_t)m.u.fat.reserved * 512, 8 * 512);         /* start of the FAT */
    add_hot((uint64_t)m.u.fat.data_start * 512, 64 * 512);      /* root dir and first clusters */
    media_unmount(&m);
}

static void build_seed_exfat(void)
{
    seed_sectors = 16384; /* 8 MiB */
    seed_img = calloc(seed_sectors, 512);
    struct fat_dev d = { NULL, seed_sectors, s_read, s_write, NULL };
    exfat_format(&d, "XFUZZ", 2);
    struct media_fs m;
    media_mount(&m, &d);
    populate(&m);
    nhot = 0;
    add_hot(0, 512);
    add_hot((uint64_t)m.u.ex.fat_off * 512, 4 * 512);
    add_hot((uint64_t)m.u.ex.heap_off * 512, 64 * 512); /* bitmap, up-case, root, first dirs */
    media_unmount(&m);
}

/* ext2 seed: the minimal writer from test_media.c (one group, 1 KiB). */
static void p16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t e2_next;
static uint8_t *eb(uint32_t b) { return seed_img + (size_t)b * 1024; }
static void e2_data(uint32_t ino, uint16_t mode, const uint8_t *data, uint32_t len)
{
    uint8_t *in = eb(5) + (size_t)(ino - 1) * 128;
    p16(in, mode);
    p32(in + 4, len);
    p16(in + 26, 1);
    uint32_t nb = (len + 1023) / 1024, ind = 0;
    for (uint32_t i = 0; i < nb && i < 12 + 256; i++) {
        uint32_t b = e2_next++;
        memcpy(eb(b), data + (size_t)i * 1024, len - i * 1024 < 1024 ? len - i * 1024 : 1024);
        if (i < 12) {
            p32(in + 40 + 4 * i, b);
        } else {
            if (!ind) {
                ind = e2_next++;
                p32(in + 88, ind);
            }
            p32(eb(ind) + 4 * (i - 12), b);
        }
    }
}
static uint32_t dput(uint8_t *d, uint32_t at, uint32_t ino, const char *name, uint8_t type, uint16_t rec)
{
    uint32_t nl = (uint32_t)strlen(name);
    p32(d + at, ino);
    p16(d + at + 4, rec ? rec : (uint16_t)((8 + nl + 3) & ~3u));
    d[at + 6] = (uint8_t)nl;
    d[at + 7] = type;
    memcpy(d + at + 8, name, nl);
    return at + ((8 + nl + 3) & ~3u);
}

static void build_seed_ext2(void)
{
    seed_sectors = 4096 * 2;
    seed_img = calloc(seed_sectors, 512);
    uint8_t *sb = eb(1);
    p32(sb + 0, 64);
    p32(sb + 4, 4096);
    p32(sb + 20, 1);
    p32(sb + 32, 8192);
    p32(sb + 40, 64);
    p16(sb + 56, 0xEF53);
    p32(sb + 76, 1);
    p16(sb + 88, 128);
    p32(sb + 96, 2);
    p32(eb(2) + 0, 3);
    p32(eb(2) + 4, 4);
    p32(eb(2) + 8, 5);
    e2_next = 5 + 8;
    static uint8_t blob[40000];
    for (size_t i = 0; i < sizeof blob; i++)
        blob[i] = (uint8_t)(i * 7);
    e2_data(12, 0x81A4, (const uint8_t *)"hello", 5);
    e2_data(13, 0x81A4, blob, sizeof blob);
    uint8_t sub[1024];
    memset(sub, 0, sizeof sub);
    uint32_t at = dput(sub, 0, 14, ".", 2, 0);
    at = dput(sub, at, 2, "..", 2, 0);
    dput(sub, at, 13, "blob file", 1, (uint16_t)(1024 - at));
    e2_data(14, 0x41ED, sub, 1024);
    uint8_t root[1024];
    memset(root, 0, sizeof root);
    at = dput(root, 0, 2, ".", 2, 0);
    at = dput(root, at, 2, "..", 2, 0);
    at = dput(root, at, 12, "hello.txt", 1, 0);
    dput(root, at, 14, "sub", 2, (uint16_t)(1024 - at));
    e2_data(2, 0x41ED, root, 1024);
    nhot = 0;
    add_hot(1024, 1024);       /* superblock */
    add_hot(2048, 1024);       /* group descriptors */
    add_hot(5 * 1024, 2048);   /* inode table (first 16 inodes) */
    add_hot(13 * 1024, 40 * 1024); /* data and directory blocks */
}

static void mutate_and_run(int iters, bool fix_exfat_checksum, const char *what)
{
    struct fat_dev d = { NULL, seed_sectors, s_read, s_write, NULL };
    struct media_fs probe;
    CHECK_EQ(media_mount(&probe, &d), FAT_OK); /* the seed itself is valid */
    media_unmount(&probe);
    int mounted = 0;
    static const uint8_t interesting[] = { 0x00, 0x01, 0x7F, 0x80, 0xFF, 0xFE, 0x10, 0x20, 0x0F, 0xE5, 0x85, 0xC0, 0xC1 };
    for (int it = 0; it < iters; it++) {
        pristine = seed_img;
        psectors = seed_sectors;
        ndirty = 0;
        nmuts = 1 + (int)(rnd() % 16);
        for (int k = 0; k < nmuts; k++) {
            uint64_t off;
            if (rnd() % 10 < 8) {
                struct range r = hot[rnd() % (uint32_t)nhot];
                off = r.off + rnd() % r.len;
            } else {
                off = ((uint64_t)rnd() << 16 ^ rnd()) % (seed_sectors * 512);
            }
            uint8_t orig = seed_img[off];
            uint8_t v;
            switch (rnd() % 3) {
            case 0: v = (uint8_t)rnd(); break;
            case 1: v = orig ^ (uint8_t)(1u << (rnd() % 8)); break;
            default: v = interesting[rnd() % sizeof interesting]; break;
            }
            muts[k] = (struct mut){ off, v };
        }
        /* exFAT checks its boot checksum: recompute it for half of the
         * mutants so the deeper structures get fuzzed too */
        if (fix_exfat_checksum && (rnd() & 1)) {
            uint8_t boot[12 * 512];
            f_read(NULL, 0, 12, boot);
            uint32_t chk = exfat_boot_checksum(boot, 512);
            for (int i = 0; i < 128; i++) {
                uint8_t *p = boot + 11 * 512 + 4 * i;
                p[0] = (uint8_t)chk;
                p[1] = (uint8_t)(chk >> 8);
                p[2] = (uint8_t)(chk >> 16);
                p[3] = (uint8_t)(chk >> 24);
            }
            f_write(NULL, 11, 1, boot + 11 * 512);
            ndirty = 1;
        }
        struct fat_dev fd = { NULL, psectors, f_read, f_write, f_flush };
        struct media_fs *m = calloc(1, sizeof *m);
        if (media_mount(m, &fd) == FAT_OK) {
            mounted++;
            exercise(m);
            media_unmount(m);
        }
        free(m);
    }
    printf("  %s: %d mutants, %d mounted and exercised\n", what, iters, mounted);
    CHECK(mounted > iters / 10); /* most mutants still reach the deep code */
}

static int iters(void)
{
    const char *e = getenv("FUZZ_ITERS");
    return e ? atoi(e) : 1500;
}

TEST(fuzz_fat32)
{
    rng = 0x1701;
    build_seed_fat32();
    mutate_and_run(iters(), false, "fat32");
    free(seed_img);
}

TEST(fuzz_exfat)
{
    rng = 0x1702;
    build_seed_exfat();
    mutate_and_run(iters(), true, "exfat");
    free(seed_img);
}

TEST(fuzz_ext2)
{
    rng = 0x1703;
    build_seed_ext2();
    mutate_and_run(iters(), false, "ext2");
    free(seed_img);
}

/* Truncated and empty inputs, and random garbage. */
TEST(fuzz_garbage)
{
    static uint8_t junk[64 * 1024];
    rng = 0x1704;
    for (int it = 0; it < 300; it++) {
        size_t len = (rnd() % (sizeof junk / 512 + 1)) * 512;
        for (size_t i = 0; i < len; i++)
            junk[i] = (uint8_t)rnd();
        if (len >= 512 && (it & 1)) { /* plausible signatures */
            memcpy(junk + 3, it & 2 ? "EXFAT   " : "MSDOS5.0", 8);
            junk[510] = 0x55;
            junk[511] = 0xAA;
            if (len > 82 + 8)
                memcpy(junk + 82, "FAT32   ", 8);
        }
        media_fuzz_one(junk, len);
    }
    CHECK(true);
}

void run_tests(void)
{
    filebuf = malloc(FILEBUF);
    RUN(fuzz_fat32);
    RUN(fuzz_exfat);
    RUN(fuzz_ext2);
    RUN(fuzz_garbage);
    free(filebuf);
}
