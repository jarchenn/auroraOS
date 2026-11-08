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

## D-1.0-1: what "reproducible" means and how it is shown (1.0d)

* **Choice:** `tools/repro_test.py` exports the tree (`git archive HEAD`,
  or the tracked + untracked files with `--worktree`) into two new
  directories whose paths differ in name and length, downloads the pinned
  dependencies separately in each (a dependency whose download fails three
  times is copied from the verified `third_party/` and the result says so),
  builds release + test (and, with `--release`, the release artifacts) one
  after the other with different `TZ` and temporary directories, and
  compares **every** file under both `build/` directories. Compiler
  dependency files, flag stamps and linker response files contain the
  build directory by design; they are compared with the directory
  replaced by a placeholder and listed separately. Anything else that
  differs fails the test.
* **Why:** comparing every intermediate object, not just the images, finds
  a leak where it starts. Both builds run on one host with one toolchain:
  the test shows independence from the checkout location, time zone and
  time, not from the host (D-1.0-4).

## D-1.0-2: removing the build directory from outputs (1.0d)

* **Choice:** every compile gets `-ffile-prefix-map=ROOT=.` (in both
  slash forms on Windows) and `-fdebug-compilation-dir=.`, and source files
  are passed with forward slashes. Build stamps hash paths relative to the
  root (`aurora_env.portable`).
* **Why:** the first repro run differed in 1145 files: debug info and
  `__FILE__` held the absolute path (the release kernel keeps `-g`). After
  the prefix map only the assembly files still differed: clang writes a
  `.S` file's name into its line markers with doubled backslashes, which
  the prefix map does not match; forward slashes avoid the escaping. Kernel
  build IDs were already off (`--build-id=none`), `llvm-ar` writes
  deterministic archives by default, the initramfs is packed in sorted
  order with a fixed zlib level, and the FAT image already had fixed
  timestamps, volume serial and disk signature.

## D-1.0-3: the pinned toolchain (1.0d)

* **Choice:** `tools/aurora_env.py` pins LLVM 23.1.5 (clang, ld.lld,
  llvm-ar), Python 3.12.10 and zlib 1.3.1 (Python's `zlib.compress` packs
  the initramfs). Tool lookup takes `AURORA_CC`/`AURORA_LD` if set, else
  the first copy of the pinned version on `PATH` or in the standard
  install folders, else the first copy found. The compiler's path and
  version are part of the kernel and sysroot build stamps, so switching
  compilers rebuilds. `tools/build.py release` refuses other versions
  (`AURORA_ALLOW_TOOLCHAIN_MISMATCH=1` overrides). Limine, newlib, Lua,
  fonts, stb_truetype and OVMF stay pinned by digest in `fetch_deps.py`.
