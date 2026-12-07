/* Panic path: no heap, no locks, no complex rendering. Logs to serial and the
 * framebuffer diagnostic console, then halts with interrupts disabled. */
#include "core/panic.h"
#include "core/log.h"
#include "arch/cpu.h"
#include "arch/x86_64/io.h"
#include "drivers/serial.h"
#include "graphics/console.h"
#include "drivers/apic.h"
#include "arch/percpu.h"
#include "core/pstore.h"
#include "lib.h"
#include "core/crashdump.h"
#include "core/bootcount.h"
#include "core/power.h"
#include "drivers/hpet.h"

static volatile int panicking;
static char panic_buf[512];
static char panic_msg[256]; /* 1.8: the first line, for the crash dump */

bool panic_in_progress(void) { return __atomic_load_n(&panicking, __ATOMIC_ACQUIRE) != 0; }

static void out(const char *s)
{
    serial_write(s, strlen(s));
    console_write(s);
    pstore_panic_append(s);
}

static void outf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    k_vsnprintf(panic_buf, sizeof panic_buf, fmt, ap);
    va_end(ap);
    out(panic_buf);
}

static NORETURN void halt_forever(void);

/* 2.3: a trial boot of a new system restarts instead of halting, so the
 * boot counter can roll back without anyone at the machine. */
static NORETURN void finish(void)
{
    if (bootcount_reboot_on_panic()) {
        out("Trial boot of an update: restarting in 3 seconds.\n");
        uint64_t t0 = rdtsc();
        while (rdtsc() - t0 < 3ull * tsc_frequency())
            cpu_pause();
        machine_reset(true);
    }
    out("System halted.\n");
    halt_forever();
}

static NORETURN void halt_forever(void)
{
    for (;;) {
        cpu_cli();
        cpu_hlt();
    }
}

/* IPI_HALT_VECTOR handler: another CPU panicked. */
NORETURN void panic_halt_ipi(void);
NORETURN void panic_halt_ipi(void) { halt_forever(); }

static bool enter_panic(void)
{
    cpu_cli();
    if (__atomic_exchange_n(&panicking, 1, __ATOMIC_SEQ_CST)) {
        /* Recursive panic: emit the bare minimum and stop. */
        serial_write("\nAURORA_PANIC (recursive)\n", 26);
        return false;
    }
    /* Stop the other CPUs so they cannot interleave output or keep changing
     * state; never wait for the log lock a halted CPU may hold. */
    if (g_ncpus_online > 1 && apic_active())
        lapic_broadcast_ipi(IPI_HALT_VECTOR);
    klog_force_unlock();
    klog_set_console(false);
    console_begin_panic();
    pstore_panic_begin();
    return true;
}

static void backtrace(uint64_t rbp)
{
    out("backtrace:\n");
    for (int i = 0; i < 16 && rbp; i++) {
        /* Only follow frames inside the kernel higher half and aligned. */
        if (rbp < 0xffff800000000000ull || (rbp & 7))
            break;
        uint64_t *frame = (uint64_t *)(uintptr_t)rbp;
        uint64_t ret = frame[1];
        if (!ret)
            break;
        outf("  #%d %016llx\n", i, (unsigned long long)ret);
        rbp = frame[0];
    }
}

