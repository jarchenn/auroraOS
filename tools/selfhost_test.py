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

# The parts of third_party/ the build reads (tools/selfhost/build.mk);
# globs are relative to each directory.
THIRD_PARTY = {
    fetch_deps.source_dir("newlib").name: ["newlib/libc/**/*", "newlib/libm/**/*", "COPYING.NEWLIB"],
    fetch_deps.source_dir("lua").name: ["src/**/*"],
    fetch_deps.source_dir("bearssl").name: ["inc/**/*", "src/**/*", "LICENSE.txt"],
    fetch_deps.source_dir("dejavu").name: ["ttf/DejaVuSans.ttf", "ttf/DejaVuSans-Bold.ttf", "ttf/DejaVuSansMono.ttf",
                                           "LICENSE"],
    fetch_deps.source_dir("zlib").name: ["*.c", "*.h", "LICENSE"],
    fetch_deps.source_dir("make").name: ["src/**/*", "lib/**/*", "COPYING"],
    fetch_deps.LIMINE_DIR.name: ["BOOTX64.EFI", "limine-bios.sys", "LICENSE", "limine.c", "*.h"],
    fetch_deps.file_dir("stb_truetype").name: ["stb_truetype.h"],
    fetch_deps.file_dir("cacert").name: ["cacert.pem"],
    fetch_deps.source_dir("uacpi").name: ["include/**/*", "source/**/*", "LICENSE"],  # 1.4
    fetch_deps.source_dir("dropbear").name: ["src/**/*", "libtomcrypt/**/*", "libtommath/**/*", "LICENSE"],  # 1.5
    fetch_deps.source_dir("harfbuzz").name: ["src/**/*", "COPYING"],  # 1.6
    fetch_deps.file_dir("stb_image").name: ["stb_image.h"],
    fetch_deps.file_dir("noto_cjk_license").name: ["LICENSE"],
    fetch_deps.file_dir("ucd_bidi_class").name: ["DerivedBidiClass.txt"],
    fetch_deps.file_dir("ucd_bidi_brackets").name: ["BidiBrackets.txt"],
    fetch_deps.file_dir("ucd_bidi_mirroring").name: ["BidiMirroring.txt"],
}
# 2.1a: the pinned linux-firmware files (no .verified stamp: each is checked
# against its SHA-256 in fetch_deps.FIRMWARE).
FIRMWARE = list(fetch_deps.FIRMWARE)

# Initramfs files that pure-Python generators make on the host, shipped to
# the guest as inputs (build.mk PREGEN_FILES, same list): the DejaVu fonts
# without hints and the CJK subset (tools/cjkfont.py: HarfBuzz's subsetter,
# a host C++ tool, and Python's euc_jp codec) and the sample media
# (tools/mediagen.py: PNG/JPEG encoders on Python's zlib and math). See
# docs/self-hosting.md.
PREGEN = ["system/fonts/DejaVuSans.ttf", "system/fonts/DejaVuSans-Bold.ttf", "system/fonts/DejaVuSansMono.ttf",
          "system/fonts/NotoSansCJKjp-Aurora.otf", "system/share/sounds/mix.wav",
          "system/share/images/aurora-test.png", "system/share/images/aurora-alpha.png",
          "system/share/images/aurora-palette.png", "system/share/images/aurora-test.jpg",
          "system/share/images/aurora-photo.jpg", "system/share/samples/languages.txt",
          # 2.4: the Music app's tunes (tools/sounds.py music_files, Python floats)
          "system/share/music/Morning-Bells.wav", "system/share/music/Quiet-Steps.wav",
          "system/share/music/Small-Waltz.wav"]
NAME_OK = re.compile(r"^[A-Za-z0-9._+-]{1,63}$")  # Aurora path components (fs/path.c)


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
    files = set()
    tp = ROOT / "third_party"
    for d, globs in THIRD_PARTY.items():
        base = tp / d
        if not (base / ".verified").exists():
            sys.exit(f"error: {base} is missing or unverified; run `make deps`")
        for g in globs:
            for p in base.glob(g):
                if p.is_file():
                    files.add(p)
    for name in FIRMWARE:
        f = fetch_deps.firmware_path(name)
        if not f:
            sys.exit(f"error: firmware {name} is missing or does not match its pin; run `make deps`")
        files.add(f)
    out = sorted(files)
    for f in out:
        for part in f.relative_to(ROOT).parts:
            if not NAME_OK.match(part):
                sys.exit(f"error: {f}: '{part}' is not a valid Aurora file name")
    return out


def pregenerated() -> dict:
    """{PREGEN path: bytes}, from the same Python generators build.py runs."""
    import cjkfont
    import mediagen
    dejavu = fetch_deps.source_dir("dejavu") / "ttf"
    out = {f"system/fonts/{n}": cjkfont.unhinted(dejavu / n).read_bytes()
           for n in ("DejaVuSans.ttf", "DejaVuSans-Bold.ttf", "DejaVuSansMono.ttf")}
    out["system/fonts/" + cjkfont.OUT_NAME] = cjkfont.build().read_bytes()
    out.update(mediagen.samples())
    import sounds
    out.update(sounds.music_files())  # 2.4
    if sorted(out) != sorted(PREGEN):
        sys.exit(f"error: PREGEN is out of date: {sorted(out)}")
    return out


def libcxx_files():
    """The libc++ headers the host build compiles HarfBuzz with ({relative path: file})."""
    inc = env.libcxx_include() or sys.exit("error: libc++ headers not found (AURORA_LIBCXX)")
    base = Path(inc)
    return {p.relative_to(base).as_posix(): p for p in sorted(base.rglob("*")) if p.is_file()}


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
    for rel, data in pregenerated().items():
        dst = tree / "pregen" / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)
    make = shutil.which("make") or sys.exit("error: GNU make not found")
    llvm = env.HOST_LLVM_BIN
    hostcc = env.require("host-cc", env.host_cc())
    root = tree.as_posix()
    common = [make, "-f", "tools/selfhost/build.mk", f"ROOT={root}", f"CLANG={(llvm / ('clang' + env.EXE)).as_posix()}",
              f"LLD={(llvm / ('ld.lld' + env.EXE)).as_posix()}", f"LLVM_AR={(llvm / ('llvm-ar' + env.EXE)).as_posix()}",
              f"HOSTCC={Path(hostcc).as_posix()}", f"EXE={env.EXE}", f"BUILD_ID={BUILD_ID}",
              f"LIBCXX={Path(env.libcxx_include()).as_posix()}"]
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
    ap.add_argument("--compiler", action="store_true",
                    help="the compiler rebuild: llvm-tblgen and a sample of clang's objects built on Aurora")
    ap.add_argument("--sample", type=int, default=120, help="clang objects in the --compiler sample; 0: all of bin/clang (objects, libraries, link)")
    ap.add_argument("--resume", metavar="DISK",
                    help="--compiler: continue an earlier run; DISK is a copy of its exported disk image, whose "
                         "objects, libraries and programs (all built on Aurora) go back into the build tree with "
                         "their times, so make only redoes what that run did not finish")
    args = ap.parse_args()
    if args.host:
        sys.exit(host_mode(args))
    import selfhost_guest  # noqa: E402  (the QEMU part)
    if args.compiler:
        sys.exit(selfhost_guest.compiler_mode(args, sys.modules[__name__]))
    sys.exit(selfhost_guest.guest_mode(args, sys.modules[__name__]))


if __name__ == "__main__":
    main()
