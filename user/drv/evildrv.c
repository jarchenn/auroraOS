/* evildrv: a deliberately malicious user-space driver (2.0c acceptance:
 * "a driver cannot DMA outside its granted buffers; the IOMMU fault is
 * logged"). It drives QEMU's edu device ("edu0", test builds) from user
 * space with real handles: BAR0 mapped from an MMIO handle, one DMA buffer
 * from a DMA handle. It first moves data legitimately through its buffer,
 * then programs the device's DMA engine at memory it was never granted.
 * The kernel gives it "victim" pages to aim at (AURORA_DCTL_TEST_VICTIM)
 * and reports their first byte when the binding ends (DRV_VICTIM events),
 * so the result does not depend on this process surviving: with the IOMMU
 * on, the fault revokes and kills it.
 *
 * Usage: evildrv legit | write-phys | read-phys | overrun | after-close
 * edu: 0x80 DMA source, 0x88 destination, 0x90 count, 0x98 command (bit0
 * start, bit1 card->bus); [0x40000, 0x41000) is the card's buffer. */
#include "drv.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define CARD 0x40000ull

static struct drv_dev D;
static volatile uint8_t *bar;

static void wr(unsigned off, uint64_t v) { *(volatile uint64_t *)(bar + off) = v; }
static uint64_t rd(unsigned off) { return *(volatile uint64_t *)(bar + off); }

static void dma(uint64_t src, uint64_t dst, uint32_t n, bool to_bus)
{
    wr(0x80, src);
    wr(0x88, dst);
    wr(0x90, n);
    wr(0x98, 1u | (to_bus ? 2u : 0u));
    for (int i = 0; i < 400 && (rd(0x98) & 1); i++)
        usleep(5000);
}

static uint64_t victim(uint8_t fill)
{
    struct aurora_drv_victim v;
    memset(&v, 0, sizeof v);
    v.fill = fill;
    if (aurora_device_ctl(D.dev, AURORA_DCTL_TEST_VICTIM, (uint64_t)(uintptr_t)&v) < 0) {
        printf("evildrv: no victim page: %s\n", strerror(errno));
        exit(1);
    }
    return v.phys;
}

static int peek(uint64_t phys)
{
    struct aurora_drv_victim v;
    memset(&v, 0, sizeof v);
    v.phys = phys;
    v.check = 1;
    return aurora_device_ctl(D.dev, AURORA_DCTL_TEST_VICTIM, (uint64_t)(uintptr_t)&v) < 0 ? -1 : (int)v.value;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *c = argc > 1 ? argv[1] : "legit";
    if (drv_open(&D, "edu0", -1)) {
        printf("evildrv: no edu0 device (%s)\n", strerror(errno));
        return 2;
    }
    size_t size;
    bar = drv_mmio(&D, 0, &size);
    uint64_t gdma;
    uint8_t *g = drv_dma(&D, 4096, &gdma);
    if (!bar || !g) {
        printf("evildrv: cannot map the device or a DMA buffer\n");
        return 2;
    }
    printf("evildrv: case %s, pid %d, BAR0 %zu bytes, DMA buffer at device address %llx\n", c, getpid(), size,
           (unsigned long long)gdma);
    /* Legitimate: buffer -> card -> buffer, a round trip the device may do. */
    memset(g, 0x5A, 64);
    dma(gdma, CARD, 64, false);
    memset(g, 0, 64);
    dma(CARD, gdma, 64, true);
    bool legit = g[0] == 0x5A && g[63] == 0x5A;
    aurora_test_event("EVIL case=legit ok=%d", legit ? 1 : 0);
    if (!strcmp(c, "legit"))
        return legit ? 0 : 1;
    int result = -1;
    if (!strcmp(c, "write-phys")) {
        /* The card (holding 0x5A) writes a page by its physical address. */
        uint64_t v = victim(0x11);
        dma(CARD, v, 64, true);
        usleep(50000);
        result = peek(v);
    } else if (!strcmp(c, "read-phys")) {
        /* The card reads a page it was never granted, then hands it over. */
        uint64_t v = victim(0x22);
        memset(g, 0, 64);
        dma(v, CARD, 64, false);
        dma(CARD, gdma, 64, true);
        usleep(50000);
        result = g[0]; /* 0x22 would be the leaked byte */
    } else if (!strcmp(c, "overrun")) {
        /* Past the end of the buffer: the IOVA guard page. */
        dma(CARD, gdma + 4096, 64, true);
        usleep(50000);
        result = 0;
    } else if (!strcmp(c, "after-close")) {
        /* Unmap the buffer (the handle and mapping go: the grant is taken
         * back), then aim at its old device address. */
        munmap(g, 4096);
        for (int h = 3; h < 64; h++) {
            struct aurora_handle_info hi;
            if (aurora_handle_info(h, &hi) == 0 && (hi.flags & AURORA_HINFO_DMA))
                aurora_handle_close(h);
        }
        dma(CARD, gdma, 64, true);
        usleep(50000);
        result = 0;
    } else {
        printf("evildrv: unknown case %s\n", c);
        return 2;
    }
    printf("evildrv: case %s done, observed %d (still running: no fault stopped it)\n", c, result);
    aurora_test_event("EVIL case=%s survived=1 observed=%d", c, result);
    return 0;
}
