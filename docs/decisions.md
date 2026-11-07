# Decision records

Short records for the "design decisions to settle first" in the roadmap.
Each gives the choice, the alternatives and the reason. A later release may
revisit a decision; when it does, it adds a new record instead of editing
the old one.

## D-0.5-1: no AML interpreter yet

* **Choice:** keep finding `\_S5` with a byte scan of the DSDT. Handle the
  power button through the fixed-feature PM1 event (no AML needed).
* **Alternatives:** integrate uACPI or LAI (the roadmap's suggestion);
  write an interpreter.
* **Why:** power-off and the power button are the only things 0.5 needs
  from ACPI, and both work on the reference machine (QEMU) without AML.
  Adding uACPI means vendoring about 30k lines of third-party code plus a
  kernel API layer (mutexes, events, memory mapping, PCI access) that the
  kernel does not have yet in a stable form. Revisit in 0.8: real firmware
  often has `\_S5` behind methods or conditionals that a byte scan cannot
  follow, and the power button may be a GPE device there.

## D-0.5-2: big kernel lock as a bridge

* **Choice:** a recursive, per-task BKL covers system calls, the VFS, PFS,
  the drivers, the network stack, the desktop and process management. The
  scheduler, timer, IRQ handlers, IPIs, page allocator, heap and kernel
  page-table updates have their own locks and never take the BKL.
* **Alternatives:** audit and lock every subsystem before starting APs.
* **Why:** it makes APs useful at once (user code runs in parallel) without
  a big-bang rewrite. The roadmap allows a BKL during 0.5c as long as the
  scheduler, allocator and fault paths stop taking it. The first two are
  done. **The user page-fault path still takes it**, because a fault means
  process teardown; it will lose the BKL when demand paging arrives (0.6
  `mmap`/COW).

## D-0.5-3: one global run queue

* **Choice:** a single task table scanned round-robin under `sched_lock`,
  with `on_cpu` ownership and reschedule IPIs.
* **Alternatives:** per-CPU run queues with periodic balancing that locks
  queues in CPU-ID order (the roadmap's design).
* **Why:** with at most 64 tasks and 8 CPUs, one lock is not the bottleneck
  (the BKL is). A global queue balances perfectly and needs no migration
  logic. Per-CPU queues become worthwhile with many tasks or CPU affinity
  for caches; revisit after 1.0's performance baseline.

## D-0.5-4: kernel stays non-preemptible

* **Choice:** the timer preempts only user mode and the idle task (roadmap
  decision).
* **Why:** it removes a class of SMP bugs (preemption with locks held,
  per-CPU data races) while the lock audit is incomplete.

## D-0.5-5: all device IRQs to CPU 0

* **Choice:** route every IOAPIC pin to the boot CPU (roadmap decision).
* **Why:** the devices are polled (virtio) or low-rate (PS/2, SCI), so
  distributing them gains nothing yet and adds failure modes. Revisit when
  an IRQ-driven NIC or disk lands.

## D-0.5-6: xAPIC only

* **Choice:** MMIO xAPIC. If firmware hands over in x2APIC mode, stay on the
  PIC with one CPU.
* **Why:** Limine on QEMU leaves the xAPIC enabled; x2APIC is deferred
  (roadmap). The fallback keeps the system usable instead of failing.

## D-0.6-1: newlib as the C library, built from its sources directly

* **Choice:** newlib 4.6.0 (pinned, SHA-512 checked), with Aurora's own OS
  layer (`user/libc/src`: system-call wrappers, start-up, TLS, pthreads,
  locks, posix_spawn, termios). `tools/userland.py` compiles the file lists
  in newlib's `Makefile.inc` fragments for Aurora's configuration; newlib's
  configure script and makefiles are never run. A handful of installed
  headers get small, listed patches (feature macros, `SA_RESTART`,
  `getline`, `lstat`, sigset macros), all in `userland.py`.
* **Alternatives:** mlibc (cleaner OS layer, but C++ and Meson); extending
  Aurora's tiny libc (months of work for `printf("%g")`, `strtod`, locale,
  regex...). The user picked newlib.
* **Why:** newlib covers ISO C plus a useful slice of POSIX (stdio, regex,
  glob, getopt, time) and libm, and its OS boundary is a small set of
  functions. Running its autotools build on Windows would be slow and
  fragile; the Makefile.inc lists are simple enough to evaluate directly.
  Two newlib configuration choices matter: `_REENT_THREAD_LOCAL` (errno and
  friends are compiler TLS, so threads need FS-based TLS from day one) and
  no positional printf arguments (newlib's implementation takes the address
  of a `va_list` parameter, which is wrong on x86-64).

## D-0.6-2: Aurora's own system-call numbers

* **Choice:** `int $0x80` with Aurora numbering and POSIX semantics; errno
  values, open flags, signal numbers, `struct termios` and the wait status
  encoding equal newlib's so the libc passes them through. A compile-time
  check (`user/libc/src/abi_check.c`) fails the build on any mismatch.
* **Alternatives:** the Linux x86-64 ABI.
* **Why:** the roadmap advises against promising Linux binary
  compatibility. Matching newlib's constants instead of Linux's removes a
  translation layer. (The check caught a real mismatch during bring-up:
  newlib numbers SIGUSR1/SIGUSR2/SIGWINCH 30/31/28, not 25/26/24.)

## D-0.6-3: static linking only

* **Choice:** every program links crt0, libaurora, libc and libm statically
  (about 100 KB each; Lua 440 KB).
* **Why:** roadmap decision; there is no dynamic loader.

## D-0.6-4: shell and coreutils written for Aurora

* **Choice:** `sh` (pipelines, redirection, lists, quoting, variables,
  globbing, builtins) and small utilities (`cat grep wc echo ls mkdir rmdir
  rm mv cp touch head kill sleep env chmod id uname pwd tee printf true
  false`) are original code.
* **Alternatives:** porting dash and sbase.
* **Why:** both alternatives expect a fuller POSIX (job control, `/bin/sh`
  paths, `wait3`, `sigsetjmp` everywhere) than 0.6 provides; the small
  originals exercise exactly what 0.6 implements and keep the image free of
  more third-party code. A ported interpreter (Lua) is the third-party
  exercise the roadmap asks for.

## D-0.6-5: the desktop session runs as root

* **Choice:** programs started from the Terminal run as uid 0; a second
  account (`user`, uid 1000) exists in the user table. Mode bits, owners
  and groups are stored on every file (persisted by PFS) and checked in
  open, exec, mkdir, unlink, rename, chmod and chown.
* **Why:** the roadmap's "single-user by default, but the checks are real".
  The acceptance test drops a child to uid 1000 with `setuid`. There are no
  set-user-ID files and no login.

## D-0.6-6: what stays out of 0.6

* **Shared memory:** `mmap(MAP_SHARED)` fails with ENOTSUP (the roadmap
  defers shared memory to 0.7a). Private file mappings are copies.
* **Job control:** no stopping or `fg`/`bg`; SIGSTOP, SIGTSTP, SIGTTIN and
  SIGTTOU are ignored by default instead of stopping a process (roadmap:
  job control deferred). Ctrl+C reaches the whole foreground process group.
* **Symbolic and hard links:** not supported (`link` fails with EMLINK,
  `symlink` with ENOSYS); the roadmap makes symlinks optional.
* **User page faults still take the BKL:** demand paging and copy-on-write
  are resolved under it (address spaces are BKL-protected). D-0.5-2's plan
  to move faults off the BKL is not done; it needs a per-address-space lock
  first.

## D-0.7-1: the desktop leaves the kernel

* **Choice:** the window manager, compositor, menu bar, dock and every app
  are user processes. `init` starts `/system/bin/display` (the display
  server) and restarts it when it exits (at most five starts a minute);
  each app (`terminal`, `files`, `notes`, `settings`, `welcome`) is its own
  process that connects to the server. The kernel keeps the framebuffer
  driver, the diagnostic console (shown again when the server exits) and a
  power task (task 0) for restart and power-off.
* **Why:** the 0.7 prerequisites assume the 0.2 "desktop as a user-space
  service", which 0.2 had deferred; the acceptance test "killing the
  compositor leaves the kernel running and the session restartable" cannot
  pass while the desktop is kernel code. Most of the 0.1 desktop code moved
  as is (`git mv` into `user/gui`), so its behaviour and look carried over.

## D-0.7-2: scan-out by the kernel from a shared buffer

* **Choice:** the server composes into a shared-memory XRGB8888 buffer it
  attaches to `/dev/display`; `AURORA_DISP_PRESENT` copies damaged
  rectangles to the framebuffer, converting the pixel format there (the
  roadmap's "one internal format, converting only at scan-out"). The
  framebuffer itself is never mapped into user space.
* **Why:** no device memory in user page tables (no cache-type handling,
  no MMIO pages in the copy-on-write and release paths), and the copy is
  the same one the 0.1 kernel compositor already made. The cursor is a
  separate layer: the scene buffer is kept apart from the presented one, so
  moving the cursor copies two small rectangles and redraws it.

## D-0.7-3: local message sockets with descriptor passing

* **Choice:** a kernel IPC primitive of its own: connected, message-
  preserving sockets (`socketpair`, `listen`/`connect` on names in a small
  kernel namespace, `accept`), `sendmsg`/`recvmsg` carrying up to 64 KiB and
  8 descriptors per message. Names under `system.` can only be taken by
  root. Local sockets cannot be sent through local sockets.
* **Alternatives:** BSD `AF_UNIX` with paths in the VFS.
* **Why:** the display protocol needs message boundaries and descriptor
  passing (shared buffers), nothing more. Keeping names out of the VFS
  avoids socket nodes in PFS; refusing sockets-in-sockets avoids the
  reference cycles that Linux needs a garbage collector for.

## D-0.7-4: shared-memory objects

* **Choice:** `shm_create(size)` returns a descriptor; `mmap(MAP_SHARED)`
  of it maps the same pages in every process; `MAP_SHARED|MAP_ANONYMOUS`
  makes an unnamed object shared with children. Pages are allocated when
  the object is created (at most 64 MiB) and are never copy-on-write.
* **Why:** window buffers are written in full on every frame, so lazy
  allocation would only move the cost; eager pages keep the fault path
  simple (it maps the object's page). Page lifetime reuses the 0.6 share
  counts: the object holds one reference per page, each mapping one more.

## D-0.7-5: Bochs display adapter for mode setting

* **Choice:** runtime resolution changes through the Bochs DISPI registers
  of QEMU's standard VGA (`-vga std`), used only when its linear
  framebuffer is the one the bootloader reported. Twelve modes from 800x600
  to 2560x1440 are offered, filtered by video memory.
* **Alternatives:** virtio-gpu 2D.
* **Why:** the reference machine already uses `-vga std`; DISPI is a few
  port writes, while virtio-gpu needs a virtqueue driver and its own
  resource and scan-out management. Integer 2x scaling (optional in the
  roadmap) is not implemented.

## D-0.7-6: fonts

* **Choice:** stb_truetype 1.26 (public domain, pinned to a commit and a
  SHA-256) and DejaVu Sans, Sans Bold and Sans Mono 2.37 (Bitstream Vera /
  DejaVu licence, pinned SHA-256). Glyphs are rasterized once per font and
  size into a cache; anti-aliased coverage is blended in linear light;
  pair kerning comes from the font's `kern`/`GPOS` data (proportional faces
  only). The 0.1 Spleen bitmap fonts are the fallback when a font file
  cannot be loaded.
* **Why:** the roadmap's choice (stb_truetype first). Neither project
  publishes a digest next to the download, so the pinned digests are those
  of the files downloaded and inspected on 2026-11-06 (DEPENDENCIES.md).

## D-0.7-7: keymaps, repeat and text input in the display server

* **Choice:** `/dev/input` delivers raw scan codes; the server maps them
  with layout files from `/system/keymaps` (US and US-International with
  dead keys and an AltGr layer), repeats keys itself (configurable delay
  and rate; the keyboard's own repeats are dropped) and sends apps both key
  events and separate text events. The server also keeps the clipboard (its
  own copy, so content outlives the app that copied it).
* **Why:** the roadmap's "keymap files" and "text-input events separate
  from key events so an input method can plug in later". One process owns
  the keyboard state, so Caps Lock, dead keys and the LED stay consistent
  across apps.

## D-0.7-8: dialogs as sheets, apps single-instance

* **Choice:** the open and save dialogs are modal sheets drawn inside the
  app's window by the toolkit, not separate windows. Each app runs as one
  process with one main window; launching it again (dock, shortcut, Files
  opening a note) reaches the running instance.
* **Why:** a sheet needs no window-to-window parent protocol and keeps the
  dialog with its document. Single instances keep the 0.1 behaviour the
  interaction tests expect (one Notes, one Terminal).

## D-0.7-9: golden screenshots

* **Choice:** `make desktop` compares regions of QEMU screendumps with PNGs
  in `tests/golden/` (largest per-channel difference 8; at most 0.1 % of
  the pixels may differ). `--update-goldens` regenerates them; regenerated
  images are inspected by eye before they are committed.
* **Why:** rendering is deterministic under TCG, so the tolerance only
  absorbs differences in anti-aliasing should the code change slightly. The
  goldens are produced by Aurora itself; they show that rendering does not
  change unnoticed, not that it matches an external reference.

<!-- ===================== 0.8 (real hardware) ===================== -->

## D-0.8-1: no reference machine; QEMU device models stand in

* **Choice:** 0.8a (pick the machine) is not done: no physical machine is
  available to the agent building Aurora. Every 0.8 driver targets a device
  QEMU emulates (OVMF, `nvme`, `ahci`, `qemu-xhci` with `usb-hub`,
  `usb-kbd`, `usb-mouse`, `usb-storage`, `e1000e`, `intel-hda` +
  `hda-duplex`) and is tested only there (`make hardware`).
* **Alternatives:** wait for a machine before writing drivers (the
  roadmap's order); write drivers for real-only devices blind.
* **Why:** the drivers QEMU can exercise are the ones the roadmap's
  typical machine needs anyway (UEFI, AHCI or NVMe, e1000e, HDA, xHCI). The
  emulated models are simpler and more forgiving than silicon, so passing
  in QEMU is a precondition, not evidence, for real hardware. STATUS.md
  keeps the real-hardware acceptance tests as "not run (no hardware)".

## D-0.8-2: panic log in reserved RAM at a fixed address

* **Choice:** 64 KiB at the first of 0x3000000, 0x2800000, 0x5000000 that
  lies in usable RAM, claimed before anything else allocates: a header
  (magic, version, boot counter, CRC), a 32 KiB ring with the kernel log of
  the current boot (its head mirrored into the region on every line) and
  28 KiB for the panic report (with its own CRC, written by the panic path
  without locks or heap). The next boot copies both to the heap, logs the
  report (`pstore| ...`) and serves it as `/dev/pstore`; writing `panic`
  there forces a panic (root only).
* **Alternatives:** a region the firmware is told about (UEFI variables,
  ACPI ERST); a crash dump to disk.
* **Why:** warm resets keep RAM, and a fixed address needs no cooperation
  from the firmware or the bootloader. Tested with QEMU `system_reset`
  under OVMF and SeaBIOS; whether a given real firmware clears or reuses
  that RAM is unknown, which is why the region is validated by CRC rather
  than trusted.

## D-0.8-3: MSI-X, then MSI, then INTx without _PRT

* **Choice:** `pci_irq_setup` uses MSI-X when the device has it, else MSI,
  else legacy INTx (`pci=nomsix`, `pci=nomsi` force the fallbacks). Vectors
  come from an allocator (0x50-0xEF); all messages target the boot CPU
  (as D-0.5-5). INTx uses the firmware's Interrupt Line register (an ISA
  IRQ) mapped through the MADT overrides, level triggered, active high,
  with shared-line handlers.
* **Alternatives:** routing INTx through the ACPI `_PRT` (needs AML,
  D-0.5-1).
* **Why:** the roadmap makes MSI-X the default. The INTx mapping is right
  for QEMU's PIIX (PIRQs feed the ISA inputs of the IOAPIC); on most real
  chipsets PCI INTx lands on IOAPIC pins 16-23 and needs `_PRT`, so INTx
  is a QEMU-tested fallback only.

## D-0.8-4: block and USB transfers spin under the BKL

* **Choice:** AHCI, NVMe and USB mass storage are synchronous: the
  submitting CPU spins (with interrupts enabled) until the device's
  interrupt has been seen and the completion is in memory; a completion
  that arrives without its interrupt within 1 s is counted (`irq_missed`)
  and accepted. Interrupt endpoints (HID), the network and audio do sleep,
  in their own tasks or system calls.
* **Alternatives:** sleep on a wait queue until the interrupt.
* **Why:** PFS and the VFS run under the BKL and assume nothing else runs
  inside them; sleeping would drop the BKL in the middle of a commit. The
  tests check `irq_waits == commands` and `irq_missed == 0`, so the
  interrupt path is exercised even though the CPU does not sleep.

## D-0.8-5: /home only on partitions typed for Aurora

* **Choice:** the 0.3 virtio-blk data disk keeps priority. Otherwise
  `/home` goes on a GPT partition of type
  6A5B3C2D-8E1F-4A7B-9C0D-41555230524F: the one named by `home=` on the
  command line, else one on the disk the kernel was loaded from, else the
  first found. A blank partition is formatted; other disks are never
  written except through `/dev/disk/*` by root (the installer).
* **Why:** a real machine's internal disk may hold another system;
  formatting anything without an explicit Aurora partition is not
  acceptable.

## D-0.8-6: FAT32 writer and installer layout

* **Choice:** a small FAT32 module (format, mkdir, write/replace, read,
  VFAT long names, fixed timestamps; no delete or rename) shared by the
  installer and the host tests. The installer writes a GPT with a 64 MiB
  ESP (512-byte clusters) holding Limine's `BOOTX64.EFI`, a generated
  `limine.conf`, the running kernel and its initramfs, and an Aurora
  partition over the rest, blanked so the kernel formats PFS on first
  boot. It refuses partitions, read-only disks, disks under 128 MiB and
  the disk the system booted from.
* **Alternatives:** a FAT32 VFS backend; copying a prebuilt ESP image.
* **Why:** the ESP is written once by the installer; nothing else in
  Aurora needs to change files on it.

## D-0.8-7: one audio format and a user-space mixer

* **Choice:** HDA output fixed at 48 kHz, 16-bit, stereo; the path from
  an output pin (line out, speaker, headphone) to a DAC is found by
  depth-first search through connection lists; every amplifier on it is
  set to its 0 dB step. `/dev/audio` has one opener, the `mixer` service
  (started by init), which sums clients' streams with per-client and
  master volume and saturation. No resampling: `play` accepts 48 kHz WAV
  files only.
* **Why:** the roadmap's format. 0 dB amplifiers and integer mixing keep a
  single stream bit-exact, which the test checks in QEMU's capture.

## D-0.8-8: USB HID feeds the existing /dev/input

* **Choice:** keyboards run in the boot protocol and their usages are
  translated to PS/2 scan code set 1; mice run in the report protocol
  through the report-descriptor parser (boot protocol if the descriptor
  has no usable X/Y/buttons). Records join the PS/2 ones in `/dev/input`,
  so the display server, keymaps and repeat are unchanged.
* **Why:** the boot protocol is what every keyboard supports; the parser
  is needed for wheels and for mice whose reports differ from the boot
  layout. Keyboard descriptors are parsed too and logged, but not used.

## D-0.8-9: clocks

* **Choice:** the PIT and LAPIC timer keep driving ticks and timeouts. The
  HPET main counter is enabled; the TSC is calibrated against it over
  100 ms and offered as fine time only if CPUID reports an invariant TSC
  (QEMU's `qemu64` CPU does not). The RTC is read once at boot.
* **Why:** changing the scheduler's clock source is a larger change than
  0.8 needs; 0.8 adds the checks the roadmap asks for and measures the
  clocks against each other and against the host.

## D-0.8-10: test images with a command line and a boot script

* **Choice:** `tools/hwimage.py` builds test images whose `limine.conf`
  adds a kernel command line (`netlog=`, `pci=`, `home=`) and an optional
  module `autorun` that init runs under `sh` (`/dev/boot/autorun`).
  Release images have neither.
* **Why:** most 0.8 checks need no desktop interaction; a script runs them
  directly and reports through the serial log. The USB keyboard and the
  installed system are still driven through the desktop.

## D-0.8-11: OVMF pinned from a prebuilt edk2 release

* **Choice:** `rust-osdev/ovmf-prebuilt` `edk2-stable202605-r1`
  (`x64/code.fd`, `x64/vars.fd`), SHA-256 as published by GitHub for the
  asset, fetched by `tools/fetch_deps.py`; the harness prefers it to the
  firmware bundled with QEMU (`AURORA_OVMF=qemu` selects that one).
* **Why:** the task asks for OVMF pinned and hash-verified, and CI then
  does not depend on which edk2 a QEMU package ships.

## D-0.8-12: RTL8168 deferred

* **Choice:** no RTL8168 driver. QEMU has no model of it, so a driver
  could not be run at all; the roadmap allows either e1000e or RTL8168.
* **Why:** an untested driver would be a claim without evidence.

## 1.8 Observability

Decisions for release 1.8 (branch `roadmap-1.8`, built on 0.8). IDs are
D-1.8-N so they never collide with other releases' records. See
[observability.md](observability.md).

## D-1.8-1: tracepoints and per-CPU rings

* **Choice:** static `TRACE(cat, type, a, b)` macros guarded by one global
  category mask; one ring of 16384 fixed 32-byte records per CPU. A
  producer reserves a slot with a compare-and-swap on the head, fills it
  and publishes it with a release store of the slot's sequence number; the
  reader stops at the first unpublished slot. A full ring drops the new
  record and counts it (`lost`); nothing is overwritten. `START` empties
  the rings by moving the tail to the head. Records are drained by a
  root-only system call and written by `trace record` to a container that
  can live on a raw disk; `tools/trace2chrome.py` converts it to Chrome
  Trace Event JSON (which Perfetto also opens).
* **Alternatives:** overwrite-oldest rings (flight-recorder mode);
  disabling interrupts around a single-producer ring; patched-in
  (static-key) tracepoints; a Perfetto protobuf writer.
* **Why:** the CAS reservation lets interrupts nest on the same CPU
  without disabling them, so tracepoints are safe in every context except
  NMI. Drop-and-count makes losses visible, which the acceptance test
  needs; overwriting would silently lose the start of a trace. A mask test
  costs about 10 TCG cycles (measured, D-1.8-7), so code patching is not
  worth its complexity yet. Chrome JSON is plain text that common trace
  viewers read.

## D-1.8-2: profiler interrupt source (no PMU, HPET NMI)

* **Choice:** sample on NMIs from an HPET comparator (one-shot, re-armed
  each tick) routed to an IOAPIC input in 16..23 with NMI delivery to the
  boot CPU, which forwards an NMI IPI to the other CPUs. The kernel reads
  CPUID leaf 0xA and logs the PMU version, but has no PMU sampling path.
* **Alternatives:** PMU overflow interrupts through the LAPIC LVT (needs
  a PMU); `-accel whpx`; the LAPIC timer (maskable, so it misses code that
  runs with interrupts off).
* **Why:** QEMU TCG reports PMU version 0, and `-accel whpx` fails on the
  development host ("WHPX: No accelerator found"), so a PMU path could not
  be tested. An NMI clock still samples code with interrupts disabled.
  QEMU's IOAPIC delivered the NMI only to the boot CPU when it was
  addressed to physical destination 0xFF, hence the forwarding. QEMU's
  `pc` machine advertises only HPET route 2 (the PIT's input); the tests
  pass `-global hpet.hpet-intcap=0xff0104`, the routing QEMU gives q35 and
  that Intel chipsets provide. Measured: about 830-880 NMIs per second per
  CPU for a requested 1000 Hz under TCG.

## D-1.8-3: symbols resolved on the host

* **Choice:** samples carry the raw RIP, user/kernel, the process name and
  its load bias; `tools/aurora_prof.py` resolves them with the `.symtab`
  of `build/<variant>/kernel.elf` and of the program's ELF file.
* **Alternatives:** an in-kernel symbol table (kallsyms); symbolizing in
  the guest from `/dev/boot/kernel` and `/system/bin`.
* **Why:** the build already has unstripped ELF files and the host can
  read them, so the guest stays small. The load-bias field keeps this
  correct once 0.9's static PIEs are merged (`proc_load_bias()` in
  `kernel/core/prof.c` must then return `p->load_bias`).

## D-1.8-4: crash dumps on a typed GPT partition, as an ELF core

* **Choice:** a GPT partition of type
  6A5B3C2D-8E1F-4A7B-9C0D-43524153484B ("Aurora crash dump") holds a
  512-byte header and, from byte 4096, an ELF core file: `NT_PRPSINFO`,
  `NT_AUXV` (AT_ENTRY), one `NT_PRSTATUS` per CPU and `PT_LOAD` segments
  for the kernel image and the stack pages each CPU was on. EI_OSABI says
  GNU/Linux so debuggers use their x86-64 `CORE` note parsers (LLDB
  refuses a core of unknown OS). The panic path writes it through a polled
  `panic_write` driver operation, which only NVMe implements (its own
  bounce buffer and PRP list, completions polled without interrupts or
  timers). The next boot reports the dump and serves it as
  `/dev/crashdump`.
* **Alternatives:** a reserved region inside the Aurora partition; a
  private dump format plus a converter; dumping all of RAM; AHCI and
  virtio-blk writers.
* **Why:** a typed partition is never mistaken for data and is found the
  same way as `/home` (D-0.8-5). ELF cores load in debuggers directly. The
  kernel image plus stacks is enough for symbols, globals and every CPU's
  backtrace, and keeps the dump at about 2.3 MB. NVMe is the disk of the
  0.8 installer; other drivers can add `panic_write` later. User memory
  and the heap are not dumped.

## D-1.8-5: LLDB as the host debugger

* **Choice:** the acceptance tests drive LLDB 23.1.5 from the LLVM
  toolchain already installed on the development host (`lldb -b`). GDB is
  not installed there, and no GDB build was downloaded.
* **Alternatives:** fetching a pinned Windows GDB (an MSYS2 package or
  w64devkit).
* **Why:** the task allows LLDB when GDB is missing; LLDB speaks the GDB
  remote protocol and reads ELF cores; and it avoids running a newly
  downloaded executable. The stub sends a GDB-style target description
  that includes the x87 registers GDB requires for i386:x86-64, but **no
  test ran GDB itself**.

## D-1.8-6: GDB stub on COM2, CPUs as threads, safe memory access

* **Choice:** opt-in with `gdb=com2`. A byte from the debugger raises
  COM2's IRQ; the trapping CPU runs the protocol with interrupts off and
  stops the others with an NMI (they wait in the NMI handler with their
  frames published). Each CPU is a thread. Breakpoints are `int3` written
  through the direct-map alias of the page; memory reads and writes walk
  the current page tables and go through the direct map. A step on a CPU
  other than the one talking to the debugger releases only that CPU and
  parks the talker; the stepping CPU takes over at its #DB.
* **Alternatives:** QEMU's built-in gdbstub (`make debug`, already
  there); a stub on COM1 multiplexed with the log; stopping CPUs with a
  maskable IPI.
* **Why:** the roadmap asks for a stub in the OS, which can also work on
  real hardware. NMIs stop CPUs that spin with interrupts off. The
  page-walk accessor never faults on a bad address, needs no SMAP window
  (0.9: only `uaccess.S` may set AC), and patches read-only text without
  changing its mapping, so W^X is untouched.

## D-1.8-7: tracepoint overhead measured with the TSC

* **Choice:** `trace bench` (SYS_TRACE BENCH) times, with interrupts off,
  2,000,000 iterations of an empty loop and of the same loop with a
  disabled tracepoint, then up to 8192 iterations with it enabled; the
  suite takes the median of three runs.
* **Why:** the 1.0g baseline method is not in `integration`, so the task
  says to use the TSC. Under TCG the guest TSC follows host time, so the
  numbers are emulator cycles: useful for comparison, not a statement
  about real CPUs.

## D-1.8-8: compositor workload and planted hot function (test builds)

* **Choice:** in test builds the display server checks `/home/prof_load`
  and `/home/prof_hot` once a second. The first makes it recompose the
  whole screen every frame; the second also runs
  `compositor_planted_hotspot()` after each frame for twice the frame's
  time plus 4 ms. The profiler test requires that function to be the
  display server's hottest, and reports the hottest function of the plain
  workload as well.
* **Why:** a known answer checks attribution and symbolization end to
  end; making the duration relative to the measured frame time keeps it
  the hottest on any host speed.

## D-1.8-9: system call numbers

* **Choice:** `SYS_TRACE` 180, `SYS_TRACE_MARK` 181, `SYS_PROF` 182, at
  the end of the table as the task requires. `SYS_TRACE_MARK` runs without
  the BKL and does nothing while the user category is disabled.
