"""2.1: a simulated USB Bluetooth adapter for QEMU, with scripted devices.

QEMU has no Bluetooth controller model. This module is the CI substitute
(D-2.1-9): a host-side process that QEMU reaches through its usb-redir
device (`-chardev socket,...` + `-device usb-redir,chardev=...`), which
speaks the usbredir protocol (usbredir-protocol.txt from the usbredir
project) over TCP. Behind the emulated USB device sits an emulated HCI
controller (commands on the control endpoint, events on interrupt IN, ACL
data on bulk IN/OUT, exactly the USB transport of the Core spec Vol 4 Part
B), and behind the controller sit scripted peer devices:

* `LeHidDevice` -- an LE HID-over-GATT keyboard or mouse: advertising, a
  GATT server (GAP, Device Information, Battery, HID), and an SMP responder
  that pairs with LE Secure Connections (P-256 + AES-CMAC, passkey entry or
  Just Works) or legacy pairing, using the independent pure-Python crypto
  in tools/bt_crypto.py. It also offers an LE credit-based L2CAP echo
  service (PSM 0x0081) to exercise credit-based channels.
* `ClassicHidDevice` -- a BR/EDR HID keyboard: inquiry, SDP server, HID
  control/interrupt channels, device-initiated reconnection. Secure Simple
  Pairing happens in the controller (as it does in real hardware); the
  peer only supplies its IO capability and the passkey its user types.

Two adapter personalities: a firmware-free CSR8510-class dongle (0a12:0001,
Bluetooth 4.0, 27-byte LE buffers) and the MediaTek RZ608 (0e8d:0608,
MT7921 family), which answers HCI only after the host downloaded the
firmware through MediaTek's WMT vendor protocol; the simulator checks every
downloaded section byte for byte against the pinned linux-firmware file.

The simulator also checks the host's conduct (HCI command flow control,
ACL buffer limits) and records every violation in `violations`.

Nothing here touches a real Bluetooth adapter or a real USB device.
"""
import os
import queue
import socket
import struct
import threading
import time

import bt_crypto as bc

# ---- small helpers --------------------------------------------------------------

def addr_str(a: bytes) -> str:
    """HCI byte order (little-endian) -> 'AA:BB:CC:DD:EE:FF'."""
    return ":".join(f"{b:02X}" for b in reversed(a))


def addr_bytes(s: str) -> bytes:
    return bytes(int(x, 16) for x in reversed(s.split(":")))


def u16(b, o=0):
    return b[o] | b[o + 1] << 8


def p16(v):
    return struct.pack("<H", v & 0xFFFF)


def rev(b):
    return bytes(reversed(b))


# HID usage IDs for typing (US layout)
_KEYS = {**{chr(ord('a') + i): (0x04 + i, False) for i in range(26)},
         **{chr(ord('A') + i): (0x04 + i, True) for i in range(26)},
         **{str(i): (0x1E + i - 1, False) for i in range(1, 10)}, '0': (0x27, False),
         '\n': (0x28, False), ' ': (0x2C, False), '-': (0x2D, False), '_': (0x2D, True), '=': (0x2E, False),
         '+': (0x2E, True), '.': (0x37, False), ',': (0x36, False), '/': (0x38, False), ':': (0x33, True),
         ';': (0x33, False), '!': (0x1E, True), '@': (0x1F, True), '\t': (0x2B, False),
         "'": (0x34, False), '"': (0x34, True), '*': (0x25, True), '>': (0x37, True), '<': (0x36, True),
         '|': (0x31, True), '#': (0x20, True), '$': (0x21, True), '%': (0x22, True), '&': (0x24, True),
         '(': (0x26, True), ')': (0x27, True), '?': (0x38, True), '~': (0x35, True)}
KEY_NAMES = {"ret": 0x28, "esc": 0x29, "tab": 0x2B, "backspace": 0x2A, "1": 0x1E, "2": 0x1F, "4": 0x21}
MOD_NAMES = {"ctrl": 0x01, "shift": 0x02, "alt": 0x04, "gui": 0x08}

# Report maps (HID 1.11). The keyboard has three reports, like real ones:
# ID 1 keyboard (8 modifier bits, a reserved byte, 6 key slots) with a LED
# output report, ID 3 consumer control, and a vendor report ID 0x11 (the
# kind Logitech uses for HID++), which exercises report IDs >= 16.
KBD_MAP = bytes([
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00,
    0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05,
    0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x05, 0x07, 0x19, 0x00, 0x29, 0xFF, 0x81,
    0x00, 0xC0,
    0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x03, 0x75, 0x10, 0x95, 0x01, 0x15, 0x01, 0x26, 0xFF,
    0x02, 0x19, 0x01, 0x2A, 0xFF, 0x02, 0x81, 0x00, 0xC0,
    0x06, 0x43, 0xFF, 0x0A, 0x02, 0x06, 0xA1, 0x01, 0x85, 0x11, 0x75, 0x08, 0x95, 0x13, 0x15, 0x00,
    0x26, 0xFF, 0x00, 0x09, 0x02, 0x81, 0x00, 0x09, 0x02, 0x91, 0x00, 0xC0,
])
# Mouse: report ID 2 with 5 buttons, 12-bit X/Y, an 8-bit wheel; vendor ID 0x11.
MOUSE_MAP = bytes([
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01,
    0x29, 0x05, 0x15, 0x00, 0x25, 0x01, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x03,
    0x81, 0x01, 0x05, 0x01, 0x16, 0x01, 0xF8, 0x26, 0xFF, 0x07, 0x75, 0x0C, 0x95, 0x02, 0x09, 0x30,
    0x09, 0x31, 0x81, 0x06, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x09, 0x38, 0x81, 0x06,
    0xC0, 0xC0,
    0x06, 0x43, 0xFF, 0x0A, 0x02, 0x06, 0xA1, 0x01, 0x85, 0x11, 0x75, 0x08, 0x95, 0x13, 0x15, 0x00,
    0x26, 0xFF, 0x00, 0x09, 0x02, 0x81, 0x00, 0xC0,
])
# Classic keyboard: a boot-compatible keyboard without report IDs.
CLASSIC_KBD_MAP = bytes([
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05, 0x75, 0x01,
    0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01, 0x95, 0x06,
    0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xC0,
])


class Link:
    def __init__(self, handle, peer, transport):
        self.handle = handle
        self.peer = peer
        self.transport = transport  # "le" or "br"
        self.encrypted = False
        self.rx = {}      # in-progress L2CAP frame from the host
        self.key = None   # LE: LTK in use (HCI byte order)


# ---- the controller -----------------------------------------------------------

