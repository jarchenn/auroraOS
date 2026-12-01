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

<!-- 1.0a/1.0b/1.0c/1.0h decisions (freeze, interfaces, conformance, release
     candidates; branch roadmap-1.0-freeze). D-1.0-20 and up. -->

## D-1.0-20: what the 1.0 freeze covers

* **Choice:** the 1.0 interface freeze covers the ABI of the integrated
  tree it was made on (`integration-1.6-1.8`: 0.8, 0.9, 1.0d-g, 1.3, 1.4,
  1.5, 1.6, 1.7, 1.8), tagged `1.0-rc1`. The 1.x features were built in
  parallel before the freeze, so their calls (140-145, 180-182, 200-202,
  220, 240-253, 260-263), device nodes and protocol messages are part of
  ABI 1.0. Everything merged after this point (1.1's calls 280-299, 2.0a/
  2.0d's 320-322, 2.1) may only add, and raises the minor version. 2.0 is
  the one release allowed to break the ABI, and does so through a
  compatibility layer that keeps 1.x binaries running.
* **Rules:** 1.x adds only; removal only after deprecation, and only in
  2.0; on-disk formats migrate forward and older releases refuse newer
  formats without writing (`docs/abi/README.md`).
* **Alternatives:** freeze the 0.9 ABI and treat 1.3-1.8 as 1.1 additions
  (their numbers and structures would be "added" retroactively, with no
  release that ever had the smaller ABI); freeze later, after 1.1 (the
  release candidate would ship an unfrozen ABI).
* **Why:** the tree that becomes 1.0 is this one; the freeze has to
  describe what 1.0 actually ships.

## D-1.0-21: a frozen, machine-checked table instead of a description

* **Choice:** `tools/abi_freeze.py --write 1.0` probes the headers with the
  host compiler once and writes `tests/abi/abi-1.0.h` and `proto-1.0.h`:
  size and alignment of every structure, offset and size of every member
  (nested ones included), the value of every enum constant and integer
  macro. Each line is a `_Static_assert` in the kernel, libc, the display
  protocol code and the host test `test_abi.c`. The tables are never
  regenerated; a later release writes its own table of additions. Not
  frozen: end-of-range markers (`SYS_COUNT*`, `*_COUNT`, `A11Y_NROLES`),
  the minor version numbers, and members named `spare*`, `reserved*` or
  `pad*` (room that 1.x may name; the structure's size stays frozen).
* **Alternatives:** a hand-written list (incomplete as soon as someone
  forgets a field); comparing against a JSON description at test time only
  (a change would build and fail later; the static asserts stop it at the
  first compile, in every component that uses the ABI).
* **Why:** the check runs where the mistake would happen, and the table
  is complete by construction. A deliberately changed `aurora_stat` fails
  to compile with "ABI: sizeof(struct aurora_stat) changed".

## D-1.0-22: room in structures and refused unknown bits

* **Choice:** every structure that can grow ends in `spare` words: output
  structures are zeroed by the kernel (the kernel already `memset`s every
  one it fills; checked by `abitest` with 0xAB-filled buffers), input
  structures' spare words must be zero (`EINVAL`). The two implicit holes
  (`aurora_spawn` before `sigmask`, `aurora_netinfo` before `rx_packets`)
  became explicit `pad` fields. Descriptor-creating calls refuse flags
  other than `O_NONBLOCK`/`O_CLOEXEC` (`SYS_DUP3`: `O_CLOEXEC`).
  Stream records (`aurora_input_event`, `aurora_trace_rec`,
  `aurora_prof_sample`, `aurora_dirent`) and newlib-shaped structures
  (`termios`, `winsize`, `pollfd`, `timespec`, `rlimit`, `sigaction`) keep
  their size.
* **Alternatives:** a size or version field in every structure (more
  code in every handler and every caller, for the same effect); nothing
  (1.1 could never add a field to `stat` without a new call).
* **Why:** a 1.x kernel writing a grown structure into a 1.0 program's
  buffer would overrun it; with spare words the size never changes. Input
  spare words must be zero or old programs' garbage would be read as a
  new option. Unknown flags were silently ignored before: `dup3` with a bad
  flag even duplicated the descriptor (found by `abitest`).

## D-1.0-23: a version in every IPC message

* **Choice:** display protocol: the header's former `reserved` field is
  `version` = `(major << 8) | minor` (1.0 = `0x100`); receivers drop other
  major versions (the server answers `S_ERROR` "version"), ignore unknown
  types, accept longer payloads and must accept the 1.0 payload length of
  every 1.0 message. Audio protocol: every message starts with tag and
  version byte (`MIX_PROTO_VERSION` 1; only a new major changes it).
* **Alternatives:** a version only in `C_HELLO` (already there: a server
  could not tell a stray message of another version from a new message
  type); a length-prefixed TLV encoding (a redesign at the freeze).
* **Why:** per-message versions cost two bytes and let every receiver
  check what it parses, which the 1.0b roadmap asks for; the header had a
  free field.

## D-1.0-24: the soak and what "back to the baseline" means

* **Choice:** `tools/soak_test.py` boots the test image at -smp 4 with a
  data disk and networking and repeats a cycle (two `fsstress` writers,
  a TCP echo, three app windows opened and closed with mouse and wheel
  input, `forktest 100`, `posixtest`, a pipeline), each followed by
  `memwatch` on the quiet desktop. The baseline is the quiet sample after
  the first cycle; the Terminal's scrollback is filled first. Each cycle
  reuses the same two `fsstress` directories. The run passes when there
  was no panic, lock-validator or UBSan report, every workload check
  passed, and the last quiet sample's free pages are at or above the
  baseline. An idle check (600 guest-seconds by default) runs first.
* **Finding:** the first version of the soak gave each cycle new
  directories and lost about 120 pages per cycle. That was the disk's
  content (9,072 bytes of kernel heap per new `fsstress` directory, held
  by the VFS like any file), not a leak: measured piece by piece, every
  workload part leaves the kernel heap's used bytes unchanged. Reusing the
  directories makes the workload the same every cycle, which is what the
  requirement compares. The remaining loss was the kernel heap's
  high-water mark (D-1.0-25).
* **Why:** a soak that grows the disk measures the disk.

## D-1.0-25: the kernel heap gives back its free top

* **Finding:** with the heap's used bytes constant, the free-page count
  still fell in steps (+472 KiB mapped in one cycle, +1.4 MiB over 19
  cycles of the pre-fix soak): the heap only grew, and a burst of large
  buffers left its pages mapped for good.
* **Choice:** `heap_trim_begin`/`heap_trim_end` (portable core, host
  test `heap_trim_returns_free_top`) cut the free last block above a page
  boundary 64 KiB past its start into a hole block; `kheap_trim()` unmaps
  the hole (all but its first page), shoots down the other CPUs' TLB
  entries and frees the pages, then gives the first page back as free
  space if the hole is still last (otherwise the hole stays as a used
  block). It runs after a dead task's kernel stack is freed (`reap_dead`)
  and once a second in the boot CPU's idle task, both with no spinlock
  held, as a TLB shootdown requires, and only when at least 128 KiB come
  back.
* **Alternatives:** releasing free pages anywhere in the heap (needs
  per-page commit tracking for every block); a slab layer; accepting the
  high-water mark (the soak's rule would fail on any new peak).
* **Why:** large transient buffers are allocated at the top, where
  trimming finds them; the heap stays one contiguous region and its
  allocator unchanged. Fragmentation in the middle still keeps pages
  (KNOWN-ISSUES.md).

## D-1.0-26: 128 MiB is not a 1.0 target for the full image

* **Choice:** D-INT-3 is triaged as a known issue: the full desktop image
  needs 256 MiB; the 128 MiB UEFI boot (smoke `boot-uefi-128M`, media
  `lowmem-128M`) is reported as failing and moves to post-1.0 (loading
  bulky data from a disk partition).
* **Alternatives:** dropping CJK or the sample media from the image
  (removes 1.6 features); a second compressor in the kernel and Limine
  layout changes at the freeze (risk to the installer's ESP format).
* **Why:** the failure is Limine refusing to load before the kernel runs:
  no crash, no data loss; every other memory size works.

## D-1.0-27: pinned 1.0 binaries, carried unchanged by test images

* **Choice:** `tests/pinned-1.0/` holds the stripped binaries of
  `abitest`, `posixtest`, `sigtest`, `proctest`, `tlsalign` and `hello`
  as built on the freeze tree (identical in the release and test
  variants), a `SHA256SUMS` file and a `MANIFEST` of how to run each and
  what it must print. `tools/build.py` checks them against `SHA256SUMS`
  and puts them byte for byte into every test image under
  `/system/bin/pinned-1.0/`; `make conformance` checks the hashes again,
  compares the image's copies by CRC-32 in the guest and runs them against
  the build under test.
* **Alternatives:** rebuilding them from the freeze commit (needs the 1.0
  toolchain and a second checkout in every run); a USB stick (tried first:
  removable media are never executable, files there are 0444/0666 by
  design, and that is the right policy); `/home` or `/tmp` (64 KiB per
  file). The test image's initramfs grows by about 0.25 MB compressed;
  the release image does not carry them.
* **Why:** committed binaries cannot drift with the tree, and every later
  test build runs them.

## D-1.0-28: release candidates

* **Choice:** the version string is `1.0.0-rc1`; the local annotated tag
  `1.0-rc1` marks the release-candidate commit; `make release` builds the
  artifacts with the 1.0d tooling (reproducible, `SHA256SUMS` signed with
  the key outside the tree). The tag is not pushed.
* **Why:** the release notes, `uname` and the installer's boot menu name
  the candidate, so a report can be matched to a build.

## D-1.0-29: S3 waits until every AP has parked

* **Finding:** power `s3-100-cycles-devices` at -smp 4 failed on the
  integrated tree (cycle 77 of the 1.0-rc1 matrix: `entering S3 (2 AP(s)
  parked)` with three APs, `@@SUSPEND_RESUMED aps=3 parked=2`).
  `smp_park_self` clears `park_request`, flushes the caches with `WBINVD`
  and only then sets `parked`; `smp_park_aps` returned as soon as every
  request was cleared, so the BSP could program the sleep registers while
  an AP was still flushing. QEMU restarted all three APs at resume, so the
  only symptom was the count; on a real machine the AP's dirty cache lines
  could have been lost. The race exists since 1.4 (d9e7040); the merged
  tree's timing exposed it.
* **Choice:** `smp_park_aps` remembers which APs it asked and waits (same
  2 s limit) until each has set `parked` (acquire load).
* **Why:** `parked` is the AP's last store before halting with interrupts
  off, so it is the only signal that the AP is done.

## D-1.0-30: CLOCK_MONOTONIC stays on the PIT tick count in 1.0

* **Finding:** `CLOCK_MONOTONIC` (and the kernel's `time_ms()`) counts
  timer interrupts; under QEMU TCG on a loaded host interrupts are lost and
  the clock ran at 0.27x (1.0g) to 1/3-1/4 (2.2) of real time, so
  timeouts and sleeps stretch.
* **Choice:** keep it for 1.0 and say so (KNOWN-ISSUES.md). The precise
  clock 2.2 adds, `CLOCK_MONOTONIC_RAW` (id 5, HPET or TSC, roadmap-2.2
  5e266c8), is a 1.x addition (raise `AURORA_ABI_MINOR`, add it to
  `abitest` and a 1.x table). Post-1.0 (P-3): drive `time_ms()` from the
  TSC when it is invariant, rebased across S3 like `time_ns_fine()`.
* **Alternatives:** `time_ms()` from `time_ns_fine()` now. On the QEMU
  model the tests use (`qemu64`, no invariant TSC) that reads the HPET,
  an emulated MMIO device behind QEMU's big lock, and `time_ms()` runs
  twice per spinlock acquisition (the hold-time watchdog) and in every
  scheduler deadline check: a slowdown and a new contention point on every
  suite at the release candidate, for a clock that is already right on
  hardware that does not lose interrupts.
* **Why:** the stretch is a property of the emulator under load, the fix
  touches every timeout in the kernel, and the ABI can gain the precise
  clock without changing the existing one.

## D-1.0-31: long-hold reports under emulation are warnings below 2 s

* **Finding:** "vmm held 308 ms / heap held 324 ms" at -smp 4 when the
  mixer starts at boot (0.9.0 "Open observation"; 2.2, where it failed
  integration `reboot-resets-ramfs` and `acpi-poweroff` once). Measured
  with a test-build trace of every heap growth (`heap: grew`), three boots
  at -smp 4 with HDA: the growths in that window are 528 KiB in 1.4-1.7 ms
  and 436 KiB in 1.1-1.3 ms (HPET clock). The work done under the two locks
  is about 1.5 ms; the reported 300 ms is the vCPU not running while it
  held them (the host had 6-9 other QEMU guests). Not a real long hold.
* **Choice:** holds over 200 ms are still logged and counted
  (`lockdep_long_holds`), as `lockdep: long hold ...`; only holds over
  `LOCK_HOLD_FAIL_MS` (2 s) are a `LOCKDEP:` report, which every suite
  treats as a failure. Order violations are unchanged (always `LOCKDEP:`).
* **Why:** a lock held for seconds is a bug even under emulation; a
  third of a second matches host scheduling noise and made suites fail
  with no kernel fault.

## D-1.0-32: the syscall fuzzer must not sabotage itself, and its harness must see it die

* **Finding (T-17):** "the fuzzer stops making progress at a fixed guest
  time per seed" (2.0b agent, also on 835c844). Two causes, neither a
  kernel hang: (1) the harness stops after `--seconds` of host time while
  `t=` is guest time, which runs about 3.9x slower on the loaded host
  (D-1.0-30): 420 wall-s gave t=108; (2) `sysfuzz` itself died and the
  harness, which watched only for panics and lock reports, kept waiting
  and reported the last progress line. At -smp 1 it died every boot within
  a second: worker 0's random mmap/mprotect split the 64 MiB sandbox into
  many VMAs, the process reached `UVM_MAX_VMAS` (64), and the next
  worker's scratch `mmap` failed with ENOMEM (unchecked: segfault at
  0xfff). The fuzzer, running as root, could also lower its own
  `RLIMIT_AS`/`RLIMIT_NOFILE` through `setrlimit`.
* **Choice:** workers set up (mappings, descriptors) and every thread is
  created before any fuzz call; a failed setup is reported
  (`FUZZ_WORKER_FAILED`); `setrlimit` is masked like `sigaction` and
  `brk`. The harness fails the run when `sysfuzz` exits or a worker fails,
  and when no progress line arrives for 180 host seconds (with every CPU's
  registers saved); it reports guest and host seconds.
* **Why:** a fuzzer that dies or stalls unseen reports hours it did not
  fuzz. The 64-mapping limit is a real limit of 1.0 (known issue), not
  raised at the release candidate: `struct mm` embeds the array.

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
# 1.6: desktop and media

## D-1.6-1: HarfBuzz as C++ with header-only libc++

* **Choice:** HarfBuzz 15.0.0 (the release asset, SHA-256 as GitHub
  publishes it) is compiled from its amalgamation `harfbuzz.cc` with the
  same clang as the rest of user space, `-std=c++17 -fno-exceptions
  -fno-rtti -fno-threadsafe-statics`, and `HB_TINY` (OpenType shaping with
  the Arabic, Hebrew, Indic, Thai and USE shapers; no AAT, drawing, colour,
  variations or thread safety). The C++ standard headers come from the
  host LLVM's libc++ (`tools/aurora_env.py: libcxx_include`) with Aurora's
  own `__config_site` (`user/gui/shape/cxx`: newlib, no threads, no
  filesystem, no locales). No C++ runtime library is linked: the object
  needs only C functions newlib already has (checked with `llvm-nm`).
  Every desktop program links it (about 380 KiB each); the initramfs grows
  from 4.4 to 6.7 MB compressed.
* **Alternatives:** a small own Arabic joiner (no GSUB, so no ligatures
  and no Indic); porting libc++ or libstdc++ as libraries (a large port
  for no gain: HarfBuzz is designed to avoid the runtime); a shared
  library (Aurora has no dynamic linking).
* **Why:** the roadmap asks for a HarfBuzz port; header-only use keeps the
  port to a configuration file.

## D-1.6-2: two text paths

* **Choice:** text without right-to-left, joining, Indic, Thai or
  combining characters keeps the 0.7 path (stb_truetype glyphs by code
  point, pair kerning); only other text is laid out with bidi and shaped
  with HarfBuzz (`text.c`, "complex text"). Glyphs of both paths share the
  cache (complex ones keyed by face and glyph id). Font fallback (a
  missing code point comes from DejaVu Sans, then from the CJK face) works
  on both paths; fallback glyphs are scaled to the primary face's em.
* **Alternatives:** shape everything with HarfBuzz.
* **Why:** HarfBuzz's GPOS kerning and positions differ slightly from the
  0.7 path, which would change every golden image and the look of all
  Latin text for no visible gain; Latin text also stays as fast as it was.
  CJK needs no shaping, so it renders on the simple path with fallback
  (and on the complex path when mixed with Arabic).

## D-1.6-3: the CJK font, subset at build time

* **Choice:** Noto Sans CJK JP (2.004, the region-subset OTF from the
  noto-cjk repository at a pinned commit, SIL OFL 1.1), subset during the
  build by HarfBuzz's own subsetter (`tools/host/cjksubset.c` against the
  pinned `harfbuzz-subset.cc`) to CJK punctuation, kana, the full- and
  half-width forms and every character of JIS X 0208 (6,355 kanji):
  7,324 glyphs, 1.5 MB, `/system/fonts/NotoSansCJKjp-Aurora.otf`. A
  process loads it only when it first needs a glyph the DejaVu faces lack.
* **Alternatives:** the whole 4.5 MB font (a 128 MiB machine would carry
  it in the initramfs and in every process that draws Japanese); loading
  it from the data disk (no disk in many configurations); a smaller
  TrueType font such as Droid Sans Fallback (Apache-2.0, but older and
  without Japanese glyph forms).
* **Why:** JIS X 0208 covers ordinary Japanese text and the kanji the
  input method's dictionary produces; the 128 MiB boot and the
  `lowmem-128M` test pass with it. Kanji outside JIS X 0208 and Hangul show
  as missing glyphs (`.notdef`).

## D-1.6-4: the bidi algorithm written from UAX #9

* **Choice:** `user/gui/common/bidi.c`, rules P1-P3, X1-X10 (embeddings,
  overrides, isolates to depth 125), W1-W7, N0 (bracket pairs with
  canonical equivalents), N1-N2, I1-I2, L1-L2, with Bidi_Class, bracket and
  mirroring tables generated from the pinned Unicode 17.0.0 data
  (`tools/gen_unicode.py`). The host test runs Unicode's
  BidiCharacterTest.txt: all 91,707 lines agree (levels, order and
  paragraph level). The paragraph direction of UI text is automatic (first
  strong character); right-to-left labels in Settings are right-aligned by
  the caller (`text_is_rtl`). Mirrored glyphs come from HarfBuzz.
* **Alternatives:** FriBidi (LGPL, awkward for static linking), SheenBidi
  (Apache-2.0, another port to pin).
* **Why:** the algorithm is specified exactly and has a complete
  conformance test, so an own implementation can be shown correct.

## D-1.6-5: the input method lives in the display server

* **Choice:** `user/gui/server/ime.c` sits between the keymap and S_TEXT.
  An engine (`struct ime_engine`) sees every key while it is on, keeps a
  composition the server draws at the focused window's caret (apps report
  it with C_TEXT_CURSOR; the toolkit field and Notes do), and commits text
  as ordinary S_TEXT events, so apps need no change. Ctrl+Space turns the
  selected engine on and off; Settings > Language selects it (persisted in
  `/home/.display.conf`). One engine: `kana`, romaji to hiragana as you
  type, Space converts the whole composition through a dictionary
  (`/system/share/ime/kana.dict`, about 100 readings, original), then
  hiragana and katakana; Space/arrows/digits choose, Enter commits, Escape
  goes back.
* **Alternatives:** an input-method library in each app (every app would
  need it, and the composition would not follow focus); an input-method
  process talking to the server (cleaner isolation, more protocol).
* **Why:** the 0.7 protocol already separates keys from text "so an input
  method can sit in between"; the server owns focus and the screen, which
  is all an input method needs. A dictionary of this size converts single
  words, not sentences (no segmentation).

## D-1.6-6: drag and drop through the server, one payload

* **Choice:** the app holding the pointer starts a drag with
  C_DRAG_START (one MIME type, up to 4 KiB of data, a label). The server
  takes the pointer (the source sees the button go up), draws the label
  next to the cursor and on release sends S_DROP (content coordinates,
  MIME type, data) to the window under the pointer, focuses it, and tells
  the source with S_DRAG_END. Files drags `text/uri-list` (the path);
  Notes opens a dropped file (after the unsaved-changes question) and
  inserts dropped text; Images opens a dropped image.
* **Alternatives:** an XDND-like negotiation (the target lists accepted
  types, the source converts on demand).
* **Why:** no app offers more than one type yet; the data is small and the
  server already relays the clipboard the same way.

## D-1.6-7: audio input as its own device; mixing unchanged

* **Choice:** the HDA driver finds an input path (ADC back to a line-in,
  microphone or any input pin), runs the first input stream descriptor
  into a 64 KiB ring and offers it as `/dev/audioin` (root, one opener,
  48 kHz 16-bit stereo, overruns counted); `record` writes a WAV. Capture
  does not go through the mixer. The 0.8 mixer already sums any number of
  clients with saturation; 1.6 adds the test that two simultaneous streams
  arrive as their exact sum.
* **Why:** one reader is all 1.6 needs. QEMU on this host has no
  file-backed audio input (its `wav` backend only writes), so the
  automated test captures from the `none` backend, which supplies silence
  in real time: the test checks the frame count, the duration, the
  interrupts and that the data is that silence, not a recorded signal.

## D-1.6-8: several displays through virtio-gpu, spanned

* **Choice:** a virtio-gpu 2D driver on the modern virtio-pci transport
  (capabilities found in PCI configuration space; the 0.3 transport is
  legacy-only). Commands are synchronous on the control queue with a 1 s
  timeout; a timeout or error response takes the device offline. Each
  scan-out gets a resource backed by guest memory in 256 KiB chunks;
  presenting copies damaged pixels and sends TRANSFER_TO_HOST_2D and
  RESOURCE_FLUSH per output. `/dev/display` uses virtio-gpu when present;
  the outputs are placed left to right and the display server composes
  their bounding box (new ioctl AURORA_DISP_OUTPUTS). The menu bar, dock
  and work area are on output 0; windows can be anywhere; Ctrl+Alt+Left/
  Right moves the focused window to another output and maximizing fills
  the output the window is on. A head the host reports as disconnected
  keeps 1024x768.
* **Alternatives:** virtio-vga (VGA compatibility for the boot
  framebuffer); -vga std plus a secondary virtio-gpu.
* **Why:** the roadmap's configuration is `virtio-gpu` with
  `max_outputs=2`. Without a VGA device the firmware gives no linear
  framebuffer, so in that configuration the kernel console is on the
  serial port only; the desktop does not need one.

## D-1.6-9: accessibility tree on request

* **Choice:** a client asks the server (C_A11Y_QUERY) for every window's
  tree or the focused one's; the server forwards S_A11Y_QUERY to each
  owning app, which answers with nodes in pre-order (role, depth, state,
  rectangle, name, value), and relays the answers (S_A11Y_TREE), then an
  end marker (after 2 s at most). The toolkit describes its widgets
  (`tk_a11y`); apps add their own drawn controls; dialogs describe
  themselves. `/system/bin/a11y` prints the trees.
* **Alternatives:** apps publishing trees continuously to the server.
* **Why:** nothing consumes the trees continuously yet (no screen reader);
  a query costs nothing while nobody asks.

## D-1.6-10: keyboard access and the high-contrast theme

* **Choice:** every control reachable without a mouse: F10 opens the menu
  bar (arrows, Enter, Escape); Ctrl+1..5 open or bring back the apps
  (also restoring minimized windows); Ctrl+Alt+Up maximizes; toolkit menu
  buttons take the focus and open with Enter/Space/arrows; Files moves
  between list and Locations with Tab and opens images in Images;
  Settings switches pages with Ctrl+PgUp/PgDn (and Left/Right when no
  control uses them), lands on the first control of a page, and picks
  theme cards with Tab and Enter. The high-contrast theme is a third
  appearance mode (the protocol's theme byte: 0 light, 1 dark, 2 high
  contrast): black, white and yellow, opaque menu bar and dock, a plain
  black desktop, solid 2 px yellow focus rings.
* **Why:** the roadmap's acceptance asks for every core app without a
  mouse; the test drives all of them with keys only and fails on any
  pointer event.

## D-1.6-11: images through stb_image behind limits

* **Choice:** stb_image 2.30 (pinned like stb_truetype) for PNG and JPEG
  only, behind `image_decode`: at most 16 MiB of input and 16 Mpixels
  (8192 per side), checked from the header before pixels are allocated.
* **Alternatives:** libpng + libjpeg-turbo (two more ports and zlib); an
  own decoder.
* **Why:** one header, already the project's style for fonts; the limits
  and the fuzz targets make up for its being written for trusted input.

## D-1.6-12: a structural gate in front of stb_truetype

* **Choice:** `user/gui/common/fontcheck.c` checks a font before
  stb_truetype reads it (table directory, required tables and sizes,
  hmtx coverage, every cmap subtable, loca/glyf consistency, every CFF
  INDEX and DICT stb_truetype follows, FDSelect) and each glyph before it
  is rasterized (glyf contours, flags and coordinates, composites at most
  8 deep, only offset components). text.c refuses fonts and skips glyphs
  that fail. The font fuzz target found the cases this covers within
  seconds: stb_truetype sizes its CFF buffer at 512 MiB (so its own
  checks do not hold), reads one point past a final one-point contour,
  misparses point-matching composites, and takes the first of duplicate
  tables.
* **Why:** stb_truetype says it must not be given untrusted fonts. Aurora
  loads fonts only from the read-only `/system/fonts`, but the gate keeps
  that from being the only defence. (0.9 adds a smaller table-directory
  check, `font_file_ok`, in the same place.)

## D-1.6-13: fuzzing the new parsers the 0.9 way

* **Choice:** three libFuzzer-style targets (`tools/fuzz/harness/
  fuzz_png.c`, `fuzz_jpeg.c`, `fuzz_otfont.c`) and a runner,
  `tools/media_fuzz.py`, that builds them with LLVM's libFuzzer when it is
  available (otherwise against 0.9's deterministic driver, copied
  unchanged) with ASan and UBSan. Seeds are generated from the sample
  media and subsets of the shipped fonts; crashes are kept as regression
  seeds in `tools/fuzz/corpus/<name>/`.
* **Why:** 0.9's `tools/fuzz_build.py` is on another branch; a separate
  runner with the same layout merges without conflicts and can later be
  folded into it.

## D-1.6-14: Settings grows

* **Choice:** Settings has seven pages (Language and Accessibility are
  new) and three theme cards, so its window is 640 px wide (was 560); the
  0.7 golden image `settings-appearance.png` is regenerated for that.
* **Why:** the pages need room; the golden image shows the same text
  samples at the same sizes, now in the wider window.

## Integration of 1.6 and 1.8

Decisions made while merging `roadmap-1.8` and `roadmap-1.6` onto
`integration` (IDs D-INT-N).

## D-INT-1: kernel-stack page tables exist from boot; free-page baselines wait for a quiet system

* **Finding:** `posix` `fork-1000` failed by exactly one page under host
  load. Two causes, neither a leak that grows with time:
  1. Each of the 160 task slots has a fixed kernel-stack address (40 KiB
     apart). The first task ever to use a slot in a new 2 MiB range made
     `paging_map_4k` allocate a page table, which was never given back.
     When a workload raised the number of live tasks above its previous
     peak (`forktest wide 40`; under host load a forked child's slot is
     reaped a little late, so the next child takes the next slot), the
     free count dropped by one page for good. Shown with the new
     `aurora_klog.kernel_table_pages` counter (the former `reserved2`).
  2. forktest read its "before" count 100 ms after starting, while the
     Terminal, the display server and the kernel's message buffers were
     still reacting to the typed command (2-5 pages, given back within a
     second on an idle host, much later under load).
  The "one page per minute" idle drift reported by 1.6 has two bounded
  sources, found with `memwatch` (per-process resident pages) and 1.8's
  page-fault tracepoints (`trace record -c fault`, symbolized with the
  display server's ELF): the Terminal's 400-line scrollback (a 193 KB
  static array, demand-paged as lines arrive; at most 47 pages; it
  moves only when commands print, which is how 1.6 measured), and, since
  1.0g, the display server's frame-time sample arrays (`perf.c`, 24 KiB
  of BSS, one more page every 512 frames for the first 1024 frames, a
  frame a second at idle for the menu-bar clock).
* **Choice:** `vmm_kstack_reserve(MAX_TASKS)` creates the page tables of
  every kernel-stack slot in `sched_init` (4 pages); kernel stacks then
  never allocate page tables. The display server touches its sample
  arrays in `perf_init`. `forktest` and the new `memwatch` take a
  count only after it has held still for 2 s (at most 120 s), and warm up
  their own code paths first. Regression test: `posix`
  `memory-baseline` (`forktest wide 40 3`: three rounds of 40 children
  alive at once, each round back to the baseline; then 60 s idle with no
  change).
* **Why:** a bounded high-water allocation still breaks the 72-hour
  soak's rule that free memory returns to its baseline; reserving four
  pages up front is simpler than freeing empty page tables.

## D-INT-2: the initramfs fits Limine's 7 MiB at 128 MiB

* **Finding:** the merged tree's images did not boot in a 128 MiB UEFI
  guest (media `lowmem-128M`, smoke's 128 MiB boot): Limine stopped with
  "High memory allocator: Out of memory" while loading the 7.66 MB
  (release) / 7.81 MB (test) compressed initramfs. The kernel's memory
  map shows why: Limine places the module in the only free stretch it
  has, 1-8 MiB (OVMF's own data begins at 8 MiB). Padded images measure
  the limit: 7,340,032 bytes boot, 7,444,889 do not. 1.6 alone was at
  7.31 MB; 1.0f's Greeter (243 KB) and 1.8's tools pushed it over.
* **Choice:** programs go into the initramfs without symbol tables
  (`llvm-strip --strip-all` copies in `build/<variant>/stripped/`; the
  symbols stay in `build/<variant>/user` for `aurora_prof.py`):
  -399 KB. The DejaVu fonts go in with their TrueType hints dropped and
  every glyph kept (`cjksubset --all`; stb_truetype never ran the hint
  programs): -205 KB. Now 7.05 MB (release) and 7.19 MB (test), and
  `build.py` refuses an initramfs over 7 MiB.
* **Why:** both keep every feature and every pixel; a second Limine
  module or a different compressor would have touched the installer's
  two-generation ESP layout (1.0e) or the kernel's inflater. The budget
  is small (150 KB for the test image), so the build check stops the
  next addition at build time rather than at a 128 MiB boot.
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

## D-1.5-1: IPv6 scope: SLAAC with temporary addresses, no DHCPv6 or MLD

* **Choice:** the interface gets a link-local address from its MAC
  (modified EUI-64) with duplicate address detection (one probe after a
  random 0-1 s delay, RFC 4862), sends router solicitations, and forms two
  addresses per autonomous /64 prefix of a router advertisement: the
  stable EUI-64 one and an RFC 8981 temporary one. Source selection is a
  reduced RFC 6724 (same scope, preferred before deprecated, temporary
  before public, longest match), so outgoing connections use the
  temporary address. Neighbor discovery: NS/NA with a 16-entry cache,
  three probes, RA options prefix/MTU/SLLA/RDNSS (RFC 8106). ICMPv6 echo
  both ways. Not implemented: DHCPv6, MLD reports, redirects, router
  preferences, sending ICMPv6 errors, temporary-address regeneration
  before expiry (a new one is made when the old is no longer preferred
  and an RA arrives). The e1000e receives all multicast (RCTL.MPE);
  virtio-net is promiscuous by default in QEMU.
* **Alternatives:** stable-privacy addresses (RFC 7217) instead of
  EUI-64; DHCPv6 for DNS.
* **Why:** SLAAC + RDNSS is what QEMU's user networking and home routers
  provide; MLD only matters with snooping switches, which the test setup
  does not have; RFC 7217 needs a secret, which needs 0.9's CSPRNG.

## D-1.5-2: one address type for both families (IPv4 as ::ffff:a.b.c.d)

* **Choice:** inside the stack every address is a 16-byte `struct
  netaddr`; IPv4 addresses are IPv4-mapped. Sockets, TCBs, the packet
  filter and the reassembly keys use it; only the IP layers look at the
  family. An `AF_INET6` socket is dual-stack unless `IPV6_V6ONLY` is set
  (IPv4 peers appear as mapped addresses, as on Linux); an `AF_INET`
  socket accepts only IPv4.
* **Why:** one code path for TCP and UDP instead of two; dual-stack
  listeners come for free.

## D-1.5-3: socket system calls 240-253 and the BSD API in libc

* **Choice:** fourteen new calls from 240 (SYS_SOCKET2 ... SYS_PF) that
  take a `struct aurora_sockaddr6` (family, port, scope, 16-byte address);
  the 0.4 calls stay for old programs. Aurora's libc layer gains
  `<sys/socket.h>`, `<netinet/in.h>`, `<arpa/inet.h>`, `<netdb.h>`
  (getaddrinfo with A and AAAA, numeric getnameinfo), `<sys/uio.h>`,
  `<syslog.h>` (to stderr) and `getrandom()`. Sockets honour `O_NONBLOCK`
  (EAGAIN, EINPROGRESS + SO_ERROR for connect) and now wake `poll()`
  when they change (the 10 ms re-check of 0.4 remains as a fallback). `AURORA_NAMESERVER`
  in the environment overrides the resolver's server (tests, IPv6-only
  networks without RDNSS).
* **Why:** ports such as Dropbear expect the BSD API; a separate address
  structure keeps the kernel interface independent of `sockaddr` layout
  details.

## D-1.5-4: one source of randomness, a stopgap until 0.9

* **Choice:** the stack takes every random value (TCP ISNs, ephemeral
  ports [RFC 6056 algorithm 1], DNS query IDs and source ports, DHCP
  transaction IDs, the DAD delay, RFC 8981 identifiers) from
  `net_random_bytes()` in `kernel/net/netrand.c`. Until 0.9's ChaCha20
  CSPRNG is merged it draws from `file_random64()`, the 0.6 xorshift/TSC
  generator, which is **not cryptographically strong**. Dropbear seeds its
  PRNG from `getrandom()` (SYS_GETRANDOM), the same stopgap.
* **On the 0.9 merge:** replace the body of `net_random_bytes()` with
  `random_bytes(buf, len)`; 0.9 already routes `file_random64()` and
  SYS_GETRANDOM to the CSPRNG.
* **Why:** a single function is a one-line change at the merge; until
  then SSH keys and session keys generated on Aurora must not be trusted.

## D-1.5-5: TCP: NewReno with SACK recovery, RFC 6298 timers, listen/accept

* **Congestion control:** NewReno: slow start and congestion avoidance
  of RFC 5681 with byte counting (RFC 3465, L = 2 MSS), an initial window
  of 10 segments (RFC 6928), fast retransmit after 3 duplicate ACKs, fast
  recovery per RFC 6582. When both ends agreed on SACK, recovery is
  driven by the SACK scoreboard (RFC 6675, simplified: every hole below
  the highest SACKed byte counts as lost, the pipe is outstanding minus
  SACKed minus lost-not-retransmitted, cwnd = ssthresh during recovery).
  CUBIC was not chosen: on the links Aurora runs on (slirp, a LAN) the
  bandwidth-delay product is small and NewReno's behaviour is easier to
  test exactly (host tests check each rule).
* **Timers:** RFC 6298 SRTT/RTTVAR with Karn's rule (no samples from
  retransmitted segments), 1 s minimum, 60 s maximum, exponential backoff;
  SYN retries 6, data retries 8. The SACK scoreboard is discarded on a
  timeout (RFC 2018 8). Zero windows are probed with one byte.
* **Windows:** 128 KiB send and receive buffers (allocated per
  connection), window scale 3 offered on every SYN, used only if both
  sides offer it (RFC 7323). Out-of-order data is kept in the receive ring
  and reported in SACK blocks (newest first). ACKs are sent for every
  second segment and at the end of each receive batch.
* **Passive open:** `listen` with a backlog of at most 16 (embryonic plus
  completed-but-unaccepted connections); SYNs beyond it are dropped (the
  peer retries); no SYN cookies. RST and SYN in a synchronized state get
  RFC 5961 challenge ACKs unless the RST is exact.
* **Not implemented:** timestamps (RFC 7323 3), PAWS, keep-alive probes
  (SO_KEEPALIVE is accepted), urgent data, the Nagle algorithm
  (TCP_NODELAY is accepted; sender silly-window avoidance holds back a
  runt segment while more data follows).

## D-1.5-6: fragment reassembly policy

* **Choice:** one table of 8 pending datagrams (64 KiB each) for IPv4 and
  IPv6, keyed by family, addresses, ID (and protocol for IPv4). Any
  overlap with bytes already held discards the datagram and every later
  fragment of it until its timer runs out (RFC 5722, applied to IPv4 as
  well); an exact repeat of held bytes is ignored as a retransmission.
  Non-final fragments must be a non-zero multiple of 8 bytes (only that
  fragment is dropped); a second final fragment with another end, data
  beyond the final end, or a datagram larger than 65535 bytes (minus the
  headers) poisons the datagram. A ninth datagram evicts the oldest.
  Timeouts: 30 s (IPv4) and 60 s (IPv6, RFC 8200); no ICMP "time
  exceeded" is sent. Atomic IPv6 fragments (offset 0, M 0) are processed
  in place (RFC 6946). The packet filter sees reassembled datagrams.
* **Why:** overlapping fragments have no legitimate use and are the
  classic evasion and crash vector; dropping the whole datagram is the
  simplest rule to get right and to test.

## D-1.5-7: bigger NIC rings for the TCP windows

* **Choice:** virtio-net 128 receive and 128 transmit buffers (was 64/32),
  e1000e 128/128 descriptors (was 64/32). TCP stops sending when the NIC
  queue is full and resumes from the network task (no drops on transmit).
* **Why:** with 1.5's windows a burst of 90 segments is normal; 32
  transmit buffers made the sender drop its own segments.
* **Throughput:** measured exactly like the 1.0g baseline (release build,
  `-smp 1`, `bench tcp`/`bench tcprecv` with 4 MiB through slirp, TSC
  timing calibrated against the host clock), see STATUS.md.

## D-1.5-8: packet filter semantics

* **Choice:** a pf subset: `set default pass|block`, `pass|block [in|out]
  [quick] [inet|inet6] [proto P] [from A[/n] [port p[:q]]] [to A[/n]
  [port p[:q]]] [keep state|no state]`. Last match wins unless `quick`;
  `pass` keeps state by default; states (128, TCP from a SYN only, UDP,
  ICMP echo by identifier) pass both directions without looking at the
  rules. Neighbor discovery (ICMPv6 133-137) and DHCP client traffic
  always pass. An outbound packet that is blocked makes the sending call
  fail with EPERM ("blocked by the packet filter") instead of a silent
  drop, so `connect` reports it at once. Rules are parsed in user space
  by `pfctl` with the kernel's portable parser and loaded as binary
  rules, which the kernel validates again (root only). `/home/pf.conf`,
  if present, is loaded and enabled at boot; `/system/etc/pf.conf` is an
  example. No NAT, no logging device, no tables or anchors, no
  sequence-number tracking in TCP states.
* **Why:** the familiar syntax and semantics, with what a single-host
  firewall needs; the parser in user space keeps text handling out of the
  kernel, while the kernel still checks every field it is given.

## D-1.5-9: fuzz targets in 0.9's style

* **Choice:** `tools/net_fuzz.py` builds six targets (ipv6, icmpv6_nd,
  tcp_options, frag, pfconf, net6_rx) exactly as 0.9's `fuzz_build.py`
  and 1.6's `media_fuzz.py` do: libFuzzer with ASan+UBSan when LLVM's
  clang has it, else the deterministic driver
  `tools/fuzz/harness/driver_main.c`, copied unchanged from 0.9 (same
  SHA-256 as in `roadmap-0.9` and `roadmap-1.6`). `net6_rx` runs the real
  receive path (stack.c, ipv6.c, tcp.c, frag.c, pf.c) with its own stubs
  (`net6_stubs.c`, deterministic ISN so seeds reach established TCP
  states). Seeds are generated by the script.
* **Merge note:** 0.9's `fuzz_net` target links `stack.c` and `tcp.c`
  with `net_stubs.c`; after the merge it also needs ipv6.c, frag.c,
  pf.c, proto6.c, tcp_opt.c and netrand.c and the stubs `file_poll_wake`
  and `file_random64` (or it can be replaced by `net6_rx`).

## D-1.5-10: Dropbear 2026.94, client only, built without configure

* **Choice:** `tools/dropbear_port.py` compiles Dropbear's client
  (`dbclient`), `dropbearkey` and a crypto self-test (`dbselftest`, known
  answers for SHA-2, HMAC, X25519, Ed25519, AES and libtommath) from the
  pinned release (SHA-256 from its SHA256SUM), with a hand-written
  `config.h`, `localoptions.h` and a small compatibility header
  (`user/ports/dropbear`): no server, no agent, port forwarding, proxy
  command, X11, security keys or post-quantum hybrids; `link()` reports
  ENOSYS to it so it writes key files directly (Aurora has no hard
  links); RLIMIT_CORE is accepted without effect; libtommath uses 32-bit
  digits (`MP_32BIT`) because the libc has no 128-bit division helper.
  `DROPBEAR_PASSWORD` supplies a password non-interactively.
* **Server:** optional in the roadmap and **not done**: it needs `crypt()`,
  a pty-based login and privilege separation (setresgid, multi-user
  accounts), which Aurora does not have yet.
* **Why:** the configure script cannot run on the Windows build host and
  would make the build depend on the host; the object lists come from
  Dropbear's own Makefile.in files, as newlib's and Lua's do.

## D-1.5-11: the host-side SSH server for the tests

* **Choice:** paramiko 3.5.1 in `build/ssh-venv`, installed with
  `pip --require-hashes` from `tools/ssh_test_requirements.txt` (versions
  and SHA-256 pinned, checked against PyPI), bound to 127.0.0.1 only, one
  user, a random password per run and the public key the guest generates.
  Windows' OpenSSH *server* is not installed on the host (only the client)
  and installing services was not allowed. Dropbear sends its first
  key-exchange packet before negotiation (a "guess"); paramiko 3.5.1
  neither discards a wrong guess nor knows the RFC 8731 name
  `curve25519-sha256`, so every handshake failed with "Bad hostkey
  signature". The test server registers that name for paramiko's
  curve25519 exchange and uses an Ed25519 host key, so Dropbear's guess
  is correct (found with paramiko's debug log; OpenSSH's client was
  unaffected).
* **Why:** an SSH server under the test's control, on the loopback
  interface only, exercising a real implementation other than Dropbear.

## D-1.5-12: Wi-Fi stays out of 1.5

* **Choice:** evaluation only (`docs/wifi-evaluation.md`): Intel
  AX200/AX210 is the chipset to target later; firmware loading, the
  802.11 client state machine and WPA2/WPA3 are estimated at 10-14k lines,
  need hardware the project does not have (QEMU has no Wi-Fi model) and
  0.9's CSPRNG. No driver in 1.5.

## D-1.5-13: how the 1.5 network tests drive the guest

* **Choice:** each scenario boots its own image with an `autorun` script
  (tools/hwimage.py, D-0.8-10); output is read from the serial log. A
  guest step that must wait for the host uses `netgate` (connects to a
  host "gate" server and blocks until the test answers), so no fixed
  sleeps synchronize host and guest. The crafted-fragment test replaces
  slirp by a fake link: QEMU's `-netdev dgram` delivers raw Ethernet
  frames between the guest and a Python peer on 127.0.0.1, which also
  answers neighbor solicitations. Throughput reuses `tools/perf_test.py`'s
  servers and timing.

## D-INT-3: the full desktop image needs 256 MiB (decided)

* **Finding:** after merging 0.9, 1.4 and 1.5 the compressed initramfs
  of the test variant is 7.84 MB (with 0.9), 7.96 MB (1.4), 8.60 MB
  (1.5), against the 7 MiB D-INT-2 measured. It is worse than that: the
  0.9 kernel is placed by Limine at 0x56e000, inside the same free
  stretch below OVMF's data at 8 MiB. Measured with the 0.9 kernel and
  random modules at 128 MiB: one module of 4.5 MB does not boot; 4.0 +
  2.0 MB as two modules boots; 8 MB as four modules, 9 MB as three or six
  and 10 MB as five do not. Splitting the initramfs into several Limine
  modules therefore cannot carry 8.6 MB either.
* **Options considered:** load the bulky data (CJK font 1.3 MB,
  sample media, Lua and test data) from a disk partition the kernel reads
  instead of the initramfs; a smaller 128 MiB image variant; a stronger
  compressor than zlib in the kernel (the nine desktop programs each
  carry about 250 KB of HarfBuzz that a 32 KB deflate window cannot
  share); or raising the minimum memory for the full desktop above
  128 MiB.
* **Decision (coordinator, 2026-11-08):** the minimum memory for the full
  desktop image is 256 MiB. Smoke boots 256 MiB, 512 MiB and 1 GiB (UEFI);
  media's `lowmem-128M` is `lowmem-256M`.
* **Rationale:** most of the growth is HarfBuzz linked into each of the
  nine desktop programs (about 250 KB each), which 1.2's shared libraries
  remove. Loading data from a disk partition or a new decompressor in the
  kernel would add risk now. **Revisit 128 MiB after 1.2**; re-measuring
  the image size against Limine at 128 MiB is part of 1.2's acceptance.
* **Measured at 256 MiB** (scratch images with the release kernel and the
  initramfs padded with random bytes, as for 128 MiB): Limine loaded and
  started the kernel with 10, 20, 30, 40, 60, 80, 100 and 115 MB modules;
  115 MB is the most the 127 MiB FAT16 test image holds, so no Limine
  limit was found. `build.py` fails (not warns) above 115,000,000 bytes.
* **The binding limit is the installed ESP:** `install.c` makes it 64 MiB
  and an upgrade holds three generations (current, fallback, new) of
  kernel + initramfs; `build.py` fails when three of them plus Limine's
  files and 1 MiB of slack do not fit (today, test build: 5.6 MB kernel + 9.5 MB
  initramfs, three times 45 MB).

## D-INT-4: merging 2.0a/2.0d (IOMMU, DMA API, async rings) into 1.3-1.8

* **IOMMU across S3 (D-2.0a-9):** `vtd_resume()` re-points every unit at its
  tables (still in RAM), re-enables queued invalidation, the fault
  interrupt, translation and interrupt remapping (compatibility format
  blocked) and invalidates globally. The S3 path calls it right after the
  PIT, before the IOAPIC (its saved entries are remappable-format) and
  before PCI and driver resume. A unit that does not come back fails the
  cycle. MSI-X tables are restored from the messages as programmed
  (`pci_irq.msg_addr/msg_data`: with remapping they name the device's
  IRTE), not recomputed.
* **DMA API in the 1.x drivers:** 1.4's resume paths (AHCI `port_start`,
  e1000e `program_hw`, HDA, xHCI, NVMe, virtio `virtq_restart`), 1.6's
  virtio-gpu and 1.8's NVMe crash-dump buffers use `dma_alloc(dev, ...)`
  and device (`dma_addr_t`) addresses. Interrupts all go through
  `pci_irq_setup`, the IOAPIC through `ioapic_program`; 1.8's profiler NMI
  pin now does too, and the IRTE carries its NMI delivery mode.
* **One descriptor-operation implementation:** 1.3 has no check on a
  descriptor operation (its checks are at open, socket creation and
  connect-by-name), so `sysio_*` needed none; descriptors already held keep
  working in a sandbox, through the ring as through the system calls.
  `sysio_accept` also accepts 1.5's TCP listening sockets (SYS_ACCEPT2 uses
  the same function), without waiting when the descriptor is non-blocking
  or in a ring operation; `sock_read_user`/`tcp_send` keep 1.5's O_NONBLOCK
  and 2.0d's `aio_nowait` checks; `sysio_fsync` calls `vfs_fsync`, which
  writes a 1.7 `/media` file back through its backend (and flushes the
  medium) or commits `/home`.
