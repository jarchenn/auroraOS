/* Aurora OS kernel entry and main loop. */
#include "core/boot.h"
#include "core/log.h"
#include "core/panic.h"
#include "core/bootcount.h"
#include "core/time.h"
#include "core/event_queue.h"
#include "arch/cpu.h"
#include "arch/x86_64/io.h"
#include "drivers/serial.h"
#include "drivers/framebuffer.h"
#include "drivers/pic.h"
#include "drivers/input.h"
#include "graphics/console.h"
#include "memory/physical.h"
#include "memory/virtual.h"
#include "memory/heap.h"
#include "fs/vfs.h"
#include "core/sched.h"
#include "core/process.h"
#include "core/spinlock.h"
#include "net/net.h"
#include "drivers/pci.h"
#include "drivers/display.h"
#include "drivers/blk.h"
#include "drivers/acpi.h"
#include "drivers/apic.h"
#include "arch/smp.h"
#include "memory/tlb.h"
#include "core/power.h"
#include "core/fsevents.h"
#include "core/crashlog.h"
#include "lib/inflate.h"
#include "core/pstore.h"
#include "drivers/hpet.h"
#include "drivers/hw.h"
#include "drivers/iommu.h"
#include "core/udrv.h"
#include "core/harden.h"
#include "core/random.h"
#include "fs/wlog.h"
#include "arch/percpu.h"
void virtio_rng_init(void);
#include "drivers/acpi_aml.h"
#include "drivers/cpuidle.h"
#include "fs/crypt.h"
#include "lib.h"
void panic_halt_ipi(void);
#include "limine.h"
#include "core/prof.h"
#include "core/gdbstub.h"
#include "core/crashdump.h"

NORETURN void kmain_early(void);
static NORETURN void kmain_stage2(void);

static void selftest_heap(void)
{
    struct heap_stats before, after;
    kheap_stats(&before);
    void *a = kmalloc(24), *b = kmalloc(4000), *c = kmalloc(100000);
    KASSERT(a && b && c);
    KASSERT(((uintptr_t)a & 15) == 0 && ((uintptr_t)b & 15) == 0);
    memset(a, 0x11, 24);
    memset(b, 0x22, 4000);
    memset(c, 0x33, 100000);
    KASSERT(kmalloc(0) == NULL);
    KASSERT(kmalloc((size_t)1 << 40) == NULL);
    kfree(b);
    kfree(a);
    kfree(c);
    kfree(NULL);
    KASSERT(kheap_check());
    kheap_stats(&after);
    KASSERT(after.used_bytes == before.used_bytes && after.alloc_count == before.alloc_count);
    klog("selftest: heap alloc/free ok (mapped %zu KiB)", after.mapped_bytes / 1024);
}

static void selftest_pmm(void)
{
    uint64_t free_before = pmm_state()->free_pages;
    phys_addr_t p1 = pmm_alloc_page(), p2 = pmm_alloc_page();
    KASSERT(p1 && p2 && p1 != p2 && !(p1 & 0xFFF));
    KASSERT(*(uint64_t *)phys_to_virt(p1) == 0);
    pmm_free_page(p1);
    pmm_free_page(p2);
    KASSERT(pmm_state()->free_pages == free_before);
    klog("selftest: physical page alloc/free ok");
}

