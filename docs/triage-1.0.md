# 1.0 freeze and triage (1.0a)

Every open issue on the integrated tree (`integration-1.6-1.8` at c3e5bcf:
0.8 + 0.9 + 1.0d/e/f/g + 1.3 + 1.4 + 1.5 + 1.6 + 1.7 + 1.8) was collected
from `STATUS.md` (every "not done", "not run", "open", "intermittent" and
first-run failure), `HANDOFF.md` ("Known gaps and next steps" 1-20),
`KNOWN-ISSUES.md` and the decisions marked open, and sorted into:

* **must-fix**: a crash, data loss, a security hole, a leak, or a release
  blocker (an interface that would be frozen wrong, a document the release
  ships that is false). Fixed for 1.0 unless stated.
* **known issue**: stays in 1.0 and is listed in `KNOWN-ISSUES.md` (and so
  in the release notes).
* **post-1.0**: a missing feature or an improvement; it does not affect what
  1.0 claims. Listed in `docs/roadmap-next.md` / HANDOFF next steps.

Counts: **17 must-fix** (15 fixed, 2 decided: T-3, T-16), **28 known issues**,
**29 post-1.0**. "Not run (no hardware)" items are known issues by
definition: nothing in 1.0 is claimed for real hardware.

## Must-fix

