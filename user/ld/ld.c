/* Aurora's dynamic linker, /system/lib/ld.so (1.2, D-1.2-1 .. D-1.2-5).
 *
 * The kernel maps a dynamically linked program (a PIE with PT_INTERP)
 * without relocating it, loads this file (a static PIE the kernel does
 * relocate) at another random base and enters _start (entry.S) with the
 * program's initial stack. ld_main then:
 *   - loads the DT_NEEDED libraries breadth first, from LD_LIBRARY_PATH
 *     and /system/lib, each at its own random base (ASLR);
 *   - lays out static TLS for the program and every library;
 *   - applies relocations (libraries first, the program last, so COPY
 *     relocations read relocated data); PLT slots are bound lazily on the
 *     first call through _dl_runtime_resolve unless LD_BIND_NOW is set or
 *     an object asks for BIND_NOW;
 *   - hands the TLS layout and the constructor lists to the libc
 *     (`__aurora_dl`, user/libc/src/dl.h), which runs them in __aurora_start;
 *   - returns the program's entry point; entry.S jumps there.
 * LD_DEBUG=libs prints where each object was loaded, LD_DEBUG=bindings
 * every symbol binding (LD_DEBUG=all: both), on standard error.
 *
 * Freestanding: no libc (the libc is one of the things being loaded). */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <aurora_abi.h>
#include "../libc/src/dl.h"

#define PT_LOAD 1
#define PT_DYNAMIC 2
#define PT_TLS 7
#define PF_X 1
#define PF_W 2
#define DT_NULL 0
#define DT_NEEDED 1
#define DT_PLTRELSZ 2
#define DT_PLTGOT 3
#define DT_HASH 4
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_RELA 7
#define DT_RELASZ 8
#define DT_RELAENT 9
#define DT_SONAME 14
#define DT_REL 17
#define DT_TEXTREL 22
#define DT_JMPREL 23
#define DT_BIND_NOW 24
#define DT_INIT_ARRAY 25
#define DT_FINI_ARRAY 26
#define DT_INIT_ARRAYSZ 27
#define DT_FINI_ARRAYSZ 28
#define DT_FLAGS 30
#define DT_PREINIT_ARRAY 32
#define DT_PREINIT_ARRAYSZ 33
#define DT_RELR 36
#define DT_FLAGS_1 0x6ffffffb
#define DF_TEXTREL 4
#define DF_BIND_NOW 8
#define DF_1_NOW 1
#define R_X86_64_NONE 0
#define R_X86_64_64 1
#define R_X86_64_COPY 5
#define R_X86_64_GLOB_DAT 6
#define R_X86_64_JUMP_SLOT 7
#define R_X86_64_RELATIVE 8
#define R_X86_64_TPOFF64 18
#define STB_LOCAL 0
#define STB_WEAK 2
#define STT_TLS 6
#define SHN_UNDEF 0
#define PAGE 4096ull
#define MAX_OBJ AURORA_DL_MAX_OBJ
#define MAX_SEG 8

typedef struct {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} Phdr;
typedef struct {
    uint32_t name;
    uint8_t info, other;
    uint16_t shndx;
    uint64_t value, size;
} Sym;
typedef struct {
    uint64_t offset, info;
    int64_t addend;
} Rela;
typedef struct {
    int64_t tag;
    uint64_t val;
} Dyn;

struct obj {
    const char *name;
    uintptr_t base;
    const Dyn *dyn;
    const char *strtab;
    const Sym *symtab;
    const uint32_t *hash;
    const Rela *rela, *jmprel;
    size_t relasz, jmprelsz;
    uint64_t *pltgot;
    bool bind_now;
    const char *soname;
    /* TLS */
    uintptr_t tls_image;
    size_t tls_filesz, tls_memsz, tls_align, tls_offset;
    void (**init[3])(void); /* preinit, init, fini */
    size_t ninit[3];
};

static struct obj objs[MAX_OBJ];
static int nobj;
static int dbg_libs, dbg_bind, bind_now_env;
static const char *lib_path;

/* ---- system calls and small helpers ----------------------------------------- */

