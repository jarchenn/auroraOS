#!/usr/bin/env python3
"""0.8 hardware suite: every 0.8 driver and feature that QEMU can exercise,
on the `test` build. These are emulator results; none of them says
anything about real hardware (see STATUS.md, "0.8 on real hardware").

  uefi-ovmf-boot          boot through the pinned, hash-verified OVMF (0.8c)
  panic-log-warm-reboot   a forced panic is readable after system_reset (UEFI, BIOS) (0.8b)
  udp-log-streaming       netlog=IP:PORT streams the kernel log to a host UDP socket (0.8b)
  time-hpet-tsc-rtc       HPET found, TSC calibrated, clocks agree, RTC near host time (0.8i)
  storage-irq-modes       NVMe + AHCI raw I/O with MSI-X/MSI, MSI only, INTx only (0.8d)
  gpt-partitions          host-made GPT: partitions found; damaged primary -> backup (0.8d)
  e1000e-network          the 0.4 network suite on the e1000e model (0.8g)
  hda-wav-playback        WAV through the mixer, bit-exact in QEMU's wav capture (0.8h)
  usb-hid-no-ps2          USB keyboard behind a hub + USB mouse drive the desktop, no i8042 (0.8e)
  usb-mass-storage        bulk-only transport read/write on a USB stick (0.8e)
  install-and-boot        boot from a USB stick, install to NVMe, boot NVMe alone, file survives reboot (0.8f)
  libc-tls-regression     stderr used first in a program with an 8-aligned TLS segment

Set AURORA_TEST_SMP=N to run with N CPUs. Results: build/test-results/hardware.json
"""
import json
import os
import re
import socket
import struct
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
import sounds  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

OUT = env.RESULTS
WORK = env.RESULTS / f"hw-work-smp{os.environ.get('AURORA_TEST_SMP', '1')}"  # per results dir (side-by-side runs)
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


def autorun_guest(name, script, cmdline="", extra=(), firmware="uefi", **kw):
    img = hwimage.build(WORK / f"boot-{name}.img", cmdline=cmdline, autorun_script=script,
                        bios=(firmware == "bios"))
    return Guest(img, extra=list(extra), firmware=firmware, keep_dir=OUT / f"hw-{name}", name=name, **kw)


def hwinfo(text):
    """Parses the last `cat /dev/hwinfo` block: {subsystem: [dict, ...]}."""
    out = {}
    for line in text.splitlines():
        m = re.match(r"^(nvme|ahci|blk|time|e1000e|hda|xhci|usb|usb-hid|usb-msc) (\S+=.*)$", line)
        if m:
            out.setdefault(m.group(1), []).append(dict(kv.split("=", 1) for kv in m.group(2).split()))
    return out


def no_lockdep(g):
    if "LOCKDEP:" in g.serial():
        raise GuestError("lock validator report in the serial log")


def nvme_args(path, serial="AURORA0001", bootindex=None):
    dev = f"nvme,drive=nv{serial[-1]},serial={serial}" + (f",bootindex={bootindex}" if bootindex is not None else "")
    return ["-drive", f"file={path},format=raw,if=none,id=nv{serial[-1]}", "-device", dev]


def ahci_args(path):
    return ["-device", "ahci,id=ahci", "-drive", f"file={path},format=raw,if=none,id=sa0",
            "-device", "ide-hd,drive=sa0,bus=ahci.0"]


# ---- 0.8c ------------------------------------------------------------------------

@scenario
def uefi_ovmf_boot():
    code, _ = env.ovmf()
    check("ovmf-edk2-stable202605-r1" in str(code), f"the pinned OVMF is not in use ({code})")
    g = autorun_guest("uefi", "echo autorun-done\n")
    with g:
        g.wait_for(r"AURORA_DESKTOP_READY", timeout=180, since=0)
        g.wait_for(r"autorun-done", timeout=180, since=0)
        s = g.serial()
    check("firmware UEFI x64" in s, "Limine did not report UEFI firmware")
    m = re.search(r"fb: (\d+)x(\d+), pitch", s)
    check(m, "no GOP framebuffer reported")
    check("acpi" in s and re.search(r"XSDT|xsdt", s), "ACPI tables (XSDT via the UEFI configuration table) not seen")
    check("AURORA_DESKTOP_READY" in s, "desktop did not start")
    no_lockdep(g)
    return (f"pinned OVMF {Path(code).parent.parent.name}: UEFI boot, GOP {m.group(1)}x{m.group(2)}, "
            f"UEFI memory map, RSDP/XSDT, desktop ready")


# ---- 0.8b ------------------------------------------------------------------------

PANIC_SCRIPT = """echo autorun-start
cat /dev/pstore
grep -q "ended in a panic" /dev/pstore && echo pstore-has-panic || echo panic > /dev/pstore
echo autorun-done
"""


