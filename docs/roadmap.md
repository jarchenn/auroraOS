# Roadmap

Milestone status, with evidence in `STATUS.md`. "Done" means implemented and
tested in the guest. Partial items list exactly what is missing.

From 0.5 on, the plan is the "OS Roadmap: 0.5 and Beyond" document
(2026-11-06): 0.5 SMP and ACPI, 0.6 POSIX-ish userland, 0.7 desktop
maturity, 0.8 real hardware, 0.9 hardening, 1.0 stable release, then the 1.x
series and 2.0 (isolated drivers and capabilities). Releases go in order; a
release starts only once the previous one's acceptance matrix passes. Design
decisions are recorded in [decisions.md](decisions.md).

## 0.1: Bootable desktop (done)

Limine boot, kernel core, software desktop, four built-in apps, RAM `/home`.

## 0.2: User-process isolation (done, with one item deferred)

* Done: tasks with per-task kernel stacks and TSS.RSP0, preemptive
  round-robin scheduling of user mode on the PIT, ring-3 segments, an
  `int 0x80` syscall table with page-walk pointer validation, per-process page
  tables with a shared higher half, ELF64 validation and loading, a user
  libc, and 15 user programs. Faults kill only the faulting process. Tests
  show that one process cannot read another's memory.
* Deferred: **moving the desktop and apps out of the kernel** into a
  user-space service. This needs IPC and shared surfaces (now planned for
  0.7a). The LAPIC timer and IOAPIC arrived in 0.5.

## 0.3: Persistent storage (done)

A VirtIO block driver with timeouts, and PFS, a shadow-paged copy-on-write
filesystem on a separate data disk, with a commit after every change.
Power-loss tests run in the host tests (a crash after every write) and in
the guest (hard QEMU kills). A damaged disk is never reformatted.

## 0.4: Networking (done, client side)

virtio-net, ARP, IPv4, ICMP, UDP, DHCP, DNS, a TCP client and an HTTP/1.1
`fetch`. Not done: TCP listen/accept, congestion control, fragment
reassembly, IPv6, TLS.

## 0.5: SMP and ACPI (done, with recorded deviations)

See [smp.md](smp.md). Done:
* 0.5a: ACPI table parser (checksums, MADT, FADT, HPET; BIOS-area RSDP
  fallback), with all hard-coded APIC addresses replaced by MADT values.
* 0.5b: per-CPU data through GS with SWAPGS; per-CPU GDT/TSS/IST.
* 0.5c: INIT-SIPI-SIPI AP start-up with timeouts. A CPU that fails is
  skipped.
* 0.5d: ticket spinlocks, IRQ-save variants, a lock-order validator with
  cycle detection, a hold-time watchdog, and a sleeping-with-spinlock check.
* 0.5e: allocator, heap, VMM and scheduler locks; the BKL for everything
  older.
* 0.5f: TLB shootdown IPIs.
* 0.5g: SMP scheduling with reschedule IPIs.
* 0.5h: power button via SCI, FADT reset with fallbacks, panic halts other
  CPUs.

Deviations (see decisions.md): no AML interpreter (D-0.5-1); the BKL still
covers the VFS, network, drivers, desktop and the user page-fault path
(D-0.5-2); one global run queue instead of per-CPU queues (D-0.5-3).
Deferred by the roadmap: NUMA, CPU hotplug, S3, frequency scaling, x2APIC,
kernel preemption.

## 0.6: POSIX-ish userland (done, with recorded deviations)

Details in [userland.md](userland.md); decisions D-0.6-1..6 in
[decisions.md](decisions.md); evidence in `STATUS.md` (`make posix`).

* 0.6a ABI and toolchain: clang for `x86_64-unknown-none-elf`, a sysroot,
  System V initial stack with argc/argv/envp/auxv, TLS through FS base,
  per-thread FPU/SSE state. Done.
* 0.6b C library: newlib 4.6.0 with Aurora's OS layer; `mmap`/`munmap`/
  `mprotect`, `clock_gettime`, process calls, libm. Done.
* 0.6c Process model: native `posix_spawn`, `fork` with copy-on-write,
  `execve`, `waitpid` with exit status, orphans re-parented to init;
  threads + futex, pthreads. Done.
