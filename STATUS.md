# Status — Aurora OS 1.0.0-rc2 (+ 2.0a IOMMU, + 2.0b capability handles, + 2.0c user-space drivers, + 2.0d async I/O rings, + 2.1 Bluetooth, + 2.2 Bluetooth audio, + 2.3 signed updates, + 2.4 desktop and apps, + SSH server, + 1.1 self-hosting, + 1.2 shared libraries and ports)

> **0.9.0** = the 0.8 drivers (real-hardware work, tested on QEMU device
> models) merged with the 0.9 hardening. The summary of the final merged run
> is the next section; the per-release tables follow, and the 0.9 details are
> at the end of the file. **2.0a (IOMMU)** was built on `roadmap-2.0a` from
> v0.9.0 and is documented in its own section immediately below; it is not
> yet merged into the integration branch. **2.0d (asynchronous I/O rings)**
> was built on `roadmap-2.0d` from `roadmap-2.0a`; its section follows.
> **2.1 (Bluetooth: adapter and input devices)** was built on `roadmap-2.1`
> from `roadmap-2.0d`; its section follows. **2.2 (Bluetooth audio)** was
> built on `roadmap-2.2` from `roadmap-2.1`; its section comes first.
> **2.3 (signed system updates)** was built on `roadmap-2.3` from
> `integration-1.6-1.8` (750bfce); its section follows 2.2's.
> **Integration final (pre-pause)** (Integration 2.0 + SSH + 2.4 + 1.2 with
> 1.1) is the next section; **Integration 2.0** (1.0 rc2 + 2.0b + 2.0c on
> the integrated tree) follows it.

## Integration final (pre-pause) (branch `integration-final`)

Integration 2.0 (`integration` ab8605f) + `roadmap-ssh` (4365544) +
`roadmap-2.4` (0421076) + `roadmap-1.2` (59b961b, containing 1.1
self-hosting at 19adcdc), each merged with `--no-ff` in that order
(57664ad, 99ac5b9, 150b25a). Decisions D-INT-10 (merge rules), D-INT-11
(self-hosted build), D-INT-12 (the 1.1 toolchain package), D-INT-13
(Dropbear stays in the base system).

What changed on the merged tree (each with its test below):

