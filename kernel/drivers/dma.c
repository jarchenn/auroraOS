/* 2.0a: the DMA mapping API (drivers/dma.h): per-device domains, grants,
 * IOTLB invalidation through the VT-d driver, the fault log and /dev/iommu.
 * Without an IOMMU the same calls hand out physical addresses (identity
 * domains), so drivers have one code path. */
#include "drivers/iommu.h"
#include "drivers/pci.h"
#include "drivers/hwinfo.h"
#include "memory/physical.h"
#include "memory/heap.h"
#include "core/boot.h"
#include "core/devnode.h"
#include "core/log.h"
#include "core/sched.h"
#include "core/time.h"
#include "kerr.h"
#include "lib.h"

static struct lock_class domain_cls = { "dma-domain", -1 };
static DEFINE_SPINLOCK(domains_lock, "dma-domains");
static struct dma_domain *domains;
static int ndomains;

#define MAX_REQUESTERS PCI_MAX_DEVICES
static struct {
    uint16_t sid;
    struct dma_domain *dom;
} req[MAX_REQUESTERS];
static int nreq;

static uint16_t sid_of(const struct pci_dev *d) { return (uint16_t)(d->bus << 8 | d->dev << 3 | d->fn); }

bool dma_remapping(void) { return vtd_active(); }

/* ---- page-table callbacks -------------------------------------------- */
static void *pt_p2v(void *ctx, uint64_t pa)
{
    UNUSED(ctx);
    return phys_to_virt(pa);
}
static uint64_t pt_alloc(void *ctx)
{
    UNUSED(ctx);
    return pmm_alloc_page(); /* zeroed */
}
static void pt_free(void *ctx, uint64_t pa)
{
    UNUSED(ctx);
    pmm_free_page(pa);
}

/* ---- domains ------------------------------------------------------------- */
struct dma_domain *dma_domain_create(const char *name)
{
    struct dma_domain *dom = kzalloc(sizeof *dom);
    if (!dom)
        return NULL;
    k_snprintf(dom->name, sizeof dom->name, "%s", name);
    dom->lock = (struct spinlock){ 0, 0, &domain_cls, -1, 0 };
    iova_init(&dom->iova, DMA_IOVA_BASE, DMA_IOVA_LIMIT);
    if (vtd_active()) {
        dom->did = vtd_alloc_did();
        dom->pt.p2v = pt_p2v;
        dom->pt.alloc_table = pt_alloc;
        dom->pt.free_table = pt_free;
        dom->pt.flush = vtd_coherent() ? NULL : vtd_clflush;
        if (!dom->did || iopt_init(&dom->pt, vtd_levels()) != IOPT_OK) {
            kfree(dom);
            return NULL;
        }
    } else {
        dom->identity = true;
    }
    uint64_t f = spin_lock_irqsave(&domains_lock);
    dom->next_domain = domains;
    domains = dom;
    ndomains++;
    spin_unlock_irqrestore(&domains_lock, f);
    return dom;
}

static struct dma_domain *lookup_sid(uint16_t sid)
{
    for (int i = 0; i < nreq; i++)
        if (req[i].sid == sid)
            return req[i].dom;
    return NULL;
}

struct dma_domain *dma_domain_by_sid(uint16_t sid)
{
    uint64_t f = spin_lock_irqsave(&domains_lock);
    struct dma_domain *d = lookup_sid(sid);
    spin_unlock_irqrestore(&domains_lock, f);
    return d;
}

struct dma_domain *dma_domain_by_did(uint16_t did)
{
    uint64_t f = spin_lock_irqsave(&domains_lock);
    struct dma_domain *d = domains;
    while (d && d->did != did)
        d = d->next_domain;
    spin_unlock_irqrestore(&domains_lock, f);
    return d;
}

