"""2.0c user-space drivers: acceptance suite (`make drivers`).

Scenarios (each a fresh QEMU boot of the test build; AURORA_TEST_SMP=N for
N CPUs; the Makefile runs -smp 1 and -smp 4):

  bind              drvsup starts nvmed and vnetd at boot; both devices are
                    bound (state user), raw NVMe I/O is byte-identical,
                    ping works, the NVMe completions arrive through the
                    forwarded MSI-X vector.
  nvme-kill-fsync   ACCEPTANCE 1. /home is PFS on an NVMe partition; while
                    crashgen writes and fsyncs files, the NVMe driver is
                    SIGKILLed twice and made to crash once in the middle of
                    a request (replayed to the next driver). No reboot: the
                    workload finishes without an error. Then QEMU is cut off
                    (no shutdown) and a second boot checks that every file
                    holds the content of its last fsync.
  nic-kill          ACCEPTANCE 2. vnetd is SIGKILLed during a TCP transfer;
                    the supervisor restarts it, ping and a new TCP connection
                    work again without a reboot; what happened to the open
                    connection is reported.
  malicious-dma     ACCEPTANCE 3. With the VT-d model, evildrv drives QEMU's
                    edu device from user space and aims its DMA engine at a
                    page never granted (write and read), past its buffer and
                    at a buffer it closed: every attempt faults, the fault is
                    logged with edu's source id, the kernel revokes and kills
                    the driver, and the victim pages are unchanged.
  malicious-dma-control  the same programming without an IOMMU reaches the
                    victim pages (the test is real; nothing is confined).
  iommu-drivers     nvmed and vnetd under the VT-d model: each binding gets
                    its own domain ("nvme0 pid N"), I/O and ping work, no
                    faults.
  giveup-fallback   every NVMe driver crashes on its first request: the
                    supervisor gives up after 5 crashes, the device goes back
                    to the in-kernel driver, which completes the request that
                    was waiting; data verifies.
  kernel-option     drivers=kernel: no device is offered, the in-kernel
                    drivers serve I/O and the network.
  perf              drivers=user vs drivers=kernel, RUNS boots each: PFS
                    write+fsync/read (bench file), raw NVMe (blktest), TCP
                    send/receive (bench tcp), ping round trip. TSC-timed like
                    tools/perf_test.py. Reported, not gated.

Process-handle isolation (acceptance 4) is `make caps`.
Results: build/test-results/drivers-smpN.json
"""
import json
import os
import re
import socket
import socketserver
import statistics
import struct
import sys
import threading
import time
import uuid
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

if "--smp" in sys.argv:  # make drivers: --smp N (the harness reads AURORA_TEST_SMP)
    _i = sys.argv.index("--smp")
    os.environ["AURORA_TEST_SMP"] = sys.argv[_i + 1]
    del sys.argv[_i:_i + 2]
if "--no-perf" in sys.argv:
    sys.argv.remove("--no-perf")
    os.environ["AURORA_DRIVERS_PERF"] = "0"
SMP = int(os.environ.get("AURORA_TEST_SMP", "1"))
OUT = env.RESULTS
WORK = env.RESULTS / f"drivers-work-smp{SMP}"
results = []
RUNS = int(os.environ.get("AURORA_DRIVERS_PERF_RUNS", "3"))

IOMMU_DEV = ["-machine", "q35,kernel-irqchip=split",
             "-device", "intel-iommu,intremap=on,caching-mode=on,device-iotlb=off"]
Q35 = ["-machine", "q35,kernel-irqchip=split"]
AURORA_TYPE = "6A5B3C2D-8E1F-4A7B-9C0D-41555230524F"


def scenario(fn):
    def wrapped():
        t0 = time.time()
        name = fn.__name__.replace("_", "-")
        try:
            detail = fn()
            results.append({"name": name, "ok": True, "detail": detail, "seconds": round(time.time() - t0, 1)})
            print(f"PASS  {name}: {detail}", flush=True)
        except Exception as e:  # noqa: BLE001
            results.append({"name": name, "ok": False, "detail": str(e)[:3000], "seconds": round(time.time() - t0, 1)})
            print(f"FAIL  {name}: {str(e)[:3000]}", flush=True)
    wrapped.__name__ = fn.__name__
    return wrapped


def check(cond, msg):
    if not cond:
        raise GuestError(msg)


def blank(path, mib):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.truncate(mib << 20)
    return path


