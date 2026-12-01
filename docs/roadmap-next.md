# Aurora OS roadmap: after 2.0 (draft)

This plan continues the "OS Roadmap 0.5 and Beyond" document, which ends at
2.0 (user-space drivers behind an IOMMU, and capability handles). That
document's rules still apply:

* No claims without tests.
* One release at a time.
* A decision record for each design decision.
* Acceptance results recorded in `STATUS.md`.
* A fuzz target for every parser of untrusted input.
* No driver merges without timeouts and tested error paths.

Every 2.x release must keep the pinned 1.0 binaries running through the 2.0
compatibility layer, and must keep the on-disk format readable.

**Status:** draft. Nothing here is started. Releases are not scheduled until
2.0 is done, except where this document says so.

## Order

| Release | Theme | Needs first |
|---|---|---|
| 2.1 | Bluetooth: adapter and input devices | 2.0c driver framework, 0.9f CSPRNG, 0.9g crypto library, 0.8e USB, 1.3 accounts (bond storage per user) |
| 2.2 | Bluetooth audio | 2.1, 1.6 multi-stream mixing |
| 2.3 | Signed system updates over the network | 1.0d signing, 1.0e rollback, 0.9g TLS |
| 2.4 | Desktop and apps | 1.6, 1.7, 1.8 |
| 2.5 | Second architecture (RISC-V or AArch64 on QEMU) | 2.0 driver model |
| 2.6 | Many-core scalability | 1.8 tracing and profiling |
| 2.7 | Memory-safe drivers | 2.0c stable driver API |
| 2.8 | Containers built on capabilities | 2.0b handles, 1.3 sandboxing |
| 2.9 | Native graphics for one Intel GPU generation | 2.0 driver framework |
| 3.0 | Hypervisor (VT-x guests) | 2.0a IOMMU, 2.0b handles |

Bluetooth comes first because it is the gap that matters most on the current
reference candidate. That PC's keyboard (Logitech MX Keys Mini) and mouse
(Logitech M720 Triathlon) both use Bluetooth Low Energy, and the keyboard has
no USB receiver. Wi-Fi stays where the 0.5 roadmap put it: an evaluation in
1.5, with a driver only if that evaluation says it is feasible.

## 2.1: Bluetooth adapter and input devices

Bluetooth keyboards and mice work: pairing, reconnecting after a reboot, and
typing at the login screen. The stack runs as user-space services on the 2.0
driver framework, so a crashing Bluetooth stack does not take the system
down.

### Sub-milestones

