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
| btaudio (2.2) | 34552 | SBC encoder against the Python reference (4 configurations, byte for byte), frame lengths, CRC, 2000 random bit allocations, volume mapping; AVDTP as initiator and acceptor; AVRCP volume and buttons; SDP server and sink records (section 14) |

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

On a host running several QEMUs at once, `AURORA_TCG_TB_MB` caps each
instance's TCG translation-block cache (default 256 MiB instead of QEMU's
1 GiB); it changes only memory use, not behaviour.

## 11. IOMMU (2.0a): `make iommu`

`tools/iommu_test.py` exercises Intel VT-d DMA remapping on QEMU's model
(`-machine q35,kernel-irqchip=split -device
intel-iommu,intremap=on,caching-mode=on`). These are emulator results; no
part of Aurora has run on real hardware. `AURORA_TEST_IOMMU=1` makes any
other suite boot on that machine instead of `pc` (the harness's
`machine_args()`), so the whole suite set runs with the IOMMU on as well as
off.

| Scenario | What it checks |
|---|---|
| dmar-parse | the DMAR table parses; unit stats, domains and a clean (0-fault) boot in `/dev/iommu` |
| iommu-off-baseline | plain q35, no IOMMU: no DMAR, physical addressing, NVMe raw I/O byte-identical (behaviour unchanged) |
| boot-option-off | `iommu=off`: the VT-d model is present but remapping stays off |
| **malicious-driver** | **the 2.0a acceptance test.** The `edu` device, given one grant, is driven to DMA outside it four ways (write/read an ungranted physical page, overrun into the guard page, reuse an unmapped grant). With the IOMMU on, every case leaves memory unchanged and logs a fault with the device's source id; a control run (`iommu=off`) reaches the memory with the same programming, proving the IOMMU is the cause |
| drivers-with-iommu | NVMe + AHCI raw I/O byte-identical with the IOMMU on; per-device domains and grants in `/dev/iommu`; 0 faults during legitimate I/O |

The malicious driver is `kernel/drivers/iommu_attack.c` (test build only),
triggered by `echo attack > /dev/iommu`. Host unit tests added in 2.0a:
`iova`, `iopt`, `dmar` (the portable allocator, page-table builder and DMAR
parser); the DMAR parser also has the `dmar` libFuzzer target.

## 12. Asynchronous I/O rings (2.0d): `make aio`

`tools/aio_test.py` boots the test build and runs `aiotest` scenarios from
the Terminal (design: [async-io.md](async-io.md)). Each scenario prints
`@@AIO_RESULT ... ok=1` or `@@AIO_FAIL` lines naming the failed check; a
panic, lock-validator or UBSan report fails the suite.

| Scenario | What it checks |
|---|---|
| aio-basic | every operation (read/write at offsets and at the descriptor offset, fsync, nop, poll, send/recv, accept, timeout by time and by count, cancel); every error code (EBADF, ring as target EINVAL, ESPIPE, unknown opcode, NOWAIT EAGAIN, ENOTSOCK, EFAULT on buffer and timespec, reserved fields); a `sq_tail` 1000 ahead refused and the ring usable after; `poll()` on the ring; enter/setup argument errors; the per-process ring limit |
| aio-overflow | CQ of 8: 16 completions, 8 in the backlog with the overflow flag and counter, EBUSY at the in-flight bound, 17 drained in submission order |
| aio-threads | 4 threads with their own rings (pipe READ+WRITE in one batch, pwrite+pread) and one shared ring (submitters behind a mutex, a reaper thread waiting in the kernel): every completion exactly once, every result right |
| aio-cancel | 64 parked receives; 32 cancelled one by one, 32 by `CANCEL_ALL`; the ring closed with 32 still parked: global counts back to the baseline, and the parked receives consume nothing afterwards |
| aio-exit-leak | 30 children (exit, SIGKILL, exec in turn), each with 2 rings, 100 parked operations and a thread blocked in `SYS_AIO_ENTER`: system-wide rings and parked operations back to the baseline exactly, free pages within 16, kernel heap within 32 KiB (one leaked round would be 6 pages and ~11 KiB) |
| aio-inherit | not inherited by fork (no descriptor, no mapping: touching it faults), posix_spawn or exec; `sendmsg` with a ring is EINVAL; `dup` works |
| aio-signal | SIGALRM interrupts a wait (EINTR, the RECV stays parked); with SA_RESTART the wait resumes and ends when data arrives |
| aio-garbage | 3000 rounds of random SQEs (half plausible), random `sq_tail`/`cq_head` and kernel-owned header fields, random enter arguments; the process survives and a fresh ring works |
| aio-bench | 20,000 64-byte I/Os to a file and a local socket: plain read/write vs the ring at 32 (and 1/2) per entry; system calls and context switches per I/O; fails unless the ring cuts system calls per I/O to <= 0.1 |

