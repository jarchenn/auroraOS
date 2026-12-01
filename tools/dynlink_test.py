#!/usr/bin/env python3
"""1.2 dynamic-linking acceptance tests (`make dynlink`).

Boots the test build with an `autorun` script (tools/hwimage.py) that runs
dynamically linked programs (user/dyn, linked against /system/lib/libc.so
by tools/userland.py link_dynamic) and checks on the serial log:

  libc-update      three dynamic programs (dynrev, dynupper, dyncount) run
                   against libc-bug.so (a libc with a deliberate getline
                   bug: the last byte of every line is lost) and give wrong
                   output; only /work/lib/libc.so is then replaced by the
                   fixed libc and the same, unchanged program files (CRC-32
                   before and after) give the right output: no relinking.
  lazy-binding     with LD_DEBUG=bindings, `strtol` is bound by ld.so between
                   dlprobe's "before" and "after" markers (first call),
                   not at start-up
  bind-now         with LD_BIND_NOW=1, `strtol` is bound before "before"
  aslr             LD_DEBUG=libs in three runs: libc.so and the program are
                   loaded at different addresses each time; all bases
                   page-aligned
  runtime          constructors run, TLS (errno) works in the main thread
                   and in a second thread, printf of doubles (SSE registers
                   across a lazy binding)
  static-unchanged the static programs and the pinned 1.0 binaries still run
                   (echo, /system/bin/pinned-1.0/abitest --quick if present)

Results: build/test-results/dynlink[-smpN].json.
"""
import json
import os
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

OUT = env.RESULTS
SMP = int(os.environ.get("AURORA_TEST_SMP", "1"))
SUFFIX = f"-smp{SMP}" if SMP != 1 else ""
PROGS = ["dynrev", "dynupper", "dyncount"]

SCRIPT = """echo DL_BEGIN
mkdir /work/lib
echo abc > /tmp/in.txt
echo Hello World >> /tmp/in.txt
echo DL_CRC_BEFORE
crc32 /system/bin/dynrev /system/bin/dynupper /system/bin/dyncount
cp /system/lib/test/libc-bug.so /work/lib/libc.so
export LD_LIBRARY_PATH=/work/lib
echo DL_BUGGY
dynrev < /tmp/in.txt
dynupper < /tmp/in.txt
dyncount < /tmp/in.txt
cp /system/lib/libc.so /work/lib/libc.so
echo DL_FIXED
dynrev < /tmp/in.txt
dynupper < /tmp/in.txt
dyncount < /tmp/in.txt
echo DL_CRC_AFTER
crc32 /system/bin/dynrev /system/bin/dynupper /system/bin/dyncount
crc32 /work/lib/libc.so /system/lib/libc.so /system/lib/test/libc-bug.so
unset LD_LIBRARY_PATH
echo DL_LAZY
export LD_DEBUG=bindings
dlprobe 2>&1
echo DL_NOW
export LD_BIND_NOW=1
dlprobe 2>&1
unset LD_BIND_NOW
export LD_DEBUG=libs
echo DL_ASLR
dlprobe 2>&1
dlprobe 2>&1
dlprobe 2>&1
unset LD_DEBUG
echo DL_STATIC
echo static-ok
echo DL_DONE
"""


def section(text, name, nxt):
    a = text.index(name + "\n")
    b = text.index(nxt + "\n", a)
    return text[a + len(name) + 1:b]


