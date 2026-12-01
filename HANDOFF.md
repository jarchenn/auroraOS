# Handoff

## Integration final (pre-pause) — branch `integration-final` (restart here)

Integration 2.0 + `roadmap-ssh` + `roadmap-2.4` + `roadmap-1.2` (with 1.1
self-hosting), merged in that order. Decisions D-INT-10..13; evidence
STATUS.md "Integration final (pre-pause)": 70/70 suite runs at -smp 1 and 4
after fixes (35 suites each), syscall fuzz 1,500 s at each CPU count with
0 findings, selfhost on Aurora 340/340 identical, host tests 48/48,
`selfhost --host` 136/136, ports (host) 27/27. Not pushed, not merged.

**To restart:**

* `make deps` (or `python tools/fetch_deps.py`) re-extracts sources whose
  patch set changed (Dropbear's SSH patches); `python tools/ports.py fetch`
  gets the ports' distfiles.
* `build/host-llvm` (the pinned LLVM 23.1.5 built by `tools/toolchain.py
  host-llvm`, 1.1) is preferred by `aurora_env._llvm` when present and is
  required by `selfhost_test.py --host`; it has no zlib (D-INT-10).
* `build/toolchain/package` is the relinked toolchain the selfhost and
  ports-guest tests use; `build/toolchain/package-1.1` is the original
  1.1 package, which cannot run on any 1.x kernel (pre-freeze sysroot,
  D-INT-12). Rebuild or relink (`tools/selfhost/relink_toolchain.py`)
  against a current sysroot.
* Suites added since Integration 2.0: `make ssh`, `make desktop24`,
  `make dynlink`, `make ports` (host), `make ports-guest`,
  `make selfhost` / `selfhost-host`.

**Rules a future merge must keep:**

* Anything new in the release image must also be built by
  `tools/selfhost/build.mk` (and new third-party inputs listed in
  `selfhost_test.py` THIRD_PARTY), or `make selfhost` fails (D-INT-11).
  Symbol files come from `abt syms` in both builds.
* A process that starts others (supervisors) gives them default signal
  actions (2.4); init still does not for its own services.
* The test kernel + initramfs must fit three times into the 64 MiB ESP
  (build.py stops otherwise); the margin is about 0.4 MB a generation.
* Nothing may claim a user-driven device during S3 (`suspending` in
  `kernel/core/udrv.c`).
* Commit with LF line endings (1.2 had committed 18 files with CRLF).

**Open:** crashcheck-virtio -smp 4's single timeout from Integration 2.0
did not recur (passed here) and is not root-caused; the clang
self-rebuild (6 h), `release_test.py` (signing key) and the soaks were not
run; Dropbear stays in the base system, not a port (D-INT-13).

## Integration 2.0 — branch `integration-2.0` (1.0 rc2 + 2.0b + 2.0c on `integration` 7ae194a)

Merged `roadmap-1.0-freeze` (b874ef8) then `roadmap-2.0c` with 2.0b
(a8ccbb5). Decision D-INT-9; evidence STATUS.md "Integration 2.0" (62/62
suite runs at -smp 1 and 4 after fixes, syscall fuzz 1500 s at each CPU
count with 0 findings, pinned 1.0 binaries pass conformance on ABI 1.3).

* **Driver default is per device now:** NVMe -> `nvmed` (unless
  `drivers=kernel`); virtio-net -> in-kernel unless `netdrv=user`. The
  2.0c text below that says "NVMe and virtio-net run as processes by
  default" describes the branch before this merge. `make drivers` passes
  `netdrv=user` itself. Suites that inspect the in-kernel NVMe driver's
  counters must boot with `drivers=kernel` (hardware storage-irq-modes does).
* **ABI minor 3.** A new structure: run `abi_freeze.py --holes` (only
  `aurora_dirent` may appear); new calls also need an `abitest` group or
  conformance `abi-current` fails on "calls never issued".
* **Open:** one crashcheck-virtio -smp 4 timeout in the matrix (146/150
  crashgen rounds in 300 s), not reproduced in 6 re-runs, not root-caused.
  Not run here: release_test (signing key), soak.

## 2.0c (user-space drivers) — branch `roadmap-2.0c`, built on `roadmap-2.0b`

NVMe and virtio-net run as processes by default (`nvmed`, `vnetd` in
`user/drv/`), started and restarted by the supervisor `drvsup`, which init
starts. The kernel side is `kernel/core/udrv.c` (devices, claim/revoke,
the block and network clients of the ring, fallback, `/dev/drivers`),
`kernel/core/drv_ring.c` (the portable request ring with replay), the BKL
gate in `kernel/core/spinlock.c` + the scheduler filter, real MMIO handles
(`shm_obj.devmem`, uncached, `PTE_DEV`), forwarded MSI-X vectors, a DMA
domain per driver process. Calls 311-315 (ABI 1.3). Design:
`docs/drivers.md`; decisions D-2.0c-1..12; 2.0e list:
`docs/abi/deprecations.md`; evidence, suite matrix and performance:
STATUS.md 2.0c. `make drivers` (8 scenarios at -smp 1 plus the perf
comparison; 8 at -smp 4); `make test` gains host suites `drvring`,
`drvpolicy`; `make fuzz` gains target `drvring`. Default `drivers=user`;
`drivers=kernel` keeps everything in the kernel. btd stays on
`/dev/usbraw` (D-2.0c-10).

**For 2.0e (compatibility):** nothing removed or changed for 1.x programs
(deprecations.md "From 2.0c"). The pinned 1.0 binaries were not re-run
here (`make conformance` not in this slice's list).

**Merge notes:**

- **sys_poll** now registers its wait object before checking (a wake-up
  on another CPU was lost before; IRQ handles made it visible).
- **BKL users.** `bkl_lock()` now increments the depth *after* taking the
  lock and may sleep at the gate when the depth was 0; `bkl_reacquire` too.
  Code that takes the BKL with interrupts off or holding a spinlock at depth
  0 (none today) would now be able to sleep there. `can_run_here()` calls
  `bkl_may_run()`; a merge touching the scheduler's pick must keep it.
- **Any new block request path** that waits for something a process does
  must go through `ub_io` (the gate); a new client of a user-driven device
  that can wait under the BKL needs the gate too.
- **A new in-kernel driver offered to user space** calls
  `udrv_register_blk/net` after its probe with a `rebind` (its S3 resume
  path) and, for block devices, optionally `panic_takeover`.
- `struct hdev` lost `dom` (now `bind->dom`) and gained `claim`, `priv`,
  `bind`; `struct hirq` gained `unmask/ctx/index`; `struct file` gained
  `bound`; `struct shm_obj` gained `devmem`; `struct task` gained
  `bkl_parked`; `struct process` gained `drv_gate`; `struct udrv_kops` is
  new. `net_set_device()` (stack.c) swaps the stack's NIC.
- **1.x syscall table merges:** rows for SYS_DEVICE_RING/PIO/CTL in
  `sys_table` (`kernel/core/handle.c`) and in `syscall_rights_table`.
  `AURORA_ABI_MINOR` is 3 here.
- **Suites that use NVMe or virtio-net** now run through the user-space
  drivers; a test that needs the in-kernel path passes `drivers=kernel`
  on the command line (`hwimage.build(cmdline=...)`).
- init gained a third service (`drvsup`); the 2.1 merge note about moving
  btd under the supervisor is answered by D-2.0c-10 (not moved).

**Known cost:** vnetd's TCP receive throughput is a twentieth of the
in-kernel driver's in the same boot (STATUS.md 2.0c table), so
`network2`'s `tcp-throughput` gate fails with the default `drivers=user`;
NVMe raw throughput halves. An interrupt-driven receive path (modern
virtio with MSI-X) is the next step; until then a release could default
the NIC to the kernel driver.

**What 2.0e / later needs:** a device handle for USB interfaces once xHCI
is in user space; MSI-X table pages kept out of the driver's BAR mapping
(D-2.0c-11); confining virtio-net DMA needs a modern (non-legacy) virtio
driver that negotiates ACCESS_PLATFORM; e1000e, AHCI, virtio-blk and HDA are
still in the kernel; the gate pauses the system while a disk driver
restarts (a VFS/PFS lock of their own would remove that).

## 2.0b (capability handles) — branch `roadmap-2.0b`, built on `integration-1.6-1.8`

Every descriptor-table entry is now a capability handle: object + rights
bits (READ, WRITE, MAP, CONTROL, DUP, TRANSFER) + a random 22-bit tag.
Entries are named by their slot (POSIX descriptor) or a tagged handle value,
accepted by every call that takes a descriptor; forged, foreign and stale
values fail with EBADF. Rights only shrink (dup, reduce, IPC passing with
masks, spawn inheritance, derived device handles) and are checked from one
table (`kernel/core/handle.c`) by the dispatcher and by the 2.0d ring's
`prepare()`. New calls 300-310 (ABI 1.2), device/MMIO/IRQ/DMA handles on
the test-only `capstub` device, and the 1.3 sandbox rebuilt on handles
(`SYS_HANDLE_SANDBOX`; the `sandbox` tool now leaves the program only 0-2
and `--keep FD`). Design: `docs/capabilities.md`; decisions D-2.0b-1..11;
deprecations for 2.0e: `docs/abi/deprecations.md`; evidence and the suite
matrix: STATUS.md 2.0b. `make caps` (7 scenarios, -smp 1 and 4); `make
test` gains host suite `handle`; `make fuzz` gains target `handle`.

**For 2.0c (user-space drivers):**

- A driver process gets a device handle (`SYS_DEVICE_OPEN`, root, unsandboxed
  — or handed one by a supervisor over a local socket) and derives MMIO
  (`SYS_DEVICE_MMIO` -> memory-region handle, mmap MAP_SHARED), IRQ
  (`SYS_DEVICE_IRQ`: read = wait + count, write = acknowledge, poll and ring
  READ work) and DMA buffers (`SYS_DEVICE_DMA`: contiguous, mapped in the
  device's own `dma_domain_create` domain; `SYS_HANDLE_INFO.dma_addr` is the
  device address; unmapped with IOTLB invalidation when the last handle and
  mapping go). Calls 311-319 are reserved for what 2.0c adds (e.g. revoke,
  map a user buffer for DMA, set a fault handler).
- To offer a real PCI device: add a `struct hdev` to `find_device()` in
  `kernel/core/hdev.c` with (1) MMIO regions as memory-region objects over
  the BAR's physical pages — today `struct shm_obj` owns RAM pages and
  `shm_put` frees them; device memory needs a flag so the pages are not
  freed and the user mapping is uncached (`mm_map_shared` maps write-back);
  (2) `hirq_raise()` called from the device's interrupt handler — it is
  task-context only today (it wakes sleepers and `file_poll_wake`), so add
  an IRQ-safe path (count + deferred wake) and line masking until the
  write that acknowledges; (3) `dma_domain_attach(dev->dom, pci_dev)` after
  unbinding the kernel driver; (4) the supervisor revoking a crashed
  driver's handles: closing the driver's table (process exit) already drops
  MMIO/IRQ/DMA references and unmaps DMA grants.
- capstub stays test-only (`#ifdef AURORA_TEST`); its "DMA" models a device
  through `dma_lookup`, which is also what the 2.0c malicious-driver test
  can use to show a fault.

**For 2.0e (compatibility):** 2.0b removed nothing and every 1.x way of
creating a descriptor gives full default rights, so 1.x binaries cannot
observe a difference (`make conformance` runs the pinned 1.0 binaries:
see STATUS). What 2.0b supersedes (`AURORA_SB_APPLY` path grants that keep
every descriptor; `aurora_msg` passing) is in `docs/abi/deprecations.md`
with what 2.0e must keep doing.

**Merge notes for the integration branch:**

- **Never write `p->fds[i].f` directly.** Entries need rights and a tag:
  use `proc_fd_install` (default rights of the object), `proc_fd_install_r`
  (explicit rights; received/duplicated handles) or `proc_fd_place`
  (dup3-style into a given slot). Code that looks a descriptor up keeps
  using `proc_fd_get` (it decodes handle values); code that needs a right
  uses `proc_handle_get(p, fd, rights, &err)`. Index the table only with
  the slot `proc_fd_slot()` returns, never with the user's value (it may be
  a handle value).
- **A new descriptor-taking system call** gets a row in `sys_table`
  (`kernel/core/handle.c`) and in the host test `syscall_rights_table`; a
  new ring opcode a case in `handle_aio_rights`. 1.1's calls 280-299 (not
  in this base) need rows if they take descriptors.
