#!/usr/bin/env python3
"""2.0d asynchronous I/O rings: guest acceptance suite (test build).

Boots the test image and runs `aiotest` scenarios from the Terminal; each
prints `@@AIO_RESULT test=<name> ok=<0|1> ...` and every failed check as
`@@AIO_FAIL`. Any kernel panic, lock-validator or UBSan report fails the
suite (qemu_harness.Guest.wait_for).

Scenarios:
  aio-basic      every operation (read/write at offsets and at the current
                 offset, fsync, nop, poll, send/recv, accept, timeout by time
                 and by count, cancel), every error code, a garbage sq_tail,
                 poll() on the ring, enter/setup argument errors, ring limit
  aio-overflow   CQ overflow into the ordered backlog, EBUSY at the
                 in-flight bound, drained in order, nothing lost
  aio-threads    4 threads with their own rings (pipe + file round trips)
                 and a shared ring (mutex for the SQ) with a reaper thread
                 waiting in the kernel while the others submit
  aio-cancel     64 parked receives, 32 cancelled one by one, 32 by
                 CANCEL_ALL, the ring closed with 32 still parked: no leak,
                 and they consume nothing afterwards
  aio-exit-leak  30 children exit / are SIGKILLed / exec with 100 parked
                 operations and a thread blocked in SYS_AIO_ENTER; free pages,
                 kernel heap and the global ring/operation counts come back
  aio-inherit    not inherited by fork, posix_spawn or exec; refused by
                 descriptor passing; dup works
  aio-signal     a signal interrupts a wait (EINTR, the operation stays
                 parked); with SA_RESTART the wait resumes
  aio-garbage    3000 rounds of random SQEs and corrupted indexes from user
                 space; the process and the kernel survive, a fresh ring works
  aio-bench      syscall cost per small I/O (file, local socket): plain
                 read/write vs the ring (batch 32 and batch 1/2)

Usage: python tools/aio_test.py [--only NAME...] [--smp N]
Results: build/test-results/aio.json (bench numbers in "bench").
"""
import json
import os
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402
from interaction_test import Desktop, term_focus  # noqa: E402

IMG = env.BUILD / "test" / "aurora.img"
OUT = env.RESULTS
BENCH = []


def run_aiotest(d, args, timeout):
    term_focus(d)
    since = d.g.mark()
    name = args.split()[0]
    d.g.type_text(f"aiotest {args}\n")
    m = d.g.wait_for(r"@@AIO_RESULT test=" + re.escape(name) + r" ok=(\d) checks=(\d+) failed=(\d+) ?(.*)",
                     timeout=timeout, since=since)
    text = d.g.serial()[since:]
    fails = re.findall(r"@@AIO_FAIL (.*)", text)
    ok, checks, failed, extra = m.group(1) == "1", int(m.group(2)), int(m.group(3)), m.group(4).strip()
    if not ok:
        raise GuestError(f"{failed}/{checks} checks failed: " + " | ".join(f.strip() for f in fails[:12]))
    return checks, extra, text


def t_basic(d):
    checks, extra, _ = run_aiotest(d, "basic", 120)
    return f"{checks}/{checks} checks; {extra}"


def t_overflow(d):
    checks, extra, _ = run_aiotest(d, "overflow", 60)
    return f"{checks}/{checks} checks; {extra}"


def t_threads(d):
    checks, extra, _ = run_aiotest(d, "threads 4", 300)
    return f"{checks}/{checks} checks; {extra}"


def t_cancel(d):
    checks, extra, _ = run_aiotest(d, "cancel", 60)
    return f"{checks}/{checks} checks; {extra}"


def t_exitleak(d):
    rounds = int(os.environ.get("AURORA_AIO_LEAK_ROUNDS", "30"))
    checks, extra, _ = run_aiotest(d, f"exitleak {rounds}", 600 + 15 * rounds)
    return f"{checks}/{checks} checks; {extra}"


def t_inherit(d):
    checks, extra, _ = run_aiotest(d, "inherit", 60)
    return f"{checks}/{checks} checks; {extra}"


def t_signal(d):
    checks, extra, _ = run_aiotest(d, "signal", 60)
    return f"{checks}/{checks} checks; {extra}"


