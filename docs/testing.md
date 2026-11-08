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
| pfs | 89 | format/mount/commit, a simulated power loss after every block write of a commit, torn superblocks, corrupt catalogs, refusing foreign disks, space limits; 1.0e: format versions (a hand-built 0.3-era disk and a 0.6-era disk mount as version 1 and commit as 2; a newer version in either slot is refused with no write) |
| vfs_disk | 89 | the VFS on PFS: create/write/remove/rename persisted across remount, busy and non-empty errors |
| espboot | 3628 | 1.0e: boot-menu parse/render (incl. the 0.8 menu, damaged and foreign menus), fresh install, three upgrades in a row (two generations kept, no lost clusters), upgrade from the 0.8 layout, refusal without a menu or with missing files, atomic replace with a cut after every write, and a full upgrade with a power cut after **every** sector write (230 cut points): the ESP mounts, every menu entry's files are complete and of the version it names, a re-run finishes without lost clusters |
| syscall-reference | - | 1.0f: `tools/gen_syscall_ref.py --check`: `docs/syscalls.md` matches the ABI header, the dispatcher and the libc |
| crypt | 67 | 1.7: AES-128/192/256 (FIPS-197), XTS-AES (IEEE 1619 vectors 1 and 2, 4 KiB round trips), BLAKE2b (RFC 7693), Argon2id (RFC 9106 5.3); the encrypted volume: wrong/empty passphrase refused, no plaintext, PFS name or magic in the raw blocks, one damaged header copy tolerated, both refused, KDF parameter bounds |
| media | 841 | 1.7: FAT32 and exFAT through `fs/mediafs.h`: UTF-8 long names with spaces, mkdir/rmdir, rename, move across directories, case-only rename, refusal of renames into a subdirectory of itself, a directory past one cluster, replace smaller/larger, timestamps, remount, no lost clusters (FAT32), bitmap accounting (exFAT), boot-checksum refusal; UTF-8/UTF-16 conversion edge cases; ext2 from a minimal independent writer (indirect blocks, symlink hidden, read-only, extents refused) |
| media-fuzz | 7 | 1.7: mutation fuzzing of the FAT32, exFAT and ext2 parsers under ASan+UBSan, 1500 mutants each per run (`FUZZ_ITERS`; a 100,000-mutant run per file system found nothing), plus random garbage with plausible signatures (D-1.7-13) |
| vfs_media | 117 | 1.7: a FAT32 stick through the VFS (`/media`), `EEXIST` for case variants, `EXDEV`, eject `EBUSY`, hot-unplug with an open dirty file (`EIO`, freed on close, remount); quotas (exact limit, `EDQUOT`, refusal leaves the file unchanged, persistence, removal); snapshots (create, mount read-only, `EBUSY` delete while open, restore with mode/owner after a reboot, fsck clean) |
| pfs (1.7 additions) | +237 | snapshots (disk filled after a delete: snapshot data never reused; remount; restore; delete frees blocks), a power cut after every write of snapshot create and delete, quota table persistence, format 2 -> 3, a damaged aux table falls back; 0.9's `fsck_detects_damage` |
| gpt (1.7 additions) | +12 | MBR tables: entries, bounds, overlaps, boot code, superfloppy FAT32, protective MBR |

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
| hda-wav-playback | `play` at 100 % and 50 % volume through the mixer; QEMU's wav capture holds every frame bit-exact and in order. Under host load (integration, 1.0) QEMU's hda-codec can drop whole 2048-frame blocks (traced with `-trace hda_audio_overrun`) and a starved guest plays underrun silence (counted in `/dev/hwinfo`); the test allows exactly those and nothing else: no foreign frame, no gap that is not a traced QEMU block or a counted guest underrun |
| usb-hid-no-ps2 | `-machine i8042=off`; USB keyboard behind a hub opens the Terminal and types a command; USB mouse moves the cursor and scrolls |
| usb-mass-storage | raw I/O on a usb-storage stick; the host image file holds the written bytes |
| install-and-boot | OVMF boots the live image from usb-storage; `install --yes nvme0`; NVMe boots alone; a file saved to `/home` survives a power cycle |
| libc-tls-regression | stderr as the first stdio use (the 0.6 TLS layout bug) |

`AURORA_TEST_NIC=e1000e` runs any suite on the e1000e model;
`AURORA_OVMF=qemu` uses QEMU's bundled firmware instead of the pinned one.
Results: `build/test-results/hardware.json`.

## 9b. Storage expansion (1.7): `make storage2` (`tools/storage2_test.py`)

Emulator results (QEMU xHCI + usb-storage, virtio-blk). "The other OS" is
pyfatfs 1.1.0 for FAT32 (third party, pinned) plus `tools/fatcheck.py`;
for exFAT and ext2 no tool exists on the Windows host, so
`tools/exfat_py.py` and `tools/mkext2.py` are Aurora's own spec-based
implementations (D-1.7-8). The OS disk is checked with branch
`roadmap-0.9`'s PFS checker (`tools/crashcheck/pfscheck.c`).

