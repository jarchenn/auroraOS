# Architecture

Aurora 0.9.0 is an SMP x86-64 kernel (1–16 CPUs; see [smp.md](smp.md)) with preemptively scheduled,
isolated user processes (ring 3, one address space each; see
[processes.md](processes.md), [userland.md](userland.md)). Since 0.7 the
desktop is user space too: a display server and one process per app,
talking over local sockets and shared memory ([desktop.md](desktop.md)). A
fault in any of them kills only that process; init restarts the display
server. 0.8 added the drivers a UEFI PC needs (tested on QEMU's device
models, [hardware.md](hardware.md)); 0.9 hardened kernel and user memory
(NX, W^X, SMEP/SMAP/UMIP, guard pages, stack protector, static-PIE user
programs with ASLR; [threat-model.md](threat-model.md)), and the 0.9.0 merge
runs every 0.8 driver under those protections.

## Layers

```
 ┌─────────────────────────────────────────────────────────────────────────────┐
 │ user space (ring 3, one address space per process)                          │
 │                                                                             │
 │  init (pid 1) ─ starts/restarts ─► display server ◄─ local socket + shm ─┐ │
 │                                    (compositor, WM, menu bar, dock,      │ │
 │                                     keymaps, clipboard, launcher)        │ │
 │  Terminal ─pty─► sh ─► programs     Files  Notes  Settings  Welcome  apps ┘ │
 │  mixer (audio service)              installer   Lua   coreutils             │
 │                                                                             │
 │  libc: newlib + Aurora layer (start-up, syscalls, pthreads, signals, spawn) │
 │  GUI: client library, toolkit, dialogs, TrueType text (user/gui)            │
 ├──────────────────────────── int $0x80 (aurora_abi.h) ───────────────────────┤
 │ kernel (ring 0)                                                             │
 │  processes, threads, signals, ELF loader │ scheduler (SMP, BKL for syscalls) │
 │  VFS: /system initramfs, /home PFS or RAM, /tmp, /dev nodes                 │
 │  IPC: pipes, local message sockets (fd passing), shared memory, ptys        │
 │  network: ARP, IPv4, ICMP, UDP, DHCP, DNS, TCP client, netlog               │
 │  block layer + GPT, PFS, FAT32 writer │ memory: pmm, vmm, heap, COW, mmap   │
 │  drivers: PS/2, framebuffer + Bochs, ACPI, LAPIC/IOAPIC, HPET, RTC, PCI     │
 │           (MSI/MSI-X), virtio-blk/net, AHCI, NVMe, xHCI + HID + MSC,       │
 │           e1000e, HDA │ log, pstore, panic screen                           │
 ├─────────────────────────────────────────────────────────────────────────────┤
 │ firmware (UEFI or BIOS) ─► Limine 12.9.3 (boot menu, kernel + initramfs)    │
 └─────────────────────────────────────────────────────────────────────────────┘
```

| Topic | Document |
|---|---|
| Boot path, Limine, memory map handover | [boot.md](boot.md) |
| Physical and virtual memory, heap, address-space layout | [memory.md](memory.md) |
| Processes, threads, scheduling, signals, faults | [processes.md](processes.md) |
| SMP, locking, the big kernel lock, ACPI | [smp.md](smp.md) |
| libc, programs, system-call coverage | [userland.md](userland.md), [syscalls.md](syscalls.md) |
| VFS, PFS, paths, errors | [filesystem.md](filesystem.md) |
| Input decoding | [input.md](input.md) |
| Network stack | [networking.md](networking.md) |
| Desktop, display protocol, toolkit | [desktop.md](desktop.md) |
| Drivers for real PCs (0.8), installer | [hardware.md](hardware.md) |
| Tests | [testing.md](testing.md) |
| Why things are the way they are | [decisions.md](decisions.md) |

## Boot

