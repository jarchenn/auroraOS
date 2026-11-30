/* 2.0c: the request ring's kernel half (kernel/core/drv_ring.c) against a
 * simulated driver: header and request layout, completion checks (unknown,
 * stale, duplicate ids, impossible indexes, receive lengths), index
 * wraparound, and the replay rules when the driver dies (block I/O and
 * receive buffers kept and re-posted in order with new ids, sends dropped,
 * completed reads read again), plus a randomized run with a misbehaving
 * driver checking that every request ends exactly once. */
#include <stdlib.h>
#include "harness.h"
#undef SYS_OPEN /* mingw <stdio.h> defines it; the ABI enum has its own */
#include "core/drv_ring.h"

const char *t_suite = "drvring";

#define SLOT 4096u

struct sim {
    uint8_t *mem;
    uint64_t size;
    uint32_t req_head, cpl_tail; /* the driver's own copies */
};

static void sim_new(struct sim *s, struct drv_core *c)
{
    s->size = drv_ring_bytes(c->entries, c->slot_size);
    s->mem = calloc(1, s->size);
    s->req_head = s->cpl_tail = 0;
}

static struct aurora_drv_ring *H(struct sim *s) { return (struct aurora_drv_ring *)s->mem; }

static bool sim_take(struct sim *s, struct aurora_drv_req *r)
{
    struct aurora_drv_ring *h = H(s);
    if (__atomic_load_n(&h->req_tail, __ATOMIC_ACQUIRE) == s->req_head)
        return false;
    memcpy(r, s->mem + h->req_off + (s->req_head & (h->entries - 1)) * sizeof *r, sizeof *r);
    s->req_head++;
    return true;
}

static void sim_complete(struct sim *s, uint64_t id, int32_t res, uint32_t len)
{
    struct aurora_drv_ring *h = H(s);
    struct aurora_aio_cqe e = { id, res, len };
    memcpy(s->mem + h->cpl_off + (s->cpl_tail & (h->entries - 1)) * sizeof e, &e, sizeof e);
    s->cpl_tail++;
    __atomic_store_n(&h->cpl_tail, s->cpl_tail, __ATOMIC_RELEASE);
}

static int refills[DRV_MAX_SLOTS], nrefill;
static void refill(void *ctx, int slot)
{
    (void)ctx;
    refills[nrefill++] = slot;
}

TEST(init_limits)
{
    struct drv_core c;
    CHECK_EQ(drv_core_init(&c, 0, SLOT), AE_INVAL);
    CHECK_EQ(drv_core_init(&c, 3, SLOT), AE_INVAL);
    CHECK_EQ(drv_core_init(&c, 128, SLOT), AE_INVAL);
    CHECK_EQ(drv_core_init(&c, 4, 100), AE_INVAL);
    CHECK_EQ(drv_core_init(&c, 4, SLOT), 0);
    CHECK_EQ(drv_core_init(&c, DRV_MAX_SLOTS, 2048), 0);
    CHECK_EQ(drv_ring_bytes(4, 65536), 4096 + 4 * 65536);
    CHECK(!drv_bound(&c));
    CHECK(drv_slot_data(&c, 0) == NULL);
}

TEST(attach_header_and_request)
{
    struct drv_core c;
    struct sim s;
    drv_core_init(&c, 4, SLOT);
    sim_new(&s, &c);
    CHECK_EQ(drv_attach(&c, s.mem, AURORA_DRV_BLK, 0x100000, 7, NULL, NULL), 0);
    struct aurora_drv_ring *h = H(&s);
    CHECK_EQ(h->magic, AURORA_DRV_RING_MAGIC);
    CHECK_EQ(h->entries, 4);
    CHECK_EQ(h->slot_size, SLOT);
    CHECK_EQ(h->data_off, DRV_HDR_SIZE);
    CHECK_EQ(h->data_dma, 0x100000);
    CHECK_EQ(h->generation, 7);
    CHECK_EQ(h->size, s.size);
    int slot = drv_slot_alloc(&c);
    CHECK_EQ(slot, 0);
    CHECK(drv_slot_data(&c, slot) == s.mem + DRV_HDR_SIZE);
    drv_post(&c, slot, AURORA_DRV_OP_WRITE, 1234, 8, 4096);
    CHECK_EQ(drv_slot_alloc(&c), 1);
    struct aurora_drv_req r;
    CHECK(sim_take(&s, &r));
    CHECK_EQ(r.op, AURORA_DRV_OP_WRITE);
    CHECK_EQ(r.lba, 1234);
    CHECK_EQ(r.count, 8);
    CHECK_EQ(r.len, 4096);
    CHECK_EQ(r.off, 0);
    CHECK(!sim_take(&s, &r) || 0);
    CHECK_EQ(drv_reap(&c), 0);
    sim_complete(&s, (1u << 8) | 0, 0, 0);
    CHECK_EQ(drv_reap(&c), 1);
    CHECK_EQ(drv_slot_state(&c, 0), DRQ_DONE);
    CHECK_EQ(c.s[0].res, 0);
    CHECK_EQ(h->cpl_head, 1);
    drv_slot_free(&c, 0);
    CHECK_EQ(drv_slot_state(&c, 0), DRQ_FREE);
    free(s.mem);
}

