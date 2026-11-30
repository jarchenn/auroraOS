#ifndef AURORA_DMA_H
#define AURORA_DMA_H
#include "types.h"

/* 2.0a: the DMA mapping API. Every buffer a device may touch is granted to
 * it explicitly; nothing else is reachable by that device.
 *
 * A *domain* is one I/O address space: its own IOVA allocator and (with an
 * IOMMU) its own VT-d second-level page table and domain ID. Every PCI
 * requester gets its own domain on first use (dma_domain_of), so with the
 * IOMMU on, each device can reach only the buffers mapped into its domain.
 * A device without a domain has no context entry and all of its DMA is
 * blocked and logged as a fault.
 *
 * Device addresses (dma_addr_t) are what a driver programs into the device:
 * an IOVA when the IOMMU translates, the physical address otherwise (no
 * DMAR table, `iommu=off`). Drivers never assume either: they always use the
 * address this API returns.
 *
 * Mapping rules:
 *  - dma_map grants [pa, pa + bytes) (rounded out to pages) for the given
 *    direction(s); the IOVA range is followed by an unmapped guard page, so
 *    a transfer that runs past the end of a buffer faults instead of
 *    reaching the next one.
 *  - dma_unmap takes back exactly one earlier grant (same start and size)
 *    and invalidates the IOTLB before it returns: once it returns, the
 *    device can no longer reach those pages (they may be freed or reused).
 *  - The caller owns the pages: the API never frees memory it did not
 *    allocate (dma_alloc/dma_free allocate and free their own).
 *
 * Locking: each domain has a spinlock; the API may be called from any task
 * (not from IRQ context: page-table pages are allocated). 2.0b/c build on
 * it: a capability handle will name a domain, and a user-space driver
 * receives a domain to which only its device is attached (dma_domain_create
 * + dma_domain_attach) plus the right to map its own pages into it. */

typedef uint64_t dma_addr_t;
struct pci_dev;
struct dma_domain;

#define DMA_TO_DEVICE 1u     /* the device reads the buffer */
#define DMA_FROM_DEVICE 2u   /* the device writes the buffer */
#define DMA_BIDIRECTIONAL 3u

enum {
    DMA_OK = 0,
    DMA_EINVAL = -1,  /* bad arguments, or no such grant */
    DMA_ENOMEM = -2,  /* page tables or bookkeeping */
    DMA_ENOSPC = -3,  /* IOVA space exhausted */
    DMA_ENODEV = -4,  /* the device cannot be attached (no remapping unit) */
};

/* true when device addresses are translated by an IOMMU. */
bool dma_remapping(void);
/* The device's own domain, created and attached on first use. NULL only if
 * memory runs out. Without an IOMMU it is an identity domain (bookkeeping
 * only). */
struct dma_domain *dma_domain_of(const struct pci_dev *d);
/* A new, empty, unattached domain (2.0c: one per user-space driver). */
struct dma_domain *dma_domain_create(const char *name);
/* 2.0c: the same for device d's next driver (keeps d's passthrough rule:
 * QEMU's legacy virtio devices bypass the vIOMMU). */
struct dma_domain *dma_domain_create_for(const struct pci_dev *d, const char *name);
/* Moves the device into dom (its previous domain keeps its mappings).
 * DMA_ENODEV if no remapping unit covers the device. */
int dma_domain_attach(struct dma_domain *dom, const struct pci_dev *d);
/* Removes the device's context entry: from now on all its DMA faults. */
void dma_domain_detach(const struct pci_dev *d);
/* Unmaps every grant and frees the page tables; no device may be attached. */
int dma_domain_destroy(struct dma_domain *dom);

int dma_map(struct dma_domain *dom, phys_addr_t pa, size_t bytes, unsigned dir, dma_addr_t *out);
int dma_unmap(struct dma_domain *dom, dma_addr_t addr, size_t bytes);
/* Physical address behind addr in dom, or 0 if not granted (tests, 2.0c
 * validation). */
phys_addr_t dma_lookup(struct dma_domain *dom, dma_addr_t addr, unsigned *dir);

/* Physically contiguous, zeroed, page-aligned memory mapped read/write for
 * device d (contiguous in device address space too). NULL on failure. */
void *dma_alloc(const struct pci_dev *d, size_t pages, dma_addr_t *addr);
void dma_free(const struct pci_dev *d, void *va, size_t pages, dma_addr_t addr);

/* ---- faults ----------------------------------------------------------- */
struct dma_fault {
    uint16_t sid;      /* requester (bus << 8 | device << 3 | function) */
    uint8_t reason;    /* VT-d fault reason code */
    bool write;        /* DMA write (false: read) */
    bool interrupt;    /* an interrupt-remapping fault (addr = IRTE index) */
    uint64_t addr;     /* faulting page (DMA) */
    uint64_t time_ms;
};
typedef void (*dma_fault_fn)(void *ctx, const struct dma_fault *f);
/* Called (from the IOMMU's logging task, not IRQ context) for each fault
 * of a device attached to dom: 2.0c stops the user driver that owns it. */
void dma_domain_set_fault_handler(struct dma_domain *dom, dma_fault_fn fn, void *ctx);
/* Copies the newest faults (up to max, oldest first); returns how many.
 * *total gets the number of faults since boot. Also polls the hardware. */
int dma_fault_log(struct dma_fault *out, int max, uint64_t *total);
const char *dma_fault_reason(uint8_t reason);

#endif
