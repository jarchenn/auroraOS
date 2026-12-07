/* 2.0c: real devices driven by user-space processes (core/udrv.h,
 * docs/drivers.md, decisions D-2.0c-*). Runs under the BKL; udrv_irq runs
 * in interrupt context.
 *
 * Life of a device:
 *   KERNEL  the in-kernel driver serves it (boot, fallback)
 *   USER    bound to a driver process (claim: first thing it derives);
 *           the kernel's client (block layer / network stack) talks to it
 *           through the request ring (core/drv_ring.c)
 *   WAITING its driver died or was revoked; requests are kept and replayed
 *           to the next driver, or the device goes back to KERNEL when no
 *           driver comes within NODRV_TIMEOUT_MS or the supervisor asks
 *   IDLE    a raw (test) device nobody drives */
#include "core/udrv.h"
#include "core/hdev.h"
#include "core/drv_ring.h"
#include "core/file.h"
#include "core/process.h"
#include "core/sched.h"
#include "core/spinlock.h"
#include "core/boot.h"
#include "core/time.h"
#include "core/log.h"
#include "core/users.h"
#include "core/devnode.h"
#include "drivers/blkdev.h"
#include "drivers/dma.h"
#include "drivers/pci.h"
#include "net/netdev.h"
#include "memory/uvm.h"
#include "memory/physical.h"
#include "arch/x86_64/io.h"
#include "arch/cpu.h"
#include "kalloc.h"
#include "kerr.h"
#include "lib.h"

#define UDRV_MAX 4
#define BLK_SLOTS 4u
#define BLK_SLOT_SIZE (64u * 1024u) /* = the in-kernel NVMe driver's 64 KiB per command */
#define NET_SLOTS 64u
#define NET_SLOT_SIZE 2048u
#define NET_RECV 32u               /* receive buffers kept posted (32 slots for sends) */
#define REQ_TIMEOUT_MS 30000       /* = the in-kernel NVMe command timeout */
#define NODRV_TIMEOUT_MS 15000     /* a waiting device goes back to the kernel driver */
#define MMIO_MAX (16ull << 20)

struct udrv {
    struct hdev hd;
    char name[16];
    int kind;
    int state;
    const struct pci_dev *pci;
    struct pci_irq *pirq;      /* the kernel driver's vectors (forwarded while bound) */
    pci_irq_fn kfn;
    void *kctx;
    int nvec;                  /* forwarded vectors (MSI-X/MSI), 0 otherwise */
    const struct udrv_kops *k; /* NULL: no in-kernel driver */
    struct dma_domain *kdom;   /* the in-kernel driver's domain */
    struct process *owner;
    int owner_pid;
    struct shm_obj *ring;      /* the bound ring (our reference) */
    struct drv_core core;
    uint64_t detached_at;
    uint64_t bound_at;
    uint16_t pio_base;
    uint32_t pio_size;
    uint64_t mmio_size[HDEV_MAX_MMIO];
    uint64_t binds, crashes, fallbacks, faults, irqs, requests;
    uint32_t test_crash;
    bool test_sticky; /* every later driver too ("crash NAME N always") */
    /* block client */
    struct blkdev *bd;
    const struct blk_ops *kblk;
    const void *slot_buf[DRV_MAX_SLOTS];
    /* network client */
    struct netdev kdev;
    uint8_t mac[6];
    uint32_t nrecv, nsend;
    /* edu0 (test builds): pages the device was never granted */
    phys_addr_t victim[8];
    int nvictim;
};

static struct udrv devs[UDRV_MAX];
static int ndevs;
static int user_mode = -1; /* boot option drivers=kernel|user (default user) */

static bool offered(void)
{
    if (user_mode < 0) {
        const char *v = boot_option("drivers");
        user_mode = !(v && !strcmp(v, "kernel"));
    }
    return user_mode;
}

/* D-INT-9: virtio-net stays with the in-kernel driver unless netdrv=user
 * (vnetd receives ~95% slower under TCG); drivers=kernel still wins. */
static bool net_offered(void)
{
    if (!offered()) /* first: boot_option() returns one static buffer */
        return false;
    const char *v = boot_option("netdrv");
    return v && !strcmp(v, "user");
}

static const char *state_name(int s)
{
    switch (s) {
    case AURORA_DSTATE_KERNEL: return "kernel";
    case AURORA_DSTATE_USER: return "user";
    case AURORA_DSTATE_WAITING: return "waiting";
    default: return "idle";
    }
}

/* ---- interrupts ------------------------------------------------------------ */

/* Interrupt context: the vector is masked until the driver acknowledges. */
static void udrv_irq(void *ctx, int index)
{
    struct udrv *u = ctx;
    pci_irq_mask(u->pirq, index, true);
    __atomic_add_fetch(&u->irqs, 1, __ATOMIC_RELAXED);
    if (index < u->nvec)
        hirq_raise(&u->hd.irq[index]);
}

