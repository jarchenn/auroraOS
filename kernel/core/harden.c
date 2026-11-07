/* 0.9 hardening support: the stack protector's guard and failure handler,
 * expected-fault recovery for the self-tests, the self-tests themselves and
 * SYS_HARDEN. See docs/threat-model.md and docs/decisions.md (D-0.9-*). */
#include "core/harden.h"
#include "core/process.h"
#include "core/sched.h"
#include "core/log.h"
#include "core/panic.h"
#include "core/random.h"
#include "core/oom.h"
#include "core/kcov.h"
#include "fs/wlog.h"
#include "arch/cpu.h"
#include "arch/percpu.h"
#include "arch/x86_64/io.h"
#include "memory/heap.h"
#include "memory/virtual.h"
#include "kalloc.h"
#include "lib.h"

/* ---- stack protector (-fstack-protector-strong, global guard) ------------- */

uintptr_t __stack_chk_guard = 0x595e9fbd94fda766ull;

/* Runs before any function that could hold the old guard in its frame
 * returns: only _start and kmain_early (which never return) are on the
 * stack. */
__attribute__((no_stack_protector)) void harden_init_canary(void)
{
    uint64_t v = 0;
    uint32_t a, b, c, d;
    cpuid(1, 0, &a, &b, &c, &d);
    if (c & (1u << 30)) {
        for (int i = 0; i < 16; i++) {
            uint8_t ok;
            __asm__ volatile("rdrand %0; setc %1" : "=r"(v), "=qm"(ok));
            if (ok)
                break;
        }
    }
    v ^= rdtsc() * 0x9E3779B97F4A7C15ull;
    v &= ~0xFFull; /* a NUL low byte stops string overflows from copying it */
    __stack_chk_guard = v;
}

NORETURN void __stack_chk_fail(void);
NORETURN void __stack_chk_fail(void)
{
    harden_soft_fault(AURORA_HF_CANARY, "stack protector: canary overwritten",
                      (uint64_t)(uintptr_t)__builtin_return_address(0));
}

/* ---- expected faults ---------------------------------------------------------- */

struct armed {
    struct kjmp jb;
    struct aurora_harden_result *res;
    int expect_kind; /* AURORA_HF_* */
};
static struct armed *armed_on[MAX_CPUS];

bool harden_catch_fault(struct interrupt_frame *f)
{
    struct armed *a = armed_on[this_cpu()->index];
    if (!a || a->expect_kind != AURORA_HF_CPU)
        return false;
    armed_on[this_cpu()->index] = NULL;
    a->res->caught = 1;
    a->res->kind = AURORA_HF_CPU;
    a->res->vector = f->vector;
    a->res->error_code = f->error_code;
    a->res->cr2 = f->vector == 14 || f->vector == 8 ? read_cr2() : 0;
    a->res->rip = f->rip;
    /* Resume in kfault_longjmp on the armed context's stack. In 64-bit mode
     * IRETQ always reloads RSP, also for a return to ring 0. */
    f->rip = (uint64_t)(uintptr_t)kfault_longjmp;
    f->rdi = (uint64_t)(uintptr_t)&a->jb;
    f->rsp = (a->jb.rsp - 256) & ~15ull;
    f->rflags &= ~(1ull << 18); /* AC */
    return true;
}

NORETURN void harden_soft_fault(int kind, const char *what, uint64_t addr)
{
    struct armed *a = armed_on[this_cpu()->index];
    if (a && a->expect_kind == kind) {
        armed_on[this_cpu()->index] = NULL;
        a->res->caught = 1;
        a->res->kind = kind;
        a->res->cr2 = addr;
        str_copy(a->res->detail, what, sizeof a->res->detail);
        kfault_longjmp(&a->jb);
    }
    panic("%s (at %llx)", what, (unsigned long long)addr);
}

bool harden_ubsan_armed(void)
{
    struct armed *a = armed_on[this_cpu()->index];
    return a && a->expect_kind == AURORA_HF_UBSAN;
}

