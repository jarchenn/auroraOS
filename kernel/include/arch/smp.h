#ifndef AURORA_SMP_H
#define AURORA_SMP_H
#include "types.h"

/* Starts the application processors listed in the ACPI MADT (INIT-SIPI-SIPI
 * through a real-mode trampoline below 1 MiB). Returns the number of CPUs
 * online. CPUs that do not respond are logged and skipped. */
uint32_t smp_init(void);
uint32_t smp_failed_cpus(void);
/* 1.4 S3: an AP stops in its idle loop (never returns; the AP is restarted
 * by smp_resume_aps after wake), and the boot CPU restarts every parked AP
 * through the trampoline. */
NORETURN void smp_park_self(void);
bool smp_park_aps(uint32_t timeout_ms);
uint32_t smp_resume_aps(void);

#endif
