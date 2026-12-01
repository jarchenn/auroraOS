/* 2.0a: Intel VT-d (DMA remapping and interrupt remapping).
 *
 * Programming model (Intel VT-d specification, legacy translation mode):
 *   root table (256 buses) -> context table (256 devfns) -> context entry
 *   (present, domain ID, address width, second-level page-table pointer).
 * Every PCI requester the DMA API attaches gets a context entry pointing at
 * its domain's page table (drivers/iopt.c); requesters without one are
 * blocked (fault reason 2, "context entry not present"). Translation is
 * turned on with an empty root table before any driver runs, so from then
 * on a device reaches only memory granted to it through drivers/dma.c.
 *
 * Invalidation: queued invalidation (an invalidation queue in memory, each
 * batch followed by a wait descriptor whose status write is polled) when
 * the unit has it, otherwise the register interface (`iommu=noqi` forces
 * it). With Caching Mode (CAP.CM, QEMU's caching-mode=on) the unit may
 * cache not-present entries, so maps are invalidated too.
 *
 * Faults: the fault recording registers are drained by the fault-event
 * interrupt (and on demand by vtd_poll_faults); each fault goes to the DMA
 * API's log (drivers/dma.c), which logs it and tells the domain's owner.
 *
 * Interrupt remapping (needs queued invalidation): MSI/MSI-X and IOAPIC
 * interrupts use remappable-format messages whose IRTE names the only
 * requester allowed to raise them (SVT = verify source id); compatibility-
 * format interrupts are blocked (GCMD.CFI clear) once the IOAPIC has been
 * converted. A device therefore cannot raise another device's interrupt,
 * nor an arbitrary vector. See docs/iommu.md and D-2.0a-*. */
#include "drivers/iommu.h"
#include "drivers/dmar.h"
#include "drivers/acpi.h"
#include "drivers/acpi_tables.h"
#include "drivers/apic.h"
#include "drivers/pci.h"
#include "memory/physical.h"
#include "memory/virtual.h"
#include "arch/cpu.h"
#include "arch/x86_64/io.h"
#include "core/boot.h"
#include "core/log.h"
#include "core/time.h"
#include "lib.h"

/* Registers */
#define R_VER 0x00
#define R_CAP 0x08
#define R_ECAP 0x10
#define R_GCMD 0x18
#define R_GSTS 0x1C
#define R_RTADDR 0x20
#define R_CCMD 0x28
#define R_FSTS 0x34
#define R_FECTL 0x38
#define R_FEDATA 0x3C
#define R_FEADDR 0x40
#define R_FEUADDR 0x44
#define R_PMEN 0x64
#define R_IQH 0x80
#define R_IQT 0x88
#define R_IQA 0x90
#define R_ICS 0x9C
#define R_IRTA 0xB8

/* GCMD / GSTS bits */
#define G_TE (1u << 31)
#define G_SRTP (1u << 30)
#define G_WBF (1u << 27)
#define G_QIE (1u << 26)
#define G_IRE (1u << 25)
#define G_SIRTP (1u << 24)
#define G_CFI (1u << 23)
#define G_ONESHOT_MASK 0x96FFFFFFu /* status bits that are not one-shot commands */

/* FSTS bits */
#define FS_PFO (1u << 0)
#define FS_PPF (1u << 1)
#define FS_IQE (1u << 4)
#define FS_ICE (1u << 5)
#define FS_ITE (1u << 6)

#define CAP_RWBF (1ull << 4)
#define CAP_CM (1ull << 7)
#define CAP_PSI (1ull << 39)
#define CAP_DWD (1ull << 54)
#define CAP_DRD (1ull << 55)
#define ECAP_C (1ull << 0)
#define ECAP_QI (1ull << 1)
#define ECAP_IR (1ull << 3)
#define ECAP_SC (1ull << 7)

#define QI_ENTRIES 256
#define IRTE_ENTRIES 256

struct vtd_unit {
    int index;
    uint64_t base;
    volatile uint8_t *regs;
    uint32_t ver;
    uint64_t cap, ecap;
    uint32_t fro, nfr, iro;
    bool qi, ir;
    struct spinlock lock; /* registers, queue, root/context tables, IRTEs */
    /* root and context tables */
    uint64_t *root;
    phys_addr_t root_phys;
    uint64_t *ctx[256];
    /* queued invalidation */
    uint64_t *iq;
    phys_addr_t iq_phys;
    uint32_t iq_tail;
    volatile uint32_t *qstat;
    phys_addr_t qstat_phys;
    uint32_t qseq;
    /* interrupt remapping */
    uint64_t *irt;
    phys_addr_t irt_phys;
    uint8_t irte_used[IRTE_ENTRIES / 8];
    int nirte;
    /* scopes, resolved to requester ids */
    bool include_all;
    int nep;
    uint16_t ep_sid[DMAR_MAX_SCOPES];
    int nbr;
    uint8_t br_lo[DMAR_MAX_SCOPES], br_hi[DMAR_MAX_SCOPES]; /* bus ranges of bridge scopes */
    int nioapic;
    uint8_t ioapic_id[DMAR_MAX_SCOPES];
    uint16_t ioapic_sid[DMAR_MAX_SCOPES];
    /* statistics */
    uint64_t inv_ctx, inv_iotlb, inv_iec, inv_waits, faults, fault_irqs, qi_errors;
    int fault_vector;
};

