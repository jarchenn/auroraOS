/* 2.0c: user-space driver library (drv.h). */
#include "drv.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

int drv_open(struct drv_dev *d, const char *name, int fd)
{
    memset(d, 0, sizeof *d);
    d->dev = fd >= 0 ? fd : aurora_device_open(name, O_CLOEXEC);
    if (d->dev < 0)
        return -errno;
    if (aurora_device_info(d->dev, &d->info) < 0)
        return -errno;
    if (name && strcmp(d->info.name, name)) {
        fprintf(stderr, "drv: handle %d is %s, not %s\n", fd, d->info.name, name);
        return -ENODEV;
    }
    d->doorbell = -1;
    return 0;
}

volatile uint8_t *drv_mmio(struct drv_dev *d, unsigned index, size_t *size)
{
    if (index >= d->info.nmmio)
        return NULL;
    int h = aurora_device_mmio(d->dev, index, O_CLOEXEC);
    if (h < 0)
        return NULL;
    size_t n = (size_t)d->info.mmio_size[index];
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, h, 0);
    if (p == MAP_FAILED)
        return NULL;
    if (size)
        *size = n;
    return p;
}

int drv_irq(struct drv_dev *d, unsigned index)
{
    int h = aurora_device_irq(d->dev, index, O_CLOEXEC | O_NONBLOCK);
    return h < 0 ? -errno : h;
}

uint64_t drv_irq_take(int irq)
{
    uint64_t n = 0;
    return read(irq, &n, 8) == 8 ? n : 0;
}

void drv_irq_ack(int irq)
{
    uint64_t one = 1;
    if (write(irq, &one, 8) != 8)
        perror("drv: irq ack");
}

void *drv_dma(struct drv_dev *d, size_t bytes, uint64_t *dma)
{
    int h = aurora_device_dma(d->dev, bytes, O_CLOEXEC);
    if (h < 0)
        return NULL;
    struct aurora_handle_info hi;
    if (aurora_handle_info(h, &hi) < 0)
        return NULL;
    void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, h, 0);
    if (p == MAP_FAILED)
        return NULL;
    *dma = hi.dma_addr;
    return p;
}

uint32_t drv_pio_in(struct drv_dev *d, uint32_t off, uint32_t width)
{
    struct aurora_pio io = { off, width, 0, 0 };
    long v = aurora_device_pio(d->dev, &io);
    return v < 0 ? 0xFFFFFFFFu : (uint32_t)v;
}

void drv_pio_out(struct drv_dev *d, uint32_t off, uint32_t width, uint32_t v)
{
    struct aurora_pio io = { off, width, 1, v };
    aurora_device_pio(d->dev, &io);
}

int drv_ring_open(struct drv_dev *d)
{
    if (d->doorbell < 0 && (d->doorbell = drv_irq(d, d->info.nirq)) < 0)
        return d->doorbell;
    int h = aurora_device_ring(d->dev, O_CLOEXEC);
    if (h < 0)
        return -errno;
    struct aurora_handle_info hi;
    if (aurora_handle_info(h, &hi) < 0)
        return -errno;
    void *p = mmap(NULL, hi.size, PROT_READ | PROT_WRITE, MAP_SHARED, h, 0);
    if (p == MAP_FAILED)
        return -errno;
    d->ring = p;
    d->ring_base = p;
    if (d->ring->magic != AURORA_DRV_RING_MAGIC)
        return -EPROTO;
    d->req_head = __atomic_load_n(&d->ring->req_head, __ATOMIC_ACQUIRE);
    d->cpl_tail = __atomic_load_n(&d->ring->cpl_tail, __ATOMIC_ACQUIRE);
    return 0;
}

bool drv_next(struct drv_dev *d, struct aurora_drv_req *out)
{
    uint32_t tail = __atomic_load_n(&d->ring->req_tail, __ATOMIC_ACQUIRE);
    if (tail == d->req_head)
        return false;
    uint32_t mask = d->ring->entries - 1;
    memcpy(out, d->ring_base + d->ring->req_off + (d->req_head & mask) * sizeof *out, sizeof *out);
    d->req_head++;
    __atomic_store_n(&d->ring->req_head, d->req_head, __ATOMIC_RELEASE);
    d->taken++;
    return true;
}

void *drv_data(struct drv_dev *d, const struct aurora_drv_req *r)
{
    return d->ring_base + d->ring->data_off + r->off;
}

uint64_t drv_data_dma(struct drv_dev *d, const struct aurora_drv_req *r) { return d->ring->data_dma + r->off; }

void drv_complete(struct drv_dev *d, uint64_t id, int32_t res, uint32_t len)
{
    uint32_t mask = d->ring->entries - 1;
    struct aurora_aio_cqe e = { id, res, len };
    memcpy(d->ring_base + d->ring->cpl_off + (d->cpl_tail & mask) * sizeof e, &e, sizeof e);
    d->cpl_tail++;
    __atomic_store_n(&d->ring->cpl_tail, d->cpl_tail, __ATOMIC_RELEASE);
}

void drv_kick(struct drv_dev *d) { aurora_device_ctl(d->dev, AURORA_DCTL_KICK, 0); }

int drv_wait(struct drv_dev *d, const int *extra, int nextra, int timeout_ms)
{
    struct pollfd p[5];
    int n = 0;
    p[n++] = (struct pollfd){ d->doorbell, POLLIN, 0 };
    for (int i = 0; i < nextra && n < 5; i++)
        p[n++] = (struct pollfd){ extra[i], POLLIN, 0 };
    return poll(p, (nfds_t)n, timeout_ms);
}

void drv_test_crash_hook(struct drv_dev *d)
{
    uint32_t at = d->ring->test_crash;
    if (at && d->taken >= at) {
        printf("%s: crashing on request %u as the test asked\n", d->info.name, d->taken);
        fflush(stdout);
        *(volatile int *)8 = 1; /* a real crash: the kernel sees a page fault */
    }
}
