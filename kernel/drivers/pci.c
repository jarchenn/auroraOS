/* PCI: configuration mechanism #1, a scan of every bus, BAR decoding,
 * capabilities and interrupt set-up (MSI-X, MSI, INTx fallback; 0.8d). */
#include "drivers/pci.h"
#include "drivers/apic.h"
#include "drivers/acpi.h"
#include "drivers/acpi_tables.h"
#include "drivers/iommu.h"
#include "arch/cpu.h"
#include "arch/x86_64/io.h"
#include "memory/virtual.h"
#include "core/log.h"
#include "core/boot.h"
#include "drivers/acpi_aml.h"
#include "lib.h"

static struct pci_dev devs[PCI_MAX_DEVICES];
static int ndevs;
static volatile uint32_t cfg_lock;
int g_pci_irq_limit = PCI_IRQ_MSIX;

static uint64_t cfg_acquire(void)
{
    uint64_t f = irq_save();
    while (__atomic_exchange_n(&cfg_lock, 1, __ATOMIC_ACQUIRE))
        cpu_pause();
    return f;
}

static void cfg_release(uint64_t f)
{
    __atomic_store_n(&cfg_lock, 0, __ATOMIC_RELEASE);
    irq_restore(f);
}

static uint32_t addr_of(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    return 0x80000000u | (uint32_t)bus << 16 | (uint32_t)dev << 11 | (uint32_t)fn << 8 | (off & 0xFC);
}

static uint32_t cfg_read(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    uint64_t f = cfg_acquire();
    outl_cf8(addr_of(bus, dev, fn, off));
    uint32_t v = inl(0xCFC);
    cfg_release(f);
    return v;
}

uint32_t pci_read32(const struct pci_dev *d, uint8_t off) { return cfg_read(d->bus, d->dev, d->fn, off); }
uint16_t pci_read16(const struct pci_dev *d, uint8_t off) { return (uint16_t)(pci_read32(d, off) >> ((off & 2) * 8)); }
uint8_t pci_read8(const struct pci_dev *d, uint8_t off) { return (uint8_t)(pci_read32(d, off) >> ((off & 3) * 8)); }

void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v)
{
    uint64_t f = cfg_acquire();
    outl_cf8(addr_of(d->bus, d->dev, d->fn, off));
    outl(0xCFC, v);
    cfg_release(f);
}

void pci_write16(const struct pci_dev *d, uint8_t off, uint16_t v)
{
    uint64_t f = cfg_acquire();
    outl_cf8(addr_of(d->bus, d->dev, d->fn, off));
    outw((uint16_t)(0xCFC + (off & 2)), v);
    cfg_release(f);
}

void pci_write8(const struct pci_dev *d, uint8_t off, uint8_t v)
{
    uint64_t f = cfg_acquire();
    outl_cf8(addr_of(d->bus, d->dev, d->fn, off));
    outb((uint16_t)(0xCFC + (off & 3)), v);
    cfg_release(f);
}

uint8_t pci_find_cap(const struct pci_dev *d, uint8_t id)
{
    if (!(pci_read16(d, 6) & 0x10)) /* status: capability list */
        return 0;
    uint8_t p = pci_read8(d, 0x34) & 0xFC;
    for (int guard = 0; p && guard < 48; guard++) {
        if (pci_read8(d, p) == id)
            return p;
        p = pci_read8(d, (uint8_t)(p + 1)) & 0xFC;
    }
    return 0;
}

