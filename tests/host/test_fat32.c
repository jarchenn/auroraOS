/* FAT32 writer (kernel/fs/fat32.c): format, directories, long names,
 * file write/replace/read-back, FAT consistency. The image produced the
 * same way is booted by OVMF in the hardware suite (installer). */
#include "harness.h"
#include "fs/fat32.h"
#include <stdlib.h>

const char *t_suite = "fat32";

#define SECTORS (64 * 2048)
static uint8_t *img;
static uint64_t writes; /* counted for debugging */

static uint64_t oob; /* requests outside the volume (must stay 0) */

static int rd(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    if (lba >= SECTORS || n > SECTORS - lba) {
        oob++;
        return -1;
    }
    memcpy(buf, img + lba * 512, (size_t)n * 512);
    return 0;
}

static int wr(void *ctx, uint64_t lba, uint32_t n, const void *buf)
{
    (void)ctx;
    if (lba >= SECTORS || n > SECTORS - lba) {
        oob++;
        return -1;
    }
    memcpy(img + lba * 512, buf, (size_t)n * 512);
    writes++;
    (void)writes;
    return 0;
}

static struct fat_dev dev = { NULL, SECTORS, rd, wr, NULL };

static uint32_t count_free(struct fat32 *fs)
{
    uint32_t n = 0;
    for (uint32_t c = 2; c < fs->clusters + 2; c++) {
        uint32_t v;
        memcpy(&v, img + (uint64_t)fs->reserved * 512 + c * 4, 4);
        if ((v & 0x0FFFFFFF) == 0)
            n++;
    }
    return n;
}

static void fill(uint8_t *p, uint32_t n, uint32_t seed)
{
    for (uint32_t i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        p[i] = (uint8_t)(seed >> 16);
    }
}

TEST(format_and_mount)
{
    memset(img, 0xCC, (size_t)SECTORS * 512);
    CHECK_EQ(fat32_format(&dev, "AURORA ESP", 0x12345678, 2048), FAT_OK);
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(fs.spc, 1);
    CHECK(fs.clusters >= 65525);
    CHECK_EQ(fs.root_cluster, 2);
    CHECK(!memcmp(img + 82, "FAT32   ", 8));
    CHECK(!memcmp(img + 71, "AURORA ESP ", 11));
    CHECK_EQ(img[510], 0x55);
    CHECK(!memcmp(img, img + 6 * 512, 512)); /* backup boot sector */
    uint32_t hidden;
    memcpy(&hidden, img + 28, 4);
    CHECK_EQ(hidden, 2048);
    CHECK_EQ(count_free(&fs), fs.clusters - 1);
    /* the two FAT copies agree */
    CHECK(!memcmp(img + (uint64_t)fs.reserved * 512, img + (uint64_t)(fs.reserved + fs.fat_sectors) * 512,
                  (size_t)fs.fat_sectors * 512));
    struct fat_dev tiny = { NULL, 20000, rd, wr, NULL };
    CHECK_EQ(fat32_format(&tiny, "X", 1, 0), FAT_E_SMALL);
}

