# Bluetooth (2.1, 2.2): adapters, keyboards, mice and headphones

Aurora 2.1 drives a USB Bluetooth adapter and pairs, bonds and reconnects
Bluetooth Low Energy and classic (BR/EDR) keyboards and mice. Their input
reaches the display server through the same path as USB HID, so a Bluetooth
keyboard types in the Terminal and at a login screen with no other keyboard
attached. **All results come from QEMU with a simulated adapter
(`tools/btsim.py`); nothing has run on radio hardware yet** (STATUS.md, 2.1).

## Pieces

```
 radio device ─► USB adapter ─► xHCI ─► kernel: /dev/usbraw0 (usb_raw.c)    raw USB interface, D-2.1-1
                                              │  records: interrupt IN (events), bulk IN (ACL)
                                              │  ioctl: control transfers (commands, vendor), port reset
                                              ▼
            btd (user/bt/btd.c, root, supervised by init) ──── bond store /home/.system/bluetooth/bonds
              portable host stack (user/bt/*.c):             (root 0700/0600, D-2.1-5)
                hci.c     USB framing, command credits, ACL buffers, fragmentation, reassembly
                l2cap.c   fixed channels; BR/EDR basic-mode channels; LE credit-based channels
                att.c     ATT client, GATT discovery, HID over GATT (HOGP), battery
                smp.c     LE pairing: Secure Connections (P-256, f4/f5/f6/g2) and legacy (c1/s1)
                sdp.c     SDP client, data elements, the HID record
                hidmap.c  reports -> input events via 0.8e's report-descriptor parser
                host.c    adapter bring-up (MT7921 firmware), devices, pairing policy, reconnection
                btcrypto.c AES-128 / P-256 from BearSSL (0.9g), AES-CMAC, SMP functions
                bond.c    bond records
              ├─► /dev/inputinject (kernel) ─► /dev/input ─► display server (same records as USB HID)
              └─► local socket "bt" (btproto.h) ◄── bt command, Settings > Bluetooth, menu-bar item
```

* **Transport.** The kernel claims Bluetooth HCI interfaces (class
  E0/01/01) and the listed adapters (the MediaTek RZ608, 0e8d:0608; a
  CSR8510 A10, 0a12:0001) and exposes them as `/dev/usbraw<N>` (root only,
  one opener). It keeps the interrupt and bulk IN endpoints armed and queues
  completed transfers; when the queue is nearly full an endpoint is held, so
  the device NAKs instead of anything being dropped. Every buffer comes from
  the 2.0a DMA API; data crosses to user space only through bounce buffers.
  The node is the stand-in for 2.0c's driver framework (D-2.1-1).
* **Host stack.** One service, `btd`, single threaded and event driven. It
  is restartable: `init` restarts it when it exits (D-2.1-4); a new instance
  resets the controller, reloads the bonds, and bonded devices reconnect.
  Held keys are released when a device disconnects (by btd) and when btd
  dies (by the kernel: closing the last `/dev/inputinject` writer releases
  every key and button it left down; found by `make bt`, whose first
  kill-btd run left Enter auto-repeating).
* **Pairing agent.** The user interfaces (`bt`, Settings) subscribe to
  btd's events and show passkeys; `bt agent` also answers passkey and
  numeric-comparison requests. Our IO capability is KeyboardDisplay (LE)
  and DisplayYesNo (BR/EDR): a keyboard types the passkey we display.
* **Input.** HID reports go through `kernel/drivers/hid_parse.c` (the parser
  the USB HID driver uses, compiled into btd; 2.1 extended it to report IDs
  up to 255, which real Logitech descriptors need) and become
  `struct aurora_input_event` records written to `/dev/inputinject`, which
  queues them exactly like USB HID input. LED changes from the display
  server come back through the same node and are sent to keyboards as
  output reports.

## Adapters (D-2.1-3)