void pci_init(void)
{
    ndevs = 0;
    const char *irq = boot_option("pci");
    if (irq && !strcmp(irq, "nomsi"))
        g_pci_irq_limit = PCI_IRQ_INTX;
    else if (irq && !strcmp(irq, "nomsix"))
        g_pci_irq_limit = PCI_IRQ_MSI;
    for (int bus = 0; bus < 256; bus++) {
        for (int dev = 0; dev < 32; dev++) {
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = cfg_read((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0)
                        break; /* no device */
                    continue;
                }
                if (ndevs < PCI_MAX_DEVICES) {
                    struct pci_dev *d = &devs[ndevs++];
                    d->bus = (uint8_t)bus;
                    d->dev = (uint8_t)dev;
                    d->fn = (uint8_t)fn;
                    d->vendor = (uint16_t)id;
                    d->device = (uint16_t)(id >> 16);
                    uint32_t cls = cfg_read(d->bus, d->dev, d->fn, 8);
                    d->class_code = (uint8_t)(cls >> 24);
                    d->subclass = (uint8_t)(cls >> 16);
                    d->prog_if = (uint8_t)(cls >> 8);
                    bool normal = ((cfg_read(d->bus, d->dev, d->fn, 0x0C) >> 16) & 0x7F) == 0;
                    for (int b = 0; b < 6; b++)
                        d->bar[b] = normal ? cfg_read(d->bus, d->dev, d->fn, (uint8_t)(0x10 + 4 * b)) : 0;
                    uint32_t il = cfg_read(d->bus, d->dev, d->fn, 0x3C);
                    d->irq_line = (uint8_t)il;
                    d->irq_pin = (uint8_t)(il >> 8);
                    d->msi_cap = pci_find_cap(d, 0x05);
                    d->msix_cap = pci_find_cap(d, 0x11);
                    d->pcie_cap = pci_find_cap(d, 0x10);
                }
                if (fn == 0 && !((cfg_read((uint8_t)bus, (uint8_t)dev, 0, 0x0C) >> 16) & 0x80))
                    break; /* single-function device */
            }
        }
    }
    klog("pci: %d device(s), interrupts: %s allowed", ndevs,
         g_pci_irq_limit == PCI_IRQ_MSIX ? "MSI-X/MSI/INTx" : g_pci_irq_limit == PCI_IRQ_MSI ? "MSI/INTx" : "INTx only");
    for (int i = 0; i < ndevs; i++)
        klog("  pci %02x:%02x.%x %04x:%04x class %02x.%02x.%02x%s%s%s", devs[i].bus, devs[i].dev, devs[i].fn,
             devs[i].vendor, devs[i].device, devs[i].class_code, devs[i].subclass, devs[i].prog_if,
             devs[i].msix_cap ? " msix" : "", devs[i].msi_cap ? " msi" : "", devs[i].pcie_cap ? " pcie" : "");
}

int pci_count(void) { return ndevs; }
const struct pci_dev *pci_at(int i) { return (i >= 0 && i < ndevs) ? &devs[i] : NULL; }

const struct pci_dev *pci_find(uint16_t vendor, uint16_t device)
{
    for (int i = 0; i < ndevs; i++)
        if (devs[i].vendor == vendor && devs[i].device == device)
            return &devs[i];
    return NULL;
}

const struct pci_dev *pci_find_class(uint8_t cls, uint8_t sub, uint8_t prog_if, int nth)
{
    for (int i = 0; i < ndevs; i++)
        if (devs[i].class_code == cls && devs[i].subclass == sub && (prog_if == 0xFF || devs[i].prog_if == prog_if))
            if (nth-- == 0)
                return &devs[i];
    return NULL;
}

void pci_enable(const struct pci_dev *d)
{
    uint16_t cmd = pci_read16(d, 4);
    cmd |= 0x1 | 0x4; /* I/O space, bus master */
    pci_write16(d, 4, cmd);
}

void pci_enable_mmio(const struct pci_dev *d)
{
    uint16_t cmd = pci_read16(d, 4);
    cmd |= 0x2 | 0x4; /* memory space, bus master */
    pci_write16(d, 4, cmd);
}

uint16_t pci_io_bar(const struct pci_dev *d, int index)
{
    if (index < 0 || index > 5 || !(d->bar[index] & 1))
        return 0;
    return (uint16_t)(d->bar[index] & 0xFFFC);
}

