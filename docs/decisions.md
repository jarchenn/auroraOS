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

## D-2.0a-1: a per-device DMA mapping API, drivers converted to it

* **Choice:** all device DMA goes through `drivers/dma.h`
  (`dma_alloc`/`dma_free`, `dma_map`/`dma_unmap`, per-device domains). Every
  kernel driver (NVMe, AHCI, xHCI + USB class drivers, e1000e, HDA,
  virtio-blk/net/rng) was converted; the old `dma_alloc(pages)` in
  `virtio.c` is gone. A driver now programs the device with the
  `dma_addr_t` the API returns, never a physical address.
* **Why:** 2.0a's acceptance needs every device confined to granted buffers,
  and 2.0c (user-space drivers) needs one allocation path that can be given
  to an unprivileged driver. One API, one code path with or without an
  IOMMU, keeps the drivers simple and the security property in one place.

## D-2.0a-2: Intel VT-d, legacy translation mode

* **Choice:** `drivers/vtd.c` uses legacy (non-scalable) remapping:
  root/context tables and second-level page tables, second-level translation
  only (context TT = 0). No scalable mode, PASID, SVM, nested translation or
  device-TLB (ATS). ATSR structures are noted and ignored. AMD-Vi is not
  implemented (QEMU's reference machine is Intel; an `amd-iommu` back end can
  be added behind the same `drivers/dma.h` later).
* **Why:** legacy mode is what the acceptance test needs and what QEMU 11.1's
  `intel-iommu` fully models under TCG; scalable mode and PASID belong with
  2.0c's user-space drivers if they are needed at all.

## D-2.0a-3: per-device domains, blocked by default

* **Choice:** every PCI requester gets its own domain (its own page table and
  VT-d domain ID), created and attached on first `dma_domain_of`. Translation
  is enabled with an empty root table before any driver runs, so a device
  with no context entry has all of its DMA blocked and faulted. There is no
  shared "all devices" domain and no identity pass-through for real devices.
* **Why:** the strongest isolation the hardware offers, and the model 2.0c
  needs (one domain per user-space driver). The cost is one set of page
  tables per device, which is small (a handful of pages each).

## D-2.0a-4: a guard page after every grant

* **Choice:** `dma_map` allocates the buffer's IOVA range followed by one
  unmapped guard page (`drivers/iova.c`). A device that runs past the end of
  a buffer hits the guard and faults instead of reaching the next buffer.
* **Why:** cheap defence in depth; the acceptance test's overrun case relies
  on it. IOVA space is ample (below 4 GiB), so a page per grant is free.

## D-2.0a-5: queued invalidation with a register-based fallback; caching mode

* **Choice:** queued invalidation when the unit has it (`ECAP.QI`), the
  register interface otherwise or under `iommu=noqi`. With caching mode
  (`CAP.CM`) a *map* is invalidated as well as an unmap. `dma_unmap`
  invalidates the IOTLB before it returns, so the pages are unreachable once
  it does.
* **Why:** QEMU's model sets caching mode (`caching-mode=on`), under which
  not-present entries may be cached, so maps must be invalidated too; real
  hardware without caching mode skips that. The register fallback keeps the
  driver working on a unit without a queue.

## D-2.0a-6: non-coherent remapping hardware (ECAP.C = 0) handled with clflush

* **Choice:** when the unit reports `ECAP.C = 0` (its page-table walks and
  queued-invalidation status writes do not snoop the CPU caches, as QEMU's
  model does), the driver `clflush`es every page-table entry and queue slot
  it writes and invalidates the wait-descriptor status line before each poll.
  On coherent hardware this is all skipped.