@scenario
def panic_log_warm_reboot():
    details = []
    for fw in ("uefi", "bios"):
        g = autorun_guest(f"pstore-{fw}", PANIC_SCRIPT, firmware=fw, no_reboot=False)
        with g:
            g.wait_for(r"AURORA_PANIC", timeout=180, fail_on_panic=False)
            g.wait_for(r"System halted", timeout=30, fail_on_panic=False)
            mark = len(g.serial())
            g.command("system_reset")
            g.wait_for(r"pstore: previous boot #\d+ ended in a panic", timeout=180, since=mark, fail_on_panic=False)
            m = g.wait_for(r"pstore\| pstore: forced panic requested by pid (\d+)", timeout=30, since=mark,
                           fail_on_panic=False)
            done = g.wait_for(r"pstore-has-panic", timeout=120, since=mark, fail_on_panic=False)
            time.sleep(2)
            s = g.serial()[mark:]
            after = g.serial()[done.end():]
        check("--- panic report ---" in s and "backtrace:" in s, f"{fw}: /dev/pstore did not show the report")
        check("--- last kernel log ---" in s, f"{fw}: the previous boot's log is missing")
        check("AURORA_PANIC" not in after, f"{fw}: the second boot panicked as well")
        details.append(f"{fw}: report of pid {m.group(1)}'s forced panic + previous log read back")
    return "; ".join(details) + " after QMP system_reset (64 KiB at phys 0x3000000)"


@scenario
def udp_log_streaming():
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    u.bind(("127.0.0.1", 0))
    u.settimeout(0.5)
    port = u.getsockname()[1]
    marker = f"netlog-marker-{os.getpid()}"
    g = autorun_guest("netlog", f"sleep 3\necho {marker} > /dev/console\necho autorun-done\n",
                      cmdline=f"netlog=10.0.2.2:{port}", network=True)
    got, packets = b"", 0
    with g:
        g.wait_for(r"autorun-done", timeout=180)
        t0 = time.time()
        while time.time() - t0 < 20 and marker.encode() not in got:
            try:
                got += u.recv(65536)
                packets += 1
            except socket.timeout:
                pass
        serial = g.serial()
    u.close()
    text = got.decode(errors="replace")
    check("AURORA_BOOT_OK" in text, "the boot log did not arrive over UDP")
    check(marker in text, "a line logged after boot did not arrive over UDP")
    check("Aurora OS" in text[:300], "the stream does not start at the beginning of the log")
    milestones = re.findall(r"AURORA_MILESTONE \w+", serial)
    missing = [m for m in milestones if m not in text]
    check(milestones and not missing, f"boot milestones missing from the UDP stream: {missing}")
    dropped = re.findall(r"\[netlog: (\d+) bytes dropped\]", text)
    check(not dropped, f"the stream reported dropped bytes: {dropped}")
    return f"{packets} datagrams, {len(got)} bytes: boot log from the first line, then the marker logged at runtime"


# ---- 0.8i ------------------------------------------------------------------------

@scenario
def time_hpet_tsc_rtc():
    g = autorun_guest("time", "echo autorun-done\n")
    host_before = time.time()
    with g:
        m = g.wait_for(r"@@TIME hpet=(\d) period_fs=(\d+) tsc_khz=(\d+) invariant=(\d)", timeout=120)
        r = g.wait_for(r"@@RTC epoch=(\d+)", timeout=60, since=0)
        g.wait_for(r"@@TIMECHECK_START", timeout=120, since=0)
        t_start = time.time()
        c = g.wait_for(r"@@TIMECHECK pit_us=(\d+) hpet_us=(\d+) tsc_us=(\d+)", timeout=120, since=0)
        host_us = (time.time() - t_start) * 1e6
    host_after = time.time()
    check(m.group(1) == "1", "HPET not found")
    pit, hp, tsc = (int(c.group(i)) for i in (1, 2, 3))
    check(abs(tsc - hp) <= 0.02 * hp, f"HPET {hp} us and TSC {tsc} us disagree")
    # The host sees the two markers through a polled serial file (50 ms).
    check(abs(host_us - hp) <= 0.25 * hp + 200000, f"HPET {hp} us but the host measured {host_us:.0f} us")
    rtc = int(r.group(1))
    check(host_before - 30 <= rtc <= host_after + 5, f"RTC {rtc} is not near host time {int(host_before)}")
    return (f"HPET period {m.group(2)} fs; TSC {int(m.group(3)) // 1000} MHz calibrated against it, invariant={m.group(4)} "
            f"(QEMU's qemu64 CPU does not advertise it); over {hp} us of HPET time: TSC {tsc} us, host {host_us:.0f} us, "
            f"PIT ticks {pit} us; RTC within {abs(rtc - host_before):.0f} s of the host clock")


# ---- 0.8d ------------------------------------------------------------------------

STORAGE_SCRIPT = """blktest write nvme0 100 3000 7
blktest verify nvme0 100 3000 7
blktest write ahci0 50 1500 9
blktest verify ahci0 50 1500 9
cat /dev/hwinfo
echo autorun-done
"""