bool pci_bar_info(const struct pci_dev *d, int index, uint64_t *base, uint64_t *size, bool *io)
{
    if (index < 0 || index > 5)
        return false;
    uint8_t off = (uint8_t)(0x10 + 4 * index);
    uint32_t lo = pci_read32(d, off);
    bool is_io = lo & 1;
    bool is64 = !is_io && ((lo >> 1) & 3) == 2;
    if (is64 && index == 5)
        return false;
    uint32_t hi = is64 ? pci_read32(d, (uint8_t)(off + 4)) : 0;
    /* Size: write all ones with decoding off, read back, restore. */
    uint16_t cmd = pci_read16(d, 4);
    pci_write16(d, 4, (uint16_t)(cmd & ~3u));
    pci_write32(d, off, 0xFFFFFFFFu);
    uint32_t mlo = pci_read32(d, off);
    pci_write32(d, off, lo);
    uint32_t mhi = 0xFFFFFFFFu;
    if (is64) {
        pci_write32(d, (uint8_t)(off + 4), 0xFFFFFFFFu);
        mhi = pci_read32(d, (uint8_t)(off + 4));
        pci_write32(d, (uint8_t)(off + 4), hi);
    }
    pci_write16(d, 4, cmd);
    uint64_t mask = is_io ? (uint64_t)(mlo & ~3u) | 0xFFFFFFFF00000000ull
                          : ((uint64_t)mhi << 32) | (mlo & ~15u);
    uint64_t b = is_io ? (lo & ~3u) : (((uint64_t)hi << 32) | (lo & ~15u));
    if (!mask || ((mask & 0xFFFFFFFFu) == 0 && !is64))
        return false;
    uint64_t sz = ~mask + 1;
    if (is_io)
        sz &= 0xFFFF;
    if (!sz || !b)
        return false;
    *base = b;
    *size = sz;
    *io = is_io;
    return true;
}

void *pci_map_bar(const struct pci_dev *d, int index, uint64_t *size)
{
    uint64_t base, sz;
    bool io;
    if (!pci_bar_info(d, index, &base, &sz, &io) || io)
        return NULL;
    if (sz > (64ull << 20))
        sz = 64ull << 20; /* nothing Aurora drives needs more */
    if (size)
        *size = sz;
    return vmm_map_mmio(base, (size_t)sz, true);
}

/* ---- interrupts ------------------------------------------------------------ */

const char *pci_irq_mode_name(int mode)
{
    switch (mode) {
    case PCI_IRQ_MSIX: return "msix";
    case PCI_IRQ_MSI: return "msi";
    case PCI_IRQ_INTX: return "intx";
    default: return "none";
    }
}

static struct pci_irq *vec_owner[256];

static void vec_entry(void *ctx)
{
    struct pci_irq *irq = ctx;
    /* MSI/MSI-X: the vector identifies the entry. */
    __atomic_add_fetch(&irq->count[0], 1, __ATOMIC_RELAXED);
    irq->fn(irq->ctx, 0);
}

/* One vector per MSI-X entry: a small trampoline table maps vector -> entry. */
static void msix_entry(void *ctx)
{
    uintptr_t packed = (uintptr_t)ctx;
    struct pci_irq *irq = vec_owner[packed & 0xFF];
    if (!irq)
        return;
    int idx = (int)(packed >> 8);
    __atomic_add_fetch(&irq->count[idx], 1, __ATOMIC_RELAXED);
    irq->fn(irq->ctx, idx);
}

/* INTx: GSIs may be shared, so every handler on the line is called. */
#define INTX_LINES 8
#define INTX_SHARE 6
static struct pci_irq_slot { /* named: see D-1.1-12 */
    uint32_t gsi;
    int vector;
    int n;
    struct pci_irq *users[INTX_SHARE];
} intx[INTX_LINES];
static int nintx;

static void intx_entry(void *ctx)
{
    int li = (int)(uintptr_t)ctx;
    for (int i = 0; i < intx[li].n; i++) {
        struct pci_irq *irq = intx[li].users[i];
        __atomic_add_fetch(&irq->count[0], 1, __ATOMIC_RELAXED);
        irq->fn(irq->ctx, 0);
    }
}

/* The MSI address/data pair for one vector. 2.0a: with VT-d interrupt
 * remapping on, a remappable-format message whose IRTE accepts it only
 * from this requester (source-id verification); otherwise the classic
 * compatibility format (physical destination = the boot CPU). */
static bool msi_message(const struct pci_dev *d, uint8_t vector, uint32_t *addr, uint32_t *data)
{
    if (vtd_ir_active()) {
        int h = vtd_ir_alloc((uint16_t)(d->bus << 8 | d->dev << 3 | d->fn), vector, (uint8_t)apic_bsp_id(), false);
        if (h < 0) {
            klog("pci %02x:%02x.%x: no interrupt-remapping entry left", d->bus, d->dev, d->fn);
            return false;
        }
        *addr = vtd_ir_msi_addr(h);
        *data = 0;
        return true;
    }
    *addr = 0xFEE00000u | (apic_bsp_id() << 12);
    *data = vector;
    return true;
}