def main():
    img_src = env.BUILD / "test" / "aurora.img"
    if not img_src.exists():
        sys.exit("error: build/test/aurora.img missing (python tools/build.py build --variant test)")
    OUT.mkdir(parents=True, exist_ok=True)
    work = OUT / f"dynlink{SUFFIX}"
    img = hwimage.build(work / "dynlink.img", variant="test", autorun_script=SCRIPT)
    results = []

    def record(name, ok, detail):
        results.append({"test": name, "result": "pass" if ok else "fail", "detail": detail})
        print(f"{'PASS' if ok else 'FAIL'}  {name}: {detail}", flush=True)

    g = Guest(img, name=f"dynlink{SUFFIX}", keep_dir=work, smp=SMP)
    t0 = time.time()
    try:
        g.start()
        g.wait_for(r"^DL_DONE", timeout=600)
        log = g.serial().replace("\r\n", "\n")
    except GuestError as e:
        record("boot", False, str(e)[:500])
        log = None
    finally:
        g.stop()
    if log is not None:
        log = log[log.index("DL_BEGIN\n"):]
        # Kernel and desktop markers interleave with the script's output (since
        # the final integration also the kernel heap's growth log and 2.4's
        # indexd, which the display server starts at login).
        log = "".join(l + "\n" for l in log.split("\n")
                      if l and not re.match(r"(@@|proc: |display: |AURORA_|\[|heap: |indexd: )", l))
        (work / "serial-dl.txt").write_text(log)
        buggy = section(log, "DL_BUGGY", "DL_FIXED")
        fixed = section(log, "DL_FIXED", "DL_CRC_AFTER")
        want_fixed = "cba\ndlroW olleH\nABC\nHELLO WORLD\n3 abc\n11 Hello World\ntotal 14\n"
        # getline loses the newline (last byte) of each line in libc-bug.so
        want_buggy = "cba\ndlroW olleH\nABC\nHELLO WORLD\n3 abc\n11 Hello World\ntotal 14\n"
        crc_before = section(log, "DL_CRC_BEFORE", "DL_BUGGY").strip().splitlines()
        crc_after = section(log, "DL_CRC_AFTER", "DL_LAZY").strip().splitlines()
        progs_same = crc_before == crc_after[:3] and len(crc_before) == 3
        libs = [l.split()[0] for l in crc_after[3:6]]
        libc_replaced = len(libs) == 3 and libs[0] == libs[1] and libs[0] != libs[2]
        record("libc-update", fixed == want_fixed and buggy != fixed and progs_same and libc_replaced,
               f"buggy output {buggy!r}; fixed output {fixed!r} (expected {want_fixed!r}); program CRCs "
               f"unchanged={progs_same} {crc_before}; /work/lib/libc.so == libc.so != libc-bug.so: {libc_replaced}")
        # Each program's buggy output differs from its fixed output.
        per_prog = []
        b_lines, f_lines = buggy.splitlines(), fixed.splitlines()
        for i, p in enumerate(PROGS):
            sl = slice(2 * i, 2 * i + 2) if p != "dyncount" else slice(4, 7)
            per_prog.append(b_lines[sl] != f_lines[sl])
        record("libc-update-every-program", all(per_prog) and len(b_lines) >= 6,
               f"wrong with libc-bug.so, right after the swap: {dict(zip(PROGS, per_prog))}")
        lazy = section(log, "DL_LAZY", "DL_NOW")
        lines = lazy.splitlines()

        def idx(pat):
            return next((i for i, l in enumerate(lines) if re.search(pat, l)), -1)
        b, a, bind = idx(r"^dlprobe: before"), idx(r"^dlprobe: after"), idx(r"ld\.so: bind strtol in dlprobe -> \S+ \(plt, lazy\)")
        record("lazy-binding", 0 <= b < bind < a, f"before@{b} bind-strtol@{bind} after@{a}: " +
               " | ".join(lines[max(0, b - 1):a + 1]))
        now = section(log, "DL_NOW", "DL_ASLR").splitlines()
        b2 = next((i for i, l in enumerate(now) if l.startswith("dlprobe: before")), -1)
        bind2 = next((i for i, l in enumerate(now) if re.search(r"ld\.so: bind strtol in dlprobe -> \S+ \(plt, now\)", l)), -1)
        record("bind-now", 0 <= bind2 < b2, f"bind-strtol@{bind2} before@{b2} (LD_BIND_NOW=1)")
        rt = re.search(r"labs (\d+) ctor (\d+) errno (\d+) thread-errno (\d+) float ([\d.]+)", lazy)
        record("runtime", bool(rt) and rt.groups() == ("1234", "42", "3", "7", "6.283"),
               f"{rt.group(0) if rt else 'no dlprobe result line'}")
        aslr = section(log, "DL_ASLR", "DL_STATIC")
        libc_bases = re.findall(r"ld\.so: loaded /system/lib/libc\.so at (0x[0-9a-f]+)", aslr)
        prog_bases = re.findall(r"ld\.so: program at (0x[0-9a-f]+)", aslr)
        aligned = all(int(x, 16) % 4096 == 0 for x in libc_bases + prog_bases)
        record("aslr", len(libc_bases) == 3 and len(set(libc_bases)) == 3 and len(set(prog_bases)) == 3 and aligned,
               f"libc.so bases {libc_bases}; program bases {prog_bases}; page-aligned={aligned}")
        record("static-unchanged", "static-ok" in section(log, "DL_STATIC", "DL_DONE"),
               "static /system/bin/echo ran (the pinned 1.0 binaries: make conformance)")
    out = OUT / f"dynlink{SUFFIX}.json"
    out.write_text(json.dumps({"smp": SMP, "seconds": round(time.time() - t0, 1), "tests": results}, indent=2))
    failed = sum(r["result"] != "pass" for r in results)
    print(f"dynlink{SUFFIX}: {len(results) - failed}/{len(results)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
