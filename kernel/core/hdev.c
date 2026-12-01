/* 2.0b/2.0c: device, MMIO, IRQ and DMA handles, and the capstub test
 * device (core/hdev.h, docs/capabilities.md, docs/drivers.md). Runs under
 * the BKL, except hirq_raise (any context). */
#include "core/hdev.h"
#include "core/udrv.h"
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
    __atomic_add_fetch(&q->count, 1, __ATOMIC_RELEASE);
    sched_wake_all(q);  /* both take their locks with interrupts saved */
    file_poll_wake();   /* poll() and parked ring reads */
}

long hirq_read(struct process *p, struct file *f, uint64_t ubuf, uint64_t len)
{
    struct hirq *q = f->hirq;
    if (len < 8)
        return AE_INVAL;
    for (;;) {
        uint64_t c = __atomic_load_n(&q->count, __ATOMIC_ACQUIRE);
        if (c != q->seen) {
            uint64_t n = c - q->seen;
            q->seen = c;
            return copy_to_user(p, ubuf, &n, 8) ? AE_FAULT : 8;
        }
        if (file_nonblock(f))
            return AE_AGAIN;
        if (task_interrupted(sched_current()))
            return AE_INTR;
        /* Registered before the check: a raise on another CPU in between
         * makes the block return at once. */
        uint64_t fl = irq_save();
        sched_set_wait(q);
        if (__atomic_load_n(&q->count, __ATOMIC_ACQUIRE) == q->seen)
            sched_block(0);
        sched_set_wait(NULL);
        irq_restore(fl);
    }
}

long hirq_write(struct process *p, struct file *f, uint64_t ubuf, uint64_t len)
{
    if (len < 8 || !user_range_ok(p, ubuf, 8, false))
        return AE_INVAL;
    struct hirq *q = f->hirq;
    q->acks++;
    if (q->unmask)
        q->unmask(q->ctx, q->index); /* 2.0c: the line was masked when it fired */
    return 8;
}

int hirq_poll(struct file *f, int events)
{
    UNUSED(events);
    return __atomic_load_n(&f->hirq->count, __ATOMIC_ACQUIRE) != f->hirq->seen ? AURORA_POLLIN | AURORA_POLLOUT
                                                                                 : AURORA_POLLOUT;
}

/* ---- the capstub test device -------------------------------------------------- */
#ifdef AURORA_TEST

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
        phys_addr_t pa = granted ? dma_lookup(d->bind->dom, a.dma_addr, &dir) : 0;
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
static struct hbind capstub_bind = { .d = &capstub, .refs = 1, .permanent = true };
#endif

static struct hdev *find_device(const char *name)
{
#ifdef AURORA_TEST
    if (!strcmp(name, capstub.name)) {
        if (!capstub.mmio[0])
            capstub.mmio[0] = shm_create(PAGE_SIZE);
        if (!capstub_bind.dom)
            capstub_bind.dom = dma_domain_create("capstub");
        capstub.bind = &capstub_bind;
        return capstub.mmio[0] && capstub_bind.dom ? &capstub : NULL;
    }
#endif
    return udrv_find(name); /* 2.0c: real devices */
}

/* ---- bindings ------------------------------------------------------------------- */

void hbind_put(struct hbind *b)
{
    if (!b || --b->refs > 0 || b->permanent)
        return;
    dma_domain_destroy(b->dom); /* every grant is gone; no device is attached */
    kfree(b);
}

/* ---- system calls ------------------------------------------------------------- */

long hdev_install(struct process *p, struct file *f, uint32_t rights, uint64_t flags)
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
    return hdev_install(p, f, AURORA_RIGHTS_ALL, flags);
}

/* The device behind handle h and the rights of that entry (the dispatcher
 * already checked AURORA_RIGHT_CONTROL where the call needs it). */
struct hdev *hdev_of_handle(struct process *p, int h, uint32_t *rights)
{
    int s = proc_fd_slot(p, h);
    if (s < 0 || p->fds[s].f->kind != FK_DEVICE)
        return NULL;
    *rights = p->fds[s].rights;
    return p->fds[s].f->hdev;
}

#define DERIVED (AURORA_RIGHT_READ | AURORA_RIGHT_WRITE | AURORA_RIGHT_DUP | AURORA_RIGHT_TRANSFER)

/* 2.0c: deriving from a real device binds it to the caller; what it derives
 * stays in that process (no TRANSFER, not inherited, not forked). */
static int claim(struct hdev *d, struct process *p, uint32_t *rights)
{
    if (!d->claim)
        return 0;
    *rights &= ~AURORA_RIGHT_TRANSFER;
    return d->claim(d, p);
}

