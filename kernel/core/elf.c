#include "core/elf.h"
#include "lib.h"

#define PT_LOAD 1
#define PT_INTERP 3
#define PT_DYNAMIC 2
#define PT_GNU_STACK 0x6474E551u
#define PF_X 1
#define PF_W 2
#define PAGE 4096ull

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

const char *elf_strerror(int err)
{
    switch (err) {
    case ELF_OK: return "ok";
    case ELF_E_TRUNCATED: return "file truncated";
    case ELF_E_MAGIC: return "not an ELF file";
    case ELF_E_CLASS: return "not a little-endian ELF64 file";
    case ELF_E_TYPE: return "not a static executable (ET_EXEC)";
    case ELF_E_MACHINE: return "not an x86-64 executable";
    case ELF_E_PHDR: return "bad program header table";
    case ELF_E_SEGMENT: return "bad segment (sizes or alignment)";
    case ELF_E_RANGE: return "segment outside the user address range";
    case ELF_E_OVERLAP: return "overlapping segments";
    case ELF_E_WX: return "segment both writable and executable";
    case ELF_E_ENTRY: return "entry point not in an executable segment";
    case ELF_E_TOOBIG: return "image too large";
    case ELF_E_NOLOAD: return "no loadable segments, or a bad interpreter (PT_INTERP)";
    case ELF_E_EXECSTACK: return "executable stack requested";
    case ELF_E_DYNAMIC: return "bad dynamic section";
    case ELF_E_RELOC: return "unsupported or out-of-range relocation";
    case ELF_E_TEXTREL: return "text relocations";
    default: return "invalid executable";
    }
}

int elf_validate(const uint8_t *d, size_t size, uint64_t base, uint64_t limit, struct elf_image *out)
{
    memset(out, 0, sizeof *out);
    if (!d || size < 64)
        return ELF_E_TRUNCATED;
    if (d[0] != 0x7F || d[1] != 'E' || d[2] != 'L' || d[3] != 'F')
        return ELF_E_MAGIC;
    if (d[4] != 2 || d[5] != 1 || d[6] != 1)
        return ELF_E_CLASS;
    uint16_t etype = rd16(d + 16);
    if (etype != 2 && etype != 3)
        return ELF_E_TYPE;
    out->pie = etype == 3;
    if (out->pie) {
        /* Linked at 0, relocated by the loader: check the image against a
         * range of the same size starting at 0. */
        limit -= base;
        base = 0;
    }
    if (rd16(d + 18) != 62 || rd32(d + 20) != 1)
        return ELF_E_MACHINE;
    uint64_t entry = rd64(d + 24);
    uint64_t phoff = rd64(d + 32);
    uint16_t phentsize = rd16(d + 54);
    uint16_t phnum = rd16(d + 56);
    if (phentsize != 56 || phnum == 0 || phnum > 32)
        return ELF_E_PHDR;
    if (phoff > size || (uint64_t)phnum * phentsize > size - phoff)
        return ELF_E_PHDR;
    out->phoff = phoff;
    out->phnum = phnum;
    uint64_t total = 0;
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t *ph = d + phoff + (uint64_t)i * phentsize;
        uint32_t type = rd32(ph);
        uint32_t flags = rd32(ph + 4);
        if (type == PT_DYNAMIC && !out->pie)
            return ELF_E_NOLOAD;
        if (type == PT_INTERP) {
            /* 1.2: only a PIE may name a dynamic linker; one absolute,
             * NUL-terminated path inside the file. */
            uint64_t off = rd64(ph + 8), filesz = rd64(ph + 32);
            if (!out->pie || out->interp_len || off > size || filesz > size - off || filesz < 2 ||
                filesz > ELF_INTERP_MAX + 1 || d[off] != '/' || d[off + filesz - 1] != 0)
                return ELF_E_NOLOAD;
            for (uint64_t k = 0; k + 1 < filesz; k++)
                if (d[off + k] == 0)
                    return ELF_E_NOLOAD;
            out->interp_off = off;
            out->interp_len = filesz - 1;
            continue;
        }
        if (type == PT_GNU_STACK && (flags & PF_X))
            return ELF_E_EXECSTACK;
        if (type == PT_DYNAMIC) {
            uint64_t off = rd64(ph + 8), filesz = rd64(ph + 32);
            if (out->dyn_size || off > size || filesz > size - off || filesz % 16 || filesz == 0)
                return ELF_E_DYNAMIC;
            out->dyn_off = off;
            out->dyn_size = filesz;
            continue;
        }
        if (type != PT_LOAD)
            continue;
        uint64_t off = rd64(ph + 8), vaddr = rd64(ph + 16), filesz = rd64(ph + 32), memsz = rd64(ph + 40);
        if (memsz == 0)
            continue;
        if (out->nseg >= ELF_MAX_SEGMENTS)
            return ELF_E_SEGMENT;
        if (filesz > memsz || off > size || filesz > size - off)
            return ELF_E_SEGMENT;
        if ((vaddr % PAGE) != (off % PAGE))
            return ELF_E_SEGMENT;
        if (vaddr < base || memsz > limit || vaddr > limit - memsz)
            return ELF_E_RANGE;
        if ((flags & PF_W) && (flags & PF_X))
            return ELF_E_WX;
        total += ALIGN_UP(vaddr + memsz, PAGE) - ALIGN_DOWN(vaddr, PAGE);
        if (total > ELF_MAX_IMAGE_BYTES)
            return ELF_E_TOOBIG;
        struct elf_segment *s = &out->seg[out->nseg];
        /* Page-granular overlap check against earlier segments. */
        uint64_t s0 = ALIGN_DOWN(vaddr, PAGE), s1 = ALIGN_UP(vaddr + memsz, PAGE);
        for (int k = 0; k < out->nseg; k++) {
            uint64_t o0 = ALIGN_DOWN(out->seg[k].vaddr, PAGE);
            uint64_t o1 = ALIGN_UP(out->seg[k].vaddr + out->seg[k].memsz, PAGE);
            if (s0 < o1 && o0 < s1)
                return ELF_E_OVERLAP;
        }
        s->vaddr = vaddr;
        s->memsz = memsz;
        s->offset = off;
        s->filesz = filesz;
        s->writable = (flags & PF_W) != 0;
        s->executable = (flags & PF_X) != 0;
        out->nseg++;
    }
    if (out->nseg == 0)
        return ELF_E_NOLOAD;
    for (int k = 0; k < out->nseg; k++) {
        const struct elf_segment *s = &out->seg[k];
        if (s->executable && entry >= s->vaddr && entry < s->vaddr + s->memsz) {
            out->entry = entry;
            return ELF_OK;
        }
    }
    return ELF_E_ENTRY;
}

