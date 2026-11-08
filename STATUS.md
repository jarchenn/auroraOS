# Status — Aurora OS 0.8.0

Status values: **implemented+tested** (emulator evidence), **implemented+host-tested**
(unit tests only), **implemented, manual**, **incomplete**, **not implemented**.
"Emulator" means the real kernel running in QEMU 11.1.0 (TCG, `pc` machine);
"host" means portable modules compiled into host unit tests with ASan+UBSan.
The summary table is from the 0.8 run on 2026-11-07 (Windows 11 x86-64
host, 16 cores) on commit e6dbc52 (the last code change of 0.8; later
commits touch documentation only). Every guest suite was run at `-smp 1`
and at `-smp 4` (`AURORA_TEST_SMP=4`) and fails on any lock-validator
(`LOCKDEP`) report. The 30-minute SMP stress and the soak were **not**
re-run on 0.8 (their rows are the 0.7 results). Since 0.8 all UEFI boots use
the pinned OVMF. **All results are from QEMU; none from real hardware.**

## Summary of the final run

| Suite | Command | Result |
|---|---|---|
| Host unit tests | `make test` | 14/14 suites, 7840 checks, 0 failures (new: gpt 37, fat32 219, hid 59) |
| Image checks | `make check` | 27/27 (incl. 57 user programs: static, non-PIE, W^X) |
| Boot smoke | `make smoke` | 5/5 at -smp 1 and 5/5 at -smp 4 (incl. 128 MiB) |
| Guest interaction | `make integration` | 23/23 at -smp 1 and 23/23 at -smp 4 |
| Desktop (0.7) | `make desktop` | 10/10 at -smp 1 and 10/10 at -smp 4 |
| Persistent storage | `make storage` | 5/5 at -smp 1 and 5/5 at -smp 4 |
| Networking | `make network` | 9/9 at -smp 1 and 9/9 at -smp 4 |
| SMP + ACPI | `make smp` | 8/8, run twice (boot at 1/2/4/8, per-CPU work, TLB, power button, 120 s stress) |
| Hardware drivers in QEMU (0.8) | `make hardware` | 12/12 at -smp 1 and 12/12 at -smp 4 (emulated devices only) |
| SMP stress | `make stress` | (0.7 run, not repeated on 0.8) 1800 s at -smp 8: 552 fsstress runs, 62,983,200 bytes verified, 184 TCP transfers identical, 552 window open/close cycles, 0 panics, 0 lockdep reports |
| POSIX userland | `make posix` | 10/10 at -smp 1 and 10/10 at -smp 4 (incl. the Lua 5.4.9 test suite) |
| Soak | `make soak` | (0.7 run, not repeated on 0.8) 240 s at -smp 4, 1064 random actions, no panic or reset |

## Release 0.1 acceptance matrix

| # | Criterion | Status | Evidence |
|---|---|---|---|
| 1 | Boot via pinned Limine (12.9.3, base rev 6) | implemented+tested | smoke `boot-uefi-{128,256,512}M`, `boot-bios-256M` |
| 2 | Serial log, framebuffer diagnostic console, panic reporting | implemented+tested | smoke `panic-diagnostic` |
| 3 | IDT, exceptions, timer, keyboard, PS/2 mouse | implemented+tested | host `input` (3701 checks); every interaction scenario uses real PS/2 input via QMP |
| 4 | Page allocator, virtual layout, bounded heap | implemented+tested | host `memory` (2951 checks); `make check` W^X |
| 5 | Software desktop | implemented+tested | screenshots from the tests |
| 6 | Hit-testing, focus, drag, close/minimize/maximize | implemented+tested | `drag-overlap-focus`, `minimize-restore`, `launch-each-app` |
| 7 | Terminal, Files, Notes, Settings/About | implemented+tested | `launch-each-app`, `terminal-errors`, `notes-save-reopen-cat`, `theme-switch`, `menus` |
| 8 | Read-only initramfs + writable `/home` | implemented+tested | `readonly-save-keeps-edits`, host `fs` |
| 9 | Notes save → reopen → Files and Terminal read the same bytes | implemented+tested | `notes-save-reopen-cat` (104 B crc 336d4a95, 32 B crc 5e2fb704) |
| 10 | Reproducible build, tests, docs | implemented+tested on Windows; Linux path **not executed** | see "Not verified" |

## 0.2: user-process isolation