void kmain_early(void)
{
    harden_init_canary(); /* 0.9a: before any protected function returns */
    serial_init();
    klog_raw("\n");
    klog("Aurora OS %s (%s build, id %s) - x86_64", AURORA_VERSION, AURORA_VARIANT, AURORA_BUILD_ID);
    klog("AURORA_MILESTONE serial");

    boot_collect();
    klog_serial("boot: %s %s, base revision %llu, firmware %s, HHDM %llx",
         g_boot.bootloader_name, g_boot.bootloader_version, (unsigned long long)g_boot.base_revision,
         g_boot.firmware_type == LIMINE_FIRMWARE_TYPE_EFI64 ? "UEFI x64" :
         g_boot.firmware_type == LIMINE_FIRMWARE_TYPE_X86BIOS ? "BIOS" : "other",
         (unsigned long long)g_boot.hhdm_offset);
    klog_serial("boot: kernel phys %llx virt %llx, %zu memmap entries, %zu module(s)",
         (unsigned long long)g_boot.kernel_phys_base, (unsigned long long)g_boot.kernel_virt_base,
         g_boot.memmap_count, g_boot.module_count);
    uint64_t usable = 0;
    for (size_t i = 0; i < g_boot.memmap_count; i++) {
        const struct boot_mem_region *r = &g_boot.memmap[i];
        if (r->type == BOOT_MEM_USABLE)
            usable += r->length;
        klog("  mem %016llx-%016llx %s", (unsigned long long)r->base,
             (unsigned long long)(r->base + r->length), boot_mem_type_name(r->type));
    }
    klog("boot: %llu KiB usable RAM reported", (unsigned long long)(usable / 1024));
    klog("AURORA_MILESTONE bootinfo");

    if (fb_init()) {
        console_init();
        klog_set_console(true);
        klog("fb: %ux%u, pitch %llu, %u bpp, R@%u G@%u B@%u", g_fb.width, g_fb.height,
             (unsigned long long)g_fb.pitch, g_fb.bpp, g_fb.rs, g_fb.gs, g_fb.bs);
        klog("AURORA_MILESTONE framebuffer");
    }

    cpu_detect();
    cpu_enable_sse();
    klog("cpu: %s nx=%d pat=%d apic=%d x2apic=%d", g_cpu.vendor, g_cpu.nx, g_cpu.pat, g_cpu.apic, g_cpu.x2apic);
    gdt_init();
    idt_init();
    klog("AURORA_MILESTONE gdt_idt");

    pmm_init();
    vmm_init();
    /* 0.9a: SMEP/SMAP/UMIP/WP (APs copy CR0/CR4) and guarded IST stacks. */
    cpu_enable_protections();
    if (!gdt_guard_ist())
        panic("gdt: cannot allocate guarded IST stacks");
    klog("AURORA_MILESTONE paging");
    /* Leave Limine's stack (bootloader-reclaimable) for our guarded stack. */
    switch_stack_and_call(g_vmm.stack_top, kmain_stage2);
}

