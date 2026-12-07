# Wi-Fi evaluation (1.5)

The roadmap asks 1.5 to *evaluate* one Wi-Fi chipset and to keep Wi-Fi out
of 1.5 unless the evaluation says otherwise. This is that evaluation. It is
desk research: no Wi-Fi code was written, no hardware was tried, and
nothing here is a test result. Decision D-1.5-12.

**Recommendation: no Wi-Fi driver in 1.5.** Revisit after the 0.8a
reference machine exists, as a separate release item, with the Intel
AX200/AX210 family as the target and the work split as described below.

## Chipset chosen: Intel Wi-Fi 6 AX200 / AX210 (PCIe, `iwlwifi`)

Why this family rather than another:

* **Coverage.** It is the most common Wi-Fi part in x86 laptops and
  desktop boards since about 2019 (M.2 2230 cards, also sold separately, so
  a test machine can be made to have one).
* **Documentation by source.** Intel publishes no register manual, but the
  Linux driver (`drivers/net/wireless/intel/iwlwifi`, dual BSD/GPL for the
  `mvm` and transport code) is maintained by Intel and is the reference
  for the host interface. FreeBSD and OpenBSD (`iwx`) have independent,
  smaller drivers for the same firmware API; OpenBSD's `if_iwx.c` (ISC
  license) is about 11,000 lines and is the realistic model for Aurora.
* **Alternatives considered.** Atheros AR9xxx (`ath9k`) needs no firmware
  and is well understood, but is 802.11n-only and no longer in new
  machines. Realtek RTL8821CE/RTL8852 parts are common in cheap laptops but
  their drivers are larger, less clean and firmware-dependent as well.
  MediaTek MT7921 is a credible second choice (similar firmware model).
  USB adapters would avoid PCIe but need a USB 2.0 bulk stack per device
  and are rarely present on the reference machines the roadmap targets.

## 1. Firmware loading

* The device runs a firmware image that the host must load at every
  power-up: `iwlwifi-cc-a0-<api>.ucode` (AX200) or `iwlwifi-ty-a0-gf-a0-<api>.ucode`
  (AX210, plus a `.pnvm` file with platform data). They are in the
  `linux-firmware` repository under Intel's redistribution licence (binary
  redistribution allowed, no modification or reverse engineering). Aurora
  would ship the files in `/system/firmware` with the licence, pinned by
  digest like the other dependencies.
* The file is a TLV container: several sections (`INIT` and `REGULAR`
  images, each split into CPU1/CPU2 sections), capability and API flags,
  and debug TLVs. Loading means: allocate DMA memory for the *context
  info* structure (AX200 "gen2" transport) or the *context info gen3*
  (AX210), describe each section there, set up the RX/TX rings in it, ring
  the doorbell, and wait for the `ALIVE` notification. Aurora already has
  most building blocks: PCI with MSI-X (0.8), DMA allocation, a firmware
  file can be read from the initramfs.
* After `ALIVE` the host sends a sequence of configuration commands (PHY
  configuration, antenna, NVM access to read the MAC address and
  regulatory data, Bluetooth coexistence, power tables). Getting any of
  these wrong typically shows up as a firmware assert, so a "firmware
  error dump" path is needed early for debugging.
* Effort estimate: transport + firmware load + ALIVE + NVM read, 3,000-4,000
  lines, and impossible to test without the physical card (QEMU has no
  Wi-Fi device model at all).

## 2. 802.11 state machines

* With this firmware the host owns the MAC sublayer management (the
  Linux design is `mac80211` + `iwlmvm`): the host builds and parses
  management frames, decides when to authenticate and associate, and
  keeps the station state; the firmware does scanning (on command,
  reporting beacons and probe responses), rate scaling, power save and
  the time-critical parts.