class Controller:
    """An HCI controller. `lock` guards everything; the USB side calls in
    from the usbredir thread, the timer thread calls tick()."""

    def __init__(self, personality="csr", log=None, firmware=None):
        self.p = personality
        self.lock = threading.RLock()
        self.log = log or (lambda *a: None)
        self.violations = []
        self.events = bytearray()   # pending interrupt-IN bytes (whole events)
        self.acl_in = bytearray()   # pending bulk-IN bytes
        self.peers = []
        self.addr = addr_bytes("00:1A:7D:DA:71:13" if personality == "csr" else "E0:D4:E8:12:34:56")
        self.le_buf = 27 if personality == "csr" else 251
        self.br_buf = 1021
        self.nbuf = 8
        self.firmware = firmware      # MT7921: path of the pinned firmware file
        self.stats = {"commands": 0, "acl_out": 0, "acl_in": 0, "resets": 0, "cmd_hist": {}}
        self.hung = False
        self.power_on()

    # -- state -------------------------------------------------------------------
    def power_on(self):
        self.links = {}
        self.next_handle = 0x40
        self.scan = False
        self.scan_active = False
        self.create = None          # pending LE Create Connection (addr, type)
        self.inquiry_until = 0
        self.page_scan = False
        self.outstanding = 0        # host ACL packets not yet completed
        self.cmd_pending = False
        self.acl_rx = bytearray()
        self.last_adv = 0
        self.ssp = {}               # bd_addr -> SSP state
        self.timers = []            # (when, fn)
        self.mtk_ready = self.p != "mtk"
        self.mtk_evt = None
        self.mtk_sections = []
        self.mtk_got = {}
        self.mtk_func_on = False
        self.events.clear()
        self.acl_in.clear()

    def usb_reset(self):
        with self.lock:
            self.stats["resets"] += 1
            self.hung = False
            for l in list(self.links.values()):
                l.peer.on_disconnect(l, 0x08)
            self.power_on()
            self.log("controller: USB reset")

    def later(self, ms, fn):
        self.timers.append((time.time() + ms / 1000.0, fn))

    def violate(self, what):
        self.violations.append(what)
        self.log("VIOLATION: " + what)

    # -- events ------------------------------------------------------------------
    def event(self, code, params=b""):
        self.events += bytes([code, len(params)]) + params

    def cc(self, op, ret=b"\x00"):
        self.cmd_pending = False
        self.event(0x0E, bytes([1]) + p16(op) + ret)

    def cs(self, op, status=0):
        self.cmd_pending = False
        self.event(0x0F, bytes([status, 1]) + p16(op))

    def le_meta(self, sub, params):
        self.event(0x3E, bytes([sub]) + params)

    # -- USB transport entry points ---------------------------------------------
    def control(self, reqtype, req, value, index, data, length):
        """Returns (status, data) for a control transfer. status 0 ok, 4 stall."""
        with self.lock:
            if reqtype == 0x20 and req == 0:      # HCI command (Vol 4 Part B 2.2)
                self.command(bytes(data))
                return 0, b""
            if self.p == "mtk":
                return self.mtk_control(reqtype, req, value, index, data, length)
            return 4, b""

    def acl_out(self, data):
        with self.lock:
            self.acl_rx += data
            while len(self.acl_rx) >= 4:
                ln = u16(self.acl_rx, 2)
                if len(self.acl_rx) < 4 + ln:
                    break
                pkt = bytes(self.acl_rx[:4 + ln])
                del self.acl_rx[:4 + ln]
                self.acl_packet(pkt)

    def take_events(self, n):
        with self.lock:
            out = bytes(self.events[:n])
            del self.events[:n]
            return out

    def take_acl(self, n):
        with self.lock:
            out = bytes(self.acl_in[:n])
            del self.acl_in[:n]
            return out

    # -- MediaTek MT7921 personality ----------------------------------------------
    MTK_REGS = {0x80000008: 0, 0x70010200: 0x7961, 0x80021004: 0x00000001, 0x70010020: 0}

    def mtk_control(self, reqtype, req, value, index, data, length):
        reg = (value << 16) | index
        if reqtype == 0xC0 and req == 0x63:     # register read (chip id, fw version, flavor)
            return 0, struct.pack("<I", self.MTK_REGS.get(reg, 0))[:length]
        if reqtype == 0xDE and req == 0x01:     # UHW register read
            v = 0x100 if reg == 0x70002510 else 0  # MTK_BT_MISC: reset done
            return 0, struct.pack("<I", v)[:length]
        if reqtype == 0x5E and req == 0x02:     # UHW register write
            self.stats.setdefault("mtk_uhw_writes", []).append((reg, struct.unpack("<I", bytes(data[:4]))[0]))
            return 0, b""
        if reqtype == 0xC0 and req == 0x01 and value == 0x30:   # WMT event read
            if self.mtk_evt is None:
                return 0, b""
            e, self.mtk_evt = self.mtk_evt, None
            return 0, e[:length]
        return 4, b""

    def mtk_wmt(self, p):
        if len(p) < 5 or p[0] != 1:
            self.violate(f"bad WMT header {p[:5].hex()}")
            return
        op, dlen, flag = p[1], u16(p, 2), p[4]
        body = p[5:]
        if dlen != len(body) + 1:
            self.violate(f"WMT dlen {dlen} for {len(body)} bytes")
        hist = self.stats.setdefault("wmt", {})
        hist[op] = hist.get(op, 0) + 1
        evt_flag = 0
        extra = b""
        if op == 0x01:   # PATCH_DWNLD
            if flag == 0:  # section query: legacy mode byte + 53 bytes of the section map
                self.mtk_cur = bytes(body[1:])
                self.mtk_data = bytearray()
                evt_flag = 0  # "undone": send it
            else:
                # Blocks of one section: flag 1 first, 2 middle, 3 last -- a
                # section of one block has only flag 1 (as in Linux's btmtk),
                # so the end is when the announced size (map + 16) arrived.
                self.mtk_data += body
                want = struct.unpack_from("<I", self.mtk_cur, 4)[0]
                if len(self.mtk_data) >= want:
                    if flag not in (1, 3) or (flag == 1 and len(self.mtk_data) != len(body)):
                        self.violate(f"WMT: last block of a section has flag {flag}")
                    self.mtk_sections.append((self.mtk_cur, bytes(self.mtk_data)))
        elif op == 0x06:  # FUNC_CTRL
            if flag == 0 and body[:1] == b"\x01":
                self.mtk_func_on = True
                self.mtk_ready = self.mtk_verify()
            extra = struct.pack(">H", 0x404 if self.mtk_func_on else 0x0)
        whdr = bytes([2, op]) + p16(1 + len(extra)) + bytes([evt_flag]) + extra
        self.mtk_evt = bytes([0xE4, len(whdr)]) + whdr

    def mtk_verify(self):
        ok = self._mtk_verify()
        if not ok:
            self.log(f"mtk: firmware NOT verified: {self.stats['mtk_fw']}")
        return ok

    def _mtk_verify(self):
        """Compares every downloaded section with the firmware file."""
        res = {"sections": len(self.mtk_sections), "ok": False, "bytes": 0, "error": None}
        self.stats["mtk_fw"] = res
        if not self.firmware or not os.path.exists(self.firmware):
            res["error"] = "simulator has no copy of the firmware"
            return False
        fw = open(self.firmware, "rb").read()
        n = struct.unpack_from("<I", fw, 32 + 12)[0]
        # Sections with a download size of 0 are not sent (Linux's btmtk skips them too).
        want = [i for i in range(n) if struct.unpack_from("<I", fw, 96 + 64 * i + 16)[0]]
        res["file_sections"] = n
        if len(want) != len(self.mtk_sections):
            res["error"] = f"{len(self.mtk_sections)} sections downloaded, file has {len(want)} to download"
            return False
        for (smap, data), i in zip(self.mtk_sections, want):
            base = 32 + 64 + 64 * i
            off, dlsize = struct.unpack_from("<I", fw, base + 4)[0], struct.unpack_from("<I", fw, base + 16)[0]
            if smap != fw[base + 12:base + 12 + 53]:
                res["error"] = f"section {i}: map bytes differ"
                return False
            if data != fw[off:off + dlsize]:
                res["error"] = f"section {i}: {len(data)} bytes differ from the file's {dlsize}"
                return False
            res["bytes"] += len(data)
        res["ok"] = True
        self.log(f"mtk: firmware verified: {len(want)} of {n} sections (the rest are empty), {res['bytes']} bytes")
        return True

    # -- HCI commands ------------------------------------------------------------
    def command(self, pkt):
        if len(pkt) < 3 or len(pkt) != 3 + pkt[2]:
            self.violate(f"malformed command {pkt.hex()}")
            return
        op, p = u16(pkt), pkt[3:]
        self.stats["commands"] += 1
        h = self.stats["cmd_hist"]
        h[op] = h.get(op, 0) + 1
        if self.p == "mtk" and op == 0xFC6F:
            self.mtk_wmt(p)   # vendor: answered on the control pipe, no Command Complete
            return
        if self.hung:
            return
        if not self.mtk_ready:
            return            # MT7921 without firmware: the ROM does not answer
        if self.cmd_pending:
            self.violate(f"command {op:04x} sent while one was outstanding (credit 1)")
        self.cmd_pending = True
        fn = getattr(self, f"cmd_{op:04x}", None)
        if fn:
            fn(op, p)
        else:
            self.cc(op, b"\x00")  # accepted, no return parameters needed by our host

    # baseband / info
    def cmd_0c03(self, op, p):   # Reset
        for l in list(self.links.values()):
            l.peer.on_disconnect(l, 0x16)
        keep = self.stats
        self.power_on()
        self.stats = keep
        self.mtk_ready = True
        self.cc(op)

    def cmd_1001(self, op, p):   # Read Local Version Information
        ver, manu = (6, 10) if self.p == "csr" else (11, 70)
        self.cc(op, bytes([0, ver]) + p16(0x22BB) + bytes([ver]) + p16(manu) + p16(0x22BB))

    def cmd_1003(self, op, p):   # Read Local Supported Features
        f = bytearray(8)
        f[4] |= 0x40           # LE supported (controller)
        f[6] |= 0x08           # Secure Simple Pairing
        f[3] |= 0x00
        self.cc(op, b"\x00" + bytes(f))

    def cmd_1005(self, op, p):   # Read Buffer Size
        self.cc(op, b"\x00" + p16(self.br_buf) + b"\x00" + p16(self.nbuf) + p16(0))

    def cmd_1009(self, op, p):   # Read BD_ADDR
        self.cc(op, b"\x00" + self.addr)

    def cmd_2002(self, op, p):   # LE Read Buffer Size
        self.cc(op, b"\x00" + p16(self.le_buf) + bytes([self.nbuf]))

    def cmd_2003(self, op, p):   # LE Read Local Supported Features
        self.cc(op, b"\x00" + bytes(8))

    def cmd_0c1a(self, op, p):   # Write Scan Enable
        self.page_scan = bool(p[0] & 2)
        self.cc(op)

    # LE scanning and connections
    def cmd_200b(self, op, p):   # LE Set Scan Parameters
        self.scan_active = p[0] == 1
        self.cc(op)

    def cmd_200c(self, op, p):   # LE Set Scan Enable
        self.scan = p[0] == 1
        self.cc(op)

    def cmd_200d(self, op, p):   # LE Create Connection
        if self.create:
            self.cs(op, 0x0C)    # command disallowed
            return
        policy, ptype, paddr = p[4], p[5], p[6:12]
        if policy != 0:
            self.cs(op, 0x12)
            return
        self.create = (bytes(paddr), ptype)
        self.cs(op)

    def cmd_200e(self, op, p):   # LE Create Connection Cancel
        if not self.create:
            self.cc(op, b"\x0C")
            return
        self.create = None
        self.cc(op)
        self.le_meta(0x01, bytes([0x02]) + bytes(17))

    def cmd_2013(self, op, p):   # LE Connection Update
        h = u16(p) & 0xFFF
        self.cs(op, 0 if h in self.links else 0x02)
        if h in self.links:
            self.le_meta(0x03, b"\x00" + p16(h) + p[2:4] + p[6:8] + p[8:10])

    def cmd_2019(self, op, p):   # LE Enable Encryption
        h = u16(p) & 0xFFF
        link = self.links.get(h)
        if not link or link.transport != "le":
            self.cs(op, 0x02)
            return
        rand, ediv, ltk = p[2:10], u16(p, 10), bytes(p[12:28])
        self.cs(op)
        want = link.peer.ltk_for(link, rand, ediv)
        if want is None:
            self.event(0x08, bytes([0x06]) + p16(h) + b"\x00")   # PIN or Key Missing
            link.peer.on_encrypt_failed(link)
        elif want != ltk:
            self.log(f"LE encryption: host key {ltk.hex()} != device key {want.hex()}: MIC failure")
            self.disconnect(link, 0x3D, notify_peer=True)
        else:
            link.encrypted = True
            link.key = ltk
            self.event(0x08, b"\x00" + p16(h) + b"\x01")
            link.peer.on_encrypted(link)

    def cmd_0406(self, op, p):   # Disconnect
        h = u16(p) & 0xFFF
        link = self.links.get(h)
        if not link:
            self.cs(op, 0x02)
            return
        self.cs(op)
        self.disconnect(link, 0x16, notify_peer=True, reason_to_host=0x16)

    # classic
    def cmd_0401(self, op, p):   # Inquiry
        self.cs(op)
        self.inquiry_until = time.time() + p[3] * 1.28 / 4  # shortened: a quarter of the requested length
        for peer in self.peers:
            if isinstance(peer, ClassicHidDevice) and peer.discoverable:
                self.later(150, lambda peer=peer: self.inquiry_result(peer))

    def inquiry_result(self, peer):
        if time.time() > self.inquiry_until:
            return
        eir = bytes([len(peer.name) + 1, 0x09]) + peer.name.encode()
        eir = eir + bytes(240 - len(eir))
        self.event(0x2F, b"\x01" + peer.addr + b"\x01\x00" + peer.cod + p16(0x1234) + b"\xC8" + eir)

    def cmd_0402(self, op, p):   # Inquiry Cancel
        self.inquiry_until = 0
        self.cc(op)

    def cmd_0405(self, op, p):   # Create Connection
        bd = bytes(p[0:6])
        peer = self.find(bd)
        self.cs(op)
        if peer is not None and getattr(peer, "link", None) is not None:
            self.later(20, lambda: self.event(0x03, b"\x0b" + p16(0) + bd + b"\x01\x00"))  # connection exists
            return
        if not peer or not isinstance(peer, ClassicHidDevice) or not peer.connectable:
            self.later(200, lambda: self.event(0x03, b"\x04" + p16(0) + bd + b"\x01\x00"))  # page timeout
            return
        self.later(30, lambda: self.br_connect(peer, incoming=False))

    def br_connect(self, peer, incoming):
        h = self.alloc(peer, "br")
        self.event(0x03, b"\x00" + p16(h.handle) + peer.addr + b"\x01\x00")
        peer.on_connect(h, incoming=incoming)

    def cmd_0409(self, op, p):   # Accept Connection Request
        bd = bytes(p[0:6])
        peer = self.find(bd)
        self.cs(op)
        if peer:
            self.later(20, lambda: self.br_connect(peer, incoming=True))

    def cmd_040a(self, op, p):   # Reject Connection Request
        self.cs(op)
        bd = bytes(p[0:6])
        self.event(0x03, bytes([p[6]]) + p16(0) + bd + b"\x01\x00")

    def cmd_0411(self, op, p):   # Authentication Requested
        h = u16(p) & 0xFFF
        link = self.links.get(h)
        if not link or link.transport != "br":
            self.cs(op, 0x02)
            return
        self.cs(op)
        self.ssp[link.peer.addr] = {"link": link, "initiator": "host"}
        self.event(0x17, link.peer.addr)            # Link Key Request

    def cmd_040b(self, op, p):   # Link Key Request Reply
        bd, key = bytes(p[0:6]), bytes(p[6:22])
        self.cc(op, b"\x00" + bd)
        st = self.ssp.pop(bd, None)
        peer = self.find(bd)
        if not st or not peer:
            return
        link = st["link"]
        ok = peer.link_key == key
        if st["initiator"] == "host":
            self.event(0x06, bytes([0 if ok else 0x05]) + p16(link.handle))
        if ok:
            link.authenticated = True
            if st["initiator"] == "device":
                peer.on_authenticated(link)
        elif st["initiator"] == "device":
            self.disconnect(link, 0x05, notify_peer=True, reason_to_host=0x05)

    def cmd_040c(self, op, p):   # Link Key Request Negative Reply
        bd = bytes(p[0:6])
        self.cc(op, b"\x00" + bd)
        st = self.ssp.get(bd)
        if not st:
            return
        if st["initiator"] == "device":     # the device expected a bond we no longer have
            self.ssp.pop(bd)
            self.disconnect(st["link"], 0x06, notify_peer=True, reason_to_host=0x06)
            return
        self.event(0x31, bd)                         # IO Capability Request

    def cmd_042b(self, op, p):   # IO Capability Request Reply
        bd = bytes(p[0:6])
        self.cc(op, b"\x00" + bd)
        st = self.ssp.get(bd)
        peer = self.find(bd)
        if not st or not peer:
            return
        st["host_io"], st["host_auth"] = p[6], p[8]
        self.event(0x32, bd + bytes([peer.io_cap, 0, 0x05]))  # IO Capability Response
        if peer.io_cap == 2 and p[6] in (0, 1, 4):  # device types, host displays
            st["passkey"] = int.from_bytes(os.urandom(4), "little") % 1000000
            st["method"] = "passkey"
            self.event(0x3B, bd + struct.pack("<I", st["passkey"]))   # User Passkey Notification
            peer.passkey_wanted(lambda entered, bd=bd: self.ssp_passkey(bd, entered))
        else:
            st["method"] = "justworks"
            self.event(0x33, bd + struct.pack("<I", 123456))         # User Confirmation Request

    def ssp_passkey(self, bd, entered):
        with self.lock:
            st = self.ssp.get(bd)
            if st:
                self.ssp_done(bd, entered == st["passkey"])

    def cmd_042c(self, op, p):   # User Confirmation Request Reply
        bd = bytes(p[0:6])
        self.cc(op, b"\x00" + bd)
        if bd in self.ssp:
            self.ssp_done(bd, True)

    def cmd_042d(self, op, p):   # User Confirmation Request Negative Reply
        bd = bytes(p[0:6])
        self.cc(op, b"\x00" + bd)
        if bd in self.ssp:
            self.ssp_done(bd, False)

    def ssp_done(self, bd, ok):
        st = self.ssp.pop(bd)
        link, peer = st["link"], self.find(bd)
        self.event(0x36, bytes([0 if ok else 0x05]) + bd)            # Simple Pairing Complete
        if ok:
            key = os.urandom(16)
            peer.link_key = key
            ktype = 0x08 if st.get("method") == "passkey" else 0x07  # authenticated / unauthenticated P-256
            self.event(0x18, bd + key + bytes([ktype]))               # Link Key Notification
            link.authenticated = True
        self.event(0x06, bytes([0 if ok else 0x05]) + p16(link.handle))  # Authentication Complete
        peer.on_pairing_result(ok)

    def cmd_0413(self, op, p):   # Set Connection Encryption
        h = u16(p) & 0xFFF
        link = self.links.get(h)
        if not link or link.transport != "br":
            self.cs(op, 0x02)
            return
        if not getattr(link, "authenticated", False):
            self.cs(op, 0x0C)
            return
        self.cs(op)
        link.encrypted = bool(p[2])
        self.event(0x08, b"\x00" + p16(h) + (b"\x02" if p[2] else b"\x00"))
        link.peer.on_encrypted(link)

    # -- links -------------------------------------------------------------------
    def alloc(self, peer, transport):
        link = Link(self.next_handle, peer, transport)
        self.next_handle += 1
        self.links[link.handle] = link
        return link

    def find(self, bd):
        for p in self.peers:
            if p.addr == bd:
                return p
        return None

    def disconnect(self, link, reason, notify_peer=False, reason_to_host=None):
        if link.handle not in self.links:
            return
        del self.links[link.handle]
        self.event(0x05, b"\x00" + p16(link.handle) + bytes([reason_to_host if reason_to_host is not None else reason]))
        if notify_peer:
            link.peer.on_disconnect(link, reason)

    def peer_disconnect(self, link, reason=0x13):
        """The device ends the connection (sleep, power off)."""
        with self.lock:
            if link.handle in self.links:
                del self.links[link.handle]
                self.event(0x05, b"\x00" + p16(link.handle) + bytes([reason]))

    def device_initiated_auth(self, link):
        self.ssp[link.peer.addr] = {"link": link, "initiator": "device"}
        self.event(0x17, link.peer.addr)

    def device_page(self, peer):
        """A bonded classic device pages the host (HID reconnect)."""
        with self.lock:
            if not self.page_scan:
                return False
            self.event(0x04, peer.addr + peer.cod + b"\x01")   # Connection Request
            return True

    # -- ACL ---------------------------------------------------------------------
    def acl_packet(self, pkt):
        hdr = u16(pkt)
        h, pb = hdr & 0xFFF, (hdr >> 12) & 3
        data = pkt[4:]
        self.stats["acl_out"] += 1
        link = self.links.get(h)
        lim = self.le_buf if link and link.transport == "le" else self.br_buf
        if len(data) > lim:
            self.violate(f"ACL packet of {len(data)} bytes on handle {h:03x} (buffer {lim})")
        self.outstanding += 1
        if self.outstanding > self.nbuf:
            self.violate(f"{self.outstanding} ACL packets outstanding (controller has {self.nbuf} buffers)")
        # Completed right away (as if transmitted).
        self.outstanding -= 1
        self.event(0x13, b"\x01" + p16(h) + p16(1))
        if not link:
            return
        if pb in (0, 2):
            if len(data) < 4:
                self.violate("L2CAP start fragment shorter than its header")
                return
            link.rx = {"need": u16(data) + 4, "buf": bytearray(data)}
        elif pb == 1:
            if not link.rx:
                self.violate("continuation fragment without a start")
                return
            link.rx["buf"] += data
        if link.rx and len(link.rx["buf"]) >= link.rx["need"]:
            frame = bytes(link.rx["buf"])
            link.rx = {}
            if len(frame) != u16(frame) + 4:
                self.violate(f"L2CAP frame length {len(frame)} != header {u16(frame) + 4}")
            link.peer.on_l2cap(link, u16(frame, 2), frame[4:4 + u16(frame)])

    def send_l2cap(self, link, cid, payload):
        if link.handle not in self.links:
            return
        frame = p16(len(payload)) + p16(cid) + payload
        lim = self.le_buf if link.transport == "le" else self.br_buf
        first = True
        while frame:
            part, frame = frame[:lim], frame[lim:]
            pb = 2 if first else 1
            self.acl_in += p16(link.handle | (pb << 12)) + p16(len(part)) + part
            self.stats["acl_in"] += 1
            first = False

    # -- time --------------------------------------------------------------------
    def tick(self):
        with self.lock:
            now = time.time()
            due = [t for t in self.timers if t[0] <= now]
            self.timers = [t for t in self.timers if t[0] > now]
            for _, fn in due:
                fn()
            if not self.mtk_ready or self.hung:
                return
            if self.create:
                addr, _ = self.create
                peer = self.find(addr)
                if peer and isinstance(peer, LeHidDevice) and peer.advertising and not peer.link:
                    self.create = None
                    link = self.alloc(peer, "le")
                    peer.advertising = False
                    self.le_meta(0x01, b"\x00" + p16(link.handle) + b"\x00" + bytes([peer.addr_type]) + peer.addr +
                                 p16(24) + p16(0) + p16(200) + b"\x00")
                    peer.on_connect(link)
            if self.scan and now - self.last_adv > 0.15:
                self.last_adv = now
                for peer in self.peers:
                    if isinstance(peer, LeHidDevice) and peer.advertising and not peer.link:
                        ad = peer.adv_data()
                        self.le_meta(0x02, b"\x01\x00" + bytes([peer.addr_type]) + peer.addr + bytes([len(ad)]) +
                                     ad + b"\xC4")
                        if self.scan_active:
                            sd = bytes([len(peer.name) + 1, 0x09]) + peer.name.encode()
                            self.le_meta(0x02, b"\x01\x04" + bytes([peer.addr_type]) + peer.addr + bytes([len(sd)]) +
                                         sd + b"\xC4")


