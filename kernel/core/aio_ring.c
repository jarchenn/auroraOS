/* 2.0d: asynchronous I/O rings, portable part (core/aio_ring.h). Compiled
 * unchanged into the kernel and into the host tests (tests/host/test_aio.c).
 *
 * Memory ordering: the program publishes an SQE by storing sq_tail with
 * release semantics after writing the entry, so the acquire load of sq_tail
 * here makes the entry visible before it is copied; the kernel writes a CQE
 * and then stores cq_tail with release semantics, which the program loads
 * with acquire. sq_head is stored with release after the SQEs were copied,
 * so the program may reuse the slots once it sees the new head; cq_head is
 * loaded with acquire so the program's reads of the CQEs it freed happened
 * first. On x86-64 these are plain moves plus compiler barriers. */
#include "core/aio_ring.h"

static bool pow2(uint32_t v) { return v && !(v & (v - 1)); }

int aio_layout_compute(uint32_t sq, uint32_t cq, struct aio_layout *out)
{
    if (!pow2(sq) || sq > AURORA_AIO_MAX_SQ)
        return AE_INVAL;
    if (cq == 0)
        cq = 2 * sq;
    if (!pow2(cq) || cq < sq || cq > AURORA_AIO_MAX_CQ)
        return AE_INVAL;
    out->sq_entries = sq;
    out->cq_entries = cq;
    out->sqes_off = AIO_HDR_SIZE;
    out->cqes_off = AIO_HDR_SIZE + sq * AIO_SQE_SIZE; /* 64-byte aligned, so 16-byte aligned */
    out->size = ALIGN_UP((uint64_t)out->cqes_off + (uint64_t)cq * AIO_CQE_SIZE, PAGE_SIZE);
    return 0;
}

void aio_core_init(struct aio_core *c, const struct aio_layout *l, aio_at_fn at, void *ctx,
                   struct aurora_aio_cqe *backlog)
{
    __builtin_memset(c, 0, sizeof *c);
    c->at = at;
    c->ctx = ctx;
    c->hdr = at(ctx, 0);
    c->sq_entries = l->sq_entries;
    c->sq_mask = l->sq_entries - 1;
    c->cq_entries = l->cq_entries;
    c->cq_mask = l->cq_entries - 1;
    c->sqes_off = l->sqes_off;
    c->cqes_off = l->cqes_off;
    c->backlog = backlog;
    struct aurora_aio_ring *h = c->hdr;
    h->sq_head = h->sq_tail = h->cq_head = h->cq_tail = 0;
    h->sq_entries = c->sq_entries;
    h->sq_mask = c->sq_mask;
    h->cq_entries = c->cq_entries;
    h->cq_mask = c->cq_mask;
    h->sqes_off = c->sqes_off;
    h->cqes_off = c->cqes_off;
    h->flags = 0;
    h->cq_overflow = 0;
    h->sq_invalid = 0;
}

void aio_core_republish(struct aio_core *c)
{
    struct aurora_aio_ring *h = c->hdr;
    h->sq_entries = c->sq_entries;
    h->sq_mask = c->sq_mask;
    h->cq_entries = c->cq_entries;
    h->cq_mask = c->cq_mask;
    h->sqes_off = c->sqes_off;
    h->cqes_off = c->cqes_off;
    __atomic_store_n(&h->sq_head, c->sq_head, __ATOMIC_RELEASE);
    __atomic_store_n(&h->cq_tail, c->cq_tail, __ATOMIC_RELEASE);
}

int aio_sq_pending(struct aio_core *c, uint32_t *n)
{
    uint32_t tail = __atomic_load_n(&c->hdr->sq_tail, __ATOMIC_ACQUIRE);
    uint32_t avail = tail - c->sq_head; /* free-running: wraps correctly at 2^32 */
    *n = 0;
    if (avail > c->sq_entries)
        return AE_INVAL;
    *n = avail;
    return 0;
}