| Criterion | Status | Evidence |
|---|---|---|
| Ring-3 processes with their own page tables | implemented+tested | `process-memory-isolation`: two processes at the same VA 0x404000 see their own data; reads of kernel and HHDM addresses fault |
| Preemptive scheduling of user code | implemented+tested | `preemptive-concurrency`: a CPU-bound `spin` used 3356 ms of CPU while `counter` finished and the desktop opened Files |
| A crashing process does not crash the kernel | implemented+tested | `user-programs-and-faults` (NULL write, kernel read, stack overflow, #UD, #GP each kill only that process); `crash-does-not-stop-others` |
| Syscall pointer/length validation | implemented+tested | `badptr` (10/10 checks inside the guest) |
| ELF64 validation | implemented+host-tested | host `elf` (30 checks); the guest loads every `/system/bin` program |
| stdin, shell, Ctrl+C, kill | implemented+tested | `stdin-shell-ctrl-c` |
| Process memory reclaimed | implemented+tested | `process-memory-reclaimed`: free memory 239920 → 239920 KiB over 10 lifetimes |
| Desktop/apps as a user-space service | implemented+tested (0.7) | see the 0.7 table: display server and apps are processes; `kill-app`, `kill-display` |
| LAPIC timer / IOAPIC | implemented+tested (0.5) | see the 0.5 table |

## 0.3: persistent storage

| Criterion | Status | Evidence |
|---|---|---|
| VirtIO block driver with timeouts and error paths | implemented+tested | all storage scenarios; a timeout takes the disk offline (`EIO`) |
| Copy-on-write filesystem behind the VFS | implemented+tested | host `pfs` (61 checks: power loss after every block write, torn superblocks), host `vfs_disk` (89) |
| Saved content survives reboot | implemented+tested | `persist_across_reboot` (contents, mkdir, mv, rm) |
| Survives power loss | implemented+tested | `notes_save_survives_power_loss`; `crash_consistency_under_stress`: 4 hard QEMU kills mid-commit, every file complete, every round reported durable was present |
| Damaged disk not reformatted | implemented+tested | `damaged_disk_is_not_reformatted` |
| Delete and rename | implemented+tested | `persist_across_reboot`; host `fs`/`vfs_disk` |

The crash-consistency claim is limited to what was tested: QEMU process kills
with `cache=writeback`, plus the host model of a crash after every write.
Real disks that reorder writes across a FLUSH are not covered.

## 0.4: networking

| Criterion | Status | Evidence |
|---|---|---|
| virtio-net, ARP, IPv4 | implemented+tested | all network checks |
| DHCP | implemented+tested | `dhcp`: 10.0.2.15 / gw 10.0.2.2 / dns 10.0.2.3 |
| ICMP | implemented+tested | `icmp-ping` 3/3 |
| DNS | implemented+tested | `dns` (A after a CNAME, NXDOMAIN, literal) and a real lookup through slirp |
| UDP | implemented+tested | `udp-echo` 4/4 |
| TCP client | implemented+tested | `tcp-echo` 40000 B byte-identical; `kill-blocked-socket` |
| HTTP/1.1 client | implemented+tested | `http-fetch` 60000 B crc ed3095f1, 404 |
| TLS | **not implemented** | `https://` is refused with a message (TLS comes with 0.9) |
| TCP listen, congestion control, IPv6 | implemented+tested in 1.5 | see the 1.5 section |

## 0.5: SMP and ACPI

| Criterion (roadmap acceptance test) | Status | Evidence |
|---|---|---|
| Boots to the desktop with -smp 1, 2, 4 and 8 and reports the CPU count | implemented+tested | `boot-smp-{1,2,4,8}`: `@@SMP cpus=N`, every CPU's LAPIC timer advancing |
| Per-CPU counters show user processes running on every CPU | implemented+tested | `user-on-every-cpu`: 6 CPU-bound processes gained 358/409/411/405 user ticks on CPUs 0–3 |
| 30-minute stress at -smp 8 (CPU hogs, checksummed file writes, TCP to the host, window churn): no deadlock, no validator warning, all checksums match | implemented+tested | `stress` (1800 s): 525 `fsstress` runs, 59,893,050 bytes verified byte-for-byte and by CRC; 175 TCP transfers of 30,000 B identical; 525 window open/close cycles; 4 CPU hogs; 0 panics, 0 lockdep violations, 0 long holds (0.5 run). Re-run on 0.6: 507 runs, 57,839,250 bytes verified, 169 TCP transfers identical, 507 window cycles, 0 panics, 0 lockdep reports. A first 0.5 attempt failed on a test bug (it created a new directory per run until the 512-entry disk catalog was full); the test now reuses 24 directories |
| TLB test: a page unmapped on one CPU faults on another that just read it | implemented+tested | `tlb-shootdown`: 3/3 faults; the control without the IPI reads the stale page, so the test can detect a missing shootdown |
| Shutdown exits QEMU cleanly; saved files intact on the next boot | implemented+tested | `acpi-poweroff`, `power-button` |
| QEMU system_powerdown triggers the same clean shutdown | implemented+tested | `power-button`: SCI → sync → S5, file intact after reboot |
| ACPI reset reboots | **partial** | the FADT reset register is implemented, but QEMU's tables do not advertise one, so the guest uses the 8042 fallback (`reboot-resets-ramfs`); the register path itself is untested |
| All 0.1–0.4 suites pass at -smp 4 | implemented+tested | see the summary table |
| ACPI table parsing (RSDP/RSDT/XSDT/MADT/FADT/HPET), checksums | implemented+host-tested | host `acpi` (62 checks); UEFI (XSDT) and BIOS (RSDT) paths both boot |
| Per-CPU GDT/TSS/IST, GS-based per-CPU data | implemented+tested | all suites at -smp 4/8 (ring transitions with SWAPGS) |
| Lock-order validator, hold-time watchdog, sleep-with-spinlock check | implemented+tested | test build; 0 reports across every suite |
| Scheduler, allocator, heap, VMM free of the BKL | implemented+tested | own spinlocks (`sched`, `pmm`, `heap`, `vmm`) |
| User page-fault path free of the BKL | **not done** | a user fault kills the process and teardown takes the BKL (decision D-0.5-2) |
| AML interpreter (uACPI/LAI) | **not done** | `\_S5` byte scan (decision D-0.5-1) |
| Per-CPU run queues with load balancing | **not done** | one global queue with `on_cpu` ownership (decision D-0.5-3) |

## 0.6: POSIX-ish userland

| Criterion (roadmap acceptance test) | Status | Evidence |
|---|---|---|
| A cross-compiled program using printf, malloc, file I/O and pthread_create runs correctly | implemented+tested | `posix-c-program`: `posixtest` 17/17 (printf incl. `%e %g %.3f`, strtod, libm, 512 malloc blocks + 8 MiB, stdio and POSIX file I/O, mmap/mprotect, 8 threads x 20000 mutex increments, condvar producer/consumer, TLS + per-thread errno) |
| `cat file \| grep x \| wc -l > out` produces the right count | implemented+tested | `pipeline-count`: 30 lines, equal to the host's count of the same file; cat, grep and wc each exec'd |
| Ctrl-C kills the foreground program; the shell survives | implemented+tested | `ctrl-c-shell-survives`: `PTY_SIGNAL sig=2` to the shell's process group; spin exits with status 2, the same sh then runs `echo` |
| A child that segfaults is reported to its parent through waitpid status | implemented+tested | `segv-child-waitpid`: status 0xb (WIFSIGNALED, WTERMSIG = SIGSEGV), part of `proctest` 15/15 |
| 1,000 fork/exit cycles return the free-page count to its baseline | implemented+tested | `fork-1000`: 120480 -> 120480 pages (-smp 1), 120432 -> 120432 (-smp 4) (0.7 run); each child dirties 4 copy-on-write pages |
| A signal handler that clobbers registers leaves the interrupted computation unchanged after sigreturn | implemented+tested | `sigreturn-registers`: 193 (-smp 1) / 195 (-smp 4) SIGUSR1 handlers (0.7 run) from another process set every GPR, xmm0-8, xmm15 and the flags to garbage during an asm loop held in 13 GPRs + 8 xmm registers; the result equals the run with the signal blocked |
| A non-root process cannot open a root-owned file with mode 0600 | implemented+tested | `permissions`: `permtest` - after `setuid(1000)`: open for read/write, `access(R_OK)` EACCES; exec without x bit EACCES; chmod EPERM; create in a root 0755 dir EACCES; `setuid(0)` EPERM |
| rename and unlink results persist across a clean reboot | implemented+tested | `rename-unlink-reboot`: rename, rename over an existing file, unlink, mkdir+rename, rmdir, truncate; reboot via 8042; `rentest check` passed |
| A ported interpreter (Lua 5.4) builds and passes its test suite, or a documented subset | implemented+tested (subset) | `lua-test-suite`: Lua 5.4.9's `all.lua` with `_U=true` (the suite's own "portable, non-heavy" mode: skips `main.lua`, non-portable and memory-heavy parts) prints `final OK !!!` |
| Signals across CPUs (risk noted by the roadmap) | implemented+tested | the whole `make posix` suite passes at -smp 4 (10/10) |
| 0.6a ABI/toolchain: sysroot, argc/argv/envp/auxv, TLS via FS, FPU state | implemented+tested | `posixtest` TLS checks, sigtest xmm registers; `make check`: 51 user programs (0.7) static ET_EXEC, W^X; `abi_check.c` compile-time ABI agreement |
| 0.6b libc + OS layer, mmap/munmap/mprotect, clock_gettime, libm | implemented+tested | newlib 4.6.0 (620 libc + 359 libm sources); posixtest |
| 0.6c posix_spawn native, fork COW, execve, waitpid, orphans to init, threads + futex | implemented+tested | proctest (exec + cloexec, posix_spawn dup2 action, orphan getppid() == 1), forktest, posixtest |
| 0.6d descriptor table, dup/dup2, cloexec, O_NONBLOCK, fcntl, poll/select | implemented+tested | proctest (shared offset, FD_CLOEXEC, F_DUPFD, EAGAIN, poll) |
| 0.6e pipes (EOF, EPIPE/SIGPIPE), signals, masks, EINTR | implemented+tested | proctest pipe checks (incl. PIPE_BUF atomicity), sigtest |
| 0.6f unlink, atomic rename, mkdir/rmdir, truncate, readdir, per-process cwd | implemented+tested | rentest, posixtest, `sh` `cd`; host `vfs_disk` (rename replace/EXDEV/EBUSY) |
| 0.6g uid/gid, mode bits enforced in open and exec | implemented+tested | permtest; host `vfs_disk` `metadata_persists` (mode/owner survive remount) |
| 0.6h pty + line discipline, VT100-subset Terminal, shell with pipelines/redirection, coreutils | implemented+tested | `vt100-terminal` (CR+CSI K, BS, CSI C/D, TAB); `stdin-shell-ctrl-c` (echo, Backspace erase, Ctrl+D EOF); pipeline-count |
| Symlinks (optional) | **not implemented** | `symlink` ENOSYS, `link` EMLINK |
| Job control, dynamic linking, Linux ABI | **not implemented** (deferred by the roadmap) | stop signals ignored; shared memory came in 0.7 |
| User page faults off the BKL (open since 0.5) | **not done** | faults resolve under the BKL (D-0.6-6) |