static struct dmar_info dmar;
static struct vtd_unit units[DMAR_MAX_UNITS];
static int nunits;
static bool active, ir_active, coherent = true, snoop_ctl = true, caching_mode;
static int levels;
static uint16_t next_did = 1; /* 0 is reserved with caching mode */
static char state[96] = "not initialised";
static struct lock_class unit_cls = { "vtd-unit", -1 };
static DEFINE_SPINLOCK(fault_lock, "vtd-fault");
static DEFINE_SPINLOCK(did_lock, "vtd-did");

bool vtd_active(void) { return active; }
bool vtd_ir_active(void) { return ir_active; }
int vtd_levels(void) { return levels; }
bool vtd_coherent(void) { return coherent; }
bool vtd_snoop_ctl(void) { return snoop_ctl; }

/* ---- register access --------------------------------------------------- */
static uint32_t r32(struct vtd_unit *u, uint32_t off) { return *(volatile uint32_t *)(u->regs + off); }
static uint64_t r64(struct vtd_unit *u, uint32_t off) { return *(volatile uint64_t *)(u->regs + off); }
static void w32(struct vtd_unit *u, uint32_t off, uint32_t v) { *(volatile uint32_t *)(u->regs + off) = v; }
static void w64(struct vtd_unit *u, uint32_t off, uint64_t v) { *(volatile uint64_t *)(u->regs + off) = v; }

#define SPIN_LIMIT 200000000u

/* Sets or clears one persistent GCMD bit (or issues a one-shot command)
 * and waits for GSTS to follow. */
static bool gcmd(struct vtd_unit *u, uint32_t bit, bool on, uint32_t status_bit)
{
    uint32_t st = r32(u, R_GSTS) & G_ONESHOT_MASK;
    w32(u, R_GCMD, on ? (st | bit) : (st & ~bit));
    for (uint32_t i = 0; i < SPIN_LIMIT; i++) {
        bool now = (r32(u, R_GSTS) & status_bit) != 0;
        if (now == on)
            return true;
        cpu_pause();
    }
    klog("iommu: unit %d: GSTS bit %08x did not %s", u->index, status_bit, on ? "set" : "clear");
    return false;
}

void vtd_clflush(void *ctx, volatile void *p, size_t len)
{
    UNUSED(ctx);
    if (coherent)
        return;
    uintptr_t a = (uintptr_t)p & ~(uintptr_t)63, e = (uintptr_t)p + len;
    __asm__ volatile("mfence" ::: "memory");
    for (; a < e; a += 64)
        __asm__ volatile("clflush (%0)" : : "r"(a) : "memory");
    __asm__ volatile("mfence" ::: "memory");
}

static void write_buffer_flush(struct vtd_unit *u)
{
    if (!(u->cap & CAP_RWBF))
        return;
    /* One-shot: GSTS.WBFS (bit 27) reads 1 until the flush is done. */
    w32(u, R_GCMD, (r32(u, R_GSTS) & G_ONESHOT_MASK) | G_WBF);
    for (uint32_t i = 0; i < SPIN_LIMIT && (r32(u, R_GSTS) & G_WBF); i++)
        cpu_pause();
}

/* ---- invalidation -------------------------------------------------------- */
/* Queues descriptors plus a wait descriptor and polls its status write.
 * Called with u->lock held. */
static bool qi_run(struct vtd_unit *u, const uint64_t (*d)[2], int n)
{
    for (int i = 0; i < n; i++) {
        u->iq[u->iq_tail * 2] = d[i][0];
        u->iq[u->iq_tail * 2 + 1] = d[i][1];
        u->iq_tail = (u->iq_tail + 1) % QI_ENTRIES;
    }
    uint32_t seq = ++u->qseq;
    if (!seq)
        seq = u->qseq = 1;
    *u->qstat = 0;
    /* Invalidation wait: status write (SW) of `seq` to qstat. */
    u->iq[u->iq_tail * 2] = 0x5ull | (1ull << 5) | ((uint64_t)seq << 32);
    u->iq[u->iq_tail * 2 + 1] = u->qstat_phys;
    u->iq_tail = (u->iq_tail + 1) % QI_ENTRIES;
    vtd_clflush(NULL, u->iq, QI_ENTRIES * 16);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    w64(u, R_IQT, (uint64_t)u->iq_tail << 4);
    u->inv_waits++;
    for (uint32_t i = 0; i < SPIN_LIMIT; i++) {
        /* With ECAP.C = 0 the hardware's status write does not snoop the CPU
         * caches, so invalidate our cached copy before each read. */
        if (!coherent)
            __asm__ volatile("mfence; clflush (%0); mfence" : : "r"(u->qstat) : "memory");
        if (__atomic_load_n(u->qstat, __ATOMIC_ACQUIRE) == seq)
            return true;
        uint32_t fs = r32(u, R_FSTS);
        if (fs & (FS_IQE | FS_ICE | FS_ITE)) {
            u->qi_errors++;
            w32(u, R_FSTS, fs & (FS_IQE | FS_ICE | FS_ITE));
            /* Skip what the hardware refused: resync the tail with the head. */
            u->iq_tail = (uint32_t)(r64(u, R_IQH) >> 4) % QI_ENTRIES;
            w64(u, R_IQT, (uint64_t)u->iq_tail << 4);
            return false;
        }
        cpu_pause();
    }
    u->qi_errors++;
    return false;
}

static bool reg_wait(struct vtd_unit *u, uint32_t off)
{
    for (uint32_t i = 0; i < SPIN_LIMIT; i++) {
        if (!(r64(u, off) & (1ull << 63)))
            return true;
        cpu_pause();
    }
    return false;
}

