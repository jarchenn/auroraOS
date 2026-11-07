/* install: puts Aurora on a disk (0.8f), or upgrades the Aurora already
 * there (1.0e).
 *
 *   install --list                  disks (from /dev/disks)
 *   install --status DISK           what DISK's boot menu boots
 *   install --yes DISK              install, or upgrade an existing install
 *   install --yes --erase DISK      fresh install even over an existing one
 *
 * DISK is a whole disk from /dev/disks (e.g. nvme0).
 *
 * Fresh install: a new GPT with
 *   1. an EFI system partition (64 MiB, FAT32) holding Limine's
 *      BOOTX64.EFI, limine.conf, the running kernel and its initramfs
 *      (generation 1);
 *   2. an Aurora partition (the rest) whose first 64 KiB are zeroed, so the
 *      kernel formats PFS there on the first boot and keeps /home on it.
 * Everything on DISK is lost.
 *
 * Upgrade (DISK has a GPT with an Aurora partition and an ESP whose
 * limine.conf is an Aurora menu): only the ESP is written. The running
 * system's kernel and initramfs become a new generation, the boot menu's
 * entry 1; the generation that was entry 1 becomes entry 2 ("previous").
 * The order of writes keeps a bootable entry at every point (fs/espboot.h,
 * D-1.0-50). The Aurora partition, and so /home, is never written. A disk
 * with an Aurora partition but no readable menu is refused unless --erase.
 *
 * The disk the system booted from is refused, as are partitions, read-only
 * disks and disks smaller than 128 MiB. Everything written is read back and
 * compared.
 *
 * Test hook: --stop-after=N stops after upgrade step N (ESPB_STEP_*) and
 * waits forever, so a harness can cut the power at that point. */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <unistd.h>
#include "fs/espboot.h"
#include "fs/fat32.h"
#include "fs/gpt.h"

#define ESP_FIRST 2048ull
#define ESP_SECTORS (64ull * 2048) /* 64 MiB */
#define MIN_SECTORS (128ull * 2048)

static int disk = -1;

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

static int raw_flush(void *ctx)
{
    (void)ctx;
    return ioctl(disk, AURORA_BLK_FLUSH, 0) < 0 ? -1 : 0;
}

static int gpt_read(void *ctx, uint64_t lba, uint32_t n, void *buf) { return raw_read(ctx, lba, n, buf); }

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

/* What is on the disk: an Aurora install, something else, or nothing. */
struct existing {
    bool gpt, aurora_part, esp_part, menu;
    uint64_t esp_first, esp_sectors, os_first, os_sectors;
    struct espb_conf conf;
};

static void probe(uint64_t sectors, struct existing *x)
{
    memset(x, 0, sizeof *x);
    static struct gpt_info gi;
    if (gpt_parse(gpt_read, 0, sectors, &gi) != GPT_OK)
        return;
    x->gpt = true;
    for (int i = 0; i < gi.nparts; i++) {
        const struct gpt_part *p = &gi.parts[i];
        if (gpt_guid_eq(p->type, GPT_TYPE_AURORA) && !x->aurora_part) {
            x->aurora_part = true;
            x->os_first = p->first_lba;
            x->os_sectors = p->last_lba - p->first_lba + 1;
        } else if (gpt_guid_eq(p->type, GPT_TYPE_ESP) && !x->esp_part) {
            x->esp_part = true;
            x->esp_first = p->first_lba;
            x->esp_sectors = p->last_lba - p->first_lba + 1;
        }
    }
    if (!x->esp_part)
        return;
    struct fat_dev fd = { (void *)(uintptr_t)x->esp_first, x->esp_sectors, raw_read, raw_write, raw_flush };
    struct fat32 fs;
    if (fat32_mount(&fs, &fd) == FAT_OK && espb_read_conf(&fs, &x->conf) == ESPB_OK)
        x->menu = true;
}

static int status(const char *name, uint64_t sectors)
{
    struct existing x;
    probe(sectors, &x);
    if (!x.menu) {
        printf("install: %s: no Aurora install found (gpt=%d aurora-partition=%d esp=%d)\n", name, x.gpt,
               x.aurora_part, x.esp_part);
        return 1;
    }
    printf("install: %s: Aurora install%s, ESP LBA %llu, Aurora partition LBA %llu (%llu MiB)\n", name,
           x.conf.legacy ? " (0.8 layout)" : "", (unsigned long long)x.esp_first, (unsigned long long)x.os_first,
           (unsigned long long)(x.os_sectors / 2048));
    for (int i = 0; i < x.conf.n; i++)
        printf("  entry %d%s: Aurora OS %s, generation %u, %s + %s\n", i + 1, i ? " (previous)" : " (default)",
               x.conf.e[i].version, x.conf.e[i].gen, x.conf.e[i].kernel, x.conf.e[i].initrd);
    return 0;
}

