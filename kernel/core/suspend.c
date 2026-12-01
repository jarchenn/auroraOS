/* 1.4: ACPI S3 suspend-to-RAM and resume (D-1.4-2).
 *
 * Runs in the power task (task 0), pinned to the boot CPU, holding the BKL:
 *
 *   freeze    every other task is kept off the CPUs (sched_freeze); the
 *             BKL is released meanwhile so a task inside a kernel call can
 *             finish it and block
 *   devices   driver suspend hooks (core/devpm.c), then the PCI
 *             configuration of every function is saved
 *   _PTS      uacpi_prepare_for_sleep_state: _PTS(3), _SST; only wake GPEs
 *   CPUs      APs stop in their idle loops (smp_park_aps); the boot CPU
 *             saves the IOAPIC, the HPET, CR0/CR4/EFER/PAT/MTRRs and its
 *             register context (wake_save) and writes SLP_TYP|SLP_EN
 *
 * The firmware resumes at the FACS waking vector, which is the AP
 * trampoline page in real mode; the trampoline enters long mode on its
 * temporary tables and calls bsp_resume64 on a private stack, which
 * restores the control registers, the GDT/TSS/GS, the IDT and jumps back
 * into suspend_enter (wake_restore). The rest runs in reverse: early ACPI
 * wake (SLP_TYP S0, SCI_EN), PIC, PIT, LAPIC/IOAPIC, HPET, interrupts on,
 * APs restarted, PCI configuration, _WAK and events, driver resume hooks,
 * clock resync, thaw. */
#include "core/power.h"
#include "core/devpm.h"
#include "core/cpustate.h"
#include "core/sched.h"
#include "core/spinlock.h"
#include "core/process.h"
#include "core/log.h"
#include "core/time.h"
#include "arch/cpu.h"
#include "arch/percpu.h"
#include "arch/smp.h"
#include "arch/x86_64/io.h"
#include "drivers/acpi.h"
#include "drivers/acpi_aml.h"
#include "drivers/apic.h"
#include "drivers/pic.h"
#include "drivers/pci.h"
#include "drivers/hpet.h"
#include "drivers/iommu.h"
#include "drivers/cpuidle.h"
#include "memory/physical.h"
#include "memory/virtual.h"
#include "net/net.h"
#include "core/udrv.h"
#include "lib.h"

struct wake_ctx {
    uint64_t rbx, rbp, r12, r13, r14, r15, rsp, rip, rflags;
};
__attribute__((returns_twice)) int wake_save(struct wake_ctx *c);
NORETURN void wake_restore(const struct wake_ctx *c);
bool smp_prepare_trampoline(void (*entry)(uint64_t), uint64_t stack, uint64_t arg);
void idt_reload(void);

static struct wake_ctx bsp_ctx;
static uint8_t resume_stack[16384] __attribute__((aligned(16)));
static struct suspend_stats stats;
static volatile uint32_t resume_marker; /* written by bsp_resume64: proof of the waking-vector path */

const struct suspend_stats *suspend_stats(void) { return &stats; }

bool suspend_supported(void)
{
    return acpi_sleep_state_supported(3) && g_low_page && g_low_page < 0x100000;
}

/* Entered from the trampoline on resume_stack, interrupts off, on the
 * trampoline's page tables. */
NORETURN void bsp_resume64(uint64_t arg);
NORETURN void bsp_resume64(uint64_t arg)
{
    UNUSED(arg);
    write_cr3(vmm_kernel_space());
    cpustate_restore(cpustate_boot());
    gdt_init_cpu(&g_cpus[0]); /* fresh TSS (not busy), GS base */
    idt_reload();
    resume_marker++;
    wake_restore(&bsp_ctx);
}

static void fail(const char *why)
{
    str_copy(stats.last_error, why, sizeof stats.last_error);
    stats.failures++;
    klog("suspend: aborted: %s", why);
    TEST_EVENT("SUSPEND_FAIL reason=%s", why);
}

static bool freeze_tasks(uint32_t timeout_ms)
{
    struct task *me = sched_current();
    sched_freeze(me);
    int depth = bkl_release_all();
    uint64_t deadline = time_ms() + timeout_ms;
    bool ok;
    while (!(ok = sched_frozen()) && time_ms() < deadline)
        sched_sleep_ms(1);
    bkl_reacquire(depth);
    return ok;
}

