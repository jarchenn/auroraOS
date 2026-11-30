#ifndef AURORA_HDEV_H
#define AURORA_HDEV_H
/* 2.0b: devices offered to user space through handles (the base 2.0c's
 * user-space drivers build on). A device handle (FK_DEVICE) yields
 * memory-region handles for its MMIO ranges (FK_SHM, AURORA_HINFO_MMIO),
 * IRQ handles (FK_IRQ) and DMA buffer handles (FK_SHM, AURORA_HINFO_DMA,
 * mapped into the device's own DMA domain, drivers/dma.h). Derived handles
 * never get a right the device handle lacks.
 *
 * 2.0b ships one device, "capstub" (test builds): software only, its MMIO
 * range is a page of RAM, its IRQ is raised by an ioctl, and its "DMA"
 * writes go through the device's domain and reach only granted buffers. */
#include "types.h"

struct process;
struct file;
struct shm_obj;
struct dma_domain;

#define HDEV_MAX_MMIO 2
#define HDEV_MAX_IRQ 2
#define HDEV_MAX_DMA 16

struct hirq {
    uint64_t count; /* interrupts raised */
    uint64_t seen;  /* consumed by reads */
    uint64_t acks;  /* writes (2.0c: unmask) */
};

struct hdev {
    const char *name;
    int nmmio, nirq;
    struct shm_obj *mmio[HDEV_MAX_MMIO];
    struct hirq irq[HDEV_MAX_IRQ];
    struct dma_domain *dom;
    struct shm_obj *dma[HDEV_MAX_DMA]; /* live DMA buffers (no reference) */
    long (*ioctl)(struct hdev *d, struct process *p, uint64_t req, uint64_t arg);
};

/* Interrupt arrived (task context in 2.0b; 2.0c adds the IRQ path). */
void hirq_raise(struct hirq *q);

long sys_device_open(struct process *p, uint64_t uname, uint64_t flags);
long sys_device_mmio(struct process *p, int h, uint64_t index, uint64_t flags);
long sys_device_irq(struct process *p, int h, uint64_t index, uint64_t flags);
long sys_device_dma(struct process *p, int h, uint64_t bytes, uint64_t flags);

long hdev_ioctl(struct process *p, struct file *f, uint64_t req, uint64_t arg);
long hirq_read(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
long hirq_write(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
int hirq_poll(struct file *f, int events);

#endif
