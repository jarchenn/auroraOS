#ifndef AURORA_POWER_H
#define AURORA_POWER_H
#include "types.h"

#define POWER_RESTART 1
#define POWER_OFF 2
#define POWER_SUSPEND 3 /* 1.4: ACPI S3 */

/* Safe from IRQ context (the ACPI SCI) and system calls. */
void power_request(int how);
/* Task 0 after boot: serves power requests; never returns. */
NORETURN void power_main(void);
/* Resets the machine now (ACPI reset register unless from_panic, the 8042,
 * a triple fault). No sync. */
NORETURN void machine_reset(bool from_panic);

/* 1.4: power events for user space (/dev/power, one line each, every
 * reader sees every event from the time it opened the node). Safe from IRQ
 * context. */
void power_event(const char *fmt, ...) PRINTF_LIKE(1, 2);
uint64_t power_event_seq(void);
/* The fixed or control-method power button (IRQ context): an event, then
 * the button policy (default: power off). */
void power_button_event(void);
/* Lid changes (task context): an event, then the lid policy (default:
 * suspend on close). */
void power_lid_event(bool open);
void power_init(void); /* /dev/power, /dev/powerinfo */

/* Suspend statistics (core/suspend.c). */
struct suspend_stats {
    uint32_t cycles, failures;
    uint64_t last_suspend_ms, last_resume_ms; /* durations of the two halves */
    char last_error[64];
};
const struct suspend_stats *suspend_stats(void);
bool suspend_supported(void);
int suspend_enter(void); /* power task only: 0 after a full cycle, AE_* */

#endif