# ---- L2CAP + ATT + SMP: an LE HID peripheral ---------------------------------------

ATT_CID, LESIG_CID, SMP_CID = 4, 5, 6


class Attr:
    def __init__(self, handle, uuid, value=b"", read=True, write=False, enc=False, on_write=None):
        self.handle, self.uuid, self.value = handle, uuid, value
        self.read, self.write, self.enc, self.on_write = read, write, enc, on_write


class LeHidDevice:
    """An LE HID-over-GATT keyboard or mouse (see the module docstring)."""

    def __init__(self, ctl, kind, name, addr, addr_type=1, sc=True, io_cap=None, log=None):
        self.ctl, self.kind, self.name = ctl, kind, name
        self.addr, self.addr_type = addr_bytes(addr), addr_type
        self.sc = sc
        self.io_cap = io_cap if io_cap is not None else (2 if kind == "keyboard" else 3)
        self.log = log or (lambda *a: None)
        self.advertising = False
        self.discoverable = False
        self.link = None
        self.bond = None        # {"host": addr, "ltk": HCI-order, "ediv":, "rand":, "irk":}
        self.battery = 87
        self.passkey = None     # what "the user typed"
        self.passkey_cb = None
        self.smp = None
        self.pairings = []      # results: (ok, reason)
        self.reports_sent = 0
        self.leds = None
        self.coc = {}           # LE credit-based echo channels
        self.build_db()

    # -- GATT database -----------------------------------------------------------
    def build_db(self):
        db = []

        def svc(uuid):
            db.append(Attr(len(db) + 1, 0x2800, p16(uuid)))

        def char(uuid, props, value=b"", enc=False, write=False, on_write=None):
            h = len(db) + 1
            db.append(Attr(h, 0x2803, bytes([props]) + p16(h + 1) + p16(uuid)))
            a = Attr(h + 1, uuid, value, write=write, enc=enc, on_write=on_write)
            db.append(a)
            return a

        def desc(uuid, value=b"", write=False, enc=False):
            a = Attr(len(db) + 1, uuid, value, write=write, enc=enc)
            db.append(a)
            return a
        svc(0x1800)
        char(0x2A00, 0x02, self.name.encode())
        char(0x2A01, 0x02, p16(0x03C1 if self.kind == "keyboard" else 0x03C2))
        svc(0x180A)
        char(0x2A50, 0x02, bytes([2]) + p16(0x1209) + p16(0x0001 if self.kind == "keyboard" else 0x0002) + p16(0x0100))
        svc(0x180F)
        self.batt = char(0x2A19, 0x12, bytes([self.battery]), enc=True)
        self.batt_cccd = desc(0x2902, b"\x00\x00", write=True)
        svc(0x1812)
        char(0x2A4A, 0x02, p16(0x0111) + b"\x00\x02", enc=True)
        char(0x2A4B, 0x02, KBD_MAP if self.kind == "keyboard" else MOUSE_MAP, enc=True)
        char(0x2A4E, 0x06, b"\x01", enc=True, write=True)
        char(0x2A4C, 0x04, b"\x00", enc=True, write=True)
        if self.kind == "keyboard":
            self.in_rep = char(0x2A4D, 0x12, bytes(8), enc=True)
            self.in_cccd = desc(0x2902, b"\x00\x00", write=True)
            desc(0x2908, b"\x01\x01")
            char(0x2A4D, 0x0E, b"\x00", enc=True, write=True, on_write=self.on_leds)
            desc(0x2908, b"\x01\x02")
            self.cons = char(0x2A4D, 0x12, bytes(2), enc=True)
            desc(0x2902, b"\x00\x00", write=True)
            desc(0x2908, b"\x03\x01")
        else:
            self.in_rep = char(0x2A4D, 0x12, bytes(5), enc=True)
            self.in_cccd = desc(0x2902, b"\x00\x00", write=True)
            desc(0x2908, b"\x02\x01")
        char(0x2A4D, 0x1A, bytes(19), enc=True, write=True)
        desc(0x2902, b"\x00\x00", write=True)
        desc(0x2908, b"\x11\x01")
        self.db = db

    def on_leds(self, value):
        self.leds = value[0] if value else 0
        self.log(f"{self.name}: LED output report {self.leds:#x}")

    # -- advertising ---------------------------------------------------------------
    def adv_data(self):
        flags = 0x06 if self.discoverable else 0x04  # general discoverable / BR-EDR not supported
        ad = bytes([2, 0x01, flags]) + bytes([3, 0x19]) + self.db[4].value + bytes([3, 0x03]) + p16(0x1812)
        if self.discoverable:
            ad += bytes([len(self.name) + 1, 0x09]) + self.name.encode()
        return ad[:31]

    def start_pairing_mode(self):
        with self.ctl.lock:
            self.discoverable = True
            self.advertising = True

    def wake(self):
        """Bonded and asleep: advertise (connectable, not discoverable)."""
        with self.ctl.lock:
            self.discoverable = False
            self.advertising = True

    def sleep(self):
        with self.ctl.lock:
            self.advertising = False
            if self.link:
                link = self.link
                self.link = None
                self.smp = None
                self.ctl.peer_disconnect(link, 0x13)

    # -- controller callbacks -------------------------------------------------------
    def on_connect(self, link):
        self.link = link
        self.mtu = 23
        self.smp = None
        self.coc = {}
        self.log(f"{self.name}: connected (handle {link.handle:#x})")
        if self.kind == "mouse":   # like many mice: ask for other connection parameters
            self.sig(0x12, 1, p16(6) + p16(12) + p16(0) + p16(200))

    def on_disconnect(self, link, reason):
        if self.link is link:
            self.link = None
            self.smp = None
            self.log(f"{self.name}: disconnected (reason {reason:#x})")
            if self.bond:
                self.advertising = True   # bonded devices come back by themselves

    def ltk_for(self, link, rand, ediv):
        if self.smp and self.smp.get("stk") is not None:   # encryption during pairing
            return self.smp["stk"]
        if not self.bond:
            return None
        if self.bond["sc"]:
            return self.bond["ltk"] if (rand == bytes(8) and ediv == 0) else None
        return self.bond["ltk"] if (rand == self.bond["rand"] and ediv == self.bond["ediv"]) else None

    def on_encrypt_failed(self, link):
        pass

    def on_encrypted(self, link):
        self.log(f"{self.name}: link encrypted")
        if self.smp and self.smp.get("stk") is not None:
            self.smp["stk"] = None
            self.distribute_keys()

    # -- L2CAP -----------------------------------------------------------------------
    def send(self, cid, payload):
        if self.link:
            self.ctl.send_l2cap(self.link, cid, payload)

    def sig(self, code, ident, data):
        self.send(LESIG_CID, bytes([code, ident]) + p16(len(data)) + data)

    def on_l2cap(self, link, cid, data):
        if link is not self.link:
            return
        if cid == ATT_CID:
            self.att(data)
        elif cid == SMP_CID:
            self.smp_pdu(data)
        elif cid == LESIG_CID:
            self.lesig(data)
        elif cid in self.coc:
            self.coc_data(cid, data)

    def lesig(self, d):
        if len(d) < 4:
            return
        code, ident, ln = d[0], d[1], u16(d, 2)
        body = d[4:4 + ln]
        if code == 0x13:    # Connection Parameter Update Response
            self.log(f"{self.name}: parameter update {'accepted' if u16(body) == 0 else 'rejected'}")
        elif code == 0x14:  # LE Credit Based Connection Request
            psm, scid, mtu, mps, credits = u16(body), u16(body, 2), u16(body, 4), u16(body, 6), u16(body, 8)
            if psm != 0x0081:
                self.sig(0x15, ident, p16(0) + p16(0) + p16(0) + p16(0) + p16(0x0002))  # PSM not supported
                return
            dcid = 0x0040 + len(self.coc)
            self.coc[dcid] = {"peer": scid, "mtu": mtu, "mps": mps, "tx": credits, "rx": 8, "sdu": None,
                              "out": [], "echoed": 0}
            self.sig(0x15, ident, p16(dcid) + p16(512) + p16(64) + p16(8) + p16(0))
        elif code == 0x16:  # Flow Control Credit
            cid = u16(body)
            for c in self.coc.values():
                if c["peer"] == cid:
                    c["tx"] += u16(body, 2)
                    self.coc_flush(c)
        elif code == 0x06:  # Disconnection Request
            dcid, scid = u16(body), u16(body, 2)
            self.coc.pop(dcid, None)
            self.sig(0x07, ident, p16(dcid) + p16(scid))
        elif code == 0x01:
            pass
        else:
            self.sig(0x01, ident, p16(0))  # command not understood

    def coc_data(self, cid, data):
        c = self.coc[cid]
        c["rx"] -= 1
        if c["rx"] < 0:
            self.ctl.violate("host sent an LE CoC K-frame without credits")
        if c["sdu"] is None:
            if len(data) < 2:
                return
            c["need"], c["sdu"] = u16(data), bytearray(data[2:])
        else:
            c["sdu"] += data
        if c["rx"] <= 4:
            c["rx"] += 4
            self.sig(0x16, 0x77, p16(cid) + p16(4))
        if len(c["sdu"]) >= c["need"]:
            sdu = bytes(c["sdu"])
            c["sdu"] = None
            c["echoed"] += 1
            # Echo it back reversed, segmented to the host's MPS.
            seg = p16(len(sdu)) + bytes(reversed(sdu))
            while seg:
                c["out"].append(seg[:c["mps"]])
                seg = seg[c["mps"]:]
            self.coc_flush(c)

    def coc_flush(self, c):
        while c["out"] and c["tx"] > 0:
            c["tx"] -= 1
            self.send(c["peer"], c["out"].pop(0))

    # -- ATT server --------------------------------------------------------------------
    def att_err(self, op, handle, code):
        self.send(ATT_CID, bytes([0x01, op]) + p16(handle) + bytes([code]))

    def sec_ok(self, a):
        return not a.enc or (self.link and self.link.encrypted)

    def sec_err(self):
        return 0x0F if self.bond else 0x05   # insufficient encryption / authentication

    def att(self, d):
        if not d:
            return
        op = d[0]
        db = self.db
        if op == 0x02:      # Exchange MTU
            self.mtu = min(max(u16(d, 1), 23), 247)
            self.send(ATT_CID, b"\x03" + p16(247))
        elif op == 0x10:    # Read By Group Type
            s, e, t = u16(d, 1), u16(d, 3), u16(d, 5)
            svcs = [a for a in db if a.uuid == 0x2800 and s <= a.handle <= e]
            if t != 0x2800 or not svcs:
                return self.att_err(op, s, 0x0A)
            out = b""
            for a in svcs:
                end = next((b.handle - 1 for b in db if b.uuid == 0x2800 and b.handle > a.handle), len(db))
                ent = p16(a.handle) + p16(end) + a.value
                if 2 + len(out) + len(ent) > self.mtu:
                    break
                out += ent
            self.send(ATT_CID, bytes([0x11, 6]) + out)
        elif op == 0x08:    # Read By Type
            s, e, t = u16(d, 1), u16(d, 3), u16(d, 5)
            found = [a for a in db if a.uuid == t and s <= a.handle <= e]
            if not found:
                return self.att_err(op, s, 0x0A)
            if not self.sec_ok(found[0]):
                return self.att_err(op, found[0].handle, self.sec_err())
            ln = len(found[0].value)
            out = b""
            for a in found:
                if len(a.value) != ln or not self.sec_ok(a):
                    break
                ent = p16(a.handle) + a.value
                if 2 + len(out) + len(ent) > self.mtu:
                    break
                out += ent
            self.send(ATT_CID, bytes([0x09, ln + 2]) + out)
        elif op == 0x04:    # Find Information
            s, e = u16(d, 1), u16(d, 3)
            found = [a for a in db if s <= a.handle <= e]
            if not found or s == 0 or s > e:
                return self.att_err(op, s, 0x0A if s and s <= e else 0x01)
            out = b""
            for a in found:
                if 2 + len(out) + 4 > self.mtu:
                    break
                out += p16(a.handle) + p16(a.uuid)
            self.send(ATT_CID, b"\x05\x01" + out)
        elif op in (0x0A, 0x0C):  # Read, Read Blob
            hnd = u16(d, 1)
            off = u16(d, 3) if op == 0x0C else 0
            a = db[hnd - 1] if 1 <= hnd <= len(db) else None
            if not a:
                return self.att_err(op, hnd, 0x01)
            if not self.sec_ok(a):
                return self.att_err(op, hnd, self.sec_err())
            if off > len(a.value):
                return self.att_err(op, hnd, 0x07)
            self.send(ATT_CID, bytes([op + 1]) + a.value[off:off + self.mtu - 1])
        elif op in (0x12, 0x52):  # Write Request / Command
            hnd = u16(d, 1)
            a = db[hnd - 1] if 1 <= hnd <= len(db) else None
            if not a or not a.write:
                if op == 0x12:
                    self.att_err(op, hnd, 0x03 if a else 0x01)
                return
            if not self.sec_ok(a):
                if op == 0x12:
                    self.att_err(op, hnd, self.sec_err())
                return
            a.value = bytes(d[3:])
            if a.on_write:
                a.on_write(a.value)
            if op == 0x12:
                self.send(ATT_CID, b"\x13")
        elif op == 0x1E:    # Handle Value Confirmation
            pass
        elif op & 0x40:     # commands get no response
            pass
        else:
            self.att_err(op, 0, 0x06)

    def notify(self, attr, cccd, value):
        attr.value = value
        if self.link and self.link.encrypted and cccd.value[:1] == b"\x01":
            self.send(ATT_CID, b"\x1B" + p16(attr.handle) + value)
            self.reports_sent += 1
            return True
        return False

    def set_battery(self, level):
        with self.ctl.lock:
            self.battery = level
            self.notify(self.batt, self.batt_cccd, bytes([level]))

    # -- typing / moving ---------------------------------------------------------------
    def can_report(self):
        with self.ctl.lock:
            return bool(self.link and self.link.encrypted and self.in_cccd.value[:1] == b"\x01")

    def key_report(self, mods, keys):
        with self.ctl.lock:
            rep = bytes([mods, 0]) + bytes(keys[:6]) + bytes(6 - len(keys[:6]))
            return self.notify(self.in_rep, self.in_cccd, rep)

    def mouse_report(self, buttons=0, dx=0, dy=0, wheel=0):
        with self.ctl.lock:
            x, y = dx & 0xFFF, dy & 0xFFF
            rep = bytes([buttons & 0x1F, x & 0xFF, (x >> 8) | ((y & 0xF) << 4), y >> 4, wheel & 0xFF])
            return self.notify(self.in_rep, self.in_cccd, rep)

    # -- SMP responder ---------------------------------------------------------------
    def smp_send(self, code, payload=b""):
        self.send(SMP_CID, bytes([code]) + payload)

    def smp_fail(self, reason, why):
        self.log(f"{self.name}: pairing failed: {why} (reason {reason:#x})")
        self.smp_send(0x05, bytes([reason]))
        self.pairings.append((False, why))
        self.smp = None

    def passkey_wanted(self, cb):
        """Called when the device must 'type' a passkey; enter_passkey() answers."""
        self.passkey_cb = cb
        if self.passkey is not None:
            pk, self.passkey = self.passkey, None
            cb(pk)

    def enter_passkey(self, pk):
        with self.ctl.lock:
            if self.passkey_cb:
                cb, self.passkey_cb = self.passkey_cb, None
                cb(pk)
            else:
                self.passkey = pk

    def smp_pdu(self, d):
        if not d:
            return
        code = d[0]
        s = self.smp
        if code == 0x01:    # Pairing Request
            if len(d) != 7:
                return self.smp_fail(0x0A, "bad pairing request")
            ioa, oob, auth, maxk, ikd, rkd = d[1], d[2], d[3], d[4], d[5], d[6]
            sc = bool(auth & 0x08) and self.sc
            my_auth = 0x01 | (0x04 if self.io_cap != 3 else 0) | (0x08 if self.sc else 0)
            my_rkd = rkd & (0x02 | (0x00 if sc else 0x01))
            my_ikd = ikd & 0x02
            pres = bytes([0x02, self.io_cap, 0, my_auth, 16, my_ikd, my_rkd])
            mitm = bool((auth | my_auth) & 0x04)
            passkey = mitm and self.io_cap == 2 and ioa in (0, 1, 4)
            self.smp = s = {"sc": sc, "preq": bytes(d), "pres": pres, "passkey": passkey, "round": 0,
                            "ikd": my_ikd, "rkd": my_rkd, "stk": None, "pk": None, "got": set()}
            self.smp_send(0x02, pres[1:])
            if passkey:
                self.passkey_wanted(self.smp_got_passkey)
            self.log(f"{self.name}: pairing request: {'Secure Connections' if sc else 'legacy'}, "
                     f"{'passkey entry' if passkey else 'Just Works'}")
            return
        if not s:
            return self.smp_send(0x05, b"\x08")   # unspecified reason
        if code == 0x05:
            self.pairings.append((False, f"host reported failure {d[1:2].hex()}"))
            self.smp = None
            return
        if s["sc"]:
            self.smp_sc(code, d[1:])
        else:
            self.smp_legacy(code, d[1:])

    def host_addr(self):
        return bytes([0]) + rev(self.ctl.addr)    # public address, MSB-first

    def my_addr(self):
        return bytes([self.addr_type]) + rev(self.addr)

    def smp_got_passkey(self, pk):
        s = self.smp
        if not s:
            return
        s["pk"] = pk
        self.log(f"{self.name}: user typed passkey {pk:06d}")
        if s.get("pending"):
            pend, s["pending"] = s["pending"], None
            for code, body in pend:
                (self.smp_sc if s["sc"] else self.smp_legacy)(code, body)

    def smp_sc(self, code, b):
        s = self.smp
        if code == 0x0C:    # Public Key
            pax, pay = int.from_bytes(rev(b[:32]), "big"), int.from_bytes(rev(b[32:64]), "big")
            if not bc.on_curve((pax, pay)):
                return self.smp_fail(0x0A, "host public key not on the curve")
            s["pka"] = (pax, pay)
            s["skb"], s["pkb"] = bc.keygen()
            if s["pka"] == s["pkb"]:
                return self.smp_fail(0x0A, "host reflected our key")
            s["dh"] = bc.dhkey(s["skb"], s["pka"])
            x, y = s["pkb"]
            self.smp_send(0x0C, rev(x.to_bytes(32, "big")) + rev(y.to_bytes(32, "big")))
            if not s["passkey"]:
                s["nb"] = os.urandom(16)
                cb = bc.f4(x.to_bytes(32, "big"), pax.to_bytes(32, "big"), s["nb"], 0)
                self.smp_send(0x03, rev(cb))
            return
        PKax = s["pka"][0].to_bytes(32, "big") if "pka" in s else None
        PKbx = s["pkb"][0].to_bytes(32, "big") if "pkb" in s else None
        if code == 0x03:    # Pairing Confirm (passkey round)
            if not s["passkey"]:
                return self.smp_fail(0x08, "unexpected confirm")
            if s["pk"] is None:
                s.setdefault("pending", [])
                s["pending"] = (s["pending"] or []) + [(code, b)]
                return
            s["ca"] = rev(b[:16])
            r = 0x80 | ((s["pk"] >> s["round"]) & 1)
            s["nb"] = os.urandom(16)
            self.smp_send(0x03, rev(bc.f4(PKbx, PKax, s["nb"], r)))
        elif code == 0x04:  # Pairing Random
            na = rev(b[:16])
            if s["passkey"]:
                if s["pk"] is None:
                    s["pending"] = (s.get("pending") or []) + [(code, b)]
                    return
                r = 0x80 | ((s["pk"] >> s["round"]) & 1)
                if bc.f4(PKax, PKbx, na, r) != s.get("ca"):
                    return self.smp_fail(0x04, f"confirm value mismatch in passkey round {s['round'] + 1}")
                s["round"] += 1
            s["na"] = na
            self.smp_send(0x04, rev(s["nb"]))
        elif code == 0x0D:  # DHKey Check
            ea = rev(b[:16])
            r = (s["pk"] or 0).to_bytes(16, "big") if s["passkey"] else bytes(16)
            if s["passkey"] and s["round"] != 20:
                return self.smp_fail(0x08, f"DHKey check after {s['round']} rounds")
            A, B = self.host_addr(), self.my_addr()
            mk, ltk = bc.f5(s["dh"], s["na"], s["nb"], A, B)
            ioa = bytes([s["preq"][3], s["preq"][2], s["preq"][1]])
            iob = bytes([s["pres"][3], s["pres"][2], s["pres"][1]])
            if bc.f6(mk, s["na"], s["nb"], r, ioa, A, B) != ea:
                return self.smp_fail(0x0B, "DHKey check failed")
            self.smp_send(0x0D, rev(bc.f6(mk, s["nb"], s["na"], r, iob, B, A)))
            s["ltk"] = rev(ltk)
            s["stk"] = s["ltk"]        # the host now starts encryption with it
            s["auth"] = s["passkey"]
        else:
            self.smp_keys(code, b)

    def smp_legacy(self, code, b):
        s = self.smp
        tk = (s["pk"] or 0).to_bytes(16, "big") if s["passkey"] else bytes(16)
        ia, ra = rev(self.ctl.addr), rev(self.addr)
        preq, pres = rev(s["preq"]), rev(s["pres"])
        if code == 0x03:
            if s["passkey"] and s["pk"] is None:
                s["pending"] = (s.get("pending") or []) + [(code, b)]
                return
            s["mconf"] = rev(b[:16])
            s["srand"] = os.urandom(16)
            self.smp_send(0x03, rev(bc.c1(tk, s["srand"], preq, pres, 0, ia, self.addr_type, ra)))
        elif code == 0x04:
            if s["passkey"] and s["pk"] is None:
                s["pending"] = (s.get("pending") or []) + [(code, b)]
                return
            mrand = rev(b[:16])
            if bc.c1(tk, mrand, preq, pres, 0, ia, self.addr_type, ra) != s.get("mconf"):
                return self.smp_fail(0x04, "confirm value mismatch (legacy)")
            self.smp_send(0x04, rev(s["srand"]))
            s["stk"] = rev(bc.s1(tk, s["srand"], mrand))
            s["auth"] = s["passkey"]
            s["ltk"] = os.urandom(16)
            s["ediv"] = int.from_bytes(os.urandom(2), "little")
            s["rand"] = os.urandom(8)
        else:
            self.smp_keys(code, b)

    def distribute_keys(self):
        s = self.smp
        if not s["sc"] and s["rkd"] & 0x01:
            self.smp_send(0x06, s["ltk"])
            self.smp_send(0x07, p16(s["ediv"]) + s["rand"])
        if s["rkd"] & 0x02:
            self.irk = os.urandom(16)
            self.smp_send(0x08, self.irk)
            self.smp_send(0x09, bytes([self.addr_type]) + self.addr)
        s["dist_done"] = True
        self.smp_maybe_done()

    def smp_keys(self, code, b):
        s = self.smp
        if code == 0x08:
            s["host_irk"] = bytes(b[:16])
            s["got"].add("irk")
        elif code == 0x09:
            s["got"].add("addr")
        elif code in (0x06, 0x07, 0x0A):
            s["got"].add(code)
        self.smp_maybe_done()

    def smp_maybe_done(self):
        s = self.smp
        if not s or not s.get("dist_done"):
            return
        if s["ikd"] & 0x02 and not {"irk", "addr"} <= s["got"]:
            return
        self.bond = {"host": self.ctl.addr, "ltk": s["ltk"], "ediv": s.get("ediv", 0), "rand": s.get("rand", bytes(8)),
                     "sc": s["sc"], "auth": s["auth"], "host_irk": s.get("host_irk")}
        self.pairings.append((True, "Secure Connections" if s["sc"] else "legacy"))
        self.log(f"{self.name}: bonded ({'SC' if s['sc'] else 'legacy'}, "
                 f"{'authenticated' if s['auth'] else 'unauthenticated'})")
        self.smp = None
        self.discoverable = False