static long sys6(long n, long a, long b, long c, long d, long e, long f)
{
    long r;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "memory");
    return r;
}
#define sys3(n, a, b, c) sys6((n), (long)(a), (long)(b), (long)(c), 0, 0, 0)

void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *o = d;
    const uint8_t *i = s;
    while (n--)
        *o++ = *i++;
    return d;
}
void *memset(void *d, int c, size_t n)
{
    uint8_t *o = d;
    while (n--)
        *o++ = (uint8_t)c;
    return d;
}
static size_t slen(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}
static bool seq(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}
static const char *env_val(char **envp, const char *name)
{
    size_t n = slen(name);
    for (; *envp; envp++) {
        const char *e = *envp;
        size_t i = 0;
        while (i < n && e[i] == name[i])
            i++;
        if (i == n && e[n] == '=')
            return e + n + 1;
    }
    return NULL;
}

static void out(const char *s) { sys3(SYS_WRITE, 2, s, slen(s)); }
static void out_hex(uint64_t v)
{
    char b[19] = "0x";
    for (int i = 0; i < 16; i++)
        b[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15];
    b[18] = 0;
    out(b);
}
__attribute__((noreturn)) static void fail(const char *what, const char *name)
{
    out("ld.so: ");
    out(what);
    if (name) {
        out(": ");
        out(name);
    }
    out("\n");
    sys3(SYS_EXIT, 127, 0, 0);
    __builtin_unreachable();
}

static uint64_t align_up(uint64_t v, uint64_t a) { return a > 1 ? (v + a - 1) & ~(a - 1) : v; }

/* ---- objects ----------------------------------------------------------------- */

static void parse_dynamic(struct obj *o)
{
    uintptr_t b = o->base;
    size_t ia[3] = { 0, 0, 0 }, isz[3] = { 0, 0, 0 };
    uint64_t flags = 0, flags1 = 0;
    for (const Dyn *d = o->dyn; d->tag != DT_NULL; d++) {
        switch (d->tag) {
        case DT_STRTAB: o->strtab = (const char *)(b + d->val); break;
        case DT_SYMTAB: o->symtab = (const Sym *)(b + d->val); break;
        case DT_HASH: o->hash = (const uint32_t *)(b + d->val); break;
        case DT_RELA: o->rela = (const Rela *)(b + d->val); break;
        case DT_RELASZ: o->relasz = d->val; break;
        case DT_RELAENT:
            if (d->val != sizeof(Rela))
                fail("bad DT_RELAENT", o->name);
            break;
        case DT_JMPREL: o->jmprel = (const Rela *)(b + d->val); break;
        case DT_PLTRELSZ: o->jmprelsz = d->val; break;
        case DT_PLTGOT: o->pltgot = (uint64_t *)(b + d->val); break;
        case DT_PREINIT_ARRAY: ia[0] = d->val; break;
        case DT_PREINIT_ARRAYSZ: isz[0] = d->val; break;
        case DT_INIT_ARRAY: ia[1] = d->val; break;
        case DT_INIT_ARRAYSZ: isz[1] = d->val; break;
        case DT_FINI_ARRAY: ia[2] = d->val; break;
        case DT_FINI_ARRAYSZ: isz[2] = d->val; break;
        case DT_FLAGS: flags = d->val; break;
        case DT_FLAGS_1: flags1 = d->val; break;
        case DT_BIND_NOW: o->bind_now = true; break;
        case DT_TEXTREL: fail("text relocations are not supported", o->name);
        case DT_REL:
        case DT_RELR: fail("only RELA relocations are supported", o->name);
        default: break;
        }
    }
    if (flags & DF_TEXTREL)
        fail("text relocations are not supported", o->name);
    if ((flags & DF_BIND_NOW) || (flags1 & DF_1_NOW))
        o->bind_now = true;
    if (!o->strtab || !o->symtab)
        fail("no dynamic symbol table", o->name);
    for (int i = 0; i < 3; i++) {
        o->init[i] = ia[i] ? (void (**)(void))(b + ia[i]) : NULL;
        o->ninit[i] = isz[i] / sizeof(void *);
    }
    for (const Dyn *d = o->dyn; d->tag != DT_NULL; d++)
        if (d->tag == DT_SONAME)
            o->soname = o->strtab + d->val;
}