void aio_sq_take(struct aio_core *c, struct aurora_aio_sqe *out)
{
    const void *src = c->at(c->ctx, (uint64_t)c->sqes_off + (uint64_t)(c->sq_head & c->sq_mask) * AIO_SQE_SIZE);
    /* One copy; only `out` is looked at afterwards, so a program rewriting
     * the slot meanwhile cannot change what was validated. */
    __builtin_memcpy(out, src, sizeof *out);
    compiler_barrier();
    c->sq_head++;
}

void aio_sq_publish(struct aio_core *c) { __atomic_store_n(&c->hdr->sq_head, c->sq_head, __ATOMIC_RELEASE); }

uint32_t aio_sq_space(struct aio_core *c)
{
    uint32_t tail = __atomic_load_n(&c->hdr->sq_tail, __ATOMIC_ACQUIRE);
    uint32_t used = tail - c->sq_head;
    return used >= c->sq_entries ? 0 : c->sq_entries - used;
}

bool aio_can_admit(const struct aio_core *c) { return (uint64_t)c->parked + c->bl_count < c->cq_entries; }

static uint32_t cq_used(struct aio_core *c)
{
    uint32_t head = __atomic_load_n(&c->hdr->cq_head, __ATOMIC_ACQUIRE);
    uint32_t used = c->cq_tail - head;
    c->cq_head_bad = used > c->cq_entries;
    /* A head "ahead" of the tail or too far behind is nonsense: treat the
     * CQ as full, so nothing can be overwritten that is not consumed. */
    return c->cq_head_bad ? c->cq_entries : used;
}

uint32_t aio_cq_count(struct aio_core *c) { return cq_used(c); }

static void cq_write(struct aio_core *c, uint64_t user_data, int32_t res, uint32_t flags)
{
    struct aurora_aio_cqe *e =
        c->at(c->ctx, (uint64_t)c->cqes_off + (uint64_t)(c->cq_tail & c->cq_mask) * AIO_CQE_SIZE);
    e->user_data = user_data;
    e->res = res;
    e->flags = flags;
    c->cq_tail++;
    __atomic_store_n(&c->hdr->cq_tail, c->cq_tail, __ATOMIC_RELEASE);
}

static void set_overflow_flag(struct aio_core *c, bool on)
{
    if (on)
        __atomic_or_fetch(&c->hdr->flags, AURORA_AIO_RING_CQ_OVERFLOW, __ATOMIC_RELEASE);
    else
        __atomic_and_fetch(&c->hdr->flags, ~AURORA_AIO_RING_CQ_OVERFLOW, __ATOMIC_RELEASE);
}

bool aio_cq_post(struct aio_core *c, uint64_t user_data, int32_t res, uint32_t flags)
{
    if (c->bl_count == 0 && cq_used(c) < c->cq_entries) {
        cq_write(c, user_data, res, flags);
        return true;
    }
    if (c->bl_count >= c->cq_entries) {
        c->lost++;
        return false;
    }
    struct aurora_aio_cqe *b = &c->backlog[(c->bl_head + c->bl_count) % c->cq_entries];
    b->user_data = user_data;
    b->res = res;
    b->flags = flags;
    c->bl_count++;
    c->overflowed++;
    c->hdr->cq_overflow = (uint32_t)c->overflowed;
    set_overflow_flag(c, true);
    return true;
}

uint32_t aio_cq_flush(struct aio_core *c)
{
    uint32_t moved = 0;
    while (c->bl_count && cq_used(c) < c->cq_entries) {
        const struct aurora_aio_cqe *b = &c->backlog[c->bl_head];
        cq_write(c, b->user_data, b->res, b->flags);
        c->bl_head = (c->bl_head + 1) % c->cq_entries;
        c->bl_count--;
        moved++;
    }
    if (c->bl_count == 0 && (c->hdr->flags & AURORA_AIO_RING_CQ_OVERFLOW))
        set_overflow_flag(c, false);
    return moved;
}

int aio_sqe_check(const struct aurora_aio_sqe *s)
{
    if (s->opcode >= AURORA_AIO_OP_COUNT)
        return AE_INVAL;
    if (s->flags & ~AURORA_AIO_SQE_NOWAIT)
        return AE_INVAL;
    if (s->reserved0 || s->reserved[0] || s->reserved[1] || s->reserved[2])
        return AE_INVAL;
    return 0;
}
