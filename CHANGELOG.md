# Changelog

All notable changes to Aurora OS. Each release section is copied into that
release's notes by `tools/release_notes.py`, so keep the heading format
`## [VERSION] - DATE`. Evidence for every claim is in `STATUS.md`; all test
results come from QEMU, none from real hardware.

## [Unreleased]

- 2.3 signed system updates: `update check|download|install|status`, a
  signed release feed over HTTPS (release key, replay and downgrade
  protection), boot counting with automatic rollback, Settings > About
  update status (docs/updates.md).

## [0.9.0] - 2026-11-08

The 0.8 drivers merged with the 0.9 hardening, on the local integration
branch `integration-1.6-1.8` together with the 1.0d/e/f/g, 1.3, 1.4, 1.5,
1.6, 1.7 and 1.8 work (each release's details and test evidence are in
`STATUS.md`). All results come from QEMU. The full desktop image needs
256 MiB of memory (was 128 MiB; D-INT-3).

### Added (0.9, hardening)
- Kernel CSPRNG (`random_bytes`, `getrandom`), static PIE user programs with
  ASLR, W^X, SMEP/SMAP/UMIP, stack protector, heap redzones and quarantine,
  kernel UBSan in test builds, resource limits, parser fuzzers, write log
  and crash-consistency checker, TLS client.

### Added (1.3-1.8)
- Accounts, login, su/sudo, sandbox, audit log (1.3); power management with
  uACPI, S3, battery/AC/lid and idle states (1.4); IPv6, TCP options, packet
  filter, listen/accept, Dropbear (1.5); text shaping, CJK, images, IME,
  accessibility, multi-display, audio capture and mixing (1.6); removable
  media, PFS 3 snapshots and quotas, encrypted /home (1.7); tracing and
  profiling (1.8).

### Fixed (integration)
- Kernel-stack page tables are created at boot (fork-1000 page leak); DHCP
  renewal after S3 used a wrong UDP checksum; the test harness no longer
  lets QEMU block on an undrained output pipe.

### Added (1.0d, release engineering)
- Reproducible builds: `-ffile-prefix-map` / `-fdebug-compilation-dir` on every
  compile, forward-slash source paths (so assembly debug info is mapped too),
  `SOURCE_DATE_EPOCH` for FAT timestamps, `AURORA_BUILD_ID` for the kernel's
  build ID, path-independent build stamps.
- `tools/repro_test.py`: two clean builds in different directories, every
  output compared byte for byte.
- `make release` (`tools/build.py release`): versioned QEMU and USB-installer
  images, the kernel with debug info, a deterministic source tarball,
  generated release notes, `SHA256SUMS` and an OpenSSH signature of it.
  `tools/release.py keygen` / `verify`; public key in `release/`.
- `tools/release_test.py`: checks the artifacts (checksums, signature, no
  private key in the tree) and boots both images in QEMU.
- `Dockerfile` pinned by digest (base image, Debian snapshot, LLVM 23.1.5
  tarball); not executed on the Windows development host.
- `CHANGELOG.md`, `KNOWN-ISSUES.md`, `docs/release.md`.

### Added (1.0g, performance baseline)
- `tools/perf_test.py` and the in-guest `bench` program: boot time to the
  desktop, context switch, system-call round trip, PFS file throughput, TCP
  throughput, compositor frame time. QEMU (TCG) baselines in `STATUS.md`.

## [0.8.0] - 2026-11-07

Real-hardware drivers, **tested only on QEMU's device models** (no
reference machine was available).

### Added
- Pinned, hash-verified OVMF (edk2-stable202605-r1) for every UEFI test boot.
- Panic log that survives a warm reboot (`/dev/pstore`), UDP log streaming
  (`netlog=`), serial console.
- PCI MSI-X, MSI and INTx fallback; a block layer; GPT; AHCI; NVMe.
- HPET calibration of the TSC, invariant-TSC check, RTC.
- e1000e (82574L) behind the unchanged 0.4 network stack.
- Intel HDA, `/dev/audio`, a user-space mixer service and a WAV player.
- xHCI with hubs, USB HID keyboard and mouse (report-descriptor parser), USB
  mass storage.
- FAT32 write support and an installer (GPT + FAT32 ESP + Aurora partition).
- `make hardware`: 12 scenarios on QEMU device models.

### Fixed
- C library TLS block sized with the wrong alignment (thread-local variables
  read 8 bytes off in some programs).
- Bootloader-reclaimable memory holding the kernel file was reclaimed.
- e1000e per-queue interrupt causes in MSI-X mode.

## [0.7.0] - 2026-11-07

### Added
- The desktop as user processes: display server, shared-memory surfaces,
  damage, z-order, frame pacing; apps on a client library and toolkit.
- TrueType text (stb_truetype, DejaVu) with a glyph cache and kerning.
- Open and save dialogs, a clipboard service, keymap files (US,
  US-International with dead keys), runtime resolution changes.
- Compressed initramfs (zlib, inflated by the kernel).
- `make desktop` with golden screenshots.

### Fixed
- New tasks loaded FS_BASE and FPU state before taking the BKL (race with
  thread and fork creators).

## [0.6.0] - 2026-11-06

### Added
- POSIX-ish userland: newlib 4.6.0 with Aurora's libc layer, fork with
  copy-on-write, execve, waitpid, posix_spawn, threads and futexes, signals,
  pipes, poll/select, ptys, uid/gid and mode bits, a shell with pipelines.
- Lua 5.4.9 and its test suite (portable subset).

## [0.5.0] - 2026-11-06

### Added
- SMP (up to 16 CPUs), per-CPU data, LAPIC timers, IOAPIC, TLB shootdown.
- ACPI table parsing, power button and S5 power-off.
- Lock-order validator and hold-time watchdog in test builds.

## [0.4.0] - 2026-11-06

### Added
- virtio-net, ARP, IPv4, DHCP, ICMP, UDP, DNS, a TCP client and HTTP/1.1.
- Window resizing, clipboard and text selection, Caps Lock LED, ACPI
  power-off.

## [0.3.0] - 2026-11-06

### Added
- Persistent `/home` on a virtio-blk data disk with a copy-on-write
  filesystem (PFS); delete and rename.

## [0.2.0] - 2026-11-06

### Added
- Ring-3 processes with their own address spaces, preemptive scheduling,
  ELF loading, system-call pointer validation, crash containment.

## [0.1.0] - 2026-11-04

### Added
- Bootable x86-64 kernel (Limine), serial log, panic reports, PS/2 input,
  memory management, a software desktop with Terminal, Files, Notes and
  Settings, a read-only initramfs and a writable `/home`.
