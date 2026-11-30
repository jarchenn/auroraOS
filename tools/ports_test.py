#!/usr/bin/env python3
"""1.2 ports on Aurora (`make ports-guest`).

1. Runs every port's TEST_CMD on Aurora against the host-built ports
   (tools/ports.py build; dynamically linked against the image's own
   /system/lib/libc.so, libraries found through LD_LIBRARY_PATH) and checks
   that the output contains TEST_EXPECT.
2. Builds a subset of the ports on Aurora itself with the 1.1 toolchain
   (clang, ld.lld), GNU make, ports/ports.mk and /system/bin/port, from the
   pinned distfiles (SHA-256 verified on Aurora), and compares each result
   with the host build (SHA-256). The time of every port's build is taken
   from the serial log.

Inputs travel on a raw NVMe disk as one tar archive (as in
tools/selfhost_test.py): ports/, user/ports/make, the distfiles, the
sysroot the ports build against (headers, crt0.o, libc.so), the host stage
(build/ports/stage) and the toolchain package (AURORA_TOOLCHAIN_PACKAGE, by
default build/toolchain/package-relinked, else build/toolchain/package).

    python tools/ports_test.py [--build PORT,PORT,...] [--no-build]
Results: build/test-results/ports-guest[-smpN].json.
"""
import argparse
import json
import os
import re
import sys
import tarfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
import ports  # noqa: E402
import userland  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

ROOT = env.ROOT
OUT = env.RESULTS
SMP = int(os.environ.get("AURORA_TEST_SMP", "4"))
SUFFIX = f"-smp{SMP}" if SMP != 1 else ""
DEFAULT_BUILD = "zlib,bzip2,lua,xxhash,cjson,inih,jsmn,tinyexpr,minilzo,md4c"


def package():
    p = os.environ.get("AURORA_TOOLCHAIN_PACKAGE")
    if p:
        return Path(p)
    relinked = env.BUILD / "toolchain" / "package-relinked"
    return relinked if (relinked / "bin" / "clang").exists() else env.BUILD / "toolchain" / "package"


def make_input(path: Path, build_ports, pkg: Path):
    with tarfile.open(path, "w", format=tarfile.GNU_FORMAT) as tf:
        def add(src: Path, arc: str, mode=0o644):
            ti = tarfile.TarInfo(arc)
            ti.size = src.stat().st_size
            ti.mode = mode
            ti.mtime = 1762560000
            with open(src, "rb") as f:
                tf.addfile(ti, f)

        def tree(base: Path, arc: str, mode=0o644):
            for f in sorted(base.rglob("*")):
                if f.is_file():
                    add(f, arc + "/" + f.relative_to(base).as_posix(), mode)
        tree(ROOT / "ports", "src/ports")
        tree(ROOT / "user/ports/make", "src/user/ports/make")
        for name in build_ports:
            add(ports.DISTDIR / ports.portfile(name)["DISTFILE"], "distfiles/" + ports.portfile(name)["DISTFILE"])
        tree(userland.SYSROOT / "include", "sysroot/include")
        for n in ("crt0.o", "libc.so"):
            add(userland.SYSROOT / "lib" / n, "sysroot/lib/" + n)
        tree(ports.WORK / "stage", "ports", 0o755)
        fonts = ports.WORK / "work" / "figlet" / "figlet-2.2.5" / "fonts"
        for f in sorted(fonts.glob("*.fl[fc]")):
            add(f, "ports/share/figlet/" + f.name)
        for f in sorted(pkg.rglob("*")):
            if f.is_file():
                rel = f.relative_to(pkg).as_posix()
                add(f, "toolchain/" + rel, 0o755 if rel.startswith("bin/") else 0o644)
    size = path.stat().st_size
    with open(path, "r+b") as f:
        f.truncate(((size + (64 << 20)) >> 20) << 20)
    return size