static void udrv_unmask(void *ctx, int index)
{
    struct udrv *u = ctx;
    if (u->state == AURORA_DSTATE_USER && index < u->nvec)
        pci_irq_mask(u->pirq, index, false);
}

static void forward_irqs(struct udrv *u, bool on)
{
    if (!u->nvec)
        return;
    for (int i = 0; i < u->nvec; i++)
        pci_irq_mask(u->pirq, i, true);
    __atomic_store_n(&u->pirq->ctx, on ? (void *)u : u->kctx, __ATOMIC_RELEASE);
    __atomic_store_n(&u->pirq->fn, on ? udrv_irq : u->kfn, __ATOMIC_RELEASE);
    for (int i = 0; i < u->nvec; i++)
        pci_irq_mask(u->pirq, i, false);
}

static void bus_master(struct udrv *u, bool on)
{
    uint16_t cmd = pci_read16(u->pci, 4);
    cmd = on ? (uint16_t)(cmd | 7u) : (uint16_t)(cmd & ~4u); /* I/O + memory + bus master / no DMA */
    pci_write16(u->pci, 4, cmd);
}

/* ---- clients: switching between the kernel driver and the ring -------------- */

static const struct blk_ops ub_ops;
static int unet_send(const void *frame, size_t len);
static int unet_poll(void (*cb)(const uint8_t *frame, size_t len));
static void unet_wait(uint64_t ms);
static struct udrv *netu;

static void client_to_user(struct udrv *u)
{
    if (u->kind == AURORA_DRV_BLK)
        u->bd->ops = &ub_ops;
    else if (u->kind == AURORA_DRV_NET)
        net_set_device(&(struct netdev){ "virtio-net (user space)", unet_send, unet_poll, unet_wait });
}

static void client_to_kernel(struct udrv *u)
{
    if (u->kind == AURORA_DRV_BLK) {
        u->bd->ops = u->kblk;
    } else if (u->kind == AURORA_DRV_NET) {
        net_set_device(&u->kdev);
        drv_core_init(&u->core, NET_SLOTS, NET_SLOT_SIZE); /* buffers the kernel driver does not use */
        u->nrecv = u->nsend = 0;
    }
}

/* The in-kernel driver takes the device back (no process bound). */
static int rebind_kernel(struct udrv *u, const char *why)
{
    if (u->owner || !u->k)
        return AE_BUSY;
    if (u->state == AURORA_DSTATE_KERNEL)
        return 0;
    if (u->kdom && dma_domain_attach(u->kdom, u->pci) != DMA_OK)
        klog("drv: %s: cannot give the device its kernel DMA domain back", u->name);
    bus_master(u, true);
    forward_irqs(u, false);
    int r = u->k->rebind();
    if (r) {
        klog("drv: %s: the in-kernel driver could not take the device back (%d)", u->name, r);
        bus_master(u, false);
        return r;
    }
    client_to_kernel(u);
    u->state = AURORA_DSTATE_KERNEL;
    u->fallbacks++;
    klog("drv: %s: back to the in-kernel driver (%s)", u->name, why);
    TEST_EVENT("DRV_FALLBACK name=%s why=%s", u->name, why);
    sched_wake_all(u);
    return 0;
}

/* ---- binding and revocation --------------------------------------------------- */

static bool region_of(struct udrv *u, struct hbind *b, const struct shm_obj *o)
{
    for (int i = 0; i < u->hd.nmmio; i++)
        if (u->hd.mmio[i] == o)
            return true;
    return b && o->priv == b && (o->hflags & AURORA_HINFO_DMA); /* DMA buffers and the ring */
}

/* Takes the device away from its driver at once: no more DMA or interrupts,
 * no mappings of its registers, buffers or ring left in the process, and
 * requests kept for the next driver. The process itself is killed when
 * `kill` (it lost its device); on exit it is dying anyway. */
static void revoke(struct udrv *u, const char *why, bool kill)
{
    struct process *p = u->owner;
    if (!p)
        return;
    bus_master(u, false);
    if (u->nvec)
        for (int i = 0; i < u->nvec; i++)
            pci_irq_mask(u->pirq, i, true);
    struct hbind *b = u->hd.bind;
    for (int i = 0; i < p->mm.nvma;) {
        struct vma *v = &p->mm.vma[i];
        if (v->kind == VMA_SHARED && region_of(u, b, v->shm)) {
            mm_unmap(&p->mm, v->start, v->end - v->start);
            i = 0;
        } else {
            i++;
        }
    }
    int kept = 0;
    for (uint32_t i = 0; i < u->core.entries; i++)
        kept += u->core.s[i].state == DRQ_POSTED && u->core.s[i].op != AURORA_DRV_OP_SEND;
    int dropped = drv_detach(&u->core);
    if (u->ring) {
        shm_put(u->ring);
        u->ring = NULL;
    }
    dma_domain_detach(u->pci);
    u->hd.bind = NULL;
    if (b) {
        b->ended = true;
        hbind_put(b);
    }
    for (int i = 0; i < u->nvictim; i++) { /* edu0 tests: did the device reach a page never granted? */
        TEST_EVENT("DRV_VICTIM name=%s phys=%llx value=%02x", u->name, (unsigned long long)u->victim[i],
                   *(volatile uint8_t *)phys_to_virt(u->victim[i]));
        pmm_free_page(u->victim[i]);
    }
    u->nvictim = 0;
    u->owner = NULL;
    u->state = u->k ? AURORA_DSTATE_WAITING : AURORA_DSTATE_IDLE;
    u->detached_at = time_ms();
    u->crashes++;
    klog("drv: %s: driver pid %d %s; %d request(s) kept for the next driver, %d dropped", u->name, u->owner_pid, why,
         kept, dropped);
    TEST_EVENT("DRV_REVOKE name=%s pid=%d why=%s kept=%d dropped=%d", u->name, u->owner_pid, why, kept, dropped);
    if (kill)
        signal_send(p, AURORA_SIGKILL);
    sched_wake_all(u);
}

