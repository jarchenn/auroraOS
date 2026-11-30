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

<!-- ===================== 0.9 (hardening) ===================== -->

## 0.9 Hardening

Decisions for release 0.9. The 0.8 agent owns its own IDs; these are all
D-0.9-N so the two sets never collide.

## D-0.9-1: SMAP and the single-writer uaccess layer

* **Choice:** SMEP, SMAP and UMIP are enabled (CR4) with CR0.WP, right after
  the kernel's own page tables are installed. Every kernel access to user
  memory goes through three helpers in `kernel/arch/x86_64/uaccess.S`
  (`uaccess_copy_to`, `uaccess_copy_from`, `uaccess_strnlen`); they are the
  only code in the kernel that runs `stac`/`clac`. `make check`
  disassembles `kernel.elf` and fails if any `stac`/`clac` appears outside
  those symbols. Every interrupt entry runs `clac` first (user code can set
  AC with `popf`).
* **Alternatives:** scattered `stac`/`clac` at each copy site.
* **Why:** keeping AC-setting in one audited file makes SMAP a real
  boundary: a stray `*(user_ptr)` anywhere else faults. The callers validate
  the range first (`mm_prepare`), so the helpers never fault.

## D-0.9-2: Meltdown and KPTI

* **Choice:** the kernel reads the CPU's Meltdown status
  (`IA32_ARCH_CAPABILITIES.RDCL_NO`, and the AMD/Hygon vendor exemption) and
  logs it. Kernel page-table isolation (KPTI) is **not** implemented. On the
  QEMU reference CPU (`qemu64`, AuthenticAMD) Meltdown is reported "not
  affected", so the 0.2 isolation claim stands unqualified there.
* **Why:** KPTI is a large change (per-process shadow page tables, trampoline
  entry/exit) with a real performance cost, justified only on an affected
  CPU. The gap is documented: on a Meltdown-affected CPU the kernel's memory
  is readable from user space through the side channel, and the hardening
  acceptance would need KPTI added. `docs/threat-model.md` lists this.

## D-0.9-3: guarded IST stacks and the stack protector

* **Choice:** each CPU's #DF and NMI/#MC IST stacks are vmm-mapped above an
  unmapped guard page (like the task stacks), not kept in `.bss`. The kernel
  is built with `-fstack-protector-strong` and a global guard
  (`__stack_chk_guard`) randomised at boot from RDRAND/TSC before any
  protected function returns. `__stack_chk_fail` routes through the
  hardening fault path.
* **Why:** a stack overflow into a guard page faults instead of silently
  corrupting the next stack; the canary catches buffer overflows that do not
  reach the guard page.

## D-0.9-4: user ASLR and static PIE

* **Choice:** user programs are static position-independent executables
  (ET_DYN linked at 0, only `R_X86_64_RELATIVE` relocations, applied by the
  kernel loader). Each `exec` randomises the image base, the stack top, the
  heap start and the mmap search base. `AT_BASE` carries the load bias.
  Stacks are never executable (`PT_GNU_STACK` must be non-exec, enforced by
  the ELF validator), W^X holds for every mapping, and `MAP_JIT` is a
  reserved opt-in that returns `ENOTSUP`.
* **Alternatives:** a fixed load address (0.6-0.8) with no ASLR.
* **Why:** ASLR needs position independence; a static PIE keeps the no-
  dynamic-linker model while randomising every base. The loader accepts only
  RELATIVE relocations and no text relocations, so the image stays W^X.

## D-0.9-5: debug-build heap hardening

* **Choice:** test and fuzz builds (`AURORA_HEAP_DEBUG`) add a redzone after
  every allocation (checked on free), fill fresh payloads with `0xBE`, poison
  freed payloads with `0xDD` and hold them in a bounded FIFO quarantine
  (256 blocks / 1 MiB) checked for writes when they leave it, and treat a
  free of a quarantined block as a double free. Release builds keep the plain
  allocator.
* **Why:** these catch overflow, use-after-free and double-free in the guest
  suites and under the syscall fuzzer without the cost in the release image.

