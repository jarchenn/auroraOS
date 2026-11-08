#!/usr/bin/env python3
"""Runs several guest test suites one after another and summarizes them.

Usage: python tools/run_suites.py [--smp N] [--out DIR] suite...
Suites: smoke interaction posix desktop storage network smp hardening aio
hardware tls crashcheck-virtio crashcheck-nvme (the last two run
tools/crashcheck.py with 1,000 cut points, 150 rounds).
Each suite's output goes to DIR/<suite>-smp<N>.log; the last line of each
(its summary) is printed. Exit status 1 if any suite failed.

Two invocations with different --smp can run side by side when each has
its own AURORA_TEST_RESULTS directory (logs, screenshots, JSON, disks).
"""
import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

SPECIAL = {
    "crashcheck-virtio": ["crashcheck.py", "--cuts", "1000", "--rounds", "150", "--device", "virtio"],
    "crashcheck-nvme": ["crashcheck.py", "--cuts", "1000", "--rounds", "150", "--device", "nvme"],
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--out", default=os.environ.get("AURORA_TEST_RESULTS", str(ROOT / "build" / "test-results")) + "/runs")
    ap.add_argument("suites", nargs="+")
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, AURORA_TEST_SMP=str(a.smp))
    failed = 0
    for s in a.suites:
        log = out / f"{s}-smp{a.smp}.log"
        cmd = SPECIAL.get(s, [f"{s}_test.py"])
        t0 = time.time()
        with open(log, "w", encoding="utf-8", errors="replace") as f:
            r = subprocess.run([sys.executable, str(ROOT / "tools" / cmd[0])] + cmd[1:], stdout=f,
                               stderr=subprocess.STDOUT, env=env, cwd=ROOT)
        lines = [l for l in log.read_text(encoding="utf-8", errors="replace").splitlines() if l.strip()]
        summary = lines[-1] if lines else "(no output)"
        print(f"{s:18s} smp={a.smp} exit={r.returncode} {time.time() - t0:6.0f}s  {summary}", flush=True)
        failed += r.returncode != 0
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
