/* Fuzz the DMAR table parser (kernel/drivers/dmar.c, 2.0a). The IOMMU driver
 * reads this ACPI table, which on real firmware is attacker-influenced data,
 * to learn which remapping units exist and which devices they cover, before
 * it turns on DMA protection. The parser must never read past the table and
 * must keep every count within its fixed arrays.
 *
 * Input: the raw table bytes. Checksum and length checks reject almost every
 * mutation, so byte 0 selects whether the harness repairs the length field
 * and the checksum after mutation (so the body is exercised too); the rest is
 * the table from its signature on. */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "drivers/dmar.h"

static void fix_checksum(uint8_t *t, uint32_t len)
{
    t[9] = 0;
    uint8_t s = 0;
    for (uint32_t i = 0; i < len; i++)
        s = (uint8_t)(s + t[i]);
    t[9] = (uint8_t)(-s);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1)
        return 0;
    uint8_t ctl = data[0];
    data++;
    size--;
    if (size < 48 || size > 4096)
        return 0;
    uint8_t *t = malloc(size);
    if (!t)
        return 0;
    memcpy(t, data, size);
    memcpy(t, "DMAR", 4); /* keep most inputs past the signature check */
    if (ctl & 1) {
        /* Make the declared length match the buffer and fix the checksum. */
        t[4] = (uint8_t)size;
        t[5] = (uint8_t)(size >> 8);
        t[6] = t[7] = 0;
        fix_checksum(t, (uint32_t)size);
    }

    struct dmar_info info;
    int r = dmar_parse(t, (uint32_t)size, &info);
    if (r == DMAR_OK) {
        if (info.nunits < 1 || info.nunits > DMAR_MAX_UNITS)
            abort();
        if (info.nrmrr < 0 || info.nrmrr > DMAR_MAX_RMRR)
            abort();
        for (int i = 0; i < info.nunits; i++) {
            struct dmar_unit *u = &info.units[i];
            if (u->nscopes < 0 || u->nscopes > DMAR_MAX_SCOPES || (u->base & 0xFFF) || u->segment != 0)
                abort();
            for (int k = 0; k < u->nscopes; k++)
                if (u->scopes[k].npath < 1 || u->scopes[k].npath > DMAR_MAX_PATH)
                    abort();
        }
        for (int i = 0; i < info.nrmrr; i++)
            if (info.rmrr[i].limit < info.rmrr[i].base || info.rmrr[i].nscopes < 1)
                abort();
    }
    free(t);
    return 0;
}
