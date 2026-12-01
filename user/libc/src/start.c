/* Process start-up: arguments, environment, auxiliary vector, TLS for the
 * main thread, constructors, main(), exit(). */
#include "sys.h"
#include "dl.h"
#include <stdlib.h>
#include <string.h>

uintptr_t __tls_image;
size_t __tls_filesz, __tls_memsz, __tls_align = 16;
/* The segment's own p_align: the linker computes TP offsets with
 * round_up(memsz, p_align), so the block must use the same rounding. */
static size_t tls_palign = 1;
unsigned long __aurora_auxv[32];
char *__aurora_argv0;

int main(int argc, char **argv, char **envp);
extern void __libc_init_array(void);
extern void __libc_fini_array(void);

#define PT_TLS_ 7

struct phdr64 {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
};

static size_t round_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

/* 1.2: the TLS blocks below the thread pointer. A static program has one
 * (its PT_TLS); a dynamic one gets the layout from ld.so (dl.h). */
struct aurora_dl __aurora_dl;
static struct aurora_dl_tls tls_one;
static const struct aurora_dl_tls *tls_mods;
static size_t tls_n, tls_block;

static size_t tp_align(void) { return __tls_align < 64 ? 64 : __tls_align; }

size_t __tls_area_size(void)
{
    return tp_align() + tls_block + sizeof(struct aurora_tcb) + 64;
}

/* Variant II: [ ... TLS blocks ][ TCB ]; tp = &TCB, aligned to every
 * block's alignment. */
struct aurora_tcb *__tls_init_area(void *mem)
{
    uintptr_t tp = round_up((uintptr_t)mem + tls_block, tp_align());
    memset((void *)(tp - tls_block), 0, tls_block);
    for (size_t i = 0; i < tls_n; i++)
        if (tls_mods[i].filesz)
            memcpy((void *)(tp - tls_mods[i].offset), (const void *)tls_mods[i].image, tls_mods[i].filesz);
    struct aurora_tcb *tcb = (struct aurora_tcb *)tp;
    memset(tcb, 0, sizeof *tcb);
    tcb->self = tcb;
    tcb->canary = 0x5a17c0de5a17c0deull;
    return tcb;
}

/* 1.2: constructors and destructors of every object of a dynamic program,
 * in the order ld.so gave (dependencies first). */
static void dl_fini(void)
{
    for (size_t i = __aurora_dl.nobj; i-- > 0;)
        for (size_t k = __aurora_dl.obj[i].nfini; k-- > 0;)
            __aurora_dl.obj[i].fini[k]();
}

static void dl_init(void)
{
    atexit(dl_fini);
    for (size_t i = 0; i < __aurora_dl.nobj; i++) {
        const struct aurora_dl_obj *o = &__aurora_dl.obj[i];
        for (size_t k = 0; k < o->npreinit; k++)
            o->preinit[k]();
        for (size_t k = 0; k < o->ninit; k++)
            o->init[k]();
    }
}

static _Alignas(64) uint8_t main_tls[16384];

void __aurora_start(uint64_t *sp);
void __aurora_start(uint64_t *sp)
{
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    char **envp = argv + argc + 1;
    environ = envp;
    __aurora_argv0 = argc > 0 ? argv[0] : NULL; /* 1.1: dladdr() reports the program path */
    char **e = envp;
    while (*e)
        e++;
    unsigned long *aux = (unsigned long *)(e + 1);
    for (; aux[0] != AURORA_AT_NULL; aux += 2)
        if (aux[0] < 32)
            __aurora_auxv[aux[0]] = aux[1];
    const struct phdr64 *ph = (const struct phdr64 *)__aurora_auxv[AURORA_AT_PHDR];
    size_t phnum = __aurora_auxv[AURORA_AT_PHNUM];
    for (size_t i = 0; ph && i < phnum && !__aurora_dl.version; i++) {
        if (ph[i].type == PT_TLS_) {
            /* 0.9b: program headers hold link-time addresses; a PIE's load
             * bias comes in AT_BASE (0 for fixed-address images). */
            __tls_image = ph[i].vaddr + __aurora_auxv[AURORA_AT_BASE];
            __tls_filesz = ph[i].filesz;
            __tls_memsz = ph[i].memsz;
            __tls_align = ph[i].align > 16 ? ph[i].align : 16;
            tls_palign = ph[i].align ? ph[i].align : 1;
        }
    }
    if (__aurora_dl.version) {
        tls_mods = __aurora_dl.tls;
        tls_n = __aurora_dl.ntls;
        tls_block = __aurora_dl.tls_size;
        __tls_align = __aurora_dl.tls_align;
    } else if (__tls_memsz) {
        /* 0.8 fix: the block is rounded to the segment's own p_align, as
         * the linker's TP offsets are (rounding an 8-aligned segment to 16
         * shifted every TLS variable by 8 bytes for some programs). */
        tls_one = (struct aurora_dl_tls){ __tls_image, __tls_filesz, __tls_memsz, round_up(__tls_memsz, tls_palign) };
        tls_mods = &tls_one;
        tls_n = 1;
        tls_block = tls_one.offset;
    }
    void *area = main_tls;
    if (__tls_area_size() > sizeof main_tls) {
        /* Large TLS segment: take it from the break (malloc needs TLS). */
        long cur = __sys1(SYS_BRK, 0);
        long want = cur + (long)__tls_area_size();
        if (__sys1(SYS_BRK, want) != want)
            __sys1(SYS_EXIT, 127);
        area = (void *)cur;
    }
    struct aurora_tcb *tcb = __tls_init_area(area);
    __sys1(SYS_SET_FSBASE, tcb);
    __pthread_init_main(tcb);
    if (__aurora_dl.version) {
        dl_init();
    } else {
        atexit(__libc_fini_array);
        __libc_init_array();
    }
    exit(main(argc, argv, envp));
}