static bool setup_msix(const struct pci_dev *d, int want, struct pci_irq *irq)
{
    uint8_t c = d->msix_cap;
    uint16_t ctl = pci_read16(d, (uint8_t)(c + 2));
    int size = (ctl & 0x7FF) + 1;
    uint32_t tbl = pci_read32(d, (uint8_t)(c + 4));
    int bir = tbl & 7;
    uint64_t bar_sz;
    uint8_t *bar = pci_map_bar(d, bir, &bar_sz);
    if (!bar || (tbl & ~7u) + (uint64_t)size * 16 > bar_sz)
        return false;
    volatile uint32_t *t = (volatile uint32_t *)(bar + (tbl & ~7u));
    int n = want < size ? want : size;
    if (n > PCI_IRQ_MAXVEC)
        n = PCI_IRQ_MAXVEC;
    for (int i = 0; i < n; i++) {
        int v = vector_alloc(msix_entry, (void *)(uintptr_t)0); /* ctx fixed below */
        if (v < 0)
            return false;
        irq->vector[i] = (uint8_t)v;
    }
    irq->nvec = n;
    irq->msix_table = t;
    /* Function mask while programming, then enable. */
    pci_write16(d, (uint8_t)(c + 2), (uint16_t)(ctl | 0x8000 | 0x4000));
    for (int i = 0; i < size; i++)
        t[i * 4 + 3] |= 1; /* mask every entry */
    for (int i = 0; i < n; i++) {
        uint32_t addr, data;
        if (!msi_message(d, irq->vector[i], &addr, &data)) {
            pci_write16(d, (uint8_t)(c + 2), ctl); /* leave MSI-X off */
            return false;
        }
        vec_owner[irq->vector[i]] = irq;
        irq->msg_addr[i] = addr;
        irq->msg_data[i] = data;
        t[i * 4 + 0] = addr;
        t[i * 4 + 1] = 0;
        t[i * 4 + 2] = data;
        t[i * 4 + 3] &= ~1u;
    }
    pci_write16(d, (uint8_t)(c + 2), (uint16_t)((ctl | 0x8000) & ~0x4000));
    return true;
}

static bool setup_msi(const struct pci_dev *d, struct pci_irq *irq)
{
    uint8_t c = d->msi_cap;
    uint16_t ctl = pci_read16(d, (uint8_t)(c + 2));
    int v = vector_alloc(vec_entry, irq);
    if (v < 0)
        return false;
    irq->vector[0] = (uint8_t)v;
    irq->nvec = 1;
    bool is64 = ctl & 0x80;
    uint32_t addr, data;
    if (!msi_message(d, (uint8_t)v, &addr, &data))
        return false;
    pci_write32(d, (uint8_t)(c + 4), addr);
    if (is64) {
        pci_write32(d, (uint8_t)(c + 8), 0);
        pci_write16(d, (uint8_t)(c + 12), (uint16_t)data);
    } else {
        pci_write16(d, (uint8_t)(c + 8), (uint16_t)data);
    }
    if (ctl & 0x100) /* per-vector masking: unmask vector 0 */
        pci_write32(d, (uint8_t)(c + (is64 ? 16 : 12)), 0);
    ctl = (uint16_t)((ctl & ~0x70u) | 1); /* one message, enable */
    pci_write16(d, (uint8_t)(c + 2), ctl);
    return true;
}

