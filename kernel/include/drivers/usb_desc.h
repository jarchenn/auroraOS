#ifndef AURORA_USB_DESC_H
#define AURORA_USB_DESC_H
#include "types.h"

/* USB descriptor parsing (the bytes a device returns for GET_DESCRIPTOR),
 * shared by the xHCI core and the class drivers. Portable: host-tested and
 * fuzzed (tools/fuzz/harness/fuzz_usbdesc.c). Every length comes from the
 * device and is untrusted: a descriptor that runs past the buffer ends the
 * walk, and endpoints that could not be programmed (number 0, a zero packet
 * size) are left out instead of reaching the controller. Factored out of
 * xhci.c, usb_hid.c and usb_msc.c when 0.8 and 0.9 were merged. */

#define USB_DESC_MAX_IFACES 8
#define USB_DESC_MAX_EPS 4

struct usb_desc_ep {
    uint8_t addr;     /* bEndpointAddress (bit 7 = IN), number 1..15 */
    uint8_t attr;     /* bmAttributes; transfer type = attr & 3 */
    uint16_t mps;     /* wMaxPacketSize & 0x7FF, never 0 */
    uint8_t interval; /* bInterval */
};

struct usb_desc_iface {
    uint8_t number, alt, cls, sub, proto;
    uint16_t hid_report_len; /* from a HID class descriptor (0x21), 0 = none */
    uint8_t nep;
    struct usb_desc_ep ep[USB_DESC_MAX_EPS];
};

struct usb_desc_config {
    uint8_t value;  /* bConfigurationValue (for SET_CONFIGURATION) */
    uint8_t niface; /* alternate setting 0 of each interface, in order */
    struct usb_desc_iface iface[USB_DESC_MAX_IFACES];
};

enum { USB_DESC_OK = 0, USB_DESC_E_BAD = -1 };

/* A configuration descriptor and everything after it (`len` bytes). */
int usb_desc_parse_config(const uint8_t *cfg, size_t len, struct usb_desc_config *out);
/* A string descriptor (UTF-16LE) reduced to printable ASCII; returns the
 * length written (out is always terminated, cap >= 1). */
size_t usb_desc_string(const uint8_t *sd, size_t len, char *out, size_t cap);
/* A hub descriptor: port count (capped at 15) and the power-on delay in
 * milliseconds. */
int usb_desc_hub(const uint8_t *hd, size_t len, int *ports, uint32_t *power_ms);

#endif