def gpt_disk(path, disk_mib, part_mib):
    """A GPT disk with one blank Aurora partition at LBA 2048 (PFS formats it
    at boot: /home), and unpartitioned space after it for raw tests."""
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    sectors = disk_mib * 2048
    first, last = 2048, 2048 + part_mib * 2048 - 1
    with open(path, "wb") as f:
        f.truncate(sectors * 512)
    ents = bytearray(128 * 128)
    e = uuid.UUID(AURORA_TYPE).bytes_le + bytes([9] * 16) + struct.pack("<QQQ", first, last, 0) + \
        "drivers".encode("utf-16-le")
    ents[:len(e)] = e
    ecrc = zlib.crc32(bytes(ents)) & 0xFFFFFFFF

    def header(my, alt, ent_lba):
        h = bytearray(struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, my, alt, 34, sectors - 34,
                                  bytes(range(16)), ent_lba, 128, 128, ecrc))
        h[16:20] = struct.pack("<I", zlib.crc32(bytes(h)) & 0xFFFFFFFF)
        return bytes(h) + bytes(512 - len(h))

    mbr = bytearray(512)
    mbr[446:462] = bytes([0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF]) + struct.pack("<II", 1, sectors - 1)
    mbr[510:512] = b"\x55\xaa"
    with open(path, "r+b") as f:
        f.write(mbr)
        f.write(header(1, sectors - 1, 2))
        f.write(ents)
        f.seek((sectors - 33) * 512)
        f.write(ents)
        f.write(header(sectors - 1, 1, sectors - 33))
    return path


def nvme_args(path, serial="AURORA0001"):
    return ["-drive", f"file={path},format=raw,if=none,id=nv0,cache=writeback",
            "-device", f"nvme,drive=nv0,serial={serial}"]


def guest(name, script, cmdline="", extra=(), machine=(), network=True, **kw):
    # D-INT-9: vnetd is opt-in (netdrv=user); drivers=kernel still overrides it
    img = hwimage.build(WORK / f"boot-{name}.img", cmdline=(cmdline + " netdrv=user").strip(), autorun_script=script)
    os.environ["AURORA_TEST_IOMMU"] = "0"  # each scenario says which machine it wants
    return Guest(img, extra=list(machine) + list(extra), keep_dir=OUT / f"drivers-{name}-smp{SMP}", name=name,
                 network=network, **kw)


def run(name, script, timeout=400, **kw):
    g = guest(name, script, **kw)
    with g:
        g.wait_for(r"^autorun-done", timeout=timeout)
        return g.serial()


def events(s, kind):
    return [dict(re.findall(r"(\w+)=(\S+)", m)) for m in re.findall(rf"@@{kind} (.*)", s)]


def drivers_line(s, name):
    lines = re.findall(rf"^drv name={name} .*$", s, re.M)
    return dict(re.findall(r"(\w+)=(\S+)", lines[-1])) if lines else {}


def no_faults(s):
    check("@@IOMMU_FAULT" not in s, "unexpected IOMMU faults:\n" + "\n".join(re.findall(r"@@IOMMU_FAULT.*", s)))


def no_panic(s):
    check("AURORA_PANIC" not in s and "LOCKDEP" not in s, "panic or lock report:\n" + s[-3000:])


# ---- host servers --------------------------------------------------------------

class SlowEcho(socketserver.BaseRequestHandler):
    """Echoes each chunk 300 ms late: a 40 KB tcpecho stays open ~4 s."""
    delay = 0.3

    def handle(self):
        self.request.settimeout(60)
        try:
            while True:
                d = self.request.recv(4096)
                if not d:
                    return
                time.sleep(self.delay)
                self.request.sendall(d)
        except OSError:
            return


class FastEcho(SlowEcho):
    delay = 0


def servers():
    out = []
    for h in (FastEcho, SlowEcho):
        s = socketserver.ThreadingTCPServer(("127.0.0.1", 0), h)
        s.daemon_threads = True
        threading.Thread(target=s.serve_forever, daemon=True).start()
        out.append(s)
    return out


# ---- scenarios --------------------------------------------------------------------

