# Testing

Layers: host, smoke, interaction, storage, network, SMP, POSIX, desktop, (0.8) hardware drivers in QEMU and (1.4) power management and its fuzzers. Host tests do not replace guest tests. Every guest suite can run with N virtual CPUs (`AURORA_TEST_SMP=N`), and every guest wait fails on a lock-validator (`LOCKDEP`) report as well as on a panic.

## 1. Host unit tests: `make test`

`tests/host/test_*.c` compile the portable kernel modules (decoders, event
queues, rect math, VFS, ramfs, initramfs parser, path rules, command parser,
text buffer, heap core, page-allocator core, formatter, CRC) with the host C
compiler. They use AddressSanitizer + UndefinedBehaviorSanitizer when the
compiler supports them (llvm-mingw on Windows does).

| Suite | Checks | Covers |
|---|---|---|
| graphics | 42 | clipping incl. negative and near-INT32_MAX rects, framebuffer offsets with odd pitch and 24/32 bpp, overflow, surface size limits |
| input | 3701 | Shift/Caps/Ctrl, E0/E1 sequences, fake shift, ACK bytes vs 0xAA, mouse sign/overflow/resync/timeout, ring wraparound past 2^32 and overflow policy, event coalescing |
| fs | 134 | path normalisation rules, every VFS error code, offsets/gaps/truncate, RO mounts, file/total/handle limits with atomic replace, sorted listings, truncated/corrupted/oversized/traversal archives |
| apps | 101 | quoting/escapes, 200-char and 16-arg limits, text-buffer boundaries and the 16 KiB cap, selection and clipboard (replace, backward selection, all-or-nothing paste), formatter |
| memory | 2951 | heap alignment, coalescing, bounded growth over 1000 cycles, double/invalid/interior frees, limits and overflow; page allocator over a simulated map: unique pages, unaligned regions, invalid and double frees, reclaim, contiguous runs |

| acpi | 62 | RSDP/RSDT/XSDT/FADT/MADT/HPET parsing from synthetic tables: checksums, absurd lengths, zero-length and overlong MADT entries, CPU limit, ISO lookup, BIOS-area scan, damaged `\_S5` |
| acpi_power | 58 | 1.4: decoders of `_BIX`/`_BIF`/`_BST` (types, short packages, out-of-range units and states, >32-bit values, percent with unknown or zero capacity), `_BCL` (sorted, de-duplicated, range), `_PSS` (ordering, zero MHz, too many states), `_PCT` Generic Register Descriptors (truncated, bad length, space, width), string sanitising; uses uACPI objects |
| elf | 30 | every ELF validation error: truncation, class, type, machine, phdr bounds, segment range, overlap, W+X, entry, size |
| net | 122 | IPv4/UDP/TCP/ICMP checksums and parsing, truncated and bad-length packets, DNS query building and answer parsing (compression, loops, CNAME, NXDOMAIN), DHCP options |
| pfs | 61 | format/mount/commit, a simulated power loss after every block write of a commit, torn superblocks, corrupt catalogs, refusing foreign disks, space limits |
| vfs_disk | 89 | the VFS on PFS: create/write/remove/rename persisted across remount, busy and non-empty errors |

Final run: **10/10 suites, 7297 checks, 0 failures** (ASan+UBSan on).

## 2. Real-guest smoke tests: `make smoke`

`tools/smoke_test.py` starts QEMU headless (`-display none`, TCG), captures
COM1 to a file, connects QMP on 127.0.0.1 with an ephemeral port, uses a fresh
temp directory per run and always kills its QEMU process.

| Test | Result |
|---|---|
| boot-uefi-128M | pass |
| boot-uefi-256M | pass (screenshot `desktop.png`) |
| boot-uefi-512M | pass |
| boot-bios-256M | pass |
| panic-diagnostic (panic build) | pass: vector 14, `error_code=…02`, `CR2=0`, kernel RIP, registers; guest still alive, no reset |

Each boot must print all `AURORA_MILESTONE` markers in order. The markers are
emitted after each stage has actually completed, not unconditionally at
start-up. A boot also fails on `AURORA_PANIC`, early QEMU exit or a timeout.