/* Context cache, global. */
static void inv_context_global(struct vtd_unit *u)
{
    u->inv_ctx++;
    if (u->qi) {
        const uint64_t d[1][2] = { { 0x1ull | (1ull << 4), 0 } };
        qi_run(u, d, 1);
    } else {
        w64(u, R_CCMD, (1ull << 63) | (1ull << 61));
        reg_wait(u, R_CCMD);
    }
}

static uint64_t drain_bits(struct vtd_unit *u, int shift_r, int shift_w)
{
    return ((u->cap & CAP_DRD) ? 1ull << shift_r : 0) | ((u->cap & CAP_DWD) ? 1ull << shift_w : 0);
}

/* IOTLB: granularity 1 global, 2 domain, 3 page (addr, am). */
static void inv_iotlb(struct vtd_unit *u, int gran, uint16_t did, uint64_t addr, unsigned am)
{
    u->inv_iotlb++;
    if (u->qi) {
        uint64_t d[1][2] = { { 0x2ull | ((uint64_t)gran << 4) | drain_bits(u, 7, 6) | ((uint64_t)did << 16),
                               gran == 3 ? (addr & ~0xFFFull) | am : 0 } };
        qi_run(u, d, 1);
    } else {
        if (gran == 3)
            w64(u, u->iro, (addr & ~0xFFFull) | am);
        w64(u, u->iro + 8, (1ull << 63) | ((uint64_t)gran << 60) | drain_bits(u, 49, 48) | ((uint64_t)did << 32));
        reg_wait(u, u->iro + 8);
    }
}

static void inv_iec(struct vtd_unit *u, int index) /* index < 0: global */
{
    if (!u->qi)
        return;
    u->inv_iec++;
    uint64_t d[1][2] = { { 0x4ull | (index >= 0 ? (1ull << 4) | ((uint64_t)index << 32) : 0), 0 } };
    qi_run(u, d, 1);
}

void vtd_flush(struct dma_domain *dom, uint64_t iova, uint64_t pages, bool map)
{
    if (!active || !pages)
        return;
    for (int i = 0; i < nunits; i++) {
        if (!(dom->units & (1u << i)))
            continue;
        struct vtd_unit *u = &units[i];
        if (map && !(u->cap & CAP_CM)) {
            /* Not-present entries are never cached: nothing to invalidate. */
            write_buffer_flush(u);
            continue;
        }
        uint64_t f = spin_lock_irqsave(&u->lock);
        write_buffer_flush(u);
        unsigned mamv = (unsigned)((u->cap >> 48) & 0x3F);
        if (!(u->cap & CAP_PSI) || pages > 64) {
            inv_iotlb(u, 2, dom->did, 0, 0);
        } else {
            /* Page-selective: naturally aligned power-of-two chunks. */
            uint64_t a = iova, left = pages;
            int chunks = 0;
            while (left && chunks < 16) {
                unsigned am = 0;
                while (am < mamv && !((a >> 12) & ((2ull << am) - 1)) && (2ull << am) <= left)
                    am++;
                inv_iotlb(u, 3, dom->did, a, am);
                a += 4096ull << am;
                left -= 1ull << am;
                chunks++;
            }
            if (left)
                inv_iotlb(u, 2, dom->did, 0, 0);
        }
        spin_unlock_irqrestore(&u->lock, f);
    }
}

/* ---- scopes and requester ids -------------------------------------------- */
static uint8_t cfg8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    struct pci_dev t = { 0 };
    t.bus = bus;
    t.dev = dev;
    t.fn = fn;
    return pci_read8(&t, off);
}

/* Follows a scope's path through bridges; false if a hop is not a bridge. */
static bool resolve(const struct dmar_scope *s, uint8_t *bus, uint8_t *dev, uint8_t *fn)
{
    uint8_t b = s->bus;
    for (int i = 0; i < s->npath; i++) {
        uint8_t d = s->path[i][0], f = s->path[i][1];
        if (i + 1 == s->npath) {
            *bus = b;
            *dev = d;
            *fn = f;
            return true;
        }
        if ((cfg8(b, d, f, 0x0E) & 0x7F) != 1) /* header type 1: PCI-PCI bridge */
            return false;
        b = cfg8(b, d, f, 0x19); /* secondary bus */
    }
    return false;
}

static void resolve_scopes(struct vtd_unit *u, const struct dmar_unit *du)
{
    u->include_all = du->include_all;
    for (int i = 0; i < du->nscopes; i++) {
        const struct dmar_scope *s = &du->scopes[i];
        uint8_t b, d, f;
        if (!resolve(s, &b, &d, &f))
            continue;
        uint16_t sid = (uint16_t)(b << 8 | d << 3 | f);
        if (s->type == DMAR_SCOPE_ENDPOINT) {
            u->ep_sid[u->nep++] = sid;
        } else if (s->type == DMAR_SCOPE_BRIDGE) {
            u->ep_sid[u->nep++] = sid; /* the bridge itself */
            u->br_lo[u->nbr] = cfg8(b, d, f, 0x19);
            u->br_hi[u->nbr] = cfg8(b, d, f, 0x1A);
            u->nbr++;
        } else if (s->type == DMAR_SCOPE_IOAPIC) {
            u->ioapic_id[u->nioapic] = s->enum_id;
            u->ioapic_sid[u->nioapic] = sid;
            u->nioapic++;
        }
    }
}

int vtd_unit_of(uint8_t bus, uint8_t devfn)
{
    uint16_t sid = (uint16_t)(bus << 8 | devfn);
    for (int i = 0; i < nunits; i++) {
        struct vtd_unit *u = &units[i];
        for (int k = 0; k < u->nep; k++)
            if (u->ep_sid[k] == sid)
                return i;
        for (int k = 0; k < u->nbr; k++)
            if (bus >= u->br_lo[k] && bus <= u->br_hi[k])
                return i;
    }
    for (int i = 0; i < nunits; i++)
        if (units[i].include_all)
            return i;
    return -1;
}