static bool setup_intx(const struct pci_dev *d, struct pci_irq *irq)
{
    if (!d->irq_pin || !apic_active())
        return false;
    /* 1.4: the ACPI _PRT (through its link devices) gives the GSI, trigger
     * and polarity (D-1.4-4). Without a route, fall back to the 0.8 rule:
     * the firmware's Interrupt Line (an ISA IRQ) through the MADT
     * overrides, level triggered, active high (D-0.8-3). */
    uint32_t gsi;
    bool level = true, active_low = false;
    const char *how = "_PRT";
    if (!acpi_pci_route(d->bus, d->dev, d->irq_pin, &gsi, &level, &active_low)) {
        if (d->irq_line == 0 || d->irq_line >= 16)
            return false;
        const struct acpi_info *a = acpi_info();
        uint16_t flags = 0;
        gsi = a ? acpi_isa_gsi(a, d->irq_line, &flags) : d->irq_line;
        level = true;
        active_low = false;
        how = "Interrupt Line";
    }
    klog("pci %02x:%02x.%x: INTx pin %c -> GSI %u (%s, %s, active %s)", d->bus, d->dev, d->fn, 'A' + d->irq_pin - 1,
         gsi, how, level ? "level" : "edge", active_low ? "low" : "high");
    int li = -1;
    for (int i = 0; i < nintx; i++)
        if (intx[i].gsi == gsi)
            li = i;
    if (li < 0) {
        if (nintx >= INTX_LINES)
            return false;
        li = nintx;
        int v = vector_alloc(intx_entry, (void *)(uintptr_t)li);
        if (v < 0)
            return false;
        intx[li].gsi = gsi;
        intx[li].vector = v;
        intx[li].n = 0;
        nintx++;
    }
    if (intx[li].n >= INTX_SHARE)
        return false;
    irq->gsi = gsi;
    irq->vector[0] = (uint8_t)intx[li].vector;
    irq->nvec = 1;
    __atomic_store_n(&intx[li].users[intx[li].n], irq, __ATOMIC_RELEASE);
    __atomic_add_fetch(&intx[li].n, 1, __ATOMIC_RELEASE);
    if (!ioapic_route_gsi(gsi, (uint8_t)intx[li].vector, level, active_low))
        return false;
    pci_write16(d, 4, (uint16_t)(pci_read16(d, 4) & ~0x400u)); /* INTx enabled */
    return true;
}

#define MAX_IRQ_USERS 24
static struct pci_irq *irq_users[MAX_IRQ_USERS];
static int nirq_users;

int pci_irq_setup(const struct pci_dev *d, int want, pci_irq_fn fn, void *ctx, struct pci_irq *out)
{
    bool known = false;
    for (int i = 0; i < nirq_users; i++)
        known |= irq_users[i] == out;
    if (!known && nirq_users < MAX_IRQ_USERS)
        irq_users[nirq_users++] = out; /* 1.4: re-programmed after S3 */
    memset(out, 0, sizeof *out);
    out->dev = d;
    out->fn = fn;
    out->ctx = ctx;
    if (!apic_active())
        return PCI_IRQ_NONE;
    if (want < 1)
        want = 1;
    if (g_pci_irq_limit <= PCI_IRQ_MSIX && d->msix_cap && setup_msix(d, want, out)) {
        /* Rewire the trampolines now that the owner is known. */
        for (int i = 0; i < out->nvec; i++) {
            int v = out->vector[i];
            vector_set_ctx(v, (void *)(uintptr_t)(v | (i << 8)));
        }
        if (d->msi_cap)
            pci_write16(d, (uint8_t)(d->msi_cap + 2), (uint16_t)(pci_read16(d, (uint8_t)(d->msi_cap + 2)) & ~1u));
        pci_write16(d, 4, (uint16_t)(pci_read16(d, 4) | 0x400)); /* INTx disabled */
        out->mode = PCI_IRQ_MSIX;
    } else if (g_pci_irq_limit <= PCI_IRQ_MSI && d->msi_cap && setup_msi(d, out)) {
        pci_write16(d, 4, (uint16_t)(pci_read16(d, 4) | 0x400));
        out->mode = PCI_IRQ_MSI;
    } else if (setup_intx(d, out)) {
        out->mode = PCI_IRQ_INTX;
    } else {
        out->mode = PCI_IRQ_NONE;
    }
    klog("pci %02x:%02x.%x: interrupts via %s (%d vector(s), first 0x%x)", d->bus, d->dev, d->fn,
         pci_irq_mode_name(out->mode), out->nvec, out->nvec ? out->vector[0] : 0);
    return out->mode;
}

void pci_irq_mask(struct pci_irq *irq, int index, bool masked)
{
    if (irq->mode != PCI_IRQ_MSIX || index >= irq->nvec)
        return;
    volatile uint32_t *e = irq->msix_table + index * 4 + 3;
    *e = masked ? (*e | 1) : (*e & ~1u);
}

/* ---- 1.4: S3 ------------------------------------------------------------------ */
/* What a device reset loses (Linux's pci_save_state, D-1.4-3): the standard
 * header (BARs, command, bus numbers and windows of bridges, interrupt line),
 * the MSI capability, the MSI-X control word (the MSI-X table lives in a BAR
 * and is rewritten from the vectors the driver was given) and the PCIe
 * device control registers. */