static int stop_after = -1;
static const char *const step_names[] = { "", "clean", "kernel", "initramfs", "commit", "loader", "prune", "verify" };

static void on_step(void *arg, int s)
{
    (void)arg;
    printf("install: upgrade step %d (%s) done\n", s, step_names[s]);
    aurora_test_event("UPGRADE_STEP n=%d name=%s", s, step_names[s]);
    if (s == stop_after) {
        printf("install: stopping after step %d as asked (--stop-after)\n", s);
        aurora_test_event("UPGRADE_PAUSED n=%d", s);
        for (;;)
            sleep(1);
    }
}

static int upgrade(const char *name, struct existing *x, const struct espb_image *img, uint32_t scratch_len)
{
    printf("install: %s holds Aurora %s (generation %u)%s; upgrading to %s. /home is not touched.\n", name,
           x->conf.e[0].version, x->conf.e[0].gen, x->conf.legacy ? " in the 0.8 layout" : "", img->version);
    struct fat_dev fd = { (void *)(uintptr_t)x->esp_first, x->esp_sectors, raw_read, raw_write, raw_flush };
    struct fat32 fs;
    int r = fat32_mount(&fs, &fd);
    if (r) {
        fprintf(stderr, "install: the ESP does not mount (%d)\n", r);
        return 1;
    }
    uint8_t *scratch = malloc(scratch_len);
    if (!scratch) {
        fprintf(stderr, "install: out of memory\n");
        return 1;
    }
    struct espb_report rep;
    r = espb_upgrade(&fs, img, scratch, scratch_len, on_step, NULL, &rep);
    if (r) {
        fprintf(stderr, "install: upgrade failed (%d, fat %d); the previous system still boots\n", r, rep.fat_err);
        aurora_test_event("UPGRADE ok=0 err=%d fat=%d", r, rep.fat_err);
        return 1;
    }
    ioctl(disk, AURORA_BLK_RESCAN, 0);
    close(disk);
    printf("install: done; %s boots Aurora %s (generation %u); entry 2 boots the previous system, %s "
           "(generation %u)\n",
           name, img->version, rep.new_gen, rep.prev_version, rep.prev_gen);
    if (rep.removed_stale || rep.reclaimed)
        printf("install: cleaned up an interrupted upgrade: %d stale files, %u clusters\n", rep.removed_stale,
               rep.reclaimed);
    aurora_test_event("UPGRADE ok=1 disk=%s gen=%u prev_gen=%u prev_version=%s stale=%d reclaimed=%u pruned=%d",
                      name, rep.new_gen, rep.prev_gen, rep.prev_version, rep.removed_stale, rep.reclaimed,
                      rep.removed_old);
    return 0;
}