# ---- a classic (BR/EDR) HID keyboard -------------------------------------------------

SDP_PSM, HIDC_PSM, HIDI_PSM = 0x0001, 0x0011, 0x0013


def de_uint(v, size):
    code = {1: 0, 2: 1, 4: 2}[size]
    return bytes([0x08 | code]) + v.to_bytes(size, "big")


def de_uuid16(v):
    return b"\x19" + v.to_bytes(2, "big")


def de_seq(*items):
    body = b"".join(items)
    return (b"\x35" + bytes([len(body)]) if len(body) < 256 else b"\x36" + len(body).to_bytes(2, "big")) + body


def de_text(s):
    return (b"\x25" + bytes([len(s)]) if len(s) < 256 else b"\x26" + len(s).to_bytes(2, "big")) + s


def de_bool(v):
    return b"\x28" + bytes([1 if v else 0])


class ClassicHidDevice:
    def __init__(self, ctl, name, addr, log=None):
        self.ctl, self.name, self.addr = ctl, name, addr_bytes(addr)
        self.log = log or (lambda *a: None)
        self.cod = bytes([0x40, 0x25, 0x00])  # peripheral, keyboard
        self.io_cap = 2                       # KeyboardOnly
        self.discoverable = False
        self.connectable = False
        self.link = None
        self.link_key = None
        self.passkey = None
        self.passkey_cb = None
        self.pairings = []
        self.chans = {}      # local cid -> {"psm", "peer", "open"}
        self.next_cid = 0x0040
        self.ident = 0x20
        self.reports_sent = 0
        self.leds = None
        self.record = self.sdp_record()
        self.psms = (SDP_PSM, HIDC_PSM, HIDI_PSM)

    def sdp_record(self):
        return de_seq(
            de_uint(0x0000, 2), de_uint(0x00010000, 4),
            de_uint(0x0001, 2), de_seq(de_uuid16(0x1124)),
            de_uint(0x0004, 2), de_seq(de_seq(de_uuid16(0x0100), de_uint(HIDC_PSM, 2)), de_seq(de_uuid16(0x0011))),
            de_uint(0x0009, 2), de_seq(de_seq(de_uuid16(0x1124), de_uint(0x0101, 2))),
            de_uint(0x000D, 2), de_seq(de_seq(de_seq(de_uuid16(0x0100), de_uint(HIDI_PSM, 2)),
                                              de_seq(de_uuid16(0x0011)))),
            de_uint(0x0100, 2), de_text(self.name.encode()),
            de_uint(0x0201, 2), de_uint(0x0111, 2),
            de_uint(0x0202, 2), de_uint(0x40, 1),
            de_uint(0x0203, 2), de_uint(0, 1),
            de_uint(0x0204, 2), de_bool(True),
            de_uint(0x0205, 2), de_bool(True),
            de_uint(0x0206, 2), de_seq(de_seq(de_uint(0x22, 1), de_text(CLASSIC_KBD_MAP))),
            de_uint(0x0207, 2), de_seq(de_seq(de_uint(0x0409, 2), de_uint(0x0100, 2))),
            de_uint(0x020C, 2), de_uint(0x0C80, 2),
            de_uint(0x020E, 2), de_bool(True),
        )

    def start_pairing_mode(self):
        with self.ctl.lock:
            self.discoverable = self.connectable = True

    def wake(self):
        """A bonded classic HID device pages the host itself."""
        with self.ctl.lock:
            self.connectable = True
            if self.link_key and not self.link:
                self.ctl.device_page(self)

    def sleep(self):
        with self.ctl.lock:
            if self.link:
                link, self.link = self.link, None
                self.chans = {}
                self.ctl.peer_disconnect(link, 0x13)

    def passkey_wanted(self, cb):
        self.passkey_cb = cb
        if self.passkey is not None:
            pk, self.passkey = self.passkey, None
            cb(pk)

    def enter_passkey(self, pk):
        with self.ctl.lock:
            if self.passkey_cb:
                cb, self.passkey_cb = self.passkey_cb, None
                cb(pk)
            else:
                self.passkey = pk

    def on_pairing_result(self, ok):
        self.pairings.append((ok, "SSP passkey"))
        self.log(f"{self.name}: SSP {'bonded' if ok else 'failed'}")
        if ok:
            self.discoverable = False

    def on_connect(self, link, incoming=False):
        self.link = link
        self.chans = {}
        self.log(f"{self.name}: connected (handle {link.handle:#x}{', it paged the host' if incoming else ''})")
        if incoming:   # we paged the host: authenticate with the stored link key
            self.ctl.later(30, lambda: self.ctl.device_initiated_auth(link) if self.link is link else None)

    def on_disconnect(self, link, reason):
        if self.link is link:
            self.link = None
            self.chans = {}
            self.log(f"{self.name}: disconnected (reason {reason:#x})")

    def on_encrypted(self, link):
        self.log(f"{self.name}: link encrypted")
        if getattr(self, "reconnecting", False):
            self.reconnecting = False
            self.open_chan(HIDC_PSM)

    def on_authenticated(self, link):
        """Device-initiated authentication (reconnect) succeeded: encrypt."""
        link.encrypted = True
        self.ctl.event(0x08, b"\x00" + p16(link.handle) + b"\x02")
        self.reconnecting = True
        self.on_encrypted(link)

    # -- L2CAP (BR/EDR signalling on CID 1) --------------------------------------------
    def send(self, cid, payload):
        if self.link:
            self.ctl.send_l2cap(self.link, cid, payload)

    def sig(self, code, ident, data):
        self.send(0x0001, bytes([code, ident]) + p16(len(data)) + data)

    def open_chan(self, psm):
        cid = self.next_cid
        self.next_cid += 1
        self.chans[cid] = {"psm": psm, "peer": None, "cfg_in": False, "cfg_out": False, "mine": True}
        self.ident = (self.ident + 1) & 0xFF or 1
        self.sig(0x02, self.ident, p16(psm) + p16(cid))

    def chan_by_psm(self, psm):
        for cid, c in self.chans.items():
            if c["psm"] == psm and c["peer"] is not None and c.get("open"):
                return cid, c
        return None, None

    def on_l2cap(self, link, cid, data):
        if link is not self.link:
            return
        if cid == 0x0001:
            off = 0
            while off + 4 <= len(data):
                code, ident, ln = data[off], data[off + 1], u16(data, off + 2)
                self.bsig(code, ident, data[off + 4:off + 4 + ln])
                off += 4 + ln
            return
        c = self.chans.get(cid)
        if not c:
            return
        if c["psm"] == SDP_PSM and not c.get("mine"):
            self.sdp(cid, c, data)
        elif c["psm"] == HIDC_PSM:
            if data and data[0] >> 4 == 0x7:      # SET_PROTOCOL
                self.send(c["peer"], b"\x00")      # HANDSHAKE successful
            elif data and data[0] >> 4 == 0x9:    # HID_CONTROL
                pass
            elif data:
                self.send(c["peer"], b"\x03")      # HANDSHAKE unsupported request
        elif c["psm"] == HIDI_PSM:
            if len(data) >= 2 and data[0] == 0xA2:  # DATA Output: LEDs
                self.leds = data[1]
                self.log(f"{self.name}: LED output report {self.leds:#x}")
        else:
            self.on_chan_data(cid, c, data)

    def bsig(self, code, ident, b):
        if code == 0x02:    # Connection Request
            psm, scid = u16(b), u16(b, 2)
            if psm not in self.psms:
                self.sig(0x03, ident, p16(0) + p16(scid) + p16(0x0002) + p16(0))
                return
            dcid = self.next_cid
            self.next_cid += 1
            self.chans[dcid] = {"psm": psm, "peer": scid, "cfg_in": False, "cfg_out": False, "mine": False}
            self.sig(0x03, ident, p16(dcid) + p16(scid) + p16(0) + p16(0))
            self.ident = (self.ident + 1) & 0xFF or 1
            self.sig(0x04, self.ident, p16(scid) + p16(0) + b"\x01\x02" + p16(672))
        elif code == 0x03:  # Connection Response (we initiated)
            dcid, scid, res = u16(b), u16(b, 2), u16(b, 4)
            c = self.chans.get(scid)
            if not c:
                return
            if res == 1:
                return      # pending
            if res != 0:
                self.log(f"{self.name}: host refused PSM {c['psm']:#x} (result {res})")
                del self.chans[scid]
                return
            c["peer"] = dcid
            self.ident = (self.ident + 1) & 0xFF or 1
            self.sig(0x04, self.ident, p16(dcid) + p16(0) + b"\x01\x02" + p16(672))
        elif code == 0x04:  # Configuration Request
            dcid = u16(b)
            c = self.chans.get(dcid)
            if not c:
                self.sig(0x01, ident, p16(2))
                return
            self.sig(0x05, ident, p16(c["peer"]) + p16(0) + p16(0))
            c["cfg_in"] = True
            self.chan_ready(dcid, c)
        elif code == 0x05:  # Configuration Response
            scid = u16(b)
            c = self.chans.get(scid)
            if c:
                c["cfg_out"] = u16(b, 4) == 0
                self.chan_ready(scid, c)
        elif code == 0x06:  # Disconnection Request
            dcid, scid = u16(b), u16(b, 2)
            gone = self.chans.pop(dcid, None)
            if gone:
                self.on_chan_closed(dcid, gone)
            self.sig(0x07, ident, p16(dcid) + p16(scid))
        elif code == 0x0A:  # Information Request
            t = u16(b)
            if t == 2:
                self.sig(0x0B, ident, p16(2) + p16(0) + struct.pack("<I", 0x80))   # fixed channels supported
            elif t == 3:
                self.sig(0x0B, ident, p16(3) + p16(0) + struct.pack("<Q", 0x02))
            else:
                self.sig(0x0B, ident, p16(t) + p16(1))
        elif code == 0x08:  # Echo
            self.sig(0x09, ident, b)
        elif code in (0x07, 0x0B, 0x01):
            pass
        else:
            self.sig(0x01, ident, p16(0))

    def chan_ready(self, cid, c):
        if not (c["cfg_in"] and c["cfg_out"]):
            return
        c["open"] = True
        self.on_chan_open(cid, c)
        self.log(f"{self.name}: L2CAP PSM {c['psm']:#x} open (cid {cid:#x})")
        # Device-initiated reconnect: control first, then interrupt.
        if c["psm"] == HIDC_PSM and c["mine"] and not any(ch["psm"] == HIDI_PSM for ch in self.chans.values()):
            self.open_chan(HIDI_PSM)

    # -- SDP server --------------------------------------------------------------------
    def sdp(self, cid, c, d):
        if len(d) < 5:
            return
        pdu, tid = d[0], u16(d[1:3][::-1])
        if pdu != 0x06:     # only ServiceSearchAttributeRequest
            self.send(c["peer"], bytes([0x01]) + d[1:3] + b"\x00\x02" + b"\x00\x03")
            return
        body = d[5:]
        # pattern, max byte count, attribute ids, continuation state
        try:
            plen = 2 + body[1] if body[0] == 0x35 else 3 + int.from_bytes(body[1:3], "big")
            pattern = body[:plen]
            maxb = int.from_bytes(body[plen:plen + 2], "big")
            rest = body[plen + 2:]
            alen = 2 + rest[1] if rest[0] == 0x35 else 3 + int.from_bytes(rest[1:3], "big")
            cont = rest[alen:]
        except IndexError:
            self.send(c["peer"], bytes([0x01]) + d[1:3] + b"\x00\x02" + b"\x00\x03")
            return
        full = self.sdp_full(pattern)
        off = int.from_bytes(cont[1:3], "big") if cont and cont[0] == 2 else 0
        chunk = full[off:off + min(maxb, 64)]
        nxt = off + len(chunk)
        cst = b"\x02" + nxt.to_bytes(2, "big") if nxt < len(full) else b"\x00"
        param = len(chunk).to_bytes(2, "big") + chunk + cst
        self.send(c["peer"], bytes([0x07]) + d[1:3] + len(param).to_bytes(2, "big") + param)

    # -- typing ------------------------------------------------------------------------
    def can_report(self):
        with self.ctl.lock:
            return bool(self.link and self.link.encrypted and self.chan_by_psm(HIDI_PSM)[0] is not None)

    def key_report(self, mods, keys):
        with self.ctl.lock:
            cid, c = self.chan_by_psm(HIDI_PSM)
            if cid is None or not (self.link and self.link.encrypted):
                return False
            self.send(c["peer"], bytes([0xA1, mods, 0]) + bytes(keys[:6]) + bytes(6 - len(keys[:6])))
            self.reports_sent += 1
            return True

    # -- hooks for subclasses (2.2) -----------------------------------------------------
    def sdp_full(self, pattern):
        return de_seq(self.record) if b"\x19\x11\x24" in pattern or b"\x19\x01\x00" in pattern else de_seq()

    def on_chan_open(self, cid, c):
        pass

    def on_chan_closed(self, cid, c):
        pass

    def on_chan_data(self, cid, c, data):
        pass