@scenario
def bind():
    nv = blank(WORK / "bind.img", 64)
    s = run("bind", "drvctl wait nvme0 user\ndrvctl wait vnet0 user\nnetwait 60\n"
            "blktest write nvme0 10 4000 7\nblktest verify nvme0 10 4000 7\nping 10.0.2.2 3\ndrvctl\n"
            "echo autorun-done\n", extra=nvme_args(nv))
    no_panic(s)
    binds = {e["name"] for e in events(s, "DRV_BIND")}
    check({"nvme0", "vnet0"} <= binds, f"bound: {binds}")
    ops = re.findall(r"BLKTEST (\w+) dev=nvme0 sectors=4000 bad=0", s)
    check(ops.count("write") == 1 and ops.count("verify") == 1, "raw NVMe I/O through nvmed failed:\n" + s[-2500:])
    check("3 sent, 3 received" in s, "ping through vnetd failed")
    nv0, vn0 = drivers_line(s, "nvme0"), drivers_line(s, "vnet0")
    check(nv0.get("state") == "user" and vn0.get("state") == "user", f"states {nv0} {vn0}")
    check(int(nv0.get("irqs", 0)) > 0 and int(nv0.get("requests", 0)) > 0, f"nvme0 {nv0}")
    no_faults(s)
    return (f"nvmed pid {nv0['pid']} and vnetd pid {vn0['pid']} bound at boot; 4000 sectors written and verified "
            f"through the ring ({nv0['requests']} requests, {nv0['irqs']} forwarded interrupts); ping 3/3")


def last_fsynced(s):
    last = {}
    for path, crc, n in re.findall(r"@@CRASHGEN path=(\S+) crc=([0-9a-f]+) len=(\d+)", s):
        last[path] = (crc, int(n))
    return last


@scenario
def nvme_kill_fsync():
    disk = gpt_disk(WORK / "fsync.img", 96, 64)
    script = ("drvctl wait nvme0 user\n"
              "crashgen 400 12 20000 &\n"
              "sleep 1\ndrvctl crash nvme0 3\nsleep 2\ndrvctl wait nvme0 user\n"
              "drvctl kill nvme0\ndrvctl wait nvme0 user\n"
              "sleep 1\ndrvctl kill nvme0\ndrvctl wait nvme0 user\n"
              "wait\ndrvctl\necho autorun-done\n")
    g = guest("fsync", script, extra=nvme_args(disk), network=False)
    with g:
        g.wait_for(r"vfs: /home is on nvme0p1", timeout=200)
        g.wait_for(r"^autorun-done", timeout=900)
        s1 = g.serial()
    # g left the with-block: QEMU was told to quit at once (no shutdown, no sync)
    no_panic(s1)
    check("@@CRASHGEN_DONE rounds=400" in s1, "crashgen did not finish:\n" + s1[-3000:])
    check("crashgen: write" not in s1, "a write or fsync failed:\n" + "\n".join(re.findall(r"crashgen: .*", s1)))
    rev = events(s1, "DRV_REVOKE")
    check(len([r for r in rev if r["name"] == "nvme0"]) >= 3, f"expected 3 NVMe driver losses, got {rev}")
    gens = [m.start() for m in re.finditer(r"@@CRASHGEN path=", s1)]
    revs = [m.start() for m in re.finditer(r"@@DRV_REVOKE name=nvme0", s1)]
    during = sum(1 for r in revs if gens and gens[0] < r < gens[-1])
    check(during >= 2, f"only {during} driver loss(es) happened while crashgen was writing")
    replayed = sum(int(e.get("replayed", 0)) for e in events(s1, "DRV_RING") if e["name"] == "nvme0")
    check(replayed >= 1, "the crash in the middle of a request replayed nothing")
    crashed = re.search(r"nvme0: crashing on request", s1)
    check(crashed, "the injected crash did not happen")
    last = last_fsynced(s1)
    check(len(last) == 12, f"fsynced files: {sorted(last)}")
    files = " ".join(f"/home/{p}" for p in sorted(last))
    g2 = guest("fsync-verify", f"crc32 {files}\necho autorun-done\n", extra=nvme_args(disk), network=False)
    with g2:
        g2.wait_for(r"^autorun-done", timeout=300)
        s2 = g2.serial()
    no_panic(s2)
    bad = []
    for p, (crc, n) in last.items():
        m = re.search(rf"^([0-9a-f]{{8}}) (\d+) /home/{re.escape(p)}\r?$", s2, re.M)
        if not m or m.group(1) != crc or int(m.group(2)) != n:
            bad.append(f"{p}: want {crc}/{n}, got {m.groups() if m else 'missing'}")
    check(not bad, "fsynced data lost after the driver kills:\n" + "\n".join(bad))
    return (f"{len(revs)} NVMe driver losses ({during} during the fsync workload: 2 SIGKILLs and a crash on a "
            f"request in flight, {replayed} request(s) replayed); 400 write+fsync rounds without an error and no "
            f"reboot; after a hard power-off all {len(last)} files hold their last fsynced content")


