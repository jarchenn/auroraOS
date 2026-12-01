#!/usr/bin/env python3
"""The Aurora ports tree on the build host (1.2, docs/ports.md).

    python tools/ports.py list                 every port: version, distfile, SHA-256
    python tools/ports.py fetch [PORT...]      download pinned distfiles into
                                               third_party/distfiles, SHA-256 verified
    python tools/ports.py build [--clean] [PORT...]
                                               build ports with ports/ports.mk (GNU make,
                                               the pinned clang, ld.lld, the port helper)
    python tools/ports.py test                 the acceptance run: every port from a clean
                                               work tree with checksums verified, plus a
                                               corrupted distfile that must be refused

Distfiles are never committed (third_party/ is ignored). The same
ports/ports.mk and the same `port` helper (user/bin/port.c, here compiled
with the host C compiler) build the ports on Aurora (tools/ports_test.py).
Results: build/test-results/ports-host.json.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import fetch_deps  # noqa: E402
import userland  # noqa: E402

ROOT = env.ROOT
PORTS = ROOT / "ports"
DISTDIR = ROOT / "third_party" / "distfiles"
WORK = env.BUILD / "ports"
ZLIB_SOURCES = ["adler32.c", "crc32.c", "deflate.c", "inflate.c", "inffast.c", "inftrees.c", "trees.c", "zutil.c"]


def portfile(name):
    """The plain `VAR := value` assignments of ports/NAME/Portfile."""
    out = {}
    text = (PORTS / name / "Portfile").read_text().replace("\\\n", " ")
    for line in text.splitlines():
        m = re.match(r"^([A-Za-z0-9_]+)\s*:?=\s*(.*?)\s*$", line)
        if m:
            out[m.group(1)] = m.group(2)
    for k in ("NAME", "VERSION", "DISTFILE", "URL", "SHA256", "WRKSRC"):
        if k not in out:
            sys.exit(f"error: ports/{name}/Portfile has no {k}")
    if out["NAME"] != name or not re.fullmatch(r"[0-9a-f]{64}", out["SHA256"]):
        sys.exit(f"error: ports/{name}/Portfile: NAME must be {name} and SHA256 64 hex digits")
    return out


def all_ports():
    return sorted(p.name for p in PORTS.iterdir() if (p / "Portfile").exists())


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def fetch(name):
    pf = portfile(name)
    dst = DISTDIR / pf["DISTFILE"]
    if dst.exists() and sha256(dst) == pf["SHA256"]:
        return dst
    DISTDIR.mkdir(parents=True, exist_ok=True)
    tmp = dst.with_suffix(dst.suffix + ".part")
    print(f"  FETCH  {name} {pf['VERSION']}: {pf['URL']}")
    req = urllib.request.Request(pf["URL"], headers={"User-Agent": "aurora-ports/1.2"})
    with urllib.request.urlopen(req, timeout=120) as r, open(tmp, "wb") as f:
        shutil.copyfileobj(r, f)
    got = sha256(tmp)
    if got != pf["SHA256"]:
        tmp.unlink()
        sys.exit(f"error: {name}: {pf['URL']} has SHA-256 {got}, the Portfile pins {pf['SHA256']}")
    tmp.replace(dst)
    return dst


def host_port_tool() -> Path:
    """user/bin/port.c compiled for the build host (with zlib)."""
    tool = env.BUILD / "host-tools" / ("port" + env.EXE)
    zdir = fetch_deps.source_dir("zlib")
    srcs = [ROOT / "user/bin/port.c"] + [zdir / s for s in ZLIB_SOURCES]
    if tool.exists() and all(s.stat().st_mtime <= tool.stat().st_mtime for s in srcs):
        return tool
    cc = env.require("host-cc", env.host_cc())
    tool.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([cc, "-O2", "-std=gnu11", "-w", "-I", str(zdir)] + [str(s) for s in srcs] + ["-o", str(tool)],
                   check=True)
    return tool


def make_cmd(name, stage: Path):
    make = shutil.which("make") or sys.exit("error: GNU make not found")
    return [make, "-f", "ports/ports.mk", "--no-print-directory", f"PORT={name}", "PORTSDIR=ports",
            f"DISTDIR={DISTDIR.as_posix()}", f"WORK={WORK.as_posix()}/work", f"STAGE={stage.as_posix()}",
            f"SYSROOT={userland.SYSROOT.as_posix()}", f"CLANG={Path(env.clang()).as_posix()}",
            f"LLD={Path(env.lld()).as_posix()}", f"PORTTOOL={host_port_tool().as_posix()}",
            f"-j{os.cpu_count() or 4}"]


def build(names, clean=False, stage=None):
    userland.build_shared()  # libc.so, crt0.o and the headers the ports build against
    stage = stage or WORK / "stage"
    rows = []
    for name in names:
        fetch(name)
        if clean:
            shutil.rmtree(WORK / "work" / name, ignore_errors=True)
        t = time.time()
        log = WORK / "logs" / f"{name}.log"
        log.parent.mkdir(parents=True, exist_ok=True)
        with open(log, "w") as lf:
            r = subprocess.run(make_cmd(name, stage), cwd=ROOT, stdout=lf, stderr=subprocess.STDOUT)
        text = log.read_text(errors="replace")
        ok = r.returncode == 0
        verified = "SHA-256 verified" in text or not clean
        rows.append({"port": name, "ok": ok, "seconds": round(time.time() - t, 1), "checksum_verified": verified,
                     "log": log.relative_to(env.BUILD).as_posix()})
        print(f"  {'OK  ' if ok else 'FAIL'}   {name:12s} {time.time() - t:6.1f} s"
              + ("" if ok else f"  (see {log})"), flush=True)
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["list", "fetch", "build", "test"])
    ap.add_argument("ports", nargs="*")
    ap.add_argument("--clean", action="store_true")
    a = ap.parse_args()
    names = a.ports or all_ports()
    if a.cmd == "list":
        for n in names:
            pf = portfile(n)
            print(f"{n:12s} {pf['VERSION']:12s} {pf['DISTFILE']:34s} {pf['SHA256']}")
        return 0
    if a.cmd == "fetch":
        for n in names:
            fetch(n)
        print(f"{len(names)} distfiles present and verified in {DISTDIR}")
        return 0
    if a.cmd == "build":
        rows = build(names, a.clean)
        return 0 if all(r["ok"] for r in rows) else 1
    # test: everything from a clean tree, then a corrupted distfile
    t0 = time.time()
    shutil.rmtree(WORK, ignore_errors=True)
    rows = build(names, clean=True)
    bad_ok = False
    victim = names[0]
    pf = portfile(victim)
    real = DISTDIR / pf["DISTFILE"]
    saved = real.read_bytes()
    try:
        corrupt = bytearray(saved)
        corrupt[len(corrupt) // 2] ^= 0xFF
        real.write_bytes(bytes(corrupt))
        shutil.rmtree(WORK / "work" / victim, ignore_errors=True)
        r = subprocess.run(make_cmd(victim, WORK / "stage-corrupt"), cwd=ROOT, capture_output=True, text=True)
        bad_ok = r.returncode != 0 and "MISMATCH" in (r.stdout + r.stderr) and not (WORK / "work" / victim / pf["WRKSRC"]).exists()
    finally:
        real.write_bytes(saved)
    ok = all(r["ok"] and r["checksum_verified"] for r in rows) and bad_ok
    res = {"ok": ok, "ports": rows, "corrupted_distfile_refused": bad_ok, "corrupted_port": victim,
           "seconds": round(time.time() - t0, 1)}
    env.RESULTS.mkdir(parents=True, exist_ok=True)
    (env.RESULTS / "ports-host.json").write_text(json.dumps(res, indent=2))
    good = sum(r["ok"] and r["checksum_verified"] for r in rows)
    print(f"ports (host): {good}/{len(rows)} built from a clean tree with verified checksums; "
          f"corrupted distfile refused: {bad_ok}; {time.time() - t0:.0f} s")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