Host suite `aio` (`tests/host/test_aio.c`): the portable ring core
(`kernel/core/aio_ring.c`) with the user library (`<aurora_aio.h>`, compiled
against a simulated `SYS_AIO_ENTER`): layout limits, 2^32 wraparound,
corrupt `sq_tail`/`cq_head` and scribbled kernel-owned fields, the SQE
snapshot, validation, ordered overflow, cancel, a randomized check of the
admission bound (no completion lost or duplicated), and a two-thread run of
the publish/consume protocol (200,000 operations, payload checked on both
sides). `fs` gained `vfs_pread_pwrite`.

The syscall fuzzer (`make syscall-fuzz`) also draws the 2.0d calls
(320-329) and, every eighth iteration, drives each worker's own ring with
garbage SQEs and corrupted indexes under coverage feedback
(`ring_rounds=` in its progress lines).

## 13. Bluetooth (2.1): `make bt`

QEMU has no Bluetooth controller, so `tools/bt_test.py` attaches a
simulated one: `-device qemu-xhci -device usb-redir,chardev=...` with the
chardev connected to `tools/btsim.py`, which speaks the usbredir protocol
and emulates a USB Bluetooth adapter (CSR8510 A10 or MediaTek RZ608
personality) with an LE HID keyboard (Secure Connections, passkey entry),
an LE mouse (legacy Just Works) and a classic HID keyboard (SSP) behind it
(design and decisions: [bluetooth.md](bluetooth.md), D-2.1-9). The
simulator's pairing crypto is a separate pure-Python implementation
(`tools/bt_crypto.py`) checked against the specification's sample data, and
the simulator records any HCI command-credit or ACL-buffer violation by the
host (every scenario that pairs or transfers checks there are none). PS/2
is off (`-machine i8042=off`) and no USB keyboard is attached: every key
reaches the guest over Bluetooth. **These are simulator results, not radio
hardware.**

| Scenario | What it checks |
|---|---|
| sim-crypto | the simulator's AES/CMAC/P-256/SMP functions against FIPS-197, RFC 4493 and the Core spec samples |
| mt7921-firmware | RZ608 personality: chip id over vendor requests, the pinned firmware downloaded with WMT commands, every section byte-identical to the file (checked by the simulator), then HCI up (manufacturer 70) |
| le-pair-and-type | `bt pair` (autorun) pairs the LE keyboard: the guest shows a passkey, "the user" types it on the device, LE Secure Connections authenticated; HOGP discovery; Enter, Ctrl+1 and `echo bt-keyboard-OK` typed over Bluetooth reach the Terminal |
| menubar-battery | the menu bar shows `BT  Keyboard 87%` (read at connect), then 42% after a Battery Level notification |
| mouse-legacy-pair | `bt pair "Aurora Sim Mouse"` typed in the Terminal: legacy Just Works; 12-bit X/Y with report IDs move the cursor; the wheel reaches `/dev/input` |
| l2cap-credit-channel | `bt l2test`: an LE credit-based channel, three 300-byte SDUs segmented to the device's 64-byte MPS, echoed and verified, credits flowing both ways |
| disconnect-reconnect | the keyboard disconnects (sleep), advertises again (wake); the background scan reconnects and re-encrypts; typing works |
| settings-pair-classic | Settings > Bluetooth driven with the Bluetooth keyboard: Scan, select the classic keyboard, Pair; the passkey appears in Settings; SSP, SDP (with continuation states), HID channels; typing with the classic keyboard |
| classic-reconnect | the classic keyboard pages the host, authenticates with the stored link key, opens its HID channels; typing works |
| bond-permissions | `bt checkperm`: the bond file is root 0600 in a root 0700 directory; a child at uid 1000 can neither read it nor create a file there |
| reboot-reconnect | QMP `system_reset`: btd loads 3 bonds from the PFS data disk and all three devices reconnect; typing in a new Terminal |
| kill-btd-recover | `kill -9` of btd typed in the Terminal: no kernel failure, init restarts btd, all devices reconnect, typing works |
| adapter-hang-recovery | the simulated controller stops answering commands: btd's 4 s command timeout, `AURORA_USBRAW_RESET` resets the port, the device re-enumerates, the stack re-initialises, the keyboard reconnects |
| wrong-passkey | `bt forget` removes the bond (and its line in the file); re-pairing with a wrong passkey fails and is logged; the right passkey pairs again |

Host suites (part of `make test`): `btcrypto`, `bthost`, `btpair` (see
bluetooth.md). Fuzz targets (part of `make fuzz`): `bthci`, `btl2cap`,
`btatt`, `btsmp`, `btsdp`, `bthid` (`tools/fuzz/harness/fuzz_bt.c`; seeds
written by `tools/fuzz/bt_seeds.py`). Results: `build/test-results/bt.json`,
the guests' serial logs and the simulator logs under
`build/test-results/bt*/`.

## 14. Bluetooth audio (2.2): `make btaudio`, `make btaudio-long`