uint16_t vtd_alloc_did(void)
{
    uint64_t f = spin_lock_irqsave(&did_lock);
    uint16_t d = next_did;
    /* CAP.ND: 2^(4 + 2 * ND) domain ids on every unit. */
    unsigned maxd = 0xFFFF;
    for (int i = 0; i < nunits; i++) {
        unsigned nd = (unsigned)(units[i].cap & 7);
        unsigned m = nd >= 6 ? 0xFFFF : (1u << (4 + 2 * nd)) - 1;
        if (m < maxd)
            maxd = m;
    }
    if (d > maxd)
        d = 0;
    else
        next_did++;
    spin_unlock_irqrestore(&did_lock, f);
    return d;
}

/* ---- context entries ----------------------------------------------------- */
bool vtd_set_context(int ui, uint8_t bus, uint8_t devfn, struct dma_domain *dom)
{
    if (!active || ui < 0 || ui >= nunits)
        return false;
    struct vtd_unit *u = &units[ui];
    phys_addr_t new_ctx = 0;
    if (!u->ctx[bus] && dom) {
        new_ctx = pmm_alloc_page(); /* allocate outside the IRQ-off section */
        if (!new_ctx)
            return false;
    }
    uint64_t f = spin_lock_irqsave(&u->lock);
    if (!u->ctx[bus] && new_ctx) {
        u->ctx[bus] = phys_to_virt(new_ctx);
        vtd_clflush(NULL, u->ctx[bus], 4096);
        u->root[bus * 2] = new_ctx | 1;
        vtd_clflush(NULL, &u->root[bus * 2], 16);
        new_ctx = 0;
    }
    volatile uint64_t *ce = u->ctx[bus] ? &u->ctx[bus][devfn * 2] : NULL;
    bool ok = true;
    if (ce && (ce[0] & 1)) {
        /* Present: clear it first, then invalidate (never edit in place). */
        uint16_t old_did = (uint16_t)(ce[1] >> 8);
        ce[0] = 0;
        vtd_clflush(NULL, ce, 16);
        inv_context_global(u);
        inv_iotlb(u, 2, old_did, 0, 0);
    }
    if (ce && dom) {
        ce[1] = (uint64_t)(levels - 2) | ((uint64_t)dom->did << 8); /* AW: 1 = 39-bit, 2 = 48-bit */
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        ce[0] = (dom->pt.root & ~0xFFFull) | 1; /* TT = 0: untranslated requests only */
        vtd_clflush(NULL, ce, 16);
        write_buffer_flush(u);
        inv_context_global(u);
        inv_iotlb(u, 2, dom->did, 0, 0);
    } else if (dom) {
        ok = false;
    }
    spin_unlock_irqrestore(&u->lock, f);
    if (new_ctx)
        pmm_free_page(new_ctx);
    return ok;
}

/* ---- faults -------------------------------------------------------------- */
static void unit_faults(struct vtd_unit *u)
{
    uint32_t fs = r32(u, R_FSTS);
    if (fs & FS_PPF) {
        uint32_t idx = (fs >> 8) & 0xFF;
        for (uint32_t k = 0; k < u->nfr; k++) {
            uint32_t off = u->fro + (idx % u->nfr) * 16;
            uint64_t hi = r64(u, off + 8);
            if (!(hi >> 63))
                break;
            uint64_t lo = r64(u, off);
            struct dma_fault fl = { 0 };
            fl.sid = (uint16_t)hi;
            fl.reason = (uint8_t)(hi >> 32);
            fl.write = !((hi >> 62) & 1); /* T: 1 = read */
            fl.interrupt = fl.reason >= 0x20 && fl.reason < 0x30;
            fl.addr = fl.interrupt ? lo >> 48 : lo & ~0xFFFull;
            fl.time_ms = time_ms();
            w32(u, off + 12, 1u << 31); /* clear F (RW1C) */
            u->faults++;
            dma_record_fault(&fl);
            idx++;
        }
    }
    if (fs & FS_PFO)
        w32(u, R_FSTS, FS_PFO);
}

void vtd_poll_faults(void)
{
    if (!active)
        return;
    uint64_t f = spin_lock_irqsave(&fault_lock);
    for (int i = 0; i < nunits; i++)
        unit_faults(&units[i]);
    spin_unlock_irqrestore(&fault_lock, f);
}

static void fault_irq(void *ctx)
{
    struct vtd_unit *u = ctx;
    u->fault_irqs++;
    spin_lock(&fault_lock);
    unit_faults(u);
    spin_unlock(&fault_lock);
}

/* ---- interrupt remapping ----------------------------------------------- */
static int ir_unit_for_sid(uint16_t sid)
{
    for (int i = 0; i < nunits; i++)
        for (int k = 0; k < units[i].nioapic; k++)
            if (units[i].ioapic_sid[k] == sid)
                return i;
    return vtd_unit_of((uint8_t)(sid >> 8), (uint8_t)sid);
}

