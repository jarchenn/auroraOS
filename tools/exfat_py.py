#!/usr/bin/env python3
"""Independent exFAT implementation in Python (1.7), for interop tests.

No exFAT tool is available on the Windows build host (no mkfs.exfat,
fsck.exfat, 7-Zip or Python package), so this module was written from
Microsoft's exFAT file system specification, sharing no code with
kernel/fs/exfat.c. It plays "the other OS" in tools/storage2_test.py:

  * format(path, size, label): boot region with checksum (main and
    backup), one FAT, allocation bitmap, an up-case table (uncompressed,
    128 entries: a different form from the one Aurora's own formatter
    writes), root directory with label;
  * Volume(path).write(path, data) / mkdir(path): files are allocated as
    contiguous runs with NoFatChain set (as Windows does), directories
    with FAT chains;
  * Volume(path).tree(): every file and directory, read back;
  * Volume(path).check(): boot checksum, entry-set checksums, name hashes,
    stream lengths, and that the allocation bitmap marks exactly the
    clusters in use (no leaks, no double use).
"""
import struct

SECTOR = 512
T_BITMAP, T_UPCASE, T_LABEL, T_FILE, T_STREAM, T_NAME = 0x81, 0x82, 0x83, 0x85, 0xC0, 0xC1


def boot_checksum(region):
    chk = 0
    for i in range(SECTOR * 11):
        if i in (106, 107, 112):
            continue
        chk = ((chk >> 1) | ((chk & 1) << 31)) + region[i] & 0xFFFFFFFF
    return chk


def table_checksum(t):
    chk = 0
    for b in t:
        chk = ((chk >> 1) | ((chk & 1) << 31)) + b & 0xFFFFFFFF
    return chk


def set_checksum(entries):
    raw = b"".join(entries)
    chk = 0
    for i, b in enumerate(raw):
        if i in (2, 3):
            continue
        chk = ((chk >> 1) | ((chk & 1) << 15)) + b & 0xFFFF
    return chk


def utf16_units(name):
    raw = name.encode("utf-16-le")
    return list(struct.unpack(f"<{len(raw) // 2}H", raw))


def name_hash_units(units, table):
    h = 0
    for ch in units:
        u = table.get(ch, ch)
        for b in (u & 0xFF, u >> 8):
            h = ((h >> 1) | ((h & 1) << 15)) + b & 0xFFFF
    return h


def dos_ts(t=1794060000):
    import time
    tm = time.gmtime(t)
    date = (tm.tm_year - 1980) << 9 | tm.tm_mon << 5 | tm.tm_mday
    tt = tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec // 2
    return date << 16 | tt


