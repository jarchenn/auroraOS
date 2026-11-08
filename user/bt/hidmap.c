/* HID reports to Aurora input events (2.1d/e). The report descriptor goes
 * through 0.8e's parser (kernel/drivers/hid_parse.c, the same code the USB
 * HID driver uses), and the events have the same shape as the USB HID
 * driver's: keys as PS/2 set-1 codes, mouse motion as screen-oriented
 * deltas. The display server cannot tell a Bluetooth keyboard from a USB
 * one. Keys and buttons still down when a device disconnects are released
 * (hidmap_release_all), so nothing stays stuck. */
#include "host.h"

int hidmap_init(struct bt_hid *hd, const uint8_t *rmap, size_t n)
{
    memset(&hd->lay, 0, sizeof hd->lay);
    hd->ready = false;
    hd->prev_mods = 0;
    hd->nprev = 0;
    hd->prev_buttons = 0;
    if (n > sizeof hd->rmap)
        return -1;
    if (rmap != hd->rmap)
        memcpy(hd->rmap, rmap, n);
    hd->rmap_len = (uint16_t)n;
    if (hid_parse(hd->rmap, n, &hd->lay) != HID_OK)
        return -1;
    bool kbd = hd->lay.keys.present && hd->lay.keys.bit_size == 8;
    bool mouse = hd->lay.x.present && hd->lay.y.present && hd->lay.x.relative;
    if (!kbd && !mouse)
        return -2;
    hd->ready = true;
    return 0;
}

static int key(struct aurora_input_event *out, int k, int cap, uint16_t code, bool down)
{
    if (!code || k >= cap)
        return k;
    memset(&out[k], 0, sizeof out[k]);
    out[k].type = AURORA_INPUT_KEY;
    out[k].flags = down ? AURORA_INPUT_PRESSED : 0;
    out[k].code = code;
    return k + 1;
}

static bool in(const uint8_t *a, int n, uint8_t v)
{
    for (int i = 0; i < n; i++)
        if (a[i] == v)
            return true;
    return false;
}

static bool for_id(const struct hid_layout *L, const struct hid_field *f, uint8_t id)
{
    return f->present && (L->uses_report_ids ? f->report_id == id : id == 0);
}

int hidmap_report(struct bt_hid *hd, uint8_t id, const uint8_t *body, size_t n, struct aurora_input_event *out,
                  int cap)
{
    if (!hd->ready)
        return 0;
    hd->reports++;
    const struct hid_layout *L = &hd->lay;
    int k = 0;
    if (for_id(L, &L->keys, id)) {
        uint8_t now[16];
        int nk = 0;
        for (int i = 0; i < L->keys.count && i < 16; i++) {
            int32_t u = hid_get(&L->keys, body, n, i);
            if (u == 1) /* ErrorRollOver: too many keys; keep the previous state */
                return 0;
            if (u > 3 && u <= 0xFF && !in(now, nk, (uint8_t)u))
                now[nk++] = (uint8_t)u;
        }
        uint8_t mods = 0;
        if (for_id(L, &L->modifiers, id))
            for (int b = 0; b < L->modifiers.count && b < 8; b++)
                if (hid_get(&L->modifiers, body, n, b))
                    mods |= (uint8_t)(1u << b);
        for (int b = 0; b < 8; b++)
            if ((mods ^ hd->prev_mods) & (1u << b))
                k = key(out, k, cap, hid_modifier_to_set1(b), mods & (1u << b));
        for (int i = 0; i < hd->nprev; i++)
            if (!in(now, nk, hd->prev_keys[i]))
                k = key(out, k, cap, hid_usage_to_set1(hd->prev_keys[i]), false);
        for (int i = 0; i < nk; i++)
            if (!in(hd->prev_keys, hd->nprev, now[i]))
                k = key(out, k, cap, hid_usage_to_set1(now[i]), true);
        hd->prev_mods = mods;
        memcpy(hd->prev_keys, now, (size_t)nk);
        hd->nprev = nk;
    }
    if (for_id(L, &L->x, id) && k < cap) {
        uint8_t buttons = 0;
        for (int b = 0; b < L->buttons.count && b < 3; b++)
            if (hid_get(&L->buttons, body, n, b))
                buttons |= (uint8_t)(1u << b);
        int32_t dx = hid_get(&L->x, body, n, 0), dy = hid_get(&L->y, body, n, 0);
        int32_t wh = L->wheel.present ? hid_get(&L->wheel, body, n, 0) : 0;
        if (dx || dy || wh || buttons != hd->prev_buttons) {
            memset(&out[k], 0, sizeof out[k]);
            out[k].type = AURORA_INPUT_MOUSE;
            out[k].dx = (int16_t)(dx < -32768 ? -32768 : dx > 32767 ? 32767 : dx);
            out[k].dy = (int16_t)(dy < -32768 ? -32768 : dy > 32767 ? 32767 : dy);
            out[k].wheel = (int8_t)(wh < -127 ? -127 : wh > 127 ? 127 : wh);
            out[k].buttons = buttons;
            k++;
            hd->prev_buttons = buttons;
        }
    }
    hd->events += (uint64_t)k;
    return k;
}

int hidmap_release_all(struct bt_hid *hd, struct aurora_input_event *out, int cap)
{
    int k = 0;
    for (int b = 0; b < 8; b++)
        if (hd->prev_mods & (1u << b))
            k = key(out, k, cap, hid_modifier_to_set1(b), false);
    for (int i = 0; i < hd->nprev; i++)
        k = key(out, k, cap, hid_usage_to_set1(hd->prev_keys[i]), false);
    if (hd->prev_buttons && k < cap) {
        memset(&out[k], 0, sizeof out[k]);
        out[k].type = AURORA_INPUT_MOUSE;
        k++;
    }
    hd->prev_mods = 0;
    hd->nprev = 0;
    hd->prev_buttons = 0;
    return k;
}
