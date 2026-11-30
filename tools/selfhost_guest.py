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

# Shell script run by init under /system/bin/sh. make runs up to three
# times: a later run resumes an interrupted build (see STATUS.md, 1.1: an
# intermittent compiler crash under -smp 4); retries are counted and reported.
# Progress goes to the serial
# log; "@@" markers are what the host waits for.
SCRIPT = """echo selfhost-start
echo @@SELFHOST phase=unpack
tar -x -f /dev/disk/nvme0 -C /work
echo @@SELFHOST phase=unpacked
cd /work/src
mkdir -p build/host-tools /work/tmp
export TMPDIR=/work/tmp
export SOURCE_DATE_EPOCH={epoch}
make -f tools/selfhost/build.mk CONFIG={tc}/config.mk ROOT=/work/src BUILD_ID={build_id} LIBCXX=/work/libcxx tools
echo @@SELFHOST phase=tools status=$?
make -f tools/selfhost/build.mk CONFIG={tc}/config.mk ROOT=/work/src BUILD_ID={build_id} LIBCXX=/work/libcxx -j{jobs} {target}
echo @@SELFHOST attempt=1 status=$?
make -f tools/selfhost/build.mk CONFIG={tc}/config.mk ROOT=/work/src BUILD_ID={build_id} LIBCXX=/work/libcxx -j{jobs} {target}
echo @@SELFHOST attempt=2 status=$?
make -f tools/selfhost/build.mk CONFIG={tc}/config.mk ROOT=/work/src BUILD_ID={build_id} LIBCXX=/work/libcxx -j{jobs} {target}
echo @@SELFHOST phase=built status=$?
tar -c -f /dev/disk/nvme0 -C /work/src/build {outputs}
echo @@SELFHOST phase=exported status=$?
echo @@SELFHOST done
poweroff
"""


STALL = 1200  # seconds without any serial output: the guest is hung


def wait_phase(g, pattern, timeout):
    """Waits for `pattern` on the serial log; fails early when QEMU exits or
    the guest prints nothing for STALL seconds (a hung build)."""
    t0, last_len, last_change = time.time(), -1, time.time()
    while True:
        s = g.serial()
        if re.search(pattern, s):
            return
        if len(s) != last_len:
            last_len, last_change = len(s), time.time()
        if g.proc.poll() is not None:
            raise qemu_harness.GuestError(f"QEMU exited while waiting for {pattern!r}\n{s[-3000:]}")
        if time.time() - last_change > STALL:
            raise qemu_harness.GuestError(f"no output for {STALL} s while waiting for {pattern!r} (hung)\n{s[-3000:]}")
        if time.time() - t0 > timeout:
            raise qemu_harness.GuestError(f"timeout waiting for {pattern!r}\n{s[-3000:]}")
        time.sleep(5)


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
        # made by Python on the host (selfhost_test.PREGEN) and libc++'s headers
        # for HarfBuzz: see docs/self-hosting.md
        pre = path.parent / "pregen"
        for rel, data in st.pregenerated().items():
            f = pre / rel
            f.parent.mkdir(parents=True, exist_ok=True)
            f.write_bytes(data)
            add(f, "src/pregen/" + rel, 0o644)
        for rel, f in st.libcxx_files().items():
            add(f, "libcxx/" + rel, 0o644)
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


COMPILER_SCRIPT = """echo @@COMPILER phase=start
tar -x -f /dev/disk/nvme0 -C /work
mkdir -p /work/tmp /work/llvm/build/aurora-rsp /work/llvm/build/aurora-out
export TMPDIR=/work/tmp
cd /work/llvm/build
free -w 1800 &
echo @@COMPILER phase=unpacked
make -f /work/llvm/tblgen.mk -j{jobs}
echo @@COMPILER phase=tblgen status=$?
bin/llvm-tblgen -gen-intrinsic-enums -I/work/llvm/src/llvm/include/llvm/IR -I/work/llvm/build/include -I/work/llvm/src/llvm/include /work/llvm/src/llvm/include/llvm/IR/Intrinsics.td -o aurora-out/IntrinsicEnums.inc
echo @@COMPILER phase=tablegen status=$?
make -k -f /work/llvm/sample.mk -j{jobs}
echo @@COMPILER phase=sample status=$?
tar -c -f /dev/disk/nvme0 bin/llvm-tblgen{clang} aurora-out lib tools utils
echo @@COMPILER phase=exported status=$?
echo @@COMPILER done
poweroff
"""


