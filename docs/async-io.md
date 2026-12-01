# Asynchronous I/O rings (2.0d)

A submission queue (SQ) and a completion queue (CQ) shared between a
process and the kernel. A program writes requests into the SQ, makes one
system call to hand over any number of them, and later reads the results
from the CQ, often without another system call. It cuts the per-operation
system call cost for I/O-heavy work, and it is the interface 2.0c's
user-space drivers will use to talk to the kernel and their clients.

Kernel: `kernel/core/aio.c` (ring object, operations, waiting) and
`kernel/core/aio_ring.c` (portable index/queue logic, also compiled into the
host tests). ABI: the 2.0d section of `kernel/include/abi/aurora_abi.h`.
Library: `user/libc/include/aurora_aio.h` + `user/libc/src/aio.c`.
Decisions: D-2.0d-1..12 in [decisions.md](decisions.md).

## System calls

| Number | Call | Arguments | Result |
|---|---|---|---|
| 320 | `SYS_AIO_SETUP` | `struct aurora_aio_params *` | ring descriptor |
| 321 | `SYS_AIO_ENTER` | ring, `to_submit`, `min_complete`, `flags` (0), `int64 timeout_ns` | SQEs consumed |
| 322 | `SYS_AIO_STATS` | ring, `struct aurora_aio_stats *` | 0 |
| 323-329 | reserved | for 2.0c (registered buffers) | `ENOSYS` |

`SYS_AIO_SETUP` takes `sq_entries` (a power of two, 1..1024) and optionally
`cq_entries` (0 = twice the SQ; otherwise a power of two ≥ the SQ, ≤ 4096),
maps the ring region read/write into the caller and fills in its address,
size and array offsets. Errors: `EINVAL` (sizes, flags, reserved fields),
`EFAULT`, `EMFILE` (8 rings per process), `ENFILE` (64 in the system),
`ENOMEM`.

`SYS_AIO_ENTER` (1) moves completions waiting in the kernel backlog into the
CQ and retries parked operations, (2) consumes up to `to_submit` published
SQEs and runs each one (see below), and (3) if `min_complete > 0` and
`timeout_ns != 0`, waits until the CQ holds at least `min_complete`
entries, the timeout passes (`timeout_ns < 0`: no timeout), or a signal
arrives. It returns the number of SQEs consumed. If it consumed none, it
returns `-EINTR` (signal), `-ETIME` (timeout), `-EBUSY` (in-flight limit
reached: reap first) or 0. `-EINVAL` for flags ≠ 0, `min_complete >
cq_entries`, a non-ring descriptor, or a `sq_tail` more than `sq_entries`
ahead; `-EBADF` for a bad descriptor.

## The region

```
 0            struct aurora_aio_ring  (one page)
                sq_head  (kernel)   own 64-byte line
                sq_tail  (program)  own 64-byte line
                cq_head  (program)  own 64-byte line
                cq_tail  (kernel)   own 64-byte line
                sizes, masks, offsets, flags, cq_overflow, sq_invalid (kernel, informational)
 sqes_off     struct aurora_aio_sqe[sq_entries]   64 bytes each
 cqes_off     struct aurora_aio_cqe[cq_entries]   16 bytes each
```

Indexes are free-running 32-bit counters; the slot is `index & mask`.
The program owns `sq_tail` and `cq_head`; the kernel owns `sq_head` and
`cq_tail`.

**Memory ordering (SMP).** Producer: write the entry, then store the tail
with release ordering. Consumer: load the tail with acquire ordering, read
the entry, then store the head with release ordering (so the producer may
reuse the slot). The kernel's side is `aio_ring.c` (`__atomic_*` with
acquire/release); the library's is `aurora_aio.h`. On x86-64 these are plain
moves plus compiler barriers, which TSO makes sufficient; the code is
written against the C11 model, not against TSO. The host test
`two_thread_protocol` runs 200,000 operations between a producer thread
and a "kernel" thread with a checker on every payload.

