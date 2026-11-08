#!/usr/bin/env python3
"""1.0g performance baseline (QEMU).

    python tools/perf_test.py [--runs 5] [--smp 1] [--variant release]

Every run is a fresh QEMU (TCG, `pc` machine, 256 MiB, pinned OVMF):

  boot      the shipped image (build/<variant>/aurora.img, Limine menu
            timeout included): host wall time from starting QEMU to
            "AURORA_MILESTONE serial" (firmware + bootloader) and to
            "AURORA_DESKTOP_READY" (the display server's first frame).
  bench     an image with the same kernel and initramfs plus an autorun
            script (tools/hwimage.py) that runs user/bin/bench once the
            desktop is up, with a blank 32 MiB data disk (PFS /home) and
            slirp networking:
              syscall   getppid() round trip
              ctxsw     pipe ping-pong between two processes (2 switches per round)
              yield     sched_yield() between two processes
              file      24 x 64 KiB files on PFS: write+fsync each, then read back (1.5 MiB:
                        /home holds at most 2 MiB, kept in memory, so reads come from RAM)
              tcp       4 MiB guest -> host sink, 4 MiB host -> guest (through slirp)
              frames    120 full-screen compositor frames (SIGUSR2 to the display server)
              cursor    frames while the harness moves the mouse for 5 s

Reported per metric: median, min and max over the runs, and the spread
(max - min) / median. Results: build/test-results/perf.json.

These numbers describe QEMU's software emulation (TCG) on the host that ran
them, not any real machine; they are baselines for regression tracking.
"""
import argparse
import json
import platform
import re
import socket
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

OUT = env.RESULTS  # AURORA_TEST_RESULTS (side-by-side runs)
WORK = env.BUILD / "perf"
TCP_BYTES = 4 * 1024 * 1024


class Servers:
    """Host-side TCP sink (guest uploads) and source (guest downloads)."""

    def __init__(self):
        self.sink = socket.create_server(("127.0.0.1", 0))
        self.source = socket.create_server(("127.0.0.1", 0))
        self.log = []
        for srv, fn in ((self.sink, self._sink), (self.source, self._source)):
            threading.Thread(target=self._serve, args=(srv, fn), daemon=True).start()

    @property
    def ports(self):
        return self.sink.getsockname()[1], self.source.getsockname()[1]

    def _serve(self, srv, fn):
        while True:
            try:
                c, _ = srv.accept()
            except OSError:
                return
            threading.Thread(target=fn, args=(c,), daemon=True).start()

    def _sink(self, c):
        got, t0 = 0, None
        with c:
            while got < TCP_BYTES:
                d = c.recv(65536)
                if not d:
                    break
                t0 = t0 or time.perf_counter()
                got += len(d)
            if got >= TCP_BYTES:
                c.sendall(b"OK")
            self.log.append(("sink", got, time.perf_counter() - (t0 or time.perf_counter())))

    def _source(self, c):
        with c:
            if c.recv(1) != b"G":
                return
            data = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(65536))
            sent, t0 = 0, time.perf_counter()
            while sent < TCP_BYTES:
                n = min(len(data), TCP_BYTES - sent)
                c.sendall(data[:n])
                sent += n
            # Keep the connection open until the guest closes it.
            c.settimeout(60)
            try:
                c.recv(1)
            except OSError:
                pass
            self.log.append(("source", sent, time.perf_counter() - t0))

    def close(self):
        self.sink.close()
        self.source.close()