| Adapter | USB id | Bring-up |
|---|---|---|
| MediaTek RZ608 (MT7921 family; the reference candidate's) | 0e8d:0608 | chip id 0x7961 and firmware version over vendor control requests; a subsystem reset; the firmware `mediatek/BT_RAM_CODE_MT7961_1[a]_2_hdr.bin` downloaded with WMT commands (HCI vendor command 0xFC6F, answered by a vendor event read from the control endpoint, 250-byte blocks per section); WMT "function on"; then normal HCI |
| CSR8510 A10 class (firmware free) | 0a12:0001, any E0/01/01 | normal HCI |

The MediaTek protocol is undocumented apart from Linux's `btmtk` driver,
which was read to implement it (the code here is original). The firmware is
from linux-firmware, pinned by commit and SHA-256 (`DEPENDENCIES.md`),
shipped in `/system/firmware`; without it the RZ608 reports "firmware
missing" and stays off. Initialisation then runs Reset, Read Local Version,
Read BD_ADDR, Read Buffer Size, LE Read Buffer Size, event masks, LE Host
Supported, Simple Pairing Mode, extended inquiry mode, class of device and
local name. A command that gets no Command Complete/Status within 4 s means
a hung adapter: btd asks the kernel to reset the USB port
(`AURORA_USBRAW_RESET`), the device enumerates again and the stack starts
over (firmware included).

## Low Energy

* **Discovery:** `bt scan` / Settings > Scan run an active LE scan and a
  classic inquiry for 20 s; devices with names, appearance and the HID
  service UUID are listed.
* **Connection:** the host is always central. While any bonded LE device is
  away, a passive background scan runs; when a bonded device advertises
  (identity address, or a resolvable private address that resolves with its
  IRK) the host connects (LE Create Connection), then encrypts with the
  stored key.
* **L2CAP:** ATT, LE signalling and SMP fixed channels; connection parameter
  update requests are validated and applied; LE credit-based channels with
  SDU segmentation and reassembly, credit accounting (a K-frame without
  credit or a credit overflow closes the channel).
* **GATT / HOGP:** Exchange MTU (247), primary services by group type, the
  HID and Battery services' characteristics and descriptors, Report
  Reference reads, the Report Map (Read Blob when it exceeds the MTU),
  Protocol Mode = Report, notifications on for every input report and the
  Battery Level, then the battery read. One request at a time; 30 s
  transaction timeout.
* **Pairing (D-2.1-6):** LE Secure Connections first (P-256 ECDH, f4/f5/f6,
  Just Works, Passkey Entry, Numeric Comparison); LE legacy pairing (c1/s1)
  when the device does not offer Secure Connections. We require 16-byte
  keys, refuse the specification's debug key, an off-curve or reflected
  public key, and log every failure (`btd: warning: pairing with ... failed:
  ...`). Keys come from the 0.9f CSPRNG (`getrandom`). We ask for the
  device's LTK (legacy) and IRK, and distribute nothing.

## Classic (BR/EDR)

Inquiry with extended results, Create Connection, Secure Simple Pairing in
the controller with our IO capability DisplayYesNo and MITM required (a
keyboard gets Passkey Entry; unauthenticated link keys are not stored for
keyboards), encryption, then SDP (ServiceSearchAttribute for 0x1124,
continuation states followed) for the HID descriptor and PSMs, then the HID
control (0x11) and interrupt (0x13) channels. The descriptor is cached in
the bond. Reconnection is device initiated: page scan is on while a classic
bond exists, a bonded device's Connection Request is accepted, its Link Key
Request answered from the bond, and it opens the HID channels itself; any
other device is refused.

## Bonds (D-2.1-5)

One line per bond in `/home/.system/bluetooth/bonds`, written atomically
(temporary file + rename, fsync), mode 0600 in 0700 directories owned by
root: other users can neither read the keys nor create files there
(`bt checkperm`). Format:

```
bond v=1 br=0 addr=C4:11:22:33:44:01 type=1 kind=1 name=<hex> ltk=<32 hex> ediv=0 rand=<16 hex> sc=1 auth=1 ks=16 irk=<32 hex>|- linkkey=-|<32 hex> keytype=0 rmap=-|<hex>
```

Malformed lines are skipped (and logged); unknown fields are ignored.
`bt forget` / Settings > Forget disconnects the device, overwrites the keys
in memory and rewrites the file without it. Input devices always live in
this **system store**, so they work before anyone logs in. Per-user stores
(`BT_STORE_USER`, `<home>/.bluetooth/bonds`) exist as an interface
(`user/bt/bondstore.h`); the 1.3 accounts merge implements
`bt_store_user_home()`.

## Control protocol (local socket "bt")

Newline-terminated text (`user/bt/btproto.h`): `status`, `subscribe`,
`agent`, `power on|off`, `discover on|off`, `pair ADDR`, `forget ADDR`,
`disconnect ADDR`, `passkey ADDR N`, `confirm ADDR yes|no`, `l2test ADDR PSM
LEN COUNT`. Replies `ok`/`pending`/`error <why>`; `status` ends with `end`.
Events: `state on|off|failed|recovering`, `device ...`, `pairing`,
`passkey`, `passkey-request`, `confirm`, `paired`, `pair-failed`,
`connected`, `disconnected`, `battery`, `forgotten`, `bond-lost`. In test
builds every event is also printed as `@@BT <event>`.

## User interface

* `bt status | power | scan | pair ADDR|NAME | forget | disconnect | agent |
  l2test | wait | checkperm` (`user/bin/bt.c`). In the Terminal, quote
  names with double quotes: `bt pair "MX Keys Mini"`.
* Settings > Bluetooth: state and adapter, Turn On/Off, Scan, the device
  list (paired, connected, battery), Pair (the passkey is shown large),
  Forget. Keyboard driven too (Tab, arrows, Enter).
* Menu bar: `BT` when on, `BT  Keyboard 87%` with a connected keyboard
  that reports its battery, `BT  2 connected`, `BT off`; nothing without an
  adapter.

## Testing

* Host suites `btcrypto` (Core spec sample data: P-256 data sets 1 and 2,
  f4, f5, f6, g2, ah, c1, s1; RFC 4493 CMAC; FIPS-197 AES; invalid keys and
  scalars), `bthost` (transport reassembly, command credits, advertising
  reports, BR/EDR signalling, LE credit-based channels, parameter update
  validation, SDP records, HID mapping, bond records, the MediaTek download
  sequence), `btpair` (a C peripheral pairs with the stack: SC passkey and
  Just Works, legacy with key distribution and reconnection, wrong passkey,
  bad public keys, timeout; HOGP discovery, notifications to input, release
  on disconnect).
* Fuzz targets `bthci`, `btl2cap`, `btatt`, `btsmp`, `btsdp`, `bthid`
  (`tools/fuzz/harness/fuzz_bt.c`, libFuzzer; seeds from
  `tools/fuzz/bt_seeds.py`).
* `make bt` (`tools/bt_test.py`): QEMU with `qemu-xhci` and `usb-redir`
  connected to `tools/btsim.py`, which implements the usbredir protocol, an
  HCI controller (CSR8510 or MT7921 personality), an LE keyboard (SC
  passkey), an LE mouse (legacy Just Works) and a classic keyboard (SSP).
  The simulator's crypto is an independent pure-Python implementation
  (`tools/bt_crypto.py`) checked against the same spec sample data, and it
  records any HCI or ACL flow-control violation by the host.

### Real hardware (manual procedure, not yet run)

On the reference PC with the RZ608 (USB 0e8d:0608) and the Logitech MX Keys
Mini and M720 Triathlon:

1. `make deps` (fetches and verifies the MediaTek firmware), `make`, install
   or boot the image; check the log for `usb-raw: ... 0e8d:0608` and `btd:
   mediatek: firmware ... loaded`, `btd: adapter on`.
2. Settings > Bluetooth > Scan with the MX Keys Mini in pairing mode (hold
   Easy-Switch); select it, Pair, type the 6-digit passkey on it, Enter.
   Expect `Paired ... LE Secure Connections, authenticated` (or legacy if
   the device lacks SC: note which), then `Connected`, and typing in the
   Terminal with no other keyboard.
3. Same for the M720 (pairing mode: hold the Easy-Switch button); move the
   pointer, scroll, click.
4. Reboot: both reconnect on their own when touched; type at the login
   screen (once 1.3 is merged) or in the Terminal.
5. Menu bar shows the keyboard's battery.
6. `kill -9 $(pidof btd)` equivalent (`bt status` → kill the btd pid shown by
   `ps`): devices drop, btd restarts, devices come back.
7. Pair the keyboard with a wrong passkey: refused, logged.
8. `bt checkperm` as root: ok.
Record dated results in STATUS.md (2.1, real hardware).

## Audio (2.2): headphones and speakers

Aurora is an **A2DP source**: it plays to Bluetooth headphones and
speakers (classic BR/EDR). **Tested only against the simulated sink in
`tools/btsim.py`; the Soundcore Motion+ and Pros3 tests have not been run**
(STATUS.md, 2.2). Audio input (microphones, HFP/HSP) is deferred
(D-2.2-10).

```
 players (play, ...) ─► mixer ("system.audio") ──'p' PCM, ≤ 8192 frames in flight──► btd (btaudio.c)
                          │  routing (D-2.2-1)    ◄──'a' consumed / 'v' volume / 'K' keys──┘  │ ring, pacing, SBC encoder (sbc.c)
                          ▼                                                                   ▼
                     /dev/audio (HDA)                                   a2dp.c: AVDTP signalling + media channel (L2CAP PSM 0x19)
                     when no headset                                    avrcp.c: AVCTP (PSM 0x17), absolute volume, buttons
                                                                        sdp.c: our records (server) / the sink's (client)
```

* **Pairing.** Inquiry classifies class-of-device "audio/video" as
  `audio`. Secure Simple Pairing is Just Works (headphones have no IO;
  D-2.2-7); the unauthenticated key is stored with `auth=0`. SDP then
  looks for the A2DP sink record (and AVRCP target / controller records);
  without an A2DP sink the pairing fails ("no audio sink service").
* **Stream set-up (AVDTP 1.3, initiator).** Signalling channel to PSM
  0x19; DISCOVER (free audio sink endpoints); GET_CAPABILITIES until one
  offers SBC; SET_CONFIGURATION (SBC, 48 kHz, joint stereo, 16 blocks, 8
  subbands, loudness, bitpool min(sink max, 53): 119-byte frames, D-2.2-4);
  OPEN; the second channel to PSM 0x19 is the media transport. Then
  `connected ADDR audio br` and btd becomes the mixer's output. START when
  there is audio, SUSPEND after 3 s of silence (D-2.2-9). A sink that
  opens signalling itself is answered as acceptor (our endpoint: SEID 1,
  audio source, SBC 48 kHz). Commands without an answer for 5 s end the
  stream.
* **Media packets.** RTP (version 2, payload type 96, sequence number,
  timestamp in samples, SSRC 1), one SBC payload header byte (frame
  count), then as many whole frames as the sink's MTU allows (7 with
  895 bytes: 18.7 ms of audio per packet).