int vtd_ir_alloc(uint16_t sid, uint8_t vector, uint8_t dest_apic, bool level)
{
    if (!ir_active)
        return -1;
    int ui = ir_unit_for_sid(sid);
    if (ui < 0 || !units[ui].ir)
        return -1;
    struct vtd_unit *u = &units[ui];
    uint64_t f = spin_lock_irqsave(&u->lock);
    int idx = -1;
    for (int i = 1; i < IRTE_ENTRIES; i++)
        if (!(u->irte_used[i / 8] & (1u << (i % 8)))) {
            idx = i;
            break;
        }
    if (idx > 0) {
        u->irte_used[idx / 8] |= (uint8_t)(1u << (idx % 8));
        u->nirte++;
        /* high: SID, SQ = 0 (all 16 bits compared), SVT = 1 (verify). */
        u->irt[idx * 2 + 1] = (uint64_t)sid | (1ull << 18);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        /* low: present, physical destination, fixed delivery, trigger, vector,
         * destination (xAPIC: APIC id in bits 47:40). */
        u->irt[idx * 2] = 1ull | (level ? 1ull << 4 : 0) | ((uint64_t)vector << 16) | ((uint64_t)dest_apic << 40);
        vtd_clflush(NULL, &u->irt[idx * 2], 16);
        inv_iec(u, idx);
    }
    spin_unlock_irqrestore(&u->lock, f);
    return idx > 0 ? (ui << 16) | idx : -1;
}

void vtd_ir_free(int handle)
{
    int ui = handle >> 16, idx = handle & 0xFFFF;
    if (handle < 0 || ui >= nunits || idx <= 0 || idx >= IRTE_ENTRIES)
        return;
    struct vtd_unit *u = &units[ui];
    uint64_t f = spin_lock_irqsave(&u->lock);
    if (u->irte_used[idx / 8] & (1u << (idx % 8))) {
        u->irt[idx * 2] = 0;
        vtd_clflush(NULL, &u->irt[idx * 2], 16);
        inv_iec(u, idx);
        u->irte_used[idx / 8] &= (uint8_t)~(1u << (idx % 8));
        u->nirte--;
    }
    spin_unlock_irqrestore(&u->lock, f);
}

uint32_t vtd_ir_msi_addr(int handle)
{
    uint32_t h = (uint32_t)handle & 0xFFFF;
    /* 0xFEE, handle[14:0] in bits 19:5, IF (remappable) bit 4, SHV 0, handle[15] bit 2 */
    return 0xFEE00000u | ((h & 0x7FFF) << 5) | (1u << 4) | ((h >> 15) << 2);
}

/* IOAPIC hook (apic.c): turns a compatibility-format RTE into the
 * remappable format, one IRTE per (IOAPIC, pin), reused on reprogramming. */
#define MAX_IOAPIC_PINS 128
static int pin_handle[ACPI_MAX_IOAPICS][MAX_IOAPIC_PINS];

static bool ioapic_remap(int ioapic_index, uint8_t ioapic_id, uint32_t pin, uint32_t *lo, uint32_t *hi)
{
    if (ioapic_index >= ACPI_MAX_IOAPICS || pin >= MAX_IOAPIC_PINS)
        return false;
    int sid = -1;
    for (int i = 0; i < nunits && sid < 0; i++)
        for (int k = 0; k < units[i].nioapic; k++)
            if (units[i].ioapic_id[k] == ioapic_id)
                sid = units[i].ioapic_sid[k];
    if (sid < 0)
        return false;
    uint8_t vector = (uint8_t)*lo;
    bool level = (*lo >> 15) & 1;
    uint8_t dest = (uint8_t)(*hi >> 24);
    int h = pin_handle[ioapic_index][pin];
    if (h > 0) {
        /* Same pin again: rewrite the IRTE in place (vector/trigger/dest). */
        struct vtd_unit *u = &units[h >> 16];
        int idx = h & 0xFFFF;
        uint64_t f = spin_lock_irqsave(&u->lock);
        u->irt[idx * 2] = 1ull | (level ? 1ull << 4 : 0) | ((uint64_t)vector << 16) | ((uint64_t)dest << 40);
        vtd_clflush(NULL, &u->irt[idx * 2], 16);
        inv_iec(u, idx);
        spin_unlock_irqrestore(&u->lock, f);
    } else {
        h = vtd_ir_alloc((uint16_t)sid, vector, dest, level);
        if (h < 0)
            return false;
        pin_handle[ioapic_index][pin] = h;
    }
    uint32_t idx = (uint32_t)h & 0xFFFF;
    /* merge of 2.0a with 1.8: the delivery mode of the entry (fixed, or NMI
     * for the profiler's HPET pin) goes into the IRTE (bits 7:5). */
    uint32_t dlm = (*lo >> 8) & 7;
    if (dlm) {
        struct vtd_unit *u = &units[h >> 16];
        uint64_t f = spin_lock_irqsave(&u->lock);
        u->irt[idx * 2] = (u->irt[idx * 2] & ~(7ull << 5)) | ((uint64_t)dlm << 5);
        vtd_clflush(NULL, &u->irt[idx * 2], 16);
        inv_iec(u, (int)idx);
        spin_unlock_irqrestore(&u->lock, f);
    }
    /* Remappable RTE: vector kept (EOI matching), polarity/trigger/mask kept,
     * bit 11 = handle[15], bit 48 = format, bits 63:49 = handle[14:0]. */
    *lo = (*lo & ((1u << 13) | (1u << 15) | (1u << 16) | 0xFFu)) | ((idx >> 15) << 11);
    *hi = ((idx & 0x7FFF) << 17) | (1u << 16);
    return true;
}

