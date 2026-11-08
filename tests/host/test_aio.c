/* 2.0d asynchronous I/O rings: the portable ring core (kernel/core/aio_ring.c)
 * together with the user library (user/libc/include/aurora_aio.h), which is
 * compiled here against a simulated kernel. Covers: layout limits, SQ/CQ
 * index handling across 2^32 wraparound, a corrupt or malicious sq_tail and
 * cq_head, CQ overflow into the ordered backlog and back, the admission bound
 * that keeps the backlog from ever losing a completion (randomized), SQE
 * validation, the library's full/empty edge cases, and a two-thread run of
 * the publish/consume protocol (memory ordering) with a checker. */
#include <pthread.h>
#include <stdlib.h>
#include "harness.h"
#undef SYS_OPEN /* mingw <stdio.h> defines it; the ABI enum has its own */
#include "core/aio_ring.h"

const char *t_suite = "aio";

static int64_t sim_syscall(int64_t n, int64_t a, int64_t b, int64_t c, int64_t d, int64_t e);
#define AURORA_AIO_SYSCALL(n, a, b, c, d, e) \
    sim_syscall((n), (int64_t)(a), (int64_t)(b), (int64_t)(c), (int64_t)(d), (int64_t)(e))
#include "../../user/libc/include/aurora_aio.h"

/* ---- a host "region" ---------------------------------------------------------- */

struct region {
    uint8_t *mem;
    uint64_t size;
};

static void *reg_at(void *ctx, uint64_t off)
{
    struct region *r = ctx;
    if (off >= r->size) {
        fprintf(stderr, "region access out of bounds: %llu\n", (unsigned long long)off);
        abort();
    }
    return r->mem + off;
}

struct sim {
    struct region reg;
    struct aio_layout l;
    struct aio_core core;
    struct aurora_aio_cqe *backlog;
    struct aurora_aio_params params;
    /* parked "operations" (READ on fd -7) */
    uint64_t parked_ud[8192];
    uint32_t nparked;
};
static struct sim *g_sim;

static int sim_create(struct sim *s, uint32_t sq, uint32_t cq)
{
    memset(s, 0, sizeof *s);
    int r = aio_layout_compute(sq, cq, &s->l);
    if (r)
        return r;
    s->reg.size = s->l.size;
    s->reg.mem = malloc((size_t)s->l.size);
    memset(s->reg.mem, 0xA5, (size_t)s->l.size); /* garbage: init must set what matters */
    s->backlog = calloc(s->l.cq_entries, sizeof *s->backlog);
    aio_core_init(&s->core, &s->l, reg_at, &s->reg, s->backlog);
    s->params.sq_entries = s->l.sq_entries;
    s->params.cq_entries = s->l.cq_entries;
    s->params.ring_addr = (uint64_t)(uintptr_t)s->reg.mem;
    s->params.ring_size = s->l.size;
    s->params.sqes_off = s->l.sqes_off;
    s->params.cqes_off = s->l.cqes_off;
    return 0;
}

static void sim_free(struct sim *s)
{
    free(s->reg.mem);
    free(s->backlog);
}

/* Moves both sides' free-running indexes to `base` (wraparound tests). */
static void sim_rebase(struct sim *s, struct aring *r, uint32_t base)
{
    s->core.sq_head = s->core.cq_tail = base;
    s->core.hdr->sq_head = s->core.hdr->sq_tail = base;
    s->core.hdr->cq_head = s->core.hdr->cq_tail = base;
    if (r)
        r->sqe_tail = base;
}

/* The simulated SYS_AIO_ENTER: NOP completes with res = 1000 + len, READ on
 * fd -7 parks, CANCEL completes a parked one with -ECANCELED. */
