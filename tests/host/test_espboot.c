/* Installed-system ESP (kernel/fs/espboot.c, 1.0e): boot menu parse and
 * render, fresh install, upgrade, the 0.8 layout, and a simulated power cut
 * after every single sector write of an upgrade. After each cut the ESP
 * must mount, the menu must parse, every entry must boot complete files of
 * the version it names, and re-running the upgrade must finish and leave
 * no lost clusters. */
#include "harness.h"
#include "fs/espboot.h"
#include "fs/fat32.h"
#include <stdlib.h>

const char *t_suite = "espboot";

#define SECTORS (40 * 2048) /* 40 MiB: just above the FAT32 minimum */
static uint8_t *img;
static long budget = -1; /* writes left before the "power cut"; -1 = unlimited */
static long writes;
static bool dead; /* a write was refused: the "power" is off until reset */

/* Undo log, so each cut point starts from the same image cheaply. */
struct undo {
    uint64_t lba;
    uint8_t old[512];
};
static struct undo *ulog;
static size_t ulen, ucap;
static bool logging;

static int rd(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    if (lba + n > SECTORS) {
        fprintf(stderr, "    read beyond the image: lba %llu\n", (unsigned long long)lba);
        return -1;
    }
    memcpy(buf, img + lba * 512, (size_t)n * 512);
    return 0;
}

static int wr(void *ctx, uint64_t lba, uint32_t n, const void *buf)
{
    (void)ctx;
    if (lba + n > SECTORS)
        return -1;
    for (uint32_t i = 0; i < n; i++) {
        if (budget == 0) {
            dead = true;
            return -1; /* power is gone: nothing more reaches the disk */
        }
        if (budget > 0)
            budget--;
        if (logging) {
            if (ulen == ucap) {
                ucap = ucap ? ucap * 2 : 1024;
                ulog = realloc(ulog, ucap * sizeof *ulog);
            }
            ulog[ulen].lba = lba + i;
            memcpy(ulog[ulen].old, img + (lba + i) * 512, 512);
            ulen++;
        }
        memcpy(img + (lba + i) * 512, (const uint8_t *)buf + (size_t)i * 512, 512);
        writes++;
    }
    return 0;
}

static int fl(void *ctx)
{
    (void)ctx;
    return dead ? -1 : 0;
}

static struct fat_dev dev = { NULL, SECTORS, rd, wr, fl };

static void rollback(void)
{
    while (ulen) {
        ulen--;
        memcpy(img + ulog[ulen].lba * 512, ulog[ulen].old, 512);
    }
}

static void fill(uint8_t *p, uint32_t n, uint32_t seed)
{
    for (uint32_t i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        p[i] = (uint8_t)(seed >> 16);
    }
}

/* Two "systems": A (installed) and B (the upgrade). */
static uint8_t ka[30000], ia[47000], ea[9000], kb[31000], ib[45500], eb[9100];
static const struct espb_image A = { ka, ia, ea, sizeof ka, sizeof ia, sizeof ea, "1.0.0" };
static const struct espb_image B = { kb, ib, eb, sizeof kb, sizeof ib, sizeof eb, "1.0.0+b" };
static uint8_t scratch[1 << 20];

static const struct espb_image *image_of(const char *version)
{
    if (!strcmp(version, A.version))
        return &A;
    if (!strcmp(version, B.version))
        return &B;
    return NULL;
}

static bool file_is(struct fat32 *fs, const char *path, const uint8_t *want, uint32_t len)
{
    static uint8_t back[1 << 17];
    uint32_t got = 0;
    return fat32_read_file(fs, path, back, sizeof back, &got) == FAT_OK && got == len && !memcmp(back, want, len);
}

static void fresh(const struct espb_image *im)
{
    memset(img, 0, (size_t)SECTORS * 512);
    budget = -1, dead = false;
    CHECK_EQ(fat32_format(&dev, "AURORA ESP", 1, 2048), FAT_OK);
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    struct espb_report rep;
    CHECK_EQ(espb_install(&fs, im, scratch, sizeof scratch, &rep), ESPB_OK);
    CHECK_EQ(rep.new_gen, 1);
}

static int count_sys(void *arg, const char *name, bool is_dir, uint32_t size)
{
    (void)name;
    (void)size;
    if (!is_dir)
        (*(int *)arg)++;
    return 0;
}

static int sys_files(struct fat32 *fs)
{
    int n = 0;
    CHECK_EQ(fat32_list(fs, ESPB_SYS_DIR, count_sys, &n), FAT_OK);
    return n;
}

