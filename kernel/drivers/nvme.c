/* NVMe driver, 0.8d: admin queue, Identify, two I/O queue pairs (one per
 * MSI-X vector), PRP lists, Read/Write/Flush on namespace 1.
 *
 * Completions are signalled by MSI-X: vector 0 for the admin queue,
 * vector 1 and 2 for the I/O queues (with MSI or INTx everything shares
 * one vector; INTx is masked through INTMS by the handler and unmasked
 * after the completion queue has been consumed). The submitting CPU spins
 * until its queue's vector has fired and the entry's phase bit flipped
 * (no sleeping under the BKL, D-0.8-4). */
#include "drivers/nvme.h"
#include "drivers/blkdev.h"
#include "drivers/pci.h"
#include "drivers/virtio.h"
#include "arch/percpu.h"
#include "core/time.h"
#include "core/log.h"
#include "arch/x86_64/io.h"
#include "core/devpm.h"
#include "core/udrv.h"
#include "lib.h"

#define REG_CAP 0x00
#define REG_VS 0x08
#define REG_INTMS 0x0C
#define REG_INTMC 0x10
#define REG_CC 0x14
#define REG_CSTS 0x1C
#define REG_AQA 0x24
#define REG_ASQ 0x28
#define REG_ACQ 0x30

#define QDEPTH 32
#define NIOQ 2
#define MAX_PAGES 16 /* 64 KiB per command */
/* Per-command limit (Linux's default I/O timeout). 5 s was too short for a
 * Flush when QEMU's host is busy writing: the image file's fsync took
 * longer and an installer upgrade failed at its commit step. */
#define TIMEOUT_MS 30000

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
    dma_addr_t sq_dma, cq_dma;
    uint16_t sq_tail, cq_head, cid;
    uint8_t phase;
    int vec;       /* interrupt index */
    uint64_t cmds;
};

static volatile uint8_t *regs;
static uint32_t dstrd;
static struct pci_irq irq;
static const struct pci_dev *pdev; /* 2.0a: DMA grants go to its domain */
static volatile uint64_t vec_events[PCI_IRQ_MAXVEC];
static struct queue adminq, ioq[NIOQ];
static int nioq;
static uint8_t *buf;      /* 64 KiB data bounce buffer */
static dma_addr_t buf_dma;
static uint64_t *prplist; /* one page */
static dma_addr_t prplist_dma;
static struct blkdev bd;
static uint32_t nsid = 1;
static uint64_t irq_waits, irq_missed, prp_list_cmds;
/* Merge 0.8+0.9: FLUSH accounting for the crash-consistency check. vwc =
 * Identify Controller VWC bit 0 (a volatile write cache is present, so
 * FLUSH is what makes completed writes durable). */
static uint64_t flush_cmds, flush_errors;
static bool vwc;
static uint32_t max_pages = MAX_PAGES;
static uint32_t to_ms_saved = 2000;

static uint32_t r32(unsigned off) { return *(volatile uint32_t *)(regs + off); }
static void w32(unsigned off, uint32_t v) { *(volatile uint32_t *)(regs + off) = v; }
static void w64(unsigned off, uint64_t v) { w32(off, (uint32_t)v); w32(off + 4, (uint32_t)(v >> 32)); }

static void doorbell(int qid, bool cq, uint32_t v) { w32(0x1000 + (2 * qid + (cq ? 1 : 0)) * (4u << dstrd), v); }

static void on_irq(void *ctx, int index)
{
    UNUSED(ctx);
    if (irq.mode == PCI_IRQ_INTX)
        w32(REG_INTMS, 1); /* level line: mask until the queue is drained */
    __atomic_add_fetch(&vec_events[index], 1, __ATOMIC_RELEASE);
}

static bool alloc_queue(struct queue *q, int id, int vec)
{
    q->id = id;
    q->vec = vec;
    q->sq = dma_alloc(pdev, 1, &q->sq_dma);
    q->cq = dma_alloc(pdev, 1, &q->cq_dma);
    q->sq_tail = q->cq_head = 0;
    q->phase = 1;
    return q->sq && q->cq;
}

