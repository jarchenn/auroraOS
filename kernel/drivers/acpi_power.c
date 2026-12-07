/* 1.4: decoders for battery, backlight and processor-performance objects
 * (see drivers/acpi_power.h). Portable: the kernel and the host fuzzer
 * (tools/fuzz/harness/fuzz_aml.c) compile this file. */
#include <uacpi/types.h>
#include <uacpi/status.h>
#include "drivers/acpi_power.h"
#include "lib.h"

static int pkg_of(uacpi_object *o, uacpi_object_array *a)
{
    if (!o || uacpi_object_get_type(o) != UACPI_OBJECT_PACKAGE || uacpi_object_get_package(o, a) != UACPI_STATUS_OK)
        return -1;
    return 0;
}

static int int_at(const uacpi_object_array *a, size_t i, uint32_t *out)
{
    uint64_t v;
    if (i >= a->count || !a->objects[i] || uacpi_object_get_type(a->objects[i]) != UACPI_OBJECT_INTEGER ||
        uacpi_object_get_integer(a->objects[i], &v) != UACPI_STATUS_OK)
        return -1;
    *out = v > 0xFFFFFFFFull ? ACPI_BATT_UNKNOWN : (uint32_t)v;
    return 0;
}

/* Strings may also be buffers (some firmware) or integers; anything else
 * leaves the field empty. Only printable ASCII is kept. */
static void str_at(const uacpi_object_array *a, size_t i, char *dst, size_t cap)
{
    dst[0] = 0;
    if (i >= a->count || !a->objects[i])
        return;
    uacpi_object_type t = uacpi_object_get_type(a->objects[i]);
    if (t != UACPI_OBJECT_STRING && t != UACPI_OBJECT_BUFFER)
        return;
    uacpi_data_view v;
    if (uacpi_object_get_string_or_buffer(a->objects[i], &v) != UACPI_STATUS_OK || !v.const_bytes)
        return;
    size_t n = 0;
    for (size_t k = 0; k < v.length && n + 1 < cap; k++) {
        uint8_t c = v.const_bytes[k];
        if (!c)
            break;
        dst[n++] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
    }
    dst[n] = 0;
}

int acpi_decode_bif(struct uacpi_object *pkg, struct acpi_battery_info *out)
{
    uacpi_object_array a;
    memset(out, 0, sizeof *out);
    if (pkg_of(pkg, &a))
        return -1;
    if (a.count < 13)
        return -2;
    uint32_t g1, g2;
    if (int_at(&a, 0, &out->power_unit) || int_at(&a, 1, &out->design_capacity) ||
        int_at(&a, 2, &out->last_full_capacity) || int_at(&a, 3, &out->technology) ||
        int_at(&a, 4, &out->design_voltage) || int_at(&a, 5, &out->warning_capacity) ||
        int_at(&a, 6, &out->low_capacity) || int_at(&a, 7, &g1) || int_at(&a, 8, &g2))
        return -1;
    if (out->power_unit > 1)
        return -2;
    str_at(&a, 9, out->model, sizeof out->model);
    str_at(&a, 10, out->serial, sizeof out->serial);
    str_at(&a, 11, out->type, sizeof out->type);
    str_at(&a, 12, out->oem, sizeof out->oem);
    out->cycle_count = ACPI_BATT_UNKNOWN;
    out->valid = true;
    return 0;
}

int acpi_decode_bix(struct uacpi_object *pkg, struct acpi_battery_info *out)
{
    uacpi_object_array a;
    memset(out, 0, sizeof *out);
    if (pkg_of(pkg, &a))
        return -1;
    if (a.count < 20)
        return -2;
    uint32_t rev, skip;
    if (int_at(&a, 0, &rev) || int_at(&a, 1, &out->power_unit) || int_at(&a, 2, &out->design_capacity) ||
        int_at(&a, 3, &out->last_full_capacity) || int_at(&a, 4, &out->technology) ||
        int_at(&a, 5, &out->design_voltage) || int_at(&a, 6, &out->warning_capacity) ||
        int_at(&a, 7, &out->low_capacity) || int_at(&a, 8, &out->cycle_count))
        return -1;
    for (size_t i = 9; i <= 15; i++) /* accuracy, sampling times, averaging, granularity */
        if (int_at(&a, i, &skip))
            return -1;
    if (out->power_unit > 1)
        return -2;
    str_at(&a, 16, out->model, sizeof out->model);
    str_at(&a, 17, out->serial, sizeof out->serial);
    str_at(&a, 18, out->type, sizeof out->type);
    str_at(&a, 19, out->oem, sizeof out->oem);
    out->bix = true;
    out->valid = true;
    return 0;
}