class HostLoad:
    """Samples the host's total CPU load every 5 s while the runs go on
    (Windows: typeperf). Other work on the host slows QEMU down, so the
    load is part of the result."""

    def __init__(self):
        self.samples = []
        self.proc = None
        if env.IS_WINDOWS:
            try:
                self.proc = subprocess.Popen(["typeperf", r"\Processor(_Total)\% Processor Time", "-si", "5"],
                                             stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
                threading.Thread(target=self._read, daemon=True).start()
            except OSError:
                self.proc = None

    def _read(self):
        for line in self.proc.stdout:
            m = re.match(r'^"[^"]+","([0-9.]+)"', line.strip())
            if m:
                self.samples.append(float(m.group(1)))

    def stop(self):
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()

    def summary(self):
        if not self.samples:
            return None
        return {"median": statistics.median(self.samples), "min": min(self.samples), "max": max(self.samples),
                "samples": len(self.samples)}


def wait_serial(g, pattern, timeout, since=0):
    """Polls the serial log every 10 ms; returns (match, host time)."""
    rx = re.compile(pattern, re.M)
    deadline = time.perf_counter() + timeout
    while time.perf_counter() < deadline:
        text = g.serial()
        m = rx.search(text, since)
        if m:
            return m, time.perf_counter()
        if "AURORA_PANIC" in text:
            raise GuestError("guest panicked:\n" + text[text.find("AURORA_PANIC") - 20:][:2000])
        if not g.alive():
            raise GuestError(f"QEMU exited while waiting for {pattern!r}\n{text[-2000:]}")
        time.sleep(0.01)
    raise GuestError(f"timeout waiting for {pattern!r}\n{g.serial()[-2000:]}")


def boot_run(image, smp, i):
    g = Guest(image, name=f"perf-boot{i}", keep_dir=OUT / f"perf-boot{i}", smp=smp)
    t0 = time.perf_counter()
    try:
        g.start()
        _, t_serial = wait_serial(g, r"AURORA_MILESTONE serial", 120)
        _, t_desk = wait_serial(g, r"AURORA_DESKTOP_READY", 180)
    finally:
        g.stop()
    return {"boot_to_kernel_s": t_serial - t0, "boot_to_desktop_s": t_desk - t0, "kernel_to_desktop_s": t_desk - t_serial}


SCRIPT = """echo PERF_BEGIN
bench settle net
bench tscmark begin
bench calib
bench syscall
bench ctxsw
bench yield
bench file /home 24 65536
bench tcp 10.0.2.2 {sink} {nbytes}
bench tcprecv 10.0.2.2 {source} {nbytes}
bench frames
sleep 15
bench framedump
echo PERF_CURSOR_START
sleep 7
bench framedump
bench tscmark end
echo PERF_DONE
"""


def kv(line):
    return {k: v for k, v in re.findall(r"(\w+)=(\S+)", line)}


def bench_run(variant, smp, i, servers):
    sink, source = servers.ports
    img = hwimage.build(WORK / f"bench{i}.img", variant=variant,
                        autorun_script=SCRIPT.format(sink=sink, source=source, nbytes=TCP_BYTES))
    disk = WORK / f"data{i}.img"
    with open(disk, "wb") as f:
        f.truncate(32 * 1024 * 1024)
    g = Guest(img, name=f"perf-bench{i}", keep_dir=OUT / f"perf-bench{i}", smp=smp, data_disk=disk, network=True)
    res = {}
    try:
        g.start()
        # Host time at which each TSC mark appears on the serial log: the
        # TSC rate is measured against the host clock over the whole run.
        _, t_begin = wait_serial(g, r"name=tscmark_begin tsc=\d+ guest_ms=\d+\s", 300)
        wait_serial(g, r"AURORA_FRAMESTATS kind=full", 600)
        m, _ = wait_serial(g, r"^PERF_CURSOR_START", 60)
        # The report printed by the first framedump (after the full run)
        # cleared the counters; move the mouse in a square for 5 s.
        t_end = time.perf_counter() + 5
        k = 0
        while time.perf_counter() < t_end:
            dx, dy = [(12, 0), (0, 12), (-12, 0), (0, -12)][(k // 10) % 4]
            g.command("input-send-event", events=[{"type": "rel", "data": {"axis": "x", "value": dx}},
                                                  {"type": "rel", "data": {"axis": "y", "value": dy}}])
            k += 1
            time.sleep(0.01)
        res["mouse_events"] = k
        _, t_mark_end = wait_serial(g, r"name=tscmark_end tsc=\d+ guest_ms=\d+\s", 120, since=m.end())
        wait_serial(g, r"^PERF_DONE", 60, since=m.end())
        text = g.serial()
    finally:
        g.stop()
    res["host_marks_s"] = [t_begin, t_mark_end]
    for line in text.splitlines():
        if line.startswith("AURORA_BENCH "):
            d = kv(line)
            res[d.pop("name")] = d
        elif line.startswith("AURORA_FRAMESTATS "):
            d = kv(line)
            res.setdefault("framestats", []).append(d)
    if "bench:" in text:
        res["errors"] = [l for l in text.splitlines() if l.startswith("bench:")]
    return res


def metrics(b):
    """Flatten one bench run into {metric: value} with units in the name.
    TSC ticks are converted with the rate measured against the host clock
    between the two marks (about a minute apart)."""
    if b["file"]["bad"] != "0" or b.get("errors"):
        raise KeyError(f"bench reported errors: {b.get('errors')} file bad={b['file']['bad']}")
    t0, t1 = b["host_marks_s"]
    m0, m1 = b["tscmark_begin"], b["tscmark_end"]
    hz = (int(m1["tsc"]) - int(m0["tsc"])) / (t1 - t0)
    # Fraction of host time the guest's PIT clock kept: below 1 when the
    # host did not run the vCPU in time (a busy host).
    guest_clock = (int(m1["guest_ms"]) - int(m0["guest_ms"])) / 1000 / (t1 - t0)
    fs = b["framestats"]
    full = next(f for f in fs if f["kind"] == "full")
    cursor = [f for f in fs if f["kind"] == "sample"][-1]  # the second framedump
    us = lambda cyc: int(cyc) * 1e6 / hz  # noqa: E731
    sec = lambda cyc: int(cyc) / hz  # noqa: E731
    kib_s = lambda nbytes, cyc: int(nbytes) / 1024 / sec(cyc)  # noqa: E731
    return {
        "tsc_ghz": hz / 1e9,
        "guest_clock_vs_host": guest_clock,
        "syscall_ns": sec(b["syscall"]["cyc"]) * 1e9 / int(b["syscall"]["iters"]),
        "ctxsw_pipe_ns_per_switch": sec(b["ctxsw"]["cyc"]) * 1e9 / (2 * int(b["ctxsw"]["rounds"])),
        "ctxsw_pipe_ns_per_round": sec(b["ctxsw"]["cyc"]) * 1e9 / int(b["ctxsw"]["rounds"]),
        "ctxsw_pipe_kernel_switches_per_round": int(b["ctxsw"]["kernel_switches"]) / int(b["ctxsw"]["rounds"]),
        "yield_ns": sec(b["yield"]["cyc"]) * 1e9 / int(b["yield"]["yields"]),
        "yield_kernel_switches_per_yield": int(b["yield"]["kernel_switches"]) / int(b["yield"]["yields"]),
        "pfs_write_fsync_kib_s": kib_s(b["file"]["bytes"], b["file"]["write_cyc"]),
        "pfs_read_kib_s": kib_s(b["file"]["read_bytes"], b["file"]["read_cyc"]),
        "tcp_send_kib_s": kib_s(b["tcp_send"]["bytes"], b["tcp_send"]["cyc"]),
        "tcp_recv_kib_s": kib_s(b["tcp_recv"]["bytes"], b["tcp_recv"]["cyc"]),
        "frame_full_median_us": us(full["median_cyc"]),
        "frame_full_p90_us": us(full["p90_cyc"]),
        "frame_cursor_median_us": us(cursor["median_cyc"]),
        "frame_cursor_p90_us": us(cursor["p90_cyc"]),
        "frame_cursor_frames": int(cursor["frames"]),
    }


def summarise(rows):
    out = {}
    for key in rows[0]:
        vals = [r[key] for r in rows]
        med = statistics.median(vals)
        out[key] = {"median": med, "min": min(vals), "max": max(vals),
                    "spread_pct": (max(vals) - min(vals)) / med * 100 if med else 0.0, "values": vals}
    return out


def host_info():
    info = {"platform": platform.platform(), "machine": platform.machine(), "processor": platform.processor(),
            "cpus": __import__("os").cpu_count(), "python": platform.python_version()}
    try:
        q = subprocess.run([env.qemu(), "--version"], capture_output=True, text=True).stdout.splitlines()[0]
        info["qemu"] = q
    except Exception:
        info["qemu"] = "unknown"
    if env.IS_WINDOWS:
        try:
            r = subprocess.run(["powershell", "-NoProfile", "-Command",
                                "(Get-CimInstance Win32_Processor).Name; "
                                "[math]::Round((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory/1GB)"],
                               capture_output=True, text=True, timeout=60)
            lines = [x.strip() for x in r.stdout.splitlines() if x.strip()]
            info["cpu_model"], info["ram_gib"] = lines[0], lines[-1]
        except Exception:
            pass
    return info


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--variant", default="release")
    a = ap.parse_args()
    image = env.BUILD / a.variant / "aurora.img"
    if not image.exists():
        sys.exit(f"error: {image} missing; run `python tools/build.py build --variant {a.variant}`")
    OUT.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)
    servers = Servers()
    load = HostLoad()
    boots, benches, raw, failures = [], [], [], []
    try:
        for i in range(a.runs):
            try:
                b = boot_run(image, a.smp, i)
                boots.append(b)
                print(f"run {i}: boot to desktop {b['boot_to_desktop_s']:.2f} s "
                      f"(kernel at {b['boot_to_kernel_s']:.2f} s)", flush=True)
            except GuestError as e:
                failures.append(f"boot run {i}: {str(e).splitlines()[0]}")
                print(f"run {i}: boot FAILED: {str(e).splitlines()[0]}", flush=True)
            try:
                r = bench_run(a.variant, a.smp, i, servers)
                raw.append(r)
                m = metrics(r)
                benches.append(m)
                print(f"run {i}: " + ", ".join(f"{k}={v:.1f}" if isinstance(v, float) else f"{k}={v}"
                                               for k, v in m.items()), flush=True)
            except (GuestError, KeyError, StopIteration, IndexError) as e:
                failures.append(f"bench run {i}: {type(e).__name__}: {str(e).splitlines()[0] if str(e) else ''}")
                print(f"run {i}: bench FAILED: {failures[-1]}", flush=True)
    finally:
        servers.close()
        load.stop()
    result = {
        "date": time.strftime("%Y-%m-%d %H:%M:%S %z"), "variant": a.variant, "smp": a.smp, "runs": a.runs,
        "memory": "256M", "machine": "pc, TCG, -cpu qemu64,+nx, pinned OVMF", "host": host_info(),
        "boot": summarise(boots) if boots else {}, "bench": summarise(benches) if benches else {},
        "host_cpu_load_pct": load.summary(),
        "raw": raw, "failures": failures, "host_tcp_log": servers.log,
    }
    (OUT / f"perf-smp{a.smp}.json").write_text(json.dumps(result, indent=1))
    print(f"\nQEMU (TCG) baseline, {len(boots)} boot runs, {len(benches)} bench runs, -smp {a.smp}, "
          f"{result['host'].get('cpu_model', result['host']['processor'])}, {result['host']['qemu']}")
    print("| Metric | Median | Min | Max | Spread |\n|---|---|---|---|---|")
    for part in ("boot", "bench"):
        for k, s in result[part].items():
            print(f"| {k} | {s['median']:.3g} | {s['min']:.3g} | {s['max']:.3g} | {s['spread_pct']:.0f} % |")
    print(f"host CPU load during the runs (typeperf): {result['host_cpu_load_pct']}")
    for f in failures:
        print("FAILED:", f)
    sys.exit(1 if failures or not benches else 0)


if __name__ == "__main__":
    main()