```
 Limine (UEFI or BIOS) ──► _start (entry.S) ──► kmain_early (Limine stack)
        serial ─► boot_collect (validate + copy Limine responses)
        fb_init ─► diagnostic console ─► cpu_detect ─► GDT/TSS ─► IDT
        pmm_init (bitmap) ─► pstore region claimed (0.8)
        vmm_init (own page tables, W^X sections, CR3 switch)
        ─► CR0.WP, SMEP, SMAP, UMIP on (0.9)
   switch_stack_and_call(guarded kernel stack) ──► kmain_stage2
        reclaim bootloader memory ─► heap ─► self-tests
        scheduler (task 0 = this stack, idle task) ─► BKL
        PIC remap + LAPIC virtual wire ─► PIT 250 Hz ─► PS/2 ─► sti
        ACPI tables ─► LAPIC + IOAPIC (PIC masked) ─► LAPIC timer
        ─► start APs (INIT-SIPI-SIPI) ─► SCI/power button
        ─► CSPRNG seed: RDSEED/RDRAND, jitter (0.9) ─► HPET/TSC (0.8)
        ─► PCI scan ─► virtio-rng (0.9) ─► AHCI, NVMe, GPT partitions (0.8)
        VFS: /system (initramfs, RO) + /home (ramfs, RW)
        virtio-blk data disk, else an Aurora GPT partition ─► /home on PFS
          (format-1 disks are migrated to format 2 here)
        virtio-net or e1000e? ─► network task (DHCP, netlog)
        HDA (/dev/audio), xHCI (usb task: HID, hubs, mass storage)
        init (pid 1) ─► AURORA_BOOT_OK ─► power_main (task 0: restart/power-off)
        init ─► /system/bin/display (restarted if it exits) ─► welcome, apps
        init ─► /system/bin/btd (2.1, restarted if it exits) ─► /dev/usbraw0, /dev/inputinject
```

Two boot media exist. The **live image** (`build/aurora.img`) is an MBR
disk with one FAT partition holding Limine, the kernel and the
initramfs; `/home` is in RAM unless the machine has an Aurora partition.
An **installed disk** is GPT with an EFI system partition and an Aurora
partition (below). Both boot the same kernel and initramfs; the system
image is the initramfs, so "upgrading the system" means replacing that
pair of files.

## Kernel

* **CPU and interrupts** (`kernel/arch/x86_64`): per-CPU GDT/TSS/IST and
  GS-based per-CPU data, an IDT whose stubs build one frame layout, LAPIC
  timers and IPIs (TLB shootdown, reschedule), IOAPIC routing, MSI/MSI-X
  for PCI devices. Details below ("Interrupt flow").
* **Memory** (`kernel/memory`): a bitmap page allocator, the kernel's own
  page tables (higher half, HHDM), a bounded kernel heap, user address
  spaces with demand paging, copy-on-write `fork`, `mmap`/`mprotect`,
  shared-memory objects. W^X is enforced for user programs.
* **Processes** (`kernel/core/process.c`, `sched.c`, `signal.c`): ELF64
  static executables, threads sharing an address space, `fork`,
  `execve`, native `posix_spawn`, `waitpid`, process groups and sessions,
  POSIX signals with masks and `sigreturn`, uid/gid with permission checks.
  One global run queue served by all CPUs; system calls run under the
  big kernel lock (BKL), while the scheduler, allocators and VMM have
  their own locks (D-0.5-2, D-0.5-3).
* **System calls** (`kernel/core/syscall.c`): `int $0x80`, numbers and
  structures in `kernel/include/abi/aurora_abi.h`, user pointers copied
  and checked; reference generated into [syscalls.md](syscalls.md).
* **Users and sandboxes** (1.3, `kernel/core/accounts.c`, `sandbox.c`,
  `audit.c`, `sys_users.c`): the account file and Argon2id password
  checks, login/su/sudo with rate limits, search permission on every
  directory of a path, narrow-only sandboxes inherited by children and
  checked on every path, device, socket and privileged call, and the
  kernel-written audit log; see [security.md](security.md).
* **Files** (`kernel/fs`): one VFS tree with `/system` (the initramfs,
  read only, data used in place), `/home` (PFS on disk, or a RAM
  filesystem), `/tmp` (RAM) and device nodes under `/dev` (display,
  input, ptmx, audio, disks, hwinfo, pstore, boot files, urandom, ...).
  Open files, descriptors with `O_CLOEXEC`/`O_NONBLOCK`, `poll`.