static bool is_loaded(const char *name)
{
    for (int i = 1; i < nobj; i++) {
        if (seq(objs[i].name, name) || (objs[i].soname && seq(objs[i].soname, name)))
            return true;
    }
    return false;
}

static uint64_t random64(void)
{
    uint64_t r = 0;
    if (sys3(SYS_GETRANDOM, &r, sizeof r, 0) != sizeof r)
        fail("getrandom failed", NULL);
    return r;
}

static int open_lib(const char *name, char *path, size_t cap)
{
    bool has_slash = false;
    for (const char *p = name; *p; p++)
        has_slash |= *p == '/';
    if (has_slash) {
        if (slen(name) >= cap)
            return -1;
        memcpy(path, name, slen(name) + 1);
        return (int)sys3(SYS_OPEN, path, AURORA_O_RDONLY, 0);
    }
    /* LD_LIBRARY_PATH (colon-separated), then /system/lib, then the
     * ports' libraries. */
    const char *dirs[3] = { lib_path, "/system/lib", "/system/ports/lib" };
    for (int k = 0; k < 3; k++) {
        const char *p = dirs[k];
        while (p && *p) {
            const char *e = p;
            while (*e && *e != ':')
                e++;
            size_t dn = (size_t)(e - p), nn = slen(name);
            if (dn && dn + 1 + nn < cap) {
                memcpy(path, p, dn);
                path[dn] = '/';
                memcpy(path + dn + 1, name, nn + 1);
                long fd = sys3(SYS_OPEN, path, AURORA_O_RDONLY, 0);
                if (fd >= 0)
                    return (int)fd;
            }
            p = *e ? e + 1 : e;
        }
    }
    return -1;
}

/* Loads one shared library: the file is read into a private copy, its
 * PT_LOAD segments copied into a fresh region at a random address, and the
 * read-only segments given their final protection (relocations only touch
 * writable segments: no text relocations). */