@scenario
def storage_irq_modes():
    out = []
    for opt, want_nvme, want_ahci in (("", "msix", "msi"), ("pci=nomsix", "intx", "msi"), ("pci=nomsi", "intx", "intx")):
        nv, sa = blank(WORK / "nvme.img", 64), blank(WORK / "sata.img", 64)
        # the in-kernel NVMe driver's interrupt modes and counters: nvmed (2.0c)
        # binding mid-test would carry the I/O and the flush (D-INT-9)
        g = autorun_guest(f"storage{opt.replace('=', '-')}", STORAGE_SCRIPT, cmdline=f"{opt} drivers=kernel".strip(),
                          extra=nvme_args(nv) + ahci_args(sa))
        with g:
            g.wait_for(r"autorun-done", timeout=240)
            s = g.serial()
        no_lockdep(g)
        ok = re.findall(r"@@BLKTEST op=(\w+) dev=(\w+) sectors=(\d+) bad=0 crc=(\w+)", s)
        check(len(ok) == 4, f"{opt or 'default'}: block tests failed: {ok}")
        check(ok[0][3] == ok[1][3] and ok[2][3] == ok[3][3], "write/verify CRCs differ")
        hi = hwinfo(s)
        nvme, ahci = hi["nvme"][-1], hi["ahci"][-1]
        check(nvme["irq"] == want_nvme and ahci["irq"] == want_ahci,
              f"{opt or 'default'}: modes nvme={nvme['irq']} ahci={ahci['irq']}, want {want_nvme}/{want_ahci}")
        check(nvme["irq_missed"] == "0" and ahci["irq_missed"] == "0", f"{opt}: completions without interrupt")
        cmds = int(nvme["admin"]) + int(nvme["io0"]) + int(nvme["io1"])
        check(int(nvme["irq_waits"]) == cmds, f"{opt}: {nvme['irq_waits']} interrupt waits for {cmds} NVMe commands")
        check(int(ahci["irq_waits"]) == int(ahci["cmds"]), f"{opt}: AHCI waits {ahci['irq_waits']} != {ahci['cmds']}")
        check(int(nvme["prp_lists"]) > 0, "no command used a PRP list")
        # Merge 0.8+0.9: blktest's AURORA_BLK_FLUSH reaches the device as an
        # NVM Flush (the write-cache model behind crashcheck --device nvme).
        check(int(nvme["flushes"]) > 0 and nvme["flush_errors"] == "0",
              f"{opt}: NVMe flushes={nvme['flushes']} errors={nvme['flush_errors']}")
        if want_nvme == "msix":
            check(int(nvme["irq1"]) > 0 and int(nvme["irq0"]) > 0, "MSI-X vectors 0 and 1 did not both fire")
        out.append(f"{opt or 'default'}: NVMe {want_nvme} ({cmds} cmds, {nvme['prp_lists']} with PRP lists, "
                   f"{nvme['ioq']} I/O queue pairs, {nvme['flushes']} flushes, vwc={nvme['vwc']}), "
                   f"AHCI {want_ahci} ({ahci['cmds']} cmds)")
    return "; ".join(out) + "; every completion was preceded by its interrupt"


def guid_bytes(s):
    import uuid
    return uuid.UUID(s).bytes_le


ESP = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"
AURORA = "6A5B3C2D-8E1F-4A7B-9C0D-41555230524F"
LINUX = "0FC63DAF-8483-4772-8E79-3D69D8477DE4"


