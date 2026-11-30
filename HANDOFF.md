# Handoff

## State

Releases 0.1–0.7 are implemented, plus these roadmap "Later" items: window
resizing, delete and rename, a text clipboard, the Caps Lock LED and ACPI
power-off. 0.5 (SMP and ACPI), 0.6 (POSIX-ish userland) and 0.7 (desktop
maturity: the desktop as user processes, shared memory, TrueType text,
toolkit, dialogs, keymaps, resolution changes) follow the user's "OS
Roadmap: 0.5 and Beyond". `STATUS.md` has the evidence for each, including
the items that are not done. 0.8 (real hardware, branch `roadmap-0.8`) adds
the drivers a UEFI PC needs, **tested only on QEMU's device models**: no
reference machine was available, so 0.8a and every real-hardware
acceptance test are open (`docs/hardware.md`, D-0.8-1..12). 0.1–0.6 are merged into `main`
(github.com/jarchenn/macOSclone); 0.7 is on branch `roadmap-0.7`. `build/`
and `third_party/` are ignored; `make deps` re-downloads and verifies
Limine, newlib, Lua, DejaVu and stb_truetype (pinned digests in
`tools/fetch_deps.py`).

1.6 (desktop and media, branch `roadmap-1.6`, built on `integration` = 0.8)
adds HarfBuzz shaping, bidi, CJK fonts, an input method, drag and drop,
PNG/JPEG and an image viewer, audio capture and a mixing test, multiple
displays through virtio-gpu, keyboard access everywhere, a high-contrast
theme and an accessibility tree (STATUS.md "1.6", D-1.6-1..14,
`docs/desktop.md`). `make deps` now also fetches HarfBuzz 15.0.0,
stb_image 2.30, Noto Sans CJK JP and the Unicode 17 bidi data; the build
needs libc++ headers (shipped with LLVM and llvm-mingw; `AURORA_LIBCXX`
overrides the search).
**1.4 (power management, branch `roadmap-1.4`, from `roadmap-0.8`)**:
uACPI 6.1.1 is the AML interpreter (pinned, hash-verified, with one local
fixes applied after verification); ACPI S3 suspend/resume with hooks in every
driver; battery, AC, lid, power button and backlight through control
methods; MWAIT/HLT idle and HWP/CPPC/`_PSS` frequency scaling; `/dev/power`
events, `systemctl`, Sleep in the menu, Settings and the Terminal.
**QEMU only**: 100 S3 cycles with network, USB and audio checked after,
laptop devices through a test SSDT; nothing ran on a laptop and no watts
were measured. See `docs/power.md`, D-1.4-1..10 and the 1.4 matrix in
`STATUS.md`.

## Reproduce everything