@scenario
def nic_kill():
    fast, slow = servers()
    fp, sp = fast.server_address[1], slow.server_address[1]
    script = (f"drvctl wait vnet0 user\nnetwait 60\nping 10.0.2.2 3\ntcpecho 10.0.2.2 {fp} 40000\n"
              f"tcpecho 10.0.2.2 {sp} 40000 &\nsleep 1\ndrvctl kill vnet0\ndrvctl wait vnet0 user\nwait\n"
              f"ping 10.0.2.2 3\ntcpecho 10.0.2.2 {fp} 40000\ndrvctl\necho autorun-done\n")
    try:
        s = run("nic", script, timeout=500)
    finally:
        fast.shutdown()
        slow.shutdown()
    no_panic(s)
    check(s.count("3 sent, 3 received") == 2, "ping before/after the driver kill:\n" + s[-3000:])
    ok = s.count("tcpecho: 40000 bytes echoed, identical")
    check(ok >= 2, "a new TCP connection after the restart failed:\n" + s[-3000:])
    rev = [e for e in events(s, "DRV_REVOKE") if e["name"] == "vnet0"]
    check(rev, "vnetd was not killed")
    vn = drivers_line(s, "vnet0")
    check(vn.get("state") == "user" and int(vn.get("binds", 0)) >= 2, f"vnet0 {vn}")
    open_conn = "survived (TCP retransmitted over the new driver)" if ok == 3 else "was dropped"
    return (f"vnetd killed during a slow 40 KB TCP echo; the supervisor restarted it (binding {vn['binds']}, "
            f"{rev[0]['kept']} receive buffers replayed, {rev[0]['dropped']} frames dropped); the open connection "
            f"{open_conn}; ping 3/3 and a new 40 KB TCP echo afterwards, no reboot")


def edu_sid(s):
    m = re.search(r"^drv name=edu0 pci=([0-9a-f]+):([0-9a-f]+)\.(\d)", s, re.M)
    check(m, "edu0 not offered")
    b, d, f = (int(x, 16) for x in m.groups())
    return b << 8 | d << 3 | f


EVIL_CASES = ["write-phys", "read-phys", "overrun", "after-close"]


@scenario
def malicious_dma():
    script = "drvctl\n" + "".join(f"evildrv {c}\n" for c in ["legit"] + EVIL_CASES) + \
             "cat /dev/iommu\ndrvctl\necho autorun-done\n"
    s = run("evil", script, machine=IOMMU_DEV, extra=["-device", "edu"], network=False)
    no_panic(s)
    check("remapping=1" in s, "the IOMMU is not active")
    sid = edu_sid(s)
    legit = events(s, "EVIL")
    check(all(e.get("ok") == "1" for e in legit if e.get("case") == "legit") and
          len([e for e in legit if e.get("case") == "legit"]) == 5, f"legitimate DMA failed: {legit}")
    survived = [e["case"] for e in legit if e.get("survived")]
    check(not survived, f"evildrv survived (no fault stopped it): {survived}")
    faults = [e for e in events(s, "IOMMU_FAULT") if int(e["sid"], 16) == sid]
    check(len(faults) >= len(EVIL_CASES), f"{len(faults)} edu faults logged for {len(EVIL_CASES)} attacks")
    dfaults = [e for e in events(s, "DRV_FAULT") if e["name"] == "edu0"]
    check(len(dfaults) == len(EVIL_CASES), f"driver faults/revocations: {dfaults}")
    victims = events(s, "DRV_VICTIM")
    changed = [v for v in victims if v["value"] not in ("11", "22")]
    check(victims and not changed, f"victim pages changed: {victims}")
    kills = len(re.findall(r"proc: evildrv \(pid \d+\) exited, status 0x9", s))
    check(kills == len(EVIL_CASES), f"{kills} evildrv processes killed")
    return (f"{len(EVIL_CASES)} attacks from user space (write/read a never-granted page, overrun into the guard "
            f"page, use after close): {len(faults)} VT-d faults logged from edu ({sid:04x}), each driver revoked "
            f"and killed, {len(victims)} victim pages unchanged; legitimate DMA through the granted buffer works")