* **IPC**: pipes, local message sockets with descriptor passing (the
  display protocol runs on them), shared memory, pseudo-terminals with a
  line discipline, signals.
* **Network** (`kernel/net`): one interface (virtio-net or e1000e), ARP,
  IPv4, ICMP, UDP, DHCP, DNS, a TCP client; the stack runs in a kernel task.
* **Block and drivers** (`kernel/drivers`): a block layer with GPT
  partitions over virtio-blk, AHCI, NVMe and USB mass storage; xHCI with
  hubs and HID; HDA audio; HPET/TSC/RTC time. Every driver has run only on
  QEMU's models ([supported-hardware.md](supported-hardware.md)).
* **Diagnostics**: the kernel log (serial, `/dev/console`, UDP `netlog`), a
  panic screen with registers and a backtrace, a panic log in reserved RAM
  that survives a warm reset (`/dev/pstore`), `/dev/hwinfo` counters, and
  in test builds `@@` markers and a lock-order validator.

Portable modules (decoders, event queues, rect math, VFS, PFS, GPT, FAT32,
the ESP upgrade logic, initramfs, ELF validation, heap and page-allocator
cores, protocol parsing, HID descriptors, ACPI tables, inflate) contain no
hardware access and are compiled unchanged into the host unit tests.

## User space

* **init** starts the display server and restarts it if it dies, and reaps
  orphans.
* **The display server** (`user/gui/server`) owns `/dev/display` and
  `/dev/input`: it composes app buffers (shared memory) with server-side
  decorations, routes input, draws the menu bar and dock, keeps the
  clipboard and settings, and launches apps. Apps are separate processes
  that speak the display protocol over a local socket
  ([desktop.md](desktop.md)); a crashing app takes only itself down.
* **Apps**: Terminal (a pty, built-in commands, `sh` for the rest), Files,
  Notes, Settings, Welcome, and the Greeter example; all on the client
  library and the toolkit.
* **Programs** in `/system/bin`: `sh`, coreutils-style tools, network
  tools, `lua`, `install`, `mixer`/`play`, and test programs.
* **libc**: newlib 4.6 with Aurora's start-up, system-call wrappers,
  pthreads, locks, `posix_spawn` and termios ([userland.md](userland.md)).

## Storage and the installed system

```
 installed disk (GPT)
 ├─ EFI system partition (FAT32, 64 MiB)
 │    /EFI/BOOT/BOOTX64.EFI              Limine
 │    /boot/limine/limine.conf           entry 1: current, entry 2: previous
 │    /boot/aurora/kernel-<gen>.elf      the system, one pair per generation
 │    /boot/aurora/initramfs-<gen>.img   (two generations are kept)
 └─ Aurora partition (the rest)          PFS: /home
```

* **PFS** ([filesystem.md](filesystem.md)) is a shadow-paged filesystem:
  every change is written to free blocks, then a new superblock (with a
  higher generation and a CRC) switches to it in one write, so a power
  loss leaves the old or the new state. The superblock carries a format
  version (2 since 1.0e); older formats are migrated forward at mount,
  newer ones are refused untouched (D-1.0-52).
* **Install and upgrade** (`user/bin/install.c`, `kernel/fs/espboot.c`):
  the installer writes a fresh disk, or, when it finds an Aurora install,
  upgrades only the ESP: the running system's kernel and initramfs become
  a new generation and entry 1 of the boot menu, the previous generation
  stays as entry 2, and the Aurora partition is never written. The order
  of writes keeps a bootable entry at every point (D-1.0-50, D-1.0-51).

## Security model

Processes are isolated by page tables; the kernel validates every user
pointer and ELF file; files have owner, group and mode bits checked on
`open`, `exec` and directory changes; only root may open raw disks,
`/dev/display`, `/dev/input` and `/dev/audio`, or power off. The desktop
session runs as root, so in practice a desktop user has full control.
There is no network listener (no TCP `listen`), no TLS and no Secure Boot.
Reporting: [../SECURITY.md](../SECURITY.md).

## Testing

