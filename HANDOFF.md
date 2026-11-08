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
14. 1.5 (branch `roadmap-1.5`, from `integration`): networking expansion,
    `python tools/network2_test.py` (7 scenarios), `python tools/net_fuzz.py
    ci|run`, host suites net6/frag/tcpopt/pf. STATUS.md has the 1.5
    matrix and the throughput numbers. Merge notes for 0.9: replace the body
    of `net_random_bytes()` (kernel/net/netrand.c) with `random_bytes()`;
    0.9's `fuzz_net` target needs the new net sources (D-1.5-9); 0.9's
    syscalls 140-145 and 1.5's 240-253 do not overlap.

## Toolchain on the dev machine (installed with winget)

LLVM 23.1.5, llvm-mingw 20261020, QEMU 11.1.0, Python 3.12.10, GNU make
(ezwinports). Since 1.0d the build picks LLVM 23.1.5 even when
llvm-mingw's clang 23.1.4 is first on `PATH` (D-1.0-3). On Windows, refresh PATH in a new shell, or call
`C:\Program Files\LLVM\bin\clang.exe` directly; `tools/aurora_env.py`
searches the standard install folders.
