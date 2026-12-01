# Known issues

Aurora OS 1.0. Sorted at the 1.0 freeze (1.0a, `docs/triage-1.0.md`: every
open item is a must-fix, a known issue or post-1.0; the must-fixes are
fixed or decided). `tools/release_notes.py` copies everything below the
title into each release's notes. Evidence for each item is in `STATUS.md`.

### Not verified (no hardware)
- **Nothing has run on a real machine.** Every driver (MSI-X/MSI, AHCI,
  NVMe, GPT, xHCI/HID/mass storage, e1000e, HDA, HPET, virtio-gpu, ACPI
  power management through uACPI, the installer, pstore, netlog) was tested
  on QEMU device models only. No reference machine has been chosen (0.8a).
  The USB-install-on-the-reference-machine and seven-days-of-daily-use
  release checks are **not run (no hardware)**.
- Laptop features (battery, AC adapter, lid, backlight behind an embedded
  controller), HWP/CPPC frequency control and power draw in watts are not
  run; QEMU has no models for them (a test SSDT stands in).
- The USB installer image has been booted from QEMU's `usb-storage` only.
- The Linux/container build (`Dockerfile`, `tools/setup.sh`) has not been
  executed (no Docker or Podman on the development host); byte-identical
  output between the container and the Windows host is not shown.
- The interactive QEMU window (`make run`) is not exercised by automation.
- The 72-hour soak has not been run on the final tree; the hours that were
  run, and their result, are in `STATUS.md` ("1.0").

### Limits of 1.0
- **The full desktop image needs 256 MiB.** It does not boot in a 128 MiB
  UEFI guest: Limine cannot place the 9.6 MB compressed initramfs below
  OVMF's data (D-INT-3, D-1.0-26); every other memory size boots.

### Signed updates (2.3)
- No update has run on real hardware, and no real feed server exists: the
  release build's feed URL is a placeholder (docs/updates.md).
- A kernel that fails before the disk drivers start is not counted by the
  boot counter; choosing "(previous)" in the boot menu is then manual.
- The watchdog restart of a trial boot that hangs without a panic (900 s)
  is implemented but not exercised by a test.
- A download cut by a power loss starts that file again (only a broken
  connection resumes); `update check` must be run again after a restart.

### Desktop and apps (2.4)
- The screen reader has no voice: it writes what it would say to
  `~/.speech.log` (D-2.4-11).
- Mail: implicit TLS only (no STARTTLS), INBOX only, plain-text bodies (no
  MIME decoding of attachments or encoded headers), the password is in
  `~/.mailrc` (mode 0600); the window waits while the server answers.
- Printing sends files unchanged (the printer renders them); no ipps://,
  no printer discovery, no job status.
- Search matches file names only; Code and Notes hold at most 16 KiB.
- Only the new apps, the menu bar, the notification centre and Files are
  translated (German); dates are UTC.
- Browsing a snapshot needs root to mount it (as in 1.7).
- Music plays 16-bit 48 kHz WAV only; pause is the mixer's (all sounds).

### Found by the 1.0g baseline
- The guest's `CLOCK_MONOTONIC` counts PIT interrupts and runs slow when
  interrupts are lost: under QEMU TCG it advanced at 0.27x the host clock
  during the benchmark runs. Timeouts and sleeps stretch accordingly.
- A pipe ping-pong between two processes costs 12 kernel context switches
  per round trip (1 per `sched_yield`), about 109 us per switch in QEMU.

### Limitations
- Most kernel code runs under a big kernel lock (system calls, VFS, PFS,
  network stack, drivers); user page faults are resolved under it; one
  global run queue.
- PFS keeps each file in one extent: 64 KiB per file in `/home` and
  `/tmp`, 512 catalog entries; the whole catalog is rewritten on every
  commit. Without a data disk `/home` is in RAM and resets on restart.
- No job control (stop signals are ignored), no hard or symbolic links, no
  dynamic linking. The Lua test suite passes in its portable subset (`_U`).
- Software rendering; apps are single-instance; dialogs are sheets; no 2x
  scaling; two keyboard layouts; a Japanese kana input method only; no
  screen reader (the accessibility tree has no consumer yet); the caret in
  right-to-left text moves logically.
- Accounts: no screen lock, no user switching, no groups beyond each
  user's private group, no set-user-ID programs. Test builds log in as root
  automatically.
- Networking: no SSH server (Dropbear is the client), no DHCPv6 or MLD, no
  Wi-Fi or Bluetooth.
- Removable media: FAT32 and exFAT read-write, ext2 read-only; no FAT12/16,
  NTFS or ext3/4. exFAT and ext2 interoperability is shown against Aurora's
  own independent Python implementations only, FAT32 also against pyfatfs.
- No KPTI (the reference CPU's Meltdown status is unknown) and no kernel
  ASLR.
- RTL8168 is not supported. INTx routing behind PCI bridges, ECAM,
  NVMe/AHCI error recovery, USB endpoint-halt recovery and hub-port hot-plug
  are not implemented.

### Found by measurement
- **At most 8,192 memory mappings per process** (`UVM_MAX_VMAS`). Past
  that, `mmap` and an `mprotect`/`munmap` that would split a mapping fail
  with `ENOMEM`. Was 64 in 1.0 (K-28, found by the syscall fuzzer, 1.0
  triage T-17); 1.1's region list grows on demand, and since the final
  integration (D-INT-10) posixtest maps 200 separate regions.
- The guest's `CLOCK_MONOTONIC` counts PIT interrupts and runs slow when
  interrupts are lost: under QEMU TCG it advanced at 0.27x the host clock.
  Timeouts and sleeps stretch accordingly; 1.0 keeps this clock (D-1.0-30).
- A pipe ping-pong between two processes costs 12 kernel context switches
  per round trip (about 109 us per switch in QEMU).
- The kernel heap gives back only its free top (1.0a, D-1.0-25): memory
  freed in the middle of the heap is reused but not returned to the page
  allocator, so a fragmented peak keeps some pages.

### Intermittent under heavy host load (each passed when re-run)
- Lock holds of 200 ms-2 s are logged as `lockdep: long hold` under a
  loaded emulator: measured, the work under the lock takes about 1.5 ms and
  the rest is the vCPU not running (D-1.0-31). One page fewer after
  `fork-1000` at -smp 4 (1.8 run); `nvme: command timed out` in `storage-irq-modes` with
  `pci=nomsix` (1.5); `hda-wav-playback` frame mismatches at -smp 4 (1.4);
  `usb-hid-no-ps2` at -smp 4 (0.9.0); the Welcome/Terminal focus race in
  `boot-smp-2` (1.3). The most likely common cause is vCPUs descheduled by
  the overloaded host; none is proven.
- QEMU's i8042 buffers 16 bytes: input injected faster than that is lost by
  the emulator; the test harness paces its input.

### Not covered by tests
- The 24-hour syscall-fuzzer run (30 minutes ran on the merged kernel); the
  parser fuzzers ran for minutes. The GDB stub was tested with LLDB only.
- The FADT reset register (QEMU has none); an overflow of an IST stack.
- Recorded audio content (QEMU has no file-backed input on this host).
- Bitmap-font fallback, Alt+Tab, the scroll-view widget, key-repeat timing,
  keyboard LEDs over USB, NVMe namespaces other than 1, AHCI ATAPI,
  interrupt delivery to CPUs other than the boot CPU, the right mouse
  button.
- An upgrade from a disk installed by 0.8 (host-tested only).