| # | Issue | Source | Resolution | Evidence |
|---|---|---|---|---|
| T-1 | Idle desktop loses about a page a minute (reported in 1.6); the 1.0 soak requires free memory to return to its baseline | STATUS 1.6, D-INT-1 | **Not present any more.** The 1.6 decline had two bounded sources (Terminal scrollback, the display server's frame-time arrays; D-INT-1), and fork-1000's page was the kernel-stack page tables (fixed in 0.9/D-INT-1). Verified on the freeze tree: 600 guest-seconds on the idle desktop after the scrollback was filled: free pages 114,838 -> 114,838 (+0) | `tools/soak_test.py` idle check (soak1, STATUS "1.0") |
| T-2 | The soak's free-page count fell by about 120 pages per workload cycle (kernel heap +18,144 bytes per cycle) | found by the new soak (1.0h) | **Not a leak**: each cycle's `fsstress` used two new directories, whose four files each stay on the disk and in the VFS tree (9,072 bytes of kernel heap per directory; the heap never returns pages). With the same directories every cycle the heap is flat. Every other workload piece was measured alone (3 runs each): kernel heap +0. The soak now reuses its directories (D-1.0-24) | `leakhunt` runs in STATUS "1.0": fsstress, tcpecho, Files/Notes/Settings open+close, forktest 100, posixtest, pipeline, ls: +0 bytes each; 2 x fsstress in new directories: +9,072 once |
| T-3 | The full test image no longer boots in a 128 MiB UEFI guest (smoke `boot-uefi-128M`, media `lowmem-128M`) | D-INT-3 (open) | **Decided (D-1.0-26):** 1.0 needs 256 MiB for the full desktop image; 128 MiB is a known issue and moves to post-1.0 (loading the bulky data from disk). Not a crash or data loss: Limine stops before the kernel runs. The two scenarios stay in their suites and are reported as failing | smoke/media in the 1.0 matrix |
| T-4 | System-call structures had no room to grow: a 1.x kernel adding a field would overrun an old program's buffer | 1.0b | `spare` words on every extensible structure, zeroed on output and required zero on input (D-1.0-22) | `make conformance` (`abitest`), `tests/host/test_abi.c` |
| T-5 | Implicit padding in `aurora_spawn` and `aurora_netinfo` (kernel stack bytes could reach user space through `netinfo`'s hole if a filler forgot `memset`; input garbage could not be told from a field) | `abi_freeze.py --holes` | explicit `pad` fields, zeroed / required zero | same |
| T-6 | `SYS_DUP3` ignored unknown flags (and still duplicated the descriptor); pipe2, shm_create, socketpair, local listen/connect and accept ignored unknown flags, so 1.x could never define new ones | `abitest` | refused with `EINVAL` (D-1.0-22) | `abitest` |
| T-7 | IPC messages carried no version (display protocol header `reserved`, audio protocol none) | 1.0b | version in every message, receivers check it (D-1.0-23) | `abitest -g -a`, `@@PROTO_DROP`, `@@MIXER_PROTO_DROP` |
| T-8 | No machine-checkable ABI description | 1.0b | `tests/abi/abi-1.0.h`, `proto-1.0.h`, compiled into kernel, libc, display code and host tests; `abi_freeze.py --check` in `make test` (D-1.0-21) | host `abi` suite; a deliberately changed `aurora_stat` fails to compile |
| T-9 | `docs/syscalls.md` said "the ABI is not frozen yet" | 1.0f | generator text updated | `gen_syscall_ref.py --check` |
| T-10 | `KNOWN-ISSUES.md` (shipped in the release notes) still described 0.8: no TLS, no IPv6, TCP client only, no AML interpreter, one monitor, Latin text only, no login | 1.0d | rewritten from this triage | `KNOWN-ISSUES.md` |
| T-11 | The 30-minute stress and the soak had not been run since 0.7 | STATUS summary | soak rebuilt (`tools/soak_test.py`, `make soak-long`), run for the hours reported in STATUS "1.0" | STATUS "1.0" |
| T-12 | The test harness re-read the whole serial log on every poll (quadratic in a long run; a multi-hour soak could not run) | 1.0h | incremental reads (`qemu_harness.Guest.serial`) | the soak runs |
| T-13 | Release version and notes: the tree still called itself 0.9.0 | 1.0h | `1.0.0-rc1`, CHANGELOG section | `make release`, `make release-test` |
| T-15 | Lock-validator long-hold reports ("vmm held 308 ms / heap held 324 ms") at -smp 4 while the mixer starts at boot; they fail suites (0.9.0 open observation; 2.2 integration) | 0.9.0, 2.2 agent | **Not a real long hold** (D-1.0-31): the heap growths in that window take 1.1-1.7 ms (traced in three boots); the report is the vCPU descheduled by the loaded host. Holds of 200 ms-2 s are now logged and counted, not a `LOCKDEP:` failure | test-build `heap: grew` trace |
| T-16 | `CLOCK_MONOTONIC` counts timer ticks and runs 3-4x slow under loaded TCG (2.2 added `CLOCK_MONOTONIC_RAW`) | 1.0g, 2.2 agent | **Decided** (D-1.0-30): stays tick-based in 1.0 (known issue K-4); the precise clock is a 1.x addition; TSC-based `time_ms()` post-1.0 (P-3) | - |
| T-17 | The syscall fuzzer "stops making progress at a fixed guest time per seed" (232 s seed 0, 108 s seed 1; also on 835c844; no panic, UBSan or lock report) | 2.0b agent | **Fixed** (D-1.0-32): not a kernel hang. Host vs guest seconds (guest clock ~3.9x slow), and `sysfuzz` dying unseen: at -smp 1 every boot (sandbox fragmentation hit the 64-VMA limit before the other workers mapped their scratch: ENOMEM, segfault at 0xfff); setup now completes before fuzzing, `setrlimit` masked; the harness fails on a fuzzer exit and on 180 host-s without progress (registers saved) | `syscall_fuzz.py` -smp 1 and -smp 4 (STATUS) |
| T-14 | `make power` at -smp 4 fails 5/7 or 6/7 on the integrated tree: in an S3 cycle "aps=3 parked=2" (an AP not parked when S3 began). The 1.4 S3 x100 test passed at -smp 4 before the merges | 1.0-rc1 matrix (power `s3-100-cycles-devices` at -smp 4, cycle 77); reported independently on d1b4b0b | **Fixed after rc1** (da8372c, D-1.0-29): `smp_park_aps` waited for each AP to clear `park_request`, which the AP does *before* its `WBINVD`; it sets `parked` after. The race is in the 1.4 code since d9e7040; the merged tree's timing (slower WBINVD and boot work under the 0.9 test build) made it visible. The BSP now waits for `parked` itself | power at -smp 4 on the fixed kernel, STATUS "1.0" |

## Known issues (in KNOWN-ISSUES.md)

| # | Issue | Source |
|---|---|---|
| K-1 | Nothing has run on real hardware; every driver is tested on QEMU device models only; no reference machine (0.8a) | 0.8, all releases |
| K-2 | USB installer booted from QEMU `usb-storage` only; real-machine install and 7 days of daily use **not run (no hardware)** | 0.8, 1.0h |
| K-3 | The full image needs 256 MiB (128 MiB UEFI boot fails, T-3) | D-INT-3, D-1.0-26 |
| K-4 | `CLOCK_MONOTONIC` counts PIT interrupts and runs slow when interrupts are lost (0.27x under TCG); timeouts stretch | 1.0g |
| K-5 | Pipe round trip costs 12 context switches | 1.0g |
| K-6 | Big kernel lock: system calls, VFS, PFS, network, drivers serialized; user page faults under the BKL; one run queue | 0.5, D-0.5-1..3 |
| K-7 | PFS: 64 KiB per file in `/home` and `/tmp`, 512 entries, whole catalog rewritten per commit | 0.3 |
| K-8 | Crash consistency shown for QEMU kills with `cache=writeback`; disks reordering across FLUSH not covered | 0.9 |
| K-9 | No job control (stop signals ignored), no links, no dynamic linking | D-0.6-* |
| K-10 | Lua test suite: portable subset (`_U`) only | 0.6 |
| K-11 | Linux/container build (`Dockerfile`, `setup.sh`) not executed; byte-identical cross-host output not shown | 1.0d |
| K-12 | Interactive GTK window (`make run`) not automated | 0.1 |
| K-13 | FADT reset register untested (QEMU has none); IST overflow not triggered | 0.5, 0.9 |
| K-14 | Audio capture content not verified (QEMU has no file-backed input) | 1.6 |
| K-15 | exFAT and ext2 interop only against Aurora's own Python implementations; FAT32 against pyfatfs | 1.7 |
| K-16 | HWP/CPPC frequency control, embedded-controller laptops, watts: **not run (no hardware)** | 1.4 |
| K-17 | GDB stub tested with LLDB only | 1.8 |
| K-18 | Intermittent under heavy host load (each passed on rerun, recorded with its run): one `fork-1000` page at -smp 4 (1.8 run), `LOCKDEP` long holds of 224-300 ms right after boot with a fuzzer VM beside two suite lanes (0.9.0), `nvme: command timed out` in `storage-irq-modes` (`pci=nomsix`, 1.5 run), `hda-wav-playback` frames at -smp 4 (1.4), `usb-hid-no-ps2` at -smp 4 (0.9.0), the Welcome/Terminal focus race in `boot-smp-2` (1.3) | STATUS |
| K-19 | QEMU's i8042 drops input injected faster than 16 bytes; tests pace their input | 0.7 |
| K-20 | 24-hour syscall-fuzzer run not met (30 min on the merged kernel); parser fuzzers ran minutes | 0.9 |
| K-21 | KPTI not implemented (the reference CPU is not chosen; Meltdown status of real machines unknown); no kernel ASLR | 0.9 |
| K-22 | Test builds log in as root automatically; no screen lock, no user switching, no groups beyond the private group | 1.3 |
| K-23 | No screen reader (the accessibility tree has no consumer); Japanese kana IME only; bidi caret moves logically | 1.6 |
| K-24 | Without a data disk `/home` is in RAM and resets on restart | 0.3 |
| K-25 | Two keyboard layouts; no 2x scaling; apps single-instance; dialogs are sheets | 0.7 |
| K-26 | Not covered by tests: bitmap-font fallback, Alt+Tab, scroll view, key-repeat timing, USB keyboard LEDs, NVMe namespaces other than 1, AHCI ATAPI, interrupts to CPUs other than the boot CPU, the right mouse button | KNOWN-ISSUES |
| K-28 | A process can hold at most 64 mappings (`UVM_MAX_VMAS`); further `mmap` (and splitting `mprotect`/`munmap`) fail with ENOMEM. **Closed** in the final integration: 1.1's growable region list (8,192), checked by posixtest (200 mappings; D-INT-10) | 1.0 T-17 |
| K-27 | The upgrade from a 0.8 layout is host-tested only (no QEMU run with a 0.8-built disk) | 1.0e |

## Post-1.0

| # | Item | Source |
|---|---|---|
| P-1 | 128 MiB boot: bulky data (CJK font, media, Lua tests) from a disk partition, or a stronger compressor | D-INT-3 |
| P-2 | Per-subsystem locks (VFS first), per-address-space lock for page faults, per-CPU run queues | HANDOFF 2 |
| P-3 | Monotonic clock from the TSC/HPET instead of PIT ticks | 1.0g |
| P-4 | Cheaper pipe wake-ups | 1.0g |
| P-5 | PFS extents and an incremental catalog | HANDOFF 5 |
| P-6 | Job control, links, dynamic linking | HANDOFF 3 |
| P-7 | Run the Linux reference container | HANDOFF 6 |
| P-8 | Reference machine (0.8a) and the real-hardware acceptance tables | 0.8 |
| P-9 | INTx via `_PRT` behind bridges, ECAM, NVMe/AHCI error recovery, USB endpoint-halt recovery, hub-port hot-plug, RTL8168 | HANDOFF 9, 16 |
| P-10 | 24-hour syscall fuzzing, longer parser fuzzing | HANDOFF 10 |
| P-11 | KPTI if the machine needs it, kernel ASLR | HANDOFF 10 |
| P-12 | PMU sampling, call graphs, AHCI/virtio-blk panic writes, user memory in dumps | HANDOFF 14 |
| P-13 | Embedded controller, `_PRW` wake sources, S4, tickless idle, uACPI 7.x | HANDOFF 16 |
| P-14 | SSH server, DHCPv6, MLD | 1.5 |
| P-15 | Wi-Fi (evaluation in `docs/wifi-evaluation.md`), Bluetooth (2.1) | 1.5, roadmap-next |
| P-16 | Screen lock, user switching, groups, set-user-ID | 1.3 |
| P-17 | Account-file parser as a libFuzzer target (now mutation-fuzzed in host `users`) | 1.3 |
| P-18 | Screen reader, Chinese/Korean IMEs, kanji outside JIS X 0208, sentence conversion, bidi caret, vertical text | 1.6 |
| P-19 | virtio-gpu hot-plug and per-output modes, 2D acceleration, 2x scaling | 1.6, 0.7 |
| P-20 | FAT12/16, NTFS, ext2 writing, ext3/4 | 1.7 |
| P-21 | exFAT/ext2 interop against other operating systems | 1.7 |
| P-22 | A11y-tree consumers; more keyboard layouts | 1.6, 0.7 |
| P-23 | The full Lua test suite | 0.6 |
| P-24 | Interactive-window automation | 0.1 |
| P-25 | 1.1 self-hosting (branch `roadmap-1.1`, calls 280-299) | roadmap |
| P-26 | 2.0a/2.0d IOMMU and asynchronous I/O rings (calls 320-322) | roadmap |
| P-27 | A file-backed audio input to verify capture content | 1.6 |
| P-28 | Test-harness focus races (Welcome vs Terminal) handled once in a shared helper | 1.3 run |
| P-29 | The 72-hour soak on the final tree (1.0h; this tree ran the hours in STATUS "1.0") | 1.0h |