TEST(bad_completions_ignored)
{
    struct drv_core c;
    struct sim s;
    drv_core_init(&c, 4, SLOT);
    sim_new(&s, &c);
    drv_attach(&c, s.mem, AURORA_DRV_BLK, 0, 1, NULL, NULL);
    drv_post(&c, 0, AURORA_DRV_OP_READ, 0, 1, 512);
    struct aurora_drv_req r;
    sim_take(&s, &r);
    sim_complete(&s, r.id + 256, 0, 0);       /* wrong sequence number */
    sim_complete(&s, (r.id & ~0xFFull) | 9, 0, 0); /* slot out of range */
    sim_complete(&s, (1u << 8) | 2, 0, 0);    /* a free slot */
    CHECK_EQ(drv_reap(&c), 0);
    CHECK_EQ(c.invalid, 3);
    CHECK_EQ(drv_slot_state(&c, 0), DRQ_POSTED);
    sim_complete(&s, r.id, -5, 0);            /* an error: AE_IO */
    sim_complete(&s, r.id, 0, 0);             /* completed twice */
    CHECK_EQ(drv_reap(&c), 1);
    CHECK_EQ(c.invalid, 4);
    CHECK_EQ(c.s[0].res, AE_IO);
    free(s.mem);
}

TEST(impossible_index_fails)
{
    struct drv_core c;
    struct sim s;
    drv_core_init(&c, 4, SLOT);
    sim_new(&s, &c);
    drv_attach(&c, s.mem, AURORA_DRV_BLK, 0, 1, NULL, NULL);
    H(&s)->cpl_tail = 5; /* five completions for four slots */
    CHECK_EQ(drv_reap(&c), AE_INVAL);
    H(&s)->cpl_tail = 0xFFFFFFFFu; /* "behind": also more than entries away */
    CHECK_EQ(drv_reap(&c), AE_INVAL);
    H(&s)->cpl_tail = 0;
    CHECK_EQ(drv_reap(&c), 0);
    free(s.mem);
}

TEST(recv_length_checked)
{
    struct drv_core c;
    struct sim s;
    drv_core_init(&c, 8, 2048);
    sim_new(&s, &c);
    drv_attach(&c, s.mem, AURORA_DRV_NET, 0, 1, NULL, NULL);
    for (int i = 0; i < 3; i++)
        drv_post(&c, i, AURORA_DRV_OP_RECV, 0, 0, 2048);
    struct aurora_drv_req r[3];
    for (int i = 0; i < 3; i++)
        sim_take(&s, &r[i]);
    sim_complete(&s, r[0].id, 0, 60);
    sim_complete(&s, r[1].id, 0, 0);    /* empty frame */
    sim_complete(&s, r[2].id, 0, 4096); /* longer than the buffer */
    CHECK_EQ(drv_reap(&c), 3);
    CHECK_EQ(c.s[0].res, 0);
    CHECK_EQ(c.s[0].len, 60);
    CHECK_EQ(c.s[1].res, AE_IO);
    CHECK_EQ(c.s[2].res, AE_IO);
    CHECK_EQ(c.s[2].len, 0);
    CHECK_EQ(c.invalid, 2);
    free(s.mem);
}

