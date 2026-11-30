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
| pfs | 89 | format/mount/commit, a simulated power loss after every block write of a commit, torn superblocks, corrupt catalogs, refusing foreign disks, space limits; 1.0e: format versions (a hand-built 0.3-era disk and a 0.6-era disk mount as version 1 and commit as 2; a newer version in either slot is refused with no write) |
| vfs_disk | 89 | the VFS on PFS: create/write/remove/rename persisted across remount, busy and non-empty errors |
| espboot | 3628 | 1.0e: boot-menu parse/render (incl. the 0.8 menu, damaged and foreign menus), fresh install, three upgrades in a row (two generations kept, no lost clusters), upgrade from the 0.8 layout, refusal without a menu or with missing files, atomic replace with a cut after every write, and a full upgrade with a power cut after **every** sector write (230 cut points): the ESP mounts, every menu entry's files are complete and of the version it names, a re-run finishes without lost clusters |
| net6 | 159 | 1.5: IPv6 text forms (RFC 5952 output, 16 malformed inputs), the header chain (hop-by-hop placement, routing with segments left, unknown options, overruns, too many headers, two fragment headers), RA/NS/NA/RS parsing and building (hop limit, source, code, option lengths, DAD rules), SLAAC identifiers, AAAA answers, the IPv6 checksum |
| frag | 10370 | 1.5: all 120 orders of a 5-fragment datagram, duplicates, overlaps (different bytes, equal bytes, subsets, final fragment), ping-of-death, misaligned and zero-length fragments, conflicting ends, poisoning, timeouts (IPv4 30 s, IPv6 60 s), eviction, the IPv6 protocol from the first fragment, 3000 random streams against the policy |
| tcpopt | 22580 | 1.5: TCP option parsing and building (8 malformed lists, clamped window scale, SACK blocks), sequence-range lists across the 2^32 wrap with a bitmap model, SACK block order, the RFC 6298 estimator (worked values), NewReno (initial window, byte counting, recovery, timeouts) |
| pf | 592 | 1.5: pf.conf parsing and 21 errors with line numbers, rule formatting, kernel-side validation; matching (direction, family, prefix, port ranges, last match, quick); states for TCP/UDP/ICMP echo in both directions, spoofed and unrelated packets, FIN/RST lifetimes, expiry, a full table; implicit ND/DHCP passes |
| syscall-reference | - | 1.0f: `tools/gen_syscall_ref.py --check`: `docs/syscalls.md` matches the ABI header, the dispatcher and the libc |
| crypt | 67 | 1.7: AES-128/192/256 (FIPS-197), XTS-AES (IEEE 1619 vectors 1 and 2, 4 KiB round trips), BLAKE2b (RFC 7693), Argon2id (RFC 9106 5.3); the encrypted volume: wrong/empty passphrase refused, no plaintext, PFS name or magic in the raw blocks, one damaged header copy tolerated, both refused, KDF parameter bounds |
| media | 841 | 1.7: FAT32 and exFAT through `fs/mediafs.h`: UTF-8 long names with spaces, mkdir/rmdir, rename, move across directories, case-only rename, refusal of renames into a subdirectory of itself, a directory past one cluster, replace smaller/larger, timestamps, remount, no lost clusters (FAT32), bitmap accounting (exFAT), boot-checksum refusal; UTF-8/UTF-16 conversion edge cases; ext2 from a minimal independent writer (indirect blocks, symlink hidden, read-only, extents refused) |
| media-fuzz | 7 | 1.7: mutation fuzzing of the FAT32, exFAT and ext2 parsers under ASan+UBSan, 1500 mutants each per run (`FUZZ_ITERS`; a 100,000-mutant run per file system found nothing), plus random garbage with plausible signatures (D-1.7-13) |
| vfs_media | 117 | 1.7: a FAT32 stick through the VFS (`/media`), `EEXIST` for case variants, `EXDEV`, eject `EBUSY`, hot-unplug with an open dirty file (`EIO`, freed on close, remount); quotas (exact limit, `EDQUOT`, refusal leaves the file unchanged, persistence, removal); snapshots (create, mount read-only, `EBUSY` delete while open, restore with mode/owner after a reboot, fsck clean) |
| pfs (1.7 additions) | +237 | snapshots (disk filled after a delete: snapshot data never reused; remount; restore; delete frees blocks), a power cut after every write of snapshot create and delete, quota table persistence, format 2 -> 3, a damaged aux table falls back; 0.9's `fsck_detects_damage` |
| gpt (1.7 additions) | +12 | MBR tables: entries, bounds, overlaps, boot code, superfloppy FAT32, protective MBR |
| users | 188,262 | 1.3: base64 and PHC strings, Argon2id password verification, the account file parser (bad lines, control characters, duplicates, limits) and its round trip, 20,000-mutant fuzzing of the account file and of hash strings, sandbox grants (prefixes, per-bit coverage, devices, narrowing, nesting), the audit log on the RAM file system (format, rotation); see section 9c |
| handle | 210,243 | 2.0b: handle values (encoding, forged/odd values, every other tag of a slot, foreign tables, stale values after 20,000 slot reuses with a repeating random source), rights checks, dup and reduce never raising (every rights x mask pair), the system call and ring rights tables (the ring never needs less than the call), default rights, a 300,000-step two-process model with send/receive; see section 25 |
| drvring | 287 | 2.0c: the driver request ring's kernel half against a simulated driver: header/request layout, unknown/stale/duplicate completion ids, impossible `cpl_tail`, receive lengths, index wraparound at 2^32, replay after the driver dies (kept in order with new ids, refill of write data, completed reads read again, sends dropped, a dead driver's id rejected), a 200,000-step randomized misbehaving driver (every request ends exactly once); see section 26 |
| drvpolicy | 70 | 2.0c: the supervisor's restart policy: back-off doubling and cap, giving up after 5 crashes in 60 s (final), spread-out crashes never give up, a stable run resets the back-off |
| btaudio (2.2) | 34552 | SBC encoder against the Python reference (4 configurations, byte for byte), frame lengths, CRC, 2000 random bit allocations, volume mapping; AVDTP as initiator and acceptor; AVRCP volume and buttons; SDP server and sink records (section 22) |

