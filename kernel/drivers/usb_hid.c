/* USB HID class driver (0.8e): keyboards in the boot protocol, mice in
 * the report protocol through the report-descriptor parser (boot protocol
 * as the fallback). Reports become /dev/input events: keys as PS/2 set-1
 * codes, mouse motion as screen-oriented deltas (D-0.8-8). */
#include "drivers/usb.h"
#include "drivers/hid.h"
#include "drivers/input_dev.h"
#include "core/log.h"
#include "core/time.h"
#include "abi/aurora_abi.h"
#include "lib.h"

#define MAX_HID 4

struct hid {
    struct usb_dev *dev;
    struct usb_ep *ep;
    int iface;
    bool keyboard, report_mode;
    struct hid_layout lay;
    uint8_t prev[8];
    uint8_t prev_buttons;
    uint64_t reports, events;
};

static struct hid hids[MAX_HID];
static int nhid;
static bool wheel;

bool usb_hid_has_wheel(void) { return wheel; }

static void emit_key(uint16_t code, bool down)
{
    if (!code)
        return;
    struct aurora_input_event e;
    memset(&e, 0, sizeof e);
    e.type = AURORA_INPUT_KEY;
    e.flags = down ? AURORA_INPUT_PRESSED : 0;
    e.code = code;
    e.time_ms = (uint32_t)time_ms();
    input_usb_event(&e);
}

static bool has(const uint8_t *keys, int n, uint8_t k)
{
    for (int i = 0; i < n; i++)
        if (keys[i] == k)
            return true;
    return false;
}

static void kbd_report(struct usb_dev *d, struct usb_ep *ep, const uint8_t *r, uint32_t len)
{
    UNUSED(d);
    struct hid *h = NULL;
    for (int i = 0; i < nhid; i++)
        if (hids[i].ep == ep)
            h = &hids[i];
    if (!h || len < 8)
        return;
    h->reports++;
    if (r[2] == 1) /* phantom state (rollover): ignore */
        return;
    uint8_t mods = r[0], pm = h->prev[0];
    for (int b = 0; b < 8; b++)
        if ((mods ^ pm) & (1u << b)) {
            emit_key(hid_modifier_to_set1(b), mods & (1u << b));
            h->events++;
        }
    for (int i = 2; i < 8; i++)
        if (h->prev[i] > 3 && !has(r + 2, 6, h->prev[i])) {
            emit_key(hid_usage_to_set1(h->prev[i]), false);
            h->events++;
        }
    for (int i = 2; i < 8; i++)
        if (r[i] > 3 && !has(h->prev + 2, 6, r[i])) {
            emit_key(hid_usage_to_set1(r[i]), true);
            h->events++;
        }
    memcpy(h->prev, r, 8);
}

static void mouse_report(struct usb_dev *d, struct usb_ep *ep, const uint8_t *r, uint32_t len)
{
    UNUSED(d);
    struct hid *h = NULL;
    for (int i = 0; i < nhid; i++)
        if (hids[i].ep == ep)
            h = &hids[i];
    if (!h || !len)
        return;
    h->reports++;
    int32_t dx, dy, wh = 0;
    uint8_t buttons = 0;
    if (h->report_mode) {
        const struct hid_layout *L = &h->lay;
        const uint8_t *body = r;
        size_t blen = len;
        if (L->uses_report_ids) {
            if (r[0] != L->x.report_id)
                return;
            body = r + 1;
            blen = len - 1;
        }
        for (int b = 0; b < L->buttons.count && b < 3; b++)
            if (hid_get(&L->buttons, body, blen, b))
                buttons |= (uint8_t)(1u << b);
        dx = hid_get(&L->x, body, blen, 0);
        dy = hid_get(&L->y, body, blen, 0);
        if (L->wheel.present)
            wh = hid_get(&L->wheel, body, blen, 0);
    } else {
        if (len < 3)
            return;
        buttons = r[0] & 7;
        dx = (int8_t)r[1];
        dy = (int8_t)r[2];
        if (len >= 4)
            wh = (int8_t)r[3];
    }
    struct aurora_input_event e;
    memset(&e, 0, sizeof e);
    e.type = AURORA_INPUT_MOUSE;
    e.dx = (int16_t)CLAMP(dx, -32768, 32767);
    e.dy = (int16_t)CLAMP(dy, -32768, 32767); /* HID: + = down, like the screen */
    e.wheel = (int8_t)CLAMP(wh, -127, 127);   /* HID: + = away from the user */
    e.buttons = buttons;
    e.time_ms = (uint32_t)time_ms();
    input_usb_event(&e);
    h->events++;
    h->prev_buttons = buttons;
}