def script(names, build_ports, jobs):
    lines = ["echo @@PT begin", "tar -x -f /dev/disk/nvme0 -C /work", "echo @@PT unpacked",
             "export PATH=/work/ports/bin:$PATH", "export LD_LIBRARY_PATH=/work/ports/lib", "cd /work"]
    for n in names:
        lines += [f"echo @@PT test {n}", ports.portfile(n).get("TEST_CMD", "true") + " 2>&1", "cd /work",
                  f"echo @@PT end {n}"]
    lines += ["cd /work/src"]
    for n in build_ports:
        lines += [f"echo @@PT build {n}",
                  f"make -f ports/ports.mk PORT={n} PORTSDIR=ports DISTDIR=/work/distfiles WORK=/work/pw "
                  f"STAGE=/work/astage SYSROOT=/work/sysroot CLANG=/work/toolchain/bin/clang "
                  f"LLD=/work/toolchain/bin/ld.lld PORTTOOL=/system/bin/port SHELL=/system/bin/sh -j{jobs}",
                  f"echo @@PT built {n} status=$?"]
    lines += ["echo @@PT hashes", "port sha256 /work/astage/bin/* /work/astage/lib/*", "echo @@PT done"]
    return "\n".join(lines) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", default=DEFAULT_BUILD)
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--memory", default="2G")
    a = ap.parse_args()
    names = ports.all_ports()
    build_ports = [] if a.no_build else [p for p in a.build.split(",") if p]
    if not (ports.WORK / "stage" / "bin").exists():
        sys.exit("error: no host-built ports; run `python tools/ports.py build` first")
    work = OUT / f"ports-guest{SUFFIX}"
    work.mkdir(parents=True, exist_ok=True)
    pkg = package()
    disk = work / "disk.img"
    in_size = make_input(disk, build_ports, pkg)
    img = hwimage.build(work / "boot.img", variant="test", autorun_script=script(names, build_ports, SMP))
    g = Guest(img, memory=a.memory, smp=SMP, name=f"ports-guest{SUFFIX}", keep_dir=work,
              extra=["-drive", f"file={disk},format=raw,if=none,id=nvp", "-device", "nvme,drive=nvp,serial=AURORAPORTS"])
    results, times = [], {}

    def record(name, ok, detail):
        results.append({"test": name, "result": "pass" if ok else "fail", "detail": detail})
        print(f"{'PASS' if ok else 'FAIL'}  {name}: {detail}", flush=True)

    t0 = time.time()
    log = None
    try:
        with g:
            g.wait_for(r"@@PT unpacked", timeout=1800)
            for n in build_ports:  # host-side timestamps of each Aurora build
                g.wait_for(rf"@@PT build {n}\b", timeout=7200, since=0)
                t = time.time()
                g.wait_for(rf"@@PT built {n} status=\d+", timeout=7200, since=0)
                times[n] = round(time.time() - t, 1)
                print(f"  built {n} on Aurora in {times[n]} s", flush=True)
            g.wait_for(r"@@PT done", timeout=1800, since=0)
            log = g.serial().replace("\r\n", "\n")
    except GuestError as e:
        record("guest", False, str(e)[:1500])
    if log is not None:
        (work / "serial.txt").write_text(log, encoding="utf-8", errors="replace")
        keep = "\n".join(l for l in log.split("\n") if not re.match(r"(@@(?!PT)|proc: |display: |AURORA_|\[)", l))
        for n in names:
            m = re.search(rf"@@PT test {re.escape(n)}\n(.*?)@@PT end {re.escape(n)}\n", keep, re.S)
            out = m.group(1) if m else ""
            want = ports.portfile(n).get("TEST_EXPECT", "")
            record(f"run-{n}", bool(m) and want in out, f"expect {want!r}; got {out.strip()[-300:]!r}")
        host = {}
        for f in (ports.WORK / "stage").rglob("*"):
            if f.is_file():
                host[f.relative_to(ports.WORK / "stage").as_posix()] = ports.sha256(f)
        got = dict((p.split("/work/astage/")[1], h) for h, p in re.findall(r"^([0-9a-f]{64})  (\S+)$", keep, re.M))
        for n in build_ports:
            st = re.search(rf"@@PT built {n} status=(\d+)", keep)
            pf = ports.portfile(n)
            outs = [f"bin/{p}".replace("/./", "/") for p in pf.get("PROGRAMS", "").split()] + \
                   [f"lib/lib{l}.so" for l in pf.get("SHLIBS", "").split()]
            same = {o: got.get(o) == host.get(o) for o in outs}
            verified = re.search(rf"distfiles/{re.escape(pf['DISTFILE'])}: SHA-256 verified", keep) is not None
            record(f"build-{n}", bool(st) and st.group(1) == "0" and verified and all(got.get(o) for o in outs),
                   f"status {st.group(1) if st else '?'}; checksum verified on Aurora: {verified}; {times.get(n)} s; "
                   f"identical to host build: {same}")
    res = {"smp": SMP, "input_bytes": in_size, "toolchain": str(pkg), "seconds": round(time.time() - t0, 1),
           "build_seconds": times, "tests": results}
    (OUT / f"ports-guest{SUFFIX}.json").write_text(json.dumps(res, indent=2))
    failed = sum(r["result"] != "pass" for r in results)
    print(f"ports-guest{SUFFIX}: {len(results) - failed}/{len(results)} passed ({time.time() - t0:.0f} s)")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