/* Submits and waits; returns the status field (0 = success) or -1. */
static int submit(struct queue *q, struct sqe *cmd, uint32_t *dw0)
{
    cmd->cdw0 = (cmd->cdw0 & 0xFFFF) | (uint32_t)(++q->cid) << 16;
    uint16_t cid = q->cid;
    q->sq[q->sq_tail] = *cmd;
    q->sq_tail = (uint16_t)((q->sq_tail + 1) % QDEPTH);
    int v = irq.mode == PCI_IRQ_MSIX ? q->vec : 0;
    uint64_t seen = __atomic_load_n(&vec_events[v], __ATOMIC_ACQUIRE);
    if (irq.mode == PCI_IRQ_INTX)
        w32(REG_INTMC, 1); /* a shared line may have masked us meanwhile */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    doorbell(q->id, false, q->sq_tail);
    q->cmds++;
    uint64_t start = time_ms();
    bool use_irq = irq.mode != PCI_IRQ_NONE;
    for (;;) {
        volatile struct cqe *e = &q->cq[q->cq_head];
        bool ready = (e->status & 1) == q->phase;
        if (ready && (!use_irq || __atomic_load_n(&vec_events[v], __ATOMIC_ACQUIRE) != seen)) {
            if (use_irq)
                irq_waits++;
            break;
        }
        if (ready && time_ms() - start > 1000) {
            irq_missed++;
            break;
        }
        if (time_ms() - start > TIMEOUT_MS) {
            klog("nvme: queue %d: command %x timed out", q->id, cmd->cdw0 & 0xFF);
            return -1;
        }
        cpu_pause();
    }
    volatile struct cqe *e = &q->cq[q->cq_head];
    uint16_t status = (uint16_t)(e->status >> 1);
    uint16_t got = e->cid;
    if (dw0)
        *dw0 = e->dw0;
    q->cq_head = (uint16_t)((q->cq_head + 1) % QDEPTH);
    if (q->cq_head == 0)
        q->phase ^= 1;
    doorbell(q->id, true, q->cq_head);
    if (irq.mode == PCI_IRQ_INTX)
        w32(REG_INTMC, 1);
    if (got != cid) {
        klog("nvme: queue %d: completion for cid %u, expected %u", q->id, got, cid);
        return -1;
    }
    if (status)
        klog("nvme: queue %d: command %x status %x", q->id, cmd->cdw0 & 0xFF, status);
    return status;
}

static int admin(uint8_t opc, uint32_t ns, dma_addr_t prp1, uint32_t c10, uint32_t c11, uint32_t *dw0)
{
    struct sqe c;
    memset(&c, 0, sizeof c);
    c.cdw0 = opc;
    c.nsid = ns;
    c.prp1 = prp1;
    c.cdw10 = c10;
    c.cdw11 = c11;
    return submit(&adminq, &c, dw0);
}

/* Builds PRP1/PRP2 for `pages` pages of the bounce buffer. */
static void set_prps(struct sqe *c, uint32_t pages)
{
    c->prp1 = buf_dma;
    if (pages <= 1) {
        c->prp2 = 0;
    } else if (pages == 2) {
        c->prp2 = buf_dma + 4096;
    } else {
        for (uint32_t i = 1; i < pages; i++)
            prplist[i - 1] = buf_dma + (uint64_t)i * 4096;
        c->prp2 = prplist_dma;
        prp_list_cmds++;
    }
}

static int rw(uint8_t opc, uint64_t lba, uint32_t count)
{
    struct sqe c;
    memset(&c, 0, sizeof c);
    c.cdw0 = opc;
    c.nsid = nsid;
    set_prps(&c, (count * 512 + 4095) / 4096);
    c.cdw10 = (uint32_t)lba;
    c.cdw11 = (uint32_t)(lba >> 32);
    c.cdw12 = count - 1;
    /* Spread commands over the queue pairs (by CPU). */
    struct queue *q = &ioq[this_cpu()->index % nioq];
    return submit(q, &c, NULL) ? -1 : 0;
}

static int nvme_read(struct blkdev *d, uint64_t lba, uint32_t count, void *out)
{
    UNUSED(d);
    if (count > max_pages * 8 || rw(0x02, lba, count))
        return -1;
    memcpy(out, buf, count * 512u);
    return 0;
}

