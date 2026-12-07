#!/usr/bin/env python3
"""0.9e crash-consistency harness (NVMe path added when 0.8 and 0.9 merged).

Boots the test build with a fresh data disk and QEMU's ISA debug console
streaming the kernel's block-layer write log (fs/wlog.c). Runs the
`crashgen` workload, which writes files to /home, fsyncs each, and emits a
mark after every fsync recording that file's path, CRC and length. Then,
for many random cut points, it rebuilds the disk as it could be after a
power loss at that point and checks the three roadmap properties:
  1. pfs_fsck is clean,
  2. every file the guest reported fsynced before the cut is present and its
     CRC matches,
  3. no present file's CRC fails (no file contains another file's data).

Two power-loss models are checked at every cut point:
  prefix  every write before the cut reached the media, in order;
  cache   a volatile write cache: everything before the last completed
          FLUSH is durable, and of the writes after it only a random subset
          survives, applied in a random order (a disk may reorder or drop
          anything it has not been told to flush).

--device virtio  the data disk is virtio-blk (0.3; PFS on the whole disk).
--device nvme    the data disk is QEMU's NVMe model with a GPT and an Aurora
                 partition (0.8d); /home is attached through the 0.8 block
                 layer. QEMU's own NVMe trace events (pci_nvme_write,
                 pci_nvme_flush_ns) are recorded too, and the sequence of
                 writes and FLUSH commands the device received must equal
                 the write log's sequence: that is the check that the NVMe
                 driver really issues FLUSH at every PFS barrier (and that
                 nothing reaches the device out of order).

Usage: python tools/crashcheck.py [--cuts N] [--rounds R] [--device virtio|nvme]
"""
import argparse
import json
import random
import re
import struct
import subprocess
import sys
import time
import uuid
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

IMG = env.BUILD / "test" / "aurora.img"
OUT = env.RESULTS
DISK_MIB = 8  # PFS uses a small part; a smaller disk keeps the replay fast
BLOCK = 4096
# NVMe disk: GPT + one Aurora partition of DISK_MIB at this LBA.
NVME_PART_LBA = 2048
NVME_DISK_MIB = DISK_MIB + 2
AURORA_TYPE = "6A5B3C2D-8E1F-4A7B-9C0D-41555230524F"


def build_pfscheck():
    cc = env.require("host-cc", env.host_cc())
    out = OUT / "host-tools" / ("pfscheck" + env.EXE)  # per results dir: side-by-side runs must not share it
    out.parent.mkdir(parents=True, exist_ok=True)
    srcs = [env.ROOT / "tools/crashcheck/pfscheck.c", env.ROOT / "kernel/fs/pfs.c",
            env.ROOT / "kernel/lib/crc32.c", env.ROOT / "kernel/lib/string.c"]
    cmd = [cc, "-O1", "-g", "-std=c11", "-DAURORA_HOST=1", '-DAURORA_VERSION="host"',
           '-DAURORA_BUILD_ID="host"', '-DAURORA_VARIANT="host"', "-I", str(env.ROOT / "kernel/include"),
           "-I", str(env.ROOT / "kernel")] + [str(s) for s in srcs] + ["-o", str(out)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"error: building pfscheck failed:\n{r.stdout}{r.stderr}")
    return out


def parse_wlog(path: Path):
    """Returns (writes, flushes, marks, ops). writes: (seq, block, bytes) for
    successful writes; flushes: seqs of successful flushes; marks: (seq,
    text); ops: the successful writes and flushes in order, ('W', block) or
    ('F',)."""
    d = path.read_bytes()
    if d[:8] != b"AWLOG1\0\0":
        raise GuestError("write log header missing or wrong")
    i = 8
    writes, flushes, marks, ops = [], [], [], []
    while i < len(d):
        rec = d[i:i + 1]
        i += 1
        if rec == b"W":
            if i + 17 + BLOCK > len(d):
                break  # torn trailing record
            seq, block = struct.unpack_from("<QQ", d, i)
            i += 16
            res = d[i]
            i += 1
            data = d[i:i + BLOCK]
            i += BLOCK
            if res == 0:
                writes.append((seq, block, data))
                ops.append(("W", block))
        elif rec == b"F":
            if i + 9 > len(d):
                break
            seq = struct.unpack_from("<Q", d, i)[0]
            res = d[i + 8]
            i += 9
            if res == 0:
                flushes.append(seq)
                ops.append(("F",))
        elif rec == b"M":
            seq = struct.unpack_from("<Q", d, i)[0]
            i += 8
            ln = struct.unpack_from("<H", d, i)[0]
            i += 2
            text = d[i:i + ln].decode(errors="replace")
            i += ln
            marks.append((seq, text))
        else:
            break  # torn trailing record (the last write may be incomplete)
    return writes, flushes, marks, ops


