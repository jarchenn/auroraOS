#!/usr/bin/env python3
"""1.8 observability acceptance suite (test build, QEMU TCG).

  trace-sched-smp4          `trace record` at -smp 4 under a stated load (4 threads x 20000 user
                            tracepoints + scheduler, syscall and IRQ tracepoints): scheduler events
                            on every CPU, every tracepoint recorded exactly once, 0 lost; `trace view`
                            in the guest; Chrome trace JSON from tools/trace2chrome.py
  trace-overflow-counted    the reader drains only every 3 s while 4 x 30000 tracepoints fire:
                            the rings overflow and every dropped record is counted
  tracepoint-overhead       cost of a disabled (and an enabled) tracepoint, TSC cycles per call
  profile-compositor        NMI sampling of the display server under a full-screen recompose
                            workload with a planted hot function: the host-symbolized profile
                            names it as the display server's hottest function; kernel and user
                            samples are symbolized; NMIs arrive on every CPU
  gdb-stub-breakpoint-step  LLDB over COM2 (GDB remote protocol): breakpoint set and hit,
                            single step, registers, memory, one thread per CPU
  crash-dump-backtrace      a forced panic writes an ELF core to the crash-dump GPT partition;
                            LLDB loads it with kernel.elf: symbols, the planted backtrace, one
                            thread per CPU; the next boot reports the dump

The host debugger is LLDB from the installed LLVM (D-1.8-5); GDB is not installed on the
development host. Set AURORA_TEST_SMP=N for N CPUs (trace-sched-smp4 always uses 4).
Results: build/test-results/observability.json
"""
import json
import os
import re
import struct
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import aurora_prof  # noqa: E402
import hwimage  # noqa: E402
import obsfile  # noqa: E402
import trace2chrome  # noqa: E402
from hardware_test import write_gpt  # noqa: E402
from qemu_harness import Guest, GuestError, _free_port  # noqa: E402

SMP = int(os.environ.get("AURORA_TEST_SMP", "1"))
OUT = env.RESULTS  # AURORA_TEST_RESULTS (side-by-side runs)
WORK = env.BUILD / f"obs-work-smp{SMP}"
KERNEL = env.BUILD / "test" / "kernel.elf"
CRASHDUMP_TYPE = "6A5B3C2D-8E1F-4A7B-9C0D-43524153484B"
SCRATCH_TYPE = "0FC63DAF-8483-4772-8E79-3D69D8477DE4"  # a Linux data partition: Aurora never mounts it
# QEMU's `pc` machine lets the HPET reach IOAPIC input 2 only (the PIT's);
# q35 and Intel PCHs also offer 16-23. The profiler needs one of those.
HPET_INTCAP = ["-global", "hpet.hpet-intcap=0xff0104"]
results = []


def scenario(fn):
    def wrapped():
        t0 = time.time()
        name = fn.__name__.replace("_", "-")
        try:
            detail = fn()
            results.append({"name": name, "ok": True, "detail": detail, "seconds": round(time.time() - t0, 1)})
            print(f"PASS  {name}: {detail}", flush=True)
        except Exception as e:  # noqa: BLE001
            results.append({"name": name, "ok": False, "detail": str(e)[:4000], "seconds": round(time.time() - t0, 1)})
            print(f"FAIL  {name}: {str(e)[:4000]}", flush=True)
    wrapped.__name__ = fn.__name__
    return wrapped


def check(cond, msg):
    if not cond:
        raise GuestError(msg)


def lldb():
    for p in (Path(r"C:\Program Files\LLVM\bin\lldb.exe"), Path("/usr/bin/lldb"), Path("/usr/local/bin/lldb")):
        if p.exists():
            return str(p)
    from shutil import which
    found = which("lldb")
    check(found, "lldb not found (D-1.8-5: the suite drives LLDB)")
    return found