`tools/btaudio_test.py` boots the test image with the simulated adapter
(`tools/btsim.py`, as in section 13) and QEMU's `intel-hda` + `hda-duplex`
recorded to a wav file (the "speakers"); PS/2 stays on and the Terminal is
driven with QMP key events. Behind the simulated controller sits
`ClassicAudioSink` ("Aurora Sim Speaker"): a classic A2DP sink (AVDTP
acceptor, one SBC endpoint: 44.1/48 kHz, every mode, bitpool 2..53, media
MTU 895), an AVRCP target with absolute volume and controller for its
buttons, NoInputNoOutput (Just Works). It checks every AVDTP command
against its state and every media packet (RTP version/type, consecutive
sequence numbers, timestamps advancing by the frames sent, SBC sync and
header of every frame, whole frames, size within the MTU) and records each
packet's arrival time; it also queries Aurora's SDP server for the AVRCP
controller record, as real sinks do. **Simulator results, not radio
hardware.**

**Bit-exact criterion.** For every stream the sink receives (START to
SUSPEND), the SBC frames are byte-identical to the reference encode of the
source (`tools/sbc_ref.py`, D-2.2-3, the source zero-padded to the number
of frames received), and the PCM the reference decoder (written from the
specification, independent of both encoders) produces from the received
frames equals, sample for sample, the PCM it produces from the reference
frames. A decoded-versus-source SNR above 30 dB is required as well (a
consistent but wrong encoder would fail it).

| Scenario | What it checks |
|---|---|
| sbc-reference | the reference itself: encode + decode of the 0.8 test sound at 64 dB SNR; a flipped scale-factor bit fails the CRC |
| pair-and-switch | `play -q` says `output=speakers`; `bt pair "Aurora Sim Speaker"` in the Terminal: inquiry (class audio/video), SSP Just Works, SDP (A2DP sink, AVRCP target), AVDTP discover/get-capabilities/set-configuration/open, media channel, AVRCP registration; the mixer switches to the headset by itself; the sink found Aurora's AVRCP controller record |
| wav-bit-exact | `play test.wav` (48000 frames): the received stream passes the bit-exact criterion; silence for 3 s, then SUSPEND |
| volume-both-ways | the device's knob (CHANGED 32/127) sets the system volume to 25 %; `play -m 70` sends SetAbsoluteVolume 89/127; a second knob turn works (re-registration); the device's volume-down button (PASS THROUGH) lowers the system volume by 5 and the device is told |
| media-keys | during `play -t 14 long.wav test.wav`: next skips to the second file, previous restarts it, pause holds the player (2.5 s), play resumes; each key seen by the mixer and the player |
| settings-shows-output | Settings > Bluetooth lists the speaker as connected headphones and shows "Sound output: Aurora Sim Speaker (Bluetooth)"; screenshot |
| fallback-on-drop | the speaker leaves radio range mid-playback (supervision timeout): the mixer falls back to the HDA speakers and the playback continues there (non-silent samples in QEMU's capture) |
| reconnect-after-drop | the speaker returns: btd pages it, link key, encryption, AVDTP, AVRCP again; the mixer switches back; audio reaches the sink |
| user-disconnect | `bt disconnect`: no reconnection for 12 s; `bt connect` reconnects and the output switches back |
| long-playback | (`make btaudio-long`, `--long SECONDS`) one continuous `play -t SECONDS long.wav`: one stream, no gap over 100 ms between consecutive media packets as the simulator received them (host clock), every frame's CRC valid |

Host suite (part of `make test`): `btaudio` (SBC frame lengths and CRC,
the encoder against fnv1a-64 hashes and frame bytes from `sbc_ref.py` for
four configurations, 2000 random bit allocations, the volume mapping,
AVDTP as initiator and as acceptor with rejections and timeouts, AVRCP
absolute volume and buttons, the SDP server with continuation, the sink
record walk). Fuzz targets: `btavdtp`, `btavrcp`, `btsdpsrv`. Results:
`build/test-results/btaudio.json` (`btaudio-long.json`), serial log and
simulator log under `build/test-results/btaudio*/`.

## Manual checks

| Check | Procedure | Observed |
|---|---|---|
| GDB stub | `make debug`, then connect to `tcp:1234` | GDB remote `?` query answered `T05` (stopped) |
| Interactive window | `make run`, click the Terminal icon, type `help`, press Ctrl+Alt+G | not performed in this session (the same image and command pass headless) |
| Visual review | screenshots in `docs/screenshots/` | inspected: no cursor trails, no stale chrome, correct focus colours |

## Not covered

Linux/Docker builds (not executed), real hardware (0.8: every driver ran
only on QEMU models; 2.1 and 2.2: Bluetooth only against the simulator, no real headphones), an actual overflow of an IST stack (its guard page is
checked structurally and by a probing read; a task-stack overflow into its
guard page is a 0.9 self-test), and the right mouse button (not used by any
app).