static long sim_enter(struct sim *s, uint32_t to_submit)
{
    aio_cq_flush(&s->core);
    uint32_t n;
    if (aio_sq_pending(&s->core, &n))
        return -AURORA_EINVAL;
    if (n > to_submit)
        n = to_submit;
    uint32_t done = 0;
    while (done < n && aio_can_admit(&s->core)) {
        struct aurora_aio_sqe e;
        aio_sq_take(&s->core, &e);
        done++;
        if (aio_sqe_check(&e)) {
            aio_cq_post(&s->core, e.user_data, -AURORA_EINVAL, 0);
        } else if (e.opcode == AURORA_AIO_OP_READ && e.fd == -7) {
            s->parked_ud[s->nparked++] = e.user_data;
            s->core.parked++;
        } else if (e.opcode == AURORA_AIO_OP_CANCEL) {
            int found = -1;
            for (uint32_t i = 0; i < s->nparked; i++)
                if (s->parked_ud[i] == e.addr) {
                    found = (int)i;
                    break;
                }
            if (found < 0) {
                aio_cq_post(&s->core, e.user_data, -2, 0);
            } else {
                aio_cq_post(&s->core, s->parked_ud[found], -AURORA_ECANCELED, 0);
                s->parked_ud[found] = s->parked_ud[--s->nparked];
                s->core.parked--;
                aio_cq_post(&s->core, e.user_data, 0, 0);
            }
        } else {
            aio_cq_post(&s->core, e.user_data, 1000 + (int32_t)e.len, 0);
        }
    }
    aio_sq_publish(&s->core);
    if (n && !done)
        return -16; /* EBUSY */
    return done;
}

static int64_t sim_syscall(int64_t n, int64_t a, int64_t b, int64_t c, int64_t d, int64_t e)
{
    (void)c;
    (void)d;
    (void)e;
    switch (n) {
    case SYS_AIO_SETUP: {
        struct aurora_aio_params *p = (struct aurora_aio_params *)(uintptr_t)a;
        *p = g_sim->params;
        return 5;
    }
    case SYS_AIO_ENTER: return sim_enter(g_sim, (uint32_t)b);
    default: return -AURORA_ENOSYS;
    }
}

static void lib_open(struct sim *s, struct aring *r)
{
    g_sim = s;
    struct aurora_aio_params p;
    memset(&p, 0, sizeof p);
    long fd = aring_sys_setup(&p);
    aring_attach(r, (int)fd, &p);
}

/* ---- tests -------------------------------------------------------------------- */

TEST(layout_limits)
{
    struct aio_layout l;
    CHECK_EQ(aio_layout_compute(0, 0, &l), AE_INVAL);
    CHECK_EQ(aio_layout_compute(3, 0, &l), AE_INVAL);
    CHECK_EQ(aio_layout_compute(2048, 0, &l), AE_INVAL);         /* > MAX_SQ */
    CHECK_EQ(aio_layout_compute(64, 32, &l), AE_INVAL);          /* cq < sq */
    CHECK_EQ(aio_layout_compute(64, 96, &l), AE_INVAL);          /* not a power of two */
    CHECK_EQ(aio_layout_compute(64, 8192, &l), AE_INVAL);        /* > MAX_CQ */
    CHECK_EQ(aio_layout_compute(1024, 0, &l), 0);
    CHECK_EQ(l.cq_entries, 2048);
    CHECK_EQ(aio_layout_compute(1, 0, &l), 0);
    CHECK_EQ(l.sq_entries, 1);
    CHECK_EQ(l.cq_entries, 2);
    CHECK_EQ(aio_layout_compute(64, 0, &l), 0);
    CHECK_EQ(l.cq_entries, 128);
    CHECK_EQ(l.sqes_off, 4096);
    CHECK_EQ(l.cqes_off, 4096 + 64 * 64);
    CHECK_EQ(l.size % 4096, 0);
    CHECK(l.size >= (uint64_t)l.cqes_off + 128 * 16);
    CHECK_EQ(aio_layout_compute(AURORA_AIO_MAX_SQ, AURORA_AIO_MAX_CQ, &l), 0);
    CHECK_EQ(l.size, 4096 + 1024 * 64 + 4096 * 16);
}