def compiler_mode(args, st):
    """1.1 "a compiler built on the OS rebuilds itself": on Aurora, the clang
    that the host cross-built compiles and links llvm-tblgen (every object and
    the program) and a sample of clang's own objects with the host's exact
    commands; everything is compared with the host's build of the same
    files, and the rebuilt llvm-tblgen regenerates one of LLVM's tablegen
    outputs, compared with the host's. With --sample 0 the second step is
    the whole of bin/clang (every object, library and the link), and the
    clang built on Aurora is compared with the clang that built it (the
    toolchain package's, the host's cross build)."""
    import hashlib
    import subprocess
    out = st.OUT
    work = st.WORK / "compiler"
    work.mkdir(parents=True, exist_ok=True)
    logf = open(work / "guest.log", "w", encoding="utf-8")

    def log(msg):
        line = f"[{time.strftime('%H:%M:%S')}] {msg}"
        print(line, flush=True)
        logf.write(line + "\n")
        logf.flush()

    gen = st.ROOT / "tools" / "selfhost" / "llvm_rebuild.py"
    import sys as _sys
    for name, targets, extra in (("tblgen", ["bin/llvm-tblgen"], []),
                                 ("sample", ["bin/clang"], ["--objects", str(args.sample)])):
        r = subprocess.run([_sys.executable, str(gen)] + targets + extra + ["-o", str(work / f"{name}.mk"),
                                                                            "--files", str(work / f"{name}.list")],
                           capture_output=True, text=True)
        if r.returncode:
            raise SystemExit(r.stdout + r.stderr)
        log(f"{name}: {r.stdout.strip()}")
    files = {}
    for name in ("tblgen", "sample"):
        for line in (work / f"{name}.list").read_text().splitlines():
            a, _, b = line.partition("=")
            files[a] = Path(b)
    # TableGen inputs for the regeneration check
    src = toolchain.LLVM_SRC
    for p in sorted((src / "llvm" / "include").rglob("*.td")):
        files["llvm/src/" + p.relative_to(src).as_posix()] = p
    disk = work / "disk.img"
    resumed = []
    if args.resume and Path(args.resume).resolve() == disk.resolve():
        raise SystemExit("error: --resume needs a copy of the earlier disk image (this run overwrites disk.img)")
    t = time.time()
    with tarfile.open(disk, "w", format=tarfile.GNU_FORMAT) as tf:
        def add(path: Path, arc: str, mode: int):
            ti = tarfile.TarInfo(arc)
            ti.size = path.stat().st_size
            ti.mode = mode
            ti.mtime = int(st.EPOCH)
            with open(path, "rb") as f:
                tf.addfile(ti, f)
        for arc, path in sorted(files.items()):
            add(path, arc, 0o644)
        for name in ("tblgen", "sample"):
            add(work / f"{name}.mk", f"llvm/{name}.mk", 0o644)
        if args.resume:
            # an earlier run's outputs, all built on Aurora. Aurora's tar gives
            # extracted files the current time, so they go last (after every
            # source and header) and in build order: precompiled headers,
            # objects, then libraries,
            # then programs; make then sees them up to date.
            with tarfile.open(args.resume, "r:") as prev:
                ms = [m for m in prev.getmembers()
                      if m.isfile() and (m.name.endswith((".pch", ".o", ".a")) or m.name.startswith("bin/"))]
                ms.sort(key=lambda m: (m.name.startswith("bin/"), m.name.endswith(".a"), not m.name.endswith(".pch"),
                                       m.name))
                for m in ms:
                    ti = tarfile.TarInfo("llvm/build/" + m.name)
                    ti.size, ti.mode, ti.mtime = m.size, m.mode, m.mtime
                    tf.addfile(ti, prev.extractfile(m))
                    resumed.append(m.name)
        for f in sorted(toolchain.PACKAGE.rglob("*")):
            if f.is_file():
                rel = f.relative_to(toolchain.PACKAGE).as_posix()
                add(f, "toolchain/" + rel, 0o755 if rel.startswith("bin/") else 0o644)
    size = disk.stat().st_size
    with open(disk, "r+b") as f:
        f.truncate(max(size * 2, 1536 << 20))
    log(f"input archive: {len(files)} files, {size / 1e6:.1f} MB ({time.time() - t:.0f} s)")
    if args.resume:
        log(f"resuming {args.resume}: {len(resumed)} files built on Aurora by the earlier run")
    full = args.sample == 0
    script = COMPILER_SCRIPT.format(jobs=args.jobs, clang=" bin/clang" if full else "")
    img = hwimage.build(work / "boot.img", variant="release", autorun_script=script)
    g = qemu_harness.Guest(img, memory=args.memory, smp=args.smp, name="compiler", keep_dir=out / "compiler",
                           extra=["-drive", f"file={disk},format=raw,if=none,id=nvc",
                                  "-device", "nvme,drive=nvc,serial=AURORACOMP"])
    phases, t0 = {}, time.time()
    res = {"mode": "compiler", "smp": args.smp, "memory": args.memory, "jobs": args.jobs, "sample": args.sample}
    if args.resume:
        res["resumed_from"] = {"disk": str(args.resume), "files": len(resumed)}
    try:
        with g:
            for phase, timeout in (("unpacked", 1800), ("tblgen", args.timeout), ("tablegen", 1800),
                                   ("sample", args.timeout), ("exported", 3600)):
                wait_phase(g, rf"@@COMPILER phase={phase}\b", timeout)
                phases[phase] = round(time.time() - t0, 1)
                m = re.search(rf"@@COMPILER phase={phase} status=(\d+)", g.serial())
                log(f"phase {phase} at {phases[phase]:.0f} s" + (f" (status {m.group(1)})" if m else ""))
            g.wait_for(r"@@COMPILER done", timeout=600, since=0)
            deadline = time.time() + 120
            while g.proc.poll() is None and time.time() < deadline:
                time.sleep(1)
            serial = g.serial()
    except qemu_harness.GuestError as e:
        res.update(ok=False, error=str(e)[:4000], phases=phases)
        (out / "selfhost-compiler.json").write_text(json.dumps(res, indent=2))
        log(f"FAILED: {str(e)[:1500]}")
        return 1
    (out / "selfhost-compiler-serial.log").write_text(serial, encoding="utf-8", errors="replace")
    host = toolchain.TOOLCHAIN / "aurora-llvm"
    rows = []
    with tarfile.open(disk, "r:") as tf:
        for m in tf:
            if not m.isfile():
                continue
            name = m.name
            if not (name.endswith((".o", ".a")) or name in ("bin/llvm-tblgen", "bin/clang")
                    or name.startswith("aurora-out/")):
                continue
            data = tf.extractfile(m).read()
            ref = host / ("include/llvm/IR/IntrinsicEnums.inc" if name.startswith("aurora-out/") else name)
            if os.name == "nt":  # some build-tree paths are longer than MAX_PATH
                ref = Path("\\\\?\\" + str(ref.resolve()).replace("/", "\\"))
            a = hashlib.sha256(ref.read_bytes()).hexdigest() if ref.exists() else None
            b = hashlib.sha256(data).hexdigest()
            rows.append({"file": name, "host": a, "aurora": b, "identical": a == b})
    objs = [r for r in rows if r["file"].endswith(".o")]
    tbl = [r for r in rows if r["file"] == "bin/llvm-tblgen"]
    inc = [r for r in rows if r["file"].startswith("aurora-out/")]
    libs = [r for r in rows if r["file"].endswith(".a")]
    cl = [r for r in rows if r["file"] == "bin/clang"]
    if full:
        pkg = hashlib.sha256((toolchain.PACKAGE / "bin" / "clang").read_bytes()).hexdigest()
        res.update(clang_built=bool(cl), clang_sha256=cl[0]["aurora"] if cl else None, package_clang_sha256=pkg,
                   clang_identical=bool(cl and cl[0]["identical"] and cl[0]["aurora"] == pkg),
                   libraries=len(libs), libraries_identical=sum(r["identical"] for r in libs))
    t_tblgen = phases.get("tblgen", 0) - phases.get("unpacked", 0)
    t_sample = phases.get("sample", 0) - phases.get("tablegen", 0)
    res["memory"] = [l for l in serial.splitlines() if l.startswith("free:")]  # free -w 1800 beside make (longer than the stall watchdog)
    res.update(phases=phases, files=rows, objects=len(objs), objects_identical=sum(r["identical"] for r in objs),
               tblgen_identical=bool(tbl and tbl[0]["identical"]), tablegen_output_identical=bool(inc and inc[0]["identical"]),
               tblgen_seconds=round(t_tblgen, 1), sample_seconds=round(t_sample, 1))
    res["ok"] = (bool(objs) and all(r["identical"] for r in rows) and res["tblgen_identical"]
                 and res["tablegen_output_identical"] and (not full or res["clang_identical"]))
    (out / "selfhost-compiler.json").write_text(json.dumps(res, indent=2))
    log(f"objects compiled on Aurora: {res['objects_identical']}/{len(objs)} identical to the host's; "
        f"llvm-tblgen {'IDENTICAL' if res['tblgen_identical'] else 'DIFFERENT'}; "
        f"IntrinsicEnums.inc from the rebuilt llvm-tblgen {'IDENTICAL' if res['tablegen_output_identical'] else 'DIFFERENT'}")
    if full:
        log(f"bin/clang built on Aurora: {res['clang_sha256']}; the clang that built it: {res['package_clang_sha256']}: "
            f"{'IDENTICAL' if res['clang_identical'] else 'DIFFERENT'}; libraries {res['libraries_identical']}/{len(libs)} identical")
        log(f"time on Aurora: llvm-tblgen (compile + link) {t_tblgen:.0f} s, all of bin/clang {t_sample:.0f} s")
    else:
        log(f"time on Aurora: llvm-tblgen (compile + link) {t_tblgen:.0f} s, {args.sample}-object clang sample {t_sample:.0f} s")
    return 0 if res["ok"] else 1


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
                wait_phase(g, rf"@@SELFHOST phase={phase}\b", timeout)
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
    result["make_attempts_failed"] = len(re.findall(r"@@SELFHOST attempt=\d status=[1-9]", serial))
    result["compiler_crashes"] = re.findall(r"exited, status 0xb: segmentation fault[^\n]*", serial)
    log(f"make runs that stopped early: {result['make_attempts_failed']}; compiler crashes: "
        f"{len(result['compiler_crashes'])} {result['compiler_crashes']}")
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