```bash
make                     # release image -> build/aurora.img
make test                # host unit tests (33 suites incl. abi, ASan + UBSan; syscall reference; frozen ABI tables)
make check               # ELF/image checks
make smoke               # boots: UEFI 128/256/512 MiB, BIOS 256 MiB, panic diagnostic
make integration         # 23 QMP-driven guest scenarios (test build)
make storage             # data-disk persistence + crash consistency (5 scenarios)
make network             # networking against host-side servers (9 checks)
make smp                 # SMP/ACPI: boot at 1/2/4/8 CPUs, TLB, power button, 2-min stress
make stress              # 30-minute -smp 8 stress (0.5 acceptance)
make posix               # 0.6 acceptance (10 scenarios incl. the Lua test suite)
make desktop             # 0.7 acceptance (10 scenarios incl. golden screenshots)
make hardware            # 0.8 drivers on QEMU models (12 scenarios; not real hardware)
make observability       # 1.8 tracing, profiler, GDB stub, crash dumps (6 scenarios; needs lldb)
make media               # 1.6 acceptance (14 scenarios: goldens, IME, DnD, images, keyboard-only,
                         #   contrast, a11y, mixing, capture, two displays, 128 MiB, fuzz replay)
python tools/media_fuzz.py run --seconds 600   # 1.6 fuzz targets (png, jpeg, otfont)
make hardening           # 0.9 protections, ASLR, getrandom, W^X, rlimits, OOM
make tls                 # 0.9 TLS (BearSSL) negative and positive cases
make crashcheck          # 0.9 power-loss replay, virtio-blk and NVMe (1,000 cuts each)
make fuzz                # host parser fuzzers: replay the corpus (fuzz-run: fuzz)
make syscall-fuzz SECONDS=1800   # coverage-guided syscall fuzzer at -smp 4
make power               # 1.4: S3 x100 + devices, battery/lid/button, GPE, idle (7 scenarios, QEMU)
make fuzz-power          # 1.4: AML interpreter + ACPI table fuzzers (libFuzzer), 10 min each
AURORA_TEST_RESULTS=dir make network   # any suite: artefacts elsewhere (parallel -smp runs)
make storage2            # 1.7 sticks (FAT32/exFAT/ext2 interop, eject, hot-pull), snapshots, quotas, encryption
make users               # 1.3 login screen, home isolation, sandboxes, elevation, audit log
AURORA_TEST_NIC=e1000e make network   # any suite on the e1000e NIC model
python tools/desktop_test.py --update-goldens   # regenerate tests/golden (inspect them!)
python tools/aurora_cc.py prog.c -o prog   # cross-compile a program
AURORA_TEST_SMP=4 make integration   # any guest suite at 4 CPUs
make soak                # 240 s random input + idle
make soak-long HOURS=6   # 1.0h release soak at -smp 4 (HOURS=72 is the requirement)
make conformance         # 1.0c ABI conformance: frozen tables, abitest, pinned 1.0 binaries
make dist                # build/dist/aurora-os-1.0.0-rc1.zip
```

Test artefacts (JSON results, serial logs, screenshots) go to
`build/test-results/`.

## 0.9 (Hardening) and the 0.8 + 0.9 merge (version `0.9.0`)

0.9 was built on `roadmap-0.9` (from `main` at 0.7) while 0.8 was built on
`roadmap-0.8`; branch `merge-0.8-0.9` merges them as version `0.9.0`, with
every 0.8 driver running under the 0.9 protections (SMAP/SMEP/W^X/NX, PIE +
ASLR user programs, heap redzones and UBSan in the test build). 0.9 adds: kernel memory protections (NX,
W^X, SMEP, SMAP via `uaccess.S` only, UMIP, guarded kernel/IST stacks, stack
protector; Meltdown checked, KPTI documented as not needed on the reference
CPU); user ASLR with static-PIE programs, non-exec stacks and W^X; debug-build
heap hardening and a minimal kernel UBSan; a coverage-guided syscall fuzzer
and host-side libFuzzer parser harnesses; a block-layer write log, PFS fsck
and a 1,000-cut-point crash-consistency replay; a ChaCha20/BLAKE2s CSPRNG with
a blocking `getrandom` and separate wall/monotonic clocks; TLS via BearSSL with
a CA bundle and HTTPS in `fetch`; per-process resource limits and an OOM
killer; and `docs/threat-model.md`. New make targets: `hardening`, `tls`,
`crashcheck`, `fuzz`, `fuzz-run`, `syscall-fuzz`. Build the fuzz kernel with
`make deps` first (adds BearSSL and the CA bundle). The 24-hour syscall-fuzzer
run is **not yet met**; the command is `make syscall-fuzz SECONDS=86400`. See
`STATUS.md` ("0.9: Hardening") for the acceptance matrix and the one fuzzer
finding fixed (F-0.9-1).

