#ifndef AURORA_ELF_H
#define AURORA_ELF_H
#include "types.h"

/* ELF64 executable validation (portable, host-tested). Accepts x86-64
 * ET_EXEC images and PIEs (static, or since 1.2 with PT_INTERP) whose PT_LOAD segments lie inside the user range,
 * do not overlap, are not both writable and executable, and whose entry
 * point is inside an executable segment. */
#define ELF_MAX_SEGMENTS 8
#define ELF_MAX_IMAGE_BYTES (1024u * 1024u * 1024u) /* 1.1: was 16 MiB (toolchains) */

enum elf_err {
    ELF_OK = 0,
    ELF_E_TRUNCATED = -1,
    ELF_E_MAGIC = -2,
    ELF_E_CLASS = -3,
    ELF_E_TYPE = -4,
    ELF_E_MACHINE = -5,
    ELF_E_PHDR = -6,
    ELF_E_SEGMENT = -7,
    ELF_E_RANGE = -8,
    ELF_E_OVERLAP = -9,
    ELF_E_WX = -10,
    ELF_E_ENTRY = -11,
    ELF_E_TOOBIG = -12,
    ELF_E_NOLOAD = -13,
    /* 0.9b */
    ELF_E_EXECSTACK = -14, /* PT_GNU_STACK asks for an executable stack */
    ELF_E_DYNAMIC = -15,   /* bad PT_DYNAMIC / relocation table */
    ELF_E_RELOC = -16,     /* relocation other than R_X86_64_RELATIVE, or out of range */
    ELF_E_TEXTREL = -17,   /* relocations against read-only segments */
};

struct elf_segment {
    uint64_t vaddr, memsz, offset, filesz;
    bool writable, executable;
};

struct elf_image {
    uint64_t entry;
    uint64_t phoff;    /* program header table (copied to the user stack for AT_PHDR) */
    uint16_t phnum;
    int nseg;
    struct elf_segment seg[ELF_MAX_SEGMENTS];
    /* 0.9b: position-independent executable (ET_DYN linked at 0) */
    bool pie;
    uint64_t dyn_off, dyn_size; /* PT_DYNAMIC in the file, 0 if none */
    /* 1.2: PT_INTERP of a dynamically linked PIE (D-1.2-1): the absolute
     * path of the dynamic linker at file offset interp_off, interp_len
     * bytes without the NUL; 0 if none. Such an image is relocated by the
     * dynamic linker, not by elf_relocate. */
    uint64_t interp_off, interp_len;
};
#define ELF_INTERP_MAX 255

/* Validates an executable. ET_EXEC images must lie in [user_base,
 * user_limit); ET_DYN (static PIE) images are checked against
 * [0, user_limit - user_base) and loaded at a bias chosen by the caller. */
int elf_validate(const uint8_t *data, size_t size, uint64_t user_base, uint64_t user_limit, struct elf_image *out);
const char *elf_strerror(int err);

/* 0.9b: applies a static PIE's relocations. Only R_X86_64_RELATIVE is
 * accepted, each target must be 8 bytes inside a writable segment, and the
 * image may not need text relocations. For every relocation, put(ctx,
 * vaddr, value) stores `value` at link-time address vaddr (+ bias, by the
 * caller). Returns ELF_OK or an error; at most ELF_MAX_RELOCS entries. */
#define ELF_MAX_RELOCS (1u << 20)
typedef bool (*elf_put_fn)(void *ctx, uint64_t vaddr, uint64_t value);
int elf_relocate(const uint8_t *data, size_t size, const struct elf_image *img, uint64_t bias, elf_put_fn put,
                 void *ctx, uint32_t *count);

#endif