static bool ir_enable(void)
{
    const struct acpi_info *a = acpi_info();
    for (int i = 0; i < nunits; i++)
        if (!units[i].qi || !(units[i].ecap & ECAP_IR))
            return false;
    /* Every IOAPIC must have a source id, or its interrupts could not be
     * delivered once compatibility format is blocked. */
    for (int k = 0; a && k < a->nioapics; k++) {
        bool found = false;
        for (int i = 0; i < nunits; i++)
            for (int j = 0; j < units[i].nioapic; j++)
                found |= units[i].ioapic_id[j] == a->ioapics[k].id;
        if (!found) {
            klog("iommu: IOAPIC %u has no DMAR device scope; interrupt remapping stays off", a->ioapics[k].id);
            return false;
        }
    }
    for (int i = 0; i < nunits; i++) {
        struct vtd_unit *u = &units[i];
        u->irt_phys = pmm_alloc_page();
        if (!u->irt_phys)
            return false;
        u->irt = phys_to_virt(u->irt_phys);
        vtd_clflush(NULL, u->irt, 4096);
        w64(u, R_IRTA, u->irt_phys | 7); /* 2^(7+1) = 256 entries, xAPIC mode (EIME = 0) */
        if (!gcmd(u, G_SIRTP, true, G_SIRTP))
            return false;
        uint64_t f = spin_lock_irqsave(&u->lock);
        inv_iec(u, -1);
        spin_unlock_irqrestore(&u->lock, f);
        /* Enable interrupt remapping with compatibility format still allowed,
         * so the IOAPIC keeps working until its RTEs are converted. GSTS.CFIS
         * is not reliably reflected on QEMU, so CFI is written best-effort. */
        w32(u, R_GCMD, (r32(u, R_GSTS) & G_ONESHOT_MASK) | G_CFI);
        if (!gcmd(u, G_IRE, true, G_IRE))
            return false;
        u->ir = true;
    }
    ir_active = true;
    ioapic_set_remap(ioapic_remap); /* converts every live RTE to remappable format */
    /* Block compatibility-format interrupts now that nothing uses them. */
    for (int i = 0; i < nunits; i++)
        w32(&units[i], R_GCMD, (r32(&units[i], R_GSTS) & G_ONESHOT_MASK & ~G_CFI));
    return true;
}

/* ---- bring-up ------------------------------------------------------------ */
static bool unit_init(struct vtd_unit *u, const struct dmar_unit *du, bool want_qi)
{
    u->base = du->base;
    u->lock = (struct spinlock){ 0, 0, &unit_cls, -1, 0 };
    u->regs = vmm_map_mmio(du->base, 4096, true);
    if (!u->regs)
        return false;
    u->ver = r32(u, R_VER);
    u->cap = r64(u, R_CAP);
    u->ecap = r64(u, R_ECAP);
    if (u->cap == ~0ull || !u->ver)
        return false;
    u->fro = (uint32_t)((u->cap >> 24) & 0x3FF) * 16;
    u->nfr = (uint32_t)((u->cap >> 40) & 0xFF) + 1;
    u->iro = (uint32_t)((u->ecap >> 8) & 0x3FF) * 16;
    uint32_t need = MAX(u->fro + u->nfr * 16, u->iro + 16);
    if (need > 4096) {
        u->regs = vmm_map_mmio(du->base, ALIGN_UP(need, 4096), true);
        if (!u->regs)
            return false;
    }
    resolve_scopes(u, du);
    uint32_t st = r32(u, R_GSTS);
    if (st & (G_TE | G_QIE | G_IRE)) {
        /* Left on by the firmware (pre-boot DMA protection): start over. */
        klog("iommu: unit %d: firmware left GSTS=%08x; disabling first", u->index, st);
        if (st & G_IRE)
            gcmd(u, G_IRE, false, G_IRE);
        if (st & G_TE)
            gcmd(u, G_TE, false, G_TE);
        if (st & G_QIE)
            gcmd(u, G_QIE, false, G_QIE);
    }
    u->root_phys = pmm_alloc_page();
    if (!u->root_phys)
        return false;
    u->root = phys_to_virt(u->root_phys);
    vtd_clflush(NULL, u->root, 4096);
    w64(u, R_RTADDR, u->root_phys); /* legacy (non-scalable) root table */
    if (!gcmd(u, G_SRTP, true, G_SRTP))
        return false;
    u->qi = want_qi && (u->ecap & ECAP_QI);
    if (u->qi) {
        u->iq_phys = pmm_alloc_page();
        u->qstat_phys = pmm_alloc_page();
        if (!u->iq_phys || !u->qstat_phys)
            return false;
        u->iq = phys_to_virt(u->iq_phys);
        u->qstat = phys_to_virt(u->qstat_phys);
        u->iq_tail = 0;
        w64(u, R_IQT, 0);
        w64(u, R_IQA, u->iq_phys); /* 4 KiB = 256 descriptors of 128 bits */
        if (!gcmd(u, G_QIE, true, G_QIE))
            return false;
    }
    uint64_t f = spin_lock_irqsave(&u->lock);
    write_buffer_flush(u);
    inv_context_global(u);
    inv_iotlb(u, 1, 0, 0, 0);
    spin_unlock_irqrestore(&u->lock, f);
    /* Faults: clear stale records, then the fault-event interrupt. */
    for (uint32_t k = 0; k < u->nfr; k++)
        w32(u, u->fro + k * 16 + 12, 1u << 31);
    w32(u, R_FSTS, FS_PFO | FS_IQE | FS_ICE | FS_ITE);
    u->fault_vector = vector_alloc(fault_irq, u);
    if (u->fault_vector > 0 && apic_active()) {
        w32(u, R_FEDATA, (uint32_t)u->fault_vector);
        w32(u, R_FEADDR, 0xFEE00000u | (apic_bsp_id() << 12));
        w32(u, R_FEUADDR, 0);
        w32(u, R_FECTL, 0); /* unmask */
    }
    if (!gcmd(u, G_TE, true, G_TE))
        return false;
    /* Protected memory regions (if the firmware set them) are no longer needed. */
    if (r32(u, R_PMEN) & (1u << 31)) {
        w32(u, R_PMEN, 0);
        for (uint32_t i = 0; i < SPIN_LIMIT && (r32(u, R_PMEN) & 1); i++)
            cpu_pause();
    }
    return true;
}

