#ifndef AURORA_UVM_H
#define AURORA_UVM_H
#include "types.h"

/* User address spaces (0.6): a page table plus a sorted list of regions
 * (VMAs). Pages appear on first touch (demand-zero) inside a region; fork
 * shares every page copy-on-write: both PTEs become read-only and the first
 * write to a page still owned by both copies it (pmm share counts).
 *
 * Locking: callers hold the BKL (system calls and user page faults take it).
 * Functions that change existing translations issue TLB shootdowns for the
 * address space themselves and free pages only afterwards. */

/* 1.1: the region list grows on demand (toolchains map many files and
 * thread stacks); 64 fixed slots until 1.0. */
#define UVM_MAX_VMAS 8192

enum vma_prot { VMA_R = 1, VMA_W = 2, VMA_X = 4 };
enum vma_kind { VMA_ANON = 0, VMA_IMAGE = 1, VMA_STACK = 2, VMA_HEAP = 3, VMA_SHARED = 4 };

/* Shared-memory object (0.7): pages allocated up front, each owned once by
 * the object and once more by every PTE that maps it. Mappings never copy
 * on write: fork keeps sharing them. */
struct shm_obj {
    int refs;            /* descriptors + regions */
    uint64_t npages;
    phys_addr_t *pages;
    bool nofork;         /* 2.0d: ring memory: fork leaves its regions out of the child */
    bool devmem;         /* 2.0c: pages are device memory (a BAR): never freed, mapped uncached */
    /* 2.0b: device memory and DMA buffers (core/hdev.c) */
    uint32_t hflags;     /* AURORA_HINFO_* */
    uint64_t dma_addr;   /* AURORA_HINFO_DMA: device address of byte 0 */
    void (*release)(struct shm_obj *o); /* called before the pages are freed */
    void *priv;
};

struct vma {
    uint64_t start, end; /* page aligned, end exclusive */
    uint8_t prot;
    uint8_t kind;
    struct shm_obj *shm; /* VMA_SHARED: the object, one reference per region */
    uint64_t pgoff;      /* VMA_SHARED: object page mapped at `start` */
    uint8_t deny;        /* 2.0b: VMA_* bits mprotect may never add (the handle lacked the right) */
};

struct mm {
    uint64_t *pml4;
    phys_addr_t pml4_phys;
    struct vma *vma; /* kmalloc'd, vcap entries */
    int nvma, vcap;
    uint64_t brk_base, brk; /* heap: [brk_base, ALIGN_UP(brk)) */
    uint64_t faults, cow_copies;
    /* 0.9 */
    uint64_t page_limit;       /* RLIMIT_AS in pages, 0 = none */
    uint64_t charged, recheck_at;
    uint64_t mmap_base;        /* randomized mmap search base (ASLR) */
};

/* mm_fault results besides 0 (retry) and -1 (bad access). */
#define MM_FAULT_NOMEM (-2) /* no physical page: the OOM killer runs */
#define MM_FAULT_LIMIT (-3) /* the process is at its memory limit */

int mm_create(struct mm *m);  /* empty space; 0 or AE_NOMEM */
void mm_destroy(struct mm *m); /* must not be the loaded CR3 */
/* Fork: dst gets every region and shares every page copy-on-write. */
int mm_clone(struct mm *dst, struct mm *src);

/* Adds a region over [start, start+len) (page aligned), replacing whatever
 * was mapped there. */
int mm_map(struct mm *m, uint64_t start, uint64_t len, uint8_t prot, uint8_t kind);
int mm_unmap(struct mm *m, uint64_t start, uint64_t len);
int mm_protect(struct mm *m, uint64_t start, uint64_t len, uint8_t prot);
/* Lowest free gap of len bytes at or above `hint`, or 0. */
uint64_t mm_find_gap(struct mm *m, uint64_t hint, uint64_t len);
struct vma *mm_find(struct mm *m, uint64_t addr);

/* Resolves a user fault (demand-zero or copy-on-write). Returns 0 if the
 * access may now be retried, -1 if it is a real fault. */
int mm_fault(struct mm *m, uint64_t addr, bool write, bool exec);
/* Makes [addr, addr+len) present (and private + writable if `write`) for a
 * kernel access on behalf of the process; false on any bad page. */
bool mm_prepare(struct mm *m, uint64_t addr, uint64_t len, bool write);
/* Kernel pointer to the byte at user address va (page present), or NULL. */
void *mm_kptr(struct mm *m, uint64_t va, bool write);

/* Loader: kernel pointer to va inside a region of a space that is being
 * built (not shared, maybe not loaded), allocating the page regardless of
 * the region's protection. */
void *mm_populate(struct mm *m, uint64_t va);
/* 1.1 loader: maps the existing physical page `pa` at va inside a region,
 * read-only, as one more owner of the page (pmm_page_share); it is
 * released like any other page. For read-only segments of /work files. */
bool mm_share_page(struct mm *m, uint64_t va, phys_addr_t pa);

#define SHM_MAX (64ull << 20)
struct shm_obj *shm_create(uint64_t bytes); /* zeroed; NULL on OOM or > SHM_MAX */
void shm_ref(struct shm_obj *o);
void shm_put(struct shm_obj *o);
/* Kernel pointer to byte `off` of the object (direct map), or NULL. */
void *shm_kptr(struct shm_obj *o, uint64_t off);
/* Maps pages [pgoff, pgoff + len/PAGE) of `o` at start (replacing what was
 * there); the region takes a reference. */
int mm_map_shared(struct mm *m, uint64_t start, uint64_t len, uint8_t prot, struct shm_obj *o, uint64_t pgoff);
/* 2.0b: the region at start may never get the VMA_* bits in deny. */
void mm_deny_prot(struct mm *m, uint64_t start, uint8_t deny);

/* brk: returns the new break (the old one on failure). */
uint64_t mm_brk(struct mm *m, uint64_t want);
uint64_t mm_resident_pages(struct mm *m);

#endif
