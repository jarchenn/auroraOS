#ifndef AURORA_ACPI_POWER_H
#define AURORA_ACPI_POWER_H
#include "types.h"

/* 1.4: portable decoders for the objects AML control methods return
 * (battery _BIF/_BIX/_BST, backlight _BCL, processor _PSS/_PCT). The input
 * comes from firmware and is untrusted: every element is type- and
 * range-checked, and a malformed package is rejected as a whole (the
 * decoders are host-fuzzed with uACPI, tools/fuzz_power.py). */

struct uacpi_object;

#define ACPI_BATT_UNKNOWN 0xFFFFFFFFu

struct acpi_battery_info {
    bool valid;
    bool bix;             /* from _BIX (else _BIF) */
    uint32_t power_unit;  /* 0 = mW/mWh, 1 = mA/mAh */
    uint32_t design_capacity, last_full_capacity, technology, design_voltage;
    uint32_t warning_capacity, low_capacity, cycle_count;
    char model[24], serial[24], type[16], oem[24];
};

struct acpi_battery_status {
    bool valid;
    uint32_t state;   /* bit 0 discharging, 1 charging, 2 critical */
    uint32_t rate, remaining, voltage;
};

#define ACPI_BST_DISCHARGING 1u
#define ACPI_BST_CHARGING 2u
#define ACPI_BST_CRITICAL 4u

#define ACPI_MAX_BRIGHTNESS 32
struct acpi_backlight_levels {
    int count;         /* supported levels (sorted, unique) */
    uint8_t level[ACPI_MAX_BRIGHTNESS];
    uint8_t full_power, on_battery;
};

#define ACPI_MAX_PSTATES 16
struct acpi_pstate {
    uint32_t mhz, power_mw, latency_us, bm_latency_us;
    uint32_t control, status;
};

struct acpi_perf_reg { /* a Generic Register Descriptor from _PCT */
    uint8_t space;     /* 0 memory, 1 I/O, 0x7F functional fixed hardware (MSR) */
    uint8_t bit_width, bit_offset, access;
    uint64_t address;
};

/* Return 0 or a negative error (-1 type, -2 count/range). */
int acpi_decode_bif(struct uacpi_object *pkg, struct acpi_battery_info *out);
int acpi_decode_bix(struct uacpi_object *pkg, struct acpi_battery_info *out);
int acpi_decode_bst(struct uacpi_object *pkg, struct acpi_battery_status *out);
int acpi_decode_bcl(struct uacpi_object *pkg, struct acpi_backlight_levels *out);
int acpi_decode_pss(struct uacpi_object *pkg, struct acpi_pstate *out, int max); /* count or < 0 */
int acpi_decode_pct(struct uacpi_object *pkg, struct acpi_perf_reg *ctl, struct acpi_perf_reg *sts);
/* Remaining charge in percent (0-100), or -1 if unknown. */
int acpi_battery_percent(const struct acpi_battery_info *bi, const struct acpi_battery_status *bs);
/* Decodes a Generic Register Descriptor resource (tag 0x82) from a buffer. */
int acpi_decode_gas_buffer(const uint8_t *b, size_t len, struct acpi_perf_reg *out);

#endif