# ---- 2.2: a classic A2DP sink with AVRCP ---------------------------------------------------

AVDTP_PSM, AVCTP_PSM = 0x0019, 0x0017


class ClassicAudioSink(ClassicHidDevice):
    """A Bluetooth loudspeaker / headphones (BR/EDR): A2DP sink (AVDTP 1.3
    acceptor with one SBC sink endpoint), AVRCP 1.6 target for absolute
    volume (category 2) and controller for its buttons (category 1).
    NoInputNoOutput, so Secure Simple Pairing is Just Works.

    It records every media packet with the host time it arrived (the gap
    measurement of the 30-minute test) and keeps the SBC frames of each
    stream (START..SUSPEND) for the bit-exact check. Per packet it checks
    only what is cheap (RTP header, sequence numbers, timestamps, the SBC
    header of every frame and the frame lengths); the CRC and the decoding
    are done afterwards by the test (tools/sbc_ref.py), so the simulator's
    thread never falls behind the stream."""

    SBC_CAPS = bytes([0x30 | 0x0F, 0xF0 | 0x0C | 0x03, 2, 53])   # 44.1/48 kHz, all modes/blocks/subbands/allocs, 2..53

    def __init__(self, ctl, name, addr, log=None, absvol=True, media_mtu=895, keep_frames=True):
        super().__init__(ctl, name, addr, log=log)
        self.cod = bytes([0x14, 0x04, 0x24])     # audio/video: loudspeaker; services: rendering, audio
        self.io_cap = 3                          # NoInputNoOutput
        self.psms = (SDP_PSM, AVDTP_PSM, AVCTP_PSM)
        self.absvol = absvol
        self.media_mtu = media_mtu
        self.keep_frames = keep_frames
        self.volume = 64                         # 0..127
        self.reg_label = None
        self.host_volume_sets = []               # SetAbsoluteVolume values the host sent
        self.key_responses = []
        self.label = 0
        self.violations = []
        self.reset_stream()
        self.sessions = []                       # finished streams: dict(start, end, packets, frames)
        self.session = None
        self.packets_total = 0
        self.avdtp_log = []                      # (signal id, message type) the host sent
        self.connects = 0

    def reset_stream(self):
        self.sig_cid = self.media_cid = self.avctp_cid = None
        self.state = "idle"
        self.config = None
        self.int_seid = None

    def violate(self, what):
        self.violations.append(what)
        self.log(f"{self.name}: VIOLATION: {what}")

    def sdp_record(self):
        a2dp = de_seq(
            de_uint(0x0000, 2), de_uint(0x00010001, 4),
            de_uint(0x0001, 2), de_seq(de_uuid16(0x110B)),
            de_uint(0x0004, 2), de_seq(de_seq(de_uuid16(0x0100), de_uint(AVDTP_PSM, 2)),
                                       de_seq(de_uuid16(0x0019), de_uint(0x0103, 2))),
            de_uint(0x0009, 2), de_seq(de_seq(de_uuid16(0x110D), de_uint(0x0103, 2))),
            de_uint(0x0100, 2), de_text(b"Audio Sink"),
            de_uint(0x0311, 2), de_uint(0x0002, 2))                         # speaker
        tg = de_seq(
            de_uint(0x0000, 2), de_uint(0x00010002, 4),
            de_uint(0x0001, 2), de_seq(de_uuid16(0x110C)),
            de_uint(0x0004, 2), de_seq(de_seq(de_uuid16(0x0100), de_uint(AVCTP_PSM, 2)),
                                       de_seq(de_uuid16(0x0017), de_uint(0x0104, 2))),
            de_uint(0x0009, 2), de_seq(de_seq(de_uuid16(0x110E), de_uint(0x0106, 2))),
            de_uint(0x0311, 2), de_uint(0x0002, 2))                         # category 2: absolute volume
        ct = de_seq(
            de_uint(0x0000, 2), de_uint(0x00010003, 4),
            de_uint(0x0001, 2), de_seq(de_uuid16(0x110E), de_uuid16(0x110F)),
            de_uint(0x0004, 2), de_seq(de_seq(de_uuid16(0x0100), de_uint(AVCTP_PSM, 2)),
                                       de_seq(de_uuid16(0x0017), de_uint(0x0104, 2))),
            de_uint(0x0009, 2), de_seq(de_seq(de_uuid16(0x110E), de_uint(0x0106, 2))),
            de_uint(0x0311, 2), de_uint(0x0001, 2))                         # category 1: its buttons
        return [a2dp, tg, ct]

    def sdp_full(self, pattern):
        if b"\x19\x01\x00" in pattern:
            return de_seq(*self.record)
        out = [r for r in self.record if any(u in r for u in (pattern[i:i + 3] for i in range(2, len(pattern), 3)))]
        return de_seq(*out)

    # -- connection life cycle -------------------------------------------------------------
    def on_connect(self, link, incoming=False):
        self.link = link
        self.chans = {}
        self.reset_stream()
        self.connects += 1
        self.log(f"{self.name}: connected (handle {link.handle:#x}{', it paged the host' if incoming else ''})")

    def on_disconnect(self, link, reason):
        if self.link is link:
            self.end_session("disconnected")
            self.link = None
            self.chans = {}
            self.reset_stream()
            self.log(f"{self.name}: disconnected (reason {reason:#x})")

    def on_encrypted(self, link):
        self.log(f"{self.name}: link encrypted")
        if self.host_sdp is None:    # like real sinks: look at the source's AVRCP record once
            self.host_sdp = b""
            self.open_chan(SDP_PSM)

    def on_authenticated(self, link):
        link.encrypted = True
        self.ctl.event(0x08, b"\x00" + p16(link.handle) + b"\x02")

    host_sdp = None   # the host's ServiceSearchAttribute response for AVRCP (bytes), once asked

    def sdp_client_open(self, cid, c):
        # ServiceSearchAttribute: pattern {0x110E}, max 0x0040 bytes, all attributes
        req = b"\x35\x03\x19\x11\x0e" + b"\x00\x40" + b"\x35\x05\x0a\x00\x00\xff\xff"
        self.sdp_cont = b"\x00"
        self.sdp_cid = cid
        self.send(c["peer"], b"\x06\x00\x01" + struct.pack(">H", len(req) + 1) + req + b"\x00")
        self.sdp_req = req

    def sdp_client_data(self, cid, c, d):
        if len(d) < 7 or d[0] != 0x07:
            self.violate(f"host SDP server answered {d[:8].hex()}")
            return
        cnt = int.from_bytes(d[5:7], "big")
        self.host_sdp += d[7:7 + cnt]
        cont = d[7 + cnt:]
        if cont[:1] == b"\x02":
            self.send(c["peer"], b"\x06\x00\x02" + struct.pack(">H", len(self.sdp_req) + len(cont)) + self.sdp_req +
                      cont)
            return
        found = b"\x19\x11\x0e" in self.host_sdp
        self.log(f"{self.name}: host SDP: {len(self.host_sdp)} bytes for AVRCP "
                 f"({'controller found' if found else 'NO controller record'})")
        self.sig(0x06, 0x30, p16(c["peer"]) + p16(cid))   # close the SDP channel
        self.chans.pop(cid, None)

    def out_of_range(self):
        """The link drops (supervision timeout) and pages go unanswered."""
        with self.ctl.lock:
            self.connectable = False
            if self.link:
                link, self.link = self.link, None
                self.end_session("link lost")
                self.chans = {}
                self.reset_stream()
                self.ctl.peer_disconnect(link, 0x08)

    def back_in_range(self):
        with self.ctl.lock:
            self.connectable = True

    def sleep(self):
        self.out_of_range()

    def wake(self):
        self.back_in_range()

    # -- L2CAP channels ----------------------------------------------------------------------
    def on_chan_open(self, cid, c):
        if c["psm"] == AVDTP_PSM:
            if self.sig_cid is None:
                self.sig_cid = cid
            elif self.media_cid is None:
                if self.state != "opening":
                    self.violate(f"media channel opened in state {self.state}")
                self.media_cid = cid
                self.state = "open"
                self.log(f"{self.name}: AVDTP media channel open (MTU {self.media_mtu})")
            else:
                self.violate("a third AVDTP channel")
        elif c["psm"] == AVCTP_PSM:
            self.avctp_cid = cid
        elif c["psm"] == SDP_PSM and c.get("mine"):
            self.sdp_client_open(cid, c)

    def on_chan_closed(self, cid, c):
        if cid == self.media_cid:
            self.end_session("media channel closed")
            self.media_cid = None
            self.state = "idle"
        elif cid == self.sig_cid:
            self.sig_cid = None
        elif cid == self.avctp_cid:
            self.avctp_cid = None

    def bsig(self, code, ident, b):
        # our MTU for incoming channels: the media channel advertises media_mtu
        if code == 0x02 and u16(b) == AVDTP_PSM and self.sig_cid is not None:
            psm, scid = u16(b), u16(b, 2)
            dcid = self.next_cid
            self.next_cid += 1
            self.chans[dcid] = {"psm": psm, "peer": scid, "cfg_in": False, "cfg_out": False, "mine": False}
            self.sig(0x03, ident, p16(dcid) + p16(scid) + p16(0) + p16(0))
            self.ident = (self.ident + 1) & 0xFF or 1
            self.sig(0x04, self.ident, p16(scid) + p16(0) + b"\x01\x02" + p16(self.media_mtu))
            return
        super().bsig(code, ident, b)

    def on_chan_data(self, cid, c, data):
        if c["psm"] == SDP_PSM and c.get("mine"):
            self.sdp_client_data(cid, c, data)
        elif cid == self.sig_cid:
            self.avdtp(data)
        elif cid == self.media_cid:
            self.media(data)
        elif cid == self.avctp_cid:
            self.avctp(data)

    # -- AVDTP acceptor ----------------------------------------------------------------------
    def avdtp_send(self, label, msg, sig, payload=b""):
        cid = self.sig_cid
        if cid is None or cid not in self.chans:
            return
        self.send(self.chans[cid]["peer"], bytes([(label << 4) | msg, sig]) + payload)

    def avdtp(self, d):
        if len(d) < 2:
            self.violate("short AVDTP packet")
            return
        label, ptype, msg, sig = d[0] >> 4, (d[0] >> 2) & 3, d[0] & 3, d[1] & 0x3F
        p = d[2:]
        if ptype != 0:
            self.violate("fragmented AVDTP packet from the host")
            return
        if msg != 0:
            return   # we send no commands
        self.avdtp_log.append(sig)
        acc = lambda payload=b"": self.avdtp_send(label, 2, sig, payload)   # noqa: E731
        rej = lambda err, cat=None: self.avdtp_send(label, 3, sig, (bytes([cat]) if cat is not None else b"") + bytes([err]))  # noqa: E731,E501
        if sig == 0x01:                                   # DISCOVER
            acc(bytes([(1 << 2) | (2 if self.state not in ("idle",) else 0), (0 << 4) | (1 << 3)]))
        elif sig in (0x02, 0x0C):                         # GET_(ALL_)CAPABILITIES
            if not p or p[0] >> 2 != 1:
                rej(0x12)
                return
            acc(b"\x01\x00" + b"\x07\x06\x00\x00" + self.SBC_CAPS)
        elif sig == 0x03:                                 # SET_CONFIGURATION
            if len(p) < 2 or p[0] >> 2 != 1:
                rej(0x12, 0)
                return
            if self.state != "idle":
                rej(0x13, 0)
                return
            caps, i, codec, transport = p[2:], 0, None, False
            while i + 2 <= len(caps):
                cat, ln = caps[i], caps[i + 1]
                v = caps[i + 2:i + 2 + ln]
                if cat == 0x01:
                    transport = True
                elif cat == 0x07:
                    codec = v
                i += 2 + ln
            if not transport or not codec or len(codec) != 6 or codec[1] != 0:
                self.violate(f"SET_CONFIGURATION without media transport or SBC: {p.hex()}")
                rej(0x29, 0x07)
                return
            ie = codec[2:]
            one = lambda v: v and not (v & (v - 1))    # noqa: E731
            if not (one(ie[0] >> 4) and one(ie[0] & 0x0F) and one(ie[1] >> 4) and one((ie[1] >> 2) & 3) and
                    one(ie[1] & 3)) or ie[2] > ie[3] or ie[3] > self.SBC_CAPS[3] or ie[2] < self.SBC_CAPS[2] or \
                    (ie[0] & ~self.SBC_CAPS[0]) or (ie[1] & ~self.SBC_CAPS[1]):
                self.violate(f"SET_CONFIGURATION with an invalid SBC configuration {ie.hex()}")
                rej(0x29, 0x07)
                return
            self.config = bytes(ie)
            self.int_seid = p[1] >> 2
            self.state = "configured"
            acc()
            self.log(f"{self.name}: AVDTP configured: SBC {ie.hex()}")
        elif sig == 0x06:                                 # OPEN
            if self.state != "configured":
                self.violate(f"OPEN in state {self.state}")
                rej(0x31)
                return
            self.state = "opening"
            acc()
        elif sig == 0x07:                                 # START
            if self.state != "open":
                self.violate(f"START in state {self.state}")
                rej(0x31, 1 << 2)
                return
            self.state = "streaming"
            self.session = {"start": time.time(), "packets": [], "frames": [], "bytes": 0}
            acc()
            self.log(f"{self.name}: streaming")
        elif sig == 0x09:                                 # SUSPEND
            if self.state != "streaming":
                self.violate(f"SUSPEND in state {self.state}")
                rej(0x31, 1 << 2)
                return
            self.state = "open"
            self.end_session("suspended")
            acc()
        elif sig in (0x08, 0x0A):                         # CLOSE, ABORT
            self.end_session("closed")
            self.state = "idle"
            acc()
        else:
            self.avdtp_send(label, 1, sig)                # general reject

    def end_session(self, why):
        s = self.session
        if s is None:
            return
        s["end"] = time.time()
        s["why"] = why
        self.sessions.append(s)
        self.session = None
        self.log(f"{self.name}: stream ended ({why}): {len(s['packets'])} packets, {len(s['frames'])} frames")

    def media(self, d):
        now = time.time()
        if self.state != "streaming" or self.session is None:
            self.violate(f"media packet in state {self.state}")
            return
        if len(d) < 13 or d[0] != 0x80 or (d[1] & 0x7F) != 96:
            self.violate(f"bad RTP header {d[:13].hex()}")
            return
        if len(d) > self.media_mtu:
            self.violate(f"media packet of {len(d)} bytes > MTU {self.media_mtu}")
        seq, ts = struct.unpack_from(">HI", d, 2)
        n = d[12] & 0x0F
        frames = d[13:]
        s = self.session
        pk = s["packets"]
        if pk:
            pseq, pts, pn, _ = pk[-1][1], pk[-1][2], pk[-1][3], pk[-1][0]
            if seq != (pseq + 1) & 0xFFFF:
                self.violate(f"RTP sequence {pseq} -> {seq}")
            if ts != (pts + pn * self.frame_samples) & 0xFFFFFFFF:
                self.violate(f"RTP timestamp {pts} + {pn} frames -> {ts}")
        if not n or d[12] & 0xF0:
            self.violate(f"SBC payload header {d[12]:#x}")
            return
        if frames[:1] != b"\x9c":
            self.violate("no SBC syncword at the start of the payload")
            return
        flen = len(frames) // n
        if flen * n != len(frames):
            self.violate(f"{len(frames)} bytes are not {n} whole frames")
            return
        for k in range(n):
            if frames[k * flen] != 0x9C or frames[k * flen + 1:k * flen + 3] != frames[1:3]:
                self.violate(f"frame {k} of a packet has another header")
                return
        pk.append((now, seq, ts, n))
        s["bytes"] += len(frames)
        if self.keep_frames:
            s["frames"].append(bytes(frames))
        self.packets_total += 1

    @property
    def frame_samples(self):
        if not self.config:
            return 128
        blk = {0x8: 4, 0x4: 8, 0x2: 12, 0x1: 16}[self.config[1] >> 4]
        return blk * (8 if (self.config[1] >> 2) & 3 == 1 else 4)

    # -- AVRCP -----------------------------------------------------------------------------
    def avctp_send(self, label, response, av):
        cid = self.avctp_cid
        if cid is None or cid not in self.chans:
            return False
        self.send(self.chans[cid]["peer"], bytes([(label << 4) | (2 if response else 0)]) + b"\x11\x0e" + av)
        return True

    def avctp(self, d):
        if len(d) < 6:
            self.violate("short AVCTP packet")
            return
        label, cr = d[0] >> 4, (d[0] >> 1) & 1
        if d[1:3] != b"\x11\x0e":
            self.violate(f"AVCTP PID {d[1:3].hex()}")
            return
        av = d[3:]
        ctype, opcode = av[0] & 0x0F, av[2]
        if cr:   # a response to our PASS THROUGH
            self.key_responses.append((opcode, ctype, av[3] if len(av) > 3 else None))
            return
        if opcode != 0x00 or len(av) < 10 or av[3:6] != b"\x00\x19\x58":
            self.avctp_send(label, True, bytes([0x08]) + av[1:])            # NOT IMPLEMENTED
            return
        pdu, plen = av[6], u16(av[8:10][::-1])
        par = av[10:10 + plen]
        hdr = lambda ct, pr: bytes([ct, 0x48, 0x00, 0x00, 0x19, 0x58, pdu, 0]) + struct.pack(">H", len(pr)) + pr  # noqa: E731,E501
        if pdu == 0x31 and par[:1] == b"\x0d":                              # RegisterNotification(VOLUME_CHANGED)
            if not self.absvol:
                self.avctp_send(label, True, hdr(0x0A, b"\x00"))
                return
            self.reg_label = label
            self.avctp_send(label, True, hdr(0x0F, bytes([0x0D, self.volume])))   # INTERIM
        elif pdu == 0x50 and plen >= 1:                                     # SetAbsoluteVolume
            if not self.absvol:
                self.avctp_send(label, True, hdr(0x08, b""))
                return
            self.volume = par[0] & 0x7F
            self.host_volume_sets.append(self.volume)
            self.log(f"{self.name}: host set the volume to {self.volume}/127")
            self.avctp_send(label, True, hdr(0x09, bytes([self.volume])))   # ACCEPTED
        elif pdu == 0x10:                                                   # GetCapabilities
            self.avctp_send(label, True, hdr(0x0C, b"\x03\x01\x0d"))
        else:
            self.avctp_send(label, True, hdr(0x0A, b"\x00"))                # REJECTED

    def set_volume(self, v):
        """The user turns the device's volume knob: CHANGED to the host."""
        with self.ctl.lock:
            self.volume = max(0, min(127, v))
            if self.reg_label is None:
                return False
            label, self.reg_label = self.reg_label, None
            av = bytes([0x0D, 0x48, 0x00, 0x00, 0x19, 0x58, 0x31, 0, 0, 2, 0x0D, self.volume])
            return self.avctp_send(label, True, av)

    def press(self, op):
        """A button: PASS THROUGH pressed, then released (we are the controller)."""
        with self.ctl.lock:
            for released in (0, 0x80):
                self.label = (self.label + 1) & 0x0F
                if not self.avctp_send(self.label, False, bytes([0x00, 0x48, 0x7C, op | released, 0])):
                    return False
            return True

    def streaming(self):
        with self.ctl.lock:
            return self.state == "streaming"


