/* 0.9d: USB HID report-descriptor parser (portable). 0.8 adds the xHCI/USB
 * stack; until then this is the stub the roadmap calls for, so a fuzz
 * harness exists for the untrusted descriptor bytes a USB device supplies.
 * It walks the HID item stream (USB HID 1.11, section 6.2.2) and records the
 * report layout: for each report ID, the total bits of input, output and
 * feature reports. It allocates nothing and never reads past `len`. */
#include "drivers/usbhid.h"
#include "lib.h"

void hid_parse_init(struct hid_parse *h)
{
    memset(h, 0, sizeof *h);
}

/* Reads a little-endian item payload of `n` bytes (0, 1, 2 or 4). */
static uint32_t item_data(const uint8_t *p, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++)
        v |= (uint32_t)p[i] << (8 * i);
    return v;
}

int hid_parse(struct hid_parse *h, const uint8_t *d, size_t len)
{
    hid_parse_init(h);
    uint32_t report_size = 0, report_count = 0;
    int report_id = 0;
    int depth = 0; /* collection nesting */
    size_t i = 0;
    while (i < len) {
        uint8_t b = d[i++];
        if (b == 0xFE) {
            /* Long item: 1 byte size, 1 byte tag, then size bytes. */
            if (i + 2 > len)
                return HID_E_TRUNCATED;
            uint8_t sz = d[i];
            i += 2;
            if (sz > len - i)
                return HID_E_TRUNCATED;
            i += sz;
            continue;
        }
        int bsize = b & 0x03;
        if (bsize == 3)
            bsize = 4;
        uint8_t type = (b >> 2) & 0x03;
        uint8_t tag = (b >> 4) & 0x0F;
        if ((size_t)bsize > len - i)
            return HID_E_TRUNCATED;
        uint32_t data = item_data(d + i, bsize);
        i += (size_t)bsize;
        if (++h->items > HID_MAX_ITEMS)
            return HID_E_TOOLONG;
        if (type == 1) { /* Global */
            switch (tag) {
            case 0x7: report_size = data; break;  /* Report Size */
            case 0x8: report_id = (int)(data & 0xFF); break; /* Report ID */
            case 0x9: report_count = data; break; /* Report Count */
            default: break;
            }
        } else if (type == 0) { /* Main */
            uint64_t bits = (uint64_t)report_size * report_count;
            int slot = report_id < HID_MAX_REPORTS ? report_id : HID_MAX_REPORTS - 1;
            switch (tag) {
            case 0x8: h->report[slot].in_bits += bits; break;      /* Input */
            case 0x9: h->report[slot].out_bits += bits; break;     /* Output */
            case 0xB: h->report[slot].feature_bits += bits; break; /* Feature */
            case 0xA: /* Collection */
                if (++depth > HID_MAX_DEPTH)
                    return HID_E_NESTING;
                break;
            case 0xC: /* End Collection */
                if (--depth < 0)
                    return HID_E_NESTING;
                break;
            default: break;
            }
            if (report_id > h->max_report_id)
                h->max_report_id = report_id;
        }
    }
    if (depth != 0)
        return HID_E_NESTING;
    return HID_OK;
}