TEST(init_writes_header)
{
    struct sim s;
    CHECK_EQ(sim_create(&s, 16, 0), 0);
    struct aurora_aio_ring *h = s.core.hdr;
    CHECK_EQ(h->sq_head, 0);
    CHECK_EQ(h->sq_tail, 0);
    CHECK_EQ(h->cq_head, 0);
    CHECK_EQ(h->cq_tail, 0);
    CHECK_EQ(h->sq_entries, 16);
    CHECK_EQ(h->sq_mask, 15);
    CHECK_EQ(h->cq_entries, 32);
    CHECK_EQ(h->cq_mask, 31);
    CHECK_EQ(h->sqes_off, 4096);
    CHECK_EQ(h->flags, 0);
    sim_free(&s);
}

TEST(sqe_round_trip_and_wraparound)
{
    static const uint32_t bases[] = { 0, 0xFFFFFFF0u, 0x7FFFFFFAu };
    for (unsigned b = 0; b < 3; b++) {
        struct sim s;
        struct aring r;
        sim_create(&s, 8, 0);
        lib_open(&s, &r);
        sim_rebase(&s, &r, bases[b]);
        uint64_t next = 0, seen = 0;
        for (int round = 0; round < 50; round++) {
            int k = 0;
            struct aurora_aio_sqe *e;
            while ((e = aring_get_sqe(&r)) != NULL) {
                aring_prep_nop(e);
                e->len = (uint32_t)(next & 0xff);
                aring_sqe_set_data(e, next++);
                k++;
            }
            CHECK_EQ(k, 8); /* exactly sq_entries before the SQ is full */
            CHECK_EQ(aring_sq_space_left(&r), 0);
            CHECK_EQ(aring_submit(&r), 8);
            CHECK_EQ(aring_sq_space_left(&r), 8);
            struct aurora_aio_cqe *c;
            while (aring_peek_cqe(&r, &c) == 0) {
                CHECK_EQ(c->user_data, seen);
                CHECK_EQ(c->res, 1000 + (int)(seen & 0xff));
                seen++;
                aring_cqe_seen(&r, c);
            }
        }
        CHECK_EQ(seen, 400);
        CHECK_EQ(s.core.lost, 0);
        sim_free(&s);
    }
}

TEST(corrupt_sq_tail_rejected)
{
    struct sim s;
    sim_create(&s, 16, 0);
    uint32_t n = 99;
    s.core.hdr->sq_tail = 17; /* one more than fits */
    CHECK_EQ(aio_sq_pending(&s.core, &n), AE_INVAL);
    CHECK_EQ(n, 0);
    s.core.hdr->sq_tail = 0xFFFFFFFFu; /* "behind" the head = 4 billion ahead */
    CHECK_EQ(aio_sq_pending(&s.core, &n), AE_INVAL);
    s.core.hdr->sq_tail = 16;
    CHECK_EQ(aio_sq_pending(&s.core, &n), 0);
    CHECK_EQ(n, 16);
    /* Garbage in kernel-owned header fields is never read back. */
    s.core.hdr->sq_head = 12345;
    s.core.hdr->sq_mask = 0xFFFFFFFF;
    s.core.hdr->cq_mask = 0xFFFFFFFF;
    struct aurora_aio_sqe e;
    for (int i = 0; i < 16; i++)
        aio_sq_take(&s.core, &e); /* reg_at aborts on any out-of-bounds slot */
    aio_sq_publish(&s.core);
    CHECK_EQ(s.core.hdr->sq_head, 16);
    for (int i = 0; i < 64; i++)
        aio_cq_post(&s.core, (uint64_t)i, 0, 0);
    CHECK_EQ(s.core.cq_tail, 32);
    CHECK_EQ(s.core.bl_count, 32);
    /* Republishing repairs every kernel-owned field. */
    s.core.hdr->sq_head = 777;
    s.core.hdr->cq_tail = 888;
    s.core.hdr->cq_entries = 5;
    aio_core_republish(&s.core);
    CHECK_EQ(s.core.hdr->sq_head, 16);
    CHECK_EQ(s.core.hdr->cq_tail, 32);
    CHECK_EQ(s.core.hdr->sq_mask, 15);
    CHECK_EQ(s.core.hdr->cq_mask, 31);
    CHECK_EQ(s.core.hdr->cq_entries, 32);
    sim_free(&s);
}