/* Firmware-reserved memory the device still uses (RMRR): identity-mapped. */
static void map_rmrr(struct dma_domain *dom, uint16_t sid)
{
    uint64_t base[4], limit[4];
    int n = vtd_rmrr_count(sid, base, limit, 4);
    for (int i = 0; i < n; i++) {
        uint64_t pages = (limit[i] + 1 - base[i]) / 4096;
        iova_reserve(&dom->iova, base[i], pages * 4096); /* fails harmlessly outside the window */
        int r = iopt_map(&dom->pt, base[i], base[i], pages, IOPT_READ | IOPT_WRITE);
        klog("iommu: RMRR %llx-%llx identity-mapped for %02x:%02x.%x (%d)", (unsigned long long)base[i],
             (unsigned long long)limit[i], sid >> 8, (sid >> 3) & 31, sid & 7, r);
    }
}

int dma_domain_attach(struct dma_domain *dom, const struct pci_dev *d)
{
    uint16_t sid = sid_of(d);
    if (!dom->identity) {
        int unit = vtd_unit_of(d->bus, (uint8_t)(d->dev << 3 | d->fn));
        if (unit < 0)
            return DMA_ENODEV;
        spin_lock(&dom->lock);
        dom->units |= 1u << unit;
        map_rmrr(dom, sid);
        spin_unlock(&dom->lock);
        if (!vtd_set_context(unit, d->bus, (uint8_t)(d->dev << 3 | d->fn), dom))
            return DMA_ENOMEM;
    }
    uint64_t f = spin_lock_irqsave(&domains_lock);
    int i = 0;
    while (i < nreq && req[i].sid != sid)
        i++;
    if (i == nreq && nreq < MAX_REQUESTERS)
        req[nreq++].sid = sid;
    if (i < nreq) {
        if (req[i].dom)
            req[i].dom->devices--;
        req[i].dom = dom;
        dom->devices++;
    }
    spin_unlock_irqrestore(&domains_lock, f);
    if (!dom->identity)
        klog("iommu: %02x:%02x.%x -> domain %u \"%s\"", d->bus, d->dev, d->fn, dom->did, dom->name);
    return DMA_OK;
}

void dma_domain_detach(const struct pci_dev *d)
{
    uint16_t sid = sid_of(d);
    if (vtd_active()) {
        int unit = vtd_unit_of(d->bus, (uint8_t)(d->dev << 3 | d->fn));
        if (unit >= 0)
            vtd_set_context(unit, d->bus, (uint8_t)(d->dev << 3 | d->fn), NULL);
    }
    uint64_t f = spin_lock_irqsave(&domains_lock);
    for (int i = 0; i < nreq; i++)
        if (req[i].sid == sid && req[i].dom) {
            req[i].dom->devices--;
            req[i].dom = NULL;
        }
    spin_unlock_irqrestore(&domains_lock, f);
}

/* 2.0c: a fresh domain for device d's user-space driver, with the same
 * passthrough rule as the device's first domain (below). */
struct dma_domain *dma_domain_create_for(const struct pci_dev *d, const char *name)
{
    struct dma_domain *dom = dma_domain_create(name);
    if (dom && vtd_active() && d->vendor == 0x1AF4)
        dom->passthrough = true;
    return dom;
}

struct dma_domain *dma_domain_of(const struct pci_dev *d)
{
    struct dma_domain *dom = dma_domain_by_sid(sid_of(d));
    if (dom)
        return dom;
    char name[24];
    k_snprintf(name, sizeof name, "pci %02x:%02x.%x", d->bus, d->dev, d->fn);
    dom = dma_domain_create(name);
    if (!dom)
        return NULL;
    /* QEMU's transitional virtio devices (vendor 0x1AF4, legacy interface)
     * cannot negotiate VIRTIO_F_ACCESS_PLATFORM and so bypass the vIOMMU,
     * addressing physical memory directly. Give such a device its physical
     * address and identity-map the granted pages in its domain: correct on
     * QEMU, and still confined by a real, device-transparent IOMMU. */
    if (vtd_active() && d->vendor == 0x1AF4)
        dom->passthrough = true;
    if (dma_domain_attach(dom, d) != DMA_OK) {
        klog("iommu: %02x:%02x.%x has no remapping unit; its DMA stays blocked", d->bus, d->dev, d->fn);
        dma_domain_destroy(dom);
        return NULL;
    }
    return dom;
}

