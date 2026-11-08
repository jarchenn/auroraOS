/* AHCI (SATA) driver, 0.8d. One command slot per port, used synchronously:
 * the command is issued, then the CPU spins until the port's interrupt
 * (MSI, or INTx) has been seen and the slot's CI bit is clear (D-0.8-4).
 * READ/WRITE DMA EXT with one PRD per 4 KiB page of a contiguous bounce
 * buffer, FLUSH CACHE EXT, IDENTIFY. ATA disks only (no ATAPI). */
#include "drivers/ahci.h"
#include "drivers/blkdev.h"
#include "drivers/pci.h"
#include "drivers/virtio.h" /* dma_alloc */
#include "core/time.h"
#include "core/log.h"
#include "arch/x86_64/io.h"
#include "core/devpm.h"
#include "lib.h"

#define MAX_PORTS 4
#define MAX_SECTORS 128 /* 64 KiB per command */
#define TIMEOUT_MS 5000

/* HBA registers */
#define CAP 0x00
#define GHC 0x04
#define IS 0x08
#define PI 0x0C
#define CAP2 0x24
#define BOHC 0x28
/* port registers (0x100 + 0x80 * n) */
#define P_CLB 0x00
#define P_CLBU 0x04
#define P_FB 0x08
#define P_FBU 0x0C
#define P_IS 0x10
#define P_IE 0x14
#define P_CMD 0x18
#define P_TFD 0x20
#define P_SIG 0x24
#define P_SSTS 0x28
#define P_SERR 0x30
#define P_CI 0x38

#define CMD_ST 1u
#define CMD_FRE (1u << 4)
#define CMD_FR (1u << 14)
#define CMD_CR (1u << 15)

struct port {
    struct blkdev bd;
    int n;
    volatile uint8_t *regs;
    uint8_t *mem; /* [0,1K) command list, [1K,1K+256) FIS, [2K,..) command table, [8K, 8K+64K) data */
    phys_addr_t mem_phys;
    bool lba48;
    uint64_t cmds, irq_waits, irq_missed;
};

static volatile uint8_t *abar;
static struct pci_irq irq;
static volatile uint64_t irq_events;
static struct port ports[MAX_PORTS];
static int nports;

static uint32_t hr(unsigned off) { return *(volatile uint32_t *)(abar + off); }
static void hw(unsigned off, uint32_t v) { *(volatile uint32_t *)(abar + off) = v; }
static uint32_t pr(struct port *p, unsigned off) { return *(volatile uint32_t *)(p->regs + off); }
static void pw(struct port *p, unsigned off, uint32_t v) { *(volatile uint32_t *)(p->regs + off) = v; }

static void on_irq(void *ctx, int index)
{
    UNUSED(ctx);
    UNUSED(index);
    uint32_t is = hr(IS);
    if (!is)
        return; /* shared INTx line, not ours */
    for (int i = 0; i < 32; i++)
        if (is & (1u << i)) {
            volatile uint32_t *pis = (volatile uint32_t *)(abar + 0x100 + 0x80 * i + P_IS);
            *pis = *pis; /* write-1-to-clear */
        }
    hw(IS, is);
    __atomic_add_fetch(&irq_events, 1, __ATOMIC_RELEASE);
}

static bool wait_clear(struct port *p, unsigned off, uint32_t mask, uint64_t ms)
{
    uint64_t deadline = time_ms() + ms;
    while (pr(p, off) & mask) {
        if (time_ms() > deadline)
            return false;
        cpu_pause();
    }
    return true;
}

static void port_stop(struct port *p)
{
    pw(p, P_CMD, pr(p, P_CMD) & ~CMD_ST);
    wait_clear(p, P_CMD, CMD_CR, 500);
    pw(p, P_CMD, pr(p, P_CMD) & ~CMD_FRE);
    wait_clear(p, P_CMD, CMD_FR, 500);
}

