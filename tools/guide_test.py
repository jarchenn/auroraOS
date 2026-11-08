#!/usr/bin/env python3
"""1.0f: the documentation, executed. QEMU only.

  user-guide-walkthrough   docs/user-guide.md sections 2, 5 and 6, step by
                           step, on the machine of tools/vm.py: live image
                           from a USB stick, install --list, install --yes
                           nvme0, poweroff, boot the NVMe disk, Notes save
                           sheet, Files, Settings, Terminal and sh commands,
                           files still there after a power cycle
  toolkit-example          docs/developer-guide.md's worked example: the
                           Greeter app (user/gui/apps/greeter) starts from
                           the Terminal, reacts to typing, Enter, Tab, the
                           mouse, and closes with Esc

The walkthrough boots build/test/aurora.img (the release system plus the
serial markers the checks read) where the guide says build/aurora.img.
The upgrade and rollback section of the guide is executed by
tools/upgrade_test.py. Results: build/test-results/guide.json
"""
import json
import os
import re
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import vm  # noqa: E402
from interaction_test import Desktop, TITLE_H  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

# The version every build of this tree reports (tools/build.py, without a tag).
VERSION = re.search(r'^VERSION = "([^"]+)"', (env.ROOT / "tools/build.py").read_text(), re.M).group(1)
OUT = env.RESULTS  # AURORA_TEST_RESULTS (side-by-side runs)
WORK = env.BUILD / f"guide-work-smp{os.environ.get('AURORA_TEST_SMP', '1')}"
IMG = env.BUILD / "test" / "aurora.img"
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


def vm_guest(mode, disk, name):
    """The machine `python tools/vm.py <mode>` starts (512 MiB, network)."""
    return Guest(IMG, boot_disk=False, memory="512M", network=True, keep_dir=OUT / f"guide-{name}", name=name,
                 extra=vm.devices(mode, IMG, disk))


def term(g, cmd, expect=None, timeout=60):
    since = g.mark()
    g.type_text(cmd + "\n")
    echo = re.escape(cmd) + r"\s*$" if len(cmd) <= 60 else re.escape(cmd[:50])
    g.wait_for(r"@@TERM \S+\$ " + echo, timeout=timeout, since=since)
    if expect:
        return g.wait_for(expect, timeout=timeout, since=since)
    return None


def wait_exit(g, seconds=120):
    deadline = time.time() + seconds
    while g.alive() and time.time() < deadline:
        time.sleep(0.3)
    check(not g.alive(), "the machine did not switch off")


def desktop_up(g):
    """Desktop ready, Welcome shown; Enter closes it (guide 2.2)."""
    g.wait_for(r"AURORA_DESKTOP_READY", timeout=300, since=0)
    g.wait_for(r"@@WIN_OPEN id=\d+ app=Welcome", timeout=60, since=0)
    time.sleep(0.5)
    s = g.mark()
    g.key("ret")
    g.wait_for(r"@@WIN_CLOSE id=\d+", timeout=30, since=s)


def ctrl(g, n, app):
    s = g.mark()
    g.key("ctrl", str(n))
    g.wait_for(rf"@@WIN_OPEN id=\d+ app={app}|@@FOCUS id=\d+ app={app}", timeout=30, since=s)
    time.sleep(0.4)


NOTE = "Hello from the user guide."