TEST(parse_and_render)
{
    struct espb_conf c, back;
    memset(&c, 0, sizeof c);
    c.n = 2;
    c.e[0] = (struct espb_entry){ 7, "1.0.0+tag", "/boot/aurora/kernel-7.elf", "/boot/aurora/initramfs-7.img" };
    c.e[1] = (struct espb_entry){ 6, "1.0.0", "/boot/aurora/kernel-6.elf", "/boot/aurora/initramfs-6.img" };
    char text[ESPB_CONF_MAX];
    uint32_t n = espb_render(&c, text, sizeof text);
    CHECK(n > 0);
    CHECK_EQ(espb_parse(text, n, &back), ESPB_OK);
    CHECK_EQ(back.n, 2);
    CHECK(!back.legacy);
    CHECK_EQ(back.e[0].gen, 7);
    CHECK_STR(back.e[0].version, "1.0.0+tag");
    CHECK_STR(back.e[1].kernel, "/boot/aurora/kernel-6.elf");
    CHECK_STR(back.e[1].initrd, "/boot/aurora/initramfs-6.img");
    text[n] = 0;
    CHECK(strstr(text, "default_entry: 1\n") != NULL);
    CHECK(strstr(text, "/Aurora OS 1.0.0 (previous)\n") != NULL);
    CHECK(strstr(text, "path: boot():/boot/aurora/kernel-7.elf\n") != NULL);
    CHECK_EQ(espb_render(&c, text, 100), 0); /* too small */

    /* The 0.8 installer's menu. */
    const char *old = "# Written by the Aurora installer\ntimeout: 1\ninterface_branding: Aurora OS\n\n"
                      "/Aurora OS (installed)\n    protocol: limine\n    path: boot():/boot/aurora/kernel.elf\n"
                      "    module_path: boot():/boot/aurora/initramfs.img\n    module_string: initramfs\n";
    CHECK_EQ(espb_parse(old, (uint32_t)strlen(old), &back), ESPB_OK);
    CHECK(back.legacy);
    CHECK_EQ(back.n, 1);
    CHECK_EQ(back.e[0].gen, 0);
    CHECK_STR(back.e[0].kernel, "/boot/aurora/kernel.elf");
    CHECK_STR(back.e[0].initrd, "/boot/aurora/initramfs.img");

    /* Not Aurora, damaged Aurora lines. */
    const char *other = "timeout: 5\n/Other OS\n    protocol: linux\n    path: boot():/vmlinuz\n";
    CHECK_EQ(espb_parse(other, (uint32_t)strlen(other), &back), ESPB_E_NOCONF);
    const char *bad = "# aurora-entry: gen=x version=1 kernel=/k initramfs=/i\n/Aurora OS\n";
    CHECK_EQ(espb_parse(bad, (uint32_t)strlen(bad), &back), ESPB_E_NOCONF);
    const char *rel = "# aurora-entry: gen=1 version=1 kernel=k initramfs=/i\n";
    CHECK_EQ(espb_parse(rel, (uint32_t)strlen(rel), &back), ESPB_E_NOCONF);
    CHECK_EQ(espb_parse("", 0, &back), ESPB_E_NOCONF);
}

TEST(install_then_upgrades)
{
    fresh(&A);
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    struct espb_conf c;
    CHECK_EQ(espb_read_conf(&fs, &c), ESPB_OK);
    CHECK_EQ(c.n, 1);
    CHECK(file_is(&fs, c.e[0].kernel, ka, sizeof ka));
    CHECK(file_is(&fs, ESPB_EFI_PATH, ea, sizeof ea));

    struct espb_report rep;
    CHECK_EQ(espb_upgrade(&fs, &B, scratch, sizeof scratch, NULL, NULL, &rep), ESPB_OK);
    CHECK_EQ(rep.new_gen, 2);
    CHECK_EQ(rep.prev_gen, 1);
    CHECK_STR(rep.prev_version, "1.0.0");
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(espb_read_conf(&fs, &c), ESPB_OK);
    CHECK_EQ(c.n, 2);
    CHECK_STR(c.e[0].version, "1.0.0+b");
    CHECK_STR(c.e[1].version, "1.0.0");
    CHECK(file_is(&fs, c.e[0].kernel, kb, sizeof kb));
    CHECK(file_is(&fs, c.e[0].initrd, ib, sizeof ib));
    CHECK(file_is(&fs, c.e[1].kernel, ka, sizeof ka));
    CHECK(file_is(&fs, c.e[1].initrd, ia, sizeof ia));
    CHECK(file_is(&fs, ESPB_EFI_PATH, eb, sizeof eb));
    CHECK_EQ(sys_files(&fs), 4);

    /* Two more: only two generations stay, no clusters are lost. */
    uint32_t free_after_first = 0;
    for (int round = 0; round < 2; round++) {
        CHECK_EQ(espb_upgrade(&fs, round ? &B : &A, scratch, sizeof scratch, NULL, NULL, &rep), ESPB_OK);
        CHECK_EQ(rep.new_gen, 3u + (uint32_t)round);
        CHECK_EQ(rep.removed_old, 2);
        CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
        CHECK_EQ(sys_files(&fs), 4);
        uint32_t freed = 99;
        CHECK_EQ(fat32_reclaim(&fs, scratch, sizeof scratch, &freed), FAT_OK);
        CHECK_EQ(freed, 0);
        if (round == 0)
            free_after_first = fs.free_count;
    }
    /* Same sizes as two rounds ago (A/B alternate): the same free space. */
    CHECK_EQ(espb_upgrade(&fs, &A, scratch, sizeof scratch, NULL, NULL, &rep), ESPB_OK);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    uint32_t freed = 99;
    CHECK_EQ(fat32_reclaim(&fs, scratch, sizeof scratch, &freed), FAT_OK);
    CHECK_EQ(freed, 0);
    CHECK_EQ(fs.free_count, free_after_first);
}