static const char *field_str(const struct hid_field *f, char *b, size_t cap)
{
    if (!f->present)
        return "-";
    k_snprintf(b, cap, "id%u@%u:%ux%u%s", f->report_id, f->bit_offset, f->bit_size, f->count ? f->count : 1,
               f->is_signed ? "s" : "");
    return b;
}

bool usb_hid_probe(struct usb_dev *d, const uint8_t *cfg, uint16_t total)
{
    bool any = false;
    int iface = -1, proto = 0, sub = 0;
    uint16_t rdlen = 0;
    bool is_hid = false;
    for (uint16_t p = 0; p + 2 <= total && cfg[p] >= 2; p = (uint16_t)(p + cfg[p])) {
        uint8_t type = cfg[p + 1];
        if (type == 4 && p + 8 <= total) {
            iface = cfg[p + 2];
            is_hid = cfg[p + 5] == 3;
            sub = cfg[p + 6];
            proto = cfg[p + 7];
            rdlen = 0;
        } else if (type == 0x21 && is_hid && p + 9 <= total) {
            rdlen = (uint16_t)(cfg[p + 7] | cfg[p + 8] << 8);
        } else if (type == 5 && is_hid && p + 7 <= total && (cfg[p + 2] & 0x80) && (cfg[p + 3] & 3) == 3) {
            if (nhid >= MAX_HID || d->neps >= 4)
                break;
            struct hid *h = &hids[nhid];
            memset(h, 0, sizeof *h);
            h->dev = d;
            h->iface = iface;
            h->keyboard = proto == 1;
            struct usb_ep *ep = &d->eps[d->neps];
            memset(ep, 0, sizeof *ep);
            ep->addr = cfg[p + 2];
            ep->dci = (ep->addr & 0xF) * 2 + 1;
            ep->type = 7;
            ep->mps = (uint16_t)((cfg[p + 4] | cfg[p + 5] << 8) & 0x7FF);
            ep->interval = cfg[p + 6];
            h->ep = ep;
            /* The report descriptor, parsed for both kinds. */
            uint8_t rd[512];
            int pr = HID_E_BAD;
            if (rdlen && rdlen <= sizeof rd &&
                !usb_control(d, 0x81, 6, 0x2200, (uint16_t)iface, rd, rdlen))
                pr = hid_parse(rd, rdlen, &h->lay);
            char bx[32], by[32], bw[32], bk[32];
            if (h->keyboard) {
                usb_control(d, 0x21, 0x0B, 0, (uint16_t)iface, NULL, 0); /* SET_PROTOCOL boot */
                usb_control(d, 0x21, 0x0A, 0, (uint16_t)iface, NULL, 0); /* SET_IDLE 0 */
                klog("usb-hid: slot %d interface %d: keyboard, boot protocol (descriptor: modifiers %s, keys %s, "
                     "LEDs %s)", d->slot, iface, field_str(&h->lay.modifiers, bx, sizeof bx),
                     field_str(&h->lay.keys, bk, sizeof bk), field_str(&h->lay.leds, by, sizeof by));
                TEST_EVENT("USB_HID slot=%d kind=keyboard mode=boot parsed=%d mods=%s keys=%s", d->slot, pr == 0,
                           field_str(&h->lay.modifiers, bx, sizeof bx), field_str(&h->lay.keys, bk, sizeof bk));
            } else {
                h->report_mode = pr == HID_OK && h->lay.buttons.present && h->lay.x.present && h->lay.y.present &&
                                 h->lay.x.relative;
                if (h->report_mode) {
                    usb_control(d, 0x21, 0x0B, 1, (uint16_t)iface, NULL, 0); /* SET_PROTOCOL report */
                    wheel |= h->lay.wheel.present;
                } else if (sub == 1) {
                    usb_control(d, 0x21, 0x0B, 0, (uint16_t)iface, NULL, 0);
                } else {
                    klog("usb-hid: slot %d interface %d: no usable mouse fields", d->slot, iface);
                    continue;
                }
                usb_control(d, 0x21, 0x0A, 0, (uint16_t)iface, NULL, 0);
                klog("usb-hid: slot %d interface %d: mouse, %s protocol (%d buttons, x %s, y %s, wheel %s)", d->slot,
                     iface, h->report_mode ? "report" : "boot", h->lay.buttons.count,
                     field_str(&h->lay.x, bx, sizeof bx), field_str(&h->lay.y, by, sizeof by),
                     field_str(&h->lay.wheel, bw, sizeof bw));
                TEST_EVENT("USB_HID slot=%d kind=mouse mode=%s buttons=%d x=%s y=%s wheel=%s", d->slot,
                           h->report_mode ? "report" : "boot", h->lay.buttons.count,
                           field_str(&h->lay.x, bx, sizeof bx), field_str(&h->lay.y, by, sizeof by),
                           field_str(&h->lay.wheel, bw, sizeof bw));
            }
            d->neps++;
            nhid++;
            any = true;
        }
    }
    if (!any)
        return false;
    if (usb_configure_eps(d)) {
        klog("usb-hid: slot %d: Configure Endpoint failed", d->slot);
        return false;
    }
    for (int i = 0; i < nhid; i++)
        if (hids[i].dev == d) {
            struct hid *h = &hids[i];
            uint32_t len = h->keyboard ? 8 : h->ep->mps;
            usb_irq_start(d, h->ep, len, h->keyboard ? kbd_report : mouse_report);
        }
    d->driver_name = "hid";
    return true;
}