TEST(index_wraparound)
{
    struct drv_core c;
    struct sim s;
    drv_core_init(&c, 4, SLOT);
    sim_new(&s, &c);
    drv_attach(&c, s.mem, AURORA_DRV_BLK, 0, 1, NULL, NULL);
    /* Move every index just below 2^32. */
    c.req_tail = c.cpl_head = 0xFFFFFFF0u;
    H(&s)->req_tail = H(&s)->cpl_head = H(&s)->cpl_tail = 0xFFFFFFF0u;
    s.req_head = s.cpl_tail = 0xFFFFFFF0u;
    int done = 0;
    for (int round = 0; round < 64; round++) {
        int slot = drv_slot_alloc(&c);
        CHECK(slot >= 0);
        drv_post(&c, slot, AURORA_DRV_OP_FLUSH, 0, 0, 0);
        struct aurora_drv_req r;
        CHECK(sim_take(&s, &r));
        sim_complete(&s, r.id, 0, 0);
        done += drv_reap(&c);
        CHECK_EQ(drv_slot_state(&c, slot), DRQ_DONE);
        drv_slot_free(&c, slot);
    }
    CHECK_EQ(done, 64);
    CHECK(c.cpl_head < 0x100);
    CHECK_EQ(c.invalid, 0);
    free(s.mem);
}

TEST(replay_after_driver_death)
{
    struct drv_core c;
    struct sim s, s2;
    drv_core_init(&c, 8, SLOT);
    sim_new(&s, &c);
    drv_attach(&c, s.mem, AURORA_DRV_BLK, 0, 1, refill, NULL);
    drv_post(&c, 0, AURORA_DRV_OP_WRITE, 10, 8, 4096);
    drv_post(&c, 1, AURORA_DRV_OP_READ, 20, 8, 4096);
    drv_post(&c, 2, AURORA_DRV_OP_FLUSH, 0, 0, 0);
    drv_post(&c, 3, AURORA_DRV_OP_WRITE, 30, 8, 4096);
    drv_post(&c, 4, AURORA_DRV_OP_READ, 40, 8, 4096);
    struct aurora_drv_req r[5];
    for (int i = 0; i < 5; i++)
        sim_take(&s, &r[i]);
    sim_complete(&s, r[0].id, 0, 0); /* the first write completed and was seen */
    sim_complete(&s, r[4].id, 0, 0); /* a read completed, data not copied out yet */
    CHECK_EQ(drv_reap(&c), 2);
    drv_slot_free(&c, 0);
    /* The driver dies: slots 1 (read), 2 (flush), 3 (write) were in flight;
     * slot 4's data is in the dying region: read it again. */
    CHECK_EQ(drv_detach(&c), 0);
    CHECK(!drv_bound(&c));
    CHECK_EQ(drv_slot_state(&c, 1), DRQ_KEPT);
    CHECK_EQ(drv_slot_state(&c, 2), DRQ_KEPT);
    CHECK_EQ(drv_slot_state(&c, 3), DRQ_KEPT);
    CHECK_EQ(drv_slot_state(&c, 4), DRQ_KEPT);
    /* A request posted while no driver is bound waits too. */
    drv_post(&c, 5, AURORA_DRV_OP_WRITE, 50, 1, 512);
    CHECK_EQ(drv_slot_state(&c, 5), DRQ_KEPT);
    sim_new(&s2, &c);
    nrefill = 0;
    CHECK_EQ(drv_attach(&c, s2.mem, AURORA_DRV_BLK, 0, 2, refill, NULL), 5);
    CHECK_EQ(c.replayed, 5);
    /* refill saw every replayed slot, in the original order */
    CHECK_EQ(nrefill, 5);
    int want[] = { 1, 2, 3, 4, 5 };
    for (int i = 0; i < 5; i++)
        CHECK_EQ(refills[i], want[i]);
    struct aurora_drv_req n[5];
    for (int i = 0; i < 5; i++) {
        CHECK(sim_take(&s2, &n[i]));
        CHECK_EQ(n[i].id & 0xFF, want[i]);
    }
    CHECK_EQ(n[0].op, AURORA_DRV_OP_READ);
    CHECK_EQ(n[0].lba, 20);
    CHECK_EQ(n[2].lba, 30);
    /* A completion with the dead driver's id does not match. */
    sim_complete(&s2, r[1].id, 0, 0);
    CHECK_EQ(drv_reap(&c), 0);
    CHECK_EQ(drv_slot_state(&c, 1), DRQ_POSTED);
    for (int i = 0; i < 5; i++)
        sim_complete(&s2, n[i].id, 0, 0);
    CHECK_EQ(drv_reap(&c), 5);
    free(s.mem);
    free(s2.mem);
}