int dma_domain_destroy(struct dma_domain *dom)
{
    if (dom->devices)
        return DMA_EINVAL;
    while (dom->maps) {
        struct dma_mapping *m = dom->maps;
        if (dma_unmap(dom, m->iova, m->pages * 4096) != DMA_OK)
            break;
    }
    uint64_t f = spin_lock_irqsave(&domains_lock);
    struct dma_domain **pp = &domains;
    while (*pp && *pp != dom)
        pp = &(*pp)->next_domain;
    if (*pp) {
        *pp = dom->next_domain;
        ndomains--;
    }
    spin_unlock_irqrestore(&domains_lock, f);
    if (!dom->identity) {
        vtd_flush(dom, 0, ~0ull >> 13, false); /* domain-selective: nothing of it may stay cached */
        iopt_destroy(&dom->pt);
    }
    kfree(dom);
    return DMA_OK;
}

void dma_domain_set_fault_handler(struct dma_domain *dom, dma_fault_fn fn, void *ctx)
{
    spin_lock(&dom->lock);
    dom->fault_fn = fn;
    dom->fault_ctx = ctx;
    spin_unlock(&dom->lock);
}

/* ---- grants -------------------------------------------------------------- */
int dma_map(struct dma_domain *dom, phys_addr_t pa, size_t bytes, unsigned dir, dma_addr_t *out)
{
    if (!dom || !bytes || !(dir & DMA_BIDIRECTIONAL) || (dir & ~DMA_BIDIRECTIONAL))
        return DMA_EINVAL;
    dom->map_calls++;
    if (dom->identity) {
        *out = pa;
        return DMA_OK;
    }
    uint64_t off = pa & 0xFFF;
    uint64_t pages = (off + bytes + 4095) / 4096;
    struct dma_mapping *m = kmalloc(sizeof *m);
    if (!m)
        return DMA_ENOMEM;
    unsigned prot = (dir & DMA_TO_DEVICE ? IOPT_READ : 0) | (dir & DMA_FROM_DEVICE ? IOPT_WRITE : 0);
    spin_lock(&dom->lock);
    /* Passthrough domains identity-map (IOVA == physical, no allocator, no
     * guard page): the device addresses physical memory directly, and a
     * translating IOMMU maps it back to the same page. */
    uint64_t iova = dom->passthrough ? pa - off : iova_alloc(&dom->iova, pages * 4096, 4096, 0);
    int r;
    if (!iova) {
        r = IOPT_ENOMEM;
    } else if (dom->passthrough) {
        /* The same physical page may back more than one grant (e.g. a sub-
         * page buffer): tolerate an existing identical mapping. */
        r = iopt_map(&dom->pt, iova, pa - off, pages, prot);
        if (r == IOPT_EEXIST)
            r = IOPT_OK;
    } else {
        r = iopt_map(&dom->pt, iova, pa - off, pages, prot);
    }
    if (r != IOPT_OK) {
        if (iova && !dom->passthrough)
            iova_free(&dom->iova, iova, pages * 4096 + 4096);
        spin_unlock(&dom->lock);
        kfree(m);
        return iova ? DMA_ENOMEM : DMA_ENOSPC;
    }
    *m = (struct dma_mapping){ iova, pa - off, pages, dir, dom->maps };
    dom->maps = m;
    dom->nmaps++;
    dom->mapped_pages += pages;
    spin_unlock(&dom->lock);
    vtd_flush(dom, iova, pages, true);
    *out = iova + off; /* passthrough: iova == physical, so this is the PA */
    return DMA_OK;
}

