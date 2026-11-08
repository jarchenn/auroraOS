# Testing

Layers: host, smoke, interaction, storage, network, SMP, POSIX, desktop and (0.8) hardware drivers in QEMU. Host tests do not replace guest tests. Every guest suite can run with N virtual CPUs (`AURORA_TEST_SMP=N`), and every guest wait fails on a lock-validator (`LOCKDEP`) report as well as on a panic.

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
| storage-irq-modes | NVMe + AHCI raw writes/reads (mixed sizes, PRP lists) with MSI-X/MSI, `pci=nomsix`, `pci=nomsi`; every completion preceded by its interrupt; `AURORA_BLK_FLUSH` reached the NVMe device as an NVM Flush (since 0.9.0) |
| gpt-partitions | a GPT written by an independent Python writer; partitions and the Aurora `/home`; a damaged primary header falls back to the backup (SeaBIOS boot: OVMF repairs the table itself) |
| e1000e-network | `network_test.py` with `AURORA_TEST_NIC=e1000e` (DHCP, ICMP, DNS, UDP, TCP, HTTP), then MSI-X counters |
| hda-wav-playback | `play` at 100 % and 50 % volume through the mixer; QEMU's wav capture holds every frame bit-exact |
| usb-hid-no-ps2 | `-machine i8042=off`; USB keyboard behind a hub opens the Terminal and types a command; USB mouse moves the cursor and scrolls |
| usb-mass-storage | raw I/O on a usb-storage stick; the host image file holds the written bytes |
| install-and-boot | OVMF boots the live image from usb-storage; `install --yes nvme0`; NVMe boots alone; a file saved to `/home` survives a power cycle |
| libc-tls-regression | stderr as the first stdio use (the 0.6 TLS layout bug); since 0.9.0 also `tlsalign`: a 64-aligned TLS segment in the main thread and a second thread, run twice (two PIE load biases) |

`AURORA_TEST_NIC=e1000e` runs any suite on the e1000e model;
`AURORA_OVMF=qemu` uses QEMU's bundled firmware instead of the pinned one.
Results: `build/test-results/hardware.json`.

## 10. Hardening (0.9): `make hardening`, `make crashcheck`, `make tls`, `make fuzz`, `make syscall-fuzz`

0.9 adds these suites. Every guest wait also fails on a `UBSAN:` report, in
addition to `AURORA_PANIC` and `LOCKDEP:`.

* **`make hardening`** (`tools/hardening_test.py`): the hardening status
  (NX/SMEP/SMAP/UMIP/WP/canary/guards on), 15 self-tests that fault or are
  reported exactly as expected (executing a data/stack/heap page, the kernel
  writing its own text/rodata, the kernel touching user memory outside the
  copy helpers (SMAP) and jumping to user code (SMEP), a kernel stack
  overflow hitting its guard page, the stack canary, heap overflow /
  use-after-free / double-free, and a UBSan report), two runs of one program
  getting different stack/heap/mmap/code bases (ASLR), `getrandom` blocking
  until seeded (a test op forgets the seed: a non-blocking call gets EAGAIN,
  a blocking call waits for interrupt entropy, then 1000 calls succeed), W^X (`PROT_WRITE|PROT_EXEC` and `MAP_JIT` refused), a
  non-root fork bomb hitting `RLIMIT_NPROC` while the desktop stays
  responsive, and the OOM killer killing a hog without a panic.
* **`make crashcheck`** (`tools/crashcheck.py`): boots the test build with
  the block-layer write log on QEMU's debug console, runs `crashgen` (writes
  + fsync + marks), then rebuilds the disk at 1,000 random cut points and
  checks that `pfs_fsck` is clean, every fsynced file is intact, and no
  file holds another's data. It runs twice: `--device virtio` (virtio-blk
  data disk) and `--device nvme` (0.9.0: `/home` on an NVMe GPT partition
  through the 0.8 block layer; QEMU's NVMe trace must show the same sequence
  of writes and FLUSH commands as the write log). Every cut point is checked
  under two power-loss models: the ordered prefix of writes, and a volatile
  write cache (writes after the last completed FLUSH survive only as a
  random subset in random order).
* **`make tls`** (`tools/tls_test.py`): a local server with an expired, a
  self-signed and a wrong-hostname certificate is rejected each time; a
  public HTTPS fetch (example.com) succeeds with full chain + hostname
  validation. Needs `openssl` on the host.