* **init:** sshd is the fourth service after 2.0c's drvsup; drvsup now
  starts drivers with default signal actions (2.4's rule).
* **Kernel heaps:** the 1.0 heap trim covers both of 1.1's heaps. **K-28
  closed** (8,192 regions; posixtest maps 200).
* **Suspend vs user-space drivers (found by this matrix):** a driver killed
  for suspend re-claimed its device before the tasks froze (power-iommu
  -smp 4, cycle 17: `devpm: nvme resume failed`); claims are refused from
  `udrv_suspend()` until `suspend_enter()` returns.
* **indexd** keeps an existing `~/.searchkey` (it wrote a new one at every
  login, which upgrade/update see as a changed user file).
* **update** drops the partial download before writing the verified file
  (a resumed download needed room for both: `FAT error -3`).
* **ESP budget:** the test kernel's DWARF is compressed by build.py
  (test kernel + initramfs 23.0 -> 21.4 MB; three generations fit the
  64 MiB ESP again). Release unchanged.
* **Self-hosted build** (build.mk) covers SSH, 2.0c and 2.4's release
  contents; 2.4's symbol files come from `abt syms` in both builds.
* **1.1 toolchain package:** its programs crash because its sysroot
  predates the 1.0 freeze (`struct aurora_stat` 88 bytes, the kernel
  writes the frozen 120: `fstat` smashes its caller's frame). Not a kernel
  regression; no kernel change (D-INT-12). Evidence: a 1.1-linked `hello`
  dies the same way, the same object linked against today's sysroot runs,
  pinned 1.0 binaries pass conformance at both CPU counts.

### Build and host tests

Commit d34e1c7 (final code): `tools/build.py build --variant release test
panic fuzz` 0 warnings (304 s); `check --variant release` ok. Commit
95a8edf: host tests 48/48 (541 s); `abi_freeze.py --check` 1021/1021 and
270/270 frozen lines hold (324 additions); `--holes`: only
`aurora_dirent` (frozen in 1.0). `tools/ports.py test` (host): 27/27 ports
from a clean tree with verified checksums, a corrupted distfile refused
(66 s). `selfhost_test.py --host`: 136/136 identical (build.py 117 s,
build.mk 82 s).

### Suite matrix (-smp 1 and -smp 4)

Full matrix on a80775f, two lanes in parallel (-smp 4 started 5 min after
-smp 1), 16:49-19:36, 2 h 47 min wall. First pass: -smp 1 31/35 suites,
-smp 4 32/35. The failures were diagnosed and fixed (95a8edf, d34e1c7) and
the affected suites (plus power, drivers and dynlink, whose code the fixes
touch) re-run: all pass. Final: 70/70 suite runs pass.

| Suite | -smp 1 | time | -smp 4 | time | re-runs (95a8edf; update also on d34e1c7) |
|---|---|---|---|---|---|
| smoke | 5/5 | 72 s | 5/5 | 77 s |  |
| conformance | 3/3 | 118 s | 3/3 | 130 s |  |
| caps | 7/7 | 46 s | 7/7 | 50 s |  |
| drivers | 9/9 | 814 s | 8/8 | 266 s | smp1 9/9 (824 s); smp4 8/8 (280 s) |
| btaudio | 9/9 | 140 s | 9/9 | 141 s |  |
| bt | 14/14 | 266 s | 14/14 | 266 s |  |
| osk | 6/6 | 502 s | 6/6 | 508 s |  |
| aio | 9/9 | 77 s | 9/9 | 86 s |  |
| iommu | 7/7 | 202 s | 7/7 | 211 s |  |
| interaction | 23/23 | 256 s | 23/23 | 259 s |  |
| desktop | 10/10 | 83 s | 10/10 | 84 s |  |
| desktop24 | **FAIL** 16/17 | 301 s | 17/17 | 247 s | smp1 17/17 (243 s); smp4 17/17 (243 s) |
| storage | 5/5 | 411 s | 5/5 | 402 s |  |
| storage2 | 8/8 | 429 s | 8/8 | 450 s |  |
| network | 10/10 | 134 s | 10/10 | 133 s |  |
| network2 | 8/8 | 773 s | 8/8 | 791 s |  |
| posix | 11/11 | 718 s | 11/11 | 728 s |  |
| smp | 8/8 | 443 s | 8/8 | 439 s |  |
| hardware | 12/12 | 719 s | 12/12 | 721 s |  |
| hardening | 9/9 | 171 s | 9/9 | 111 s |  |
| tls | 5/5 | 66 s | 5/5 | 68 s |  |
| crashcheck-virtio | 1000 cuts x 2 pass | 139 s | 1000 cuts x 2 pass | 131 s |  |
| crashcheck-nvme | 1000 cuts x 2 pass | 109 s | 1000 cuts x 2 pass | 129 s |  |
| power | 7/7 | 315 s | 7/7 | 289 s | smp1 7/7 (499 s); smp4 7/7 (415 s) |
| users | 4/4 | 242 s | 4/4 | 249 s |  |
| guide | 2/2 | 160 s | 2/2 | 157 s |  |
| media | 14/14 | 258 s | 14/14 | 267 s |  |
| observability | 6/6 | 223 s | 6/6 | 228 s |  |
| interaction-iommu | 23/23 | 221 s | 23/23 | 224 s |  |
| power-iommu | 7/7 | 260 s | **FAIL** 6/7 | 245 s | smp1 7/7 (410 s); smp4 7/7 (317 s); smp4 7/7 (316 s); smp4 7/7 (319 s) |
| upgrade | **FAIL** 1/3 | 485 s | **FAIL** 1/3 | 540 s | smp1 3/3 (1313 s); smp4 3/3 (1357 s) |
| update | **FAIL** 1/5 | 323 s | **FAIL** 1/5 | 467 s | smp1 **FAIL** 4/5 (947 s); smp4 **FAIL** 4/5 (988 s); d34e1c7 smp1 5/5 (1013 s); d34e1c7 smp4 5/5 (995 s) |
| ssh | 15/15 | 160 s | 15/15 | 163 s |  |
| dynlink | **FAIL** 6/7 | 31 s | 7/7 | 28 s | smp1 7/7 (28 s); smp4 7/7 (30 s) |
| ports-guest | 37/37 | 368 s | 37/37 | 276 s |  |

First-pass failures and causes:

* **desktop24 -smp 1 app-music** (test race): track 1 lasts 1.5 s and
  ended by itself before the N key arrived, so N skipped track 2. The test
  accepts and checks both orders.
* **power-iommu -smp 4 s3-100-cycles-devices** (kernel bug): see above
  (suspend vs claim). After the fix power-iommu passed 3 times at -smp 4
  and once at -smp 1, power once at each.
* **upgrade 1/3 and update 1/5 at both CPU counts** (product bug):
  `.searchkey` rewritten at every login. After the fix upgrade 3/3 at
  both; update then failed `tampered` 4/5 at both (the partial-download
  ESP space bug, now fixed): 5/5 at both on d34e1c7.
* **dynlink -smp 1 libc-update** (test): the kernel heap's growth log and
  indexd's start line interleaved with the programs' output; filtered.
* **crashcheck-virtio -smp 4** (the open item of Integration 2.0): passed
  in this matrix (131 s at -smp 4, 139 s at -smp 1); the timeout did not
  recur, still not root-caused.

### Syscall fuzzing

`tools/syscall_fuzz.py --seconds 1500`, fuzz build of d34e1c7, both CPU
counts in parallel (with update -smp 1/4 and then the selfhost guest
running on the same host):

| CPUs | wall | guest time | iterations | coverage PCs | findings |
|---|---|---|---|---|---|
| 1 | 1528 s | ~385 s | 11,588,095 | 1,625 | 0 (no panic, no lock-validator or UBSan report, no stall) |
| 4 | 1530 s | ~385 s | 8,181,939 | 1,653 | 0 (same) |

### Self-hosting

`tools/selfhost_test.py` (guest mode, the 1.1/1.2 acceptance; release
image built on Aurora under QEMU TCG `-smp 4 -m 4G`, `make -j4`, with the
relinked toolchain package `build/toolchain/package`), on d34e1c7:
**340/340 files identical** to the host build, among them
`kernel.elf` `be76b848bc005c57f136ede6670ebb85f36512eb44b89bfea3f3358b521832e2`,
`initramfs.img` `49605effc0aa25725e67cb775481bb824d49290066c6ee91582954b06bd05c3d`,
`aurora.img` `184eeede4d77ec0e14412b5ad202cf036cb3bb411a86a99fb44f536eb0747933`.
Build on Aurora 1,542 s (reference build 100 s, input archive 16,146 files,
293 MB; whole run 1,774 s); 0 make retries, 0 compiler crashes. The
6-hour clang self-rebuild (`--compiler --sample 0`) was not run.

### Not run / open

* The 6-hour clang self-rebuild (`make selfhost-clang`) was not run.
* `release_test.py` (needs the release signing key), the soaks.
* crashcheck-virtio -smp 4's single timeout from Integration 2.0 is not
  root-caused (not seen again here).
* The 1.1 toolchain package in `build/toolchain/package-1.1` stays
  unusable on 1.x kernels by design; use the relinked
  `build/toolchain/package` (D-INT-12).

## Integration 2.0 (branch `integration-2.0`)

`integration` (7ae194a: 1.0-rc2 + 2.0a/2.0d + 2.1/2.2/OSK + 2.3) +
`roadmap-1.0-freeze` (7b382cb, the rest of rc2: fuzzer T-17, power_test S3
race fix, rc2 STATUS) + `roadmap-2.0c` (ba435a7, containing 2.0b 430dc89),
merged in that order with `--no-ff` (b874ef8, a8ccbb5). Decision D-INT-9.

What changed on the merged tree (each with its test below):

* **Per-device driver default (D-INT-9).** NVMe is driven by `nvmed` by
  default; virtio-net stays with the in-kernel driver unless the boot option
  `netdrv=user` (vnetd receive is ~95 % slower under TCG and failed
  `network2` tcp-throughput). `make drivers` boots with `netdrv=user`.
  Evidence: `network2` tcp-throughput passes at -smp 4 (virtio-net receive
  4,518 KiB/s median, baseline 504) and -smp 1; boot log
  `drivers=user netdrv=kernel`; `drivers` bind/nic-kill/iommu-drivers still
  bind `vnetd`; `drivers` perf at -smp 1 (median of 3 boots, kernel ->
  user): TCP receive 5,051 -> 228 KiB/s (-95.5 %), TCP send 5,780 -> 1,459
  (-74.7 %), raw NVMe write 37,037 -> 19,608 (-47.1 %), PFS write+fsync
  2,520 -> 2,036 (-19.2 %), ping 2.6 -> 8.4 ms.
* **ABI 1.3** (2.0b minor 2 + 2.0c minor 3 on D-INT-7's minor 1).
  `abi_freeze.py --check`: 1021/1021 + 270/270 frozen 1.0 lines hold.
  `--holes`: two new 2.0c structures had implicit padding; explicit spare
  words added (only `aurora_dirent`, frozen in 1.0, remains). `abitest`
  gained a 1.3 group (calls 311-315): conformance `abi-current` 392/392
  checks, 139/139 calls issued (before: "calls never issued: 311..315").
* **Pinned 1.0 binaries on ABI minor 3:** conformance `pinned-1.0` passes
  at -smp 1 and 4 (abitest 338/338 checks, 120 calls; posixtest, sigtest,
  proctest, tlsalign, hello).
* **captest forge** (test bug): parent and child shared one pipe for both
  directions, so the child could read back its own value; failed once at
  -smp 4 ("child value"). Two pipes now.
* **hardware storage-irq-modes** boots with `drivers=kernel`: it checks the
  in-kernel NVMe driver's counters, and with nvmed binding mid-test the
  flush went through nvmed (kernel flushes=0; failed at -smp 1 and 4).

### Build and host tests

Commit 168e514: `tools/build.py build --variant release test panic fuzz`
0 warnings; host tests 47/47 (incl. abi-freeze, syscall-reference,
drvring, drvpolicy); `check --variant release` all ok.

### Suite matrix (-smp 1 and -smp 4)

Full matrix on 4b986c9 (two lanes in parallel, -smp 4 started 5 min
after -smp 1; 11:40-14:35, 2 h 55 min wall; other agents' QEMU guests ran
on the same host meanwhile). First pass: -smp 1 30/31 suites, -smp 4 28/31.
The four failures were fixed or re-checked and the affected suites re-run
on 168e514 (15:05-15:30): all pass. Final: 62/62 suite runs pass.

| Suite | -smp 1 | time | -smp 4 | time | re-run on 168e514 |
|---|---|---|---|---|---|
| smoke | 5/5 | 66 s | 5/5 | 71 s |  |
| conformance | 3/3 | 119 s | 3/3 | 123 s |  |
| caps | 7/7 | 45 s | **FAIL** 6/7 | 46 s | smp1 7/7 (44 s); smp4 7/7 (45 s) |
| drivers | 9/9 | 750 s | 8/8 | 232 s |  |
| btaudio | 9/9 | 136 s | 9/9 | 137 s |  |
| bt | 14/14 | 248 s | 14/14 | 250 s |  |
| osk | 6/6 | 466 s | 6/6 | 475 s |  |
| aio | 9/9 | 72 s | 9/9 | 77 s |  |
| iommu | 7/7 | 170 s | 7/7 | 176 s |  |
| interaction | 23/23 | 252 s | 23/23 | 248 s |  |
| desktop | 10/10 | 82 s | 10/10 | 80 s |  |
| storage | 5/5 | 348 s | 5/5 | 360 s |  |
| storage2 | 8/8 | 373 s | 8/8 | 378 s |  |
| network | 10/10 | 127 s | 10/10 | 128 s |  |
| network2 | 8/8 | 735 s | 8/8 | 754 s |  |
| posix | 11/11 | 679 s | 11/11 | 675 s |  |
| smp | 8/8 | 403 s | 8/8 | 392 s |  |
| hardware | **FAIL** 11/12 | 867 s | **FAIL** 11/12 | 623 s | smp1 12/12 (609 s); smp4 12/12 (618 s) |
| hardening | 9/9 | 206 s | 9/9 | 184 s |  |
| tls | 5/5 | 113 s | 5/5 | 97 s |  |
| crashcheck-virtio | 1000 cuts x 2 pass | 119 s | **FAIL** timeout | 392 s | smp1 1000 cuts x 2 pass (112 s); smp4 1000 cuts x 2 pass (118 s); smp4 1000 cuts x 2 pass (105 s); smp4 1000 cuts x 2 pass (108 s) |
| crashcheck-nvme | 1000 cuts x 2 pass | 173 s | 1000 cuts x 2 pass | 137 s |  |
| power | 7/7 | 463 s | 7/7 | 368 s |  |
| users | 4/4 | 258 s | 4/4 | 264 s |  |
| guide | 2/2 | 143 s | 2/2 | 147 s |  |
| media | 14/14 | 248 s | 14/14 | 259 s |  |
| observability | 6/6 | 292 s | 6/6 | 286 s |  |
| interaction-iommu | 23/23 | 237 s | 23/23 | 241 s |  |
| power-iommu | 7/7 | 393 s | 7/7 | 300 s |  |
| upgrade | 3/3 | 1093 s | 3/3 | 1192 s |  |
| update | 5/5 | 801 s | 5/5 | 953 s |  |

* **crashcheck-virtio -smp 4 timeout:** `crashgen 150` printed 146 of 150
  rounds before the harness's 300 s timeout; no panic, no error in the
  serial log. Not reproduced: 3 re-runs on 4b986c9 (188, 131, 119 s) and
  3 on 168e514 (118, 105, 108 s) pass; crashcheck-nvme (now through nvmed)
  passed at both CPU counts. Not root-caused; host load (two matrix lanes
  plus three QEMU guests of other agents) is the likely cause but is not
  proven.
* **128 MiB cases (D-INT-3):** the suites no longer contain
  `boot-uefi-128M` or `lowmem-128M` (smoke and media list 256 MiB and up),
  so nothing to report as failed.
* **power -smp 4 HDA bit-exact** (intermittent, seen once earlier): did
  not recur (power and power-iommu 7/7 at both CPU counts).

### Syscall fuzzing

`tools/syscall_fuzz.py --seconds 1500`, fuzz build of 4b986c9, both CPU
counts in parallel (14:35-15:01):

| CPUs | wall | guest time | iterations | coverage PCs | findings |
|---|---|---|---|---|---|
| 1 | 1522 s | ~397 s | 19,425,514 | 1,624 | 0 (no panic, no lock-validator or UBSan report, no stall) |
| 4 | 1525 s | ~385 s | 22,796,326 | 1,672 | 0 (same) |

Not run: `release_test.py` (needs `tools/build.py release` with the
release signing key), soak.

## 2.0c: User-space driver framework

Built on `roadmap-2.0c` from `roadmap-2.0b` (430dc89). NVMe and virtio-net
run as processes (`nvmed`, `vnetd`) that receive device-memory, IRQ and
DMA-buffer handles; a supervisor (`drvsup`, started by init) restarts a
crashed driver, and the kernel replays the requests it had in flight where
that is safe. Default `drivers=user`; `drivers=kernel` keeps the in-kernel
drivers, which also remain the automatic fallback. Design:
[docs/drivers.md](docs/drivers.md); decisions D-2.0c-1..12; 2.0e list:
[docs/abi/deprecations.md](docs/abi/deprecations.md). Results: QEMU 11.1
TCG on a shared Windows host with other agents' QEMU jobs, 2026-11-30.
**All from QEMU device models; none from real hardware.**

| Criterion | Status | Evidence |
|---|---|---|
| Drivers run as processes with device-memory, IRQ and DMA-buffer handles | implemented+tested | `make drivers` `bind` (nvmed: BAR0 via an MMIO handle, mapped uncached; MSI-X vector 1 forwarded to an IRQ handle, masked until acknowledged: 223 interrupts for 222 requests; queues and PRP lists in a DMA buffer); vnetd (port I/O through `SYS_DEVICE_PIO`, virtqueues in a DMA buffer) |
| Real MMIO handles: no-free flag, uncached user mappings | implemented+tested | `shm_obj.devmem`, `PTE_PCD/PWT` + software bit `PTE_DEV` (never released as RAM, never reached through the direct map); every NVMe test |
| Interrupt-safe IRQ path, masking until the driver acknowledges, MSI-X | implemented+tested | `hirq_raise` (atomic count, IRQ-safe wake), MSI-X entry masked in the handler and unmasked by the acknowledge; INTx not forwarded (D-2.0c-11) |
| A DMA domain per driver process | implemented+tested | `iommu-drivers`: domains `"nvme0 pid 8"`, `"vnet0 pid 9"` in `/dev/iommu`; destroyed with the binding |
| Unbind the in-kernel driver; fallback | implemented+tested | hand-over at run time (D-2.0c-7) in every NVMe/network suite; `giveup-fallback` (supervisor gives up after 5 crashes, the in-kernel driver completes the waiting write); `kernel-option` (`drivers=kernel`); 15 s no-driver timeout (code path, not forced by a test) |
| Revoke a crashed driver's handles | implemented+tested | `revoke()`: bus mastering off, vectors masked, the driver's register/buffer/ring mappings removed at once, domain detached, SIGKILL if alive; derived handles never leave the process (no TRANSFER, not inherited or forked) |
| Supervisor restarts drivers, replays safe requests | implemented+tested | `nvme-kill-fsync` (3 losses, 3 requests replayed), `nic-kill` (32 receive buffers replayed); host `drvring` (replay order, new ids, refill, sends dropped, completed reads re-read), `drvpolicy` |
| NVMe in user space, block I/O through a request ring (2.0d design) | implemented+tested | D-2.0c-1; `bind`, `crashcheck-nvme` (1000 cut points, all pass, -smp 1 and 4, through nvmed) |
| NIC in user space (virtio-net: what the network tests use) | implemented+tested | `make network` 10/10 and `network2` functional scenarios through vnetd; e1000e stays in the kernel (D-2.0c-12) |
| **Acceptance 1**: killing the NVMe driver mid-write recovers without a reboot, all fsynced data survives | **pass** (-smp 1 and 4) | `nvme-kill-fsync`: PFS `/home` on NVMe, 400 write+fsync rounds while the driver crashes on a request in flight and is SIGKILLed twice; no error, no reboot; hard power-off; second boot: all 12 files match their last fsync |
| **Acceptance 2**: killing the NIC driver drops connections, network back without a reboot | **pass** (-smp 1 and 4) | `nic-kill`: ping 3/3 and a new TCP echo after the restart; the open connection *survived* (TCP retransmitted) in every run |
| **Acceptance 3**: a malicious driver cannot DMA outside its grants, the fault is logged | **pass** (-smp 1 and 4, VT-d model) | `malicious-dma`: 4 attacks from user space with edu (write/read a never-granted page, guard page, after close): 4 VT-d faults from edu's source id, each driver revoked and killed, victims unchanged; `malicious-dma-control` (no IOMMU: the attack reaches memory) |
| **Acceptance 4**: process-handle isolation | **pass** | `make caps` 7/7 at -smp 1 and 4 |
| Syscalls 311-319 only | done | 311-315 (ABI 1.3), 316-319 reserved; `abi_freeze.py --check` 1021/1021 + 270/270 |
| USB raw access | **documented, not replaced** | btd stays on `/dev/usbraw` (D-2.0c-10); `make bt` 14/14 at -smp 1 and 4 |
| S3 with user-space drivers | pass | `make power` 7/7 (-smp 1); the 100-cycle scenario with NVMe + virtio-net: drivers revoked and restarted every cycle (96 revocations "stopped for suspend" in one run). -smp 4: see below |
| Throughput/latency cost reported | done | below |
| Fuzz target for the driver protocol | done | libFuzzer `drvring`: 1800 s, 8,696,409 executions, 0 findings; corpus minimized to 311 |

### Performance: user-space vs in-kernel drivers

`make drivers` `perf`, -smp 1, median of 3 boots each of `drivers=kernel`
and `drivers=user`, same test image and disk layout, TSC-timed (`bench`)
except raw NVMe (`blktest`, guest clock) and ping (guest ms):

| Measure | in-kernel | user space | change |
|---|---|---|---|
| PFS write+fsync, 16 x 64 KiB (`bench file`) | 2,672 KiB/s | 2,063 KiB/s | -23 % |
| PFS read (`bench file`, cached) | 107,462 KiB/s | 81,599 KiB/s | -24 % |
| raw NVMe write, 8 MB (`blktest`) | 40,816 KiB/s | 20,202 KiB/s | -51 % |
| raw NVMe read, 8 MB | 41,667 KiB/s | 20,833 KiB/s | -50 % |
| TCP send 4 MiB (virtio-net) | 7,801 KiB/s | 1,431 KiB/s | -82 % |
| TCP receive 4 MiB | 4,535 KiB/s | 226 KiB/s | **-95 %** |
| ping RTT to the host | 2 ms | 8.4 ms | +6.4 ms |

The block cost is the round trip per request (doorbell, the driver's wake-up
and system calls, the completion kick; under the gate) on a path that is
synchronous one request at a time; it halves raw throughput and costs a
quarter at the file level. The network cost is far larger, mainly on
receive: vnetd polls (no interrupt from the legacy device) and a received
frame waits for vnetd's poll and then the stack's, which multiplies the
round-trip time; `network2`'s `tcp-throughput` gate (virtio-net receive
above the 1.0g baseline of 504 KiB/s) **fails** with vnetd (receive
227-264 KiB/s at -smp 1, 349-387 at -smp 4; send 1,066-1,758, above its
554 baseline). Tried without effect: 48 instead of 32 receive buffers, a
1 ms poll while traffic flows, not losing kicks that arrive while the stack
is busy (kept). Not done: an interrupt-driven RX path (modern virtio with
MSI-X), batching kicks. e1000e, still in the kernel, is unaffected
(8-14 MB/s).

### 2.0c suite matrix

Test build; two `run_suites.py` invocations side by side (-smp 1 and -smp
4) next to other agents' QEMU jobs. The first full pass found a
deadlock at -smp 4 (a task parked by the BKL gate took the ticket twice:
`crashcheck-nvme` hung) and a lost wake-up in `poll()` on SMP; both fixed,
then everything was run again ("rerun" below). After the rerun three
changes were made (the receive-path kick fix, the perf script's file
count, a 3 s pause before restarting a driver after a suspend); `drivers`,
`network` and `power` ran again on that final build.

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| `make drivers` (2.0c) | 9/9 incl. perf (final) | 8/8 (final) |
| `make caps` | 7/7 | 7/7 |
| `make smoke` | 5/5 | 5/5 |
| `make integration` | 23/23 | 23/23 |
| `make storage` | 5/5 | 5/5 |
| `make storage2` | 8/8 | 8/8 |
| `make network` | 10/10 (final) | 10/10 (final) |
| `make network2` | 7/8: `tcp-throughput` fails (above) | 7/8: same |
| crashcheck virtio | pass (1000 cuts) | pass |
| crashcheck nvme (through nvmed) | pass (1000 cuts) | pass |
| `make iommu` | 7/7 | 7/7 |
| `make aio` | 9/9 | 9/9 |
| `make hardening` | 9/9 | 9/9 |
| `make power` | 7/7 (final) | 7/7 (final, after a test fix below) |
| `make bt` | 14/14 | 14/14 |
| `make test` (host) | 46/46 (incl. `drvring` 287, `drvpolicy` 70 checks, syscall reference, abi-freeze) | n/a |
| `make fuzz` (corpus replay incl. `drvring`) | all ok | n/a |

`make power` -smp 4: `s3-desktop-entry-points` failed twice on the 2.0c
build and passed on the 2.0b build (built from `roadmap-2.0b` in a separate
build directory): the test waited for the display server's resume marker
and then for the Terminal's `systemctl: resumed` *after* it, and with one
more process (drvsup) the Terminal now sometimes prints first; the marker
was in the log every time. The test now looks for it from before the
cycle (`tools/power_test.py`); 7/7 after that. `s3-virtio-net` failed once
(no DHCP lease after the last resume: the renewal was lost while vnetd
took the device back); drvsup now waits 3 s before restarting a driver
after a suspend, and it passed in both later runs.

`network2` `ssh-session` failed in the first pass at both -smp (the two
runs created the same `build/ssh-venv` at once); it passed in the rerun.

Not run: `make conformance` (pinned 1.0 binaries), `make syscall-fuzz`
(the 1.0 agent is on its pre-existing stall; calls 311-315 are in its pool
by number range), `make smp`, `make hardware`, `make tls`, `make posix`,
`make desktop`, `make users`, `make media`, `make osk`, `make
observability` except `crash-dump-backtrace`, which passed with nvmed
bound (the dump was written through the panic take-over, D-2.0c-9) (the crash-dump path changed: D-2.0c-9, not exercised by a
test here), `make btaudio`, the soaks. Known pre-existing: 128 MiB boots
(D-INT-3).

## 2.0b: Capability handles

Built on `roadmap-2.0b` from `integration-1.6-1.8` (835c844). Every
descriptor-table entry is a capability handle (object + rights + random
tag), named by its slot or a tagged handle value; rights only shrink; one
rights table serves the dispatcher and the 2.0d ring; device/MMIO/IRQ/DMA
handles on the test device `capstub`; the 1.3 sandbox rebuilt on handles.
Design: [docs/capabilities.md](docs/capabilities.md); decisions
D-2.0b-1..11; 2.0e list: [docs/abi/deprecations.md](docs/abi/deprecations.md).
Results: test build, QEMU 11.1 TCG on a shared Windows host with other QEMU
jobs, 2026-11-30. **All from QEMU; none from real hardware.**

| Criterion | Status | Evidence |
|---|---|---|
| Every kernel object reached through a handle with rights (memory region, IRQ, device, file, socket; window via its connection and surface handles, D-2.0b-11) | implemented+tested | `make caps` `caps-forge`, `caps-device`; `SYS_HANDLE_INFO` kinds |
| Handles duplicated, reduced (never raised), passed over IPC | implemented+tested | `caps-rights`, `caps-ipc` (new `SYS_HANDLE_SEND/RECV` and 1.x `sendmsg`); host `handle` `dup_and_reduce_never_raise` (every rights x mask pair), `randomized_model` |
| uid/mode bits as a policy layer | implemented+tested | minting only (D-2.0b-6): directory WRITE right from mode/uid/sandbox, device open root-only; `caps-device` (uid 1000 uses a passed device handle, cannot mint), `caps-sandbox` |
| 1.3 sandbox on handles; holds only launch grants | implemented+tested | `SYS_HANDLE_SANDBOX`; `caps-sandbox` (`sandbox` tool child holds only 0-2 / + `--keep`); `make users` 4/4 at -smp 1 and 4 (sbtest 26/26 as alice and root, nested widen refused, 12/12 newer calls, audit) |
| 2.0d ring `prepare()` checks handle and rights | implemented+tested | `caps-ring` (READ ok, WRITE/FSYNC -EACCES on a READ handle, forged/closed -EBADF); host `ring_rights_table` (ring == matching syscall) |
| Syscalls 300-319: dup/reduce/info/close, send/recv, sandbox, device/MMIO/IRQ/DMA | implemented+tested (300-310; 311-319 reserved for 2.0c) | abitest group 1.2 issues every one (`make conformance` 134/134 calls) |
| Device/IRQ/DMA handles for 2.0c, tested with a stub | implemented+tested (stub only) | `caps-device`: MMIO mapping seen by the device, IRQ count/poll/ring wait, DMA into the granted buffer only, blocked past/before it and after release; also with VT-d (`AURORA_TEST_IOMMU=1`, IOVA 0x100000) |
| Cannot use a handle never given (forged, guessed, other process, closed+reused) | tested | `caps-forge` (8,014 forged values, child's values, spawned child, stale after reuse and dup2), `caps-garbage` (~25,000 forged/stale per run); host `forged_values_rejected`, `stale_value_after_reuse`, `foreign_table_values` |
| Cannot raise rights (dup, reduce, IPC, ring, mmap/mprotect, spawn, derived) | tested | `caps-rights`, `caps-ipc`, `caps-ring`, `caps-device`; `caps-garbage` model check |
| 1.x ABI kept; pinned 1.0 binaries run | tested | `abi_freeze.py --check` 1021/1021 + 270/270; `make conformance` pinned-1.0 6/6 at -smp 1 and 4; nothing removed (deprecation list) |
| Fuzz target for handle calls / IPC passing | tested | libFuzzer `handle`: 600 s, 2,371,618 executions, 0 findings (corpus 275); in-guest `caps-garbage` 200,000 model-checked calls in ~3 s; `make syscall-fuzz` with 300-319 in the pool: 0 findings, runs cut short by a pre-existing stall (below) |

### 2.0b suite matrix

`roadmap-2.0b` at ca06688 (code identical to the later commits except
sysfuzz), test build; two `run_suites.py` invocations side by side
(-smp 1 and -smp 4) next to other agents' QEMU jobs.

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| `make caps` (2.0b) | 7/7 | 7/7 |
| `make users` | 4/4 | 4/4 |
| `make smoke` | 5/5 | 5/5 |
| `make integration` | 22/23; re-run 23/23 | 23/23 |
| `make posix` | 11/11 | 11/11 |
| `make desktop` | 10/10 | 10/10 |
| `make storage` | 5/5 | 5/5 |
| `make network` | 10/10 | 10/10 |
| `make hardening` | 9/9 | 9/9 |
| `make aio` | 9/9 | 9/9 |
| `make iommu` | 7/7 | 7/7 |
| `make conformance` (incl. pinned 1.0) | 2/3, re-run 3/3 | 3/3 |
| `make test` (host) | 44/44 (incl. `handle` 210,243 checks, syscall reference, abi-freeze) | n/a |
| `make fuzz` (`handle` corpus replay) | ok, 275 inputs | n/a |
| `make syscall-fuzz` (handle calls in the pool) | n/a | 0 panics / 0 UBSan / 0 lockdep in 3 runs, but each run stops making progress early (see below) |

Failures in the matrix, both re-run on the same build:
`process-memory-reclaimed` (-smp 1) saw 191,732 -> 191,620 KiB free over 10
`hello` runs (limit 64 KiB); three isolated re-runs went *up* (+564,
+476, +484 KiB), i.e. background allocation noise during the long run, not
a per-process leak. `abi-current` (-smp 1) failed one check, a `ping6` to
slirp's IPv6 host timing out under load; the re-run passed 385/385.

**Syscall fuzzer: pre-existing stall, not caused by 2.0b.** With the
handle calls 300-319 added to the pool, two 15-minute runs (seed 0) and a
7-minute run (seed 1) found no panic, UBSan or lockdep report (9.0 M, 11.6 M
and 5.4 M calls; coverage up to 1,662 PCs), but each time all guest output
stops at the same guest second for the same seed (232 s for seed 0, 108 s
for seed 1) and the fuzzer makes no more progress. The same stall at 108 s
happens with the handle calls removed from the pool, and with the unchanged
pre-2.0b kernel and fuzzer built from `integration-1.6-1.8` (835c844) in a
separate worktree: it is a pre-existing problem of this base (deterministic
per seed, so reproducible with `--seed 1`), not investigated further here.
The 1.0 section's 30-minute run predates the merges into this base.

Not run: `make caps` under the IOMMU lane in full (only `caps-device`
and `caps-ring` with `AURORA_TEST_IOMMU=1`), `make smp`, `make hardware`,
`make tls`, crashcheck, `make storage2`, `make network2`, `make media`,
`make power`, `make bt`/`btaudio`, `make osk`, `make observability`, the
soaks. Known pre-existing: 128 MiB boots fail (D-INT-3; the minimum is 256
MiB).

> **SSH server (Dropbear)** was built on `roadmap-ssh` from `integration`
> (7ae194a); its section comes first.

## SSH server (branch `roadmap-ssh`, on `integration` 7ae194a)

Dropbear 2026.94 (SHA-256 `e098034a843699200c8c977a991fff73159735bf795d5f72ef672c41a6b1ae81`,
the newest release in its SHA256SUM on 2026-11-30) now also provides the
server (`/system/bin/dropbear`) and `scp`. Design: `docs/ssh.md`;
decisions D-SSH-1..11; tests: `make ssh` (`tools/ssh_test.py`). All
results from QEMU (TCG) on the Windows 11 host, code commit 54802a3.

| Criterion | Status | Evidence (`make ssh`) |
|---|---|---|
| Dropbear ported (server, client, dropbearkey, scp) | implemented+tested | built without configure; network2 `ssh-session` still passes on the same objects; `scp -O` upload in `cat-pipe-1MiB` |
| Host keys generated on first start, kept, 0600 | implemented+tested | `service-off-by-default` (Ed25519 + ECDSA generated once), `hostkey-stable-reboot` (fingerprints equal after a reboot, `StrictHostKeyChecking=yes`), `hostkey-files` (data disk read on the host: dir 0700, keys 0600, uid 0) |
| Password auth through the 1.3 account database (Argon2id) | implemented+tested | `password-login` (2.6-2.8 s per login under TCG), `wrong-password` (wrong password and right password + NUL refused) |
| Public-key auth via `~/.ssh/authorized_keys` | implemented+tested | `pubkey-login` (host OpenSSH, Ed25519, passwords off, two users) |
| Root login disabled by default; configurable | implemented+tested | `root-password-refused` (root's correct password, `root login rejected`); `root-login-configurable` (`permit_root_login yes` + `systemctl restart ssh`) |
| Started by the service manager, off by default, enabled by a setting | implemented+tested | `service-off-by-default` (disabled, no process until `systemctl enable ssh`); boot 2 starts it from the kept setting |
| PTY sessions, exec, exit status, window size | implemented+tested | `pty-session` (`/dev/tty`, `stty size` 24 80 -> 40 100 after a window change, `exit 3` -> 3, `ssh -tt`), `exit-status` (`exit 7` -> 7) |
| Byte-identical copy through `cat` (1 MiB) | implemented+tested | `cat-pipe-1MiB` (1 MiB round trip in 1.1-1.2 s; 60000 bytes stored and read back) |
| 20 concurrent sessions | implemented+tested | `concurrent-20` (10 per user, D-SSH-11; 51 of 64 process slots in use) |
| Survives client disconnects, no zombies | implemented+tested | `disconnect-no-zombies` (dropped pty session with `sleep 300`, killed client running `cat`: no zombie, no leftover, same listener) |
| dbclient from the guest | implemented+tested | `guest-dbclient` (to the guest's own server through the port forward; to network2's paramiko server on the host) |
| Privileges dropped to the user after auth | implemented+tested | every session's `id` shows the user; `ps` shows session processes with the user's uid |
| Sandboxing | not done (by design) | pre-auth cannot be sandboxed (SYS_AUTH refuses sandboxed callers), D-SSH-5 |
| Auth path fuzzing | implemented+tested (over the wire) | `auth-fuzz`: 40 garbage connections + 160 connections x 3 crafted USERAUTH_REQUESTs; no libFuzzer target (D-SSH-7) |

Kernel fix found by the suite: `tcp_bind` refused `0.0.0.0:22` next to an
IPv6-only `[::]:22` (D-SSH-9). Dropbear fixes: pty output lost on EOF/exit
(D-SSH-8), `authorized_keys` euid switch (D-SSH-10).

### Final run (2026-11-30, code commit 54802a3)

The -smp 1 and -smp 4 lanes ran side by side (separate
`AURORA_TEST_RESULTS`), with other agents' QEMU runs on the same host.

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| host unit tests (`build.py test`) | 44/44 (9 min 21 s) | - |
| `build.py check` | 29 ok, 0 FAIL (111 user programs) | - |
| ssh (new) | 15/15 (212 s) | 15/15 (210 s) |
| smoke | 5/5 (68 s) | 5/5 (71 s) |
| posix | 11/11 (591 s) | 11/11 (609 s) |
| network | 10/10 (128 s) | 10/10 (127 s) |
| network2 | 8/8 (658 s; incl. `ssh-session`) | 8/8 (680 s) |
| users | 4/4 (272 s) | 4/4 (275 s) |
| hardening | 9/9 (166 s) | 9/9 (106 s) |

Not covered: real hardware; IPv6 clients (the listener binds `[::]:22`,
only IPv4 through the port forward was tested); SFTP (not provided);
other client implementations than OpenSSH 10.6p1, paramiko 3.5.1 and
dbclient.

> **2.4 (desktop and apps)** was built on `roadmap-2.4` from `integration`
> (7ae194a); its section comes first.

## 2.4: Desktop and apps (branch `roadmap-2.4`)

Virtual desktops, snapping and tiling, a notification centre, file search
kept current by file-change notifications, previews and snapshot browsing
in Files, six apps (one of them 1.6's Images), Terminal tabs, IPP printing,
translatable strings with locale-aware numbers and dates, a crash reporter
and a screen reader (design: docs/desktop.md "2.4"; decisions
D-2.4-1..15; branch `roadmap-2.4` from `integration` at 7ae194a). **No new
system call**: `/dev/fsevents` and `/dev/crashlog` are registered device
nodes. Protocol additions: `C_NOTIFY = 40`, `C_A11Y_WATCH = 41`,
`S_A11Y_EVENT = 100` (`PROTO_MINOR` 2). Results: the `test` build in QEMU
(TCG, OVMF, user networking) on a shared Windows host, 2026-11-30. QEMU
TCG on this host runs about 3.9x slower than real time.

| Item | Status | Evidence (`make desktop24` unless named) |
|---|---|---|
| Virtual desktops | implemented+tested | wm-desktops: screen pixels, focus, Alt+Tab, moving windows, menu-bar squares |
| Window snapping and tiling | implemented+tested | wm-snap-tile: exact half geometry, restore, edge drag, 3 windows tiled without overlap |
| Notification centre | implemented+tested | notifications: banner and centre goldens, keyboard dismissal, the bell |
| File search, index kept current by notifications | implemented+tested | search-index: `indexd probe` found new files after 19/18/13 ms (-smp 1) and 15/10/17 ms (-smp 4) of guest time (CLOCK_MONOTONIC_RAW); rename and remove followed; Search window golden |
| Previews in Files | implemented+tested | files-preview: image and text goldens |
| Browsing snapshots in Files | implemented+tested (mount needs root, D-2.4-6) | files-snapshots: the old content of a changed file |
| Image viewer | 1.6's Images; golden + keys | app-images |
| Music player | implemented+tested (WAV only) | app-music: golden; play, pause, next, end of track, stop |
| Code editor with syntax highlighting | implemented+tested | app-code: golden, saved text CRC; host `apps24` syntax checks |
| Mail client (IMAP, SMTP over TLS) | implemented+tested against a host test server | app-mail: untrusted server refused, inbox and message goldens, bodies byte-identical both ways |
| Calculator | implemented+tested | app-calculator: golden, values, errors; host `apps24` (20,000 random inputs) |
| System monitor | implemented+tested | app-monitor: header golden, sort, ending a process |
| Terminal tabs | implemented+tested | terminal-tabs |
| Printing over IPP | implemented+tested (no ipps, D-2.4-12) | print-ipp: 3 jobs byte-identical at `tools/ipp_test_server.py`; host `apps24` IPP checks |
| Translatable UI strings, locale-aware dates and numbers | implemented+tested (German; partial coverage, D-2.4-8) | i18n: German Calculator and Apps menu goldens, `1.234.500`, `30.11.2026, 17:03`; host `apps24` |
| Crash reporter on crash records | implemented+tested | crash-report: crash_level3 <- crash_level2 <- crash_level1 <- main; a GUI app's SIGABRT |
| Screen reader on the 1.6 accessibility hooks | implemented+tested (text output, no synthesizer, D-2.4-11) | screen-reader: 12 utterances in order, the same in ~/.speech.log |

### 2.4 acceptance tests

| Acceptance test | -smp 1 | -smp 4 |
|---|---|---|
| Golden screenshots for each new app (Calculator, Monitor header, Music, Code, Mail inbox + message, Images, Search; also notifications, Files, tabs, German UI) | pass | pass |
| Search finds a file within 2 s of its creation (guest time; worst of 3) | pass, 19 ms | pass, 17 ms |
| An IPP print job reaches a test print server byte-identical | pass | pass |
| A crashing app produces a report with a symbolized backtrace | pass | pass |
| Every new app usable with the keyboard alone (scripted per app: F10/Apps menu, then keys only) | pass | pass |

The search figure is guest time from `open(O_CREAT)` to a query that
returns the path; at the measured 3.9x TCG slowdown it is the real-time
estimate, and well inside 2 s even if the guest clock ran at host speed.

### 2.4 suite matrix

`roadmap-2.4` (code at 7359726), test, release and panic builds,
`tools/run_suites.py` at -smp 1 and -smp 4 side by side (separate
`AURORA_TEST_RESULTS`), 2026-11-30:

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| `make desktop24` (2.4) | 17/17 (242 s) | 17/17 (243 s) |
| `make desktop` | 10/10 | 10/10 |
| `make integration` | 23/23 | 23/23 |
| `make osk` | 6/6 | 6/6 |
| `make smoke` | 5/5 | 5/5 |
| `make storage` | 5/5 | 5/5 |
| `make media` | 14/14 | 14/14 |
| `guide_test.py` | 2/2 | 2/2 |
| `make users` | 4/4 | 4/4 |
| `make power` | 7/7 | 7/7 |
| `make test` (host) | 45/45 suites (new `apps24`: 25,218 checks; frozen 1.0 ABI and protocol tables hold, 165 additions) | n/a |
| `make check` (release) | 29/29 | n/a |

No lock-validator report and no panic in these runs. 0 compiler warnings
in the test, release and panic builds. Not re-run: posix, network, smp,
hardware, observability, aio, bt, btaudio, update, crashcheck. Not run:
real hardware, a real printer, a real mail server (by design), speech.
The 128 MiB boot cases remain out of scope (D-INT-3).


## 1.2: Shared libraries and a ports tree (branch `roadmap-1.2`)

Built on `integration` (7ae194a) after merging `roadmap-1.1` (merge
19adcdc; the selfhost build.mk catch-up merged as ec17072). Dynamic
linking (docs/dynamic-linking.md, D-1.2-1..7) and 27 ports
(docs/ports.md, D-1.2-8, D-1.2-10). No system call added (D-1.2-9).
QEMU TCG on the Windows host; nothing here ran on hardware.

| Roadmap item | Status | Evidence |
|---|---|---|
| A dynamic linker | **implemented+tested** | `/system/lib/ld.so` (`user/ld`, 22 KB static PIE); kernel `PT_INTERP` support with host tests (`elf/pie_interp`, 44/44 host suites). With `AURORA_DYNAMIC_SYSTEM=1` all 109 system programs were linked dynamically and the desktop booted at 256 MiB in 10 s (measurement build only) |
| Lazy binding | **implemented+tested** | `dynlink` lazy-binding: `strtol` bound `(plt, lazy)` between dlprobe's "before" and "after"; bind-now: `LD_BIND_NOW=1` binds it `(plt, now)` before "before"; `_dl_runtime_resolve` keeps `%xmm0-7` (printf of a double after a lazy binding: `runtime`) |
| A shared libc | **implemented+tested** | `/system/lib/libc.so` (827 KB: newlib libc+libm and libaurora, `-fPIC`, initial-exec TLS); TLS in two threads, constructors (`runtime`); every port links against it |
| ASLR for every loaded library | **implemented+tested** | `dynlink` aslr: libc.so at three different page-aligned addresses in three runs (e.g. `0x1185fb7f8000`, `0x1289f1449000`, `0x125414deb000`), the program too; ld.so at its own kernel-chosen base |
| Updating the shared libc fixes a bug in every dynamically linked program without rebuilding them | **pass** | `dynlink` libc-update: `dynrev`/`dynupper`/`dyncount` against `libc-bug.so` print `ba`, `lroW olleH`, `AB`, `HELLO WORL`, `2 ab`, `10 Hello Worl`; only `/work/lib/libc.so` replaced by the fixed libc: `cba`, `dlroW olleH`, `ABC`, `HELLO WORLD`, `3 abc`, `11 Hello World`; program CRC-32s unchanged (`fbcb6d3f`, `6a312414`, `8713ff44`) |
| A ports format: source URL, checksum, patches, build steps | **implemented+tested** | `ports/<name>/Portfile` + `ports/ports.mk` + `port` (verify, extract, patch, copy); 27 ports, 8 with patches |
| Every port builds from a clean tree with checksums verified | **pass (host)** | `tools/ports.py test`: 27/27 from an empty work tree, every log "SHA-256 verified"; a corrupted distfile refused (MISMATCH, nothing extracted); 234 s |
| Built on the OS itself using 1.1 | **pass (10 of 27 on Aurora)** | `tools/ports_test.py` (`-smp 4`, 2 GiB): zlib, bzip2, lua, xxhash, cjson, inih, jsmn, tinyexpr, minilzo, md4c built on Aurora from SHA-256-verified distfiles with the 1.1 toolchain (relinked, D-1.2-10), **every program and library byte-identical to the host build**; times 3-92 s per port (zlib 34 s alone, 247 s while other guests ran; lua 90-92 s). The other 17 were built on the host only |
| Ports run on Aurora | **pass** | `tools/ports_test.py` run-*: 27/27 test commands print the expected output (sqlite query, lua, mujs, gmake --version, round trips through bzip2/lz4/zstd/brotli/libdeflate, CoreMark validated in 14 s, ...) |
| Re-measure 128 MiB with shared libc | **measured: no change** | D-1.2-7: initramfs 11.52 MB static vs 6.67 MB with every system program dynamic; at 128 MiB neither boots (no kernel output in 400 s after Limine starts), at 256 MiB both reach the desktop. Minimum stays 256 MiB (D-INT-3) |
| Pinned 1.0 static binaries keep running | **pass** | `make conformance` at -smp 1 and 4 (matrix below) |

Self-hosting after 1.2 (release image now holds ld.so and libc.so):
`selfhost --host` 113/113 identical; on Aurora (`make selfhost`, -smp 4,
-j4, 4 GiB) **287/287 identical** in 2173 s of build: `kernel.elf`
`287d4cbde248dd56acc403ed536e6abe42a9a13d0700a49e0c5fce5c438430f1`,
`initramfs.img` `f7bd5458d0a55681de5d0bde24d97089893295863d25bd07fe4fff866c14396b`,
`aurora.img` `415ca6678ffd0eae3068b644b285709427996b5586a5faec2c9943d205aec762`;
0 make retries, 0 compiler crashes. The clang self-rebuild (6+ h) was not
re-run.

Suite matrix on the 1.2 tip:

```
smoke              smp=1 exit=0     67s  smoke: 5/5 passed
posix              smp=1 exit=0    683s  posix: 11/11 passed
interaction        smp=1 exit=0    255s  interaction: 23/23 passed
storage            smp=1 exit=0    355s  storage: 5/5 passed
network            smp=1 exit=0    128s  network: 10/10 passed or skipped
hardening          smp=1 exit=0    169s  hardening: 9/9 passed
smp                smp=1 exit=0    406s  smp: 8/8 passed
desktop            smp=1 exit=0     82s  desktop: 10/10 passed
conformance        smp=1 exit=0    118s  conformance: 3/3 passed
dynlink            smp=1 exit=0     26s  dynlink: 7/7 passed
ports              smp=1 exit=0    459s  ports-guest: 37/37 passed (446 s)
smoke              smp=4 exit=0     73s  smoke: 5/5 passed
```

The -smp 4 run of the 1.2 tip was still in progress when this was written; the suites listed above are all that had finished. The merge commit (19adcdc) passed smoke, posix, interaction, storage, network, hardening, smp and desktop at both -smp 1 and -smp 4.

Not done in 1.2: `dlopen`, page sharing of library text between
processes, RELRO, symbol versioning, `DT_RUNPATH`; the ports are not in
the system image (tests carry them on a disk); 17 ports were not built on
Aurora; the 1.1 toolchain package's crash on the merged kernel was worked
around (relinked), not explained.

## 2.2: Bluetooth audio (A2DP source, AVRCP)

Aurora plays to Bluetooth headphones and speakers (design: the "Audio"
section of [docs/bluetooth.md](docs/bluetooth.md); decisions D-2.2-1..11;
branch `roadmap-2.2` from `roadmap-2.1`). New in `user/bt/`: `sbc.c` (our
SBC encoder), `a2dp.c` (AVDTP 1.3, both roles), `avrcp.c` (AVCTP/AVRCP
absolute volume and buttons), an SDP server in `sdp.c`, `btaudio.c` (btd's
bridge to the mixer); the mixer (`user/bin/mixer.c`) gained outputs and
routing. No new system call (360-379 stay free); `clock_gettime` gained
clock id 5, CLOCK_MONOTONIC_RAW (D-2.2-11). Results are the `test` build in
QEMU 11.1.0 (TCG) on a shared Windows host, 2026-11-08, against the
**simulated** adapter and A2DP sink in `tools/btsim.py`. **Nothing has run
on radio hardware or with a real headset.** Audio input (HFP, headset
microphones) is deferred (D-2.2-10).

| Criterion | Status | Evidence |
|---|---|---|
| A2DP source: L2CAP signalling + media channels, AVDTP discover/get-capabilities/set-configuration/open/start/suspend/close | implemented+tested (simulator) | `make btaudio` every scenario (the sink checks each command against its state); host `btaudio` `avdtp_source_initiator` (incl. a sink endpoint list with used/source/video endpoints, a mislabelled response, START timeout), `avdtp_source_acceptor` (a sink that drives: discover, capabilities, bad SEID, 44.1 kHz refused, open, start, delay report, general reject, fragments, suspend, close); fuzz `btavdtp` |
| SDP records and discovery | implemented+tested | client: the sink's A2DP sink + AVRCP target/controller records (`pair-and-switch`, host `sdp_sink_records`); server: A2DP source, AVRCP controller (cat. 2), AVRCP target (cat. 1), ServiceSearch / ServiceAttribute / ServiceSearchAttribute with continuation (host `sdp_server_records`; the simulated sink queries it in `pair-and-switch`); fuzz `btsdpsrv` |
| Our own SBC encoder | implemented+tested | `user/bt/sbc.c` (no third-party code): host `btaudio` matches 4 configurations (joint/stereo, loudness/SNR, 4-16 blocks, bitpool 2-250) byte for byte against the independent Python reference; 2000 random bit allocations; `wav-bit-exact` below |
| AAC | not implemented (D-2.2-4) | both target devices support SBC |
| CI: SBC frames decode bit-exact to the source | **pass** | `wav-bit-exact`: 1 s WAV (48000 frames) → 214 packets, 1498 SBC frames byte-identical to `sbc_ref.Encoder(source)` and their decoded PCM (independent decoder) equal sample for sample; 64.6 dB SNR to the source. Criterion: docs/testing.md section 14 |
| AVRCP absolute volume, both directions | implemented+tested | `volume-both-ways`: device knob 32/127 → system 25 %; `play -m 70` → SetAbsoluteVolume 89/127; second knob turn (re-registration) → 79 %; host `avrcp_absolute_volume` (one outstanding, coalescing, labels) |
| The device's volume keys change the system volume | **pass in the simulator** | `volume-both-ways`: knob (notifications) and volume-down button (PASS THROUGH) both change the system volume, and the device is told the new value |
| Media keys (play, pause, next, prev) | implemented+tested | `media-keys`: next skips to the next file, previous restarts it, pause holds the player, play resumes; host `avrcp_buttons_and_misc` (press/release, unknown op, unit info, capabilities, bad lengths, wrong PID) |
| Routing through the mixer: switch on connect, fall back on disconnect | implemented+tested | `pair-and-switch` (speakers → headset by itself), `fallback-on-drop` (headset → HDA speakers mid-playback; QEMU's capture has the audio), `reconnect-after-drop` (back to the headset), `user-disconnect` |
| Device shown in Settings | implemented+tested | `settings-shows-output`: Settings > Bluetooth lists it as headphones, connected, sound output; "Sound output: … (Bluetooth) - volume N %", Quieter/Louder; screenshot `settings-bluetooth-audio.png` (Quieter/Louder not driven by a test) |
| btd stays the controller's owner; defined IPC; latency documented | implemented+tested | mixer → btd on `system.audio` as an output sink (D-2.2-2, `user/bin/audioproto.h`); latency table in docs/bluetooth.md |
| Reconnect after a link drop | **pass in the simulator** | `reconnect-after-drop`: supervision timeout, btd pages every 5 s, reconnected 1.1 s after the speaker returned |
| 30-minute playback, no gap > 100 ms | **FAIL on the loaded test host** (ran three times, 30.4-31.0 min each) | `make btaudio-long`, details below the table: one continuous stream, every frame CRC-valid, but 90 inter-packet gaps > 100 ms (largest 287 ms) in the best run |
| Unit tests (SBC, AVDTP, AVRCP state machines) | pass | host `btaudio` (34,552 checks, ASan + UBSan) |
| Fuzzer for the AVDTP/AVRCP parsers | implemented; 10 min each, 0 crashes | `btavdtp` 1.56M runs, `btavrcp` 2.27M, `btsdpsrv` 9.73M (libFuzzer, ASan+UBSan); corpora merged (866, 476, 185 inputs) and committed; `make fuzz` replays 19/19 targets ok |
| Audio input (HFP, microphones) | deferred (D-2.2-10) | |


### 2.2: 30-minute playback

`play -t 1800 long.wav` to the simulated sink at -smp 1, timestamps taken
by the simulator (host clock) as each media packet arrived. The test host
was running 12 QEMU processes on 16 logical CPUs at 99 % load.

| Run | Streamed | Result |
|---|---|---|
| 1 (my fuzzers and host tests running too) | 31.0 min, 96,881 packets, 678,167 SBC frames, one stream, all CRCs valid | **FAIL**: 1,313 gaps > 100 ms, largest 782 ms; btd behind real time by > 500 ms 88 times (max 1,480 ms); 104 underruns |
| 2 (only this run of mine) | 30.8 min, 96,617 packets, 676,319 frames, one stream, all CRCs valid | **FAIL**: 90 gaps > 100 ms, largest 287 ms (45 of them in minutes 0-5, 37 in minutes 10-15, at most 3 in each other 5-minute window); late 76 (max 1,026 ms); 1 underrun. A sink with a 200 ms jitter buffer would have run dry 194 times (4.5 s in total) |
| 3 (after the suite matrix; 10 QEMUs, 77 % load at the start) | 30.4 min, 96,628 packets, 676,396 frames, one stream, all CRCs valid | **FAIL**: 125 gaps > 100 ms, largest 308 ms: none in minutes 0-5 or 10-20, 4 in minutes 5-10, 12 in minutes 20-25 and 109 in minutes 25-30; late 38 (max 809 ms); 11 underruns; a sink with a 200 ms buffer would have run dry 96 times (3.2 s) |

The first runs of `make btaudio` found that CLOCK_MONOTONIC (PIT ticks)
runs 3-4 times slow under this load, and the stream was paced by it; the
stream now uses the HPET (D-2.2-11), which fixed the short scenarios
(4.05 s of audio delivered in 4.03 s). What is left are stalls of the whole
guest: btd falls behind real time and catches up. The gaps cluster in
periods of heavy host load rather than spreading evenly, so this
points at the host rather than at the stream logic. That is not proven,
though: this criterion has not passed, and it needs to be re-run on a
quiet host before it can be claimed.

### 2.2 acceptance tests

| Acceptance test | Result |
|---|---|
| A WAV file plays on the Soundcore Motion+ and on the Pros3 | **NOT RUN (no hardware)**; procedure in docs/bluetooth.md; the host's Bluetooth adapter was never touched |
| A 30-minute playback has no gaps longer than 100 ms | **FAIL in the simulator on the loaded host** (above); not run on hardware |
| Volume keys on the device change the system volume | **pass in the simulator** (`volume-both-ways`) |
| CI: the simulated sink receives SBC frames that decode bit-exact to the source | **pass** (`wav-bit-exact`, criterion in docs/testing.md section 14) |


### 2.2 suite matrix

`roadmap-2.2` at commit 5a7b1f6 (release, test and panic builds), two
`run_suites.py` invocations side by side on the shared host (separate
`AURORA_TEST_RESULTS`), 2026-11-08:

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| `make btaudio` (2.2) | 9/9 | 9/9 |
| `make bt` (2.1) | 14/14 | 14/14 |
| `make smoke` | 5/5 | 5/5 |
| `make integration` | 23/23 | 21/23, then 23/23 on re-run (see below) |
| `make desktop` | 10/10 | 10/10 |
| `make hardening` | 9/9 | 9/9 |
| `make hardware` (incl. `hda-wav-playback` through the changed mixer) | 12/12 | 12/12 |
| `make iommu` (plays `test.wav`) | 7/7 | 7/7 |
| `make test` (host) | 25/25 suites (new: `btaudio` 34,552 checks) | n/a |
| `make fuzz` (corpus replay) | 19/19 targets ok (3 new) | n/a |
| `make btaudio-long` (30 min) | **FAIL** (see "2.2: 30-minute playback") | not run |

The -smp 4 integration failures were `reboot-resets-ramfs` and
`acpi-poweroff`, both from one boot's lock validator report: `vmm held for
308 ms` / `heap held for 324 ms` while the kernel started the first
program (now the mixer, which 2.2 starts at every boot). This is the same
signature as the 0.9 "open observation" below (vmm/heap held for 224-300
ms right after boot on an overloaded host). The re-run passed 23/23. Not
re-run for 2.2: posix, storage, network, smp, aio, tls, crashcheck,
stress, soak, syscall-fuzz (2.2 changes none of their code paths apart
from the mixer starting at boot, which every suite above exercises).

## 2.3: Signed system updates (branch `roadmap-2.3`)

An installed system checks a signed release feed over HTTPS, downloads and
verifies an update against the release key built into the system, installs
it with the 1.0e upgrade path, and rolls back by itself if the new system
fails to reach the desktop twice (design: [docs/updates.md](docs/updates.md);
decisions D-2.3-1..10; branch `roadmap-2.3` from `integration-1.6-1.8` at
750bfce). No new system calls (380-399 stay free); the kernel gained
`/dev/bootstate`. Results are the `test` build in QEMU 11.1.0 (TCG, OVMF,
NVMe, user networking) on a shared Windows host, 2026-11-30. **No update
has run on real hardware** (no hardware), and **no real feed server
exists** (the release build's feed URL is a placeholder).

| Criterion | Status | Evidence |
|---|---|---|
| Feed format with version, image URLs, hashes, signature, anti-rollback field | implemented+tested | `user/update/feed.c`; host `update` (strict parser, 22 malformed variants); fuzz `feed` |
| Verified with the 1.0d release public key built into the system | implemented+tested | SSHSIG/Ed25519 verifier (`user/update/ed25519.c`): RFC 8032 vectors, a signature made by `ssh-keygen -Y sign`, every flipped signature bit rejected, S+L rejected; `release-trust`: the release initramfs holds the release key only |
| Expired / replayed feeds rejected (freshness rule: monotonic serial, <= 31-day validity, issued at most 1 day ahead; D-2.3-2) | implemented+tested | `tampered` (replayed serial 5, expired feed); host `feed_policy` |
| Downgrade refused (release number and floor; D-2.3-3) | implemented+tested | `tampered` (genuine feed offering release 900 on 901); `rollback` (the rolled-back release refused again) |
| `update check|download|install|status` | implemented+tested | every scenario of `make update` drives them in the Terminal |
| Settings / notification entry | implemented+tested (status line and notice; no "Check for updates" button) | Settings > About "Software update" row; after a rollback Settings opens at session start with the notice (`SETTINGS_UPDATE_NOTICE`, screenshot `update-rollback-notice-smp4.png`) |
| Download over TLS, hash and signature checked, install through 1.0e, /home never written | implemented+tested | `update-a-to-b`: 17.3 MB over TLS in about 5 s, gen 2 installed, the user files' hash identical before and after; the updater opens only the ESP's disk range and `/dev/bootstate` |
| Downloads resume or restart safely | implemented+tested | `tampered`: download cut by the server, install refused, resumed with `Range:` (the request is checked on the server); `interrupted`: power cut mid-download, restarted after the boot |
| Power loss at any moment leaves a bootable entry | implemented+tested | `interrupted`: cuts after the kernel step, after the commit, and 200 ms after the clean step: each disk boots (A or the confirmed B), re-run finishes; the 1.0e host test still cuts after every sector write (230 points); `espb_set_default` is one sector (host test) |
| Boot counter / "boot ok" mark | implemented+tested | record in LBA 40/41 of the boot disk (D-2.3-5); host `bootstate_*` (torn copy, foreign data never overwritten); `update-a-to-b` (trial counted, `ok` from the display server, floor raised) |
| Automatic rollback after two failed boots, without user action, reported after boot | implemented+tested | `rollback`: one QEMU run, no input: C panicked twice (each followed by a restart after 3 s), the third start switched `default_entry` and reset, B booted and showed the notice; `update status` shows the rollback |
| Limine config switchable | implemented+tested | `espb_set_default` (one in-place byte); `espb_upgrade` keeps the default entry as fallback after a rollback (host `rollback_default_then_upgrade`) |
| Host-side test feed server with a test CA the test image trusts | implemented+tested | `tools/update_test.py` FeedServer (Python ssl, TLS 1.2, `updates.aurora.test` certificate from `tests/update/test-ca.pem`), reached as 10.0.2.2 |
| Test keys only in tests; release build trusts only the real key | implemented+tested | `tools/update_keys.py` (keys derived from public seeds, D-2.3-4); `release-trust`; the tests refuse paths under `~/.aurora` |
| Real feed signing documented | documented, not run | `python tools/release.py feed` and the `ssh-keygen` commands in docs/updates.md |
| Watchdog restart when the desktop never comes up (no panic) | implemented, **not tested** | `bootwatch` task, 900 s (`aurora.trial_timeout=`) |

### 2.3 acceptance tests (`make update`)

| Acceptance test | -smp 1 | -smp 4 |
|---|---|---|
| Update from one candidate (A, 900) to the next (B, 901); user files in /home hashed before and after | pass | pass |
| Tampered update rejected: changed image byte, changed feed, wrong key, downgrade, replay (and expired), truncated download | pass | pass |
| Kernel that panics at boot (C, 902) rolled back without user action after two failed boots; previous system boots and reports it | pass | pass |
| Power off during download and during install, then recover | pass | pass |
| Release image trusts only the release key | pass | pass |

Host: `make test` 41/41 suites (new `update`: 171 checks; `espboot` gains
`rollback_default_then_upgrade`). Fuzz target `feed` (feed parser, SSHSIG
verifier, base64/public-key parser, boot-state record and commands):
libFuzzer with ASan+UBSan, 10 min 20 s in total (408,760 + 7,248 runs at
about 680 per second), no crash; corpus merged to 378 inputs and committed.

### 2.3 suite matrix

`roadmap-2.3` (code at 93e3b38; the later commits are documentation), test,
release and panic builds, `run_suites.py` at -smp 1 and -smp 4 side by side
on the shared host (separate `AURORA_TEST_RESULTS`), 2026-11-30:

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| `make update` (2.3) | 5/5 | 5/5 |
| `upgrade_test.py` (1.0e) | 3/3 (10/10 power cuts) | 3/3 (10/10 power cuts) |
| `release_test.py` | 8/8 (signed with a throwaway key, see below) | 8/8 (same) |
| `make integration` | 23/23 | 23/23 |
| `make smoke` | 5/5 | 5/5 |
| `make hardening` | 9/9 | 9/9 |
| `make tls` | 5/5 | 5/5 |
| `make network` | 10/10 (none skipped) | 10/10 |
| `make storage` | 5/5 | 5/5 |
| `make users` | 4/4 | 4/4 |
| `make test` (host) | 41/41 suites | n/a |
| `make check` (release) | 29/29 | n/a |
| `make fuzz` (corpus replay) | 18/18 targets ok (new: `feed`) | n/a |

No failure and no lock-validator report in these runs (the -smp 4
long-hold reports seen elsewhere did not appear). `release_test.py` needs
`SHA256SUMS.sig` from the release key, which no test may use: the run built
`release --no-sign`, signed `SHA256SUMS` with a throwaway key generated
under `build/release-throwaway/` and pointed the test's `allowed_signers`
at it, so the signature checks show the mechanism, not the real key. Not
re-run: `make desktop`, `posix`, `smp`, `hardware`, `iommu`, `aio`, `bt`,
`osk`, `media`, crashcheck (no code they test changed except the display
server's start-up and Settings' About page: `integration` covers both).
Not run: real hardware.

## 2.1: Bluetooth adapter and input devices

A user-space Bluetooth stack for keyboards and mice (design:
[docs/bluetooth.md](docs/bluetooth.md); decisions D-2.1-1..10; branch
`roadmap-2.1` from `roadmap-2.0d`). The kernel gained a generic USB "raw
interface" node (`/dev/usbraw<N>`) and an input-injection node
(`/dev/inputinject`); everything Bluetooth runs in `btd` and the portable
library `user/bt/`. No new system calls. Results are the `test` build in
QEMU 11.1.0 (TCG) on a shared Windows host, 2026-11-08, against the
**simulated** adapter `tools/btsim.py` (usbredir). **Nothing has run on
radio hardware.**

| Sub-milestone / criterion | Status | Evidence |
|---|---|---|
| 2.1a HCI-over-USB transport (class E0/01/01: commands on control, events on interrupt IN, ACL on bulk) | implemented+tested (simulator) | `usb_raw.c` + `hci.c`; `make bt` all scenarios; host `bthost` (reassembly, credits, resync); fuzz `bthci` |
| 2.1a MediaTek MT7921 firmware (RZ608 0e8d:0608), pinned linux-firmware commit + SHA-256, licence in DEPENDENCIES.md | implemented+tested (simulator) | `make bt` `mt7921-firmware`: 533,376 bytes in 2 of the file's 4 sections (the others are empty), every byte checked against the file by the simulator, WMT function on, HCI up (manufacturer 70); host `bthost` `mediatek_firmware_download` (blocks, flags, malformed header, missing file) |
| 2.1a firmware-free adapter (CSR8510 class) | implemented+tested (simulator) | every session scenario of `make bt` runs on the CSR8510 personality (Bluetooth 4.0, 27-byte LE buffers: every ATT/SMP PDU fragmented) |
| 2.1a reset, version/features, hung-adapter recovery by USB port reset | implemented+tested (simulator) | `adapter-hang-recovery`: 4 s command timeout, `AURORA_USBRAW_RESET`, bus reset seen by the simulator, re-bind, re-init, devices back |
| 2.1b command flow control, LE scanning and connection | implemented+tested | simulator records no credit/buffer violation in any scenario; host `bthost` `command_queue_respects_credits`, `advertising_reports` |
| 2.1b L2CAP fixed channels + LE credit-based channels | implemented+tested | `l2cap-credit-channel` (300-byte SDUs over MPS 64, credits both ways); host `le_credit_based_channel` (segmentation, credit stall/resume, overflow closes), `le_param_update_validation`; fuzz `btl2cap` |
| 2.1b ATT/GATT client: discovery, reads (incl. Read Blob), writes, notifications | implemented+tested | `le-pair-and-type`, `menubar-battery`; host `btpair` (HOGP against a C GATT server); fuzz `btatt` |
| 2.1c SMP LE Secure Connections: P-256 ECDH + AES-CMAC (BearSSL), CSPRNG keys | implemented+tested | host `btcrypto`: P-256 sample data sets 1 and 2, f4, f5, f6, g2, ah, c1, s1 (Core spec), RFC 4493, FIPS-197, invalid points/scalars; independent Python implementation (`sim-crypto`) agrees over the air |
| 2.1c passkey entry and Just Works | implemented+tested | `le-pair-and-type` (SC passkey, 20 rounds), `mouse-legacy-pair` (Just Works); host `btpair` `sc_passkey_pairing_and_hogp`, `sc_just_works` |
| 2.1c bonds stored with restrictive permissions; removable | implemented+tested (system store) | `bond-permissions` (file root 0600, dir root 0700, uid 1000 cannot read or create); `wrong-passkey` (`bt forget`: line removed, keys overwritten); per-user stores: interface only, waits for 1.3 (D-2.1-5) |
| 2.1c legacy pairing only if needed (decision) | implemented+tested, D-2.1-6 | `mouse-legacy-pair`; host `legacy_just_works_with_key_distribution` (LTK/EDIV/Rand + IRK, reconnect with them) |
| 2.1d HID over GATT through the 0.8e report parser to the display server | implemented+tested | `le-pair-and-type` (no PS/2, no USB keyboard: Terminal typing), mouse cursor + wheel; `hid_parse.c` takes report IDs up to 255 (D-2.1-10); host `hid_keyboard_reports`, `hid_mouse_reports`; fuzz `bthid` |
| 2.1d automatic reconnection | implemented+tested | `disconnect-reconnect`, `reboot-reconnect` (3 bonds from the data disk, all devices back), `kill-btd-recover` |
| 2.1d keyboard battery in the menu bar | implemented+tested | `menubar-battery` (87 % at connect, 42 % after a notification; screenshot) |
| 2.1e classic: L2CAP connection-oriented channels, SDP, SSP, HID control + interrupt | implemented+tested (simulator; SSP is the controller's) | `settings-pair-classic` (SDP with continuation states, passkey entry), `classic-reconnect` (device-initiated); host `classic_l2cap_signalling`, `sdp_hid_record`; fuzz `btsdp` |
| 2.1f Settings > Bluetooth (on/off, nearby devices, pair with passkey display, forget) | implemented+tested (on/off and Forget buttons: not driven by a test; `bt forget` is) | `settings-pair-classic` (Scan, list, Pair, passkey shown in Settings, driven with the Bluetooth keyboard); screenshot `settings-bluetooth.png` |
| 2.1f `bt` command | implemented+tested | `bt pair NAME`, `bt l2test`, `bt checkperm`, `bt forget`, `bt scan`, `bt status` used by the scenarios |
| 2.1f menu-bar status item | implemented+tested | `menubar-battery` |
| Restart safety (service killed mid-session, supervisor restarts it) | implemented+tested | `kill-btd-recover`: SIGKILL; no kernel failure; the kernel released the held Enter key (found by this test, D-2.1-2); init restarted btd; all three devices reconnected |
| Fuzz targets HCI, L2CAP, ATT, SMP, SDP, HID descriptors | implemented; 3 min each, 0 crashes | `bthci` 1.36M runs, `btl2cap` 1.35M, `btatt` 1.77M, `btsmp` 0.64M, `btsdp` 2.14M, `bthid` 2.13M (libFuzzer, ASan+UBSan); corpora merged and committed; the nightly runs are not set up (no CI runner) |

### 2.1 acceptance tests

| Acceptance test | Result |
|---|---|
| MX Keys Mini and M720 pair from Settings (reference machine) | **not run (no hardware access)**; procedure in docs/bluetooth.md |
| Both reconnect on their own after a reboot (reference machine) | **not run (no hardware access)** |
| Both work at the login screen | **not run** (no hardware; the 1.3 login screen is not in this base: the input path is the one the display server already uses) |
| A Bluetooth keyboard types in the Terminal with no USB or PS/2 keyboard | **pass in the simulator** (`le-pair-and-type`, i8042=off); not on hardware |
| CI: the simulated keyboard pairs, types a test string, disconnects and reconnects | **pass** (`le-pair-and-type`, `disconnect-reconnect`, also after `reboot-reconnect`) |
| Killing the host-stack service drops the connections without a kernel failure; devices come back after the supervisor restarts it | **pass** (`kill-btd-recover`) |
| A device with a wrong passkey fails to pair, and the failure is logged | **pass** (`wrong-passkey`; also host `wrong_passkey_is_refused`) |
| Bond keys are unreadable by other users | **pass** (`bond-permissions`) |
| HCI, L2CAP, ATT, SMP and SDP fuzz targets run nightly with no new crashes | targets exist and ran 3 minutes each with no crash; **nightly scheduling not set up** |

### 2.1 suite matrix

`roadmap-2.1` at commit 5f301eb (release, test and panic builds), two
`run_suites.py` invocations side by side on the shared host
(`AURORA_TCG_TB_MB=256`, separate `AURORA_TEST_RESULTS`), 2026-11-08:

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| `make bt` (2.1) | 14/14 | 14/14 |
| `make aio` | 9/9 | 9/9 |
| `make smoke` | 5/5 | 5/5 |
| `make integration` | 23/23 | 23/23 |
| `make posix` | 10/10 | 10/10 |
| `make storage` | 5/5 | 5/5 |
| `make network` | 10/10 | 10/10 |
| `make desktop` | 10/10 (with the regenerated Settings golden) | 10/10 |
| `make smp` | 8/8 | 8/8 |
| `make hardening` | 9/9 | 9/9 |
| `make hardware` | 12/12 (incl. USB HID without PS/2 and USB mass storage: the xHCI changes) | 12/12 |
| `make iommu` | 7/7 | 7/7 |
| `make tls` | 5/5 | 5/5 |
| crashcheck virtio / nvme | 1000/1000 cuts each | 1000/1000 cuts each |
| `make test` (host) | 24/24 suites (new: `btcrypto` 41, `bthost` 149, `btpair` 40 checks) | n/a |
| `make check` | 29/29 | n/a |
| `make fuzz` (corpus replay) | 16/16 targets ok (6 new Bluetooth targets) | n/a |

No intermittent failure in these runs. Not re-run: the 30-minute `make
stress`, `make soak`, `make syscall-fuzz`, the IOMMU-on lane for the other
suites. Development runs of `make bt` before the matrix found and fixed:
the SDP channel close being taken for a refused pairing, classic bonds
written with an address type the parser refused (lost after a reboot), a
key left auto-repeating when btd was killed mid-keystroke (now released by
the kernel), and known devices not reported to a new discovery.

## 2.0d: Asynchronous I/O interface (submission/completion rings)

A SQ/CQ ring pair shared between a process and the kernel, system calls
320-322 (`SYS_AIO_SETUP`, `SYS_AIO_ENTER`, `SYS_AIO_STATS`; 323-329
reserved), a ring library (`<aurora_aio.h>`), and the operations nop,
read/write (at an offset or the descriptor offset), fsync, poll, send/recv,
accept, connect, timeout and cancel. Design and ABI:
[docs/async-io.md](docs/async-io.md); decisions D-2.0d-1..12. Results are
the `test` build (heap debugging and UBSan on) in QEMU 11.1.0 TCG on a
shared Windows host, 2026-11-08. **All from QEMU; none from real hardware.**

| Criterion | Status | Evidence |
|---|---|---|
| Shared SQ/CQ mapped into the process; setup, enter (submit N, wait for M, timeout) | implemented+tested | `make aio` `aio-basic` (50 checks); host `aio` |
| Ops: read, write, pread/pwrite offsets, fsync, poll, send/recv, accept, connect, timeout, nop, cancel | implemented+tested (connect: host-tested path only, see note) | `aio-basic` (every op except CONNECT on a live TCP peer), `aio-cancel`; CONNECT runs `sysio_connect` = the `SYS_CONNECT` code, reached in `aio-garbage`/fuzzer with errors only |
| Correct SMP memory ordering | implemented+tested | acquire/release on all indexes; host `two_thread_protocol` (200,000 ops, payload checked both sides); `aio` 9/9 at -smp 4 incl. `aio-threads` |
| Bounded rings, overflow handling, per-entry user_data | implemented+tested | in-flight ≤ cq_entries, ordered backlog, EBUSY; `aio-overflow`; host `overflow_backlog_keeps_order`, `randomized_admission_bound` (no CQE lost/duplicated) |
| Indexes never trusted, every user access via uaccess | implemented+tested | host `corrupt_sq_tail_rejected`, `corrupt_cq_head_never_overwrites`, `sqe_snapshot_is_taken_once`; `aio-basic` (tail 1000 ahead: EINVAL, ring still usable); `aio-garbage`; kernel uses its own mapping of the ring pages, SQE buffers only via copy_to/from_user; `make check` STAC/CLAC 7 instructions all in uaccess helpers |
| Proper error codes | implemented+tested | `aio-basic`: EBADF, EINVAL (ring as target, opcode, reserved, flags, min_complete), ESPIPE, EAGAIN (NOWAIT), ENOTSOCK, EFAULT, ETIME, ECANCELED, ENOENT, EMFILE |
| Cleanup on exit/kill/exec, rings not inherited by fork | implemented+tested | `aio-exit-leak` (30 rounds of exit/SIGKILL/exec with 100 parked ops + a thread blocked in enter: rings and parked ops back to 0, heap 61080→61080 B exactly, free pages −3; 150 rounds also −3, i.e. constant, not per-round); `aio-inherit` (fork: no fd, mapping faults; posix_spawn; exec; sendmsg EINVAL) |
| Signals | implemented+tested | `aio-signal`: EINTR with the op still parked; SA_RESTART resumes the wait |
| Same checks as plain syscalls (sandbox-agnostic fd table) | implemented | one implementation per descriptor op (`core/sysio.h`), used by syscalls and ring (D-2.0d-7) |
| Multi-thread stress, cancel, exit with in-flight I/O | implemented+tested | `aio-threads` (4 private rings + shared ring with a reaper), `aio-cancel`, `aio-exit-leak` |
| Syscall-fuzz extension (garbage SQEs) | implemented+tested | `make syscall-fuzz` 900 s at -smp 4: 10,349,433 iterations, 1,016,277 ring rounds, coverage 1526 PCs, 0 findings, no panic/LOCKDEP/UBSan |
| libc wrapper, docs | done | `aring_*` in `<aurora_aio.h>`; docs/async-io.md |

**CONNECT note:** the ring's CONNECT calls the same `sysio_connect` as
`SYS_CONNECT` (bounded, runs inline, D-2.0d-6), but no test connects a ring
to a live TCP server; recorded as a gap.

### Benchmarks (`aiotest bench`, 20,000 64-byte I/Os)

ns per I/O (TCG, test build); "sc/op" = system calls per I/O, "csw/op" =
context switches (whole system) per I/O.

| Workload | -smp 1 plain | -smp 1 ring x32 | -smp 1 ring x1/x2 | -smp 4 plain | -smp 4 ring x32 | -smp 4 ring x1/x2 |
|---|---|---|---|---|---|---|
| file (write/read, 1 sc/op vs 0.031) | 4200 | 3200 (1.3x) | 7800 (x1) | 7200 | 5200 (1.4x) | 10000 (x1) |
| local socket (send/recv) | 89600 (2.35 csw/op) | 14800 (0.088 csw/op, 6.1x) | 75800 (x2) | 123000 (3.86 csw/op) | 15800 (0.124 csw/op, 7.8x) | 86850 (x2) |

(Final matrix runs. Earlier runs on the same build: -smp 1 file 5000→3400,
socket 85800→13400; -smp 4 under a concurrent fuzzer file 3200→3200, socket
128200→16000.) The ring cuts system calls per I/O from 1.0 to 0.031 in
every case. For files a system call is cheap in TCG and the gain is modest;
a ring entry with a single op costs more than a plain call. For local
sockets each plain `write` wakes the poll wait queue and the scheduler
switches tasks 2.4-3.9 times per I/O; the ring batches those wakeups, which
is where the 6-8x comes from. Found by the benchmark and fixed for both
paths: a 4 KiB heap block per small file I/O (D-2.0d-12; file plain was
63,000 ns/op before).

### 2.0d suite matrix

`roadmap-2.0d`, test build, two `run_suites.py` invocations side by side on
a shared host (`AURORA_TCG_TB_MB=256`):

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| `make aio` (2.0d) | 9/9 | 9/9 |
| `make smoke` | 5/5 | 5/5 |
| `make integration` | 23/23 | 23/23 |
| `make posix` | 10/10 | 10/10 |
| `make storage` | 5/5 | 5/5 |
| `make network` | 10/10 | 10/10 |
| `make desktop` | 10/10 | 10/10 |
| `make smp` | 8/8 | 8/8 |
| `make hardening` | 9/9 | 9/9 |
| `make hardware` | 12/12 | 12/12 |
| `make iommu` | 7/7 | 7/7 |
| `make tls` | 5/5 | 5/5 |
| crashcheck virtio / nvme | 1000/1000 cuts each | 1000/1000 cuts each |
| `make test` (host) | 21/21 suites (incl. `aio` 212,596 checks) | n/a |
| `make check` | 29/29 | n/a |
| `make fuzz` (corpus replay) | 10/10 targets ok | n/a |
| `make syscall-fuzz` | — | 900 s, 0 findings |

No intermittent failures occurred in these runs. Not re-run: the 30-minute
`make stress`, `make soak`, the IOMMU-on lane (`AURORA_TEST_IOMMU=1`) for the
other suites. Fuzzer history in this item: the first 15-minute run lost the
fuzzer process after ~3 s (its own RLIMIT_AS, which random `setrlimit`
calls change), and a 2-minute diagnostic run lost it to a user-space
segfault in the fuzzer at ~11 s, suspected to be its worker ring re-created
inside a hole of its memory sandbox and then unmapped by a sanitized
`munmap`; the fuzzer now makes its rings once up front and never remakes
them, and the kernel rewrites its own header fields on every entry. No
kernel fault was involved in either.

## 2.0a: IOMMU (Intel VT-d DMA remapping)

2.0a puts every device behind an IOMMU and confines its DMA to buffers
explicitly granted to it, through a new per-device DMA mapping API
(`drivers/dma.h`) that every kernel driver was converted to use. With no
DMAR table (real PCs, the default QEMU `pc` machine) behaviour is unchanged.
Full design in [docs/iommu.md](docs/iommu.md); decisions D-2.0a-1..9.

Results below are the `test` build in QEMU 11.1.0 (TCG) on the VT-d model
`-machine q35,kernel-irqchip=split -device
intel-iommu,intremap=on,caching-mode=on`; the no-IOMMU lane is plain `pc`.
**All from QEMU's device model; none from real hardware.**

| Criterion (2.0a acceptance) | Status | Evidence |
|---|---|---|
| A malicious test driver cannot DMA outside its granted buffers; the fault is logged | implemented+tested | `make iommu` `malicious-driver`: the `edu` device, given one grant, is driven to write/read an ungranted physical page, overrun its grant into the guard page, and reuse a grant after unmap — all 4 leave memory unchanged and log a fault from the device's source id (write fault reason 5); the `iommu=off` control reaches the memory with the same programming, so the IOMMU is what blocks it |
| Per-device DMA mapping API (map/unmap, IOVA allocator, IOTLB invalidation, fault reporting) | implemented+tested | `drivers/dma.c`; host `iova` (27), `iopt` (30); `drivers-with-iommu`: per-device domains, grants and IOTLB flushes visible in `/dev/iommu` |
| Converted drivers all work with the IOMMU on | implemented+tested | `drivers-with-iommu`: NVMe + AHCI raw I/O byte-identical; full suite matrix below (storage, net, USB, audio, desktop) at IOMMU on/off × smp 1/4 |
| DMAR ACPI parse, root/context tables, second-level page tables | implemented+tested | host `dmar` (22) + fuzz target `dmar` (8.8M runs clean); `dmar-parse` |
| Queued invalidation (register fallback), fault recording + fault interrupt | implemented+tested | `/dev/iommu` unit stats (`inv_waits`, `fault_irqs`); `iommu=noqi` boots on the register path |
| Interrupt remapping (source-id verified) | implemented+tested | boots with `intremap=on`, `ir=1`; MSI/MSI-X and IOAPIC RTEs remapped (`irtes=` in `/dev/iommu`) |
| No-IOMMU case unchanged; boot option to disable | implemented+tested | `iommu-off-baseline` (no DMAR, physical addressing, NVMe byte-identical); `boot-option-off` (`iommu=off`) |
| IOMMU state across S3 | implemented+tested (integration, D-INT-4) | `vtd_resume()` on the S3 path before the IOAPIC and every device: power `s3-100-cycles-devices` (20 cycles) and `s3-virtio-net` with `AURORA_TEST_IOMMU=1` pass, `@@IOMMU_RESUME units=1 failed=0 ir=1` every cycle; with the call removed the first cycle fails ("a driver failed to resume"). Full IOMMU-on power runs: integration matrix |

### 2.0a suite matrix

Runs on 2026-11-08 on `roadmap-2.0a`, `test` build, QEMU 11.1.0 TCG, on a
Windows host shared with other agents' QEMU runs (and, during this run, at
times completely out of disk — the throughput images were shrunk and the
work dirs cleaned to fit). "IOMMU on" = `-machine q35,kernel-irqchip=split
-device intel-iommu,intremap=on,caching-mode=on` (`AURORA_TEST_IOMMU=1`);
"off" = plain `pc` for the existing suites, plain `q35` inside the IOMMU
suite's own baseline. **All from QEMU; none from real hardware.**

| Suite | off, smp 1 | off, smp 4 | on, smp 1 | on, smp 4 |
|---|---|---|---|---|
| `make iommu` (2.0a) | — | — | **7/7** | **7/7** |
| `make integration` | 23/23 | 23/23 | 23/23 | 23/23 |
| `make network` (virtio-net) | 10/10 (0.9.0) | — | **10/10** | — |
| `make storage` (virtio-blk) | 5/5 (0.9.0) | — | **5/5** | — |
| `make test` (host, incl. `dmar`/`iova`/`iopt`) | 20/20 suites | — | n/a | n/a |
| `make check` (image) | 29/29 | — | n/a | n/a |
| `make smoke` | 5/5 | — | (DMAR-less `pc`; same image) | — |

The `iommu` suite's `drivers-with-iommu` (NVMe + AHCI raw I/O) and
`usb-audio-with-iommu` (xHCI HID + HDA) cover the NVMe/AHCI/USB/audio driver
conversions under the IOMMU; `network` (virtio-net) and `storage`
(virtio-blk) cover the virtio conversions; `integration` covers the desktop
and input across all four cells. The remaining guest suites (`posix`,
`desktop`, `smp`, `hardware`) were green at 0.9.0 and use the same converted
DMA path; they were not re-run in every cell (shared, disk-tight host) —
noted as a gap, not a claim.

**virtio under the IOMMU** (D-2.0a-10): the first run with the IOMMU on
found that QEMU's transitional virtio devices bypass the vIOMMU (no
`VIRTIO_F_ACCESS_PLATFORM` on the legacy 32-bit interface), so handing them
IOVAs broke virtio-rng / blk / net (DHCP failed, rng got no answer). Fixed by
running virtio domains in passthrough mode (physical device addresses, the
granted pages identity-mapped), which works on QEMU and still confines the
device on a real device-transparent IOMMU; the `network` and `storage`
results above are after that fix.

**Throughput cost** (`throughput-cost`, NVMe raw I/O, same q35 machine with
the IOMMU on vs off): ~44 MiB write 35→36 MB/s, read 28→33 MB/s — within the
run-to-run noise of a loaded TCG host (the IOMMU adds a `dma_map`/`dma_unmap`
with an IOTLB invalidation per transfer; under caching mode a map is
invalidated too). These are TCG figures on a contended host, **not**
representative of real-hardware rates or overhead.

Status values: **implemented+tested** (emulator evidence), **implemented+host-tested**
(unit tests only), **implemented, manual**, **incomplete**, **not implemented**.
"Emulator" means the real kernel running in QEMU 11.1.0 (TCG, `pc` machine,
`-cpu qemu64,+nx,+smep,+smap,+umip,+rdrand,+rdseed`, `virtio-rng-pci`);
"host" means portable modules compiled into host unit tests with ASan+UBSan.
The summary table is the final 0.9.0 run on 2026-11-08 (Windows 11 x86-64
host, 16 cores, shared with other agents' QEMU runs) on commit `18a4b38`,
the last code change of the merge (later commits touch documentation only;
host tests, `make check` and the fuzz-corpus replay ran on `dcbd176`, which
differs only in `tools/interaction_test.py`). The `-smp 1` and `-smp 4`
lanes ran side by side (`tools/run_suites.py` with separate
`AURORA_TEST_RESULTS`). It was the sixth full run of the merged tree; the
earlier ones found the bugs listed under "0.9.0" below. The test build has heap redzones,
poison and quarantine plus the kernel UBSan runtime, and every guest wait
fails on `AURORA_PANIC`, `LOCKDEP:` or `UBSAN:`. The 30-minute SMP stress
and the soak were **not** re-run (their rows are the 0.7 results). Since 0.8
all UEFI boots use the pinned OVMF. **All results are from QEMU; none from
real hardware.**
The summary table is from the 0.8 run on 2026-11-07 (Windows 11 x86-64
host, 16 cores) on commit e6dbc52 (the last code change of 0.8; later
commits touch documentation only). Every guest suite was run at `-smp 1`
and at `-smp 4` (`AURORA_TEST_SMP=4`) and fails on any lock-validator
(`LOCKDEP`) report. The 30-minute SMP stress and the soak were **not**
re-run on 0.8 (their rows are the 0.7 results). Since 0.8 all UEFI boots use
the pinned OVMF. **All results are from QEMU; none from real hardware.**
Release 1.4 (power management, branch `roadmap-1.4`) has its own matrix
and final-run table in the "1.4: Power management" section.

## 1.0: freeze, interfaces, conformance, release candidate (branch `roadmap-1.0-freeze`)

From `integration-1.6-1.8` at c3e5bcf. Release candidates `1.0.0-rc1`
(local annotated tag `1.0-rc1` on 3b836f6) and `1.0.0-rc2` (tag `1.0-rc2`
on 86d9994); neither tag is pushed. Decisions D-1.0-20..31; triage `docs/triage-1.0.md`; interfaces `docs/abi/`. All
results are from QEMU 11.1 (TCG) on the shared Windows 11 host (other
agents' QEMU guests ran at the same time); nothing ran on real hardware.

| Item | Status | Evidence |
|---|---|---|
| 1.0a every open issue sorted (must-fix / known issue / post-1.0) | implemented | `docs/triage-1.0.md`: 16 must-fix (14 fixed; decided: T-3 = D-INT-3 as known issue, D-1.0-26, and T-16 CLOCK_MONOTONIC, D-1.0-30), 27 known issues (`KNOWN-ISSUES.md`), 29 post-1.0 |
| 1.0a idle-desktop free-memory decline (1.6 report) | fixed earlier, verified | not present: soak idle checks after the Terminal's scrollback is full: 600 guest-s 114,838 -> 114,838 (+0) on the freeze tree (before heap trimming), 120 guest-s 114,940 -> 114,940 (+0) with it; posix `memory-baseline` 60 s idle 115,101 -> 115,101 |
| 1.0a free memory back at the baseline after the workload (the soak's rule) | **fixed** (kernel heap trims its free top, D-1.0-25) | before: kernel heap used bytes constant (155,999 B) over 19 cycles while its mapped size grew 7,040 -> 8,440 KiB and free pages fell by 393; after: mapped size moves both ways (4,040-5,704 KiB over 14 cycles), free pages within -195..+249 of the first cycle, used bytes constant; host `memory` test `heap_trim_returns_free_top` |
| 1.0a "leak" of ~120 pages per soak cycle | not a leak (D-1.0-24) | each piece measured alone, 3 runs each, kernel heap used bytes +0: fsstress, tcpecho, Files/Notes/Settings open+close, forktest 100, posixtest, pipeline, ls; new fsstress directories cost 9,072 B each (the files' VFS nodes) |
| 1.0b every stable interface documented and versioned | implemented | `docs/abi/` (README, syscall-abi, devices, display-protocol, audio-protocol, on-disk, changes-1.0); ABI 1.0 in `sysinfo.abi_version` and auxv 64; `PROTO_VERSION` 0x100 in every display message; version byte in every audio message |
| 1.0b reserved fields, version checks in receivers | implemented+tested | spare words on 33 structures, 2 explicit pad fields; input spare words, unknown flags, version-0 display messages and unversioned audio messages refused (`abitest`) |
| 1.0b machine-checkable ABI description | implemented+tested | `tests/abi/abi-1.0.h` (1,021 checks), `proto-1.0.h` (270) as static asserts in kernel, libc, display code and host `abi` (83 structures, 550 members, 575 constants); a changed `aurora_stat` fails to compile (checked by hand) |
| 1.0c conformance suite exercising every documented call and message | implemented+tested | `make conformance`: abi-table, abi-current (357/357 checks, 120/120 calls), pinned-1.0 |
| 1.0c pinned 1.0 binaries, hash-verified, run by CI against later builds | implemented+tested | `tests/pinned-1.0/` (6 binaries, SHA256SUMS below), in every test image under `/system/bin/pinned-1.0/`; pinned abitest 357/357 |
| 1.0h tag 1.0-rc1, release artifacts, signed checksums, notes, known issues | implemented+tested | `make release` + `make release-test` 8/8 (below) |
| 1.0h 72-hour soak at -smp 4 | **not met**: 7.23 h on rc2 passed (below); the 72 h run is for the final tree | `tools/soak_test.py` |
| USB install on the reference machine; 7 days of daily use | **not run (no hardware)** | |
| T-15 lock-validator long holds ("vmm held 308 ms / heap held 324 ms") | **fixed in rc2** (865f55b, D-1.0-31) | traced heap growths in that window: 528 KiB in 1.4-1.7 ms, 436 KiB in 1.1-1.3 ms (3 boots at -smp 4 with HDA); holds of 200 ms-2 s are logged and counted, over 2 s are `LOCKDEP:` |
| T-16 CLOCK_MONOTONIC runs slow under loaded TCG | decided (D-1.0-30): known issue K-4 in 1.0 | - |
| T-17 syscall fuzzer "stops at a fixed guest time per seed" (2.0b agent) | **fixed after rc2** (e6a3695, D-1.0-32): not a kernel hang; `sysfuzz` died unseen (at -smp 1 on every boot: 64-VMA limit, ENOMEM, segfault at 0xfff) and `--seconds` is host time | `syscall_fuzz.py` 1,500 host-s each on the fix: -smp 1 385 guest-s, 17,166,602 calls, 1,463 PCs, 0 findings; -smp 4 386 guest-s, 15,720,736 calls, 1,419 PCs, 0 findings (before: -smp 1 died within 1 guest-s; -smp 4 ran to t=495 with no stop). Self-test: a guest paused through QMP is reported as a stall, exit 1, 4 CPUs' registers saved |
| T-14 S3 AP park race at -smp 4 (reported by the matrix and by another agent on d1b4b0b) | **fixed after rc1** (da8372c, D-1.0-29) | power at -smp 4 on the fix: 3 runs, 7/7 each; `s3-100-cycles-devices` 300/300 cycles with `aps=3 parked=3` (rc1: 99/100, cycle 77 `parked=2`) |

`1.0-rc2` (86d9994) adds to rc1: da8372c (S3 AP park), 901cbf3 (`bench
settle` and the throughput timeout), 865f55b (long-hold threshold, T-15/T-16)
and documentation. After the rc2 tag: 4df8947 (`power_test.py` only: the
`s3-desktop-entry-points` check waits for the systemctl line printed after the
cycle started; the image is unchanged).

### Pinned binaries (tests/pinned-1.0/SHA256SUMS)

| File | Size | SHA-256 |
|---|---|---|
| abitest | 155,864 | 8c83305428e31edc0d5afb2d21998455a795760b6bb12f4710fbe476d992158c |
| posixtest | 118,920 | 46c2a8d44ae3e3e98ad25c4527fbadf52de36b2745b9e95190746c84e79ded89 |
| sigtest | 94,296 | c5dfcbed5b2fd58c20f0f0c100469e41006a12caf4d5de8954393b80430012f9 |
| proctest | 98,520 | d17181d86f2066cc56468eb937a0a9ec46f568f6a7d4c866912bcdefca31676a |
| tlsalign | 94,472 | 2142807a0ea15751f2cefa376736cdd8e760e4c345e6d75757643d2d54f73154 |
| hello | 90,200 | bf15714d7a2110223ff76dcb074ddeed88b82d8f559ef7fa09d2ea20a4e68ab0 |

### Release artifacts (build/release-artifacts/aurora-1.0.0-rc2, commit 86d9994)

| File | SHA-256 |
|---|---|
| RELEASE-NOTES.md | 56eef91b069bfefb446d84865cae3952082eedc014007e97b4ae4fdabca4bb14 |
| aurora-1.0.0-rc2-kernel.elf | 50881dc4831e696c8bc572c3f4183635154c4ee14687cffaae05ad47d5c9cd8f |
| aurora-1.0.0-rc2-qemu.img | c089eb9e915aa274effec43532fde678de43f88a981f45133c3c8024e1c5b757 |
| aurora-1.0.0-rc2-src.tar.gz | b3863823bdf494ed842a6d1a60a8d4bf3e205305db0feac4bae45e962ea828ad |
| aurora-1.0.0-rc2-usb.img | 3d2ea870edc9ca54fad8becaedc7a18d84b8159687ef601be0156539b3bf93bb |

Signature good (same key as below); `release_test.py` 8/8.

### Release artifacts (rc1, commit 3b836f6; removed from build/, hashes kept)

| File | SHA-256 |
|---|---|
| RELEASE-NOTES.md | 6ae66b39842a16e132e9e91c20dd306982790b34e2b3fd7ffe753545dec6b096 |
| aurora-1.0.0-rc1-kernel.elf | 2004a8e0b0d77bae8a76c9d8eccadebba1fb6c2f3575867195ba1f9abb385d18 |
| aurora-1.0.0-rc1-qemu.img | af57409d24843bfac1427ce96277a3ceea819515360474c944e85c4e0ad49ab8 |
| aurora-1.0.0-rc1-src.tar.gz | 8fb1b55c5d80a5fdec9ceef9b97493afa0b4f070e603188c822f1054bf024eb7 |
| aurora-1.0.0-rc1-usb.img | cd20ed21d72acf16cb5d9e3507fc35bd96456eae589836a79541b704eeb87e34 |

`SHA256SUMS.sig`: good `aurora-release` signature (ED25519
SHA256:sWEz5xDk1HJHbPmXSUzxOcZ1Fmq+cathZCOjkdu8D1g, the key outside the
tree). `release_test.py` 8/8: checksums and signature, tampered sums
rejected, no private key in 2,836 tracked files, notes, source tarball,
QEMU image to the desktop under UEFI (11.8 s) and SeaBIOS (6.4 s), USB
image under UEFI (8.9 s).

### Soak

**1.0-rc2 (86d9994): PASS, 7.23 h** (26,044 s; started 02:27:25 EST,
ended 09:41:33 EST on 2026-11-30) at -smp 4, 512 MiB, `make soak-long`
with 7 h + 180 s final quiet. 160 cycles (10 warm-up): 320 fsstress,
160 TCP echo, 160 forktest 100, 160 posixtest, 160 pipelines, 480 window
open/close, 4,800 mouse moves. Free pages: baseline 114,031, final 114,026
(-5, all kernel-heap pages: mapped +5 pages, used bytes 157,231 ->
157,231), lowest after warm-up 113,840; user memory flat at 17,764 KiB
from cycle 9 to the end; no panic, no lock-validator or UBSan report. Idle check
before the cycles: 600 guest-s on the idle desktop, 114,871 -> 114,989
free pages (+118). The other suites ran alongside it (matrix below).

1.0-rc1 (3b836f6): stopped by a host pause at cycle ~331 (about 5.8 h)
with no failure and free pages within 4 of the baseline; it never wrote a
final result, so it counts as not run.

### Suite matrix (commit 86d9994 = 1.0-rc2)

`make test` 35/35; `make check` 29 ok, 0 FAIL. Guest suites one at a time
next to the rc2 soak, each at -smp 1 then -smp 4.

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| smoke | 4/5: `boot-uefi-128M` (D-INT-3, known issue) | 4/5: same |
| conformance | 3/3 | 3/3 |
| interaction | 23/23 | 23/23 |
| desktop | 10/10 | 10/10 |
| storage | 5/5 | 5/5 |
| network | 10/10 | 10/10 |
| posix | 11/11 | 11/11 |
| smp | 8/8 | 8/8 |
| hardware | 12/12 | 12/12 |
| hardening | 9/9 | 9/9 |
| tls | 5/5 | 5/5 |
| crashcheck virtio-blk | 1,000/1,000 | 1,000/1,000 |
| crashcheck NVMe | 1,000/1,000 | 1,000/1,000 |
| power | 7/7 | 6/7: `s3-desktop-entry-points` matched the systemctl line of an earlier cycle (test race; `s3-100-cycles-devices` passed, every cycle `parked=3`); fixed in 4df8947, rerun of the suite at -smp 4: 7/7 (100/100 cycles) |
| users | 4/4 | 4/4 |
| storage2 | 8/8 | 8/8 |
| network2 | 8/8 | 8/8 |
| upgrade | 3/3 | 3/3 |
| guide | 2/2 | 2/2 |
| media | 13/14: `lowmem-128M` (D-INT-3) | 13/14: same |
| observability | 6/6 | 6/6 |

### Suite matrix (commit 3b836f6 = 1.0-rc1)

Host and image checks: `make test` 35/35 (33 C suites, 328,782 checks,
incl. `abi` 1,851; syscall reference current; frozen tables 1,021/1,021
and 270/270 hold); `make check` 29 ok, 0 FAIL. Guest suites ran one at a
time next to the soak, each at -smp 1 then -smp 4.

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| smoke | 4/5: `boot-uefi-128M` (D-INT-3, known issue) | 4/5: same |
| conformance (new) | 3/3 (abitest 357/357, 120/120 calls; pinned 357/357 + 5 programs) | 3/3 |
| interaction | 23/23 | 23/23 |
| desktop | 10/10 | 10/10 |
| storage | 5/5 | 5/5 |
| network | 10/10 | 10/10 |
| posix | 11/11 (fork-1000, memory-baseline with the trimming heap) | 11/11 |
| smp | 8/8 | 7/8: `boot-smp-8` timed out waiting for the desktop (its log was overwritten by the later `stress` boot of the same name); rerun alone: PASS |
| hardware | 12/12 | 12/12 |
| hardening | 9/9 | 9/9 |
| tls | 5/5 | 5/5 |
| crashcheck virtio-blk | 1,000/1,000 cut points x 2 models | same |
| crashcheck NVMe | 1,000/1,000 x 2 | same |
| power | 7/7 | 6/7: `s3-100-cycles-devices` cycle 77 "aps=3 parked=2" (T-14: fixed after rc1 in da8372c; 3 reruns of the suite at -smp 4 on the fix: 7/7 each, 300/300 cycles parked=3) |
| users | 4/4 | 4/4 |
| storage2 | 8/8 | 8/8 |
| network2 | 8/8 | 7/8: `tcp-throughput` (bench settle waited 120 guest-s for Welcome in a release image that shows the login screen; failed again on a rerun; fixed after rc1 in 901cbf3; rerun of `tcp-throughput` at -smp 4 on 901cbf3: PASS, 10 boots) |
| upgrade | 3/3 | 3/3 |
| guide | 2/2 | 2/2 |
| media | 13/14: `lowmem-128M` (D-INT-3, known issue) | 13/14: same |
| observability | 6/6 | 6/6 |

## Summary of the final run

| Suite | Command | Result |
|---|---|---|
| Host unit tests (ASan + UBSan) | `make test` | 17/17 suites, 8093 checks, 0 failures (new in 0.9.0: `usbdesc` 50; FAT32 regressions, `fat32` 247) |
| Image checks | `make check` | 29/29 (64 user programs static PIE, RELATIVE relocations only, W^X, non-exec stack; STAC/CLAC only in `uaccess_*`; stack protector) |
| Boot smoke | `make smoke` | 5/5 at -smp 1 and 5/5 at -smp 4 |
| Guest interaction | `make integration` | 23/23 at -smp 1 and 23/23 at -smp 4 |
| Desktop (0.7) | `make desktop` | 10/10 at -smp 1 and 10/10 at -smp 4 |
| Persistent storage | `make storage` | 5/5 at -smp 1 and 5/5 at -smp 4 |
| Networking | `make network` | 9/9 at -smp 1 and 9/9 at -smp 4 |
| SMP + ACPI | `make smp` | 8/8, run twice (boot at 1/2/4/8, per-CPU work, TLB, power button, 120 s stress) |
| Hardware drivers in QEMU (0.8) | `make hardware` | 12/12 at -smp 1 and 12/12 at -smp 4 (emulated devices only) |
| Observability (1.8, branch `roadmap-1.8`) | `make observability` | 6/6 at -smp 1 and 6/6 at -smp 4; the 1.8 regression run of every suite is in the 1.8 section |
| SMP stress | `make stress` | (0.7 run, not repeated on 0.8) 1800 s at -smp 8: 552 fsstress runs, 62,983,200 bytes verified, 184 TCP transfers identical, 552 window open/close cycles, 0 panics, 0 lockdep reports |
| POSIX userland | `make posix` | 10/10 at -smp 1 and 10/10 at -smp 4 (incl. the Lua 5.4.9 test suite) |
| Soak | `make soak` | (0.7 run, not repeated on 0.8) 240 s at -smp 4, 1064 random actions, no panic or reset |
| Networking | `make network` | 10/10 at -smp 1 and 10/10 at -smp 4 |
| POSIX userland | `make posix` | 10/10 at -smp 1 and 10/10 at -smp 4 (fork-1000: free pages restored, heap +0 pages, 160 -> 160 heap objects) |
| SMP + ACPI | `make smp` | 8/8 at -smp 1 and 8/8 at -smp 4 lanes (the suite boots 1/2/4/8 CPUs itself; 120 s stress at -smp 8) |
| Hardware drivers in QEMU (0.8) | `make hardware` | 12/12 at -smp 1 and 12/12 at -smp 4 (emulated devices only; heap redzones + UBSan on, no report) |
| Hardening (0.9) | `make hardening` | 9/9 at -smp 1 and 9/9 at -smp 4 |
| TLS (0.9) | `make tls` | 5/5 at -smp 1 and 5/5 at -smp 4 |
| Crash consistency | `make crashcheck` | virtio-blk and NVMe, each at -smp 1 and -smp 4: 1,000/1,000 cut points x 2 models (prefix; volatile write cache, 539 unflushed writes dropped); NVMe trace = write log (1,054 writes, 606 FLUSH) |
| Parser fuzzers | `make fuzz` / `fuzz-run` | corpus replay clean for all 9 targets on the final commit; 125 s per target on the merged tree, no crash (see "0.9.0" below; one FAT32 finding fixed earlier) |
| Syscall fuzzer | `make syscall-fuzz SECONDS=1800` | -smp 4, 4 threads, 1,822 s wall (916 guest-s; the host was loaded): 13,249,974 calls, 1,425 coverage PCs, 0 panics / 0 UBSan / 0 lockdep (commit `dcbd176`, same kernel and images as the final commit) |
| SMP stress (30 min) | `make stress` | (0.7 run, not repeated) |
| Soak | `make soak` | (0.7 run, not repeated) |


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
## 1.7: storage expansion (branch `roadmap-1.7`)

All results are from QEMU (TCG, xHCI + usb-storage, virtio-blk) and host
unit tests; none from real hardware or real USB sticks. Decisions:
D-1.7-1..13. "Independent" below means pyfatfs (third party) for FAT32;
for exFAT and ext2 the host-side implementations are Aurora's own,
written from the specifications (no tool exists on the Windows host,
D-1.7-8), so interop with other operating systems is **not shown** for
those two.

| Criterion | Status | Evidence |
|---|---|---|
| FAT32 read-write for general use: long (UTF-8) names, folders, rename/move, delete, append, times | implemented+tested (QEMU) | `storage2 fat32-interop`; host `media` (841 checks), `fat32`, `espboot` unchanged |
| Mounted at `/media/<name>` automatically (MBR, GPT or no table) | implemented+tested (QEMU) | `@@MEDIA_MOUNT dev=usb0p1 name=HOSTFAT type=fat32` (MBR), `dev=usb0 name=PULLME` (no table); host `gpt` `mbr_tables` |
| A FAT32 stick written on Aurora reads correctly on another OS, and back | implemented+tested (QEMU, pyfatfs as the other OS) | `fat32-interop`: 67 pyfatfs files read identically by Aurora; Aurora's result read identically by pyfatfs (ASCII names; pyfatfs cannot decode others) and by `tools/fatcheck.py` (all names), with no structural problem; a second pyfatfs round read back by Aurora. Not run against Windows/macOS/Linux |
| exFAT read-write | implemented+tested (QEMU, own Python implementation as the other side) | `exfat-interop`: 67 files (contiguous, NoFatChain) read identically; Aurora's writes pass exfat_py's checks (bitmap exact, set checksums, name hashes); second round read back; host `media` |
| ext2 read-only | implemented+tested (QEMU, image from own Python writer) | `ext2-read`: 43 files identical (double-indirect blocks, multi-block directory); writes refused; image unchanged. No host ext2 tool exists to make an image |
| Parsers of untrusted volumes fuzzed | implemented+host-tested | host `media-fuzz` (ASan+UBSan): 1500 mutants per file system on every `make test`; a 100,000-mutant run per file system: no finding |
| USB hot-plug | implemented+tested (QEMU) | `hotplug-pull`: stick added with QMP `device_add` after boot is mounted; removed and added again: mounted again, data written before the pull reads back |
| Safe eject (shell and Files) | implemented+tested (QEMU) | `eject HOSTFAT` in `fat32-interop`/`exfat-interop` (`@@MEDIA_EJECT ... ok=1 flush=1`, `media` lists nothing after); `files-eject`: the Eject button in Files' Devices list, clicked with the mouse; host `vfs_media`: `EBUSY` while a file is open |
| Pulling a stick mid-write never corrupts the OS's own disk | implemented+tested (QEMU) | `hotplug-pull`: QMP `device_del` during the write loop (`@@MEDIA_GONE`), the loop continues on /home; branch `roadmap-0.9`'s checker `pfscheck` reports the virtio disk clean and every file the guest reported durable present with the right CRC; host `vfs_media` `media_hot_unplug` (open dirty file -> `EIO`, nodes freed on close) |
| Per-user quotas (per uid on PFS; 1.3 attaches to `vfs_quota_set/get`) | implemented+tested (QEMU) | `quota-limit`: uid 1000 stops at exactly 65536 bytes with `EDQUOT`, a second file refused, freeing space lets writing continue, the limit survives a reboot; host `vfs_media`, `pfs` |
| Snapshots on PFS: create, list, mount read-only, restore a file, delete | implemented+tested (QEMU) | `snapshot-restore`: a deleted file restored, readable at `/snapshots/...`, writes there refused, survives a reboot, snapshot deleted, pfscheck clean; host `pfs` (snapshot data never reused after a delete and a full disk; a power cut after every write of create and delete) |
| A snapshot restores a deleted file | implemented+tested (QEMU) | `snapshot-restore` (see above) |
| PFS format bump with forward migration | implemented+tested | format 3; host `pfs` `quotas_and_v2_migration` (format 2 mounts, commits as 3; damaged aux table falls back); `upgrade_test.py pfs-v1-migration` now expects 3 |
| fsck for PFS (0.9's interface) | implemented+host-tested | `pfs_fsck` + `tools/crashcheck/pfscheck.c` identical to `roadmap-0.9`, extended to snapshots and the aux table; 0.9's `fsck_detects_damage` passes; used by `hotplug-pull`, `snapshot-restore`, `quota-limit` |
| Optional disk encryption, passphrase at boot (AES-XTS + Argon2id) | implemented+tested (QEMU) | `encryption`: `crypt=new`, passphrase typed at the kernel prompt; raw image has the header copies and no plaintext (marker, PFS magic, file names, catalog magic); wrong passphrase refused 3 times with the image byte-identical; the right one opens it; host `crypt` (FIPS-197, IEEE 1619, RFC 7693, RFC 9106 vectors) |
| Encryption uses 0.9's crypto library and CSPRNG | **not done (not usable yet)** | 0.9's library has no AES or Argon2; its kernel CSPRNG is not on `integration`: key material comes from a stopgap pool (RDRAND absent on the test CPU model, HPET/TSC jitter, keystroke timing), to be replaced by `random_bytes()` after the merge (D-1.7-6) |
| Real USB sticks, other operating systems | **not run** | no hardware; no Windows/macOS/Linux machine in the loop |

Not done in 1.7: FAT12/FAT16, NTFS, ext2 writing, ext3/4 features, files
over 16 MiB on sticks, hub-port hot-plug, passphrase change and recovery
keys, encryption in the installer, automatic snapshots.

### Final run of this branch (2026-11-07, Windows 11 host, QEMU 11.1, commit 1bd72e4)

Every guest suite at `-smp 1` and `-smp 4` (`AURORA_TEST_SMP`), the two
chains running at the same time on a host shared with other agents.

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| Host unit tests (`build.py test`, ASan+UBSan) | 20/20 suites, 12,777 checks, 0 failures (new: crypt 67, media 841, media-fuzz 7, vfs_media 117; pfs 89 -> 326, gpt 37 -> 49) | - |
| Image checks (`build.py check`) | 27/27 (65 user programs) | - |
| smoke | 5/5 | 5/5 |
| interaction | 23/23 | 23/23 |
| desktop | 10/10 | 10/10 |
| storage | 5/5 | 5/5 |
| network | 9/9 | 9/9 |
| posix | 10/10 | 10/10 |
| posix | 10/10 | 9/10, then 10/10 on a rerun of the suite (below) |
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

## 1.8: Observability

Branch `roadmap-1.8` (built on 0.8 in `integration`). Evidence is
`make observability` (`tools/observability_test.py`) on QEMU 11.1.0 TCG,
run at `-smp 1` and `-smp 4` on 2026-11-07: kernel and programs from
commit a1344c8, the test script from 8bc5994 (the last code change; later
commits are documentation). The host debugger is **LLDB 23.1.5**;
GDB is not installed on the development host and **was not run**
(D-1.8-5). Design: [docs/observability.md](docs/observability.md),
D-1.8-1..9.

| Item / acceptance criterion | Status | Evidence |
|---|---|---|
| Static tracepoints: scheduler, syscalls, IRQs, page faults, block I/O, network, compositor | implemented+tested | `trace-sched-smp4`: sched_switch/wake, sys_enter/exit, irq_enter/exit, page_fault, block_io and user_mark records in one trace; the display server marks frames (`AURORA_MARK_FRAME_*`). Network tracepoints exist (`net_rx`/`net_tx`) but no acceptance scenario enables them with traffic |
| Per-CPU lock-free ring buffer | implemented+tested | CAS-reserved slots with publish sequence numbers, 16384 records per CPU (D-1.8-1) |
| `trace record` / `trace view` | implemented+tested | `trace-sched-smp4`: guest `trace view` summary; records read back on the host from the scratch disk |
| Trace record/view captures scheduler events at `-smp 4` | implemented+tested | `trace-sched-smp4` (always 4 CPUs): scheduler switches on every CPU (54/56/70/55 and 47/68/71/88 switches in the two final runs) |
| Rings lose no records under a stated load, or losses are counted | implemented+tested | stated load: 4 threads x 20000 user tracepoints (yield every 64) plus sched/syscall/irq/fault/block tracepoints, reader every 2 ms: about 84000 records in 100-112 ms, **0 lost**, every mark exactly once. (In one -smp 4 run while other agents' QEMUs saturated the host, 7827 records were lost; the scenario now accepts losses only when every missing mark is covered by the lost counters.) `trace-overflow-counted`: 4 x 30000 tracepoints with the reader every 3 s: at -smp 1 16384 recorded + 103622 counted as lost; at -smp 4 65536 recorded + 54470 lost; recorded + lost covers every tracepoint, no duplicates |
| Export a host-viewable format | implemented+tested | `tools/trace2chrome.py` -> Chrome Trace Event JSON (opens in chrome://tracing and ui.perfetto.dev); the test parses it and finds scheduler slices on 4 CPU tracks. Opening it in a viewer by eye was **not** done |
| Tracepoint overhead when disabled is measured | implemented+tested | `tracepoint-overhead` (TSC method; the 1.0g baseline is not in `integration`): median **10.1 cycles per disabled tracepoint** at -smp 1 (11.2 at -smp 4; 10.5 and 10.7 in earlier runs) over an empty loop, 2,000,000 calls x 3; enabled: 433-599 cycles. TCG cycles at a 3.79 GHz TSC, not real-CPU numbers (D-1.8-7) |
| Sampling profiler: performance counters + NMIs | implemented+tested, **NMI clock without counters** | No PMU on TCG (CPUID 0xA version 0) and `-accel whpx` unavailable on the host ("No accelerator found"), so samples come from HPET-driven NMIs (D-1.8-2); measured 775-837 NMIs/s per CPU for 1000 Hz requested, NMIs on every CPU, 0 lost. A PMU sampling path is **not implemented** |
| Hot functions in kernel and user code, symbolized | implemented+tested | host-side symbols (`tools/aurora_prof.py`, D-1.8-3): user functions (`compositor_planted_hotspot`, `draw_shadow`, `memcpy`) and kernel functions (`memcpy`, `schedule`, `spin_lock`, `lapic_eoi`), 0 unsymbolized samples in the runs shown |
| A profile of the compositor identifies its hottest function | implemented+tested | `profile-compositor`: with the planted function (test builds, D-1.8-8) the display server's hottest function is `compositor_planted_hotspot` (64 % of busy samples at -smp 1, 56 % at -smp 4); under the plain full-recompose workload the hottest are `memcpy` (kernel: the `/dev/display` PRESENT copy; or user), then `draw_shadow` |
| GDB remote stub over serial | implemented+tested (with LLDB) | `gdb-stub-breakpoint-step`: COM2, `gdb=com2`; LLDB `gdb-remote` |
| registers, memory | implemented+tested | `register read rip`, `p g_ncpus_online` and `memory read` through the stub; CPU 1's registers at -smp 4 |
| breakpoints, single-step | implemented+tested | breakpoint on `gdbstub_test_target` hit, `thread step-inst` advanced RIP 0x...85 -> 0x...89 |
| per-CPU threads | implemented+tested | `thread list` shows 1 / 4 threads at -smp 1 / -smp 4 |
| Crash dumps to a reserved disk area | implemented+tested (NVMe) | `crash-dump-backtrace`: GPT partition type 6A5B3C2D-8E1F-4A7B-9C0D-43524153484B, header + ELF core (about 2.3 MB), CRC checked; next boot reports it and serves `/dev/crashdump`. AHCI, virtio-blk and USB disks cannot receive dumps (D-1.8-4) |
| A forced panic's dump loads into the debugger with symbols and a correct backtrace | implemented+tested (LLDB, not GDB) | `bt`: `panic <- crashtest_level3(depth=3) <- crashtest_level2 <- crashtest_level1 <- kd_write <- dev8_write <- file_write <- syscall_dispatch`, arguments recovered, one thread per CPU, globals readable |

### 1.8 regression run (all suites)

Kernel and programs from a1344c8 for every suite; `observability` also on
8bc5994 (test script only changed). The first -smp 4 pass ran while other
agents' QEMU guests kept the host at 90-100 % CPU: `hardware` (8/12,
keystroke and network timeouts), `smp` (4/8, timeouts) and `observability`
(4/6: 7827 trace records lost, and a test bug that compared the planted
function against the global rather than the display server's profile)
failed; they were re-run on 8bc5994 with the same build and passed, as
listed.

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| host (`make test`) | 14/14 suites | (host only) |
| check | 27/27 | (image only) |
| **storage2 (1.7)** | **8/8** | **8/8** |

posix at -smp 4: in the first run `fork-1000` reported a system-wide free
page count one page lower after 1000 cycles (119137 -> 119136); three
standalone reruns of that scenario and a rerun of the whole suite showed
119137 -> 119137 and passed 10/10. The scenario compares the free count of
the whole machine (other CPUs and tasks included), and 1.7 changes nothing
on the fork/exit path; it is recorded as intermittent under host load, not
explained. Media fuzzing on the final code: 100,000 mutants per file
system (FAT32 94,859 mounted, exFAT 42,792, ext2 94,568), no finding.

## 1.3: multi-user and sandboxing (branch `roadmap-1.3`)

Built on `roadmap-1.7` (its Argon2id is reused). All results are from
QEMU 11.1 (TCG) and host unit tests. Design: `docs/security.md`;
decisions: D-1.3-1..13; system calls 260-263.

| Criterion | Status | Evidence |
|---|---|---|
| Login screen | implemented+tested (QEMU) | `users login-screen`: booted with `login` (no autologin, as in release): no session and launches refused before a login; first account created with the keyboard; session apps exec'd through `runas` as uid 1000; Log Out from the Aurora menu returns to the login screen; after a power cycle the account logs in again. Release image boots to the same screen (checked by eye, `docs/screenshots` not updated) |
| User accounts | implemented+tested | `useradd`/`passwd`/`users`/`su` in `users home-isolation` and `elevation`; account file on the disk read on the host: 0600, PHC Argon2id hashes, no password in clear; host `users` (parser, round trip) |
| Memory-hard password hashing (Argon2) | implemented+tested | Argon2id t=3, m=32 MiB, p=1 (1.7's RFC 9106-tested code); host `users` verifies right/wrong/truncated passwords and the default cost; `$argon2id$v=19$m=32768,t=3,p=1$` in the stored file (`elevation`) |
| Per-user home directories | implemented+tested | `/home/<name>` 0700 owned by the user (`home-isolation`, checked on the disk image); apps start in `$HOME` (`login-screen`: Terminal in /home/alice) |
| Controlled elevation to root | implemented+tested | `sudo` (own password, admins only) and `su` (target's password; root locked until `passwd root`): `elevation` and the interactive `sudo id` of `login-screen`; rate limit 1, 2, 4 ... 32 s per uid (`EAGAIN` seen in `elevation` and at the login screen) |
| Capability-style sandboxing (directories r/rw, devices, network) | implemented+tested | `users sandbox`: `sbtest` 26/26 as alice and 26/26 as root (open/stat/list/create/rename/unlink/mkdir/chdir/exec outside the grant, devices, TCP/UDP sockets, resolve, display, sudo, kill, widen refused; children inherit; narrowing works); `--net` allows sockets; nested widen refused; host `users` grant logic |
| Audit log of logins, elevations and denied sandbox actions | implemented+tested | `login-screen`, `sandbox`, `elevation`: every event the guest reported stored is in `/home/.aurora/audit.log` read on the host from the data disk; root cannot truncate/rewrite/remove/rename it (EPERM), users cannot read or append except through `SYS_AUDIT`; survives a reboot; rotation host-tested |
| Acceptance: user A cannot read user B's home | implemented+tested (QEMU) | `home-isolation`: bob cannot read (even a 0666 file), list, write, append, remove or cd in /home/alice; alice cannot read bob's |
| Acceptance: a sandboxed app cannot open files outside its grant or create sockets without network permission | implemented+tested (QEMU) | `sandbox` (above), as a user and as root |
| Acceptance: every failed elevation is logged | implemented+tested (QEMU) | `elevation`: 4 failed elevations reported by the tools (bad password, rate limited, not admin, locked root) = 4 `elevate fail` lines, each on the disk; `login-screen`: the interactive failed `sudo` is logged |
| Fuzzing of the account file parser | implemented+host-tested | host `users`: 20,000 mutants of the account file and 20,000 hash strings per `make test`; a 200,000-mutant run after the fix found nothing; the fuzzer found that an embedded NUL shortened a name ("r\0ot" read as "r"), now refused (D-1.3-12) |
| Test builds keep driving a root desktop | implemented+tested | autologin as root unless `login` is on the command line (compiled out of release); every existing suite passes (below) |

Not done in 1.3: groups beyond the private group, a screen lock, user
switching, remote login, per-file sandbox grants, sandbox profiles for
the dock apps (the `sandbox` launcher is the way to start a confined
program), salts from 0.9's CSPRNG (after that merge).

### Final run of this branch (2026-11-08, Windows 11 host, QEMU 11.1, code commit 37b8125)

Every suite run one at a time (the host is shared), at `-smp 1` and
`-smp 4` (`AURORA_TEST_SMP`).

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| Host unit tests (`build.py test`, ASan+UBSan) | 21/21 (20 suites + syscall reference; new: users, 188,262 checks) | - |
| Image checks (`build.py check`) | 27/27 (75 user programs) | - |
| smoke | 5/5 | 5/5 |
| interaction | 23/23 | 23/23 |
| desktop | 10/10 | 10/10 |
| storage | 5/5 | 5/5 |
| network | 9/9 | 9/9 |
| posix | 10/10 | 10/10 |
| hardware | 12/12 | 12/12 (re-run) |
| smp (own CPU counts) | 8/8 | 8/8 (re-run) |
| observability | 6/6 (a1344c8 and 8bc5994) | 6/6 (8bc5994) |

Not covered by tests: GDB itself (protocol-compatible target description,
never run), `net_rx`/`net_tx` records under traffic, single-stepping a CPU
other than the one that stopped (implemented, not exercised), panics from
NMI/#DF context, dumps larger than the partition, the profiler on real
hardware (HPET routing differs per chipset).

## 1.6: Desktop and media

Branch `roadmap-1.6` (built on `integration`, i.e. 0.8). All evidence is
from QEMU 11.1.0 and host tests; nothing ran on real hardware. These rows
supersede the 0.7 limitation "one monitor, Latin text only, no input
method" in "Known limitations" below. Decisions: D-1.6-1..14.

### Suite results for 1.6 (final run on commit 4be4268)

Run on 2026-11-07, Windows 11 host shared with other agents' QEMU
workloads (6-9 other QEMU processes ran at the same time). Image built
from commit 4be4268 (the last code change; later commits are documents).
Each guest suite ran at `-smp 1` and `-smp 4`. Where a suite's first run
failed, the failure and the rerun are both listed: every first-run
failure was an input or timing failure under host load (PS/2 mouse
packets resynchronised mid-move so the cursor went astray, keystrokes
dropped by QEMU's i8042 while typing commands, a 900 s timeout), and the
rerun passed, except `fork-1000` (see below).

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| Host unit tests (`make test`) | 18/18 suites, 99,691 checks, 0 failures (new: bidi 91,733, image 23, ime 50, fontcheck 45) | (host) |
| Image checks (`make check`) | 27/27 (60 user programs) | |
| Boot smoke (`make smoke`) | 5/5 (incl. 128 MiB) | 5/5 |
| Guest interaction (`make integration`) | 23/23 (first run: harness crashed after 9 s, exit 139, no result) | 23/23 (first run 21/23: two Terminal commands lost keystrokes) |
| Desktop 0.7 (`make desktop`) | 10/10 (first run 3/10: cursor desynchronised under load) | 10/10 |
| Persistent storage (`make storage`) | 5/5 (first run 4/5: keystrokes dropped) | 5/5 (first run 3/5: keystrokes dropped) |
| Networking (`make network`) | 9/9 | 9/9 (first run 6/9: keystrokes dropped) |
| POSIX (`make posix`) | 9/10: `fork-1000` fails, see below | 9/10: `fork-1000` fails, see below |
| SMP + ACPI (`make smp`) | 8/8, run twice (one earlier run 7/8: one of 36 `fsstress` runs did not finish in the 120 s stress under host load) | (the suite sets its own CPU counts: 1/2/4/8) |
| Hardware drivers in QEMU (`make hardware`) | 12/12 | 12/12 |
| 1.6 media (`make media`) | 14/14 | 14/14 |
| 1.6 fuzzing (`tools/media_fuzz.py run --seconds 600`) | png 3,128,350 runs, jpeg 569,221, otfont 158,948: no crash (libFuzzer, ASan+UBSan) | |

`fork-1000` (0.6) failed in all four runs on this host (two at each CPU count), each time
reporting a 1-page difference (`free pages before 117286 after 117285
(LEAK)`) after a ~15-minute run. It is not a leak in fork: `forktest 100`
run four times in a row restores its baseline every time (52888 -> 52888,
..., 52886 -> 52886), but the whole desktop's free-page count drifts by
about one page per minute while idle (the Terminal keeping output), and
the base commit 7647774 drifts at the same rate (55225 -> 55219 in 5
minutes vs 52928 -> 52922 for 1.6, same procedure). On an unloaded host
the test finishes in a few minutes, inside which no drift happens (0.8's
run). Recorded as an open item, not fixed in 1.6.

With the same 256 MiB guest, 1.6 leaves about 9 MiB fewer pages free
after boot than 0.8 (52,928 vs 55,225 pages): the larger initramfs
(14.5 MB inflated) and the larger desktop programs (HarfBuzz).

### 1.6 acceptance matrix

| Criterion | Status | Evidence |
|---|---|---|
| Complex text shaping (HarfBuzz port, pinned and hash-verified) | implemented+tested | HarfBuzz 15.0.0 (`HB_TINY`, header-only libc++, D-1.6-1) in every desktop program; `golden-arabic`: shaped, joined Arabic matches `tests/golden/text-arabic.png` (0 px differ) |
| Right-to-left text with bidi | implemented+tested | own UAX #9 (D-1.6-4): host `bidi`, 91,707/91,707 lines of Unicode 17.0.0 BidiCharacterTest.txt (levels, order, paragraph level); `golden-arabic`: mixed Arabic/Latin/Arabic-Indic digits reordered, Hebrew right-to-left, RTL paragraphs right-aligned |
| Golden screenshots of Arabic and Japanese sample text (inspected by eye) | implemented+tested | `tests/golden/text-arabic.png`, `text-japanese.png` (Settings > Language), inspected; 0 px differ in the final runs |
| CJK fonts within the 128 MiB boot | implemented+tested | Noto Sans CJK JP 2.004 subset at build time to kana + JIS X 0208 (7,324 glyphs, 1.5 MB, D-1.6-3); `golden-japanese`; smoke `boot-uefi-128M`; `lowmem-128M` (128 MiB guest renders the Language page and runs the IME); initramfs 7.2 MB compressed (0.8: 4.4 MB) |
| Input-method framework on the 0.7 text events, one working IME | implemented+tested | server-side framework + `kana` engine (D-1.6-5); host `ime` (50 checks: romaji, dictionary, candidates, editing); `ime-cjk`: Ctrl+Space, `nihongo` Space Enter, Space, `sekai` Space Enter typed into Notes; saved file is exactly `日本語 世界` (16 B, crc ccdc151d) |
| Drag and drop between apps through the display server, Files to Notes | implemented+tested | C_DRAG_START/S_DROP (D-1.6-6); `dnd-files-notes`: a row dragged with the mouse from Files onto Notes; Notes opened it (19 B, crc 78cd3d03); Images also accepts dropped images (not separately tested) |
| PNG and JPEG decoding, image viewer | implemented+tested | stb_image 2.30 behind limits (D-1.6-11), Images app; `image-reference`: PNG (RGB, RGBA, palette, every filter type) decode exactly, JPEG (4:4:4 and 4:2:0, written by `tools/mediagen.py`) within max 13 / mean 0.71; `image-decode`: guest decode CRC == host decode CRC for all 5 samples and the pixels on screen equal the reference exactly; host `image` (23 checks incl. limits, truncation, corruption) |
| Audio input (HDA capture in QEMU) | implemented+tested, **content not verified** | `/dev/audioin`, `record` (D-1.6-7); `audio-capture`: input path ADC 4 -> pin 5, 96,000 frames in ~2.0 s, interrupts, 0 overruns. QEMU on this host has no file-backed audio input, so the captured content is the `none` backend's silence (checked to be all zero); a recorded signal was not tested |
| Multi-stream mixing in the 0.8 mixer | implemented+tested | `audio-mix`: two `play` streams at once; 60,000 frames of QEMU's wav capture equal the saturated sum of both (35,999 with both sounding); mixer reports 2 clients mixed |
| Multiple displays: virtio-gpu with max_outputs=2, compositor spans outputs | implemented+tested | virtio-gpu 2D, modern transport (D-1.6-8); `multi-display` (`-vga none -device virtio-gpu-pci,max_outputs=2`): outputs 1280x800 + 1024x768 spanned as 2304x800; Ctrl+Alt+Right moves Notes to head 1 (seen in `screendump head=1`), Ctrl+Alt+Left back to head 0; menu bar on head 0. The second head is reported "disconnected" by QEMU without a UI and is driven at 1024x768 |
| Full keyboard navigation in every core app | implemented+tested | D-1.6-10; `keyboard-only`: Terminal, Files (Locations, folders, opening an image), Images, Notes (save and open dialogs), Settings (all 7 pages: theme cards, keyboard field, input method list, high-contrast button), menu bar (F10) and Welcome, window management (maximize, minimize, restore, close); fails on any pointer event (none) |
| High-contrast theme | implemented+tested | `high-contrast`: window background, menu bar and title bar pure black, yellow 2-3 px focus ring, white text, measured on screen; also `theme contrast` in the Terminal |
| Accessibility hooks in the toolkit (queryable role/name tree) | implemented+tested | C_A11Y_QUERY/S_A11Y_TREE, `tk_a11y`, `a11y` (D-1.6-9); `a11y-tree`: Notes (buttons, text area with its text), Files (Locations, list items), Terminal trees printed with roles and names |
| Fuzz targets for PNG, JPEG, the font loader | implemented+tested | `tools/media_fuzz.py` (0.9's approach, D-1.6-13), libFuzzer + ASan/UBSan: 600 s each, png 3,128,350 runs, jpeg 569,221, otfont 158,948, no crash after the font gate; the font target first found four stb_truetype out-of-bounds reads, now refused by `fontcheck.c` (D-1.6-12; host `fontcheck`: every glyph of the 4 shipped fonts accepted, damaged copies refused); `fuzz-replay` in `make media` |
| Existing suites at -smp 1 and -smp 4 | see the table above | |
| Golden image changes | intentional | `settings-appearance.png` regenerated (Settings 640 px wide, 7 tabs, a third theme card; D-1.6-14); no other 0.7 golden changed |

Not done in 1.6: a screen reader (nothing consumes the tree), Chinese and
Korean input methods, Hangul and kanji outside JIS X 0208, sentence
conversion in the IME (whole-composition lookup only), bidi-aware caret
movement in Notes (its grid draws right-to-left rows shaped; the caret
moves logically), vertical text, virtio-gpu hot-plug and per-output mode
changes, 2D acceleration.

## Integration of 1.8 and 1.6 (branch `integration-1.6-1.8`)

`integration` (803d2f2: 0.8 + 1.0d/e/f/g) + `roadmap-1.8` + `roadmap-1.6`,
merged in that order with `--no-ff` (5a391bd, f70038a). The work was done
on the local branch `integration-1.6-1.8` because `integration` itself
is checked out in another agent's locked worktree. Decisions D-INT-1/2.

Merge resolutions: shared documents keep every section (testing.md:
observability is section 12, media section 13); Makefile targets are
the union; `GUI_APPS` keeps 1.0f's greeter and adds 1.6's viewer and
a11y; the display server includes 1.0g's `perf.h` (frame stats) and
1.6's `ime.h`, and keeps 1.8's frame marks; Settings' About text is
1.6's. `roadmap-1.6` had committed 36 text files with CRLF line endings
(whole-file rewrites); conflicted files were re-merged with CRLF
normalised on all three sides and all of 1.6's files are stored with LF.
`docs/syscalls.md` is regenerated for SYS_TRACE/SYS_TRACE_MARK/SYS_PROF;
`gen_syscall_ref.py` counts the dispatcher's pre-BKL `if (nr == SYS_X)`
fast path (SYS_TRACE_MARK) as dispatched. AURORA_DISP_OUTPUTS 0x4405 does
not collide with anything.

Fixes on the merged tree:

* Reproducibility of the 1.6 pieces: the font subsetter (HarfBuzz's
  `harfbuzz-subset.cc`, `cjksubset.c`) and the fuzz targets are compiled
  with the 1.0d `-ffile-prefix-map` options; llvm-mingw clang stamped the
  subsetter's COFF objects with the build time (now
  `-mno-incremental-linker-compatible`); the HarfBuzz flag stamp is
  stored path-free. `repro_test.py` now also requires the HarfBuzz
  object, the stb_image object, the bidi tables, the CJK subset font, the
  Images and a11y apps and 1.8's trace/prof programs to exist and match.
* The images did not boot at 128 MiB any more (D-INT-2): Limine has 7 MiB
  for the compressed initramfs there. Programs go in stripped, the DejaVu
  fonts unhinted (every glyph kept, pixels unchanged); 7.05 MB release,
  7.19 MB test; `build.py` refuses more than 7 MiB.
* `fork-1000` / idle memory drift (D-INT-1): kernel-stack page tables are
  created at boot (a new task peak used to cost a page table for good);
  forktest waits for a quiet system before counting and warms up its
  own paths; the display server touches its 1.0g frame-stat arrays at
  start. The remaining idle "drift" is the Terminal's bounded scrollback.
  New: `memwatch`, `forktest wide`, `aurora_klog.kernel_table_pages`,
  posix scenario `memory-baseline` (fails on the tree without the
  kernel fix with `kernel_tables=1` per round, passes with it).
* media `audio-capture` timed the capture with the guest clock, which
  loses PIT ticks under host load (2 s measured as 556 ms); it is now
  timed on the host.
* media `audio-mix` failed once (first final run) when QEMU's hda-codec
  dropped a 2048-frame block under host load: it found the second stream
  by subtracting the first at a fixed offset. The mixer now logs what
  each period took from each client (@@MIXP, test builds); the test
  rebuilds the exact output and checks the capture as hda-wav-playback
  does (bit-exact runs, only traced QEMU drops, only counted underruns).
* `upgrade-and-rollback` failed once (first final run): "nvme: command 0
  timed out", a Flush at the installer's commit step while the host was
  busy writing; QEMU's fsync took over 5 s. NVMe, AHCI and virtio-blk
  now allow 30 s per command (Linux's default).
* `upgrade_test` compared the program the Terminal copies out of
  `/system/bin` with the unstripped build; it now uses the stripped copy.

### Final run

The final run of the branch, after the 0.9, 1.4, 1.5 and 1.3 merges, is
in the next section.

## Integration of 0.9, 1.4, 1.5 and 1.3 (branch `integration-1.6-1.8`, version 0.9.0)

On top of the 1.8 + 1.6 integration, merged in this order with `--no-ff`:
`merge-0.8-0.9` (a01d367, version 0.9.0), `roadmap-1.4` (b3e5a27),
`roadmap-1.5` (53e8a31), `roadmap-1.3` with `roadmap-1.7` under it
(0923d58). The merge commits list the conflicts and how each was
resolved; the main points:

* The kernel-stack page-table leak fix is 0.9's (cbbdee2, in vmm_init);
  the equivalent integration change was dropped, its diagnostics
  (`kernel_table_pages`, `memwatch`, posix `memory-baseline`) stay.
* `interrupt_dispatch`: 1.8's NMI/#BP/#DB hooks first, then 0.9's early
  syscall return and entropy feed, then 1.8's frame IRQ handlers.
* System calls: 0.9 140-145, 1.8 180-182, 1.7 200-202, 1.4 220, 1.5
  240-253, 1.3 260-263; `docs/syscalls.md` regenerated, `--check` passes.
* One results directory variable, `AURORA_TEST_RESULTS` (1.4's
  `AURORA_RESULTS` is no longer read); every suite writes under it.
* 1.5: `net_random_bytes()` is 0.9's `random_bytes()`; Dropbear's
  `getrandom()` is 0.9's CSPRNG; 0.9's `fuzz_net` links the new network
  sources with stubs.
* 1.7/1.3: volume salt, master key and password salts from
  `random_bytes()` (D-1.7-6); 1.7's `pfs_fsck`; media fuzz target
  (`-DMEDIA_LIBFUZZER`); storage2 `hotplug-pull` under 0.9's write log;
  the sandbox covers the other releases' calls (net grant for
  SYS_SOCKET2/RESOLVE2/PING6; unsandboxed only for SYS_PF, TRACE, PROF,
  SETRLIMIT, CLOCK_SETTIME, HARDEN other than STATUS, POWER), checked by
  `sbtest calls` (12 checks) in users_test.

Fixes on the merged tree (each with the failing test that found it):

* DHCP after S3 never completed (power `s3-virtio-net`, 1.4 + 1.5):
  1.5's `dhcp_send()` checksummed with source 0.0.0.0 while `ip_send()`
  writes the current address, so every renewal DISCOVER was dropped.
* The VM stopped at the 41st S3 cycle (power `s3-100-cycles-devices`,
  1.4 + 1.6): QEMU's warnings went to a pipe the harness never drained;
  hda-duplex on the wav audiodev warns each time 1.6's capture path
  programs the ADC; once the pipe was full QEMU blocked with its big
  lock held. QEMU's output now goes to `qemu.log`.
* `tcp-sack-wscale` failed 2 of 4 runs at -smp 1 (network2): the scripted
  peer dropped the guest's fast retransmission when it arrived in the
  same batch as earlier segments, so the guest's RTO fired.
* Test updates: Settings has seven tabs since 1.6 (power), the tree's
  version instead of `0.8.0` literals (upgrade, guide), Notes' and the
  Terminal's focus before typing (interaction input-limits), the trace
  path printed as is (observability), NVMe/AHCI/virtio-blk 30 s command
  timeouts (upgrade under host load).
* D-INT-3 (decided after this run): the compressed initramfs is 9.5 MB
  (test variant), more than Limine can place in a 128 MiB guest, so the
  full desktop image now needs **256 MiB**. Smoke boots 256 MiB, 512 MiB and
  1 GiB; media `lowmem-128M` became `lowmem-256M`; `build.py` fails over
  the limit measured at 256 MiB and when an upgrade's three generations no
  longer fit the 64 MiB ESP. 128 MiB is to be revisited after 1.2 (shared
  libraries remove the nine HarfBuzz copies). Results of the changed
  suites: in the next section's final run.

### Final run

Full matrix on `504877b` (2026-11-08, Windows 11 host, the -smp 1 and
-smp 4 lanes side by side with separate `AURORA_TEST_RESULTS`, other
agents' QEMU runs on the same host). The failures it found were fixed in
`f2e3e19`..`8f79a0a` (tests, plus test-build `@@KEY` events at the boot
passphrase prompt); the suites those commits touch were re-run on
`8f79a0a`, the final code commit (marked "re-run").

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| host unit tests | 33/33 (also on 8f79a0a) | |
| `make check` | 29 ok, 0 FAIL | |
| smoke | 4/5: `boot-uefi-128M` fails (D-INT-3) | 4/5: same |
| interaction | 23/23 | 23/23 |
| desktop | 10/10 | 10/10 |
| storage | 5/5 | 5/5 |
| storage2 | re-run 8/8 (504877b: 4/8, test fixes) | re-run 8/8 (504877b: 4/8) |
| network | 10/10 | 10/10 |
| network2 | 8/8 | 8/8 |
| posix | 11/11 (fork-1000 free pages 115154 -> 115154, heap +0; memory-baseline +0) | 11/11 (115077 -> 115077; +0) |
| smp | 8/8 | 8/8 |
| hardware | re-run 12/12 (504877b: 12/12) | re-run 12/12 (504877b: 12/12) |
| hardening | 9/9 | 9/9 |
| tls | 5/5 | 5/5 |
| crashcheck virtio / nvme | 1000/1000 x 2 models, both | same |
| power | 7/7 | 7/7 |
| users | 4/4 | 4/4 |
| upgrade | re-run 3/3 (504877b: 2/3, version literal) | 3/3 |
| guide | 2/2 | 2/2 |
| media | re-run 13/14: `lowmem-128M` (D-INT-3) | re-run 13/14: same (504877b: 12/14, audio-mix matcher, fixed) |
| observability | 6/6 | 6/6 |

Run once on `8f79a0a`: `perf_test.py` (5 boots, 5 bench runs, -smp 1,
host load median 57 %): boot to desktop 10.9 s median, syscall 1.64 us,
PFS write+fsync 5.8 MB/s, TCP send/recv 14.2/16.9 MB/s, full frame 17.6 ms.

Reproducibility, release and the test kernel's build changes: the first
repro runs on the merged tree failed. 0.9's UBSan test kernel recorded
absolute source paths (check locations, and anonymous struct names in
type descriptors), and 0.9's BearSSL stamp hashed the tree's paths. UBSan
variants now compile from the tree root with relative paths (46f6094,
1cdc1b5, c3e5bcf, c8a3737), and the stamp is path-free (a4ebfa8). On
`c8a3737`: `repro_test.py --release` PASS (3778 files identical, 0
different, 19/19 required artifacts); `repro_test.py --external-build-dir`
PASS (3772 identical, 0 different, 19/19); `make release` wrote
aurora-0.9.0 (after the CHANGELOG got its 0.9.0 section) and
`release_test.py` passed 8/8; `make check` 29 ok; hardening 9/9 at -smp 1
and 4. The test kernel changed only in those strings, and these were
re-run on it: smoke 4/5 at -smp 1 and 4 (`boot-uefi-128M`, D-INT-3),
interaction 23/23 at both, posix 11/11 at both (c3e5bcf); hardening 9/9
and smoke 4/5 at -smp 4 again on c8a3737.

## 1.4: Power management

**Branch `roadmap-1.4` (from `roadmap-0.8`). Everything below ran on QEMU
11.1.0 only.** No laptop (or second reference machine) was available, so
the roadmap's acceptance tests are QEMU analogues; real-laptop behaviour,
embedded controllers and power draw in watts are **not run (no hardware)**.
Design: `docs/power.md`; decisions D-1.4-1..10.

### QEMU-verified

| Item | Status | Evidence (`make power`, `tools/power_test.py`) |
|---|---|---|
| AML interpreter: uACPI 6.1.1, pinned and hash-verified, local fixes applied after verification | implemented+tested (QEMU, host) | every boot: namespace loaded, `\_S3`/`\_S5` found, `_PRT` 64 routes through 5 links; S5 power-off through `_PTS(5)` (`acpi-poweroff`, `power-button`); host fuzzer `aml` |
| `_S3`, `_PTS`, `_WAK` | implemented+tested (QEMU) | every S3 cycle (`@@SUSPEND_RESUMED`) |
| `_PRT` INTx routing (D-0.8-3's gap) | implemented+tested (QEMU) | `storage-irq-modes` with `pci=nomsi` (NVMe and AHCI on INTx through `_PRT`, every completion preceded by its interrupt); `_SRS` for the links after every resume |
| S3: CPU state, AP trampoline and per-CPU state, LAPIC/IOAPIC/HPET, PIC, PIT | implemented+tested (QEMU) | `s3-100-cycles-devices` at -smp 1 and -smp 4 (3 APs parked and restarted every cycle); `s3-seabios`; OVMF and SeaBIOS waking vectors |
| driver hooks: AHCI, NVMe, xHCI (re-enumeration), e1000e, HDA, virtio-blk, virtio-net, display, PS/2 | implemented+tested (QEMU models) | `s3-100-cycles-devices`: each hook 100 suspends + 100 resumes, 0 errors; USB keyboard and stick re-enumerated 200 times; virtio-net in `s3-virtio-net`; display and PS/2 in `s3-desktop-entry-points` |
| mixer and user-space suspend notification | implemented+tested (QEMU) | `/dev/power` `suspend`/`resume cycle=N`; mixer saw 100/100 of each; display server drops held keys and repaints (`@@DISPLAY_RESUMED`) |
| Sleep in Settings, the Terminal and the Aurora menu; `systemctl suspend`/`sleep` | implemented+tested (QEMU) | `s3-desktop-entry-points`: all four suspended and resumed; screen pixel-identical outside the Terminal |
| battery `_BIF`/`_BIX`/`_BST`, AC `_PSR`, lid `_LID`, status in the menu bar | implemented+tested (QEMU + test SSDT) | `battery-lid-button`: 80 % charging -> 75 % idle -> AC offline -> discharging, each an event and a menu-bar update; host `acpi_power` |
| lid and power-button events to user space; policies | implemented+tested (QEMU) | `battery-lid-button`: lid close suspended (lid=suspend), lid open reported after wake; QMP `system_powerdown` with button=suspend suspended; default poweroff in `make smp` `power-button` |
| GPE -> method -> Notify | implemented+tested (QEMU) | `gpe-notify`: PCI hot-plug GPE 1 ran the DSDT's `_E01`, its Notify reached `/dev/power` |
| backlight `_BCM` | implemented+tested (QEMU + test SSDT) | `battery-lid-button`: `_BCM(40)` read back through `_BQC`. QEMU's display has no backlight: no-op there, as asked |
| CPU idle: MWAIT, HLT fallback | implemented+tested (QEMU) | `idle-residency`: HLT by default (hypervisor), MWAIT with `-cpu max,+monitor idle=mwait` at -smp 1 |
| frequency: HWP, CPPC, `_PSS`/`_PCT` | `_PSS`/`_PCT` implemented+tested (QEMU + SSDT); HWP and CPPC implemented, **not run** | `battery-lid-button`: P2 written through `_PCT`'s I/O register, host read back 0x0c; QEMU's CPUs report no HWP/CPPC/EIST (detected and logged) |
| fuzzing: AML interpreter and ACPI table parsers | implemented+tested (host, libFuzzer) | see the fuzzing table |

### Idle (QEMU TCG; watts need hardware)

Measured by `idle-residency` (`powertest idle 20` on an idle desktop: idle
time from the TSC, wall time from the HPET; "wakeups" are idle-loop entries,
i.e. interrupts that ended an idle period), final run, QEMU TCG on a loaded
16-core Windows host:

| Config | CPU | Idle residency | Wakeups/s |
|---|---|---|---|
| -smp 1, HLT (default; hypervisor present) | cpu0 | 100.0 % | 361.2 |
| -smp 1, MWAIT (`-cpu max,+monitor`, `idle=mwait`) | cpu0 | 100.0 % | 279.3 |
| -smp 4, HLT | cpu0 | 99.9 % | 154.8 |
| -smp 4, HLT | cpu1 | 99.9 % | 112.5 |
| -smp 4, HLT | cpu2 | 99.9 % | 116.2 |
| -smp 4, HLT | cpu3 | 99.9 % | 119.6 |

The floor is the periodic tick: every CPU takes the 250 Hz LAPIC timer and
CPU 0 also the 250 Hz PIT that drives `time_ms` (D-0.8-9); there is no
tickless idle. Residency rounds to 100 % because TCG executes the tick
handlers in microseconds. **Power draw in watts: needs hardware** (and the
1.0 baseline comparison with it).

### Fuzzing

`tools/fuzz_power.py` (libFuzzer + ASan + UBSan, LLVM 23 on the host):

| Run | Target | Executions | Result |
|---|---|---|---|
| 1 (600 s requested) | aml | 192 | F-1.4-2 (uACPI PkgLength past the code) |
| 1 (600 s) | acpitab | 2,833 | F-1.4-1 (RSDP extended checksum length, 0.5 code) |
| 2 (600 s, after the fixes) | aml | 97,411 | F-1.4-3 (uACPI Extended Interrupt count) |
| 2 (600 s) | acpitab | 11,970,697 | no finding |
| 4 (600 s, all fixes) | aml | 81,805 | no finding |
| ci (corpus replay, final code) | both | 636 + 154 inputs | no finding |

Each finding is a regression seed in `tools/fuzz/corpus/`; F-1.4-2 and
F-1.4-3 are fixed in the pinned uACPI by `tools/patches/uacpi-6.1.1.py`
(D-1.4-9), F-1.4-1 in `kernel/drivers/acpi_tables.c`. The corpora were
minimized with libFuzzer's `-merge=1`. The AML target is slow (about 140
executions/s: every input builds and tears down a namespace).

### Real-laptop acceptance tests

| Roadmap acceptance test | Status |
|---|---|
| 100 consecutive suspend/resume cycles with no failure, then network, USB and audio work | **not run (no hardware)**; QEMU analogue passed at -smp 1 and -smp 4 (`s3-100-cycles-devices`) |
| Idle power draw measured and recorded against the 1.0 baseline | **not run (no hardware)**: QEMU has no power model; residency and wakeups recorded above instead |
| Battery, lid, power button and backlight on the laptop | **not run (no hardware)**; no embedded-controller driver yet (D-1.4-8) |

### Final run of 1.4

Code commit 37533d9 (later commits: documentation only), 2026-11-07,
QEMU 11.1.0 TCG on the Windows 11 host, which ran 6+ other QEMU guests at
the same time. Each guest suite ran at `-smp 1` and at `-smp 4`.

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| `make test` (host) | 15/15 suites, 0 failures (new: `acpi_power`, 58 checks) | - |
| `make check` | 27/27 | - |
| `make smoke` | 5/5 | 5/5 |
| `make integration` | 23/23 | 23/23 |
| `make desktop` | 10/10 | 10/10 |
| `make storage` | 5/5 | 5/5 |
| `make network` | 9/9 | 9/9 |
| `make posix` | 9/10: `fork-1000` FAIL | 9/10: `fork-1000` FAIL |
| `make smp` | 8/8 | 8/8 |
| `make hardware` | 12/12 | 11/12: `hda-wav-playback` FAIL (see below) |
| `make power` (new) | 7/7 (100/100 S3 cycles, median 0.31 s, max 0.39 s) | 7/7 (100/100 S3 cycles, median 0.45 s, max 0.94 s) |
| `make fuzz-power` (ci replay) | ok, both targets | - |

**`fork-1000`** (both configurations): `forktest 1000` reported free pages
before 119213 / after 119212 (-smp 1) and 119165 / 119163 (-smp 4), so the
suite's "baseline restored" line never came. **It also happens on 0.8**:
the same probe (`forktest 300` x3, then `forktest 1000` x2 through autorun)
on a `roadmap-0.8` build printed "1000 cycles, free pages before 55197
after 55196 (LEAK)" for the first 1000-cycle run and a clean second run.
The unmodified `roadmap-0.8` posix suite, re-run on the same host the same
day (`-smp 1`), also ended 9/10 with the same `fork-1000` timeout (the other
nine passed). It passed 10/10 in the 0.8 final run, so whether the first
1000-cycle run comes back exactly to its baseline varies between runs on
0.8 too; the cause was not found and is not fixed on this branch.

**`hda-wav-playback` at -smp 4**: "50 % volume: 22982 of 48000 frames
exact". It passed at -smp 1 in this run and at -smp 4 in the previous full
chain on the 1.4 code; it ran while a second posix suite (the 0.8
comparison) loaded the host. Re-run alone afterwards at -smp 4 on the
same build: PASS (48000 frames at 100 % and 50 % bit-exact, 53 interrupts).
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
| SSH server (optional) | implemented+tested (SSH branch) | Dropbear `dropbear` with kernel password checks, see the section "SSH server" (`make ssh`, D-SSH-1..11) |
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
| posix | 10/10 (fork-1000: 118760 -> 118760) | 10/10 (118709 -> 118709) |
| smp | 7/8, then 8/8 on a rerun of the suite (below) | 8/8 |
| hardware | 12/12 | 12/12 |
| storage2 (1.7) | 8/8 | 8/8 |
| **users (1.3)** | **4/4** | **4/4** |
| upgrade (1.0e) | 3/3 | 3/3 |
| guide (1.0f) | 2/2 | 2/2 |

smp at -smp 1: in the first run `boot-smp-2` timed out waiting for the
Terminal to echo `cpus` (the scenario presses Enter for Welcome right
at `AURORA_DESKTOP_READY` and opens the Terminal; the log of that boot
was overwritten by a later scenario, so the cause is not confirmed).
Three standalone runs of `boot-smp-2` and a rerun of the whole suite
passed (8/8). The same Welcome-versus-Terminal focus race is documented
in `interaction_test.py`'s reboot scenario; 1.3 adds one system call
(the login policy) before Welcome starts. Recorded as intermittent.
The known posix `fork-1000` flake did not occur in this run.

## On-screen keyboard (branch `feature-osk`)

Setup with a pointing device only (D-OSK-1..7, user guide 3a,
`tools/osk_test.py`, `make osk`). Every OSK guest runs with **no keyboard
device**: `-machine i8042=off` (no PS/2 controller) and a USB mouse on
xHCI as the only input; the harness's keyboard functions are disabled.
**QEMU only**; nothing ran on a real PC.

| Criterion | Status | Evidence (`make osk`, -smp 1 and -smp 4) |
|---|---|---|
| OSK in the display server, US layout with Shift/Caps/Ctrl/Alt/AltGr/Tab/Esc/arrows/Del/Enter/Backspace, number and symbol row, labels from the keymap (us-intl dead keys in the accent colour) | implemented+tested | golden images `osk-login-light.png`, `osk-session-dark.png` (checked by eye; 0 px differ in both lanes) |
| Keys are real key events (same `handle_key` path): text, Enter, Ctrl+C, Ctrl+S, sudo password, list navigation | implemented+tested | `first-account`: `install --list`, `echo > file` + `cat`, Ctrl+C kills `spin` (SIGINT), `sudo id` (uid 0, password not echoed), Notes save dialog; `resolutions`: Down/Enter in Settings' list |
| Sticky modifiers (latch, lock, release) | implemented+tested (latch: Shift, Ctrl in every scenario); lock/release by code review only | `@@OSK_MOD` events |
| Key repeat while held | implemented (the server's software repeat applies to OSK keys); **not tested** | - |
| Never takes the focus; never covers a window | implemented+tested | no `@@FOCUS` change while typing in the Terminal; every window above the OSK on the login screen, in the session, and in all 12 display modes (800x600 .. 2560x1440), key cells 32-56 px |
| Shown automatically when no keyboard was seen since boot (login, first account, session) | implemented+tested | `@@OSK_SHOW visible=1 reason=no-keyboard`; release image: OSK on its first-account screen equals the golden image, account created by clicking, OSK above the dock in the session (`release-image`) |
| Menu-bar button, Aurora menu entry, Hide button, Settings > Keyboard (Automatic/Always/Off) remembered across a restart | implemented+tested | `controls` |
| No key logging in release builds; OSK markers carry no key | implemented+tested | release `display` binary has no `KEY key=` / `OSK_TAP` strings (`first-account`); D-OSK-4 for the test-build `@@KEY` marker |
| USB-stick install with the mouse only | implemented+tested | `usb-install`: `install --list`, `sudo install --yes nvme0` (files verified), installed disk boots with `/home` on `nvme0p2` |
| Boot passphrase for encrypted `/home` without a keyboard | implemented+tested | `boot-passphrase`: kernel keypad (D-OSK-6) for `crypt=new` (passphrase + repeat) and unlock (wrong, then right) |
| USB input at the boot passphrase prompt | fixed+tested | the prompt halted with `time_sleep_ms`; the usb task never ran, so no USB key or mouse report arrived (D-OSK-6) |
| Firmware setup / boot menus, Limine's "(previous)" entry | **need a keyboard** | outside Aurora (user guide 3a) |

### Final run (commit `4e2dab1`, 2026-11-08, -smp 1 and -smp 4 side by side)

Host and image checks: `make test` 33/33 host suites passed (ASan +
UBSan; syscall reference matches); `make check` 29/29.

| Suite | -smp 1 | -smp 4 |
|---|---|---|
| `osk` (new) | 6/6 | 6/6 |
| `users` | 4/4 | 4/4 |
| `smoke` | 4/5: `boot-uefi-128M` fails (D-INT-3, open before this branch: the 9.5 MB initramfs does not boot at 128 MiB) | 4/5 (same) |
| `integration` | 23/23 | 23/23 |
| `desktop` | 10/10 | 10/10 |
| `media` | 13/14: `lowmem-128M` fails (D-INT-3) | 13/14 (same) |
| `storage` | 5/5 | 5/5 |
| `storage2` | 8/8 | 8/8 |
| `network` | 10/10 | 10/10 |
| `posix` | 11/11 | 11/11 |
| `hardware` | 12/12 | 12/12 |
| `hardening` | 9/9 | 9/9 |
| `tls` | 5/5 | 5/5 |
| `power` | 7/7 | 6/7, re-run 5/7: `s3-100-cycles-devices` (and in the re-run `s3-seabios`) had one cycle where an AP was not parked before S3 (`aps=3 parked=2`). **The base commit `d1b4b0b`, built separately, fails the same way at -smp 4 on this host (5/7, the same two scenarios)**, so it does not come from the OSK; it needs its own look (an AP park timeout under host load?) |
| `guide` | 2/2 | 2/2 |
| `network2` | 8/8 | 8/8 |
| `smp` | 8/8 | 8/8 |
| `observability` | 6/6 | 6/6 |

Not run: `stress`, `soak`, `crashcheck`, `syscall-fuzz`, the fuzzers,
`upgrade_test`, `release_test`, `repro`.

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
* **Kernel stack guard pages**: since 0.9 a self-test overflows a kernel stack into its guard page (`make hardening`); the IST guard pages are checked structurally and by a probing read, not by an actual IST overflow.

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
* Since 1.3 the desktop has a login screen and per-user sessions (test
  builds log in as root automatically); there is no set-user-ID, no screen
  lock and one session at a time (`docs/security.md`).
* Without a data disk, `/home` is in RAM and resets on restart. The apps say
  which mode is active.
* Two keyboard layouts (US, US-International). QEMU's i8042 buffers 16 bytes, so input injected
  faster than that is dropped by the emulator (the kernel's drop counters stay
  at 0).

## 0.9.0: the 0.8 + 0.9 merge

Branch `merge-0.8-0.9`: `roadmap-0.8` with `roadmap-0.9` merged in
(`--no-ff`, no rebase), version `0.9.0`. Decisions D-0.9-15..21.

### Conflicts and how they were resolved

| File | Resolution |
|---|---|
| `kernel/core/log.c` | `klog_raw` keeps 0.9's serial-stall report and 0.8's pstore mirror |
| `kernel/core/main.c` | both include sets; 0.9 `random_init`/`harden_report`/`virtio_rng_init` and 0.8 `hpet_init`/`sysnodes_init`/`hw_init_storage`, in that order |
| `tools/aurora_env.py` | 0.9 CPU flags + virtio-rng; 0.8's optional boot image |
| `tools/qemu_harness.py` | 0.8's `Guest(boot_disk=...)`, both `extra` users |
| `tools/build.py` | `VERSION = "0.9.0"`; host-test sources from both |
| `Makefile` | union of the targets |
| Docs (`STATUS.md`, `decisions.md`, `roadmap.md`, `testing.md`, `DEPENDENCIES.md`) | both sides kept; 0.9 had rewritten `decisions.md` and `testing.md` with CRLF, merged after normalizing to LF |
| Not a textual conflict, but did not link | 0.9's `kernel/lib/usbhid.c` stub and 0.8's `hid_parse.c` both defined `hid_parse`: the stub is removed, its fuzz target runs 0.8's parser (D-0.9-15). The `net` fuzz target needed stubs for 0.8's `e1000e_init`/`netlog_*` |

### 0.8 drivers under the 0.9 protections

| Item | Result |
|---|---|
| User memory (SMAP) | Audit of every 0.8 file for user-pointer use: all device-node I/O goes through `dev8_read`/`dev8_write` (a kernel bounce buffer, then `copy_to_user`/`copy_from_user`, which use the `uaccess_*` helpers); the ioctls (`AURORA_BLK_GETINFO`, `AURORA_AUDIO_GETINFO`) build a kernel struct and `copy_to_user` it; `/dev/pstore`, `/dev/hwinfo`, `/dev/disks` and the installer's `/dev/boot/*` reads fill kernel buffers. **No 0.8 code touched user memory directly, so no SMAP fix was needed**; `make check` finds `stac`/`clac` only in `uaccess_*` (7 instructions). Exercised under SMAP by `make hardware` (every guest logs `smep=1 smap=1 umip=1 wp=1 heap-debug=1 ubsan=on`) |
| DMA buffers | page-allocator pages through the HHDM: RW, NX, write-back; no heap memory is used for DMA (so heap redzones cannot split a buffer) |
| MMIO, MSI-X tables, HPET | `vmm_map_mmio`: uncached (PCD/PWT), NX, writable only on request. Fixed: the reuse lookup ran without `vmm_lock` and could hand a read-only alias to a writer |
| Framebuffer | WC when the PAT allows, else UC; NX |
| pstore region | ordinary RAM claimed at boot, RW/NX through the HHDM |
| Kernel addresses | the recovered panic report and the pstore address now go to the serial port only (`klog_serial`), not the console, the pstore ring or netlog; `/dev/pstore` stays root-only (D-0.9-18) |
| 0.8 user programs as static PIE + ASLR | `install`, `play`, `mixer`, `poweroff`, `blktest`, `stderrtest` and the rest: 64 programs ET_DYN, RELATIVE relocations only, W^X, non-exec stack (`make check`); their TLS segments are 8-aligned with sizes not a multiple of 16, i.e. the case 0.8's TLS rounding fix covers, now loaded at random bases |
| TLS layout under PIE | 0.8's rounding fix (`round_up(memsz, p_align)`) and 0.9's `AT_BASE` bias compose; checked by `stderrtest` (8-aligned), `posixtest` (16-aligned, threads) and the new `tlsalign` (64-aligned, main thread and a second thread, run twice for two load biases) in `libc-tls-regression` |
| Hardware entropy | RDSEED/RDRAND seed the CSPRNG as before; the HPET/TSC beat is mixed in with 0 credited bits (D-0.9-19) |

### Fuzz targets for the 0.8 parsers

libFuzzer + ASan + UBSan (LLVM 23.1.5), `tools/fuzz_build.py`; corpora in
`tools/fuzz/corpus/` minimized with `-merge=1`.

| Target | Code | Final run (125 s) | Finding |
|---|---|---|---|
| `hid` | `kernel/drivers/hid_parse.c` + `hid_get` on every field | 4,648,329 execs, no crash | none |
| `gpt` | `kernel/fs/gpt.c` (CRC repair flags so mutation passes the checksums) | 177,761 execs, no crash | none |
| `fat32` | `kernel/fs/fat32.c`: mount, lookup, read, mkdir, write, sync on a patched 64 MiB volume | 66,759 execs, no crash | **one, fixed**: cluster numbers from a damaged FAT/directory were followed off the volume (reads, and FAT writes, outside it); mount now validates the layout in 64 bits and every cluster number is range-checked. Regression: host `fat32` (`damaged_chain_stays_inside_volume`, `mount_checks_layout`) and `corpus/fat32/regress-fat32-cluster-off-volume` |
| `usbdesc` | new `kernel/drivers/usb_desc.c` (config, string, hub descriptors), now used by xHCI, HID and mass storage | 13,813,063 execs, no crash | none by crash; the refactor drops endpoints with number 0 / zero packet size (would alias EP0's context) |
| `wav` | new `user/bin/wav.h`, used by `play` | 14,642,081 execs, no crash | none by crash; 32-bit `sz + pad` wrap removed |
| 0.9's `elf`, `pfs`, `net`, `font` (re-run on the merged tree) | | 26.0 M / 39.6 M / 12.1 M / 26.8 M execs, no crash | none |

Earlier 150 s runs of the five new targets (after the FAT32 fix): hid 4.15 M,
gpt 0.12 M, fat32 0.91 M, usbdesc 11.3 M, wav 14.7 M executions, no crash.

### Bugs found by the merged runs (fixed, with the test that found them)

* **Page-table page lost by fork loops** (`posix fork-1000`, both CPU
  counts): task-stack page tables were created lazily and never freed; now
  made at boot (D-0.9-20).
* **HDA data loss after a long stall** (`hda-wav-playback` under load): the
  driver lost ring laps it could not see in LPIB; it now uses elapsed time.
  The same failures also contained QEMU's own drops (`hda_audio_overrun`,
  8 KiB each); the test now accounts for exactly those (D-0.9-21).
* **Typed keys repeated or lost under load** (`network` at -smp 4; one
  character lost in the -smp 8 stress): QMP `send-key` released keys late
  (the server's key repeat fired), and a starved guest let QEMU's small
  PS/2 / USB HID queues overflow. The harness now sends press+release in
  one `input-send-event` and `type_text` waits for the display server to
  log each key press before sending the next (a lost key is an error).
* **Focus races in tests**: the SMP stress accepted any `@@FOCUS` line after
  Ctrl+2/3/4 and then closed the Terminal with Ctrl+W; `input-limits` typed
  into Notes before Notes had keyboard focus. Both now wait for the right
  app's focus.
* **forktest and the kernel heap**: the heap never unmaps pages, so a higher
  heap high-water mark looked like a lost page at -smp 4; forktest now
  reports heap growth and the heap object count and accounts for them.
* **USB interrupt endpoint never re-armed after a transfer error**: now
  reset and re-armed (found while chasing one `usb-hid-no-ps2` failure at
  -smp 4; that failure's cause is not proven, see the commit).
* Minor: the mixer acknowledged an empty `P` message twice.

### Open observation

In the fifth run, with a 4-CPU syscall-fuzzer VM running beside both suite
lanes, two -smp 4 boots logged `LOCKDEP: vmm held for 224 ms` / `heap held
for 228 ms` (and 296/300 ms) right after `AURORA_BOOT_OK` (heap growth maps
pages under `heap` -> `vmm`). It did not recur in the sixth run (two lanes,
no fuzzer VM) or in any earlier run. The most likely cause is the vCPU being
descheduled by the overloaded host while holding the lock (the guest cannot
tell that apart from a long hold), as with the single `pmm` observation in
0.9; this is not proven. The validator was left strict.

### Not done

* Nothing in 0.8 or 0.9 ran on real hardware.
* The 24-hour syscall-fuzzer criterion is still not met (a 30-minute run on
  the merged kernel is below).
* The parser fuzzers ran for minutes, not hours.

## 0.9: Hardening

Built on branch `roadmap-0.9` (version `0.9.0-pre`, before the 0.8 merge).
The results in this section are that branch's own run on 2026-11-07; the
merged 0.9.0 results are the summary table at the top of this file (Windows 11 x86-64, 16 cores), QEMU 11.1.0
(TCG, `pc` machine, `-cpu qemu64,+nx,+smep,+smap,+umip,+rdrand,+rdseed`,
`virtio-rng-pci`). The test build adds the heap debug allocator and the
minimal UBSan runtime; every guest wait fails on `AURORA_PANIC`, `LOCKDEP:`
or `UBSAN:`.

### 0.9 suite results

| Suite | Command | Result |
|---|---|---|
| Host unit tests | `make test` | 13/13 suites, 7700 checks, 0 failures (adds `random`, `font`; heap-debug, static-PIE and `pfs_fsck` cases) |
| Image checks | `make check` | all pass (56 user programs static PIE ET_DYN W^X non-exec-stack; STAC/CLAC only in `uaccess_*`; kernel has the stack protector) |
| Hardening | `make hardening` | 9/9 (status, 15 self-tests, ASLR-differs, getrandom fills, W^X, getrandom blocks until seeded, F-0.9-1 regression, fork-bomb limited, OOM no-panic) |
| Crash consistency | `make crashcheck` | 1,000/1,000 cut points: fsck clean, every fsynced file intact, no cross-contamination (1054 writes, 150 fsync marks, 12 files) |
| TLS | `make tls` | local CA-signed cert accepted; expired -> `expired`, self-signed -> `not-trusted`, wrong name -> `bad-server-name` (each rejected for exactly its reason); public HTTPS fetch of example.com succeeds with full chain + name + date validation (928 bytes) |
| Host parser fuzzers | `make fuzz` | ELF, PFS, net (IPv4/UDP/TCP/DNS/DHCP), font, USB HID: libFuzzer + ASan; a first ~45 s pass found the font OOB read (fixed, gated by `font_file_ok`); then 120 s per target (ELF 21.6 M, PFS 33.3 M, net 15.8 M, font 27.3 M, USB HID 17.1 M executions) with no crash; the 849-input corpus replays clean |
| Syscall fuzzer | `make syscall-fuzz` | `-smp 4`, 4 threads: see "Syscall fuzzer" below |

The 0.1–0.7 suites were re-run on the 0.9 kernel at `-smp 1` and `-smp 4`:

| Suite | `-smp 1` | `-smp 4` |
|---|---|---|
| smoke | 5/5 | 5/5 |
| interaction | 23/23 | 23/23 |
| posix | 10/10 | 10/10 |
| desktop | 10/10 | 10/10 |
| storage | 5/5 | 5/5 |
| network | 10/10 | 10/10 |
| smp | 8/8 | 8/8 |
| hardening | 9/9 | 9/9 |

How these were reached, honestly: the first `-smp 1` pass ran at the same
time as a 1-hour syscall-fuzzer QEMU and showed 4 timeouts (interaction
`input-limits` and `reboot-resets-ramfs`, posix `rename-unlink-reboot`,
network `errors`) where the guest's serial output arrived later than the
harness waited; interaction and posix were re-run alone and passed 23/23
and 10/10. Network `errors` failed for a real reason — `fetch https://` now
runs the TLS client instead of printing "not supported" — and the test was
updated; at `-smp 4` its slirp-timeout steps needed 60 s instead of 20 s with
the slower debug kernel. ASLR and SMAP changes were absorbed (the memory-isolation
scenario now maps its own page at the peer's address; the static-PIE link
replaced the fixed 0x400000 load address).

Final run (after the 64 KiB heap-debug cap, commit `1fb3fde`): all eight
suites at `-smp 4` passed except network `internet-dns-optional` (one key
auto-repeated after a lost key-up: "nslookup exxxx..."); at `-smp 1`
interaction `input-limits` timed out once, network `dhcp` and four smp
scenarios timed out because the Welcome window took focus after the
Terminal had opened and swallowed the typed command. `network_test.py`,
`smp_test.py` and `tls_test.py` now wait for Welcome focus before dismissing
it (as posix/storage already did). Re-runs: smp 8/8 and network 10/10 at
`-smp 1`, network 10/10 at `-smp 4`, `input-limits` 3/3. That `-smp 1` smp
run also logged one `LOCKDEP: pmm held for 216 ms (cpu 1)`; every pmm
critical section is at most a bitmap scan (memsets run outside the lock), it
did not recur in the re-run or in the 120 s `-smp 8` stress, and the host
was running other QEMU instances, so it is recorded as an unexplained
single observation, most likely a descheduled vCPU. The 1-hour syscall-fuzzer
run predates the 64 KiB heap cap (the cap only shortens heap-lock holds).

### 0.9 acceptance matrix

| # | Criterion (roadmap 0.9 acceptance test) | Status | Evidence |
|---|---|---|---|
| 1 | Self-tests fault as expected: executing a data page, the kernel writing its own text, the kernel touching user memory outside the copy helpers, a kernel stack overflow hitting its guard page | implemented+tested | `make hardening` `harden-selftests` (15/15, incl. these four; the stack overflow lands in the task's guard page). Also NX stack/heap, rodata write, SMEP, canary, heap overflow/UAF/double-free, UBSan |
| 2 | Two runs of one program get different stack, heap and mmap bases | implemented+tested | `make hardening` `aslr-differs` (stack, heap, mmap and code bases all differ; PIE) |
| 3 | Syscall fuzzer: 24 hours at `-smp 4` with no panic/hang/sanitizer report, or every finding fixed with a reproducer | **partial** | 62-minute run at `-smp 4` (40.4 M calls, 0 panics, 0 UBSan, 0 lockdep, 0 stuck workers) after fixing F-0.9-1. The 24-hour criterion is **not yet met**; command: `make syscall-fuzz SECONDS=86400` (or `python tools/syscall_fuzz.py --smp 4 --seconds 86400`) |
| 4 | Each parser fuzzer runs with no new crashes | implemented+tested | `make fuzz` replays the repo corpus clean; `make fuzz-run` fuzzes. One finding (font OOB) fixed and added as a regression seed |
| 5 | Power-loss harness: 1,000 random cut points, all passing the three checks | implemented+tested | `make crashcheck`: 1,000/1,000 on virtio-blk and, since the 0.8 merge, on NVMe, each under two power-loss models (D-0.9-12, D-0.9-17) |
| 6 | `getrandom` blocks before seeding and never after | implemented+tested | `make hardening` `getrandom-blocks-until-seeded`: after the seed is forgotten (test op, CPU/virtio sources distrusted) a non-blocking call gets EAGAIN, a blocking call waited 30.5 s (-smp 1) / 13.6 s (-smp 4) for interrupt entropy, then 1000/1000 non-blocking calls succeed; at boot the pool is seeded at ~60-240 ms (RDSEED, jitter, virtio-rng), before init starts |
| 7 | HTTPS fetch from a public site succeeds; expired, self-signed and wrong-hostname certs are rejected each time | implemented+tested | `make tls`: example.com fetched over HTTPS with full validation against the shipped CA bundle; local servers with an expired, a self-signed and a wrong-name certificate each rejected for exactly that reason, and the valid local certificate accepted (D-0.9-14) |
| 8 | A non-root fork bomb hits its limit; the desktop stays responsive | implemented+tested | `make hardening` `forkbomb-limited` (EAGAIN at `RLIMIT_NPROC`; Files opens afterwards) and `oom-no-panic` |
| 9a | Monotonic and wall clocks separate; SNTP client service | implemented+tested | `make network` `sntp-wall-clock` (10/10 at -smp 1 and 4): `sntp` against a host SNTP server steps CLOCK_REALTIME to 2030-01-01 while CLOCK_MONOTONIC moves 0 ms; `sntp -d SECONDS` runs as a periodic service (init does not start it by default: no default server is reachable in the test environment) |
| 9 | Threat model written | done | `docs/threat-model.md` (trusted vs untrusted, every syscall reviewed, a gap table) |

### Meltdown / KPTI

`cpu_detect` reads the CPU's Meltdown status. On the reference CPU
(`qemu64`, vendor AuthenticAMD) it reports **not affected**, logged at boot
(`harden: … meltdown=not-affected-amd`). KPTI is not implemented; the gap
(and what it would mean on an affected CPU) is recorded in D-0.9-2 and
`docs/threat-model.md`. The 0.2 isolation claim stands unqualified on the
reference CPU.

### Crash-consistency claim

Aurora's `/home` on PFS is crash-consistent against power loss on both data
paths that exist in 0.9.0: virtio-blk (0.3) and an NVMe GPT partition
through the 0.8 block layer. For each, over 1,000 random cut points of the
recorded block-write stream (`make crashcheck`, 150 `crashgen` rounds:
1,054 writes, 606 flushes, 12 files), `pfs_fsck` is clean, every file that
was `fsync`ed before the cut is present and intact, and no file holds
another file's data. Each cut point is checked under two power-loss models:
the ordered prefix of writes, and a volatile write cache in which every
write after the last completed FLUSH survives only as a random subset in a
random order (539 unflushed writes dropped across the run). PFS's commit
(data and catalog, FLUSH, superblock, FLUSH) is what makes the second model
pass.

NVMe FLUSH/FUA (pending from 0.9e, D-0.9-12; done in the merge, D-0.9-17):
the NVMe driver issues an NVM Flush (opcode 0) for every block-layer flush;
it never uses FUA (PFS orders commits with flushes only). Every read/write
is synchronous, so all earlier writes have completed when the Flush is
submitted, which is what NVMe's Flush covers. Checked from the device's
side: QEMU's own NVMe trace (`pci_nvme_write`, `pci_nvme_flush_ns`) showed
exactly the write log's sequence, 1,054 writes and 606 FLUSH commands in
the same order; the controller reports a volatile write cache (VWC=1), and
`storage-irq-modes` checks that a raw `AURORA_BLK_FLUSH` reaches the device.
Not covered: real disks (only QEMU's NVMe and virtio-blk models), AHCI and
USB mass-storage `/home` (their flush commands exist, FLUSH CACHE and
SYNCHRONIZE CACHE, but no replay ran through them). The earlier 0.3 claim
(QEMU process kills with `cache=writeback`, and the host model of a crash
after every write) still holds.

### Syscall fuzzer

Final run (on the last fuzzer revision): `python tools/syscall_fuzz.py --smp 4
--threads 4 --seconds 3720`, fuzz kernel (test build + trace-pc coverage on
the system-call surface), `init` running `sysfuzz` with 4 worker threads.

| Measure | Value |
|---|---|
| Wall-clock duration of the QEMU run | 3,734.5 s (62.2 min), incl. ~2 min boot |
| Guest fuzzing time (guest clock; TCG runs slower than wall time) | 2,311 s |
| System calls executed | 40,421,526 |
| Distinct instrumented kernel basic blocks reached | 1,391 (growth flattened after ~20 min) |
| Kernel panics / lock-validator reports / UBSan reports | 0 / 0 / 0 |
| Workers stuck >10 s | 0 |

Earlier runs, for the record: a first 1-hour run (3,618.8 s wall) stopped
making progress after ~25 guest-seconds because all four workers ended up
blocked in legitimately blocking calls (not a kernel hang; fixed in the
fuzzer); a second 1-hour run (3,734.6 s wall, 4.5 M calls, 0 crashes)
reported an inflated coverage figure because random large reads into the
scratch buffer overwrote the fuzzer's own coverage buffer (fixed with guard
pages). Short runs before those found F-0.9-1 below.

**The 24-hour criterion is not yet met.** Command for the acceptance run:
`make syscall-fuzz SECONDS=86400` (or `python tools/syscall_fuzz.py --smp 4
--threads 4 --seconds 86400`).

Found and fixed one kernel crash, **F-0.9-1**: a use-after-free in
`local_recv` on a blocking local socket when another thread closes the fd
during the sleep (the syscall held no reference to the file across the
big-kernel-lock release; the 0.9c poison-on-free turned it into a clean GP
fault). Fixed by holding a `file_ref` across the blocking
read/write/sendmsg/recvmsg/accept path (`kernel/core/syscall.c`); recorded
in `tools/fuzz/corpus/syscall/README.md`, with a reproducer in `make hardening`
(`regress-F-0.9-1-close-while-blocked`: close an fd under a blocked reader,
20 rounds). The reproducer was checked both ways: with the fix reverted it
panics with the same GP fault; with the fix it passes 20/20.

## 1.1: Self-hosting

Branch `roadmap-1.1` (from `merge-0.8-0.9`, version string still 0.9.0).
The 1.0d reproducible-build pieces were brought in from `integration`
(803d2f2) first: `aurora_env.py` (prefix maps, `SOURCE_DATE_EPOCH`, pinned
LLVM lookup, `AURORA_BUILD_DIR`), `repro_test.py`, the FAT timestamps, and
the path-independent stamps of `build.py`/`userland.py` (commits d61367e,
941adc4, 0af5281, c69bf4a, 310fbdb; not the release/perf/1.0e/1.0f parts).
Design and procedure: [docs/self-hosting.md](docs/self-hosting.md);
decisions D-1.1-1..13.

### Acceptance

| Item | Status | Evidence |
|---|---|---|
| The kernel and full system image build on Aurora | **implemented+tested** | `tools/selfhost_test.py` (QEMU TCG `-smp 4 -m 4G`, `make -j4` on Aurora): unpack 237 MB of sources, third-party code and the toolchain into `/work` (16 s), build the host tools (abt, limine) with Aurora's clang (50 s), then the whole release build in **1068 s** (18 min, with the compiler rebuild running in a second guest beside it; 880 s alone): 99 kernel objects, newlib (991 objects), libaurora, BearSSL (277), Lua, GNU make, 68 programs, the desktop, initramfs, FAT image, `limine bios-install` |
| ... byte-identical to the host-built reproducible image | **implemented+tested** | **171/171 files identical** (SHA-256) on 17064ca: `kernel.elf` `7c1a64ae644b67cdf19e7d1ac4ef39cfafd44bbebc44950d4f3839430743a9a8`, `initramfs.img` `739470b22b46f64beff5be1595d1f084e7e0cb7f471d9d9f278af312e2ed138a`, `aurora.img` `e9faaaa9b4ed3087e2d8fc34a26e7ace111348e110e0bce903315067aeb87748`, all 68 programs and 100 user objects; the host side is `tools/build.py build --variant release` with the same `SOURCE_DATE_EPOCH=1762560000` and `AURORA_BUILD_ID=selfhost` (`build/test-results/selfhost.json`). 0 make retries, 0 compiler crashes. Earlier runs of the procedure: 169/169 three times (one before the uvm fix below, with two clang crashes that the driver's make rerun resumed) |
| Both host variants reproducible across checkouts (the 1.0d check) | **implemented+tested** | `tools/repro_test.py --copy-deps` on 17064ca: **2154 files identical, 0 differ** (release and test variants, two directories with different path lengths; 406 bookkeeping files differ only by the build path). The test variant needed D-1.1-12 (UBSan source paths, six named structs) |
| The build needs no Python | **implemented+tested** | on Aurora: GNU make + abt + clang/ld.lld/llvm-ar only. `tools/selfhost_test.py --host`: the same makefile on the Windows host, 71/71 outputs identical to `build.py` |
| Toolchain: clang + lld for Aurora, static, pinned, hash-verified | **implemented+tested** | llvm-project 23.1.5 (SHA-256 `fb50b1ea…`): clang 103 MB, ld.lld 67 MB, llvm-ar 11 MB, static PIE (`tools/toolchain.py`). The host compiler is the same source (D-1.1-2); its user-program output equalled the official LLVM 23.1.5 build's byte for byte (identical initramfs) |
| make and the tools the build needs | **implemented+tested** | GNU make 4.4.1 (GPG-verified), `tar`, `abt`; zlib 1.3.1 |
| Version control on the machine | **implemented+tested** | `tools/vcs_test.py`: **21/21** — clone over smart HTTP from `git http-backend` (a delta pack: 3 commits, 5 files), log/status/diff, commit on Aurora, a fresh repository with 2 commits; the host's git: `fsck --strict` clean on both, history, authors, dates, content and modes as the guest wrote them |
| A compiler built on the OS rebuilds itself to an identical binary | **implemented+tested** | `make selfhost-clang` (`tools/selfhost_test.py --compiler --sample 0`, QEMU TCG `-smp 4 -m 4G`, `make -j4`): on Aurora, the clang from the toolchain package (the host's cross build) compiled all 2,452 objects of `bin/clang`'s closure, made its 97 libraries and linked it with ld.lld. **`bin/clang` built on Aurora: SHA-256 `1a2d350011ef07050a30dce10302b24b7bfa5b0716d1a1e294f0cbe0b1d0129e`, byte-identical to the clang that built it**; 2,452/2,452 objects and 97/97 libraries identical to the host's; the rebuilt `llvm-tblgen` (`959392c5…`) identical and its `IntrinsicEnums.inc` identical. Time on Aurora: 6 h 40 min (llvm-tblgen 1,176 s, the rest of clang 22,771 s, the last archive and the link 10 s). One run plus a resume, see below |

### After the merge into the integration line (branch a12-buildmk)

`tools/selfhost/build.mk` was brought up to the integration's release build
(uACPI, Dropbear, HarfBuzz, the 1.6 desktop, Bluetooth, the updater,
stripped programs, firmware), commit 9156ada on 19adcdc. Results:

| Check | Result |
|---|---|
| `selfhost_test.py --host` (build.mk on the Windows host) | **112/112 identical** (kernel, initramfs, image, 109 programs); build.py 61-101 s, build.mk 72-87 s at `-j8` |
| `selfhost_test.py` (Aurora, QEMU TCG `-smp 4 -m 4G`, `make -j4`) | **285/285 identical**: `kernel.elf` `d3ea833f36d95f0bd62d9a2c4c16611087876904db1b33d7a16c552c9dabcff5`, `initramfs.img` `ebaa2fc1b468d2396fd53bddaeaa9362eded903eb1cc79ff81ecd65130456238`, `aurora.img` `149e9e3840162424a7584138b57da8b323822da1956389d401d470addc905f42`, 109 programs, 173 user objects. Build on Aurora **1822 s** (30 min; tools 40 s before it); 0 make retries, 0 compiler crashes |

Not built on Aurora (shipped from the host, see
[docs/self-hosting.md](docs/self-hosting.md)): the unhinted DejaVu fonts
and the CJK subset (tools/cjkfont.py), mediagen's sample media (11 files),
and libc++'s headers for HarfBuzz. The 1.1 toolchain package does not run
on the merged kernel (clang, ld.lld and llvm-ar jump to address 0 at
start); the run used it relinked against the merged sysroot
(`tools/selfhost/relink_toolchain.py`, no recompile). Not run: the clang
self-rebuild (`--compiler`) on the merged tree.

### The compiler rebuild in detail

`tools/selfhost/llvm_rebuild.py` turns the host's CMake/Ninja build of the
Aurora toolchain into a makefile with the same compile, archive and link
commands (D-1.1-9). What was shipped from the host: the pinned
llvm-project sources, the headers the compiles read (from Ninja's
dependency log), the TableGen and CMake-configured headers (CMake and the
TableGen runs are not repeated on Aurora, except the one regeneration
check), and the sysroot (newlib, libaurora, libc++). Everything else, every
object, precompiled header, library and program, was built on Aurora.

Runs (all on the final kernel, 17064ca):

1. **Run A** (02:17–08:58): llvm-tblgen compiled, linked and
   identical; IntrinsicEnums.inc identical; all 2,452 objects built and
   identical (one compare first showed `host: None`: the harness could not
   read a host path longer than Windows' MAX_PATH; fixed, same hash
   `e196b951…`); 96 of 97 libraries built and identical. One archive failed:
   llvm-ar writes `<archive>.temp-archive-XXXXXXX.a`, and for
   `libclangScalableStaticAnalysisSourceTransformation.a` that name is
   longer than Aurora's 63-character file names. The makefile now makes
   every archive under a short name and renames it (same bytes).
2. **Run B** (`--resume` of run A's exported disk, 1 min): the objects and
   libraries of run A go back into the build tree; make built the missing
   archive and linked `bin/clang` (ld.lld on Aurora). Result as in the
   table.

Kernel memory during run A (`free -w 1800`): the heap mapped 17 MiB at the
start and 35 MiB at the end (limit 2 × 96 MiB) with ~3–6 MiB in use; free
RAM never below ~1.2 GiB of 4 GiB. Earlier attempts and what they found: a
120-object sample (391/391 objects identical; llvm-tblgen's link needed the
sysroot libraries); a full run that stopped after 4.3 hours on the heap
fragmentation bug below; one header not shipped because the host's Ninja
had not read that compile's depfile (`llvm_rebuild` now reads the `.d`
file).

### Kernel limits changed

| Limit | Before | 1.1 |
|---|---|---|
| Large work trees | `/home` PFS: 64 KiB/file, 512 entries; `/tmp`: 2 MiB total | new `/work`: page-backed, files up to the VFS's 32-bit size, no entry limit (memory-bound) |
| File name characters | `[A-Za-z0-9._-]` | `[A-Za-z0-9._+-]` |
| Executable image | 8 MiB (copied into the kernel heap), ELF 16 MiB | 1 GiB, read in place or through a kernel view of /work pages; read-only segments of /work programs shared from the file's pages |
| Regions per address space | 64 | grows on demand, 8192 |
| One argv/envp string | 4 KiB | 128 KiB (`AURORA_ARG_MAX`) |
| Kernel heap | one heap, ≤ 96 MiB | blocks ≥ 32 KiB from a second heap with its own limit (D-1.1-13) |
| Memory | (no limit added) | guest runs at `-m 4G` |

No new system calls (the 280–299 range is unused): everything the ports
needed was library code (D-1.1-10) or existing calls.

### Bugs found by the self-hosted build (fixed)

* **Kernel heap fragmentation: ENOMEM on every exec after ~4 hours**
  (`17064ca`, D-1.1-13). The first full clang rebuild stopped after 1,278
  of clang's objects: exec's two 128 KiB argument buffers, freed into the
  allocator's LIFO first-fit list, were split by the next small long-lived
  allocation, so the heap mapped new space every few execs with ~3 MiB in
  use until it reached its 96 MiB limit; from then on nothing could be
  started (not even `echo`). Measured with the new `free -w` while
  compiling clang's Sema library on Aurora: +2.2 MiB mapped per ~150
  compiles before, +0.6 MiB after giving blocks of 32 KiB and more their own
  heap.
* **uvm: lost writes after brk shrank and grew** (`d68e2f4`). `release_range()`
  left cleared PTEs unflushed and unreleased when its range ended in absent
  page tables. Found as clang crashing in newlib's `free()` about once per
  700 compiles (`image+3e123d4`/`3e125be`/`3e123d8`, all in `_free_r`
  unlinking a zeroed chunk). After the fix: full builds with no crash and
  no retry.
* `sh` did not join backslash-newline continuations (make passes them).
* One argument string was limited to 4 KiB (a 99-object link line).
* clang could not find `ld.lld`: `dladdr` reported nothing; it now returns
  the program path from argv[0].
* The test variant was not reproducible across checkouts (UBSan source
  paths and anonymous type names; D-1.1-12).
* Precaution, not root-caused: one `ld.lld` link hung once (multi-threaded
  linking) before the uvm fix; links run with `--threads=1` (identical
  output). Not seen since.

### Not done in 1.1

* `/work` is not persistent; large repositories in `/home` wait for PFS
  format 3 (1.7).
* git: no branches, merge, fetch, push or HTTPS; clone stores loose objects.
* make: no jobserver; one-second timestamps. `sh` script lines are limited
  to 1023 characters.
* The toolchain is a separate 200 MB package, not part of the boot image.
* The test variant (UBSan, heap debug) is not built by `build.mk`; only
  the release variant is compared on Aurora.
* CMake does not run on Aurora: the compiler rebuild uses a makefile
  generated from the host's Ninja build, and TableGen/configuration headers
  generated on the host.

### Regression suites on the final kernel (17064ca)

| Suite | `-smp 1` | `-smp 4` |
|---|---|---|
| host unit tests (`make test`) | 17/17 suites | (host) |
| `make check` | 29/29 | (host) |
| smoke | 5/5 | 5/5 |
| interaction | 23/23 | 23/23 |
| posix | 10/10 | 10/10 |
| desktop | 10/10 | 10/10 |
| storage | 5/5 | 5/5 |
| network | 10/10 | 10/10 |
| smp | 8/8 | 8/8 |
| hardening | 9/9 | 9/9 |
| hardware | 12/12 | 12/12 |
| tls | 5/5 | 5/5 |
| crashcheck virtio (1,000 cuts × 2 models) | pass | pass |
| crashcheck nvme (1,000 cuts × 2 models) | pass | pass |
| selfhost / selfhost-host / vcs / repro | 171/171 / 71/71 / 21/21 / 2154 identical | |

An earlier `-smp 4` lane (before the struct renames) had posix 9/10:
`fork-1000` timed out at 993/1000 while the host ran other QEMU jobs; it
passed on rerun and in the final lane.
