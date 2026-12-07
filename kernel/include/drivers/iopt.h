#ifndef AURORA_IOPT_H
#define AURORA_IOPT_H
#include "types.h"

/* 2.0a: portable builder for Intel VT-d second-level I/O page tables
 * (host-tested). 4 KiB pages only, 3-level (39-bit) or 4-level (48-bit)
 * walks. A leaf entry holds Read (bit 0), Write (bit 1), optionally Snoop
 * (bit 11) and the page address; a non-leaf entry holds R|W and the next
 * table. Tables come from the caller's allocator and are reached through
 * its phys-to-virtual callback; `flush` is called on every changed entry
 * when the IOMMU's page walks do not snoop the CPU caches (ECAP.C = 0). */

#define IOPT_READ 1u  /* the device may read the page */
#define IOPT_WRITE 2u /* the device may write the page */
#define IOPT_SNOOP 4u /* snoop behaviour bit (only if ECAP.SC) */

enum { IOPT_OK = 0, IOPT_EINVAL = -1, IOPT_ENOMEM = -2, IOPT_EEXIST = -3, IOPT_ENOENT = -4 };

struct iopt {
    uint64_t root;  /* physical address of the top table */
    int levels;     /* 3 or 4 */
    void *(*p2v)(void *ctx, uint64_t pa);
    uint64_t (*alloc_table)(void *ctx); /* zeroed 4 KiB page, 0 on failure */
    void (*free_table)(void *ctx, uint64_t pa);
    void (*flush)(void *ctx, volatile void *p, size_t len); /* may be NULL */
    void *ctx;
    uint64_t tables;  /* page-table pages in use, root included */
    uint64_t mapped;  /* leaf entries present */
};

int iopt_init(struct iopt *t, int levels);
/* Maps `pages` pages of [iova, ...) to [pa, ...). All or nothing: if a page
 * is already mapped (IOPT_EEXIST) or a table cannot be allocated
 * (IOPT_ENOMEM), the pages mapped by this call are removed again. */
int iopt_map(struct iopt *t, uint64_t iova, uint64_t pa, uint64_t pages, unsigned prot);
/* Clears the leaves of [iova, iova + pages * 4 KiB). Returns the number of
 * pages that were mapped; empty tables are kept until iopt_destroy. */
uint64_t iopt_unmap(struct iopt *t, uint64_t iova, uint64_t pages);
/* Physical address mapped at iova (with *prot), or IOPT_NONE. */
#define IOPT_NONE (~0ull)
uint64_t iopt_lookup(const struct iopt *t, uint64_t iova, unsigned *prot);
/* Frees every table (the leaves' pages belong to the caller). */
void iopt_destroy(struct iopt *t);

#endif