**What the kernel does not trust.** It keeps its own `sq_head`, `cq_tail`,
sizes and masks and never reads them back from the region (it rewrites them
in the header on every entry, repairing anything the program wrote there). It loads
`sq_tail` once per entry call and refuses one more than `sq_entries` ahead
(`EINVAL`); it loads `cq_head` before each post and treats a head that makes
the CQ look over-full (or "ahead" of the tail) as a full CQ, so a CQE the
program has not consumed is never overwritten. It copies each SQE out of the
region once and only looks at the copy. The region is reached through the
kernel's own mapping of its pages (the direct map), never through the user
mapping, so unmapping or reprotecting the user view cannot make the kernel
fault. Every buffer an SQE names is user memory and is accessed only through
`copy_to_user` / `copy_from_user` (the 0.9 uaccess helpers) inside the
descriptor operations.

## Entries

```c
struct aurora_aio_sqe {          /* 64 bytes */
    uint8_t opcode, flags;       /* AURORA_AIO_OP_*, AURORA_AIO_SQE_NOWAIT */
    uint16_t reserved0;          /* 0 */
    int32_t fd;                  /* the object, by descriptor or handle value (2.0b) */
    uint64_t off, addr;
    uint32_t len, op_flags;
    uint64_t user_data;          /* returned in the CQE */
    uint64_t reserved[3];        /* 0 */
};
struct aurora_aio_cqe { uint64_t user_data; int32_t res; uint32_t flags; };
```

| Op | Fields | Result |
|---|---|---|
| `NOP` | — | 0 |
| `READ` / `WRITE` | `fd`, `addr`, `len`, `off` (`AURORA_AIO_OFF_CURRENT` = the descriptor's offset, which then advances) | bytes; explicit offsets only on regular files (`ESPIPE` otherwise) |
| `FSYNC` | `fd` | 0 |
| `POLL` | `fd`, `op_flags` = `POLL*` events | revents (one-shot) |
| `SEND` / `RECV` | `fd` (TCP/UDP socket or local socket), `addr`, `len` | bytes (`RECV` 0 = peer closed) |
| `ACCEPT` | `fd` (listening local socket), `op_flags` = `O_CLOEXEC`/`O_NONBLOCK` | new descriptor |
| `CONNECT` | `fd` (TCP/UDP socket), `addr` = `struct aurora_sockaddr *`, `off` = timeout ms (0 = 5000) | 0 |
| `TIMEOUT` | `addr` = `struct aurora_timespec *` (relative), `off` = completion count | `-ETIME` when the time passes; 0 once `off` other completions were posted |
| `CANCEL` | `addr` = target `user_data`, `op_flags` = `AURORA_AIO_CANCEL_ALL` | 0 (or the count with `CANCEL_ALL`), `-ENOENT`; each cancelled operation completes with `-ECANCELED` |

Every SQE produces exactly one CQE. Malformed SQEs (unknown opcode,
unknown flag, reserved field set, operation-specific fields out of range)
complete with `-EINVAL` and are counted in `sq_invalid`; they never fail the
entry call. Other errors are the same `-errno` values as the corresponding
system call (`EBADF`, `EFAULT`, `ENOTSOCK`, `ESPIPE`, `EPIPE`, `EAGAIN`
with `AURORA_AIO_SQE_NOWAIT`, ...). A ring descriptor is not a valid target
(`EINVAL`), which rules out reference cycles.

Arguments pointed to by `TIMEOUT` and `CONNECT` are copied when the SQE is
consumed; data buffers must stay valid until the CQE arrives.

## How operations run

There is no kernel worker thread (D-2.0d-2). When `SYS_AIO_ENTER` consumes
an SQE, it resolves the descriptor (taking a reference) and runs the
operation once in the calling thread, with `task->aio_nowait` set: every
point that would sleep waiting for data or room (pipes, local sockets,
terminals, TCP send, input, audio) returns "would block" instead
(`file_nonblock()`). If the operation completes, its CQE is posted at once.
If it would block it is **parked** in the ring (unless the SQE has
`AURORA_AIO_SQE_NOWAIT`, which completes it with `-EAGAIN`). Parked
operations are retried:

* at the start of every `SYS_AIO_ENTER` on the ring and after each batch of
  submissions (so a `READ` and the `WRITE` that satisfies it can go in one
  batch);
* whenever a thread waiting in `SYS_AIO_ENTER` is woken: by the poll wait
  queue (every pipe, pty, local-socket or descriptor change), by the nearest
  `TIMEOUT` deadline, and every 10 ms while an operation waits on a network
  socket (the 0.4 stack has no socket wakeup, as for `poll()`).

So operations make progress only while some thread of the owning process is
inside `SYS_AIO_ENTER` (a wait, or any submit). `poll()` on the ring
descriptor reports `POLLIN` when CQEs are waiting and `POLLOUT` when the SQ
has room, but does not itself run parked operations: an event loop should
wait with `aring_wait_cqe*` / `SYS_AIO_ENTER`, not with `poll()` alone.

`FSYNC` and `CONNECT` run to completion inside the entry call (bounded by the
disk and by the timeout): the PFS sync and the 0.4 TCP client have no
non-blocking form (D-2.0d-6). Regular-file reads and writes never sleep
(the VFS keeps file data in memory). Device reads (`/dev/disk/*`) may sleep
on the device, as with `read()`.

All of this runs under the big kernel lock. One thread at a time submits to
or retries a given ring (`r->busy`, a thread-owned flag held across the
operations, which may sleep with the BKL dropped); other threads entering the
same ring wait for it, and a thread waiting for completions does not hold
it. The kernel side is therefore safe for any number of threads; the
library's `struct aring` is single-producer, single-consumer (the `threads`
acceptance test shares one ring between four submitters behind a mutex and a
separate reaper thread).

