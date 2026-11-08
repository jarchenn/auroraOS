/* Fuzz the USB HID report-descriptor parser the USB HID driver uses
 * (kernel/drivers/hid_parse.c, 0.8e; it replaced 0.9d's stand-alone stub
 * when 0.8 and 0.9 were merged). The input is split: the first byte gives
 * the descriptor length share, the descriptor goes to hid_parse, the rest is
 * treated as an input report and every field the parser found is extracted
 * with hid_get, the way usb_hid.c's mouse_report and kbd_report do. */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include "drivers/hid.h"

static void get_all(const struct hid_field *f, const uint8_t *rep, size_t len)
{
    int n = f->count ? f->count : 1;
    for (int i = 0; i < n + 1; i++) /* one past the end too: must return 0, not read */
        (void)hid_get(f, rep, len, i);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1)
        return 0;
    size_t dlen = size - 1;
    /* data[0] picks how much of the tail is descriptor vs. report. */
    size_t rlen = dlen ? (size_t)data[0] % (dlen + 1) : 0;
    if (rlen > 64)
        rlen = 64;
    dlen -= rlen;
    const uint8_t *desc = data + 1, *rep = data + 1 + dlen;
    struct hid_layout L;
    if (hid_parse(desc, dlen, &L) != HID_OK)
        return 0;
    /* A copy of the report in its own allocation, so ASan sees any read
     * past it. */
    uint8_t *r = malloc(rlen ? rlen : 1);
    if (!r)
        return 0;
    for (size_t i = 0; i < rlen; i++)
        r[i] = rep[i];
    const struct hid_field *fs[] = { &L.buttons, &L.x, &L.y, &L.wheel, &L.modifiers, &L.keys, &L.leds };
    for (size_t i = 0; i < sizeof fs / sizeof fs[0]; i++)
        get_all(fs[i], r, rlen);
    for (int i = 0; i < 256; i++)
        (void)hid_usage_to_set1((uint8_t)i);
    for (int b = -1; b < 9; b++)
        (void)hid_modifier_to_set1(b);
    free(r);
    return 0;
}