* **`make fuzz`** / **`make fuzz-run`** (`tools/fuzz_build.py`): the
  host-side parser fuzzers (libFuzzer, or a deterministic mutation driver if
  libFuzzer is absent) for the ELF loader, PFS image mount,
  IPv4/UDP/TCP/DNS/DHCP and fonts, and (0.9.0, the 0.8 parsers) USB HID
  report descriptors (`hid`, 0.8's parser plus field extraction), GPT
  (`gpt`), FAT32 (`fat32`: mount, lookup, read, mkdir, write, sync on a
  damaged volume), USB configuration/string/hub descriptors (`usbdesc`) and
  WAV headers (`wav`). `ci` replays the repo corpus (regression); `run`
  fuzzes for a while.
* **`make syscall-fuzz`** (`tools/syscall_fuzz.py`): the coverage-guided
  syscall fuzzer in QEMU at `-smp 4`. The fuzz kernel adds
  `-fsanitize-coverage=trace-pc`; `init` runs `sysfuzz` (4 worker threads,
  per-task coverage via `SYS_KCOV`) instead of the desktop. `SECONDS=86400`
  is the 24-hour acceptance run. A kernel panic, lock-validator or UBSan
  report is a finding.

Host unit tests added in 0.9: `random` (ChaCha20/BLAKE2s vs. the RFC
vectors), `font` (the TrueType sanity check), heap-debug cases in `memory`,
and the static-PIE relocation cases in `elf`. Added in 0.9.0 (the merge):
`usbdesc`, and the FAT32 fuzz-finding regressions in `fat32`.

`tools/run_suites.py --smp N suite...` runs guest suites in a row (including
`crashcheck-virtio` and `crashcheck-nvme`); with `AURORA_TEST_RESULTS=DIR`
two runs at different CPU counts can go side by side without sharing logs,
disks or JSON results.

## 11. Self-hosting (1.1): `make selfhost`, `make selfhost-host`, `make selfhost-compiler`, `make vcs`

| Command | What it checks |
|---|---|
| `make selfhost-host` (`tools/selfhost_test.py --host`) | `tools/selfhost/build.mk` run with GNU make on the host in a copy of the tree (with only the third-party parts the guest gets) produces the same kernel.elf, initramfs.img, aurora.img and every program as `tools/build.py` (SHA-256 per file). Minutes; no QEMU |
| `make selfhost` (`tools/selfhost_test.py`) | the same build inside Aurora: the release image boots with an autorun script, unpacks the tree, third-party sources and the Aurora toolchain from a raw NVMe disk into `/work`, runs `make -j4` (default `-smp 4 -m 4G`), writes the outputs back; every file is compared with the host build. `--target kernel` for a quick run |
| `make selfhost-compiler` (`--compiler`) | on Aurora, the cross-built clang compiles and links llvm-tblgen and `--sample N` (default 120) of clang's objects with the host's exact commands; objects, the program, and a tablegen output of the rebuilt llvm-tblgen are compared with the host's. `make selfhost-clang` (`--sample 0`): all of `bin/clang` (2,363 objects, 96 libraries, the link), and the clang built on Aurora is compared with the clang that built it; `--resume DISK` continues a stopped run |
| `make vcs` (`tools/vcs_test.py`) | the git client clones from `git http-backend` (smart HTTP, a delta pack), shows log/status/diff, commits; a fresh repository gets two commits; the host's git runs `fsck --strict` and checks history, content, modes |

The toolchain must exist first: `python tools/toolchain.py all` (about an
hour on 12 host cores; needs ~6 GB of disk). Results go to
`build/test-results/selfhost*.json` and `vcs.json`.

`make test` includes `workfs_large_files_holes_and_many_entries` (a 5 MiB
file in odd-sized writes, holes and truncation, 2,000 entries in one
directory, the loader's whole-file view, rename across mounts).

## Manual checks

| Check | Procedure | Observed |
|---|---|---|
| GDB stub | `make debug`, then connect to `tcp:1234` | GDB remote `?` query answered `T05` (stopped) |
| Interactive window | `make run`, click the Terminal icon, type `help`, press Ctrl+Alt+G | not performed in this session (the same image and command pass headless) |
| Visual review | screenshots in `docs/screenshots/` | inspected: no cursor trails, no stale chrome, correct focus colours |

## Not covered

Linux/Docker builds (not executed), real hardware (0.8: every driver ran
only on QEMU models), an actual overflow of an IST stack (its guard page is
checked structurally and by a probing read; a task-stack overflow into its
guard page is a 0.9 self-test), and the right mouse button (not used by any
app).
