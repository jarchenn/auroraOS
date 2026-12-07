/* 0.8i time: HPET main counter, TSC calibration against it and the
 * invariant-TSC check (CPUID 0x80000007 EDX bit 8). The PIT stays the
 * scheduler's clock (D-0.8-9); the TSC is offered for fine-grained time
 * only when it is invariant. */
#include "drivers/hpet.h"
#include "drivers/acpi.h"
#include "drivers/acpi_tables.h"
#include "memory/virtual.h"
#include "core/time.h"
#include "core/log.h"
#include "core/random.h"
#include "arch/x86_64/io.h"
#include "lib.h"

static volatile uint64_t *hpet;
static uint64_t period_fs; /* femtoseconds per tick */
static uint64_t tsc_hz;
static bool tsc_invariant;
static uint64_t tsc_base, hpet_base_ns;

static uint64_t rd(unsigned off) { return hpet[off / 8]; }
static void wr(unsigned off, uint64_t v) { hpet[off / 8] = v; }

bool hpet_present(void) { return hpet != NULL; }
uint64_t hpet_period_fs(void) { return period_fs; }
uint64_t tsc_frequency(void) { return tsc_hz; }
bool tsc_is_invariant(void) { return tsc_invariant; }

static uint64_t resume_offset_ns; /* 1.4: keeps hpet_ns monotonic across S3 */

static uint64_t hpet_raw_ns(void)
{
    uint64_t t = rd(0xF0);
    /* ticks * period_fs / 1e6 without overflow for decades of uptime */
    return (t / 1000000ull) * period_fs + (t % 1000000ull) * period_fs / 1000000ull;
}

uint64_t hpet_ns(void)
{
    if (!hpet)
        return time_ms() * 1000000ull;
    return hpet_raw_ns() + resume_offset_ns;
}

/* S3 resets the HPET (counter 0, disabled) and the TSC. The clocks restart
 * where they stopped: monotonic time does not count the time asleep. */
static uint64_t suspended_ns;
static uint64_t hpet_cfg;

void hpet_suspend(void)
{
    if (!hpet)
        return;
    hpet_cfg = rd(0x10);
    suspended_ns = hpet_ns();
}

void hpet_resume(void)
{
    if (!hpet)
        return;
    wr(0x10, hpet_cfg & ~1ull);
    wr(0xF0, 0);
    wr(0x10, hpet_cfg | 1);
    resume_offset_ns = suspended_ns - hpet_raw_ns();
    tsc_base = rdtsc();
    hpet_base_ns = hpet_ns();
}

uint64_t time_ns_fine(void)
{
    if (tsc_hz && tsc_invariant) {
        uint64_t d = rdtsc() - tsc_base;
        return hpet_base_ns + (d / tsc_hz) * 1000000000ull + (d % tsc_hz) * 1000000000ull / tsc_hz;
    }
    return hpet_ns();
}

void hpet_init(void)
{
    uint32_t a, b, c, d;
    cpuid(0x80000000u, 0, &a, &b, &c, &d);
    if (a >= 0x80000007u) {
        cpuid(0x80000007u, 0, &a, &b, &c, &d);
        tsc_invariant = (d >> 8) & 1;
    }
    const struct acpi_info *ai = acpi_info();
    if (ai && ai->have_hpet && ai->hpet_address)
        hpet = vmm_map_mmio(ai->hpet_address, 1024, true);
    if (hpet) {
        uint64_t cap = rd(0x00);
        period_fs = cap >> 32;
        if (period_fs == 0 || period_fs > 100000000ull) { /* spec: at most 100 ns */
            klog("hpet: implausible period %llu fs; not used", (unsigned long long)period_fs);
            hpet = NULL;
        } else {
            wr(0x10, rd(0x10) | 1); /* ENABLE_CNF */
            klog("hpet: %llu fs period (%llu Hz), %u timers, %s counter", (unsigned long long)period_fs,
                 (unsigned long long)(1000000000000000ull / period_fs), (unsigned)((cap >> 8) & 0x1F) + 1,
                 (cap & (1u << 13)) ? "64-bit" : "32-bit");
        }
    } else {
        klog("hpet: not present; TSC calibrated against the PIT");
    }
    /* Calibrate the TSC over 100 ms of the reference clock. */
    uint64_t r0, r1, t0, t1;
    if (hpet) {
        uint64_t want = 100000000ull; /* ns */
        r0 = hpet_ns();
        t0 = rdtsc();
        while ((r1 = hpet_ns()) - r0 < want)
            cpu_pause();
        t1 = rdtsc();
    } else {
        uint64_t m = time_ms();
        while (time_ms() == m)
            cpu_pause();
        r0 = time_ms() * 1000000ull;
        t0 = rdtsc();
        while (time_ms() * 1000000ull - r0 < 100000000ull)
            cpu_pause();
        r1 = time_ms() * 1000000ull;
        t1 = rdtsc();
    }
    if (hpet) {
        /* Merge 0.8+0.9: the beat between the TSC and the HPET counter as
         * extra CSPRNG input. Mixed in but credited 0 bits: under emulation
         * both clocks come from the host's, so no entropy estimate could be
         * argued (D-0.9-8 credits only what it can justify; RDSEED, boot
         * jitter, interrupt timing and virtio-rng do the seeding). */
        uint64_t s[64];
        for (int i = 0; i < 64; i++) {
            uint64_t h = rd(0xF0);
            for (int spin = 0; spin < 100000 && rd(0xF0) == h; spin++)
                cpu_pause(); /* bounded: a stuck counter must not hang the boot */
            s[i] = rdtsc() ^ (h << 40);
        }
        random_add_device(s, sizeof s, 0, RANDOM_SRC_JITTER);
    }
    uint64_t dt = r1 - r0;
    tsc_hz = dt ? (t1 - t0) * 1000000000ull / dt : 0;
    tsc_base = t1;
    hpet_base_ns = hpet ? r1 : r1;
    klog("time: TSC %llu kHz (calibrated against %s), invariant %s%s", (unsigned long long)(tsc_hz / 1000),
         hpet ? "HPET" : "PIT", tsc_invariant ? "yes" : "no",
         tsc_invariant ? "" : " (TSC not used as a clock source)");
    TEST_EVENT("TIME hpet=%d period_fs=%llu tsc_khz=%llu invariant=%d", hpet ? 1 : 0,
               (unsigned long long)period_fs, (unsigned long long)(tsc_hz / 1000), tsc_invariant ? 1 : 0);
}

