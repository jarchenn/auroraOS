/* HID report-descriptor parser and keyboard usage translation (see
 * drivers/hid.h). Portable. */
#include "drivers/hid.h"
#include "lib.h"

#define MAX_USAGES 32
/* 2.1d: report IDs up to 255 (Logitech's HID++ reports use 0x10/0x11 next
 * to the keyboard and mouse reports, so a real descriptor needs them). */
#define MAX_IDS 256

struct gstate {
    uint16_t page;
    int32_t lmin, lmax;
    uint32_t rsize, rcount;
    uint8_t rid;
};

static void set_field(struct hid_field *f, uint8_t rid, uint32_t off, uint32_t size, uint32_t count, bool sign,
                      bool rel)
{
    if (f->present)
        return; /* first match wins */
    f->present = true;
    f->report_id = rid;
    f->bit_offset = (uint16_t)off;
    f->bit_size = (uint8_t)size;
    f->count = (uint8_t)count;
    f->is_signed = sign;
    f->relative = rel;
}

int hid_parse(const uint8_t *d, size_t len, struct hid_layout *out)
{
    memset(out, 0, sizeof *out);
    struct gstate g, stack[4];
    int sp = 0;
    memset(&g, 0, sizeof g);
    uint32_t usages[MAX_USAGES];
    int nusage = 0;
    uint32_t umin = 0, umax = 0;
    bool have_range = false;
    uint16_t in_off[MAX_IDS], out_off[MAX_IDS]; /* bit offsets per report ID */
    memset(in_off, 0, sizeof in_off);
    memset(out_off, 0, sizeof out_off);
    int depth = 0;
    size_t i = 0;
    while (i < len) {
        uint8_t p = d[i++];
        if (p == 0xFE) { /* long item */
            if (i + 2 > len)
                return HID_E_BAD;
            i += 2 + d[i];
            continue;
        }
        size_t sz = (p & 3) == 3 ? 4 : (p & 3);
        if (i + sz > len)
            return HID_E_BAD;
        uint32_t u = 0;
        for (size_t k = 0; k < sz; k++)
            u |= (uint32_t)d[i + k] << (8 * k);
        int32_t s = sz == 1 ? (int8_t)u : sz == 2 ? (int16_t)u : (int32_t)u;
        i += sz;
        out->items++;
        uint8_t type = (p >> 2) & 3, tag = p >> 4;
        if (type == 1) { /* global */
            switch (tag) {
            case 0: g.page = (uint16_t)u; break;
            case 1: g.lmin = s; break;
            case 2: g.lmax = (g.lmin < 0) ? s : (int32_t)u; break;
            case 7: g.rsize = u; break;
            case 8:
                if (u == 0 || u >= MAX_IDS)
                    return HID_E_UNSUPPORTED;
                g.rid = (uint8_t)u;
                out->uses_report_ids = true;
                break;
            case 9: g.rcount = u; break;
            case 10:
                if (sp < 4)
                    stack[sp++] = g;
                break;
            case 11:
                if (sp > 0)
                    g = stack[--sp];
                break;
            default: break;
            }
        } else if (type == 2) { /* local */
            uint32_t full = sz == 4 ? u : ((uint32_t)g.page << 16 | u);
            if (tag == 0 && nusage < MAX_USAGES)
                usages[nusage++] = full;
            else if (tag == 1) {
                umin = full;
                have_range = true;
            } else if (tag == 2)
                umax = full;
        } else if (type == 0) { /* main */
            if (tag == 10) {
                depth++;
            } else if (tag == 12) {
                depth--;
            } else if (tag == 8 || tag == 9) {
                bool input = tag == 8;
                uint16_t *offs = input ? in_off : out_off;
                uint32_t base = offs[g.rid];
                bool constant = u & 1, variable = u & 2, rel = u & 4;
                bool sign = g.lmin < 0;
                if (g.rsize > 32 || g.rcount > 255)
                    return HID_E_UNSUPPORTED;
                if (!constant && input) {
                    if (variable) {
                        for (uint32_t k = 0; k < g.rcount; k++) {
                            uint32_t usage = (int)k < nusage ? usages[k]
                                             : have_range ? umin + k
                                             : nusage ? usages[nusage - 1] : 0;
                            if (have_range && usage > umax)
                                break;
                            uint32_t off = base + k * g.rsize;
                            uint16_t pg = (uint16_t)(usage >> 16), us = (uint16_t)usage;
                            if (pg == 9 && g.rsize == 1) {
                                if (!out->buttons.present)
                                    set_field(&out->buttons, g.rid, off, 1, 0, false, false);
                                if (out->buttons.report_id == g.rid && out->buttons.count < 16)
                                    out->buttons.count++;
                            } else if (pg == 1 && us == 0x30) {
                                set_field(&out->x, g.rid, off, g.rsize, 1, sign, rel);
                            } else if (pg == 1 && us == 0x31) {
                                set_field(&out->y, g.rid, off, g.rsize, 1, sign, rel);
                            } else if (pg == 1 && us == 0x38) {
                                set_field(&out->wheel, g.rid, off, g.rsize, 1, sign, rel);
                            } else if (pg == 7 && us >= 0xE0 && us <= 0xE7 && g.rsize == 1) {
                                if (!out->modifiers.present)
                                    set_field(&out->modifiers, g.rid, off, 1, 0, false, false);
                                if (out->modifiers.report_id == g.rid && out->modifiers.count < 8)
                                    out->modifiers.count++;
                            }
                        }
                    } else {
                        uint16_t pg = (uint16_t)((have_range ? umin : nusage ? usages[0] : 0) >> 16);
                        if (pg == 7)
                            set_field(&out->keys, g.rid, base, g.rsize, g.rcount, false, false);
                    }
                } else if (!constant && !input) {
                    uint16_t pg = (uint16_t)((have_range ? umin : nusage ? usages[0] : 0) >> 16);
                    if (pg == 8)
                        set_field(&out->leds, g.rid, base, g.rsize, g.rcount, false, false);
                }
                if (base + g.rsize * g.rcount > 0xFFFF)
                    return HID_E_UNSUPPORTED;
                offs[g.rid] = (uint16_t)(base + g.rsize * g.rcount);
            }
            nusage = 0;
            have_range = false;
            umin = umax = 0;
        }
    }
    if (depth != 0)
        return HID_E_BAD;
    for (int r = 0; r < 4; r++)
        out->input_bytes[r] = (uint16_t)((in_off[r] + 7) / 8);
    return HID_OK;
}