* **Errno:** 2.0d's AE_TIME -133 / AE_CANCELED -134 and AURORA_ETIME 62 /
  AURORA_ECANCELED 140 (newlib's numbers) collide with nothing in 0.9 or
  1.x (kernel codes -100..-132 and 1.5's -150..-159).
* **Ring timeouts** use `time_ms()`, which stops in S3 (power.md).

## D-INT-5: merging 2.1 (Bluetooth) into 1.3-1.8 and 2.0d

* **Settings tabs:** 1.6 had seven 84 px tabs (Language, Accessibility),
  2.1 six 86 px ones (Bluetooth). Merged: eight tabs of 84 px in the order
  Appearance, Display, Keyboard, Language, Accessibility, Shortcuts,
  Bluetooth, About (672 px); the window opens 700 px wide and can shrink to
  680 px (was 640/610). The golden `settings-appearance.png` was
  regenerated (700x550) and checked by eye; the desktop, interaction, power
  and media tests use the new arithmetic or order.
* **Menu bar, right to left:** clock, 1.4's power indicator, 2.1's
  Bluetooth item, 1.6's input-method badge. The server polls btd's status
  socket as one more descriptor (the poll array grew by one).
* **Per-user bond stores (1.3):** `bt_store_user_home(uid)` looks the uid up
  with `aurora_account_find` (SYS_ACCOUNT); root and unknown uids have no
  per-user store. Input devices stay in the system store.
* **btd under 1.3:** btd runs as root from init's service table; the raw
  adapter nodes and `/dev/inputinject` are root-only device nodes and the
  bond store is under `/home/.system` (root, 0700); 1.3's sandbox applies
  only to sandboxed processes, and btd is not one. `bt` and Settings use
  only the `bt` local socket.
* **USB (1.4/1.7 with 2.1):** a hot-unplugged device runs 1.7's class
  disconnect hook and then 2.1's `forget()` (which also detaches a raw
  node); S3 resume configures a raw adapter's endpoints again, re-arms its
  IN endpoints and gives the node a new generation, so btd re-initialises
  the controller as after a reconnect (`usb_raw_resume`); a dropped device
  detaches its raw node.

## D-INT-6: merging feature-osk (on-screen keyboard, boot keypad)

* **Menu bar:** the OSK button sits left of the input-method badge, which
  sits left of 2.1's Bluetooth item (then power, clock).
* **Keyboard seen:** keys injected through 2.1's `/dev/inputinject` go
  through `input_usb_event()`, so they count for
  `AURORA_INPUT_KEYS_SEEN`; `bt_test` `le-pair-and-type` (no PS/2, no USB
  keyboard) checks that the on-screen keyboard records a keyboard.
* **Boot passphrase:** the prompt keeps the integration's per-key `@@KEY`
  test events and calls the OSK's `input_note_key()`; the keypad and the
  sleeping wait come from the OSK branch.
* **Settings:** the OSK menu is on the Keyboard tab (position 2), which the
  eight-tab layout keeps; `osk_test` finds the tabs by count.
* **Power on the IOMMU lane (q35):** `s3-seabios` and `gpe-notify` report
  SKIP there (q35 has no PIIX hot-plug GPE; the SeaBIOS S3 path is the pc
  machine's); both run on the pc lane.

## D-INT-7: merging the 1.0 freeze into 2.0d/2.1/2.2/OSK

* **One S3 park fix:** 1.0-freeze's da8372c (D-1.0-29, a bitmask of the
  APs asked to park, waiting for every one of them) replaces the
  integration's ab428cf; the integration's `parked` wait was the same
  race.
* **Mixer protocol:** every message 2.2 added (`Q q K k`, the sink's
  `O o p a F v m X`) carries 1.0b's header `[tag, MIX_PROTO_VERSION]`
  (`mixproto.h`); the mixer checks the version before the sink handler, so
  a pre-1.0 sink is refused with `E` `MIX_E_VERSION` like any client. The
  tags are listed in `docs/abi/audio-protocol.md`. Clients: `play`, btd's
  `btaudio.c`, Settings.
* **Display protocol:** the OSK branch had appended three bytes to
  `struct m_settings`, which the 1.0 table freezes at 616 bytes. They move
  to a new `struct m_settings_osk` (with `spare` words) that the server
  appends to the `S_SETTINGS` payload; the client library passes it to the
  settings callback (zero from a server that sends only the 1.0 length).
  `PROTO_MINOR` is 1 (`C_SET_OSK` and the appendix are additions).
* **System-call ABI:** `AURORA_ABI_MINOR` is 1: 2.0d's rings (320-322),
  2.1's `/dev/usbraw` and `/dev/inputinject` ioctls, the OSK's
  `AURORA_INPUT_KEYS_SEEN`, `AURORA_CLOCK_MONOTONIC_RAW`, `ETIME` (62) and
  `ECANCELED` (140), which collide with no 1.0 errno. 2.1's
  `struct aurora_usbraw_control` had 4 bytes of implicit padding
  (`abi_freeze.py --holes`); they are now `reserved0`, refused when non-zero.
  `abitest` has a group `1.1` (`CLOCK_MONOTONIC_RAW`; rings: setup, NOP, a refused SQE, enter's flags,
  stats, unmap), so `make conformance` issues every call number again.
* **No 1.1 table yet:** `tests/abi/abi-1.1.h` and `proto-1.1.h` are written
  once, when 1.1 is cut (`abi_freeze.py --write 1.1`), after roadmap-1.1
  (calls 280-299) is in; until then `abi_freeze.py --check` lists these
  additions as new and the 1.0 tables keep holding.

## D-INT-8: merging 2.3 (signed updates) onto the 1.0 release candidate

* **Release number:** 2.3 derives the feed's anti-rollback number from
  `VERSION` (major*10000 + minor*100 + patch), which failed on
  `1.0.0-rc2`. The pre-release suffix is dropped: `1.0.0-rc2` is 10000,
  like `1.0.0`. Consequence: rc to rc or rc to final is not an update to
  the feed; pre-releases need their own numbers before updates are
  offered to them.
* **Test CA:** `tests/update/test-ca.pem` (public; the suite derives its
  key from a public seed) was ignored by the `*.pem` rule and never
  committed, so a fresh checkout could not build. `.gitignore` excepts it,
  and the file is the one the 2.3 branch's matrix ran with.
* **Update suite:** `update_test.py` had A, B and C at releases 900-902
  (A was 0.9.0); A is now `RELEASE` of `VERSION` (10000) and B and C the
  next two, so the suite follows the version instead of failing every
  check as a downgrade.
* **Interfaces:** 2.3 adds no system call, ioctl or protocol message, so
  the ABI and protocol minor numbers stay at 1 (D-INT-7).
* **Documents:** testing.md section 25; STATUS keeps one heading for the
  integrated tree, the 2.3 section after 2.2's.

## D-INT-9: merging the 1.0 freeze (rc2) and 2.0b/2.0c; per-device driver default

* **Driver default per device:** the 2.0c perf comparison (STATUS.md 2.0c,
  and again in this merge's `make drivers` perf at -smp 1: TCP receive
  5,051 -> 228 KiB/s, -95.5 %) shows `vnetd` receiving about 95 % slower
  than the in-kernel virtio-net driver under TCG, and with it `network2`
  `tcp-throughput` fails its 504 KiB/s receive baseline. NVMe in user space
  costs about half of raw throughput but passes every suite. So NVMe keeps
  the 2.0c default (`drivers=user`: `nvmed`), and virtio-net stays with the
  in-kernel driver unless the boot option `netdrv=user` is also given
  (`vnetd`). `drivers=kernel` still keeps everything in the kernel and
  overrides `netdrv=user`. Mechanism: one check in `udrv_register_net()`
  (`net_offered()` in `kernel/core/udrv.c`); `/dev/drivers` and the boot
  message print `net=user|kernel`. No ABI change. `make drivers` boots
  every scenario with `netdrv=user`, so `bind`, `nic-kill`,
  `iommu-drivers` and `perf` still exercise `vnetd`. Revisit when vnetd has
  an interrupt-driven receive path (modern virtio, MSI-X).
* **Suites that measure the in-kernel NVMe driver** boot with
  `drivers=kernel`: `hardware` `storage-irq-modes` checks the kernel
  driver's interrupt modes and counters, and with `nvmed` binding in the
  middle of the test the flush went through `nvmed` (kernel flushes=0;
  failed at -smp 1 and 4 in this merge's matrix).
* **ABI:** 2.0b (minor 2) and 2.0c (minor 3) were built on the integrated
  tree, so their minor numbers stack on D-INT-7's minor 1:
  `AURORA_ABI_MINOR` 3. `abi_freeze.py --check` still holds every frozen
  1.0 line (1021/1021 and 270/270). `--holes` found implicit padding in two
  new 2.0c structures (`aurora_device_info` before `mmio_size`,
  `aurora_drv_ring` before `generation`); both now have explicit spare
  words at those places (sizes unchanged). `abitest` gains a 1.3 group
  that issues 311-315 on their error paths (conformance `abi-current`
  failed with "calls never issued: 311..315" before).
* **Pinned 1.0 binaries on ABI 1.3:** conformance `pinned-1.0` passes at
  -smp 1 and 4 (the six binaries match SHA256SUMS; abitest 338/338 checks,
  120 calls; posixtest, sigtest, proctest, tlsalign, hello).
* **Conflicts:** the 1.0 freeze's S3 AP-park fix was already in the
  integrated tree (one copy in `smp.c`); its three new commits (fuzzer T-17,
  power_test `s3-desktop-entry-points` race, rc2 STATUS) merged with
  conflicts only in STATUS/CHANGELOG. 2.0c carried its own fix of the same
  power_test race; the 1.0 copy was kept (same effect). The fuzzer's T-17
  start gate and setrlimit mask merged cleanly with 2.0b's handle-call
  drawing; host-test and fuzz target lists take both sides.

## D-INT-10: the final merge (SSH, 2.4, 1.2 with 1.1) onto Integration 2.0

`roadmap-ssh`, `roadmap-2.4` and `roadmap-1.2` were all built on
`integration` 7ae194a and merged in that order onto Integration 2.0
(ab8605f). What the merged tree needed beyond the textual conflicts:

* **init's services:** 2.0c made `drvsup` the third service; `sshd`
  (SSH) is the fourth (`SSHD` index 3). init still stops sshd by pid with
  SIGTERM (`systemctl ssh restart|disable`); sshd resets SIGHUP, SIGINT
  and SIGTERM itself, so the descriptor-to-handle change (2.0b) does not
  touch it. The pty's slave side is installed by `proc_fd_install` like
  any descriptor, so `sshpty.c`'s `ioctl(AURORA_TIOCOPENSLAVE)` returns a
  slot number that is a valid handle (`make ssh` 15/15).
* **IPv6-only listeners (D-SSH-9)** came in unchanged (`tcp_bind`).
* **Signal actions of supervised processes:** 2.4's rule (ignored signals
  survive exec, so a supervisor must give its children the default
  actions) applied to 2.0c's `drvsup`: it now spawns the drivers with
  `POSIX_SPAWN_SETSIGDEF` for SIGINT, SIGTERM, SIGHUP and SIGPIPE (they
  inherited init's ignored SIGINT/SIGTERM/SIGHUP before).
* **Display protocol:** 2.0b/2.0c added no display messages, so 2.4's
  `PROTO_MINOR 2` stacks on D-INT-7's minor 1 unchanged; C_NOTIFY 40,
  C_A11Y_WATCH 41 and S_A11Y_EVENT 100 do not collide (client messages
  end at C_LOGIN 22 and C_SET_OSK 60, server messages at S_LOGIN_RESULT
  82). `proto-1.0.h` 270/270 still holds. No mixer change.
* **VFS change notifications:** 2.4's `note_node`/`note_path` sit in the
  shared `vfs_*` functions; 1.1's `/work` is a backend under them, so its
  mutations notify too. 2.0b/2.0c did not touch `kernel/fs`.
* **Kernel heaps:** 1.1's second heap for blocks of 32 KiB and more
  (D-1.1-13) holds exactly the large transient buffers 1.0's heap trim
  (D-1.0-25) was written for, so `kheap_trim()` now trims both heaps
  (`trim_one`). 1.8's heap statistics already sum both.
* **K-28 closed:** 1.1's growable region list (`UVM_MAX_VMAS` 8,192,
  `vma_reserve`) replaces 1.0's 64 fixed slots; posixtest's mmap check
  maps 200 separate regions (alternating protections) and unmaps them.
* **Line endings:** 18 files of `roadmap-1.2` had been committed with CRLF
  (`tools/build.py`, `STATUS.md`, `build.mk`, `abt.c`, `ld.c`, Portfiles
  ...). The merge ran with `-X ignore-cr-at-eol`; the conflicted files
  were merged as LF copies of all three sides with `git merge-file`, and
  every file is LF again.
* **ESP budget (D-INT-3):** with 1.2's shared libc (and its deliberately
  buggy copy for the libc-update test), 2.4's symbol files and apps and
  the SSH server, the *test* kernel + initramfs reached 23.0 MB; three of
  them no longer fit the installer's 64 MiB ESP and the build stopped.
  The test, panic and fuzz kernels now have their `.debug_*` sections
  zlib-compressed (`SHF_COMPRESSED`) by `compress_debug()` in
  tools/build.py right after the link (the pinned host LLVM of 1.1,
  build/host-llvm, has no zlib, so `--compress-debug-sections` fails;
  LLDB reads the result, line tables included): the test kernel went from
  6.49 to 4.85 MB, a generation to about 21.4 MB. The
  release kernel is unchanged (18.7 MB a generation; selfhost compares
  its bytes).
