/* 0.8 hardware bring-up order and /dev/hwinfo (driver statistics as text,
 * read by the hardware test suite and `cat /dev/hwinfo`). */
#include "drivers/hw.h"
#include "drivers/ahci.h"
#include "drivers/nvme.h"
#include "drivers/blkdev.h"
#include "drivers/hpet.h"
#include "drivers/pci.h"
#include "drivers/hwinfo.h"
#include "drivers/hda.h"
#include "drivers/usb.h"
#include "drivers/input_dev.h"
#include "core/devnode.h"
#include "core/boot.h"
#include "core/log.h"
#include "core/time.h"
#include "fs/gpt.h"
#include "fs/vfs.h"
#include "fs/wlog.h"
#include "fs/crypt.h"
#include "memory/heap.h"
#include "lib.h"

static struct blkdev *home_dev;

void hw_init_storage(void)
{
    ahci_init();
    nvme_init();
}

/* /home goes on an Aurora partition (GPT type GPT_TYPE_AURORA): the one
 * named by `home=<dev>` on the command line, else one on the disk the
 * kernel was loaded from, else the first one found. Disks without such a
 * partition are never written (D-0.8-5). */
bool hw_attach_home(void)
{
    const char *want = boot_option("home");
    struct blkdev *pick = NULL, *first = NULL;
    for (int i = 0; i < blkdev_count(); i++) {
        struct blkdev *d = blkdev_at(i);
        if (!d->parent || !d->sectors || !gpt_guid_eq(d->type_guid, GPT_TYPE_AURORA))
            continue;
        if (want && !strcmp(want, d->name))
            pick = d;
        if (!first)
            first = d;
        if (!pick && !want) {
            /* same disk as the boot partition? */
            for (int j = 0; j < blkdev_count(); j++) {
                struct blkdev *b = blkdev_at(j);
                if (b->parent == d->parent && gpt_guid_eq(b->part_guid, g_boot.boot_part_guid))
                    pick = d;
            }
        }
    }
    if (!pick && !want)
        pick = first;
    if (!pick)
        return false;
    struct pfs_blockdev *pd = blkdev_pfs(pick);
    if (crypt_boot_pending(pd, pick->name)) { /* 1.7: attached after the passphrase */
        home_dev = pick;
        return true;
    }
    bool formatted = false;
    /* The 0.9e write log covers this path too (NVMe/AHCI/USB partitions),
     * so tools/crashcheck.py --device nvme replays it. */
    int r = vfs_attach_persistent(wlog_wrap(pd), &formatted);
    if (r != VFS_OK) {
        klog("vfs: warning: %s not used for /home (%s); /home stays in RAM", pick->name, vfs_strerror(r));
        return false;
    }
    home_dev = pick;
    klog("vfs: /home is on %s (%s)", pick->name, formatted ? "blank partition formatted" : "existing files loaded");
    TEST_EVENT("HOME dev=%s formatted=%d", pick->name, formatted ? 1 : 0);
    if (vfs_home_migrated_from())
        klog("vfs: PFS format version %u migrated to %u", vfs_home_migrated_from(), vfs_home_disk_version());
    TEST_EVENT("PFS dev=%s version=%u migrated_from=%u", pick->name, vfs_home_disk_version(), vfs_home_migrated_from());
    return true;
}

/* ---- /dev/hwinfo ------------------------------------------------------------- */

#define HWINFO_MAX 8
static hwinfo_fn providers[HWINFO_MAX];
static int nproviders;

void hwinfo_register(hwinfo_fn fn)
{
    if (nproviders < HWINFO_MAX)
        providers[nproviders++] = fn;
}

static size_t core_info(char *t, size_t cap)
{
    size_t n = 0;
    n += (size_t)k_snprintf(t + n, cap - n, "time hpet=%d period_fs=%llu tsc_khz=%llu invariant=%d uptime_ms=%llu\n",
                            hpet_present() ? 1 : 0, (unsigned long long)hpet_period_fs(),
                            (unsigned long long)(tsc_frequency() / 1000), tsc_is_invariant() ? 1 : 0,
                            (unsigned long long)time_ms());
    struct nvme_stats ns;
    nvme_stats(&ns);
    if (nvme_present())
        n += (size_t)k_snprintf(t + n, cap - n,
                                "nvme irq=%s vectors=%d ioq=%d admin=%llu io0=%llu io1=%llu irq0=%llu irq1=%llu "
                                "irq2=%llu irq_waits=%llu irq_missed=%llu prp_lists=%llu flushes=%llu "
                                "flush_errors=%llu vwc=%d\n",
                                pci_irq_mode_name(ns.mode), ns.nvec, ns.nioq, (unsigned long long)ns.admin_cmds,
                                (unsigned long long)ns.io_cmds[0], (unsigned long long)ns.io_cmds[1],
                                (unsigned long long)ns.irqs[0], (unsigned long long)ns.irqs[1],
                                (unsigned long long)ns.irqs[2], (unsigned long long)ns.irq_waits,
                                (unsigned long long)ns.irq_missed, (unsigned long long)ns.prp_list_cmds,
                                (unsigned long long)ns.flushes, (unsigned long long)ns.flush_errors, ns.vwc ? 1 : 0);
    for (int i = 0; i < ahci_port_count(); i++) {
        uint64_t c, w, m;
        int mode;
        ahci_stats(i, &c, &w, &m, &mode);
        n += (size_t)k_snprintf(t + n, cap - n, "ahci port=%d irq=%s cmds=%llu irq_waits=%llu irq_missed=%llu\n", i,
                                pci_irq_mode_name(mode), (unsigned long long)c, (unsigned long long)w,
                                (unsigned long long)m);
    }
    for (int i = 0; i < blkdev_count(); i++) {
        struct blkdev *d = blkdev_at(i);
        n += (size_t)k_snprintf(t + n, cap - n, "blk name=%s sectors=%llu reads=%llu writes=%llu errors=%llu%s\n",
                                d->name, (unsigned long long)d->sectors, (unsigned long long)d->reads,
                                (unsigned long long)d->writes, (unsigned long long)d->errors,
                                d == home_dev ? " home=1" : "");
    }
    return n;
}

static long hwinfo_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    size_t cap = 8192;
    char *t = kmalloc(cap);
    if (!t)
        return AE_NOMEM;
    size_t n = core_info(t, cap);
    for (int i = 0; i < nproviders && n < cap - 512; i++)
        n += providers[i](t + n, cap - n);
    long r = 0;
    if (pos < n) {
        r = (long)MIN((uint64_t)len, n - pos);
        memcpy(buf, t + pos, (size_t)r);
    }
    kfree(t);
    return r;
}

static const struct dev8_ops hwinfo_ops = { .read = hwinfo_read };

void hw_init_late(void)
{
    dev8_register("/dev/hwinfo", &hwinfo_ops, NULL, 0);
    hda_init();
    input_inject_init(); /* 2.1: /dev/inputinject (Bluetooth HID) */
    usb_raw_init(); /* 2.1a: /dev/usbraw<N> before the USB devices bind */
    xhci_init();
#ifdef AURORA_TEST
    uint64_t pit, hp, tsc;
    TEST_EVENT("TIMECHECK_START");
    time_crosscheck(1000, &pit, &hp, &tsc);
    TEST_EVENT("TIMECHECK pit_us=%llu hpet_us=%llu tsc_us=%llu", (unsigned long long)pit, (unsigned long long)hp,
               (unsigned long long)tsc);
#endif
}