int dma_unmap(struct dma_domain *dom, dma_addr_t addr, size_t bytes)
{
    if (!dom || !bytes)
        return DMA_EINVAL;
    dom->unmap_calls++;
    if (dom->identity)
        return DMA_OK;
    uint64_t iova = addr & ~0xFFFull;
    uint64_t pages = ((addr & 0xFFF) + bytes + 4095) / 4096;
    spin_lock(&dom->lock);
    struct dma_mapping **pp = &dom->maps;
    while (*pp && !((*pp)->iova == iova && (*pp)->pages == pages))
        pp = &(*pp)->next;
    struct dma_mapping *m = *pp;
    if (!m) {
        spin_unlock(&dom->lock);
        return DMA_EINVAL; /* no such grant: partial unmaps are not allowed */
    }
    *pp = m->next;
    iopt_unmap(&dom->pt, iova, pages);
    dom->nmaps--;
    dom->mapped_pages -= pages;
    spin_unlock(&dom->lock);
    /* The device must not reach the pages once this returns. */
    vtd_flush(dom, iova, pages, false);
    if (!dom->passthrough) { /* passthrough identity-maps, no allocator to return to */
        spin_lock(&dom->lock);
        iova_free(&dom->iova, iova, pages * 4096 + 4096);
        spin_unlock(&dom->lock);
    }
    kfree(m);
    return DMA_OK;
}

phys_addr_t dma_lookup(struct dma_domain *dom, dma_addr_t addr, unsigned *dir)
{
    if (!dom)
        return 0;
    if (dom->identity) {
        if (dir)
            *dir = DMA_BIDIRECTIONAL;
        return addr;
    }
    unsigned prot = 0;
    spin_lock(&dom->lock);
    uint64_t pa = iopt_lookup(&dom->pt, addr, &prot);
    spin_unlock(&dom->lock);
    if (pa == IOPT_NONE)
        return 0;
    if (dir)
        *dir = (prot & IOPT_READ ? DMA_TO_DEVICE : 0) | (prot & IOPT_WRITE ? DMA_FROM_DEVICE : 0);
    return pa;
}

void *dma_alloc(const struct pci_dev *d, size_t pages, dma_addr_t *addr)
{
    struct dma_domain *dom = dma_domain_of(d);
    if (!dom || !pages)
        return NULL;
    phys_addr_t pa = pmm_alloc_contig(pages); /* zeroed */
    if (!pa)
        return NULL;
    if (dma_map(dom, pa, pages * PAGE_SIZE, DMA_BIDIRECTIONAL, addr) != DMA_OK) {
        for (size_t i = 0; i < pages; i++)
            pmm_free_page(pa + i * PAGE_SIZE);
        return NULL;
    }
    return phys_to_virt(pa); /* the HHDM maps all usable RAM */
}

void dma_free(const struct pci_dev *d, void *va, size_t pages, dma_addr_t addr)
{
    struct dma_domain *dom = dma_domain_by_sid(sid_of(d));
    if (!va || !pages || !dom)
        return;
    if (dma_unmap(dom, addr, pages * PAGE_SIZE) != DMA_OK) {
        klog("iommu: dma_free of an unknown grant %llx; pages kept", (unsigned long long)addr);
        return;
    }
    phys_addr_t pa = virt_to_phys_hhdm(va);
    for (size_t i = 0; i < pages; i++)
        pmm_free_page(pa + i * PAGE_SIZE);
}

/* ---- faults -------------------------------------------------------------- */
#define FAULT_RING 64
static DEFINE_SPINLOCK(fault_ring_lock, "dma-faults");
static struct dma_fault ring[FAULT_RING];
static uint64_t fault_total;  /* written */
static uint64_t fault_logged; /* consumed by the logger */
static uint64_t fault_dropped;

void dma_record_fault(const struct dma_fault *fl)
{
    uint64_t f = spin_lock_irqsave(&fault_ring_lock);
    if (fault_total - fault_logged >= FAULT_RING)
        fault_dropped++; /* the logger is behind: the oldest unlogged entry is overwritten */
    ring[fault_total % FAULT_RING] = *fl;
    fault_total++;
    spin_unlock_irqrestore(&fault_ring_lock, f);
    sched_wake_all(&fault_logged);
}

