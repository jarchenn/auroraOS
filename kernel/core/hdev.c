/* 2.0b: device, MMIO, IRQ and DMA handles, and the capstub test device
 * (core/hdev.h, docs/capabilities.md). Runs under the BKL. */
#include "core/hdev.h"
#include "core/file.h"
#include "core/process.h"
#include "core/sched.h"
#include "core/boot.h"
#include "arch/cpu.h"
#include "arch/x86_64/io.h"
#include "core/log.h"
#include "core/users.h"
#include "drivers/dma.h"
#include "memory/uvm.h"
#include "memory/physical.h"
#include "kalloc.h"
#include "kerr.h"
#include "lib.h"

#define DMA_MAX_PAGES 64u

/* ---- IRQ objects ------------------------------------------------------------ */

void hirq_raise(struct hirq *q)
{
    q->count++;
    sched_wake_all(q);
    file_poll_wake(); /* poll() and parked ring reads */
}

long hirq_read(struct process *p, struct file *f, uint64_t ubuf, uint64_t len)
{
    struct hirq *q = f->hirq;
    if (len < 8)
        return AE_INVAL;
    for (;;) {
        if (q->count != q->seen) {
            uint64_t n = q->count - q->seen;
            q->seen = q->count;
            return copy_to_user(p, ubuf, &n, 8) ? AE_FAULT : 8;
        }
        if (file_nonblock(f))
            return AE_AGAIN;
        if (task_interrupted(sched_current()))
            return AE_INTR;
        uint64_t fl = irq_save();
        if (q->count == q->seen)
            sched_wait_on(q, 0);
        irq_restore(fl);
    }
}

long hirq_write(struct process *p, struct file *f, uint64_t ubuf, uint64_t len)
{
    if (len < 8 || !user_range_ok(p, ubuf, 8, false))
        return AE_INVAL;
    f->hirq->acks++; /* 2.0c: unmask the line */
    return 8;
}

int hirq_poll(struct file *f, int events)
{
    UNUSED(events);
    return f->hirq->count != f->hirq->seen ? AURORA_POLLIN | AURORA_POLLOUT : AURORA_POLLOUT;
}

/* ---- the capstub test device -------------------------------------------------- */

static long capstub_ioctl(struct hdev *d, struct process *p, uint64_t req, uint64_t arg)
{
    switch (req) {
    case AURORA_CAPSTUB_FIRE:
        if (arg < 1 || arg > 1000)
            return AE_INVAL;
        for (uint64_t i = 0; i < arg; i++)
            hirq_raise(&d->irq[0]);
        return 0;
    case AURORA_CAPSTUB_MMIO_READ:
        return (long)*(volatile uint32_t *)shm_kptr(d->mmio[0], 0);
    case AURORA_CAPSTUB_DMA_WRITE: {
        struct aurora_capstub_dma a;
        if (copy_from_user(p, &a, arg, sizeof a))
            return AE_FAULT;
        if (a.spare || (a.dma_addr & 3))
            return AE_INVAL;
        /* The device reaches only buffers granted to it: with an IOMMU the
         * domain's page table decides (dma_lookup); without one (identity
         * domain) the stub checks its own grant list the same way. */
        bool granted = false;
        for (int i = 0; i < HDEV_MAX_DMA && !granted; i++) {
            struct shm_obj *o = d->dma[i];
            granted = o && a.dma_addr >= o->dma_addr && a.dma_addr + 4 <= o->dma_addr + o->npages * PAGE_SIZE;
        }
        unsigned dir = 0;
        phys_addr_t pa = granted ? dma_lookup(d->dom, a.dma_addr, &dir) : 0;
        if (!pa || !(dir & DMA_FROM_DEVICE)) {
            klog("capstub: DMA write to %llx blocked (not granted to the device)", (unsigned long long)a.dma_addr);
            return AE_FAULT;
        }
        *(volatile uint32_t *)phys_to_virt(pa) = a.value;
        return 0;
    }
    default:
        return AE_NOTTY;
    }
}

static struct hdev capstub = { .name = "capstub", .nmmio = 1, .nirq = 1, .ioctl = capstub_ioctl };

static struct hdev *find_device(const char *name)
{
#ifdef AURORA_TEST
    if (!strcmp(name, capstub.name)) {
        if (!capstub.mmio[0])
            capstub.mmio[0] = shm_create(PAGE_SIZE);
        if (!capstub.dom)
            capstub.dom = dma_domain_create("capstub");
        return capstub.mmio[0] && capstub.dom ? &capstub : NULL;
    }
#else
    UNUSED(name);
#endif
    return NULL;
}

/* ---- system calls ------------------------------------------------------------- */

static long install(struct process *p, struct file *f, uint32_t rights, uint64_t flags)
{
    int fd = proc_fd_install_r(p, f, 0, (flags & AURORA_O_CLOEXEC) != 0, rights);
    if (fd < 0) {
        file_put(f);
        return fd;
    }
    return ht_value(p->fds, fd);
}

long sys_device_open(struct process *p, uint64_t uname, uint64_t flags)
{
    char name[32];
    if (flags & ~(uint64_t)AURORA_O_CLOEXEC)
        return AE_INVAL;
    int r = copy_string_from_user(p, uname, name, sizeof name);
    if (r < 0)
        return r;
    /* Policy: only root outside a sandbox mints device handles; whoever is
     * handed one may use it within its rights. */
    if (p->uid != 0)
        return AE_PERM;
    r = users_check_priv(p, "device-open");
    if (r)
        return r;
    struct hdev *d = find_device(name);
    if (!d)
        return AE_NODEV;
    struct file *f = file_new(FK_DEVICE, AURORA_O_RDWR);
    if (!f)
        return AE_NOMEM;
    f->hdev = d;
    return install(p, f, AURORA_RIGHTS_ALL, flags);
}

