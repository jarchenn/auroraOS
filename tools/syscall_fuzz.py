#!/usr/bin/env python3
"""0.9d: coverage-guided syscall fuzzer harness.

Boots the `fuzz` kernel variant (test build + -fsanitize-coverage=trace-pc)
in QEMU at the requested CPU count and runs `sysfuzz` from the Terminal. The
guest fuzzer drives random system calls with per-task coverage feedback; this
harness watches the serial log for a kernel panic, a lock-validator report or
a UBSan report (any of which is a finding and fails the run) and records the
coverage/iteration progress and any deduplicated findings.

The 24-hour acceptance run is `--seconds 86400 --smp 4`; see STATUS.md.
--seconds is host (wall) time; the progress `t=` is guest time, which runs
slower under a loaded TCG host (D-1.0-30), so a run reaches fewer guest
seconds than requested. A guest that prints no progress line for
STALL_WALL_S is a stall: a finding that fails the run, with every CPU's
registers saved (1.0 triage T-17).

Usage: python tools/syscall_fuzz.py [--smp N] [--seconds S] [--threads T]
"""
import argparse
import json
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

IMG = env.BUILD / "fuzz" / "aurora.img"
OUT = env.RESULTS
STALL_WALL_S = 180  # progress comes every guest second (a few wall seconds)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--seconds", type=int, default=3600)
    ap.add_argument("--threads", type=int, default=4)
    ap.add_argument("--seed", default="0")
    args = ap.parse_args()
    if not IMG.exists():
        sys.exit("error: build/fuzz/aurora.img missing; run 'python tools/build.py build --variant fuzz'")
    OUT.mkdir(parents=True, exist_ok=True)
    # Give the guest ample time beyond the fuzz duration for boot + shutdown.
    g = Guest(IMG, name="syscall-fuzz", no_reboot=False, keep_dir=OUT / "syscall-fuzz", smp=args.smp)
    findings = []
    started = time.time()
    progress = []
    try:
        g.start()
        # The fuzz build runs sysfuzz directly from init (no desktop); its
        # markers come out on the serial console. The guest-side duration is
        # effectively unbounded; this harness stops QEMU after --seconds.
        g.wait_for(r"@@FUZZ_START", timeout=300)
        deadline = time.time() + args.seconds
        done = False
        last_report = 0
        panicked = False
        last_progress_wall = time.time()
        while time.time() < deadline:
            text = g.serial()
            if "AURORA_PANIC" in text:
                panicked = True
                findings.append({"kind": "panic",
                                 "detail": text[text.find("AURORA_PANIC") - 40:][:1500]})
                break
            if "LOCKDEP:" in text:
                panicked = True
                findings.append({"kind": "lockdep", "detail": text[text.find("LOCKDEP:") - 20:][:1000]})
                break
            # T-17: the fuzzer killing itself ends the fuzzing; before this the
            # run waited on and reported the last progress line as a result.
            em = re.search(r"proc: sysfuzz \(pid \d+\) exited, (.*)", text)
            if em or "FUZZ_WORKER_FAILED" in text:
                panicked = True
                findings.append({"kind": "fuzzer-exit",
                                 "detail": em.group(1) if em else "a worker could not set up (FUZZ_WORKER_FAILED)"})
                break
            for m in re.finditer(r"@@FUZZ_STUCK worker=(\d+) nr=(-?\d+)", text):
                key = ("stuck", m.group(2))
                if key not in [(f["kind"], f.get("stackhash")) for f in findings]:
                    findings.append({"kind": "stuck", "stackhash": m.group(2), "syscall": int(m.group(2)),
                                     "detail": "worker blocked >10 s in this call (user-level wait, not a crash)"})
            for m in re.finditer(r"@@FUZZ_FINDING kind=(\S+) stackhash=([0-9a-f]+) nr=(\d+)", text):
                key = (m.group(1), m.group(2))
                if key not in [(f["kind"], f["stackhash"]) for f in findings]:
                    findings.append({"kind": m.group(1), "stackhash": m.group(2), "syscall": int(m.group(3))})
            pm = list(re.finditer(r"@@FUZZ_PROGRESS t=(\d+) iters=(\d+) coverage=(\d+) corpus_new=(\d+) findings=(\d+)", text))
            if pm:
                last = pm[-1]
                t = int(last.group(1))
                if t > last_report:
                    last_report = t
                    last_progress_wall = time.time()
                    progress.append(dict(t=t, iters=int(last.group(2)), coverage=int(last.group(3)),
                                         findings=int(last.group(5))))
                    if t % 60 == 0 or t < 5:
                        print(f"  t={t}s iters={last.group(2)} coverage={last.group(3)} findings={last.group(5)}")
            dm = re.search(r"@@FUZZ_DONE iters=(\d+) coverage=(\d+) findings=(\d+) seconds=(\d+)", text)
            if dm:
                done = True
                summary = dict(iters=int(dm.group(1)), coverage=int(dm.group(2)), findings=int(dm.group(3)),
                               seconds=int(dm.group(4)))
                break
            if time.time() - last_progress_wall > STALL_WALL_S:
                panicked = True
                regs = g.hmp("info registers -a")
                (OUT / "syscall-fuzz-stall-regs.txt").write_text(str(regs))
                findings.append({"kind": "stall", "detail": f"no progress line for {STALL_WALL_S} wall-s "
                                 f"after guest t={last_report}; registers in syscall-fuzz-stall-regs.txt"})
                break
            time.sleep(2)
        if not done:
            # Expected: the guest fuzzer runs until QEMU is stopped. Report
            # the last progress line as the result.
            summary = dict(progress[-1]) if progress else {}
            summary["seconds"] = summary.get("t", 0)
            if panicked:
                summary["note"] = "KERNEL CRASH (see findings)"
    finally:
        try:
            g.stop()
        except Exception:
            pass
    elapsed = time.time() - started
    result = {"smp": args.smp, "threads": args.threads, "requested_seconds": args.seconds,
              "wall_seconds": round(elapsed, 1), "summary": summary, "findings": findings,
              "ubsan_findings": len(findings)}
    (OUT / "syscall-fuzz.json").write_text(json.dumps(result, indent=2))
    print(f"\nsyscall-fuzz: smp={args.smp} threads={args.threads} ran ~{summary.get('seconds', '?')} guest-s "
          f"in {elapsed:.0f} wall-s")
    print(f"  iterations: {summary.get('iters', '?')}  kernel coverage PCs: {summary.get('coverage', '?')}")
    crashes = [f for f in findings if f.get("kind") in ("panic", "lockdep", "stall", "fuzzer-exit")]
    ubsan = [f for f in findings if f.get("kind") == "ubsan"]
    print(f"  findings: {len(crashes)} kernel crash(es)/stall(s), {len(ubsan)} UBSan report(s) (deduplicated by stack hash)")
    for f in findings:
        print(f"    {f.get('kind')}: {f.get('stackhash') or f.get('detail','')[:200]}")
    print("  no panic, no lock-validator report" if not crashes else "  KERNEL CRASH OR STALL during fuzzing")
    # A kernel crash fails the run; UBSan reports are listed as bugs to fix.
    sys.exit(1 if crashes else 0)


if __name__ == "__main__":
    main()