Host unit tests compile the portable modules with ASan and UBSan,
including simulated power cuts after every write of a PFS commit and of
an ESP upgrade. Guest suites boot the real system in QEMU, drive it with
keys and mouse through QMP and check structured serial markers; each runs
at 1 and 4 CPUs and fails on a panic or a lock-validator report. See
[testing.md](testing.md).

## Source layout

| Directory | Contents |
|---|---|
| `kernel/arch/x86_64/` | entry, GDT/TSS, IDT, interrupt stubs + dispatch, page tables, per-CPU data, SMP start-up, context switch |
| `kernel/core/` | boot-info validation, logging/test markers, panic, pstore, event queues, scheduler, processes, signals, syscalls, ELF validation, local sockets, ptys, device nodes, power, main; 1.3 accounts, sandboxes, audit log |
| `kernel/memory/` | bitmap physical allocator, virtual layout, heap core + kernel heap, user address spaces, TLB shootdown |
| `kernel/fs/` | path rules, VFS, ramfs, initramfs parser, PFS, GPT, FAT32 writer, ESP install/upgrade (`espboot.c`) |
| `kernel/drivers/` | serial, framebuffer, PS/2 + decoders, ACPI, LAPIC/IOAPIC, PIT, HPET, RTC, PCI (MSI/MSI-X), virtio, AHCI, NVMe, block layer, xHCI, USB HID and mass storage, e1000e, HDA, display and input devices |
| `kernel/net/` | protocol parsing (portable), the IPv4 stack, TCP, netlog |
| `kernel/core/` (1.8) | `trace.c` tracepoint rings, `prof.c` NMI profiler + NMI dispatch, `gdbstub.c` GDB remote stub on COM2, `crashdump.c` ELF core dumps and `/dev/kdebug`; see [observability.md](observability.md) |
| `kernel/graphics/` | rect math, surfaces + primitives (shared with user space), diagnostic console |
| `kernel/include/abi/` | the user/kernel ABI shared with `user/` |
| `user/libc/` | Aurora's libc layer over newlib |
| `user/bin/` | the programs in `/system/bin` |
| `user/gui/` | display server, client library, toolkit, dialogs, text, apps |
| `initramfs/` | files copied into `/system` and the initial `/home` |
| `tools/` | build driver, image and initramfs writers, dependency fetcher, QEMU harness and test suites, `vm.py`, syscall-reference generator |
| `tests/host/` | host unit tests |
| `kernel/drivers/` (2.0a) | Intel VT-d IOMMU (`vtd.c`) and the per-device DMA mapping API (`dma.c`) with its portable parts (`dmar.c`, `iova.c`, `iopt.c`); see [iommu.md](iommu.md) |
| `kernel/core/` (2.0d) | asynchronous I/O rings: `aio.c` (ring descriptor, operations, waiting), `aio_ring.c` (portable SQ/CQ logic), `sysio` helpers in `syscall.c` shared by the system calls and the ring; see [async-io.md](async-io.md) |
| `kernel/arch/x86_64/uaccess.S` (0.9) | the only code that runs `stac`/`clac`: every kernel access to user memory (`copy_to_user`, `copy_from_user`, string copies) goes through it; `make check` enforces it |
| `kernel/core/` (0.9) | hardening status and self-tests, CSPRNG, clocks, rlimits/OOM killer, kcov, UBSan runtime; `fs/wlog.c` is the test-build block write log |
| `kernel/drivers/usb_raw.c` (2.1) | the USB raw interface node `/dev/usbraw<N>` (Bluetooth HCI transport for user space) and, in `input_dev.c`, `/dev/inputinject`; see [bluetooth.md](bluetooth.md) |
| `user/bt/` (2.1) | the Bluetooth host stack: portable protocol library (HCI, L2CAP, ATT/GATT, SMP, SDP, HID) + `btd`, the service; see [bluetooth.md](bluetooth.md) |

Modules marked portable (decoders, event queues, rect math, VFS, initramfs,
cmdline, textbuf, heap core, pmm core, formatter, ELF validator,
PFS, network protocol parsing, GPT, FAT32, HID and USB descriptor parsing,
the font check, crypto, and (2.0a) the DMAR table parser, the IOVA allocator
and the VT-d page-table builder) contain no hardware access and are compiled
unchanged into the host tests; the parsers of untrusted input also have
libFuzzer targets (`tools/fuzz/`).