* **SBC encoder** (`user/bt/sbc.c`, D-2.2-3): written for Aurora from the
  A2DP specification, fixed point and exactly defined, so the Python
  reference in `tools/sbc_ref.py` produces the same bytes.
* **AVRCP** (`avrcp.c`, D-2.2-5, D-2.2-8): we register for the device's
  volume changes and send SetAbsoluteVolume; the device's volume knob
  changes the system volume and Aurora's volume changes the device's.
  Without absolute volume the mixer scales the audio. Buttons (PASS
  THROUGH): play, pause, stop, next, previous, volume up/down, mute go to
  the mixer (not to `/dev/input`).
* **SDP server** (`sdp.c`): three records: A2DP source, AVRCP controller
  (category 2), AVRCP target (category 1); ServiceSearch,
  ServiceAttribute and ServiceSearchAttribute with continuation.
* **Routing** (`user/bin/mixer.c`, D-2.2-1): the headset is the output
  while its stream is open; the speakers (HDA) come back when it goes;
  nothing to configure.
* **Reconnection** (D-2.2-6): bonded headsets are paged after the adapter
  comes up and after a link loss (every 5 s for a minute, then every
  30 s); `bt disconnect` stops that until `bt connect`.

### Latency and buffering (D-2.2-2)

| Stage | Bound |
|---|---|
| mixer → btd (`'p'` messages of ≤ 1024 frames) | ≤ 8192 frames unacknowledged = 170.7 ms |
| btd ring | 16384 frames (341 ms) capacity; the stream starts at 100 ms buffered |
| btd → controller | each SBC frame leaves ≤ 20 ms before it is due; one packet = 7 frames = 18.7 ms |
| controller → headset | the controller's ACL buffers (8 × 1021 bytes on the CSR8510) and the headset's jitter buffer (its AVDTP delay report, if any, in `bt audio`) |

