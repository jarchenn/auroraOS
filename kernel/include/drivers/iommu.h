#ifndef AURORA_IOMMU_H
#define AURORA_IOMMU_H
#include "types.h"
#include "drivers/iova.h"
#include "drivers/iopt.h"
#include "drivers/dma.h"
#include "core/spinlock.h"

/* 2.0a: Intel VT-d driver (drivers/vtd.c) and the domain bookkeeping it
 * shares with the DMA API (drivers/dma.c). See docs/iommu.md.
 *
 * Boot options: `iommu=off` leaves any IOMMU disabled (device addresses are
 * physical, exactly as before 2.0a); `iommu=noqi` uses register-based
 * invalidation even if queued invalidation exists; `iommu=nointremap`
 * leaves interrupt remapping off. Options combine with commas. */

/* IOVA window of every domain: below the 0xFEEx_xxxx interrupt range and
 * below 4 GiB, so 32-bit DMA engines (AHCI without S64A, legacy virtio's
 * 32-bit queue PFN) can use any IOVA. */
#define DMA_IOVA_BASE 0x00100000ull
#define DMA_IOVA_LIMIT 0xF0000000ull

struct dma_mapping {
    dma_addr_t iova;
    phys_addr_t pa;
    uint64_t pages;
    unsigned dir;
    struct dma_mapping *next;
};

#define DMA_MAX_UNITS 8

struct dma_domain {
    char name[24];
    uint16_t did;          /* VT-d domain ID (0 with no IOMMU) */
    bool identity;         /* no IOMMU: device address = physical */
    bool passthrough;      /* IOMMU on, but the device addresses physical
                            * memory (QEMU transitional virtio bypasses the
                            * vIOMMU): the device address is the physical
                            * address and the domain identity-maps the granted
                            * pages, so a translating IOMMU still confines it */
    uint32_t units;        /* bit i: attached to a device behind unit i */
    int devices;           /* attached requesters */
    struct spinlock lock;  /* mappings, iova, page table */
    struct iova_space iova;
    struct iopt pt;
    struct dma_mapping *maps;
    uint64_t nmaps, mapped_pages, map_calls, unmap_calls;
    dma_fault_fn fault_fn;
    void *fault_ctx;
    uint64_t faults;
    struct dma_domain *next_domain;
};

/* ---- vtd.c ---------------------------------------------------------------- */
/* Parses the DMAR table and turns translation on (empty root table: all DMA
 * blocked until devices are attached). Runs after pci_init and apic_init,
 * before any driver. Returns true if DMA remapping is active. */
bool iommu_init(void);
/* S3 resume (merge with 1.4, D-2.0a-9): re-establish every unit before devices resume. */
int vtd_resume(void);
bool vtd_active(void);
int vtd_levels(void);       /* page-table levels every unit supports */
bool vtd_coherent(void);    /* page walks snoop (no clflush needed) */
bool vtd_snoop_ctl(void);   /* the SNP bit may be set */
/* Unit covering bus:devfn, or -1. */
int vtd_unit_of(uint8_t bus, uint8_t devfn);
uint16_t vtd_alloc_did(void);
/* Points the context entry of bus:devfn at dom (or clears it, dom NULL) and
 * invalidates the context cache and the IOTLB. */
bool vtd_set_context(int unit, uint8_t bus, uint8_t devfn, struct dma_domain *dom);
/* IOTLB invalidation for [iova, iova + pages) of dom on every unit it is
 * attached to (page-selective when possible). `map` = called after a
 * non-present -> present change (needed only with caching mode). */
void vtd_flush(struct dma_domain *dom, uint64_t iova, uint64_t pages, bool map);
/* clflush helper for page-table writes when the walk is not coherent. */
void vtd_clflush(void *ctx, volatile void *p, size_t len);
/* Polls every unit's fault recording registers (also done by the fault
 * interrupt); faults go to the log and the owning domain. */
void vtd_poll_faults(void);
size_t vtd_describe(char *buf, size_t cap);
/* RMRR ranges [base, limit] the firmware reserved for requester sid. */
int vtd_rmrr_count(uint16_t sid, uint64_t *base, uint64_t *limit, int max);

/* Interrupt remapping (needs queued invalidation). */
bool vtd_ir_active(void);
/* An IRTE for (source id, vector, destination APIC, trigger); the handle,
 * or -1. sid_check: only that requester may use it. */
int vtd_ir_alloc(uint16_t sid, uint8_t vector, uint8_t dest_apic, bool level);
void vtd_ir_free(int handle);
/* Remappable-format MSI address for a handle (data = 0). */
uint32_t vtd_ir_msi_addr(int handle);

/* ---- dma.c ---------------------------------------------------------------- */
void dma_record_fault(const struct dma_fault *f); /* from vtd.c's fault path */
struct dma_domain *dma_domain_by_did(uint16_t did);
struct dma_domain *dma_domain_by_sid(uint16_t sid);
void dma_init_nodes(void); /* /dev/iommu, /dev/hwinfo lines */

#endif