Final run: **10/10 suites, 7297 checks, 0 failures** (ASan+UBSan on).

## 2. Real-guest smoke tests: `make smoke`

`tools/smoke_test.py` starts QEMU headless (`-display none`, TCG), captures
COM1 to a file, connects QMP on 127.0.0.1 with an ephemeral port, uses a fresh
temp directory per run and always kills its QEMU process.

| Test | Result |
|---|---|
| boot-uefi-256M | pass (screenshot `desktop.png`); 256 MiB is the minimum since D-INT-3 (was 128M) |
| boot-uefi-512M | pass |
| boot-uefi-1G | pass |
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
pipes, poll, dup), `forktest 1000` (free page baseline),
`memory-baseline` (integration, D-INT-1: `forktest wide 40 3`, 40
children alive at once, every round back to the free-page baseline,
then `memwatch 60 10` on the idle desktop with no change), `sigtest`
(register-clobbering handlers, pending signals, EINTR, SA_RESTART),
`permtest` (uid 1000 vs a root 0600 file), VT100 rendering, `rentest`
across a reboot with a data disk, and Lua 5.4.9's test suite (portable
subset, `_U`). 11 scenarios since the 1.6/1.8 integration.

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
| hda-wav-playback | `play` at 100 % and 50 % volume through the mixer; QEMU's wav capture holds every frame bit-exact and in order. Under host load (integration, 1.0) QEMU's hda-codec can drop whole 2048-frame blocks (traced with `-trace hda_audio_overrun`) and a starved guest plays underrun silence (counted in `/dev/hwinfo`); the test allows exactly those and nothing else: no foreign frame, no gap that is not a traced QEMU block or a counted guest underrun |
| usb-hid-no-ps2 | `-machine i8042=off`; USB keyboard behind a hub opens the Terminal and types a command; USB mouse moves the cursor and scrolls |
| usb-mass-storage | raw I/O on a usb-storage stick; the host image file holds the written bytes |
| install-and-boot | OVMF boots the live image from usb-storage; `install --yes nvme0`; NVMe boots alone; a file saved to `/home` survives a power cycle |
| libc-tls-regression | stderr as the first stdio use (the 0.6 TLS layout bug); since 0.9.0 also `tlsalign`: a 64-aligned TLS segment in the main thread and a second thread, run twice (two PIE load biases) |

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

## 9c. Multi-user and sandboxing (1.3): `make users` (`tools/users_test.py`)

Emulator results (QEMU, virtio data disk for `/home`). The login screen is
driven with QMP keys and mouse; the other three scenarios are boot
scripts (`autorun`, run by init as root) whose tools read passwords from
standard input (`-S`). Every scenario fails on a kernel panic or a lock
validator report. The data disk is read afterwards on the host with the
independent PFS reader of `tools/upgrade_test.py`. Design:
[security.md](security.md).

| Scenario | What it checks |
|---|---|
| login-screen | boots with `login` on the kernel command line (no root autologin, as in a release build) and a blank data disk: no session and Ctrl+1 refused before a login; the first-account form typed with the keyboard; the session (`@@SESSION user=alice uid=1000 home=/home/alice`), Welcome exec'd through runas; the Terminal runs as alice in /home/alice and cannot read the account file; `sudo id` in the Terminal's pty with a wrong password (refused, audited), then the right one (uid 0); Log Out from the Aurora menu (session end, login screen again, logout audited); a wrong password at the login screen (`EACCES`, audited), an immediate retry (`EAGAIN` from the rate limit or `EACCES`, audited), the right password; after a power cycle the login screen offers alice and her password works; on the host: the audit log on the disk is root 0600 and contains every event the guest reported as stored |
| home-isolation | `useradd` alice (admin) and bob; as bob (`su bob -c ...`): reading alice's file (even mode 0666), listing, creating in, appending to, removing from and entering /home/alice all fail with "Permission denied"; alice cannot read bob's files; each reads their own; root reads both; on the host: /home/alice is 0700 uid 1000 and alice's file is unchanged, no file of bob's in it |
| sandbox | `sbtest` (26 checks) inside `sandbox --rw DIR`, as alice and as root: inside the grant read/write/list work; outside it open, stat, list, create, rename, unlink, mkdir, chdir, the audit log, `/dev/console`, TCP/UDP sockets, name resolution, the display server, sudo, `kill` of init, exec of a program outside the grant (from a forked child), open from a forked child, widening the directories or adding `--net` all fail; narrowing to read-only works; without `--net` sockets fail even with a network, with `--net` they work; a sandbox inside a read-only sandbox cannot grant itself write access; a sandboxed `sh` and its `cat`/`ls` children reach only the grant; every denial kind is in the audit log, and each denial and sandbox start reported by the guest is on the disk |
| elevation | `sudo -S` as alice: wrong password refused, the immediate retry refused (rate limited), the right one gives uid 0; bob (not admin) refused with the right password; `su root` refused while root is locked, works after `passwd root`; `su alice` with a wrong password refused; alice cannot read or append to the audit log; root cannot append to, truncate, remove or rename the log or remove the account file or its directory (six refusals with EPERM); the number of failed elevations the tools reported equals the number of `elevate fail` audit lines (4: bad-password, rate-limited, not-admin, locked), each stored; on the host: those lines are in the log on the disk, no forged line, the log is root 0600, the account file is 0600 with `$argon2id$v=19$m=32768,t=3,p=1$` hashes and no password in clear; after a reboot `audit show` lists them |