System-call coverage: see the table in `docs/userland.md`.

## 0.7: Desktop maturity

| Criterion (roadmap acceptance test) | Status | Evidence |
|---|---|---|
| Golden-screenshot suite: text at three sizes, a resize sequence, both dialogs, within a set tolerance | implemented+tested | `make desktop`: `golden-text` (Settings > Appearance, text at 11/13/15/24 px), `resize-200-1600` (Notes at 200×150 and 1600×1000), `golden-dialogs` (save, open); tolerance: channel delta 8, at most max(0.1 %, 64 px) differing (a blinking caret is 36 px); goldens in `tests/golden/`, inspected by eye (D-0.7-9) |
| A window resized from 200×150 to 1600×1000 redraws correctly with no crash or leftover artifacts | implemented+tested | `resize-200-1600` at 1920×1200: each size acknowledged by Notes with a buffer of exactly that size (`WIN_ACK ... match=1`), both sizes match their goldens, and after 200×150 → 1600×1000 → 640×400 every pixel outside the window equals the empty desktop (menu bar, dock and cursor masked) |
| Text copied in the editor pastes into the terminal, including after the editor exits | implemented+tested | `clipboard-after-exit`: Notes copies 23 characters, exits (its `PROC_EXIT` seen), the Terminal pastes them from the display server's copy; `clipboard-copy-paste` (0.4 later item) also passes on the new stack |
| A file saved through the save dialog reopens with identical contents | implemented+tested | `save-dialog-roundtrip`: New Folder `docs`, save `roundtrip.txt` (51 B), save again → overwrite confirmation → Replace, reopen through the open dialog: same length and CRC |
| The second keymap produces accented characters through dead keys; Caps Lock toggles its LED | implemented+tested | `dead-keys-caps`: `keymap us-intl`, `'` `e` → é and `"` `u` → ü reach the shell (`@@TERM café über`); Caps Lock sends the LED command on and off, letters follow |
| Changing the resolution at runtime re-lays out every open window | implemented+tested | `resolution-relayout`: Settings > Display, 1024×768 → 800×600 with Terminal, Files, maximized Notes and Settings open: all four inside the new work area, Notes still maximized and refitted, resized windows redrew at their new size |
| Killing any app leaves the compositor and other apps running; killing the compositor leaves the kernel running and the session restartable | implemented+tested | `kill-app` (SIGKILL to Notes: window removed, Terminal still answers); `kill-display` (SIGKILL to the display server: init restarts it, Welcome reappears, a new Terminal runs a command, no panic) |
| 0.7a compositor rework: shared-memory surfaces, attach/commit, damage, z-order, focus, cursor layer, frame pacing | implemented+tested | protocol in `docs/desktop.md`; every desktop and interaction scenario runs on it; `posixtest` checks shared memory directly (fork-shared anonymous mapping, one shm object mapped twice, shared file mappings refused) |
| 0.7b TrueType text: glyph cache, gamma-correct AA, kerning, UTF-8, bitmap fallback, layout | implemented+tested | `golden-text` (UTF-8 accents at four sizes, kerned "AVATAR Wavy"); `FONTS truetype=1` at boot; fallback path: not exercised by a test (the fonts are always in the image) |
| 0.7c window management: configure/ack resize, min/max sizes, maximize/minimize, server-side decorations, focus, Alt-Tab | implemented+tested | `window-resize`, `minimize-restore`, `drag-overlap-focus`, `resize-200-1600`; Alt+Tab: implemented, not exercised by a test (Ctrl+Tab is) |
| 0.7d toolkit (label, button, text field, list, scroll view, menu; event loop, timers) | implemented+tested | the file dialogs and Settings' Display and Keyboard pages are built from it and driven by the tests; the scroll-view widget is implemented but no app uses it |
| 0.7e clipboard service with typed offers, kept by the server | implemented+tested | `clipboard-after-exit` (UTF-8 text only) |
| 0.7f open and save dialogs: browsing, new folder, overwrite confirmation | implemented+tested | `save-dialog-roundtrip`, `golden-dialogs` |
| 0.7g keymap files, configurable repeat, LEDs, wheel, text events | implemented+tested | `dead-keys-caps`, `wheel` (Terminal scrollback), `input-limits` (52-key burst); repeat rate/delay settable in Settings, not measured by a test |
| 0.7h runtime mode setting, clients re-laid out | implemented+tested | `resolution-relayout`, `resize-200-1600` (1920×1200); integer 2× scaling (optional): **not implemented** |
| 0.7i core apps on the toolkit (editor, file manager, settings; terminal moves too) | implemented+tested | Notes, Files, Settings, Terminal are separate processes using the client library and event loop; all interaction scenarios |

Bugs found while finishing 0.7: a new task loaded its FS_BASE and FPU state
when first switched in, before taking the BKL, so a thread or fork child
could enter user mode with the values its creator had not yet copied (seen
once at -smp 4 as a forked `sh` reading `%fs:0` = 0). Fixed in
`user_task_entry`, which reloads both once it holds the BKL; the 0.6 code had
the same race. The fonts made the initramfs too large for Limine at 128 MiB;
it is now zlib-compressed and inflated by the kernel (`kernel/lib/inflate.c`,
host test `inflate`, 195 checks).

Not covered by tests: the bitmap-font fallback, Alt+Tab, the scroll-view
widget, key-repeat timing, `Welcome` beyond opening and closing.

## 0.8: Real hardware

**Nothing in 0.8 has run on real hardware.** No reference machine was
available (0.8a), so every driver was tested on QEMU 11.1.0's model of the
device only (`make hardware`, decision D-0.8-1). The tables keep the two
apart.

### 0.8a reference machine

| Item | Status |
|---|---|
| Machine (model, firmware version) | **not started, needs the user**: no machine has been chosen or recorded |

### QEMU-verified (emulated devices)

