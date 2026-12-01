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
- 2.0b capability handles (calls 300-310, ABI 1.2, docs/capabilities.md)
  and 2.0c user-space drivers (calls 311-315, ABI 1.3, docs/drivers.md):
  NVMe is served by the `nvmed` process by default; virtio-net stays in the
  kernel unless the boot option `netdrv=user` (D-INT-9); `drivers=kernel`
  keeps every driver in the kernel.
- 2.4 desktop and apps: four virtual desktops, window snapping and tiling,
  a notification centre; file-change notifications (`/dev/fsevents`) and
  systemwide file search (Search window, `indexd`); previews and snapshot
  browsing in Files; new apps Calculator, System Monitor, Music, Code
  (syntax colours) and Mail (IMAP/SMTP over TLS); Terminal tabs; printing
  over IPP (`lp`, Ctrl+P); German translation and locale-aware numbers and
  dates; a crash reporter (`/dev/crashlog`, symbolized backtraces); a
  screen reader (text output, no speech synthesizer). Apps now start with
  default signal actions (SIGTERM could not end an app before).
- SSH server: Dropbear 2026.94 as `/system/bin/dropbear` under the `sshd`
  service (off by default; `systemctl enable|disable|restart ssh`),
  password logins checked by the kernel, Ed25519/ECDSA host keys, `scp`,
  `tty`, `stty`, `ps` (docs/ssh.md).
- 1.1 self-hosting: Aurora builds its own kernel and release image
  byte-identical to the host build (`make selfhost`), `/work` file system,
  GNU make, tar, a git client, the `abt` build tool (docs/self-hosting.md).
- 1.2 shared libraries and ports: a dynamic linker (`/system/lib/ld.so`),
  a shared libc (`/system/lib/libc.so`) with lazy binding and ASLR, and a
  ports tree of 27 packages (`tools/ports.py`, `port`; docs/ports.md).

### Fixed
- A process can hold 8,192 memory mappings (was 64, 1.0 known issue K-28).
- drvsup starts the user-space drivers with default signal actions.
- Both kernel heaps give their free top back (the 1.0 trim covered one).
- A user-space driver can no longer take its device back while the system
  suspends (the NVMe controller then failed to resume).
- The search service keeps its key across logins (it rewrote ~/.searchkey).
- `update download` resuming a partial file no longer needs room for both
  copies on the boot partition.
- The syscall fuzzer no longer kills itself (all setup before any fuzz
  call, `setrlimit` masked), and its harness fails the run when the fuzzer
  exits or prints no progress for 180 s (1.0 triage T-17).

## [1.0.0-rc2] - 2026-11-30

Second release candidate: 1.0-rc1 plus the fixes its suite matrix and the
other release work found. Interfaces unchanged (ABI 1.0, protocol 1.0).

### Fixed (after 1.0-rc1)
- S3: the BSP could start suspend while an AP was still flushing its caches
  (`smp_park_aps` waited for the park request to be taken, not for the AP
  to be parked; power at -smp 4, "aps=3 parked=2"; T-14, D-1.0-29).
- `bench settle` waited 120 guest-seconds for Welcome in release images,
  which show the login screen (network2 `tcp-throughput` at -smp 4).
- Lock holds of 200 ms-2 s under a loaded emulator are logged as warnings,
  not lock-validator failures: the work under the lock was measured at about
  1.5 ms (T-15, D-1.0-31). Test builds log heap growths of 256 KiB or more.

### Decided
- `CLOCK_MONOTONIC` stays tick-based in 1.0 (T-16, D-1.0-30).

## [1.0.0-rc1] - 2026-11-08

First release candidate of Aurora 1.0: the integrated tree (0.8, 0.9,
1.0d-g, 1.3, 1.4, 1.5, 1.6, 1.7, 1.8) with its interfaces frozen. All
results come from QEMU; nothing has run on real hardware (KNOWN-ISSUES.md).

### Frozen (1.0b)
- The system-call ABI, version 1.0 (`AURORA_ABI_VERSION`, reported in
  `sysinfo.abi_version` and the new auxiliary-vector entry 64), the device
  interfaces, the display-server protocol 1.0 and the audio protocol 1,
  and the on-disk formats (PFS 3, crypt header 1, ESP layout 1, accounts,
  audit log): `docs/abi/`. 1.x may only add; 2.0 breaks only through a
  compatibility layer.
- `tests/abi/abi-1.0.h` and `proto-1.0.h`: every structure layout, call
  number, errno value and constant, compiled as static asserts into the
  kernel, libc, the display code and the host tests.

### Changed (interfaces, before freezing them; `docs/abi/changes-1.0.md`)
- `spare` words at the end of extensible structures (zeroed on output,
  required zero on input); explicit `pad` fields where there was implicit
  padding (`aurora_spawn`, `aurora_netinfo`).
- Descriptor-creating calls and `dup3` refuse unknown flags (`EINVAL`).
- Every display-protocol message carries the protocol version in its
  header (`PROTO_VERSION` 0x100); every audio-protocol message a version
  byte. Receivers drop other major versions.

### Added
- `make conformance` (1.0c): `abitest` issues all 120 system calls and
  every protocol message against a booted guest; binaries pinned at the
  freeze (`tests/pinned-1.0/`, SHA-256 listed, carried unchanged by test
  images under `/system/bin/pinned-1.0/`) run
  against every later build.
- `make soak-long` (1.0h): the scripted release soak at -smp 4 (workload
  cycles, free memory back to its baseline, an idle check).
- `docs/triage-1.0.md` (1.0a): every open issue sorted into must-fix,
  known issue and post-1.0.

### Fixed
- The kernel heap now gives its free top back to the page allocator
  (after a task is reaped and once a second while idle); before, a burst of
  large buffers kept its pages for good and free memory never returned to
  its baseline (found by the soak).
- `dup3` with an invalid flag duplicated the descriptor anyway.
- The test harness re-read the whole serial log on every poll, which made
  multi-hour runs impossible.

### Known issues
- The full image needs 256 MiB; the 128 MiB UEFI boot fails (D-INT-3,
  D-1.0-26). See KNOWN-ISSUES.md for the complete list.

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
