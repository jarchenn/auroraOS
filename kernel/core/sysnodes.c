/* 0.8 device nodes that are not drivers: /dev/pstore (the previous boot's
 * log and panic report; writing "panic" forces a panic, like Linux's
 * sysrq-trigger) and /dev/boot/{kernel,initramfs} (the files the
 * bootloader loaded, read-only, for the installer). */
#include "core/devnode.h"
#include "core/pstore.h"
#include "core/boot.h"
#include "core/log.h"
#include "core/panic.h"
#include "core/sched.h"
#include "core/process.h"
#include "memory/physical.h"
#include "lib.h"

static long pstore_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    return (long)pstore_prev_read(pos, buf, len);
}

static long pstore_write(void *ctx, struct file *f, uint64_t pos, const void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    UNUSED(pos);
    if (len >= 5 && !memcmp(buf, "panic", 5)) {
        struct process *p = sched_current()->proc;
        panic("pstore: forced panic requested by pid %d", p ? p->pid : 0);
    }
    return AE_INVAL;
}

static const struct dev8_ops pstore_ops = { .read = pstore_read, .write = pstore_write };

struct bootfile {
    phys_addr_t phys;
    uint64_t size;
};
static struct bootfile kfile, mfiles[BOOT_MAX_MODULES];

static long bf_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(f);
    struct bootfile *b = ctx;
    if (pos >= b->size)
        return 0;
    size_t n = (size_t)MIN((uint64_t)len, b->size - pos);
    memcpy(buf, (const uint8_t *)phys_to_virt(b->phys) + pos, n);
    return (long)n;
}

static uint64_t bf_size(void *ctx) { return ((struct bootfile *)ctx)->size; }

static const struct dev8_ops bootfile_ops = { .read = bf_read, .size = bf_size };

static bool kfile_kept;

/* Limine leaves the kernel file in bootloader-reclaimable memory. Called
 * right after that memory was released (nothing has allocated since): the
 * pages holding the file are taken back so /dev/boot/kernel stays valid. */
void boot_keep_kernel_file(void)
{
    if (!g_boot.kernel_file_size)
        return;
    phys_addr_t a = ALIGN_DOWN(g_boot.kernel_file_phys, PAGE_SIZE);
    phys_addr_t b = ALIGN_UP(g_boot.kernel_file_phys + g_boot.kernel_file_size, PAGE_SIZE);
    kfile_kept = pmm_claim_range(a, (size_t)((b - a) / PAGE_SIZE));
}

static bool kept_memory(phys_addr_t pa, uint64_t size)
{
    if (kfile_kept && pa == g_boot.kernel_file_phys)
        return true;
    for (size_t i = 0; i < g_boot.memmap_count; i++) {
        const struct boot_mem_region *r = &g_boot.memmap[i];
        if (r->type == BOOT_MEM_KERNEL_AND_MODULES && pa >= r->base && pa + size <= r->base + r->length)
            return true;
    }
    return false;
}

void sysnodes_init(void)
{
    dev8_register("/dev/pstore", &pstore_ops, NULL, DEV8_ROOT_ONLY);
    if (g_boot.kernel_file_size && kept_memory(g_boot.kernel_file_phys, g_boot.kernel_file_size)) {
        kfile = (struct bootfile){ g_boot.kernel_file_phys, g_boot.kernel_file_size };
        dev8_register("/dev/boot/kernel", &bootfile_ops, &kfile, DEV8_ROOT_ONLY);
    } else if (g_boot.kernel_file_size) {
        klog("boot: kernel file is not in kept memory; /dev/boot/kernel unavailable");
    }
    /* Every module by its string: /dev/boot/initramfs, and the optional
     * /dev/boot/autorun script that init runs (test images, D-0.8-10). */
    for (size_t i = 0; i < g_boot.module_count; i++) {
        const char *s = g_boot.modules[i].string;
        bool ok = *s;
        for (const char *c = s; *c; c++)
            ok &= (*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '.';
        if (!ok || strlen(s) > 24)
            continue;
        char path[40];
        k_snprintf(path, sizeof path, "/dev/boot/%s", s);
        mfiles[i] = (struct bootfile){ g_boot.modules[i].phys, g_boot.modules[i].size };
        dev8_register(path, &bootfile_ops, &mfiles[i], DEV8_ROOT_ONLY);
    }
    klog("boot: cmdline \"%s\", kernel file %llu bytes, media %u", g_boot.cmdline,
         (unsigned long long)g_boot.kernel_file_size, g_boot.boot_media);
}