void panic(const char *fmt, ...)
{
    /* 1.8: this frame's registers for the crash dump (callee-saved ones,
     * the stack and frame pointers and a RIP inside panic: enough for a
     * debugger to unwind to the caller). */
    struct interrupt_frame regs;
    memset(&regs, 0, sizeof regs);
    __asm__ volatile("lea 1f(%%rip), %%rax\n1:\n\tmov %%rax, %0\n\tmov %%rsp, %1\n\tmov %%rbp, %2\n\t"
                     "mov %%rbx, %3\n\tmov %%r12, %4\n\tmov %%r13, %5\n\tmov %%r14, %6\n\tmov %%r15, %7"
                     : "=m"(regs.rip), "=m"(regs.rsp), "=m"(regs.rbp), "=m"(regs.rbx), "=m"(regs.r12),
                       "=m"(regs.r13), "=m"(regs.r14), "=m"(regs.r15)
                     :
                     : "rax");
    regs.cs = GDT_KERNEL_CODE;
    regs.ss = GDT_KERNEL_DATA;
    regs.rflags = cpu_flags();
    if (!enter_panic())
        halt_forever();
    out("\n*** AURORA_PANIC ***\n");
    outf("on cpu %u of %u online\n", this_cpu()->index, g_ncpus_online);
    va_list ap;
    va_start(ap, fmt);
    k_vsnprintf(panic_buf, sizeof panic_buf, fmt, ap);
    va_end(ap);
    out(panic_buf);
    out("\n");
    str_copy(panic_msg, panic_buf, sizeof panic_msg);
    backtrace((uint64_t)(uintptr_t)__builtin_frame_address(0));
    crashdump_write(&regs, panic_msg);
    finish();
}

static const char *exception_names[32] = {
    "Divide error", "Debug", "NMI", "Breakpoint", "Overflow", "BOUND range exceeded",
    "Invalid opcode", "Device not available", "Double fault", "Coprocessor segment overrun",
    "Invalid TSS", "Segment not present", "Stack-segment fault", "General protection fault",
    "Page fault", "Reserved", "x87 FP exception", "Alignment check", "Machine check",
    "SIMD FP exception", "Virtualization exception", "Control protection", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved", "Reserved", "Hypervisor injection",
    "VMM communication", "Security exception", "Reserved",
};

void panic_exception(const struct interrupt_frame *f)
{
    if (!enter_panic())
        halt_forever();
    uint64_t v = f->vector;
    out("\n*** AURORA_PANIC ***\n");
    outf("on cpu %u of %u online\n", this_cpu()->index, g_ncpus_online);
    outf("CPU exception %llu: %s\n", (unsigned long long)v, v < 32 ? exception_names[v] : "?");
    outf("error_code=%016llx  rip=%016llx  cs=%04llx  rflags=%016llx\n",
         (unsigned long long)f->error_code, (unsigned long long)f->rip,
         (unsigned long long)f->cs, (unsigned long long)f->rflags);
    if (v == 14) {
        uint64_t cr2 = read_cr2();
        uint64_t e = f->error_code;
        outf("CR2=%016llx  (%s, %s, %s%s%s)\n", (unsigned long long)cr2,
             (e & 1) ? "protection violation" : "page not present",
             (e & 2) ? "write" : "read",
             (e & 4) ? "user" : "supervisor",
             (e & 8) ? ", reserved bit set" : "",
             (e & 16) ? ", instruction fetch" : "");
        if (cr2 < 4096)
            out("hint: NULL pointer dereference\n");
    }
    outf("rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n", (unsigned long long)f->rax,
         (unsigned long long)f->rbx, (unsigned long long)f->rcx, (unsigned long long)f->rdx);
    outf("rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n", (unsigned long long)f->rsi,
         (unsigned long long)f->rdi, (unsigned long long)f->rbp, (unsigned long long)f->rsp);
    outf("r8 =%016llx r9 =%016llx r10=%016llx r11=%016llx\n", (unsigned long long)f->r8,
         (unsigned long long)f->r9, (unsigned long long)f->r10, (unsigned long long)f->r11);
    outf("r12=%016llx r13=%016llx r14=%016llx r15=%016llx\n", (unsigned long long)f->r12,
         (unsigned long long)f->r13, (unsigned long long)f->r14, (unsigned long long)f->r15);
    outf("cr0=%016llx cr3=%016llx cr4=%016llx ss=%04llx\n", (unsigned long long)read_cr0(),
         (unsigned long long)read_cr3(), (unsigned long long)read_cr4(), (unsigned long long)f->ss);
    if (v != 8)
        backtrace(f->rbp);
    k_snprintf(panic_msg, sizeof panic_msg, "CPU exception %llu at rip %016llx", (unsigned long long)v,
               (unsigned long long)f->rip);
    crashdump_write(f, panic_msg);
    finish();
}