static long derived(struct process *p, struct hdev *d, struct file *f, uint32_t rights, uint64_t flags)
{
    f->bound = d->claim != NULL;
    return hdev_install(p, f, rights, flags);
}

long sys_device_mmio(struct process *p, int h, uint64_t index, uint64_t flags)
{
    uint32_t rights;
    struct hdev *d = hdev_of_handle(p, h, &rights);
    if (!d)
        return proc_fd_get(p, h) ? AE_INVAL : AE_BADF;
    if (index >= (uint64_t)d->nmmio || (flags & ~(uint64_t)AURORA_O_CLOEXEC))
        return AE_INVAL;
    int r = claim(d, p, &rights);
    if (r)
        return r;
    struct file *f = file_new(FK_SHM, AURORA_O_RDWR);
    if (!f)
        return AE_NOMEM;
    f->shm = d->mmio[index];
    f->shm->hflags = AURORA_HINFO_MMIO;
    shm_ref(f->shm);
    return derived(p, d, f, (DERIVED | AURORA_RIGHT_MAP) & rights, flags);
}

long sys_device_irq(struct process *p, int h, uint64_t index, uint64_t flags)
{
    uint32_t rights;
    struct hdev *d = hdev_of_handle(p, h, &rights);
    if (!d)
        return proc_fd_get(p, h) ? AE_INVAL : AE_BADF;
    if (index >= (uint64_t)d->nirq || (flags & ~(uint64_t)(AURORA_O_CLOEXEC | AURORA_O_NONBLOCK)))
        return AE_INVAL;
    int r = claim(d, p, &rights);
    if (r)
        return r;
    struct file *f = file_new(FK_IRQ, AURORA_O_RDWR | (uint32_t)(flags & AURORA_O_NONBLOCK));
    if (!f)
        return AE_NOMEM;
    f->hirq = &d->irq[index];
    f->hirq->seen = __atomic_load_n(&f->hirq->count, __ATOMIC_ACQUIRE); /* only interrupts from now on */
    return derived(p, d, f, DERIVED & rights, flags);
}

static void dma_release(struct shm_obj *o)
{
    struct hbind *b = o->priv;
    struct hdev *d = b->d;
    dma_unmap(b->dom, o->dma_addr, o->npages * PAGE_SIZE);
    for (int i = 0; i < HDEV_MAX_DMA; i++)
        if (d->dma[i] == o)
            d->dma[i] = NULL;
    hbind_put(b);
}

long sys_device_dma(struct process *p, int h, uint64_t bytes, uint64_t flags)
{
    uint32_t rights;
    struct hdev *d = hdev_of_handle(p, h, &rights);
    if (!d)
        return proc_fd_get(p, h) ? AE_INVAL : AE_BADF;
    if (!bytes || bytes > DMA_MAX_PAGES * PAGE_SIZE || (flags & ~(uint64_t)AURORA_O_CLOEXEC))
        return AE_INVAL;
    int r = claim(d, p, &rights);
    if (r)
        return r;
    int slot = -1;
    for (int i = 0; i < HDEV_MAX_DMA && slot < 0; i++)
        if (!d->dma[i])
            slot = i;
    if (slot < 0)
        return AE_BUSY;
    struct hbind *b = d->bind;
    uint64_t n = ALIGN_UP(bytes, PAGE_SIZE) / PAGE_SIZE;
    struct shm_obj *o = kzalloc(sizeof *o);
    phys_addr_t *pages = kzalloc(n * sizeof *pages);
    phys_addr_t pa = o && pages ? pmm_alloc_contig(n) : 0; /* zeroed; contiguous for the device */
    dma_addr_t da = 0;
    if (pa && dma_map(b->dom, pa, n * PAGE_SIZE, DMA_BIDIRECTIONAL, &da) != DMA_OK) {
        for (uint64_t i = 0; i < n; i++)
            pmm_free_page(pa + i * PAGE_SIZE);
        pa = 0;
    }
    struct file *f = pa ? file_new(FK_SHM, AURORA_O_RDWR) : NULL;
    if (!f) {
        if (pa) {
            dma_unmap(b->dom, da, n * PAGE_SIZE);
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
    o->priv = b;
    o->nofork = d->claim != NULL;
    b->refs++;
    d->dma[slot] = o;
    f->shm = o;
    return derived(p, d, f, (DERIVED | AURORA_RIGHT_MAP) & rights, flags);
}

long hdev_ioctl(struct process *p, struct file *f, uint64_t req, uint64_t arg)
{
    struct hdev *d = f->hdev;
    return d->ioctl ? d->ioctl(d, p, req, arg) : AE_NOTTY;
}