Host suite `users` (`tests/host/test_users.c`, ASan + UBSan): base64 (RFC
4648 vectors, canonical-bits refusal), PHC strings (every field and bound),
Argon2id verification (wrong, truncated, extended passwords; salts and
costs change the tag; the default t=3/m=32 MiB cost), the account file
(valid file round trip, 19 kinds of bad lines, control characters and an
embedded NUL, duplicates, missing root, more than 32 accounts), mutation
fuzzing (20,000 mutants of the account file and 20,000 hash strings per
run; `FUZZ_ITERS` raises it: a 200,000-mutant run found nothing after the
NUL fix), sandbox grants (prefixes, per-bit coverage, devices, ABI
validation, narrowing, nesting) and the audit log on the RAM file system
(format, sequence numbers, one event per line, 0600/0700, rotation at
48 KiB, statistics).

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

## 12. Observability (1.8): `make observability`

`tools/observability_test.py` checks tracing, the profiler, the GDB stub
and crash dumps ([observability.md](observability.md)). It drives **LLDB**
(`C:\Program Files\LLVM\bin\lldb.exe`, D-1.8-5); GDB is not installed on
the development host and was not run. Trace and profile data are read
from the scratch NVMe disk image on the host (`tools/obsfile.py`).

| Scenario | What it checks |
|---|---|
| trace-sched-smp4 | always `-smp 4`: `trace record -c sched,user,syscall,irq,fault,block` around `tracestress 4 20000 200` (4 threads x 20000 user tracepoints, yielding every 64): scheduler switches on all 4 CPUs, each of the 80000 marks recorded exactly once, 0 lost, records on disk = written; `trace view` in the guest; `tools/trace2chrome.py` output parses and has scheduler slices on 4 CPU tracks |
| trace-overflow-counted | the reader drains every 3 s while 4 x 30000 marks fire: losses occur, recorded + lost accounts for every tracepoint (plus the display server's frame marks), no duplicates |
| tracepoint-overhead | `trace bench 2000000` three times: disabled tracepoint cycles per call over an empty loop (median), enabled cost; the disabled one must be cheaper |
| profile-compositor | `-global hpet.hpet-intcap=0xff0104`; display server workload with the planted hot function, `prof record -t 8`: `tools/aurora_prof.py` names `compositor_planted_hotspot` as the display server's hottest function, kernel samples are symbolized, every CPU took NMIs; a second profile of the plain full-recompose workload reports its hottest functions |
| gdb-stub-breakpoint-step | `gdb=com2`, COM2 on a TCP socket: LLDB `gdb-remote`, breakpoint on `gdbstub_test_target` hit (via `echo bp > /dev/kdebug`), `thread step-inst` advances RIP, one thread per CPU, `g_ncpus_online` read through the stub, memory read, CPU 1's registers (at `-smp` > 1), breakpoint removed, detach, guest continues |
| crash-dump-backtrace | NVMe disk with a crash-dump GPT partition; `echo crash > /dev/kdebug`: the dump header CRC matches, LLDB loads `kernel.elf` + the core: backtrace `panic <- crashtest_level3 <- crashtest_level2 <- crashtest_level1 <- kd_write <- dev8_write ...` up to `syscall_dispatch`, argument values, one thread per CPU, globals readable; after `system_reset` the next boot reports the dump |

Results: `build/test-results/observability.json` (and `-smpN.json`),
with the Chrome trace, both profiles, the LLDB transcripts and the core
file under `build/test-results/obs-*`.

## 14. Hardening (0.9): `make hardening`, `make crashcheck`, `make tls`, `make fuzz`, `make syscall-fuzz`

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
## 15. Power management (1.4): `make power`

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
seed. Results: `build/test-results/power-smpN.json`. `AURORA_TEST_RESULTS=DIR`
(any suite) puts the results elsewhere, so the -smp 1 and -smp 4 runs can
go at the same time.

## 16. Power fuzzers (1.4): `make fuzz-power`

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
## 17. Networking expansion (1.5): `python tools/network2_test.py`

Emulator results (slirp, and a fake link for crafted packets). Every
scenario boots its own image with an `autorun` script and reads the
serial log; `netgate` synchronizes host and guest steps (D-1.5-13).

| Scenario | What it checks |
|---|---|
| ipv6-http-fetch | slirp with `ipv6=on,ipv4=off`: SLAAC link-local, EUI-64 and temporary addresses (DAD done), no IPv4 lease, ICMPv6 echo to fec0::2, an AAAA lookup against a host DNS server on [::1] (an A lookup finds nothing), `fetch -v` by name (50000 bytes, CRC) and by `[fec0::2]` literal from a host HTTP server bound to `::`; the guest used its temporary address; the Host headers the server saw |
| listen-accept | `tcpserv` on a dual-stack socket and on an IPv4-only one, reached from the host through hostfwd: 1, 100000 and 300000 random bytes echoed byte-identically, peers reported as `::ffff:10.0.2.2` / `10.0.2.2`, the guest's byte counts and CRCs |
| packet-filter | the shipped `/system/etc/pf.conf` parses; `block in ... port 7002` blocks one guest server and not another; `block out ... port P` makes `fetch` fail with EPERM while another port works; `set default block` + `pass out all keep state`: an outbound fetch works through the state table (listed by `pfctl -s states`) while an inbound connection gets nothing; `pfctl -d` serves it again; the counters |
| tcp-sack-wscale | a scripted TCP peer on the fake link (fe80::1, window scale 7, SACK permitted, window field 100 = 12800 bytes) against `tcpserv`: the SYN-ACK offers window scaling and SACK; a hole in 7 segments sent to the guest is reported by a duplicate ACK with the right SACK block and the cumulative ACK follows the fill; the peer then withholds the ACK of one segment of the 20160-byte echo and answers with SACK duplicate ACKs: the guest resends that segment before any timeout (its counters: fast retransmit 1, timeouts 0), never has more than the scaled window outstanding, and the echoed stream is byte-identical |
| frag-reassembly | UDP datagrams of 2000/4000/9000/30000 bytes from the host, fragmented by slirp, reassembled (CRC in both directions); then a fake link (QEMU `-netdev dgram`, a Python peer that also answers neighbor solicitations) injects 13 crafted IPv4/IPv6 datagrams: in order, reversed, a duplicate, overlaps with different and with equal bytes, ping-of-death, a misaligned fragment followed by the right one, conflicting ends, an atomic fragment; exactly the 7 valid ones arrive (CRC checked) and the counters match exactly (reassembled 6, overlaps 3, duplicates 1, poisoned 3, too-big 2, bad 2) |
| ssh-session | `dbselftest` (Dropbear's crypto known answers); `dbclient -y` with a password runs `echo aurora-ssh-ok && hostname` on the host (paramiko server, D-1.5-11) and the host's name comes back; 60000 bytes piped through the channel hash to the right SHA-256 on the host; an Ed25519 key from `dropbearkey` logs in by public key |
| tcp-throughput | 4 MiB guest->host and host->guest, measured like `tools/perf_test.py` (release build, `-smp 1`, TSC calibrated against the host clock), `--runs` fresh boots on virtio-net and on e1000e; medians must exceed the 1.0g baseline (554 / 504 KiB/s) |
| fuzz-replay | `tools/net_fuzz.py ci`: the six 1.5 fuzz targets replay their seeds and the regression corpus under ASan/UBSan |

`tools/net_fuzz.py run --seconds N` fuzzes the targets (libFuzzer when
LLVM's clang has it, else 0.9's deterministic driver).

On a host running several QEMUs at once, `AURORA_TCG_TB_MB` caps each
instance's TCG translation-block cache (default 256 MiB instead of QEMU's
1 GiB); it changes only memory use, not behaviour.

## 19. IOMMU (2.0a): `make iommu`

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

## 20. Asynchronous I/O rings (2.0d): `make aio`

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

## 21. Bluetooth (2.1): `make bt`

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

## 22. Bluetooth audio (2.2): `make btaudio`, `make btaudio-long`

`tools/btaudio_test.py` boots the test image with the simulated adapter
(`tools/btsim.py`, as in section 21) and QEMU's `intel-hda` + `hda-duplex`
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

## 25. Capability handles (2.0b): `make caps` (`tools/caps_test.py`)

`make caps` builds the test image and runs `captest` scenarios from the
Terminal at -smp 1 and at -smp 4 (results in
`build/test-results/caps-smpN.json`; `AURORA_TEST_IOMMU=1` runs the same on
q35 with VT-d, file `caps-smpN-iommu.json`). Each prints `@@CAP_RESULT`;
every failed check is an `@@CAP_FAIL` line.

| Scenario | Checks |
|---|---|
| caps-forge | a dup'd handle value works (`pread`); 4,000 random tags for its own slot, 4,000 random tagged values and 14 odd forms (negative, >= 64, tag 0, wrong slot, flipped tag bits, bit 31) all `EBADF`; a closed value stays dead after its slot is reused (by a new handle and by `dup2`); a fork child's value is dead in the parent; in a spawned child our value for an inherited slot is dead, the descriptor number works |
| caps-rights | write/ftruncate/fsync without WRITE, F_SETFL/fchmod without CONTROL, ioctl without CONTROL: `EACCES`; read on an `O_WRONLY` open stays `EBADF`; `SYS_HANDLE_DUP(ALL)`, `dup`, `F_DUPFD`, `dup2` and `reduce(ALL)` never add a bit; without DUP every dup form is `EACCES`; a handle reduced to nothing stays so; shared memory without WRITE cannot be mapped writable nor `mprotect`ed writable, without MAP not mapped; spawn inherits only TRANSFER handles, with their rights (checked in the child); a fork child's reduction is its own |
| caps-ipc | `SYS_HANDLE_SEND` with masks: received rights = sender's & mask; re-sending with ALL does not raise; no TRANSFER: `EACCES` (new and 1.x `sendmsg`); 1.x `sendmsg`/`recvmsg` keep reduced rights; a forged value cannot be sent; a child process can use a received READ-only handle only for reading and cannot dup it |
| caps-ring | the 2.0d ring's `prepare()`: READ through a READ-only handle works, WRITE and FSYNC are `-EACCES`, a forged value and a closed slot are `-EBADF`; only the full handle's write reaches the file; a ring reached by its handle value, not after close |
| caps-device | capstub: MMIO page mapped and seen by the device; IRQ count, `EAGAIN` when nothing is pending, poll, acknowledge, a ring READ that parks until the IRQ; a DMA buffer the device writes into through its domain, DMA past/before the buffer and after its release blocked (`EFAULT`); derived handles bounded by a reduced device handle; no CONTROL, no derived handles; an IRQ handle is not a device; uid 1000 cannot mint but uses a passed device handle; a sandboxed process cannot mint but uses a kept one |
| caps-sandbox | `sandbox --rw DIR captest sbchild` holds only 0-2 (the parent's open secret file is gone) and its grant works; with `--keep FD` it holds that too; directly: a write grant from a READ-only directory handle, a grant without TRANSFER (`EPERM`) and a path grant (`EINVAL`) refused; a successful sandbox leaves only the kept stdout, reduced to WRITE; a read-only grant refuses create; inside, a directory handle is minted without WRITE |
| caps-garbage | 200,000 random handle calls (dup, reduce, close, send/receive to itself, forged and stale values, read/write needing a right, info) checked after every step against a user-space model: no rights beyond the model, no forged or stale value resolves; operations and milliseconds reported (about 3 s for 200,000 at -smp 1 and 4) |

Host suite `handle` (section 1) and the fuzz target `handle`
(`tools/fuzz/harness/fuzz_handle.c`, in `make fuzz` / `make fuzz-run`):
programs over two handle tables and a socket queue (install, dup, reduce,
close, send with TRANSFER and a mask, receive, forged/stale/foreign
lookups, the rights tables with arbitrary arguments); it aborts if any
entry holds a right its object was not minted with, a closed value
resolves, a dup/reduce raises rights or a tag is 0. 10-minute run with
libFuzzer: 2,371,618 executions, no finding.

The syscall fuzzer (`make syscall-fuzz`) draws the handle calls 300-319
too (every sixteenth new call; `SYS_HANDLE_SANDBOX` is masked, IRQ handles
are made non-blocking, descriptors 0-2 are never reduced). On this base it
stalls at a fixed guest time per seed, with or without 2.0b (STATUS.md,
2.0b).

`make users` (section 9c) runs unchanged on the handle-based sandbox, and
`make conformance` (section 23) issues the new calls 300-310 (abitest group
`1.2`) and runs the pinned 1.0 binaries.

## 26. User-space drivers (2.0c): `make drivers` (`tools/drivers_test.py`)

`make drivers` builds the test image and runs the scenarios at -smp 1
(with the performance comparison) and at -smp 4 (`--no-perf`); results in
`build/test-results/drivers-smpN.json` and `drivers-perf-smp1.json`. Each
scenario is a fresh boot with an autorun script; `drvctl` waits for
driver states, kills drivers and injects crashes (test builds:
`drvctl crash NAME N [always]` makes the bound driver crash on its N-th
request through its ring header).

| Scenario | What it checks |
|---|---|
| bind | drvsup starts nvmed and vnetd; both devices bound; 4000 sectors written and verified through the ring; ping; the NVMe completions came through the forwarded MSI-X vector (`irqs` in `/dev/drivers`) |
| nvme-kill-fsync | **acceptance 1**: `/home` is PFS on an NVMe partition; crashgen writes and fsyncs 400 rounds while the NVMe driver crashes once in the middle of a request and is SIGKILLed twice; the workload finishes without an error and without a reboot, requests were replayed; then QEMU is stopped without a shutdown and a second boot checks every file's CRC against its last fsync |
| nic-kill | **acceptance 2**: vnetd SIGKILLed during a slow TCP echo; restarted by the supervisor; ping and a new TCP connection work afterwards; the fate of the open connection is reported (it survived in every run so far: TCP retransmitted) |
| malicious-dma | **acceptance 3** (q35 + VT-d + edu): `evildrv` drives edu from user space (MMIO handle, DMA handle) and aims its DMA engine at a never-granted page (write, read), past its buffer (guard page) and at a buffer it closed; each attempt is a VT-d fault logged with edu's source id, the driver is revoked and killed, the victim pages are unchanged; legitimate DMA through its buffer works |
| malicious-dma-control | the same programming without an IOMMU does reach the victim pages (the attack is real) |
| iommu-drivers | nvmed and vnetd under VT-d: per-process domains in `/dev/iommu`, I/O verified, ping, no fault |
| giveup-fallback | every driver crashes on its first request (`always`): the supervisor gives up after 5, the in-kernel driver takes the device back and completes the waiting write; data verifies |
| kernel-option | `drivers=kernel`: nothing offered, in-kernel drivers serve I/O and ping |
| perf | `drivers=kernel` vs `drivers=user`, 3 boots each at -smp 1: PFS write+fsync and read (`bench file`), raw NVMe (`blktest` 8 MB), TCP send/receive (`bench tcp`/`tcprecv`, 4 MiB), ping RTT; TSC-timed; reported, not gated (STATUS.md 2.0c) |

Acceptance 4 (process-handle isolation) is `make caps`.

Host suites `drvring` and `drvpolicy` (section 1). Fuzz target `drvring`
(`tools/fuzz/harness/fuzz_drvring.c`, in `make fuzz` / `make fuzz-run`):
programs over the kernel half of the ring and a driver that writes any
byte, completion or index anywhere in the shared region, dies and
re-binds; it aborts if a completion changes a slot that was not posted, a
request ends twice or is lost, a result or length is impossible, and ASan
catches any access outside the region. 30-minute libFuzzer run: 8,696,409
executions, no finding; corpus minimized to 311 inputs.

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

Linux/Docker builds (not executed), real hardware (0.8: every driver ran only on QEMU models; 1.4: no laptop, no watts), kernel stack-overflow
guard page (mapped but not deliberately triggered), and the right mouse
button (not used by any app).

## 13. Desktop and media (1.6): `make media`

`tools/media_test.py` runs the 1.6 acceptance tests. One desktop guest
(512 MiB) runs: golden screenshots of the Arabic/Hebrew and the Japanese
sample lines in Settings > Language (`tests/golden/text-arabic.png`,
`text-japanese.png`, same tolerance as 0.7); a CJK string typed through the
kana input method into Notes and saved (`日本語 世界`, 16 bytes, CRC
compared); a file dragged with the mouse from Files onto Notes, which opens
it (CRC compared); each sample image opened in Images, with the guest's
decode CRC equal to the host's and the pixels on screen equal to the
reference; a keyboard-only run through Terminal, Files, Images, Notes (save
and open dialogs), every Settings page, the menu bar, Welcome and window
management that fails on any pointer event; the high-contrast theme
measured on screen; the accessibility tree printed by `a11y`. Separate
guests: two `play` streams at once, whose sum QEMU's wav capture must hold
exactly; `record 2` from `/dev/audioin` on QEMU's `none` audio backend
(frame count, duration, interrupts; the content is the backend's silence:
QEMU here has no file-backed audio input); `-vga none` with a two-output
virtio-gpu, both heads captured with `screendump head=N`; a 256 MiB guest (the minimum, D-INT-3)
using the CJK font, HarfBuzz and the input method. Host-side: the PNG/JPEG
decoder against the pixels `tools/mediagen.py` encoded (PNG exact, JPEG
within 16 per channel and 2 on average), and a replay of the fuzz seeds.

Host unit tests added in 1.6: `bidi` (Unicode 17.0.0 BidiCharacterTest.txt,
91,707 lines), `image` (PNG exact, JPEG tolerance, limits, truncation and
corruption), `ime` (romaji, dictionary conversion, editing keys),
`fontcheck` (every glyph of the shipped fonts accepted; damaged copies
refused).

Fuzzing: `python tools/media_fuzz.py run --seconds N` builds `png`, `jpeg`
and `otfont` with libFuzzer (LLVM clang on Windows; otherwise 0.9's
deterministic driver) and ASan/UBSan, from generated seeds; `ci` replays
the seeds and any regression corpus in `tools/fuzz/corpus/`.
Linux/Docker builds (not executed), real hardware (0.8: every driver ran
only on QEMU models; 2.1 and 2.2: Bluetooth only against the simulator, no real headphones), an actual overflow of an IST stack (its guard page is
checked structurally and by a probing read; a task-stack overflow into its
guard page is a 0.9 self-test), and the right mouse button (not used by any
app).

## 18. On-screen keyboard: `make osk` (`tools/osk_test.py`)

Every guest of this suite has **no keyboard device**: `-machine
i8042=off` removes the PS/2 controller (and with it the PS/2 keyboard and
mouse), and the only input device is a USB mouse on a `qemu-xhci`
controller. The harness's `key()` and `type_text()` raise an error in
this suite; every character is a click on an on-screen key, at the centre
the display server reports for it (`@@OSK_KEY sc=.. x= y= w= h=`, test
builds), with flow control on `@@OSK_TAP n=` and `@@KEY`. A run also fails
if a USB key record (`@@USB_INPUT type=1`) or `@@OSK_KEYBOARD_SEEN` appears.

| Scenario | What it shows |
|---|---|
| `first-account` | boot with `login` (the release login path): OSK shown on the first-account screen (`reason=no-keyboard`), golden image `osk-login-light.png`; account created by clicking (password with Shift and `-`); in the session the OSK stays above the dock and the layout equals the test's own model of it; Terminal from the dock: `install --list` (an NVMe disk is listed), `echo osk-typed-OK > osk.txt` + `cat`, Ctrl+C kills `spin` (SIGINT), `sudo id` with the password (uid 0, not echoed); no `@@FOCUS` change while typing; Notes: text, Ctrl+S, a name in the save dialog, Enter; Shut Down; `osk.txt` and the note read back from the data disk with the host PFS reader; the release `display` binary has no `KEY key=`/`OSK_TAP` strings |
| `controls` | Settings > Keyboard > Off hides it; the menu-bar button shows it; its Hide button hides it; the Aurora menu's last item shows it; Always is remembered across a restart and shown on the login screen; golden image `osk-session-dark.png` in the dark appearance; login by clicking |
| `resolutions` | every mode Settings > Display lists, chosen with the OSK's Down and Enter keys: the OSK fits the screen above the dock, no window reaches under it, every key cell at least 32 px |
| `usb-install` | the user guide's section 3a: live image from a USB stick with `login`, first account, `install --list` (nvme0 and usb0), `sudo install --yes nvme0` with the password, Shut Down; the NVMe disk boots with `/home` on `nvme0p2` (the copied test kernel logs in as root there; the OSK is shown with the menu-bar button and types in its Terminal) |
| `boot-passphrase` | `crypt=new`: the kernel's passphrase keypad (D-OSK-6) is clicked for the new passphrase and its repeat, the volume is formatted, the first account follows; after a restart a wrong passphrase is refused and the right one unlocks `/home` |
| `release-image` | `build/release/aurora.img` (no markers, no autologin): the first-account screen's OSK equals the golden image; the account is typed by clicking at the positions the test's model gives; the session shows the OSK above the dock (screenshot compared) |

Golden images: `tests/golden/osk-login-light.png` and
`osk-session-dark.png` (the panel only), written with `--update-goldens`
and checked by eye. Run at `-smp 1` and `-smp 4` (`AURORA_TEST_SMP=4`).
Results: `build/test-results/osk-smpN.json`, screenshots in
`build/test-results/osk-smpN/`.

## 23. ABI conformance (1.0c): `make conformance` (`tools/conformance_test.py`)

| Scenario | Checks |
|---|---|
| abi-table | `tools/abi_freeze.py --check`: every line of the frozen tables `tests/abi/abi-1.0.h` (1,021 checks: layouts of 83 structures, call numbers, errno values, flags, constants) and `tests/abi/proto-1.0.h` (270: display and audio protocols) still holds; lists additions since 1.0 |
| abi-current | the tree's `abitest` in a booted test guest (512 MiB, data disk, slirp with host TCP/UDP echo and DNS servers and a hostfwd port for `accept`, HDA for the mixer): every system call of `enum aurora_syscall` issued (the harness compares the issued numbers with the header), results and errno values checked, ABI version in `sysinfo` and the auxiliary vector, output `spare` words zero (0xAB-filled buffers), input `spare` words and unknown flags refused; display protocol: a version-0 HELLO answered with `S_ERROR` "version", then every `C_*` message with its answer (`S_WELCOME`, `S_CONFIGURE`, `S_RELEASE`, `S_CLIPBOARD`, `S_SETTINGS`, `S_THEME`, `S_SCREEN` after a mode change and back, `S_A11Y_TREE`, `S_LOGIN_RESULT`, `S_OPEN` to the running Terminal), input from the harness (`S_KEY`, `S_TEXT`, `S_MOUSE`, `S_FOCUS`), drag and drop (`S_DRAG_END`, `S_DROP`), Ctrl+W (`S_CLOSE_REQUEST`); audio protocol: an unversioned message refused (`E` + `MIX_E_VERSION`), `S`/`V`/`M`/`P`/`D` with their answers |
| pinned-1.0 | `tests/pinned-1.0/` checked against `SHA256SUMS` (by the build too, which puts them unchanged into every test image under `/system/bin/pinned-1.0/`), the image's copies compared by CRC-32 in the guest, then run from there: `abitest` (as above), `posixtest`, `sigtest`, `proctest`, `tlsalign`, `hello` (D-1.0-27) |

`abitest -o GROUP` runs one group (`auxv`, `processes`, `memory`, `files`,
`ipc`, `network`, `later`, `1.1`, `display`, `audio`) for debugging. The host suite
`abi` (`tests/host/test_abi.c`) compiles the same tables as static asserts
and as counted checks; the kernel, libc and the display code compile them
too (D-1.0-21).

## 24. Release soak (1.0h): `make soak-long HOURS=N` (`tools/soak_test.py`)

-smp 4, 512 MiB, a 64 MiB data disk, networking. First an idle check
(`--idle-check`, 600 guest-seconds by default: free pages on the idle
desktop after the Terminal's scrollback is full), then cycles of: two
`fsstress` writers in the same two directories (byte and CRC verified), a
30,000-byte TCP echo, three of Files/Notes/Settings opened, moused, scrolled
and closed, `forktest 100`, `posixtest`, a pipeline; after each cycle
`memwatch` samples free pages, kernel heap, kernel page tables and user
resident memory on the quiet desktop. Pass: no panic, lock-validator or
UBSan report, every check of every cycle passed, the last quiet sample at
or above the first cycle's free pages (D-1.0-24). The record
(`<results>/soak-long.json`, rewritten after every cycle) keeps every
sample. The 1.0 requirement is `HOURS=72`; what ran for `1.0-rc1` is in
`STATUS.md`.

## 25. Signed system updates (2.3): `make update` (`tools/update_test.py`)

Builds two more candidates of this tree next to `build/test` (version A,
release R, from `VERSION`; 10000 for 1.0.0-rc2): `build/update-b` (`+upd-b`, release R+1) and `build/update-c`
(`+upd-panic`, release R+2, a kernel that panics right after the boot
counter: `AURORA_TEST_BOOT_PANIC=1`). A runs from an NVMe disk installed by
the 1.0e installer; the guest reaches a local HTTPS feed server (Python
`ssl`, a certificate for `updates.aurora.test` from the test CA) as
10.0.2.2. Feeds are signed with `ssh-keygen -Y sign` and the public test
key (`tools/update_keys.py`, written to `build/update-test/`); the release
key is never read. Run it at `AURORA_TEST_SMP=1` and `4`. Scenarios:

* `update-a-to-b`: check, download, install on A; B boots on trial and is
  confirmed when the desktop is up; the user files in /home (every path but
  the system's `.aurora`/`.system` state) hash the same before and after.
* `tampered`: one changed byte in the kernel (download refused, nothing
  stored), a feed changed after signing, a feed signed with another key, a
  genuine feed offering an older release, a genuine feed with an older
  serial (replay), an expired feed, a download cut by the server (refused,
  then resumed with a Range request). The ESP's menu and system files stay
  byte-identical.
* `rollback`: B installs C; one QEMU run with no input: C panics twice,
  the third start switches the menu and resets, B boots, reports the
  rollback (`update status`, Settings opens) and refuses C again.
* `interrupted`: the power cut during a download, after the install's kernel
  step, after its commit and at a timed point; each disk boots, /home is
  unchanged, a re-run finishes.

Host side: `make test` runs `tests/host/test_update.c` (SHA-512, Ed25519 RFC
8032 vectors, an `ssh-keygen` signature, the feed parser and policy, the
boot-state record) and `test_espboot.c` (the rollback switch, upgrading from
a rolled-back menu). `make fuzz` includes the `feed` target
(`tools/fuzz/harness/fuzz_feed.c`).

## 26. SSH server: `make ssh` (`tools/ssh_test.py`)

Two boots of the test build sharing one 32 MiB data disk (/home); QEMU's
user networking forwards a free 127.0.0.1 port to the guest's port 22. The
clients are the host's OpenSSH (`ssh`, `ssh-keyscan`, `scp -O`; whichever
is first on PATH, else `C:\Windows\System32\OpenSSH`) and paramiko from
network2's pinned venv (`build/ssh-venv`; the script re-runs itself there).
Only 127.0.0.1 is contacted. Run it at `AURORA_TEST_SMP=1` and `4`;
results in `ssh-smpN.json`. Cases (details in the script's docstring):

| Case | Checks |
|---|---|
| service-off-by-default | `systemctl status ssh` before enabling: disabled, no `dropbear` in `ps`; `systemctl enable ssh` starts it; Ed25519 and ECDSA host keys generated once |
| password-login | alice by password (paramiko): uid 1000, `$HOME` |
| wrong-password | bob: a wrong password, and the right one followed by `\0junk`, are refused; the right one then works |
| root-password-refused | root with its correct password is refused (`root login rejected`) |
| pubkey-login | `~/.ssh/authorized_keys` written over SSH; OpenSSH Ed25519 key login with passwords off (alice and bob) |
| pty-session | `tty` without a pty: "not a tty" (1); on a pty: `/dev/tty`, `stty size` 24 80, window change to 40x100, `exit 3` gives 3; `ssh -tt ... tty` |
| exit-status | `ssh alice@guest 'exit 7'` returns 7 |
| cat-pipe-1MiB | 1 MiB of random bytes through `cat` and back, byte-identical; 60000 bytes stored with `cat >` and read back; `scp -O` upload |
| concurrent-20 | 20 sessions open at once (10 per user: the 0.9h per-user process limit is 24), each echoes two tokens; `ps` shows 20 `cat` |
| disconnect-no-zombies | a pty session running `sleep 300` dropped, an OpenSSH client running `cat` killed: no zombie, no leftover, the same listener |
| guest-dbclient | `dbclient` from a guest session to the guest's own server (through the host's forward; Aurora's IPv4 has no loopback) and to network2's paramiko server on the host |
| auth-fuzz | 40 garbage connections and 160 connections with 3 crafted USERAUTH_REQUESTs each (random names, methods, NUL passwords, 70000-byte fields): none authenticated, no crash, logins still work |
| hostkey-stable-reboot | boot 2: the server starts from the kept setting, no key generated, both fingerprints equal; OpenSSH with `StrictHostKeyChecking=yes` logs in |
| root-login-configurable | `permit_root_login yes` + `systemctl restart ssh`: root logs in |
| hostkey-files | the data disk read on the host: `/home/.system/ssh` 0700, keys 0600, owner root |

## 26. Desktop and apps (2.4): `make desktop24` (`tools/desktop24_test.py`)

One desktop guest (test build, 512 MiB, a fresh 32 MiB data disk so /home
is PFS and snapshots work, user networking for the mail and print servers)
runs 17 scenarios in order; every check is a guest marker or a byte
comparison, goldens are compared like `make desktop` (tolerance 8, at most
0.1 % or 64 pixels; `--update-goldens` rewrites them, inspect before
committing). Each app scenario opens the app from the Apps menu with F10
and arrows and drives it with keys only.

| Scenario | What it checks |
|---|---|
| wm-desktops | Ctrl+Alt+2 shows an empty desktop (pixel at the Terminal's title bar), Notes opens there, Alt+Tab stays, Ctrl+Alt+Shift+3 moves a window, Ctrl+3 switches to Notes' desktop, the menu-bar square switches |
| wm-snap-tile | snapped geometry equals the work area's halves, Ctrl+Alt+Down restores the exact frame, a title drag to x=0 previews and snaps, Ctrl+Alt+T tiles 3 windows inside the work area without overlap |
| notifications | `notify` banner and centre goldens; Down, Delete, Shift+Delete, Escape; the bell |
| search-index | `indexd stats`; `indexd probe` x3: creation-to-found under 2000 ms of guest time (CLOCK_MONOTONIC_RAW); rename and remove followed; the Search window (golden) opens a hit in Notes |
| files-preview | Space previews an image and a text file (goldens of the panel, the date line masked) |
| files-snapshots | `snapshot create`, file changed, Locations > Snapshots, Enter mounts, the preview shows the old 16 bytes |
| app-calculator | 12*(3+4)-5/2 = 81.5 (golden), Ctrl+C, buttons by arrows+Space, continuing from a result, 1/0 refused |
| app-monitor | sort keys, selecting the calculator process, Delete ends it (its window closes), pause; golden of the column header |
| app-music | golden; Enter plays (the `play` child reports the file), Space pause/resume, N, a track plays to its end and the next starts, X |
| app-code | a C program typed with Tab and auto-indent, saved with Ctrl+S: length and CRC of the expected text; golden with colours |
| app-images | Ctrl+O dialog and Escape, open from the Terminal, 1, Right; golden |
| app-mail | untrusted server refused before any credential; account form by keyboard; 2 messages listed; message body byte-identical; reply and a new message sent; the server's copy of the body byte-identical (dot-stuffing); goldens of inbox and message |
| terminal-tabs | Ctrl+T in the current folder, Ctrl+PgUp/PgDn, a program finishing in a background tab, `exit` and Ctrl+W close tabs |
| i18n | Region = Deutsch by keyboard; the menu bar follows; Calculator "Rechner" 1.234.500 and "Division durch null" (golden), the Apps menu in German (golden), Files' preview date `dd.mm.yyyy, hh:mm`; back to English |
| print-ipp | three Print-Job requests (a text file, a 288 KB WAV, Ctrl+P in Notes) arrive byte-identical at `tools/ipp_test_server.py`; an unreachable printer is reported |
| crash-report | `crash deep`: report with crash_level3 <- crash_level2 <- crash_level1 <- main, a notification, `cat` of the report; a GUI app killed with SIGABRT is symbolized |
| screen-reader | Ctrl+Alt+S; 12 utterances in order (windows, buttons, menu items, a list row, a notification, desktops), the same order in ~/.speech.log; off again |

Host servers: `tools/mail_test_server.py` (IMAPS + SMTPS, certificate for
`mail.aurora.test` from the update test CA, never a real server) and
`tools/ipp_test_server.py` (an independent IPP parser). Host side: `make
test` gains `apps24` (calculator evaluator incl. 20,000 random inputs,
highlighter incl. random bytes, locale formatting and catalog parsing,
mail helpers, IPP messages incl. every truncation of a response).

## 26. Dynamic linking (1.2): `make dynlink` (`tools/dynlink_test.py`)

The test image with an `autorun` script; dynamically linked programs from
`user/dyn` (docs/dynamic-linking.md). `-smp` from `AURORA_TEST_SMP`.

| Test | What is checked |
|---|---|
| libc-update | `dynrev`, `dynupper`, `dyncount` read two lines with getline; against `libc-bug.so` (copied to `/work/lib/libc.so`, `LD_LIBRARY_PATH=/work/lib`) their output is wrong; only `/work/lib/libc.so` is replaced by `/system/lib/libc.so` and the output is right; the three program files have the same CRC-32 before and after |
| libc-update-every-program | each of the three programs' outputs differs between the two libcs |
| lazy-binding | `LD_DEBUG=bindings`: `strtol` is bound `(plt, lazy)` between dlprobe's "before" and "after" markers |
| bind-now | `LD_BIND_NOW=1`: the binding is reported `(plt, now)` before "before" |
| runtime | a constructor ran, errno (TLS) in the main thread and in a second thread, printf of a double after a lazy binding |
| aslr | `LD_DEBUG=libs` in three runs: libc.so and the program at three different page-aligned addresses |
| static-unchanged | a static program still runs (the pinned 1.0 binaries: `make conformance`) |

Results: `build/test-results/dynlink[-smpN].json`.

## 27. Ports (1.2): `make ports` (host) and `make ports-guest` (`tools/ports_test.py`)

`tools/ports.py test`: every port from an empty work tree (download if
needed, SHA-256 verified by `port verify`, extract, patch, build), then
one distfile corrupted on purpose must be refused (SHA-256 MISMATCH, nothing
extracted). Results: `build/test-results/ports-host.json`.

`tools/ports_test.py` (default `-smp 4`, 2 GiB): one NVMe disk carries the
ports tree, the distfiles of the ports to build, the sysroot (headers,
crt0.o, libc.so), the host-built ports and the 1.1 toolchain package
(relinked, D-1.2-10). On Aurora: every port's `TEST_CMD` must print its
`TEST_EXPECT` (run-*), then ten ports are built on Aurora with GNU make,
clang and ld.lld from verified distfiles and compared with the host build
by SHA-256 (build-*). Results: `build/test-results/ports-guest[-smpN].json`.
