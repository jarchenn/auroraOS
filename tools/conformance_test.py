#!/usr/bin/env python3
"""1.0c ABI conformance suite (docs/abi/, docs/testing.md).

  abi-table        tools/abi_freeze.py --check: every line of the frozen
                   tables (tests/abi/*-1.0.h: structure layouts, call
                   numbers, errno values, constants, protocol layouts) still
                   holds for the tree's headers
  abi-current      the tree's own abitest (/system/bin/abitest): every
                   system call of the ABI issued and checked, the 1.0b
                   versioning rules, the display protocol (every client
                   message; every server message the harness can provoke:
                   input, focus, close request, drag and drop, mode change)
                   and the audio protocol; the issued call numbers must
                   cover every number in enum aurora_syscall
  pinned-1.0       the binaries built at the 1.0 freeze (tests/pinned-1.0/,
                   checked against SHA256SUMS on the host and by CRC-32 in
                   the guest) run from /system/bin/pinned-1.0, where test
                   images carry them unchanged: abitest (every 1.0 call and
                   protocol check), posixtest, sigtest, proctest, tlsalign,
                   hello

Results: <results>/conformance.json. Set AURORA_TEST_SMP=N for N CPUs.
"""
import argparse
import hashlib
import json
import re
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import gen_syscall_ref  # noqa: E402
from hardware_test import audio_args  # noqa: E402
from interaction_test import Desktop  # noqa: E402
from network_test import Dns, TcpEcho, UdpEcho  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

ROOT = env.ROOT
OUT = env.RESULTS
IMG = env.BUILD / "test" / "aurora.img"
PINNED = ROOT / "tests" / "pinned-1.0"
PIN_DIR = "/system/bin/pinned-1.0"  # where test images carry them (D-1.0-27)
MIB = 1 << 20
results = []


def scenario(fn):
    def wrapped(*a):
        t0 = time.time()
        name = fn.__name__.replace("_", "-").replace("1-0", "1.0")
        try:
            detail = fn(*a)
            results.append({"name": name, "ok": True, "detail": detail, "seconds": round(time.time() - t0, 1)})
            print(f"PASS  {name}: {detail}", flush=True)
        except Exception as e:  # noqa: BLE001
            results.append({"name": name, "ok": False, "detail": str(e)[:3000], "seconds": round(time.time() - t0, 1)})
            print(f"FAIL  {name}: {str(e)[:3000]}", flush=True)
    wrapped.__name__ = fn.__name__
    return wrapped


class Servers:
    def __init__(self):
        self.tcp = socketserver.ThreadingTCPServer(("127.0.0.1", 0), TcpEcho)
        self.udp = socketserver.ThreadingUDPServer(("127.0.0.1", 0), UdpEcho)
        self.dns = socketserver.ThreadingUDPServer(("127.0.0.1", 0), Dns)
        for s in (self.tcp, self.udp, self.dns):
            s.daemon_threads = True
            threading.Thread(target=s.serve_forever, daemon=True).start()
        self.ports = (self.tcp.server_address[1], self.udp.server_address[1], self.dns.server_address[1])

    def close(self):
        for s in (self.tcp, self.udp, self.dns):
            s.shutdown()


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def boot(name, extra=None, fwd_port=None):
    tmp = Path(tempfile.mkdtemp(prefix=f"aurora-conf-{name}-"))
    disk = tmp / "data.img"
    with open(disk, "wb") as f:
        f.truncate(64 * MIB)
    net = f"hostfwd=tcp:127.0.0.1:{fwd_port}-:7101" if fwd_port else True
    wav = tmp / "out.wav"
    g = Guest(IMG, memory="512M", name=name, data_disk=str(disk), network=net, keep_dir=OUT / name, no_reboot=True,
              extra=audio_args(wav, tmp / "hda-trace.log") + list(extra or []))
    g.start()
    d = Desktop(g)
    d.boot()
    g.wait_for(r"@@FOCUS id=\d+ app=Welcome", timeout=120, since=0)
    g.key("ret")
    g.wait_for(r"@@WIN_CLOSE id=\d+", timeout=30, since=0)
    time.sleep(0.3)
    s = g.mark()
    g.key("ctrl", "1")
    g.wait_for(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=60, since=s)
    g.wait_for(r"@@FOCUS id=\d+ app=Terminal", timeout=60, since=s)
    g.wait_for(r"@@NET_UP ip=", timeout=120, since=0)
    g.wait_for(r"@@MIXER_READY", timeout=120, since=0)
    return g, d