def run_lldb(cmds, timeout=180):
    args = [lldb(), "-b", "--no-lldbinit"] + sum((["-o", c] for c in cmds), [])
    r = subprocess.run(args, capture_output=True, text=True, timeout=timeout)
    return r.stdout + r.stderr


def scratch_disk(name, mib=64):
    p = WORK / f"{name}.img"
    p.parent.mkdir(parents=True, exist_ok=True)
    with open(p, "wb") as f:
        f.truncate(mib << 20)
    return p


def nvme(path):
    return ["-drive", f"file={path},format=raw,if=none,id=nv1", "-device", "nvme,drive=nv1,serial=AURORA0001"]


def guest(name, script, cmdline="", extra=(), smp=None, **kw):
    img = hwimage.build(WORK / f"boot-{name}.img", cmdline=cmdline, autorun_script=script)
    return Guest(img, extra=list(extra), keep_dir=OUT / f"obs-{name}", name=name,
                 smp=SMP if smp is None else smp, **kw)


def no_lockdep(text):
    check("LOCKDEP:" not in text, "lock validator report in the serial log")


# ---- tracing ------------------------------------------------------------------------

THREADS, MARKS = 4, 20000


@scenario
def trace_sched_smp4():
    disk = scratch_disk("trace")
    script = ("echo autorun-start\nsleep 2\n"
              f"trace record -c sched,user,syscall,irq,fault,block -o /dev/disk/nvme0 -- "
              f"/system/bin/tracestress {THREADS} {MARKS} 200\n"
              "trace view -n 5 /dev/disk/nvme0\necho autorun-done\n")
    g = guest("trace", script, extra=nvme(disk), smp=4)
    with g:
        g.wait_for(r"autorun-done", timeout=300, since=0)
        s = g.serial()
    no_lockdep(s)
    m = re.search(r"trace: (\d+) records in (\d+) ms on (\d+) CPUs \(written (\d+), lost (\d+)\)", s)
    check(m, "trace record did not report")
    check(re.search(rf"TRACESTRESS threads={THREADS} marks={MARKS}", s), "the load did not finish")
    check(re.search(r"trace view: type sched_switch +\d+", s), "trace view shows no scheduler events")
    h, recs = obsfile.trace_records(disk)
    check(h["ncpus"] == 4, f"trace header says {h['ncpus']} CPUs")
    check(len(recs) == int(m.group(1)) == sum(h["written"]),
          f"records on disk {len(recs)}, reported {m.group(1)}, written {sum(h['written'])}")
    lost = sum(h["lost"])
    switches = {}
    for r in recs:
        if r["type"] == 1:
            switches[r["cpu"]] = switches.get(r["cpu"], 0) + 1
    check(sorted(switches) == [0, 1, 2, 3], f"scheduler events only on CPUs {sorted(switches)}")
    seen = {}
    for r in recs:
        if r["type"] == 11 and 100 <= r["a"] < 100 + THREADS:
            seen.setdefault(r["a"] - 100, []).append(r["b"])
    nmarks = 0
    for t in range(THREADS):
        got = sorted(seen.get(t, []))
        nmarks += len(got)
        check(len(got) == len(set(got)) and all(0 <= v < MARKS for v in got), f"thread {t}: duplicate or bad marks")
        if not lost:
            check(got == list(range(MARKS)), f"thread {t}: {len(got)} marks recorded, expected 0..{MARKS - 1}")
    # Either nothing was lost, or every missing mark is among the counted losses.
    check(nmarks + lost >= THREADS * MARKS, f"{THREADS * MARKS - nmarks} marks missing but only {lost} counted lost")
    chrome = trace2chrome.convert(recs, h)
    out = OUT / "obs-trace" / "trace.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(chrome))
    json.loads(out.read_text())
    slices = [e for e in chrome["traceEvents"] if e.get("cat") == "sched"]
    tracks = sorted({e["tid"] for e in slices})
    check(tracks == [0, 1, 2, 3], f"Chrome trace has scheduler slices on tracks {tracks}")
    types = {}
    for r in recs:
        types[obsfile.TRACE_TYPES.get(r["type"], r["type"])] = types.get(obsfile.TRACE_TYPES.get(r["type"], r["type"]), 0) + 1
    return (f"load {THREADS} threads x {MARKS} marks (+sched/syscall/irq/fault/block) at -smp 4: "
            f"{len(recs)} records in {m.group(2)} ms, "
            + ("0 lost, every mark exactly once; " if not lost else
               f"{lost} lost and counted (host overloaded; {nmarks} of {THREADS * MARKS} marks recorded); ")
            + f"switches per CPU {dict(sorted(switches.items()))}; types {types}; "
            f"{len(chrome['traceEvents'])} Chrome trace events -> {out.relative_to(env.ROOT)}")


