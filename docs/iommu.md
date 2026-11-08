# IOMMU and the DMA mapping API (2.0a)

Aurora 2.0a puts every device behind an IOMMU (Intel VT-d) and gives the
kernel a per-device DMA mapping API. With the IOMMU on, a device can reach
only the buffers explicitly granted to it; a transfer anywhere else is
blocked by the hardware and the fault is logged. Without an IOMMU (a real
PC with no DMAR table, or the default QEMU `pc` machine) the same API hands
out physical addresses and behaviour is exactly as before 2.0a.

This is the foundation 2.0b (capability handles), 2.0c (user-space drivers)
and 2.0d (async rings) build on: a user-space driver will be handed a domain
to which only its device is attached, plus the right to map its own pages
into it, and nothing else.

## Pieces

| File | Role |
|---|---|
| `kernel/drivers/dmar.c` / `dmar.h` | portable DMAR ACPI table parser (host-tested, fuzzed) |
| `kernel/drivers/iova.c` / `iova.h` | portable IOVA allocator with guard pages (host-tested) |
| `kernel/drivers/iopt.c` / `iopt.h` | portable VT-d second-level page-table builder (host-tested) |
| `kernel/drivers/vtd.c` | the VT-d hardware driver (register programming, invalidation, faults, interrupt remapping) |
| `kernel/drivers/dma.c` / `dma.h` | the DMA mapping API: domains, grants, the fault log, `/dev/iommu` |
| `kernel/drivers/iommu.h` | the interface shared between `vtd.c` and `dma.c` |
| `kernel/drivers/iommu_attack.c` | the malicious test driver (test build only) |

The three `*.c` marked portable are compiled into the host unit tests
(`test_dmar`, `test_iova`, `test_iopt`) and contain no hardware access.

## The DMA mapping API (`drivers/dma.h`)

A **domain** is one I/O address space: its own IOVA allocator, its own VT-d
second-level page table and its own VT-d domain ID. Every PCI requester gets
its own domain on first use (`dma_domain_of`), so with the IOMMU on each
device reaches only its own grants. A device with no domain has no context
entry and all of its DMA faults.

```c
struct dma_domain *dom = dma_domain_of(pci_dev);     /* per-device, created+attached on first use */
dma_addr_t addr;
void *va = dma_alloc(pci_dev, pages, &addr);          /* contiguous, zeroed, mapped RW */
...program the device with `addr`, never with a physical address...
dma_free(pci_dev, va, pages, addr);

/* or map memory the caller already owns: */
dma_map(dom, pa, bytes, DMA_BIDIRECTIONAL, &addr);    /* grant */
dma_unmap(dom, addr, bytes);                          /* revoke; IOTLB flushed before it returns */
```

Rules:

- A **device address** (`dma_addr_t`) is what a driver programs into the
  device. With the IOMMU on it is an IOVA; without one it is the physical
  address. Drivers never assume either — they use what the API returns. This
  is the only change the kernel drivers needed: `dma_alloc(pages)` became
  `dma_alloc(dev, pages, &addr)`, and ring/buffer addresses come from the
  returned `dma_addr_t` instead of `pmm`'s physical address.
- `dma_map` grants `[pa, pa+bytes)` (rounded out to pages) for the given
  direction, followed by **an unmapped guard page**, so a transfer that runs
  past the end of a buffer faults instead of reaching the next one.
- `dma_unmap` takes back exactly one earlier grant and **invalidates the
  IOTLB before it returns**: once it returns, the device can no longer reach
  those pages, so they may be freed or reused safely.
- The caller owns the memory. `dma_alloc`/`dma_free` allocate and free their
  own pages; `dma_map`/`dma_unmap` never touch memory they did not allocate.