## D-0.9-6: minimal kernel UBSan

* **Choice:** test and fuzz builds compile most of the kernel with
  `-fsanitize=undefined` (minus `function`, `vptr` and the float-cast checks)
  and link a tiny in-kernel runtime (`kernel/core/ubsan.c`) that logs one
  `UBSAN:` line per site and continues. The guest harness fails on any
  `UBSAN:` line. The runtime, the coverage hook and the panic path are never
  instrumented.
* **Why:** full UBSan runtimes assume a hosted libc; a small runtime gives
  the reports without one.

## D-0.9-7: coverage-guided syscall fuzzing

* **Choice:** the `fuzz` build adds `-fsanitize-coverage=trace-pc`; the hook
  (`kernel/core/kcov.c`, never instrumented) records the kernel PCs a thread
  reaches inside a system call into a per-thread buffer exported through
  `SYS_KCOV`. A user-space fuzzer drives random syscalls and deduplicates
  findings by stack hash.
* **Why:** per-task coverage exported to user space is what the roadmap asks
  for, and trace-pc is the simplest coverage mode.

## D-0.9-8: ChaCha20/BLAKE2s CSPRNG

* **Choice:** entropy is collected into a BLAKE2s pool with a conservative
  bit estimate; at 256 bits the pool is hashed into a ChaCha20 key (fast key
  erasure on every request). Sources: RDSEED (full credit), RDRAND (credited
  only without RDSEED), boot-time timing jitter, interrupt timing (1 bit per
  64 interrupts) and virtio-rng. `getrandom` (and `SYS_GETRANDOM`) block
  until the pool is seeded and never afterwards.
* **Alternatives:** trusting RDRAND alone, or a non-cryptographic PRNG (the
  0.1-0.8 TSC xorshift, now replaced).
* **Why:** a single hardware source can fail or be backdoored; the pool mixes
  several and only claims a seed at 256 estimated bits.

## D-0.9-9: separate monotonic and wall clocks

* **Choice:** `CLOCK_MONOTONIC` is the PIT tick count (never adjusted);
  `CLOCK_REALTIME` is an offset from it, initialised from the RTC and stepped
  by root through `clock_settime` (the SNTP service). A step never moves the
  monotonic clock.
* **Why:** timers and timeouts must not jump when the wall clock is corrected.

## D-0.9-10: resource limits and the OOM killer

* **Choice:** per-process `RLIMIT_AS` (resident pages), `RLIMIT_NOFILE`
  (descriptors) and `RLIMIT_NPROC` (processes per real uid, default 24 for
  non-root). When a user page cannot be allocated the kernel kills the
  largest non-init process (logging `OOM_KILL`) and retries, instead of
  panicking. Root is exempt from `RLIMIT_NPROC` (like `CAP_SYS_RESOURCE`).
* **Why:** a non-root fork bomb must hit a limit while root's desktop and
  services keep running; out-of-memory must degrade, not panic.

## D-0.9-11: host parser fuzzers (libFuzzer with a fallback)

* **Choice:** `tools/fuzz_build.py` builds libFuzzer harnesses (ELF, PFS
  image, IPv4/UDP/TCP/DNS/DHCP, TrueType fonts, USB HID report descriptors)
  when the host clang ships libFuzzer; otherwise it builds a deterministic
  fixed-seed mutation driver (`driver_main.c`) with ASan/UBSan. The corpus
  and findings live in the repo. The network harness runs the real
  `net_rx`/`ip_input`/`udp_input`/`tcp_input` with stubbed I/O.
* **Why:** libFuzzer is coverage-guided and far more effective; the fallback
  keeps the harnesses runnable where it is unavailable, and the choice is
  recorded here as the roadmap requires.

## D-0.9-12: block-layer write log and crash-consistency replay

* **Choice:** in test builds the data-disk block device is wrapped
  (`kernel/fs/wlog.c`) to stream every write and flush to QEMU's ISA debug
  console (`-debugcon`). `tools/crashcheck.py` replays any prefix of the log
  onto a blank image and runs `pfs_fsck` plus a per-file check. Verifying
  NVMe FLUSH/FUA depended on 0.8's NVMe driver and was marked pending; it
  was done in the merge (D-0.9-17).
