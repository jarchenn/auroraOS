/* install: puts Aurora on a disk (0.8f).
 *
 *   install --list
 *   install --yes DISK
 *
 * DISK is a whole disk from /dev/disks (e.g. nvme0). The installer writes a
 * new GPT with
 *   1. an EFI system partition (64 MiB, FAT32) holding Limine's
 *      BOOTX64.EFI, limine.conf, the running kernel and its initramfs;
 *   2. an Aurora partition (the rest) whose first 64 KiB are zeroed, so the
 *      kernel formats PFS there on the first boot and keeps /home on it.
 * Everything on DISK is lost. The disk the system booted from is refused,
 * as are partitions, read-only disks and disks smaller than 128 MiB.
 * Afterwards the files are read back from the new FAT32 volume and
 * compared. */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "fs/gpt.h"
#include "fs/fat32.h"

#define ESP_FIRST 2048ull
#define ESP_SECTORS (64ull * 2048) /* 64 MiB */
#define MIN_SECTORS (128ull * 2048)

static int disk = -1;
static uint64_t esp_first;

static int raw_read(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    uint64_t base = (uint64_t)(uintptr_t)ctx;
    if (lseek(disk, (off_t)((base + lba) * 512), SEEK_SET) < 0)
        return -1;
    return read(disk, buf, n * 512) == (ssize_t)(n * 512) ? 0 : -1;
}

static int raw_write(void *ctx, uint64_t lba, uint32_t n, const void *buf)
{
    uint64_t base = (uint64_t)(uintptr_t)ctx;
    if (lseek(disk, (off_t)((base + lba) * 512), SEEK_SET) < 0)
        return -1;
    return write(disk, buf, n * 512) == (ssize_t)(n * 512) ? 0 : -1;
}

static uint8_t *slurp(const char *path, uint32_t *len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "install: %s: %s\n", path, strerror(errno));
        return NULL;
    }
    off_t size = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);
    if (size <= 0 || size > (64 << 20)) {
        fprintf(stderr, "install: %s: unexpected size %lld\n", path, (long long)size);
        close(fd);
        return NULL;
    }
    uint8_t *b = malloc((size_t)size);
    size_t got = 0;
    while (b && got < (size_t)size) {
        ssize_t n = read(fd, b + got, (size_t)size - got);
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    close(fd);
    if (!b || got != (size_t)size) {
        fprintf(stderr, "install: %s: short read\n", path);
        free(b);
        return NULL;
    }
    *len = (uint32_t)size;
    return b;
}

static void random_guid(uint8_t g[16])
{
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0 || read(fd, g, 16) != 16)
        for (int i = 0; i < 16; i++)
            g[i] = (uint8_t)(rand() >> 7);
    if (fd >= 0)
        close(fd);
    g[7] = (uint8_t)((g[7] & 0x0F) | 0x40); /* version 4 */
    g[8] = (uint8_t)((g[8] & 0x3F) | 0x80);
}

static int list(void)
{
    int fd = open("/dev/disks", O_RDONLY);
    if (fd < 0) {
        perror("/dev/disks");
        return 1;
    }
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n < 0)
        return 1;
    buf[n] = 0;
    printf("name sectors parent type model\n%s", buf);
    return 0;
}

/* Is any partition of `name` the one the kernel was loaded from? */
static bool is_boot_disk(const char *name)
{
    int fd = open("/dev/disks", O_RDONLY);
    if (fd < 0)
        return false;
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0)
        return false;
    buf[n] = 0;
    for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        char part[32], parent[32];
        if (sscanf(line, "%31s %*s %31s", part, parent) != 2 || strcmp(parent, name))
            continue;
        char path[64];
        snprintf(path, sizeof path, "/dev/disk/%s", part);
        int pf = open(path, O_RDONLY);
        if (pf < 0)
            continue;
        struct aurora_blkinfo bi;
        bool boot = ioctl(pf, AURORA_BLK_GETINFO, &bi) == 0 && (bi.flags & 8);
        close(pf);
        if (boot)
            return true;
    }
    return false;
}