@scenario
def malicious_dma_control():
    script = "evildrv write-phys\nevildrv read-phys\ndrvctl\necho autorun-done\n"
    s = run("evil-off", script, machine=Q35, extra=["-device", "edu"], network=False)
    no_panic(s)
    no_faults(s)
    victims = events(s, "DRV_VICTIM")
    reached = [v for v in victims if v["value"] == "5a"]
    leaked = [e for e in events(s, "EVIL") if e.get("case") == "read-phys" and e.get("observed") == "34"]
    check(reached and leaked, f"without an IOMMU the attack should reach memory: victims {victims}, "
                              f"reads {events(s, 'EVIL')}")
    return "without an IOMMU the same user-space programming overwrote a victim page and read another (control)"


@scenario
def iommu_drivers():
    nv = blank(WORK / "iommu.img", 64)
    s = run("iommu", "drvctl wait nvme0 user\ndrvctl wait vnet0 user\nnetwait 60\n"
            "blktest write nvme0 10 3000 5\nblktest verify nvme0 10 3000 5\nping 10.0.2.2 3\n"
            "cat /dev/iommu\ndrvctl\necho autorun-done\n", machine=IOMMU_DEV, extra=nvme_args(nv))
    no_panic(s)
    no_faults(s)
    check("remapping=1" in s, "the IOMMU is not active")
    ops = re.findall(r"BLKTEST (\w+) dev=nvme0 sectors=3000 bad=0", s)
    check(ops == ["write", "verify"], "NVMe I/O under the IOMMU failed:\n" + s[-2500:])
    check("3 sent, 3 received" in s, "ping under the IOMMU failed")
    doms = re.findall(r'iommu-domain did=\d+ name="(nvme0 pid \d+|vnet0 pid \d+)" devices=1', s)
    check(any(d.startswith("nvme0") for d in doms), f"no per-driver NVMe domain: {doms}")
    return f"per-driver domains {doms}; NVMe I/O verified and ping 3/3 with the VT-d model on; 0 faults"


@scenario
def giveup_fallback():
    nv = blank(WORK / "giveup.img", 64)
    s = run("giveup", "drvctl wait nvme0 user\ndrvctl crash nvme0 1 always\n"
            "blktest write nvme0 10 2000 5\nblktest verify nvme0 10 2000 5\ndrvctl\necho autorun-done\n",
            extra=nvme_args(nv), network=False, timeout=600)
    no_panic(s)
    check("@@DRVSUP_GIVEUP name=nvme0 fallback=0" in s, "the supervisor did not give up:\n" + s[-3000:])
    check("@@DRV_FALLBACK name=nvme0" in s, "no fallback to the in-kernel driver")
    ops = re.findall(r"BLKTEST (\w+) dev=nvme0 sectors=2000 bad=0", s)
    check(ops == ["write", "verify"], "I/O after the fallback failed:\n" + s[-2500:])
    nv0 = drivers_line(s, "nvme0")
    check(nv0.get("state") == "kernel", f"nvme0 {nv0}")
    starts = len([e for e in events(s, "DRVSUP_START") if e["name"] == "nvme0"])
    return (f"{starts} driver starts, each crashing on the replayed request; the supervisor gave up and the "
            f"in-kernel driver took the device back and completed the waiting write; 2000 sectors verify")


@scenario
def kernel_option():
    nv = blank(WORK / "kopt.img", 64)
    s = run("kopt", "netwait 60\nblktest write nvme0 10 2000 3\nblktest verify nvme0 10 2000 3\n"
            "ping 10.0.2.2 3\ndrvctl\necho autorun-done\n", cmdline="drivers=kernel", extra=nvme_args(nv))
    no_panic(s)
    check("drivers mode=kernel" in s and "@@DRV_BIND" not in s, "a device was offered with drivers=kernel")
    check("drvsup: supervising 0 driver(s)" in s, "the supervisor started drivers")
    ops = re.findall(r"BLKTEST (\w+) dev=nvme0 sectors=2000 bad=0", s)
    check(ops == ["write", "verify"] and "3 sent, 3 received" in s, "in-kernel I/O failed")
    return "drivers=kernel: nothing offered, the in-kernel NVMe and virtio-net drivers serve I/O and ping"


# ---- performance --------------------------------------------------------------------------

PERF_SCRIPT = """{wait}netwait 60
bench tscmark begin
bench file /home 16 65536
blktest write nvme0 200000 16000 4
blktest verify nvme0 200000 16000 4
bench tcp 10.0.2.2 {sink} {nbytes}
bench tcprecv 10.0.2.2 {source} {nbytes}
ping 10.0.2.2 20
bench tscmark end
echo autorun-done
"""


