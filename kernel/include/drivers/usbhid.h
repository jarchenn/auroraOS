#ifndef AURORA_USBHID_H
#define AURORA_USBHID_H
#include "types.h"

/* 0.9d: USB HID report-descriptor parser (portable, host-tested and
 * fuzzed). A stub until 0.8 adds the USB stack: it validates the item
 * stream a device supplies and summarizes the report layout, so the
 * descriptor bytes have a parser with a fuzz harness now. */
#define HID_MAX_ITEMS 1024
#define HID_MAX_REPORTS 16
#define HID_MAX_DEPTH 16

enum hid_err {
    HID_OK = 0,
    HID_E_TRUNCATED = -1, /* an item runs past the end of the descriptor */
    HID_E_TOOLONG = -2,   /* more than HID_MAX_ITEMS items */
    HID_E_NESTING = -3,   /* unbalanced or too-deep collections */
};

struct hid_report {
    uint64_t in_bits, out_bits, feature_bits;
};

struct hid_parse {
    uint32_t items;
    int max_report_id;
    struct hid_report report[HID_MAX_REPORTS];
};

void hid_parse_init(struct hid_parse *h);
int hid_parse(struct hid_parse *h, const uint8_t *desc, size_t len);

#endif