TEST(files_and_long_names)
{
    memset(img, 0, (size_t)SECTORS * 512);
    CHECK_EQ(fat32_format(&dev, "ESP", 7, 0), FAT_OK);
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(fat32_mkdir_p(&fs, "/EFI/BOOT"), FAT_OK);
    CHECK_EQ(fat32_mkdir_p(&fs, "/boot/limine"), FAT_OK);
    CHECK_EQ(fat32_mkdir_p(&fs, "/boot/aurora"), FAT_OK);
    CHECK_EQ(fat32_mkdir_p(&fs, "/EFI/BOOT"), FAT_OK); /* exists: fine */
    static uint8_t a[300000], b[3000001], back[3100000];
    fill(a, sizeof a, 1);
    fill(b, sizeof b, 2);
    const char conf[] = "timeout: 0\n";
    CHECK_EQ(fat32_write_file(&fs, "/EFI/BOOT/BOOTX64.EFI", a, sizeof a), FAT_OK);
    CHECK_EQ(fat32_write_file(&fs, "/boot/limine/limine.conf", conf, sizeof conf - 1), FAT_OK);
    CHECK_EQ(fat32_write_file(&fs, "/boot/aurora/initramfs.img", b, sizeof b), FAT_OK);
    CHECK_EQ(fat32_write_file(&fs, "/boot/aurora/initramfs-old.img", conf, 3), FAT_OK);
    CHECK_EQ(fat32_write_file(&fs, "/boot/aurora/empty", "", 0), FAT_OK);
    /* many long names force the directory to grow past one cluster */
    char name[64];
    for (int i = 0; i < 40; i++) {
        snprintf(name, sizeof name, "/boot/aurora/a-rather-long-file-name-%02d.txt", i);
        CHECK_EQ(fat32_write_file(&fs, name, name, (uint32_t)strlen(name)), FAT_OK);
    }
    CHECK_EQ(fat32_sync(&fs), FAT_OK);
    /* remount and read everything back */
    struct fat32 fs2;
    CHECK_EQ(fat32_mount(&fs2, &dev), FAT_OK);
    uint32_t len = 0;
    CHECK_EQ(fat32_read_file(&fs2, "/EFI/BOOT/BOOTX64.EFI", back, sizeof back, &len), FAT_OK);
    CHECK_EQ(len, sizeof a);
    CHECK(!memcmp(back, a, sizeof a));
    CHECK_EQ(fat32_read_file(&fs2, "/efi/boot/bootx64.efi", back, sizeof back, &len), FAT_OK); /* case-insensitive */
    CHECK_EQ(fat32_read_file(&fs2, "/boot/aurora/initramfs.img", back, sizeof back, &len), FAT_OK);
    CHECK_EQ(len, sizeof b);
    CHECK(!memcmp(back, b, sizeof b));
    CHECK_EQ(fat32_read_file(&fs2, "/boot/limine/limine.conf", back, sizeof back, &len), FAT_OK);
    CHECK_EQ(len, sizeof conf - 1);
    CHECK_EQ(fat32_read_file(&fs2, "/boot/aurora/initramfs-old.img", back, sizeof back, &len), FAT_OK);
    CHECK_EQ(len, 3);
    CHECK_EQ(fat32_read_file(&fs2, "/boot/aurora/empty", back, sizeof back, &len), FAT_OK);
    CHECK_EQ(len, 0);
    for (int i = 0; i < 40; i++) {
        snprintf(name, sizeof name, "/boot/aurora/a-rather-long-file-name-%02d.txt", i);
        CHECK_EQ(fat32_read_file(&fs2, name, back, sizeof back, &len), FAT_OK);
        CHECK_EQ(len, strlen(name));
        CHECK(!memcmp(back, name, len));
    }
    CHECK_EQ(fat32_read_file(&fs2, "/boot/aurora/missing", back, sizeof back, &len), FAT_E_NOENT);
    CHECK_EQ(fat32_read_file(&fs2, "/boot/aurora/initramfs.img", back, 10, &len), FAT_E_TOOBIG);
    CHECK_EQ(fat32_read_file(&fs2, "/nodir/x", back, sizeof back, &len), FAT_E_NOENT);
    CHECK_EQ(fat32_write_file(&fs2, "/EFI/BOOT/BOOTX64.EFI/x", a, 1), FAT_E_EXIST);
    CHECK_EQ(fat32_write_file(&fs2, "/EFI/bad:name", a, 1), FAT_E_NAME);
    /* the free count matches the FAT and FSInfo */
    uint32_t used = 1 + 5 + (sizeof a + 511) / 512 + 1 + (sizeof b + 511) / 512 + 1 + 40;
    uint32_t free_fat = count_free(&fs2);
    CHECK(free_fat <= fs2.clusters - used);
    CHECK(free_fat >= fs2.clusters - used - 16); /* /boot/aurora grows to ~13 clusters (200 slots) */
    uint32_t fsi_free;
    memcpy(&fsi_free, img + 512 + 488, 4);
    CHECK_EQ(fsi_free, free_fat);
}

TEST(replace_frees_old_clusters)
{
    memset(img, 0, (size_t)SECTORS * 512);
    CHECK_EQ(fat32_format(&dev, "ESP", 7, 0), FAT_OK);
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    static uint8_t a[200000], back[200000];
    fill(a, sizeof a, 3);
    CHECK_EQ(fat32_write_file(&fs, "/kernel.elf", a, sizeof a), FAT_OK);
    CHECK_EQ(fat32_sync(&fs), FAT_OK);
    uint32_t f1 = count_free(&fs);
    fill(a, sizeof a, 4);
    CHECK_EQ(fat32_write_file(&fs, "/kernel.elf", a, 1000), FAT_OK);
    CHECK_EQ(fat32_sync(&fs), FAT_OK);
    CHECK_EQ(count_free(&fs), f1 + (sizeof a + 511) / 512 - 2);
    uint32_t len;
    CHECK_EQ(fat32_read_file(&fs, "/kernel.elf", back, sizeof back, &len), FAT_OK);
    CHECK_EQ(len, 1000);
    CHECK(!memcmp(back, a, 1000));
}

