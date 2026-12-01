/* nvmed: the 2.0c user-space NVMe driver. It is the in-kernel driver
 * (kernel/drivers/nvme.c) moved out: it resets the controller, sets up the
 * admin queue and one I/O queue pair in its own DMA buffer, and serves the
 * kernel's block requests from the ring, pointing the controller straight
 * at the request's data in the ring (PRPs into data_dma). Completions are
 * signalled by an MSI-X vector the kernel forwards (masked until we
 * acknowledge it); with no forwarded vector it polls.
 *
 * Usage: nvmed [HANDLE]  (HANDLE: the device descriptor the supervisor
 * passed; without it the driver opens "nvme0" itself, as root). */
#include "drv.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define REG_CAP 0x00
#define REG_VS 0x08
#define REG_INTMS 0x0C
#define REG_CC 0x14
#define REG_CSTS 0x1C
#define REG_AQA 0x24
#define REG_ASQ 0x28
#define REG_ACQ 0x30
#define QDEPTH 32
#define MEM_PAGES 16 /* admin SQ/CQ, I/O SQ/CQ, identify, PRP lists (one per ring slot) */

struct sqe {
    uint32_t cdw0, nsid, rsv[2];
    uint64_t mptr, prp1, prp2;
    uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
};
struct cqe {
    uint32_t dw0, dw1;
    uint16_t sqhd, sqid, cid, status;
};
struct queue {
    int id;
    struct sqe *sq;
    volatile struct cqe *cq;
    uint64_t sq_dma, cq_dma;
    uint16_t tail, head;
    uint8_t phase;
};

static struct drv_dev D;
static volatile uint8_t *regs;
static uint32_t dstrd, to_ms;
static uint8_t *mem;
static uint64_t mem_dma;
static struct queue aq, ioq;
static uint64_t nsze;
static uint64_t cid_req[QDEPTH];
static bool cid_busy[QDEPTH];
static int outstanding;
static uint64_t errors_seen;

static uint32_t r32(unsigned off) { return *(volatile uint32_t *)(regs + off); }
static void w32(unsigned off, uint32_t v) { *(volatile uint32_t *)(regs + off) = v; }
static void w64(unsigned off, uint64_t v) { w32(off, (uint32_t)v); w32(off + 4, (uint32_t)(v >> 32)); }
static void doorbell(int qid, bool cq, uint32_t v) { w32(0x1000 + (2 * qid + (cq ? 1 : 0)) * (4u << dstrd), v); }

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void die(const char *why)
{
    printf("nvmed: %s\n", why);
    exit(1);
}

static bool wait_rdy(bool want)
{
    uint64_t dl = now_ms() + to_ms;
    while (((r32(REG_CSTS) & 1) != 0) != want) {
        if (r32(REG_CSTS) & 2)
            return false;
        if (now_ms() > dl)
            return false;
        usleep(1000);
    }
    return true;
}

static void queue_init(struct queue *q, int id, int page)
{
    q->id = id;
    q->sq = (struct sqe *)(mem + page * 4096);
    q->cq = (volatile struct cqe *)(mem + (page + 1) * 4096);
    q->sq_dma = mem_dma + (uint64_t)page * 4096;
    q->cq_dma = mem_dma + (uint64_t)(page + 1) * 4096;
    memset(mem + page * 4096, 0, 8192);
    q->tail = q->head = 0;
    q->phase = 1;
}

static void push(struct queue *q, const struct sqe *c)
{
    q->sq[q->tail] = *c;
    q->tail = (uint16_t)((q->tail + 1) % QDEPTH);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    doorbell(q->id, false, q->tail);
}

