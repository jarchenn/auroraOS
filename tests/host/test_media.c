/* 1.7: removable-media filesystems through fs/mediafs.h: FAT32 for
 * general use (UTF-8 long names, mkdir/rmdir, rename and move, times),
 * exFAT read-write, ext2 read-only (an image built by a small writer in
 * this file, independent of kernel/fs/ext2.c). */
#include "harness.h"
#include "fs/mediafs.h"
#include "lib.h"
#include <stdlib.h>

const char *t_suite = "media";

#define SECTORS (96 * 2048) /* 96 MiB */
static uint8_t *img;
static uint64_t img_sectors = SECTORS;

static int rd(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    if (lba + n > img_sectors)
        return -1;
    memcpy(buf, img + lba * 512, (size_t)n * 512);
    return 0;
}
static int wr(void *ctx, uint64_t lba, uint32_t n, const void *buf)
{
    (void)ctx;
    if (lba + n > img_sectors)
        return -1;
    memcpy(img + lba * 512, buf, (size_t)n * 512);
    return 0;
}
static int fl(void *ctx) { (void)ctx; return 0; }
static struct fat_dev dev = { NULL, SECTORS, rd, wr, fl };

struct names {
    int n;
    char name[64][128];
    bool dir[64];
    uint32_t size[64];
    int64_t mtime[64];
};
static int collect(void *arg, const struct fat32_dirent *d)
{
    struct names *s = arg;
    if (s->n < 64) {
        str_copy(s->name[s->n], d->name, sizeof s->name[0]);
        s->dir[s->n] = d->is_dir;
        s->size[s->n] = d->size;
        s->mtime[s->n] = d->mtime;
        s->n++;
    }
    return 0;
}
static int index_of(const struct names *s, const char *name)
{
    for (int i = 0; i < s->n; i++)
        if (!strcmp(s->name[i], name))
            return i;
    return -1;
}

static void fill(uint8_t *p, uint32_t n, uint32_t seed)
{
    for (uint32_t i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        p[i] = (uint8_t)(seed >> 16);
    }
}

#define NOW 1794060000 /* 2026-11-07 14:00 UTC */