TEST(upgrade_from_08_layout)
{
    memset(img, 0, (size_t)SECTORS * 512);
    budget = -1, dead = false;
    CHECK_EQ(fat32_format(&dev, "AURORA ESP", 1, 2048), FAT_OK);
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    const char *old = "# Written by the Aurora installer\ntimeout: 1\ninterface_branding: Aurora OS\n\n"
                      "/Aurora OS (installed)\n    protocol: limine\n    path: boot():/boot/aurora/kernel.elf\n"
                      "    module_path: boot():/boot/aurora/initramfs.img\n    module_string: initramfs\n"
                      "    resolution: 1024x768x32\n";
    CHECK_EQ(fat32_mkdir_p(&fs, "/EFI/BOOT"), FAT_OK);
    CHECK_EQ(fat32_mkdir_p(&fs, "/boot/limine"), FAT_OK);
    CHECK_EQ(fat32_mkdir_p(&fs, "/boot/aurora"), FAT_OK);
    CHECK_EQ(fat32_write_file(&fs, ESPB_EFI_PATH, ea, sizeof ea), FAT_OK);
    CHECK_EQ(fat32_write_file(&fs, ESPB_CONF_PATH, old, (uint32_t)strlen(old)), FAT_OK);
    CHECK_EQ(fat32_write_file(&fs, "/boot/aurora/kernel.elf", ka, sizeof ka), FAT_OK);
    CHECK_EQ(fat32_write_file(&fs, "/boot/aurora/initramfs.img", ia, sizeof ia), FAT_OK);
    CHECK_EQ(fat32_sync(&fs), FAT_OK);
    struct espb_report rep;
    CHECK_EQ(espb_upgrade(&fs, &B, scratch, sizeof scratch, NULL, NULL, &rep), ESPB_OK);
    CHECK_EQ(rep.new_gen, 1);
    CHECK_EQ(rep.prev_gen, 0);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    struct espb_conf c;
    CHECK_EQ(espb_read_conf(&fs, &c), ESPB_OK);
    CHECK_EQ(c.n, 2);
    CHECK_STR(c.e[1].kernel, "/boot/aurora/kernel.elf");
    CHECK_STR(c.e[1].version, "0.8");
    CHECK(file_is(&fs, "/boot/aurora/kernel.elf", ka, sizeof ka));
    CHECK(file_is(&fs, c.e[0].initrd, ib, sizeof ib));
    /* The next upgrade drops the 0.8 files. */
    CHECK_EQ(espb_upgrade(&fs, &A, scratch, sizeof scratch, NULL, NULL, &rep), ESPB_OK);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    uint32_t sz;
    CHECK_EQ(fat32_stat(&fs, "/boot/aurora/kernel.elf", &sz, NULL, NULL), FAT_E_NOENT);
    CHECK_EQ(sys_files(&fs), 4);
}

TEST(refuses_without_menu)
{
    memset(img, 0, (size_t)SECTORS * 512);
    budget = -1, dead = false;
    CHECK_EQ(fat32_format(&dev, "ESP", 1, 2048), FAT_OK);
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    struct espb_report rep;
    CHECK_EQ(espb_upgrade(&fs, &B, scratch, sizeof scratch, NULL, NULL, &rep), ESPB_E_NOCONF);
    /* A menu whose current files are gone is not "upgraded" into a menu
     * without a working fallback. */
    fresh(&A);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(fat32_remove(&fs, "/boot/aurora/initramfs-1.img", true), FAT_OK);
    CHECK_EQ(fat32_sync(&fs), FAT_OK);
    CHECK_EQ(espb_upgrade(&fs, &B, scratch, sizeof scratch, NULL, NULL, &rep), ESPB_E_MISSING);
}