## Interrupt flow

1. The CPU vectors through a 16-byte stub (`interrupt_stubs.S`). Stubs for
   vectors without a CPU error code push a dummy 0, so every frame looks
   alike: `[r15..rax][vector][error][rip cs rflags rsp ss]`.
2. `isr_common` saves all GPRs, clears DF, re-aligns RSP to 16 bytes and
   calls `interrupt_dispatch(frame)`.
3. Vectors 0–31: taken in user mode (CS RPL 3) → page faults inside a
   region are resolved (demand paging, copy-on-write); anything else
   becomes a signal for the thread (`process_user_exception`); taken in
   kernel mode → `panic_exception`. #DF runs on IST1 and NMI/#MC on IST2
   (per CPU), so a stack overflow into the guard page still reports.
   Entries from ring 3 execute SWAPGS first (per-CPU data). Vector 0x80
   (DPL 3 gate) → `syscall_dispatch`.
4. Device vectors (IOAPIC lines, MSI/MSI-X vectors; 0x40–0x43 are the LAPIC
   timer and IPIs) → registered handler → EOI.

All IDT entries are interrupt gates, so IF is clear inside handlers (the
syscall handler re-enables interrupts). Handlers are short: no
allocation, rendering or file I/O in IRQ context. After EOI, a return to
user mode (or idle) may switch tasks, and every return to user mode runs
`signal_return_to_user` (signal delivery, thread exit).

## Event handling

```
IRQ1/IRQ12, USB HID reports ─► input rings ─► wake /dev/input readers
/dev/input read (display server) ─► scan codes / mouse packets decoded
           ─► keymap, repeat, shortcuts, menus, dock, hit-testing, focus
           ─► S_KEY / S_TEXT / S_MOUSE to the focused or hovered app
app ─► redraw into a free shared buffer ─► C_COMMIT ─► damage ─► compose
     ─► /dev/display PRESENT (kernel copies to the framebuffer)
```

## Memory ownership

* Boot data: every Limine response is validated and copied into `g_boot`
  before the page-table switch; afterwards bootloader-reclaimable memory is
  released to the page allocator. The initramfs module stays in "kernel
  and modules" memory and the read-only VFS nodes point into it.
* Physical pages: owned by the bitmap allocator; page tables, kernel
  stacks and heap pages come from it.
* Kernel heap: VFS nodes, RAM file data, open-file descriptions, socket
  queues and message buffers, shared-memory page lists. Window buffers are
  shared-memory pages, freed when the last mapping and descriptor go.

* Device memory (0.8 under 0.9): DMA buffers (rings, PRP lists, xHCI
  contexts, HDA buffers) are whole pages from the page allocator, used
  through the HHDM (read/write, never executable); MMIO (BARs, MSI-X tables,
  HPET, LAPIC/IOAPIC) is mapped uncached and never executable, writable only
  when asked; the framebuffer is write-combining (if the PAT allows) and
  never executable; the pstore region is ordinary RAM claimed at boot.
  Drivers never touch user memory: device-node reads, writes and ioctls go
  through kernel bounce buffers and `copy_to_user`/`copy_from_user`.
* DMA confinement (2.0a, [iommu.md](iommu.md)): every DMA buffer is obtained
  through the per-device DMA API (`drivers/dma.h`), which with an Intel VT-d
  IOMMU grants it to that device's domain only — each device reaches just its
  own buffers, and a transfer elsewhere is blocked and faulted. Drivers
  program the device with the `dma_addr_t` the API returns, not a physical
  address. With no DMAR table that address is the physical address and
  behaviour is unchanged.

See [memory.md](memory.md) for the address-space layout.

## Known architectural limits

System calls, the VFS, PFS, the network stack and drivers run under the
BKL; user page faults resolve under it too. PFS rewrites its whole catalog
on every commit and keeps each file in one extent (64 KiB, 512 entries).
Block and USB transfers are synchronous. The desktop renders in software
on one monitor. TCP is a client without congestion control. No dynamic
linking, no job control, no symbolic links. The full list, with evidence,
is in `STATUS.md`.