static int enter_s3(void)
{
    if (!suspend_supported()) {
        fail("S3 not supported");
        return AE_NOTSUP;
    }
    if (sched_current()->pin_cpu != 0 || this_cpu()->index != 0) {
        fail("not on the boot CPU");
        return AE_INVAL;
    }
    uint64_t t0 = time_ms();
    udrv_suspend(); /* 2.0c: devices go back to their in-kernel drivers first */
    klog("suspend: cycle %u: freezing tasks", stats.cycles + 1);
    TEST_EVENT("SUSPEND_BEGIN cycle=%u", stats.cycles + 1);
    if (!freeze_tasks(10000)) {
        sched_thaw();
        fail("tasks did not freeze within 10 s");
        return AE_BUSY;
    }
    const char *who = NULL;
    int r = devpm_suspend_all(&who);
    if (r) {
        sched_thaw();
        char why[64];
        k_snprintf(why, sizeof why, "driver %s refused to suspend", who ? who : "?");
        fail(why);
        return r;
    }
    pci_suspend_all();
    if (acpi_sleep_prepare(3)) {
        pci_resume_all();
        devpm_resume_all();
        sched_thaw();
        fail("_PTS failed");
        return AE_IO;
    }
    if (!smp_park_aps(2000)) {
        /* Some AP did not stop; the ones that did are restarted. */
        smp_resume_aps();
        acpi_sleep_finish_wake(3);
        pci_resume_all();
        devpm_resume_all();
        sched_thaw();
        fail("an AP did not park");
        return AE_BUSY;
    }
    uint32_t parked = 0;
    for (uint32_t i = 1; i < g_ncpus; i++)
        parked += g_cpus[i].parked ? 1 : 0;
    cpustate_capture_boot();
    if (!smp_prepare_trampoline(bsp_resume64, (uint64_t)(uintptr_t)(resume_stack + sizeof resume_stack), 0)) {
        smp_resume_aps();
        acpi_sleep_finish_wake(3);
        pci_resume_all();
        devpm_resume_all();
        sched_thaw();
        fail("no wake trampoline");
        return AE_NOMEM;
    }
    stats.last_suspend_ms = time_ms() - t0;
    klog("suspend: entering S3 (%u AP(s) parked, %llu ms to get here, waking vector 0x%llx)", parked,
         (unsigned long long)stats.last_suspend_ms, (unsigned long long)g_low_page);
    TEST_EVENT("SUSPEND_ENTER cycle=%u parked=%u", stats.cycles + 1, parked);
    uint32_t marker = resume_marker;
    cpu_cli();
    apic_suspend();
    hpet_suspend();
    bool resumed = false;
    if (wake_save(&bsp_ctx) == 0) {
        acpi_sleep_enter(3, (uint32_t)g_low_page);
        /* Still here: the platform ignored SLP_EN. Nothing was reset. */
    } else {
        resumed = true;
    }
    /* ---- back from S3 (or the sleep did not happen) ---- */
    uint64_t t1 = time_ms();
    gdt_set_kernel_stack(sched_current()->stack_top);
    if (resumed) {
        hpet_resume();
        acpi_sleep_early_wake(3);
        pic_resume();
        pit_resume();
        /* 2.0a (D-2.0a-9): IOMMU before the IOAPIC (its saved entries are in
         * remappable format) and before any device can DMA. */
        if (vtd_resume())
            fail("the IOMMU did not come back");
        apic_resume_bsp();
    }
    cpu_sti();
    uint32_t restarted = smp_resume_aps();
    int pcis = pci_resume_all();
    acpi_sleep_finish_wake(3);
    cpufreq_resume();
    int errs = devpm_resume_all();
    process_resync_clock();
    if (resumed)
        net_resume();
    sched_thaw();
    stats.last_resume_ms = time_ms() - t1;
    if (!resumed) {
        fail("the platform did not enter S3");
        return AE_IO;
    }
    stats.cycles++;
    stats.last_error[0] = 0;
    klog("suspend: resumed from S3 (cycle %u, waking vector path %s; %u AP(s) restarted, %d PCI register(s) "
         "restored, %d driver error(s), %llu ms)",
         stats.cycles, resume_marker != marker ? "taken" : "NOT taken", restarted, pcis, errs,
         (unsigned long long)stats.last_resume_ms);
    TEST_EVENT("SUSPEND_RESUMED cycle=%u aps=%u parked=%u pci=%d errors=%d resume_ms=%llu", stats.cycles, restarted,
               parked, pcis, errs, (unsigned long long)stats.last_resume_ms);
    if (errs)
        str_copy(stats.last_error, "a driver failed to resume", sizeof stats.last_error);
    return errs ? AE_IO : 0;
}

int suspend_enter(void)
{
    int r = enter_s3();
    udrv_suspend_end(); /* drivers may claim their devices again */
    return r;
}
