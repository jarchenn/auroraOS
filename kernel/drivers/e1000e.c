/* Intel 82574L (e1000e) driver, 0.8g: legacy receive and transmit
 * descriptors, 64 RX and 32 TX buffers of 2 KiB, MSI-X (all causes on
 * vector 0 through IVAR), MSI or INTx. The network task polls the rings
 * and sleeps until the next interrupt (or 4 ms). Sits behind the 0.4
 * stack through struct netdev. Other e1000e-family IDs (8086:10D3 only is
 * claimed) are not probed: they are untested. */
#include "net/netdev.h"
#include "drivers/pci.h"
#include "drivers/virtio.h"
#include "drivers/hwinfo.h"
#include "core/time.h"
#include "core/sched.h"
#include "core/log.h"
#include "arch/x86_64/io.h"
#include "core/devpm.h"
#include "lib.h"

#define CTRL 0x0000
#define STATUS 0x0008
#define EERD 0x0014
#define CTRL_EXT 0x0018
#define ICR 0x00C0
#define ITR 0x00C4
#define IMS 0x00D0
#define IMC 0x00D8
#define IVAR 0x00E4
#define RCTL 0x0100
#define TCTL 0x0400
#define TIPG 0x0410
#define RDBAL 0x2800
#define RDBAH 0x2804
#define RDLEN 0x2808
#define RDH 0x2810
#define RDT 0x2818
#define TDBAL 0x3800
#define TDBAH 0x3804
#define TDLEN 0x3808
#define TDH 0x3810
#define TDT 0x3818
#define MTA 0x5200
#define RAL0 0x5400
#define RAH0 0x5404

#define NRX 64
#define NTX 32
#define BUFSZ 2048

struct rxd {
    uint64_t addr;
    uint16_t len, csum;
    uint8_t status, errors;
    uint16_t special;
};
struct txd {
    uint64_t addr;
    uint16_t len;
    uint8_t cso, cmd, status, css;
    uint16_t special;
};

static volatile uint8_t *regs;
static struct rxd *rx;
static struct txd *tx;
static uint8_t *rxbuf, *txbuf;
static phys_addr_t rx_phys, tx_phys, rxbuf_phys, txbuf_phys;
static uint32_t rx_next, tx_next;
static struct pci_irq irq;
static volatile uint64_t irq_events;
static int wq;
static uint64_t rx_frames, tx_frames, tx_full, link_changes;

static uint32_t rd(unsigned off) { return *(volatile uint32_t *)(regs + off); }
static void wr(unsigned off, uint32_t v) { *(volatile uint32_t *)(regs + off) = v; }

static void on_irq(void *ctx, int index)
{
    UNUSED(ctx);
    UNUSED(index);
    uint32_t icr = rd(ICR); /* read clears */
    if (!icr && irq.mode == PCI_IRQ_INTX)
        return; /* shared line */
    if (icr & 4)
        link_changes++;
    __atomic_add_fetch(&irq_events, 1, __ATOMIC_RELEASE);
    sched_wake_all(&wq);
}

static int e_send(const void *frame, size_t len)
{
    if (len > BUFSZ)
        return -1;
    struct txd *d = &tx[tx_next];
    if (d->cmd && !(d->status & 1)) { /* still owned by the NIC */
        tx_full++;
        return -1;
    }
    memcpy(txbuf + (size_t)tx_next * BUFSZ, frame, len);
    d->addr = txbuf_phys + (phys_addr_t)tx_next * BUFSZ;
    d->len = (uint16_t)(len < 60 ? 60 : len); /* pad runts (buffer is zeroed beyond) */
    if (len < 60)
        memset(txbuf + (size_t)tx_next * BUFSZ + len, 0, 60 - len);
    d->cso = 0;
    d->status = 0;
    d->cmd = 0x01 | 0x02 | 0x08; /* EOP, IFCS, RS */
    tx_next = (tx_next + 1) % NTX;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    wr(TDT, tx_next);
    tx_frames++;
    return 0;
}

static int e_poll(void (*cb)(const uint8_t *frame, size_t len))
{
    int n = 0;
    for (;;) {
        struct rxd *d = &rx[rx_next];
        if (!(d->status & 1)) /* DD */
            break;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if ((d->status & 2) && !d->errors && d->len >= 14) /* EOP, no error */
            cb(rxbuf + (size_t)rx_next * BUFSZ, d->len);
        d->status = 0;
        uint32_t old = rx_next;
        rx_next = (rx_next + 1) % NRX;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        wr(RDT, old); /* give the descriptor back */
        rx_frames++;
        n++;
    }
    return n;
}

static void e_wait(uint64_t ms)
{
    uint64_t f = irq_save();
    if (!(rx[rx_next].status & 1))
        sched_wait_on(&wq, ms);
    irq_restore(f);
}

static size_t info(char *t, size_t cap)
{
    return (size_t)k_snprintf(t, cap,
                              "e1000e irq=%s irqs=%llu rx=%llu tx=%llu tx_full=%llu link=%s link_changes=%llu\n",
                              pci_irq_mode_name(irq.mode), (unsigned long long)irq_events,
                              (unsigned long long)rx_frames, (unsigned long long)tx_frames,
                              (unsigned long long)tx_full, (rd(STATUS) & 2) ? "up" : "down",
                              (unsigned long long)link_changes);
}

static uint16_t eeprom(uint8_t word)
{
    wr(EERD, 1u | (uint32_t)word << 2);
    uint64_t dl = time_ms() + 20;
    while (!(rd(EERD) & 2)) {
        if (time_ms() > dl)
            return 0xFFFF;
        cpu_pause();
    }
    return (uint16_t)(rd(EERD) >> 16);
}

static uint8_t mac_saved[6];