/* The menu on the ESP and the files each entry names must form complete,
 * matching systems. Returns the default entry's version (A or B). */
static const struct espb_image *check_bootable(long cut)
{
    struct fat32 fs;
    if (fat32_mount(&fs, &dev) != FAT_OK) {
        CHECK(!"ESP mounts after the cut");
        fprintf(stderr, "    cut %ld\n", cut);
        return NULL;
    }
    struct espb_conf c;
    if (espb_read_conf(&fs, &c) != ESPB_OK) {
        CHECK(!"menu parses after the cut");
        fprintf(stderr, "    cut %ld\n", cut);
        return NULL;
    }
    const struct espb_image *def = NULL;
    for (int i = 0; i < c.n; i++) {
        const struct espb_image *im = image_of(c.e[i].version);
        bool ok = im && file_is(&fs, c.e[i].kernel, im->kernel, im->klen) &&
                  file_is(&fs, c.e[i].initrd, im->initrd, im->ilen);
        CHECK(ok);
        if (!ok)
            fprintf(stderr, "    cut %ld: entry %d (%s) incomplete\n", cut, i + 1, c.e[i].version);
        if (i == 0)
            def = im;
    }
    bool efi = file_is(&fs, ESPB_EFI_PATH, ea, sizeof ea) || file_is(&fs, ESPB_EFI_PATH, eb, sizeof eb);
    CHECK(efi);
    if (!efi)
        fprintf(stderr, "    cut %ld: loader incomplete\n", cut);
    return def;
}

TEST(power_cut_after_every_write)
{
    fresh(&A);
    /* Count the writes of an uninterrupted upgrade. */
    logging = true;
    long w0 = writes;
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(espb_upgrade(&fs, &B, scratch, sizeof scratch, NULL, NULL, NULL), ESPB_OK);
    long total = writes - w0;
    rollback();
    CHECK(total > 100);
    int saw_a = 0, saw_b = 0, retried = 0, leaks = 0;
    for (long cut = 0; cut <= total; cut++) {
        budget = cut, dead = false;
        CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
        int r = espb_upgrade(&fs, &B, scratch, sizeof scratch, NULL, NULL, NULL);
        CHECK(cut == total ? r == ESPB_OK : r != ESPB_OK);
        budget = -1, dead = false;
        /* "Reboot": what is on the disk now must boot. */
        const struct espb_image *def = check_bootable(cut);
        saw_a += def == &A;
        saw_b += def == &B;
        /* Re-running the upgrade finishes it, whatever the cut left. */
        CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
        struct espb_report rep;
        r = espb_upgrade(&fs, &B, scratch, sizeof scratch, NULL, NULL, &rep);
        CHECK_EQ(r, ESPB_OK);
        if (r != ESPB_OK)
            fprintf(stderr, "    cut %ld: default %s, retry %d (fat %d)\n", cut, def == &A ? "A" : def == &B ? "B" : "?",
                    r, rep.fat_err);
        retried += r == ESPB_OK;
        CHECK(check_bootable(cut) == &B);
        CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
        uint32_t freed = 99;
        CHECK_EQ(fat32_reclaim(&fs, scratch, sizeof scratch, &freed), FAT_OK);
        leaks += freed != 0;
        CHECK_EQ(sys_files(&fs), 4);
        rollback();
    }
    logging = false;
    CHECK(saw_a > 0 && saw_b > 0);
    CHECK_EQ(retried, total + 1);
    CHECK_EQ(leaks, 0);
    printf("  espboot: %ld cut points (%d boot A by default, %d boot B), all bootable, all recovered\n", total + 1,
           saw_a, saw_b);
}

