/* USB descriptor parsing (see drivers/usb_desc.h). Portable. */
#include "drivers/usb_desc.h"
#include "lib.h"

int usb_desc_parse_config(const uint8_t *cfg, size_t len, struct usb_desc_config *out)
{
    memset(out, 0, sizeof *out);
    if (len < 9 || cfg[0] < 9 || cfg[1] != 2)
        return USB_DESC_E_BAD;
    out->value = cfg[5];
    struct usb_desc_iface *cur = NULL; /* NULL while inside an alternate setting != 0 */
    size_t p = 0;
    while (p + 2 <= len) {
        size_t dl = cfg[p];
        if (dl < 2 || dl > len - p)
            break; /* zero-length or truncated descriptor: stop here */
        uint8_t type = cfg[p + 1];
        if (type == 4 && dl >= 9) { /* interface */
            cur = NULL;
            if (cfg[p + 3] == 0 && out->niface < USB_DESC_MAX_IFACES) {
                cur = &out->iface[out->niface++];
                cur->number = cfg[p + 2];
                cur->alt = cfg[p + 3];
                cur->cls = cfg[p + 5];
                cur->sub = cfg[p + 6];
                cur->proto = cfg[p + 7];
            }
        } else if (type == 0x21 && dl >= 9 && cur) { /* HID: first class descriptor */
            if (cfg[p + 6] == 0x22)
                cur->hid_report_len = (uint16_t)(cfg[p + 7] | cfg[p + 8] << 8);
        } else if (type == 5 && dl >= 7 && cur && cur->nep < USB_DESC_MAX_EPS) { /* endpoint */
            uint8_t addr = cfg[p + 2];
            uint16_t mps = (uint16_t)((cfg[p + 4] | cfg[p + 5] << 8) & 0x7FF);
            if ((addr & 0x0F) != 0 && !(addr & 0x70) && mps) {
                struct usb_desc_ep *e = &cur->ep[cur->nep++];
                e->addr = addr;
                e->attr = cfg[p + 3];
                e->mps = mps;
                e->interval = cfg[p + 6];
            }
        }
        p += dl;
    }
    return USB_DESC_OK;
}

size_t usb_desc_string(const uint8_t *sd, size_t len, char *out, size_t cap)
{
    size_t k = 0;
    if (cap == 0)
        return 0;
    size_t dl = len >= 2 && sd[1] == 3 ? MIN((size_t)sd[0], len) : 0;
    for (size_t i = 2; i + 1 < dl && k + 1 < cap; i += 2) {
        uint16_t ch = (uint16_t)(sd[i] | sd[i + 1] << 8);
        out[k++] = ch >= 32 && ch < 127 ? (char)ch : '?';
    }
    out[k] = 0;
    return k;
}

int usb_desc_hub(const uint8_t *hd, size_t len, int *ports, uint32_t *power_ms)
{
    if (len < 7 || hd[0] < 7 || (hd[1] != 0x29 && hd[1] != 0x2A))
        return USB_DESC_E_BAD;
    *ports = hd[2] > 15 ? 15 : hd[2];
    *power_ms = (uint32_t)hd[5] * 2;
    return USB_DESC_OK;
}
