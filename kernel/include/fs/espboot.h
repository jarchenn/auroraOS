#ifndef AURORA_ESPBOOT_H
#define AURORA_ESPBOOT_H
#include "types.h"
#include "fs/fat32.h"

/* The installed system's EFI system partition (1.0e): boot menu
 * (limine.conf), system generations, fresh install and crash-safe upgrade.
 * Portable: used by the installer (user/bin/install.c) and host-tested
 * with a power cut after every sector write (tests/host/test_espboot.c).
 *
 * ESP layout written by 1.0 installers:
 *   /EFI/BOOT/BOOTX64.EFI            Limine
 *   /boot/limine/limine.conf         menu: entry 1 = current, entry 2 = previous
 *   /boot/aurora/kernel-<gen>.elf    one pair per generation
 *   /boot/aurora/initramfs-<gen>.img
 * The menu carries one "# aurora-entry:" line per entry so the next
 * upgrade knows each entry's generation, version and files. Since 2.3 each
 * entry passes `aurora.gen=<gen>` on the kernel command line (boot counting,
 * core/bootcount.c), and an upgrade keeps the *default* entry as the
 * fallback (after an automatic rollback that is entry 2). A 0.8 install
 * (no such lines; /boot/aurora/kernel.elf) is read as generation 0.
 *
 * Upgrade order (D-1.0-50): clean leftovers of an interrupted run; write
 * the new generation under names no menu entry uses; barrier; read back;
 * replace limine.conf atomically (the commit point); replace the loader
 * atomically; delete generations no entry names. The Aurora (PFS)
 * partition is never touched. */

#define ESPB_MAX_ENTRIES 2
#define ESPB_CONF_PATH "/boot/limine/limine.conf"
#define ESPB_EFI_PATH "/EFI/BOOT/BOOTX64.EFI"
#define ESPB_SYS_DIR "/boot/aurora"
#define ESPB_CONF_MAX 4096

enum {
    ESPB_OK = 0,
    ESPB_E_IO = -1,       /* FAT32 error (see the fat32 code in the report) */
    ESPB_E_NOCONF = -2,   /* no readable Aurora limine.conf */
    ESPB_E_VERIFY = -3,   /* read-back differs */
    ESPB_E_ARGS = -4,
    ESPB_E_MISSING = -5,  /* the current entry's files are not on the ESP */
};

struct espb_entry {
    uint32_t gen;
    char version[40];
    char kernel[64];  /* path on the ESP, e.g. /boot/aurora/kernel-3.elf */
    char initrd[64];
};

struct espb_conf {
    int n;
    int def;     /* 2.3: index of the default entry (default_entry: def + 1) */
    bool legacy; /* written by the 0.8 installer */
    struct espb_entry e[ESPB_MAX_ENTRIES];
};

struct espb_image {
    const uint8_t *kernel, *initrd, *efi;
    uint32_t klen, ilen, elen;
    const char *version; /* the running system's release string */
};

struct espb_report {
    int fat_err;          /* last FAT32 error code */
    uint32_t new_gen, prev_gen;
    uint32_t reclaimed;   /* orphan clusters freed by the clean step */
    int removed_stale;    /* leftover files removed by the clean step */
    int removed_old;      /* files of dropped generations */
    char prev_version[40];
};

/* Steps reported to the callback (and the cut points the tests use). */
enum {
    ESPB_STEP_CLEAN = 1,   /* leftovers of an interrupted upgrade removed */
    ESPB_STEP_KERNEL = 2,  /* new kernel written */
    ESPB_STEP_INITRD = 3,  /* new initramfs written (both read back) */
    ESPB_STEP_COMMIT = 4,  /* limine.conf now boots the new generation */
    ESPB_STEP_LOADER = 5,  /* BOOTX64.EFI replaced */
    ESPB_STEP_PRUNE = 6,   /* older generations deleted */
    ESPB_STEP_VERIFY = 7,  /* everything read back through a fresh mount */
};
typedef void (*espb_step_fn)(void *arg, int step);

/* Parses a limine.conf. Returns ESPB_OK when it is an Aurora menu. */
int espb_parse(const char *text, uint32_t len, struct espb_conf *out);
/* Renders the menu for c (entry 0 is the default). Returns the length, 0
 * if cap is too small. */
uint32_t espb_render(const struct espb_conf *c, char *out, uint32_t cap);
/* 2.3: the generation number the next upgrade will write. */
uint32_t espb_next_gen(const struct espb_conf *c);
/* 2.3: switches the default entry with one in-place sector write. */
int espb_set_default(struct fat32 *fs, int entry);
/* Reads and parses /boot/limine/limine.conf. */
int espb_read_conf(struct fat32 *fs, struct espb_conf *out);

/* Fresh install on a newly formatted ESP: generation 1, no fallback. */
int espb_install(struct fat32 *fs, const struct espb_image *img, uint8_t *scratch, uint32_t scratch_len,
                 struct espb_report *rep);
/* Upgrade of an existing install. `scratch` must hold the larger of the
 * kernel and the initramfs (read-back) and the reclaim bitmap. */
int espb_upgrade(struct fat32 *fs, const struct espb_image *img, uint8_t *scratch, uint32_t scratch_len,
                 espb_step_fn step, void *arg, struct espb_report *rep);

#endif
