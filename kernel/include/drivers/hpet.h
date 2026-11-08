#ifndef AURORA_HPET_H
#define AURORA_HPET_H
#include "types.h"

/* HPET + TSC calibration (0.8i). */
void hpet_init(void); /* after acpi_init and the PIT */
bool hpet_present(void);
uint64_t hpet_period_fs(void);
uint64_t hpet_ns(void);
uint64_t tsc_frequency(void);
bool tsc_is_invariant(void);
/* TSC-based if invariant, else HPET (else PIT). */
uint64_t time_ns_fine(void);
/* 1.8 profiler: one comparator, edge triggered, routed to an IOAPIC input
 * 16..23 (returned, -1 if none); armed one-shot and re-armed per tick. */
int hpet_nmi_timer_setup(uint32_t hz);
void hpet_nmi_timer_arm(bool first);
void hpet_nmi_timer_stop(void);
void hpet_suspend(void); /* 1.4: S3 */
void hpet_resume(void);
void time_crosscheck(uint32_t ms, uint64_t *pit_us, uint64_t *hpet_us, uint64_t *tsc_us);

#endif