* Required host state machine for a client ("station"):
  1. **Scan** (firmware command; parse beacons/probe responses: SSID,
     RSN element, supported rates, HT/VHT/HE capabilities).
  2. **Authenticate**: open-system authentication frames for WPA2-PSK; the
     SAE exchange (commit/confirm frames) for WPA3-Personal.
  3. **Associate** (association request with RSN, capabilities; response).
  4. **Key handshake** (EAPOL 4-way handshake, see 3), then install keys
     in the firmware (it encrypts and decrypts CCMP in hardware).
  5. **Connected**: data frames with 802.11 headers (or 802.3 with the
     firmware's header conversion), A-MPDU reordering, beacon-loss and
     deauthentication handling, roaming (optional), group-key rekeying.
* Data path: 802.11 frames with QoS and A-MSDU/A-MPDU are not Ethernet;
  the network stack's `netdev` interface (0.8g) would need either an
  802.11-to-Ethernet adaptation in the driver (Linux's approach) or the
  firmware's 802.3 offload mode (newer API versions). The 1.5 IP stack
  above it would not change.
* Regulatory: the driver must respect the country's channel and power
  rules (from the NVM/LAR "location-aware regulatory" firmware feature).
* Effort estimate: 4,000-6,000 lines for a single-station client without
  roaming, testable on the host only in parts (frame parsing and the state
  machine against recorded frames, in the style of the 1.5 fuzz targets).

## 3. WPA2 and WPA3

* **WPA2-Personal**: PMK = PBKDF2-HMAC-SHA1(passphrase, SSID, 4096, 256);
  the 4-way handshake derives the PTK with the IEEE 802.11 PRF (HMAC-SHA1),
  verifies MICs (HMAC-SHA1-128 for AKM 2, AES-CMAC for AKM 6), unwraps
  the GTK with AES key wrap (RFC 3394). The algorithms are all in the
  libtomcrypt copy that 1.5 already builds for Dropbear, or in 0.9's
  BearSSL; a portable, host-tested EAPOL implementation can be checked
  against the IEEE 802.11 test vectors and recorded handshakes.
* **WPA3-Personal (SAE)**: the "dragonfly" key exchange over ECC group 19
  (P-256) with hash-to-curve (the hash-to-element method of 802.11-2020 is
  required to avoid the timing side channels of the original
  hunting-and-pecking), anti-clogging tokens, and mandatory protected
  management frames (802.11w: BIP-CMAC for broadcast management frames,
  SA query). This needs constant-time big-number/ECC code: BearSSL's
  P-256 (0.9) is suitable; libtommath (Dropbear's) is not constant-time.
* **Randomness**: nonces (ANonce/SNonce) and SAE scalars must come from a
  real CSPRNG, which is 0.9's ChaCha20 generator, not the 1.5 stopgap
  (D-1.5-4). Wi-Fi security work should not start before 0.9 is merged.
* WPA2/3-Enterprise (802.1X/EAP) would add an EAP-TLS/PEAP client and is
  out of scope for a first driver.
* Effort estimate: 2,500-4,000 lines (supplicant core, SAE, PMF), much of
  it host-testable.

## Testing problem

QEMU has no Wi-Fi model, so none of the above can run in the emulator
suites that every other Aurora release relies on. Only the portable parts
(frame parsing, the state machine, EAPOL, SAE) can be host-tested. The
driver needs a physical machine with the card, which the project does not
have yet (0.8a is open). Linux's `mac80211_hwsim` could be used on a Linux
host to produce real frames and handshakes for recordings, but not to run
Aurora's driver.

## Conclusion

About 10,000-14,000 lines of new code, more than the whole 1.5 network
work, depending on a closed firmware blob and on hardware the project
cannot test with today, and on 0.9's CSPRNG for its security. That is
"research-scale", as the roadmap expected. Wi-Fi therefore stays out of
1.5. Prerequisites before it is attempted: the reference machine (0.8a)
with an AX200/AX210 card, 0.9 merged (CSPRNG, BearSSL P-256), and a
`netdev` extension for 802.11 link state (associated / not) so the IP
stack can restart DHCP and SLAAC on (re)association.
