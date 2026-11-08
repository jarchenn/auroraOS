"""Guest half of tools/selfhost_test.py: Aurora builds Aurora (1.1).

One raw NVMe disk carries a tar archive (made here with Python's tarfile)
of the source tree, the third-party sources and the Aurora toolchain
package. The release image boots with an `autorun` script (Limine module,
D-0.8-10) that unpacks the archive into /work, runs GNU make on
tools/selfhost/build.mk, and writes the outputs back to the same disk as a
tar archive (the input is no longer needed by then). The host compares the
outputs with its own build, file by file.
"""
import io
import json
import os
import re
import shutil
import tarfile
import time
from pathlib import Path

import aurora_env as env
import hwimage
import qemu_harness
import toolchain

# Shell script run by init under /system/bin/sh. Progress goes to the serial
# log; "@@" markers are what the host waits for.
SCRIPT = """echo selfhost-start
echo @@SELFHOST phase=unpack
tar -x -f /dev/disk/nvme0 -C /work
echo @@SELFHOST phase=unpacked
cd /work/src
mkdir -p build/host-tools
export SOURCE_DATE_EPOCH={epoch}
make -f tools/selfhost/build.mk CONFIG={tc}/config.mk ROOT=/work/src BUILD_ID={build_id} tools
echo @@SELFHOST phase=tools status=$?
make -f tools/selfhost/build.mk CONFIG={tc}/config.mk ROOT=/work/src BUILD_ID={build_id} -j{jobs} {target}
echo @@SELFHOST phase=built status=$?
tar -c -f /dev/disk/nvme0 -C /work/src/build {outputs}
echo @@SELFHOST phase=exported status=$?
echo @@SELFHOST done
poweroff
"""


def make_input(st, path: Path, log):
    """The input disk: a tar archive of src/ and toolchain/, padded to whole
    MiB (and at least as large as the outputs need)."""
    t = time.time()
    n = 0
    with tarfile.open(path, "w", format=tarfile.GNU_FORMAT) as tf:
        def add(src: Path, arc: str, mode: int):
            nonlocal n
            ti = tarfile.TarInfo(arc)
            ti.size = src.stat().st_size
            ti.mode = mode
            ti.mtime = int(st.EPOCH)
            with open(src, "rb") as f:
                tf.addfile(ti, f)
            n += 1
        for rel in st.tree_files():
            add(st.ROOT / rel, "src/" + rel, 0o644)
        for f in st.third_party_files():
            add(f, "src/" + f.relative_to(st.ROOT).as_posix(), 0o644)
        pkg = toolchain.PACKAGE
        for f in sorted(pkg.rglob("*")):
            if f.is_file():
                rel = f.relative_to(pkg).as_posix()
                add(f, "toolchain/" + rel, 0o755 if rel.startswith("bin/") else 0o644)
    size = path.stat().st_size
    want = max(size + (64 << 20), 768 << 20)
    with open(path, "r+b") as f:
        f.truncate((want + (1 << 20) - 1) // (1 << 20) << 20)
    log(f"input archive: {n} files, {size / 1e6:.1f} MB ({time.time() - t:.0f} s)")
    return size


def guest_mode(args, st):
    out = st.OUT
    out.mkdir(parents=True, exist_ok=True)
    work = st.WORK
    work.mkdir(parents=True, exist_ok=True)
    logf = open(work / "guest.log", "w", encoding="utf-8")

    def log(msg):
        line = f"[{time.strftime('%H:%M:%S')}] {msg}"
        print(line, flush=True)
        logf.write(line + "\n")
        logf.flush()

    if not (toolchain.PACKAGE / "bin" / "clang").exists():
        raise SystemExit("error: no Aurora toolchain package; run `python tools/toolchain.py all`")
    t_ref = st.reference_build()
    log(f"reference build (tools/build.py, release): {t_ref:.0f} s")
    disk = work / "disk.img"
    in_size = make_input(st, disk, log)
    outputs = " ".join(st.COMPARE + ["release/user"])
    script = SCRIPT.format(epoch=st.EPOCH, tc=toolchain.GUEST_TC, build_id=st.BUILD_ID, jobs=args.jobs,
                           target=args.target, outputs=outputs)
    img = hwimage.build(work / "boot.img", variant="release", autorun_script=script)
    g = qemu_harness.Guest(img, memory=args.memory, smp=args.smp, name="selfhost", keep_dir=out / "selfhost",
                           extra=["-drive", f"file={disk},format=raw,if=none,id=nvw",
                                  "-device", "nvme,drive=nvw,serial=AURORAWORK"])
    phases = {}
    t0 = time.time()
    result = {"mode": "guest", "ok": False, "smp": args.smp, "memory": args.memory, "jobs": args.jobs,
              "input_bytes": in_size, "reference_seconds": round(t_ref, 1)}
    try:
        with g:
            for phase, timeout in (("unpack", 600), ("unpacked", 3600), ("tools", 3600),
                                   ("built", args.timeout), ("exported", 3600)):
                g.wait_for(rf"@@SELFHOST phase={phase}\b", timeout=timeout, since=0)
                phases[phase] = round(time.time() - t0, 1)
                m = re.search(rf"@@SELFHOST phase={phase} status=(\d+)", g.serial())
                log(f"phase {phase} at {phases[phase]:.0f} s" + (f" (status {m.group(1)})" if m else ""))
                if m and m.group(1) != "0":
                    raise qemu_harness.GuestError(f"phase {phase} failed with status {m.group(1)}")
            g.wait_for(r"@@SELFHOST done", timeout=600, since=0)
            deadline = time.time() + 120
            while g.proc.poll() is None and time.time() < deadline:  # poweroff
                time.sleep(1)
            serial = g.serial()
    except qemu_harness.GuestError as e:
        result["error"] = str(e)[:4000]
        result["phases"] = phases
        (out / "selfhost.json").write_text(json.dumps(result, indent=2))
        log(f"FAILED: {str(e)[:2000]}")
        return 1
    result["phases"] = phases
    result["build_seconds"] = round(phases["built"] - phases["tools"], 1)
    (out / "selfhost-serial.log").write_text(serial, encoding="utf-8", errors="replace")
    got = {}
    with tarfile.open(disk, "r:") as tf:
        for m in tf:
            if m.isfile():
                data = tf.extractfile(m).read()
                import hashlib
                got[m.name] = hashlib.sha256(data).hexdigest()
                dst = work / "aurora-built" / m.name
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(data)
    ok, rows = st.compare(env.BUILD, got)
    result["ok"] = ok and any(r["file"] == "release/aurora.img" for r in rows)
    result["files"] = rows
    (out / "selfhost.json").write_text(json.dumps(result, indent=2))
    bad = [r["file"] for r in rows if not r["identical"]]
    log(f"selfhost: {len(rows) - len(bad)}/{len(rows)} identical; build on Aurora {result['build_seconds']:.0f} s "
        f"(-smp {args.smp}, -j{args.jobs}, {args.memory})")
    for r in rows:
        if r["file"] in st.COMPARE:
            log(f"  {r['file']}: host {r['host'][:16]} aurora {str(r['aurora'])[:16]} "
                f"{'IDENTICAL' if r['identical'] else 'DIFFERENT'}")
    for b in bad:
        log(f"  DIFFERENT {b}")
    return 0 if result["ok"] else 1
