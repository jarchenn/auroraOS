#!/usr/bin/env python3
"""1.4 test SSDT: laptop devices for QEMU, which models none of them.

QEMU 11.1 has no battery, AC-adapter, lid or backlight devices (checked
with `-device help`, D-1.4-5), so tools/power_test.py feeds this table to
the guest with `-acpitable file=...`. It is real AML, compiled here by a
small assembler (no iasl on the build host), and it exercises the kernel's
AML interpreter on the same control methods a laptop's firmware provides:

  \\_SB.LID0  PNP0C0D  _LID
  \\_SB.ADP0  ACPI0003 _PSR, _STA
  \\_SB.BAT0  PNP0C0A  _STA, _BIX, _BIF, _BST
  \\_SB.BKL0           _BCL, _BCM, _BQC  (backlight levels)
  \\_SB.CPUS.C000      _PSS, _PCT        (three P-states, I/O register)

State lives in QEMU's pc-testdev latch at I/O port 0xE0 (4 bytes, byte
lanes preserved), which the host writes through the HMP `o` command:
  0xE0 FLAG  bit 0 lid open, bit 1 AC online, bit 2 battery present
  0xE1 BPCT  battery charge in percent
  0xE2 BSTS  bit 0 charging
  0xE3 PCTL  P-state control/status (written by the guest via _PCT)

Usage: python tools/ssdt_power.py OUT.aml
"""
import struct
import sys
from pathlib import Path

LATCH = 0xE0


def pkglen(n_body):
    """PkgLength encoding for a body of n_body bytes (the length counts
    itself)."""
    for size in (1, 2, 3, 4):
        total = n_body + size
        if size == 1 and total < 0x40:
            return bytes([total])
        if size > 1 and total < (1 << (4 + 8 * (size - 1))):
            b = [((size - 1) << 6) | (total & 0xF)]
            rest = total >> 4
            for _ in range(size - 1):
                b.append(rest & 0xFF)
                rest >>= 8
            return bytes(b)
    raise ValueError("package too long")


def pkg(op, body):
    return op + pkglen(len(body)) + body


def nameseg(s):
    assert 1 <= len(s) <= 4
    return s.ljust(4, "_").encode()


def namestring(path):
    """\\A.B.C, A.B or A (relative)."""
    out = b""
    if path.startswith("\\"):
        out += b"\\"
        path = path[1:]
    segs = [s for s in path.split(".") if s]
    if len(segs) == 1:
        return out + nameseg(segs[0])
    if len(segs) == 2:
        return out + b"\x2e" + nameseg(segs[0]) + nameseg(segs[1])
    return out + b"\x2f" + bytes([len(segs)]) + b"".join(nameseg(s) for s in segs)


def integer(v):
    if v == 0:
        return b"\x00"
    if v == 1:
        return b"\x01"
    if v == 0xFFFFFFFFFFFFFFFF:
        return b"\xff"
    if v < 0x100:
        return b"\x0a" + bytes([v])
    if v < 0x10000:
        return b"\x0b" + struct.pack("<H", v)
    if v < 0x100000000:
        return b"\x0c" + struct.pack("<I", v)
    return b"\x0e" + struct.pack("<Q", v)


def string(s):
    return b"\x0d" + s.encode() + b"\x00"


def name(n, value):
    return b"\x08" + namestring(n) + value


def package(*elems):
    body = bytes([len(elems)]) + b"".join(elems)
    return pkg(b"\x12", body)


def buffer(data):
    return pkg(b"\x11", integer(len(data)) + data)


def method(n, nargs, *body):
    return pkg(b"\x14", namestring(n) + bytes([nargs & 7]) + b"".join(body))


def device(n, *body):
    return pkg(b"\x5b\x82", namestring(n) + b"".join(body))


def scope(n, *body):
    return pkg(b"\x10", namestring(n) + b"".join(body))


def ret(x):
    return b"\xa4" + x


def and_(a, b):
    return b"\x7b" + a + b + b"\x00"  # no target


def shr(a, n):
    return b"\x7a" + a + integer(n) + b"\x00"


def mul(a, b):
    return b"\x77" + a + b + b"\x00"


def store(src, dst):
    return b"\x70" + src + dst


def index(src, i):
    return b"\x88" + src + integer(i) + b"\x00"


def if_(pred, *body):
    return pkg(b"\xa0", pred + b"".join(body))


def else_(*body):
    return pkg(b"\xa1", b"".join(body))


def ref(n):
    return namestring(n)


ARG0 = b"\x68"
LOCAL0 = b"\x60"