* **Why:** replaying recorded writes models power loss at any instant without
  real power loss, and reuses PFS's own shadow-paging commit order.

## D-0.9-13: TLS via BearSSL

* **Choice:** BearSSL 0.6 (TLS 1.2) is ported into user space (pinned,
  hash-verified). The HTTPS client validates the certificate chain and
  hostname against a CA bundle (`/system/etc/cacert.pem`, Mozilla's roots as
  distributed by curl, pinned and updatable by replacing the file). `fetch`
  execs it for `https://` URLs.
* **Alternatives:** Mbed TLS (TLS 1.3). BearSSL is smaller, has no dynamic
  allocation and is a single static library, which suits Aurora's no-malloc-
  in-the-library preference and the static-PIE link.
* **Why:** the roadmap's first choice set (BearSSL or Mbed TLS); BearSSL's
  size and allocation model fit Aurora.

## D-0.9-14: TLS test certificates use DNS names; each case fails for one reason

* **Choice:** BearSSL checks the server name against DNS subjectAltNames only
  (no IP-address SANs). The local test certificates therefore name
  `aurora-tls.test` and the client dials the host with `https --connect
  10.0.2.2` while still checking that name. Each server differs from the valid
  one in one property and must be rejected for exactly that reason: expired
  -> `expired`, self-signed -> `not-trusted`, other name ->
  `bad-server-name`; the valid one is accepted. A public fetch
  (example.com) checks the same path against the shipped CA bundle.
* **History:** a first version used IP SANs; every local case (even the
  valid one) then failed with `bad-server-name`, so the expired/self-signed
  rejections did not test what they claimed. That was a test bug, found by
  reporting BearSSL's error by name instead of a raw number, and is fixed.
* **Why:** a negative TLS test is only evidence if it fails for the intended
  reason.

<!-- ============ merging 0.8 and 0.9 (version 0.9.0) ============ -->

## D-0.9-15: one HID report-descriptor parser, 0.8's

* **Choice:** 0.9d's stand-alone stub (`kernel/lib/usbhid.c`) is removed;
  the fuzz target `hid` runs 0.8's parser (`kernel/drivers/hid_parse.c`, the
  one `usb_hid.c` uses) and `hid_get` on every field it reports. The 0.9
  corpus moved with it.
* **Why:** both defined `hid_parse` (the merged kernel did not link), and a
  fuzz target is only evidence for the code the driver runs.

## D-0.9-16: USB descriptors parsed in one portable, fuzzed place