def format(path, size, label="HOSTEX", offset=0, spc_shift=3):
    """Formats [offset, offset+size) of the file at `path`."""
    total = size // SECTOR
    spc = 1 << spc_shift
    fat_off = 64
    fat_len = 1
    for _ in range(10):
        heap = -(-(fat_off + fat_len) // spc) * spc
        clusters = (total - heap) // spc
        need = -(-((clusters + 2) * 4) // SECTOR)
        if need <= fat_len:
            break
        fat_len = need
    heap = -(-(fat_off + fat_len) // spc) * spc
    clusters = (total - heap) // spc
    cb = SECTOR * spc
    bm_bytes = -(-clusters // 8)
    bm_clus = -(-bm_bytes // cb)
    table = bytearray()
    for i in range(128):
        table += struct.pack("<H", i - 32 if ord("a") <= i <= ord("z") else i)
    up_clus = -(-len(table) // cb)
    c_bm, c_up = 2, 2 + bm_clus
    c_root = c_up + up_clus
    img = bytearray(size)
    b = bytearray(SECTOR)
    b[0:3] = b"\xEB\x76\x90"
    b[3:11] = b"EXFAT   "
    struct.pack_into("<QQIIIIIIHHBBBBB", b, 64, 0, total, fat_off, fat_len, heap, clusters, c_root, 0x5E5E1717,
                     0x0100, 0, 9, spc_shift, 1, 0x80, 0)
    b[510:512] = b"\x55\xaa"
    region = bytearray(b) + bytearray(SECTOR * 11)
    for i in range(1, 9):
        region[i * SECTOR + SECTOR - 4:i * SECTOR + SECTOR] = b"\x00\x00\x55\xaa"
    chk = boot_checksum(region)
    region = region[:11 * SECTOR] + struct.pack("<I", chk) * 128
    img[0:12 * SECTOR] = region
    img[12 * SECTOR:24 * SECTOR] = region
    fat = [0] * (clusters + 2)
    fat[0], fat[1] = 0xFFFFFFF8, 0xFFFFFFFF
    for i in range(bm_clus):
        fat[c_bm + i] = c_bm + i + 1 if i + 1 < bm_clus else 0xFFFFFFFF
    for i in range(up_clus):
        fat[c_up + i] = c_up + i + 1 if i + 1 < up_clus else 0xFFFFFFFF
    fat[c_root] = 0xFFFFFFFF
    img[fat_off * SECTOR:fat_off * SECTOR + len(fat) * 4] = struct.pack(f"<{len(fat)}I", *fat)
    bm = bytearray(bm_bytes)
    for c in range(2, c_root + 1):
        bm[(c - 2) // 8] |= 1 << ((c - 2) % 8)

    def cpos(c):
        return (heap + (c - 2) * spc) * SECTOR

    img[cpos(c_bm):cpos(c_bm) + bm_bytes] = bm
    img[cpos(c_up):cpos(c_up) + len(table)] = table
    root = bytearray(32 * 3)
    units = utf16_units(label)[:11]
    root[0] = T_LABEL
    root[1] = len(units)
    root[2:2 + 2 * len(units)] = struct.pack(f"<{len(units)}H", *units)
    root[32] = T_BITMAP
    struct.pack_into("<IQ", root, 32 + 20, c_bm, bm_bytes)
    root[64] = T_UPCASE
    struct.pack_into("<I", root, 64 + 4, table_checksum(table))
    struct.pack_into("<IQ", root, 64 + 20, c_up, len(table))
    img[cpos(c_root):cpos(c_root) + len(root)] = root
    with open(path, "r+b") as f:
        f.seek(offset)
        f.write(img)


class Volume:
    def __init__(self, path, offset=0):
        self.path = path
        self.offset = offset
        with open(path, "rb") as f:
            f.seek(offset)
            boot = f.read(12 * SECTOR)
            if boot[3:11] != b"EXFAT   ":
                raise ValueError("not exFAT")
            (self.total, self.fat_off, self.fat_len, self.heap, self.clusters, self.root, _ser, _rev, _flags,
             bps, self.spc_shift, nfats, _drv, _pct) = struct.unpack_from("<QIIIIIIHHBBBBB", boot, 72)
            if bps != 9:
                raise ValueError("only 512-byte sectors")
            f.seek(offset)
            self.img = bytearray(f.read(self.total * SECTOR))
        self.boot_ok = all(struct.unpack_from("<I", self.img, 11 * SECTOR + 4 * i)[0] == boot_checksum(self.img)
                           for i in range(128))
        self.cb = SECTOR << self.spc_shift
        fat_raw = self.img[self.fat_off * SECTOR:(self.fat_off + self.fat_len) * SECTOR]
        self.fat = list(struct.unpack_from(f"<{self.clusters + 2}I", fat_raw))
        self.table = {}
        self.bitmap = None
        self.label = ""
        for e in self.entries((self.root, 0, False, True)):
            t = e[0]
            if t == T_BITMAP:
                self.bm_cluster, self.bm_len = struct.unpack_from("<IQ", e, 20)
                self.bitmap = bytearray(self.read_stream((self.bm_cluster, self.bm_len, False, False))[:self.bm_len])
            elif t == T_UPCASE:
                c, n = struct.unpack_from("<IQ", e, 20)
                t_raw = self.read_stream((c, n, False, False))[:n]
                self.table_ok = table_checksum(t_raw) == struct.unpack_from("<I", e, 4)[0]
                idx = 0
                vals = struct.unpack(f"<{n // 2}H", t_raw)
                i = 0
                while i < len(vals):
                    if vals[i] == 0xFFFF and i + 1 < len(vals):
                        idx += vals[i + 1]
                        i += 2
                        continue
                    if vals[i] != idx:
                        self.table[idx] = vals[i]
                    idx += 1
                    i += 1
            elif t == T_LABEL:
                n = e[1]
                self.label = bytes(e[2:2 + 2 * n]).decode("utf-16-le")

    # ---- low level ----
    def cpos(self, c):
        return (self.heap + (c - 2) * (1 << self.spc_shift)) * SECTOR

    def clusters_of(self, st):
        first, size, nofat, root = st
        out = []
        if nofat:
            return [first + i for i in range(-(-size // self.cb))] if first else []
        c = first
        limit = -(-size // self.cb) if not root else 1 << 30
        while 2 <= c < self.clusters + 2 and len(out) < limit:
            if c in out:
                raise ValueError("FAT chain loops")
            out.append(c)
            c = self.fat[c]
        return out

    def read_stream(self, st):
        return b"".join(bytes(self.img[self.cpos(c):self.cpos(c) + self.cb]) for c in self.clusters_of(st))

    def entries(self, st):
        raw = self.read_stream(st)
        for i in range(0, len(raw), 32):
            e = raw[i:i + 32]
            if e[0] == 0:
                return
            yield e

    def sets(self, st):
        """(name, attr, stream, valid, entry index, count) for each file set."""
        raw = self.read_stream(st)
        n = len(raw) // 32
        i = 0
        while i < n:
            e = raw[i * 32:i * 32 + 32]
            if e[0] == 0:
                return
            if e[0] != T_FILE:
                i += 1
                continue
            sc = e[1]
            ents = [raw[(i + k) * 32:(i + k) * 32 + 32] for k in range(sc + 1)]
            yield i, ents
            i += sc + 1

    def parse(self, ents):
        f, x = ents[0], ents[1]
        attr = struct.unpack_from("<H", f, 4)[0]
        nlen = x[3]
        valid = struct.unpack_from("<Q", x, 8)[0]
        first = struct.unpack_from("<I", x, 20)[0]
        size = struct.unpack_from("<Q", x, 24)[0]
        units = []
        for e in ents[2:]:
            units += struct.unpack_from("<15H", e, 2)
        units = units[:nlen]
        name = struct.pack(f"<{len(units)}H", *units).decode("utf-16-le", "replace")
        return name, attr, (first, size, bool(x[1] & 2), False), valid, units

    # ---- reading ----
    def tree(self):
        out = {}

        def walk(st, prefix):
            for _, ents in self.sets(st):
                name, attr, s, valid, _ = self.parse(ents)
                full = prefix + "/" + name
                if attr & 0x10:
                    out[full] = None
                    walk(s, full)
                else:
                    out[full] = self.read_stream(s)[:valid] + bytes(s[1] - valid)

        walk((self.root, 0, False, True), "")
        return out

    def check(self):
        problems = []
        if not self.boot_ok:
            problems.append("boot region checksum wrong")
        if not getattr(self, "table_ok", False):
            problems.append("up-case table checksum wrong")
        used = {}

        def claim(cs, what):
            for c in cs:
                if c in used:
                    problems.append(f"cluster {c} in both {used[c]} and {what}")
                used[c] = what

        claim(self.clusters_of((self.root, 0, False, True)), "root")
        claim(self.clusters_of((self.bm_cluster, self.bm_len, False, False)), "bitmap")
        for e in self.entries((self.root, 0, False, True)):
            if e[0] == T_UPCASE:
                c, n = struct.unpack_from("<IQ", e, 20)
                claim(self.clusters_of((c, n, False, False)), "upcase")

        def walk(st, prefix):
            for _, ents in self.sets(st):
                if ents[1][0] != T_STREAM:
                    problems.append(f"{prefix}: set without stream entry")
                    continue
                if set_checksum(ents) != struct.unpack_from("<H", ents[0], 2)[0]:
                    problems.append(f"{prefix}: entry set checksum wrong")
                name, attr, s, valid, units = self.parse(ents)
                full = prefix + "/" + name
                if name_hash_units(units, self.table) != struct.unpack_from("<H", ents[1], 4)[0]:
                    problems.append(f"{full}: name hash wrong")
                if valid > s[1]:
                    problems.append(f"{full}: valid length beyond data length")
                cs = self.clusters_of(s)
                if len(cs) != -(-s[1] // self.cb):
                    problems.append(f"{full}: {len(cs)} clusters for {s[1]} bytes")
                claim(cs, full)
                if attr & 0x10:
                    walk(s, full)

        walk((self.root, 0, False, True), "")
        for c in range(2, self.clusters + 2):
            bit = (self.bitmap[(c - 2) // 8] >> ((c - 2) % 8)) & 1
            if bit and c not in used:
                problems.append(f"cluster {c} marked in the bitmap but unused")
            if not bit and c in used:
                problems.append(f"cluster {c} used by {used[c]} but free in the bitmap")
        return problems

    # ---- writing (contiguous files, as Windows does) ----
    def alloc_run(self, n):
        run = 0
        for c in range(2, self.clusters + 2):
            if (self.bitmap[(c - 2) // 8] >> ((c - 2) % 8)) & 1:
                run = 0
                continue
            run += 1
            if run == n:
                first = c - n + 1
                for k in range(first, c + 1):
                    self.bitmap[(k - 2) // 8] |= 1 << ((k - 2) % 8)
                return first
        raise RuntimeError("volume full")

    def find_dir(self, path):
        st = (self.root, 0, False, True)
        loc = None
        for comp in [p for p in path.split("/") if p]:
            for idx, ents in self.sets(st):
                name, attr, s, _, _ = self.parse(ents)
                if name.upper() == comp.upper() and attr & 0x10:
                    st, loc = s, (st, idx, len(ents))
                    break
            else:
                raise FileNotFoundError(path)
        return st, loc

    def put_set(self, st, ents):
        """Writes an entry set into free slots of directory st (no growth:
        directories made here get 4 clusters, enough for the tests)."""
        cs = self.clusters_of(st)
        raw = b"".join(bytes(self.img[self.cpos(c):self.cpos(c) + self.cb]) for c in cs)
        need = len(ents)
        run = 0
        for i in range(len(raw) // 32):
            if raw[i * 32] & 0x80:
                run = 0
                continue
            run += 1
            if run == need:
                start = i - need + 1
                for k, e in enumerate(ents):
                    pos = (start + k) * 32
                    c = cs[pos // self.cb]
                    at = self.cpos(c) + pos % self.cb
                    self.img[at:at + 32] = e
                return
        raise RuntimeError("directory full")

    def make_set(self, name, attr, first, size, nofat):
        units = utf16_units(name)
        f = bytearray(32)
        x = bytearray(32)
        names = []
        for i in range(0, len(units), 15):
            m = bytearray(32)
            m[0] = T_NAME
            part = units[i:i + 15] + [0] * (15 - len(units[i:i + 15]))
            struct.pack_into("<15H", m, 2, *part)
            names.append(m)
        f[0] = T_FILE
        f[1] = 1 + len(names)
        struct.pack_into("<H", f, 4, attr)
        ts = dos_ts()
        struct.pack_into("<III", f, 8, ts, ts, ts)
        f[22] = f[23] = f[24] = 0x80
        x[0] = T_STREAM
        x[1] = 1 | (2 if nofat else 0)
        x[3] = len(units)
        struct.pack_into("<H", x, 4, name_hash_units(units, self.table))
        struct.pack_into("<Q", x, 8, size)
        struct.pack_into("<IQ", x, 20, first, size)
        ents = [f, x] + names
        struct.pack_into("<H", f, 2, set_checksum(ents))
        return ents

    def write(self, path, data):
        d, _, leaf = path.rpartition("/")
        st, _ = self.find_dir(d)
        n = -(-len(data) // self.cb)
        first = self.alloc_run(n) if n else 0
        if n:
            pos = self.cpos(first)
            self.img[pos:pos + len(data)] = data
        self.put_set(st, self.make_set(leaf, 0x20, first, len(data), True))

    def mkdir(self, path):
        d, _, leaf = path.rpartition("/")
        st, _ = self.find_dir(d)
        n = 4
        first = self.alloc_run(n)
        for k in range(n):
            self.fat[first + k] = first + k + 1 if k + 1 < n else 0xFFFFFFFF
            pos = self.cpos(first + k)
            self.img[pos:pos + self.cb] = bytes(self.cb)
        self.put_set(st, self.make_set(leaf, 0x10, first, n * self.cb, False))

    def save(self):
        fat_raw = struct.pack(f"<{len(self.fat)}I", *self.fat)
        self.img[self.fat_off * SECTOR:self.fat_off * SECTOR + len(fat_raw)] = fat_raw
        bm_cs = self.clusters_of((self.bm_cluster, self.bm_len, False, False))
        raw = bytes(self.bitmap) + bytes(len(bm_cs) * self.cb - len(self.bitmap))
        for i, c in enumerate(bm_cs):
            self.img[self.cpos(c):self.cpos(c) + self.cb] = raw[i * self.cb:(i + 1) * self.cb]
        with open(self.path, "r+b") as f:
            f.seek(self.offset)
            f.write(self.img)
