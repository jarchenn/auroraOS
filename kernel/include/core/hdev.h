#ifndef AURORA_HDEV_H
#define AURORA_HDEV_H
/* 2.0b/2.0c: devices offered to user space through handles. A device
 * handle (FK_DEVICE) yields memory-region handles for its MMIO ranges
 * (FK_SHM, AURORA_HINFO_MMIO), IRQ handles (FK_IRQ) and DMA buffer handles
 * (FK_SHM, AURORA_HINFO_DMA, mapped into the binding's DMA domain,
 * drivers/dma.h). Derived handles never get a right the device handle
 * lacks.
 *
 * 2.0b's "capstub" (test builds) is software only. 2.0c adds real PCI
 * devices (core/udrv.c): their MMIO regions are the BAR's own pages
 * (shm_obj.devmem: never freed, mapped uncached), their IRQs are MSI-X/MSI
 * vectors forwarded from interrupt context, and deriving anything binds the
 * device to the calling process (claim), with a DMA domain of its own. */
#include "types.h"

struct process;
struct file;
struct shm_obj;
struct dma_domain;
struct hdev;

#define HDEV_MAX_MMIO 2
#define HDEV_MAX_IRQ 4 /* 3 vectors + the ring doorbell (2.0c) */
#define HDEV_MAX_DMA 16

/* An interrupt line as user space sees it. raise() is interrupt-safe. */
struct hirq {
    uint64_t count; /* interrupts raised (atomic) */
    uint64_t seen;  /* consumed by reads */
    uint64_t acks;  /* writes */
    void (*unmask)(void *ctx, int index); /* 2.0c: called on acknowledge */
    void *ctx;
    int index;
};

/* One binding's DMA domain (2.0c: a domain per driver process). DMA
 * buffers and the ring hold references; the domain is destroyed when the
 * binding has ended and the last of them is released. */
struct hbind {
    struct hdev *d;
    struct dma_domain *dom;
    int refs;
    bool ended;
    bool permanent; /* capstub: never destroyed */
};

struct hdev {
    const char *name;
    int nmmio, nirq;
    struct shm_obj *mmio[HDEV_MAX_MMIO];
    struct hirq irq[HDEV_MAX_IRQ];
    struct hbind *bind;                /* the current binding (domain) */
    struct shm_obj *dma[HDEV_MAX_DMA]; /* live DMA buffers (no reference) */
    long (*ioctl)(struct hdev *d, struct process *p, uint64_t req, uint64_t arg);
    /* 2.0c: binds the device to p before it derives anything (0, or AE_BUSY
     * when another process drives it). NULL: no binding (capstub). */
    int (*claim)(struct hdev *d, struct process *p);
    void *priv; /* struct udrv */
};

/* Interrupt arrived: counts and wakes readers. Callable from IRQ context. */
void hirq_raise(struct hirq *q);
/* 2.0c: drops a binding reference (destroys the domain once ended and unused). */
void hbind_put(struct hbind *b);

long sys_device_open(struct process *p, uint64_t uname, uint64_t flags);
long sys_device_mmio(struct process *p, int h, uint64_t index, uint64_t flags);
long sys_device_irq(struct process *p, int h, uint64_t index, uint64_t flags);
long sys_device_dma(struct process *p, int h, uint64_t bytes, uint64_t flags);

long hdev_ioctl(struct process *p, struct file *f, uint64_t req, uint64_t arg);
long hirq_read(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
long hirq_write(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
int hirq_poll(struct file *f, int events);

/* The device behind handle h (FK_DEVICE) and that entry's rights, or NULL. */
struct hdev *hdev_of_handle(struct process *p, int h, uint32_t *rights);
/* Installs f in p's table with rights; returns the handle value. */
long hdev_install(struct process *p, struct file *f, uint32_t rights, uint64_t flags);

#endif