# ---- usbredir --------------------------------------------------------------------------

class UsbRedirDevice:
    """Serves one emulated USB Bluetooth adapter to QEMU's usb-redir device."""
    HELLO, CONNECT, DISCONNECT, RESET, IFACE_INFO, EP_INFO = 0, 1, 2, 3, 4, 5
    SET_CONFIG, GET_CONFIG, CONFIG_STATUS, SET_ALT, GET_ALT, ALT_STATUS = 6, 7, 8, 9, 10, 11
    START_INT, STOP_INT, INT_STATUS, CANCEL = 15, 16, 17, 21
    CONTROL, BULK, INTERRUPT = 100, 101, 103

    def __init__(self, controller, vid, pid, log=None):
        self.ctl, self.vid, self.pid = controller, vid, pid
        self.log = log or (lambda *a: None)
        self.srv = socket.socket()
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind(("127.0.0.1", 0))
        self.srv.listen(1)
        self.port = self.srv.getsockname()[1]
        self.sock = None
        self.wlock = threading.Lock()
        self.int_started = False
        self.bulk_wait = []        # pending bulk IN requests: (id, length)
        self.stop = False
        self.connections = 0
        self.usb_resets = 0
        self.errors = []
        threading.Thread(target=self.accept_loop, daemon=True).start()
        threading.Thread(target=self.pump, daemon=True).start()

    # descriptors
    def device_desc(self):
        return struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0200, 0xE0, 0x01, 0x01, 64, self.vid, self.pid, 0x0100, 1, 2,
                           0, 1)

    def config_desc(self):
        ifc0 = bytes([9, 4, 0, 0, 3, 0xE0, 0x01, 0x01, 0])
        eps = bytes([7, 5, 0x81, 3]) + p16(16) + b"\x01" + bytes([7, 5, 0x82, 2]) + p16(64) + b"\x01" + \
            bytes([7, 5, 0x02, 2]) + p16(64) + b"\x01"
        ifc1 = bytes([9, 4, 1, 0, 2, 0xE0, 0x01, 0x01, 0]) + bytes([7, 5, 0x83, 1]) + p16(0) + b"\x01" + \
            bytes([7, 5, 0x03, 1]) + p16(0) + b"\x01"
        body = ifc0 + eps + ifc1
        return struct.pack("<BBHBBBBB", 9, 2, 9 + len(body), 2, 1, 0, 0xE0, 50) + body

    def string(self, i):
        if i == 0:
            return b"\x04\x03\x09\x04"
        s = {1: "Aurora Simulated", 2: "CSR8510 A10 (simulated)" if self.vid == 0x0a12 else
             "Wireless_Device (simulated RZ608)"}.get(i)
        if s is None:
            return None
        e = s.encode("utf-16-le")
        return bytes([2 + len(e), 3]) + e

    # protocol
    # QEMU's xHCI requires ep-info-max-packet-size, 32bits-bulk-length and
    # 64bits-ids (hw/usb/redirect.c refuses the device otherwise); we offer
    # connect-device-version too. All four are always negotiated with QEMU.
    CAPS = (1 << 1) | (1 << 4) | (1 << 5) | (1 << 6)

    def send(self, typ, pid, hdr, data=b""):
        fmt = "<III" if typ == self.HELLO else "<IIQ"   # the hello precedes the 64-bit-id negotiation
        pkt = struct.pack(fmt, typ, len(hdr) + len(data), pid) + hdr + data
        with self.wlock:
            if self.sock:
                try:
                    self.sock.sendall(pkt)
                except OSError:
                    pass

    def accept_loop(self):
        while not self.stop:
            try:
                s, _ = self.srv.accept()
            except OSError:
                return
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            with self.wlock:
                self.sock = s
            self.connections += 1
            self.int_started = False
            self.bulk_wait = []
            self.log(f"usbredir: QEMU connected (#{self.connections})")
            self.hello_done = False
            self.send(self.HELLO, 0, b"aurora-btsim 2.1".ljust(64, b"\0") + struct.pack("<I", self.CAPS))
            try:
                self.read_loop(s)
            except (OSError, ConnectionError) as e:
                self.log(f"usbredir: connection lost: {e}")
            with self.wlock:
                self.sock = None
            try:
                s.close()
            except OSError:
                pass

    def recv_exact(self, s, n):
        b = b""
        while len(b) < n:
            c = s.recv(n - len(b))
            if not c:
                raise ConnectionError("closed")
            b += c
        return b

    def announce(self):
        info = struct.pack("<I", 2) + bytes([0, 1] + [0] * 30) + bytes([0xE0, 0xE0] + [0] * 30) + \
            bytes([1, 1] + [0] * 30) + bytes([1, 1] + [0] * 30)
        self.send(self.IFACE_INFO, 0, info)
        types = [255] * 32
        intervals = [0] * 32
        ifaces = [0] * 32
        mps = [0] * 32
        for idx, t, iv, ifc, m in ((0, 0, 0, 0, 64), (16, 0, 0, 0, 64), (17, 3, 1, 0, 16), (18, 2, 0, 0, 64),
                                   (2, 2, 0, 0, 64), (19, 1, 1, 1, 0), (3, 1, 1, 1, 0)):
            types[idx], intervals[idx], ifaces[idx], mps[idx] = t, iv, ifc, m
        self.send(self.EP_INFO, 0, bytes(types) + bytes(intervals) + bytes(ifaces) + struct.pack("<32H", *mps))

    def read_loop(self, s):
        while True:
            # The hello always has a 32-bit id; later packets use 64-bit ids
            # once both sides announced the capability (we do, QEMU does).
            if not self.hello_done:
                typ, ln, pid = struct.unpack("<III", self.recv_exact(s, 12))
            else:
                typ, ln, pid = struct.unpack("<IIQ", self.recv_exact(s, 16))
            body = self.recv_exact(s, ln) if ln else b""
            self.handle(typ, pid, body)

    def handle(self, typ, pid, b):
        if typ == self.HELLO:
            caps = struct.unpack_from("<I", b, 64)[0] if len(b) >= 68 else 0
            self.hello_done = True
            if (caps & self.CAPS) != self.CAPS:
                self.errors.append(f"QEMU lacks usbredir capabilities {self.CAPS & ~caps:#x}")
            self.log(f"usbredir: peer {b[:64].rstrip(bytes(1)).decode(errors='replace')} caps {caps:#x}")
            self.announce()
            self.send(self.CONNECT, 0, struct.pack("<BBBBHHH", 1, 0xE0, 0x01, 0x01, self.vid, self.pid, 0x0100))
        elif typ == self.RESET:
            self.usb_resets += 1
            self.ctl.usb_reset()
            self.int_started = False
            for rid, _ in self.bulk_wait:
                self.send(self.BULK, rid, self.bulk_hdr(0x82, 1, 0))
            self.bulk_wait = []
        elif typ == self.SET_CONFIG:
            self.announce()
            self.send(self.CONFIG_STATUS, pid, bytes([0, b[0]]))
        elif typ == self.GET_CONFIG:
            self.send(self.CONFIG_STATUS, pid, bytes([0, 1]))
        elif typ == self.SET_ALT:
            self.send(self.ALT_STATUS, pid, bytes([0, b[0], b[1]]))
        elif typ == self.GET_ALT:
            self.send(self.ALT_STATUS, pid, bytes([0, b[0], 0]))
        elif typ == self.START_INT:
            self.int_started = True
            self.send(self.INT_STATUS, pid, bytes([0, b[0]]))
        elif typ == self.STOP_INT:
            self.int_started = False
            self.send(self.INT_STATUS, pid, bytes([0, b[0]]))
        elif typ == self.CANCEL:
            for rid, n in list(self.bulk_wait):
                if rid == pid:
                    self.bulk_wait.remove((rid, n))
                    self.send(self.BULK, rid, self.bulk_hdr(0x82, 1, 0))
        elif typ == self.CONTROL:
            ep, req, rtype, _st, value, index, length = struct.unpack("<BBBBHHH", b[:10])
            data = b[10:]
            st, out = self.control(rtype, req, value, index, data, length)
            if rtype & 0x80:
                self.send(self.CONTROL, pid, struct.pack("<BBBBHHH", ep, req, rtype, st, value, index, len(out)), out)
            else:
                self.send(self.CONTROL, pid, struct.pack("<BBBBHHH", ep, req, rtype, st, value, index,
                                                         length if st == 0 else 0))
        elif typ == self.BULK:
            ep, _st, length, _sid, lhi = struct.unpack("<BBHIH", b[:10])
            length |= lhi << 16
            if ep & 0x80:
                self.bulk_wait.append((pid, length))
            else:
                # answer first, then process: QEMU (and the guest, which waits for
                # the transfer) need not wait for the simulator's L2CAP work
                self.send(self.BULK, pid, self.bulk_hdr(ep, 0, length))
                self.ctl.acl_out(b[10:])
        elif typ == self.INTERRUPT:
            ep, _st, length = struct.unpack("<BBH", b[:4])
            self.send(self.INTERRUPT, pid, struct.pack("<BBH", ep, 0, length))
        else:
            self.errors.append(f"unhandled usbredir packet type {typ}")

    @staticmethod
    def bulk_hdr(ep, status, length):
        return struct.pack("<BBHIH", ep, status, length & 0xFFFF, 0, length >> 16)

    def control(self, rtype, req, value, index, data, length):
        if rtype == 0x80 and req == 6:
            kind, i = value >> 8, value & 0xFF
            d = self.device_desc() if kind == 1 else self.config_desc() if kind == 2 else \
                self.string(i) if kind == 3 else None
            return (0, d[:length]) if d is not None else (4, b"")
        if rtype == 0x80 and req == 0:
            return 0, b"\x00\x00"[:length]
        if rtype == 0x02 and req == 1:   # CLEAR_FEATURE(ENDPOINT_HALT)
            return 0, b""
        return self.ctl.control(rtype, req, value, index, data, length)

    def pump(self):
        """Delivers queued events (interrupt IN, 16-byte packets) and ACL data
        (bulk IN, answering QEMU's outstanding requests), and runs timers."""
        seq = 1
        while not self.stop:
            self.ctl.tick()
            busy = False
            if self.sock and self.int_started:
                for _ in range(64):
                    chunk = self.ctl.take_events(16)
                    if not chunk:
                        break
                    busy = True
                    self.send(self.INTERRUPT, seq, struct.pack("<BBH", 0x81, 0, len(chunk)), chunk)
                    seq += 1
            if self.sock and self.bulk_wait:
                while self.bulk_wait:
                    rid, n = self.bulk_wait[0]
                    chunk = self.ctl.take_acl(min(n, 64))
                    if not chunk:
                        break
                    busy = True
                    self.bulk_wait.pop(0)
                    self.send(self.BULK, rid, self.bulk_hdr(0x82, 0, len(chunk)), chunk)
            if not busy:
                time.sleep(0.003)

    def close(self):
        self.stop = True
        try:
            self.srv.close()
        except OSError:
            pass
        with self.wlock:
            if self.sock:
                try:
                    self.sock.close()
                except OSError:
                    pass