static int nvme_write(struct blkdev *d, uint64_t lba, uint32_t count, const void *in)
{
    UNUSED(d);
    if (count > max_pages * 8)
        return -1;
    memcpy(buf, in, count * 512u);
    return rw(0x01, lba, count);
}

/* NVM Flush (opcode 0x00). Every read/write above is synchronous (submit
 * waits for its completion), so by the time a Flush is submitted every
 * earlier write has completed, and the spec's rule (Flush covers the
 * commands completed before it was submitted) makes them all durable,
 * whichever I/O queue carried them. Writes never set FUA: PFS orders its
 * commits with flushes only. */
static int nvme_flush(struct blkdev *d)
{
    UNUSED(d);
    struct sqe c;
    memset(&c, 0, sizeof c);
    c.cdw0 = 0x00;
    c.nsid = nsid;
    flush_cmds++;
    if (submit(&ioq[0], &c, NULL)) {
        flush_errors++;
        return -1;
    }
    return 0;
}

/* ---- 1.8: polled writes for the crash dump -------------------------------------
 * Own bounce buffer and PRP list (an interrupted command may still own the
 * normal ones), I/O queue 1, no interrupts and no timers (the panic path
 * runs with interrupts off): completions are polled by phase bit with an
 * iteration bound, and completions of other commands are skipped. */
static uint8_t *pbuf;
static dma_addr_t pbuf_dma;
static uint64_t *pprp;
static dma_addr_t pprp_dma;

static int poll_submit(struct queue *q, struct sqe *c)
{
    c->cdw0 = (c->cdw0 & 0xFFFF) | (uint32_t)0xFEED << 16;
    q->sq[q->sq_tail] = *c;
    q->sq_tail = (uint16_t)((q->sq_tail + 1) % QDEPTH);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    doorbell(q->id, false, q->sq_tail);
    for (uint64_t spins = 0; spins < 2000000000ull; spins++) {
        volatile struct cqe *e = &q->cq[q->cq_head];
        if ((e->status & 1) != q->phase) {
            cpu_pause();
            continue;
        }
        uint16_t cid = e->cid, status = (uint16_t)(e->status >> 1);
        q->cq_head = (uint16_t)((q->cq_head + 1) % QDEPTH);
        if (q->cq_head == 0)
            q->phase ^= 1;
        doorbell(q->id, true, q->cq_head);
        if (cid == 0xFEED)
            return status ? -1 : 0;
    }
    return -1;
}

static int panic_submit(struct sqe *c) { return poll_submit(&ioq[0], c); }

static void queue_reset(struct queue *q);

/* 2.0c: the crash dump while a user-space driver had the controller
 * (core/udrv.c, from the panic path: interrupts off, other CPUs stopped).
 * Reset, then the admin queue and I/O queue pair 1 again in the kernel's
 * own memory, polled (no interrupt on the completion queue). */
static int nvme_panic_takeover(void)
{
    if (!nioq || !pbuf)
        return -1;
    w32(REG_CC, 0);
    for (uint64_t i = 0; i < 2000000000ull && (r32(REG_CSTS) & 1); i++)
        cpu_pause();
    queue_reset(&adminq);
    queue_reset(&ioq[0]);
    w32(REG_AQA, (QDEPTH - 1) << 16 | (QDEPTH - 1));
    w64(REG_ASQ, adminq.sq_dma);
    w64(REG_ACQ, adminq.cq_dma);
    w32(REG_CC, (6u << 16) | (4u << 20) | 1u);
    for (uint64_t i = 0; i < 2000000000ull && !(r32(REG_CSTS) & 1); i++)
        cpu_pause();
    if (!(r32(REG_CSTS) & 1))
        return -1;
    struct queue *q = &ioq[0];
    struct sqe c;
    memset(&c, 0, sizeof c);
    c.cdw0 = 0x05; /* create I/O CQ, physically contiguous, no interrupts */
    c.prp1 = q->cq_dma;
    c.cdw10 = (QDEPTH - 1) << 16 | (uint32_t)q->id;
    c.cdw11 = 1;
    if (poll_submit(&adminq, &c))
        return -1;
    memset(&c, 0, sizeof c);
    c.cdw0 = 0x01; /* create I/O SQ on it */
    c.prp1 = q->sq_dma;
    c.cdw10 = (QDEPTH - 1) << 16 | (uint32_t)q->id;
    c.cdw11 = (uint32_t)q->id << 16 | 1;
    return poll_submit(&adminq, &c);
}

