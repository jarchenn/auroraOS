/* 1.4: fuzzer for the portable ACPI table parser (drivers/acpi_tables.c,
 * used before the AML interpreter starts: MADT for the APICs and SMP, FADT
 * for the PM registers, HPET). The input is a little "physical memory": the
 * RSDP at offset 0, and every address the tables contain is an offset into
 * the same bytes; the parser's map() callback refuses anything outside
 * them. Also runs the \_S5 byte scan and the RSDP area scan. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "drivers/acpi_tables.h"

static const uint8_t *mem;
static size_t mem_len;

static const uint8_t *map(void *ctx, uint64_t phys, uint32_t len)
{
    (void)ctx;
    if (phys > mem_len || len > mem_len - phys)
        return NULL;
    return mem + phys;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 36 || size > (1u << 20))
        return 0;
    /* a private copy, so a read past the end is an ASan report */
    uint8_t *copy = malloc(size);
    if (!copy)
        return 0;
    memcpy(copy, data, size);
    mem = copy;
    mem_len = size;
    struct acpi_info info;
    memset(&info, 0, sizeof info);
    acpi_parse(copy, map, NULL, &info);
    if (info.have_madt)
        for (uint8_t irq = 0; irq < 16; irq++) {
            uint16_t fl;
            acpi_isa_gsi(&info, irq, &fl);
        }
    uint16_t a, b;
    acpi_find_s5(copy, (uint32_t)size, &a, &b);
    acpi_scan_rsdp(copy, (uint32_t)size);
    free(copy);
    return 0;
}
