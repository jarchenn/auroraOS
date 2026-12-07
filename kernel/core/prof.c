/* 1.8 sampling profiler and the central NMI dispatch (see core/prof.h).
 *
 * Source: QEMU's TCG CPUs have no PMU (CPUID 0xA reports version 0) and
 * WHPX is not available on the development host, so samples are driven by
 * an HPET comparator delivered as an NMI to every CPU (D-1.8-2). NMIs
 * sample code that runs with interrupts disabled too, which a maskable
 * timer could not. */
#include "core/prof.h"
#include "core/sched.h"
#include "core/process.h"
#include "core/boot.h"
#include "core/log.h"
#include "core/panic.h"
#include "core/gdbstub.h"
#include "core/crashdump.h"
#include "arch/cpu.h"
#include "arch/percpu.h"
#include "arch/x86_64/io.h"
#include "drivers/apic.h"
#include "drivers/hpet.h"
#include "memory/physical.h"
#include "abi/aurora_abi.h"
#include "kerr.h"
#include "lib.h"

#define PROF_SAMPLES 16384u /* per CPU, power of two */
#define PROF_PAGES ((PROF_SAMPLES * sizeof(struct aurora_prof_sample) + 4095) / 4096)

struct pring {
    struct aurora_prof_sample *s;
    volatile uint64_t head, tail; /* single producer: this CPU's NMI handler */
    volatile uint64_t nmis, samples, lost;
};

static struct pring prings[MAX_CPUS];
static volatile bool running;
static bool configured; /* the comparator has been routed at least once */
static int pin = -1;
static uint32_t rate_hz;
static uint32_t pmu_version;
static uint64_t unexplained_nmis;

/* 0.9: user programs are static PIEs loaded at a random base; the host
 * tools subtract it to symbolize (tools/aurora_prof.py). */
static uint64_t proc_load_bias(const struct process *p)
{
    return p->load_bias;
}

void prof_init(void)
{
    uint32_t a, b, c, d;
    cpuid(0, 0, &a, &b, &c, &d);
    if (a >= 0xA) {
        cpuid(0xA, 0, &a, &b, &c, &d);
        pmu_version = a & 0xFF;
    }
    klog("prof: architectural PMU version %u%s; sampling source: HPET comparator as broadcast NMI%s",
         pmu_version, pmu_version ? "" : " (none)", hpet_present() ? "" : " (unavailable: no HPET)");
}

bool prof_nmi(struct interrupt_frame *f)
{
    if (!configured)
        return false;
    struct cpu *c = this_cpu();
    struct pring *r = &prings[c->index];
    r->nmis++;
    if (c->index == 0 && running) {
        /* The comparator's NMI reaches the boot CPU only (QEMU's IOAPIC
         * does not broadcast an NMI to physical destination 0xFF), so the
         * boot CPU forwards it: one NMI per tick on every CPU. */
        hpet_nmi_timer_arm(false);
        if (g_ncpus_online > 1)
            lapic_broadcast_nmi();
    }
    if (!running || !r->s)
        return true; /* a late NMI after STOP */
    uint64_t h = r->head;
    if (h - __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE) >= PROF_SAMPLES) {
        r->lost++;
        return true;
    }
    struct aurora_prof_sample *s = &r->s[h & (PROF_SAMPLES - 1)];
    struct task *t = c->current;
    struct process *p = t ? t->proc : NULL;
    s->rip = f->rip;
    s->user = (f->cs & 3) == 3;
    s->cpu = (uint8_t)c->index;
    s->idle = t && t->idle;
    s->pad = 0;
    s->pid = p ? (uint32_t)p->pid : 0;
    s->load_bias = (p && s->user) ? proc_load_bias(p) : 0;
    memset(s->comm, 0, sizeof s->comm);
    if (p)
        memcpy(s->comm, p->name, MIN(sizeof s->comm - 1, sizeof p->name));
    else if (t)
        memcpy(s->comm, t->name, MIN(sizeof s->comm - 1, sizeof t->name));
    __atomic_store_n(&r->head, h + 1, __ATOMIC_RELEASE);
    r->samples++;
    return true;
}

