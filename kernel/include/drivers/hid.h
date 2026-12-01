#ifndef AURORA_HID_H
#define AURORA_HID_H
#include "types.h"

/* USB HID (0.8e): a report-descriptor parser that finds the input fields
 * a keyboard or mouse needs, report extraction, and the boot-protocol
 * keyboard translation to PS/2 scan code set 1 (what /dev/input carries).
 * Portable: host-tested. */

struct hid_field {
    bool present;
    uint8_t report_id;     /* 0 = reports carry no ID */
    uint16_t bit_offset;   /* within the report, after the ID byte */
    uint8_t bit_size;
    uint8_t count;
    bool is_signed;
    bool relative;
};

struct hid_layout {
    bool uses_report_ids;
    /* mouse */
    struct hid_field buttons; /* count = number of buttons (1 bit each) */
    struct hid_field x, y, wheel;
    /* keyboard */
    struct hid_field modifiers; /* usage page 7, E0-E7, 1 bit each */
    struct hid_field keys;      /* array of usages */
    struct hid_field leds;      /* output report: LEDs */
    uint16_t input_bytes[4];    /* size of the input report per ID 0..3 (0 = unknown) */
    int items;                  /* items parsed */
};

enum { HID_OK = 0, HID_E_BAD = -1, HID_E_UNSUPPORTED = -2 };

int hid_parse(const uint8_t *desc, size_t len, struct hid_layout *out);
/* Extracts a field element (index < count) from a report body (without
 * the ID byte). Returns 0 if it does not fit. */
int32_t hid_get(const struct hid_field *f, const uint8_t *report, size_t len, int index);

/* Boot keyboard: HID usage (page 7) -> set-1 code (0x100 | code for E0
 * keys); 0 for unknown. Modifier bit i (E0+i) likewise. */
uint16_t hid_usage_to_set1(uint8_t usage);
uint16_t hid_modifier_to_set1(int bit);

#endif