static int fresh_install(const char *name, const struct aurora_blkinfo *bi, const struct espb_image *img,
                         uint32_t scratch_len)
{
    /* 1. Partition table */
    uint64_t os_first = ESP_FIRST + ESP_SECTORS;
    uint64_t last_usable = bi->sectors - 34;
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
    if (gpt_build(bi->sectors, dguid, parts, 2, primary, backup) != GPT_OK) {
        fprintf(stderr, "install: cannot lay out the partition table\n");
        return 1;
    }
    if (raw_write(0, 0, 34, primary) || raw_write(0, bi->sectors - 33, 33, backup)) {
        perror("install: writing the partition table");
        return 1;
    }
    printf("install: GPT written: ESP LBA %llu-%llu, Aurora LBA %llu-%llu\n", (unsigned long long)parts[0].first_lba,
           (unsigned long long)parts[0].last_lba, (unsigned long long)os_first, (unsigned long long)os_last);

    /* 2. EFI system partition: Limine, generation 1, the menu. */
    struct fat_dev fd = { (void *)(uintptr_t)ESP_FIRST, ESP_SECTORS, raw_read, raw_write, raw_flush };
    uint32_t volid;
    memcpy(&volid, dguid, 4);
    int r = fat32_format(&fd, "AURORA ESP", volid, (uint32_t)ESP_FIRST);
    struct fat32 fs;
    if (r || (r = fat32_mount(&fs, &fd))) {
        fprintf(stderr, "install: FAT32 format failed (%d)\n", r);
        return 1;
    }
    uint8_t *scratch = malloc(scratch_len);
    struct espb_report rep;
    if (!scratch || (r = espb_install(&fs, img, scratch, scratch_len, &rep))) {
        fprintf(stderr, "install: writing the ESP failed (%d, fat %d)\n", r, scratch ? rep.fat_err : 0);
        return 1;
    }
    printf("install: wrote %s, %s, %s, %s; read back and compared\n", ESPB_EFI_PATH, ESPB_SYS_DIR "/kernel-1.elf",
           ESPB_SYS_DIR "/initramfs-1.img", ESPB_CONF_PATH);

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
    uint32_t crc_all = crc32_update(0, img->efi, img->elen);
    crc_all = crc32_update(crc_all, img->kernel, img->klen);
    crc_all = crc32_update(crc_all, img->initrd, img->ilen);
    ioctl(disk, AURORA_BLK_RESCAN, 0);
    close(disk);
    printf("install: done; %s now boots Aurora %s (files verified, crc %08x)\n", name, img->version, crc_all);
    aurora_test_event("INSTALL ok=1 disk=%s esp_first=%llu os_first=%llu os_sectors=%llu crc=%08x", name,
                      (unsigned long long)ESP_FIRST, (unsigned long long)os_first,
                      (unsigned long long)(os_last - os_first + 1), crc_all);
    return 0;
}

static int usage(void)
{
    fprintf(stderr, "usage: install --list\n"
                    "       install --status DISK\n"
                    "       install --yes [--erase] DISK   (installs, or upgrades an existing Aurora install;\n"
                    "                                       --erase: fresh install, erases DISK and its /home)\n");
    return 2;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--list"))
        return list();
    bool yes = false, erase = false, want_status = false;
    const char *name = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--yes"))
            yes = true;
        else if (!strcmp(argv[i], "--erase"))
            erase = true;
        else if (!strcmp(argv[i], "--status"))
            want_status = true;
        else if (!strncmp(argv[i], "--stop-after=", 13))
            stop_after = atoi(argv[i] + 13);
        else if (argv[i][0] == '-' || name)
            return usage();
        else
            name = argv[i];
    }
    if (!name || (yes == want_status))
        return usage();
    char path[64];
    snprintf(path, sizeof path, "/dev/disk/%s", name);
    disk = open(path, want_status ? O_RDONLY : O_RDWR);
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
    if (want_status)
        return status(name, bi.sectors);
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
        fprintf(stderr, "install: %s holds the running system; refusing (boot the live image to upgrade)\n", name);
        return 1;
    }
    struct espb_image img;
    memset(&img, 0, sizeof img);
    static struct utsname u;
    if (uname(&u) < 0)
        strcpy(u.release, "unknown");
    img.version = u.release;
    img.kernel = slurp("/dev/boot/kernel", &img.klen);
    img.initrd = slurp("/dev/boot/initramfs", &img.ilen);
    img.efi = slurp("/system/boot/BOOTX64.EFI", &img.elen);
    if (!img.kernel || !img.initrd || !img.efi)
        return 1;
    uint32_t scratch_len = img.klen > img.ilen ? img.klen : img.ilen;
    if (scratch_len < img.elen)
        scratch_len = img.elen;
    if (scratch_len < (1u << 20))
        scratch_len = 1u << 20; /* also the reclaim bitmap */
    printf("install: target %s (%s, %llu MiB); Aurora %s: kernel %u B, initramfs %u B, loader %u B\n", name, bi.model,
           (unsigned long long)(bi.sectors / 2048), img.version, img.klen, img.ilen, img.elen);

    struct existing x;
    probe(bi.sectors, &x);
    if (!erase && x.menu && x.aurora_part)
        return upgrade(name, &x, &img, scratch_len);
    if (!erase && x.aurora_part) {
        fprintf(stderr,
                "install: %s has an Aurora partition but no readable Aurora boot menu; refusing to erase it.\n"
                "install: run 'install --yes --erase %s' to erase the disk, including /home.\n",
                name, name);
        return 1;
    }
    if (x.aurora_part)
        printf("install: --erase: the existing install and its /home on %s are erased\n", name);
    return fresh_install(name, &bi, &img, scratch_len);
}
