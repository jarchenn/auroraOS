#ifndef AURORA_CPUSTATE_H
#define AURORA_CPUSTATE_H
#include "types.h"

/* 1.4: per-CPU control state that INIT or an S3 reset loses and that every
 * CPU shares: CR0, CR4, EFER, PAT and the MTRRs (memory types). Captured on
 * the boot CPU (at SMP start and before each suspend); restored on every CPU
 * that comes back through the trampoline. */
#define CPUSTATE_MAX_VAR_MTRR 16
struct cpu_state {
    uint64_t cr0, cr4, efer, pat;
    bool have_pat, have_mtrr;
    uint64_t mtrr_def;
    uint32_t mtrr_vcnt;
    bool mtrr_fixed;
    uint64_t mtrr_var[CPUSTATE_MAX_VAR_MTRR][2];
    uint64_t mtrr_fix[11];
};

void cpustate_capture_boot(void);
const struct cpu_state *cpustate_boot(void);
/* Interrupts must be off. Runs on the kernel page tables. */
void cpustate_restore(const struct cpu_state *s);

#endif
