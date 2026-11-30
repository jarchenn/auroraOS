#!/usr/bin/env python3
"""2.1: writes seed inputs for the Bluetooth fuzz targets (fuzz_bt.c) into
tools/fuzz/corpus/bt*/. Each seed is well-formed traffic in the harness's
framing, so the fuzzers start from deep inside each parser. Run once; the
seeds are committed (and the regression corpus grows from findings)."""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import btsim  # noqa: E402

CORPUS = Path(__file__).resolve().parent / "corpus"


def p16(v):
    return struct.pack("<H", v)


def rec(kind_acl, data, drain=False):
    out = b""
    while data:
        part, data = data[:63], data[63:]
        out += bytes([(0x80 if kind_acl else 0) | (0x40 if drain else 0) | len(part)]) + part
    return out


def acl(handle, cid, payload, pb=2):
    frame = p16(len(payload)) + p16(cid) + payload
    return p16(handle | (pb << 12)) + p16(len(frame)) + frame


def pdu(sel, payload):
    return bytes([sel]) + p16(len(payload)) + payload


def write(name, idx, data):
    d = CORPUS / name
    d.mkdir(parents=True, exist_ok=True)
    (d / f"seed-{idx:02d}").write_bytes(data)


def main():
    kbd = btsim.addr_bytes("C4:11:22:33:44:01")
    ad = bytes([2, 1, 6, 3, 0x19, 0xC1, 0x03, 3, 3, 0x12, 0x18, 5, 9]) + b"Kbd!"
    adv = bytes([0x3E, 12 + len(ad), 0x02, 1, 0, 1]) + kbd + bytes([len(ad)]) + ad + b"\xC4"
    cc = bytes([0x0E, 4, 1, 0x0C, 0x20, 0])
    nocp = bytes([0x13, 5, 1]) + p16(0x40) + p16(1)
    # bthci
    write("bthci", 0, rec(False, adv) + rec(False, cc) + rec(False, nocp, True))
    write("bthci", 1, rec(True, acl(0x40, 4, b"\x0B\x01\x02")) + rec(True, acl(0x40, 6, b"\x0B\x0D")))
    big = acl(0x40, 4, b"\x0B" + bytes(60))
    write("bthci", 2, rec(True, big[:20]) + rec(True, acl(0x40, 4, bytes(40), pb=1)[:30], True))
    ext = bytes([0x2F, 255, 1]) + btsim.addr_bytes("00:1F:20:11:22:33") + b"\x01\x00\x40\x25\x00\x34\x12\xC8" + \
        bytes([6, 9]) + b"Clsc!" + bytes(240 - 7)
    write("bthci", 3, rec(False, ext, True))
    # btl2cap: LE signalling, CoC, BR signalling
    write("btl2cap", 0, pdu(1, bytes([0x12, 1]) + p16(8) + p16(6) + p16(12) + p16(0) + p16(200)))
    write("btl2cap", 1, pdu(1, bytes([0x15, 1]) + p16(10) + p16(0x50) + p16(512) + p16(64) + p16(4) + p16(0)))
    write("btl2cap", 2, pdu(5 | 8, bytes([0x02, 3]) + p16(4) + p16(0x11) + p16(0x40) +
                        bytes([0x04, 4]) + p16(8) + p16(0x40) + p16(0) + bytes([1, 2]) + p16(185)))
    write("btl2cap", 3, pdu(5 | 8, bytes([0x0A, 2]) + p16(2) + p16(2)) + pdu(3 | 8, b"\xA1\x00\x00\x04"))
    # btatt: responses to discovery
    write("btatt", 0, pdu(0, b"\x03" + p16(100)) + pdu(0, b"\x11\x06" + p16(1) + p16(9) + p16(0x1812) +
                                                       p16(10) + p16(13) + p16(0x180F)))
    write("btatt", 1, pdu(0, b"\x09\x07" + p16(2) + b"\x02" + p16(3) + p16(0x2A4B) + p16(6) + b"\x12" + p16(7) +
                          p16(0x2A4D)) + pdu(0, b"\x01\x08" + p16(8) + b"\x0A"))
    write("btatt", 2, pdu(0, b"\x05\x01" + p16(8) + p16(0x2902) + p16(9) + p16(0x2908)) +
          pdu(0, b"\x0B\x01\x01") + pdu(0, b"\x0B" + btsim.KBD_MAP[:80]) + pdu(0, b"\x1B" + p16(7) + bytes(8)))
    # btsmp: a pairing response, a public key (the sample key), confirm/random
    pk = bytes(reversed(bytes.fromhex("1ea1f0f01faf1d9609592284f19e4c0047b58afd8615a69f559077b22faaa190"))) + \
        bytes(reversed(bytes.fromhex("4c55f33e429dad377356703a9ab85160472d1130e28e36765f89aff915b1214a")))
    write("btsmp", 0, pdu(0, b"\x02\x03\x00\x09\x10\x00\x03") + pdu(0, b"\x0C" + pk) + pdu(0, b"\x03" + bytes(16)))
    write("btsmp", 1, pdu(0, b"\x02\x02\x00\x0D\x10\x00\x03") + pdu(1, b"\x0C" + pk) + pdu(0, b"\x03" + bytes(16)) +
          pdu(0, b"\x04" + bytes(16)))
    write("btsmp", 2, pdu(0, b"\x02\x03\x00\x01\x10\x00\x03") + pdu(0, b"\x03" + bytes(16)) +
          pdu(0, b"\x04" + bytes(16)) + pdu(1, b"\x06" + bytes(16)) + pdu(0, b"\x07" + bytes(10)))
    # btsdp: the simulated classic keyboard's record, as one response and in pieces
    dev = btsim.ClassicHidDevice.__new__(btsim.ClassicHidDevice)
    dev.name = "Aurora Sim Classic Keyboard"
    full = btsim.de_seq(dev.sdp_record())
    rsp = b"\x07\x00\x01" + p16(len(full) + 3)[::-1] + p16(len(full))[::-1] + full + b"\x00"
    write("btsdp", 0, full)
    write("btsdp", 1, bytes([len(rsp) % 128]) + rsp[:127])
    # bthid: descriptor + reports
    write("bthid", 0, bytes([20]) + btsim.KBD_MAP + bytes([8, 1, 2, 0, 4, 5, 0, 0, 0, 9, 1, 0, 0, 0, 0, 0, 0, 0, 0]))
    write("bthid", 1, bytes([12]) + btsim.MOUSE_MAP + bytes([5, 2, 1, 0xFB, 0xCF, 0x12, 5, 2, 0, 0, 0, 0]))
    # 2.2 btavdtp: [selector][len] + signalling packet. A sink as initiator
    # (discover, capabilities, configuration, open, start, delay report,
    # suspend, close), then us as initiator (answers to our commands).
    def sp(sel, b):
        return bytes([sel, len(b)]) + b
    sbc = b"\x01\x00\x07\x06\x00\x00\x11\x15\x02\x35"
    write("btavdtp", 0, sp(0, b"\x10\x01") + sp(0, b"\x20\x02\x04") + sp(0, b"\x30\x03\x04\x24" + sbc) +
          sp(0, b"\x40\x06\x04") + sp(8, b"\x50\x07\x04") + sp(0x50, b"\x60\x0d\x04\x05\xdc") +
          sp(0x40, b"\x70\x09\x04") + sp(0, b"\x80\x08\x04"))
    write("btavdtp", 1, sp(1, b"") + sp(4, b"\x02\x01\x10\x08\x14\x08") +
          sp(4, b"\x02\x02\x01\x00\x07\x06\x00\x00\x3f\xff\x02\x35") + sp(4, b"\x02\x03") + sp(4, b"\x02\x06") +
          sp(8 | 0x10, b"") + sp(4 | 0x40, b"\x02\x07") + sp(0x20 | 0x40, b"") + sp(4 | 0x80, b"\x03\x09\x31"))
    # btavrcp: [selector][len] + AVCTP packet: INTERIM/CHANGED volume, PASS THROUGH, unit info, capabilities
    write("btavrcp", 0, sp(1, b"\x02\x11\x0e\x0f\x48\x00\x00\x19\x58\x31\x00\x00\x02\x0d\x40") +
          sp(1, b"\x02\x11\x0e\x0d\x48\x00\x00\x19\x58\x31\x00\x00\x02\x0d\x20") +
          sp(4 | 1 | 2, b"\x02\x11\x0e\x09\x48\x00\x00\x19\x58\x50\x00\x00\x01\x50") +
          sp(0, b"\x50\x11\x0e\x00\x48\x7c\x44\x00") + sp(0, b"\x60\x11\x0e\x00\x48\x7c\xc4\x00") +
          sp(0, b"\x70\x11\x0e\x01\xff\x30\xff\xff\xff\xff\xff") +
          sp(0, b"\x80\x11\x0e\x01\x48\x00\x00\x19\x58\x10\x00\x00\x01\x03"))
    # btsdpsrv: requests (search, attribute, search-attribute with continuation) and a sink's records
    write("btsdpsrv", 0, b"\x06\x00\x02\x00\x0f\x35\x03\x19\x11\x0e\x00\x14\x35\x05\x0a\x00\x00\xff\xff\x00")
    write("btsdpsrv", 1, b"\x04\x00\x03\x00\x0c\x00\x01\x00\x03\x00\x40\x35\x03\x09\x03\x11\x00")
    write("btsdpsrv", 2, b"\x02\x00\x01\x00\x08\x35\x03\x19\x11\x0a\x00\x10\x00")
    spk = btsim.ClassicAudioSink.__new__(btsim.ClassicAudioSink)
    write("btsdpsrv", 3, btsim.de_seq(*spk.sdp_record()))
    print("seeds written to", CORPUS)


if __name__ == "__main__":
    main()