/* Admin commands are few (start-up only): polled. */
static int admin(uint8_t opc, uint32_t ns, uint64_t prp1, uint32_t c10, uint32_t c11, uint32_t *dw0)
{
    struct sqe c;
    memset(&c, 0, sizeof c);
    c.cdw0 = opc | (uint32_t)aq.tail << 16;
    c.nsid = ns;
    c.prp1 = prp1;
    c.cdw10 = c10;
    c.cdw11 = c11;
    push(&aq, &c);
    uint64_t dl = now_ms() + 30000;
    for (;;) {
        volatile struct cqe *e = &aq.cq[aq.head];
        if ((e->status & 1) == aq.phase) {
            uint16_t st = (uint16_t)(e->status >> 1);
            if (dw0)
                *dw0 = e->dw0;
            aq.head = (uint16_t)((aq.head + 1) % QDEPTH);
            if (!aq.head)
                aq.phase ^= 1;
            doorbell(0, true, aq.head);
            return st;
        }
        if (now_ms() > dl)
            return -1;
        usleep(200);
    }
}

static void init_controller(void)
{
    size_t size;
    regs = drv_mmio(&D, 0, &size);
    if (!regs || size < 0x2000)
        die("cannot map BAR0");
    uint64_t cap = (uint64_t)r32(REG_CAP) | (uint64_t)r32(REG_CAP + 4) << 32;
    dstrd = (uint32_t)(cap >> 32) & 0xF;
    to_ms = (uint32_t)((cap >> 24) & 0xFF) * 500 + 500;
    if ((cap & 0xFFFF) + 1 < QDEPTH || ((cap >> 48) & 0xF) != 0)
        die("unsupported controller");
    mem = drv_dma(&D, MEM_PAGES * 4096, &mem_dma);
    if (!mem)
        die("no DMA memory");
    w32(REG_CC, r32(REG_CC) & ~1u); /* reset: whatever the last driver left */
    if (!wait_rdy(false))
        die("controller did not stop");
    queue_init(&aq, 0, 0);
    queue_init(&ioq, 1, 2);
    w32(REG_AQA, (QDEPTH - 1) << 16 | (QDEPTH - 1));
    w64(REG_ASQ, aq.sq_dma);
    w64(REG_ACQ, aq.cq_dma);
    w32(REG_CC, (6u << 16) | (4u << 20) | 1u);
    if (!wait_rdy(true))
        die("controller did not become ready");
    uint8_t *id = mem + 4 * 4096;
    if (admin(0x06, 0, mem_dma + 4 * 4096, 1, 0, NULL))
        die("Identify Controller failed");
    if (admin(0x06, 1, mem_dma + 4 * 4096, 0, 0, NULL))
        die("Identify Namespace failed");
    memcpy(&nsze, id, 8);
    uint32_t lbaf;
    memcpy(&lbaf, id + 128 + 4 * (id[26] & 0xF), 4);
    if (((lbaf >> 16) & 0xFF) != 9)
        die("namespace 1 does not use 512-byte blocks");
    admin(0x09, 0, 0, 0x07, 0, NULL); /* one I/O queue pair */
    /* The I/O completion queue interrupts on vector 1 (MSI-X, as the
     * kernel set it up), vector 0 (MSI), or not at all (polled). */
    bool ien = D.info.nirq > 0;
    uint32_t iv = D.info.nirq > 1 ? 1 : 0;
    if (admin(0x05, 0, ioq.cq_dma, (QDEPTH - 1) << 16 | 1, iv << 16 | (ien ? 2u : 0u) | 1u, NULL) ||
        admin(0x01, 0, ioq.sq_dma, (QDEPTH - 1) << 16 | 1, 1u << 16 | 1u, NULL))
        die("creating the I/O queue pair failed");
}

static bool valid(const struct aurora_drv_req *r)
{
    if (r->op == AURORA_DRV_OP_FLUSH)
        return true;
    if (r->op != AURORA_DRV_OP_READ && r->op != AURORA_DRV_OP_WRITE)
        return false;
    uint64_t data = (uint64_t)D.ring->entries * D.ring->slot_size;
    return r->count && r->count <= D.ring->max_sectors && r->len == r->count * 512u && r->off < data &&
           r->len <= data - r->off && !(r->off & 4095) && r->lba < nsze && r->count <= nsze - r->lba;
}