* 0.6d File descriptors: one table for files, directories, pipes, sockets
  and devices; `dup`/`dup2`, close-on-exec, `O_NONBLOCK`, `fcntl` subset,
  `poll` (and `select` in libc). Done.
* 0.6e Pipes and signals: as specified, including the signal frame,
  `sigreturn`, masks and EINTR. Done.
* 0.6f VFS completion: `unlink`, atomic `rename`, `mkdir`/`rmdir`,
  `truncate`, directory iteration, per-process cwd. Done (no symlinks;
  optional in the roadmap).
* 0.6g Permissions: uid/gid on processes, mode bits on files (persisted),
  enforced in open and exec. Done; the session runs as root (D-0.6-5).
* 0.6h Terminal and shell: pty with a line discipline, VT100-subset
  Terminal, a shell with pipelines and redirection, small coreutils. Done
  (original shell and utilities, D-0.6-4).
* Acceptance tests: all nine pass at `-smp 1` and `-smp 4` (`make posix`);
  the Lua test suite is run in its portable subset (`_U`).

Deferred by the roadmap: dynamic linking, shared memory, job control,
multiple terminals, Linux ABI compatibility. Still open from 0.5: user page
faults are resolved under the BKL (D-0.6-6).

## 0.7: Desktop maturity (done)

The 0.2 deferral is resolved first: the desktop leaves the kernel
(D-0.7-1). Then the nine sub-milestones:

* 0.7a compositor rework: shared-memory buffers with attach/commit/release
  (D-0.7-4), local message sockets with descriptor passing (D-0.7-3),
  damage per window, z-order, focus, a separate cursor layer, 16 ms frame
  pacing; scan-out by the kernel (D-0.7-2).
* 0.7b text: stb_truetype + DejaVu, glyph cache per size, linear-light
  blending, kerning, UTF-8, Spleen fallback, measuring and line breaking
  (D-0.7-6).
* 0.7c window management: configure/redraw/acknowledge resize, minimum and
  maximum sizes, maximize/minimize, server-side decorations, Alt+Tab.
* 0.7d toolkit: label, button, field, list, scroll view, menu; event loop,
  timers, descriptor watches.
* 0.7e clipboard in the display server (survives the source app).
* 0.7f open/save dialogs (folders, New Folder, overwrite confirmation).
* 0.7g input: keymap files (US, US-International with dead keys),
  configurable repeat, LEDs, wheel, text events separate from key events.
* 0.7h graphics modes: runtime resolution changes via Bochs DISPI
  (D-0.7-5); windows re-laid out. Integer 2x scaling (optional) not done.
* 0.7i core apps on the toolkit: Notes (editor), Files, Settings (theme,
  resolution, layout, repeat), Terminal (now a `/dev/ptmx` client).

Acceptance: `make desktop` (10 scenarios, golden screenshots in
`tests/golden/`), plus every earlier suite, at `-smp 1` and `-smp 4`.

## 0.8: Real hardware (QEMU part done; nothing run on real hardware)

0.8 is done when the 0.1-0.7 matrix passes on one named reference machine.
**No machine was available**, so that acceptance has not started. Everything
QEMU can model was built and tested there ([hardware.md](hardware.md),
`make hardware`, decisions D-0.8-1..12). USB was finished, so the optional
0.8 / 0.8.1 split at the USB boundary was not needed.

* 0.8a pick the reference machine: **not started, needs the user** (model
  and firmware version go into STATUS.md).
* 0.8b debug path: serial (0.1), UDP log streaming (`netlog=`), panic log
  in reserved RAM read back after a warm reset. Done in QEMU.
* 0.8c UEFI boot: Limine on UEFI; CI boots through a pinned, hash-verified
  OVMF. Done in QEMU.
* 0.8d PCI and storage: MSI-X / MSI / INTx, AHCI, NVMe (admin queue, two
  I/O queue pairs, PRP lists, MSI-X completions), GPT. Done in QEMU. INTx
  routing without `_PRT` is only right for QEMU-like chipsets (D-0.8-3).
