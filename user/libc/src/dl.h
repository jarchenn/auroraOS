/* 1.2 (D-1.2-3): what the dynamic linker (user/ld/ld.c) tells the shared
 * libc before the program's _start runs. ld.so fills the libc's
 * `__aurora_dl` object; in a static program it stays zero and start.c
 * reads the program headers as before. This is an interface between two
 * separately updated files (/system/lib/ld.so and /system/lib/libc.so):
 * fields are only ever added at the end, under a new version number. */
#ifndef AURORA_LIBC_DL_H
#define AURORA_LIBC_DL_H
#include <stddef.h>
#include <stdint.h>

#define AURORA_DL_VERSION 1
#define AURORA_DL_MAX_TLS 16
#define AURORA_DL_MAX_OBJ 32

/* One object's TLS block: it starts `offset` bytes below the thread
 * pointer (x86-64 variant II); filesz bytes come from `image`, the rest of
 * memsz is zero. */
struct aurora_dl_tls {
    uintptr_t image;
    size_t filesz, memsz, offset;
};

struct aurora_dl_obj {
    void (**preinit)(void);
    size_t npreinit;
    void (**init)(void);
    size_t ninit;
    void (**fini)(void);
    size_t nfini;
};

struct aurora_dl {
    uint32_t version; /* AURORA_DL_VERSION when filled */
    uint32_t ntls, nobj, reserved;
    size_t tls_size;  /* bytes below the thread pointer, all blocks */
    size_t tls_align; /* the thread pointer's alignment */
    struct aurora_dl_tls tls[AURORA_DL_MAX_TLS];
    struct aurora_dl_obj obj[AURORA_DL_MAX_OBJ]; /* dependencies first, the program last */
};

extern struct aurora_dl __aurora_dl;

#endif