## 3. Guest interaction tests: `make integration`, `make soak`

`tools/interaction_test.py` boots the `test` build (`AURORA_TEST=1` adds `@@…`
serial markers: window geometry/focus, cursor position, clicks, terminal
output lines, Notes load/save with length + CRC-32, VFS results, heap stats).
Input is real: QMP `send-key` / `input-send-event` reach the guest through
QEMU's emulated PS/2 controller. The tests compute click targets from the
reported geometry and wait for observable markers, not fixed sleeps.

Final run: **23/23 pass**, and the soak (240 s, 1050 random actions) passes.
The 0.2+ scenarios cover user programs and faults, memory isolation,
preemption, crash containment, stdin/shell/Ctrl+C, process memory reclaim,
window resizing, clipboard and selection (keyboard and mouse), the Caps Lock
LED, and ACPI power-off (QEMU must exit through S5).
Per-scenario details are in `STATUS.md`. Results are written to
`build/test-results/interaction.json` and `soak.json`, along with serial logs
and screenshots.

Assertions are semantic: for example, a note is checked by comparing the
CRC-32 and length the guest reports with Python's CRC of the typed text. A
screenshot is never treated as a pass on its own.

## 4. Persistent storage: `make storage`

`tools/storage_test.py` boots with a fresh 32 MiB data disk per scenario. It
checks persistence across reboots, that a Notes save survives an immediate
QEMU kill, crash consistency (a guest stress loop writes numbered rounds
while the harness kills QEMU 4 times at random moments; after each kill
every file must be complete and every round the guest reported durable must
be present), that a disk with damaged superblocks is left untouched, and that
Files, Terminal and user programs see the disk state. Result: **5/5**.

## 5. Networking: `make network`

`tools/network_test.py` starts DNS, UDP-echo, TCP-echo and HTTP servers on
the host and drives the guest's programs against them through slirp. Result:
**9/9** (details in [networking.md](networking.md)).

## 6. SMP and ACPI: `make smp`, `make stress`

`tools/smp_test.py` (details in [smp.md](smp.md)): boots at 1, 2, 4 and 8
CPUs and checks every CPU's counters; checks that CPU-bound processes get
user time on all four CPUs; runs the TLB shootdown test with its control;
checks that QMP `system_powerdown` shuts down cleanly with a file that is
intact after reboot; and runs the `-smp 8` stress. Result: **7/7**, plus the
30-minute stress (see `STATUS.md`).

## 7. POSIX userland: `make posix`

`tools/posix_test.py` runs the 0.6 acceptance tests from the Terminal:
`posixtest` (printf/malloc/file I/O/mmap/8 pthreads), a `cat | grep | wc -l
>` pipeline checked against a host-side count, Ctrl+C under `sh`,
`proctest` (segfaulting child via waitpid, exec, posix_spawn, orphans,
pipes, poll, dup), `forktest 1000` (free page baseline), `sigtest`
(register-clobbering handlers, pending signals, EINTR, SA_RESTART),
`permtest` (uid 1000 vs a root 0600 file), VT100 rendering, `rentest`
across a reboot with a data disk, and Lua 5.4.9's test suite (portable
subset, `_U`). Result: **10/10 at -smp 1 and at -smp 4**.

## 8. Desktop: `make desktop`

`tools/desktop_test.py` runs the 0.7 acceptance tests: golden screenshots
(`tests/golden/*.png`: Settings > Appearance with text at 11, 13, 15 and
24 px; Notes at 200x150 and 1600x1000; the save and open dialogs), compared
region by region with `tools/imgdiff.py` (per-channel tolerance 8, at most
0.1 % or 64 pixels may differ); Notes resized 200x150 -> 1600x1000 -> 640x400
at 1920x1200, each size acknowledged by the app (`WIN_ACK ... match=1`) and
no pixel outside the window left different from the empty desktop; a note
saved into a folder made with New Folder, overwrite confirmed, reopened
through the open dialog with the same CRC; text copied in Notes pasted into
the Terminal after Notes exited; US-International dead keys (é, ü) and the
Caps Lock LED; the mouse wheel; 1024x768 -> 800x600 from Settings with four
windows re-laid out (maximized one refitted, resized ones redrawn); killing
Notes; killing the display server (init restarts it, a new Terminal works).