int acpi_decode_bst(struct uacpi_object *pkg, struct acpi_battery_status *out)
{
    uacpi_object_array a;
    memset(out, 0, sizeof *out);
    if (pkg_of(pkg, &a))
        return -1;
    if (a.count < 4)
        return -2;
    if (int_at(&a, 0, &out->state) || int_at(&a, 1, &out->rate) || int_at(&a, 2, &out->remaining) ||
        int_at(&a, 3, &out->voltage))
        return -1;
    if (out->state > 7)
        return -2;
    out->valid = true;
    return 0;
}

int acpi_battery_percent(const struct acpi_battery_info *bi, const struct acpi_battery_status *bs)
{
    if (!bi->valid || !bs->valid || bs->remaining == ACPI_BATT_UNKNOWN)
        return -1;
    uint32_t full = bi->last_full_capacity;
    if (full == 0 || full == ACPI_BATT_UNKNOWN)
        full = bi->design_capacity;
    if (full == 0 || full == ACPI_BATT_UNKNOWN)
        return -1;
    uint64_t pct = (uint64_t)bs->remaining * 100 / full;
    return pct > 100 ? 100 : (int)pct;
}

int acpi_decode_bcl(struct uacpi_object *pkg, struct acpi_backlight_levels *out)
{
    uacpi_object_array a;
    memset(out, 0, sizeof *out);
    if (pkg_of(pkg, &a))
        return -1;
    if (a.count < 3 || a.count > 256)
        return -2;
    uint32_t full, batt;
    if (int_at(&a, 0, &full) || int_at(&a, 1, &batt) || full > 100 || batt > 100)
        return -2;
    out->full_power = (uint8_t)full;
    out->on_battery = (uint8_t)batt;
    for (size_t i = 2; i < a.count; i++) {
        uint32_t v;
        if (int_at(&a, i, &v) || v > 100)
            return -2;
        /* insertion into the sorted, unique list */
        int j = 0;
        while (j < out->count && out->level[j] < v)
            j++;
        if (j < out->count && out->level[j] == v)
            continue;
        if (out->count >= ACPI_MAX_BRIGHTNESS)
            return -2;
        memmove(&out->level[j + 1], &out->level[j], (size_t)(out->count - j));
        out->level[j] = (uint8_t)v;
        out->count++;
    }
    return out->count ? 0 : -2;
}

int acpi_decode_pss(struct uacpi_object *pkg, struct acpi_pstate *out, int max)
{
    uacpi_object_array a;
    if (pkg_of(pkg, &a))
        return -1;
    if (a.count == 0 || a.count > (size_t)max)
        return -2;
    for (size_t i = 0; i < a.count; i++) {
        uacpi_object_array e;
        if (pkg_of(a.objects[i], &e))
            return -1;
        if (e.count < 6)
            return -2;
        struct acpi_pstate *p = &out[i];
        if (int_at(&e, 0, &p->mhz) || int_at(&e, 1, &p->power_mw) || int_at(&e, 2, &p->latency_us) ||
            int_at(&e, 3, &p->bm_latency_us) || int_at(&e, 4, &p->control) || int_at(&e, 5, &p->status))
            return -1;
        if (p->mhz == 0 || p->mhz > 100000)
            return -2;
        /* states are listed from the highest performance down */
        if (i && p->mhz > out[i - 1].mhz)
            return -2;
    }
    return (int)a.count;
}

int acpi_decode_gas_buffer(const uint8_t *b, size_t len, struct acpi_perf_reg *out)
{
    /* Generic Register Descriptor: 0x82, length (u16, 12), space id, bit
     * width, bit offset, access size, address (u64) */
    if (!b || len < 15 || b[0] != 0x82)
        return -2;
    uint16_t l = (uint16_t)(b[1] | b[2] << 8);
    if (l < 12 || (size_t)l + 3 > len)
        return -2;
    out->space = b[3];
    out->bit_width = b[4];
    out->bit_offset = b[5];
    out->access = b[6];
    uint64_t addr = 0;
    for (int i = 0; i < 8; i++)
        addr |= (uint64_t)b[7 + i] << (8 * i);
    out->address = addr;
    if (out->space != 0 && out->space != 1 && out->space != 0x7F)
        return -2;
    if (out->bit_width == 0 || out->bit_width > 64 || out->bit_offset >= 64)
        return -2;
    return 0;
}

int acpi_decode_pct(struct uacpi_object *pkg, struct acpi_perf_reg *ctl, struct acpi_perf_reg *sts)
{
    uacpi_object_array a;
    if (pkg_of(pkg, &a))
        return -1;
    if (a.count < 2)
        return -2;
    struct acpi_perf_reg *outs[2] = { ctl, sts };
    for (int i = 0; i < 2; i++) {
        uacpi_data_view v;
        if (!a.objects[i] || uacpi_object_get_type(a.objects[i]) != UACPI_OBJECT_BUFFER ||
            uacpi_object_get_buffer(a.objects[i], &v) != UACPI_STATUS_OK)
            return -1;
        if (acpi_decode_gas_buffer(v.const_bytes, v.length, outs[i]))
            return -2;
    }
    return 0;
}
