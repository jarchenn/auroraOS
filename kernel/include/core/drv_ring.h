#ifndef AURORA_DRV_RING_H
#define AURORA_DRV_RING_H
/* 2.0c: the portable kernel half of a user-space driver's request ring
 * (core/udrv.c is the rest). No hardware, no allocation, no locking: the
 * region is reached through a pointer the caller gives, so the same code
 * runs against the kernel's shared pages and a host-test buffer.
 *
 * The 2.0d ring design with the roles swapped: the kernel produces
 * requests and consumes completions. Trust model as in 2.0d: the driver
 * may write any byte of the region at any time. The core keeps its own
 * indexes (req_tail, cpl_head) and its own copy of every request; it reads
 * the driver's cpl_tail once per reap, copies a completion out before
 * looking at it, and accepts a completion only for a request it posted in
 * this binding (id = sequence number << 8 | slot). Everything else is
 * counted and ignored, except an index more than `entries` ahead, which
 * makes drv_reap fail (the caller revokes the driver).
 *
 * Replay (D-2.0c-4): requests stay with the core, not the ring. When the
 * driver goes (drv_detach) every posted request is either kept for the
 * next binding (block I/O and receive buffers: repeating them is harmless)
 * or completed with AE_IO (a transmitted frame: at most once). drv_attach
 * re-posts the kept ones in their original order, with new ids, so a late
 * completion from the dead driver can never match. */
#include "types.h"
#include "abi/aurora_abi.h"

#define DRV_MAX_SLOTS 64u
#define DRV_HDR_SIZE 4096u
#define DRV_REQ_OFF 1024u
#define DRV_CPL_OFF 3072u

_Static_assert(sizeof(struct aurora_drv_req) == 32, "request is 32 bytes");
_Static_assert(sizeof(struct aurora_drv_ring) <= DRV_REQ_OFF, "ring header fits before the requests");
_Static_assert(DRV_REQ_OFF + DRV_MAX_SLOTS * 32 <= DRV_CPL_OFF, "requests fit");
_Static_assert(DRV_CPL_OFF + DRV_MAX_SLOTS * 16 <= DRV_HDR_SIZE, "completions fit");

enum { DRQ_FREE = 0, DRQ_POSTED, DRQ_KEPT, DRQ_DONE };

struct drv_slot {
    uint8_t state;
    uint8_t op;
    uint32_t len;       /* bytes of data (RECV: buffer size; done: frame length) */
    uint32_t count;
    uint64_t lba;
    uint64_t seq;       /* id = seq << 8 | slot */
    uint64_t order;     /* submission order (replay keeps it) */
    int32_t res;        /* DONE: 0 or AE_* */
};

struct drv_core {
    struct aurora_drv_ring *hdr; /* NULL: no driver bound */
    uint8_t *base;               /* byte 0 of the region (contiguous) */
    uint32_t entries, mask, slot_size;
    uint32_t req_tail, cpl_head; /* the kernel's copies */
    uint64_t seq, order;
    struct drv_slot s[DRV_MAX_SLOTS];
    /* statistics */
    uint64_t posted, completed, invalid, replayed, dropped;
};

/* Bytes a region needs for `entries` slots of `slot_size` bytes. */
uint64_t drv_ring_bytes(uint32_t entries, uint32_t slot_size);
/* Clears the core (no driver, no requests). AE_INVAL for bad sizes. */
int drv_core_init(struct drv_core *c, uint32_t entries, uint32_t slot_size);
/* Binds a fresh region (zeroed, drv_ring_bytes long): writes the header
 * and re-posts the kept requests in order; `refill` (may be NULL) is called
 * for each before it is published, to copy its data into the slot again.
 * Returns how many were re-posted. */
int drv_attach(struct drv_core *c, void *region, uint32_t kind, uint64_t data_dma, uint64_t generation,
               void (*refill)(void *ctx, int slot), void *ctx);
/* The driver is gone: posted requests are kept (READ, WRITE, FLUSH, RECV)
 * or completed with AE_IO (SEND). Returns how many were dropped. */
int drv_detach(struct drv_core *c);
bool drv_bound(const struct drv_core *c);

/* A free slot, or -1. */
int drv_slot_alloc(const struct drv_core *c);
/* Kernel pointer to slot i's data (in the region; NULL if not bound). */
void *drv_slot_data(struct drv_core *c, int slot);
/* Posts a request in slot (from drv_slot_alloc): published at once when a
 * driver is bound, else kept until one is. */
void drv_post(struct drv_core *c, int slot, uint16_t op, uint64_t lba, uint32_t count, uint32_t len);
/* Consumes published completions. Returns how many were accepted, or
 * AE_INVAL if the driver's index is impossible (the caller revokes it). */
int drv_reap(struct drv_core *c);
/* Slot state; drv_slot_free makes any slot that is not POSTED free. */
int drv_slot_state(const struct drv_core *c, int slot);
void drv_slot_free(struct drv_core *c, int slot);

#endif