static const char LIMINE_CONF[] =
    "# Written by the Aurora installer\n"
    "timeout: 1\n"
    "interface_branding: Aurora OS\n"
    "\n"
    "/Aurora OS (installed)\n"
    "    protocol: limine\n"
    "    path: boot():/boot/aurora/kernel.elf\n"
    "    module_path: boot():/boot/aurora/initramfs.img\n"
    "    module_string: initramfs\n"
    "    resolution: 1024x768x32\n";

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--list"))
        return list();
    if (argc != 3 || strcmp(argv[1], "--yes")) {
        fprintf(stderr, "usage: install --list | install --yes DISK   (erases DISK)\n");
        return 2;
    }
    const char *name = argv[2];
    char path[64];
    snprintf(path, sizeof path, "/dev/disk/%s", name);
    disk = open(path, O_RDWR);
    if (disk < 0) {
        fprintf(stderr, "install: %s: %s\n", path, strerror(errno));
        return 1;
    }
    struct aurora_blkinfo bi;
    if (ioctl(disk, AURORA_BLK_GETINFO, &bi) < 0) {
        perror("install: GETINFO");
        return 1;
    }
    if (bi.flags & 4) {
        fprintf(stderr, "install: %s is a partition; name a whole disk\n", name);
        return 1;
    }
    if (bi.flags & 1) {
        fprintf(stderr, "install: %s is read-only\n", name);
        return 1;
    }
    if (bi.sectors < MIN_SECTORS) {
        fprintf(stderr, "install: %s has %llu MiB; at least 128 MiB are needed\n", name,
                (unsigned long long)(bi.sectors / 2048));
        return 1;
    }
    if (is_boot_disk(name)) {
        fprintf(stderr, "install: %s holds the running system; refusing\n", name);
        return 1;
    }
    uint32_t klen, ilen, elen;
    uint8_t *kernel = slurp("/dev/boot/kernel", &klen);
    uint8_t *initrd = slurp("/dev/boot/initramfs", &ilen);
    uint8_t *efi = slurp("/system/boot/BOOTX64.EFI", &elen);
    if (!kernel || !initrd || !efi)
        return 1;
    printf("install: target %s (%s, %llu MiB); kernel %u B, initramfs %u B, loader %u B\n", name, bi.model,
           (unsigned long long)(bi.sectors / 2048), klen, ilen, elen);

    /* 1. Partition table */
    uint64_t os_first = ESP_FIRST + ESP_SECTORS;
    uint64_t last_usable = bi.sectors - 34;
    uint64_t os_last = ((last_usable + 1) & ~7ull) - 1; /* whole 4 KiB blocks */
    struct gpt_part parts[2];
    memset(parts, 0, sizeof parts);
    memcpy(parts[0].type, GPT_TYPE_ESP, 16);
    random_guid(parts[0].guid);
    parts[0].first_lba = ESP_FIRST;
    parts[0].last_lba = ESP_FIRST + ESP_SECTORS - 1;
    strcpy(parts[0].name, "EFI system partition");
    memcpy(parts[1].type, GPT_TYPE_AURORA, 16);
    random_guid(parts[1].guid);
    parts[1].first_lba = os_first;
    parts[1].last_lba = os_last;
    strcpy(parts[1].name, "Aurora");
    uint8_t dguid[16];
    random_guid(dguid);
    static uint8_t primary[34 * 512], backup[33 * 512];
    if (gpt_build(bi.sectors, dguid, parts, 2, primary, backup) != GPT_OK) {
        fprintf(stderr, "install: cannot lay out the partition table\n");
        return 1;
    }
    if (raw_write(0, 0, 34, primary) || raw_write(0, bi.sectors - 33, 33, backup)) {
        perror("install: writing the partition table");
        return 1;
    }
    printf("install: GPT written: ESP LBA %llu-%llu, Aurora LBA %llu-%llu\n", (unsigned long long)parts[0].first_lba,
           (unsigned long long)parts[0].last_lba, (unsigned long long)os_first, (unsigned long long)os_last);

    /* 2. EFI system partition */
    esp_first = ESP_FIRST;
    struct fat_dev fd = { (void *)(uintptr_t)esp_first, ESP_SECTORS, raw_read, raw_write };
    uint32_t volid;
    memcpy(&volid, dguid, 4);
    int r = fat32_format(&fd, "AURORA ESP", volid, (uint32_t)esp_first);
    struct fat32 fs;
    if (r || (r = fat32_mount(&fs, &fd))) {
        fprintf(stderr, "install: FAT32 format failed (%d)\n", r);
        return 1;
    }
    struct {
        const char *path;
        const void *data;
        uint32_t len;
    } files[] = {
        { "/EFI/BOOT/BOOTX64.EFI", efi, elen },
        { "/boot/limine/limine.conf", LIMINE_CONF, (uint32_t)sizeof LIMINE_CONF - 1 },
        { "/boot/aurora/kernel.elf", kernel, klen },
        { "/boot/aurora/initramfs.img", initrd, ilen },
    };
    if ((r = fat32_mkdir_p(&fs, "/EFI/BOOT")) || (r = fat32_mkdir_p(&fs, "/boot/limine")) ||
        (r = fat32_mkdir_p(&fs, "/boot/aurora"))) {
        fprintf(stderr, "install: creating directories failed (%d)\n", r);
        return 1;
    }
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        if ((r = fat32_write_file(&fs, files[i].path, files[i].data, files[i].len))) {
            fprintf(stderr, "install: writing %s failed (%d)\n", files[i].path, r);
            return 1;
        }
        printf("install: wrote %s (%u bytes)\n", files[i].path, files[i].len);
    }
    if ((r = fat32_sync(&fs))) {
        fprintf(stderr, "install: FAT32 sync failed (%d)\n", r);
        return 1;
    }

    /* 3. Aurora partition: blank, formatted by the kernel on first boot. */
    static uint8_t zero[64 * 1024];
    if (raw_write(0, os_first, sizeof zero / 512, zero)) {
        perror("install: clearing the Aurora partition");
        return 1;
    }
    if (ioctl(disk, AURORA_BLK_FLUSH, 0) < 0) {
        perror("install: flush");
        return 1;
    }

    /* 4. Verify: read every file back through a fresh mount. */
    struct fat32 vfs;
    uint32_t crc_all = 0;
    if (fat32_mount(&vfs, &fd)) {
        fprintf(stderr, "install: the new ESP does not mount\n");
        return 1;
    }
    uint8_t *back = malloc(klen > ilen ? (klen > elen ? klen : elen) : (ilen > elen ? ilen : elen));
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        uint32_t got = 0;
        if (fat32_read_file(&vfs, files[i].path, back, 64u << 20, &got) || got != files[i].len ||
            memcmp(back, files[i].data, got)) {
            fprintf(stderr, "install: verification of %s failed\n", files[i].path);
            return 1;
        }
        crc_all = crc32_update(crc_all, back, got);
    }
    ioctl(disk, AURORA_BLK_RESCAN, 0);
    close(disk);
    printf("install: done; %s now boots Aurora (files verified, crc %08x)\n", name, crc_all);
    aurora_test_event("INSTALL ok=1 disk=%s esp_first=%llu os_first=%llu os_sectors=%llu crc=%08x", name,
                      (unsigned long long)ESP_FIRST, (unsigned long long)os_first,
                      (unsigned long long)(os_last - os_first + 1), crc_all);
    return 0;
}