static struct {
    uint32_t hdr[16];
    uint32_t msi[6];
    uint16_t msix_ctl;
    uint16_t pcie_devctl, pcie_devctl2;
} saved[PCI_MAX_DEVICES];

void pci_suspend_all(void)
{
    for (int i = 0; i < ndevs; i++) {
        const struct pci_dev *d = &devs[i];
        for (int k = 0; k < 16; k++)
            saved[i].hdr[k] = pci_read32(d, (uint8_t)(4 * k));
        if (d->msi_cap)
            for (int k = 0; k < 6; k++)
                saved[i].msi[k] = pci_read32(d, (uint8_t)(d->msi_cap + 4 * k));
        if (d->msix_cap)
            saved[i].msix_ctl = pci_read16(d, (uint8_t)(d->msix_cap + 2));
        if (d->pcie_cap) {
            saved[i].pcie_devctl = pci_read16(d, (uint8_t)(d->pcie_cap + 8));
            saved[i].pcie_devctl2 = pci_read16(d, (uint8_t)(d->pcie_cap + 0x28));
        }
    }
}

static void restore_msix_table(struct pci_irq *irq)
{
    if (irq->mode != PCI_IRQ_MSIX || !irq->msix_table)
        return;
    volatile uint32_t *t = irq->msix_table;
    const struct pci_dev *d = irq->dev;
    uint16_t ctl = pci_read16(d, (uint8_t)(d->msix_cap + 2));
    int size = (ctl & 0x7FF) + 1;
    pci_write16(d, (uint8_t)(d->msix_cap + 2), (uint16_t)(ctl | 0x8000 | 0x4000)); /* function mask */
    for (int i = 0; i < size; i++)
        t[i * 4 + 3] |= 1;
    for (int i = 0; i < irq->nvec; i++) {
        /* merge of 1.4 with 2.0a: the message as programmed (with interrupt
         * remapping it names the device's IRTE, which is still in place) */
        t[i * 4 + 0] = irq->msg_addr[i];
        t[i * 4 + 1] = 0;
        t[i * 4 + 2] = irq->msg_data[i];
        t[i * 4 + 3] &= ~1u;
    }
    pci_write16(d, (uint8_t)(d->msix_cap + 2), (uint16_t)((ctl | 0x8000) & ~0x4000));
}

int pci_resume_all(void)
{
    int changed = 0;
    for (int i = 0; i < ndevs; i++) {
        const struct pci_dev *d = &devs[i];
        uint32_t id = pci_read32(d, 0);
        if (id != saved[i].hdr[0]) {
            klog("pci %02x:%02x.%x: id %08x after resume (was %08x); not restored", d->bus, d->dev, d->fn, id,
                 saved[i].hdr[0]);
            continue;
        }
        /* Decoding off while the BARs go back; command register last. */
        pci_write16(d, 4, (uint16_t)(pci_read16(d, 4) & ~7u));
        for (int k = 15; k >= 3; k--) {
            uint32_t now = pci_read32(d, (uint8_t)(4 * k));
            if (now != saved[i].hdr[k]) {
                pci_write32(d, (uint8_t)(4 * k), saved[i].hdr[k]);
                changed++;
            }
        }
        if (d->pcie_cap) {
            pci_write16(d, (uint8_t)(d->pcie_cap + 8), saved[i].pcie_devctl);
            pci_write16(d, (uint8_t)(d->pcie_cap + 0x28), saved[i].pcie_devctl2);
        }
        if (d->msi_cap) {
            for (int k = 1; k < 6; k++)
                pci_write32(d, (uint8_t)(d->msi_cap + 4 * k), saved[i].msi[k]);
            pci_write16(d, (uint8_t)(d->msi_cap + 2), (uint16_t)(saved[i].msi[0] >> 16));
        }
        pci_write16(d, 4, (uint16_t)saved[i].hdr[1]);
        if (d->msix_cap)
            pci_write16(d, (uint8_t)(d->msix_cap + 2), saved[i].msix_ctl);
    }
    for (int i = 0; i < nirq_users; i++)
        restore_msix_table(irq_users[i]);
    return changed;
}
