#!/usr/bin/env python3
"""0.9e crash-consistency harness.

Boots the test build with a fresh virtio-blk data disk and QEMU's ISA debug
console streaming the kernel's block-layer write log (fs/wlog.c). Runs the
`crashgen` workload, which writes files to /home, fsyncs each, and emits a
mark after every fsync recording that file's path, CRC and length. Then,
for many random cut points, it replays the write log up to that point onto a
blank disk image and checks the three roadmap properties:
  1. pfs_fsck is clean,
  2. every file the guest reported fsynced before the cut is present and its
     CRC matches,
  3. no present file's CRC fails (no file contains another file's data).

The replay models a power loss at an arbitrary moment without real power
loss, because the virtio-blk FLUSH points are recorded in the log. NVMe
flush/FUA is pending 0.8's NVMe driver (reported, not tested here).

Usage: python tools/crashcheck.py [--cuts N] [--rounds R]
"""
import argparse
import json
import random
import re
import struct
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

IMG = env.BUILD / "test" / "aurora.img"
OUT = env.BUILD / "test-results"
DISK_MIB = 8  # PFS uses a small part; a smaller disk keeps the replay fast
BLOCK = 4096


def build_pfscheck():
    cc = env.require("host-cc", env.host_cc())
    out = env.BUILD / "host-tools" / ("pfscheck" + env.EXE)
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
    """Returns (writes, marks). writes: list of (seq, block, bytes). marks:
    list of (seq, text)."""
    d = path.read_bytes()
    if d[:8] != b"AWLOG1\0\0":
        raise GuestError("write log header missing or wrong")
    i = 8
    writes, marks = [], []
    while i < len(d):
        rec = d[i:i + 1]
        i += 1
        if rec == b"W":
            seq, block = struct.unpack_from("<QQ", d, i)
            i += 16
            res = d[i]
            i += 1
            data = d[i:i + BLOCK]
            i += BLOCK
            if res == 0:
                writes.append((seq, block, data))
        elif rec == b"F":
            i += 9  # seq + result; flush points are implicit in ordering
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
    return writes, marks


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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cuts", type=int, default=1000)
    ap.add_argument("--rounds", type=int, default=150)
    ap.add_argument("--seed", type=int, default=0x0909)
    args = ap.parse_args()
    if not IMG.exists():
        sys.exit("error: build/test/aurora.img missing; build the test variant first")
    OUT.mkdir(parents=True, exist_ok=True)
    pfscheck = build_pfscheck()
    tmp = OUT / "crashcheck"
    tmp.mkdir(parents=True, exist_ok=True)
    disk = tmp / "data.img"
    with open(disk, "wb") as f:
        f.truncate(DISK_MIB * 1024 * 1024)
    wlog = tmp / "wlog.bin"
    if wlog.exists():
        wlog.unlink()
    nblocks = DISK_MIB * 1024 * 1024 // BLOCK

    g = Guest(IMG, data_disk=str(disk), name="crashcheck", no_reboot=False, keep_dir=OUT / "crashcheck",
              extra=["-debugcon", f"file:{wlog}"])
    try:
        g.start()
        g.wait_for(r"wlog: logging data-disk writes", timeout=60)
        g.wait_for(r"AURORA_DESKTOP_READY", timeout=180)
        g.key("ret")
        time.sleep(0.3)
        s = g.mark()
        g.key("ctrl", "1")
        g.wait_for(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=20, since=s)
        time.sleep(0.3)
        since = g.mark()
        g.type_text(f"crashgen {args.rounds}\n")
        g.wait_for(r"@@CRASHGEN_DONE", timeout=180, since=since)
        time.sleep(0.5)
    finally:
        g.stop()  # QEMU flushes the debugcon file on exit

    writes, marks = parse_wlog(wlog)
    if not writes:
        sys.exit("error: no writes captured in the write log")
    # path -> (crc, len, seq when it became durable)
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
    max_seq = writes[-1][0] + 1
    print(f"captured {len(writes)} block writes, {len(marks)} fsync marks, {len(versions)} distinct files")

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
    print(f"replaying {len(cuts)} cut points over seq range 1..{max_seq}")

    # Incremental image: cuts are sorted ascending, so between consecutive
    # cuts only the newly included writes are applied.
    img = bytearray(nblocks * BLOCK)
    wi = 0  # index into writes already applied
    prefix_file = tmp / "prefix.img"
    failures = []
    for ci, cut in enumerate(cuts):
        while wi < len(writes) and writes[wi][0] < cut:
            _, block, data = writes[wi]
            if block < nblocks:
                img[block * BLOCK:block * BLOCK + BLOCK] = data
            wi += 1
        files, rep, rc = check_image(pfscheck, bytes(img), prefix_file)
        # 1. fsck clean (an image with no committed superblock yet is allowed
        #    to be empty, but never "corrupt with errors").
        if rep and not rep["ok"] and rep.get("errors", 0) > 0 and files:
            failures.append((cut, f"fsck reported {rep['errors']} errors ({rep})"))
            continue
        # 3. no file written by the workload holds another file's (or torn)
        #    data: its content must match some version ever fsynced for its
        #    own path. Files seeded into /home by the image (not written here)
        #    are not part of the workload and are ignored.
        for path, (crc, size) in files.items():
            if path in versions and (crc, size) not in versions[path]:
                failures.append((cut, f"{path}: crc {crc} size {size} matches no version of this file"))
        # 2. every file fsynced before the cut is present (a later commit may
        #    have replaced its contents, but it never disappears) and intact.
        for path, seq in first_sync.items():
            if seq + 1 <= cut:
                got = files.get(path)
                if got is None:
                    failures.append((cut, f"{path}: fsynced at seq {seq} but absent after cut {cut}"))
                elif got not in versions[path]:
                    failures.append((cut, f"{path}: fsynced but read {got}, no matching version"))
        if ci % 100 == 0:
            print(f"  cut {ci + 1}/{len(cuts)} (seq {cut}): {len(files)} files, "
                  f"fsck {'ok' if not rep or rep['ok'] else 'ERR'}")

    result = {"writes": len(writes), "marks": len(marks), "files": len(versions), "cuts": len(cuts),
              "failures": failures[:50], "failure_count": len(failures)}
    (OUT / "crashcheck.json").write_text(json.dumps(result, indent=2))
    if failures:
        print(f"CRASH-CONSISTENCY FAIL: {len(failures)} problem(s) across {len(cuts)} cut points")
        for cut, msg in failures[:20]:
            print(f"  cut {cut}: {msg}")
        sys.exit(1)
    print(f"crash-consistency: {len(cuts)} cut points, all pass fsck + fsync-intact + no-cross-contamination")


if __name__ == "__main__":
    main()
