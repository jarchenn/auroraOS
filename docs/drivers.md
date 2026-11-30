# User-space drivers (2.0c)

Drivers can run as ordinary processes. A driver process holds a **device
handle** and derives from it the handles it needs: **MMIO** (the device's
registers, mapped uncached), **IRQ** (an interrupt line), **DMA buffers**
(memory the device may reach) and the **request ring** through which the
kernel hands it work. A **supervisor** started by init starts the drivers,
restarts one that dies, and gives the device back to the in-kernel driver
if a driver keeps crashing. Requests a dead driver had in flight are kept
by the kernel and **replayed** to the next one where that is safe.

Decisions: D-2.0c-1..12 in [decisions.md](decisions.md). ABI: the "2.0c"
section of `kernel/include/abi/aurora_abi.h`, calls 311-315
([abi/syscall-abi.md](abi/syscall-abi.md)). Handles in general:
[capabilities.md](capabilities.md). Tests: `make drivers` and the host
suites `drvring`, `drvpolicy`, fuzz target `drvring`
([testing.md](testing.md)).

## What runs where

| Device | User-space driver | Kernel client | In-kernel driver (fallback) |
|---|---|---|---|
| NVMe (`nvme0`) | `nvmed` (`user/drv/nvmed.c`) | block layer (`blkdev` ops of `nvme0`, so PFS, partitions, `/dev/disk/nvme0*`) | `kernel/drivers/nvme.c` |
| virtio-net (`vnet0`, only with `netdrv=user`) | `vnetd` (`user/drv/vnetd.c`) | network stack (`struct netdev`) | `kernel/drivers/virtio_net.c` |
| QEMU edu (`edu0`, test builds) | `evildrv` (the malicious-driver test) | none | none |

e1000e, AHCI, virtio-blk, xHCI and HDA stay in the kernel (the network
tests run on virtio-net; e1000e is the second NIC of `network2`). Bluetooth
stays on `/dev/usbraw` (D-2.0c-10).

## Boot and the default

The in-kernel drivers probe the devices at boot as before, so `/home` on an
NVMe partition is mounted by the kernel before any process exists. When
init has started `drvsup` (the supervisor), it opens `nvme0` and `vnet0`
and starts `nvmed` and `vnetd`; the first handle a driver derives **binds**
the device to it and the kernel's client switches from the in-kernel driver
to the ring. Nothing is in flight at that moment (block requests are
synchronous under the BKL; the network drops at most a frame).

**Default: per device (D-INT-9).** NVMe goes to `nvmed` by default
(`drivers=user`). virtio-net stays with the in-kernel driver unless the
boot option `netdrv=user` is also given: `vnetd` receives about 95% slower
than the in-kernel driver under QEMU TCG (226 vs 4,535 KiB/s) and fails
`network2` tcp-throughput. `make drivers` boots with `netdrv=user` so the
NIC scenarios still run. The boot option `drivers=kernel` offers no
device to user space (it overrides `netdrv=user`): `drvsup` finds nothing
to start and the in-kernel drivers keep every device (D-2.0c-6).
`/dev/drivers` prints `drivers mode=user|kernel net=user|kernel`. Independently of the option the
system boots and keeps working if a user-space driver fails to start or
keeps crashing: the device stays with (or returns to) the in-kernel driver.

## Life of a device

```
   KERNEL --(a driver process derives a handle: claim)--> USER
     ^                                                      |
     | fallback: supervisor gives up, or                    | the driver exits, is killed,
     | no driver within 15 s, or S3                         | crashes, faults, or times out
     |                                                      v
     +------------------------------------------------- WAITING --(next driver claims)--> USER
```

