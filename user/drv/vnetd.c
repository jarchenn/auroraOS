/* vnetd: the 2.0c user-space virtio-net driver (legacy PCI, like the
 * in-kernel kernel/drivers/virtio_net.c it replaces). The registers are in
 * the I/O BAR (port I/O through SYS_DEVICE_PIO); the two split virtqueues
 * live in our DMA buffer; frames are never copied here: a receive or send
 * request's buffer in the ring is the second descriptor of a two-descriptor
 * chain whose first is the 10-byte virtio_net_hdr. Like the kernel driver
 * it is polled (QEMU's legacy device would interrupt on INTx, which is not
 * forwarded): it wakes on the ring doorbell or every POLL_MS.
 *
 * Usage: vnetd [HANDLE] */
#include "drv.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define REG_HOST_FEATURES 0x00
#define REG_GUEST_FEATURES 0x04
#define REG_QUEUE_PFN 0x08
#define REG_QUEUE_NUM 0x0C
#define REG_QUEUE_SEL 0x0E
#define REG_QUEUE_NOTIFY 0x10
#define REG_STATUS 0x12
#define ST_ACK 1
#define ST_DRIVER 2
#define ST_DRIVER_OK 4
#define ST_FAILED 128
#define F_MAC (1u << 5)
#define DESC_NEXT 1
#define DESC_WRITE 2
#define HDR 10
#define POLL_MS 4
#define QMAX 256

struct desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags, next;
};

struct vq {
    int index;
    uint16_t num;
    struct desc *desc;
    volatile uint16_t *avail, *used;
    uint8_t *hdrs; /* one 16-byte header slot per descriptor pair */
    uint64_t hdrs_dma;
    uint16_t free_head, nfree, last_used, pending;
    uint64_t ids[QMAX]; /* request id by head descriptor */
};

static struct drv_dev D;
static struct vq rxq, txq;


static void die(const char *why)
{
    printf("vnetd: %s\n", why);
    exit(1);
}

static size_t align4k(size_t x) { return (x + 4095) & ~(size_t)4095; }

static void vq_setup(struct vq *q, int index)
{
    drv_pio_out(&D, REG_QUEUE_SEL, 2, (uint32_t)index);
    uint16_t num = (uint16_t)drv_pio_in(&D, REG_QUEUE_NUM, 2);
    if (!num || num > QMAX || (num & (num - 1)))
        die("unexpected queue size");
    size_t da = align4k(16u * num + 6u + 2u * num), used = align4k(6u + 8u * num);
    size_t bytes = da + used + align4k(16u * num);
    uint64_t dma;
    uint8_t *m = drv_dma(&D, bytes, &dma);
    if (!m)
        die("no DMA memory");
    q->index = index;
    q->num = num;
    q->desc = (struct desc *)m;
    q->avail = (volatile uint16_t *)(m + 16u * num);
    q->used = (volatile uint16_t *)(m + da);
    q->hdrs = m + da + used;
    q->hdrs_dma = dma + da + used;
    for (uint16_t i = 0; i < num; i++)
        q->desc[i].next = (uint16_t)(i + 1);
    q->free_head = 0;
    q->nfree = num;
    q->last_used = 0;
    drv_pio_out(&D, REG_QUEUE_PFN, 4, (uint32_t)(dma >> 12)); /* legacy: a page number, below 16 TiB */
}

/* Publishes [header, buffer] for request r; false if the queue is full. */
static bool vq_add(struct vq *q, const struct aurora_drv_req *r, bool device_writes)
{
    if (q->nfree < 2)
        return false;
    uint16_t h = q->free_head, b = q->desc[h].next;
    q->free_head = q->desc[b].next;
    q->nfree -= 2;
    uint8_t *hdr = q->hdrs + (size_t)h * 16;
    memset(hdr, 0, HDR);
    q->desc[h] = (struct desc){ q->hdrs_dma + (uint64_t)h * 16, HDR,
                                (uint16_t)(DESC_NEXT | (device_writes ? DESC_WRITE : 0)), b };
    q->desc[b].addr = drv_data_dma(&D, r);
    q->desc[b].len = r->len;
    q->desc[b].flags = device_writes ? DESC_WRITE : 0;
    q->ids[h] = r->id;
    uint16_t ai = q->avail[1];
    q->avail[2 + ai % q->num] = h;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    q->avail[1] = (uint16_t)(ai + 1);
    q->pending++;
    return true;
}