void nmi_dispatch(struct interrupt_frame *f)
{
    if (gdbstub_nmi(f))
        return; /* parked while the debugger had the machine stopped */
    if (crash_nmi(f))
        return; /* not reached: a panicking CPU stops the others for good */
    if (prof_nmi(f))
        return;
    if ((f->cs & 3) == 0)
        panic_exception(f); /* unexplained NMI in the kernel: as before 1.8 */
    __atomic_add_fetch(&unexplained_nmis, 1, __ATOMIC_RELAXED);
}

static struct aurora_prof_sample bounce[256];

static long start(uint64_t hz)
{
    if (running)
        return AE_BUSY;
    if (!hpet_present() || !apic_active())
        return AE_NOTSUP;
    if (hz == 0)
        hz = 1000;
    if (hz > 10000)
        return AE_INVAL;
    for (uint32_t i = 0; i < g_ncpus && i < MAX_CPUS; i++) {
        if (!prings[i].s) {
            phys_addr_t pa = pmm_alloc_contig(PROF_PAGES);
            if (!pa)
                return AE_NOMEM;
            prings[i].s = phys_to_virt(pa);
        }
        __atomic_store_n(&prings[i].tail, prings[i].head, __ATOMIC_RELEASE);
        prings[i].nmis = prings[i].samples = prings[i].lost = 0;
    }
    pin = hpet_nmi_timer_setup((uint32_t)hz);
    if (pin < 0)
        return AE_NOTSUP;
    rate_hz = (uint32_t)hz;
    configured = true;
    __atomic_store_n(&running, true, __ATOMIC_RELEASE);
    ioapic_route_gsi_nmi((uint32_t)pin, false);
    hpet_nmi_timer_arm(true);
    klog("prof: sampling at %u Hz (HPET -> IOAPIC input %d -> NMI on every CPU)", rate_hz, pin);
    return 0;
}

static void stop(void)
{
    if (!running)
        return;
    __atomic_store_n(&running, false, __ATOMIC_RELEASE);
    hpet_nmi_timer_stop();
    ioapic_route_gsi_nmi((uint32_t)pin, true);
}

long sys_prof(struct process *p, uint64_t op, uint64_t arg, uint64_t buf, uint64_t len)
{
    if (p->uid != 0)
        return AE_PERM;
    switch (op) {
    case AURORA_PROF_START: return start(arg);
    case AURORA_PROF_STOP: stop(); return 0;
    case AURORA_PROF_READ: {
        if (arg >= MAX_CPUS)
            return AE_INVAL;
        struct pring *r = &prings[arg];
        if (!r->s)
            return 0;
        size_t max = (size_t)MIN(len / sizeof(struct aurora_prof_sample), (uint64_t)ARRAY_LEN(bounce));
        uint64_t t = r->tail, h = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
        size_t n = 0;
        while (t < h && n < max)
            bounce[n++] = r->s[t++ & (PROF_SAMPLES - 1)];
        __atomic_store_n(&r->tail, t, __ATOMIC_RELEASE);
        if (n && copy_to_user(p, buf, bounce, n * sizeof bounce[0]))
            return AE_FAULT;
        return (long)(n * sizeof bounce[0]);
    }
    case AURORA_PROF_STATS: {
        struct aurora_prof_stats st;
        memset(&st, 0, sizeof st);
        st.running = running;
        st.rate_hz = rate_hz;
        st.source = configured || (hpet_present() && apic_active()) ? 1 : 0;
        st.pmu_version = pmu_version;
        st.hpet_pin = (uint32_t)pin;
        for (int i = 0; i < MAX_CPUS; i++) {
            st.nmis[i] = prings[i].nmis;
            st.samples[i] = prings[i].samples;
            st.lost[i] = prings[i].lost;
        }
        return copy_to_user(p, buf, &st, sizeof st);
    }
    default: return AE_INVAL;
    }
}
