#ifndef AURORA_ACPI_AML_H
#define AURORA_ACPI_AML_H
#include "types.h"
#include "drivers/acpi_power.h"

/* 1.4: the ACPI namespace through uACPI (D-1.4-1): control methods for
 * sleep states (_PTS, _WAK, \_S3), PCI interrupt routing (_PRT and link
 * devices), batteries (_BIF/_BIX/_BST), the AC adapter (_PSR), the lid
 * (_LID), backlight (_BCL/_BCM), processor performance (_PSS/_PCT), the
 * fixed power button and GPE/Notify events. */

bool acpi_aml_init(void);  /* after pci_init (AML may touch PCI config) */
bool acpi_aml_ready(void);
uint64_t acpi_rsdp_phys(void);

/* Kernel-API glue (drivers/acpi_os.c). */
bool acpi_os_start_worker(void);
void acpi_os_kick_worker(void);
void acpi_os_resume_sci(void);
uint64_t acpi_sci_count(void);
uint64_t acpi_work_done(void);
uint64_t acpi_work_dropped(void);
/* Called by the "acpi" worker between work items: periodic device checks.
 * Returns the milliseconds until the next poll (0 = none). */
uint64_t acpi_aml_poll(void);

/* PCI INTx routing from _PRT (bus/device of the function, pin 1-4). */
bool acpi_pci_route(uint8_t bus, uint8_t dev, uint8_t pin, uint32_t *gsi, bool *level, bool *active_low);

/* Sleep states. */
bool acpi_sleep_state_supported(int state);
int acpi_sleep_prepare(int state);     /* _PTS, _SST; GPEs for wake */
int acpi_sleep_enter(int state, uint32_t waking_vector); /* returns only on failure */
void acpi_sleep_early_wake(int state); /* interrupts off, right after resume */
void acpi_sleep_finish_wake(int state);/* task context: _WAK, events, links */
void acpi_poweroff_aml(void);          /* S5 through uACPI (_PTS(5)) */

/* Devices and status (copies; any context but IRQ). */
struct acpi_power_snapshot {
    int nbatteries;
    struct {
        bool present;
        int percent;   /* -1 unknown */
        struct acpi_battery_info info;
        struct acpi_battery_status st;
        char path[32];
    } bat[2];
    bool have_ac, ac_online;
    bool have_lid, lid_open;
    bool have_backlight;
    struct acpi_backlight_levels bl;
    int brightness;   /* current level, -1 unknown */
    uint64_t polls, notifies, gpes, sci;
};
void acpi_power_snapshot(struct acpi_power_snapshot *out);
int acpi_backlight_set(int level); /* 0-100: nearest supported level; AE_* */

/* Processor performance objects of the first processor (for cpufreq). */
int acpi_cpu_pstates(struct acpi_pstate *out, int max, struct acpi_perf_reg *ctl, struct acpi_perf_reg *sts);

#endif