* 0.8e USB: xHCI, enumeration, hubs, HID (boot keyboard, report-protocol
  mouse via the descriptor parser), mass storage (bulk-only). Done in QEMU,
  including with no PS/2 controller.
* 0.8f installer: FAT32 writing, GPT + ESP + Aurora partition, Limine
  installed; boots from the installed disk. Done in QEMU (disk images only).
* 0.8g network: e1000e behind the 0.4 stack. Done in QEMU. RTL8168:
  deferred (no QEMU model, D-0.8-12).
* 0.8h audio: HDA codec walk, 48 kHz 16-bit stereo, mixer service, WAV
  playback. Done in QEMU (bit-exact capture).
* 0.8i display and time: GOP framebuffer (as before), HPET, TSC
  calibration and invariant check, RTC. Done in QEMU.

Real-hardware acceptance tests: all "not run (no hardware)"; see STATUS.md.
Deferred by the roadmap: native GPU drivers, Wi-Fi, Bluetooth, laptop power
management, Secure Boot, a second machine.

## 0.9: Hardening (done; merged with 0.8 as 0.9.0)
## 1.4: Power management (QEMU part done; nothing run on a laptop)

Branch `roadmap-1.4` (from `roadmap-0.8`). uACPI 6.1.1 as the AML
interpreter; ACPI S3 with hooks in every driver (xHCI re-enumerates its
devices); battery, AC, lid, power button and backlight through control
methods; MWAIT/HLT idle and HWP/CPPC/`_PSS` frequency scaling; `systemctl`,
Sleep in the menu, Settings and the Terminal. 100 consecutive S3 cycles
with network, USB and audio checked afterwards, at -smp 1 and -smp 4, on
QEMU (`make power`). Not done: an embedded-controller driver, S4, wake
sources, watts on hardware (see [power.md](power.md), D-1.4-1..10).

## 0.9 and later

Turns "it works" into "it holds up". Built on branch `roadmap-0.9`, then
merged with `roadmap-0.8` (branch `merge-0.8-0.9`) as version `0.9.0`.
Evidence and the acceptance matrix are in `STATUS.md`; decisions D-0.9-* in
[decisions.md](decisions.md); the threat model in
[threat-model.md](threat-model.md).

* 0.9a kernel memory protections: NX, W^X kernel sections, SMEP, SMAP
  (`stac`/`clac` only in the copy-to/from-user helpers, enforced by
  `make check`), UMIP, guard pages under every kernel and IST stack,
  `-fstack-protector-strong`, no kernel pointers in user-visible logs.
  Meltdown status is read and logged; KPTI is not needed on the reference
  CPU and is documented (D-0.9-2).
* 0.9b user memory protections: ASLR (stack, heap, mmap, PIE), non-executable
  stacks, W^X by default with a reserved `MAP_JIT` opt-in.
* 0.9c debug-build sanitizers: heap redzones, poison-on-free with a
  quarantine, double-free detection, and a minimal kernel UBSan runtime.
* 0.9d fuzzing: a coverage-guided syscall fuzzer (`-fsanitize-coverage`,
  per-task coverage via `SYS_KCOV`, run in QEMU at `-smp 4`) and host-side
  libFuzzer harnesses for the ELF loader, filesystem-image mount,
  IPv4/TCP/UDP/DHCP/DNS, fonts and a USB HID report-descriptor parser. Every
  finding becomes a regression test; the corpus lives in the repo.
* 0.9e crash consistency: a block-layer write log that replays any prefix of
  writes, and a PFS fsck. 1,000 random cut points each pass fsck, fsynced
  files intact, and no file holding another's data (virtio-blk, and NVMe since the
  0.8 merge).
* 0.9f entropy and time: a ChaCha20/BLAKE2s CSPRNG seeded from
  RDSEED/RDRAND, jitter, interrupt timing and virtio-rng; a blocking
  `getrandom`; separate monotonic and wall clocks with `clock_settime`.
* 0.9g TLS: BearSSL in user space, a CA bundle with an update path, chain and
  hostname validation, HTTPS in `fetch`.
* 0.9h resource limits: per-process memory, fd and process-count limits, and
  an OOM killer that logs and kills instead of panicking.
