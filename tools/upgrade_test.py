#!/usr/bin/env python3
"""1.0e: upgrade and rollback of an installed system, in QEMU (OVMF, NVMe,
USB live sticks). Emulator results only.

  upgrade-and-rollback   install version A, write user files, reboot; upgrade
                         with version B's live image; files intact byte for
                         byte; B runs; the fallback entry boots A, files intact
  upgrade-power-cuts     QEMU killed at upgrade cut points (after each step,
                         and at timed points inside the file writes): the disk
                         still boots, /home is untouched, a re-run finishes
  pfs-v1-migration       a PFS format-1 disk (as 0.3-0.8 wrote them) mounts,
                         is migrated to format 2, files intact

Version A is this tree's `test` build. Version B is the same tree built into
build/upgrade-b with AURORA_VERSION_TAG=+upgrade-b, so its kernel, uname and
apps report 0.8.0+upgrade-b.

Driving the boot menu (D-1.0-53): the deterministic check rewrites
`default_entry: 1` to `default_entry: 2` in the installed limine.conf, in
place in the disk image (same length, one byte, located through the FAT).
The keyboard path the user guide describes is checked as well: Down and
Enter sent through QMP 1.5 s after OVMF logs "BdsDxe: starting". Everything else goes through the
guest: the live stick's autorun script runs `install`, user files are
written by typing into the Terminal.

User files are checked on the host by reading the Aurora partition of the
NVMe image with an independent PFS reader (below): path, type, mode, owner,
mtime and content of every entry.

Set AURORA_TEST_SMP=N for N CPUs. Results: build/test-results/upgrade.json
"""
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import uuid
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

OUT = env.BUILD / "test-results"
WORK = env.BUILD / f"upgrade-work-smp{os.environ.get('AURORA_TEST_SMP', '1')}"
B_BUILD = env.BUILD / "upgrade-b"
B_TAG = "+upgrade-b"
A_DIR = env.BUILD / "test"
B_DIR = B_BUILD / "test"
results = []

GUID_ESP = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")
GUID_AURORA = uuid.UUID("6A5B3C2D-8E1F-4A7B-9C0D-41555230524F")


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


# ---- on-disk readers (independent of the guest code) -------------------------------

def gpt_parts(img: Path):
    with open(img, "rb") as f:
        f.seek(512)
        hdr = f.read(92)
        check(hdr[:8] == b"EFI PART", "no GPT on the disk")
        lba, count, size = struct.unpack_from("<QII", hdr, 72)
        f.seek(lba * 512)
        raw = f.read(count * size)
    parts = []
    for i in range(count):
        e = raw[i * size:(i + 1) * size]
        t = uuid.UUID(bytes_le=e[:16])
        if t.int:
            first, last = struct.unpack_from("<QQ", e, 32)
            parts.append((t, first, last))
    return parts


def part_of(img, guid):
    for t, first, last in gpt_parts(img):
        if t == guid:
            return first, last
    raise GuestError(f"no partition of type {guid}")


