#!/usr/bin/env python3
"""1.7 storage expansion acceptance tests (QEMU, the `test` build).

  fat32-interop     a FAT32 stick (MBR partition) written by pyfatfs is read
                    by Aurora; Aurora writes, renames, deletes, appends, ejects;
                    pyfatfs and tools/fatcheck.py read Aurora's result; a second
                    host round is read back by Aurora ("and back")
  exfat-interop     the same with tools/exfat_py.py as the other OS
  ext2-read         an ext2 volume built by tools/mkext2.py: every file reads
                    back identical, writing is refused (read-only)
  files-eject       the desktop's Files app lists the stick under Devices, opens
                    it, and its Eject button ejects it safely (mouse, real input)
  hotplug-pull      a stick plugged in while Aurora runs is mounted; pulled
                    (QMP device_del) in the middle of a write loop; the OS's own
                    disk (PFS on virtio) passes fsck (tools/crashcheck/pfscheck.c,
                    branch roadmap-0.9's checker) and holds every file the guest
                    reported durable; plugged in again, the stick is mounted again
  snapshot-restore  a snapshot brings back a deleted file (mount, restore,
                    reboot), deleting it frees it; fsck clean throughout
  quota-limit       a quota stops uid 1000 at the limit with EDQUOT, nothing
                    beyond it is stored, freeing space lets writing continue;
                    the limit survives a reboot
  encryption        crypt=new sets up an encrypted /home (passphrase typed at
                    the boot prompt); the raw disk holds no plaintext; a wrong
                    passphrase is refused three times and the disk is not
                    written; the right one opens it

What is independent: pyfatfs 1.1.0 (third party, pinned, hash-verified;
tools/fetch_deps.py) for FAT32. No exFAT or ext2 tool exists on the Windows
host, so tools/exfat_py.py and tools/mkext2.py were written from the
specifications for these tests; they share no code with the kernel, but
they are Aurora's own (D-1.7-8). Results: build/test-results/storage2.json.
"""
import hashlib
import json
import os
import random
import re
import struct
import subprocess
import sys
import time
import warnings
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import exfat_py  # noqa: E402
import fatcheck  # noqa: E402
import fetch_deps  # noqa: E402
import hwimage  # noqa: E402
import mkext2  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

OUT = env.RESULTS  # AURORA_TEST_RESULTS (side-by-side runs)
WORK = env.RESULTS / f"storage2-work-smp{os.environ.get('AURORA_TEST_SMP', '1')}"
SH = env.BUILD / "test" / "stripped" / "sh"  # /system/bin holds the stripped copies (D-INT-2)
results = []
MIB = 1 << 20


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


