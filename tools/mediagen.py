#!/usr/bin/env python3
"""1.6: sample media for the image (and the reference data the tests
compare against), generated deterministically with the standard library:

  ref_pixels(name)    the source RGB(A) pixels of each sample image
  png_encode(...)     a PNG writer (every filter type, RGB / RGBA / palette)
  jpeg_encode(...)    a baseline JPEG writer (JFIF, Huffman tables of
                      ITU T.81 Annex K, 4:4:4 or 4:2:0, IJG quality scaling)
  samples()           {initramfs path: bytes} for /system/share

The JPEG writer is a straightforward implementation of the standard (it
exists so the decoder can be tested against pixels we chose, without a
binary test asset of unknown origin). Usage: mediagen.py <outdir> writes
the files for inspection.
"""
import math
import struct
import sys
import zlib
from pathlib import Path

# ---------------------------------------------------------------------------
# reference images

IMAGES = {
    # name: (width, height, kind)
    "aurora-test.png": (96, 64, "rgb"),
    "aurora-alpha.png": (64, 48, "rgba"),
    "aurora-palette.png": (48, 32, "palette"),
    "aurora-test.jpg": (96, 64, "jpeg444"),
    "aurora-photo.jpg": (128, 96, "jpeg420"),
}


def pattern(w, h, seed=0):
    """Smooth gradients, saturated colour bars and a few hard edges."""
    px = []
    for y in range(h):
        for x in range(w):
            if y < h // 4:  # colour bars
                bar = (x * 8) // w
                r, g, b = [(255 if bar & 4 else 0), (255 if bar & 2 else 0), (255 if bar & 1 else 0)]
                if bar == 0:
                    r, g, b = 32, 32, 32
            elif y < h // 2:  # horizontal ramps
                r = (x * 255) // (w - 1)
                g = 255 - r
                b = ((y - h // 4) * 255) // max(1, h // 4 - 1)
            else:  # smooth rings
                d = math.hypot(x - w / 2, y - 3 * h / 4)
                r = int(127.5 + 127.5 * math.cos(d / 5.0 + seed))
                g = int(127.5 + 127.5 * math.sin(d / 7.0))
                b = (x ^ y) & 0xFF if (x // 8 + y // 8) % 5 == 0 else 128
            px.append((r & 255, g & 255, b & 255))
    return px


def smooth(w, h):
    """A photographic-looking image (no hard edges): what JPEG is for."""
    px = []
    for y in range(h):
        for x in range(w):
            r = int(128 + 100 * math.sin(x / 13.0) * math.cos(y / 17.0))
            g = int(128 + 90 * math.sin((x + y) / 21.0))
            b = int(128 + 110 * math.cos(math.hypot(x - 40, y - 30) / 11.0))
            px.append((max(0, min(255, r)), max(0, min(255, g)), max(0, min(255, b))))
    return px


def ref_pixels(name):
    """RGBA tuples for every sample image (alpha 255 where there is none)."""
    w, h, kind = IMAGES[name]
    if kind == "jpeg420":
        return w, h, [p + (255,) for p in smooth(w, h)]
    base = pattern(w, h, seed=1 if kind == "jpeg444" else 0)
    if kind == "rgba":
        return w, h, [p + (((i % w) * 255) // (w - 1),) for i, p in enumerate(base)]
    if kind == "palette":
        # 16 colours: quantize to 4 levels of R and G, B fixed by the row block.
        out = []
        for i, (r, g, b) in enumerate(base):
            out.append(((r >> 6) * 85, (g >> 6) * 85, 0 if (i // w) < h // 2 else 170, 255))
        return w, h, out
    return w, h, [p + (255,) for p in base]


# ---------------------------------------------------------------------------
# PNG

def _chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def png_encode(w, h, rows_bytes, bpp, color_type, palette=None):
    """rows_bytes: list of h raw scanlines; every filter type is used in turn."""
    raw = bytearray()
    prev = bytes(len(rows_bytes[0]))
    for y, row in enumerate(rows_bytes):
        ft = y % 5
        out = bytearray([ft])
        for i, v in enumerate(row):
            a = row[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            pred = [0, a, b, (a + b) // 2, _paeth(a, b, c)][ft]
            out.append((v - pred) & 0xFF)
        raw += out
        prev = row
    ihdr = struct.pack(">IIBBBBB", w, h, 8, color_type, 0, 0, 0)
    data = b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", ihdr)
    if palette:
        data += _chunk(b"PLTE", bytes(c for rgb in palette for c in rgb))
    return data + _chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + _chunk(b"IEND", b"")


def png_for(name):
    w, h, px = ref_pixels(name)
    kind = IMAGES[name][2]
    if kind == "rgba":
        rows = [bytes(c for p in px[y * w:(y + 1) * w] for c in p) for y in range(h)]
        return png_encode(w, h, rows, 4, 6)
    if kind == "palette":
        pal = sorted(set(p[:3] for p in px))
        idx = {c: i for i, c in enumerate(pal)}
        rows = [bytes(idx[p[:3]] for p in px[y * w:(y + 1) * w]) for y in range(h)]
        return png_encode(w, h, rows, 1, 3, palette=pal)
    rows = [bytes(c for p in px[y * w:(y + 1) * w] for c in p[:3]) for y in range(h)]
    return png_encode(w, h, rows, 3, 2)


# ---------------------------------------------------------------------------
# baseline JPEG (ITU T.81)

ZIGZAG = [0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14,
          21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53,
          60, 61, 54, 47, 55, 62, 63]
QL = [16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29,
      51, 87, 80, 62, 18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121,
      120, 101, 72, 92, 95, 98, 112, 100, 103, 99]
QC = [17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99,
      99, 99, 99, 99] + [99] * 32
# Annex K.3 tables: (BITS[1..16], HUFFVAL)
DC_L = ([0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0], list(range(12)))
DC_C = ([0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0], list(range(12)))
AC_L = ([0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D], bytes.fromhex(
    "01020300041105122131410613516107227114328191a1082342b1c11552d1f02433627282090a161718191a25262728292a3435363738"
    "393a434445464748494a535455565758595a636465666768696a737475767778797a838485868788898a92939495969798999aa2a3a4a5"
    "a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae1e2e3e4e5e6e7e8e9eaf1f2f3f4f5f6f7f8f9fa"))
AC_C = ([0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77], bytes.fromhex(
    "000102031104052131061241510761711322328108144291a1b1c109233352f0156272d10a162434e125f11718191a262728292a3536"
    "3738393a434445464748494a535455565758595a636465666768696a737475767778797a82838485868788898a92939495969798999a"
    "a2a3a4a5a6a7a8a9aab2b3b4b5b6b7b8b9bac2c3c4c5c6c7c8c9cad2d3d4d5d6d7d8d9dae2e3e4e5e6e7e8e9eaf2f3f4f5f6f7f8f9fa"))


def _huff_codes(table):
    bits, vals = table
    codes = {}
    code = 0
    k = 0
    for length in range(1, 17):
        for _ in range(bits[length - 1]):
            codes[vals[k]] = (code, length)
            code += 1
            k += 1
        code <<= 1
    return codes


class _Bits:
    def __init__(self):
        self.out = bytearray()
        self.acc = 0
        self.n = 0

    def put(self, code, length):
        for i in range(length - 1, -1, -1):
            self.acc = (self.acc << 1) | ((code >> i) & 1)
            self.n += 1
            if self.n == 8:
                self.out.append(self.acc)
                if self.acc == 0xFF:
                    self.out.append(0)
                self.acc = 0
                self.n = 0

    def flush(self):
        if self.n:
            self.put((1 << (8 - self.n)) - 1, 8 - self.n)


_COS = [[math.cos((2 * x + 1) * u * math.pi / 16) for x in range(8)] for u in range(8)]


def _fdct(block):
    out = [0.0] * 64
    for v in range(8):
        for u in range(8):
            s = 0.0
            for y in range(8):
                cy = _COS[v][y]
                row = block[y * 8:(y + 1) * 8]
                cu = _COS[u]
                s += cy * (row[0] * cu[0] + row[1] * cu[1] + row[2] * cu[2] + row[3] * cu[3] +
                           row[4] * cu[4] + row[5] * cu[5] + row[6] * cu[6] + row[7] * cu[7])
            cu_ = 1 / math.sqrt(2) if u == 0 else 1
            cv_ = 1 / math.sqrt(2) if v == 0 else 1
            out[v * 8 + u] = 0.25 * cu_ * cv_ * s
    return out


def _scale_q(q, quality):
    s = 5000 // quality if quality < 50 else 200 - quality * 2
    return [max(1, min(255, (v * s + 50) // 100)) for v in q]


def _category(v):
    v = abs(v)
    n = 0
    while v:
        n += 1
        v >>= 1
    return n


def _encode_block(bits, coefs, q, pred, dc_codes, ac_codes):
    zz = [int(round(coefs[ZIGZAG[i]] / q[ZIGZAG[i]])) for i in range(64)]
    diff = zz[0] - pred
    c = _category(diff)
    bits.put(*dc_codes[c])
    if c:
        bits.put(diff if diff >= 0 else diff + (1 << c) - 1, c)
    run = 0
    for i in range(1, 64):
        v = zz[i]
        if v == 0:
            run += 1
            continue
        while run > 15:
            bits.put(*ac_codes[0xF0])
            run -= 16
        c = _category(v)
        bits.put(*ac_codes[(run << 4) | c])
        bits.put(v if v >= 0 else v + (1 << c) - 1, c)
        run = 0
    if run:
        bits.put(*ac_codes[0x00])
    return zz[0]


def jpeg_encode(w, h, rgb, quality=90, subsample=False):
    ycc = []
    for r, g, b in rgb:
        y = 0.299 * r + 0.587 * g + 0.114 * b
        cb = -0.168736 * r - 0.331264 * g + 0.5 * b + 128
        cr = 0.5 * r - 0.418688 * g - 0.081312 * b + 128
        ycc.append((y, cb, cr))

    def sample(c, x, y):
        x = min(x, w - 1)
        y = min(y, h - 1)
        return ycc[y * w + x][c]

    ql, qc = _scale_q(QL, quality), _scale_q(QC, quality)
    dcl, dcc, acl, acc = (_huff_codes(DC_L), _huff_codes(DC_C), _huff_codes(AC_L), _huff_codes(AC_C))
    bits = _Bits()
    pred = [0, 0, 0]
    m = 16 if subsample else 8
    for my in range(0, h, m):
        for mx in range(0, w, m):
            nblk = 2 if subsample else 1
            for by in range(nblk):
                for bx in range(nblk):
                    blk = [sample(0, mx + bx * 8 + i % 8, my + by * 8 + i // 8) - 128 for i in range(64)]
                    pred[0] = _encode_block(bits, _fdct(blk), ql, pred[0], dcl, acl)
            for ci in (1, 2):
                if subsample:
                    blk = []
                    for i in range(64):
                        x0, y0 = mx + (i % 8) * 2, my + (i // 8) * 2
                        blk.append((sample(ci, x0, y0) + sample(ci, x0 + 1, y0) + sample(ci, x0, y0 + 1) +
                                    sample(ci, x0 + 1, y0 + 1)) / 4 - 128)
                else:
                    blk = [sample(ci, mx + i % 8, my + i // 8) - 128 for i in range(64)]
                pred[ci] = _encode_block(bits, _fdct(blk), qc, pred[ci], dcc, acc)
    bits.flush()
    out = bytearray(b"\xFF\xD8")
    out += b"\xFF\xE0" + struct.pack(">H5sBBBHHBB", 16, b"JFIF\0", 1, 1, 0, 1, 1, 0, 0)
    for tid, q in ((0, ql), (1, qc)):
        out += b"\xFF\xDB" + struct.pack(">HB", 67, tid) + bytes(q[ZIGZAG[i]] for i in range(64))
    hs = 0x22 if subsample else 0x11
    out += b"\xFF\xC0" + struct.pack(">HBHHB", 17, 8, h, w, 3) + bytes([1, hs, 0, 2, 0x11, 1, 3, 0x11, 1])
    for cls_id, table in ((0x00, DC_L), (0x10, AC_L), (0x01, DC_C), (0x11, AC_C)):
        b, v = table
        out += b"\xFF\xC4" + struct.pack(">HB", 2 + 1 + 16 + len(v), cls_id) + bytes(b) + bytes(v)
    out += b"\xFF\xDA" + struct.pack(">HB", 12, 3) + bytes([1, 0x00, 2, 0x11, 3, 0x11, 0, 63, 0])
    out += bits.out + b"\xFF\xD9"
    return bytes(out)


def jpeg_for(name):
    w, h, px = ref_pixels(name)
    sub = IMAGES[name][2] == "jpeg420"
    return jpeg_encode(w, h, [p[:3] for p in px], quality=92, subsample=sub)


_CACHE = {}


def encoded(name):
    if name not in _CACHE:
        _CACHE[name] = jpeg_for(name) if name.endswith(".jpg") else png_for(name)
    return _CACHE[name]


# ---------------------------------------------------------------------------
# sample texts (golden screenshots and the editor)

ARABIC = "مرحبا بالعالم"  # "Hello, world"
ARABIC_MIXED = ("النظام Aurora 1.6 يدعم "
                "العربية (٢٠٢٦)")
HEBREW = "שלום עולם"
JAPANESE = "日本語のテキスト、こんにちは世界。"
JAPANESE_MIXED = "アウロラ OS で日本語を入力する"


# ---------------------------------------------------------------------------
# a second test sound for the mixing test (two streams at once)

def mix_samples(seconds=1.0, lead=0.25):
    """Stereo int16 frames: `lead` seconds of silence (so the other stream
    is heard alone first wherever the two start), then a 330 Hz / 770 Hz
    pair at most 9000 (the sum with the 0.8 test sound stays below 21000:
    no clipping), the low 3 bits carrying a different frame hash."""
    rate = 48000
    n = int(rate * seconds)
    z = int(rate * lead)
    out = [(0, 0)] * z
    for i in range(n):
        ramp = min(1.0, i / 2400, (n - 1 - i) / 2400)
        l = int(9000 * ramp * math.sin(2 * math.pi * 330 * i / rate))
        r = int(8000 * ramp * math.sin(2 * math.pi * 770 * i / rate + 0.5))
        h = (i * 2246822519) & 0xFFFFFFFF
        l = (l & ~7) | (h >> 11 & 7)
        r = (r & ~7) | (h >> 19 & 7)
        out.append((l, r))
    return out


def wav_bytes(frames, rate=48000, channels=2):
    data = b"".join(struct.pack("<hh", l, r) for l, r in frames)
    fmt = struct.pack("<HHIIHH", 1, channels, rate, rate * channels * 2, channels * 2, 16)
    return (b"RIFF" + struct.pack("<I", 4 + 8 + len(fmt) + 8 + len(data)) + b"WAVE" +
            b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(data)) + data)


def samples():
    files = {"system/share/sounds/mix.wav": wav_bytes(mix_samples())}
    for name in IMAGES:
        files["system/share/images/" + name] = encoded(name)
    text = ("Arabic: " + ARABIC + "\n" + ARABIC_MIXED + "\nHebrew: " + HEBREW + "\nJapanese: " + JAPANESE + "\n"
            + JAPANESE_MIXED + "\n")
    files["system/share/samples/languages.txt"] = text.encode("utf-8")
    return files


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    for k, v in samples().items():
        p = out / Path(k).name
        p.write_bytes(v)
        print(p, len(v))


if __name__ == "__main__":
    main()
