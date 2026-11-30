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

## Reproduce everything

```bash
make                     # release image -> build/aurora.img
make test                # host unit tests (17 suites, ASan + UBSan)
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
make hardening           # 0.9 protections, ASLR, getrandom, W^X, rlimits, OOM
make tls                 # 0.9 TLS (BearSSL) negative and positive cases
make crashcheck          # 0.9 power-loss replay, virtio-blk and NVMe (1,000 cuts each)
make fuzz                # host parser fuzzers: replay the corpus (fuzz-run: fuzz)
make syscall-fuzz SECONDS=1800   # coverage-guided syscall fuzzer at -smp 4
AURORA_TEST_NIC=e1000e make network   # any suite on the e1000e NIC model
python tools/desktop_test.py --update-goldens   # regenerate tests/golden (inspect them!)
python tools/aurora_cc.py prog.c -o prog   # cross-compile a program
AURORA_TEST_SMP=4 make integration   # any guest suite at 4 CPUs
make soak                # 240 s random input + idle
make dist                # build/dist/aurora-os-0.9.0.zip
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

## 1.1 (Self-hosting), branch `roadmap-1.1`

Aurora builds its own kernel and image: `make selfhost` (QEMU `-smp 4 -m 4G`,
about 15 minutes of build on Aurora) compares every output with the host
build; the last run was 169/169 identical. Pieces: `tools/selfhost/build.mk`
(the build without Python), `tools/native/abt.c` (every non-compiler step,
also used by build.py), `/work` (page-backed RAM file system), GNU make,
tar, a git client (`make vcs`), and the toolchain from
`python tools/toolchain.py all` (host LLVM 23.1.5 from the pinned source
into `build/host-llvm`, which `aurora_env` now prefers; clang/ld.lld/llvm-ar
for Aurora into `build/toolchain/package`). `make selfhost-clang` rebuilds
all of clang on Aurora (6 h 40 min under TCG); the result was
byte-identical to the clang that built it (`make selfhost-compiler`: a
one-hour sample). `free [-w N]` shows memory and kernel heap. Docs:
`docs/self-hosting.md`, D-1.1-1..13. The toolchain build needs CMake/Ninja
(pinned downloads on Windows, system packages elsewhere) and ~6 GB of disk;
`make clean` keeps `build/host-llvm` and `build/toolchain`.

## Known gaps and next steps

1. **Desktop architecture** (0.7, `docs/desktop.md`): software rendering,
   one monitor, no 2x scaling, single-instance apps, dialogs as sheets,
   Latin text without shaping, no input method. The display server is the
   single owner of `/dev/display` and `/dev/input`.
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
4. **TCP** is a client without congestion control or listen/accept. **No
   TLS.**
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

## Toolchain on the dev machine (installed with winget)

LLVM 23.1.5, llvm-mingw 20261020, QEMU 11.1.0, Python 3.12.10, GNU make
(ezwinports). On Windows, refresh PATH in a new shell, or call
`C:\Program Files\LLVM\bin\clang.exe` directly; `tools/aurora_env.py`
searches the standard install folders.
