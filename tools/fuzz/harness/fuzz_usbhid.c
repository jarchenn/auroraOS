/* 0.9d: fuzz the USB HID report-descriptor parser (drivers/usbhid.c). The
 * input is the raw descriptor bytes a USB device would supply. */
#include <stdint.h>
#include <stddef.h>
#include "drivers/usbhid.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct hid_parse h;
    hid_parse(&h, data, size);
    return 0;
}