def gas_register(space, width, offset, access, address):
    """Generic Register Descriptor + End Tag, as ResourceTemplate builds."""
    d = bytes([0x82]) + struct.pack("<H", 12) + bytes([space, width, offset, access]) + struct.pack("<Q", address)
    return d + bytes([0x79, 0x00])


def build():
    region = b"\x5b\x80" + namestring("PTDV") + b"\x01" + integer(LATCH) + integer(4)  # SystemIO
    # Field(PTDV, ByteAcc, NoLock, Preserve) { FLAG,8, BPCT,8, BSTS,8, PCTL,8 }
    fields = b"".join(nameseg(f) + pkglen(0)[0:0] + bytes([8]) for f in ("FLAG", "BPCT", "BSTS", "PCTL"))
    field = pkg(b"\x5b\x81", namestring("PTDV") + b"\x01" + fields)

    lid = device("LID0",
                 name("_HID", string("PNP0C0D")),
                 method("_LID", 0, ret(and_(ref("FLAG"), integer(1)))))
    adp = device("ADP0",
                 name("_HID", string("ACPI0003")),
                 method("_STA", 0, ret(integer(0x0F))),
                 method("_PSR", 0, ret(and_(shr(ref("FLAG"), 1), integer(1)))))
    unknown = 0xFFFFFFFF
    bix = package(integer(1), integer(1), integer(5000), integer(4800), integer(1), integer(11100), integer(480),
                  integer(160), integer(42), integer(95000), integer(unknown), integer(unknown), integer(unknown),
                  integer(unknown), integer(10), integer(10), string("AURORA-BAT"), string("0001"), string("LION"),
                  string("Aurora"), integer(0))
    bif = package(integer(1), integer(5000), integer(4800), integer(1), integer(11100), integer(480), integer(160),
                  integer(10), integer(10), string("AURORA-BAT"), string("0001"), string("LION"), string("Aurora"))
    bat = device("BAT0",
                 name("_HID", string("PNP0C0A")),
                 name("_UID", integer(1)),
                 name("BSTP", package(integer(0), integer(0), integer(0), integer(0))),
                 method("_STA", 0,
                        if_(and_(ref("FLAG"), integer(4)), ret(integer(0x1F))),
                        ret(integer(0x0F))),
                 method("_BIX", 0, ret(bix)),
                 method("_BIF", 0, ret(bif)),
                 method("_BST", 0,
                        # state: charging if BSTS bit 0, else discharging unless on AC
                        if_(and_(ref("BSTS"), integer(1)),
                            store(integer(2), index(ref("BSTP"), 0))),
                        else_(if_(and_(ref("FLAG"), integer(2)),
                                  store(integer(0), index(ref("BSTP"), 0))),
                              else_(store(integer(1), index(ref("BSTP"), 0)))),
                        store(integer(1200), index(ref("BSTP"), 1)),
                        store(mul(ref("BPCT"), integer(48)), index(ref("BSTP"), 2)),
                        store(integer(11100), index(ref("BSTP"), 3)),
                        ret(ref("BSTP"))))
    bkl = device("BKL0",
                 name("_ADR", integer(0x0110)),
                 name("_BCL", package(integer(100), integer(40), integer(10), integer(20), integer(40), integer(60),
                                      integer(80), integer(100))),
                 name("BRTL", integer(100)),
                 method("_BCM", 1, store(ARG0, ref("BRTL"))),
                 method("_BQC", 0, ret(ref("BRTL"))))
    pss = package(package(integer(2400), integer(25000), integer(10), integer(10), integer(0x18), integer(0x18)),
                  package(integer(1800), integer(15000), integer(10), integer(10), integer(0x12), integer(0x12)),
                  package(integer(1200), integer(8000), integer(10), integer(10), integer(0x0C), integer(0x0C)))
    pct = package(buffer(gas_register(1, 8, 0, 1, LATCH + 3)), buffer(gas_register(1, 8, 0, 1, LATCH + 3)))
    cpu = scope("\\_SB.CPUS.C000", name("_PSS", pss), name("_PCT", pct))
    aml = scope("\\_SB", region, field, lid, adp, bat, bkl) + cpu
    hdr_len = 36
    length = hdr_len + len(aml)
    hdr = bytearray(b"SSDT" + struct.pack("<I", length) + bytes([2, 0]) + b"AURORA" + b"PWRTEST " +
                    struct.pack("<I", 1) + b"AURA" + struct.pack("<I", 0x20261107))
    table = bytearray(hdr + aml)
    table[9] = (256 - sum(table) % 256) % 256
    return bytes(table)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    data = build()
    Path(sys.argv[1]).write_bytes(data)
    print(f"{sys.argv[1]}: {len(data)} bytes, checksum ok={sum(data) % 256 == 0}")


if __name__ == "__main__":
    main()
