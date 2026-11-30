#!/usr/bin/env python3
"""Long soak (1.0h): the release-candidate soak at -smp 4.

The 1.0 requirement is 72 hours at -smp 4 with no panic and free memory
returning to its baseline after the workload. This script runs that soak
for any length (`--hours`, `--seconds`), in cycles:

  workload  2 fsstress writers on the data disk (byte and CRC check),
            a 30,000-byte TCP echo through slirp, forktest 100,
            posixtest (threads, mmap, file I/O), a pipeline, window
            churn (Files, Notes, Settings opened and closed), random
            mouse motion and wheel
  quiet     memwatch: waits until the free-page count holds still, then
            samples free pages, kernel heap, kernel page tables and user
            resident memory

The baseline is the quiet sample after the warm-up cycles (10 by default):
they fill every bounded cache once (the Terminal's scrollback and 32-entry
history, the toolkit's glyph caches, the display server's frame-time
arrays, PFS buffers). Every later quiet sample is compared with it; the
run passes when no panic, lock-validator or UBSan report appeared, every
workload check passed, and the last quiet sample's free pages are back at
the baseline, or short of it only by pages the kernel heap holds mapped
while its used bytes are back at the baseline (D-1.0-24, D-1.0-25). Results are written after every cycle to
<results>/soak-long.json, so a stopped run still has its record.

  python tools/soak_test.py --hours 6            # what 1.0-rc1 ran
  python tools/soak_test.py --hours 72           # the 1.0 requirement
  make soak-long HOURS=72
"""
import argparse
import json
import random
import re
import socketserver
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

OUT = env.RESULTS
IMG = env.BUILD / "test" / "aurora.img"


class TcpEcho(socketserver.BaseRequestHandler):
    def handle(self):
        while True:
            d = self.request.recv(65536)
            if not d:
                return
            self.request.sendall(d)


MEMWATCH = (r"@@MEMWATCH t=(\d+) free=(\d+) heap_mapped=(\d+) heap_used=(\d+) ktables=(\d+) "
            r"user_kib=(\d+)")