static int nvme_panic_write(struct blkdev *d, uint64_t lba, uint32_t count, const void *in)
{
    UNUSED(d);
    if (!pbuf || !nioq)
        return -1;
    struct sqe c;
    memset(&c, 0, sizeof c);
    c.nsid = nsid;
    if (count == 0) {
        c.cdw0 = 0x00; /* flush */
        return panic_submit(&c);
    }
    if (count > MAX_PAGES * 8 || count > max_pages * 8)
        return -1;
    memcpy(pbuf, in, count * 512u);
    uint32_t pages = (count * 512 + 4095) / 4096;
    c.cdw0 = 0x01;
    c.prp1 = pbuf_dma;
    if (pages == 2) {
        c.prp2 = pbuf_dma + 4096;
    } else if (pages > 2) {
        for (uint32_t i = 1; i < pages; i++)
            pprp[i - 1] = pbuf_dma + (uint64_t)i * 4096;
        c.prp2 = pprp_dma;
    }
    c.cdw10 = (uint32_t)lba;
    c.cdw11 = (uint32_t)(lba >> 32);
    c.cdw12 = count - 1;
    return panic_submit(&c);
}

static const struct blk_ops ops = { nvme_read, nvme_write, nvme_flush, nvme_panic_write, NULL };

static bool wait_rdy(bool want, uint32_t timeout_ms)
{
    uint64_t dl = time_ms() + timeout_ms;
    while (((r32(REG_CSTS) & 1) != 0) != want) {
        if (r32(REG_CSTS) & 2) {
            klog("nvme: controller fatal status");
            return false;
        }
        if (time_ms() > dl)
            return false;
        cpu_pause();
    }
    return true;
}

static void copy_str(char *out, const uint8_t *in, int n, size_t cap)
{
    int k = 0;
    for (int i = 0; i < n && (size_t)k + 1 < cap; i++)
        out[k++] = (in[i] >= 32 && in[i] < 127) ? (char)in[i] : ' ';
    while (k && out[k - 1] == ' ')
        k--;
    out[k] = 0;
}

/* 1.4 S3: flush and a normal shutdown notification (CC.SHN) before
 * sleep; on resume the controller is enabled again with the same queue
 * memory, emptied, and the I/O queue pairs are created again. */
static void queue_reset(struct queue *q)
{
    memset(q->sq, 0, 4096);
    memset((void *)q->cq, 0, 4096);
    q->sq_tail = q->cq_head = 0;
    q->phase = 1;
}

static int nvme_suspend(void)
{
    if (!nioq)
        return 0;
    struct sqe c;
    memset(&c, 0, sizeof c);
    c.nsid = nsid;
    submit(&ioq[0], &c, NULL); /* Flush */
    w32(REG_CC, (r32(REG_CC) & ~(3u << 14)) | (1u << 14)); /* SHN = normal */
    uint64_t dl = time_ms() + to_ms_saved;
    while (((r32(REG_CSTS) >> 2) & 3) != 2 && time_ms() < dl)
        cpu_pause();
    if (((r32(REG_CSTS) >> 2) & 3) != 2)
        klog("nvme: shutdown notification not completed before suspend");
    return 0;
}

