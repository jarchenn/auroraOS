# Status — Aurora OS 0.9.0 (+ 2.0a IOMMU, + 2.0d async I/O rings, + 2.1 Bluetooth, + 2.2 Bluetooth audio)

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
| IOMMU state across S3 | **not done (merge task)** | 2.0a has no S3; D-2.0a-9 records that 1.4's S3 resume must re-establish tables and re-enable translation |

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

## Summary of the final run

| Suite | Command | Result |
|---|---|---|
| Host unit tests (ASan + UBSan) | `make test` | 17/17 suites, 8093 checks, 0 failures (new in 0.9.0: `usbdesc` 50; FAT32 regressions, `fat32` 247) |
| Image checks | `make check` | 29/29 (64 user programs static PIE, RELATIVE relocations only, W^X, non-exec stack; STAC/CLAC only in `uaccess_*`; stack protector) |
| Boot smoke | `make smoke` | 5/5 at -smp 1 and 5/5 at -smp 4 |
| Guest interaction | `make integration` | 23/23 at -smp 1 and 23/23 at -smp 4 |
| Desktop (0.7) | `make desktop` | 10/10 at -smp 1 and 10/10 at -smp 4 |
| Persistent storage | `make storage` | 5/5 at -smp 1 and 5/5 at -smp 4 |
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
| TLS, TCP listen, congestion control, IPv6 | **not implemented** | `https://` is refused with a message |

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

* **Linux/Docker build**: the `Dockerfile` and `tools/setup.sh` were not run.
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
* The desktop session runs as root; there is no login and no set-user-ID.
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