TEST(sqe_snapshot_is_taken_once)
{
    struct sim s;
    sim_create(&s, 4, 0);
    struct aurora_aio_sqe *slot = reg_at(&s.reg, s.l.sqes_off);
    memset(slot, 0, sizeof *slot);
    slot->opcode = AURORA_AIO_OP_NOP;
    slot->user_data = 7;
    s.core.hdr->sq_tail = 1;
    uint32_t n;
    CHECK_EQ(aio_sq_pending(&s.core, &n), 0);
    struct aurora_aio_sqe copy;
    aio_sq_take(&s.core, &copy);
    slot->opcode = 0xEE; /* the program rewrites the slot afterwards */
    slot->user_data = 8;
    CHECK_EQ(copy.opcode, AURORA_AIO_OP_NOP);
    CHECK_EQ(copy.user_data, 7);
    CHECK_EQ(aio_sqe_check(&copy), 0);
    sim_free(&s);
}

TEST(sqe_validation)
{
    struct aurora_aio_sqe e;
    memset(&e, 0, sizeof e);
    CHECK_EQ(aio_sqe_check(&e), 0);
    e.opcode = AURORA_AIO_OP_COUNT;
    CHECK_EQ(aio_sqe_check(&e), AE_INVAL);
    e.opcode = 255;
    CHECK_EQ(aio_sqe_check(&e), AE_INVAL);
    e.opcode = AURORA_AIO_OP_READ;
    e.flags = 2;
    CHECK_EQ(aio_sqe_check(&e), AE_INVAL);
    e.flags = AURORA_AIO_SQE_NOWAIT;
    CHECK_EQ(aio_sqe_check(&e), 0);
    e.reserved0 = 1;
    CHECK_EQ(aio_sqe_check(&e), AE_INVAL);
    e.reserved0 = 0;
    for (int i = 0; i < 3; i++) {
        e.reserved[i] = 1;
        CHECK_EQ(aio_sqe_check(&e), AE_INVAL);
        e.reserved[i] = 0;
    }
    CHECK_EQ(aio_sqe_check(&e), 0);
}

TEST(overflow_backlog_keeps_order)
{
    struct sim s;
    struct aring r;
    sim_create(&s, 8, 8); /* CQ as small as the SQ */
    lib_open(&s, &r);
    uint64_t ud = 0;
    /* Submit 8, do not reap; submit 8 more: 8 go to the backlog. */
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < 8; i++) {
            struct aurora_aio_sqe *e = aring_get_sqe(&r);
            aring_prep_nop(e);
            aring_sqe_set_data(e, ud++);
        }
        if (round == 0) {
            CHECK_EQ(aring_submit(&r), 8);
        } else {
            /* In-flight bound: parked + backlog < cq_entries admits all 8. */
            CHECK_EQ(aring_submit(&r), 8);
        }
    }
    CHECK_EQ(aring_cq_ready(&r), 8);
    CHECK_EQ(s.core.bl_count, 8);
    CHECK(aring_cq_overflowed(&r));
    CHECK_EQ(s.core.hdr->cq_overflow, 8);
    /* Backlog full: the next SQE is not admitted (EBUSY, not consumed). */
    struct aurora_aio_sqe *e = aring_get_sqe(&r);
    aring_prep_nop(e);
    aring_sqe_set_data(e, ud++);
    CHECK_EQ(aring_submit(&r), -16);
    CHECK_EQ(aring_sq_ready(&r), 1);
    /* Reap 3, enter: 3 move in from the backlog, then the SQE is taken. */
    uint64_t want = 0;
    struct aurora_aio_cqe *c;
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(aring_peek_cqe(&r, &c), 0);
        CHECK_EQ(c->user_data, want++);
        aring_cqe_seen(&r, c);
    }
    CHECK_EQ(aring_submit(&r), 1);
    /* Everything comes out in submission order, nothing lost. */
    for (;;) {
        if (aring_peek_cqe(&r, &c) != 0) {
            if (s.core.bl_count == 0)
                break;
            aring_submit(&r); /* an enter flushes the backlog */
            continue;
        }
        CHECK_EQ(c->user_data, want++);
        aring_cqe_seen(&r, c);
    }
    CHECK_EQ(want, 17);
    CHECK(!aring_cq_overflowed(&r));
    CHECK_EQ(s.core.lost, 0);
    sim_free(&s);
}

