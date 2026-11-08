/* 0.9f: virtio-rng (legacy PCI 1AF4:1005). Asks the host for 64 bytes at
 * boot and credits them to the kernel entropy pool (core/random.c). */
#include "drivers/virtio.h"
#include "core/random.h"
#include "core/time.h"
#include "core/log.h"
#include "arch/x86_64/io.h"
#include "lib.h"

void virtio_rng_init(void);
void virtio_rng_init(void)
{
    const struct pci_dev *p = pci_find(0x1AF4, 0x1005);
    if (!p)
        return;
    static struct virtio_dev dev;
    static struct virtq q;
    if (!virtio_begin(&dev, p, 0) || !virtq_setup(&dev, &q, 0, 8)) {
        klog("virtio-rng: setup failed");
        return;
    }
    dma_addr_t addr;
    uint8_t *buf = dma_alloc(p, 1, &addr);
    if (!buf)
        return;
    virtio_finish(&dev);
    struct virtio_buf b = { addr, 64, true };
    int head = virtq_submit(&q, &b, 1);
    if (head < 0)
        return;
    virtq_kick(&q);
    uint64_t deadline = time_ms() + 1000;
    uint32_t len = 0;
    while (virtq_reap(&q, &len) != head) {
        if (time_ms() > deadline) {
            klog("virtio-rng: no answer from the device");
            return;
        }
        cpu_pause();
    }
    len = MIN(len, 64u);
    random_add_device(buf, len, len * 8 >= 256 ? 256 : len * 8, RANDOM_SRC_VIRTIO);
    memset(buf, 0, 64);
    dma_free(p, buf, 1, addr); /* 2.0a: the device no longer needs it */
    klog("virtio-rng: %u bytes from the host credited", len);
}