| Scenario | What it checks |
|---|---|
| fat32-interop | an MBR-partitioned stick formatted and filled by pyfatfs (67 files, long names with spaces, a 60-file directory, an empty file); Aurora's CRC of every file matches; Aurora makes a folder, copies a binary, writes a UTF-8-named file, renames across folders, deletes, appends, ejects; fatcheck finds no problem (chains, cross-links, lost clusters, LFN checksums, `.`/`..`, FSInfo) and both pyfatfs and fatcheck read exactly the expected tree; the host writes a second round that Aurora reads back |
| exfat-interop | the same with exfat_py (files contiguous with NoFatChain, an uncompressed up-case table); after Aurora's writes exfat_py's check (boot checksum, set checksums, name hashes, cluster counts, the bitmap marks exactly the used clusters) is clean |
| ext2-read | a two-group ext2 volume from mkext2 (a 600 KB file through double-indirect blocks, a 40-entry directory, a symlink, an empty file) reads back identical; `echo >`, `mkdir`, `rm` refused with "Read-only file system"; the image is unchanged |
| files-eject | the desktop: Files lists the stick under Devices, a click opens it, the Eject button ejects it (SYNCHRONIZE CACHE + START STOP UNIT), Files returns to /home; fatcheck clean |
| hotplug-pull | a stick added after boot (QMP `drive_add` + `device_add`) is mounted; `storetest hotpull` alternates durable 3000-byte files on /home with 64 KiB files on the stick; the stick is removed with QMP `device_del` mid-loop; the loop keeps writing /home; the stick is added again and mounted again, a file written before the pull reads back; after power-off pfscheck reports the OS disk clean and holds every file the guest reported durable, with the right content |
| snapshot-restore | files on /home, `snapshot create`, delete and change them, `snapshot mount` shows the old versions read-only (a write is refused), `snapshot restore` brings the deleted file back; it survives a reboot; `snapshot delete`; pfscheck clean with and without the snapshot |
| quota-limit | `quota set 1000 64K`; `storetest quota` as uid 1000 writes exactly 65536 bytes, the next write fails with EDQUOT (132), the file holds exactly 65536 bytes, a second file is refused, deleting lets writing continue; the limit is still there after a reboot |
| encryption | `crypt=new` on a blank data disk, the passphrase typed twice at the kernel's prompt (QMP keys through PS/2), a marker written to /home; the raw image has two AURCRYPT headers and no marker, no PFS magic, no file name, no catalog magic; three wrong passphrases are refused and the image is byte-identical afterwards; the right one opens it and the marker reads back |

## 10. Upgrade and rollback (1.0e): `python tools/upgrade_test.py`

Emulator results (OVMF, NVMe, USB sticks). Version A is the `test` build;
version B is the same tree built into `build/upgrade-b` with the version
tag `+upgrade-b` (D-1.0-54). User files are checked on the host with an
independent PFS reader (path, type, mode, owner, mtime, content of every
entry) and the Aurora partition's CRC; the ESP with an independent FAT32
reader.

| Scenario | What it checks |
|---|---|
| pfs-v1-migration | a format-1 PFS disk (0.3-era catalog, written by the harness) boots, is migrated to format 2 (`@@PFS ... migrated_from=1`), contents identical; the next boot does not migrate again |
| upgrade-and-rollback | A installed from its live stick; files written in the Terminal (text, `chmod 600`, a 40000-byte binary from Lua, a copied program) and read back after a reboot; B's live stick runs `install --yes nvme0`: upgrade to generation 2, the Aurora partition byte-identical, the ESP holds B as entry 1 and A as entry 2 (bytes compared with both builds); B boots (`uname -a`), files identical, B writes one; `default_entry: 2` boots A with every file; Down + Enter in the boot menu boots A too |
| upgrade-power-cuts | 10 cut points: `install --stop-after=N` for each step 1-5, and QEMU killed 0-300 ms after the clean step and 100 ms after the kernel step (landing inside the kernel and initramfs writes). After each: every menu entry's kernel is complete, the Aurora partition unchanged, the disk boots (A before the commit, B after), /home identical; then a re-run of the upgrade finishes (stale files and orphan clusters cleaned) |

## 11. The documentation, executed (1.0f): `python tools/guide_test.py`

| Scenario | What it checks |
|---|---|
| user-guide-walkthrough | `docs/user-guide.md` sections 2, 5 and 6 on the `tools/vm.py` machine: live stick, Welcome, Ctrl+1, `install --list`, `install --yes nvme0`, `poweroff`; the NVMe boot formats `/home`; Notes Ctrl+S / Ctrl+A / name / Enter; Files; Settings; `cat`, a pipeline into a file, `ls`, `uname -a`, `df`, `sh` with quotes; the note survives a power cycle |
| toolkit-example | the developer guide's Greeter app: started from the Terminal; Enter, Tab+Enter and a mouse click greet; Tab+Space resets; Esc exits with status 0 |

## Manual checks

| Check | Procedure | Observed |
|---|---|---|
| GDB stub | `make debug`, then connect to `tcp:1234` | GDB remote `?` query answered `T05` (stopped) |
| Interactive window | `make run`, click the Terminal icon, type `help`, press Ctrl+Alt+G | not performed in this session (the same image and command pass headless) |
| Visual review | screenshots in `docs/screenshots/` | inspected: no cursor trails, no stale chrome, correct focus colours |

## Not covered

Linux/Docker builds (not executed), real hardware (0.8: every driver ran only on QEMU models), kernel stack-overflow
guard page (mapped but not deliberately triggered), and the right mouse
button (not used by any app).