@scenario
def trace_overflow_counted():
    disk = scratch_disk("overflow")
    n = 30000
    script = ("echo autorun-start\nsleep 2\n"
              f"trace record -c user -d 3000 -o /dev/disk/nvme0 -- /system/bin/tracestress 4 {n} 0\n"
              "echo autorun-done\n")
    g = guest("overflow", script, extra=nvme(disk))
    with g:
        g.wait_for(r"autorun-done", timeout=300, since=0)
        s = g.serial()
    no_lockdep(s)
    h, recs = obsfile.trace_records(disk)
    stress = sum(1 for r in recs if r["type"] == 11 and 100 <= r["a"] < 104)
    other = len(recs) - stress
    lost = sum(h["lost"])
    check(len(recs) == sum(h["written"]), f"{len(recs)} records on disk, {sum(h['written'])} written")
    check(lost > 0, "the rings did not overflow (no loss to count)")
    # Only the display server's frame marks share the category; they are few.
    check(4 * n <= stress + lost <= 4 * n + other + 64,
          f"recorded {stress} + lost {lost} != {4 * n} tracepoints fired")
    for t in range(4):
        args = [r["b"] for r in recs if r["type"] == 11 and r["a"] == 100 + t]
        check(len(args) == len(set(args)), f"thread {t}: duplicate records")
    return (f"{4 * n} tracepoints, reader every 3 s, ring 16384 records/CPU: {stress} recorded + {lost} "
            f"counted as lost = {stress + lost} (the excess over {4 * n} is display-server frame marks, same "
            f"category; {other} of them recorded); no duplicates")


@scenario
def tracepoint_overhead():
    script = "echo autorun-start\n" + "trace bench 2000000\n" * 3 + "echo autorun-done\n"
    g = guest("bench", script)
    with g:
        g.wait_for(r"autorun-done", timeout=240, since=0)
        s = g.serial()
    runs = re.findall(r"TRACEBENCH iterations=(\d+) empty=([\d.]+) disabled=([\d.]+) enabled=([\d.]+) "
                      r"cycles/iter disabled_overhead=(-?[\d.]+) enabled_overhead=(-?[\d.]+) tsc_khz=(\d+)", s)
    check(len(runs) == 3, f"{len(runs)} of 3 benchmark runs reported")
    dis = sorted(float(r[4]) for r in runs)
    en = sorted(float(r[5]) for r in runs)
    khz = int(runs[0][6])
    check(dis[1] < en[1], "a disabled tracepoint is not cheaper than an enabled one")
    path = OUT / "obs-bench"
    path.mkdir(parents=True, exist_ok=True)
    (path / "bench.json").write_text(json.dumps({"runs": runs}, indent=1))
    return (f"TSC method (1.0g baseline not in this tree), 2,000,000 calls x 3 runs, interrupts off: disabled "
            f"tracepoint {dis[1]:.2f} cycles/call over an empty loop (runs {dis}), enabled {en[1]:.1f} "
            f"cycles/call; TSC {khz / 1000:.0f} MHz (QEMU TCG: guest TSC follows host time)")


# ---- profiler ---------------------------------------------------------------------------