static void on_fault(void *ctx, const struct dma_fault *f)
{
    struct udrv *u = ctx;
    u->faults++;
    /* Faults are logged asynchronously: one from a driver already gone
     * (before this binding) must not revoke its successor. */
    if (!u->owner || f->time_ms < u->bound_at)
        return;
    klog("drv: %s: IOMMU fault (%s at %llx) by the device of driver pid %d: revoking it", u->name,
         f->write ? "write" : "read", (unsigned long long)f->addr, u->owner_pid);
    TEST_EVENT("DRV_FAULT name=%s pid=%d addr=%llx write=%d", u->name, u->owner_pid, (unsigned long long)f->addr,
               f->write ? 1 : 0);
    revoke(u, "made the device DMA outside its grants", true);
}

/* Set from udrv_suspend() until suspend_enter() returns: a driver that was
 * stopped for suspend (its SIGKILL still pending) or one the supervisor
 * just started must not take the device back while the in-kernel driver
 * suspends it (final integration: nvmed re-bound after the revoke, and the
 * kernel's NVMe suspend and resume then timed out, power-iommu cycle 17). */
static bool suspending;

static int claim(struct hdev *hd, struct process *p)
{
    struct udrv *u = hd->priv;
    if (u->owner == p)
        return 0;
    if (u->owner || suspending)
        return AE_BUSY;
    struct hbind *b = kzalloc(sizeof *b);
    if (!b)
        return AE_NOMEM;
    char nm[32];
    k_snprintf(nm, sizeof nm, "%s pid %d", u->name, p->pid);
    b->dom = dma_domain_create_for(u->pci, nm); /* D-2.0c-3: one domain per driver process */
    if (!b->dom) {
        kfree(b);
        return AE_NOMEM;
    }
    b->d = hd;
    b->refs = 1;
    if (u->state == AURORA_DSTATE_KERNEL)
        client_to_user(u); /* the in-kernel driver lets go: nothing is in flight (requests are synchronous) */
    bus_master(u, false);
    if (dma_domain_attach(b->dom, u->pci) != DMA_OK) {
        klog("drv: %s: no IOMMU unit covers the device; not binding it", u->name);
        dma_domain_destroy(b->dom);
        kfree(b);
        if (u->state == AURORA_DSTATE_KERNEL)
            client_to_kernel(u);
        bus_master(u, true);
        return AE_IO;
    }
    dma_domain_set_fault_handler(b->dom, on_fault, u);
    hd->bind = b;
    u->owner = p;
    u->owner_pid = p->pid;
    u->bound_at = time_ms();
    p->drv_gate = true;
    u->state = AURORA_DSTATE_USER;
    u->binds++;
    if (!u->test_sticky)
        u->test_crash = 0; /* a crash test applies to one driver */
    forward_irqs(u, true);
    bus_master(u, true);
    klog("drv: %s bound to %s (pid %d), DMA domain \"%s\"%s", u->name, p->name, p->pid, nm,
         dma_remapping() ? " (IOMMU)" : " (no IOMMU: not confined)");
    TEST_EVENT("DRV_BIND name=%s pid=%d binds=%llu", u->name, p->pid, (unsigned long long)u->binds);
    return 0;
}

void udrv_process_exit(struct process *p)
{
    for (int i = 0; i < ndevs; i++)
        if (devs[i].owner == p)
            revoke(&devs[i], "exited", false);
}

void udrv_suspend(void)
{
    suspending = true;
    for (int i = 0; i < ndevs; i++) {
        struct udrv *u = &devs[i];
        if (!u->k || u->state == AURORA_DSTATE_KERNEL)
            continue;
        revoke(u, "stopped for suspend", true);
        rebind_kernel(u, "suspend");
    }
}

void udrv_suspend_end(void) { suspending = false; }

/* ---- the ring --------------------------------------------------------------- */

static void ring_release(struct shm_obj *o)
{
    struct hbind *b = o->priv;
    dma_unmap(b->dom, o->dma_addr, o->npages * PAGE_SIZE);
    hbind_put(b);
}

