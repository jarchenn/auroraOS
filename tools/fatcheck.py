#!/usr/bin/env python3
"""Independent FAT32 reader and consistency checker (1.7).

Written from Microsoft's FAT specification (fatgen103), sharing no code
with kernel/fs/fat32.c. Used by tools/storage2_test.py next to pyfatfs:
pyfatfs reads and writes the files "as another OS"; this module checks the
structure Aurora left behind more strictly than pyfatfs does:

  * both FAT copies are identical, entries 0 and 1 are reserved values;
  * every chain stays in range, never reaches a free or bad cluster, and
    has exactly ceil(size / cluster) clusters for a file;
  * no cluster belongs to two chains (cross-links);
  * no cluster is allocated without being reachable (lost clusters);
  * every long-name run has the right order, checksum and terminator;
  * "." and ".." of every directory point where they should;
  * FSInfo's free count is either "unknown" or right.

Usage as a module: check(path, offset=0) -> (tree, problems) where tree is
{"/dir/name": bytes or None (a directory)}.
"""
import struct
import sys


class Fat32:
    def __init__(self, data, offset=0):
        self.d = data
        self.off = offset
        b = self.sector(0)
        if b[510:512] != b"\x55\xaa" or b[82:87] != b"FAT32":
            raise ValueError("not a FAT32 volume")
        (self.bps,) = struct.unpack_from("<H", b, 11)
        self.spc = b[13]
        (self.reserved,) = struct.unpack_from("<H", b, 14)
        self.nfats = b[16]
        (self.total,) = struct.unpack_from("<I", b, 32)
        (self.fatsz,) = struct.unpack_from("<I", b, 36)
        (self.root,) = struct.unpack_from("<I", b, 44)
        (self.fsinfo,) = struct.unpack_from("<H", b, 48)
        if self.bps != 512:
            raise ValueError("only 512-byte sectors")
        self.data_start = self.reserved + self.nfats * self.fatsz
        self.clusters = (self.total - self.data_start) // self.spc
        fat0 = self.raw(self.reserved * 512, self.fatsz * 512)
        self.fats = [self.raw((self.reserved + i * self.fatsz) * 512, self.fatsz * 512) for i in range(self.nfats)]
        self.fat = [v & 0x0FFFFFFF for v in struct.unpack_from(f"<{len(fat0) // 4}I", fat0)]
        self.label = b[71:82].decode("ascii", "replace").rstrip()

    def raw(self, pos, n):
        return self.d[self.off + pos:self.off + pos + n]

    def sector(self, s):
        return self.raw(s * 512, 512)

    def cluster(self, c):
        return self.raw((self.data_start + (c - 2) * self.spc) * 512, self.spc * 512)

    def chain(self, c, problems, what):
        out = []
        seen = set()
        while 2 <= c < 0x0FFFFFF8:
            if c >= self.clusters + 2:
                problems.append(f"{what}: chain leaves the volume at {c}")
                break
            if c in seen:
                problems.append(f"{what}: chain loops at {c}")
                break
            seen.add(c)
            out.append(c)
            nxt = self.fat[c]
            if nxt == 0:
                problems.append(f"{what}: chain reaches free cluster after {c}")
                break
            if nxt == 0x0FFFFFF7:
                problems.append(f"{what}: chain reaches a bad cluster after {c}")
                break
            c = nxt
        return out


def lfn_sum(short):
    s = 0
    for ch in short:
        s = (((s & 1) << 7) + (s >> 1) + ch) & 0xFF
    return s


