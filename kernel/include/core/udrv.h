#ifndef AURORA_UDRV_H
#define AURORA_UDRV_H
/* 2.0c: real PCI devices driven from user space (docs/drivers.md).
 *
 * An in-kernel driver that can hand its device over registers it here
 * after its own probe. The kernel keeps serving the device until a driver
 * process binds it (first MMIO/IRQ/DMA/ring/PIO handle it derives); from
 * then on the kernel's client of the device (the block layer, the network
 * stack) talks to that process through the request ring, and when the
 * process dies or is revoked the device waits for the next one, or goes
 * back to the in-kernel driver (fallback). Runs under the BKL. */
#include "types.h"

struct process;
struct hdev;
struct pci_dev;
struct pci_irq;
struct blkdev;
struct blk_ops;
struct netdev;

struct udrv_kops {
    /* The in-kernel driver takes the device again: reset and re-create its
     * queues (the S3 resume path). 0 or AE_*. */
    int (*rebind)(void);
    /* Optional, block devices: the panic path takes the device back,
     * polled, so the crash dump can use the kernel's panic_write. */
    int (*panic_takeover)(void);
};

/* Registration by the in-kernel drivers (after a successful probe). The
 * device is offered to user space unless the boot option drivers=kernel. */
void udrv_register_blk(const char *name, const struct pci_dev *pci, struct pci_irq *irq,
                       const struct udrv_kops *k, struct blkdev *bd);
void udrv_register_net(const char *name, const struct pci_dev *pci, struct pci_irq *irq,
                       const struct udrv_kops *k, const struct netdev *kernel_dev, const uint8_t mac[6]);
/* Test builds: QEMU's edu device as "edu0" (no kernel driver, no client). */
void udrv_register_test_devices(void);

struct hdev *udrv_find(const char *name);
/* Process teardown: a bound driver's device is revoked (before its handles
 * and memory go). */
void udrv_process_exit(struct process *p);
/* 1.4 S3: every device a process drives goes back to the in-kernel driver
 * before the devices are suspended (the driver process is killed; the
 * supervisor starts it again after resume). */
void udrv_suspend(void);
/* suspend_enter() is done (resumed or failed): devices may be claimed again. */
void udrv_suspend_end(void);
/* /dev/drivers and the boot message. */
void udrv_init_nodes(void);

long sys_device_info(struct process *p, int h, uint64_t uinfo);
long sys_device_ring(struct process *p, int h, uint64_t flags);
long sys_device_pio(struct process *p, int h, uint64_t upio);
long sys_device_ctl(struct process *p, int h, uint64_t op, uint64_t arg);
long sys_drv_supervise(struct process *p, uint64_t flags);

#endif