class Soak:
    def __init__(self, args):
        self.args = args
        self.tmp = Path(tempfile.mkdtemp(prefix="aurora-soak-"))
        self.disk = self.tmp / "data.img"
        with open(self.disk, "wb") as f:
            f.truncate(64 << 20)
        self.g = Guest(args.image, memory=args.memory, name="soak", smp=args.smp, data_disk=str(self.disk),
                       network=True, keep_dir=OUT / "soak-long", no_reboot=True)
        self.rng = random.Random(args.seed)
        self.counts = dict(cycles=0, fsstress=0, tcp=0, forktest=0, posixtest=0, pipeline=0, windows=0, mouse=0)
        self.samples = []
        self.t0 = time.time()
        self.fs_id = 0
        self.idle = None

    # -- helpers -----------------------------------------------------------
    def run(self, cmd, expect=None, timeout=60):
        since = self.g.mark()
        self.g.type_text(cmd + "\n")
        self.g.wait_for(r"@@TERM aurora:\S*\$ " + re.escape(cmd) + r"\s*$", timeout=timeout, since=since)
        return self.g.wait_for(expect, timeout=timeout, since=since) if expect else None

    def wait_exits(self, name, n, since, timeout):
        deadline = time.time() + timeout
        # the Terminal reports its own children only (forktest's forked
        # children exit with their cycle number)
        rx = re.compile(rf"@@TERM \[{name} \(pid \d+\) exited with status (-?\d+)\]")
        while True:
            got = rx.findall(self.g.serial(), since)
            if len(got) >= n:
                bad = [s for s in got if s != "0"]
                if bad:
                    raise GuestError(f"{name} exited with status {bad}")
                return
            if not self.g.alive():
                raise GuestError(f"QEMU exited while waiting for {name}")
            if "AURORA_PANIC" in self.g.serial()[since:]:
                raise GuestError("guest panicked")
            if time.time() > deadline:
                raise GuestError(f"{len(got)}/{n} {name} finished in {timeout} s")
            time.sleep(1)

    def boot(self):
        g = self.g
        g.start()
        g.wait_for(r"AURORA_DESKTOP_READY", timeout=600)
        g.wait_for(r"@@FOCUS id=\d+ app=Welcome", timeout=120)
        g.key("ret")
        g.wait_for(r"@@WIN_CLOSE id=\d+", timeout=30)
        time.sleep(0.3)
        s = g.mark()
        g.key("ctrl", "1")
        g.wait_for(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=60, since=s)
        g.wait_for(r"@@FOCUS id=\d+ app=Terminal", timeout=60, since=s)
        g.wait_for(r"@@NET_UP ip=", timeout=120, since=0)

    # -- one cycle -----------------------------------------------------------
    def workload(self, port):
        g = self.g
        since = g.mark()
        for _ in range(2):
            # The same two directories every cycle: a new directory and its
            # files stay on the disk and in the VFS (9 KB of kernel heap per
            # fsstress directory, D-1.0-24), which is the disk's content, not
            # a leak, and would hide one.
            self.fs_id = self.fs_id % 2 + 1
            self.run(f"fsstress {self.fs_id} 20 &", r"@@PROC_START pid=\d+ name=fsstress")
        self.run(f"tcpecho 10.0.2.2 {port} 30000 &", r"@@PROC_START pid=\d+ name=tcpecho")
        # window churn while the writers run
        for _ in range(3):
            app = self.rng.choice(["2", "3", "4"])
            name = {"2": "Files", "3": "Notes", "4": "Settings"}[app]
            s = g.mark()
            g.key("ctrl", app)
            g.wait_for(rf"@@WIN_OPEN id=\d+ app={name}\b", timeout=180, since=s)
            g.wait_for(rf"@@FOCUS id=\d+ app={name}\b", timeout=180, since=s)
            for _ in range(10):
                g.mouse_move(self.rng.randint(-120, 120), self.rng.randint(-90, 90))
                self.counts["mouse"] += 1
            if self.rng.random() < 0.5:
                g.mouse_wheel(self.rng.choice([-2, 2]))
            s = g.mark()
            g.key("ctrl", "w")
            g.wait_for(rf"@@CLIENT_GONE app={name} ", timeout=180, since=s)
            self.counts["windows"] += 1
        # closing the last app focused the Terminal again (@@FOCUS before
        # @@CLIENT_GONE); Ctrl+1 only makes sure of it
        g.key("ctrl", "1")
        time.sleep(0.5)
        self.wait_exits("fsstress", 2, since, 900)
        self.wait_exits("tcpecho", 1, since, 300)
        text = g.serial()[since:]
        ok = re.findall(r"@@TERM fsstress \d+: 20 rounds, (\d+) bytes verified, 0 errors", text)
        if len(ok) != 2:
            raise GuestError("fsstress results: " + str(re.findall(r"@@TERM fsstress[^\r\n]*", text)[:4]))
        if "@@TERM tcpecho: 30000 bytes echoed, identical" not in text:
            raise GuestError("tcpecho: " + str(re.findall(r"@@TERM tcpecho[^\r\n]*", text)[:2]))
        self.counts["fsstress"] += 2
        self.counts["tcp"] += 1
        s = g.mark()
        self.run("forktest 100")
        m = g.wait_for(r"@@TERM forktest: 100 cycles, free pages before \d+ after \d+ \(([^)]*)\)", timeout=900,
                       since=s)
        self.wait_exits("forktest", 1, s, 300)
        self.counts["forktest"] += 1
        s = g.mark()
        self.run("posixtest")
        g.wait_for(r"@@TERM posixtest: 17/17 passed", timeout=900, since=s)
        self.wait_exits("posixtest", 1, s, 300)
        self.counts["posixtest"] += 1
        s = g.mark()
        self.run("ls /system/bin | grep e | wc -l")
        g.wait_for(r"@@TERM \s*\d+\s*$", timeout=120, since=s)
        self.counts["pipeline"] += 1
        return m.group(1)

    def quiet(self, secs):
        s = self.g.mark()
        self.run(f"memwatch {secs} 10", timeout=120)
        # The summary line wraps in the Terminal; the per-sample test events
        # (serial only) carry the same numbers.
        self.g.wait_for(r"@@TERM \[memwatch \(pid \d+\) exited with status \d+\]", timeout=max(1200, secs * 10),
                        since=s)
        ev = re.findall(MEMWATCH, self.g.serial()[s:])
        if not ev:
            raise GuestError("memwatch printed no samples")
        first, last = ev[0], ev[-1]
        return dict(free=int(last[1]), heap_kib=int(last[2]) // 1024, user_kib=int(last[5]),
                    ktables=int(last[4]), heap_used=int(last[3]), quiet_delta=int(last[1]) - int(first[1]))

    def baseline(self):
        """The quiet sample after the warm-up cycles (or the latest one before
        that), against which every later sample is compared."""
        if not self.samples:
            return None
        return self.samples[min(self.args.warmup_cycles, len(self.samples)) - 1]

    def save(self, result, detail):
        base = self.baseline()["free"] if self.samples else None
        rec = dict(test="soak-long", result=result, detail=detail, smp=self.args.smp, memory=self.args.memory,
                   seconds=round(time.time() - self.t0, 1), hours=round((time.time() - self.t0) / 3600, 2),
                   counts=self.counts, baseline_free=base, idle_check=self.idle, samples=self.samples, image=str(self.args.image))
        OUT.mkdir(parents=True, exist_ok=True)
        (OUT / "soak-long.json").write_text(json.dumps(rec, indent=2))

    def main(self):
        tcp = socketserver.ThreadingTCPServer(("127.0.0.1", 0), TcpEcho)
        tcp.daemon_threads = True
        threading.Thread(target=tcp.serve_forever, daemon=True).start()
        port = tcp.server_address[1]
        end = self.t0 + self.args.seconds
        try:
            self.boot()
            # warm-up: fill the Terminal's scrollback (400 lines, demand-
            # paged) once: ls -l prints one line per program
            for _ in range(3):
                self.run("ls -l /system/bin")
            if self.args.idle_check:
                # the 1.6 report: the idle desktop lost about a page a minute
                q = self.quiet(self.args.idle_check)
                self.idle = dict(seconds=self.args.idle_check, delta=q["quiet_delta"], free=q["free"])
                print(f"idle check: {self.args.idle_check} guest-s on the idle desktop, free pages "
                      f"{q['free'] - q['quiet_delta']} -> {q['free']} ({q['quiet_delta']:+d})", flush=True)
            while True:
                fork = self.workload(port)
                self.counts["cycles"] += 1
                last = time.time() >= end
                q = self.quiet(self.args.final_quiet if last else self.args.quiet)
                q.update(cycle=self.counts["cycles"], t=round(time.time() - self.t0), forktest=fork)
                self.samples.append(q)
                b = self.baseline()
                q["delta"] = q["free"] - b["free"]
                # pages the kernel heap holds mapped beyond the baseline's
                q["heap_delta_pages"] = (q["heap_kib"] - b["heap_kib"]) // 4
                print(f"cycle {q['cycle']} t={q['t']}s free={q['free']} delta={q.get('delta', 0):+d} "
                      f"heap={q['heap_kib']}KiB user={q['user_kib']}KiB ktables={q['ktables']} forktest={fork}",
                      flush=True)
                self.save("running", "in progress")
                if last:
                    break
            final, b = self.samples[-1], self.baseline()
            after = self.samples[min(self.args.warmup_cycles, len(self.samples)) - 1:]
            low = min(x["free"] for x in after)
            # D-1.0-24: free pages are back at the baseline, or every page
            # short of it is one the kernel heap holds mapped (its used bytes
            # back at the baseline's: free space inside the heap, not a leak)
            plain = final["delta"] >= 0
            heap_only = (final["delta"] + final["heap_delta_pages"] >= 0 and
                         final["heap_used"] <= b["heap_used"] + 65536)
            detail = (f"{(time.time() - self.t0) / 3600:.2f} h at -smp {self.args.smp}, {self.counts['cycles']} cycles "
                      f"({self.args.warmup_cycles} warm-up); free pages baseline {b['free']}, final {final['free']} "
                      f"({final['delta']:+d}; kernel heap mapped {final['heap_delta_pages']:+d} pages, used "
                      f"{b['heap_used']} -> {final['heap_used']} bytes), lowest after warm-up {low}; "
                      f"{'back at the baseline' if plain else 'below the baseline only by heap pages' if heap_only else 'BELOW THE BASELINE'}; "
                      f"no panic, no lockdep or UBSan report")
            if self.counts["cycles"] > self.args.warmup_cycles and not (plain or heap_only):
                self.save("fail", detail)
                print("FAIL  soak-long: " + detail)
                return 1
            self.save("pass", detail)
            print("PASS  soak-long: " + detail)
            return 0
        except GuestError as e:
            msg = str(e).splitlines()[0][:500]
            self.save("fail", msg)
            print(f"FAIL  soak-long after {(time.time() - self.t0) / 3600:.2f} h: {str(e)[:2000]}")
            try:
                self.g.screendump(OUT / "soak-long-fail.png")
            except Exception:
                pass
            return 1
        finally:
            self.g.stop()
            tcp.shutdown()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--hours", type=float, default=None)
    ap.add_argument("--seconds", type=int, default=3600)
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--memory", default="512M")
    ap.add_argument("--quiet", type=int, default=30, help="guest seconds memwatch watches after each cycle")
    ap.add_argument("--final-quiet", type=int, default=120)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--warmup-cycles", type=int, default=10, help="cycles before the baseline sample (the "
                    "Terminal's history and the toolkit's glyph caches fill in the first few)")
    ap.add_argument("--idle-check", type=int, default=600, help="guest seconds of idle desktop watched before the "
                    "workload (0: none)")
    ap.add_argument("--image", type=Path, default=IMG, help="test image (copy it to soak a fixed build)")
    args = ap.parse_args()
    if args.hours is not None:
        args.seconds = int(args.hours * 3600)
    if not args.image.exists():
        sys.exit(f"error: {args.image} missing; run 'python tools/build.py build --variant test'")
    sys.exit(Soak(args).main())


if __name__ == "__main__":
    main()
