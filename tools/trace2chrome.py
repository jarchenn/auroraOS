#!/usr/bin/env python3
"""Converts a 1.8 trace (user/bin/trace.c container) to the Chrome Trace
Event JSON format, which chrome://tracing and ui.perfetto.dev open.

    python tools/trace2chrome.py TRACE OUT.json

Layout: one track per CPU (process "Aurora CPUs", thread "CPU n") with a
complete event per scheduled task (from sched_switch to the next switch
on that CPU), IRQ handlers nested inside it, system calls that entered
and left on the same CPU without a switch in between, and instant events
for page faults, block I/O, network frames, wakeups and user marks. The
display server's frame marks become "frame" slices on a track of its
own process."""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import obsfile  # noqa: E402

CPU_PID = 0


def convert(recs, h):
    hz = h["tsc_hz"] or 1
    t0 = min((r["tsc"] for r in recs), default=0)

    def us(tsc):
        return (tsc - t0) * 1e6 / hz

    ev = [{"ph": "M", "pid": CPU_PID, "name": "process_name", "args": {"name": "Aurora CPUs"}}]
    for c in range(h["ncpus"]):
        ev.append({"ph": "M", "pid": CPU_PID, "tid": c, "name": "thread_name", "args": {"name": f"CPU {c}"}})
    by_cpu = {}
    for r in sorted(recs, key=lambda r: (r["cpu"], r["tsc"])):
        by_cpu.setdefault(r["cpu"], []).append(r)
    end_all = max((r["tsc"] for r in recs), default=t0)
    frame_open = {}
    for cpu, rs in by_cpu.items():
        running = None   # (start tsc, name, tid, pid)
        irq_stack = []
        sys_open = {}
        for r in rs:
            t, typ = r["tsc"], r["type"]
            name = obsfile.TRACE_TYPES.get(typ, str(typ))
            if typ == 1:  # sched_switch
                nxt_tid = r["a"] >> 32
                nxt = r["b"].to_bytes(8, "little").split(b"\0")[0].decode(errors="replace") or "?"
                if running:
                    s, n, tid, pid = running
                    ev.append({"ph": "X", "pid": CPU_PID, "tid": cpu, "ts": us(s), "dur": max(us(t) - us(s), 0.001),
                               "name": n, "cat": "sched", "args": {"tid": tid, "pid": pid}})
                running = (t, nxt, nxt_tid, r["pid"])
                sys_open.clear()  # a system call that blocked does not end on this track
            elif typ == 5:
                irq_stack.append((t, r["a"]))
            elif typ == 6:
                if irq_stack:
                    s, vec = irq_stack.pop()
                    ev.append({"ph": "X", "pid": CPU_PID, "tid": cpu, "ts": us(s), "dur": max(us(t) - us(s), 0.001),
                               "name": f"irq 0x{vec:x}", "cat": "irq"})
            elif typ == 3:
                sys_open[r["pid"]] = (t, r["a"])
            elif typ == 4:
                o = sys_open.pop(r["pid"], None)
                if o and o[1] == r["a"]:
                    ev.append({"ph": "X", "pid": CPU_PID, "tid": cpu, "ts": us(o[0]), "dur": max(us(t) - us(o[0]), 0.001),
                               "name": f"syscall {r['a']}", "cat": "syscall",
                               "args": {"pid": r["pid"], "result": r["b"] - (1 << 64) if r["b"] >> 63 else r["b"]}})
            elif typ == 11 and r["a"] in (1, 2):  # display server frame begin / end
                if r["a"] == 1:
                    frame_open[r["pid"]] = t
                elif r["pid"] in frame_open:
                    s = frame_open.pop(r["pid"])
                    ev.append({"ph": "X", "pid": 1000 + r["pid"], "tid": 0, "ts": us(s), "dur": max(us(t) - us(s), 0.001),
                               "name": "frame", "cat": "compositor", "args": {"pixels": r["b"]}})
            else:
                args = {"pid": r["pid"], "a": r["a"], "b": r["b"]}
                ev.append({"ph": "i", "s": "t", "pid": CPU_PID, "tid": cpu, "ts": us(t), "name": name,
                           "cat": name, "args": args})
        if running:
            s, n, tid, pid = running
            ev.append({"ph": "X", "pid": CPU_PID, "tid": cpu, "ts": us(s), "dur": max(us(end_all) - us(s), 0.001),
                       "name": n, "cat": "sched", "args": {"tid": tid, "pid": pid}})
    for pid in {e["pid"] for e in ev if e.get("cat") == "compositor"}:
        ev.append({"ph": "M", "pid": pid, "name": "process_name", "args": {"name": f"display (pid {pid - 1000})"}})
    return {"traceEvents": ev, "displayTimeUnit": "ns",
            "otherData": {"source": "Aurora OS 1.8 trace", "records": len(recs), "lost": sum(h["lost"]),
                          "ncpus": h["ncpus"], "tsc_hz": h["tsc_hz"]}}


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    h, recs = obsfile.trace_records(sys.argv[1])
    out = convert(recs, h)
    Path(sys.argv[2]).write_text(json.dumps(out))
    n = len(out["traceEvents"])
    print(f"{len(recs)} records -> {n} trace events in {sys.argv[2]} ({sum(h['lost'])} records lost in the guest)")


if __name__ == "__main__":
    main()