static bool option(const char *word)
{
    const char *v = boot_option("iommu");
    if (!v)
        return false;
    size_t n = strlen(word);
    for (const char *p = v; *p;) {
        const char *e = p;
        while (*e && *e != ',')
            e++;
        if ((size_t)(e - p) == n && !strncmp(p, word, n))
            return true;
        p = *e ? e + 1 : e;
    }
    return false;
}

bool iommu_init(void)
{
    const struct acpi_info *a = acpi_info();
    if (!a || !a->have_dmar) {
        k_snprintf(state, sizeof state, "no DMAR table");
        klog("iommu: no DMAR table: no IOMMU, device addresses are physical");
        return false;
    }
    const uint8_t *t = acpi_map_table(a->dmar_phys, a->dmar_len);
    int r = t ? dmar_parse(t, a->dmar_len, &dmar) : DMAR_E_SHORT;
    if (r != DMAR_OK) {
        k_snprintf(state, sizeof state, "DMAR rejected (%s)", dmar_strerror(r));
        klog("iommu: DMAR table rejected (%s); remapping off", dmar_strerror(r));
        return false;
    }
    klog("iommu: DMAR: host address width %u, flags %x, %d unit(s), %d RMRR(s), ATSR %s, %u skipped", dmar.haw,
         dmar.flags, dmar.nunits, dmar.nrmrr, dmar.has_atsr ? "yes" : "no", dmar.skipped);
    if (option("off")) {
        k_snprintf(state, sizeof state, "disabled (iommu=off)");
        klog("iommu: disabled by iommu=off: device addresses are physical");
        return false;
    }
    /* Page-table depth every unit supports (SAGAW bit 2: 4-level, bit 1: 3-level). */
    unsigned sagaw = 0x1F;
    for (int i = 0; i < dmar.nunits; i++) {
        struct vtd_unit probe = { 0 };
        volatile uint8_t *regs = vmm_map_mmio(dmar.units[i].base, 4096, true);
        if (!regs) {
            sagaw = 0;
            break;
        }
        probe.regs = regs;
        uint64_t cap = r64(&probe, R_CAP), ecap = r64(&probe, R_ECAP);
        sagaw &= (unsigned)((cap >> 8) & 0x1F);
        if (cap & CAP_CM)
            caching_mode = true;
        if (!(ecap & ECAP_C))
            coherent = false;
        if (!(ecap & ECAP_SC))
            snoop_ctl = false;
    }
    levels = (sagaw & 4) ? 4 : (sagaw & 2) ? 3 : 0;
    if (!levels) {
        k_snprintf(state, sizeof state, "unsupported (no common 3/4-level page tables)");
        klog("iommu: units support no common 39/48-bit page-table format; remapping off");
        return false;
    }
    bool want_qi = !option("noqi");
    for (int i = 0; i < dmar.nunits; i++) {
        struct vtd_unit *u = &units[i];
        u->index = i;
        if (!unit_init(u, &dmar.units[i], want_qi)) {
            klog("iommu: unit %d at %llx failed to initialise; remapping off", i,
                 (unsigned long long)dmar.units[i].base);
            for (int k = 0; k <= i; k++)
                if (units[k].regs && (r32(&units[k], R_GSTS) & G_TE))
                    gcmd(&units[k], G_TE, false, G_TE);
            k_snprintf(state, sizeof state, "failed");
            return false;
        }
        nunits++;
        klog("iommu: unit %d: VT-d %u.%u at %llx, cap %llx ecap %llx, %u fault records, %s invalidation%s%s, "
             "%d endpoint / %d bridge / %d IOAPIC scope(s)%s",
             i, (u->ver >> 4) & 0xF, u->ver & 0xF, (unsigned long long)u->base, (unsigned long long)u->cap,
             (unsigned long long)u->ecap, u->nfr, u->qi ? "queued" : "register", (u->cap & CAP_CM) ? ", caching mode" : "",
             (u->ecap & ECAP_C) ? ", coherent" : "", u->nep, u->nbr, u->nioapic, u->include_all ? ", INCLUDE_PCI_ALL" : "");
    }
    active = true;
    bool ir = false;
    if (option("nointremap"))
        klog("iommu: interrupt remapping disabled by iommu=nointremap");
    else if (!(dmar.flags & DMAR_FLAG_INTR_REMAP))
        klog("iommu: the DMAR table does not report interrupt remapping");
    else if (!apic_active())
        klog("iommu: no IOAPIC in use: interrupt remapping not needed");
    else
        ir = ir_enable();
    if (!ir && ir_active) {
        /* Half-enabled: compatibility interrupts must keep working. */
        for (int i = 0; i < nunits; i++)
            gcmd(&units[i], G_CFI, true, G_CFI);
    }
    k_snprintf(state, sizeof state, "VT-d on: %d unit(s), %d-level tables, %s invalidation, interrupt remapping %s",
               nunits, levels, units[0].qi ? "queued" : "register", ir_active ? (ir ? "on" : "partial") : "off");
    klog("iommu: %s; all device DMA is blocked until granted", state);
    TEST_EVENT("IOMMU on=1 units=%d levels=%d qi=%d ir=%d cm=%d coherent=%d", nunits, levels, units[0].qi ? 1 : 0,
               ir_active ? 1 : 0, caching_mode ? 1 : 0, coherent ? 1 : 0);
    return true;
}

