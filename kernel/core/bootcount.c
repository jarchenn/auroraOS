/* 2.3: boot counting and automatic rollback of an installed system
 * (D-2.3-5..7), and /dev/bootstate.
 *
 * Every boot of an installed system passes aurora.gen=<gen> (fs/espboot.c
 * renders it into each menu entry). When `update install` has put a new
 * generation on trial, each start of that generation is counted here,
 * early in boot (right after the disk drivers), before anything that could
 * fail later; the display server writes "ok" to /dev/bootstate when the
 * desktop is up, which ends the trial. A start with BS_MAX_FAILURES
 * uncounted failures already recorded switches limine.conf's default to
 * entry 2 (the previous system: one in-place sector write) and resets the
 * machine. During a trial a panic resets the machine instead of halting,
 * and a watchdog restarts it if the desktop is not up in time, so a failed
 * boot needs no user action.
 *
 * The record lives in two sectors of the boot disk (fs/bootstate.h); this
 * file is its only writer. */
#include "core/bootcount.h"
#include "core/boot.h"
#include "core/devnode.h"
#include "core/log.h"
#include "core/power.h"
#include "core/process.h"
#include "core/sched.h"
#include "drivers/blkdev.h"
#include "fs/bootstate.h"
#include "fs/espboot.h"
#include "fs/fat32.h"
#include "fs/gpt.h"
#include "abi/aurora_abi.h"
#include "lib.h"

static struct blkdev *disk, *esp;
static bool area;          /* the record's sectors are usable on this disk */
static struct bootstate st;
static int next_slot;
static uint32_t booted_gen;
static volatile bool trial_active; /* this boot is a counted trial start */
static char last_event[96];

#define DEFAULT_TRIAL_TIMEOUT_S 900

static bool write_state(void)
{
    if (!area)
        return false;
    uint8_t sec[512];
    st.seq++;
    bs_encode(&st, sec);
    if (blk_write(disk, BS_LBA + (uint64_t)next_slot, 1, sec) || blk_flush(disk)) {
        klog("bootcount: writing the boot-state record failed");
        return false;
    }
    next_slot ^= 1;
    return true;
}

/* The gap between the GPT partition array and the first partition must be
 * free (every Aurora install: array at LBA 2-33, first partition at 2048). */
static bool gap_free(void)
{
    uint8_t hdr[512];
    if (blk_read(disk, 1, 1, hdr) || memcmp(hdr, "EFI PART", 8))
        return false;
    uint64_t entries_lba;
    uint32_t count, size;
    memcpy(&entries_lba, hdr + 72, 8);
    memcpy(&count, hdr + 80, 4);
    memcpy(&size, hdr + 84, 4);
    if (entries_lba != 2 || (uint64_t)count * size > (BS_LBA - 2) * 512ull)
        return false;
    for (int i = 0; i < blkdev_count(); i++) {
        struct blkdev *p = blkdev_at(i);
        if (p->parent == disk && p->start < BS_LBA + 2)
            return false;
    }
    return true;
}

static int esp_read(void *ctx, uint64_t lba, uint32_t n, void *buf) { return blk_read(ctx, lba, n, buf); }
static int esp_write(void *ctx, uint64_t lba, uint32_t n, const void *buf) { return blk_write(ctx, lba, n, buf); }
static int esp_flush(void *ctx) { return blk_flush(ctx); }

/* Switches the menu to entry 2 if the menu is what the trial expects. */
static bool switch_to_previous(void)
{
    struct fat_dev d = { esp, esp->sectors, esp_read, esp_write, esp_flush };
    static struct fat32 fs;
    struct espb_conf c;
    int r = fat32_mount(&fs, &d);
    if (r || espb_read_conf(&fs, &c) != ESPB_OK) {
        klog("bootcount: the ESP or its menu cannot be read (%d)", r);
        return false;
    }
    if (c.n != 2 || c.def != 0 || c.e[0].gen != st.trial_gen || c.e[1].gen != st.good_gen) {
        klog("bootcount: the menu does not match the trial (entries %d, default %d, gen %u/%u); not switching",
             c.n, c.def + 1, c.e[0].gen, c.n > 1 ? c.e[1].gen : 0);
        return false;
    }
    r = espb_set_default(&fs, 2);
    if (r != ESPB_OK) {
        klog("bootcount: switching the default entry failed (%d)", r);
        return false;
    }
    return true;
}

static void watchdog(void *arg)
{
    uint64_t s = (uint64_t)(uintptr_t)arg;
    sched_sleep_ms(s * 1000);
    if (trial_active) {
        klog("bootcount: the desktop did not start within %llu s on trial; restarting", (unsigned long long)s);
        TEST_EVENT("BOOTCOUNT watchdog=1");
        power_request(POWER_RESTART);
    }
}