| Sub-milestone / criterion | Status | Evidence (`make hardware`, QEMU models) |
|---|---|---|
| 0.8b serial console | implemented+tested (QEMU) | every suite (COM1) |
| 0.8b UDP log streaming | implemented+tested (QEMU) | `udp-log-streaming`: `netlog=10.0.2.2:PORT`, a host UDP socket received the log from its first line, all boot milestones and a line written after boot, nothing dropped |
| 0.8b panic log that survives a warm reboot | implemented+tested (QEMU) | `panic-log-warm-reboot`: `echo panic > /dev/pstore`, QMP `system_reset`; the next boot printed the report (`pstore| ...`) and `/dev/pstore` returned it with the previous boot's log, under OVMF and under SeaBIOS |
| 0.8c UEFI boot through OVMF in CI | implemented+tested (QEMU) | `uefi-ovmf-boot` on the pinned, hash-verified OVMF edk2-stable202605-r1; every UEFI boot of every suite uses it |
| 0.8d MSI-X, MSI, INTx fallback | implemented+tested (QEMU) | `storage-irq-modes`: NVMe on MSI-X (3 vectors), AHCI on MSI; `pci=nomsix`, `pci=nomsi` force INTx (shared line); in every mode `irq_waits == commands`, `irq_missed = 0` |
| 0.8d AHCI | implemented+tested (QEMU `ich9-ahci` + `ide-hd`) | `storage-irq-modes`: 1500-sector pattern written in 1-128-sector requests, read back in other sizes, CRC equal |
| 0.8d NVMe (admin queue, I/O queue pairs, PRP lists, MSI-X completions) | implemented+tested (QEMU `nvme`) | `storage-irq-modes`: 2 I/O queue pairs, PRP lists used, MSI-X vectors 0 (admin) and 1 (I/O) fired for every completion |
| 0.8d GPT | implemented+tested (QEMU + host) | `gpt-partitions` (table from an independent Python writer; damaged primary uses the backup); host `gpt` |
| 0.8e xHCI, enumeration, hubs | implemented+tested (QEMU `qemu-xhci`, `usb-hub`) | `usb-hid-no-ps2`: keyboard enumerated behind a full-speed hub (route string, depth 1) |
| 0.8e HID keyboard and mouse (boot protocol, report-descriptor parser) | implemented+tested (QEMU `usb-kbd`, `usb-mouse`) | `usb-hid-no-ps2` with `-machine i8042=off` (no PS/2 controller at all): Terminal opened and a command typed over USB; mouse in the report protocol moved the cursor and scrolled; host `hid` |
| 0.8e USB mass storage (bulk-only) | implemented+tested (QEMU `usb-storage`) | `usb-mass-storage`; `install-and-boot` boots OVMF from it |
| 0.8f FAT32 write support | implemented+tested (QEMU + host) | host `fat32`; OVMF and Limine boot from the ESP it writes |
| 0.8f installer (GPT + ESP + OS partition, bootloader) | implemented+tested (QEMU disk images only) | `install-and-boot`: live image on a USB stick, `install --yes nvme0`, NVMe booted with the stick removed, `/home` on the new partition, a file intact after a power cycle |
| 0.8g e1000e behind the 0.4 stack | implemented+tested (QEMU `e1000e`) | `e1000e-network`: the network suite on the 82574L model, plus MSI-X counters |
| 0.8g RTL8168 | **deferred** | QEMU has no model; an untested driver was not written (D-0.8-12) |
| 0.8h Intel HDA, codec walk, 48 kHz 16-bit stereo, mixer service, WAV playback | implemented+tested (QEMU `intel-hda` + `hda-duplex`) | `hda-wav-playback`: 48000 frames at 100 % and at 50 % volume bit-exact in QEMU's wav capture |
| 0.8i invariant-TSC check, HPET calibration, RTC | implemented+tested (QEMU) | `time-hpet-tsc-rtc`: TSC calibrated against HPET; TSC, HPET and the host agree; RTC near host time; `qemu64` reports no invariant TSC, so the TSC is not used as a clock |
| 0.8i display | unchanged | GOP framebuffer through Limine (0.1); native GPU drivers deferred by the roadmap |

### Real-hardware acceptance tests

| Roadmap acceptance test | Status |
|---|---|
| Boots from a USB stick on the reference machine to the desktop | **not run (no hardware)** |
| USB keyboard and mouse work with legacy USB emulation disabled in firmware | **not run (no hardware)** (QEMU analogue: `usb-hid-no-ps2`) |
| Installs to the internal disk and boots from it with the USB stick removed | **not run (no hardware)** (QEMU analogue: `install-and-boot`) |
| A file saved on the internal disk is intact after a reboot | **not run (no hardware)** (QEMU analogue: `install-and-boot`) |
| DHCP, DNS and an HTTP fetch succeed over the wired NIC | **not run (no hardware)** (QEMU analogue: `e1000e-network`) |
| A WAV file plays through the headphone jack or speakers | **not run (no hardware)** (QEMU analogue: `hda-wav-playback`) |
| A forced panic leaves a readable log after reboot | **not run (no hardware)** (QEMU analogue: `panic-log-warm-reboot`) |
| The 0.1-0.7 matrix passes on the machine, with dated results | **not run (no hardware)** |
| UEFI boot through OVMF passes in CI, and all QEMU suites still pass | implemented+tested: see the summary table |

Bugs found in earlier code while doing 0.8: the C library (0.6) sized the
TLS block with 16-byte rounding while the linker places variables with the
segment's own (8-byte) alignment, so in programs whose TLS size was not a
multiple of 16 every thread-local variable was read 8 bytes off (the
installer saw `stderr` as NULL and crashed in its first `fprintf`); fixed in
`user/libc/src/start.c`, checked by `stderrtest` (`libc-tls-regression`).
Limine leaves the kernel file in bootloader-reclaimable memory, which 0.1
reclaims; the pages are now taken back for `/dev/boot/kernel`.

Not covered by tests: keyboard LEDs over USB (SET_REPORT is sent; QEMU
shows no LED state), hot-plug on hub ports (root ports only), endpoint-halt
recovery, NVMe namespaces other than 1, AHCI ATAPI, interrupt delivery to
CPUs other than the boot CPU.

## 1.0d release engineering

Branch `roadmap-1.0-release` (from `roadmap-0.8`). Decisions D-1.0-1..8,
procedure in `docs/release.md`. AURORA_VERSION stays 0.8.0.

| Item | Status | Evidence |
|---|---|---|
| Reproducible builds: two clean builds in different directories are byte-identical | implemented+tested (Windows host) | `tools/repro_test.py --release` on commit 2ca9e07 (HEAD export, both trees downloaded their own dependencies): **PASS**, 1670 files identical, 341 bookkeeping files equal after replacing the build path, 0 different, 0 missing; release image `ff3ba596...`, USB image `60e11c86...`, kernel `6ae4d6b1...`, SHA256SUMS `f1473818...` identical in both |
| Fixed timestamps (`SOURCE_DATE_EPOCH`), build ID (`AURORA_BUILD_ID`) | implemented+tested | FAT entries take the epoch; both repro builds set them from the commit |
| Deterministic image creation (initramfs order, zlib level, FAT layout, MBR/volume IDs, Limine stage 2, source tarball) | implemented+tested | repro test compares every file; GPT GUIDs are made at install time in the guest, not at build time |
| Build paths removed from outputs (`-ffile-prefix-map`, `-fdebug-compilation-dir`, forward-slash `.S` paths) | implemented+tested | first run on 0.8: 1145 of 1570 files differed; after the fix 0 (D-1.0-2); no build path in `kernel.elf`, images, `libc.a` or user programs |
| Pinned toolchain | implemented+tested | LLVM 23.1.5, Python 3.12.10, zlib 1.3.1 (`aurora_env.py`); `make release` refuses others. Found: llvm-mingw's clang 23.1.4 came first on `PATH` and was used before (D-1.0-3) |
| Pinned container | **written, not verified here** | `Dockerfile` (base image digest, Debian snapshot, LLVM and zlib by SHA-256). The host has no Docker or Podman, so it was never built; container-vs-host identity is unknown |
| Versioned QEMU and USB-installer images, kernel ELF, source tarball | implemented+tested (QEMU) | `make release`; `make release` on commit dc2281f, then `tools/release_test.py`: **8/8** (checksums + signature, tampered `SHA256SUMS` rejected, no private key among 363 tracked files, release notes, source tarball = tracked files, QEMU image to the desktop under OVMF and SeaBIOS, USB image to the desktop from `usb-storage` behind xHCI with no other disk) |
| `SHA256SUMS` and its signature | implemented+tested | OpenSSH `ssh-keygen -Y sign` (Ed25519); key generated locally outside the repo, public key in `release/`; release_test verifies it, rejects a modified `SHA256SUMS`, and finds no private key in the 300+ tracked files |
| Release notes, `CHANGELOG.md`, `KNOWN-ISSUES.md` | implemented | `tools/release_notes.py` (CHANGELOG section + known issues + checksums + toolchain); KNOWN-ISSUES seeded from this file |
| `make release`, `make release-test`, `make repro`, `make perf` | implemented | `tools/build.py release` dispatches to `tools/release.py` |
| ISO image | **not made** | the project has no ISO; the raw images boot from disk and USB (D-1.0-6) |
| `make dist` reproducible | **no** | its zip stores file modification times; release artifacts replace it (D-1.0-6) |