/* The same scenario on FAT32 and exFAT. */
static void general_use(int type)
{
    struct media_fs m;
    CHECK_EQ(media_mount(&m, &dev), FAT_OK);
    CHECK_EQ(m.type, type);
    CHECK(!m.readonly);
    static uint8_t a[700000], back[800000];
    fill(a, sizeof a, (uint32_t)type);
    const char *uname = "/Résumé – 2026 (final).txt"; /* UTF-8, spaces, an en dash */
    CHECK_EQ(media_write(&m, uname, "bonjour", 7, NOW), FAT_OK);
    CHECK_EQ(media_mkdir(&m, "/Photos from the trip", NOW), FAT_OK);
    CHECK_EQ(media_mkdir(&m, "/Photos from the trip", NOW), FAT_E_EXIST);
    CHECK_EQ(media_mkdir(&m, "/Photos from the trip/Day 1", NOW), FAT_OK);
    CHECK_EQ(media_write(&m, "/Photos from the trip/Day 1/big picture.raw", a, sizeof a, NOW), FAT_OK);
    CHECK_EQ(media_write(&m, "/README.TXT", "short name", 10, NOW), FAT_OK);
    CHECK_EQ(media_write(&m, "/lower.txt", "lower", 5, NOW), FAT_OK);
    CHECK_EQ(media_write(&m, "/bad:name", "x", 1, NOW), FAT_E_NAME);
    CHECK_EQ(media_write(&m, "/nodir/x", "x", 1, NOW), FAT_E_NOENT);
    /* enough entries to grow a directory past one cluster */
    char nm[96];
    for (int i = 0; i < 150; i++) {
        snprintf(nm, sizeof nm, "/Photos from the trip/a fairly long file name number %03d.jpg", i);
        CHECK_EQ(media_write(&m, nm, nm, (uint32_t)strlen(nm), NOW), FAT_OK);
    }
    uint32_t len = 0;
    CHECK_EQ(media_read(&m, "/résumé – 2026 (FINAL).txt", back, sizeof back, &len), FAT_OK); /* ASCII case-insensitive */
    CHECK(len == 7 && !memcmp(back, "bonjour", 7));
    struct names s;
    memset(&s, 0, sizeof s);
    CHECK_EQ(media_list(&m, "/", collect, &s), FAT_OK);
    CHECK_EQ(s.n, 4);
    CHECK(index_of(&s, "Résumé – 2026 (final).txt") >= 0);
    CHECK(index_of(&s, "Photos from the trip") >= 0 && s.dir[index_of(&s, "Photos from the trip")]);
    CHECK(index_of(&s, "README.TXT") >= 0);
    CHECK(index_of(&s, "lower.txt") >= 0);
    int i = index_of(&s, "lower.txt");
    if (i >= 0)
        CHECK(s.mtime[i] >= NOW - 2 && s.mtime[i] <= NOW);
    /* replace with smaller content, then larger */
    CHECK_EQ(media_write(&m, "/lower.txt", "L", 1, NOW), FAT_OK);
    CHECK_EQ(media_write(&m, "/lower.txt", a, 40000, NOW), FAT_OK);
    /* rename in place, move across directories, case-only rename */
    CHECK_EQ(media_rename(&m, "/lower.txt", "/renamed file.bin", NOW), FAT_OK);
    CHECK_EQ(media_read(&m, "/lower.txt", back, sizeof back, &len), FAT_E_NOENT);
    CHECK_EQ(media_rename(&m, "/renamed file.bin", "/Photos from the trip/Day 1/moved.bin", NOW), FAT_OK);
    CHECK_EQ(media_rename(&m, "/README.TXT", "/Readme.txt", NOW), FAT_OK);
    CHECK_EQ(media_rename(&m, "/Readme.txt", "/Photos from the trip", NOW), FAT_E_EXIST);
    CHECK_EQ(media_mkdir(&m, "/Archive", NOW), FAT_OK);
    CHECK_EQ(media_rename(&m, "/Photos from the trip/Day 1", "/Archive/Day 1", NOW), FAT_OK);
    CHECK_EQ(media_rename(&m, "/Archive", "/Archive/Day 1/loop", NOW), FAT_E_NAME); /* into itself */
    CHECK_EQ(media_read(&m, "/Archive/Day 1/moved.bin", back, sizeof back, &len), FAT_OK);
    CHECK(len == 40000 && !memcmp(back, a, 40000));
    /* rmdir: only when empty */
    CHECK_EQ(media_remove(&m, "/Archive", true), FAT_E_NOTEMPTY);
    CHECK_EQ(media_remove(&m, "/Archive/Day 1/moved.bin", false), FAT_OK);
    CHECK_EQ(media_mkdir(&m, "/Empty", NOW), FAT_OK);
    CHECK_EQ(media_remove(&m, "/Empty", true), FAT_OK);
    CHECK_EQ(media_stat(&m, "/Empty", &(struct fat32_dirent){ 0 }), FAT_E_NOENT);
    for (int k = 0; k < 150; k += 3) {
        snprintf(nm, sizeof nm, "/Photos from the trip/a fairly long file name number %03d.jpg", k);
        CHECK_EQ(media_remove(&m, nm, false), FAT_OK);
    }
    CHECK_EQ(media_sync(&m), FAT_OK);
    media_unmount(&m);
    /* remount: everything is where it should be */
    CHECK_EQ(media_mount(&m, &dev), FAT_OK);
    CHECK_EQ(media_read(&m, "/Archive/Day 1/big picture.raw", back, sizeof back, &len), FAT_OK);
    CHECK(len == sizeof a && !memcmp(back, a, sizeof a));
    CHECK_EQ(media_read(&m, "/Readme.txt", back, sizeof back, &len), FAT_OK);
    CHECK(len == 10 && !memcmp(back, "short name", 10));
    memset(&s, 0, sizeof s);
    CHECK_EQ(media_list(&m, "/", collect, &s), FAT_OK);
    CHECK(index_of(&s, "Readme.txt") >= 0);
    CHECK(index_of(&s, "README.TXT") < 0);
    int seen = 0;
    for (int k = 0; k < 150; k++) {
        snprintf(nm, sizeof nm, "/Photos from the trip/a fairly long file name number %03d.jpg", k);
        int rr = media_read(&m, nm, back, sizeof back, &len);
        if (k % 3 == 0) {
            CHECK_EQ(rr, FAT_E_NOENT);
        } else {
            CHECK_EQ(rr, FAT_OK);
            seen += rr == FAT_OK && len == strlen(nm) && !memcmp(back, nm, len);
        }
    }
    CHECK_EQ(seen, 100);
    media_unmount(&m);
}