static struct obj *load_lib(const char *name)
{
    if (nobj >= MAX_OBJ)
        fail("too many libraries", name);
    static char paths[MAX_OBJ][256];
    char *path = paths[nobj];
    int fd = open_lib(name, path, sizeof paths[0]);
    if (fd < 0)
        fail("library not found", name);
    struct aurora_stat st;
    if (sys3(SYS_FSTAT, fd, &st, 0) < 0 || st.size < 64 || st.size > (1ull << 30))
        fail("cannot read library", path);
    long fm = sys6(SYS_MMAP, 0, (long)st.size, AURORA_PROT_READ, AURORA_MAP_PRIVATE, fd, 0);
    sys3(SYS_CLOSE, fd, 0, 0);
    if (fm < 0 && fm > -4096)
        fail("cannot map library", path);
    const uint8_t *f = (const uint8_t *)fm;
    if (f[0] != 0x7f || f[1] != 'E' || f[2] != 'L' || f[3] != 'F' || f[4] != 2 || f[5] != 1 ||
        *(const uint16_t *)(f + 16) != 3 || *(const uint16_t *)(f + 18) != 62 || *(const uint16_t *)(f + 54) != sizeof(Phdr))
        fail("not an x86-64 shared library", path);
    uint64_t phoff = *(const uint64_t *)(f + 32);
    uint16_t phnum = *(const uint16_t *)(f + 56);
    if (phnum == 0 || phnum > 64 || phoff > st.size || phnum * sizeof(Phdr) > st.size - phoff)
        fail("bad program headers", path);
    const Phdr *ph = (const Phdr *)(f + phoff);
    uint64_t span = 0, dynv = 0;
    for (int i = 0; i < phnum; i++) {
        if (ph[i].type == PT_LOAD) {
            if (ph[i].filesz > ph[i].memsz || ph[i].offset > st.size || ph[i].filesz > st.size - ph[i].offset ||
                ph[i].memsz > (1ull << 32) || ph[i].vaddr > (1ull << 32))
                fail("bad segment", path);
            if ((ph[i].flags & PF_W) && (ph[i].flags & PF_X))
                fail("writable and executable segment", path);
            uint64_t end = align_up(ph[i].vaddr + ph[i].memsz, PAGE);
            span = end > span ? end : span;
        } else if (ph[i].type == PT_DYNAMIC) {
            dynv = ph[i].vaddr;
        }
    }
    if (!span || !dynv)
        fail("not a dynamic library", path);
    /* ASLR (D-1.2-4): the region starts at the kernel's per-exec random
     * mmap base plus a random gap of up to 2^16 pages per library. */
    uint64_t gap = (random64() % 65536) * PAGE;
    long r = sys6(SYS_MMAP, 0, (long)(span + gap), AURORA_PROT_READ | AURORA_PROT_WRITE,
                  AURORA_MAP_PRIVATE | AURORA_MAP_ANONYMOUS, -1, 0);
    if (r < 0 && r > -4096)
        fail("out of memory", path);
    if (gap)
        sys3(SYS_MUNMAP, r, gap, 0);
    uintptr_t base = (uintptr_t)r + gap;
    struct obj *o = &objs[nobj++];
    memset(o, 0, sizeof *o);
    o->name = path;
    o->base = base;
    for (int i = 0; i < phnum; i++) {
        if (ph[i].type == PT_LOAD && ph[i].filesz)
            memcpy((void *)(base + ph[i].vaddr), f + ph[i].offset, ph[i].filesz);
        if (ph[i].type == PT_TLS) {
            o->tls_image = base + ph[i].vaddr;
            o->tls_filesz = ph[i].filesz;
            o->tls_memsz = ph[i].memsz;
            o->tls_align = ph[i].align ? ph[i].align : 1;
        }
    }
    for (int i = 0; i < phnum; i++) {
        if (ph[i].type != PT_LOAD || (ph[i].flags & PF_W))
            continue;
        uint64_t a = (base + ph[i].vaddr) & ~(PAGE - 1), e = align_up(base + ph[i].vaddr + ph[i].memsz, PAGE);
        long prot = AURORA_PROT_READ | ((ph[i].flags & PF_X) ? AURORA_PROT_EXEC : 0);
        if (sys3(SYS_MPROTECT, a, e - a, prot) < 0)
            fail("mprotect failed", path);
    }
    o->dyn = (const Dyn *)(base + dynv);
    sys3(SYS_MUNMAP, fm, align_up(st.size, PAGE), 0);
    parse_dynamic(o);
    if (dbg_libs) {
        out("ld.so: loaded ");
        out(path);
        out(" at ");
        out_hex(base);
        out("\n");
    }
    return o;
}

/* ---- symbols ------------------------------------------------------------------- */