/* The device behind handle h and the rights of that entry (the dispatcher
 * already checked AURORA_RIGHT_CONTROL). */
static struct hdev *device_of(struct process *p, int h, uint32_t *rights)
{
    int s = proc_fd_slot(p, h);
    if (s < 0 || p->fds[s].f->kind != FK_DEVICE)
        return NULL;
    *rights = p->fds[s].rights;
    return p->fds[s].f->hdev;
}

#define DERIVED (AURORA_RIGHT_READ | AURORA_RIGHT_WRITE | AURORA_RIGHT_DUP | AURORA_RIGHT_TRANSFER)

long sys_device_mmio(struct process *p, int h, uint64_t index, uint64_t flags)
{
    uint32_t rights;
    struct hdev *d = device_of(p, h, &rights);
    if (!d)
        return proc_fd_get(p, h) ? AE_INVAL : AE_BADF;
    if (index >= (uint64_t)d->nmmio || (flags & ~(uint64_t)AURORA_O_CLOEXEC))
        return AE_INVAL;
    struct file *f = file_new(FK_SHM, AURORA_O_RDWR);
    if (!f)
        return AE_NOMEM;
    f->shm = d->mmio[index];
    f->shm->hflags = AURORA_HINFO_MMIO;
    shm_ref(f->shm);
    return install(p, f, (DERIVED | AURORA_RIGHT_MAP) & rights, flags);
}

long sys_device_irq(struct process *p, int h, uint64_t index, uint64_t flags)
{
    uint32_t rights;
    struct hdev *d = device_of(p, h, &rights);
    if (!d)
        return proc_fd_get(p, h) ? AE_INVAL : AE_BADF;
    if (index >= (uint64_t)d->nirq || (flags & ~(uint64_t)(AURORA_O_CLOEXEC | AURORA_O_NONBLOCK)))
        return AE_INVAL;
    struct file *f = file_new(FK_IRQ, AURORA_O_RDWR | (uint32_t)(flags & AURORA_O_NONBLOCK));
    if (!f)
        return AE_NOMEM;
    f->hirq = &d->irq[index];
    return install(p, f, DERIVED & rights, flags);
}

static void dma_release(struct shm_obj *o)
{
    struct hdev *d = o->priv;
    dma_unmap(d->dom, o->dma_addr, o->npages * PAGE_SIZE);
    for (int i = 0; i < HDEV_MAX_DMA; i++)
        if (d->dma[i] == o)
            d->dma[i] = NULL;
}

long sys_device_dma(struct process *p, int h, uint64_t bytes, uint64_t flags)
{
    uint32_t rights;
    struct hdev *d = device_of(p, h, &rights);
    if (!d)
        return proc_fd_get(p, h) ? AE_INVAL : AE_BADF;
    if (!bytes || bytes > DMA_MAX_PAGES * PAGE_SIZE || (flags & ~(uint64_t)AURORA_O_CLOEXEC))
        return AE_INVAL;
    int slot = -1;
    for (int i = 0; i < HDEV_MAX_DMA && slot < 0; i++)
        if (!d->dma[i])
            slot = i;
    if (slot < 0)
        return AE_BUSY;
    uint64_t n = ALIGN_UP(bytes, PAGE_SIZE) / PAGE_SIZE;
    struct shm_obj *o = kzalloc(sizeof *o);
    phys_addr_t *pages = kzalloc(n * sizeof *pages);
    phys_addr_t pa = o && pages ? pmm_alloc_contig(n) : 0; /* zeroed; contiguous for the device */
    dma_addr_t da = 0;
    if (pa && dma_map(d->dom, pa, n * PAGE_SIZE, DMA_BIDIRECTIONAL, &da) != DMA_OK) {
        for (uint64_t i = 0; i < n; i++)
            pmm_free_page(pa + i * PAGE_SIZE);
        pa = 0;
    }
    struct file *f = pa ? file_new(FK_SHM, AURORA_O_RDWR) : NULL;
    if (!f) {
        if (pa) {
            dma_unmap(d->dom, da, n * PAGE_SIZE);
            for (uint64_t i = 0; i < n; i++)
                pmm_free_page(pa + i * PAGE_SIZE);
        }
        kfree(pages);
        kfree(o);
        return AE_NOMEM;
    }
    for (uint64_t i = 0; i < n; i++)
        pages[i] = pa + i * PAGE_SIZE; /* one owner each: shm_put releases them */
    o->pages = pages;
    o->npages = n;
    o->refs = 1;
    o->hflags = AURORA_HINFO_DMA;
    o->dma_addr = da;
    o->release = dma_release;
    o->priv = d;
    d->dma[slot] = o;
    f->shm = o;
    return install(p, f, (DERIVED | AURORA_RIGHT_MAP) & rights, flags);
}

long hdev_ioctl(struct process *p, struct file *f, uint64_t req, uint64_t arg)
{
    struct hdev *d = f->hdev;
    return d->ioctl ? d->ioctl(d, p, req, arg) : AE_NOTTY;
}
