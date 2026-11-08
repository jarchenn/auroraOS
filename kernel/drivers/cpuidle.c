/* 1.4: CPU idle (MWAIT/HLT) and frequency scaling (see drivers/cpuidle.h). */
#include "drivers/cpuidle.h"
#include "drivers/acpi_aml.h"
#include "drivers/hpet.h"
#include "arch/cpu.h"
#include "arch/percpu.h"
#include "arch/x86_64/io.h"
#include "core/boot.h"
#include "core/log.h"
#include "core/time.h"
#include "memory/virtual.h"
#include "lib.h"

static bool use_mwait;
static uint32_t mwait_hint, mwait_ecx;
static const char *idle_reason = "not initialised";

#define MSR_PM_ENABLE 0x770
#define MSR_HWP_CAPABILITIES 0x771
#define MSR_HWP_REQUEST 0x774
#define MSR_PERF_CTL 0x199
#define MSR_PERF_STATUS 0x198
#define MSR_AMD_CPPC_CAP1 0xC00102B0u
#define MSR_AMD_CPPC_ENABLE 0xC00102B1u
#define MSR_AMD_CPPC_REQ 0xC00102B3u

enum { FREQ_NONE, FREQ_HWP, FREQ_CPPC, FREQ_ACPI };
static int freq_mech = FREQ_NONE;
static const char *freq_reason = "not initialised";
static struct acpi_pstate pst[ACPI_MAX_PSTATES];
static int npst;
static struct acpi_perf_reg pctl, psts;
static int cur_pstate = -1;
static bool policy_performance = true;
static uint8_t hwp_lowest, hwp_highest, hwp_guaranteed;
static uint32_t transitions, transition_errors;

int cpuidle_method(void) { return use_mwait ? 1 : 0; }
int cpufreq_pstate_count(void) { return freq_mech == FREQ_ACPI ? npst : freq_mech != FREQ_NONE ? 1 : 0; }

void cpuidle_enter(void)
{
    struct cpu *c = this_cpu();
    uint64_t t0 = rdtsc();
    c->idle_entries++;
    if (use_mwait) {
        cpu_cli();
        if (c->need_resched) {
            cpu_sti();
            return;
        }
        __asm__ volatile("monitor" : : "a"(&c->need_resched), "c"(0), "d"(0) : "memory");
        if (!c->need_resched)
            __asm__ volatile("sti; mwait" : : "a"(mwait_hint), "c"(mwait_ecx) : "memory");
        else
            cpu_sti();
    } else {
        cpu_sti_hlt();
    }
    uint64_t t1 = rdtsc();
    if (t1 > t0)
        c->idle_tsc += t1 - t0;
}

static void detect_idle(void)
{
    uint32_t a, b, c, d;
    cpuid(1, 0, &a, &b, &c, &d);
    bool monitor = c & (1u << 3);
    bool hypervisor = c & (1u << 31);
    const char *opt = boot_option("idle");
    cpuid(0, 0, &a, &b, &c, &d);
    uint32_t max = a;
    if (!monitor || max < 5) {
        idle_reason = "MONITOR/MWAIT not reported by CPUID";
        return;
    }
    if (opt && !strcmp(opt, "hlt")) {
        idle_reason = "idle=hlt";
        return;
    }
    if (hypervisor && !(opt && !strcmp(opt, "mwait"))) {
        /* Under a hypervisor HLT is the efficient exit; MWAIT either traps
         * or (QEMU TCG with several CPUs) returns at once. */
        idle_reason = "hypervisor present (idle=mwait overrides)";
        return;
    }
    cpuid(5, 0, &a, &b, &c, &d);
    if (!(c & 1)) {
        idle_reason = "CPUID leaf 5 lacks the MWAIT extensions";
        return;
    }
    /* ECX stays 0: MWAIT is entered right after STI (the STI shadow covers
     * it), so the "interrupts break MWAIT" extension is not needed, and
     * QEMU's TCG raises #GP for any non-zero ECX. */
    mwait_ecx = 0;
    /* Deepest C-state with at least one sub-state (EDX: 4 bits per Cn). */
    mwait_hint = 0;
    for (int n = 7; n >= 1; n--)
        if ((d >> (4 * n)) & 0xF) {
            mwait_hint = (uint32_t)((n - 1) << 4); /* C(n) -> hint (n-1) << 4 */
            break;
        }
    use_mwait = true;
    idle_reason = hypervisor ? "idle=mwait" : "CPUID leaf 5";
}

/* ---- frequency ------------------------------------------------------------------ */
static bool reg_write(const struct acpi_perf_reg *r, uint32_t v)
{
    if (r->space == 1) {
        if (r->bit_width <= 8)
            outb((uint16_t)r->address, (uint8_t)v);
        else if (r->bit_width <= 16)
            outw((uint16_t)r->address, (uint16_t)v);
        else
            outl((uint16_t)r->address, v);
        return true;
    }
    if (r->space == 0) {
        volatile uint8_t *m = vmm_map_mmio(r->address, 4, true);
        if (!m)
            return false;
        if (r->bit_width <= 8)
            *m = (uint8_t)v;
        else if (r->bit_width <= 16)
            *(volatile uint16_t *)m = (uint16_t)v;
        else
            *(volatile uint32_t *)m = v;
        return true;
    }
    if (r->space == 0x7F) {
        wrmsr(MSR_PERF_CTL, (rdmsr(MSR_PERF_CTL) & ~0xFFFFull) | (v & 0xFFFF));
        return true;
    }
    return false;
}

