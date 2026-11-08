/* 0.9d: fuzz the ELF loader (validation + static-PIE relocation). The
 * relocation callback writes nowhere; it only exercises the parser's bounds
 * checks. A crash or sanitizer report here is a bug in elf.c. */
#include <stdint.h>
#include <stddef.h>
#include "core/elf.h"

#define USER_BASE 0x0000000000400000ull
#define USER_LIMIT 0x0000700000000000ull

static bool put_nowhere(void *ctx, uint64_t vaddr, uint64_t value)
{
    (void)ctx;
    (void)vaddr;
    (void)value;
    return true;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct elf_image img;
    if (elf_validate(data, size, USER_BASE, USER_LIMIT, &img) == ELF_OK) {
        uint32_t n = 0;
        elf_relocate(data, size, &img, 0x1000000000ull, put_nowhere, NULL, &n);
    }
    return 0;
}
