#!/usr/bin/env python3
"""0.9 hardening acceptance tests (guest, test build).

Boots the test image and drives the `hardentest` and `forkbomb` programs from
the Terminal. Checks:
  - the hardening status reports NX/SMEP/SMAP/UMIP/WP/canary/guards on;
  - every self-test faults or reports exactly as expected, including the four
    the roadmap names (executing a data page, the kernel writing its text,
    the kernel touching user memory outside the copy helpers, and a kernel
    stack overflow hitting its guard page);
  - two runs of one program get different stack, heap, mmap and code bases;
  - getrandom blocks before the pool is seeded and returns bytes after;
  - PROT_WRITE|PROT_EXEC and MAP_JIT are refused (W^X);
  - a non-root fork bomb hits RLIMIT_NPROC while the desktop stays responsive;
  - the OOM killer kills a hog instead of panicking (a @@OOM_KILL marker).

Results go to build/test-results/hardening.json with the serial log.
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
OUT = env.BUILD / "test-results"

# Self-test ids (abi/aurora_abi.h enum aurora_harden_test).
HT = {"NX_DATA": 1, "NX_STACK": 2, "NX_HEAP": 3, "TEXT_WRITE": 4, "RODATA_WRITE": 5, "SMAP_READ": 6,
      "SMAP_WRITE": 7, "SMEP": 8, "STACK_OVERFLOW": 9, "GUARDS": 10, "CANARY": 11, "HEAP_OVERFLOW": 12,
      "HEAP_UAF": 13, "DOUBLE_FREE": 14, "UBSAN": 15}


def run_cmd(d, line, pattern, timeout=20):
    since = d.g.mark()
    d.g.type_text(line + "\n")
    d.g.wait_for(r"@@TERM aurora:\S*\$ " + re.escape(line) + r"\s*$", timeout=timeout, since=since)
    return d.g.wait_for(pattern, timeout=timeout, since=since)


def t_status(d):
    term_focus(d)
    m = run_cmd(d, "hardentest status",
                r"@@HARDEN nx=(\d) wp=(\d) smep=(\d) smap=(\d) umip=(\d) canary=(\d) ist=(\d) heapdbg=(\d) "
                r"ubsan=(\d) kcov=(\d) aslr=(\d) pie=(\d+) seeded=(\d) sources=(\S+) meltdown=(\S+)")
    g = m.groups()
    want = {"nx": g[0], "wp": g[1], "smep": g[2], "smap": g[3], "umip": g[4], "ist": g[6]}
    off = [k for k, v in want.items() if v != "1"]
    if off:
        raise GuestError(f"protections not reported on: {off} (full: {m.group(0)})")
    if g[5] == "0":
        raise GuestError(f"stack protector not reported on: {m.group(0)}")
    if g[7] != "1" or g[8] != "1":
        raise GuestError(f"test build should have heap debug and UBSan on: {m.group(0)}")
    if g[12] != "1":
        raise GuestError("CSPRNG not seeded")
    if int(g[11]) < 1:
        raise GuestError("no PIE programs loaded (ASLR)")
    return (f"nx/wp/smep/smap/umip/canary/ist all on; heap-debug+ubsan on; seeded (sources {g[13]}); "
            f"{g[11]} PIE loads; meltdown={g[14]}")


def t_selftests(d):
    term_focus(d)
    since = d.g.mark()
    d.g.type_text("hardentest selftests\n")
    d.g.wait_for(r"@@HT_DONE", timeout=60, since=since)
    text = d.g.serial()[since:]
    caught = {}
    for m in re.finditer(r"@@HT id=(\d+) caught=(\d) kind=(-?\d+) detail=(.*)", text):
        caught[int(m.group(1))] = (m.group(2) == "1", m.group(4).strip())
    bad = []
    for name, i in HT.items():
        ok, detail = caught.get(i, (False, "missing"))
        if not ok:
            bad.append(f"{name}: {detail}")
    # No kernel pointer may appear in user-visible self-test output.
    leaks = re.findall(r"detail=\S*(ffff[0-9a-f]{12}|0xffff[0-9a-f]{12})", text)
    if leaks:
        raise GuestError(f"kernel pointer in user-visible output: {leaks[:3]}")
    if bad:
        raise GuestError("self-tests not caught: " + "; ".join(bad))
    # The stack-overflow test must report the fault inside the guard page.
    so = caught[HT["STACK_OVERFLOW"]][1]
    if "inside the task's guard page" not in so:
        raise GuestError(f"stack overflow not in the guard page: {so}")
    return f"{len(HT)}/{len(HT)} self-tests faulted/were reported as expected; stack overflow hit its guard page"


def t_aslr(d):
    term_focus(d)
    runs = []
    for _ in range(2):
        m = run_cmd(d, "hardentest aslr",
                    r"@@ASLR stack=(0x[0-9a-f]+) heap=(0x[0-9a-f]+) mmap=(0x[0-9a-f]+) code=(0x[0-9a-f]+)")
        runs.append([int(x, 16) for x in m.groups()])
    names = ["stack", "heap", "mmap", "code"]
    same = [names[i] for i in range(4) if runs[0][i] == runs[1][i]]
    if same:
        raise GuestError(f"these bases did not change between runs: {same} ({runs})")
    # Code must be in the PIE ASLR window, not at the old fixed 0x400000.
    if runs[0][3] < 0x1000000000:
        raise GuestError(f"code base {hex(runs[0][3])} looks non-PIE")
    return "two runs got different stack, heap, mmap and code bases (PIE)"


def t_getrandom(d):
    term_focus(d)
    m = run_cmd(d, "hardentest getrandom", r"@@GETRANDOM nonblock=(-?\d+) blocking=(-?\d+) nonzero=(\d)")
    blocking, nonzero = int(m.group(2)), m.group(3)
    if blocking != 32 or nonzero != "1":
        raise GuestError(f"getrandom did not fill 32 bytes: {m.group(0)}")
    return f"getrandom returned 32 random bytes (nonblock result {m.group(1)})"


def t_getrandom_unseed(d):
    """getrandom blocks before seeding and never after: the kernel forgets its
    seed (test op) and must reseed from interrupt timing alone."""
    term_focus(d)
    since = d.g.mark()
    d.g.type_text("hardentest unseed\n")
    d.g.wait_for(r"@@TERM aurora:\S*\$ hardentest unseed\s*$", timeout=20, since=since)
    # Mouse motion produces PS/2 interrupts, which feed the pool (like a user
    # moving the mouse); the timer interrupts alone also get there.
    pat = re.compile(r"@@GETRANDOM_UNSEED before_nonblock=(-?\d+)\(([^)]*)\) blocking=(-?\d+) waited_ms=(\d+) "
                     r"after_fails=(\d+) after_1000_ms=(\d+)")
    deadline = time.time() + 300
    m = None
    while time.time() < deadline:
        m = pat.search(d.g.serial(), since)
        if m:
            break
        if "AURORA_PANIC" in d.g.serial()[since:]:
            raise GuestError("panic while waiting for the reseed")
        d.g.mouse_move(5, 0)
        d.g.mouse_move(-5, 0)
        time.sleep(0.2)
    if not m:
        raise GuestError("getrandom never returned after the seed was forgotten")
    nb, nb_err, blocking, waited, fails, after_ms = m.groups()
    if int(nb) != -11:  # raw syscall result: -EAGAIN
        raise GuestError(f"non-blocking getrandom before seeding did not fail with EAGAIN: {m.group(0)}")
    if int(blocking) != 32 or int(waited) < 100:
        raise GuestError(f"blocking getrandom did not wait for the seed: {m.group(0)}")
    if int(fails) != 0:
        raise GuestError(f"{fails} of 1000 calls failed after seeding")
    return (f"before seeding: EAGAIN; blocking call waited {waited} ms for interrupt entropy; "
            f"after: 1000/1000 non-blocking calls succeeded in {after_ms} ms")


def t_close_while_blocked(d):
    """Regression for fuzzer finding F-0.9-1 (use-after-free in local_recv)."""
    term_focus(d)
    m = run_cmd(d, "hardentest closeblock", r"@@CLOSE_WHILE_BLOCKED rounds=(\d+) eof=(\d+)", timeout=60)
    if m.group(2) != m.group(1):
        raise GuestError(f"blocked reader did not see EOF every round: {m.group(0)}")
    return f"{m.group(1)}/{m.group(1)} rounds: fd closed under a blocked reader, no fault, reader saw EOF"


def t_wx(d):
    term_focus(d)
    m = run_cmd(d, "hardentest wx", r"@@WX wx=(\d)\(([^)]+)\) jit=(\d)\(([^)]+)\) mprotect_wx=(\d)\(([^)]+)\)")
    if m.group(1) != "1" or m.group(3) != "1" or m.group(5) != "1":
        raise GuestError(f"W^X not enforced: {m.group(0)}")
    return "PROT_WRITE|PROT_EXEC refused (EACCES), MAP_JIT refused (ENOTSUP), mprotect to W+X refused"


def t_forkbomb(d):
    term_focus(d)
    since = d.g.mark()
    m = run_cmd(d, "forkbomb 200", r"@@FORKBOMB made=(\d+) hit=(\S+) uid=(\d+)", timeout=60)
    made, hit, uid = int(m.group(1)), m.group(2), m.group(3)
    if uid == "0":
        raise GuestError("forkbomb still ran as root")
    if hit != "EAGAIN":
        raise GuestError(f"fork bomb was not stopped by the limit (made {made}, hit {hit})")
    # The desktop must still answer: open Files from the dock and see its window.
    time.sleep(0.5)
    since2 = d.g.mark()
    d.dock_click("Files")
    d.g.wait_for(r"@@WIN_OPEN id=\d+ app=Files", timeout=20, since=since2)
    return f"non-root fork bomb hit EAGAIN after {made} processes; the desktop opened Files afterwards"


def t_oom(d):
    term_focus(d)
    since = d.g.mark()
    # A hog child maps and touches memory until the kernel kills it; the
    # parent must survive and reap it, and the kernel must not panic.
    m = run_cmd(d, "hardentest oom", r"@@OOM child=(\d+) killed=(\S+)(?: sig=(\d+))?", timeout=60)
    text = d.g.serial()[since:]
    if "AURORA_PANIC" in text:
        raise GuestError("kernel panicked under memory pressure")
    kills = re.findall(r"@@OOM_KILL pid=(\d+) name=(\S+) pages=(\d+)", text)
    if m.group(2) == "signal" and m.group(3) == "9" and not kills:
        raise GuestError("child was killed but no @@OOM_KILL marker was logged")
    # The desktop is still alive: the terminal answered the next command.
    run_cmd(d, "uptime", r"@@TERM up \d", timeout=15)
    detail = ("hog killed by signal 9; " if m.group(2) == "signal" else f"mmap refused ({m.group(2)}); ")
    return detail + f"{len(kills)} OOM kill(s) logged, no panic, desktop responsive"


SCENARIOS = [
    ("harden-status", t_status),
    ("harden-selftests", t_selftests),
    ("aslr-differs", t_aslr),
    ("getrandom-fills", t_getrandom),
    ("w-xor-x", t_wx),
    ("getrandom-blocks-until-seeded", t_getrandom_unseed),
    ("regress-F-0.9-1-close-while-blocked", t_close_while_blocked),
    ("forkbomb-limited", t_forkbomb),
    ("oom-no-panic", t_oom),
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
    g = Guest(IMG, memory=args.memory, name="hardening", no_reboot=False, keep_dir=OUT / "hardening", smp=args.smp)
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
                results.append({"test": name, "result": "pass", "detail": detail, "seconds": round(time.time() - t0, 1)})
                print(f"PASS  {name}: {detail}")
            except GuestError as e:
                msg = str(e)
                results.append({"test": name, "result": "fail", "detail": msg.splitlines()[0]})
                print(f"FAIL  {name}: {msg[:1500]}")
                if not g.alive():
                    break
    finally:
        g.stop()
    (OUT / "hardening.json").write_text(json.dumps(results, indent=2))
    failed = [r for r in results if r["result"] != "pass"]
    print(f"hardening: {len(results) - len(failed)}/{len(results)} passed")
    sys.exit(1 if failed or not results else 0)


if __name__ == "__main__":
    main()