/* Completes every used chain of q; returns how many. */
static int vq_reap(struct vq *q, bool rx)
{
    int n = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    while (q->last_used != q->used[1]) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        const volatile uint32_t *e = (const volatile uint32_t *)((const volatile uint8_t *)q->used + 4) +
                                     2 * (q->last_used % q->num);
        uint32_t head = e[0], len = e[1];
        q->last_used++;
        if (head >= q->num || !(q->desc[head].flags & DESC_NEXT))
            continue;
        uint16_t b = q->desc[head].next;
        if (rx) {
            uint32_t frame = len > HDR ? len - HDR : 0;
            drv_complete(&D, q->ids[head], frame ? 0 : -EIO, frame);
        } else {
            drv_complete(&D, q->ids[head], 0, 0);
        }
        q->desc[b].next = q->free_head;
        q->free_head = head;
        q->nfree += 2;
        n++;
    }
    return n;
}

static void kick(struct vq *q)
{
    if (q->pending) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        drv_pio_out(&D, REG_QUEUE_NOTIFY, 2, (uint32_t)q->index);
        q->pending = 0;
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    int fd = argc > 1 ? atoi(argv[1]) : -1;
    int r = drv_open(&D, "vnet0", fd);
    if (r)
        die(strerror(-r));
    if (!D.info.pio_size)
        die("no I/O BAR");
    drv_pio_out(&D, REG_STATUS, 1, 0); /* reset: whatever the last driver left */
    drv_pio_out(&D, REG_STATUS, 1, ST_ACK);
    drv_pio_out(&D, REG_STATUS, 1, ST_ACK | ST_DRIVER);
    uint32_t offered = drv_pio_in(&D, REG_HOST_FEATURES, 4);
    drv_pio_out(&D, REG_GUEST_FEATURES, 4, offered & F_MAC);
    vq_setup(&rxq, 0);
    vq_setup(&txq, 1);
    drv_pio_out(&D, REG_STATUS, 1, ST_ACK | ST_DRIVER | ST_DRIVER_OK);
    if ((r = drv_ring_open(&D))) {
        drv_pio_out(&D, REG_STATUS, 1, ST_FAILED);
        die("cannot open the request ring");
    }
    printf("vnetd: vnet0 ready (pid %d, %02x:%02x:%02x:%02x:%02x:%02x, binding %llu)\n", getpid(), D.ring->mac[0],
           D.ring->mac[1], D.ring->mac[2], D.ring->mac[3], D.ring->mac[4], D.ring->mac[5],
           (unsigned long long)D.ring->generation);
    aurora_test_event("VNETD_READY pid=%d binding=%llu", getpid(), (unsigned long long)D.ring->generation);
    struct aurora_drv_req q;
    bool held = false; /* a request waiting for queue room */
    for (;;) {
        drv_irq_take(D.doorbell);
        int done = vq_reap(&txq, false) + vq_reap(&rxq, true);
        while (held || drv_next(&D, &q)) {
            drv_test_crash_hook(&D);
            held = false;
            bool ok;
            if (q.op == AURORA_DRV_OP_SEND)
                ok = q.len >= 14 && q.len <= 1514 + 4 ? vq_add(&txq, &q, false) : (drv_complete(&D, q.id, -EINVAL, 0), true);
            else if (q.op == AURORA_DRV_OP_RECV)
                ok = q.len > 1514 ? vq_add(&rxq, &q, true) : (drv_complete(&D, q.id, -EINVAL, 0), true);
            else
                ok = (drv_complete(&D, q.id, -EINVAL, 0), true);
            if (!ok) {
                held = true; /* the device's queue is full: try again after it used some */
                break;
            }
        }
        kick(&txq);
        kick(&rxq);
        if (done)
            drv_kick(&D);
        drv_wait(&D, NULL, 0, POLL_MS);
    }
}
