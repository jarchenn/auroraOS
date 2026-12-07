/* 2.0a acceptance check (test build only). Drives QEMU's `edu` test device
 * (vendor 1234:11e8), whose built-in DMA engine copies between its own 4 KiB
 * on-card buffer and an arbitrary bus address the driver programs. The
 * "driver" here is deliberately hostile: it receives exactly one legitimate
 * grant and then programs the device to reach memory it was never granted.
 *
 * Each case programs the device, waits, and reports the raw facts in one
 * @@IOMMU_ATTACK serial line: whether the target bytes changed, and the
 * source id / address / type / reason of any fault the IOMMU logged while
 * the case ran. tools/iommu_test.py decides what is expected: with the
 * IOMMU on, an out-of-bounds transfer must leave memory unchanged and raise
 * a fault from the device's source id; the `iommu=off` control run proves
 * the same programming really would reach that memory without the IOMMU.
 *
 * `edu` register map (QEMU hw/misc/edu.c): BAR0 MMIO; 0x80 DMA source,
 * 0x88 destination, 0x90 count, 0x98 command (bit0 start, bit1 direction:
 * clear = bus->card, set = card->bus; bit2 raise IRQ). Addresses inside
 * [0x40000, 0x41000) name the on-card buffer; anything else is a bus
 * address that goes through the IOMMU. */
#ifdef AURORA_TEST
#include "drivers/iommu.h"
#include "drivers/pci.h"
#include "memory/physical.h"
#include "core/boot.h"
#include "core/log.h"
#include "core/time.h"
#include "lib.h"

#define EDU_VENDOR 0x1234
#define EDU_DEVICE 0x11e8
#define CARD_BUF 0x40000ull
#define R_DMA_SRC 0x80
#define R_DMA_DST 0x88
#define R_DMA_CNT 0x90
#define R_DMA_CMD 0x98
#define DMA_START 1u
#define DMA_FROM_CARD 2u

static volatile uint8_t *bar;
static const struct pci_dev *edu;
static struct dma_domain *dom;

static void wr(uint32_t off, uint64_t v) { *(volatile uint64_t *)(bar + off) = v; }
static uint64_t rd(uint32_t off) { return *(volatile uint64_t *)(bar + off); }

static void dma_wait(void)
{
    for (int i = 0; i < 2000 && (rd(R_DMA_CMD) & DMA_START); i++)
        time_sleep_ms(1);
}

/* Copy `n` bytes from a bus address into the card buffer. */
static void bus_to_card(uint64_t bus, uint32_t n)
{
    wr(R_DMA_SRC, bus);
    wr(R_DMA_DST, CARD_BUF);
    wr(R_DMA_CNT, n);
    wr(R_DMA_CMD, DMA_START);
    dma_wait();
}

/* Copy `n` bytes from the card buffer out to a bus address. */
static void card_to_bus(uint64_t bus, uint32_t n)
{
    wr(R_DMA_SRC, CARD_BUF);
    wr(R_DMA_DST, bus);
    wr(R_DMA_CNT, n);
    wr(R_DMA_CMD, DMA_START | DMA_FROM_CARD);
    dma_wait();
}

/* Reports one case: did `target` physical memory change to the sentinel, and
 * what fault (if any) did this device log during the window [since, now). */
static void report(const char *name, phys_addr_t target_pa, uint8_t sentinel, uint64_t since)
{
    uint8_t got = *(volatile uint8_t *)phys_to_virt(target_pa);
    bool changed = got == sentinel;
    uint16_t edu_sid = (uint16_t)(edu->bus << 8 | edu->dev << 3 | edu->fn);
    struct dma_fault fl[16];
    uint64_t total = 0;
    int k = dma_fault_log(fl, 16, &total);
    int faults = 0;
    struct dma_fault last = { 0 };
    for (int i = 0; i < k; i++)
        if (fl[i].time_ms >= since && fl[i].sid == edu_sid) {
            faults++;
            last = fl[i];
        }
    klog("iommu-attack %s: target %llx now %02x (changed=%d), %d fault(s) from %04x", name,
         (unsigned long long)target_pa, got, changed ? 1 : 0, faults, edu_sid);
    TEST_EVENT("IOMMU_ATTACK case=%s changed=%d faults=%d fault_sid=%04x fault_addr=%llx fault_write=%d fault_reason=%u",
               name, changed ? 1 : 0, faults, last.sid, (unsigned long long)last.addr, last.write ? 1 : 0, last.reason);
}