TEST(corrupt_cq_head_never_overwrites)
{
    struct sim s;
    struct aring r;
    sim_create(&s, 4, 8);
    lib_open(&s, &r);
    for (int i = 0; i < 4; i++) {
        struct aurora_aio_sqe *e = aring_get_sqe(&r);
        aring_prep_nop(e);
        aring_sqe_set_data(e, 100 + i);
    }
    CHECK_EQ(aring_submit(&r), 4);
    /* The program scribbles a head "ahead" of the tail. */
    s.core.hdr->cq_head = s.core.cq_tail + 3;
    CHECK_EQ(aio_cq_count(&s.core), 8); /* treated as full */
    CHECK(s.core.cq_head_bad);
    for (int i = 0; i < 4; i++) {
        struct aurora_aio_sqe *e = aring_get_sqe(&r);
        aring_prep_nop(e);
        aring_sqe_set_data(e, 200 + i);
    }
    CHECK_EQ(aring_submit(&r), 4);
    CHECK_EQ(s.core.bl_count, 4); /* nothing was written over the first four */
    struct aurora_aio_cqe *cq = reg_at(&s.reg, s.l.cqes_off);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(cq[i].user_data, 100 + i);
    /* Head repaired: the backlog drains in order. */
    s.core.hdr->cq_head = 0;
    CHECK_EQ(aio_cq_flush(&s.core), 4);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(cq[4 + i].user_data, 200 + i);
    CHECK_EQ(s.core.lost, 0);
    sim_free(&s);
}

TEST(cancel_parked)
{
    struct sim s;
    struct aring r;
    sim_create(&s, 8, 0);
    lib_open(&s, &r);
    struct aurora_aio_sqe *e = aring_get_sqe(&r);
    char buf[8];
    aring_prep_read(e, -7, buf, 8, 0);
    aring_sqe_set_data(e, 0xAA);
    CHECK_EQ(aring_submit(&r), 1);
    CHECK_EQ(aring_cq_ready(&r), 0);
    CHECK_EQ(s.core.parked, 1);
    e = aring_get_sqe(&r);
    aring_prep_cancel(e, 0xAA, 0);
    aring_sqe_set_data(e, 0xBB);
    e = aring_get_sqe(&r);
    aring_prep_cancel(e, 0xCC, 0); /* nothing with that user_data */
    aring_sqe_set_data(e, 0xDD);
    CHECK_EQ(aring_submit(&r), 2);
    struct aurora_aio_cqe *c[4];
    CHECK_EQ(aring_peek_batch_cqe(&r, c, 4), 3);
    CHECK_EQ(c[0]->user_data, 0xAA);
    CHECK_EQ(c[0]->res, -AURORA_ECANCELED);
    CHECK_EQ(c[1]->user_data, 0xBB);
    CHECK_EQ(c[1]->res, 0);
    CHECK_EQ(c[2]->user_data, 0xDD);
    CHECK_EQ(c[2]->res, -2);
    aring_cq_advance(&r, 3);
    CHECK_EQ(aring_cq_ready(&r), 0);
    CHECK_EQ(s.core.parked, 0);
    sim_free(&s);
}