What the merge added (decisions D-0.9-15..21, STATUS.md "0.9.0: the 0.8 +
0.9 merge"): one HID descriptor parser (0.8's; the 0.9 stub is gone); USB
descriptor parsing factored into `kernel/drivers/usb_desc.c`; fuzz targets
`hid`, `gpt`, `fat32`, `usbdesc`, `wav` (FAT32 now range-checks every
cluster number; found by the fuzzer); `make crashcheck` also runs through
NVMe and checks a volatile-write-cache model, cross-checked against QEMU's
NVMe trace; `tlsalign` (64-aligned TLS under PIE); kernel addresses from
pstore stay on serial; HPET/TSC beat mixed (uncredited) into the CSPRNG;
`AURORA_TEST_RESULTS` and `tools/run_suites.py` for side-by-side runs. Two
bugs the merged runs found are fixed: a page-table page lost by fork loops
(task-stack tables now made at boot) and HDA data loss after a long stall
(the audio test also accounts for QEMU's own `hda_audio_overrun` drops). The
0.8 drivers already moved user data only through kernel bounce buffers and
`copy_to_user`/`copy_from_user`, so no 0.8 code needed SMAP changes (audit
in STATUS.md).

## Known gaps and next steps

1. **Desktop architecture** (0.7, `docs/desktop.md`): software rendering,
   no 2x scaling, single-instance apps, dialogs as sheets. The display
   server is the single owner of `/dev/display` and `/dev/input`. Since 1.6:
   shaping, bidi, CJK, an input method, several displays on virtio-gpu; not
   yet: a screen reader, Chinese/Korean input, bidi caret movement in Notes.
2. **Big kernel lock.** SMP works (1–16 CPUs), but system calls, the VFS,
   PFS, the network stack and the drivers run under the BKL.
   Next: per-subsystem locks (VFS first), and a per-address-space lock so
   user page faults (demand paging, copy-on-write) leave the BKL. Also not
   done in 0.5: an AML interpreter and per-CPU run queues
   (`docs/decisions.md`).
3. **0.6 deviations** (`docs/decisions.md` D-0.6-*): no job control (stop
   signals are ignored), no
   links, the session runs as root, the Lua test suite runs its portable
   subset (`_U`). FPU state is saved eagerly on every switch (FXSAVE).
4. **Networking (1.5, branch `roadmap-1.5`)**: IPv6 (SLAAC, ND, ICMPv6,
   temporary addresses), dual-stack BSD sockets, TCP listen/accept,
   window scaling, SACK, NewReno, RFC 6298 timers, fragment reassembly, a
   stateful packet filter (`pfctl`), Dropbear's SSH client. **No TLS** until
   0.9 is merged; the stack's random numbers (and Dropbear's keys) come
   from a stopgap generator until then (D-1.5-4: one function to swap).
   No SSH server, no Wi-Fi (`docs/wifi-evaluation.md`).
5. **PFS** rewrites the whole catalog on every commit and keeps each file in
   one extent (64 KiB per file, 512 entries). It is fine for notes, not for
   large data.
6. **Linux reference environment not executed.** The `Dockerfile` and
   `tools/setup.sh` are written but were not run (Windows dev host without
   Docker/WSL).
7. **Interactive GUI launch** (`make run` with the GTK window) is not
   exercised by automation. It uses the same command as the tests except
   `-display` and `-serial stdio`.
8. **Real hardware**: untested and not claimed. 0.8 added UEFI-era
   drivers (MSI-X, AHCI, NVMe, GPT, xHCI + HID + mass storage, e1000e, HDA,
   HPET, an installer, pstore, netlog), all verified on QEMU only.
9. 0.8 next steps: pick the reference machine (0.8a, needs the user), run
   the real-hardware acceptance table in STATUS.md, then likely: INTx via
   `_PRT` (needs AML), ECAM, NVMe/AHCI error recovery, USB endpoint-halt
   recovery and hub-port hot-plug, RTL8168 if the machine has one.
10. 0.9 next steps: the 24-hour syscall-fuzzer run, KPTI if the reference
    machine is Meltdown-affected, kernel ASLR, longer runs of the parser
    fuzzers.
11. 1.0d/1.0g (branch `roadmap-1.0-release`): reproducible builds
    (`make repro`), release artifacts (`make release`, `make release-test`,
    docs/release.md; signing key outside the repo, public key in
    `release/`), pinned Dockerfile (not run), CHANGELOG.md,
    KNOWN-ISSUES.md, QEMU performance baseline (`make perf`, STATUS.md).
    Open from it: the guest clock runs slow under TCG (lost PIT ticks), and
    pipe wake-ups cost 12 context switches per round trip.
12. 1.0e/1.0f (branch `roadmap-1.0-docs`): installer upgrade and rollback
    (two generations on the ESP), PFS format 2, `tools/upgrade_test.py`;
    user, developer and hardware guides, generated `docs/syscalls.md`
    (`tools/gen_syscall_ref.py --check` runs with the host tests),
    SECURITY.md, `tools/vm.py`, `tools/guide_test.py`.
13. Branch `integration` merges 11 and 12 onto 0.8; fixes and the final
    run of every suite are in STATUS.md ("Integration of 1.0d/1.0g and
    1.0e/1.0f").
14. **1.8 observability** (branch `roadmap-1.8`, on top of 0.8 in
    `integration`; `docs/observability.md`, D-1.8-1..9, `make
    observability`): tracepoints + `trace`, NMI profiler + `prof` +
    `tools/aurora_prof.py`, GDB stub on COM2 (`gdb=com2`), ELF crash dumps
    on a typed GPT partition (NVMe). Tested with LLDB only (GDB not
    installed). Merge notes: with 0.9's PIEs, `proc_load_bias()` in
    `kernel/core/prof.c` must return `p->load_bias`; 0.9 reorders
    `interrupt_dispatch` (the 1.8 NMI/#BP/#DB hooks go first). Next: a PMU
    sampling path on a host with WHPX or real hardware, call-graph
    sampling, AHCI/virtio-blk `panic_write`, dumping user memory.
15. Branch `integration-1.6-1.8` = `integration` + `roadmap-1.8` +
    `roadmap-1.6` with the fixes in STATUS.md ("Integration of 1.8 and
    1.6"), D-INT-1 (free pages return to their baseline; `memwatch`,
    posix `memory-baseline`) and D-INT-2 (the compressed initramfs must
    stay under 7 MiB for the 128 MiB boot; `build.py` enforces it, about
    150 KB of room is left in the test image). It was not fast-forwarded
    onto `integration`, which another worktree had checked out.
16. 1.4 next steps: an embedded-controller driver (EC operation regions and
    `_Qxx` queries; real laptops' batteries and lids sit behind it), `_PRW`
    wake sources (lid, keyboard), S4, tickless idle (the 250 Hz tick and the
    PIT keep about 400 wakeups/s on an idle CPU 0), uACPI 7.x (GPE and
    lifetime fixes, new kernel API), `_PRT` behind PCI bridges, and the
    real-laptop acceptance run (STATUS.md, 1.4 table).
17. 1.5 (branch `roadmap-1.5`, from `integration`): networking expansion,
    `python tools/network2_test.py` (7 scenarios), `python tools/net_fuzz.py
    ci|run`, host suites net6/frag/tcpopt/pf. STATUS.md has the 1.5
    matrix and the throughput numbers. Merge notes for 0.9: replace the body
    of `net_random_bytes()` (kernel/net/netrand.c) with `random_bytes()`;
    0.9's `fuzz_net` target needs the new net sources (D-1.5-9); 0.9's
    syscalls 140-145 and 1.5's 240-253 do not overlap.

18. 1.7 (branch `roadmap-1.7`, storage expansion; STATUS.md "1.7",
    D-1.7-1..13): USB sticks mounted at `/media` (FAT32 and exFAT
    read-write, ext2 read-only), hot-plug and hot-unplug, `eject` and an
    Eject button in Files, MBR partitions; PFS format 3 with snapshots
    (`snapshot`) and per-uid quotas (`quota`; 1.3 attaches to
    `vfs_quota_set/get`); optional encryption of `/home` (XTS-AES-256,
    Argon2id, passphrase at boot, `crypt=new`); fsck with 0.9's interface.
    Open: after merging `roadmap-0.9`, replace `key_material()` in
    `kernel/fs/crypt_boot.c` with 0.9's `random_bytes()`, add the media
    fuzz entry point (`-DMEDIA_LIBFUZZER`) to `tools/fuzz_build.py`, and run
    `hotplug-pull` under 0.9's write log; exFAT and ext2 interop is only
    against Aurora's own Python implementations (no host tool); nothing ran
    on real sticks.

19. 1.3 (branch `roadmap-1.3`, multi-user and sandboxing; STATUS.md
    "1.3", D-1.3-1..13, docs/security.md): login screen, accounts in
    `/home/.aurora/accounts` with Argon2id hashes (1.7's code), `su`,
    `sudo`, `useradd`, `passwd`, `users`, private 0700 homes with search
    permission checked on every directory, `sandbox` (kernel-enforced,
    inherited, narrow-only grants), an append-only audit log on /home's
    disk (`audit`), system calls 260-263, `make users`. Test builds log
    in as root unless the kernel command line has `login`. Open: salts
    from 0.9's `random_bytes()` after that merge (same as D-1.7-6); the
    account file parser as a libFuzzer target for 0.9's
    `tools/fuzz_build.py`; no screen lock, no user switching, no groups.

20. Branch `integration-1.6-1.8` then also merges `merge-0.8-0.9`
    (version 0.9.0), `roadmap-1.4`, `roadmap-1.5` and `roadmap-1.3` (with
    `roadmap-1.7`), in that order, with the fixes in STATUS.md
    ("Integration of 0.9, 1.4, 1.5 and 1.3"). Open: D-INT-3, the 9.5 MB
    initramfs does not boot at 128 MiB (smoke `boot-uefi-128M`, media
    `lowmem-128M`); needs a decision. Next in the queue: `roadmap-2.0d`
    (2.0a's IOMMU and DMA API plus the async I/O ring, syscalls 320-322).
    2.0a alone conflicts in ahci, e1000e, hda, xhci, apic.h, virtio.h,
    build.py and fuzz_build.py (dma.h API, pci_irq_setup, vtd_resume on
    the S3 path); 2.0d's merge notes add the `sysio_*` sandbox checks,
    `sysio_accept` for 1.5's listen/accept, `vfs_pread`/`vfs_pwrite` and
    per-fs sync for 1.7's filesystems, and `make aio`/`make iommu`.

21. **1.0 freeze and release candidate** (branch `roadmap-1.0-freeze`, from
    `integration-1.6-1.8` at c3e5bcf; tag `1.0-rc1`, local, not pushed;
    version `1.0.0-rc1`; STATUS.md "1.0", D-1.0-20..28):
    * 1.0a: `docs/triage-1.0.md` sorts every open item (13 must-fix, 27
      known issues, 29 post-1.0); `KNOWN-ISSUES.md` rewritten from it. The
      1.6 idle-memory decline is gone (idle check +0 pages); the soak found
      that the kernel heap never gave pages back: it now trims its free top
      (`heap_trim_*`, `kheap_trim()` after task reaping and once a second
      in the boot CPU's idle task, D-1.0-25). D-INT-3 (128 MiB) is a known
      issue (D-1.0-26).
    * 1.0b: `docs/abi/` documents and versions every stable interface;
      `tests/abi/abi-1.0.h` and `proto-1.0.h` are the frozen tables (static
      asserts in kernel, libc, display code and host test `abi`;
      `tools/abi_freeze.py --check` in `make test`). The interface changes
      made before freezing are listed precisely in
      `docs/abi/changes-1.0.md` (spare words, pad fields, `abi_version`,
      `AURORA_AT_ABI_VERSION`, refused unknown flags, the display header's
      `version`, the audio protocol's version byte).
    * 1.0c: `make conformance` (`tools/conformance_test.py`, `abitest`): all
      120 calls and every protocol message; `tests/pinned-1.0/` (6 binaries,
      SHA256SUMS) carried unchanged by test images under
      `/system/bin/pinned-1.0/`.
    * 1.0h: `make soak-long HOURS=N` (`tools/soak_test.py`); release
      artifacts with the 1.0d tooling; the hours of soak that ran are in
      STATUS.md; the 72-hour soak, the USB install on the reference
      machine and 7 days of daily use are not done (the last two need
      hardware).
    After the tag, on the branch: da8372c (S3: wait for every AP to be
    parked; power at -smp 4 had failed 6/7, T-14, D-1.0-29) and 901cbf3
    (bench settle accepts the login screen); the next candidate (rc2)
    should be tagged on them after a rerun of the matrix. `integration-1.6-1.8`
    has its own fix for the same race (ab428cf, "APs counted parked only
    once their cache flush is done"): expect a small conflict in
    `kernel/arch/x86_64/smp.c` (`smp_park_aps`/`smp_park_self`) and keep
    one of the two. rc2 (tag `1.0-rc2`, 86d9994) carries both; its matrix
    and its 7.23 h soak are in STATUS.md. After rc2: 4df8947 (power_test
    race) and e6a3695 (syscall fuzzer T-17, D-1.0-32; a branch that changed
    `sysfuzz.c` keeps the start gate and the `SYS_SETRLIMIT` mask).
    **Merge notes** (`docs/abi/changes-1.0.md` has the full list): the
    2.0d/2.1/1.1 branches were started before the freeze. When merging
    them: rebuild everything; every hand-built `msg_hdr` needs `version =
    PROTO_VERSION` (use `proto_send()`); every mixer message needs the
    version byte (`mixproto.h`); every `struct aurora_spawn` /
    `aurora_thread` / `aurora_msg` / `aurora_resolve` / `aurora_pf_rule` /
    `aurora_display_attach` must be zeroed before filling (non-zero spare
    words are `EINVAL`); new structures get `spare` words and no implicit
    padding (`abi_freeze.py --holes`); new calls raise `AURORA_ABI_MINOR`
    and go into `abitest` and `tests/abi/abi-1.N.h` (`--write 1.N`).
    Conflicts to expect: `kernel/include/abi/aurora_abi.h` (structure
    tails), `kernel/core/syscall.c` (`sys_dup3`, `FD_FLAGS_OK`,
    `sys_sendmsg`/`recvmsg`, `sys_resolve2`), `kernel/core/process.c`
    (auxv count 11), `kernel/memory/{heap,kmalloc,virtual}.c`,
    `kernel/core/sched.c` (`kheap_trim` calls), `tools/build.py` (VERSION,
    `pinned_binaries`, the abi-freeze host step), `tools/qemu_harness.py`
    (incremental `serial()`), `user/bin/forktest.c` (heap-aware baseline).
    2.0a's `dma.h` and the IOMMU code do not touch these files' changed
    lines; 2.0d's ring structures are new and must follow the rules. The
    tables must keep holding after every merge: a merge that moves a
    frozen field fails to compile.

## Toolchain on the dev machine (installed with winget)

LLVM 23.1.5, llvm-mingw 20261020, QEMU 11.1.0, Python 3.12.10, GNU make
(ezwinports). Since 1.0d the build picks LLVM 23.1.5 even when
llvm-mingw's clang 23.1.4 is first on `PATH` (D-1.0-3). On Windows, refresh PATH in a new shell, or call
`C:\Program Files\LLVM\bin\clang.exe` directly; `tools/aurora_env.py`
searches the standard install folders.