static bool reg_read(const struct acpi_perf_reg *r, uint32_t *v)
{
    if (r->space == 1) {
        *v = r->bit_width <= 8 ? inb((uint16_t)r->address)
             : r->bit_width <= 16 ? inw((uint16_t)r->address) : inl((uint16_t)r->address);
        return true;
    }
    if (r->space == 0) {
        volatile uint8_t *m = vmm_map_mmio(r->address, 4, true);
        if (!m)
            return false;
        *v = r->bit_width <= 8 ? *m : r->bit_width <= 16 ? *(volatile uint16_t *)m : *(volatile uint32_t *)m;
        return true;
    }
    if (r->space == 0x7F) {
        *v = (uint32_t)(rdmsr(MSR_PERF_STATUS) & 0xFFFF);
        return true;
    }
    return false;
}

static int set_pstate(int i)
{
    if (freq_mech != FREQ_ACPI || i < 0 || i >= npst)
        return AE_INVAL;
    if (!reg_write(&pctl, pst[i].control)) {
        transition_errors++;
        return AE_IO;
    }
    /* The status register reports the state once the transition is done. */
    uint32_t st = 0;
    bool ok = false;
    for (int k = 0; k < 1000 && !ok; k++) {
        if (!reg_read(&psts, &st))
            break;
        uint32_t mask = psts.bit_width >= 32 ? 0xFFFFFFFFu : (1u << psts.bit_width) - 1;
        ok = (st & mask) == (pst[i].status & mask);
        if (!ok)
            io_wait();
    }
    if (!ok) {
        transition_errors++;
        klog("cpufreq: P%d (%u MHz) not confirmed by the status register (read 0x%x, want 0x%x)", i, pst[i].mhz,
             st, pst[i].status);
        return AE_IO;
    }
    cur_pstate = i;
    transitions++;
    return 0;
}

static void apply_policy(void)
{
    if (freq_mech == FREQ_ACPI) {
        set_pstate(policy_performance ? 0 : npst - 1);
    } else if (freq_mech == FREQ_HWP) {
        /* min = lowest, max = highest, desired = 0 (autonomous), EPP:
         * 0x00 performance or 0x80 balanced-power */
        uint64_t req = (uint64_t)hwp_lowest | (uint64_t)hwp_highest << 8 | (uint64_t)(policy_performance ? 0x00 : 0x80) << 24;
        wrmsr(MSR_HWP_REQUEST, req);
        transitions++;
    } else if (freq_mech == FREQ_CPPC) {
        uint64_t req = (uint64_t)hwp_highest | (uint64_t)hwp_lowest << 8 | (uint64_t)(policy_performance ? 0x00 : 0x80) << 24;
        wrmsr(MSR_AMD_CPPC_REQ, req);
        transitions++;
    }
}

static void detect_freq(void)
{
    uint32_t a, b, c, d;
    cpuid(0, 0, &a, &b, &c, &d);
    uint32_t max = a;
    char vendor[13];
    memcpy(vendor, &b, 4);
    memcpy(vendor + 4, &d, 4);
    memcpy(vendor + 8, &c, 4);
    vendor[12] = 0;
    if (max >= 6) {
        cpuid(6, 0, &a, &b, &c, &d);
        if (a & (1u << 7)) { /* HWP */
            wrmsr(MSR_PM_ENABLE, 1);
            uint64_t cap = rdmsr(MSR_HWP_CAPABILITIES);
            hwp_highest = (uint8_t)cap;
            hwp_guaranteed = (uint8_t)(cap >> 8);
            hwp_lowest = (uint8_t)(cap >> 24);
            freq_mech = FREQ_HWP;
            freq_reason = "Intel HWP";
            return;
        }
    }
    cpuid(0x80000000u, 0, &a, &b, &c, &d);
    if (!strcmp(vendor, "AuthenticAMD") && a >= 0x80000008u) {
        cpuid(0x80000008u, 0, &a, &b, &c, &d);
        if (b & (1u << 27)) { /* CPPC MSRs */
            wrmsr(MSR_AMD_CPPC_ENABLE, 1);
            uint64_t cap = rdmsr(MSR_AMD_CPPC_CAP1);
            hwp_highest = (uint8_t)(cap >> 24);
            hwp_lowest = (uint8_t)cap;
            freq_mech = FREQ_CPPC;
            freq_reason = "AMD CPPC";
            return;
        }
    }
    npst = acpi_cpu_pstates(pst, ACPI_MAX_PSTATES, &pctl, &psts);
    if (npst <= 0) {
        npst = 0;
        freq_reason = "no HWP, no CPPC, no ACPI _PSS/_PCT";
        return;
    }
    if (pctl.space == 0x7F) {
        cpuid(1, 0, &a, &b, &c, &d);
        if (!(c & (1u << 7))) {
            npst = 0;
            freq_reason = "_PSS uses IA32_PERF_CTL but the CPU has no EIST";
            return;
        }
    }
    freq_mech = FREQ_ACPI;
    freq_reason = pctl.space == 1 ? "ACPI _PSS/_PCT (I/O register)"
                  : pctl.space == 0 ? "ACPI _PSS/_PCT (memory register)" : "ACPI _PSS/_PCT (IA32_PERF_CTL)";
}