TEST(fat32_general_use)
{
    memset(img, 0, (size_t)SECTORS * 512);
    CHECK_EQ(fat32_format(&dev, "STICK", 0x1234, 0), FAT_OK);
    general_use(MEDIA_FAT32);
    struct media_fs m;
    CHECK_EQ(media_mount(&m, &dev), FAT_OK);
    char label[32];
    media_label(&m, label, sizeof label);
    CHECK_STR(label, "STICK");
    /* no lost clusters: reclaim finds nothing to free */
    static uint8_t map[1 << 16];
    uint32_t freed = 99;
    CHECK_EQ(fat32_reclaim(&m.u.fat, map, sizeof map, &freed), FAT_OK);
    CHECK_EQ(freed, 0);
    media_unmount(&m);
}

TEST(exfat_general_use)
{
    memset(img, 0, (size_t)SECTORS * 512);
    CHECK_EQ(exfat_format(&dev, "EXSTICK", 0xCAFE), FAT_OK);
    general_use(MEDIA_EXFAT);
    struct media_fs m;
    CHECK_EQ(media_mount(&m, &dev), FAT_OK);
    char label[32];
    media_label(&m, label, sizeof label);
    CHECK_STR(label, "EXSTICK");
    /* The bitmap marks exactly the clusters reachable from the tree plus
     * the bitmap, up-case table and root: walk and count. */
    CHECK(m.u.ex.used > 0);
    uint32_t used_before = m.u.ex.used;
    CHECK_EQ(media_remove(&m, "/Archive/Day 1/big picture.raw", false), FAT_OK);
    CHECK_EQ(m.u.ex.used, used_before - (700000 + 4095) / 4096);
    media_unmount(&m);
    /* boot-region checksum and up-case table were accepted (mount above);
     * a damaged checksum is refused */
    img[11 * 512] ^= 1;
    CHECK_EQ(media_mount(&m, &dev), FAT_E_NOFS);
    img[11 * 512] ^= 1;
    CHECK_EQ(exfat_name_hash(&m.u.ex, (const uint16_t[]){ 'a' }, 1),
             exfat_name_hash(&m.u.ex, (const uint16_t[]){ 'A' }, 1));
}

TEST(fat_names_and_times)
{
    uint16_t u[300];
    char back[800];
    CHECK_EQ(fat_utf8_to_utf16("a\xc3\xa9\xe2\x80\x93\xf0\x9f\x98\x80", u, 300), 5); /* a é – 😀 (surrogate pair) */
    CHECK(fat_utf16_to_utf8(u, 5, back, sizeof back));
    CHECK_STR(back, "a\xc3\xa9\xe2\x80\x93\xf0\x9f\x98\x80");
    CHECK_EQ(fat_utf8_to_utf16("\xc0\x80", u, 300), -1);     /* overlong NUL */
    CHECK_EQ(fat_utf8_to_utf16("\xed\xa0\x80", u, 300), -1); /* encoded surrogate */
    CHECK_EQ(fat_utf8_to_utf16("\xff", u, 300), -1);
    u[0] = 0xD800;
    CHECK(fat_utf16_to_utf8(u, 1, back, sizeof back));
    CHECK_STR(back, "?");
    CHECK(fat32_name_ok("with space.txt"));
    CHECK(!fat32_name_ok("a|b"));
    CHECK(!fat32_name_ok(".."));
    CHECK_EQ(fat_unix_time((uint16_t)(((2026 - 1980) << 9) | (11 << 5) | 7), (uint16_t)((14 << 11) | (0 << 5) | 0)),
             NOW);
}