* **ssh_test pty-session:** failed once on the merged tree: the command
  had been echoed by the pty before the shell printed its prompt, so
  `40 100` followed `$ ` on its line. The check accepts that now, as the
  `/dev/tty` check above it already did.

* **Found by the merged matrix and fixed:** (1) a user-space driver that
  was being stopped for S3, or that its supervisor had just started, could
  claim its device again between `udrv_suspend()` and the freeze; the
  in-kernel NVMe driver's suspend and resume then timed out (power-iommu
  -smp 4). Claims are refused until `suspend_enter()` returns
  (`udrv_suspend_end`). (2) 2.4's indexd wrote a new `~/.searchkey` at every
  login, which the upgrade and update suites see as a changed user file; an
  existing key (the user's, mode 0600, 32 hex digits) is kept. (3) 2.3's
  `update` wrote a resumed download's verified file while its `.part` copy
  still took the same space on the ESP; with test generations of 21.4 MB
  the ESP had no room for both (`FAT error -3`). The partial copy is
  dropped first (the data is in memory).

## D-INT-11: the self-hosted build reaches the merged release image

1.2's author's rule: everything the other branches put into the release
image must also be built by `tools/selfhost/build.mk`, or the selfhost
comparison fails.

* **Added to build.mk:** `dropbear` and `scp` (every Dropbear object with
  `-DDROPBEAR_SERVER`, the server's `svr-*` objects, Aurora's `sshpty.c`
  and `aurora_port.c`), `tty`/`stty`/`ps`/`sshd`/`indexd`/`lp`/`crash`
  (wildcard over `user/bin`, plus `lp`'s `user/print/ipp.c`), the 2.0c
  programs `drvsup`, `nvmed`, `vnetd`, `evildrv` (`-I user/drv`), the nine
  2.4 apps (`notify search calculator monitor music code mail crashreport
  reader`) and the 2.4 symbol files under `/system/symbols`.
* **Symbol files:** 2.4 made them with `llvm-nm`, which Aurora does not
  have. `abt syms` (tools/native/abt.c) now makes them in both builds:
  the defined `.symtab` symbols in executable sections, sorted by address
  then name, the first name per address, `hex-address name` per line.
* **Music:** 2.4's three tunes are synthesized in Python
  (`sounds.music_files`); they travel to the guest as pregenerated inputs
  (`PREGEN`), like 1.6's `mix.wav`.
* **Licence text:** `abt license-dropbear` writes SSH's new first line
  (dropbear, dbclient, dropbearkey, scp, dbselftest).
* **Not in build.mk:** 1.2's test-only content (`user/dyn`, `libc-bug.so`):
  the selfhost comparison covers the release image only.

## D-INT-12: 1.1's toolchain package and the merged kernel

* **Finding:** clang, ld.lld and llvm-ar from the 1.1 toolchain package
  die with `exec unmapped at 0` on the merged kernel (1.2 author). A
  1.1-linked `hello` (user/bin/hello.c against the package's sysroot) does
  the same; the same object linked against today's sysroot runs, and so do
  the pinned 1.0 binaries. At the fault the stack held two zero words
  above the saved `rbx` of `_fstat_r` and a return address into
  `__smakebuf_r` after `call _fstat_r`: stdio's first `fstat`. The
  package's `_fstat` keeps `struct aurora_stat` in 88 bytes
  (`leaq -0x58(%rbp)`), today's in 120 (`-0x78`): the 1.0 freeze appended
  `uint64_t spare[4]` (docs/abi/changes-1.0.md). The kernel writes 120
  bytes, and the 32 extra bytes zero the caller's saved frame pointer and
  return address.
* **Why it is not a kernel regression:** `roadmap-1.1` branched from 0.9.0
  (72dcf2e), before the freeze; its sysroot header has no
  `AURORA_ABI_MAJOR` and none of the 43 `spare` fields. Its binaries use
  the pre-1.0 interface, for which the freeze says "no binary from before
  1.0 is expected to run unchanged". Every binary built against a 1.0 or
  later sysroot keeps working (conformance `pinned-1.0`).
* **Choice:** no kernel change (the kernel cannot tell an 88-byte buffer
  from a 120-byte one); the package is relinked against the merged sysroot
  (`tools/selfhost/relink_toolchain.py`, D-1.2-10), or rebuilt from a
  sysroot of 1.0 or later. docs/self-hosting.md says so. No pinned-1.1
  fixture: it would pin pre-freeze binaries that are expected to fail.

## D-INT-13: Dropbear stays in the base system, not a 1.2 port

* **Choice:** Dropbear (client since 1.5, server since SSH) is still built
  by `tools/dropbear_port.py` / build.mk into `/system/bin`, not moved into
  `ports/`.
* **Why:** a 1.2 port is built outside the system build into a stage
  directory, dynamically linked against `/system/lib/libc.so`, and is not
  part of the system image (docs/ports.md: the tests carry ports on a disk
  and reach them through `PATH`/`LD_LIBRARY_PATH`). The SSH server is a
  system service (`/system/bin/sshd` -> `/system/bin/dropbear`, started by
  init before anything is installed), the password check goes to the
  kernel (D-SSH-3), and its pty code is Aurora's own; making it a port
  would need ports inside the system image, which 1.2 does not do. Its
  pinned source, SHA-256 and patch file already work the way a port
  recipe does (tools/fetch_deps.py, tools/patches/).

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
# On-screen keyboard (branch `feature-osk`)

The user's only keyboard is Bluetooth, and Bluetooth (2.1) had never run
on their adapter, so the whole first-time setup (first account, login,
Terminal for `install`, sudo, Notes, Settings, the encrypted-/home
passphrase) has to work with a pointing device alone.

## D-OSK-1: the on-screen keyboard is part of the display server

* **Choice:** `user/gui/server/osk.c`, drawn by the compositor above the
  windows and below menus (like the menu bar, the dock and the input
  method's composition window). It is not a window: it never takes the
  focus, a press on it never raises or focuses anything, and pointer
  hover/wheel over it reach no window.
* **Alternatives:** a privileged client app with a new "inject key"
  message; a kernel-side virtual keyboard device.
* **Why:** an inject message would let any client that can reach the
  socket type into other apps (the login screen included) unless it were
  guarded by a new trust mechanism; a client window also needs a
  "never focus" window type and stacking rules. Inside the server the
  OSK's only input is the server's own pointer from `/dev/input`, so no
  client can type through it, and it adds no process, socket or system
  call. The server already owns the display and input; the OSK adds
  about 400 lines there (hooks in `main.c` are a few lines each).

## D-OSK-2: keys are injected as scan codes into `handle_key`

* **Choice:** a key press on the OSK becomes a set-1 scan code fed to the
  same `handle_key()` as a physical key (`osk_inject`), so the loaded
  keymap turns it into the key event and text. Labels come from the
  loaded keymap (`keymap_label`), including Shift and AltGr layers and
  us-intl's dead keys (drawn in the accent colour).
* **Why:** the focused app cannot tell OSK keys from physical ones; global
  shortcuts (Alt+Tab, Ctrl+W, F10 is not on it), the Terminal's Ctrl+C,
  Notes' Ctrl+S, the input method and dead keys all work unchanged. Holding
  the mouse button on a key holds the key, so the server's own key repeat
  (D-0.7) repeats it.

## D-OSK-3: sticky modifiers

* **Choice:** Shift, Ctrl, Alt and AltGr are sticky: one click latches the
  modifier for the next key (it is released after that key), a second
  click locks it (drawn filled, with a bar), a third releases it. Caps Lock
  is the real Caps Lock key (it toggles in the keymap and lights the LED of
  any keyboard). Hiding the OSK releases every modifier it holds.
* **Why:** a pointer cannot hold two keys; latch-for-one-key is what
  Ctrl+C, Ctrl+S and capital letters need, lock covers Shift+arrows
  selections.

## D-OSK-4: privacy and privilege

* **Choice:** the OSK gives nothing beyond what a keyboard gives: its keys
  reach only the focused window, through the same path; it keeps no
  buffer or history and shows no key preview pop-up (only the pressed
  key is highlighted while the button is down); password fields stay
  masked (the toolkit's `secret` fields are unchanged). Its test markers
  (`@@OSK_TAP n=`) carry a count, never the key; the display server's
  older `@@KEY key= ascii=` marker (0.7, every key, physical or OSK) and
  all other markers exist only in test builds (`TEST_EVENT` is compiled
  out of release builds; `tools/osk_test.py` checks that the release
  `display` binary holds no `KEY key=`/`OSK_TAP` strings). At the login
  screen the login app runs as uid 65534; the OSK runs inside the display
  server, which was already root, and adds no capability to the login
  screen or to any app. `C_SET_OSK` (show, hide, the remembered mode) is
  accepted from any client: it changes only the OSK's visibility.
* **Not done:** the server's test-build `@@KEY` marker still names keys
  typed into password fields in test builds (as it did before the OSK).

## D-OSK-5: when it is shown, and where

* **Choice:** a kernel counter of physical key records since boot
  (`AURORA_INPUT_KEYS_SEEN`, ioctl 0x4903 on `/dev/input`; PS/2, USB HID,
  and keys typed at the boot passphrase prompt) tells the server whether
  a keyboard exists, so a restarted server knows too. Mode **Automatic**
  (default): shown while no key has been seen, on the login screen and
  in the session after it (not in a test build's root autologin, which
  the harness types into); the first physical key hides it. **Always** and
  **Off** are the other modes, chosen in Settings > Keyboard and kept in
  `/home/.display.conf` (`osk=auto|on|off`). The menu-bar keyboard button,
  the Aurora menu's last item ("Show/Hide On-Screen Keyboard", appended so
  the other items keep their places) and the OSK's Hide button show or
  hide it until the next boot. Placement: the bottom of the primary
  output, above the dock (at the bottom of the screen on the login screen,
  which has no dock), 15 key widths of 7-16 quarter units (28-64 px per
  key) and rows of 32-56 px (about 30% of the screen height). The work
  area ends 6 px above it, so windows are refitted into the space above
  (S_SCREEN tells apps; a window whose minimum height does not fit is
  shrunk below it while the OSK is shown); a window dragged under it is
  moved back up when an OSK key is pressed.
* **Alternatives:** a draggable panel. Not done: keeping windows clear of
  it gives the "never covers the focused field" guarantee without a
  second positioning mode.
* **Merge note (2.1 Bluetooth):** Bluetooth key records must be counted
  too: if `/dev/inputinject` feeds `input_usb_event()` they are (drain()
  counts every key record); otherwise call `input_note_key()` for each
  injected key record.

## D-OSK-6: a keypad for the boot passphrase prompt

* **Choice:** 1.7's passphrase prompt for an encrypted `/home` is a text
  prompt in the kernel, before the display server, so the OSK cannot
  serve it; a Bluetooth keyboard cannot type there either (its stack is
  not running yet). `kernel/drivers/bootpad.c` draws a keypad (the US
  characters, Shift, Backspace, Enter, Space) at the bottom of the
  framebuffer with its own arrow cursor, moved by the PS/2 or USB mouse;
  the console wraps above it (`console_reserve_bottom`). A physical
  keyboard works at the same time. Its markers name no key.
* **Found:** USB input never reached this prompt: it waited with
  `time_sleep_ms` (HLT in a loop), so the "usb" task that services HID
  interrupt endpoints never ran on the boot CPU; USB keyboards did not
  work there either. It now sleeps with `sched_sleep_ms`.

## D-OSK-7: how it is tested

* **Choice:** `tools/osk_test.py` (`make osk`) runs every guest with
  `-machine i8042=off` (no PS/2 controller at all) and a USB mouse on
  xHCI as the only input device; the harness's keyboard functions raise
  an error. Every character is a mouse click on a key whose position the
  server reports (`@@OSK_KEY`, test builds). Files written by typed
  commands and Notes are read back from the data disk with the host PFS
  reader. Golden images (`tests/golden/osk-*.png`) were checked by eye.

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

## 2.3 Signed system updates

Design and procedures: `docs/updates.md`. Evidence: STATUS.md "2.3".

## D-2.3-1: the feed is a strict text file signed with OpenSSH signatures

* **Choice:** a line-based feed (format, channel, serial, issued, expires,
  release, version, then kernel, initramfs and loader with size, SHA-256
  and an https URL), every key exactly once and in a fixed order, at most
  4 KiB. `feed.sig` is `ssh-keygen -Y sign -n aurora-update-feed` with the
  1.0d release key (Ed25519, SSHSIG, SHA-512). The guest verifies it with
  its own SHA-512 + Ed25519 (`user/update/ed25519.c`, the TweetNaCl
  arithmetic, RFC 8032 vectors and an `ssh-keygen` signature in the host
  tests); BearSSL 0.6 has no Ed25519.
* **Why:** the same key and tool as the 1.0d release signature, so the
  release process signs feeds with what it already has; a separate
  namespace so a `SHA256SUMS.sig` can never be taken for a feed signature
  or the other way round. A strict format leaves the fuzzed parser small and
  gives every feed one spelling.

## D-2.3-2: freshness: a monotonic serial and a bounded validity window

* **Choice:** a feed is refused if its serial is lower than the highest
  serial accepted on this machine (replay), if the clock is past `expires`,
  if `expires - issued` exceeds 31 days, if `issued` is more than a day in
  the future, or if the clock reads before 2026. The same serial is
  accepted again (re-fetching the same feed). The highest serial is kept in
  the boot-state record (D-2.3-5), not on /home.
* **Why:** the serial stops an attacker from serving an older genuine feed;
  the expiry bounds a freeze (serving the newest feed forever, hiding newer
  releases) to the validity window. The cost: the release server must
  re-sign at least monthly (two weeks by default), and a machine needs a
  roughly correct clock.

## D-2.3-3: anti-rollback by release number and floor

* **Choice:** each release has a sequence number (`release`, from the
  version: major*10000 + minor*100 + patch; `AURORA_UPDATE_RELEASE` for test
  candidates), compiled into the updater. An update must be newer than the
  running release and not older than the floor, the newest release that
  reached the desktop on this machine. A release that was rolled back here
  is refused until a newer one is published.
* **Why:** even a fresh, genuine feed cannot downgrade (the signature says
  who, not that it is new); the floor keeps a rolled-back machine from being
  offered anything older than what it had. Refusing the failed release stops
  an install-fail-rollback loop.

## D-2.3-4: test keys are derived from public seeds; the release build trusts only the release key

* **Choice:** `tools/update_keys.py` derives the test signing key
  (Ed25519) and the test CA key (EC P-256) from fixed seeds and writes them
  to `build/update-test/` when a test needs them; the test CA certificate
  (public) is committed as `tests/update/test-ca.pem`. Every build variant
  but `release` ships the test key and CA in `/system/etc/update/`; the
  release build ships `release/aurora-release-signing.pub` and the public
  CA bundle only. The tests refuse any key under `~/.aurora`.
* **Why:** randomly generated test keys would make two checkouts build
  different `test` images and break `make repro` (D-1.0-1). A key anyone
  can derive is honest about what it is: test builds already log in as root
  without a password and must never be used for real. Nothing secret is
  committed; the release key is never touched by tests.

## D-2.3-5: the boot state lives in two raw sectors of the boot disk

* **Choice:** a 512-byte record (magic, CRC-32, sequence number) written
  alternately to LBA 40 and 41 of the disk the system booted from: the gap
  between the GPT partition array (LBA 2-33) and the first partition (LBA
  2048 on every Aurora install). Used only if that gap is free and blank or
  already ours. The kernel is the only writer (`core/bootcount.c`); user
  space reads and sends commands through `/dev/bootstate` (world-readable,
  writable by root). No new system call.
* **Why:** a write must be atomic and must not depend on a filesystem the
  updater is rewriting at the same moment: one sector in place changes
  nothing else, and with two copies a torn write leaves the previous one.
  On the ESP it would be a FAT file shared between the kernel and the
  user-space FAT code of `update install`. Not on /home: the updater never
  writes there. One writer means the "ok" from the display server and the
  serial from `update check` cannot race.

## D-2.3-6: the kernel counts trial starts; the rollback flips one byte of limine.conf

* **Choice:** each menu entry passes `aurora.gen=<gen>`; `update install`
  records a trial (new generation, fallback = the running one) before the
  ESP changes. Early in boot, after the disk drivers, a start of the trial
  generation is counted; the display server's `ok` ends the trial. A start
  that finds 2 failed starts recorded switches `default_entry: 1` to `2`
  in place (`espb_set_default`: one sector, no FAT change), records the
  rollback and resets. `espb_upgrade` now keeps the default entry (not
  always entry 1) as the fallback.
* **Why:** Limine 12.9.3 has no boot counting or one-shot entries (its
  configuration keys were checked), so the OS has to count. Counting at
  the start rather than on failure handles any failure after that point
  (panic, hang, power cut, a desktop that never comes up). The in-place
  digit is the same technique the 1.0e tests used to drive the menu
  (D-1.0-53), and the next upgrade then drops the failed generation and
  keeps the working one.
* **Limits:** a kernel that fails before the disk drivers start is not
  counted and needs a person to choose "(previous)". A boot from a USB
  disk is counted only if its controller is up by then (NVMe and AHCI are;
  xHCI starts later).

## D-2.3-7: a trial boot restarts by itself

* **Choice:** during a counted trial start a panic prints its report and
  resets the machine after 3 s instead of halting (`machine_reset`, the
  8042 and a triple fault; no ACPI from the panic path), and a kernel
  watchdog task restarts the machine if the desktop is not up within
  900 s (`aurora.trial_timeout=`). Outside a trial a panic halts, as before.
* **Why:** "without user action" means a failed boot must end in a
  restart. 900 s leaves room for a slow first boot under TCG; the watchdog
  path is not exercised by the tests (the panic path is).

## D-2.3-8: downloads are staged on the ESP and resumed with HTTP Range

* **Choice:** each file is downloaded into the updater's memory and stored
  in `/boot/update/` on the ESP: `<name>.part` when the connection breaks,
  `<name>` once size and SHA-256 match the signed feed (a mismatch deletes
  it). The next `update download` resumes a part with `Range: bytes=N-`; a
  200 answer restarts the file. A power cut during a download loses only
  the bytes in memory, so that file starts again. The signed feed itself
  is kept in `/tmp/update` (RAM) and re-verified at each step; after a
  restart `update check` fetches it again. `install` reads the staged files
  into memory, checks them again, deletes them, then writes.
* **Why:** RAM files (/tmp) and PFS files (/home, which the updater never
  writes anyway) are limited to 64 KiB (`RAMFS_MAX_FILE`, `PFS_MAX_FILE`),
  so a 10 MiB initramfs cannot be staged there; the first version tried
  /tmp and failed with EFBIG in QEMU. The ESP holds three generations
  (D-INT-3): current, previous and the staged one during a download; the
  staged copy is gone before `espb_upgrade` writes the new generation, so
  the peak stays at three. No menu entry names `/boot/update`, and FAT
  writes keep their 1.0e ordering, so a cut there cannot hurt a bootable
  entry. Checking the bytes in memory right before writing closes the gap
  between verification and use.

## D-2.3-9: the updater installs onto its own boot disk with the 1.0e code

* **Choice:** `update install` finds the partition the kernel was loaded
  from, refuses unless the running generation is the menu's default, and
  calls `espb_upgrade` on that ESP through the raw disk node, writing only
  ESP sectors. `install` (the live-image installer) still refuses the boot
  disk.
* **Why:** the 1.0e ordering is the part that keeps a bootable entry at
  every sector write (host-tested at 230 cut points); the running system
  never reads its ESP after boot, so rewriting it is safe. Requiring the
  default to be running makes the fallback a system that just worked.

## D-2.3-10: TLS is defence in depth; the test feed server is local

* **Choice:** downloads use BearSSL with `/system/etc/update/ca.pem` when
  present (test builds: the test CA) or the system bundle; the tests run a
  Python HTTPS server on 127.0.0.1 with a certificate for
  `updates.aurora.test` from the test CA, reached as 10.0.2.2 through QEMU
  user networking (`--connect`, the name is still checked). No hostfwd or
  guestfwd is needed.
* **Why:** trust comes from the feed signature and the hashes it covers;
  TLS hides what a machine downloads and stops trivial tampering on the way.
  Python's `ssl` module and slirp's host address are what the 0.9g TLS
  tests already use.

## D-2.0b-1: the descriptor table is the handle table

* **Choice:** a handle is an entry of the 0.6 descriptor table extended with
  rights bits and a tag (`struct fdesc` in `core/handle.h`). The entry has
  two names: its slot (the POSIX descriptor) and a handle value. Every call
  that takes a descriptor accepts either; no second table, no second
  namespace, no new object model.
* **Why:** the roadmap's incremental path ("an fd table entry = object +
  rights"). Every 1.x program and every 1.x call keeps working unchanged
  (they never see a right they lack: every 1.x way of creating an entry
  gives the full default rights), descriptor passing, spawn inheritance and
  the 2.0d ring already move entries around, and `struct file` already is
  the reference-counted kernel object every kind (file, socket, memory
  region, ring) hangs from. A separate handle table would have needed a
  translation at every call site and a second lifetime rule.

## D-2.0b-2: handle values carry a random 22-bit tag

* **Choice:** value = `AURORA_HANDLE_TAG (bit 30) | tag << 8 | slot`; the
  tag is random (`file_random64`), nonzero, drawn whenever a slot is
  filled, and never equal to the slot's previous tag. A value resolves only
  if the slot is live and has exactly that tag.
* **Why:** values must fit the `int32` descriptor fields frozen in 1.0
  (`pollfd.fd`, `sqe.fd`, the `aurora_msg` arrays, `aurora_display_attach.fd`),
  so a 64-bit sparse name or a pointer was not possible without breaking
  those structures. A per-fill random tag makes a forged or guessed value
  fail (1 in 4 million per try), a value from another process fail (tables
  are per process and tags are independent), and a closed value stay dead
  after its slot is reused, which a plain slot number cannot do. A
  generation counter would have been guessable by counting.
* **Limit:** descriptor numbers stay valid names (POSIX requires
  lowest-free-slot reuse); they carry no tag. A "handles only" process mode
  is a candidate for 2.x (deprecation list).

## D-2.0b-3: six rights, one table, checked before the call

* **Choice:** READ, WRITE, MAP, CONTROL, DUP, TRANSFER. Which call needs
  which right on which argument is one array in `core/handle.c`
  (`handle_sys_rights`, special cases for `fcntl` and `mmap`), checked once
  in `syscall_dispatch` under the BKL before the call runs; the call then
  finds the same entry. Missing right: `EACCES`, except READ/WRITE that the
  open file's access mode lacks too, which stays POSIX's `EBADF`. A handle
  that does not resolve is left to the call (its usual EBADF/ENOTSOCK).
  Other checks sit where the object is used: `TRANSFER` in `local_send`
  (both send paths) and spawn, `MAP|READ` in the display attach, and
  `vma.deny` so `mprotect` cannot add a write the mapping's handle lacked.
* **Why:** one auditable place instead of ~40 call sites, and the host
  tests check the table itself. Few, coarse rights match what 2.0c needs
  (map device memory, wait for IRQs, control the device) and what a
  sandbox needs; per-operation bits (seek, stat, chmod...) would add ABI
  without a user.

## D-2.0b-4: rights only shrink

* **Choice:** dup/dup3/F_DUPFD copy the rights; `SYS_HANDLE_DUP` and
  `SYS_HANDLE_SEND` apply a mask; `SYS_HANDLE_REDUCE` clears bits in place;
  1.x `SYS_SENDMSG` passes the sender's rights; spawn passes only entries
  with TRANSFER, with their rights; derived device handles get
  `intrinsic & parent`. No call sets a bit. fork copies the table.
* **Why:** the acceptance criterion. The host tests check dup/reduce
  exhaustively over every rights/mask pair, a randomized two-table model
  (300,000 steps) and the fuzz target check that no entry ever has a bit
  its object was minted without; `captest rights/ipc/ring/device` check it
  in the kernel.

## D-2.0b-5: the 1.3 sandbox rebuilt on handles

* **Choice:** `SYS_HANDLE_SANDBOX(sb, grants, n)`: directory grants are
  directory handles the caller holds (`AURORA_HG_DIR`, access bounded by
  the handle's READ/WRITE rights, the handle needs TRANSFER, `sb->ndirs`
  must be 0); afterwards every handle not named with `AURORA_HG_KEEP` is
  closed and kept ones are reduced by their mask. Validation happens before
  anything changes; narrowing is still checked against the current sandbox
  (`sb_subset`, `sandbox-widen` audit). The kernel keeps the grants as
  path + access in `struct sandbox` (the path a directory handle was opened
  with), so all 1.3 checks (open, stat, create, exec, ...) are unchanged.
  The `sandbox` tool uses the new call and keeps 0-2 (+ `--keep FD`).
* **Why:** "a sandboxed app holds only the handles it was granted at
  launch": in 1.3 it kept every inherited descriptor. Building grants from
  handles means a grant can never exceed what the launcher itself holds
  (inside a read-only sandbox, a directory handle is minted without WRITE,
  so `sandbox --ro X sandbox --rw X` fails at the handle, not only at
  `sb_subset`). `AURORA_SB_APPLY` keeps its 1.x meaning for 1.x binaries
  (deprecation list).
* **Not done:** device grants (`--dev`) and the service grants
  (`--net`, `--display`, `--ipc`) are still path/flag policy checked when
  a handle is minted; turning them into handles (a pre-connected display
  socket, a network capability) is listed for 2.x.

## D-2.0b-6: uid and mode bits decide the starting rights only

* **Choice:** the existing 0.6/1.3 checks (mode bits, uid, sandbox paths)
  run when a handle is minted and decide its rights; afterwards only the
  rights are checked. New: a directory handle gets WRITE when the minter
  could write there; a device handle can be minted only by root outside a
  sandbox, but whoever is handed one may use it.
* **Why:** the roadmap's "uid and mode bits become a policy layer on top".
  The per-description access-mode checks inside the file code stay (they
  agree with the rights by construction) so POSIX error codes are kept.

## D-2.0b-7: device, MMIO, IRQ and DMA handles, tested with a stub

* **Choice:** `core/hdev.c`: a device (`struct hdev`) has MMIO regions
  (memory-region handles, `FK_SHM` with `AURORA_HINFO_MMIO`), IRQ lines
  (`FK_IRQ`: read waits and returns the count, write acknowledges, poll and
  ring reads work) and its own DMA domain (`dma_domain_create`); a DMA
  buffer is physically contiguous memory mapped into that domain, unmapped
  through `shm_obj.release` before its pages are freed. The only device in
  2.0b is `capstub` (test builds), a software device whose "DMA" goes
  through `dma_lookup` on its domain (and, without an IOMMU, its own grant
  list).
* **Why:** the roadmap gives 2.0b the handles and 2.0c the driver
  framework. The stub tests the handle semantics (rights, derivation,
  passing, revocation of a DMA grant on release) on every QEMU machine,
  with and without VT-d (`AURORA_TEST_IOMMU=1` gives an IOVA, not a
  physical address). Real MMIO needs uncached, non-RAM pages in a
  memory-region object and the IRQ path needs `hirq_raise` from interrupt
  context; both are 2.0c work (HANDOFF).

## D-2.0b-8: the ring needs no handle flag

* **Choice:** `sqe.fd` takes a descriptor or a handle value as is;
  `prepare()` resolves it with `proc_handle_get` and the rights of
  `handle_aio_rights(opcode)` (the same module as the system calls).
* **Why:** the 2.0d handoff suggested an SQE flag; handle values are
  disjoint from descriptor numbers (bit 30), so a flag would only add a
  way to get it wrong. The host test checks that each ring operation needs
  exactly the rights of the matching system call.

## D-2.0b-9: ABI 1.2, additive; deprecations recorded for 2.0e

* **Choice:** calls 300-310 (311-319 reserved for 2.0c), the rights and
  `AURORA_HK_*` constants, `struct aurora_handle_info`, `aurora_hmsg`,
  `aurora_handle_grant`, the capstub ioctls; `AURORA_ABI_MINOR` 2. Nothing
  frozen in 1.0 changes (`abi_freeze.py --check` holds), the pinned 1.0
  binaries run (`make conformance`), and abitest issues every new call.
  What 2.0b supersedes is listed in `docs/abi/deprecations.md`.
* **Why:** 2.0 may break the ABI only through 2.0e's compatibility layer;
  2.0b did not need to break anything, so it does not, and leaves the
  removal decisions to 2.0e with a list.

## D-2.0b-10: how it is tested

* **Choice:** `make caps` (`tools/caps_test.py`, `captest`) at -smp 1 and
  4: forged/foreign/stale values, rights through dup/reduce/IPC/ring/spawn/
  mmap, device handles, the sandbox; plus `caps-garbage`, an in-guest
  model check of 200,000 random handle calls (forged and stale values
  included). Host suite `handle` (exhaustive and randomized table checks)
  and the libFuzzer/deterministic target `handle` over the table and
  handle passing between two tables.
* **Why:** the acceptance criteria are negative ("cannot use", "cannot
  raise"); each needs both a directed test in the real kernel and a
  randomized one against a model.

## D-2.0b-11: windows are reached through handles, not kernel window objects

* **Choice:** no kernel "window" object. A window is the display server's
  object; a client reaches it through its connection (a `LOCAL` handle) and
  its surfaces through `MEMORY` handles it passes over that connection, so
  passing rights and reducing them work for windows as for anything else.
  The display server attaches its back buffer only with MAP and READ.
* **Why:** windows have lived in the user-space display server since 0.7;
  a kernel window object would move compositing policy into the kernel.

## D-2.0c-1: the driver ring is the 2.0d ring with the roles swapped, in the device's DMA domain

* **Choice:** a driver serves the kernel through one physically contiguous
  region per binding: a header page (requests at 1024, completions at
  3072) and `entries` data slots. The kernel produces 32-byte requests and
  consumes completions in the 2.0d CQE layout (`struct aurora_aio_cqe`:
  `user_data` = request id, `res`, `flags` = received length). The region
  is mapped into the binding's DMA domain, so the driver points the device
  at a request's data directly (`data_dma + off`). The kernel keeps its own
  indexes and a copy of every request, accepts a completion only for a
  request posted in this binding (`id = seq << 8 | slot`), ignores and
  counts anything else, and revokes a driver whose `cpl_tail` is more than
  `entries` ahead. The portable half (`kernel/core/drv_ring.c`) is shared
  with the host tests and the fuzzer.
* **Alternatives:** reuse `aio_core` itself (it is built around the
  program producing and the kernel consuming, with parking and a backlog
  the driver direction does not need); copy data through a separate
  buffer the driver owns (one more copy per block, two per frame); a
  system call per request (no ring).
* **Why:** the 2.0d trust model (never trust a program-written index or
  entry, copy before use, completions cannot be lost) is exactly what a
  driver ring needs, only mirrored; reusing the CQE keeps one completion
  format in the ABI. Mapping the data area for the device makes NVMe PRPs
  and virtio descriptors point straight into it: one kernel copy per block
  (to/from the caller's buffer, as the in-kernel driver's bounce buffer),
  none per frame in the driver.

## D-2.0c-2: a block request waiting for a driver closes the BKL gate

* **Choice:** while a block request waits for its user-space driver, the
  waiting task closes a gate on the big kernel lock (`bkl_gate_begin` /
  `bkl_gate_end`, `kernel/core/spinlock.c`) and sleeps as usual (the ticket
  is released). Until it opens the gate only that task and processes
  marked `drv_gate` (set by `SYS_DRV_SUPERVISE`, inherited by what such a
  process spawns or forks, and set on a process when it binds a device)
  may hold the BKL. A task taking the BKL fresh sleeps at the gate; a task
  that slept inside the kernel holding it is not scheduled
  (`bkl_may_run`, the scheduler's filter) and, if it was scheduled just
  before the gate closed, gives the ticket back and yields (`bkl_parked`).
* **Alternatives:** keep spinning under the BKL as the in-kernel drivers
  do (the driver's system calls and page faults need the BKL: deadlock, and
  at -smp 1 the driver never runs); drop the BKL while waiting (D-0.8-4:
  PFS and the VFS would be re-entered in the middle of a commit); a lock of
  their own for PFS and the VFS (the BKL's job until it is split up, much
  larger than 2.0c); make the driver's request path free of system calls
  (it still faults, and a dead driver must be restarted by a process).
* **Why:** it keeps D-0.8-4's guarantee (nothing else runs inside PFS while
  a request is in flight) and still lets the driver, and the supervisor
  restarting a dead driver, make system calls. The cost is the one the
  in-kernel drivers already had: the rest of the system waits for the disk
  (`gate_waits` in `/dev/drivers` counts the waits). Rule that follows: the
  supervisor and drivers must never touch files on a disk a user-space
  driver serves. The network path does not wait (the stack polls the ring)
  and never closes the gate.

## D-2.0c-3: a DMA domain per driver process

* **Choice:** binding a device creates a new domain for that process
  (`dma_domain_create_for`, which keeps 2.0a's passthrough rule for QEMU's
  legacy virtio devices) and attaches the device to it; DMA buffers and the
  ring are mapped there and hold references to the binding; on revoke the
  device is detached and the domain is destroyed when the last buffer is
  released. The in-kernel driver's domain is kept for a fallback.
* **Alternatives:** one domain per device for its whole life (2.0b's
  capstub): a restarted driver would inherit the dead one's grants.
* **Why:** a dead or revoked driver's grants disappear with it, and
  `/dev/iommu` names the domain after the process ("nvme0 pid 8").

## D-2.0c-4: replay what can be repeated, drop what cannot

* **Choice:** requests are kept by the kernel, not in the ring. When a
  driver goes, READ, WRITE, FLUSH and RECV requests it had are kept and
  re-posted to the next driver in their original order with new ids (a
  write's data is copied again from the caller's buffer, which is still
  waiting); a READ that had completed but was not copied out yet is read
  again; a SEND is completed with an error (dropped). A request that never
  completes within 30 s revokes the driver.
* **Alternatives:** fail in-flight requests with EIO (PFS would see an I/O
  error mid-commit, the acceptance test's failure case); replay sends too
  (a frame could go out twice; TCP retransmits anyway).
* **Why:** block requests are synchronous, so a kept request is the last
  one its caller issued and nothing depends on its effect yet; reading or
  writing the same sectors again is idempotent. Transmitting is at most once.

## D-2.0c-5: supervisor policy

* **Choice:** `drvsup` restarts a driver that exits after 50 ms, doubling
  to 2 s, reset after 10 s of running; after 5 crashes within 60 s it
  gives up and asks the kernel to give the device back to its in-kernel
  driver (`AURORA_DCTL_FALLBACK`). An exit after which the kernel already
  holds the device (S3, the 15 s timeout) is not counted; the driver is
  started again after 3 s, so that the work right after a resume (DHCP
  renewal) is not cut by the hand-over (a handful of frames are lost
  while the device changes hands). The policy is a portable module (`user/drv/policy.c`) with host
  tests.
* **Alternatives:** init's 1.x service restart (5 a minute, then stop: the
  device would stay without a driver); restart forever.
* **Why:** a transient crash costs a short pause, a driver that cannot run
  costs at most five restarts before the system falls back to the code that
  served it before.

## D-2.0c-6: default `drivers=user`; the in-kernel drivers stay as the fallback

* **Choice:** NVMe and virtio-net are offered to user space by default; the
  boot option `drivers=kernel` offers nothing (the supervisor starts no
  driver). Whatever the option, the in-kernel drivers probe at boot and
  serve until a process takes the device, and take it back when no driver
  comes within 15 s, when the supervisor gives up, and over S3.
* **Alternatives:** default `kernel` (the user-space path would only run in
  its own suite); a build-time choice (two images to test).
* **Why:** the acceptance criteria are about the default system, so every
  suite that uses NVMe or the network now exercises the drivers; the
  fallback means a broken driver costs a pause, not a boot.

## D-2.0c-7: hand-over at run time, by the first derived handle

* **Choice:** the kernel boots with its drivers (`/home` on NVMe is mounted
  before any process exists) and a device changes hands when its driver
  process derives the first MMIO, IRQ, DMA, ring or port-I/O handle
  (claim): the kernel's client (the blkdev operations of `nvme0`; the
  stack's `struct netdev`) switches to the ring. Nothing is in flight at
  that moment for block I/O (synchronous); a frame or two may be lost on
  the network.
* **Alternatives:** do not probe devices meant for user space (no `/home`
  until init has started the driver; no fallback code path exercised at
  every boot).
* **Why:** keeps boot, `/home`, the installer and recovery independent of
  user space, and makes "unbind the in-kernel driver" a switch of one
  operations table, reversible.

## D-2.0c-8: S3 gives devices back to the kernel

* **Choice:** before tasks freeze, every user-driven device is revoked (its
  driver killed) and re-initialised by its in-kernel driver, which then
  suspends and resumes it as in 1.4; after resume the supervisor starts the
  drivers again.
* **Alternatives:** suspend/resume callbacks into the driver process (a
  frozen process cannot answer; thawing drivers first needs an ordering
  protocol between the freezer and the supervisor).
* **Why:** reuses the crash path (revoke, restart, replay) and the tested
  1.4 device code. Cost: a driver restart per sleep.

## D-2.0c-9: crash dumps take the NVMe controller back, polled

* **Choice:** the panic path's `panic_write` on a user-driven NVMe disk
  resets the controller and recreates the admin queue and I/O queue pair 1
  in the kernel's memory, polled, then writes the dump with the in-kernel
  driver's polled writer (`nvme_panic_takeover`); with the IOMMU on it first
  re-attaches the kernel's DMA domain.
* **Alternatives:** no crash dumps while a driver process owns the disk.
* **Why:** 1.8's crash dumps keep working with the default; the driver
  process never runs again after a panic, so taking the device is safe.
  Best effort, like the dump itself (a lock held by a stopped CPU in the
  IOMMU code would stop it).

## D-2.0c-10: Bluetooth stays on /dev/usbraw for now

* **Choice:** btd keeps the 2.1 interim interface (`/dev/usbraw<N>`, the
  claimed USB interface of the adapter, root only) and stays supervised by
  init.
* **Alternatives:** a device handle for the claimed interface derived like
  the PCI devices above.
* **Why:** a USB interface is not a PCI function: its "registers" are the
  xHCI controller's, shared with the keyboard, mouse and storage, so it can
  be offered only as transfers the in-kernel xHCI driver performs, which is
  what the usbraw node already is. Opening it mints a 2.0b handle with
  rights, so btd already holds exactly one capability for exactly one
  interface. Moving the transport to a device handle (and btd under drvsup)
  is a rename until the xHCI driver itself moves to user space, which is
  not 2.0c. Listed in `docs/abi/deprecations.md` as a candidate.

## D-2.0c-11: what a driver can and cannot touch

* **Choice:** MMIO regions are the device's memory BARs (at most two,
  16 MiB each), mapped uncached (`shm_obj.devmem`, PTE_PCD|PTE_PWT and a
  software bit so the pages are never treated as RAM). Port I/O goes
  through a system call checked against the device's I/O BAR
  (`SYS_DEVICE_PIO`; no I/O permission bitmap). Interrupts: the kernel's
  MSI-X/MSI vectors are forwarded and masked until acknowledged; INTx is
  not forwarded (the driver polls). Revocation removes the driver's
  mappings at once (it does not wait for the process to die) and turns bus
  mastering off.
* **Alternatives:** an I/O bitmap in the TSS per process (fast, but every
  context switch would have to load it); masking an INTx line at the
  IOAPIC (shared lines).
* **Limits:** the NVMe MSI-X table is inside the BAR the driver maps: with
  interrupt remapping (VT-d) a rewritten entry is blocked, without it a
  malicious driver could send arbitrary MSI writes. An IOMMU fault revokes
  the driver; faults logged before the current binding started are not
  held against it.

## D-2.0c-12: the network driver is virtio-net (legacy), polled like the kernel's

* **Choice:** `vnetd` drives virtio-net (what `make network` and most suites
  use); e1000e stays in the kernel. Like the in-kernel driver it polls (it
  wakes on the ring doorbell or every 4 ms); its virtqueues are in its DMA
  buffer and the frames in the ring.
* **Why:** the roadmap asks for the NIC the network tests use. Under QEMU
  the legacy virtio device bypasses the vIOMMU (D-2.0a), so this driver is
  isolated as a process but its DMA is not confined; the malicious-driver
  test uses the edu device instead.

# SSH server (branch `roadmap-ssh`)

## D-SSH-1: the server is Dropbear 2026.94, built like the 1.5 client

* **Choice:** the roadmap's "port Dropbear". The pinned 2026.94 (the
  newest release in the release directory's SHA256SUM on 2026-11-30,
  SHA-256 `e098034a...b1ae81`, already fetched for 1.5) now also yields
  `dropbear` (server) and `scp`; every object is compiled with both
  `DROPBEAR_SERVER` and `DROPBEAR_CLIENT`, as Dropbear's Makefile does when
  it builds both programs. Still no configure, no multi-call binary.
* **Why:** one source tree, one set of options, one patch file; the client
  and its tests (network2 `ssh-session`) keep working on the same objects.

## D-SSH-2: Aurora's own sshpty.c

* **Choice:** `user/ports/dropbear/sshpty.c` replaces Dropbear's: a pty is
  `/dev/ptmx` plus `AURORA_TIOCOPENSLAVE`; the controlling terminal is set
  with `TIOCSCTTY` after `setsid`; the slave's name is `/dev/tty`;
  ownership changes are no-ops.
* **Why:** Aurora's slave side has no file-system name, so Dropbear's
  `openpty`/`ttyname`/`chown` path cannot work; only the master's holder can
  open the slave, which is what the ownership change protects on Unix.
  `ttyname()` already reports `/dev/tty`; `tty` (new) prints it.

## D-SSH-3: passwords are checked by the kernel, not by crypt()

* **Choice:** a one-line patch (`tools/patches/dropbear-2026.94.py`)
  replaces `crypt(password, hash)` in `svr-authpasswd.c` with
  `aurora_ssh_check_password()` (`user/ports/dropbear/aurora_port.c`),
  which calls `SYS_AUTH` login (root only). A password containing a NUL is
  refused (the kernel takes a C string).
* **Why:** 1.3's hashes never leave the kernel, and SYS_AUTH already does
  Argon2id, the constant-time compare, the per-account back-off and the
  audit log, so SSH logins get all of it and no hash file exists. No new
  system call.

## D-SSH-4: an `sshd` launcher supervised by init, off by default

* **Choice:** `/home/.system/ssh/config` (root 0600, dir 0700, on the data
  disk) holds `enabled`, `port`, `permit_root_login` (default `no`) and
  `password_authentication`. init starts `/system/bin/sshd` while it says
  `enabled yes` and restarts it like the display server and btd;
  `systemctl enable|disable|restart|status ssh` edit the file and signal
  init (SIGUSR1 re-reads, SIGUSR2 restarts). `sshd` creates the directory,
  generates the Ed25519 and ECDSA host keys with `dropbearkey` the first
  time, resets the signals init ignores (SIGHUP/INT/TERM, so sessions get
  SIGHUP) and execs `dropbear -F` with the matching flags (`-w`, `-g`, `-s`).
* **Why:** init is Aurora's service manager; /system is read-only and there
  is no /etc, and `/home/.system` is where 2.1 already keeps root-only
  state. Generating keys at first start (not on first connection, `-R`)
  makes the fingerprint exist before anyone connects.

## D-SSH-5: privileges: drop after authentication; no sandbox before it

* **Choice:** `DROPBEAR_SVR_DROP_PRIVS`: each connection's process becomes
  the user (`setgid`, `initgroups` = no-op since accounts have only their
  private group, `setuid`) right after authentication. The listener and
  the pre-authentication process are not sandboxed; sessions are not
  sandboxed (as a desktop login is not).
* **Why:** the kernel refuses `SYS_AUTH` to sandboxed processes (1.3), so a
  sandboxed pre-auth process could not check passwords; a privilege-
  separated helper would be new code larger than the gain for a first port.
  Aurora has no setuid binaries, so after the drop nothing can regain root
  without a password (`su`/`sudo` go through the kernel).

## D-SSH-6: what is left out

* **Choice:** no SFTP server, agent/TCP/X11 forwarding, login records,
  MOTD, `scp -p` (no utimes; `utimes()` reports ENOSYS), post-quantum
  key exchange.
* **Why:** each needs something Aurora lacks (an sftp-server, AF_UNIX
  paths, utmp, a call to set times) or is not asked for; `scp -O` and `cat`
  copy files.

## D-SSH-7: the test clients are the host's OpenSSH and paramiko

* **Choice:** `tools/ssh_test.py` uses the host's `ssh`, `ssh-keyscan`,
  `scp` (whatever is first on PATH, else Windows' OpenSSH) and paramiko from
  network2's pinned venv (re-executing itself there): passwords, pty window
  changes and crafted authentication requests need a scriptable client.
  Guest `dbclient` is tested against the guest's own server over
  127.0.0.1 and against network2's paramiko server on the host. The "fuzz"
  is 200 crafted connections over the wire against the running server, not
  a libFuzzer target: Dropbear's own fuzzers need its configure-based
  build and wrapped file descriptors, which `tools/fuzz_build.py` does not
  have.
* **Why:** two independent client implementations; nothing is installed
  system-wide; only 127.0.0.1 is contacted.

## D-SSH-8: a pty's output is read before its descriptor is closed

* **Choice:** a second source change (`tools/patches/dropbear-2026.94.py`,
  `check_close()` in `common-channel.c`): when a channel's read and write
  descriptors are the same (a pty master), it is closed only after the
  child has exited and the pending output has been read.
* **Why:** found by `ssh-test pty-session`: `ssh -tt host tty` with
  standard input at end of file printed nothing (status 0). Dropbear
  closes the write side on the client's EOF or when the child exits; for a
  pty that also closed the read side with the output still in it.

## D-SSH-9: an IPv6-only TCP socket no longer blocks an IPv4 one on the port

* **Choice:** `tcp_bind()` (`kernel/net/tcp.c`) ignores a conflicting
  socket when one of the two is IPv6-only (`IPV6_V6ONLY`) and the other
  is IPv4, as Linux does.
* **Why:** Dropbear listens on every address getaddrinfo() returns: `[::]:22`
  with IPV6_V6ONLY, then `0.0.0.0:22`; the second bind failed with
  EADDRINUSE, so IPv4 connections were refused (`ssh-test` found it: no
  banner through the IPv4 port forward). Delivery already honoured
  V6ONLY (1.5); only the bind check did not.

## D-SSH-10: authorized_keys is read as root

* **Choice:** `seteuid()`/`setegid()` are no-ops in the Dropbear port
  (`aurora_compat.h`); the pre-authentication process reads
  `~/.ssh/authorized_keys` as root.
* **Why:** Aurora has one uid per process (seteuid is setuid), so Dropbear's
  temporary switch to the user could not be undone ("Failed to revert
  euid", every public-key login failed). With no symbolic or hard links the
  path cannot leave the user's home, and Dropbear still checks the owners
  and modes of the file, `~/.ssh` and the home directory.

## D-SSH-11: 20 concurrent sessions are tested across two users

* **Choice:** `concurrent-20` opens 10 sessions as alice and 10 as bob.
* **Why:** 0.9h's RLIMIT_NPROC lets a user run 24 processes (soft limit,
  hard unlimited), and each non-pty session is 2 (Dropbear's session
  process, the command), so one user gets at most 12 such sessions; with
  20 sessions the whole system used 51 of the kernel's 64 process slots.
  Neither limit was changed.

# 2.4: Desktop and apps

## D-2.4-1: virtual desktops are a window property in the display server

* **Choice:** four desktops; each window has a `desk` (new windows open on
  the current one). Only the current desktop's windows are drawn, take
  clicks, focus and Alt+Tab. Focusing a window on another desktop (the
  dock, Ctrl+1..5, the Apps menu) switches to it. Ctrl+Alt+1..4 switch,
  Ctrl+Alt+Shift+1..4 move the focused window; squares in the menu bar
  show and switch the desktop. Windows stay where they are when moved.
* **Why:** the server already owns z-order and focus; a per-window number
  is the smallest change that keeps every app unaware of desktops. The dock
  keeps showing apps on any desktop, because apps are single-instance and
  a click must find the window.

## D-2.4-2: snapping and tiling; Ctrl+Alt+Left/Right only snap with one output

* **Choice:** Ctrl+Alt+Left/Right snap the focused window to the left or
  right half of the work area, Ctrl+Alt+Down gives back its size and place
  (or un-maximizes), dragging a title bar to the left or right screen edge
  snaps (a ghost shows the target), to the top edge maximizes; Ctrl+Alt+T
  tiles the desktop's windows in a grid (columns = ceil(sqrt(n))). Fixed-
  size windows only move. With several outputs Ctrl+Alt+Left/Right keep
  1.6's meaning (move the window to the next output).
* **Why:** the 1.6 shortcut is tested and documented; with one output it
  had no meaning, so snapping takes it there. The snap state is kept per
  window so moving or resizing it gives back the old size.

## D-2.4-3: the notification centre lives in the display server; 2.4 protocol values are fixed

* **Choice:** `C_NOTIFY = 40` (struct m_notify: app, title, body, spare)
  posts; the server keeps the last 32 in memory, shows a banner for 5 s
  and lists them behind the menu-bar bell (Ctrl+Alt+N; Up/Down, Delete,
  Shift+Delete, Escape). 2.4 also adds `C_A11Y_WATCH = 41` and
  `S_A11Y_EVENT = 100` (D-2.4-11). `PROTO_MINOR` is 2. `notify TITLE
  [BODY]` posts from the shell.
* **Why:** the server already draws everything above windows and has the
  only global view. Fixed values (as the OSK's `C_SET_OSK = 60`) because
  other in-flight branches append to the enum; a merge then cannot shift
  them. Nothing is persisted: notifications are about the running session.

## D-2.4-4: file-change notifications are a device node, not new system calls

* **Choice:** the VFS reports create, mkdir, write, remove, rename and
  rescan (mounts, ejects, a new /home) to one listener
  (`vfs_set_notify`); `/dev/fsevents` (a 0.8 registered device node, per-
  open state) serves the last 128 events as text lines `seq TAB op TAB path
  [TAB path2]`, blocking or with poll(). A reader more than 128 events
  behind gets `dropped N` and rescans. Consecutive writes to one file are
  one event. A non-root reader sees an event only if it may list the
  directory (read and search on it, search on every ancestor); a rename
  half-visible becomes a create or a remove. No system call from 400-419
  was needed.
* **Why:** the registered-node mechanism already gives per-open state,
  blocking reads with signals, poll and permission at open; text lines need
  no new ABI structure. Filtering by directory permission keeps other
  users' file names private, as `ls` would.

## D-2.4-5: the search index is a per-session user process; queries carry a key

* **Choice:** `indexd` runs as the session user (started by the display
  server at login): it opens `/dev/fsevents` first, scans what the user
  can list (not /dev, not /snapshots), then follows the events. It answers
  name queries (substring, case-insensitive, names starting with the query
  first, 200 results) on the local socket `search.<uid>`; each query starts
  with a random key that indexd writes to `~/.searchkey` (mode 0600).
  `indexd probe PATH` measures creation-to-found in guest time
  (CLOCK_MONOTONIC_RAW, HPET, D-2.2-11). Names only, no content index.
* **Why:** running as the user means the index holds exactly what the user
  may see. Local sockets have no peer credentials, and any user may connect
  to a non-`system.` name; the key file is readable only by the user, so
  only they can ask. The acceptance number (2 s) is about names.

## D-2.4-6: Files browses snapshots through 1.7's root-only mount

* **Choice:** Locations > Snapshots lists every snapshot (`SNAP_LIST`, any
  user); Enter mounts it read-only (`SNAP_MOUNT`, root as in 1.7) and opens
  it. A user who may not mount is told to ask an administrator (`sudo
  snapshot mount NAME`). Space previews files, including old versions.
* **Why:** a mount changes the global namespace (`/snapshots/NAME`); the
  1.7 policy is unchanged. Test builds log in as root, so the test mounts.

## D-2.4-7: the code editor is Notes built with NOTES_CODE

* **Choice:** `user/gui/apps/code/code.c` includes `notes.c` with
  `NOTES_CODE`: syntax colours from `syntax.c` (C, Python, Lua, shell:
  comments, strings with escapes, numbers, keywords, C types and
  preprocessor lines), a line-number gutter, Enter keeps the indentation,
  "Code" titles. A separate program, window and process.
* **Why:** editing, selection, clipboard, dialogs, keyboard access and the
  input method are Notes' tested code; a second editor would duplicate it.
  Limits: Notes' 16 KiB text buffer, no folding or search yet. Markers keep
  Notes' `NOTES_` names.

## D-2.4-8: one catalog per language, three locales, UTC dates

* **Choice:** `_()` looks strings up in `/system/share/locale/<lang>.cat`
  (lines `English TAB translation`, generated by `tools/locale_cat.py`;
  German ships). Locales: en (US), en-GB, de: decimal and group separators,
  date order, 12/24-hour clock (`gui/i18n.h`, own UTC conversion, no time
  zones yet). The choice is `~/.locale` (Settings > Language > Region);
  apps read it at start, the display server at login and when the file
  changes (polled once a second). The login screen stays English.
  Translated: the menu bar and menus, the notification centre, Files, the
  new apps; not yet: Settings (except Region), Terminal, Notes, Welcome.
* **Why:** a gettext-like lookup with no build-time tooling; the server is
  shared by sessions, so it follows the session's file.

## D-2.4-9: Mail uses implicit TLS and trusts the system bundle plus one user CA file

* **Choice:** IMAPS (993) and SMTPS (465), TLS from the first byte
  (BearSSL), no STARTTLS and no plain text; the certificate must chain to
  `/system/etc/cacert.pem` or `~/.mail-ca.pem` and name the server. IMAP:
  LOGIN, SELECT INBOX, FETCH headers and BODY[TEXT] with literals; SMTP:
  EHLO, AUTH PLAIN, MAIL/RCPT/DATA with dot-stuffing. The account is
  `~/.mailrc` (mode 0600, password included); a "Connect to" field dials an
  address when DNS cannot find the server. One connection per action, in
  the app's thread.
* **Why:** implicit TLS cannot be downgraded; there is no keychain yet.
  Tests use a host IMAPS/SMTPS server with a certificate from the update
  test CA (`tools/update_keys.py`), never real mail servers.

## D-2.4-10: user crash reports come from a kernel record and symbol files

* **Choice:** when a process dies of a core signal (SEGV, ILL, FPE, BUS,
  TRAP, ABRT, SYS) the kernel records, in the dying process's context,
  the fault, load bias, rip/rsp and up to 24 return addresses from the
  frame-pointer chain (copy_from_user; the walk ends on an unmapped or
  non-ascending frame). `/dev/crashlog` serves records as text lines; a
  non-root reader sees its own uid's. The crash reporter (per session)
  symbolizes with `/system/symbols/<program>.sym` (`llvm-nm` of the
  unstripped program at build time) and writes
  `~/CrashReports/<program>-<seq>-<pid>.txt`, then notifies.
* **Why:** 1.8's dumps are for kernel panics and need a debugger on the
  host; programs are built with frame pointers, so a walk is exact and
  cheap. Programs in the initramfs stay stripped; the symbol files add
  1.7 MB uncompressed. Tail calls (-O2) leave out frames that ended in a
  jump (a GUI app's `main` -> `app_main` -> `ui_run`).

## D-2.4-11: the screen reader writes text; there is no speech synthesizer

* **Choice:** `C_A11Y_WATCH` subscribes a client to `S_A11Y_EVENT`
  (struct m_a11y_event: focus moved to a window, a key went to the focused
  window, a menu item is selected, a notification, the desktop, quit).
  The reader (`user/gui/apps/reader`, Ctrl+Alt+S) asks for the focused
  window's tree after a focus change or key and says the deepest focused
  node as "name, role, value, state". Utterances are lines in
  `~/.speech.log` (and the serial log of test builds).
* **Why:** 1.6's trees already describe every app; push events avoid
  polling. Without a synthesizer (no third-party TTS was added) the text
  stream is the honest output, and what a synthesizer or braille driver
  would consume.

## D-2.4-12: printing sends the file as it is over IPP/1.1 on HTTP

* **Choice:** `lp` sends Print-Job with the document unchanged
  (text/plain for text, else application/octet-stream) to
  `ipp://host[:port]/path`; `lp -s` remembers the printer in `~/.printer`;
  Notes and Code print with Ctrl+P. No ipps://, no job monitoring, no
  rendering (PostScript/PDF) and no printer discovery.
* **Why:** IPP Everywhere printers accept documents and render them; the
  acceptance is byte-identical delivery, checked against an independent
  host-side parser (`tools/ipp_test_server.py`).

## D-2.4-13: apps start with the default signal actions

* **Choice:** the display server spawns apps with SIGINT, SIGTERM, SIGHUP,
  SIGCHLD and SIGPIPE back at SIG_DFL (`posix_spawnattr_setsigdefault`).
* **Why:** init ignores SIGINT/SIGTERM/SIGHUP and the server SIGCHLD and
  SIGPIPE, and ignored signals survive exec: before 2.4 no app could be
  ended with SIGTERM (System Monitor), and an app's children were reaped
  before it could wait for them (Music). Found by the 2.4 tests.

## D-2.4-14: the new apps are APP_OTHER clients kept single-instance by name

* **Choice:** `enum app_id` is unchanged (APP_OTHER = 6 is frozen ABI).
  The server's Apps menu table maps program names to client names
  (Calculator, Code, Mail, Music, Search, Monitor); a launch of a running
  one goes to it as `S_OPEN`. WIN/FOCUS test markers append
  `name= desk= snap=` (existing fields unchanged).
* **Why:** a new app id would move APP_OTHER; client names already arrive
  with C_HELLO.

## D-2.4-15: Music plays through `play`; pause is the mixer's

* **Choice:** Music runs `play FILE` for the current track and starts the
  next when it exits; Space sends the mixer's pause/play (as a headset
  button does, 2.2). WAV only (16-bit PCM, 48 kHz). Three generated tunes
  ship in `/system/share/music` (`tools/sounds.py`).
* **Why:** `play` already streams through the mixer with flow control;
  no new audio code. No decoders for compressed formats were added (no
  pinned third-party decoder in this release).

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

## D-1.2-1: the kernel starts the dynamic linker; the program is mapped, not relocated

* **Choice:** a PIE may carry one `PT_INTERP` (an absolute, NUL-terminated
  path of at most 255 bytes inside the file; `kernel/core/elf.c`, host
  tests `elf/pie_interp`). `load_image` maps such a program at its random
  base without applying any relocation and loads the interpreter, which
  must be a static PIE without `PT_INTERP` that the caller may execute, at
  a second random base that does not overlap the program; the interpreter
  is relocated like any static PIE and entered. `AT_PHDR`, `AT_ENTRY` and
  `AT_BASE` keep describing the program (AT_BASE has meant "the program's
  load bias" on Aurora since 0.9b, unlike System V where it is the
  interpreter's base).
* **Alternatives:** no kernel change (programs as static PIEs whose crt0
  loads libraries); the kernel loading the libraries too.
* **Why:** a few dozen lines in the loader, and everything else (search
  paths, binding, TLS) stays in user space where a bug only hurts one
  process. Keeping AT_BASE's meaning lets the same libc start code serve
  static and dynamic programs. No system call was added.

## D-1.2-2: ld.so is freestanding and copies libraries into each process

* **Choice:** `/system/lib/ld.so` (`user/ld`) uses no libc, only raw system
  calls (open, fstat, mmap, mprotect, munmap, getrandom, write, exit). A
  library file is read through a private file mapping (a copy), its
  segments copied into one fresh anonymous region, read-only segments
  `mprotect`ed to R or R+X before any relocation is applied (relocations
  may only touch writable segments; text relocations are refused). No
  `dlopen`.
* **Alternatives:** page sharing of library text between processes (a
  shared file mapping, or 1.1's /work file-view pages); `dlopen`.
* **Why:** Aurora has no shared file mappings for ordinary files; the
  roadmap's acceptance needs load-time linking only. The cost is that each
  process has its own copy of libc's text: memory use stays what a static
  program's is (see D-1.2-7). `dlopen` would need dynamic TLS; listed as
  a follow-up.

## D-1.2-3: static TLS, and a versioned hand-over from ld.so to the libc

* **Choice:** ld.so lays out every object's TLS block below the thread
  pointer (variant II), the program's first so its local-exec offsets stay
  valid, and resolves `R_X86_64_TPOFF64`. Shared libraries are compiled
  with `-ftls-model=initial-exec`. ld.so writes the layout and the
  preinit/init/fini arrays into the libc's `__aurora_dl`
  (`user/libc/src/dl.h`, `version` 1; fields are only added at the end);
  libc's `__aurora_start` builds every thread's TLS from it and runs the
  constructors. A static program leaves `__aurora_dl` zero and works as
  before.
* **Why:** newlib keeps errno and its reentrancy state in TLS
  (`_REENT_THREAD_LOCAL`), so a shared libc needs working TLS from the
  first instruction; with libraries fixed at start-up, static TLS is
  enough and needs no `__tls_get_addr`. The versioned struct lets ld.so
  and libc.so be updated independently.

## D-1.2-4: ASLR for every object

* **Choice:** the program and ld.so get independent kernel-chosen bases;
  each library gets the kernel's per-exec random mmap base plus a random
  gap of up to 2^16 pages drawn by ld.so from `SYS_GETRANDOM`.
* **Why:** the roadmap asks for ASLR of every loaded library; the gap
  decorrelates libraries from each other without any new kernel interface.

## D-1.2-5: lazy binding by default; LD_BIND_NOW, LD_DEBUG, LD_LIBRARY_PATH

* **Choice:** `JUMP_SLOT`s are bound on first call through
  `_dl_runtime_resolve`, which preserves all argument registers including
  `%xmm0-7`; `LD_BIND_NOW` or `DF_BIND_NOW`/`DF_1_NOW` binds at start-up;
  `LD_DEBUG=libs|bindings|all` reports loads and bindings on stderr;
  `LD_LIBRARY_PATH` precedes `/system/lib` and `/system/ports/lib`.
* **Why:** the roadmap names lazy binding; the debug output is what the
  acceptance tests observe (binding between two markers of the program).
  Aurora has no set-user-ID programs (`issetugid()` is 0), so honouring
  `LD_LIBRARY_PATH` does not open a privilege escalation.

## D-1.2-6: what goes into libc.so, and the deliberately buggy libc

* **Choice:** libc.so is newlib's libc and libm and libaurora, compiled a
  second time position independent. Like the static link (libaurora.a
  before libc.a, first archive member wins), an object is left out when
  libaurora or an earlier newlib object already defines one of its
  symbols, and objects whose references nothing defines (long-double
  complex functions, compiler-rt helpers, ndbm) are left out until nothing
  changes. The result (26 objects) is committed as
  `user/libc/shared-exclude.txt`, which `tools/selfhost/build.mk` uses on
  Aurora (no llvm-nm there) and `tools/build.py` checks. For the
  acceptance test, `libc-bug.so` (test images only) is the same libc with
  `AURORA_LIBC_TEST_BUG`: getline/getdelim lose the character before each
  line's delimiter.
* **Why:** the shared libc must offer what static programs get, and must
  link with `--no-undefined` programs. The bug lives in a separate,
  clearly named test artifact; libc.so and libc.a never contain it.

## D-1.2-7: system programs stay static; the 128 MiB question

* **Choice:** `/system/bin` keeps its static programs; dynamic linking is
  for ports and new programs. `AURORA_DYNAMIC_SYSTEM=1` links every system
  program against libc.so for measurement only.
* **Measured (release build, QEMU TCG, UEFI):** all 109 system programs
  stripped: 16.3 MB static, 5.7 MB dynamic; compressed initramfs 11.52 MB
  static, 6.67 MB dynamic (below the ~7 MiB block Limine found at 128 MiB
  in D-INT-2). The dynamic image boots to the desktop at 256 MiB (10 s,
  every system program dynamically linked). At 128 MiB **neither image
  boots**: in 400 s OVMF starts Limine from the disk and the kernel never
  prints a line, for the 6.67 MB initramfs as for the 11.52 MB one.
* **Why:** shared libraries roughly halve the initramfs, but that alone does
  not bring back 128 MiB: the minimum stays 256 MiB (D-INT-3 unchanged),
  and what else blocks 128 MiB (the kernel image, the boot-time
  allocations, Limine's own placement) was not investigated. Keeping the
  system programs static keeps every 0.9-1.1 test, the pinned 1.0
  binaries' environment and the boot path independent of ld.so; switching
  is a one-line build option once there is a reason (page sharing between
  processes would be one: D-1.2-2).

## D-1.2-8: the ports tree: Portfiles, one make driver, one helper

* **Choice:** `ports/<name>/Portfile` is a make fragment (version, URL,
  SHA-256, source directory, patches, copies, flags, libraries, programs,
  and a test command). `ports/ports.mk` builds any port with GNU make,
  clang and ld.lld and no shell-dependent recipe; `user/bin/port.c`
  verifies the SHA-256 (nothing is extracted from an unverified file),
  extracts gzip'd tar (refusing absolute and `..` names), applies exact
  unified diffs and copies headers. The same driver and helper run on the
  host (`tools/ports.py`, the helper compiled with the host compiler) and
  on Aurora (`/system/bin/port`, GNU make and clang from the 1.1
  toolchain). Distfiles are downloaded on the host into
  `third_party/distfiles` (never committed) and carried to Aurora on a
  disk, where they are verified again. Configure scripts never run:
  configuration headers are written by hand in `ports/<name>/files`.
* **Alternatives:** a package format with binary packages and a database;
  running upstream build systems.
* **Why:** the roadmap asks for a bounded set of build recipes, not a
  package ecosystem; Aurora's shell cannot run autoconf, and hand-written
  file lists are what 1.1 already does for GNU make and zlib.

## D-1.2-9: no new system calls

* **Choice:** 1.2 uses only existing calls (open, fstat, mmap with a private
  file mapping, mprotect, munmap, getrandom, write, exit). The 280-299 range
  reserved for 1.2 stays unused.
* **Why:** everything the dynamic linker needs already existed; the only
  kernel change is in exec (D-1.2-1).

## D-1.2-10: the 1.1 toolchain package, relinked, builds the ports on Aurora

* **Choice:** the Aurora-side ports test uses the toolchain package with
  clang/ld.lld/llvm-ar relinked against the merged sysroot
  (`tools/selfhost/relink_toolchain.py`, from the merge of 1.1); the
  package built by 1.1 crashes at its first instruction on the merged
  kernel (cause found in the final integration, D-INT-12: the package's
  pre-freeze libc). On Aurora 10 ports were built with it,
  every result byte-identical to the host build of the same port.
* **Why:** the roadmap asks for ports built on the OS itself using 1.1's
  toolchain; under TCG building all 27 (sqlite alone takes 15-19 s on the
  16-core host) was not attempted.