int32_t hid_get(const struct hid_field *f, const uint8_t *rep, size_t len, int index)
{
    if (!f->present || index < 0)
        return 0;
    uint32_t bit = f->bit_offset + (uint32_t)index * f->bit_size;
    if ((bit + f->bit_size + 7) / 8 > len || f->bit_size == 0)
        return 0;
    uint32_t v = 0;
    for (uint32_t b = 0; b < f->bit_size; b++) {
        uint32_t at = bit + b;
        if (rep[at / 8] & (1u << (at % 8)))
            v |= 1u << b;
    }
    if (f->is_signed && f->bit_size < 32 && (v & (1u << (f->bit_size - 1))))
        v |= ~0u << f->bit_size;
    return (int32_t)v;
}

static const uint16_t usage_map[0x66] = {
    [0x04] = 0x1E, [0x05] = 0x30, [0x06] = 0x2E, [0x07] = 0x20, [0x08] = 0x12, [0x09] = 0x21, [0x0A] = 0x22,
    [0x0B] = 0x23, [0x0C] = 0x17, [0x0D] = 0x24, [0x0E] = 0x25, [0x0F] = 0x26, [0x10] = 0x32, [0x11] = 0x31,
    [0x12] = 0x18, [0x13] = 0x19, [0x14] = 0x10, [0x15] = 0x13, [0x16] = 0x1F, [0x17] = 0x14, [0x18] = 0x16,
    [0x19] = 0x2F, [0x1A] = 0x11, [0x1B] = 0x2D, [0x1C] = 0x15, [0x1D] = 0x2C,
    [0x1E] = 0x02, [0x1F] = 0x03, [0x20] = 0x04, [0x21] = 0x05, [0x22] = 0x06, [0x23] = 0x07, [0x24] = 0x08,
    [0x25] = 0x09, [0x26] = 0x0A, [0x27] = 0x0B,
    [0x28] = 0x1C, [0x29] = 0x01, [0x2A] = 0x0E, [0x2B] = 0x0F, [0x2C] = 0x39, [0x2D] = 0x0C, [0x2E] = 0x0D,
    [0x2F] = 0x1A, [0x30] = 0x1B, [0x31] = 0x2B, [0x32] = 0x2B, [0x33] = 0x27, [0x34] = 0x28, [0x35] = 0x29,
    [0x36] = 0x33, [0x37] = 0x34, [0x38] = 0x35, [0x39] = 0x3A,
    [0x3A] = 0x3B, [0x3B] = 0x3C, [0x3C] = 0x3D, [0x3D] = 0x3E, [0x3E] = 0x3F, [0x3F] = 0x40, [0x40] = 0x41,
    [0x41] = 0x42, [0x42] = 0x43, [0x43] = 0x44, [0x44] = 0x57, [0x45] = 0x58,
    [0x46] = 0x137, [0x47] = 0x46, [0x49] = 0x152, [0x4A] = 0x147, [0x4B] = 0x149, [0x4C] = 0x153,
    [0x4D] = 0x14F, [0x4E] = 0x151, [0x4F] = 0x14D, [0x50] = 0x14B, [0x51] = 0x150, [0x52] = 0x148,
    [0x53] = 0x45, [0x54] = 0x135, [0x55] = 0x37, [0x56] = 0x4A, [0x57] = 0x4E, [0x58] = 0x11C,
    [0x59] = 0x4F, [0x5A] = 0x50, [0x5B] = 0x51, [0x5C] = 0x4B, [0x5D] = 0x4C, [0x5E] = 0x4D, [0x5F] = 0x47,
    [0x60] = 0x48, [0x61] = 0x49, [0x62] = 0x52, [0x63] = 0x53, [0x64] = 0x56, [0x65] = 0x15D,
};

uint16_t hid_usage_to_set1(uint8_t usage) { return usage < ARRAY_LEN(usage_map) ? usage_map[usage] : 0; }

uint16_t hid_modifier_to_set1(int bit)
{
    static const uint16_t m[8] = { 0x1D, 0x2A, 0x38, 0x15B, 0x11D, 0x36, 0x138, 0x15C };
    return bit >= 0 && bit < 8 ? m[bit] : 0;
}