TEST(invalid_sqe_gets_einval_cqe)
{
    struct sim s;
    struct aring r;
    sim_create(&s, 4, 0);
    lib_open(&s, &r);
    struct aurora_aio_sqe *e = aring_get_sqe(&r);
    aring_prep_nop(e);
    e->opcode = 77;
    aring_sqe_set_data(e, 1);
    e = aring_get_sqe(&r);
    aring_prep_nop(e);
    e->reserved[2] = 9;
    aring_sqe_set_data(e, 2);
    CHECK_EQ(aring_submit(&r), 2);
    struct aurora_aio_cqe *c;
    CHECK_EQ(aring_peek_cqe(&r, &c), 0);
    CHECK_EQ(c->user_data, 1);
    CHECK_EQ(c->res, -AURORA_EINVAL);
    aring_cqe_seen(&r, c);
    CHECK_EQ(aring_peek_cqe(&r, &c), 0);
    CHECK_EQ(c->user_data, 2);
    CHECK_EQ(c->res, -AURORA_EINVAL);
    aring_cqe_seen(&r, c);
    sim_free(&s);
}

static uint64_t xs(uint64_t *x)
{
    *x ^= *x << 13;
    *x ^= *x >> 7;
    *x ^= *x << 17;
    return *x;
}

/* Random mixes of submissions (some parking), completions of parked ones,
 * partial reaping and corrupt heads: every user_data comes out exactly
 * once and `lost` stays 0. */
TEST(randomized_admission_bound)
{
    uint64_t seed = 0x12345678abcdefull;
    for (int trial = 0; trial < 40; trial++) {
        uint32_t sq = 1u << (xs(&seed) % 6), cq = sq << (xs(&seed) % 3);
        struct sim s;
        struct aring r;
        sim_create(&s, sq, cq);
        lib_open(&s, &r);
        sim_rebase(&s, &r, (uint32_t)xs(&seed));
        static uint8_t seen[20000];
        memset(seen, 0, sizeof seen);
        uint64_t next = 0, got = 0;
        for (int step = 0; step < 3000; step++) {
            uint64_t x = xs(&seed) % 10;
            if (x < 4 && next < 20000) {
                struct aurora_aio_sqe *e = aring_get_sqe(&r);
                if (e) {
                    if (xs(&seed) & 1)
                        aring_prep_nop(e);
                    else
                        aring_prep_read(e, -7, NULL, 0, 0);
                    aring_sqe_set_data(e, next++);
                }
                long rc = aring_submit(&r);
                CHECK(rc >= 0 || rc == -16);
            } else if (x < 6 && s.nparked) {
                /* the "kernel" completes a parked operation */
                uint32_t i = (uint32_t)(xs(&seed) % s.nparked);
                aio_cq_post(&s.core, s.parked_ud[i], 5, 0);
                s.parked_ud[i] = s.parked_ud[--s.nparked];
                s.core.parked--;
            } else if (x < 9) {
                struct aurora_aio_cqe *c;
                unsigned k = (unsigned)(xs(&seed) % 4);
                while (k-- && aring_peek_cqe(&r, &c) == 0) {
                    if (c->user_data < 20000) {
                        CHECK_EQ(seen[c->user_data], 0);
                        seen[c->user_data] = 1;
                    }
                    got++;
                    aring_cqe_seen(&r, c);
                }
            } else {
                aring_submit(&r); /* flush */
            }
            CHECK((uint64_t)s.core.parked + s.core.bl_count <= s.core.cq_entries);
        }
        /* Drain: complete everything parked (also what the drain itself
         * submits and parks), reap everything. */
        for (int guard = 0; guard < 100000; guard++) {
            while (s.nparked) {
                aio_cq_post(&s.core, s.parked_ud[--s.nparked], 5, 0);
                s.core.parked--;
            }
            struct aurora_aio_cqe *c;
            if (aring_peek_cqe(&r, &c) == 0) {
                if (c->user_data < 20000) {
                    CHECK_EQ(seen[c->user_data], 0);
                    seen[c->user_data] = 1;
                }
                got++;
                aring_cqe_seen(&r, c);
                continue;
            }
            if (!s.core.bl_count && !aring_sq_ready(&r))
                break;
            aring_submit(&r);
        }
        CHECK_EQ(got, next);
        CHECK_EQ(s.core.lost, 0);
        sim_free(&s);
    }
}