static void refill(void *ctx, int slot)
{
    struct udrv *u = ctx;
    if (u->core.s[slot].op == AURORA_DRV_OP_WRITE)
        memcpy(drv_slot_data(&u->core, slot), u->slot_buf[slot], u->core.s[slot].len);
}

static void post_recv(struct udrv *u);

static int ring_create(struct udrv *u)
{
    struct hbind *b = u->hd.bind;
    uint64_t bytes = drv_ring_bytes(u->core.entries, u->core.slot_size);
    uint64_t n = bytes / PAGE_SIZE;
    struct shm_obj *o = kzalloc(sizeof *o);
    phys_addr_t *pages = kzalloc(n * sizeof *pages);
    phys_addr_t pa = o && pages ? pmm_alloc_contig(n) : 0;
    dma_addr_t da = 0;
    if (pa && dma_map(b->dom, pa, bytes, DMA_BIDIRECTIONAL, &da) != DMA_OK) {
        for (uint64_t i = 0; i < n; i++)
            pmm_free_page(pa + i * PAGE_SIZE);
        pa = 0;
    }
    if (!pa) {
        kfree(pages);
        kfree(o);
        return AE_NOMEM;
    }
    for (uint64_t i = 0; i < n; i++)
        pages[i] = pa + i * PAGE_SIZE;
    o->pages = pages;
    o->npages = n;
    o->refs = 1; /* ours, while bound */
    o->nofork = true;
    o->hflags = AURORA_HINFO_DMA;
    o->dma_addr = da;
    o->release = ring_release;
    o->priv = b;
    b->refs++;
    u->ring = o;
    struct aurora_drv_ring *h = phys_to_virt(pa);
    int replayed = drv_attach(&u->core, h, (uint32_t)u->kind, da + DRV_HDR_SIZE, u->binds, refill, u);
    if (u->kind == AURORA_DRV_BLK) {
        h->sectors = u->bd->sectors;
        h->max_sectors = BLK_SLOT_SIZE / 512;
    } else {
        h->mtu = NET_MTU;
        memcpy(h->mac, u->mac, 6);
        post_recv(u);
    }
#ifdef AURORA_TEST
    h->test_crash = u->test_crash;
#endif
    if (replayed)
        klog("drv: %s: %d request(s) replayed to driver pid %d", u->name, replayed, u->owner_pid);
    TEST_EVENT("DRV_RING name=%s pid=%d replayed=%d", u->name, u->owner_pid, replayed);
    hirq_raise(&u->hd.irq[u->nvec]);
    sched_wake_all(u);
    return 0;
}

/* ---- block client ------------------------------------------------------------ */

static int kernel_blk(struct udrv *u, int op, uint64_t lba, uint32_t count, void *buf)
{
    if (op == AURORA_DRV_OP_FLUSH)
        return u->kblk->flush ? u->kblk->flush(u->bd) : 0;
    return op == AURORA_DRV_OP_WRITE ? u->kblk->write(u->bd, lba, count, buf) : u->kblk->read(u->bd, lba, count, buf);
}

/* One synchronous request through the ring. The caller holds the BKL in
 * the middle of something (PFS, the VFS), so the BKL gate is closed while
 * this waits: only the driver and its supervisor run kernel code. */
static int ub_io(struct blkdev *d, int op, uint64_t lba, uint32_t count, void *buf)
{
    struct udrv *u = d->priv;
    if (count > BLK_SLOT_SIZE / 512)
        return -1;
    bool gate = bkl_gate_begin();
    int slot = -1, r = -1;
    uint64_t seq = 0, since = 0;
    u->requests++;
    for (;;) {
        sched_set_wait(u); /* a kick from here on makes the block below return at once */
        if (u->state == AURORA_DSTATE_KERNEL) {
            if (slot >= 0)
                drv_slot_free(&u->core, slot);
            r = kernel_blk(u, op, lba, count, buf);
            break;
        }
        if (slot < 0) {
            slot = drv_slot_alloc(&u->core);
            if (slot >= 0) {
                u->slot_buf[slot] = buf;
                uint32_t len = count * 512u;
                if (op == AURORA_DRV_OP_WRITE && drv_bound(&u->core))
                    memcpy(drv_slot_data(&u->core, slot), buf, len);
                drv_post(&u->core, slot, (uint16_t)op, lba, count, len);
                if (drv_bound(&u->core))
                    hirq_raise(&u->hd.irq[u->nvec]);
            }
        }
        if (slot >= 0 && drv_bound(&u->core)) {
            if (drv_reap(&u->core) < 0) {
                revoke(u, "published an impossible completion index", true);
                continue;
            }
            if (drv_slot_state(&u->core, slot) == DRQ_DONE) {
                r = u->core.s[slot].res ? -1 : 0;
                if (!r && op == AURORA_DRV_OP_READ)
                    memcpy(buf, drv_slot_data(&u->core, slot), count * 512u);
                drv_slot_free(&u->core, slot);
                break;
            }
            if (u->core.s[slot].seq != seq) { /* (re)published: its timeout starts now */
                seq = u->core.s[slot].seq;
                since = time_ms();
            }
            if (time_ms() - since > REQ_TIMEOUT_MS) {
                klog("drv: %s: request %d timed out", u->name, op);
                revoke(u, "did not complete a request within 30 s", true);
                continue;
            }
        } else if (!u->owner && time_ms() - u->detached_at > NODRV_TIMEOUT_MS) {
            if (rebind_kernel(u, "no driver within 15 s")) {
                if (slot >= 0)
                    drv_slot_free(&u->core, slot);
                break; /* nothing can serve it */
            }
            continue;
        }
        uint64_t f = irq_save();
        sched_block(10);
        irq_restore(f);
    }
    sched_set_wait(NULL);
    if (gate)
        bkl_gate_end();
    return r;
}