static NORETURN void kmain_stage2(void)
{
    klog_serial("stack: switched to %llx (guard page at %llx)", (unsigned long long)g_vmm.stack_top,
         (unsigned long long)g_vmm.stack_guard);
    /* All bootloader responses were copied into g_boot; Limine's GDT, page
     * tables and stack are no longer in use, so reclaim that memory. */
    pmm_reclaim_bootloader();
    boot_keep_kernel_file(); /* 0.8f: /dev/boot/kernel for the installer */
    selftest_pmm();
    kheap_init();
    selftest_heap();
    pstore_init(); /* 0.8b: before anything else allocates pages */
    klog("AURORA_MILESTONE memory");
    sched_init();
    bkl_lock(); /* the desktop task (this context) runs kernel code under the BKL */

    pic_init();
    lapic_virtual_wire(g_vmm.lapic);
    pit_init();
    ps2_init();
    cpu_sti();
    uint64_t t0 = time_ticks();
    for (int i = 0; i < 1000000 && time_ticks() < t0 + 3; i++)
        cpu_hlt();
    if (time_ticks() < t0 + 3)
        panic("timer: PIT interrupts are not arriving");
    klog("timer: PIT %u Hz (divisor %u), ticks advancing", PIT_TARGET_HZ, pit_divisor());
    if (!acpi_init())
        klog("acpi: not available; power-off falls back to the QEMU PM port");
    if (apic_init()) {
        vector_install(APIC_TIMER_VECTOR, apic_timer_tick);
        vector_install(IPI_RESCHED_VECTOR, sched_resched_ipi);
        vector_install(IPI_TLB_VECTOR, tlb_ipi_handler);
        vector_install(IPI_HALT_VECTOR, panic_halt_ipi);
        if (!apic_timer_start())
            klog("apic: LAPIC timer unusable; the PIT keeps driving the scheduler");
        smp_init();
    }
    acpi_setup_sci();
    random_init(); /* 0.9f: RDSEED/RDRAND, jitter; interrupts feed it from now on */
    harden_report();
    klog("AURORA_MILESTONE interrupts");
    hpet_init(); /* 0.8i */
    prof_init(); /* 1.8 */
    gdbstub_init(); /* 1.8: gdb=com2 */

#ifdef AURORA_PANIC_TEST
    klog("panic-test: dereferencing NULL to verify the page-fault diagnostic");
    *(volatile uint32_t *)0 = 0xDEAD;
#endif

    process_init_clock();
    vfs_init();
    const struct boot_module *initrd = NULL;
    for (size_t i = 0; i < g_boot.module_count; i++)
        if (!strcmp(g_boot.modules[i].string, "initramfs"))
            initrd = &g_boot.modules[i];
    if (!initrd) {
        klog("vfs: warning: no initramfs module; /system will be empty");
    } else {
        const uint8_t *data = phys_to_virt(initrd->phys);
        uint64_t size = initrd->size;
        /* 0.7: "AZIP" + 64-bit size + zlib stream (tools/build.py); the
         * bootloader then has less to load (the fonts made it too big for
         * Limine at 128 MiB). The inflated copy stays for the kernel's
         * lifetime: /system's nodes point into it. */
        if (size > 12 && !memcmp(data, "AZIP", 4)) {
            uint64_t want;
            memcpy(&want, data + 4, 8);
            phys_addr_t pa = want && want < (256ull << 20) ? pmm_alloc_contig(ALIGN_UP(want, PAGE_SIZE) / PAGE_SIZE) : 0;
            size_t got = 0;
            uint64_t zt0 = time_ms();
            int zr = pa ? zlib_inflate(data + 12, size - 12, phys_to_virt(pa), want, &got) : INFLATE_EFULL;
            if (zr != INFLATE_OK || got != want) {
                klog("vfs: initramfs could not be inflated (error %d, %zu of %llu bytes)", zr, got,
                     (unsigned long long)want);
                size = 0;
            } else {
                klog("vfs: initramfs inflated %llu -> %llu bytes in %llu ms", (unsigned long long)size,
                     (unsigned long long)want, (unsigned long long)(time_ms() - zt0));
                data = phys_to_virt(pa);
                size = want;
            }
        }
        int r = size ? vfs_load_initramfs(data, size) : VFS_EBADARCHIVE;
        if (r != VFS_OK)
            klog("vfs: warning: initramfs rejected (%s); /system may be incomplete", vfs_strerror(r));
        else
            klog("vfs: initramfs %s (%llu bytes) mounted at /system, seeded /home", initrd->path,
                 (unsigned long long)size);
    }
    pci_init();
    /* 2.0a: VT-d before any driver: from here on a device reaches only
     * what the DMA API grants it (no-op without a DMAR table). */
    iommu_init();
    virtio_rng_init(); /* 0.9f: entropy from the host, if a virtio-rng device exists */
    acpi_aml_init(); /* 1.4: uACPI; before drivers (INTx routing via _PRT) */
    cpuidle_init();
    power_init();
    display_init();
    sysnodes_init();
    dma_init_nodes(); /* /dev/iommu, fault logging */
    udrv_register_test_devices(); /* 2.0c: edu0 in test builds */
    hw_init_storage(); /* 0.8d: AHCI, NVMe (and partitions) */
    bootcount_nodes();
    bootcount_init(); /* 2.3: count a trial start or roll back (may reset the machine) */
#ifdef AURORA_TEST_BOOT_PANIC
    /* 2.3 test candidate (tools/update_test.py): a kernel that fails at boot */
    panic("update test: deliberate boot panic (AURORA_TEST_BOOT_PANIC)");
#endif
    crashdump_init(); /* 1.8 */
    kdebug_init();
    fsevents_init(); /* 2.4: /dev/fsevents */
    crashlog_init(); /* 2.4: /dev/crashlog */
    if (vblk_init() && crypt_boot_pending(vblk_blockdev(), "vblk")) {
        /* 1.7: encrypted /home: attached after the passphrase (below) */
    } else if (vblk_present()) {
        bool formatted = false;
        int pr = vfs_attach_persistent(wlog_wrap(vblk_blockdev()), &formatted); /* 0.9e: write log in tests */
        if (pr == VFS_OK) {
            klog("vfs: /home is on the data disk (%s)", formatted ? "blank disk formatted" : "existing files loaded");
            if (vfs_home_migrated_from())
                klog("vfs: PFS format version %u migrated to %u", vfs_home_migrated_from(), vfs_home_disk_version());
            TEST_EVENT("PFS dev=vblk version=%u migrated_from=%u", vfs_home_disk_version(), vfs_home_migrated_from());
        } else
            klog("vfs: warning: data disk not used (%s); /home stays in RAM", vfs_strerror(pr));
    } else if (!hw_attach_home()) {
        klog("vfs: no data disk; /home is RAM-backed");
    }
    struct vfs_stat st;
    if (vfs_stat("/home/notes", &st) != VFS_OK)
        vfs_mkdir("/home/notes");
    klog("AURORA_MILESTONE vfs");
    net_init();
    hw_init_late(); /* 0.8e/h: USB, audio */
    udrv_init_nodes(); /* 2.0c: /dev/drivers */
    crypt_boot_unlock(); /* 1.7: asks for the passphrase of an encrypted /home */
    process_start_init();

    klog("AURORA_BOOT_OK");
    /* 0.7: the desktop is a user process (/system/bin/display, started by
     * init). Task 0 stays in the kernel and serves power requests. */
    power_main();
}
