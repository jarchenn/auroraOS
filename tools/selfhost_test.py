#!/usr/bin/env python3
"""1.1 self-hosting acceptance: Aurora builds its own kernel and system image,
and the result is byte-identical to the host build.

    python tools/selfhost_test.py --host     the Python-free build (tools/selfhost/build.mk)
                                             on this host, compared with tools/build.py
    python tools/selfhost_test.py            the same build inside Aurora (QEMU), compared
    python tools/selfhost_test.py --jobs 4 --smp 4 --memory 4G

Reference: `tools/build.py build --variant release` in this checkout, with
SOURCE_DATE_EPOCH and AURORA_BUILD_ID fixed (the 1.0d reproducible build).

Guest mode: the source tree (`git ls-files`, including uncommitted
changes), the hash-verified third-party sources and the Aurora toolchain
(tools/toolchain.py: clang, ld.lld, llvm-ar built for Aurora, plus a
sysroot for native tools) go into one tar archive on a raw NVMe disk. A
release image with an `autorun` boot script (tools/selfhost/selfhost.sh)
unpacks it into /work, runs GNU make on Aurora and writes the outputs as a
tar archive to a second NVMe disk, which this script reads back and
compares file by file (SHA-256).

Results: build/test-results/selfhost.json (and selfhost-host.json).
"""
import argparse
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import fetch_deps  # noqa: E402

ROOT = env.ROOT
OUT = env.RESULTS
WORK = env.BUILD / "selfhost"
EPOCH = "1762560000"   # 2025-11-08 00:00 UTC (any fixed value works)
BUILD_ID = "selfhost"

# The outputs compared: every file that goes into the image, and the image.
COMPARE = ["release/kernel.elf", "release/initramfs.img", "release/aurora.img"]

# third_party directories the build reads (tools/selfhost/build.mk).
THIRD_PARTY = [fetch_deps.source_dir(n).name for n in ("newlib", "lua", "bearssl", "dejavu", "zlib", "make")] + \
    [fetch_deps.file_dir(n).name for n in ("stb_truetype", "cacert")] + [fetch_deps.LIMINE_DIR.name]
NEWLIB_PARTS = ["newlib/libc", "newlib/libm", "COPYING.NEWLIB"]


def sha256(p: Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def tree_files():
    """Files of the working tree as git sees them (tracked + untracked, not ignored)."""
    out = subprocess.run(["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"], cwd=ROOT,
                         check=True, capture_output=True).stdout.split(b"\0")
    return sorted(n.decode() for n in out if n and (ROOT / n.decode()).is_file())


def third_party_files():
    files = []
    tp = ROOT / "third_party"
    for d in THIRD_PARTY:
        base = tp / d
        if not (base / ".verified").exists():
            sys.exit(f"error: {base} is missing or unverified; run `make deps`")
        parts = NEWLIB_PARTS if d.startswith("newlib-") else [""]
        for part in parts:
            p = base / part if part else base
            if p.is_file():
                files.append(p)
            else:
                files += sorted(x for x in p.rglob("*") if x.is_file())
    return files


def reference_build():
    """tools/build.py in this checkout (the 1.0d reproducible build)."""
    e = dict(os.environ, SOURCE_DATE_EPOCH=EPOCH, AURORA_BUILD_ID=BUILD_ID)
    t = time.time()
    r = subprocess.run([sys.executable, str(ROOT / "tools/build.py"), "build", "--variant", "release"],
                       cwd=ROOT, env=e, capture_output=True, text=True)
    if r.returncode:
        print(r.stdout[-3000:] + r.stderr[-3000:])
        sys.exit("error: reference build failed")
    return time.time() - t


def compare(ref_dir: Path, got: dict):
    """got: {relative path: sha256}. Returns (ok, rows)."""
    rows, ok = [], True
    for rel in COMPARE + sorted(k for k in got if k not in COMPARE):
        ref = ref_dir / rel
        if not ref.exists():
            continue
        a = sha256(ref)
        b = got.get(rel)
        same = a == b
        ok &= same
        rows.append({"file": rel, "host": a, "aurora": b, "identical": same})
    return ok, rows


# ---- host mode: build.mk on this machine ------------------------------------------------

def host_mode(args):
    t_ref = reference_build()
    tree = WORK / "host-tree"
    if tree.exists():
        shutil.rmtree(tree)
    tree.mkdir(parents=True)
    for rel in tree_files():
        dst = tree / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / rel, dst)
    for f in third_party_files():
        dst = tree / f.relative_to(ROOT)
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(f, dst)
    make = shutil.which("make") or sys.exit("error: GNU make not found")
    llvm = env.HOST_LLVM_BIN
    hostcc = env.require("host-cc", env.host_cc())
    root = tree.as_posix()
    common = [make, "-f", "tools/selfhost/build.mk", f"ROOT={root}", f"CLANG={(llvm / ('clang' + env.EXE)).as_posix()}",
              f"LLD={(llvm / ('ld.lld' + env.EXE)).as_posix()}", f"LLVM_AR={(llvm / ('llvm-ar' + env.EXE)).as_posix()}",
              f"HOSTCC={Path(hostcc).as_posix()}", f"EXE={env.EXE}", f"BUILD_ID={BUILD_ID}"]
    e = dict(os.environ, SOURCE_DATE_EPOCH=EPOCH)
    t = time.time()
    log = WORK / "host-make.log"
    (tree / "build" / "host-tools").mkdir(parents=True, exist_ok=True)  # build.mk cannot make it before abt exists
    with open(log, "w") as lf:
        for step in (["tools"], [f"-j{args.jobs}"]):
            r = subprocess.run(common + step, cwd=tree, env=e, stdout=lf, stderr=subprocess.STDOUT)
            if r.returncode:
                sys.exit(f"error: build.mk failed; see {log}")
    t_make = time.time() - t
    got = {}
    for rel in COMPARE:
        p = tree / "build" / rel
        if p.exists():
            got[rel] = sha256(p)
    for p in sorted((tree / "build/release/user").rglob("*")):
        if p.is_file() and p.parent.name in ("user", "gui") and "." not in p.name:
            got[p.relative_to(tree / "build").as_posix()] = sha256(p)
    ok, rows = compare(env.BUILD, got)
    res = {"mode": "host", "ok": ok, "reference_seconds": round(t_ref, 1), "make_seconds": round(t_make, 1),
           "files": rows}
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "selfhost-host.json").write_text(json.dumps(res, indent=2))
    bad = [r["file"] for r in rows if not r["identical"]]
    print(f"selfhost --host: {len(rows) - len(bad)}/{len(rows)} identical "
          f"(build.py {t_ref:.0f} s, build.mk {t_make:.0f} s)")
    for b in bad:
        print(f"  DIFFERENT {b}")
    return 0 if ok and rows else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", action="store_true", help="run build.mk on this host instead of in Aurora")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--memory", default="4G")
    ap.add_argument("--timeout", type=float, default=6 * 3600, help="guest build timeout in seconds")
    ap.add_argument("--target", default="all", help="build.mk goal in the guest (all, kernel, sysroot, user)")
    args = ap.parse_args()
    if args.host:
        sys.exit(host_mode(args))
    import selfhost_guest  # noqa: E402  (the QEMU part)
    sys.exit(selfhost_guest.guest_mode(args, sys.modules[__name__]))


if __name__ == "__main__":
    main()