static int nvme_resume(void)
{
    if (!nioq)
        return 0;
    w32(REG_CC, 0);
    if (!wait_rdy(false, to_ms_saved))
        return AE_IO;
    queue_reset(&adminq);
    for (int i = 0; i < nioq; i++)
        queue_reset(&ioq[i]);
    w32(REG_AQA, (QDEPTH - 1) << 16 | (QDEPTH - 1));
    w64(REG_ASQ, adminq.sq_dma);
    w64(REG_ACQ, adminq.cq_dma);
    if (irq.mode != PCI_IRQ_MSIX) {
        w32(REG_INTMS, 0xFFFFFFFFu);
        w32(REG_INTMC, 1);
    }
    w32(REG_CC, (6u << 16) | (4u << 20) | 1u);
    if (!wait_rdy(true, to_ms_saved)) {
        klog("nvme: controller did not become ready after resume");
        return AE_IO;
    }
    uint32_t got = 0;
    admin(0x09, 0, 0, 0x07, (NIOQ - 1) | (NIOQ - 1) << 16, &got);
    for (int i = 0; i < nioq; i++) {
        struct queue *q = &ioq[i];
        if (admin(0x05, 0, q->cq_dma, (QDEPTH - 1) << 16 | (uint32_t)q->id, (uint32_t)q->vec << 16 | 3, NULL) ||
            admin(0x01, 0, q->sq_dma, (QDEPTH - 1) << 16 | (uint32_t)q->id, (uint32_t)q->id << 16 | 1, NULL)) {
            klog("nvme: I/O queue pair %d not recreated after resume", q->id);
            return AE_IO;
        }
    }
    return 0;
}