/* Issues the command in slot 0; returns 0 or -1. */
static int issue(struct port *p, uint8_t cmd, uint64_t lba, uint32_t count, uint32_t bytes, bool write)
{
    uint32_t *hdr = (uint32_t *)p->mem;
    uint8_t *tbl = p->mem + 2048;
    memset(tbl, 0, 0x80 + 16 * 16);
    uint32_t prdt = bytes ? (bytes + 4095) / 4096 : 0;
    hdr[0] = 5u | (write ? 1u << 6 : 0) | (prdt << 16); /* CFL = 5 dwords */
    hdr[1] = 0;
    phys_addr_t tphys = p->mem_phys + 2048;
    hdr[2] = (uint32_t)tphys;
    hdr[3] = (uint32_t)(tphys >> 32);
    uint8_t *fis = tbl;
    fis[0] = 0x27; /* H2D register FIS */
    fis[1] = 0x80; /* command */
    fis[2] = cmd;
    fis[4] = (uint8_t)lba;
    fis[5] = (uint8_t)(lba >> 8);
    fis[6] = (uint8_t)(lba >> 16);
    fis[7] = 0x40; /* LBA mode */
    fis[8] = (uint8_t)(lba >> 24);
    fis[9] = (uint8_t)(lba >> 32);
    fis[10] = (uint8_t)(lba >> 40);
    fis[12] = (uint8_t)count;
    fis[13] = (uint8_t)(count >> 8);
    uint32_t *prd = (uint32_t *)(tbl + 0x80);
    for (uint32_t i = 0; i < prdt; i++) {
        phys_addr_t a = p->mem_phys + 8192 + (phys_addr_t)i * 4096;
        uint32_t len = MIN(4096u, bytes - i * 4096);
        prd[i * 4 + 0] = (uint32_t)a;
        prd[i * 4 + 1] = (uint32_t)(a >> 32);
        prd[i * 4 + 2] = 0;
        prd[i * 4 + 3] = (len - 1) | (i + 1 == prdt ? 1u << 31 : 0);
    }
    if (!wait_clear(p, P_TFD, 0x88, 1000)) /* BSY | DRQ */
        return -1;
    uint64_t seen = __atomic_load_n(&irq_events, __ATOMIC_ACQUIRE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    pw(p, P_CI, 1);
    p->cmds++;
    uint64_t start = time_ms(), deadline = start + TIMEOUT_MS;
    bool use_irq = irq.mode != PCI_IRQ_NONE;
    for (;;) {
        bool done = !(pr(p, P_CI) & 1);
        if (pr(p, P_IS) & (1u << 30) || pr(p, P_TFD) & 1) { /* task file error */
            klog("ahci: port %d: command %x failed (TFD %x)", p->n, cmd, pr(p, P_TFD));
            pw(p, P_IS, 0xFFFFFFFFu);
            return -1;
        }
        if (done && (!use_irq || __atomic_load_n(&irq_events, __ATOMIC_ACQUIRE) != seen)) {
            if (use_irq)
                p->irq_waits++;
            break;
        }
        /* The slot completed but no interrupt after 1 s: count it and go on. */
        if (done && time_ms() - start > 1000) {
            p->irq_missed++;
            break;
        }
        if (time_ms() > deadline) {
            klog("ahci: port %d: command %x timed out", p->n, cmd);
            return -1;
        }
        cpu_pause();
    }
    return 0;
}

static int ahci_read(struct blkdev *d, uint64_t lba, uint32_t count, void *buf)
{
    struct port *p = d->priv;
    if (count > MAX_SECTORS || issue(p, 0x25, lba, count, count * 512, false))
        return -1;
    memcpy(buf, p->mem + 8192, count * 512u);
    return 0;
}

static int ahci_write(struct blkdev *d, uint64_t lba, uint32_t count, const void *buf)
{
    struct port *p = d->priv;
    if (count > MAX_SECTORS)
        return -1;
    memcpy(p->mem + 8192, buf, count * 512u);
    return issue(p, 0x35, lba, count, count * 512, true);
}

static int ahci_flush(struct blkdev *d) { return issue(d->priv, 0xEA, 0, 0, 0, false); }

static const struct blk_ops ops = { ahci_read, ahci_write, ahci_flush };

static void ata_string(char *out, const uint16_t *w, int words, size_t cap)
{
    size_t n = 0;
    for (int i = 0; i < words && n + 2 < cap; i++) {
        out[n++] = (char)(w[i] >> 8);
        out[n++] = (char)w[i];
    }
    while (n && out[n - 1] == ' ')
        n--;
    out[n] = 0;
}

/* Programs a port's command list and FIS area and starts it (boot and
 * resume). */
static bool port_start(struct port *p)
{
    port_stop(p);
    /* Spin-up and power-on (staggered spin-up controllers need SUD). */
    pw(p, P_CMD, pr(p, P_CMD) | (1u << 1) | (1u << 2));
    uint64_t dl = time_ms() + 1000;
    while ((pr(p, P_SSTS) & 0xF) != 3 && time_ms() < dl)
        cpu_pause();
    if ((pr(p, P_SSTS) & 0xF) != 3)
        return false;
    pw(p, P_CLB, (uint32_t)p->mem_phys);
    pw(p, P_CLBU, (uint32_t)(p->mem_phys >> 32));
    pw(p, P_FB, (uint32_t)(p->mem_phys + 1024));
    pw(p, P_FBU, (uint32_t)((p->mem_phys + 1024) >> 32));
    pw(p, P_SERR, 0xFFFFFFFFu);
    pw(p, P_IS, 0xFFFFFFFFu);
    pw(p, P_IE, 0x7DC0007Fu); /* errors, D2H, PIO setup, DMA setup, SDB, ... */
    pw(p, P_CMD, pr(p, P_CMD) | CMD_FRE);
    pw(p, P_CMD, pr(p, P_CMD) | CMD_ST);
    return true;
}

static void port_init(int n)
{
    if (nports >= MAX_PORTS)
        return;
    struct port *p = &ports[nports];
    memset(p, 0, sizeof *p);
    p->n = n;
    p->regs = abar + 0x100 + 0x80 * n;
    uint32_t ssts = pr(p, P_SSTS);
    if ((ssts & 0xF) != 3) /* no device / no PHY communication */
        return;
    uint32_t sig = pr(p, P_SIG);
    if (sig != 0x00000101) {
        klog("ahci: port %d: signature %x (not an ATA disk), skipped", n, sig);
        return;
    }
    p->mem = dma_alloc(2 + 16, &p->mem_phys); /* 8 KiB control + 64 KiB data */
    if (!p->mem)
        return;
    if (!port_start(p))
        return;
    /* IDENTIFY DEVICE */
    if (issue(p, 0xEC, 0, 0, 512, false)) {
        klog("ahci: port %d: IDENTIFY failed", n);
        return;
    }
    const uint16_t *id = (const uint16_t *)(p->mem + 8192);
    p->lba48 = id[83] & (1u << 10);
    uint64_t sectors = p->lba48 ? (uint64_t)id[100] | (uint64_t)id[101] << 16 | (uint64_t)id[102] << 32 |
                                      (uint64_t)id[103] << 48
                                : (uint64_t)id[60] | (uint64_t)id[61] << 16;
    if (!p->lba48) {
        klog("ahci: port %d: disk without LBA48, skipped", n);
        return;
    }
    k_snprintf(p->bd.name, sizeof p->bd.name, "ahci%d", nports);
    ata_string(p->bd.model, id + 27, 20, sizeof p->bd.model);
    p->bd.sectors = sectors;
    p->bd.max_sectors = MAX_SECTORS;
    p->bd.ops = &ops;
    p->bd.priv = p;
    nports++;
    klog("ahci: port %d: \"%s\", %llu sectors", n, p->bd.model, (unsigned long long)sectors);
    blkdev_register(&p->bd);
}

/* 1.4 S3: write back the disks' caches and put them in standby, stop the
 * ports; on resume take the HBA again (AHCI mode, interrupts) and restart
 * each port with the same memory. */
static int ahci_suspend(void)
{
    for (int i = 0; i < nports; i++) {
        struct port *p = &ports[i];
        if (issue(p, 0xEA, 0, 0, 0, false))
            klog("ahci: port %d: FLUSH CACHE before suspend failed", p->n);
        issue(p, 0xE0, 0, 0, 0, false); /* STANDBY IMMEDIATE */
        port_stop(p);
    }
    hw(GHC, hr(GHC) & ~2u);
    return 0;
}

static int ahci_resume(void)
{
    hw(GHC, hr(GHC) | (1u << 31));
    hw(IS, 0xFFFFFFFFu);
    hw(GHC, hr(GHC) | 2);
    int bad = 0;
    for (int i = 0; i < nports; i++) {
        struct port *p = &ports[i];
        if (!port_start(p) || !wait_clear(p, P_TFD, 0x88, 5000)) {
            klog("ahci: port %d: did not come back after resume", p->n);
            bad++;
        }
    }
    return bad ? AE_IO : 0;
}

void ahci_init(void)
{
    const struct pci_dev *d = pci_find_class(0x01, 0x06, 0x01, 0);
    if (!d)
        return;
    pci_enable_mmio(d);
    uint64_t size;
    abar = pci_map_bar(d, 5, &size);
    if (!abar || size < 0x180) {
        klog("ahci: ABAR (BAR5) unusable");
        abar = NULL;
        return;
    }
    /* BIOS/OS handoff, then AHCI mode. */
    if (hr(CAP2) & 1) {
        hw(BOHC, hr(BOHC) | 2);
        uint64_t dl = time_ms() + 100;
        while ((hr(BOHC) & 1) && time_ms() < dl)
            cpu_pause();
    }
    hw(GHC, hr(GHC) | (1u << 31));
    uint32_t cap = hr(CAP);
    if (!(cap & (1u << 31)))
        klog("ahci: note: controller is not 64-bit capable; DMA memory must stay below 4 GiB");
    pci_irq_setup(d, 1, on_irq, NULL, &irq);
    hw(IS, 0xFFFFFFFFu);
    hw(GHC, hr(GHC) | 2); /* interrupt enable */
    uint32_t pi = hr(PI);
    klog("ahci: %04x:%04x, %u ports implemented (mask %x), %u command slots, irq %s", d->vendor, d->device,
         __builtin_popcount(pi), pi, ((cap >> 8) & 0x1F) + 1, pci_irq_mode_name(irq.mode));
    for (int i = 0; i < 32; i++)
        if (pi & (1u << i))
            port_init(i);
    static const struct devpm_ops pm = { "ahci", 10, ahci_suspend, ahci_resume };
    devpm_register(&pm);
}

void ahci_stats(int i, uint64_t *cmds, uint64_t *irq_waits, uint64_t *missed, int *mode)
{
    *cmds = ports[i].cmds;
    *irq_waits = ports[i].irq_waits;
    *missed = ports[i].irq_missed;
    *mode = irq.mode;
}
int ahci_port_count(void) { return nports; }