* 0.9i threat model: [threat-model.md](threat-model.md).

## 1.0d: Release engineering (branch `roadmap-1.0-release`)

* Reproducible builds: done and shown on the Windows host
  (`tools/repro_test.py`, D-1.0-1/2/5): two clean builds in different
  directories are byte-identical, release artifacts included.
* Pinned toolchain: LLVM 23.1.5, Python 3.12.10, zlib 1.3.1 enforced by
  `make release` (D-1.0-3). Container: `Dockerfile` pinned by digest,
  **not run** (no Docker or Podman on the host, D-1.0-4).
* Versioned QEMU and USB-installer images, `SHA256SUMS`, OpenSSH
  signature, generated release notes, `CHANGELOG.md`, `KNOWN-ISSUES.md`:
  done (`make release`, `make release-test`, docs/release.md, D-1.0-6..8).
  The USB image has only been booted in QEMU.

## 1.0g: Performance baseline (branch `roadmap-1.0-release`)

* `tools/perf_test.py` and `user/bin/bench`: boot to desktop, context
  switch, system call, PFS file throughput, TCP throughput, compositor
  frame time (D-1.0-9/10). QEMU (TCG) baselines in STATUS.md; no
  real-hardware numbers.

## 1.0e upgrade and rollback (branch `roadmap-1.0-docs`)

* The installer detects an existing install and upgrades it: only the
  ESP is written, `/home` (the Aurora partition) never; the running
  system becomes generation N+1 and boot-menu entry 1, the previous one
  stays as entry 2. Done in QEMU: `tools/upgrade_test.py`
  upgrade-and-rollback (byte-for-byte user files, B runs, the fallback
  boots A by `default_entry` and by Down + Enter).
* Power-cut safety: ordered writes with an atomic menu switch; 10 QEMU
  kill points and 230 simulated cut points (host `espboot`) all leave a
  bootable disk and a re-run finishes. Real disks that reorder writes
  across a flush: not tested.
* PFS format version: the superblock version is the format version (2);
  version-1 disks migrate forward at mount, newer ones are refused
  untouched (host `pfs`, guest pfs-v1-migration).