/* Cross-check of the three clocks over `ms` milliseconds of HPET time
 * (PIT time without an HPET): elapsed microseconds of each. */
void time_crosscheck(uint32_t ms, uint64_t *pit_us, uint64_t *hpet_us, uint64_t *tsc_us)
{
    uint64_t p0 = time_ms(), h0 = hpet_ns(), t0 = rdtsc();
    if (hpet)
        while (hpet_ns() - h0 < (uint64_t)ms * 1000000ull)
            cpu_pause();
    else
        while (time_ms() - p0 < ms)
            cpu_pause();
    uint64_t p1 = time_ms(), h1 = hpet_ns(), t1 = rdtsc();
    *pit_us = (p1 - p0) * 1000;
    *hpet_us = (h1 - h0) / 1000;
    *tsc_us = tsc_hz ? (t1 - t0) * 1000000ull / tsc_hz : 0;
}

/* ---- 1.8: one comparator as the profiler's NMI source ----------------------- */

static int nmi_timer = -1;
static uint64_t nmi_period;

/* Picks the highest timer that may be routed to an IOAPIC input in 16..23
 * (inputs no ISA device or PCI INTx line uses on the tested machines) and
 * returns that input, or -1. */
int hpet_nmi_timer_setup(uint32_t hz)
{
    if (!hpet || !hz)
        return -1;
    uint64_t cap = rd(0x00);
    int ntimers = (int)((cap >> 8) & 0x1F) + 1;
    for (int t = ntimers - 1; t >= 0; t--) {
        uint64_t conf = rd(0x100 + 0x20u * (unsigned)t);
        uint32_t routes = (uint32_t)(conf >> 32);
        klog("hpet: timer %d config %llx (route capability %08x)", t, (unsigned long long)conf, routes);
        for (int pin = 23; pin >= 16; pin--) {
            if (!(routes & (1u << pin)))
                continue;
            nmi_timer = t;
            nmi_period = 1000000000000000ull / period_fs / hz;
            if (nmi_period < 100)
                nmi_period = 100;
            /* edge triggered, one-shot, 64-bit, routed to `pin`, disabled for now */
            wr(0x100 + 0x20u * (unsigned)t, (uint64_t)pin << 9);
            return pin;
        }
    }
    return -1;
}

void hpet_nmi_timer_arm(bool first)
{
    if (nmi_timer < 0)
        return;
    unsigned base = 0x100 + 0x20u * (unsigned)nmi_timer;
    uint64_t now = rd(0xF0);
    uint64_t next = first ? now + nmi_period : rd(base + 8) + nmi_period;
    if ((int64_t)(next - now) < (int64_t)(nmi_period / 4))
        next = now + nmi_period / 2; /* we fell behind: skip ahead */
    wr(base + 8, next);
    if (first)
        wr(base, rd(base) | (1u << 2)); /* INT_ENB */
}

void hpet_nmi_timer_stop(void)
{
    if (nmi_timer < 0)
        return;
    unsigned base = 0x100 + 0x20u * (unsigned)nmi_timer;
    wr(base, rd(base) & ~(uint64_t)(1u << 2));
}
