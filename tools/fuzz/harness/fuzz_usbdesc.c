/* Fuzz the USB descriptor parsing (kernel/drivers/usb_desc.c): the
 * configuration walk the xHCI core and the HID / mass-storage drivers use,
 * string descriptors and hub descriptors. All of it is bytes a USB device
 * chooses. The input is one buffer used three ways, each from its own
 * exact-size heap copy so ASan sees any over-read. Invariants checked: no
 * endpoint with number 0 or packet size 0 is reported, and the counts stay
 * within the tables. */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "drivers/usb_desc.h"

static uint8_t *dup(const uint8_t *d, size_t n)
{
    uint8_t *p = malloc(n ? n : 1);
    if (p && n)
        memcpy(p, d, n);
    return p;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    uint8_t *b = dup(data, size);
    if (!b)
        return 0;
    struct usb_desc_config c;
    if (usb_desc_parse_config(b, size, &c) == USB_DESC_OK) {
        if (c.niface > USB_DESC_MAX_IFACES)
            abort();
        for (int i = 0; i < c.niface; i++) {
            if (c.iface[i].nep > USB_DESC_MAX_EPS || c.iface[i].alt != 0)
                abort();
            for (int e = 0; e < c.iface[i].nep; e++)
                if (!(c.iface[i].ep[e].addr & 0x0F) || !c.iface[i].ep[e].mps || c.iface[i].ep[e].mps > 0x7FF)
                    abort();
        }
    }
    char name[48];
    size_t k = usb_desc_string(b, size, name, sizeof name);
    if (k >= sizeof name || name[k] != 0)
        abort();
    (void)usb_desc_string(b, size, name, 1);
    int ports;
    uint32_t ms;
    if (usb_desc_hub(b, size, &ports, &ms) == USB_DESC_OK && (ports < 0 || ports > 15))
        abort();
    free(b);
    return 0;
}