* **Choice:** the configuration-descriptor walks in `xhci.c`, `usb_hid.c`
  and `usb_msc.c`, plus string and hub descriptors, move into
  `kernel/drivers/usb_desc.c` (host test `usbdesc`, fuzz target `usbdesc`).
  A descriptor that runs past the buffer ends the walk; endpoints with number
  0, reserved address bits or a zero packet size are dropped (number 0 would
  have aliased the control endpoint's device-context slot); only alternate
  setting 0 is used (Aurora never sends SET_INTERFACE); the configuration
  buffer is cleared before each read so a short reply cannot reuse the
  previous device's bytes.
* **Why:** every parser of untrusted input needs a fuzz target from 0.9 on,
  and three copies of the same walk could not have one.

## D-0.9-17: crash consistency through the NVMe path

* **Choice:** the write log also wraps the 0.8 block-layer `/home`
  (`hw_attach_home`), and `tools/crashcheck.py --device nvme` boots with
  `/home` on an NVMe GPT partition. Besides replaying the log, it records
  QEMU's own NVMe trace events (`pci_nvme_write`, `pci_nvme_flush_ns`) and
  requires the device's sequence of writes and FLUSH commands to equal the
  write log's. Every cut point is checked under two power-loss models: the
  ordered prefix (0.9e) and a volatile write cache (everything before the
  last completed FLUSH survives; of the later writes a random subset
  survives, in random order). The NVMe driver never sets FUA; PFS orders its
  commit with FLUSH only (data + catalog, FLUSH, superblock, FLUSH).
* **Why:** the 0.9e claim covered virtio-blk only; the device-side trace
  shows that the driver issues FLUSH at every PFS barrier, and the cache
  model checks the claim against a disk that reorders unflushed writes,
  which the ordered-prefix model alone cannot.

## D-0.9-18: kernel addresses from the 0.8 debug paths stay on the serial port

* **Choice:** the next boot echoes a recovered panic report (`pstore| ...`,
  which holds RIPs, registers, CR3 and a backtrace) and the pstore region's
  physical address with `klog_serial`, so they reach the serial port only,
  not the console, this boot's pstore ring or the UDP log. The full report
  stays readable through `/dev/pstore`, which is root-only.
* **Why:** D-0.9's "no kernel pointers in user-visible logs" rule applies to
  0.8's new log consumers (pstore ring, netlog) as much as to the console.

## D-0.9-19: HPET/TSC beat mixed into the CSPRNG, uncredited

* **Choice:** `hpet_init` samples the TSC at 64 HPET counter changes and
  mixes them into the pool with a credit of 0 bits.
* **Why:** cheap extra input; under emulation both clocks derive from the
  host's clock, so no entropy estimate could be argued (D-0.9-8). RDSEED,
  boot jitter, interrupt timing and virtio-rng still do the seeding.

## D-0.9-20: task-stack page tables are created at boot

* **Choice:** `vmm_init` creates the page tables for every task-stack slot
  (`MAX_TASKS`, about 4 pages) instead of on first use.
* **Why:** `posix fork-1000` lost one page on the merged kernel at both CPU
  counts: a dead task waiting to be reaped made the next fork take a new
  slot, and crossing a 2 MiB boundary allocated a page table that was never
  freed. More kernel tasks after the 0.8 merge moved that boundary into the
  loop's range; the bound cost is fixed and small.

## D-0.9-21: HDA position survives stalls; the audio test separates QEMU's drops

* **Choice:** the HDA driver uses elapsed time to restore ring laps that
  LPIB alone cannot show (a CPU that did not look for longer than one lap),
  so a long stall becomes a counted underrun. The hardware test records
  QEMU's `hda_audio_overrun` trace and accepts, besides silence gaps backed
  by counted underruns, exactly one 2048-frame hole per overrun QEMU
  reported; every other frame must be bit-exact and in order.
* **Why:** on a loaded host both happened: the driver lost data after long
  stalls without noticing, and QEMU 11's hda-codec (timer mode only) drops
  its 8 KiB backend buffer when the audio backend falls behind. The second
  is outside Aurora; the test now proves the guest's part frame by frame
  instead of failing on, or ignoring, the emulator's.

## 1.1 Self-hosting

Decisions for release 1.1 (D-1.1-N).

## D-1.1-1: a Python-free build path that the host uses too

* **Choice:** `tools/selfhost/build.mk` (GNU make) builds the release image
  with the LLVM tools and `abt` (`tools/native/abt.c`, one C program for
  every non-compiler step). `tools/build.py` stays the host's build driver
  but calls `abt` for assets, the test tone, the initramfs and the FAT
  image. Lists both files hold (newlib configuration in
  `user/libc/newlib.cfg`, file lists, flags) are marked "same as";
  `tools/selfhost_test.py --host` fails when the two produce different bytes.
* **Alternatives:** Lua build scripts (Lua runs on Aurora, but has no
  directory listing, no zlib and no parallel jobs); generating a makefile
  from build.py (a second, hidden source of truth); making build.py drive
  make on the host (Windows make needs a POSIX shell, and the other 1.x
  branches change build.py).
* **Why:** one implementation of the packing steps means the host and Aurora
  images cannot drift in those; the compile orchestration is checked by
  comparing outputs, file by file.

## D-1.1-2: the host compiler is built from the pinned LLVM source

* **Choice:** `tools/toolchain.py host-llvm` builds clang/lld 23.1.5 from the
  hash-verified llvm-project tarball with `LLVM_WINDOWS_PREFER_FORWARD_SLASH`
  and the upstream repository/revision, into `build/host-llvm`, which
  `aurora_env` now prefers. Every compile also maps clang's resource
  directory to `/clang-resource`, and build.py passes forward-slash paths.
* **Why:** the release binary of LLVM for Windows joins paths with `\`, so the
  kernel's DWARF recorded `./kernel\arch/x86_64` where Aurora's clang records
  `./kernel/arch/x86_64`, and the installed resource directory
  (`C:\Program Files\LLVM\lib\clang\23\include`) appeared in kernel.elf. The
  version string is unchanged (`392dfff9…`), and every user program built
  by it was byte-identical to the release binary's output (checked: the
  initramfs was identical).

## D-1.1-3: the Aurora toolchain is cross-built, static, unpatched

* **Choice:** clang, ld.lld and llvm-ar 23.1.5 are cross-compiled on the host
  with CMake/Ninja (pinned, hash-verified release binaries on Windows)
  against the Aurora sysroot: newlib + libaurora, libc++/libc++abi
  (static, no exceptions, newlib locale support, `RUNTIMES_USE_LIBC=newlib`),
  compiler-rt builtins. A CMake platform module (`tools/toolchain/Platform/
  Aurora.cmake`) and toolchain file (`aurora.cmake`) describe Aurora. No
  LLVM source file is modified: everything LLVM needed was added to Aurora's
  libc (D-1.1-10).
* **Why:** a static PIE is what the loader already runs; keeping LLVM
  unpatched keeps the compiler on Aurora the same compiler as the host's.

## D-1.1-4: sorting by path components

* **Choice:** source lists are sorted by '/'-separated components compared as
  bytes, in build.py (`source_key`) and abt (`abt ls`).
* **Why:** link order decides the kernel's layout; Python's default Path
  ordering is case-insensitive on Windows and string order differs from
  component order ("a/b" vs "a-x").

## D-1.1-5: /work, a page-backed RAM file system

* **Choice:** a new backend (`kernel/fs/workfs.c`) mounted at `/work`: file
  data in physical pages owned by the file (holes read as zeros), no node
  limit, 32-bit sizes, '+' allowed in names (all file systems). Not
  persistent; trees move in and out with tar on a raw disk or with git.
* **Alternatives:** lifting PFS's limits (a new on-disk format: the 1.7
  branch's PFS format 3), a disk-backed build file system (block cache,
  allocator, crash semantics), growing the heap-backed RAM file system (the
  kernel heap is capped at 96 MiB).
* **Why:** the build needs ~700 MB of files for minutes, not durability; a
  page store is small, fast and independent of the PFS work.

## D-1.1-6: exec without a heap copy; shared read-only segments

* **Choice:** `vfs_map_file` gives the ELF loader the file in place
  (initramfs, RAM files) or as a read-only kernel view of its pages (/work:
  `vmm_map_pages`, a 64 GiB window). Read-only segments of /work programs
  whose file offset is page-congruent are mapped from the file's own pages
  (`mm_share_page`, reference counted; /work releases rather than frees
  pages). Image limits: 1 GiB (was 8 MiB copy / 16 MiB ELF). The region
  list grows on demand (8192, was 64 fixed). One argument string may use the
  whole 128 KiB argument space (was 4 KiB).
* **Why:** clang is 103 MB; copying it into the 96 MiB heap was impossible
  and copying 60 MB of text per compile would cost seconds under TCG.
  Writing to a running program's file changes its text (no ETXTBSY yet).

## D-1.1-7: GNU make without configure

* **Choice:** GNU make 4.4.1 with a hand-written `user/ports/make/config.h`:
  posix_spawn for jobs, no jobserver, no load/guile, one-second timestamps.
* **Why:** configure needs a POSIX shell and tools on the build host; the
  self-hosted build is one non-recursive makefile, so -jN within one make
  is enough.

## D-1.1-8: Aurora's own git client

* **Choice:** `user/bin/git.c` (about 1,800 lines, zlib 1.3.1): git's on-disk
  formats and smart HTTP v0 clone; loose objects only.
* **Alternatives:** porting git (needs perl/sh scripts for many commands and
  libcurl for HTTP), libgit2 (large, CMake).
* **Why:** the required operations fit a small client, and compatibility is
  testable: the host's real git fscks what Aurora writes (tools/vcs_test.py).

## D-1.1-9: the compiler self-rebuild runs the host's build commands on Aurora

* **Choice:** `tools/selfhost/llvm_rebuild.py` turns the host's Ninja build
  of the Aurora toolchain into a makefile with the same compile, archive
  and link commands; on Aurora the cross-built clang builds llvm-tblgen
  and all of `bin/clang` (`--sample 0`), and the result is compared with
  the clang that built it. TableGen and CMake-configured headers are
  shipped from the host; the rebuilt llvm-tblgen regenerates
  IntrinsicEnums.inc as a check. Archives are made under a short name and
  renamed (llvm-ar's temporary name would exceed 63 characters).
  `--resume` continues a stopped run from its exported disk. `--sample N`
  keeps the one-hour reduced check.
* **Why:** CMake does not run on Aurora and porting it is outside 1.1; the
  commands, not the generator, decide the bytes. Measured under TCG
  (`-smp 4`): 6 h 40 min for all of clang, inside the 12-hour budget, so
  the full rebuild was run instead of a reduced target.

## D-1.1-10: POSIX pieces in libaurora for the ports

* **Choice:** rlimits, statvfs, wait3/wait4, confstr, msync/madvise (accepted,
  no effect), getpw*_r, fchown (no-op for the current owner), dladdr (the
  program path from argv[0]), dlopen/dlsym (fail), BSD socket calls
  (ENOSYS: Aurora's network API is its own), SA_SIGINFO through a
  user-space trampoline (si_pid unknown: 0), `__cxa_thread_atexit`, newlib's
  x86 fenv with the default environment, `_POSIX_VERSION`.
* **Why:** what LLVM, libc++ and make reference; each is either the real
  behaviour or a documented, harmless subset.

## D-1.1-11: sh line continuations

* **Choice:** `sh` treats backslash-newline as a line continuation.
* **Why:** make passes long recipe lines continued with `\` to the shell
  (POSIX behaviour); Aurora's sh passed a literal newline.

## D-1.1-12: the test variant is reproducible too

* **Choice:** UBSan check metadata keeps only the last three path
  components (`-fsanitize-undefined-strip-path-components=-3`), and the six
  anonymous structs whose type names UBSan recorded are named
  (`dev8_node`, `hda_widget`, `pci_irq_slot`, `coverage_cache_entry`,
  `mmio_map`, `arp_entry`).
* **Why:** `repro_test.py` (1.0d) found the test variant differed between
  two checkouts: UBSan's source locations are not rewritten by
  `-ffile-prefix-map`, and an anonymous type is named after its file path
  (`struct (unnamed at C:/.../pci.c:270)`). The release variant was
  already identical.
* **Cost:** none at run time; UBSan reports show `kernel/dir/file.c`.

## D-1.1-13: a second kernel heap for large blocks

* **Choice:** `kmalloc` serves blocks of 32 KiB and more from a second heap
  (upper half of the heap region, its own limit, the same allocator core);
  `kfree` picks the heap by address; statistics are the sum of both.
* **Why:** the full clang rebuild on Aurora stopped after ~4.3 hours with
  every exec failing with ENOMEM. The allocator's free list is LIFO
  first-fit, so the 128 KiB argument buffers each exec frees were split by
  the next small long-lived allocation (a node for a file the build just
  wrote); the heap kept mapping new space with ~3 MiB in use until it
  reached its 96 MiB limit. Measured on Aurora (`free -w`) compiling
  clang's Sema library at `-j4`: mapped heap +2.2 MiB in ~150 compiles
  before, +0.6 MiB after (the growth of the live data).
* **Rejected:** only raising the limit (postpones the failure); a new
  allocator (larger change than the bug needs).