### Bounds and overflow

At most `cq_entries` operations are in flight per ring: parked operations
plus completions waiting in the kernel backlog. A completion that finds the
CQ full goes into an ordered backlog of `cq_entries` entries, the header flag
`AURORA_AIO_RING_CQ_OVERFLOW` is set and `cq_overflow` counts it; the next
`SYS_AIO_ENTER` (after the program consumed some CQEs) moves the backlog in,
in order. With the bound reached, `SYS_AIO_ENTER` consumes no further SQEs
(`-EBUSY` if it consumed none) until the program reaps. Each operation
yields exactly one completion and admission is checked before an SQE is
consumed, so the backlog can never overflow: CQEs are never dropped (the
host test `randomized_admission_bound` checks this across random mixes).

### Signals

A wait in `SYS_AIO_ENTER` is interruptible. If the call consumed no SQEs it
returns `-EINTR`, and with `SA_RESTART` the kernel restarts it (safe, as
nothing was consumed); if it consumed some, it returns their count. Parked
operations are not affected by the signal. A `WRITE` to a pipe without
readers raises `SIGPIPE` exactly as `write()` does.

### Lifetime: exit, exec, fork

* **Close / exit / kill.** The ring is a descriptor (`FK_AIO`). When its
  last reference goes (close, or the process ending, even with a thread
  blocked in `SYS_AIO_ENTER` and operations parked), parked operations are
  dropped and their file references released; the region's pages are freed
  when the last mapping goes. The `exit-leak` acceptance test checks free
  pages, the kernel heap and the system-wide ring/operation counts across 30
  children that exit, are SIGKILLed or exec with 100 operations in flight.
* **exec** closes every ring of the process, with or without `FD_CLOEXEC`
  (the mapping is gone with the old address space).
* **fork / posix_spawn / descriptor passing: rings are not inherited**
  (D-2.0d-4). The child has neither the descriptor (the slot is empty) nor
  the mapping (the region's shared-memory object is marked `nofork` and
  `mm_clone` leaves it out); `sendmsg` with a ring descriptor fails with
  `EINVAL`. `dup` works within the process. The kernel additionally checks
  that the entering process owns the ring.

## Library (`<aurora_aio.h>`)

```c
struct aring r;
aring_queue_init(64, &r, 0);                 /* or aring_queue_init_params */
struct aurora_aio_sqe *s = aring_get_sqe(&r); /* NULL when the SQ is full */
aring_prep_read(s, fd, buf, len, AURORA_AIO_OFF_CURRENT);
aring_sqe_set_data(s, 42);
aring_submit_and_wait(&r, 1);                /* or aring_submit */
struct aurora_aio_cqe *c;
aring_peek_cqe(&r, &c);                      /* or aring_wait_cqe[_timeout] */
/* c->user_data == 42, c->res */
aring_cqe_seen(&r, c);                       /* or aring_peek_batch_cqe + aring_cq_advance */
aring_queue_exit(&r);
```

