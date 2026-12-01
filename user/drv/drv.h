#ifndef AURORA_USER_DRV_H
#define AURORA_USER_DRV_H
/* 2.0c: the user-space driver library (docs/drivers.md). A driver opens
 * (or is handed) a device handle, maps its registers, takes its IRQs and DMA
 * buffers, and serves the kernel's requests from the ring. Everything here
 * is a thin layer over the 2.0b/2.0c handle calls. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <aurora.h>

struct drv_dev {
    int dev;                         /* device handle */
    struct aurora_device_info info;
    int doorbell;                    /* IRQ handle index nirq: the kernel posted requests */
    struct aurora_drv_ring *ring;    /* mapped request ring (NULL until drv_ring_open) */
    uint8_t *ring_base;
    uint32_t req_head;               /* next request to take */
    uint32_t cpl_tail;               /* next completion slot */
    uint32_t taken;                  /* requests taken (test crash hook) */
};

/* The device: handle `fd` if >= 0 (inherited from the supervisor), else
 * opened by name (root). Fills d->info. 0 or -errno. */
int drv_open(struct drv_dev *d, const char *name, int fd);
/* Maps MMIO region `index` (uncached); *size gets its length. NULL on error. */
volatile uint8_t *drv_mmio(struct drv_dev *d, unsigned index, size_t *size);
/* An IRQ handle (non-blocking reads), or -errno. */
int drv_irq(struct drv_dev *d, unsigned index);
/* Reads (consumes) an IRQ handle's count; 0 if none. drv_irq_ack unmasks. */
uint64_t drv_irq_take(int irq);
void drv_irq_ack(int irq);
/* A DMA buffer of `bytes` (zeroed, contiguous for the device): its mapping,
 * and its device address in *dma. NULL on error. */
void *drv_dma(struct drv_dev *d, size_t bytes, uint64_t *dma);
/* Port I/O in the device's I/O BAR. */
uint32_t drv_pio_in(struct drv_dev *d, uint32_t off, uint32_t width);
void drv_pio_out(struct drv_dev *d, uint32_t off, uint32_t width, uint32_t v);

/* Binds the ring (the kernel replays kept requests now) and maps it. */
int drv_ring_open(struct drv_dev *d);
/* Copies the next request out; false if none. */
bool drv_next(struct drv_dev *d, struct aurora_drv_req *out);
/* The request's data in the ring and its device address. */
void *drv_data(struct drv_dev *d, const struct aurora_drv_req *r);
uint64_t drv_data_dma(struct drv_dev *d, const struct aurora_drv_req *r);
/* Posts a completion (res 0 or -errno; len: bytes received). */
void drv_complete(struct drv_dev *d, uint64_t id, int32_t res, uint32_t len);
/* Tells the kernel completions are there. */
void drv_kick(struct drv_dev *d);
/* Waits for the doorbell or one of the extra handles; timeout in ms (-1:
 * forever). Returns the poll() result. */
int drv_wait(struct drv_dev *d, const int *extra, int nextra, int timeout_ms);
/* Test builds: the kernel asked (ring header) for a crash on this request. */
void drv_test_crash_hook(struct drv_dev *d);

#endif