IOVA window: `[0x0010_0000, 0xF000_0000)` — below the `0xFEEx_xxxx`
interrupt region and below 4 GiB, so 32-bit DMA engines (AHCI without S64A,
legacy virtio's 32-bit queue PFN) can use any IOVA.

## VT-d driver (`drivers/vtd.c`)

Legacy (non-scalable) translation mode. The programming model is
`root table -> context table -> context entry -> second-level page table`.
`iommu_init()` runs after `pci_init` and `apic_init` and before any driver:
it parses the DMAR table, maps each remapping unit's registers, installs an
**empty root table** and turns translation on, so from that moment every
device's DMA is blocked until `dma_domain_attach` writes its context entry.

- **Invalidation.** Queued invalidation (an invalidation queue in memory,
  each batch followed by a wait descriptor whose status write is polled) when
  the unit supports it (`ECAP.QI`); otherwise the register interface.
  `iommu=noqi` forces the register path. With **caching mode** (`CAP.CM`,
  QEMU's `caching-mode=on`) the unit may cache not-present entries, so a
  *map* is invalidated too, not only an unmap.
- **Non-coherent hardware.** QEMU's VT-d reports `ECAP.C = 0` (page walks
  and the QI status write do not snoop the CPU caches). The driver
  `clflush`es page-table writes and the queue, and invalidates the wait
  descriptor's status line before each poll. On coherent hardware
  (`ECAP.C = 1`) all of that is skipped.
- **Faults.** The fault-recording registers are drained by the fault-event
  interrupt (and on demand by `vtd_poll_faults`). Each fault — source id,
  reason, read/write, faulting address — goes to the DMA API's ring, which a
  kernel task logs (`klog` is not for IRQ context) and reports to the owning
  domain (2.0c will stop the user driver that owns it).
- **Interrupt remapping** (`intremap=on`; needs queued invalidation). MSI,
  MSI-X and IOAPIC interrupts use remappable-format messages whose IRTE
  names the only requester allowed to raise them (SVT = verify source id);
  compatibility-format interrupts are blocked once the IOAPIC's entries have
  been converted. A device therefore cannot raise another device's interrupt
  or an arbitrary vector. `pci.c`'s MSI/MSI-X setup and `apic.c`'s IOAPIC RTE
  programming both route through the remapper when it is active.

Boot options (comma-separated, `iommu=...`): `off` (no IOMMU at all —
device addresses stay physical), `noqi` (register-based invalidation),
`nointremap` (DMA remapping only, interrupt remapping left off).

## `/dev/iommu`

Root-only. Reading it prints the IOMMU state, per-unit statistics
(invalidations, QI waits, faults), each domain (grants, pages, page-table
pages, faults, IOVA used) and the most recent faults. Writing `poll` drains
the fault registers; in the test build, writing `attack` runs the malicious
test driver. The same lines also appear in `/dev/hwinfo`.

## Acceptance (2.0a)

> A deliberately malicious test driver cannot DMA outside its granted
> buffers; the IOMMU fault is logged.

`kernel/drivers/iommu_attack.c` (test build) drives QEMU's `edu` test
device, whose DMA engine copies between an on-card buffer and an arbitrary
bus address. The driver gets exactly one legitimate grant and then programs
the device to (1) write an ungranted page by its physical address, (2) read
an ungranted page, (3) run past the end of its grant into the guard page,
(4) use a grant after it was unmapped. `tools/iommu_test.py` checks that with
the IOMMU on every case leaves the target memory **unchanged** and logs a
fault with **the edu device's source id**, and that a control run with
`iommu=off` reaches the memory with the same programming — so the IOMMU is
demonstrably what blocks it. See `tools/iommu_test.py` and STATUS.md.

**All results are from QEMU's VT-d model (11.1); none from real hardware.**

## Transitional virtio (D-2.0a-10)

Aurora's virtio driver is the **legacy** (transitional) interface, which
negotiates features in one 32-bit word and so cannot set
`VIRTIO_F_ACCESS_PLATFORM`. QEMU's transitional virtio device, without that
feature, bypasses the vIOMMU and accesses physical memory directly — so
handing it an IOVA makes it touch the wrong page (seen as "virtio-rng: no
answer" and "DHCP failed" under the IOMMU). The DMA API therefore runs every
virtio device's domain in **passthrough** mode: the device gets its buffers'
physical addresses, and the domain identity-maps those physical pages (no
IOVA allocation, no guard page). This works on QEMU and keeps the device
confined on a real, device-transparent IOMMU (which translates its DMA by
the identity map and blocks everything not mapped). The non-virtio devices
(NVMe, AHCI, xHCI, HDA, e1000e) are translated normally with real IOVAs and
guard pages. On QEMU, note, a transitional virtio device is not actually
confined (QEMU bypasses the vIOMMU for it); moving the driver to modern
virtio with `ACCESS_PLATFORM` is later work.

## Known limits / later work

- Legacy translation mode only; no scalable mode, no PASID/SVM, no nested
  translation, no device-TLB (ATS). ATSR units are noted and otherwise
  ignored.
- One IOMMU state is not yet saved/restored across ACPI S3 (1.4 power):
  recorded as a merge task — the root-table pointer, context tables, page
  tables and IRT must be re-established and translation re-enabled on
  resume, or a resumed device would DMA unprotected. See D-2.0a-9.
- `iopt` supports 4 KiB pages only (no 2 MiB/1 GiB superpages for DMA
  mappings).
