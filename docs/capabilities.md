# Capability handles (2.0b)

Every kernel object a process can reach is named by an entry of its
**handle table**: the object plus **rights bits**. Holding an entry is the
only way to use the object; uid and mode bits only decide which rights a
new handle starts with. Decisions: D-2.0b-1..11 in `decisions.md`; ABI in
`kernel/include/abi/aurora_abi.h` (the "2.0b" section) and
[abi/syscall-abi.md](abi/syscall-abi.md); tests in [testing.md](testing.md)
(`make caps`, host suite `handle`, fuzz target `handle`).

## Handles and descriptors

The 0.6 descriptor table *is* the handle table (D-2.0b-1): each of its 64
slots holds `struct fdesc { file, cloexec, rights, tag }`
(`kernel/include/core/handle.h`). An entry has two names:

| Name | Form | Used by |
|---|---|---|
| descriptor number | `0..63` (the slot) | POSIX calls, every 1.x program |
| handle value | `AURORA_HANDLE_TAG (0x40000000) \| tag << 8 \| slot` | the handle calls, and accepted by every call that takes a descriptor (read, write, poll, mmap, sendmsg, the ring's `sqe.fd`, ...) |

The tag is 22 random bits, never 0, drawn again every time a slot is filled
(open, dup, receive, spawn inheritance, dup2 over it), and never equal to
the slot's previous tag. Consequences (D-2.0b-2):

* a value from another process does not resolve here (its tag is not the
  tag of our entry in that slot; chance 1 in 4 million per guess);
* a closed value stays dead after its slot is reused;
* a spawned child that inherits a slot gets a new tag: the parent's value
  for it means nothing in the child, the descriptor number still works.

Descriptor numbers are what POSIX makes them: the lowest free slot, reused
at once. A program that wants stale-safe names uses handle values
(`SYS_HANDLE_DUP` returns one; `SYS_HANDLE_INFO.handle` gives the value of
any entry).

## Rights

| Right | Bit | Needed by |
|---|---|---|
| `AURORA_RIGHT_READ` | 0x01 | read, getdents, recv/recvfrom/recvmsg, accept, IRQ wait; every mapping |
| `AURORA_RIGHT_WRITE` | 0x02 | write, ftruncate, fsync, send/sendto/sendmsg, IRQ acknowledge; `PROT_WRITE` shared mappings |
| `AURORA_RIGHT_MAP` | 0x04 | mmap (files, shared memory, device memory, DMA buffers); display attach |
| `AURORA_RIGHT_CONTROL` | 0x08 | ioctl, `fcntl(F_SETFL)`, fchmod, socket bind/listen/connect/options/shutdown, device MMIO/IRQ/DMA |
| `AURORA_RIGHT_DUP` | 0x10 | dup, dup3/dup2, `fcntl(F_DUPFD)`, `SYS_HANDLE_DUP` |
| `AURORA_RIGHT_TRANSFER` | 0x20 | sending over a local socket, inheritance by a spawned child, a sandbox directory grant |

No right is needed for close, lseek, fstat, poll, `SYS_HANDLE_INFO`,
`SYS_HANDLE_REDUCE`. A call that needs a right the entry lacks fails with
`EACCES`; where POSIX already says `EBADF` (reading a handle opened
write-only, writing one opened read-only) it stays `EBADF`.

The table of which call needs what on which argument is one array in
`kernel/core/handle.c` (`handle_sys_rights`), checked once in
`syscall_dispatch` before the call runs (under the BKL, so the entry
cannot change in between). The 2.0d ring's `prepare()` uses the same
module (`handle_aio_rights`: READ for READ/RECV/ACCEPT, WRITE for
WRITE/SEND/FSYNC, CONTROL for CONNECT), so a ring operation never needs
less than the matching system call (D-2.0b-8). Descriptor passing checks
`TRANSFER` in `local_send`; `mmap` records the missing `WRITE` right on the
mapping so `mprotect` can never add it (`vma.deny`).

### Rights only shrink (D-2.0b-4)

* `SYS_HANDLE_DUP(h, mask)`: new entry with `rights & mask` (needs DUP).
* dup, dup3, `F_DUPFD`: the copy has exactly the original's rights.
* `SYS_HANDLE_REDUCE(h, mask)`: `rights &= mask` in place.
* Passing (`SYS_HANDLE_SEND` with a per-handle mask, or 1.x `SYS_SENDMSG`):
  the receiver's entry gets `rights & mask` of the sender's entry.
* spawn: inherited entries keep their rights; entries without `TRANSFER`
  are not inherited. fork copies the table (same entries, same tags).
* Derived handles (device -> MMIO/IRQ/DMA) get `intrinsic & device rights`.
* There is no call that adds a bit.

### Where the starting rights come from: the policy layer (D-2.0b-6)

uid, gid and mode bits (and the 1.3 sandbox's path grants) are checked when
a handle is **minted**: open (access mode -> READ/WRITE, plus MAP for files
and shared memory, CONTROL, DUP, TRANSFER), a directory open (WRITE only
if mode bits, uid and the current sandbox allow writing there), accept,
socket creation, shared memory, device open (root and not sandboxed).
After that only the rights are checked: a device handle passed to a uid
1000 process works for it; a read-only file handle passed to root stays
read-only.

## The calls (300-319)

| Nr | Call | |
|---|---|---|
| 300 | `SYS_HANDLE_DUP(h, mask, flags)` | -> handle value; flags `O_CLOEXEC` |
| 301 | `SYS_HANDLE_REDUCE(h, mask)` | |
| 302 | `SYS_HANDLE_INFO(h, struct aurora_handle_info *)` | value, slot, kind (`AURORA_HK_*`), rights, size, DMA address, object id |
| 303 | `SYS_HANDLE_CLOSE(h)` | |
| 304 | `SYS_HANDLE_SEND(sock, struct aurora_hmsg *)` | up to 8 handles with per-handle masks |
| 305 | `SYS_HANDLE_RECV(sock, struct aurora_hmsg *)` | handle values and their rights out |
| 306 | `SYS_HANDLE_SANDBOX(sb, grants, n)` | the sandbox built from handles (below) |
| 307 | `SYS_DEVICE_OPEN(name, flags)` | device handle (root, not sandboxed) |
| 308 | `SYS_DEVICE_MMIO(dev, index, flags)` | memory-region handle for MMIO range *index* |
| 309 | `SYS_DEVICE_IRQ(dev, index, flags)` | IRQ handle (`O_NONBLOCK` allowed) |
| 310 | `SYS_DEVICE_DMA(dev, bytes, flags)` | DMA buffer handle: memory mapped into the device's DMA domain |
| 311 | `SYS_DEVICE_INFO(dev, struct aurora_device_info *)` | 2.0c: name, PCI ids, state, driver pid, counters |
| 312 | `SYS_DEVICE_RING(dev, flags)` | 2.0c: memory handle of the request ring (binds the device) |
| 313 | `SYS_DEVICE_PIO(dev, struct aurora_pio *)` | 2.0c: port I/O inside the device's I/O BAR |
| 314 | `SYS_DEVICE_CTL(dev, op, arg)` | 2.0c: `KICK`, `FALLBACK` (test builds: `TEST_VICTIM`) |
| 315 | `SYS_DRV_SUPERVISE(0)` | 2.0c: the caller becomes the driver supervisor (root) |
| 316-319 | reserved | |

libc: `aurora_handle_*`, `aurora_device_*` in `<aurora.h>`.

## Kernel objects as handles

| Object | Kind | Created by | Notes |
|---|---|---|---|
| file, directory | `FILE`, `DIR` | open | |
| pipe, terminal, `/dev` node | `PIPE`, `TERMINAL`, `DEVNODE` | pipe2, open | |
| socket | `SOCKET`, `LOCAL` | socket, local listen/connect/accept, socketpair | |
| memory region | `MEMORY` | `SYS_SHM_CREATE`, `SYS_DEVICE_MMIO` (flag `MMIO`), `SYS_DEVICE_DMA` (flag `DMA`) | mapped with `mmap(MAP_SHARED)` |
| IRQ | `IRQ` | `SYS_DEVICE_IRQ` | `read` (8 bytes) waits for and returns the interrupts since the last read; `write` acknowledges; poll and the ring work on it |
| device | `DEVICE` | `SYS_DEVICE_OPEN` | ioctls are device specific |
| ring | `RING` | `SYS_AIO_SETUP` (2.0d) | not transferable (D-2.0d-4) |
| window | — | — | a display-server object: a client reaches its windows through its connection handle (`LOCAL`) and each surface through a `MEMORY` handle it passes to the server (D-2.0b-11) |

### Devices for 2.0c (D-2.0b-7)

`kernel/core/hdev.c` keeps devices the kernel offers to user space
(`struct hdev`: MMIO regions, IRQ lines, its own DMA domain from 2.0a's
`dma_domain_create`). 2.0b ships one, **capstub** (test builds only), a
software device: its MMIO range is one page of RAM, `AURORA_CAPSTUB_FIRE`
raises its IRQ, `AURORA_CAPSTUB_DMA_WRITE` makes it "DMA" a word to a device
address through its domain (`dma_lookup`; with no IOMMU, the identity
domain, the stub checks its own grant list the same way) and
`AURORA_CAPSTUB_MMIO_READ` reads its register as the device sees it. A DMA
buffer is physically contiguous, mapped into the domain when created and
unmapped (IOTLB invalidated) before its pages are freed, when the last
handle and mapping are gone (`shm_obj.release`).

## The sandbox on handles (D-2.0b-5)

`SYS_HANDLE_SANDBOX(sb, grants, n)` applies a 1.3 sandbox whose directory
grants are **directory handles** the caller holds (`AURORA_HG_DIR`): the
grant's access is the requested `READ`/`WRITE` bits, which must be rights
of that handle (and the handle needs `TRANSFER`); a write grant from a
read-only handle is refused with `EPERM` (audited as `sandbox-widen` when the caller is already sandboxed), as
is anything outside a current sandbox. `sb->ndirs` must be 0: no path
grants. Then every handle of the process is **closed** except those named
with `AURORA_HG_KEEP`, which keep their slot with `rights & mask`.
Everything is validated before anything changes.

The `sandbox` tool now uses it: it opens each `--ro`/`--rw` directory and
`/system` as directory handles and keeps only standard input, output and
error (plus `--keep FD`). A sandboxed program therefore holds exactly the
handles it was granted at launch, and everything it opens afterwards is
minted under the sandbox's policy. Inside a sandbox, opening a directory
mints a handle without `WRITE` unless the sandbox grants writing there, so
a nested sandbox cannot grant itself more.

What is still path- or flag-based: device grants (`--dev`, checked on
open), and the service grants `--net`, `--display`, `--ipc` (checked at
socket creation and connect). They are listed in
[abi/deprecations.md](abi/deprecations.md) as candidates for handles.

## Limits

* Handle values are 31-bit integers (they must fit the 1.0 ABI's `int32`
  descriptor fields: `pollfd.fd`, `sqe.fd`, `aurora_msg` arrays), so a tag
  is 22 bits: unforgeable within a process with probability 1 - 2^-22 per
  guess, not cryptographically.
* Descriptor numbers stay valid names (POSIX); they carry no tag.
* An IRQ handle's acknowledge only counts on capstub; on a 2.0c device it
  unmasks the MSI-X vector.
* 2.0c offers real PCI devices (`nvme0`, `vnet0`, test builds `edu0`):
  deriving from one binds it to the calling process, derived handles lose
  `TRANSFER` and are never inherited or forked (`file.bound`), MMIO is the
  BAR itself mapped uncached, IRQ handles are forwarded MSI-X/MSI vectors
  (masked until the acknowledge), and a process's death or revocation takes
  every derived mapping away at once. See [drivers.md](drivers.md).
