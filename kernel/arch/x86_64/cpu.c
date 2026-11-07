#include "arch/cpu.h"
#include "arch/x86_64/io.h"
#include "lib.h"

struct cpu_features g_cpu;

void cpu_enable_sse(void)
{
    /* CR0: MP set, EM and TS clear (no lazy FPU switching); CR4: OSFXSR and
     * OSXMMEXCPT so user code may use SSE and get #XM for unmasked faults.
     * APs copy CR0/CR4 from the boot CPU (smp.c). */
    uint64_t cr0 = read_cr0();
    cr0 = (cr0 | (1ull << 1)) & ~((1ull << 2) | (1ull << 3));
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
    uint64_t cr4 = read_cr4() | (1ull << 9) | (1ull << 10);
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
    __asm__ volatile("fninit");
}

void cpu_detect(void)
{
    uint32_t a, b, c, d;
    cpuid(0, 0, &a, &b, &c, &d);
    memcpy(g_cpu.vendor + 0, &b, 4);
    memcpy(g_cpu.vendor + 4, &d, 4);
    memcpy(g_cpu.vendor + 8, &c, 4);
    g_cpu.vendor[12] = '\0';
    uint32_t max = a;
    if (max >= 1) {
        cpuid(1, 0, &a, &b, &c, &d);
        g_cpu.apic = d & (1u << 9);
        g_cpu.pat = d & (1u << 16);
        g_cpu.x2apic = c & (1u << 21);
        g_cpu.rdrand = c & (1u << 30);
        uint32_t fam = (a >> 8) & 0xF;
        g_cpu.family = fam + (fam == 0xF ? ((a >> 20) & 0xFF) : 0);
        g_cpu.model = ((a >> 4) & 0xF) | (fam >= 6 ? ((a >> 12) & 0xF0) : 0);
    }
    if (max >= 7) {
        /* 0.9: protection and entropy features (leaf 7, subleaf 0). */
        cpuid(7, 0, &a, &b, &c, &d);
        g_cpu.smep = b & (1u << 7);
        g_cpu.rdseed = b & (1u << 18);
        g_cpu.smap = b & (1u << 20);
        g_cpu.umip = c & (1u << 2);
        g_cpu.arch_cap = d & (1u << 29);
    }
    cpuid(0x80000000, 0, &a, &b, &c, &d);
    uint32_t emax = a;
    if (emax >= 0x80000001) {
        cpuid(0x80000001, 0, &a, &b, &c, &d);
        g_cpu.nx = d & (1u << 20);
    }
    if (emax >= 0x80000007) {
        cpuid(0x80000007, 0, &a, &b, &c, &d);
        g_cpu.invariant_tsc = d & (1u << 8);
    }
    /* NX is only usable if the bootloader enabled EFER.NXE. */
    if (g_cpu.nx && !(rdmsr(MSR_EFER) & (1u << 11)))
        g_cpu.nx = false;

    /* Meltdown (rogue data cache load, CVE-2017-5754). Intel parts report
     * immunity through IA32_ARCH_CAPABILITIES.RDCL_NO; AMD documents its
     * CPUs as not affected. Anything else that does not say so is treated
     * as possibly affected (docs/decisions.md D-0.9-2). */
    if (g_cpu.arch_cap)
        g_cpu.rdcl_no = rdmsr(0x10A) & 1;
    if (!strcmp(g_cpu.vendor, "AuthenticAMD") || !strcmp(g_cpu.vendor, "HygonGenuine"))
        g_cpu.meltdown = "not-affected-amd";
    else if (g_cpu.rdcl_no)
        g_cpu.meltdown = "not-affected-rdcl_no";
    else
        g_cpu.meltdown = "possibly-affected-no-kpti";
}

/* 0.9a: SMEP, SMAP, UMIP and CR0.WP on this CPU. The boot CPU calls this
 * once paging is set up; APs copy CR0/CR4 from it (smp.c). */
void cpu_enable_protections(void)
{
    extern uint32_t uaccess_smap;
    uint64_t cr0 = read_cr0() | (1ull << 16); /* WP: read-only pages bind the kernel too */
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
    uint64_t cr4 = read_cr4();
    if (g_cpu.smep)
        cr4 |= 1ull << 20;
    if (g_cpu.umip)
        cr4 |= 1ull << 11;
    if (g_cpu.smap)
        cr4 |= 1ull << 21;
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
    if (g_cpu.smap)
        __atomic_store_n(&uaccess_smap, 1, __ATOMIC_RELEASE);
}