void harden_ubsan_report(const char *what)
{
    struct armed *a = armed_on[this_cpu()->index];
    if (a && a->expect_kind == AURORA_HF_UBSAN) {
        armed_on[this_cpu()->index] = NULL;
        a->res->caught = 1;
        a->res->kind = AURORA_HF_UBSAN;
        str_copy(a->res->detail, what, sizeof a->res->detail);
        kfault_longjmp(&a->jb);
    }
}

/* ---- self-tests ------------------------------------------------------------- */

#ifdef AURORA_TEST
typedef void (*voidfn)(void);

static uint8_t nx_data[16] = { 0xC3, 1 };          /* .data: RW, NX */
static const uint32_t ro_word = 0x52304441u;       /* .rodata: R, NX */

__attribute__((noinline)) static int recurse(int n)
{
    volatile uint8_t buf[512];
    buf[0] = (uint8_t)n;
    buf[511] = (uint8_t)(n >> 8);
    if (n > 1000000) /* never reached: the 32 KiB stack ends long before */
        return 0;
    return recurse(n + 1) + buf[0] + buf[511];
}

/* Overruns a local array just far enough to clobber the stack canary (which
 * -fstack-protector-strong places just below the saved RBP) without reaching
 * the caller's frame, so the epilogue's check fires in this function. */
__attribute__((noinline)) static void smash(volatile size_t n)
{
    char buf[16];
    memset(buf, 0x41, n);
    __asm__ volatile("" : : "r"(buf) : "memory");
}

static void call_ptr(uint64_t addr) { ((voidfn)(uintptr_t)addr)(); }

/* Stack guard check: [top - size, top) mapped, the page below unmapped,
 * and reading it faults. */
static bool guarded(uint64_t top, uint64_t size)
{
    uint64_t guard = top - size - PAGE_SIZE;
    extern int probe_read64(const uint64_t *addr, uint64_t *out);
    uint64_t v;
    return vmm_translate(top - 8) && vmm_translate(top - size) && !vmm_translate(guard) &&
           !vmm_translate(guard + PAGE_SIZE - 8) && probe_read64((const uint64_t *)(uintptr_t)guard, &v) != 0;
}

static void check_guards(struct aurora_harden_result *r)
{
    int stacks = 0, bad = 0;
    for (uint32_t i = 0; i < MAX_CPUS; i++) {
        if (!g_cpus[i].online && i != 0)
            continue;
        for (int k = 0; k < 2; k++) {
            stacks++;
            bad += !guarded(g_cpus[i].ist_top[k], IST_STACK_BYTES);
        }
    }
    for (int i = 0; i < sched_task_count(); i++) {
        struct task *t = sched_task_at(i);
        if (!t || t->state == TASK_UNUSED || t->state == TASK_DEAD)
            continue;
        stacks++;
        bad += !guarded(t->stack_top, t->slot < 0 ? KERNEL_STACK_SIZE : KSTACK_SIZE);
    }
    r->caught = bad == 0 && stacks > 0;
    r->kind = AURORA_HF_NONE;
    k_snprintf(r->detail, sizeof r->detail, "%d stacks checked (task + IST), %d without a guard page", stacks, bad);
}