TEST(sends_dropped_receives_kept)
{
    struct drv_core c;
    struct sim s, s2;
    drv_core_init(&c, 8, 2048);
    sim_new(&s, &c);
    drv_attach(&c, s.mem, AURORA_DRV_NET, 0, 1, NULL, NULL);
    drv_post(&c, 0, AURORA_DRV_OP_SEND, 0, 0, 100);
    drv_post(&c, 1, AURORA_DRV_OP_RECV, 0, 0, 2048);
    drv_post(&c, 2, AURORA_DRV_OP_RECV, 0, 0, 2048);
    struct aurora_drv_req r[3];
    for (int i = 0; i < 3; i++)
        sim_take(&s, &r[i]);
    sim_complete(&s, r[2].id, 0, 64); /* a frame arrived, not delivered yet */
    CHECK_EQ(drv_reap(&c), 1);
    CHECK_EQ(drv_detach(&c), 1);
    CHECK_EQ(c.dropped, 1);
    CHECK_EQ(drv_slot_state(&c, 0), DRQ_DONE);
    CHECK_EQ(c.s[0].res, AE_IO);
    CHECK_EQ(drv_slot_state(&c, 1), DRQ_KEPT);
    CHECK_EQ(drv_slot_state(&c, 2), DRQ_DONE); /* its frame went with the region */
    CHECK_EQ(c.s[2].res, AE_IO);
    sim_new(&s2, &c);
    CHECK_EQ(drv_attach(&c, s2.mem, AURORA_DRV_NET, 0, 2, NULL, NULL), 1);
    free(s.mem);
    free(s2.mem);
}

/* Randomized: a driver that completes correctly, late, twice or with
 * garbage, dies at random; every request must end exactly once (sends may
 * end dropped), and nothing reads or writes outside the region (ASan). */
static uint32_t rnd(uint32_t *s)
{
    *s = *s * 1103515245u + 12345u;
    return *s >> 8;
}

TEST(randomized_misbehaving_driver)
{
    struct drv_core c;
    drv_core_init(&c, 8, 1024);
    struct sim s = { 0 };
    uint32_t rng = 12345;
#define RND() rnd(&rng)
    int ended = 0, posted = 0;
    uint64_t pending[64];
    int npend = 0;
    for (int step = 0; step < 200000; step++) {
        int a = (int)(RND() % 10);
        if (!drv_bound(&c) && a < 7) {
            free(s.mem);
            sim_new(&s, &c);
            drv_attach(&c, s.mem, AURORA_DRV_BLK, 0, (uint64_t)step, NULL, NULL);
            npend = 0;
            continue;
        }
        if (a < 3) {
            int slot = drv_slot_alloc(&c);
            if (slot >= 0) {
                uint16_t op = (uint16_t)(1 + RND() % 5);
                drv_post(&c, slot, op, RND() % 1000, 1, 512);
                posted++;
            }
        } else if (a < 6 && drv_bound(&c)) {
            struct aurora_drv_req r;
            while (sim_take(&s, &r) && npend < 64)
                pending[npend++] = r.id;
            if (npend) {
                int k = (int)(RND() % (uint32_t)npend);
                sim_complete(&s, pending[k], RND() % 4 ? 0 : -5, (uint32_t)(RND() % 1500));
                if (RND() % 3)
                    pending[k] = pending[--npend];
            }
        } else if (a == 6 && drv_bound(&c)) {
            uint64_t hi = RND();
            sim_complete(&s, (hi << 8) | (RND() % 300), 0, 0); /* garbage */
        } else if (a == 7 && drv_bound(&c) && RND() % 50 == 0) {
            drv_detach(&c);
        } else if (a == 8 && drv_bound(&c) && RND() % 200 == 0) {
            H(&s)->cpl_tail += 100; /* impossible index */
        }
        if (drv_bound(&c) && drv_reap(&c) < 0) {
            drv_detach(&c); /* the kernel revokes such a driver */
        }
        for (uint32_t i = 0; i < c.entries; i++)
            if (c.s[i].state == DRQ_DONE) {
                drv_slot_free(&c, (int)i);
                ended++;
            }
    }
    int open = 0;
    for (uint32_t i = 0; i < c.entries; i++)
        open += c.s[i].state != DRQ_FREE;
    CHECK_EQ(ended + open, posted);
    CHECK(c.invalid > 0 && c.replayed > 0 && c.dropped > 0);
    free(s.mem);
}

void run_tests(void)
{
    RUN(init_limits);
    RUN(attach_header_and_request);
    RUN(bad_completions_ignored);
    RUN(impossible_index_fails);
    RUN(recv_length_checked);
    RUN(index_wraparound);
    RUN(replay_after_driver_death);
    RUN(sends_dropped_receives_kept);
    RUN(randomized_misbehaving_driver);
}