`--update-goldens` rewrites the golden images from the current build; they
are inspected by eye before being committed (D-0.7-9).

## 9. Hardware drivers in QEMU (0.8): `make hardware`

`tools/hardware_test.py` exercises the 0.8 drivers on QEMU's device models.
**These are emulator results only**; no part of Aurora has run on real
hardware (STATUS.md lists those tests as "not run"). Most scenarios boot a
test image from `tools/hwimage.py` with a kernel command line and an
`autorun` script that init runs (D-0.8-10); USB input and the installed
system are driven through the desktop.

| Scenario | What it checks |
|---|---|
| uefi-ovmf-boot | boot through the pinned OVMF; GOP, UEFI memory map, XSDT, desktop |
| panic-log-warm-reboot | `echo panic > /dev/pstore`, QMP `system_reset`; the next boot logs and serves the report (OVMF and SeaBIOS) |
| udp-log-streaming | `netlog=10.0.2.2:PORT`: a host UDP socket receives the log from its first line, every boot milestone, and a line written later; nothing dropped |
| time-hpet-tsc-rtc | HPET present; TSC within 2 % of HPET over 1 s of HPET time; the host's wall clock agrees within 25 %; RTC within 30 s of the host |
| storage-irq-modes | NVMe + AHCI raw writes/reads (mixed sizes, PRP lists) with MSI-X/MSI, `pci=nomsix`, `pci=nomsi`; every completion preceded by its interrupt |
| gpt-partitions | a GPT written by an independent Python writer; partitions and the Aurora `/home`; a damaged primary header falls back to the backup (SeaBIOS boot: OVMF repairs the table itself) |
| e1000e-network | `network_test.py` with `AURORA_TEST_NIC=e1000e` (DHCP, ICMP, DNS, UDP, TCP, HTTP), then MSI-X counters |
| hda-wav-playback | `play` at 100 % and 50 % volume through the mixer; QEMU's wav capture holds every frame bit-exact |
| usb-hid-no-ps2 | `-machine i8042=off`; USB keyboard behind a hub opens the Terminal and types a command; USB mouse moves the cursor and scrolls |
| usb-mass-storage | raw I/O on a usb-storage stick; the host image file holds the written bytes |
| install-and-boot | OVMF boots the live image from usb-storage; `install --yes nvme0`; NVMe boots alone; a file saved to `/home` survives a power cycle |
| libc-tls-regression | stderr as the first stdio use (the 0.6 TLS layout bug) |

`AURORA_TEST_NIC=e1000e` runs any suite on the e1000e model;
`AURORA_OVMF=qemu` uses QEMU's bundled firmware instead of the pinned one.
Results: `build/test-results/hardware.json`.

## 10. Power management (1.4): `make power`

`tools/power_test.py` runs the 1.4 acceptance tests on the `test` build with
S3 enabled in QEMU (`-global PIIX4_PM.disable_s3=0`). **QEMU only**: S3 on
QEMU resets every device and the CPUs and returns through the firmware's
real S3 resume path (OVMF and SeaBIOS), which is what the kernel has to
handle on hardware too, but no laptop firmware, embedded controller or
power meter was involved. Each cycle is driven by real signals: the guest
(`powertest cycles N`) requests S3; the harness waits for QMP's `SUSPEND`
event, sends `system_wakeup`, waits for `WAKEUP` and for the guest's
`@@PT_CYCLE n=K ok=1` (the kernel's cycle counter, the `suspend` and
`resume cycle=K` events and monotonic uptime all checked).