static void run_test(int id, struct aurora_harden_result *r)
{
    static struct armed a;
    int kind = AURORA_HF_CPU;
    if (id == AURORA_HT_CANARY)
        kind = AURORA_HF_CANARY;
    else if (id >= AURORA_HT_HEAP_OVERFLOW && id <= AURORA_HT_DOUBLE_FREE)
        kind = AURORA_HF_HEAP;
    else if (id == AURORA_HT_UBSAN)
        kind = AURORA_HF_UBSAN;
    if (kind == AURORA_HF_HEAP && !kheap_debug()) {
        str_copy(r->detail, "heap debug mode is off in this build", sizeof r->detail);
        return;
    }
    uint8_t *heapbuf = NULL;
    if (id == AURORA_HT_NX_HEAP && !(heapbuf = kmalloc(64))) {
        str_copy(r->detail, "out of memory", sizeof r->detail);
        return;
    }
    uint64_t fl = irq_save();
    memset(&a, 0, sizeof a);
    a.res = r;
    a.expect_kind = kind;
    if (kfault_setjmp(&a.jb) == 0) {
        armed_on[this_cpu()->index] = &a;
        switch (id) {
        case AURORA_HT_NX_DATA:
            call_ptr((uint64_t)(uintptr_t)nx_data);
            break;
        case AURORA_HT_NX_STACK: {
            volatile uint8_t code[16] = { 0xC3 };
            call_ptr((uint64_t)(uintptr_t)code);
            break;
        }
        case AURORA_HT_NX_HEAP:
            heapbuf[0] = 0xC3;
            call_ptr((uint64_t)(uintptr_t)heapbuf);
            break;
        case AURORA_HT_TEXT_WRITE: {
            volatile uint8_t *t = (volatile uint8_t *)(uintptr_t)&recurse;
            *t = *t;
            break;
        }
        case AURORA_HT_RODATA_WRITE:
            *(volatile uint32_t *)(uintptr_t)&ro_word = 0;
            break;
        case AURORA_HT_SMAP_READ: {
            volatile uint64_t v = *(volatile uint64_t *)(uintptr_t)r->arg2;
            (void)v;
            break;
        }
        case AURORA_HT_SMAP_WRITE:
            *(volatile uint64_t *)(uintptr_t)r->arg2 = 0x5a5a;
            break;
        case AURORA_HT_SMEP:
            call_ptr(r->arg2);
            break;
        case AURORA_HT_STACK_OVERFLOW:
            recurse(0);
            break;
        case AURORA_HT_CANARY:
            smash(32); /* buf(16) + canary(8) + saved rbp(8): stops before the caller's frame */
            break;
        case AURORA_HT_HEAP_OVERFLOW: {
            volatile uint8_t *p = kmalloc(40);
            if (p) {
                p[43] = 1; /* 3 bytes past the end: in the redzone */
                kfree((void *)p);
            }
            break;
        }
        case AURORA_HT_HEAP_UAF: {
            volatile uint8_t *p = kmalloc(64);
            if (p) {
                kfree((void *)p);
                p[8] = 1; /* write after free */
                kheap_quarantine_flush();
            }
            break;
        }
        case AURORA_HT_DOUBLE_FREE: {
            void *p = kmalloc(32);
            if (p) {
                kfree(p);
                kfree(p);
            }
            break;
        }
        case AURORA_HT_UBSAN: {
            extern uint32_t harden_ubsan_trigger(volatile int);
            volatile uint32_t x = harden_ubsan_trigger(70); /* instrumented (ubsan_trigger.c) */
            (void)x;
            break;
        }
        }
        /* Reached only if nothing faulted. */
        armed_on[this_cpu()->index] = NULL;
    }
    irq_restore(fl);
    if (heapbuf)
        kfree(heapbuf);
    if (!r->detail[0]) {
        if (r->caught && r->kind == AURORA_HF_CPU)
            k_snprintf(r->detail, sizeof r->detail, "vector %llu error %llx", (unsigned long long)r->vector,
                       (unsigned long long)r->error_code);
        else if (!r->caught)
            str_copy(r->detail, "no fault: the access succeeded", sizeof r->detail);
    }
    if (id == AURORA_HT_STACK_OVERFLOW && r->caught && r->kind == AURORA_HF_CPU) {
        /* The fault address must lie in the current task's guard page. */
        struct task *t = sched_current();
        uint64_t guard = t->stack_top - KSTACK_SIZE - PAGE_SIZE;
        bool in_guard = r->cr2 >= guard && r->cr2 < guard + PAGE_SIZE;
        k_snprintf(r->detail, sizeof r->detail, "vector %llu, fault address %s the task's guard page",
                   (unsigned long long)r->vector, in_guard ? "inside" : "outside");
        r->arg2 = in_guard;
    }
    /* Kernel addresses stay in the kernel log (serial), not in user output. */
    if (r->caught && r->kind == AURORA_HF_CPU) {
        klog_serial("harden: self-test %d: vector %llu error %llx rip %llx cr2 %llx", id, (unsigned long long)r->vector,
             (unsigned long long)r->error_code, (unsigned long long)r->rip, (unsigned long long)r->cr2);
        bool user_addr = r->cr2 < 0x0000800000000000ull;
        r->rip = 0;
        if (!user_addr)
            r->cr2 = r->cr2 & 0xFFF; /* page offset only */
    } else if (r->caught) {
        r->cr2 = 0;
    }
}
#endif

