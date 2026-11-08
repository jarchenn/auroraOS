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

## Reproduce everything

```bash
make                     # release image -> build/aurora.img
make test                # host unit tests (10 suites)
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
AURORA_TEST_NIC=e1000e make network   # any suite on the e1000e NIC model
python tools/desktop_test.py --update-goldens   # regenerate tests/golden (inspect them!)
python tools/aurora_cc.py prog.c -o prog   # cross-compile a program
AURORA_TEST_SMP=4 make integration   # any guest suite at 4 CPUs
make soak                # 240 s random input + idle
make dist                # build/dist/aurora-os-0.8.0.zip
```

Test artefacts (JSON results, serial logs, screenshots) go to
`build/test-results/`.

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
10. 0.9 (hardening) is being built separately.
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

## Toolchain on the dev machine (installed with winget)

LLVM 23.1.5, llvm-mingw 20261020, QEMU 11.1.0, Python 3.12.10, GNU make
(ezwinports). Since 1.0d the build picks LLVM 23.1.5 even when
llvm-mingw's clang 23.1.4 is first on `PATH` (D-1.0-3). On Windows, refresh PATH in a new shell, or call
`C:\Program Files\LLVM\bin\clang.exe` directly; `tools/aurora_env.py`
searches the standard install folders.