* Open: the reference-machine half of the acceptance test ("upgrading
  from the previous candidate keeps every user file") needs real release
  candidates and the machine.

## 1.0f documentation (branch `roadmap-1.0-docs`)

* User guide, developer guide (with the Greeter toolkit example and a
  generated syscall reference that `make test` keeps current),
  supported-hardware list, `SECURITY.md` (contact to be filled in by the
  maintainer), architecture overview. The user guide is executed in QEMU
  (`tools/guide_test.py`).
* Open: following the guide on the reference machine; the interface
  documents of 1.0b (after 0.9's syscall changes).
## 1.8 Observability (branch `roadmap-1.8`)

Built on 0.8 (`integration`), in QEMU only; see
[observability.md](observability.md), D-1.8-1..9 and STATUS.md "1.8".

* Static tracepoints (scheduler, syscalls, IRQs, page faults, block I/O,
  network, compositor frames) into per-CPU lock-free rings; `trace
  record/view`; Chrome trace JSON export. Done.
* NMI sampling profiler (HPET comparator, no PMU on TCG), host-side
  symbols for kernel and user code. Done.
* GDB remote stub on COM2: registers, memory, breakpoints, single step,
  one thread per CPU. Done (tested with LLDB).
* Crash dumps as ELF cores on a GPT partition, loaded by LLDB with symbols
  and backtrace. Done (NVMe only).
## 1.6: Desktop and media (done in QEMU, branch `roadmap-1.6`)

Built on 0.8 (`integration`), alongside 0.9 and 1.0, which are on other
branches. Every item has an automated test (`make media`, STATUS.md "1.6").

* Complex text shaping: HarfBuzz 15.0.0, header-only libc++ (D-1.6-1),
  used for right-to-left, joining, Indic and combining text; Latin keeps
  the 0.7 path (D-1.6-2).
* Right-to-left text: own UAX #9 implementation, all of Unicode's
  BidiCharacterTest.txt passes (D-1.6-4).
* CJK fonts: Noto Sans CJK JP subset to JIS X 0208 at build time (1.5 MB,
  D-1.6-3); font fallback from the DejaVu faces.
* Input-method framework in the display server with a romaji-to-kana
  engine and a dictionary (D-1.6-5).
* Drag and drop through the server (Files to Notes and Images, D-1.6-6).
* PNG and JPEG decoding (stb_image 2.30 behind limits, D-1.6-11) and an
  image viewer, Images.
* Audio input (`/dev/audioin`, `record`) and a test of multi-stream mixing
  (D-1.6-7). QEMU on the dev host has no file-backed audio input, so the
  captured content is the "none" backend's silence.
* Multiple displays: virtio-gpu (modern transport) with several outputs,
  spanned by the compositor (D-1.6-8). Native GPU drivers stay out of reach.
* Accessibility: keyboard access to every core app, a high-contrast theme
  (D-1.6-10), and a role/name tree queryable through the server, printed
  by `a11y` (D-1.6-9).
* Fuzz targets for the new untrusted-input parsers (PNG, JPEG, the font
  loader, D-1.6-13); they led to a validation gate in front of
  stb_truetype (D-1.6-12).

Not done: a screen reader (the tree exists; nothing speaks it), input
methods for Chinese and Korean, Hangul and kanji outside JIS X 0208 in the
font, bidi-aware caret movement in Notes (its grid shows shaped right-to-left
rows, but the caret moves logically), vertical text, display hot-plug and
per-output resolution changes on virtio-gpu.
## 2.0a: IOMMU (done on `roadmap-2.0a`; not yet merged)

First slice of 2.0 (user-space drivers behind an IOMMU with capability
handles). 2.0a adds Intel VT-d DMA remapping and a per-device DMA mapping
API that every kernel driver was converted to use, so that with the IOMMU on
each device can reach only buffers granted to it; the acceptance test is a
malicious driver that is blocked and faulted when it tries to DMA elsewhere.
Design in [iommu.md](iommu.md), decisions D-2.0a-*, evidence in `STATUS.md`
(the "2.0a" section). Later slices (2.0b capability handles, 2.0c user-space
drivers, 2.0d async rings) build on the DMA API. Built from v0.9.0; the S3
save/restore of IOMMU state is left as an integration merge task (D-2.0a-9).

## Later items (from the 0.1 roadmap)

| Item | Status |
|---|---|
| Window resizing | **done**: drag the lower-right grip; an outline shows the new size; since 0.7 apps set their own minimum (Notes 200×150) (`window-resize`) |
| Delete/rename in the VFS | **done**: `vfs_remove` and `vfs_rename`; Terminal `rm` and `mv`; persisted on disk |
| Clipboard | **done** (text): Notes selection with Shift+arrows, mouse drag and double-click; Ctrl+A/C/X/V; Terminal Ctrl+V pastes the first line. Guest-tested, including double-click and drag selection (`clipboard-copy-paste`). Since 0.7 the clipboard is kept by the display server |
| Keyboard LEDs | **done**: Caps Lock LED (`caps-lock-led`); Num Lock and Scroll Lock are not tracked |
| ACPI power-off | **done**: RSDP → RSDT/XSDT → FADT → `\_S5` found by a byte scan of the DSDT (no AML interpreter); Shut Down menu item and `poweroff`; syncs `/home` first (`acpi-poweroff`) |
| Keyboard layouts | not started (US only); planned for 0.7g |
| File dialogs | not started (Notes uses Save As with a name field; Open goes through Files); planned for 0.7f |
| Richer text (proportional, anti-aliased fonts) | not started (Spleen bitmap fonts); planned for 0.7b |
| More graphics modes | not started (uses the mode Limine sets); planned for 0.7h |
| Audio | **done in QEMU (0.8h)**: HDA, mixer service, `play`; not run on real hardware |
| USB HID | **done in QEMU (0.8e)**: xHCI, hubs, keyboard and mouse; not run on real hardware |
| SMP | **done in 0.5** (1–16 CPUs; 1/2/4/8 tested) |
| FPU/SSE in user programs | not started (no FPU state is saved) |

Out of scope as independent research-scale projects: browser engine, package
ecosystem, Apple Silicon port, macOS binary compatibility.