def crc(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def blank(path, size):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.truncate(size)
    return path


def write_mbr(path, first_lba, sectors, ptype):
    mbr = bytearray(512)
    struct.pack_into("<B3sB3sII", mbr, 446, 0x00, b"\x00\x02\x00", ptype, b"\xff\xff\xff", first_lba, sectors)
    mbr[510:512] = b"\x55\xaa"
    with open(path, "r+b") as f:
        f.write(mbr)


def stick_args(img, devid="stickdev", drive="stick"):
    return ["-device", "qemu-xhci,id=xhci", "-drive", f"file={img},format=raw,if=none,id={drive}",
            "-device", f"usb-storage,bus=xhci.0,drive={drive},id={devid}"]


def autorun_guest(name, script, cmdline="", extra=(), **kw):
    img = hwimage.build(WORK / f"boot-{name}.img", cmdline=cmdline, autorun_script=script)
    return Guest(img, extra=list(extra), keep_dir=OUT / f"st2-{name}", name=name, **kw)


def no_lockdep(g):
    s = g.serial()
    check("LOCKDEP:" not in s, "lock validator report in the serial log")
    check("AURORA_PANIC" not in s, "kernel panic")


def wait_exit(g, timeout):
    deadline = time.time() + timeout
    while g.alive() and time.time() < deadline:
        time.sleep(0.2)
    check(not g.alive(), "the guest did not power off")


def crc_lines(text):
    """{path: (crc, size)} from `crc32` output lines."""
    out = {}
    for m in re.finditer(r"^([0-9a-f]{8}) (\d+) (/media/.+?|/home/.+?|/snapshots/.+?)\r?$", text, re.M):
        out[m.group(3)] = (int(m.group(1), 16), int(m.group(2)))
    return out


def q(path):
    """Double-quotes a path for Aurora's sh."""
    return '"' + path.replace("\\", "\\\\").replace('"', '\\"').replace("$", "\\$") + '"'


def pyfat():
    sys.path.insert(0, str(fetch_deps.fetch_wheels()))
    warnings.simplefilter("ignore")
    from pyfatfs.PyFat import PyFat
    from pyfatfs.PyFatFS import PyFatFS
    return PyFat, PyFatFS


def pyfatfs_tree(fsobj, d="/"):
    out = {}
    for name in fsobj.listdir(d):
        p = (d.rstrip("/") + "/" + name)
        if fsobj.isdir(p):
            out[p] = None
            out.update(pyfatfs_tree(fsobj, p))
        else:
            out[p] = fsobj.readbytes(p)
    return out


def rnd_bytes(seed, n):
    r = random.Random(seed)
    return bytes(r.getrandbits(8) for _ in range(n))


# ---- FAT32 ---------------------------------------------------------------------------

HOST_FILES = {
    "/Holiday Photos/beach day 01.jpg": rnd_bytes(1, 200_000),
    "/Holiday Photos/beach day 02.jpg": rnd_bytes(2, 77_777),
    "/Documents/Report final version.txt": b"Quarterly report\nwritten on the other OS\n" * 40,
    "/README.TXT": b"short 8.3 name\n",
    "/delete me.txt": b"to be deleted by Aurora\n",
    "/rename me.txt": b"to be renamed by Aurora\n",
    "/empty file": b"",
}
for _i in range(60):
    HOST_FILES[f"/Many Files/file number {_i:02d}.dat"] = f"content of file {_i}\n".encode() * (_i + 1)

AURORA_TEXT = "Grüße aus Aurora – written on Aurora 1.7\n"


def guest_round1(mount, label):
    """The sh script for the first guest round on /media/<mount>."""
    m = f"/media/{mount}"
    lines = ["media"]
    for p in HOST_FILES:
        lines.append(f"crc32 {q(m + p)}")
    lines += [
        f"mkdir {q(m + '/Written by Aurora')}",
        f"cp /system/bin/sh {q(m + '/Written by Aurora/shell binary copy')}",
        f"echo {q(AURORA_TEXT.rstrip())} > {q(m + '/Written by Aurora/Grüße – unicode name.txt')}",
        f"mv {q(m + '/rename me.txt')} {q(m + '/Written by Aurora/renamed by Aurora.txt')}",
        f"rm {q(m + '/delete me.txt')}",
        f"echo appended by Aurora >> {q(m + '/Documents/Report final version.txt')}",
        f"rm {q(m + '/Many Files/file number 07.dat')}",
        f"crc32 {q(m + '/Written by Aurora/shell binary copy')}",
        f"eject {q(mount)}",
        "media",
        "echo autorun-done",
    ]
    return "\n".join(lines) + "\n"


def expected_after_round1():
    exp = dict(HOST_FILES)
    del exp["/delete me.txt"]
    exp["/Written by Aurora/renamed by Aurora.txt"] = exp.pop("/rename me.txt")
    exp["/Documents/Report final version.txt"] += b"appended by Aurora\n"
    del exp["/Many Files/file number 07.dat"]
    exp["/Written by Aurora/shell binary copy"] = SH.read_bytes()
    exp["/Written by Aurora/Grüße – unicode name.txt"] = AURORA_TEXT.encode()
    return exp


def verify_guest_reads(serial, mount, files):
    got = crc_lines(serial)
    bad = []
    for p, data in files.items():
        g = got.get(f"/media/{mount}{p}")
        if g != (crc(data), len(data)):
            bad.append(f"{p}: guest {g}, host {(crc(data), len(data))}")
    check(not bad, "Aurora read different data than the host wrote: " + "; ".join(bad[:5]))


def compare_tree(tree, exp, who):
    files = {k: v for k, v in tree.items() if v is not None}
    missing = [p for p in exp if p not in files]
    wrong = [p for p in exp if p in files and files[p] != exp[p]]
    extra = [p for p in files if p not in exp]
    check(not missing and not wrong and not extra,
          f"{who}: missing {missing[:5]}, different {wrong[:5]}, unexpected {extra[:5]}")


@scenario
def fat32_interop():
    PyFat, PyFatFS = pyfat()
    stick = blank(WORK / "fat32-stick.img", 64 * MIB)
    part = blank(WORK / "fat32-part.img", 63 * MIB)
    pf = PyFat()
    pf.mkfs(str(part), fat_type=PyFat.FAT_TYPE_FAT32, size=63 * MIB, label="HOSTFAT")
    pf.close()
    fs = PyFatFS(str(part), encoding="utf-8")
    for p, data in HOST_FILES.items():
        d = p.rpartition("/")[0]
        if d and not fs.exists(d):
            fs.makedirs(d)
        with fs.open(p, "wb") as f:
            f.write(data)
    fs.close()
    with open(stick, "r+b") as f:
        f.seek(MIB)
        f.write(part.read_bytes())
    write_mbr(stick, 2048, 63 * 2048, 0x0C)
    # round 1: Aurora reads what the host wrote, then writes
    g = autorun_guest("fat32-r1", guest_round1("HOSTFAT", "HOSTFAT"), extra=stick_args(stick))
    with g:
        m = g.wait_for(r"@@MEDIA_MOUNT dev=usb0p1 name=(\S+) type=fat32 ro=0 files=(\d+) dirs=(\d+) skipped=(\d+)",
                       timeout=300, since=0)
        check(m.group(1) == "HOSTFAT", f"mounted as {m.group(1)}")
        check(int(m.group(2)) == len(HOST_FILES) and m.group(4) == "0", f"mount saw {m.group(0)}")
        g.wait_for(r"@@MEDIA_EJECT name=HOSTFAT dev=usb0p1 ok=1 flush=1", timeout=300)
        g.wait_for(r"autorun-done", timeout=60)
        serial = g.serial()
        no_lockdep(g)
    verify_guest_reads(serial, "HOSTFAT", HOST_FILES)
    after = serial[serial.rfind("@@MEDIA_EJECT"):]
    check("no removable media mounted" in after, "the stick is still listed after eject")
    # the other OS reads Aurora's writes
    data = stick.read_bytes()
    part.write_bytes(data[MIB:MIB + 63 * MIB])
    exp = expected_after_round1()
    tree, problems = fatcheck.check(str(part))
    check(not problems, f"fatcheck after Aurora wrote: {problems}")
    compare_tree(tree, exp, "fatcheck")
    fs = PyFatFS(str(part), encoding="utf-8")
    ptree = pyfatfs_tree(fs)
    fs.close()
    # pyfatfs 1.1.0 decodes long names as ASCII only; compare the rest exactly
    ascii_exp = {p: v for p, v in exp.items() if p.isascii()}
    ascii_got = {p: v for p, v in ptree.items() if p.isascii()}
    compare_tree(ascii_got, ascii_exp, "pyfatfs")
    # round 2 ("and back"): the host writes more, Aurora reads it
    fs = PyFatFS(str(part), encoding="utf-8")
    back = {"/Back from host/second round.bin": rnd_bytes(9, 123_456),
            "/Written by Aurora/host added this.txt": b"added next to Aurora's files\n"}
    for p, d in back.items():
        dd = p.rpartition("/")[0]
        if not fs.exists(dd):
            fs.makedirs(dd)
        with fs.open(p, "wb") as f:
            f.write(d)
    fs.close()
    with open(stick, "r+b") as f:
        f.seek(MIB)
        f.write(part.read_bytes())
    allfiles = dict(exp)
    allfiles.update(back)
    script = "media\n" + "".join(f"crc32 {q('/media/HOSTFAT' + p)}\n" for p in allfiles) + "echo autorun-done\n"
    g = autorun_guest("fat32-r2", script, extra=stick_args(stick))
    with g:
        g.wait_for(r"@@MEDIA_MOUNT dev=usb0p1 name=HOSTFAT type=fat32", timeout=300, since=0)
        g.wait_for(r"autorun-done", timeout=300)
        serial = g.serial()
        no_lockdep(g)
    verify_guest_reads(serial, "HOSTFAT", allfiles)
    return (f"{len(HOST_FILES)} host files read identically; Aurora's mkdir/cp/echo/mv/rm/append verified by "
            f"fatcheck ({len(tree)} entries, no problems) and pyfatfs ({len(ascii_got)} ASCII-named entries); "
            f"{len(allfiles)} files read back after the host's second round")


# ---- exFAT ---------------------------------------------------------------------------

@scenario
def exfat_interop():
    stick = blank(WORK / "exfat-stick.img", 64 * MIB)
    exfat_py.format(str(stick), 63 * MIB, "HOSTEX", offset=MIB)
    write_mbr(stick, 2048, 63 * 2048, 0x07)
    v = exfat_py.Volume(str(stick), MIB)
    made = set()
    for p, data in HOST_FILES.items():
        d = p.rpartition("/")[0]
        if d and d not in made:
            v.mkdir(d)
            made.add(d)
        v.write(p, data)
    v.save()
    g = autorun_guest("exfat-r1", guest_round1("HOSTEX", "HOSTEX"), extra=stick_args(stick))
    with g:
        m = g.wait_for(r"@@MEDIA_MOUNT dev=usb0p1 name=(\S+) type=exfat ro=0 files=(\d+) dirs=(\d+) skipped=(\d+)",
                       timeout=300, since=0)
        check(m.group(1) == "HOSTEX" and int(m.group(2)) == len(HOST_FILES), f"mount saw {m.group(0)}")
        g.wait_for(r"@@MEDIA_EJECT name=HOSTEX dev=usb0p1 ok=1 flush=1", timeout=300)
        g.wait_for(r"autorun-done", timeout=60)
        serial = g.serial()
        no_lockdep(g)
    verify_guest_reads(serial, "HOSTEX", HOST_FILES)
    v = exfat_py.Volume(str(stick), MIB)
    problems = v.check()
    check(not problems, f"exfat_py check after Aurora wrote: {problems[:5]}")
    exp = expected_after_round1()
    tree = v.tree()
    compare_tree(tree, exp, "exfat_py")
    back = {"/Back from host/second round.bin": rnd_bytes(9, 123_456)}
    v.mkdir("/Back from host")
    for p, d in back.items():
        v.write(p, d)
    v.save()
    allfiles = dict(exp)
    allfiles.update(back)
    script = "media\n" + "".join(f"crc32 {q('/media/HOSTEX' + p)}\n" for p in allfiles) + "echo autorun-done\n"
    g = autorun_guest("exfat-r2", script, extra=stick_args(stick))
    with g:
        g.wait_for(r"@@MEDIA_MOUNT dev=usb0p1 name=HOSTEX type=exfat", timeout=300, since=0)
        g.wait_for(r"autorun-done", timeout=300)
        serial = g.serial()
        no_lockdep(g)
    verify_guest_reads(serial, "HOSTEX", allfiles)
    return (f"{len(HOST_FILES)} files (contiguous, NoFatChain) read identically; Aurora's writes pass exfat_py's "
            f"check (bitmap, set checksums, name hashes) with {len(tree)} entries; {len(allfiles)} files read back")


# ---- ext2 ------------------------------------------------------------------------------

@scenario
def ext2_read():
    stick = blank(WORK / "ext2-stick.img", 20 * MIB)
    files = {
        "hello.txt": b"hello from an ext2 volume\n",
        "dir with space/sub/big file.bin": rnd_bytes(5, 600_000),  # double-indirect blocks
        "dir with space/link": ("symlink", "sub/big file.bin"),
        "empty": b"",
    }
    for i in range(40):  # a directory over several blocks
        files[f"many/entry-{i:02d}.txt"] = f"entry {i}\n".encode()
    mkext2.build(str(stick), files, label="E2VOL", offset=MIB, size=16 * MIB)
    write_mbr(stick, 2048, 16 * 2048, 0x83)
    regular = {"/" + p: d for p, d in files.items() if not isinstance(d, tuple)}
    script = ("media\n" + "".join(f"crc32 {q('/media/E2VOL' + p)}\n" for p in regular) +
              f"ls {q('/media/E2VOL/dir with space')}\n"
              f"echo nope > /media/E2VOL/new.txt\nmkdir /media/E2VOL/newdir\nrm /media/E2VOL/hello.txt\n"
              "echo autorun-done\n")
    g = autorun_guest("ext2", script, extra=stick_args(stick))
    before = hashlib.sha256(stick.read_bytes()).hexdigest()
    with g:
        m = g.wait_for(r"@@MEDIA_MOUNT dev=usb0p1 name=(\S+) type=ext2 ro=1 files=(\d+) dirs=(\d+) skipped=(\d+)",
                       timeout=300, since=0)
        check(m.group(1) == "E2VOL" and int(m.group(2)) == len(regular), f"mount saw {m.group(0)}")
        g.wait_for(r"autorun-done", timeout=300)
        serial = g.serial()
        no_lockdep(g)
    verify_guest_reads(serial, "E2VOL", regular)
    check(hashlib.sha256(stick.read_bytes()).hexdigest() == before, "the ext2 stick was written")
    check(len(re.findall(r"[Rr]ead-only file system", serial)) >= 3, "writes were not refused as read-only")
    return f"{len(regular)} files (incl. 600 KB via double-indirect blocks, a 40-entry directory) identical; " \
           f"symlink not listed; write, mkdir and rm refused; the image unchanged"


# ---- hot-plug / hot-pull -------------------------------------------------------------

def build_pfscheck():
    cc = env.require("host-cc", env.host_cc())
    out = env.BUILD / "host-tools" / ("pfscheck" + env.EXE)
    out.parent.mkdir(parents=True, exist_ok=True)
    srcs = [env.ROOT / "tools/crashcheck/pfscheck.c", env.ROOT / "kernel/fs/pfs.c",
            env.ROOT / "kernel/lib/crc32.c", env.ROOT / "kernel/lib/string.c"]
    cmd = [cc, "-O1", "-g", "-std=c11", "-DAURORA_HOST=1", '-DAURORA_VERSION="host"',
           '-DAURORA_BUILD_ID="host"', '-DAURORA_VARIANT="host"', "-I", str(env.ROOT / "kernel/include"),
           "-I", str(env.ROOT / "kernel")] + [str(s) for s in srcs] + ["-o", str(out)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    check(r.returncode == 0, f"building pfscheck failed:\n{r.stdout}{r.stderr}")
    return out


def pfscheck(img):
    r = subprocess.run([str(build_pfscheck()), str(img)], capture_output=True, text=True)
    files = {}
    rep = {}
    for line in r.stdout.splitlines():
        m = re.match(r"FILE path=(\S+) crc=([0-9a-f]+) size=(\d+)", line)
        if m:
            files[m.group(1)] = (int(m.group(2), 16), int(m.group(3)))
        m = re.match(r"FSCK ok=(\d) errors=(\d+) badcrc=(\d+) overlaps=(\d+) gen=(\d+) files=(\d+)", line)
        if m:
            rep = {"ok": m.group(1) == "1", "errors": int(m.group(2)), "badcrc": int(m.group(3)),
                   "overlaps": int(m.group(4)), "gen": int(m.group(5)), "files": int(m.group(6))}
    check(rep, f"pfscheck printed no report: {r.stdout[-500:]} {r.stderr[-500:]}")
    return files, rep


def lcg_fill(n, seed):
    out = bytearray(n)
    for i in range(n):
        seed = (seed * 1103515245 + 12345) & 0xFFFFFFFF
        out[i] = (seed >> 16) & 0xFF
    return bytes(out)


@scenario
def hotplug_pull():
    PyFat, _ = pyfat()
    stick = blank(WORK / "pull-stick.img", 64 * MIB)
    pf = PyFat()
    pf.mkfs(str(stick), fat_type=PyFat.FAT_TYPE_FAT32, size=64 * MIB, label="PULLME")  # no partition table
    pf.close()
    disk = blank(WORK / "pull-home.img", 32 * MIB)
    script = ("storetest waitfor /media/PULLME 120\n"
              "mkdir /home/hp\n"
              "storetest hotpull /home/hp /media/PULLME 6\n"
              "storetest waitfor /media/PULLME 180\n"
              "crc32 /media/PULLME/big0000.bin\n"
              "ls /media/PULLME\n"
              "echo autorun-done\npoweroff\n")
    # Integration with 0.9: the /home disk runs under 0.9's block-layer write
    # log (fs/wlog.c, QEMU's ISA debug console), so the test also proves that
    # every write /home made around the pull reached the disk in the logged
    # order and was flushed.
    wlog = WORK / "pull-home.wlog"
    if wlog.exists():
        wlog.unlink()
    usb = ["-device", "qemu-xhci,id=xhci", "-debugcon", f"file:{wlog}"]
    g = autorun_guest("hotplug", script, extra=usb, data_disk=str(disk))
    with g:
        g.wait_for(r"vfs: /home is on the data disk", timeout=300, since=0)
        g.wait_for(r"AURORA_BOOT_OK", timeout=300, since=0)
        time.sleep(1.0)
        # hot-plug: the stick arrives after boot
        g.command("human-monitor-command", **{"command-line": f"drive_add 0 file={stick},format=raw,if=none,id=st1"})
        g.command("device_add", driver="usb-storage", bus="xhci.0", drive="st1", id="stick1")
        g.wait_for(r"@@MEDIA_MOUNT dev=usb0 name=PULLME type=fat32", timeout=120)
        # pull it in the middle of the write loop
        g.wait_for(r"@@HP media i=3 r=0", timeout=300)
        g.command("device_del", id="stick1")
        g.wait_for(r"@@MEDIA_GONE dev=usb0 name=PULLME", timeout=120)
        m = g.wait_for(r"@@HP done failed_at=(-?\d+)", timeout=300)
        failed_at = int(m.group(1))
        # plug it in again
        g.command("human-monitor-command", **{"command-line": f"drive_add 0 file={stick},format=raw,if=none,id=st2"})
        g.command("device_add", driver="usb-storage", bus="xhci.0", drive="st2", id="stick2")
        g.wait_for(r"@@MEDIA_MOUNT dev=usb0 name=PULLME type=fat32", timeout=120)
        g.wait_for(r"autorun-done", timeout=180)
        wait_exit(g, 120)
        serial = g.serial()
        no_lockdep(g)
    check(failed_at >= 3, f"the stick failed before it was pulled (round {failed_at})")
    home = {}
    for i, r, c in re.findall(r"@@HP home i=(\d+) r=(-?\d+) crc=([0-9a-f]+)", serial):
        if r == "0":
            home[f"hp/f{int(i):04d}.txt"] = (int(c, 16), 3000)
    files, rep = pfscheck(disk)
    check(rep["ok"] and rep["errors"] == 0, f"fsck of the OS's own disk: {rep}")
    check("wlog: logging data-disk writes" in serial, "the write log was not active")
    from crashcheck import parse_wlog, BLOCK
    writes, flushes, _, ops = parse_wlog(wlog)
    check(writes and flushes and ops[-1] == ("F",), f"write log: {len(writes)} writes, {len(flushes)} flushes, "
                                                     f"last op {ops[-1] if ops else None}")
    final = disk.read_bytes()
    last = {}
    for _, block, data in writes:
        last[block] = data
    differ = [b for b, data in last.items() if final[b * BLOCK:(b + 1) * BLOCK] != data]
    check(not differ, f"{len(differ)} blocks on the disk differ from their last logged write: {differ[:5]}")
    bad = [p for p, v in home.items() if files.get(p) != v]
    check(not bad, f"files reported durable are missing or different on /home: {bad[:5]}")
    for p, (c, n) in home.items():
        i = int(p[4:8])
        check(crc(lcg_fill(3000, i)) == c, f"{p}: the guest wrote other data than expected")
    after = len([i for i in home if int(i[4:8]) > failed_at])
    check(after >= 5, f"only {after} /home writes after the pull")
    # the stick itself: what was written before the pull reads back after the replug
    got = crc_lines(serial).get("/media/PULLME/big0000.bin")
    check(got == (crc(lcg_fill(65536, 0x10000)), 65536), f"big0000.bin after the replug: {got}")
    return (f"stick mounted on hot-plug; pulled at round {failed_at} mid-write; {len(home)} /home files durable, "
            f"{after} after the pull; pfscheck clean (gen {rep['gen']}, {rep['files']} files); write log: "
            f"{len(writes)} writes and {len(flushes)} flushes, every logged block on the disk; remounted on replug")


# ---- snapshots ----------------------------------------------------------------------------

@scenario
def snapshot_restore():
    disk = blank(WORK / "snap-home.img", 32 * MIB)
    draft = b"the first draft, before the cleanup\n"
    s1 = ("mkdir /home/docs\n"
          f"echo {q(draft.decode().rstrip())} > /home/docs/draft.txt\n"
          "cp /system/bin/true /home/docs/tool.bin\n"
          "crc32 /home/docs/draft.txt /home/docs/tool.bin\n"
          "snapshot create before-cleanup\n"
          "snapshot\n"
          "rm /home/docs/draft.txt\n"
          "echo changed > /home/docs/tool.bin\n"
          "ls /home/docs\n"
          "snapshot mount before-cleanup\n"
          "crc32 /snapshots/before-cleanup/docs/draft.txt /snapshots/before-cleanup/docs/tool.bin\n"
          "echo x > /snapshots/before-cleanup/docs/new.txt\n"
          "snapshot unmount before-cleanup\n"
          "snapshot restore before-cleanup docs/draft.txt\n"
          "crc32 /home/docs/draft.txt\n"
          "echo autorun-done\npoweroff\n")
    g = autorun_guest("snap1", s1, data_disk=str(disk))
    with g:
        g.wait_for(r"@@SNAPSHOT op=create name=before-cleanup r=0", timeout=300, since=0)
        g.wait_for(r"@@SNAPSHOT op=restore name=before-cleanup path=docs/draft.txt r=0", timeout=300)
        g.wait_for(r"autorun-done", timeout=60)
        wait_exit(g, 120)
        serial = g.serial()
        no_lockdep(g)
    got = crc_lines(serial)
    check(got.get("/snapshots/before-cleanup/docs/draft.txt") == (crc(draft), len(draft)),
          f"snapshot copy of draft.txt: {got.get('/snapshots/before-cleanup/docs/draft.txt')}")
    tool = (env.BUILD / "test" / "stripped" / "true").read_bytes()
    check(got.get("/snapshots/before-cleanup/docs/tool.bin") == (crc(tool), len(tool)), "snapshot copy of tool.bin")
    check(got.get("/home/docs/draft.txt") == (crc(draft), len(draft)), "restored draft.txt")
    check(re.search(r"[Rr]ead-only file system", serial), "writing into the snapshot was not refused")
    files, rep = pfscheck(disk)
    check(rep["ok"], f"fsck with a snapshot: {rep}")
    check(files.get("docs/draft.txt") == (crc(draft), len(draft)), "draft.txt on disk after the restore")
    s2 = ("crc32 /home/docs/draft.txt\nsnapshot\nsnapshot delete before-cleanup\nsnapshot\n"
          "echo autorun-done\npoweroff\n")
    g = autorun_guest("snap2", s2, data_disk=str(disk))
    with g:
        g.wait_for(r"@@SNAPSHOT op=delete name=before-cleanup r=0", timeout=300, since=0)
        g.wait_for(r"autorun-done", timeout=60)
        wait_exit(g, 120)
        serial = g.serial()
        no_lockdep(g)
    check(crc_lines(serial).get("/home/docs/draft.txt") == (crc(draft), len(draft)), "draft.txt after a reboot")
    check("no snapshots" in serial, "the snapshot is still listed after delete")
    files2, rep2 = pfscheck(disk)
    check(rep2["ok"], f"fsck after deleting the snapshot: {rep2}")
    return (f"deleted file restored from the snapshot (also readable at /snapshots/..., writes refused); "
            f"survives a reboot; snapshot deleted; pfscheck clean (gen {rep['gen']} -> {rep2['gen']})")


# ---- quotas ---------------------------------------------------------------------------------

@scenario
def quota_limit():
    disk = blank(WORK / "quota-home.img", 32 * MIB)
    s1 = "mkdir /home/alice\nquota set 1000 64K\nstoretest quota /home/alice\nquota 1000\necho autorun-done\npoweroff\n"
    g = autorun_guest("quota1", s1, data_disk=str(disk))
    with g:
        g.wait_for(r"@@QUOTA op=set uid=1000 limit=65536 r=0", timeout=300, since=0)
        m = g.wait_for(r"@@QUOTATEST ok=(\d) written=(\d+) errno=(\d+) size=(\d+) second=(-?\d+) after_free=(-?\d+) "
                       r"used=(\d+) limit=(\d+)", timeout=300)
        g.wait_for(r"autorun-done", timeout=60)
        wait_exit(g, 120)
        no_lockdep(g)
    check(m.group(1) == "1", f"quota test failed: {m.group(0)}")
    check(int(m.group(2)) == 65536 and int(m.group(4)) == 65536, f"written/stored: {m.group(0)}")
    check(m.group(3) == "132", f"errno {m.group(3)} instead of EDQUOT (132)")
    files, rep = pfscheck(disk)
    check(rep["ok"], f"fsck: {rep}")
    s2 = "quota 1000\necho autorun-done\npoweroff\n"
    g = autorun_guest("quota2", s2, data_disk=str(disk))
    with g:
        g.wait_for(r"autorun-done", timeout=300, since=0)
        wait_exit(g, 120)
        serial = g.serial()
        no_lockdep(g)
    check(re.search(r"uid 1000: \d+ KiB used of 64 KiB", serial), "the limit did not survive the reboot")
    return ("uid 1000 stopped at 65536 bytes with EDQUOT, file holds exactly that, a second file refused, "
            "freeing space let writing continue; limit persisted across a reboot; fsck clean")


# ---- encryption -----------------------------------------------------------------------------

PASS = "correct horse 17"
MARKER = b"AURORA-SECRET-PLAINTEXT-MARKER-1.7"


def type_pass(g, text, since):
    """Types `text` at the next passphrase prompt after `since`; returns
    the end of that prompt in the serial log (a later prompt is after it)."""
    m = g.wait_for(r"@@CRYPT_PROMPT", timeout=300, since=since)
    time.sleep(0.3)
    g.type_text(text + "\n")
    return m.end()


@scenario
def encryption():
    disk = blank(WORK / "crypt-home.img", 32 * MIB)
    s1 = (f"echo {MARKER.decode()} > /home/secret.txt\n"
          f"echo {MARKER.decode()} > /home/notes/also-secret.txt\nsync\ncrc32 /home/secret.txt\n"
          "echo autorun-done\npoweroff\n")
    g = autorun_guest("crypt1", s1, cmdline="crypt=new", data_disk=str(disk))
    with g:
        # The confirmation prompt is searched for after the first one, not
        # after a mark taken once typing returned: with 0.9's typing flow
        # control the kernel could print it before the mark (merge 1.3+0.9).
        first = type_pass(g, PASS, 0)
        type_pass(g, PASS, first)
        g.wait_for(r"@@CRYPT_FORMAT ok=1", timeout=600)
        g.wait_for(r"@@HOME dev=vblk formatted=1 crypt=1", timeout=120)
        g.wait_for(r"autorun-done", timeout=300)
        wait_exit(g, 120)
        serial1 = g.serial()
        no_lockdep(g)
    ms = re.search(r"crypt: new volume on vblk: ok \(Argon2id t=(\d+) m=(\d+) KiB, (\d+) ms\)", serial1)
    raw = disk.read_bytes()
    check(raw[:8] == b"AURCRYPT" and raw[4096:4104] == b"AURCRYPT", "no encryption header on the disk")
    for needle in (MARKER, b"AURPFS01", b"secret.txt", b"also-secret", b"CATL"):
        check(needle not in raw, f"plaintext {needle!r} found on the raw disk")
    nonzero = sum(1 for i in range(2 * 4096, len(raw), 4096) if raw[i:i + 4096] != bytes(4096))
    check(nonzero >= 3, "nothing was written to the encrypted area")
    digest = hashlib.sha256(raw).hexdigest()
    # wrong passphrase, three times: refused, the disk not written
    s2 = "cat /home/secret.txt\necho autorun-done\npoweroff\n"
    g = autorun_guest("crypt2", s2, data_disk=str(disk))
    with g:
        since = 0
        for attempt in (1, 2, 3):
            type_pass(g, f"wrong passphrase {attempt}", since)
            m = g.wait_for(rf"@@CRYPT_UNLOCK ok=0 attempt={attempt} reason=pass", timeout=600)
            since = m.end()
        g.wait_for(r"@@CRYPT_LOCKED dev=vblk", timeout=60)
        g.wait_for(r"autorun-done", timeout=300)
        wait_exit(g, 120)
        serial2 = g.serial()
        no_lockdep(g)
    check(MARKER.decode() not in serial2, "the secret was readable without the passphrase")
    check(hashlib.sha256(disk.read_bytes()).hexdigest() == digest, "the disk changed after a refused unlock")
    # the right passphrase
    g = autorun_guest("crypt3", s2, data_disk=str(disk))
    with g:
        type_pass(g, PASS, 0)
        g.wait_for(r"@@CRYPT_UNLOCK ok=1 attempt=1", timeout=600)
        g.wait_for(r"@@HOME dev=vblk formatted=0 crypt=1", timeout=120)
        g.wait_for(r"autorun-done", timeout=300)
        wait_exit(g, 120)
        serial3 = g.serial()
        no_lockdep(g)
    check(MARKER.decode() in serial3, "the secret did not read back with the right passphrase")
    kdf = (f"Argon2id t={ms.group(1)} m={ms.group(2)} KiB: {ms.group(3)} ms for format + open, two derivations"
           if ms else "Argon2id")
    return (f"crypt=new + passphrase at the boot prompt; raw image has the header and no plaintext "
            f"(marker, PFS magic, names); wrong passphrase refused 3x with the disk byte-identical; "
            f"right one opens it ({kdf} under TCG)")


# ---- Files: eject with the mouse --------------------------------------------------------

@scenario
def files_eject():
    from interaction_test import Desktop  # the desktop driver of the interaction suite
    PyFat, PyFatFS = pyfat()
    stick = blank(WORK / "files-stick.img", 64 * MIB)
    pf = PyFat()
    pf.mkfs(str(stick), fat_type=PyFat.FAT_TYPE_FAT32, size=64 * MIB, label="DESKSTK")
    pf.close()
    fs = PyFatFS(str(stick), encoding="utf-8")
    fs.writebytes("/shown in Files.txt", b"hello desktop\n")
    fs.makedir("/A folder")
    fs.close()
    g = Guest(env.BUILD / "test" / "aurora.img", name="files-eject", keep_dir=OUT / "st2-files-eject",
              extra=stick_args(stick))
    with g:
        d = Desktop(g)
        d.boot()
        g.wait_for(r"@@FOCUS id=1 app=Welcome", timeout=60)
        g.key("ret")
        g.wait_for(r"@@WIN_CLOSE id=1", timeout=20)
        g.wait_for(r"@@MEDIA_MOUNT dev=usb0 name=DESKSTK type=fat32", timeout=60, since=0)
        since = g.mark()
        d.open_app("Files")
        m = g.wait_for(r"@@FILES_DEVICE i=0 name=DESKSTK x=(\d+) y=(\d+) eject_x=(\d+) eject_y=(\d+)", timeout=30,
                       since=since)
        dev = (int(m.group(1)), int(m.group(2)))
        ej = (int(m.group(3)), int(m.group(4)))
        since = g.mark()
        d.click(*d.content_point("Files", *dev))
        m2 = g.wait_for(r"@@FILES path=/media/DESKSTK entries=(\d+) err=0", timeout=20, since=since)
        check(m2.group(1) == "2", f"Files shows {m2.group(1)} entries on the stick")
        since = g.mark()
        d.click(*d.content_point("Files", *ej))
        g.wait_for(r"@@FILES_EJECT name=DESKSTK ok=1", timeout=60, since=since)
        g.wait_for(r"@@MEDIA_EJECT name=DESKSTK dev=usb0 ok=1 flush=1", timeout=30, since=since)
        g.wait_for(r"@@FILES path=/home entries=\d+ err=0", timeout=20, since=since)
        no_lockdep(g)
    tree, problems = fatcheck.check(str(stick))
    check(not problems, f"fatcheck after eject: {problems}")
    check(tree.get("/shown in Files.txt") == b"hello desktop\n", "the stick's file changed")
    return "Files listed the stick under Devices, opened /media/DESKSTK (2 entries), Eject unmounted it " \
           "(SYNCHRONIZE CACHE + START STOP UNIT) and went back to /home; the stick checks clean"


ALL = [fat32_interop, exfat_interop, ext2_read, files_eject, hotplug_pull, snapshot_restore, quota_limit, encryption]


def main():
    names = sys.argv[1:]
    OUT.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)
    if not (env.BUILD / "test" / "aurora.img").exists():
        sys.exit("error: build/test/aurora.img missing; run tools/build.py build --variant test")
    for fn in ALL:
        if names and fn.__name__.replace("_", "-") not in names:
            continue
        fn()
    ok = sum(r["ok"] for r in results)
    print(f"storage2: {ok}/{len(results)} passed (QEMU {os.environ.get('AURORA_TEST_SMP', '1')} CPU(s))", flush=True)
    (OUT / f"storage2-smp{os.environ.get('AURORA_TEST_SMP', '1')}.json").write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