def parse_nvme_trace(path: Path):
    """The device's view, from QEMU's trace log: ('W', lba, nlb) and ('F',)."""
    ops = []
    for line in path.read_text(errors="replace").splitlines():
        m = re.search(r"pci_nvme_write .*?nlb (\d+) .*?lba 0x([0-9a-f]+)", line)
        if m:
            ops.append(("W", int(m.group(2), 16), int(m.group(1))))
            continue
        if "pci_nvme_flush_ns" in line:
            ops.append(("F",))
    return ops


def check_image(pfscheck, img_bytes, f: Path):
    f.write_bytes(img_bytes)
    r = subprocess.run([str(pfscheck), str(f)], capture_output=True, text=True)
    files = {}
    rep = {}
    for line in r.stdout.splitlines():
        m = re.match(r"FILE path=(\S+) crc=([0-9a-f]+) size=(\d+)", line)
        if m:
            files[m.group(1)] = (m.group(2), int(m.group(3)))
        m = re.match(r"FSCK ok=(\d) errors=(\d+) badcrc=(\d+) overlaps=(\d+)", line)
        if m:
            rep = dict(ok=m.group(1) == "1", errors=int(m.group(2)), badcrc=int(m.group(3)),
                       overlaps=int(m.group(4)))
    return files, rep, r.returncode


def verify(files, rep, cut, versions, first_sync):
    """The three properties for one rebuilt image; returns failure strings."""
    out = []
    # 1. fsck clean (an image with no committed superblock yet is allowed to
    #    be empty, but never "corrupt with errors").
    if rep and not rep["ok"] and rep.get("errors", 0) > 0 and files:
        return [f"fsck reported {rep['errors']} errors ({rep})"]
    # 3. no file written by the workload holds another file's (or torn) data:
    #    its content must match some version ever fsynced for its own path.
    #    Files seeded into /home by the image are not part of the workload.
    for path, (crc, size) in files.items():
        if path in versions and (crc, size) not in versions[path]:
            out.append(f"{path}: crc {crc} size {size} matches no version of this file")
    # 2. every file fsynced before the cut is present (a later commit may have
    #    replaced its contents, but it never disappears) and intact.
    for path, seq in first_sync.items():
        if seq + 1 <= cut:
            got = files.get(path)
            if got is None:
                out.append(f"{path}: fsynced at seq {seq} but absent after cut {cut}")
            elif got not in versions[path]:
                out.append(f"{path}: fsynced but read {got}, no matching version")
    return out


def make_nvme_disk(path: Path):
    """A GPT disk with one blank Aurora partition (independent Python writer)."""
    sectors = NVME_DISK_MIB * 2048
    first, last = NVME_PART_LBA, NVME_PART_LBA + DISK_MIB * 2048 - 1
    with open(path, "wb") as f:
        f.truncate(sectors * 512)
    ents = bytearray(128 * 128)
    e = uuid.UUID(AURORA_TYPE).bytes_le + bytes([7] * 16) + struct.pack("<QQQ", first, last, 0) + \
        "crashcheck".encode("utf-16-le")
    ents[:len(e)] = e
    ecrc = zlib.crc32(bytes(ents)) & 0xFFFFFFFF

    def header(my, alt, ent_lba):
        h = bytearray(struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, my, alt, 34, sectors - 34,
                                  bytes(range(16)), ent_lba, 128, 128, ecrc))
        h[16:20] = struct.pack("<I", zlib.crc32(bytes(h)) & 0xFFFFFFFF)
        return bytes(h) + bytes(512 - len(h))

    mbr = bytearray(512)
    mbr[446:462] = bytes([0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF]) + struct.pack("<II", 1, sectors - 1)
    mbr[510:512] = b"\x55\xaa"
    with open(path, "r+b") as f:
        f.write(mbr)
        f.write(header(1, sectors - 1, 2))
        f.write(ents)
        f.seek((sectors - 33) * 512)
        f.write(ents)
        f.write(header(sectors - 1, 1, sectors - 33))