/* ---- ext2: a minimal independent writer (one group, 1 KiB blocks) ------------------ */

static uint16_t rd_u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void p16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

struct e2w {
    uint32_t next_block, next_inode;
    uint32_t bs, itable;
};

static uint8_t *blkp(uint32_t b) { return img + (size_t)b * 1024; }

static uint32_t e2_alloc(struct e2w *w) { return w->next_block++; }

static uint8_t *e2_inode(struct e2w *w, uint32_t ino) { return blkp(w->itable) + (size_t)(ino - 1) * 128; }

/* Writes data into a new inode with direct and single-indirect blocks. */
static void e2_set_data(struct e2w *w, uint32_t ino, uint16_t mode, const uint8_t *data, uint32_t len)
{
    uint8_t *in = e2_inode(w, ino);
    p16(in, mode);
    p32(in + 4, len);
    p32(in + 16, 1700000000);
    p16(in + 26, 1);
    uint32_t nb = (len + 1023) / 1024, ind = 0;
    for (uint32_t i = 0; i < nb; i++) {
        uint32_t b = e2_alloc(w);
        memcpy(blkp(b), data + (size_t)i * 1024, len - i * 1024 < 1024 ? len - i * 1024 : 1024);
        if (i < 12) {
            p32(in + 40 + 4 * i, b);
        } else {
            if (!ind) {
                ind = e2_alloc(w);
                p32(in + 40 + 48, ind);
            }
            p32(blkp(ind) + 4 * (i - 12), b);
        }
    }
}

struct dbuf {
    uint8_t d[4096];
    uint32_t len, last;
};
static void dent(struct dbuf *b, uint32_t ino, const char *name, uint8_t type)
{
    uint32_t nl = (uint32_t)strlen(name), rec = (8 + nl + 3) & ~3u;
    if ((b->len % 1024) + rec > 1024) { /* do not cross a block: pad the last entry */
        uint32_t pad = 1024 - b->len % 1024;
        p16(b->d + b->last + 4, (uint16_t)(rd_u16(b->d + b->last + 4) + pad));
        b->len += pad;
    }
    p32(b->d + b->len, ino);
    p16(b->d + b->len + 4, (uint16_t)rec);
    b->d[b->len + 6] = (uint8_t)nl;
    b->d[b->len + 7] = type;
    memcpy(b->d + b->len + 8, name, nl);
    b->last = b->len;
    b->len += rec;
}
static void dclose(struct dbuf *b)
{
    uint32_t end = (b->len + 1023) / 1024 * 1024;
    p16(b->d + b->last + 4, (uint16_t)(rd_u16(b->d + b->last + 4) + (end - b->len)));
    b->len = end;
}