static uint32_t elf_hash(const char *s)
{
    uint32_t h = 0;
    while (*s) {
        h = (h << 4) + (uint8_t)*s++;
        uint32_t g = h & 0xf0000000u;
        if (g)
            h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

static const Sym *find_in(const struct obj *o, const char *name, uint32_t h)
{
    if (!o->hash)
        return NULL;
    uint32_t nbucket = o->hash[0];
    const uint32_t *bucket = o->hash + 2, *chain = bucket + nbucket;
    for (uint32_t i = bucket[h % nbucket]; i; i = chain[i]) {
        const Sym *s = &o->symtab[i];
        if (s->shndx != SHN_UNDEF && (s->info >> 4) != STB_LOCAL && seq(o->strtab + s->name, name))
            return s;
    }
    return NULL;
}

/* Global scope: the program, then the libraries in load order. */
static const Sym *lookup(const char *name, int from, const struct obj **def)
{
    uint32_t h = elf_hash(name);
    for (int i = from; i < nobj; i++) {
        const Sym *s = find_in(&objs[i], name, h);
        if (s) {
            *def = &objs[i];
            return s;
        }
    }
    return NULL;
}

/* Resolves symbol `idx` of `o` for a relocation; 0 for an undefined weak. */
static uint64_t resolve(const struct obj *o, uint32_t idx, const struct obj **def, const Sym **dsym, const char *how)
{
    const Sym *s = &o->symtab[idx];
    const char *name = o->strtab + s->name;
    const Sym *d = lookup(name, 0, def);
    *dsym = d;
    if (!d) {
        if ((s->info >> 4) == STB_WEAK)
            return 0;
        fail("undefined symbol", name);
    }
    if (dbg_bind) {
        out("ld.so: bind ");
        out(name);
        out(" in ");
        out(o->name);
        out(" -> ");
        out((*def)->name);
        out(how);
    }
    return (d->info & 15) == STT_TLS ? d->value : (*def)->base + d->value;
}

/* ---- relocation ----------------------------------------------------------------- */

static void relocate(struct obj *o)
{
    for (size_t i = 0; i < o->relasz / sizeof(Rela); i++) {
        const Rela *r = &o->rela[i];
        uint32_t type = (uint32_t)r->info, idx = (uint32_t)(r->info >> 32);
        uint64_t *where = (uint64_t *)(o->base + r->offset);
        const struct obj *def = NULL;
        const Sym *ds = NULL;
        switch (type) {
        case R_X86_64_NONE: break;
        case R_X86_64_RELATIVE: *where = o->base + (uint64_t)r->addend; break;
        case R_X86_64_64:
        case R_X86_64_GLOB_DAT:
        case R_X86_64_JUMP_SLOT: {
            uint64_t v = resolve(o, idx, &def, &ds, " (data)\n");
            *where = v + (type == R_X86_64_64 ? (uint64_t)r->addend : 0);
            break;
        }
        case R_X86_64_TPOFF64: {
            uint64_t v = idx ? resolve(o, idx, &def, &ds, " (tls)\n") : 0;
            if (!idx)
                def = o;
            if (!def->tls_memsz)
                fail("TLS relocation against an object without TLS", o->name);
            *where = v + (uint64_t)r->addend - def->tls_offset;
            break;
        }
        case R_X86_64_COPY: {
            /* The program's copy of a library variable: look it up past the program. */
            const Sym *s = &o->symtab[idx];
            const char *name = o->strtab + s->name;
            const Sym *src = lookup(name, 1, &def);
            if (!src)
                fail("undefined symbol (copy)", name);
            memcpy(where, (const void *)(def->base + src->value), s->size < src->size ? s->size : src->size);
            break;
        }
        default: fail("unsupported relocation type", o->name);
        }
    }
    if (!o->jmprel)
        return;
    if (o->pltgot) {
        extern void _dl_runtime_resolve(void);
        o->pltgot[1] = (uint64_t)(uintptr_t)o;
        o->pltgot[2] = (uint64_t)(uintptr_t)_dl_runtime_resolve;
    }
    bool now = bind_now_env || o->bind_now || !o->pltgot;
    for (size_t i = 0; i < o->jmprelsz / sizeof(Rela); i++) {
        const Rela *r = &o->jmprel[i];
        if ((uint32_t)r->info != R_X86_64_JUMP_SLOT)
            fail("unsupported PLT relocation", o->name);
        uint64_t *where = (uint64_t *)(o->base + r->offset);
        if (now) {
            const struct obj *def;
            const Sym *ds;
            *where = resolve(o, (uint32_t)(r->info >> 32), &def, &ds, " (plt, now)\n");
        } else {
            *where += o->base; /* lazy: the slot points back into its PLT stub */
        }
    }
}

/* Called from _dl_runtime_resolve (entry.S) on the first call through a
 * PLT slot: binds it and returns the target. */
uint64_t _dl_fixup(struct obj *o, uint64_t index);
uint64_t _dl_fixup(struct obj *o, uint64_t index)
{
    const Rela *r = &o->jmprel[index];
    const struct obj *def;
    const Sym *ds;
    uint64_t v = resolve(o, (uint32_t)(r->info >> 32), &def, &ds, " (plt, lazy)\n");
    *(uint64_t *)(o->base + r->offset) = v;
    return v;
}

/* ---- start-up ------------------------------------------------------------------- */

uint64_t ld_main(uint64_t *sp);
uint64_t ld_main(uint64_t *sp)
{
    int argc = (int)sp[0];
    char **envp = (char **)(sp + 1 + argc + 1);
    char **e = envp;
    while (*e)
        e++;
    uint64_t phdr = 0, phnum = 0, bias = 0, entry = 0;
    for (uint64_t *a = (uint64_t *)(e + 1); a[0] != AURORA_AT_NULL; a += 2) {
        if (a[0] == AURORA_AT_PHDR) phdr = a[1];
        if (a[0] == AURORA_AT_PHNUM) phnum = a[1];
        if (a[0] == AURORA_AT_BASE) bias = a[1];
        if (a[0] == AURORA_AT_ENTRY) entry = a[1];
    }
    const char *d = env_val(envp, "LD_DEBUG");
    if (d) {
        dbg_libs = seq(d, "libs") || seq(d, "all");
        dbg_bind = seq(d, "bindings") || seq(d, "all");
    }
    const char *now = env_val(envp, "LD_BIND_NOW");
    bind_now_env = now && *now;
    lib_path = env_val(envp, "LD_LIBRARY_PATH");

    /* The program, mapped by the kernel at `bias`. */
    struct obj *p = &objs[nobj++];
    p->name = argc > 0 ? ((char **)(sp + 1))[0] : "program";
    p->base = bias;
    const Phdr *ph = (const Phdr *)phdr;
    for (uint64_t i = 0; i < phnum; i++) {
        if (ph[i].type == PT_DYNAMIC)
            p->dyn = (const Dyn *)(bias + ph[i].vaddr);
        if (ph[i].type == PT_TLS) {
            p->tls_image = bias + ph[i].vaddr;
            p->tls_filesz = ph[i].filesz;
            p->tls_memsz = ph[i].memsz;
            p->tls_align = ph[i].align ? ph[i].align : 1;
        }
    }
    if (!p->dyn)
        fail("program has no dynamic section", p->name);
    parse_dynamic(p);
    if (dbg_libs) {
        out("ld.so: program at ");
        out_hex(bias);
        out("\n");
    }
    /* Dependencies, breadth first. */
    for (int i = 0; i < nobj; i++)
        for (const Dyn *dy = objs[i].dyn; dy->tag != DT_NULL; dy++)
            if (dy->tag == DT_NEEDED && !is_loaded(objs[i].strtab + dy->val))
                load_lib(objs[i].strtab + dy->val);
    /* Static TLS, variant II: the program's block right below the thread
     * pointer (where its local-exec offsets expect it), then each library's. */
    size_t off = 0, tls_align = 16;
    uint32_t ntls = 0;
    for (int i = 0; i < nobj; i++) {
        struct obj *o = &objs[i];
        if (!o->tls_memsz)
            continue;
        if (ntls == AURORA_DL_MAX_TLS)
            fail("too many TLS segments", o->name);
        off = align_up(off + o->tls_memsz, o->tls_align);
        o->tls_offset = off;
        tls_align = o->tls_align > tls_align ? o->tls_align : tls_align;
        ntls++;
    }
    for (int i = nobj - 1; i >= 0; i--)
        relocate(&objs[i]);
    /* Tell the libc (D-1.2-3). */
    const struct obj *def;
    const Sym *s = lookup("__aurora_dl", 0, &def);
    if (s) {
        struct aurora_dl *dl = (struct aurora_dl *)(def->base + s->value);
        memset(dl, 0, sizeof *dl);
        dl->tls_size = off;
        dl->tls_align = tls_align;
        for (int i = 0; i < nobj; i++) {
            const struct obj *o = &objs[i];
            if (o->tls_memsz)
                dl->tls[dl->ntls++] = (struct aurora_dl_tls){ o->tls_image, o->tls_filesz, o->tls_memsz, o->tls_offset };
        }
        for (int i = nobj - 1; i >= 0; i--) { /* dependencies first, the program last */
            const struct obj *o = &objs[i];
            dl->obj[dl->nobj++] = (struct aurora_dl_obj){ o->init[0], o->ninit[0], o->init[1], o->ninit[1],
                                                          o->init[2], o->ninit[2] };
        }
        dl->version = AURORA_DL_VERSION;
    } else if (ntls) {
        fail("TLS without a libc to set it up", p->name);
    }
    return entry;
}