So from a player's write to the radio at most about 290 ms, plus the
headset's own buffer. Stalls: if btd is not scheduled for more than 500 ms
it continues from "now" (`late` in `bt audio`); an underrun inserts
silence (`silence_frames`, `underruns`).

### Commands and protocol additions

* `bt pair "Name"` works for headphones; `bt connect ADDR` pages a paired
  headset; `bt audio` shows the stream (`audio state=streaming ... bitpool=53
  frame=119 mtu=895 fpp=7 absvol=1 devvol=N packets=... dropped=...
  delay_ms=...`) and btd's output side (`audio-out ring=... underruns=...
  late=... silence_frames=...`).
* Control socket: requests `connect ADDR`, `audio`; events `connected ADDR
  audio br`, `audio-started|audio-suspended|audio-gone|audio-failed ADDR`,
  `volume ADDR N`, `absvol ADDR 0|1`, `key ADDR play|pause|next|...`.
* `play -q` prints the output (`output=bluetooth name=... master=N
  absvol=1`), `play -m N` sets the system volume, `play -k next` sends a
  media key, `play -t SECONDS FILES...` plays a list in a loop.
* Settings > Bluetooth lists headphones ("headphones, connected, sound
  output"), shows "Sound output: NAME (Bluetooth) - volume N %" and has
  Quieter / Louder buttons.

### Testing (2.2)

`make test` adds the host suite `btaudio` (SBC against the reference's
values, bit allocation, AVDTP as initiator and acceptor, AVRCP volume and
buttons, the SDP server and the sink-record walk); `make fuzz` adds
`btavdtp`, `btavrcp`, `btsdpsrv`; `make btaudio` runs the guest suite
against `ClassicAudioSink` in `tools/btsim.py` (an A2DP sink with AVRCP
that records every media packet with its arrival time), and `make
btaudio-long` adds the 30-minute playback. Details: docs/testing.md
section 14.

### Real hardware (manual procedure, not yet run)

With the RZ608 adapter and a Soundcore Motion+ (then the Pros3):

1. Put the speaker in pairing mode (hold the Bluetooth button until it
   blinks). In the Terminal: `bt pair "Soundcore Motion+"`, or Settings >
   Bluetooth > Scan, select it, Pair. Expect `Paired: ... Just Works`,
   then `Connected: ... audio br`, and in Settings "Sound output:
   Soundcore Motion+ (Bluetooth)".
2. `play /system/share/sounds/test.wav`: a one-second sweep plays on the
   speaker, not on the PC's speakers. `bt audio`: note bitpool, MTU,
   `delay_ms`, `dropped=0`, `underruns=0`.
3. Turn the speaker's volume up and down: `play -q` follows
   (`master=`), Settings > Bluetooth shows it. `play -m 30`: the speaker
   gets quieter. Press play/pause on the speaker during `play -t 60 ...`.
4. Switch the speaker off during playback: the sound continues on the
   PC; switch it on: it reconnects within about 30 s and the sound moves
   back.
5. 30 minutes: `play -t 1800 /system/share/sounds/long.wav` (test image),
   listen for dropouts; `bt audio` afterwards (`late`, `underruns`).
6. Repeat with the Pros3 (pairing: open the case, hold the button).
Record dated results in STATUS.md (2.2, real hardware).