def write_gpt(path, sectors, parts, damage_primary=False):
    """An independent (Python) GPT writer, so the kernel parser is checked
    against a table it did not produce."""
    ents = bytearray(128 * 128)
    for i, (t, first, last, name) in enumerate(parts):
        e = guid_bytes(t) + bytes([i + 1] * 16) + struct.pack("<QQQ", first, last, 0) + name.encode("utf-16-le")
        ents[i * 128:i * 128 + len(e)] = e
    ecrc = zlib.crc32(bytes(ents)) & 0xFFFFFFFF

    def header(my, alt, ent_lba):
        h = bytearray(struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, my, alt, 34, sectors - 34,
                                  bytes(range(16)), ent_lba, 128, 128, ecrc))
        h[16:20] = struct.pack("<I", zlib.crc32(bytes(h)) & 0xFFFFFFFF)
        return bytes(h) + bytes(512 - len(h))

    mbr = bytearray(512)
    mbr[446:462] = bytes([0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF]) + struct.pack("<II", 1, min(sectors - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xaa"
    with open(path, "r+b") as f:
        f.write(mbr)
        primary = header(1, sectors - 1, 2)
        if damage_primary:
            primary = primary[:24] + b"\xff" + primary[25:]
        f.write(primary)
        f.write(ents)
        f.seek((sectors - 33) * 512)
        f.write(ents)
        f.write(header(sectors - 1, 1, sectors - 33))


@scenario
def gpt_partitions():
    sectors = 64 * 2048
    parts = [(ESP, 2048, 10239, "esp"), (LINUX, 10240, 20479, "linux"), (AURORA, 20480, sectors - 40, "aurora")]
    out = []
    for damaged in (False, True):
        nv = blank(WORK / "gpt-disk.img", 64)
        write_gpt(nv, sectors, parts, damage_primary=damaged)
        # OVMF repairs a damaged primary GPT from the backup before the OS
        # runs (edk2's partition driver), so the damaged case boots through
        # SeaBIOS, which leaves the disk alone.
        g = autorun_guest(f"gpt-{'bios' if damaged else 'uefi'}",
                          "blktest info nvme0p2\ncat /dev/disks\necho autorun-done\n",
                          extra=nvme_args(nv), firmware="bios" if damaged else "uefi")
        with g:
            g.wait_for(r"autorun-done", timeout=180)
            s = g.serial()
        found = re.findall(r"@@BLK_PART name=(\S+) first=(\d+) sectors=(\d+) aurora=(\d) esp=(\d)", s)
        want = [("nvme0p1", "2048", "8192", "0", "1"), ("nvme0p2", "10240", "10240", "0", "0"),
                ("nvme0p3", "20480", str(sectors - 40 - 20480 + 1), "1", "0")]
        check(found == want, f"partitions {found}, want {want}")
        check(("using the backup" in s) == damaged, "backup-header use not reported as expected")
        check(re.search(r"BLKTEST info name=nvme0p2 sectors=10240 flags=4 parent=nvme0 first=10240", s),
              "partition info ioctl wrong")
        m = re.search(r"vfs: /home is on (\S+) \((.*?)\)", s)
        check(m and m.group(1) == "nvme0p3", "/home was not put on the Aurora partition")
        out.append(("damaged primary, backup used (SeaBIOS boot)" if damaged else "primary header (UEFI boot)")
                   + ": 3 partitions, /home on nvme0p3")
    return "; ".join(out) + " (table written by an independent Python GPT writer)"


# ---- 0.8g ------------------------------------------------------------------------

@scenario
def e1000e_network():
    import subprocess
    env_ = dict(os.environ, AURORA_TEST_NIC="e1000e")
    r = subprocess.run([sys.executable, str(Path(__file__).parent / "network_test.py")], env=env_,
                       capture_output=True, text=True, timeout=1800)
    lines = [l for l in r.stdout.splitlines() if l.startswith(("PASS", "FAIL", "SKIP", "network:"))]
    check(r.returncode == 0, "network suite on e1000e failed:\n" + "\n".join(lines))
    # Interrupt mode and counters from a short session.
    os.environ["AURORA_TEST_NIC"] = "e1000e"
    try:
        g = autorun_guest("e1000e", "sleep 2\nping 10.0.2.2 3\ncat /dev/hwinfo\necho autorun-done\n", network=True)
        with g:
            g.wait_for(r"autorun-done", timeout=180)
            s = g.serial()
    finally:
        os.environ.pop("AURORA_TEST_NIC", None)
    e = hwinfo(s).get("e1000e", [{}])[-1]
    check(e.get("irq") == "msix" and int(e.get("irqs", 0)) > 0 and int(e.get("rx", 0)) > 0,
          f"e1000e statistics {e}")
    summary = [l for l in lines if l.startswith("network:")]
    return f"{summary[0] if summary else '?'} on the 82574L model; MSI-X, {e['irqs']} interrupts, {e['rx']} frames received"


# ---- 0.8h ------------------------------------------------------------------------

def audio_args(wav, trace_log):
    # QEMU traces hda-codec's "overrun": its output callback found the 8 KiB
    # transfer buffer full and dropped all of it. That happens when QEMU's
    # main loop stalls for more than ~40 ms (host load); the guest cannot
    # see it. The trace lets the check below tell it from a guest fault.
    return ["-audiodev", f"wav,id=snd0,path={wav},out.frequency=48000,out.channels=2,out.format=s16",
            "-device", "intel-hda", "-device", "hda-duplex,audiodev=snd0",
            "-trace", "hda_audio_overrun", "-trace", "hda_audio_running", "-D", str(trace_log)]


QEMU_HDA_BLOCK = 2048  # frames in hda-codec's transfer buffer (B_SIZE, 8 KiB of 16-bit stereo)


def match_stream(frames, start, ref, probe=16):
    """Runs (capture index, ref index, length) of `ref` in `frames` from
    `start` on, in capture order, each bit-exact. A 16-frame window of the
    capture names its position in `ref`: the earliest place at or after
    the end of the previous run where `ref` has that window. Every frame of
    the test sound is unique (sounds.test_samples); the mixed stream of
    media's audio-mix is not (silent stretches where a client has not
    started or has ended, and the other file alone). Stops at the first
    window that is not a later part of `ref`.

    A run is never anchored on an all-silent window: such a window names
    no position (the capture's leading silence was taken for ref frame
    12272, and the real start, ref 0, then looked out of order: audio-mix,
    merge run at -smp 4). Runs still extend through silence that matches
    exactly."""
    import bisect
    silent = ((0, 0),) * probe
    idx = {}
    for j in range(len(ref) - probe + 1):
        w = tuple(ref[j:j + probe])
        if w != silent:
            idx.setdefault(w, []).append(j)

    def find(i, after):
        js = idx.get(tuple(frames[i:i + probe]))
        if not js:
            return None
        k = bisect.bisect_left(js, after)
        return js[k] if k < len(js) else None

    i = start
    while i <= len(frames) - probe and find(i, 0) is None:
        i += 1
    runs = []
    while i <= len(frames) - probe:
        after = runs[-1][1] + runs[-1][2] if runs else 0
        j = find(i, after)
        if j is None:
            # silence the guest inserted (underrun), then the sound resumes
            k = i
            while k < len(frames) and frames[k] == (0, 0):
                k += 1
            if k == i or k > len(frames) - probe or find(k, after) is None:
                break
            i = k
            continue
        n = 0
        while i + n < len(frames) and j + n < len(ref) and frames[i + n] == ref[j + n]:
            n += 1
        runs.append((i, j, n))
        i += n
    return runs


def check_stream(runs, ref, what):
    """What the guest plays is `ref` in order, bit-exact, with silence
    inserted where its ring ran empty (an underrun plays silence, by design;
    the data is kept). QEMU's capture of that may lack whole blocks of
    QEMU_HDA_BLOCK frames (its overruns). So between two exact runs the
    capture holds only silence, and the frames missing from `ref` there
    come out of k dropped blocks; when they are not exactly k blocks with
    nothing in between, the guest must have inserted silence there.
    Returns (exact frames, QEMU blocks needed, guest silences needed)."""
    check(runs, f"{what}: the test sound is not in QEMU's capture")
    blocks = silences = 0
    # Silence at the start or end of ref cannot be told apart from the
    # capture's own silence around the sound, so only the sounding part
    # counts as missing there (audio-mix: the mixed stream begins with
    # 4097 silent frames; a run anchored at ref 4082 is not two dropped
    # blocks).
    first = next((j for j, f in enumerate(ref) if f != (0, 0)), len(ref))
    last = next((j + 1 for j in range(len(ref) - 1, -1, -1) if ref[j] != (0, 0)), 0)
    if runs[0][1] > first:  # a drop took the start (and some of the silence before it)
        blocks += -(-(runs[0][1] - first) // QEMU_HDA_BLOCK)
    for (ia, ja, na), (ib, jb, nb) in zip(runs, runs[1:]):
        missing, inserted = jb - (ja + na), ib - (ia + na)
        k = -(-missing // QEMU_HDA_BLOCK)
        blocks += k
        if inserted or missing != k * QEMU_HDA_BLOCK:
            silences += 1
    end = runs[-1][1] + runs[-1][2]
    if end < last:
        blocks += -(-(last - end) // QEMU_HDA_BLOCK)
    return sum(r[2] for r in runs), blocks, silences


# QEMU's hda-codec (timer mode) keeps an 8 KiB buffer between the DMA engine
# and the audio backend; when the backend falls behind (a loaded host) it
# throws the full buffer away and logs hda_audio_overrun. Each such event
# removes exactly this many frames from the capture.
QEMU_HDA_DROP_FRAMES = 8192 // 4


def match_with_gaps(frames, start, ref, min_gap=64, drops=0):
    """Matches ref against frames from `start`, allowing runs of at least
    min_gap silent frames between reference frames, and up to `drops`
    holes of exactly QEMU_HDA_DROP_FRAMES frames (QEMU's own overruns, as
    its trace reports them). Returns (gaps, end, error, drops_used)."""
    i, j, gaps, used = start, 0, 0, 0
    while j < len(ref):
        if i >= len(frames):
            return gaps, i, f"capture ends after {j} of {len(ref)} frames", used
        if frames[i] == ref[j]:
            i += 1
            j += 1
            continue
        k = i
        while k < len(frames) and frames[k] == (0, 0):
            k += 1
        if k - i >= min_gap and k < len(frames) and frames[k] == ref[j]:
            gaps += 1
            i = k
            continue
        d = QEMU_HDA_DROP_FRAMES
        if used < drops and j + d < len(ref) and frames[i:i + 16] == ref[j + d:j + d + 16]:
            used += 1  # exactly one QEMU buffer (what hda_audio_overrun threw away) is missing here
            j += d
            continue
        exact = sum(1 for a, b in zip(frames[start:start + len(ref)], ref) if a == b)
        return gaps, i, (f"frame {j} of {len(ref)} differs: got {frames[i]}, want {ref[j]} "
                         f"({exact} of {len(ref)} positionally exact)"), used
    return gaps, i, None, used


@scenario
def hda_wav_playback():
    wav = WORK / "capture.wav"
    trace = WORK / "qemu-hda-trace.log"
    for f in (wav, trace):
        if f.exists():
            f.unlink()
    script = ("sleep 1\nplay /system/share/sounds/test.wav\nplay -v 50 /system/share/sounds/test.wav\n"
              "play -s\ncat /dev/hwinfo\necho autorun-done\n")
    g = autorun_guest("hda", script, extra=audio_args(wav, trace))
    with g:
        g.wait_for(r"@@MIXER_READY", timeout=180)
        g.wait_for(r"autorun-done", timeout=180)
        time.sleep(0.5)
        s = g.serial()
    no_lockdep(g)
    m = re.search(r"@@HDA codec=(\S+) widgets=(\d+) pins=(\d+) dacs=(\d+) path=(\S+)", s)
    check(m, "no codec path found")
    plays = re.findall(r"@@PLAY frames=(\d+) crc=(\w+)", s)
    check(len(plays) == 2 and plays[0][0] == "48000", f"play results {plays}")
    hd = hwinfo(s).get("hda", [{}])[-1]
    underruns = int(hd.get("underruns", 0))
    rate, ch, bits, frames = sounds.read_wav(wav)
    check(rate == 48000 and ch == 2 and bits == 16, f"capture format {rate}/{ch}/{bits}")
    tlog = trace.read_text(errors="replace") if trace.exists() else ""
    # hda_audio_running (stream start/stop) shows that tracing works at all.
    check("hda_audio_running" in tlog, f"no QEMU hda trace in {trace}")
    overruns = tlog.count("hda_audio_overrun")
    ref = sounds.test_samples()
    runs = match_stream(frames, 0, ref)
    exact, blocks, sil = check_stream(runs, ref, "100 %")

    def half(v):
        return int(v * 50 / 100) if v >= 0 else -int(-v * 50 / 100)
    ref50 = [(half(l), half(r)) for l, r in ref]
    runs2 = match_stream(frames, runs[-1][0] + runs[-1][2], ref50)
    exact2, blocks2, sil2 = check_stream(runs2, ref50, "50 % volume")
    # Everything else in the capture is silence.
    pos = 0
    for i, j, n in runs + runs2 + [(len(frames), 0, 0)]:
        bad = next((k for k in range(pos, i) if frames[k] != (0, 0)), None)
        check(bad is None, f"capture frame {bad} is neither silence nor the next frame of the sound")
        pos = i + n
    # Frames may be missing only where QEMU reported dropping a block, and
    # silence may interrupt a play only where the guest counted an underrun
    # (one underrun is always the gap between the two plays).
    check(blocks + blocks2 <= overruns,
          f"{len(ref) - exact} + {len(ref50) - exact2} frames missing, {blocks + blocks2} QEMU block(s) needed, "
          f"but QEMU traced {overruns} hda-codec overrun(s)")
    check(sil + sil2 <= max(0, underruns - 1),
          f"{sil + sil2} silence gap(s) inside the plays, but the guest counted {underruns} underrun(s) "
          f"(one is the gap between the plays)")
    if blocks + blocks2 or sil + sil2:
        what = (f"{exact} + {exact2} of 2 x 48000 frames (100 % and 50 % volume) in QEMU's 48 kHz wav capture, "
                f"each bit-exact and in order; the rest under host load: {blocks + blocks2} {QEMU_HDA_BLOCK}-frame "
                f"block(s) dropped by QEMU ({overruns} traced overrun(s)), {sil + sil2} underrun silence(s) "
                f"played by the guest")
    else:
        what = "48000 frames at 100 % and at 50 % volume bit-exact in QEMU's 48 kHz wav capture"
    return (f"codec {m.group(1)} ({m.group(2)} widgets, {m.group(3)} pins, {m.group(4)} DACs, path {m.group(5)}); "
            f"{what}; "
            f"irq {hd.get('irq')}, {hd.get('irqs')} interrupts, {underruns} buffer-empty restart(s)")


# ---- 0.8e ------------------------------------------------------------------------

USB_HID = ["-machine", "i8042=off", "-device", "qemu-xhci,id=xhci",
           "-device", "usb-hub,id=hub,bus=xhci.0,port=1",
           "-device", "usb-kbd,id=ukbd,bus=xhci.0,port=1.2",
           "-device", "usb-mouse,id=umouse,bus=xhci.0,port=2"]


def open_terminal(g):
    g.wait_for(r"AURORA_DESKTOP_READY", timeout=240, since=0)
    time.sleep(0.5)
    g.key("ret")  # dismiss Welcome
    time.sleep(0.3)
    s = g.mark()
    g.key("ctrl", "1")
    g.wait_for(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=30, since=s)
    time.sleep(0.3)


def run_cmd(g, cmd, expect=None, timeout=60):
    since = g.mark()
    g.type_text(cmd + "\n")
    g.wait_for(r"@@TERM aurora:\S*\$ " + re.escape(cmd) + r"\s*$", timeout=timeout, since=since)
    if expect:
        return g.wait_for(expect, timeout=timeout, since=since)
    return None


@scenario
def usb_hid_no_ps2():
    # QEMU's own view of the USB input path: a full HID event queue means
    # QEMU dropped injected keys; an xHCI transfer error is what the driver
    # must recover from (merge 0.8+0.9: it used to stop re-arming the
    # endpoint after one, and the keyboard went silent).
    trace = WORK / "usb-trace.log"
    WORK.mkdir(parents=True, exist_ok=True)
    if trace.exists():
        trace.unlink()
    g = Guest(env.BUILD / "test" / "aurora.img", keep_dir=OUT / "hw-usb-hid", name="usb-hid",
              extra=USB_HID + ["-trace", "enable=hid_kbd_queue_full", "-trace", "enable=usb_xhci_xfer_error",
                               "-D", str(trace)])

    def qemu_view():
        t = trace.read_text(errors="replace") if trace.exists() else ""
        return f"QEMU: {t.count('hid_kbd_queue_full')} HID queue-full, {t.count('usb_xhci_xfer_error')} xHCI transfer error(s)"
    with g:
        g.wait_for(r"ps2: controller not responding", timeout=120, since=0)
        kb = g.wait_for(r"@@USB_HID slot=\d+ kind=keyboard mode=boot parsed=1 mods=(\S+) keys=(\S+)", timeout=120,
                        since=0)
        ms = g.wait_for(r"@@USB_HID slot=\d+ kind=mouse mode=(\w+) buttons=(\d+) x=\S+ y=\S+ wheel=(\S+)",
                        timeout=120, since=0)
        s0 = g.serial()
        check(re.search(r"@@USB_DEV slot=\d+ port=\d+ hubport=2 depth=1 vid=0627", s0),
              "the keyboard was not found behind the hub")
        open_terminal(g)
        try:
            run_cmd(g, "echo usb-keyboard-OK", r"@@TERM usb-keyboard-OK")
        except GuestError as e:
            raise GuestError(f"{qemu_view()}; {e}") from None
        # Mouse: motion must reach the display server's cursor.
        c0 = [m for m in re.finditer(r"@@CURSOR x=(\d+) y=(\d+)", g.serial())][-1]
        g.mouse_move(40, 30)
        c1 = g.wait_for(r"@@CURSOR x=(\d+) y=(\d+)", timeout=20)
        moved = (int(c1.group(1)) - int(c0.group(1)), int(c1.group(2)) - int(c0.group(2)))
        check(moved[0] > 0 and moved[1] > 0, f"cursor did not follow the USB mouse: {moved}")
        since = g.mark()
        g.mouse_wheel(2)
        g.wait_for(r"@@USB_INPUT type=2 .* wheel=1", timeout=20, since=since)
        no_lockdep(g)
    check(ms.group(1) == "report", "the mouse did not use the report protocol")
    return (f"no PS/2 controller (i8042=off); keyboard behind a full-speed hub, boot protocol (descriptor parsed: "
            f"modifiers {kb.group(1)}, keys {kb.group(2)}); Terminal opened and a command typed over USB; mouse in "
            f"report protocol ({ms.group(2)} buttons, wheel {ms.group(3)}) moved the cursor by {moved} and scrolled; "
            f"{qemu_view()}")


@scenario
def usb_mass_storage():
    stick = blank(WORK / "stick.img", 64)
    g = autorun_guest("usb-msc", "blktest write usb0 10 2000 5\nblktest verify usb0 10 2000 5\ncat /dev/hwinfo\n"
                                 "echo autorun-done\n",
                      extra=["-device", "qemu-xhci,id=xhci", "-drive", f"file={stick},format=raw,if=none,id=stick",
                             "-device", "usb-storage,bus=xhci.0,drive=stick"])
    with g:
        g.wait_for(r"autorun-done", timeout=240)
        s = g.serial()
    ok = re.findall(r"@@BLKTEST op=(\w+) dev=usb0 sectors=2000 bad=0 crc=(\w+)", s)
    check(len(ok) == 2 and ok[0][1] == ok[1][1], f"USB stick I/O failed: {ok}")
    msc = hwinfo(s).get("usb-msc", [{}])[-1]
    check(msc.get("errors") == "0", f"transport errors: {msc}")
    # The bytes really reached the image file at the right offset.
    with open(stick, "rb") as f:
        f.seek(10 * 512)
        data = f.read(2000 * 512)
    check(zlib.crc32(data) & 0xFFFFFFFF == int(ok[0][1], 16), "the image file does not hold what was written")
    return f"2000 sectors written and verified through bulk-only transport ({msc.get('cmds')} SCSI commands); the host image file matches"


# ---- 0.8f ------------------------------------------------------------------------

@scenario
def install_and_boot():
    target = blank(WORK / "internal.img", 256)
    stick_img = hwimage.build(WORK / "live-stick.img", autorun_script=(
        "echo autorun-start\ninstall --list\ninstall --yes nvme0 && poweroff\n"))
    usb = ["-device", "qemu-xhci,id=xhci", "-machine", "i8042=off",
           "-device", "usb-kbd,bus=xhci.0", "-device", "usb-mouse,bus=xhci.0"]
    # 1. live system from the USB stick (no IDE disk), install to NVMe
    live = Guest(stick_img, boot_disk=False, keep_dir=OUT / "hw-install-live", name="live",
                 extra=usb + ["-drive", f"file={stick_img},format=raw,if=none,id=stick,snapshot=on",
                              "-device", "usb-storage,bus=xhci.0,drive=stick,bootindex=0"] + nvme_args(target))
    with live:
        live.wait_for(r"@@BLK_DISK name=usb0", timeout=240, since=0)
        m = live.wait_for(r"@@INSTALL ok=1 disk=nvme0 esp_first=(\d+) os_first=(\d+) os_sectors=(\d+) crc=(\w+)",
                          timeout=300, since=0)
        deadline = time.time() + 120
        while live.alive() and time.time() < deadline:
            time.sleep(0.5)
        check(not live.alive(), "the live system did not power off after installing")
        no_lockdep(live)
    # 2. boot the internal disk alone, save a file, power off
    text = f"saved-on-nvme-{os.getpid()}"
    for round_ in (1, 2):
        g = Guest(stick_img, boot_disk=False, keep_dir=OUT / f"hw-install-boot{round_}", name=f"boot{round_}",
                  extra=usb + nvme_args(target, bootindex=0))
        with g:
            h = g.wait_for(r"@@HOME dev=(\S+) formatted=(\d)", timeout=300, since=0)
            check(h.group(1) == "nvme0p2", f"/home on {h.group(1)}")
            check(h.group(2) == ("1" if round_ == 1 else "0"), "PFS formatted at the wrong time")
            check("/dev/boot/autorun" not in g.serial(), "the installed system ran the live stick's script")
            open_terminal(g)
            if round_ == 1:
                run_cmd(g, f"echo {text} > /home/hwtest.txt")
                run_cmd(g, "cat /home/hwtest.txt", r"@@TERM " + re.escape(text))
                since = g.mark()
                g.type_text("poweroff\n")
                deadline = time.time() + 60
                while g.alive() and time.time() < deadline:
                    time.sleep(0.3)
                check(not g.alive(), "poweroff did not stop QEMU")
            else:
                run_cmd(g, "cat /home/hwtest.txt", r"@@TERM " + re.escape(text))
            no_lockdep(g)
    return (f"booted from usb-storage (OVMF), installed GPT + FAT32 ESP (LBA {m.group(1)}) + Aurora partition "
            f"({int(m.group(3)) // 2048} MiB), files verified (crc {m.group(4)}); NVMe booted with the stick removed, "
            f"/home formatted on nvme0p2, a file saved there was intact after a power cycle; typed on a USB keyboard")


@scenario
def libc_tls_regression():
    # Merge 0.8+0.9: every program is a static PIE at a random base now, so
    # the TLS image comes through AT_BASE; tlsalign covers a 64-aligned
    # segment (stderrtest/install: 8-aligned; posixtest: 16-aligned), each
    # run twice so two different load biases are exercised.
    g = autorun_guest("tls", "stderrtest\nstderrtest mixed\ninstall --list\ntlsalign\ntlsalign\n"
                      "echo autorun-done\n")
    with g:
        g.wait_for(r"autorun-done", timeout=180)
        s = g.serial()
    check("stderrtest: ok" in s and "stderrtest: then stderr" in s, "stderr output missing")
    check(s.count("tlsalign: ok") == 2 and "tlsalign: FAIL" not in s,
          "tlsalign: " + (re.search(r"tlsalign: FAIL[^\n]*", s) or re.search(r"$", s)).group(0))
    check("segmentation fault" not in s, "a program crashed")
    return ("stderr works as the first stdio use; install (8-aligned TLS segment) runs; a 64-aligned TLS "
            "segment is laid out right in the main thread and a second thread, under two PIE load biases")


ALL = [uefi_ovmf_boot, panic_log_warm_reboot, udp_log_streaming, time_hpet_tsc_rtc, storage_irq_modes,
       gpt_partitions, e1000e_network, hda_wav_playback, usb_hid_no_ps2, usb_mass_storage, install_and_boot,
       libc_tls_regression]


def main():
    names = sys.argv[1:]
    OUT.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)
    for fn in ALL:
        if names and fn.__name__.replace("_", "-") not in names:
            continue
        fn()
    ok = sum(r["ok"] for r in results)
    print(f"hardware: {ok}/{len(results)} passed (QEMU {os.environ.get('AURORA_TEST_SMP', '1')} CPU(s); "
          f"emulated devices only, not real hardware)", flush=True)
    (OUT / "hardware.json").write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