static int ub_read(struct blkdev *d, uint64_t lba, uint32_t count, void *buf)
{
    return ub_io(d, AURORA_DRV_OP_READ, lba, count, buf);
}
static int ub_write(struct blkdev *d, uint64_t lba, uint32_t count, const void *buf)
{
    return ub_io(d, AURORA_DRV_OP_WRITE, lba, count, (void *)buf);
}
static int ub_flush(struct blkdev *d) { return ub_io(d, AURORA_DRV_OP_FLUSH, 0, 0, NULL); }
/* 1.8 crash dumps (panic path: interrupts off, the driver process never
 * runs again): the in-kernel driver takes the device back, polled
 * (D-2.0c-9). Best effort, like the dump itself. */
static int ub_panic_write(struct blkdev *d, uint64_t lba, uint32_t count, const void *buf)
{
    struct udrv *u = d->priv;
    static bool taken;
    if (!u->kblk->panic_write || !u->k->panic_takeover)
        return -1;
    if (!taken) {
        if (u->kdom && dma_remapping())
            dma_domain_attach(u->kdom, u->pci); /* the kernel's queues and dump buffer are mapped there */
        bus_master(u, true);
        if (u->k->panic_takeover())
            return -1;
        taken = true;
    }
    return u->kblk->panic_write(d, lba, count, buf);
}

static const struct blk_ops ub_ops = { ub_read, ub_write, ub_flush, ub_panic_write, NULL };

/* ---- network client ----------------------------------------------------------- */

static void post_recv(struct udrv *u)
{
    bool any = false;
    int s;
    while (drv_bound(&u->core) && u->nrecv < NET_RECV && (s = drv_slot_alloc(&u->core)) >= 0) {
        drv_post(&u->core, s, AURORA_DRV_OP_RECV, 0, 0, NET_SLOT_SIZE);
        u->nrecv++;
        any = true;
    }
    if (any)
        hirq_raise(&u->hd.irq[u->nvec]);
}

/* Completed sends free their slot; received frames go to cb (NULL: leave
 * them for the next poll). Returns frames delivered. */
static int net_reap(struct udrv *u, void (*cb)(const uint8_t *, size_t))
{
    if (drv_reap(&u->core) < 0)
        revoke(u, "published an impossible completion index", true);
    int n = 0;
    for (uint32_t i = 0; i < u->core.entries; i++) {
        struct drv_slot *s = &u->core.s[i];
        if (s->state != DRQ_DONE)
            continue;
        if (s->op == AURORA_DRV_OP_SEND) {
            drv_slot_free(&u->core, (int)i);
            u->nsend--;
        } else if (cb) {
            const uint8_t *data = drv_slot_data(&u->core, (int)i);
            if (!s->res && data) {
                cb(data, s->len);
                n++;
            }
            drv_slot_free(&u->core, (int)i);
            u->nrecv--;
        }
    }
    if (cb)
        post_recv(u);
    return n;
}

static int unet_send(const void *frame, size_t len)
{
    struct udrv *u = netu;
    if (u->state == AURORA_DSTATE_KERNEL)
        return u->kdev.send(frame, len);
    if (!drv_bound(&u->core) || len > NET_SLOT_SIZE || len < 14)
        return -1; /* no driver: dropped (TCP retransmits) */
    net_reap(u, NULL);
    int s = u->nsend < NET_SLOTS - NET_RECV ? drv_slot_alloc(&u->core) : -1;
    if (s < 0)
        return -1;
    uint8_t *data = drv_slot_data(&u->core, s);
    memcpy(data, frame, len);
    if (len < 60) { /* pad runt frames, as the in-kernel driver does */
        memset(data + len, 0, 60 - len);
        len = 60;
    }
    drv_post(&u->core, s, AURORA_DRV_OP_SEND, 0, 0, (uint32_t)len);
    u->nsend++;
    hirq_raise(&u->hd.irq[u->nvec]);
    return 0;
}

static int unet_poll(void (*cb)(const uint8_t *frame, size_t len))
{
    struct udrv *u = netu;
    if (u->state == AURORA_DSTATE_KERNEL)
        return u->kdev.poll(cb);
    if (!u->owner && time_ms() - u->detached_at > NODRV_TIMEOUT_MS) {
        if (!rebind_kernel(u, "no driver within 15 s"))
            return u->kdev.poll(cb);
        u->detached_at = time_ms(); /* try again later */
    }
    return net_reap(u, cb);
}