def type_cmd(g, cmd, timeout=60):
    since = g.mark()
    g.type_text(cmd + "\n")
    g.wait_for(r"@@TERM aurora:\S*\$ " + re.escape(cmd) + r"\s*$", timeout=timeout, since=since)
    return since


def run_abitest(g, d, path, ports, fwd_port):
    """Runs abitest and serves its @@ABI_WANT requests; returns (summary
    match, covered call numbers, failed-check lines)."""
    since = type_cmd(g, f"{path} -p {ports[0]} {ports[1]} {ports[2]} -x -g -a")
    pos = since
    handled = set()
    deadline = time.time() + 1500
    summary = re.compile(r"@@TERM abitest: (\d+)/(\d+) checks passed, (\d+) calls issued")
    while True:
        text = g.serial()
        for m in re.finditer(r"@@ABI_WANT (\w+)", text[pos:]):
            what = m.group(1)
            if what in handled:
                continue
            handled.add(what)
            if what == "connect":
                c = socket.create_connection(("127.0.0.1", fwd_port), timeout=30)
                c.sendall(b"hello")
                got = b""
                while len(got) < 5:
                    b = c.recv(64)
                    if not b:
                        break
                    got += b
                c.close()
                if got != b"hello":
                    raise GuestError(f"accept test: echo {got!r}")
            elif what == "input":
                m2 = g.wait_for(r"@@WIN_OPEN id=(\d+) app=App\b", timeout=60, since=since)
                wid = m2.group(1)
                t_end = time.time() + 60
                while d.focused() != "App":  # the window asked for the focus just before
                    if time.time() > t_end:
                        raise GuestError("the abitest window never got the focus")
                    time.sleep(0.2)
                g.type_text("k")
                w = [x for x in d.windows().values() if x["id"] == int(wid)][-1]
                x, y = w["x"] + w["w"] // 2, w["y"] + w["h"] // 2 + 10
                d.move_to(x, y)
                s = g.mark()
                g.mouse_button(True)
                g.wait_for(rf"@@CLICK x={x} y={y}", timeout=30, since=s)
                d.drag_xy = (x, y)
            elif what == "drop":
                g.wait_for(r"@@DRAG_START from=abitest ", timeout=60, since=since)
                x, y = d.drag_xy
                d.move_to(x + 20, y + 10)
                g.mouse_button(False)
            elif what == "close":
                g.key("ctrl", "w")
        m = summary.search(text, since)
        if m:
            g.wait_for(r"@@TERM \[abitest \(pid \d+\) exited with status (\d+)\]", timeout=120, since=since)
            break
        if "AURORA_PANIC" in text[since:]:
            raise GuestError("panic:\n" + text[text.find("AURORA_PANIC", since):][:3000])
        if not g.alive():
            raise GuestError("QEMU exited")
        if time.time() > deadline:
            raise GuestError("abitest did not finish\n" + text[-3000:])
        time.sleep(0.2)
    text = g.serial()[since:]
    covered = {int(x) for chunk in re.findall(r"@@ABI_COVERED ([\d,]*)", text) for x in chunk.split(",") if x}
    fails = re.findall(r"@@ABI_CHECK fail [^\r\n]*", text)
    if "@@LAUNCH program=terminal arg=abitest result=running" not in text:
        fails.append("C_LAUNCH of the running Terminal did not reach it as S_OPEN")
    if not re.search(r"@@PROTO_DROP side=server app=\S* type=1 version=0", text):
        fails.append("server did not report dropping the version-0 HELLO")
    if "@@MIXER_PROTO_DROP" not in text:
        fails.append("mixer did not report dropping the unversioned message")
    return m, covered, fails


def abi_numbers(abi_text):
    return {c["num"] for c in gen_syscall_ref.parse_enum(abi_text)}


@scenario
def abi_table():
    r = subprocess.run([sys.executable, str(ROOT / "tools/abi_freeze.py"), "--check"], capture_output=True, text=True)
    if r.returncode:
        raise GuestError(r.stdout[-3000:] + r.stderr[-2000:])
    lines = [x for x in r.stdout.splitlines() if "frozen checks hold" in x or "additions" in x]
    return "; ".join(lines)