static void submit(const struct aurora_drv_req *r)
{
    drv_test_crash_hook(&D);
    if (!valid(r)) {
        drv_complete(&D, r->id, -EINVAL, 0);
        errors_seen++;
        return;
    }
    int cid = 0;
    while (cid_busy[cid])
        cid++;
    struct sqe c;
    memset(&c, 0, sizeof c);
    c.nsid = 1;
    if (r->op == AURORA_DRV_OP_FLUSH) {
        c.cdw0 = 0x00;
    } else {
        c.cdw0 = r->op == AURORA_DRV_OP_READ ? 0x02 : 0x01;
        uint64_t base = drv_data_dma(&D, r);
        uint32_t pages = (r->len + 4095) / 4096;
        c.prp1 = base;
        if (pages == 2) {
            c.prp2 = base + 4096;
        } else if (pages > 2) {
            uint32_t slot = r->off / D.ring->slot_size;
            uint64_t *list = (uint64_t *)(mem + (5 + slot) * 4096);
            for (uint32_t i = 1; i < pages; i++)
                list[i - 1] = base + (uint64_t)i * 4096;
            c.prp2 = mem_dma + (uint64_t)(5 + slot) * 4096;
        }
        c.cdw10 = (uint32_t)r->lba;
        c.cdw11 = (uint32_t)(r->lba >> 32);
        c.cdw12 = r->count - 1;
    }
    c.cdw0 |= (uint32_t)cid << 16;
    cid_req[cid] = r->id;
    cid_busy[cid] = true;
    outstanding++;
    push(&ioq, &c);
}

static int reap(void)
{
    int n = 0;
    for (;;) {
        volatile struct cqe *e = &ioq.cq[ioq.head];
        if ((e->status & 1) != ioq.phase)
            break;
        uint16_t cid = e->cid, st = (uint16_t)(e->status >> 1);
        ioq.head = (uint16_t)((ioq.head + 1) % QDEPTH);
        if (!ioq.head)
            ioq.phase ^= 1;
        if (cid < QDEPTH && cid_busy[cid]) {
            cid_busy[cid] = false;
            outstanding--;
            if (st) {
                printf("nvmed: command status %x\n", st);
                errors_seen++;
            }
            drv_complete(&D, cid_req[cid], st ? -EIO : 0, 0);
            n++;
        }
    }
    if (n)
        doorbell(1, true, ioq.head);
    return n;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    int fd = argc > 1 ? atoi(argv[1]) : -1;
    int r = drv_open(&D, "nvme0", fd);
    if (r)
        die(strerror(-r));
    init_controller();
    int irq = D.info.nirq > 0 ? drv_irq(&D, D.info.nirq > 1 ? 1 : 0) : -1;
    if ((r = drv_ring_open(&D)))
        die("cannot open the request ring");
    if (D.ring->sectors != nsze)
        printf("nvmed: the kernel says %llu sectors, the controller %llu\n", (unsigned long long)D.ring->sectors,
               (unsigned long long)nsze);
    printf("nvmed: nvme0 ready (pid %d, %llu MiB, irq %s, binding %llu)\n", getpid(),
           (unsigned long long)(nsze / 2048), irq >= 0 ? "forwarded MSI-X/MSI" : "polled",
           (unsigned long long)D.ring->generation);
    aurora_test_event("NVMED_READY pid=%d binding=%llu", getpid(), (unsigned long long)D.ring->generation);
    for (;;) {
        drv_irq_take(D.doorbell);
        struct aurora_drv_req q;
        while (outstanding < QDEPTH - 1 && drv_next(&D, &q))
            submit(&q);
        uint64_t got = irq >= 0 ? drv_irq_take(irq) : 0;
        int n = reap();
        if (got)
            drv_irq_ack(irq); /* after the queue was drained: a newer completion fires again */
        if (n || errors_seen)
            drv_kick(&D);
        errors_seen = 0;
        if (outstanding)
            drv_wait(&D, irq >= 0 ? &irq : NULL, irq >= 0, irq >= 0 ? 1000 : 1);
        else
            drv_wait(&D, NULL, 0, -1);
    }
}