static void unet_wait(uint64_t ms)
{
    struct udrv *u = netu;
    if (u->state == AURORA_DSTATE_KERNEL) {
        if (u->kdev.wait)
            u->kdev.wait(ms);
        else
            sched_sleep_ms(ms);
        return;
    }
    /* A kick ends the wait early; one that came while the stack was busy
     * must not be lost (the frames would wait a whole extra period). */
    sched_set_wait(u);
    if (drv_bound(&u->core) && __atomic_load_n(&u->core.hdr->cpl_tail, __ATOMIC_ACQUIRE) != u->core.cpl_head) {
        sched_set_wait(NULL);
        return;
    }
    uint64_t f = irq_save();
    sched_block(ms);
    irq_restore(f);
}

/* ---- registration ---------------------------------------------------------------- */

static struct udrv *add(const char *name, int kind, const struct pci_dev *pci, struct pci_irq *irq,
                        const struct udrv_kops *k)
{
    if (!offered() || ndevs >= UDRV_MAX || !pci)
        return NULL;
    struct udrv *u = &devs[ndevs];
    memset(u, 0, sizeof *u);
    str_copy(u->name, name, sizeof u->name);
    u->kind = kind;
    u->pci = pci;
    u->k = k;
    u->state = k ? AURORA_DSTATE_KERNEL : AURORA_DSTATE_IDLE;
    u->kdom = k ? dma_domain_of(pci) : NULL;
    if (irq && (irq->mode == PCI_IRQ_MSIX || irq->mode == PCI_IRQ_MSI)) {
        u->pirq = irq;
        u->kfn = irq->fn;
        u->kctx = irq->ctx;
        u->nvec = irq->nvec;
    }
    for (int i = 0; i < 6 && u->hd.nmmio < HDEV_MAX_MMIO; i++) {
        uint64_t base, size;
        bool io;
        uint32_t lo = pci_read32(pci, (uint8_t)(0x10 + 4 * i));
        bool is64 = !(lo & 1) && ((lo >> 1) & 3) == 2;
        bool ok = pci_bar_info(pci, i, &base, &size, &io);
        if (is64)
            i++; /* the next index is its upper half */
        if (!ok)
            continue;
        if (io) {
            if (!u->pio_size) {
                u->pio_base = (uint16_t)base;
                u->pio_size = (uint32_t)size;
            }
            continue;
        }
        if (!size || size > MMIO_MAX || (base & (PAGE_SIZE - 1)))
            continue;
        uint64_t n = ALIGN_UP(size, PAGE_SIZE) / PAGE_SIZE;
        struct shm_obj *o = kzalloc(sizeof *o);
        phys_addr_t *pages = kzalloc(n * sizeof *pages);
        if (!o || !pages) {
            kfree(o);
            kfree(pages);
            break;
        }
        for (uint64_t j = 0; j < n; j++)
            pages[j] = base + j * PAGE_SIZE;
        o->pages = pages;
        o->npages = n;
        o->refs = 1; /* the device's, forever */
        o->devmem = true;
        o->nofork = true;
        o->hflags = AURORA_HINFO_MMIO;
        u->mmio_size[u->hd.nmmio] = size;
        u->hd.mmio[u->hd.nmmio++] = o;
    }
    u->hd.name = u->name;
    u->hd.nirq = kind == AURORA_DRV_RAW ? 0 : u->nvec + 1; /* + the ring doorbell */
    for (int i = 0; i < u->nvec; i++) {
        u->hd.irq[i].unmask = udrv_unmask;
        u->hd.irq[i].ctx = u;
        u->hd.irq[i].index = i;
    }
    u->hd.claim = claim;
    u->hd.priv = u;
    ndevs++;
    return u;
}

void udrv_register_blk(const char *name, const struct pci_dev *pci, struct pci_irq *irq,
                       const struct udrv_kops *k, struct blkdev *bd)
{
    struct udrv *u = add(name, AURORA_DRV_BLK, pci, irq, k);
    if (!u)
        return;
    u->bd = bd;
    u->kblk = bd->ops;
    bd->priv = u;
    drv_core_init(&u->core, BLK_SLOTS, BLK_SLOT_SIZE);
}

void udrv_register_net(const char *name, const struct pci_dev *pci, struct pci_irq *irq,
                       const struct udrv_kops *k, const struct netdev *kernel_dev, const uint8_t mac[6])
{
    struct udrv *u = net_offered() ? add(name, AURORA_DRV_NET, pci, irq, k) : NULL;
    if (!u)
        return;
    u->kdev = *kernel_dev;
    memcpy(u->mac, mac, 6);
    drv_core_init(&u->core, NET_SLOTS, NET_SLOT_SIZE);
    netu = u;
}

void udrv_register_test_devices(void)
{
#ifdef AURORA_TEST
    const struct pci_dev *edu = pci_find(0x1234, 0x11e8);
    if (edu) {
        pci_enable_mmio(edu);
        add("edu0", AURORA_DRV_RAW, edu, NULL, NULL);
    }
#endif
}

