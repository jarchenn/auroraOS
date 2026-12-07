#ifndef AURORA_PCI_H
#define AURORA_PCI_H
#include "types.h"

/* PCI configuration access through ports 0xCF8/0xCFC (configuration
 * mechanism #1). Since 0.8 the scan covers every bus, BARs are decoded
 * (I/O, 32- and 64-bit memory), capabilities are walked, and devices get
 * interrupts through MSI-X, then MSI, with legacy INTx as the fallback
 * (D-0.8-3). */
struct pci_dev {
    uint8_t bus, dev, fn;
    uint16_t vendor, device;
    uint8_t class_code, subclass, prog_if, irq_line, irq_pin;
    uint32_t bar[6];
    uint8_t msi_cap, msix_cap, pcie_cap; /* config offsets, 0 = absent */
};

#define PCI_MAX_DEVICES 64

void pci_init(void);
int pci_count(void);
const struct pci_dev *pci_at(int i);
const struct pci_dev *pci_find(uint16_t vendor, uint16_t device);
/* nth device with this class/subclass (prog_if 0xFF = any). */
const struct pci_dev *pci_find_class(uint8_t cls, uint8_t sub, uint8_t prog_if, int nth);
uint32_t pci_read32(const struct pci_dev *d, uint8_t off);
uint16_t pci_read16(const struct pci_dev *d, uint8_t off);
uint8_t pci_read8(const struct pci_dev *d, uint8_t off);
void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v);
void pci_write16(const struct pci_dev *d, uint8_t off, uint16_t v);
void pci_write8(const struct pci_dev *d, uint8_t off, uint8_t v);
/* Enables I/O decoding and bus mastering (DMA). */
void pci_enable(const struct pci_dev *d);
/* Enables memory decoding and bus mastering. */
void pci_enable_mmio(const struct pci_dev *d);
/* Port base of an I/O BAR, or 0 if the BAR is not an I/O BAR. */
uint16_t pci_io_bar(const struct pci_dev *d, int index);
/* Decodes a BAR (sizing it by the all-ones probe). false if unused. */
bool pci_bar_info(const struct pci_dev *d, int index, uint64_t *base, uint64_t *size, bool *io);
/* Maps a memory BAR uncached; NULL if absent or not memory. */
void *pci_map_bar(const struct pci_dev *d, int index, uint64_t *size);
uint8_t pci_find_cap(const struct pci_dev *d, uint8_t id);

/* ---- interrupts (0.8d) ------------------------------------------------ */
enum { PCI_IRQ_NONE = 0, PCI_IRQ_MSIX, PCI_IRQ_MSI, PCI_IRQ_INTX };
#define PCI_IRQ_MAXVEC 4
typedef void (*pci_irq_fn)(void *ctx, int index);

struct pci_irq {
    int mode;
    int nvec;
    uint8_t vector[PCI_IRQ_MAXVEC];
    uint32_t gsi; /* INTx only */
    volatile uint32_t *msix_table;
    uint32_t msg_addr[PCI_IRQ_MAXVEC], msg_data[PCI_IRQ_MAXVEC]; /* as programmed (S3 restores them) */
    const struct pci_dev *dev;
    pci_irq_fn fn;
    void *ctx;
    uint64_t count[PCI_IRQ_MAXVEC];
};

/* Allowed modes: the kernel command line `pci=nomsix` skips MSI-X,
 * `pci=nomsi` skips both (INTx only). */
extern int g_pci_irq_limit; /* lowest-numbered mode allowed: PCI_IRQ_MSIX..INTX */

/* Sets up `want` vectors (MSI-X), falling back to one MSI vector, then to
 * INTx (level triggered, possibly shared: fn must check the device's own
 * status). Returns the mode or PCI_IRQ_NONE. The handler runs in IRQ
 * context without the BKL. */
int pci_irq_setup(const struct pci_dev *d, int want, pci_irq_fn fn, void *ctx, struct pci_irq *out);
const char *pci_irq_mode_name(int mode);
/* Masks or unmasks one MSI-X entry (no-op for other modes). */
void pci_irq_mask(struct pci_irq *irq, int index, bool masked);

/* 1.4 S3: saves every function's configuration (after the drivers'
 * suspend hooks) and restores it on wake (before their resume hooks),
 * including MSI and the MSI-X tables. Returns registers rewritten. */
void pci_suspend_all(void);
int pci_resume_all(void);

#endif