Suites on the 1.0d/1.0g code (2026-11-07, same host, built with LLVM
23.1.5). Every suite ran on commit 2ca9e07; the desktop suite failed
there at both CPU counts (9/10: `resize-200-1600` captured Notes before
the last typed key had arrived, a test race on the busy host) and was
re-run on 85b43bb, which only adds a wait for that key to
`tools/desktop_test.py`. 85b43bb is the last code commit.

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| Host unit tests (`make test`) | 14/14 suites, 7840 checks, 0 failures | n/a |
| Image checks (`make check`) | 27/27 (58 user programs) | n/a |
| Smoke | 5/5 | 5/5 |
| Interaction | 23/23 | 23/23 |
| Desktop | 10/10 (85b43bb; 9/10 on 2ca9e07) | 10/10 (85b43bb; 9/10 on 2ca9e07) |
| Storage | 5/5 | 5/5 |
| Network | 9/9 | 9/9 |
| POSIX | 10/10 | 10/10 |
| SMP (boots at 1/2/4/8 itself) | 8/8 | 8/8 |
| Hardware drivers in QEMU | 12/12 | 12/12 |
| Release artifacts (`make release-test`) | 8/8 | n/a |
| Reproducibility (`repro_test.py --release`) | PASS | n/a |

The 30-minute stress and the soak were not re-run.

The reproducibility claim covers one host and one toolchain: different
checkout paths and path lengths, separate dependency downloads, different
time zones and temporary directories, builds run one after the other. A
build on another host (Linux, the container) has not been compared.

## 1.0g performance baseline

**QEMU numbers, not hardware numbers.** Measured 2026-11-07 on a Windows
11 Pro (10.0.26300) host, AMD Ryzen 7 5800X (8 cores / 16 threads, 32 GiB),
QEMU 11.1.0 (TCG, `pc`, `-cpu qemu64,+nx`, 256 MiB, pinned OVMF), release
build of commit 2ca9e07, `-smp 1`, 5 fresh boots each (`tools/perf_test.py
--runs 5`, `build/test-results/perf-smp1.json`). The host was shared with
other agents' builds and QEMU suites: total CPU load during the runs had a
median of 47 % (14-100 %, `typeperf`). Treat the spread as part of the
baseline. Times use the guest TSC (3.793 GHz, measured against the host
clock in every run; D-1.0-9).

| Metric | Median | Min | Max | Spread |
|---|---|---|---|---|
| Boot: QEMU start to the kernel's first serial line (OVMF + Limine, 1 s menu) | 6.09 s | 5.91 s | 7.31 s | 23 % |
| Boot: QEMU start to `AURORA_DESKTOP_READY` | 7.48 s | 7.22 s | 8.77 s | 21 % |
| Boot: kernel to desktop | 1.39 s | 1.04 s | 1.47 s | 30 % |
| System call round trip (`getppid`) | 1.25 µs | 1.13 µs | 1.38 µs | 20 % |
| Context switch, pipe ping-pong between two processes (per switch, half a round trip) | 109 µs | 100 µs | 125 µs | 23 % |
| Context switch via `sched_yield` between two processes (per yield; 1.00 kernel switch each) | 16.9 µs | 13.9 µs | 18.6 µs | 28 % |
| PFS write + `fsync`, 24 x 64 KiB files | 6250 KiB/s | 874 KiB/s | 6363 KiB/s | 88 % |
| PFS read of the same files (served from memory, see below) | 134 MiB/s | 46 MiB/s | 139 MiB/s | 69 % |
| TCP guest -> host, 4 MiB through slirp | 554 KiB/s | 381 KiB/s | 577 KiB/s | 35 % |
| TCP host -> guest, 4 MiB through slirp | 504 KiB/s | 426 KiB/s | 511 KiB/s | 17 % |
| Compositor frame, full screen 1024x768 (median of 120 frames) | 21.0 ms | 20.6 ms | 22.3 ms | 8 % |
| Compositor frame, full screen, 90th percentile | 23.0 ms | 21.9 ms | 49.1 ms | 118 % |
| Compositor frame, cursor motion only (median of ~160 frames) | 51 µs | 50 µs | 66 µs | 31 % |
| Compositor frame, cursor motion, 90th percentile | 82 µs | 61 µs | 103 µs | 51 % |

Notes on the numbers:

* Run 3 was the slow outlier for PFS (874 KiB/s write, 46 MiB/s read),
  TCP and the full-screen p90; the cause was not identified (per-run host
  load was not recorded). The other four runs agree within a few per cent
  on those metrics.
* `/home` keeps file contents in memory (at most 2 MiB in total, which is
  why the file test uses 1.5 MiB) and PFS writes them to the virtio disk
  on `fsync`; the read figure is therefore system-call and copy speed, not
  disk speed.