* **Claim** (`claim()` in `kernel/core/udrv.c`): a new DMA domain for this
  driver process (D-2.0c-3; under VT-d the device can reach only that
  process's DMA buffers and its ring), the device's MSI-X/MSI vectors are
  forwarded to IRQ handles, bus mastering is enabled, the process is marked
  `drv_gate` (below).
* **Revoke** (`revoke()`): on the driver's exit, a kill, an IOMMU fault, a
  request that takes more than 30 s or a corrupt completion index. Bus
  mastering off (no more DMA), vectors masked, the driver's mappings of the
  registers, DMA buffers and ring removed from its address space, requests
  kept (below), the device detached from the domain, which is destroyed
  when the last buffer is released. A revoked driver that is still alive is
  sent SIGKILL. Everything a driver derived from a device it is bound to is
  marked `bound`: never inherited, forked or sent (no TRANSFER), so nothing
  survives outside the process.
* **Fallback** (`rebind_kernel()`): the in-kernel driver re-initialises the
  device through its S3 resume function (NVMe: controller reset and queue
  pairs; virtio-net: the status handshake and its rings), in its own DMA
  domain again, and the kernel client switches back.

## The request ring

One physically contiguous region per binding, mapped into the binding's
DMA domain and into the driver (`SYS_DEVICE_RING` returns a memory handle):

```
 0      struct aurora_drv_ring  (magic, sizes, data_dma, indexes, device facts)
 1024   struct aurora_drv_req[entries]     kernel -> driver   (32 bytes)
 3072   struct aurora_aio_cqe[entries]     driver -> kernel   (16 bytes, the 2.0d CQE)
 4096   data: entries slots of slot_size bytes (slot i at data_off + i * slot_size)
```

| Kind | entries | slot | Operations |
|---|---|---|---|
| block | 4 | 64 KiB | READ, WRITE (lba, count sectors), FLUSH |
| network | 64 | 2 KiB | SEND (frame in the slot), RECV (buffer; the completion's `flags` = frame length); 32 receive buffers kept posted |

It is the 2.0d ring design with the roles swapped (D-2.0c-1): the kernel
publishes requests (`req_tail`, release) and consumes completions
(`cpl_tail`, acquire), keeps its own indexes and its own copy of every
request, accepts a completion only for a request it posted in this binding
(`id = sequence << 8 | slot`), counts everything else as invalid and
ignores it, and revokes a driver whose `cpl_tail` is more than `entries`
ahead. The data area is addressed by the device directly
(`data_dma + off`): nvmed's PRPs and vnetd's descriptors point into it, so
the kernel copies a block once (to or from the caller's buffer) and frames
not at all in the driver.

Signalling: the kernel raises the **doorbell** (IRQ index `nirq` of the
device handle) when it posts; the driver tells the kernel completions are
there with `SYS_DEVICE_CTL(AURORA_DCTL_KICK)`.

### Replay (D-2.0c-4)

Requests belong to the kernel, not to the ring (`kernel/core/drv_ring.c`):

| In flight when the driver dies | What happens |
|---|---|
| READ, WRITE, FLUSH | kept; re-posted to the next driver in the original order with new ids (a write's data is copied again from the waiting caller's buffer) |
| READ completed but not yet copied out | read again |
| RECV (receive buffer) | kept and re-posted; a frame received but not yet delivered is lost |
| SEND | dropped (completed with an error); TCP retransmits, nothing is sent twice by the kernel |

Repeating a block request is safe because the caller is still waiting for
it (nothing after it has been issued: requests are synchronous) and
reading or writing the same sectors with the same data again gives the
same result. A late completion from the dead driver cannot match (new ids,
and its ring is gone).

### Waiting for a driver under the BKL: the gate (D-2.0c-2)

PFS and the VFS run under the big kernel lock and must not be re-entered
in the middle of a commit (D-0.8-4), but a block request served by a
process has to let that process run, and its system calls take the BKL.
While a block request waits, the waiting task **closes the gate**: until it
opens it again only the waiter and processes marked `drv_gate` (the
supervisor and the drivers it starts, `SYS_DRV_SUPERVISE`) may take the
BKL. Every other task that would take it waits without holding anything
(sleeping at the gate, or not scheduled if it slept inside the kernel). So
the supervisor can restart a dead driver while PFS waits in the middle of a
commit, and nothing else runs kernel code meanwhile. The system pauses
while a driver restarts (typically 0.1-0.5 s under TCG), as it did while
the in-kernel driver spun on a slow device. **Rule:** the supervisor and
drivers never touch `/home` (or anything else on a user-driven disk).

## Interrupts

The kernel keeps the MSI-X (or MSI) vectors the in-kernel driver set up;
while a device is bound they are forwarded: the interrupt handler masks
the MSI-X vector and raises the IRQ handle (interrupt-safe: an atomic count
and a wake-up), and the driver's acknowledge (`write` on the IRQ handle)
unmasks it, after it has drained its completion queue. A level-triggered
INTx line is not forwarded (`nirq` = 0): such a device's driver polls
(vnetd polls anyway, like the in-kernel virtio-net driver: every 4 ms).

## The supervisor (`user/drv/drvsup.c`, policy in `policy.c`)

Started by init (init restarts it). For each device it opens the device
handle (not close-on-exec) and starts the driver with the descriptor
number as argument. When a driver exits:

* if the kernel has already taken the device back (S3, or the 15 s
  no-driver timeout), it starts the driver again after 3 s, not counted;
* otherwise it restarts it after a back-off of 50 ms doubling to 2 s (reset
  after a run of 10 s); after 5 crashes in 60 s it gives up and asks for
  the fallback (`AURORA_DCTL_FALLBACK`) (D-2.0c-5).

## S3

Before tasks freeze, every bound device is revoked (its driver killed) and
given back to its in-kernel driver, which suspends and resumes it as in
1.4; after resume the supervisor starts the drivers again (D-2.0c-8).

## Tools

* `drvctl` prints `/dev/drivers` (state, driver pid, binds, crashes,
  replayed/dropped requests, fallbacks, IOMMU faults, forwarded interrupts,
  requests, invalid completions); `drvctl wait NAME STATE`, `drvctl kill
  NAME`, `drvctl fallback NAME`, and in test builds `drvctl crash NAME N
  [always]` (the bound driver crashes on its N-th request).
* `evildrv CASE` (test builds) is the malicious driver of the acceptance
  test.

## Writing a driver

`user/drv/drv.h`: `drv_open` (the inherited handle or a device name),
`drv_mmio`, `drv_irq` / `drv_irq_take` / `drv_irq_ack`, `drv_dma` (mapping
+ device address), `drv_pio_in/out` (I/O BAR), `drv_ring_open`, `drv_next`,
`drv_data` / `drv_data_dma`, `drv_complete`, `drv_kick`, `drv_wait`. A
driver must reset its device on start (the previous driver may have died at
any point) and must not touch files on a disk it or another user-space
driver serves.

## Limits

* With the IOMMU off (no DMAR table, `iommu=off`) a driver is not confined:
  it can program its device to DMA anywhere (the control run of the
  malicious-driver test shows it). QEMU's legacy virtio devices bypass the
  vIOMMU (D-2.0a), so `vnetd` is not confined under QEMU either.
* The NVMe MSI-X table lives in the BAR the driver maps; without interrupt
  remapping a malicious driver could rewrite it (D-2.0c-11).
* Crash dumps (1.8) need the in-kernel NVMe driver: with nvmed bound, the
  dump is not written (`panic_write` is not offered) (D-2.0c-9).
* One NVMe controller and one virtio-net card are offered.