TEST(mount_refuses_other_data)
{
    memset(img, 0, (size_t)SECTORS * 512);
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_E_NOFS);
    img[510] = 0x55;
    img[511] = 0xAA;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_E_NOFS);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* Regression for the fat32 fuzz finding (merge 0.8+0.9): a damaged FAT
 * whose chain leads to a cluster number past the end of the volume made
 * mkdir/write follow it: cache_load read (and fat_set would write) a
 * "FAT sector" far outside the FAT, and directory walks read data sectors
 * off the end of the volume. Now every cluster number from the disk is
 * range-checked, and the operations fail with FAT_E_IO instead. */
TEST(damaged_chain_stays_inside_volume)
{
    memset(img, 0, (size_t)SECTORS * 512);
    CHECK_EQ(fat32_format(&dev, "AURORA", 1, 0), FAT_OK);
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(fat32_mkdir_p(&fs, "/EFI/BOOT"), FAT_OK);
    CHECK_EQ(fat32_sync(&fs), FAT_OK);
    oob = 0;
    /* Root directory (cluster 2) chains to 0x0FFFFFF0: neither a valid
     * cluster nor end-of-chain. */
    put32(img + (uint64_t)fs.reserved * 512 + 2 * 4, 0x0FFFFFF0u);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    uint8_t buf[600];
    uint32_t len;
    for (int i = 0; i < 40; i++) { /* fill the root's first cluster, then force an extension */
        char name[40];
        snprintf(name, sizeof name, "/a rather long file name number %d.txt", i);
        (void)fat32_write_file(&fs, name, buf, 10);
    }
    (void)fat32_mkdir_p(&fs, "/new/dir");
    (void)fat32_read_file(&fs, "/EFI/BOOT/none", buf, sizeof buf, &len);
    (void)fat32_sync(&fs);
    CHECK_EQ(oob, 0u);
    /* A directory entry whose first cluster is past the volume. */
    memset(img, 0, (size_t)SECTORS * 512);
    CHECK_EQ(fat32_format(&dev, "AURORA", 1, 0), FAT_OK);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(fat32_mkdir_p(&fs, "/EFI"), FAT_OK);
    CHECK_EQ(fat32_write_file(&fs, "/EFI/F.TXT", buf, 100), FAT_OK);
    CHECK_EQ(fat32_sync(&fs), FAT_OK);
    uint8_t *root = img + (uint64_t)fs.data_start * 512;
    int patched = 0;
    for (int off = 0; off < 512; off += 32)
        if (!memcmp(root + off, "EFI        ", 11)) {
            root[off + 20] = 0xF0; /* high word of the first cluster */
            root[off + 21] = 0x0F;
            patched = 1;
        }
    CHECK(patched);
    oob = 0;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK(fat32_read_file(&fs, "/EFI/F.TXT", buf, sizeof buf, &len) != FAT_OK);
    CHECK(fat32_write_file(&fs, "/EFI/G.TXT", buf, 100) != FAT_OK);
    CHECK(fat32_mkdir_p(&fs, "/EFI/BOOT") != FAT_OK);
    CHECK_EQ(oob, 0u);
}

/* Layout fields that overflow or point outside the volume are refused at
 * mount (fuzz finding class, merge 0.8+0.9). */
TEST(mount_checks_layout)
{
    memset(img, 0, (size_t)SECTORS * 512);
    CHECK_EQ(fat32_format(&dev, "AURORA", 1, 0), FAT_OK);
    struct fat32 fs;
    uint8_t save[512];
    memcpy(save, img, 512);
    /* nfats * fat_sectors wraps 32 bits */
    img[16] = 0x80;
    put32(img + 36, 0x02000001u);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_E_NOFS);
    memcpy(img, save, 512);
    /* FAT too small for the cluster count */
    put32(img + 36, 16);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_E_NOFS);
    memcpy(img, save, 512);
    /* root cluster past the end */
    put32(img + 44, 0x0FFFFFF0u);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_E_NOFS);
    memcpy(img, save, 512);
    /* FSInfo sector outside the reserved area: mounted, FSInfo ignored */
    img[48] = 0xFF;
    img[49] = 0xFF;
    oob = 0;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(fs.fsinfo_sec, 0u);
    CHECK_EQ(fat32_sync(&fs), FAT_OK);
    CHECK_EQ(oob, 0u);
    memcpy(img, save, 512);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(fs.fsinfo_sec, 1u);
    CHECK_EQ(fs.fsinfo_backup, 7u);
}

void run_tests(void)
{
    img = calloc(SECTORS, 512);
    RUN(format_and_mount);
    RUN(files_and_long_names);
    RUN(replace_frees_old_clusters);
    RUN(mount_refuses_other_data);
    RUN(damaged_chain_stays_inside_volume);
    RUN(mount_checks_layout);
    free(img);
}