void nvme_init(void)
{
    const struct pci_dev *d = pci_find_class(0x01, 0x08, 0x02, 0);
    if (!d)
        return;
    pdev = d;
    pci_enable_mmio(d);
    uint64_t size;
    regs = pci_map_bar(d, 0, &size);
    if (!regs || size < 0x2000) {
        klog("nvme: BAR0 unusable");
        return;
    }
    uint64_t cap = (uint64_t)r32(REG_CAP) | (uint64_t)r32(REG_CAP + 4) << 32;
    uint32_t mqes = (uint32_t)(cap & 0xFFFF) + 1;
    dstrd = (uint32_t)(cap >> 32) & 0xF;
    uint32_t to_ms = (uint32_t)((cap >> 24) & 0xFF) * 500 + 500;
    to_ms_saved = to_ms;
    uint32_t mpsmin = (uint32_t)(cap >> 48) & 0xF;
    if (mqes < QDEPTH || mpsmin != 0 || !((cap >> 37) & 1)) {
        klog("nvme: unsupported controller (MQES %u, MPSMIN %u, CSS %llx)", mqes, mpsmin,
             (unsigned long long)((cap >> 37) & 0xFF));
        return;
    }
    /* Reset */
    w32(REG_CC, r32(REG_CC) & ~1u);
    if (!wait_rdy(false, to_ms)) {
        klog("nvme: controller did not stop");
        return;
    }
    if (!alloc_queue(&adminq, 0, 0))
        return;
    buf = dma_alloc(pdev, MAX_PAGES, &buf_dma);
    prplist = dma_alloc(pdev, 1, &prplist_dma);
    if (!buf || !prplist)
        return;
    pbuf = dma_alloc(pdev, MAX_PAGES, &pbuf_dma); /* 1.8 crash dumps; optional */
    pprp = dma_alloc(pdev, 1, &pprp_dma);
    if (!pprp)
        pbuf = NULL;
    w32(REG_AQA, (QDEPTH - 1) << 16 | (QDEPTH - 1));
    w64(REG_ASQ, adminq.sq_dma);
    w64(REG_ACQ, adminq.cq_dma);
    pci_irq_setup(d, 1 + NIOQ, on_irq, NULL, &irq);
    if (irq.mode != PCI_IRQ_MSIX) { /* INTMS/INTMC are not used with MSI-X */
        w32(REG_INTMS, 0xFFFFFFFFu);
        w32(REG_INTMC, 1); /* MSI/INTx: vector 0 */
    }
    w32(REG_CC, (6u << 16) | (4u << 20) | 1u); /* IOSQES 64 B, IOCQES 16 B, MPS 4 KiB, NVM set, enable */
    if (!wait_rdy(true, to_ms)) {
        klog("nvme: controller did not become ready");
        return;
    }
    uint32_t vs = r32(REG_VS);
    /* Identify controller */
    if (admin(0x06, 0, buf_dma, 1, 0, NULL)) {
        klog("nvme: Identify Controller failed");
        return;
    }
    char model[41], serial[21];
    copy_str(serial, buf + 4, 20, sizeof serial);
    copy_str(model, buf + 24, 40, sizeof model);
    uint8_t mdts = buf[77];
    vwc = buf[525] & 1;
    if (mdts && (1u << mdts) < max_pages)
        max_pages = 1u << mdts;
    uint32_t nn = (uint32_t)buf[516] | (uint32_t)buf[517] << 8 | (uint32_t)buf[518] << 16 | (uint32_t)buf[519] << 24;
    /* Identify namespace 1 */
    if (nn < 1 || admin(0x06, nsid, buf_dma, 0, 0, NULL)) {
        klog("nvme: no namespace 1");
        return;
    }
    uint64_t nsze;
    memcpy(&nsze, buf, 8);
    uint8_t flbas = buf[26] & 0xF;
    uint32_t lbaf;
    memcpy(&lbaf, buf + 128 + 4 * flbas, 4);
    uint32_t lbads = (lbaf >> 16) & 0xFF;
    if (lbads != 9) {
        klog("nvme: namespace 1 uses %u-byte blocks; only 512 is supported", 1u << lbads);
        return;
    }
    /* Number of queues, then the I/O queue pairs. */
    uint32_t got = 0;
    admin(0x09, 0, 0, 0x07, (NIOQ - 1) | (NIOQ - 1) << 16, &got);
    int want = MIN((int)(got & 0xFFFF) + 1, MIN((int)(got >> 16) + 1, NIOQ));
    if (want < 1)
        want = 1;
    for (int i = 0; i < want; i++) {
        struct queue *q = &ioq[i];
        int vec = irq.mode == PCI_IRQ_MSIX && irq.nvec > 1 + i ? 1 + i : 0;
        if (!alloc_queue(q, 1 + i, vec))
            return;
        /* Create I/O CQ: physically contiguous, interrupts enabled. */
        if (admin(0x05, 0, q->cq_dma, (QDEPTH - 1) << 16 | (uint32_t)q->id, (uint32_t)vec << 16 | 3, NULL) ||
            admin(0x01, 0, q->sq_dma, (QDEPTH - 1) << 16 | (uint32_t)q->id, (uint32_t)q->id << 16 | 1, NULL)) {
            klog("nvme: creating I/O queue pair %d failed", q->id);
            if (i == 0)
                return;
            break;
        }
        nioq++;
    }
    str_copy(bd.name, "nvme0", sizeof bd.name);
    str_copy(bd.model, model, sizeof bd.model);
    bd.sectors = nsze;
    bd.max_sectors = max_pages * 8;
    bd.ops = &ops;
    klog("nvme: %04x:%04x NVMe %u.%u \"%s\" serial \"%s\", %llu MiB, %d I/O queue pair(s), irq %s (%d vectors), "
         "max %u KiB/command", d->vendor, d->device, vs >> 16, (vs >> 8) & 0xFF, model, serial,
         (unsigned long long)(nsze / 2048), nioq, pci_irq_mode_name(irq.mode), irq.nvec, max_pages * 4);
    blkdev_register(&bd);
    static const struct devpm_ops pm = { "nvme", 20, nvme_suspend, nvme_resume };
    devpm_register(&pm);
    /* 2.0c: offered to a user-space driver; taking it back is the resume path. */
    static const struct udrv_kops kops = { nvme_resume, nvme_panic_takeover };
    udrv_register_blk("nvme0", d, &irq, &kops, &bd);
}

bool nvme_present(void) { return nioq > 0; }

void nvme_stats(struct nvme_stats *s)
{
    s->mode = irq.mode;
    s->nvec = irq.nvec;
    s->nioq = nioq;
    s->admin_cmds = adminq.cmds;
    s->io_cmds[0] = ioq[0].cmds;
    s->io_cmds[1] = ioq[1].cmds;
    for (int i = 0; i < PCI_IRQ_MAXVEC; i++)
        s->irqs[i] = irq.count[i];
    s->irq_waits = irq_waits;
    s->irq_missed = irq_missed;
    s->prp_list_cmds = prp_list_cmds;
    s->flushes = flush_cmds;
    s->flush_errors = flush_errors;
    s->vwc = vwc;
}