const char *dma_fault_reason(uint8_t r)
{
    switch (r) {
    case 0x01: return "root entry not present";
    case 0x02: return "context entry not present";
    case 0x03: return "invalid context entry";
    case 0x04: return "address beyond the address width";
    case 0x05: return "write to a page not granted for writing";
    case 0x06: return "read of a page not granted for reading";
    case 0x07: return "invalid page-table entry";
    case 0x08: return "root table unreachable";
    case 0x09: return "context table unreachable";
    case 0x0A: return "reserved bits in a root entry";
    case 0x0B: return "reserved bits in a context entry";
    case 0x0C: return "reserved bits in a page-table entry";
    case 0x0D: return "translation type blocked";
    case 0x20: return "interrupt: reserved bits in the request";
    case 0x21: return "interrupt: index beyond the table";
    case 0x22: return "interrupt: entry not present";
    case 0x23: return "interrupt: table unreachable";
    case 0x24: return "interrupt: reserved bits in the entry";
    case 0x25: return "interrupt: compatibility format blocked";
    case 0x26: return "interrupt: source id not allowed";
    default: return "other";
    }
}

int dma_fault_log(struct dma_fault *out, int max, uint64_t *total)
{
    vtd_poll_faults();
    uint64_t f = spin_lock_irqsave(&fault_ring_lock);
    uint64_t t = fault_total;
    uint64_t first = t > FAULT_RING ? t - FAULT_RING : 0;
    if (t - first > (uint64_t)max)
        first = t - (uint64_t)max;
    int n = 0;
    for (uint64_t i = first; i < t; i++)
        out[n++] = ring[i % FAULT_RING];
    spin_unlock_irqrestore(&fault_ring_lock, f);
    if (total)
        *total = t;
    return n;
}

/* Kernel task: logs faults (klog is not for IRQ context) and tells the
 * owning domain. At most 32 detailed lines per second. */
static void fault_task(void *arg)
{
    UNUSED(arg);
    uint64_t window = 0, in_window = 0, suppressed = 0;
    for (;;) {
        sched_wait_on(&fault_logged, 1000);
        vtd_poll_faults(); /* also catches faults whose interrupt was lost */
        for (;;) {
            uint64_t f = spin_lock_irqsave(&fault_ring_lock);
            if (fault_logged >= fault_total) {
                spin_unlock_irqrestore(&fault_ring_lock, f);
                break;
            }
            if (fault_total - fault_logged > FAULT_RING)
                fault_logged = fault_total - FAULT_RING;
            struct dma_fault fl = ring[fault_logged % FAULT_RING];
            fault_logged++;
            spin_unlock_irqrestore(&fault_ring_lock, f);
            struct dma_domain *dom = dma_domain_by_sid(fl.sid);
            if (time_ms() / 1000 != window) {
                if (suppressed)
                    klog("iommu: %llu more fault(s) not logged", (unsigned long long)suppressed);
                window = time_ms() / 1000;
                in_window = suppressed = 0;
            }
            if (in_window++ < 32) {
                klog("iommu: fault: %02x:%02x.%x %s %s %llx: %s (reason %u)%s%s", fl.sid >> 8, (fl.sid >> 3) & 31,
                     fl.sid & 7, fl.interrupt ? "interrupt" : fl.write ? "write" : "read",
                     fl.interrupt ? "index" : "at", (unsigned long long)fl.addr, dma_fault_reason(fl.reason),
                     fl.reason, dom ? " domain " : " (no domain)", dom ? dom->name : "");
                TEST_EVENT("IOMMU_FAULT sid=%04x addr=%llx write=%d irq=%d reason=%u", fl.sid,
                           (unsigned long long)fl.addr, fl.write ? 1 : 0, fl.interrupt ? 1 : 0, fl.reason);
            } else {
                suppressed++;
            }
            if (dom) {
                dom->faults++;
                if (dom->fault_fn)
                    dom->fault_fn(dom->fault_ctx, &fl);
            }
        }
    }
}