/* ---- 0.9b: static PIE relocation ------------------------------------------ */

#define DT_NULL 0
#define DT_PLTRELSZ 2
#define DT_RELA 7
#define DT_RELASZ 8
#define DT_RELAENT 9
#define DT_REL 17
#define DT_TEXTREL 22
#define DT_JMPREL 23
#define DT_FLAGS 30
#define DT_RELR 36
#define DF_TEXTREL 4
#define R_X86_64_NONE 0
#define R_X86_64_RELATIVE 8

/* File offset of [vaddr, vaddr+len) if it lies in one segment's file
 * bytes; ~0 otherwise. */
static uint64_t file_off(const struct elf_image *img, uint64_t vaddr, uint64_t len)
{
    for (int k = 0; k < img->nseg; k++) {
        const struct elf_segment *s = &img->seg[k];
        if (vaddr >= s->vaddr && len <= s->filesz && vaddr - s->vaddr <= s->filesz - len)
            return s->offset + (vaddr - s->vaddr);
    }
    return ~0ull;
}

static bool writable_target(const struct elf_image *img, uint64_t vaddr)
{
    for (int k = 0; k < img->nseg; k++) {
        const struct elf_segment *s = &img->seg[k];
        if (s->writable && vaddr >= s->vaddr && s->memsz >= 8 && vaddr - s->vaddr <= s->memsz - 8)
            return true;
    }
    return false;
}

int elf_relocate(const uint8_t *d, size_t size, const struct elf_image *img, uint64_t bias, elf_put_fn put,
                 void *ctx, uint32_t *count)
{
    if (count)
        *count = 0;
    if (!img->pie || !img->dyn_size || img->interp_len)
        return ELF_OK; /* fixed-address image, or (1.2) relocated by its dynamic linker */
    uint64_t rela = 0, relasz = 0, relaent = 24;
    bool have_rela = false;
    for (uint64_t o = img->dyn_off; o + 16 <= img->dyn_off + img->dyn_size; o += 16) {
        uint64_t tag = rd64(d + o), val = rd64(d + o + 8);
        if (tag == DT_NULL)
            break;
        switch (tag) {
        case DT_RELA: rela = val; have_rela = true; break;
        case DT_RELASZ: relasz = val; break;
        case DT_RELAENT: relaent = val; break;
        case DT_REL:
        case DT_RELR:
            return ELF_E_RELOC; /* lld emits RELA unless asked otherwise */
        case DT_JMPREL:
        case DT_PLTRELSZ:
            if (val)
                return ELF_E_RELOC; /* static: no PLT */
            break;
        case DT_TEXTREL: return ELF_E_TEXTREL;
        case DT_FLAGS:
            if (val & DF_TEXTREL)
                return ELF_E_TEXTREL;
            break;
        default: break;
        }
    }
    if (!have_rela || relasz == 0)
        return ELF_OK;
    if (relaent != 24 || relasz % 24 || relasz / 24 > ELF_MAX_RELOCS)
        return ELF_E_DYNAMIC;
    uint64_t off = file_off(img, rela, relasz);
    if (off == ~0ull || off > size || relasz > size - off)
        return ELF_E_DYNAMIC;
    uint32_t n = 0;
    for (uint64_t i = 0; i < relasz; i += 24) {
        const uint8_t *r = d + off + i;
        uint64_t where = rd64(r), info = rd64(r + 8), addend = rd64(r + 16);
        uint32_t type = (uint32_t)info;
        if (type == R_X86_64_NONE)
            continue;
        if (type != R_X86_64_RELATIVE || (info >> 32) != 0)
            return ELF_E_RELOC;
        if (!writable_target(img, where))
            return ELF_E_TEXTREL;
        if (!put(ctx, where, bias + addend))
            return ELF_E_RELOC;
        n++;
    }
    if (count)
        *count = n;
    return ELF_OK;
}
