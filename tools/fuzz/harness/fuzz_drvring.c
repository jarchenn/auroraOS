/* Fuzz the 2.0c driver request protocol (kernel/core/drv_ring.c): the
 * kernel half of the ring against a driver that writes anything anywhere
 * in the shared region. The input is a program; each step is 8 bytes:
 * op, then arguments. Ops: post a request (any op code), driver writes a
 * byte/word at any region offset (header, arrays, data), driver posts a
 * completion with an arbitrary id/res/length, driver moves cpl_tail
 * anywhere, kernel reaps (an error revokes the driver: detach), driver
 * dies (detach), a new driver binds (fresh region, replay), kernel frees
 * finished slots. The region is an exact-size heap block, so any access
 * outside it is caught by ASan. Aborts if a request ends twice, a slot
 * reaches a state it cannot, a completion is accepted for a slot that was
 * not posted, or requests are lost (posted != ended + still open). */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "core/drv_ring.h"

static void refill(void *ctx, int slot)
{
    struct drv_core *c = ctx;
    if (c->s[slot].state != DRQ_KEPT)
        abort(); /* only kept requests are replayed */
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 2)
        return 0;
    struct drv_core c;
    uint32_t entries = 1u << (data[0] % 7); /* 1..64 */
    uint32_t slot_size = 512u * (1 + data[1] % 8);
    if (drv_core_init(&c, entries, slot_size))
        abort();
    uint64_t bytes = drv_ring_bytes(entries, slot_size);
    uint8_t *mem = NULL;
    uint32_t tail = 0;
    long posted = 0, ended = 0;
    for (size_t pos = 2; pos + 8 <= size; pos += 8) {
        const uint8_t *s = data + pos;
        uint32_t w = (uint32_t)s[4] | (uint32_t)s[5] << 8 | (uint32_t)s[6] << 16 | (uint32_t)s[7] << 24;
        switch (s[0] % 9) {
        case 0: { /* kernel posts */
            int slot = drv_slot_alloc(&c);
            if (slot < 0)
                break;
            drv_post(&c, slot, (uint16_t)(s[1] % 7), w, s[2], (uint32_t)s[3] * 8 % (slot_size + 1));
            posted++;
            break;
        }
        case 1: /* driver writes a byte anywhere */
            if (mem)
                mem[w % bytes] = s[1];
            break;
        case 2: /* driver writes a word anywhere (aligned) */
            if (mem)
                memcpy(mem + (w % (bytes / 4)) * 4, s, 4);
            break;
        case 3: { /* driver posts a completion */
            if (!mem)
                break;
            struct aurora_drv_ring *h = (struct aurora_drv_ring *)mem;
            struct aurora_aio_cqe e = { ((uint64_t)w << 8) | s[1], (int32_t)(int8_t)s[2], (uint32_t)s[3] * 16 };
            if (s[1] & 0x80) { /* a well-formed id: the slot's current sequence */
                uint32_t sl = s[1] % entries;
                e.user_data = (c.s[sl].seq << 8) | sl;
            }
            memcpy(mem + DRV_CPL_OFF + (tail % entries) * sizeof e, &e, sizeof e);
            tail++;
            __atomic_store_n(&h->cpl_tail, tail, __ATOMIC_RELEASE);
            break;
        }
        case 4: /* driver moves its index anywhere */
            if (mem) {
                tail = w;
                ((struct aurora_drv_ring *)mem)->cpl_tail = w;
            }
            break;
        case 5: { /* kernel reaps */
            int before[DRV_MAX_SLOTS];
            for (uint32_t i = 0; i < entries; i++)
                before[i] = c.s[i].state;
            int r = drv_reap(&c);
            for (uint32_t i = 0; i < entries; i++)
                if (c.s[i].state != before[i] && !(before[i] == DRQ_POSTED && c.s[i].state == DRQ_DONE))
                    abort(); /* a completion changed a slot that was not posted */
            if (r < 0) { /* the kernel revokes such a driver */
                drv_detach(&c);
                free(mem);
                mem = NULL;
            }
            break;
        }
        case 6: /* the driver dies */
            if (mem) {
                drv_detach(&c);
                free(mem);
                mem = NULL;
            }
            break;
        case 7: /* a new driver binds */
            if (!mem) {
                mem = calloc(1, bytes);
                if (!mem)
                    abort();
                tail = 0;
                drv_attach(&c, mem, AURORA_DRV_BLK, 0x100000, pos, refill, &c);
            }
            break;
        case 8: /* the kernel takes finished requests */
            for (uint32_t i = 0; i < entries; i++) {
                int st = c.s[i].state;
                if (st != DRQ_FREE && st != DRQ_POSTED && st != DRQ_KEPT && st != DRQ_DONE)
                    abort();
                if (st == DRQ_DONE) {
                    if (c.s[i].res != 0 && c.s[i].res != AE_IO)
                        abort();
                    if (c.s[i].op == AURORA_DRV_OP_RECV && c.s[i].len > slot_size)
                        abort();
                    drv_slot_free(&c, (int)i);
                    ended++;
                }
            }
            break;
        }
    }
    long open = 0;
    for (uint32_t i = 0; i < entries; i++)
        open += c.s[i].state != DRQ_FREE;
    if (posted != ended + open)
        abort();
    free(mem);
    return 0;
}