/* Merge of 2.0a with 1.4 (D-2.0a-9): after S3 the units come back reset
 * while their tables (root, context, page tables, IRT, queue) are still in
 * RAM. Before any device or interrupt source resumes, point every unit at
 * them again and re-enable queued invalidation, the fault interrupt,
 * translation and interrupt remapping, with compatibility-format
 * interrupts blocked as at boot. Returns the number of units that failed. */
int vtd_resume(void)
{
    if (!active)
        return 0;
    int failed = 0;
    for (int i = 0; i < nunits; i++) {
        struct vtd_unit *u = &units[i];
        uint32_t st = r32(u, R_GSTS);
        if (st & G_IRE)
            gcmd(u, G_IRE, false, G_IRE); /* not reset (no S3 after all): start over */
        if (st & G_TE)
            gcmd(u, G_TE, false, G_TE);
        if (st & G_QIE)
            gcmd(u, G_QIE, false, G_QIE);
        w64(u, R_RTADDR, u->root_phys);
        bool ok = gcmd(u, G_SRTP, true, G_SRTP);
        if (ok && u->qi) {
            u->iq_tail = 0;
            w64(u, R_IQT, 0);
            w64(u, R_IQA, u->iq_phys);
            ok = gcmd(u, G_QIE, true, G_QIE);
        }
        if (ok) {
            uint64_t f = spin_lock_irqsave(&u->lock);
            write_buffer_flush(u);
            inv_context_global(u);
            inv_iotlb(u, 1, 0, 0, 0);
            spin_unlock_irqrestore(&u->lock, f);
            for (uint32_t k = 0; k < u->nfr; k++)
                w32(u, u->fro + k * 16 + 12, 1u << 31);
            w32(u, R_FSTS, FS_PFO | FS_IQE | FS_ICE | FS_ITE);
            if (u->fault_vector > 0 && apic_active()) {
                w32(u, R_FEDATA, (uint32_t)u->fault_vector);
                w32(u, R_FEADDR, 0xFEE00000u | (apic_bsp_id() << 12));
                w32(u, R_FEUADDR, 0);
                w32(u, R_FECTL, 0);
            }
            ok = gcmd(u, G_TE, true, G_TE);
        }
        if (ok && u->ir) {
            w64(u, R_IRTA, u->irt_phys | 7);
            ok = gcmd(u, G_SIRTP, true, G_SIRTP);
            if (ok) {
                uint64_t f = spin_lock_irqsave(&u->lock);
                inv_iec(u, -1);
                spin_unlock_irqrestore(&u->lock, f);
                ok = gcmd(u, G_IRE, true, G_IRE);
                w32(u, R_GCMD, (r32(u, R_GSTS) & G_ONESHOT_MASK & ~G_CFI));
            }
        }
        if (!ok) {
            klog("iommu: unit %d did not come back after resume", i);
            failed++;
        }
    }
    klog("iommu: resumed %d unit(s)%s", nunits - failed, ir_active ? ", interrupt remapping on" : "");
    TEST_EVENT("IOMMU_RESUME units=%d failed=%d ir=%d", nunits, failed, ir_active ? 1 : 0);
    return failed;
}

/* RMRR regions for a requester (identity-mapped into its domain by dma.c). */
int vtd_rmrr_count(uint16_t sid, uint64_t *base, uint64_t *limit, int max)
{
    int n = 0;
    for (int i = 0; i < dmar.nrmrr; i++)
        for (int k = 0; k < dmar.rmrr[i].nscopes; k++) {
            uint8_t b, d, f;
            if (dmar.rmrr[i].scopes[k].type != DMAR_SCOPE_ENDPOINT || !resolve(&dmar.rmrr[i].scopes[k], &b, &d, &f))
                continue;
            if ((uint16_t)(b << 8 | d << 3 | f) == sid && n < max) {
                base[n] = dmar.rmrr[i].base;
                limit[n] = dmar.rmrr[i].limit;
                n++;
            }
        }
    return n;
}

size_t vtd_describe(char *b, size_t cap)
{
    size_t n = (size_t)k_snprintf(b, cap, "iommu state=\"%s\" active=%d ir=%d levels=%d cm=%d coherent=%d units=%d\n",
                                  state, active ? 1 : 0, ir_active ? 1 : 0, levels, caching_mode ? 1 : 0,
                                  coherent ? 1 : 0, nunits);
    for (int i = 0; i < nunits && n < cap; i++) {
        struct vtd_unit *u = &units[i];
        n += (size_t)k_snprintf(b + n, cap - n,
                                "iommu-unit index=%d ver=%u.%u qi=%d ir=%d nfr=%u inv_ctx=%llu inv_iotlb=%llu "
                                "inv_iec=%llu inv_waits=%llu qi_errors=%llu faults=%llu fault_irqs=%llu irtes=%d\n",
                                i, (u->ver >> 4) & 0xF, u->ver & 0xF, u->qi ? 1 : 0, u->ir ? 1 : 0, u->nfr,
                                (unsigned long long)u->inv_ctx, (unsigned long long)u->inv_iotlb,
                                (unsigned long long)u->inv_iec, (unsigned long long)u->inv_waits,
                                (unsigned long long)u->qi_errors, (unsigned long long)u->faults,
                                (unsigned long long)u->fault_irqs, u->nirte);
    }
    return n;
}
