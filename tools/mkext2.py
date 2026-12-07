#!/usr/bin/env python3
"""Builds ext2 images from a dict of files (1.7, for interop tests).

No ext2 tool (mke2fs, genext2fs, debugfs) exists on the Windows build
host, so this writer was written from the ext2 layout documentation (the
"Second Extended File System" description by Dave Poirier and the Linux
kernel's Documentation/filesystems/ext2), sharing no code with
kernel/fs/ext2.c. Images: revision 1, 1 KiB blocks, two block groups
(sparse_super: superblock and descriptor copies in group 1), 256-byte
inodes, the filetype feature, root (inode 2) and lost+found (inode 11),
files using direct, single- and double-indirect blocks, directories over
several blocks, fast symbolic links. Bitmaps and free counts are kept
right.

build(path, files, label="", offset=0, size=16 MiB) where files maps
"dir/sub/name" to bytes, None (a directory) or ("symlink", target).
"""
import struct
import time

BS = 1024
BPG = 8192
INODE_SIZE = 256
IPG = 256


def build(path, files, label="", offset=0, size=16 << 20):
    nblocks = size // BS
    groups = -(-(nblocks - 1) // BPG)
    ninodes = groups * IPG
    itable_blocks = IPG * INODE_SIZE // BS
    img = bytearray(size)
    block_used = bytearray(nblocks)
    inode_used = bytearray(ninodes + 1)

    def group_start(g):
        return 1 + g * BPG

    def has_super(g):
        if g in (0, 1):
            return True
        for p in (3, 5, 7):
            x = p
            while x < g:
                x *= p
            if x == g:
                return True
        return False

    layout = []
    for g in range(groups):
        s = group_start(g)
        meta = 2 if has_super(g) else 0  # superblock + one descriptor block
        layout.append((s + meta, s + meta + 1, s + meta + 2))  # block bitmap, inode bitmap, inode table
        for b in range(s, s + meta + 2 + itable_blocks):
            block_used[b] = 1
    block_used[0] = 1  # the boot block of a 1 KiB volume
    nxt = [layout[0][2] + itable_blocks]

    def alloc():
        b = nxt[0]
        while block_used[b]:
            b += 1
        block_used[b] = 1
        nxt[0] = b + 1
        return b

    def put_block(b, data):
        img[b * BS:b * BS + len(data)] = data

    now = 1794060000

    def write_inode(ino, mode, size_, blocks, links, fast=None):
        g, idx = divmod(ino - 1, IPG)
        pos = layout[g][2] * BS + idx * INODE_SIZE
        ino_raw = bytearray(INODE_SIZE)
        struct.pack_into("<HHIIIIIHHII", ino_raw, 0, mode, 0, size_ & 0xFFFFFFFF, now, now, now, 0, 0, links,
                         len([b for b in blocks if b]) * (BS // 512), 0)
        if fast is not None:
            ino_raw[40:40 + len(fast)] = fast
        else:
            struct.pack_into("<15I", ino_raw, 40, *blocks)
        struct.pack_into("<I", ino_raw, 108, size_ >> 32)
        struct.pack_into("<H", ino_raw, 128, 32)  # i_extra_isize
        img[pos:pos + INODE_SIZE] = ino_raw
        inode_used[ino] = 1

    def store(data):
        """Blocks for data: i_block[15] and all blocks used (incl. indirect)."""
        n = -(-len(data) // BS)
        per = BS // 4
        datab = []
        for i in range(n):
            b = alloc()
            put_block(b, data[i * BS:(i + 1) * BS])
            datab.append(b)
        iblock = [0] * 15
        for i in range(min(12, n)):
            iblock[i] = datab[i]
        rest = datab[12:]
        if rest:
            ind = alloc()
            chunk = rest[:per]
            put_block(ind, struct.pack(f"<{len(chunk)}I", *chunk))
            iblock[12] = ind
            rest = rest[per:]
        if rest:
            dind = alloc()
            ptrs = []
            while rest:
                chunk = rest[:per]
                rest = rest[per:]
                ind = alloc()
                put_block(ind, struct.pack(f"<{len(chunk)}I", *chunk))
                ptrs.append(ind)
            if len(ptrs) > per:
                raise ValueError("file too large for this writer (no triple indirect)")
            put_block(dind, struct.pack(f"<{len(ptrs)}I", *ptrs))
            iblock[13] = dind
        return iblock

    # inode numbers: 1..10 reserved, 11 lost+found, files from 12
    dirs = {"": {"ino": 2, "entries": []}}
    next_ino = [12]
    tree = {}
    for p in sorted(files):
        parts = p.strip("/").split("/")
        for k in range(1, len(parts)):
            tree.setdefault("/".join(parts[:k]), None)
        tree[p.strip("/")] = files[p]
    for p in sorted(tree, key=lambda x: (x.count("/"), x)):
        if tree[p] is None:
            dirs[p] = {"ino": next_ino[0], "entries": []}
            next_ino[0] += 1
    inos = {}
    for p in sorted(tree):
        parent = p.rpartition("/")[0]
        if tree[p] is None:
            ino, kind = dirs[p]["ino"], 2
        else:
            ino, kind = next_ino[0], (7 if isinstance(tree[p], tuple) else 1)
            next_ino[0] += 1
        inos[p] = ino
        dirs[parent]["entries"].append((p.rpartition("/")[2], ino, kind))
    dirs[""]["entries"].append(("lost+found", 11, 2))
    dirs["lost+found"] = {"ino": 11, "entries": []}
    for p, v in tree.items():
        if v is None:
            continue
        if isinstance(v, tuple):
            target = v[1].encode()
            write_inode(inos[p], 0xA1FF, len(target), [0] * 15, 1, fast=target)
        else:
            write_inode(inos[p], 0x81A4, len(v), store(v), 1)

    def dir_bytes(d, me, parent):
        ents = [(".", me, 2), ("..", parent, 2)] + d["entries"]
        out = bytearray()
        block = bytearray()
        for i, (name, ino, kind) in enumerate(ents):
            nb = name.encode()
            rec = (8 + len(nb) + 3) & ~3
            if len(block) + rec > BS:
                # extend the last entry of this block to its end
                last = block_last[0]
                struct.pack_into("<H", block, last + 4, BS - last)
                out += block + bytes(BS - len(block))
                block = bytearray()
            block_last[0] = len(block)
            block += struct.pack("<IHBB", ino, rec, len(nb), kind) + nb + bytes(rec - 8 - len(nb))
        last = block_last[0]
        struct.pack_into("<H", block, last + 4, BS - last)
        out += block + bytes(BS - len(block))
        return bytes(out)

    block_last = [0]
    for p, d in dirs.items():
        parent = 2 if p.count("/") == 0 else dirs[p.rpartition("/")[0]]["ino"]
        if p == "":
            parent = 2
        data = dir_bytes(d, d["ino"], parent)
        nsub = sum(1 for e in d["entries"] if e[2] == 2)
        write_inode(d["ino"], 0x41ED, len(data), store(data), 2 + nsub)
    for i in range(1, 11):
        inode_used[i] = 1
    # superblock and descriptors
    free_blocks = nblocks - sum(block_used)
    free_inodes = ninodes - sum(inode_used[1:])
    sb = bytearray(1024)
    struct.pack_into("<IIIIIIIIIIIIIHHHHHHIIIIHH", sb, 0, ninodes, nblocks, 0, free_blocks, free_inodes, 1, 0, 0,
                     BPG, BPG, IPG, now, now, 0, 20, 0xEF53, 1, 1, 0, now, 0, 0, 1, 0, 0)
    struct.pack_into("<IHH", sb, 84, 11, INODE_SIZE, 0)          # first ino, inode size, block group nr
    struct.pack_into("<III", sb, 92, 0, 0x0002, 0x0001)          # compat, incompat=filetype, ro=sparse_super
    sb[104:120] = bytes(range(16))                               # uuid
    sb[120:136] = label.encode()[:16].ljust(16, b"\0")
    for g in range(groups):
        if not has_super(g):
            continue
        s = group_start(g)
        sbg = bytearray(sb)
        struct.pack_into("<H", sbg, 90, g)
        img[s * BS:s * BS + 1024] = sbg
    gdt = bytearray(BS)
    for g in range(groups):
        bb, ib, it = layout[g]
        lo, hi = group_start(g), min(group_start(g) + BPG, nblocks)
        bfree = sum(1 for b in range(lo, hi) if not block_used[b])
        ifree = sum(1 for i in range(g * IPG + 1, (g + 1) * IPG + 1) if not inode_used[i])
        ndirs = sum(1 for d in dirs.values() if (d["ino"] - 1) // IPG == g)
        struct.pack_into("<IIIHHH", gdt, g * 32, bb, ib, it, bfree, ifree, ndirs)
        bm = bytearray(BS)
        for b in range(lo, lo + BPG):
            if b >= nblocks or block_used[b]:
                bm[(b - lo) // 8] |= 1 << ((b - lo) % 8)
        img[bb * BS:bb * BS + BS] = bm
        im = bytearray(BS)
        for i in range(IPG):
            if inode_used[g * IPG + 1 + i]:
                im[i // 8] |= 1 << (i % 8)
        for i in range(IPG, BS * 8):
            im[i // 8] |= 1 << (i % 8)
        img[ib * BS:ib * BS + BS] = im
    for g in range(groups):
        if has_super(g):
            s = group_start(g)
            img[(s + 1) * BS:(s + 2) * BS] = gdt
    with open(path, "r+b") as f:
        f.seek(offset)
        f.write(img)


if __name__ == "__main__":
    import sys
    p = sys.argv[1]
    with open(p, "wb") as f:
        f.truncate(16 << 20)
    build(p, {"hello.txt": b"hello\n", "dir/sub/big.bin": bytes(range(256)) * 2000, "dir/link": ("symlink", "x")},
          label="test")
    print("wrote", p)