| Scenario | What it checks |
|---|---|
| s3-100-cycles-devices | 100 consecutive cycles with e1000e, NVMe, AHCI, xHCI (USB keyboard + stick), HDA, a virtio data disk; every driver hook ran 100 times without error; USB devices re-enumerated every cycle; afterwards a DHCP exchange (after the last resume), a 60000-byte HTTP fetch (CRC), NVMe/AHCI/USB-stick data written before the cycles read back, HDA playback bit-exact in QEMU's wav capture, a Terminal command typed on the USB keyboard (no i8042, so every key is a USB HID report), 100 mixer notifications |
| s3-virtio-net | 10 cycles on virtio-net + virtio-blk: DHCP, HTTP fetch, files on the data disk |
| s3-seabios | 10 cycles through SeaBIOS's resume path |
| s3-desktop-entry-points | `systemctl suspend`, Terminal `sleep`, Aurora menu > Sleep and Settings > Display > Sleep each suspend; the screen outside the Terminal and menu bar is pixel-identical after resume; PS/2 keyboard and mouse work afterwards |
| battery-lid-button | the test SSDT (`tools/ssdt_power.py`) with QEMU's pc-testdev latch: battery/AC/lid status, level/charge/AC change events, the menu-bar indicator, lid close -> suspend, power button -> suspend (`button=suspend`), `_BCM` read back with `_BQC`, a P-state written through `_PCT` and read back by the host (HMP `i`) |
| gpe-notify | QMP `device_add` raises the PCI hot-plug GPE; the DSDT's `_E01` runs and its Notify arrives in user space |
| idle-residency | idle residency and idle entries (wakeups) per second per CPU over 20 s of an idle desktop, HLT; at -smp 1 also MWAIT (`-cpu max,+monitor`, `idle=mwait`) |

`--cycles N` changes the 100; `--dump-dsdt` saves QEMU's DSDT as a fuzzer
seed. Results: `build/test-results/power-smpN.json`. `AURORA_RESULTS=DIR`
(any suite) puts the results elsewhere, so the -smp 1 and -smp 4 runs can
go at the same time.

## 11. Power fuzzers (1.4): `make fuzz-power`

`tools/fuzz_power.py` builds two host fuzzers with libFuzzer (LLVM 23 on
the Windows host has it) and ASan + UBSan: `aml` runs a fuzzed DSDT through
uACPI and everything the kernel evaluates (namespace load and
initialisation, `\_Sx`, `_PTS`/`_WAK`, `_PRT` and link `_CRS`, battery,
lid, AC, backlight and P-state methods with the kernel's decoders, SCIs and
deferred work), `acpitab` runs the 0.5 table parser over fuzzed "physical
memory". `ci` replays the corpus (`tools/fuzz/corpus/`, including QEMU's
own DSDT and the findings below as regression seeds). Findings so far:

| ID | Target | Bug | Fix |
|---|---|---|---|
| F-1.4-1 | acpitab | the ACPI 2.0 RSDP's extended checksum was computed over the firmware's Length field (up to 64 bytes), past the 36 bytes the caller maps | checksum over 36 bytes (`kernel/drivers/acpi_tables.c`) |
| F-1.4-2 | aml | uACPI 6.1.1: a PkgLength reaching past the method's code (or a block ending after its enclosing block) made `peek_next_op` read past the code buffer, reached through a GPE method | `tools/patches/uacpi-6.1.1.py` (D-1.4-9) |
| F-1.4-3 | aml | uACPI 6.1.1: an Extended Interrupt descriptor in `_CRS` with more interrupts than its length holds made the resource conversion copy past the buffer (reached through the `_PRT` link devices) | `tools/patches/uacpi-6.1.1.py` |

## Manual checks

| Check | Procedure | Observed |
|---|---|---|
| GDB stub | `make debug`, then connect to `tcp:1234` | GDB remote `?` query answered `T05` (stopped) |
| Interactive window | `make run`, click the Terminal icon, type `help`, press Ctrl+Alt+G | not performed in this session (the same image and command pass headless) |
| Visual review | screenshots in `docs/screenshots/` | inspected: no cursor trails, no stale chrome, correct focus colours |

## Not covered

Linux/Docker builds (not executed), real hardware (0.8: every driver ran only on QEMU models; 1.4: no laptop, no watts), kernel stack-overflow
guard page (mapped but not deliberately triggered), and the right mouse
button (not used by any app).
