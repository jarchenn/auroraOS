#ifndef AURORA_AIO_RING_H
#define AURORA_AIO_RING_H
/* 2.0d: the portable half of the asynchronous I/O rings (core/aio.c is the
 * kernel half). No hardware access, no allocation, no locking: everything
 * here works on a region reached through an accessor, so the same code
 * runs against the kernel's shared pages and against a host-test buffer.
 *
 * Trust model: the region is shared with user space, which may write any
 * byte at any time. The core keeps its own copy of every index it owns
 * (sq_head, cq_tail) and of the sizes; it reads the program-owned indexes
 * (sq_tail, cq_head) once per use with acquire ordering and checks them
 * against its own; it copies an SQE out of the region before anything
 * looks at it. Nothing the program writes can make it index outside the
 * arrays or lose a completion. */
#include "types.h"
#include "abi/aurora_abi.h"

#define AIO_SQE_SIZE 64u
#define AIO_CQE_SIZE 16u
#define AIO_HDR_SIZE 4096u

_Static_assert(sizeof(struct aurora_aio_sqe) == AIO_SQE_SIZE, "SQE is 64 bytes");
_Static_assert(sizeof(struct aurora_aio_cqe) == AIO_CQE_SIZE, "CQE is 16 bytes");
_Static_assert(sizeof(struct aurora_aio_ring) <= AIO_HDR_SIZE, "ring header fits its page");

/* Kernel pointer to byte `off` of the region; entries never straddle a
 * page because both entry sizes divide the page size and the arrays are
 * entry-aligned. */
typedef void *(*aio_at_fn)(void *ctx, uint64_t off);

struct aio_layout {
    uint32_t sq_entries, cq_entries;
    uint32_t sqes_off, cqes_off;
    uint64_t size; /* bytes, page multiple */
};

/* Validates the requested sizes (cq 0 = 2 * sq) and computes the layout.
 * Returns 0 or AE_INVAL. */
int aio_layout_compute(uint32_t sq_entries, uint32_t cq_entries, struct aio_layout *out);

struct aio_core {
    aio_at_fn at;
    void *ctx;
    struct aurora_aio_ring *hdr;
    uint32_t sq_entries, sq_mask, cq_entries, cq_mask;
    uint32_t sqes_off, cqes_off;
    uint32_t sq_head; /* kernel copy: next SQE to consume */
    uint32_t cq_tail; /* kernel copy: next CQE slot */
    /* Ordered backlog of CQEs that found the CQ full (capacity cq_entries). */
    struct aurora_aio_cqe *backlog;
    uint32_t bl_head, bl_count;
    /* Operations parked by the kernel half (it keeps this up to date). */
    uint32_t parked;
    uint64_t overflowed; /* CQEs that went through the backlog */
    uint64_t invalid;    /* malformed SQEs */
    uint64_t lost;       /* CQEs that found no room even in the backlog: must stay 0 */
    bool cq_head_bad;    /* the last cq_head read was more than cq_entries behind */
};

/* Writes the header's informational fields and zeroes the indexes. */
void aio_core_init(struct aio_core *c, const struct aio_layout *l, aio_at_fn at, void *ctx,
                   struct aurora_aio_cqe *backlog);
/* Rewrites every kernel-owned header field (sq_head, cq_tail, sizes, masks,
 * offsets) from the kernel's copies, repairing whatever the program wrote
 * there. Done on every SYS_AIO_ENTER. */
void aio_core_republish(struct aio_core *c);

/* Number of published, unconsumed SQEs; AE_INVAL if sq_tail is more than
 * sq_entries ahead of the kernel's sq_head (a corrupt or malicious tail). */
int aio_sq_pending(struct aio_core *c, uint32_t *n);
/* Copies the next SQE out of the region and advances the kernel's head
 * (published by aio_sq_publish). Only after aio_sq_pending said there is
 * one. */
void aio_sq_take(struct aio_core *c, struct aurora_aio_sqe *out);
void aio_sq_publish(struct aio_core *c);
/* Free SQ slots as the program sees them (for POLLOUT), clamped. */
uint32_t aio_sq_space(struct aio_core *c);

/* A new operation may be admitted: parked + backlog < cq_entries. Keeping
 * to this bound is what makes aio_cq_post unable to fail. */
bool aio_can_admit(const struct aio_core *c);

/* CQEs the program has not consumed yet, clamped to [0, cq_entries]. */
uint32_t aio_cq_count(struct aio_core *c);
/* Posts a completion: into the CQ if it has room and the backlog is empty
 * (order is kept), else into the backlog. Returns false only if the
 * backlog is full too, which the admission bound rules out (counted in
 * `lost`). */
bool aio_cq_post(struct aio_core *c, uint64_t user_data, int32_t res, uint32_t flags);
/* Moves backlog entries into the CQ while it has room; returns how many. */
uint32_t aio_cq_flush(struct aio_core *c);

/* Generic SQE checks: known opcode, known flags, reserved fields zero.
 * Returns 0 or AE_INVAL. Operation-specific checks are the kernel half's. */
int aio_sqe_check(const struct aurora_aio_sqe *s);

#endif
