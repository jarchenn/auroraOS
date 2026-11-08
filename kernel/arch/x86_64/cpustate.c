/* 1.4: CPU control state across INIT and S3 (see core/cpustate.h). */
#include "core/cpustate.h"
#include "arch/cpu.h"
#include "arch/x86_64/io.h"
#include "lib.h"

#define MSR_MTRRCAP 0xFE
#define MSR_MTRR_DEF 0x2FF
static const uint32_t fixed_msrs[11] = { 0x250, 0x258, 0x259, 0x268, 0x269, 0x26A,
                                         0x26B, 0x26C, 0x26D, 0x26E, 0x26F };

static struct cpu_state boot_state;

const struct cpu_state *cpustate_boot(void) { return &boot_state; }

void cpustate_capture_boot(void)
{
    struct cpu_state *s = &boot_state;
    s->cr0 = read_cr0();
    s->cr4 = read_cr4();
    s->efer = rdmsr(MSR_EFER);
    s->have_pat = g_cpu.pat;
    if (s->have_pat)
        s->pat = rdmsr(MSR_PAT);
    uint32_t a, b, c, d;
    cpuid(1, 0, &a, &b, &c, &d);
    s->have_mtrr = d & (1u << 12);
    if (s->have_mtrr) {
        uint64_t cap = rdmsr(MSR_MTRRCAP);
        s->mtrr_vcnt = (uint32_t)(cap & 0xFF);
        if (s->mtrr_vcnt > CPUSTATE_MAX_VAR_MTRR)
            s->mtrr_vcnt = CPUSTATE_MAX_VAR_MTRR;
        s->mtrr_fixed = cap & (1u << 8);
        s->mtrr_def = rdmsr(MSR_MTRR_DEF);
        for (uint32_t i = 0; i < s->mtrr_vcnt; i++) {
            s->mtrr_var[i][0] = rdmsr(0x200 + 2 * i);
            s->mtrr_var[i][1] = rdmsr(0x201 + 2 * i);
        }
        if (s->mtrr_fixed)
            for (int i = 0; i < 11; i++)
                s->mtrr_fix[i] = rdmsr(fixed_msrs[i]);
    }
}

static bool mtrrs_differ(const struct cpu_state *s)
{
    if (rdmsr(MSR_MTRR_DEF) != s->mtrr_def)
        return true;
    for (uint32_t i = 0; i < s->mtrr_vcnt; i++)
        if (rdmsr(0x200 + 2 * i) != s->mtrr_var[i][0] || rdmsr(0x201 + 2 * i) != s->mtrr_var[i][1])
            return true;
    if (s->mtrr_fixed)
        for (int i = 0; i < 11; i++)
            if (rdmsr(fixed_msrs[i]) != s->mtrr_fix[i])
                return true;
    return false;
}

void cpustate_restore(const struct cpu_state *s)
{
    if (!s->cr0)
        return; /* never captured */
    wrmsr(MSR_EFER, s->efer);
    if (s->have_mtrr && mtrrs_differ(s)) {
        /* Intel SDM 11.11.8: caches off, flush, MTRRs off, write, on. */
        uint64_t cr0 = read_cr0();
        __asm__ volatile("mov %0, %%cr0" : : "r"((cr0 | (1ull << 30)) & ~(1ull << 29)) : "memory");
        __asm__ volatile("wbinvd" ::: "memory");
        write_cr3(read_cr3());
        wrmsr(MSR_MTRR_DEF, s->mtrr_def & ~(3ull << 10));
        for (uint32_t i = 0; i < s->mtrr_vcnt; i++) {
            wrmsr(0x200 + 2 * i, s->mtrr_var[i][0]);
            wrmsr(0x201 + 2 * i, s->mtrr_var[i][1]);
        }
        if (s->mtrr_fixed)
            for (int i = 0; i < 11; i++)
                wrmsr(fixed_msrs[i], s->mtrr_fix[i]);
        wrmsr(MSR_MTRR_DEF, s->mtrr_def);
        __asm__ volatile("wbinvd" ::: "memory");
    }
    if (s->have_pat)
        wrmsr(MSR_PAT, s->pat);
    __asm__ volatile("mov %0, %%cr4" : : "r"(s->cr4) : "memory");
    __asm__ volatile("mov %0, %%cr0" : : "r"(s->cr0) : "memory");
    write_cr3(read_cr3()); /* flush translations made under the old memory types */
}