- `local_send`/`local_recv` gained parameters (masks; rights out, handle
  values); `struct vma` gained `deny`; `struct shm_obj` gained `hflags`,
  `dma_addr`, `release`, `priv`; `struct file` gained `hdev`, `hirq`; file
  kinds `FK_DEVICE`, `FK_IRQ`.
- `AURORA_ABI_MINOR` is 2 here; if another branch also raised it, take the
  larger and keep both comments. The 1.1 table (`tests/abi/abi-1.1.h`) was
  never written on this base; `abi_freeze.py --check` lists the additions.
- `sys_sandbox` was split (`sandbox_enter`); a merge touching 1.3's
  `sys_users.c` will conflict textually there only.
- The display server is unchanged; it attaches its back buffer with a
  handle that must have MAP and READ (always true today).

## SSH server (Dropbear) — branch `roadmap-ssh`, built on `integration` at 7ae194a

Aurora runs an SSH server: Dropbear 2026.94 (the release 1.5 already
pinned for the client; SHA-256 `e098034a843699200c8c977a991fff73159735bf795d5f72ef672c41a6b1ae81`,
the newest in the release SHA256SUM on 2026-11-30), built by
`tools/dropbear_port.py` into `/system/bin/dropbear` and `scp` next to
`dbclient`/`dropbearkey`. Off by default; `systemctl enable ssh` (root)
writes `enabled yes` to `/home/.system/ssh/config` and init starts
`/system/bin/sshd`, which generates the Ed25519/ECDSA host keys once
(0600, dir 0700, on the data disk) and execs `dropbear -F` with
`permit_root_login` (default `no`), `port`, `password_authentication`.
Passwords go to the kernel (`SYS_AUTH` login: Argon2id, back-off, audit),
public keys via `~/.ssh/authorized_keys`; each connection drops to the
user after authentication (DROP_PRIVS). Design and limits: `docs/ssh.md`;
decisions D-SSH-1..11; tests `make ssh` (`tools/ssh_test.py`, 15 cases,
host OpenSSH + paramiko from network2's venv); evidence: STATUS.md "SSH
server". No new system call.

Changes outside the port: `kernel/net/tcp.c` (`tcp_bind`: an IPv6-only
listener no longer blocks the IPv4 bind on the same port, D-SSH-9);
`user/bin/init.c` (third supervised service, SIGUSR1 re-reads the
setting, SIGUSR2 restarts, a stopped service is not restarted);
`user/bin/systemctl.c` (`enable|disable|restart|status ssh`); new
`tty`, `stty size`, `ps`, `sshd`. Dropbear source changes live in
`tools/patches/dropbear-2026.94.py` (the repository's patch convention,
applied by `fetch_deps.py`; `make deps` re-extracts when the patch file
changes): the password check (D-SSH-3) and keeping a pty's output until it
is read (D-SSH-8).

**Merge notes:**

- **integration-2.0 (capability handles, user-space drivers, ABI-freeze
  checks):** no system call, ABI struct or ioctl was added or changed (the
  port uses existing `SYS_AUTH`, `/dev/ptmx` + `AURORA_TIOCOPENSLAVE`,
  `TIOCSCTTY`, `SYS_PROCLIST`), so the ABI-freeze check should not move.
  If 2.0 turns descriptors into capability handles, `sshpty.c` (the slave
  is a new descriptor from an ioctl on the master) and init's
  `kill(pid, SIGTERM)` of its service are the two places to look. If 2.0
  replaces init's service table with a supervisor, sshd is one more
  service with the rule "start while the config says `enabled yes`;
  re-read on request; do not restart when disabled". The `tcp_bind` fix
  is in the kernel stack; if 2.0 moves the network stack to user space,
  carry the V6ONLY conflict rule with it.
- **roadmap-1.2 (dynamic linking, ports tree):** Dropbear should become a
  port there: its `tools/fetch_deps.py` entry (version, URL, SHA-256),
  `tools/patches/dropbear-2026.94.py` and `user/ports/dropbear/`
  (config.h, localoptions.h, aurora_compat.h, aurora_port.c, sshpty.c,
  dbselftest.c) are the port's recipe; `tools/dropbear_port.py`'s object
  lists come from Dropbear's own Makefile.in files and map to a port build
  script. With shared libraries, libtomcrypt/libtommath can stay static
  inside the port (they are Dropbear's private copies). `sshd` and the
  systemctl/init parts are system integration and stay in the base system.
- **Process limits:** RLIMIT_NPROC (24 per user) caps one user at about
  12 sessions; the kernel has 64 process slots (20 sessions used 51) and
  32 TCP connections. Raising either is a separate decision.
- **1.3 sandbox:** the pre-authentication process cannot be sandboxed
  (SYS_AUTH refuses sandboxed callers); sessions are not sandboxed, like a
  desktop login (D-SSH-5).

## 2.4 (desktop and apps) — branch `roadmap-2.4`, built on `integration` at 7ae194a

The desktop gains four virtual desktops, snapping and tiling and a
notification centre (server-side, `C_NOTIFY`); file-change notifications
(`/dev/fsevents`, a device node, D-2.4-4) feed a per-session search index
(`indexd`) and a Search window; Files previews files (Space) and browses
PFS snapshots; new apps Calculator, System Monitor, Music, Code (Notes
with syntax colours) and Mail (IMAPS/SMTPS with BearSSL); Terminal tabs;
printing over IPP (`lp`, Ctrl+P); a German catalog and locale-aware
numbers and dates (`gui/i18n.h`, Settings > Language > Region); a crash
reporter (`/dev/crashlog` + `/system/symbols/*.sym`); a screen reader on
the 1.6 trees that writes text (no synthesizer). Design: docs/desktop.md
"2.4"; decisions D-2.4-1..15; evidence and the suite matrix: STATUS.md
"2.4". `make desktop24` runs `tools/desktop24_test.py` (17 scenarios, one
guest, host-side IMAPS/SMTPS and IPP test servers); `make test` gains host
suite `apps24`. **No new system call** (400-419 stay free): both kernel
interfaces are registered device nodes with text lines.

**Merge notes for the integration branch (integration-2.0: 2.0b/2.0c
handles, user-space drivers, ABI freeze checks; roadmap-1.2: dynamic linker
and ports):**

- **Protocol** (`user/gui/include/gui/proto.h`, `PROTO_MINOR` 2):
  `C_NOTIFY = 40`, `C_A11Y_WATCH = 41`, `S_A11Y_EVENT = 100` have fixed
  values (as `C_SET_OSK = 60`); messages appended by other branches after
  `C_LOGIN`/`S_LOGIN_RESULT` do not collide unless they reach 40/41 or 100.
  New structs `m_notify`, `m_a11y_event` have spare words and no holes
  (`abi_freeze.py --holes`). They are additions for the freeze check; the
  next frozen table (if any) should include them. If integration-2.0 also
  raised `PROTO_MINOR`, take the larger and list both sets of additions.
- **Kernel**: `kernel/fs/vfs.c` reports every mutation through
  `vfs_set_notify` (`note_path`/`note_node` calls next to each
  `generation++`); a VFS rework must keep a call at each change (create,
  mkdir, write, truncate, remove, rename, mount/eject `vfs_changed`).
  `kernel/core/signal.c` calls `crashlog_record()` in
  `signal_return_to_user` just before `kill_by_signal` for core signals;
  keep it where the user frame is still available. `fsevents_init()` and
  `crashlog_init()` follow `kdebug_init()` in `main.c`. If 2.0b turns
  device nodes into handles, `/dev/fsevents` and `/dev/crashlog` are two
  more dev8 nodes with per-open state (`f->dev8_priv`).
- **2.0c supervisor**: the display server now starts `indexd` and
  `crashreport` at login (as the session user) next to Welcome; they
  are per-session, not system services. `spawn_as()` resets SIGINT/
  SIGTERM/SIGHUP/SIGCHLD/SIGPIPE to SIG_DFL for apps (D-2.4-13); init
  still ignores SIGTERM for services. A supervisor that starts apps must
  do the same.
- **1.2 dynamic linker / ports**: crash records hold the main program's
  load bias only; frames in shared libraries will need the loaded-object
  list to symbolize (the reporter prints "?" for them today).
  `tools/build.py symbol_files()` makes one `.sym` per program in the
  initramfs (1.7 MB for 115 programs uncompressed); ports add more. The
  Terminal's `kill` builtin still sends SIGKILL; `/system/bin/kill` takes
  signal names.
- **Apps menu** (`app_list[]` in `user/gui/server/main.c`): new apps of
  other branches go there (program, client name); APP_OTHER apps are kept
  single-instance by client name.
- **Settings**: Language gained a Region menu (tab order: after the
  "Try it" field, so 1.6's keyboard test is unchanged); Files has a fifth
  place (Snapshots) at the end.
- **Test markers**: `@@WIN` and `@@FOCUS` append `name= desk= snap=`;
  existing regexes still match.

## 2.2 (Bluetooth audio) — branch `roadmap-2.2`, built on `roadmap-2.1`

Aurora is an A2DP source: it pairs headphones/speakers (SSP Just Works,
D-2.2-7), finds their A2DP sink and AVRCP records over SDP, sets up an
AVDTP stream (SBC 48 kHz joint stereo, bitpool ≤ 53, our own encoder
`user/bt/sbc.c`, D-2.2-3/4), streams RTP media packets paced by the HPET
clock (D-2.2-9/11), does AVRCP absolute volume both ways and the device's
buttons (D-2.2-5/8), and reconnects bonded headsets by paging them
(D-2.2-6). btd stays the controller's only owner; the mixer
(`user/bin/mixer.c`) sends it mixed PCM on its socket `system.audio` as an
"output sink" (`user/bin/audioproto.h`, D-2.2-2) and routes automatically:
headset while connected, HDA speakers otherwise (D-2.2-1). Design:
docs/bluetooth.md "Audio"; evidence and the suite matrix: STATUS.md 2.2.
`make btaudio` (9 scenarios against `ClassicAudioSink` in
`tools/btsim.py`), `make btaudio-long` (+ the 30-minute playback); `make
test` gains host suite `btaudio`; `make fuzz` gains `btavdtp`, `btavrcp`,
`btsdpsrv`. No new system call; `clock_gettime` gained clock id 5
(CLOCK_MONOTONIC_RAW = HPET/invariant TSC). Nothing ran on a real headset:
the Soundcore Motion+ / Pros3 procedure is in docs/bluetooth.md. Audio
input (HFP, microphones) is deferred (D-2.2-10).

**Merge notes for the integration branch (1.6 display/audio, 1.3 accounts, OSK):**

- **1.6 mixer.** 2.2 changed the 0.8 mixer in this tree; merge these
  pieces into 1.6's mixer rather than taking either file whole: (1) the
  output abstraction (`output()`, `out_room()`, `out_counters()`: sink >
  `/dev/audio` > null) and drains measured on the current output; (2) the
  sink messages `O o p a F v K m X` from btd and `Q q K k` for clients
  (check that 1.6 did not give these letters another meaning; the 0.8
  ones `P A V M D d S s E` are unchanged); (3) "absolute volume: do not
  scale" (`sink_absvol()`); (4) `set_master()` telling the sink; (5) the
  mixer starts unconditionally in init (also without `/dev/audio`). If
  1.6 already routes to several outputs, the Bluetooth sink is one more
  output with priority while connected. 1.6's per-app volumes, if any,
  stay in the mix step; only the master is mirrored to the headset.
- **1.6 Settings.** This tree's Settings > Bluetooth shows the sound
  output and Quieter/Louder (`bt_audio_refresh`, `bt_volume` in
  `settings.c`); with 1.6's Sound tab, move those two widgets there (they
  only need the mixer's `Q`/`M` messages) and keep the device rows
  ("headphones, connected, sound output") on the Bluetooth tab. The
  About tab's "Limitations" text changed (no golden covers it).
- **OSK `input_note_key()`.** Bluetooth *keyboards* inject through
  `/dev/inputinject` → `inject_write()` → `input_usb_event()` in
  `kernel/drivers/input_dev.c`, the same call the USB HID driver makes;
  if 1.6 hooks `input_note_key()` in `usb_hid.c` instead of in
  `input_usb_event()`, also call it from `inject_write()` for
  `AURORA_INPUT_KEY` events, so a Bluetooth keyboard counts as "keyboard
  seen". Headset buttons (AVRCP) deliberately do **not** go through
  `/dev/inputinject` (D-2.2-8): a headset must not hide the OSK.
- **1.3 accounts.** Audio bonds use the system store like input devices
  (`bt_store_scope_for()` still returns SYSTEM); per-user headsets are
  the natural first `BT_STORE_USER` users once 1.3 provides
  `bt_store_user_home()`. Volume and routing are system-wide.
- **Timekeeping.** CLOCK_MONOTONIC (PIT ticks) ran 3-4x slow under TCG
  load on the test host (D-2.2-11); 2.2 only added clock id 5 for btd and
  the mixer's null output. A later timekeeping change could base
  CLOCK_MONOTONIC on `time_ns_fine()` too; then btaudio.c can go back to
  CLOCK_MONOTONIC.
- **1.4 power / S3.** A2DP links drop over S3; after resume btd
  re-initialises (2.1) and pages the bonded headset (D-2.2-6); the mixer
  falls back to the speakers meanwhile.
- `struct bt_conn` grew (A2DP/AVRCP state, 6 L2CAP channels per link);
  `struct bt_platform` gained `audio` (NULL is allowed).

## 2.3 (signed system updates) — branch `roadmap-2.3`, built on `integration-1.6-1.8` at 750bfce

An installed system updates itself: `update check` fetches a signed feed
over HTTPS (BearSSL), verifies it with the release key built into the
system (SSHSIG, Ed25519, namespace `aurora-update-feed`), checks freshness
(serial, expiry) and anti-rollback (release number, floor); `update
download` stages the files on the ESP (`/boot/update`, HTTP Range resume);
`update install` puts the new generation on trial in the boot-state record
and installs it with the 1.0e `espb_upgrade`. The kernel counts trial
starts (`core/bootcount.c`, record in LBA 40/41 of the boot disk), restarts
on a panic or after a 900 s watchdog during a trial, and after two failed
starts flips `default_entry` to the previous system in place; the display
server's `ok` confirms a trial; Settings > About shows the state and the
rollback notice. Design: `docs/updates.md`; decisions D-2.3-1..10; evidence
in the 2.3 section of `STATUS.md`. `make update` runs `tools/update_test.py`
(local HTTPS feed server with a test CA; test keys derived from public
seeds by `tools/update_keys.py`, never the release key); `make test` gains
host suite `update`; `make fuzz` gains `feed`. No new system calls
(380-399 stay free). Nothing ran on real hardware.

**Merge notes for the integration branch:**

- `kernel/fs/espboot.c`: menus now carry `cmdline: aurora.gen=N` per
  entry and `espb_upgrade` keeps the *default* entry as the fallback
  (`struct espb_conf.def`); `espb_set_default`, `espb_next_gen` and
  `fat32_file_sector` are new. A merge that touches the menu renderer must
  keep the `cmdline:` line (boot counting depends on it).
- `kernel/core/main.c`: `bootcount_nodes(); bootcount_init();` right after
  `hw_init_storage()`; anything that moves disk probing must keep it after
  the boot disk exists. `panic.c` ends through `finish()` (restart during
  a trial); `power.c` exports `machine_reset()`.
- Display server: `boot_reached_desktop()` after `AURORA_DESKTOP_READY`; a
  1.6/2.4 notification centre should take over the rollback notice (now:
  Settings opens on About at session start).
- `tools/build.py`: `RELEASE` (from `VERSION`, `AURORA_UPDATE_RELEASE`
  overrides), `-DAURORA_RELEASE` for user programs, `update_files()` in the
  initramfs, `AURORA_TEST_BOOT_PANIC`, `USER_SHARED["update"]`. The release
  variant ships only `release/aurora-release-signing.pub`
  (`update_test.py release-trust` checks it).
- RAM and PFS files are still limited to 64 KiB; that is why downloads are
  staged on the ESP (D-2.3-8). If 1.x lifts the limit, staging can move.
- No real feed server exists; `release.py feed` makes and signs one with
  the real key (documented, never run by tests).

## 2.1 (Bluetooth: adapter and input devices) — branch `roadmap-2.1`, built on `roadmap-2.0d`

A user-space Bluetooth stack for keyboards and mice: the kernel exposes the
adapter's USB interface as `/dev/usbraw<N>` (`kernel/drivers/usb_raw.c`,
D-2.1-1) and takes input back through `/dev/inputinject` (D-2.1-2); `btd`
(`user/bt/btd.c`, supervised by init) runs the portable host stack in
`user/bt/` (HCI, L2CAP incl. LE credit-based channels, ATT/GATT + HID over
GATT, SMP with LE Secure Connections and legacy fallback, SDP, classic HID,
MediaTek MT7921 firmware download), keeps bonds in a root-only system store
(D-2.1-5), and serves `bt`, Settings > Bluetooth and the menu-bar item on
the local socket "bt". Design: `docs/bluetooth.md`; decisions D-2.1-1..10;
evidence and the suite matrix in the 2.1 section of `STATUS.md`. `make bt`
runs the CI suite against the simulated adapter (`tools/btsim.py` over
QEMU's usb-redir); `make test` gains host suites `btcrypto`, `bthost`,
`btpair`; `make fuzz` gains `bthci`, `btl2cap`, `btatt`, `btsmp`, `btsdp`,
`bthid`. `make deps` also fetches the pinned MediaTek firmware. No new
system calls (340-359 stay free). Nothing has run on radio hardware; the
manual procedure is in `docs/bluetooth.md`.

**Merge notes for the integration branch:**

- **1.3 accounts / per-user bonds:** input devices stay in the system
  store `/home/.system/bluetooth/bonds` (root 0700/0600) so they work at the
  login screen; implement `bt_store_user_home(uid)` in
  `user/bt/bondstore.c` from the account database to enable
  `BT_STORE_USER` (`<home>/.bluetooth/bonds`) for future per-user devices
  (2.2 audio), and route by `bt_store_scope_for()`. If 1.3 moves system
  state out of `/home` (e.g. a `/var`-like volume), change
  `BT_SYSTEM_STORE_DIR` only. 1.3's sandbox: btd needs `/dev/usbraw*`,
  `/dev/inputinject` (both root-only device nodes), the bond store and the
  local socket "bt"; the `bt` command and Settings only need the socket.
  `bt checkperm` uses `setuid(1000)`: adjust if 1.3 assigns uid 1000.
  The login screen gets Bluetooth keyboards for free (they feed
  `/dev/input` like USB HID).
- **2.0c driver framework:** replace `/dev/usbraw<N>` with a device handle
  for the claimed interface; btd's transport is the five callbacks in
  `btd.c` (`pf_control`, `pf_bulk_out`, `pf_reset`, the record read loop),
  and the record format (`struct aurora_usbraw_rec`) can stay. Move btd
  from init's service table (`user/bin/init.c`, `services[]`) to the 2.0c
  supervisor; btd is already restart-safe (it resets the controller and
  reloads the bonds on start). The xHCI changes (control transfers report
  the actual IN length via `usb_control_ex`; `ep->hold`; `usb_reset_device`)
  are generic and stay.
- **1.6 display / menu bar:** the item is `user/gui/server/btstatus.c`
  (non-blocking subscription, refreshed on events); 1.6's menu bar should
  call `btstatus_poll()`/`btstatus_text()` and place the text left of the
  clock. Settings gained a sixth tab (tabs are 86 px now); the desktop
  suite's golden `settings-appearance.png` was regenerated and its tab
  click arithmetic updated (`tools/desktop_test.py`).
- **1.5 net:** unaffected (no shared code). **1.4 power / S3:** the adapter
  is a USB device; after resume btd sees the node change generation (or the
  port reset) and re-initialises like after `kill-btd-recover`.
- `kernel/drivers/hid_parse.c` now accepts report IDs up to 255 (D-2.1-10);
  the USB HID driver gets that too.

## 2.0d (asynchronous I/O rings) — branch `roadmap-2.0d`, built on `roadmap-2.0a`

A submission/completion ring pair shared between a process and the kernel
(system calls 320-322; 323-329 reserved), a small ring library
(`<aurora_aio.h>`, `aring_*`), and operations read/write (at offsets or the
descriptor offset), fsync, poll, send/recv, accept, connect, timeout, nop and
cancel. Design and ABI: `docs/async-io.md`; decisions D-2.0d-1..12; evidence,
benchmarks and the suite matrix in the 2.0d section of `STATUS.md`. `make
aio` runs the acceptance suite (`tools/aio_test.py`, 9 scenarios incl.
multi-thread stress, cancel, exit/kill/exec with operations in flight and a
free-page/heap leak check, signals, garbage from user space, benchmarks);
`make test` includes the host suite `aio`; `make syscall-fuzz` drives the
ring with garbage SQEs and corrupted indexes.

Key properties: the region is kernel-owned pages mapped into the process
(the kernel uses its own mapping and never trusts a program-written index or
size); operations run in the owner's threads inside `SYS_AIO_ENTER` (no
kernel worker), tried once with `task->aio_nowait` and parked if they would
block; at most `cq_entries` in flight, overflow goes to an ordered backlog,
completions are never dropped; rings are not inherited by fork/spawn/
descriptor passing and are closed by exec.

**For 2.0b / 2.0c:** the ring is a `struct file` (`FK_AIO`) owning a `struct
aio_ring`, so a handle can name it; `sqe.fd` is resolved in one place
(`prepare()` in `kernel/core/aio.c`) — a handle flag in `sqe.flags` and a
handle-table lookup there is the whole change; SQE/params reserved fields are
checked to be zero, so they can be given meaning later. The portable queue
logic (`kernel/core/aio_ring.c`) can be reused for driver-to-client rings.

**Merge notes for the integration branch** (1.3 sandbox, 1.4 power, 1.5 net,
1.6 display, 1.7 storage, 1.8 profiling):

- **Every descriptor operation has one implementation** in
  `kernel/core/syscall.c` (`sysio_*`, declared in `core/sysio.h`), used by the
  system calls and by the ring. **1.3 sandbox:** 1.3's checks sit at open,
  stat, socket creation, local listen/connect-by-name, resolve, ping, kill
  and privileged calls; none of them is on a descriptor operation, so ring
  operations need no extra check today. If the merge adds a check to
  read/write/fsync/send/recv/accept/connect (1.3 itself adds one to
  `ftruncate`, which the ring does not offer), put it inside the matching
  `sysio_*` function, not in the dispatch `case`, and both paths get it.
  `SYS_AIO_SETUP` creates no authority (a ring only reaches descriptors the
  process already holds) and can stay allowed in a sandbox. The 1.3 diff
  touches `syscall.c` next to these cases (`SYS_FTRUNCATE`, `SYS_FCHMOD`,
  `sys_socket`, `sys_local`): expect textual conflicts only.
- **Blocking points must honour `file_nonblock(f)`** (or check
  `sched_current()->aio_nowait`). Any new place in merged code that sleeps
  waiting for data or room (1.5 sockets, 1.6 display/input, 1.7 media) must
  return `AE_AGAIN` when it is true, or a ring operation would sleep there
  with the ring's lock held. Bounded device waits (disk I/O) are fine.
- **1.5 net:** `tcp_send` has a 2.0d `aio_nowait` check; keep it if tcp.c is
  rewritten. If 1.5 adds TCP listen/accept, extend `sysio_accept` (and the
  ring's ACCEPT) to it; if it adds socket wakeups, the 10 ms network polling
  in `aio_enter` (`AIO_NET_POLL_MS`) and in `sys_poll` can go; a non-blocking
  connect would let CONNECT park instead of running inline (D-2.0d-6).
- **1.7 storage:** `vfs_pread`/`vfs_pwrite` (new in `fs/vfs.c`) read node
  data directly like the 0.9 `vfs_read`; 1.7's VFS rework must provide the
  same "read/write at an offset without moving the handle" for every
  filesystem, and `sysio_fsync` should call 1.7's per-filesystem sync. 1.7's
  removable media make some reads sleep on the device: allowed (bounded),
  but a media read that waits for insertion must honour `file_nonblock`.
- **1.4 power:** rings are memory only; nothing to save across S3. TIMEOUT
  deadlines use `time_ms()`; if S3 stops the PIT, they stretch by the sleep.
- **1.6 display / 1.8 profiling:** nothing required; `SYS_AIO_STATS` (and
  `aio_rings_open()`/`aio_ops_parked()`) are the counters to expose.
- `SYS_SEND`/`SYS_RECV` now also take local sockets (D-2.0d-7); fork no
  longer copies ring descriptors or regions (`file_inheritable`,
  `shm_obj.nofork`).

## 2.0a (IOMMU) — branch `roadmap-2.0a`, built on v0.9.0

Intel VT-d DMA remapping plus a per-device DMA mapping API
(`kernel/drivers/dma.h`) that every kernel driver was converted to use: with
the IOMMU on, each device reaches only buffers granted to it, and the
acceptance test (a malicious driver trying to DMA elsewhere) is blocked and
faulted. Full design in `docs/iommu.md`; decisions D-2.0a-1..9; the 2.0a
section of `STATUS.md` has the evidence and suite matrix. `make iommu` runs
the acceptance suite (`tools/iommu_test.py`); `make test` now includes host
suites `dmar`, `iova`, `iopt`; `make fuzz` includes the `dmar` target. No
new syscalls (300-319 stay free for 2.0b). Behaviour is unchanged with no
DMAR table (real PCs, the default QEMU `pc` machine) and with `iommu=off`.

The DMA API is what 2.0b (capability handles), 2.0c (user-space drivers) and
2.0d (async rings) build on: a domain per device already, plus
`dma_domain_create`/`dma_domain_attach`/`dma_domain_set_fault_handler` so a
user-space driver can be handed a domain to which only its device is
attached.

**Merge notes for the integration branch** (which will also hold 1.3
sandbox, 1.4 power with S3, 1.5 net, 1.6 display, 1.7 storage, 1.8
profiling):

- **IOMMU state across S3 (1.4): must be saved/restored (D-2.0a-9).** 2.0a
  has no S3; on resume the VT-d root-table pointer, context tables, second-
  level page tables and the interrupt-remap table must be re-established and
  translation + interrupt remapping re-enabled *before any device resumes*,
  or a resumed device would DMA unprotected. `drivers/vtd.c` keeps all of
  that in memory (it is not torn down), so resume is re-programming the
  registers (RTADDR, SRTP, QI, IRTA, TE/IRE) and a global invalidation; add
  a `vtd_resume()` and call it from the S3 path.
- **1.5 net / 1.7 storage**: any new driver must use `drivers/dma.h`
  (`dma_alloc`/`dma_map`), not raw physical addresses, or it will be blocked
  under the IOMMU. The old `dma_alloc(pages)` from `virtio.c` is gone.
- **1.6 display**: the framebuffer is CPU-mapped, not a DMA master, so it is
  unaffected; a future DMA-capable GPU would need a domain like any device.
- **1.8 profiling**: `/dev/iommu` and `/dev/hwinfo` expose per-domain and
  per-unit counters (grants, invalidations, QI waits, faults) to profile.
- Interrupt remapping changed `apic.c` (an IOAPIC RTE remap hook) and
  `pci.c` (MSI/MSI-X messages routed through the remapper); 1.5/1.6/1.7
  interrupt changes should go through the same `pci_irq_setup` path.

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
make syscall-fuzz SECONDS=1800   # coverage-guided syscall fuzzer at -smp 4 (2.0d: also ring garbage)
make aio                 # 2.0d asynchronous I/O rings (9 scenarios incl. benchmarks)
make bt                  # 2.1 Bluetooth against the simulated adapter (14 scenarios)
make btaudio             # 2.2 Bluetooth audio against the simulated A2DP sink (9 scenarios)
make btaudio-long        # 2.2 + the 30-minute playback (SECONDS=1800)
make desktop24           # 2.4 desktops, snapping, notifications, search, Files, the new apps, tabs,
                         #   i18n, IPP printing, crash reports, screen reader (17 scenarios)
AURORA_TEST_NIC=e1000e make network   # any suite on the e1000e NIC model
python tools/desktop_test.py --update-goldens   # regenerate tests/golden (inspect them!)
python tools/aurora_cc.py prog.c -o prog   # cross-compile a program
AURORA_TEST_SMP=4 make integration   # any guest suite at 4 CPUs
make soak                # 240 s random input + idle
make soak-long HOURS=6   # 1.0h release soak at -smp 4 (HOURS=72 is the requirement)
make conformance         # 1.0c ABI conformance: frozen tables, abitest, pinned 1.0 binaries
make ssh                 # SSH server: OpenSSH/paramiko against the guest (15 scenarios)
make dynlink             # 1.2 ld.so, libc.so, libc update, lazy binding, ASLR (7 checks)
make ports               # 1.2 all 27 ports on the host from a clean tree (+ corrupted distfile)
make ports-guest         # 1.2 ports' tests on Aurora + a subset built on Aurora (37 checks)
make selfhost-host       # 1.1 build.mk on the host vs build.py (byte-identical)
make selfhost            # 1.1 Aurora builds its own release image (~30 min, -smp 4 -m 4G)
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

## 1.2 (Shared libraries and a ports tree), branch `roadmap-1.2`

Built on `integration` 7ae194a + `roadmap-1.1` (merge 19adcdc). Pieces:
`user/ld` (ld.so: lazy binding, LD_BIND_NOW, LD_DEBUG, LD_LIBRARY_PATH,
per-library ASLR, static TLS), the kernel's `PT_INTERP` loading
(`kernel/core/process.c` `load_interp`), libc.so (`tools/userland.py`
`build_shared`, `user/libc/src/dl.h` hand-over, `user/libc/shared-exclude.txt`),
27 ports (`ports/`, `tools/ports.py`, `user/bin/port.c`). Tests:
`make dynlink`, `make ports` (host), `make ports-guest` (Aurora). Docs:
docs/dynamic-linking.md, docs/ports.md, D-1.2-1..10.

* The 1.1 toolchain package crashes on the merged kernel; `make selfhost`
  and `ports_test.py` use the relinked one (`build/toolchain/package`, made
  by `tools/selfhost/relink_toolchain.py`; the 1.1 original is kept in
  `build/toolchain/package-1.1`). Running relink in this tree failed
  ("linking clang failed"); the package in use was relinked in the
  a12-buildmk worktree and copied.
* Distfiles live in `third_party/distfiles` (`python tools/ports.py fetch`).
* Syscalls: none added (280-299 still free).

## 1.1 (Self-hosting), branch `roadmap-1.1`

Aurora builds its own kernel and image: `make selfhost` (QEMU `-smp 4 -m 4G`,
about 15 minutes of build on Aurora) compares every output with the host
build; the last run was 171/171 identical. Pieces: `tools/selfhost/build.mk`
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
   SSH server: see "SSH server" above (docs/ssh.md). No Wi-Fi (`docs/wifi-evaluation.md`).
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
    ("Integration of 0.9, 1.4, 1.5 and 1.3"). D-INT-3 decided: the
    minimum memory is 256 MiB (smoke 256M/512M/1G, media `lowmem-256M`);
    revisit 128 MiB after 1.2's shared libraries (re-measure the image
    against Limine at 128 MiB as part of 1.2's acceptance). Next in the queue: `roadmap-2.0d`
    (2.0a's IOMMU and DMA API plus the async I/O ring, syscalls 320-322).
    2.0a alone conflicts in ahci, e1000e, hda, xhci, apic.h, virtio.h,
    build.py and fuzz_build.py (dma.h API, pci_irq_setup, vtd_resume on
    the S3 path); 2.0d's merge notes add the `sysio_*` sandbox checks,
    `sysio_accept` for 1.5's listen/accept, `vfs_pread`/`vfs_pwrite` and
    per-fs sync for 1.7's filesystems, and `make aio`/`make iommu`.

21. **On-screen keyboard** (branch `feature-osk`, from
    `integration-1.6-1.8` at d1b4b0b; D-OSK-1..7, STATUS.md "On-screen
    keyboard", user guide 3a, `make osk`): setup with a mouse only. The
    display server's `osk.c` (hooks in `main.c`/`wm.c`), the
    `/dev/input` ioctl `AURORA_INPUT_KEYS_SEEN` (0x4903), the kernel keypad
    for the boot passphrase (`kernel/drivers/bootpad.c`), `C_SET_OSK = 60`
    and three bytes appended to `struct m_settings`, Settings > Keyboard.
    Merge notes for 2.0d/2.1: `proto.h` and `m_settings` get appends on both
    sides (keep both; `C_SET_OSK` has a fixed value); the Settings
    Bluetooth tab and the OSK's Keyboard-tab controls touch different
    parts of `settings.c` (the tab count and `tab_x` arithmetic in tests
    change if a tab is added: `tools/osk_test.py` computes the Keyboard
    and Display tab positions from 7 tabs of 84 px); Bluetooth key records
    must reach `input_note_key()` (automatic if `/dev/inputinject` uses
    `input_usb_event()`). Still needs a keyboard: firmware setup and boot
    menus, and choosing Limine's "(previous)" entry.

22. **1.0 freeze and release candidate** (branch `roadmap-1.0-freeze`, from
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