@scenario
def user_guide_walkthrough():
    WORK.mkdir(parents=True, exist_ok=True)
    disk = WORK / "nvme.img"
    if disk.exists():
        disk.unlink()
    with open(disk, "wb") as f:  # vm.py: an empty 1 GiB disk
        f.truncate(vm.DISK_MIB << 20)
    found = []

    # 2.1-2.6: live system, install, power off
    g = vm_guest("live", disk, "live")
    with g:
        desktop_up(g)
        ctrl(g, 1, "Terminal")
        m = term(g, "install --list", r"@@TERM (nvme0) (\d+) ")
        check(m.group(2) == "2097152", f"nvme0 has {m.group(2)} sectors, the guide says 2097152")
        g.wait_for(r"@@TERM usb0 ", timeout=10, since=0)
        term(g, "install --yes nvme0", rf"@@TERM install: done; nvme0 now boots Aurora {re.escape(VERSION)} \(files verified",
             timeout=600)
        g.type_text("poweroff\n")
        wait_exit(g)

    # 2.7: the installed system; 5: the apps; 6: the shell
    g = vm_guest("disk", disk, "installed")
    with g:
        h = g.wait_for(r"@@HOME dev=(\S+) formatted=(\d)", timeout=300, since=0)
        check(h.group(1) == "nvme0p2" and h.group(2) == "1", f"first boot: {h.group(0)}")
        check(f"Aurora OS {VERSION}" in g.serial(), "not the installed version")
        desktop_up(g)
        # Notes: type, Ctrl+S, Ctrl+A, name, Enter
        ctrl(g, 3, "Notes")
        g.type_text(NOTE)
        s = g.mark()
        g.key("ctrl", "s")
        g.wait_for(r"@@NOTES_DIALOG saveas", timeout=20, since=s)
        time.sleep(0.3)
        g.key("ctrl", "a")
        s = g.mark()
        g.type_text("guide.txt\n")
        m = g.wait_for(r"@@NOTES_SAVE path=(\S+) result=(-?\d+) len=(\d+) crc=([0-9a-f]+)", timeout=20, since=s)
        check(m.group(1) == "/home/notes/guide.txt" and m.group(2) == "0", f"save: {m.group(0)}")
        check(int(m.group(3)) == len(NOTE) and m.group(4) == f"{zlib.crc32(NOTE.encode()):08x}", "saved bytes differ")
        # Files and Settings open from their shortcuts
        ctrl(g, 2, "Files")
        g.wait_for(r"@@FILES path=/home entries=\d+ err=0", timeout=20, since=0)
        ctrl(g, 4, "Settings")
        # Terminal: the commands of section 6
        ctrl(g, 1, "Terminal")
        term(g, "cat /home/notes/guide.txt", r"@@TERM " + re.escape(NOTE))
        term(g, "cat /system/about.txt | grep Aurora | wc -l > /home/count.txt")
        g.wait_for(r"@@TERM \[sh \(pid \d+\) exited with status 0\]", timeout=30, since=0)
        want = sum("Aurora" in line for line in (env.ROOT / "initramfs/system/about.txt").read_text().splitlines())
        term(g, "cat /home/count.txt", rf"@@TERM {want}\s*$")
        term(g, "ls /home/notes", r"@@TERM .*guide\.txt")
        term(g, "uname -a", rf"@@TERM Aurora {re.escape(VERSION)} x86_64")
        term(g, "df", r"@@TERM .*")
        term(g, "sh")
        time.sleep(1.0)
        s = g.mark()
        g.type_text("echo 'single quotes' $((2+3))\n")
        try:
            g.wait_for(r"@@TERM single quotes 5", timeout=20, since=s)
        except GuestError:
            found.append("sh: arithmetic $((...)) not supported")
            g.wait_for(r"@@TERM single quotes", timeout=20, since=s)
        g.type_text("exit\n")
        g.wait_for(r"@@TERM \[sh \(pid \d+\) exited with status 0\]", timeout=30, since=s)
        g.type_text("poweroff\n")
        wait_exit(g)

    # files survive a power cycle
    g = vm_guest("disk", disk, "installed2")
    with g:
        h = g.wait_for(r"@@HOME dev=(\S+) formatted=(\d)", timeout=300, since=0)
        check(h.group(2) == "0", "second boot formatted /home")
        desktop_up(g)
        ctrl(g, 1, "Terminal")
        term(g, "cat /home/notes/guide.txt", r"@@TERM " + re.escape(NOTE))
        g.type_text("poweroff\n")
        wait_exit(g)
    return ("live stick -> Welcome, Ctrl+1, install --list (nvme0 2097152, usb0), install --yes nvme0, poweroff; "
            "NVMe boot -> /home formatted on nvme0p2, Notes Ctrl+S/Ctrl+A/guide.txt saved, Files, Settings, "
            "cat, pipeline into a file, ls, uname -a, df, sh with quotes; after a power cycle the note is there"
            + (f"; findings: {found}" if found else ""))


@scenario
def toolkit_example():
    g = Guest(IMG, keep_dir=OUT / "guide-greeter", name="greeter")
    with g:
        d = Desktop(g)
        d.boot()
        time.sleep(0.5)
        g.key("ret")  # Welcome
        time.sleep(0.3)
        ctrl(g, 1, "Terminal")
        s = g.mark()
        g.type_text("greeter\n")
        g.wait_for(r"@@GREETER open=1", timeout=60, since=s)
        g.wait_for(r"@@FOCUS id=\d+ app=App", timeout=30, since=s)
        time.sleep(0.5)
        s = g.mark()
        g.type_text("Ada\n")  # the field has the focus; Enter greets
        g.wait_for(r'@@GREETER greeting="Hello, Ada!" count=1', timeout=20, since=s)
        g.key("tab")  # -> Greet
        s = g.mark()
        g.key("ret")
        g.wait_for(r'@@GREETER greeting="Hello, Ada!" count=2', timeout=20, since=s)
        # the mouse: click Greet (content 296,64 100x28)
        w = d.window("App")
        s = g.mark()
        d.click(w["x"] + 346, w["y"] + TITLE_H + 78)
        g.wait_for(r'@@GREETER greeting="Hello, Ada!" count=3', timeout=20, since=s)
        OUT.mkdir(parents=True, exist_ok=True)
        g.screendump(OUT / "greeter.png")
        g.key("tab")  # -> Reset
        s = g.mark()
        g.key("spc")
        g.wait_for(r"@@GREETER reset=1", timeout=20, since=s)
        s = g.mark()
        g.type_text("\n")  # empty name
        g.wait_for(r'@@GREETER greeting="Hello, world!" count=1', timeout=20, since=s)
        s = g.mark()
        g.key("esc")
        g.wait_for(r"@@PROC_EXIT pid=\d+ name=greeter status=0", timeout=30, since=s)
        check("LOCKDEP:" not in g.serial(), "lock validator report")
    return ("greeter started from the Terminal; Enter, Tab+Enter and a mouse click each greeted (count 1..3), "
            "Tab+Space reset, an empty name greets the world, Esc exits with status 0; screenshot greeter.png")


ALL = [toolkit_example, user_guide_walkthrough]


def main():
    names = sys.argv[1:]
    OUT.mkdir(parents=True, exist_ok=True)
    for fn in ALL:
        if names and fn.__name__.replace("_", "-") not in names:
            continue
        fn()
    ok = sum(r["ok"] for r in results)
    print(f"guide: {ok}/{len(results)} passed (QEMU {os.environ.get('AURORA_TEST_SMP', '1')} CPU(s))", flush=True)
    (OUT / "guide.json").write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
