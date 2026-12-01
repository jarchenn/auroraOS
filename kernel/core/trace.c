/* 1.8 tracing: per-CPU lock-free rings fed by static tracepoints
 * (see core/trace.h). The rings are allocated on the first START and
 * never freed. START drops unread records by moving the tail to the
 * head (a consumer-side operation, safe while producers run); the
 * counters are reported relative to their values at START. */
#include "core/trace.h"
#include "core/sched.h"
#include "core/process.h"
#include "core/boot.h"
#include "core/log.h"
#include "arch/percpu.h"
#include "arch/x86_64/io.h"
#include "memory/physical.h"
#include "drivers/hpet.h"
#include "kerr.h"
#include "lib.h"

#define RING_RECORDS 16384u /* power of two */
#define RING_PAGES ((RING_RECORDS * sizeof(struct slot) + 4095) / 4096)

struct slot {
    volatile uint64_t seq; /* index + 1 once published */
    struct aurora_trace_rec r;
};

struct ring {
    struct slot *s;
    volatile uint64_t head, tail;
    volatile uint64_t written, lost, read;
    uint64_t base_written, base_lost, base_read;
};

volatile uint32_t g_trace_mask;
static struct ring rings[MAX_CPUS];

uint32_t trace_task_id(const struct task *t)
{
    if (!t)
        return 0;
    return t->proc ? (uint32_t)t->tid : AURORA_TRACE_KTID + (uint32_t)t->id;
}