void bootcount_init(void)
{
    const char *g = boot_option("aurora.gen");
    for (const char *p = g; p && *p >= '0' && *p <= '9' && booted_gen < 100000000; p++)
        booted_gen = booted_gen * 10 + (uint32_t)(*p - '0');
    static const uint8_t zero[16];
    for (int i = 0; i < blkdev_count() && memcmp(g_boot.boot_part_guid, zero, 16); i++) {
        struct blkdev *p = blkdev_at(i);
        if (p->parent && gpt_guid_eq(p->part_guid, g_boot.boot_part_guid)) {
            esp = p;
            disk = p->parent;
        }
    }
    if (!disk) {
        klog("bootcount: not booted from a GPT disk; no boot-state record");
        return;
    }
    uint8_t a[512], b[512];
    if (!gap_free() || blk_read(disk, BS_LBA, 1, a) || blk_read(disk, BS_LBA + 1, 1, b)) {
        klog("bootcount: %s has no free sectors at LBA %u; no boot-state record", disk->name, BS_LBA);
        return;
    }
    int r = bs_load(a, b, &st, &next_slot);
    if (r == BS_LOAD_FOREIGN) {
        klog("bootcount: LBA %u-%u of %s hold other data; not used", BS_LBA, BS_LBA + 1, disk->name);
        memset(&st, 0, sizeof st);
        return;
    }
    area = true;
    int act = bs_on_boot(&st, booted_gen);
    klog("bootcount: %s, generation %u booted, state %s (trial gen %u, failures %u of %u)", disk->name, booted_gen,
         bs_state_name(st.state), st.trial_gen, st.failures, BS_MAX_FAILURES);
    if (act == BS_ACT_TRIAL) {
        write_state();
        trial_active = true;
        k_snprintf(last_event, sizeof last_event, "trial start %u of %u", st.failures, BS_MAX_FAILURES + 1);
        TEST_EVENT("BOOTCOUNT trial=1 gen=%u start=%u", booted_gen, st.failures);
        const char *t = boot_option("aurora.trial_timeout");
        uint64_t secs = DEFAULT_TRIAL_TIMEOUT_S;
        if (t && *t) {
            secs = 0;
            for (; *t >= '0' && *t <= '9' && secs < 100000; t++)
                secs = secs * 10 + (uint64_t)(*t - '0');
        }
        if (secs)
            task_create("bootwatch", watchdog, (void *)(uintptr_t)secs, NULL);
    } else if (act == BS_ACT_ROLLBACK) {
        klog("bootcount: generation %u (%s) failed to reach the desktop %u times; rolling back to generation %u (%s)",
             st.trial_gen, st.trial_version, st.failures, st.good_gen, st.good_version);
        if (switch_to_previous()) {
            bs_rolled_back(&st);
            write_state();
            TEST_EVENT("BOOTCOUNT rollback=1 from=%u to=%u", st.trial_gen, st.good_gen);
            klog("bootcount: the previous system is the default now; restarting");
        } else {
            st.state = BS_NONE; /* cannot switch: stop counting rather than loop */
            write_state();
            TEST_EVENT("BOOTCOUNT rollback=0 from=%u", st.trial_gen);
        }
        machine_reset(false);
    } else if (st.state == BS_ROLLED_BACK && st.notice) {
        TEST_EVENT("BOOTCOUNT rolled_back=1 failed_release=%u gen=%u", st.failed_release, booted_gen);
    }
}

bool bootcount_reboot_on_panic(void) { return trial_active; }

/* ---- /dev/bootstate ------------------------------------------------------------ */

static long bs_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    char t[1024];
    size_t n = bs_format(&st, area, booted_gen, t, sizeof t);
    if (last_event[0])
        n += (size_t)k_snprintf(t + n, sizeof t - n, "event=%s\n", last_event);
    if (n >= sizeof t)
        n = sizeof t - 1;
    if (pos >= n)
        return 0;
    size_t k = MIN(len, n - (size_t)pos);
    memcpy(buf, t + pos, k);
    return (long)k;
}

static long bs_write(void *ctx, struct file *f, uint64_t pos, const void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    UNUSED(pos);
    struct process *p = sched_current()->proc;
    if (p && p->uid != 0)
        return AE_PERM;
    if (!area)
        return AE_NOSYS;
    if (len > 255)
        return AE_INVAL;
    struct bootstate before = st;
    if (bs_command(&st, buf, len, booted_gen)) {
        st = before;
        return AE_INVAL;
    }
    if (memcmp(&before, &st, sizeof st)) {
        if (st.state == BS_GOOD && before.state == BS_TRIAL) {
            trial_active = false;
            k_snprintf(last_event, sizeof last_event, "desktop reached; generation %u confirmed", booted_gen);
            klog("bootcount: the desktop is up; generation %u (%s) is good", booted_gen, st.good_version);
            TEST_EVENT("BOOTCOUNT ok=1 gen=%u", booted_gen);
        }
        if (!write_state()) {
            st = before;
            return AE_IO;
        }
    }
    return (long)len;
}

static const struct dev8_ops bootstate_ops = { .read = bs_read, .write = bs_write };

void bootcount_nodes(void) { dev8_register("/dev/bootstate", &bootstate_ops, NULL, DEV8_STREAM); }