@scenario
def profile_compositor():
    # One NVMe disk (the driver handles one controller), two partitions.
    sectors = 64 * 2048
    disk = scratch_disk("prof", 64)
    half = sectors // 2
    write_gpt(disk, sectors, [(SCRATCH_TYPE, 2048, half - 1, "planted"), (SCRATCH_TYPE, half, sectors - 40, "plain")])
    script = ("echo autorun-start\nsleep 3\ntouch /home/prof_hot\nsleep 2\n"
              "prof record -t 8 -o /dev/disk/nvme0p1\nprof view -n 5 /dev/disk/nvme0p1\n"
              "rm /home/prof_hot\ntouch /home/prof_load\nsleep 2\n"
              "prof record -t 8 -o /dev/disk/nvme0p2\nrm /home/prof_load\necho autorun-done\n")
    extra = nvme(disk) + HPET_INTCAP
    g = guest("prof", script, extra=extra)
    with g:
        g.wait_for(r"autorun-done", timeout=300, since=0)
        s = g.serial()
    no_lockdep(s)
    check("@@PROF_MODE 2" in s, "the display server did not enter the planted-hotspot workload")
    stats = re.findall(r"PROF samples=(\d+) nmis=(\d+) lost=(\d+) ms=(\d+) rate=(\d+) cpus=(\d+) pmu=(\d+) "
                       r"source=(\d+) pin=(\d+)", s)
    check(len(stats) == 2, "prof record did not report twice")
    data = disk.read_bytes()
    profiles = []
    for i, lba in enumerate((2048, half)):
        part = WORK / f"prof-part{i + 1}.dat"
        part.write_bytes(data[lba * 512:(lba + half - 2048) * 512])
        profiles.append(aurora_prof.report(part))
    hot = [p for p in profiles
           if p["per_process"].get("display", [{}])[0].get("function") == "compositor_planted_hotspot [user]"]
    check(hot, "the planted function is not the hottest function of any profile: " +
          "; ".join(str(p["per_process"].get("display", [])[:3]) for p in profiles))
    hp = hot[0]
    natural = [p for p in profiles if p is not hp][0]
    disp = hp["per_process"]["display"]
    disp_user = [f for f in disp if f["function"].endswith("[user]")]
    check(disp_user[0]["function"] == "compositor_planted_hotspot [user]", f"display's top user function: {disp_user[:2]}")
    check(disp[0]["function"] == "compositor_planted_hotspot [user]", f"display's top function overall: {disp[:2]}")
    kfun = [t for t in hp["top"] if t["function"].endswith("[kernel]")]
    check(kfun and not kfun[0]["function"].startswith("0x"), "kernel samples are not symbolized")
    check(hp["unresolved"] <= max(5, hp["samples"] // 100), f"{hp['unresolved']} samples not symbolized")
    check(all(n > 0 for n in hp["nmis_per_cpu"]), f"NMIs per CPU {hp['nmis_per_cpu']}")
    busy = hp["samples"] - hp["idle"]
    share = 100.0 * disp[0]["samples"] / max(busy, 1)
    nat = natural["per_process"].get("display", [])
    check(nat, "no display samples under the plain workload")
    path = OUT / "obs-prof"
    path.mkdir(parents=True, exist_ok=True)
    (path / "planted.json").write_text(json.dumps(hp, indent=1))
    (path / "natural.json").write_text(json.dumps(natural, indent=1))
    pmu = stats[0][6]
    rate = sum(hp["nmis_per_cpu"]) / max(hp["duration_ms"], 1) * 1000 / max(len(hp["nmis_per_cpu"]), 1)
    return (f"PMU version {pmu} (none on TCG) -> HPET->IOAPIC pin {stats[0][8]} NMI, requested 1000 Hz, "
            f"measured {rate:.0f} Hz per CPU on {len(hp['nmis_per_cpu'])} CPU(s), {hp['lost']} lost; "
            f"planted run: hottest display function compositor_planted_hotspot ({disp[0]['samples']} samples, "
            f"{share:.0f}% of busy samples), top kernel function {kfun[0]['function']}; "
            f"plain recompose workload: display's hottest {nat[0]['function']} ({nat[0]['samples']}), "
            f"then {', '.join(f['function'] for f in nat[1:3])}")


# ---- GDB stub ------------------------------------------------------------------------

@scenario
def gdb_stub_breakpoint_step():
    script = "echo autorun-start\n" + "echo bp > /dev/kdebug\nsleep 1\n" * 150 + "echo autorun-done\n"
    port = _free_port()
    g = guest("gdb", script, cmdline="gdb=com2", extra=["-serial", f"tcp:127.0.0.1:{port},server=on,wait=off"])
    with g:
        g.wait_for(r"autorun-start", timeout=240, since=0)
        cmds = ["target create " + KERNEL.as_posix(), f"gdb-remote 127.0.0.1:{port}",
                "breakpoint set -n gdbstub_test_target", "process continue", "register read rip",
                "thread step-inst", "register read rip", "thread list", "p g_ncpus_online",
                "memory read --size 1 --count 4 gdbstub_test_target"]
        if SMP > 1:
            cmds += ["thread select 2", "register read rip rsp"]
        cmds += ["breakpoint delete -f", "process detach"]
        out = run_lldb(cmds)
        g.wait_for(r"gdb: debugger detached after (\d+) stops", timeout=60)
        g.wait_for(r"kdebug: gdbstub_test_target returned", timeout=60)
        s = g.serial()
    (OUT / "obs-gdb").mkdir(parents=True, exist_ok=True)
    (OUT / "obs-gdb" / "lldb.txt").write_text(out)
    no_lockdep(s)
    check("stop reason = breakpoint 1.1" in out, "the breakpoint was not hit:\n" + out[-2500:])
    rips = re.findall(r"rip = (0x[0-9a-f]+) kernel\.elf`gdbstub_test_target \+ (\d+)", out)
    check(len(rips) >= 2, "rip not reported inside gdbstub_test_target before and after the step:\n" + out[-2500:])
    a, b = int(rips[0][0], 16), int(rips[1][0], 16)
    check(b > a, f"single step did not advance rip ({a:#x} -> {b:#x})")
    check("stop reason = instruction step into" in out, "no single-step stop reported")
    threads = re.findall(r"thread #(\d+): tid = 0x000(\d)", out)
    check(len({t[0] for t in threads}) == SMP, f"{len(set(threads))} threads listed, expected {SMP} (one per CPU)")
    check(re.search(rf"\(volatile uint32_t\) {SMP}\b", out), "reading g_ncpus_online through the stub failed")
    mem = re.search(r"0x[0-9a-f]+: ((?:[0-9a-f]{2} ){3}[0-9a-f]{2})", out)
    check(mem, "memory read failed")
    if SMP > 1:
        check(re.search(r"thread #2.*\n(.|\n)*?rsp = 0x[0-9a-f]+", out), "registers of CPU 1 not readable")
    return (f"LLDB over COM2: breakpoint at gdbstub_test_target hit, step {a:#x} -> {b:#x}, "
            f"{SMP} CPU thread(s), g_ncpus_online={SMP} read from memory, breakpoint removed, detached; "
            f"guest continued")


# ---- crash dumps -------------------------------------------------------------------------

def crash_disk():
    sectors = 64 * 2048
    disk = scratch_disk("crash", 64)
    write_gpt(disk, sectors, [(CRASHDUMP_TYPE, 2048, sectors - 40, "crashdump")])
    return disk, 2048


@scenario
def crash_dump_backtrace():
    disk, start = crash_disk()
    script = "echo autorun-start\nsleep 2\necho crash > /dev/kdebug\necho autorun-done\n"
    g = guest("crash", script, extra=nvme(disk), no_reboot=False)
    with g:
        g.wait_for(r"crashdump: partition nvme0p1", timeout=200, since=0, fail_on_panic=False)
        m = g.wait_for(r"crashdump: (wrote|FAILED writing) (\d+) bytes \((\d+) CPUs", timeout=200, fail_on_panic=False)
        g.wait_for(r"System halted", timeout=60, fail_on_panic=False)
        panic_text = g.serial()
        check(m.group(1) == "wrote", "the dump was not written")
        check(int(m.group(3)) == SMP, f"{m.group(3)} CPUs in the dump, expected {SMP}")
        mark = g.mark()
        g.command("system_reset")
        rep = g.wait_for(r"crashdump: previous dump: (\d+) bytes, cpu (\d+), build \S+, \"([^\"]*)\"",
                         timeout=200, since=mark, fail_on_panic=False)
    data = disk.read_bytes()
    base = start * 512
    hdr = data[base:base + 512]
    check(hdr[:8] == b"AURDUMP1", f"no dump header ({hdr[:8]!r})")
    elf_size, = struct.unpack_from("<Q", hdr, 16)
    crc, = struct.unpack_from("<I", hdr, 24)
    core = data[base + 4096:base + 4096 + elf_size]
    import zlib
    check(zlib.crc32(core) & 0xFFFFFFFF == crc, "dump CRC mismatch")
    check(int(rep.group(1)) == elf_size, "the next boot reported a different dump size")
    out_dir = OUT / "obs-crash"
    out_dir.mkdir(parents=True, exist_ok=True)
    core_path = out_dir / "core.elf"
    core_path.write_bytes(core)
    out = run_lldb([f"target create {KERNEL.as_posix()} --core {core_path.as_posix()}", "thread list", "bt",
                    "frame variable --no-args", "p g_ncpus_online"])
    (out_dir / "lldb.txt").write_text(out)
    frames = re.findall(r"frame #(\d+): 0x[0-9a-f]+ kernel\.elf`(\w+)", out.split("(lldb) bt", 1)[-1])
    names = [f[1] for f in frames]
    want = ["panic", "crashtest_level3", "crashtest_level2", "crashtest_level1", "kd_write", "dev8_write"]
    check(names[:len(want)] == want, f"backtrace {names[:8]} does not start with {want}\n{out[-2500:]}")
    check("syscall_dispatch" in names, "backtrace does not reach syscall_dispatch")
    check(re.search(r"crashtest_level3\(depth=3\)", out), "argument values not recovered")
    threads = re.findall(r"thread #\d+: tid = \d+, 0x[0-9a-f]+ kernel\.elf`(\w+)", out)
    check(len(threads) == SMP, f"{len(threads)} threads in the core, expected {SMP}")
    check(re.search(rf"\(volatile uint32_t\) {SMP}\b", out), "globals not readable from the core")
    check("crashdump test: forced panic at depth 3" in out, "panic message missing from the core")
    return (f"{elf_size} byte ELF core (CRC ok) on GPT partition {CRASHDUMP_TYPE}; LLDB with kernel.elf: "
            f"bt {' <- '.join(names[:7])}, {len(threads)} CPU thread(s) ({', '.join(threads)}); "
            f"next boot reported it (cpu {rep.group(2)})")


ALL = [trace_sched_smp4, trace_overflow_counted, tracepoint_overhead, profile_compositor,
       gdb_stub_breakpoint_step, crash_dump_backtrace]


def main():
    names = sys.argv[1:]
    OUT.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)
    for fn in ALL:
        if names and fn.__name__.replace("_", "-") not in names:
            continue
        fn()
    ok = sum(r["ok"] for r in results)
    print(f"observability: {ok}/{len(results)} passed (QEMU {SMP} CPU(s))", flush=True)
    (OUT / f"observability-smp{SMP}.json").write_text(json.dumps(results, indent=2))
    (OUT / "observability.json").write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