* A pipe round trip costs 12.0 kernel context switches, against 1.00 per
  `sched_yield` (the kernel's own switch counter), and the pipe figure is
  about 6x the yield figure: a blocked pipe reader is evidently not
  switched to directly. Not investigated further; a 1.0a triage item.
* **The guest's clock runs slow under TCG.** `CLOCK_MONOTONIC` counts PIT
  interrupts (D-0.8-9); during these runs it advanced 0.27x as fast as the
  host clock (0.265-0.275), so timings taken with it would be wrong by
  that factor (an earlier draft of the benchmark used it and reported
  ~4x too-fast system calls). Recorded in KNOWN-ISSUES.md; the benchmarks
  use the TSC.
* Only `-smp 1` was measured. Frames are paced at most every 16 ms, so the
  full-screen run is compositor cost, not a frame rate.

## 1.0e: upgrade and rollback (branch `roadmap-1.0-docs`)

All results are from QEMU (OVMF, NVMe, USB sticks); none from real
hardware. Version A = the `test` build (0.8.0); version B = the same tree
built into `build/upgrade-b` with the tag `+upgrade-b` (D-1.0-54).

| Criterion | Status | Evidence |
|---|---|---|
| The installer detects an existing install and upgrades it | implemented+tested (QEMU) | `upgrade-and-rollback`: B's live stick runs `install --yes nvme0` on A's disk: `@@UPGRADE ok=1 gen=2 prev_gen=1`; `install --status` lists entry 2 as A |
| Upgrading replaces kernel, initramfs and loader; user data preserved; `/home` never reformatted | implemented+tested (QEMU) | the Aurora partition's CRC is identical before and after the upgrade; every PFS entry (path, type, mode, owner, mtime, content: a text file with mode 0600, a 40000-byte binary written by Lua, a copied program, Notes' folder) identical after the upgrade, after booting B, after booting A again; the ESP's new kernel/initramfs are byte-identical to B's build, the fallback's to A's |
| The system runs B after the upgrade | implemented+tested (QEMU) | kernel banner and `uname -a`: `0.8.0+upgrade-b`; B saved a file that A later read |
| The boot menu keeps the previous kernel and system image as a fallback; selecting it boots A with the files intact | implemented+tested (QEMU) | `default_entry: 2` (patched in the image, D-1.0-53) boots `0.8.0` with every file; Down + Enter in Limine's menu does the same; screenshot `docs/screenshots/boot-menu-after-upgrade.png` |
| Upgrade safety: new files under unused names, menu switched atomically, a power cut leaves a bootable entry | implemented+tested | host `espboot`: a power cut after **every** sector write of an upgrade (230 cut points): the ESP mounts, every entry's files are complete and match its version, a re-run finishes with no lost clusters. Guest `upgrade-power-cuts`, 10 QEMU kills each at -smp 1 and -smp 4 (below) |
| Installs made by 0.8 are upgraded | implemented+host-tested | host `espboot` `upgrade_from_08_layout` (the 0.8 menu and file names); not run in QEMU with a 0.8-built disk |
| PFS format version; old images migrate forward | implemented+tested | the superblock version is now the format version (2, D-1.0-52); host `pfs` `format_versions`; guest `pfs-v1-migration`: a harness-written format-1 disk boots, `@@PFS ... version=2 migrated_from=1`, contents identical, no second migration |

QEMU kill points (`upgrade-power-cuts`; "step N" = `install --stop-after=N`
then kill; timed = killed that long after the harness saw the step on the
serial log). After every one: each menu entry's kernel is complete, the
Aurora partition is unchanged, the NVMe disk boots to the desktop with
`/home` intact, and re-running the upgrade finishes.

| Cut | Boots | Re-run cleaned up (-smp 1 / -smp 4) |
|---|---|---|
| after step 1 (clean) | A | nothing |
| after step 2 (kernel written) | A | 1 stale file |
| after step 3 (initramfs written) | A | 2 stale files |
| after step 4 (menu switched) | B | nothing |
| after step 5 (loader replaced) | B | nothing |
| clean + 0 ms (inside the kernel write) | A | 32 / 544 orphan clusters |
| clean + 60 ms (inside the kernel write) | A | 416 / 928 orphan clusters |
| clean + 150 ms (inside the kernel write) | A | 1952 / 2336 orphan clusters |
| clean + 300 ms (kernel complete) | A | 1 stale file |
| kernel + 100 ms (inside the initramfs write) | A | 1 stale file + 2065 / 1425 orphan clusters |

Honest limits: no timed kill landed inside the menu switch or the loader
replacement (they take milliseconds); those windows are covered by the
host test's every-write cuts only. QEMU process kills do not model disks
that reorder writes across a flush. Bug found and fixed: FAT32 entries
could reach the disk before their FAT chain (D-1.0-51).

## 1.0f: documentation (branch `roadmap-1.0-docs`)