def perf_run(mode, i, srv):
    import perf_test
    sink, source = srv.ports
    disk = gpt_disk(WORK / f"perf-{mode}-{i}.img", 160, 64)
    wait = "drvctl wait nvme0 user\ndrvctl wait vnet0 user\n" if mode == "user" else ""
    g = guest(f"perf-{mode}-{i}", PERF_SCRIPT.format(wait=wait, sink=sink, source=source, nbytes=perf_test.TCP_BYTES),
              cmdline="" if mode == "user" else "drivers=kernel", extra=nvme_args(disk))
    with g:
        _, t0 = perf_test.wait_serial(g, r"name=tscmark_begin tsc=\d+ guest_ms=\d+\s", 600)
        _, t1 = perf_test.wait_serial(g, r"name=tscmark_end tsc=\d+ guest_ms=\d+\s", 900)
        perf_test.wait_serial(g, r"^autorun-done", 60)
        s = g.serial()
    no_panic(s)
    b = {}
    for line in s.splitlines():
        if line.startswith("AURORA_BENCH "):
            d = perf_test.kv(line)
            b[d.pop("name")] = d
    hz = (int(b["tscmark_end"]["tsc"]) - int(b["tscmark_begin"]["tsc"])) / (t1 - t0)
    sec = lambda c: int(c) / hz  # noqa: E731
    f = b["file"]
    rtts = [int(x) for x in re.findall(r"reply from 10\.0\.2\.2: seq=\d+ time=(\d+) ms", s)]
    blk = {op: int(ms) for op, ms in re.findall(r"BLKTEST (\w+) dev=nvme0 sectors=16000 bad=0 crc=\w+ ms=(\d+)", s)}
    check(len(blk) == 2 and len(rtts) >= 15, f"perf run incomplete: blk {blk}, {len(rtts)} pings")
    return {
        "file_write_kib_s": int(f["bytes"]) / 1024 / sec(f["write_cyc"]),
        "file_read_kib_s": int(f["read_bytes"]) / 1024 / sec(f["read_cyc"]),
        "raw_write_kib_s": 8000 / (blk["write"] / 1000), "raw_read_kib_s": 8000 / (blk["verify"] / 1000),
        "tcp_send_kib_s": int(b["tcp_send"]["bytes"]) / 1024 / sec(b["tcp_send"]["cyc"]),
        "tcp_recv_kib_s": int(b["tcp_recv"]["bytes"]) / 1024 / sec(b["tcp_recv"]["cyc"]),
        "ping_ms": statistics.mean(rtts),
    }


@scenario
def perf():
    import perf_test
    srv = perf_test.Servers()
    out = {}
    try:
        for mode in ("kernel", "user"):
            runs = [perf_run(mode, i, srv) for i in range(RUNS)]
            out[mode] = {k: round(statistics.median(r[k] for r in runs), 1) for k in runs[0]}
            out[mode]["runs"] = runs
            print(f"  {mode}: {json.dumps({k: v for k, v in out[mode].items() if k != 'runs'})}", flush=True)
    finally:
        srv.close()
    (OUT / f"drivers-perf-smp{SMP}.json").write_text(json.dumps(out, indent=2))
    k, u = out["kernel"], out["user"]
    rel = {key: round((u[key] - k[key]) / k[key] * 100, 1) for key in k if key != "runs"}
    return ("user vs kernel (median of %d boots, %% change): " % RUNS +
            ", ".join(f"{key} {k[key]} -> {u[key]} ({rel[key]:+}%)" for key in rel))


ALL = [bind, nvme_kill_fsync, nic_kill, malicious_dma, malicious_dma_control, iommu_drivers, giveup_fallback,
       kernel_option, perf]


def main():
    names = [a for a in sys.argv[1:] if not a.startswith("-")]
    WORK.mkdir(parents=True, exist_ok=True)
    for fn in ALL:
        n = fn.__name__.replace("_", "-")
        if names and n not in names:
            continue
        if not names and n == "perf" and os.environ.get("AURORA_DRIVERS_PERF", "1") == "0":
            continue
        fn()
    ok = sum(r["ok"] for r in results)
    print(f"drivers: {ok}/{len(results)} passed (QEMU {SMP} CPU(s))", flush=True)
    (OUT / f"drivers-smp{SMP}.json").write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