void usb_hid_set_leds(uint8_t bits)
{
    /* ours: 1 scroll, 2 num, 4 caps; HID: 1 num, 2 caps, 4 scroll */
    uint8_t hb = (uint8_t)(((bits & 2) ? 1 : 0) | ((bits & 4) ? 2 : 0) | ((bits & 1) ? 4 : 0));
    for (int i = 0; i < nhid; i++)
        if (hids[i].keyboard)
            usb_control(hids[i].dev, 0x21, 0x09, 0x0200, (uint16_t)hids[i].iface, &hb, 1);
}

size_t usb_hid_info(char *t, size_t cap)
{
    size_t n = 0;
    for (int i = 0; i < nhid && n + 120 < cap; i++)
        n += (size_t)k_snprintf(t + n, cap - n, "usb-hid slot=%d kind=%s mode=%s reports=%llu events=%llu\n",
                                hids[i].dev->slot, hids[i].keyboard ? "keyboard" : "mouse",
                                hids[i].keyboard || !hids[i].report_mode ? "boot" : "report",
                                (unsigned long long)hids[i].reports, (unsigned long long)hids[i].events);
    return n;
}

/* 1.4 S3: the device was addressed and configured again (drivers/xhci.c);
 * protocol, idle rate, endpoints and the interrupt transfers are set up as
 * at probe time. Keyboard LEDs are not restored (the next lock-key press
 * sets them). */
int usb_hid_resume(struct usb_dev *d)
{
    bool any = false;
    for (int i = 0; i < nhid; i++) {
        struct hid *h = &hids[i];
        if (h->dev != d)
            continue;
        any = true;
        if (h->keyboard)
            usb_control(d, 0x21, 0x0B, 0, (uint16_t)h->iface, NULL, 0);
        else
            usb_control(d, 0x21, 0x0B, h->report_mode ? 1 : 0, (uint16_t)h->iface, NULL, 0);
        usb_control(d, 0x21, 0x0A, 0, (uint16_t)h->iface, NULL, 0);
    }
    if (!any)
        return 0;
    if (usb_configure_eps(d))
        return -1;
    for (int i = 0; i < nhid; i++)
        if (hids[i].dev == d) {
            struct hid *h = &hids[i];
            usb_irq_start(d, h->ep, h->keyboard ? 8 : h->ep->mps, h->keyboard ? kbd_report : mouse_report);
        }
    return 0;
}