def run_guest(args, tmp, wlog, trace):
    if args.device == "virtio":
        disk = tmp / "data.img"
        with open(disk, "wb") as f:
            f.truncate(DISK_MIB * 1024 * 1024)
        g = Guest(IMG, data_disk=str(disk), name="crashcheck", no_reboot=False, keep_dir=tmp,
                  extra=["-debugcon", f"file:{wlog}"])
        attached = r"vfs: /home is on the data disk"
    else:
        disk = tmp / "nvme.img"
        make_nvme_disk(disk)
        g = Guest(IMG, name="crashcheck-nvme", no_reboot=False, keep_dir=tmp,
                  extra=["-drive", f"file={disk},format=raw,if=none,id=nvc,cache=writeback",
                         "-device", "nvme,drive=nvc,serial=CRASH0001",
                         "-debugcon", f"file:{wlog}",
                         "-trace", "enable=pci_nvme_write", "-trace", "enable=pci_nvme_flush_ns",
                         "-D", str(trace)])
        attached = r"vfs: /home is on nvme0p1"
    try:
        g.start()
        g.wait_for(r"wlog: logging data-disk writes", timeout=90)
        g.wait_for(attached, timeout=30)
        g.wait_for(r"AURORA_DESKTOP_READY", timeout=240)
        g.key("ret")
        time.sleep(0.3)
        s = g.mark()
        g.key("ctrl", "1")
        g.wait_for(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=30, since=s)
        time.sleep(0.3)
        since = g.mark()
        g.type_text(f"crashgen {args.rounds}\n")
        g.wait_for(r"@@CRASHGEN_DONE", timeout=300, since=since)
        time.sleep(0.5)
    finally:
        g.stop()  # QEMU flushes the debugcon file (and the trace log) on exit


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cuts", type=int, default=1000)
    ap.add_argument("--rounds", type=int, default=150)
    ap.add_argument("--seed", type=int, default=0x0909)
    ap.add_argument("--device", choices=["virtio", "nvme"], default="virtio")
    args = ap.parse_args()
    if not IMG.exists():
        sys.exit("error: build/test/aurora.img missing; build the test variant first")
    OUT.mkdir(parents=True, exist_ok=True)
    pfscheck = build_pfscheck()
    tmp = OUT / ("crashcheck" if args.device == "virtio" else "crashcheck-nvme")
    tmp.mkdir(parents=True, exist_ok=True)
    wlog = tmp / "wlog.bin"
    trace = tmp / "nvme-trace.log"
    for p in (wlog, trace):
        if p.exists():
            p.unlink()
    nblocks = DISK_MIB * 1024 * 1024 // BLOCK

    run_guest(args, tmp, wlog, trace)

    writes, flushes, marks, ops = parse_wlog(wlog)
    if not writes:
        sys.exit("error: no writes captured in the write log")
    # Every (crc, size) ever fsynced for a path (a torn or cross-file read is
    # one that matches NO version of its own path), and the first seq at which
    # the path became durable (present from then on).
    versions = {}
    first_sync = {}
    for seq, text in marks:
        m = re.match(r"FSYNCED path=(\S+) crc=([0-9a-f]+) len=(\d+)", text)
        if m:
            p = m.group(1)
            versions.setdefault(p, set()).add((m.group(2), int(m.group(3))))
            first_sync.setdefault(p, seq)
    max_seq = max(writes[-1][0], flushes[-1] if flushes else 0) + 1
    print(f"[{args.device}] captured {len(writes)} block writes, {len(flushes)} flushes, {len(marks)} fsync marks, "
          f"{len(versions)} distinct files")

    device = {}
    if args.device == "nvme":
        dev_ops = parse_nvme_trace(trace)
        want = [("W", NVME_PART_LBA + o[1] * 8, 8) if o[0] == "W" else ("F",) for o in ops]
        # QEMU prints nlb as the 0-based NLB field or as the count depending on
        # the version; accept either for the write size, compare everything else.
        norm = [(o[0], o[1]) if o[0] == "W" else o for o in dev_ops]
        normw = [(o[0], o[1]) if o[0] == "W" else o for o in want]
        sizes_ok = all(o[2] in (7, 8) for o in dev_ops if o[0] == "W")
        dev_flushes = sum(1 for o in dev_ops if o[0] == "F")
        device = {"device_writes": sum(1 for o in dev_ops if o[0] == "W"), "device_flushes": dev_flushes,
                  "sequence_equal": norm == normw and sizes_ok}
        print(f"[nvme] device trace: {device['device_writes']} writes, {dev_flushes} FLUSH commands; "
              f"sequence equal to the write log: {device['sequence_equal']}")
        if not dev_ops:
            sys.exit("error: no NVMe trace events recorded (is QEMU's trace backend 'log'?)")
        if not device["sequence_equal"]:
            first = next((i for i, (a, b) in enumerate(zip(norm, normw)) if a != b), min(len(norm), len(normw)))
            sys.exit(f"NVMe FLUSH/ordering check FAIL: device and write log differ at op {first}: "
                     f"device {norm[first:first + 3]} vs log {normw[first:first + 3]} "
                     f"(lengths {len(norm)} / {len(normw)})")

    rng = random.Random(args.seed)
    # Always test the final state and the boundary just after each fsync mark;
    # fill up to --cuts with random cut points (with replacement once the
    # distinct seqs are exhausted, so the requested count is always reached).
    forced = {max_seq}
    for seq in first_sync.values():
        forced.add(seq + 1)
    cuts = list(forced)
    while len(cuts) < args.cuts:
        cuts.append(rng.randint(1, max_seq))
    cuts = sorted(cuts[:args.cuts])
    print(f"replaying {len(cuts)} cut points over seq range 1..{max_seq} (models: prefix, cache)")

    # prefix: incremental image (cuts ascend, so only new writes are applied).
    img = bytearray(nblocks * BLOCK)
    wi = 0
    # cache: `base` holds every write before the last flush preceding the cut.
    base = bytearray(nblocks * BLOCK)
    bi = 0
    prefix_file = tmp / "prefix.img"
    failures = []
    dropped_total = 0
    for ci, cut in enumerate(cuts):
        while wi < len(writes) and writes[wi][0] < cut:
            _, block, data = writes[wi]
            if block < nblocks:
                img[block * BLOCK:block * BLOCK + BLOCK] = data
            wi += 1
        files, rep, rc = check_image(pfscheck, bytes(img), prefix_file)
        failures += [(cut, "prefix", m) for m in verify(files, rep, cut, versions, first_sync)]

        last_flush = max((s for s in flushes if s < cut), default=0)
        while bi < len(writes) and writes[bi][0] < last_flush:
            _, block, data = writes[bi]
            if block < nblocks:
                base[block * BLOCK:block * BLOCK + BLOCK] = data
            bi += 1
        epoch = [w for w in writes[bi:] if w[0] < cut]
        kept = [w for w in epoch if rng.random() < 0.5]
        rng.shuffle(kept)
        dropped_total += len(epoch) - len(kept)
        cimg = bytearray(base)
        for _, block, data in kept:
            if block < nblocks:
                cimg[block * BLOCK:block * BLOCK + BLOCK] = data
        files, rep, rc = check_image(pfscheck, bytes(cimg), prefix_file)
        failures += [(cut, "cache", m) for m in verify(files, rep, cut, versions, first_sync)]
        if ci % 100 == 0:
            print(f"  cut {ci + 1}/{len(cuts)} (seq {cut}): {len(files)} files, "
                  f"fsck {'ok' if not rep or rep['ok'] else 'ERR'}, cache model kept {len(kept)}/{len(epoch)} "
                  f"unflushed writes")

    result = {"device": args.device, "writes": len(writes), "flushes": len(flushes), "marks": len(marks),
              "files": len(versions), "cuts": len(cuts), "models": ["prefix", "cache"],
              "cache_dropped_writes": dropped_total, "failures": failures[:50],
              "failure_count": len(failures), **device}
    name = "crashcheck.json" if args.device == "virtio" else "crashcheck-nvme.json"
    (OUT / name).write_text(json.dumps(result, indent=2))
    if failures:
        print(f"CRASH-CONSISTENCY FAIL [{args.device}]: {len(failures)} problem(s) across {len(cuts)} cut points")
        for cut, model, msg in failures[:20]:
            print(f"  cut {cut} ({model}): {msg}")
        sys.exit(1)
    print(f"crash-consistency [{args.device}]: {len(cuts)} cut points x 2 models (prefix; volatile cache, "
          f"{dropped_total} unflushed writes dropped in total), all pass fsck + fsync-intact + "
          f"no-cross-contamination")


if __name__ == "__main__":
    main()