/* Rings and receive/transmit setup (boot and resume). */
static void program_hw(void)
{
    wr(RAL0, (uint32_t)mac_saved[0] | mac_saved[1] << 8 | mac_saved[2] << 16 | (uint32_t)mac_saved[3] << 24);
    wr(RAH0, (uint32_t)mac_saved[4] | mac_saved[5] << 8 | (1u << 31));
    for (int i = 0; i < 128; i++)
        wr(MTA + 4 * i, 0);
    memset(rx, 0, 4096);
    memset(tx, 0, 4096);
    for (int i = 0; i < NRX; i++)
        rx[i].addr = rxbuf_phys + (phys_addr_t)i * BUFSZ;
    rx_next = tx_next = 0;
    wr(RDBAL, (uint32_t)rx_phys);
    wr(RDBAH, (uint32_t)(rx_phys >> 32));
    wr(RDLEN, NRX * sizeof(struct rxd));
    wr(RDH, 0);
    wr(RDT, NRX - 1);
    wr(TDBAL, (uint32_t)tx_phys);
    wr(TDBAH, (uint32_t)(tx_phys >> 32));
    wr(TDLEN, NTX * sizeof(struct txd));
    wr(TDH, 0);
    wr(TDT, 0);
    wr(TIPG, 0x0060200A);
    wr(TCTL, (1u << 1) | (1u << 3) | (0x0Fu << 4) | (0x3Fu << 12)); /* EN, PSP, CT, COLD */
    wr(RCTL, (1u << 1) | (1u << 15) | (1u << 26)); /* EN, BAM, SECRC; 2 KiB buffers */
    wr(CTRL, (rd(CTRL) | (1u << 6)) & ~(1u << 3)); /* SLU, no LRST */
}

static void enable_irqs(void)
{
    if (irq.mode == PCI_IRQ_MSIX)
        wr(IVAR, (1u << 31) | 0x8u | (0x8u << 8) | (0x8u << 16)); /* RxQ0, TxQ0, other -> vector 0 */
    wr(ITR, 0);
    /* RXT0, LSC, RXDMT0; with MSI-X the 82574 signals the per-queue causes
     * RxQ0/TxQ0/Other (bits 20, 22, 24) routed by IVAR, so enable those too
     * (without them no MSI-X message is ever sent). */
    wr(IMS, (1u << 7) | (1u << 2) | (1u << 4) | (irq.mode == PCI_IRQ_MSIX ? (1u << 20) | (1u << 22) | (1u << 24) : 0));
    rd(ICR);
}

static void reset_mac(void)
{
    wr(IMC, 0xFFFFFFFFu);
    wr(CTRL, rd(CTRL) | (1u << 26)); /* RST */
    uint64_t dl = time_ms() + 100;
    while ((rd(CTRL) & (1u << 26)) && time_ms() < dl)
        cpu_pause();
    time_sleep_ms(2);
    wr(IMC, 0xFFFFFFFFu);
    rd(ICR);
}

/* 1.4 S3: receive and transmit off (no DMA into memory while asleep);
 * on resume a MAC reset and the boot programming with the same rings. */
static int e_suspend(void)
{
    wr(IMC, 0xFFFFFFFFu);
    wr(RCTL, 0);
    wr(TCTL, 0);
    rd(ICR);
    return 0;
}

static int e_resume(void)
{
    reset_mac();
    program_hw();
    enable_irqs();
    return 0;
}

bool e1000e_init(uint8_t mac[6], struct netdev *out)
{
    const struct pci_dev *p = pci_find(0x8086, 0x10D3);
    if (!p)
        return false;
    pci_enable_mmio(p);
    uint64_t size;
    regs = pci_map_bar(p, 0, &size);
    if (!regs || size < 0x10000) {
        klog("e1000e: BAR0 unusable");
        return false;
    }
    reset_mac();
    /* MAC: receive address 0 (loaded from the NVM at reset), else NVM words. */
    uint32_t ral = rd(RAL0), rah = rd(RAH0);
    if (rah & (1u << 31)) {
        for (int i = 0; i < 4; i++)
            mac[i] = (uint8_t)(ral >> (8 * i));
        mac[4] = (uint8_t)rah;
        mac[5] = (uint8_t)(rah >> 8);
    } else {
        for (int i = 0; i < 3; i++) {
            uint16_t w = eeprom((uint8_t)i);
            mac[2 * i] = (uint8_t)w;
            mac[2 * i + 1] = (uint8_t)(w >> 8);
        }
        wr(RAL0, (uint32_t)mac[0] | mac[1] << 8 | mac[2] << 16 | (uint32_t)mac[3] << 24);
        wr(RAH0, (uint32_t)mac[4] | mac[5] << 8 | (1u << 31));
    }
    memcpy(mac_saved, mac, 6);
    rx = dma_alloc(1, &rx_phys);
    tx = dma_alloc(1, &tx_phys);
    rxbuf = dma_alloc(NRX * BUFSZ / 4096, &rxbuf_phys);
    txbuf = dma_alloc(NTX * BUFSZ / 4096, &txbuf_phys);
    if (!rx || !tx || !rxbuf || !txbuf)
        return false;
    program_hw();
    /* Interrupts: RX timer, link status change. */
    pci_irq_setup(p, 1, on_irq, NULL, &irq);
    enable_irqs();
    static const struct devpm_ops pm = { "e1000e", 40, e_suspend, e_resume };
    devpm_register(&pm);
    *out = (struct netdev){ "e1000e", e_send, e_poll, e_wait };
    hwinfo_register(info);
    klog("e1000e: 82574L at %02x:%02x.%x, link %s, irq %s", p->bus, p->dev, p->fn, (rd(STATUS) & 2) ? "up" : "down",
         pci_irq_mode_name(irq.mode));
    return true;
}
