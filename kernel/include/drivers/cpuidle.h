#ifndef AURORA_CPUIDLE_H
#define AURORA_CPUIDLE_H
#include "types.h"

/* 1.4: CPU idle states and frequency scaling (D-1.4-6, D-1.4-7).
 *
 * Idle: MONITOR/MWAIT on the CPU's need_resched flag when CPUID reports it
 * (with the deepest C-state hint CPUID leaf 5 lists, and "interrupts break
 * MWAIT" so a masked-interrupt entry cannot miss a wakeup), else STI;HLT.
 * Every CPU counts idle entries (wakeups) and time spent idle.
 *
 * Frequency: hardware P-states (Intel HWP: IA32_PM_ENABLE/IA32_HWP_REQUEST;
 * AMD CPPC: CPPC_ENABLE/CPPC_REQ), else ACPI _PSS/_PCT through the control
 * register it names (FFH = IA32_PERF_CTL with EIST, or an I/O or memory
 * register). Absent mechanisms are detected and reported, never assumed. */

void cpuidle_init(void);    /* boot CPU, after ACPI/AML */
void cpuidle_init_ap(void); /* every AP (and after resume) */
/* Idles this CPU until an interrupt or a reschedule request. Interrupts
 * are enabled on return. */
void cpuidle_enter(void);
size_t cpuidle_info(char *buf, size_t cap); /* /dev/powerinfo lines */
int cpuidle_method(void);   /* 0 hlt, 1 mwait */
int cpufreq_pstate_count(void);
/* "performance", "powersave" or a P-state index; AE_* */
int cpufreq_set_policy(const char *s, size_t n);
void cpufreq_resume(void);  /* re-applies the policy after S3 */

#endif
