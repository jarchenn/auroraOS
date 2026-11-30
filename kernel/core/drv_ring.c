/* 2.0c: the request ring's portable kernel half (core/drv_ring.h). Built
 * unchanged into the kernel and into the host tests and fuzzer
 * (tests/host/test_drvring.c, tools/fuzz/harness/fuzz_drvring.c).
 *
 * Ordering: a request is written, then req_tail is stored with release;
 * the driver loads req_tail with acquire. The driver writes a completion,
 * then stores cpl_tail with release; drv_reap loads it with acquire and
 * copies each completion out before looking at it. */
#include "core/drv_ring.h"
#include "lib.h"

static bool pow2(uint32_t v) { return v && !(v & (v - 1)); }

uint64_t drv_ring_bytes(uint32_t entries, uint32_t slot_size)
{
    return DRV_HDR_SIZE + (uint64_t)entries * slot_size;
}

int drv_core_init(struct drv_core *c, uint32_t entries, uint32_t slot_size)
{
    if (!pow2(entries) || entries > DRV_MAX_SLOTS || slot_size < 512 || (slot_size & 511) || slot_size > (1u << 20))
        return AE_INVAL;
    memset(c, 0, sizeof *c);
    c->entries = entries;
    c->mask = entries - 1;
    c->slot_size = slot_size;
    return 0;
}

bool drv_bound(const struct drv_core *c) { return c->hdr != NULL; }

int drv_slot_alloc(const struct drv_core *c)
{
    for (uint32_t i = 0; i < c->entries; i++)
        if (c->s[i].state == DRQ_FREE)
            return (int)i;
    return -1;
}

void *drv_slot_data(struct drv_core *c, int slot)
{
    if (!c->hdr || slot < 0 || (uint32_t)slot >= c->entries)
        return NULL;
    return c->base + DRV_HDR_SIZE + (uint64_t)slot * c->slot_size;
}

int drv_slot_state(const struct drv_core *c, int slot) { return c->s[slot].state; }

void drv_slot_free(struct drv_core *c, int slot)
{
    if (c->s[slot].state != DRQ_POSTED) /* a posted slot belongs to the driver until it completes */
        c->s[slot].state = DRQ_FREE;
}

/* Writes slot's request into the ring and publishes it (driver bound). */
static void publish(struct drv_core *c, int slot)
{
    struct drv_slot *s = &c->s[slot];
    s->seq = ++c->seq;
    struct aurora_drv_req r = { (s->seq << 8) | (uint32_t)slot, s->op, 0, s->len, (uint32_t)slot * c->slot_size,
                                s->count, s->lba };
    memcpy(c->base + DRV_REQ_OFF + (uint64_t)(c->req_tail & c->mask) * sizeof r, &r, sizeof r);
    c->req_tail++;
    __atomic_store_n(&c->hdr->req_tail, c->req_tail, __ATOMIC_RELEASE);
    s->state = DRQ_POSTED;
    c->posted++;
}

void drv_post(struct drv_core *c, int slot, uint16_t op, uint64_t lba, uint32_t count, uint32_t len)
{
    struct drv_slot *s = &c->s[slot];
    s->op = (uint8_t)op;
    s->lba = lba;
    s->count = count;
    s->len = len;
    s->res = 0;
    s->order = ++c->order;
    if (c->hdr)
        publish(c, slot);
    else
        s->state = DRQ_KEPT;
}

int drv_attach(struct drv_core *c, void *region, uint32_t kind, uint64_t data_dma, uint64_t generation,
               void (*refill)(void *ctx, int slot), void *ctx)
{
    struct aurora_drv_ring *h = region;
    h->magic = AURORA_DRV_RING_MAGIC;
    h->version = 1;
    h->kind = kind;
    h->entries = c->entries;
    h->req_off = DRV_REQ_OFF;
    h->cpl_off = DRV_CPL_OFF;
    h->data_off = DRV_HDR_SIZE;
    h->slot_size = c->slot_size;
    h->data_dma = data_dma;
    h->size = drv_ring_bytes(c->entries, c->slot_size);
    h->generation = generation;
    h->req_tail = h->req_head = h->cpl_tail = h->cpl_head = 0;
    c->hdr = h;
    c->base = region;
    c->req_tail = c->cpl_head = 0;
    /* The kept requests, oldest first. */
    int n = 0;
    for (;;) {
        int best = -1;
        for (uint32_t i = 0; i < c->entries; i++)
            if (c->s[i].state == DRQ_KEPT && (best < 0 || c->s[i].order < c->s[best].order))
                best = (int)i;
        if (best < 0)
            break;
        if (refill)
            refill(ctx, best);
        publish(c, best);
        n++;
    }
    c->replayed += (uint64_t)n;
    return n;
}

int drv_detach(struct drv_core *c)
{
    int dropped = 0;
    for (uint32_t i = 0; i < c->entries; i++) {
        struct drv_slot *s = &c->s[i];
        if (s->state == DRQ_DONE && !s->res && (s->op == AURORA_DRV_OP_READ || s->op == AURORA_DRV_OP_RECV)) {
            /* Completed, but the data is in the region that goes now. */
            if (s->op == AURORA_DRV_OP_READ) {
                s->state = DRQ_KEPT; /* read it again */
            } else {
                s->res = AE_IO;      /* the frame is lost */
                s->len = 0;
            }
            continue;
        }
        if (s->state != DRQ_POSTED)
            continue;
        if (s->op == AURORA_DRV_OP_SEND) { /* at most once: the stack retransmits */
            s->state = DRQ_DONE;
            s->res = AE_IO;
            dropped++;
        } else {
            s->state = DRQ_KEPT;
        }
    }
    c->hdr = NULL;
    c->base = NULL;
    c->dropped += (uint64_t)dropped;
    return dropped;
}

int drv_reap(struct drv_core *c)
{
    if (!c->hdr)
        return 0;
    uint32_t tail = __atomic_load_n(&c->hdr->cpl_tail, __ATOMIC_ACQUIRE);
    if (tail - c->cpl_head > c->entries) {
        c->invalid++;
        return AE_INVAL;
    }
    int ok = 0;
    while (c->cpl_head != tail) {
        struct aurora_aio_cqe e;
        memcpy(&e, c->base + DRV_CPL_OFF + (uint64_t)(c->cpl_head & c->mask) * sizeof e, sizeof e);
        c->cpl_head++;
        uint32_t slot = (uint32_t)(e.user_data & 0xFF);
        if (slot >= c->entries || c->s[slot].state != DRQ_POSTED || c->s[slot].seq != e.user_data >> 8) {
            c->invalid++; /* not a request of this binding, or completed twice */
            continue;
        }
        struct drv_slot *s = &c->s[slot];
        s->res = e.res == 0 ? 0 : AE_IO;
        if (s->op == AURORA_DRV_OP_RECV) {
            if (!s->res && (e.flags == 0 || e.flags > s->len)) {
                c->invalid++;
                s->res = AE_IO;
            }
            s->len = s->res ? 0 : e.flags;
        }
        s->state = DRQ_DONE;
        c->completed++;
        ok++;
    }
    __atomic_store_n(&c->hdr->cpl_head, c->cpl_head, __ATOMIC_RELEASE);
    return ok;
}