static void emit_on(struct ring *rg, uint32_t cpu, uint32_t type, uint32_t pid, uint64_t a, uint64_t b)
{
    struct slot *s = rg->s;
    if (!s)
        return;
    uint64_t h = __atomic_load_n(&rg->head, __ATOMIC_RELAXED);
    for (;;) {
        if (h - __atomic_load_n(&rg->tail, __ATOMIC_ACQUIRE) >= RING_RECORDS) {
            __atomic_add_fetch(&rg->lost, 1, __ATOMIC_RELAXED);
            return;
        }
        if (__atomic_compare_exchange_n(&rg->head, &h, h + 1, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            break;
    }
    struct slot *sl = &s[h & (RING_RECORDS - 1)];
    sl->r.tsc = rdtsc();
    sl->r.type = (uint16_t)type;
    sl->r.cpu = (uint8_t)cpu;
    sl->r.flags = 0;
    sl->r.pid = pid;
    sl->r.a = a;
    sl->r.b = b;
    __atomic_store_n(&sl->seq, h + 1, __ATOMIC_RELEASE);
    __atomic_add_fetch(&rg->written, 1, __ATOMIC_RELAXED);
}

void trace_emit(uint32_t type, uint64_t a, uint64_t b)
{
    struct cpu *c = this_cpu();
    struct task *t = c->current;
    uint32_t pid = (t && t->proc) ? (uint32_t)t->proc->pid : 0;
    emit_on(&rings[c->index], c->index, type, pid, a, b);
}

void trace_sched_switch(const struct task *prev, const struct task *next)
{
    uint64_t name = 0;
    memcpy(&name, next->name, MIN(sizeof name, sizeof next->name));
    struct cpu *c = this_cpu();
    uint32_t pid = next->proc ? (uint32_t)next->proc->pid : 0;
    emit_on(&rings[c->index], c->index, AURORA_TR_SCHED_SWITCH, pid,
            (uint64_t)trace_task_id(prev) | (uint64_t)trace_task_id(next) << 32, name);
}

static bool alloc_rings(void)
{
    for (uint32_t i = 0; i < g_ncpus && i < MAX_CPUS; i++) {
        if (rings[i].s)
            continue;
        phys_addr_t pa = pmm_alloc_contig(RING_PAGES);
        if (!pa)
            return false;
        rings[i].s = phys_to_virt(pa);
        rings[i].head = rings[i].tail = 0;
    }
    return true;
}

/* Copies published records of one CPU into kbuf (consuming them). */
static size_t drain(struct ring *rg, struct aurora_trace_rec *out, size_t max)
{
    if (!rg->s)
        return 0;
    uint64_t t = rg->tail, h = __atomic_load_n(&rg->head, __ATOMIC_ACQUIRE);
    size_t n = 0;
    while (t < h && n < max) {
        struct slot *sl = &rg->s[t & (RING_RECORDS - 1)];
        if (__atomic_load_n(&sl->seq, __ATOMIC_ACQUIRE) != t + 1)
            break; /* reserved but not yet published */
        out[n++] = sl->r;
        t++;
    }
    __atomic_store_n(&rg->tail, t, __ATOMIC_RELEASE);
    __atomic_add_fetch(&rg->read, n, __ATOMIC_RELAXED);
    return n;
}

#define BENCH_ENABLED_MAX (RING_RECORDS / 2)

static long bench(struct process *p, uint64_t iters, uint64_t ubuf)
{
    if (g_trace_mask)
        return AE_BUSY;
    if (!alloc_rings())
        return AE_NOMEM;
    if (iters == 0 || iters > 100000000ull)
        iters = 1000000;
    struct aurora_trace_bench b;
    memset(&b, 0, sizeof b);
    b.iterations = iters;
    b.iterations_enabled = MIN(iters, (uint64_t)BENCH_ENABLED_MAX);
    uint64_t f = irq_save();
    uint64_t t0 = rdtsc();
    for (uint64_t i = 0; i < iters; i++)
        __asm__ volatile("" : : "r"(i) : "memory");
    uint64_t t1 = rdtsc();
    for (uint64_t i = 0; i < iters; i++) {
        TRACE(AURORA_TRC_TEST, AURORA_TR_BENCH, i, 0);
        __asm__ volatile("" : : "r"(i) : "memory");
    }
    uint64_t t2 = rdtsc();
    struct ring *rg = &rings[this_cpu()->index];
    rg->tail = rg->head; /* room for the enabled loop */
    __atomic_store_n(&g_trace_mask, AURORA_TRC_TEST, __ATOMIC_RELEASE);
    uint64_t t3 = rdtsc();
    for (uint64_t i = 0; i < b.iterations_enabled; i++) {
        TRACE(AURORA_TRC_TEST, AURORA_TR_BENCH, i, 0);
        __asm__ volatile("" : : "r"(i) : "memory");
    }
    uint64_t t4 = rdtsc();
    __atomic_store_n(&g_trace_mask, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&rg->tail, __atomic_load_n(&rg->head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    irq_restore(f);
    b.cycles_empty = t1 - t0;
    b.cycles_disabled = t2 - t1;
    b.cycles_enabled = t4 - t3;
    return copy_to_user(p, ubuf, &b, sizeof b);
}

static struct aurora_trace_rec bounce[512];

long sys_trace(struct process *p, uint64_t op, uint64_t arg, uint64_t buf, uint64_t len)
{
    if (p->uid != 0)
        return AE_PERM;
    switch (op) {
    case AURORA_TRACE_START:
        if (!alloc_rings())
            return AE_NOMEM;
        __atomic_store_n(&g_trace_mask, 0, __ATOMIC_RELEASE);
        for (uint32_t i = 0; i < MAX_CPUS; i++) {
            struct ring *rg = &rings[i];
            __atomic_store_n(&rg->tail, __atomic_load_n(&rg->head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
            rg->base_written = rg->written;
            rg->base_lost = rg->lost;
            rg->base_read = rg->read;
        }
        __atomic_store_n(&g_trace_mask, (uint32_t)arg & AURORA_TRC_ALL & ~AURORA_TRC_TEST, __ATOMIC_RELEASE);
        klog("trace: started, categories 0x%x", (unsigned)g_trace_mask);
        return 0;
    case AURORA_TRACE_STOP:
        __atomic_store_n(&g_trace_mask, 0, __ATOMIC_RELEASE);
        return 0;
    case AURORA_TRACE_READ: {
        if (arg >= MAX_CPUS)
            return AE_INVAL;
        size_t max = (size_t)MIN(len / sizeof(struct aurora_trace_rec), (uint64_t)ARRAY_LEN(bounce));
        size_t n = drain(&rings[arg], bounce, max);
        if (n && copy_to_user(p, buf, bounce, n * sizeof bounce[0]))
            return AE_FAULT;
        return (long)(n * sizeof bounce[0]);
    }
    case AURORA_TRACE_STATS: {
        struct aurora_trace_stats st;
        memset(&st, 0, sizeof st);
        st.enabled_mask = g_trace_mask;
        st.ncpus = g_ncpus_online;
        st.ring_records = RING_RECORDS;
        st.tsc_hz = tsc_frequency();
        for (int i = 0; i < MAX_CPUS; i++) {
            st.written[i] = rings[i].written - rings[i].base_written;
            st.lost[i] = rings[i].lost - rings[i].base_lost;
            st.read[i] = rings[i].read - rings[i].base_read;
        }
        return copy_to_user(p, buf, &st, sizeof st);
    }
    case AURORA_TRACE_BENCH:
        return bench(p, arg, buf);
    default:
        return AE_INVAL;
    }
}