/* ---- /dev/iommu and /dev/hwinfo ------------------------------------------- */
static size_t describe(char *t, size_t cap, bool faults)
{
    size_t n = vtd_describe(t, cap);
    uint64_t f = spin_lock_irqsave(&domains_lock);
    n += (size_t)k_snprintf(t + n, cap - n, "iommu-domains count=%d requesters=%d\n", ndomains, nreq);
    for (struct dma_domain *d = domains; d && n < cap - 256; d = d->next_domain)
        n += (size_t)k_snprintf(t + n, cap - n,
                                "iommu-domain did=%u name=\"%s\" devices=%d grants=%llu pages=%llu tables=%llu "
                                "maps=%llu unmaps=%llu faults=%llu iova_used=%llu\n",
                                d->did, d->name, d->devices, (unsigned long long)d->nmaps,
                                (unsigned long long)d->mapped_pages, (unsigned long long)d->pt.tables,
                                (unsigned long long)d->map_calls, (unsigned long long)d->unmap_calls,
                                (unsigned long long)d->faults, (unsigned long long)d->iova.used_bytes);
    spin_unlock_irqrestore(&domains_lock, f);
    if (faults) {
        static struct dma_fault fl[16];
        uint64_t total;
        int k = dma_fault_log(fl, 16, &total);
        n += (size_t)k_snprintf(t + n, cap - n, "iommu-faults total=%llu dropped=%llu\n", (unsigned long long)total,
                                (unsigned long long)fault_dropped);
        for (int i = 0; i < k && n < cap - 160; i++)
            n += (size_t)k_snprintf(t + n, cap - n, "iommu-fault sid=%04x addr=%llx write=%d irq=%d reason=%u (%s)\n",
                                    fl[i].sid, (unsigned long long)fl[i].addr, fl[i].write ? 1 : 0,
                                    fl[i].interrupt ? 1 : 0, fl[i].reason, dma_fault_reason(fl[i].reason));
    }
    return n;
}

static size_t hwinfo_lines(char *t, size_t cap) { return describe(t, cap, false); }

static long node_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    size_t cap = 8192;
    char *t = kmalloc(cap);
    if (!t)
        return AE_NOMEM;
    size_t n = describe(t, cap, true);
    long r = 0;
    if (pos < n) {
        r = (long)MIN((uint64_t)len, n - pos);
        memcpy(buf, t + pos, (size_t)r);
    }
    kfree(t);
    return r;
}

#ifdef AURORA_TEST
void iommu_attack_test(const char *how); /* drivers/iommu_attack.c */
#endif

static long node_write(void *ctx, struct file *f, uint64_t pos, const void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    UNUSED(pos);
    char cmd[32];
    size_t n = MIN(len, sizeof cmd - 1);
    memcpy(cmd, buf, n);
    cmd[n] = 0;
    while (n && (cmd[n - 1] == '\n' || cmd[n - 1] == ' '))
        cmd[--n] = 0;
    if (!strcmp(cmd, "poll")) {
        vtd_poll_faults();
        return (long)len;
    }
#ifdef AURORA_TEST
    if (!strncmp(cmd, "attack", 6)) {
        iommu_attack_test(cmd + 6);
        return (long)len;
    }
#endif
    return AE_INVAL;
}

static const struct dev8_ops node_ops = { .read = node_read, .write = node_write };

void dma_init_nodes(void)
{
    dev8_register("/dev/iommu", &node_ops, NULL, DEV8_ROOT_ONLY);
    if (vtd_active()) {
        hwinfo_register(hwinfo_lines);
        if (!task_create("iommu", fault_task, NULL, NULL))
            klog("iommu: no fault-logging task; faults are logged when /dev/iommu is read");
    }
}