Preparation helpers exist for every operation (`aring_prep_nop`, `_read`,
`_write`, `_fsync`, `_poll`, `_send`, `_recv`, `_accept`, `_connect`,
`_timeout`, `_cancel`); `aring_stats` returns the kernel counters. Functions
return a count or a negative errno and do not touch `errno`. `aring_submit`
also enters when completions wait in the backlog.

## Benchmarks

`aiotest bench` (in `make aio`) measures 20,000 small (64-byte) I/Os to a
regular file and to a local socket, plain `read`/`write` vs the ring with 32
operations per entry (and 1 or 2 per entry). Results are in STATUS.md (2.0d
section). In short: the ring cuts system calls per I/O from 1 to 1/32 in
both cases; for the file, where a system call is cheap, the time per I/O
drops modestly; for the local socket, where every plain `write` wakes the
poll wait queue and the scheduler switches tasks ~3.7 times per I/O, the ring
batches those wakeups (0.12 switches per I/O) and is 6-8x faster.

## Handles (2.0b, done)

`sqe.fd` takes a descriptor or a handle value (no SQE flag: handle values
have bit 30 set and cannot be descriptor numbers). `prepare()` resolves it
with `proc_handle_get` and requires the rights `handle_aio_rights()` gives
for the opcode (READ for READ/RECV/ACCEPT, WRITE for WRITE/SEND/FSYNC,
CONTROL for CONNECT; none for POLL), the same table module as the system
calls, so a ring operation never needs less than the matching call; a
missing right completes the SQE with `-EACCES` (`-EBADF` as POSIX for an
access mode the open file lacks). IRQ handles work as ring READ targets
(they park until the interrupt). D-2.0b-8, `docs/capabilities.md`.

## For 2.0b (handles) and 2.0c (user-space drivers)

* **The ring is an object.** Its kernel state is a `struct aio_ring` owned by
  a `struct file` of kind `FK_AIO`. A capability handle can name that file
  (or the ring directly) instead of a descriptor; `SYS_AIO_ENTER` and
  `SYS_AIO_STATS` only need a lookup function that returns the file
  (`ring_of()` in `aio.c`), and the owner check stays.
* **Entries name objects by integer.** `sqe.fd` is resolved through the
  process's descriptor table when the SQE is consumed (`proc_fd_get` in
  `prepare()`), and the reference is held while the operation is parked.
  2.0b can add an SQE flag (e.g. `AURORA_AIO_SQE_HANDLE`) that makes `fd` a
  handle and resolve it through the handle table in the same place; nothing
  else in the ring changes. The `reserved` fields are checked to be zero, so
  they can carry new meaning later without ambiguity.
* **Rights.** A handle-based lookup should check the handle's rights for the
  operation (read/write/...) in `prepare()`; descriptor-based operations get
  the same checks as the system calls because both go through
  `core/sysio.h`.
* **Driver rings.** A 2.0c driver can keep using this ABI towards the kernel
  (its device's DMA buffers come from `drivers/dma.h` domains); a
  driver-to-client ring would reuse `aio_ring.c` (layout, indexes, backlog)
  with a different operation set. Numbers 323-329 are reserved for the
  registration calls that needs.

## Limits and known gaps

* Progress needs a thread of the process inside `SYS_AIO_ENTER`; there is no
  kernel-side polling (not required for 2.0d).
* `CONNECT`/`FSYNC` run synchronously inside the entry call; `ACCEPT` covers
  local listening sockets (the TCP stack has no listen/accept in 2.0a/0.9).
* Explicit offsets only for regular files (not for `/dev/disk/*`).
* No linked SQEs, no registered buffers or files, no `sigmask` argument to
  `SYS_AIO_ENTER`.
* Network-socket waits are polled every 10 ms (as `poll()` does).