def check(path, offset=0):
    data = open(path, "rb").read()
    fs = Fat32(data, offset)
    problems = []
    for i in range(1, fs.nfats):
        if fs.fats[i] != fs.fats[0]:
            problems.append(f"FAT copy {i} differs from FAT 0")
    if fs.fat[0] & 0x0FFFFF00 != 0x0FFFFF00 or fs.fat[1] < 0x0FFFFFF8:
        problems.append(f"reserved FAT entries look wrong: {fs.fat[0]:08x} {fs.fat[1]:08x}")
    owner = {}
    tree = {}
    cb = fs.spc * 512

    def claim(clusters, what):
        for c in clusters:
            if c in owner:
                problems.append(f"cluster {c} is in both {owner[c]} and {what}")
            owner[c] = what

    def walk(dcl, dpath, parent_cl, depth):
        if depth > 32:
            problems.append(f"{dpath}: too deep")
            return
        clusters = fs.chain(dcl, problems, dpath or "/")
        claim(clusters, dpath or "/")
        raw = b"".join(fs.cluster(c) for c in clusters)
        lfn = {}
        lfn_sumv = None
        expect = 0
        for i in range(0, len(raw), 32):
            e = raw[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5:
                lfn, expect = {}, 0
                continue
            attr = e[11]
            if attr == 0x0F:
                seq = e[0] & 0x1F
                if e[0] & 0x40:
                    lfn, lfn_sumv, expect = {}, e[13], seq
                if seq != expect or e[13] != lfn_sumv:
                    problems.append(f"{dpath}: long-name entries out of order or with a wrong checksum")
                    lfn, expect = {}, 0
                    continue
                chars = e[1:11] + e[14:26] + e[28:32]
                lfn[seq] = chars
                expect -= 1
                continue
            if attr & 0x08:
                lfn = {}
                continue
            short = e[0:11]
            name = None
            if lfn:
                if expect != 0 or lfn_sum(short) != lfn_sumv:
                    problems.append(f"{dpath}: long name does not belong to {short!r} (checksum)")
                else:
                    u = b"".join(lfn[k] for k in sorted(lfn))
                    units = struct.unpack(f"<{len(u) // 2}H", u)
                    if 0 in units:
                        units = units[:units.index(0)]
                    elif units and units[-1] == 0xFFFF:
                        problems.append(f"{dpath}: long name without terminator")
                    name = struct.pack(f"<{len(units)}H", *units).decode("utf-16-le", "replace")
            lfn = {}
            base = short[0:8].decode("latin-1").rstrip()
            ext = short[8:11].decode("latin-1").rstrip()
            if e[12] & 0x08:
                base = base.lower()
            if e[12] & 0x10:
                ext = ext.lower()
            sname = base + ("." + ext if ext else "")
            if sname in (".", ".."):
                (hi, lo) = struct.unpack_from("<HH", e, 20)[0], struct.unpack_from("<H", e, 26)[0]
                target = hi << 16 | lo
                want = dcl if sname == "." else (0 if parent_cl == fs.root else parent_cl)
                if target != want:
                    problems.append(f"{dpath}: '{sname}' points to {target}, expected {want}")
                continue
            if name is None:
                name = sname
            full = (dpath or "") + "/" + name
            first = struct.unpack_from("<H", e, 20)[0] << 16 | struct.unpack_from("<H", e, 26)[0]
            (size,) = struct.unpack_from("<I", e, 28)
            if attr & 0x10:
                tree[full] = None
                if first < 2:
                    problems.append(f"{full}: directory without a cluster")
                    continue
                walk(first, full, dcl, depth + 1)
            else:
                ch = fs.chain(first, problems, full) if first else []
                want = (size + cb - 1) // cb
                if len(ch) != want:
                    problems.append(f"{full}: {len(ch)} clusters for {size} bytes (expected {want})")
                claim(ch, full)
                tree[full] = b"".join(fs.cluster(c) for c in ch)[:size]

    walk(fs.root, "", fs.root, 0)
    allocated = {c for c in range(2, fs.clusters + 2) if fs.fat[c] not in (0, 0x0FFFFFF7)}
    lost = sorted(allocated - set(owner))
    if lost:
        problems.append(f"{len(lost)} lost clusters (allocated, not reachable), first {lost[:5]}")
    free = sum(1 for c in range(2, fs.clusters + 2) if fs.fat[c] == 0)
    if fs.fsinfo:
        fi = fs.sector(fs.fsinfo)
        if fi[0:4] == b"RRaA":
            (fc,) = struct.unpack_from("<I", fi, 488)
            if fc != 0xFFFFFFFF and fc != free:
                problems.append(f"FSInfo free count {fc}, actually {free}")
    return tree, problems


if __name__ == "__main__":
    t, p = check(sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 0)
    for k in sorted(t):
        print(k, "dir" if t[k] is None else len(t[k]))
    print("\n".join(p) or "clean")
    sys.exit(1 if p else 0)