struct hdev *udrv_find(const char *name)
{
    for (int i = 0; i < ndevs; i++)
        if (!strcmp(devs[i].name, name))
            return &devs[i].hd;
    return NULL;
}

/* ---- system calls ---------------------------------------------------------------- */

static struct udrv *udrv_of(struct process *p, int h, uint32_t *rights, long *err)
{
    struct hdev *hd = hdev_of_handle(p, h, rights);
    if (!hd) {
        *err = proc_fd_get(p, h) ? AE_INVAL : AE_BADF;
        return NULL;
    }
    if (hd->claim != claim) {
        *err = AE_NOTSUP; /* capstub */
        return NULL;
    }
    return hd->priv;
}

long sys_device_info(struct process *p, int h, uint64_t uinfo)
{
    uint32_t rights;
    long err;
    struct udrv *u = udrv_of(p, h, &rights, &err);
    if (!u)
        return err;
    struct aurora_device_info in;
    memset(&in, 0, sizeof in);
    str_copy(in.name, u->name, sizeof in.name);
    in.vendor = u->pci->vendor;
    in.device = u->pci->device;
    in.bus = u->pci->bus;
    in.dev = u->pci->dev;
    in.fn = u->pci->fn;
    in.class_code = u->pci->class_code;
    in.kind = (uint32_t)u->kind;
    in.state = (uint32_t)u->state;
    in.owner_pid = u->owner ? u->owner_pid : 0;
    in.nmmio = (uint32_t)u->hd.nmmio;
    in.nirq = (uint32_t)u->nvec;
    in.pio_size = u->pio_size;
    in.irq_mode = u->pirq ? (uint32_t)u->pirq->mode : 0;
    in.remapping = dma_remapping() ? 1 : 0;
    for (int i = 0; i < HDEV_MAX_MMIO; i++)
        in.mmio_size[i] = u->mmio_size[i];
    in.binds = u->binds;
    in.crashes = u->crashes;
    in.replayed = u->core.replayed;
    in.dropped = u->core.dropped;
    in.fallbacks = u->fallbacks;
    in.faults = u->faults;
    in.irqs = u->irqs;
    in.requests = u->requests;
    return copy_to_user(p, uinfo, &in, sizeof in);
}

long sys_device_ring(struct process *p, int h, uint64_t flags)
{
    uint32_t rights;
    long err;
    struct udrv *u = udrv_of(p, h, &rights, &err);
    if (!u)
        return err;
    if (flags & ~(uint64_t)AURORA_O_CLOEXEC)
        return AE_INVAL;
    if (u->kind == AURORA_DRV_RAW)
        return AE_NOTSUP;
    int r = claim(&u->hd, p);
    if (r)
        return r;
    if (!u->ring && (r = ring_create(u)))
        return r;
    struct file *f = file_new(FK_SHM, AURORA_O_RDWR);
    if (!f)
        return AE_NOMEM;
    f->shm = u->ring;
    shm_ref(u->ring);
    f->bound = true;
    return hdev_install(p, f, (AURORA_RIGHT_READ | AURORA_RIGHT_WRITE | AURORA_RIGHT_MAP | AURORA_RIGHT_DUP) & rights,
                        flags);
}

long sys_device_pio(struct process *p, int h, uint64_t upio)
{
    uint32_t rights;
    long err;
    struct udrv *u = udrv_of(p, h, &rights, &err);
    if (!u)
        return err;
    struct aurora_pio a;
    if (copy_from_user(p, &a, upio, sizeof a))
        return AE_FAULT;
    if (!u->pio_size)
        return AE_NOTSUP;
    if ((a.width != 1 && a.width != 2 && a.width != 4) || a.write > 1 || a.offset >= u->pio_size ||
        a.width > u->pio_size - a.offset || (a.offset & (a.width - 1)))
        return AE_INVAL;
    int r = claim(&u->hd, p);
    if (r)
        return r;
    uint16_t port = (uint16_t)(u->pio_base + a.offset);
    if (a.write) {
        if (a.width == 1)
            outb(port, (uint8_t)a.value);
        else if (a.width == 2)
            outw(port, (uint16_t)a.value);
        else
            outl(port, a.value);
        return 0;
    }
    return a.width == 1 ? (long)inb(port) : a.width == 2 ? (long)inw(port) : (long)inl(port);
}