/* ---- status and system call ------------------------------------------------- */

void harden_report(void)
{
    uint64_t cr0 = read_cr0(), cr4 = read_cr4();
    klog("harden: nx=%d wp=%d smep=%d smap=%d umip=%d stack-protector=%s heap-debug=%d ubsan=%s kcov=%s meltdown=%s (%s family %u)",
         g_cpu.nx, (int)((cr0 >> 16) & 1), (int)((cr4 >> 20) & 1), (int)((cr4 >> 21) & 1), (int)((cr4 >> 11) & 1),
#ifdef __SSP_STRONG__
         "strong",
#else
         "off",
#endif
         kheap_debug(),
#ifdef AURORA_UBSAN
         "on",
#else
         "off",
#endif
#ifdef AURORA_KCOV
         "on",
#else
         "off",
#endif
         g_cpu.meltdown, g_cpu.vendor, g_cpu.family);
}

static void fill_status(struct aurora_harden_status *s)
{
    memset(s, 0, sizeof *s);
    uint64_t cr0 = read_cr0(), cr4 = read_cr4();
    s->nx = g_cpu.nx;
    s->wp = (cr0 >> 16) & 1;
    s->smep = (cr4 >> 20) & 1;
    s->smap = (cr4 >> 21) & 1;
    s->umip = (cr4 >> 11) & 1;
#ifdef __SSP_STRONG__
    s->stack_protector = 2;
#endif
    s->ist_guards = 1;
    s->heap_debug = kheap_debug();
#ifdef AURORA_UBSAN
    s->ubsan = 1;
#endif
    s->kcov = kcov_available();
    s->aslr = 1;
    s->pie_programs = (uint32_t)process_pie_loads();
    random_status(s);
    str_copy(s->meltdown, g_cpu.meltdown ? g_cpu.meltdown : "unknown", sizeof s->meltdown);
    str_copy(s->cpu_vendor, g_cpu.vendor, sizeof s->cpu_vendor);
}

extern uint64_t ubsan_reports(void);

long sys_harden(struct process *p, uint64_t op, uint64_t arg, uint64_t out)
{
    switch (op) {
    case AURORA_HARDEN_STATUS: {
        struct aurora_harden_status s;
        fill_status(&s);
        return copy_to_user(p, out, &s, sizeof s);
    }
    case AURORA_HARDEN_OOM_STATS: {
        struct aurora_oom_stats s;
        oom_stats(&s);
        return copy_to_user(p, out, &s, sizeof s);
    }
    case AURORA_HARDEN_UBSAN_COUNT:
        return (long)ubsan_reports();
#ifdef AURORA_TEST
    case AURORA_HARDEN_SELFTEST: {
        if (p->uid != 0)
            return AE_PERM;
        if (arg == 0 || arg >= AURORA_HT_COUNT)
            return AE_INVAL;
        struct aurora_harden_result r;
        int c = copy_from_user(p, &r, out, sizeof r);
        if (c)
            return c;
        uint64_t arg2 = r.arg2;
        memset(&r, 0, sizeof r);
        r.arg2 = arg2;
        if ((arg == AURORA_HT_SMAP_READ || arg == AURORA_HT_SMAP_WRITE || arg == AURORA_HT_SMEP) &&
            (!user_range_ok(p, arg2, 8, arg == AURORA_HT_SMAP_WRITE) || arg2 >= 0x0000800000000000ull))
            return AE_FAULT; /* the page must be present, so only SMAP/SMEP can stop the access */
        if (arg == AURORA_HT_GUARDS)
            check_guards(&r);
        else
            run_test((int)arg, &r);
        return copy_to_user(p, out, &r, sizeof r);
    }
    case AURORA_HARDEN_RANDOM_UNSEED:
        if (p->uid != 0)
            return AE_PERM;
        random_test_unseed();
        return 0;
    case AURORA_HARDEN_WLOG_MARK: {
        char text[200];
        int n = copy_string_from_user(p, arg, text, sizeof text);
        if (n < 0)
            return n;
        return wlog_mark(text) ? 0 : AE_NODEV;
    }
#endif
    default:
        return AE_INVAL;
    }
}