def t_garbage(d):
    checks, extra, _ = run_aiotest(d, "garbage 3000", 600)
    return f"{checks}/{checks} checks; {extra}"


def t_bench(d):
    checks, extra, text = run_aiotest(d, "bench 20000", 900)
    rows = []
    for m in re.finditer(r"@@AIO_BENCH kind=(\S+) mode=(\S+) batch=(\d+) ops=(\d+) ms=(\d+) ns_per_op=(\d+) "
                         r"syscalls_per_op=([\d.]+) switches_per_op=([\d.]+)", text):
        rows.append(dict(kind=m.group(1), mode=m.group(2), batch=int(m.group(3)), ops=int(m.group(4)),
                         ms=int(m.group(5)), ns_per_op=int(m.group(6)), syscalls_per_op=float(m.group(7)),
                         switches_per_op=float(m.group(8))))
    BENCH.extend(rows)
    def row(kind, mode, batch):
        for r in rows:
            if r["kind"] == kind and r["mode"] == mode and r["batch"] == batch:
                return r
        raise GuestError(f"benchmark row missing: {kind} {mode} batch {batch}")
    parts = []
    for kind, small in (("file", 1), ("socket", 2)):
        plain, ring, ring1 = row(kind, "plain", 1), row(kind, "ring", 32), row(kind, "ring", small)
        if not (plain["syscalls_per_op"] >= 0.99 and ring["syscalls_per_op"] <= 0.1):
            raise GuestError(f"{kind}: ring did not cut the system calls per I/O: plain {plain}, ring {ring}")
        speed = plain["ns_per_op"] / ring["ns_per_op"] if ring["ns_per_op"] else float("inf")
        parts.append(f"{kind}: plain {plain['ns_per_op']} ns/op ({plain['syscalls_per_op']} sc/op, "
                     f"{plain['switches_per_op']} csw/op), "
                     f"ring x32 {ring['ns_per_op']} ns/op ({ring['syscalls_per_op']} sc/op, "
                     f"{ring['switches_per_op']} csw/op, {speed:.1f}x), "
                     f"ring x{small} {ring1['ns_per_op']} ns/op")
    return "; ".join(parts) + f" [{extra}]"


SCENARIOS = [
    ("aio-basic", t_basic),
    ("aio-overflow", t_overflow),
    ("aio-threads", t_threads),
    ("aio-cancel", t_cancel),
    ("aio-exit-leak", t_exitleak),
    ("aio-inherit", t_inherit),
    ("aio-signal", t_signal),
    ("aio-garbage", t_garbage),
    ("aio-bench", t_bench),
]


def main():
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--smp", type=int, default=None)
    ap.add_argument("--memory", default="256M")
    args = ap.parse_args()
    if not IMG.exists():
        sys.exit("error: build/test/aurora.img missing; run 'python tools/build.py build --variant test'")
    OUT.mkdir(parents=True, exist_ok=True)
    results = []
    g = Guest(IMG, memory=args.memory, name="aio", no_reboot=False, keep_dir=OUT / "aio", smp=args.smp)
    try:
        g.start()
        d = Desktop(g)
        d.boot()
        g.wait_for(r"@@FOCUS id=1 app=Welcome", timeout=30)
        g.key("ret")
        g.wait_for(r"@@WIN_CLOSE id=1", timeout=10)
        for name, fn in SCENARIOS:
            if args.only and name not in args.only:
                continue
            t0 = time.time()
            try:
                detail = fn(d)
                results.append({"test": name, "result": "pass", "detail": detail,
                                "seconds": round(time.time() - t0, 1)})
                print(f"PASS  {name}: {detail}", flush=True)
            except GuestError as e:
                msg = str(e)
                results.append({"test": name, "result": "fail", "detail": msg.splitlines()[0][:2000]})
                print(f"FAIL  {name}: {msg[:2000]}", flush=True)
                if not g.alive():
                    break
    finally:
        g.stop()
    (OUT / "aio.json").write_text(json.dumps({"smp": g.smp, "results": results, "bench": BENCH}, indent=2))
    failed = [r for r in results if r["result"] != "pass"]
    print(f"aio: {len(results) - len(failed)}/{len(results)} passed (smp {g.smp})")
    sys.exit(1 if failed or not results else 0)


if __name__ == "__main__":
    main()