long sys_device_ctl(struct process *p, int h, uint64_t op, uint64_t arg)
{
    uint32_t rights;
    long err;
    struct udrv *u = udrv_of(p, h, &rights, &err);
    if (!u)
        return err;
    switch (op) {
    case AURORA_DCTL_KICK:
        if (u->owner != p)
            return AE_PERM;
        sched_wake_all(u);
        return 0;
    case AURORA_DCTL_FALLBACK:
        if (arg)
            return AE_INVAL;
        if (!u->k)
            return AE_NOTSUP;
        return rebind_kernel(u, "asked by the supervisor");
#ifdef AURORA_TEST
    case AURORA_DCTL_TEST_VICTIM: {
        struct aurora_drv_victim v;
        if (u->kind != AURORA_DRV_RAW || u->owner != p)
            return AE_PERM;
        if (copy_from_user(p, &v, arg, sizeof v))
            return AE_FAULT;
        if (v.check) {
            for (int i = 0; i < u->nvictim; i++)
                if (u->victim[i] == v.phys)
                    v.value = *(volatile uint8_t *)phys_to_virt(v.phys);
        } else {
            if (u->nvictim >= 8)
                return AE_BUSY;
            phys_addr_t pa = pmm_alloc_page();
            if (!pa)
                return AE_NOMEM;
            memset(phys_to_virt(pa), (int)(v.fill & 0xFF), PAGE_SIZE);
            u->victim[u->nvictim++] = pa;
            v.phys = pa;
            v.value = v.fill & 0xFF;
        }
        return copy_to_user(p, arg, &v, sizeof v);
    }
#endif
    default:
        return AE_INVAL;
    }
}

long sys_drv_supervise(struct process *p, uint64_t flags)
{
    if (flags)
        return AE_INVAL;
    if (p->uid != 0)
        return AE_PERM;
    int r = users_check_priv(p, "device-open");
    if (r)
        return r;
    p->drv_gate = true;
    klog("drv: %s (pid %d) is the driver supervisor", p->name, p->pid);
    return 0;
}

/* ---- /dev/drivers ----------------------------------------------------------------- */

static long node_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    char t[1536];
    size_t n = (size_t)k_snprintf(t, sizeof t, "drivers mode=%s net=%s gate_waits=%llu\n", offered() ? "user" : "kernel",
                                  net_offered() ? "user" : "kernel", (unsigned long long)g_bkl_gate_waits);
    for (int i = 0; i < ndevs && n < sizeof t - 300; i++) {
        struct udrv *u = &devs[i];
        n += (size_t)k_snprintf(t + n, sizeof t - n,
                                "drv name=%s pci=%02x:%02x.%x kind=%s state=%s pid=%d binds=%llu crashes=%llu replayed=%llu "
                                "dropped=%llu fallbacks=%llu faults=%llu irqs=%llu requests=%llu invalid=%llu "
                                "remapping=%d\n",
                                u->name, u->pci->bus, u->pci->dev, u->pci->fn, u->kind == AURORA_DRV_BLK ? "blk" : u->kind == AURORA_DRV_NET ? "net" : "raw",
                                state_name(u->state), u->owner ? u->owner_pid : 0, (unsigned long long)u->binds,
                                (unsigned long long)u->crashes, (unsigned long long)u->core.replayed,
                                (unsigned long long)u->core.dropped, (unsigned long long)u->fallbacks,
                                (unsigned long long)u->faults, (unsigned long long)u->irqs,
                                (unsigned long long)u->requests, (unsigned long long)u->core.invalid,
                                dma_remapping() ? 1 : 0);
    }
    long r = 0;
    if (pos < n) {
        r = (long)MIN((uint64_t)len, n - pos);
        memcpy(buf, t + pos, (size_t)r);
    }
    return r;
}

/* Test builds: "crash NAME N [always]" asks NAME's bound driver (through
 * its ring header) to crash on its N-th request; "always": every driver
 * after it too (the supervisor's give-up test). N = 0 stops it. */
static long node_write(void *ctx, struct file *f, uint64_t pos, const void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    UNUSED(pos);
#ifdef AURORA_TEST
    char cmd[48];
    size_t n = MIN(len, sizeof cmd - 1);
    memcpy(cmd, buf, n);
    cmd[n] = 0;
    if (!strncmp(cmd, "crash ", 6)) {
        char *name = cmd + 6, *sp = strchr(name, ' ');
        if (!sp)
            return AE_INVAL;
        *sp = 0;
        uint32_t k = 0;
        const char *q = sp + 1;
        for (; *q >= '0' && *q <= '9'; q++)
            k = k * 10 + (uint32_t)(*q - '0');
        for (int i = 0; i < ndevs; i++)
            if (!strcmp(devs[i].name, name)) {
                devs[i].test_crash = k;
                devs[i].test_sticky = k && !strncmp(q, " always", 7);
                if (devs[i].ring)
                    ((struct aurora_drv_ring *)phys_to_virt(devs[i].ring->pages[0]))->test_crash = k;
                return (long)len;
            }
        return AE_NODEV;
    }
#else
    UNUSED(buf);
#endif
    UNUSED(len);
    return AE_INVAL;
}

static const struct dev8_ops node_ops = { .read = node_read, .write = node_write };

void udrv_init_nodes(void)
{
    dev8_register("/dev/drivers", &node_ops, NULL, DEV8_ROOT_ONLY);
    klog("drv: %d device(s) offered to user-space drivers (drivers=%s netdrv=%s)", ndevs, offered() ? "user" : "kernel",
         net_offered() ? "user" : "kernel");
}
