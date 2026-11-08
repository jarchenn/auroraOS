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

## D-1.4-1: uACPI 6.1.1 as the AML interpreter

* **Choice:** port uACPI (MIT) release 6.1.1, pinned to commit
  `fd92d3f3bdd614afda47d08ff5fc373c6d1e4c27` and the SHA-256 of its
  archive in `tools/fetch_deps.py`, compiled into the kernel from
  `third_party/uacpi-6.1.1/source` with the project's flags (style
  warnings off for third-party code). The kernel API is
  `kernel/drivers/acpi_os.c`; the namespace services are
  `kernel/drivers/acpi_aml.c`. The 0.5 table parser keeps running first
  (APIC and SMP set-up need it before an interpreter can run).
* **Alternatives:** LAI (smaller, less complete, little maintenance);
  ACPICA (the reference, but a large porting layer); uACPI 7.0.0
  (released 2026-10-16, three weeks before this work, with a rewritten
  kernel API: semaphores and pre-allocated work items); writing an
  interpreter.
* **Why:** the 0.5 roadmap names uACPI or LAI; uACPI is maintained, runs
  real firmware (it is tested against ACPICA's suite) and needs a small
  kernel API. 6.1.1 is the newest patch release with the API this port was
  written against; moving to 7.x is a follow-up (its release notes list
  many GPE and object-lifetime fixes; see D-1.4-9).

## D-1.4-2: S3 with a frozen scheduler and the AP trampoline as waking vector

* **Choice:** the power task (task 0, pinned to CPU 0) freezes every other
  task in the scheduler (`sched_freeze`: only it and the idle tasks run),
  suspends the drivers, saves PCI configuration, runs `_PTS`, parks the APs
  in their idle loops, and enters S3 with its registers saved like setjmp
  (`wake_save`). The FACS waking vector is the AP trampoline page (real
  mode, then long mode); the boot CPU comes back in `bsp_resume64` and
  jumps into the saved context. APs are restarted with INIT-SIPI-SIPI into
  their idle loops. The control state INIT loses (CR0/CR4/EFER/PAT and the
  MTRRs) is captured on the boot CPU and restored on every CPU.
* **Alternatives:** saving each AP's arbitrary context in an IPI handler
  (an AP could be parked inside kernel code, holding a lock); per-process
  freezer signals as in Linux.
* **Why:** the kernel is non-preemptive with a BKL, so "every other CPU
  runs its idle task" is a state that holds no lock and needs no saved
  context on the APs. Reusing the trampoline keeps one real-mode path.

## D-1.4-3: driver hooks, PCI state, and what resume means per device

* **Choice:** `core/devpm.c` registers suspend/resume hooks with an order:
  AHCI, NVMe, xHCI, e1000e, HDA, virtio-blk, virtio-net, display, PS/2
  (resume in reverse). Resume assumes the device was reset (it is, in QEMU
  and in real S3) and programs it from scratch with the memory allocated at
  boot. The PCI layer saves the standard header, MSI, MSI-X control and
  PCIe device control of every function and rewrites MSI-X tables from the
  vectors it handed out. xHCI enumerates every known device again and gives
  it back to its class driver if vendor and product match. Data in flight
  is not preserved: HDA drops the up to 64 KiB buffered at suspend,
  virtio-net/e1000e drop queued frames.
* **Why:** a reset-and-reinitialise resume works whether or not firmware
  preserved anything, and it reuses the tested init code.

## D-1.4-4: INTx through _PRT

* **Choice:** INTx routing (D-0.8-3's gap) uses the root bridge's `_PRT`;
  link devices' `_CRS` give GSI, trigger and polarity; their settings are
  written back with `_SRS` after S3. Devices behind bridges, and machines
  without a usable `_PRT`, keep the 0.8 Interrupt-Line rule.
* **Why:** that is how ACPI describes PCI interrupts; the fallback keeps
  0.8 behaviour where `_PRT` cannot be used.

## D-1.4-5: laptop devices on QEMU through a test SSDT

* **Choice:** QEMU 11.1 has no battery, AC, lid or backlight model
  (`-device help` lists none; the only ACPI device is `acpi-erst`).
  `tools/ssdt_power.py` assembles an SSDT (a small AML assembler in Python;
  there is no iasl on the build host) with `PNP0C0A`, `ACPI0003`,
  `PNP0C0D`, a `_BCL`/`_BCM` device and `_PSS`/`_PCT` on `\_SB.CPUS.C000`;
  its state lives in QEMU's `pc-testdev` latch at port 0xE0, written by the
  host through HMP `o`. The kernel polls `_LID`, `_PSR` and `_BST` once a
  second and immediately after a Notify; changes become `/dev/power`
  events.
* **Alternatives:** an embedded-controller model (QEMU has none); events
  through a GPE (QEMU's GPE status bits are only set by its own hot-plug
  and vmgenid code, whose handlers the DSDT owns).
* **Why:** the methods are evaluated by the real interpreter, as firmware
  would provide them; only the hardware behind them is a latch. GPE ->
  method -> Notify is tested with QEMU's real PCI hot-plug GPE instead.

## D-1.4-6: idle with MWAIT on bare metal, HLT under a hypervisor

* **Choice:** MONITOR/MWAIT on `need_resched` with the deepest C-state
  hint CPUID leaf 5 lists when the CPU reports it and no hypervisor bit is
  set; HLT otherwise; `idle=mwait|hlt` overrides. ECX stays 0 (MWAIT is
  entered right after STI).
* **Why:** under a hypervisor HLT is the efficient exit, and QEMU TCG's
  MWAIT returns at once when there is more than one CPU (and raises #GP for
  a non-zero ECX), which would turn idle into a busy loop.

## D-1.4-7: frequency: HWP, then CPPC, then _PSS/_PCT

* **Choice:** Intel HWP (IA32_PM_ENABLE, IA32_HWP_REQUEST over the
  capabilities' range, EPP 0 or 0x80), else the AMD CPPC MSRs, else ACPI
  `_PSS`/`_PCT` (IA32_PERF_CTL only with EIST; I/O and memory registers as
  `_PCT` names them, each change confirmed by the status register).
  Policies `performance` (P0, EPP 0) and `powersave` (the lowest state,
  EPP 0x80).
* **Why:** hardware P-states are what current CPUs want; `_PSS` covers the
  rest. On QEMU only the `_PSS`/`_PCT` I/O-register path can run; HWP and
  CPPC follow the vendor manuals but are untested.

## D-1.4-8: what is not claimed

* **Choice:** no embedded-controller driver (`PNP0C09` operation regions,
  `_Qxx` queries), no S4/S1/S2, no `_PRW` wake set-up, no runtime D-states,
  no tickless idle, display resume only for Bochs DISPI. Watts were not
  measured: QEMU has no power model, so idle is reported as residency and
  wakeups per second (STATUS.md), and the comparison with the 1.0
  baseline needs hardware.
* **Why:** none of these can be exercised on QEMU; they are listed so the
  first laptop bring-up knows where to start (an EC driver first: real
  batteries and lids almost always sit behind one).

## D-1.4-9: local fixes to the pinned uACPI, applied after verification

* **Choice:** `tools/patches/uacpi-6.1.1.py` lists exact replacements that
  `tools/fetch_deps.py` applies after the archive's SHA-256 matched (each
  must match exactly once; the stamp records the patch file's hash). Both
  fixes come from the AML fuzzer: F-1.4-2 rejects a PkgLength that reaches
  past the code being executed and a block that ends outside its enclosing
  block (without it a GPE method could make the interpreter read past its
  code buffer); F-1.4-3 rejects an Extended Interrupt descriptor whose
  interrupt count does not fit its length (`_CRS` conversion read past the
  buffer).
* **Alternatives:** moving to uACPI 7.0.0 (its release notes mention
  neither bug); disabling GPEs.
* **Why:** the kernel reading past a heap buffer on firmware input is a
  security bug under 0.9's rules; the fix is small and reviewed here until
  upstream has one.

## D-1.4-10: power events and status for user space

* **Choice:** `/dev/power` (anyone may read; root writes commands) is an
  event stream: each opener sees every event posted after it opened it,
  one line each; before freezing, the kernel waits up to 2 s for readers to
  read `suspend`. `/dev/powerinfo` is text; `SYS_POWER_STATUS` (220, a
  `copy_to_user` of a fixed struct) feeds the menu bar; `SYS_POWER` gains
  how = 3 (suspend). Policies: power button poweroff (the old default),
  lid close suspend.
* **Why:** a stream fits the existing device-node model and poll();
  numbering starts at 220 as the release plan asks; the button default
  keeps `make smp`'s power-button test meaningful.