| Item | Status | Evidence |
|---|---|---|
| User guide (install from USB and in QEMU, desktop and apps, shell basics, upgrade/rollback) | written + executed in QEMU | `docs/user-guide.md`; `guide_test.py user-guide-walkthrough` follows sections 2, 5, 6 on the `tools/vm.py` machine (test build of the image); the upgrade section is executed by `upgrade_test.py` |
| Fresh install from the USB image using only the guide, on the reference machine | **not run (no hardware)** | |
| Developer guide (build, tests, a toolkit app, syscall reference; ABI not frozen) | written + example tested | `docs/developer-guide.md`; the Greeter app (`user/gui/apps/greeter`) is built into `/system/bin` and tested by `guide_test.py toolkit-example` |
| Syscall reference generated from the table and ABI header, covering every call; a host test fails when stale | implemented+tested | `docs/syscalls.md` (89 calls, 43 errno values) from `tools/gen_syscall_ref.py`; `build.py test` runs `--check` (verified to fail on a modified file); the generator also fails if the enum and the dispatcher disagree |
| Supported-hardware list | written | `docs/supported-hardware.md`: QEMU device models tested; no physical machine verified |
| Security bug reporting policy | written | `SECURITY.md`; the contact line is a placeholder for the maintainer |
| Architecture overview | rewritten | `docs/architecture.md` |
| Interface-freeze documents (1.0b) | **not started** (waits for 0.9's syscall changes) | |

What writing and following the guide uncovered (fixed unless noted):
the live image's menu entry was still titled "Aurora OS 0.1"; Settings >
About said "No audio or USB"; the Terminal's built-in `uname` ignores `-r`
(the guide uses `uname -a`); the Terminal's own parser knows double quotes
only and hands lines with `| < > ; $ * &&` to `sh` (now stated in the
guide); `sh` has no `$((...))` arithmetic (not fixed; the guide does not
claim it); apps outside the dock show "App" in the menu bar (not fixed);
long Terminal lines wrap in the `@@TERM` markers (test harness adjusted).
The desktop suite's resize scenario was timing-dependent under host load
(keys still queued at the first resize; fixed in the test).

### Final run of this branch (2026-11-07, Windows 11 host, QEMU 11.1)

All guest suites were run at `-smp 1` and `-smp 4` on commit b3becd6
(code as of f1c940d; later commits change only `tools/desktop_test.py`
and documentation), both chains concurrently with other agents' QEMU
runs on the same host. The two failures of that run were re-run on
a882303 (the desktop-test fix) and pass.

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| host (`build.py test`) | 16/16 (15 C suites, 11496 checks, 0 failures; syscall reference current) | - |
| check | 27/27 | - |
| smoke | 5/5 | 5/5 |
| integration | 23/23 | 23/23 |
| desktop | 9/10 in the chain (resize race), 10/10 re-run on a882303 | 9/10 in the chain, 10/10 re-run on a882303 |
| storage | 5/5 | 5/5 |
| network | 9/9 | 9/9 |
| posix | 10/10 | 10/10 |
| smp | 8/8 | 7/8 in the chain (stress: a window-open marker timed out under host load), 8/8 re-run on a882303 (stress 120 s at -smp 8: 36 fsstress runs, 4,086,000 bytes verified, 0 panics, 0 lockdep reports) |
| hardware | 12/12 | 12/12 |
| upgrade (`tools/upgrade_test.py`) | 3/3 | 3/3 |
| guide (`tools/guide_test.py`) | 2/2 | 2/2 |

## Integration of 1.0d/1.0g and 1.0e/1.0f (branch `integration`)

`roadmap-0.8` + `roadmap-1.0-release` + `roadmap-1.0-docs`, merged with
`--no-ff`. Fixes made on the merged tree:

* Reproducibility with the 1.0e knobs: a build with an `AURORA_BUILD_DIR`
  outside the tree put that path into `kernel.elf` and `aurora.img`. The
  external directory is now mapped to `./build` (build-directory paths go
  to clang with forward slashes); `repro_test.py --external-build-dir
  --version-tag +repro` checks it, and `repro_test.py` ignores a caller's
  `AURORA_BUILD_DIR`/`AURORA_VERSION_TAG`.
* Test races found under host load (no retries added): smp stress churn
  (single-instance apps: wait for the app's own window and its exit);
  interaction reboot (the new session's Welcome took the focus);
  interaction `move_to` (one confirmed PS/2 step at a time: QEMU keeps
  motion it cannot queue until the next input event); hda-wav-playback
  (QEMU's hda-codec drops whole 2048-frame blocks under host load, now
  traced with `-trace hda_audio_overrun` and allowed only as traced; guest
  underrun silence allowed only as counted).
* Not fixed, seen only under deliberate 2x CPU oversubscription (20-32
  busy loops on the 16-thread host, beyond normal load): a `LOCKDEP: pmm
  held for N ms` hold-time warning (the 200 ms watchdog runs on host
  time, so a descheduled vCPU trips it) and most interaction scenarios
  timing out. Neither occurred in the runs below.

### Final run (2026-11-07, Windows 11 host, QEMU 11.1, other agents' QEMUs running)

All on commit aebabfc, the chain sequential (`-smp 1` then `-smp 4`).

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| host (`build.py test`) | 16/16 (11496 checks; syscall reference current) | 16/16 |
| check | pass | pass |
| smoke | 5/5 | 5/5 |
| interaction | 23/23 | 23/23 |
| desktop | 10/10 | 10/10 |
| storage | 5/5 | 5/5 |
| network | 9/9 | 9/9 |
| posix | 10/10 | 10/10 |
| smp | 8/8 | 8/8 |
| hardware | 12/12 | 12/12 |
| upgrade | 3/3 | 3/3 |
| guide | 2/2 | 2/2 |

Once each: `tools/perf_test.py` passed (5 runs; boot to desktop
7.9-8.8 s, host CPU load median 68 %); `tools/repro_test.py` PASS (1676
files identical, 351 bookkeeping files differ only by path, 0 differ);
`repro_test.py --external-build-dir --version-tag +repro` PASS (same
counts); `make release` (signed, `Good "aurora-release" signature`) and
`tools/release_test.py` 8/8.

## 1.5: networking expansion (branch `roadmap-1.5`)

Built on `integration` (0.8 + 1.0d/e/f/g). **QEMU results only** (slirp
user networking, and a fake link for crafted packets); no real network
hardware. Decisions D-1.5-1..13; design in `docs/networking.md`; tests in
`docs/testing.md` section 12.

| Item | Status | Evidence |
|---|---|---|
| IPv6: link-local + SLAAC + RFC 8981 temporary addresses, DAD, router solicitation | implemented+tested | `ipv6-http-fetch`: on `ipv6=on,ipv4=off` the guest forms fe80::5054:ff:fe12:3456, fec0::5054:ff:fe12:3456 and a temporary fec0:: address, no IPv4 lease; host `net6` suite |
| Neighbor discovery (NS/NA, RA options, DAD), ICMPv6 echo | implemented+tested | `ipv6-http-fetch` (ping -6 fec0::2), `frag-reassembly` (the fake peer answers the guest's NS); `net6` (RA/NS/NA/RS validation and building) |
| Dual-stack sockets (AF_INET6 with v4-mapped peers, IPV6_V6ONLY, AF_INET) | implemented+tested | `listen-accept` (peers `[::ffff:10.0.2.2]` on a dual-stack listener, `10.0.2.2` on an IPv4 one); the BSD API in libc (getaddrinfo, ...) used by fetch, tcpserv, udpserv, dbclient |
| DNS AAAA | implemented+tested | `ipv6-http-fetch`: AAAA lookup against a host DNS server over IPv6, A finds nothing; `net6` `dns_aaaa` |
| HTTP fetch on an IPv6-only network (**acceptance**) | implemented+tested | `ipv6-http-fetch`: 50000 bytes by name (AAAA) and 16 bytes by `[fec0::2]` literal from a server bound to `::`, CRCs match, source = the temporary address |
| TCP listen/accept | implemented+tested | `listen-accept`: 4 connections from the host through hostfwd, 1 / 100000 / 300000 bytes echoed byte-identically, guest CRCs match |
| Window scaling, SACK | implemented+tested | `tcp-sack-wscale` (a scripted peer on the fake link): both negotiated in the SYN-ACK, SACK blocks for a hole, the peer's scale-7 window respected (at most 12800 bytes outstanding); host `tcpopt` |
| Congestion control: **NewReno** (RFC 5681/6582) with SACK recovery (RFC 6675 simplified) | implemented+tested | `tcp-sack-wscale`: a withheld segment is resent after SACK duplicate ACKs with no timeout (guest counters fast retransmit 1, timeouts 0); host `tcpopt` `newreno` checks each window rule; partial-ACK and multi-hole recovery are covered by host tests and the fuzzer only (slirp negotiates neither SACK nor window scaling and rarely loses a segment) |
| RTO per RFC 6298 (Karn, 1 s min, backoff) | implemented+host-tested | `tcpopt` `rto` (worked values) |
| Fragment reassembly, IPv4 and IPv6, overlapping and malicious fragments | implemented+tested | `frag-reassembly`: slirp-fragmented UDP of 2000-30000 bytes; 13 crafted datagrams over a fake link, exactly the 7 valid ones delivered, counters exact; host `frag` (10370 checks); fuzz `frag`, `net6_rx` |
| Stateful packet filter, `pfctl` + pf.conf | implemented+tested | `packet-filter`: inbound block/pass, outbound EPERM, default-block with state, disable; host `pf` (592 checks); fuzz `pfconf` |
| Sustained TCP throughput above the 1.0 baseline (**acceptance**) | implemented+tested | `tcp-throughput`, table below |
| SSH client: Dropbear 2026.94 ported (dbclient, dropbearkey) | implemented+tested | `ssh-session` (**acceptance**: an SSH session to another machine, the host): password and Ed25519 public-key logins, a command's output, 60000 bytes of stdin hashed on the host; `dbselftest` known answers |
| Dropbear seeded from getrandom (stopgap source until 0.9) | implemented, **weak source** | D-1.5-4: SYS_GETRANDOM is still the 0.6 xorshift/TSC generator |
| SSH server (optional) | **not implemented** | D-1.5-10: needs crypt(), logins, privilege separation |
| Wi-Fi | **evaluation only** | `docs/wifi-evaluation.md` (Intel AX200/AX210; no driver, D-1.5-12) |
| Fuzz targets: IPv6, ICMPv6/ND, TCP options (SACK, window scale), reassembly (+ pf.conf, the full receive path) | implemented+tested | `tools/net_fuzz.py`, table below; `fuzz-replay` in network2 |
| Randomness through one replaceable function | implemented | `net_random_bytes()` (kernel/net/netrand.c): ISNs, ports, DNS IDs, temporary addresses |
| User memory only through copy helpers | implemented | every 1.5 system call (kernel/core/syscall.c) uses copy_from_user/copy_to_user/copy_string_from_user |

### TCP throughput (1.5) against the 1.0g baseline

Measured the 1.0g way (`tools/perf_test.py`'s host sink/source and TSC
timing; release build, `-smp 1`, 256 MiB, pinned OVMF, 4 MiB each way
through slirp), 5 fresh boots per NIC, in the final run below
(`network2_test.py` scenario `tcp-throughput`,
`build/test-results/network2-throughput.json`). The host was shared with
other agents' QEMU suites: total CPU load median 99 % (81-100 %,
`typeperf`), about twice the load of the 1.0g measurement (47 %).

| NIC | Direction | 1.0g baseline (median) | 1.5 median | min - max | spread | x baseline |
|---|---|---|---|---|---|---|
| virtio-net | guest -> host | 554 KiB/s | **11,085 KiB/s** | 10,815 - 12,821 | 18 % | 20x |
| virtio-net | host -> guest | 504 KiB/s | **14,635 KiB/s** | 14,120 - 15,616 | 10 % | 29x |
| e1000e | guest -> host | (1.0g measured virtio-net only) | **9,883 KiB/s** | 8,393 - 10,622 | 23 % | 18x vs 554 |
| e1000e | host -> guest | | **14,874 KiB/s** | 10,274 - 19,416 | 62 % | 30x vs 504 |

Why: in 1.0 the sender kept at most 8 segments in flight and the receive
window was 16 KiB, and the network task handles the NIC only every ~4 ms
(slower in guest time under TCG), so each 4 ms round carried at most
~12-16 KiB. 1.5 has 128 KiB buffers, a congestion window that grows
from 10 segments, delayed ACKs per receive batch and 128-entry NIC rings.
slirp offers neither window scaling nor SACK (the guest's TCP_INFO in
`listen-accept` shows `snd_wscale=0 sack=0`), so the window on these
connections tops out at 64 KiB. An earlier run of the same measurement (same code except the
tcpserv/test additions, host load 95 %) gave 12,033 / 15,469 KiB/s on
virtio-net and 11,128 / 21,708 KiB/s on e1000e (medians).

### Fuzzing (libFuzzer + ASan + UBSan, Windows host)

| Target | What | Executions | Findings |
|---|---|---|---|
| ipv6 | header chain, extension headers, ND of the payload, address text round trip | 9,234,452 in 121 s | none |
| icmpv6_nd | RA/NS/NA/redirect and option parsing, builders | 21,892,665 in 181 s (after the fix) | 1, in the harness itself (it passed a 5-byte buffer as a 6-byte MAC); kept as a regression seed |
| tcp_options | option parsing and rebuilding, SACK scoreboard against a bitmap model | 407,787 in 121 s | none |
| frag | fragment streams, policy invariants | 904,432 in 121 s | none |
| pfconf | parser, format/parse round trip, rule/state engine | 634,112 in 121 s | none (a round-trip mismatch for v4-mapped IPv6 literals was found by reading the target, not the fuzzer; such literals are now refused) |
| net6_rx | the real receive path (stack.c, ipv6.c, tcp.c, frag.c, pf.c) with stubs | 850,481 in 121 s and 1,187,704 in 181 s | none |

### Final run (2026-11-08, Windows 11 host, QEMU 11.1, other agents' QEMUs running)

The images were built from commit c13302b (the 1.5 code). Every suite
ran sequentially at `-smp 1`, then at `-smp 4`. Two existing tests had
races under the host load (median 99 % CPU) that this run exposed; both
were fixed with real signals (no retries) in test-only commits 6e4b3ef
and 5e6e718, and the affected suites were run again with those scripts
on the same images (right-hand column, "rerun").

| Suite | -smp 1 | -smp 4 | rerun (test fixes, same images) |
|---|---|---|---|
| host (`build.py test`) | 20/20 suites (new: net6, frag, tcpopt, pf) | 20/20 | |
| check | pass (68 user programs) | pass | |
| smoke | 5/5 | 5/5 | |
| interaction | 22/23: `input-limits` typed into Notes before its window had the focus (the key went to the Terminal) | 23/23 (already with the fix) | 23/23 at -smp 1 and 23/23 at -smp 4 |
| desktop | 10/10 | 10/10 | |
| storage | 5/5 | 5/5 | |
| network | 9/9 | 8/9: `dhcp`: the Welcome window took the focus after the Terminal opened and swallowed `ifconfig` | 9/9 at -smp 1 and 9/9 at -smp 4 |
| **network2 (1.5)** | **8/8** | **8/8** | |
| posix | 10/10 | 10/10 | |
| smp | 8/8 | 8/8 | |
| hardware | 11/12: `storage-irq-modes`, `pci=nomsix` boot: the kernel logged "nvme: queue 1: command 1 timed out" under the host load and the scenario reported its block tests failed (the cause was not investigated further; that boot has no network device) | 12/12 (incl. `e1000e-network`) | 12/12 at -smp 1 and 12/12 at -smp 4 |
| upgrade | 3/3 | 3/3 | |
| guide | 2/2 | 2/2 | |

Once each, on commit c13302b: `tools/repro_test.py --copy-deps` PASS
(2999 files identical, 387 bookkeeping files differ only by the build
path, 0 differ). The fuzzing runs in the table above used the same
network sources (they ran before the work was squashed into commits).

Throughput at `-smp 4` (same run, not comparable with the `-smp 1`
baseline): virtio-net 4,952 / 4,305 KiB/s, e1000e 12,243 / 8,524 KiB/s
(send / receive medians, 5 boots each). At `-smp 4` the
`listen-accept` echo needed one retransmission timeout (guest counters
`timeouts=1`), which slirp's own losses under load can cause; the data
was still byte-identical.

## Later items

| Item | Status | Evidence |
|---|---|---|
| Window resizing | implemented+tested | `window-resize`: 600×450 → 480×370 → clamped to Notes' 200×180 minimum → 600×450 |
| Clipboard + text selection | implemented+tested | `clipboard-copy-paste`: Shift+Home, Ctrl+A/C/X/V, double-click word, mouse drag, Terminal paste; host `apps` selection tests |
| Caps Lock LED | implemented+tested | `caps-lock-led` (LED command sent and cleared; letters follow) |
| ACPI power-off | implemented+tested | `acpi-poweroff`: QEMU exits 0.1 s after `poweroff`, through `\_S5` |
| SMP | implemented+tested (0.5) | see above |
| Keyboard layouts, file dialogs, proportional fonts, graphics modes | implemented+tested (0.7) | see the 0.7 table |
| Audio, USB | implemented+tested in QEMU (0.8) | see the 0.8 table; not run on real hardware |

## Not verified

* **Linux/Docker build**: the `Dockerfile` (pinned by digest since 1.0d)
  and `tools/setup.sh` were not run: no Docker or Podman on the host.
* **Interactive GTK window** (`make run`): same command as the tests apart
  from the display; not automated.
* **Real hardware**: untested. The 0.8 drivers ran only on QEMU device models; see the 0.8 tables.
* **Kernel stack guard pages**: mapped, but no test triggers an overflow.

## Known limitations

* The desktop renders in software, on one monitor, with Latin text only
  (no shaping, no right-to-left, no input method); apps are single-instance
  and dialogs are sheets inside their window (D-0.7-8).
* Up to 16 CPUs, but most kernel code runs under the big kernel lock, so
  system calls, file and network work are serialized. The kernel is not
  preemptible (by design for now).
* The Lua test suite passes in its portable subset (`_U`) only; the full
  suite (`main.lua`, heavy and non-portable parts) was not run.
* Files in `/home` and `/tmp` keep the 64 KiB size limit of 0.3 (programs
  and data in `/system` are not limited).
* The desktop session runs as root; there is no login and no set-user-ID.
* Without a data disk, `/home` is in RAM and resets on restart. The apps say
  which mode is active.
* Two keyboard layouts (US, US-International). QEMU's i8042 buffers 16 bytes, so input injected
  faster than that is dropped by the emulator (the kernel's drop counters stay
  at 0).
