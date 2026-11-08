# Bluetooth (2.1): adapters, keyboards and mice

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