* **Why:** on the development host llvm-mingw's clang 23.1.4 comes first
  on `PATH` in the shells used for 1.0d, so a build from such a shell
  used 23.1.4, not the 23.1.5 recorded in HANDOFF.md; which of the two
  built 0.1-0.8 was not recorded. Builds now use 23.1.5 on this host, and
  every suite was re-run on that build (STATUS.md). The host C
  compiler (Limine's installer utility and the host unit tests) is not
  pinned: its output is not in an image.

## D-1.0-4: container toolchain written, not run (1.0d)

* **Choice:** `Dockerfile` pins `python:3.12.10-slim-bookworm` by digest,
  Debian packages through a dated `snapshot.debian.org` mirror, the LLVM
  23.1.5 Linux tarball by SHA-256, and zlib 1.3.1 built from source (by
  SHA-256) and loaded in place of Debian's 1.2.13. A last step fails the
  image build if any pinned version differs.
* **Why:** the roadmap asks for a pinned toolchain in a container. This
  host has neither Docker nor Podman (no `docker`, `podman` or `nerdctl`
  on `PATH`, no Docker or Podman install folders), so the file is marked
  "not verified here" and the host versions above are the pin in
  practice. The LLVM digest is the one GitHub publishes for the asset; the
  2 GB archive was not downloaded.

## D-1.0-5: SOURCE_DATE_EPOCH and the build ID (1.0d)

* **Choice:** `SOURCE_DATE_EPOCH` sets the FAT directory timestamps (UTC);
  without it the 0.1 constant (2026-01-01 00:00) stays. `AURORA_BUILD_ID`
  replaces the `git rev-parse --short HEAD` build ID. `make release` and
  `repro_test.py` set both from the commit (its committer time and short
  hash, `-dirty` for uncommitted tracked changes). The source tarball uses
  the same time for every member, uid/gid 0, sorted names and a gzip header
  without name or time.
* **Why:** an exported tree has no `.git`, and the release must not depend
  on the time it was built. Plain `make` keeps its old output, so nothing
  else (goldens, image checks) changes.

## D-1.0-6: release artifacts (1.0d)

* **Choice:** `build/release-artifacts/aurora-<version>/`:
  `-qemu.img` (the release image), `-usb.img` (the same kernel and
  initramfs, with a live-USB branding line and a 3 s menu timeout),
  `-kernel.elf` (with debug info), `-src.tar.gz`, `RELEASE-NOTES.md`,
  `SHA256SUMS`, `SHA256SUMS.sig`. There is no ISO: nothing in the project
  builds one, and the raw image boots from a USB stick or a QEMU disk.
* **Why:** the 0.8 installer is a program in the live system, so the USB
  installer image is the live system; a separate name and branding say
  what it is for. `tools/release_test.py` boots both images (the USB one
  from QEMU's `usb-storage`, no other disk). `make dist` keeps its 0.1
  zip, which records file modification times and is therefore **not**
  reproducible; the release artifacts replace it for releases.

## D-1.0-7: signing with OpenSSH signatures (1.0d)

* **Choice:** `ssh-keygen -Y sign` with an Ed25519 key, namespace
  `aurora-release`, identity `release@aurora-os`. `tools/release.py
  keygen` creates the key outside the repository (default
  `~/.aurora/release-signing-key`, no passphrase) and writes only
  `release/aurora-release-signing.pub` and `release/allowed_signers`;
  `.gitignore` excludes `*signing-key`, `*.key`, `*.pem`; `release.py`
  refuses a key inside the tree; `release_test.py` scans every tracked
  file for a private key and checks that a modified `SHA256SUMS` is
  rejected.
* **Why:** OpenSSH ships with Windows 10/11 and every Linux distribution;
  GnuPG, minisign and signify are not installed on this host. No
  passphrase so that `make release` runs unattended; the private key file
  is the secret (docs/release.md: protect, back up, rotate).

## D-1.0-8: release notes from files in the tree (1.0d)

* **Choice:** `tools/release_notes.py` builds the notes from the
  `CHANGELOG.md` section of the version, `KNOWN-ISSUES.md`, the checksums
  and the toolchain table; nothing depends on the build time.
* **Why:** the notes are an artifact under `SHA256SUMS`, so they must be
  reproducible too.

## D-1.0-9: performance baseline method (1.0g)

* **Choice:** `tools/perf_test.py` measures the release build (no lock
  validator) under TCG at `-smp 1`, 256 MiB, pinned OVMF. Boot time is host
  wall time from starting QEMU to `AURORA_DESKTOP_READY` on the serial log
  (polled every 10 ms) on the shipped image, menu timeout included. The
  other numbers come from `user/bin/bench`, run from an autorun script in
  an image with the same kernel and initramfs (D-0.8-10, here with the
  release variant): loops timed with `CLOCK_MONOTONIC` (1 ms resolution)
  for at least 1 s each; frame times in TSC ticks, converted with a TSC
  rate the guest measures against the same clock over 1 s. Five fresh
  boots per configuration; median, min, max and spread are reported.
* **Why:** a release build is what users run; the lock validator would
  dominate system-call and switch costs. Long loops make the coarse clock
  good to about 0.1 %. Medians over fresh boots damp the noise of a shared
  host. The numbers are emulator baselines for regression tracking in 1.x,
  not hardware performance.

## D-1.0-10: frame statistics in the display server (1.0g)

* **Choice:** the display server times every `compositor_frame()` with
  the TSC in all builds and reports on signals: SIGUSR1 prints the frames
  since the last report, SIGUSR2 damages the whole screen for 120 frames
  in a row and prints those (`AURORA_FRAMESTATS` on stdout, the serial
  console). `bench frames` / `bench framedump` send the signals; the
  handlers use `SA_RESTART`, so client reads never see `EINTR`.
* **Why:** frame time is a property of the compositor, so it is measured
  there; signals need no protocol change ahead of the 1.0b interface
  freeze. The cost is two `rdtsc` per frame.

<!-- 1.0e/1.0f decisions (D-1.0-50 and up; D-1.0-1 and up belong to the
     1.0d/1.0g work on another branch). -->

## D-1.0-50: upgrade in place on the ESP, two generations, menu as the commit point

* **Choice:** `install --yes DISK` upgrades when DISK has a GPT with an
  Aurora partition and an ESP whose `limine.conf` is an Aurora menu; it
  writes only the ESP. The system is kept as generations
  (`/boot/aurora/kernel-<gen>.elf`, `initramfs-<gen>.img`). An upgrade
  writes generation N+1 under names no entry uses, flushes and reads it
  back, then replaces `limine.conf` atomically (entry 1 = N+1, entry 2 =
  the old entry 1), replaces `BOOTX64.EFI` atomically, and deletes
  generations the new menu does not name. Each entry is described by an
  `# aurora-entry: gen= version= kernel= initramfs=` comment, so the next
  upgrade does not have to parse Limine syntax; a 0.8 menu (no such lines)
  is read as generation 0 with its fixed paths. A disk with an Aurora
  partition but no readable menu is refused; `--erase` forces a fresh
  install. The installer must run from another medium (the live image);
  the disk the system booted from is refused, as in 0.8.
* **Why:** the Aurora partition holds `/home`; never writing it is the
  simplest guarantee that an upgrade keeps every user file. Replacing the
  menu is one directory-sector write, so before it the old system boots
  and after it the new one does, with the old one as entry 2. Fixed
  names (`kernel.elf`) overwritten in place would leave a window with a
  half-written kernel. Two generations fit easily in 64 MiB (a test
  system is ~5.7 MiB).
* **Limits:** the generation that becomes "previous" is whatever entry 1
  was, even if the user had booted entry 2. The loader itself is shared by
  both entries. Real disks that reorder writes across a FLUSH are not
  covered by the tests (the same caveat as PFS).

## D-1.0-51: FAT32 atomic replace, write ordering, reclaim

* **Choice:** `fat32_replace_file` writes `<path>.new`, flushes the FAT
  and issues a device flush, switches the existing entry's cluster and size
  in one sector write, flushes, then drops the temporary entry and frees
  the old chain. A stale `.new` from an interrupted run is removed first,
  without freeing clusters it shares with the target. Every
  `fat32_write_file` now flushes the FAT (and the device) before writing
  the directory entry that names the new chain. `fat32_reclaim` frees
  allocated clusters that no entry reaches; the upgrade runs it first.
* **Why:** the host test that cuts power after every sector write of an
  upgrade (230 cut points) found that an entry could reach the disk while
  its FAT chain was still in the one-sector cache; a later allocation then
  handed the same clusters to another file and a cleanup freed them under
  it. With the ordering fixed, every cut point leaves complete files for
  every menu entry, and a re-run finishes without lost clusters.

## D-1.0-52: PFS format version

* **Choice:** the superblock's version field (offset 8, always 1 until
  0.8 although the catalog grew per-entry metadata in 0.6) is now the
  format version, `PFS_VERSION` = 2. Commits write 2. Mount accepts 1 and
  2; the VFS commits right after mounting a version-1 disk, so it carries
  version 2 from its first 1.0 boot (file extents are kept; only the
  catalog and superblock are rewritten). A superblock with a valid CRC and
  a higher version, in either slot, makes the mount fail with
  `PFS_E_VERSION` and nothing is written (falling back to the older slot
  would let the next commit overwrite the newer system's state).
* **Why:** the 1.0 freeze needs a version to freeze, and "on-disk
  upgrades migrate forward automatically" needs a rule for both
  directions. Version 2 has the same layout as 0.6-0.8 disks, so the
  migration is a plain commit.

## D-1.0-53: driving the boot menu in tests

* **Choice:** the rollback check sets the default entry: the harness
  rewrites `default_entry: 1` to `default_entry: 2` in the installed
  `limine.conf`, in place in the image file (same length, the byte located
  through an independent FAT32 reader). The keyboard path the user guide
  describes is checked too: QMP sends Down and Enter 1.2-1.5 s after OVMF
  logs `BdsDxe: starting` on the serial port (the menu waits 3 s).
* **Why:** the default override is deterministic and independent of host
  speed. Keys in a 3-second window depend on timing; before relying on
  them they were tried with delays of 0.3, 1.5 and 2.5 s (7 of 7 boots
  took the fallback), and they stay a second check, not the only one.
  Limine draws its menu on the framebuffer only, so the serial port gives
  no "menu is up" signal.

## D-1.0-54: version B for the upgrade test

* **Choice:** `tools/upgrade_test.py` builds this tree a second time into
  `build/upgrade-b` (`AURORA_BUILD_DIR`) with `AURORA_VERSION_TAG=+upgrade-b`
  appended to the version (kernel banner, `uname`, Settings). Version A is
  the normal `test` build (0.8.0).
* **Why:** two genuinely different builds without a second checkout, and
  without touching `build/test`, which the other suites use. The tag is the
  only difference, so the test shows the mechanism, not compatibility
  between real releases; that comes with the first real 1.0 candidates.

## D-1.0-55: generated system-call reference

* **Choice:** `docs/syscalls.md` is generated by `tools/gen_syscall_ref.py`
  from `enum aurora_syscall` (numbers and argument comments), the
  dispatcher's `case` labels and the libc wrappers; `build.py test` runs it
  with `--check` and fails when the file is stale or when the enum and the
  dispatcher disagree.
* **Why:** a hand-written reference drifts; 0.9 is still adding calls. The
  header comments become the documentation, so they are where a new call
  is described.

## D-1.0-56: the user guide is executed

* **Choice:** `tools/vm.py` is the virtual PC the guide tells users to
  start (UEFI, USB stick, NVMe, USB keyboard/mouse, network);
  `tools/guide_test.py` boots the same devices and follows the guide's
  steps with the same keys and commands. It uses the `test` build of the
  image, since the release image has no serial markers to observe.
* **Why:** "a fresh install succeeds using only the user guide" is a 1.0
  acceptance test; running the guide is the only way to know it is
  right. The real-machine half of that test still needs the reference
  machine.

## D-1.0-57: a live system may use an installed disk's /home

* **Choice:** unchanged from D-0.8-5: when the live image boots on a
  machine whose disk has an Aurora partition, `/home` is mounted from it.
  The installer never writes that partition, so an upgrade run from the
  live system cannot change user files; the upgrade tests check the
  partition is byte-identical afterwards.
* **Why:** documented rather than changed in 1.0e; whether a live system
  should mount an installed `/home` read-only, or not at all, belongs to
  the 1.0a triage.

<!-- 1.7 decisions (storage expansion, branch roadmap-1.7) -->

## D-1.7-1: removable media in the VFS

* **Choice:** FAT32 and exFAT read-write, ext2 read-only, behind one
  portable interface (`fs/mediafs.h`) and mounted by the VFS at
  `/media/<name>` (`fs/media.c`). A removable block device (USB mass
  storage) is probed when it registers: its MBR or GPT partitions, or the
  whole device when it has no table ("superfloppy"); the first file system
  found on each is mounted. The name is the volume label (characters that
  cannot appear in a path replaced by `_`), else the device name, with
  `-2`, `-3` ... on a clash. The directory tree (names, sizes, times) is
  read at mount time; file contents are read on open and released at the
  last close. Writes go to RAM and are written to the stick when the file
  is closed (or replaced whole); each write-back, mkdir, remove and rename
  is durable on return (data and FAT/bitmap, then the entry, then a device
  flush; FAT32 also rewrites FSInfo). Below `/media` and `/snapshots`, path
  components follow the FAT rules (spaces, UTF-8, anything but
  `/ \ : * ? " < > |` and control characters); elsewhere the 0.1 rules are
  unchanged. Names compare without regard to ASCII case on FAT and exFAT,
  so creating `A.txt` next to `a.txt` is `EEXIST`. Non-removable disks are
  never mounted automatically; root can mount one with `media mount DEV`.
* **Why:** the VFS keeps file data in nodes (0.1); loading whole files
  on open keeps every existing read path (`vfs_read`, `mmap` of files,
  `exec`) unchanged, and the tree at mount time keeps lookups and
  `readdir` unchanged. Write-through per operation makes a stick safe to
  pull between operations even without `eject`.
* **Limits:** a file larger than 16 MiB cannot be opened through the VFS
  (`EFBIG`); all mounts together cache at most 48 MiB of file contents;
  4096 entries per mount and names of at most 63 bytes (others are
  skipped and counted: `media` says "some entries not shown"); changes
  made to the stick by anything else while it is mounted are not seen;
  FAT12/FAT16 and NTFS are not supported; files are written whole (a
  one-byte append rewrites the file); a write cut by a pull can leave the
  stick with the old or no copy of that file and lost clusters (the
  stick's own consistency is not guaranteed, the OS disk's is: D-1.7-9).

## D-1.7-2: ext2 read-only, refuse what is not understood

* **Choice:** ext2 revisions 0 and 1, any block size from 1 to 64 KiB,
  direct/indirect/double/triple block maps, the `filetype` and `flex_bg`
  incompatible features. Any other incompatible feature (compression,
  "needs journal recovery", extents, 64-bit, meta_bg, inline data,
  encryption) makes the mount fail; read-only-compatible features are
  accepted. Regular files and directories are shown; symbolic links,
  devices, FIFOs and sockets are not.
* **Why:** "read-only for exchanging data" needs correct reading, not
  coverage of ext4; a volume that would be read wrongly is better not
  mounted. Writing ext2 would need bitmap, inode and group-descriptor
  updates for no roadmap requirement.

## D-1.7-3: quotas per uid, stored in PFS, enforced by the VFS

* **Choice:** a limit per uid (bytes, counted in whole 4 KiB blocks of
  file data on `/home`), stored in PFS's aux table (format 3, D-1.7-5) so
  it survives restarts. The VFS checks it in the PFS backend's write,
  truncate and replace: an operation that would take the owner past the
  limit fails with `EDQUOT` (newlib's 132) and changes nothing; shrinking
  is always allowed. Only uids with a limit are limited (root normally has
  none). `quota set UID BYTES` (root) and `quota [UID]`; system call
  `SYS_QUOTA` (202). For 1.3: account creation calls
  `vfs_quota_set(uid, bytes)`, the accounts UI reads `vfs_quota_get`; no
  user database is involved in the mechanism.
* **Why:** 1.3's accounts do not exist yet, but uids and file owners do
  (0.6). Enforcing at the VFS, where the in-memory sizes live, rejects a
  write before any data moves; PFS only has to remember the limits.
* **Limits:** a write call that would cross the limit fails as a whole (no
  short write); `chown` and `snapshot restore` (root) do not check limits;
  snapshots do not count against anyone's quota; usage is recomputed from
  the tree on each check (fine for PFS's 512 entries).

## D-1.7-4: snapshots by keeping old catalogs

* **Choice:** a snapshot keeps a committed catalog of `/home`. Creating
  one commits the live state, records that catalog (location, CRC,
  generation, time, name) in the aux table, and commits again. Blocks of
  snapshot catalogs and of every extent they name are added to what the
  allocator must not touch, so the live tree shares unchanged files with
  the snapshot and copy-on-write (dirty files always go to new blocks)
  does the rest. Deleting a snapshot drops the record; its blocks not used
  by the live tree or another snapshot are free from that commit on. A
  snapshot can be mounted read-only at `/snapshots/<name>` (contents
  read lazily, CRC-checked) and a file restored into `/home` with its mode
  and owner (`snapshot restore NAME PATH`; missing parent directories come
  back with default metadata). 32 snapshots, names `[A-Za-z0-9._-]{1,31}`.
  Changes need root (`SYS_SNAPSHOT`, 201).
* **Why:** PFS is shadow-paged already: a snapshot is a catalog that
  stays reachable, so it costs one catalog (plus the data that later
  changes), and a power cut during create or delete leaves either the old
  or the new table (host test `snapshot_power_loss`).
* **Limits:** no automatic snapshots, no snapshot of `/media`; a full
  disk with snapshots needs a snapshot deleted before space comes back;
  PFS's own limits apply (64 KiB per file, 512 entries).

## D-1.7-5: PFS format 3 and fsck, compatible with roadmap-0.9

* **Choice:** format version 3 (1.0e's mechanism, D-1.0-52): superblock
  offsets 52/56 (zero in format 2) name the aux table (quotas, snapshots;
  its own CRC). A format-2 disk mounts and the attach-time commit makes it
  format 3; a newer format is refused untouched. A damaged aux table makes
  that superblock's state unusable and mount falls back to the other slot,
  as for a damaged catalog. fsck keeps the interface of branch
  `roadmap-0.9` (`pfs_fsck`, `struct pfs_fsck_report`, one field
  `snapshots` added at the end) and its host checker
  `tools/crashcheck/pfscheck.c` byte-identical; it now also checks the aux
  table and every snapshot catalog, and accepts a block in several
  catalogs only as the same extent (start, size, CRC). 0.9's test
  `fsck_detects_damage` is included unchanged. 0.9's write-log harness
  (`fs/wlog.c`, `tools/crashcheck.py`) is not on `integration` and was
  not duplicated: the hot-pull test checks the OS disk with pfscheck after
  the run; after the merge it can also run under the write log.
* **Why:** snapshots and quotas need persistent state outside the catalog
  of the live tree; the version bump is what 1.0e's rule asks for.

## D-1.7-6: disk encryption: own AES-XTS and Argon2id, 0.9's RNG later

* **Choice:** XTS-AES-256 over 4 KiB blocks of the `/home` device, the raw
  block number as the tweak; the key is a random 64-byte master key,
  stored XOR-wrapped with 64 bytes of Argon2id output; 32 more bytes of
  that output key a BLAKE2b check value that tells a wrong passphrase
  (header layout in `fs/crypt.h`; two copies). Argon2id v1.3 with t=3,
  m=32 MiB, p=1 (about 0.8 s per derivation under TCG on the test host),
  BLAKE2b and AES are
  Aurora's own (`kernel/lib/aes.c`, `argon2.c`), checked against FIPS-197,
  IEEE 1619-2007 (vectors 1, 2), RFC 7693 and RFC 9106 vectors in
  `tests/host/test_crypt.c`.
* **Why:** `roadmap-0.9`'s crypto library has ChaCha20 and BLAKE2s (for
  its CSPRNG) and BearSSL in user space; neither AES nor Argon2 is usable
  from the kernel there. Its kernel CSPRNG (`core/random.c`) is: until it
  is merged, a new volume's salt and master key come from
  `key_material()` in `fs/crypt_boot.c`, which pools RDRAND (absent on the
  test CPU model), 4096 HPET/TSC jitter reads and keystroke timing into
  BLAKE2b; after the merge that function's body becomes
  `random_wait_seeded()` + `random_bytes()`. The table AES is not
  constant-time; the threat model is a lost or stolen disk, not an
  attacker timing the running machine. XOR wrapping is safe here because
  the KDF output is used once per header.
* **Limits:** no passphrase change, no recovery key, no TRIM, no
  integrity (XTS detects nothing; PFS's CRCs catch random damage, not a
  crafted one); swap does not exist, so key material lives only in kernel
  memory.

## D-1.7-7: the passphrase prompt is the kernel's, and opt-in

* **Choice:** when the `/home` device (virtio data disk or Aurora GPT
  partition) carries an `AURCRYPT` header, attaching `/home` waits until
  USB is up; then the kernel asks on the screen console and the serial
  line, reading PS/2 or USB keyboards directly (no echo but `*`). Three
  wrong passphrases leave `/home` in RAM and the disk unwritten. A new
  volume is made only with `crypt=new` on the kernel command line and only
  on a device that holds neither PFS nor a header (asked twice).
* **Why:** the passphrase is needed before init and the desktop, whose
  first act is reading `/home`; the display server is not running yet.
  Formatting only on request and only blank devices means no existing
  data can be lost to a typo in the command line.
* **Limits:** US keyboard layout only at the prompt; the installer does
  not offer encryption yet (boot the installed system once with
  `crypt=new` in `limine.conf` before `/home` is created).

## D-1.7-8: interop tests: one third-party implementation, two of our own

* **Choice:** "another OS" in `tools/storage2_test.py` is pyfatfs 1.1.0
  for FAT32 (third party, pinned and SHA-256-verified with its
  dependencies fs 2.4.16, appdirs, six, setuptools; test-only, never in an
  image) plus `tools/fatcheck.py`, a stricter checker written from the FAT
  specification. No exFAT or ext2 tool exists on the Windows build host
  (no mtools, mkfs/fsck.vfat, mkfs/fsck.exfat, mke2fs, genext2fs, debugfs,
  7-Zip, WSL distribution or Python package), so `tools/exfat_py.py` and
  `tools/mkext2.py` were written from the specifications. They share no
  code with the kernel and use different layouts (contiguous NoFatChain
  files and an uncompressed up-case table for exFAT; two groups and
  256-byte inodes for ext2), but they are Aurora's own: interoperability
  with Windows, macOS or Linux is **not shown** for exFAT and ext2.
* **Found:** pyfatfs writes non-ASCII long names with a wrong checksum and
  a mangled short name, truncates a label longer than 8 characters in the
  root entry, and leaves FSInfo's free count stale; Aurora now counts free
  clusters when mounting FAT32 instead of trusting FSInfo. The tests use
  ASCII names in files pyfatfs writes and check Aurora's UTF-8 names with
  fatcheck.

## D-1.7-9: hot-unplug

* **Choice:** a transfer to a USB device whose root port lost its
  connection ends at once (checked while spinning, since the USB task
  cannot run under the BKL); the class driver's `disconnect` runs from the
  USB task, the block device is marked gone (every request fails at once)
  and its mounts leave the namespace immediately. Handles still open on
  such a mount get `EIO` for anything not already in memory and the nodes
  are freed with the last close. A replugged stick reuses its driver slot
  and name (`usb0`) and is mounted again.
* **Why:** the OS disk is a different device with its own commit
  protocol: nothing that happens on the stick touches PFS state, so a pull
  can only cost the stick's last write. The hot-pull test pulls the stick
  in the middle of a write loop and runs fsck on the OS disk.
* **Limits:** only devices on root ports are watched (hub-port hot-plug
  was not done in 0.8 either); a write in flight on the stick is lost.

## D-1.7-10: safe eject

* **Choice:** `eject NAME`, `media eject NAME` and the Eject button in
  Files' new Devices list (`SYS_MEDIA`, 200): refused with `EBUSY` while
  a file on the stick is open; otherwise every dirty file is written back,
  the file system synced, the device sent SYNCHRONIZE CACHE and START STOP
  UNIT (eject), the mount removed; the device is not mounted again until
  it is replugged. Any user may eject (as on a desktop); mounting by hand
  is root's.

## D-1.7-11: MBR partition tables

* **Choice:** primary MBR entries are read when a disk has no GPT; a
  FAT/exFAT/NTFS boot sector, a protective MBR, bad status bytes,
  overlapping or out-of-range entries mean "no MBR table". Extended
  partitions are not followed. Partitions are named like GPT ones
  (`usb0p1`).
* **Why:** USB sticks are usually MBR-partitioned; boot code in a
  superfloppy's sector 0 must not be read as a table.

## D-1.7-12: system calls 200-202

* **Choice:** three multiplexed calls at the end of the table from 200:
  `SYS_MEDIA` (list, eject, mount), `SYS_SNAPSHOT` (create, delete, list,
  mount, unmount, restore), `SYS_QUOTA` (get, set), with structures in
  `aurora_abi.h` and wrappers in libc (`aurora_media_*`,
  `aurora_snapshot`, `aurora_quota_*`); `EDQUOT` joins the errno table.
  `docs/syscalls.md` is regenerated.

## D-1.7-13: parser fuzzing in the host tests

* **Choice:** `tests/host/test_media_fuzz.c` mutates valid FAT32, exFAT
  and ext2 seed volumes (80 % of mutations in the metadata: boot sectors,
  FATs, bitmaps, directories, inodes; the exFAT boot checksum is
  recomputed for half of them so the deeper structures are reached), then
  mounts each mutant, walks it, reads every file and (FAT32, exFAT) writes,
  renames and removes. It runs under ASan + UBSan in `make test` (1500
  mutants per file system, deterministic seeds); `FUZZ_ITERS` raises the
  count. Every loop over on-disk structures is bounded (directory size
  limits, chain guards, depth limits), so a mutant cannot hang it. The
  same entry point builds as a libFuzzer target with `-DMEDIA_LIBFUZZER`
  for `roadmap-0.9`'s `tools/fuzz_build.py` after the merge.

## D-1.3-1: the kernel is the authority for accounts and elevation

* **Choice:** the kernel reads the account file, checks passwords and
  changes credentials (`SYS_AUTH`: login, su, sudo). `su`, `sudo` and the
  login screen are ordinary programs that ask it; there are no
  set-user-ID binaries. The display server stays root (it owns the
  display and input devices) and starts the session's apps through
  `/system/bin/runas` (setgid, setuid, `HOME`, `USER`, chdir, exec).
* **Why:** Aurora has no set-user-ID mechanism, and adding one would put
  password checking, rate limiting and auditing into user programs that
  must then be trusted. In the kernel they cannot be bypassed: every
  attempt is counted and logged no matter which program makes it.
* **Cost:** a parser and Argon2 calls in the kernel (the parser is
  fuzzed, D-1.3-12; Argon2 is 1.7's code).

## D-1.3-2: the account file

* **Choice:** `/home/.aurora/accounts`, root 0600 in a root 0700
  directory, one `name:uid:gid:flags:home:hash` line per account (PHC
  string or `!`), read on every use (at most 16 KiB, 32 accounts) and
  replaced atomically (`vfs_write_file`) on change. Uids from 1000, a
  private group per user (gid = uid), homes `/home/<name>` with mode
  0700. Root (uid 0, home `/home`, admin) always exists and is locked
  until it gets a password. The parser refuses bad lines one by one
  (control characters, field count, non-canonical numbers and base64,
  bad names and home paths, cost limits, duplicates) and never reads
  past the buffer.
* **Why:** `/system` is read-only and rebuilt by upgrades, `/home` is the
  persistent (and, since 1.7, optionally encrypted) disk. One file keeps
  updates atomic; reading it each time keeps the kernel free of a cache
  that could disagree with the disk. Root's home stays `/home`, so root
  sessions (test builds) behave as before 1.3.
* **Limit:** without a data disk, accounts live in RAM until restart.

## D-1.3-3: Argon2id t=3, m=32 MiB, p=1, outside the big kernel lock

* **Choice:** 1.7's Argon2id (no second implementation) with the cost of
  the 1.7 disk key; 16-byte salts from 1.7's key-material pool
  (`crypt_random`), 32-byte tags; the derivation runs with the big
  kernel lock released (`bkl_release_all`/`bkl_reacquire`), on page-backed
  memory shared with 1.7 (`crypt_kdf_mem_alloc`); the account file is
  read again afterwards; tags compared in constant time; unknown and
  locked accounts cost one derivation against a hash that never matches.
* **Why:** 32 MiB is memory-hard enough for an offline attacker and fits
  the 256 MiB the smallest supported machine has; under QEMU TCG one
  check takes a few hundred milliseconds. Holding the BKL that long would
  stall every CPU and trip the lock validator's long-hold report.
* **Later:** salts from 0.9's `random_bytes()` after the merge (the same
  replacement as D-1.7-6).

## D-1.3-4: sudo for administrators, su with the target's password, rate limits

* **Choice:** `sudo` elevates with the caller's own password if the
  account has the `admin` flag; `su USER` takes USER's password (root
  needs none). Attempts are rate limited per key (the caller's uid; the
  account name for logins): after a failure, attempts are refused with
  `EAGAIN` for 1, 2, 4, 8, 16, then 32 s; success resets. Every attempt
  and every refusal is audited. No lockout.
* **Why:** the sudo model needs no shared root password; su keeps the
  traditional path for a system where root has one. A growing back-off
  makes guessing slow (one guess per 32 s per uid at most) without
  letting another user lock an administrator out, which a lockout would.

## D-1.3-5: the login screen and sessions

* **Choice:** the display server starts the `login` app as uid 65534 when
  no session runs (no dock, launches refused) and restarts it if it is
  closed. It sends name and password to the server (`C_LOGIN`), which
  calls `SYS_AUTH` login (root only) and starts Welcome as the user. The
  first-account form appears only while no account can log in, and the
  server refuses to create an account otherwise. Log Out kills the
  session user's processes (pids checked against the kernel's process
  list) and shows the login screen again. Test builds log in as root
  unless the kernel command line contains `login` (`AURORA_POLICY_AUTOLOGIN`
  is compiled only into test kernels); such logins are not written to
  the audit log.
* **Why:** the existing suites drive a root desktop and must keep doing
  so without weakening the release build (where the switch does not
  exist). Not logging the automatic login keeps test disks unchanged by
  a boot (the upgrade suite compares user files byte for byte).

## D-1.3-6: search permission on every directory of a path

* **Choice:** every path system call (and exec) checks x permission on
  each existing ancestor directory for non-root callers (`users_walk`,
  called from `get_path` and the ELF loader).
* **Why:** before 1.3 only the final node's mode was checked, so a 0700
  home would not have protected a 0644 file inside it. This is the POSIX
  rule, and the acceptance test "user A cannot read user B's home"
  depends on it.

## D-1.3-7: sandboxes are grants checked by path, for every uid

* **Choice:** a sandbox holds up to 8 directories (read and/or write),
  8 device paths and the flags net, display and ipc. A process applies it
  to itself (`SYS_SANDBOX`), normally the `sandbox` launcher just before
  `exec`; fork, spawn and exec inherit it; applying another one only
  narrows (each access bit, device and flag must be covered; otherwise
  `EPERM`). Checks compare normalised paths with the grants: read for
  open/stat/access/chdir/exec, write for writing, chmod, chown and
  truncate, and "strictly inside a writable grant" for creating,
  removing and renaming entries. Root is confined like anyone. The
  harmless devices (null, zero, random, urandom, the controlling tty)
  are always allowed; descriptors already held keep working.
* **Why:** paths are what users grant ("this folder"), and Aurora has no
  symbolic or hard links, so a normalised path inside a grant cannot
  reach outside it. Checking every uid makes a sandbox meaningful for
  services that run as root. Treating held descriptors as capabilities
  lets a launcher hand a program exactly the files it should use.
* **Limit:** no per-file grants; at most 8 directories; reading the
  directory above a grant is not possible (a program sees only its
  grants).

## D-1.3-8: what a sandbox can never do

* **Choice:** inside a sandbox, `SYS_AUTH` and account changes, power,
  media mount/eject, snapshot changes, quota changes and test operations
  fail with `EPERM`; `kill` reaches only processes of the same sandbox or
  of sandboxes created inside it; local sockets need `--display` (the
  display server only) or `--ipc` (anything else); TCP/UDP sockets, name
  resolution and ping need `--net`.
* **Why:** each of these would let a sandboxed program act outside its
  grants with the user's (or root's) authority.

## D-1.3-9: the audit log is written by the kernel, append-only for everyone

* **Choice:** `/home/.aurora/audit.log` (root 0600), one line per event
  (`<epoch> seq=<n> <event>`), each opened, written and closed so it is
  committed before the system call returns; rotated to `audit.log.1` at
  48 KiB (PFS files are limited to 64 KiB). User space can append only
  through `SYS_AUDIT` (tagged with uid and pid, 20 per minute per
  non-root uid); every write-open, truncate, create, remove, rename,
  chmod, chown and snapshot restore below `/home/.aurora` is refused for
  every caller, root included. Control characters in event text become
  `?`. Denials are logged at most 64 times per sandbox.
* **Why:** the roadmap asks for an append-only log of logins,
  elevations and denials that persists on /home's disk; making the
  kernel its only writer gives append-only semantics without a new file
  attribute in PFS. The caps keep a hostile program from rotating
  evidence out quickly.
* **Limit:** root can still destroy it by writing the raw disk or
  reinstalling; two generations (96 KiB) of history.

## D-1.3-10: system calls 260-263

* **Choice:** four multiplexed calls: `SYS_AUTH` (260), `SYS_ACCOUNT`
  (261), `SYS_SANDBOX` (262), `SYS_AUDIT` (263), structures in
  `aurora_abi.h`, wrappers in libc (`aurora_auth`, `aurora_account_*`,
  `aurora_sandbox_*`, `aurora_audit*`, `aurora_read_password`). Numbers
  264-279 stay free for 1.3 follow-ups. `docs/syscalls.md` is
  regenerated.

## D-1.3-11: the C library's user database comes from the kernel

* **Choice:** `getpwnam`, `getpwuid`, `getpwent`, `getgrgid`,
  `getgrnam` and `getlogin` use the public account list (`SYS_ACCOUNT`
  list, read once per process for the `getpw*` family); uids without an
  account fall back to 0.6's fixed table (root, and "user" for 1000).
* **Why:** `ls -l`, `id` and the shell show real names; the fallback
  keeps programs that use uid 1000 without an account (permtest, the
  quota test) working.

## D-1.3-12: how 1.3 is tested

* **Choice:** host suite `users` (parser, PHC and base64, Argon2id
  verification, sandbox grant logic, audit rotation over the RAM file
  system, 20,000 mutants each of the account file and hash strings per
  run under ASan + UBSan); guest suite `tools/users_test.py`: the login
  screen driven with the PS/2 keyboard and mouse, and three boot-script
  scenarios (home isolation, sandbox, elevation) whose tools read
  passwords from standard input (`-S`); the data disk is read on the
  host with the independent PFS reader of `tools/upgrade_test.py` to show
  that the audit log and accounts are stored.
* **Found by the fuzzer:** an embedded NUL in a name field ("r\0ot"
  read as "r"); lines with control characters are now refused.

## D-1.3-13: ftruncate needs a descriptor open for writing

* **Choice:** `ftruncate` on a descriptor opened read-only fails with
  `EBADF`, and on the audit log or account file with `EPERM`.
* **Why:** before 1.3 any descriptor could truncate its file, so a user
  could truncate another user's readable file, and root a read-only
  descriptor of the log. Found while protecting the log.