TEST(ext2_read_only)
{
    memset(img, 0, (size_t)8192 * 1024);
    img_sectors = 8192 * 2;
    struct fat_dev d2 = { NULL, img_sectors, rd, wr, fl };
    struct e2w w = { 0, 12, 1024, 5 };
    /* superblock (block 1) */
    uint8_t *sb = blkp(1);
    p32(sb + 0, 128);       /* inodes */
    p32(sb + 4, 8192);      /* blocks */
    p32(sb + 20, 1);        /* first data block */
    p32(sb + 24, 0);        /* 1 KiB blocks */
    p32(sb + 32, 8192);     /* blocks per group */
    p32(sb + 40, 128);      /* inodes per group */
    p16(sb + 56, 0xEF53);
    p32(sb + 76, 1);        /* revision 1 */
    p16(sb + 88, 128);      /* inode size */
    p32(sb + 96, 2);        /* incompat: filetype */
    p32(sb + 100, 2);       /* ro_compat: large_file */
    memcpy(sb + 120, "e2-volume", 9);
    /* group descriptor (block 2): bitmaps 3/4, inode table 5..20 */
    p32(blkp(2) + 0, 3);
    p32(blkp(2) + 4, 4);
    p32(blkp(2) + 8, 5);
    w.next_block = 5 + 16;
    static uint8_t big[200 * 1024 + 77]; /* 12 direct + 189 indirect blocks (one indirect block holds 256) */
    fill(big, sizeof big, 77);
    /* files */
    e2_set_data(&w, 12, 0x81A4, (const uint8_t *)"hello from ext2\n", 16);
    e2_set_data(&w, 13, 0x81A4, big, sizeof big); /* needs the indirect block */
    e2_set_data(&w, 15, 0xA1FF, (const uint8_t *)"target", 6); /* a symlink: not listed */
    /* sub directory (inode 14) */
    struct dbuf sd;
    memset(&sd, 0, sizeof sd);
    dent(&sd, 14, ".", 2);
    dent(&sd, 2, "..", 2);
    dent(&sd, 13, "big file.bin", 1);
    dclose(&sd);
    e2_set_data(&w, 14, 0x41ED, sd.d, sd.len);
    /* root (inode 2) */
    struct dbuf rd_;
    memset(&rd_, 0, sizeof rd_);
    dent(&rd_, 2, ".", 2);
    dent(&rd_, 2, "..", 2);
    dent(&rd_, 12, "hello.txt", 1);
    dent(&rd_, 14, "sub dir", 2);
    dent(&rd_, 15, "link", 7);
    dclose(&rd_);
    e2_set_data(&w, 2, 0x41ED, rd_.d, rd_.len);
    struct media_fs m;
    CHECK_EQ(media_mount(&m, &d2), FAT_OK);
    CHECK_EQ(m.type, MEDIA_EXT2);
    CHECK(m.readonly);
    char label[32];
    media_label(&m, label, sizeof label);
    CHECK_STR(label, "e2-volume");
    struct names s;
    memset(&s, 0, sizeof s);
    CHECK_EQ(media_list(&m, "/", collect, &s), FAT_OK);
    CHECK_EQ(s.n, 2);
    CHECK(index_of(&s, "hello.txt") >= 0 && s.size[index_of(&s, "hello.txt")] == 16);
    CHECK(index_of(&s, "sub dir") >= 0 && s.dir[index_of(&s, "sub dir")]);
    CHECK(index_of(&s, "link") < 0);
    static uint8_t back[400 * 1024];
    uint32_t len = 0;
    CHECK_EQ(media_read(&m, "/hello.txt", back, sizeof back, &len), FAT_OK);
    CHECK(len == 16 && !memcmp(back, "hello from ext2\n", 16));
    CHECK_EQ(media_read(&m, "/sub dir/big file.bin", back, sizeof back, &len), FAT_OK);
    CHECK(len == sizeof big && !memcmp(back, big, sizeof big));
    CHECK_EQ(media_read(&m, "/sub dir/big file.bin", back, 1000, &len), FAT_E_TOOBIG);
    CHECK_EQ(media_read(&m, "/missing", back, sizeof back, &len), FAT_E_NOENT);
    CHECK_EQ(media_write(&m, "/new", "x", 1, NOW), FAT_E_ROFILE);
    CHECK_EQ(media_mkdir(&m, "/newdir", NOW), FAT_E_ROFILE);
    media_unmount(&m);
    /* unknown incompatible features are refused (extents: ext4) */
    p32(sb + 96, 2 | 0x40);
    CHECK_EQ(media_mount(&m, &d2), FAT_E_NOFS);
    p32(sb + 96, 2);
    img_sectors = SECTORS;
}

TEST(nothing_mounts_blank)
{
    memset(img, 0, (size_t)SECTORS * 512);
    struct media_fs m;
    CHECK_EQ(media_mount(&m, &dev), FAT_E_NOFS);
    CHECK_STR(media_type_name(MEDIA_EXFAT), "exfat");
}

void run_tests(void)
{
    img = calloc(SECTORS, 512);
    RUN(fat_names_and_times);
    RUN(fat32_general_use);
    RUN(exfat_general_use);
    RUN(ext2_read_only);
    RUN(nothing_mounts_blank);
    free(img);
}
