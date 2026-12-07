#!/usr/bin/env python3
"""2.0b capability handles: guest acceptance suite (test build).

Boots the test image and runs `captest` scenarios from the Terminal; each
prints `@@CAP_RESULT test=<name> ok=<0|1> ...` and every failed check as
`@@CAP_FAIL`. Any kernel panic, lock-validator or UBSan report fails the
suite (qemu_harness.Guest.wait_for).

Scenarios:
  caps-forge    guessed values (8000 random, every odd form), a child's
                values, a closed value whose slot was reused (also by dup2),
                our values in a spawned child: all EBADF
  caps-rights   dup/F_DUPFD/dup2/SYS_HANDLE_DUP and reduce never raise;
                every call that needs a right refuses without it (EACCES;
                EBADF where POSIX says so); read-only memory cannot be
                mapped or mprotect'ed writable; spawn passes only TRANSFER
                handles, with their rights; fork copies are independent
  caps-ipc      handles over local sockets (SYS_HANDLE_SEND/RECV and the
                1.x sendmsg/recvmsg) arrive with rights & mask, never more;
                no TRANSFER, no send; a forged value cannot be sent; a
                child process uses only what it received
  caps-ring     the 2.0d ring's prepare() checks the handle and its rights
                (READ/WRITE/FSYNC per op, forged and closed values)
  caps-device   the capstub device: MMIO mapping, IRQ count/poll/ring wait,
                DMA through the device's domain only into granted buffers,
                derived handles bounded by the device handle, minting needs
                root and no sandbox, a passed handle works for uid 1000
  caps-sandbox  the 1.3 sandbox on handles: the `sandbox` tool leaves only
                0-2 (+ --keep); grants beyond a directory handle's rights,
                without TRANSFER or by path are refused; kept handles reduced
  caps-garbage  random handle calls (dup/reduce/close/send/recv/forged/stale
                /rights) against a user-space model; reports operations and
                milliseconds (the in-guest fuzz target)

Usage: python tools/caps_test.py [--only NAME...] [--smp N] [--garbage N]
Results: build/test-results/caps.json
"""
import json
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
GARBAGE = 200000


def run_captest(d, args, timeout):
    term_focus(d)
    since = d.g.mark()
    name = args.split()[0]
    d.g.type_text(f"captest {args}\n")
    m = d.g.wait_for(r"@@CAP_RESULT test=" + re.escape(name) + r" ok=(\d) checks=(\d+) failed=(\d+) ?(.*)",
                     timeout=timeout, since=since)
    text = d.g.serial()[since:]
    fails = re.findall(r"@@CAP_FAIL (.*)", text)
    ok, checks, failed, extra = m.group(1) == "1", int(m.group(2)), int(m.group(3)), m.group(4).strip()
    if not ok:
        raise GuestError(f"{failed}/{checks} checks failed: " + " | ".join(f.strip() for f in fails[:12]))
    return f"{checks}/{checks} checks" + (f"; {extra}" if extra else "")


SCENARIOS = [
    ("caps-forge", lambda d: run_captest(d, "forge", 180)),
    ("caps-rights", lambda d: run_captest(d, "rights", 120)),
    ("caps-ipc", lambda d: run_captest(d, "ipc", 120)),
    ("caps-ring", lambda d: run_captest(d, "ring", 120)),
    ("caps-device", lambda d: run_captest(d, "device", 120)),
    ("caps-sandbox", lambda d: run_captest(d, "sandbox", 180)),
    ("caps-garbage", lambda d: run_captest(d, f"garbage {GARBAGE}", 1200)),
]


def main():
    global GARBAGE
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--smp", type=int, default=None)
    ap.add_argument("--memory", default="256M")
    ap.add_argument("--garbage", type=int, default=GARBAGE)
    args = ap.parse_args()
    GARBAGE = args.garbage
    if not IMG.exists():
        sys.exit("error: build/test/aurora.img missing; run 'python tools/build.py build --variant test'")
    OUT.mkdir(parents=True, exist_ok=True)
    results = []
    g = Guest(IMG, memory=args.memory, name="caps", no_reboot=False, keep_dir=OUT / "caps", smp=args.smp)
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
                print(f"PASS  {name}: {detail} ({time.time() - t0:.1f} s)", flush=True)
            except GuestError as e:
                msg = str(e)
                results.append({"test": name, "result": "fail", "detail": msg.splitlines()[0][:2000]})
                print(f"FAIL  {name}: {msg[:2000]}", flush=True)
                if not g.alive():
                    break
    finally:
        g.stop()
    (OUT / f"caps-smp{g.smp}{'-iommu' if env.iommu_enabled() else ''}.json").write_text(json.dumps({"smp": g.smp, "results": results}, indent=2))
    failed = [r for r in results if r["result"] != "pass"]
    print(f"caps: {len(results) - len(failed)}/{len(results)} passed (smp {g.smp})")
    sys.exit(1 if failed or not results else 0)


if __name__ == "__main__":
    main()
