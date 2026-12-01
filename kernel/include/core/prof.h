#ifndef AURORA_PROF_H
#define AURORA_PROF_H
#include "types.h"

/* 1.8 sampling profiler (core/prof.c, D-1.8-2). An HPET comparator raises
 * an IOAPIC input programmed for NMI delivery to every CPU; each CPU's NMI
 * handler records the interrupted RIP into its own single-producer ring.
 * CPU 0 re-arms the comparator. */
struct interrupt_frame;
struct process;

void prof_init(void); /* after hpet_init and apic_init: logs the PMU/NMI source */
/* NMI path: true if the NMI was the profiler's. */
bool prof_nmi(struct interrupt_frame *f);
long sys_prof(struct process *p, uint64_t op, uint64_t arg, uint64_t buf, uint64_t len);

/* Central NMI dispatch (debugger stop, panic stop, profiler). */
void nmi_dispatch(struct interrupt_frame *f);

#endif