* **Why:** without it the queued-invalidation wait never completes (the
  device's status write is invisible to a cached read) — the first symptom
  found on QEMU, which hangs the boot. `clflush` is the portable fix and
  matches what the spec requires for `C = 0`.

## D-2.0a-7: interrupt remapping with source-id verification

* **Choice:** when the DMAR table reports interrupt remapping and queued
  invalidation is available, MSI/MSI-X and IOAPIC interrupts use
  remappable-format messages whose IRTE verifies the source id (SVT = 1), and
  compatibility-format interrupts are blocked once the IOAPIC's RTEs are
  converted. `iommu=nointremap` leaves it off (DMA remapping still on). On
  QEMU, `GSTS.CFIS` is not reliably reflected, so the compatibility-format
  enable/disable writes are best-effort (not gated on a status read).
* **Why:** completes the isolation — a device cannot raise another device's
  interrupt or an arbitrary vector — and the QEMU model supports it
  (`intremap=on`), so it is practical here rather than deferred.

## D-2.0a-8: no new syscalls; `/dev/iommu` is the interface

* **Choice:** 2.0a adds no system calls (the 300-319 range stays free for
  2.0b's capability handles). Introspection and the test hook are a root-only
  device node, `/dev/iommu`: read for state/domains/faults, write `poll` to
  drain faults, write `attack` (test build) to run the malicious driver.
* **Why:** the DMA API is kernel-internal in 2.0a; user-visible handles are
  2.0b's job. A device node needs no ABI change and fits the 0.8 `/dev/*`
  pattern.

## D-2.0a-9: IOMMU state across S3 is a merge task, not done here

* **Choice:** 2.0a does not save/restore IOMMU state across ACPI S3 (1.4
  power, which lands on the integration branch). Recorded as a merge task:
  on resume the root-table pointer, context tables and IRT must be
  re-established and translation (and interrupt remapping) re-enabled before
  any device resumes, or a resumed device would DMA unprotected.
* **Why:** 2.0a was built from v0.9.0, which has no S3; wiring the two
  together is an integration step. Flagged loudly so it is not forgotten.

## D-2.0a-10: transitional virtio devices use physical addressing with an identity domain

* **Choice:** virtio devices (vendor 0x1AF4) run their domain in
  "passthrough" mode: the DMA API hands them their buffers' **physical**
  addresses and identity-maps those physical pages in the device's VT-d
  domain (no IOVA allocation, no guard page). Detected by vendor id in
  `dma_domain_of`; `struct dma_domain.passthrough`.
* **Why:** Aurora's virtio driver is the legacy (transitional) interface,
  which negotiates features in a single 32-bit word and so cannot set
  `VIRTIO_F_ACCESS_PLATFORM` (bit 33). QEMU's transitional virtio device,
  without that feature, **bypasses the vIOMMU and accesses physical memory
  directly** — handing it an IOVA makes it read/write the wrong page
  (found as "virtio-rng: no answer" and "DHCP failed" under the IOMMU).
  Giving it the physical address makes it work on QEMU, and identity-mapping
  only the granted physical pages in its domain means a real,
  device-transparent IOMMU (which translates every requester's DMA
  regardless of the device's awareness) still confines it to those pages.
  The non-virtio devices (NVMe, AHCI, xHCI, HDA, e1000e) are translated
  normally and use real IOVAs with guard pages.
* **Limit (QEMU):** on QEMU a transitional virtio device is *not* actually
  confined, because QEMU bypasses the vIOMMU for it; the confinement is real
  only on hardware (or with a modern virtio device negotiating
  `ACCESS_PLATFORM`). Moving the virtio driver to the modern interface, so
  it negotiates `ACCESS_PLATFORM` and is translated like the other devices,
  is left to a later item.

## D-2.0d-1: the ring region is kernel-owned memory mapped into the process

* **Choice:** `SYS_AIO_SETUP` allocates the header page, SQE array and CQE
  array as one shared-memory object (`shm_create`, marked `nofork`) and maps
  it read/write into the caller. The kernel reads and writes the region only
  through its own mapping of those pages (`shm_kptr`, the direct map), with
  `__atomic` acquire/release loads and stores on the indexes; buffers named
  by SQEs are user memory and go through `copy_to_user`/`copy_from_user`.
* **Why:** the program can unmap or reprotect its view at any time without
  the kernel ever taking a fault on ring memory, and the SMAP rule (only
  `uaccess.S` touches user mappings) holds unchanged. The alternative, a
  program-supplied buffer read through `copy_from_user` on every index and
  entry, costs a page-table walk per access and would turn a racing
  `munmap` into an error path in the middle of a batch.

## D-2.0d-2: operations run in the owning process's threads, inside SYS_AIO_ENTER

* **Choice:** no kernel worker thread. An operation is tried once when its
  SQE is consumed, with `task->aio_nowait` making every blocking point return
  `AE_AGAIN`; if it would block it is parked and retried on later entries,
  after each submission batch, and whenever a waiting entry is woken (poll
  wait queue, nearest TIMEOUT deadline, 10 ms tick for network sockets).
* **Why:** every user-memory access must happen with the process's address
  space loaded and through the uaccess helpers, and every check must use the
  process's credentials; a kernel worker would need to borrow both. The BKL
  kernel is not preemptible, so a worker would not add parallelism either.
  The cost: progress needs some thread of the process inside
  `SYS_AIO_ENTER` (documented; `poll()` on the ring reports readiness but
  does not run parked operations).

## D-2.0d-3: bounded in-flight work, an ordered backlog, no dropped completions

* **Choice:** at most `cq_entries` operations per ring may be parked or
  waiting in the kernel backlog; admission is checked before an SQE is
  consumed (`-EBUSY` when nothing could be admitted). A CQE that finds the CQ
  full goes into an ordered backlog of `cq_entries` entries
  (`AURORA_AIO_RING_CQ_OVERFLOW`, `cq_overflow`) and is moved into the CQ on
  the next entry.
* **Why:** one operation yields one completion, so the admission bound makes
  the backlog unable to overflow: completions are never lost and never
  reordered, and kernel memory per ring is bounded (parked operations are one
  small allocation each, at most `cq_entries`).

## D-2.0d-4: rings are not inherited

* **Choice:** fork and spawn leave rings behind (the child's descriptor slot
  is empty and `mm_clone` skips `nofork` regions), descriptor passing refuses
  them (`EINVAL`), and exec closes them even without `FD_CLOEXEC`. The kernel
  also checks that the process entering a ring owns it.
* **Why:** a ring's operations run with its process's descriptor table,
  address space and credentials. A shared ring between parent and child
  would have to pick one of each per SQE, and a ring that survives exec
  would point at buffers of an image that no longer exists. Not inheriting is
  simple, matches what a capability handle (2.0b) can later make explicit
  ("transfer the handle"), and rules out ring/socket reference cycles.

## D-2.0d-5: entries name objects by descriptor; the ring is itself a descriptor

* **Choice:** `sqe.fd` is resolved through the process's descriptor table
  when the SQE is consumed and the file is referenced while the operation is
  parked (a later `close` does not cancel it). The ring is a `struct file` of
  kind `FK_AIO`; it is not a valid operation target.
* **Why:** integers, not pointers, so 2.0b can swap the lookup for a handle
  table (an SQE flag selecting "handle" is the planned extension point) and
  the ring can be named by a handle as any other file. Excluding rings as
  targets prevents reference cycles through parked operations.

## D-2.0d-6: CONNECT and FSYNC run synchronously inside the entry call

* **Choice:** these two operations complete inside `SYS_AIO_ENTER`, bounded
  by the connect timeout and the disk. Everything else that can wait parks.
* **Why:** the 0.4 TCP client's connect is a blocking state machine and the
  PFS sync is a blocking commit; neither has a non-blocking form, and making
  them asynchronous belongs to the network and storage work, not to the ring.

## D-2.0d-7: one implementation per descriptor operation, shared by syscalls and rings

* **Choice:** `core/sysio.h` (`sysio_read/write/pread/pwrite/fsync/poll/
  send/recv/accept/connect`) is the only code path for these operations;
  `SYS_READ`, `SYS_WRITE`, `SYS_FSYNC`, `SYS_SEND`, `SYS_RECV`, `SYS_ACCEPT`,
  `SYS_CONNECT` and `poll` call it, and so does every ring operation. As a
  consequence `SYS_SEND`/`SYS_RECV` now also accept local sockets (bytes
  only; the timeout does not apply), where they returned `ENOTSOCK`.
* **Why:** a permission or sandbox check (1.3) added for an operation lands
  in one function and covers both paths by construction.

## D-2.0d-8: signals interrupt waits, not operations

* **Choice:** a wait in `SYS_AIO_ENTER` ends on a deliverable signal; the call
  returns `-EINTR` only if it consumed no SQEs (otherwise the count), so an
  `SA_RESTART` restart never consumes SQEs twice. Parked operations stay
  parked.
* **Why:** same semantics as other blocking calls, and no lost submissions.

## D-2.0d-9: system calls 320-322, two new errno values

* **Choice:** `SYS_AIO_SETUP` (320), `SYS_AIO_ENTER` (321), `SYS_AIO_STATS`
  (322); 323-329 reserved. `ETIME` (62) and `ECANCELED` (140), newlib's
  values.
* **Why:** 2.0d's assigned range; three calls cover set-up, the hot path and
  introspection for tests. The reserved numbers leave room for 2.0b/2.0c
  registration calls.

## D-2.0d-10: limits

* **Choice:** SQ ≤ 1024 entries, CQ ≤ 4096 (power of two, ≥ the SQ; default
  2x), 8 rings per process, 64 in the system; a parked operation is one
  ~110-byte allocation.
* **Why:** bounded kernel memory for a feature any process may use; the
  per-process limit also covers the fuzzer creating rings at random.

## D-2.0d-11: the portable ring core is shared with the host tests

* **Choice:** layout, index handling, SQE snapshot and validation, CQ posting
  and the backlog live in `core/aio_ring.c` with an accessor for the region;
  the host suite `aio` runs it against the user library (compiled with a
  simulated `SYS_AIO_ENTER`) including a two-thread run of the protocol.
* **Why:** the parts that must be right under hostile input and SMP ordering
  are tested on the host with ASan/UBSan, independent of QEMU timing.

## D-2.0d-12: small file transfers use a stack buffer

* **Choice:** `read`/`write`/`pread`/`pwrite` on regular files copy through a
  512-byte stack buffer when the transfer fits, instead of a 4 KiB heap block.
* **Why:** found by the 2.0d benchmark: in the test build (heap debugging on)
  allocating and poisoning a 4 KiB block per 64-byte I/O cost ~58 µs, ten
  times the system call itself, hiding any per-call saving. It speeds up the
  plain system calls as much as the ring.

# 2.1: Bluetooth adapter and input devices

## D-2.1-1: the stack runs in user space; the USB transport is a kernel "raw interface" node until 2.0c

* **Choice:** transport, host stack and pairing all run in user space (one
  service, `btd`, plus the UI clients as agents). The kernel's only new
  Bluetooth code is generic: `kernel/drivers/usb_raw.c` claims a USB
  interface (Bluetooth HCI class E0/01/01, or a listed vendor:product) and
  exposes it as `/dev/usbraw<N>` (root only, one opener): records from the
  interrupt and bulk IN endpoints, bulk OUT writes, control transfers and a
  port reset by ioctl. No system call was added (none needed: read, write,
  ioctl, poll on a device node).
* **Why:** the plan puts the stack in user space on 2.0c's driver framework,
  which is not in this base (2.0b/c come later). The node is the smallest
  kernel surface that lets the user-space stack own the adapter; it uses the
  2.0a DMA API, holds endpoints instead of dropping data, and is what 2.0c
  replaces with a capability-scoped device handle (the record format can
  stay). The kernel-stopgap alternative (stack in the kernel) was rejected:
  a crash would take the system down, which is what 2.1 must avoid.

## D-2.1-2: Bluetooth input enters through /dev/inputinject into the USB HID queue

* **Choice:** btd writes ready-made `struct aurora_input_event` records to a
  root-only node; the kernel validates them (type, key code range, flags)
  and queues them exactly like USB HID records; reading the node returns
  the keyboard LED bits when the display server changes them.
* **Why:** "the same input path" as USB HID: the display server (the single
  owner of `/dev/input`) needs no change and cannot tell the keyboards
  apart; the reports themselves go through 0.8e's parser in btd.
* **Crash rule:** the kernel tracks which keys and buttons injectors hold
  down; when the last writer closes the node (btd killed mid-keystroke) it
  releases them. Without it the first `kill-btd-recover` run left Enter
  auto-repeating in the Terminal.

## D-2.1-3: adapters: MediaTek MT7921 (RZ608) with firmware, and one firmware-free class

* **Choice:** exactly two families: the MT7921 family via 0e8d:0608 (chip id
  0x7961; firmware `BT_RAM_CODE_MT7961_1_2_hdr.bin` or the `1a` variant by
  the chip's flavor bit, from linux-firmware commit a2dcb924f089 / tag
  20261019, SHA-256 pinned, shipped in `/system/firmware`), and any adapter
  presenting a standard HCI interface with no vendor setup (CSR8510 A10
  class, 0a12:0001). Every further chipset is a separate decision.
* **Why:** the plan's choice. The MediaTek protocol follows Linux's btmtk
  (read for interoperability; the code is original): register reads, a
  subsystem reset, WMT section query + 250-byte blocks (first block flag 1,
  middle 2, last 3; sections with no payload skipped), function on.

## D-2.1-4: restart-safety: init supervises btd

* **Choice:** init's service table now holds the display server and btd;
  each is restarted when it exits (at most 5 times a minute). A new btd
  resets the controller; bonded devices reconnect.
* **Why:** the acceptance test kills the host-stack service mid-session.
  2.0c's supervisor replaces init's table; nothing in btd assumes init.

## D-2.1-5: bond keys: a root-only system store for input devices; per-user stores as an interface

* **Choice:** `/home/.system/bluetooth/bonds`, directories 0700, file 0600,
  root, atomically rewritten. Input devices are always bonded there so
  they work at the login screen. `bondstore.h` defines `BT_STORE_USER`
  (`<home>/.bluetooth/bonds`) with `bt_store_user_home()` as the 1.3
  merge point (returns NULL today, so no per-user store exists yet).
* **Why:** the plan's likely answer ("the login screen needs the
  keyboard"); 1.3 accounts are not in this base. Keys are overwritten when
  a bond is forgotten.

## D-2.1-6: LE legacy pairing is implemented as a fallback

* **Choice:** Secure Connections is always requested; when the device does
  not support it the stack uses LE legacy pairing (Just Works or passkey,
  STK via c1/s1, then the device's distributed LTK/EDIV/Rand and IRK). The
  bond records which was used and `bt status`/the log say so.
* **Why:** the plan allows legacy pairing "only if a target device requires
  it". The M720 Triathlon is a 2016 Bluetooth 4.x design and may not offer
  Secure Connections (not verifiable without the device), and refusing
  pairing would leave it unusable. Legacy pairing is weaker (passive
  eavesdropping of Just Works/passkey); this is recorded and visible.

## D-2.1-7: IO capabilities and MITM

* **Choice:** LE: KeyboardDisplay, MITM + bonding + SC requested; a keyboard
  (KeyboardOnly) gets Passkey Entry with our displayed passkey; mice get
  Just Works. BR/EDR: DisplayYesNo, MITM general bonding; unauthenticated
  link keys are not stored. Keys under 16 bytes are refused.
* **Why:** keyboards are the devices an attacker most wants to impersonate,
  and they can type a passkey.

## D-2.1-8: the host is always central; reconnection by background scanning

* **Choice:** no advertising, no peripheral role. While a bonded LE device
  is not connected, a passive scan runs and the host connects when it
  advertises (resolving private addresses with stored IRKs); classic HID
  devices reconnect themselves (page scan on while a classic bond exists).
* **Why:** the simplest model that covers HID devices; the filter accept
  list and controller-side address resolution are not needed for one or
  two devices and differ between controllers.

## D-2.1-9: the CI controller is our own simulator over usb-redir, not Bumble

* **Choice:** `tools/btsim.py` implements the usbredir protocol (QEMU's
  `-device usb-redir` + `-chardev socket`), an HCI controller with CSR8510
  and MT7921 personalities, and scripted devices; its pairing crypto is an
  independent pure-Python implementation checked against the spec samples.
* **Why:** QEMU 11.1 on Windows has `usb-redir` (it needs the 64-bit-ids,
  32-bit-bulk-length and ep-info-max-packet-size capabilities on xHCI, which
  the simulator offers). Google's Bumble was evaluated: it would bring a
  pip dependency tree to pin (cryptography and others) and its controller
  emulation does not model the MediaTek firmware download or check host
  flow control; a second, independent SMP/crypto implementation is also
  what makes a passing pairing meaningful. Stdlib only, nothing downloaded,
  the host's real Bluetooth adapter is never touched.

## D-2.1-10: hid_parse.c accepts report IDs up to 255

* **Choice:** per-ID bit offsets are kept for all 255 IDs (16-bit) instead
  of 16; reports larger than 65535 bits are refused.
* **Why:** Logitech descriptors carry HID++ reports with IDs 0x10/0x11 next
  to the keyboard and mouse reports; the 0.8e limit refused the whole
  descriptor. The USB HID driver benefits as well; the `hid` host suite and
  fuzz target still pass.

## D-2.2-1: one sound output at a time; a headset takes over and the speakers come back

* **Choice:** the mixer owns routing. While a Bluetooth headset's A2DP
  stream is open, all mixed audio goes to it; when the stream or the link
  goes away, the mixer falls back to `/dev/audio` (HDA, "the speakers"),
  or to a null output (consumed at the real-time rate) on a machine
  without one. Switching happens at the next 1024-frame period, in both
  directions, with no user action. One A2DP stream at a time: the first
  headset whose stream opens is the output.
* **Why:** the roadmap asks for automatic switching; one output keeps the
  mixer's bit-exact path (one client at 100 % = the input) and needs no
  per-output volume model. A second headset would need a choice the UI
  does not offer yet. The mixer now always runs (it used to start only
  with `/dev/audio`), since a headset can be the only output.

## D-2.2-2: the mixer feeds btd over its own socket, as an "output sink"; btd stays the controller's only owner

* **Choice:** btd connects to the mixer's local socket `system.audio` and
  announces itself as the output (`'O'`, `user/bin/audioproto.h`). The
  mixer sends mixed PCM (`'p'`, at most 1024 frames = 21.3 ms a message)
  and keeps at most 8192 frames (170.7 ms) unacknowledged; btd
  acknowledges with a cumulative frame count (`'a'`), so a lost or late
  acknowledgement cannot stall the window. Volume (`'m'`/`'v'`), absolute
  volume support (`'F'`), buttons (`'K'`) and "gone" (`'X'` or closing)
  use the same connection. No shared memory, no new system call.
* **Buffering and latency:** mixer to btd at most 170.7 ms; btd starts a
  stream after 100 ms are buffered (or after 60 ms without new audio, for
  short sounds), then sends every SBC frame (128 samples, 2.67 ms) at most
  20 ms before it is due, 7 frames (18.7 ms) per media packet with an
  895-byte MTU; the controller's buffers and the headset's own jitter
  buffer (its AVDTP delay report, shown by `bt audio` when sent) come on
  top. Worst case from a player's write to the radio: about 290 ms plus
  the headset.
* **Why:** btd must stay the single user-space owner of `/dev/usbraw0`
  (2.1); the mixer already speaks message sockets to its clients, and
  local sockets keep message boundaries, so the sink is "just another
  client" with a few extra messages. A shared-memory ring would save one
  copy per 4 KiB message, which is not where the time goes (SBC encoding
  is).

## D-2.2-3: our own SBC encoder in exactly defined fixed point, mirrored by a Python reference

* **Choice:** `user/bt/sbc.c` implements the A2DP 1.3 appendix B encoder:
  the specification's 80-tap analysis window and cosine matrix rounded to
  Q30, 64-bit products, subband samples in Q8, floor-rounded shifts,
  scale factors, the joint-stereo decision per subband, the normative bit
  allocation, quantization and the CRC-8. `tools/sbc_ref.py` is an
  independent Python implementation of the same definition plus a
  decoder written from the specification (double-precision synthesis
  with the specification's window). No third-party codec code.
* **Bit-exact criterion (CI):** for every stream the simulated sink
  receives, its SBC frames are byte-identical to
  `sbc_ref.Encoder(source PCM, zero-padded to the frames received)`, and
  the PCM the reference decoder produces from them equals, sample for
  sample, the PCM it produces from the reference frames; in addition the
  decoded audio must be within 30 dB SNR of the source (measured 64 dB),
  so a wrong but self-consistent encoder fails. The window values were
  checked by perfect reconstruction: analysis + synthesis with them
  reproduces random input at 66 dB SNR and gain 1.000 after 73 samples.
* **Why:** the specification leaves encoder arithmetic open, so
  "bit-exact" needs a fixed definition; integer arithmetic makes the C and
  Python results identical on every machine (no libm differences).

## D-2.2-4: SBC only, 48 kHz only, joint stereo, bitpool up to 53

* **Choice:** we offer and choose SBC, 48 kHz, joint stereo (stereo if the
  sink lacks it), 16 blocks, 8 subbands, loudness allocation, bitpool
  min(sink maximum, 53): 119-byte frames, 357 kbit/s. No AAC. A sink that
  cannot take 48 kHz is refused, since there is no resampler (D-0.8-7);
  mono-only and dual-channel-only sinks are refused.
* **Why:** A2DP makes SBC, 48 kHz, joint stereo and 8 subbands mandatory
  for sinks, and both target devices (Soundcore Motion+, Pros3) support
  SBC, so AAC (and its patent and code-size questions) is not needed.
  53 is the A2DP "high quality" bitpool for 48 kHz joint stereo.

## D-2.2-5: volume: AVRCP absolute volume when the device has it, otherwise the mixer scales

* **Choice:** one system volume (the mixer's master, 0-100). With a sink
  that accepts RegisterNotification(EVENT_VOLUME_CHANGED) (AVRCP 1.4+,
  category 2), the PCM is not scaled: system changes are sent as
  SetAbsoluteVolume (v*127/100 rounded), and the device's own volume
  changes (CHANGED notifications, re-registered each time) become the
  system volume (v*100/127 rounded; the round trip from 0-100 is exact).
  Without absolute volume the mixer scales the PCM. Volume up/down/mute
  buttons sent as PASS THROUGH change the system volume by 5 (and are sent
  on to the device when it does absolute volume). Only one
  SetAbsoluteVolume is outstanding; the latest value is sent after it.
* **Why:** the device's knob and Aurora's volume must be the same number,
  and scaling twice (in the mixer and in the headset) wastes resolution;
  with absolute volume the stream also stays bit-exact at any volume.

## D-2.2-6: bonded headsets are reconnected by paging them

* **Choice:** btd pages (Create Connection) a bonded audio device shortly
  after the adapter comes up and after its link is lost for any reason
  other than our own disconnect: every 5 s for a minute, then every 30 s,
  one page at a time, not while pairing or scanning. `bt disconnect` (or
  Forget) stops this until `bt connect` or the next boot. A headset that
  connects to us is accepted (bonded only) and authenticated by us; if it
  does not set up AVDTP itself within 1.5 s, we do (both AVDTP roles are
  implemented).
* **Why:** headsets mostly expect the source to reconnect (unlike HID
  devices, which page the host, D-2.1-8); a link drop when walking out of
  range must come back without the user.

## D-2.2-7: headphones pair with Just Works; keyboards still need MITM protection

* **Choice:** for audio devices (class of device audio/video) our IO
  capability reply asks for general bonding without MITM, and an
  unauthenticated link key (types 0x04, 0x07) is stored, marked `auth=0`.
  Keyboards keep the 2.1 rule (MITM required, unauthenticated keys
  refused). Audio bonds go into the system store like input devices
  until 1.3 adds per-user stores (`bt_store_scope_for`).
* **Why:** headphones have no display and no keyboard, so Secure Simple
  Pairing can only be Just Works; refusing it would refuse every headset.
  What an attacker in radio range gains is audio output, not keystrokes.

## D-2.2-8: headset buttons go to the mixer, not to /dev/input

* **Choice:** AVRCP PASS THROUGH presses become mixer messages (`'K'`):
  play/pause/stop pause and resume the mixer, next/previous are forwarded
  to players (`'k'`; `play` skips to the next file or restarts the current
  one), volume keys change the system volume. They are not injected
  through `/dev/inputinject`.
* **Why:** a headset is not a keyboard: injecting its buttons as key
  events would make the 1.6 on-screen keyboard believe a keyboard is
  present ("keyboard seen") and would hand media keys to whichever window
  has the focus. Bluetooth keyboards still inject through
  `/dev/inputinject` exactly as in 2.1.

## D-2.2-9: the stream is paced by the clock, keeps time with silence, and suspends when idle

* **Choice:** btd encodes and sends each SBC frame when the hardware clock
  (D-2.2-11) says it is due (20 ms lead), polling every 5 ms while streaming. If the
  mixer has no audio, silence keeps the stream's clock for 3 s, then the
  stream is suspended (AVDTP SUSPEND) and the next audio starts it again
  with a fresh encoder state. If btd was not scheduled for more than
  500 ms it continues from "now" instead of bursting the backlog (counted
  as `late`). Packets that do not fit the ACL queue are dropped and
  counted, never queued without bound.
* **Why:** sinks play at their own rate from a jitter buffer; a source that
  bursts or drifts overflows or starves it. Suspending idle streams is
  what phones do and lets the headset save power.

## D-2.2-10: Bluetooth audio input is deferred

* **Choice:** no HFP/HSP, no SCO/eSCO links, no microphone path; the A2DP
  sink role (Aurora receiving audio) is not implemented either.
* **Why:** the roadmap defers audio input; the mixer has no capture side
  yet (0.8 plays only).

## D-2.2-11: a hardware clock for user space (clock id 5, no new system call)

* **Choice:** `clock_gettime(CLOCK_MONOTONIC_RAW)` (Aurora clock id 5,
  `AURORA_CLOCK_MONOTONIC_RAW`, newlib's value) returns `time_ns_fine()`:
  the HPET main counter, or the TSC when it is invariant, in nanoseconds;
  without an HPET it equals CLOCK_MONOTONIC. btd paces the A2DP stream by
  it, and the mixer's null output too. CLOCK_MONOTONIC itself is unchanged
  (PIT ticks, D-0.8-9). This extends the existing `SYS_CLOCK_GETTIME`; no
  system call number is used (360-379 stay free).
* **Why:** found by `make btaudio`: CLOCK_MONOTONIC counts PIT interrupts,
  and in QEMU (TCG) on the loaded test host it ran 3-4 times slower than
  real time (the menu bar's uptime showed 36 s after 145 s); a stream paced
  by it delivered 4 s of audio in 13 s, starving the sink. With the HPET
  clock the same test delivers 4.05 s of audio in 4.03 s. Real headsets
  play at their own crystal's rate, so the source must follow real time.
  Making CLOCK_MONOTONIC itself use the HPET would change every program's
  timing at once; that belongs to a timekeeping change of its own (merge
  note in HANDOFF.md).