@scenario
def abi_current():
    srv = Servers()
    fwd = free_port()
    g, d = boot("conformance-current", fwd_port=fwd)
    try:
        m, covered, fails = run_abitest(g, d, "abitest", srv.ports, fwd)
    finally:
        g.stop()
        srv.close()
    want = abi_numbers((ROOT / "kernel/include/abi/aurora_abi.h").read_text())
    missing = sorted(want - covered)
    if missing:
        fails.append(f"calls never issued: {missing}")
    if m.group(1) != m.group(2) or fails:
        raise GuestError(f"{m.group(0)}; " + "; ".join(fails[:40]))
    return (f"{m.group(1)}/{m.group(2)} checks, {len(covered & want)}/{len(want)} system calls issued; "
            "display protocol (every C_* message, S_* incl. input, focus, close, drag and drop, mode change) "
            "and audio protocol, versioned messages, version-0 messages dropped")


def pinned_manifest():
    """tests/pinned-1.0/MANIFEST: program, arguments ({tcp} {udp} {dns}
    replaced), expected @@TERM regex."""
    rows = []
    for line in (PINNED / "MANIFEST").read_text().splitlines():
        if line.strip() and not line.startswith("#"):
            prog, args, expect = line.split("\t")
            rows.append((prog, args, expect))
    return rows


def verify_pinned():
    sums = {}
    for line in (PINNED / "SHA256SUMS").read_text().splitlines():
        h, name = line.split(None, 1)
        sums[name.strip().lstrip("*")] = h
    for name, h in sums.items():
        got = hashlib.sha256((PINNED / name).read_bytes()).hexdigest()
        if got != h:
            raise GuestError(f"pinned binary {name}: sha256 {got}, SHA256SUMS says {h}")
    return sums


@scenario
def pinned_1_0():
    sums = verify_pinned()
    rows = pinned_manifest()
    srv = Servers()
    fwd = free_port()
    g, d = boot("conformance-pinned", fwd_port=fwd)
    done = []
    try:
        # the image carries them byte for byte (tools/build.py pinned_binaries)
        for p in sums:
            since = type_cmd(g, f"crc32 {PIN_DIR}/{p}")  # one per line: the command line holds 200 characters
            want = zlib.crc32((PINNED / p).read_bytes())
            m = g.wait_for(rf"@@TERM ([0-9a-f]{{8}}) (\d+) {re.escape(PIN_DIR)}/{re.escape(p)}\s*$", timeout=120,
                           since=since)
            if int(m.group(1), 16) != want or int(m.group(2)) != (PINNED / p).stat().st_size:
                raise GuestError(f"{PIN_DIR}/{p} in the image is not the pinned file: {m.group(0)}")
        for prog, args, expect in rows:
            path = f"{PIN_DIR}/{prog}"
            if prog == "abitest":
                m, covered, fails = run_abitest(g, d, path, srv.ports, fwd)
                if m.group(1) != m.group(2) or fails:
                    raise GuestError(f"pinned abitest: {m.group(0)}; " + "; ".join(fails[:40]))
                done.append(f"abitest {m.group(1)}/{m.group(2)} checks, {len(covered)} calls")
                continue
            since = type_cmd(g, f"{path} {args}".strip())
            g.wait_for(expect, timeout=900, since=since)
            st = g.wait_for(rf"@@TERM \[{re.escape(prog)} \(pid \d+\) exited with status (-?\d+)\]", timeout=300,
                            since=since)
            if st.group(1) != "0":
                raise GuestError(f"pinned {prog} exited with {st.group(1)}")
            done.append(prog)
    finally:
        g.stop()
        srv.close()
    return (f"{len(sums)} pinned binaries match SHA256SUMS and the image's copies (CRC-32); ran from {PIN_DIR}: "
            + ", ".join(done))


ALL = [abi_table, abi_current, pinned_1_0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*")
    a = ap.parse_args()
    if not IMG.exists():
        sys.exit("error: build/test/aurora.img missing; run 'python tools/build.py build --variant test'")
    OUT.mkdir(parents=True, exist_ok=True)
    for fn in ALL:
        if a.only and fn.__name__.replace("_", "-").replace("1-0", "1.0") not in a.only:
            continue
        fn()
    (OUT / "conformance.json").write_text(json.dumps(results, indent=2))
    failed = [r for r in results if not r["ok"]]
    print(f"conformance: {len(results) - len(failed)}/{len(results)} passed")
    sys.exit(1 if failed or not results else 0)


if __name__ == "__main__":
    main()