# ---- the whole simulated world ---------------------------------------------------------

class World:
    """An adapter plus the scripted devices; what tools/bt_test.py drives."""

    def __init__(self, personality="csr", firmware=None, logfile=None):
        self.logf = open(logfile, "a", buffering=1) if logfile else None
        self.t0 = time.time()
        self.ctl = Controller(personality, log=self.log, firmware=firmware)
        vid, pid = (0x0a12, 0x0001) if personality == "csr" else (0x0e8d, 0x0608)
        self.kbd = LeHidDevice(self.ctl, "keyboard", "Aurora Sim Keyboard", "C4:11:22:33:44:01", addr_type=1,
                               sc=True, log=self.log)
        self.mouse = LeHidDevice(self.ctl, "mouse", "Aurora Sim Mouse", "C4:11:22:33:44:02", addr_type=1, sc=False,
                                 log=self.log)
        self.ckbd = ClassicHidDevice(self.ctl, "Aurora Sim Classic Keyboard", "00:1F:20:11:22:33", log=self.log)
        self.spk = ClassicAudioSink(self.ctl, "Aurora Sim Speaker", "00:1F:20:AA:BB:01", log=self.log)   # 2.2
        self.ctl.peers = [self.kbd, self.mouse, self.ckbd, self.spk]
        self.usb = UsbRedirDevice(self.ctl, vid, pid, log=self.log)

    def log(self, msg):
        line = f"[{time.time() - self.t0:8.3f}] {msg}"
        if self.logf:
            self.logf.write(line + "\n")

    def qemu_args(self, bus="xhci.0"):
        return ["-chardev", f"socket,id=btsim,host=127.0.0.1,port={self.usb.port}",
                "-device", f"usb-redir,chardev=btsim,id=btusb,bus={bus}"]

    def type_text(self, dev, text, delay=0.04):
        """Types with HID reports: press (one key slot), release."""
        for ch in text:
            code, shift = _KEYS[ch]
            self.press(dev, code, 0x02 if shift else 0, delay)

    def press(self, dev, code, mods=0, delay=0.04):
        for _ in range(200):
            if dev.key_report(mods, [code]):
                break
            time.sleep(0.05)
        else:
            raise RuntimeError(f"{dev.name}: cannot send reports (not connected/encrypted/subscribed)")
        time.sleep(delay)
        dev.key_report(0, [])
        time.sleep(delay)

    def close(self):
        self.usb.close()
        if self.logf:
            self.logf.close()


if __name__ == "__main__":   # manual use: python tools/btsim.py [csr|mtk]
    import sys
    w = World(sys.argv[1] if len(sys.argv) > 1 else "csr", logfile=None)
    w.log = print
    print("QEMU arguments:", " ".join(w.qemu_args()))
    w.kbd.start_pairing_mode()
    w.mouse.start_pairing_mode()
    w.ckbd.start_pairing_mode()
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        w.close()
