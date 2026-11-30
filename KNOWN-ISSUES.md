# Known issues

Seeded (1.0d) from the "Known limitations", "Not verified" and **not done**
rows of `STATUS.md` as of 0.8. `tools/release_notes.py` copies everything
below the title into each release's notes. 1.0a (freeze and triage) has not
been done: nothing here is yet sorted into must-fix, known issue or
post-1.0.

### Not verified
- **Real hardware: nothing has run on a real machine.** Every 0.8 driver
  (MSI-X/MSI, AHCI, NVMe, GPT, xHCI/HID/mass storage, e1000e, HDA, HPET,
  installer, pstore, netlog) was tested on QEMU device models only. No
  reference machine has been chosen (0.8a).
- The USB installer image has been booted from QEMU's `usb-storage` model
  only.
- The Linux/container build (`Dockerfile`, `tools/setup.sh`) has not been
  executed: the development host has no Docker or Podman. Byte-identical
  output between the container and the Windows host is not shown.
- The interactive QEMU window (`make run`) is not exercised by automation.
- Kernel stack guard pages are mapped, but no test triggers an overflow.

### Signed updates (2.3)
- No update has run on real hardware, and no real feed server exists: the
  release build's feed URL is a placeholder (docs/updates.md).
- A kernel that fails before the disk drivers start is not counted by the
  boot counter; choosing "(previous)" in the boot menu is then manual.
- The watchdog restart of a trial boot that hangs without a panic (900 s)
  is implemented but not exercised by a test.
- A download cut by a power loss starts that file again (only a broken
  connection resumes); `update check` must be run again after a restart.

### Found by the 1.0g baseline
- The guest's `CLOCK_MONOTONIC` counts PIT interrupts and runs slow when
  interrupts are lost: under QEMU TCG it advanced at 0.27x the host clock
  during the benchmark runs. Timeouts and sleeps stretch accordingly.
- A pipe ping-pong between two processes costs 12 kernel context switches
  per round trip (1 per `sched_yield`), about 109 us per switch in QEMU.

### Limitations
- Most kernel code runs under a big kernel lock (system calls, VFS, PFS,
  network stack, drivers); user page faults are resolved under it. No AML
  interpreter (`\_S5` is found by a byte scan); one global run queue.
- The FADT reset register path is implemented but untested (QEMU does not
  advertise one); reboot uses the 8042.
- TCP is a client only: no listen/accept, no congestion control. No TLS, no
  IPv6.
- PFS keeps each file in one extent: 64 KiB per file in `/home` and `/tmp`,
  512 catalog entries; the whole catalog is rewritten on every commit.
- Crash consistency is shown for QEMU process kills with `cache=writeback`;
  disks that reorder writes across a FLUSH are not covered.
- The desktop renders in software on one monitor; Latin text without
  shaping, right-to-left or an input method; apps are single-instance;
  dialogs are sheets. No 2x scaling. Two keyboard layouts.
- No job control (stop signals are ignored), no symlinks or hard links, no
  dynamic linking. The desktop session runs as root; there is no login.
- The Lua test suite passes in its portable subset (`_U`) only.
- Without a data disk `/home` is in RAM and resets on restart.
- RTL8168 is not supported (no QEMU model to test against). INTx routing via
  `_PRT`, ECAM, NVMe/AHCI error recovery, USB endpoint-halt recovery and
  hub-port hot-plug are not implemented.

### Not covered by tests
- Bitmap-font fallback, Alt+Tab, the scroll-view widget, key-repeat timing.
- Keyboard LEDs over USB, NVMe namespaces other than 1, AHCI ATAPI,
  interrupt delivery to CPUs other than the boot CPU.
- The right mouse button (no app uses it).