TEST(replace_is_atomic)
{
    memset(img, 0, (size_t)SECTORS * 512);
    budget = -1, dead = false;
    CHECK_EQ(fat32_format(&dev, "ESP", 1, 2048), FAT_OK);
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(fat32_mkdir_p(&fs, "/d"), FAT_OK);
    CHECK_EQ(fat32_replace_file(&fs, "/d/file.txt", ka, 5000), FAT_OK); /* create */
    CHECK_EQ(fat32_barrier(&fs), FAT_OK);
    logging = true;
    long w0 = writes;
    CHECK_EQ(fat32_replace_file(&fs, "/d/file.txt", kb, 7000), FAT_OK);
    long total = writes - w0;
    rollback();
    int old = 0, nw = 0;
    for (long cut = 0; cut <= total; cut++) {
        budget = cut, dead = false;
        CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
        fat32_replace_file(&fs, "/d/file.txt", kb, 7000);
        budget = -1, dead = false;
        CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
        bool is_old = file_is(&fs, "/d/file.txt", ka, 5000), is_new = file_is(&fs, "/d/file.txt", kb, 7000);
        CHECK(is_old || is_new);
        old += is_old;
        nw += is_new;
        /* A second replace after the cut cleans up and succeeds. */
        CHECK_EQ(fat32_replace_file(&fs, "/d/file.txt", ia, 3000), FAT_OK);
        CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
        CHECK(file_is(&fs, "/d/file.txt", ia, 3000));
        uint32_t sz;
        CHECK_EQ(fat32_stat(&fs, "/d/file.txt.new", &sz, NULL, NULL), FAT_E_NOENT);
        uint32_t freed = 99;
        CHECK_EQ(fat32_reclaim(&fs, scratch, sizeof scratch, &freed), FAT_OK);
        rollback();
    }
    logging = false;
    CHECK(old > 0 && nw > 0);
}

/* 2.3: the automatic rollback switches the default to entry 2 with one
 * sector write; the next upgrade keeps the default (the system that
 * works) as the fallback and drops the failed generation. */
TEST(rollback_default_then_upgrade)
{
    fresh(&A);
    struct fat32 fs;
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    struct espb_report rep;
    CHECK_EQ(espb_upgrade(&fs, &B, scratch, sizeof scratch, NULL, NULL, &rep), ESPB_OK); /* gen 2 = B */
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    struct espb_conf c;
    CHECK_EQ(espb_read_conf(&fs, &c), ESPB_OK);
    CHECK_EQ(c.def, 0);
    CHECK_EQ(espb_next_gen(&c), 3);
    static char text[ESPB_CONF_MAX];
    uint32_t len;
    CHECK_EQ(fat32_read_file(&fs, ESPB_CONF_PATH, text, sizeof text - 1, &len), FAT_OK);
    text[len] = 0;
    CHECK(strstr(text, "cmdline: aurora.gen=2\n") && strstr(text, "cmdline: aurora.gen=1\n"));
    long before = writes;
    CHECK_EQ(espb_set_default(&fs, 2), ESPB_OK);
    CHECK_EQ(writes - before, 1); /* exactly one sector */
    CHECK_EQ(espb_set_default(&fs, 3), ESPB_E_NOCONF);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(espb_read_conf(&fs, &c), ESPB_OK);
    CHECK_EQ(c.def, 1);
    CHECK_EQ(c.e[c.def].gen, 1);
    uint32_t freed = 99;
    CHECK_EQ(fat32_reclaim(&fs, scratch, sizeof scratch, &freed), FAT_OK);
    CHECK_EQ(freed, 0); /* nothing but the digit changed */
    /* upgrade from the rolled-back state: gen 3, fallback gen 1 (A), gen 2 gone */
    CHECK_EQ(espb_upgrade(&fs, &B, scratch, sizeof scratch, NULL, NULL, &rep), ESPB_OK);
    CHECK_EQ(rep.new_gen, 3);
    CHECK_EQ(rep.prev_gen, 1);
    CHECK_EQ(fat32_mount(&fs, &dev), FAT_OK);
    CHECK_EQ(espb_read_conf(&fs, &c), ESPB_OK);
    CHECK_EQ(c.def, 0);
    CHECK_EQ(c.e[0].gen, 3);
    CHECK_EQ(c.e[1].gen, 1);
    CHECK(file_is(&fs, c.e[1].kernel, ka, sizeof ka));
    CHECK(file_is(&fs, c.e[0].kernel, kb, sizeof kb));
    CHECK_EQ(sys_files(&fs), 4);
}

void run_tests(void)
{
    img = calloc(SECTORS, 512);
    fill(ka, sizeof ka, 1);
    fill(ia, sizeof ia, 2);
    fill(ea, sizeof ea, 3);
    fill(kb, sizeof kb, 4);
    fill(ib, sizeof ib, 5);
    fill(eb, sizeof eb, 6);
    RUN(parse_and_render);
    RUN(install_then_upgrades);
    RUN(upgrade_from_08_layout);
    RUN(refuses_without_menu);
    RUN(rollback_default_then_upgrade);
    RUN(replace_is_atomic);
    RUN(power_cut_after_every_write);
    free(img);
    free(ulog);
}