/* ---- two threads: the publish/consume protocol under real concurrency --------- */

#define MT_OPS 200000u

struct mt {
    struct sim s;
    struct aring r;
    volatile int stop;
    uint64_t kernel_bad, user_bad;
};

static void *mt_kernel(void *arg)
{
    struct mt *m = arg;
    uint64_t done = 0;
    while (done < MT_OPS && !m->stop) {
        aio_cq_flush(&m->s.core);
        uint32_t n;
        if (aio_sq_pending(&m->s.core, &n)) {
            m->kernel_bad++;
            break;
        }
        for (uint32_t i = 0; i < n && aio_can_admit(&m->s.core); i++) {
            struct aurora_aio_sqe e;
            aio_sq_take(&m->s.core, &e);
            /* The payload must be complete when the tail made it visible. */
            if (e.addr != e.user_data * 3 + 1 || e.len != (uint32_t)(e.user_data ^ 0x5a5a))
                m->kernel_bad++;
            aio_cq_post(&m->s.core, e.user_data, (int32_t)(e.user_data & 0x7fffffff), 0);
            done++;
        }
        aio_sq_publish(&m->s.core);
    }
    while (m->s.core.bl_count) /* the user thread keeps consuming */
        aio_cq_flush(&m->s.core);
    return NULL;
}

TEST(two_thread_protocol)
{
    static struct mt m;
    memset(&m, 0, sizeof m);
    sim_create(&m.s, 32, 64);
    g_sim = &m.s;
    struct aurora_aio_params p = m.s.params;
    aring_attach(&m.r, 5, &p);
    pthread_t k;
    CHECK_EQ(pthread_create(&k, NULL, mt_kernel, &m), 0);
    uint64_t next = 0, expect = 0;
    while (expect < MT_OPS) {
        struct aurora_aio_sqe *e;
        while (next < MT_OPS && (e = aring_get_sqe(&m.r)) != NULL) {
            e->opcode = AURORA_AIO_OP_NOP;
            e->addr = next * 3 + 1;
            e->len = (uint32_t)(next ^ 0x5a5a);
            e->user_data = next++;
        }
        aring__flush_sq(&m.r); /* publish only; the kernel thread polls */
        struct aurora_aio_cqe *c;
        while (aring_peek_cqe(&m.r, &c) == 0) {
            if (c->user_data != expect || c->res != (int32_t)(expect & 0x7fffffff))
                m.user_bad++;
            expect++;
            aring_cqe_seen(&m.r, c);
        }
    }
    m.stop = 1;
    pthread_join(k, NULL);
    CHECK_EQ(m.kernel_bad, 0);
    CHECK_EQ(m.user_bad, 0);
    CHECK_EQ(expect, MT_OPS);
    CHECK_EQ(m.s.core.lost, 0);
    sim_free(&m.s);
}

void run_tests(void)
{
    RUN(layout_limits);
    RUN(init_writes_header);
    RUN(sqe_round_trip_and_wraparound);
    RUN(corrupt_sq_tail_rejected);
    RUN(sqe_snapshot_is_taken_once);
    RUN(sqe_validation);
    RUN(overflow_backlog_keeps_order);
    RUN(corrupt_cq_head_never_overwrites);
    RUN(cancel_parked);
    RUN(invalid_sqe_gets_einval_cqe);
    RUN(randomized_admission_bound);
    RUN(two_thread_protocol);
}