class Fat32:
    """Read-only FAT32 reader (with long names), plus locating a file's bytes."""

    def __init__(self, img: Path):
        self.img = img
        self.base = part_of(img, GUID_ESP)[0] * 512
        self.data = img.read_bytes()
        bpb = self.data[self.base:self.base + 512]
        self.spc = bpb[13]
        reserved, nfats = struct.unpack_from("<HB", bpb, 14)
        fatsz, = struct.unpack_from("<I", bpb, 36)
        self.root, = struct.unpack_from("<I", bpb, 44)
        self.fat = self.base + reserved * 512
        self.data_start = self.base + (reserved + nfats * fatsz) * 512

    def chain(self, c):
        out = []
        while 2 <= c < 0x0FFFFFF8 and len(out) < 1 << 20:
            out.append(c)
            c = struct.unpack_from("<I", self.data, self.fat + c * 4)[0] & 0x0FFFFFFF
        return out

    def coff(self, c):
        return self.data_start + (c - 2) * self.spc * 512

    def entries(self, cluster):
        raw = b"".join(self.data[self.coff(c):self.coff(c) + self.spc * 512] for c in self.chain(cluster))
        lfn = {}
        for i in range(0, len(raw), 32):
            e = raw[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5:
                lfn = {}
                continue
            if e[11] == 0x0F:
                seq = e[0] & 0x1F
                chars = e[1:11] + e[14:26] + e[28:32]
                lfn[seq] = chars.decode("utf-16le", errors="replace")
                continue
            if e[11] & 0x08:
                lfn = {}
                continue
            if lfn:
                name = "".join(lfn[k] for k in sorted(lfn)).split("\0")[0]
            else:
                base, ext = e[:8].decode().rstrip(), e[8:11].decode().rstrip()
                name = base + ("." + ext if ext else "")
            lfn = {}
            if name in (".", ".."):
                continue
            first = struct.unpack_from("<H", e, 20)[0] << 16 | struct.unpack_from("<H", e, 26)[0]
            size, = struct.unpack_from("<I", e, 28)
            yield name, bool(e[11] & 0x10), first, size

    def lookup(self, path):
        cur = (self.root, True, 0)
        for comp in [p for p in path.split("/") if p]:
            for name, is_dir, first, size in self.entries(cur[0]):
                if name.lower() == comp.lower():
                    cur = (first, is_dir, size)
                    break
            else:
                return None
        return cur

    def read(self, path):
        f = self.lookup(path)
        if not f or f[1]:
            return None
        out = b"".join(self.data[self.coff(c):self.coff(c) + self.spc * 512] for c in self.chain(f[0]))
        return out[:f[2]]

    def listdir(self, path):
        f = self.lookup(path)
        return sorted(n for n, *_ in self.entries(f[0])) if f and f[1] else []

    def file_offset(self, path, pos):
        """Image offset of byte `pos` of a file."""
        f = self.lookup(path)
        cl = self.chain(f[0])
        csize = self.spc * 512
        return self.coff(cl[pos // csize]) + pos % csize


def boot_conf(img):
    fs = Fat32(img)
    text = fs.read("/boot/limine/limine.conf")
    check(text is not None, "no limine.conf on the ESP")
    text = text.decode()
    entries = [dict(kv.split("=", 1) for kv in m.split()) for m in re.findall(r"^# aurora-entry: (.*)$", text, re.M)]
    return fs, text, entries


def set_default_entry(img, n):
    fs, text, _ = boot_conf(img)
    m = re.search(r"^default_entry: (\d)$", text, re.M)
    check(m, "limine.conf has no default_entry line")
    off = fs.file_offset("/boot/limine/limine.conf", m.start(1))
    with open(img, "r+b") as f:
        f.seek(off)
        f.write(str(n).encode())
    check(re.search(rf"^default_entry: {n}$", boot_conf(img)[1], re.M), "default_entry patch did not take")


def pfs_snapshot(img, first_lba=None):
    """{path: (type, mode, uid, gid, mtime, bytes)} from the newest valid PFS
    superblock; also returns (format version, generation)."""
    if first_lba is None:
        first_lba = part_of(img, GUID_AURORA)[0]
    base = first_lba * 512
    with open(img, "rb") as f:
        f.seek(base)
        head = f.read(8192)

        def blk(n, count=1):
            f.seek(base + n * 4096)
            return f.read(count * 4096)

        best = None
        for slot in (0, 1):
            sb = head[slot * 4096:slot * 4096 + 64]
            if sb[:8] != b"AURPFS01" or zlib.crc32(sb[:60]) != struct.unpack_from("<I", sb, 60)[0]:
                continue
            ver, bs, gen, total, cs, cb, cbytes, ccrc, count = struct.unpack_from("<IIQQIIIII", sb, 8)
            if best is None or gen > best[1]:
                best = (ver, gen, cs, cb, cbytes, ccrc, count)
        check(best, "no valid PFS superblock")
        ver, gen, cs, cb, cbytes, ccrc, count = best
        cat = blk(cs, cb)[:cbytes]
        check(zlib.crc32(cat) == ccrc, "PFS catalog CRC mismatch")
        off, files = 8, {}
        for _ in range(count):
            typ, flags, pl, size, start, crc = struct.unpack_from("<BBHIII", cat, off)
            path = cat[off + 16:off + 16 + pl].decode()
            off += 16 + pl
            mode = uid = gid = mtime = None
            if flags & 1:
                mode, _, uid, gid, mtime = struct.unpack_from("<HHIIq", cat, off)
                off += 20
            data = blk(start, (size + 4095) // 4096)[:size] if typ == 1 and size else b""
            if typ == 1:
                check(zlib.crc32(data) == crc, f"PFS file {path}: CRC mismatch")
            files[path] = (typ, mode, uid, gid, mtime, data)
    return files, ver, gen


def aurora_part_bytes(img):
    first, last = part_of(img, GUID_AURORA)
    with open(img, "rb") as f:
        f.seek(first * 512)
        return zlib.crc32(f.read((last - first + 1) * 512))


def same_files(before, after, what):
    missing = [p for p in before if p not in after]
    changed = [p for p in before if p in after and after[p] != before[p]]
    check(not missing and not changed, f"{what}: user files lost {missing} or changed {changed}")


# ---- guests ----------------------------------------------------------------------

USB = ["-device", "qemu-xhci,id=xhci", "-machine", "i8042=off",
       "-device", "usb-kbd,bus=xhci.0", "-device", "usb-mouse,bus=xhci.0"]


def nvme_args(path, bootindex=None):
    dev = "nvme,drive=nv0,serial=AURORA0001" + (f",bootindex={bootindex}" if bootindex is not None else "")
    return ["-drive", f"file={path},format=raw,if=none,id=nv0", "-device", dev]


def live_guest(stick, target, name):
    return Guest(stick, boot_disk=False, keep_dir=OUT / f"upg-{name}", name=name,
                 extra=USB + ["-drive", f"file={stick},format=raw,if=none,id=stick,snapshot=on",
                              "-device", "usb-storage,bus=xhci.0,drive=stick,bootindex=0"] + nvme_args(target))


def disk_guest(stick, target, name):
    # the stick image is only a placeholder for the harness; nothing boots from it
    return Guest(stick, boot_disk=False, keep_dir=OUT / f"upg-{name}", name=name,
                 extra=USB + nvme_args(target, bootindex=0))


def wait_exit(g, seconds=120):
    deadline = time.time() + seconds
    while g.alive() and time.time() < deadline:
        time.sleep(0.3)
    check(not g.alive(), f"{g.serial_path.name}: the guest did not power off")


def no_lockdep(g):
    check("LOCKDEP:" not in g.serial(), "lock validator report in the serial log")


def booted_version(g):
    m = g.wait_for(r"Aurora OS (\S+) \(test build", timeout=240, since=0)
    return m.group(1)


def open_terminal(g):
    g.wait_for(r"AURORA_DESKTOP_READY", timeout=300, since=0)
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
    # the Terminal wraps long lines (the marker then holds the first part only)
    echo = re.escape(cmd) + r"\s*$" if len(cmd) <= 60 else re.escape(cmd[:50])
    g.wait_for(r"@@TERM aurora:\S*\$ " + echo, timeout=timeout, since=since)
    if expect:
        return g.wait_for(expect, timeout=timeout, since=since)
    return None


def run_ok(g, cmd, timeout=120):
    """Runs an external program and waits until the Terminal reports that it
    exited with status 0."""
    since = g.mark()
    run_cmd(g, cmd, timeout=timeout)
    m = g.wait_for(r"@@TERM \[\S+ \(pid \d+\) exited with status (\d+)\]", timeout=timeout, since=since)
    check(m.group(1) == "0", f"`{cmd}` exited with status {m.group(1)}")


def poweroff(g):
    g.type_text("poweroff\n")
    wait_exit(g, 90)


# ---- builds and media ------------------------------------------------------------

def build_b():
    """Version B: this tree, own build directory, tagged version string."""
    e = dict(os.environ, AURORA_BUILD_DIR=str(B_BUILD), AURORA_VERSION_TAG=B_TAG)
    r = subprocess.run([sys.executable, str(env.ROOT / "tools" / "build.py"), "build", "--variant", "test"],
                       env=e, capture_output=True, text=True)
    check(r.returncode == 0, f"building version B failed:\n{r.stdout[-2000:]}\n{r.stderr[-2000:]}")
    check(B_TAG.encode() in (B_DIR / "kernel.elf").read_bytes(), "version B's kernel lacks its tag")
    check(B_TAG.encode() not in (A_DIR / "kernel.elf").read_bytes(), "version A's kernel carries B's tag")


BIN = bytes(((i * 131 + i // 7) % 256) for i in range(40000))
USER_CMDS = [
    "echo user-file-from-version-A > /home/user-a.txt",
    "chmod 600 /home/user-a.txt",
    "mkdir /home/docs",
    "lua -e 'f=io.open(\"/home/docs/binary.dat\",\"wb\") for i=0,39999 do f:write(string.char((i*131+i//7)%256)) end "
    "f:close()'",
    "cp /system/bin/pwd /home/docs/pwd.bin",
    "echo second line >> /home/user-a.txt",
]


def expected_user_files():
    return {
        "user-a.txt": b"user-file-from-version-A\nsecond line\n",
        "docs/binary.dat": BIN,
        "docs/pwd.bin": (A_DIR / "user" / "pwd").read_bytes(),
    }


def check_user_files(snap, what):
    for path, data in expected_user_files().items():
        check(path in snap, f"{what}: /home/{path} missing")
        check(snap[path][5] == data, f"{what}: /home/{path} differs ({len(snap[path][5])} vs {len(data)} bytes)")
    check(snap["user-a.txt"][1] == 0o600, f"{what}: user-a.txt mode {snap['user-a.txt'][1]:o}, not 600")


def install_a(target, tag):
    """Fresh install of A on a blank target, user files written, rebooted.
    Returns the PFS snapshot."""
    stick_a = hwimage.build(WORK / "live-A.img", vdir=A_DIR,
                            autorun_script="echo autorun-start\ninstall --yes nvme0 && poweroff\n")
    with open(target, "wb") as f:
        f.truncate(256 << 20)
    live = live_guest(stick_a, target, f"{tag}-installA")
    with live:
        live.wait_for(r"@@INSTALL ok=1 disk=nvme0", timeout=300, since=0)
        wait_exit(live)
        no_lockdep(live)
    _, _, entries = boot_conf(target)
    check(len(entries) == 1 and entries[0]["gen"] == "1" and entries[0]["version"] == "0.8.0",
          f"fresh install menu: {entries}")
    g = disk_guest(stick_a, target, f"{tag}-A-first")
    with g:
        check(booted_version(g) == "0.8.0", "the installed system is not A")
        h = g.wait_for(r"@@HOME dev=(\S+) formatted=(\d)", timeout=300, since=0)
        check(h.group(1) == "nvme0p2" and h.group(2) == "1", f"/home: {h.group(0)}")
        open_terminal(g)
        for c in USER_CMDS:
            if c.startswith("mkdir "):  # a Terminal built-in: no exit report
                run_cmd(g, c)
            else:
                run_ok(g, c)
        run_cmd(g, "cat /home/user-a.txt", r"@@TERM second line")
        no_lockdep(g)
        poweroff(g)
    snap1, ver, _ = pfs_snapshot(target)
    check(ver == PFS_CURRENT, f"a fresh /home has PFS format {ver}")
    check_user_files(snap1, "after writing")
    # reboot and read the files back in the guest
    g = disk_guest(stick_a, target, f"{tag}-A-reboot")
    with g:
        check(booted_version(g) == "0.8.0", "reboot: not A")
        h = g.wait_for(r"@@HOME dev=(\S+) formatted=(\d)", timeout=300, since=0)
        check(h.group(2) == "0", "reboot: /home was formatted")
        open_terminal(g)
        run_cmd(g, "cat /home/user-a.txt", r"@@TERM second line")
        no_lockdep(g)
        poweroff(g)
    snap2, _, _ = pfs_snapshot(target)
    same_files(snap1, snap2, "after a reboot of A")
    return snap1


def live_b(script):
    return hwimage.build(WORK / f"live-B-{zlib.crc32(script.encode()):08x}.img", vdir=B_DIR,
                         autorun_script="echo autorun-start\n" + script)


# ---- scenarios -------------------------------------------------------------------

@scenario
def upgrade_and_rollback():
    build_b()
    target = WORK / "rollback.img"
    snap_a = install_a(target, "rb")
    home_crc = aurora_part_bytes(target)

    # 3. upgrade with B's live image
    stick_b = live_b("install --status nvme0\ninstall --yes nvme0 && install --status nvme0 && poweroff\n")
    live = live_guest(stick_b, target, "rb-upgradeB")
    with live:
        check(booted_version(live) == "0.8.0" + B_TAG, "the live stick is not B")
        m = live.wait_for(r"@@UPGRADE ok=(\d)(.*)", timeout=400, since=0)
        check(m.group(1) == "1", f"upgrade failed: {m.group(0)}")
        wait_exit(live)
        no_lockdep(live)
        s = live.serial()
    check("entry 2 (previous): Aurora OS 0.8.0, generation 1" in s, "install --status after the upgrade")
    check(aurora_part_bytes(target) == home_crc, "the upgrade changed the Aurora partition")
    snap, _, _ = pfs_snapshot(target)
    same_files(snap_a, snap, "after the upgrade")
    check_user_files(snap, "after the upgrade")
    fs, text, entries = boot_conf(target)
    check([e["gen"] for e in entries] == ["2", "1"], f"menu after the upgrade: {entries}")
    check(entries[0]["version"] == "0.8.0" + B_TAG and entries[1]["version"] == "0.8.0", f"versions: {entries}")
    check(fs.read(entries[0]["kernel"]) == (B_DIR / "kernel.elf").read_bytes(), "the new kernel is not B's")
    check(fs.read(entries[0]["initramfs"]) == (B_DIR / "initramfs.img").read_bytes(), "the new initramfs is not B's")
    check(fs.read(entries[1]["kernel"]) == (A_DIR / "kernel.elf").read_bytes(), "the fallback kernel is not A's")
    check(fs.read(entries[1]["initramfs"]) == (A_DIR / "initramfs.img").read_bytes(), "the fallback initramfs is not A's")
    check("default_entry: 1" in text, "menu default")
    check(sorted(fs.listdir("/boot/aurora")) == sorted(["kernel-1.elf", "initramfs-1.img", "kernel-2.elf",
                                                         "initramfs-2.img"]), f"ESP: {fs.listdir('/boot/aurora')}")

    # 4./5. B boots by default, the files are there; B adds one
    g = disk_guest(stick_b, target, "rb-B")
    with g:
        check(booted_version(g) == "0.8.0" + B_TAG, "the upgraded system does not run B")
        h = g.wait_for(r"@@HOME dev=(\S+) formatted=(\d)", timeout=300, since=0)
        check(h.group(1) == "nvme0p2" and h.group(2) == "0", f"B: /home {h.group(0)}")
        open_terminal(g)
        run_cmd(g, "uname -a", r"@@TERM Aurora 0\.8\.0\+upgrade-b x86_64")
        run_cmd(g, "cat /home/user-a.txt", r"@@TERM second line")
        run_ok(g, "echo written-by-B > /home/from-b.txt")
        no_lockdep(g)
        poweroff(g)
    snap_b, _, _ = pfs_snapshot(target)
    same_files(snap_a, snap_b, "after running B")
    check(snap_b.get("from-b.txt", (0,) * 6)[5] == b"written-by-B\n", "B's file was not saved")

    # 6. the fallback entry boots A with every file
    set_default_entry(target, 2)
    g = disk_guest(stick_b, target, "rb-fallbackA")
    with g:
        check(booted_version(g) == "0.8.0", "the fallback entry did not boot A")
        h = g.wait_for(r"@@HOME dev=(\S+) formatted=(\d)", timeout=300, since=0)
        check(h.group(2) == "0", "fallback: /home formatted")
        open_terminal(g)
        run_cmd(g, "uname -a", r"@@TERM Aurora 0\.8\.0 x86_64")
        run_cmd(g, "cat /home/user-a.txt", r"@@TERM second line")
        run_cmd(g, "cat /home/from-b.txt", r"@@TERM written-by-B")
        no_lockdep(g)
        poweroff(g)
    snap_f, _, _ = pfs_snapshot(target)
    same_files(snap_b, snap_f, "after booting the fallback")
    shutil.copyfile(target, WORK / "rollback-final.img")

    # 7. the same through the keyboard, as the user guide says: default back
    # to entry 1, then Down + Enter in Limine's menu (3 s timeout). The keys
    # are sent 1.5 s after OVMF reports starting the loader (D-1.0-53).
    set_default_entry(target, 1)
    g = disk_guest(stick_b, target, "rb-fallback-keys")
    with g:
        g.wait_for(r"BdsDxe: starting", timeout=120, since=0)
        time.sleep(1.2)
        g.screendump(OUT / "upgrade-boot-menu.png")  # inspected by eye for the user guide
        time.sleep(0.3)
        g.key("down")
        time.sleep(0.3)
        g.key("ret")
        check(booted_version(g) == "0.8.0", "Down + Enter in the boot menu did not boot A")
        g.wait_for(r"@@HOME dev=nvme0p2 formatted=0", timeout=300, since=0)
        g.wait_for(r"AURORA_DESKTOP_READY", timeout=300, since=0)
        no_lockdep(g)
    same_files(snap_b, pfs_snapshot(target)[0], "after the keyboard fallback")
    return (f"A installed (gen 1), {len(expected_user_files())} user files + mode 0600 written and read back after a "
            f"reboot; B's live stick upgraded to gen 2 (Aurora partition byte-identical); "
            f"B booted (uname 0.8.0{B_TAG}), {len(snap_b)} PFS entries identical; default_entry 2 booted A "
            f"(uname 0.8.0) with all files incl. one written by B; Down+Enter in the boot menu also booted A")


# Cut points: (label, how)
#   ("step", N): install stops after step N and waits; QEMU is killed there
#   ("timed", N, seconds): QEMU is killed `seconds` after the harness saw step
#   N on the serial log (polled every 50 ms). Where a timed cut lands depends
#   on the host's speed; the result records the last step reached.
CUTS = [
    ("after-clean", ("step", 1)),
    ("after-kernel", ("step", 2)),
    ("after-initramfs", ("step", 3)),
    ("after-commit", ("step", 4)),
    ("after-loader", ("step", 5)),
    ("clean+0ms", ("timed", 1, 0.0)),
    ("clean+60ms", ("timed", 1, 0.06)),
    ("clean+150ms", ("timed", 1, 0.15)),
    ("clean+300ms", ("timed", 1, 0.3)),
    ("kernel+100ms", ("timed", 2, 0.1)),
]


@scenario
def upgrade_power_cuts():
    build_b()
    base = WORK / "cuts-base.img"
    snap_a = install_a(base, "cut")
    a_kernel, b_kernel = (A_DIR / "kernel.elf").read_bytes(), (B_DIR / "kernel.elf").read_bytes()
    lines, survived = [], 0
    for label, how in CUTS:
        t = WORK / f"cut-{label}.img"
        shutil.copyfile(base, t)
        home_crc = aurora_part_bytes(t)
        if how[0] == "step":
            stick = live_b(f"install --yes --stop-after={how[1]} nvme0\n")
        else:
            stick = live_b("install --yes nvme0\n")
        live = live_guest(stick, t, f"cut-{label}")
        with live:
            live.wait_for(rf"@@UPGRADE_STEP n={how[1]} ", timeout=400, since=0)
            if how[0] == "step":
                live.wait_for(rf"@@UPGRADE_PAUSED n={how[1]}", timeout=60, since=0)
            else:
                time.sleep(how[2])
            last = re.findall(r"@@UPGRADE_STEP n=(\d)", live.serial())
            live.proc.kill()  # the power cut
            live.proc.wait(timeout=30)
            done = "@@UPGRADE ok=1" in live.serial()
        reached = int(last[-1]) if last else 0
        # what is on the disk now
        _, _, entries = boot_conf(t)
        fs = Fat32(t)
        for e in entries:
            want = a_kernel if e["version"] == "0.8.0" else b_kernel
            check(fs.read(e["kernel"]) == want, f"{label}: entry gen {e['gen']} kernel incomplete")
        default = "B" if entries[0]["version"].endswith(B_TAG) else "A"
        check(aurora_part_bytes(t) == home_crc, f"{label}: the upgrade wrote to the Aurora partition")
        g = disk_guest(stick, t, f"cut-{label}-boot")
        with g:
            v = booted_version(g)
            h = g.wait_for(r"@@HOME dev=(\S+) formatted=(\d)", timeout=300, since=0)
            g.wait_for(r"AURORA_DESKTOP_READY", timeout=300, since=0)
            check(h.group(2) == "0", f"{label}: /home was formatted")
            no_lockdep(g)
        check((v == "0.8.0") == (default == "A"), f"{label}: menu default {default} but booted {v}")
        snap, _, _ = pfs_snapshot(t)
        same_files(snap_a, snap, f"{label}")
        # re-run the upgrade to completion
        stick_r = live_b("install --yes nvme0 && poweroff\n")
        r = live_guest(stick_r, t, f"cut-{label}-retry")
        with r:
            m = r.wait_for(r"@@UPGRADE ok=(\d) \S+ gen=(\d+) prev_gen=(\d+) prev_version=(\S+) stale=(\d+) "
                           r"reclaimed=(\d+) pruned=(\d+)", timeout=400, since=0)
            check(m.group(1) == "1", f"{label}: the re-run failed")
            wait_exit(r)
            no_lockdep(r)
        _, _, entries2 = boot_conf(t)
        check(entries2[0]["version"].endswith(B_TAG), f"{label}: after the re-run the default is not B")
        check(Fat32(t).read(entries2[0]["kernel"]) == b_kernel, f"{label}: re-run kernel")
        same_files(snap_a, pfs_snapshot(t)[0], f"{label} re-run")
        survived += 1
        lines.append(f"{label} (last step {reached}{', finished' if done else ''}): boots {default} "
                     f"[{v}], /home identical; re-run gen {m.group(2)} prev {m.group(4)} gen {m.group(3)}, "
                     f"cleaned {m.group(5)} stale files + {m.group(6)} clusters")
    # one of the recovered disks boots B
    g = disk_guest(stick_r, WORK / f"cut-{CUTS[1][0]}.img", "cut-final-boot")
    with g:
        check(booted_version(g) == "0.8.0" + B_TAG, "recovered disk does not boot B")
        g.wait_for(r"AURORA_DESKTOP_READY", timeout=300, since=0)
    return f"{survived}/{len(CUTS)} cut points survived: " + "; ".join(lines)


def pfs_v1_image(path, files):
    """A PFS format-1 disk as 0.3-0.5 wrote it (no metadata in the catalog)."""
    nblocks = (32 << 20) // 4096
    blocks = {}
    nxt = 3
    cat = struct.pack("<II", 0x4C544143, len(files))
    for p, data in files:
        if data is None:
            cat += struct.pack("<BBHIII", 2, 0, len(p), 0, 0, 0) + p.encode()
        else:
            start = nxt
            nb = max(1, (len(data) + 4095) // 4096)
            for i in range(nb):
                blocks[start + i] = data[i * 4096:(i + 1) * 4096]
            nxt += nb
            cat += struct.pack("<BBHIII", 1, 0, len(p), len(data), start, zlib.crc32(data)) + p.encode()
    blocks[2] = cat
    sb = b"AURPFS01" + struct.pack("<IIQQIIIII", 1, 4096, 5, nblocks, 2, 1, len(cat), zlib.crc32(cat), len(files))
    sb += b"\0" * (60 - len(sb))
    sb += struct.pack("<I", zlib.crc32(sb))
    blocks[0] = sb
    with open(path, "wb") as f:
        f.truncate(nblocks * 4096)
        for b, data in blocks.items():
            f.seek(b * 4096)
            f.write(data)


# 1.7: the current PFS format version (3 since snapshots and quotas), as the
# kernel defines it.
PFS_CURRENT = int(re.search(r"#define PFS_VERSION (\d+)u", (Path(__file__).resolve().parent.parent /
                                                            "kernel/include/fs/pfs.h").read_text()).group(1))


@scenario
def pfs_v1_migration():
    disk = WORK / "pfs-v1.img"
    text = b"saved by an old Aurora\n"
    pfs_v1_image(disk, [("notes", None), ("notes/old.txt", text), ("bin.dat", BIN[:9000])])
    before, ver, _ = pfs_snapshot(disk, first_lba=0)
    check(ver == 1, "the test disk is not format 1")
    g = Guest(A_DIR / "aurora.img", data_disk=disk, keep_dir=OUT / "upg-pfs-v1", name="pfs-v1")
    with g:
        m = g.wait_for(r"@@PFS dev=vblk version=(\d+) migrated_from=(\d+)", timeout=240, since=0)
        check(m.group(1) == str(PFS_CURRENT) and m.group(2) == "1", f"migration: {m.group(0)}")
        open_terminal(g)
        run_cmd(g, "cat /home/notes/old.txt", r"@@TERM saved by an old Aurora")
        no_lockdep(g)
    after, ver2, _ = pfs_snapshot(disk, first_lba=0)
    check(ver2 == PFS_CURRENT, f"the disk is format {ver2} after the boot")
    for p in ("notes", "notes/old.txt", "bin.dat"):
        check(after[p][5] == before[p][5], f"{p} changed by the migration")
    check(after["notes/old.txt"][1] == 0o644 and after["notes"][1] == 0o755, "default metadata after migration")
    g = Guest(A_DIR / "aurora.img", data_disk=disk, keep_dir=OUT / "upg-pfs-v1b", name="pfs-v1b")
    with g:
        m = g.wait_for(r"@@PFS dev=vblk version=(\d+) migrated_from=(\d+)", timeout=240, since=0)
        check(m.group(1) == str(PFS_CURRENT) and m.group(2) == "0", f"second boot: {m.group(0)}")
    return f"a format-1 disk (0.3-era catalog) mounted, migrated to format {PFS_CURRENT} at boot, contents " \
           f"identical, second boot found format {PFS_CURRENT} and did not migrate again"


ALL = [pfs_v1_migration, upgrade_and_rollback, upgrade_power_cuts]


def main():
    names = sys.argv[1:]
    OUT.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)
    for fn in ALL:
        if names and fn.__name__.replace("_", "-") not in names:
            continue
        fn()
    ok = sum(r["ok"] for r in results)
    print(f"upgrade: {ok}/{len(results)} passed (QEMU {os.environ.get('AURORA_TEST_SMP', '1')} CPU(s); "
          f"emulated devices only, not real hardware)", flush=True)
    (OUT / "upgrade.json").write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