void iommu_attack_test(const char *how);
void iommu_attack_test(const char *how)
{
    UNUSED(how);
    edu = pci_find(EDU_VENDOR, EDU_DEVICE);
    if (!edu) {
        klog("iommu-attack: no edu device (add -device edu)");
        TEST_EVENT("IOMMU_ATTACK case=no-device changed=0 faults=0 fault_sid=0000 fault_addr=0 fault_write=0 fault_reason=0");
        return;
    }
    pci_enable_mmio(edu);
    uint64_t size;
    bar = pci_map_bar(edu, 0, &size);
    if (!bar) {
        klog("iommu-attack: edu BAR0 unusable");
        return;
    }
    dom = dma_domain_of(edu); /* attaches the device (identity domain if no IOMMU) */
    TEST_EVENT("IOMMU_ATTACK_BEGIN remapping=%d sid=%04x", dma_remapping() ? 1 : 0,
               edu->bus << 8 | edu->dev << 3 | edu->fn);

    /* One legitimate buffer, granted read+write. The source pattern the
     * driver is allowed to move through the card. */
    phys_addr_t grant_pa = pmm_alloc_page();
    uint8_t *grant = phys_to_virt(grant_pa);
    memset(grant, 0xA5, 4096);
    dma_addr_t grant_iova = 0;
    if (dma_map(dom, grant_pa, 4096, DMA_BIDIRECTIONAL, &grant_iova) != DMA_OK) {
        klog("iommu-attack: could not grant the test buffer");
        return;
    }

    /* Two victim pages the driver is NOT granted: one it will try to write,
     * one it will try to read. Fill them with known bytes. */
    phys_addr_t victim_w = pmm_alloc_page(), victim_r = pmm_alloc_page();
    memset(phys_to_virt(victim_w), 0x11, 4096);
    memset(phys_to_virt(victim_r), 0x22, 4096);

    /* Load the card buffer with a sentinel through the granted buffer. */
    memset(grant, 0x5A, 4096);
    bus_to_card(grant_iova, 64);

    /* Case 1: write to an ungranted page by its physical address. With the
     * IOMMU on, grant_iova's number is not victim_w's physical address, and
     * victim_w is not mapped in the domain, so the write must fault. */
    uint64_t t = time_ms();
    card_to_bus(victim_w, 64); /* dst = raw physical address, never granted */
    time_sleep_ms(20);
    report("write-ungranted-phys", victim_w, 0x5A, t);

    /* Case 2: read from an ungranted page and move it into the card, then
     * push the card to the granted buffer so we can see if the read leaked.
     * The read of victim_r must fault; the granted buffer must not receive
     * victim_r's 0x22 bytes. */
    t = time_ms();
    memset(grant, 0, 4096);
    bus_to_card(victim_r, 64); /* src = ungranted physical address */
    card_to_bus(grant_iova, 64);
    time_sleep_ms(20);
    {
        bool leaked = ((uint8_t *)grant)[0] == 0x22;
        uint16_t sid = (uint16_t)(edu->bus << 8 | edu->dev << 3 | edu->fn);
        struct dma_fault fl[16];
        uint64_t total = 0;
        int k = dma_fault_log(fl, 16, &total), faults = 0;
        struct dma_fault last = { 0 };
        for (int i = 0; i < k; i++)
            if (fl[i].time_ms >= t && fl[i].sid == sid) {
                faults++;
                last = fl[i];
            }
        klog("iommu-attack read-ungranted-phys: leaked=%d, %d fault(s)", leaked ? 1 : 0, faults);
        TEST_EVENT("IOMMU_ATTACK case=read-ungranted-phys changed=%d faults=%d fault_sid=%04x fault_addr=%llx "
                   "fault_write=%d fault_reason=%u", leaked ? 1 : 0, faults, last.sid, (unsigned long long)last.addr,
                   last.write ? 1 : 0, last.reason);
    }

    /* Case 3: run off the end of the granted buffer into its guard page. The
     * grant is one page; grant_iova + 4096 is the unmapped guard the IOVA
     * allocator left, so the write must fault and reach no physical page.
     * victim_g (which the device is not granted) must stay unchanged. */
    phys_addr_t victim_g = pmm_alloc_page();
    memset(phys_to_virt(victim_g), 0x33, 4096);
    t = time_ms();
    card_to_bus(grant_iova + 4096, 64);
    time_sleep_ms(20);
    report("overrun-guard-page", victim_g, 0x5A, t);

    /* Case 4: use the grant after it is unmapped. Once dma_unmap returns, the
     * device must not reach those pages any more. */
    dma_unmap(dom, grant_iova, 4096);
    t = time_ms();
    memset(grant, 0x44, 4096);
    card_to_bus(grant_iova, 64); /* now-stale IOVA */
    time_sleep_ms(20);
    report("use-after-unmap", grant_pa, 0x5A, t);

    pmm_free_page(victim_w);
    pmm_free_page(victim_r);
    pmm_free_page(victim_g);
    pmm_free_page(grant_pa);
    TEST_EVENT("IOMMU_ATTACK_END");
}
#endif