int cpufreq_set_policy(const char *s, size_t n)
{
    if (n == 11 && !memcmp(s, "performance", 11))
        policy_performance = true;
    else if (n == 9 && !memcmp(s, "powersave", 9))
        policy_performance = false;
    else if (n >= 1 && n <= 2 && s[0] >= '0' && s[0] <= '9') {
        int i = s[0] - '0';
        if (n == 2) {
            if (s[1] < '0' || s[1] > '9')
                return AE_INVAL;
            i = i * 10 + (s[1] - '0');
        }
        return set_pstate(i);
    } else
        return AE_INVAL;
    if (freq_mech == FREQ_NONE)
        return AE_NOTSUP;
    apply_policy();
    return 0;
}

void cpufreq_resume(void)
{
    if (freq_mech == FREQ_HWP)
        wrmsr(MSR_PM_ENABLE, 1);
    else if (freq_mech == FREQ_CPPC)
        wrmsr(MSR_AMD_CPPC_ENABLE, 1);
    apply_policy();
}

void cpuidle_init_ap(void)
{
    if (freq_mech == FREQ_HWP) {
        wrmsr(MSR_PM_ENABLE, 1);
        apply_policy();
    } else if (freq_mech == FREQ_CPPC) {
        wrmsr(MSR_AMD_CPPC_ENABLE, 1);
        apply_policy();
    }
}

void cpuidle_init(void)
{
    detect_idle();
    detect_freq();
    apply_policy();
    klog("cpuidle: %s (%s); cpufreq: %s%s", use_mwait ? "MWAIT" : "HLT", idle_reason, freq_reason,
         freq_mech == FREQ_ACPI ? "" : "");
    if (freq_mech == FREQ_ACPI)
        for (int i = 0; i < npst; i++)
            klog("cpufreq: P%d %u MHz %u mW latency %u us control 0x%x status 0x%x", i, pst[i].mhz, pst[i].power_mw,
                 pst[i].latency_us, pst[i].control, pst[i].status);
    TEST_EVENT("CPUIDLE method=%s cpufreq=%s pstates=%d current=%d", use_mwait ? "mwait" : "hlt",
               freq_mech == FREQ_HWP ? "hwp" : freq_mech == FREQ_CPPC ? "cppc" : freq_mech == FREQ_ACPI ? "acpi" : "none",
               npst, cur_pstate);
}

size_t cpuidle_info(char *t, size_t cap)
{
    size_t n = 0;
    uint64_t hz = tsc_frequency();
    n += (size_t)k_snprintf(t + n, cap - n, "cpuidle method=%s reason=\"%s\" uptime_ms=%llu clock_us=%llu tsc_khz=%llu\n",
                            use_mwait ? "mwait" : "hlt", idle_reason, (unsigned long long)time_ms(),
                            (unsigned long long)(hpet_ns() / 1000), (unsigned long long)(hz / 1000));
    for (uint32_t i = 0; i < g_ncpus && n < cap - 128; i++) {
        struct cpu *c = &g_cpus[i];
        if (!c->online)
            continue;
        n += (size_t)k_snprintf(t + n, cap - n, "cpu index=%u idle_entries=%llu idle_us=%llu ticks=%llu idle_ticks=%llu\n",
                                i, (unsigned long long)c->idle_entries,
                                (unsigned long long)(hz ? c->idle_tsc / (hz / 1000000 ? hz / 1000000 : 1) : 0),
                                (unsigned long long)c->ticks, (unsigned long long)c->idle_ticks);
    }
    n += (size_t)k_snprintf(t + n, cap - n, "cpufreq mechanism=%s reason=\"%s\" pstates=%d current=%d policy=%s "
                            "transitions=%u errors=%u hwp_range=%u-%u guaranteed=%u\n",
                            freq_mech == FREQ_HWP ? "hwp" : freq_mech == FREQ_CPPC ? "cppc" : freq_mech == FREQ_ACPI ? "acpi" : "none",
                            freq_reason, npst, cur_pstate, policy_performance ? "performance" : "powersave", transitions,
                            transition_errors, hwp_lowest, hwp_highest, hwp_guaranteed);
    for (int i = 0; i < npst && n < cap - 96; i++)
        n += (size_t)k_snprintf(t + n, cap - n, "pstate index=%d mhz=%u power_mw=%u control=0x%x\n", i, pst[i].mhz,
                                pst[i].power_mw, pst[i].control);
    return n;
}
