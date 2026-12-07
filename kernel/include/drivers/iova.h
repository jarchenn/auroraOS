#ifndef AURORA_IOVA_H
#define AURORA_IOVA_H
#include "types.h"

/* 2.0a: portable I/O virtual address allocator (host-tested). One per DMA
 * domain. A sorted table of free extents, first fit, merged on free; every
 * allocation can be followed by unmapped guard pages so a device that runs
 * past the end of its buffer faults instead of reaching the next buffer.
 * All sizes and addresses are multiples of 4 KiB. */

#define IOVA_MAX_EXTENTS 128
#define IOVA_PAGE 4096ull

struct iova_extent {
    uint64_t start, end; /* [start, end) */
};

struct iova_space {
    uint64_t base, limit; /* the window: [base, limit) */
    int n;
    struct iova_extent free[IOVA_MAX_EXTENTS];
    uint64_t used_bytes;  /* allocated, guard pages included */
    uint64_t failures;
};

enum { IOVA_OK = 0, IOVA_EINVAL = -1, IOVA_ENOSPC = -2, IOVA_EOVERLAP = -3, IOVA_EFULL = -4 };

/* base and limit page aligned, base < limit; 0 is never handed out. */
int iova_init(struct iova_space *s, uint64_t base, uint64_t limit);
/* Allocates bytes + guard (both rounded up to pages), aligned to `align`
 * (a power of two >= 4 KiB, or 0 for 4 KiB). Returns the start or 0. */
uint64_t iova_alloc(struct iova_space *s, uint64_t bytes, uint64_t guard, uint64_t align);
/* Returns [start, start + bytes) to the free table. Refuses ranges outside
 * the window or overlapping free space (a double free). */
int iova_free(struct iova_space *s, uint64_t start, uint64_t bytes);
/* Removes [start, start + bytes) from the free table if all of it is free
 * (fixed reservations, e.g. identity-mapped RMRR regions). */
int iova_reserve(struct iova_space *s, uint64_t start, uint64_t bytes);
uint64_t iova_free_bytes(const struct iova_space *s);

#endif