1. **2.1a Transport and adapter start-up.**
   * A Bluetooth HCI-over-USB transport driver (USB class E0/01/01): commands
     on the control endpoint, events on the interrupt endpoint, ACL data on
     the bulk endpoints.
   * Vendor firmware loading. The first target is the MediaTek MT7921 family
     (the reference candidate's RZ608 adapter, USB 0e8d:0608). Its firmware
     comes from linux-firmware: pinned by commit, hash-verified, with its
     license recorded in `DEPENDENCIES`.
   * Also support one adapter that needs no firmware (a CSR8510-class
     dongle), so CI can cover a second path.
   * Adapter reset, reading its version and features, and recovery from a
     hung adapter by resetting the USB port.
2. **2.1b Host stack for Low Energy.**
   * HCI command flow control.
   * LE scanning and connection.
   * L2CAP over LE: fixed channels, plus credit-based channels.
   * An ATT/GATT client: service discovery, reads, writes, notifications.
3. **2.1c Pairing and bonding.**
   * Security Manager with LE Secure Connections: P-256 ECDH and AES-CMAC from
     the 0.9g crypto library, and keys from the 0.9f CSPRNG.
   * Keyboard passkey entry and Just Works.
   * Bond keys stored per user (1.3) with restrictive permissions. Old bonds
     can be removed.
   * Legacy (pre-4.2) pairing only if a target device requires it, recorded
     as a decision.
4. **2.1d HID over GATT.**
   * Reports go through the report-descriptor parser that 0.8e wrote for USB
     HID, so keyboards and mice reach the display server through the same
     input path.
   * Automatic reconnection to bonded devices when they wake.
   * Keyboard battery level shown in the menu bar.
5. **2.1e Classic BR/EDR HID.** For devices that only speak classic
   Bluetooth:
   * L2CAP connection-oriented channels.
   * SDP.
   * Secure Simple Pairing.
   * The HID control and interrupt channels.
6. **2.1f User interface.**
   * A Bluetooth page in Settings: on/off, a list of nearby devices, pairing
     with passkey display, and forgetting a device.
   * A `bt` shell command for the same operations.
   * A menu-bar status item.

### Design decisions to settle first

* **Where the stack runs.** In user space as a set of services: a transport
  driver, a host stack, and a pairing agent. The alternative is in the kernel
  as a stopgap if 2.0 slips; record the choice either way.
* **Which adapters.** Exactly one firmware-loading family (MT7921) and one
  firmware-free dongle. Every further chipset is a separate decision.
* **Where keys live.** Per-user bond storage, versus system-wide so a
  keyboard works before anyone logs in. The login screen needs the keyboard,
  so a system bond store for input devices is the likely answer.

### Testing

QEMU has no Bluetooth controller model, so testing has three layers:

* **Host tests.** Every protocol layer (HCI, L2CAP, ATT, SMP, SDP, HID) runs
  against recorded and synthesized traffic. Pairing crypto is checked against
  the sample data in the Bluetooth Core specification.
* **A simulated controller in QEMU.** A host-side process emulates a USB
  Bluetooth adapter (for example over usbredir), with a scripted LE keyboard
  and mouse behind it. The full stack in the guest pairs, reconnects and
  types. This is the CI test.
* **Real hardware.** The reference machine's adapter and real devices, run by
  hand, with dated results in `STATUS.md`. Every parser of over-the-air data
  gets a fuzz target (HCI events, L2CAP, ATT, SDP, HID descriptors), since
  radio input is untrusted.

### Acceptance tests

* On the reference machine, the MX Keys Mini and the M720 pair from Settings.
* Both devices reconnect on their own after a reboot.
* Both devices work at the login screen.
* A Bluetooth keyboard types in the Terminal with no USB or PS/2 keyboard
  attached.
* In CI, the simulated adapter's keyboard pairs, types a test string,
  disconnects and reconnects.
* Killing the Bluetooth host-stack service mid-session drops the connections
  without a kernel failure, and the devices come back after the supervisor
  restarts the service.
* A device with a wrong passkey fails to pair, and the failure is logged.
* Bond keys are unreadable by other users.
* The HCI, L2CAP, ATT, SMP and SDP fuzz targets run nightly with no new
  crashes.

### Risks

* Firmware loading for MediaTek is vendor-specific and only documented by the
  Linux driver.
* Pairing interoperability differs between devices; budget time per device.

## 2.2: Bluetooth audio

* A2DP sink output: AVDTP, an SBC encoder, and AAC only if a target device
  needs it.
* AVRCP volume and media keys.
* Routing through the 1.6 mixer, with automatic switching when a headset
  connects.

**Acceptance tests:**

* A WAV file plays on the Soundcore Motion+ and on the Pros3.
* A 30-minute playback has no gaps longer than 100 ms.
* Volume keys on the device change the system volume.
* In CI, the simulated controller's audio sink receives SBC frames that decode
  bit-exact to the source.

Bluetooth audio input (headset microphones, HFP) is deferred.

## 2.3: Signed system updates

* The system checks a signed release feed over HTTPS.
* It downloads an update, verifies it against the 1.0d release key, and
  installs it with the 1.0e upgrade path.
* If the new system fails to boot to the desktop twice, it rolls back
  automatically.

**Acceptance tests:**

* An update from one candidate to the next completes with no user files
  changed.
* A tampered update is rejected.
* A kernel that panics at boot is rolled back without user action.

## 2.4: Desktop and apps

* Virtual desktops, window snapping and tiling, and a notification center.
* Systemwide file search, with an index kept current by file-change
  notifications.
* Previews in Files.
* Browsing filesystem snapshots (1.7).
* New apps:
  * an image viewer
  * a music player
  * a code editor with syntax highlighting
  * a mail client (IMAP and SMTP over TLS)
  * a calculator
  * a system monitor
* Terminal tabs.
* Printing over IPP.
* Translatable UI strings, and locale-aware dates and numbers.
* A crash reporter built on 1.8 crash dumps.
* A screen reader on the 1.6 accessibility hooks.

**Acceptance tests:** golden screenshots for each new app; search finds a file
within 2 s of its creation; an IPP print job reaches a test print server
byte-identical; a crashing app produces a report with a symbolized backtrace;
every new app is fully usable with the keyboard alone.

## 2.5 to 3.0

These carry over from the 0.5 roadmap's long-term candidates. Each needs its
own scoping document before work starts:

* **2.5 Second architecture.** RISC-V `virt` or AArch64 `virt` in QEMU; the
  full QEMU suite passes on both architectures.
* **2.6 Many-core scalability.**
  * RCU, NUMA-aware allocation, per-CPU slab caches, and lock-free hot paths.
  * Tested at `-smp 32` and `-smp 64`.
  * Contention is measured with the 1.8 profiler before and after.
* **2.7 Memory-safe drivers.**
  * Rust bindings for the 2.0 driver API.
  * One existing driver (e1000e or NVMe) rewritten in Rust; it passes the same
    tests as the C driver.
* **2.8 Containers.** An environment with its own filesystem view, network
  namespace and handle set, built from 2.0b handles.
* **2.9 Native graphics** for one Intel GPU generation: mode setting, multiple
  monitors and a GPU-accelerated compositor on the reference machine.
* **3.0 Hypervisor.**
  * VT-x guests managed through capability handles, with the IOMMU isolating
    passed-through devices.
  * The next release allowed to break the ABI, with the same deprecation rules
    as 2.0.

## Still out of scope

A browser engine, a package ecosystem, an Apple Silicon port, and binary
compatibility with macOS or Linux. A small HTML renderer for the built-in
help, if one is wanted, is a bounded exception.
